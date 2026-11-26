#include "io/nbt.h"
#include "core/log.h"
#include "io/world_codec.h"

#pragma warning(push, 0)
#include <miniz/miniz.h>
#pragma warning(pop)

#include <algorithm>
#include <bit>
#include <cstring>
#include <fstream>

namespace voxel {

namespace {

constexpr int MAX_NBT_DEPTH = 512;

bool inflateStream(const uint8_t* src, size_t srcSize, int windowBits, std::vector<uint8_t>& outDst) {
    outDst.clear();
    if (!src || srcSize == 0) return false;

    mz_stream strm{};
    strm.next_in  = src;
    strm.avail_in = static_cast<unsigned int>(srcSize);

    if (mz_inflateInit2(&strm, windowBits) != MZ_OK) {
        return false;
    }

    size_t capacity = std::max<size_t>(srcSize * 4u, 4096u);
    outDst.resize(capacity);

    int status = MZ_OK;
    while (status == MZ_OK) {
        if (strm.total_out >= outDst.size()) {
            const size_t nextCap = outDst.size() * 2u;
            if (nextCap > 256ull * 1024ull * 1024ull) {
                mz_inflateEnd(&strm);
                outDst.clear();
                return false;
            }
            outDst.resize(nextCap);
        }

        strm.next_out  = outDst.data() + strm.total_out;
        strm.avail_out = static_cast<unsigned int>(outDst.size() - strm.total_out);

        status = mz_inflate(&strm, MZ_NO_FLUSH);
        if (status == MZ_STREAM_END) {
            break;
        }
        if (status != MZ_OK && status != MZ_BUF_ERROR) {
            mz_inflateEnd(&strm);
            outDst.clear();
            return false;
        }
        if (status == MZ_BUF_ERROR && strm.avail_out > 0) {
            // Truncated input stream
            mz_inflateEnd(&strm);
            outDst.clear();
            return false;
        }
    }

    outDst.resize(static_cast<size_t>(strm.total_out));
    mz_inflateEnd(&strm);
    return status == MZ_STREAM_END;
}

class NbtReader {
public:
    NbtReader(const uint8_t* data, size_t size) : m_data(data), m_size(size) {}

    bool readRoot(NbtValue& outRoot, std::string* outRootName) {
        uint8_t tagByte = 0;
        if (!readU8(tagByte)) return false;
        const auto rootType = static_cast<NbtTagType>(tagByte);
        if (rootType == NbtTagType::End) {
            outRoot = NbtValue{};
            return true;
        }

        std::string name;
        if (!readString(name)) return false;
        if (outRootName) *outRootName = std::move(name);

        return readPayload(rootType, outRoot, 0);
    }

private:
    bool readBytes(void* dst, size_t len) {
        if (m_cursor + len > m_size) return false;
        if (len > 0) {
            std::memcpy(dst, m_data + m_cursor, len);
            m_cursor += len;
        }
        return true;
    }

    bool readU8(uint8_t& out) {
        if (m_cursor >= m_size) return false;
        out = m_data[m_cursor++];
        return true;
    }

    bool readBE16(uint16_t& out) {
        uint8_t b[2];
        if (!readBytes(b, 2)) return false;
        out = static_cast<uint16_t>((static_cast<uint16_t>(b[0]) << 8) | b[1]);
        return true;
    }

    bool readBE32(uint32_t& out) {
        uint8_t b[4];
        if (!readBytes(b, 4)) return false;
        out = (static_cast<uint32_t>(b[0]) << 24) |
              (static_cast<uint32_t>(b[1]) << 16) |
              (static_cast<uint32_t>(b[2]) << 8)  |
               static_cast<uint32_t>(b[3]);
        return true;
    }

    bool readBE64(uint64_t& out) {
        uint8_t b[8];
        if (!readBytes(b, 8)) return false;
        out = (static_cast<uint64_t>(b[0]) << 56) |
              (static_cast<uint64_t>(b[1]) << 48) |
              (static_cast<uint64_t>(b[2]) << 40) |
              (static_cast<uint64_t>(b[3]) << 32) |
              (static_cast<uint64_t>(b[4]) << 24) |
              (static_cast<uint64_t>(b[5]) << 16) |
              (static_cast<uint64_t>(b[6]) << 8)  |
               static_cast<uint64_t>(b[7]);
        return true;
    }

