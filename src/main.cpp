// PS3 Connect - сдвояване на DualShock 3 / SIXAXIS по USB и безжична връзка през Bluetooth.
#include "device.h"
#include "ipc.h"
#include "install.h"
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

enum { ID_INSTALL = 101, ID_PAIR, ID_DISCONNECT };
enum { WM_APP_STATE = WM_APP + 1, WM_APP_LOG, WM_APP_IDLE };
static const int W = 720, H = 634;

static HWND g_wnd, g_btn[3];
static double g_scale = 1;
static std::mutex g_lock;
static dev::Snapshot g_next;            // пази се от g_lock
static dev::Snapshot g_state;           // само UI нишката
static std::wstring g_log = L"Проверка на системата…";
static std::atomic<bool> g_busy{false}, g_quit{false};
static bool g_restart = false;          // току-що са инсталирани драйвери
static ipc::InputReader g_reader;
static ipc::Report g_report;
static bool g_haveReport = false;

static const Color BG(255, 18, 20, 27), CARD(255, 29, 32, 42), LINE(255, 52, 57, 73), FG(255, 236, 238, 244),
    DIM(255, 155, 162, 180), BLUE(255, 74, 134, 255), GREEN(255, 62, 201, 128), AMBER(255, 243, 178, 62);

static void log(const std::wstring& s) { PostMessageW(g_wnd, WM_APP_LOG, 0, (LPARAM) new std::wstring(s)); }

// ---------------------------------------------------------------- действия

static std::wstring hex(LONG v) { wchar_t b[16]; swprintf(b, 16, L"0x%08X", (unsigned)v); return b; }

static std::wstring describe(ipc::Reply r) {
    switch (r.result) {
        case ipc::Result::Unavailable: return L"драйверът не отговаря. Извади и включи кабела; ако не помогне, рестартирай компютъра.";
        case ipc::Result::Busy:        return L"друга програма управлява контролера. Затвори DsHidMini ControlApp.";
        case ipc::Result::Timeout:     return L"контролерът не отговори навреме. Извади и включи кабела.";
        case ipc::Result::BadReply:    return L"неочакван отговор от драйвера. Обнови DsHidMini.";
        default: break;
    }
    LONG s = r.status < 0 ? r.status : r.readStatus;
    if (s == (LONG)0x8000001A) return L"няма включен Bluetooth адаптер.";
    if (s == (LONG)0xC00000BB) return L"този контролер не поддържа сдвояване (вероятно е копие или адаптер).";
    return L"грешка " + hex(s) + L".";
}

static void pairAll(dev::Snapshot s) {
    std::wstring msg;
    for (auto& c : s.controllers) {
        if (c.wireless) continue;
        ipc::Reply r = ipc::send(ipc::PairToCurrentHost, c.slot);
        bool ok = r.result == ipc::Result::Ok && r.status >= 0 && r.readStatus >= 0;
        msg = ok ? L"Готово: контролерът е сдвоен с този компютър. Извади кабела и натисни бутона PS."
                 : L"Сдвояването не успя: " + describe(r);
        if (!ok) break;
    }
    log(msg.empty() ? L"Няма контролер, свързан с кабел." : msg);
}

static void disconnectAll(dev::Snapshot s) {
    for (auto& c : s.controllers) {
        if (!c.wireless) continue;
        ipc::Reply r = ipc::send(ipc::DisconnectBluetooth, c.slot);
        if (r.result != ipc::Result::Ok || r.status < 0) { log(L"Прекъсването не успя: " + describe(r)); return; }
    }
    log(L"Безжичната връзка е прекъсната. Натисни PS, за да се свържеш отново.");
}

