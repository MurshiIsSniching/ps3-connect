// Проверява протокола срещу имитация на драйвера и избора на инсталатор.
#include "../src/device.h"
#include "../src/ipc.h"
#include "../src/install.h"
#include <stdio.h>
static int fails;
#define CHECK(x) do { bool ok_ = (x); printf("%s  %s\n", ok_ ? "OK  " : "FAIL", #x); if (!ok_) fails++; } while (0)
static HANDLE rd, wr; static BYTE* mem; static bool mute, badReply;
static DWORD WINAPI driver(void*) {
    for (;;) {
        WaitForSingleObject(rd, INFINITE);
        if (mute) continue;
        UINT32* m = (UINT32*)mem;           // type,target,command,index,size
        LONG st = (m[0] == 2 && m[1] == 2 && m[4] == 20 && m[3] == 1) ? 0 : (LONG)0xC00000E8;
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

    BYTE* slot = mem + g + 60;              // втори слот
    *(UINT32*)slot = 2; *(LONG*)(slot + 4) = 8; slot[8] = 1; slot[8 + 3] = 0x40; slot[8 + 6] = 200; slot[8 + 30] = 4;
    ipc::InputReader in; ipc::Report rep;
    CHECK(in.read(2, rep) && rep.buttons[1] == 0x40 && rep.lx == 200 && rep.battery == 4);
    *(LONG*)(slot + 4) = 9; CHECK(!in.read(2, rep));
    CHECK(!in.read(1, rep)); CHECK(!in.read(0, rep)); CHECK(!in.read(5000, rep));

    std::string base = "https://github.com/nefarius/BthPS3/releases/download/";
    auto rel = [](const char* pre, std::string u) { return std::string("{\"prerelease\": ") + pre + ",\"assets\":[{\"browser_download_url\": \"" + u + "\"}]},"; };
    CHECK(install::pickMsi(rel("true", base + "b/x64_b.msi") + rel("false", base + "a/x64.cab") + rel("false", base + "a/x64_a.msi"), "BthPS3") == base + "a/x64_a.msi");
    CHECK(install::pickMsi(rel("false", "https://evil.example/x64.msi"), "BthPS3").empty());
    CHECK(install::pickMsi("{\"message\":\"rate limit\"}", "BthPS3").empty());
    CHECK(install::pickMsi("\"browser_download_url\"", "BthPS3").empty());
    wchar_t self[MAX_PATH]; GetModuleFileNameW(0, self, MAX_PATH);
    CHECK(install::verifiedSigner(self).empty());
    CHECK(dev::formatAddress(0x001A7DDA7113ull) == L"00:1A:7D:DA:71:13");
    CHECK(dev::prettyAddress(L"04766e123456") == L"04:76:6E:12:34:56");
    dev::Snapshot s = dev::scan();
    CHECK(s.controllers.empty() && !s.bthps3 && !s.dshidmini && !s.rawUsb);
    printf(fails ? "НЕУСПЕХ: %d\n" : "Всички проверки минаха\n", fails);
    ExitProcess(fails);
}
