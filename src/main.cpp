// PS3 Connect - сдвояване на DualShock 3 / SIXAXIS по USB и безжична връзка през Bluetooth.
#include "device.h"
#include "ipc.h"
#include "install.h"
#include "config.h"
#include "bridge.h"
#include <objidl.h>
#include <gdiplus.h>
#include <windowsx.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>
using namespace Gdiplus;
#ifdef DEMO
#include "../test/demo.h"
#endif

enum { ID_INSTALL = 101, ID_PAIR, ID_DISCONNECT, ID_STYLE, ID_LANG, ID_OPEN, ID_EXIT };
enum { WM_APP_STATE = WM_APP + 1, WM_APP_LOG, WM_APP_IDLE, WM_APP_TRAY };
static const int W = 720, H = 736;

static HWND g_wnd, g_btn[4], g_lang;
static std::atomic<bool> g_en{false};
static const wchar_t* T(const wchar_t* bg, const wchar_t* en) { return g_en ? en : bg; }
static double g_scale = 1;
static std::mutex g_lock;
static dev::Snapshot g_next;            // пази се от g_lock
static dev::Snapshot g_state;           // само UI нишката
static std::wstring g_log;
static bool g_started = false;
static std::atomic<bool> g_busy{false}, g_quit{false};
static bool g_restart = false;          // току-що са инсталирани драйвери
static ipc::InputReader g_reader;
static ipc::Report g_report;
static bridge::Bridge g_bridge;
static bool g_haveReport = false;

static const Color BG(255, 18, 20, 27), CARD(255, 29, 32, 42), LINE(255, 52, 57, 73), FG(255, 236, 238, 244),
    DIM(255, 155, 162, 180), BLUE(255, 74, 134, 255), GREEN(255, 62, 201, 128), AMBER(255, 243, 178, 62);

static void log(const std::wstring& s) { PostMessageW(g_wnd, WM_APP_LOG, 0, (LPARAM) new std::wstring(s)); }

// ---------------------------------------------------------------- действия

static std::wstring hex(LONG v) { wchar_t b[16]; swprintf(b, 16, L"0x%08X", (unsigned)v); return b; }

static std::wstring describe(ipc::Reply r) {
    switch (r.result) {
        case ipc::Result::Unavailable: return T(L"драйверът не отговаря. Извади и включи кабела; ако не помогне, рестартирай компютъра.", L"the driver is not responding. Unplug and replug the cable; if that doesn't help, restart the computer.");
        case ipc::Result::Busy:        return T(L"друга програма управлява контролера. Затвори DsHidMini ControlApp.", L"another program is controlling the controller. Close DsHidMini ControlApp.");
        case ipc::Result::Timeout:     return T(L"контролерът не отговори навреме. Извади и включи кабела.", L"the controller did not respond in time. Unplug and replug the cable.");
        case ipc::Result::BadReply:    return T(L"неочакван отговор от драйвера. Обнови DsHidMini.", L"unexpected reply from the driver. Update DsHidMini.");
        default: break;
    }
    LONG s = r.status < 0 ? r.status : r.readStatus;
    if (s == (LONG)0x8000001A) return T(L"няма включен Bluetooth адаптер.", L"no Bluetooth adapter is turned on.");
    if (s == (LONG)0xC00000BB) return T(L"този контролер не поддържа сдвояване (вероятно е копие или адаптер).", L"this controller does not support pairing (it is probably a clone or an adapter).");
    return T(L"грешка ", L"error ") + hex(s) + L".";
}

static void pairAll(dev::Snapshot s) {
    std::wstring msg;
    for (auto& c : s.controllers) {
        if (c.wireless) continue;
        ipc::Reply r = ipc::send(ipc::PairToCurrentHost, c.slot);
        bool ok = r.result == ipc::Result::Ok && r.status >= 0 && r.readStatus >= 0;
        msg = ok ? T(L"Готово: контролерът е сдвоен с този компютър. Извади кабела и натисни бутона PS.", L"Done: the controller is paired with this computer. Unplug the cable and press the PS button.")
                 : T(L"Сдвояването не успя: ", L"Pairing failed: ") + describe(r);
        if (!ok) break;
    }
    log(msg.empty() ? T(L"Няма контролер, свързан с кабел.", L"No controller is connected by cable.") : msg);
}

static void disconnectAll(dev::Snapshot s) {
    for (auto& c : s.controllers) {
        if (!c.wireless) continue;
        ipc::Reply r = ipc::send(ipc::DisconnectBluetooth, c.slot);
        if (r.result != ipc::Result::Ok || r.status < 0) { log(T(L"Прекъсването не успя: ", L"Disconnecting failed: ") + describe(r)); return; }
    }
    log(T(L"Безжичната връзка е прекъсната. Натисни PS, за да се свържеш отново.", L"Wireless connection closed. Press PS to reconnect."));
}

