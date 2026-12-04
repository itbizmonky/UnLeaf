// engine_logic.cpp — Pure C++ decision logic for UnLeaf Engine
// NO Windows headers. NO Win32 APIs.

#include "engine_logic.h"
#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace engine_logic {

bool IsTargetProcess(const std::wstring& processNameLower,
                     const std::set<std::wstring>& targetNames) {
    return targetNames.count(processNameLower) > 0;
}

bool IsTargetByPath(const std::wstring& fullPathLower,
                    const std::set<std::wstring>& targetPaths,
                    const std::set<std::wstring>& targetNames) {
    // Priority 1: exact full-path match
    if (targetPaths.count(fullPathLower) > 0) return true;

    // Priority 2: filename fallback (for name-only targets like "chrome.exe")
    if (!targetNames.empty()) {
        size_t pos = fullPathLower.find_last_of(L"\\/");
        std::wstring fileName = (pos != std::wstring::npos)
            ? fullPathLower.substr(pos + 1)
            : fullPathLower;
        if (targetNames.count(fileName) > 0) return true;
    }

    return false;
}

bool IsCacheValid(bool cached, uint64_t now,
                  uint64_t cacheTime, uint64_t cacheDuration) {
    return cached && (now - cacheTime < cacheDuration);
}

bool ShouldExitPersistent(uint64_t timeSinceLastViolation,
                           uint64_t cleanThreshold) {
    return timeSinceLastViolation >= cleanThreshold;
}

ProcessPhase NextPhaseOnViolation(uint32_t violationCount,
                                  const EnginePolicy& policy) noexcept {
    return (violationCount >= policy.violationThreshold)
        ? ProcessPhase::PERSISTENT
        : ProcessPhase::AGGRESSIVE;
}

uint32_t DeferredVerifyDelayMs(uint8_t step,
                               const EnginePolicy& policy) noexcept {
    switch (step) {
        case 1: return policy.verifyDelay1Ms;
        case 2:
            return (policy.verifyDelay2Ms > policy.verifyDelay1Ms)
                ? policy.verifyDelay2Ms - policy.verifyDelay1Ms
                : 0;
        case 3:
            return (policy.verifyDelayFinalMs > policy.verifyDelay2Ms)
                ? policy.verifyDelayFinalMs - policy.verifyDelay2Ms
                : 0;
        default:
            // invalid step or misconfigured policy
            return 0;
    }
}

uint32_t FirstTrackingVerifyDelayMs(uint8_t step, const EnginePolicy& policy) noexcept {
    if (step < 1 || step > kFirstTrackingVerifySteps) return 0;   // invalid step
    const uint32_t at = policy.firstTrackingVerifyAtMs[step - 1];
    const uint32_t before = (step == 1) ? 0u : policy.firstTrackingVerifyAtMs[step - 2];
    return (at > before) ? at - before : 0u;                       // misconfigured policy
}

uint32_t NextDeferredVerifyDelayMs(bool firstTracking, uint8_t doneStep, uint64_t sinceFirstMs,
                                   const EnginePolicy& policy) noexcept {
    if (firstTracking) {
        return (doneStep < kFirstTrackingVerifySteps)
            ? FirstTrackingVerifyDelayMs(static_cast<uint8_t>(doneStep + 1), policy) : 0u;
    }
    if (doneStep < kViolationVerifySteps) {
        return DeferredVerifyDelayMs(static_cast<uint8_t>(doneStep + 1), policy);
    }
    for (const uint32_t at : policy.firstTrackingVerifyAtMs) {   // the first sequence's times left
        if (at > sinceFirstMs) return static_cast<uint32_t>(at - sinceFirstMs);
    }
    return 0;
}

uint32_t ThreadEventRecheckDelayMs(uint64_t sinceLastCheckMs, uint64_t rateLimitMs) noexcept {
    if (sinceLastCheckMs >= rateLimitMs) return 0;
    const uint64_t rest = rateLimitMs - sinceLastCheckMs;   // 1 or more
    return (rest > UINT32_MAX) ? UINT32_MAX : static_cast<uint32_t>(rest);
}

bool IsThreadEventCoveredByCheck(uint64_t requestSeq, uint64_t checkSeq) noexcept {
    return requestSeq != 0 && requestSeq <= checkSeq;
}