    bool readString(std::string& out) {
        uint16_t len = 0;
        if (!readBE16(len)) return false;
        if (m_cursor + len > m_size) return false;
        out.assign(reinterpret_cast<const char*>(m_data + m_cursor), len);
        m_cursor += len;
        return true;
    }

    bool readPayload(NbtTagType type, NbtValue& out, int depth) {
        if (depth > MAX_NBT_DEPTH) return false;

        switch (type) {
            case NbtTagType::End:
                out = NbtValue{};
                return true;

            case NbtTagType::Byte: {
                uint8_t v = 0;
                if (!readU8(v)) return false;
                out = NbtValue::makeByte(static_cast<int8_t>(v));
                return true;
            }
            case NbtTagType::Short: {
                uint16_t v = 0;
                if (!readBE16(v)) return false;
                out = NbtValue::makeShort(static_cast<int16_t>(v));
                return true;
            }
            case NbtTagType::Int: {
                uint32_t v = 0;
                if (!readBE32(v)) return false;
                out = NbtValue::makeInt(static_cast<int32_t>(v));
                return true;
            }
            case NbtTagType::Long: {
                uint64_t v = 0;
                if (!readBE64(v)) return false;
                out = NbtValue::makeLong(static_cast<int64_t>(v));
                return true;
            }
            case NbtTagType::Float: {
                uint32_t v = 0;
                if (!readBE32(v)) return false;
                out = NbtValue::makeFloat(std::bit_cast<float>(v));
                return true;
            }
            case NbtTagType::Double: {
                uint64_t v = 0;
                if (!readBE64(v)) return false;
                out = NbtValue::makeDouble(std::bit_cast<double>(v));
                return true;
            }
            case NbtTagType::ByteArray: {
                uint32_t rawLen = 0;
                if (!readBE32(rawLen)) return false;
                const int32_t len = static_cast<int32_t>(rawLen);
                if (len < 0 || m_cursor + static_cast<size_t>(len) > m_size) return false;
                std::vector<int8_t> arr(static_cast<size_t>(len));
                if (len > 0 && !readBytes(arr.data(), static_cast<size_t>(len))) return false;
                out = NbtValue::makeByteArray(std::move(arr));
                return true;
            }
            case NbtTagType::String: {
                std::string s;
                if (!readString(s)) return false;
                out = NbtValue::makeString(std::move(s));
                return true;
            }
            case NbtTagType::List: {
                uint8_t elemByte = 0;
                uint32_t rawCount = 0;
                if (!readU8(elemByte) || !readBE32(rawCount)) return false;
                const auto elemType = static_cast<NbtTagType>(elemByte);
                const int32_t count = static_cast<int32_t>(rawCount);
                if (count < 0) return false;

                NbtList list{};
                list.elemType = elemType;
                if (count > 0) {
                    list.elements.resize(static_cast<size_t>(count));
                    for (int32_t i = 0; i < count; ++i) {
                        if (!readPayload(elemType, list.elements[static_cast<size_t>(i)], depth + 1)) {
                            return false;
                        }
                    }
                }
                out.storage = std::move(list);
                return true;
            }
            case NbtTagType::Compound: {
                NbtCompound comp;
                while (true) {
                    uint8_t childTypeByte = 0;
                    if (!readU8(childTypeByte)) return false;
                    const auto childType = static_cast<NbtTagType>(childTypeByte);
                    if (childType == NbtTagType::End) {
                        break;
                    }
                    std::string childName;
                    if (!readString(childName)) return false;
                    NbtValue childVal;
                    if (!readPayload(childType, childVal, depth + 1)) return false;
                    comp.insert_or_assign(std::move(childName), std::move(childVal));
                }
                out.storage = std::move(comp);
                return true;
            }
            case NbtTagType::IntArray: {
                uint32_t rawLen = 0;
                if (!readBE32(rawLen)) return false;
                const int32_t len = static_cast<int32_t>(rawLen);
                if (len < 0 || static_cast<size_t>(len) * 4u > m_size - m_cursor) return false;
                std::vector<int32_t> arr(static_cast<size_t>(len));
                for (int32_t i = 0; i < len; ++i) {
                    uint32_t v = 0;
                    if (!readBE32(v)) return false;
                    arr[static_cast<size_t>(i)] = static_cast<int32_t>(v);
                }
                out = NbtValue::makeIntArray(std::move(arr));
                return true;
            }
            case NbtTagType::LongArray: {
                uint32_t rawLen = 0;
                if (!readBE32(rawLen)) return false;
                const int32_t len = static_cast<int32_t>(rawLen);
                if (len < 0 || static_cast<size_t>(len) * 8u > m_size - m_cursor) return false;
                std::vector<int64_t> arr(static_cast<size_t>(len));
                for (int32_t i = 0; i < len; ++i) {
                    uint64_t v = 0;
                    if (!readBE64(v)) return false;
                    arr[static_cast<size_t>(i)] = static_cast<int64_t>(v);
                }
                out = NbtValue::makeLongArray(std::move(arr));
                return true;
            }
        }
        return false;
    }

