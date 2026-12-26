// Подава бутоните на PS3 контролера към виртуален DualShock 4 (драйвер ViGEmBus).
#pragma once
#include "ipc.h"
#include <ViGEm/Client.h>
#include <atomic>
#include <mutex>
#include <set>
#include <thread>

namespace bridge {

static const GUID kViGEmInterface = {0x96E42B22, 0xF5E9, 0x42F8, {0xB0, 0x43, 0xED, 0x0F, 0x93, 0x2F, 0x01, 0x4F}};

inline void axis(BYTE x, BYTE y, BYTE& ox, BYTE& oy) {
    int dx = x - 128, dy = y - 128;
    bool rest = dx * dx + dy * dy < 8 * 8;      // леко отклонение на стика в покой
    ox = rest ? 128 : x;
    oy = rest ? 128 : y;
}

inline DS4_REPORT convert(const ipc::Report& r) {
    DS4_REPORT o;
    DS4_REPORT_INIT(&o);
    axis(r.lx, r.ly, o.bThumbLX, o.bThumbLY);
    axis(r.rx, r.ry, o.bThumbRX, o.bThumbRY);
    BYTE a = r.buttons[0], b = r.buttons[1];
    bool ps = r.buttons[2] & 1, up = a & 0x10, right = a & 0x20, down = a & 0x40, left = a & 0x80;
    if (up && down) up = down = false;
    if (left && right) left = right = false;
    DS4_SET_DPAD(&o, up ? (right ? DS4_BUTTON_DPAD_NORTHEAST : left ? DS4_BUTTON_DPAD_NORTHWEST : DS4_BUTTON_DPAD_NORTH)
                 : down ? (right ? DS4_BUTTON_DPAD_SOUTHEAST : left ? DS4_BUTTON_DPAD_SOUTHWEST : DS4_BUTTON_DPAD_SOUTH)
                 : right ? DS4_BUTTON_DPAD_EAST : left ? DS4_BUTTON_DPAD_WEST : DS4_BUTTON_DPAD_NONE);
    USHORT w = 0;
    if (a & 0x02) w |= DS4_BUTTON_THUMB_LEFT;
    if (a & 0x04) w |= DS4_BUTTON_THUMB_RIGHT;
    if (a & 0x08) w |= DS4_BUTTON_OPTIONS;
    if (b & 0x01) w |= DS4_BUTTON_TRIGGER_LEFT;
    if (b & 0x02) w |= DS4_BUTTON_TRIGGER_RIGHT;
    if (b & 0x04) w |= DS4_BUTTON_SHOULDER_LEFT;
    if (b & 0x08) w |= DS4_BUTTON_SHOULDER_RIGHT;
    if (b & 0x10) w |= DS4_BUTTON_TRIANGLE;
    if (b & 0x20) w |= DS4_BUTTON_CIRCLE;
    if (b & 0x40) w |= DS4_BUTTON_CROSS;
    if (b & 0x80) w |= DS4_BUTTON_SQUARE;
    // PS3 контролерът няма тъчпад: SELECT е натискане на тъчпада, а PS + SELECT е SHARE.
    if (a & 0x01) { if (ps) w |= DS4_BUTTON_SHARE; else o.bSpecial |= DS4_SPECIAL_BUTTON_TOUCHPAD; }
    if (ps) o.bSpecial |= DS4_SPECIAL_BUTTON_PS;
    o.wButtons |= w;
    o.bTriggerL = (b & 0x01) && !r.pressure[4] ? 255 : r.pressure[4];
    o.bTriggerR = (b & 0x02) && !r.pressure[5] ? 255 : r.pressure[5];
    return o;
}

// Изходен репорт на DS4: [0]=5, [1]=флагове (1 = мотори), [4]=малък, [5]=голям мотор.
inline bool rumbleFrom(const UCHAR* b, BYTE& large, BYTE& small) {
    if (b[0] != 5 || !(b[1] & 1)) return false;
    small = b[4]; large = b[5];
    return true;
}

class Bridge {
    static const int kMax = 4;
    struct Pad { UINT32 slot = 0; PVIGEM_TARGET target = nullptr; LONG sequence = 0; ULONGLONG changed = 0; bool idle = false; };

    std::mutex lock_;
    std::set<UINT32> wanted_;
    std::atomic<unsigned> generation_{0};
    std::atomic<bool> stop_{false};
    std::atomic<int> active_{0};
    std::atomic<int> rumble_[kMax + 1];         // (слот << 16) | голям << 8 | малък
    std::thread worker_, motors_;
    HANDLE wake_ = nullptr;

