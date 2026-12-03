#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace stratum::pack {

struct JsonValue {
    using Array  = std::vector<JsonValue>;
    using Object = std::map<std::string, JsonValue>;
    using Variant = std::variant<std::nullptr_t, bool, int64_t, uint64_t, std::string, Array, Object>;

    Variant data{nullptr};

    JsonValue() = default;
    JsonValue(std::nullptr_t) : data(nullptr) {}
    JsonValue(bool b) : data(b) {}
    JsonValue(int64_t v) : data(v) {}
    JsonValue(uint64_t v) : data(v) {}
    JsonValue(int v) : data(static_cast<int64_t>(v)) {}
    JsonValue(const char* s) : data(std::string(s)) {}
    JsonValue(std::string s) : data(std::move(s)) {}
    JsonValue(Array a) : data(std::move(a)) {}
    JsonValue(Object o) : data(std::move(o)) {}

    bool isNull()   const { return std::holds_alternative<std::nullptr_t>(data); }
    bool isBool()   const { return std::holds_alternative<bool>(data); }
    bool isString() const { return std::holds_alternative<std::string>(data); }
    bool isArray()  const { return std::holds_alternative<Array>(data); }
    bool isObject() const { return std::holds_alternative<Object>(data); }

    bool asBool(bool def = false) const {
        return isBool() ? std::get<bool>(data) : def;
    }
    uint64_t asUint64(uint64_t def = 0) const {
        if (std::holds_alternative<uint64_t>(data)) return std::get<uint64_t>(data);
        if (std::holds_alternative<int64_t>(data)) {
            int64_t v = std::get<int64_t>(data);
            return v >= 0 ? static_cast<uint64_t>(v) : def;
        }
        return def;
    }
    std::string asString(const std::string& def = {}) const {
        return isString() ? std::get<std::string>(data) : def;
    }
    const Array& asArray() const {
        static const Array kEmpty;
        return isArray() ? std::get<Array>(data) : kEmpty;
    }
    const Object& asObject() const {
        static const Object kEmpty;
        return isObject() ? std::get<Object>(data) : kEmpty;
    }
    const JsonValue* get(const std::string& key) const {
        if (!isObject()) return nullptr;
        const auto& obj = std::get<Object>(data);
        auto it = obj.find(key);
        return it == obj.end() ? nullptr : &it->second;
    }
};

std::string SerializeJson(const JsonValue& val, int indentStep = 2);
bool ParseJson(const std::string& input, JsonValue& outVal, std::string& outError);

bool WriteUtf8File(const std::wstring& path, const std::string& content);
bool ReadUtf8File(const std::wstring& path, std::string& outContent);

} // namespace stratum::pack
