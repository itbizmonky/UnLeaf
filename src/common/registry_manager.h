#pragma once
// UnLeaf - Registry Policy Manager (v6: ownership records)
// Design Contract: DC-1~DC-6, REQ-1~REQ-8 compliant.
// Lock order: code under policyCs_ never takes manifestCs_ (SaveManifest takes policyCs_ briefly
// for its snapshot while holding manifestCs_, never the other way round).
// policyCs_ holds ZERO I/O. All registry/file I/O is performed outside locks.
//
// OWNERSHIP RULES (see docs/Engine_Specification.md, registry policy section):
// - Before UnLeaf changes a registry location it records, in the manifest, the location and the
//   value that was there. If the record cannot be saved and flushed, the location is not touched.
// - UnLeaf only ever writes two values: IFEO\<exe>\PerfOptions\CpuPriorityClass and
//   PowerThrottling\<path>. It restores/deletes a value only while it still holds the value
//   UnLeaf wrote, and deletes a key only when UnLeaf created it and it is empty.
// - A record is removed only after the registry change it describes has been flushed.
//
// DESIGN CONTRACT:
// EngineCore guarantees canonicalized paths via CanonicalizePath().
// RegistryPolicyManager assumes canonical input.
// NormalizePath is defensive only and must not be relied upon for primary normalization.
//
// DO NOT:
// - Rely on NormalizePath as primary normalization
// - Pass raw/unresolved paths into RegistryPolicyManager

#include "../common/types.h"
#include "../common/logger.h"
#include "../common/file_utils.h"
#include <string>
#include <set>
#include <map>
#include <vector>
#include <atomic>
#include <optional>

