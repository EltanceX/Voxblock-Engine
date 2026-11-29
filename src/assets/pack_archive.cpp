#include "assets/pack_archive.h"
#include "assets/zip_reader.h"
#include "io/world_codec.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <unordered_set>

namespace voxel {

namespace {

// Normalizes relative archive path to forward slashes, strips leading '/', and rejects ".." traversal.
bool normalizeRelPath(std::string_view raw, std::string& outNorm) {
    outNorm.clear();
    outNorm.reserve(raw.size());

    size_t i = 0;
    while (i < raw.size() && (raw[i] == '/' || raw[i] == '\\')) {
        ++i;
    }

    size_t segStart = i;
    while (i <= raw.size()) {
        const bool isEnd = (i == raw.size());
        const char c     = isEnd ? '/' : raw[i];
        if (c == '/' || c == '\\') {
            const std::string_view seg = raw.substr(segStart, i - segStart);
            if (seg == "..") {
                outNorm.clear();
                return false;
            }
            if (!seg.empty() && seg != ".") {
                if (!outNorm.empty()) outNorm.push_back('/');
                outNorm.append(seg);
            }
            segStart = i + 1;
        }
        ++i;
    }
    return true;
}

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

} // namespace

// ============================================================================
// DirectoryPackArchive
// ============================================================================

bool DirectoryPackArchive::open(const std::filesystem::path& path) {
    m_open = false;
    m_root.clear();
    std::error_code ec;
    if (!std::filesystem::is_directory(path, ec)) {
        return false;
    }
    m_root = path;
    m_open = true;
    return true;
}

bool DirectoryPackArchive::hasFile(std::string_view relPath) const {
    if (!m_open) return false;
    std::string norm;
    if (!normalizeRelPath(relPath, norm) || norm.empty()) return false;
    std::error_code ec;
    return std::filesystem::is_regular_file(m_root / pathFromUtf8(norm), ec);
}

bool DirectoryPackArchive::readFile(std::string_view relPath, std::vector<uint8_t>& outBytes) const {
    if (!m_open) return false;
    std::string norm;
    if (!normalizeRelPath(relPath, norm) || norm.empty()) return false;

    const std::filesystem::path fullPath = m_root / pathFromUtf8(norm);
    std::ifstream in(fullPath, std::ios::binary | std::ios::ate);
    if (!in.is_open()) {
        return false;
    }
    const std::streamoff size = in.tellg();
    if (size < 0) {
        return false;
    }
    outBytes.resize(static_cast<size_t>(size));
    if (size > 0) {
        in.seekg(0, std::ios::beg);
        in.read(reinterpret_cast<char*>(outBytes.data()), size);
        if (!in.good()) {
            outBytes.clear();
            return false;
        }
    }
    return true;
}

std::vector<std::string> DirectoryPackArchive::listFiles(std::string_view relPrefix) const {
    std::vector<std::string> result;
    if (!m_open) return result;

    std::string normPrefix;
    if (!relPrefix.empty()) {
        if (!normalizeRelPath(relPrefix, normPrefix)) return result;
    }

    std::filesystem::path startDir = normPrefix.empty() ? m_root : (m_root / pathFromUtf8(normPrefix));
    std::error_code ec;
    if (!std::filesystem::is_directory(startDir, ec)) {
        return result;
    }

    for (auto it = std::filesystem::recursive_directory_iterator(startDir, ec);
         !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec)) {
        std::error_code fec;
        if (!it->is_regular_file(fec)) continue;
        const std::filesystem::path rel = std::filesystem::relative(it->path(), m_root, fec);
        if (fec) continue;
        std::string utf8 = pathToUtf8(rel);
        std::replace(utf8.begin(), utf8.end(), '\\', '/');
        result.push_back(std::move(utf8));
    }
    std::sort(result.begin(), result.end());
    return result;
}

// ============================================================================
// ZipPackArchive
// ============================================================================

struct ZipPackArchive::Impl {
    ZipReader                       zip;
    std::vector<std::string>        entries;     // Normalized entry names relative to detected prefix
    std::unordered_set<std::string> entryLookup; // Fast O(1) presence check
};

ZipPackArchive::ZipPackArchive() : m_impl(std::make_unique<Impl>()) {}
ZipPackArchive::~ZipPackArchive() = default;

