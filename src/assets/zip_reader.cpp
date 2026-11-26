#include "assets/zip_reader.h"
#include "core/log.h"
#include "io/world_codec.h"

#pragma warning(push, 0)
#include <miniz/miniz.h>
#pragma warning(pop)

#include <cstring>
#include <fstream>

namespace voxel {

ZipReader::~ZipReader() {
    close();
}

bool ZipReader::open(const std::string& zipPath) {
    close();

    const std::filesystem::path fsPath = pathFromUtf8(zipPath);
    std::ifstream in(fsPath, std::ios::binary | std::ios::ate);
    if (!in.is_open()) {
        log::error("ZipReader failed to open archive: %s", zipPath.c_str());
        return false;
    }

    const std::streamoff fileSize = in.tellg();
    if (fileSize <= 0) {
        log::error("ZipReader archive is empty: %s", zipPath.c_str());
        return false;
    }

    m_archiveBytes.resize(static_cast<size_t>(fileSize));
    in.seekg(0, std::ios::beg);
    in.read(reinterpret_cast<char*>(m_archiveBytes.data()), fileSize);
    if (!in.good()) {
        log::error("ZipReader failed reading archive: %s", zipPath.c_str());
        m_archiveBytes.clear();
        return false;
    }

    auto* zip = new mz_zip_archive{};
    if (!mz_zip_reader_init_mem(zip, m_archiveBytes.data(), m_archiveBytes.size(), 0)) {
        log::error("ZipReader failed to parse ZIP archive: %s", zipPath.c_str());
        delete zip;
        m_archiveBytes.clear();
        return false;
    }

    m_archive = zip;
    log::info("Opened resource pack ZIP: %s (%u entries)",
              zipPath.c_str(), mz_zip_reader_get_num_files(zip));
    return true;
}

void ZipReader::close() {
    if (m_archive) {
        auto* zip = static_cast<mz_zip_archive*>(m_archive);
        mz_zip_reader_end(zip);
        delete zip;
        m_archive = nullptr;
    }
    m_archiveBytes.clear();
}

bool ZipReader::extractFile(const std::string& internalPath, std::vector<uint8_t>& outBytes) const {
    if (!m_archive) {
        return false;
    }

    auto* zip = static_cast<mz_zip_archive*>(m_archive);
    size_t size = 0;
    void*  data = mz_zip_reader_extract_file_to_heap(zip, internalPath.c_str(), &size, 0);
    if (!data) {
        return false;
    }

    outBytes.resize(size);
    if (size > 0) {
        std::memcpy(outBytes.data(), data, size);
    }
    mz_free(data);
    return true;
}

} // namespace voxel