bool IsCurrentDeferredRequest(bool hasContext, uint32_t contextSeq, uint32_t requestSeq) noexcept {
    return hasContext && contextSeq == requestSeq;
}

DeferredRecovery DecideDeferredRecovery(uint32_t pid, ProcessPhase phase, bool hasContext,
                                        uint8_t contextStep, uint32_t contextSeq, uint64_t dueTime,
                                        uint64_t phaseStartTime, uint64_t now,
                                        uint64_t graceMs) noexcept {
    DeferredRecovery out;
    out.pid = pid;
    if (hasContext) {
        if (dueTime != 0 && now >= dueTime && now - dueTime > graceMs) {
            out.kind = DeferredRecoveryKind::Requeue;
            out.step = contextStep;
            out.seq = contextSeq;
        }
    } else if (phase == ProcessPhase::AGGRESSIVE && now >= phaseStartTime &&
               now - phaseStartTime > graceMs) {
        out.kind = DeferredRecoveryKind::RescheduleFromStep1;
        out.step = 1;
    }
    return out;
}

AggressiveStep StepAggressiveVerification(bool ecoQosOn, uint8_t step, bool firstTracking,
                                          uint64_t sinceFirstMs, uint32_t violationCount,
                                          const EnginePolicy& policy) noexcept {
    AggressiveStep out;
    if (!ecoQosOn) {
        const uint32_t delayMs = NextDeferredVerifyDelayMs(firstTracking, step, sinceFirstMs, policy);
        if (delayMs == 0) {
            out.kind = AggressiveStepKind::ToStable;
        } else {
            out.kind = AggressiveStepKind::ScheduleNext;
            out.nextStep = static_cast<uint8_t>(step + 1);
            out.delayMs = delayMs;
        }
        return out;
    }
    if (NextPhaseOnViolation(violationCount, policy) == ProcessPhase::PERSISTENT) {
        out.kind = AggressiveStepKind::ToPersistent;
    } else {
        out.kind = AggressiveStepKind::RestartAggressive;
        out.nextStep = 1;
        out.delayMs = DeferredVerifyDelayMs(1, policy);
    }
    return out;
}

std::wstring FormatPersistentList(const std::vector<std::pair<std::wstring, uint32_t>>& items,
                                  size_t maxChars) {
    static const wchar_t kEllipsis[] = L"...";
    constexpr size_t kEllipsisLen = 3;

    std::wstring out = L"PERSISTENT: ";
    for (size_t i = 0; i < items.size(); ++i) {
        std::wstring entry = (i == 0) ? std::wstring() : std::wstring(L", ");
        entry += items[i].first;
        entry += L"(";
        entry += std::to_wstring(items[i].second);
        entry += L")";

        // Keep room for "..." unless this is the last entry, so a cut list always shows it.
        const bool isLast = (i + 1 == items.size());
        const size_t limit = isLast ? maxChars
                                    : (maxChars >= kEllipsisLen ? maxChars - kEllipsisLen : 0);
        if (out.size() + entry.size() > limit) {
            out += kEllipsis;
            break;
        }
        out += entry;
    }
    // Only when maxChars is smaller than the prefix plus "..." (15 characters)
    if (out.size() > maxChars) {
        out.resize(maxChars);
    }
    return out;
}

std::string FormatStatusJson(const std::string& version) {
    std::string escaped;
    escaped.reserve(version.size());
    for (const char c : version) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            escaped.push_back('\\');
            escaped.push_back(c);
        } else if (u < 0x20) {
            static const char hex[] = "0123456789abcdef";
            escaped += "\\u00";
            escaped.push_back(hex[u >> 4]);
            escaped.push_back(hex[u & 0xF]);
        } else {
            escaped.push_back(c);
        }
    }
    return "{\"running\": true, \"version\": \"" + escaped + "\"}";
}

bool ShouldRetryEtwFromDegraded(uint64_t nowMs, uint64_t baseMs, uint64_t intervalMs,
                                bool permanentFailure) noexcept {
    if (permanentFailure) return false;
    if (nowMs < baseMs) return false;  // compared before subtracting: no unsigned wrap-around
    return nowMs - baseMs >= intervalMs;
}

