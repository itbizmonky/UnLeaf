#pragma once
// UnLeaf - Measurement-only timing trace (CMake option UNLEAF_PERF_TRACE, OFF by default).
//
// With the option OFF (every release build), PERF_ONLY(x) expands to nothing: no code, no data.
// With it ON, the service writes "[PERF]" INFO lines that break down where the time goes:
//   - per new process (ETW_PROCESS_START): ETW event time, callback time, dispatch time, and the
//     time of each step of ApplyOptimization (open, path, registry, enforce incl. the thread walk,
//     job, wait registration, map insert, deferred verification), and when the process-level
//     EcoQoS was cleared
//   - per enforcement outside ApplyOptimization: request type, total time, thread walk time/count,
//     and when the process-level EcoQoS was cleared (before the thread walk)
//   - per deferred verification: step and EcoQoS state (step 0: the re-check of a thread start
//     event that came within the rate limit, kThreadEventRecheckStep)
//   - per scan: snapshot + map, preparation, descendant walk total (of which building an index, if
//     the walk uses one), roots, total
//   - every 60 s: consumer / control thread and process CPU time (and how many consumer threads
//     there have been), Kernel-Process events by id, delivery delay histograms of ProcessStart /
//     ThreadStart, lost events
// Callbacks on the ETW consumer thread only update atomics; lines are written on the control thread.

#ifdef UNLEAF_PERF_TRACE

#include <windows.h>
#include <evntcons.h>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cwchar>
#include <string>
#include "../common/logger.h"