    const uint8_t* m_data   = nullptr;
    size_t         m_size   = 0;
    size_t         m_cursor = 0;
};

class NbtWriter {
public:
    explicit NbtWriter(std::vector<uint8_t>& out) : m_out(out) {}

    bool writeRoot(const NbtValue& root, const std::string& rootName) {
        const NbtTagType type = root.tagType();
        writeU8(static_cast<uint8_t>(type));
        if (type == NbtTagType::End) return true;
        if (!writeString(rootName)) return false;
        return writePayload(root, 0);
    }

private:
    void writeU8(uint8_t v) { m_out.push_back(v); }

    void writeBE16(uint16_t v) {
        m_out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        m_out.push_back(static_cast<uint8_t>(v & 0xFFu));
    }

    void writeBE32(uint32_t v) {
        m_out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
        m_out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        m_out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        m_out.push_back(static_cast<uint8_t>(v & 0xFFu));
    }

    void writeBE64(uint64_t v) {
        for (int shift = 56; shift >= 0; shift -= 8) {
            m_out.push_back(static_cast<uint8_t>((v >> shift) & 0xFFu));
        }
    }

    bool writeString(const std::string& s) {
        if (s.size() > 65535u) return false;
        writeBE16(static_cast<uint16_t>(s.size()));
        m_out.insert(m_out.end(), s.begin(), s.end());
        return true;
    }

    bool writePayload(const NbtValue& val, int depth) {
        if (depth > MAX_NBT_DEPTH) return false;

        switch (val.tagType()) {
            case NbtTagType::End:
                return true;
            case NbtTagType::Byte:
                writeU8(static_cast<uint8_t>(std::get<int8_t>(val.storage)));
                return true;
            case NbtTagType::Short:
                writeBE16(static_cast<uint16_t>(std::get<int16_t>(val.storage)));
                return true;
            case NbtTagType::Int:
                writeBE32(static_cast<uint32_t>(std::get<int32_t>(val.storage)));
                return true;
            case NbtTagType::Long:
                writeBE64(static_cast<uint64_t>(std::get<int64_t>(val.storage)));
                return true;
            case NbtTagType::Float:
                writeBE32(std::bit_cast<uint32_t>(std::get<float>(val.storage)));
                return true;
            case NbtTagType::Double:
                writeBE64(std::bit_cast<uint64_t>(std::get<double>(val.storage)));
                return true;
            case NbtTagType::ByteArray: {
                const auto& arr = std::get<std::vector<int8_t>>(val.storage);
                writeBE32(static_cast<uint32_t>(arr.size()));
                if (!arr.empty()) {
                    const auto* p = reinterpret_cast<const uint8_t*>(arr.data());
                    m_out.insert(m_out.end(), p, p + arr.size());
                }
                return true;
            }
            case NbtTagType::String:
                return writeString(std::get<std::string>(val.storage));
            case NbtTagType::List: {
                const auto& list = std::get<NbtList>(val.storage);
                const NbtTagType elemType = list.elements.empty() ? NbtTagType::End : list.elemType;
                writeU8(static_cast<uint8_t>(elemType));
                writeBE32(static_cast<uint32_t>(list.elements.size()));
                for (const auto& elem : list.elements) {
                    if (elem.tagType() != elemType) return false;
                    if (!writePayload(elem, depth + 1)) return false;
                }
                return true;
            }
            case NbtTagType::Compound: {
                const auto& comp = std::get<NbtCompound>(val.storage);
                for (const auto& [key, child] : comp) {
                    writeU8(static_cast<uint8_t>(child.tagType()));
                    if (!writeString(key)) return false;
                    if (!writePayload(child, depth + 1)) return false;
                }
                writeU8(static_cast<uint8_t>(NbtTagType::End));
                return true;
            }
            case NbtTagType::IntArray: {
                const auto& arr = std::get<std::vector<int32_t>>(val.storage);
                writeBE32(static_cast<uint32_t>(arr.size()));
                for (int32_t v : arr) {
                    writeBE32(static_cast<uint32_t>(v));
                }
                return true;
            }
            case NbtTagType::LongArray: {
                const auto& arr = std::get<std::vector<int64_t>>(val.storage);
                writeBE32(static_cast<uint32_t>(arr.size()));
                for (int64_t v : arr) {
                    writeBE64(static_cast<uint64_t>(v));
                }
                return true;
            }
        }
        return false;
    }