EtwRecoveryStep DecideEtwRecoveryStep(const EtwRecoveryInput& in) noexcept {
    if (in.eventsIncreased) return EtwRecoveryStep::Confirmed;
    if (!in.deadlinePassed) return EtwRecoveryStep::Wait;
    if (!in.fromDegraded && !in.targetRunning) return EtwRecoveryStep::AssumeHealthy;
    if (in.lowLatencySettings) return EtwRecoveryStep::RetryWithLegacySession;
    if (in.fromDegraded) return EtwRecoveryStep::FallBackToDegraded;
    return (in.retryCount + 1 >= 2) ? EtwRecoveryStep::FallBackToDegraded
                                    : EtwRecoveryStep::RestartAgain;
}

bool ShouldRetryEtwStartWithLegacy(bool lowLatencySettings, EtwStartStage stage,
                                   bool accessDenied) noexcept {
    if (!lowLatencySettings) return false;
    if (stage == EtwStartStage::StartTrace && accessDenied) return false;
    return true;
}

EtwReception CheckEtwReception(const EtwReceptionInput& in, uint64_t threadWindowMs,
                               uint64_t processWindowMs) noexcept {
    if (!in.lowLatencySettings) return EtwReception::Ok;
    if (in.threadStarts == 0 && in.sessionAgeMs >= threadWindowMs) return EtwReception::NoThreadStart;
    if (in.processStarts == 0 && in.sessionAgeMs >= processWindowMs) return EtwReception::NoProcessStart;
    return EtwReception::Ok;
}

EtwLossStep UpdateEtwLostTrend(EtwLostTrend& trend, bool lowLatencySettings,
                               const EtwSessionLoss& now, uint32_t checksToFallBack) noexcept {
    if (!lowLatencySettings) {
        trend = EtwLostTrend{};
        return EtwLossStep::None;
    }
    const bool buffersGrew = now.realTimeBuffersLost > trend.last.realTimeBuffersLost;
    const bool eventsGrew = now.eventsLost > trend.last.eventsLost;
    trend.bufferGrowingChecks = buffersGrew ? trend.bufferGrowingChecks + 1 : 0;

    EtwLossStep step = EtwLossStep::None;
    if (eventsGrew && !trend.eventsLosing) {
        trend.eventsLostAtBegin = trend.last.eventsLost;
        step = EtwLossStep::LossBegan;
    } else if (!eventsGrew && trend.eventsLosing) {
        step = EtwLossStep::LossEnded;
    }
    trend.eventsLosing = eventsGrew;
    trend.last = now;
    if (checksToFallBack > 0 && trend.bufferGrowingChecks >= checksToFallBack) return EtwLossStep::FallBack;
    return step;
}

std::map<std::wstring, std::wstring> BuildPolicyPaths(
    const std::vector<RegisteredPath>& registered,
    const std::function<std::wstring(const std::wstring&)>& resolveRealPath) {
    std::map<std::wstring, std::wstring> paths;
    for (const auto& r : registered) {
        if (r.path.empty() || r.exeName.empty()) continue;
        paths.emplace(r.path, r.exeName);
    }
    if (resolveRealPath) {
        for (const auto& r : registered) {
            if (r.path.empty() || r.exeName.empty()) continue;
            const std::wstring realPath = resolveRealPath(r.path);
            if (realPath.empty()) continue;
            // Only a real path with the registered file name (a junction or a link to a file of
            // the same name): a real file with another name would put an unconfigured name on
            // the records (IFEO is per name, PC-wide)
            const size_t sep = realPath.find_last_of(L"\\/");
            const std::wstring realName = (sep != std::wstring::npos) ? realPath.substr(sep + 1) : realPath;
            if (realName != r.exeName) continue;
            paths.emplace(realPath, r.exeName);
        }
    }
    return paths;
}

PathMatchSets BuildPathMatchSets(const std::vector<RegisteredPath>& registered,
                                 const std::function<std::wstring(const std::wstring&)>& resolveRealPath) {
    PathMatchSets sets;
    for (const auto& r : registered) {
        if (r.path.empty() || r.exeName.empty()) continue;
        sets.paths.insert(r.path);
        sets.fileNames.insert(r.exeName);
    }
    if (resolveRealPath) {
        for (const auto& r : registered) {
            if (r.path.empty() || r.exeName.empty()) continue;
            const std::wstring realPath = resolveRealPath(r.path);
            if (realPath.empty()) continue;
            sets.paths.insert(realPath);
            const size_t sep = realPath.find_last_of(L"\\/");
            const std::wstring realName = (sep != std::wstring::npos) ? realPath.substr(sep + 1) : realPath;
            if (!realName.empty() && sets.fileNames.count(realName) == 0) {
                sets.aliasFileNames.insert(realName);
            }
        }
    }
    return sets;
}

