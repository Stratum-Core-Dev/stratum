#include "pack_json.h"
#include "pack_crypto.h"

#include <cstdio>
#include <cstdlib>

namespace stratum::pack {

namespace {

void EscapeJsonString(const std::string& s, std::string& out) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

void DumpJsonRec(const JsonValue& v, std::string& out, int indent, int step) {
    if (v.isNull()) {
        out += "null";
    } else if (v.isBool()) {
        out += v.asBool() ? "true" : "false";
    } else if (std::holds_alternative<int64_t>(v.data)) {
        out += std::to_string(std::get<int64_t>(v.data));
    } else if (std::holds_alternative<uint64_t>(v.data)) {
        out += std::to_string(std::get<uint64_t>(v.data));
    } else if (v.isString()) {
        EscapeJsonString(std::get<std::string>(v.data), out);
    } else if (v.isArray()) {
        const auto& arr = std::get<JsonValue::Array>(v.data);
        if (arr.empty()) { out += "[]"; return; }
        out.push_back('[');
        for (size_t i = 0; i < arr.size(); ++i) {
            if (i > 0) out.push_back(',');
            if (step > 0) { out.push_back('\n'); out.append(static_cast<size_t>(indent + step), ' '); }
            DumpJsonRec(arr[i], out, indent + step, step);
        }
        if (step > 0) { out.push_back('\n'); out.append(static_cast<size_t>(indent), ' '); }
        out.push_back(']');
    } else if (v.isObject()) {
        const auto& obj = std::get<JsonValue::Object>(v.data);
        if (obj.empty()) { out += "{}"; return; }
        out.push_back('{');
        bool first = true;
        for (const auto& kv : obj) {
            if (!first) out.push_back(',');
            first = false;
            if (step > 0) { out.push_back('\n'); out.append(static_cast<size_t>(indent + step), ' '); }
            EscapeJsonString(kv.first, out);
            out += (step > 0) ? ": " : ":";
            DumpJsonRec(kv.second, out, indent + step, step);
        }
        if (step > 0) { out.push_back('\n'); out.append(static_cast<size_t>(indent), ' '); }
        out.push_back('}');
    }
}

struct Parser {
    const std::string& src;
    size_t pos = 0;
    std::string err;

    void skipWs() {
        while (pos < src.size() && (src[pos] == ' ' || src[pos] == '\t' || src[pos] == '\r' || src[pos] == '\n')) ++pos;
    }