static bool installOne(const wchar_t* repo) {
    std::wstring name = repo;
    std::string repoA(name.begin(), name.end());
    log(L"Търся последната версия на " + name + L"…");

    std::string json;
    std::string url;
    if (install::get(L"https://api.github.com/repos/nefarius/" + name + L"/releases?per_page=20",
                     [&](const char* p, DWORD n, ULONGLONG) { json.append(p, n); return json.size() < 16u << 20; }))
        url = install::pickMsi(json, repoA);
    if (url.empty()) {
        log(L"Не можах да намеря инсталатора на " + name + L". Изтегли .msi файла от отворената страница.");
        ShellExecuteW(g_wnd, L"open", (L"https://github.com/nefarius/" + name + L"/releases").c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return false;
    }

    wchar_t dir[MAX_PATH + 1], unique[64];
    GetTempPathW(MAX_PATH, dir);
    swprintf(unique, 64, L"PS3Connect-%lu-%llu-", GetCurrentProcessId(), (unsigned long long)GetTickCount64());
    std::wstring file = std::wstring(dir) + unique + name + L".msi";
    HANDLE f = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) { log(L"Не мога да запиша във временната папка."); return false; }
    ULONGLONG got = 0;
    int shown = -1;
    bool ok = install::get(std::wstring(url.begin(), url.end()), [&](const char* p, DWORD n, ULONGLONG total) {
        DWORD w = 0;
        if (!WriteFile(f, p, n, &w, nullptr) || w != n) return false;
        got += n;
        int pct = total ? (int)(got * 100 / total) : 0;
        if (pct != shown) { shown = pct; log(L"Изтеглям " + name + L"… " + std::to_wstring(pct) + L"%"); }
        return !g_quit;
    });
    CloseHandle(f);

    bool installed = false;
    if (!ok) {
        log(L"Изтеглянето на " + name + L" прекъсна. Провери интернет връзката и опитай пак.");
    } else {
        log(L"Проверявам цифровия подпис на " + name + L"…");
        std::wstring signer = install::verifiedSigner(file);
        if (signer.empty()) {
            log(L"Спрях инсталацията: " + name + L" няма валиден цифров подпис.");
        } else if (MessageBoxW(g_wnd, (L"Изтеглен е официалният инсталатор на " + name + L".\n\nЦифров подпис: " + signer +
                       L"\n\nДа го стартирам ли? Windows ще поиска администраторски права.").c_str(),
                       L"Инсталиране на драйвер", MB_YESNO | MB_ICONQUESTION) != IDYES) {
            log(L"Инсталацията е отказана.");
        } else {
            log(L"Следвай стъпките в инсталатора на " + name + L"…");
            DWORD code = install::runMsi(g_wnd, file);
            installed = code == 0 || code == ERROR_SUCCESS_REBOOT_REQUIRED || code == ERROR_SUCCESS_REBOOT_INITIATED;
            if (!installed)
                log(code == ERROR_INSTALL_USEREXIT ? L"Инсталацията на " + name + L" е отказана."
                                                   : L"Инсталаторът на " + name + L" завърши с грешка " + std::to_wstring(code) + L".");
        }
    }
    DeleteFileW(file.c_str());
    return installed;
}