RegistryPolicyDecision DecideRegistryPolicy(const std::wstring& lowerName, const std::wstring& path,
                                            const std::set<std::wstring>& nameTargets,
                                            const std::map<std::wstring, std::wstring>& policyPaths) {
    RegistryPolicyDecision d;
    if (path.empty()) return d;
    if (nameTargets.count(lowerName) > 0) {
        d.action = RegistryPolicyAction::Apply;
        d.exeName = lowerName;
        return d;
    }
    const auto it = policyPaths.find(path);
    if (it != policyPaths.end()) {
        d.action = RegistryPolicyAction::ApplyIfMissing;
        d.exeName = it->second;
    }
    return d;
}

ChildIndex BuildChildIndex(const std::vector<ProcessNode>& processes) {
    ChildIndex index;
    index.reserve(processes.size());
    for (const ProcessNode& p : processes) {
        index[p.parentPid].push_back(p.pid);
    }
    for (auto& [parent, children] : index) {
        std::sort(children.begin(), children.end());
    }
    return index;
}

Lineage ExtendLineage(const Lineage& base, const ImageIdentity& self) {
    if (base && base->count(self) > 0) return base;
    auto out = base ? std::make_shared<std::set<ImageIdentity>>(*base)
                    : std::make_shared<std::set<ImageIdentity>>();
    out->insert(self);
    return out;
}

Lineage MergeLineage(const Lineage& a, const Lineage& b) {
    if (!b || a == b) return a;
    if (!a) return b;
    if (std::includes(a->begin(), a->end(), b->begin(), b->end())) return a;
    if (std::includes(b->begin(), b->end(), a->begin(), a->end())) return b;
    auto out = std::make_shared<std::set<ImageIdentity>>(*a);
    out->insert(b->begin(), b->end());
    return out;
}

bool ImageMatchesTargets(const ImageIdentity& image, const TargetMatchSets& targets) {
    return targets.names.count(image.name) > 0 ||
           (!image.path.empty() && targets.paths.count(image.path) > 0) ||
           targets.pathFileNames.count(image.name) > 0;
}

bool LineageMatchesTargets(const Lineage& lineage, const TargetMatchSets& targets) {
    return lineage && std::any_of(lineage->begin(), lineage->end(), [&](const ImageIdentity& image) {
        return ImageMatchesTargets(image, targets);
    });
}

std::vector<uint32_t> CollectDescendantPids(const ChildIndex& index, uint32_t rootPid) {
    std::vector<uint32_t> out;
    std::unordered_set<uint32_t> visited{ rootPid };

    // One frame per process being walked: its children and the next one to look at. The walk
    // looks at a child only after the subtrees of the children before it, as the recursion did.
    struct Frame {
        const std::vector<uint32_t>* children;
        size_t next;
    };
    std::vector<Frame> stack;
    const auto walk = [&](uint32_t pid) {
        const auto it = index.find(pid);
        if (it != index.end()) stack.push_back({ &it->second, 0 });
    };

    walk(rootPid);
    while (!stack.empty()) {
        Frame& top = stack.back();
        if (top.next >= top.children->size()) {
            stack.pop_back();
            continue;
        }
        const uint32_t child = (*top.children)[top.next++];
        if (!visited.insert(child).second) continue;
        out.push_back(child);
        walk(child);   // `top` is not used after this (push_back may move the frames)
    }
    return out;
}

