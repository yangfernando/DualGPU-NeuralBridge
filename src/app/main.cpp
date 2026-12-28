#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <objbase.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "WebView2.h"
#include "resource.h"
#include "../common/xproc_shared.h"

#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "version.lib")

// ============================================================================
// Constants & Window Messages
// ============================================================================
static constexpr wchar_t kWindowTitle[]     = L"DualGPU NeuralBridge";
static constexpr wchar_t kWindowClass[]     = L"DualGPUNeuralBridgeWnd";
static constexpr char    kAppVersion[]      = "0.6.1";
static constexpr int     kInitWidthDip      = 1160;
static constexpr int     kInitHeightDip     = 760;
static constexpr int     kMinWidthDip       = 960;
static constexpr int     kMinHeightDip      = 640;
static constexpr UINT_PTR kTelemetryTimerId = 1001;
static constexpr UINT    WM_APP_RPC         = WM_APP + 101;
static constexpr UINT    WM_APP_WEBVIEW_ERR = WM_APP + 102;

// ============================================================================
// RAII Helpers
// ============================================================================
template <typename T>
struct ComPtr {
    T* p = nullptr;
    ComPtr() = default;
    explicit ComPtr(T* ptr) : p(ptr) {}
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ComPtr(ComPtr&& o) noexcept : p(o.p) { o.p = nullptr; }
    ComPtr& operator=(ComPtr&& o) noexcept {
        if (this != &o) { Reset(); p = o.p; o.p = nullptr; }
        return *this;
    }
    ~ComPtr() { Reset(); }
    void Reset() {
        if (p) { p->Release(); p = nullptr; }
    }
    T** Put() { Reset(); return &p; }
    T* Get() const { return p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};

struct UniqueHandle {
    HANDLE h = nullptr;
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE handle) : h(handle) {}
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& o) noexcept : h(o.h) { o.h = nullptr; }
    UniqueHandle& operator=(UniqueHandle&& o) noexcept {
        if (this != &o) { Close(); h = o.h; o.h = nullptr; }
        return *this;
    }
    ~UniqueHandle() { Close(); }
    void Close() {
        if (h && h != INVALID_HANDLE_VALUE) { CloseHandle(h); }
        h = nullptr;
    }
    bool Valid() const { return h != nullptr && h != INVALID_HANDLE_VALUE; }
};

struct UniqueRegKey {
    HKEY k = nullptr;
    UniqueRegKey() = default;
    UniqueRegKey(const UniqueRegKey&) = delete;
    UniqueRegKey& operator=(const UniqueRegKey&) = delete;
    ~UniqueRegKey() { Close(); }
    void Close() {
        if (k) { RegCloseKey(k); k = nullptr; }
    }
};

// ============================================================================
// UTF-8 / UTF-16 & String Utilities
// ============================================================================
static std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out((size_t)len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &out[0], len, nullptr, nullptr);
    return out;
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out((size_t)len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], len);
    return out;
}

static std::string ToLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    }
    return s;
}

static std::wstring ToLowerWide(std::wstring s) {
    for (wchar_t& c : s) c = (wchar_t)towlower(c);
    return s;
}

static std::wstring TrimTrailingSlashes(std::wstring p) {
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) {
        p.pop_back();
    }
    if (p.size() == 2 && p[1] == L':') p.push_back(L'\\');
    return p;
}

static std::wstring JoinPath(const std::wstring& dir, const std::wstring& leaf) {
    if (dir.empty()) return leaf;
    if (dir.back() == L'\\' || dir.back() == L'/') return dir + leaf;
    return dir + L"\\" + leaf;
}

static std::wstring GetParentDir(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return {};
    if (pos == 2 && path.size() >= 3 && path[1] == L':') return path.substr(0, 3);
    return path.substr(0, pos);
}

static std::wstring GetBaseName(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? path : path.substr(pos + 1);
}

static bool FileExistsW(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static bool DirExistsW(const std::wstring& p) {
    if (p.empty()) return false;
    DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static bool EnsureDirRecursiveW(const std::wstring& dir) {
    if (dir.empty()) return false;
    if (DirExistsW(dir)) return true;
    int res = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return res == ERROR_SUCCESS || res == ERROR_ALREADY_EXISTS || DirExistsW(dir);
}

static int ClampInt(int v, int lo, int hi) {
    return (v < lo) ? lo : ((v > hi) ? hi : v);
}

static std::wstring GetExeDirW() {
    wchar_t buf[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) return L".";
    return GetParentDir(std::wstring(buf, n));
}

static std::string FormatHex8(uint32_t v) {
    char buf[16] = {};
    _snprintf_s(buf, _TRUNCATE, "%08X", v);
    return buf;
}

static std::string FormatHexPrefixed8(uint32_t v) {
    char buf[16] = {};
    _snprintf_s(buf, _TRUNCATE, "0x%08X", v);
    return buf;
}

// ============================================================================
// Self-Contained JSON Parser & Serializer (Full UTF-8 / \uXXXX / Surrogates)
// ============================================================================
struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolVal = false;
    double numVal = 0.0;
    int64_t intVal = 0;
    bool isInteger = false;
    std::string strVal;
    std::vector<JsonValue> arrVal;
    std::vector<std::pair<std::string, JsonValue>> objVal;

    static JsonValue MakeNull() { return JsonValue{}; }
    static JsonValue MakeBool(bool b) { JsonValue v; v.type = Type::Bool; v.boolVal = b; return v; }
    static JsonValue MakeInt(int64_t i) { JsonValue v; v.type = Type::Number; v.intVal = i; v.numVal = (double)i; v.isInteger = true; return v; }
    static JsonValue MakeUInt(uint64_t u) { JsonValue v; v.type = Type::Number; v.intVal = (int64_t)u; v.numVal = (double)u; v.isInteger = (u <= (uint64_t)INT64_MAX); return v; }
    static JsonValue MakeDouble(double d) { JsonValue v; v.type = Type::Number; v.numVal = std::isfinite(d) ? d : 0.0; v.intVal = (int64_t)v.numVal; v.isInteger = false; return v; }
    static JsonValue MakeString(std::string s) { JsonValue v; v.type = Type::String; v.strVal = std::move(s); return v; }
    static JsonValue MakeWideString(const std::wstring& ws) { return MakeString(WideToUtf8(ws)); }
    static JsonValue MakeArray() { JsonValue v; v.type = Type::Array; return v; }
    static JsonValue MakeObject() { JsonValue v; v.type = Type::Object; return v; }

    void Push(JsonValue item) {
        if (type != Type::Array) type = Type::Array;
        arrVal.push_back(std::move(item));
    }

    void Set(const std::string& key, JsonValue val) {
        if (type != Type::Object) type = Type::Object;
        for (auto& kv : objVal) {
            if (kv.first == key) { kv.second = std::move(val); return; }
        }
        objVal.emplace_back(key, std::move(val));
    }

    const JsonValue* Find(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        for (const auto& kv : objVal) {
            if (kv.first == key) return &kv.second;
        }
        return nullptr;
    }

    std::string GetString(const std::string& key, const std::string& def = "") const {
        const JsonValue* v = Find(key);
        if (!v) return def;
        if (v->type == Type::String) return v->strVal;
        return def;
    }

    std::wstring GetWideString(const std::string& key, const std::wstring& def = L"") const {
        const JsonValue* v = Find(key);
        if (!v || v->type != Type::String) return def;
        return Utf8ToWide(v->strVal);
    }

    int64_t GetInt(const std::string& key, int64_t def = 0) const {
        const JsonValue* v = Find(key);
        if (!v) return def;
        if (v->type == Type::Number) return v->isInteger ? v->intVal : (int64_t)std::llround(v->numVal);
        if (v->type == Type::Bool) return v->boolVal ? 1 : 0;
        if (v->type == Type::String && !v->strVal.empty()) {
            char* end = nullptr;
            long long parsed = _strtoi64(v->strVal.c_str(), &end, 0);
            if (end != v->strVal.c_str()) return (int64_t)parsed;
        }
        return def;
    }

    double GetDouble(const std::string& key, double def = 0.0) const {
        const JsonValue* v = Find(key);
        if (!v) return def;
        if (v->type == Type::Number) return v->numVal;
        if (v->type == Type::Bool) return v->boolVal ? 1.0 : 0.0;
        if (v->type == Type::String && !v->strVal.empty()) {
            char* end = nullptr;
            double parsed = std::strtod(v->strVal.c_str(), &end);
            if (end != v->strVal.c_str() && std::isfinite(parsed)) return parsed;
        }
        return def;
    }

    bool GetBool(const std::string& key, bool def = false) const {
        const JsonValue* v = Find(key);
        if (!v) return def;
        if (v->type == Type::Bool) return v->boolVal;
        if (v->type == Type::Number) return v->numVal != 0.0;
        if (v->type == Type::String) {
            std::string lo = ToLowerAscii(v->strVal);
            if (lo == "true" || lo == "1" || lo == "yes") return true;
            if (lo == "false" || lo == "0" || lo == "no") return false;
        }
        return def;
    }

    static std::string EscapeString(const std::string& s) {
        std::string out;
        out.reserve(s.size() + 8);
        out.push_back('"');
        for (unsigned char c : s) {
            switch (c) {
                case '"':  out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                default:
                    if (c < 0x20) {
                        char hex[8] = {};
                        _snprintf_s(hex, _TRUNCATE, "\\u%04X", (unsigned)c);
                        out += hex;
                    } else {
                        out.push_back((char)c);
                    }
                    break;
            }
        }
        out.push_back('"');
        return out;
    }

    std::string Dump(int indent = -1, int level = 0) const {
        std::string out;
        DumpTo(out, indent, level);
        return out;
    }

    void DumpTo(std::string& out, int indent = -1, int level = 0) const {
        switch (type) {
            case Type::Null:
                out += "null";
                break;
            case Type::Bool:
                out += (boolVal ? "true" : "false");
                break;
            case Type::Number:
                if (isInteger) {
                    char buf[32] = {};
                    _snprintf_s(buf, _TRUNCATE, "%lld", (long long)intVal);
                    out += buf;
                } else if (!std::isfinite(numVal)) {
                    out += "0";
                } else {
                    // Format floating point cleanly without trailing noise
                    double rounded = std::round(numVal);
                    if (std::abs(numVal - rounded) < 1e-9 && std::abs(rounded) < 1e15) {
                        char buf[64] = {};
                        _snprintf_s(buf, _TRUNCATE, "%.1f", numVal);
                        // Keep integer-like doubles or trim trailing zeros safely
                        if (std::abs(numVal) < 1e12 && numVal == rounded) {
                            _snprintf_s(buf, _TRUNCATE, "%lld", (long long)rounded);
                        } else {
                            _snprintf_s(buf, _TRUNCATE, "%.6g", numVal);
                        }
                        out += buf;
                    } else {
                        char buf[64] = {};
                        _snprintf_s(buf, _TRUNCATE, "%.6g", numVal);
                        out += buf;
                    }
                }
                break;
            case Type::String:
                out += EscapeString(strVal);
                break;
            case Type::Array: {
                if (arrVal.empty()) { out += "[]"; break; }
                out.push_back('[');
                for (size_t i = 0; i < arrVal.size(); ++i) {
                    if (i > 0) out.push_back(',');
                    if (indent >= 0) {
                        out.push_back('\n');
                        out.append((size_t)((level + 1) * indent), ' ');
                    }
                    arrVal[i].DumpTo(out, indent, level + 1);
                }
                if (indent >= 0) {
                    out.push_back('\n');
                    out.append((size_t)(level * indent), ' ');
                }
                out.push_back(']');
                break;
            }
            case Type::Object: {
                if (objVal.empty()) { out += "{}"; break; }
                out.push_back('{');
                for (size_t i = 0; i < objVal.size(); ++i) {
                    if (i > 0) out.push_back(',');
                    if (indent >= 0) {
                        out.push_back('\n');
                        out.append((size_t)((level + 1) * indent), ' ');
                    }
                    out += EscapeString(objVal[i].first);
                    out.push_back(':');
                    if (indent >= 0) out.push_back(' ');
                    objVal[i].second.DumpTo(out, indent, level + 1);
                }
                if (indent >= 0) {
                    out.push_back('\n');
                    out.append((size_t)(level * indent), ' ');
                }
                out.push_back('}');
                break;
            }
        }
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& src) : s_(src), pos_(0) {}

    bool Parse(JsonValue& out, std::string& err) {
        SkipWs();
        if (!ParseValue(out, err, 0)) return false;
        SkipWs();
        if (pos_ != s_.size()) {
            err = "Unexpected trailing characters in JSON";
            return false;
        }
        return true;
    }

private:
    const std::string& s_;
    size_t pos_;

    void SkipWs() {
        while (pos_ < s_.size()) {
            unsigned char c = (unsigned char)s_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool ParseValue(JsonValue& out, std::string& err, int depth) {
        if (depth > 64) { err = "JSON nesting too deep"; return false; }
        SkipWs();
        if (pos_ >= s_.size()) { err = "Unexpected end of JSON"; return false; }
        char c = s_[pos_];
        if (c == '{') return ParseObject(out, err, depth);
        if (c == '[') return ParseArray(out, err, depth);
        if (c == '"') {
            std::string str;
            if (!ParseString(str, err)) return false;
            out = JsonValue::MakeString(std::move(str));
            return true;
        }
        if (c == 't' && s_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out = JsonValue::MakeBool(true);
            return true;
        }
        if (c == 'f' && s_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out = JsonValue::MakeBool(false);
            return true;
        }
        if (c == 'n' && s_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out = JsonValue::MakeNull();
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            return ParseNumber(out, err);
        }
        err = std::string("Unexpected JSON token at offset ") + std::to_string(pos_);
        return false;
    }

    static bool ParseHex4(const std::string& s, size_t pos, uint32_t& code) {
        if (pos + 4 > s.size()) return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s[pos + i];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (uint32_t)(c - 'A' + 10);
            else return false;
        }
        code = v;
        return true;
    }

    static void AppendUtf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7F) {
            out.push_back((char)cp);
        } else if (cp <= 0x7FF) {
            out.push_back((char)(0xC0 | (cp >> 6)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back((char)(0xE0 | (cp >> 12)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else if (cp <= 0x10FFFF) {
            out.push_back((char)(0xF0 | (cp >> 18)));
            out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        }
    }

    bool ParseString(std::string& out, std::string& err) {
        if (pos_ >= s_.size() || s_[pos_] != '"') { err = "Expected '\"'"; return false; }
        ++pos_;
        out.clear();
        while (pos_ < s_.size()) {
            char c = s_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= s_.size()) { err = "Unterminated escape"; return false; }
                char esc = s_[pos_++];
                switch (esc) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        uint32_t u1 = 0;
                        if (!ParseHex4(s_, pos_, u1)) { err = "Invalid \\u escape"; return false; }
                        pos_ += 4;
                        if (u1 >= 0xD800 && u1 <= 0xDBFF) {
                            if (pos_ + 6 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                                uint32_t u2 = 0;
                                if (ParseHex4(s_, pos_ + 2, u2) && u2 >= 0xDC00 && u2 <= 0xDFFF) {
                                    pos_ += 6;
                                    uint32_t cp = 0x10000 + (((u1 - 0xD800) << 10) | (u2 - 0xDC00));
                                    AppendUtf8(out, cp);
                                    break;
                                }
                            }
                        }
                        AppendUtf8(out, u1);
                        break;
                    }
                    default:
                        err = "Invalid JSON escape sequence";
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        err = "Unterminated JSON string";
        return false;
    }

    bool ParseNumber(JsonValue& out, std::string& err) {
        size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
            err = "Invalid JSON number";
            return false;
        }
        if (s_[pos_] == '0') {
            ++pos_;
        } else {
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        bool isFloat = false;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            isFloat = true;
            ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                err = "Invalid JSON fraction";
                return false;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            isFloat = true;
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (pos_ >= s_.size() || s_[pos_] < '0' || s_[pos_] > '9') {
                err = "Invalid JSON exponent";
                return false;
            }
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        }
        std::string numStr = s_.substr(start, pos_ - start);
        if (!isFloat) {
            errno = 0;
            char* end = nullptr;
            long long iv = _strtoi64(numStr.c_str(), &end, 10);
            if (errno == 0 && end == numStr.c_str() + numStr.size()) {
                out = JsonValue::MakeInt((int64_t)iv);
                return true;
            }
        }
        char* end = nullptr;
        double dv = std::strtod(numStr.c_str(), &end);
        if (end != numStr.c_str() + numStr.size() || !std::isfinite(dv)) {
            err = "Failed to parse JSON number";
            return false;
        }
        out = JsonValue::MakeDouble(dv);
        return true;
    }

    bool ParseArray(JsonValue& out, std::string& err, int depth) {
        ++pos_; // '['
        out = JsonValue::MakeArray();
        SkipWs();
        if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
        while (true) {
            JsonValue item;
            if (!ParseValue(item, err, depth + 1)) return false;
            out.Push(std::move(item));
            SkipWs();
            if (pos_ >= s_.size()) { err = "Unterminated JSON array"; return false; }
            if (s_[pos_] == ']') { ++pos_; return true; }
            if (s_[pos_] != ',') { err = "Expected ',' or ']' in array"; return false; }
            ++pos_;
        }
    }

    bool ParseObject(JsonValue& out, std::string& err, int depth) {
        ++pos_; // '{'
        out = JsonValue::MakeObject();
        SkipWs();
        if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
        while (true) {
            SkipWs();
            std::string key;
            if (!ParseString(key, err)) return false;
            SkipWs();
            if (pos_ >= s_.size() || s_[pos_] != ':') { err = "Expected ':' in object"; return false; }
            ++pos_;
            JsonValue val;
            if (!ParseValue(val, err, depth + 1)) return false;
            out.Set(key, std::move(val));
            SkipWs();
            if (pos_ >= s_.size()) { err = "Unterminated JSON object"; return false; }
            if (s_[pos_] == '}') { ++pos_; return true; }
            if (s_[pos_] != ',') { err = "Expected ',' or '}' in object"; return false; }
            ++pos_;
        }
    }
};

// ============================================================================
// File I/O Helpers (UTF-8 & UTF-16LE INI)
// ============================================================================
static bool ReadAllBytes(const std::wstring& path, std::string& out) {
    UniqueHandle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!f.Valid()) return false;
    LARGE_INTEGER sz = {};
    if (!GetFileSizeEx(f.h, &sz) || sz.QuadPart < 0 || sz.QuadPart > 64 * 1024 * 1024) return false;
    out.resize((size_t)sz.QuadPart);
    DWORD total = 0;
    while (total < (DWORD)sz.QuadPart) {
        DWORD rd = 0;
        if (!ReadFile(f.h, &out[total], (DWORD)sz.QuadPart - total, &rd, nullptr) || rd == 0) return false;
        total += rd;
    }
    return true;
}

static bool WriteAllBytes(const std::wstring& path, const void* data, size_t size) {
    UniqueHandle f(CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!f.Valid()) return false;
    const uint8_t* ptr = (const uint8_t*)data;
    size_t writtenTotal = 0;
    while (writtenTotal < size) {
        DWORD chunk = (DWORD)std::min<size_t>(size - writtenTotal, 1024 * 1024);
        DWORD wr = 0;
        if (!WriteFile(f.h, ptr + writtenTotal, chunk, &wr, nullptr) || wr == 0) return false;
        writtenTotal += wr;
    }
    return true;
}

static bool WriteUtf8File(const std::wstring& path, const std::string& content) {
    return WriteAllBytes(path, content.data(), content.size());
}

static bool WriteUtf16LeBomFile(const std::wstring& path, const std::wstring& content) {
    std::vector<uint8_t> bytes;
    bytes.reserve(2 + content.size() * 2);
    bytes.push_back(0xFF);
    bytes.push_back(0xFE);
    const uint8_t* raw = (const uint8_t*)content.data();
    bytes.insert(bytes.end(), raw, raw + content.size() * sizeof(wchar_t));
    return WriteAllBytes(path, bytes.data(), bytes.size());
}

static std::string ReadTextFileAsUtf8(const std::wstring& path) {
    std::string raw;
    if (!ReadAllBytes(path, raw) || raw.empty()) return {};
    if (raw.size() >= 2 && (uint8_t)raw[0] == 0xFF && (uint8_t)raw[1] == 0xFE) {
        size_t wcharCount = (raw.size() - 2) / 2;
        std::wstring w(wcharCount, L'\0');
        memcpy(&w[0], raw.data() + 2, wcharCount * 2);
        return WideToUtf8(w);
    }
    if (raw.size() >= 3 && (uint8_t)raw[0] == 0xEF && (uint8_t)raw[1] == 0xBB && (uint8_t)raw[2] == 0xBF) {
        return raw.substr(3);
    }
    return raw;
}

// ============================================================================
// Minimal Self-Contained Store ZIP Writer (CRC32 + Method 0, UTF-8 Filenames)
// ============================================================================
static uint32_t CalcCrc32(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

static bool CreateZipFromEntries(const std::wstring& zipPath, const std::vector<std::pair<std::string, std::string>>& entries) {
    std::vector<uint8_t> buf;
    struct CentralRec {
        std::string name;
        uint32_t crc;
        uint32_t size;
        uint32_t offset;
    };
    std::vector<CentralRec> centrals;
    centrals.reserve(entries.size());

    auto push16 = [&](uint16_t v) {
        buf.push_back((uint8_t)(v & 0xFF));
        buf.push_back((uint8_t)((v >> 8) & 0xFF));
    };
    auto push32 = [&](uint32_t v) {
        buf.push_back((uint8_t)(v & 0xFF));
        buf.push_back((uint8_t)((v >> 8) & 0xFF));
        buf.push_back((uint8_t)((v >> 16) & 0xFF));
        buf.push_back((uint8_t)((v >> 24) & 0xFF));
    };

    SYSTEMTIME st = {};
    GetLocalTime(&st);
    uint16_t dosTime = (uint16_t)(((st.wHour & 0x1F) << 11) | ((st.wMinute & 0x3F) << 5) | ((st.wSecond / 2) & 0x1F));
    uint16_t dosDate = (uint16_t)((((std::max<int>(1980, st.wYear) - 1980) & 0x7F) << 9) | ((st.wMonth & 0x0F) << 5) | (st.wDay & 0x1F));

    for (const auto& entry : entries) {
        uint32_t offset = (uint32_t)buf.size();
        uint32_t crc = CalcCrc32((const uint8_t*)entry.second.data(), entry.second.size());
        uint32_t sz  = (uint32_t)entry.second.size();
        uint16_t nameLen = (uint16_t)entry.first.size();

        push32(0x04034B50u); // Local file header signature
        push16(20);          // Version needed
        push16(0x0800);      // UTF-8 filename flag
        push16(0);           // Store (method 0)
        push16(dosTime);
        push16(dosDate);
        push32(crc);
        push32(sz);
        push32(sz);
        push16(nameLen);
        push16(0);           // Extra field len
        buf.insert(buf.end(), entry.first.begin(), entry.first.end());
        buf.insert(buf.end(), (const uint8_t*)entry.second.data(), (const uint8_t*)entry.second.data() + sz);

        centrals.push_back({ entry.first, crc, sz, offset });
    }

    uint32_t cdOffset = (uint32_t)buf.size();
    for (const auto& rec : centrals) {
        uint16_t nameLen = (uint16_t)rec.name.size();
        push32(0x02014B50u); // Central directory file header
        push16(20);          // Version made by
        push16(20);          // Version needed
        push16(0x0800);      // UTF-8 flag
        push16(0);           // Store
        push16(dosTime);
        push16(dosDate);
        push32(rec.crc);
        push32(rec.size);
        push32(rec.size);
        push16(nameLen);
        push16(0);
        push16(0);
        push16(0);
        push16(0);
        push32(0);
        push32(rec.offset);
        buf.insert(buf.end(), rec.name.begin(), rec.name.end());
    }
    uint32_t cdSize = (uint32_t)buf.size() - cdOffset;

    push32(0x06054B50u); // EOCD
    push16(0);
    push16(0);
    push16((uint16_t)centrals.size());
    push16((uint16_t)centrals.size());
    push32(cdSize);
    push32(cdOffset);
    push16(0);

    return WriteAllBytes(zipPath, buf.data(), buf.size());
}

// ============================================================================
// Dynamic NVML & DXGI Hardware Enumeration
// ============================================================================
struct NvmlPciInfo {
    char     busIdLegacy[16];
    uint32_t domain;
    uint32_t bus;
    uint32_t device;
    uint32_t pciDeviceId;
    uint32_t pciSubSystemId;
    char     busId[32];
    uint8_t  pad[64];
};
struct NvmlMemInfo {
    uint64_t total;
    uint64_t free;
    uint64_t used;
};
struct NvmlUtilRates {
    uint32_t gpu;
    uint32_t memory;
};

struct NvmlDeviceRecord {
    void*       handle = nullptr;
    std::string name;
    uint32_t    bus = 0;
    uint32_t    vendorId = 0;
    uint32_t    deviceId = 0;
    uint32_t    subsysId = 0;
    int         displayActive = -1; // -1 unknown, 0 off, 1 active
};

class NvmlManager {
public:
    ~NvmlManager() { Shutdown(); }

    bool EnsureInit() {
        if (initAttempted_) return inited_;
        initAttempted_ = true;

        dll_ = LoadLibraryW(L"C:\\Windows\\System32\\nvml.dll");
        if (!dll_) dll_ = LoadLibraryW(L"nvml.dll");
        if (!dll_) return false;

        using FnInit          = int (*)(void);
        using FnShutdown      = int (*)(void);
        using FnGetCount      = int (*)(uint32_t*);
        using FnGetHandle     = int (*)(uint32_t, void**);
        using FnGetName       = int (*)(void*, char*, uint32_t);
        using FnGetPci        = int (*)(void*, NvmlPciInfo*);
        using FnGetDispActive = int (*)(void*, uint32_t*);

        auto pInit          = (FnInit)GetProcAddress(dll_, "nvmlInit_v2");
        pShutdown_          = (FnShutdown)GetProcAddress(dll_, "nvmlShutdown");
        auto pGetCount      = (FnGetCount)GetProcAddress(dll_, "nvmlDeviceGetCount_v2");
        auto pGetHandle     = (FnGetHandle)GetProcAddress(dll_, "nvmlDeviceGetHandleByIndex_v2");
        auto pGetName       = (FnGetName)GetProcAddress(dll_, "nvmlDeviceGetName");
        auto pGetPci        = (FnGetPci)GetProcAddress(dll_, "nvmlDeviceGetPciInfo_v3");
        if (!pGetPci) pGetPci = (FnGetPci)GetProcAddress(dll_, "nvmlDeviceGetPciInfo_v2");
        auto pGetDispActive = (FnGetDispActive)GetProcAddress(dll_, "nvmlDeviceGetDisplayActive");

        pGetPower_ = (int (*)(void*, uint32_t*))GetProcAddress(dll_, "nvmlDeviceGetPowerUsage");
        pGetMem_   = (int (*)(void*, NvmlMemInfo*))GetProcAddress(dll_, "nvmlDeviceGetMemoryInfo");
        pGetUtil_  = (int (*)(void*, NvmlUtilRates*))GetProcAddress(dll_, "nvmlDeviceGetUtilizationRates");
        pGetTemp_  = (int (*)(void*, uint32_t, uint32_t*))GetProcAddress(dll_, "nvmlDeviceGetTemperature");

        if (!pInit || !pGetCount || !pGetHandle || !pGetPci) {
            FreeLibrary(dll_);
            dll_ = nullptr;
            return false;
        }
        if (pInit() != 0) {
            FreeLibrary(dll_);
            dll_ = nullptr;
            return false;
        }
        inited_ = true;

        uint32_t count = 0;
        if (pGetCount(&count) == 0) {
            for (uint32_t i = 0; i < count; ++i) {
                void* dev = nullptr;
                if (pGetHandle(i, &dev) != 0 || !dev) continue;
                NvmlPciInfo pci = {};
                if (pGetPci(dev, &pci) != 0) continue;
                NvmlDeviceRecord rec;
                rec.handle   = dev;
                rec.bus      = pci.bus;
                rec.vendorId = pci.pciDeviceId & 0xFFFFu;
                rec.deviceId = (pci.pciDeviceId >> 16) & 0xFFFFu;
                rec.subsysId = pci.pciSubSystemId;
                char nameBuf[128] = "NVIDIA GPU";
                if (pGetName) pGetName(dev, nameBuf, (uint32_t)sizeof(nameBuf));
                rec.name = nameBuf;
                if (pGetDispActive) {
                    uint32_t active = 0;
                    if (pGetDispActive(dev, &active) == 0) {
                        rec.displayActive = active ? 1 : 0;
                    }
                }
                devices_.push_back(std::move(rec));
            }
        }
        return true;
    }

    bool IsAvailable() { return EnsureInit() && !devices_.empty(); }
    const std::vector<NvmlDeviceRecord>& Devices() const { return devices_; }

    void SampleDevice(void* handle, double& powerW, uint64_t& usedMiB, uint64_t& totalMiB, uint32_t& gpuUtil, uint32_t& memUtil, uint32_t& tempC) const {
        powerW = 0.0;
        usedMiB = totalMiB = 0;
        gpuUtil = memUtil = tempC = 0;
        if (!inited_ || !handle) return;

        uint32_t mw = 0;
        if (pGetPower_ && pGetPower_(handle, &mw) == 0) powerW = (double)mw / 1000.0;

        NvmlMemInfo mi = {};
        if (pGetMem_ && pGetMem_(handle, &mi) == 0) {
            usedMiB  = mi.used >> 20;
            totalMiB = mi.total >> 20;
        }

        NvmlUtilRates ur = {};
        if (pGetUtil_ && pGetUtil_(handle, &ur) == 0) {
            gpuUtil = ur.gpu;
            memUtil = ur.memory;
        }

        uint32_t tc = 0;
        if (pGetTemp_ && pGetTemp_(handle, 0 /* NVML_TEMPERATURE_GPU */, &tc) == 0) {
            tempC = tc;
        }
    }

    void Shutdown() {
        if (inited_ && pShutdown_) pShutdown_();
        inited_ = false;
        devices_.clear();
        if (dll_) { FreeLibrary(dll_); dll_ = nullptr; }
    }

private:
    HMODULE dll_ = nullptr;
    bool initAttempted_ = false;
    bool inited_ = false;
    int (*pShutdown_)(void) = nullptr;
    int (*pGetPower_)(void*, uint32_t*) = nullptr;
    int (*pGetMem_)(void*, NvmlMemInfo*) = nullptr;
    int (*pGetUtil_)(void*, NvmlUtilRates*) = nullptr;
    int (*pGetTemp_)(void*, uint32_t, uint32_t*) = nullptr;
    std::vector<NvmlDeviceRecord> devices_;
};

static NvmlManager g_nvml;

struct GpuInfo {
    uint32_t    index = 0;
    std::string name;
    uint32_t    vendorId = 0;
    uint32_t    deviceId = 0;
    uint32_t    subsysId = 0;
    uint32_t    luidLow = 0;
    int         pciBus = -1;
    uint64_t    vramMiB = 0;
    bool        hasDisplay = false;
    std::vector<std::string> displayNames;
    bool        isNvidia = false;
    std::string archTier = "other";
    int         maxFg = 1;
    void*       nvmlHandle = nullptr;
};

static void ClassifyGpuArch(const std::string& name, bool isNvidia, std::string& archTier, int& maxFg) {
    if (!isNvidia) {
        archTier = "other";
        maxFg = 1;
        return;
    }
    std::string lo = ToLowerAscii(name);
    if (lo.find("rtx 50") != std::string::npos ||
        lo.find("5090") != std::string::npos ||
        lo.find("5080") != std::string::npos ||
        lo.find("5070") != std::string::npos ||
        lo.find("5060") != std::string::npos) {
        archTier = "rtx50";
        maxFg = 4;
    } else if (lo.find("rtx 40") != std::string::npos ||
               lo.find("4090") != std::string::npos ||
               lo.find("4080") != std::string::npos ||
               lo.find("4070") != std::string::npos ||
               lo.find("4060") != std::string::npos) {
        archTier = "rtx40";
        maxFg = 2;
    } else {
        archTier = "other";
        maxFg = 1;
    }
}

static std::vector<GpuInfo> EnumerateGpus() {
    std::vector<GpuInfo> gpus;
    ComPtr<IDXGIFactory6> fac;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(fac.Put()))) || !fac) {
        return gpus;
    }

    for (UINT i = 0; ; ++i) {
        ComPtr<IDXGIAdapter1> ad;
        if (fac->EnumAdapters1(i, ad.Put()) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc = {};
        if (FAILED(ad->GetDesc1(&desc))) continue;
        if (desc.Flags & (DXGI_ADAPTER_FLAG_SOFTWARE | DXGI_ADAPTER_FLAG_REMOTE)) continue;
        if (desc.VendorId == 0x1414u && desc.DeviceId == 0x008Cu) continue; // Microsoft Basic Render Driver

        GpuInfo info;
        info.index    = (uint32_t)gpus.size();
        info.name     = WideToUtf8(desc.Description);
        info.vendorId = desc.VendorId;
        info.deviceId = desc.DeviceId;
        info.subsysId = desc.SubSysId;
        info.luidLow  = desc.AdapterLuid.LowPart;
        info.vramMiB  = (uint64_t)(desc.DedicatedVideoMemory >> 20);
        info.isNvidia = (desc.VendorId == 0x10DEu);

        for (UINT o = 0; ; ++o) {
            ComPtr<IDXGIOutput> out;
            if (ad->EnumOutputs(o, out.Put()) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC od = {};
            if (SUCCEEDED(out->GetDesc(&od))) {
                info.displayNames.push_back(WideToUtf8(od.DeviceName));
                info.hasDisplay = true;
            }
        }

        ClassifyGpuArch(info.name, info.isNvidia, info.archTier, info.maxFg);
        gpus.push_back(std::move(info));
    }

    if (g_nvml.EnsureInit()) {
        const auto& nvDevs = g_nvml.Devices();
        std::vector<bool> used(nvDevs.size(), false);

        auto tryPair = [&](int pass) {
            for (auto& g : gpus) {
                if (!g.isNvidia || g.nvmlHandle != nullptr) continue;
                for (size_t j = 0; j < nvDevs.size(); ++j) {
                    if (used[j]) continue;
                    const auto& n = nvDevs[j];
                    bool vidDidMatch = (n.vendorId == g.vendorId && n.deviceId == g.deviceId);
                    bool subsysMatch = (n.subsysId == g.subsysId);
                    bool dispKnownAndMatch = (n.displayActive >= 0) && ((n.displayActive != 0) == g.hasDisplay);

                    bool ok = false;
                    if (pass == 0) ok = vidDidMatch && subsysMatch && dispKnownAndMatch;
                    else if (pass == 1) ok = vidDidMatch && subsysMatch;
                    else if (pass == 2) ok = subsysMatch && g.subsysId != 0;
                    else if (pass == 3) ok = vidDidMatch && dispKnownAndMatch;
                    else ok = vidDidMatch;

                    if (ok) {
                        used[j] = true;
                        g.pciBus = (int)n.bus;
                        g.nvmlHandle = n.handle;
                        break;
                    }
                }
            }
        };

        for (int pass = 0; pass < 5; ++pass) tryPair(pass);

        // Filter duplicate ghost NVIDIA adapters (unmatched by NVML, headless, same VID/DID/SubSysId as an already paired GPU)
        if (!nvDevs.empty()) {
            std::vector<GpuInfo> filtered;
            filtered.reserve(gpus.size());
            for (size_t i = 0; i < gpus.size(); ++i) {
                const auto& g = gpus[i];
                bool isGhostDup = false;
                if (g.isNvidia && g.nvmlHandle == nullptr && !g.hasDisplay) {
                    for (size_t k = 0; k < gpus.size(); ++k) {
                        if (k == i) continue;
                        const auto& o = gpus[k];
                        if (o.nvmlHandle != nullptr &&
                            o.vendorId == g.vendorId &&
                            o.deviceId == g.deviceId &&
                            o.subsysId == g.subsysId) {
                            isGhostDup = true;
                            break;
                        }
                    }
                }
                if (!isGhostDup) {
                    filtered.push_back(std::move(gpus[i]));
                }
            }
            for (size_t k = 0; k < filtered.size(); ++k) {
                filtered[k].index = (uint32_t)k;
            }
            gpus = std::move(filtered);
        }
    }

    return gpus;
}

static std::vector<GpuInfo> g_cachedGpus;
static bool g_cachedGpusValid = false;

static const std::vector<GpuInfo>& GetCachedGpus(bool forceRefresh) {
    if (forceRefresh || !g_cachedGpusValid) {
        g_cachedGpus = EnumerateGpus();
        g_cachedGpusValid = true;
    }
    return g_cachedGpus;
}

struct DisplayInfo {
    uint32_t width = 1920;
    uint32_t height = 1080;
    uint32_t refreshHz = 60;
    uint32_t recommendedLimitHz = 60;
};

static DisplayInfo QueryPrimaryDisplay() {
    DisplayInfo d;
    DEVMODEW dm = {};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm)) {
        if (dm.dmPelsWidth > 0)  d.width = dm.dmPelsWidth;
        if (dm.dmPelsHeight > 0) d.height = dm.dmPelsHeight;
        if (dm.dmDisplayFrequency > 1) d.refreshHz = dm.dmDisplayFrequency;
    }
    uint32_t minus4 = (d.refreshHz > 4) ? (d.refreshHz - 4) : 60;
    d.recommendedLimitHz = std::max<uint32_t>(60u, minus4);
    return d;
}