static void installDrivers(dev::Snapshot s) {
    if (!s.bthps3 && !installOne(L"BthPS3")) return;
    if (!s.dshidmini && !installOne(L"DsHidMini")) return;
    PostMessageW(g_wnd, WM_APP_IDLE, 1, 0);
    log(L"Драйверите са инсталирани. Рестартирай компютъра, преди да продължиш.");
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
        case 1: return L"почти празна"; case 2: return L"ниска"; case 3: return L"средна"; case 4: return L"висока";
        case 5: return L"пълна"; case 0xEE: return L"зарежда се"; case 0xEF: return L"заредена"; default: return L"неизвестна";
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
    text(g, L"Тест на бутоните", 38, y + 12, 200, 20, 13, FG, true);
    text(g, g_haveReport ? L"Натискай бутоните и движи стиковете" : L"Активира се при свързан контролер",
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

static void paint(Graphics& g) {
    const auto& s = g_state;
    const dev::Controller* usb = s.find(false); const dev::Controller* bt = s.find(true);
    bool drivers = s.bthps3 && s.dshidmini;
    bool paired = usb && s.paired(*usb);

    text(g, L"PS3 Connect", 20, 14, 400, 34, 24, FG, true);
    text(g, L"Контролер за PlayStation 3 – от кабел към безжична връзка", 21, 47, 480, 20, 13, DIM);
    std::wstring radio = s.radio ? L"Bluetooth: включен" : L"Bluetooth: няма или е изключен";
    text(g, radio, 430, 18, 270, 20, 13, s.radio ? GREEN : AMBER, true, StringAlignmentFar);
    if (s.radio) text(g, dev::formatAddress(s.radioAddress), 430, 38, 270, 20, 12, DIM, false, StringAlignmentFar);

    std::wstring t = L"Липсва: ";
    if (!s.bthps3) t += L"BthPS3 (Bluetooth)";
    if (!s.bthps3 && !s.dshidmini) t += L", ";
    if (!s.dshidmini) t += L"DsHidMini (контролер)";
    card(g, 1, 78, drivers ? Done : Now, L"Драйвери",
         !drivers ? t + L". Изтеглят се от официалните страници в GitHub."
         : g_restart ? L"Инсталирани. Рестартирай компютъра, преди да продължиш." : L"BthPS3 и DsHidMini са инсталирани.");

    if (usb) t = (paired ? L"Сдвоен с този компютър. Адрес: " : L"Свързан, но още не е сдвоен с този компютър. Адрес: ") +
                 (usb->address.empty() ? L"неизвестен" : usb->address);
    else if (s.rawUsb && drivers) t = L"Открит е контролер, но драйверът още не го управлява. Извади и включи кабела.";
    else if (s.rawUsb) t = L"Открит е контролер. Първо инсталирай драйверите.";
    else if (bt) t = L"Кабелът вече не е нужен.";
    else t = L"Свържи контролера с USB кабел, който пренася данни.";
    card(g, 2, 180, paired || (bt && !usb) ? Done : drivers || s.rawUsb ? Now : Wait, L"Свързване с кабел", t);

    if (bt) t = L"Свързан безжично. Батерия: " + std::wstring(battery(bt->battery)) + L". Адрес: " + (bt->address.empty() ? L"неизвестен" : bt->address);
    else if (!s.radio) t = L"Включи Bluetooth в Windows или постави Bluetooth адаптер.";
    else if (usb) t = paired ? L"Сега извади кабела и натисни бутона PS." : L"Първо сдвои контролера.";
    else t = L"Ако контролерът вече е сдвоен, натисни бутона PS и изчакай няколко секунди.";
    card(g, 3, 282, bt ? Done : paired ? Now : Wait, L"Безжична връзка", t);

    tester(g, 384);
    text(g, g_log, 20, 582, 680, 40, 13, FG);
}

static void drawButton(const DRAWITEMSTRUCT* d) {
    Bitmap bmp(d->rcItem.right, d->rcItem.bottom);
    {
        Graphics g(&bmp);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.Clear(CARD);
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

static void setButton(HWND b, const wchar_t* label, bool enabled) {
    wchar_t old[64]; GetWindowTextW(b, old, 64);
    if (wcscmp(old, label)) SetWindowTextW(b, label);
    if ((bool)IsWindowEnabled(b) != enabled) EnableWindow(b, enabled);
}
static void refresh() {
    const auto& s = g_state;
    const dev::Controller* usb = s.find(false);
    bool drivers = s.bthps3 && s.dshidmini, idle = !g_busy;
    setButton(g_btn[0], drivers ? L"Инсталирани" : L"Инсталирай", idle && !drivers);
    setButton(g_btn[1], usb && s.paired(*usb) ? L"Сдвои отново" : L"Сдвои", idle && usb && usb->slot && s.radio);
    setButton(g_btn[2], L"Прекъсни", idle && s.find(true) && s.find(true)->slot);
    InvalidateRect(g_wnd, nullptr, FALSE);
}

static std::string signature(const dev::Snapshot& s) {
    std::string r;
    for (auto& c : s.controllers) r += std::string(c.instanceId.begin(), c.instanceId.end()) + "#" + std::to_string(c.slot) + ";";
    return r;
}

static void onState() {
    dev::Snapshot n;
    { std::lock_guard<std::mutex> l(g_lock); n = g_next; }
    bool hadBt = g_state.find(true), first = g_log == L"Проверка на системата…";
    // При промяна пускаме споделената памет, за да може драйверът да я създаде наново.
    if (signature(n) != signature(g_state)) { g_reader.close(); g_haveReport = false; }
    g_state = n;
    if (!g_busy) {
        if (n.find(true) && !hadBt) g_log = L"Контролерът е свързан безжично и е готов за игра.";
        else if (!n.find(true) && hadBt && !n.find(false)) g_log = L"Безжичната връзка прекъсна. Натисни PS, за да се свържеш отново.";
        else if (first) g_log = n.bthps3 && n.dshidmini ? L"Готов." : L"Започни с инсталиране на драйверите (еднократно).";
    }
    refresh();
}

static void onTimer() {
    const dev::Controller* c = g_state.find(true);
    if (!c) c = g_state.find(false);
    ipc::Report r;
    bool have = c && c->slot && g_reader.read(c->slot, r);
    if (!have && g_haveReport) g_reader.close();
    if (have != g_haveReport || (have && memcmp(&r, &g_report, 10))) {   // само бутони и стикове, без сензорите
        g_haveReport = have;
        if (have) g_report = r;
        RECT a = {0, (LONG)(384 * g_scale), (LONG)(W * g_scale), (LONG)(574 * g_scale)};
        InvalidateRect(g_wnd, &a, FALSE);
    }
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_COMMAND:
        if (HIWORD(w) != BN_CLICKED) break;
        if (LOWORD(w) == ID_INSTALL) run(installDrivers);
        if (LOWORD(w) == ID_PAIR) run(pairAll);
        if (LOWORD(w) == ID_DISCONNECT) run(disconnectAll);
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
        if (g_busy && MessageBoxW(h, L"Операцията още не е приключила. Да затворя ли програмата?", L"PS3 Connect",
                                  MB_YESNO | MB_ICONWARNING) != IDYES) return 0;
        break;
    case WM_DESTROY: g_quit = true; PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\PS3ConnectSingleInstance");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (HWND other = FindWindowW(L"PS3Connect", nullptr)) { ShowWindow(other, SW_RESTORE); SetForegroundWindow(other); }
        return 0;
    }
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
    for (int i = 0; i < 3; i++)
        g_btn[i] = CreateWindowExW(0, L"BUTTON", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED | BS_OWNERDRAW,
            (int)(516 * g_scale), (int)((78 + 102 * i + 28) * g_scale), (int)(166 * g_scale), (int)(36 * g_scale),
            g_wnd, (HMENU)(INT_PTR)(ID_INSTALL + i), inst, nullptr);
    refresh();
    ShowWindow(g_wnd, show);
    SetTimer(g_wnd, 1, 33, nullptr);

    std::thread poll([] {
        while (!g_quit) {
#ifdef DEMO
            dev::Snapshot s = demoState();
#else
            dev::Snapshot s = dev::scan();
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
    g_reader.close();
    ExitProcess(0);     // не чака прекъсната инсталация във фонова нишка
}
