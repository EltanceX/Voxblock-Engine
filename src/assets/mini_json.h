#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace voxel {

enum class JsonType : uint8_t {
    Null = 0,
    Bool,
    Number,
    String,
    Array,
    Object
};

struct JsonValue;
using JsonArray  = std::vector<JsonValue>;
using JsonObject = std::unordered_map<std::string, JsonValue>;

struct JsonValue {
    using Storage = std::variant<std::monostate, bool, double, std::string, JsonArray, JsonObject>;

    Storage data{};

    JsonValue() = default;
    JsonValue(std::nullptr_t) : data(std::monostate{}) {}
    JsonValue(bool b) : data(b) {}
    JsonValue(double d) : data(d) {}
    JsonValue(int64_t v) : data(static_cast<double>(v)) {}
    JsonValue(std::string s) : data(std::move(s)) {}
    JsonValue(JsonArray a) : data(std::move(a)) {}
    JsonValue(JsonObject o) : data(std::move(o)) {}

    JsonType type() const noexcept {
        return static_cast<JsonType>(data.index());
    }

    bool isNull()   const noexcept { return type() == JsonType::Null; }
    bool isBool()   const noexcept { return type() == JsonType::Bool; }
    bool isNumber() const noexcept { return type() == JsonType::Number; }
    bool isString() const noexcept { return type() == JsonType::String; }
    bool isArray()  const noexcept { return type() == JsonType::Array; }
    bool isObject() const noexcept { return type() == JsonType::Object; }

    bool asBool(bool defaultVal = false) const noexcept {
        return isBool() ? std::get<bool>(data) : defaultVal;
    }

    double asNumber(double defaultVal = 0.0) const noexcept {
        return isNumber() ? std::get<double>(data) : defaultVal;
    }

    int64_t asInt(int64_t defaultVal = 0) const noexcept {
        return isNumber() ? static_cast<int64_t>(std::get<double>(data)) : defaultVal;
    }

    const std::string& asString() const noexcept {
        static const std::string kEmpty;
        return isString() ? std::get<std::string>(data) : kEmpty;
    }

    const JsonArray& asArray() const noexcept {
        static const JsonArray kEmpty;
        return isArray() ? std::get<JsonArray>(data) : kEmpty;
    }

    const JsonObject& asObject() const noexcept {
        static const JsonObject kEmpty;
        return isObject() ? std::get<JsonObject>(data) : kEmpty;
    }

    const JsonValue* find(std::string_view key) const {
        if (!isObject()) return nullptr;
        const auto& obj = std::get<JsonObject>(data);
        auto it = obj.find(std::string(key));
        return (it != obj.end()) ? &it->second : nullptr;
    }

    std::string getString(std::string_view key, std::string_view defaultVal = {}) const {
        const JsonValue* v = find(key);
        return (v && v->isString()) ? v->asString() : std::string(defaultVal);
    }

    int64_t getInt(std::string_view key, int64_t defaultVal = 0) const {
        const JsonValue* v = find(key);
        return (v && v->isNumber()) ? v->asInt(defaultVal) : defaultVal;
    }

    double getNumber(std::string_view key, double defaultVal = 0.0) const {
        const JsonValue* v = find(key);
        return (v && v->isNumber()) ? v->asNumber(defaultVal) : defaultVal;
    }

    bool getBool(std::string_view key, bool defaultVal = false) const {
        const JsonValue* v = find(key);
        return (v && v->isBool()) ? v->asBool(defaultVal) : defaultVal;
    }
};

// Lightweight RFC 8259 JSON parser with optional // and /* */ comment support.
bool parseJson(std::string_view text, JsonValue& outRoot, std::string* outError = nullptr);

} // namespace voxel
