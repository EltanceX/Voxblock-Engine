#include "assets/zip_reader.h"
#include "core/log.h"

#pragma warning(push, 0)
#include <miniz/miniz.h>
#pragma warning(pop)

#include <cstring>

namespace voxel {

ZipReader::~ZipReader() {
    close();
}

bool ZipReader::open(const std::string& zipPath) {
    close();

    auto* zip = new mz_zip_archive{};
    if (!mz_zip_reader_init_file(zip, zipPath.c_str(), 0)) {
        log::error("ZipReader failed to open archive: %s", zipPath.c_str());
        delete zip;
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