namespace unleaf {

// ====================================================================
// Registry path definitions
// ====================================================================
constexpr const wchar_t* REG_POWER_THROTTLING_PATH =
    L"SYSTEM\\CurrentControlSet\\Control\\Power\\PowerThrottling";

constexpr const wchar_t* REG_IFEO_PATH =
    L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options";

constexpr DWORD IFEO_CPU_PRIORITY_HIGH = 3;        // CpuPriorityClass UnLeaf writes
constexpr DWORD POWER_THROTTLING_OFF_VALUE = 1;    // PowerThrottling value UnLeaf writes
constexpr size_t IFEO_MAX_KEY_NAME_CHARS = 255;    // registry key name limit
constexpr size_t MANIFEST_MAX_BYTES = 4u * 1024 * 1024;   // read and write limit of the manifest

constexpr const wchar_t* POLICY_MANIFEST_FILENAME = L"UnLeaf_policies.ini";
// ====================================================================

enum class PolicyKind : uint8_t {
    IFEO,               // IFEO\<exe>\PerfOptions\CpuPriorityClass (by exe name)
    POWER_THROTTLING    // PowerThrottling\<exe path> (by path)
};

// Per-entry state (protected by policyCs_)
enum class PolicyState : uint8_t {
    APPLYING,     // Being applied by a running call
    UNCONFIRMED,  // Recorded, but the registry value was not confirmed in this run
                  // (loaded from the manifest, or an apply/removal did not finish)
    COMMITTED     // Registry value verified
};

// Created-key bits of an IFEO record
constexpr uint8_t IFEO_CREATED_PERF_OPTIONS = 0x1;   // IFEO\<exe>\PerfOptions
constexpr uint8_t IFEO_CREATED_PARENT       = 0x2;   // IFEO\<exe>

struct PolicyEntry {
    PolicyKind kind = PolicyKind::IFEO;
    PolicyState state = PolicyState::UNCONFIRMED;
    std::wstring exeName;               // FoldCase'd exe name (IFEO key name; for PT: its pair)
    std::wstring valueName;             // PT: registry value name (the path). IFEO: empty
    std::optional<DWORD> original;      // value that was there before UnLeaf wrote; none = absent
    uint8_t createdKeys = 0;            // IFEO: IFEO_CREATED_* bits
    bool removeFailed = false;          // memory only: a removal failed, retry later
    bool repairPending = false;         // memory only: a repair was not done, retry later
};

// Splits a legacy [PowerThrottlePolicies] manifest line "<registry value path>=<exe name>",
// where the exe name is the name ApplyPolicy's caller passed. If the text after the
// last '\' or '/' reads as the same name twice ("<name>=<name>", ASCII case-insensitive), the
// split is at the middle '=' (the usual case: the name is the path's file name; exact even
// when the folder or the file name contains '='). Otherwise the split is at the last '='
// (e.g. a symlink target whose file name differs from the name). Lines with a single '='
// split exactly as before. Returns false if either part would be empty. The comparison rule
// is the one the legacy writer's readers used (ASCII-only lower-casing); it is not FoldCase.
bool SplitPowerThrottleManifestLine(const std::wstring& line,
                                    std::wstring& regPath, std::wstring& exeName);

// ====================================================================
// Manifest (UnLeaf_policies.ini)
// ====================================================================
namespace manifest {

struct Entry {
    PolicyKind kind = PolicyKind::IFEO;
    std::wstring exeName;
    std::wstring valueName;
    std::optional<DWORD> original;
    uint8_t createdKeys = 0;
};

enum class Format { Legacy, Current };

struct ParseResult {
    bool ok = false;
    Format format = Format::Current;
    std::vector<Entry> entries;
    std::wstring reason;     // why the content was rejected (ok == false)
    size_t line = 0;         // 1-based line of the problem (0 = whole file)
};

// An IFEO key name UnLeaf can use: 1..255 characters, no backslash, no control characters.
bool IsValidIfeoKeyName(const std::wstring& name);

// True if `field` can be stored as a manifest field and read back unchanged: no control
// characters (TAB, CR, LF, NUL ...) and valid UTF-16 (no unpaired surrogate).
bool IsSerializableField(const std::wstring& field);

// Parses manifest bytes. Content with a UTF-8 BOM is the current format (UTF-8, tagged lines);
// content without one is the legacy format (one byte = one character, section based).
// Anything that cannot be interpreted completely is rejected as a whole (ok == false).
ParseResult Parse(const std::string& bytes);

// Current format, UTF-8 with BOM. Fails if a field is not serializable.
bool Serialize(const std::vector<Entry>& entries, std::string& out);

// SDDL of the DACL UnLeaf puts on the manifest: protected, full control for `sids` only.
std::wstring BuildProtectedSddl(const std::vector<std::wstring>& sids);

// True if the file's owner is one of `sids` and its DACL is protected and grants full control
// to exactly `sids` (what BuildProtectedSddl produces).
bool IsTrusted(const FileSecurityInfo& security, const std::vector<std::wstring>& sids);

// True if the file's owner is one of `sids` (a file replaced by an ordinary user is not).
bool IsTrustedOwner(const FileSecurityInfo& security, const std::vector<std::wstring>& sids);

// Why the Service does not use a manifest with this parsed content and these permissions; empty
// when it uses it. `aclOk`: the volume keeps ACLs (or that is not known). `program`: owner and
// DACL of UnLeaf_Service.exe in the same folder, needed only for a legacy file (nullptr when it
// could not be read). The same decision the Service makes when it loads the manifest.
std::wstring RefusalReason(const ParseResult& parsed, const FileSecurityInfo& security,
                           const FileSecurityInfo* program, bool aclOk,
                           const std::vector<std::wstring>& trustedSids);

} // namespace manifest

// Lock-free pending removal node (Treiber stack)
struct PendingRemovalNode {
    std::wstring exeName;
    std::wstring fullPath;
    uint8_t reenqueueCount;
    PendingRemovalNode* next;
};

class RegistryPolicyManager {
public:
    static RegistryPolicyManager& Instance();
    bool Initialize(const std::wstring& baseDir);

