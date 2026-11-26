#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace voxel {

enum class NbtTagType : uint8_t {
    End       = 0,
    Byte      = 1,
    Short     = 2,
    Int       = 3,
    Long      = 4,
    Float     = 5,
    Double    = 6,
    ByteArray = 7,
    String    = 8,
    List      = 9,
    Compound  = 10,
    IntArray  = 11,
    LongArray = 12
};

struct NbtValue;

struct NbtList {
    NbtTagType            elemType = NbtTagType::End;
    std::vector<NbtValue> elements;
};

using NbtCompound = std::map<std::string, NbtValue>;

struct NbtValue {
    using Storage = std::variant<
        std::monostate,
        int8_t,
        int16_t,
        int32_t,
        int64_t,
        float,
        double,
        std::vector<int8_t>,
        std::string,
        NbtList,
        NbtCompound,
        std::vector<int32_t>,
        std::vector<int64_t>
    >;

    Storage storage;

    NbtValue() = default;

    static NbtValue makeByte(int8_t v)                    { NbtValue n; n.storage = v; return n; }
    static NbtValue makeShort(int16_t v)                  { NbtValue n; n.storage = v; return n; }
    static NbtValue makeInt(int32_t v)                    { NbtValue n; n.storage = v; return n; }
    static NbtValue makeLong(int64_t v)                   { NbtValue n; n.storage = v; return n; }
    static NbtValue makeFloat(float v)                    { NbtValue n; n.storage = v; return n; }
    static NbtValue makeDouble(double v)                  { NbtValue n; n.storage = v; return n; }
    static NbtValue makeByteArray(std::vector<int8_t> v)  { NbtValue n; n.storage = std::move(v); return n; }
    static NbtValue makeString(std::string v)             { NbtValue n; n.storage = std::move(v); return n; }
    static NbtValue makeList(NbtTagType elemType, std::vector<NbtValue> elems = {}) {
        NbtValue n;
        n.storage = NbtList{ elemType, std::move(elems) };
        return n;
    }
    static NbtValue makeCompound(NbtCompound v = {})      { NbtValue n; n.storage = std::move(v); return n; }
    static NbtValue makeIntArray(std::vector<int32_t> v)  { NbtValue n; n.storage = std::move(v); return n; }
    static NbtValue makeLongArray(std::vector<int64_t> v) { NbtValue n; n.storage = std::move(v); return n; }

    NbtTagType tagType() const noexcept {
        return static_cast<NbtTagType>(storage.index());
    }

    bool isCompound() const noexcept  { return tagType() == NbtTagType::Compound; }
    bool isList() const noexcept      { return tagType() == NbtTagType::List; }
    bool isString() const noexcept    { return tagType() == NbtTagType::String; }
    bool isLongArray() const noexcept { return tagType() == NbtTagType::LongArray; }

    const NbtCompound* asCompound() const noexcept { return std::get_if<NbtCompound>(&storage); }
    NbtCompound*       asCompound() noexcept       { return std::get_if<NbtCompound>(&storage); }
    const NbtList*     asList() const noexcept     { return std::get_if<NbtList>(&storage); }
    NbtList*           asList() noexcept           { return std::get_if<NbtList>(&storage); }
    const std::string* asString() const noexcept   { return std::get_if<std::string>(&storage); }
    const std::vector<int8_t>*  asByteArray() const noexcept { return std::get_if<std::vector<int8_t>>(&storage); }
    const std::vector<int32_t>* asIntArray() const noexcept  { return std::get_if<std::vector<int32_t>>(&storage); }
    const std::vector<int64_t>* asLongArray() const noexcept { return std::get_if<std::vector<int64_t>>(&storage); }

    int64_t asInt64(int64_t defaultVal = 0) const noexcept {
        if (auto* p = std::get_if<int8_t>(&storage))  return *p;
        if (auto* p = std::get_if<int16_t>(&storage)) return *p;
        if (auto* p = std::get_if<int32_t>(&storage)) return *p;
        if (auto* p = std::get_if<int64_t>(&storage)) return *p;
        return defaultVal;
    }

    double asDouble(double defaultVal = 0.0) const noexcept {
        if (auto* p = std::get_if<double>(&storage))  return *p;
        if (auto* p = std::get_if<float>(&storage))   return static_cast<double>(*p);
        if (auto* p = std::get_if<int32_t>(&storage)) return static_cast<double>(*p);
        if (auto* p = std::get_if<int64_t>(&storage)) return static_cast<double>(*p);
        return defaultVal;
    }

    const NbtValue* find(const std::string& key) const noexcept {
        const NbtCompound* c = asCompound();
        if (!c) return nullptr;
        auto it = c->find(key);
        return (it != c->end()) ? &it->second : nullptr;
    }

    NbtValue* find(const std::string& key) noexcept {
        NbtCompound* c = asCompound();
        if (!c) return nullptr;
        auto it = c->find(key);
        return (it != c->end()) ? &it->second : nullptr;
    }

    int8_t getByte(const std::string& key, int8_t def = 0) const noexcept {
        const NbtValue* v = find(key);
        return v ? static_cast<int8_t>(v->asInt64(def)) : def;
    }

    int32_t getInt(const std::string& key, int32_t def = 0) const noexcept {
        const NbtValue* v = find(key);
        return v ? static_cast<int32_t>(v->asInt64(def)) : def;
    }

    int64_t getLong(const std::string& key, int64_t def = 0) const noexcept {
        const NbtValue* v = find(key);
        return v ? v->asInt64(def) : def;
    }

    std::string getString(const std::string& key, std::string def = {}) const {
        const NbtValue* v = find(key);
        if (v) {
            if (const auto* s = v->asString()) {
                return *s;
            }
        }
        return def;
    }
};

// Streaming Zlib / Gzip compression & decompression (implemented via miniz)
bool zlibDecompress(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& outDst);
bool gzipDecompress(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& outDst);
bool zlibCompress(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& outDst, int level = 6);
bool gzipCompress(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& outDst, int level = 6);

// Pure big-endian NBT binary parse & write
bool parseNbt(const uint8_t* data, size_t size, NbtValue& outRoot, std::string* outRootName = nullptr);
bool writeNbt(const NbtValue& root, std::vector<uint8_t>& outBytes, const std::string& rootName = "");

// Auto-detects Gzip, Zlib, or raw uncompressed NBT files (UTF-8/wide-path safe via std::filesystem::path)
bool loadNbtFile(const std::filesystem::path& path, NbtValue& outRoot, std::string* outRootName = nullptr);
bool saveNbtFileGzip(const std::filesystem::path& path, const NbtValue& root, const std::string& rootName = "");

} // namespace voxel
