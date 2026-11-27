#include "io/sc_project_xml.h"
#include "core/log.h"
#include "io/world_codec.h"

#include <glm/gtc/quaternion.hpp>
#include <glm/trigonometric.hpp>

#include <charconv>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <vector>

namespace voxel {

namespace {

bool isXmlSpace(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool parseInt32(std::string_view s, int32_t& outVal) noexcept {
    while (!s.empty() && isXmlSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && isXmlSpace(s.back())) s.remove_suffix(1);
    if (s.empty()) return false;
    int32_t v = 0;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || ptr != s.data() + s.size()) return false;
    outVal = v;
    return true;
}

bool parseFloat(std::string_view s, float& outVal) noexcept {
    while (!s.empty() && isXmlSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && isXmlSpace(s.back())) s.remove_suffix(1);
    if (s.empty()) return false;
    float v = 0.0f;
    const auto [ptr, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc{} || ptr != s.data() + s.size() || !std::isfinite(v)) return false;
    outVal = v;
    return true;
}

bool parseVec3(std::string_view s, glm::vec3& outVec) noexcept {
    const size_t c1 = s.find(',');
    if (c1 == std::string_view::npos) return false;
    const size_t c2 = s.find(',', c1 + 1);
    if (c2 == std::string_view::npos) return false;
    float x = 0.0f, y = 0.0f, z = 0.0f;
    if (!parseFloat(s.substr(0, c1), x)) return false;
    if (!parseFloat(s.substr(c1 + 1, c2 - c1 - 1), y)) return false;
    if (!parseFloat(s.substr(c2 + 1), z)) return false;
    outVec = { x, y, z };
    return true;
}

bool parseQuatYawDeg(std::string_view s, float& outYawDeg) noexcept {
    const size_t c1 = s.find(',');
    if (c1 == std::string_view::npos) return false;
    const size_t c2 = s.find(',', c1 + 1);
    if (c2 == std::string_view::npos) return false;
    const size_t c3 = s.find(',', c2 + 1);
    if (c3 == std::string_view::npos) return false;
    float qx = 0.0f, qy = 0.0f, qz = 0.0f, qw = 1.0f;
    if (!parseFloat(s.substr(0, c1), qx)) return false;
    if (!parseFloat(s.substr(c1 + 1, c2 - c1 - 1), qy)) return false;
    if (!parseFloat(s.substr(c2 + 1, c3 - c2 - 1), qz)) return false;
    if (!parseFloat(s.substr(c3 + 1), qw)) return false;

    const glm::quat q(qw, qx, qy, qz);
    const glm::vec3 fwd = q * glm::vec3(0.0f, 0.0f, -1.0f);
    if (fwd.x * fwd.x + fwd.z * fwd.z < 1e-6f) return false;
    outYawDeg = glm::degrees(std::atan2(fwd.z, fwd.x));
    return std::isfinite(outYawDeg);
}

struct XmlAttrSpan {
    std::string_view key;
    std::string_view rawValue;
    size_t           valueStart = 0; // Byte offset in xmlText of attribute value contents (inside quotes)
    size_t           valueLen   = 0;
};

struct XmlToken {
    bool                     isClosing     = false;
    bool                     isSelfClosing = false;
    std::string_view         tagName;
    std::vector<XmlAttrSpan> attrs;
};

struct XmlStackFrame {
    std::string tag;
    std::string nameAttr;
};

// Lightweight forward XML tag scanner (skips declarations, comments, CDATA, and text nodes).
class XmlTagScanner {
public:
    explicit XmlTagScanner(std::string_view text) : m_text(text) {
        // Strip UTF-8 BOM if present
        if (m_text.size() >= 3 &&
            static_cast<unsigned char>(m_text[0]) == 0xEF &&
            static_cast<unsigned char>(m_text[1]) == 0xBB &&
            static_cast<unsigned char>(m_text[2]) == 0xBF) {
            m_pos = 3;
        }
    }