    // Policy application
    bool ApplyPolicy(const std::wstring& exeName, const std::wstring& exeFullPath);
    bool ApplyIFEOOnly(const std::wstring& exeName);  // Proactive IFEO (name-only targets)

    // Proactive sync: remove entries not in config
    // desiredNames: every configured exe name (name targets and the file names of path targets;
    //   they keep the IFEO record). desiredPaths: the configured path targets.
    // desiredNameTargets: only the name-only targets (they keep the PowerThrottling records of
    //   every path of that name). A path target that was taken out loses its own record even if
    //   another path with the same exe name stays.
    void ReconcileWithConfig(const std::set<std::wstring>& desiredNames,
                             const std::set<std::wstring>& desiredPaths,
                             const std::set<std::wstring>& desiredNameTargets = {});

    // Policy cleanup
    void CleanupAllPolicies();   // Normal service stop
    // Service unregistration (Manager safety net): re-reads the manifest and removes everything.
    // Returns true if nothing is left (all removed, or there was nothing to remove).
    bool RemoveAllPolicies();

    // Registry integrity verification + repair (called from SafetyNet, 30min interval)
    void VerifyAndRepair();

    // Query
    bool IsPolicyApplied(const std::wstring& exeName) const;
    bool IsPolicyValid(const std::wstring& canonPath) const;
    bool HasPolicy(const std::wstring& canonPath) const;
    std::vector<std::wstring> GetAppliedPolicies() const;

    // §9.14-B: Pending queue size (approximate upper bound) and overflow flag
    int32_t GetPendingQueueSize() const { return pendingQueueSize_.load(std::memory_order_relaxed); }
    bool ConsumePendingOverflowFlag() { return pendingOverflowFlag_.exchange(false, std::memory_order_relaxed); }

private:
    friend class RegistryPolicyManagerTest;   // tests only: HKCU root, injected failures

    RegistryPolicyManager();
    ~RegistryPolicyManager();
    RegistryPolicyManager(const RegistryPolicyManager&) = delete;
    RegistryPolicyManager& operator=(const RegistryPolicyManager&) = delete;

    // What the manifest on disk allows (decided by LoadManifest)
    enum class ManifestState : uint8_t {
        NORMAL,    // readable (or absent), ACL-capable volume: may apply, save, delete
        NO_ACL,    // volume keeps no ACLs: no new records; legacy records can still be removed
        UNUSABLE   // unreadable / invalid / untrusted: never overwritten, deleted or acted on
    };

    // Registry location (HKLM in production; tests redirect it to a HKCU key)
    struct Locations {
        HKEY root = HKEY_LOCAL_MACHINE;
        std::wstring ifeoPath = REG_IFEO_PATH;
        std::wstring ptPath = REG_POWER_THROTTLING_PATH;
        std::wstring ifeoFlushPath = L"SOFTWARE";   // hive root flushed before IFEO records go
        std::wstring ptFlushPath = L"SYSTEM";       // hive root flushed before PT records go
    };

    // A registry value UnLeaf owns: where it is and what UnLeaf writes there
    struct ValueLoc {
        std::wstring keyPath;
        std::wstring valueName;
        DWORD owned = 0;
    };
    ValueLoc LocationOf(const PolicyEntry& e) const;

    // Manifest persistence
    void LoadManifest();         // Call outside policyCs_ (single-threaded or exclusive)
    bool SaveManifest();         // Saves (or deletes, if empty) the current entries
    bool DeleteManifest();
    void LogManifestUnusable(const std::wstring& reason);

    // Registry I/O (ALL called outside locks)
    std::wstring IfeoParentPath(const std::wstring& name) const;
    std::wstring IfeoPerfPath(const std::wstring& name) const;
    bool FlushHive(PolicyKind kind) const;