std::vector<uint32_t> SelectTrackedScanRoots(const std::vector<ProcessNode>& processes,
                                             const ChildIndex& index,
                                             const std::unordered_set<uint32_t>& tracked,
                                             const std::unordered_set<uint32_t>& covered) {
    std::vector<uint32_t> out;
    if (tracked.empty()) return out;

    std::unordered_map<uint32_t, uint32_t> parentOf;
    parentOf.reserve(processes.size());
    for (const ProcessNode& p : processes) parentOf.emplace(p.pid, p.parentPid);

    std::vector<uint32_t> candidates;
    for (const ProcessNode& p : processes) {
        if (tracked.count(p.pid) == 0 || covered.count(p.pid) != 0) continue;
        candidates.push_back(p.pid);
        // Up the parent links while they stay in the list: a tracked or covered ancestor walks it
        bool reachedFromAbove = false;
        std::unordered_set<uint32_t> visited{ p.pid };
        uint32_t up = p.parentPid;
        while (up != 0 && visited.insert(up).second) {
            const auto it = parentOf.find(up);
            if (it == parentOf.end()) break;
            if (tracked.count(up) != 0 || covered.count(up) != 0) {
                reachedFromAbove = true;
                break;
            }
            up = it->second;
        }
        if (!reachedFromAbove) out.push_back(p.pid);
    }
    std::sort(out.begin(), out.end());
    std::sort(candidates.begin(), candidates.end());

    // Tracked processes on a cycle of parent links (pid reuse) each see another as their ancestor and
    // none is selected above. Reached: the covered processes, the roots and everything below them (one
    // walk, shared visits). A candidate not reached hangs below such a cycle (any tracked ancestor off a
    // cycle would be a root or below one): the smallest tracked pid on that cycle becomes the root, so a
    // tracked branch below the cycle is reached from it rather than walked again.
    if (candidates.size() == out.size()) return out;   // every candidate is a root already
    std::unordered_set<uint32_t> reached;
    std::vector<uint32_t> stack;
    const auto reach = [&](uint32_t from) {
        if (reached.insert(from).second) stack.push_back(from);
        while (!stack.empty()) {
            const uint32_t pid = stack.back();
            stack.pop_back();
            const auto it = index.find(pid);
            if (it == index.end()) continue;
            for (const uint32_t child : it->second) {
                if (reached.insert(child).second) stack.push_back(child);
            }
        }
    };
    for (const uint32_t pid : covered) reach(pid);
    for (const uint32_t root : out) reach(root);
    for (const uint32_t pid : candidates) {
        if (reached.count(pid) != 0) continue;
        // Up the parent links to the first pid seen twice: it is on the cycle
        std::unordered_set<uint32_t> seen{ pid };
        uint32_t at = pid;
        bool onCycle = false;
        for (;;) {
            const auto it = parentOf.find(at);
            if (it == parentOf.end()) break;
            at = it->second;
            if (!seen.insert(at).second) { onCycle = true; break; }
        }
        uint32_t root = pid;   // fallback: the walk left the list (not expected here)
        if (onCycle) {
            const uint32_t start = at;
            bool found = false;
            do {
                if (tracked.count(at) != 0 && (!found || at < root)) { root = at; found = true; }
                at = parentOf.at(at);
            } while (at != start);
            if (!found) root = pid;
        }
        out.push_back(root);
        reach(root);
        if (reached.count(pid) == 0) {   // not below the cycle after all: a root of its own
            out.push_back(pid);
            reach(pid);
        }
    }
        std::sort(out.begin(), out.end());
    return out;
}

namespace {
bool SameNameIgnoringCase(const std::wstring& a, const wchar_t* b) {
    size_t i = 0;
    for (; i < a.size() && b[i] != L'\0'; ++i) {
        wchar_t x = a[i], y = b[i];
        if (x >= L'A' && x <= L'Z') x = static_cast<wchar_t>(x - L'A' + L'a');
        if (y >= L'A' && y <= L'Z') y = static_cast<wchar_t>(y - L'A' + L'a');
        if (x != y) return false;
    }
    return i == a.size() && b[i] == L'\0';
}
}  // namespace

PriorityChangeLayout ParsePriorityChangeLayout(const std::vector<PriorityChangeField>& fields) {
    static const wchar_t* const kNames[4] = { L"ProcessID", L"ThreadID", L"OldPriority", L"NewPriority" };
    PriorityChangeLayout layout;
    if (fields.size() < 4) return layout;
    uint32_t offset = 0;
    for (size_t i = 0; i < 4; ++i) {
        const uint32_t size = fields[i].size;
        if (size != 1 && size != 2 && size != 4) return layout;
        if (!SameNameIgnoringCase(fields[i].name, kNames[i])) return layout;
        layout.offset[i] = offset;
        layout.size[i] = size;
        offset += size;
    }
    layout.valid = true;
    return layout;
}