namespace unleaf {
namespace perf {

inline uint64_t NowFt() {
    FILETIME ft; GetSystemTimePreciseAsFileTime(&ft);
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

inline uint64_t QpcUs() {
    static const uint64_t freq = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return static_cast<uint64_t>(f.QuadPart); }();
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return static_cast<uint64_t>(c.QuadPart) * 1000000ULL / freq;
}

inline void Line(const wchar_t* fmt, ...) {
    wchar_t buf[512];
    va_list ap; va_start(ap, fmt); _vsnwprintf_s(buf, _TRUNCATE, fmt, ap); va_end(ap);
    LOG_INFO(std::wstring(L"[PERF] ") + buf);
}

// ---- ETW consumer side (atomics only) ----

constexpr int kDelayBuckets = 6;   // < 1, < 5, < 20, < 100, < 500, >= 500 ms
struct DelayHist {
    std::atomic<uint64_t> bucket[kDelayBuckets]{};
    std::atomic<uint64_t> count{ 0 }, sumUs{ 0 }, maxUs{ 0 };
    void Add(uint64_t us) {
        const uint64_t ms = us / 1000;
        const int b = ms < 1 ? 0 : ms < 5 ? 1 : ms < 20 ? 2 : ms < 100 ? 3 : ms < 500 ? 4 : 5;
        bucket[b].fetch_add(1, std::memory_order_relaxed);
        count.fetch_add(1, std::memory_order_relaxed);
        sumUs.fetch_add(us, std::memory_order_relaxed);
        uint64_t m = maxUs.load(std::memory_order_relaxed);
        while (us > m && !maxUs.compare_exchange_weak(m, us, std::memory_order_relaxed)) {}
    }
};

struct EtwStats {
    std::atomic<uint64_t> byId[33]{};   // Kernel-Process events by id; [32] = id >= 32
    DelayHist processStart, threadStart;
    // The consumer thread: how many have started (high 32 bits; an ETW restart starts a new one) and
    // the id of the one running (low 32 bits, 0 while none runs). One value, read in one go.
    std::atomic<uint64_t> consumer{ 0 };
};
inline EtwStats& Etw() { static EtwStats s; return s; }

// For the whole life of a consumer thread (ProcessMonitor::ConsumerThread).
struct ConsumerScope {
    ConsumerScope() {
        std::atomic<uint64_t>& c = Etw().consumer;
        uint64_t v = c.load();
        uint64_t n;
        do { n = (((v >> 32) + 1) << 32) | GetCurrentThreadId(); } while (!c.compare_exchange_weak(v, n));
        mine_ = n;
    }
    ~ConsumerScope() {
        uint64_t expected = mine_;
        Etw().consumer.compare_exchange_strong(expected, mine_ & 0xFFFFFFFF00000000ULL);   // no thread now
    }
    ConsumerScope(const ConsumerScope&) = delete;
    ConsumerScope& operator=(const ConsumerScope&) = delete;
    uint64_t mine_ = 0;
};

// The last event's times, handed to an EnforcementRequest built inside the same callback.
inline thread_local uint64_t tl_eventFt = 0;
inline thread_local uint64_t tl_recvFt = 0;

// Every event callback, first thing. The TimeStamp is FILETIME (the consumer does not ask for raw
// timestamps), so "receipt - occurrence" is the delivery delay.
inline void OnEtwEvent(PEVENT_RECORD e) {
    static const GUID kKernelProcess = { 0x22FB2CD6, 0x0E7B, 0x422B, { 0xA0, 0xC7, 0x2F, 0xAD, 0x1F, 0xD0, 0xE7, 0x16 } };
    EtwStats& s = Etw();
    if (!IsEqualGUID(e->EventHeader.ProviderId, kKernelProcess)) return;
    const USHORT id = e->EventHeader.EventDescriptor.Id;
    s.byId[id < 32 ? id : 32].fetch_add(1, std::memory_order_relaxed);
    const uint64_t occur = static_cast<uint64_t>(e->EventHeader.TimeStamp.QuadPart);
    const uint64_t recv = NowFt();
    tl_eventFt = occur;
    tl_recvFt = recv;
    const uint64_t delayUs = recv > occur ? (recv - occur) / 10 : 0;
    if (id == 1) s.processStart.Add(delayUs);
    if (id == 3) s.threadStart.Add(delayUs);
}

// ---- control thread side ----

inline thread_local int tl_reqType = -1;   // the EnforcementRequestType being dispatched, -1 outside

struct ReqTypeScope {
    explicit ReqTypeScope(int t) { tl_reqType = t; }
    ~ReqTypeScope() { tl_reqType = -1; }
};

enum Stage { kOpen, kPath, kRegistry, kEnforce, kJob, kWait, kMap, kDeferred, kStageCount };

struct Track {
    bool active = false;
    DWORD pid = 0;
    uint64_t eventFt = 0, recvFt = 0, dispatchFt = 0;
    uint64_t lastUs = 0, startUs = 0;
    uint64_t stageUs[kStageCount]{};
    uint64_t walkUs = 0;
    int walkThreads = 0;
    uint64_t clearedFt = 0;   // when its enforcement cleared the process-level EcoQoS (0: not cleared)
};
inline thread_local Track tl_track;

// One new process (ETW_PROCESS_START), from the dispatch to the end of ApplyOptimization.
inline void TrackBegin(DWORD pid, uint64_t eventFt, uint64_t recvFt) {
    tl_track = Track{};
    tl_track.active = true; tl_track.pid = pid; tl_track.eventFt = eventFt; tl_track.recvFt = recvFt;
    tl_track.dispatchFt = NowFt();
    tl_track.startUs = tl_track.lastUs = QpcUs();
}

inline void Mark(Stage s) {
    if (!tl_track.active) return;
    const uint64_t now = QpcUs();
    tl_track.stageUs[s] += now - tl_track.lastUs;
    tl_track.lastUs = now;
}

inline void TrackEnd() {
    if (!tl_track.active) return;
    const Track& t = tl_track;
    const uint64_t doneFt = NowFt();
    auto ms = [](uint64_t a, uint64_t b) { return (a > b) ? static_cast<double>(a - b) / 1e4 : 0.0; };
    Line(L"track pid=%lu evt=%llu deliver=%.1fms queue=%.1fms open=%lluus path=%lluus reg=%lluus enf=%lluus(walk=%lluus thr=%d) job=%lluus wait=%lluus map=%lluus defer=%lluus total=%lluus clr=%llu done=%llu",
         t.pid, t.eventFt, ms(t.recvFt, t.eventFt), ms(t.dispatchFt, t.recvFt), t.stageUs[kOpen], t.stageUs[kPath], t.stageUs[kRegistry],
         t.stageUs[kEnforce], t.walkUs, t.walkThreads, t.stageUs[kJob], t.stageUs[kWait], t.stageUs[kMap], t.stageUs[kDeferred],
         QpcUs() - t.startUs, t.clearedFt, doneFt);
    tl_track.active = false;
}

struct Enforce { uint64_t startUs = 0, walkStartUs = 0, walkUs = 0, clearedFt = 0; int threads = 0; };
inline thread_local Enforce tl_enforce;

inline void EnforceBegin() { tl_enforce = Enforce{}; tl_enforce.startUs = QpcUs(); }
inline void ProcessCleared(bool ok) { if (ok) tl_enforce.clearedFt = NowFt(); }
inline void WalkBegin() { tl_enforce.walkStartUs = QpcUs(); }
inline void WalkEnd(int threads) { tl_enforce.walkUs = QpcUs() - tl_enforce.walkStartUs; tl_enforce.threads = threads; }

// Inside ApplyOptimization the numbers go into the track line; otherwise one line per enforcement.
inline void EnforceEnd(DWORD pid, bool ok) {
    if (tl_track.active) {
        tl_track.walkUs += tl_enforce.walkUs; tl_track.walkThreads = tl_enforce.threads;
        tl_track.clearedFt = tl_enforce.clearedFt;
        return;
    }
    Line(L"enf pid=%lu type=%d at=%llu clr=%llu total=%lluus walk=%lluus thr=%d ok=%d", pid, tl_reqType, NowFt(),
         tl_enforce.clearedFt, QpcUs() - tl_enforce.startUs, tl_enforce.walkUs, tl_enforce.threads, ok ? 1 : 0);
}

inline void Verify(DWORD pid, int step, bool ecoQoSOn) {
    Line(L"verify pid=%lu step=%d at=%llu eco=%d", pid, step, NowFt(), ecoQoSOn ? 1 : 0);
}

enum ScanStage { kScanSnapshot, kScanPrep, kScanStageCount };
struct Scan {
    bool active = false;
    const wchar_t* kind = L"";
    uint64_t startUs = 0, lastUs = 0, descStartUs = 0, descUs = 0, indexStartUs = 0, indexUs = 0;
    uint64_t stageUs[kScanStageCount]{};
    int roots = 0;
};
inline thread_local Scan tl_scan;

inline void ScanBegin(const wchar_t* kind) {
    tl_scan = Scan{};
    tl_scan.active = true; tl_scan.kind = kind;
    tl_scan.startUs = tl_scan.lastUs = QpcUs();
}
inline void ScanMark(ScanStage s) {
    if (!tl_scan.active) return;
    const uint64_t now = QpcUs();
    tl_scan.stageUs[s] += now - tl_scan.lastUs;
    tl_scan.lastUs = now;
}
inline void DescBegin() { tl_scan.descStartUs = QpcUs(); }
inline void DescEnd() { tl_scan.descUs += QpcUs() - tl_scan.descStartUs; ++tl_scan.roots; }
// Building an index for the descendant walk, if it has one (part of desc).
inline void IndexBegin() { tl_scan.indexStartUs = QpcUs(); }
inline void IndexEnd() { tl_scan.indexUs += QpcUs() - tl_scan.indexStartUs; }
inline void ScanEnd(size_t processes) {
    if (!tl_scan.active) return;
    Line(L"scan kind=%s at=%llu snap=%lluus prep=%lluus desc=%lluus index=%lluus roots=%d total=%lluus procs=%zu", tl_scan.kind, NowFt(),
         tl_scan.stageUs[kScanSnapshot], tl_scan.stageUs[kScanPrep], tl_scan.descUs, tl_scan.indexUs, tl_scan.roots,
         QpcUs() - tl_scan.startUs, processes);
    tl_scan.active = false;
}

inline double ThreadCpuMs(HANDLE h) {
    FILETIME c{}, x{}, k{}, u{};
    if (!GetThreadTimes(h, &c, &x, &k, &u)) return -1;
    auto v = [](const FILETIME& f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
    return static_cast<double>(v(k) + v(u)) / 1e4;
}

// Every 60 s on the control thread (cumulative CPU; per-interval event counts and delays).
inline void Periodic(ULONGLONG nowMs, uint32_t lostTotal) {
    static ULONGLONG last = 0;
    if (last != 0 && nowMs - last < 60000) return;
    last = nowMs;
    EtwStats& s = Etw();
    double consumerMs = -1;   // -1: no consumer running, or it changed while being opened
    const uint64_t consumer = s.consumer.load();
    if (const DWORD tid = static_cast<DWORD>(consumer & 0xFFFFFFFFULL)) {
        if (HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, tid)) {
            // Unchanged after the open: the thread had not ended (it clears the value first), so the
            // handle is that consumer, not a thread that reused its id
            if (s.consumer.load() == consumer) consumerMs = ThreadCpuMs(h);
            CloseHandle(h);
        }
    }
    const double controlMs = ThreadCpuMs(GetCurrentThread());
    FILETIME c{}, x{}, k{}, u{};
    double processMs = -1;
    if (GetProcessTimes(GetCurrentProcess(), &c, &x, &k, &u)) {
        auto v = [](const FILETIME& f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
        processMs = static_cast<double>(v(k) + v(u)) / 1e4;
    }
    // consumer is the CPU time of the running consumer thread: it starts again from 0 when consumers grows
    Line(L"cpu consumer=%.0fms consumers=%u control=%.0fms process=%.0fms lost=%u", consumerMs,
         static_cast<uint32_t>(consumer >> 32), controlMs, processMs, lostTotal);
    std::wstring ids = L"etw ids";
    for (int i = 0; i <= 32; ++i) {
        const uint64_t n = s.byId[i].exchange(0, std::memory_order_relaxed);
        if (n == 0) continue;
        wchar_t b[40];
        if (i < 32) swprintf_s(b, L" %d=%llu", i, n);
        else        swprintf_s(b, L" other=%llu", n);
        ids += b;
    }
    Line(L"%s", ids.c_str());
    auto hist = [](const wchar_t* name, DelayHist& h) {
        uint64_t b[kDelayBuckets];
        for (int i = 0; i < kDelayBuckets; ++i) b[i] = h.bucket[i].exchange(0, std::memory_order_relaxed);
        const uint64_t n = h.count.exchange(0, std::memory_order_relaxed);
        const uint64_t sum = h.sumUs.exchange(0, std::memory_order_relaxed);
        const uint64_t mx = h.maxUs.exchange(0, std::memory_order_relaxed);
        Line(L"deliver %s n=%llu <1ms=%llu <5ms=%llu <20ms=%llu <100ms=%llu <500ms=%llu >=500ms=%llu mean=%.1fms max=%.1fms", name, n,
             b[0], b[1], b[2], b[3], b[4], b[5], n ? static_cast<double>(sum) / static_cast<double>(n) / 1000.0 : 0.0,
             static_cast<double>(mx) / 1000.0);
    };
    hist(L"ProcessStart", s.processStart);
    hist(L"ThreadStart", s.threadStart);
}

} // namespace perf
} // namespace unleaf

#define PERF_ONLY(x) x

#else

#define PERF_ONLY(x)

#endif