    std::vector<uint8_t>& m_out;
};

} // namespace

bool zlibDecompress(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& outDst) {
    return inflateStream(src, srcSize, MZ_DEFAULT_WINDOW_BITS, outDst);
}

bool gzipDecompress(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& outDst) {
    outDst.clear();
    if (!src || srcSize < 18u) return false;
    if (src[0] != 0x1Fu || src[1] != 0x8Bu || src[2] != 8u) return false;

    const uint8_t flg = src[3];
    size_t pos = 10u;

    if ((flg & 0x04u) != 0) { // FEXTRA
        if (pos + 2u > srcSize) return false;
        const uint16_t xlen = static_cast<uint16_t>(src[pos] | (static_cast<uint16_t>(src[pos + 1]) << 8));
        pos += 2u + xlen;
        if (pos > srcSize) return false;
    }
    if ((flg & 0x08u) != 0) { // FNAME
        while (pos < srcSize && src[pos] != 0) pos++;
        if (pos >= srcSize) return false;
        pos++;
    }
    if ((flg & 0x10u) != 0) { // FCOMMENT
        while (pos < srcSize && src[pos] != 0) pos++;
        if (pos >= srcSize) return false;
        pos++;
    }
    if ((flg & 0x02u) != 0) { // FHCRC
        pos += 2u;
        if (pos > srcSize) return false;
    }

    if (pos + 8u > srcSize) return false;
    const size_t rawDeflateLen = srcSize - pos - 8u;
    return inflateStream(src + pos, rawDeflateLen, -MZ_DEFAULT_WINDOW_BITS, outDst);
}

bool zlibCompress(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& outDst, int level) {
    outDst.clear();
    if (!src && srcSize > 0) return false;

    mz_ulong bound = mz_compressBound(static_cast<mz_ulong>(srcSize));
    outDst.resize(bound);
    mz_ulong outLen = bound;
    const int res = mz_compress2(outDst.data(), &outLen, src, static_cast<mz_ulong>(srcSize), level);
    if (res != MZ_OK) {
        outDst.clear();
        return false;
    }
    outDst.resize(static_cast<size_t>(outLen));
    return true;
}

bool gzipCompress(const uint8_t* src, size_t srcSize, std::vector<uint8_t>& outDst, int level) {
    outDst.clear();
    if (!src && srcSize > 0) return false;

    mz_stream strm{};
    if (mz_deflateInit2(&strm, level, MZ_DEFLATED, -MZ_DEFAULT_WINDOW_BITS, 8, MZ_DEFAULT_STRATEGY) != MZ_OK) {
        return false;
    }

    const size_t bound = static_cast<size_t>(mz_deflateBound(&strm, static_cast<mz_ulong>(srcSize)));
    outDst.resize(10u + bound + 8u);

    // Standard 10-byte RFC 1952 Gzip header
    outDst[0] = 0x1Fu;
    outDst[1] = 0x8Bu;
    outDst[2] = 0x08u; // deflate
    outDst[3] = 0x00u; // flags
    outDst[4] = 0x00u; // mtime (4 bytes)
    outDst[5] = 0x00u;
    outDst[6] = 0x00u;
    outDst[7] = 0x00u;
    outDst[8] = 0x00u; // xfl
    outDst[9] = 0xFFu; // unknown OS

    strm.next_in   = src;
    strm.avail_in  = static_cast<unsigned int>(srcSize);
    strm.next_out  = outDst.data() + 10u;
    strm.avail_out = static_cast<unsigned int>(bound);

    const int res = mz_deflate(&strm, MZ_FINISH);
    const size_t compressedSize = static_cast<size_t>(strm.total_out);
    mz_deflateEnd(&strm);

    if (res != MZ_STREAM_END) {
        outDst.clear();
        return false;
    }

    const uint32_t crc   = static_cast<uint32_t>(mz_crc32(MZ_CRC32_INIT, src, srcSize));
    const uint32_t isize = static_cast<uint32_t>(srcSize & 0xFFFFFFFFu);

    outDst.resize(10u + compressedSize + 8u);
    uint8_t* trailer = outDst.data() + 10u + compressedSize;
    trailer[0] = static_cast<uint8_t>(crc & 0xFFu);
    trailer[1] = static_cast<uint8_t>((crc >> 8) & 0xFFu);
    trailer[2] = static_cast<uint8_t>((crc >> 16) & 0xFFu);
    trailer[3] = static_cast<uint8_t>((crc >> 24) & 0xFFu);
    trailer[4] = static_cast<uint8_t>(isize & 0xFFu);
    trailer[5] = static_cast<uint8_t>((isize >> 8) & 0xFFu);
    trailer[6] = static_cast<uint8_t>((isize >> 16) & 0xFFu);
    trailer[7] = static_cast<uint8_t>((isize >> 24) & 0xFFu);
    return true;
}

bool parseNbt(const uint8_t* data, size_t size, NbtValue& outRoot, std::string* outRootName) {
    if (!data || size == 0) return false;
    NbtReader reader(data, size);
    return reader.readRoot(outRoot, outRootName);
}

bool writeNbt(const NbtValue& root, std::vector<uint8_t>& outBytes, const std::string& rootName) {
    outBytes.clear();
    outBytes.reserve(1024u);
    NbtWriter writer(outBytes);
    return writer.writeRoot(root, rootName);
}

bool loadNbtFile(const std::filesystem::path& path, NbtValue& outRoot, std::string* outRootName) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open()) {
        return false;
    }

    const std::streamoff sz = in.tellg();
    if (sz <= 0) return false;

    std::vector<uint8_t> fileBytes(static_cast<size_t>(sz));
    in.seekg(0, std::ios::beg);
    in.read(reinterpret_cast<char*>(fileBytes.data()), sz);
    if (!in.good()) return false;

    std::vector<uint8_t> raw;
    if (fileBytes.size() >= 2 && fileBytes[0] == 0x1Fu && fileBytes[1] == 0x8Bu) {
        if (!gzipDecompress(fileBytes.data(), fileBytes.size(), raw)) {
            log::error("loadNbtFile: gzip decompression failed for %s", pathToUtf8(path).c_str());
            return false;
        }
        return parseNbt(raw.data(), raw.size(), outRoot, outRootName);
    }
    if (fileBytes.size() >= 2 && fileBytes[0] == 0x78u &&
        (fileBytes[1] == 0x01u || fileBytes[1] == 0x5Eu || fileBytes[1] == 0x9Cu || fileBytes[1] == 0xDAu)) {
        if (zlibDecompress(fileBytes.data(), fileBytes.size(), raw)) {
            return parseNbt(raw.data(), raw.size(), outRoot, outRootName);
        }
    }

    return parseNbt(fileBytes.data(), fileBytes.size(), outRoot, outRootName);
}

bool saveNbtFileGzip(const std::filesystem::path& path, const NbtValue& root, const std::string& rootName) {
    std::vector<uint8_t> raw;
    if (!writeNbt(root, raw, rootName)) {
        return false;
    }

    std::vector<uint8_t> gz;
    if (!gzipCompress(raw.data(), raw.size(), gz)) {
        return false;
    }

    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    const std::filesystem::path tmpPath = path.parent_path() / (path.filename().wstring() + L".tmp");
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return false;
        out.write(reinterpret_cast<const char*>(gz.data()), static_cast<std::streamsize>(gz.size()));
        out.flush();
        if (!out.good()) return false;
    }

    std::filesystem::rename(tmpPath, path, ec);
    if (ec) {
        std::error_code rmEc;
        std::filesystem::remove(path, rmEc);
        ec.clear();
        std::filesystem::rename(tmpPath, path, ec);
        if (ec) return false;
    }
    return true;
}

} // namespace voxel