    // Apply / remove
    struct SideRequest {
        PolicyKind kind;
        std::wstring mapKey;       // ifeoMap_: exe name; policyMap_: canonical path
        std::wstring exeName;
        std::wstring valueName;    // PT only
    };
    struct RemovalTarget {
        PolicyKind kind;
        std::wstring mapKey;
    };
    struct RemovalSummary {
        size_t removedIfeo = 0;
        size_t removedPt = 0;
        size_t failed = 0;
        bool manifestFailed = false;   // the manifest could not be saved / deleted afterwards
    };

    // Applies the given sides (one IFEO and/or one PT) with at most one manifest save.
    // results[i] is true if side i is committed. *changed is set when a side was newly committed.
    std::vector<bool> ApplySides(const std::vector<SideRequest>& sides, bool* changed);
    bool RevertEntry(const PolicyEntry& entry) const;
    RemovalSummary RemoveEntries(const std::vector<RemovalTarget>& targets);
    bool RepairEntry(const std::wstring& mapKey, const PolicyEntry& entry);
    std::vector<RemovalTarget> AllTargets() const;

    // Remove operations
    void RemoveSinglePolicy(const std::wstring& exeName, const std::wstring& fullPath);
    void RemoveSinglePolicyInternal(const std::wstring& exeName,
                                    const std::wstring& fullPath,
                                    uint8_t reenqueueCount);
    void DrainPendingRemovals();

    // Lock-free pending queue operations (Treiber stack)
    void EnqueuePendingRemoval(PendingRemovalNode* node);
    PendingRemovalNode* StealAllPendingRemovals();

    // ── Policy state (policyCs_ protected, ZERO I/O under lock) ──
    std::map<std::wstring, PolicyEntry>  policyMap_;       // canonPath → PT entry
    std::map<std::wstring, PolicyEntry>  ifeoMap_;         // FoldCase'd exe name → IFEO entry
    mutable CriticalSection              policyCs_;

    // ── Lock-free pending removal queue (REQ-2) ──
    std::atomic<PendingRemovalNode*>     pendingHead_{nullptr};

    // §9.14-B: Approximate size counter (CAS-based upper bound) and overflow flag
    // pendingQueueSize_ は近似カウンタ。Treiber stack の特性上（CAS 成功後に push が完了するまでの間）
    // size と実ノード数に瞬間的な乖離が発生しうる（意図的な設計。Eventual Consistency モデル）。
    std::atomic<int32_t>                 pendingQueueSize_{0};
    std::atomic<bool>                    pendingOverflowFlag_{false};
    static constexpr int32_t             MAX_PENDING_QUEUE_SIZE = 512;

    // ── Monotonic version counter (REQ-4: fetch_add only, never reset) ──
    std::atomic<uint64_t>                stateVersion_{0};

    // ── Manifest I/O lock ──
    mutable CriticalSection              manifestCs_;

    // ── VerifyAndRepair single-execution guard (REQ-6) ──
    std::atomic<bool>                    verifyRunning_{false};

    // ── Common ──
    std::wstring baseDir_;
    std::wstring manifestPath_;
    bool initialized_;
    ManifestState manifestState_ = ManifestState::NORMAL;
    bool unusableLogged_ = false;
    bool loadedLegacy_ = false;   // the loaded file was the legacy format (migrated by Initialize)
    // Repeated failures (e.g. a read-only folder) are logged at ALERT/ERROR level only now and
    // then; ApplyPolicy runs for every new process of a target.
    std::atomic<uint32_t> failureLogCount_{0};
    bool ShouldLogFailure() { return failureLogCount_.fetch_add(1, std::memory_order_relaxed) % 50 == 0; }
    Locations loc_;
    // SIDs that may own / fully control the manifest (SYSTEM, Administrators). Tests add one.
    std::vector<std::wstring> trustedSids_;
    // Test hooks (tests only; never set by product code)
    unsigned flushFailMask_ = 0;           // bit0: IFEO hive, bit1: PT hive
    std::optional<AclSupport> aclSupportOverride_;   // pretend the volume keeps / lacks ACLs
};

} // namespace unleaf
