#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace voxel {

class ZipReader {
public:
    ZipReader() = default;
    ~ZipReader();

    ZipReader(const ZipReader&) = delete;
    ZipReader& operator=(const ZipReader&) = delete;

    bool open(const std::string& zipPath);
    void close();

    bool isOpen() const { return m_archive != nullptr; }
    bool hasFile(const std::string& internalPath) const;
    bool extractFile(const std::string& internalPath, std::vector<uint8_t>& outBytes) const;
    std::vector<std::string> listFiles() const;

private:
    void*                m_archive = nullptr;
    std::vector<uint8_t> m_archiveBytes;
};

} // namespace voxel