static bool installOne(const wchar_t* repo, const char* ext = ".msi") {
    std::wstring name = repo;
    std::string repoA(name.begin(), name.end());
    log(T(L"Търся последната версия на ", L"Looking for the latest version of ") + name + L"…");

    std::string json;
    std::string url;
    if (install::get(L"https://api.github.com/repos/nefarius/" + name + L"/releases?per_page=20",
                     [&](const char* p, DWORD n, ULONGLONG) { json.append(p, n); return json.size() < 16u << 20; }))
        url = install::pickInstaller(json, repoA, ext);
    if (url.empty()) {
        log(T(L"Не можах да намеря инсталатора на ", L"Could not find the installer for ") + name + T(L". Изтегли инсталатора от отворената страница.", L". Download the installer from the page that opened."));
        ShellExecuteW(g_wnd, L"open", (L"https://github.com/nefarius/" + name + L"/releases").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return false;
    }

    wchar_t dir[MAX_PATH + 1], unique[64];
    GetTempPathW(MAX_PATH, dir);
    swprintf(unique, 64, L"PS3Connect-%lu-%llu-", GetCurrentProcessId(), (unsigned long long)GetTickCount64());
    std::wstring file = std::wstring(dir) + unique + name + std::wstring(ext, ext + 4);
    HANDLE f = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) { log(T(L"Не мога да запиша във временната папка.", L"Cannot write to the temporary folder.")); return false; }
    ULONGLONG got = 0;
    int shown = -1;
    bool ok = install::get(std::wstring(url.begin(), url.end()), [&](const char* p, DWORD n, ULONGLONG total) {
        DWORD w = 0;
        if (!WriteFile(f, p, n, &w, nullptr) || w != n) return false;
        got += n;
        int pct = total ? (int)(got * 100 / total) : 0;
        if (pct != shown) { shown = pct; log(T(L"Изтеглям ", L"Downloading ") + name + L"… " + std::to_wstring(pct) + L"%"); }
        return !g_quit;
    });
    CloseHandle(f);

    bool installed = false;
    if (!ok) {
        log(T(L"Изтеглянето на ", L"Download interrupted: ") + name + T(L" прекъсна. Провери интернет връзката и опитай пак.", L". Check your internet connection and try again."));
    } else {
        log(T(L"Проверявам цифровия подпис на ", L"Checking the digital signature of ") + name + L"…");
        std::wstring signer = install::verifiedSigner(file);
        if (signer.empty()) {
            log(T(L"Спрях инсталацията: ", L"Installation stopped: ") + name + T(L" няма валиден цифров подпис.", L" has no valid digital signature."));
        } else if (MessageBoxW(g_wnd, (T(L"Изтеглен е официалният инсталатор на ", L"Downloaded the official installer for ") + name + T(L".\n\nЦифров подпис: ", L".\n\nDigital signature: ") + signer +
                       T(L"\n\nДа го стартирам ли? Windows ще поиска администраторски права.", L"\n\nRun it now? Windows will ask for administrator rights.")).c_str(),
                       T(L"Инсталиране на драйвер", L"Driver installation"), MB_YESNO | MB_ICONQUESTION) != IDYES) {
            log(T(L"Инсталацията е отказана.", L"Installation cancelled."));
        } else {
            log(T(L"Следвай стъпките в инсталатора на ", L"Follow the steps in the installer for ") + name + L"…");
            DWORD code = install::runInstaller(g_wnd, file);
            installed = code == 0 || code == ERROR_SUCCESS_REBOOT_REQUIRED || code == ERROR_SUCCESS_REBOOT_INITIATED;
            if (!installed)
                log(code == ERROR_INSTALL_USEREXIT ? T(L"Инсталацията на ", L"Installation cancelled: ") + name + T(L" е отказана.", L".")
                                                   : T(L"Инсталаторът на ", L"The installer for ") + name + T(L" завърши с грешка ", L" finished with error ") + std::to_wstring(code) + L".");
        }
    }
    DeleteFileW(file.c_str());
    return installed;
}

static void installDrivers(dev::Snapshot s) {
    if (!s.bthps3 && !installOne(L"BthPS3")) return;
    if (!s.dshidmini && !installOne(L"DsHidMini")) return;
    PostMessageW(g_wnd, WM_APP_IDLE, 1, 0);
    log(T(L"Драйверите са инсталирани. Рестартирай компютъра, преди да продължиш.", L"The drivers are installed. Restart the computer before you continue."));
}