    bool nextTag(XmlToken& out) {
        out.isClosing     = false;
        out.isSelfClosing = false;
        out.tagName       = {};
        out.attrs.clear();

        while (m_pos < m_text.size()) {
            const size_t lt = m_text.find('<', m_pos);
            if (lt == std::string_view::npos) {
                m_pos = m_text.size();
                return false;
            }
            m_pos = lt + 1;
            if (m_pos >= m_text.size()) return false;

            // Processing instruction <? ... ?>
            if (m_text[m_pos] == '?') {
                const size_t end = m_text.find("?>", m_pos + 1);
                if (end == std::string_view::npos) {
                    m_pos = m_text.size();
                    return false;
                }
                m_pos = end + 2;
                continue;
            }

            // Comment <!-- ... --> or CDATA <![CDATA[ ... ]]> or DOCTYPE <! ... >
            if (m_text[m_pos] == '!') {
                if (m_text.substr(m_pos, 3) == "!--") {
                    const size_t end = m_text.find("-->", m_pos + 3);
                    m_pos = (end == std::string_view::npos) ? m_text.size() : (end + 3);
                    continue;
                }
                if (m_text.substr(m_pos, 8) == "![CDATA[") {
                    const size_t end = m_text.find("]]>", m_pos + 8);
                    m_pos = (end == std::string_view::npos) ? m_text.size() : (end + 3);
                    continue;
                }
                const size_t end = m_text.find('>', m_pos + 1);
                m_pos = (end == std::string_view::npos) ? m_text.size() : (end + 1);
                continue;
            }

            if (m_text[m_pos] == '/') {
                out.isClosing = true;
                ++m_pos;
            }

            skipSpaces();
            const size_t nameStart = m_pos;
            while (m_pos < m_text.size() &&
                   !isXmlSpace(m_text[m_pos]) &&
                   m_text[m_pos] != '>' &&
                   m_text[m_pos] != '/') {
                ++m_pos;
            }
            out.tagName = m_text.substr(nameStart, m_pos - nameStart);

            if (out.isClosing) {
                const size_t gt = m_text.find('>', m_pos);
                m_pos = (gt == std::string_view::npos) ? m_text.size() : (gt + 1);
                return !out.tagName.empty();
            }

            // Parse attributes until '>' or '/>'
            while (m_pos < m_text.size()) {
                skipSpaces();
                if (m_pos >= m_text.size()) break;
                if (m_text[m_pos] == '>') {
                    ++m_pos;
                    return !out.tagName.empty();
                }
                if (m_text[m_pos] == '/' && m_pos + 1 < m_text.size() && m_text[m_pos + 1] == '>') {
                    out.isSelfClosing = true;
                    m_pos += 2;
                    return !out.tagName.empty();
                }

                const size_t keyStart = m_pos;
                while (m_pos < m_text.size() &&
                       !isXmlSpace(m_text[m_pos]) &&
                       m_text[m_pos] != '=' &&
                       m_text[m_pos] != '>' &&
                       m_text[m_pos] != '/') {
                    ++m_pos;
                }
                const std::string_view key = m_text.substr(keyStart, m_pos - keyStart);
                skipSpaces();
                if (m_pos >= m_text.size() || m_text[m_pos] != '=') {
                    if (key.empty()) ++m_pos; // Prevent infinite loop on malformed markup
                    continue;
                }
                ++m_pos; // skip '='
                skipSpaces();
                if (m_pos >= m_text.size()) break;

                const char quote = m_text[m_pos];
                if (quote != '"' && quote != '\'') {
                    // Unquoted fallback
                    const size_t vStart = m_pos;
                    while (m_pos < m_text.size() && !isXmlSpace(m_text[m_pos]) && m_text[m_pos] != '>') {
                        ++m_pos;
                    }
                    out.attrs.push_back({ key, m_text.substr(vStart, m_pos - vStart), vStart, m_pos - vStart });
                    continue;
                }

                ++m_pos; // skip opening quote
                const size_t vStart = m_pos;
                const size_t vEnd   = m_text.find(quote, m_pos);
                if (vEnd == std::string_view::npos) {
                    m_pos = m_text.size();
                    return false;
                }
                out.attrs.push_back({ key, m_text.substr(vStart, vEnd - vStart), vStart, vEnd - vStart });
                m_pos = vEnd + 1;
            }
            return !out.tagName.empty();
        }
        return false;
    }

private:
    void skipSpaces() noexcept {
        while (m_pos < m_text.size() && isXmlSpace(m_text[m_pos])) {
            ++m_pos;
        }
    }