static void RecommendGpus(const std::vector<GpuInfo>& gpus, uint32_t& recGame, uint32_t& recWorker) {
    recGame = 0;
    recWorker = 0;
    if (gpus.empty()) return;

    int bestWorker = -1;
    int bestWorkerScore = -1;
    for (const auto& g : gpus) {
        if (!g.isNvidia) continue;
        int score = ((g.pciBus >= 0) ? 2000000 : 0) + (g.hasDisplay ? 1000000 : 0) + g.maxFg * 100000 + (int)std::min<uint64_t>(g.vramMiB, 99999);
        if (score > bestWorkerScore) {
            bestWorkerScore = score;
            bestWorker = (int)g.index;
        }
    }
    if (bestWorker < 0) {
        for (const auto& g : gpus) {
            if (g.hasDisplay) { bestWorker = (int)g.index; break; }
        }
        if (bestWorker < 0) bestWorker = 0;
    }
    recWorker = (uint32_t)bestWorker;

    if (gpus.size() == 1) {
        recGame = 0;
        return;
    }

    int bestGame = -1;
    int bestGameScore = -1;
    for (const auto& g : gpus) {
        if ((int)g.index == bestWorker) continue;
        int score = ((g.pciBus >= 0) ? 2000000 : 0) + (!g.hasDisplay ? 1000000 : 0) + (g.isNvidia ? 500000 : 0) + g.maxFg * 50000 + (int)std::min<uint64_t>(g.vramMiB, 49999);
        if (score > bestGameScore) {
            bestGameScore = score;
            bestGame = (int)g.index;
        }
    }
    recGame = (bestGame >= 0) ? (uint32_t)bestGame : 0;
}

// ============================================================================
// Registry Helper
// ============================================================================
static std::wstring ReadRegString(HKEY root, const wchar_t* subkey, const wchar_t* valName) {
    UniqueRegKey rk;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &rk.k) != ERROR_SUCCESS) return {};
    DWORD type = 0, bytes = 0;
    if (RegQueryValueExW(rk.k, valName, nullptr, &type, nullptr, &bytes) != ERROR_SUCCESS || bytes == 0) return {};
    if (type != REG_SZ && type != REG_EXPAND_SZ) return {};
    std::wstring buf((bytes / sizeof(wchar_t)) + 1, L'\0');
    if (RegQueryValueExW(rk.k, valName, nullptr, &type, (LPBYTE)&buf[0], &bytes) != ERROR_SUCCESS) return {};
    size_t len = wcsnlen(buf.c_str(), buf.size());
    buf.resize(len);
    return TrimTrailingSlashes(buf);
}

// ============================================================================
// Game Directory Scanning & NGX DLL Discovery
// ============================================================================
static void SearchFileRecursiveBounded(const std::wstring& dir, const std::wstring& targetLower, int depth, int maxDepth, std::wstring& foundOut) {
    if (!foundOut.empty() || depth > maxDepth || !DirExistsW(dir)) return;

    std::wstring direct = JoinPath(dir, targetLower);
    // FindFirstFileW is case-insensitive on Windows
    WIN32_FIND_DATAW fd = {};
    HANDLE hFind = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    std::vector<std::wstring> subdirs;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring full = JoinPath(dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            std::wstring lo = ToLowerWide(fd.cFileName);
            if (lo != L".git" && lo != L"node_modules" && lo != L"$recycle.bin") {
                subdirs.push_back(full);
            }
        } else {
            if (ToLowerWide(fd.cFileName) == targetLower) {
                foundOut = full;
                break;
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    if (!foundOut.empty() || depth == maxDepth) return;
    for (const auto& sub : subdirs) {
        SearchFileRecursiveBounded(sub, targetLower, depth + 1, maxDepth, foundOut);
        if (!foundOut.empty()) return;
    }
}

static std::wstring ResolveGameRootForPlugins(const std::wstring& gameDir) {
    std::wstring clean = TrimTrailingSlashes(gameDir);
    std::wstring lo = ToLowerWide(clean);
    const std::wstring ueSuffix = L"\\binaries\\win64";
    if (lo.size() > ueSuffix.size() &&
        lo.compare(lo.size() - ueSuffix.size(), ueSuffix.size(), ueSuffix) == 0) {
        std::wstring projectDir = GetParentDir(GetParentDir(clean));
        std::wstring ueRoot = GetParentDir(projectDir);
        if (!ueRoot.empty() && DirExistsW(JoinPath(ueRoot, L"Engine\\Plugins"))) {
            return ueRoot;
        }
    }
    return {};
}

static std::wstring FindNgxDll(const std::wstring& gameDir, const wchar_t* dllName) {
    std::wstring targetLower = ToLowerWide(dllName);
    std::wstring found;

    // 1. Check game directory (depth <= 3)
    SearchFileRecursiveBounded(gameDir, targetLower, 0, 3, found);
    if (!found.empty()) return found;

    // 1b. Check UE4/UE5 <ueRoot>\Engine\Plugins subtree (Streamline plugins live ~6 levels deep)
    std::wstring ueRoot = ResolveGameRootForPlugins(gameDir);
    if (!ueRoot.empty()) {
        std::wstring enginePlugins = JoinPath(ueRoot, L"Engine\\Plugins");
        if (DirExistsW(enginePlugins)) {
            SearchFileRecursiveBounded(enginePlugins, targetLower, 0, 8, found);
            if (!found.empty()) return found;
        }
    }

    // 1c. Check immediate parent and common local subdirectories
    std::wstring parent = GetParentDir(gameDir);
    if (!parent.empty()) {
        std::wstring cand = JoinPath(parent, dllName);
        if (FileExistsW(cand)) return cand;
        std::vector<std::wstring> parentSubs = { L"dlss", L"mgpu", L"streamline", L"Streamline\\bin\\x64" };
        for (const auto& sub : parentSubs) {
            cand = JoinPath(JoinPath(parent, sub), dllName);
            if (FileExistsW(cand)) return cand;
        }
    }

    // 2. Check environment variables
    const wchar_t* envVars[] = { L"NGX_SDK_DIR", L"STREAMLINE_SDK_DIR", L"NVIDIA_NGX_DIR" };
    for (const wchar_t* ev : envVars) {
        wchar_t buf[MAX_PATH] = {};
        if (GetEnvironmentVariableW(ev, buf, MAX_PATH) > 0) {
            SearchFileRecursiveBounded(TrimTrailingSlashes(buf), targetLower, 0, 3, found);
            if (!found.empty()) return found;
        }
    }

    // 3. Check app directory (in case user placed optional DLLs nearby locally)
    std::wstring exeDir = GetExeDirW();
    SearchFileRecursiveBounded(exeDir, targetLower, 0, 2, found);
    if (!found.empty()) return found;

    // 4. Check common NVIDIA NGX / Streamline / Windows system paths
    // Never pick internal DriverStore builds for nvngx_dlssg.dll (returns MultiFrameCountMax=0 / 0xBAD00005).
    std::vector<std::wstring> sysRoots;
    if (targetLower != L"nvngx_dlssg.dll") {
        wchar_t sysDir[MAX_PATH] = {};
        if (GetSystemDirectoryW(sysDir, MAX_PATH) > 0) {
            std::wstring sysCand = JoinPath(sysDir, dllName);
            if (FileExistsW(sysCand)) return sysCand;
            std::wstring dsRoot = JoinPath(sysDir, L"DriverStore\\FileRepository");
            if (DirExistsW(dsRoot)) {
                WIN32_FIND_DATAW fd = {};
                HANDLE hDs = FindFirstFileW(JoinPath(dsRoot, L"nv*").c_str(), &fd);
                if (hDs != INVALID_HANDLE_VALUE) {
                    do {
                        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                            std::wstring cand = JoinPath(JoinPath(dsRoot, fd.cFileName), dllName);
                            if (FileExistsW(cand)) {
                                FindClose(hDs);
                                return cand;
                            }
                        }
                    } while (FindNextFileW(hDs, &fd));
                    FindClose(hDs);
                }
            }
        }
    }
    wchar_t progData[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"ProgramData", progData, MAX_PATH) > 0) {
        sysRoots.push_back(JoinPath(progData, L"NVIDIA\\NGX"));
    }
    wchar_t localApp[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", localApp, MAX_PATH) > 0) {
        sysRoots.push_back(JoinPath(localApp, L"NVIDIA"));
    }
    sysRoots.push_back(L"C:\\Program Files\\NVIDIA Corporation");

    for (const auto& root : sysRoots) {
        SearchFileRecursiveBounded(root, targetLower, 0, 3, found);
        if (!found.empty()) return found;
    }

    return {};
}

static std::wstring ReadIniStringW(const std::wstring& iniPath, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[1024] = {};
    GetPrivateProfileStringW(L"XPROC", key, def, buf, 1024, iniPath.c_str());
    return buf;
}

static double ReadIniDoubleW(const std::wstring& iniPath, const wchar_t* key, double def) {
    std::wstring s = ReadIniStringW(iniPath, key, L"");
    if (s.empty()) return def;
    wchar_t* end = nullptr;
    double v = wcstod(s.c_str(), &end);
    return (end != s.c_str() && std::isfinite(v)) ? v : def;
}

static int ReadIniIntW(const std::wstring& iniPath, const wchar_t* key, int def) {
    return (int)GetPrivateProfileIntW(L"XPROC", key, def, iniPath.c_str());
}

// ============================================================================
// RPC Implementations
// ============================================================================
static JsonValue HandleGetSystemInfo() {
    const std::vector<GpuInfo>& gpus = GetCachedGpus(true);
    DisplayInfo disp = QueryPrimaryDisplay();
    uint32_t recGame = 0, recWorker = 0;
    RecommendGpus(gpus, recGame, recWorker);

    JsonValue gpusArr = JsonValue::MakeArray();
    for (const auto& g : gpus) {
        JsonValue go = JsonValue::MakeObject();
        go.Set("index", JsonValue::MakeUInt(g.index));
        go.Set("name", JsonValue::MakeString(g.name));
        go.Set("vendorId", JsonValue::MakeUInt(g.vendorId));
        go.Set("deviceId", JsonValue::MakeUInt(g.deviceId));
        go.Set("subsysId", JsonValue::MakeUInt(g.subsysId));
        go.Set("subsysHex", JsonValue::MakeString(FormatHex8(g.subsysId)));
        go.Set("luidLow", JsonValue::MakeUInt(g.luidLow));
        go.Set("luidLowHex", JsonValue::MakeString(FormatHex8(g.luidLow)));
        go.Set("pciBus", JsonValue::MakeInt(g.pciBus));
        go.Set("vramMiB", JsonValue::MakeUInt(g.vramMiB));
        go.Set("hasDisplay", JsonValue::MakeBool(g.hasDisplay));

        JsonValue dispNames = JsonValue::MakeArray();
        for (const auto& dn : g.displayNames) dispNames.Push(JsonValue::MakeString(dn));
        go.Set("displayNames", std::move(dispNames));

        go.Set("isNvidia", JsonValue::MakeBool(g.isNvidia));
        go.Set("archTier", JsonValue::MakeString(g.archTier));
        go.Set("maxFg", JsonValue::MakeInt(g.maxFg));
        gpusArr.Push(std::move(go));
    }

    JsonValue dispObj = JsonValue::MakeObject();
    dispObj.Set("width", JsonValue::MakeUInt(disp.width));
    dispObj.Set("height", JsonValue::MakeUInt(disp.height));
    dispObj.Set("refreshHz", JsonValue::MakeUInt(disp.refreshHz));
    dispObj.Set("recommendedLimitHz", JsonValue::MakeUInt(disp.recommendedLimitHz));

    JsonValue res = JsonValue::MakeObject();
    res.Set("gpus", std::move(gpusArr));
    res.Set("display", std::move(dispObj));
    res.Set("recommendedGameGpuIndex", JsonValue::MakeUInt(recGame));
    res.Set("recommendedWorkerGpuIndex", JsonValue::MakeUInt(recWorker));
    res.Set("appVersion", JsonValue::MakeString(kAppVersion));
    return res;
}

static uint64_t GetFileVersionU64(const std::wstring& path) {
    if (!FileExistsW(path)) return 0;
    DWORD dummy = 0;
    DWORD sz = GetFileVersionInfoSizeW(path.c_str(), &dummy);
    if (sz == 0) return 0;
    std::vector<uint8_t> buf(sz);
    if (!GetFileVersionInfoW(path.c_str(), 0, sz, buf.data())) return 0;
    VS_FIXEDFILEINFO* ffi = nullptr;
    UINT ffiLen = 0;
    if (!VerQueryValueW(buf.data(), L"\\", (LPVOID*)&ffi, &ffiLen) || !ffi || ffiLen < sizeof(VS_FIXEDFILEINFO)) {
        return 0;
    }
    return ((uint64_t)ffi->dwFileVersionMS << 32) | (uint64_t)ffi->dwFileVersionLS;
}

static constexpr uint64_t kMinDlssgVersionU64 = (310ULL << 48) | (9ULL << 32);

static std::string FormatFileVersionU64(uint64_t v) {
    if (v == 0) return "";
    unsigned a = (unsigned)((v >> 48) & 0xFFFFu);
    unsigned b = (unsigned)((v >> 32) & 0xFFFFu);
    unsigned c = (unsigned)((v >> 16) & 0xFFFFu);
    unsigned d = (unsigned)(v & 0xFFFFu);
    char buf[48] = {};
    _snprintf_s(buf, _TRUNCATE, "%u.%u.%u.%u", a, b, c, d);
    return buf;
}

static bool IsDlssgVersionTooOld(uint64_t v) {
    return (v != 0 && v < kMinDlssgVersionU64);
}

static JsonValue BuildDllVersionInfo(const std::wstring& path, bool isDlssg) {
    bool exists = !path.empty() && FileExistsW(path);
    uint64_t ver = exists ? GetFileVersionU64(path) : 0;
    JsonValue obj = JsonValue::MakeObject();
    obj.Set("path", JsonValue::MakeWideString(path));
    obj.Set("exists", JsonValue::MakeBool(exists));
    obj.Set("version", JsonValue::MakeString(FormatFileVersionU64(ver)));
    obj.Set("tooOld", JsonValue::MakeBool(isDlssg && exists && IsDlssgVersionTooOld(ver)));
    obj.Set("minRecommended", JsonValue::MakeString(isDlssg ? "310.9.0.0" : ""));
    return obj;
}

