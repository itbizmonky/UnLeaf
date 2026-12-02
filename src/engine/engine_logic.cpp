// engine_logic.cpp — Pure C++ decision logic for UnLeaf Engine
// NO Windows headers. NO Win32 APIs.

#include "engine_logic.h"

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

bool IsCurrentDeferredRequest(bool hasContext, uint32_t contextSeq, uint32_t requestSeq) noexcept {
    return hasContext && contextSeq == requestSeq;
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
    if (in.fromDegraded) return EtwRecoveryStep::FallBackToDegraded;
    if (!in.targetRunning) return EtwRecoveryStep::AssumeHealthy;
    return (in.retryCount + 1 >= 2) ? EtwRecoveryStep::FallBackToDegraded
                                    : EtwRecoveryStep::RestartAgain;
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

} // namespace engine_logic