bool ReadPriorityChange(const PriorityChangeLayout& layout, const uint8_t* data, size_t length,
                        PriorityChange& out) noexcept {
    if (!layout.valid || !data) return false;
    uint32_t v[4] = {};
    for (size_t i = 0; i < 4; ++i) {
        const size_t end = static_cast<size_t>(layout.offset[i]) + layout.size[i];
        if (layout.size[i] == 0 || layout.size[i] > 4 || end > length) return false;
        uint32_t x = 0;
        for (uint32_t b = 0; b < layout.size[i]; ++b) {
            x |= static_cast<uint32_t>(data[layout.offset[i] + b]) << (8 * b);
        }
        v[i] = x;
    }
    out.pid = v[0];
    out.tid = v[1];
    out.oldPriority = v[2];
    out.newPriority = v[3];
    return true;
}

bool IsPriorityLowered(uint32_t oldPriority, uint32_t newPriority) noexcept {
    return newPriority < oldPriority;
}

size_t MergePriorityRecheck(std::vector<PriorityRecheck>& list, uint32_t pid, uint32_t tid,
                            uint64_t nowMs, uint64_t windowMs, size_t maxEntries) {
    const uint64_t endMs = nowMs + windowMs;
    for (auto& e : list) {
        if (e.pid == pid && e.tid == tid) {
            if (endMs > e.endMs) e.endMs = endMs;
            return kNoEntryDropped;
        }
    }
    size_t dropped = kNoEntryDropped;
    if (maxEntries == 0) return kNoEntryDropped;
    if (list.size() >= maxEntries) {
        dropped = 0;
        for (size_t i = 1; i < list.size(); ++i) {
            if (list[i].endMs < list[dropped].endMs) dropped = i;
        }
        list.erase(list.begin() + static_cast<std::ptrdiff_t>(dropped));
    }
    list.push_back({ pid, tid, endMs });
    return dropped;
}

uint32_t PriorityRecheckWaitMs(bool listEmpty, bool roundUnfinished, uint64_t nowMs,
                               uint64_t nextTickMs) noexcept {
    if (roundUnfinished) return 0;
    if (listEmpty) return kWaitForever;
    if (nowMs >= nextTickMs) return 0;
    const uint64_t wait = nextTickMs - nowMs;
    return wait >= kWaitForever ? kWaitForever - 1 : static_cast<uint32_t>(wait);
}

size_t PruneExpiredPriorityRechecks(std::vector<PriorityRecheck>& list, uint64_t tickMs) {
    const size_t before = list.size();
    list.erase(std::remove_if(list.begin(), list.end(),
                              [tickMs](const PriorityRecheck& e) { return e.endMs <= tickMs; }),
               list.end());
    return before - list.size();
}

bool IsPriorityEnforceHeld(uint64_t failTimeMs, uint64_t nowMs, uint64_t holdMs) noexcept {
    return failTimeMs != 0 && nowMs >= failTimeMs && nowMs - failTimeMs < holdMs;
}

std::vector<uint32_t> NextRescueBatch(const std::vector<uint32_t>& sortedPids, uint32_t lastPid,
                                      size_t count) {
    std::vector<uint32_t> out;
    if (sortedPids.empty() || count == 0) return out;
    const size_t n = sortedPids.size();
    const size_t take = count < n ? count : n;
    size_t start = static_cast<size_t>(
        std::upper_bound(sortedPids.begin(), sortedPids.end(), lastPid) - sortedPids.begin());
    out.reserve(take);
    for (size_t i = 0; i < take; ++i) {
        out.push_back(sortedPids[(start + i) % n]);
    }
    return out;
}

void DedupNonCritical(const NonCriticalItem* items, size_t count,
                      std::pmr::vector<KeptRequest>& out, DedupCounts& counts,
                      std::pmr::memory_resource* scratch) {
    out.clear();
    if (!scratch) scratch = std::pmr::get_default_resource();
    // key -> index in `out`. Ordered maps: a monotonic arena never gets back the memory a hash
    // table's rehash would leave behind.
    std::pmr::map<uint32_t, size_t> threadStarts(scratch);
    std::pmr::map<uint64_t, size_t> priorityChanges(scratch);
    for (size_t i = 0; i < count; ++i) {
        const NonCriticalItem& it = items[i];
        size_t* kept = nullptr;
        bool inserted = false;
        if (it.kind == NonCriticalKind::ThreadStart) {
            auto r = threadStarts.try_emplace(it.pid, out.size());
            kept = &r.first->second;
            inserted = r.second;
            if (!inserted) ++counts.threadStartMerged;
        } else {
            const uint64_t key = (static_cast<uint64_t>(it.pid) << 32) | it.tid;
            auto r = priorityChanges.try_emplace(key, out.size());
            kept = &r.first->second;
            inserted = r.second;
            if (!inserted) ++counts.priorityChangeMerged;
        }
        if (inserted) {
            out.push_back({ i, it.seq });
        } else if (it.seq > out[*kept].seq) {
            out[*kept].seq = it.seq;
        }
    }
}

