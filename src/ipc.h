// Клиент за споделената памет на DsHidMini (виж driver/IPC.h в проекта DsHidMini).
#pragma once
#include <windows.h>
#include <string.h>

namespace ipc {

enum Command : UINT32 { SetRumble = 4, PairToCurrentHost = 6, DisconnectBluetooth = 7 };

#pragma pack(push, 1)
struct Header { UINT32 type, target, command, index, size; };
struct Message { Header h; LONG status, readStatus; };
struct Report {
    BYTE id, r0, buttons[4], lx, ly, rx, ry, r1[4], pressure[12], r2[4], battery, r3[10];
    USHORT motion[4];
};
struct ReportSlot { UINT32 slot; volatile LONG sequence; Report report; BYTE pad[3]; };
#pragma pack(pop)
static_assert(sizeof(Header) == 20, "layout");
static_assert(sizeof(Report) == 49, "layout");
static_assert(sizeof(ReportSlot) == 60, "layout");

enum class Result { Ok, Unavailable, Busy, Timeout, BadReply };

struct Reply { Result result; LONG status, readStatus; };

inline DWORD granularity() { SYSTEM_INFO i; GetSystemInfo(&i); return i.dwAllocationGranularity; }

// Обектите се отварят само за времето на командата: ако останат отворени,
// драйверът не може да ги създаде наново при следващото свързване.
inline Reply send(Command command, UINT32 slot, DWORD timeoutMs = 5000, const BYTE* data = nullptr, UINT32 size = 0) {
    Reply r = {Result::Unavailable, 0, 0};
    HANDLE mutex = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, L"Global\\DsHidMiniCommandMutex");
    HANDLE request = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, L"Global\\DsHidMiniReadEvent");
    HANDLE done = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE, L"Global\\DsHidMiniWriteEvent");
    HANDLE map = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, L"Global\\DsHidMiniSharedMemory");
    volatile Message* m = map ? (volatile Message*)MapViewOfFile(map, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, granularity()) : nullptr;

    if (mutex && request && done && m && slot >= 1 && slot <= 255) {
        DWORD w = WaitForSingleObject(mutex, 2000);
        if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED) {
            r.result = Result::Busy;
        } else {
            ResetEvent(done);               // остатък от предишна команда с изтекло време
            m->h.type = 2;                  // REQUEST_RESPONSE
            m->h.target = 2;                // DEVICE
            m->h.command = command;
            m->h.index = slot;
            m->h.size = sizeof(Header) + size;
            for (UINT32 i = 0; i < size; i++) ((volatile BYTE*)m)[sizeof(Header) + i] = data[i];
            MemoryBarrier();
            SetEvent(request);
            if (WaitForSingleObject(done, timeoutMs) != WAIT_OBJECT_0) {
                r.result = Result::Timeout;
            } else if (m->h.type == 4 && m->h.target == 3 && m->h.command == command && m->h.index == slot) {
                r.result = Result::Ok;
                r.status = m->status;
                r.readStatus = command == PairToCurrentHost ? m->readStatus : 0;
            } else {
                r.result = Result::BadReply;
            }
            ReleaseMutex(mutex);
        }
    }
    if (m) UnmapViewOfFile((void*)m);
    if (map) CloseHandle(map);
    if (done) CloseHandle(done);
    if (request) CloseHandle(request);
    if (mutex) CloseHandle(mutex);
    return r;
}

inline Reply setRumble(UINT32 slot, BYTE large, BYTE small) {
    BYTE d[2] = {large, small};
    return send(SetRumble, slot, 1000, d, 2);
}

// Чете последното състояние на бутоните без администраторски права.
class InputReader {
    HANDLE map_ = nullptr;
    const BYTE* view_ = nullptr;
public:
    ~InputReader() { close(); }
    void close() {
        if (view_) UnmapViewOfFile(view_);
        if (map_) CloseHandle(map_);
        view_ = nullptr; map_ = nullptr;
    }
    bool read(UINT32 slot, Report& out, LONG* sequence = nullptr) {
        DWORD g = granularity();
        if (slot < 1 || slot * sizeof(ReportSlot) > g) return false;
        if (!view_) {
            map_ = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Global\\DsHidMiniSharedMemory");
            if (map_) view_ = (const BYTE*)MapViewOfFile(map_, FILE_MAP_READ, 0, g, g);
            if (!view_) { close(); return false; }
        }
        auto* s = (const ReportSlot*)(view_ + (slot - 1) * sizeof(ReportSlot));
        for (int i = 0; i < 16; i++) {      // seqlock: нечетен номер = записва се в момента
            LONG a = s->sequence;
            MemoryBarrier();
            if (a & 1) { YieldProcessor(); continue; }
            memcpy(&out, (const void*)&s->report, sizeof(out));
            MemoryBarrier();
            if (sequence) *sequence = a;
            if (a == s->sequence) return s->slot == slot && out.id == 1;
        }
        return false;
    }
};

} // namespace ipc