static void switchStyle(dev::Snapshot s) {
    bool ps = !s.psMode;
    if (ps && !dev::interfacePresent(bridge::kViGEmInterface)) {
        if (!installOne(L"ViGEmBus", ".exe")) return;
        for (int i = 0; i < 20 && !dev::interfacePresent(bridge::kViGEmInterface); i++) Sleep(500);
        if (!dev::interfacePresent(bridge::kViGEmInterface)) {
            log(T(L"ViGEmBus е инсталиран. Рестартирай компютъра и натисни бутона отново.", L"ViGEmBus is installed. Restart the computer and press the button again."));
            return;
        }
    }
    switch (config::apply(ps ? "DS4Windows" : "XInput")) {
        case config::Result::Ok: break;
        case config::Result::Missing: log(T(L"Не намирам настройките на DsHidMini. Отвори веднъж DsHidMini ControlApp и опитай пак.", L"DsHidMini settings not found. Open DsHidMini ControlApp once and try again.")); return;
        case config::Result::Invalid: log(T(L"Файлът с настройки на DsHidMini е повреден. Запази го наново от DsHidMini ControlApp.", L"The DsHidMini settings file is damaged. Save it again from DsHidMini ControlApp.")); return;
        case config::Result::Denied: log(T(L"Няма права за промяна. Стартирай DsHidMini ControlApp като администратор веднъж и опитай пак.", L"No permission to change the settings. Run DsHidMini ControlApp as administrator once and try again.")); return;
    }
    // Режимът се прилага при следващото свързване.
    bool cut = false;
    for (auto& c : s.controllers)
        if (c.wireless && c.slot) { ipc::Reply r = ipc::send(ipc::DisconnectBluetooth, c.slot); cut = r.result == ipc::Result::Ok && r.status >= 0; }
    if (s.find(false)) log(T(L"Готово. Извади кабела и го включи отново.", L"Done. Unplug the cable and plug it in again."));
    else if (cut) log(T(L"Готово. Натисни PS, за да се свърже контролерът отново.", L"Done. Press PS to reconnect the controller."));
    else if (s.find(true)) log(T(L"Готово. Изключи контролера (задръж PS) и го включи отново.", L"Done. Turn the controller off (hold PS) and on again."));
    else log(T(L"Готово. Ще важи при следващото свързване.", L"Done. It applies the next time you connect."));
}

static void run(void (*fn)(dev::Snapshot)) {
    if (g_busy.exchange(true)) return;
    InvalidateRect(g_wnd, nullptr, FALSE);
    for (HWND b : g_btn) EnableWindow(b, FALSE);
    dev::Snapshot s = g_state;
    std::thread([fn, s] {
        HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        fn(s);
        if (SUCCEEDED(co)) CoUninitialize();
        g_busy = false;
        PostMessageW(g_wnd, WM_APP_IDLE, 0, 0);
    }).detach();
}

// ---------------------------------------------------------------- рисуване

static void round(GraphicsPath& p, REAL x, REAL y, REAL w, REAL h, REAL r) {
    p.AddArc(x, y, r * 2, r * 2, 180, 90);
    p.AddArc(x + w - r * 2, y, r * 2, r * 2, 270, 90);
    p.AddArc(x + w - r * 2, y + h - r * 2, r * 2, r * 2, 0, 90);
    p.AddArc(x, y + h - r * 2, r * 2, r * 2, 90, 90);
    p.CloseFigure();
}
static void box(Graphics& g, REAL x, REAL y, REAL w, REAL h, REAL r, Color fill, Color line) {
    GraphicsPath p; round(p, x, y, w, h, r);
    SolidBrush b(fill); Pen pen(line, 1);
    g.FillPath(&b, &p); g.DrawPath(&pen, &p);
}
static void text(Graphics& g, const std::wstring& s, REAL x, REAL y, REAL w, REAL h, REAL px, Color c,
                 bool bold = false, StringAlignment ax = StringAlignmentNear, StringAlignment ay = StringAlignmentNear) {
    FontFamily fam(L"Segoe UI");
    Font f(fam.IsAvailable() ? &fam : FontFamily::GenericSansSerif(), px, bold ? FontStyleBold : FontStyleRegular, UnitPixel);
    StringFormat sf; sf.SetAlignment(ax); sf.SetLineAlignment(ay); sf.SetTrimming(StringTrimmingEllipsisWord);
    SolidBrush b(c);
    g.DrawString(s.c_str(), -1, &f, RectF(x, y, w, h), &sf, &b);
}

enum Mark { Wait, Now, Done };
static void card(Graphics& g, int n, REAL y, Mark m, const std::wstring& title, const std::wstring& body) {
    box(g, 20, y, 680, 92, 12, CARD, m == Now ? BLUE : LINE);
    Color c = m == Done ? GREEN : m == Now ? BLUE : LINE;
    SolidBrush b(c);
    g.FillEllipse(&b, 38.f, y + 28, 36.f, 36.f);
    if (m == Done) {
        Pen p(Color(255, 12, 30, 20), 3.5f);
        p.SetStartCap(LineCapRound); p.SetEndCap(LineCapRound); p.SetLineJoin(LineJoinRound);
        PointF t[] = {{48, y + 47}, {54, y + 53}, {65, y + 40}};
        g.DrawLines(&p, t, 3);
    } else {
        text(g, std::to_wstring(n), 38, y + 28, 36, 36, 17, FG, true, StringAlignmentCenter, StringAlignmentCenter);
    }
    text(g, title, 90, y + 13, 400, 24, 16, FG, true);
    text(g, body, 90, y + 38, 400, 46, 13, DIM);
}

static const wchar_t* battery(BYTE b) {
    switch (b) {
        case 1: return T(L"почти празна", L"almost empty"); case 2: return T(L"ниска", L"low"); case 3: return T(L"средна", L"medium"); case 4: return T(L"висока", L"high");
        case 5: return T(L"пълна", L"full"); case 0xEE: return T(L"зарежда се", L"charging"); case 0xEF: return T(L"заредена", L"charged"); default: return T(L"неизвестна", L"unknown");
    }
}

