# UnLeaf Engine 開発者仕様書

> **対象バージョン**: v2.0.0 (C++ Native)
> **最終更新**: 2026-12-16
> **対象読者**: 本プロジェクトの保守・拡張を行う開発者
> **CI**: GitHub Actions による自動ビルド・ユニットテスト検証を push / pull_request 毎に実施。

---

## 目次

- [第1部: 概要設計 (Overview Design)](#第1部-概要設計-overview-design)
  - [1. システム概要](#1-システム概要)
  - [2. アーキテクチャ全体像](#2-アーキテクチャ全体像)
  - [3. EcoQoS 解除の全体処理フロー](#3-ecoqos-解除の全体処理フロー)
- [第2部: 基本設計 (Basic Design)](#第2部-基本設計-basic-design)
  - [4. EngineCore 基本設計](#4-enginecore-基本設計)
    - [4.5 EnginePolicy 構造体](#45-enginepolicy-構造体)
  - [5. 3フェーズ適応制御](#5-3フェーズ適応制御)
  - [6. EcoQoS 無効化 (PulseEnforce)](#6-ecoqos-無効化-pulseenforce)
  - [7. ProcessMonitor (ETW)](#7-processmonitor-etw)
  - [8. IPCServer](#8-ipcserver)
  - [9. 設定管理 (UnLeafConfig)](#9-設定管理-unleafconfig)
  - [10. RegistryPolicyManager](#10-registrypolicymanager)
  - [11. ログシステム](#11-ログシステム)
- [第3部: 詳細設計 (Detailed Design)](#第3部-詳細設計-detailed-design)
  - [12. EngineCore 詳細設計](#12-enginecore-詳細設計)
  - [13. メモリ管理・ライフタイム管理](#13-メモリ管理ライフタイム管理)
    - [13.5 engine_logic 純粋ロジックモジュール](#135-engine_logic-純粋ロジックモジュール)
  - [14. 同期・排他制御](#14-同期排他制御)
  - [15. エラー処理・自己修復](#15-エラー処理自己修復)
  - [16. Job Object 管理 (廃止)](#16-job-object-管理-廃止)
  - [17. セキュリティ](#17-セキュリティ)
- [付録](#付録)
  - [A. 定数一覧](#a-定数一覧)
  - [B. IPC コマンド一覧](#b-ipc-コマンド一覧)
  - [C. レジストリキー一覧](#c-レジストリキー一覧)
  - [D. クリティカルプロセス保護リスト](#d-クリティカルプロセス保護リスト)
  - [E. 将来予定 (v2.0.0 より後)](#e-将来予定-v200-より後)
  - [F. 変更履歴 (Changelog)](#f-変更履歴-changelog)

---

# 第1部: 概要設計 (Overview Design)

## 1. システム概要

### 1.1 目的

UnLeaf は、Windows 11 の **EcoQoS (Efficiency Mode)** がユーザー指定のプロセスに自動適用されることを防止する Windows サービスである。EcoQoS は CPU のエネルギー効率を優先するため、ゲームやクリエイティブ系アプリケーションの性能を低下させる場合がある。UnLeaf はこの挙動を検知し、即座に解除することで、指定プロセスのパフォーマンスを維持する。

### 1.2 解決する課題

| 課題 | UnLeaf の対応 |
|------|-------------|
| OS がバックグラウンドプロセスに EcoQoS を自動適用する | ETW イベント駆動でリアルタイム検知・即時解除 |
| スレッド生成時に EcoQoS が再適用される | ETW Thread Start イベントで即座に再解除 |
| SetProcessInformation だけでは OS に上書きされる | 5 層の解除 (バックグラウンドモード解除 + NT API または Win32 API + 優先度 + スレッド単位。対象にはレジストリのポリシーも §6.1) |
| 監視ポーリングによる CPU 負荷 | イベント駆動アーキテクチャで待機時 CPU 使用率 ≈ 0% |
| プロセス起動検知の遅延 | 低遅延の ETW セッションで、起動の通知が中央値 約 20〜30ms で届く (§7.1) |

### 1.3 動作環境

| 項目 | 要件 |
|------|------|
| OS | Windows 10 / Windows 11 (Build 22000+) |
| 権限 | SYSTEM アカウント (Windows サービスとして動作) |
| 依存 | ntdll.dll, advapi32.lib, tdh.lib |
| アーキテクチャ | x64 |
| ランタイム | C++17, MSVC (Visual Studio 2022 以降) |

### 1.4 用語定義

| 用語 | 説明 |
|------|------|
| **EcoQoS** | Windows 11 で導入された電力効率化機能。プロセスの CPU パフォーマンスを制限する |
| **Power Throttling** | EcoQoS の内部名。`PROCESS_POWER_THROTTLING_STATE` 構造体で制御される |
| **ETW** | Event Tracing for Windows。カーネルレベルのイベント通知メカニズム |
| **WFMO** | `WaitForMultipleObjects`。複数のカーネルオブジェクトを同時に待機する Win32 API |
| **フェーズ** | AGGRESSIVE / STABLE / PERSISTENT の 3 状態。プロセスごとの監視強度を表す |
| **Pulse Enforce** | EcoQoS 状態を問わず強制的に OFF に設定する操作 |
| **Safety Net** | 10 秒周期の保険チェック。ETW イベント漏れや OS クイークへの対策 |
| **IFEO** | Image File Execution Options。レジストリベースの exe 起動時設定 |
| **TrackedProcess** | UnLeaf が管理対象として追跡しているプロセスの情報構造体 |

---

## 2. アーキテクチャ全体像

### 2.1 システム構成図

```
図1: システム構成図

  ┌─────────────────┐         ┌─────────────────────────────────────────────┐
  │  Manager.exe    │         │  UnLeaf Service (unleaf_service.exe)        │
  │  (GUI/CLI)      │         │                                             │
  │                 │ Named   │  ┌─────────────┐  ┌──────────────────────┐  │
  │  ユーザー操作   │◄═Pipe═══►│  IPCServer    │  │  EngineCore          │  │
  │  ターゲット設定 │         │  │  (認可付き)  │  │  (Singleton)         │  │
  │  ログ閲覧      │         │  └─────────────┘  │                      │  │
  │  ヘルスチェック │         │                    │  ┌────────────────┐  │  │
  └─────────────────┘         │                    │  │EngineControl   │  │  │
                              │                    │  │Loop (WFMO)     │  │  │
                              │                    │  └────────────────┘  │  │
                              │                    │         ▲            │  │
                              │                    │         │ Enqueue    │  │
                              │  ┌─────────────┐   │  ┌──────┴────────┐  │  │
                              │  │ Process     │───►│  │ Enforcement  │  │  │
                              │  │ Monitor     │   │  │ Queue        │  │  │
                              │  │ (ETW)       │   │  └──────────────┘  │  │
                              │  └──────┬──────┘   │                    │  │
                              │         │          └──────────────────────┘  │
                              │         │                                    │
                              │  ┌──────▼──────┐  ┌─────────────────────┐   │
                              │  │ Windows     │  │ Registry Policy     │   │
                              │  │ Kernel      │  │ Manager             │   │
                              │  │ (ETW prov.) │  │ (PowerThrottling    │   │
                              │  └─────────────┘  │  + IFEO)            │   │
                              │                   └─────────────────────┘   │
                              └─────────────────────────────────────────────┘
```

### 2.2 コンポーネント一覧

| コンポーネント | ソースファイル | 責務 |
|---------------|---------------|------|
| **EngineCore** | `engine_core.h/cpp` | エンジン全体の制御。フェーズ管理、EcoQoS 解除、プロセス追跡 |
| **engine_logic** | `src/engine/engine_logic.h/cpp` | 純粋 C++ 決定ロジック (Win32 依存なし)。IsTargetProcess / IsCacheValid / ShouldExitPersistent / NextPhaseOnViolation / DeferredVerifyDelayMs |
| **EnginePolicy** | `src/engine/engine_policy.h` | エンジン動作パラメータ構造体。EngineCore が `policy_` メンバとして保持し、engine_logic 関数へ参照渡しする |
| **ProcessMonitor** | `process_monitor.h/cpp` | ETW セッション管理。プロセス起動・スレッド生成イベントの受信。起動時に孤児セッションを自動掃除 (§12.11) |
| **ProcessLister** | `process_list.h/cpp` | スキャンのためのプロセスの一覧 (ID・親 ID・名前)。軽い一覧 (`SystemBasicProcessInformation`) を使い、使えなければ Toolhelp。§12.10 |
| **thread_throttle** | `thread_throttle.h/cpp` | 1 つのプロセスのスレッドごとの EcoQoS の解除と優先度の引き上げ (`DisableThreadThrottlingForProcess`)、スレッドの確認と解除 (`ClearThreadThrottlingIfOn` など)。§6.2.2 |
| **process_throttle** | `src/common/process_throttle.h` | プロセスの EcoQoS の解除 (`SetProcessThrottleOff`)。失敗のエラーコードを呼び出しの直後に取る (§15.1 の判定に使う) |
| **IPCServer** | `ipc_server.h/cpp` | Named Pipe サーバー。Manager との通信、認可処理 |
| **pipe_io** | `pipe_io.h/cpp` | IPCServer のパイプの作成と、期限・停止つきの接続・読み込み・書き込みの待ち (打ち切りでは取り消しの完了を待つ)。§8.3 |
| **UnLeafConfig** | `config.h/cpp` | INI 設定ファイルの読み書き、変更検知 |
| **file_utils** | `file_utils.h/cpp` | 書きかけを見せないファイル保存 (`WriteFileAtomically`) と、書き込み中を検出する読み取り (`ReadWholeFile`)。§9.6 |
| **RegistryPolicyManager** | `registry_manager.h/cpp` | レジストリポリシーの適用・クリーンアップ・マニフェスト永続化 |
| **LightweightLogger** | `logger.h/cpp` | スレッドセーフなファイルロガー (100KB ローテーション) |
| **CrashHandler** | `crash_handler.h/cpp` | `SetUnhandledExceptionFilter` ベースの MiniDump ライター (opt-in; `[Logging] CrashDump=1`) |
| **ScopedHandle 群** | `scoped_handle.h` | RAII ハンドル管理 |
| **Security** | `security.h` | Named Pipe DACL、トークン検証 |
| **Types** | `types.h` | 共通型定義、定数、バリデーション関数 |
| **win_string_utils** | `win_string_utils.h/cpp` | UTF-8 ↔ ワイド文字列の変換。§8.5 |
| **Service のエントリーポイント** | `main.cpp`・`service_main.h/cpp` | `wmain`: 引数に `debug` (`-debug`・`--debug`・`/debug` も) があれば `RunAsConsole()`、なければ `RunAsService()` (SCM へのディスパッチ。失敗したら使い方を表示して終わる)。`ServiceMain` クラスが `ServiceMainFunc` (SCM から) とサービスの制御ハンドラーを持つ。登録・削除は Manager か `sc` で行う (Service 自身は登録しない) |
| **perf_trace** | `perf_trace.h` | 測定用のトレース (`UNLEAF_PERF_TRACE`。既定 OFF で、通常のビルドには何も入らない)。§11.7 |

### 2.3 スレッドモデル

```
┌──────────────────────────────────────────────────────────────────┐
│                        スレッド構成                              │
├──────────────────────┬───────────────────────────────────────────┤
│ メインスレッド       │ サービス登録・開始・停止制御              │
│ EngineControlThread  │ WFMO ループ、キュー処理、保守タスク      │
│ ETW ConsumerThread   │ ProcessTrace() ブロッキング、イベント受信│
│ IPC ServerThread     │ Named Pipe 接続待機・コマンド処理        │
│ OS Thread Pool       │ Timer Queue コールバック、Wait コールバック│
└──────────────────────┴───────────────────────────────────────────┘
```

UnLeaf のコアは **3 スレッド + OS スレッドプール** で構成される。

**UnLeaf が作成するスレッド**:
- **`engineControlThread_`**: `EngineControlLoop()` を実行する単一制御スレッド。WFMO で 5 つのハンドルを待機し、全ての状態変更をこのスレッド上でシリアルに処理する
- **ETW ConsumerThread**: `ProcessTrace()` のブロッキングコールを実行する。OS がコールバック (`OnProcessStart` / `OnThreadStart` / `OnPriorityChange`) を呼び出し、`EnqueueRequest()` 経由で engineControlThread_ にリクエストを送る
- **IPC ServerThread**: Named Pipe の接続待機とコマンド処理を行う

**OS が管理するスレッド** (UnLeaf は生成しない):
- **タイマーキュースレッドプール**: `CreateTimerQueueTimer` により OS スレッドプール上でデファードコールバック (`DeferredVerifyTimerCallback` / `PersistentEnforceTimerCallback`) が実行される。コールバックは `EnqueueRequest()` のみ実行し、ブロッキング操作やコンテキスト自己削除は行わない
- **WaitCallback スレッド**: `RegisterWaitForSingleObject` によるプロセス終了通知 (`OnProcessExit`)。PID を `pendingRemovalPids_` に push し `hWakeupEvent_` をシグナルして engineControlThread_ に処理を委譲する

### 2.4 データフロー

```
ETW Kernel Event ──► ProcessMonitor ──► OnProcessStart() / OnThreadStart()
                                         / OnPriorityChange()
                                              │
                                              ▼
                                        EnqueueRequest()
                                              │
                                              ▼
                               criticalQueue_ / nonCriticalQueue_ + SetEvent()
                                              │
                                              ▼
                                   EngineControlLoop (WFMO)
                                              │
                                              ▼
                                   DispatchEnforcementRequest()
                                              │
                                     ┌────────┴────────┐
                                     ▼                  ▼
                              PulseEnforce()     Phase Transition
                                     │
                              ┌──────┴──────┐
                              ▼              ▼
                    NtSetInformation   SetProcessInformation
                    Process (Win11)   (Win10 fallback)
```

### 2.5 設計原則

| 原則 | 説明 |
|------|------|
| **イベント駆動** | ポーリングを行わない。ETW イベント、タイマーコールバック、WFMO による完全イベント駆動 |
| **単一制御スレッド** | 全ての状態変更は EngineControlThread で実行。ETW コールバックはキュー経由で委譲 |
| **多層防御** | EcoQoS 解除に 5 層の手段を適用し、いずれかの失敗に耐える |
| **自己修復** | ハンドル無効化やアクセス拒否をエラーレベルに応じて自動回復 |
| **縮退運転** | ETW 障害時は DEGRADED_ETW モードで、プロセスの一覧 (§12.10) の定期スキャンに自動切替 |
| **冪等性** | レジストリポリシーの適用・削除は何度呼んでも同じ結果 |
| **ゼロトラスト** | PulseEnforce は現在の EcoQoS 状態を前提とせず、常に OFF を強制する |

---

## 3. EcoQoS 解除の全体処理フロー

### 3.1 プロセス検出 → STABLE 到達シーケンス

```
図7: プロセス検出 → STABLE 到達シーケンス

  ┌─────────────────────┐
  │ ETW: Process Start  │   Microsoft-Windows-Kernel-Process
  │ (Event ID: 1)       │   通知は中央値 約 20〜30ms (§7.1)
  └──────────┬──────────┘
             ▼
  ┌─────────────────────┐
  │ OnProcessStart()    │   クリティカルフィルタ / ターゲット名照合
  │  - IsTargetName()   │   → EnqueueRequest(ETW_PROCESS_START)
  │  - IsPendingStart() │   ※ブロッキングOS呼び出し一切なし
  │  - IsTrackedParent()│   (親の要求が処理待ちなら子も入れる。§12.7)
  └──────────┬──────────┘
             ▼ (EngineControlLoop で非同期処理)
  ┌─────────────────────┐
  │ ApplyOptimization() │   1. OpenProcess (0x1200)
  │                     │   2. Registry Policy 適用 (設定した対象のみ。子は除く)
  │                     │   3. PulseEnforce (5層防御)
  │                     │   4. TrackedProcess 作成
  │                     │   5. RegisterWaitForSingleObject (SYNCHRONIZE の別ハンドル)
  │                     │   6. 追跡の表に登録 (上限のとき追い出し。§4)
  └──────────┬──────────┘
             ▼
  ┌─────────────────────┐
  │ Phase: AGGRESSIVE   │   Phase 開始
  │                     │   ScheduleDeferredVerification(step=1)
  │                     │   (下の 6 回は低遅延の設定のとき。以前の設定
  │                     │    では 200ms・1s・3s の 3 回。§5.2)
  └──────────┬──────────┘
             ▼
  ┌─────────────────────┐
  │ Deferred Verify #1  │   200ms 後 (Timer Queue コールバック)
  │ IsEcoQoSEnabled?    │
  │   OFF → step 2 へ   │
  │   ON  → re-enforce  │
  └──────────┬──────────┘
             ▼ (clean)
  ┌─────────────────────┐
  │ Deferred Verify     │   950・1950・2950・3950ms 後
  │ #2 〜 #5            │   (約 1 秒おき)
  │  OFF → 次の step へ │
  │   ON  → re-enforce  │
  └──────────┬──────────┘
             ▼ (clean)
  ┌─────────────────────┐
  │ Deferred Verify #6  │   4950ms 後 (最終検証)
  │                     │   (違反でやり直すときは 200ms・1s・3s の
  │                     │    3 回。この 6 回の途中なら、その後に
  │                     │    残りの時刻も。§5.2)
  │ IsEcoQoSEnabled?    │
  │   OFF → STABLE へ   │
  │   ON  → violation++ │
  └──────────┬──────────┘
             ▼ (clean)
  ┌─────────────────────┐
  │ Phase: STABLE       │   イベント駆動のみ
  │ (定常状態)          │   アクティブポーリングなし
  └─────────────────────┘
```

### 3.2 違反検知 → 復旧フロー

```
図8: 違反検知 → 復旧フロー

  ┌─────────────────────┐
  │ ETW: Thread Start   │   スレッド生成 = EcoQoS 再適用トリガー
  │ (Event ID: 3)       │
  └──────────┬──────────┘
             ▼
  ┌─────────────────────┐
  │ OnThreadStart()     │   tracked PID フィルタ (O(1) lookup)
  │ phase == STABLE?    │
  └──────────┬──────────┘
             ▼
  ┌─────────────────────┐
  │ EnqueueRequest      │   ETW_THREAD_START
  │ → EngineControlLoop │
  └──────────┬──────────┘
             ▼
  ┌─────────────────────┐
  │ レートリミット内?   │   前回の確認から 200ms 以内 (ETW_STABLE_RATE_LIMIT)
  │   内 → 明けた時刻に │   → one-shot タイマー (段 0) で 1 回だけ確かめ直す
  │        確かめ直し   │     (待つ間のイベントはその 1 回にまとめる)
  └──────────┬──────────┘
             ▼ (リミット外、または確かめ直し)
  ┌─────────────────────┐
  │ IsEcoQoSEnabled?    │   NtQuery / GetProcessInformation
  │   OFF → no action   │
  │   ON  → violation   │
  └──────────┬──────────┘
             ▼ (violation)
  ┌─────────────────────┐
  │ PulseEnforce()      │   5層防御で即座に解除
  │ violationCount++    │
  └──────────┬──────────┘
             │
             ├─── violationCount < 3 ──► AGGRESSIVE (再検証シーケンス)
             │
             └─── violationCount >= 3 ──► PERSISTENT (5s 周期エンフォース)
```

### 3.3 PERSISTENT → STABLE 復帰フロー

```
  ┌─────────────────────┐
  │ Phase: PERSISTENT   │   5 秒周期タイマーで IsEcoQoSEnabled チェック
  │                     │   + ETW Thread Start で即時ブースト (1s rate limit。
  │                     │     リミット内のイベントは明けた時刻に確かめ直す)
  └──────────┬──────────┘
             │
             │  60 秒間 violation なし
             │  (lastViolationTime から計算)
             │
             ▼
  ┌─────────────────────┐
  │ Phase: STABLE       │   タイマーキャンセル
  │ (定常状態に復帰)    │   イベント駆動のみに戻る
  └─────────────────────┘
```

### 3.4 優先度の低下 → 両方の単位の確認

```
  ┌─────────────────────┐
  │ ETW: CpuBase        │   スレッドの優先度の変更 (キーワード 0x80)
  │ PriorityChange (7)  │   下がったときだけ通す
  └──────────┬──────────┘
             ▼
  ┌─────────────────────┐
  │ OnPriorityChange()  │   追跡中の PID だけ (フェーズによらない)
  │ → EnqueueRequest    │   ETW_PRIORITY_CHANGE (pid, tid)
  └──────────┬──────────┘
             ▼
  ┌─────────────────────┐
  │ プロセス単位        │   IsEcoQoSEnabledCached (キューに入った後に
  │ IsEcoQoSEnabled?    │   読んだキャッシュだけ使う)
  │   ON  → 強制        │   フェーズごとの処理 (§5.2)
  │   OFF → スレッド単位│   そのスレッドだけ、ON なら外す (§6.2.2)
  └──────────┬──────────┘
             ▼
  ┌─────────────────────┐
  │ 確かめ直し          │   200ms ごとに 1.2 秒、両方の単位を読み直す
  │ (pid, tid) を登録   │   (WFMO の待ち時間で回す。§5.2)
  └─────────────────────┘

  控え: Safety Net (10s) ごとに 8 プロセスずつ、全スレッドのスレッド単位の EcoQoS を外す (§12.6)
```

---

# 第2部: 基本設計 (Basic Design)

## 4. EngineCore 基本設計

### 4.1 ライフサイクル

```
  ┌───────────┐     Initialize()     ┌──────────┐     Start()     ┌─────────┐
  │ 未初期化  │ ──────────────────► │ 初期化済 │ ────────────► │ 実行中  │
  └───────────┘                      └──────────┘                 └────┬────┘
                                                                       │
                                                                  Stop()
                                                                       │
                                                                  ┌────▼────┐
                                                                  │ 停止済  │
                                                                  └─────────┘
```

- **Initialize()**: 設定読み込み、ハンドル生成、NT API 解決、Windows バージョン検出、RegistryPolicyManager の初期化
- **Start()**: スレッド単位の EcoQoS を読めるかの確認 (`CanQueryThreadThrottling`)、ETW 開始 (失敗なら DEGRADED_ETW)、設定の対象のレジストリポリシーの先行適用 (`ApplyProactivePolicies`)、初期スキャン、Safety Net タイマー設定、EngineControlThread 起動
- **Stop()**: 8 ステップの順序付きシャットダウン (§12.8 参照)

EngineCore は **Singleton** パターンで実装され、`EngineCore::Instance()` でアクセスする。

### 4.2 WFMO 制御ループ構成

```
図2: WFMO 制御ループ

  EngineControlLoop()
  │
  │  waitHandles[5] = {
  │    [0] stopEvent_              ← サービス停止シグナル (Manual Reset)
  │    [1] configChangeHandle_     ← FindFirstChangeNotification
  │                                  (無い・再登録に失敗した場合は configPlaceholderEvent_)
  │    [2] safetyNetTimer_         ← Waitable Timer (10s 周期)
  │    [3] enforcementRequestEvent_← Auto-Reset (キュー非空時)
  │    [4] hWakeupEvent_           ← Auto-Reset (プロセス終了通知)
  │  };
  │
  │  while (!stopRequested_) {
  │    // 優先度の低下の確かめ直しがあるときだけ、待ち時間を付ける (§5.2)。なければ INFINITE
  │    waitMs = PriorityRecheckWaitMs(...)
  │    DWORD result = WaitForMultipleObjects(5, handles, FALSE, waitMs)
  │    │
  │    ├── WAIT_STOP (0)          → break (ループ終了)
  │    ├── WAIT_CONFIG_CHANGE (1) → configChangePending_ = true
  │    │                            FindNextChangeNotification()
  │    ├── WAIT_SAFETY_NET (2)    → HandleSafetyNetCheck()
  │    ├── WAIT_ENFORCEMENT (3)   → ProcessEnforcementQueue()
  │    │                            hWakeupEvent_ が立っていれば ProcessPendingRemovals() も (0 待ち)
  │    ├── WAIT_PROCESS_EXIT (4)  → ProcessPendingRemovals()
  │    └── WAIT_TIMEOUT           → (確かめ直しの回りが来た。次の行で処理)
  │
  │    // どの起床でも: 優先度の低下の確かめ直し (§5.2)
  │    ProcessPriorityRechecks()
  │
  │    // Debounced config reload
  │    if (configChangePending_ && debounce elapsed)
  │      → configChangePending_ = HandleConfigChange()  // 書き込み中なら true (再試行)
  │
  │    // Piggybacked maintenance
  │    PerformPeriodicMaintenance(now)
  │  }
```

WaitForMultipleObjects のタイムアウトは、優先度の低下の確かめ直しの一覧が空のときは `INFINITE` で、待機中のスレッドは OS スケジューラによって休眠状態となる (CPU を消費するポーリングは行わない)。一覧に項目があるときだけ、次の回り (200ms 後) までの時間で呼ばれる (`engine_logic::PriorityRecheckWaitMs`。期限は最後の低下から 1.2 秒なので、終われば INFINITE に戻る)。専用のタイマーやハンドルは使わない。

### 4.3 キュー設計

EngineCore は 2 つのスレッドセーフキューを持つ。

#### 4.3.1 criticalQueue_ / nonCriticalQueue_ (エンフォースメントリクエストキュー §9.14-A)

| 項目 | 内容 |
|------|------|
| 型 | `std::deque<EnforcementRequest>` × 2 (`criticalQueue_` / `nonCriticalQueue_`) |
| 保護 | `queueCs_` (CriticalSection) |
| 分類 CRITICAL | ETW_PROCESS_START / DEFERRED_VERIFICATION / PERSISTENT_ENFORCE / SAFETY_NET |
| 分類 NON-CRITICAL | ETW_THREAD_START / ETW_PRIORITY_CHANGE (高頻度・SOFT_LIMIT でドロップ可) |
| 生産者 | ETW コールバック、Timer Queue コールバック |
| 消費者 | EngineControlThread (`ProcessEnforcementQueue`) |
| 通知 | `enforcementRequestEvent_` (Auto-Reset Event)。投入時は両キューが空から非空になったとき、取り出し時は CRITICAL に残件があるとき |
| 上限 | SOFT_LIMIT=4,096 (NON-CRITICAL 個別) / HARD_LIMIT=8,192 (CRITICAL 個別) / TOTAL_LIMIT=8,192 (合計絶対) |
| バースト制限 | CRITICAL は最大 512 件/tick 処理。残件があれば `enforcementRequestEvent_` を通知し直し、次の起床で続きを処理する (`engine_logic::RunCriticalTick`)。空になれば通知しない |
| TOTAL 超過時 | nonCritical 追い出し → nonCritical 空なら最古 CRITICAL eviction (完全喪失より最古破棄を優先) |
| 処理待ちの起動 | `pendingStarts_` (`engine_logic::PendingStarts`、PID ごとの件数と親の PID ごとの件数、`queueCs_` で保護)。ETW_PROCESS_START を CRITICAL に入れたときに加え、その処理の最後 (`ApplyOptimization` などが返った後) と、最古 CRITICAL の eviction で減らす。HARD_LIMIT で受け入れなかった要求は加えない。コールバックは、親がここにあれば子の要求も入れる (§12.7)。親の PID ごとの件数は、下の「プロセス終了の処理を後回しにしない」で使う |

```
図6: Enforcement Queue フロー (§9.14-A 2-queue)

  OS Thread Pool / ETW Thread
        │
        ▼
  EnqueueRequest()
        │  CSLockGuard(queueCs_)
        │  isCritical = (type != ETW_THREAD_START && type != ETW_PRIORITY_CHANGE)
        │  NON-CRITICAL: SOFT_LIMIT or TOTAL_LIMIT → drop (enforcementDropCount_++)
        │  CRITICAL: HARD_LIMIT → drop (criticalDropCount_++)
        │  CRITICAL + TOTAL超過: nonCritical追い出し or 最古CRITICAL eviction
        │    (eviction した要求が ETW_PROCESS_START なら pendingStarts_ から減らす)
        │  ETW_PROCESS_START を入れたら pendingStarts_ に加える
        │  if (wasEmpty) SetEvent(enforcementRequestEvent_)
        ▼
  EngineControlThread (WFMO wakeup)
        │
        ▼
  ProcessEnforcementQueue()
        │  RunCriticalTick(take, signal, dispatch)   [engine_logic]
        │  take:   CSLockGuard(queueCs_)
        │          CRITICAL: TakeCriticalBatch で最大512件を deque 先頭から (残件の有無も)
        │          NON-CRITICAL: swap(nonCritical, nonCriticalQueue_)
        │  signal: 残件があれば SetEvent(enforcementRequestEvent_)   (ロックの外)
        │
        ▼
  CRITICAL 優先処理 → NON-CRITICAL (PMR dedup)
        │  DispatchEnforcementRequest(req)
        └──► Phase ハンドラへ
```

- `EnqueueRequest()` は **両キューが空だった場合のみ** `SetEvent()` を呼ぶ。これにより不要なイベントシグナルを抑制する。
- **512 件を超えた CRITICAL の残り**: イベントは自動リセットで、`EnqueueRequest()` は空 → 非空のときしか通知しない。そこで `ProcessEnforcementQueue()` は、取り出した後に残件があれば自分で通知し直す (`engine_logic::RunCriticalTick`: 取り出し → 残件があれば通知 → 処理。この分岐はテストと共有する)。以前は通知し直さなかったため、残りは次の別の起床 (Safety Net の 10 秒など) まで処理されなかった。空になれば通知しないので、待機時の起床は増えない。`HandleSafetyNetCheck()` から呼んだ場合も同じ。
- **プロセス終了の処理を後回しにしない**: `WaitForMultipleObjects` は番号の小さい通知を先に返すので、強制の要求 (3) が続く間 (512 件を超えた残りでも、処理中に入った新しい要求でも)、プロセス終了の通知 (4) は選ばれない。そこで、強制の要求で起きた回は、残件の有無にかかわらず `ProcessEnforcementQueue()` の後に `hWakeupEvent_` を 0 待ちで確かめ、立っていれば `ProcessPendingRemovals()` (256 件まで。残りがあれば自分で通知し直す) も同じ回に行う。待機時の起床は増えない。この 0 待ちは起床ではないので、`wakeupProcessExit_` は数えない (主待機が `WAIT_PROCESS_EXIT` を返したときだけ数える)。
  - **削除した親の子**: 同じ回に親の終了を処理すると、親より先に受け付けた子の起動の要求が、親の削除の後に処理されることがある (以前は、両方の通知が立てば強制の要求が先だった)。子の要求の処理は親が追跡中かで子として追跡するかを決めるので、次の 2 つで、受け付けた時点の親子関係を保つ。
    - コールバックで親が追跡中だった要求は、その結果 (`parentTracked`) と、その時点の対象の世代 (`targetGeneration_`) を要求に持たせ、処理の時点で親が削除されていても子として追跡する。設定の読み込みは、照合の集合 (名前の対象・登録パスと実体のパス・登録パスのファイル名・それと違う実体のファイル名。`engine_logic::TargetMatchSets`) が読み込みの前後で変わったときだけ、対象でなくなったプロセスの追跡を解除した (`CleanupRemovedTargets()`) 後に、`trackedCs_` の下で世代を進める。そのときは、読み込みの前の世代の `parentTracked` は数えない (設定から外した親の子は、新しい設定で判断する)。集合が変わらない読み込み (ログの設定や Manager のウィンドウの位置の保存、INI の更新時刻だけの変化) では世代を進めない。コールバックは、追跡中の親と世代を `trackedCs_` の下で組で読む (`IsTrackedParent(parentPid, &generation)`)。追跡の解除そのものは今までどおり `trackedCs_` の外で行い (`RemoveTrackedProcess` はコールバックの完了を待つ)、解除の途中で読まれた古い世代の組は、処理の時点の世代の比較で数えない。
    - `ProcessPendingRemovals()` は、削除の前に `queueCs_` の下で、キューにある起動の要求が親として指すか (`PendingStarts::ContainsChildOf`) と、最後に振った番号 (`enqueueSeq_`) を読む。追跡中だった親を削除したときは、その番号と親の系譜 (§9.4) を `removedParents_` (`engine_logic::RemovedParents`。制御スレッドだけ) に残し、番号がそれ以下の要求 (削除の前に受け付けた子。親の処理待ちの間に受け付けた子も) は、子として追跡する。削除の後に受け付けた要求 (上限で外した親がまだ起動する子や、PID の再利用) は子にしない。その親を指す要求がキューになくなれば、記録は消える。照合の集合が変わった設定の読み込みでもすべて消す (新しい設定で判断する)。
    - どちらも、終了と上限による削除の前に処理した場合と同じ結果になる (`engine_logic::IsChildOfTrackedParent`)。主待機の終了の処理でも同じ。
    - 集合が変わらない読み込みでも `CleanupRemovedTargets()` は今までどおり行うが、系譜で判定する (§9.4) ので、何も外さない。
    - 子として追跡するプロセスの系譜の元 (§9.4) も、子とした根拠と同じ条件で選ぶ (`engine_logic::ChildAncestorLineage`): コールバックで写した親の系譜 (`req.parentLineage`) は同じ世代のときだけ、削除した親の記録の系譜は記録が要求を含む (`Covers`) ときだけ使い、両方なら合わせる。どちらもなければ、今追跡中の親の系譜。
    - **残る制限**: 照合の集合が変わった読み込みの後は、その前に読んだ「親は追跡中」(古い世代) と、その前の削除の記録は、要求の処理の時点で数えない。子の要求は、処理の時点で親が追跡されておらず、コールバックでの観測も今の世代のものでなく、その要求の番号を含む削除の記録も残っていなければ、子にしない (取りこぼす側。誤って子にはしない)。親の観測から子の要求の処理までの間 (キューに入れる前でも、キューで待つ間でも) に照合の集合が変わる読み込みがあり、処理の前に親が削除されると、こうなりうる。親の削除が読み込みより前なら、記録は読み込みで消える。読み込みより後でも、親の削除がその要求の受け付けより前なら、記録はその要求を含まない。
  - **削除の後に届く子 (終了した親の猶予、v2.0.0)**: 上の 2 つは、親の削除の時点でコールバックが済んでいる子だけを救う。子の ETW の起動のイベントは、低遅延のセッションでも p50 で 18〜28 ms 遅れて届く。そのため、子を起動して数 ms で終了する親 (ランチャー型の対象) は、子のコールバックより先に終了の処理で削除される。すると子は、コールバックの時点で親が追跡中でも処理待ちでもないので、要求がキューに入らなかった (パスの対象があれば入るが、処理の時点で親がいないので子にならない)。対象でない子はどの走査も拾わないので、以後 EcoQoS が外れなかった (実機で、何も続けずに終了するルートの子 20 個中 12〜15 個)。
    - `ProcessPendingRemovals()` は `RemoveTrackedProcess(pid, keepIfExited = true)` で削除する。終了したプロセス (`waitProcessHandle` の 0 待ち。なければ `processHandle` の `GetExitCodeProcess` が `STILL_ACTIVE` 以外) は、表から消すのと同じ `trackedCs_` の保持の中で `exitedParents_` (`engine_logic::ExitedParents`) に残す。記録はそのプロセスのハンドル (`processHandle`、なければ `waitProcessHandle`) と、系譜に本人の (名前, パス) を足したものを持つ。ハンドルが開いている間、Windows はその PID を別のプロセスに使わないので、猶予の間に同じ PID の別のプロセスの子を誤って拾うことはない。ハンドルがなければ残さない。動いたまま上限で追い出したプロセスは残さない (今までどおり、その後の子は拾わない)。設定の読み込みでの解除 (`CleanupRemovedTargets()`) と停止の最後の処理も残さない。
    - 記録は `EXITED_PARENT_GRACE_MS` (3 秒) の間、子の親として数える。数えるのは、コールバックの親の読み取りと、要求の処理の時点の親 (`IsTrackedParent(..., includeExited = true)`) の 2 か所だけ。追跡の表と同じ `trackedCs_` の保持の中で、表になければ記録を見るので、子のコールバックが「どちらにもない」親を読むことはない。子は追跡中の親の子と同じに扱い、記録の系譜を引き継ぐ (`req.parentLineage`、処理の時点なら `trackedNow`)。処理の時点で子とする有効な根拠が記録だけのとき (今の表に親がなく、コールバックで見た表の親は世代が変わって数えず、削除した親の記録も要求を含まない) に新しく追跡したら、DEBUG の `[TRACK] Child of exited parent:` を出す。ほかの読み取り (`IsTracked`、スレッドの開始・優先度の低下のイベント、走査の親子の判定、控えの走査、追跡数) は記録を見ない。
    - 記録は最大 `MAX_EXITED_PARENTS` (256) 件で、超えたら古い順に外す (その親の遅れた子は、以前と同じく取りこぼしうる)。期限切れは `PerformPeriodicMaintenance()` (ループが起きるたび。待機中は Safety Net の 10 秒ごと) と追加のときに外す。読み取りは期限で判定するので、片付けが遅れても猶予は延びない。待機中の起床は増やさない。外したハンドルは `trackedCs_` の外で閉じる。
    - 照合の集合が変わる設定の読み込みでは、世代を進めるのと同じ `trackedCs_` の保持の中で、系譜が今の対象に当たらない記録を消す (§9.4)。停止のときはすべて消す。残った記録は読み込みの後も親として数えるので、上の「残る制限」のうち、親を終了で削除した場合は、記録が期限内で新しい対象に当たる間は子にする (コールバックで見た古い世代の観測と、消えた削除の記録の代わりに、処理の時点で記録を見つける)。上限による追い出しの場合は、今までどおり子にしない。
    - 終了したプロセス本人の起動のイベント (走査が先に追跡し、終了の処理の後に届いたもの) や走査で、記録のあるプロセスを追跡し直さない (`IsTrackedOrExited`。`ApplyOptimization`・`ApplyOptimizationWithHandle` の最初の確認)。記録はハンドルを持つので `OpenProcess` が成功し、終了したプロセスを登録してしまうため。期限が過ぎて片付け前の記録も同じ (ハンドルを持つ間、その PID はそのプロセスのもの)。
- `ProcessEnforcementQueue()` は CRITICAL をバースト制限付きで優先処理し、NON-CRITICAL は PMR arena デデュプ後に処理する。重複の除去は `engine_logic::DedupNonCritical` (純粋関数。PMR arena の順序付きの map) で行い、ETW_THREAD_START は PID ごと、ETW_PRIORITY_CHANGE は (PID, スレッド ID) ごとに 1 件を残す。残す要求の順は最初の出現の順で、番号 (`queueSeq`) はまとめた中で最も新しいものにする (§5.2)。まとめた数は `etwThreadDeduped_`・`prioDeduped_` で数える。

#### 4.3.2 pendingRemovalPids_ (プロセス終了通知キュー)

| 項目 | 内容 |
|------|------|
| 型 | `std::queue<DWORD>` |
| 保護 | `pendingRemovalCs_` (CriticalSection) |
| 生産者 | OS Thread Pool (`OnProcessExit`)、eviction パス (`ApplyOptimizationWithHandle`) |
| 消費者 | EngineControlThread (`ProcessPendingRemovals`、最大 256 件/tick) |
| 通知 | `hWakeupEvent_` (Auto-Reset Event) |
| 上限 | `MAX_PENDING_REMOVALS` = 4,096 |

`OnProcessExit` は `RegisterWaitForSingleObject` のコールバックとして OS スレッドプール上で呼ばれる。直接 `RemoveTrackedProcess()` を呼ぶとロック競合が発生するため、PID をキューに入れて EngineControlThread に処理を委譲する。
`ProcessPendingRemovals()` は最大 `MAX_DRAIN_PER_TICK` (256) 件/tick でドレインし、残留時は `hWakeupEvent_` を再シグナルして次 tick に継続する。backlog > 8,192 で `LOG_ALERT` を出力する。
終了と追い出しは同じキューを通る。終了したプロセスだけを、削除と同じ `trackedCs_` の保持の中で終了した親の記録 (`exitedParents_`) に残す (§4.3.1。v2.0.0)。

**別のキューとの区別**: `RegistryPolicyManager` にも「保留の削除」のキューがあるが、上の `pendingRemovalPids_` とは別物である (レジストリのポリシーの削除を後回しにする、lock-free の Treiber stack。`EnqueuePendingRemoval`・`DrainPendingRemovals`)。上限は `MAX_PENDING_QUEUE_SIZE` (512。CAS で件数を見張り、超えたら要求を捨てて `pendingOverflowFlag_` を立てる)。Safety Net が `ConsumePendingOverflowFlag()` でそれを見つけたら、`VerifyAndRepair()` をすぐ行う (最長 10 秒)。`DrainPendingRemovals` は取り出した全ノードを RAII (`NodeGuard`) で件数を減らして削除するが、削除の処理をするのは 1 回に 128 件まで (超えた分は処理せずに捨てる)。処理を入れ直さない。捨てた分や失敗した分は、30 分周期の `VerifyAndRepair` が拾う。

### 4.4 タイミング定数

| 定数名 | 値 | 用途 |
|--------|-----|------|
| `AGGRESSIVE_DURATION` | 3,000 ms | AGGRESSIVE フェーズ全体の持続時間 (違反の後と、以前の設定で新しく追跡したプロセスの最初の強制の後。低遅延の設定で新しく追跡したプロセスの最初の強制の後は 4,950 ms。その途中の違反の後は、最初の強制の 4,950 ms 後まで続くことがある) |
| `DEFERRED_VERIFY_1` | 200 ms | 1 回目の遅延検証タイミング (違反の後) |
| `DEFERRED_VERIFY_2` | 1,000 ms | 2 回目の遅延検証タイミング (違反の後) |
| `DEFERRED_VERIFY_FINAL` | 3,000 ms | 最終検証タイミング (違反の後) |
| `FIRST_TRACKING_VERIFY_AT_MS` | 200・950・1,950・2,950・3,950・4,950 ms | 新しく追跡したプロセスの最初の強制の後の遅延検証の時刻 (強制からの時間。6 回、最後が最終。ETW が以前の設定のときは使わない。§5.2) |
| `PERSISTENT_ENFORCE_INTERVAL` | 5,000 ms | PERSISTENT フェーズのエンフォース周期 |
| `PERSISTENT_CLEAN_THRESHOLD` | 60,000 ms | PERSISTENT → STABLE 遷移条件 (違反なし期間) |
| `ETW_BOOST_RATE_LIMIT` | 1,000 ms | PERSISTENT での ETW ブースト レートリミット (リミット内のイベントは、明けた時刻に 1 回確かめ直す。§5.2) |
| `SAFETY_NET_INTERVAL` | 10,000 ms | Safety Net チェック周期 |
| `VIOLATION_THRESHOLD` | 3 回 | PERSISTENT 遷移に必要な違反回数 |
| `STATS_LOG_INTERVAL` | 60,000 ms | 統計ログ出力周期 |
| `ETW_HEALTH_CHECK_INTERVAL` | 30,000 ms | ETW ヘルスチェック周期 |
| `ETW_RECEPTION_THREAD_WINDOW_MS` | 120,000 ms | 低遅延の ETW セッションの受信の確認 (ThreadStart。§15.3) |
| `ETW_RECEPTION_PROCESS_WINDOW_MS` | 600,000 ms | 低遅延の ETW セッションの受信の確認 (ProcessStart。§15.3) |
| `DEGRADED_SCAN_INTERVAL` | 20,000 ms | DEGRADED モードフォールバックスキャン周期 |
| `CONFIG_DEBOUNCE_MS` | 2,000 ms | 設定変更デバウンス時間 |
| `ERROR_LOG_SUPPRESS_MS` | 60,000 ms | エラーログ抑制ウィンドウ (同一 PID × エラーコード) |
| `ETW_STABLE_RATE_LIMIT` | 200 ms | STABLE フェーズでの ETW スレッドイベント レートリミット (リミット内のイベントは、明けた時刻に 1 回確かめ直す。§5.2) |
| `ECOQOS_CACHE_DURATION` | 100 ms | IsEcoQoSEnabledCached マイクロキャッシュ TTL |
| `LIVENESS_CHECK_INTERVAL` | 60,000 ms | ゾンビ TrackedProcess 検出間隔 |

### 4.5 EnginePolicy 構造体

§8.42 で導入した `engine_logic::EnginePolicy` 構造体 (`src/engine/engine_policy.h`) は、エンジンの動作パラメータを一元管理する。`EngineCore` は `policy_` メンバ (インライン初期化) として保持し、純粋ロジック関数へ `const` 参照渡しする。

| フィールド | 型 | デフォルト値 | 対応する定数 |
|-----------|-----|------------|------------|
| `violationThreshold` | `uint32_t` | 3 | `VIOLATION_THRESHOLD` |
| `cacheDurationMs` | `uint64_t` | 100 ms | `ECOQOS_CACHE_DURATION` |
| `verifyDelay1Ms` | `uint32_t` | 200 ms | `DEFERRED_VERIFY_1` |
| `verifyDelay2Ms` | `uint32_t` | 1,000 ms | `DEFERRED_VERIFY_2` |
| `verifyDelayFinalMs` | `uint32_t` | 3,000 ms | `DEFERRED_VERIFY_FINAL` |
| `firstTrackingVerifyAtMs` | `std::array<uint32_t, kFirstTrackingVerifySteps>` | { 200, 950, 1950, 2950, 3950, 4950 } ms | `FIRST_TRACKING_VERIFY_AT_MS` |

`policy_` は `engine_core.h` 内でインライン初期化されるため、`Initialize()` 内での明示的な構築処理は不要である。

---

## 5. 3フェーズ適応制御

### 5.1 状態遷移図

```
図3: フェーズ状態遷移図

                    プロセス検出
                        │
                        ▼
              ┌──────────────────┐
              │    AGGRESSIVE    │
              │  (起動時適応)    │
              │                  │
              │ One-shot SET +   │
              │ 遅延検証 3回     │
              │ (200ms/1s/3s)    │
              │ 初回の追跡は6回  │
              │ (200ms〜約5s)    │
              │ 以前の設定は3回  │
              └────────┬─────────┘
                       │
              遅延検証パス (EcoQoS OFF)
                       │
                       ▼
              ┌──────────────────┐
  violation   │     STABLE       │   violation
  < 3 回  ┌──│  (定常状態)      │──┐  >= 3 回
          │  │                  │  │
          │  │ イベント駆動のみ │  │
          │  │ ポーリングなし   │  │
          │  └──────────────────┘  │
          │                        │
          ▼                        ▼
  ┌──────────────┐      ┌──────────────────┐
  │  AGGRESSIVE  │      │   PERSISTENT     │
  │  (再検証)    │      │  (頑固な EcoQoS) │
  └──────────────┘      │                  │
                        │ 5s 周期 enforce  │
                        │ + ETW boost      │
                        └────────┬─────────┘
                                 │
                        60s clean (violation なし)
                                 │
                                 ▼
                        ┌──────────────────┐
                        │     STABLE       │
                        └──────────────────┘
```

### 5.2 各フェーズの動作

#### AGGRESSIVE フェーズ

- **トリガー**: プロセス検出時、または STABLE で violation 検知時 (< 3 回)
- **動作**: PulseEnforce 実行後、Timer Queue による遅延検証を実施。違反の後 (下の遷移条件) は次の 3 段階
  - Step 1: 200ms 後に `IsEcoQoSEnabled` チェック
  - Step 2: Step 1 完了から 800ms 後にチェック (起動から累計 ~1,000ms)
  - Step 3: Step 2 完了から 2,000ms 後にチェック (起動から累計 ~3,000ms、最終検証)
- **タイマー間隔の計算** (`ScheduleDeferredVerification`):
  ```
  step 1: delayMs = DEFERRED_VERIFY_1                          = 200ms
  step 2: delayMs = DEFERRED_VERIFY_2 - DEFERRED_VERIFY_1      = 800ms (相対)
  step 3: delayMs = DEFERRED_VERIFY_FINAL - DEFERRED_VERIFY_2  = 2000ms (相対)
  ```
  各 step は前の step のコールバック完了後に次の step をスケジュールするため、相対的な遅延となる。
- **新しく追跡したプロセスの最初の強制の後** (`TrackedProcess::firstTrackingVerify`): 強制から 200ms・950ms・1,950ms・2,950ms・3,950ms・4,950ms の 6 段階 (`FIRST_TRACKING_VERIFY_AT_MS`。`engine_logic::FirstTrackingVerifyDelayMs`)。低遅延の ETW の設定 (§7.1) では、最初の強制がプロセスの起動の直後になる。以前の設定では起動の約 1〜2 秒後だったので、その後の 3 段階が起動から約 5 秒までを覆っていた。その時間を約 1 秒おきの確認で覆う (AGGRESSIVE の間は ETW Thread Start では確かめないので、起動の少し後に付けられた EcoQoS は次の確認で外す)。各時刻を整数秒の 50ms 前にしているのは、強制そのものの時間とタイマーの遅れを吸収するため。違反でやり直すときは、上の 3 段階に戻る (定常運転中の再強制の後に AGGRESSIVE を長くしない)。ただし、この 6 段階の途中で違反したときは、3 段階の後も、6 段階の時刻 (最初の強制から数える。`TrackedProcess::firstVerifyStartTime`) のうち残っているもので確かめ続ける。確認が終わるのは「最後の違反の 3 秒後」と「最初の強制の 4,950ms 後」の遅いほうで、途中で違反しても、起動から約 5 秒までの確認は短くならない。次の確認までの時間は `engine_logic::NextDeferredVerifyDelayMs` が決める (0 なら STABLE へ)。以前の設定に戻ったあと (§15.3) に追跡を始めたプロセスは、最初の強制が以前と同じく起動の約 1〜2 秒後なので、最初から上の 3 段階にする (`ProcessMonitor::UsesLegacySession`。6 段階で AGGRESSIVE を長くすると、ETW Thread Start での確認がその分遅れる)
- **遷移条件**:
  - 全ステップ clean → **STABLE**
  - 検証中に EcoQoS ON → `violationCount++`, PulseEnforce 再実行, 検証シーケンスリセット (step 1 から再開)
  - `violationCount >= 3` → **PERSISTENT** (全タイマーキャンセル後、persistent タイマー開始)
- AGGRESSIVE の間も、優先度の低下では確認する (ETW Thread Start は見ない)。EcoQoS が ON なら、遅延検証での違反と同じに扱う (下の「優先度の低下での確認」)
- 1 段の判断 (EcoQoS が外れていれば次の段か STABLE、付いていれば違反として段 1 からのやり直しか PERSISTENT) は `engine_logic::StepAggressiveVerification` が決める。要求の照合と段 0 は `EngineCore` に残る (v2.0.0。挙動は以前と同じ)
- **要求が届かないとき** (v2.0.0): 遅延検証の要求がキューで捨てられた (CRITICAL の上限)、またはタイマーを作れなかったときは、Safety Net が同じ要求を積み直すか、段 1 から予約し直す (§12.6)。以前は、次の段に進まずに AGGRESSIVE のまま残った

#### STABLE フェーズ

- **トリガー**: AGGRESSIVE の遅延検証パス (3 回。低遅延の設定で新しく追跡したプロセスの最初の強制の後は 6 回で、その途中で違反したときは 6 回の残りの時刻まで。以前の設定では最初の強制の後も 3 回)、または PERSISTENT の 60s clean
- **動作**: アクティブなポーリングや周期タイマーなし。以下のイベントでのみ処理 (one-shot タイマーは、レートリミット内のスレッドのイベントの確かめ直しにだけ使う):
  - ETW Thread Start → `IsEcoQoSEnabledCached` チェック (200ms レートリミット: `ETW_STABLE_RATE_LIMIT`)。リミット内に届いたイベントは捨てずに、リミットが明ける時刻 (前回の確認 + 200ms) に 1 回だけ確かめ直す (下の「レートリミット内のイベントの確かめ直し」)
  - Safety Net (10s) → `IsEcoQoSEnabled` チェック
  - ETW CpuBasePriorityChange (優先度の低下) → レートリミットなしで確認 (下の「優先度の低下での確認」)
- **遷移条件**:
  - EcoQoS violation 検知 → `violationCount++`
  - `violationCount < 3` → **AGGRESSIVE** (再検証)
  - `violationCount >= 3` → **PERSISTENT**

#### PERSISTENT フェーズ

- **トリガー**: `violationCount >= VIOLATION_THRESHOLD (3)`
- **動作**:
  - `CreateTimerQueueTimer` による 5 秒周期の recurring タイマー
  - 毎回 `IsEcoQoSEnabled` → ON なら `PulseEnforce`
  - ETW Thread Start でも即時ブースト (1s rate limit: `lastEtwEnforceTime`)。リミット内に届いたイベントは、リミットが明ける時刻に 1 回だけ確かめ直す
  - 優先度の低下でも確認する (レートリミットなし。下の「優先度の低下での確認」)
- **遷移条件**:
  - 60 秒間 violation なし (`PERSISTENT_CLEAN_THRESHOLD`) → **STABLE**

#### レートリミット内のイベントの確かめ直し (STABLE・PERSISTENT)

- **理由**: 低遅延の ETW の設定 (§7.1) では、イベントが約 25 ms で 1 つずつ届く。確認の直後に付けられた EcoQoS のイベントがリミットの中で捨てられると、次の確認 (PERSISTENT は 5 秒の周期、STABLE は Safety Net の 10 秒) まで解除が遅れる (実測: PERSISTENT で約 4 秒、STABLE で約 2.4 秒)。以前の設定では、イベントが 1〜2 秒遅れてまとめて届き、まとめの最初のイベントで確かめた時点で中の出来事はすべて起きた後だったので、この遅れは出なかった。
- **動作**: リミット内に届いたら、残りの時間 (`engine_logic::ThreadEventRecheckDelayMs`) で one-shot タイマー (`deferredTimer`) を段 0 (`engine_logic::kThreadEventRecheckStep`) で予約する。すでに予約があれば何もしない (1 プロセスにつき 1 つ。待つ間のイベントはその 1 回にまとめる)。発火した要求 (`DEFERRED_VERIFICATION`、段 0) は、キャッシュを無効にして状態を読み直し、イベントでの確認と同じ処理をする (STABLE: 違反なら AGGRESSIVE か PERSISTENT へ、PERSISTENT: 強制)。確認の時刻 (`lastEtwEnforceTime`) も更新する。リミットの外のイベントで確かめるときは、待っている確かめ直しを取り消す (その確認が覆う)。要求キューは CRITICAL (確かめ直しを含む) をスレッドのイベントより先に処理するので、確かめ直しより前にキューに入ったイベントが、確かめ直しの後に処理されることがある。そこで、要求にキューに入った順の番号 (`EnforcementRequest::queueSeq`。`enqueueSeq_`) を付け、状態を読む直前の番号を記録する (`TrackedProcess::ecoQosCacheQueueSeq` → `threadEventCheckSeq`)。それ以下の番号のスレッドのイベントは、読む前にキューに入っていたので、確認済みとして扱う (`engine_logic::IsThreadEventCoveredByCheck`)。キューから取り出した後、読む前に入ったものも同じ。同じプロセスのイベントをまとめるとき (ProcessEnforcementQueue の重複の除去) は、最も新しい番号を残す。これがないと、確かめ直しの後に処理された古いイベントが、もう 1 回の確かめ直しを予約し、その確認がリミットの起点を後ろにずらす。
- **タイマーの枠**: STABLE と PERSISTENT では、one-shot タイマーの枠は空か、この確かめ直しだけが入る。STABLE から AGGRESSIVE・PERSISTENT へ移るとき (イベント・確かめ直し・Safety Net での違反) は、先に枠を切り離してから (`DetachDeferredTimer`) 遅延検証の段 1 や持続タイマーを予約する (ロックを持ったまま `ScheduleDeferredVerification` が古いタイマーを消すことはない)。取り消した・作り直したタイマーの要求は、照合 (§13.2) で捨てる。AGGRESSIVE に移るときは必ず新しいタイマー (段 1) になるので、照合を通る段 0 の要求が AGGRESSIVE で来ることはない (来ても何もしない)。
- **遅れ**: 確かめ直しの予約の待ちは、リミットの残り (STABLE 最大 200ms、PERSISTENT 最大 1 秒)。実際の解除の時刻には、これに ETW の配信、タイマーの発火、要求キューでの処理の遅れが加わる (タイマーのコールバックは要求をキューに積むだけで、状態は制御スレッドが読む)。確認の数は今までどおりリミットごとに 1 回で、増えるのは続けて作られたスレッドのあとの最後の 1 回と、タイマーの作成と削除だけ。

#### 優先度の低下での確認 (全フェーズ)

- **理由**: EcoQoS の付け外しそのものを知らせるイベントはない。EcoQoS を付けるアプリは、同時にスレッドの優先度を下げる (実測、Build 26300、2026-12: 実際の使用 40 分のプロセス単位の付与 13 回すべてが、同じ 50ms のうちに優先度の低下を伴った。試験の付与 12 回すべてに id 7 が届いた)。その優先度の変更 (Kernel-Process の `CpuBasePriorityChange`、id 7。§7.2) を合図に、プロセス単位とスレッド単位の EcoQoS を確かめる。これまでは、スレッドの生成 (STABLE・PERSISTENT) や遅延検証・周期の確認・Safety Net まで、付けられた EcoQoS に気づかなかった。優先度の低下を伴わない EcoQoS は、今までどおりそれらの確認で外す。
- **受け付け** (`OnPriorityChange`、ETW のスレッド): 優先度が下がったものだけ (`engine_logic::IsPriorityLowered`)。PID 0・4 と追跡していない PID は捨てる。フェーズによらず `ETW_PRIORITY_CHANGE` (NON-CRITICAL。PID とスレッド ID を持つ) をキューに積む。同じ (PID, スレッド ID) の要求は 1 件にまとめる (§4.3.1)。
- **プロセス単位**: キャッシュ (§6.2.1) は、この要求がキューに入った後に読んだものだけ使う (`IsThreadEventCoveredByCheck(req.queueSeq, ecoQosCacheQueueSeq)`。それより前のキャッシュは、優先度が下がる前の状態のことがある)。レートリミットはない (確認は安く、強制は ON を見つけたときだけ。外せなかったときは、下の「失敗の後の保留」の時間を置いて、まだ ON ならやり直す)。ON のときの処理はフェーズで変わる (`EnforceOnPriorityChange`):
  - STABLE: ETW Thread Start で見つけた違反と同じ (`HandleStableViolation`。PulseEnforce、`violationCount++`、AGGRESSIVE の段 1 か PERSISTENT)。ログは `[VIOLATION] … via priority change -> AGGRESSIVE` / `[PERSISTENT] … via priority change`。
  - AGGRESSIVE: 遅延検証で見つけた違反と同じ (`violationCount++`、PulseEnforce、`NextPhaseOnViolation`、タイマーを取り消して段 1 からやり直すか PERSISTENT)。ログは `[ETW_BOOST] … priority change EcoQoS=ON`。
  - PERSISTENT: 5 秒の周期の確認で見つけたときと同じ (PulseEnforce、`lastViolationTime = now`)。
  - 強制 (PulseEnforce の Step 5) はそのプロセスの全スレッドのスレッド単位の EcoQoS も外すので、そのときスレッド単位の確認はしない。
  - **失敗の後の保留**: 強制でプロセス単位の EcoQoS を外せなかったとき (アクセスの拒否など。`PulseEnforce` が false) は、その時刻を記録し (`TrackedProcess::prioEnforceFailTime`)、そのプロセスの優先度の低下での強制 (イベントと確かめ直し) を 1 秒 (`kPriorityEnforceRetryHoldMs`) 控える (`engine_logic::IsPriorityEnforceHeld`)。外せない同じ EcoQoS に、イベントや確かめ直しのたびに全スレッドをたどり直さないため。控えている間も、そのスレッドの確認 (スレッド単位) と、フェーズのほかの確認 (遅延検証、5 秒の周期、Safety Net、スレッドの生成) は続く。どの経路の強制 (遅延検証、5 秒の周期、Safety Net、スレッドの生成、優先度の低下) でも、外せたら記録を消す (強制の前に読んだ状態のキャッシュも、強制の後は使わない)。控えた強制は、確かめ直しの 1 回りの強制の上限に数えない。ON を見つけて控えた確認は、キューにあるスレッドの生成の要求を確認済みにしない (`threadEventCheckSeq`・`lastEtwEnforceTime` を進めない。それらの要求は、今までどおりの強制やレートリミットの確かめ直しに進む)。数は `prioEnforceFailed_`・`prioEnforceHeld_`。
- **スレッド単位**: プロセス単位が OFF なら、そのスレッドだけを確かめ、ON なら外す (`ClearThreadThrottlingIfOn`。§6.2.2)。優先度は変えない (アプリが下げた優先度は戻さない。ユーザーの決定)。
- **確かめ直し**: EcoQoS は優先度の少し後に付くことがあり、片方の単位を外した直後にもう片方が付くこともある。そこで、見つけたかどうかによらず、その (PID, スレッド ID) を確かめ直しの一覧 (`priorityRechecks_`、制御スレッドだけが触る) に入れる (`engine_logic::MergePriorityRecheck`。同じ組は期限を延ばす。最大 1,024 件で、あふれたら期限の最も近いものを捨てる。捨てた数は `prioRecheckDropped_`)。期限は最後の低下から 1.2 秒 (`kPriorityRecheckWindowMs`)。
  - **回り方**: 200ms (`kPriorityRecheckTickMs`) ごとに 1 回り、一覧の全件を確かめる (`ProcessPriorityRechecks`)。専用のタイマーやハンドルは使わず、制御ループの WFMO の待ち時間 (`engine_logic::PriorityRecheckWaitMs`) で起きる (§12.3)。プロセス単位は、1 回りにつき PID ごとに 1 回、キャッシュを捨てて読み直す。そのプロセスを強制した回りでは、スレッド単位は確かめない。1 回りの強制は 8 プロセスまで (`kPriorityRecheckMaxEnforcePerTick`)。超えたら残りは次の回り (待ち 0。キューの要求を先に処理する) に回す。追跡が外れた PID の項目は確かめずに消す。
  - **終わり**: 1 回りが全件を確かめ終えたら、その回りの開始の時刻で期限が来た項目を消す (`engine_logic::PruneExpiredPriorityRechecks`)。期限の後の最初の回りが最後の確認になる。
  - **ほかの確認との関係**: 確かめ直しで読んだ状態は、それより前にキューに入った ETW Thread Start の要求を覆う (`threadEventCheckSeq` を進める。AGGRESSIVE と、ON を見つけて強制を控えたときは進めない)。ETW Thread Start のレートリミットの起点 (`lastEtwEnforceTime`) は進めない (`kPriorityRecheckTickMs` ごとの回りが、スレッドの生成での確認を確かめ直しのタイマーに回し続けないように)。優先度の低下の要求そのものの確認は、STABLE・PERSISTENT で起点を進める。
- **Safety Net での救済**: 優先度の低下のイベントを取りこぼしたときや、優先度を下げずにスレッドに EcoQoS を付けたときのために、Safety Net (10 秒) ごとに追跡中のプロセスを PID の順に 8 つずつ (`kRescueProcessesPerSafetyNet`、`engine_logic::NextRescueBatch` で前回の続きから) 選び、全スレッドのスレッド単位の EcoQoS を、ON のものだけ外す (`ClearThreadThrottlingForProcessIfOn`。§12.6)。追跡するプロセスが変わらなければ、N プロセスを約 ceil(N/8)×10 秒で一巡する (これは走査の周期で、解除の上限ではない。解除には、そのプロセスのスレッドをたどれること、そのスレッドを読み書きできることが要る。失敗したプロセスやスレッドは飛ばして次へ進む)。その間にプロセスを強制すれば、そのときにも外れる。スレッドの状態を読めない環境では救済しない。
- **スレッドの状態を読めない環境**: `Start()` で一度だけ、Service 自身のスレッドで読めるかを確かめる (`CanQueryThreadThrottling`)。読めなければ、スレッド単位の確認・確かめ直しのスレッド単位・救済はしない (スレッド単位は強制の Step 5 だけ)。INFO `[THREAD_QOS] thread power throttling query unavailable, thread-level clearing limited to enforcement` を 1 回出す。読めない・書けないのが対象のスレッドだけのときは、そのスレッドを飛ばす (数は `prioQueryFailed_`・`prioSetFailed_`)。
- **数**: 60 秒ごとの `Stats: prio(...)` (§12.9) と `[DIAG]` の `prioEv`・`prioLow` (§7.2)。

### 5.3 遷移条件まとめ

| 遷移元 | 遷移先 | 条件 |
|--------|--------|------|
| AGGRESSIVE | STABLE | 遅延検証すべて clean (3 段階。低遅延の設定で新しく追跡したプロセスの最初の強制の後は 6 段階で、その途中で違反したときは、3 段階の後に 6 段階の残りの時刻も。以前の設定では、最初の強制の後も 3 段階) |
| AGGRESSIVE | PERSISTENT | violationCount >= 3 |
| STABLE | AGGRESSIVE | violation 検知 (count < 3) |
| STABLE | PERSISTENT | violation 検知 (count >= 3) |
| PERSISTENT | STABLE | 60 秒間 violation なし |

---

## 6. EcoQoS 無効化 (PulseEnforce)

### 6.1 5層防御構造

PulseEnforce は「ゼロトラスト」原則に基づく。現在の EcoQoS 状態を前提とせず、常に OFF を強制する。

> **Note**: コード内コメントでは「Layer 1 = レジストリポリシー」と記載されているが、レジストリポリシーは `ApplyOptimizationWithHandle()` で、設定した対象に追跡の始めに適用する (子には適用しない。§10.5) ため、PulseEnforce 関数内の処理は Step 1-5 として記載する。

```
図4: EcoQoS 解除 5層防御フロー

  PulseEnforce(hProcess, pid, isIntensive)
  │
  │  Step 1: Background Mode Exit (無条件)
  │  ├── SetPriorityClass(hProcess, PROCESS_MODE_BACKGROUND_END)
  │  │   OS がバックグラウンドモード化している場合の即時解除
  │  │   戻り値は無視 (バックグラウンドでない場合も副作用なし)
  │
  │  ControlMask 計算:
  │  ├── Win11: EXECUTION_SPEED(0x1) | IGNORE_TIMER(0x4) = 0x5
  │  └── Win10: EXECUTION_SPEED(0x1) のみ = 0x1
  │        (IGNORE_TIMER は Win10 で ERROR_INVALID_PARAMETER を引き起こすため除外)
  │
  │  Step 2: NtSetInformationProcess (Windows 11+ のみ)
  │  ├── 条件: winVersion_.isWindows11OrLater && ntApiAvailable_
  │  ├── ntdll!NtSetInformationProcess(hProcess, 77, &state, sizeof(state))
  │  │   UnleafThrottleState {
  │  │     Version = 1,
  │  │     ControlMask = 0x5 (EXECUTION_SPEED | IGNORE_TIMER),
  │  │     StateMask = 0 (Force OFF)
  │  │   }
  │  │
  │  │   STATUS_SUCCESS → ntApiSuccessCount_++, ecoQoSSuccess=true, Step 3 スキップ
  │  │   失敗 → ntApiFailCount_++, Step 3 へフォールバック
  │
  │  Step 3: SetProcessInformation (Win10 primary / Win11 fallback)
  │  ├── 条件: ecoQoSSuccess == false
  │  ├── SetProcessInformation(hProcess, ProcessPowerThrottling, &state, sizeof(state))
  │  │   StateMask = 0 (Force OFF)
  │  │   ControlMask = バージョン依存 (上記計算値)
  │
  │  Step 4: Priority Class (無条件)
  │  ├── SetPriorityClass(hProcess, HIGH_PRIORITY_CLASS)
  │  │   EcoQoS 制御の成否に関わらず実行
  │  │   OS はプロセス優先度が HIGH の場合、自動 EcoQoS 適用を抑制する
  │
  │  Step 5: Thread Throttling (isIntensive == true のみ)
  │  └── DisableThreadThrottling(pid, aggressive=true)
  │       │   → DisableThreadThrottlingForProcess (thread_throttle.cpp)
  │       │
  │       ├── 主の方式: OpenProcess(PROCESS_QUERY_INFORMATION, pid) の一時ハンドル +
  │       │   ntdll!NtGetNextThread で、そのプロセスのスレッドだけをたどる
  │       │   (スレッドのハンドルを直接得る。PC 全体の一覧は取らない)
  │       │   前提: 呼び出し元がそのプロセスのハンドルを持つので、PID は再利用されない
  │       │
  │       ├── 控えの方式 (NtGetNextThread が取れない / PROCESS_QUERY_INFORMATION で開けない
  │       │   (保護されたプロセス、昇格していない実行) / 途中でエラー):
  │       │   CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0)。開いたスレッドは
  │       │   GetProcessIdOfThread で持ち主が pid のときだけ使う (ID の再利用への備え)。
  │       │   使った回数は [DIAG] の twFallback
  │       │
  │       └── 各スレッド:
  │           ├── (控えの方式のみ) OpenThread(SET_INFORMATION | QUERY_INFORMATION)
  │           ├── SetThreadInformation(ThreadPowerThrottling)
  │           │   UnleafThreadThrottleState { Version=1, ControlMask=0x1, StateMask=0 }
  │           ├── GetThreadPriority(hThread)
  │           │   aggressive=true:  < ABOVE_NORMAL → SetThreadPriority(ABOVE_NORMAL)
  │           │   aggressive=false: IDLE/LOWEST/BELOW_NORMAL → SetThreadPriority(ABOVE_NORMAL)
  │           └── CloseHandle(hThread)
  │
  │  Error Handling:
  │  └── !ecoQoSSuccess → HandleEnforceError(hProcess, pid, GetLastError())
```

### 6.2 IsEcoQoSEnabled

EcoQoS の現在状態を照会する。PulseEnforce の **前** に呼び出して violation を判定する。

```
IsEcoQoSEnabled(hProcess)
  │
  ├── NtQueryInformationProcess (利用可能な場合)
  │   ProcessInformationClass = 77
  │   → (StateMask & EXECUTION_SPEED) != 0 → true
  │
  └── GetProcessInformation (フォールバック)
      ProcessPowerThrottling
      → (StateMask & EXECUTION_SPEED) != 0 → true

  判定不能 → false (EcoQoS OFF と見なす)
```

### 6.2.1 IsEcoQoSEnabledCached (マイクロキャッシュ)

スレッドバースト時の NtQueryInformationProcess 呼び出し抑制のため、100ms TTL のマイクロキャッシュを使用する。

```
IsEcoQoSEnabledCached(tp, now)
  ├── ecoQosCached && (now - ecoQosCacheTime < 100ms)
  │   → キャッシュ値を返す
  └── キャッシュミス → IsEcoQoSEnabled() → キャッシュ更新
```

STABLE / PERSISTENT での ETW_THREAD_START 処理と、全フェーズでの ETW_PRIORITY_CHANGE の処理で使用される (後者は、要求がキューに入った後に読んだキャッシュだけ使う。§5.2)。enforcement 後はキャッシュを無効化する (`ecoQosCached = false`)。優先度の低下の確かめ直しは、キャッシュを無効にしてから読む。

### 6.2.2 スレッド単位の EcoQoS の確認と解除 (`thread_throttle.cpp`)

優先度の低下での確認 (§5.2) が使う。強制の Step 5 (§6.1) と違い、読んでから書き、優先度は変えない。

```
ClearThreadThrottlingIfOn(pid, tid)  → ThreadQosCheck
  ├── OpenThread(THREAD_QUERY_INFORMATION | THREAD_SET_INFORMATION, tid)
  │     失敗、または GetProcessIdOfThread != pid (スレッド ID の再利用) → NoThread
  ├── GetThreadInformation(ThreadPowerThrottling)
  │     失敗 → QueryFailed (書かない)
  ├── StateMask に EXECUTION_SPEED がない → NotOn (書かない。ControlMask 0 = OS 任せのスレッドも)
  └── SetThreadInformation(ThreadPowerThrottling, ControlMask=EXECUTION_SPEED, StateMask=0)
        成功 → Cleared / 失敗 → SetFailed

ClearThreadThrottlingForProcessIfOn(pid)  → ThreadRescueResult {walked, threads, cleared, queryFailed, setFailed}
  └── NtGetNextThread でそのプロセスのスレッドだけをたどり、各スレッドに上と同じ処理
      (PC 全体の一覧への控えはない。たどれなければ何もしない。呼び出し側がプロセスのハンドルを持つ)

CanQueryThreadThrottling()
  └── 呼び出したスレッド自身を上と同じ権限で開いて読めるか (Start() で 1 回)
```

- 読むには `THREAD_QUERY_INFORMATION` が要る (`THREAD_QUERY_LIMITED_INFORMATION` では Windows 11 Build 26300 で失敗する)。

### 6.3 Windows バージョン分岐

| 機能 | Windows 11 (Build >= 22000) | Windows 10 |
|------|---------------------------|------------|
| NtSetInformationProcess | 使用 (Layer 2) | 不使用 |
| IGNORE_TIMER フラグ (0x4) | ControlMask に含む | 含まない (エラー回避) |
| SetProcessInformation | フォールバック (Layer 3) | プライマリ |
| NtQueryInformationProcess | IsEcoQoSEnabled で優先使用 (取れなければ GetProcessInformation) | 同じ (OS では分けない。`NtSetInformationProcess` が解決できたときだけ) |

バージョン検出は `Initialize()` 時に `RtlGetVersion` で行う。`winVersion_.isWindows11OrLater` で Build 22000 以上を判定する。

起動ログのバージョン表示名はハイブリッド方式で決定する:

| 条件 | 表示名 |
|------|--------|
| major == 10, build < 22000 | `Windows 10` |
| major == 10, build >= 22000 (`isWindows11OrLater`) | `Windows 11` |
| major >= 11 | `Windows {major}.{minor}` (将来の Windows 12+ への自動対応) |

---

## 7. ProcessMonitor (ETW)

### 7.1 ETW セッション構成

共通の項目:

| 項目 | 値 |
|------|-----|
| プロバイダ | Microsoft-Windows-Kernel-Process |
| GUID | `{22FB2CD6-0E7B-422B-A0C7-2FAD1FD0E716}` |
| レベル | `TRACE_LEVEL_INFORMATION` |
| モード | `EVENT_TRACE_REAL_TIME_MODE` (+ 下の表の追加のビット) |
| クロック | QPC (`ClientContext = 1`) |
| セッション名 | `UnLeafProcessMonitor_<PID>` |

セッションの設定 (`EtwSessionSettings`。`ProcessMonitor::kLowLatencySettings` と `kLegacySettings`):

| 項目 | 低遅延の設定 (既定) | 以前の設定 (控え) |
|------|-----|-----|
| キーワード (`MatchAnyKeyword`) | `0xB0` (PROCESS `0x10` \| THREAD `0x20` \| CPU_PRIORITY `0x80`) | `0` (全イベント) |
| バッファサイズ | `16 KB` | `128 KB` |
| 最小・最大バッファ数 | `8`・`64` (最大 1 MB) | `8`・`64` (最大 8 MB) |
| `LogFileMode` に足すビット | `EVENT_TRACE_NO_PER_PROCESSOR_BUFFERING` (`0x10000000`。CPU ごとに分けない) \| `EVENT_TRACE_USE_MS_FLUSH_TIMER` (`0x10`。`FlushTimer` をミリ秒で指定) | なし |
| フラッシュタイマー | `25 ms` | `0` (ETW の既定。約 1 秒) |

- **配信の遅れはセッションの設定で決まる**: リアルタイムのコンシューマーには、バッファが埋まるか吐き出されたときに届く。以前の設定は、バッファが大きく CPU ごとに分かれているため埋まらず、既定の吐き出し (約 1 秒) を待っていた。実機 (Windows 11 Build 26300、2026-12、両方のセッションを同時に 60 秒) で、低遅延の設定は同じ ProcessStart・ThreadStart を受け取り、配信の遅れは p50 18〜28 ms・p99 28〜38 ms (以前の設定は p50 0.9〜1.3 秒・p99 約 2 秒)。Kernel-Process のイベントは 98% 減り (1,036/s → 19/s)、lost は 0。25 ms の吐き出しで、PC 全体の待機時の DPC・割り込みの時間は増えていない (60 秒ずつ以前の設定と交互に 3 回。DPC は同じ、割り込みは揺れの中)。
- **CPU_PRIORITY (`0x80`)**: スレッドの優先度の変更 (id 7・8) のため (2026-12 に追加。§5.2 の優先度の低下での確認)。上の配信の遅れとイベントの数の測定は、`0x30` のときのもの。`0x80` を加えた測定 (同じ PC) では、id 7 は約 90/s、配信の p99 39 ms、待機の負荷の差は揺れの中、lost 0。以前の設定 (`0`) でも id 7 は届く。
- **キーワードの注記の訂正**: v1.1.5 の「プロバイダは `keyword=0` でイベントを発行するため、非ゼロの `MatchAnyKeyword` は全イベントを除外する」(Build 26200 で観察) は、Build 26300 の測定では成り立たない。`0x30` で、`0` と同じ ProcessStart・ThreadStart が届く (上の測定)。以前の設定のバッファのまま `0x30` にすると、イベントが減ってバッファが埋まらず、配信がさらに約 0.5 秒遅れる。届かない OS では、受信の確認 (控え 2) で以前の設定に戻る。
- **使う設定**: `Start()` は低遅延の設定を使う。`UseLegacySession()` の後は、Service が止まるまで以前の設定を使う (戻さない。次の `Start()` から)。キーワードとセッションの設定は常に一緒に切り替え、全イベントを小さいバッファで受け取る組み合わせは作らない。
- **開始の控え (`Start()` の中)**: 低遅延の設定で `StartTraceW` が失敗したら (`ERROR_ACCESS_DENIED` を除く。古い OS が設定を受け付けない場合など)、以前の設定でやり直す (控え 0)。`EnableTraceEx2` が失敗したら、そのセッションを止めて、以前の設定で開始し直す (控え 1)。判定は `engine_logic::ShouldRetryEtwStartWithLegacy`。アクセス拒否は設定によらないので、今までどおりの失敗 (恒久) として扱う。どちらも ALERT を 1 行 (元の status) 出す。
- **実行時の控え** (受信の確認、復帰の確認の失敗、取りこぼしが続くとき): EngineCore が `UseLegacySession()` を呼んで再起動する (控え 2〜4、§12.9)。
- 開始のログは、使った設定を出す (`ETW: Process Monitor started (session settings: low-latency)` / `(… legacy)`)。

### 7.2 イベント処理

| Event ID | イベント名 | 処理 |
|----------|-----------|------|
| 1 | Process Start | `ParseProcessStartEvent` → PID, ParentPID, ImageName 抽出 → `processCallback_` |
| 2 | Process Stop | 受信するが処理しない (Wait コールバックで検知) |
| 3 | Thread Start | `pEvent->EventHeader.ProcessId` → `threadCallback_` |
| 7 | CpuBasePriorityChange | ProcessID・ThreadID・OldPriority・NewPriority を読み、下がったときだけ `priorityCallback_` (§5.2) |
| 8 | CpuPriorityChange | 受信するが処理しない |

- **種類ごとの受信の数**: Process Start と Thread Start を、解析とコールバックの前に、`processStartCount_`・`threadStartCount_` で数える (`GetProcessStartCount()`・`GetThreadStartCount()`。`Start()` で 0 に戻す)。受信の確認 (控え 2、§12.9) が使う。`GetProviderEventCount()` は種類で選ぶ前に数えるので、Process Stop だけでも増える。
- **CpuBasePriorityChange (id 7) の読み方**: フィールドの位置と大きさは、イベントのバージョンとヘッダーの種類 (32/64 ビット) ごとに、最初のイベントで TDH (`TdhGetEventInformation`) から一度だけ学ぶ (`priorityLayouts_`、4 つまで。`engine_logic::ParsePriorityChangeLayout`。名前は大文字小文字を区別せず、大きさは 1・2・4 バイトの整数だけ)。以後は、その位置からリトルエンディアンで、ペイロードの長さを確かめて読む (`engine_logic::ReadPriorityChange`)。Build 26300 では ProcessID (UINT32)・ThreadID (UINT32)・OldPriority (UINT8)・NewPriority (UINT8) が 0・4・8・9 バイト目。学べなかったバージョンは使わず、INFO を 1 行出す。受信の数は `GetPriorityEventCount()`、下がった数は `GetPriorityLoweredCount()` (`[DIAG]` の `prioEv`・`prioLow`)。コールバックは `Start(..., priorityCallback)` で渡す (EngineCore は `Start()` と `RestartETW()` の両方で渡す)。
- 最初の Kernel-Process のイベントのキーワードと ID を、セッションごとに 1 回 DEBUG に出す (最初のコールバックは、トレースのヘッダーのことがある)。
- Process Start イベントのパースは **TDH (Trace Data Helper)** を使用する。OS バージョンによりイベント構造が異なるため、静的パースではなく TDH による動的パースを採用。
- ImageName は Unicode / ANSI の両方に対応し、フルパスからファイル名のみを抽出する。
- 文字列プロパティの読み取りは `propSize` を上限とする bounded copy (§9.15-E)。TDH ペイロードが非終端 (truncated / 不正 provider) の場合でも領域外読みを防止する。未知の `InType` はスキップし、`wchar_t` として再解釈しない。

### 7.3 ヘルスチェック (§9.15)

`IsHealthy()` は IPC スレッドから呼び出される。`stopMtx_` を取得し、Stop() のティアダウンと直列化した上で以下のステートマシンを評価する。

#### 判定フロー

```
running_ == false?  ──→ false (ロック不要: atomic fast path)
sessionHealthy_ == false? ──→ false (ロック不要: atomic fast path)
                               ↓
              ┌── (now - startTime_) < WARMUP_PERIOD_MS (120s)
              │       → true (ウォームアップ猶予)
              └── ウォームアップ経過後
                    ├── lastEventTime_ == 0 → IsTraceSessionAliveLocked() のみ
                    ├── (now - lastEvent) > STARVATION_MS (60s)
                    │     ├── delta lostEventCount_ > LOST_EVENT_THRESHOLD (10) → false
                    │     └── !IsTraceSessionAliveLocked() → false
                    └── その他 → true
```

#### IsTraceSessionAliveLocked()

`ControlTraceW(EVENT_TRACE_CONTROL_QUERY)` でセッションの生存を確認する。結果は `TRACE_CHECK_CACHE_MS` (1 秒) キャッシュし、連続呼び出しの ETW API コストを抑制する。

#### ウォームアップ猶予 (§9.15-A)

`Start()` で `startTime_` を記録し、120 秒間は無条件 healthy を返す。ブートストームからの静穏遷移中に false unhealthy が発生し不要な ETW 再起動が連鎖するのを防止する。

#### イベント枯渇判定 (§9.15-B)

60 秒以上イベントが届いていない場合、まず `lostEventCount_` のデルタ (前回チェックからの増分) を確認する。デルタが閾値 (10) を超過する場合はバッファオーバーフローによる unhealthy。超過しない場合は ETW セッション生存クエリで最終判定する。これにより、idle (正常な無イベント状態) と ETW セッション死を区別する。

#### スレッドセーフティ

`IsHealthy()` は `const` メンバ関数だが、mutable なヘルスチェック状態 (`lastCheckedLost_`, `lastTraceCheckTime_`, `cachedTraceAlive_`) を更新する。これらは `stopMtx_` で保護される。

EngineCore は 30 秒ごとに `IsHealthy()` を呼び出し、不健全な場合は `RestartETW()` で ETW セッションの再起動を試みる (復帰確認中は試みない)。再起動に失敗した場合、`DEGRADED_ETW` モードに遷移する。`DEGRADED_ETW` からは、10 分ごとに再起動を試み、イベントの受信を確認したら `NORMAL` に戻る (アクセス拒否のときは試みない。§15.3)。アクセス拒否かどうかは `ProcessMonitor::LastStartStatus()` で判断する (`Start()` の、最後に失敗した `StartTraceW`・`EnableTraceEx2` の status。`Start()` がそれらを越えれば 0)。

> **ETW 再起動時のイベント空白について**: ETW セッションの `Stop()` → `Start()` 中に極短時間のイベント空白が生じる可能性があるが、実害なし (確認済み)。Safety Net (10 秒間隔) が常時稼働しており、空白中に EcoQoS が再適用されても次回 Safety Net チェックで検出・解除される。ETW ヘルスチェック (30 秒インターバル) + 自動再起動機能の組み合わせで対処している。

### 7.4 静的インスタンスポインタ (§9.15-C)

ETW コールバックは C API であり、`this` ポインタを受け取れない。`ProcessMonitor::instance_` (`std::atomic<ProcessMonitor*>`) 静的メンバで唯一のインスタンスへのルーティングを行う。`Start()` で release store、`Stop()` で `nullptr` に release store、`EventRecordCallback` で acquire load してローカル `self` にスナップショットする (TOCTOU 回避)。

### 7.5 ETW シャットダウン契約 (§9.15-D)

後始末 (`ReclaimLocked()`。`Stop()` と `Start()` の両方が呼ぶ) は以下の順序を厳守する。順序逆転はデッドロックを引き起こす (`ProcessTrace()` は `CloseTrace()` 前に返らないため)。

```
1. stopRequested_ = true          (コールバック早期リターンガード)
2. CloseTrace(traceHandle_)       (ProcessTrace をアンブロック)
3. ControlTrace(STOP)             (セッション終了)
4. consumerThread_.join()          (コールバックドレイン完了待機)
5. instance_ = nullptr / running_ = false  (join 後のみ安全)
```

ステップ 1〜3 は `stopMtx_` ロック下で実行し、IPC スレッドの `IsHealthy()` との race を排除する。ステップ 4 (join) は `stopMtx_` の外で実行し、IPC スレッドの不必要なブロックを回避する。

`ControlTraceW(STOP)` の戻り値は `ERROR_SUCCESS`, `ERROR_MORE_DATA`, `ERROR_WMI_INSTANCE_NOT_FOUND` を正常系として扱い、それ以外は `LOG_DEBUG` で記録する。

**開始・停止の直列化と、どの状態からでもできる後始末**:

- `Start()` と `Stop()` は、`lifecycleMtx_` で全体 (join を含む) を直列化する。`IsHealthy()` は取らない。取る順序は `lifecycleMtx_` → `stopMtx_` だけ。コンシューマーのスレッドは `lifecycleMtx_` を取らないので、取ったまま join してもデッドロックしない。エンジンの停止 (`EngineCore::Stop()`) と、制御スレッドの再起動 (`RestartETW()`) が重なっても、2 つの `Stop()` が同じスレッドを join することはない。
- 後始末をするかどうかは、`running_` ではなく、残っているもの (`running_`、join できるコンシューマーのスレッド、`sessionHandle_`、有効な `traceHandle_`) で決める。どれも残っていなければ何もしない。`Stop()` は何度呼んでも安全。
- コンシューマーが自分で終わった場合 (`OpenTraceW` の失敗、`ProcessTrace` が返った場合) は、`running_` が偽になる一方、join できるスレッドが残る。以前は `Stop()` が `running_` を見て何もせずに戻り、次の `Start()` が join できるスレッドへ `std::thread` を代入して `std::terminate` になっていた。今は `Stop()` も `Start()` (最初に後始末を呼ぶ) も、残ったものを回収する。
- コンシューマーは、`OpenTraceW` が返したハンドルを `stopMtx_` の下で `traceHandle_` に公開する。そのときに `stopRequested_` が立っていれば、公開せずに `CloseTrace` して終わる (`OpenTraceW` の途中で停止が来ても、ハンドルが残らない)。`ProcessTrace` にはローカルのコピーを渡す。
- `Start()` は、ヘルスの状態 (`lastCheckedLost_`、`lastTraceCheckTime_`、`cachedTraceAlive_`) の初期化と、`sessionHandle_` の公開を、`stopMtx_` の下で行う (`IsHealthy()` が再起動の途中の状態を読まない)。

**セッション名の接頭辞**: セッション名は `<接頭辞><PID>`。接頭辞はコンストラクターで渡し、既定は `UnLeafProcessMonitor_` (サービス)。`Start()` の孤児セッションの掃除 (§12.11) は、自分の接頭辞で始まる他のセッションだけを止める。ユニットテストは、本番と前方一致しない一意の接頭辞 (`UnLeafTest_<PID>_<名前>_<時刻>_`) を使うので、稼働中のサービスのセッションにも、並列に動く他のテストのセッションにも触れない。`SessionName()` で名前を取れる。

### 7.6 ETW 信頼性強化 (v1.0.2)

#### Zombie Session Cleanup

`Start()` は `StartTraceW` の前に `CleanupOrphanedSessions(sessionName_, sessionPrefix_)` を呼び、前のインスタンスが残した孤児セッション (自分と同じ接頭辞で、自分以外のもの) を `QueryAllTracesW` で見つけ、`ControlTraceW(0, name, props, EVENT_TRACE_CONTROL_STOP)` で止める。手順と安全性は §12.11。

**目的**: 前回の異常終了やクラッシュで同名セッションが残存した場合、`StartTraceW` が `ERROR_ALREADY_EXISTS` を返して ETW が起動できなくなる問題を防止する。

#### Lost Event Detection

ETW コールバック内で `EVENT_TRACE_TYPE_LOST_EVENT` opcode を監視する。バッファオーバーフロー等でイベントがドロップされた場合、`LOG_ALERT` を発行し累積カウント (`lostEventCount_`) をインクリメントする。

```cpp
if (pEvent->EventHeader.EventDescriptor.Opcode == EVENT_TRACE_TYPE_LOST_EVENT) {
    ++lostEventCount_;
    LOG_ALERT(L"[ETW] Lost event detected. Cumulative: " + std::to_wstring(lostEventCount_));
    return;
}
```

**目的**: ログにバッファオーバーフローの兆候を記録し、Safety Net や ETW 設定チューニングの参考情報を提供する。

---

## 8. IPCServer

### 8.1 Named Pipe 構成

| 項目 | 値 |
|------|-----|
| パイプ名 | `\\.\pipe\UnLeafServicePipe` |
| アクセスモード | `PIPE_ACCESS_DUPLEX \| FILE_FLAG_OVERLAPPED`。このプロセスがインスタンスを 1 つも持っていないときに作る最初のインスタンスだけ、`FILE_FLAG_FIRST_PIPE_INSTANCE` を付ける (§8.3) |
| パイプモード | `PIPE_TYPE_MESSAGE \| PIPE_READMODE_MESSAGE` |
| インスタンス数 | `PIPE_UNLIMITED_INSTANCES` を指定。実際には、接続待ちの間は 1 つ、要求の処理中だけ最大 2 つ (処理中 1 + 次の待ち受け 1。§8.3) |
| バッファサイズ | 65,536 バイト (入出力各) |
| セキュリティ | DACL: SYSTEM + Administrators のみ |
| I/O タイムアウト | 5,000 ms (`kIoTimeoutMs`。要求の読み込みと応答の書き込みの 1 回ごと。期限切れと停止では I/O を取り消し、その完了を待ってから戻る) |
| クライアントの接続 | Manager は識別の水準 (`SECURITY_SQOS_PRESENT \| SECURITY_IDENTIFICATION`) でつなぐ。Service はクライアントの資格で何もしない (§8.2) |

### 8.2 認可モデル

```
  クライアント接続
       │
       ▼
  コマンド受信 (IPCMessage)
       │
       ▼
  GetCommandPermission(cmd) → PUBLIC / ADMIN / SYSTEM_ONLY
       │
       ├── PUBLIC  → 認可スキップ → ProcessCommand()
       │
       ├── ADMIN   → ImpersonateNamedPipeClient()
       │              OpenThreadToken(OpenAsSelf = TRUE)
       │              IsTokenAdmin() → true → ProcessCommand()
       │                             → false → RESP_ERROR_ACCESS_DENIED
       │
       └── SYSTEM_ONLY → ImpersonateNamedPipeClient()
                         OpenThreadToken(OpenAsSelf = TRUE)
                         IsTokenSystem() || IsTokenAdmin()
                           → true → ProcessCommand()
                           → false → RESP_ERROR_ACCESS_DENIED
```

スレッドのトークンは、このプロセス (LocalSystem) の資格で開く (`OpenAsSelf = TRUE`)。クライアントが識別の水準しか許していなくても、グループの所属 (`CheckTokenMembership`) は確かめられる。番号 10 (旧 `CMD_SET_LOG_ENABLED`) を含む未知のコマンドは `SYSTEM_ONLY` として扱う。

### 8.3 サーバーループとコマンド処理

サーバーループは Overlapped I/O を使用して停止シグナルとの同時待機を実現する。待ちの部品は `pipe_io.h/.cpp` (`unleaf::pipe_io`) にまとめる:

| 関数 | 動作 |
|------|------|
| `CreatePipeInstance(name, first, sa, bufferSize)` → `HANDLE` | 上の §8.1 の引数でインスタンスを作る。`first` なら `FILE_FLAG_FIRST_PIPE_INSTANCE` を付ける。失敗は `INVALID_HANDLE_VALUE` で、理由は呼び出し側が `GetLastError` で取る (名前がすでにあれば `ERROR_ACCESS_DENIED`) |
| `ConnectPipe(pipe, timeoutMs, stopEvent)` | 接続を待つ。呼ぶ前につながっていた (`ERROR_PIPE_CONNECTED`) ものも完了 |
| `ReadPipe(pipe, buffer, size, timeoutMs, stopEvent)` | 1 回の読み込みで、ちょうど `size` バイトを読む。大きいメッセージは失敗 |
| `WritePipe(pipe, buffer, size, timeoutMs, stopEvent)` | 1 回の書き込み (1 メッセージ) で `size` バイトを書く |

`ConnectPipe`・`ReadPipe`・`WritePipe` の結果は `Done` / `Timeout` / `Stopped` / `Failed`。I/O の完了 (`overlapped.hEvent`) と停止のイベントを `WaitForMultipleObjects` で待ち、完了でなければ `CancelIoEx(pipe, &overlapped)` の後に `GetOverlappedResult(..., TRUE)` で完了を待ってから戻る (戻った時点で I/O は残らない。取り消しの間に完了したものは `Done`)。

```
ServerLoop()
  │
  ├── PipeSecurityDescriptor 初期化
  │   失敗 → "IPC disabled" → return (DACL なしでは起動しない)
  │
  ├── next = INVALID (次の接続のために作り置いたインスタンス)
  │
  ├── while (!stopRequested_)
  │   │
  │   ├── pipeHandle = next (あれば。next は空に戻す)
  │   │   無ければ CreatePipeInstance(first = true)   ← 名前を 1 つも持っていないときだけ
  │   │   失敗 → consecutiveFailures++
  │   │          ERROR_ACCESS_DENIED (ほかのプロセスが同じ名前を持っている) → ALERT (続いている間は 1 回)
  │   │          10 回連続失敗で LOG_ERROR (エラーコード付き)
  │   │          backoff = 1000 * 2^min(failures-1, 4) ms (1・2・4・8・16 秒、5 回目以降は 16 秒)
  │   │          後退は stopEvent_ を待つ (停止ならすぐ抜ける) → continue
  │   │   ALERT の後に作れたら INFO "the pipe is available again"
  │   │
  │   ├── ConnectPipe(pipeHandle, INFINITE, stopEvent_)
  │   │   Stopped → CloseHandle → break
  │   │   Done 以外 → CloseHandle → continue
  │   │
  │   ├── next = CreatePipeInstance(first = false)   ← 処理の前に次を作る
  │   │   失敗しても続ける
  │   │
  │   ├── HandleClient(pipeHandle)
  │   ├── next が無ければ、もう一度 CreatePipeInstance(first = false)
  │   │   (処理したインスタンスが名前を持っている間に。作れなければ次の回は first = true から)
  │   └── CloseHandle(pipeHandle)
  │
  └── next があれば CloseHandle(next)
```

インスタンスをフラグなしで作るのは、このプロセスが別のインスタンスを持っている間 (作り置き) だけである。名前を 1 つも持っていないときは、必ず `FILE_FLAG_FIRST_PIPE_INSTANCE` で作る。

次の待ち受けを処理の前に作るのは、1 要求 1 接続のクライアント (Manager は 3 秒ごとに `CMD_GET_STATS` → `CMD_HEALTH_CHECK` を続けて送る) の 2 件目が、処理中のインスタンスを閉じて次を作るまでの間に当たって失敗しない (`ERROR_FILE_NOT_FOUND`・`ERROR_PIPE_BUSY`) ようにするため。処理は今までどおり 1 つのスレッドで 1 件ずつで、処理中に来た接続は、前の要求の処理が終わってから受ける。Service の停止時は作り置きも閉じるので、そこにつないで待っているクライアントは `ERROR_BROKEN_PIPE` で戻る。

#### HandleClient の詳細フロー

```
HandleClient(pipeHandle)
  │
  ├── ReadPipe(header, 5s, stopEvent_)
  │   → IPCMessage { command, dataLength } を読み取り
  │   Done 以外 → return
  │
  ├── AuthorizeClient(pipeHandle, command)
  │   UNAUTHORIZED → SendResponse(RESP_ERROR_ACCESS_DENIED)
  │                  → return
  │
  ├── Data 読み取り (dataLength > 0 の場合)
  │   サイズ検証: >= UNLEAF_MAX_IPC_DATA_SIZE → RESP_ERROR_INVALID_INPUT
  │   ReadPipe(data, 5s, stopEvent_)   Done 以外 → return
  │
  ├── ProcessCommand(command, data)
  │   ├── 入力バリデーション (ADD_TARGET, REMOVE_TARGET, SET_INTERVAL)
  │   ├── ハンドラ検索 (handlers_ map)
  │   └── デフォルトハンドラ (GET_STATUS, STOP_SERVICE, GET_LOGS, etc.)
  │
  └── SendResponse(pipe, RESP_SUCCESS, responseData)
      WritePipe(header, 5s, stopEvent_) → WritePipe(data, 5s, stopEvent_) (data が空でなければ)
```

- 応答の書き込みは、相手が読まなければ 5 秒で打ち切り、Service の停止ではすぐに打ち切る (IPC のスレッドと `IPCServer::Stop` の join が待たされない)。`FlushFileBuffers` はしない: 書いた応答は、サーバー側がインスタンスを閉じた後もクライアントが読める。
- 失敗時の復旧: `CreateNamedPipeW` が連続失敗した場合、指数バックオフ (1 秒から倍に増やし、5 回目以降は 16 秒) で再試行する。後退の待ちは停止のイベントで打ち切る。

### 8.4 メッセージフォーマット

#### リクエスト
```
struct IPCMessage {
    IPCCommand command;    // uint32_t (コマンドID)
    uint32_t dataLength;   // 後続データサイズ
    // [dataLength バイトのデータ]
};
```

#### レスポンス
```
struct IPCResponseMessage {
    IPCResponse response;  // uint32_t (応答コード)
    uint32_t dataLength;   // 後続データサイズ
    // [dataLength バイトのデータ]
};
```

入力バリデーション:
- `CMD_ADD_TARGET` / `CMD_REMOVE_TARGET`: `IsValidProcessName()` による名前検証 (§17.3 参照)
- `CMD_SET_INTERVAL`: 範囲チェック (10 ~ 60,000 ms)
- データサイズ上限: `UNLEAF_MAX_IPC_DATA_SIZE` (65,536 バイト)

### 8.5 文字列変換ユーティリティ (win_string_utils.h)

`ipc_server.cpp` は UTF-8 ↔ ワイド文字列変換にローカル実装ではなく、共通ユーティリティ `win_string_utils.h` を使用する。

```cpp
// src/common/win_string_utils.h
namespace unleaf {
    std::wstring Utf8ToWide(const char* s);   // UTF-8 → std::wstring
    std::string  WideToUtf8(const wchar_t* s); // std::wstring → UTF-8
}
```

| 関数 | 動作 | エラー時 |
|------|------|---------|
| `Utf8ToWide(const char*)` | `MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS)` | `"(conv_error)"` を返す |
| `WideToUtf8(const wchar_t*)` | `WideCharToMultiByte(CP_UTF8, 0)` | `"(conv_error)"` を返す |

`ipc_server.cpp` での使用箇所: `CMD_ADD_TARGET` / `CMD_REMOVE_TARGET` のプロセス名変換、`CMD_GET_STATUS` の応答の `version` (`VERSION` 定数の変換。応答の組み立ては `engine_logic::FormatStatusJson`)。

---

## 9. 設定管理 (UnLeafConfig)

### 9.1 INI フォーマット

```ini
; UnLeaf Configuration
; Auto-generated - Do not edit while service is running

[Logging]
; Log level: ERROR, ALERT, INFO, DEBUG
LogLevel=INFO
; Log output: 1=enabled, 0=disabled
LogEnabled=1
; Crash minidump writer: 1=enabled, 0=disabled (default)
CrashDump=0

[Manager]
; Manager だけが使う (ウィンドウの位置・ログの列の順・言語・配色)。保存したものだけが書かれる
WindowX=100
WindowY=100
WindowWidth=900
WindowHeight=600
Maximized=0
LogColumnOrder0=0
LogColumnOrder1=1
LogColumnOrder2=2
Language=ja
Theme=standard

[Targets]
chrome.exe=1
firefox.exe=1
game.exe=0
```

#### セクション定義

| セクション | キー | 値 | 説明 |
|-----------|------|-----|------|
| `[Logging]` | `LogLevel` | ERROR / ALERT / INFO / DEBUG | ログ出力レベル |
| `[Logging]` | `LogEnabled` | 0 / 1 | ログ出力の有効/無効 |
| `[Logging]` | `CrashDump` | 0 / 1 | 未処理例外発生時の MiniDump 書き出し (既定=0、無効)。有効化すると `<install dir>\crash\UnLeaf_Service_YYYYMMDD_HHMMSS.sss.dmp` に出力 (§11.6 参照) |
| `[Manager]` | `WindowX`・`WindowY`・`WindowWidth`・`WindowHeight`・`Maximized` | 整数 / 0 / 1 | Manager のウィンドウの位置・大きさ・最大化。Service は読み飛ばす |
| `[Manager]` | `LogColumnOrder0`〜`2` | 整数 | ライブログの列の並び |
| `[Manager]` | `Language` | `ja` / `en` | Manager の表示言語 (なければ OS のロケール) |
| `[Manager]` | `Theme` | `standard` / `windows` | Manager の配色 (なければ standard) |
| `[Targets]` | `<process_name>` | 0 / 1 | ターゲットプロセス (0=無効, 1=有効) |

- BOM 付き UTF-8 に対応 (先頭 3 バイトの自動ストリップ)
- 不明なセクションは警告ログ出力後にスキップ (`[Logging]`・`[Manager]`・`[Targets]` が既知)
- 不正な対象 (`IsValidTargetEntry()` 不合格。名前とパスの規則は §17.3) はスキップ。キーが UTF-8 として正しくない対象 (Shift_JIS のパスなど) は、置換文字に変えて適用せず、スキップする
- クリティカルプロセス名は `IsCriticalProcess()` でブロック
- ファイルサイズ上限: 1 MB (超えた場合は読めないファイルとして扱う。§9.6.3)
- **壊れた見出し**: `[` で始まり `]` で終わらない行 (例: `[Targets`、`[Targets] ; メモ`) があれば、読めた分の設定は従来どおり反映するが、保存を止める (§9.6.3)。パーサーはこの行を見出しと認識できず、後続の行を直前のセクションに入れてしまうため、そのまま全体を保存すると、その行以降の設定が失われる
- **UTF-8 として正しくない行**: コメント以外の行に UTF-8 として正しくないバイト列 (Shift_JIS で保存した日本語のパスなど) があれば、同じく読めた分は反映するが、保存を止める。全体を保存すると、その行の元のバイト列が置換文字に変わって失われるため。コメント行は対象外 (全体の保存はコメントを以前から書き出さないので、新たに失われるものはない)
- **UTF-16 などで保存されたファイル**: 先頭が UTF-16 の BOM (`FF FE`/`FE FF`) か、NUL を含む内容は、読めないファイルとして扱う (§9.6.3 の `Failed`)。パーサーには空の設定に見えるため

### 9.2 変更検知

- `FindFirstChangeNotificationW` でベースディレクトリの `FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SECURITY` を監視 (保存は一時ファイルのリネームで行うため、ファイル名の変更も監視する。権限の変更は、弱いために使わなかった INI の権限を直したときに読み直すため。v2.0.0)
- ディレクトリレベルの通知のため、ログファイルの書き込みでも発火する
- **デバウンス**: `CONFIG_DEBOUNCE_MS` (2s) で false positive を抑制
- `HasFileChanged()`: ファイル更新時刻が前回と異なるか確認 (INI ファイル以外の変更を排除)
- 監視ハンドルを作れなかった場合 (起動時) や、`FindNextChangeNotification` が失敗した場合は、待機配列の該当位置に一度もシグナルしないイベント `configPlaceholderEvent_` を置く。制御ループ (再適用キュー、Safety Net、プロセス終了処理) は止まらない。以後の設定変更は、サービスを再起動するまで検知されない (既存の ALERT のとおり)。再登録の失敗の直前に受け取った通知は `configChangePending_` に残るため、再読み込みが 1 回だけ行われうる

### 9.3 リロードフロー

```
FindFirstChangeNotification 発火
  │
  ▼
configChangePending_ = true
FindNextChangeNotification() (次回通知を再登録)
  │
  ▼ (2s debounce 経過後)
configChangePending_ = HandleConfigChange()
  │
  ├── HasFileChanged() → false → return false (false positive)
  │
  ├── HasFileChanged() → true
  │     │
  │     ▼
  │   UnLeafConfig::Reload()
  │     ├── Retry (他のプロセスが書き込み中)
  │     │     → 前の設定のまま。return true (次の起床時に再試行。遅くとも Safety Net の 10s)
  │     ├── Failed / NotFound
  │     │     → 前の設定のまま。ポリシーの再適用もしない。return false
  │     │     (警告は失敗が続く間 1 回だけ。成功したら "[CONFIG] Config file readable again")
  │     └── Ok
  │     │
  │     ▼
  │   ログレベル・有効/無効を反映
  │     │
  │     ▼
  │   before = CopyTargetMatchSets() (照合の集合の写し。targetCs_)
  │   RefreshTargetSet() (照合の集合 targetNameSet_・targetPathSet_ などを更新)
  │     │
  │     ▼
  │   ApplyProactivePolicies() (レジストリの設定と同期、policyPaths_ の作り直し。§10.5)
  │   targetsChanged = CopyTargetMatchSets() != before
  │   LOG_DEBUG "[CONFIG] Reloaded: N name + M path targets" (変わらなければ " (targets unchanged)")
  │     │
  │     ▼
  │   CleanupRemovedTargets() (系譜で判定し、対象でなくなったプロセスの追跡を解除。§9.4。
  │                            集合が変わらなければ何も外れない)
  │   targetsChanged のときだけ: targetGeneration_++ (trackedCs_ の下)、removedParents_.Clear()
  │     (キューにある子の要求は新しい設定で判断。§4.3.1)
  │     │
  │     ▼
  │   ApplyPoliciesToTrackedTargets() (追跡中に対象になったプロセスのレジストリの設定。§10.5)
  │     │
  │     ▼
  │   InitialScan() (新ターゲットのスキャン)
```

### 9.4 CleanupRemovedTargets (系譜による判定)

設定の読み込みのたびに、対象でなくなったプロセスの追跡を解除する。判定は、親が今追跡の表にあるかではなく、**追跡した理由 (系譜) が今の設定の対象に当たるか**で行う (v2.0.0)。

**系譜** (`TrackedProcess::lineage`、`engine_logic::Lineage`): 追跡中のプロセスごとに、自身と、追跡の時点の祖先の (畳んだ名前, 正規化したパス。未解決なら空) の集合 (`ImageIdentity`)。

- 登録 (`ApplyOptimizationWithHandle`) のときに `trackedCs_` の外で作り (`ExtendLineage(祖先の集合, 本人)`)、挿入と一緒に表に入れる。親と子で同じ集合を共有し、本人がすでに入っていれば親の集合をそのまま使う (同じ実行ファイルが繰り返し起動しても増えない)。
- 登録の後に変わるのは、Safety Net が未解決だったパスを解決したときだけ: 本人の (名前, 解決したパス) を足す (`trackedCs_` の下で差し替える)。以後に起動した子は、それを継ぐ。ほかのプロセスは足さない (走査で PID を再利用した別の対象が親に見えても、入らない)。
- 祖先の集合: ETW の子は §4.3.1 (`ChildAncestorLineage`)。縮退モードの走査の子は、今追跡中の親の系譜。全スキャンの子孫とルートは §12.10 (`ScanAncestorLineages`。子孫には、そのスキャンで登録したルートの今の系譜と (名前, パス) も足す)。30 秒の控えの走査 (`TryApplyIfMissedTarget`) は、一覧の親が追跡中ならその系譜。ETW のルート (名前・パス・ファイル名の救済) は空。
- 削除した親の記録 (`removedParents_`) は、その親の系譜も持ち、記録と一緒に消える。
- 終了した親の記録 (`exitedParents_`。§4.3.1) は、系譜に本人の (名前, パス) を足したものを持つ。照合の集合が変わる読み込みでは、世代を進めるのと同じ `trackedCs_` の保持の中で、それが今の対象に当たらない記録を消す (`ExitedParents::RetainMatching`)。外した対象の、終了した親の遅れた子は拾わない。当たる記録は残り、以後に届いた子は今の世代で入る。集合が変わらない読み込みでは何もしない (v2.0.0)。

```
CleanupRemovedTargets()
  │
  ├── targets = CopyTargetMatchSets() (照合の集合の写し。targetCs_)
  │
  ├── CSLockGuard(trackedCs_)
  │   └── 各追跡中プロセス: 次のどちらにも当たらなければ remove
  │       ├── LineageMatchesTargets(lineage, targets)  (系譜のどれか)
  │       └── ImageMatchesTargets({名前, 今の fullPath}, targets)
  │           (本人の今の姿。追跡の後に Safety Net で解決したパスも使う)
  │
  └── 各 remove 対象: RemoveTrackedProcess(pid) (trackedCs_ の外)
      LOG_DEBUG "Removed N tracked processes (targets changed)"
```

**当たるとする条件** (`engine_logic::ImageMatchesTargets`): 名前が名前の対象にある、パスが登録パス (またはその実体のパス) にある、名前が登録パスのファイル名 (`pathFileNames`) にある、のどれか。3 つ目は、ファイル名で追跡する経路に合わせる: ETW の `TryApplyByPath` のファイル名の救済 (パスが取れた場合) と、30 秒の控え `TryApplyIfMissedTarget` (パスに関係なく、ファイル名の候補を追跡する)。そのため、パスが空でも名前が `pathFileNames` にあれば残す。登録パスと違う実体のファイル名 (`pathAliasNames`) は、どちらの経路も使わないので使わない (パスの完全一致だけ)。ルートと子の区別、親の有無は見ない。

どのプロセスも、系譜か本人のどれかが当たったので追跡されている。そのため、照合の集合が変わらない読み込み (ログの設定や Manager のウィンドウの位置の保存) では何も外れない。

**動き**:
- 対象を外すと、その系統の子孫は、親が先に終了していても同じ回に外れる。
- 対象の子で自身も対象のものは、親の対象を外しても残る。親の対象が残っていれば、子の対象を外しても残る。
- 名前の対象を外しても、同じファイル名のパスの対象があれば、追跡中の同名のプロセスは残る (新しく起動した同名のプロセスもファイル名の救済で追跡される)。
- 親が終了した子は、その系統の対象が設定にある間は残る (終了すれば終了の通知で外れる)。

以前は、子は親が表になく自身の名前が対象でなければ外し、ルートはパスの対象があればパスの完全一致だけで判定していた。そのため、対象を変えない読み込みでも、次のプロセスが外れた。
- 親が終了した子 (自身は対象でない): どの走査も拾い直さないので、以後 EcoQoS が外れなかった。
- ファイル名の救済で追跡したルート: 20 秒の全スキャンはパスの完全一致なので拾い直さない。30 秒の控えの走査 (追跡中のプロセスがあるときだけ動く) はファイル名で拾い直しうるが、その走査が届くまでは EcoQoS が外れない (実測では、読み込みの後 15 秒の間、付けた EcoQoS が外れなかった)。
- パスの対象があるときの名前の対象のルート: 毎回外れて、直後の全スキャンで追跡し直していた (フェーズと違反の回数が消える)。

**残る制限**:
- 系譜は登録の時点の記録なので、次の場合は子孫が外れる。(a) 追跡の後に祖先を対象に加え、子孫自身の対象を外した。(b) 子孫に渡した祖先の系譜に、祖先の解決済みのパスが入っていなかった (渡した後に Safety Net が解決した。ETW の子がコールバックで写した系譜だけを使う場合、写した後の解決は入らない。削除した親の記録も使う場合は、記録の時点の系譜が入る。§4.3.1) うえで、名前の指定を外して、ファイル名の違う別名のリンクの指定だけを残した。どちらも、同じ読み込みの `InitialScan()` が子孫まで辿れれば、祖先の系譜つきで追跡し直す。走査は設定のルートに加えて追跡中の起点 (§12.10) からも辿るので、対象の祖先が終了していても、途中の親が追跡中なら辿れる。途中の親も終了していると辿れない。
- 走査の親子の関係は、親と子の生成の順で確かめる (§12.10 の `DropReusedParentLinks`。親の方が新しいリンクは落とす)。順が分からない・同じとき、親が一覧にないときは、親の PID だけで判断する。終了した対象の PID を別の対象が引き継ぎ、順で見分けられないと、残った子はその対象の子に見え、走査で追跡し直すことがある。追跡済みのプロセスの系譜は走査で変えないので、その対象が終了していれば、元の対象を外したときに外れる。

### 9.5 JSON マイグレーション

旧バージョンの `UnLeaf.json` が存在し、`UnLeaf.ini` が存在しない場合、自動的に JSON → INI マイグレーションを実行する。

- 旧 JSON は nlohmann/json で文書全体を解析する。
- 次の場合はマイグレーションの失敗とし、INI を作らずに保存を止める (`Initialize()` は `false` を返す。Service は起動しない)。
  - 旧 JSON を読めない。
  - JSON として正しくない (途中で途切れたファイルを含む)。
  - 最上位がオブジェクトでない、または `targets` が配列でない。
  - 配列の要素がオブジェクトでない、`name` が空でない文字列でない、`enabled` があるのに真偽値でない (想定外の形の要素を黙って捨てないため)。
  - `name` に NUL や改行 (`\u0000`、`\n` などを復号したもの) を含む (書き出した INI が読めなくなるため)。
  - 旧 JSON が Service のプログラムより弱い (§9.6.5。v2.0.0)。Service でも Manager でも同じ (Manager が先に起動しても、その内容から INI を作らない)。
  - INI の作成に失敗した (作る INI の判定 (§9.6.5) に通らない場合を含む)。
- `"targets": []` のような正常な空の配列は成功として扱う。`enabled` がない要素は有効とする (従来どおり)。ほかのキーは無視する。
- INI に書いて同じ名前で読み戻せない名前 (`IsIniSafeTargetKey()` 不合格。`=` を含む、先頭が `[`・`;`・`#`・空白など) があれば、名前をログに出して移行を止める。
- INI は作成のみ (`createOnly`) で書く。他の UnLeaf プロセスが先に作っていれば、そちらを読む。
- **旧 JSON ファイルは、マイグレーションの成否にかかわらず削除しない** (以前は成功後に削除していた)。INI ができたあとは読まれないだけで、動作には影響しない。停電の直後や、上の検査をすり抜ける壊れ方の場合も、元のデータが残る。

### 9.6 保存と読み込みの安全性

#### 9.6.1 守る範囲

UnLeaf 自身の操作 (Manager と Service が同時に動く場合を含む) で、設定ファイルの内容を失ったり壊したりしない。停電や異常終了のあとも、元のファイルか新しいファイルのどちらかが完全な形で残る。UnLeaf 以外のプログラム (エディターなど) が書いた変更も、Manager の全体の保存で上書きしない: 保存の直前に今のファイルを読み、Manager が最後に読んだか書いた内容と違えば保存しない (§9.6.3。v2.0.0。以前は、Manager が再読み込みする前 (最長 1 秒) に保存すると、エディターの変更は失われた)。保存の直前の確認から置き換えまでの間に、ほかのプログラムが書いた場合は扱わない (UnLeaf の書き手どうしはミューテックスで順に書く)。

Service が使う設定ファイルは、Service のプログラムより弱くないものに限る (§9.6.5。v2.0.0)。

#### 9.6.2 保存 (`WriteFileAtomically`)

```
WriteFileAtomically(path, bytes, createOnly)
  │
  ├── (置き換え時) 既存ファイルの DACL を読む (保護フラグを含む)。読めなければ失敗 (元のファイルは残る)
  │     ボリュームが永続 ACL を持たない (FILE_PERSISTENT_ACLS がない: FAT32/exFAT) と確認できた場合だけ、コピーを省く
  ├── 同じフォルダに一意な一時ファイル <path>.<pid>-<n>.tmp を CREATE_NEW で作る (既存の名前は開かない)
  ├── 一時ファイルに DACL を写す (置き換え時。下の「DACL の写し方」。一致を確かめられなければ一時ファイルを消して失敗)
  ├── 書き込み → FlushFileBuffers
  ├── (guard があれば。INI の保存) 一時ファイルの所有者を Administrators にする (できなければ既定のまま)。
  │     置き換えのときは、元のファイルの必須の整合性ラベルも一時ファイルに写す。ラベルを読めない・写せない、
  │     または写した後の一時ファイルのラベル (レベルと no-write-up) が元と違うときは、一時ファイルを消して失敗。
  │     一時ファイルの所有者・DACL・ラベル・ボリュームをハンドルから読み、guard の判定 (§9.6.5) に
  │     通らなければ一時ファイルを消して Rejected (元のファイルは残る)。ACL のないボリュームでも判定する
  └── ハンドル経由のリネームで公開
        SetFileInformationByHandle(FileRenameInfoEx, POSIX_SEMANTICS | REPLACE_IF_EXISTS)
        使えないファイルシステム (FAT32/exFAT) では FileRenameInfo
        createOnly のときは置き換えない (既にあれば AlreadyExists)
        共有違反などは 50ms 間隔で最大 10 回やり直す。失敗したら一時ファイルをハンドル経由で消す
```

- 読み手は削除共有付きで開くため (§9.6.3)、POSIX のリネームは読み手がいても成功する。
- ファイルの所有者は保存したプロセスの既定の所有者になる (維持しない)。INI の保存では、Administrators にする (Manager を動かした管理者の個人の SID を所有者にしない。管理者の Manager と LocalSystem の Service のトークンは、このグループを所有者にできる。v2.0.0)。アクセス権 (DACL) は置き換えの前と同じものを付け、緩めない。
- **DACL の写し方** (`ApplyDacl`)。どの経路でも、公開の前に一時ファイルの DACL を読み、ACE の並び (各 ACE のバイト列) と保護の有無が元と一致することを確かめる。一致しなければ、一時ファイルを消して保存を失敗にする (元のファイルは残る)。自動継承のフラグ (`SE_DACL_AUTO_INHERITED`、SDDL の `AI`) は照合しない (誰がアクセスできるかには関わらないため)。
  1. 保護のない DACL: 元の DACL から明示的な ACE (`INHERITED_ACE` のないもの) だけを取り出し、一時ファイルのパスに `SetNamedSecurityInfoW` (`UNPROTECTED_DACL_SECURITY_INFORMATION`) で付ける。継承の ACE と自動継承のフラグは、OS がフォルダーから計算し直す (エクスプローラーや icacls と同じ手順)。パスで開くのは読み取り制御と書き込み制御のアクセスだけなので、共有なしで開いている一時ファイルのハンドルとは衝突しない。結果が元と一致すれば、それを使う (ふつうの場合)。
  2. 1 で一致しない場合 (フォルダーの権限の変更が既存のファイルに伝播していないなど): 継承し直した結果は使わず、元の DACL の ACE を `SetKernelObjectSecurity` でそのまま書く。`SetSecurityInfo` は Windows のバージョンによって継承の部分を計算し直すので、ここでは使わない。この経路では自動継承のフラグが落ちる (残すには `SE_DACL_AUTO_INHERIT_REQ` が要るが、それを付けるとカーネルが一時ファイルの今の継承の ACE、つまりフォルダーのものを合わせ直すため)。ACE の並びと保護の有無は元と同じ。
  3. 保護のある DACL と NULL DACL: 継承が関わらないので、ハンドル経由の `SetSecurityInfo` で写す。
  - 以前は保護のない DACL も `SetSecurityInfo` で写していた。そのため、Windows のバージョンによって自動継承のフラグが落ちたり、継承の部分が計算し直されたりした。
- 一時ファイルは異常終了のときに残ることがある。中身は使われないので、削除してよい。

`UnLeafConfig::Save()` は、プロセス間ミューテックス `Global\UnLeafConfigSave` (§14.2) を最長 2 秒待って取得し、今のファイルを確かめてから (§9.6.3) `WriteFileAtomically` で書き、結果を返す。ミューテックスを作れない・開けない・時間内に取れない場合は、保存を失敗にする (データを失わない側に倒す)。

#### 9.6.3 読み込み (`ReadWholeFile`) と保存の停止

- 書き込み共有を許さずに開く (`FILE_SHARE_READ | FILE_SHARE_DELETE`)。他のプロセスが書き込み用に開いている間は `Retry` になり、書きかけの内容を読まない。
- 更新時刻は読む前に取る。更新時刻を記録するのは `Ok` と `NotFound` のときだけである。`Retry` と `Failed` のあとは `reloadPending_` を立て、`HasFileChanged()` は更新時刻にかかわらず真を返す。次の確認 (Manager の 1 秒タイマー、Service の次の変更通知) で必ず読み直すため、権限の修復や、正常なファイルを元の更新時刻のまま戻す (バックアップからのコピーなど) 直し方でも復帰する。`reloadPending_` は、読み込みが `Ok`・`NotFound` になるか、保存・新規作成・移行に成功すると下ろす。失敗のログは、失敗が続く間 1 回だけ出す。解析はローカル変数に行い、成功したときだけ反映する。
- エディターで「Unicode」(UTF-16) として保存された INI は、パーサーには空の設定に見えるため、そのまま反映・保存すると設定が失われる。そのため読めないファイル (`Failed`) として扱う (§9.1)。
- `Reload()` の結果 (`ConfigLoadResult`):

| 結果 | 条件 | 設定 | 保存 |
|------|------|------|------|
| `Ok` | 読めた | 反映 | 再開 (見出しが壊れている、または UTF-8 として正しくない行があれば停止。§9.1) |
| `NotFound` | ファイルがない | 前の設定のまま | 変えない (上書きする相手がない) |
| `Retry` | 書き込み中 | 前の設定のまま | 変えない |
| `Failed` | 読めない (アクセス拒否、1 MB 超、UTF-16 などで保存されている)。Service では、Service のプログラムより弱いファイル (§9.6.5) も | 前の設定のまま | 停止 |

- 保存が止まっている間 (`IsSaveAllowed() == false`)、`Save()` は書かずに `false` を返す。読めない、または見出しが壊れたファイルを、メモリ上の設定で上書きしないため。ファイルを直して読み込みに成功すれば、保存は自動で再開する。ただし、Service のプログラムより弱いために止めた保存 (`Untrusted`。Manager) は、`IsSaveAllowed()` が直前の判定を返すだけで、`Save()` は今のファイルを判定し直し、直っていればその呼び出しで保存する (v2.0.0。権限の修正は更新時刻を変えないため。呼び出し側は `IsSaveAllowed()` を見て `Save()` を省かない)。
- 保存を止めた理由は状態として保持し (読めない (エラーコード付き)・初期化時に書き込み中のまま・UTF-8 のテキストでない・見出しが壊れている行 N・UTF-8 として正しくない行 N・旧 JSON の移行に失敗・Service のプログラムより弱い)、`Save()` の「Save skipped」のログと `DescribeSaveBlock()` で示す。`Initialize()` の失敗の分岐は、読み込みが記録した具体的な理由を上書きしない。
- **保存の直前の確認** (`Save()`。v2.0.0): ミューテックスを取ったあと、今のファイルを読み (書き込み中は 100 ms 間隔で最大 5 回やり直す)、次のときだけ置き換える。
  - ない (消された): 書く (以前と同じ)。ただし、メモリ上の設定が、弱いために使わなかったファイル (Manager が表示したもの) から来ているときは書かない (その内容から INI を作らない)。
  - 読めて、Service のプログラムより弱くなく (§9.6.5)、中身がこのプロセスが最後に読んだか書いたバイト列と同じ (`lastContentHash_`、FNV-1a 64 bit。改ざんの検出ではなく変化の検出)。
  - それ以外は書かずに `false` を返す。中身が違えば `reloadPending_` を立て、次の確認で読み直させる (ALERT「changed after it was read」)。弱ければ保存を止める (`Untrusted`)。読めなければ失敗 (ERROR)。
  - 記録するバイト列: 読み込みの成功 (`Ok`)、新規作成、移行で書いた INI、全体の保存の成功。更新時刻が同じまま中身が変わっても気づく (以前の変化の検知は更新時刻だけだった)。
  - Manager の呼び出し元は、保存の失敗をすでに扱う (対象の変更を元に戻してエラーを表示する、ログの設定はライブログに出す、ウィンドウの位置は捨てる)。
- `UnLeafConfig::ReadTargetsOf(iniPath, out)` (静的。v2.0.0): パスで指定した INI の対象の一覧だけを読む。読み込み (書き込み中は 100 ms 間隔で最大 3 回やり直す)・UTF-16 などの拒否・解析は `Reload()` と同じで、インスタンスの設定・状態は変えない。Manager が、自分の設定とは別のフォルダーの INI の対象をログに残すときに使う。
- `Initialize()`: ファイルがあれば、`Retry` の間だけ最長 2 秒 (100ms × 20 回) 読み直す。読めなければ保存を止めて `false` を返す (Service は起動しない)。見出しが壊れている場合や UTF-8 として正しくない行がある場合は、設定を反映して `true` を返す (従来どおり起動する) が、保存は止める。ファイルがなければ §9.5 の移行を試し、旧 JSON もなければ初期設定を作成のみ (`createOnly`) で作る。

#### 9.6.4 Service が INI を書く場合

Service が INI を書くのは、新規作成と JSON の移行 (どちらも作成のみ) だけである。Service がメモリ上の設定で INI の全体を保存すると、Manager が直前に保存した変更 (対象の追加など、Service がまだ再読み込みしていないもの) を上書きしてしまうため。`LogEnabled` の行だけを書き換える `PersistLogEnabled` (`CMD_SET_LOG_ENABLED` の処理) は、Manager がこのコマンドを送らなくなったので削除した (v2.0.0。ファイルへの記録は INI の `LogEnabled` だけで決まる。§11.3)。

#### 9.6.5 設定ファイルの信頼 (v2.0.0)

Service は LocalSystem で動き、設定に従ってレジストリ (IFEO・PowerThrottling) を書き、ほかのプロセスの省電力の設定を変える。設定を書ける人がそれを決めるので、Service が使う設定ファイルは、**Service のプログラム (同じフォルダーの `UnLeaf_Service.exe`) を書き換えられない人には書けないもの**に限る。プログラムを書き換えられる人に対しては、設定ファイルを守っても意味がない。また、この条件を満たさないファイルの内容を、満たすファイルに書き直さない (置き換えは元の DACL を写すが、所有者は書いたプロセスの既定になるため)。

判定 (`file_utils::NoWeakerThanProgram(file, program, trusted)`。純粋関数。`trusted` は SYSTEM と Administrators):

1. ファイルの所有者と DACL が読めない、NULL DACL、または許可・拒否のほかの種類の ACE (条件付き・オブジェクトの ACE など) がある → 不可。所有者・DACL と同じハンドルから、必須の整合性ラベル (`LABEL_SECURITY_INFORMATION`) も読む。
2. ファイルの**書ける人** (多めに数える): 所有者と、内容やアクセス権を変えられる権利 (`FILE_WRITE_DATA`・`FILE_APPEND_DATA`・`DELETE`・`WRITE_DAC`・`WRITE_OWNER`・`GENERIC_WRITE`・`GENERIC_ALL`) を許す ACE の SID。継承専用の ACE は数えない。OWNER RIGHTS の ACE は所有者として数える。拒否の ACE は差し引かない (多めに数えるので安全の側)。書ける人がすべて `trusted` → 可 (プログラムは見ない。プログラムのない場所の旧マニフェストの解除を含む)。
3. プログラムの所有者と DACL が読めない → 不可。プログラムの整合性ラベルが、ファイルの受け付ける整合性レベルからの書き込みを拒む (ラベルの no-write-up のレベルがファイルより高い。ラベルのないものは Medium の no-write-up として扱う) か、ラベルを読めない → 書き換えられる人を数えない (同じ許可の ACE でも、プログラムには書けない)。NULL DACL のプログラム → ラベルが拒まなければ可 (だれでも書き換えられる)。許可のほかの種類の ACE (拒否を含む) があるプログラムは、書き換えられる人を数えない (拒否で減った人を多めに数えない)。
4. プログラムの**書き換えられる人** (確かなものだけ数える): 本体を書き換えられる権利 (`FILE_WRITE_DATA`・`WRITE_DAC`・`WRITE_OWNER`・`GENERIC_WRITE`・`GENERIC_ALL`。追記だけ・削除だけは数えない) を許す ACE の SID と、所有者。OWNER RIGHTS の ACE があり、それが書き込みかアクセス権の変更を許さないときは、所有者も、所有権の取得だけを許された SID も数えない。
5. ファイルの書ける人のそれぞれが `trusted` か、プログラムの書き換えられる人に SID として入っていれば可。グループの包含は推定しない。
- ACL のないボリューム (FAT32/exFAT) のファイルは、プログラムが同じボリューム (ファイルのハンドルから読んだボリューム GUID で比べる) にあり、そのボリュームに ACL がないときだけ可とする (守れるものがない)。どちらかのボリュームが分からない場合や、ファイルだけがリンクなどで別のボリュームにある場合は不可。
- 判定の対象は、その時点の所有者と権限である。既存の設定ファイルの権限を変えるときは、内容も確かめる。

適用する経路 (`UnLeafConfig`。`Initialize(baseDir, TrustCheck)` で、Service は `Enforce`、Manager は `GuardWrites`):

| 経路 | 判定の相手 | 不可のとき |
|------|-----------|-----------|
| 読み込み (`LoadFromDisk`) | 内容を読んだのと同じハンドルの所有者と DACL | Service: 読めないファイルと同じ (`Failed`。起動時は `Initialize` が `false` で起動しない。再読み込みでは前の設定を保つ。`reloadPending_` で、権限を直せば同じ更新時刻でも読み直す。フォルダーの監視に `FILE_NOTIFY_CHANGE_SECURITY` を加え、権限だけを直しても変更の通知が来る (§9.2))。Manager: 内容は反映して表示するが、保存を止める (`SaveBlock::Untrusted`)。読み直しを繰り返さない (再描画を避ける)。`Save()` が今のファイルを判定し直し、直っていれば保存を再開する |
| 全体の保存 (`Save`) | 置き換える前に読んだ今のファイル | 書かない (ALERT) |
| 旧 JSON の移行 (`MigrateFromJson`) | 旧 JSON | 移行しない (`Initialize` は `false`。JSON は残す。ERROR) |
| INI を置き換える前 (保存・移行・新規作成) | 一時ファイル (所有者を Administrators にしたあと) | 置き換えない。一時ファイルを消し、元の INI を残す (ALERT。保存は失敗) |

- ログ: 読み込みで不可のとき、ファイルの名前、書ける人の SID と「Service のプログラムを書き換えられない」こと、直し方 (権限を確かめる) を ERROR で 1 回出す。可に戻れば INFO。
- 新規作成 (`CreateDefaultFile`) では元の内容がないので、読む側の判定はしない (置き換える前の判定はする)。
- ログのファイル (Service が書くだけで、読んで操作に使わない) は対象にしない。
- 旧形式のマニフェスト (§10.4) も同じ判定を使う。
- 所有者・DACL・整合性ラベルの読み取りは `file_utils::ReadFileSecurityOf(path, info)` (パス。フォルダーも開く (`FILE_FLAG_BACKUP_SEMANTICS`)) と `ReadFileSecurityOfHandle(h, info)` (開いているハンドル。v2.0.0) で行う。

---

## 10. RegistryPolicyManager

### 10.1 設計概要

RegistryPolicyManager は IFEO (exe 名単位) と PowerThrottle (パス単位) を分離管理する。同一 exe 名の複数パス (Chrome Stable + Canary 等) を独立管理可能。レジストリを変える前に、変える場所と元の値をマニフェストに記録し (先行記録)、戻すのは UnLeaf が書いた値だけにする (§10.3、§10.7)。

**設計契約**:
- EngineCore が `CanonicalizePath()` で完全正規化済みパスを生成する責務を持つ
- RegistryPolicyManager は canonical 入力を前提とする
- `NormalizePath()` は防御的処理（不正入力対策）としてのみ残す

**ロック設計**: `policyCs_` の中の I/O はゼロ。`policyCs_` の中のコードは `manifestCs_` を取らない。`SaveManifest()` だけが、`manifestCs_` を持ったまま `policyCs_` を短く取り (スナップショット)、最後に書いた保存が常に最新の状態になるようにする (§14.3)。

### 10.2 レジストリパス

UnLeaf は 2 つのレジストリ場所に書き込む:

#### A. PowerThrottle (パス単位)

```
HKLM\SYSTEM\CurrentControlSet\Control\Power\PowerThrottling
  値名: <exe フルパス> (例: c:\program files\app\app.exe)
  値型: REG_DWORD
  値:   1
```

#### B. IFEO (exe 名単位・グローバル)

```
HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\
  Image File Execution Options\<exe 名>\PerfOptions
  値名: CpuPriorityClass
  値型: REG_DWORD
  値:   3 (HIGH)
```

> UnLeaf が書く値は、この 2 つ (`CpuPriorityClass` と PowerThrottling のパス名の値) だけである。名前とパスの大文字小文字は、レジストリと同じ規則 (`FoldCase()`、§17.3) で同一視する。

> **書く名前とパスは、設定した対象のものだけ**: 名前だけの対象の名前 (と、その名前で検出したプロセスのパス)、パス指定の対象の登録パスの名前と、その登録パス・実体のパス (§10.5) に限る。実体のパスは、実体のファイルの名前が登録パスと同じとき (ジャンクション、同じ名前のファイルへのリンク) だけ含める。名前の違うファイルへのリンクの実体のパスと、その名前には書かない。対象の子プロセスは追跡・強制するが、子が対象でなければ、その名前とパスには書かない。

> **IFEO グローバルスコープ**: IFEO は exe 名ベースで OS レベルでグローバルに適用される。path target の IFEO は同名の別インストール先にも影響する。パス固有の差別化は PowerThrottle のみで行う。

### 10.3 エントリの状態と所有の記録

エントリは、IFEO (`ifeoMap_`: 名前 → エントリ) と PowerThrottle (`policyMap_`: 正規化したパス → エントリ) に分かれて、それぞれ次を持つ。

| 項目 | 内容 |
|------|------|
| 状態 | `APPLYING` (適用の途中) / `UNCONFIRMED` (記録はあるが、この起動ではまだ値を確かめていない。マニフェストから読んだものを含む) / `COMMITTED` (値を読み戻して確認済み) |
| 元の値 | UnLeaf が書く前にあった値 (DWORD)。なければ「なし」 |
| 作ったキー | IFEO のみ。UnLeaf が作った `PerfOptions` (ビット 1) と親の `<exe名>` (ビット 2) |
| removeFailed | メモリ上のみ。解除に失敗した印 (30 分ごとの `VerifyAndRepair()` が再試行する) |

```
APPLYING    → (書き込みと値の確認) → COMMITTED
APPLYING    → (失敗) → §10.7 の手順で戻す → 戻せればエントリを削除 / 戻せなければ UNCONFIRMED
UNCONFIRMED → (適用) 現在の値が UnLeaf の値なら、記録を引き継いで COMMITTED
                       そうでなければ、現在の値を新しい元の値にして書き込む → COMMITTED
COMMITTED   → (設定から外れた) → §10.7 の手順 → 削除
```

- **先行記録**: 記録の内容が変わるとき (新規、または元の値・作ったキーが変わるとき) は、レジストリを変える前にマニフェストを保存し、永続化する。保存できなければ、その場所には触れずに `false` を返す。PT と IFEO を同時に適用するときも、保存は 1 回である。記録が変わらず、現在の値が UnLeaf の値なら、保存も書き込みもせずに `COMMITTED` にする (起動時の確認の多くがこれに当たる)。
- **元の値**: 記録がないときは、書く直前の値を元の値とする (UnLeaf が書く値と同じ値でも記録する)。`UNCONFIRMED` のときは、現在の値が UnLeaf の値なら記録を引き継ぎ (前回の書き込みが残っている)、そうでなければ現在の値を新しい元の値にする (書き込まれなかった、または、その後に他者が変えた)。現在の値が DWORD でない、または読めないときは、その側を適用しない (ALERT)。
- **作ったキー**: IFEO の書き込みの直前に `PerfOptions` と親キーが存在しなければ、そのビットを記録する。記録のビットは消さない。
- `ApplyPolicy()` は PT 側と IFEO 側を別々のエントリとして扱う。片方だけ成功したとき、成功した側は記録に残り (解除の対象から漏れない)、`false` を返す。失敗した側は、次の機会 (起動時の `ApplyProactivePolicies()`、同じ実行ファイルの次のプロセス検出、設定変更) に改めて適用される。IFEO 側は、PT が `COMMITTED` のとき、30 分ごとの `VerifyAndRepair()` でも再試行される。SafetyNet の再試行には乗らない。
- 名前が 255 文字を超える (キー名の上限)、またはキー名に使えない文字を含むときは、IFEO を使わず (INFO ログ)、PT だけで成功とする。
- `HasPolicy()`: PT が `COMMITTED` で、IFEO も `COMMITTED` (または IFEO を使わない) のときだけ `true`。`IsPolicyValid()`: 上に加えて、レジストリの値 (3 と 1) を読み戻して確かめる。`UNCONFIRMED` を `COMMITTED` と見なさない。

### 10.4 マニフェスト永続化

マニフェスト `UnLeaf_policies.ini` は、「UnLeaf が変更したかもしれない場所と、元の値」を記録する。適用済みかどうかは書かない (起動のたびに現在の値を読んで確かめる)。

#### 形式 (UTF-8、先頭に BOM)

```
<BOM>; UnLeaf Registry Policy Manifest - Auto-managed. Do not edit.
[Format]
Version=2
I<TAB>chrome.exe<TAB>-<TAB>3
T<TAB>chrome.exe<TAB>2<TAB>c:\program files\google\chrome\application\chrome.exe
```

- `I` 行 (IFEO): 名前 (`FoldCase()` で畳んだもの)、元の `CpuPriorityClass` (`-` は値なし)、UnLeaf が作ったキーのビット (1 = `PerfOptions`、2 = 親キー)。
- `T` 行 (PowerThrottle): 名前、元の値 (`-` または 10 進数)、レジストリに書く値名 (パス)。
- 行は種類の 1 文字で始まり、区切りは TAB だけで、フィールドは切り詰めない。名前が `;` や `[` で始まっても、`=` を含んでいても、日本語でも、そのまま往復する。

#### 書き込み

- 保存は `WriteFileAtomically()` (§9.6.2) で、SYSTEM と Administrators だけにフルコントロールを与える、継承しない (保護された) DACL を付けて丸ごと置き換える。置き換えのあと、ハンドルのまま、名前が付いた状態でもう一度フラッシュする (`WriteFileAtomically()` の `flushRename`。リネームを永続化する)。INI の保存は、この追加のフラッシュを行わない。保存できなければ、呼び出し元はレジストリに進まない。
- TAB・CR・LF などの制御文字や、UTF-8 に変換できない文字を含むエントリ、絶対パスでない PT の値名は、保存せず、適用しない。
- 保存できるサイズは 4 MiB まで (読み込みと同じ上限)。超える保存は、ファイルの置き換えにも、レジストリの変更にも進まずに失敗する。
- 保存のスナップショットは `manifestCs_` の中で取る。最後に書いた保存が常に最新になる。エントリが 1 つもなければ、ファイルを削除する。

#### 読み込み

- `ReadWholeFile()` (§9.6.3) で読む (書き込み中は 100 ms 間隔で最大 3 回やり直す)。ファイルがなければ空 (正常)。読み込んだエントリは `UNCONFIRMED` になる。
- **BOM あり (新形式)**: 厳密な UTF-8 で、`[Format]` と `Version=2` があり、すべての行が解釈できて、最後の行まで改行で終わり (途中で切れていない)、フィールドに制御文字がなく、PT の値名が絶対パスのときだけ読む。
- **BOM なし (旧形式)**: 旧版 (v1.1.9 以前) の形式 (1 バイト = 1 文字。`[IFEOPolicies]`、`[PowerThrottlePolicies]`、`[AppliedPolicies]`) を読む。旧版が出力する構造だけを受け付ける。旧形式のエントリは、「元の値なし、作ったキーなし」として扱う (今までと同じ動き。旧版が作ったキーは、解除後に空のまま残りうる)。
  - 旧版は、`[IFEOPolicies]` と `[PowerThrottlePolicies]` の見出しを必ず両方書き (v1 の `[AppliedPolicies]` だけのファイルもある)、どの行も改行で終える。見出しがそろわない内容 (空、コメントだけ)、最後の行が改行で終わらないもの (途中で切れたもの)、名前やパスに制御文字を含むものは読まない。
  - 旧形式のファイルには DACL の取り決めがないので、次の 2 つを調べ、満たさなければ信頼できない扱いにする。ACL のないボリュームは、所有者も DACL もないので除く。
    - 所有者が SYSTEM か Administrators であること (一般ユーザーが作ったファイルに置き換えられていない)。
    - 同じフォルダーの Service の実行ファイル (`UnLeaf_Service.exe`) より弱くないこと (§9.6.5 の `NoWeakerThanProgram`。v2.0.0。以前は、実行ファイルの許可の ACE の SID だけを数え、拒否の ACE を見なかった)。マニフェストだけが、読み込むプログラムより弱いつなぎ目にならないようにする。旧版が継承した DACL は、実行ファイルと同じ権限であることが多い (フォルダーから継承するため)。
  - 読み込んだ旧形式は、起動の `Initialize()` で、保護された新形式に書き換える (できなければそのまま。以後は、所有者と DACL を確認できる)。
  - 旧版は、パス指定の対象のファイル名 (`[helper].exe` など) を、名前の行としてそのまま書いた。`[IFEOPolicies]` の中の、`[` か `;` で始まり `.exe` で終わる行は、名前として読む。
  - `[PowerThrottlePolicies]` の行の分け方 (`SplitPowerThrottleManifestLine()`) は、旧版と同じ比較規則 (ASCII だけを小文字にする) のまま。行の末尾が `<名前>=<名前>` に見えれば中央の `=` で、それ以外は最後の `=` で分ける。
- **IFEO の名前**は、空でない、255 文字以内、`\` と制御文字を含まないこと。

#### 解釈できない、または信頼できないマニフェスト

使うか拒むかの判定は `manifest::RefusalReason(parsed, security, program, aclOk, trusted)` (純粋関数。拒む理由、使えるなら空) にまとめてある (v2.0.0)。`LoadManifest()` はこれを呼び、Manager も同じ判定を使う。理由の文面と判定は以前と同じ。

次のときは、ファイルを上書きも削除もせず、記録を根拠にしたレジストリの変更を行わない (ERROR ログに理由と行番号を出す。ファイルを確認して、不要なら削除すると、次の起動で通常に戻る)。エンジン本体の EcoQoS の解除 (プロセス単位) は、今までどおり動く。

- 読めない、版が違う、UTF-8 や構造が不正、旧形式が途中で切れている (見出しがそろわない、空を含む)、見出しの外に行がある、知らない見出しがある、新形式が最後の行まで改行で終わっていない、BOM を失った新形式、所有者が SYSTEM / Administrators でない旧形式、または、実行ファイルより多くの主体が内容を書き換えられる旧形式。
- 新形式で、**信頼の判定**に通らない。判定は、読んだのと同じハンドルで所有者と DACL を調べて行う。所有者が SYSTEM か Administrators で、DACL が保護されていて、SYSTEM と Administrators にだけフルコントロールを許すときだけ信頼する。
- ACL を保持できないボリューム (FAT32・exFAT) に置いた新形式。そのボリュームでは、新形式の記録を作らず、レジストリの適用 (IFEO / PowerThrottle) を行わない (ALERT を出して、NTFS を勧める)。旧形式の記録は読めるので、その解除 (現在の値が UnLeaf の値のときの値の削除) だけは行い、済めば削除する。

#### 旧版に戻すとき

新形式のマニフェストは、旧版 (v1.1.9 以前) では読めず、適用済みの設定を解除できない。旧版に戻す前に、新版でサービスを登録解除し、マニフェストが削除されている (解除が済んでいる) ことを確かめる。

### 10.5 プロアクティブポリシー生成

v5 はリアクティブ (ETW 検出時のみ) からプロアクティブ (config 起点) に移行。

```
ApplyProactivePolicies() [Start (InitialScan の前) / HandleConfigChange 時]
  ├── path target (IsPathEntry=true)
  │   ├── CanonicalizePath(target.name) → canonical path (登録パス)
  │   ├── FileExistsW(canonical) ?
  │   │   ├── true  → ApplyPolicy(name, path)  [IFEO + PowerThrottle]
  │   │   │           ResolveFinalPath(canonical) → 実体のパス (ジャンクション・シンボリックリンク)
  │   │   └── false → ApplyIFEOOnly(name)       [IFEO のみ、PT は ETW フォールバックで適用]
  │   └── desiredNames に名前、登録パスの一覧に追加
  ├── name-only target
  │   └── ApplyIFEOOnly(name) → desiredNames / desiredNameTargets に追加
  ├── policyPaths = BuildPolicyPaths(登録パスと名前, 実体のパス)   [engine_logic]
  │   ├── パス → その登録パスの exe 名 (実体のパスは、ファイル名が登録パスと同じものだけ)
  │   ├── policyPaths_ = policyPaths  (targetCs_ の下。検出時の書き込みの判断に使う)
  │   └── desiredPaths = policyPaths のパス
  └── ReconcileWithConfig(desiredNames, desiredPaths, desiredNameTargets)
      └── config から除外されたエントリを registry + in-memory から削除
```

**ETW フォールバック: 追跡の条件と書き込みの条件 (§9.14)**: 追跡・強制は、対象の名前、パス指定の対象のパスまたはファイル名、追跡中のプロセスの子 (孫以下も) に行う。レジストリに書くのは、そのうち `ReconcileWithConfig` が残す記録と同じものだけで、書いた記録が次の設定の読み込みで解除されることはない。検出時 (`ApplyOptimizationWithHandle`)、SafetyNet の再試行 (§12.6)、設定の読み込みのあと (`ApplyPoliciesToTrackedTargets`) は、どれも `ApplyTargetRegistryPolicy()` を通り、`DecideRegistryPolicy()` (`engine_logic`) で判断する。

| プロセス | 判断 | 動作 |
|---|---|---|
| 名前が名前だけの対象 (`targetNameSet_`) と一致する (子として起動した場合も) | `Apply` (その名前) | name-only ターゲット (例: `chrome.exe=1`) は proactive 時に `ApplyIFEOOnly` のみ呼ばれ `policyMap_` に登録されないため、検出時に resolvedPath が取得できれば `HasPolicy` をバイパスして `ApplyPolicy` を呼ぶ (その名前のすべてのパスの PT を残すのと同じ)。SafetyNet の再試行と設定の読み込みのあとは、`HasPolicy` が偽のときだけ |
| パスが `policyPaths_` (登録パスと、ファイル名が同じ実体のパス) に入っている | `ApplyIfMissing` (登録パスの名前) | `HasPolicy` が偽のときだけ `ApplyPolicy` (起動時にファイルがなかった場合と、実体のパスの控え) |
| それ以外 (対象でない子、パス指定の対象とファイル名だけが一致する別の場所のプロセス、名前の違うファイルへのリンクの実体) | `None` | レジストリの層を呼ばない。追跡されていれば、プロセス単位の強制だけ |

**追跡中に対象になったプロセス**: 対象でない子は、追跡・強制されてもレジストリの設定を持たない。設定の読み込みで、その名前やパスが対象に加わったときは、`ApplyPoliciesToTrackedTargets()` が、追跡したときに保存したパス (`fullPath`) で判断し、欠けている設定を書く (次の起動を待たない)。

**ファイル I/O**: 判断そのもの (集合との比較) はファイルを開かない。検出側のプロセスのパスの取得 (`ResolveProcessPath()`。実行ファイルを開いて `GetFinalPathNameByHandleW`) は、この変更の前から同じで、新しい呼び出しは足していない。登録パスの実体の解決 (`ResolveFinalPath()`) は、`ApplyProactivePolicies()` (設定の読み込みと Service の起動) でだけ行う。`ResolveProcessPath()` も、プロセスが報告したパスの最終パスを `ResolveFinalPath()` で求める (開けない、または解決できないときは報告されたパスを `CanonicalizePath()` したもの)。長さの上限は 2 つある。(1) `ResolveFinalPath()` が返す最終パスは、`\\?\` を除いて `MAX_PATH` (260) 文字まで (対象の登録の上限と同じ)。これを超える最終パスは解決しない。短い登録パスから解決した実体のパスは、260 文字まで扱える。(2) `ResolveProcessPath()` がプロセスから取得するパス (`QueryFullProcessImageNameW`、終端込みで `MAX_PATH`) は 259 文字まで。プロセスが報告するパスが 260 文字以上のときはパスが空になり、パスの照合もファイル名の救済 (`TryApplyByPath`) も行わない。実体のパスの PowerThrottling の記録を書くのは、上の規則どおり、実体のファイル名が登録パスと同じ場合だけ。`ApplyPoliciesToTrackedTargets()` は保存済みのパスを使うので、ファイルを開かない。

**制限** (ユーザー承認済み):

- 実体のパスは、設定の読み込みと Service の起動のときにだけ解決する。リンクで登録したパス指定の対象のリンク先が稼働中に変わった場合や、設定の読み込みのときに登録先が使えなかった (ファイルがない、共有が応答しない) 場合、新しい実体のパスから起動したプロセスの PowerThrottling は、次の設定の読み込みか Service の再起動まで書かない。新しい実体のファイル名が登録パスと同じなら、その名前の IFEO と、プロセス単位の強制 (EcoQoS の解除と HIGH) は効く (名前が違う場合は、下の「パス指定の対象の照合」の制限)。登録パスそのものから起動したものは書く。
- 実体のファイルの名前が登録パスと違うリンク (例: `current\tool.exe` → `v2\tool-2.0.exe`) の実体のパスには、PowerThrottling も IFEO も書かない (設定の読み込みや再起動のあとも)。実体の名前の IFEO は、設定にない名前に PC 全体で効くため。このようなリンク先も、追跡・強制はする (下の「パス指定の対象の照合」)。

**パス指定の対象の照合 (追跡・強制)**: 照合の集合は `engine_logic::BuildPathMatchSets()` で、レジストリの `BuildPolicyPaths()` と同じ入力 (登録パスとその名前、実体のパス) から作る。

| 集合 (`targetCs_`) | 内容 | 使う所 |
|---|---|---|
| `targetPathSet_` | 登録パスと、解決できた実体のパス (名前の違うファイルへのリンクの実体も含む) | 完全一致 (`IsTargetPath` → `TryApplyByPath`、スキャンのパスの照合、`CleanupRemovedTargets`) |
| `pathTargetFileNames_` | 登録パスのファイル名 | スキャンの絞り込みと、ETW の経路のファイル名の控え (`TryApplyByPath`。完全一致しなくても、この名前なら追跡する) |
| `pathTargetAliasNames_` | 実体のファイル名のうち、登録パスのファイル名にないもの | スキャンの絞り込みだけ (ファイル名の控えには使わない。同じ名前の別の場所のプロセスは追跡しない) |

- `RefreshTargetSet()` (`Initialize` の中、Service が RUNNING を報告する前) は、登録パスと登録名だけを入れ、ファイルを開かない (応答しない共有があっても、Service の起動を妨げない)。実体のパスは `ApplyProactivePolicies()` (Service の起動と設定の読み込み) が、レジストリのために解決したものをそのまま使い、`policyPaths_` と同じ `targetCs_` の区間で 3 つの集合を入れ替える。どちらの呼び出しも `InitialScan()` の前なので、続くスキャンは実体のパスで照合する。ファイルを開く回数は変わらない (登録ごとに 1 回)。
- 設定の読み込みでは、`RefreshTargetSet()` から `ApplyProactivePolicies()` までの間だけ、実体のパスがない集合になる。この間に単独で起動した実体は、直後の `InitialScan()` が拾う。`CleanupRemovedTargets()` は `ApplyProactivePolicies()` の後なので、実体のパスで判断する (追跡中の実体を外さない)。
- 名前の違うファイルへのリンクの実体は、単独で起動しても追跡・強制する (EcoQoS の解除と HIGH、遅延検証)。レジストリには書かない (上の制限のまま)。以前は、照合に登録パスとその名前しかなかったため、単独で起動すると追跡されなかった。同じ名前の実体 (ジャンクション) のパスも `targetPathSet_` に入るので、スキャンの完全一致と `CleanupRemovedTargets()` でも一致する。
- 制限: 実体のパスは設定の読み込みと Service の起動のときにだけ解決する。稼働中にリンク先が変わった場合、次の読み込みか再起動までの、新しい実体の単独の起動は次のとおり。
  - 新しい実体のファイル名が登録パスと同じ: ETW の経路のファイル名の控え (`TryApplyByPath`) と、30 秒の控え (`TryApplyIfMissedTarget`。Safety Net の中なので、追跡中のプロセスがないときは動かない) で追跡・強制する。20 秒の周期スキャン (通常・縮退) はパスの完全一致を求めるので、新しいパスは読み込みまで拾わない (ETW が止まっている間は、この取りこぼしが残る)。その名前の IFEO は効く。新しい実体のパスの PowerThrottling は書かない (上の制限)。
  - 新しい実体のファイル名が登録パスと違い、その名前もパスもほかに登録がない: 追跡も強制もしない。IFEO も PowerThrottling も書かない (読み込みや再起動のあとも、レジストリには書かない)。
  - どちらも、追跡中のプロセスの子として起動した場合は、子として追跡・強制する。
- ETW の停止の検知 (`HasAnyTargetRunning`) と 30 秒の控え (`TryApplyIfMissedTarget`) は、実体の名前を見ない (20 秒の周期スキャンが拾う)。

### 10.6 ライフサイクル

| 操作 | メソッド | 呼び出し元 | 説明 |
|------|---------|-----------|------|
| プロアクティブ適用 | `ApplyProactivePolicies()` | EngineCore::Start (`InitialScan()` の前) / HandleConfigChange | config 全エントリへポリシー適用 |
| フルポリシー適用 | `ApplyPolicy()` | ApplyProactivePolicies / ETW fallback / SafetyNet の再試行 (§12.6) / ApplyPoliciesToTrackedTargets | PT + IFEO (先行記録 → 書き込み → 値の確認)。ApplyProactivePolicies 以外は `ApplyTargetRegistryPolicy()` を通り、設定した対象のプロセスだけ (§10.5) |
| IFEO のみ適用 | `ApplyIFEOOnly()` | ApplyProactivePolicies | name-only target 用 |
| config 整合 | `ReconcileWithConfig()` | ApplyProactivePolicies | 設定にないエントリを解除 (stateVersion_ race 防止)。設定から外れたパスの PT の記録は、同じ exe 名の別のパスが残っていても解除する。名前だけの対象は、その名前のすべてのパスの PT を残す。IFEO の記録は、その名前を使う対象が残っている間は残す |
| ポリシー存在確認 | `HasPolicy()` | `ApplyTargetRegistryPolicy()` (検出時・SafetyNet・設定の読み込みのあと) | ETW fallback 判定 (PT と IFEO の両方が `COMMITTED`)。設定した対象のプロセスだけ |
| 正常停止 | `CleanupAllPolicies()` | EngineCore::Stop | すべてのエントリを解除 |
| 登録解除 | `RemoveAllPolicies()` | Manager (サービス登録解除時) | 登録されている Service の実行ファイルのフォルダーを `Initialize()` に渡したうえで、そのフォルダーのマニフェストを読み直して解除 (旧形式の信頼の比較も、そのフォルダーの `UnLeaf_Service.exe` と行う)。レジストリの解除と、マニフェストの削除・書き直しがすべてできたかを `bool` で返す |
| 初期化 | `Initialize()` | EngineCore::Initialize | マニフェストロード (クラッシュ復旧) |
| 整合性検証 | `VerifyAndRepair()` | SafetyNet (30分間隔。追跡中のプロセスがなくても実行する) | 値がなくなったものを、記録し直してから (元の値と作ったキーを取り直す) 書き直す。IFEO 側の欠けの再適用、解除に失敗したものの再試行 |

全操作は **冪等** である。`ifeoMap_` と `policyMap_` は別々の記録で、同じ exe 名の IFEO は、設定から外れたとき、その名前を使うパスが設定に残っていなければ解除する。

### 10.7 解除と永続化の手順

すべての解除 (`ReconcileWithConfig()`、`CleanupAllPolicies()`、`RemoveAllPolicies()`、`VerifyAndRepair()` の再試行、適用に失敗した側の取り消し) は、同じ手順を通る。

1. **値を戻す** (`RevertEntry()`): 現在の値が UnLeaf の値 (IFEO は 3、PT は 1) のままのときだけ、元の値があれば書き戻し、なければ値を削除する。値がない、別の値、別の型のときは、他者の状態とみなして触らない。値を読めなければ失敗。
2. **キーを消す** (IFEO のみ): UnLeaf が作ったと記録したキーを、値もサブキーもないときだけ消す (`PerfOptions` → 親キーの順)。値に触らなかったときも行う (途中で止まったあとの掃除になる)。PowerThrottling のキーは消さない。
3. **フラッシュ**: 解除した側のハイブのルート (IFEO は `HKLM\SOFTWARE`、PT は `HKLM\SYSTEM`) を `RegFlushKey()` でフラッシュする。値がすでに戻っている再試行 (書き込みをしなかった場合) でも、必ず行う。キーを消すので、消したキー自身は使えない。
4. **記録を間引く**: フラッシュに成功した側の「解除済み」のエントリだけを消し、マニフェストを保存する (エントリが 1 つもなければ削除する)。失敗したエントリは、`UNCONFIRMED` と `removeFailed` で残す。メモリ上の `removeFailed` が引き継がれない別のプロセス (Manager) でも、残った記録から同じ手順をやり直す。

解除の前の保存は要らない。解除に必要な情報 (元の値と作ったキー) は、適用の前にマニフェストにある。解除の途中で止まっても、次の起動で収束する。

- 値を戻したあと、記録を消す前に止まった場合: 設定にあれば、適用が現在の値を新しい元の値として取り直す。設定になければ、解除が値に触れずに、空の作ったキーを掃除して記録を消す。
- 値を書き戻す前に止まった場合: 現在の値はまだ UnLeaf の値なので、同じ解除がやり直される。

### 10.8 保証する範囲

保証する:

- UnLeaf が作っていない値やキーを変更・削除しない (§10.7)。元の値は記録して書き戻す。
- 停電や異常終了のあと、先行記録のおかげで、UnLeaf の値が追跡されないまま残ることがない。記録を消すのは、解除を `RegFlushKey()` で永続化したあとだけ。
- 解釈できない、信頼できないマニフェストを、上書きも削除もしない (§10.4)。
- 名前とパスの同一性は、レジストリと同じ規則 (`FoldCase()`、§17.3) で、IFEO のキー名と PT の値名の二重の記録を作らない。

保証しない (範囲外):

- UnLeaf が元の値を読んでから書くまでの短い間に、他のプログラムが同じ値を書き換える競合。レジストリ API に条件付きの書き込みがないため防げない。
- 管理者による意図的な改ざん。
- ディレクトリ単位で大文字小文字を区別する設定のディレクトリ上のファイルの存在確認 (正規化したパスは ASCII の英字を小文字にするため、今も未対応)。

---

## 11. ログシステム

### 11.1 ログレベル

| レベル | 値 | ラベル文字 | 用途 |
|--------|-----|-----------|------|
| ERROR | 0 | `E` | 常に出力。致命的エラー |
| ALERT | 1 | `A` | 警告。異常だが回復可能 |
| INFO | 2 | `I` | 通常運用メッセージ (デフォルト) |
| DEBUG | 3 | `D` | 開発詳細。フェーズ遷移、エンフォース結果 |

> **Manager 専用ラベル**: `M` — `LightweightLogger::Manager()` / `LOG_MANAGER` マクロが使用。INFO レベルで出力される。Manager プロセス側の UI 操作ログ (UICallback 経由でログビューにもシアン色で表示) に使用。Service 側では使用しない。

出力判定: `static_cast<uint8_t>(level) <= static_cast<uint8_t>(currentLevel_)`

### 11.2 ローテーション

| 項目 | 値 |
|------|-----|
| ファイル名 | `UnLeaf.log` |
| バックアップ名 | `UnLeaf.log.1` |
| 最大サイズ | 100 KB (`MAX_LOG_SIZE = 102400`) |
| ローテーション方式 | Flush → CloseHandle → `MoveFileExW(REPLACE_EXISTING\|WRITE_THROUGH)` → 次 write で OPEN_ALWAYS 再オープン |
| ローテーション担当 | **Service プロセスのみ** (`SetRotationEnabled(true)` が必要; Manager はデフォルト `false`) |
| プロセス間排他 | Named Mutex `Global\UnLeafLogRotation` (INFINITE 待機; WAIT_ABANDONED も取得扱い) |
| ファイルオープンモード | `FILE_APPEND_DATA \| FILE_SHARE_READ \| FILE_SHARE_WRITE \| FILE_SHARE_DELETE` |
| FlushFileBuffers | ローテーション直前 (CloseHandle 前) のみ実施 |
| エンコーディング | UTF-8 |

`FILE_SHARE_DELETE` は複数プロセスがファイルを保持した状態で `MoveFileExW` (rename) を成功させるために必須。欠如すると `ERROR_SHARING_VIOLATION` が発生し、以前の実装ではバックアップ未作成のまま `CREATE_ALWAYS` でログが消失していた。

Move 失敗時は `CREATE_ALWAYS` を使用しない。`fileHandle_` を `INVALID_HANDLE_VALUE` のまま残し、次の `WriteMessage()` 呼び出しで `OPEN_ALWAYS` 再オープンすることでデータを保全する。

#### RotationMutexGuard (RAII)

ローテーションのプロセス間 mutex (`Global\UnLeafLogRotation`) を RAII で管理する内部クラス (`logger.cpp`)。コンストラクターで mutex を待って取得し (無期限の待ち。放棄された mutex も取得として扱う)、取得していればデストラクターで `ReleaseMutex` する。`Acquired()` と `Error()` で結果を読めるため、`CheckRotation()` のどの return / 失敗経路でも、手で `ReleaseMutex` を書かずに mutex が確実に戻る。

#### Manager のログ収束 (CheckStaleHandle)

Manager プロセス (ローテーションを行わない側) は、Service がローテーションの直後に立てるイベント `Global\UnLeafLogRotated` を見たときはすぐに、見なかったとしても 100 write ごとに (控え。イベントの取りこぼしに備える)、`CheckStaleHandle()` を呼び出す。`GetFileInformationByHandle` で現在のハンドルと `logPath_` のファイル ID (ボリュームシリアル + インデックス) を比較し、不一致 (Service がローテーションして rename した状態) を検知すると `CloseHandle` + `OPEN_ALWAYS` で新しい `UnLeaf.log` に収束する。

### 11.3 動的制御

- **ログレベル変更**: INI の `LogLevel` 値を変更 → 設定リロードで即時反映
- **ログ有効/無効**: INI の `LogEnabled` で切替 (設定リロードで反映)。IPC で切り替えるコマンド (`CMD_SET_LOG_ENABLED`) は削除した (§9.6.4)
- **`enabled_`**: `std::atomic<bool>` で保護。acquire/release セマンティクスで安全にアクセス

### 11.4 出力フォーマット

```
YYYY-MM-DD HH:MM:SS.mmm L メッセージ
```

- タイムスタンプ: `localtime_s` + ミリ秒 (`%Y-%m-%d %H:%M:%S.mmm`)
- ラベル文字 `L`: `E` / `A` / `I` / `D` / `M` の 1 文字
- エンコーディング: UTF-8 (CRLF 改行)

例:
```
2026-02-15 14:30:00.123 I EngineCore started: 3 targets, Event-Driven, SafetyNet=10s
2026-02-15 14:30:01.456 D [TARGET] chrome.exe (PID: 1234) optimized
```

### 11.5 コンソール出力 (SetConsoleOutput)

デバッグビルドでは `Initialize()` 末尾から `SetConsoleOutput(true)` が呼ばれ、`AllocConsole()` でコンソールを確保する。`GetStdHandle` の戻り値を `INVALID_HANDLE_VALUE` で検証し、無効なハンドルは `nullptr` に正規化してから `consoleHandle_` に保存する。

```cpp
// logger.cpp — SetConsoleOutput 実装 (抜粋)
consoleHandle_ = GetStdHandle(STD_OUTPUT_HANDLE);
if (consoleHandle_ == INVALID_HANDLE_VALUE) consoleHandle_ = nullptr;
```

この正規化により、`WriteMessage()` や `Shutdown()` でのヌルチェック (`if (consoleHandle_)`) が正しく動作する。Release ビルドではコンソール確保は行われない。

### 11.6 クラッシュダンプ (CrashDump オプトイン)

`src/common/crash_handler.{h,cpp}` に `SetUnhandledExceptionFilter` ベースの MiniDump ライターを実装。**既定では無効**で、`[Logging] CrashDump=1` を明示設定した場合にのみ `ServiceMain`/`RunAsConsole` 冒頭でインストールされる。

| 項目 | 値 |
|------|-----|
| 設定キー | `[Logging] CrashDump=0/1` (既定 `0`) |
| 出力先 | `<install dir>\crash\UnLeaf_Service_YYYYMMDD_HHMMSS.sss.dmp` |
| ダンプ種別 | `MiniDumpWithThreadInfo \| MiniDumpWithIndirectlyReferencedMemory` |
| ファイル名形式 | ミリ秒精度タイムスタンプ (PID なし、単一インスタンスサービス前提) |
| WER との関係 | `EXCEPTION_CONTINUE_SEARCH` を返却し WER / デバッガにチェインする。ただし内蔵ダンプは障害プロセス内で実行されるため、スタック枯渇・ヒープ破損時は 0 バイトになり得る (下記「既知の制約」)。確実な取得には WER LocalDumps を推奨 |
| フィルタ再インストール | `InterlockedCompareExchange` によりプロセスあたり 1 回のみ |
| 旧フィルタ検出 | `SetUnhandledExceptionFilter` の戻り値 (旧フィルタ) を install 時に取得し、非 null の場合のみ `LOG_DEBUG` で記録 (chain は行わない) |

#### 設計ポリシー

- **ポータブル方針堅持**: 既定無効にすることで、オプトインしないユーザーの install フォルダに `crash\` サブフォルダが一切生成されない
- **crash filter は async-signal-safe 相当**: ファイル書き出し以外のヒープ割当・CRT locale・ログ出力を一切行わない (`g_crashDir` は `wchar_t[MAX_PATH]` 固定バッファにキャッシュ)
- **チェインなし**: 旧フィルタを保持していても crash 時には呼び出さない。CRT 破損状態での二次災害を回避し、OS 既定 (WER) に一本化
- **ビルド要件**: `dbghelp.lib` リンク + `/Zi /DEBUG /OPT:REF /OPT:ICF` ビルドフラグ。PDB は Release ビルドにも常時含める

#### インストール箇所

`src/service/service_main.cpp` の `ServiceMainFunc` / `RunAsConsole` で、`UnLeafConfig::Instance().Initialize(baseDir)` 直後に以下を呼び出す:

```cpp
if (UnLeafConfig::Instance().IsCrashDumpEnabled()) {
    InstallCrashHandler(baseDir);
    LOG_DEBUG(L"[CRASH] MiniDump handler installed (CrashDump=1)");
}
```

#### 既知の制約 (内蔵ダンプが 0 バイトになる条件)

内蔵ダンプ (`CrashFilter` 内の `MiniDumpWriteDump(GetCurrentProcess(), ...)`) は**障害を起こしたプロセスの、障害を起こしたスレッド自身のスタック上**で実行される。このため次の状況では書き出せない (戻り値は確認していない):

| 状況 | 結果 |
|------|------|
| スタックオーバーフロー (`0xC00000FD`) | 残りスタック (フィルタ突入時で約 8 KB) で `MiniDumpWriteDump` が動けず二重障害 (`ntdll!LdrpResGetResourceDirectory` 内)。KernelBase がフィルタ内の障害を握りつぶすためファイルは 0 バイトのまま残り、WER には二重障害の `0xC0000005 in ntdll` が報告される |
| ヒープ破損 / 他スレッドがヒープロックを保持 | `MiniDumpWriteDump` 内部のヒープ確保が失敗またはハングし得る |
| fast-fail (`0xC0000374` 等) | 未処理例外フィルタを経由しない |

実例: 2026-08〜09 に発生した実機クラッシュ (WER ダンプ 9 件。全件で `collectDescendants` の約 7,100 段の再帰スタックとスタック限界での障害を確認、`0xC00000FD` を直接確認したのは 2026-09-23 の 1 件。原因は §12.10 の循環) では、内蔵ダンプは全て 0 バイトだった (2026-05-07 以降の内蔵ダンプ 17 件がすべて 0 バイト)。一方、障害プロセスの外で書き出す WER LocalDumps は同じクラッシュで全て有効なダンプを取得できた。

#### 推奨: WER LocalDumps によるダンプ取得

WER LocalDumps は障害プロセスの外 (WerFault) がダンプを書くため、上記の状況でも有効なダンプが得られる。**Windows の既定では無効**で、`HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps` キーの存在または設定で有効化される。UnLeaf 専用に有効化する手順 (管理者権限のコマンドプロンプト。`C:\CrashDumps` は事前に作成し、SYSTEM が書き込めること):

```bat
reg add "HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\UnLeaf_Service.exe" /v DumpFolder /t REG_EXPAND_SZ /d "C:\CrashDumps" /f
reg add "HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\UnLeaf_Service.exe" /v DumpType  /t REG_DWORD /d 2 /f
reg add "HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\UnLeaf_Service.exe" /v DumpCount /t REG_DWORD /d 5 /f
```

- `DumpType`: `1` = ミニダンプ (スタック解析には十分だが**ヒープを含まない**)、`2` = フルダンプ (ヒープを含み、循環していたプロセス名のようなデータも復元できる。サイズはプロセスのメモリ使用量に比例)
- `DumpCount`: 保持する最大ファイル数 (既定 10、超過分は古い順に削除される)
- `DumpFolder` 省略時の既定出力先は、SYSTEM アカウントで動くサービスの場合 `C:\Windows\System32\config\systemprofile\AppData\Local\CrashDumps`
- 開発機では、他ソフトのインストーラが `LocalDumps` キーを作成していたため、UnLeaf 用のエントリが無くても既定値 (ミニダンプ / 10 件) で `UnLeaf_Service.exe` のダンプが出力されていた。キーが無い環境では何も出力されない
- 無効化: `reg delete "HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\UnLeaf_Service.exe" /f`
- WER LocalDumps を使う場合は `CrashDump=0` (既定) のままにする。内蔵フィルタを有効にすると、WER に記録される例外が二重障害の `0xC0000005` になり、元の例外コードが分かりにくくなる
- シンボル: ダンプの解析にはそのバイナリに対応した `UnLeaf_Service.pdb` が必要。`build.ps1` は `build` ディレクトリを削除して再生成するため、配備したバイナリの PDB はリリースごとに別途保管すること

### 11.7 測定用のトレース (`UNLEAF_PERF_TRACE`)

時間がどこで使われているかを測るための、開発用のトレース。CMake のオプション `UNLEAF_PERF_TRACE` (既定 OFF) で有効にする。**配布するビルドでは必ず OFF にする。** OFF のときは、マクロ `PERF_ONLY(x)` が何にも展開されず、コードもデータも追加されない (`src/service/perf_trace.h`)。

ON のときは、Service が `[PERF]` で始まる INFO の行を書く (ログを INFO 以上にしておく)。

| 行 | いつ | 内容 |
|---|---|---|
| `track` | 新しいプロセスの ETW_PROCESS_START を処理するたび | ETW のイベントの時刻、配信の遅れ (受信 − 発生)、待ち行列の時間、`ApplyOptimization` の各段 (open・path・registry・enforce (うちスレッド処理と件数)・wait・map・defer) の時間、プロセス単位の EcoQoS を外した時刻、完了の時刻 |
| `enf` | `ApplyOptimization` の外の `PulseEnforce` のたび | 要求の種類、時刻、プロセス単位の EcoQoS を外した時刻 (スレッド処理の前)、所要時間、スレッド処理の時間と件数 |
| `verify` | 遅延検証のたび、とレートリミット内のイベントの確かめ直しのたび | 段 (遅延検証は 1 から。確かめ直しは 0)、時刻、EcoQoS の状態 (状態を読んだ直後、強制の前に書く) |
| `scan` | `InitialScan` (`full`)・`ScanRunningProcessesForMissedTargets` (`backstop`)・`InitialScanForDegradedMode` (`degraded`) のたび | 一覧の取得と表の作成、準備、子孫の探索の合計 (探索で索引を作る場合は、その構築の時間も)、ルートの数、全体、プロセス数 |
| `cpu`・`etw ids`・`deliver` | 60 秒ごと (制御スレッド) | コンシューマー・制御スレッド・プロセスの CPU 時間 (累計。コンシューマーは動いているスレッドの分で、ETW の再開で新しいスレッドになると 0 から数え直す。始まったコンシューマーの数も出す。動いていないときは -1)、Kernel-Process のイベントの ID ごとの件数、ProcessStart・ThreadStart の配信の遅れのヒストグラム (その 60 秒の分)、lost |

- ETW のコールバックでは、原子カウンターを増やすだけで、ログは書かない (ログの書き込みはロックを取るため)。時刻は `GetSystemTimePreciseAsFileTime`。イベントの時刻 (`EventHeader.TimeStamp`) は、コンシューマーが生の時刻を求めないので FILETIME で届く。
- 行は、ログの書き込みとイベントの計数のぶん、負荷に混ざる。CPU や撲滅の速さの合否には使わず、内訳の調査にだけ使う。

---

# 第3部: 詳細設計 (Detailed Design)

## 12. EngineCore 詳細設計

### 12.1 Initialize() の各ステップ

```
Initialize(baseDir)
  │
  ├── 1. baseDir_ 設定
  ├── 2. stopEvent_ = CreateEventW(Manual Reset)
  ├── 2a. configPlaceholderEvent_ = CreateEventW(Manual Reset, 非シグナル。一度もシグナルしない)
  ├── 3. UnLeafConfig::Initialize(baseDir)
  ├── 4. LightweightLogger::Initialize(baseDir)
  ├── 5. ログレベル・有効/無効設定の反映
  ├── 6. RefreshTargetSet() (ターゲット名セット構築)
  ├── 7. timerQueue_ = CreateTimerQueue()
  ├── 8. configChangeHandle_ = FindFirstChangeNotificationW(baseDir, LAST_WRITE | FILE_NAME | SECURITY)
  │      (失敗しても続行。ALERT を出し、待機配列では configPlaceholderEvent_ で代替)
  ├── 9. safetyNetTimer_ = CreateWaitableTimerW(Auto-Reset)
  ├── 10. enforcementRequestEvent_ = CreateEventW(Auto-Reset)
  ├── 11. hWakeupEvent_ = CreateEventW(Auto-Reset)
  ├── 12. ntdll.dll から NtSetInformationProcess / NtQueryInformationProcess 解決
  ├── 13. RtlGetVersion() で Windows バージョン検出
  ├── 14. RegistryPolicyManager::Initialize(baseDir) (マニフェスト復旧)
  └── 15. ログ出力: "Engine: Initialized (Event-Driven Architecture)"
```

失敗したステップでは `CleanupHandles()` を呼んで確保済みハンドルを解放し、`false` を返す。

### 12.2 Start() の各ステップ

```
Start()
  │
  ├── 1. running_ = true, stopRequested_ = false
  ├── 2. カウンタ初期化 (totalViolations_, 各時刻, startTime_)
  ├── 3. ResetEvent(stopEvent_)
  ├── 3a. スレッド単位の EcoQoS を読めるかの確認 (CanQueryThreadThrottling)。確かめ直しの状態の初期化
  ├── 4. processMonitor_.Start(processCallback, threadCallback, priorityCallback)
  │      内部で孤児 ETW セッションの掃除を実施 (§12.11)
  │      成功 → NORMAL モード
  │      失敗 → DEGRADED_ETW モード
  ├── 5. ApplyProactivePolicies() (レジストリのポリシーと、パス指定の対象の実体のパスの解決。§10.5)
  ├── 6. InitialScan() (既存プロセスのスキャン。実体のパスでも照合する)
  ├── 7. SetWaitableTimer(safetyNetTimer_, 10s periodic)
  └── 8. engineControlThread_ = thread(EngineControlLoop)
```

### 12.3 EngineControlLoop() の詳細

```
EngineControlLoop()
  │
  ├── waitHandles[5] 構築
  │     [1] が INVALID_HANDLE_VALUE の場合、configPlaceholderEvent_ で代替
  │     (WaitForMultipleObjects は同じハンドルの重複を受け付けないため、stopEvent_ は使わない)
  │
  ├── while (!stopRequested_)
  │   │
  │   ├── waitMs = PriorityRecheckWaitMs(一覧が空か, 回りの途中か, now, 次の回りの時刻)
  │   │     (優先度の低下の確かめ直しがなければ INFINITE、回りの途中なら 0。§5.2)
  │   ├── WaitForMultipleObjects(5, handles, FALSE, waitMs)
  │   │
  │   ├── WAIT_FAILED → ログ出力 + break
  │   │
  │   ├── switch (waitResult - WAIT_OBJECT_0)
  │   │   ├── WAIT_STOP → break
  │   │   │
  │   │   ├── WAIT_CONFIG_CHANGE
  │   │   │   wakeupConfigChange_++
  │   │   │   configChangeDetected_++
  │   │   │   configChangePending_ = true
  │   │   │   FindNextChangeNotification()
  │   │   │     失敗 → ALERT、ハンドルを閉じ、[1] を configPlaceholderEvent_ に差し替え
  │   │   │           (閉じたハンドルが残ると次の待機が WAIT_FAILED になりループが終わるため)
  │   │   │
  │   │   ├── WAIT_SAFETY_NET
  │   │   │   wakeupSafetyNet_++
  │   │   │   HandleSafetyNetCheck()
  │   │   │
  │   │   ├── WAIT_ENFORCEMENT_REQUEST
  │   │   │   wakeupEnforcementRequest_++
  │   │   │   ProcessEnforcementQueue()   (CRITICAL の残件があれば通知し直す)
  │   │   │   WaitForSingleObject(hWakeupEvent_, 0) が立っていれば
  │   │   │     ProcessPendingRemovals()  (起床として数えない)
  │   │   │
  │   │   └── WAIT_PROCESS_EXIT
  │   │       wakeupProcessExit_++
  │   │       ProcessPendingRemovals()
  │   │
  │   ├── ProcessPriorityRechecks()  (毎回。回りの時刻が来ていなければ何もしない。§5.2)
  │   │
  │   ├── Debounced config reload
  │   │   configChangePending_ && (now - lastConfigCheckTime_ >= 2s)
  │   │   → configChangePending_ = HandleConfigChange()
  │   │     (INI が書き込み中で読めなかった場合だけ true のまま残り、次の起床時に再試行)
  │   │
  │   └── PerformPeriodicMaintenance(now)
  │       ├── ETW health (30s): restart if unhealthy
  │       ├── Degraded scan (20s): InitialScanForDegradedMode()
  │       ├── Liveness check (60s): zombie TrackedProcess 検出・除去
  │       └── Stats log (60s): phase breakdown 出力
  │
  └── 最終ドレイン: ProcessPendingRemovals()
```

### 12.4 ApplyOptimization() の詳細

`ApplyOptimization()` は新しいプロセスを最適化し、追跡に追加する中核関数である。ETW イベント (OnProcessStart) または InitialScan から呼ばれる。

```
ApplyOptimization(pid, name, isChild, parentPid)
  │
  ├── Guard checks
  │   ├── IsTrackedOrExited(pid) → true → return false (二重登録防止)
  │   │     追跡中の PID と、終了した親の記録 (exitedParents_) がハンドルを持つ終了済みの PID
  │   │     (期限が過ぎて片付け前のものも。Holds)。ハンドルを持つので OpenProcess が成功し、
  │   │     終了したプロセスを登録してしまうため (§4.3.1)。ApplyOptimizationWithHandle の入口も同じ
  │   └── IsCriticalProcess(name) → true → return false (保護プロセス)
  │
  ├── OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION)
  │   = 0x1200 (Chrome サンドボックス互換の最小権限)
  │   失敗 → LOG_DEBUG "[SKIP]..." → return false
  │
  ├── Registry Policy Fallback (proactive 失敗リカバリ。設定した対象だけ、§10.5)
  │   ├── resolvedPath 非空の場合: ApplyTargetRegistryPolicy(name, resolvedPath)
  │   │   DecideRegistryPolicy(name, resolvedPath, targetNameSet_, policyPaths_)
  │   │   ├── None (対象でない子、ファイル名だけが一致する別の場所) → レジストリに触れない
  │   │   ├── Apply (名前だけの対象) → ApplyPolicy(name, resolvedPath)
  │   │   └── ApplyIfMissing (登録パス・その実体のパス)
  │   │       ├── HasPolicy(resolvedPath) → true → skip (proactive 適用済み)
  │   │       └── HasPolicy(resolvedPath) → false → ApplyPolicy(登録パスの名前, resolvedPath)
  │   │   ApplyPolicy:
  │   │       ├── 現在の値を読み、元の値と作るキーを決める (§10.3)
  │   │       ├── APPLYING で記録 (policyCs_ — ZERO I/O) → SaveManifest() (先行記録、1 回)
  │   │       ├── PT の値 (1) と IFEO の値 (3) を書き、値を読み戻して確認
  │   │       └── COMMITTED state 遷移 (policyCs_ — ZERO I/O)
  │   └── LOG_DEBUG "[REGISTRY] Name-only policy applied" / "Path-based fallback policy applied"
  │
  ├── PulseEnforce(hProcess, pid, isIntensive=true)
  │   → 5層防御で即座に EcoQoS 解除
  │
  ├── TrackedProcess 構造体の構築
  │   ├── phase = AGGRESSIVE
  │   ├── violationCount = 0
  │   ├── firstTrackingVerify = 低遅延の ETW のときだけ true (最初の遅延検証を 6 段階にする。§5.2)
  │   ├── processHandle = ScopedHandle(hProcess)
  │   ├── lineage = ExtendLineage(ancestors, {名前, resolvedPath}) (系譜。§9.4。以後は、Safety Net が
  │   │   パスを解決したときに本人の (名前, パス) を足した集合へ差し替えるだけ)
  │   └── needsPolicyRetry = resolvedPath.empty()
  │       (true = ETW コールバック時点で QueryFullProcessImageNameW 失敗、SafetyNet でリトライ)
  │
  ├── プロセス終了監視の登録
  │   ├── OpenProcess(SYNCHRONIZE) → 別ハンドル (SYNCHRONIZE は 0x1200 に含まれない)
  │   ├── WaitCallbackContext{this, pid, tracked} の new 確保
  │   └── RegisterWaitForSingleObject(OnProcessExit, INFINITE, WT_EXECUTEONLYONCE)
  │       失敗 → ハンドル無効化で検知 (Safety Net でカバー)
  │
  ├── trackedProcesses_ 上限チェック (MAX_TRACKED_PROCESSES = 2,000)
  │   └── size >= MAX (挿入のたび): SelectEvictionCandidates() で超過分 (+1。1 回に最大 16 件) を選出
  │       (優先 1: ハンドルが無効なもの、優先 2: 最も古い phaseStartTime)
  │       退避候補 → trackedCs_ 解放後に pendingRemovalPids_ へ push
  │       (trackedCs_ 保持中は erase 禁止 — RemoveTrackedProcess() に全委任)
  │
  ├── trackedProcesses_[pid] = tracked  (CSLockGuard(trackedCs_))
  │   waitContexts_[pid] = context
  │
  └── ScheduleDeferredVerification(pid, step=1)
      → AGGRESSIVE フェーズの遅延検証シーケンス開始
```

**2つのプロセスハンドル**: `processHandle` (0x1200: 制御用) と `waitProcessHandle` (SYNCHRONIZE: 終了検知用) を別々に保持する設計は、Chrome のサンドボックスプロセスが SYNCHRONIZE 権限を許可しない場合にも制御ハンドルを維持するためである。

### 12.5 RemoveTrackedProcess() の詳細

プロセス終了時のクリーンアップは、ロック競合を回避するため「収集→ロック外処理」パターンで実装される。

```
RemoveTrackedProcess(pid, keepIfExited = false)
  │
  │  ──── Phase 1: ロック内で取り出す ────
  │
  ├── CSLockGuard(trackedCs_)
  │   ├── deferredTimer / deferredTimerContext を取り出す (削除はしない)
  │   ├── persistentTimer / persistentTimerContext を取り出す (削除はしない)
  │   ├── waitHandleToUnregister = tp->waitHandle
  │   ├── keepIfExited (ProcessPendingRemovals だけ) で、プロセスが終了していれば
  │   │   (waitProcessHandle の 0 待ち。なければ processHandle の GetExitCodeProcess)
  │   │   → ハンドル (processHandle、なければ waitProcessHandle) を移して
  │   │     exitedParents_.Add(pid, ハンドル, 系譜 + 本人) (外した古い記録のハンドルは releasedExited へ)
  │   ├── trackedProcesses_.erase(pid)   (記録の追加と同じ保持の中。§4.3.1)
  │   └── contextToDelete = waitContexts_[pid], erase
  │
  │  ──── Phase 2: ロック外でカーネル操作 ────
  │
  ├── DeleteTimerQueueTimer(deferredTimer, INVALID_HANDLE_VALUE)   ← blocking
  ├── DeleteTimerQueueTimer(persistentTimer, INVALID_HANDLE_VALUE) ← blocking
  ├── UnregisterWaitEx(waitHandle, INVALID_HANDLE_VALUE)           ← blocking
  │
  │  ──── Phase 3: エラー抑制エントリのクリーンアップ ────
  │
  ├── CSLockGuard(trackedCs_)  ← 再取得
  │   └── errorLogSuppression_ から pid のエントリを全削除
  │
  │  ──── Phase 4: メモリ解放 ────
  │
  └── delete contextToDelete, timerCtxToDelete, deferredCtxToDelete
      releasedExited のハンドルを閉じる (関数の終わり。ロックの外)
```

`INVALID_HANDLE_VALUE` を `UnregisterWaitEx` と `DeleteTimerQueueTimer` に渡すことで、実行中のコールバックが完了するまで blocking する。これにより use-after-free を防止する。

> **設計制約**: `DeleteTimerQueueTimer(INVALID_HANDLE_VALUE)` と `UnregisterWaitEx(INVALID_HANDLE_VALUE)` は、`trackedCs_` を保持せずに呼ぶ (上の Phase 2)。今のコールバック (`DeferredVerifyTimerCallback` / `PersistentEnforceTimerCallback` は要求をキューに入れるだけ、`OnProcessExit` は `pendingRemovalCs_` だけ) は `trackedCs_` を取らないが、保持したまま完了を待つと、将来 `trackedCs_` を取るようになったときにデッドロックする。これらの呼び出しをロックの中に移さないこと。ロックの中で行うのは、ハンドルとコンテキストの取り出し、終了した親の記録の追加 (待ち時間 0 の呼び出しだけ)、表からの削除。

### 12.6 HandleSafetyNetCheck() の詳細

Safety Net は **保険チェック** であり、監視メカニズムではない。ETW イベント漏れや OS の EcoQoS 再適用クイークへの最終防御線として機能する。

```
HandleSafetyNetCheck()
  │
  ├── [§9.14 Policy Recovery] CSLockGuard(trackedCs_)
  │   └── needsPolicyRetry=true のプロセスを PolicyRetryInfo ベクタに収集 (PMR arena)
  │
  ├── [§9.14 Policy Recovery] 各 PolicyRetryInfo について:
  │   ├── ResolveProcessPath(hProcess) → resolved (borrowed handle、同一スレッド)
  │   ├── resolved 空 → skip (次回 SafetyNet でリトライ)
  │   ├── ApplyTargetRegistryPolicy(name, resolved): 判断は検出時と同じ (§10.5)
  │   │   ├── None (対象でない子など) → ApplyPolicy しない
  │   │   └── それ以外で HasPolicy(resolved) = false → ApplyPolicy(判断の名前, resolved)
  │   │   LOG_INFO "[REGISTRY] SafetyNet policy recovery: ..."
  │   └── CSLockGuard → fullPath = resolved, needsPolicyRetry = false
  │
  ├── CSLockGuard(trackedCs_)
  │   └── STABLE フェーズのプロセス PID を収集
  │       (AGGRESSIVE は遅延検証中、PERSISTENT はタイマー稼働中なのでスキップ)
  │
  ├── レジストリのポリシーの確認 (追跡中のプロセスがなくても行う。設定から外した対象の解除の再試行も兼ねる)
  │   ├── ConsumePendingOverflowFlag() → 立っていれば VerifyAndRepair() をすぐ実行 (§4.3.2 の末尾)
  │   └── 30 分ごと: VerifyAndRepair()  (verifyRunning_ で重ならない)
  │
  ├── RescueThreadThrottling()  (スレッド単位の救済。§5.2)
  │   ├── スレッドの状態を読めない環境 → 何もしない
  │   └── CSLockGuard(trackedCs_)
  │       ├── ハンドルのある追跡中の PID を昇順に集め、NextRescueBatch で前回の続きから 8 つ
  │       └── 各 PID: ClearThreadThrottlingForProcessIfOn(pid)
  │           (ロックの中: 追跡中のプロセスのハンドルが、その間 PID の再利用を防ぐ)
  │
  ├── RecoverLostDeferredRequests()  (届かなかった遅延検証の要求。v2.0.0)
  │   ├── CSLockGuard(trackedCs_): ハンドルのある追跡中のプロセスごとに
  │   │   engine_logic::DecideDeferredRecovery(pid, phase, 文脈の有無, 文脈の段, 文脈の番号,
  │   │                                        deferredDueTime, phaseStartTime, now,
  │   │                                        DEFERRED_VERIFY_OVERDUE_MS)
  │   │   ├── 文脈あり、予定の時刻 (0 は不明) を猶予より過ぎた → 積み直し (同じ段・同じ番号)
  │   │   │   フェーズは問わない (STABLE・PERSISTENT の段 0 の確かめ直しも同じ枠)
  │   │   ├── 文脈なしで AGGRESSIVE、フェーズの開始から猶予を過ぎた → 段 1 から予約し直す
  │   │   │   (タイマーを作れなかった)
  │   │   └── それ以外 → 何もしない
  │   └── ロックの外で:
  │       ├── 積み直し → EnqueueRequest(pid, DEFERRED_VERIFICATION, 段, 番号)
  │       │   (空のキューに積めば enforcementRequestEvent_ を SetEvent)
  │       ├── 予約し直し → ScheduleDeferredVerification(pid, 1)
  │       ├── 数えるのは受け付けられたものだけ (キューに入った・タイマーを作れた)。
  │       │   0 件なら何も記録しない (次の Safety Net で再び試す)
  │       ├── deferredRecoveredCount_ に加える ([DIAG] の deferredRequeued)
  │       └── 1 回に 1 行: LOG_INFO "[SAFETY] Deferred verification requests that never came,
  │                                  queued again: N of M (first found: <name> PID:<pid> step=<段>)"
  │
  ├── pidsToCheck.empty() && policyRetries.empty() → return
  │
  ├── 各 PID について:
  │   └── EnqueueRequest(pid, SAFETY_NET)
  │       → enforcementRequestEvent_ を SetEvent
  │
  └── ProcessEnforcementQueue()  ← 即時処理 (既に制御ループ内)
      │
      └── DispatchEnforcementRequest(SAFETY_NET)
          ├── IsEcoQoSEnabled → OFF → no action
          └── IsEcoQoSEnabled → ON (STABLE のみ)
              ├── PulseEnforce
              ├── violationCount++
              ├── violationCount < 3 → AGGRESSIVE
              └── violationCount >= 3 → PERSISTENT

  └── 取りこぼした対象の走査 (§9.14-E。上の return で終わらなかったときだけ。追跡中のプロセスがなければ動かない)
      ├── 動かす条件: CRITICAL の要求を捨てた数が前回から変わった (ETW の取りこぼしの疑い)、または
      │   前回の走査から 30 秒 (`SAFETY_SCAN_BACKSTOP_MS`。ETW が黙って落とす場合の控え)
      └── ScanRunningProcessesForMissedTargets(MAX_SAFETY_SCAN_PER_TICK = 64)
          ├── プロセスの一覧 (§12.10) を PID の順に、前回の続き (`lastScannedPid_`) から 64 件ずつ見る
          │   (終わりまで見たら次は先頭から。追跡済みも 64 件の数に入る)
          └── 追跡していない各プロセスを TryApplyIfMissedTarget(pid, 名前, 親の PID)
              名前の対象、またはパス指定の対象のファイル名なら ApplyOptimizationFromScan
              (取り込んだ数は safetyRecoveredCount_)
```

**重要**: Safety Net は `HandleSafetyNetCheck()` から直接 `ProcessEnforcementQueue()` を呼ぶため、`pidsToCheck` か `policyRetries` があれば、キューを経由した後すぐに処理される。WFMO の次回 wakeup を待つ必要がない。どちらもなく上の `return` で終わるとき (AGGRESSIVE の対象だけが残るときなど) は、その場ではキューを処理せず、`RecoverLostDeferredRequests()` が積み直したときの `enforcementRequestEvent_` による次の起床で、制御ループがキューの処理を始める。どちらの場合も、積み直した要求は CRITICAL のキューの末尾に入るので、個々の要求がいつ処理されるかは、キューの順序と 1 回に取り出す件数の上限で決まる (§4.3)。

**届かなかった遅延検証の要求** (v2.0.0): 遅延検証のタイマーは一度だけ動き、コールバックは要求をキューに積むだけ (§13.2)。CRITICAL のキューが満杯 (`ENFORCEMENT_QUEUE_HARD_LIMIT`) だと新しい要求は捨てられ、タイマーは二度と動かないので、以前は AGGRESSIVE のまま次の段に進まなかった (Safety Net は STABLE だけ、ThreadStart は AGGRESSIVE を除き、走査は追跡済みを登録し直さない)。今は Safety Net が同じ要求を積み直す。元の要求がまだキューにあっても、先に処理された方がタイマーを外して次の段を新しい番号で予約し、後の方は番号の照合 (`IsCurrentDeferredRequest`) で捨てられる。積み直しも落ちれば、次の Safety Net (10 秒後) で再び積む。

### 12.7 OnProcessStart() / OnThreadStart() の詳細

#### OnProcessStart (ETW Process Start コールバック)

```
OnProcessStart(pid, parentPid, imageName, imagePath)
  │
  ├── stopRequested_ → return
  ├── IsCriticalProcess(imageName) → return
  │
  ├── この順に読む (engine_logic::ReadProcessStart。テストと共有):
  │                 targetName = IsTargetName(imageName)
  │                 parentPending = IsPendingStart(parentPid)   (queueCs_)
  │                 parentTracked = IsTrackedParent(parentPid, &targetGeneration, &parentLineage,
  │                                                 includeExited = true, &parentExited)
  │                   (trackedCs_ の下で、追跡中の親と targetGeneration_ を組で読む。
  │                    世代は照合の集合が変わる設定の読み込みで、trackedCs_ の下で進む。
  │                    表になければ、同じ保持の中で終了した親の記録 exitedParents_ を見る。§4.3.1)
  ├── decision = engine_logic::DecideProcessStart(targetName, parentPending, parentTracked,
  │                                               HasPathTargets())
  │     enqueue     = targetName || parentPending || parentTracked || pathTargets
  │     earlyParent = !targetName && parentPending && !parentTracked && !pathTargets
  │
  └── decision.enqueue → EnqueueRequest(ETW_PROCESS_START, pid, parentPid, imageName, imagePath,
                                        earlyParent, parentTracked, targetGeneration,
                                        parentLineage, parentExited)
                  ※ parentLineage: 追跡中の親の系譜 (世代と同じ trackedCs_ の保持で写す。§9.4)
                  ※ ApplyOptimization は呼ばない
                  ※ ETW コールバックスレッドでブロッキング OS 呼び出しを行わない設計
                  ※ 今回足した `[TRACK] Early child:` は制御スレッドで出す。コールバックから同期で
                    ログを書くのは、以前からのキューの上限の警告 (`[QUEUE] CRITICAL HARD drop` 等) だけ
```

```
DispatchEnforcementRequest(ETW_PROCESS_START) [EngineControlLoop 上で実行]
  │
  ├── IsChildOfTrackedParent(IsTrackedParent(req.parentPid, includeExited = true), req.parentTracked,
  │                          req.targetGeneration == targetGeneration_,
  │                          removedParents_.Covers(req.parentPid, req.queueSeq))
  │     → ApplyOptimization(isChild=true, parentPid, 祖先 = ChildAncestorLineage(...))
  │       (親の削除の後でも、削除の前に受け付けた子。祖先の系譜は子とした根拠から選ぶ。§4.3.1)
  │     req.earlyParent で、この処理で新しく追跡に加えたら (前後の IsTracked)
  │       → LOG_DEBUG "[TRACK] Early child: <name> (PID: <pid>) parent=<ppid>"
  │     処理の時点で子とする有効な根拠が終了した親の記録だけ (今の表に親がなく、コールバックで見た
  │     表の親は数えず〔世代が違う〕、削除した親の記録も要求を含まない) の子を、新しく追跡に加えたら
  │       → LOG_DEBUG "[TRACK] Child of exited parent: <name> (PID: <pid>) parent=<ppid>"
  ├── IsTargetName(req.imageName)   → ApplyOptimization(isChild=false, parentPid=0)
  ├── HasPathTargets()              → TryApplyByPath(pid, imageName)
  └── 最後に pendingStarts_ から req.pid を減らす (queueCs_。trackedCs_ は持たない)
      その親を指す要求がなくなれば removedParents_ の記録を消す
      (この順序は engine_logic::DispatchProcessStart(apply, done) で守る。キューから取り出した
       時点で減らすと、取り出してから追跡に加えるまでの間に届いた子を、また取りこぼす)
```

**処理待ちの親 (v2.0.0)**: 親の起動の要求がまだキューにある (制御ループが追跡に加える前) 間に、親が子を起動すると、コールバックの時点では `IsTrackedParent` が偽になる。以前はこの子の要求をキューに入れず、周期スキャン (20 秒) まで EcoQoS が外れなかった (実機で、ルートの子 20 個中 4 個、追跡を始めたばかりの子の孫 16 個中 8 個。3〜19 秒)。今は親が処理待ち (`pendingStarts_`) なら子の要求も入れ、子かどうかは処理の時点で、下の図の `IsChildOfTrackedParent` で決める (親が今追跡中のほか、処理待ちだった親が子の処理の前に追跡され、終了で削除された場合も、削除の時点の記録 `removedParents_` で子として扱う。§4.3.1)。起動の要求は CRITICAL のキューに入った順に処理され、コールバックは 1 本のスレッドで届いた順に呼ばれるので、子の要求の処理の時点では、親の処理は終わっている。孫・ひ孫も同じ規則で続く。

- **読む順序**: `IsPendingStart` を `IsTrackedParent` より先に読む。処理の側は「追跡に加える → `pendingStarts_` から減らす」の順なので、処理待ちでなくなったのを見た後に読む `IsTrackedParent` は、追跡に加えた結果を必ず見る。逆の順だと、2 つの読みの間に親の処理が終わった場合に両方とも偽になる。
- **親が対象でなかった場合**: パスの対象の照合に外れた、`OpenProcess` に失敗した等で親が追跡されなければ、子も今までどおり追跡されない。
- **ログ (DEBUG)**: `[TRACK] Early child:` は、以前なら取りこぼした子を ETW の経路で追跡したことを示す。スキャン (`InitialScan`・`InitialScanForDegradedMode`・`TryApplyIfMissedTarget`) が新しく追跡に加えたプロセスは `[SCAN] Picked up: <name> (PID: <pid>) Child=<0|1>` (`ApplyOptimizationFromScan`。起動時・設定の読み込み時の `InitialScan` でも出る)。ただし、パスで指定した対象のルート自身を、`InitialScan` のパスの照合 (Phase B) と `InitialScanForDegradedMode` のパスの分岐で拾った場合は、`ApplyOptimizationWithHandle` を直接呼ぶので出ない (その子孫は出る)。このログがないことは、パスの対象のルートについては ETW で追跡した証拠にならない。どちらも新しく加えたかを `ApplyOptimization` の前後の `IsTracked` で決める (`ApplyOptimization` の戻り値は最初の強制の成否のため)。
- **残る制限**:
  - 親が処理の前に終了した (`OpenProcess` に失敗した) 場合は、子も追跡されない。親が名前の対象のルートで、子が対象の名前でもなければ、周期スキャンの起点もないので救えない (以前と同じ)。
  - 親または子の起動の要求が HARD_LIMIT (8,192) で受け入れられなかった場合は、ETW では追跡できない (今の定数では HARD と TOTAL が同じなので、最古の CRITICAL の eviction には入らない)。
  - ETW のセッションが以前の設定 (CPU ごとのバッファ) に戻った場合、子のイベントが親のイベントより先に届くと、親子関係だけで追跡する子 (子自身は名前の対象でもパスの対象でもない) は ETW では追跡されない。パスの対象がなければ、その時点では親は処理待ちでも追跡中でもないので、子の要求はキューに入らない。パスの対象があれば子の要求は入るが、親より先に処理されるので親子関係を確かめられず、子自身のパスの照合だけになる。子自身が名前の対象なら、親と関係なく追跡される。名前で指定した対象のルートや、保存したパスが登録パスに完全一致する追跡中のルートが生きていれば、周期スキャンがその子孫として拾う (§12.10。以前は追跡中のパスの対象を飛ばしていた)。ファイル名の救済だけで追跡したルート (保存したパスが登録パスと違う) だけが起点の場合は、周期スキャンの起点にならず、Safety Net の走査も対象の名前・パスでない子を見ないので、子は追跡されないまま残りうる (以前と同じ)。
  - ETW が止まっている間 (DEGRADED_ETW) は縮退時のスキャンで追跡する。再起動の後、復帰を確かめている間は DEGRADED_ETW のままでも、届いた起動のイベントを処理するので、この仕組みも働く。

**設計変更理由 (v1.1.4)**: `AssignProcessToJobObject` 等の OS 呼び出しが ETW コールバックスレッド上でブロックすると、`consumerThread_.join()` が `EngineControlLoop` を無期限停止させる。ETW コールバックは即時リターンを保証するため、重処理はすべてキュー経由で `EngineControlLoop` に委譲する。

#### OnThreadStart (ETW Thread Start コールバック)

```
OnThreadStart(threadId, ownerPid)
  │
  ├── stopRequested_ → return
  │
  ├── CSLockGuard(trackedCs_)
  │   └── trackedProcesses_.find(ownerPid)
  │       未追跡 → return (O(1) フィルタ)
  │       追跡中 → currentPhase を取得
  │
  ├── AGGRESSIVE → return (遅延検証がカバー)
  │
  └── STABLE / PERSISTENT
      └── EnqueueRequest(ownerPid, ETW_THREAD_START)
```

```
DispatchEnforcementRequest(ETW_THREAD_START) [EngineControlLoop 上で実行]
  │
  ├── AGGRESSIVE → 何もしない
  │
  └── STABLE / PERSISTENT
      ├── IsThreadEventCoveredByCheck(req.queueSeq, threadEventCheckSeq)
      │   → 確認が状態を読む前にキューに入っていた → 終わり
      ├── waitMs = ThreadEventRecheckDelayMs(now - lastEtwEnforceTime, リミット)
      ├── waitMs != 0 (リミット内)
      │   └── 枠が空なら ScheduleDeferredVerification(pid, 段 0, waitMs)  → 終わり
      └── waitMs == 0
          ├── DetachDeferredTimer()  (待っている確かめ直しを取り消す)
          └── CheckOnThreadEvent(recheck=false)

DispatchEnforcementRequest(DEFERRED_VERIFICATION, 段 0)  (照合を通ったもの)
  ├── DetachDeferredTimer()  (発火したタイマー)
  └── STABLE / PERSISTENT → CheckOnThreadEvent(recheck=true)  (キャッシュを無効にして読む)
```

Thread Start イベントは非常に頻繁に発火するため、`trackedProcesses_.find()` による O(1) フィルタが重要。非追跡プロセスのスレッド生成を即座にスキップする。

#### OnPriorityChange (ETW CpuBasePriorityChange コールバック)

```
OnPriorityChange(pid, threadId)   ← ProcessMonitor が、優先度が下がったときだけ呼ぶ
  │
  ├── stopRequested_ → return
  ├── pid == 0 / 4 → return
  ├── !IsTracked(pid) → return
  └── EnqueueRequest(ETW_PRIORITY_CHANGE, pid, tid)   (フェーズによらない)
```

```
DispatchEnforcementRequest(ETW_PRIORITY_CHANGE) [EngineControlLoop 上で実行。全フェーズ]
  │
  ├── !IsThreadEventCoveredByCheck(req.queueSeq, ecoQosCacheQueueSeq) → キャッシュを無効に
  ├── IsEcoQoSEnabledCached
  │   └── ON  → EnforceOnPriorityChange (フェーズごと。外せなかった強制の後の 1 秒は控える。§5.2)
  ├── OFF、または控えた → CheckThreadOnPriorityChange → ClearThreadThrottlingIfOn(pid, tid)
  ├── AddPriorityRecheck(pid, tid, now)   (見つけたかどうかによらない)
  ├── lastCheckTime = now
  └── STABLE / PERSISTENT (処理の前のフェーズ) で、ON を見つけて控えたのでなければ
      → lastEtwEnforceTime = now, threadEventCheckSeq を進める
```

### 12.8 Stop() 8ステップ シャットダウンシーケンス

```
図5: Stop() 8ステップ シャットダウンシーケンス

  Stop()
  │
  ├── Step 0: compare_exchange_strong(running_, true→false)
  │           (二重停止防止: 既に false なら即 return)
  │
  ├── Step 1: stopRequested_ = true
  │           SetEvent(stopEvent_)
  │           → WFMO の WAIT_STOP をトリガー
  │
  ├── Step 2: processMonitor_.Stop()
  │           → CloseTrace (ProcessTrace ブロック解除)
  │           → ControlTrace(STOP)
  │           → consumerThread_.join()
  │
  ├── Step 3: engineControlThread_.join()
  │           → EngineControlLoop が WAIT_STOP で break 済み
  │           → processMonitor_.Stop() (ETW の最終回収)
  │             制御スレッドが Step 2 と同時に RestartETW() で開始し直していても、
  │             ここで残ったコンシューマーとセッションを回収する (§7.5。何も残って
  │             いなければ何もしない)。RestartETW() は、停止の要求があれば Start() をしない
  │
  ├── Step 4: Timer contexts 収集
  │           CSLockGuard(trackedCs_)
  │           全 TrackedProcess の persistentTimerContext / deferredTimerContext を
  │           vector に移動 (ポインタを nullptr に設定)
  │
  ├── Step 5: DeleteTimerQueueEx(timerQueue_, INVALID_HANDLE_VALUE)
  │           INVALID_HANDLE_VALUE = 全コールバック完了まで blocking
  │           → timer contexts を delete
  │
  ├── Step 6: Wait handles unregister
  │           CSLockGuard(trackedCs_)
  │           全 TrackedProcess の waitHandle を収集
  │           waitContexts_ クリア
  │           trackedProcesses_ クリア
  │           → UnregisterWaitEx(h, INVALID_HANDLE_VALUE) (各ハンドル)
  │           → WaitCallbackContext* を delete
  │
  ├── Step 7: RegistryPolicyManager::CleanupAllPolicies()
  │           → 全レジストリエントリを解除 (policyMap_ / ifeoMap_ ベース。§10.7)
  │           → マニフェストファイル削除
  │
  └── Step 8: CleanupHandles()
              → stopEvent_, timerQueue_, configChangeHandle_,
                safetyNetTimer_, enforcementRequestEvent_,
                hWakeupEvent_ を順に CloseHandle/解放
```

**重要な設計ポイント**:

- `INVALID_HANDLE_VALUE` を `DeleteTimerQueueEx` と `UnregisterWaitEx` に渡すことで、実行中のコールバックが完了するまで blocking する。これによりコールバック中のメモリアクセス違反を防止する。
- Step 4 で Timer contexts を収集し Step 5 で Timer Queue 破棄後に delete する。逆順だと delete 済みメモリへのアクセスが発生する。
- `compare_exchange_strong` によるアトミックな停止権取得で、並行 `Stop()` 呼び出しを安全に処理する。

---

### 12.9 PerformPeriodicMaintenance() の詳細

定期保守タスクは専用のタイマーを持たず、他の WFMO wakeup に「便乗」して実行される。各タスクは独自のインターバルで最終実行時刻を管理する。

```
PerformPeriodicMaintenance(now)
  │
  ├── 期限切れの終了した親の記録を外す (`exitedParents_.Prune`。ハンドルは trackedCs_ の外で閉じる。§4.3.1)
  │
  ├── ETW ヘルスチェック (30s ごと)
  │   ├── operationMode_ == NORMAL && etwState_ != VERIFYING_RECOVERY
  │   │   && !processMonitor_.IsHealthy()
  │   │   └── RestartETW() (§15.3。etwState_ と operationMode_ を同時に更新する)
  │   │       成功 → etwState_ = VERIFYING_RECOVERY (Phase A が受信を確認する)
  │   │       失敗 → etwState_ = DEGRADED, operationMode_ = DEGRADED_ETW
  │   │              LOG "Restart failed - transitioning to DEGRADED_ETW"
  │   ├── 復帰確認中 (VERIFYING_RECOVERY) は再起動しない
  │   └── lastEtwHealthCheck_ = now
  │
  ├── ETW 障害検知と復帰確認 (30s ごと。Phase A / Phase B。低遅延のセッションの
  │   受信と取りこぼしの確認 (以前の設定に戻す控え 2〜4) を含む。§15.3)
  │
  ├── DEGRADED_ETW からの再試行 (§15.3)
  │   ├── operationMode_ == DEGRADED_ETW && etwState_ != VERIFYING_RECOVERY
  │   ├── ShouldRetryEtwFromDegraded(now, 前回の試行 (なければ起動時刻),
  │   │                              ETW_DEGRADED_RETRY_INTERVAL_MS = 10 分,
  │   │                              LastStartStatus() == ERROR_ACCESS_DENIED)
  │   └── 真 → LOG "Retrying from DEGRADED_ETW" → RestartETW()
  │           (モードは DEGRADED_ETW のまま。受信の確認で NORMAL)
  │
  ├── 周期の全スキャン (NORMAL モードのとき 20s ごと。`PERIODIC_FULL_SCAN_INTERVAL`)
  │   └── InitialScan()  (ETW が落としたり止まったりしている間に起動した対象を、最長 20 秒で拾う。§12.10)
  │
  ├── DEGRADED_ETW フォールバックスキャン (20s ごと)
  │   └── InitialScanForDegradedMode()
  │       プロセスの一覧 (§12.10) で全プロセスをスキャン
  │       ターゲット名 or 追跡中の親 PID にマッチ → ApplyOptimization
  │
  ├── プロセス生存チェック (60s ごと)
  │   └── waitHandle == nullptr のエントリのみ対象
  │       OpenProcess + GetExitCodeProcess で確認
  │       終了済み → pendingRemovalPids_ に push → hWakeupEvent_
  │
  ├── errorLogSuppression_ TTL クリーンアップ (60s ごと, `SUPPRESSION_CLEANUP_INTERVAL`)
  │   └── trackedCs_ ロック内で全エントリを走査
  │       now - entry.second >= SUPPRESSION_TTL (300s) → erase
  │       size() > SUPPRESSION_MAX_SIZE (2000) → oldest-first eviction
  │       削除あり → LOG_DEBUG "[MAINT] errSup: N -> M"
  │
  ├── [MEM] メモリ診断ログ (起動後 30 分: 10s, 以降: 60s)
  │   └── 条件: LOG_DEBUG レベル時のみ出力
  │       GetProcessMemoryInfo() → pmcOk (bool)
  │       GetProcessHandleCount() → hcOk (bool)
  │       出力: [MEM] pid=N priv=N rss=N commit=N handles=N policy=N errSup=N
  │
  └── 統計ログ出力 (60s ごと)
      └── 条件: count > 0 && (aggressiveCount > 0 || persistentCount > 0)
          (全プロセスが STABLE の場合はログを出力しない)
          Stats: N tracked (A:x S:y P:z), viol=V, wakeup(...)
      └── 優先度の低下の数 (累計。count > 0 なら、全プロセスが STABLE でも出す。DEBUG)
          Stats: prio(ev:処理した要求 (まとめた後) on:プロセス単位で ON thr:スレッド単位を外した noq:読めない
                 setf:書けない re:確かめ直し reOn:確かめ直しで見つけた drop:一覧からあふれた
                 rescue:救済で外したスレッド efail:外せなかった強制 held:失敗の後に控えた強制
                 dedup:まとめた要求 list:今の一覧の件数)
```

### 12.10 InitialScan() の詳細

`InitialScan()` は Start() 時および設定リロード後に呼ばれ、既に起動しているターゲットプロセスを検出する。

```
InitialScan()
  │
  ├── ListProcesses() (プロセスの一覧。下の「プロセスの一覧の取得」)
  │   取れなければ何もしないで戻る
  │
  ├── Phase 1: 全プロセスマップ構築
  │   ProcessMap: PID → { name, parentPid }
  │
  ├── Phase 2: ルートを集め、子孫を収集し、系譜を求めてから登録する (v2.0.0)
  │   │
  │   ├── 子の索引 (ensureIndex): ルートか追跡中のプロセスがあるときに、processMap から
  │   │   親 → 子の索引を一度だけ作る (engine_logic::BuildChildIndex。子は PID の昇順。
  │   │   クリティカルプロセスは入れない: 収集もたどりもしない)。2. と 3. も同じ索引を使う
  │   │
  │   ├── 1. 設定のルートを集める (この段階では何も登録しない)
  │   │   ├── 名前のルート: 名前が名前の対象
  │   │   └── パスのルート (パスの対象があるとき): 名前が登録パスのファイル名か実体のファイル名で、
  │   │       名前の対象でなく、クリティカルでない。追跡中なら保存済みのパスで、未追跡なら
  │   │       OpenProcess と ResolveProcessPath で、登録パスに完全一致するもの
  │   │       (未追跡のハンドルは登録に引き継ぐ。追跡中のパスのルートも子孫を辿る)
  │   ├── 2. 追跡中の起点 (engine_logic::SelectTrackedScanRoots): 一覧にある追跡中のプロセス
  │   │      (制御ハンドルか終了待ちのハンドルを持つもの。ハンドルがある間は PID が別の
  │   │      プロセスに渡らない) のうち、設定のルートとその子孫 (覆われたもの) のどれでもない
  │   │      ものがあるときだけ選ぶ。一覧の上の祖先に追跡中か覆われたプロセスがないもの
  │   │      (最上位)。対象のランチャーが終了して子だけが残ったとき、その子が ETW の通知を
  │   │      落とした孫の起点になる。親のリンクの循環 (PID の再利用) は辿るのを止める。
  │   │      ほかの起点から届かない追跡中のプロセスは循環の下にあるので、その循環の上の
  │   │      追跡中のプロセスのうち最小の PID を起点にする (循環の下の枝は、そこから届く)
  │   ├── 3. 子孫と系譜 (engine_logic::PlanScanDescendants): 起点の並び (設定のルート、
  │   │      追跡中の起点の順) の各起点から CollectDescendantPids (深さ優先、反復、起点ごとの
  │   │      visited 集合で循環を止める) で辿り、追跡していないものを、最初に届いた起点の子として
  │   │      並べる (同じ PID を 2 回並べない)。追跡していない子孫も、追跡していない設定の
  │   │      ルートもなければここで終わる (ふだんの周期スキャン)。あれば系譜の元を求める
  │   │      (engine_logic::ScanAncestorLineages): 各起点から辿り、経路の途中のプロセスすべて
  │   │      (起点でなくても) の分を子孫に引き継ぐ。各プロセスの分は、追跡中なら系譜と
  │   │      (名前, 保存パス)、未追跡なら (名前, 解決したパス。なければ空)。
  │   │      未追跡の名前のルートは、名前がパスの対象のファイル名か実体のファイル名でもあれば、
  │   │      1. でパスを解決しておく (入れ子のルートのどれから先に子孫を登録しても届くように)。
  │   │      複数の起点から届けば合わせる。起点の順序や、ルートを登録できたか
  │   │      (OpenProcess の失敗など) に依らない
  │   └── 4. 登録: 名前のルートとその子孫、パスのルートとその子孫、追跡中の起点の子孫の順。
  │       未追跡のものを
  │       ├── ApplyOptimizationFromScan(pid, name, isChild=false, 0, 祖先)   (設定のルート)
  │       └── ApplyOptimizationFromScan(childPid, childName, isChild=true, 起点の PID,
  │                                     祖先 ∪ 起点の今の系譜と (名前, 保存パス))
  │           (起点の今の分: 3. でパスを取らなかった名前のルートが、登録で解決したパスも
  │            子孫に渡すため。入れ子のルートの実体パスは 3. で渡る)
  │       (ApplyOptimizationFromScan: ApplyOptimization と同じ。新しく追跡に加えたら
  │        LOG_DEBUG "[SCAN] Picked up: ..."。§12.7)
  │       追跡済みのプロセスの系譜は変えない (PID を再利用した別の対象が親に見えても、入らない)
```

**追跡中の起点** (v2.0.0): 以前は、起点が設定の名前・パスに合うプロセスだけだった。対象のランチャーが終了した後、追跡中の子が起動した孫の ETW の通知を落とすと、孫へ届く起点がなく、20 秒の全スキャンも 30 秒の控えの走査 (候補自身が対象の名前に合うときだけ) も拾わなかった (縮退モードの走査は、親が追跡中なら拾う)。追跡中の起点の子孫は、その起点の系譜を引き継ぐので、設定の再読み込みの判定 (§9.4) も以前の子と同じ。負荷: 追跡中のプロセスがあるときは毎回、子の索引を作り、設定のルートの子孫を集めて覆われたかを確かめる。全部が覆われていれば起点の選択はしない。起点の選択は同じ索引を使う。設定のルートも子孫もすべて追跡済みなら、系譜を求めずに終わる。

**プロセスの一覧の取得 (`process_list.cpp`、v2.0.0)**:

スキャン (`InitialScan`・`ScanRunningProcessesForMissedTargets`・`InitialScanForDegradedMode`・`HasAnyTargetRunning`) は、プロセスの一覧を `ListProcesses()` で取り、各プロセスの PID・親 PID・イメージのファイル名を使う (親 PID は、下の「再利用された親の PID」を適用した後の値)。以前は 4 か所とも `CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS)` を使っていた。Toolhelp は全プロセスのスレッドの情報まで集めるので、1 回 約 5〜11 ms かかり、待機時の Service の CPU の約 4 割を占めていた (2026-12 の実測。プロセス 約 340、スレッド 約 6,000)。

- **軽い一覧**: `NtQuerySystemInformation(SystemBasicProcessInformation = 252)` は、プロセスごとに PID・親 PID・シーケンス番号・名前を返す (スレッドの情報を集めないので、1 回 約 0.1〜0.5 ms)。UnLeaf はこのうち PID・親 PID・名前と、シーケンス番号 (生成順の値 `birthOrder`) を取り出す。Windows 11 26100.4770 以降で使える。内容と順番は Toolhelp と同じ (実測。違いは PID 0 の名前だけで、Toolhelp の `[System Process]` が空になる。どちらも対象の名前・重要なプロセスの名前に一致しないので扱いは同じ)
- **戻る道**: 使えなければ、同じ呼び出しの中で Toolhelp で取る (以前と同じ内容)。
  - 使えないと判断し、その Service の実行中は試さない: ntdll に `NtQuerySystemInformation` がない、`STATUS_INVALID_INFO_CLASS` (Windows 10 と、26100.4770 より前の Windows 11)・`STATUS_NOT_IMPLEMENTED`・`STATUS_NOT_SUPPORTED`、内容が配置に合わない (下)。判断はメモリーにだけ持ち、INI などには書かない (Service を起動するたびに 1 回試し直す。OS の更新で使えるようになるため)
  - その回だけ Toolhelp: ほかの失敗 (メモリー不足など)、領域を広げても足りない場合、一覧を作る途中のメモリーの確保の失敗 (`std::bad_alloc`)
  - Toolhelp も失敗した (確保の失敗を含む) 場合は、空の一覧で `None` を返す
- **領域**: 呼び出しごとに確保する (共有しない)。初めは 64 KB、以後は前回成功した大きさ。足りない (`STATUS_INFO_LENGTH_MISMATCH`・`STATUS_BUFFER_TOO_SMALL`) ときは、求められた大きさ +25% (示されなければ 2 倍、4 KB 単位) で取り直す。4 回まで、上限 16 MB
- **内容の確かめ** (`engine_logic::ParseBasicProcessList`): 項目 (x64 で 48 バイト) と名前が返された長さの中にあるか、次の項目への距離が 48 以上で 8 の倍数か、名前の長さが偶数で最大長以下か、PID・親 PID が 32 ビットに収まるかを確かめる。合わなければ一覧を使わない。配置は SDK (10.0.26100 以降) の `SYSTEM_BASICPROCESS_INFORMATION` と一致することをビルド時に確かめる (古い SDK では確かめを飛ばす)。状態の分類は `engine_logic::ClassifyBasicListStatus`
- **ログ**: スキャンが使う一覧を、Service の実行中に 1 回だけ、その一覧で実際に取れた最初の回に出す。軽い一覧で取れたら INFO `[SCAN] Process list: basic`。軽い一覧が使えないと決まった後に Toolhelp で取れたら INFO `[SCAN] Process list: toolhelp (basic list not available, status=0x...)` (内容が合わなかったときは `(basic list did not fit its layout)`)。内容が合わなかったときは、そのとき 1 回だけ ALERT `[SCAN] Process list: the basic list did not fit its layout - using Toolhelp` も出す (その回に Toolhelp で取れたかどうかによらない)。その回だけ Toolhelp に戻った場合は DEBUG `[SCAN] Process list: toolhelp for this scan (basic list status=0x...)`。どちらも取れなかった回は、方式の INFO と DEBUG を出さない (以前のスナップショットの失敗と同じ。上の ALERT だけは出る)。ログの行を作るメモリーの確保に失敗しても、取れた一覧はそのまま使う。「使えない」の判断とその理由は 1 つの原子変数に一緒に入れ、最初に判断した呼び出しのものだけを残す
- **呼び出し元の変わらない点**: 一覧の作り方だけを替え、判断と順番は変えない。一覧が取れなければ (両方の失敗)、以前のスナップショットの失敗と同じく何もしないで戻る。`ScanRunningProcessesForMissedTargets` の 2 パスの走査は一覧の順番に依存する (今の走査にもある性質) ので、Toolhelp と同じ順番であることを前提にしている。性能トレースの目印 (`kScanSnapshot`) の位置は変えない (`InitialScan` は表の作成の後、ほかは一覧の取得の直後)
- **Manager からの利用**: Manager も、対象の実行中の数と追加欄の候補に同じ `ProcessLister` を使う。`SystemBasicProcessQuery()` で ntdll の問い合わせ (ない場合は nullptr) を受け取り、Manager の中に 1 つ持つ。`ListForScan()`・生成順・ログは使わない (名前と PID だけを使う)。Service の動きは変わらない

**再利用された親の PID**:

一覧の親 PID は、子を作った時点の値のまま残る (OS は更新も検証もしない)。元の親が終了して同じ PID を別のプロセスが使うと、残った子はそのプロセスの子に見え、新しい持ち主が対象だと、走査が無関係な子 (とその子孫) を対象の子として追跡する。`ListProcesses()` は、一覧を取った後に `engine_logic::DropReusedParentLinks` を適用し、**親 PID の持ち主が子より後に生まれている場合は、その子の親 PID を 0 (親なし) にする**。走査の各経路は、この一覧に従う。

- 生成順の値 `ListedProcess::birthOrder` (大きいほど後に生まれた。0 = 不明):
  - 軽い一覧: `SequenceNumber` (PID の再利用を見分けるための値。生成順に増えることは公式の説明にはなく、実測で生成時刻の順と一致することを確かめた)
  - Toolhelp の一覧: 一覧の各プロセスを `PROCESS_QUERY_LIMITED_INFORMATION` で開いて読んだ生成時刻 (`ReadProcessCreationTime`)。1 回の一覧で約 0.8 ms (2026-12 の実測。369 プロセス、非昇格で 221 件を読めた条件)
- リンクを外すのは、親子とも値が分かり、親の値の方が大きいときだけ。値が不明、同じ値、親 PID が一覧にない場合は残す
- 一覧の取得・生成時刻の読み取り・リンクの適用は `ListForScan()` にまとめ、`ListProcesses()` はそれを呼ぶ。`ProcessLister::List` は一覧の生の内容のまま
- 扱わない場合: 生成時刻を読めないプロセス (Toolhelp の場合)、一覧を取った後に PID が入れ替わる場合 (走査はもともと一覧の PID に適用する)、Toolhelp の場合に親と子の生成の間で時計が戻された場合 (実の親子を外すことがある。走査だけの影響で、ETW の起動の通知による追跡は変わらない)
- ETW の起動の通知の親 PID は、子を作った時点の実際の親なので、変えない

**InitialScanForDegradedMode との違い**:
- `InitialScan`: 子孫プロセスの再帰的な収集を行う (ツリー構造を認識)
- `InitialScanForDegradedMode`: 直接の親子関係のみチェック (フラットスキャン)

**循環ガード (親 PID リンクの循環対策)**:

一覧の親 PID (以前の Toolhelp の `th32ParentProcessID` と同じ値) は検証されないため、親プロセスが終了してその PID が再利用されると親子リンクが循環し得る。典型例は「対象プロセス T の元の親 (ランチャー等) が終了し、その PID (例: 2036) が T 自身の子プロセス Q に再利用される」ケースで、T の親リンクが Q を指し Q の親リンクが T を指す。生成順の値が分かる場合は、上の「再利用された親の PID」で T の親リンクが外れて循環しないが、値が不明な場合のために、次の対策を残す。各プロセスの親は 1 つだけなので、循環に到達できるのは循環内のプロセスをルートとしたときに限られる (= 循環内に対象プロセスがいる場合)。

- 旧実装 (v1.1.7 まで。v1.1.6 / v1.1.7 の実機ダンプ 9 件で確認) は `collectDescendants` が訪問済み判定を持たず、この状況で無限再帰して約 7,100 段 (スレッドスタック 1 MB) でスタックオーバーフロー (`0xC00000FD`) を起こしサービスが異常終了していた。`InitialScan` は起動時・設定リロード時に加え NORMAL モードで 20 秒周期 (§9.18) でも実行されるため、循環が発生すると長時間稼働後に発症し、SCM 再起動後も同じプロセス表のため起動 3〜5 秒後に再クラッシュした
- 現行実装はルートごとの visited 集合 (ルート自身を含む) を持つ。循環のない入力では収集結果・順序とも従来と完全に同一で、循環のある入力では到達可能な子孫をちょうど 1 回ずつ収集して終了する (ルート自身は子孫に含まれない)
- 集合をプロセス全体で共有しないのは、複数のルートがある場合の子孫の帰属 (`ApplyOptimization` の `rootPid`) を従来どおり保つため
- ETW 経路 (`OnProcessStart` → `IsTrackedParent`) は本関数を使用しないため影響を受けない

**子孫の探索の索引**: 以前は、子孫を 1 段たどるたびに processMap の全プロセス (約 340) を見直していた。今は、親 → 子の索引を一度だけ作り (O(N))、各ルートは自分の子孫だけをたどる。同じ名前の対象が親子で重なる場合 (Chrome はすべて `chrome.exe`) に、同じ子孫を複数のルートからたどるのは今までと同じ。結果と順序 (子は PID の昇順、深さ優先、ルートごとの visited) は以前の実装と同じで、テストで以前の実装 (参照実装として写したもの) と無作為の入力 (循環・クリティカルを含む) で一致を確かめている。探索は反復なので、深い親子の連なりでもスタックを使い切らない。

### 12.11 ProcessMonitor::CleanupOrphanedSessions() — 孤児 ETW セッションの掃除

UnLeaf は単一インスタンスサービスで、ETW セッション名は `sessionName_ = "UnLeafProcessMonitor_" + GetCurrentProcessId()` (§プロセス監視、`process_monitor.h` の `kSessionNamePrefix`)。プロセスがクラッシュ・強制終了等で `Stop()` を経由せず終了すると、そのセッションは OS 上に残り続ける (高速スタートアップ有効時は「シャットダウン」でも消えず、完全な再起動でのみクリアされる)。残存セッションはリアルタイムコンシューマーが付かないまま内部バッファを使い切り、以後配信が止まる (`Kernel-EventTracing/Admin` イベント ID 1)。次に起動した新しいインスタンスのセッションはこれと無関係のはずだが、実機で「新セッション作成 → 数分後 `Cold-dead detected (count=0)` → 縮退 (`DEGRADED_ETW`, §9.18)」を確認し、孤児セッションを手動停止すると同一起動のまま数百ミリ秒後に配信が回復した (2026-09-27、詳細は SESSION_CONTEXT §8)。

`Start()` は `StartTraceW` の前に `CleanupOrphanedSessions(sessionName_, sessionPrefix_)` を呼び、次を行う:

```
CleanupOrphanedSessions(selfSessionName)
  │
  ├── QueryAllTracesW(最大256セッション) — システム上の全 ETW セッションを取得
  │     失敗 (権限不足等) の場合は何もせず復帰 (Start() は継続、失敗扱いにしない)
  │
  └── 各セッションについて:
        名前が selfSessionName と一致        → スキップ (自分自身)
        名前が "UnLeafProcessMonitor_" で始まらない → スキップ (無関係な他ソフトのセッション)
        それ以外 (= 自分以外の UnLeaf 由来セッション) → ControlTraceW(STOP)
```

| 項目 | 内容 |
|------|------|
| 権限要件 | `QueryAllTracesW` / `ControlTraceW` は管理者または LocalSystem 権限が必要。`UnLeaf_Service.exe` は常に LocalSystem で動作するため本番では機能する。権限が無い場合 (`RunAsConsole` を一般ユーザーで実行時等) は `QueryAllTracesW` が 0 件を返すだけで失敗にならず、処理全体が no-op に縮退する (`--debug` 起動での実機確認済み: 既存の `StartTraceW failed (status=5)` 以外に新たな失敗は発生しない) |
| 安全性 | 停止対象は名前が `UnLeafProcessMonitor_` で始まり自分自身と異なるセッションのみ。プロセスやハンドルは操作しない。ラボ検証 (2026-09-27、管理者権限): `UnLeafProcessMonitor_LABTEST_A`/`_B` を作成 → `A` を自分自身として cleanup 実行 → `B` のみ停止・`A` と実機の `UnLeafProcessMonitor_<実PID>` は無変更を確認 |
| ログ | 1 件以上停止した場合のみ `LOG_INFO(L"[ETW] Cleaned up N orphaned session(s) from a previous instance")`。0 件時は無出力 (毎起動時のログ増加を避けるため) |
| 検証 | 導入時 (2026-09-27) は Release ビルド警告ゼロ・151/151 PASS (今は全テストが `tests/` にある)。実機では 2026-09-27 に手動 (`logman stop` + `Restart-Service`) で同一事象の解消を確認済みだが、本関数による自動解消の実機確認はまだ (次回、孤児が発生する状況で確認予定) |

---

## 13. メモリ管理・ライフタイム管理

### 13.1 shared_ptr によるプロセス管理

`TrackedProcess` は `std::shared_ptr<TrackedProcess>` で管理される:

```cpp
std::map<DWORD, std::shared_ptr<TrackedProcess>> trackedProcesses_;
```

共有所有権が必要な理由:

| 所有者 | 用途 |
|--------|------|
| `trackedProcesses_` map | プライマリ所有権 |
| `WaitCallbackContext` | `OnProcessExit` コールバック中のアクセス保証 |
| `DeferredVerifyContext` | Timer コールバック中のアクセス保証 |

`shared_ptr` により、Timer コールバック実行中にプロセスが `trackedProcesses_` から削除されても、`TrackedProcess` インスタンスが premature destruction されない。

### 13.2 Context ライフサイクル

#### WaitCallbackContext

```
生成: ApplyOptimization() → new WaitCallbackContext{this, pid, tracked}
保存: waitContexts_[pid] = context
破棄:
  - RemoveTrackedProcess() → waitContexts_.erase() → delete
  - Stop() Step 6 → 全 context を delete
```

#### DeferredVerifyContext

```
生成: ScheduleDeferredVerification() → new DeferredVerifyContext{engine, pid, step, seq, process}
      seq = ++deferredTimerSeq_ (タイマーごとに一意。持続タイマーの context は 0)
保存: tp->deferredTimerContext = context  (one-shot)
      tp->deferredDueTime = 今 + 遅延 (one-shot。作れなければ 0。外すとき 0 に戻す。§12.6 の積み直し)
      tp->persistentTimerContext = context (recurring)
破棄:
  - DispatchEnforcementRequest(DEFERRED_VERIFICATION) → 発火したタイマーのハンドルと context を
    timersToDelete / ctxToDelete に移す (DetachDeferredTimer) → ロック外で
    DeleteTimerQueueTimer(INVALID_HANDLE_VALUE) → delete context
  - ETW_THREAD_START のリミット外の確認、STABLE からの違反の遷移 → 待っている確かめ直し (段 0) を
    DetachDeferredTimer で同じく移す
  - CancelProcessTimers() → DeleteTimerQueueTimer(INVALID_HANDLE_VALUE) → delete context
  - Stop() Step 4-5 → 収集 → Timer Queue 破棄 → delete
```

**one-shot タイマー**: 発火したあとも、タイマーキューのタイマーは `DeleteTimerQueueTimer` を呼ぶまで残る。以前は、DispatchEnforcementRequest がハンドルを `nullptr` にするだけで削除せず、追跡したプロセスごとに最大 3 個のタイマーが、サービスの停止まで残っていた。今は、他のタイマーと同じく、ロックの外で削除し、そのあとで context を delete する (コールバックがまだ動いていても、削除が終わるのを待つ)。
**要求とタイマーの照合**: コールバックは、context の `seq` を要求 (`EnforcementRequest::timerSeq`) に入れる。DispatchEnforcementRequest は、今の `deferredTimerContext` の `seq` と一致しない要求 (キューで待つ間に、タイマーが取り消された、作り直された、追跡が外れて作り直された) を、タイマーにもフェーズにも触れずに捨てる (`engine_logic::IsCurrentDeferredRequest`)。以前は、古い要求が、新しいタイマーの context を delete してハンドルを失っていた (その後に新しいタイマーが発火すると、解放済みの領域を読む)。
**one-shot タイマーの使い道**: AGGRESSIVE では遅延検証 (段 1 から)。STABLE・PERSISTENT では、レートリミット内のスレッドのイベントの確かめ直し (段 0。§5.2) だけ。どちらも同じ枠 (`deferredTimer`・`deferredTimerContext`) なので、取り消し (`CancelProcessTimers`)・プロセスの削除 (§12.5)・停止 (§12.8) の後始末と照合は共通。
**recurring タイマー**: context は再利用されるため、コールバック内では delete しない。

### 13.3 ScopedHandle 一覧

| 型名 | 対象 | Deleter |
|------|------|---------|
| `ScopedHandle` | 一般的な `HANDLE` | `CloseHandle` |
| `ScopedSnapshot` | Toolhelp32 スナップショット | `CloseHandle` |
| `ScopedSCMHandle` | Service Control Manager | `CloseServiceHandle` |
| `WaitHandle` | `RegisterWaitForSingleObject` | `UnregisterWaitEx(h, INVALID_HANDLE_VALUE)` |
| `CriticalSection` | `CRITICAL_SECTION` | `DeleteCriticalSection` |
| `CSLockGuard` | `CriticalSection` の RAII ロック | `LeaveCriticalSection` |

`MakeScopedHandle(h)`: `nullptr` と `INVALID_HANDLE_VALUE` を `nullptr` に正規化して `ScopedHandle` を構築する。

### 13.4 コンテナ上限管理 (§8.22)

長時間稼働でコンテナが肥大化しないよう、2 つのコンテナに上限機構を実装している。

| コンテナ | 型 | 上限機構 | 緊急キャップ |
|---------|-----|---------|-------------|
| `errorLogSuppression_` | `map<pair<DWORD,DWORD>, ULONGLONG>` | 60s ごと TTL クリーンアップ (TTL=300s) | 2,000 エントリ超過で先頭 (oldest) から削除 |
| `policyCacheMap_` | `unordered_map<wstring, list<wstring>::iterator>` | LRU エビクション (POLICY_CACHE_MAX_SIZE=1,024) | 最古エントリから自動削除 |

`errorLogSuppression_` は `trackedCs_` で保護される。`PerformPeriodicMaintenance()` が `SUPPRESSION_CLEANUP_INTERVAL` (60s) ごとに TTL 切れエントリを除去し、緊急キャップを `SUPPRESSION_MAX_SIZE` (2,000) で適用する。`policyCacheMap_` は EngineCore 側の重複 Apply 排除用 LRU キャッシュで、`POLICY_CACHE_MAX_SIZE` (1,024) 超過時に最古エントリを自動削除する。

### 13.5 engine_logic 純粋ロジックモジュール (§8.40〜§8.41)

§8.40 で `src/engine/` ディレクトリを新設し、Win32 依存のない純粋 C++ 決定ロジックを `EngineCore` から分離した。

| 関数 | シグネチャ概要 | 用途 |
|------|--------------|------|
| `IsTargetProcess` | `bool(const wstring&, const set<wstring>&)` | 名前の集合 (`targetNameSet_`) の検索 |
| `IsCacheValid` | `bool(bool, uint64_t, uint64_t, uint64_t)` | EcoQoS マイクロキャッシュ有効性判定 |
| `ShouldExitPersistent` | `bool(uint64_t, uint64_t)` | PERSISTENT → STABLE 遷移判定 (60s clean) |
| `NextPhaseOnViolation` | `ProcessPhase(uint32_t, const EnginePolicy&) noexcept` | 違反後フェーズ決定 |
| `DeferredVerifyDelayMs` | `uint32_t(uint8_t, const EnginePolicy&) noexcept` | 遅延検証タイマー遅延計算 |
| `FirstTrackingVerifyDelayMs` | `uint32_t(uint8_t, const EnginePolicy&) noexcept` | 低遅延の設定で新しく追跡したプロセスの最初の強制の後の遅延検証の遅延 (6 段階。§5.2) |
| `NextDeferredVerifyDelayMs` | `uint32_t(bool, uint8_t, uint64_t, const EnginePolicy&) noexcept` | clean だった遅延検証の次の確認までの時間 (0 = 終わり。低遅延の設定での最初の強制の後は 6 段階、違反の後と以前の設定での最初の強制の後は 3 段階。最初の強制の後の途中で違反したときは、その 6 段階の残りの時刻まで。§5.2) |
| `StepAggressiveVerification` | `AggressiveStep(bool ecoQosOn, uint8_t step, bool firstTracking, uint64_t sinceFirstMs, uint32_t violationCount, const EnginePolicy&) noexcept` | AGGRESSIVE の遅延検証の 1 段 (段 1 以上): 次の段の予約・STABLE へ・段 1 からのやり直し・PERSISTENT へ (§5.2) |
| `DecideDeferredRecovery` | `DeferredRecovery(uint32_t pid, ProcessPhase, bool hasContext, uint8_t contextStep, uint32_t contextSeq, uint64_t dueTime, uint64_t phaseStartTime, uint64_t now, uint64_t graceMs) noexcept` | 届かなかった遅延検証の要求: 何もしない・同じ段と番号で積み直す・段 1 から予約し直す (§12.6) |
| `ThreadEventRecheckDelayMs` | `uint32_t(uint64_t, uint64_t) noexcept` | レートリミット内に届いたスレッドのイベントの確かめ直しまでの時間 (リミットの残り。リミット外は 0 = 今すぐ確かめる。§5.2) |
| `IsThreadEventCoveredByCheck` | `bool(uint64_t, uint64_t) noexcept` | スレッドのイベントの要求が、前回の確認 (確かめ直し) で覆われているか (状態を読む前にキューに入っていたか。§5.2) |
| `ShouldRetryEtwStartWithLegacy` | `bool(bool, EtwStartStage, bool) noexcept` | 低遅延の設定の開始・有効化の失敗で、以前の設定でやり直すか (控え 0・1。§7.1) |
| `CheckEtwReception` | `EtwReception(const EtwReceptionInput&, uint64_t, uint64_t) noexcept` | 低遅延のセッションの受信の確認 (控え 2。§15.3) |
| `UpdateEtwLostTrend` | `EtwLossStep(EtwLostTrend&, bool, const EtwSessionLoss&, uint32_t) noexcept` | リアルタイムのバッファの損失が続いているか (控え 4 の `FallBack`) と、イベントの取りこぼしの始まり・止まり (`LossBegan`・`LossEnded`。記録だけ)。`FallBack` が優先。§15.3 |
| `IsTargetByPath` | `bool(const wstring&, const set<wstring>&, const set<wstring>&)` | フルパス一致 → ファイル名一致の順で対象を判定 |
| `IsCurrentDeferredRequest` | `bool(bool hasContext, uint32_t contextSeq, uint32_t requestSeq) noexcept` | 遅延検証の要求が今のタイマーのものか (取り消し・作り直しで古くなった要求は、タイマーにもフェーズにも触れずに捨てる。§13.2) |
| `DecideRegistryPolicy` | `RegistryPolicyDecision(lowerName, path, nameTargets, policyPaths)` | 検出したプロセスにレジストリのポリシーを書くか: `Apply`・`ApplyIfMissing`・`None` (§10.5) |
| `BuildPolicyPaths` | `map<wstring, wstring>(const vector<RegisteredPath>&, resolveRealPath)` | レジストリに書くパス → exe 名の対応 (登録パスと、ファイル名が同じ実体のパス。§10.5) |
| `FormatStatusJson` | `string(const string& version)` | `CMD_GET_STATUS` の応答 JSON の組み立て (§8、付録 B) |
| `ShouldRetryEtwFromDegraded` | `bool(nowMs, baseMs, intervalMs, permanentFailure) noexcept` | DEGRADED_ETW から ETW をもう一度試すか (10 分ごと。アクセス拒否は試さない。§15.3) |
| `DecideEtwRecoveryStep` | `EtwRecoveryStep(const EtwRecoveryInput&) noexcept` | 再起動の後の復帰の確認 (VERIFYING_RECOVERY) の次の動き (§15.3) |
| `FormatPersistentList` | `wstring(const vector<pair<wstring, uint32_t>>&, size_t)` | 60 秒ごとの統計の PERSISTENT の一覧 (`PERSISTENT: name(pid), ...`)。結果は必ず最大の長さ以内 (呼び出し側は 511 文字)。後に項目が続く間は `...` の 3 文字を残して足すので、打ち切ったときは必ず `...` で終わる (最大の長さが接頭辞と `...` の 15 文字より小さい場合だけ、最大の長さで切り詰める)。DEBUG のログを出す設定のときだけ呼ぶ |
| `ClassifyBasicListStatus` | `BasicListStatus(int32_t)` | 軽いプロセスの一覧の問い合わせの状態の意味 (成功・領域を広げる・この実行中は使えない・その回だけ戻る。§12.10) |
| `ParseBasicProcessList` | `bool(const uint8_t*, size_t, vector<ListedProcess>&)` | 軽いプロセスの一覧の内容を確かめて取り出す (順番を保つ。合わなければ false で空。§12.10) |
| `DropReusedParentLinks` | `void(vector<ListedProcess>&)` | 親 PID の持ち主が子より後に生まれている場合に、子の親 PID を 0 にする (§12.10) |
| `BuildChildIndex` | `ChildIndex(const vector<ProcessNode>&)` | 周期スキャンの親 → 子の索引 (子は PID の昇順。§12.10) |
| `CollectDescendantPids` | `vector<uint32_t>(const ChildIndex&, uint32_t)` | 索引で子孫を深さ優先で収集 (反復。ルートごとの visited で循環を止める。§12.10) |
| `DecideProcessStart` | `ProcessStartDecision(bool, bool, bool, bool) noexcept` | ETW の起動のコールバックで要求を入れるか (`enqueue`) と、親が処理待ちで未追跡のためだけに入れたか (`earlyParent`)。入力は名前の対象・親が処理待ち・親が追跡中・パスの対象あり (§12.7) |
| `ReadProcessStart` | `ProcessStartReads(Name&&, Pending&&, TrackedWithGeneration&&)` (テンプレート) | ETW の起動のコールバックの読みの順: 名前の対象 → 親が処理待ち → 親が追跡中と対象の世代 (組で 1 回に読む)。§4.3.1, §12.7 |
| `DispatchProcessStart` | `void(Apply&&, Done&&)` (テンプレート) | 起動の要求の処理の順序: 追跡 (`apply`) の後に処理待ちから減らす (`done`)。§12.7 |
| `BuildPathMatchSets` | `PathMatchSets(const std::vector<RegisteredPath>&, resolveRealPath)` | パス指定の対象の照合の集合: 完全一致のパス (登録パスと実体のパス)、登録パスのファイル名、それと違う実体のファイル名 (スキャンの絞り込みだけ)。§10.5 |
| `RemovedParents` | クラス (`OnRemoved`・`Covers`・`LineageOf`・`OnChildDone`・`Clear`・`Size`) | 子の起動の要求がキューにある間に削除した追跡中の親と、削除の時点の最後の番号と親の系譜。番号がそれ以下の要求は子として処理する。その親を指す要求がなくなれば消える。制御スレッドだけ (§4.3.1) |
| `ImageIdentity`・`Lineage` | 構造体 (名前, パス) と `shared_ptr<const set<ImageIdentity>>` | 追跡中のプロセスの系譜 (自身と追跡の時点の祖先)。登録のときに作り、集合そのものは変えない。Safety Net がパスを解決したときは、本人を足した新しい集合へ差し替える (§9.4) |
| `ExtendLineage`・`MergeLineage` | `Lineage(const Lineage&, const ImageIdentity&)`・`Lineage(const Lineage&, const Lineage&)` | 系譜に足す・合わせる (すでに含むなら同じ集合を返す) (§9.4) |
| `ImageMatchesTargets`・`LineageMatchesTargets` | `bool(const ImageIdentity&, const TargetMatchSets&)`・`bool(const Lineage&, const TargetMatchSets&)` | 名前の対象・パス・登録パスのファイル名のどれかに当たるか。設定の読み込みの判定 (§9.4) |
| `ExitedParents<Holder>` | クラステンプレート (`Add`・`Find`・`Holds`・`Prune`・`RetainMatching`・`Clear`・`Size`) | 終了で削除した追跡中の親を、ハンドル (`Holder`) と系譜とともに猶予の間残す。`Find` は期限内の記録 (子の親の判定)、`Holds` は期限に関係なく記録があるか (ハンドルを持つ終了済みの PID を追跡し直さない)。期限切れと上限を超えた古いものは外し、外したハンドルは呼び出し側がロックの外で閉じる。呼び出し側のロックの下 (`trackedCs_`。§4.3.1) |
| `ChildAncestorLineage` | `Lineage(const Lineage&, bool, const Lineage&, bool, const Lineage&)` (inline) | ETW の子の祖先の系譜を、子とした根拠と同じ条件で選ぶ (§4.3.1) |
| `ScanAncestorLineages` | `unordered_map<uint32_t, Lineage>(const ChildIndex&, const vector<uint32_t>&, Own&&)` (テンプレート) | 全スキャンの子孫ごとの祖先の系譜。経路の途中のプロセスすべての分を引き継ぎ、ルートについて合わせる (§12.10) |
| `SelectTrackedScanRoots` | `vector<uint32_t>(const vector<ProcessNode>&, const ChildIndex&, const unordered_set<uint32_t>& tracked, const unordered_set<uint32_t>& covered)` | 全スキャンの追跡中の起点: 追跡中で覆われていない、祖先に追跡中・覆われたものがない最上位。届かないものは、その上の循環の追跡中の最小の PID (§12.10) |
| `PlanScanDescendants` | `ScanDescendantPlan(const ChildIndex&, const vector<uint32_t>& roots, bool rootsUntracked, IsTracked&&, Own&&)` (テンプレート) | 全スキャンで登録する子孫を起点ごとに (最初に届いた起点の子として、重複なし)。未追跡があれば系譜 (`ancestors`) も (§12.10) |
| `TargetMatchSets` | 構造体 (`names`・`paths`・`pathFileNames`・`pathAliasNames`、`==`・`!=`) | 照合の集合の写し。設定の読み込みの前後で比べ、変わったときだけ世代を進め、削除した親の記録を消す (§4.3.1, §9.3) |
| `IsChildOfTrackedParent` | `bool(bool, bool, bool, bool) noexcept` | 起動の要求を子として処理するか: 親が今追跡中、コールバックで追跡中だった (照合の集合が変わる設定の読み込みで世代が進んでいなければ)、削除の前に受け付けた (`RemovedParents`) のどれか (§4.3.1, §12.7) |
| `TakeCriticalBatch` | `CriticalBatch<T>(std::deque<T>&, size_t)` (テンプレート) | キューの先頭から最大 n 件を順に取り出し、残りがあるか (`remaining`) を返す。§4.3.1 |
| `RunCriticalTick` | `void(Take&&, Signal&&, Dispatch&&)` (テンプレート) | キューの 1 回の処理: 取り出し (`take`。残りがあれば true) → 残りがあれば通知 (`signal`) → 処理 (`dispatch`)。製品とテストが共有する再通知の分岐。§4.3.1 |
| `PendingStarts` | クラス (`Add`・`Remove`・`Contains`・`ContainsChildOf`・`Size`) | キューに入れてまだ処理を終えていない起動の要求の PID ごとの件数 (同じ PID の 2 件は両方終わるまで残る。ない PID の `Remove` は何もしない) と、親の PID ごとの件数 (0 は数えない。`ContainsChildOf`)。ない PID の `Remove` は、親の件数も減らさない。呼び出し側のロック (`queueCs_`) の下で使う (§4.3.1) |
| `DedupNonCritical` | `void(const NonCriticalItem*, size_t, pmr::vector<KeptRequest>&, DedupCounts&, pmr::memory_resource*)` | NON-CRITICAL の要求の重複の除去 (スレッドの生成は PID、優先度の低下は (PID, スレッド ID) ごとに 1 件。最初の出現の順で、番号は最も新しいもの。§4.3.1) |
| `ParsePriorityChangeLayout` | `PriorityChangeLayout(const vector<PriorityChangeField>&)` | TDH のフィールドの名前と大きさから、CpuBasePriorityChange の 4 つのフィールドの位置を決める (詰めて並ぶ 1・2・4 バイトの整数だけ有効。§7.2) |
| `ReadPriorityChange` | `bool(const PriorityChangeLayout&, const uint8_t*, size_t, PriorityChange&)` | 学んだ位置からペイロードを読む (リトルエンディアン、長さを確かめる。§7.2) |
| `IsPriorityLowered` | `bool(uint32_t, uint32_t) noexcept` | 優先度が下がったか (新 < 旧。§5.2) |
| `MergePriorityRecheck` | `size_t(vector<PriorityRecheck>&, uint32_t, uint32_t, uint64_t, uint64_t, size_t)` | 確かめ直しの一覧に (PID, スレッド ID) を入れるか期限を延ばす。あふれたら期限の最も近いものを捨て、その位置を返す (なければ `kNoEntryDropped`。§5.2) |
| `PriorityRecheckWaitMs` | `uint32_t(bool, bool, uint64_t, uint64_t) noexcept` | 制御ループの待ち時間 (一覧が空で回りの途中でなければ `kWaitForever`、回りの途中か回りの時刻が来ていれば 0、それ以外は次の回りまで。§12.3) |
| `PruneExpiredPriorityRechecks` | `size_t(vector<PriorityRecheck>&, uint64_t)` | 期限 (`endMs`) が回りの開始の時刻以下の項目を消す (§5.2) |
| `IsPriorityEnforceHeld` | `bool(uint64_t, uint64_t, uint64_t) noexcept` | 優先度の低下での強制を控えるか (前回の失敗から保留の時間の中。失敗がなければ偽。§5.2) |
| `NextRescueBatch` | `vector<uint32_t>(const vector<uint32_t>&, uint32_t, size_t)` | 昇順の PID から、前回の最後の PID の次から指定の数を選ぶ (末尾で先頭に戻る。§12.6) |

全関数は **Win32 API ゼロ** の純粋 C++ 実装であり、`tests/test_engine_logic.cpp` (209 テストケース) でカバーされている。`EnginePolicy` 構造体のテストは `tests/test_engine_policy.cpp` (3 テストケース) に分離されている。

---

## 14. 同期・排他制御

### 14.1 CriticalSection 一覧

| 変数名 | 所属クラス | 保護対象 |
|--------|-----------|---------|
| `trackedCs_` | EngineCore | `trackedProcesses_`, `waitContexts_`, `errorLogSuppression_`。`targetGeneration_` (atomic) は、設定の読み込みがこの下で進め、コールバックがこの下で追跡中の親と組で読む (§4.3.1)。追跡中のプロセスの系譜 (`lineage`。不変の共有の集合) は、この下で写しを取る (`IsTrackedParent`・`GetTrackedPath`。§9.4) |
| `queueCs_` | EngineCore | `criticalQueue_`, `nonCriticalQueue_`, `pendingStarts_` (`trackedCs_` と同時に持たない。§12.7)。`removedParents_` はロックなし (制御スレッドだけ) |
| `pendingRemovalCs_` | EngineCore | `pendingRemovalPids_` |
| `policySetCs_` | EngineCore | `policyCacheMap_` と LRU の一覧 (重複の適用を省く。§13.4) |
| `targetCs_` | EngineCore | `targetNameSet_`, `targetPathSet_`, `pathTargetFileNames_`, `pathTargetAliasNames_`, `pathTargetCount_`, `policyPaths_` |
| `handlerCs_` | IPCServer | `handlers_` |
| `cs_` | UnLeafConfig | `targets_`, `configPath_`, `logLevel_` 等 |
| `cs_` | LightweightLogger | `fileHandle_`, `initialized_`, `rotationEnabled_` 等 |
| `policyCs_` | RegistryPolicyManager | `policyMap_`, `ifeoMap_` (ZERO I/O) |
| `manifestCs_` | RegistryPolicyManager | マニフェストファイル I/O |

### 14.1.1 std::mutex 一覧

| 変数名 | 所属クラス | 保護対象 |
|--------|-----------|---------|
| `lifecycleMtx_` | ProcessMonitor | `Start()` と `Stop()` の全体 (後始末 `ReclaimLocked()` とコンシューマーの join を含む) を直列化する。`IsHealthy()` とコンシューマーのスレッドは取らない (§7.5) |
| `stopMtx_` | ProcessMonitor | ティアダウン (`sessionHandle_`, `traceHandle_`) vs IPC スレッドの `IsHealthy()` / `IsTraceSessionAliveLocked()` を直列化。コンシューマーによる `traceHandle_` の公開、`Start()` による `sessionHandle_` の公開とヘルスチェック状態の初期化もこの下で行う。mutable ヘルスチェック状態 (`lastCheckedLost_`, `lastTraceCheckTime_`, `cachedTraceAlive_`) の排他も兼ねる (§9.15-D, §7.5) |

### 14.2 プロセス間 Mutex

| 名前 | 用途 | 取得箇所 |
|------|------|---------|
| `Global\UnLeafLogRotation` | ログローテーション排他 | `LightweightLogger::CheckRotation()` (Service のみ) |
| `Global\UnLeafConfigSave` | UnLeaf.ini の書き込み排他 (Manager と Service) | `UnLeafConfig::Save()` |

`Global\UnLeafLogRotation`: INFINITE 待機。`WAIT_ABANDONED` (前回保持プロセスが異常終了) の場合も取得とみなしてローテーションを継続する。Mutex ハンドルは `Initialize()` で `CreateMutexW` により確保し、`Shutdown()` で `CloseHandle`。

`Global\UnLeafConfigSave`: 保存のたびに `CreateMutexExW` で作成または開き、最長 2 秒待つ。DACL を明示し、SYSTEM と Administrators にだけアクセスを許す (`D:P(A;;GA;;;SY)(A;;GA;;;BA)`)。ハンドルは待機と解放に必要な権限 (`SYNCHRONIZE | MUTEX_MODIFY_STATE`) だけを求める。`WAIT_ABANDONED` は取得とみなす (前の保持者の書き込みはアトミックなので、ファイルは壊れていない)。作れない・開けない・時間内に取れない場合は保存を失敗にする。作成のみの書き込み (新規作成、JSON の移行) はこのミューテックスを使わない (既存のファイルを置き換えないため)。`Save()` は `cs_` を保持したまま待つ。

### 14.3 ロック順序 (プロセス内)

デッドロックを回避するため、複数のロックを取得する場合は以下の順序を守る:

```
manifestCs_ → policyCs_ (RegistryPolicyManager の SaveManifest() だけ。policyCs_ の中のコードは manifestCs_ を取らない)
lifecycleMtx_ → stopMtx_ (ProcessMonitor の Start() / Stop()。stopMtx_ の中のコードは lifecycleMtx_ を取らない。§7.5)
```

その他のロックは同時取得されないか、単独で使用される。

### 14.4 atomic パターン

| 変数 | 型 | 用途 |
|------|-----|------|
| `running_` | `atomic<bool>` | エンジン実行状態 |
| `stopRequested_` | `atomic<bool>` | 停止要求フラグ |
| `totalViolations_` | `atomic<uint32_t>` | 累計 violation 数 |
| `totalRetries_` | `atomic<uint32_t>` | エラーリトライ累計 |
| `totalHandleReopen_` | `atomic<uint32_t>` | ハンドル再オープン累計 |
| `wakeupConfigChange_` | `atomic<uint32_t>` | Config Change wakeup 回数 |
| `wakeupSafetyNet_` | `atomic<uint32_t>` | Safety Net wakeup 回数 |
| `wakeupEnforcementRequest_` | `atomic<uint32_t>` | Enforcement wakeup 回数 |
| `wakeupProcessExit_` | `atomic<uint32_t>` | Process Exit wakeup 回数 |
| `persistentEnforceApplied_` | `atomic<uint32_t>` | PERSISTENT enforce 適用数 |
| `persistentEnforceSkipped_` | `atomic<uint32_t>` | PERSISTENT enforce スキップ数 |
| `error5Count_` | `atomic<uint32_t>` | ERROR_ACCESS_DENIED 累計 |
| `error87Count_` | `atomic<uint32_t>` | ERROR_INVALID_PARAMETER 累計 |
| `operationMode_` | `atomic<OperationMode>` | 縮退運転のモード。制御スレッドが書き、IPC スレッドの `GetHealthInfo()` が読む |
| `shutdownWarnings_` | `atomic<uint32_t>` | シャットダウン時の警告数 |
| `ntApiSuccessCount_` | `atomic<uint32_t>` | NT API 成功数 |
| `ntApiFailCount_` | `atomic<uint32_t>` | NT API 失敗数 |
| `policyApplyCount_` | `atomic<uint32_t>` | ポリシー適用数 |
| `etwThreadDeduped_` | `atomic<uint32_t>` | ETW Thread 重複排除数 |
| `enforceCount_` | `atomic<uint32_t>` | PulseEnforce 総呼び出し数 |
| `enforceSuccessCount_` | `atomic<uint32_t>` | 成功数 |
| `enforceFailCount_` | `atomic<uint32_t>` | 失敗数 |
| `enforceLatencySumUs_` | `atomic<uint64_t>` | レイテンシ合計 (μs) |
| `enforceLatencyMaxUs_` | `atomic<uint32_t>` | 最大レイテンシ (μs) |
| `lastEnforceTimeMs_` | `atomic<uint64_t>` | 最終エンフォース時刻 (Unix Epoch ms) |
| `configChangeDetected_` | `atomic<uint32_t>` | 設定変更検知数 |
| `configReloadCount_` | `atomic<uint32_t>` | 設定リロード数 |
| `enabled_` (Logger) | `atomic<bool>` | ログ出力有効/無効 (acquire/release) |

統計カウンタは `memory_order_relaxed` で十分 (厳密な順序は不要)。
`stopRequested_` は `memory_order_seq_cst` (デフォルト) で、停止シグナルの可視性を保証する。

---

## 15. エラー処理・自己修復

### 15.1 HandleEnforceError

HandleEnforceError は PulseEnforce が `SetProcessInformation` に失敗した際に呼ばれ、エラーを数えて記録する。エラーコードは、失敗した呼び出しの直後に取る (`SetProcessThrottleOff()`、`src/common/process_throttle.h`)。以前は、`SetPriorityClass` とスレッドの走査のあとに `GetLastError()` を読んでいたため、走査の最後に設定される `ERROR_NO_MORE_FILES` (18) が渡り、エラー別のカウンターは常に 0 だった。

```
HandleEnforceError(hProcess, pid, error)
  │
  ├── totalRetries_.fetch_add(1, relaxed)
  ├── エラーコード別カウンタ更新 (ヘルス JSON の access_denied / invalid_parameter)
  │   error == 5  → error5Count_++
  │   error == 87 → error87Count_++
  │
  ├── プロセス生存確認
  │   GetExitCodeProcess(hProcess, &exitCode)
  │
  ├── CSLockGuard(trackedCs_) ← TrackedProcess の更新はロック内
  │   追跡のエントリがない (初回の強制の失敗) → return (カウンタだけが更新される)
  │   ├── tp->consecutiveFailures++
  │   └── tp->lastErrorCode = error
  │
  ├── エラーログ抑制チェック
  │   キー: (pid, error)
  │   errorLogSuppression_ map で 60s 以内の重複ログを抑制
  │   (新しく入れるとき、件数が SUPPRESSION_MAX_SIZE の半分 (1,000) を超えたら古い順に外す。§13.4)
  │   → shouldLog = true/false
  │
  ├── プロセスが終了済み → processHandle.reset() → return
  │   (Wait コールバック経由で RemoveTrackedProcess が呼ばれる)
  │
  └── プロセスは生きている: 追跡もハンドルもそのまま (エラーの種類によらない)
      shouldLog のとき
        ERROR_ACCESS_DENIED (5) で consecutiveFailures > 2
          → "[GIVE_UP] ... access denied" (DEBUG)
        それ以外で consecutiveFailures > MAX_RETRY_COUNT (5)
          → "[GIVE_UP] ... error=<n>" (DEBUG)
```

生きているプロセスのハンドルは、エラーの種類によらず捨てない。追跡中でハンドルのないプロセスは、強制の要求がすべて飛ばされ、ハンドルを開き直す経路 (`ReopenProcessHandle`) も呼ばれていないので、捨てるとプロセスの終了まで保護が外れる。以前の `ERROR_INVALID_HANDLE`・`ERROR_INVALID_PARAMETER` の分岐 (ハンドルを捨てる) は、エラーコードの取り違えのために到達しなかった。エラーコードを直すのにあわせて、取り除いた。

### 15.1.1 ReopenProcessHandle

ハンドルを開き直して、終了の待ちも登録し直す関数。**v1.1.5 から呼び出し元がない (使っていない)**。ハンドルを失った追跡中のプロセスは、強制の要求がすべて飛ばされるので、この関数は自動回復の経路ではない (§15.1)。将来使うときのために残してあり、呼ぶ前に `UnregisterWaitEx` と `waitProcessHandle` の順序を確かめること (コードのコメント)。手順:

```
ReopenProcessHandle(pid)
  │
  ├── totalHandleReopen_++
  ├── OpenProcess(0x1200, pid) → 新しい制御ハンドル
  │   失敗 → return false
  │
  ├── CSLockGuard(trackedCs_)
  │   ├── 古い waitHandle を収集
  │   ├── waitProcessHandle.reset()
  │   ├── processHandle = MakeScopedHandle(新ハンドル)
  │   ├── consecutiveFailures = 0 (カウンタリセット)
  │   ├── OpenProcess(SYNCHRONIZE) → 新しい待機ハンドル
  │   └── RegisterWaitForSingleObject(OnProcessExit) → 新 WaitCallbackContext
  │
  ├── (ロック外) UnregisterWaitEx(旧waitHandle, INVALID_HANDLE_VALUE)
  └── delete oldContext
```

### 15.2 リトライ戦略

専用の再試行の予定 (バックオフ) はない。失敗したプロセスは追跡されたまま、次の通常の強制 (ETW のイベント、遅延検証・持続のタイマー、Safety Net) で再び試される。`[GIVE_UP]` は、連続の失敗が多いことを知らせる DEBUG のログだけで、強制は止めない。

| エラー | `[GIVE_UP]` を出す連続失敗 | ハンドル |
|--------|---------------------------|---------|
| ACCESS_DENIED (5) | 3 回目から | そのまま |
| その他 (INVALID_HANDLE・INVALID_PARAMETER を含む) | 6 回目から (`MAX_RETRY_COUNT` = 5 を超えたとき) | そのまま |
| (プロセスが終了済み) | - | reset (終了の処理で追跡から外れる) |

以前の設計書にあった、`nextRetryTime` による指数バックオフ (50ms × 2^n) は、値が書かれるだけで読まれておらず、実装されていなかった。`nextRetryTime` と `RETRY_BACKOFF_BASE_MS` は削除した。

### 15.3 ETW 復旧

```
PerformPeriodicMaintenance()
  │
  ├── (30s ごと) operationMode_ == NORMAL && etwState_ != VERIFYING_RECOVERY
  │   && !processMonitor_.IsHealthy()
  │   └── RestartETW()
  │
  ├── (30s ごと) Phase B (NORMAL のみ。VERIFYING_RECOVERY の間は行わない)
  │   ├── 低遅延のセッションの確認 (CheckLowLatencyEtwSession。低遅延の設定のときだけ。§7.1)
  │   │   ├── 控え 2: CheckEtwReception(セッションの開始からの時間, ProcessStart・ThreadStart の受信の数)
  │   │   │   ├── NoThreadStart  (開始から 120s (ETW_RECEPTION_THREAD_WINDOW_MS) で ThreadStart が 0。
  │   │   │   │                   スレッドは PC 全体で常に作られるので、受信の障害) → LOG_ALERT
  │   │   │   └── NoProcessStart (開始から 600s (ETW_RECEPTION_PROCESS_WINDOW_MS) で ProcessStart が 0。
  │   │   │                       10 分どのプロセスも起動しない静かな PC でも起きる。想定した動作) → LOG_INFO
  │   │   ├── 控え 4: セッションの統計 (QuerySessionLoss) の RealTimeBuffersLost が、前回の確認から
  │   │   │   増える回が 2 回 (ETW_LOST_GROWING_CHECKS) 続いた (UpdateEtwLostTrend → FallBack。
  │   │   │   受け手が追いつかずリアルタイムのバッファを失い続けた。以前の設定の大きなバッファで
  │   │   │   吸収できる) → LOG_ALERT
  │   │   │   (イベントが届き続けて控え 2 が働かない場合の取りこぼし。取りこぼしの通知 (Opcode 32) は
  │   │   │   リアルタイムのバッファの損失を含まないので使わない)
  │   │   ├── 控え 2 の NoThreadStart・NoProcessStart、または控え 4 の FallBack
  │   │   │   → UseLegacySession() (Service が止まるまで以前の設定) → RestartETW()
  │   │   │   再起動の 3 分の待ち (ETW_RESTART_COOLDOWN_MS) は適用しない (一度だけ)。同じ回の
  │   │   │   hot stall / cold dead の再起動はしない
  │   │   └── それ以外 (切り替えない回) で EventsLost だけが増える (書き込みの側の取りこぼし):
  │   │       切り替えず、増え始めた回 (LossBegan) と増えなくなった回 (LossEnded。その間の件数) に
  │   │       LOG_INFO を 1 行ずつ出すだけ。観測した取りこぼしの時間帯 (約 70 分。他のリアルタイムの
  │   │       セッションのバックアップのファイルが満杯だった時間帯と一致したが、原因は特定していない)
  │   │       では、以前の設定に切り替えても EventsLost の改善を確認できず、配信の約 1 秒の遅れだけが
  │   │       Service の停止まで残ったため。取りこぼした ProcessStart の対象は、実行中なら周期
  │   │       スキャン (20s) で再検出する (その前に終了したものは拾えない)。切り替える回は、この
  │   │       INFO を出さない (再起動で記録を空にする)
  │   └── hot stall / cold dead → RestartETW()
  │
  ├── (30s ごと) Phase A: etwState_ == VERIFYING_RECOVERY のとき
  │   engine_logic::DecideEtwRecoveryStep(Kernel-Process のイベントが増えたか,
  │                                       期限 (再起動から 30s) を過ぎたか,
  │                                       対象が動いているか, 縮退からの試行か, 再起動の回数,
  │                                       低遅延の設定か)
  │   「増えたか」は GetProviderEventCount() (Kernel-Process のイベントだけを数える) を、
  │   再起動の直後の値と比べる。GetEventCount() はヘッダーなども数えるので、
  │   ヘッダーだけが届くセッションを復帰と見なしてしまう
  │   ├── Confirmed          → etwState_ = HEALTHY
  │   │                        縮退からの試行なら operationMode_ = NORMAL
  │   │                        (LOG "Recovered from DEGRADED_ETW")
  │   ├── Wait               → 待つ
  │   ├── RestartAgain       → (NORMAL からの復帰の 1 回目の失敗) RestartETW()
  │   ├── FallBackToDegraded → etwState_ = DEGRADED, operationMode_ = DEGRADED_ETW
  │   │                        (NORMAL からの 2 回目の失敗、または縮退からの試行の失敗。
  │   │                         縮退からの試行は、対象の有無によらず、2 回目の再起動をしない)
  │   ├── RetryWithLegacySession → (控え 3。低遅延の設定で、上の 2 つになるとき)
  │   │                        LOG_ALERT → UseLegacySession() → RestartETW()。再起動の回数は
  │   │                        そのまま (これも失敗したら、上の規則のとおり)
  │   └── AssumeHealthy      → (NORMAL からの復帰で、対象が動いていない) etwState_ = HEALTHY
  │
  ├── operationMode_ == DEGRADED_ETW && etwState_ != VERIFYING_RECOVERY
  │   └── 前回の試行 (なければ起動時刻) から 10 分 (ETW_DEGRADED_RETRY_INTERVAL_MS) で
  │       RestartETW()。LastStartStatus() == ERROR_ACCESS_DENIED (権限不足。再試行で
  │       直らない) のときは試みない
  │
  └── operationMode_ == DEGRADED_ETW
      │
      └── 20s ごとに InitialScanForDegradedMode()
          (プロセスの一覧でスキャン。§12.10。縮退からの試行の受信確認の間も続ける)

RestartETW()
  ├── 停止の要求があれば何もしない (EngineCore::Stop() が最後に回収する。§12.8)
  ├── processMonitor_.Stop() → Sleep(50) → (停止の要求の再確認) → processMonitor_.Start()
  ├── lastEtwRestartTime_ = 今 (成功・失敗とも)。etwLostTrend_ を消す (Start() が lost の数を 0 に戻す)
  ├── 成功 → etwState_ = VERIFYING_RECOVERY (期限 = 今 + ETW_RECOVERY_VERIFY_MS)
  │          (operationMode_ は変えない)
  └── 失敗 → etwState_ = DEGRADED, operationMode_ = DEGRADED_ETW
```

縮退からの再試行で、`NORMAL` に戻すのは、イベントの受信を確認してから。`Start()` の成功は、コンシューマーが起動したことだけで、受信を意味しない。確認の間は、`DEGRADED_ETW` のフォールバックのスキャンを続け、IPC の応答 (`engine.mode`) も `DEGRADED_ETW`、全体の `status` も `degraded` のまま (`VERIFYING_RECOVERY` は内部状態で、IPC には出さない)。

アクセス拒否 (`StartTraceW` の status=5。ETW のセッションを開始する権限がない。非昇格での `debug` 起動など) は永続的な権限不足で、再試行では直らないので、試みない。再試行で直る見込みがあるのは、一時的な失敗 (ETW のセッション数の上限など) や、「開始はできたがイベントが届かない」状態。

**以前のセッションの設定に戻す控え** (§7.1): どの控えも、キーワードとセッションの設定を一緒に以前の設定 (2026-12 より前の動作) へ戻し、Service が止まるまでそのままにする。0・1 は `ProcessMonitor::Start()` の中 (開始・有効化の失敗)、2〜4 は上の Phase B・Phase A。どれも 1 回だけ ALERT か INFO を出す (どの控えか、元の status か数)。cold dead は全イベント数 (ヘッダーを含む) で見るので受信の問題を検出できず、控え 2 がその穴を埋める。控え 2 の ProcessStart の窓では、本当に ProcessStart が届かない環境で、最長 10 分の間、新しい対象の検出を周期スキャン (最長 20 秒の遅れ) に頼る。

### 15.4 縮退運転 (OperationMode)

| モード | 条件 | 動作 |
|--------|------|------|
| `NORMAL` | ETW 正常 | ETW イベント駆動 + Safety Net |
| `DEGRADED_ETW` | ETW 障害 | 20s ごとのフォールバックスキャン (プロセスの一覧、§12.10)。10 分ごとに ETW の再起動を試み、受信を確認したら `NORMAL` に戻る (アクセス拒否では試みない。§15.3) |

### 15.5 エラーログ抑制

同一 PID × 同一エラーコードのログ出力は 60 秒間に 1 回のみ:

```
errorLogSuppression_: map<pair<DWORD, DWORD>, ULONGLONG>
  キー: (pid, errorCode)
  値:   最終ログ出力時刻

shouldLog = (now - lastLogTime >= ERROR_LOG_SUPPRESS_MS)
```

プロセスが `RemoveTrackedProcess()` で削除される際、対応する抑制エントリもクリーンアップされる。

---

## 16. Job Object 管理 (廃止)

Job Object の仕組み (ルートの対象を UnLeaf の Job に入れ、5 秒ごとに `QueryInformationJobObject` で Job の中の新しい子を探す) は削除した (v2.0.0)。理由:

- 対象のハンドルは `PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_INFORMATION` (0x1200) だけを持ち、`AssignProcessToJobObject` に要る `PROCESS_SET_QUOTA`・`PROCESS_TERMINATE` がなかった。割り当ては毎回 `ERROR_ACCESS_DENIED` で失敗し、作った Job はすぐ閉じていた (保持された Job は 0。実機で確認)
- `JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK` を付けていたので、割り当てられたとしても、子は Job の外で作られる
- 子の追跡は、ETW の親 PID (`OnProcessStart`、§4) と周期スキャン (`InitialScan`、§12.10) が担う。Job は関わっていなかった

動作は変わらない。新しいルートの対象ごとの無駄な呼び出し (`IsProcessInJob`・`CreateJobObjectW`・`SetInformationJobObject`・失敗する割り当て・`CloseHandle`) と、ロック `jobCs_` がなくなった。

---

## 17. セキュリティ

### 17.1 DACL 構成 (PipeSecurityDescriptor)

Named Pipe に適用される DACL:

| ACE | SID | 権限 |
|-----|-----|------|
| #0 | SYSTEM (S-1-5-18) | GENERIC_READ \| GENERIC_WRITE |
| #1 | Administrators (S-1-5-32-544) | GENERIC_READ \| GENERIC_WRITE |

- `SECURITY_ATTRIBUTES` を `CreateNamedPipeW` に渡す
- DACL 初期化に失敗した場合、IPC サーバーは **起動しない** (セキュリティリスク回避)

### 17.2 認可フロー

```
AuthorizeClient(pipeHandle, cmd)
  │
  ├── GetCommandPermission(cmd)
  │   ├── PUBLIC  → return AUTHORIZED (即許可)
  │   ├── ADMIN   → トークン検証必要
  │   └── SYSTEM_ONLY → トークン検証必要
  │
  ├── ImpersonateNamedPipeClient(pipeHandle)
  │   失敗 → return ERROR_IMPERSONATION
  │
  ├── OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, OpenAsSelf = TRUE)
  │   失敗 → RevertToSelf() → return ERROR_TOKEN
  │
  ├── ADMIN:
  │   IsTokenAdmin(hToken) → CheckTokenMembership(adminSid)
  │
  ├── SYSTEM_ONLY:
  │   IsTokenSystem(hToken) || IsTokenAdmin(hToken)
  │
  ├── CloseHandle(hToken)
  ├── RevertToSelf()
  └── return AUTHORIZED / UNAUTHORIZED
```

### 17.3 入力バリデーション

#### 対象の検証 (IsValidTargetEntry)

対象は、名前 (`\` も `/` も含まない) かパスのどちらかである。どちらも `IsIniSafeTargetKey()` を満たす必要がある。INI の `[Targets]` のキーとして書いて、同じ文字列で読み戻せる条件である。具体的には、制御文字 (U+0000〜U+001F。U+007F は Windows のファイル名に使えるので対象外)、`=`、対になっていない UTF-16 サロゲート (UTF-8 にすると U+FFFD に変わる) を含まず、先頭が `[`・`;`・`#`・空白でなく、末尾が空白でないこと。

```
IsValidProcessName(name)   ← 名前
  ├── 空文字列チェック → false
  ├── 長さ上限チェック (MAX_PROCESS_NAME_LEN = 260) → false
  ├── パストラバーサル ("..") → false
  ├── IsIniSafeTargetKey → false (不合格時)
  ├── 文字種チェック:
  │     iswalnum (MSVC では Unicode の文字・数字を含む), '_', '.', '-'
  │     さらに  space ! # $ % & ' ( ) + , ; @ [ ] ^ ` { } ~
  │     それ以外 (\ / : * ? " < > | = と、非 ASCII の記号) → false
  └── ".exe" 末尾チェック → false (不一致時)

IsValidTargetEntry(entry)  ← パス
  ├── 長さ上限チェック (MAX_PATH) → false
  ├── 先頭が "X:\" か "\\" でない (相対パス) → false
  ├── IsIniSafeTargetKey → false (不合格時)
  ├── 接頭辞 \\?\UNC\ / \\?\ / \\.\ を認識し、その後ろを検査する
  │     * ? " < > | → false
  │     ':' はドライブ文字の直後だけ ("X:\"。接頭辞の後ろでは "X:/" も可。CanonicalizePath が
  │     '/' を '\' に直すため、以前から有効で動いていた)。それ以外 → false
  ├── パストラバーサル ("..") → false
  └── ".exe" 末尾チェック → false (不一致時)
```

- 名前で記号を許す (`notepad++.exe`、`League of Legends.exe`、`テスト (x64).exe` など)。非 ASCII の文字を含む名前にも許す。マニフェストが、どの名前もそのまま保存できる形式になったため。
- **名前とパスの同一性** (`FoldCase()`、`types.h`): 2 つの名前・パスが同じであるのは、レジストリが同じキー・値名として扱うときに限る。UTF-16 の 1 文字ずつ、レジストリの比較と同じ OS の大文字化表で大文字化し、結果が同じなら同じとする (サロゲートは変えない)。表現は、ASCII を小文字、非 ASCII を大文字化した文字にする。重複の判定 (`AddTarget`)、エンジンの照合 (`IsTargetProcess`、`targetNameSet_`、`pathTargetFileNames_`)、IFEO のキー名、PT の値名 (`NormalizePath` / `CanonicalizePath`)、マニフェストのキーが、すべて同じ関数を通る。`Äpp.exe` と `äpp.exe` は同じ名前、`K` (ケルビン記号) と `k` は別の名前である。
- パスの非 ASCII の文字は、従来どおり制限しない。
- `UnLeafConfig::AddTarget()` は、追加の前に同じ検査を行う。検査の順は、`IsValidTargetEntry` (`Invalid`)、重要プロセスの判定 (パスはファイル名の部分で判定する、`Protected`)、重複 (大文字小文字を区別しない、`Duplicate`) である。追加した対象が、次の読み込みで捨てられることはない。

#### IPC データサイズ検証

- `dataLength >= UNLEAF_MAX_IPC_DATA_SIZE (65536)` → `RESP_ERROR_INVALID_INPUT`
- `CMD_SET_INTERVAL`: 4 バイト固定長、値範囲 10 ~ 60,000 ms

#### クリティカルプロセス保護

`IsCriticalProcess()` により、システム重要プロセスのターゲット登録をブロックする (§D 参照)。

---

# 付録

## A. 定数一覧

### A.1 バージョン・識別子 (types.h)

| 定数名 | 型 | 値 |
|--------|-----|-----|
| `VERSION` | `const wchar_t*` | `L"2.0.0"` |
| `SERVICE_NAME` | `const wchar_t*` | `L"UnLeafService"` |
| `SERVICE_DISPLAY_NAME` | `const wchar_t*` | `L"UnLeaf Service"` |
| `SERVICE_DESCRIPTION` | `const wchar_t*` | `L"Optimization Engine (Native C++ Edition)"` |
| `PIPE_NAME` | `const wchar_t*` | `L"\\\\.\\pipe\\UnLeafServicePipe"` |

### A.2 ファイル・バッファ制限 (types.h)

| 定数名 | 値 | 説明 |
|--------|-----|------|
| `CONFIG_FILENAME` | `L"UnLeaf.ini"` | 設定ファイル名 |
| `CONFIG_FILENAME_OLD` | `L"UnLeaf.json"` | 旧形式 (マイグレーション用) |
| `LOG_FILENAME` | `L"UnLeaf.log"` | ログファイル名 |
| `LOG_BACKUP_FILENAME` | `L"UnLeaf.log.1"` | ログバックアップ名 |
| `MAX_LOG_SIZE` | 102,400 | 最大ログサイズ (100KB) |
| `UNLEAF_MAX_IPC_DATA_SIZE` | 65,536 | IPC 最大データサイズ |
| `UNLEAF_MAX_LOG_READ_SIZE` | 8,192 | ログ読み取り最大サイズ/回 |
| `UNLEAF_MAX_PROCESS_NAME_LEN` | 260 | プロセス名最大長 |

### A.3 EcoQoS 制御定数 (types.h)

| 定数名 | 値 | 説明 |
|--------|-----|------|
| `UNLEAF_THROTTLE_VERSION` | 1 | PROCESS_POWER_THROTTLING_STATE Version |
| `UNLEAF_THROTTLE_EXECUTION_SPEED` | 0x1 | 実行速度制御フラグ |
| `UNLEAF_THROTTLE_IGNORE_TIMER` | 0x4 | タイマー無視フラグ (Win11) |
| `UNLEAF_PROCESS_POWER_THROTTLING` | 4 | ProcessInformationClass |
| `NT_PROCESS_POWER_THROTTLING_STATE` | 77 | NtApi ProcessInformationClass |
| `UNLEAF_TARGET_PRIORITY` | HIGH_PRIORITY_CLASS | ターゲット優先度 |
| `UNLEAF_MIN_PRIORITY` | NORMAL_PRIORITY_CLASS | 最低許容優先度 |

### A.4 スレッド制御定数 (types.h)

| 定数名 | 値 | 説明 |
|--------|-----|------|
| `UNLEAF_THREAD_THROTTLE_VERSION` | 1 | THREAD_POWER_THROTTLING_STATE Version |
| `UNLEAF_THREAD_THROTTLE_EXECUTION_SPEED` | 0x1 | 実行速度制御フラグ |
| `UNLEAF_THREAD_POWER_THROTTLING` | 3 | ThreadInformationClass (SDK の `ThreadPowerThrottling`。`static_assert` で一致を確かめる) |

### A.5 リトライ・制限定数 (types.h)

| 定数名 | 値 | 説明 |
|--------|-----|------|
| `MAX_TRACKED_PROCESSES` | 2,000 | 最大追跡プロセス数 (engine_core.h) |
| `EXITED_PARENT_GRACE_MS` | 3,000 | 終了で削除した追跡中のプロセスを、子の親として数える猶予 (engine_core.h。§4.3.1) |
| `MAX_EXITED_PARENTS` | 256 | 終了した親の記録の上限。超えたら古い順に外す (engine_core.h。§4.3.1) |
| `MAX_PENDING_REMOVALS` | 4,096 | pendingRemoval キュー上限 (engine_core.h) |
| `MAX_DRAIN_PER_TICK` | 256 | ProcessPendingRemovals 1tick最大ドレイン数 (engine_core.h) |
| `MAX_RETRY_COUNT` | 5 | この回数を超えて連続で失敗したら `[GIVE_UP]` を DEBUG で出す (強制は続ける。§15.2) |
| `UNLEAF_MIN_INTERVAL_MS` | 10 | 最小インターバル (IPC) |
| `UNLEAF_MAX_INTERVAL_MS` | 60,000 | 最大インターバル (IPC) |
| `WINDOWS_11_BUILD_THRESHOLD` | 22,000 | Windows 11 最小ビルド番号 |
| `MAX_PENDING_QUEUE_SIZE` | 512 | PendingRemoval lock-free キュー上限 (registry_manager.h §9.14-B) |

### A.6 NT ステータスコード (types.h)

| 定数名 | 値 | 説明 |
|--------|-----|------|
| `STATUS_SUCCESS` | 0x00000000 | 成功 |
| `STATUS_INFO_LENGTH_MISMATCH` | 0xC0000004 | バッファサイズ不足 |
| `STATUS_ACCESS_DENIED` | 0xC0000022 | アクセス拒否 |

### A.7 タイミング定数 (engine_core.h)

| 定数名 | 値 (ms) | 説明 |
|--------|---------|------|
| `AGGRESSIVE_DURATION` | 3,000 | AGGRESSIVE 持続時間 (違反の後) |
| `DEFERRED_VERIFY_1` | 200 | 遅延検証 Step 1 |
| `DEFERRED_VERIFY_2` | 1,000 | 遅延検証 Step 2 |
| `DEFERRED_VERIFY_FINAL` | 3,000 | 遅延検証 Step 3 (最終) |
| `FIRST_TRACKING_VERIFY_AT_MS` | 200・950・1,950・2,950・3,950・4,950 | 低遅延の設定で新しく追跡したプロセスの最初の強制の後の遅延検証 (6 回。最後が最終。途中で違反したときも、残りの時刻で確かめる。以前の設定では使わない) |
| `PERSISTENT_ENFORCE_INTERVAL` | 5,000 | PERSISTENT エンフォース間隔 |
| `PERSISTENT_CLEAN_THRESHOLD` | 60,000 | PERSISTENT → STABLE 条件 |
| `ETW_BOOST_RATE_LIMIT` | 1,000 | ETW ブーストレートリミット (リミット内は明けた時刻に確かめ直す) |
| `SAFETY_NET_INTERVAL` | 10,000 | Safety Net 間隔 |
| `VIOLATION_THRESHOLD` | 3 | PERSISTENT 遷移閾値 |
| `STATS_LOG_INTERVAL` | 60,000 | 統計ログ間隔 |
| `ETW_HEALTH_CHECK_INTERVAL` | 30,000 | ETW ヘルスチェック間隔 |
| `DEGRADED_SCAN_INTERVAL` | 20,000 | 縮退スキャン間隔 |
| `CONFIG_DEBOUNCE_MS` | 2,000 | 設定変更デバウンス |
| `ERROR_LOG_SUPPRESS_MS` | 60,000 | エラーログ抑制ウィンドウ |
| `ETW_STABLE_RATE_LIMIT` | 200 | STABLE ETW レートリミット (リミット内は明けた時刻に確かめ直す) |
| `ECOQOS_CACHE_DURATION` | 100 | EcoQoS マイクロキャッシュ TTL |
| `LIVENESS_CHECK_INTERVAL` | 60,000 | ゾンビプロセス検出間隔 |
| `DIAG_LOG_INTERVAL_MS` | 30,000 (Debug) / 120,000 (Release) | [DIAG] ダンプ間隔 |
| `CALLBACK_LATENCY_WARN_US` | 1,000 | `OnProcessExit` のコールバックがこれ (µs) を超えたら警告のログ |
| `SUPPRESSION_CLEANUP_INTERVAL` | 60,000 | errorLogSuppression_ TTL クリーンアップ間隔 |
| `SUPPRESSION_TTL` | 300,000 | エラーログ抑制エントリの生存時間 (5 分) |
| `MEM_LOG_INTERVAL_SHORT` | 10,000 | [MEM] ログ間隔 (起動後 30 分以内) |
| `MEM_LOG_INTERVAL_LONG` | 60,000 | [MEM] ログ間隔 (起動後 30 分以降) |
| `MEM_LOG_WARMUP_MS` | 1,800,000 | [MEM] ウォームアップ期間 (30 分) |

優先度の低下の確かめ直しと救済 (§5.2):

| 定数名 | 値 | 説明 |
|--------|-----|------|
| `kPriorityRecheckTickMs` (engine_logic.h) | 200 ms | 確かめ直しの 1 回りを始める間隔 |
| `kPriorityRecheckWindowMs` (engine_logic.h) | 1,200 ms | 最後の優先度の低下から確かめ直す時間 |
| `kPriorityRecheckMaxEntries` (engine_logic.h) | 1,024 | 確かめ直しの一覧の上限 (あふれたら期限の最も近いものを捨てる) |
| `kPriorityRecheckMaxEnforcePerTick` (engine_logic.h) | 8 | 1 回りで強制するプロセスの上限 (残りは次の回り) |
| `kPriorityEnforceRetryHoldMs` (engine_logic.h) | 1,000 ms | プロセス単位を外せなかった強制の後、そのプロセスの優先度の低下での強制を控える時間 |
| `kRescueProcessesPerSafetyNet` (engine_core.h) | 8 | Safety Net ごとにスレッド単位の救済をするプロセスの数 |

エンフォースメントキュー制限 (`§9.14-A`):

| 定数名 | 値 | 説明 |
|--------|-----|------|
| `ENFORCEMENT_QUEUE_SOFT_LIMIT` | 4,096 | NON-CRITICAL キュー個別上限 |
| `ENFORCEMENT_QUEUE_HARD_LIMIT` | 8,192 | CRITICAL キュー個別上限 |
| `ENFORCEMENT_QUEUE_TOTAL_LIMIT` | 8,192 | 2キュー合計絶対上限 (`static_assert` でビルド強制) |
| `ENFORCEMENT_CRITICAL_PER_TICK` | 512 | 1 tick CRITICAL 処理上限 (CPU バースト防止。残件は通知し直して次の起床で処理) |
| `MAX_SAFETY_SCAN_PER_TICK` | 64 | SafetyNet ラウンドロビン 1 tick スキャン上限 (§9.14-E) |
| `SAFETY_SCAN_BACKSTOP_MS` | 30,000 | SafetyNet 30 秒バックストップ (ETW silent drop 対応, §9.14-E) |
| `DEFERRED_VERIFY_OVERDUE_MS` | 10,000 | one-shot タイマーの予定の時刻 (`deferredDueTime`) をこれより過ぎても要求が処理されなければ、Safety Net が積み直す。文脈のない AGGRESSIVE は、フェーズの開始からこれを過ぎたら段 1 から予約し直す (§12.6) |
| `PERIODIC_FULL_SCAN_INTERVAL` | 20,000 | NORMAL モード周期 `InitialScan()` 間隔 ms。ETW 状態によらず EcoQoS 検知遅延上限を 20s に保証 (§9.18) |
| `ETW_STALL_CHECK_INTERVAL` | 30,000 | ETW stall 検知チェック間隔 ms (§9.18) |
| `ETW_RESTART_COOLDOWN_MS` | 180,000 | ETW 障害検知 → 再起動の最短間隔 ms。Phase B (障害検知) にのみ適用 (§9.18) |
| `ETW_COLD_DEAD_THRESHOLD_MS` | 240,000 | 起動/再起動後 eventCount=0 が続く cold dead 判定猶予 ms。COOLDOWN+60s の余裕で設計 (§9.18) |
| `ETW_RECOVERY_VERIFY_MS` | 30,000 | 再起動後に eventCount 増加を確認する猶予 ms。超過で retry/DEGRADED 遷移 (§9.18) |
| `ETW_DEGRADED_RETRY_INTERVAL_MS` | 600,000 | `DEGRADED_ETW` 中に ETW の再起動を試みる間隔 ms (前回の試行、または起動から)。アクセス拒否では試みない (§15.3) |
| `ETW_MIN_EVENTS_FOR_CHECK` | 100 | hot stall パス専用の誤検知防止閾値。cold dead パスには不要 (§9.18) |
| `ETW_RECEPTION_THREAD_WINDOW_MS` | 120,000 | 低遅延のセッションで、開始からこの間 ThreadStart が 0 なら以前の設定に戻す ms (控え 2、§15.3) |
| `ETW_RECEPTION_PROCESS_WINDOW_MS` | 600,000 | 低遅延のセッションで、開始からこの間 ProcessStart が 0 なら以前の設定に戻す ms (控え 2。静かな PC でも起きる、§15.3) |
| `ETW_LOST_GROWING_CHECKS` | 2 | 低遅延のセッションで、`RealTimeBuffersLost` がこの回数続けて増えたら以前の設定に戻す (30s ごとの確認。控え 4、§15.3)。`EventsLost` だけの増加は記録だけ |

容量制限定数 (`size_t` 型):

| 定数名 | 値 | 説明 |
|--------|-----|------|
| `SUPPRESSION_MAX_SIZE` | 2,000 | errorLogSuppression_ 緊急キャップ (oldest-first eviction) |
| `POLICY_CACHE_MAX_SIZE` | 1,024 | policyCacheMap_ LRU キャッシュ上限 |

### A.8 ProcessMonitor ヘルスチェック定数 (process_monitor.h, §9.15)

| 定数名 | 値 | 説明 |
|--------|----|------|
| `WARMUP_PERIOD_MS` | 120,000 | セッション開始後のウォームアップ猶予期間 (ms) |
| `STARVATION_MS` | 60,000 | イベント枯渇と判定する無イベント経過時間 (ms) |
| `LOST_EVENT_THRESHOLD` | 10 | チェック間の lost event デルタ閾値 (超過で unhealthy) |
| `TRACE_CHECK_CACHE_MS` | 1,000 | IsTraceSessionAliveLocked() の結果キャッシュ期間 (ms) |
| `PROPERTIES_BUFFER_SIZE` | `sizeof(EVENT_TRACE_PROPERTIES)` + 256 文字 × 2 | `StartTraceW` などに渡すセッションのプロパティの領域 (セッション名とログファイル名の分) |

セッションの設定 (`kLowLatencySettings`・`kLegacySettings`) の値は §7.1。

### A.9 レジストリ定数 (registry_manager.h)

| 定数名 | 値 |
|--------|----|
| `REG_POWER_THROTTLING_PATH` | `SYSTEM\CurrentControlSet\Control\Power\PowerThrottling` |
| `REG_IFEO_PATH` | `SOFTWARE\Microsoft\Windows NT\CurrentVersion\Image File Execution Options` |
| `IFEO_CPU_PRIORITY_HIGH` | 3 |
| `POWER_THROTTLING_OFF_VALUE` | 1 (UnLeaf が PowerThrottling に書く値。§C.1) |
| `IFEO_MAX_KEY_NAME_CHARS` | 255 (レジストリのキー名の上限) |
| `MANIFEST_MAX_BYTES` | 4 MiB (マニフェストの読み書きの上限) |
| `IFEO_CREATED_PERF_OPTIONS` / `IFEO_CREATED_PARENT` | 0x1 / 0x2 (UnLeaf が作った IFEO のキーの記録。`PerfOptions` / `<exe名>`。§C.2) |
| `POLICY_MANIFEST_FILENAME` | `L"UnLeaf_policies.ini"` |

### A.10 enum 値

#### ProcessPhase (engine_core.h)

| 値 | 意味 |
|----|------|
| `AGGRESSIVE` | 起動時: One-shot SET + 遅延検証 (約 5s。違反の後は 3s) |
| `STABLE` | 定常状態: イベント駆動のみ |
| `PERSISTENT` | 頑固 EcoQoS: 5s 間隔 SET |

#### EnforcementRequestType (engine_core.h)

| 値 | 意味 |
|----|------|
| `ETW_PROCESS_START` | ETW でプロセス起動検知 |
| `ETW_THREAD_START` | ETW でスレッド生成検知 |
| `DEFERRED_VERIFICATION` | タイマーベース遅延検証 (段 1 から)。段 0 はレートリミット内のスレッドのイベントの確かめ直し |
| `PERSISTENT_ENFORCE` | PERSISTENT 周期エンフォース |
| `SAFETY_NET` | 保険チェック |
| `ETW_PRIORITY_CHANGE` | ETW でスレッドの優先度の低下を検知 (NON-CRITICAL。PID とスレッド ID。§5.2) |

#### WaitIndex (engine_core.h)

| 値 | インデックス | 意味 |
|----|-------------|------|
| `WAIT_STOP` | 0 | サービス停止シグナル |
| `WAIT_CONFIG_CHANGE` | 1 | 設定変更通知 |
| `WAIT_SAFETY_NET` | 2 | Safety Net タイマー |
| `WAIT_ENFORCEMENT_REQUEST` | 3 | キューイベント |
| `WAIT_PROCESS_EXIT` | 4 | プロセス終了通知 |
| `WAIT_COUNT` | 5 | ハンドル総数 |

#### OperationMode (engine_core.h)

| 値 | 意味 |
|----|------|
| `NORMAL` | ETW + Safety Net (フル機能) |
| `DEGRADED_ETW` | プロセスの一覧のフォールバックスキャン |

#### LogLevel (types.h)

| 値 | 数値 | 意味 |
|----|------|------|
| `LOG_ERROR` | 0 | 常に出力 |
| `LOG_ALERT` | 1 | 警告以上 |
| `LOG_INFO` | 2 | 通常 (デフォルト) |
| `LOG_DEBUG` | 3 | 開発用 |

#### IPCCommand (types.h)

| 値 | 数値 | 権限 |
|----|------|------|
| `CMD_ADD_TARGET` | 1 | ADMIN |
| `CMD_REMOVE_TARGET` | 2 | ADMIN |
| `CMD_GET_STATUS` | 3 | PUBLIC |
| `CMD_STOP_SERVICE` | 4 | SYSTEM_ONLY |
| `CMD_GET_CONFIG` | 5 | PUBLIC |
| `CMD_SET_INTERVAL` | 6 | ADMIN |
| `CMD_GET_LOGS` | 7 | PUBLIC |
| `CMD_GET_STATS` | 8 | PUBLIC |
| `CMD_HEALTH_CHECK` | 9 | PUBLIC |
| (予約) | 10 | 旧 `CMD_SET_LOG_ENABLED`。削除した (番号は使い回さない)。届いたら未知のコマンド (SYSTEM_ONLY) |

#### IPCResponse (types.h)

| 値 | 数値 |
|----|------|
| `RESP_SUCCESS` | 0 |
| `RESP_ERROR_GENERAL` | 1 |
| `RESP_ERROR_NOT_FOUND` | 2 |
| `RESP_ERROR_ACCESS_DENIED` | 3 |
| `RESP_ERROR_INVALID_INPUT` | 4 |
| `RESP_STATUS_UPDATE` | 10 |
| `RESP_LOG_STREAM` | 11 |

#### CommandPermission (security.h)

| 値 | 意味 |
|----|------|
| `PUBLIC` | 接続済みクライアントは全員アクセス可 |
| `ADMIN` | Administrators グループ必須 |
| `SYSTEM_ONLY` | SYSTEM または昇格済み Administrator |

#### AuthResult (security.h)

| 値 | 意味 |
|----|------|
| `AUTHORIZED` | 認可済み |
| `UNAUTHORIZED` | 権限不足 |
| `ERROR_IMPERSONATION` | 偽装失敗 |
| `ERROR_TOKEN` | トークン取得失敗 |

---

## B. IPC コマンド一覧

| コマンド | ID | 権限 | リクエストデータ | レスポンスデータ |
|---------|-----|------|----------------|---------------|
| ADD_TARGET | 1 | ADMIN | UTF-8 プロセス名 | `{"success": true}` |
| REMOVE_TARGET | 2 | ADMIN | UTF-8 プロセス名 | `{"success": true}` |
| GET_STATUS | 3 | PUBLIC | なし | `{"running": true, "version": "<VERSION>"}` (`VERSION` 定数の値。以前は `"1.00"` 固定) |
| STOP_SERVICE | 4 | SYSTEM_ONLY | なし | `{"result": "stopping"}` |
| GET_CONFIG | 5 | PUBLIC | なし | (ハンドラ依存) |
| SET_INTERVAL | 6 | ADMIN | uint32_t (4 bytes) | (ハンドラ依存) |
| GET_LOGS | 7 | PUBLIC | LogRequest (8 bytes) | LogResponseHeader + data |
| GET_STATS | 8 | PUBLIC | なし | uint32_t (追跡プロセス数) |
| HEALTH_CHECK | 9 | PUBLIC | なし | JSON (詳細ヘルス情報) |
| (予約) | 10 | — | — | 旧 SET_LOG_ENABLED。削除した。未知のコマンドとして扱う |

### ログ取得プロトコル

```
リクエスト:
  LogRequest { uint64_t offset }  // クライアントの現在読み取り位置

レスポンス:
  LogResponseHeader {
    uint64_t newOffset;    // 次回の開始位置
    uint32_t dataLength;   // 後続ログデータ長
  }
  + [dataLength バイトのログデータ]
```

- ログローテーション検知: `clientOffset > currentSize` → offset をリセット
- 差分読み取り: 毎回 `UNLEAF_MAX_LOG_READ_SIZE` (8KB) まで返却
- ファイル共有: `FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE` で Logger ローテーション (MoveFileExW) を妨げない

### HEALTH_CHECK レスポンス構造

```json
{
  "schema_version": 1,
  "status": "healthy|degraded|unhealthy",
  "uptime_seconds": 3600,
  "engine": {
    "running": true,
    "mode": "NORMAL",
    "active_processes": [
      {"pid": 1234, "name": "chrome.exe", "phase": "STABLE", "violations": 0, "is_child": false}
    ],
    "total_violations": 12,
    "phases": { "aggressive": 1, "stable": 3, "persistent": 1 }
  },
  "etw": { "healthy": true, "event_count": 45000 },
  "wakeups": {
    "config_change": 2, "safety_net": 360,
    "enforcement_request": 150, "process_exit": 10
  },
  "enforcement": {
    "persistent_applied": 5, "persistent_skipped": 200,
    "total": 500, "success": 495, "fail": 5,
    "avg_latency_us": 120, "max_latency_us": 5000,
    "etw_thread_deduped": 42,
    "last_enforce_time_ms": 1740000000000
  },
  "errors": { "access_denied": 0, "invalid_parameter": 3, "shutdown_warnings": 0 },
  "config": { "changes_detected": 2, "reloads": 1 },
  "ipc": { "healthy": true }
}
```

---

## C. レジストリキー一覧

### C.1 PowerThrottling (EcoQoS 永続除外)

| 項目 | 値 |
|------|-----|
| ルート | `HKEY_LOCAL_MACHINE` |
| パス | `SYSTEM\CurrentControlSet\Control\Power\PowerThrottling` |
| 値名 | exe のフルパス (例: `C:\Program Files\App\app.exe`) |
| 値型 | `REG_DWORD` |
| 値 | `1` |
| 作成 | `ApplyPolicy()` (先行記録のあとに書く。元の値を記録する) |
| 削除 | 解除 (§10.7)。現在の値が `1` のときだけ、元の値を書き戻すか、値を削除する。PowerThrottling のキーは消さない |

### C.2 IFEO PerfOptions (プロセス優先度)

| 項目 | 値 |
|------|-----|
| ルート | `HKEY_LOCAL_MACHINE` |
| パス | `SOFTWARE\Microsoft\Windows NT\CurrentVersion\Image File Execution Options\<exe名>\PerfOptions` |
| 値名 | `CpuPriorityClass` |
| 値型 | `REG_DWORD` |
| 値 | `3` (HIGH) |
| 作成 | `ApplyPolicy()` / `ApplyIFEOOnly()` (先行記録のあとに書く。元の値と、作ったキーを記録する) |
| 削除 | 解除 (§10.7)。現在の値が `3` のときだけ、元の値を書き戻すか、値を削除する |

解除で消すのは `CpuPriorityClass` の値だけである。`PerfOptions` と親の `<exe名>` のキーは、UnLeaf が作ったと記録したもので、値もサブキーもないときだけ消す (`PerfOptions` → 親キーの順)。他のツールが書いた値 (`Debugger`、`MitigationOptions`、`PerfOptions` の `IoPriority` など) やキーは、消さない。

---

## D. クリティカルプロセス保護リスト

以下の 18 プロセスは、ターゲットとしての登録が禁止されている。`IsCriticalProcess()` で照合する。

| # | プロセス名 | 役割 |
|---|-----------|------|
| 1 | `ntoskrnl.exe` | Windows カーネル |
| 2 | `smss.exe` | Session Manager |
| 3 | `csrss.exe` | Client/Server Runtime |
| 4 | `wininit.exe` | Windows 初期化 |
| 5 | `services.exe` | Service Control Manager |
| 6 | `lsass.exe` | Local Security Authority |
| 7 | `winlogon.exe` | ログオンプロセス |
| 8 | `svchost.exe` | 汎用サービスホスト |
| 9 | `explorer.exe` | Windows シェル |
| 10 | `dwm.exe` | Desktop Window Manager |
| 11 | `ctfmon.exe` | テキスト入力サービス |
| 12 | `unleaf_service.exe` | UnLeaf サービス (自身) |
| 13 | `unleaf_manager.exe` | UnLeaf マネージャー (自身) |
| 14 | `fontdrvhost.exe` | フォントドライバホスト |
| 15 | `audiodg.exe` | オーディオデバイスグラフ |
| 16 | `conhost.exe` | コンソールホスト |
| 17 | `securityhealthservice.exe` | Windows セキュリティ |
| 18 | `msmpeng.exe` | Windows Defender |

照合は `FoldCase()` で畳んだ名前で行う (§17.3)。

---

## E. 将来予定 (v2.0.0 より後)

以下は現バージョンには含まれない将来の改善予定項目。

| 項目 | 優先度 | 内容 |
|------|--------|------|
| engine_core コールバック層テスト | 中 | `DeferredVerifyTimerCallback` / `PersistentEnforceTimerCallback` 等のユニットテスト追加 |
| WDAC ポリシー対応 | 中 | テストバイナリの署名要件対応 |

---

## F. 変更履歴 (Changelog)

### v2.0.0 (2026-12-09)

**関数の名前から設計の世代の番号を外した (2026-12-12、動作は変わらない。公開中の v2.0.0 の ZIP には含まない)**

- 5 層の解除の関数の名前の末尾にあった「V6」を外し、`PulseEnforce()` にした。この番号は製品の版ではなく、公開前の開発中の設計の世代の番号で、改修のたびに上げると書き換えばかりが増えるため、番号を外した (§6)
- 同じ名前と引数だった旧 `PulseEnforce()` (呼び出し元 0 件のデッドコード、旧 §6.1.1) を削除した
- `RegistryPolicyManager` の見出しとコードのコメントにあった同じ世代の番号も外した (§10)

**設計書をコードと読み合わせた (2026-12-16。動作の変更なし。`/docs-sync-all`)**

- §2.2 のコンポーネントの表に、`ProcessLister` (`process_list`)・`thread_throttle`・`process_throttle`・`win_string_utils`・Service のエントリーポイント (`main.cpp`・`service_main`)・`perf_trace` を足した
- 付録 A に、表から漏れていた定数 `CALLBACK_LATENCY_WARN_US`・`PROPERTIES_BUFFER_SIZE`・`POWER_THROTTLING_OFF_VALUE`・`IFEO_MAX_KEY_NAME_CHARS`・`MANIFEST_MAX_BYTES`・`IFEO_CREATED_PERF_OPTIONS`・`IFEO_CREATED_PARENT` を足した

**設計書をコードと読み合わせた (2026-12-12。動作の変更なし)**

- 古くなっていた記述を直した。ログのガードは `RotationMutexGuard` (`rotating_` のフラグはない)、`pendingRemovalPids_` の表に混ざっていた `RegistryPolicyManager` の lock-free の保留キューを別に書いた、制御ループの待ち時間 (確かめ直しがあるときだけ有限)、Safety Net のレジストリの確認と取りこぼしの走査、周期の全スキャン、追い出しの規則 (挿入のたび、最大 16 件)、INI の `[Manager]` セクション、`ReopenProcessHandle` は呼び出し元がないこと、`engine_logic` の関数の一覧の欠け、ロックの一覧の `policySetCs_`、ETW の検知の遅れの記述 (約 1ms → 中央値 約 20〜30ms)

**フォルダーの権限の読み取りと、判定の共用 (Engine・Manager)**

- `file_utils::ReadFileSecurityOf` はフォルダーも読む (`FILE_FLAG_BACKUP_SEMANTICS`)。開いているハンドルから読む `ReadFileSecurityOfHandle` を加えた (§9.6.5)
- マニフェストを使うか拒むかの判定を `manifest::RefusalReason()` に移した。`LoadManifest()` の動きと理由の文面は変わらない (§10.4)
- パスで指定した INI の対象だけを読む `UnLeafConfig::ReadTargetsOf()` を加えた。Service の動きは変わらない (§9.6.3)

**Manager も軽いプロセスの一覧を使う (Manager)**

- `process_list.h` に `SystemBasicProcessQuery()` を足した (Service の `ListProcesses()` が使っていた ntdll の問い合わせを、Manager の `ProcessLister` にも渡せるように)。Service の動きは変わらない。Manager は対象の実行中の数 (見えている間、5 秒ごと) と追加欄の候補を、Toolhelp の一覧の代わりにこれで取る (§「プロセスの一覧の取得」)

**IPC のパイプの扱いを強化 (Engine・IPC)**

- **インスタンスの作り方**: このプロセスがインスタンスを 1 つも持っていないときは、`FILE_FLAG_FIRST_PIPE_INSTANCE` を付けて作る。拒否されたら (ほかのプロセスが同じ名前を持っている) ALERT を出して後退でやり直し、フラグなしでは作らない。処理したインスタンスを閉じる前に作り置きが無ければ、もう一度作る (§8.1、§8.3)
- **待ちの打ち切り**: 接続・読み込み・書き込みの待ちを `pipe_io` にまとめた。期限切れと停止では I/O を取り消し、その完了を待ってからイベントを閉じて戻る。応答の書き込みを `OVERLAPPED` 付きにし、5 秒の期限と停止での打ち切りを付けた。`FlushFileBuffers` は使わない。作成の失敗の後退は停止のイベントの待ちにした (§8.3)
- **トークンの開き方**: 認可でスレッドのトークンを Service の資格で開く (`OpenAsSelf = TRUE`)。Manager は識別の水準でつなぐ (§8.1、§8.2)
- コマンドの番号 (10 を除く) と形式、応答の形式、DACL、権限の区分、1 つのスレッドで 1 件ずつの処理は変えていない

**続けて送る要求の 2 件目が失敗しないようにする (Engine・IPC)**

- IPC のサーバーは、接続を受けたら、その要求を処理する前に次の待ち受けのインスタンスを作る。以前は処理の後に閉じてから次を作っていたため、Manager が続けて送る 2 件目 (`CMD_HEALTH_CHECK`) の接続がその間に当たって失敗し、状態の帯が「状態を確認できません」になることが多かった。インスタンスは、接続待ちの間は 1 つ、要求の処理中だけ最大 2 つ。コマンドと応答の形式、DACL、権限の区分は変えていない (§8.1、§8.3)

**Service が使う設定ファイルの信頼と、Manager の保存の確認 (Engine・Manager)**

- **設定ファイルの信頼**: Service は、Service のプログラムを書き換えられない人にも書ける `UnLeaf.ini` を使わない (起動しない・前の設定を保つ。ERROR のログ)。そのような INI と旧 `UnLeaf.json` の内容を、Service も Manager も書き直さない。INI を置き換える前に、新しいファイルも同じ判定を通し、所有者を Administrators にする (`file_utils::NoWeakerThanProgram`、`AtomicWriteGuard`、`TrustCheck`) (§9.6.5)
- **旧形式のマニフェスト**: 実行ファイルとの比較を同じ判定にした。実行ファイルの拒否の ACE、追記・削除だけの権利、OWNER RIGHTS、整合性ラベルを考える (§10.4)
- **設定の変更の監視**: フォルダーの監視に権限の変更 (`FILE_NOTIFY_CHANGE_SECURITY`) を加えた。使わなかった INI の権限を直せば、Service が読み直す (§9.2)
- **保存の直前の確認**: Manager の全体の保存は、今のファイルが最後に読んだか書いた内容と違えば保存せず、読み直させる (`lastContentHash_`)。更新時刻が同じまま変わった場合も含む (§9.6.3)
- `UnLeafConfig::Initialize(baseDir, TrustCheck)`、`WriteFileAtomically` の `guard` と `AtomicWriteResult::Rejected`、`ReadFileSecurityOf`、`TrustedAdminSids` を加えた

**走査の起点に追跡中のプロセスを加える・届かなかった遅延検証の要求を回収する (Engine)**

- **追跡中の起点**: 20 秒の全スキャン (`InitialScan`) は、設定のルートに加えて、設定のルートから届かない最上位の追跡中のプロセスからも子孫を辿る (`engine_logic::SelectTrackedScanRoots`・`PlanScanDescendants`)。対象のランチャーが終了した後、追跡中の子が起動した孫の ETW の通知を落としても、次の全スキャンで、その子の系譜を引き継いで追跡する (§12.10)。§9.4 の残る制限を書き直した
- **遅延検証の要求の回収**: 一度だけ動く遅延検証のタイマーの要求が CRITICAL のキューの上限で捨てられると、以前は AGGRESSIVE のまま次の段に進まなかった。予定の時刻 (`TrackedProcess::deferredDueTime`) を 10 秒 (`DEFERRED_VERIFY_OVERDUE_MS`) 過ぎても処理されなければ、Safety Net が同じ段・同じ番号の要求を積み直す。タイマーを作れなかった AGGRESSIVE は段 1 から予約し直す (`engine_logic::DecideDeferredRecovery`。INFO `[SAFETY] Deferred verification requests that never came, ...`、`[DIAG]` の `deferredRequeued`) (§12.6)
- **遅延検証の 1 段の判断を純粋関数に**: `engine_logic::StepAggressiveVerification` (挙動は以前と同じ) (§5.2)

**走査で、再利用された PID を親と見なさない (Engine)**

- プロセスの一覧の親 PID は、元の親が終了して PID が別のプロセスに使われても変わらないため、走査が、残った無関係な子を新しい持ち主の子として追跡することがあった (新しい持ち主が対象の場合)。一覧に生成順の値を持たせ、親の方が後に生まれているリンクを外す (§12.10)
- Toolhelp の一覧 (Windows 10 など) では、一覧のたびに各プロセスの生成時刻を読む (約 0.8 ms)

**付けられた EcoQoS をすぐ外す (Engine)**

- **優先度の低下で確かめる**: EcoQoS を付けるアプリは、同時にスレッドの優先度を下げる (実測)。ETW のキーワードに CPU_PRIORITY (`0x80`) を加え (低遅延の設定は `0xB0`)、追跡中のプロセスのスレッドの優先度が下がったら、フェーズによらず、レートリミットなしでプロセス単位の EcoQoS を確かめる。ON なら、フェーズに応じて強制する (STABLE は違反、AGGRESSIVE は遅延検証での違反、PERSISTENT は周期の確認と同じ扱い)。これまでは、次のスレッドの生成、遅延検証、5 秒の周期、Safety Net の 10 秒まで、付けられたことに気づかなかった (§3.4, §5.2, §7.1, §7.2, §12.7)
- **スレッド単位の EcoQoS も外す**: プロセス単位が OFF なら、優先度を下げたスレッドを読み、EcoQoS が ON のときだけ外す。優先度は変えない (アプリが下げた優先度は戻さない)。OS 任せのスレッド (ControlMask 0) には書かない。スレッドの状態を読めない環境では、強制のときのスレッドの処理だけにする (§6.2.2)
- **確かめ直し**: EcoQoS は優先度の少し後に付くことがあるので、優先度を下げたスレッドとそのプロセスを、200ms ごとに 1.2 秒、両方の単位で確かめ直す。制御ループの待ち時間で回し、タイマーやスレッドは増やさない (§5.2, §12.3)
- **Safety Net での救済**: 優先度の低下のイベントがないときのために、Safety Net ごとに追跡中のプロセスを 8 つずつ選び、全スレッドのスレッド単位の EcoQoS を外す (§12.6)
- **重複の除去を純粋関数に**: NON-CRITICAL の要求の重複の除去を `engine_logic::DedupNonCritical` に移し、優先度の低下は (PID, スレッド ID) ごとにまとめる (§4.3.1)
- **外せなかったときの保留**: 強制でプロセス単位の EcoQoS を外せなかったプロセスは、優先度の低下での強制を 1 秒控える (そのスレッドの確認とフェーズのほかの確認は続く。どの経路でも外せたら保留を解く) (§5.2)
- **ログ**: 60 秒ごとの `Stats: prio(...)`、`[DIAG]` の `prioEv`・`prioLow`、スレッドの状態を読めない環境の INFO `[THREAD_QOS] ...` (§5.2, §12.9)
- **制限**: 追跡していないプロセスは対象外。優先度の低下を伴わない EcoQoS は、プロセス単位ならこれまでどおりほかの確認 (STABLE では Safety Net の最大約 10 秒) で外す。スレッド単位なら Safety Net の救済で外す。救済は追跡中のプロセスを 10 秒ごとに 8 つずつ見るので、プロセスの数 N に応じて一巡に約 ceil(N/8)×10 秒かかり、外せるのはスレッドを読み書きできるときだけ (スレッドの状態を読めない環境では救済しない)。タスク マネージャーの表示の更新 (1 秒ごと) の間に一瞬見えることはある

**測定用のトレース (Engine、開発用)**

- **`UNLEAF_PERF_TRACE` (CMake、既定 OFF)**: 新しいプロセスの処理の各段、強制、遅延検証、スキャン、60 秒ごとの CPU 時間と ETW の配信の遅れを、`[PERF]` の INFO 行に書く。OFF (配布するビルド) では何も変わらない (§11.7)

**設定した対象だけにレジストリの設定を書く (Engine)**

- **対象の子プロセスの名前とパスに書いていた不具合の修正 (v1.1.0 から)**: 対象の子プロセスなど、設定した対象でない名前とパスにも、IFEO の `CpuPriorityClass=3` と PowerThrottling の除外を書いていた。IFEO は exe 名ごとなので、子として起動したことのある名前 (ビルドツール、シェル、アップデーターなど) は、どこから起動しても HIGH になっていた。書くのを、名前だけの対象と、パス指定の対象の登録パス・その実体のパス (`ReconcileWithConfig` が残す記録と同じ) に限った。名前の違うファイルへのリンクを登録した場合、その実体のパスと名前には書かない (設定にない名前の IFEO を作らない)。子の追跡と強制 (EcoQoS の解除、HIGH、遅延検証) は変わらない。パス指定の対象とファイル名だけが一致する、別の場所のプロセスにも書かない (追跡と強制は今までどおり)。追跡中の子の名前やパスを対象に加えたときは、設定の読み込みのときに、そのプロセスの設定を書く (§9.3, §10.2, §10.5, §12.4, §12.6)
- **すでに書かれた値**: 新しい形式のマニフェストの記録は、停止・登録解除・設定の読み込みで、記録した元の値に戻る (他のツールの値やキーは残る)。旧形式 (v1.1.9 以前) の記録は、登録解除で、値が 3 なら消す (キーは残す。§10.4 の既存の動き)
- **制限**: 実体のパスは、設定の読み込みと Service の起動のときにだけ解決する。リンクで登録したパス指定の対象のリンク先が稼働中に変わったときは、新しい実体のパスの PowerThrottling は、次の設定の読み込みか Service の再起動で書く。実体のファイルの名前が登録パスと違うリンクの実体のパスには、書かない (その実体を子として追跡した場合も、プロセス単位の強制だけ) (§10.5)

**ETW の開始・停止の後始末 (Engine)**

- **ETW の開始・停止の後始末**: コンシューマーが自分で終わったあと (`OpenTraceW` の失敗、`ProcessTrace` が返った場合) に ETW を再起動すると、`std::terminate` でサービスが終了していた。`Start()` と `Stop()` を直列化し、残っているもの (コンシューマーのスレッド、トレースハンドル、セッション) の有無で後始末するようにした。エンジンの停止と ETW の再起動が重なっても、停止の最後に必ずコンシューマーとセッションを回収する。セッション名の接頭辞をコンストラクターで渡せるようにした (ユニットテスト用。サービスは変わらない) (§7.5, §12.8)

**周期スキャンの子孫の探索を軽く (Engine)**

- **親 → 子の索引**: 20 秒ごとの全スキャン (`InitialScan`) で、子孫を 1 段たどるたびに全プロセスを見直していた。最初のルートのときに親 → 子の索引を一度だけ作り、それをたどるようにした (`engine_logic::BuildChildIndex`・`CollectDescendantPids`)。収集する子孫と順序は変わらない。探索は再帰でなく反復にした (§12.10)

**子を起動してすぐ終了する親の、子の取りこぼし (Engine)**

- 対象のプロセスが子を起動して数 ms で終了すると (ランチャー型)、終了の処理で親を削除した後に子の ETW の起動のイベントが届き (p50 で 18〜28 ms 遅れる)、子を追跡しなかった。対象でない子はどの走査も拾わないので、以後 EcoQoS が外れなかった (実機で、何も続けずに終了するルートの子 20 個中 12〜15 個)。
- 終了で削除した追跡中のプロセスを、ハンドルと系譜とともに 3 秒の間「終了した親」として残し (`engine_logic::ExitedParents`、最大 256 件)、その間に届いた子を、追跡中の親の子と同じに扱う。削除と同じ `trackedCs_` の保持の中で残すので、子のコールバックが親を見失うことはない。ハンドルを持つ間、その PID は別のプロセスに使われない。動いたまま上限で追い出したプロセスは残さない。照合の集合が変わる読み込みでは、系譜が今の対象に当たらない記録を消す。期限切れは既存の定期処理で外し、待機中の起床は増やさない。DEBUG のログ `[TRACK] Child of exited parent:` を足した (§4.3.1, §4.3.2, §9.4, §12.7)。

**設定の読み込みと親の終了が重なったときの子の取りこぼし (Engine)**

- 設定の読み込みは、INI の更新時刻が変わるたびに (ログの設定や Manager のウィンドウの位置の保存だけでも) 対象の世代を進め、削除した親の記録を消していた。そのため、子の起動の要求の処理の前に親の終了と読み込みが重なると (ms の間)、子を追跡しなかった。照合の集合 (`engine_logic::TargetMatchSets`) を読み込みの前後で比べ、変わったときだけ世代を進め記録を消す。DEBUG の `[CONFIG] Reloaded:` に、変わらなかったときは ` (targets unchanged)` を付ける。追跡の判定し直し (`CleanupRemovedTargets()`) とスキャンは今までどおり毎回行う (§4.3.1, §9.3)。
- コールバックは世代を、追跡中の親とは別に先に読んでいたため、間に読み込みが入ると、追跡中の親を古い世代で持ち、子を追跡しないことがあった。追跡中の親と世代を `trackedCs_` の下で組で読み、世代は追跡の解除の後に `trackedCs_` の下で進める (§4.3.1, §12.7, §14.1)。
- 残る制限 (照合の集合が変わる読み込みと親の終了が重なったとき) は §4.3.1。

**設定の読み込みで、対象のままのプロセスの追跡が外れる (Engine)**

- 設定の読み込みのたびに (Manager のウィンドウの位置の保存だけでも)、`CleanupRemovedTargets()` が追跡を判定し直し、親が終了した子と、ファイル名の救済で追跡したルートを外していた。親が終了した子はどの走査も拾い直さないので、以後 EcoQoS が外れなかった。ファイル名の救済のルートは、30 秒の控えの走査が届くまで外れなかった (実測。外から付けた EcoQoS が、読み込みの前は 1.7 秒・8 秒で外れ、後は観測した 15 秒の間、付いたまま)。パスの対象があると、名前の対象のルートも毎回外れて追跡し直していた。
- 各追跡中プロセスに、追跡した理由 (自身と追跡の時点の祖先の名前とパス。系譜) を登録のときに持たせ、読み込みでは系譜か本人の今の姿が今の対象に当たれば残す。対象を変えない読み込みでは何も外れない。対象を外すと、その系統の子孫は親が先に終了していても同じ回に外れる (以前は次の読み込みまで残った) (§9.4)。
- 全スキャンは、ルートを集めて子孫を辿り、系譜を求めてから登録する (順序やルートの登録の失敗に依らない)。追跡中のパスの対象のルートからも子孫を辿る (§12.10)。ETW の子の系譜は、子とした根拠と同じ条件で選ぶ (§4.3.1, §12.7)。
- 残る制限は §9.4。

**長さ 257〜260 文字の実体のパスの解決 (Engine)**

- `ResolveFinalPath()` と `ResolveProcessPath()` は、`GetFinalPathNameByHandleW` の戻り値を `\\?\` の 4 文字を含んだまま `MAX_PATH` と比べていたため、通常の表記で 257 文字以上の最終パスを解決できなかった。リンクで登録した対象の実体のパスが 257〜260 文字だと、設定の読み込みで実体のパスが求まらず、次のようになっていた: 実体のファイル名が登録パスと同じなら、実体のパスの PowerThrottling の記録が書かれなかった (追跡は、プロセスが報告するパスを取得できる 257〜259 文字ならファイル名の救済で行われていた)。ファイル名が違う実体を単独で起動すると、追跡されなかった (プロセスが報告するパスが 257〜259 文字の場合)。戻り値はバッファに収まったかで判定し、長さの上限は接頭辞を除いたパスに当てる (§10.5)。`ResolveProcessPath()` は最終パスの解決に `ResolveFinalPath()` を使う。
- 変わらない上限: プロセスが報告するパスそのもの (`QueryFullProcessImageNameW`) は 259 文字までしか取得しない。プロセスが報告するパスが 260 文字以上のときは、パスもファイル名の救済も使えず、今までどおりパスでは照合されない (§10.5)。

**スキャンのプロセスの一覧を軽く (Engine)**

- **軽い一覧に替える**: 定期スキャン (20 秒ごとの全スキャン、Safety Net の 30 秒の控え、縮退時のスキャン、ETW の停止の判定) のプロセスの一覧を、`CreateToolhelp32Snapshot` から `NtQuerySystemInformation(SystemBasicProcessInformation)` に替えた。スレッドの情報を集めないので、1 回 約 5〜11 ms が 約 0.1〜0.5 ms になる (待機時の Service の CPU の約 4 割が、この一覧の取得だった)。スキャンの頻度・対象・判断は変えない
- **使えない Windows**: Windows 10 と、Windows 11 の 26100.4770 より前では使えないので、同じ呼び出しの中で今までの Toolhelp で取り直す。使えないことはその Service の実行中だけ覚え (INI には書かない)、起動のたびに 1 回試す。内容が配置に合わないときも Toolhelp に戻る。どちらの一覧かを INFO `[SCAN] Process list: ...` で 1 回出す。その回だけ戻ったときは DEBUG (§12.10)

**名前の違うリンク先を単独で起動したときの追跡 (Engine)**

- パスで指定した対象を、名前の違うファイルへのリンク (例: `current\tool.exe` → `v2\tool-2.0.exe`) で登録した場合、実体を追跡していない親から単独で起動すると追跡されなかった (照合に登録パスとその名前しかなく、プロセスは実体のパスを報告するため)。照合の集合に実体のパスを加え (`engine_logic::BuildPathMatchSets`)、スキャンの絞り込みに実体の名前を加えた。実体の名前はファイル名の控えには使わない (同じ名前の別の場所のプロセスは追跡しない)。レジストリの規則は変わらない (実体のパスとその名前には書かない)。
- 実体のパスは、今までどおり `ApplyProactivePolicies()` (RUNNING の後) でだけ解決し、その結果を照合にも使う。`RefreshTargetSet()` (RUNNING の前) はファイルを開かない。ログの path targets の数は、登録した数 (`pathTargetCount_`) (§10.5)。

**512 件を超えた CRITICAL の要求の残り (Engine)**

- 1 回の処理で取り出す CRITICAL の要求は 512 件まで。残りがあっても通知し直さなかったため、残りは次の別の起床 (Safety Net の 10 秒など) まで処理されなかった。残りがあれば `ProcessEnforcementQueue()` が通知し直す (`engine_logic::TakeCriticalBatch`・`RunCriticalTick`)。空になれば通知しないので、待機時の起床は増えない。
- 強制の要求が続く間は、番号の大きいプロセス終了の通知が選ばれなかった。強制の要求で起きた回に、プロセス終了の通知も 0 待ちで確かめて処理する (§4.2, §4.3.1)。この 0 待ちは起床として数えない。
- 同じ回に親の終了を処理しても、親の削除の前に受け付けた子の起動の要求は子として追跡する (コールバックで親が追跡中だった結果を要求に持たせ、削除の前に受け付けた要求は `engine_logic::RemovedParents` で見分ける)。そうしないと、追跡中の親が子を起動してすぐ終了したとき、受け付け済みの子が追跡されなくなる。設定の読み込みで外した親の子は、新しい設定で判断する (対象の世代 `targetGeneration_`) (§4.3.1, §12.7)。

**追跡の前に起動した子の取りこぼし (Engine)**

- **処理待ちの親の子も入れる**: 親の起動の要求がまだキューにある間に親が子を起動すると、コールバックの時点では親が追跡中でないため、子の要求をキューに入れず、周期スキャン (20 秒) まで EcoQoS が外れなかった (v1.1.4 で起動の処理をキューに移してから。実機で、ルートの子 20 個中 4 個、追跡を始めたばかりの子の孫 16 個中 8 個、3〜19 秒)。キューに入れてまだ処理を終えていない起動の要求を `pendingStarts_` に記録し、親がそこにあれば子の要求も入れる。子かどうかは今までどおり処理の時点で決める。判断は `engine_logic::DecideProcessStart`。DEBUG のログ `[TRACK] Early child:` (以前なら取りこぼした子を ETW で追跡した) と `[SCAN] Picked up:` (スキャンが新しく追跡した) を足した (§3, §4.3.1, §12.7, §12.10, §13.5, §14.1)

**Job Object の廃止 (Engine)**

- **Job Object の仕組みを削除**: ルートの対象を Job に入れ、5 秒ごとに Job の中の新しい子を探していた。しかし、対象のハンドル (0x1200) には割り当てに要る `PROCESS_SET_QUOTA`・`PROCESS_TERMINATE` がなく、割り当ては毎回 `ERROR_ACCESS_DENIED` で失敗していた (作った Job はすぐ閉じる。保持された Job は 0)。`SILENT_BREAKAWAY_OK` のため、入れたとしても子は Job の外で作られる。子はこれまでどおり ETW の親 PID と周期スキャンで追跡する。動作は変わらず、新しいルートの対象ごとの無駄な呼び出しと、`jobCs_` (ロックの順序 `jobCs_ → trackedCs_`) がなくなる。停止は 8 ステップになり、DEBUG の Stats から jobs の数を除いた (§12.8, §14.3, §16)

**レジストリポリシーの所有の記録 (Engine / 共通)**

- **解除が他の設定を巻き込まない**: IFEO の解除は、`PerfOptions` キーを丸ごと消し、続けて親の `<exe名>` キーも (他のツールが書いた `Debugger` などごと) 消していた。今は、UnLeaf が書いた `CpuPriorityClass` (現在の値が UnLeaf の値のときだけ) の値を戻すか消すだけにした。キーは、UnLeaf が作ったと記録したものだけを、空のときに消す (§10.7)。
- **元の値を記録して戻す**: 書く前の値を記録し、解除のときに書き戻す。以前は、既存の `CpuPriorityClass` や PowerThrottling の値を記録せずに上書きしていた (§10.3)。
- **先行記録**: レジストリを変える前に、マニフェストに記録して永続化する。記録できなければレジストリに触れない。IFEO と PT の片方だけ書けた場合も、書けた側は記録に残り、解除の対象から漏れない (§10.3)。
- **解除の成否を確かめる**: 解除に失敗したものは、メモリにもマニフェストにも残して、やり直す。解除を `RegFlushKey()` で永続化してから、記録を消す。停止時や登録解除のときに、解除の成否によらずマニフェストを削除することはなくなった (§10.7)。`RemoveAllPolicies()` は、すべて解除できたかを返す。
- **マニフェストを UTF-8 の新形式に**: 日本語などの非 ASCII の名前・パス (日本語のフォルダーから起動した場合のフルパスを含む) を保存できる。先頭が `;` や `[` の名前もそのまま保存できる。旧形式は、厳密に検査して読み続ける。解釈できない、信頼できないマニフェストは、上書きも削除もせず、レジストリを変更しない。新形式には、SYSTEM と Administrators だけが変更できる DACL を付ける (§10.4)。
- **名前とパスの大文字小文字をレジストリと同じに**: `Äpp.exe` と `äpp.exe` は同じ名前になった (§17.3)。
- **255 文字を超える名前**: IFEO のキーを作れないので、IFEO を使わず、PT だけで適用する。
- **名前の記号を、非 ASCII を含む名前にも許す** (`テスト (x64).exe` など。§17.3)。
- **ACL を保持できないボリューム (FAT32・exFAT)**: 保護を確認できないので、レジストリの適用 (IFEO / PowerThrottling) を行わない (ALERT で知らせる)。
- **旧形式のマニフェストの扱い**: 見出しがそろわない旧形式 (空や途中で切れたもの) は読まない。所有者が SYSTEM / Administrators でない旧形式は信頼しない。読み込んだ旧形式は、起動のときに、保護された新形式に書き換える (§10.4)。
- **定期修復も先行記録を通す**: 値がなくなったものを書き直す前に、元の値と作ったキーを取り直して記録する。他のツールが削除した値を、あとの解除で復活させない。記録を保存できなかったときは、そのエントリは適用済みと見なさず (`HasPolicy()` は偽。対象のプロセスを検出したときにエンジンが適用し直す)、次の定期修復でも再び試される (§10.6)。
- **リンク経由のパス指定**: ジャンクションやシンボリックリンクを通るパスを登録した対象は、実際に動くプロセスが報告する実体のパスの PowerThrottling の記録も、設定の再読み込みで解除されない (`ResolveFinalPath()`)。実体のファイルの名前が登録パスと同じ場合に限る (§10.5)。
- **定期修復は追跡中のプロセスがなくても動く**: SafetyNet の定期検証 (30 分) と、保留キューのあふれによる即時の検証が、追跡中のプロセスがないときも動く (以前は早期に抜けていた)。解除に失敗した記録の再試行もこれに乗る (§10.6)。
- **同名の複数パス**: 設定から外したパスの PowerThrottling の記録は、同じ exe 名の別のパスが残っていても解除する (以前は残っていた)。
- **旧版に戻すとき**: 新版でサービスを登録解除し、マニフェストが消えていることを確かめる (§10.4)。

**強制のエラーコードと遅延検証のタイマー (Engine)**

- **強制のエラーコード**: `SetProcessInformation` の失敗のエラーコードを、スレッドの走査のあとに読んでいたため、常に 18 になり、ヘルス JSON の `access_denied`・`invalid_parameter` は 0 のままだった。失敗の直後に取るようにした (`SetProcessThrottleOff()`)。強制の動作は変わらない: 生きているプロセスのハンドルは、エラーの種類によらず捨てない (以前の、ハンドルを捨てる分岐は、取り違えのため到達しておらず、到達すると保護が終了まで外れるので取り除いた)。実装されていなかった指数バックオフの記述と `nextRetryTime`・`RETRY_BACKOFF_BASE_MS` を削除した (§15.1, §15.2)
- **発火した遅延検証のタイマー**: 削除されず、追跡したプロセスごとに最大 3 個が、サービスの停止まで残っていた。ロックの外で削除するようにした。タイマーと要求を連番で照合し、古い要求は捨てる (以前は、古い要求が新しいタイマーの context を解放していた) (§13 DeferredVerifyContext)

**強制ごとのスレッドの一覧の取得を軽く (Engine)**

- **そのプロセスのスレッドだけをたどる**: EcoQoS を外すたびに、PC 全体のスレッドの一覧 (`TH32CS_SNAPTHREAD`、数千スレッドで 1 回約 30 ms) を取っていた。`NtGetNextThread` で、そのプロセスのスレッドだけをたどるようにした (100 スレッド前後で 1 回 0.2〜0.5 ms)。使えないとき (保護されたプロセスなど) は、今までの一覧に戻る。スレッドごとの処理 (電力の抑制の解除、優先度の引き上げ) は変わらない (§6.1 Step 5)
- **スレッド単位の EcoQoS が外れていなかった不具合の修正 (v1.0.0 から)**: `SetThreadInformation` に渡す情報の種類の値が 4 (SDK の `ThreadInformationClassMax`) になっていて、呼び出しが毎回失敗していた (結果を見ていないので気づかなかった)。正しい値 3 (`ThreadPowerThrottling`) にした。アプリが自分のスレッドに付けた EcoQoS も、これで外れる (優先度の引き上げは今までも効いていた) (A.5)

**サービス登録まわり (Engine / Manager)**

- **`CMD_GET_STATUS` の version**: 固定の `"1.00"` ではなく、`VERSION` 定数を返す (応答の形は変わらない。§付録 B)。
- **登録解除の順序**: Manager は、停止した Service のあとで、登録されている Service の実行ファイルのフォルダーのマニフェストから解除し、すべて解除できたときだけ登録を削除する。解除できなかったときは、登録を残して再試行できるようにする (§10)。
- **旧版 (v1.1.9 以前) の Service**: 停止時に、解除の成否によらずマニフェストを削除する。Manager は、旧形式のマニフェストを、停止の間だけ削除を共有しない形で開いておき、削除を失敗させて記録を残す。新版の Service は、解除に失敗した記録を残すので、この保持は要らない。旧版の Service を停止すると、旧版自身の動作 (上の「解除が他の設定を巻き込まない」を参照) で、他のツールが作った値が消えることがある (新版の Service では起きない)。Manager は、解除できていない記録が残っている間は、サービスを開始させない。手動で有効に戻して旧版を使い続けると、現行形式に変換された記録を旧版が読めず、失うことがある (旧版には戻さない、という §10.4 の注意と同じ)。

**縮退した ETW の再試行 (Engine)**

- **縮退した ETW の再試行**: `DEGRADED_ETW` に入ると、サービスを再起動するまで ETW に戻らなかった。10 分ごとに再起動を試み、Kernel-Process のイベントの受信を確認したら `NORMAL` に戻る (復帰の確認は、ヘッダーなどを除いた `GetProviderEventCount()` で行う。NORMAL からの復帰の確認も同じ)。確認の間は縮退のまま (フォールバックのスキャンを続ける)。`operationMode_` を atomic にした (IPC スレッドが読む)。アクセス拒否 (権限不足) のときは試みない。30 秒ごとの旧ヘルスチェックの再起動は `RestartETW()` に一本化し、`etwState_` と `operationMode_` を同時に更新する (失敗時のログは `Restart failed - transitioning to DEGRADED_ETW` に変わる)。判断は `engine_logic::ShouldRetryEtwFromDegraded`・`DecideEtwRecoveryStep` (§7.3, §12.9, §15.3, §15.4)。この項目は、「ETW の開始・停止の後始末」の項を前提にする

**レートリミット内のスレッドのイベントを確かめ直す (Engine)**

- **解除の遅れの修正**: STABLE (200ms) と PERSISTENT (1 秒) で、スレッドのイベントでの確認のレートリミットの中に届いたイベントを捨て、確かめ直していなかった。低遅延の ETW の設定でイベントが 1 つずつ届くようになり、確認の直後に付けられた EcoQoS の解除が、次の周期の確認 (PERSISTENT 5 秒、STABLE 10 秒) まで遅れていた。リミットの中に届いたイベントは、リミットが明ける時刻に 1 回だけ確かめ直すようにした (one-shot タイマーの段 0。§5.2, §13.2)

**ETW のイベントを約 1 秒早く受け取る (Engine)**

- **セッションの設定を低遅延に**: 以前の設定 (全イベント、CPU ごとの 128 KB のバッファ、既定の吐き出し) では、バッファが埋まらず、イベントが約 1 秒 (p50 0.9〜1.3 秒) 遅れて届いていた。プロセスとスレッドのイベントだけ (キーワード `0x30`) を、CPU で分けない 16 KB のバッファで受け、25 ms ごとに吐き出すようにした (p50 18〜28 ms)。受け取るイベントは約 98% 減る。v1.1.5 の「非ゼロのキーワードは全イベントを除外する」という注記は、Build 26300 の測定では成り立たないので訂正した (届かない OS では控え 2 で戻る) (§7.1)
- **以前の設定に戻す控え**: 開始・有効化の失敗 (控え 0・1)、ThreadStart が 120 秒・ProcessStart が 600 秒届かない (控え 2)、復帰の確認の失敗 (控え 3)、セッションの `RealTimeBuffersLost` が 2 回続けて増える (控え 4) のときは、キーワードとセッションの設定を一緒に以前の設定へ戻し、Service が止まるまでそのままにする。`EventsLost` だけが増えるときは切り替えず、取りこぼしの始まりと止まりを INFO で記録する (観測した取りこぼしの時間帯では、以前の設定に切り替えても改善を確認できず、遅れだけが残ったため)。ProcessStart・ThreadStart の受信の数を種類ごとに数えるようにした (§7.1, §7.2, §15.3)
- **新しいプロセスの遅延検証を約 5 秒まで**: 低遅延の設定では最初の強制が起動の直後になるので、新しく追跡したプロセスの最初の強制の後の遅延検証を、200ms・1 秒・3 秒の 3 回から、200ms と約 1 秒おきの 6 回 (4,950ms まで) にした。3 回のままでは、起動の 1.5 秒後や 3〜5 秒後に付けられた EcoQoS の解除が、以前の設定より遅くなる。違反の後のやり直しは、今までどおり 3 回。ただし 6 回の途中で違反したときは、その後も 4,950ms までの残りの時刻で確かめる。以前の設定に戻ったあとに追跡を始めたプロセスは、最初の強制の後も 3 回 (§4.4, §5.2)

**設定ファイルの保存と読み込みの安全性 (Engine / 共通)**

- **保存をアトミックに**: `UnLeafConfig::Save()` はファイルを切り詰めてから書いていたため、Service が 0 バイトや書きかけの内容を読み、全ポリシーを外すことがあった。同じフォルダの一時ファイルに書いてから、ハンドル経由のリネームで置き換える方式に変えた (`file_utils.h/cpp` 新設)。DACL は置き換えの前と同じものを付ける。保存の失敗も検出して返す。Manager と Service の保存は `Global\UnLeafConfigSave` で順番にする (§9.6.2, §14.2)
- **書き込み中のファイルを読まない**: 読み込みは書き込み共有を許さずに開き、他のプロセスが書き込み中なら前の設定のまま再試行する。読めない場合も前の設定を保ち、ポリシーの再適用をしない (§9.3, §9.6.3)
- **読めない・壊れた設定ファイルを上書きしない**: 読めない場合 (UTF-16 などで保存された場合を含む)、`[` で始まり `]` で終わらない見出しがある場合、コメント以外の行が UTF-8 として正しくない場合は、保存を止める。後の 2 つの場合も、設定は従来どおり読めた分を反映する。読めるようになれば、更新時刻が変わらない直し方でも保存は自動で再開する (§9.1, §9.6.3)
- **`CMD_SET_LOG_ENABLED` の削除**: Service がこのコマンドでメモリ上の設定で INI 全体を保存し、Manager が直前に保存した変更を上書きすることがあった。Manager はこのコマンドを送らなくなった (ファイルへの記録は INI の `LogEnabled` だけで決める) ので、Service の処理を削除した。番号 10 は予約として残し、届いたら未知のコマンドとして扱う (§9.6.4, 付録 B)
- **変更監視の失敗で制御ループが止まらないように**: `FindNextChangeNotification` の失敗で閉じたハンドルが待機配列に残る問題と、起動時に監視を作れない場合に `stopEvent_` が配列に 2 回入る問題で、制御ループが終了していた。一度もシグナルしない `configPlaceholderEvent_` で代替する。監視条件にファイル名の変更を加えた (§9.2, §12.1, §12.3)
- **JSON マイグレーション**: 旧 JSON を JSON ライブラリ (nlohmann/json) で解析するようにした。途切れた JSON や想定外の形の要素を含む JSON は移行せず、Service を起動しない (以前は読めた要素だけを移行し、残りを黙って捨てていた)。INI に書いて読み戻せない名前を含む場合も移行しない。旧 `UnLeaf.json` は移行の成否にかかわらず削除しなくなった (§9.5)

**置き換えたファイルのアクセス権 (共通)**

- **DACL を正確に保つ**: 保存で置き換えた `UnLeaf.ini` の DACL から、Windows のバージョンによって自動継承のフラグが落ちることがあった。保護のない DACL は、明示的な ACE だけを付けて継承の部分を OS に計算し直させる方式に変えた。結果を使うのは、ACE の並びと保護の有無が元と一致する場合だけにした。一致しなければ元の DACL の ACE をそのまま書き (この場合は自動継承のフラグが落ちる)、それでも一致しなければ保存を失敗にする。フォルダーの権限の変更が既存のファイルに伝播していない場合も、保存によって権限が広がることはない (§9.6.2)

**ログ出力の安全性 (Engine / 共通)**

- **長い名前やパスで Service が異常終了しないように**: 名前やパスをログに出すときに、長い名前やパスで Service が異常終了することがあった不具合を修正した。ログの行は、収まらない部分を切り詰める
- **統計の PERSISTENT の一覧**: 長さを抑えて作り、打ち切ったときは `...` で終わる。DEBUG のログを出す設定のときだけ作る (§13.5)

**登録名の検証 (共通)**

- **名前の規則を広げた**: ASCII だけの名前に、空白と、Windows のファイル名に使える記号 (`+ ( ) [ ] @ !` など) を許す。以前は、Manager で登録できても Service が読み込み時に捨てていたため、`notepad++.exe` などは効かず、一覧からも消えていた。非 ASCII の文字を含む名前は従来どおり (§17.3)
- **パスの検査を加えた**: `* ? " < > | =`、制御文字、ドライブ文字の直後以外の `:` を含むパスは無効にした。`\\?\`・`\\?\UNC\`・`\\.\` の接頭辞付きのパスは、引き続き有効 (§17.3)
- **登録時に検査する**: `UnLeafConfig::AddTarget()` は `AddTargetResult` (`Added`/`Duplicate`/`Protected`/`Invalid`) を返し、読み込みと同じ規則で検査する。パスの重要プロセス (`C:\Windows\System32\csrss.exe` など) も、ファイル名の部分で判定して拒否する (§17.3)
- **UTF-8 として正しくない対象を適用しない**: Shift_JIS のパスなどを置換文字に変えて適用するのをやめた (§9.1)
- **保存を止めた理由をログに残す**: 「Save skipped」のログに理由と行番号を含める (§9.6.3)
- **マニフェストの `=` を含むパス**: `[PowerThrottlePolicies]` の行を、行末が同じ名前の繰り返し (`<名前>=<名前>`) に見えれば中央の `=` で、それ以外は最後の `=` で分けるようにした (以前は最初の `=`)。`=` を含むフォルダーやファイル名で起動した対象の PowerThrottle の設定を、別のプロセス (登録解除時の Manager など) が正しく解除できるようにするため。正しく読み戻せない組はレジストリに書かない (§10.4)

---

### v1.1.9 (2026-10-01)

**Manager 側のみ (ログ表示不具合修正 + バージョン表記修正) — エンジン動作ロジックに変更なし**

エンジン (`UnLeaf_Service.exe`) の EcoQoS 解除ロジック・プロセス監視ロジックに変更はない。Manager のライブログ表示で DEBUG レベルのログが表示されない不具合の修正、ライブログラベルの多言語化。詳細は `docs/Manager_Specification.md` §7.9・§4.4.2・§G (v1.1.9) を参照。

`resources/service.rc`/`app.rc` の `FILEVERSION`/`ProductVersion` リソースが `1.0.0.0` に固定されたままだった表記不具合も修正 (`resources/version.h` 新設、実行ロジックへの影響なし)。

---

### v1.1.8 (2026-09-27)

**InitialScan の親 PID 循環によるスタックオーバーフロー修正 (Engine)**

| # | 内容 |
|---|------|
| FIX-1 | `EngineCore::InitialScan()` の `collectDescendants` にルートごとの visited 集合 (ルート自身を含む) を追加。PID 再利用で親 PID リンクが循環すると無限再帰してスタックオーバーフローでサービスが異常終了していた不具合を修正 (詳細は §12.10「循環ガード」)。循環のない入力では収集結果・順序とも従来と同一 |
| FIX-2 | `ProcessMonitor::Start()` に起動時の孤児 ETW セッション自動掃除を追加 (§12.11)。FIX-1 のクラッシュ等で `Stop()` を経由せず終了すると ETW セッションが OS に残り、新セッションの配信が止まる (`Cold-dead detected` → `DEGRADED_ETW`) 事象を実機で確認・解消 |
| DOC-1 | §11.6 に内蔵ダンプの既知の制約 (スタック枯渇・ヒープ破損時に 0 バイト) と WER LocalDumps の設定手順を追記。「MiniDump と WER が両方得られる」の記述を訂正 |

---

### v1.1.7 (2026-08-31)

**UI多言語化 + 基本メニューバー (Manager 側のみ — エンジン変更なし)**

エンジン (`UnLeaf_Service.exe`) に変更はない。Manager UI に日本語・英語の2言語切替と基本メニューバー (File > 終了、設定 > 言語) を追加 (Manager 側実装)。詳細は `docs/Manager_Specification.md` §4.4・§G (v1.1.7) を参照。

---

### v1.1.6 (2026-06-12)

**SCM Recovery Actions (Manager 側のみ — エンジン変更なし)**

エンジン (`UnLeaf_Service.exe`) に変更はない。`ServiceController::InstallService()` に SCM 障害回復アクション設定を追加 (Manager 側実装)。詳細は `docs/Manager_Specification.md` §10 を参照。

---

### v1.1.5 (2026-05-04)

**ETW 安定性改善 — MatchAnyKeyword=0x30 根本修正 (§9.20)**

| # | 変更 |
|---|------|
| #1 | **`MatchAnyKeyword=0x30` 根本修正**: `Microsoft-Windows-Kernel-Process` プロバイダは `keyword=0` でイベントを発行する (Windows 11 Build 26200 確認)。`MatchAnyKeyword=0x30` (PROCESS\|THREAD) はゼロ値と AND を取ると常に 0 になるため、すべてのコールバックが無音で除外され `DEGRADED_ETW` 遷移を引き起こしていた。`MatchAnyKeyword=0` に変更し ETW デリバリを回復 |
| #2 | **ETW バッファ定数拡張**: `ETW_BUFFER_SIZE_KB` 64→128 KB、`ETW_MIN_BUFFERS` 4→8、`ETW_MAX_BUFFERS` 32→64。`MatchAnyKeyword=0` による高イベント量 (~1,200/sec) に対応 |
| #3 | **ConsumerThread 診断ログ追加**: `OpenTraceW` ハンドル値、`ProcessTrace` 入退出・経過時間 (ms)、初回コールバック受信確認 (`firstCallbackLogged_`)、初回イベント keyword/eventId を記録。事後 ETW 障害分析を支援 |
| #4 | **`firstCallbackLogged_` per-session リセット**: `Start()` で `EnableTraceEx2` 成功後に `false` リセット。セッション境界をまたいだ stale 状態汚染を防止 |
| #5 | **`ResolveProcessPath` ノイズ抑制**: `QueryFullProcessImageNameW` の `error=31` (ERROR_GEN_FAILURE: システムプロセス) と `error=87` (ERROR_INVALID_PARAMETER: 終了済みプロセス) をデバッグ出力から除外。未知エラーのみ出力 |
| #6 | **ログレベル正規化**: `OpenTraceW handle=` / `ProcessTrace enter` / `ProcessTrace exited` を ALERT→INFO に降格 (毎起動・停止で発生する通常ログ)。`Lost event detected` を ALERT→DEBUG に降格 (~1/sec の構造的ノイズ、機能影響なしと確認済み) |
| #7 | **Lost event DEBUG ログ レート制限**: `lastLostLogTime_` (atomic ULONGLONG) による 60 秒デバウンス。イベント量に依らず最大 1 回/分に制限。~1/sec の構造的ノイズによる DEBUG ログ洪水を抑制しつつ観測可能性を維持 |
| #8 | **`[DIAG]` ログに `etwLost=N` フィールド追加**: `lastDiagLostCount_` スナップショットにより DIAG インターバルごとの lost event 増分 (累積値ではなくデルタ) を記録。バースト/スパイク検出を支援 |

> **Note**: `EVENT_FILTER_TYPE_EVENT_ID` フィルタは試行したが有効化後にイベント配信がゼロになるため無効化済み。根本原因未解明 (プロバイダのフィルタ非対応 vs blob format 不正)。EventID 非マッチ時は callback から即リターンするトレードオフを採用。

---

### v1.1.4 (2026-05-01)

**ETW コールバック非ブロッキング化 — クラッシュ根本修正 (§9.19)**

| ID | 内容 |
|----|------|
| #1 | **`OnProcessStart` queue-based 化**: `ApplyOptimization` の ETW コールバックスレッド上での直接呼び出しを廃止。`EnqueueRequest(ETW_PROCESS_START)` のみ実行し、`OpenProcess` / `CreateJobObject` / `AssignProcessToJobObject` 等のブロッキング OS 呼び出しを `EngineControlLoop` 上で処理する。ETW コールバック内ブロック → `consumerThread_.join()` 無期限停止 → `INVALID_PROCESSTRACE_HANDLE` ACCESS VIOLATION クラッシュ（ダンプ実例: 9 分ブロック × 2 回）を根本修正 |
| #2 | **`EnforcementRequest` 構造体拡張**: `parentPid` / `imageName` / `imagePath` フィールドを追加。`ETW_PROCESS_START` 専用コンストラクタ `(DWORD pid, DWORD parent, const wstring& name, const wstring& path)` を追加。既存 `(DWORD p, EnforcementRequestType t, uint8_t step=0)` コンストラクタは互換維持 |
| #3 | **`DispatchEnforcementRequest` に `ETW_PROCESS_START` 分岐追加**: `trackedProcesses_.find` の前（lock 外）で `ETW_PROCESS_START` を処理。`IsTrackedParent` / `IsTargetName` / `HasPathTargets` を再チェックし `ApplyOptimization` / `TryApplyByPath` を呼ぶ |
| #4 | **`queueCs_` 設計契約コメント追加**: `// ZERO-I/O, no blocking — deque ops only` を宣言に付与 |

### v1.1.3 (2026-04-28)

**ETW 監視安定化・Windows 11 Update 後 EcoQoS 解除不全対策 (§9.18 拡張)**

| ID | 内容 |
|----|------|
| #1 | `ScanRunningProcessesForMissedTargets`: 全走査完了時 (pass1 自然終了 / pass2 完了) に `lastScannedPid_=0` を強制セット。次 tick で必ず PID 0 から再走査し、高 PID 張り付きによる低 PID ターゲット (早期起動 chrome.exe 等) の継続的な取りこぼしを解消 |
| #2 | **`PERIODIC_FULL_SCAN_INTERVAL` 60 s → 20 s**: NORMAL モードの `InitialScan()` 周期を短縮。根本要件「EcoQoS を OFF にする」は ETW 状態によらず保証すべきであり、ETW 破損中 (cold-dead 検知前の最大 4 分) でも新規 Chrome EcoQoS 遅延を ≤ 20 s に抑制する。リソース影響: ToolHelp32 scan ~1-5 ms × 3回/分、追加 CPU ≈ 0.007 %（§9.11 違反なし）、メモリ増加なし（Snapshot は都度解放）|
| #3 | `[DIAG]` 診断ログに `etwEvents=%u` フィールドを追加 (`processMonitor_.GetEventCount()`)。ETW デリバリ健全性の事後検証を可能にする |
| #4+#5 | **ETW 障害検知拡張 — 2系統トリガー + 3ステート機械**: 従来の hot stall 検知 (eventCount ≥ 100 かつ delta=0) に加え、**cold dead 検知** (起動/再起動後 eventCount=0 が `ETW_COLD_DEAD_THRESHOLD_MS=240 s` 継続) を追加。`IsHealthy()` は `ControlTrace(QUERY)` 成功なら healthy と誤判定するため cold dead を見逃す盲点を補完。再起動後は `EtwState::VERIFYING_RECOVERY` に遷移し `ETW_RECOVERY_VERIFY_MS=30 s` ウィンドウ内に eventCount 増加を確認。増加なければ再試行 (最大 2 回)、2 回失敗で `DEGRADED_ETW` 遷移。`etwVerificationBaseCount_` で Start() 直後の基準値を固定し hotStall 後の lastEtwEventCount_ 汚染を回避 |

新規ヘルパー:
- `bool HasAnyTargetRunning() const` — `trackedProcesses_` fast path を先行チェックし、miss 時のみ `Toolhelp32Snapshot` にフォールバック。ETW stall/cold-dead ガードの誤再起動防止に使用
- `bool RestartETW()` — `ProcessMonitor.Stop() → Sleep(50ms) → Start()` + state 更新 (`etwState_`, `etwVerificationBaseCount_`, `etwRestartVerificationDeadline_`) を集約

**`EtwState` 3ステート機械**:

| 状態 | 意味 | 遷移条件 |
|------|------|---------|
| `HEALTHY` | 正常・通常監視 | 初期値 / 復帰確認成功 / 対象プロセス消滅 |
| `VERIFYING_RECOVERY` | 再起動後の復帰確認中 | `RestartETW()` 成功後 |
| `DEGRADED` | ETW 恒久障害 → SafetyNet 一次運用 | `ETW_RECOVERY_VERIFY_MS` タイムアウト × 2回 |

**パラメータ変更**:

| 定数 | 変更前 | 変更後 | 理由 |
|------|--------|--------|------|
| `PERIODIC_FULL_SCAN_INTERVAL` | 60,000 ms | **20,000 ms** | 根本要件: ETW 状態によらず EcoQoS ≤20s 保証 |
| `DEGRADED_SCAN_INTERVAL` | 30,000 ms | **20,000 ms** | DEGRADED 中の新 Chrome 検知遅延を 30s→20s に短縮 |
| `ETW_COLD_DEAD_THRESHOLD_MS` | (新規) | **240,000 ms** | cold-dead 判定猶予。`ETW_RESTART_COOLDOWN_MS`(180 s) より長く設定 |
| `ETW_RECOVERY_VERIFY_MS` | (新規) | **30,000 ms** | 再起動後 eventCount 増加確認ウィンドウ |

障害ケース対応マトリクス (変更後):

| 障害ケース | 最大補正時間 | 機構 |
|---|---|---|
| SafetyNet PID 張り付き | 〜30 秒 | #1 |
| ETW silent drop (chrome のみ不着) | **〜20 秒** | #2 PERIODIC_FULL_SCAN (20 s) |
| ETW stall (session alive, events 停止) | 〜30 秒 + 3 分 cooldown | #4+#5 hot stall |
| ETW cold dead (起動直後から events なし) | 〜240 秒 + 30 s×2 verify | #4+#5 cold dead |
| ETW 完全停止 (session dead) | 〜90 秒 | 既存 `IsHealthy()` |
| 新 Chrome (ETW 破損中) | **〜20 秒** | #2 PERIODIC_FULL_SCAN |

### v1.1.2 (2026-04-11)

**メモリリーク修正 (P0)**

| # | 内容 |
|---|------|
| FIX-1 | `RemoveTrackedProcess()` 末尾に `jobObjects_.erase(pid)` を追加。`trackedCs_` 解放後に `jobCs_` 単独で取得し、`unique_ptr<JobObjectInfo>` のデストラクタが `CloseHandle(jobHandle)` を呼ぶことを保証。lock inversion (`jobCs_` → `trackedCs_` 順序制約) を回避 |

**ヒープ断片化抑制 (P1/P2)**

| # | 内容 |
|---|------|
| OPT-1 | `ParseProcessStartEvent()` の TDH バッファ (`buffer`, `propData`) を `thread_local std::vector<BYTE>` (`s_tdhBuffer`, `s_propBuffer`) に置換。capacity は縮小せず、ETW イベントごとの反復 alloc/free を排除。`_DEBUG` 時に `capacity > MAX_TDH_BUFFER * 2` を `LOG_DEBUG` で検知 |
| OPT-2 | `ProcessMonitor` ctor / `Start()` / `Stop()` の `std::wstringstream` 4箇所を `std::to_wstring()` に置換 |

**デバッグ品質強化**

| # | 内容 |
|---|------|
| DBG-1 | `engineControlThreadId_` を `DWORD` から `std::atomic<DWORD>` に変更 (`memory_order_relaxed`)。`EngineControlLoop()` 先頭/末尾で `store()`。`RemoveTrackedProcess` / `RefreshJobObjectPids` / `ProcessPendingRemovals` の DEBUG ASSERT で `load(relaxed)` により可視性を保証 |

**ヒープメモリ管理強化 (§9.17-B)**

| # | 内容 |
|---|------|
| HEAP-1 | `EngineCore::Start()` 冒頭で `HeapSetInformation(GetProcessHeap(), HeapOptimizeResources, ...)` を呼び出し。プロセスヒープが idle 時に未使用コミットページを積極的にデコミットするよう Windows に指示。Windows 8.1+ ベストエフォート (失敗は無視)。6.5 時間テストで Private Bytes の増加量が前バージョン比で約 5 倍改善 (3.78→6.26 MB / 6.5h) を確認 |

### v1.1.1 (2026-04-09)

**ProcessMonitor 堅牢性強化 (§9.15)**

| § | 内容 |
|---|------|
| §9.15-A | **ウォームアップ猶予期間 (120s)** — `Start()` で `startTime_` を記録。ブートストーム→静穏遷移中の false unhealthy を抑制し不要な ETW 再起動の連鎖を防止 |
| §9.15-B | **イベント枯渇判定リワーク** — 60s 無イベント時に (1) lost event デルタ閾値チェック (2) `ControlTraceW(QUERY)` によるセッション生存確認 (1s キャッシュ) の2段判定。idle と ETW セッション死を区別 |
| §9.15-C | **`instance_` を `std::atomic<ProcessMonitor*>` 化** — `EventRecordCallback` でローカル `self` にスナップショットし TOCTOU 排除。acquire/release ペアリング |
| §9.15-D | **ETW シャットダウン契約の明文化** — `stopRequested_` → `CloseTrace` → `ControlTrace(STOP)` → `join` → `instance_ clear` の5ステップ順序を DO NOT REORDER としてコメント化。`stopMtx_` で Stop() vs IsHealthy() を直列化 |
| §9.15-E | **TDH パースの bounded copy** — `ParseProcessStartEvent` で文字列プロパティ読み取りを `propSize` 上限の bounded copy に置換。非終端 TDH ペイロードによる領域外読み (AV リスク) を排除。未知 InType はスキップ |
| §9.15-F | **`Start()` での状態リセット** — `eventCount_` / `lostEventCount_` / `lastEventTime_` / `startTime_` / `lastCheckedLost_` / `cachedTraceAlive_` を明示リセット。サービス再起動後の残留状態汚染を防止 |
| §9.15-G | **`ControlTrace(STOP)` 戻り値検査** — `ERROR_SUCCESS` / `ERROR_MORE_DATA` / `ERROR_WMI_INSTANCE_NOT_FOUND` を正常系として扱い、それ以外は `LOG_DEBUG` で記録 |
| §9.15-H | **Stop() 時の health cache 無効化** — `cachedTraceAlive_ = false` / `lastTraceCheckTime_ = 0` をクリアし、再 Start() 後の IsHealthy() が前回サイクルの stale "alive" を返すのを防止 |

**CrashDump オプトイン機能 (Phase 2)**

| # | 内容 |
|---|------|
| CRASH-1 | `src/common/crash_handler.{h,cpp}` 新設。`SetUnhandledExceptionFilter` + `MiniDumpWriteDump(MiniDumpWithThreadInfo \| MiniDumpWithIndirectlyReferencedMemory)` ベース。既定無効。`[Logging] CrashDump=1` で opt-in |
| CRASH-2 | 出力先は `<install dir>\crash\UnLeaf_Service_YYYYMMDD_HHMMSS.sss.dmp` (ポータブル方針のため `%ProgramData%` 等を使用しない) |
| CRASH-3 | `UnLeafConfig` に `crashDumpEnabled_` メンバ + `IsCrashDumpEnabled()` アクセサ追加。既定 `false` |
| CRASH-4 | `ServiceMain`/`RunAsConsole` で config 初期化直後に opt-in ゲート付きで `InstallCrashHandler()` 呼出 |
| CRASH-5 | `SetUnhandledExceptionFilter` 戻り値 (旧フィルタ) を install 時に取得し、非 null の場合のみ `LOG_DEBUG` で記録。crash 時のチェインは行わず `EXCEPTION_CONTINUE_SEARCH` で WER に委譲 |
| CRASH-6 | `dbghelp.lib` リンク + `/Zi /DEBUG /OPT:REF /OPT:ICF` ビルドフラグを Release にも適用し PDB を常時出力 |

### v1.1.0 (2026-03-30)

**メモリ安定化・長期稼働品質改善 (§9.00〜§9.09)**

| § | 内容 |
|---|------|
| §9.00 | `trackedProcesses_` ハード上限 (MAX_TRACKED_PROCESSES=2000) 導入。`SelectEvictionCandidate()` 追加 (zombie 優先 → 最古優先)。Logger `WriteMessage()` スタックバッファ最適化 (2048 bytes) |
| §9.01 | `MAX_PENDING_REMOVALS` (4096) 導入。pendingRemoval saturation guard。PMR fallback 検出 (`CountingResource`) |
| §9.02〜§9.04 | eviction 内の `erase` 完全撤廃。`RemoveTrackedProcess()` 一元委任。nested lock 禁止。always push 化 |
| §9.05 | `CountingResource` を anonymous namespace に一元定義 (ODR 違反排除)。`SelectEvictionCandidate()` に DEBUG ASSERT 追加 |
| §9.06〜§9.08 | `SelectEvictionCandidates()` 追加 (burst 一括退避、`partial_sort` 最適化)。dedup O(N) 削除 (`RemoveTrackedProcess` idempotent)。off-by-one 修正 |
| §9.09 | pendingRemoval overflow 時 pop 禁止→LOG_ALERT 化。PMR arena 化 (16KB stack buffer)。`ProcessPendingRemovals` ドレイン制限 (MAX_DRAIN_PER_TICK=256) + runaway 検知 (>8192) |

**RegistryPolicyManager v5 + CPU 暴走対策 + プロアクティブポリシー (§9.10〜§9.13)**

| § | 内容 |
|---|------|
| §9.10 | RegistryPolicyManager v5 全面再設計。IFEO/PT 分離、per-entry state machine (APPLYING→COMMITTED)、lock-free Treiber stack、policyCs_ ZERO I/O、ifeoRefCount_ 参照カウント、VerifyAndRepair (30分)、SaveManifestAtomic、LRU キャッシュ |
| §9.11 | CPU 暴走対策。ProcessPendingRemovals の無条件 SetEvent を hasRemaining 条件付きに修正。全 push サイト (P1-P3) を wasEmpty パターンに統一。EngineControlLoop にスピン検知 (10,000 回超で 1ms sleep) 追加 |
| §9.12 | プロアクティブポリシー生成。リアクティブ→プロアクティブ (config 起点) へアーキテクチャ変更。ApplyProactivePolicies / ApplyIFEOOnly / ReconcileWithConfig 新設。ResolvePathByHandle 完全廃止→CanonicalizePath 置換。HasPolicy + ETW フォールバック。FileExistsW によるパス存在判定 |
| §9.13 | CanonicalizePath 正規化統一。types.h に free function 化。GetFullPathNameW 2段階呼び出し (動的バッファ、長パス対応)。policyMap_ 全キーを CanonicalizePath に統一。NormalizePath はフォールバック/ログ用途に限定。設計契約コメント追加 |

**PowerThrottle 遅延適用バグ修正 (§9.14)**

| § | 内容 |
|---|------|
| §9.14 | `ApplyOptimizationWithHandle` に name-only / path-based 分岐を追加。name-only ターゲットは `targetNameSet_` で判別し `HasPolicy` をバイパスして即座に `ApplyPolicy` を呼び出す。`TrackedProcess` に `needsPolicyRetry` フラグを追加。SafetyNet (10s) に policy recovery ループを追加 — `needsPolicyRetry=true` プロセスの ResolveProcessPath を再試行し成功時に `ApplyPolicy` を呼び出す。SafetyNet PMR arena を 4 KB → 8 KB に拡張。診断ログ追加 (`[DIAG]` タグ): `QueryFullProcessImageNameW` 失敗、パス解決失敗、空パス遅延 |

**ServiceEngine メモリ増加対策 (§9.14 Rev.17)**

| § | 内容 |
|---|------|
| §9.14-C | `ScheduleDeferredVerification` — `std::exchange` + `INVALID_HANDLE_VALUE` 同期待機で旧タイマーハンドル・コンテキストリークを根絶 |
| §9.14-B | `EnqueuePendingRemoval` — CAS ベース上限ガード + overflow → `pendingOverflowFlag_` 即セット。`DrainPendingRemovals` — RAII NodeGuard + re-enqueue ループ廃止（線形増加の主因を排除） |
| §9.14-A | `enforcementQueue_` を `criticalQueue_ + nonCriticalQueue_`（各 std::deque）に分離。TOTAL_LIMIT 絶対保証 + `static_assert` ビルド強制 + 512 件/tick バースト制限 |
| §9.14-E | SafetyNet: CRITICAL drop 差分検出 + 30 秒バックストップ (ETW silent drop 対応) → `ScanRunningProcessesForMissedTargets`（2 パス + `std::max` 単調増加保証） |
| §9.14-H | `PerformPeriodicMaintenance` に 60 秒 `[DIAG] crit= nc= pending= drop= critDrop= critEvict= recovered= tracked=` 追加 |
| §9.14-D | `ReconcileWithConfig` 先頭で `ifeoRefCount_.clear()` + policyMap_ 全走査再構築 |
| §9.14-F | eviction ロジック簡略化 — 常時最大 16 件/挿入でキャップ超過を即処理 |
| §9.14-G | `HandleEnforceError` — insert 直後に `SUPPRESSION_MAX_SIZE/2` を即キャップ |

### v1.0.3 (2026-03-25)

**ログローテーション完全安定化 (§8.58〜§8.61)**

| § | 内容 |
|---|------|
| §8.58 | Manager ログ表示を RichEdit から仮想 ListView に刷新 (UICallback → LogEngine/LogQueue 方式)。自動スクロール停止・ブランクライン消滅 |
| §8.59 | `CheckRotation()` を純粋 `RotationResult` 返却関数に改設計。`SafeInternalLog()` 新設。`FILE_SHARE_DELETE` 追加。`RotationMutexGuard` RAII 化 |
| §8.60 | `MoveFileExW(REPLACE_EXISTING)` → `SetFileInformationByHandle(FileRenameInfoEx, POSIX_SEMANTICS)` に変更。Manager が宛先ハンドルを保持したままローテーション成功 |
| §8.61 | `Global\UnLeafLogRotated` Named Event 追加。Manager の stale handle 検出を WriteFile 前に移動。ログシーケンス逆転バグを根絶 |

### v1.0.2 (2026-03-16)

**ETW 強化・Manager UI 刷新 (§8.50〜§8.57)**

| § | 内容 |
|---|------|
| §8.50 | ETW バッファ設定を明示化 (BufferSize=64KB / MinimumBuffers=4 / MaximumBuffers=32)。zombie セッションクリーンアップ追加 |
| §8.51〜§8.54 | ETW lost event 検出・LOG_ALERT 出力。ウィンドウ位置・サイズ永続化 (UnLeaf.ini `[Manager]`) |
| §8.55〜§8.57 | カラー精度改善。Manager 操作ログのファイル永続化 (UICallback → logQueue_)。`RefreshLogDisplay` 起点位置修正 |

### v1.0.1 (2026-03-09)

**バグ修正・安全性強化**

| § | 内容 |
|---|------|
| §8.37 | `ToggleSubclassProc` に null チェックを追加 (Manager クラッシュ防止) |
| §8.38 | `DeleteTimerQueueTimer` を `trackedCs_` 取得前に移動し、ロック保持中の呼び出しを完全排除 (全5箇所) |
| §8.39 | `DrawButton` の `SelectObject` 旧フォント復元を追加 (GDI オブジェクトリーク修正) |

**アーキテクチャ改善 (テスト可能性向上)**

| § | 内容 |
|---|------|
| §8.40 | `src/engine/` を新設。`IsTargetProcess` / `IsCacheValid` / `ShouldExitPersistent` 等 5 関数を Win32 非依存の純粋 C++ モジュール `engine_logic` に抽出。`ProcessPhase` を type alias 化 |
| §8.41 | `tests/test_engine_logic.cpp` を新規作成。32 テストケース、102/102 PASS |
| §8.42 | `src/engine/engine_policy.h` を新規作成。`EnginePolicy` 構造体でタイミング定数を一元管理。`IsCacheValid` / `ShouldExitPersistent` のシグネチャを `const EnginePolicy&` 渡しに統一。`EngineCore` に `policy_` メンバを追加。`tests/test_engine_policy.cpp` 新規作成。104/104 PASS |
| §8.43 | `engine_logic.cpp` の `default case` コメントを明確化 (C++17 制約 / noexcept 適用状況を記述) |

**ドキュメント**

| § | 内容 |
|---|------|
| §8.44 | `Engine_Specification.md` を更新 (§4.5 EnginePolicy 構造体、§13.5 engine_logic 純粋ロジックモジュールを新設) |

**CI/CD 基盤**

| § | 内容 |
|---|------|
| §8.45 | `.github/workflows/build.yml` を新規作成。`push` / `pull_request` 時に `windows-latest` で configure → build → ctest を自動実行 |
| §8.46 | `docs/GitHub_CI_Operation.md` を新規作成 (CI 運用手順書) |

**パッチ (リソース管理・CI)**

| § | 内容 |
|---|------|
| §8.47 | `DrawToggleSwitch()` の GDI+ 初期化を `GdipGuard` RAII 構造体に置き換え。プロセス終了時の static 破棄フェーズで `GdiplusShutdown` を確実に呼び出す。動作変更なし |
| §8.47 | CI キャッシュパスを `build/` → `build/_deps` に変更。`hashFiles` を `**/CMakeLists.txt` グロブに変更。FetchContent 依存 (GoogleTest / nlohmann_json) のみをキャッシュ対象とし cache hit 率を向上 |
| §8.48 | `engine_core.cpp` の Windows バージョン表示名修正: major=10 かつ build >= 22000 → `Windows 11`、major=10 かつ build < 22000 → `Windows 10`、major >= 11 → `Windows {major}.{minor}` のハイブリッド方式。Windows 11 環境で起動ログが `Windows 10.0` と誤表示されていた問題を修正。`WINDOWS_11_BUILD_THRESHOLD` を間接的に再利用 (`isWindows11OrLater` フラグ経由) |

> **Version Notes (v1.0.1 patch)**: 本パッチは主に Manager 側のリソースライフサイクル改善と CI 最適化を含む。加えて §8.48 にて Engine 側の Windows バージョン表示名ログ修正を実施 (動作ロジックの変更なし)。

### v1.0.0 (2026-03-06)

初回リリース。イベント駆動アーキテクチャ、3フェーズ適応制御、5層防御、IPC、RegistryPolicyManager、Manager UI (ダークテーマ固定)、72 ユニットテスト PASS。長期計測 (42.74h / 29.62h) による安定性確認。

---

> **End of Document**
