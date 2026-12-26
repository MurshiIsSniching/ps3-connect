// Проверява протокола срещу имитация на драйвера и избора на инсталатор.
#include "../src/device.h"
#include "../src/ipc.h"
#include "../src/install.h"
#include "../src/config.h"
#include "../src/bridge.h"
#include <stdio.h>
static int fails;
#define CHECK(x) do { bool ok_ = (x); printf("%s  %s\n", ok_ ? "OK  " : "FAIL", #x); if (!ok_) fails++; } while (0)
static HANDLE rd, wr; static BYTE* mem; static bool mute, badReply;
static DWORD WINAPI driver(void*) {
    for (;;) {
        WaitForSingleObject(rd, INFINITE);
        if (mute) continue;
        UINT32* m = (UINT32*)mem;           // type,target,command,index,size
        LONG st = (m[0] == 2 && m[1] == 2 && (m[4] == 20 || (m[2] == 4 && m[4] == 22 && mem[20] == 200 && mem[21] == 1)) && m[3] == 1) ? 0 : (LONG)0xC00000E8;
        UINT32 cmd = m[2];
        m[0] = 4; m[1] = badReply ? 0 : 3; m[4] = cmd == 6 ? 28 : 24; ((LONG*)m)[5] = st;
        if (cmd == 6) ((LONG*)m)[6] = (LONG)0x8000001A;
        SetEvent(wr);
    }
}
int main() {
    CHECK(ipc::send(ipc::PairToCurrentHost, 1).result == ipc::Result::Unavailable);
    DWORD g = ipc::granularity();
    HANDLE mx = CreateMutexW(0, 0, L"Global\\DsHidMiniCommandMutex");
    rd = CreateEventW(0, 0, 0, L"Global\\DsHidMiniReadEvent"); wr = CreateEventW(0, 0, 0, L"Global\\DsHidMiniWriteEvent");
    HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, 0, PAGE_READWRITE, 0, g * 4, L"Global\\DsHidMiniSharedMemory");
    mem = (BYTE*)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    CreateThread(0, 0, driver, 0, 0, 0);
    auto r = ipc::send(ipc::PairToCurrentHost, 1);
    CHECK(r.result == ipc::Result::Ok && r.status == 0 && r.readStatus == (LONG)0x8000001A);
    r = ipc::send(ipc::DisconnectBluetooth, 1);
    CHECK(r.result == ipc::Result::Ok && r.status == 0 && r.readStatus == 0);
    CHECK(ipc::send(ipc::PairToCurrentHost, 2).status < 0);
    CHECK(ipc::send(ipc::PairToCurrentHost, 0).result == ipc::Result::Unavailable);
    badReply = true; CHECK(ipc::send(ipc::PairToCurrentHost, 1).result == ipc::Result::BadReply); badReply = false;
    mute = true; CHECK(ipc::send(ipc::PairToCurrentHost, 1, 200).result == ipc::Result::Timeout); mute = false;
    SetEvent(wr);   // закъснял сигнал не бива да мине за отговор
    CHECK(ipc::send(ipc::PairToCurrentHost, 1).result == ipc::Result::Ok);

    CHECK(ipc::setRumble(1, 200, 1).status == 0);

    BYTE* slot = mem + g + 60;              // втори слот
    *(UINT32*)slot = 2; *(LONG*)(slot + 4) = 8; slot[8] = 1; slot[8 + 3] = 0x40; slot[8 + 6] = 200; slot[8 + 30] = 4;
    ipc::InputReader in; ipc::Report rep;
    CHECK(in.read(2, rep) && rep.buttons[1] == 0x40 && rep.lx == 200 && rep.battery == 4);
    *(LONG*)(slot + 4) = 9; CHECK(!in.read(2, rep));
    CHECK(!in.read(1, rep)); CHECK(!in.read(0, rep)); CHECK(!in.read(5000, rep));

    std::string base = "https://github.com/nefarius/BthPS3/releases/download/";
    auto rel = [](const char* pre, std::string u) { return std::string("{\"prerelease\": ") + pre + ",\"assets\":[{\"browser_download_url\": \"" + u + "\"}]},"; };
    CHECK(install::pickInstaller(rel("true", base + "b/x64_b.msi") + rel("false", base + "a/x64.cab") + rel("false", base + "a/x64_a.msi"), "BthPS3", ".msi") == base + "a/x64_a.msi");
    CHECK(install::pickInstaller(rel("false", "https://evil.example/x64.msi"), "BthPS3", ".msi").empty());
    CHECK(install::pickInstaller("{\"message\":\"rate limit\"}", "BthPS3", ".msi").empty());
    CHECK(install::pickInstaller("\"browser_download_url\"", "BthPS3", ".msi").empty());
    CHECK(install::pickInstaller(rel("false", "https://github.com/nefarius/ViGEmBus/releases/download/v1.22.0/ViGEmBus_1.22.0_x64_x86_arm64.exe"), "ViGEmBus", ".exe").size() > 0);

    auto mode = [](std::string s, const char* m) { return config::setMode(s, m) ? s : std::string("FAIL"); };
    CHECK(mode("{}", "XInput") == "{\"Global\": {\"HidDeviceMode\": \"XInput\"}}");
    CHECK(mode("{ \"IPCEnabled\": true }", "DS4Windows") == "{\"Global\": {\"HidDeviceMode\": \"DS4Windows\"}, \"IPCEnabled\": true }");
    CHECK(mode("{\"Global\":{}}", "SXS") == "{\"Global\":{\"HidDeviceMode\": \"SXS\"}}");
    CHECK(mode("{\"Global\":{\"a\":\"}\\\"\",\"HidDeviceMode\":\"XInput\"},\"Devices\":{\"A\":{\"HidDeviceMode\":\"SDF\",\"n\":[1,2]},\"B\":{},\"C\":{\"HidDeviceMode\":\"GPJ\"}}}", "DS4Windows")
          == "{\"Global\":{\"a\":\"}\\\"\",\"HidDeviceMode\":\"DS4Windows\"},\"Devices\":{\"A\":{\"HidDeviceMode\":\"DS4Windows\",\"n\":[1,2]},\"B\":{},\"C\":{\"HidDeviceMode\":\"DS4Windows\"}}}");
    CHECK(mode("{\"Global\":{", "XInput") == "FAIL" && mode("", "XInput") == "FAIL" && mode("{\"Global\":5}", "XInput") == "FAIL");
    CHECK(config::getMode("{}") == "XInput" && config::getMode(mode("{}", "DS4Windows")) == "DS4Windows");

    wchar_t tmp[MAX_PATH]; GetTempPathW(MAX_PATH, tmp);
    std::wstring root = std::wstring(tmp) + L"ps3test" + std::to_wstring(GetTickCount64());
    CreateDirectoryW(root.c_str(), nullptr); CreateDirectoryW((root + L"\\DsHidMini").c_str(), nullptr);
    SetEnvironmentVariableW(L"ProgramData", root.c_str());
    CHECK(config::apply("XInput") == config::Result::Missing);
    HANDLE jf = CreateFileW(config::path().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    DWORD wrote; WriteFile(jf, "{\"IPCEnabled\": true}", 20, &wrote, nullptr); CloseHandle(jf);
    std::string disk;
    CHECK(config::apply("DS4Windows") == config::Result::Ok && config::load(disk) && config::getMode(disk) == "DS4Windows");
    CHECK(config::apply("SXS") == config::Result::Ok && config::load(disk) && disk == "{\"Global\": {\"HidDeviceMode\": \"SXS\"},\"IPCEnabled\": true}");
    DeleteFileW(config::path().c_str()); RemoveDirectoryW((root + L"\\DsHidMini").c_str()); RemoveDirectoryW(root.c_str());

    ipc::Report p = {}; p.lx = p.ly = p.rx = p.ry = 128;
    DS4_REPORT d = bridge::convert(p);
    CHECK(d.wButtons == 8 && d.bSpecial == 0 && d.bThumbLX == 128);
    p.lx = 131; p.ry = 0; p.buttons[0] = 0x10 | 0x20 | 0x08; p.buttons[1] = 0x40 | 0x01; p.pressure[4] = 77;
    d = bridge::convert(p);
    CHECK(d.wButtons == (DS4_BUTTON_DPAD_NORTHEAST | DS4_BUTTON_OPTIONS | DS4_BUTTON_CROSS | DS4_BUTTON_TRIGGER_LEFT) && d.bTriggerL == 77 && d.bThumbLX == 128 && d.bThumbRY == 0);
    p = ipc::Report(); p.buttons[0] = 0x01; CHECK(bridge::convert(p).bSpecial == DS4_SPECIAL_BUTTON_TOUCHPAD);
    p.buttons[2] = 1; d = bridge::convert(p); CHECK(d.bSpecial == DS4_SPECIAL_BUTTON_PS && (d.wButtons & DS4_BUTTON_SHARE));
    UCHAR out[64] = {5, 0xFF, 4, 0, 30, 200}; BYTE big = 0, little = 0;
    CHECK(bridge::rumbleFrom(out, big, little) && big == 200 && little == 30);
    out[1] = 2; CHECK(!bridge::rumbleFrom(out, big, little));
    { bridge::Bridge b; b.start(); b.set({1, 2}); Sleep(300); CHECK(b.active() == 0); b.set({}); b.stop(); }    // без ViGEmBus

    wchar_t self[MAX_PATH]; GetModuleFileNameW(0, self, MAX_PATH);
    CHECK(install::verifiedSigner(self).empty());
    CHECK(dev::formatAddress(0x001A7DDA7113ull) == L"00:1A:7D:DA:71:13");
    CHECK(dev::prettyAddress(L"04766e123456") == L"04:76:6E:12:34:56");
    dev::Snapshot s = dev::scan();
    CHECK(s.controllers.empty() && !s.bthps3 && !s.dshidmini && !s.rawUsb);
    printf(fails ? "НЕУСПЕХ: %d\n" : "Всички проверки минаха\n", fails);
    ExitProcess(fails);
}