static bool IsLauncherOrUtilityExe(const std::wstring& exeName) {
    std::wstring lo = ToLowerWide(exeName);
    const wchar_t* kSkipTokens[] = {
        L"launcher", L"unins", L"crash", L"reporter", L"redist", L"setup", L"updater", L"eac", L"battleye"
    };
    for (const wchar_t* tok : kSkipTokens) {
        if (lo.find(tok) != std::wstring::npos) return true;
    }
    return false;
}

static bool IsExcludedGameScanDirName(const std::wstring& dirName) {
    std::wstring lo = ToLowerWide(dirName);
    return lo == L"crashreporter" || lo == L"redist" || lo == L"_commonredist" ||
           lo == L"engine" || lo == L"xproc" || lo == L".git" || lo == L"node_modules";
}

struct ExeFileEntry {
    std::wstring name;
    uint64_t size = 0;
};

static std::vector<ExeFileEntry> ListExesInDir(const std::wstring& dir) {
    std::vector<ExeFileEntry> exes;
    if (!DirExistsW(dir)) return exes;
    WIN32_FIND_DATAW fd = {};
    HANDLE hFind = FindFirstFileW(JoinPath(dir, L"*.exe").c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                uint64_t sz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                exes.push_back({ fd.cFileName, sz });
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }
    std::sort(exes.begin(), exes.end(), [](const ExeFileEntry& a, const ExeFileEntry& b) {
        return ToLowerWide(a.name) < ToLowerWide(b.name);
    });
    return exes;
}

static bool HasNonLauncherExe(const std::vector<ExeFileEntry>& exes) {
    for (const auto& e : exes) {
        if (!IsLauncherOrUtilityExe(e.name)) return true;
    }
    return false;
}

static bool PeRvaToFileOffset(
    uint32_t rva,
    const IMAGE_SECTION_HEADER* secs,
    WORD numSecs,
    uint32_t sizeOfHeaders,
    uint64_t fileSize,
    uint64_t& outOffset
) {
    for (WORD i = 0; i < numSecs; ++i) {
        uint32_t span = std::max(secs[i].Misc.VirtualSize, secs[i].SizeOfRawData);
        if (span == 0) continue;
        if (rva >= secs[i].VirtualAddress && (uint64_t)rva < (uint64_t)secs[i].VirtualAddress + span) {
            uint64_t off = (uint64_t)secs[i].PointerToRawData + (rva - secs[i].VirtualAddress);
            if (off < fileSize) {
                outOffset = off;
                return true;
            }
            return false;
        }
    }
    if (rva < sizeOfHeaders && rva < fileSize) {
        outOffset = rva;
        return true;
    }
    return false;
}

struct Pe64ImportInfo {
    bool hasVersion = false;
    bool hasXinput14 = false;
    bool hasD3d12 = false;
    bool hasVulkan = false;
};

static void InspectPe64Imports(
    const std::wstring& pePath,
    Pe64ImportInfo& info,
    std::vector<std::wstring>* outLocalDeps
) {
    info = Pe64ImportInfo{};

    UniqueHandle hFile(CreateFileW(pePath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!hFile.Valid()) return;

    LARGE_INTEGER liSize = {};
    if (!GetFileSizeEx(hFile.h, &liSize) || liSize.QuadPart < (LONGLONG)sizeof(IMAGE_DOS_HEADER)) {
        return;
    }
    uint64_t fileSize = (uint64_t)liSize.QuadPart;

    UniqueHandle hMap(CreateFileMappingW(hFile.h, nullptr, PAGE_READONLY, 0, 0, nullptr));
    if (!hMap.Valid()) return;

    const uint8_t* base = (const uint8_t*)MapViewOfFile(hMap.h, FILE_MAP_READ, 0, 0, 0);
    if (!base) return;

    std::wstring peDir = outLocalDeps ? GetParentDir(pePath) : L"";
    std::map<std::string, bool> seenDeps;

    const auto* dos = (const IMAGE_DOS_HEADER*)base;
    if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0 &&
        (uint64_t)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS64) <= fileSize) {
        const auto* nt = (const IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
        if (nt->Signature == IMAGE_NT_SIGNATURE &&
            nt->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
            nt->OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_IMPORT) {
            WORD numSecs = nt->FileHeader.NumberOfSections;
            uint64_t secOff = (uint64_t)dos->e_lfanew + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) + nt->FileHeader.SizeOfOptionalHeader;
            if (numSecs > 0 && secOff + (uint64_t)numSecs * sizeof(IMAGE_SECTION_HEADER) <= fileSize) {
                const auto* secs = (const IMAGE_SECTION_HEADER*)(base + secOff);
                const IMAGE_DATA_DIRECTORY& impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
                if (impDir.VirtualAddress != 0 && impDir.Size != 0) {
                    uint64_t descOff = 0;
                    if (PeRvaToFileOffset(impDir.VirtualAddress, secs, numSecs, nt->OptionalHeader.SizeOfHeaders, fileSize, descOff)) {
                        for (size_t idx = 0; idx < 4096 && descOff + sizeof(IMAGE_IMPORT_DESCRIPTOR) <= fileSize; ++idx) {
                            const auto* imp = (const IMAGE_IMPORT_DESCRIPTOR*)(base + descOff);
                            if (imp->Name == 0 && imp->OriginalFirstThunk == 0 && imp->FirstThunk == 0) break;
                            if (imp->Name != 0) {
                                uint64_t nameOff = 0;
                                if (PeRvaToFileOffset(imp->Name, secs, numSecs, nt->OptionalHeader.SizeOfHeaders, fileSize, nameOff)) {
                                    std::string dllName;
                                    for (size_t k = 0; k < 256 && (nameOff + k) < fileSize; ++k) {
                                        char ch = (char)base[nameOff + k];
                                        if (ch == '\0') break;
                                        dllName.push_back((ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch);
                                    }
                                    if (dllName == "version.dll") info.hasVersion = true;
                                    else if (dllName == "xinput1_4.dll") info.hasXinput14 = true;
                                    else if (dllName == "d3d12.dll") info.hasD3d12 = true;
                                    else if (dllName == "vulkan-1.dll") info.hasVulkan = true;

                                    if (outLocalDeps && outLocalDeps->size() < 16 && !dllName.empty() &&
                                        !peDir.empty() && !seenDeps.count(dllName)) {
                                        std::wstring cand = JoinPath(peDir, Utf8ToWide(dllName));
                                        if (FileExistsW(cand)) {
                                            seenDeps[dllName] = true;
                                            outLocalDeps->push_back(std::move(cand));
                                        }
                                    }
                                }
                            }
                            descOff += sizeof(IMAGE_IMPORT_DESCRIPTOR);
                        }
                    }
                }
            }
        }
    }

    UnmapViewOfFile(base);
}

static bool HasD3d12ImportWithLocalDeps(const std::wstring& exePath) {
    Pe64ImportInfo info;
    std::vector<std::wstring> localDeps;
    InspectPe64Imports(exePath, info, &localDeps);
    if (info.hasD3d12) return true;
    for (const auto& depPath : localDeps) {
        Pe64ImportInfo depInfo;
        InspectPe64Imports(depPath, depInfo, nullptr);
        if (depInfo.hasD3d12) return true;
    }
    return false;
}

static bool HasVulkanImportWithLocalDeps(const std::wstring& exePath, bool* outHasD3d12 = nullptr) {
    Pe64ImportInfo info;
    std::vector<std::wstring> localDeps;
    InspectPe64Imports(exePath, info, &localDeps);
    bool anyD3d12 = info.hasD3d12;
    bool anyVulkan = info.hasVulkan;
    for (const auto& depPath : localDeps) {
        Pe64ImportInfo depInfo;
        InspectPe64Imports(depPath, depInfo, nullptr);
        anyD3d12 |= depInfo.hasD3d12;
        anyVulkan |= depInfo.hasVulkan;
    }
    if (outHasD3d12) *outHasD3d12 = anyD3d12;
    return anyVulkan;
}

static bool IsLikelyVulkanGameDir(const std::wstring& gameDir, const std::wstring& targetExe) {
    if (gameDir.empty() || !DirExistsW(gameDir)) return false;

    // Exclude directories containing D3D12 / Streamline interposer runtimes
    if (FileExistsW(JoinPath(gameDir, L"sl.interposer.dll")) ||
        FileExistsW(JoinPath(gameDir, L"d3d12.dll")) ||
        FileExistsW(JoinPath(gameDir, L"d3d12core.dll"))) {
        return false;
    }

    if (!targetExe.empty()) {
        std::wstring exePath = JoinPath(gameDir, targetExe);
        if (FileExistsW(exePath)) {
            bool hasD3d12 = false;
            const bool hasVulkan = HasVulkanImportWithLocalDeps(exePath, &hasD3d12);
            if (hasD3d12) return false;
            if (hasVulkan) return true;
        }
    }

    if (FileExistsW(JoinPath(gameDir, L"vulkan-1.dll")) ||
        FileExistsW(JoinPath(gameDir, L"amd_fidelityfx_loader_vk.dll"))) {
        return true;
    }

    WIN32_FIND_DATAW fd = {};
    HANDLE hFind = FindFirstFileW(JoinPath(gameDir, L"*_vk.dll").c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        bool foundVkDll = false;
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                foundVkDll = true;
                break;
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
        if (foundVkDll) return true;
    }
    return false;
}

static std::string DetectPreferredProxyDll(const std::wstring& exePath) {
    std::wstring gameDir = GetParentDir(exePath);
    std::wstring exeName = GetBaseName(exePath);
    if (IsLikelyVulkanGameDir(gameDir, exeName)) {
        return "vulkan_layer";
    }

    Pe64ImportInfo info;
    std::vector<std::wstring> localDeps;

    InspectPe64Imports(exePath, info, &localDeps);

    // If the entry EXE is a thin launcher/stub, inspect co-located local DLL dependencies
    if (!info.hasVersion && !info.hasXinput14) {
        for (const auto& depPath : localDeps) {
            Pe64ImportInfo depInfo;
            InspectPe64Imports(depPath, depInfo, nullptr);
            info.hasVersion |= depInfo.hasVersion;
            info.hasXinput14 |= depInfo.hasXinput14;
        }
    }

    if (info.hasVersion) return "version.dll";
    if (info.hasXinput14) return "xinput1_4.dll";
    return "version.dll";
}

static bool FindBestD3d12ExeSizeInList(
    const std::wstring& dir,
    const std::vector<ExeFileEntry>& exes,
    uint64_t minSize,
    uint64_t& outBestSize
) {
    bool found = false;
    uint64_t best = 0;
    for (const auto& e : exes) {
        if (IsLauncherOrUtilityExe(e.name)) continue;
        if (e.size < minSize) continue;
        if (HasD3d12ImportWithLocalDeps(JoinPath(dir, e.name))) {
            if (!found || e.size > best) {
                best = e.size;
                found = true;
            }
        }
    }
    if (found) outBestSize = best;
    return found;
}

static void FindGameSubdirCandidatesRecursive(
    const std::wstring& dir,
    int depth,
    int maxDepth,
    uint64_t minD3d12Size,
    std::wstring& bestD3d12Dir,
    int& bestD3d12Depth,
    uint64_t& bestD3d12Size,
    std::wstring& bestSizeDir,
    uint64_t& bestSize
) {
    if (depth > maxDepth || !DirExistsW(dir)) return;

    if (depth > 0) {
        auto exes = ListExesInDir(dir);
        for (const auto& e : exes) {
            if (!IsLauncherOrUtilityExe(e.name) && e.size >= bestSize) {
                bestSize = e.size;
                bestSizeDir = dir;
            }
        }
        uint64_t d3d12Sz = 0;
        if (FindBestD3d12ExeSizeInList(dir, exes, minD3d12Size, d3d12Sz)) {
            if (bestD3d12Dir.empty() ||
                depth < bestD3d12Depth ||
                (depth == bestD3d12Depth && d3d12Sz > bestD3d12Size)) {
                bestD3d12Dir = dir;
                bestD3d12Depth = depth;
                bestD3d12Size = d3d12Sz;
            }
        }
    }

    if (depth == maxDepth) return;

    WIN32_FIND_DATAW fd = {};
    HANDLE hFind = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            if (!IsExcludedGameScanDirName(fd.cFileName)) {
                FindGameSubdirCandidatesRecursive(
                    JoinPath(dir, fd.cFileName),
                    depth + 1,
                    maxDepth,
                    minD3d12Size,
                    bestD3d12Dir,
                    bestD3d12Depth,
                    bestD3d12Size,
                    bestSizeDir,
                    bestSize
                );
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
}

static std::wstring ResolveAaaGameSubdir(const std::wstring& rootDir, const std::vector<ExeFileEntry>& rootExes) {
    // Do not auto-redirect away if rootDir itself already holds a deployed manifest
    if (FileExistsW(JoinPath(rootDir, L"xproc\\bridge_manifest.json"))) {
        return rootDir;
    }

    constexpr uint64_t kRealMainExeMinBytes = 16ULL * 1024ULL * 1024ULL;
    constexpr uint64_t kSubdirD3d12MinBytes = 4ULL * 1024ULL * 1024ULL;

    bool hasRootNonLauncher = false;
    uint64_t rootBestSize = 0;
    bool rootHasD3d12 = false;
    for (const auto& e : rootExes) {
        if (!IsLauncherOrUtilityExe(e.name)) {
            hasRootNonLauncher = true;
            if (e.size > rootBestSize) rootBestSize = e.size;
            if (HasD3d12ImportWithLocalDeps(JoinPath(rootDir, e.name))) {
                rootHasD3d12 = true;
            }
        }
    }

    // Fast path: root already has a >= 16 MiB D3D12 main executable
    if (hasRootNonLauncher && rootBestSize >= kRealMainExeMinBytes && rootHasD3d12) {
        return rootDir;
    }

    const uint64_t minD3d12Size = (hasRootNonLauncher && rootBestSize >= kRealMainExeMinBytes)
        ? kRealMainExeMinBytes
        : (hasRootNonLauncher ? kSubdirD3d12MinBytes : 0ULL);

    const wchar_t* kCommonSubdirs[] = {
        L"bin\\x64",
        L"bin\\x64_dx12",
        L"Bin\\Win64",
        L"Binaries\\Win64",
        L"x64",
        L"Win64"
    };

    if (!rootHasD3d12) {
        for (const wchar_t* sub : kCommonSubdirs) {
            std::wstring cand = JoinPath(rootDir, sub);
            if (DirExistsW(cand)) {
                auto subExes = ListExesInDir(cand);
                uint64_t d3d12Sz = 0;
                if (FindBestD3d12ExeSizeInList(cand, subExes, minD3d12Size, d3d12Sz)) {
                    return cand;
                }
            }
        }
    }

    std::wstring bestD3d12Dir;
    int bestD3d12Depth = 99;
    uint64_t bestD3d12Size = 0;
    std::wstring bestSizeDir;
    uint64_t bestSize = 0;
    FindGameSubdirCandidatesRecursive(
        rootDir, 0, 3, minD3d12Size,
        bestD3d12Dir, bestD3d12Depth, bestD3d12Size,
        bestSizeDir, bestSize
    );

    if (!rootHasD3d12 && !bestD3d12Dir.empty()) {
        return bestD3d12Dir;
    }

    if (!hasRootNonLauncher || rootBestSize < kRealMainExeMinBytes) {
        auto qualifiesSubdir = [&](uint64_t subBestSize) -> bool {
            if (!hasRootNonLauncher) return true;
            return subBestSize > rootBestSize &&
                   (subBestSize >= kRealMainExeMinBytes || subBestSize >= rootBestSize * 4ULL);
        };

        for (const wchar_t* sub : kCommonSubdirs) {
            std::wstring cand = JoinPath(rootDir, sub);
            if (DirExistsW(cand)) {
                auto subExes = ListExesInDir(cand);
                if (HasNonLauncherExe(subExes)) {
                    uint64_t subBest = 0;
                    for (const auto& e : subExes) {
                        if (!IsLauncherOrUtilityExe(e.name) && e.size > subBest) subBest = e.size;
                    }
                    if (qualifiesSubdir(subBest)) {
                        return cand;
                    }
                }
            }
        }

        if (!bestSizeDir.empty() && ToLowerWide(bestSizeDir) != ToLowerWide(rootDir) && qualifiesSubdir(bestSize)) {
            return bestSizeDir;
        }
    }

    return rootDir;
}

struct DeploymentInspection {
    std::string  status = "not_deployed";
    bool         deployed = false;
    bool         needsUpdate = false;
    std::string  proxyDll;
    std::wstring targetExe;

    bool proxyPresent = false;
    bool proxyIsDgnb = false;
    bool proxyUpToDate = false;
    bool workerPresent = false;
    bool workerUpToDate = false;
    bool iniPresent = false;
    bool manifestPresent = false;
    bool iniTargetMatch = false;
    bool gpuBindingPresent = false;
    int  streamlineDlssGUnshielded = 0;
    int  streamlineDlssGShielded = 0;
};

static DeploymentInspection InspectDgnbDeployment(
    const std::wstring& gameDir,
    const std::wstring& targetExe,
    const std::string& preferredProxy
);
static JsonValue DeploymentInspectionToJson(const DeploymentInspection& insp);

static JsonValue HandleScanGameDir(const JsonValue& params) {
    std::wstring originalPath = TrimTrailingSlashes(params.GetWideString("path"));
    DisplayInfo disp = QueryPrimaryDisplay();

    JsonValue res = JsonValue::MakeObject();
    if (originalPath.empty() || !DirExistsW(originalPath)) {
        res.Set("valid", JsonValue::MakeBool(false));
        res.Set("path", JsonValue::MakeWideString(originalPath));
        res.Set("resolvedFromRoot", JsonValue::MakeBool(false));
        res.Set("originalPath", JsonValue::MakeWideString(originalPath));
        res.Set("type", JsonValue::MakeString("d3d12_dlss"));
        res.Set("executables", JsonValue::MakeArray());
        res.Set("defaultTargetExe", JsonValue::MakeString(""));
        res.Set("proxyDll", JsonValue::MakeString(""));
        res.Set("recommendedEnhancedBarriers", JsonValue::MakeInt(0));
        res.Set("deployed", JsonValue::MakeBool(false));
        res.Set("deployment", DeploymentInspectionToJson(DeploymentInspection{}));
        res.Set("manifestMode", JsonValue::MakeString(""));
        res.Set("snippetPath", JsonValue::MakeString(""));
        res.Set("dlssgPath", JsonValue::MakeString(""));
        res.Set("snippetInfo", BuildDllVersionInfo(L"", false));
        res.Set("dlssgInfo", BuildDllVersionInfo(L"", true));
        res.Set("config", JsonValue::MakeObject());
        return res;
    }

    auto rootExes = ListExesInDir(originalPath);
    std::wstring gameDir = ResolveAaaGameSubdir(originalPath, rootExes);
    bool resolvedFromRoot = (ToLowerWide(gameDir) != ToLowerWide(originalPath));

    auto exeEntries = resolvedFromRoot ? ListExesInDir(gameDir) : rootExes;
    std::vector<std::wstring> exes;
    exes.reserve(exeEntries.size());
    for (const auto& entry : exeEntries) exes.push_back(entry.name);

    std::string type = "d3d12_dlss";
    std::wstring defaultTargetExe;
    int recEnh = 0;

    if (!exes.empty()) {
        // When multiple non-launcher EXEs exist, prefer one importing d3d12.dll, then larger size
        std::vector<const ExeFileEntry*> nonLaunchers;
        for (const auto& entry : exeEntries) {
            if (!IsLauncherOrUtilityExe(entry.name)) {
                nonLaunchers.push_back(&entry);
            }
        }
        if (nonLaunchers.size() == 1) {
            defaultTargetExe = nonLaunchers[0]->name;
        } else if (nonLaunchers.size() > 1) {
            auto endsWithNoCase = [](const std::wstring& s, const wchar_t* suf) -> bool {
                size_t sl = wcslen(suf);
                return s.size() > sl && _wcsicmp(s.c_str() + s.size() - sl, suf) == 0;
            };
            auto hasMatchingGameVariant = [&](const std::wstring& exeName) -> bool {
                if (!endsWithNoCase(exeName, L".exe")) return false;
                if (endsWithNoCase(exeName, L"-game.exe") || endsWithNoCase(exeName, L"_game.exe")) return false;
                std::wstring stem = exeName.substr(0, exeName.size() - 4);
                std::wstring dashVar = stem + L"-game.exe";
                std::wstring undVar  = stem + L"_game.exe";
                for (const ExeFileEntry* other : nonLaunchers) {
                    if (_wcsicmp(other->name.c_str(), dashVar.c_str()) == 0 ||
                        _wcsicmp(other->name.c_str(), undVar.c_str()) == 0) {
                        return true;
                    }
                }
                return false;
            };

            bool bestNotWrapper = false;
            bool bestIsApi = false;
            bool bestIsGameSuffix = false;
            uint64_t bestSz = 0;
            for (const ExeFileEntry* ep : nonLaunchers) {
                std::wstring fullExe = JoinPath(gameDir, ep->name);
                bool hasD3d = false;
                bool hasVk = HasVulkanImportWithLocalDeps(fullExe, &hasD3d);
                bool isApi = hasD3d || hasVk;
                bool notWrapper = !hasMatchingGameVariant(ep->name);
                bool isGameSuffix = endsWithNoCase(ep->name, L"-game.exe") || endsWithNoCase(ep->name, L"_game.exe");

                bool better = defaultTargetExe.empty();
                if (!better) {
                    if (notWrapper != bestNotWrapper) {
                        better = notWrapper;
                    } else if (isApi != bestIsApi) {
                        better = isApi;
                    } else if (isGameSuffix != bestIsGameSuffix) {
                        better = isGameSuffix;
                    } else {
                        better = (ep->size > bestSz);
                    }
                }
                if (better) {
                    defaultTargetExe = ep->name;
                    bestNotWrapper = notWrapper;
                    bestIsApi = isApi;
                    bestIsGameSuffix = isGameSuffix;
                    bestSz = ep->size;
                }
            }
        } else {
            defaultTargetExe = exes[0];
        }
    }

    std::wstring xprocDir = JoinPath(gameDir, L"xproc");
    std::wstring manifestPath = JoinPath(xprocDir, L"bridge_manifest.json");
    std::wstring iniPath = JoinPath(xprocDir, L"xproc_mgpu.ini");

    bool deployed = FileExistsW(manifestPath);
    std::string manifestMode;
    std::string manifestProxyDll;
    if (deployed) {
        std::string mText = ReadTextFileAsUtf8(manifestPath);
        JsonValue mJson;
        std::string perr;
        if (JsonParser(mText).Parse(mJson, perr)) {
            manifestMode = mJson.GetString("mode");
            manifestProxyDll = mJson.GetString("proxyDllName");
            if (manifestProxyDll.empty()) manifestProxyDll = mJson.GetString("proxyDll");
        }
    }

    std::wstring snippetPath = FindNgxDll(gameDir, L"nvngx_dlssnr.dll");
    if (snippetPath.empty() && resolvedFromRoot) snippetPath = FindNgxDll(originalPath, L"nvngx_dlssnr.dll");
    std::wstring dlssgPath   = FindNgxDll(gameDir, L"nvngx_dlssg.dll");
    if (dlssgPath.empty() && resolvedFromRoot) dlssgPath = FindNgxDll(originalPath, L"nvngx_dlssg.dll");

    // Default config values
    int preset = 1;
    double intensity = 1.20;
    double toneStrength = 0.60;
    double structureStrength = 1.00;
    double skinStrength = 1.00;
    double style = 0.00;
    bool useAutoMask = true;
    int fgMulti = 2;
    double refreshLimitHz = (double)disp.recommendedLimitHz;
    bool vsync = false;
    bool producerPacing = true;
    bool autoArm = true;
    bool pauseWhenUnfocused = true;
    int enhancedBarriers = recEnh;
    bool blockInGameDlssG = true;
    bool depthInverted = true;
    bool fgInvertMv = false;
    double fgFovDeg = 90.0;
    int lowLatencyMode = 1;
    int nrPasses = 1;
    int nrPass2Preset = 2;
    double nrPass2Intensity = 0.50;

    bool hasExplicitIniDlssg = false;
    if (FileExistsW(iniPath)) {
        std::wstring iniTarget = ReadIniStringW(iniPath, L"TargetExe", L"");
        if (!iniTarget.empty()) defaultTargetExe = iniTarget;

        preset             = ReadIniIntW(iniPath, L"Preset", preset);
        intensity          = ReadIniDoubleW(iniPath, L"Intensity", intensity);
        toneStrength       = ReadIniDoubleW(iniPath, L"ToneStrength", toneStrength);
        structureStrength  = ReadIniDoubleW(iniPath, L"StructureStrength", structureStrength);
        skinStrength       = ReadIniDoubleW(iniPath, L"SkinStrength", skinStrength);
        style              = ReadIniDoubleW(iniPath, L"Style", style);
        useAutoMask        = ReadIniIntW(iniPath, L"UseAutoMask", useAutoMask ? 1 : 0) != 0;
        fgMulti            = ClampInt(ReadIniIntW(iniPath, L"FGMulti", fgMulti), 1, 4);
        refreshLimitHz     = ReadIniDoubleW(iniPath, L"RefreshLimitHz", refreshLimitHz);
        vsync              = ReadIniIntW(iniPath, L"Vsync", vsync ? 1 : 0) != 0;
        producerPacing     = ReadIniIntW(iniPath, L"ProducerPacing", producerPacing ? 1 : 0) != 0;
        autoArm            = ReadIniIntW(iniPath, L"AutoArm", autoArm ? 1 : 0) != 0;
        pauseWhenUnfocused = ReadIniIntW(iniPath, L"PauseWhenUnfocused", pauseWhenUnfocused ? 1 : 0) != 0;
        enhancedBarriers   = ReadIniIntW(iniPath, L"EnhancedBarriers", enhancedBarriers) != 0 ? 1 : 0;
        blockInGameDlssG   = ReadIniIntW(iniPath, L"BlockInGameDlssG", blockInGameDlssG ? 1 : 0) != 0;
        depthInverted      = ReadIniIntW(iniPath, L"DepthInverted", depthInverted ? 1 : 0) != 0;
        fgInvertMv         = ReadIniIntW(iniPath, L"FGInvertMV", fgInvertMv ? 1 : 0) != 0;
        fgFovDeg           = ReadIniDoubleW(iniPath, L"FGFovDeg", fgFovDeg);
        lowLatencyMode     = ClampInt(ReadIniIntW(iniPath, L"LowLatencyMode", lowLatencyMode), 0, 2);
        nrPasses           = ClampInt(ReadIniIntW(iniPath, L"NRPasses", nrPasses), 1, 2);
        nrPass2Preset      = ClampInt(ReadIniIntW(iniPath, L"NRPass2Preset", nrPass2Preset), 1, 2);
        nrPass2Intensity   = std::min<double>(2.0, std::max<double>(0.0, ReadIniDoubleW(iniPath, L"NRPass2Intensity", nrPass2Intensity)));

        std::wstring iniSnip = ReadIniStringW(iniPath, L"SnippetPath", L"");
        if (!iniSnip.empty() && FileExistsW(iniSnip)) snippetPath = iniSnip;
        std::wstring iniDlssg = ReadIniStringW(iniPath, L"DlssgPath", L"");
        if (!iniDlssg.empty() && FileExistsW(iniDlssg)) {
            bool isDriverStore = (ToLowerWide(iniDlssg).find(L"driverstore\\filerepository") != std::wstring::npos);
            if (!isDriverStore) {
                dlssgPath = iniDlssg;
                hasExplicitIniDlssg = true;
            } else if (dlssgPath.empty()) {
                std::wstring siblingDlssg = !snippetPath.empty()
                    ? JoinPath(GetParentDir(snippetPath), L"nvngx_dlssg.dll")
                    : L"";
                if (!FileExistsW(siblingDlssg)) {
                    dlssgPath = iniDlssg;
                }
            }
        }
    }

    if (!snippetPath.empty()) {
        std::wstring siblingDlssg = JoinPath(GetParentDir(snippetPath), L"nvngx_dlssg.dll");
        if (FileExistsW(siblingDlssg)) {
            uint64_t sibVer = GetFileVersionU64(siblingDlssg);
            uint64_t curVer = dlssgPath.empty() ? 0 : GetFileVersionU64(dlssgPath);
            bool curTooOld = !dlssgPath.empty() && IsDlssgVersionTooOld(curVer);
            bool sibIsModern = (sibVer >= kMinDlssgVersionU64);

            if (!hasExplicitIniDlssg) {
                if (dlssgPath.empty() || sibVer >= curVer) {
                    dlssgPath = siblingDlssg;
                }
            } else if (curTooOld && sibIsModern && sibVer > curVer) {
                // Auto-upgrade stale < 310.9 nvngx_dlssg.dll when a >= 310.9 sibling exists beside snippetPath
                dlssgPath = siblingDlssg;
            }
        }
    }

    JsonValue exeArr = JsonValue::MakeArray();
    for (const auto& e : exes) exeArr.Push(JsonValue::MakeWideString(e));

    JsonValue cfgObj = JsonValue::MakeObject();
    cfgObj.Set("preset", JsonValue::MakeInt(preset));
    cfgObj.Set("intensity", JsonValue::MakeDouble(intensity));
    cfgObj.Set("toneStrength", JsonValue::MakeDouble(toneStrength));
    cfgObj.Set("structureStrength", JsonValue::MakeDouble(structureStrength));
    cfgObj.Set("skinStrength", JsonValue::MakeDouble(skinStrength));
    cfgObj.Set("style", JsonValue::MakeDouble(style));
    cfgObj.Set("useAutoMask", JsonValue::MakeBool(useAutoMask));
    cfgObj.Set("fgMulti", JsonValue::MakeInt(fgMulti));
    cfgObj.Set("refreshLimitHz", JsonValue::MakeDouble(refreshLimitHz));
    cfgObj.Set("vsync", JsonValue::MakeBool(vsync));
    cfgObj.Set("producerPacing", JsonValue::MakeBool(producerPacing));
    cfgObj.Set("autoArm", JsonValue::MakeBool(autoArm));
    cfgObj.Set("pauseWhenUnfocused", JsonValue::MakeBool(pauseWhenUnfocused));
    cfgObj.Set("enhancedBarriers", JsonValue::MakeInt(enhancedBarriers));
    cfgObj.Set("blockInGameDlssG", JsonValue::MakeBool(blockInGameDlssG));
    cfgObj.Set("depthInverted", JsonValue::MakeBool(depthInverted));
    cfgObj.Set("fgInvertMv", JsonValue::MakeBool(fgInvertMv));
    cfgObj.Set("fgFovDeg", JsonValue::MakeDouble(fgFovDeg));
    cfgObj.Set("lowLatencyMode", JsonValue::MakeInt(lowLatencyMode));
    cfgObj.Set("nrPasses", JsonValue::MakeInt(nrPasses));
    cfgObj.Set("nrPass2Preset", JsonValue::MakeInt(nrPass2Preset));
    cfgObj.Set("nrPass2Intensity", JsonValue::MakeDouble(nrPass2Intensity));
    cfgObj.Set("snippetPath", JsonValue::MakeWideString(snippetPath));
    cfgObj.Set("dlssgPath", JsonValue::MakeWideString(dlssgPath));

    bool isVulkanGame = IsLikelyVulkanGameDir(gameDir, defaultTargetExe);
    if (isVulkanGame) {
        type = "vulkan_dlss";
    }

    std::string preferredProxy = !manifestProxyDll.empty()
        ? manifestProxyDll
        : (isVulkanGame
            ? "vulkan_layer"
            : (!defaultTargetExe.empty() ? DetectPreferredProxyDll(JoinPath(gameDir, defaultTargetExe)) : "version.dll"));

    DeploymentInspection insp = InspectDgnbDeployment(gameDir, defaultTargetExe, preferredProxy);
    std::string proxyDll = !insp.proxyDll.empty() ? insp.proxyDll : preferredProxy;

    res.Set("valid", JsonValue::MakeBool(true));
    res.Set("path", JsonValue::MakeWideString(gameDir));
    res.Set("resolvedFromRoot", JsonValue::MakeBool(resolvedFromRoot));
    res.Set("originalPath", JsonValue::MakeWideString(originalPath));
    res.Set("type", JsonValue::MakeString(type));
    res.Set("executables", std::move(exeArr));
    res.Set("defaultTargetExe", JsonValue::MakeWideString(defaultTargetExe));
    res.Set("proxyDll", JsonValue::MakeString(proxyDll));
    res.Set("recommendedEnhancedBarriers", JsonValue::MakeInt(recEnh));
    res.Set("deployed", JsonValue::MakeBool(insp.deployed));
    res.Set("deployment", DeploymentInspectionToJson(insp));
    res.Set("manifestMode", JsonValue::MakeString(manifestMode));
    res.Set("snippetPath", JsonValue::MakeWideString(snippetPath));
    res.Set("dlssgPath", JsonValue::MakeWideString(dlssgPath));
    res.Set("snippetInfo", BuildDllVersionInfo(snippetPath, false));
    res.Set("dlssgInfo", BuildDllVersionInfo(dlssgPath, true));
    res.Set("config", std::move(cfgObj));
    return res;
}

static JsonValue HandleBrowseFolder(HWND hwnd, const JsonValue& params) {
    std::wstring title = params.GetWideString("title", L"Select Folder");
    JsonValue res = JsonValue::MakeObject();
    res.Set("cancelled", JsonValue::MakeBool(true));
    res.Set("path", JsonValue::MakeString(""));

    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dlg.Put())))) {
        return res;
    }
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    if (!title.empty()) dlg->SetTitle(title.c_str());

    if (SUCCEEDED(dlg->Show(hwnd))) {
        ComPtr<IShellItem> item;
        if (SUCCEEDED(dlg->GetResult(item.Put())) && item) {
            PWSTR pszPath = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &pszPath)) && pszPath) {
                res.Set("cancelled", JsonValue::MakeBool(false));
                res.Set("path", JsonValue::MakeWideString(TrimTrailingSlashes(pszPath)));
                CoTaskMemFree(pszPath);
            }
        }
    }
    return res;
}