static void key(Graphics& g, bool on, REAL x, REAL y, REAL w, REAL h, const wchar_t* s) {
    box(g, x, y, w, h, 6, on ? BLUE : BG, on ? BLUE : LINE);
    text(g, s, x - 4, y, w + 8, h, 11, on ? FG : DIM, true, StringAlignmentCenter, StringAlignmentCenter);
}
static void stick(Graphics& g, REAL cx, REAL cy, BYTE x, BYTE y, bool on) {
    SolidBrush base(BG), dot(on ? BLUE : g_haveReport ? FG : LINE); Pen pen(on ? BLUE : LINE, 1);
    g.FillEllipse(&base, cx - 30, cy - 30, 60.f, 60.f);
    g.DrawEllipse(&pen, cx - 30, cy - 30, 60.f, 60.f);
    REAL dx = (x - 128) / 128.f * 20, dy = (y - 128) / 128.f * 20;
    g.FillEllipse(&dot, cx + dx - 9, cy + dy - 9, 18.f, 18.f);
}
static void face(Graphics& g, bool on, REAL cx, REAL cy, int shape, Color c) {
    SolidBrush base(on ? c : BG); Pen ring(on ? c : LINE, 1), p(on ? BG : g_haveReport ? c : DIM, 2);
    g.FillEllipse(&base, cx - 15, cy - 15, 30.f, 30.f);
    g.DrawEllipse(&ring, cx - 15, cy - 15, 30.f, 30.f);
    PointF tri[] = {{cx, cy - 7}, {cx + 7, cy + 5}, {cx - 7, cy + 5}};
    if (shape == 0) g.DrawPolygon(&p, tri, 3);
    if (shape == 1) g.DrawEllipse(&p, cx - 6, cy - 6, 12.f, 12.f);
    if (shape == 2) { g.DrawLine(&p, cx - 5, cy - 5, cx + 5, cy + 5); g.DrawLine(&p, cx + 5, cy - 5, cx - 5, cy + 5); }
    if (shape == 3) g.DrawRectangle(&p, cx - 5.5f, cy - 5.5f, 11.f, 11.f);
}
static void tester(Graphics& g, REAL y) {
    box(g, 20, y, 680, 188, 12, CARD, LINE);
    text(g, T(L"Тест на бутоните", L"Button test"), 38, y + 12, 200, 20, 13, FG, true);
    text(g, g_haveReport ? T(L"Натискай бутоните и движи стиковете", L"Press the buttons and move the sticks") : T(L"Активира се при свързан контролер", L"Active when a controller is connected"),
         282, y + 12, 400, 20, 12, DIM, false, StringAlignmentFar);
    ipc::Report r = {};
    r.lx = r.ly = r.rx = r.ry = 128;
    if (g_haveReport) r = g_report;
    BYTE a = r.buttons[0], b = r.buttons[1];
    key(g, b & 0x01, 38, y + 44, 62, 24, L"L2");   key(g, b & 0x04, 108, y + 44, 62, 24, L"L1");
    key(g, b & 0x08, 550, y + 44, 62, 24, L"R1");  key(g, b & 0x02, 620, y + 44, 62, 24, L"R2");
    key(g, a & 0x10, 90, y + 80, 28, 28, L"▲");    key(g, a & 0x40, 90, y + 142, 28, 28, L"▼");
    key(g, a & 0x80, 58, y + 111, 28, 28, L"◄");   key(g, a & 0x20, 122, y + 111, 28, 28, L"►");
    stick(g, 238, y + 118, r.lx, r.ly, a & 0x02);
    key(g, a & 0x01, 306, y + 62, 52, 22, L"SELECT");
    key(g, a & 0x08, 362, y + 62, 52, 22, L"START");
    key(g, r.buttons[2] & 0x01, 336, y + 98, 48, 40, L"PS");
    stick(g, 482, y + 118, r.rx, r.ry, a & 0x04);
    face(g, b & 0x10, 616, y + 95, 0, Color(255, 64, 201, 162));
    face(g, b & 0x20, 648, y + 125, 1, Color(255, 240, 100, 100));
    face(g, b & 0x40, 616, y + 155, 2, Color(255, 120, 160, 255));
    face(g, b & 0x80, 584, y + 125, 3, Color(255, 232, 136, 206));
}

// Контролерът отчита само пет степени, затова няма проценти.
static void batteryField(Graphics& g, REAL x, REAL y) {
    const dev::Controller* c = g_state.find(true);
    if (!c) c = g_state.find(false);
    BYTE v = c ? c->battery : 0;
    if (c && !v && g_haveReport) v = g_report.battery;
    bool charging = v == 0xEE;
    int bars = v == 0xEF ? 5 : v <= 5 ? v : 0;
    Color col = charging || bars >= 3 ? GREEN : bars == 2 ? AMBER : bars == 1 ? Color(255, 240, 90, 90) : LINE;
    text(g, T(L"Батерия", L"Battery"), x - 2, y, 160, 18, 12, DIM);
    box(g, x + 1, y + 19, 50, 22, 5, CARD, col);
    SolidBrush b(col);
    g.FillRectangle(&b, x + 52, y + 26, 3.f, 8.f);
    for (int i = 0; i < bars; i++) g.FillRectangle(&b, x + 5 + i * 8.6f, y + 23, 7.f, 14.f);
    if (charging) {
        PointF bolt[] = {{x + 29, y + 21}, {x + 19, y + 31}, {x + 25, y + 31}, {x + 22, y + 39}, {x + 33, y + 28}, {x + 27, y + 28}};
        g.FillPolygon(&b, bolt, 6);
    }
    text(g, c ? battery(v) : T(L"няма контролер", L"no controller"), x + 60, y + 21, 112, 20, 13, bars || charging ? col : DIM, true);
}

