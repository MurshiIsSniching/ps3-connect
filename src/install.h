// Изтегляне, проверка на подписа и стартиране на официалните инсталатори.
#pragma once
#include <windows.h>
#include <winhttp.h>
#include <wintrust.h>
#include <softpub.h>
#include <wincrypt.h>
#include <shellapi.h>
#include <functional>
#include <string>

namespace install {

struct Handle {
    HINTERNET h;
    explicit Handle(HINTERNET x) : h(x) {}
    ~Handle() { if (h) WinHttpCloseHandle(h); }
    operator HINTERNET() const { return h; }
};

// Подава данните на sink парче по парче; false при всяка мрежова или HTTP грешка.
inline bool get(const std::wstring& url, const std::function<bool(const char*, DWORD, ULONGLONG)>& sink) {
    wchar_t host[256], path[2048];
    URL_COMPONENTS u = {sizeof(u)};
    u.lpszHostName = host; u.dwHostNameLength = 256;
    u.lpszUrlPath = path; u.dwUrlPathLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &u) || u.nScheme != INTERNET_SCHEME_HTTPS) return false;

    Handle session(WinHttpOpen(L"PS3Connect/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0));
    if (!session) return false;
    WinHttpSetTimeouts(session, 15000, 15000, 30000, 30000);
    Handle conn(WinHttpConnect(session, host, u.nPort, 0));
    if (!conn) return false;
    Handle req(WinHttpOpenRequest(conn, L"GET", path, nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE));
    if (!req || !WinHttpSendRequest(req, nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(req, nullptr)) return false;

    DWORD status = 0, n = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &n, nullptr);
    if (status != 200) return false;
    wchar_t lenText[32] = L"";
    n = sizeof(lenText);
    ULONGLONG total = 0, got = 0;
    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_CONTENT_LENGTH, nullptr, lenText, &n, nullptr)) total = _wcstoui64(lenText, nullptr, 10);

    char buf[32768];
    for (;;) {
        DWORD r = 0;
        if (!WinHttpReadData(req, buf, sizeof(buf), &r)) return false;
        if (!r) return !total || got == total;
        got += r;
        if (!sink(buf, r, total)) return false;
    }
}

// Първият инсталатор (.msi или .exe) от стабилна версия в отговора на GitHub API (подреден от най-нова).
inline std::string pickInstaller(const std::string& json, const std::string& repo, const std::string& ext) {
    const std::string prefix = "https://github.com/nefarius/" + repo + "/releases/download/";
    const std::string key = "\"browser_download_url\"";
    for (size_t p = json.find(key); p != std::string::npos; p = json.find(key, p + 1)) {
        size_t a = json.find('"', json.find(':', p) + 1);
        if (a == std::string::npos) break;
        size_t b = json.find('"', ++a);
        if (b == std::string::npos) break;
        std::string url = json.substr(a, b - a);
        if (_strnicmp(url.c_str(), prefix.c_str(), prefix.size()) != 0) continue;
        if (url.size() < 4 || url.substr(url.size() - 4) != ext || url.find("x64") == std::string::npos) continue;
        size_t pre = json.rfind("\"prerelease\"", p);
        if (pre != std::string::npos) {
            size_t v = json.find_first_not_of(" :\t\r\n", pre + 12);
            if (v != std::string::npos && json.compare(v, 4, "true") == 0) continue;
        }
        return url;
    }
    return "";
}

// Валиден Authenticode подпис -> име на издателя; иначе празен низ.
inline std::wstring verifiedSigner(const std::wstring& file) {
    WINTRUST_FILE_INFO f = {sizeof(f)};
    f.pcwszFilePath = file.c_str();
    WINTRUST_DATA d = {};
    d.cbStruct = sizeof(d);
    d.dwUIChoice = WTD_UI_NONE;
    d.fdwRevocationChecks = WTD_REVOKE_NONE;
    d.dwUnionChoice = WTD_CHOICE_FILE;
    d.pFile = &f;
    d.dwStateAction = WTD_STATEACTION_VERIFY;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    std::wstring name;
    if (WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &action, &d) == ERROR_SUCCESS) {
        CRYPT_PROVIDER_DATA* p = WTHelperProvDataFromStateData(d.hWVTStateData);
        CRYPT_PROVIDER_SGNR* s = p ? WTHelperGetProvSignerFromChain(p, 0, FALSE, 0) : nullptr;
        CRYPT_PROVIDER_CERT* c = s ? WTHelperGetProvCertFromChain(s, 0) : nullptr;
        wchar_t b[256] = L"";
        if (c && CertGetNameStringW(c->pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, b, 256) > 1) name = b;
    }
    d.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &action, &d);
    return name;
}

// Стартира инсталатора с неговия прозорец (лиценз + UAC) и чака края му.
inline DWORD runInstaller(HWND owner, const std::wstring& file) {
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring exe = std::wstring(sys) + L"\\msiexec.exe", args = L"/i \"" + file + L"\"";
    if (file.size() > 4 && !_wcsicmp(file.c_str() + file.size() - 4, L".exe")) { exe = file; args.clear(); }
    SHELLEXECUTEINFOW e = {sizeof(e)};
    e.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    e.hwnd = owner;
    e.lpFile = exe.c_str();
    e.lpParameters = args.c_str();
    e.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&e) || !e.hProcess) return GetLastError() ? GetLastError() : ERROR_GEN_FAILURE;
    WaitForSingleObject(e.hProcess, INFINITE);
    DWORD code = ERROR_GEN_FAILURE;
    GetExitCodeProcess(e.hProcess, &code);
    CloseHandle(e.hProcess);
    return code;
}

} // namespace install