static JsonValue HandleBrowseFile(HWND hwnd, const JsonValue& params) {
    std::wstring title = params.GetWideString("title", L"Select File");
    std::string filterKind = ToLowerAscii(params.GetString("filter", "all"));

    const wchar_t* filter = L"All Files (*.*)\0*.*\0";
    if (filterKind == "exe") {
        filter = L"Executable Files (*.exe)\0*.exe\0All Files (*.*)\0*.*\0";
    } else if (filterKind == "dll") {
        filter = L"NVIDIA NGX DLL (*.dll)\0*.dll\0All Files (*.*)\0*.*\0";
    }

    wchar_t fileBuf[MAX_PATH] = {};
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = title.empty() ? nullptr : title.c_str();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER;

    JsonValue res = JsonValue::MakeObject();
    if (GetOpenFileNameW(&ofn)) {
        std::wstring pickedPath(fileBuf);
        res.Set("cancelled", JsonValue::MakeBool(false));
        res.Set("path", JsonValue::MakeWideString(pickedPath));
        if (filterKind == "dll") {
            std::wstring pickedBaseLo = ToLowerWide(GetBaseName(pickedPath));
            bool isDlssg = (pickedBaseLo == L"nvngx_dlssg.dll");
            bool isDlssnr = (pickedBaseLo.find(L"dlssnr") != std::wstring::npos);
            uint64_t ver = GetFileVersionU64(pickedPath);
            res.Set("fileVersion", JsonValue::MakeString(FormatFileVersionU64(ver)));
            res.Set("versionTooOld", JsonValue::MakeBool(isDlssg && IsDlssgVersionTooOld(ver)));
            res.Set("minRecommended", JsonValue::MakeString(isDlssg ? "310.9.0.0" : ""));

            if (isDlssnr) {
                std::wstring siblingDlssg = JoinPath(GetParentDir(pickedPath), L"nvngx_dlssg.dll");
                bool sibIsDriverStore = (ToLowerWide(siblingDlssg).find(L"driverstore\\filerepository") != std::wstring::npos);
                if (!sibIsDriverStore && FileExistsW(siblingDlssg)) {
                    res.Set("siblingDlssg", BuildDllVersionInfo(siblingDlssg, true));
                }
            }
        }
    } else {
        res.Set("cancelled", JsonValue::MakeBool(true));
        res.Set("path", JsonValue::MakeString(""));
    }
    return res;
}