static void paint(Graphics& g) {
    const auto& s = g_state;
    const dev::Controller* usb = s.find(false); const dev::Controller* bt = s.find(true);
    bool drivers = s.bthps3 && s.dshidmini;
    bool paired = usb && s.paired(*usb);

    text(g, L"PS3 Connect", 20, 14, 400, 34, 24, FG, true);
    text(g, T(L"PS3 контролер – от кабел към безжично", L"PS3 controller – from cable to wireless"), 21, 47, 480, 20, 13, DIM);
    batteryField(g, 305, 14);
    std::wstring radio = s.radio ? T(L"Bluetooth: включен", L"Bluetooth: on") : T(L"Bluetooth: няма или е изключен", L"Bluetooth: missing or off");
    text(g, radio, 430, 18, 270, 20, 13, s.radio ? GREEN : AMBER, true, StringAlignmentFar);
    if (s.radio) text(g, dev::formatAddress(s.radioAddress), 430, 38, 270, 20, 12, DIM, false, StringAlignmentFar);

    std::wstring t = T(L"Липсва: ", L"Missing: ");
    if (!s.bthps3) t += L"BthPS3 (Bluetooth)";
    if (!s.bthps3 && !s.dshidmini) t += L", ";
    if (!s.dshidmini) t += T(L"DsHidMini (контролер)", L"DsHidMini (controller)");
    card(g, 1, 78, drivers ? Done : Now, T(L"Драйвери", L"Drivers"),
         !drivers ? t + T(L". Изтеглят се от официалните страници в GitHub.", L". Downloaded from the official GitHub pages.")
         : g_restart ? T(L"Инсталирани. Рестартирай компютъра, преди да продължиш.", L"Installed. Restart the computer before you continue.") : T(L"BthPS3 и DsHidMini са инсталирани.", L"BthPS3 and DsHidMini are installed."));

    if (usb) t = (paired ? T(L"Сдвоен с този компютър. Адрес: ", L"Paired with this computer. Address: ") : T(L"Свързан, но още не е сдвоен с този компютър. Адрес: ", L"Connected, but not yet paired with this computer. Address: ")) +
                 (usb->address.empty() ? T(L"неизвестен", L"unknown") : usb->address);
    else if (s.rawUsb && drivers) t = T(L"Открит е контролер, но драйверът още не го управлява. Извади и включи кабела.", L"Controller found, but the driver is not handling it yet. Unplug and replug the cable.");
    else if (s.rawUsb) t = T(L"Открит е контролер. Първо инсталирай драйверите.", L"Controller found. Install the drivers first.");
    else if (bt) t = T(L"Кабелът вече не е нужен.", L"The cable is no longer needed.");
    else t = T(L"Свържи контролера с USB кабел, който пренася данни.", L"Connect the controller with a USB cable that carries data.");
    card(g, 2, 180, paired || (bt && !usb) ? Done : drivers || s.rawUsb ? Now : Wait, T(L"Свързване с кабел", L"Cable connection"), t);

    if (bt) t = T(L"Свързан безжично. Адрес: ", L"Connected wirelessly. Address: ") + (bt->address.empty() ? T(L"неизвестен", L"unknown") : bt->address);
    else if (!s.radio) t = T(L"Включи Bluetooth в Windows или постави Bluetooth адаптер.", L"Turn on Bluetooth in Windows or plug in a Bluetooth adapter.");
    else if (usb) t = paired ? T(L"Сега извади кабела и натисни бутона PS.", L"Now unplug the cable and press the PS button.") : T(L"Първо сдвои контролера.", L"Pair the controller first.");
    else t = T(L"Ако контролерът вече е сдвоен, натисни бутона PS и изчакай няколко секунди.", L"If the controller is already paired, press the PS button and wait a few seconds.");
    card(g, 3, 282, bt ? Done : paired ? Now : Wait, T(L"Безжична връзка", L"Wireless connection"), t);

    BYTE want = s.psMode ? 4 : 5;
    const dev::Controller* c = bt ? bt : usb;
    if (c && c->mode && s.psMode != (c->mode == 4)) t = usb && !bt ? T(L"Извади и включи кабела, за да влезе промяната в сила.", L"Unplug and replug the cable to apply the change.")
                                                             : T(L"Свържи контролера отново, за да влезе промяната в сила.", L"Reconnect the controller to apply the change.");
    else if (s.psMode && !s.vigem) t = T(L"Липсва драйверът ViGEmBus. Върни на Xbox и избери PlayStation отново.", L"The ViGEmBus driver is missing. Switch to Xbox, then to PlayStation again.");
    else if (s.psMode) t = T(L"Игрите виждат PS4 контролер. Дръж програмата пусната, може и скрита.", L"Games see a PS4 controller. Keep this program running; it can be hidden.");
    else t = T(L"Игрите показват Xbox бутони. Оттук можеш да ги смениш на PlayStation.", L"Games show Xbox buttons. You can switch them to PlayStation here.");
    card(g, 4, 384, c && c->mode == want && (!s.psMode || g_bridge.active()) ? Done : Wait, T(L"Бутони в игрите", L"Buttons in games"), t);

    tester(g, 486);
    text(g, g_log, 20, 684, 575, 40, 13, FG);
}

