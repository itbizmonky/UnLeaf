[English](README_EN.md) | [日本語](README.md)

[![Build](https://github.com/itbizmonky/UnLeaf/actions/workflows/build.yml/badge.svg)](https://github.com/itbizmonky/UnLeaf/actions/workflows/build.yml)

# 🍃 UnLeaf - The Zero-Overhead EcoQoS Optimizer

**UnLeaf**は、Windows 11 / 10 環境において、指定したアプリケーションの「EcoQoS（効率モード）」と「電力スロットリング」をOSの深淵から完全に無効化する、究極のバックグラウンド最適化ツールです。

Originally created by kbn.

📖 [UnLeaf 配布ページ（機能解説・インストールガイド・FAQ）](https://www.neomusha.com/posts/unleaf/)

---

## 🔥 なぜ UnLeaf なのか？ (圧倒的な技術的優位性)

PCチューニング界隈で長年使われてきた既存のツール（Process Lasso等）は、数秒おきにシステム全体を見回る「ポーリング（定期監視）」という古い設計に基づいています。これは常にCPUサイクルを消費し、15〜20MBのメモリを無駄に食い続けます。ゲームのフレームレートを上げるためのツールが、実はシステムを重くしているというジレンマがありました。

**UnLeafは、根本から異なります。**
Windowsカーネルの **ETW (Event Tracing for Windows)** と直接連携する「完全なイベント駆動アーキテクチャ」を採用しています。

* **待機時の CPU はほぼゼロ:** プロセスが生成・終了した「その数ミリ秒」だけ目を覚まし、仕事が終われば再びスリープに戻ります（実測で論理 CPU 1 個の約 0.1%、PC 全体では約 0.01%）。
* **極限の省メモリ設計:** モダンC++とWin32 APIで直接組み上げられたコアは、長時間の過酷なストレステストを経てもメモリリークを一切起こさず、**約 8MB** のメモリしか消費しません。
* **ミリ秒の暗殺者:** 対象アプリが子プロセスを生成した瞬間をOSレベルで検知し、EcoQoS を即座に剥がし取ります（EcoQoS が付いてから外すまで、中央値で約 26 ms）。

---

## 設計思想: "Set and Forget"

- **インストール後は完全自動**。手動操作は不要です
- **イベント駆動**: プロセスの起動・スレッド生成を ETW (Event Tracing for Windows) で検知し、即座に対処します。何もイベントがなければ CPU を一切使いません
- **3フェーズ適応制御**: プロセスの状態に応じて AGGRESSIVE → STABLE → PERSISTENT を自動切替し、最小限のリソースで最大の効果を維持します
- **安全第一**: システム重要プロセス (csrss.exe, lsass.exe, svchost.exe 等) は保護リストで保護されており、操作対象になりません

---

## 何をするか

- ターゲットプロセスの EcoQoS (効率モード) を無効化
- プロセス優先度を HIGH_PRIORITY_CLASS に設定
- スレッドの Power Throttling を無効化
- レジストリポリシー (Image File Execution Options) で EcoQoS 適用を抑制

## 何をしないか

- オーバークロックやハードウェア設定の変更
- チート・ゲーム改造
- ネットワーク通信 (完全オフライン動作)
- 個人情報の収集・送信
- ターゲット以外のプロセスへの干渉

---

## 動作要件

| 項目 | 要件 |
|------|------|
| OS | Windows 10 (1709 以降) / Windows 11 |
| 権限 | 管理者権限 |
| メモリ | 約 8MB |
| ディスク | 約 2.2MB |

> **補足**: Windows 11 では `NtSetInformationProcess` (NT API) を優先使用し、Windows 10 では `SetProcessInformation` (Win32 API) で同等の制御を行います。OS バージョンは起動時に自動判定されます。

---

## インストール方法 (バイナリ ZIP)

ソースコードをビルドする必要はありません。直感的なUIですぐに使い始めることができます。
1. Releases ページにアクセスします。
2. 最新の UnLeaf_v2.x.x.zip をダウンロードし、管理者だけが変更できるフォルダー（例: `C:\UnLeaf`）に解凍します。
3. `UnLeaf_Manager.exe` を実行します（※初回のみ、サービス登録のために管理者権限の確認ダイアログが出ます）。
4. 最適化したいアプリ（例: discord.exe）をリストに追加し、「サービス登録・実行」を押すだけです。
5. あとはManagerを閉じても、不可視のエンジンが永遠にあなたのPCを保護し続けます。

> **補足**: 管理者以外のアカウントでも変更できるフォルダー（ユーザーのフォルダーの下など）に置いた場合、Manager のライブログに置き場所の案内が出ます。動作に影響はありませんが、より安全にするには上の例のような場所をおすすめします。

### 旧版 (v1.1.x) からの更新

1. Manager を閉じます。
2. 管理者のコマンドプロンプトで `sc stop UnLeafService` を実行し、サービスを停止します。
3. `UnLeaf_Service.exe` と `UnLeaf_Manager.exe` を新しいものに上書きします。
4. `sc start UnLeafService` でサービスを開始します（サービスの再登録は不要です。レジストリの記録は新しい形式に自動で変換されます）。

> **旧版に戻す場合**: 先に v2.0.0 の Manager で「サービス登録解除」を行ってください。旧版は新しい形式のレジストリの記録を読めません。

> **補足**: ⚠️ インストール時のセキュリティ警告について<br>本ソフトウェアは個人開発のフリーソフトであり、高価なコードサイニング証明書（デジタル署名）を取得していません。そのため、ダウンロード時や初回実行時に Windows Defender の SmartScreen 画面（「Windows によって PC が保護されました」という青い画面）が表示されることがあります。<br>これは未知のファイルに対する標準的な警告です。本ソフトの安全性は公開されているソースコードによって担保されています。警告が出た場合は、「詳細情報」をクリックし、「実行」ボタンを押してインストールを続行してください。

---

## アンインストール

### 推奨: Manager UI からのアンインストール (完全)

1. `UnLeaf_Manager.exe` を管理者として起動
2. 「サービス登録解除 (Unregister)」をクリック
3. UnLeaf フォルダを削除

> Manager UI からの登録解除は、レジストリの完全なクリーンアップを保証します。
> `RemoveAllPolicies` は冪等 (idempotent) に設計されており、マニフェスト不存在・レジストリキー不存在・
> 内部状態が空の場合でもすべて正常系として安全に完了します。

---

## UnLeaf が変更するレジストリ

UnLeaf は以下の **2箇所のみ** をレジストリに書き込みます。これ以外のレジストリキーには一切触れません。

| # | パス | 値 | 目的 |
|---|------|-----|------|
| 1 | `HKLM\SYSTEM\CurrentControlSet\Control\Power\PowerThrottling\<FullExePath>` | DWORD `1` | EcoQoS 永続除外 |
| 2 | `HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Image File Execution Options\<ExeName>\PerfOptions\CpuPriorityClass` | DWORD `3` | CPU 優先度 High |

書き込むのは、設定した対象のプログラムの名前とパスだけです（対象が起動した子プロセスの名前には書きません）。

> **保証**: サービス停止時およびサービス登録解除時に、上記エントリはすべて自動削除されます。UnLeaf は自分が変えた値と元の値を記録しており、ほかのツールが設定した値は消さずに元に戻します。

### レジストリのライフサイクル

| 操作 | レジストリ | 説明 |
|------|-----------|------|
| プロセス追加・削除・無効化 | 変化なし | Manager UI の操作ではレジストリを変更しません |
| サービス停止 | **全削除** | そのセッションで適用したエントリをすべて削除します |
| サービス登録解除 | **全削除** | マニフェストファイル経由で過去の全エントリを削除します (クラッシュ後も安全) |

---

## 想定ユースケース

| アプリケーション | 効果 |
|-----------------|------|
| Chrome / Edge | バックグラウンドタブの throttle を防止 |
| ゲーム全般 | Alt-Tab 後のパフォーマンス低下を防止 |
| DAW (Cubase, FL Studio 等) | レンダリング中の CPU throttle を防止 |
| 動画編集 (DaVinci Resolve 等) | エンコード処理の速度低下を防止 |

---

## FAQ

### EcoQoS とは？
Windows 10 (1709) で Power Throttling として導入された省電力 API です。OS がプロセスの CPU 周波数とスケジューリング優先度を引き下げることで電力消費を抑えます。Windows 11 ではタスクマネージャーに「効率モード」(葉っぱアイコン) として視覚的に表示されます。

### CPU 使用率は上がりませんか？
**上がりません。** UnLeaf はイベント駆動で動作しており、監視対象のイベントがないときは `WaitForMultipleObjects(INFINITE)` でスリープしています。アイドル時の CPU 使用率は、論理 CPU 1 個に対して約 0.1%（PC 全体では約 0.01%）で、タスクマネージャーではほぼ 0% と表示されます。

### セキュリティリスクはありますか？
以下のセキュリティ対策を実装しています:
- **DACL**: IPC 通信は SYSTEM + Administrators のみアクセス可能
- **入力バリデーション**: プロセス名のパストラバーサル検査、長さ制限
- **保護リスト**: csrss.exe, lsass.exe, svchost.exe 等のシステム重要プロセスは操作対象外
- **権限分離**: コマンドごとに PUBLIC / ADMIN / SYSTEM_ONLY の権限レベル
- **設定ファイルの保護**: サービスは、サービスのプログラムと同じように守られた設定ファイルとレジストリの記録だけを使います。保存は一括で行い、読めない設定ファイルは上書きしません
- **インストール先の確認**: 管理者の Manager は、起動時とサービスの登録の前に、インストール先のフォルダーの権限を確かめます

### Windows 10 で使えますか？
**はい、動作します。** Windows 10 (1709 以降) では `SetProcessInformation` による Power Throttling 制御を使用し、Windows 11 では `NtSetInformationProcess` を優先しつつ `SetProcessInformation` にフォールバックします。OS バージョンは起動時に自動判定されるため、ユーザー側の設定は不要です。

### 設定ファイルはどこにありますか？
`UnLeaf.ini` が `UnLeaf_Service.exe` と同じフォルダに生成されます。テキストエディタで直接編集でき、保存すると自動的にリロードされます (サービス再起動は不要)。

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
; ウィンドウの位置・言語・配色 (Manager が自動で保存します)

[Targets]
; 対象のプロセス (=1 は有効、=0 は無効)。行の順が Manager の一覧の並び順です
chrome.exe=1
```

### サービスが動いているか確認するには？
`UnLeaf_Manager.exe` を起動し、UIからサービスの状態を確認できます。コマンドラインからは `sc query UnLeafService` でも確認可能です。

### サービスがクラッシュしたときの診断情報を得るには？ (CrashDump 機能)
UnLeaf はポータブル方針を堅持するため、クラッシュダンプ出力は **既定で無効** です。診断のためにオプトインする場合:

1. サービス停止後、`UnLeaf.ini` の `[Logging]` セクションに `CrashDump=1` を追記
2. サービスを再起動

有効化後、`UnLeaf_Service.exe` に未処理例外が発生すると、以下に MiniDump が書き出されます:

```
<インストールフォルダ>\crash\UnLeaf_Service_YYYYMMDD_HHMMSS.sss.dmp
```

- **ダンプ種別**: `MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory` — 全スレッドのレジスタ/TEB と、スタック/レジスタが指す小さなヒープ断片を含む (サイズは抑えつつクロススレッドレース診断に十分な情報量)
- **Windows Error Reporting (WER) との関係**: UnLeaf の MiniDump 書き出しは WER と独立しており、WER にもそのままチェインします。ただし内蔵の書き出しは異常終了したプロセスの中で実行されるため、スタックオーバーフローやヒープ破損の場面では **0 バイトのファイルになることがあります**。確実にダンプを取得したい場合は、下記の WER LocalDumps を併用してください
- **デバッグシンボル**: Release ビルドは `/Zi /DEBUG /OPT:REF /OPT:ICF` により PDB を常時出力しています。`UnLeaf_Service.pdb` と dmp を WinDbg / Visual Studio で読み込むことで関数名・行番号付きで解析できます。PDB は配布したバイナリごとに保管しておいてください
- **既定無効の理由**: `CrashDump=1` を明示しない限り `crash\` サブフォルダは一切作成されません。ポータブル方針 (ユーザーが意識しないファイル/フォルダ生成の回避) を維持します

**より確実な方法: Windows 標準の WER LocalDumps (管理者権限のコマンドプロンプト)**

WER LocalDumps は異常終了したプロセスの外で OS がダンプを書くため、上記の場面でも有効なダンプが得られます (Windows の既定では無効です)。`C:\CrashDumps` を作成してから実行してください:

```bat
reg add "HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\UnLeaf_Service.exe" /v DumpFolder /t REG_EXPAND_SZ /d "C:\CrashDumps" /f
reg add "HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\UnLeaf_Service.exe" /v DumpType  /t REG_DWORD /d 2 /f
reg add "HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\UnLeaf_Service.exe" /v DumpCount /t REG_DWORD /d 5 /f
```

- `DumpType` は `1` = ミニダンプ、`2` = フルダンプ (ヒープを含む。サイズはメモリ使用量に比例)。`DumpCount` は保持するファイル数です
- この方法を使う場合、UnLeaf の `CrashDump` は既定 (`0`) のままにしてください
- 無効化: `reg delete "HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\UnLeaf_Service.exe" /f`

---

## 技術アーキテクチャ

### イベント駆動制御ループ (WFMO)

Engine control thread は `WaitForMultipleObjects(INFINITE)` で 5 つのハンドルを監視し、イベントがないときは CPU を一切消費しません。

| Index | ハンドル | トリガー | 処理 |
|-------|---------|----------|------|
| 0 | `stopEvent_` | サービス停止要求 | ループ脱出 |
| 1 | `configChangeHandle_` | `FindFirstChangeNotification` (INI 変更) | デバウンス後にコンフィグリロード + ターゲット再構築 |
| 2 | `safetyNetTimer_` | Waitable Timer (10 秒周期) | STABLE フェーズのプロセスのみ EcoQoS 再適用チェック |
| 3 | `enforcementRequestEvent_` | ETW コールバック / タイマーからの `EnqueueRequest()` | キューを swap → `DispatchEnforcementRequest()` で逐次処理 |
| 4 | `hWakeupEvent_` | `OnProcessExit` コールバックからの wakeup | `ProcessPendingRemovals()` で制御スレッド上から排他的に削除 |

### コールバック直接削除の禁止

Timer callback (`DeferredVerifyTimerCallback`, `PersistentEnforceTimerCallback`) は `EnqueueRequest()` のみを実行し、ブロッキング操作やコンテキストの自己削除を行いません。

- **Deferred コンテキスト** (one-shot): 制御ループが `DispatchEnforcementRequest()` でリクエスト処理後に `delete` する
- **Persistent コンテキスト** (recurring): `Stop()` が `DeleteTimerQueueEx(INVALID_HANDLE_VALUE)` で全コールバック完了を待機した後に `delete` する

### pending removal キュー

プロセス終了コールバック `OnProcessExit` は OS スレッドプール上で実行されるため、直接 `RemoveTrackedProcess()` を呼ぶことはできません。

1. `OnProcessExit` → PID を `pendingRemovalPids_` に `push` + `hWakeupEvent_` をシグナル
2. Engine control loop が `WAIT_PROCESS_EXIT` で起床
3. `ProcessPendingRemovals()` が `CriticalSection` + `swap` パターンでキューを排他的に排出し、制御スレッド上で `RemoveTrackedProcess()` を実行

### EcoQoS ポリシー: 5 層防御

`PulseEnforceV6()` は以下の 5 層で EcoQoS を無効化します。

| 層 | API | 説明 |
|----|-----|------|
| 1 | `SetPriorityClass(PROCESS_MODE_BACKGROUND_END)` | Background Mode を解除 |
| 2 | `NtSetInformationProcess` (Win11) | 低レベル NT API で Power Throttling を OFF |
| 3 | `SetProcessInformation` (Win10 / フォールバック) | Win32 API で Power Throttling を OFF |
| 4 | `SetPriorityClass(HIGH_PRIORITY_CLASS)` | 優先度クラスを HIGH に設定し OS による自動 EcoQoS を防止 |
| 5 | `DisableThreadThrottling` (INTENSIVE 時のみ) | 全スレッドの Power Throttling を個別無効化 |

加えて、レジストリポリシー (`PowerThrottling` + `Image File Execution Options`) により、OS 再起動後も EcoQoS 除外が永続します。

### 3 フェーズ適応制御

| フェーズ | 動作 | 遷移条件 |
|---------|------|---------|
| **AGGRESSIVE** (0-3 秒) | 即時 enforce + 遅延検証 3 回 (200ms / 1s / 3s) | 3 回すべてクリーン → STABLE、違反 3 回以上 → PERSISTENT |
| **STABLE** | イベント駆動のみ (CPU ゼロ) | ETW スレッドイベント or Safety Net で違反検知 → AGGRESSIVE (違反 < 3) or PERSISTENT (違反 >= 3) |
| **PERSISTENT** | 5 秒間隔 enforce + ETW ブーストによる即時応答 | 60 秒クリーンで STABLE に復帰 |

### 安全性保証

- **Timer callback = enqueue only**: コールバック内でのブロッキング・`delete`・`RemoveTrackedProcess` を禁止
- **RemoveTrackedProcess = 制御スレッド専用**: OS スレッドプールからは `pendingRemovalPids_` 経由でのみアクセス
- **Stop() = 8 ステップの順序保証**: ETW 停止 → スレッド join → Timer Queue 破棄 → Wait ハンドル解除 → レジストリクリーンアップ
- **UAF 防止**: `shared_ptr<TrackedProcess>` による参照カウントで、コールバック実行中のプロセスコンテキスト早期破棄を防止

---

## スレッドモデル

UnLeaf は固定数のスレッドで動作します。長時間稼働してもスレッド数は増加しません。

| コンポーネント | スレッド | 説明 |
|---------------|---------|------|
| **Service** | EngineControlThread (1) | WaitForMultipleObjects で全イベントを処理 |
| | ETW Consumer Thread (1) | OS のイベントトレーシングセッション |
| | IPC Server Thread (1) | Named Pipe 接続受付 |
| **Manager** | UI Thread (1) | Win32 メッセージループ |
| | Log Watcher Thread (1) | ログファイル差分監視 |

Timer Queue のコールバックは OS スレッドプール上で実行されますが、UnLeaf が作成するスレッドではありません。

---

## 24/7 常駐設計

UnLeaf は 24/7/365 常駐サービスとして設計されており、以下の原則に従います:

- **Idle is King**: イベントがなければ CPU を一切使用しない (`WaitForMultipleObjects(INFINITE)`)
- **固定リソース**: スレッド数・ハンドル数・メモリ使用量は起動後一定。プロセスの追加・削除を繰り返してもリソースが増加しない
- **RAII + 明示的解放**: 全てのタイマーコンテキスト・Wait コールバックコンテキストはライフサイクルが管理され、プロセス終了・タイマー再作成時に確実に解放される
- **ブロッキング解除**: `UnregisterWaitEx(INVALID_HANDLE_VALUE)` と `DeleteTimerQueueTimer(INVALID_HANDLE_VALUE)` でコールバック完了を保証してからコンテキストを解放
- **IPC タイムアウト**: 接続・読み込み・書き込みは Overlapped I/O + 期限 (5 秒) 付き。止まったクライアントがサーバースレッドをブロックせず、停止の要求でも打ち切る

---

## ライセンス

本リポジトリで公開されているソースコード（コアエンジン部分）は、MIT License の下で公開されています。

---

## 開発者向け情報

### ビルド手順

**前提**: Visual Studio 2022 以降 (MSVC)、CMake 3.20+

```cmd
# 設定
cmake -B build -G "Visual Studio 17 2022" -A x64

# Release ビルド
git clone https://github.com/itbizmonky/UnLeaf.git
cd UnLeaf
mkdir build
cd build
cmake ..
cmake --build . --config Release
```

ビルドされた UnLeaf_Service.exe は、単独のWindowsサービスとしてシステムに登録し、動作させることが可能です。詳細な仕様とIPC通信インターフェースについては仕様書を参照してください。

### ソースコード構成

```
UnLeaf/
├── .github/
│   └── workflows/
│       └── build.yml            # GitHub Actions CI
├── CHANGELOG.md                 # 更新履歴
├── CMakeLists.txt               # OSS用動的ビルドスクリプト
├── LICENSE                      # MITライセンス
├── README.md / README_EN.md
├── docs/
│   └── Engine_Specification.md  # エンジンの詳細な技術仕様書
├── resources/
│   └── service.rc               # サービス用リソースファイル
├── src/
│   ├── common/                  # 共通ユーティリティ (ロガー、設定、レジストリ管理)
│   ├── engine/                  # エンジン決定ロジック (Win32 非依存・純粋 C++)
│   │   ├── engine_logic.*       # フェーズ遷移・EcoQoS 適用判定・追跡の判断 (純粋関数)
│   │   └── engine_policy.h      # タイミング定数集約 (EnginePolicy 構造体)
│   ├── service/                 # コアエンジン本体 (ETW 監視、サービス制御)
│   └── manager/                 # Manager UI (クローズドソース・ビルド対象外)
└── tests/                       # ユニットテスト (Google Test)
```

---

## 更新履歴 (Changelog)

### v2.0.0 (2026-12-09)

**エンジンと Manager の大きな更新**（設定ファイルと対象の一覧はそのまま引き継がれます。更新の手順は「インストール方法」を参照）
- **EcoQoS をより速く外す**: EcoQoS が付いてから外すまで、中央値で 1.1 秒 → 約 26 ms。30 個の同時起動も約 0.2 秒で処理。起動 1 回あたりの CPU は 49〜55 ms → 2 ms 以下、メモリは約 11.8MB → 8.2MB
- **スレッド単位の EcoQoS も外す**: v1.0.0 から、個々のスレッドに付いた EcoQoS が外れていなかった不具合を修正。対象が優先度を下げたときにもすぐ確かめる
- **子プロセスの取りこぼしを修正**: 親の追跡の前に起動した子、起動してすぐ終了する親の子、プロセス ID の再利用による取り違え、設定の読み込みで追跡が外れる問題などを修正
- **レジストリ**: 書き込むのは設定した対象だけに（以前は子プロセスの名前にも書いていた）。UnLeaf が変えた値だけを元に戻し、ほかのツールの値は残す
- **安定性とセキュリティの強化**: 長い名前のログでサービスが落ちる不具合、ETW の回復、設定ファイル・IPC・インストール先のフォルダーの扱いを改善
- **Manager の刷新**: 新しいデザイン（行ごとのスイッチ、実行中の数、候補、並べ替え、配色）、選んだ言語の平易な文で出すライブログ、起動の短縮（約 77 ms）と待機時の負荷の削減。ヘルプのメニュー（使い方・公式配布ページ・GitHub へのリンクと、Manager とサービスの版を確かめられるバージョン情報）。状態の帯の表示を「保護しています」から、何をしているかを表す「効率モードを解除しています」に
- 旧版に戻すときは、先に v2.0.0 の Manager で「サービス登録解除」が必要

### v1.1.9 (2026-10-01)

**Managerライブログの表示不具合修正 + 設定ファイル一本化 + バージョン表記修正**
- **DEBUGログが表示されない不具合を修正**: `UnLeaf.ini` で `LogLevel=DEBUG` を有効化しても、Manager のライブログに詳細ログが一切表示されない不具合を修正。ログファイル自体には正しく記録されており、表示のみの問題でした
- **ライブログラベルの多言語化**: 「ライブログ (Live Log):」という日英併記の固定表記を、表示言語に応じて「ライブログ:」/「Live Log:」に分離。ライブログの表示エリア自体(列見出し・トグル・右クリックメニュー・ログ本文)は引き続き英語固定です
- **設定ファイルの一本化**: 言語設定専用だった `manager_language.txt` を廃止し、`UnLeaf.ini` の `[Manager]` セクションに統合しました。既存ユーザーも初回起動時に自動で移行され、現在の言語設定はそのまま引き継がれます(手動操作不要)
- **バージョン表記修正**: `UnLeaf_Service.exe`/`UnLeaf_Manager.exe` のファイルプロパティに表示されるバージョンが `1.0.0.0` のまま更新されていなかった不具合を修正
- エンジン (`UnLeaf_Service.exe`) の EcoQoS 解除ロジックに変更なし。Manager UIのみの改修

### v1.1.8 (2026-09-27)

**サービスのクラッシュ修正 + ETW監視の安定化 + ログ表示改善**
- **サービスクラッシュ修正**: 既存の対象プロセスの親プロセスが終了しその PID が子プロセスに再利用されると、プロセス探索が無限再帰してスタックオーバーフローでサービスが異常終了する不具合を修正。通常の環境では発生しない稀な条件下でのみ発症
- **ETW監視の安定化**: サービスが `Stop()` を経由せず終了した場合に OS 上に残るクラッシュ後の残骸ETWセッションを、起動時に自動検出・除去。高速スタートアップ環境では OS 再起動まで残骸が残り、以後の再起動のたびに監視が縮退モードに陥る問題を解消
- **Managerライブログの改善**: 一般ユーザーには意味の分かりにくい内部ログ(定期チェック等)を非表示にし、表示する警告は平易な英語に言い換え。ログファイル自体は全件保持

### v1.1.7 (2026-08-31)

**Manager UI多言語化 + 基本メニューバー**
- 日本語・英語の2言語切替を実装。UI文字列はJSON原本からビルド時にヘッダへ埋め込み、実行時のファイルI/Oなし
- 基本メニューバーを追加: File > 終了、設定 > 言語
- 言語切替・初期表示言語の違いでレイアウト(コントロールの座標・サイズ)が一切変化しない設計に統一
- 英語表示時のボタンフォントに Windows標準搭載の `Bahnschrift` を採用(フォールバック: Segoe UI Variable Display → Segoe UI)。日本語は Yu Gothic UI を維持
- ライブログ関連(ラベル・列見出し・トグル・コンテキストメニュー・フォント)は翻訳・フォント変更とも対象外、現状のまま
- エンジン (`UnLeaf_Service.exe`) に変更なし。Manager UIのみの改修

### v1.1.6 (2026-06-12)

**SCM サービス自己復旧**
- SCM Recovery Actions を設定: 異常終了時に SCM がサービスを自動再起動 (1回目10s / 2回目30s / 3回目以降60s)
- 手動停止・正常停止では Recovery Actions は発動しない (`fFailureActionsOnNonCrashFailures=FALSE`)
- Manager 未起動状態でも SCM による自動復旧が機能

### v1.1.5 (2026-05-04)

**ETW 安定性改善 (Windows 11 Build 26200)**
- `MatchAnyKeyword=0x30` バグ修正: `Microsoft-Windows-Kernel-Process` プロバイダが `keyword=0` でイベントを発行するため、非ゼロの `MatchAnyKeyword` がすべてのコールバックを無音でブロックしていた問題を修正。`MatchAnyKeyword=0` に変更し ETW デリバリを回復
- ETW バッファ定数拡張: `ETW_BUFFER_SIZE_KB` 64→128KB、`ETW_MIN_BUFFERS` 4→8、`ETW_MAX_BUFFERS` 32→64 (`MatchAnyKeyword=0` による高イベント量 ~1,200/sec への対応)
- ConsumerThread 診断ログ追加: `OpenTraceW` ハンドル値、`ProcessTrace` 入退出・経過時間、初回コールバック受信確認、初回イベント keyword/eventId を記録
- `ResolveProcessPath`: `QueryFullProcessImageNameW` の `error=31` (システムプロセス) / `error=87` (終了済みプロセス) をデバッグ出力から抑制
- ログレベル正規化: `OpenTraceW handle=` / `ProcessTrace enter/exit` を ALERT→INFO に、`Lost event detected` を ALERT→DEBUG に変更 (このプラットフォームでは約 1/sec の構造的ノイズと確認済み)
- Lost event DEBUG ログ レート制限: `lastLostLogTime_` (atomic ULONGLONG) による 60 秒デバウンスで最大 1 回/分に制限。構造的ノイズによる DEBUG ログ洪水を抑制しつつ観測可能性を維持
- `[DIAG]` ログに `etwLost=N` フィールド追加: `lastDiagLostCount_` スナップショットにより DIAG インターバルごとの lost event 増分 (デルタ) を記録。バースト/スパイク検出を支援

### v1.1.4 (2026-05-01)

**ETW コールバック非ブロッキング化 — クラッシュ根本修正**
- `OnProcessStart` が ETW コールバックスレッド上で `AssignProcessToJobObject` 等のブロッキング OS 呼び出しを実行し、`consumerThread_.join()` が EngineControlLoop を無期限ブロック → `INVALID_PROCESSTRACE_HANDLE` ACCESS VIOLATION クラッシュを引き起こしていた問題を根本修正
- `OnProcessStart` を `EnqueueRequest(ETW_PROCESS_START)` のみ実行するよう変更。重処理はすべて `EngineControlLoop` 上で実行
- `EnforcementRequest` 構造体に `parentPid` / `imageName` / `imagePath` フィールドを追加

### v1.1.3 (2026-04-28)

**ETW 監視安定化拡張・EcoQoS 根本要件保証 (§9.18 拡張)**
- `ScanRunningProcessesForMissedTargets`: 全走査完了時に `lastScannedPid_=0` を強制リセット。高 PID 張り付きによる低 PID chrome.exe の取りこぼしを解消
- `PERIODIC_FULL_SCAN_INTERVAL` 60 s → **20 s**: ETW 状態によらず新規 Chrome EcoQoS を ≤ 20 s で検知する根本要件対応。ETW 破損中でも補完が機能
- `DEGRADED_SCAN_INTERVAL` 30 s → **20 s**: DEGRADED_ETW モード中の検知遅延を短縮
- **ETW cold-dead 検知追加**: 起動/再起動後 eventCount=0 が 240 s 継続した場合に強制再起動 (従来の hot stall 検知と併用)。`IsHealthy()` が見逃す cold dead を補完
- **`EtwState` 3 ステート機械** (`HEALTHY` / `VERIFYING_RECOVERY` / `DEGRADED`): 再起動後 30 s 以内に eventCount 増加を確認。増加なければ最大 2 回リトライ後 `DEGRADED_ETW` 遷移
- `[DIAG]` 診断ログに `etwEvents=N` フィールドを追加。ETW デリバリ健全性の事後検証を可能に

### v1.1.2 (2026-04-11)

**メモリリーク修正・ヒープ断片化抑制**
- `jobObjects_` エントリ削除漏れによる Job Object ハンドル蓄積を修正: `RemoveTrackedProcess()` 末尾に `jobObjects_.erase(pid)` を追加。プロセス終了のたびにハンドルが解放されるようになり、41 時間で約 9MB だったメモリ増加が停止
- `ParseProcessStartEvent`: per-call `std::vector<BYTE>` を `thread_local` 再利用バッファ (`s_tdhBuffer`, `s_propBuffer`) に置換。ETW イベントごとのヒープ alloc/free を排除
- `ProcessMonitor` ログサイト (4箇所) の `std::wstringstream` を `std::to_wstring()` に置換。ヒープ断片化を抑制
- `engineControlThreadId_` を `std::atomic<DWORD>` に変更。クロススレッド可視性を保証し、DEBUG アサート (`RemoveTrackedProcess`, `RefreshJobObjectPids`, `ProcessPendingRemovals`) の検出精度を向上
- `EngineCore::Start()` に `HeapSetInformation(GetProcessHeap(), HeapOptimizeResources, ...)` を追加。プロセスヒープが idle 時に未使用コミットページを積極的にデコミット (Windows 8.1+、ベストエフォート)。6.5 時間テストでメモリ増加率が約 5 倍改善 (3.78→6.26 MB / 6.5h vs 3→15.5 MB) を確認

### v1.1.1 (2026-04-09)

**ProcessMonitor 堅牢性強化 (§9.15)**
- `IsHealthy()` ヘルスチェックを 3 段判定に再設計: ウォームアップ猶予 (120s) + lost event デルタ閾値 + `ControlTraceW(QUERY)` セッション生存確認。idle (正常な無イベント) と ETW セッション死を正しく区別
- `instance_` を `std::atomic<ProcessMonitor*>` に変更。`EventRecordCallback` でローカル `self` にスナップショットし TOCTOU を排除
- `Stop()` を `stopMtx_` で保護し ETW シャットダウン契約 (5 ステップ順序) を厳密化。IPC スレッドの `IsHealthy()` との race を排除
- `ParseProcessStartEvent` の文字列プロパティを bounded copy に置換。非終端 TDH ペイロードによる領域外読みリスクを排除
- `Start()` で全ヘルスチェック状態を明示リセット。サービス再起動後の残留状態汚染を防止

**CrashDump オプトイン機能 (Phase 2)**
- `src/common/crash_handler.{h,cpp}` を新設。`SetUnhandledExceptionFilter` + `MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory` ベースの MiniDump ライターを実装。**既定無効**、`[Logging] CrashDump=1` で opt-in
- 出力先: `<install dir>\crash\UnLeaf_Service_YYYYMMDD_HHMMSS.sss.dmp` (ポータブル方針堅持)
- `EXCEPTION_CONTINUE_SEARCH` で WER / デバッガにチェインするため、UnLeaf MiniDump と WER の両方を取得可能
- Release ビルドに `/Zi /DEBUG /OPT:REF /OPT:ICF` を適用し PDB を常時出力

### v1.1.0 (2026-03-30)

**メモリ安定化・長期稼働品質改善**
- `trackedProcesses_` ハード上限 (MAX=2000) 到達時に zombie 優先・最古優先で退避候補を選出し `RemoveTrackedProcess()` に委任。Timer/WaitContext リークをゼロに抑制
- eviction バースト対応: `SelectEvictionCandidates()` で超過分を1パス一括選出。`partial_sort` O(N log K) + PMR arena (16KB スタックバッファ) でヒープ割当を最小化
- `pendingRemovalPids_` overflow 時の `pop()` を廃止 — 常に push し `LOG_ALERT` のみ出力。eviction 作業のドロップ禁止モデルへ移行
- `ProcessPendingRemovals()` を最大 256 件/tick に制限。処理スパイクを排除し、残留時は自動再スケジュール (SetEvent)。runaway backlog (> 8192) を `LOG_ALERT` で検知
- `Logger::WriteMessage()` をスタックバッファ (2048 bytes) に移行。通常パスのヒープ割当ゼロを達成

**RegistryPolicyManager v5 + CPU 暴走対策**
- RegistryPolicyManager を全面再設計: IFEO (exe 名単位) と PowerThrottle (パス単位) を分離管理。同一 exe 名の複数パス (Chrome + Canary 等) を独立追跡
- CPU 96.9% 暴走を修正: `SetEvent` 責務分離 (wasEmpty / hasRemaining パターン) + スピン検知
- プロアクティブポリシー生成: サービス起動時に config 全エントリへ事前ポリシー適用。プロセス未起動でも IFEO が有効
- `ResolvePathByHandle` を廃止し `CanonicalizePath` (GetFullPathNameW ベース) に統一。長パス対応・ファイル存在不要
- ETW フォールバック: プロアクティブ適用失敗時にプロセス検出時点でリカバリ適用

**PowerThrottle 遅延適用バグ修正**
- name-only ターゲット PowerThrottle 遅延適用バグを修正: `ApplyOptimizationWithHandle` に name-only / path-based 分岐を追加。サービス起動後に起動したプロセスへの PowerThrottle ポリシー適用漏れを解消
- SafetyNet (10s) にポリシー回復ロジックを追加: 起動直後に `QueryFullProcessImageNameW` が失敗したプロセスを次回 SafetyNet サイクルでリトライし確実に適用

**ServiceEngine メモリ増加対策 (§9.14 Rev.17)**
- enforcementQueue_ を CRITICAL / NON-CRITICAL の2キューに分離。TOTAL_LIMIT 絶対保証 + CRITICAL 512件/tick バースト制限で長期稼働時のメモリ線形増加を根絶
- PendingRemoval: CAS ベース上限ガード (MAX=512) + RAII NodeGuard。re-enqueue ループ廃止でキュー無限増大を根絶
- `ScheduleDeferredVerification` タイマーハンドルリーク修正 (`std::exchange` + INVALID_HANDLE_VALUE 同期)
- SafetyNet に 2パスラウンドロビン + 30秒バックストップ追加。ETW silent drop 時も ≤30秒でリカバリ

### v1.0.3 (2026-03-24)

**ログローテーション完全安定化**
- 第2回ローテーション時のサービスクラッシュを修正: `CheckRotation()` 内の `Log()` 呼び出しによる無限再帰 (スタックオーバーフロー) を、`CheckRotation()` を純粋な結果返却関数に変更することで構造的に排除
- 第2回リネーム失敗を修正: `MoveFileExW(REPLACE_EXISTING)` を `SetFileInformationByHandle(FileRenameInfoEx, POSIX_SEMANTICS)` に置換。Manager が `UnLeaf.log.1` を開いていても原子的にリネーム可能
- `FlushFileBuffers` 失敗時にローテーションを中断しハンドルをクローズ — 次 write サイクルで自己回復
- `WriteFile` 失敗時にロギングを無効化 (`enabled_ = false`) — I/O エラーループを防止
- `RotationMutexGuard` RAII 化で `ReleaseMutex` 漏れを構造的に排除
- `ScopedHandle` による rename ハンドルの完全リーク防止
- `GetLastError()` を API 失敗直後にローカル変数へ即時取得

### v1.0.2 (2026-03-16)

**ETW 信頼性強化**
- ETW バッファ設定を明示化: `BufferSize=64KB`, `MinimumBuffers=4`, `MaximumBuffers=32`, `FlushTimer=0`
- ETW ゾンビセッション自動クリーンアップ: `StartTraceW` 前に同名の残留セッションを停止 (`ERROR_ALREADY_EXISTS` 防止)
- ETW ロストイベント検知: `EVENT_TRACE_TYPE_LOST_EVENT` を検知して `LOG_ALERT` + 累積カウント記録

**Manager 改善**
- ウィンドウ位置・サイズ永続化: `UnLeaf.ini [Manager]` セクションに保存、オフスクリーン復元ガード付き
- ライブログ着色バグ修正: `GetWindowTextLengthW` を `EM_GETTEXTLENGTHEX(GTL_NUMCHARS)` に置換
- **ライブログ刷新**: RichEdit を廃止し、仮想 ListView + Owner-Draw レンダラーに置換。自動スクロール停止・空白行・二重表示の複合不具合を根本解消
- **Manager 操作ログ永続化**: LogEngine / LogQueue 基盤 + UICallback 登録機構を追加。Manager の UI 操作 (トグル切替・エラー等) をログファイルに記録

### v1.0.1 (2026-03-09)

**バグ修正・安全性強化**
- `DeleteTimerQueueTimer` を `trackedCs_` 取得前に移動し、ロック保持中の呼び出しを完全排除 (全5箇所)
- `DrawButton` の GDI オブジェクト復元処理を修正 (`SelectObject` で旧フォントを明示的に復元)
- `ToggleSubclassProc` に null チェックを追加
- Windows バージョン表示修正: Windows 11 環境でログが `Windows 10.0` と誤表示されていた問題を修正。ビルド閾値 (Build >= 22000) で Windows 11 を正しく判定し、将来の Windows 12 (major >= 11) には major.minor をそのまま表示

**アーキテクチャ改善**
- エンジン決定ロジックを `src/engine/engine_logic` に分離 (Win32 非依存の純粋 C++ モジュール)
- `EnginePolicy` 構造体を導入し、タイミング定数を `engine_core` から分離・一元管理
- ユニットテスト 72 件 → 104 件に拡充 (`test_engine_logic`: 32 件 + `test_engine_policy`: 2 件追加)

**リソース管理**
- `DrawToggleSwitch()` の GDI+ 初期化を RAII 化し、プロセス終了時に `GdiplusShutdown()` が確実に呼ばれるよう改善

**CI/CD**
- GitHub Actions CI を導入 (`push` / `pull_request` 時に自動ビルド + ctest)
- CI キャッシュパスを `build/_deps` に最適化（FetchContent 依存のみ対象、cache hit 率向上）

### v1.0.0 (2026-03-06)

初回リリース。