static bool WriteXProcIni(
    const std::wstring& iniPath,
    const std::wstring& targetExe,
    const JsonValue& cfg,
    const GpuInfo* workerGpu,
    int defaultEnhancedBarriers
) {
    bool hasIni = FileExistsW(iniPath);
    std::wstring existingTarget = hasIni ? ReadIniStringW(iniPath, L"TargetExe", L"") : L"";
    uint32_t subsys = workerGpu ? workerGpu->subsysId : (hasIni ? (uint32_t)wcstoul(ReadIniStringW(iniPath, L"WorkerGpuSubsys", L"0").c_str(), nullptr, 0) : 0u);
    int bus         = workerGpu ? workerGpu->pciBus   : (hasIni ? ReadIniIntW(iniPath, L"WorkerGpuBus", -1) : -1);
    uint32_t luid   = workerGpu ? workerGpu->luidLow  : (hasIni ? (uint32_t)wcstoul(ReadIniStringW(iniPath, L"WorkerGpuLuidLow", L"0").c_str(), nullptr, 0) : 0u);

    std::wstring finalTarget = !targetExe.empty() ? targetExe : existingTarget;
    int rawEnh = (int)cfg.GetInt("enhancedBarriers", -1);
    int enhancedBarriers = (rawEnh < 0) ? defaultEnhancedBarriers : (rawEnh ? 1 : 0);
    int blockInGameDlssG = cfg.GetBool("blockInGameDlssG", hasIni ? (ReadIniIntW(iniPath, L"BlockInGameDlssG", 1) != 0) : true) ? 1 : 0;
    int preset           = ClampInt((int)cfg.GetInt("preset", hasIni ? ReadIniIntW(iniPath, L"Preset", 1) : 1), 1, 2);
    double intensity     = cfg.GetDouble("intensity", hasIni ? ReadIniDoubleW(iniPath, L"Intensity", 1.20) : 1.20);
    double toneStrength  = cfg.GetDouble("toneStrength", hasIni ? ReadIniDoubleW(iniPath, L"ToneStrength", 0.60) : 0.60);
    double structStrength= cfg.GetDouble("structureStrength", hasIni ? ReadIniDoubleW(iniPath, L"StructureStrength", 1.00) : 1.00);
    double skinStrength  = cfg.GetDouble("skinStrength", hasIni ? ReadIniDoubleW(iniPath, L"SkinStrength", 1.00) : 1.00);
    double style         = cfg.GetDouble("style", hasIni ? ReadIniDoubleW(iniPath, L"Style", 0.00) : 0.00);
    int useAutoMask      = cfg.GetBool("useAutoMask", hasIni ? (ReadIniIntW(iniPath, L"UseAutoMask", 1) != 0) : true) ? 1 : 0;
    int nrPasses         = ClampInt((int)cfg.GetInt("nrPasses", hasIni ? ReadIniIntW(iniPath, L"NRPasses", 1) : 1), 1, 2);
    int nrPass2Preset    = ClampInt((int)cfg.GetInt("nrPass2Preset", hasIni ? ReadIniIntW(iniPath, L"NRPass2Preset", 2) : 2), 1, 2);
    double nrPass2Int    = std::min<double>(2.0, std::max<double>(0.0, cfg.GetDouble("nrPass2Intensity", hasIni ? ReadIniDoubleW(iniPath, L"NRPass2Intensity", 0.50) : 0.50)));
    int depthInverted    = cfg.GetBool("depthInverted", hasIni ? (ReadIniIntW(iniPath, L"DepthInverted", 1) != 0) : true) ? 1 : 0;
    double mvecSignX     = cfg.GetDouble("mvecSignX", hasIni ? ReadIniDoubleW(iniPath, L"MVecSignX", 1.0) : 1.0);
    double mvecSignY     = cfg.GetDouble("mvecSignY", hasIni ? ReadIniDoubleW(iniPath, L"MVecSignY", 1.0) : 1.0);
    int fgMulti          = ClampInt((int)cfg.GetInt("fgMulti", hasIni ? ReadIniIntW(iniPath, L"FGMulti", 2) : 2), 1, 4);
    int fgInvertMv       = cfg.GetBool("fgInvertMv", hasIni ? (ReadIniIntW(iniPath, L"FGInvertMV", 0) != 0) : false) ? 1 : 0;
    double fgFovDeg      = cfg.GetDouble("fgFovDeg", hasIni ? ReadIniDoubleW(iniPath, L"FGFovDeg", 90.0) : 90.0);
    double refreshHz     = cfg.GetDouble("refreshLimitHz", hasIni ? ReadIniDoubleW(iniPath, L"RefreshLimitHz", 140.0) : 140.0);
    int autoArm          = cfg.GetBool("autoArm", hasIni ? (ReadIniIntW(iniPath, L"AutoArm", 1) != 0) : true) ? 1 : 0;
    int vsync            = cfg.GetBool("vsync", hasIni ? (ReadIniIntW(iniPath, L"Vsync", 0) != 0) : false) ? 1 : 0;
    int producerPacing   = cfg.GetBool("producerPacing", hasIni ? (ReadIniIntW(iniPath, L"ProducerPacing", 1) != 0) : true) ? 1 : 0;
    int pauseUnfocused   = cfg.GetBool("pauseWhenUnfocused", hasIni ? (ReadIniIntW(iniPath, L"PauseWhenUnfocused", 1) != 0) : true) ? 1 : 0;
    int lowLatencyMode   = ClampInt((int)cfg.GetInt("lowLatencyMode", hasIni ? ReadIniIntW(iniPath, L"LowLatencyMode", 1) : 1), 0, 2);
    std::wstring existingSnip  = hasIni ? ReadIniStringW(iniPath, L"SnippetPath", L"") : L"";
    std::wstring existingDlssg = hasIni ? ReadIniStringW(iniPath, L"DlssgPath", L"") : L"";
    std::wstring snip    = (cfg.Find("snippetPath") != nullptr) ? cfg.GetWideString("snippetPath") : existingSnip;
    std::wstring dlssg   = (cfg.Find("dlssgPath") != nullptr) ? cfg.GetWideString("dlssgPath") : existingDlssg;

    wchar_t numBuf[128] = {};
    std::wstring out;
    out.reserve(1024);
    out += L"[XPROC]\r\n";
    out += L"TargetExe=" + finalTarget + L"\r\n";
    swprintf_s(numBuf, L"EnhancedBarriers=%d\r\n", enhancedBarriers); out += numBuf;
    swprintf_s(numBuf, L"BlockInGameDlssG=%d\r\n", blockInGameDlssG); out += numBuf;
    swprintf_s(numBuf, L"WorkerGpuSubsys=0x%08X\r\n", subsys); out += numBuf;
    swprintf_s(numBuf, L"WorkerGpuBus=%d\r\n", bus); out += numBuf;
    swprintf_s(numBuf, L"WorkerGpuLuidLow=0x%08X\r\n", luid); out += numBuf;
    swprintf_s(numBuf, L"Preset=%d\r\n", preset); out += numBuf;
    swprintf_s(numBuf, L"Intensity=%.2f\r\n", intensity); out += numBuf;
    swprintf_s(numBuf, L"ToneStrength=%.2f\r\n", toneStrength); out += numBuf;
    swprintf_s(numBuf, L"StructureStrength=%.2f\r\n", structStrength); out += numBuf;
    swprintf_s(numBuf, L"SkinStrength=%.2f\r\n", skinStrength); out += numBuf;
    swprintf_s(numBuf, L"Style=%.2f\r\n", style); out += numBuf;
    swprintf_s(numBuf, L"UseAutoMask=%d\r\n", useAutoMask); out += numBuf;
    swprintf_s(numBuf, L"NRPasses=%d\r\n", nrPasses); out += numBuf;
    swprintf_s(numBuf, L"NRPass2Preset=%d\r\n", nrPass2Preset); out += numBuf;
    swprintf_s(numBuf, L"NRPass2Intensity=%.2f\r\n", nrPass2Int); out += numBuf;
    swprintf_s(numBuf, L"DepthInverted=%d\r\n", depthInverted); out += numBuf;
    swprintf_s(numBuf, L"MVecSignX=%.2f\r\n", mvecSignX); out += numBuf;
    swprintf_s(numBuf, L"MVecSignY=%.2f\r\n", mvecSignY); out += numBuf;
    swprintf_s(numBuf, L"FGMulti=%d\r\n", fgMulti); out += numBuf;
    swprintf_s(numBuf, L"FGInvertMV=%d\r\n", fgInvertMv); out += numBuf;
    swprintf_s(numBuf, L"FGFovDeg=%.1f\r\n", fgFovDeg); out += numBuf;
    swprintf_s(numBuf, L"RefreshLimitHz=%.1f\r\n", refreshHz); out += numBuf;
    swprintf_s(numBuf, L"AutoArm=%d\r\n", autoArm); out += numBuf;
    swprintf_s(numBuf, L"Vsync=%d\r\n", vsync); out += numBuf;
    swprintf_s(numBuf, L"ProducerPacing=%d\r\n", producerPacing); out += numBuf;
    swprintf_s(numBuf, L"PauseWhenUnfocused=%d\r\n", pauseUnfocused); out += numBuf;
    swprintf_s(numBuf, L"LowLatencyMode=%d\r\n", lowLatencyMode); out += numBuf;
    out += L"SnippetPath=" + snip + L"\r\n";
    out += L"DlssgPath=" + dlssg + L"\r\n";

    std::vector<uint8_t> bytes;
    bytes.reserve(2 + out.size() * 2);
    bytes.push_back(0xFF);
    bytes.push_back(0xFE);
    const uint8_t* raw = (const uint8_t*)out.data();
    bytes.insert(bytes.end(), raw, raw + out.size() * sizeof(wchar_t));

    std::wstring tmpPath = iniPath + L".tmp";
    {
        UniqueHandle f(CreateFileW(tmpPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!f.Valid()) return false;
        const uint8_t* ptr = bytes.data();
        size_t writtenTotal = 0;
        while (writtenTotal < bytes.size()) {
            DWORD chunk = (DWORD)std::min<size_t>(bytes.size() - writtenTotal, 1024 * 1024);
            DWORD wr = 0;
            if (!WriteFile(f.h, ptr + writtenTotal, chunk, &wr, nullptr) || wr == 0) {
                f.Close();
                DeleteFileW(tmpPath.c_str());
                return false;
            }
            writtenTotal += wr;
        }
        FlushFileBuffers(f.h);
    }

    for (int attempt = 0; attempt < 4; ++attempt) {
        if (MoveFileExW(tmpPath.c_str(), iniPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            return true;
        }
        if (attempt < 3) Sleep(5);
    }
    DeleteFileW(tmpPath.c_str());
    return false;
}

static bool FilesAreByteEqual(const std::wstring& a, const std::wstring& b) {
    UniqueHandle fa(CreateFileW(a.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    UniqueHandle fb(CreateFileW(b.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!fa.Valid() || !fb.Valid()) return false;

    LARGE_INTEGER szA = {}, szB = {};
    if (!GetFileSizeEx(fa.h, &szA) || !GetFileSizeEx(fb.h, &szB)) return false;
    if (szA.QuadPart != szB.QuadPart || szA.QuadPart < 0) return false;
    if (szA.QuadPart == 0) return true;

    constexpr size_t kChunkBytes = 65536;
    std::vector<uint8_t> bufA(kChunkBytes);
    std::vector<uint8_t> bufB(kChunkBytes);

    auto readExact = [](HANDLE h, uint8_t* dst, DWORD want, DWORD& got) -> bool {
        got = 0;
        while (got < want) {
            DWORD rd = 0;
            if (!ReadFile(h, dst + got, want - got, &rd, nullptr)) return false;
            if (rd == 0) break;
            got += rd;
        }
        return true;
    };

    uint64_t remaining = (uint64_t)szA.QuadPart;
    while (remaining > 0) {
        DWORD want = (DWORD)std::min<uint64_t>(remaining, kChunkBytes);
        DWORD gotA = 0, gotB = 0;
        if (!readExact(fa.h, bufA.data(), want, gotA) || !readExact(fb.h, bufB.data(), want, gotB)) {
            return false;
        }
        if (gotA != want || gotB != want) return false;
        if (memcmp(bufA.data(), bufB.data(), want) != 0) return false;
        remaining -= want;
    }
    return true;
}

static void FindExactFilesBounded(
    const std::wstring& dir,
    const std::wstring& targetLower,
    int depth,
    int maxDepth,
    std::vector<std::wstring>& outPaths,
    std::map<std::wstring, bool>& seenLower
) {
    if (depth > maxDepth || !DirExistsW(dir)) return;

    WIN32_FIND_DATAW fd = {};
    HANDLE hFind = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    std::vector<std::wstring> subdirs;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring full = JoinPath(dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            std::wstring lo = ToLowerWide(fd.cFileName);
            if (lo != L".git" && lo != L"node_modules" && lo != L"xproc" && lo != L"$recycle.bin") {
                subdirs.push_back(full);
            }
        } else {
            if (ToLowerWide(fd.cFileName) == targetLower) {
                std::wstring key = ToLowerWide(full);
                if (!seenLower.count(key)) {
                    seenLower[key] = true;
                    outPaths.push_back(full);
                }
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);

    if (depth >= maxDepth) return;
    for (const auto& sub : subdirs) {
        FindExactFilesBounded(sub, targetLower, depth + 1, maxDepth, outPaths, seenLower);
    }
}

static std::vector<std::wstring> CollectStreamlineDlssGFiles(const std::wstring& gameDir, const std::wstring& targetLower) {
    std::vector<std::wstring> results;
    std::map<std::wstring, bool> seenLower;

    // (a) Target binary directory itself (depth <= 2)
    FindExactFilesBounded(gameDir, targetLower, 0, 2, results, seenLower);

    // (b) UE4/UE5 <ueRoot>\Engine\Plugins subtree (depth <= 8)
    std::wstring ueRoot = ResolveGameRootForPlugins(gameDir);
    if (!ueRoot.empty()) {
        std::wstring enginePlugins = JoinPath(ueRoot, L"Engine\\Plugins");
        if (DirExistsW(enginePlugins)) {
            FindExactFilesBounded(enginePlugins, targetLower, 0, 8, results, seenLower);
        }
    }
    return results;
}

static bool IsOurBridgeProxy(const std::wstring& dllPath, const std::wstring& srcProxyPath) {
    if (FilesAreByteEqual(dllPath, srcProxyPath)) return true;
    std::string bytes;
    if (!ReadAllBytes(dllPath, bytes)) return false;
    // Check for our unique internal marker strings in xproc_producer.cpp
    return bytes.find("DualGpuNeuralBridgeShm_v2") != std::string::npos ||
           bytes.find("xproc_mgpu.ini") != std::string::npos;
}

static JsonValue DeploymentChecksToJson(const DeploymentInspection& insp) {
    JsonValue checks = JsonValue::MakeObject();
    checks.Set("proxyPresent", JsonValue::MakeBool(insp.proxyPresent));
    checks.Set("proxyIsDgnb", JsonValue::MakeBool(insp.proxyIsDgnb));
    checks.Set("proxyUpToDate", JsonValue::MakeBool(insp.proxyUpToDate));
    checks.Set("workerPresent", JsonValue::MakeBool(insp.workerPresent));
    checks.Set("workerUpToDate", JsonValue::MakeBool(insp.workerUpToDate));
    checks.Set("iniPresent", JsonValue::MakeBool(insp.iniPresent));
    checks.Set("manifestPresent", JsonValue::MakeBool(insp.manifestPresent));
    checks.Set("iniTargetMatch", JsonValue::MakeBool(insp.iniTargetMatch));
    checks.Set("gpuBindingPresent", JsonValue::MakeBool(insp.gpuBindingPresent));
    checks.Set("streamlineDlssGUnshielded", JsonValue::MakeInt(insp.streamlineDlssGUnshielded));
    checks.Set("streamlineDlssGShielded", JsonValue::MakeInt(insp.streamlineDlssGShielded));
    return checks;
}

static JsonValue DeploymentInspectionToJson(const DeploymentInspection& insp) {
    JsonValue obj = JsonValue::MakeObject();
    obj.Set("status", JsonValue::MakeString(insp.status));
    obj.Set("deployed", JsonValue::MakeBool(insp.deployed));
    obj.Set("needsUpdate", JsonValue::MakeBool(insp.needsUpdate));
    obj.Set("proxyDll", JsonValue::MakeString(insp.proxyDll));
    obj.Set("targetExe", JsonValue::MakeWideString(insp.targetExe));
    obj.Set("checks", DeploymentChecksToJson(insp));
    return obj;
}

static constexpr wchar_t kVkImplicitLayersSubkey[] = L"Software\\Khronos\\Vulkan\\ImplicitLayers";

static bool IsVkLayerRegisteredEnabledW(const std::wstring& jsonPath) {
    if (jsonPath.empty()) return false;
    UniqueRegKey rk;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kVkImplicitLayersSubkey, 0, KEY_READ, &rk.k) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0, val = 1, bytes = sizeof(val);
    if (RegQueryValueExW(rk.k, jsonPath.c_str(), nullptr, &type, (LPBYTE)&val, &bytes) != ERROR_SUCCESS) {
        return false;
    }
    return (type == REG_DWORD && bytes == sizeof(DWORD) && val == 0);
}

static bool UnregisterVkLayerJsonW(const std::wstring& jsonPath) {
    if (jsonPath.empty()) return false;
    UniqueRegKey rk;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kVkImplicitLayersSubkey, 0, KEY_WRITE, &rk.k) != ERROR_SUCCESS) {
        return false;
    }
    return RegDeleteValueW(rk.k, jsonPath.c_str()) == ERROR_SUCCESS;
}

static DeploymentInspection InspectDgnbDeployment(
    const std::wstring& gameDir,
    const std::wstring& targetExe,
    const std::string& preferredProxy
) {
    DeploymentInspection insp;
    if (gameDir.empty() || !DirExistsW(gameDir)) {
        return insp;
    }

    std::wstring xprocDir = JoinPath(gameDir, L"xproc");
    std::wstring manifestPath = JoinPath(xprocDir, L"bridge_manifest.json");
    std::wstring iniPath = JoinPath(xprocDir, L"xproc_mgpu.ini");

    std::string manifestProxy;
    std::wstring manifestTarget;
    std::wstring manifestVkJson;
    insp.manifestPresent = FileExistsW(manifestPath);
    if (insp.manifestPresent) {
        std::string mText = ReadTextFileAsUtf8(manifestPath);
        JsonValue mJson;
        std::string perr;
        if (JsonParser(mText).Parse(mJson, perr)) {
            manifestProxy = mJson.GetString("proxyDllName");
            if (manifestProxy.empty()) manifestProxy = mJson.GetString("proxyDll");
            manifestTarget = mJson.GetWideString("targetExe");
            manifestVkJson = mJson.GetWideString("vkLayerJsonPath");
        }
    }

    insp.iniPresent = FileExistsW(iniPath);
    std::wstring iniTarget = insp.iniPresent ? ReadIniStringW(iniPath, L"TargetExe", L"") : L"";
    if (insp.iniPresent && !iniTarget.empty()) {
        if (iniTarget == L"*") {
            insp.iniTargetMatch = true;
        } else if (!targetExe.empty()) {
            insp.iniTargetMatch = (_wcsicmp(iniTarget.c_str(), targetExe.c_str()) == 0);
        } else {
            insp.iniTargetMatch = true;
        }
    }

    std::wstring effTargetExe = !targetExe.empty()
        ? targetExe
        : ((!iniTarget.empty() && iniTarget != L"*") ? iniTarget : manifestTarget);
    if (effTargetExe.empty() && iniTarget == L"*") {
        effTargetExe = L"*";
    }
    insp.targetExe = effTargetExe;

    std::wstring exeDir = GetExeDirW();
    std::wstring srcVer     = JoinPath(exeDir, L"core\\xproc_proxy_version.dll");
    std::wstring srcXin     = JoinPath(exeDir, L"core\\xproc_proxy_xinput.dll");
    std::wstring srcVkLayer = JoinPath(exeDir, L"core\\xproc_vk_layer.dll");
    std::wstring vkLayerDll = JoinPath(xprocDir, L"xproc_vk_layer.dll");
    std::wstring vkLayerJson = !manifestVkJson.empty() ? manifestVkJson : JoinPath(xprocDir, L"xproc_vk_layer.json");

    std::string effectiveProxy;
    if (manifestProxy == "version.dll" || manifestProxy == "xinput1_4.dll" || manifestProxy == "vulkan_layer") {
        effectiveProxy = manifestProxy;
    } else if (FileExistsW(vkLayerDll)) {
        effectiveProxy = "vulkan_layer";
    } else if (FileExistsW(JoinPath(gameDir, L"version.dll")) &&
               IsOurBridgeProxy(JoinPath(gameDir, L"version.dll"), srcVer)) {
        effectiveProxy = "version.dll";
    } else if (FileExistsW(JoinPath(gameDir, L"xinput1_4.dll")) &&
               IsOurBridgeProxy(JoinPath(gameDir, L"xinput1_4.dll"), srcXin)) {
        effectiveProxy = "xinput1_4.dll";
    } else if (!preferredProxy.empty()) {
        effectiveProxy = preferredProxy;
    } else {
        effectiveProxy = "version.dll";
    }
    insp.proxyDll = effectiveProxy;

    bool anyVkLayerArtifact = false;
    if (effectiveProxy == "vulkan_layer") {
        bool dllOk  = FileExistsW(vkLayerDll);
        bool jsonOk = FileExistsW(vkLayerJson);
        bool regOk  = IsVkLayerRegisteredEnabledW(vkLayerJson);
        anyVkLayerArtifact = dllOk || jsonOk || regOk;
        insp.proxyPresent  = dllOk;
        insp.proxyIsDgnb   = dllOk && jsonOk && regOk;
        insp.proxyUpToDate = insp.proxyIsDgnb && FileExistsW(srcVkLayer) && FilesAreByteEqual(vkLayerDll, srcVkLayer);
    } else {
        std::wstring srcProxy = (effectiveProxy == "xinput1_4.dll") ? srcXin : srcVer;
        std::wstring dstProxy = JoinPath(gameDir, Utf8ToWide(effectiveProxy));
        insp.proxyPresent = FileExistsW(dstProxy);
        insp.proxyIsDgnb = insp.proxyPresent && IsOurBridgeProxy(dstProxy, srcProxy);
        insp.proxyUpToDate = insp.proxyIsDgnb && FileExistsW(srcProxy) && FilesAreByteEqual(dstProxy, srcProxy);
    }

    std::wstring srcWorker = JoinPath(exeDir, L"core\\nvngx.dll_xproc_worker.exe");
    std::wstring dstWorker = JoinPath(xprocDir, L"nvngx.dll_xproc_worker.exe");
    insp.workerPresent = FileExistsW(dstWorker);
    insp.workerUpToDate = insp.workerPresent && FileExistsW(srcWorker) && FilesAreByteEqual(dstWorker, srcWorker);

    const wchar_t* kGpuPrefKey = L"Software\\Microsoft\\DirectX\\UserGpuPreferences";
    if (!effTargetExe.empty() && effTargetExe != L"*") {
        std::wstring regVal = ReadRegString(HKEY_CURRENT_USER, kGpuPrefKey, JoinPath(gameDir, effTargetExe).c_str());
        if (ToLowerWide(regVal).find(L"specificadapter=") != std::wstring::npos) {
            insp.gpuBindingPresent = true;
        }
    } else {
        auto exes = ListExesInDir(gameDir);
        for (const auto& e : exes) {
            std::wstring regVal = ReadRegString(HKEY_CURRENT_USER, kGpuPrefKey, JoinPath(gameDir, e.name).c_str());
            if (ToLowerWide(regVal).find(L"specificadapter=") != std::wstring::npos) {
                insp.gpuBindingPresent = true;
                if (insp.targetExe.empty()) insp.targetExe = e.name;
                break;
            }
        }
    }

    bool coreInstalled = insp.proxyIsDgnb && insp.workerPresent && insp.iniPresent;
    bool anyArtifact   = insp.proxyIsDgnb || anyVkLayerArtifact || insp.workerPresent || insp.manifestPresent || insp.iniPresent;
    if (!anyArtifact) {
        insp.status = "not_deployed";
        insp.deployed = false;
        insp.needsUpdate = false;
        return insp;
    }

    insp.streamlineDlssGUnshielded = (int)CollectStreamlineDlssGFiles(gameDir, L"sl.dlss_g.dll").size();
    insp.streamlineDlssGShielded   = (int)CollectStreamlineDlssGFiles(gameDir, L"sl.dlss_g.dll.orig_bak").size();

    if (coreInstalled && insp.gpuBindingPresent) {
        if (insp.proxyUpToDate && insp.workerUpToDate && insp.iniTargetMatch && insp.streamlineDlssGUnshielded == 0) {
            insp.status = "deployed_latest";
            insp.deployed = true;
            insp.needsUpdate = false;
        } else {
            insp.status = "deployed_outdated";
            insp.deployed = true;
            insp.needsUpdate = true;
        }
    } else {
        insp.status = "partial";
        insp.deployed = false;
        insp.needsUpdate = true;
    }

    return insp;
}

static bool HandleDeployBridge(const JsonValue& params, JsonValue& outData, std::string& errOut) {
    std::wstring gameDir = TrimTrailingSlashes(params.GetWideString("gameDir"));
    std::string mode = params.GetString("mode", "d3d12_dlss");
    std::wstring targetExe = params.GetWideString("targetExe");

    int gameGpuIdx   = (int)params.GetInt("gameGpuIndex", (int)params.GetInt("gameGpu", 0));
    int workerGpuIdx = (int)params.GetInt("workerGpuIndex", (int)params.GetInt("workerGpu", 0));

    const JsonValue* cfgPtr = params.Find("config");
    JsonValue emptyCfg = JsonValue::MakeObject();
    const JsonValue& cfg = (cfgPtr && cfgPtr->type == JsonValue::Type::Object) ? *cfgPtr : emptyCfg;

    if (gameDir.empty() || !DirExistsW(gameDir)) {
        errOut = "Invalid game directory: " + WideToUtf8(gameDir);
        return false;
    }
    if (targetExe.empty()) {
        errOut = "targetExe is required.";
        return false;
    }

    std::wstring exeDir = GetExeDirW();
    std::wstring srcWorker = JoinPath(exeDir, L"core\\nvngx.dll_xproc_worker.exe");
    std::string reqProxy = params.GetString("proxyDll");
    std::string proxyDllName;
    if (reqProxy == "version.dll" || reqProxy == "xinput1_4.dll" || reqProxy == "vulkan_layer") {
        proxyDllName = reqProxy;
    } else if (mode == "vulkan_dlss") {
        proxyDllName = "vulkan_layer";
    } else {
        proxyDllName = DetectPreferredProxyDll(JoinPath(gameDir, targetExe));
    }

    std::wstring srcProducer;
    if (proxyDllName == "vulkan_layer") {
        srcProducer = JoinPath(exeDir, L"core\\xproc_vk_layer.dll");
    } else if (proxyDllName == "version.dll") {
        srcProducer = JoinPath(exeDir, L"core\\xproc_proxy_version.dll");
    } else {
        srcProducer = JoinPath(exeDir, L"core\\xproc_proxy_xinput.dll");
    }

    if (!FileExistsW(srcWorker)) {
        errOut = "Missing core worker binary: " + WideToUtf8(srcWorker);
        return false;
    }
    if (!FileExistsW(srcProducer)) {
        errOut = (proxyDllName == "vulkan_layer")
            ? ("Missing core Vulkan layer binary: " + WideToUtf8(srcProducer))
            : ("Missing core producer DLL: " + WideToUtf8(srcProducer));
        return false;
    }

    std::wstring snippetPath = cfg.GetWideString("snippetPath");
    if (!snippetPath.empty() && !FileExistsW(snippetPath)) {
        errOut = "Configured nvngx_dlssnr.dll not found: " + WideToUtf8(snippetPath);
        return false;
    }
    std::wstring dlssgPath = cfg.GetWideString("dlssgPath");
    if (!dlssgPath.empty() && !FileExistsW(dlssgPath)) {
        errOut = "Configured nvngx_dlssg.dll not found: " + WideToUtf8(dlssgPath);
        return false;
    }

    const std::vector<GpuInfo>& gpus = GetCachedGpus(true);
    if (gpus.empty()) {
        errOut = "No DXGI hardware GPUs detected.";
        return false;
    }
    if (gameGpuIdx < 0 || gameGpuIdx >= (int)gpus.size()) gameGpuIdx = 0;
    if (workerGpuIdx < 0 || workerGpuIdx >= (int)gpus.size()) workerGpuIdx = 0;
    if (gpus.size() >= 2 && gameGpuIdx == workerGpuIdx) {
        errOut = "Game GPU and Worker GPU cannot be the same adapter in dual-GPU mode.";
        return false;
    }
    const GpuInfo& gameGpu   = gpus[(size_t)gameGpuIdx];
    const GpuInfo& workerGpu = gpus[(size_t)workerGpuIdx];

    std::wstring xprocDir = JoinPath(gameDir, L"xproc");
    if (!EnsureDirRecursiveW(xprocDir)) {
        errOut = "Failed to create xproc directory: " + WideToUtf8(xprocDir);
        return false;
    }

    std::wstring manifestPath = JoinPath(xprocDir, L"bridge_manifest.json");

    // Preserve original backups from any prior deployment manifest!
    std::string preservedProxyBackup;
    std::vector<JsonValue> preservedRegBackups;
    std::map<std::wstring, bool> knownRegBackupPaths;
    std::vector<std::pair<std::wstring, std::wstring>> preservedDlssGBackups;
    std::map<std::wstring, bool> knownDlssGOriginals;
    if (FileExistsW(manifestPath)) {
        std::string mText = ReadTextFileAsUtf8(manifestPath);
        JsonValue oldManifest;
        std::string perr;
        if (JsonParser(mText).Parse(oldManifest, perr)) {
            preservedProxyBackup = oldManifest.GetString("proxyBackup");
            const JsonValue* oldReg = oldManifest.Find("registryBackups");
            if (oldReg && oldReg->type == JsonValue::Type::Array) {
                for (const auto& item : oldReg->arrVal) {
                    std::wstring vn = item.GetWideString("valueName");
                    if (!vn.empty()) {
                        knownRegBackupPaths[ToLowerWide(vn)] = true;
                        preservedRegBackups.push_back(item);
                    }
                }
            }
            const JsonValue* oldDlssg = oldManifest.Find("disabledDlssGBackups");
            if (oldDlssg && oldDlssg->type == JsonValue::Type::Array) {
                for (const auto& item : oldDlssg->arrVal) {
                    std::wstring origP = item.GetWideString("originalPath");
                    std::wstring bakP  = item.GetWideString("backupPath");
                    if (!origP.empty() && !bakP.empty()) {
                        knownDlssGOriginals[ToLowerWide(origP)] = true;
                        preservedDlssGBackups.emplace_back(origP, bakP);
                    }
                }
            }
        }
    }

    // Target registry executable path
    std::vector<std::wstring> regExeTargets;
    regExeTargets.push_back(JoinPath(gameDir, targetExe));

    // Snapshot HKCU\Software\Microsoft\DirectX\UserGpuPreferences before overwriting
    const wchar_t* kGpuPrefKey = L"Software\\Microsoft\\DirectX\\UserGpuPreferences";
    {
        UniqueRegKey rk;
        DWORD disp = 0;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kGpuPrefKey, 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &rk.k, &disp) != ERROR_SUCCESS) {
            errOut = "Failed to open HKCU UserGpuPreferences registry key.";
            return false;
        }
        for (const auto& targetFull : regExeTargets) {
            std::wstring keyLo = ToLowerWide(targetFull);
            if (knownRegBackupPaths.count(keyLo)) continue;

            DWORD type = 0, bytes = 0;
            LONG qres = RegQueryValueExW(rk.k, targetFull.c_str(), nullptr, &type, nullptr, &bytes);
            JsonValue rec = JsonValue::MakeObject();
            rec.Set("valueName", JsonValue::MakeWideString(targetFull));
            if (qres == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && bytes > 0) {
                std::wstring valBuf((bytes / sizeof(wchar_t)) + 1, L'\0');
                if (RegQueryValueExW(rk.k, targetFull.c_str(), nullptr, &type, (LPBYTE)&valBuf[0], &bytes) == ERROR_SUCCESS) {
                    valBuf.resize(wcsnlen(valBuf.c_str(), valBuf.size()));
                    rec.Set("existed", JsonValue::MakeBool(true));
                    rec.Set("originalValue", JsonValue::MakeWideString(valBuf));
                } else {
                    rec.Set("existed", JsonValue::MakeBool(false));
                    rec.Set("originalValue", JsonValue::MakeString(""));
                }
            } else {
                rec.Set("existed", JsonValue::MakeBool(false));
                rec.Set("originalValue", JsonValue::MakeString(""));
            }
            knownRegBackupPaths[keyLo] = true;
            preservedRegBackups.push_back(std::move(rec));
        }
    }

    // Copy Worker EXE
    std::vector<std::wstring> createdFiles;
    std::wstring dstWorker = JoinPath(xprocDir, L"nvngx.dll_xproc_worker.exe");
    if (!CopyFileW(srcWorker.c_str(), dstWorker.c_str(), FALSE)) {
        errOut = "Failed to copy worker EXE (is the game currently running?): Win32 error " + std::to_string(GetLastError());
        return false;
    }
    createdFiles.push_back(dstWorker);

    std::wstring vkLayerJsonPath;
    if (proxyDllName == "vulkan_layer") {
        // Clean up / restore any previously injected DGNB proxy DLL in gameDir
        const std::pair<const wchar_t*, const wchar_t*> kOldProxies[] = {
            { L"version.dll",   L"core\\xproc_proxy_version.dll" },
            { L"xinput1_4.dll", L"core\\xproc_proxy_xinput.dll" }
        };
        for (const auto& op : kOldProxies) {
            std::wstring oldSrc = JoinPath(exeDir, op.second);
            std::wstring oldDst = JoinPath(gameDir, op.first);
            std::wstring oldBak = oldDst + L".orig_bak";
            if (FileExistsW(oldDst) && (FileExistsW(oldBak) || (FileExistsW(oldSrc) && IsOurBridgeProxy(oldDst, oldSrc)))) {
                DeleteFileW(oldDst.c_str());
            }
            if (FileExistsW(oldBak)) {
                MoveFileExW(oldBak.c_str(), oldDst.c_str(), MOVEFILE_REPLACE_EXISTING);
            }
        }
        preservedProxyBackup.clear();

        std::wstring dstVkLayer = JoinPath(xprocDir, L"xproc_vk_layer.dll");
        if (!CopyFileW(srcProducer.c_str(), dstVkLayer.c_str(), FALSE)) {
            errOut = "Failed to copy xproc_vk_layer.dll (is the game running?): Win32 error " + std::to_string(GetLastError());
            return false;
        }
        createdFiles.push_back(dstVkLayer);

        vkLayerJsonPath = JoinPath(xprocDir, L"xproc_vk_layer.json");
        JsonValue disableEnv = JsonValue::MakeObject();
        disableEnv.Set("DISABLE_DGNB_VK_LAYER", JsonValue::MakeString("1"));
        JsonValue functionsObj = JsonValue::MakeObject();
        functionsObj.Set("vkNegotiateLoaderLayerInterfaceVersion", JsonValue::MakeString("vkNegotiateLoaderLayerInterfaceVersion"));
        functionsObj.Set("vkGetInstanceProcAddr", JsonValue::MakeString("vkGetInstanceProcAddr"));
        functionsObj.Set("vkGetDeviceProcAddr", JsonValue::MakeString("vkGetDeviceProcAddr"));
        JsonValue layerObj = JsonValue::MakeObject();
        layerObj.Set("name", JsonValue::MakeString("VK_LAYER_DGNB_xproc_bridge"));
        layerObj.Set("type", JsonValue::MakeString("GLOBAL"));
        layerObj.Set("library_path", JsonValue::MakeString(".\\xproc_vk_layer.dll"));
        layerObj.Set("api_version", JsonValue::MakeString("1.3.0"));
        layerObj.Set("implementation_version", JsonValue::MakeString("1"));
        layerObj.Set("description", JsonValue::MakeString("DualGPU-NeuralBridge Cross-Process Vulkan Producer Layer"));
        layerObj.Set("functions", std::move(functionsObj));
        layerObj.Set("disable_environment", std::move(disableEnv));

        JsonValue vkManifest = JsonValue::MakeObject();
        vkManifest.Set("file_format_version", JsonValue::MakeString("1.1.2"));
        vkManifest.Set("layer", std::move(layerObj));

        if (!WriteUtf8File(vkLayerJsonPath, vkManifest.Dump(2))) {
            errOut = "Failed to write xproc_vk_layer.json";
            return false;
        }
        createdFiles.push_back(vkLayerJsonPath);

        UniqueRegKey rkVk;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kVkImplicitLayersSubkey, 0, nullptr, 0, KEY_WRITE, nullptr, &rkVk.k, nullptr) != ERROR_SUCCESS) {
            errOut = "Failed to open HKCU Vulkan ImplicitLayers registry key for writing.";
            return false;
        }
        DWORD zeroVal = 0;
        if (RegSetValueExW(rkVk.k, vkLayerJsonPath.c_str(), 0, REG_DWORD, (const BYTE*)&zeroVal, sizeof(zeroVal)) != ERROR_SUCCESS) {
            errOut = "Failed to register Vulkan ImplicitLayer in HKCU.";
            return false;
        }
    } else {
        // Ensure no stale Vulkan layer registration remains if switching from Vulkan -> D3D12
        std::wstring staleVkJson = JoinPath(xprocDir, L"xproc_vk_layer.json");
        std::wstring staleVkDll  = JoinPath(xprocDir, L"xproc_vk_layer.dll");
        UnregisterVkLayerJsonW(staleVkJson);
        if (FileExistsW(staleVkJson)) DeleteFileW(staleVkJson.c_str());
        if (FileExistsW(staleVkDll))  DeleteFileW(staleVkDll.c_str());

        std::wstring proxyWide = Utf8ToWide(proxyDllName);
        std::wstring dstProxy = JoinPath(gameDir, proxyWide);
        std::wstring bakProxy = dstProxy + L".orig_bak";
        if (FileExistsW(dstProxy) && !FileExistsW(bakProxy) && preservedProxyBackup.empty()) {
            if (!IsOurBridgeProxy(dstProxy, srcProducer)) {
                if (!MoveFileExW(dstProxy.c_str(), bakProxy.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                    errOut = "Failed to back up existing " + proxyDllName + ": Win32 error " + std::to_string(GetLastError());
                    return false;
                }
                preservedProxyBackup = WideToUtf8(bakProxy);
            }
        } else if (FileExistsW(bakProxy) && preservedProxyBackup.empty()) {
            preservedProxyBackup = WideToUtf8(bakProxy);
        }

        if (!CopyFileW(srcProducer.c_str(), dstProxy.c_str(), FALSE)) {
            errOut = "Failed to copy " + proxyDllName + " (is the game running?): Win32 error " + std::to_string(GetLastError());
            return false;
        }
        createdFiles.push_back(dstProxy);
    }
    std::wstring launchTarget = JoinPath(gameDir, targetExe);

    // Shield in-game Streamline sl.dlss_g.dll (prevents headless Game GPU crash & double-FG)
    std::vector<std::wstring> foundDlssG = CollectStreamlineDlssGFiles(gameDir, L"sl.dlss_g.dll");
    for (const auto& origDlssG : foundDlssG) {
        std::wstring bakDlssG = origDlssG + L".orig_bak";
        if (!FileExistsW(bakDlssG)) {
            if (!MoveFileExW(origDlssG.c_str(), bakDlssG.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                errOut = "Failed to shield Streamline sl.dlss_g.dll (" + WideToUtf8(origDlssG) + "): Win32 error " + std::to_string(GetLastError());
                return false;
            }
        } else {
            // Preserve the original .orig_bak if a game update re-introduced sl.dlss_g.dll
            if (!DeleteFileW(origDlssG.c_str())) {
                errOut = "Failed to remove duplicate sl.dlss_g.dll (" + WideToUtf8(origDlssG) + "): Win32 error " + std::to_string(GetLastError());
                return false;
            }
        }
        std::wstring origKey = ToLowerWide(origDlssG);
        if (!knownDlssGOriginals.count(origKey)) {
            knownDlssGOriginals[origKey] = true;
            preservedDlssGBackups.emplace_back(origDlssG, bakDlssG);
        }
    }
    // Also retain any pre-existing .orig_bak entries not yet in manifest
    std::vector<std::wstring> existingDlssGBaks = CollectStreamlineDlssGFiles(gameDir, L"sl.dlss_g.dll.orig_bak");
    const size_t kBakSuffixLen = wcslen(L".orig_bak");
    for (const auto& bakDlssG : existingDlssGBaks) {
        if (bakDlssG.size() > kBakSuffixLen) {
            std::wstring origDlssG = bakDlssG.substr(0, bakDlssG.size() - kBakSuffixLen);
            std::wstring origKey = ToLowerWide(origDlssG);
            if (!knownDlssGOriginals.count(origKey)) {
                knownDlssGOriginals[origKey] = true;
                preservedDlssGBackups.emplace_back(origDlssG, bakDlssG);
            }
        }
    }

    // Write xproc_mgpu.ini
    std::wstring iniPath = JoinPath(xprocDir, L"xproc_mgpu.ini");
    if (!WriteXProcIni(iniPath, targetExe, cfg, &workerGpu, 0)) {
        errOut = "Failed to write xproc_mgpu.ini";
        return false;
    }
    createdFiles.push_back(iniPath);

    // Apply UserGpuPreferences registry binding to Game GPU
    wchar_t gpuPrefVal[128] = {};
    swprintf_s(gpuPrefVal, L"SpecificAdapter=%04X&%04X&%08X;GpuPreference=1073741824;",
               gameGpu.vendorId & 0xFFFFu, gameGpu.deviceId & 0xFFFFu, gameGpu.subsysId);

    JsonValue regKeysArr = JsonValue::MakeArray();
    {
        UniqueRegKey rk;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, kGpuPrefKey, 0, nullptr, 0, KEY_WRITE, nullptr, &rk.k, nullptr) != ERROR_SUCCESS) {
            errOut = "Failed to open HKCU UserGpuPreferences for writing.";
            return false;
        }
        DWORD cbData = (DWORD)((wcslen(gpuPrefVal) + 1) * sizeof(wchar_t));
        for (const auto& targetFull : regExeTargets) {
            if (RegSetValueExW(rk.k, targetFull.c_str(), 0, REG_SZ, (const BYTE*)gpuPrefVal, cbData) != ERROR_SUCCESS) {
                errOut = "Failed to set UserGpuPreferences for " + WideToUtf8(targetFull);
                return false;
            }
            regKeysArr.Push(JsonValue::MakeWideString(targetFull));
        }
    }

    // Write bridge_manifest.json
    createdFiles.push_back(manifestPath);
    JsonValue createdArr = JsonValue::MakeArray();
    for (const auto& cf : createdFiles) createdArr.Push(JsonValue::MakeWideString(cf));
    JsonValue regBackupsArr = JsonValue::MakeArray();
    for (const auto& rb : preservedRegBackups) regBackupsArr.Push(rb);
    JsonValue dlssgBackupsArr = JsonValue::MakeArray();
    for (const auto& db : preservedDlssGBackups) {
        JsonValue item = JsonValue::MakeObject();
        item.Set("originalPath", JsonValue::MakeWideString(db.first));
        item.Set("backupPath", JsonValue::MakeWideString(db.second));
        dlssgBackupsArr.Push(std::move(item));
    }

    JsonValue manifest = JsonValue::MakeObject();
    manifest.Set("version", JsonValue::MakeInt(1));
    manifest.Set("mode", JsonValue::MakeString(mode));
    manifest.Set("targetExe", JsonValue::MakeWideString(targetExe));
    manifest.Set("proxyDllName", JsonValue::MakeString(proxyDllName));
    manifest.Set("proxyDll", JsonValue::MakeString(proxyDllName));
    if (!vkLayerJsonPath.empty()) {
        manifest.Set("vkLayerJsonPath", JsonValue::MakeWideString(vkLayerJsonPath));
    }
    manifest.Set("proxyBackup", JsonValue::MakeString(preservedProxyBackup));
    manifest.Set("disabledDlssGBackups", std::move(dlssgBackupsArr));
    manifest.Set("createdFiles", std::move(createdArr));
    manifest.Set("registryBackups", std::move(regBackupsArr));
    manifest.Set("gameGpuIndex", JsonValue::MakeInt(gameGpuIdx));
    manifest.Set("workerGpuIndex", JsonValue::MakeInt(workerGpuIdx));
    manifest.Set("gpuPreferenceValue", JsonValue::MakeWideString(gpuPrefVal));

    if (!WriteUtf8File(manifestPath, manifest.Dump(2))) {
        errOut = "Failed to write bridge_manifest.json";
        return false;
    }

    outData = JsonValue::MakeObject();
    outData.Set("deployed", JsonValue::MakeBool(true));
    outData.Set("mode", JsonValue::MakeString(mode));
    outData.Set("proxyDll", JsonValue::MakeString(proxyDllName));
    if (!vkLayerJsonPath.empty()) {
        outData.Set("vkLayerJsonPath", JsonValue::MakeWideString(vkLayerJsonPath));
    }
    outData.Set("disabledInGameDlssGCount", JsonValue::MakeInt((int)preservedDlssGBackups.size()));
    outData.Set("iniPath", JsonValue::MakeWideString(iniPath));
    outData.Set("registryKeys", std::move(regKeysArr));
    outData.Set("launchTarget", JsonValue::MakeWideString(launchTarget));
    return true;
}