bool ZipPackArchive::open(const std::filesystem::path& path) {
    m_impl->zip.close();
    m_impl->entries.clear();
    m_impl->entryLookup.clear();
    m_root.clear();
    m_prefix.clear();

    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        return false;
    }
    if (!m_impl->zip.open(pathToUtf8(path))) {
        return false;
    }

    m_root = path;
    const std::vector<std::string> rawFiles = m_impl->zip.listFiles();

    // Detect optional single top-level wrapper folder (e.g. "my_pack/pack.json")
    // Only apply wrapper stripping if neither pack.json nor pack.mcmeta exists at root,
    // and all non-__MACOSX files share the exact same single top-level folder segment.
    bool hasRootManifest = false;
    std::string commonTop;
    bool multipleTops = false;

    for (const std::string& f : rawFiles) {
        if (f.starts_with("__MACOSX/")) continue;
        if (f == "pack.json" || f == "pack.mcmeta") {
            hasRootManifest = true;
            break;
        }
        const size_t slash = f.find('/');
        if (slash == std::string::npos) {
            multipleTops = true;
            break;
        }
        const std::string top = f.substr(0, slash + 1);
        if (commonTop.empty()) {
            commonTop = top;
        } else if (commonTop != top) {
            multipleTops = true;
            break;
        }
    }

    if (!hasRootManifest && !multipleTops && !commonTop.empty()) {
        // Confirm wrapper contains pack.json, pack.mcmeta, textures/, or assets/
        const bool wrapperValid =
            m_impl->zip.hasFile(commonTop + "pack.json") ||
            m_impl->zip.hasFile(commonTop + "pack.mcmeta") ||
            std::any_of(rawFiles.begin(), rawFiles.end(), [&](const std::string& f) {
                return f.starts_with(commonTop + "textures/") || f.starts_with(commonTop + "assets/");
            });
        if (wrapperValid) {
            m_prefix = commonTop;
        }
    }

    m_impl->entries.reserve(rawFiles.size());
    for (const std::string& f : rawFiles) {
        if (f.starts_with("__MACOSX/")) continue;
        std::string rel = f;
        if (!m_prefix.empty()) {
            if (!rel.starts_with(m_prefix)) continue;
            rel.erase(0, m_prefix.size());
        }
        std::replace(rel.begin(), rel.end(), '\\', '/');
        if (!rel.empty()) {
            m_impl->entryLookup.insert(rel);
            m_impl->entries.push_back(std::move(rel));
        }
    }
    std::sort(m_impl->entries.begin(), m_impl->entries.end());
    return true;
}

bool ZipPackArchive::isOpen() const noexcept {
    return m_impl && m_impl->zip.isOpen();
}

bool ZipPackArchive::hasFile(std::string_view relPath) const {
    if (!isOpen()) return false;
    std::string norm;
    if (!normalizeRelPath(relPath, norm) || norm.empty()) return false;
    return m_impl->entryLookup.find(norm) != m_impl->entryLookup.end();
}

bool ZipPackArchive::readFile(std::string_view relPath, std::vector<uint8_t>& outBytes) const {
    if (!isOpen()) return false;
    std::string norm;
    if (!normalizeRelPath(relPath, norm) || norm.empty()) return false;
    if (m_impl->entryLookup.find(norm) == m_impl->entryLookup.end()) {
        return false;
    }
    const std::string zipEntry = m_prefix.empty() ? norm : (m_prefix + norm);
    return m_impl->zip.extractFile(zipEntry, outBytes);
}

std::vector<std::string> ZipPackArchive::listFiles(std::string_view relPrefix) const {
    std::vector<std::string> result;
    if (!isOpen()) return result;

    std::string normPrefix;
    if (!relPrefix.empty()) {
        if (!normalizeRelPath(relPrefix, normPrefix)) return result;
        if (!normPrefix.empty() && normPrefix.back() != '/') {
            normPrefix.push_back('/');
        }
    }

    for (const std::string& e : m_impl->entries) {
        if (normPrefix.empty() || e.starts_with(normPrefix)) {
            result.push_back(e);
        }
    }
    return result;
}

std::unique_ptr<IPackArchive> openPackArchive(const std::filesystem::path& path) {
    std::error_code ec;
    if (std::filesystem::is_directory(path, ec)) {
        auto dir = std::make_unique<DirectoryPackArchive>();
        if (dir->open(path)) return dir;
        return nullptr;
    }
    if (std::filesystem::is_regular_file(path, ec)) {
        const std::string ext = toLowerAscii(pathToUtf8(path.extension()));
        if (ext == ".zip" || ext == ".vxpack") {
            auto zip = std::make_unique<ZipPackArchive>();
            if (zip->open(path)) return zip;
        }
    }
    return nullptr;
}

} // namespace voxel
