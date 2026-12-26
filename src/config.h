// Смяна на режима на контролера в %ProgramData%\DsHidMini\DsHidMini.json.
// Променят се само стойностите HidDeviceMode; останалото в файла остава непокътнато.
#pragma once
#include <windows.h>
#include <string>

namespace config {

inline size_t skipSpace(const std::string& s, size_t p) {
    while (p < s.size() && strchr(" \t\r\n", s[p])) p++;
    return p;
}
// p сочи отваряща кавичка; връща позицията след затварящата.
inline size_t skipString(const std::string& s, size_t p) {
    for (p++; p < s.size(); p++) {
        if (s[p] == '\\') p++;
        else if (s[p] == '"') return p + 1;
    }
    return std::string::npos;
}
inline size_t skipValue(const std::string& s, size_t p) {
    if (p >= s.size()) return std::string::npos;
    if (s[p] == '"') return skipString(s, p);
    if (s[p] != '{' && s[p] != '[') return s.find_first_of(",}] \t\r\n", p);
    int depth = 0;
    while (p < s.size()) {
        if (s[p] == '"') { p = skipString(s, p); if (p == std::string::npos) return p; continue; }
        if (s[p] == '{' || s[p] == '[') depth++;
        if ((s[p] == '}' || s[p] == ']') && --depth == 0) return p + 1;
        p++;
    }
    return std::string::npos;
}

// Обхожда членовете на обекта, започващ в obj ('{'); f(ключ, начало, край) връща true за спиране.
template <class F>
bool members(const std::string& s, size_t obj, F f) {
    size_t p = skipSpace(s, obj + 1);
    while (p < s.size() && s[p] == '"') {
        size_t k = skipString(s, p);
        if (k == std::string::npos) return false;
        std::string key = s.substr(p + 1, k - p - 2);
        p = skipSpace(s, k);
        if (p >= s.size() || s[p] != ':') return false;
        size_t a = skipSpace(s, p + 1), b = skipValue(s, a);
        if (b == std::string::npos) return false;
        if (f(key, a, b)) return true;
        p = skipSpace(s, b);
        if (p < s.size() && s[p] == ',') p = skipSpace(s, p + 1);
    }
    return p < s.size() && s[p] == '}';
}

inline bool findMember(const std::string& s, size_t obj, const char* name, size_t& a, size_t& b) {
    bool found = false;
    members(s, obj, [&](const std::string& k, size_t x, size_t y) {
        if (k != name) return false;
        a = x; b = y; return found = true;
    });
    return found;
}

// Задава режима общо и за всеки контролер със собствена настройка. false = непознат файл.
inline bool setMode(std::string& s, const std::string& mode) {
    const std::string value = "\"" + mode + "\"", entry = "\"HidDeviceMode\": " + value;
    size_t root = s.find('{');
    if (root == std::string::npos || !members(s, root, [](const std::string&, size_t, size_t) { return false; })) return false;
    auto insert = [&](size_t obj, const std::string& text) {
        size_t n = skipSpace(s, obj + 1);
        s.insert(obj + 1, text + (n < s.size() && s[n] == '}' ? "" : ","));
    };
    size_t a, b, x, y;
    if (findMember(s, root, "Devices", a, b) && s[a] == '{') {
        // Отзад напред, за да не се разместват още непроменените позиции.
        size_t limit = std::string::npos;
        for (;;) {
            size_t obj = std::string::npos;
            members(s, a, [&](const std::string&, size_t p, size_t) { if (p < limit && s[p] == '{') obj = p; return p >= limit; });
            if (obj == std::string::npos) break;
            if (findMember(s, obj, "HidDeviceMode", x, y)) s.replace(x, y - x, value);
            limit = obj;
        }
    }
    if (!findMember(s, root, "Global", a, b)) insert(root, "\"Global\": {" + entry + "}");
    else if (s[a] != '{') return false;
    else if (findMember(s, a, "HidDeviceMode", x, y)) s.replace(x, y - x, value);
    else insert(a, entry);
    return true;
}

inline std::string getMode(const std::string& s) {
    size_t root = s.find('{'), a, b, x, y;
    if (root == std::string::npos || !findMember(s, root, "Global", a, b) || s[a] != '{' ||
        !findMember(s, a, "HidDeviceMode", x, y) || s[x] != '"') return "XInput";     // подразбиране на драйвера
    return s.substr(x + 1, y - x - 2);
}

inline std::wstring path() {
    wchar_t b[MAX_PATH] = L"";
    DWORD n = GetEnvironmentVariableW(L"ProgramData", b, MAX_PATH);
    return n && n < MAX_PATH ? std::wstring(b) + L"\\DsHidMini\\DsHidMini.json" : L"";
}
inline bool load(std::string& out) {
    HANDLE f = CreateFileW(path().c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size = {};
    bool ok = GetFileSizeEx(f, &size) && size.QuadPart < (4 << 20);
    if (ok) {
        out.resize((size_t)size.QuadPart);
        DWORD n = 0;
        ok = ReadFile(f, &out[0], (DWORD)out.size(), &n, nullptr) && n == out.size();
    }
    CloseHandle(f);
    return ok;
}
// Записва на място: обикновен потребител може да променя файла, но не и да го подменя.
inline bool save(const std::string& s) {
    HANDLE f = CreateFileW(path().c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    bool ok = WriteFile(f, s.data(), (DWORD)s.size(), &n, nullptr) && n == s.size() && SetEndOfFile(f);
    CloseHandle(f);
    return ok;
}

enum class Result { Ok, Missing, Invalid, Denied };
inline Result apply(const char* mode) {
    std::string s;
    if (!load(s)) return Result::Missing;
    const std::string old = s;
    if (!setMode(s, mode)) return Result::Invalid;
    if (s == old) return Result::Ok;
    if (save(s)) return Result::Ok;
    save(old);
    return Result::Denied;
}

} // namespace config