    std::string_view m_text;
    size_t           m_pos = 0;
};

const XmlAttrSpan* findAttr(const XmlToken& tok, std::string_view key) noexcept {
    for (const auto& a : tok.attrs) {
        if (a.key == key) return &a;
    }
    return nullptr;
}

bool stackMatches(const std::vector<XmlStackFrame>& stack,
                  std::string_view                  parentTag,
                  std::string_view                  parentNameAttr,
                  std::string_view                  grandParentTag) noexcept {
    if (stack.size() < 2) return false;
    const auto& parent = stack.back();
    const auto& grand  = stack[stack.size() - 2];
    return parent.tag == parentTag &&
           parent.nameAttr == parentNameAttr &&
           grand.tag == grandParentTag;
}

bool isInsidePlayerBody(const std::vector<XmlStackFrame>& stack) noexcept {
    // Expected suffix: Entities -> Entity(MalePlayer|FemalePlayer) -> Values(Body)
    if (stack.size() < 3) return false;
    const auto& body   = stack.back();
    const auto& entity = stack[stack.size() - 2];
    const auto& list   = stack[stack.size() - 3];
    if (body.tag != "Values" || body.nameAttr != "Body") return false;
    if (list.tag != "Entities") return false;
    if (entity.tag != "Entity") return false;
    return entity.nameAttr == "MalePlayer" || entity.nameAttr == "FemalePlayer";
}

bool readWholeFileUtf8(const std::filesystem::path& path, std::string& outText) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream oss;
    oss << ifs.rdbuf();
    outText = oss.str();
    return !outText.empty();
}

bool writeWholeFileAtomic(const std::filesystem::path& path, std::string_view content) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    std::filesystem::path tmpPath = path;
    tmpPath += ".tmp";

    {
        std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            log::error("Failed to open temp file for writing: %s", pathToUtf8(tmpPath).c_str());
            return false;
        }
        ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
        ofs.flush();
        if (!ofs.good()) {
            log::error("Failed writing XML content to: %s", pathToUtf8(tmpPath).c_str());
            return false;
        }
    }

    std::filesystem::rename(tmpPath, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(tmpPath, path, ec);
        if (ec) {
            log::error("Failed atomic rename %s -> %s: %s",
                       pathToUtf8(tmpPath).c_str(),
                       pathToUtf8(path).c_str(),
                       ec.message().c_str());
            std::filesystem::remove(tmpPath, ec);
            return false;
        }
    }
    return true;
}

} // namespace

std::string xmlEscapeAttr(std::string_view text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (char c : text) {
        switch (c) {
            case '&':  out += "&amp;";  break;
            case '<':  out += "&lt;";   break;
            case '>':  out += "&gt;";   break;
            case '"':  out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default:   out.push_back(c); break;
        }
    }
    return out;
}

std::string xmlUnescapeAttr(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '&') {
            const size_t semi = text.find(';', i + 1);
            if (semi != std::string_view::npos && semi - i <= 10) {
                const std::string_view ent = text.substr(i + 1, semi - i - 1);
                if (ent == "amp") {
                    out.push_back('&');
                    i = semi;
                    continue;
                }
                if (ent == "lt") {
                    out.push_back('<');
                    i = semi;
                    continue;
                }
                if (ent == "gt") {
                    out.push_back('>');
                    i = semi;
                    continue;
                }
                if (ent == "quot") {
                    out.push_back('"');
                    i = semi;
                    continue;
                }
                if (ent == "apos") {
                    out.push_back('\'');
                    i = semi;
                    continue;
                }
                if (!ent.empty() && ent[0] == '#') {
                    uint32_t cp = 0;
                    int base = 10;
                    std::string_view digits = ent.substr(1);
                    if (!digits.empty() && (digits[0] == 'x' || digits[0] == 'X')) {
                        base = 16;
                        digits.remove_prefix(1);
                    }
                    const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), cp, base);
                    if (ec == std::errc{} && ptr == digits.data() + digits.size() && cp > 0 && cp <= 0x10FFFFu) {
                        if (cp < 0x80u) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp < 0x800u) {
                            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                        } else if (cp < 0x10000u) {
                            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                        } else {
                            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
                            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                        }
                        i = semi;
                        continue;
                    }
                }
            }
        }
        out.push_back(text[i]);
    }
    return out;
}

