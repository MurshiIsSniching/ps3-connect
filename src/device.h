// Откриване на контролери, Bluetooth радио и драйвери.
#pragma once
#include <winsock2.h>
#include <windows.h>
#include <initguid.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <devpropdef.h>
#include <bluetoothapis.h>
#include <string>
#include <vector>

namespace dev {

// Интерфейс и свойства, публикувани от драйвера DsHidMini (dshmguid.h).
static const GUID kDsHidMiniInterface =
    {0x16f3fe42, 0xb710, 0x4f67, {0xb6, 0xee, 0x9a, 0x8d, 0x24, 0x9c, 0x9c, 0xe5}};
#define DSHM_FMTID {0x3fecf510, 0xcc94, 0x4fbe, {0x88, 0x39, 0x73, 0x82, 0x01, 0xf8, 0x4d, 0x59}}
static const DEVPROPKEY kBattery  = {DSHM_FMTID, 2};
static const DEVPROPKEY kIpcSlot  = {DSHM_FMTID, 6};
static const DEVPROPKEY kHidMode =       // активен режим: 4 = DS4Windows, 5 = XInput
    {{0x6d293077, 0xc3d6, 0x4062, {0x95, 0x97, 0xbe, 0x43, 0x89, 0x40, 0x4c, 0x02}}, 2};
static const DEVPROPKEY kHostAddress =   // адрес на хоста, записан в контролера (UINT64)
    {{0xa92f26ca, 0xeda7, 0x4b1d, {0x9d, 0xb2, 0x27, 0xb6, 0x8a, 0xa5, 0xa2, 0xeb}}, 1};
static const DEVPROPKEY kDeviceAddress = // собствен адрес на контролера (низ)
    {{0x2bd67d8b, 0x8beb, 0x48d5, {0x87, 0xe0, 0x6c, 0xda, 0x34, 0x28, 0x04, 0x0a}}, 1};

struct Controller {
    std::wstring instanceId;
    std::wstring address;
    bool wireless = false;
    bool hasHost = false;
    ULONGLONG host = 0;
    BYTE battery = 0;
    BYTE mode = 0;
    UINT32 slot = 0;          // 0 = непознат
};

struct Snapshot {
    bool radio = false;
    ULONGLONG radioAddress = 0;
    bool bthps3 = false;      // инсталиран и достатъчно нов
    bool dshidmini = false;
    bool vigem = false;       // драйверът за виртуални контролери
    bool psMode = false;      // в настройките е избран видът PlayStation
    bool rawUsb = false;      // контролер на кабел без драйвера DsHidMini
    std::vector<Controller> controllers;

