#include "assets/mini_json.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace voxel {

namespace {

constexpr int MAX_JSON_DEPTH = 128;

void appendUtf8CodePoint(std::string& out, uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | ((cp >> 6) & 0x1Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | ((cp >> 12) & 0x0Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0x10FFFFu) {
        out.push_back(static_cast<char>(0xF0u | ((cp >> 18) & 0x07u)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        // Replacement character U+FFFD
        out.append("\xEF\xBF\xBD");
    }
}

class JsonParser {
public:
    explicit JsonParser(std::string_view src) : m_src(src) {
        // Skip optional UTF-8 BOM
        if (m_src.size() >= 3 &&
            static_cast<uint8_t>(m_src[0]) == 0xEF &&
            static_cast<uint8_t>(m_src[1]) == 0xBB &&
            static_cast<uint8_t>(m_src[2]) == 0xBF) {
            m_pos = 3;
        }
    }

    bool parse(JsonValue& outRoot) {
        skipWhitespaceAndComments();
        if (!parseValue(outRoot, 0)) {
            return false;
        }
        skipWhitespaceAndComments();
        if (m_pos != m_src.size()) {
            return setError("Unexpected trailing characters after JSON root");
        }
        return true;
    }

    const std::string& error() const noexcept { return m_error; }

private:
    bool setError(const char* msg) {
        if (m_error.empty()) {
            char buf[256];
            std::snprintf(buf, sizeof(buf), "JSON error at line %d, col %d: %s", m_line, m_col, msg);
            m_error = buf;
        }
        return false;
    }

    bool eof() const noexcept { return m_pos >= m_src.size(); }

    char peek() const noexcept { return eof() ? '\0' : m_src[m_pos]; }

    char advance() noexcept {
        if (eof()) return '\0';
        const char c = m_src[m_pos++];
        if (c == '\n') {
            ++m_line;
            m_col = 1;
        } else {
            ++m_col;
        }
        return c;
    }

    void skipWhitespaceAndComments() {
        while (!eof()) {
            const char c = peek();
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                advance();
                continue;
            }
            if (c == '/' && (m_pos + 1 < m_src.size())) {
                const char next = m_src[m_pos + 1];
                if (next == '/') {
                    advance();
                    advance();
                    while (!eof() && peek() != '\n') {
                        advance();
                    }
                    continue;
                }
                if (next == '*') {
                    advance();
                    advance();
                    while (!eof()) {
                        if (peek() == '*' && (m_pos + 1 < m_src.size()) && m_src[m_pos + 1] == '/') {
                            advance();
                            advance();
                            break;
                        }
                        advance();
                    }
                    continue;
                }
            }
            break;
        }
    }

    bool parseValue(JsonValue& out, int depth) {
        if (depth > MAX_JSON_DEPTH) {
            return setError("Maximum JSON nesting depth exceeded");
        }
        skipWhitespaceAndComments();
        if (eof()) {
            return setError("Unexpected end of input");
        }
        const char c = peek();
        if (c == '{') return parseObject(out, depth + 1);
        if (c == '[') return parseArray(out, depth + 1);
        if (c == '"') {
            std::string s;
            if (!parseString(s)) return false;
            out = JsonValue(std::move(s));
            return true;
        }
        if (c == 't') return parseLiteral("true", JsonValue(true), out);
        if (c == 'f') return parseLiteral("false", JsonValue(false), out);
        if (c == 'n') return parseLiteral("null", JsonValue(nullptr), out);
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber(out);
        return setError("Unexpected token");
    }

    bool parseLiteral(std::string_view lit, JsonValue val, JsonValue& out) {
        if (m_src.substr(m_pos, lit.size()) != lit) {
            return setError("Invalid literal");
        }
        for (size_t i = 0; i < lit.size(); ++i) {
            advance();
        }
        out = std::move(val);
        return true;
    }

    bool parseHex4(uint32_t& outVal) {
        outVal = 0;
        for (int i = 0; i < 4; ++i) {
            if (eof()) return setError("Truncated \\uXXXX escape");
            const char c = advance();
            uint32_t d = 0;
            if (c >= '0' && c <= '9')      d = static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') d = static_cast<uint32_t>(10 + (c - 'a'));
            else if (c >= 'A' && c <= 'F') d = static_cast<uint32_t>(10 + (c - 'A'));
            else return setError("Invalid hex digit in \\uXXXX escape");
            outVal = (outVal << 4) | d;
        }
        return true;
    }

    bool parseString(std::string& out) {
        if (advance() != '"') {
            return setError("Expected '\"'");
        }
        out.clear();
        while (!eof()) {
            const char c = advance();
            if (c == '"') {
                return true;
            }
            if (static_cast<uint8_t>(c) < 0x20u) {
                return setError("Unescaped control character in string");
            }
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (eof()) {
                return setError("Unterminated escape sequence");
            }
            const char esc = advance();
            switch (esc) {
                case '"':  out.push_back('"');  break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/');  break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    uint32_t u1 = 0;
                    if (!parseHex4(u1)) return false;
                    // Handle UTF-16 surrogate pair
                    if (u1 >= 0xD800u && u1 <= 0xDBFFu) {
                        if (m_pos + 1 < m_src.size() && m_src[m_pos] == '\\' && m_src[m_pos + 1] == 'u') {
                            advance();
                            advance();
                            uint32_t u2 = 0;
                            if (!parseHex4(u2)) return false;
                            if (u2 >= 0xDC00u && u2 <= 0xDFFFu) {
                                const uint32_t cp = 0x10000u + (((u1 - 0xD800u) << 10) | (u2 - 0xDC00u));
                                appendUtf8CodePoint(out, cp);
                                break;
                            }
                        }
                        return setError("Invalid UTF-16 surrogate pair in string");
                    }
                    appendUtf8CodePoint(out, u1);
                    break;
                }
                default:
                    return setError("Unknown escape character in string");
            }
        }
        return setError("Unterminated string");
    }

    bool parseNumber(JsonValue& out) {
        const size_t start = m_pos;
        if (peek() == '-') advance();
        if (eof()) return setError("Invalid number");

        if (peek() == '0') {
            advance();
        } else if (peek() >= '1' && peek() <= '9') {
            while (!eof() && peek() >= '0' && peek() <= '9') advance();
        } else {
            return setError("Invalid number syntax");
        }

        if (!eof() && peek() == '.') {
            advance();
            if (eof() || peek() < '0' || peek() > '9') {
                return setError("Expected digit after decimal point");
            }
            while (!eof() && peek() >= '0' && peek() <= '9') advance();
        }

        if (!eof() && (peek() == 'e' || peek() == 'E')) {
            advance();
            if (!eof() && (peek() == '+' || peek() == '-')) advance();
            if (eof() || peek() < '0' || peek() > '9') {
                return setError("Expected digit in exponent");
            }
            while (!eof() && peek() >= '0' && peek() <= '9') advance();
        }

        const std::string_view slice = m_src.substr(start, m_pos - start);
        double val = 0.0;
        const auto res = std::from_chars(slice.data(), slice.data() + slice.size(), val);
        if (res.ec != std::errc{} || !std::isfinite(val)) {
            return setError("Number out of range");
        }
        out = JsonValue(val);
        return true;
    }

    bool parseArray(JsonValue& out, int depth) {
        advance(); // '['
        JsonArray arr;
        skipWhitespaceAndComments();
        if (!eof() && peek() == ']') {
            advance();
            out = JsonValue(std::move(arr));
            return true;
        }
        while (!eof()) {
            JsonValue elem;
            if (!parseValue(elem, depth)) return false;
            arr.push_back(std::move(elem));
            skipWhitespaceAndComments();
            if (eof()) return setError("Unterminated array");
            const char c = peek();
            if (c == ',') {
                advance();
                skipWhitespaceAndComments();
                continue;
            }
            if (c == ']') {
                advance();
                out = JsonValue(std::move(arr));
                return true;
            }
            return setError("Expected ',' or ']' in array");
        }
        return setError("Unterminated array");
    }

    bool parseObject(JsonValue& out, int depth) {
        advance(); // '{'
        JsonObject obj;
        skipWhitespaceAndComments();
        if (!eof() && peek() == '}') {
            advance();
            out = JsonValue(std::move(obj));
            return true;
        }
        while (!eof()) {
            skipWhitespaceAndComments();
            if (eof() || peek() != '"') {
                return setError("Expected string key in object");
            }
            std::string key;
            if (!parseString(key)) return false;
            skipWhitespaceAndComments();
            if (eof() || advance() != ':') {
                return setError("Expected ':' after object key");
            }
            JsonValue val;
            if (!parseValue(val, depth)) return false;
            obj[std::move(key)] = std::move(val);
            skipWhitespaceAndComments();
            if (eof()) return setError("Unterminated object");
            const char c = peek();
            if (c == ',') {
                advance();
                skipWhitespaceAndComments();
                continue;
            }
            if (c == '}') {
                advance();
                out = JsonValue(std::move(obj));
                return true;
            }
            return setError("Expected ',' or '}' in object");
        }
        return setError("Unterminated object");
    }

    std::string_view m_src;
    size_t           m_pos  = 0;
    int              m_line = 1;
    int              m_col  = 1;
    std::string      m_error;
};

} // namespace

bool parseJson(std::string_view text, JsonValue& outRoot, std::string* outError) {
    JsonParser parser(text);
    JsonValue  root;
    if (!parser.parse(root)) {
        if (outError) *outError = parser.error();
        return false;
    }
    outRoot = std::move(root);
    return true;
}

} // namespace voxel