bool parseScProjectXml(std::string_view xmlText, ScProjectMeta& outMeta) {
    outMeta = ScProjectMeta{};
    XmlTagScanner scanner(xmlText);
    XmlToken tok;
    std::vector<XmlStackFrame> stack;
    bool foundProjectRoot = false;
    bool hasFallbackPlayerSpawn = false;
    glm::vec3 fallbackPlayerSpawn{};

    while (scanner.nextTag(tok)) {
        if (tok.isClosing) {
            for (size_t i = stack.size(); i > 0; --i) {
                if (stack[i - 1].tag == tok.tagName) {
                    stack.resize(i - 1);
                    break;
                }
            }
            continue;
        }

        const XmlAttrSpan* nameSpan  = findAttr(tok, "Name");
        const XmlAttrSpan* valueSpan = findAttr(tok, "Value");

        if (stack.empty() && tok.tagName == "Project") {
            foundProjectRoot = true;
            if (const auto* ver = findAttr(tok, "Version")) {
                outMeta.version = xmlUnescapeAttr(ver->rawValue);
            }
            if (const auto* api = findAttr(tok, "APIVersion")) {
                outMeta.apiVersion = xmlUnescapeAttr(api->rawValue);
            }
        } else if (tok.tagName == "Value" && nameSpan && valueSpan) {
            const std::string_view valName = nameSpan->rawValue;
            const std::string_view rawVal  = valueSpan->rawValue;

            if (stackMatches(stack, "Values", "GameInfo", "Subsystems")) {
                if (valName == "WorldName") {
                    outMeta.worldName = xmlUnescapeAttr(rawVal);
                } else if (valName == "WorldSeed") {
                    parseInt32(rawVal, outMeta.worldSeed);
                } else if (valName == "TerrainLevel") {
                    parseInt32(rawVal, outMeta.terrainLevel);
                } else if (valName == "GameMode") {
                    outMeta.gameMode = xmlUnescapeAttr(rawVal);
                } else if (valName == "TerrainGenerationMode") {
                    outMeta.terrainGenMode = xmlUnescapeAttr(rawVal);
                }
            } else if (stackMatches(stack, "Values", "Players", "Subsystems")) {
                if (valName == "GlobalSpawnPosition") {
                    if (parseVec3(rawVal, outMeta.globalSpawnPos)) {
                        outMeta.hasGlobalSpawnPos = true;
                    }
                }
            } else if (valName == "SpawnPosition" && stack.size() >= 4 &&
                       stack[stack.size() - 2].tag == "Values" &&
                       stack[stack.size() - 2].nameAttr == "Players" &&
                       stack[stack.size() - 3].tag == "Values" &&
                       stack[stack.size() - 3].nameAttr == "Players") {
                if (!hasFallbackPlayerSpawn && parseVec3(rawVal, fallbackPlayerSpawn)) {
                    hasFallbackPlayerSpawn = true;
                }
            } else if (isInsidePlayerBody(stack)) {
                if (valName == "Position" && !outMeta.hasPlayerPos) {
                    if (parseVec3(rawVal, outMeta.playerPos)) {
                        outMeta.hasPlayerPos = true;
                    }
                } else if (valName == "Rotation" && !outMeta.hasPlayerRotation) {
                    if (parseQuatYawDeg(rawVal, outMeta.playerYawDeg)) {
                        outMeta.hasPlayerRotation = true;
                    }
                }
            }
        }

        if (!tok.isSelfClosing) {
            stack.push_back({
                std::string(tok.tagName),
                nameSpan ? xmlUnescapeAttr(nameSpan->rawValue) : std::string{}
            });
        }
    }

    if (!foundProjectRoot) {
        return false;
    }

    if (!outMeta.hasGlobalSpawnPos && hasFallbackPlayerSpawn) {
        outMeta.globalSpawnPos    = fallbackPlayerSpawn;
        outMeta.hasGlobalSpawnPos = true;
    }
    if (!outMeta.hasPlayerPos && outMeta.hasGlobalSpawnPos) {
        outMeta.playerPos = outMeta.globalSpawnPos;
    }
    return true;
}

