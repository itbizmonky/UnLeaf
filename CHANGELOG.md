# Changelog

All notable changes to UnLeaf will be documented in this file.

---

## [2.0.0] - 2026-12-09

A major update of both the engine and the Manager. Settings (`UnLeaf.ini`) and the target list carry over as they are. See **Upgrading** below before you update.

### Changed — engine speed and load
Measured on the same PC, alternating with v1.1.9:
- **EcoQoS is removed much sooner**: median time from EcoQoS being set to UnLeaf removing it 1.1 s → 26 ms; a single launched target is caught in 28 ms (was about 2 s); 30 targets launched at once are all handled in about 0.2 s (was 1.1–1.5 s)
- **Lighter per launch**: CPU spent per launched process 49–55 ms → 0–2 ms (only the threads of the enforced process are walked, and scans use a lighter process list)
- **Less memory**: working set about 11.8 MB → 8.2 MB. Idle CPU stays about 0.1% of one logical CPU
- **ETW events arrive about 1 second sooner** with low-latency session settings
- **Thread-level EcoQoS is now removed**: a long-standing bug (since v1.0.0) used the wrong information class, so EcoQoS set on individual threads was never cleared. Fixed, and threads are also checked by the safety net
- **Re-checks when a target lowers its priority**: a process that lowers a priority is checked for EcoQoS at once and re-checked shortly after, which catches EcoQoS that applications set on themselves