    bool parseString(std::string& out) {
        if (pos >= src.size() || src[pos] != '"') { err = "Expected '\"'"; return false; }
        ++pos;
        out.clear();
        while (pos < src.size()) {
            char c = src[pos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos >= src.size()) { err = "Unterminated escape"; return false; }
                char e = src[pos++];
                switch (e) {
                    case '"':  out.push_back('"');  break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/');  break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        if (pos + 4 > src.size()) { err = "Short \\u escape"; return false; }
                        unsigned code = static_cast<unsigned>(std::strtoul(src.substr(pos, 4).c_str(), nullptr, 16));
                        pos += 4;
                        if (code < 0x80) {
                            out.push_back(static_cast<char>(code));
                        } else if (code < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        }
                        break;
                    }
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        err = "Unterminated string";
        return false;
    }

    bool parseValue(JsonValue& out) {
        skipWs();
        if (pos >= src.size()) { err = "Unexpected EOF"; return false; }
        char c = src[pos];
        if (c == '"') {
            std::string s;
            if (!parseString(s)) return false;
            out = JsonValue(std::move(s));
            return true;
        }
        if (c == '{') {
            ++pos;
            JsonValue::Object obj;
            skipWs();
            if (pos < src.size() && src[pos] == '}') { ++pos; out = JsonValue(std::move(obj)); return true; }
            while (pos < src.size()) {
                skipWs();
                std::string k;
                if (!parseString(k)) return false;
                skipWs();
                if (pos >= src.size() || src[pos] != ':') { err = "Expected ':'"; return false; }
                ++pos;
                JsonValue v;
                if (!parseValue(v)) return false;
                obj.emplace(std::move(k), std::move(v));
                skipWs();
                if (pos < src.size() && src[pos] == ',') { ++pos; continue; }
                if (pos < src.size() && src[pos] == '}') { ++pos; out = JsonValue(std::move(obj)); return true; }
                err = "Expected ',' or '}'";
                return false;
            }
            err = "Unterminated object";
            return false;
        }
        if (c == '[') {
            ++pos;
            JsonValue::Array arr;
            skipWs();
            if (pos < src.size() && src[pos] == ']') { ++pos; out = JsonValue(std::move(arr)); return true; }
            while (pos < src.size()) {
                JsonValue v;
                if (!parseValue(v)) return false;
                arr.push_back(std::move(v));
                skipWs();
                if (pos < src.size() && src[pos] == ',') { ++pos; continue; }
                if (pos < src.size() && src[pos] == ']') { ++pos; out = JsonValue(std::move(arr)); return true; }
                err = "Expected ',' or ']'";
                return false;
            }
            err = "Unterminated array";
            return false;
        }
        if (src.compare(pos, 4, "true") == 0)  { pos += 4; out = JsonValue(true); return true; }
        if (src.compare(pos, 5, "false") == 0) { pos += 5; out = JsonValue(false); return true; }
        if (src.compare(pos, 4, "null") == 0)  { pos += 4; out = JsonValue(nullptr); return true; }
        if (c == '-' || (c >= '0' && c <= '9')) {
            size_t start = pos;
            if (src[pos] == '-') ++pos;
            while (pos < src.size() && src[pos] >= '0' && src[pos] <= '9') ++pos;
            std::string numStr = src.substr(start, pos - start);
            if (numStr[0] == '-') out = JsonValue(static_cast<int64_t>(std::strtoll(numStr.c_str(), nullptr, 10)));
            else out = JsonValue(static_cast<uint64_t>(std::strtoull(numStr.c_str(), nullptr, 10)));
            return true;
        }
        err = std::string("Unexpected token at ") + std::to_string(pos);
        return false;
    }
};

} // namespace

std::string SerializeJson(const JsonValue& val, int indentStep) {
    std::string out;
    out.reserve(4096);
    DumpJsonRec(val, out, 0, indentStep);
    out.push_back('\n');
    return out;
}

bool ParseJson(const std::string& input, JsonValue& outVal, std::string& outError) {
    Parser p{input, 0, {}};
    if (!p.parseValue(outVal)) {
        outError = p.err;
        return false;
    }
    return true;
}

bool WriteUtf8File(const std::wstring& path, const std::string& content) {
    EnsureDirectoriesW(ParentDirW(path));
    std::wstring lp = ToLongPathW(path);
    std::wstring tmp = lp + L".stratum.tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    size_t off = 0;
    bool ok = true;
    while (off < content.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(content.size() - off, 16 * 1024 * 1024));
        DWORD wr = 0;
        if (!WriteFile(h, content.data() + off, chunk, &wr, nullptr) || wr == 0) { ok = false; break; }
        off += wr;
    }
    CloseHandle(h);
    if (!ok) { DeleteFileW(tmp.c_str()); return false; }
    if (!MoveFileExW(tmp.c_str(), lp.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

bool ReadUtf8File(const std::wstring& path, std::string& outContent) {
    std::wstring lp = ToLongPathW(path);
    HANDLE h = CreateFileW(lp.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 512LL * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    outContent.resize(static_cast<size_t>(sz.QuadPart));
    size_t off = 0;
    while (off < outContent.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(outContent.size() - off, 16 * 1024 * 1024));
        DWORD rd = 0;
        if (!ReadFile(h, outContent.data() + off, chunk, &rd, nullptr) || rd == 0) break;
        off += rd;
    }
    CloseHandle(h);
    outContent.resize(off);
    if (outContent.size() >= 3 &&
        static_cast<unsigned char>(outContent[0]) == 0xEF &&
        static_cast<unsigned char>(outContent[1]) == 0xBB &&
        static_cast<unsigned char>(outContent[2]) == 0xBF) {
        outContent.erase(0, 3);
    }
    return true;
}

} // namespace stratum::pack
