#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace voxel {

// Unified read-only resource pack container supporting both loose directories
// (for live artist editing + hot-reload) and .zip / .vxpack archives.
class IPackArchive {
public:
    virtual ~IPackArchive() = default;

    virtual bool open(const std::filesystem::path& path) = 0;
    virtual bool isOpen() const noexcept = 0;
    virtual bool isDirectory() const noexcept = 0;

    virtual bool hasFile(std::string_view relPath) const = 0;
    virtual bool readFile(std::string_view relPath, std::vector<uint8_t>& outBytes) const = 0;
    virtual std::vector<std::string> listFiles(std::string_view relPrefix = {}) const = 0;
    virtual const std::filesystem::path& rootPath() const noexcept = 0;

    bool readTextFile(std::string_view relPath, std::string& outText) const {
        std::vector<uint8_t> bytes;
        if (!readFile(relPath, bytes)) return false;
        outText.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        return true;
    }
};

class DirectoryPackArchive final : public IPackArchive {
public:
    bool open(const std::filesystem::path& path) override;
    bool isOpen() const noexcept override { return m_open; }
    bool isDirectory() const noexcept override { return true; }

    bool hasFile(std::string_view relPath) const override;
    bool readFile(std::string_view relPath, std::vector<uint8_t>& outBytes) const override;
    std::vector<std::string> listFiles(std::string_view relPrefix = {}) const override;
    const std::filesystem::path& rootPath() const noexcept override { return m_root; }

private:
    std::filesystem::path m_root;
    bool                  m_open = false;
};

class ZipPackArchive final : public IPackArchive {
public:
    ZipPackArchive();
    ~ZipPackArchive() override;

    bool open(const std::filesystem::path& path) override;
    bool isOpen() const noexcept override;
    bool isDirectory() const noexcept override { return false; }

    bool hasFile(std::string_view relPath) const override;
    bool readFile(std::string_view relPath, std::vector<uint8_t>& outBytes) const override;
    std::vector<std::string> listFiles(std::string_view relPrefix = {}) const override;
    const std::filesystem::path& rootPath() const noexcept override { return m_root; }

    // Non-empty if the ZIP wraps all contents inside a single top-level folder (e.g. "my_pack/")
    const std::string& detectedPrefix() const noexcept { return m_prefix; }

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
    std::filesystem::path m_root;
    std::string           m_prefix;
};

// Opens a directory, .zip, or .vxpack archive automatically. Returns nullptr if invalid/missing.
std::unique_ptr<IPackArchive> openPackArchive(const std::filesystem::path& path);

} // namespace voxel