### Fixed — child processes and tracking
- Children started before their parent was tracked, or by a parent that exits right after starting them, were missed until the periodic scan (or never, if they were not targets themselves). They are now tracked
- A reused process ID could make an unrelated process look like a child of a target. Parents created after their child are no longer treated as its parent
- Reloading the settings (even just saving the Manager's window position) could stop tracking processes that were still targets. Tracking now keeps the reason a process was tracked
- A target registered through a link to a differently named file is now tracked when that file is started on its own
- Real paths of 257 to 260 characters are now resolved
- Requests over the per-pass limit during mass launches, and deferred checks that could not be queued, are now handled instead of being dropped

### Fixed — registry
- **Registry policies are written only for the targets you configure**. Earlier versions also wrote them for the names of the targets' child processes (build tools, browsers, installers and so on). Values already written are restored on stop, on unregistration, or at the first settings sync
- **UnLeaf restores only what it wrote**: the manifest now records which values UnLeaf changed and their previous values, so values set by other tools are kept. The manifest moves to a new format (converted automatically, also after an abnormal end)

### Fixed — reliability
- The Service could stop when a log line with a very long name or path was written
- ETW recovery: the consumer and session are reclaimed before a restart, ETW is retried from the degraded mode and switched back once events arrive, and event loss alone no longer drops the low-latency settings
- Enforcement errors are reported with the real error codes, and fired verification timers are released
- `CMD_GET_STATUS` reports the running version
- Back-to-back IPC requests no longer fail while the pipe is being re-created
- A replaced file keeps its exact DACL

### Security
- Hardened the handling of the settings file, the IPC pipe and the install folder. The Service uses the settings file (and the registry manifest) only when they are protected like the Service program itself; otherwise it keeps the previous settings and logs an error
- Target names are validated when added (common ASCII symbols are accepted)
- Settings are saved atomically, and a settings file that cannot be read is never overwritten
- The Manager checks the permissions of the install folder when it starts as administrator and before "Register & Run". **We recommend putting UnLeaf in a folder only administrators can change (for example `C:\UnLeaf`)**. When the folder is in a place other accounts can change, the Manager shows a short note in the live log (UnLeaf keeps working)

### Changed — Manager
- **New design**: target list with a switch on each row, the number of running instances, suggestions while typing and reordering; status band, footer, drawn title bar and menus; refined fonts and spacing; color theme: UnLeaf standard, or follow Windows (light or dark)
- **Live log in plain sentences** in the selected language (Japanese or English), with an ON/OFF switch and a line with the number of removals each minute. Copy and Export still give the original log lines, and `UnLeaf.log` is unchanged. With `LogLevel=DEBUG` the lines are shown as written
- Lines written by the Manager itself are no longer shown twice
- **Help menu**: links to the illustrated how-to, the official download page and GitHub (opened in your browser without administrator rights), and an About dialog showing the Manager and Service versions (with a warning when they differ), the license and the official download sources
- **Status wording**: the status band and its messages say what UnLeaf does ("Lifting Efficiency mode", "Efficiency mode is not lifted") instead of "Protected" / "Not protected"; Efficiency mode is the name Task Manager uses for EcoQoS
- Starts faster (window visible in about 77 ms) and uses less CPU while idle (about 0.1%)
- The color theme is saved in `UnLeaf.ini` (`[Manager]`), and the target order as the order of the lines in `[Targets]`
- Registration and unregistration are based on the folder of the registered Service, and unregistration keeps the registration when the registry could not be fully restored

### Removed
- The Job Object mechanism, which never worked (assignment always failed with access denied). Behavior is unchanged
- The unused IPC command `CMD_SET_LOG_ENABLED` (10). The number stays reserved

### Upgrading
- **From v1.1.x**: close the Manager, stop the service (`sc stop UnLeafService` in an administrator command prompt), overwrite `UnLeaf_Service.exe` and `UnLeaf_Manager.exe`, then start the service again (`sc start UnLeafService`). No re-registration is needed. The registry manifest is converted to the new format automatically
- **Going back to v1.1.x**: press "Unregister" in the v2.0.0 Manager first. v1.1.x cannot read the new manifest format

## [1.1.9] - 2026-10-01

### Fixed
- **Manager's live log showed nothing in DEBUG mode**: the live-log display filter added in v1.1.8 (to hide routine INFO-level noise) unconditionally hid every DEBUG-level line, regardless of whether the user had opted into verbose logging via `UnLeaf.ini [Logging] LogLevel=DEBUG`. `UnLeaf.log` itself was never affected — DEBUG lines were written correctly (698 confirmed on a real machine) — only the Manager's live view suppressed them. DEBUG is off by default and only appears at all once a user explicitly enables it, so reaching the display filter already proves it was asked for; DEBUG lines are now always shown
- **`UnLeaf_Service.exe` / `UnLeaf_Manager.exe` reported version `1.0.0.0`**: the `FILEVERSION`/`ProductVersion` resource fields were never updated past their original placeholder value, even though the `FileVersion` string on the Manager side had been kept in sync manually since v1.1.7. Both `.rc` files now share one header (`resources/version.h`), so a version bump updates both binaries' file properties from a single place going forward

### Changed
- **Live log label now follows the UI language**: "ライブログ (Live Log):" was a bilingual string hardcoded since before the v1.1.7 localization pass and never localized. It's now `Strings`-driven ("ライブログ:" / "Live Log:"), matching every other label. The live log's display area itself (column headers, toggle, context menu, exported/shown log content) is unaffected and stays English-fixed as before — only this one label changes with the language switch
- **Config files consolidated back into one**: the Manager's language preference used to live in its own file, `manager_language.txt`, entirely separate from `UnLeaf.ini`. It's now stored as `UnLeaf.ini [Manager] Language=ja`/`en`, alongside the Manager's other persisted state (window position, log column order). Existing installs migrate automatically: on first run, if the old file is found and `UnLeaf.ini` has no `Language=` yet, its value is copied into `UnLeaf.ini` and the old file is deleted — nothing to do manually, and no language reset

### Notes
- No changes to `UnLeaf_Service.exe`'s EcoQoS-override or process-monitoring logic. Manager-only release

## [1.1.8] - 2026-09-27

### Fixed
- **Service crash loop caused by a circular parent-PID chain in `InitialScan`**: `collectDescendants` in `EngineCore::InitialScan()` recursed over `th32ParentProcessID` links with no visited check. Toolhelp does not validate parent PIDs, so when a target's exited parent's PID is reused by one of the target's own children, the links become circular and the recursion never ended — the engine thread overflowed its 1 MB stack (~7,100 frames, `0xC00000FD`) and the service terminated. `InitialScan` also runs every 20 s in NORMAL mode, so this appeared after hours to days of uptime, and because the process table is unchanged after the SCM restart, the service crashed again 3–5 s after starting. A per-root visited set (root included) now stops the walk; results and order are identical to before for acyclic input, and descendants reachable through a cycle are collected exactly once. The ETW detection path is unaffected
- **Stale ETW session from a crashed instance silently blocked event delivery after restart**: UnLeaf is a single-instance service, so an `UnLeafProcessMonitor_<pid>` ETW session other than our own is always left over by a previous instance that exited without calling `Stop()` (e.g. the stack-overflow crash above). With Fast Startup enabled such a session survives a normal shutdown and only a full reboot clears it, so every subsequent restart hit the same conflict: the new session was created successfully but never received a callback, tripped `Cold-dead detected` ~4 minutes later, and fell back to `DEGRADED_ETW` (confirmed on a real machine: manually stopping the orphaned session and restarting the service made event delivery start within 1 second). `ProcessMonitor::Start()` now stops any `UnLeafProcessMonitor_*` session other than its own before starting a new one. Verified in an elevated lab session (decoy sessions created/stopped correctly, own and unrelated sessions untouched) and via a non-elevated console run (no regression: gracefully no-ops without privilege, as before)

### Changed
- **Manager live log shows far fewer lines (display only)**: Technical INFO messages that users cannot act on — the 30-minute `VerifyAndRepair` check (59% of a real log), service/ETW/IPC start-up plumbing, config reload internals, and DEBUG lines — are no longer shown in the Manager's live log. Errors/warnings are always shown; the known ETW alerts are reworded in plain English (e.g. `ETW: Cold-dead detected …` → `Process monitoring is not responding - restarting it`), and unknown alerts and unknown INFO lines stay visible. On a real 1,355-line log, 243 lines (18%) are displayed. `UnLeaf.log` is unchanged and still contains every line for diagnostics. Manager-only change (`log_display_policy.h`); no layout, font or engine change

### Documentation
- Documented why the built-in `CrashDump` MiniDump can be 0 bytes (it runs inside the crashed process, so stack exhaustion / heap corruption break it) and added the recommended Windows Error Reporting **LocalDumps** setup for `UnLeaf_Service.exe` (Engine spec §11.6, README FAQ). Corrected the previous statement that both dumps are always produced. No code change to the crash handler

---

## [1.1.7] - 2026-08-31

### Added
- **Manager UI localization (Japanese/English)**: New `Strings` class (`src/manager/strings.h/.cpp`) loads UI text from JSON source files (`resources/strings/strings_ja.json` / `strings_en.json`, 43 keys) that are embedded into a generated C++ header at build time via `scripts/gen_strings.ps1` — no runtime file I/O. Initial language is detected from the OS locale (Japanese if the locale starts with `ja`, otherwise English) and the user's choice is persisted to `manager_language.txt` (independent of `UnLeafConfig`/INI)
- **Basic menu bar**: `src/manager/menu_bar.h/.cpp` adds `File > Exit` and `Settings > Language` (Japanese/English, current language checked). Help/About and other menu items are deferred to a future change
- **Button-only styled font for English**: A dedicated auto-fit font (`fonts_.btnFit`) is shared by the 5 owner-drawn buttons. When displaying English, the font family falls back through `Bahnschrift` → `Segoe UI Variable Display` → `Segoe UI` (all Windows-standard, existence-checked via `EnumFontFamiliesExW`); Japanese continues to use Yu Gothic UI. The size is capped at the same size as the general body text (`fonts_.normal`, 12pt) rather than growing to fill the button box, and only shrinks if the translated text would otherwise be clipped

### Changed
- Layout is now fully invariant across languages and startup locales: `ComputeLayoutMetrics()` and `MeasureButtons()` measure text using a fixed reference font (Yu Gothic UI, created and destroyed on the spot) instead of the language-following fonts, so layout math never depends on which language is displayed. The target-process `LISTBOX` gained `LBS_NOINTEGRALHEIGHT` to stop the OS from auto-snapping its height to a font-dependent multiple
- `fonts_.logToggle` was split out from `fonts_.sm` so the "Log Output" toggle is fully decoupled from the language-following font group

### Notes
- Out of scope for localization/font changes by design: the live log section (label, column headers, `hwndLogToggle_`, right-click context menu, export file filter) and the window title/tray tooltip ("UnLeaf Manager", brand name) — all remain exactly as before, in Yu Gothic UI, regardless of language
- No changes to `UnLeaf_Service.exe` (Engine). Manager-only release. See `docs/Manager_Specification.md` §4.4 and §G for implementation detail

---

## [1.1.6] - 2026-06-12

### Added
- **SCM Recovery Actions**: `ServiceController::InstallService()` now configures Windows SCM failure-recovery actions via `ChangeServiceConfig2W(SERVICE_CONFIG_FAILURE_ACTIONS)`. On the first crash the service restarts after 10 s, second crash after 30 s, third and all subsequent crashes after 60 s (`dwResetPeriod = 86400 s` resets the failure counter once per day). `SERVICE_FAILURE_ACTIONS_FLAG` with `fFailureActionsOnNonCrashFailures = FALSE` ensures that normal stops (Manager Stop button, OS shutdown) do not trigger recovery. Actions are applied on both fresh install and update of an existing service. Log output: `[SERVICE] Recovery actions configured` (new install) or `[SERVICE] Existing service detected; recovery actions refreshed` (existing service). On failure: `[SERVICE] Failed to configure recovery actions (error=XXXXX)`

---

## [1.1.5] - 2026-05-04

### Fixed
- **ETW `MatchAnyKeyword=0x30` excluding all events on Windows 11 Build 26200**: `Microsoft-Windows-Kernel-Process` provider emits events with `keyword=0` on this build; any non-zero `MatchAnyKeyword` (including `0x30` PROCESS|THREAD) silently excluded all callbacks, causing persistent `DEGRADED_ETW` mode. Changed to `MatchAnyKeyword=0` to restore normal ETW delivery

### Changed
- ETW buffer constants expanded: `ETW_BUFFER_SIZE_KB` 64→128 KB, `ETW_MIN_BUFFERS` 4→8, `ETW_MAX_BUFFERS` 32→64 (accommodates high event volume with `MatchAnyKeyword=0`)
- ConsumerThread diagnostic logging added: `OpenTraceW` handle value, `ProcessTrace` enter/exit with elapsed ms, first-callback receipt confirmation, first event keyword/eventId — all aid post-hoc ETW failure analysis
- `firstCallbackLogged_` per-session atomic flag: reset to `false` in `Start()` after `EnableTraceEx2` succeeds; accurately tracks whether the current session has delivered any callback
- `ResolveProcessPath`: suppressed `error=31` (ERROR_GEN_FAILURE, system processes) and `error=87` (ERROR_INVALID_PARAMETER, already-exited processes) from `QueryFullProcessImageNameW` debug output; unknown errors only
- Log level normalization: `OpenTraceW handle=` / `ProcessTrace enter` / `ProcessTrace exited` downgraded ALERT→INFO; `Lost event detected` downgraded ALERT→DEBUG (confirmed structural noise at ~1/sec on this platform)
- Lost event DEBUG log rate-limited: `lastLostLogTime_` (atomic ULONGLONG) 60-second debounce added to `EVENT_TRACE_TYPE_LOST_EVENT` handler; at most 1 log line per minute — structural ~1/sec noise was flooding DEBUG output and burying other diagnostics. Time-series observability maintained at lower frequency
- `etwLost=N` field added to `[DIAG]` log: `lastDiagLostCount_` snapshot tracks lost event count per DIAG interval; delta value emitted each tick. Enables burst/spike detection and rate-trend analysis from log review

---

## [1.1.4] - 2026-05-01

### Fixed
- **ETW callback blocking crash (ACCESS VIOLATION — INVALID_PROCESSTRACE_HANDLE)**: `OnProcessStart` was directly calling `ApplyOptimization` on the ETW consumer thread, causing `AssignProcessToJobObject` (and other OS calls) to block for up to 9 minutes when Chrome's sandbox job object management competed with UnLeaf's job assignment. This blocked `consumerThread_.join()`, which in turn blocked `EngineControlLoop`. On the second ETW restart, the stale `INVALID_PROCESSTRACE_HANDLE` value was dereferenced, producing an ACCESS VIOLATION at RVA 0xFA11. Root fix: `OnProcessStart` now enqueues an `ETW_PROCESS_START` request and returns immediately; all heavy OS calls are executed on `EngineControlLoop`

### Changed
- `OnProcessStart`: replaced direct `ApplyOptimization` call with `EnqueueRequest(ETW_PROCESS_START)`. ETW callback thread now performs only atomic/read-only checks (`IsTargetName`, `IsTrackedParent`, `HasPathTargets`) and returns within μs
- `EnforcementRequest` struct: added `parentPid`, `imageName`, `imagePath` fields and an `ETW_PROCESS_START`-specific constructor. Existing `(DWORD, EnforcementRequestType, uint8_t)` constructor unchanged
- `DispatchEnforcementRequest`: added `ETW_PROCESS_START` branch before `trackedProcesses_.find`, handling new-process detection outside any lock (as `ApplyOptimization` acquires `trackedCs_` internally)
- `queueCs_`: added design-contract comment `// ZERO-I/O, no blocking — deque ops only`

---

## [1.1.3] - 2026-04-28

### Fixed
- `ScanRunningProcessesForMissedTargets`: force-reset `lastScannedPid_=0` when a full scan completes (pass1 natural end or pass2 done), so the next tick always restarts from PID 0. Prevents low-PID targets (e.g. early-launched chrome.exe) from being permanently starved when a short-lived high-PID process causes the round-robin to pin at the top of the PID space

### Changed
- **`PERIODIC_FULL_SCAN_INTERVAL` 60 s → 20 s**: Root-requirement fix — "disable EcoQoS" must be guaranteed regardless of ETW state. During ETW cold-dead (up to 4 min before detection), new Chrome processes are now caught within ≤ 20 s instead of ≤ 60 s. CPU impact: ~0.007 % additional (ToolHelp32 scan 1–5 ms × 3/min); no memory increase (snapshot released per call)
- **`DEGRADED_SCAN_INTERVAL` 30 s → 20 s**: Reduces EcoQoS detection delay in `DEGRADED_ETW` mode from 30 s to 20 s
- **ETW stall detection extended to 2-trigger + 3-state machine**: Hot stall (eventCount ≥ 100, delta = 0) is supplemented by **cold-dead detection** (eventCount = 0 for `ETW_COLD_DEAD_THRESHOLD_MS` = 240 s after service start or last restart). `IsHealthy()` misses cold-dead because `ControlTrace(QUERY)` succeeds even when the session delivers no events; this block compensates. After restart, engine enters `EtwState::VERIFYING_RECOVERY` and waits up to `ETW_RECOVERY_VERIFY_MS` = 30 s for eventCount to increase. Two consecutive timeouts → `DEGRADED_ETW`. `etwVerificationBaseCount_` fixes the baseline immediately after `Start()` to avoid false-positive comparison against pre-restart counts
- **`HasAnyTargetRunning()`**: added `trackedProcesses_` fast-path check before `Toolhelp32Snapshot` fallback, reducing overhead when targets are already tracked

### Added
- **`bool RestartETW()`** private helper: consolidates `ProcessMonitor.Stop() → Sleep(50 ms) → Start()` + state update (`etwState_`, `etwVerificationBaseCount_`, `etwRestartVerificationDeadline_`) into one call. `Sleep(50)` guards against ETW session teardown race
- **`EtwState` enum** (`HEALTHY` / `VERIFYING_RECOVERY` / `DEGRADED`): explicit 3-state machine replacing implicit `etwRestartVerificationDeadline_ > 0` check. Phase A (verification) is isolated from Phase B (fault detection) via `else` branching to prevent restart racing
- **`[DIAG]` log enhancement**: `etwEvents=N` field appended to the existing 60-second `[DIAG]` diagnostic line, enabling post-hoc verification of ETW delivery health
- New constants: `ETW_COLD_DEAD_THRESHOLD_MS = 240000`, `ETW_RECOVERY_VERIFY_MS = 30000`
- `static_assert(ETW_COLD_DEAD_THRESHOLD_MS > ETW_RESTART_COOLDOWN_MS)` to ensure cold-dead threshold exceeds cooldown guard

---

## [1.1.2] - 2026-04-11

### Fixed
- `jobObjects_` entries not erased on process exit, causing Windows Job Object handle accumulation (~9 MB / 41 hours). Added `jobObjects_.erase(pid)` under `jobCs_` at the end of `RemoveTrackedProcess()`, after all wait/timer teardown and outside `trackedCs_` to preserve `jobCs_ → trackedCs_` lock order

### Changed
- `ParseProcessStartEvent`: replaced per-call `std::vector<BYTE>` allocations with `thread_local` reusable buffers (`s_tdhBuffer`, `s_propBuffer`). Capacity grows on demand and never shrinks, eliminating repeated heap alloc/free per ETW event. Added `#ifdef _DEBUG` check for abnormal buffer growth (> `MAX_TDH_BUFFER * 2`)
- `ProcessMonitor` ctor / `Start()` / `Stop()`: replaced `std::wstringstream` with `std::to_wstring()` at 4 log sites to reduce heap fragmentation
- `engineControlThreadId_` changed from `DWORD` to `std::atomic<DWORD>` for cross-thread visibility guarantee. `EngineControlLoop` uses `store(..., relaxed)` at entry and exit. Debug asserts in `RemoveTrackedProcess`, `RefreshJobObjectPids`, `ProcessPendingRemovals` use `load(..., relaxed)` for deterministic misuse detection
- `EngineCore::Start()`: added `HeapSetInformation(GetProcessHeap(), HeapOptimizeResources, ...)` to encourage the process heap to decommit idle pages more aggressively (Windows 8.1+, best-effort). Reduces Private Working Set growth from heap fragmentation over long runs. Verified: ~5x improvement in Private Bytes growth rate (3.78→6.26 MB over 6.5h vs 3→15.5 MB previously)

---

## [1.1.1] - 2026-04-09

### Changed (§9.15 ProcessMonitor 堅牢性強化)
- `IsHealthy()` を 3 段判定に再設計: (1) ウォームアップ猶予 120s (2) lost event デルタ閾値チェック (3) `ControlTraceW(QUERY)` によるセッション生存確認 (1s キャッシュ)。idle (正常な無イベント) と ETW セッション死を区別する
- `instance_` を `std::atomic<ProcessMonitor*>` に変更。`EventRecordCallback` でローカル `self` にスナップショットし TOCTOU を排除。acquire/release ペアリング
- `Stop()` を `stopMtx_` で保護し ETW シャットダウン契約 (5 ステップ順序: `stopRequested_` → `CloseTrace` → `ControlTrace(STOP)` → `join` → `instance_ clear`) を厳密化。IPC スレッドの `IsHealthy()` との race を排除
- `ParseProcessStartEvent` の文字列プロパティ読み取りを `propSize` 上限の bounded copy に置換。非終端 TDH ペイロードによる領域外読み (AV リスク) を排除。未知 `InType` はスキップ
- `Start()` で `eventCount_` / `lostEventCount_` / `lastEventTime_` / `startTime_` / `lastCheckedLost_` / `cachedTraceAlive_` を明示リセット。再起動後の残留状態汚染を防止
- `ControlTraceW(STOP)` の戻り値を検査。`ERROR_SUCCESS` / `ERROR_MORE_DATA` / `ERROR_WMI_INSTANCE_NOT_FOUND` 以外は `LOG_DEBUG` で記録
- `Stop()` 時に `cachedTraceAlive_` / `lastTraceCheckTime_` をクリアし、次回 `Start()` 後の stale "alive" を防止

### Added (CrashDump opt-in — Phase 2)
- `src/common/crash_handler.{h,cpp}` 新設: `SetUnhandledExceptionFilter` + `MiniDumpWriteDump(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory)` ベースの未処理例外ハンドラ。既定無効、`[Logging] CrashDump=1` で opt-in
- 出力先: `<install dir>\crash\UnLeaf_Service_YYYYMMDD_HHMMSS.sss.dmp` (ポータブル方針堅持)
- `UnLeafConfig::IsCrashDumpEnabled()` + `crashDumpEnabled_` メンバ追加
- `SetUnhandledExceptionFilter` の戻り値 (旧フィルタ) を install 時に取得し、非 null のみ `LOG_DEBUG` で記録。crash 時チェインは行わず `EXCEPTION_CONTINUE_SEARCH` で WER に委譲
- `dbghelp.lib` リンク + `/Zi /DEBUG /OPT:REF /OPT:ICF` で PDB 常時出力

---

## [1.1.0] - 2026-03-30

### Changed (§9.00〜§9.09 メモリ安定化・長期稼働品質改善)
- `trackedProcesses_` ハード上限 (`MAX_TRACKED_PROCESSES=2000`) 到達時に `SelectEvictionCandidate()` で zombie 優先・最古優先の退避候補を選出し `pendingRemovalPids_` 経由で `RemoveTrackedProcess()` に委任 — Timer/WaitContext リークを防止 (§9.00)
- eviction 内の `trackedProcesses_.erase` / `waitContexts_.erase` を削除 — `RemoveTrackedProcess()` 一元管理に統一、TrackedCs_ 保持中の erase 禁止 (§9.02)
- `evictionCounter` 無条件インクリメント + `forceEvict` (size ≥ MAX+32 で全 excess を一括退避)、burst drain は `SelectEvictionCandidates()` で N 件を1パス収集 (§9.03/§9.07/§9.08)
- `pendingRemovalPids_` saturation 時の `pop()` を廃止 — `LOG_ALERT` のみ出力し push を継続（eviction 作業ドロップ禁止）(§9.06/§9.09)
- `ProcessPendingRemovals()` に `MAX_DRAIN_PER_TICK=256` 制限を追加 — tick 毎の処理量を平準化、残留時は `SetEvent` で次 tick を自動スケジュール、backlog > 8192 で `LOG_ALERT` (§9.09)
- `ProcessEnforcementQueue()` / `HandleSafetyNetCheck()` の PMR arena を `#ifdef _DEBUG` ガードから常時有効化 — Release でも PMR fallback を `LOG_INFO` で検出 (§9.01/§9.05)
- `SelectEvictionCandidates()` 内部一時変数 (`picked`・`aged`) を PMR arena (16KB stack buffer) に移行、`partial_sort` 最適化、safety cap 追加 (§9.08/§9.09)
- `Logger::WriteMessage()` をスタックバッファ (2048 bytes) で書き込み — 通常パスのヒープ割当ゼロ (§9.00)

### Added (§9.00〜§9.09)
- `CountingResource` / `IsCSHeldByCurrent` / `SelectEvictionCandidates` を anonymous namespace に一元定義 — ODR 違反なし、ヘッダ変更不要 (§9.05/§9.07)
- `SelectEvictionCandidate()` 先頭に DEBUG ASSERT (`IsCSHeldByCurrent`) 追加 — `trackedCs_` 保持義務を実行時検証 (§9.07)
- `pendingRemovalPids_` backlog の3段階ログ: 50% → `LOG_INFO`、75% → `LOG_ALERT`、overflow → `LOG_ALERT` (§9.04/§9.09)

### Changed (§9.10 RegistryPolicyManager v5)
- RegistryPolicyManager を全面再設計: IFEO (exe 名単位) と PowerThrottle (パス単位) を分離管理。per-entry state machine (APPLYING→COMMITTED)、lock-free Treiber stack、`policyCs_` ZERO I/O、`ifeoRefCount_` 参照カウント
- マニフェスト形式を v5 に更新: `[IFEOPolicies]` + `[PowerThrottlePolicies]` の2セクション構成
- `SaveManifestAtomic()`: temp file + `FlushFileBuffers` + `MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH)` で原子的更新。`stateVersion_` による snapshot 整合性チェック付き
- `VerifyAndRepair()` (30分間隔): registry/memory 不整合を自動修復
- `IsCanonicalPathImpl` + `UNLEAF_ASSERT_CANONICAL` マクロで正規化済みパスを実行時検証
- LRU キャッシュ (list + unordered_map) で EngineCore 側の重複 ApplyPolicy を排除

### Fixed (§9.11 CPU 暴走対策)
- `ProcessPendingRemovals` の無条件 `SetEvent(hWakeupEvent_)` による CPU 96.9% 暴走を修正。`hasRemaining` フラグを lock 内で取得し、SetEvent を lock 外で条件付き実行
- 全 push サイト (P1: OnProcessStop, P2: Zombie detection, P3: Eviction) を `wasEmpty` パターンに統一
- EngineControlLoop にスピン検知を追加 (連続 10,000 wakeup 超で `[SPIN DETECTED]` ログ + 1ms sleep)

### Added (§9.12 プロアクティブポリシー生成)
- `ApplyProactivePolicies()`: Initialize / HandleConfigChange 時に config 全エントリへポリシー適用。リアクティブ→プロアクティブへアーキテクチャ移行
- `ApplyIFEOOnly()`: name-only target の IFEO プロアクティブ適用
- `ReconcileWithConfig()`: config から除外されたエントリの自動削除。`stateVersion_` CAS による race condition 防止
- `HasPolicy()` + ETW フォールバック: `ApplyOptimizationWithHandle` でプロアクティブ適用失敗時に `ApplyPolicy` をリカバリ呼び出し
- `FileExistsW()`: パス存在確認。存在時は IFEO + PowerThrottle、不在時は IFEO のみ適用

### Fixed (§9.14 name-only ターゲット PowerThrottle 遅延適用バグ)
- `ApplyOptimizationWithHandle` に name-only / path-based 分岐を追加: `targetNameSet_` に登録された name-only ターゲット (例: `chrome.exe=1`) は `HasPolicy()` ゲートをバイパスし、resolvedPath が取得できた時点で即座に `ApplyPolicy()` を呼び出す。これによりサービス起動後に起動したプロセスに PowerThrottle レジストリポリシーが適用されない問題を解消
- `TrackedProcess` に `needsPolicyRetry` フラグを追加: ETW コールバック時点で `QueryFullProcessImageNameW` が失敗 (イメージマッピング未完了) した場合に `true` を設定
- SafetyNet (10s) にポリシー回復ロジックを追加: `needsPolicyRetry = true` のプロセスに対し ResolveProcessPath を再試行し、パス取得成功時に `ApplyPolicy` を呼び出して `fullPath` と `needsPolicyRetry` を更新
- SafetyNet PMR arena を 4 KB → 8 KB に拡張 (PolicyRetryInfo ベクタ分を確保)
- 診断ログ追加: `ResolveProcessPath` 失敗時 / `ApplyOptimization` パス解決失敗時 / `ApplyOptimizationWithHandle` 空パス遅延ログ (`[DIAG]` タグ)

### Changed (§9.13 CanonicalizePath 正規化統一)
- `ResolvePathByHandle` を完全廃止し `CanonicalizePath` (`GetFullPathNameW` ベース、ファイル存在不要) に置換
- `CanonicalizePath` を `types.h` に free function として配置 (EngineCore・RegistryPolicyManager 双方から利用)
- `GetFullPathNameW` 2段階呼び出し (動的バッファ) で MAX_PATH 制限を撤廃
- `policyMap_` の全キー生成・検索を `CanonicalizePath` に統一。`NormalizePath` はフォールバック/ログ用途に限定
- 設計契約コメント (DESIGN CONTRACT / DO NOT) を `engine_core.cpp`, `registry_manager.cpp`, `registry_manager.h` に追加

### Fixed/Added (§9.14 Rev.17 ServiceEngine メモリ増加対策)
- `enforcementQueue_` (std::queue) を `criticalQueue_` + `nonCriticalQueue_` (各 std::deque) に分離。CRITICAL = ETW_THREAD_START 以外の全型; NON-CRITICAL = ETW_THREAD_START (SOFT_LIMIT=4096 でドロップ可)。TOTAL_LIMIT=8192 絶対保証を static_assert で強制
- nonCritical 空 + TOTAL_LIMIT 到達時の CRITICAL-to-CRITICAL eviction 追加 (全喪失より最古破棄を優先)
- `ENFORCEMENT_CRITICAL_PER_TICK=512` バースト制限: 1 tick 最大 512 件の CRITICAL 処理; 残件は次 tick へ継続
- `ScheduleDeferredVerification` 修正: `std::exchange` + `INVALID_HANDLE_VALUE` 同期待機で旧タイマーハンドル・コンテキストリークを根絶
- `EnqueuePendingRemoval` を CAS ベース `pendingQueueSize_` 上限ガード (MAX=512) に置換。overflow 時: `pendingOverflowFlag_` をセットしノードを delete (サイレントリークなし)
- `DrainPendingRemovals` を RAII `NodeGuard` (インライン struct) に置換: `~NodeGuard() noexcept` がスコープ終了時に `fetch_sub + delete` を保証。re-enqueue ループを廃止 — PendingRemoval 線形増大の主因を排除
- `ConsumePendingOverflowFlag()` + `HandleSafetyNetCheck` 内即時 `VerifyAndRepair` パスを追加 — overflow リカバリを ≤10秒で保証
- `ScanRunningProcessesForMissedTargets(maxScan)` 追加: `std::max` 単調増加保証付き `lastScannedPid_` による2パスラウンドロビン。スナップショット順序変動による永続的な枯渇を防止
- SafetyNet デュアルトリガー追加: CRITICAL drop 差分検出 + 30秒バックストップ (`SAFETY_SCAN_BACKSTOP_MS`) — ETW カーネルレベルのサイレントドロップにも対応
- `ReconcileWithConfig` 先頭で `ifeoRefCount_` を `policyMap_` から完全再構築 — config リロード間の参照カウントドリフトを防止
- `trackedProcesses_` 退避ロジック簡略化: 上限到達時は常に最大 16 件/挿入を選出して即処理 (period-skew カウンタを削除)
- insert 直後に `errorLogSuppression_` サイズを即キャップ (SUPPRESSION_MAX_SIZE/2) — TTL クリーンアップ間のマップ増大を抑制
- `PerformPeriodicMaintenance` に 60秒 `[DIAG] crit= nc= pending= drop= critDrop= critEvict= recovered= tracked=` 診断ログを追加

---

## [1.0.3] - 2026-03-25

### Fixed
- Log rotation 2nd-cycle crash: `CheckRotation()` called `Log()` internally, causing `Log() → WriteMessage() → CheckRotation() → Log()` infinite recursion → stack overflow when rotation failed. Resolved by making `CheckRotation()` a pure function returning `RotationResult`; all diagnostic output routed through `SafeInternalLog()` which writes directly via `WriteFile` without re-entering `CheckRotation()`
- Log rotation 2nd-cycle rename failure: `MoveFileExW(REPLACE_EXISTING)` fails when Manager holds an open handle to `UnLeaf.log.1` — Windows NTFS marks the destination for deletion but keeps the directory entry occupied until all handles close. Replaced with `SetFileInformationByHandle(FileRenameInfoEx, FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS)` for atomic directory-entry replacement regardless of open handles
- `FlushFileBuffers` failure now aborts rotation and closes `fileHandle_` — prevents infinite retry spin on the next write cycle
- `WriteFile` failure in `WriteMessage()` now disables further logging (`enabled_ = false`) to prevent I/O error loops
- Log sequence reversal after rotation: Manager's stale handle check ran **after** `WriteFile`, so the first write post-rotation landed in the already-renamed `UnLeaf.log.1`, making its timestamp newer than the first line of `UnLeaf.log`. Fixed by moving the stale check to **before** `WriteFile` in `WriteMessage()`; added `Global\UnLeafLogRotated` named event (auto-reset) so Service signals Manager immediately on successful rotation rather than waiting up to 100 writes for the counter fallback

### Added
- `RotationResult` struct: `CheckRotation()` returns `{ triggered, success, mutexFailed, error }` — no logging inside; caller decides action
- `SafeInternalLog()`: writes rotation meta-messages directly to `fileHandle_` without rotation check or callback; acquires `cs_` internally; falls back to `OPEN_ALWAYS` if handle is `INVALID`
- `RotationMutexGuard` RAII: acquires `Global\UnLeafLogRotation` on construction, releases on destruction — eliminates manual `ReleaseMutex` on all return paths
- `ScopedHandle` for rename handle: `hRename` is `ScopedHandle` via `MakeScopedHandle()` — handle leak impossible on any return path
- `GetLastError()` captured immediately after each API failure into a local variable — prevents value corruption by intervening calls
- On rename failure, `fileHandle_` restored immediately in `CheckRotation()` to avoid `OPEN_ALWAYS` churn on every subsequent write
- `hRotationEvent_` (`Global\UnLeafLogRotated`, auto-reset): Service sets on successful rotation; Manager polls with `WaitForSingleObject(..., 0)` before each write to detect stale handles immediately

---

## [1.0.2] - 2026-03-16

### Fixed
- ETW buffer configuration made explicit: `BufferSize=64KB`, `MinimumBuffers=4`, `MaximumBuffers=32`, `FlushTimer=0` (real-time consumer mode)
- ETW zombie session cleanup: stale sessions with the same name are stopped before `StartTraceW` to prevent `ERROR_ALREADY_EXISTS`
- `RefreshLogDisplay`: initial `endPos` now obtained via `EM_GETTEXTLENGTHEX(GTL_NUMCHARS)` instead of `GetWindowTextLengthW` — eliminates per-line position skew caused by `\r\n` expansion

### Added (2026-03-16)
- ETW lost event detection: `EVENT_TRACE_TYPE_LOST_EVENT` opcode handled in callback; LOG_ALERT emitted with cumulative count on buffer overflow
- Window position and size persistence: saved to `[Manager]` section of `UnLeaf.ini` on `WM_DESTROY`, restored on startup with off-screen guard (`MonitorFromPoint(MONITOR_DEFAULTTONULL)`)
- Virtual ListView live log display: RichEdit replaced with a custom virtual ListView + Owner-Draw renderer; eliminates auto-scroll stall and blank-line artifacts under high log volume
- `LogEngine` / `LogQueue`: new log management infrastructure in `src/manager/`; `LogQueue` accumulates log lines with thread-safe wake-up; `LogEngine` drives the log thread and dispatches lines to both the file logger and the UI via `UICallback` registration — resolves [LIVE-2] Manager operation log persistence

---

## [1.0.1] - 2026-03-09

### Fixed
- `DeleteTimerQueueTimer` moved before `trackedCs_` acquisition to eliminate lock-held invocation (all 5 sites)
- `DrawButton` GDI object restore fixed: old font now explicitly restored via `SelectObject`
- `ToggleSubclassProc` null check added
- Windows version log display corrected: Windows 11 now shows `Windows 11 (Build XXXXX)` instead of `Windows 10.0 (Build XXXXX)` — hybrid detection (build threshold `>= 22000` for major=10, major fallback for Windows 12+)

### Added
- Engine decision logic extracted to `src/engine/engine_logic` (pure C++, no Win32 dependency)
- `EnginePolicy` struct introduced to centralize timing constants, decoupled from `engine_core`
- Unit tests expanded: 72 → 104 cases (`test_engine_logic`: 32, `test_engine_policy`: 2 added)
- GitHub Actions CI: automatic build + ctest on push / pull_request
- CI cache path optimized to `build/_deps` (FetchContent dependencies only, improved hit rate)
- `DrawToggleSwitch()` GDI+ initialization replaced with `GdipGuard` RAII struct — ensures `GdiplusShutdown()` on process exit

---

## [1.0.0] - 2026-03-06

Initial release.

### Features
- Event-driven EcoQoS optimizer using ETW (Event Tracing for Windows)
- 3-phase adaptive control: AGGRESSIVE → STABLE → PERSISTENT
- 5-layer EcoQoS policy enforcement (NT API + Win32 API + Registry)
- Named Pipe IPC with DACL (SYSTEM + Administrators only)
- Win32 GUI Manager with dark theme (GDI+)
- 72 unit tests (GoogleTest)
- Zero CPU usage at idle (`WaitForMultipleObjects(INFINITE)`)
- Memory footprint: ~15 MB