bool loadScProjectXml(const std::filesystem::path& projectXmlPath, ScProjectMeta& outMeta) {
    std::string text;
    if (!readWholeFileUtf8(projectXmlPath, text)) {
        return false;
    }
    return parseScProjectXml(text, outMeta);
}

std::string buildStandaloneScProjectXml(const ScStandaloneProjectParams& params) {
    char spawnBuf[96];
    std::snprintf(spawnBuf, sizeof(spawnBuf), "%.2f,%.2f,%.2f",
                  static_cast<double>(params.spawnPos.x),
                  static_cast<double>(params.spawnPos.y),
                  static_cast<double>(params.spawnPos.z));

    const std::string escName = xmlEscapeAttr(params.worldName.empty() ? "VoxelEngine_SC" : params.worldName);
    const std::string escMode = xmlEscapeAttr(params.gameMode.empty() ? "Creative" : params.gameMode);
    const std::string escGen  = xmlEscapeAttr(params.terrainGenMode.empty() ? "Continent" : params.terrainGenMode);

    std::string xml;
    xml.reserve(2400);
    xml += "<Project Guid=\"9e9a67f8-79df-4d05-8cfa-61bd8095661e\" Name=\"GameProject\" Version=\"2.4\" APIVersion=\"1.9.5.1\">\n";
    xml += "  <Subsystems>\n";
    xml += "    <Values Name=\"GameInfo\">\n";
    xml += "      <Value Name=\"WorldName\" Type=\"string\" Value=\"" + escName + "\" />\n";
    xml += "      <Value Name=\"OriginalSerializationVersion\" Type=\"string\" Value=\"2.4\" />\n";
    xml += "      <Value Name=\"GameMode\" Type=\"Game.GameMode\" Value=\"" + escMode + "\" />\n";
    xml += "      <Value Name=\"EnvironmentBehaviorMode\" Type=\"Game.EnvironmentBehaviorMode\" Value=\"Living\" />\n";
    xml += "      <Value Name=\"TimeOfDayMode\" Type=\"Game.TimeOfDayMode\" Value=\"Changing\" />\n";
    xml += "      <Value Name=\"AreSeasonsChanging\" Type=\"bool\" Value=\"True\" />\n";
    xml += "      <Value Name=\"YearDays\" Type=\"float\" Value=\"24\" />\n";
    xml += "      <Value Name=\"TimeOfYear\" Type=\"float\" Value=\"0.125\" />\n";
    xml += "      <Value Name=\"AreWeatherEffectsEnabled\" Type=\"bool\" Value=\"True\" />\n";
    xml += "      <Value Name=\"IsAdventureRespawnAllowed\" Type=\"bool\" Value=\"True\" />\n";
    xml += "      <Value Name=\"AreAdventureSurvivalMechanicsEnabled\" Type=\"bool\" Value=\"True\" />\n";
    xml += "      <Value Name=\"AreSupernaturalCreaturesEnabled\" Type=\"bool\" Value=\"True\" />\n";
    xml += "      <Value Name=\"IsFriendlyFireEnabled\" Type=\"bool\" Value=\"True\" />\n";
    xml += "      <Value Name=\"WorldSeedString\" Type=\"string\" Value=\"\" />\n";
    xml += "      <Value Name=\"TerrainGenerationMode\" Type=\"Game.TerrainGenerationMode\" Value=\"" + escGen + "\" />\n";
    xml += "      <Value Name=\"IslandSize\" Type=\"Vector2\" Value=\"400,400\" />\n";
    xml += "      <Value Name=\"TerrainLevel\" Type=\"int\" Value=\"" + std::to_string(params.terrainLevel) + "\" />\n";
    xml += "      <Value Name=\"ShoreRoughness\" Type=\"float\" Value=\"0.5\" />\n";
    xml += "      <Value Name=\"TerrainBlockIndex\" Type=\"int\" Value=\"8\" />\n";
    xml += "      <Value Name=\"TerrainOceanBlockIndex\" Type=\"int\" Value=\"18\" />\n";
    xml += "      <Value Name=\"TemperatureOffset\" Type=\"float\" Value=\"0\" />\n";
    xml += "      <Value Name=\"HumidityOffset\" Type=\"float\" Value=\"0\" />\n";
    xml += "      <Value Name=\"SeaLevelOffset\" Type=\"int\" Value=\"0\" />\n";
    xml += "      <Value Name=\"BiomeSize\" Type=\"float\" Value=\"1\" />\n";
    xml += "      <Value Name=\"StartingPositionMode\" Type=\"Game.StartingPositionMode\" Value=\"Easy\" />\n";
    xml += "      <Value Name=\"BlockTextureName\" Type=\"string\" Value=\"\" />\n";
    xml += "      <Values Name=\"Palette\">\n";
    xml += "        <Value Name=\"Colors\" Type=\"string\" Value=\";;;;;;;;;;;;;;;\" />\n";
    xml += "        <Value Name=\"Names\" Type=\"string\" Value=\"White;Light Cyan;Pink;Light Blue;Yellow;Light Green;Salmon;Light Gray;Gray;Cyan;Purple;Blue;Brown;Green;Red;Black\" />\n";
    xml += "      </Values>\n";
    xml += "      <Value Name=\"WorldSeed\" Type=\"int\" Value=\"" + std::to_string(params.worldSeed) + "\" />\n";
    xml += "    </Values>\n";
    xml += "    <Values Name=\"Players\">\n";
    xml += "      <Value Name=\"GlobalSpawnPosition\" Type=\"Vector3\" Value=\"" + std::string(spawnBuf) + "\" />\n";
    xml += "      <Values Name=\"Players\" />\n";
    xml += "    </Values>\n";
    xml += "  </Subsystems>\n";
    xml += "</Project>\n";
    return xml;
}