static bool HandleUninstallBridge(const JsonValue& params, JsonValue& outData, std::string& errOut) {
    std::wstring gameDir = TrimTrailingSlashes(params.GetWideString("gameDir"));
    if (gameDir.empty() || !DirExistsW(gameDir)) {
        errOut = "Invalid game directory: " + WideToUtf8(gameDir);
        return false;
    }

    std::wstring xprocDir = JoinPath(gameDir, L"xproc");
    std::wstring manifestPath = JoinPath(xprocDir, L"bridge_manifest.json");

    JsonValue manifest;
    bool hasManifest = false;
    if (FileExistsW(manifestPath)) {
        std::string mText = ReadTextFileAsUtf8(manifestPath);
        std::string perr;
        hasManifest = JsonParser(mText).Parse(manifest, perr);
    }

    std::vector<std::wstring> restoredFiles;
    int restoredRegCount = 0;

    std::wstring vkLayerJsonFallback = JoinPath(xprocDir, L"xproc_vk_layer.json");
    if (hasManifest) {
        std::wstring vkJsonFromManifest = manifest.GetWideString("vkLayerJsonPath");
        if (!vkJsonFromManifest.empty() && UnregisterVkLayerJsonW(vkJsonFromManifest)) {
            ++restoredRegCount;
        }
        if (ToLowerWide(vkJsonFromManifest) != ToLowerWide(vkLayerJsonFallback) &&
            UnregisterVkLayerJsonW(vkLayerJsonFallback)) {
            ++restoredRegCount;
        }

        // Delete created files (except manifest until end)
        const JsonValue* cf = manifest.Find("createdFiles");
        if (cf && cf->type == JsonValue::Type::Array) {
            for (const auto& item : cf->arrVal) {
                if (item.type != JsonValue::Type::String) continue;
                std::wstring p = Utf8ToWide(item.strVal);
                if (FileExistsW(p)) {
                    DeleteFileW(p.c_str());
                }
            }
        }

        // Restore original proxy DLL backup if any (version.dll / xinput1_4.dll)
        std::string proxyDllName = manifest.GetString("proxyDllName", "xinput1_4.dll");
        std::wstring proxyBak = manifest.GetWideString("proxyBackup");
        if (!proxyBak.empty() && FileExistsW(proxyBak)) {
            std::wstring dstProxy = JoinPath(gameDir, Utf8ToWide(proxyDllName));
            if (MoveFileExW(proxyBak.c_str(), dstProxy.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                restoredFiles.push_back(dstProxy);
            }
        }

        // Restore shielded Streamline sl.dlss_g.dll files losslessly
        const JsonValue* dlssgArr = manifest.Find("disabledDlssGBackups");
        if (dlssgArr && dlssgArr->type == JsonValue::Type::Array) {
            for (const auto& item : dlssgArr->arrVal) {
                std::wstring origP = item.GetWideString("originalPath");
                std::wstring bakP  = item.GetWideString("backupPath");
                if (!origP.empty() && !bakP.empty() && FileExistsW(bakP)) {
                    EnsureDirRecursiveW(GetParentDir(origP));
                    if (MoveFileExW(bakP.c_str(), origP.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                        restoredFiles.push_back(origP);
                    }
                }
            }
        }

        // Restore or remove registry entries
        const JsonValue* rb = manifest.Find("registryBackups");
        if (rb && rb->type == JsonValue::Type::Array) {
            UniqueRegKey rk;
            if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", 0, KEY_WRITE, &rk.k) == ERROR_SUCCESS) {
                for (const auto& item : rb->arrVal) {
                    std::wstring vn = item.GetWideString("valueName");
                    if (vn.empty()) continue;
                    bool existed = item.GetBool("existed", false);
                    if (existed) {
                        std::wstring orig = item.GetWideString("originalValue");
                        DWORD cbData = (DWORD)((orig.size() + 1) * sizeof(wchar_t));
                        if (RegSetValueExW(rk.k, vn.c_str(), 0, REG_SZ, (const BYTE*)orig.c_str(), cbData) == ERROR_SUCCESS) {
                            ++restoredRegCount;
                        }
                    } else {
                        LONG dr = RegDeleteValueW(rk.k, vn.c_str());
                        if (dr == ERROR_SUCCESS || dr == ERROR_FILE_NOT_FOUND) {
                            ++restoredRegCount;
                        }
                    }
                }
            }
        }
    } else {
        if (UnregisterVkLayerJsonW(vkLayerJsonFallback)) {
            ++restoredRegCount;
        }
        // Best-effort cleanup if manifest is missing
        const std::pair<const wchar_t*, const wchar_t*> kProxyFallbacks[] = {
            { L"xinput1_4.dll", L"core\\xproc_proxy_xinput.dll" },
            { L"version.dll",   L"core\\xproc_proxy_version.dll" }
        };
        for (const auto& pf : kProxyFallbacks) {
            std::wstring srcProxy = JoinPath(GetExeDirW(), pf.second);
            std::wstring dstProxy = JoinPath(gameDir, pf.first);
            std::wstring bakProxy = dstProxy + L".orig_bak";
            if (FileExistsW(dstProxy) && (FileExistsW(bakProxy) || (FileExistsW(srcProxy) && IsOurBridgeProxy(dstProxy, srcProxy)))) {
                DeleteFileW(dstProxy.c_str());
            }
            if (FileExistsW(bakProxy)) {
                if (MoveFileExW(bakProxy.c_str(), dstProxy.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                    restoredFiles.push_back(dstProxy);
                }
            }
        }

        // Best-effort restore for any shielded sl.dlss_g.dll.orig_bak
        std::vector<std::wstring> bakDlssGs = CollectStreamlineDlssGFiles(gameDir, L"sl.dlss_g.dll.orig_bak");
        const size_t kBakSuffixLen = wcslen(L".orig_bak");
        for (const auto& bakP : bakDlssGs) {
            if (bakP.size() > kBakSuffixLen) {
                std::wstring origP = bakP.substr(0, bakP.size() - kBakSuffixLen);
                if (MoveFileExW(bakP.c_str(), origP.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                    restoredFiles.push_back(origP);
                }
            }
        }
    }

    // Ensure known xproc binaries/config are removed
    const wchar_t* knownXprocFiles[] = {
        L"nvngx.dll_xproc_worker.exe",
        L"xproc_vk_layer.dll",
        L"xproc_vk_layer.json",
        L"xproc_mgpu.ini",
        L"bridge_manifest.json",
        L"nvml_test.txt"
    };
    for (const wchar_t* f : knownXprocFiles) {
        std::wstring p = JoinPath(xprocDir, f);
        if (FileExistsW(p)) DeleteFileW(p.c_str());
    }

    // Remove empty xproc directory
    if (DirExistsW(xprocDir)) RemoveDirectoryW(xprocDir.c_str());

    JsonValue restoredArr = JsonValue::MakeArray();
    for (const auto& rf : restoredFiles) restoredArr.Push(JsonValue::MakeWideString(rf));

    outData = JsonValue::MakeObject();
    outData.Set("uninstalled", JsonValue::MakeBool(true));
    outData.Set("restoredFiles", std::move(restoredArr));
    outData.Set("restoredRegistryCount", JsonValue::MakeInt(restoredRegCount));
    return true;
}

static bool HandleSaveAndReloadConfig(const JsonValue& params, JsonValue& outData, std::string& errOut) {
    bool liveTune = params.GetBool("liveTune", false);
    std::wstring gameDir = TrimTrailingSlashes(params.GetWideString("gameDir"));

    UniqueHandle hMap(OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, kShmName));
    XProcSharedMemory* shm = nullptr;
    bool shmValid = false;
    if (hMap.Valid()) {
        shm = (XProcSharedMemory*)MapViewOfFile(hMap.h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(XProcSharedMemory));
        if (shm && shm->magic == kXProcMagic && shm->version == kXProcVersion && shm->shutdownFlag == 0) {
            shmValid = true;
        }
    }

    std::wstring xprocDir;
    if (!gameDir.empty() && DirExistsW(gameDir)) {
        xprocDir = JoinPath(gameDir, L"xproc");
        if (!EnsureDirRecursiveW(xprocDir)) {
            if (shm) UnmapViewOfFile(shm);
            errOut = "Failed to ensure xproc directory.";
            return false;
        }
    } else if (shmValid) {
        char dirBuf[sizeof(shm->live.xprocDirUtf8) + 1] = {};
        memcpy(dirBuf, shm->live.xprocDirUtf8, sizeof(shm->live.xprocDirUtf8));
        std::wstring shmXprocDir = TrimTrailingSlashes(Utf8ToWide(dirBuf));
        if (!shmXprocDir.empty() && DirExistsW(shmXprocDir)) {
            xprocDir = shmXprocDir;
        }
    }

    if (xprocDir.empty()) {
        if (shm) UnmapViewOfFile(shm);
        errOut = "Invalid game directory: " + WideToUtf8(gameDir);
        return false;
    }

    std::wstring iniPath = JoinPath(xprocDir, L"xproc_mgpu.ini");
    std::wstring targetExe = params.GetWideString("targetExe");
    const JsonValue* cfgPtr = params.Find("config");
    JsonValue emptyCfg = JsonValue::MakeObject();
    const JsonValue& cfg = (cfgPtr && cfgPtr->type == JsonValue::Type::Object) ? *cfgPtr : emptyCfg;

    const GpuInfo* workerGpuPtr = nullptr;
    if (!liveTune && params.Find("workerGpuIndex") != nullptr) {
        int workerIdx = (int)params.GetInt("workerGpuIndex", -1);
        const std::vector<GpuInfo>& gpus = GetCachedGpus(false);
        if (workerIdx >= 0 && workerIdx < (int)gpus.size()) {
            workerGpuPtr = &gpus[(size_t)workerIdx];
        }
    }

    int defEnh = FileExistsW(iniPath) ? (ReadIniIntW(iniPath, L"EnhancedBarriers", 0) != 0 ? 1 : 0) : 0;
    if (!WriteXProcIni(iniPath, targetExe, cfg, workerGpuPtr, defEnh)) {
        if (shm) UnmapViewOfFile(shm);
        errOut = "Failed to save xproc_mgpu.ini";
        return false;
    }

    bool hotReloaded = false;
    uint32_t reloadSeq = 0;
    if (shmValid) {
        reloadSeq = (uint32_t)InterlockedIncrement((volatile LONG*)&shm->live.reloadSeq);
        hotReloaded = true;
    }
    if (shm) {
        UnmapViewOfFile(shm);
        shm = nullptr;
    }

    outData = JsonValue::MakeObject();
    outData.Set("saved", JsonValue::MakeBool(true));
    outData.Set("hotReloaded", JsonValue::MakeBool(hotReloaded));
    outData.Set("reloadSeq", JsonValue::MakeUInt(reloadSeq));
    return true;
}

static JsonValue HandleGetLiveTelemetry() {
    const std::vector<GpuInfo>& gpus = GetCachedGpus(false);
    bool nvmlAvail = g_nvml.IsAvailable();

    JsonValue gpusArr = JsonValue::MakeArray();
    for (const auto& g : gpus) {
        double powerW = 0.0;
        uint64_t usedMiB = 0, totalMiB = g.vramMiB;
        uint32_t gpuUtil = 0, memUtil = 0, tempC = 0;
        if (g.nvmlHandle) {
            g_nvml.SampleDevice(g.nvmlHandle, powerW, usedMiB, totalMiB, gpuUtil, memUtil, tempC);
            if (totalMiB == 0) totalMiB = g.vramMiB;
        }
        JsonValue go = JsonValue::MakeObject();
        go.Set("index", JsonValue::MakeUInt(g.index));
        go.Set("name", JsonValue::MakeString(g.name));
        go.Set("pciBus", JsonValue::MakeInt(g.pciBus));
        go.Set("subsysId", JsonValue::MakeUInt(g.subsysId));
        go.Set("luidLow", JsonValue::MakeUInt(g.luidLow));
        go.Set("powerW", JsonValue::MakeDouble(powerW));
        go.Set("vramUsedMiB", JsonValue::MakeUInt(usedMiB));
        go.Set("vramTotalMiB", JsonValue::MakeUInt(totalMiB));
        go.Set("gpuUtilPct", JsonValue::MakeUInt(gpuUtil));
        go.Set("memUtilPct", JsonValue::MakeUInt(memUtil));
        go.Set("tempC", JsonValue::MakeUInt(tempC));
        gpusArr.Push(std::move(go));
    }

    bool connected = false;
    bool bridgeActive = false;
    uint32_t producerPid = 0, workerPid = 0;
    std::string activeExe, xprocDir;
    uint32_t gameWidth = 0, gameHeight = 0, mvWidth = 0, mvHeight = 0;
    bool isHdr = false;
    double baseFps = 0.0, presentFps = 0.0, bridgeLatMs = 0.0, gpuLatMs = 0.0;
    double depthPct = 0.0, mvecPct = 0.0, jitPct = 0.0;
    uint32_t fgMultiLive = 0, presetLive = 0, viewModeLive = 0;
    bool menuBypassLive = false;
    uint64_t skippedTotal = 0;
    uint32_t presentCount = 0, ngxEvalCount = 0, reloadSeq = 0;
    uint32_t gameGpuLuidLow = 0, workerGpuLuidLow = 0;

    UniqueHandle hMap(OpenFileMappingW(FILE_MAP_READ, FALSE, kShmName));
    if (hMap.Valid()) {
        const auto* shm = (const XProcSharedMemory*)MapViewOfFile(hMap.h, FILE_MAP_READ, 0, 0, sizeof(XProcSharedMemory));
        if (shm) {
            if (shm->magic == kXProcMagic && shm->version == kXProcVersion && shm->shutdownFlag == 0) {
                connected = true;
                bridgeActive = (shm->bridgeActive != 0);
                producerPid = shm->producerPid;
                workerPid   = shm->workerPid;

                char exeBuf[sizeof(shm->live.activeExe) + 1] = {};
                memcpy(exeBuf, shm->live.activeExe, sizeof(shm->live.activeExe));
                activeExe = exeBuf;

                char dirBuf[sizeof(shm->live.xprocDirUtf8) + 1] = {};
                memcpy(dirBuf, shm->live.xprocDirUtf8, sizeof(shm->live.xprocDirUtf8));
                xprocDir = dirBuf;

                gameWidth  = shm->gameWidth;
                gameHeight = shm->gameHeight;
                mvWidth    = shm->live.mvWidth;
                mvHeight   = shm->live.mvHeight;
                isHdr      = (shm->live.isHdr != 0);
                baseFps    = shm->live.baseFps;
                presentFps = shm->live.presentFps;
                bridgeLatMs= shm->live.bridgeLatMs;
                gpuLatMs   = shm->live.gpuLatMs;
                depthPct   = shm->live.depthPct;
                mvecPct    = shm->live.mvecPct;
                jitPct     = shm->live.jitPct;
                fgMultiLive    = shm->live.fgMultiLive;
                presetLive     = shm->live.presetLive;
                viewModeLive   = shm->live.viewModeLive;
                menuBypassLive = (shm->live.menuBypassLive != 0);
                skippedTotal   = shm->live.skippedTotal;
                presentCount   = shm->presentCount;
                ngxEvalCount   = shm->ngxEvalCount;
                reloadSeq      = shm->live.reloadSeq;
                gameGpuLuidLow   = shm->live.gameGpuLuidLow;
                workerGpuLuidLow = shm->live.workerGpuLuidLow;
            }
            UnmapViewOfFile(shm);
        }
    }

    JsonValue bridge = JsonValue::MakeObject();
    bridge.Set("connected", JsonValue::MakeBool(connected));
    bridge.Set("bridgeActive", JsonValue::MakeBool(bridgeActive));
    bridge.Set("producerPid", JsonValue::MakeUInt(producerPid));
    bridge.Set("workerPid", JsonValue::MakeUInt(workerPid));
    bridge.Set("activeExe", JsonValue::MakeString(activeExe));
    bridge.Set("xprocDir", JsonValue::MakeString(xprocDir));
    bridge.Set("gameGpuLuidLow", JsonValue::MakeUInt(gameGpuLuidLow));
    bridge.Set("workerGpuLuidLow", JsonValue::MakeUInt(workerGpuLuidLow));
    bridge.Set("gameWidth", JsonValue::MakeUInt(gameWidth));
    bridge.Set("gameHeight", JsonValue::MakeUInt(gameHeight));
    bridge.Set("mvWidth", JsonValue::MakeUInt(mvWidth));
    bridge.Set("mvHeight", JsonValue::MakeUInt(mvHeight));
    bridge.Set("isHdr", JsonValue::MakeBool(isHdr));
    bridge.Set("baseFps", JsonValue::MakeDouble(baseFps));
    bridge.Set("presentFps", JsonValue::MakeDouble(presentFps));
    bridge.Set("bridgeLatMs", JsonValue::MakeDouble(bridgeLatMs));
    bridge.Set("gpuLatMs", JsonValue::MakeDouble(gpuLatMs));
    bridge.Set("depthPct", JsonValue::MakeDouble(depthPct));
    bridge.Set("mvecPct", JsonValue::MakeDouble(mvecPct));
    bridge.Set("jitPct", JsonValue::MakeDouble(jitPct));
    bridge.Set("fgMultiLive", JsonValue::MakeUInt(fgMultiLive));
    bridge.Set("presetLive", JsonValue::MakeUInt(presetLive));
    bridge.Set("viewModeLive", JsonValue::MakeUInt(viewModeLive));
    bridge.Set("menuBypassLive", JsonValue::MakeBool(menuBypassLive));
    bridge.Set("skippedTotal", JsonValue::MakeUInt(skippedTotal));
    bridge.Set("presentCount", JsonValue::MakeUInt(presentCount));
    bridge.Set("ngxEvalCount", JsonValue::MakeUInt(ngxEvalCount));
    bridge.Set("reloadSeq", JsonValue::MakeUInt(reloadSeq));

    JsonValue res = JsonValue::MakeObject();
    res.Set("nvmlAvailable", JsonValue::MakeBool(nvmlAvail));
    res.Set("gpus", std::move(gpusArr));
    res.Set("bridge", std::move(bridge));
    return res;
}

static bool HandleLaunchGame(HWND hwnd, const JsonValue& params, JsonValue& outData, std::string& errOut) {
    std::wstring gameDir = TrimTrailingSlashes(params.GetWideString("gameDir"));
    std::wstring targetExe = params.GetWideString("targetExe");

    if (gameDir.empty() || !DirExistsW(gameDir)) {
        errOut = "Invalid game directory.";
        return false;
    }
    if (targetExe.empty()) {
        errOut = "No target executable specified.";
        return false;
    }

    std::wstring launchPath = JoinPath(gameDir, targetExe);
    if (!FileExistsW(launchPath)) {
        errOut = "Launch target not found: " + WideToUtf8(launchPath);
        return false;
    }

    HINSTANCE r = ShellExecuteW(hwnd, L"open", launchPath.c_str(), nullptr, gameDir.c_str(), SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32) {
        errOut = "ShellExecuteW failed (code " + std::to_string((INT_PTR)r) + ")";
        return false;
    }

    outData = JsonValue::MakeObject();
    outData.Set("launched", JsonValue::MakeBool(true));
    outData.Set("target", JsonValue::MakeWideString(launchPath));
    return true;
}

static std::string RedactUsername(std::string text, const std::string& usernameUtf8) {
    if (usernameUtf8.empty()) return text;
    std::string loText = ToLowerAscii(text);
    std::string loUser = ToLowerAscii(usernameUtf8);

    std::string out;
    out.reserve(text.size());
    size_t i = 0;
    while (i < text.size()) {
        // Redact C:\Users\<username> or <username> occurrences cleanly
        if (i + loUser.size() <= loText.size() && loText.compare(i, loUser.size(), loUser) == 0) {
            bool isPathBoundaryLeft = (i == 0 || text[i - 1] == '\\' || text[i - 1] == '/' || text[i - 1] == ' ' || text[i - 1] == '=' || text[i - 1] == '"');
            bool isPathBoundaryRight = (i + loUser.size() == text.size() || text[i + loUser.size()] == '\\' || text[i + loUser.size()] == '/' || text[i + loUser.size()] == ' ' || text[i + loUser.size()] == '\r' || text[i + loUser.size()] == '\n' || text[i + loUser.size()] == '"');
            if (isPathBoundaryLeft && isPathBoundaryRight) {
                out += "<REDACTED>";
                i += loUser.size();
                continue;
            }
        }
        out.push_back(text[i]);
        ++i;
    }
    return out;
}

static bool HandleExportDiagnostics(const JsonValue& params, JsonValue& outData, std::string& errOut) {
    std::wstring gameDir = TrimTrailingSlashes(params.GetWideString("gameDir"));

    wchar_t userBuf[256] = {};
    DWORD userLen = 256;
    std::string userUtf8;
    if (GetUserNameW(userBuf, &userLen) && userLen > 1) {
        userUtf8 = WideToUtf8(userBuf);
    }

    std::vector<std::pair<std::string, std::string>> entries;

    // Collect files from <gameDir>\xproc if available
    if (!gameDir.empty() && DirExistsW(gameDir)) {
        std::wstring xprocDir = JoinPath(gameDir, L"xproc");
        const wchar_t* diagFiles[] = {
            L"producer.log",
            L"worker.log",
            L"xproc_mgpu.ini",
            L"bridge_manifest.json",
            L"nvml_test.txt"
        };
        for (const wchar_t* df : diagFiles) {
            std::wstring p = JoinPath(xprocDir, df);
            if (FileExistsW(p)) {
                std::string txt = ReadTextFileAsUtf8(p);
                txt = RedactUsername(std::move(txt), userUtf8);
                entries.emplace_back(WideToUtf8(df), std::move(txt));
            }
        }
    }

    // Generate system_summary.txt
    JsonValue sysInfo = HandleGetSystemInfo();
    JsonValue liveTel = HandleGetLiveTelemetry();
    std::ostringstream sum;
    sum << "DualGPU-NeuralBridge Diagnostic Summary v" << kAppVersion << "\r\n";
    sum << "==================================================\r\n\r\n";
    sum << "[SystemInfo]\r\n" << RedactUsername(sysInfo.Dump(2), userUtf8) << "\r\n\r\n";
    sum << "[LiveTelemetry]\r\n" << RedactUsername(liveTel.Dump(2), userUtf8) << "\r\n";
    entries.emplace_back("system_summary.txt", sum.str());

    // Resolve destination ZIP path (Desktop first, else <gameDir>\xproc, else %TEMP%)
    std::wstring outDir;
    PWSTR desktopPtr = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktopPtr)) && desktopPtr) {
        outDir = desktopPtr;
        CoTaskMemFree(desktopPtr);
    }
    if (outDir.empty() || !DirExistsW(outDir)) {
        if (!gameDir.empty() && DirExistsW(gameDir)) {
            outDir = JoinPath(gameDir, L"xproc");
            EnsureDirRecursiveW(outDir);
        } else {
            wchar_t tmp[MAX_PATH] = {};
            GetTempPathW(MAX_PATH, tmp);
            outDir = TrimTrailingSlashes(tmp);
        }
    }

    SYSTEMTIME st = {};
    GetLocalTime(&st);
    wchar_t zipName[128] = {};
    swprintf_s(zipName, L"DualGPU-Bridge-Diag-%04u%02u%02u-%02u%02u%02u.zip",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    std::wstring zipPath = JoinPath(outDir, zipName);

    if (!CreateZipFromEntries(zipPath, entries)) {
        errOut = "Failed to create diagnostic ZIP at " + WideToUtf8(zipPath);
        return false;
    }

    // Open Explorer selecting the exported ZIP
    std::wstring arg = L"/select,\"" + zipPath + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);

    outData = JsonValue::MakeObject();
    outData.Set("exported", JsonValue::MakeBool(true));
    outData.Set("zipPath", JsonValue::MakeWideString(zipPath));
    return true;
}