    const Controller* find(bool wireless) const {
        for (auto& c : controllers) if (c.wireless == wireless) return &c;
        return nullptr;
    }
    bool paired(const Controller& c) const {
        return radio && c.hasHost && c.host == radioAddress;
    }
};

inline bool startsWithI(const std::wstring& s, const wchar_t* prefix) {
    return _wcsnicmp(s.c_str(), prefix, wcslen(prefix)) == 0;
}

inline std::wstring formatAddress(ULONGLONG a) {
    wchar_t b[24];
    swprintf(b, 24, L"%02X:%02X:%02X:%02X:%02X:%02X", (unsigned)(a >> 40 & 255), (unsigned)(a >> 32 & 255),
             (unsigned)(a >> 24 & 255), (unsigned)(a >> 16 & 255), (unsigned)(a >> 8 & 255), (unsigned)(a & 255));
    return b;
}

// "AABBCCDDEEFF" -> "AA:BB:CC:DD:EE:FF"; други формати остават непроменени.
inline std::wstring prettyAddress(const std::wstring& s) {
    if (s.size() != 12) return s;
    std::wstring r;
    for (size_t i = 0; i < 12; i++) { if (i && i % 2 == 0) r += L':'; r += (wchar_t)towupper(s[i]); }
    return r;
}

template <class T>
bool readProperty(HDEVINFO set, SP_DEVINFO_DATA& d, const DEVPROPKEY& key, DEVPROPTYPE want, T& out) {
    DEVPROPTYPE type = 0;
    return SetupDiGetDevicePropertyW(set, &d, &key, &type, (PBYTE)&out, sizeof(out), nullptr, 0) && type == want;
}

inline std::wstring instanceId(HDEVINFO set, SP_DEVINFO_DATA& d) {
    wchar_t b[MAX_DEVICE_ID_LEN] = L"";
    SetupDiGetDeviceInstanceIdW(set, &d, b, MAX_DEVICE_ID_LEN, nullptr);
    return b;
}

inline bool readRadio(ULONGLONG& address) {
    BLUETOOTH_FIND_RADIO_PARAMS p = {sizeof(p)};
    HANDLE radio = nullptr;
    HBLUETOOTH_RADIO_FIND find = BluetoothFindFirstRadio(&p, &radio);
    if (!find) return false;
    BLUETOOTH_RADIO_INFO info = {};
    info.dwSize = sizeof(info);
    bool ok = BluetoothGetRadioInfo(radio, &info) == ERROR_SUCCESS;
    if (ok) address = info.address.ullLong & 0xFFFFFFFFFFFFull;
    CloseHandle(radio);
    BluetoothFindRadioClose(find);
    return ok;
}

// DsHidMini изисква BthPS3 2.0.144 или по-нов.
inline bool bthPs3Installed() {
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (!n || n > MAX_PATH - 32) return false;
    wcscat(path, L"\\drivers\\BthPS3.sys");
    DWORD ignored = 0, size = GetFileVersionInfoSizeW(path, &ignored);
    if (!size) return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
    std::vector<BYTE> data(size);
    VS_FIXEDFILEINFO* v = nullptr;
    UINT len = 0;
    if (!GetFileVersionInfoW(path, 0, size, data.data()) || !VerQueryValueW(data.data(), L"\\", (void**)&v, &len) || !v)
        return true;
    ULONGLONG have = ((ULONGLONG)v->dwFileVersionMS << 32) | v->dwFileVersionLS;
    ULONGLONG need = (2ull << 48) | (0ull << 32) | (144ull << 16);
    return have >= need;
}

inline bool dsHidMiniInstalled() {
    wchar_t v[64];
    DWORD size = sizeof(v);
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Nefarius Software Solutions e.U.\\Nefarius DsHidMini Driver",
                        L"Version", RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, v, &size) == ERROR_SUCCESS;
}

inline bool interfacePresent(const GUID& g) {
    HDEVINFO set = SetupDiGetClassDevsW(&g, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return false;
    SP_DEVINFO_DATA d = {sizeof(d)};
    bool found = SetupDiEnumDeviceInfo(set, 0, &d);
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

inline Snapshot scan() {
    Snapshot s;
    s.radio = readRadio(s.radioAddress);
    s.bthps3 = bthPs3Installed();
    s.dshidmini = dsHidMiniInstalled();

    HDEVINFO set = SetupDiGetClassDevsW(&kDsHidMiniInterface, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA d = {sizeof(d)};
        for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &d); i++) {
            Controller c;
            c.instanceId = instanceId(set, d);
            c.wireless = !startsWithI(c.instanceId, L"USB\\");
            wchar_t addr[64] = L"";
            if (readProperty(set, d, kDeviceAddress, DEVPROP_TYPE_STRING, addr)) {
                addr[63] = 0;
                c.address = prettyAddress(addr);
            }
            c.hasHost = readProperty(set, d, kHostAddress, DEVPROP_TYPE_UINT64, c.host);
            readProperty(set, d, kBattery, DEVPROP_TYPE_BYTE, c.battery);
            readProperty(set, d, kHidMode, DEVPROP_TYPE_BYTE, c.mode);
            readProperty(set, d, kIpcSlot, DEVPROP_TYPE_UINT32, c.slot);
            s.controllers.push_back(c);
            s.dshidmini = true;
        }
        SetupDiDestroyDeviceInfoList(set);
    }

    if (!s.find(false)) {
        set = SetupDiGetClassDevsW(nullptr, L"USB", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
        if (set != INVALID_HANDLE_VALUE) {
            SP_DEVINFO_DATA d = {sizeof(d)};
            for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &d) && !s.rawUsb; i++)
                s.rawUsb = startsWithI(instanceId(set, d), L"USB\\VID_054C&PID_0268");
            SetupDiDestroyDeviceInfoList(set);
        }
    }
    return s;
}

} // namespace dev