static void drawButton(const DRAWITEMSTRUCT* d) {
    Bitmap bmp(d->rcItem.right, d->rcItem.bottom);
    {
        Graphics g(&bmp);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.Clear(d->CtlID == ID_LANG ? BG : CARD);
        g.ScaleTransform((REAL)g_scale, (REAL)g_scale);
        REAL w = (REAL)(d->rcItem.right / g_scale), h = (REAL)(d->rcItem.bottom / g_scale);
        bool off = d->itemState & ODS_DISABLED, down = d->itemState & ODS_SELECTED;
        box(g, 1, 1, w - 2, h - 2, 8, off ? CARD : down ? Color(255, 50, 104, 214) : BLUE, off ? LINE : BLUE);
        if (d->itemState & ODS_FOCUS && !off) { GraphicsPath p; round(p, 3, 3, w - 6, h - 6, 6); Pen pen(FG, 1); g.DrawPath(&pen, &p); }
        wchar_t s[64]; GetWindowTextW(d->hwndItem, s, 64);
        text(g, s, 0, 0, w, h, 13, off ? DIM : FG, true, StringAlignmentCenter, StringAlignmentCenter);
    }
    Graphics(d->hDC).DrawImage(&bmp, 0, 0, d->rcItem.right, d->rcItem.bottom);
}

// ---------------------------------------------------------------- прозорец

static NOTIFYICONDATAW g_nid;
static bool g_tray = false;             // иконата до часовника е създадена
static UINT g_taskbarCreated;