static std::wstring NormalizeSlashesAndTrim(std::wstring p) {
    for (wchar_t& ch : p) {
        if (ch == L'/') ch = L'\\';
    }
    return TrimTrailingSlashes(std::move(p));
}

static std::vector<std::wstring> ParseSteamLibraryFolders(const std::wstring& steamPath) {
    std::vector<std::wstring> libs;
    std::map<std::wstring, bool> seen;
    auto addLib = [&](const std::wstring& raw) {
        std::wstring clean = NormalizeSlashesAndTrim(raw);
        if (clean.empty() || !DirExistsW(clean)) return;
        std::wstring lo = ToLowerWide(clean);
        if (!seen.count(lo)) {
            seen[lo] = true;
            libs.push_back(clean);
        }
    };

    addLib(steamPath);
    std::wstring vdfPath = JoinPath(steamPath, L"steamapps\\libraryfolders.vdf");
    std::string vdf = ReadTextFileAsUtf8(vdfPath);
    if (vdf.empty()) return libs;

    std::istringstream iss(vdf);
    std::string line;
    while (std::getline(iss, line)) {
        std::string lo = ToLowerAscii(line);
        size_t keyPos = lo.find("\"path\"");
        if (keyPos == std::string::npos) continue;
        size_t q1 = line.find('"', keyPos + 6);
        if (q1 == std::string::npos) continue;
        std::string rawPath;
        for (size_t i = q1 + 1; i < line.size(); ++i) {
            char c = line[i];
            if (c == '\\' && i + 1 < line.size()) {
                char nxt = line[i + 1];
                if (nxt == '\\' || nxt == '"' || nxt == '/') {
                    rawPath.push_back(nxt);
                    ++i;
                    continue;
                }
            }
            if (c == '"') break;
            rawPath.push_back(c);
        }
        addLib(Utf8ToWide(rawPath));
    }
    return libs;
}

static std::wstring DeriveGameDisplayName(const std::wstring& gameDir) {
    std::wstring clean = TrimTrailingSlashes(gameDir);
    std::wstring lo = ToLowerWide(clean);

    auto endsWithNoCase = [&](const std::wstring& suffix) {
        return lo.size() > suffix.size() &&
               lo.compare(lo.size() - suffix.size(), suffix.size(), suffix) == 0;
    };

    if (endsWithNoCase(L"\\native")) {
        std::wstring parent = GetParentDir(clean);
        std::wstring pName = GetBaseName(parent);
        if (!pName.empty()) return pName + L" (native)";
    } else if (endsWithNoCase(L"\\binaries\\win64")) {
        std::wstring projDir = GetParentDir(GetParentDir(clean));
        std::wstring rootDir = GetParentDir(projDir);
        if (!rootDir.empty() &&
            (DirExistsW(JoinPath(rootDir, L"Engine\\Plugins")) || DirExistsW(JoinPath(rootDir, L"Engine\\Binaries")))) {
            std::wstring rName = GetBaseName(rootDir);
            if (!rName.empty()) return rName;
        }
        std::wstring projName = GetBaseName(projDir);
        if (!projName.empty()) return projName;
    } else if (endsWithNoCase(L"\\bin\\x64") || endsWithNoCase(L"\\bin\\x64_dx12") || endsWithNoCase(L"\\bin\\win64")) {
        std::wstring rootDir = GetParentDir(GetParentDir(clean));
        std::wstring rName = GetBaseName(rootDir);
        if (!rName.empty()) return rName;
    } else if (endsWithNoCase(L"\\x64") || endsWithNoCase(L"\\win64")) {
        std::wstring rootDir = GetParentDir(clean);
        std::wstring rName = GetBaseName(rootDir);
        if (!rName.empty()) return rName;
    }

    std::wstring base = GetBaseName(clean);
    return base.empty() ? clean : base;
}

static JsonValue HandleScanDeployedGames() {
    struct CandidateDir {
        std::wstring dir;
        std::wstring hintExe;
    };
    std::map<std::wstring, CandidateDir> candidates;
    auto addCandidate = [&](const std::wstring& rawDir, const std::wstring& hintExe) {
        std::wstring clean = NormalizeSlashesAndTrim(rawDir);
        if (clean.empty() || !DirExistsW(clean)) return;
        std::wstring key = ToLowerWide(clean);
        auto it = candidates.find(key);
        if (it == candidates.end()) {
            candidates.emplace(key, CandidateDir{ clean, hintExe });
        } else if (it->second.hintExe.empty() && !hintExe.empty()) {
            it->second.hintExe = hintExe;
        }
    };

    // Source A: HKCU\Software\Microsoft\DirectX\UserGpuPreferences
    {
        UniqueRegKey rk;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\DirectX\\UserGpuPreferences", 0, KEY_READ, &rk.k) == ERROR_SUCCESS) {
            for (DWORD idx = 0; ; ++idx) {
                wchar_t valName[1024] = {};
                DWORD valLen = (DWORD)(sizeof(valName) / sizeof(valName[0]));
                LONG er = RegEnumValueW(rk.k, idx, valName, &valLen, nullptr, nullptr, nullptr, nullptr);
                if (er == ERROR_NO_MORE_ITEMS) break;
                if (er != ERROR_SUCCESS) continue;
                std::wstring fullExe(valName, valLen);
                std::wstring parent = GetParentDir(fullExe);
                std::wstring exeBase = GetBaseName(fullExe);
                addCandidate(parent, exeBase);
            }
        }
    }

    // Source A2: HKCU\Software\Khronos\Vulkan\ImplicitLayers
    {
        UniqueRegKey rk;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, kVkImplicitLayersSubkey, 0, KEY_READ, &rk.k) == ERROR_SUCCESS) {
            for (DWORD idx = 0; ; ++idx) {
                wchar_t valName[1024] = {};
                DWORD valLen = (DWORD)(sizeof(valName) / sizeof(valName[0]));
                LONG er = RegEnumValueW(rk.k, idx, valName, &valLen, nullptr, nullptr, nullptr, nullptr);
                if (er == ERROR_NO_MORE_ITEMS) break;
                if (er != ERROR_SUCCESS) continue;
                std::wstring jsonPath = NormalizeSlashesAndTrim(std::wstring(valName, valLen));
                if (ToLowerWide(GetBaseName(jsonPath)) == L"xproc_vk_layer.json") {
                    std::wstring xpDir = GetParentDir(jsonPath);
                    if (ToLowerWide(GetBaseName(xpDir)) == L"xproc") {
                        addCandidate(GetParentDir(xpDir), L"");
                    }
                }
            }
        }
    }

    // Source B: Active shared memory session
    {
        UniqueHandle hMap(OpenFileMappingW(FILE_MAP_READ, FALSE, kShmName));
        if (hMap.Valid()) {
            const auto* shm = (const XProcSharedMemory*)MapViewOfFile(hMap.h, FILE_MAP_READ, 0, 0, sizeof(XProcSharedMemory));
            if (shm) {
                if (shm->magic == kXProcMagic && shm->version == kXProcVersion && shm->shutdownFlag == 0) {
                    char dirBuf[sizeof(shm->live.xprocDirUtf8) + 1] = {};
                    memcpy(dirBuf, shm->live.xprocDirUtf8, sizeof(shm->live.xprocDirUtf8));
                    char exeBuf[sizeof(shm->live.activeExe) + 1] = {};
                    memcpy(exeBuf, shm->live.activeExe, sizeof(shm->live.activeExe));

                    std::wstring xprocDir = NormalizeSlashesAndTrim(Utf8ToWide(dirBuf));
                    if (!xprocDir.empty()) {
                        addCandidate(GetParentDir(xprocDir), Utf8ToWide(exeBuf));
                    }
                }
                UnmapViewOfFile(shm);
            }
        }
    }

    // Source C: Steam library fast probe (< 50ms, no full-disk recursion)
    {
        std::wstring steamPath = ReadRegString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
        if (!steamPath.empty()) {
            steamPath = NormalizeSlashesAndTrim(steamPath);
            std::vector<std::wstring> libs = ParseSteamLibraryFolders(steamPath);
            auto checkXprocCandidate = [&](const std::wstring& dir) {
                if (!DirExistsW(dir)) return;
                std::wstring xp = JoinPath(dir, L"xproc");
                if (FileExistsW(JoinPath(xp, L"bridge_manifest.json")) ||
                    FileExistsW(JoinPath(xp, L"nvngx.dll_xproc_worker.exe"))) {
                    addCandidate(dir, L"");
                }
            };

            for (const auto& lib : libs) {
                std::wstring commonDir = JoinPath(lib, L"steamapps\\common");
                if (!DirExistsW(commonDir)) continue;
                WIN32_FIND_DATAW fd = {};
                HANDLE hFind = FindFirstFileW(JoinPath(commonDir, L"*").c_str(), &fd);
                if (hFind == INVALID_HANDLE_VALUE) continue;
                do {
                    if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
                    if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
                    std::wstring gameRoot = JoinPath(commonDir, fd.cFileName);
                    checkXprocCandidate(gameRoot);
                    checkXprocCandidate(JoinPath(gameRoot, L"bin\\x64"));
                    checkXprocCandidate(JoinPath(gameRoot, L"Binaries\\Win64"));
                    checkXprocCandidate(JoinPath(gameRoot, L"x64"));
                    checkXprocCandidate(JoinPath(gameRoot, L"native"));

                    // Check <gameRoot>\<ProjectDir>\Binaries\Win64 (standard UE layout)
                    WIN32_FIND_DATAW subFd = {};
                    HANDLE hSub = FindFirstFileW(JoinPath(gameRoot, L"*").c_str(), &subFd);
                    if (hSub != INVALID_HANDLE_VALUE) {
                        do {
                            if (wcscmp(subFd.cFileName, L".") == 0 || wcscmp(subFd.cFileName, L"..") == 0) continue;
                            if ((subFd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
                            if (IsExcludedGameScanDirName(subFd.cFileName)) continue;
                            checkXprocCandidate(JoinPath(JoinPath(gameRoot, subFd.cFileName), L"Binaries\\Win64"));
                        } while (FindNextFileW(hSub, &subFd));
                        FindClose(hSub);
                    }
                } while (FindNextFileW(hFind, &fd));
                FindClose(hFind);
            }
        }
    }

    struct DetectedGameEntry {
        std::wstring gameDir;
        std::wstring displayName;
        DeploymentInspection insp;
    };
    std::vector<DetectedGameEntry> entries;

    for (const auto& kv : candidates) {
        const auto& cand = kv.second;
        DeploymentInspection insp = InspectDgnbDeployment(cand.dir, cand.hintExe, "");
        if (insp.status == "not_deployed") continue;
        entries.push_back({ cand.dir, DeriveGameDisplayName(cand.dir), std::move(insp) });
    }

    auto statusRank = [](const std::string& st) {
        if (st == "deployed_latest") return 0;
        if (st == "deployed_outdated") return 1;
        if (st == "partial") return 2;
        return 3;
    };

    std::sort(entries.begin(), entries.end(), [&](const DetectedGameEntry& a, const DetectedGameEntry& b) {
        int ra = statusRank(a.insp.status);
        int rb = statusRank(b.insp.status);
        if (ra != rb) return ra < rb;
        std::wstring la = ToLowerWide(a.displayName);
        std::wstring lb = ToLowerWide(b.displayName);
        if (la != lb) return la < lb;
        return ToLowerWide(a.gameDir) < ToLowerWide(b.gameDir);
    });

    JsonValue gamesArr = JsonValue::MakeArray();
    for (const auto& e : entries) {
        JsonValue item = JsonValue::MakeObject();
        item.Set("gameDir", JsonValue::MakeWideString(e.gameDir));
        item.Set("displayName", JsonValue::MakeWideString(e.displayName));
        item.Set("targetExe", JsonValue::MakeWideString(e.insp.targetExe));
        item.Set("proxyDll", JsonValue::MakeString(e.insp.proxyDll));
        item.Set("status", JsonValue::MakeString(e.insp.status));
        item.Set("deployed", JsonValue::MakeBool(e.insp.deployed));
        item.Set("needsUpdate", JsonValue::MakeBool(e.insp.needsUpdate));
        item.Set("checks", DeploymentChecksToJson(e.insp));
        gamesArr.Push(std::move(item));
    }

    JsonValue res = JsonValue::MakeObject();
    res.Set("count", JsonValue::MakeInt((int)entries.size()));
    res.Set("games", std::move(gamesArr));
    return res;
}

// ============================================================================
// Minimal COM Callback Implementation for WebView2 (Zero external deps)
// ============================================================================
template <typename Interface, typename Arg1, typename Arg2, typename Fn>
class ComCallback final : public Interface {
public:
    explicit ComCallback(Fn fn) : ref_(1), fn_(std::move(fn)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(Interface)) {
            *ppv = static_cast<Interface*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return (ULONG)InterlockedIncrement(&ref_);
    }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = (ULONG)InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE Invoke(Arg1 a1, Arg2 a2) override {
        return fn_(a1, a2);
    }

private:
    ~ComCallback() = default;
    volatile LONG ref_;
    Fn fn_;
};

template <typename Interface, typename Arg1, typename Arg2, typename Fn>
static Interface* MakeComCallback(Fn&& fn) {
    return new ComCallback<Interface, Arg1, Arg2, std::decay_t<Fn>>(std::forward<Fn>(fn));
}

// ============================================================================
// Global App State & RPC Dispatcher
// ============================================================================
static HINSTANCE                     g_hInst = nullptr;
static HWND                          g_hwnd = nullptr;
static ComPtr<ICoreWebView2Controller> g_wvController;
static ComPtr<ICoreWebView2>         g_wv;
static bool                          g_wvReady = false;
static bool                          g_navCompleted = false;

struct PendingRpc {
    std::string rawJson;
};

static void SendWebJson(const std::string& jsonUtf8) {
    if (!g_wv) return;
    std::wstring w = Utf8ToWide(jsonUtf8);
    g_wv->PostWebMessageAsJson(w.c_str());
}

static void SendTelemetryPush() {
    if (!g_wvReady || !g_navCompleted || !g_wv) return;
    JsonValue env = JsonValue::MakeObject();
    env.Set("event", JsonValue::MakeString("telemetry"));
    env.Set("data", HandleGetLiveTelemetry());
    SendWebJson(env.Dump());
}

static void ProcessRpcMessage(const std::string& msgUtf8) {
    JsonValue req;
    std::string parseErr;
    if (!JsonParser(msgUtf8).Parse(req, parseErr) || req.type != JsonValue::Type::Object) {
        JsonValue resp = JsonValue::MakeObject();
        resp.Set("id", JsonValue::MakeNull());
        resp.Set("ok", JsonValue::MakeBool(false));
        resp.Set("data", JsonValue::MakeNull());
        resp.Set("error", JsonValue::MakeString("Invalid JSON-RPC request: " + parseErr));
        SendWebJson(resp.Dump());
        return;
    }

    const JsonValue* idPtr = req.Find("id");
    JsonValue idVal = idPtr ? *idPtr : JsonValue::MakeNull();
    std::string method = req.GetString("method");
    const JsonValue* paramsPtr = req.Find("params");
    JsonValue emptyParams = JsonValue::MakeObject();
    const JsonValue& params = (paramsPtr && paramsPtr->type == JsonValue::Type::Object) ? *paramsPtr : emptyParams;

    bool ok = true;
    JsonValue data = JsonValue::MakeNull();
    std::string errMsg;

    if (method == "getSystemInfo") {
        data = HandleGetSystemInfo();
    } else if (method == "scanGameDir") {
        data = HandleScanGameDir(params);
    } else if (method == "scanDeployedGames") {
        data = HandleScanDeployedGames();
    } else if (method == "browseFolder") {
        data = HandleBrowseFolder(g_hwnd, params);
    } else if (method == "browseFile") {
        data = HandleBrowseFile(g_hwnd, params);
    } else if (method == "deployBridge") {
        ok = HandleDeployBridge(params, data, errMsg);
    } else if (method == "uninstallBridge") {
        ok = HandleUninstallBridge(params, data, errMsg);
    } else if (method == "saveAndReloadConfig") {
        ok = HandleSaveAndReloadConfig(params, data, errMsg);
    } else if (method == "getLiveTelemetry") {
        data = HandleGetLiveTelemetry();
    } else if (method == "launchGame") {
        ok = HandleLaunchGame(g_hwnd, params, data, errMsg);
    } else if (method == "exportDiagnostics") {
        ok = HandleExportDiagnostics(params, data, errMsg);
    } else {
        ok = false;
        errMsg = "Unknown RPC method: " + method;
    }

    JsonValue resp = JsonValue::MakeObject();
    resp.Set("id", std::move(idVal));
    resp.Set("ok", JsonValue::MakeBool(ok));
    resp.Set("data", ok ? std::move(data) : JsonValue::MakeNull());
    resp.Set("error", JsonValue::MakeString(ok ? "" : errMsg));
    SendWebJson(resp.Dump());
}

static std::wstring LoadUiHtmlFromResource() {
    HRSRC hRes = FindResourceW(g_hInst, MAKEINTRESOURCEW(IDR_UI_HTML), RT_RCDATA);
    if (!hRes) return {};
    HGLOBAL hData = LoadResource(g_hInst, hRes);
    if (!hData) return {};
    DWORD sz = SizeofResource(g_hInst, hRes);
    const char* ptr = (const char*)LockResource(hData);
    if (!ptr || sz == 0) return {};

    // Skip UTF-8 BOM if present
    if (sz >= 3 && (uint8_t)ptr[0] == 0xEF && (uint8_t)ptr[1] == 0xBB && (uint8_t)ptr[2] == 0xBF) {
        ptr += 3;
        sz -= 3;
    }
    std::string utf8(ptr, sz);
    return Utf8ToWide(utf8);
}

static void ShowMissingWebView2Dialog(HWND hwnd) {
    MessageBoxW(
        hwnd,
        L"\u672a\u68c0\u6d4b\u5230 Microsoft Edge WebView2 \u8fd0\u884c\u65f6\uff0c\u65e0\u6cd5\u542f\u52a8\u56fe\u5f62\u754c\u9762\u3002\n"
        L"\u8bf7\u524d\u5f80\u5fae\u8f6f\u5b98\u65b9\u9875\u9762\u4e0b\u8f7d\u5e76\u5b89\u88c5 Evergreen Bootstrapper\uff1a\n"
        L"https://developer.microsoft.com/en-us/microsoft-edge/webview2/\n\n"
        L"Microsoft Edge WebView2 Runtime is missing and required to run this app.\n"
        L"Please download and install the Evergreen Runtime from:\n"
        L"https://developer.microsoft.com/en-us/microsoft-edge/webview2/",
        L"DualGPU NeuralBridge - WebView2 Runtime Required / \u7f3a\u5c11 WebView2 \u8fd0\u884c\u65f6",
        MB_OK | MB_ICONERROR
    );
}

static void ResizeWebView() {
    if (!g_wvController || !g_hwnd) return;
    RECT rc = {};
    GetClientRect(g_hwnd, &rc);
    g_wvController->put_Bounds(rc);
}

static void InitWebView2(HWND hwnd) {
    wchar_t localApp[MAX_PATH] = {};
    std::wstring userDataDir;
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", localApp, MAX_PATH) > 0) {
        userDataDir = JoinPath(localApp, L"DualGPU-NeuralBridge\\WebView2");
    } else {
        userDataDir = JoinPath(GetExeDirW(), L"WebView2Data");
    }
    EnsureDirRecursiveW(userDataDir);

    auto* envHandler = MakeComCallback<
        ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
        HRESULT, ICoreWebView2Environment*>(
        [hwnd](HRESULT envHr, ICoreWebView2Environment* env) -> HRESULT {
            if (FAILED(envHr) || !env) {
                PostMessageW(hwnd, WM_APP_WEBVIEW_ERR, (WPARAM)envHr, 0);
                return S_OK;
            }

            auto* ctrlHandler = MakeComCallback<
                ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
                HRESULT, ICoreWebView2Controller*>(
                [hwnd](HRESULT ctrlHr, ICoreWebView2Controller* controller) -> HRESULT {
                    if (FAILED(ctrlHr) || !controller) {
                        PostMessageW(hwnd, WM_APP_WEBVIEW_ERR, (WPARAM)ctrlHr, 0);
                        return S_OK;
                    }

                    g_wvController = ComPtr<ICoreWebView2Controller>(controller);
                    g_wvController->AddRef();

                    ComPtr<ICoreWebView2Controller2> ctrl2;
                    if (SUCCEEDED(g_wvController->QueryInterface(IID_PPV_ARGS(ctrl2.Put()))) && ctrl2) {
                        COREWEBVIEW2_COLOR bg = { 255, 11, 15, 25 }; // #0B0F19
                        ctrl2->put_DefaultBackgroundColor(bg);
                    }

                    ICoreWebView2* rawWv = nullptr;
                    if (FAILED(g_wvController->get_CoreWebView2(&rawWv)) || !rawWv) {
                        PostMessageW(hwnd, WM_APP_WEBVIEW_ERR, (WPARAM)E_FAIL, 0);
                        return S_OK;
                    }
                    g_wv = ComPtr<ICoreWebView2>(rawWv); // get_CoreWebView2 AddRef'd

                    ComPtr<ICoreWebView2Settings> settings;
                    if (SUCCEEDED(g_wv->get_Settings(settings.Put())) && settings) {
                        settings->put_IsStatusBarEnabled(FALSE);
                        settings->put_IsZoomControlEnabled(FALSE);
                        settings->put_AreDefaultContextMenusEnabled(FALSE);
                        settings->put_AreDevToolsEnabled(FALSE);
                        ComPtr<ICoreWebView2Settings3> settings3;
                        if (SUCCEEDED(settings->QueryInterface(IID_PPV_ARGS(settings3.Put()))) && settings3) {
                            settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
                        }
                    }

                    EventRegistrationToken navToken = {};
                    auto* navHandler = MakeComCallback<
                        ICoreWebView2NavigationCompletedEventHandler,
                        ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*>(
                        [hwnd](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                            g_navCompleted = true;
                            SendTelemetryPush();
                            return S_OK;
                        });
                    g_wv->add_NavigationCompleted(navHandler, &navToken);
                    navHandler->Release();

                    EventRegistrationToken msgToken = {};
                    auto* msgHandler = MakeComCallback<
                        ICoreWebView2WebMessageReceivedEventHandler,
                        ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs*>(
                        [hwnd](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                            if (!args) return S_OK;
                            LPWSTR msgW = nullptr;
                            HRESULT hr = args->TryGetWebMessageAsString(&msgW);
                            if (FAILED(hr) || !msgW) {
                                hr = args->get_WebMessageAsJson(&msgW);
                            }
                            if (SUCCEEDED(hr) && msgW) {
                                std::string utf8 = WideToUtf8(msgW);
                                CoTaskMemFree(msgW);
                                auto* req = new PendingRpc{ std::move(utf8) };
                                if (!PostMessageW(hwnd, WM_APP_RPC, 0, (LPARAM)req)) {
                                    delete req;
                                }
                            }
                            return S_OK;
                        });
                    g_wv->add_WebMessageReceived(msgHandler, &msgToken);
                    msgHandler->Release();

                    ResizeWebView();
                    g_wvController->put_IsVisible(TRUE);
                    g_wvReady = true;

                    std::wstring html = LoadUiHtmlFromResource();
                    if (html.empty()) {
                        html = L"<!doctype html><html><body style='background:#0B0F19;color:#F8FAFC;font-family:sans-serif;padding:32px'><h2>Missing IDR_UI_HTML resource</h2></body></html>";
                    }
                    g_wv->NavigateToString(html.c_str());
                    return S_OK;
                });

            HRESULT hrCtrl = env->CreateCoreWebView2Controller(hwnd, ctrlHandler);
            ctrlHandler->Release();
            if (FAILED(hrCtrl)) {
                PostMessageW(hwnd, WM_APP_WEBVIEW_ERR, (WPARAM)hrCtrl, 0);
            }
            return S_OK;
        });

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, userDataDir.c_str(), nullptr, envHandler);
    envHandler->Release();
    if (FAILED(hr)) {
        PostMessageW(hwnd, WM_APP_WEBVIEW_ERR, (WPARAM)hr, 0);
    }
}