ProcessStartDecision DecideProcessStart(bool targetName, bool parentPending, bool parentTracked,
                                        bool pathTargets) noexcept {
    ProcessStartDecision d;
    d.enqueue = targetName || parentPending || parentTracked || pathTargets;
    d.earlyParent = !targetName && parentPending && !parentTracked && !pathTargets;
    return d;
}

// --- The process list of the scans ---

BasicListStatus ClassifyBasicListStatus(int32_t status) {
    if (status >= 0) return BasicListStatus::Success;
    switch (static_cast<uint32_t>(status)) {
        case 0xC0000004u:   // STATUS_INFO_LENGTH_MISMATCH
        case 0xC0000023u:   // STATUS_BUFFER_TOO_SMALL
            return BasicListStatus::Grow;
        case 0xC0000003u:   // STATUS_INVALID_INFO_CLASS: the class is newer than this Windows
        case 0xC0000002u:   // STATUS_NOT_IMPLEMENTED
        case 0xC00000BBu:   // STATUS_NOT_SUPPORTED
            return BasicListStatus::Unavailable;
        default:
            return BasicListStatus::Transient;
    }
}

namespace {
static_assert(sizeof(wchar_t) == 2, "image names are UTF-16");

template <typename T>
T ReadAt(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    return v;
}
} // namespace

void DropReusedParentLinks(std::vector<ListedProcess>& list) {
    std::unordered_map<uint32_t, uint64_t> orderOf;
    orderOf.reserve(list.size());
    for (const ListedProcess& p : list) orderOf.emplace(p.pid, p.birthOrder);
    for (ListedProcess& p : list) {
        if (p.parentPid == 0 || p.birthOrder == 0) continue;
        const auto parent = orderOf.find(p.parentPid);
        // An unknown parent order is 0, so never later than the child
        if (parent != orderOf.end() && parent->second > p.birthOrder) p.parentPid = 0;
    }
}

bool ParseBasicProcessList(const uint8_t* buf, size_t len, std::vector<ListedProcess>& out) {
    out.clear();
    if (!buf || len < kBasicEntrySize) return false;
    const uintptr_t base = reinterpret_cast<uintptr_t>(buf);
    size_t off = 0;
    for (;;) {
        if (len - off < kBasicEntrySize) { out.clear(); return false; }
        const uint8_t* e = buf + off;
        const uint32_t next    = ReadAt<uint32_t>(e);
        const uint64_t pid     = ReadAt<uint64_t>(e + kBasicEntryPidOffset);
        const uint64_t parent  = ReadAt<uint64_t>(e + kBasicEntryParentOffset);
        const uint16_t nameLen = ReadAt<uint16_t>(e + kBasicEntryNameLenOffset);
        const uint16_t nameMax = ReadAt<uint16_t>(e + kBasicEntryNameMaxOffset);
        const uint64_t nameBuf = ReadAt<uint64_t>(e + kBasicEntryNameBufOffset);
        if (pid > 0xFFFFFFFFull || parent > 0xFFFFFFFFull) { out.clear(); return false; }
        if ((nameLen % 2) != 0 || nameLen > nameMax) { out.clear(); return false; }

        ListedProcess p{ static_cast<uint32_t>(pid), static_cast<uint32_t>(parent), std::wstring() };
        p.birthOrder = ReadAt<uint64_t>(e + kBasicEntrySequenceOffset);
        if (nameLen > 0) {
            if (nameBuf < base || nameBuf - base > len || nameLen > len - (nameBuf - base)) {
                out.clear();
                return false;
            }
            p.name.resize(nameLen / sizeof(wchar_t));
            std::memcpy(p.name.data(), buf + (nameBuf - base), nameLen);
        }
        out.push_back(std::move(p));

        if (next == 0) return true;
        if (next < kBasicEntrySize || (next % 8) != 0 || next > len - off) { out.clear(); return false; }
        off += next;
    }
}

} // namespace engine_logic