static std::wstring trayTip() {
    if (const dev::Controller* c = g_state.find(true))
        return std::wstring(T(L"PS3 Connect\nСвързан безжично. Батерия: ", L"PS3 Connect\nConnected wirelessly. Battery: ")) + battery(c->battery);
    return g_state.find(false) ? T(L"PS3 Connect\nСвързан с кабел", L"PS3 Connect\nConnected by cable")
                               : T(L"PS3 Connect\nНяма свързан контролер", L"PS3 Connect\nNo controller connected");
}
static void trayAdd() {
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_wnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_APP_TRAY;
    if (!g_nid.hIcon)
        g_nid.hIcon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1), IMAGE_ICON,
                                        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    lstrcpynW(g_nid.szTip, trayTip().c_str(), 128);
    g_tray = Shell_NotifyIconW(NIM_ADD, &g_nid);
}
static void trayUpdate() {
    if (!g_tray) { trayAdd(); return; }     // при вход в Windows лентата може още да не е готова
    std::wstring tip = trayTip();
    if (tip == g_nid.szTip) return;
    g_nid.uFlags = NIF_TIP;
    lstrcpynW(g_nid.szTip, tip.c_str(), 128);
    Shell_NotifyIconW(NIM_MODIFY, &g_nid);
}
static void showWindow() {
    ShowWindow(g_wnd, IsIconic(g_wnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_wnd);
}
static void hideToTray() {
    static bool told = false;
    ShowWindow(g_wnd, SW_HIDE);
    g_reader.close();
    g_haveReport = false;
    if (told) return;
    told = true;
    NOTIFYICONDATAW n = g_nid;
    n.uFlags = NIF_INFO;
    n.dwInfoFlags = NIIF_INFO;
    lstrcpynW(n.szInfoTitle, L"PS3 Connect", 64);
    lstrcpynW(n.szInfo, T(L"Програмата остава тук. За изход: десен бутон върху иконата.",
                          L"The program stays here. To exit, right-click the icon."), 256);
    Shell_NotifyIconW(NIM_MODIFY, &n);
}
static void trayMenu() {
    HMENU m = CreatePopupMenu();
    const dev::Controller* c = g_state.find(true);
    AppendMenuW(m, MF_STRING, ID_OPEN, T(L"Отвори", L"Open"));
    AppendMenuW(m, MF_STRING | (c && c->slot && !g_busy ? 0 : MF_GRAYED), ID_DISCONNECT, T(L"Прекъсни контролера", L"Disconnect controller"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, ID_EXIT, T(L"Изход", L"Exit"));
    SetMenuDefaultItem(m, ID_OPEN, FALSE);
    POINT p; GetCursorPos(&p);
    SetForegroundWindow(g_wnd);             // иначе менюто не се затваря при щракване встрани
    TrackPopupMenu(m, TPM_RIGHTBUTTON, p.x, p.y, 0, g_wnd, nullptr);
    PostMessageW(g_wnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}
static void quit() {
    if (g_busy && MessageBoxW(g_wnd, T(L"Операцията още не е приключила. Да затворя ли програмата?", L"The operation has not finished yet. Close the program anyway?"),
                              L"PS3 Connect", MB_YESNO | MB_ICONWARNING) != IDYES) return;
    if (g_state.psMode && g_state.dshidmini &&
        MessageBoxW(g_wnd, T(L"Избран е видът PlayStation. Докато програмата е спряна, игрите няма да виждат контролера.\n\nДа изляза ли?",
                             L"PlayStation buttons are selected. While this program is closed, games will not see the controller.\n\nExit anyway?"),
                    L"PS3 Connect", MB_YESNO | MB_ICONWARNING) != IDYES) return;
    DestroyWindow(g_wnd);
}

static void setButton(HWND b, const wchar_t* label, bool enabled) {
    wchar_t old[64]; GetWindowTextW(b, old, 64);
    if (wcscmp(old, label)) SetWindowTextW(b, label);
    if ((bool)IsWindowEnabled(b) != enabled) EnableWindow(b, enabled);
}
static void refresh() {
    const auto& s = g_state;
    const dev::Controller* usb = s.find(false);
    bool drivers = s.bthps3 && s.dshidmini, idle = !g_busy;
    setButton(g_btn[0], drivers ? T(L"Инсталирани", L"Installed") : T(L"Инсталирай", L"Install"), idle && !drivers);
    setButton(g_btn[1], usb && s.paired(*usb) ? T(L"Сдвои отново", L"Pair again") : T(L"Сдвои", L"Pair"), idle && usb && usb->slot && s.radio);
    setButton(g_btn[2], T(L"Прекъсни", L"Disconnect"), idle && s.find(true) && s.find(true)->slot);
    setButton(g_btn[3], s.psMode ? T(L"Смени на Xbox", L"Switch to Xbox") : T(L"Смени на PlayStation", L"Switch to PlayStation"), idle && s.dshidmini);
    trayUpdate();
    InvalidateRect(g_wnd, nullptr, FALSE);
}

static std::string signature(const dev::Snapshot& s) {
    std::string r;
    for (auto& c : s.controllers) r += std::string(c.instanceId.begin(), c.instanceId.end()) + "#" + std::to_string(c.slot) + "/" + std::to_string(c.mode) + ";";
    return r;
}

static void onState() {
    dev::Snapshot n;
    { std::lock_guard<std::mutex> l(g_lock); n = g_next; }
    bool hadBt = g_state.find(true);
    // При промяна пускаме споделената памет, за да може драйверът да я създаде наново.
    if (signature(n) != signature(g_state)) { g_reader.close(); g_haveReport = false; }
    if (signature(n) != signature(g_state) || n.vigem != g_state.vigem) {
        std::set<UINT32> slots;
        // Един и същ контролер по кабел и безжично не бива да стане два.
        for (auto& c : n.controllers)
            if (c.slot && c.mode == 4 && (c.wireless || !n.find(true))) slots.insert(c.slot);
        g_bridge.set(slots);
    }
    g_state = n;
    if (!g_busy) {
        if (n.find(true) && !hadBt) g_log = T(L"Контролерът е свързан безжично и е готов за игра.", L"The controller is connected wirelessly and ready to play.");
        else if (!n.find(true) && hadBt && !n.find(false)) g_log = T(L"Безжичната връзка прекъсна. Натисни PS, за да се свържеш отново.", L"The wireless connection was lost. Press PS to reconnect.");
        else if (!g_started) g_log = n.bthps3 && n.dshidmini ? T(L"Готов.", L"Ready.") : T(L"Започни с инсталиране на драйверите (еднократно).", L"Start by installing the drivers (one time only).");
        g_started = true;
    }
    refresh();
}

static void onTimer() {
    if (!IsWindowVisible(g_wnd)) return;
    const dev::Controller* c = g_state.find(true);
    if (!c) c = g_state.find(false);
    ipc::Report r;
    bool have = c && c->slot && g_reader.read(c->slot, r);
    if (!have && g_haveReport) g_reader.close();
    if (have != g_haveReport || (have && memcmp(&r, &g_report, 10))) {   // само бутони и стикове, без сензорите
        g_haveReport = have;
        if (have) g_report = r;
        RECT a = {0, (LONG)(486 * g_scale), (LONG)(W * g_scale), (LONG)(676 * g_scale)};
        InvalidateRect(g_wnd, &a, FALSE);
    }
}

// Запазеният избор има предимство; иначе български само при български Windows.
static void loadLanguage() {
    DWORD v = 0, n = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\PS3Connect", L"English", RRF_RT_REG_DWORD, nullptr, &v, &n) == ERROR_SUCCESS) g_en = v != 0;
    else g_en = PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_BULGARIAN;
}
static void toggleLanguage() {
    g_en = !g_en;
    DWORD v = g_en;
    RegSetKeyValueW(HKEY_CURRENT_USER, L"Software\\PS3Connect", L"English", REG_DWORD, &v, sizeof(v));
    SetWindowTextW(g_lang, T(L"English", L"Български"));
    if (!g_busy) g_log = T(L"Готов.", L"Ready.");
    refresh();
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == g_taskbarCreated && m) { trayAdd(); return 0; }     // Explorer е рестартиран
    switch (m) {
    case WM_COMMAND:
        if (HIWORD(w) != BN_CLICKED) break;
        if (LOWORD(w) == ID_INSTALL) run(installDrivers);
        if (LOWORD(w) == ID_PAIR) run(pairAll);
        if (LOWORD(w) == ID_DISCONNECT) run(disconnectAll);
        if (LOWORD(w) == ID_STYLE) run(switchStyle);
        if (LOWORD(w) == ID_LANG) toggleLanguage();
        if (LOWORD(w) == ID_OPEN) showWindow();
        if (LOWORD(w) == ID_EXIT) quit();
        return 0;
    case WM_APP_STATE: onState(); return 0;
    case WM_APP_LOG: {
        std::wstring* s = (std::wstring*)l;
        g_log = *s; delete s;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_APP_IDLE: if (w) g_restart = true; refresh(); return 0;
    case WM_TIMER: onTimer(); return 0;
    case WM_DRAWITEM: drawButton((DRAWITEMSTRUCT*)l); return TRUE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        Bitmap bmp(rc.right, rc.bottom);
        {
            Graphics g(&bmp);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
            g.Clear(BG);
            g.ScaleTransform((REAL)g_scale, (REAL)g_scale);
            paint(g);
        }
        Graphics(dc).DrawImage(&bmp, 0, 0, rc.right, rc.bottom);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CLOSE:
        if (g_tray) hideToTray(); else quit();
        return 0;
    case WM_APP_TRAY:
        if (l == WM_LBUTTONUP) showWindow();
        if (l == WM_RBUTTONUP) trayMenu();
        return 0;
    case WM_DESTROY: Shell_NotifyIconW(NIM_DELETE, &g_nid); g_quit = true; PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\PS3ConnectSingleInstance");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(L"PS3Connect", nullptr)) { ShowWindow(other, IsIconic(other) ? SW_RESTORE : SW_SHOW); SetForegroundWindow(other); }
        return 0;
    }
    loadLanguage();
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    g_log = T(L"Проверка на системата…", L"Checking the system…");
    GdiplusStartupInput gi; ULONG_PTR token;
    if (GdiplusStartup(&token, &gi, nullptr) != Ok) return 1;

    HDC screen = GetDC(nullptr);
    g_scale = GetDeviceCaps(screen, LOGPIXELSX) / 96.0;
    ReleaseDC(nullptr, screen);
    RECT work = {}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);   // малки екрани
    double fit = (work.bottom - work.top - 40) / (double)H;
    if (fit > 0.5 && fit < g_scale) g_scale = fit;

    WNDCLASSEXW c = {sizeof(c)};
    c.lpfnWndProc = proc; c.hInstance = inst; c.lpszClassName = L"PS3Connect";
    c.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
    c.hIcon = c.hIconSm = LoadIconW(inst, MAKEINTRESOURCEW(1));
    RegisterClassExW(&c);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT r = {0, 0, (LONG)(W * g_scale), (LONG)(H * g_scale)};
    AdjustWindowRectEx(&r, style, FALSE, 0);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    g_wnd = CreateWindowExW(0, c.lpszClassName, L"PS3 Connect", style,
        work.left + (work.right - work.left - ww) / 2, work.top + std::max(0L, (work.bottom - work.top - wh) / 2),
        ww, wh, nullptr, nullptr, inst, nullptr);
    if (!g_wnd) return 1;
    for (int i = 0; i < 4; i++)
        g_btn[i] = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED | BS_OWNERDRAW,
            (int)(516 * g_scale), (int)((78 + 102 * i + 28) * g_scale), (int)(166 * g_scale), (int)(36 * g_scale),
            g_wnd, (HMENU)(INT_PTR)(ID_INSTALL + i), inst, nullptr);
    g_lang = CreateWindowExW(0, L"BUTTON", T(L"English", L"Български"), WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW,
        (int)(605 * g_scale), (int)(684 * g_scale), (int)(95 * g_scale), (int)(32 * g_scale),
        g_wnd, (HMENU)(INT_PTR)ID_LANG, inst, nullptr);
    refresh();
    ShowWindow(g_wnd, show);
    SetTimer(g_wnd, 1, 33, nullptr);

    // Windows 11 забавя таймерите на програми със скрит прозорец.
    PROCESS_POWER_THROTTLING_STATE power = {1, 0x1 | 0x4, 0};
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &power, sizeof(power));
    g_bridge.start();
    std::thread poll([] {
        while (!g_quit) {
#ifdef DEMO
            dev::Snapshot s = demoState();
#else
            dev::Snapshot s = dev::scan();
            s.vigem = dev::interfacePresent(bridge::kViGEmInterface);
            std::string json;
            s.psMode = config::load(json) && config::getMode(json) == "DS4Windows";
#endif
            { std::lock_guard<std::mutex> l(g_lock); g_next = s; }
            PostMessageW(g_wnd, WM_APP_STATE, 0, 0);
            for (int i = 0; i < 8 && !g_quit; i++) Sleep(100);
        }
    });
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
        if (!IsDialogMessageW(g_wnd, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    poll.join();
    g_bridge.stop();
    g_reader.close();
    ExitProcess(0);     // не чака прекъсната инсталация във фонова нишка
}