static void EnableDarkTitleBar(HWND hwnd) {
    BOOL yes = TRUE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &yes, sizeof(yes)))) {
        DwmSetWindowAttribute(hwnd, 19, &yes, sizeof(yes));
    }
}

static LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            EnableDarkTitleBar(hwnd);
            SetTimer(hwnd, kTelemetryTimerId, 1000, nullptr);
            return 0;

        case WM_SIZE:
            ResizeWebView();
            return 0;

        case WM_GETMINMAXINFO: {
            auto* mmi = (MINMAXINFO*)lp;
            UINT dpi = GetDpiForWindow(hwnd);
            if (dpi == 0) dpi = 96;
            mmi->ptMinTrackSize.x = MulDiv(kMinWidthDip, (int)dpi, 96);
            mmi->ptMinTrackSize.y = MulDiv(kMinHeightDip, (int)dpi, 96);
            return 0;
        }

        case WM_DPICHANGED: {
            const RECT* suggested = (const RECT*)lp;
            if (suggested) {
                SetWindowPos(hwnd, nullptr,
                             suggested->left, suggested->top,
                             suggested->right - suggested->left,
                             suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            ResizeWebView();
            return 0;
        }

        case WM_DISPLAYCHANGE:
        case WM_DEVICECHANGE:
            g_cachedGpusValid = false;
            break;

        case WM_TIMER:
            if (wp == kTelemetryTimerId) {
                SendTelemetryPush();
            }
            return 0;

        case WM_APP_RPC: {
            auto* req = (PendingRpc*)lp;
            if (req) {
                std::string payload = std::move(req->rawJson);
                delete req;
                ProcessRpcMessage(payload);
            }
            return 0;
        }

        case WM_APP_WEBVIEW_ERR:
            ShowMissingWebView2Dialog(hwnd);
            DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            KillTimer(hwnd, kTelemetryTimerId);
            if (g_wvController) {
                g_wvController->Close();
                g_wvController.Reset();
            }
            g_wv.Reset();
            g_wvReady = false;
            g_navCompleted = false;
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ============================================================================
// Self-Test (--self-test-json) & End-to-End Test (--e2e-test) & Entrypoint
// ============================================================================
static bool RegValueExistsW(HKEY root, const wchar_t* subkey, const wchar_t* valName) {
    UniqueRegKey rk;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &rk.k) != ERROR_SUCCESS) return false;
    DWORD type = 0, bytes = 0;
    return RegQueryValueExW(rk.k, valName, nullptr, &type, nullptr, &bytes) == ERROR_SUCCESS;
}

static void DeleteDirRecursiveW(const std::wstring& dir) {
    if (!DirExistsW(dir)) return;
    WIN32_FIND_DATAW fd = {};
    HANDLE hFind = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring full = JoinPath(dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                DeleteDirRecursiveW(full);
            } else {
                SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(full.c_str());
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }
    RemoveDirectoryW(dir.c_str());
}

static int RunE2ETest(const std::wstring& tempDirRaw, const std::wstring& reportPath) {
    std::wstring tempDir = TrimTrailingSlashes(tempDirRaw);
    EnsureDirRecursiveW(tempDir);

    JsonValue assertions = JsonValue::MakeArray();
    int passedCount = 0;
    int failedCount = 0;
    auto check = [&](const std::string& name, bool cond, const std::string& detail = "") {
        if (cond) ++passedCount;
        else ++failedCount;
        JsonValue item = JsonValue::MakeObject();
        item.Set("name", JsonValue::MakeString(name));
        item.Set("passed", JsonValue::MakeBool(cond));
        item.Set("detail", JsonValue::MakeString(detail));
        assertions.Push(std::move(item));
    };

    JsonValue sysInfo = HandleGetSystemInfo();
    int recGame   = (int)sysInfo.GetInt("recommendedGameGpuIndex", 0);
    int recWorker = (int)sysInfo.GetInt("recommendedWorkerGpuIndex", 0);

    const wchar_t* kGpuPrefSubkey = L"Software\\Microsoft\\DirectX\\UserGpuPreferences";

    // ---- (a) XInput Proxy + Live Hot-Reload E2E ----
    {
        std::wstring mockXinput = JoinPath(tempDir, L"mock_xinput_game");
        DeleteDirRecursiveW(mockXinput);
        EnsureDirRecursiveW(mockXinput);

        std::wstring exePath = JoinPath(mockXinput, L"SampleGame.exe");
        std::wstring xinputPath = JoinPath(mockXinput, L"xinput1_4.dll");
        std::wstring xinputBakPath = JoinPath(mockXinput, L"xinput1_4.dll.orig_bak");
        WriteUtf8File(exePath, "MZ_DUMMY_GAME");
        WriteUtf8File(xinputPath, "ORIGINAL_XINPUT");

        JsonValue scanParams = JsonValue::MakeObject();
        scanParams.Set("path", JsonValue::MakeWideString(mockXinput));
        JsonValue scanRes = HandleScanGameDir(scanParams);
        check("xinput.scan.valid", scanRes.GetBool("valid", false), scanRes.GetString("type"));
        check("xinput.scan.type", scanRes.GetString("type") == "d3d12_dlss", scanRes.GetString("type"));
        check("xinput.scan.defaultTargetExe", scanRes.GetString("defaultTargetExe") == "SampleGame.exe", scanRes.GetString("defaultTargetExe"));
        check("xinput.scan.recommendedEnhancedBarriers", scanRes.GetInt("recommendedEnhancedBarriers", -1) == 0);
        const JsonValue* scanCfg = scanRes.Find("config");
        check("xinput.scan.defaultVsyncFalse", scanCfg && !scanCfg->GetBool("vsync", true));
        check("xinput.scan.defaultLowLatency1", scanCfg && scanCfg->GetInt("lowLatencyMode", -1) == 1);
        check("xinput.scan.defaultFgMulti2", scanCfg && scanCfg->GetInt("fgMulti", -1) == 2);

        JsonValue deployCfg = JsonValue::MakeObject();
        deployCfg.Set("enhancedBarriers", JsonValue::MakeInt(-1));
        deployCfg.Set("intensity", JsonValue::MakeDouble(1.20));
        deployCfg.Set("fgMulti", JsonValue::MakeInt(3));

        JsonValue deployParams = JsonValue::MakeObject();
        deployParams.Set("gameDir", JsonValue::MakeWideString(mockXinput));
        deployParams.Set("mode", JsonValue::MakeString("d3d12_dlss"));
        deployParams.Set("proxyDll", JsonValue::MakeString("xinput1_4.dll"));
        deployParams.Set("targetExe", JsonValue::MakeString("SampleGame.exe"));
        deployParams.Set("gameGpuIndex", JsonValue::MakeInt(recGame));
        deployParams.Set("workerGpuIndex", JsonValue::MakeInt(recWorker));
        deployParams.Set("config", std::move(deployCfg));

        JsonValue deployOut;
        std::string deployErr;
        bool deployOk = HandleDeployBridge(deployParams, deployOut, deployErr);
        check("xinput.deploy.ok", deployOk && deployOut.GetBool("deployed", false), deployErr);
        check("xinput.deploy.proxyDll", deployOut.GetString("proxyDll") == "xinput1_4.dll", deployOut.GetString("proxyDll"));

        std::string bakContent;
        bool hasBak = FileExistsW(xinputBakPath) && ReadAllBytes(xinputBakPath, bakContent) && bakContent == "ORIGINAL_XINPUT";
        check("xinput.deploy.xinputBackup", hasBak);

        std::wstring iniPath = JoinPath(mockXinput, L"xproc\\xproc_mgpu.ini");
        int enhIni = ReadIniIntW(iniPath, L"EnhancedBarriers", -1);
        int blkIni = ReadIniIntW(iniPath, L"BlockInGameDlssG", -1);
        int llmIni = ReadIniIntW(iniPath, L"LowLatencyMode", -1);
        int vsyncIni = ReadIniIntW(iniPath, L"Vsync", -1);
        check("xinput.deploy.enhancedBarriers0", enhIni == 0, "EnhancedBarriers=" + std::to_string(enhIni));
        check("xinput.deploy.blockInGameDlssG1", blkIni == 1, "BlockInGameDlssG=" + std::to_string(blkIni));
        check("xinput.deploy.defaultVsync0", vsyncIni == 0, "Vsync=" + std::to_string(vsyncIni));
        check("xinput.deploy.lowLatencyMode1", llmIni == 1, "LowLatencyMode=" + std::to_string(llmIni));
        check("xinput.deploy.workerExists", FileExistsW(JoinPath(mockXinput, L"xproc\\nvngx.dll_xproc_worker.exe")));

        std::wstring regVal = ReadRegString(HKEY_CURRENT_USER, kGpuPrefSubkey, exePath.c_str());
        check("xinput.deploy.registrySet", regVal.rfind(L"SpecificAdapter=", 0) == 0, WideToUtf8(regVal));

        // Create mock shared memory and verify live reload
        UniqueHandle hMockShm(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(XProcSharedMemory), kShmName));
        DWORD shmErr = GetLastError();
        XProcSharedMemory* mockShm = nullptr;
        bool shmCreatedFresh = hMockShm.Valid() && shmErr != ERROR_ALREADY_EXISTS;
        if (shmCreatedFresh) {
            mockShm = (XProcSharedMemory*)MapViewOfFile(hMockShm.h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(XProcSharedMemory));
            if (mockShm) {
                memset(mockShm, 0, sizeof(XProcSharedMemory));
                mockShm->magic = kXProcMagic;
                mockShm->version = kXProcVersion;
                mockShm->shutdownFlag = 0;
                mockShm->live.reloadSeq = 0;
            }
        }
        check("xinput.reload.mockShmCreated", mockShm != nullptr, shmCreatedFresh ? "fresh" : "shm_already_exists_or_failed");

        JsonValue reloadCfg = JsonValue::MakeObject();
        reloadCfg.Set("intensity", JsonValue::MakeDouble(1.55));
        reloadCfg.Set("fgMulti", JsonValue::MakeInt(4));
        reloadCfg.Set("lowLatencyMode", JsonValue::MakeInt(2));
        JsonValue reloadParams = JsonValue::MakeObject();
        reloadParams.Set("gameDir", JsonValue::MakeWideString(mockXinput));
        reloadParams.Set("config", std::move(reloadCfg));

        JsonValue reloadOut;
        std::string reloadErr;
        bool reloadOk = HandleSaveAndReloadConfig(reloadParams, reloadOut, reloadErr);
        check("xinput.reload.ok", reloadOk && reloadOut.GetBool("saved", false), reloadErr);
        check("xinput.reload.hotReloaded", reloadOut.GetBool("hotReloaded", false));
        check("xinput.reload.seqIncremented",
              mockShm && mockShm->live.reloadSeq == 1 && reloadOut.GetInt("reloadSeq", 0) == 1,
              "reloadSeq=" + std::to_string(reloadOut.GetInt("reloadSeq", 0)));

        double newInt = ReadIniDoubleW(iniPath, L"Intensity", 0.0);
        int newFg = ReadIniIntW(iniPath, L"FGMulti", 0);
        int newLlm = ReadIniIntW(iniPath, L"LowLatencyMode", -1);
        check("xinput.reload.iniUpdated", std::abs(newInt - 1.55) < 0.01 && newFg == 4 && newLlm == 2,
              "Intensity=" + std::to_string(newInt) + ", FGMulti=" + std::to_string(newFg) + ", LowLatencyMode=" + std::to_string(newLlm));

        if (mockShm) { UnmapViewOfFile(mockShm); mockShm = nullptr; }
        hMockShm.Close();

        JsonValue uninstParams = JsonValue::MakeObject();
        uninstParams.Set("gameDir", JsonValue::MakeWideString(mockXinput));
        JsonValue uninstOut;
        std::string uninstErr;
        bool uninstOk = HandleUninstallBridge(uninstParams, uninstOut, uninstErr);
        check("xinput.uninstall.ok", uninstOk && uninstOut.GetBool("uninstalled", false), uninstErr);

        std::string restoredContent;
        bool xinputRestored = FileExistsW(xinputPath) && ReadAllBytes(xinputPath, restoredContent) && restoredContent == "ORIGINAL_XINPUT";
        check("xinput.uninstall.xinputRestored", xinputRestored);
        check("xinput.uninstall.backupRemoved", !FileExistsW(xinputBakPath));
        check("xinput.uninstall.xprocRemoved", !DirExistsW(JoinPath(mockXinput, L"xproc")));
        check("xinput.uninstall.registryRestored", !RegValueExistsW(HKEY_CURRENT_USER, kGpuPrefSubkey, exePath.c_str()));

        DeleteDirRecursiveW(mockXinput);
    }

    // ---- (b) Nested AAA Subdir + PE64 version.dll Proxy E2E ----
    {
        std::wstring mockAaa = JoinPath(tempDir, L"mock_aaa_nested");
        DeleteDirRecursiveW(mockAaa);
        std::wstring binX64 = JoinPath(mockAaa, L"bin\\x64");
        EnsureDirRecursiveW(binX64);

        std::wstring launcherExe = JoinPath(mockAaa, L"GameLauncher.exe");
        std::wstring mainExe = JoinPath(binX64, L"SampleGame.exe");
        WriteUtf8File(launcherExe, "MZ_LAUNCHER");
        WriteUtf8File(mainExe, "MZ_DUMMY_AAA_GAME_BINARY");

        JsonValue scanParams = JsonValue::MakeObject();
        scanParams.Set("path", JsonValue::MakeWideString(mockAaa));
        JsonValue scanRes = HandleScanGameDir(scanParams);
        check("nested.scan.valid", scanRes.GetBool("valid", false));
        check("nested.scan.resolvedFromRoot", scanRes.GetBool("resolvedFromRoot", false));
        check("nested.scan.pathResolvedToBinX64",
              ToLowerWide(Utf8ToWide(scanRes.GetString("path"))) == ToLowerWide(binX64),
              scanRes.GetString("path"));
        check("nested.scan.originalPathPreserved",
              ToLowerWide(Utf8ToWide(scanRes.GetString("originalPath"))) == ToLowerWide(mockAaa),
              scanRes.GetString("originalPath"));
        check("nested.scan.typeUniversal", scanRes.GetString("type") == "d3d12_dlss", scanRes.GetString("type"));
        check("nested.scan.defaultTargetExe",
              scanRes.GetString("defaultTargetExe") == "SampleGame.exe",
              scanRes.GetString("defaultTargetExe"));
        check("nested.scan.proxyDllVersion",
              scanRes.GetString("proxyDll") == "version.dll",
              scanRes.GetString("proxyDll"));

        JsonValue deployCfg = JsonValue::MakeObject();
        deployCfg.Set("enhancedBarriers", JsonValue::MakeInt(-1));
        JsonValue deployParams = JsonValue::MakeObject();
        deployParams.Set("gameDir", JsonValue::MakeWideString(binX64));
        deployParams.Set("mode", JsonValue::MakeString("d3d12_dlss"));
        deployParams.Set("targetExe", JsonValue::MakeString("SampleGame.exe"));
        deployParams.Set("gameGpuIndex", JsonValue::MakeInt(recGame));
        deployParams.Set("workerGpuIndex", JsonValue::MakeInt(recWorker));
        deployParams.Set("config", std::move(deployCfg));

        JsonValue deployOut;
        std::string deployErr;
        bool deployOk = HandleDeployBridge(deployParams, deployOut, deployErr);
        check("nested.deploy.ok", deployOk && deployOut.GetBool("deployed", false), deployErr);
        check("nested.deploy.proxyDllVersion", deployOut.GetString("proxyDll") == "version.dll", deployOut.GetString("proxyDll"));
        check("nested.deploy.versionDllExists", FileExistsW(JoinPath(binX64, L"version.dll")));

        std::wstring iniPath = JoinPath(binX64, L"xproc\\xproc_mgpu.ini");
        std::wstring iniTarget = ReadIniStringW(iniPath, L"TargetExe", L"");
        int enhIni = ReadIniIntW(iniPath, L"EnhancedBarriers", -1);
        int fgIni  = ReadIniIntW(iniPath, L"FGMulti", -1);
        check("nested.deploy.iniTargetAndBarrier",
              iniTarget == L"SampleGame.exe" && enhIni == 0,
              WideToUtf8(iniTarget) + ", enh=" + std::to_string(enhIni));
        check("nested.deploy.defaultFgMulti2", fgIni == 2, "FGMulti=" + std::to_string(fgIni));

        std::wstring regVal = ReadRegString(HKEY_CURRENT_USER, kGpuPrefSubkey, mainExe.c_str());
        check("nested.deploy.registrySet", regVal.rfind(L"SpecificAdapter=", 0) == 0, WideToUtf8(regVal));

        JsonValue uninstParams = JsonValue::MakeObject();
        uninstParams.Set("gameDir", JsonValue::MakeWideString(binX64));
        JsonValue uninstOut;
        std::string uninstErr;
        bool uninstOk = HandleUninstallBridge(uninstParams, uninstOut, uninstErr);
        check("nested.uninstall.ok", uninstOk && uninstOut.GetBool("uninstalled", false), uninstErr);
        check("nested.uninstall.versionDllRemoved", !FileExistsW(JoinPath(binX64, L"version.dll")));
        check("nested.uninstall.xprocRemoved", !DirExistsW(JoinPath(binX64, L"xproc")));
        check("nested.uninstall.registryRestored", !RegValueExistsW(HKEY_CURRENT_USER, kGpuPrefSubkey, mainExe.c_str()));

        DeleteDirRecursiveW(mockAaa);
    }

    // ---- (c) Vulkan Implicit Layer E2E ----
    {
        std::wstring mockVk = JoinPath(tempDir, L"mock_vk_game");
        DeleteDirRecursiveW(mockVk);
        EnsureDirRecursiveW(mockVk);

        std::wstring vkExePath = JoinPath(mockVk, L"SampleVkGame.exe");
        std::wstring vkLoaderDll = JoinPath(mockVk, L"amd_fidelityfx_loader_vk.dll");
        WriteUtf8File(vkExePath, "MZ_DUMMY_VK_GAME");
        WriteUtf8File(vkLoaderDll, "MZ_DUMMY_VK_RUNTIME");

        JsonValue scanParams = JsonValue::MakeObject();
        scanParams.Set("path", JsonValue::MakeWideString(mockVk));
        JsonValue scanRes = HandleScanGameDir(scanParams);
        check("vk_layer.scan.valid", scanRes.GetBool("valid", false));
        check("vk_layer.scan.typeVulkan", scanRes.GetString("type") == "vulkan_dlss", scanRes.GetString("type"));
        check("vk_layer.scan.proxyVulkanLayer", scanRes.GetString("proxyDll") == "vulkan_layer", scanRes.GetString("proxyDll"));

        JsonValue deployCfg = JsonValue::MakeObject();
        deployCfg.Set("fgMulti", JsonValue::MakeInt(2));
        JsonValue deployParams = JsonValue::MakeObject();
        deployParams.Set("gameDir", JsonValue::MakeWideString(mockVk));
        deployParams.Set("mode", JsonValue::MakeString("vulkan_dlss"));
        deployParams.Set("proxyDll", JsonValue::MakeString("vulkan_layer"));
        deployParams.Set("targetExe", JsonValue::MakeString("SampleVkGame.exe"));
        deployParams.Set("gameGpuIndex", JsonValue::MakeInt(recGame));
        deployParams.Set("workerGpuIndex", JsonValue::MakeInt(recWorker));
        deployParams.Set("config", std::move(deployCfg));

        JsonValue deployOut;
        std::string deployErr;
        bool deployOk = HandleDeployBridge(deployParams, deployOut, deployErr);
        check("vk_layer.deploy.ok", deployOk && deployOut.GetBool("deployed", false), deployErr);
        check("vk_layer.deploy.proxyDll", deployOut.GetString("proxyDll") == "vulkan_layer", deployOut.GetString("proxyDll"));

        std::wstring vkDllOut = JoinPath(mockVk, L"xproc\\xproc_vk_layer.dll");
        std::wstring vkJsonOut = JoinPath(mockVk, L"xproc\\xproc_vk_layer.json");
        check("vk_layer.deploy.dllExists", FileExistsW(vkDllOut));
        check("vk_layer.deploy.jsonExists", FileExistsW(vkJsonOut));
        check("vk_layer.deploy.noVersionOrXinput",
              !FileExistsW(JoinPath(mockVk, L"version.dll")) && !FileExistsW(JoinPath(mockVk, L"xinput1_4.dll")));
        check("vk_layer.deploy.vkRegistrySet", IsVkLayerRegisteredEnabledW(vkJsonOut));

        DeploymentInspection insp = InspectDgnbDeployment(mockVk, L"SampleVkGame.exe", "vulkan_layer");
        check("vk_layer.inspect.deployedLatest",
              insp.deployed && insp.status == "deployed_latest" && insp.proxyDll == "vulkan_layer",
              insp.status + "/" + insp.proxyDll);

        JsonValue uninstParams = JsonValue::MakeObject();
        uninstParams.Set("gameDir", JsonValue::MakeWideString(mockVk));
        JsonValue uninstOut;
        std::string uninstErr;
        bool uninstOk = HandleUninstallBridge(uninstParams, uninstOut, uninstErr);
        check("vk_layer.uninstall.ok", uninstOk && uninstOut.GetBool("uninstalled", false), uninstErr);
        check("vk_layer.uninstall.dllRemoved", !FileExistsW(vkDllOut));
        check("vk_layer.uninstall.jsonRemoved", !FileExistsW(vkJsonOut));
        check("vk_layer.uninstall.xprocRemoved", !DirExistsW(JoinPath(mockVk, L"xproc")));
        check("vk_layer.uninstall.vkRegistryCleared", !RegValueExistsW(HKEY_CURRENT_USER, kVkImplicitLayersSubkey, vkJsonOut.c_str()));
        check("vk_layer.uninstall.gpuRegistryCleared", !RegValueExistsW(HKEY_CURRENT_USER, kGpuPrefSubkey, vkExePath.c_str()));

        DeleteDirRecursiveW(mockVk);
    }

    bool allPassed = (failedCount == 0);
    JsonValue report = JsonValue::MakeObject();
    report.Set("ok", JsonValue::MakeBool(allPassed));
    report.Set("passedCount", JsonValue::MakeInt(passedCount));
    report.Set("failedCount", JsonValue::MakeInt(failedCount));
    report.Set("assertions", std::move(assertions));

    if (!WriteUtf8File(reportPath, report.Dump(2))) {
        return 1;
    }
    return allPassed ? 0 : 1;
}

static int RunSelfTestJson(const std::wstring& outPath) {
    JsonValue report = JsonValue::MakeObject();
    report.Set("ok", JsonValue::MakeBool(true));
    report.Set("systemInfo", HandleGetSystemInfo());
    report.Set("liveTelemetry", HandleGetLiveTelemetry());
    std::string json = report.Dump(2);
    if (!WriteUtf8File(outPath, json)) {
        return 2;
    }
    return 0;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    g_hInst = hInst;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool coInited = SUCCEEDED(coHr);

    // Check CLI self-test / e2e-test modes
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        std::wstring selfTestOut;
        bool hasSelfTest = false;
        std::wstring e2eTempDir;
        std::wstring e2eReportOut;
        bool hasE2E = false;

        for (int i = 1; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"--self-test-json") == 0 && i + 1 < argc) {
                hasSelfTest = true;
                selfTestOut = argv[i + 1];
                break;
            }
            if (_wcsicmp(argv[i], L"--e2e-test") == 0 && i + 2 < argc) {
                hasE2E = true;
                e2eTempDir = argv[i + 1];
                e2eReportOut = argv[i + 2];
                break;
            }
        }
        LocalFree(argv);
        if (hasSelfTest) {
            int rc = RunSelfTestJson(selfTestOut);
            g_nvml.Shutdown();
            if (coInited) CoUninitialize();
            return rc;
        }
        if (hasE2E) {
            int rc = RunE2ETest(e2eTempDir, e2eReportOut);
            g_nvml.Shutdown();
            if (coInited) CoUninitialize();
            return rc;
        }
    }

    HBRUSH darkBrush = CreateSolidBrush(RGB(11, 15, 25));

    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = MainWndProc;
    wc.hInstance     = hInst;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = darkBrush;
    wc.lpszClassName = kWindowClass;
    wc.hIcon         = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm       = LoadIconW(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);

    // Center initial window on primary monitor work area (DPI scaled)
    POINT ptZero = { 0, 0 };
    HMONITOR hMon = MonitorFromPoint(ptZero, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(hMon, &mi);

    HDC hdcScreen = GetDC(nullptr);
    int screenDpi = hdcScreen ? GetDeviceCaps(hdcScreen, LOGPIXELSX) : 96;
    if (hdcScreen) ReleaseDC(nullptr, hdcScreen);
    if (screenDpi <= 0) screenDpi = 96;

    int workW = mi.rcWork.right - mi.rcWork.left;
    int workH = mi.rcWork.bottom - mi.rcWork.top;
    int winW  = std::min(workW, MulDiv(kInitWidthDip, screenDpi, 96));
    int winH  = std::min(workH, MulDiv(kInitHeightDip, screenDpi, 96));
    int posX  = mi.rcWork.left + (workW - winW) / 2;
    int posY  = mi.rcWork.top + (workH - winH) / 2;

    g_hwnd = CreateWindowExW(
        0,
        kWindowClass,
        kWindowTitle,
        WS_OVERLAPPEDWINDOW,
        posX, posY, winW, winH,
        nullptr, nullptr, hInst, nullptr
    );

    if (!g_hwnd) {
        DeleteObject(darkBrush);
        g_nvml.Shutdown();
        if (coInited) CoUninitialize();
        return 1;
    }

    ShowWindow(g_hwnd, nCmdShow ? nCmdShow : SW_SHOW);
    UpdateWindow(g_hwnd);
    InitWebView2(g_hwnd);

    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DeleteObject(darkBrush);
    g_nvml.Shutdown();
    if (coInited) CoUninitialize();
    return (int)msg.wParam;
}