    void motors() {
        int sent[kMax] = {};
        for (;;) {
            WaitForSingleObject(wake_, 1000);
            for (int i = 0; i < kMax; i++) {
                int v = rumble_[i];
                if (v == sent[i]) continue;
                sent[i] = v;
                if (v >> 16) ipc::setRumble(v >> 16, (BYTE)(v >> 8), (BYTE)v);
            }
            if (stop_) return;
        }
    }

    void work() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        // Точен таймер: Sleep() е около 15 ms, когато прозорецът е скрит.
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x00000002 /*HIGH_RESOLUTION*/, TIMER_ALL_ACCESS);
        PVIGEM_CLIENT client = nullptr;
        Pad pads[kMax];
        ipc::InputReader reader;
        unsigned seen = ~0u;
        ULONGLONG retry = 0;

        auto drop = [&](int i) {
            Pad& p = pads[i];
            if (p.target) {
                rumble_[i] = (int)(p.slot << 16);
                SetEvent(wake_);
                vigem_target_remove(client, p.target);
                vigem_target_free(p.target);
                active_--;
            }
            p = Pad();
        };

        while (!stop_) {
            unsigned gen = generation_;
            ULONGLONG now = GetTickCount64();
            if (gen != seen || (retry && now >= retry)) {
                bool changed = gen != seen;
                seen = gen; retry = 0;
                std::set<UINT32> want;
                { std::lock_guard<std::mutex> l(lock_); want = wanted_; }
                if (changed) reader.close();
                for (int i = 0; i < kMax; i++) {
                    if (pads[i].slot && !want.count(pads[i].slot)) drop(i);
                    want.erase(pads[i].slot);
                }
                if (!want.empty() && !client) {
                    client = vigem_alloc();
                    if (client && !VIGEM_SUCCESS(vigem_connect(client))) { vigem_free(client); client = nullptr; }
                }
                for (UINT32 slot : want) {
                    int i = 0;
                    while (i < kMax && pads[i].slot) i++;
                    if (i == kMax) break;
                    PVIGEM_TARGET t = client ? vigem_target_ds4_alloc() : nullptr;
                    if (t && VIGEM_SUCCESS(vigem_target_add(client, t))) {
                        pads[i].slot = slot; pads[i].target = t; pads[i].changed = now;
                        active_++;
                    } else {
                        if (t) vigem_target_free(t);
                        retry = GetTickCount64() + 3000;
                    }
                }
            }
            bool any = false;
            for (int i = 0; i < kMax; i++) {
                Pad& p = pads[i];
                if (!p.target) continue;
                any = true;
                ipc::Report r;
                LONG sequence = 0;
                if (reader.read(p.slot, r, &sequence) && sequence != p.sequence) {
                    p.sequence = sequence; p.changed = now; p.idle = false;
                    vigem_target_ds4_update(client, p.target, convert(r));
                } else if (!p.idle && now - p.changed > 300) {      // връзката замлъкна: пусни всички бутони
                    DS4_REPORT none;
                    DS4_REPORT_INIT(&none);
                    vigem_target_ds4_update(client, p.target, none);
                    p.idle = true;
                    reader.close();
                }
                DS4_OUTPUT_BUFFER out;
                BYTE large, small;
                if (VIGEM_SUCCESS(vigem_target_ds4_await_output_report_timeout(client, p.target, 0, &out)) &&
                    rumbleFrom(out.Buffer, large, small)) {
                    int v = (int)(p.slot << 16) | large << 8 | small;
                    if (rumble_[i].exchange(v) != v) SetEvent(wake_);
                }
            }
            LARGE_INTEGER due;
            due.QuadPart = -(any ? 30000 : 1000000);    // 3 ms при игра, 100 ms в покой
            if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, 200);
            else Sleep(any ? 1 : 100);
        }
        for (int i = 0; i < kMax; i++) drop(i);
        if (client) { vigem_disconnect(client); vigem_free(client); }
        if (timer) CloseHandle(timer);
        SetEvent(wake_);
    }

public:
    void start() {
        for (auto& r : rumble_) r = 0;
        wake_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        worker_ = std::thread([this] { work(); });
        motors_ = std::thread([this] { motors(); });
    }
    void stop() {
        stop_ = true;
        if (worker_.joinable()) worker_.join();
        SetEvent(wake_);
        if (motors_.joinable()) motors_.join();
    }
    // Извиква се при всяка промяна в списъка с контролери.
    void set(const std::set<UINT32>& slots) {
        { std::lock_guard<std::mutex> l(lock_); wanted_ = slots; }
        generation_++;
    }
    int active() const { return active_; }
};

} // namespace bridge