bool writeStandaloneScProjectXml(const std::filesystem::path&     projectXmlPath,
                                 const ScStandaloneProjectParams& params) {
    const std::string xml = buildStandaloneScProjectXml(params);
    return writeWholeFileAtomic(projectXmlPath, xml);
}

bool patchScProjectXmlWorldName(std::string_view originalXml,
                                std::string_view newWorldName,
                                std::string&     outXml) {
    XmlTagScanner scanner(originalXml);
    XmlToken tok;
    std::vector<XmlStackFrame> stack;

    while (scanner.nextTag(tok)) {
        if (tok.isClosing) {
            for (size_t i = stack.size(); i > 0; --i) {
                if (stack[i - 1].tag == tok.tagName) {
                    stack.resize(i - 1);
                    break;
                }
            }
            continue;
        }

        const XmlAttrSpan* nameSpan  = findAttr(tok, "Name");
        const XmlAttrSpan* valueSpan = findAttr(tok, "Value");

        if (tok.tagName == "Value" && nameSpan && valueSpan &&
            nameSpan->rawValue == "WorldName" &&
            stackMatches(stack, "Values", "GameInfo", "Subsystems")) {
            const std::string escaped = xmlEscapeAttr(newWorldName);
            outXml.clear();
            outXml.reserve(originalXml.size() - valueSpan->valueLen + escaped.size());
            outXml.append(originalXml.substr(0, valueSpan->valueStart));
            outXml.append(escaped);
            outXml.append(originalXml.substr(valueSpan->valueStart + valueSpan->valueLen));
            return true;
        }

        if (!tok.isSelfClosing) {
            stack.push_back({
                std::string(tok.tagName),
                nameSpan ? xmlUnescapeAttr(nameSpan->rawValue) : std::string{}
            });
        }
    }

    return false;
}

bool patchScProjectXmlFile(const std::filesystem::path& srcProjectXml,
                           const std::filesystem::path& dstProjectXml,
                           std::string_view             newWorldName) {
    std::string original;
    if (!readWholeFileUtf8(srcProjectXml, original)) {
        log::error("Failed to read source SC Project.xml: %s", pathToUtf8(srcProjectXml).c_str());
        return false;
    }

    std::string patched;
    if (!patchScProjectXmlWorldName(original, newWorldName, patched)) {
        log::warn("GameInfo/WorldName not found in %s; copying Project.xml unchanged",
                  pathToUtf8(srcProjectXml).c_str());
        patched = std::move(original);
    }

    return writeWholeFileAtomic(dstProjectXml, patched);
}

} // namespace voxel
