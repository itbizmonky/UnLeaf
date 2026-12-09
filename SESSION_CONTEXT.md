# UnLeaf Project Context (v1.1.9)

> **最終更新**: 2026-12-09
> **ステータス**: **v1.1.9 リリース済み (2026-10-01)・純 Release 運用中。未リリースのコード変更あり: ① 設定ファイルの保存と読み込みの安全性 (`68d4e1a`)、② 登録名の検証 (`1aa0eec`)、ログ出力で Service が落ちる不具合の修正 (`25b3683`)、置き換えたファイルの DACL の修正 (`975aa08`、CI の失敗を解消) (いずれも 2026-11-30)、③ レジストリポリシーの所有の記録 (`8d0ac41`)、④ サービス登録まわり (`452e3fc` と、公開しない Manager 側の変更) (③④ は 2026-12-01)、STEP 2 の 1 つ目 エンジンの復元力 (`92b0fc0`・`e8f979e`・`4f65224`、2026-12-01)、子プロセスの名前とパスへのレジストリの書き込みの修正 (`d80f710`、2026-12-02)、STEP 2 の 2 つ目 負荷と撲滅の速さ (`6955bf2`・`60b113d`・`0363b73`・`81252b5`・`7da6d80`・`1e5d262`、2026-12-02〜12-03)、STEP 2 の 4 つ目 瞬時の撲滅 (`4182e41`・`a74c0b2`・`e6a0a5a`・`1e1030d`・`0627933`、2026-12-03)、[ENG-3] 確かめ直しの刻み (`ac2d655`)、STEP 2 の 3 つ目 Job Object の廃止 (`b9c1f74`)、[ENG-2] 追跡の前に起動した子の取りこぼし (`2f1a365`)、[ENG-5]・[ENG-1] 一斉起動の残りと名前違いのリンク先 (`7368785`・`bc97bdc`・`8f1ac08`) (いずれも 2026-12-03)、[ENG-4] スキャンのプロセスの一覧 (`068a5bb`)、[ENG-7] 長さ 257〜260 文字の実体のパスの解決 (`7dfc87a`)、[ENG-8] 設定の読み込みと親の終了が重なったときの子の取りこぼし (`e1a1bb1`)、[ENG-10] 設定の読み込みで対象のままのプロセスの追跡が外れる (`6ddf9bb`)、[ENG-11] 親がすぐ終了したときの子の取りこぼし (`b51c679`)、[ENG-12] PID の再利用による親子の取り違え (`8fc3829`)、[ENG-13] イベントの取りこぼしだけでは ETW を以前の設定に戻さない (`ffe7b2f`) (いずれも 2026-12-04)、段階 1 のゲートの監査で直した 2 件 (`1fba6ef` 走査の起点と遅延検証の回収、`87f74fc` 設定ファイルの権限の確認と保存の安全性、2026-12-05) (§2・§7)。**段階 1 (Engine) のゲートは 2026-12-05 にユーザーが承認。次は段階 2 (UI/UX)**。STEP 1 の改修は 4 つとも commit 済み。2026-11-29 から開発プロセスに第三者AIレビュー (xreview) を導入 (§10-D)**

---

## 1. 開発環境

| 項目 | 値 |
|------|-----|
| Target OS | Windows 11 |
| IDE/Compiler | Visual Studio 2022 (MSVC) |
| CMake Generator | `Visual Studio 17 2022` |
| Architecture | x64 / Release |
| C++ 標準 | C++17 |
| ビルドコマンド | `cmake --build build --config Release` |

---

## 2. 現在のステータス

### 現在の状態

| 検証項目 | 結果 |
|---------|------|
| リリース | ✅ **v1.1.9** (2026-10-01) を GitHub Release 公開済み (`UnLeaf_v1.1.9.zip`・SHA-256 `541FE83C…70773F`)。その後、未リリースのコード変更を commit 済み (下の行) |
| 未リリースの改修 (2026-11-28 の総合レビューの最優先項目) | 4 つに分けて、計画 → Gate1 → 実装 → Gate2 → commit の順に進めている。① **設定ファイルの保存と読み込み: 完了** (`68d4e1a`)。② **登録名の検証: 完了** (`1aa0eec`)。どちらも 2026-11-30。③ **レジストリポリシーの所有の記録: 完了** (`8d0ac41`、2026-12-01。マニフェストの形式 (非 ASCII の名前とパス、注釈や見出しと区別できない子プロセスの名前)、非 ASCII の名前の大文字小文字の同一性、255 文字を超える名前の IFEO キー、記号の拡張を非 ASCII を含む名前へ広げる件も含む)。§7。④ **サービス登録まわり: 完了** (`452e3fc` ほか、2026-12-01。Manager が、登録された Service の実行ファイルのフォルダーを基準に判断すること、登録解除の順序 (解除に失敗したら登録を残す) を扱う)。§7。STEP 1 はこれで 4 つとも commit 済み。実装前の状態は `backup/pre-step1a-20261130` ブランチ (`0104c87`) とローカルの `#BACKUP\UnLeaf_src_20261130_pre-step1a.zip` (git 管理外のファイルを含む全体) に保存済み |
| STEP 2 (エンジンの負荷と復元力) | 分けて進める。1 つ目 **エンジンの復元力 (B1・B2・B3): 完了** (2026-12-01。コミットを 3 つに分けた: `92b0fc0` ETW の開始・停止の後始末、`e8f979e` 強制のエラーコードと遅延検証のタイマー、`4f65224` 縮退した ETW の再試行。`4f65224` は `92b0fc0` を前提にする: `92b0fc0` を戻すときは、先に `4f65224` を戻す。`e8f979e` は単独で戻せる。各コミットと、この 2 つの切り戻しの構成は、公開のみの構成でビルド・テストを確認済み)。§7。2 つ目 **負荷と撲滅の速さ (A5・C11・C12): 完了** (2026-12-03。コミット 6 つ: `6955bf2` 内訳を測るトレース (`UNLEAF_PERF_TRACE`、既定 OFF)、`60b113d` A5 強制するプロセスのスレッドだけを走査、`0363b73` スレッドの EcoQoS の解除の不具合 (v1.0.0 から)、`81252b5` C11 低遅延の ETW のセッション設定、`7da6d80` C12 周期スキャンの子孫の索引、`1e5d262` 制限の中で飛ばしたスレッドのイベントの確かめ直し)。§7。実機の合否の測定に合格して push した (下の行)。4 つ目 **瞬時の撲滅 (④): 完了** (2026-12-03。`4182e41` 重複の除去の純粋関数化、`a74c0b2` 優先度の低下でのプロセス単位の確認、`e6a0a5a` スレッド単位の解除・確かめ直し・救済、`1e1030d` 強制の失敗の後の保留、`0627933` 仕様書)。§7・§10-F。3 つ目 **B4 (Job Object の整理): 完了** (2026-12-03、`b9c1f74`。下の行)。STEP 2 はすべて完了 |
| 子プロセスのレジストリの修正 | ✅ **完了** (`d80f710`、2026-12-02)。v1.1.0 から、設定した対象の子プロセスの名前とパスにも、IFEO (`CpuPriorityClass=3`、名前単位なので PC 全体に効く) と PowerThrottling の除外を書いていた不具合 (配備先では、対象のほかに約 50 個の名前に付いた記録があった。例: ビルドツール、ブラウザー、インストーラー)。レジストリに書くのは設定した対象 (名前で指定した対象と、パスで指定した対象の登録パス・ファイル名が同じ実体のパス) だけにし、子の追跡と強制 (EcoQoS の解除・HIGH) は変えない。すでに付いた値は、停止・登録解除・最初の設定の同期で元の値に戻る。承認された制限 2 つ (実体のパスは設定の読み込みと Service の起動のときだけ解決する、ファイル名の違う実体へのリンクの実体のパスには書かない) は設計書 §10.5。Gate1 は 3 往復で合意不成立 (ユーザーが制限を承認)、Gate2 は 3 往復で合意不成立のあと、ユーザーの判断を受けて 4 往復目で PASS。**実機確認** (2026-12-02 11:13 に差し替え): IFEO の `CpuPriorityClass=3` は 35 → 6 個 (対象だけ)、PowerThrottling の除外は 47 → 6 個 (対象の名前のパスだけ)、子 (cmd・git・python・node・gh・pwsh・bash) を起動しても増えない、子は HIGH で EcoQoS も外れる、新しい版で ALERT・ERROR 0 件。停止のときのログは `Cleanup complete (35 IFEO + 47 PT removed)` |
| ① の実機確認 | ✅ 管理者権限の Manager での対象の追加・削除とログ切り替え、壊した見出しでの保存停止と復帰、旧言語ファイルの移行をユーザーが確認済み (2026-11-30)。FAT32/exFAT での保存は未確認 |
| ③ の実機確認 | ✅ 管理者権限の実機 (LocalSystem の Service と昇格した Manager、2026-12-01 13:00〜13:30) で確認済み。Service の起動で新形式 (`Version=2`) のマニフェストができ、対象の IFEO・PowerThrottling が適用される。停止 (サービス登録解除) で UnLeaf の値だけが消え、すべて戻せたらマニフェストが削除され、ライブログに「Registry policies removed」が出る。ダミーの対象 `unleaftest.exe` で、他のツールが付けた `CpuPriorityClass=5` が適用中は 3、停止後は 5 に戻り、他の値 (`UnLeafMemo`) が残ることを確認。日本語の名前 `テスト.exe` がマニフェストに保存され、停止でキーが消えることを確認。新形式のマニフェストは SYSTEM と Administrators だけが読めるため、管理者でないエディタでは開けない (管理者の PowerShell で読める)。旧形式のマニフェストの変換は、④ の実機確認で、旧版 (v1.1.9) の Service が残したマニフェストを読んで新形式へ変換できることを確認した (2026-12-01)。未確認: FAT32/exFAT での動作 (ACL がないボリュームではレジストリの適用を行わない) |
| ④ の実機確認 | ✅ 管理者権限の実機で確認済み (2026-12-01 17:38〜18:43、専用フォルダーとダミーの対象 `unleaftest.exe` を使用)。登録の補正 (Manager の起動時に自動。実行ファイルが欠けていても補正する)、実行ファイルがないときの登録・開始の拒否、登録先が別の場所のときの通知と確認、登録解除の順序 (「Registry policies removed」→「Service unregistered」)、解除に失敗したときの動作 (登録を残し、サービスは無効で停止。記録が残る間は開始しない。解除をやり直すと完了)、登録先のフォルダーがないときの確認 (いいえ → 変更なし、はい → 登録だけ削除)、無効のまま残ったサービスの再開の確認、他のフォルダーの Manager からの登録解除 (登録先のフォルダーを基準に判断)、旧版 (v1.1.9) の Service からの切り替え (旧形式のマニフェストを停止の間だけ保持して旧版に消させず、読んで新形式へ変換し、解除に失敗したときは登録を残す)。未確認: 取り外したドライブでの状態確認不能 (`Unknown`)、FAT32/exFAT。リリース前の必須事項: 更新手順の確認 (リリース準備で、一般的な表現で書く) |
| STEP 2 ① の実機確認 | ✅ 管理者権限の実機で確認済み (2026-12-01 20:45〜20:48)。exe を `4f65224` のビルドに差し替え、登録・実行: ETW は通常どおり開始し、約 1 秒で最初のイベントが届いた。新しい版になってから ALERT・ERROR は 0 件 (ETW の再起動・縮退なし)。EcoQoS の解除が働き、定期検証も修復 0 件。「サービス登録解除」→「サービス登録・実行」の順序も正常 (停止 → ETW 停止 → 「Registry policies removed」→「Service unregistered」→ 再登録後も ETW 開始)。ETW の開始・停止のテスト 6 件は、CI (ランナーは管理者) で実行・PASS (並列実行でも干渉なし)。Claude の確認: 非昇格の `debug` 起動で、アクセス拒否 (`StartTraceW` の status=5) のとき、11 分 40 秒の間に再試行が出ない。実機で再現できないもの (縮退から一時障害で戻る全体の結合、アクセス拒否の件数がヘルス JSON で 0 以外になること) は、判断の表のテストと `ProcessMonitor` のテストとコードの確認で補った。長時間の運用での観察 (ALERT が出ないこと) は、次の作業の機会にログで確かめる |
| STEP 2 ② のベースライン測定 | ✅ 2026-12-01 に実施 (配備先の Service、通常使用中)。待機時の CPU 0.37% (1 CPU に対して)、メモリ 12.3 MB (作業セット)・6.1 MB (プライベート)、ETW のイベント 毎秒 約 1,100 件。**強制 1 回の CPU は約 46〜55 ms で、その約 2/3 がスレッドの一覧の取得 (33 ms、A5)**。起動から撲滅まで: 1 プロセスの下限 約 340〜390 ms、30 プロセスを一度に起動すると p50 1.1〜1.3 秒・p99 約 2 秒。撲滅の速さ: 速い経路 4〜17 ms、直前の強制から 1 秒以内だと 1〜2 秒、スレッドの生成が伴わないと最大 5 秒。測定用のツールと結果は `.claude/measure/`・`.claude/plans/Step2b_Load_Baseline.md` (git 管理外)。Process Lasso との比較は未実施 (導入はユーザーの判断)。測定の道具の不備 (失敗や時間切れを数えない、起点が EcoQoS の設定) が分かったので、計画の測定 0 回目で、直した道具で測り直す |
| STEP 2 ② の実機確認 (合否) | ✅ 2026-12-03 03:19〜03:45 に通常の版 (`1e5d262`) を配備して測定し、全項目合格。設定 → 解除の p50/p99: スレッドあり 43 ms / 2,024 ms (上限 2,248)、30 プロセスの起動 (3 回の中央値) 195 / 213 ms (今の版は 1.9 / 2.8 秒)、1 プロセスの起動 10 / 215 ms (今の版は約 2.0 / 2.0 秒)、2 回付ける試行の 2 回目の p99 は約 0.6 秒以下。起動の CPU は 1 プロセスあたり約 1 ms 以下 (今の版は 63〜67 ms)。待機時の CPU 0.10〜0.11% (今の版 0.46%)、作業セット 8.0 MB (今の版 12.6 MB)。時間切れ・失敗・lost event・セッションの切れ目 0、ALERT・ERROR 0、ETW は低遅延の設定で開始。再現の 2 試行の p99 は PERSISTENT 528 ms・STABLE 152 ms (上限 1,200・400)。確かめ直しの違反のあと遅延検証が STABLE まで続くことをログで確認。1 回目 (2026-12-02、`7da6d80`) はスレッドありの p99 が 4,016 ms で不合格となり、原因を再現で確定して `1e5d262` で直した。測定の道具と結果は `.claude/measure/` (git 管理外) |
| STEP 2 ④ の実機確認 (合否) | ✅ 2026-12-03 08:13〜10:53 に通常の版 (`0627933`) を配備して測定。設定 → 解除の p99: STABLE のプロセス単位 31 ms、AGGRESSIVE の間 29 ms、スレッド単位 32 ms (今の版は外れない)、付与が 50/500 ms 遅れる 4 通り 92〜110 ms、二つの単位の順序 91・104 ms、30 個の同時 19〜79 ms (同時の 30 プロセスの起動も今の版と同じ)。救済 (イベントの無い付与) は追跡 120 個で最大 122 秒 (基準 160 秒)。下げた優先度は戻さない (想定違い 0)。ETW の取りこぼし 0。普段の使用 40 分: プロセス単位の持続 p99 52 ms (改修前 9,545 ms)、付いたままのスレッドの平均 0.0 本 (改修前 122.9)、Service の CPU 0.235%、`noq`・`setf`・`drop`・`efail` 0、ERROR 0。**待機時の CPU は基準 (今の版 +0.10 ポイント) をわずかに超えた** (同じ条件の 2 回ずつで +0.114、4 回ずつの平均で +0.106。0.11% → 0.22%)。ユーザーが超過を受け入れて先に進んだ (2026-12-03)。作業セットは同じ (8.1 MB)。タスク マネージャーの葉っぱ (効率モード) は、40 分の使用中に一度も見えなかった。Chrome に手で効率モードを付けると、0.5 秒以内に消えるか、まったく表示されない (ユーザーの確認。[ENG-3] の材料) |
| [ENG-3] フェーズと間隔の見直し | ✅ **完了** (`ac2d655`、2026-12-03)。測定で、待機時の CPU の増加は制御ループの起床の回数に比例し (1 回約 40〜140 µs、再確認の中身ではなく起床そのもの)、確かめ直しは普段の使用 40 分の約 7.2 万回で 1 回しか EcoQoS を見つけなかった。変更は確かめ直しの刻みだけ (`kPriorityRecheckTickMs` 100 → 200 ms。窓 1.2 秒は維持)。フェーズ (遅延検証の 6 段・3 段、PERSISTENT、Safety Net、周期スキャン) は、待機時の寄与が小さく控えとして要るので変えない。Gate1 PASS (Astra、2 往復、窓を 1.0 秒に縮める案は救済まで残るため撤回)、Gate2 PASS (2 往復)。**実機の合否** (2026-12-03 13:16〜): A p99 30 ms、付与が 50/500/1,100 ms 遅れる 6 通りの p99 165〜202 ms (基準 300)、救済は追跡 120 個で最大 102 秒 (基準 160)、時間切れ 0。待機時の制御ループの起床は毎秒約 8 → 約 4 回。ただし Service の CPU (正確なサイクル数) は 0.224% → 0.219% で、ばらつき (±0.03) の中で差を確かめられなかった。ユーザーが合格として push を選んだ。待機時 CPU の残り (ETW のスレッドの起床 毎秒 16〜19 回など) は別のタスク (バックログ [ENG-4]) |
| B4 Job Object の廃止 | ✅ **完了** (`b9c1f74`、2026-12-03)。計画の前の実機確認で、Job の仕組みが働いていないことを確かめた: 対象のハンドル (0x1200) には `AssignProcessToJobObject` に要る `PROCESS_SET_QUOTA`・`PROCESS_TERMINATE` がなく、割り当ては毎回 `ERROR_ACCESS_DENIED` で失敗し、作った Job はすぐ閉じていた (保存してあるログの Stats 185 行がすべて 0 jobs)。`SILENT_BREAKAWAY_OK` のため、入れたとしても子は Job の外で作られる。Job の作成・割り当て、5 秒ごとの Job の照会、`jobCs_` とそのロックの順序、DEBUG の Stats の jobs、トレースの job の段を削除した。停止は 8 ステップ。動作は変わらない。Gate1 PASS (Astra、1 往復)、Gate2 PASS (Sol、2 往復。minor 2 件は設計書の参照先と、前からあった図の誤記で、どちらも採用)。**実機の合否** (2026-12-03 14:36〜14:45): 追跡していない親 (WMI) から起動したルートは `[TRACK] [TARGET]`、`[JOB]` の行 0。子 (対象でない名前の写し `ulchild.exe`) は 10 個中 8 個が ETW の親 PID で追跡され、起動から解除まで最大 217 ms。各回の最初の 1 個は、ルートが追跡される 27 ms 前に起動したため ETW では取りこぼした (前からの競合。[ENG-2] に追記)。**計画の基準 (5 つすべて 1 秒以内) は満たしていない**。Claude が前からの競合と判断して push したが、本来はユーザーの判断を仰ぐべきだった。周期スキャンで拾われなかった理由は追加の測定で確かめた: スキャンは起動から 20 秒ごと (14:36:18・38・58 ごろ) で、子の 15 秒の待ちがその間に収まった。子の待ちを 45 秒にした 3 回 (子 9 個) では、ルートの追跡の 12 ms 前に起動した 1 個を、周期スキャンが 3.4 秒で拾った (ほかの 8 個は ETW で 18〜213 ms)。④ A は時間切れ 0・p99 35 ms。Stats に jobs なし。停止は Step 1〜8 (ShutdownWarnings=0)。ALERT・ERROR 0 |
| [ENG-2] 追跡の前に起動した子の取りこぼし | ✅ **完了** (`2f1a365`、2026-12-03)。親の起動の要求がまだキューにある (追跡の前) 間に親が起動した子を、ETW のコールバックがキューに入れず、周期スキャン (20 秒) まで EcoQoS が外れなかった (v1.1.4 で起動の処理をキューに移してから。v1.1.9 では子の名前に書いていたレジストリの除外で、見たことのある名前の子は隠れていた)。キューに入れてまだ処理を終えていない起動の要求を `pendingStarts_` に数え、親がそこにあれば子も入れる (`engine_logic::DecideProcessStart`・`DispatchProcessStart`)。DEBUG のログ `[TRACK] Early child:`・`[SCAN] Picked up:` を追加。Gate1 は 3 往復で上限終了 (指摘 6 件すべて採用、最後の修正は Codex 未確認)、Gate2 は 3 往復で PASS (Astra・xhigh。採用 4、反論 1 件は Codex 同意: EngineCore を動かすテストの口がないため取り出し処理の注記と実機で補う、保留 1 件は Codex 了承: 下の [ENG-5])。テスト 436 → 442。**実機の合否** (2026-12-03 16:12〜16:17、追跡していない親 (WMI) からハーネス): 今の版はルートの子 20 個中 4 個・子の孫 16 個中 8 個を取りこぼし 3〜19 秒 → 新しい版は 0 個、すべて 230 ms 以内。`Early child` は子 5・孫 8 (基準 3・5)、測定の子・孫をスキャンが拾った数 0、④ A p99 39 ms、ALERT・ERROR 0。孫の p50 は 29 → 207 ms に変わった (EcoQoS を付ける前に追跡できるようになり、200 ms の確認で外れるため)。ユーザーが合格とした |
| [ENG-6] 追跡の直後に付いた EcoQoS | ✅ **対応しない** (2026-12-03、コードは変えない)。追跡の約 5 秒間は、遅延検証のタイマー (200・950 ms・…) と優先度の低下のイベントだけで確認するため、優先度を下げずに EcoQoS だけを付けると最大で次のタイマーまで残る (ハーネスの孫の p50 が 29 → 207 ms)。実際の使用を perf-trace の版で測った (16:55〜17:00 と 17:02〜17:42): 追跡 214 個と 1,046 個で、タイマーの確認 (全段) と Safety Net が EcoQoS を見つけた回数は 0、EcoQoS が付いた 33 回はすべて優先度の低下と同時で ④ が外した (STEP 2 ④ の調査の 13 回と合わせ 46 回中 46 回)。ユーザーが、直さないことを選んだ。関連して、40 分の測定で子 4 個 (Claude Code が起動した bash 2・git 2) が周期スキャンで拾われた ([ENG-2] の残る限界とみられる。未調査) |
| [ENG-5]・[ENG-1] 一斉起動の残りと名前違いのリンク先 | ✅ **完了** (`7368785`・`bc97bdc`・`8f1ac08`、2026-12-03)。① CRITICAL の要求が 512 件を超えた残りを通知し直し、その回に終了の通知も処理する。② 名前の違うファイルへのリンクで登録した実体を、単独で起動しても追跡する (レジストリには書かない)。③ 同じ回の終了の処理で、親より先に受け付けた子が取りこぼされないようにした (親の追跡状態を要求に持たせ、削除した親の記録と対象の世代で判断)。テスト 442 → 464。Gate1 PASS (3 往復)、Gate2 は 3 往復で合意不成立 (残りの major は修正済み) → ユーザーの指示で 4 往復目を実施して PASS (指摘 14 件: 採用 11、保留 3 = 下の [ENG-7]・[ENG-8])。**実機の合否** (2026-12-03 19:58〜20:11): 修正前は実体の単独起動 5 回がすべて解除されず (再現) → 新版は 9〜209 ms で解除、起動済みの実体は設定の読み込み後に解除、別の場所の同名は追跡しない、実体の名前・パスのレジストリなし。30 プロセスの一斉起動 3 回の p50 215〜217 ms (従来と同じ)、終了後のハンドル数は元に戻る、待機時の制御ループの起床 毎秒 4.1 回 (従来と同じ)、ALERT・ERROR 0 |
| [ENG-4] 待機時 CPU (スキャンのプロセスの一覧) | ✅ **完了** (`068a5bb`、2026-12-04)。計画の前の測定 (管理者の xperf のトレース) で、待機時の Service の CPU 0.209% の内訳は、制御ループ 0.136% (その大半が `InitialScan` (20 秒) と 30 秒の控えのスキャンの Toolhelp のスナップショット)、ETW のスレッド 0.072% (毎秒約 16 回の起床、1 回約 44 µs)。一覧の取得は Toolhelp 5〜11 ms、`NtQuerySystemInformation` のクラス 5 は 2〜3 ms、クラス 252 (`SystemBasicProcessInformation`: PID・親 PID・名前だけ) は 0.1〜0.5 ms で、中身と順序は Toolhelp と同じ。4 つのスキャンの一覧をクラス 252 に替え、使えないときは自動で Toolhelp に戻す (`process_list.h/cpp`)。Windows 10 と Windows 11 26100.4770 より前は、最初の失敗で「使えない」と判断し、Service を再起動するまで Toolhelp を使う (メモリーだけに持ち、INI には書かない。ユーザーの決定)。配置が想定と違う一覧も同じ扱いで、ALERT を 1 回出す。バッファーが小さいときは 16 MB まで広げ、一時的な失敗・16 MB 超・メモリー不足はその回だけ Toolhelp。方式のログは `[SCAN] Process list: basic` などを 1 回 (その回だけ戻ったときは DEBUG)。配置の解析は `engine_logic::ParseBasicProcessList` (境界・名前の長さ・整列を検査) で、SDK の定義とコンパイル時に照合する。テスト 464 → 485。Gate1 PASS (Astra、2 往復、採用 3)、Gate2 PASS (Sol、3 往復、採用 7・反論 0・保留 0)。**実機の合否** (2026-12-03 22:55〜23:14、今の版と新しい版を交互に、起動から 90 秒後に 180 秒、正確なサイクル数): 今の版 0.2088%・0.2035% → 新しい版 0.1362%・0.1336% (平均 0.071 ポイント減、基準 0.03)。新しい版は起動ごとに `[SCAN] Process list: basic` を 1 回。2026-12-04 02:32 に、動いている対象を設定に加えると、そのルートと子を設定の読み込みのスキャンが拾い、子の EcoQoS は 309 ms で外れた。ALERT・ERROR 0。待機時の残り (ETW のスレッドの起床) は [ENG-9] で対応しないと決めた |
| [ENG-7] 長さ 257〜260 文字の実体のパスの解決 | ✅ **完了** (`7dfc87a`、2026-12-04)。`ResolveFinalPath` と `ResolveProcessPath` が `GetFinalPathNameByHandleW` の戻り値を `\\?\` 込みで `MAX_PATH` と比べ、通常表記で 257 文字以上の最終パスを解決できなかった (単体テストで 257〜260 文字が空になることを再現)。実機 (今の版、短いジャンクションで登録し実体から起動): 実体が 258 文字だと、実体のパスの PowerThrottling の記録が書かれず、追跡はファイル名の救済 (`filename fallback`) だった (256 文字では記録あり・パスの一致)。名前の違う実体の単独起動は追跡されないはず (シンボリックリンクに管理者権限が要るため未確認)。ジャンクションや 8.3 形式の短いパスから起動しても、`QueryFullProcessImageNameW` は長い実体の表記を返した。変更: 戻り値はバッファ (`MAX_PATH + 8`) に収まったかで判定し、上限 260 文字は接頭辞を除いたパスに当てる。`ResolveProcessPath` は `ResolveFinalPath` を呼ぶ。プロセスのパスの取得は 259 文字までのまま。テスト 485 → 488。Gate1 PASS (Astra、2 往復: 採用 1、反論 1 は Codex 同意 = 起動時の表記が違うプロセスは実機で作れない)、Gate2 PASS (Sol、3 往復: 設計書の上限の書き方 1 件を採用)。**実機の合否** (2026-12-04 04:36〜04:37): 256・258・259 文字 (実体から)、258 文字 (ジャンクションから)、258・259 文字 (8.3 形式の短いパスから) の 6 回とも、実体のパスの記録が実行中と設定の読み込みのあとにあり、パスの一致で追跡 (`filename fallback` なし)、子の EcoQoS は 21〜228 ms で解除、ALERT・ERROR 0 |
| [ENG-8] 設定の読み込みと親の終了が重なったときの子の取りこぼし | ✅ **完了** (`e1a1bb1`、2026-12-04)。① 設定の読み込みは、INI の更新時刻が変わるたびに (ログの設定や Manager のウィンドウの保存だけでも) 対象の世代を進め、削除した親の記録を消していた → 照合の集合 (`engine_logic::TargetMatchSets`) が前後で変わったときだけにした。DEBUG の `[CONFIG] Reloaded:` に `(targets unchanged)`。`CleanupRemovedTargets` とスキャンは今までどおり毎回。② コールバックが世代と追跡中の親を別々に読んでいた → `trackedCs_` の下で組で読む (`engine_logic::ReadProcessStart`、テストと共有)。世代は追跡の解除の後に `trackedCs_` の下で進める。数 ms の窓の取りこぼしなので、テストのモデルで再現 (直す前のモデル・旧い読み順で失敗を確認)。テスト 488 → 493。Gate1 は 3 往復の上限で終了 (第 4 版で方式を見直し、対象が変わらない読み込みの判定し直しは [ENG-10] へ。修正は Codex 未確認)、Gate2 PASS (Astra xhigh、2 往復: 採用 2、保留 1 = R1-3 を [ENG-10] へ、Codex 了承)。**実機の合否** (2026-12-04 05:29・05:31): 更新時刻だけの読み込み (名前の対象だけ、パス指定の対象あり、ログの設定の変更) で `(targets unchanged)`、対象を加える・外す読み込みでは出ない。実行中のルートを対象に加えると子 2 つと一緒に追跡、外すとルートが外れる (`Removed 1`)。親が終わった子の `Removed 1`、パス指定の対象ありの `Removed 23〜24` と追跡し直しは前の版と同じ ([ENG-10])。ALERT・ERROR 0 |
| [ENG-10] 設定の読み込みで、対象のままのプロセスの追跡が外れる | ✅ **完了** (`6ddf9bb`、2026-12-04)。設定の読み込みのたびに (Manager のウィンドウの位置の保存だけでも) `CleanupRemovedTargets` が「親が今表にあるか」で判定し直し、親が終了した子とファイル名の救済で追跡したルートを外していた (以後 EcoQoS が外れない。計画の前の実機で再現)。パスの対象があると名前の対象のルートも毎回外れて追跡し直していた。→ 各追跡中プロセスに系譜 (`engine_logic::Lineage`: 自身と追跡の時点の祖先の名前とパス) を持たせ、系譜か本人の今の姿が今の対象に当たれば残す。ETW の子は子とした根拠と同じ条件で親の系譜を継ぐ (`ChildAncestorLineage`)、削除した親の記録も系譜を持つ、全スキャンはルートと子孫を集めてから系譜を求めて登録する (`ScanAncestorLineages`。追跡中のパスのルートからも辿る)、30 秒の控えの走査は追跡中の親の系譜を継ぐ、Safety Net が後から解決したパスを本人の系譜に足す。テスト 493 → 507。Gate1 は 3 往復の上限で終了 (第 4 版は Codex 未確認。反論 1 = PID の再利用 → [ENG-12])、Gate2 も 3 往復の上限で終了 (製品コードの major は r3 で解消、最後の設計書の言い回し 2 件は Codex 未確認。保留 1 = Win32 部分の自動テスト、Codex 了承)。**実機の合否** (2026-12-04 09:20〜09:41): 対象を変えない読み込みで、親が終了した子・ファイル名の救済のルートが外れず、読み込み後も付けた EcoQoS が 0.4 秒で外れる (前は 15 秒の間外れなかった)。パスの対象ありの読み込みで `Removed` が出ない。対象を外すとその系統だけが同じ回に外れる (`Removed 1`・`2`、外れた子は EcoQoS を外さない)。実行中のルートを対象に加えると、ルートと子を拾い 8.3 秒で外れた。待機時の CPU (名前とパスの対象、待機中の子あり、旧・新・旧・新): 0.128%・0.044%・0.143%・0.140% (増加なし。2 回目の新の値が低い理由は未確認)。ALERT・ERROR 0 |
| [ENG-11] 親がすぐ終了したときの子の取りこぼし | ✅ **完了** (`b51c679`、2026-12-04)。計画の前の実機で原因を確定: 対象のルートは子を作って約 5 ms で終了し、終了の処理ですぐ表から外れる。子の ETW の起動の通知は約 20 ms 遅れて届くので、コールバックの時点で親が追跡中でも処理待ちでもなく、子を追跡しなかった (何も続けずに終了するルートで 20 回中 12〜15 回。ルートが 1 秒残れば 0。ルートのハンドルを測定側が持たなくてもルートは毎回追跡)。対象でない子はどの走査も拾わないので、以後 EcoQoS が外れなかった。→ 終了で外した追跡中のプロセスを 3 秒間「終了した親」として残す (`engine_logic::ExitedParents`、最大 256 件。ハンドルを持つので PID は再利用されない。表から外すのと同じ `trackedCs_` の保持の中で残す)。コールバックと要求の処理の親の読み取りだけが見る。動いたままの追い出しは残さない。記録のある終了済みのプロセスは追跡し直さない (`IsTrackedOrExited`)。照合の集合が変わる読み込みでは系譜で絞る。期限切れは定期処理で外す (起床は増やさない)。DEBUG の `[TRACK] Child of exited parent:`。テスト 507 → 517。Gate1 PASS (Astra xhigh、1 往復。1 回目は Codex の利用上限で中断し再実行。採用 2)、Gate2 PASS (Astra xhigh、3 往復: 採用 5)。**実機の合否** (2026-12-04 14:21〜14:55): 取りこぼし 0 (すぐ終了 30 回・短い処理を挟む 10 回・ルートのハンドルを持たない 20 回・パスの対象あり 10 回)、EcoQoS は 0.6〜0.8 秒で解除。[ENG-10] の確認は前と同じ結果。待機時の CPU (旧・新・旧・新) 0.076%・0.073%・0.076%・0.094% (平均 +0.007 ポイント)。ハンドル数 (対象を 300 回起動・終了): 1 回目は 15 秒後に +13 (基準 +10) で、30 秒後も +17。測り直しでは 5 秒後に起動前より少ない値に戻り、対象でない名前の起動でも同じ増え方だった。ユーザーの判断で commit (旧版との比較はしていない)。ALERT・ERROR 0 |
| [ENG-12] PID の再利用による親子の取り違え | ✅ **完了** (`8fc3829`、2026-12-04)。プロセスの一覧の親 PID は、親が終了して PID が再利用されると、後から起動した別のプロセスを指す。走査はそれを子孫と見て追跡し、本人の登録を外しても追跡し続けた (計画の前に実機で再現: コンソールのない親が子を残して終了すると、65 回の起動で PID が再利用された)。→ 一覧の各項目に生成の順 (`ListedProcess::birthOrder`: 基本の一覧は通し番号、Toolhelp の一覧は生成時刻) を持たせ、子より後に生成された親へのリンクを落とす (`engine_logic::DropReusedParentLinks`、`ListForScan`)。順が不明・同じ・親が一覧にないときは残す。テスト 517 → 524。Gate1 PASS (Astra high の後、Sol xhigh で 2 往復。採用 3・反論 1・保留 1)、Gate2 PASS (Sol high、1 往復: 反論 1、保留 1)。**実機の合否** (2026-12-04 17:28〜17:36、旧・新): 再利用された PID を対象にしても残ったプロセスを追跡しない (旧は追跡)、残ったプロセス自身の登録を外すと追跡をやめる (旧は続く)、本当の子は追跡する。ERROR 0。ALERT は旧・新とも 1 件 (`ETW: Events lost in 2 checks in a row`。ETW が以前の設定に戻った。今回の差分は ETW に触れない。測定の大量起動が原因ではないことを [ENG-13] の測定で確かめた)。基準 (ALERT 0) から外れたが、ユーザーの判断で commit。CI 成功。実機で通したのは基本の一覧の経路だけ (Toolhelp は単体テスト)。制限: Toolhelp の一覧では、取得と生成時刻の読み取りの間に PID が入れ替わると見分けられない |
| [ENG-9] 待機時 CPU の残り (ETW のスレッドの起床) | ✅ **対応しない** (2026-12-04、ユーザー決定、コードは変えない)。待機時の Service の CPU は論理 CPU 1 個の約 0.13% (PC 全体で約 0.008%)。内訳は ETW のスレッド約 0.07% (毎秒約 16 回の起床、25 ms の flush)、制御ループ約 0.06%。減らす案は、flush を 100 ms にする (見込み 0.03〜0.04 ポイント減、起動と再付与の検出が最大約 75 ms 遅れる) と、控えの走査などの間隔を延ばす (最大 0.06 ポイント、取りこぼしの回収が遅れる) で、どちらも体感できない減り方のために撲滅の速さを下げるので採らない。先に [ENG-13] (起動直後の取りこぼしで以前の設定に戻る) を調べる |
| 段階 1 (Engine) のゲート | ✅ **完了** (2026-12-05 ユーザー承認)。Engine 全体の整合性を Claude と Codex がそれぞれ評価し (7 つの観点すべて良好)、v1.1.9 との比較表を添えた。比較は同じ PC で交互に 2 回ずつ (87f74fc、`.claude/measure/results/gate_ab_20261205_104505`): 撲滅の速さ p50 1,084/1,112 → 26/26 ms、1 個ずつの起動の捕捉 2,011 → 28 ms、30 個の同時起動 1,138〜1,543 → 214〜222 ms、同時起動の処理の負荷 49〜55 → 0〜2.1 ms/プロセス、メモリ 11.8/11.4 → 8.2/7.8 MB、待機時の負荷 0.098%/0.078% → 0.104%/0.052% (同等)、ハンドル 104 → 114 (両回とも +10、長時間の傾向は 24 時間の運転で見る)、停止・後始末・ERROR は同等。後退なし。xreview: 全体の評価 3 往復で PASS (監査の指摘 6 件は下の 2 件で直し、比較表の 1 件は測り直して直した)。記録は `.claude/reviews/2026-12-04_engine-gate/` |
| 監査の後の修正 (段階 1 のゲート) | ✅ **完了** (2026-12-05)。`1fba6ef`: 周期の走査の起点に追跡中のプロセスを加えた (ランチャーが終わった後の孫も拾う)、積めなかった遅延検証の要求を Safety Net で回収、設計書 §9.4。`87f74fc`: Service は、Service のプログラムと同じように守られていない設定ファイル (と移行する旧 JSON) を使わず、前の設定のまま ERROR を出す。Manager はそのような設定を表示するが保存しない。全体の保存は、読んだ後に変わった INI を上書きしない。保存したファイルの所有者は Administrators、整合性ラベルは元のまま。フォルダーの権限の変更を監視し、直った INI を読み直す。旧形式のマニフェストも同じ比較で判定。Gate2 は 2 件とも PASS (87f74fc は 4 往復。終盤はまれな構成への対策に偏り、Codex のクレジットを使いすぎた反省から、以後は「通常の利用でまず起きず重大でもない改修は直す前にユーザーに確認」「3 往復目と 100 クレジット超の前に確認」)。実機 (settings_probe): 今の配備と同じ権限で正常、守られた配置で弱い INI を使わず、直すと読み直す。CI 成功 |
| 段階 2 (UI/UX) | 🔄 **実装・レビュー・測定の済んだ分を commit 済み** (2026-12-07)。Manager の画面を案C (承認済みの試作) に合わせた: C1 ライブログ (平易な文、ON/OFF、1 分ごとの回数の行)、C2 対象プロセス欄 (行ごとのスイッチ、実行中の数、追加欄の候補、並べ替え)、C3・C4 状態の帯・フッター・描いたタイトルバーとメニュー・配色 (UnLeaf 標準 / Windows に合わせる)、C5 文字の大きさと見た目、性能の直し (ライブログのタイマーは行が届いたときだけ、`IsDialogMessage` はキーボードのときだけ、実行中の数と候補は Service と同じ軽いプロセスの一覧)、明るい配色のライブログ。Manager のコードは非公開 (`src/manager/`)。公開側の commit: `b10fe86` (設定ファイルの `[Manager] Theme` と対象の並べ替え `MoveTarget`)、`41b19c8` (`SystemBasicProcessQuery()`。Manager も軽いプロセスの一覧を使う。Service の動きは変わらない)。管理者の測定 (元の版 26272f0 と交互に 2 回ずつ、2026-12-07): 待機時の CPU 画面 0.755 → 0.104 %・トレイ 0.443 → 0.091 %、ログ 200 行/秒 2.31 → 1.64 %、20,000 行の一気書き 460 → 305 ms、メモリーは +4 % 以内、GDI 65・USER 36。起動の上限は 80 → 100 ms にユーザーが改めた (2026-12-07)。そのあと起動を縮めた (2026-12-07): トレイアイコンとツールチップは最初の描画の後、候補の窓は初めて開くときに作り、普通の起動では描いてから活性化する (起動元の最小化・最大化の指定は従来どおり)。窓が見えるまで、管理者で 94.8 → 77.3 ms (元の版 26272f0 の 78 ms と同じ水準)、最初の描画が終わるまで 127.9 → 79.7 ms (非管理者)。次: 段階 3 (リリース) |
| 段階 3 (リリース) C7 IPC の強化 | ✅ **完了** (2026-12-07。`a808ab2` 使っていない IPC のコマンド `CMD_SET_LOG_ENABLED` (10) と `PersistLogEnabled`・`PatchLogEnabled` を削除 (10 は予約、未知のコマンドとして扱う)、`77db9b4` IPC のパイプの扱いを強化 (接続・読み込み・書き込みの待ちを `pipe_io` にまとめ、期限と停止での打ち切り、打ち切りでは取り消しの完了を待つ。応答の書き込みに期限、`FlushFileBuffers` なし。トークンは Service の資格で開く)、`acba97e` 設計書 §8 など)。Manager 側も対応 (非公開)。実機: 画面・停止・開始・登録解除・再登録の後の再接続をユーザーが確認。今の版 (0d63987) と交互に 2 回ずつ (`.claude/measure/results/c7_ab_20261207_185300`): Service の停止 255・257 → 254・271 ms、待機時の CPU 0.110・0.145 → 0.196・0.143 % (1 回目の差は対象の動きによるゆらぎ、2 回目は同じ)、ハンドル 305〜317 → 308〜314、Manager の待機時の CPU は測定の分解能 (0.026 %) の範囲、IPC の ALERT・ERROR 0 件。次: B8 (インストール先のフォルダーの権限) |
| 段階 3 (リリース) B8 インストール先のフォルダーの権限 | ✅ **完了** (2026-12-07)。Manager 側 (非公開) で、管理者の Manager の起動時と「サービス登録・実行」の前に、登録先のフォルダーの権限を確かめて整える (窓は出さない。直せない置き場所は ALERT のログ)。公開側: `file_utils` がフォルダーと開いたハンドルのセキュリティを読む、マニフェストを使うかの判定を `manifest::RefusalReason()` にまとめた (動きは同じ)、`UnLeafConfig::ReadTargetsOf()` (パスで指定した INI の対象だけを読む)。実機: 登録・開始・登録解除をユーザーが確認 (2026-12-07)。判定と整える処理の時間は 1〜4 ms (管理者のテスト)。 |
| 段階 3 (リリース) 実機の総合確認 | ✅ **完了** (2026-12-09 ユーザー判定)。v1.1.9 からの更新 (通常の停止のあと、および異常終了で旧形式のマニフェストが残った状態から。新しい形式への変換をログで確認)、停止と開始の繰り返しと再起動、OS の再起動とシャットダウン (高速スタートアップ)、26 時間の連続運転はすべて ERROR 0・説明のつかない ALERT 0。CPU は平均 0.14%、ハンドルは追跡するプロセス数に比例 (傾き +0.04/時)。プライベートメモリの傾きは +0.065 MB/時で基準 (+0.05) を超えたが、増えたのは最初の 11 時間で (2.2 → 3.8 MB)、その後 15 時間は横ばい。短命のプロセス 3 万件超を処理しても増え続けないことを確認し、合格とした。次: リリースの準備 (指示があったとき) |
| Manager のライブログの改善 (非公開側) | ✅ **完了** (2026-12-09、実機で確認)。Manager 自身が書く行がライブログに 2 回出る不具合を直し、置き場所の案内の行は、選んだ言語の短い文で「情報」として出すようにした (ログのファイルは変えない)。テスト 6 件追加 (700 件中 失敗 0、SKIP 24)。第三者レビューは未実施 (利用できるモデルがないため、ユーザーの判断) |
| [ENG-13] ETW の取りこぼしで、以前の設定に戻りやすい | ✅ **完了** (`ffe7b2f`、2026-12-04)。控え 4 は、30 秒ごとの確認でセッションの `EventsLost` か `RealTimeBuffersLost` が 2 回続けて増えると、Service の再起動まで以前の設定 (配信が約 1 秒遅い) に切り替えていた。計画の前の測定: 開発 PC の取りこぼしは 16:59〜18:08 の約 70 分だけで (その間に控え 4 が 7 回発動)、Windows のイベントログ (Kernel-EventTracing/Admin の ID 1) で、受け手のいないリアルタイムのセッション `Admin_PS_Provider` (UnLeaf と同じ Microsoft-Windows-Kernel-Process を記録。作成元は不明で、UnLeaf のものではない。完全な再起動の後も作り直されている) のバックアップのファイルが満杯だった時間帯と一致した。その時間帯に同じ物差し (`EventsLost`) で比べると、以前の設定も同じ程度に取りこぼした (30 秒で 0〜796 件、低遅延は 193〜706 件)。`RealTimeBuffersLost` は常に 0、バッファは 8 個のまま。時間帯の外では 5 つの設定を並べて計 80 分、すべて 0 件。同じ設定の受け手のいないセッションを 6 分作っても再現しなかった (原因は特定していない)。→ 以前の設定に切り替えるのは `RealTimeBuffersLost` が 2 回続けて増えたときだけにし、`EventsLost` だけのときは切り替えずに、取りこぼしの始まりと止まりを INFO で 1 行ずつ記録する (切り替えない回だけ)。`UpdateEtwLostTrend` は `EtwLossStep` を返す。実機: 低遅延のまま 10 分、ALERT・ERROR 0、対象と子を検出し子の EcoQoS が 286 ms で外れた。取りこぼしの経路は単体テストで判定 (次に取りこぼしの時間帯が来たら、INFO の 2 行と低遅延のままをログで確かめる)。xreview: Gate1 PASS (1 往復、minor 4 件をすべて採用)、Gate2 PASS (2 往復、major 1・minor 1 を採用)。CI は `ffe7b2f` で成功、公開のみの構成で 494 件すべて PASS |
| ② の未確認事項 | Manager での確認 (空白や括弧を含む名前の追加・削除・切り替え、失敗のメッセージ、256〜260 文字のパス、長いパスの項目の操作、起動時の診断のログ) は、ユーザーに手順を依頼中。2026-11-30 の 1 回目は、配備先の exe が ① の版のままだったため無効 (差し替えの手順の書き忘れ)。その確認で、259 文字の名前で Service が起動のたびに落ちる既存の不具合が見つかり、`25b3683` で修正した |
| 改修の合間の修正 (2026-11-30) | `25b3683`: 名前やパスを固定長のバッファに書くログ出力 (`swprintf_s`) が、長い名前やパスで Service を強制終了させていた (`0xC0000409`)。`_snwprintf_s(_TRUNCATE)` に統一し、統計の PERSISTENT の一覧は `engine_logic::FormatPersistentList` で長さを抑えて作る。`975aa08`: 置き換えたファイルの DACL から、Windows のバージョンによって自動継承のフラグが落ちていた (① 以降、main の CI がこのテストで失敗していた)。保護のない DACL は明示的な ACE だけを名前で付けて OS に継承を計算させ、元と一致した場合だけ使う。一致しなければ元の ACE をそのまま書く。どちらも Gate1・Gate2 を 2 往復ずつで PASS。CI は `975aa08` で成功に戻った |
| ビルド (Service / Manager / Tests) | ✅ 警告ゼロ Release (2026-12-07、B8 の公開分と非公開の Manager。トレースの構成 `UNLEAF_PERF_TRACE=ON` もビルド可) |
| ユニットテスト | ✅ 694 件中 失敗 0 (SKIP 24 件は管理者が要るもの。管理者の権限でも別に実行し、すべて成功) (2026-12-07、B8。内部の構成で、Manager のテストを含む)。その前は 658 件中 失敗 0 (2026-12-07、C7) |
| 実機配備 (`C:\tools\自作アプリ\UnLeaf`) | ✅ Service と Manager は B8 の版 (2026-12-08 の実機の総合確認で動作中。控えは配備フォルダーの `*.bak-b8`)。その前は C7 の版 (`*.bak-c7`) |
| 配布ページ / 導線 | ✅ neomusha.com の配布ページ (`https://www.neomusha.com/posts/unleaf/`) は v1.1.9 反映済み (neomusha-blog `a1f72d6` / `febc107`)。2026-11-26 に GitHub の Website 欄を同 URL に設定し、README.md / README_EN.md 冒頭にリンクを追加 (`b509ff3`)。neomusha.com 運用セッションからの依頼 (被リンク確保が目的) で対応済み・報告済み |
| Incident #2/#3 + 2026-08〜09 クラッシュ | ✅ 根本原因確定・v1.1.8 で修正リリース済み (`InitialScan` の親 PID 循環 → 無限再帰)。循環が実機で再発していないため、実機での実証は未了。詳細は §8 |
| ETW 停止 (`DEGRADED_ETW`) — 孤児 ETW セッション | ✅ 根本原因確定・v1.1.8 で恒久対策リリース済み (`CleanupOrphanedSessions`)。次に孤児が発生した際の実機での自動解消は未確認。詳細は §8 |
| Manager ライブログ表示 | ✅ 表示ポリシー (v1.1.8) + DEBUG 常時表示 (v1.1.9)。`UnLeaf.log` は全件保持。詳細は §10-B |
| 開発プロセス: 第三者AIレビュー | ✅ 2026-11-29 運用開始。計画とコード差分を OpenAI Codex が独立してレビューし、Claude と Codex の双方が OK したものだけをユーザーに提示する (CLAUDE.md にルール化済み)。詳細は §10-D |

> 実装履歴は §7、リリース履歴・手順は §9 を参照。

### ドキュメント状態 (2026-12-07 更新)

| ファイル | 状態 |
|---------|------|
| `docs/Engine_Specification.md` | ✅ 最新 (ヘッダは v1.1.9・2026-10-01 のまま。2026-12-05 に、監査の後の修正を §9.2 (監視の対象に権限の変更)・§9.4・§9.5・§9.6.1〜§9.6.5 (設定ファイルの信頼の判定、保存の確認)・§10.4・§12.6 と変更履歴の「未リリース」に反映。① を §9.5・§9.6・§14.2 など、② を §9.1・§10.4・§17.3 などに反映、③ を §10 (v6)・§12.4・§14・§17.3・付録 C/D、④ を付録 B (GET_STATUS) と §10、STEP 2 ① を §7.3・§7.5・§12.8・§12.9・§13・§14・§15.1〜§15.4・定数表に反映、子プロセスのレジストリの修正を §9.3・§10.2・§10.5・§10.6・§12.4・§12.6 に反映、STEP 2 ② を §3・§4・§5・§11.7・§12.7・§13・付録 A に反映し、変更履歴の「未リリース」の項に記載 (STEP 2 ① はコミットごとに 3 つの項))。STEP 2 ④ を §2・§3.4・§4.3・§5.2・§6.2・§7・§12・§13.5・付録 A と変更履歴の「未リリース」に反映。B4 で §16 を廃止の記録に置き換え、§12.8 (停止は 8 ステップ)・§14.3 (ロックの順序) などから Job を削除。[ENG-2] を §3・§4.3.1・§12.7 (処理待ちの親、読む順序、DEBUG のログ、残る制限)・§12.10・§13.5・§14.1 に反映。[ENG-4] を §12.10 (プロセスの一覧の取得)、DEGRADED の説明、engine_logic の表、変更履歴の「未リリース」に反映。[ENG-7] を §10.5 (ファイル I/O: 長さの上限 2 つ) と変更履歴の「未リリース」に反映。[ENG-8] を §4.3.1 (世代と記録の扱い、残る制限)・§9.3 (読み込みの流れ)・§12.7 (コールバックの読みの順)・§14.1・engine_logic の表・変更履歴の「未リリース」に反映。[ENG-10] で §9.4 を系譜による判定に書き直し (動き・以前の挙動・残る制限)、§4.3.1・§9.3・§12.4・§12.7・§12.10 (集めてから登録する)・§14.1・engine_logic の表・変更履歴の「未リリース」に反映。[ENG-11] を §4.3.1 (終了した親の猶予)・§4.3.2・§9.4・§12.4 (入口の確認)・§12.5 (外し方の図と設計制約を実装に合わせた)・§12.7・定数表 (A.5)・engine_logic の表・変更履歴の「未リリース」に反映。C7 (2026-12-07) を §2.2 (`pipe_io`)・§8.1〜§8.3・§9.6.4・§11.3・§14.2・§17.2・付録 A/B (10 は予約) と変更履歴の「未リリース」に反映。B8 (2026-12-07) を §9.6.3 (`ReadTargetsOf`)・§9.6.5 (`ReadFileSecurityOf`・`ReadFileSecurityOfHandle`)・§10.4 (`manifest::RefusalReason`) と変更履歴の「未リリース」に反映 |
| `docs/Manager_Specification.md` | ✅ 最新 (2026-12-07。ヘッダは v1.1.9 のまま。段階 2 の C1〜C5・性能の直し・明るい配色のライブログ・起動の短縮を変更履歴の「未リリース」#13〜#19 と各節に反映。C7 の Manager 側を §6.2・§6.3・§12 と #20 に反映。B8 を §10.0・§10.2・§12 と #21 に反映。.gitignore 対象) |
| `docs/UI_RULES.md` | ✅ 段階 2 の規則 (配色、メニュー、ライブログ、レイアウト) を反映 (2026-12-07。.gitignore 対象) |
| `docs/GitHub_CI_Operation.md` | §10「リリース手順テンプレート」を 2026-11-26 に追加 (コミット→タグ→push→ZIP→`gh release create`)。最終更新日も 2026-11-26 に更新 (Version は v1.1.0 のまま) |
| `README.md` / `README_EN.md` | ✅ 公開版 v1.1.9 の説明として最新 (配布ページリンク追加済み)。「UnLeaf が変更するレジストリ」の表は、子プロセスのレジストリの修正 (`d80f710`) に合わせて、リリースのときに直す |
| `CHANGELOG.md` | ✅ 最新 (v1.1.9・2026-10-01) |
| `release.md` | ✅ 公開済み v1.1.9 Release 本文と同期 (SHA-256 実値・最新スクリーンショット反映。差分は末尾の空行のみ) |

---

## 3. アーキテクチャ概要 (安定・変更不要)

### Service (UnLeaf_Service.exe)

イベント駆動 3 スレッド構成:

| スレッド | ブロッキング方式 |
|---------|----------------|
| EngineControlLoop | `WaitForMultipleObjects(5 handles, INFINITE)` |
| ETW ConsumerThread | `ProcessTrace()` |
| IPC ServerThread | `ConnectNamedPipe()` |

WFMO 待機ハンドル: `stopEvent_` / `configChangeHandle_` / `safetyNetTimer_` / `enforcementRequestEvent_` / `hWakeupEvent_`

3フェーズ適応制御: AGGRESSIVE (即時 + 遅延検証 3 回) → STABLE (イベント駆動のみ) → PERSISTENT (5s SET + ETW ブースト)

### Manager (UnLeaf_Manager.exe)

2 スレッド構成:

| スレッド | ブロッキング方式 |
|---------|----------------|
| UI スレッド (メイン) | `GetMessage()` |
| logThread_ | `WaitForSingleObject(logWakeEvent_, 50ms)` |

IPC レート制御: WM_TIMER (1s) → 3 秒ゲート → `PostMessage(WM_IPC_REFRESH)`

---

## 4. ソースファイル構成

```
src/
├── common/                  (公開・Service/Manager 共通)
│   ├── types.h              VERSION 定数 (L"1.1.9"), ServiceState enum, CriticalSection, CanonicalizePath, NormalizePath, FoldCase (名前とパスの大文字小文字をレジストリと同じ規則で比べる), ResolveFinalPath, 対象の検証 (IsValidProcessName / IsValidTargetEntry / IsIniSafeTargetKey)
│   ├── logger.h/cpp         LightweightLogger (100KB ローテーション)
│   ├── config.h/cpp         UnLeafConfig (INI パーサ, [Manager] WindowX/…/Language/LogColumnOrder の永続化。Service/Manager 両プロセスが使用)。保存はアトミック + Global\UnLeafConfigSave で直列化、読めない・壊れたファイルでは保存を停止、Service は PersistLogEnabled で LogEnabled の行だけを書く
│   ├── file_utils.h/cpp     WriteFileAtomically (一時ファイル + ハンドル経由のリネーム、DACL 維持または指定、任意でリネーム後のフラッシュ) / ReadWholeFile (書き込み中は Retry) / ボリュームの ACL 対応の判定、書き込める主体の取得
│   ├── crash_handler.h/cpp  SetUnhandledExceptionFilter + MiniDumpWriteDump ([Logging] CrashDump=1 時のみ)
│   ├── registry_manager.h/cpp RegistryPolicyManager v6 (IFEO/PT split, 所有の記録 (元の値・作ったキー) の先行記録と値だけの復元, UTF-8 の新形式マニフェスト + 保護された DACL, per-entry state machine, lock-free pending queue, proactive reconciliation)
│   ├── scoped_handle.h      ScopedHandle / ScopedSCMHandle / WaitHandle RAII
│   ├── security.h
│   └── win_string_utils.h/cpp unleaf::Utf8ToWide / WideToUtf8
├── engine/                  (公開)
│   ├── engine_policy.h      EnginePolicy 構造体 (タイミング定数集約、デフォルト値付き)
│   ├── engine_logic.h       純粋 C++ 決定ロジック (Win32 依存なし)
│   └── engine_logic.cpp     IsTargetProcess / IsCacheValid / ShouldExitPersistent 等
├── service/                 (公開)
│   ├── engine_core.h/cpp    EngineCore (WFMO ループ, 3フェーズ制御, SetEvent責務分離, スピン検知, CanonicalizePath, プロアクティブポリシー)
│   ├── process_list.h/cpp   スキャンのプロセスの一覧 (SystemBasicProcessInformation、使えないときは Toolhelp)
│   ├── process_monitor.h/cpp ETW セッション管理 (CleanupOrphanedSessions を含む)
│   ├── ipc_server.h/cpp     Named Pipe サーバー (DACL: SYSTEM + Admins)
│   ├── pipe_io.h/cpp        パイプの作成と、期限・停止つきの接続・読み込み・書き込みの待ち
│   └── main.cpp / service_main.h/cpp  SCM エントリーポイント
└── manager/                 (非公開・.gitignore 対象)
    ├── main_window.h/cpp    Win32 GUI (ダークテーマ固定, GDI+, 仮想 ListView ライブログ)
    ├── menu_bar.h/cpp      メニューバー (File > 終了、設定 > 言語)
    ├── strings.h/cpp        UI 文字列 i18n (日英)。言語設定は UnLeafConfig 経由で UnLeaf.ini に保存
    ├── generated/strings_data.h  resources/strings/strings_{ja,en}.json から scripts/gen_strings.ps1 で生成 (48 キー)
    ├── log_engine.h/cpp     LogQueue / LogEngine (logThread_ ドライバ)
    ├── log_display_policy.h ライブログ表示ポリシー (表示のみの絞り込み)
    ├── ipc_client.h/cpp     Named Pipe クライアント (要求ごとに接続)
    ├── service_controller.h/cpp SCM 操作 (SCM Recovery Actions 設定を含む。登録の読み取りと、開始の種類の変更を含む)
    ├── service_registration.h/cpp サービス登録まわりの判定と、旧形式マニフェストの保持 (サービスの API は使わない。ユニットテストの対象)
    ├── resource.h
    └── main.cpp             WinMain (管理者権限昇格, GDI+ 初期化)

resources/
├── version.h                UNLEAF_VER_MAJOR/MINOR/PATCH/BUILD (app.rc / service.rc 共有。VERSION と同時に更新)
├── service.rc               (公開) / app.rc (非公開)
└── UnLeaf_Manager.manifest, app_icon.ico, strings/
```

---

## 5. 主要定数 (engine_core.h)

| 定数 | 値 | 説明 |
|------|-----|------|
| `SAFETY_NET_INTERVAL` | 10,000 ms | Safety Net タイマー |
| `PERSISTENT_ENFORCE_INTERVAL` | 5,000 ms | PERSISTENT エンフォース間隔 |
| `PERSISTENT_CLEAN_THRESHOLD` | 60,000 ms | PERSISTENT → STABLE 復帰条件 |
| `LIVENESS_CHECK_INTERVAL` | 60,000 ms | ゾンビプロセス検出間隔 |
| `SUPPRESSION_CLEANUP_INTERVAL` | 60,000 ms | errorLogSuppression_ TTL クリーンアップ |
| `SUPPRESSION_TTL` | 300,000 ms | エラーログ抑制エントリ生存時間 |
| `SUPPRESSION_MAX_SIZE` | 2,000 | errorLogSuppression_ 緊急キャップ |
| `POLICY_CACHE_MAX_SIZE` | 1,024 | policyCacheMap_ LRU キャッシュ上限 |
| `POLICY_VERIFY_INTERVAL_MS` | 1,800,000 ms | VerifyAndRepair 実行間隔 (30分) |
| `MEM_LOG_INTERVAL_SHORT` | 10,000 ms | [MEM] ログ間隔 (起動後 30 分以内) |
| `MEM_LOG_INTERVAL_LONG` | 60,000 ms | [MEM] ログ間隔 (起動後 30 分以降) |
| `MEM_LOG_WARMUP_MS` | 1,800,000 ms | [MEM] ウォームアップ期間 (30 分) |
| `DIAG_LOG_INTERVAL_MS` | 30,000 (Debug) / 120,000 (Release) ms | [DIAG] ダンプ間隔 |
| `ETW_STABLE_RATE_LIMIT` | 200 ms | STABLE ETW レートリミット |
| `ECOQOS_CACHE_DURATION` | 100 ms | EcoQoS キャッシュ TTL |
| `ENFORCEMENT_QUEUE_SOFT_LIMIT` | 4,096 | NON-CRITICAL キュー個別上限 (§9.14-A) |
| `ENFORCEMENT_QUEUE_HARD_LIMIT` | 8,192 | CRITICAL キュー個別上限 (§9.14-A) |
| `ENFORCEMENT_QUEUE_TOTAL_LIMIT` | 8,192 | 2キュー合計絶対上限 (§9.14-A) |
| `ENFORCEMENT_CRITICAL_PER_TICK` | 512 | 1 tick あたり CRITICAL 処理上限 (§9.14-A) |
| `MAX_SAFETY_SCAN_PER_TICK` | 64 | SafetyNet ラウンドロビン 1 tick スキャン上限 (§9.14-E) |
| `SAFETY_SCAN_BACKSTOP_MS` | 30,000 ms | SafetyNet 30 秒バックストップ (§9.14-E) |
| `MAX_PENDING_QUEUE_SIZE` | 512 | PendingRemoval キュー上限 (§9.14-B, registry_manager.h) |
| `PERIODIC_FULL_SCAN_INTERVAL` | 20,000 ms | NORMAL モード周期 InitialScan 間隔 (§9.18 #2) |
| `DEGRADED_SCAN_INTERVAL` | 20,000 ms | DEGRADED_ETW モード InitialScanForDegradedMode 間隔 (§9.18) |
| `ETW_STALL_CHECK_INTERVAL` | 30,000 ms | ETW stall/cold-dead チェック間隔 (§9.18 #4+#5) |
| `ETW_RESTART_COOLDOWN_MS` | 180,000 ms | ETW 再起動クールダウン（Phase B のみ適用）(§9.18) |
| `ETW_MIN_EVENTS_FOR_CHECK` | 100 | hot stall 判定の最小イベント数 (§9.18, cold dead パスには不使用) |
| `ETW_COLD_DEAD_THRESHOLD_MS` | 240,000 ms | cold-dead 判定猶予（start/restart 後 eventCount=0 継続）(§9.18) |
| `ETW_RECOVERY_VERIFY_MS` | 30,000 ms | RestartETW 後の eventCount 増加確認ウィンドウ (§9.18) |

---

## 6. ビルド出力

```
build\Release\
├── UnLeaf_Service.exe    (~869 KB)
├── UnLeaf_Manager.exe    (~842 KB)
├── UnLeaf_Tests.exe      (~1.1 MB, UNLEAF_BUILD_TESTS=ON 時のみ)
├── UnLeaf.ini            (自動生成)
└── UnLeaf.log            (100KB ローテーション)
```

ビルド:
```cmd
cmake --build build --config Release
```

テスト実行:
```cmd
ctest --test-dir build -C Release --output-on-failure
```

> **注意**: `UnLeaf_Manager.exe` 実行中は Manager の LNK1104 が出るが、Service と Tests のビルドは問題なし。

---

## 7. 完了済み主要実装 (変更履歴サマリ)

| セクション | 内容 | 完了日 |
|-----------|------|--------|
| §8〜8.2 | イベント駆動アーキテクチャ移行 + UAF 防止 + pending removal queue | 2026/02/13 |
| §8.3 | RC 改修 (Stop() ステップログ, タイマ戻り値検証, 起床カウンタ, エラーログ抑制) | 2026/02/14 |
| §8.4 | GoogleTest 導入 (71 テスト) | 2026/02/14 |
| §8.5〜8.7 | テレメトリ拡張, ゾンビプロセス除去, CPUバースト解消 | 2026/02/20 |
| §8.8〜8.9 | nlohmann/json 導入, RichEdit 差分追記, ログ色分け | 2026/02/20 |
| §8.10〜8.21 | Manager UI 全面改修 (DPI, GDI+, ダークテーマ固定, レイアウト整列) | 2026/02/21〜02/23 |
| §8.22 | Service Working Set 修正 (TTL クリーンアップ + コンテナ上限) | 2026/02/27 |
| §8.23 | IPC 最適化 (3秒ゲート) + [MEM] メモリ診断ログ | 2026/03/01 |
| §8.24〜8.25 | win_string_utils 追加, Utf8ToWide バグ修正, v1.00 最終ブラッシュアップ | 2026/03/02 |
| §8.26〜8.29 | ダブルバッファリング, goto cleanup, RGB 重複解消, UI_RULES.md 作成 | 2026/03/02 |
| §8.30 | [IPC]/[IPCQ] デッドコード完全削除 (Phase 2 テスト合格後) | 2026/03/03 |
| §8.31 | 製品版前最終レビュー 4 件修正 (hoveredButton_削除, SetNamedPipeHandleState チェック等) | 2026/03/03 |
| §8.32 | ドキュメント最新化 (Engine_Spec 6箇所, Manager_Spec 新規作成, README 開発者セクション) | 2026/03/03 |
| §8.33 | 設計耐久性検証 (memory_order 全網羅, Stop() タイムライン, ETW 競合, GDI 全監査) + 修正2件 | 2026/03/04 |
| §8.34 | v1.0.0 最終ドキュメント整合 (SemVer 統一, スレッドモデル明文化, 設計制約注記, 将来予定分離) | 2026/03/04 |
| §8.35 | Manager Phase A 長期計測合格確認 (42.74h / 5129 samples) | 2026/03/06 |
| §8.36 | Service Phase B 長期計測合格確認 (29.62h / 3554 samples) | 2026/03/08 |
| §8.37 | ToggleSubclassProc null チェック追加 (Phase A) | 2026/03/08 |
| §8.38 | Phase 0: DeleteTimerQueueTimer ロック外移動 (Fix A/B/C — 全5箇所、trackedCs_ 保持中の呼び出しを完全排除) | 2026/03/08 |
| §8.39 | DrawButton SelectObject 復元 (GDI ベストプラクティス対応、oldFont 保存/復元) | 2026/03/08 |
| §8.40 | Phase B-2: engine_logic 分離リファクタ (src/engine/ 新設、純粋 C++ 決定ロジック5関数抽出、ProcessPhase type alias 化) | 2026/03/08 |
| §8.41 | Phase B-3: engine_logic ユニットテスト追加 (tests/test_engine_logic.cpp 新規作成、32テストケース、102/102 PASS) | 2026/03/08 |
| §8.42 | Phase B-4: EnginePolicy 導入 (src/engine/engine_policy.h 新規作成、2関数シグネチャを EnginePolicy& に変更、engine_core.h に policy_ メンバ追加、呼び出し側4箇所更新、test_engine_policy.cpp 新規作成、104/104 PASS) | 2026/03/08 |
| §8.43 | Targeted Fix Patch: engine_logic.cpp default case コメント明確化 | 2026/03/08 |
| §8.44 | Engine_Specification.md ドキュメント同期 (§8.40〜§8.43 反映: engine_logic/engine_policy 節新設、§4.5/§13.5 追加) | 2026/03/08 |
| §8.45 | CI/CD 基盤追加 (GitHub Actions): `.github/workflows/build.yml` 新規作成。push/PR 時に windows-latest で configure → build → ctest を自動実行 | 2026/03/09 |
| §8.46 | v1.0.1 パッチ 2 件: ① GdipGuard RAII 構造体で GdiplusShutdown 確実呼び出し。② CI キャッシュパスを `build/_deps`、hashFiles グロブ化 | 2026/03/09 |
| §8.47 | v1.0.1 リリース前リポジトリ整備: `build/`・`Project_Cleanup_Prompt.md`・`UnLeaf_v1.0.0_Final.zip` 削除、`CHANGELOG.md` 新規作成、`logger.cpp` の `#include <cstdio>` 削除、`main_window.h` の `#include <deque>` 削除、`.gitignore` に `!CHANGELOG.md`・`!BUILD.md`・`out/`・`bin/`・`obj/`・`.vs/` 追加 | 2026/03/09 |
| §8.48 | Windows バージョン表示名修正 (`engine_core.cpp`): major=10, build>=22000 → `Windows 11`、major=10, build<22000 → `Windows 10`、major>=11 → `Windows {major}.{minor}` のハイブリッド方式。Windows 11 環境で `Windows 10.0` と誤表示されていたログを修正 | 2026/03/09 |
| §8.49 | ChatGPT マイクロ最適化提案レビュー (3件): ① `std::map→unordered_map` — 技術的に安全だが追跡対象は常時数件〜十数件のため効果なし、見送り。② `TrackedProcess` アロケーションチャーン — `make_shared` は `ApplyOptimization()` 内1箇所のみ・低頻度、チャーン不存在のため見送り。③ ETW ホットパス — コールバックはゼロアロケーション設計済み、見送り。**コード変更なし・現状維持が適切** | 2026/03/11 |
| §8.50 | ETW 信頼性改善 (v1.0.2 patch): ① Zombie Session Cleanup — `StartTraceW` 前に同名セッション停止 (ERROR_ALREADY_EXISTS 防止)。② Lost Event Detection — `EVENT_TRACE_TYPE_LOST_EVENT` opcode 検知・LOG_ALERT + 累積カウント (`lostEventCount_`)。③ Buffer Configuration 明示化 — `BufferSize=64KB`, `MinimumBuffers=4`, `MaximumBuffers=32`, `FlushTimer=0`。`VERSION` 定数を `L"1.0.2"` に更新 | 2026/03/12 |
| §8.51 | Manager ロギング統一 (`main_window.cpp` 4箇所): ① Logger 初期化 — `LightweightLogger::Instance().Initialize(baseDir_)` を Config 初期化直後に追加。② `AppendLog` 置換 — `LOG_INFO` によるファイル永続化・`PostMessageW(WM_LOG_REFRESH)` による UI 即時更新・`SetEvent(logWakeEvent_)` による watcher 起床・`IsEnabled()` 早期 return (UI/ファイル同時抑制) を実装。フォーマット `[ UI ]` → `[INFO] [Manager]` に統一。③ `IsManagerLine()` ヘルパー追加 — `] [Manager] ` パターンで `ProcessNewLogLines` の二重表示を排除。④ `GetLogLineColor` 更新 — `[ UI ]` → `[Manager]` チェック (シアン `RGB(80,220,220)`)、`[INFO]` より前に評価。Service 側・Logger・tests 変更なし | 2026/03/12 |
| §8.52 | ウィンドウ位置・状態永続化: ① `config.h` — `ManagerWindowState` struct 追加・`Get/SetManagerWindowState()` 宣言・`managerWindowState_` メンバ追加。② `config.cpp ParseIni` — `[Manager]` セクション追加・valid 判定強化 (`width>0 && height>0 && x>=-32768 && y>=-32768`)・ParseIni 先頭で `managerWindowState_` リセット。③ `config.cpp SerializeIni` — `[Manager]` セクション出力 (`valid` 時のみ・key 名 `WindowWidth`/`WindowHeight`)。④ `config.cpp` — `Get/Set` メソッド実装。⑤ `main_window.cpp Initialize()` — `ShowWindow` 前に保存済み位置を復元・`MonitorFromPoint(MONITOR_DEFAULTTONULL)` でオフスクリーン検出・`SWP_FRAMECHANGED` で Per-Monitor DPI ズレ防止。⑥ `main_window.cpp WM_DESTROY` — `GetWindowPlacement` + フィールド個別差分チェック + `Save()` (変化時のみ)。保存タイミングを WM_CLOSE → WM_DESTROY に変更 (WM_CLOSE キャンセル対策)。104/104 PASS 確認済み | 2026/03/12 |
| §8.53 | LoadInitialLogTail フィルター漏れ修正 + ShouldDisplayInUILog 一元化 | 2026/03/13 |
| §8.54 | ライブログ [DEBG] カラー修正 + RefreshLogDisplay endPos EM_GETTEXTLENGTHEX 修正 | 2026/03/13 |
| §8.55 | **v1.0.2 ライブログ切り戻し** (`main_window.cpp` のみ): 自動スクロール停止・空白行・二重表示の複合不具合を解消。`AppendLog` を `[ UI ]` タグ方式に戻す (LOG_INFO/SetEvent/PostMessageW/IsEnabled 削除)。`IsManagerLine`・`ShouldDisplayInUILog` ヘルパー削除。`GetLogLineColor` を `[ UI ]` タグ・RGB(100,100,115) に修正。`ProcessNewLogLines` を単純 `!line.empty()` チェックに戻す。`RefreshLogDisplay` から `EM_HIDESELECTION`・`PARAFORMAT2`・`oldSel` 保存/復元・`ScrollLogToBottom` を削除し、プラン確定版ループ (EM_EXGETSEL/EM_EXSETSEL) + `WM_VSCROLL SB_BOTTOM` に変更。`EM_GETTEXTLENGTHEX`・自動スクロール判定・`InvalidateRect` は保持 | 2026/03/14 |
| §8.56 | **リリース前ソースコード整理** (`registry_manager.cpp` のみ): `/src` 全 34 ファイル調査。① L8 未使用 `#include <algorithm>` 削除。② L127 stale コメント `// Registry Operations (migrated from registry_policy.cpp)` → `// Registry Operations` に簡略化。ビルド警告ゼロ・104/104 PASS 確認済み | 2026/03/16 |
| §8.57 | **Phase 3: LogEngine / LogQueue 基盤実装** (`src/manager/` 新設): `LogQueue` — スレッドセーフなログ行蓄積キュー + wake-up イベント。`LogEngine` — logThread_ ドライバ・ファイル Logger と UI の両配信を `UICallback` 登録機構で 1 ルート化。[LIVE-2] Manager 操作ログのファイル永続化を根本解消 | 2026/03/16 |
| §8.58 | **Phase 4: Virtual ListView ライブログ表示** (`src/manager/main_window.cpp` 他): RichEdit を廃止し、カスタム仮想 ListView + Owner-Draw レンダラーに置換。自動スクロール停止・空白行・二重表示の複合不具合を根本排除。[LIVE-3]/[LIVE-4] は RichEdit 廃止により不要化。ビルド警告ゼロ・104/104 PASS 確認済み | 2026/03/16 |
| §8.59 | **ログローテーション完全再設計** (`logger.h/cpp`, `service_main.cpp`, `ipc_server.cpp`): 7日間稼働テストで `UnLeaf.log.1` 未生成の重大不具合を確認・修正。① `FILE_SHARE_DELETE` 追加 (logger + ipc_server の全 CreateFileW) — MoveFileExW が ERROR_SHARING_VIOLATION で失敗する根本原因を解消。② `MoveFileW` → `MoveFileExW(REPLACE_EXISTING\|WRITE_THROUGH)` に変更。③ Move 失敗時の `CREATE_ALWAYS` 禁止 — OPEN_ALWAYS でデータ保全、次 write サイクルでリトライ。④ ローテーション責務を Service のみに限定 — `SetRotationEnabled(true)` を service_main.cpp の 2 箇所に追加、Manager はデフォルト `false`。⑤ プロセス間排他 `Global\UnLeafLogRotation` Named Mutex 導入 (INFINITE 待機)。⑥ `RotationGuard` RAII — rotating_ フラグを例外安全に管理。⑦ `CheckStaleHandle()` — Manager が 100 write ごとに NTFS ファイル ID 比較でローテーション後の新 UnLeaf.log に自動収束。⑧ WriteFile ごとの FlushFileBuffers 廃止、rotation 直前のみに限定。⑨ Log() 呼び出しを mutex+RotationGuard スコープ外に移動し、rotating_ に依存しない再入安全設計を確立。104/104 PASS 確認済み | 2026/03/20 |
| §8.60 | **ログローテーション完全安定化** (`logger.h/cpp`): 第2回ローテーション時サービス停止の根本解決。① `CheckRotation()` を純粋な `RotationResult` 返却関数に変更 — `Log()` 呼び出しを構造的に禁止し、無限再帰 (スタックオーバーフロー) を根絶。② `SafeInternalLog()` 新設 — `WriteFile` 直接書き込みのみ、再帰不可能。③ `MoveFileExW` → `SetFileInformationByHandle(FileRenameInfoEx, POSIX_SEMANTICS)` に置換 — Manager が宛先ハンドルを保持していても原子的リネーム成功。④ `RotationMutexGuard` RAII 化 — `ReleaseMutex` 漏れを構造的に排除。⑤ `ScopedHandle` で rename ハンドルを管理 — リーク完全防止。⑥ `FlushFileBuffers` 失敗時にハンドルクローズ + INVALID 化 — 無限リトライスピン防止。⑦ `WriteFile` 失敗時に `enabled_ = false` — I/O エラーループ防止。⑧ `GetLastError()` を API 失敗直後にローカル変数へ即時取得。104/104 PASS 確認済み | 2026/03/24 |
| §9.10 | **RegistryPolicyManager v5 全面再設計** (`registry_manager.h/cpp`, `engine_core.h/cpp`, `types.h`, `test_types.cpp`): IFEO (exe 名単位) と PowerThrottle (パス単位) を分離し、同一 exe 名の複数パス (Chrome Stable + Canary 等) を独立管理可能に。① per-entry state machine (APPLYING → COMMITTED) で同一パスの並行 Apply を排他。② lock-free Treiber stack (atomic CAS) による pending removal queue。③ policyCs_ 保持中の I/O をゼロに（DC-2 準拠）。④ registry 書き込み後の IFEOKeyExists / PowerThrottleValueExists による実体検証 (REQ-5)。⑤ ifeoRefCount_ 参照カウントで IFEO キーの共有管理。⑥ LRU キャッシュ (list + unordered_map) で EngineCore 側の重複 Apply を排除。⑦ VerifyAndRepair (30 分間隔) で registry/memory 不整合を自動修復。⑧ SaveManifestAtomic (temp + FlushFileBuffers + MoveFileExW) で manifest クラッシュ安全性確保。⑨ IsCanonicalPathImpl + UNLEAF_ASSERT_CANONICAL マクロ追加。⑩ IsPolicyValid API による LRU キャッシュ実体乖離検出。151/151 PASS 確認済み | 2026/03/29 |
| §9.11 | **CPU 暴走対策 — SetEvent 責務分離 + スピン検知** (`engine_core.cpp`): 2 時間稼働で CPU 96.9% に達する重大バグを修正。根本原因: `ProcessPendingRemovals` 内の無条件 `SetEvent(hWakeupEvent_)` がキュー空でも EngineControlLoop を即座に再起床させる無限 wakeup ループ。① D1: ProcessPendingRemovals — `hasRemaining` フラグを lock 内で取得、SetEvent を lock 外で条件付き実行。② P2: Zombie detection — `wasEmpty` パターン統一。③ P3: Eviction — `wasEmpty` パターン統一。④ EngineControlLoop にスピン検知 (static thread_local `spinCount`、連続 10,000 回超で `[SPIN DETECTED]` ログ + 1ms sleep) を最終防衛線として追加。⑤ 設計コメント修正 (auto-reset event は signal 非保持 — 「次の drain がスケジュールされる」が正しい表現)。不変条件: push 側は empty→non-empty 遷移時のみ SetEvent、drain 側は残件ありの場合のみ SetEvent、wasEmpty 判定は `pendingRemovalCs_` ロック内。P1 (OnProcessStop) は既に正しい `wasEmpty` パターン実装済みで変更不要。151/151 PASS 確認済み | 2026/03/29 |
| §9.12 | **プロアクティブポリシー生成** (`engine_core.h/cpp`, `registry_manager.h/cpp`): リアクティブ（ETW 検出時のみ）からプロアクティブ（config 起点）へアーキテクチャ変更。① `ApplyProactivePolicies()` 新設 — Initialize/HandleConfigChange 時に全 config エントリへポリシー適用。② `ApplyIFEOOnly()` 新設 — name-only ターゲットの IFEO プロアクティブ適用。③ `ReconcileWithConfig()` 新設 — config から除外されたエントリの自動クリーンアップ（stateVersion_ CAS による race condition 防止）。④ `ResolvePathByHandle` 完全廃止 → `CanonicalizePath`（GetFullPathNameW ベース、ファイル存在不要）に置換。⑤ `HasPolicy()` 新設 + `ApplyOptimizationWithHandle` にフォールバック ApplyPolicy 復活（proactive 失敗時のリカバリ）。⑥ `FileExistsW()` 新設（GetFileAttributesW）— パス存在時は IFEO+PT、不在時は IFEO のみ適用。⑦ IFEO グローバルスコープの設計契約をコメント明記。151/151 PASS 確認済み | 2026/03/30 |
| §9.13 | **CanonicalizePath 正規化統一 + 長パス対応** (`types.h`, `engine_core.cpp`, `registry_manager.cpp`): ① `CanonicalizePath` を `types.h` に free function として配置（EngineCore・RegistryPolicyManager 双方から利用可能）。② GetFullPathNameW 2段階呼び出し（動的バッファ）で MAX_PATH 制限撤廃。③ `resultLen` による明示的文字列長指定（バッファ読み過ぎ防止）。④ policyMap_ の全キー生成・検索を `CanonicalizePath` に統一（`NormalizePath` はフォールバック/ログ用途に限定）。⑤ 設計契約コメント（DESIGN CONTRACT / DO NOT）を engine_core.cpp, registry_manager.cpp, registry_manager.h の3ファイルに追加。151/151 PASS 確認済み | 2026/03/30 |
| §8.61 | **ログシーケンス逆転バグ修正** (`logger.h/cpp`): ローテーション後 `UnLeaf.log` 先頭レコードの日時が `UnLeaf.log.1` 末尾より古くなる現象を修正。根本原因: Manager の stale check が `WriteFile` の**後**にあったため、最低 1 Write が旧ファイル (リネーム済み `.log.1`) に書かれていた。① `hRotationEvent_` (`Global\UnLeafLogRotated`, auto-reset named event) を追加 — Service はローテーション成功直後に `SetEvent`、Manager は `WriteFile` **前**に `WaitForSingleObject(..., 0)` でゼロ待機ポーリング。② stale check ブロックを `WriteFile` の後から前へ移動 — `rotationSignaled` で即時検知、counter フォールバック (100 write) も保持。③ stale reopen 失敗時の early return ガードを追加。これにより stale Write がゼロになりシーケンス逆転が解消。104/104 PASS 確認済み | 2026/03/25 |
| §9.14 | **ServiceEngine メモリ増加対策** (`engine_core.h/cpp`, `registry_manager.h/cpp`): 長期稼働での Working Set 線形増加を根絶する 8 件の修正を実装 (Rev.17 確定版)。① §9.14-C: `ScheduleDeferredVerification` — `std::exchange` + INVALID_HANDLE_VALUE で旧タイマーハンドル・コンテキストリークを根絶。② §9.14-B: `EnqueuePendingRemoval` — CAS ベース `pendingQueueSize_` 上限ガード + overflow 時 `pendingOverflowFlag_` 即セット → SafetyNet 10秒以内に `VerifyAndRepair` 即発火。`DrainPendingRemovals` — RAII `NodeGuard` (inline struct) で `fetch_sub + delete` をスコープ末尾で不可分保証、re-enqueue ループ（線形増加の主因）を廃止。③ §9.14-A: `enforcementQueue_` を `criticalQueue_ + nonCriticalQueue_`（各 std::deque）に分離。ETW_THREAD_START = NON-CRITICAL（SOFT_LIMIT でドロップ可）、他 = CRITICAL。TOTAL_LIMIT 絶対保証（nonCritical 追い出し → 最古 CRITICAL eviction）。`static_assert(TOTAL_LIMIT >= HARD_LIMIT)` でビルドレベル強制。`ENFORCEMENT_CRITICAL_PER_TICK=512` で CPU バースト防止。④ §9.14-E: `HandleSafetyNetCheck` — CRITICAL drop 差分検出 + 30秒バックストップ (ETW silent drop 対応) で `ScanRunningProcessesForMissedTargets` を発火。2パスラウンドロビン + `std::max` 単調増加保証により特定 PID の永続スキップを根絶。⑤ §9.14-H: `PerformPeriodicMaintenance` に 60秒 `[DIAG]` キュー診断ログ追加。⑥ §9.14-D: `ReconcileWithConfig` 先頭で `ifeoRefCount_.clear()` + policyMap_ 全走査再構築。⑦ §9.14-F: eviction ロジックを簡略化 — 常時最大 16件/挿入でキャップ超過を即処理。⑧ §9.14-G: `HandleEnforceError` — insert 直後に `SUPPRESSION_MAX_SIZE/2` を即キャップ（TTL クリーンアップ前の突発増大防止）。151/151 PASS 確認済み | 2026/04/03 |
| §9.15 | **ProcessMonitor Hardening + CrashDump 対応** (`process_monitor.h/cpp`, `crash_handler.h/cpp` 新設, `service_main.cpp`, `config.h/cpp`, `engine_core.cpp`): ① `instance_` を `std::atomic<ProcessMonitor*>` に変更 (ABA 安全)。② Stop() に `stopMtx_` 導入 — CloseTrace → ControlTrace(STOP) → join の順序を保証し、join 外への mutex 解放で IPC スレッドブロックを最小化。③ IsHealthy() 完全再設計 — warmup 猶予期間 (120s)・starvation 検知 (lost event delta)・IsTraceSessionAliveLocked() (ControlTrace(QUERY) + キャッシュ 5s)。④ ImageName の unbounded read を bounded ループに修正 (AV 根絶)。⑤ Stop() のステップ経過時間ログ追加 (クラッシュ時フェーズ特定)。⑥ `crash_handler.cpp` 新設 — `SetUnhandledExceptionFilter` + `MiniDumpWriteDump` (ThreadInfo + IndirectlyReferencedMemory)。`[Logging] CrashDump=1` で有効化。dump 先: `<install>\crash\UnLeaf_Service_<timestamp>.dmp`。151/151 PASS 確認済み | 2026/04/10 |
| §9.16 | **jobObjects_ ハンドルリーク修正 + ETW ヒープ断片化抑制** (`engine_core.h/cpp`, `process_monitor.cpp`): ① `RemoveTrackedProcess()` に `jobObjects_.erase(pid)` 追加 — プロセス終了時に Job Object ハンドルが `jobObjects_` に残留し続けるリークを根絶。trackedCs_ 解放後・jobCs_ 単独取得で実行し lock inversion (jobCs_→trackedCs_) を回避。② `ParseProcessStartEvent()` の TDH バッファを `thread_local std::vector<BYTE>` に変更 — イベント毎の heap alloc/free をゼロに削減しヒープ断片化を抑制。③ `wstringstream` → `to_wstring` 置換 (4箇所)。④ `engineControlThreadId_` を `std::atomic<DWORD>` 化 — DEBUG アサートの可視性保証を完全化。⑤ §9.17-B: `HeapOptimizeResources` を `EngineCore::Start()` に追加 — idle 時に未使用コミットページを積極 decommit (Win8.1+)。**根本原因**: v1.1.1 の 52時間稼働後クラッシュ (UnLeaf_Service_20260419_204543.dmp) は jobObjects_ stale エントリ蓄積によるハンドルテーブル枯渇が原因と分析。v1.1.2 で修正済み。Private Bytes 増加率: ~220KB/時 → 収束。Handle Count: 単調増加 → 収束。151/151 PASS 確認済み | 2026/04/20 |
| §9.18 | **EcoQoS 根本要件保証 + ETW cold-dead 検知拡張** (`engine_core.h/cpp`): Windows 11 Update (2026-04-26 以降) での EcoQoS OFF 不全に対する拡張実装。**根本要件**: 「EcoQoS を OFF にする」は ETW 状態によらず保証すべき。`PERIODIC_FULL_SCAN_INTERVAL` 60s→**20s** で ETW 破損中でも新規 Chrome ≤20s 以内に検知。`DEGRADED_SCAN_INTERVAL` 30s→**20s**。**ETW cold-dead 検知**: 起動/再起動後 eventCount=0 が `ETW_COLD_DEAD_THRESHOLD_MS=240s` 継続 + HasAnyTargetRunning()=true で強制再起動。`IsHealthy()` は ControlTrace(QUERY) 成功なら healthy 誤判定し cold dead を見逃す盲点を補完。**EtwState 3ステート機械**: HEALTHY → VERIFYING_RECOVERY (RestartETW 後) → DEGRADED (ETW_RECOVERY_VERIFY_MS=30s タイムアウト×2回)。`etwVerificationBaseCount_` で Start() 直後の基準値を固定し hotStall 後の lastEtwEventCount_ 汚染回避。`RestartETW()` ヘルパーで Stop/Sleep(50ms)/Start/state 更新を集約。HasAnyTargetRunning() に trackedProcesses_ fast path 追加。**障害カバー時間**: PID 張り付き〜30s / ETW silent drop〜20s / ETW cold dead〜240s+30s×2 / ETW hot stall〜30s+3min cooldown / ETW 完全停止〜90s。VERSION=`L"1.1.3"`。Release ビルド警告ゼロ・151/151 PASS 確認済み | 2026/04/28 |
| §9.19 | **ETW Callback Non-Blocking Fix** (`engine_core.h/cpp`, `types.h`): ETW コールバックスレッド (`OnProcessStart`) からブロッキング OS コールを完全排除。変更前: コールバック内で `IsTrackedParent`/`IsTargetName`/`HasPathTargets`/`TryApplyByPath` を直接呼び出し、場合によっては `OpenProcess`/Job Object 操作等の重い処理が発生していた。変更後: 対象プロセス判定のみコールバック内で実施 (`IsTargetName \|\| IsTrackedParent \|\| HasPathTargets` — いずれも atomic/read-only でμs以内)、重い処理は `EnqueueRequest(EnforcementRequest(...))` で EngineControlLoop に委譲。`DispatchEnforcementRequest` に `ETW_PROCESS_START` 型の dispatch ロジックを新設。**ETW 観測性強化** (`process_monitor.h/cpp`, `engine_core.cpp`): ① `StartTraceW`/`EnableTraceEx2` 失敗を `LOG_DEBUG` → `LOG_ALERT` に昇格。② `firstCallbackLogged_` (per-session atomic<bool>) — ETW セッション開始後の初回コールバック到達を一回限りで `LOG_INFO` 出力。③ DIAG 行に `etwAge=` (最終イベント経過時間、未受信は "never") と `mode=` (NORMAL/DEGRADED_ETW) を追加。VERSION=`L"1.1.4"`。Release ビルド警告ゼロ・151/151 PASS 確認済み | 2026/05/01 |
| §9.20 | **ETW 安定性改善 — MatchAnyKeyword=0x30 根本修正** (`process_monitor.h/cpp`, `engine_core.h/cpp`, `types.h`): ① `MatchAnyKeyword=0x30` → `0` 根本修正 — `Microsoft-Windows-Kernel-Process` プロバイダが Windows 11 Build 26200 で `keyword=0` のイベントを発行することを確認。非ゼロの `MatchAnyKeyword` (=0x30: PROCESS\|THREAD) が zero値と AND を取ると常に 0 になるため全コールバックが無音で除外され `DEGRADED_ETW` 遷移を引き起こしていた。`MatchAnyKeyword=0` に変更し ETW デリバリを回復。② ETW バッファ定数拡張: `ETW_BUFFER_SIZE_KB` 64→128 KB、`ETW_MIN_BUFFERS` 4→8、`ETW_MAX_BUFFERS` 32→64 (~1,200 events/sec に対応)。③ ConsumerThread 診断ログ追加: `OpenTraceW` ハンドル値、`ProcessTrace` 入退出・経過時間 (ms)、`firstCallbackLogged_` per-session リセット。④ `ResolveProcessPath` ノイズ抑制: `error=31`/`error=87` を DEBUG 出力から除外。⑤ ログレベル正規化: OpenTraceW/ProcessTrace ALERT→INFO、Lost event ALERT→DEBUG。⑥ Lost event DEBUG ログ 60s レート制限 (`lastLostLogTime_` atomic ULONGLONG デバウンス)。⑦ `[DIAG]` に `etwLost=N` フィールド追加 (`lastDiagLostCount_` スナップショットによるデルタ記録)。VERSION=`L"1.1.5"`。Release ビルド警告ゼロ・151/151 PASS 確認済み | 2026/05/04 |
| v1.1.6 | **SCM Recovery Actions** (`service_controller.cpp`): `InstallService()` が `ChangeServiceConfig2W(SERVICE_CONFIG_FAILURE_ACTIONS)` でクラッシュ時の自動再起動 (1 回目 10 秒・2 回目 30 秒・3 回目以降 60 秒、失敗カウンタは 24 時間でリセット、通常停止は対象外) を設定。新規インストール・既存サービス更新の双方で適用 | 2026/06/12 |
| v1.1.7 | **Manager UI 多言語化 (日英) + 基本メニューバー** (`src/manager/` のみ、Engine 無変更): `Strings` クラス・JSON → ビルド時生成ヘッダ・`menu_bar.h/cpp`。レイアウト完全固定、言語追従フォントは 5 ボタンのみ。詳細は §10-A | 2026/08/31 (GitHub Release 2026/09/01) |
| v1.1.8 | **Service クラッシュ修正 + ETW 孤児セッション除去 + ライブログ表示ポリシー**: ① `InitialScan` の `collectDescendants` に visited 集合を追加し、親 PID 循環による無限再帰 (スタックオーバーフロー `0xC00000FD`) を解消 (Engine_Specification §12.10)。② `ProcessMonitor::Start()` で自 PID 以外の `UnLeafProcessMonitor_*` ETW セッションを停止。③ Manager ライブログの技術的 INFO 非表示 + 既知 ETW 警告の言い換え (`log_display_policy.h`、表示のみ)。詳細は §8・§10-B。151/151 PASS | 2026/09/27 |
| v1.1.9 | **Manager のみ (Service エンジン無変更)**: ① ライブログで DEBUG が表示されない不具合を修正 (`log_display_policy.h`、DEBUG 常時表示)。② ライブログラベルを言語追従化 (`lbl_live_log`)。③ 言語設定を `manager_language.txt` から `UnLeaf.ini [Manager] Language=` に一本化 (`UnLeafConfig::Get/SetManagerLanguage`、既存ユーザーは初回起動時に自動移行、キー/値は大文字小文字非依存、ウィンドウ位置ブロックとの間に空行)。④ `resources/version.h` 新設で FILEVERSION `1.0.0.0` 固定バグを解消 (§10-C)。151/151 PASS | 2026/10/01 |
| 未リリース ① | **設定ファイルの保存と読み込みの安全性** (`68d4e1a`。`config.h/cpp`・`file_utils.h/cpp` 新設・`engine_core.h/cpp`・`ipc_server.cpp`・Manager): ① 一時ファイル + ハンドル経由のリネームによるアトミックな保存 (DACL 維持、Manager と Service の保存は `Global\UnLeafConfigSave` で直列化)。② 書き込み中は読まずに再試行、読めなければ前の設定を保つ。③ 読めない (UTF-16 を含む)・見出しが壊れた・コメント以外に不正な UTF-8 がある INI では保存を止める (後の 2 つは従来どおり設定を反映)。更新時刻が変わらない直し方でも自動で再開する。④ `CMD_SET_LOG_ENABLED` は `LogEnabled` の行だけを書く。⑤ 変更監視の失敗で制御ループが止まらない (`configPlaceholderEvent_`)、監視にファイル名の変更を追加。⑥ 旧 JSON は nlohmann/json で厳密に解析し、旧 `UnLeaf.json`・`manager_language.txt` は削除しない。⑦ Manager は保存・読み込みの失敗を表示し、対象の変更は保存できなければ元に戻す (文字列キー 44 → 46)。Gate1・Gate2 とも 3 往復で PASS。Release ビルド警告ゼロ・200/200 PASS | 2026/11/30 |
| 未リリース ② | **登録名の検証** (`1aa0eec`。`types.h`・`config.h/cpp`・`registry_manager.h/cpp`・Manager): ① ASCII だけの名前に空白と記号を許す (`notepad++.exe` などが Service の読み込みで捨てられていた)。非 ASCII を含む名前は従来どおり。② すべての対象に INI で読み戻せる条件 (`IsIniSafeTargetKey`) を課し、パスは禁止文字を検査 (`\\?\` 系の接頭辞は引き続き有効)。③ `AddTarget` が `AddTargetResult` を返し、読み込みと同じ規則で検査 (パスの重要プロセスはファイル名で判定)。Manager は結果ごとにメッセージ (文字列キー 46 → 48)。④ Manager の入力欄と一覧の固定長配列 (255 文字での切り詰め、長いパスでのあふれ、「(disabled)」の取り違え) を解消。⑤ UTF-8 として正しくない対象を適用しない。旧 JSON に INI で表せない名前があれば移行しない。⑥ 保存を止めた理由をログに残し、Manager はロガーを設定より先に初期化。⑦ マニフェストの PowerThrottle の行を、`=` を含むパスやファイル名でも正しく分け、読み戻せない組はレジストリに書かない。Gate1 は 3 往復で PASS、Gate2 は 3 往復で合意不成立 (残りは公開仕様書の文言 1 件で、Claude も同意) → ユーザーの判断で文言を直して 4 回目で PASS。Release ビルド警告ゼロ・223/223 PASS | 2026/11/30 |
| 未リリース (修正) | **ログ出力で Service が落ちる不具合** (`25b3683`。`engine_core.cpp`・`registry_manager.cpp`・`engine_logic.h/cpp`): 名前やパスを固定長のバッファに書くログ 18 か所を `_snwprintf_s(_TRUNCATE)` に。統計の PERSISTENT の一覧は `FormatPersistentList` (長さの上限、打ち切ったら `...`、DEBUG のときだけ作る)。名前の上限 (260) は変えない。231/231 PASS | 2026/11/30 |
| 未リリース (修正) | **置き換えたファイルの DACL** (`975aa08`。`file_utils.cpp`): 保護のない DACL は明示的な ACE だけを `SetNamedSecurityInfoW` で付け、ACE の並びと保護の有無が元と一致したら使う。一致しなければ元の ACE を `SetKernelObjectSecurity` でそのまま書く (自動継承のフラグは落ちる)。それでも一致しなければ保存を失敗にする。CI の失敗を解消。233/233 PASS | 2026/11/30 |
| 未リリース ③ | **レジストリポリシーの所有の記録** (`8d0ac41`。`registry_manager.h/cpp`・`file_utils.h/cpp`・`types.h`・`config.cpp`・`engine_core.cpp`・Manager の 1 か所): ① 解除が他の設定を巻き込まない。IFEO は UnLeaf が書いた `CpuPriorityClass` (現在の値が UnLeaf の値のときだけ) の値を戻すか消し、キーは UnLeaf が作ったと記録した空のものだけを消す (以前は `PerfOptions` と親キーを丸ごと消していた)。② 書く前の元の値と作ったキーを、レジストリを変える前にマニフェストへ記録して永続化する (先行記録)。記録できなければレジストリに触れない。③ 解除に失敗したものは、メモリにもマニフェストにも残してやり直す。ハイブを `RegFlushKey` で永続化してから記録を消す。`RemoveAllPolicies()` はすべて解除できたかを返し、Manager は残りがあることをログに出す。④ マニフェストを UTF-8 の新形式 (version 2) にして、日本語などの名前・パスと、先頭が `;`・`[` の名前も保存できる。旧形式は厳密に読み、起動時に新形式へ変換する。解釈できない・信頼できないマニフェストは、上書きも削除もせず、レジストリを変えない。新形式は SYSTEM と Administrators だけが変更できる DACL を付ける。⑤ `FoldCase`: 名前とパスの大文字小文字をレジストリと同じ規則 (UTF-16 の 1 単位ごとの OS の大文字化) で比べる。⑥ 255 文字を超える名前は IFEO を使わず PT だけで適用。名前の記号を非 ASCII を含む名前にも許す。⑦ ACL を保持できないボリューム (FAT32・exFAT) ではレジストリの適用をしない。⑧ 定期検証 (SafetyNet) は、追跡中のプロセスがなくても動く。ジャンクション・シンボリックリンクを解決した実体のパスも設定にあるものとして扱う。Gate1 は 3 往復 + ユーザー指示の 1 往復でも合意不成立 (すべて計画に反映してユーザーが実装を指示)。Gate2 は 3 往復で合意不成立: 残りは旧形式のマニフェストを信頼する範囲 1 件で、ユーザーの判断で現在の実装のまま commit。Release ビルド警告ゼロ・298/299 PASS (1 件 SKIP) | 2026/12/01 |
| 未リリース ④ | **サービス登録まわり** (`452e3fc` と、公開しない Manager 側の変更): ① `CMD_GET_STATUS` が、固定の `"1.00"` ではなく `VERSION` を返す (応答の形は同じ。`engine_logic::FormatStatusJson`)。② Manager の登録の扱い: 登録の内容を読み、実行ファイルの存在を起動の前に確かめる。登録先がこの Manager と別の場所なら、起動時に通知し、「サービス登録・実行」で確認する (登録先は自動で切り替えない)。③ **登録解除の順序**: サービスを無効にする → 旧形式のマニフェストを保持する → 停止 → 登録されている Service の実行ファイルのフォルダーのマニフェストから解除 → すべて解除できたときだけ登録を削除。解除に失敗したら、登録を残し、サービスは無効で停止したままにする (解除できていない記録がある間は、「サービス登録・実行」でも開始しない)。登録先のフォルダーが確認できないときは中止し、フォルダーがないことが確実なときは、確認のうえ登録だけを削除する。④ 旧版 (v1.1.9 以前) の Service は、停止時に、解除の成否によらずマニフェストを削除するので、Manager が停止の間だけ、削除を共有しない形でマニフェストを開いておく。⑤ `ServiceController` の整理 (`UninstallService()` を停止と登録の削除に分けた)。文字列キー 48 → 60。公開側のテストの追加口 (`src/manager/tests.cmake` があれば含める)。Gate1 は 3 往復 + ユーザー指示の 1 往復でも合意不成立 (ユーザーが「実装せよ」)。Gate2 は 3 往復で合意不成立: 残りは、旧版の Service の停止そのものが他のツールの IFEO の値を消すこと (旧版の欠陥。この移行操作の例外として、ユーザーが承認)、更新手順の確認 (リリース前の必須事項として、リリース準備で扱う)。Release ビルド警告ゼロ・332/333 PASS (1 件 SKIP) | 2026/12/01 |
| 未リリース STEP 2 ① | **エンジンの復元力** (3 コミット): ① `92b0fc0` **ETW の開始・停止の後始末**: コンシューマーが自分で終わったあと (`OpenTraceW` の失敗、`ProcessTrace` が返った場合) の ETW の再起動で、`std::terminate` によりサービスが終了していた。`ProcessMonitor` の `Start()`・`Stop()` を `lifecycleMtx_` で直列化し、残ったもの (スレッド・トレースハンドル・セッション) の有無で後始末する。トレースハンドルの公開を `stopMtx_` の下に。`EngineCore::Stop()` は制御スレッドの join のあとにも回収し、`RestartETW()` は停止の要求があれば開始しない。セッション名の接頭辞を渡せるようにした (テスト用)。② `e8f979e` **強制のエラーコードと遅延検証のタイマー** (B1・B2): `SetProcessInformation` の失敗のエラーコードを直後に取る (`SetProcessThrottleOff()`。以前は常に 18 で、ヘルス JSON の `access_denied`・`invalid_parameter` は 0)。到達すると生きているプロセスの保護が外れるハンドルの破棄の分岐と、使われていないバックオフ (`nextRetryTime`・`RETRY_BACKOFF_BASE_MS`) を削除。発火した遅延検証のタイマーを削除するようにし、要求とタイマーを連番で照合する。③ `4f65224` **縮退した ETW の再試行** (B3): `DEGRADED_ETW` から 10 分ごとに ETW を再起動し、Kernel-Process のイベントの受信を確認したら `NORMAL` に戻る (確認の間は縮退のまま)。アクセス拒否では試みない (2026-05 の「再試行では直らない」の結論どおり)。復帰の確認は `GetProviderEventCount()` (ヘッダーなどを数えない)。旧ヘルスチェックの再起動を `RestartETW()` に一本化。`operationMode_` を atomic に。判断は `engine_logic::ShouldRetryEtwFromDegraded`・`DecideEtwRecoveryStep`。Gate1 は 3 往復で PASS、コミット分割 (ユーザーの決定) の確認で 2 往復 (1 回は合意不成立、ユーザーが「再確認」を選び PASS)。Gate2 は 2 往復で PASS、minor の修正で 1 往復、切り戻しのための並べ替えで 1 往復、いずれも PASS。保留 3 件 (テストの補助の口、テストの監視プロセス。§10-E)。Release ビルド警告ゼロ・348/355 PASS (7 件 SKIP) | 2026/12/01 |
| 未リリース 子のレジストリ | **子プロセスの名前とパスへのレジストリの書き込みの修正** (`d80f710`。`engine_core.h/cpp`・`engine_logic.h/cpp`・テスト・設計書): v1.1.0 で `ApplyOptimizationWithHandle` を書き直したときに、v1.0.1 にあった「子でないときだけ」の条件が抜け、設定した対象の子プロセスの名前 (IFEO の `CpuPriorityClass=3`。名前単位なので PC 全体に効く) とパス (PowerThrottling の除外) にも書いていた。書くかどうかの判断を `engine_logic` の 1 か所にまとめ、検出したとき・SafetyNet の再試行・設定の読み込みのあと (追跡中の子を対象に加えた場合) の 3 つの経路がすべて通る。書くのは、名前で指定した対象の名前と、パスで指定した対象の登録パス・ファイル名が同じ実体のパスだけ。実体のパスは、設定の読み込みと Service の起動のときに解決した集合を使う (検出のときにファイルを開かない)。子の追跡と強制は変えない。`RegistryPolicyManager`・マニフェスト・INI・IPC は変えない。すでに付いた値は、停止・登録解除・最初の設定の同期で記録した元の値に戻る (片付けのコードは足していない)。承認された制限 2 つは設計書 §10.5。Gate1 は 3 往復で合意不成立 (ユーザーが制限を承認)。Gate2 は 3 往復で合意不成立のあと、ユーザーの判断を受けて 4 往復目で PASS (反論 1 件は Codex 同意済み、§10-E の ENG-1)。Release ビルド警告ゼロ・358/365 PASS (7 件 SKIP) | 2026/12/02 |
| 未リリース STEP 2 ② | **負荷と撲滅の速さ** (6 コミット): ① `6955bf2` 内訳を測るトレース (`UNLEAF_PERF_TRACE`、既定 OFF。通常の版では展開されない)。② `60b113d` (A5) 強制のたびの PC 全体のスレッドの一覧 (約 30 ms) をやめ、`NtGetNextThread` でそのプロセスのスレッドだけを走査 (0.2〜0.5 ms。だめなら Toolhelp に戻す。`thread_throttle.cpp`)。③ `0363b73` `UNLEAF_THREAD_POWER_THROTTLING` の値の誤り (4 → 3) で、スレッドの EcoQoS を v1.0.0 から一度も外せていなかった不具合 (`static_assert` で SDK の値に固定)。④ `81252b5` (C11) ETW を、プロセスとスレッドのイベントだけ (`0x30`)・16 KB の全 CPU 共有バッファ・25 ms 吐き出しにする (配信が約 1 秒速い。Kernel-Process のイベントは約 98% 減)。失敗や欠落の場合は以前の設定に一度だけ戻る。起動直後の最初の強制の後の確認は約 4.95 秒まで続ける。⑤ `7da6d80` (C12) 周期スキャンの子孫の探索に親 → 子の索引 (結果と順序は同じ)。⑥ `1e5d262` STABLE (200 ms)・PERSISTENT (1 秒) の制限の中で飛ばしたスレッドのイベントを、制限が明けた時に 1 回確かめ直す (`queueSeq` で、確認より前にキューに入ったイベントは覆う)。Gate2: 最初の 5 コミットは 6 往復目で PASS、`1e5d262` は 3 往復で PASS (保留 1 件、§10-E)。400/410 PASS (10 件 SKIP) | 2026/12/03 |
| 未リリース STEP 2 ④ | **瞬時の撲滅** (5 コミット): ① `4182e41` 非 CRITICAL の要求の重複の除去を純粋関数に (`DedupNonCritical`)。② `a74c0b2` ETW に CPU の優先度のキーワードを足し (`0xB0`)、スレッドの優先度が下がったら、そのプロセスを全フェーズで確かめる。③ `e6a0a5a` スレッド単位の EcoQoS の解除 (優先度は変えない)、100 ms ごとに 1.2 秒の確かめ直し、Safety Net のたびに 8 プロセスずつの救済。④ `1e1030d` 強制に失敗したら 1 秒控える。⑤ `0627933` 仕様書。Gate2 は 3 往復で上限終了 (指摘 7 件すべて採用。3 往復目の修正は Codex 未確認)。下げた優先度は戻さない (ユーザーの決定) | 2026/12/03 |
| 未リリース [ENG-3] | `ac2d655` 優先度の低下の確かめ直しの刻みを 100 ms → 200 ms (窓 1.2 秒は維持)。待機時の制御ループの起床が約半分になる。遅れて付いた EcoQoS の解除は最大約 100 ms 遅くなる (実測 p99 202 ms 以下) | 2026/12/03 |
| 未リリース B4 | `b9c1f74` 働いていなかった Job Object の仕組み (割り当ては毎回アクセス拒否で失敗) を削除。停止は 8 ステップ、DEBUG の Stats から jobs を除いた。動作は変わらない | 2026/12/03 |
| 未リリース [ENG-2] | `2f1a365` 追跡の前 (親の起動の要求がキューにある間) に起動した子・孫を、ETW の経路で追跡する (以前は周期スキャンまで最大 20 秒、EcoQoS が外れなかった)。DEBUG のログ `[TRACK] Early child:`・`[SCAN] Picked up:` を追加 | 2026/12/03 |
| 未リリース [ENG-5]・[ENG-1] | `7368785` CRITICAL の要求が 1 回の上限 (512 件) を超えた残りの処理、`bc97bdc` 名前の違うリンク先の実体の単独起動の追跡 (レジストリには書かない)、`8f1ac08` 親の削除より先に受け付けた子の取りこぼしの修正 | 2026/12/03 |
| 未リリース [ENG-4] | `068a5bb` スキャンのプロセスの一覧を Toolhelp から `SystemBasicProcessInformation` (クラス 252) に替え、使えない環境では自動で Toolhelp に戻す。待機時の Service の CPU 約 0.21% → 0.13% | 2026/12/04 |
| 未リリース [ENG-7] | `7dfc87a` 長さ 257〜260 文字の実体のパスを解決する (以前は `\\?\` 込みの長さで判定して失敗。リンクで登録した対象の実体のパスの PowerThrottling の記録が書かれなかった) | 2026/12/04 |
| 未リリース [ENG-8] | `e1a1bb1` 対象が変わらない設定の読み込みでは対象の世代を進めず、削除した親の記録も消さない。コールバックは追跡中の親と世代を組で読む (親の終了と読み込みが重なったときの子の取りこぼし) | 2026/12/04 |
| 未リリース [ENG-10] | `6ddf9bb` 設定の読み込みの追跡の判定を、親の有無から系譜 (追跡した理由) に変えた。対象を変えない読み込みでは何も外れず、対象を外すと系統が同じ回に外れる | 2026/12/04 |
| 未リリース [ENG-11] | `b51c679` 終了で外した追跡中のプロセスを 3 秒間「終了した親」として残し (ハンドルつき)、子を起動してすぐ終了する親の、遅れて届く子の起動の通知を拾う | 2026/12/04 |
| 未リリース [ENG-12] | `8fc3829` プロセスの一覧の親 PID が、PID の再利用で後から起動した別のプロセスを指すとき、親子と扱わない (生成の順で判定) | 2026/12/04 |
| 未リリース [ENG-13] | `ffe7b2f` ETW のイベントの取りこぼし (`EventsLost`) だけでは以前の設定に切り替えず、始まりと止まりを INFO で記録する。切り替えはリアルタイムのバッファの損失が 2 回続けて増えたときだけ | 2026/12/04 |

---

## 8. クラッシュインシデント記録

### Incident #1: UnLeaf_Service_20260419_204543.dmp

| 項目 | 内容 |
|------|------|
| 発生日時 | 2026-04-19 20:45:43 |
| 稼働バージョン | v1.1.1 |
| 連続稼働時間 | 約52時間 (2026-04-17 16:17 起動) |
| dump ファイル | `build\Release\crash\UnLeaf_Service_20260419_204543.306.dmp` |
| 再起動日時 | 2026-04-19 22:45:13 (クラッシュ約2時間後) |

**クラッシュ直前ログ:**
```
2026-04-19 20:17:50.661  I [REGISTRY] VerifyAndRepair: checked 6 IFEO + 6 PT, repaired 0
(28分間ログなし — アイドル期間)
20:45:43  → CrashFilter 発火 → dump 生成
```

**根本原因:** `RemoveTrackedProcess()` が `jobObjects_.erase(pid)` を行わないため、
root process 終了のたびに `JobObjectInfo`（OS Job Object HANDLE）が `jobObjects_` に
stale エントリとして蓄積し続ける。chrome.exe の頻繁な起動・終了により52時間で
ハンドルテーブルが圧迫され、`CreateJobObjectW()` / `OpenProcess()` が NULL を返す
→ NULL ハンドル使用 → Access Violation → CrashFilter → dump 生成。

**修正:** §9.16 (v1.1.2) で `RemoveTrackedProcess()` に `jobObjects_.erase(pid)` を追加。
再発なし。

### Incident #2 / #3 および 2026-08〜09 のクラッシュ: 根本原因確定 (2026-09-26)

**結論:** `EngineCore::InitialScan()` の `collectDescendants` が親 PID リンクの循環で無限再帰し、エンジンスレッドのスタック (1 MB) を使い切って異常終了していた。内蔵ダンプが 0 バイトだったのは、フィルタが同じ枯渇スタック上で `MiniDumpWriteDump` を実行し二重障害を起こすため。

**証拠 (WER ダンプ 9 件、`D:\IDE\Claude\UnLeaf\#dump\` に保管):**

| 日時 | 稼働時間 | 備考 |
|------|---------|------|
| 2026-08-14 09:25:15 / 09:25:49 | 4 秒 / 4 秒 | v1.1.6 (PDB なし) |
| 2026-08-21 18:27:49 → 18:28:02 | 2 日 8 時間 → 3 秒 | v1.1.6 (PDB なし) |
| 2026-08-24 15:39:47 → 15:40:01 | 6 時間 27 分 → 3 秒 | v1.1.6 (PDB なし) |
| 2026-09-02 17:43:10 → 17:43:25 | 23 時間 15 分 → 5 秒 | v1.1.7 (PDB 一致) |
| 2026-09-23 04:10:20 | 7 日 2 時間 | v1.1.7 (PDB 一致) |

- 9 件全てで、クラッシュスレッドのスタックに `InitialScan` ラムダ + `ToLower` の同一リターンアドレスが各約 7,100 回並ぶ。障害位置はスタック限界 +0xFE8 付近で、8 月 (v1.1.6) と 9 月 (v1.1.7) で同じ
- 09-23 のダンプで元の例外 `0xC00000FD` (スタックオーバーフロー) を直接確認。継続中のループは PID `12948` ↔ `2036` の 2 周期 (ヒープが mini ダンプに無いためプロセス名は不明)
- 循環の発生: 対象プロセスの元の親 (ランチャー等) が終了し、その PID が対象自身の子に再利用される。Toolhelp は親 PID を検証しない。`InitialScan` は起動時・設定リロード時・NORMAL モード 20 秒周期 (§9.18) で走るため、稼働 6 時間〜7 日後に発症し、SCM 再起動後も同じプロセス表なので起動 3〜5 秒後に再クラッシュした (4 組)
- 0 バイトの機序: `CrashFilter` は枯渇したスタック (フィルタ突入時で約 8 KB) 上で `MiniDumpWriteDump` を呼ぶ → `ntdll!LdrpResGetResourceDirectory` 内で二重障害 → KernelBase がフィルタ内の障害を握りつぶす → 空ファイル。WER には二重障害の `0xC0000005 in ntdll` が報告される (Incident #2/#3 の症状と一致)。戻り値は確認していなかった
- 内蔵ダンプは 2026-05-07 以降 17 件全て 0 バイト。WER LocalDumps は同じクラッシュで全て有効ダンプ (約 1.7 MB)。開発機では他ソフトの LocalDumps キーの副作用で既定値により出力されていた (UnLeaf 専用エントリなし)

**Incident #2/#3 との関係:** 同一症状 (`0xc0000005 in ntdll`、ダンプ 0 バイト)。当時のダンプが無いため同一原因は**推定**。

**修正 (v1.1.8 / 2026-09-27 リリース済み):** `engine_core.cpp` の `collectDescendants` にルートごとの visited 集合 (ルート含む) を追加。循環なし入力では結果・順序とも従来と同一 (Engine_Specification §12.10)。

| 検証 | 結果 |
|------|------|
| ラボ再現 (実コードと同形の再帰 + PID 循環、1 MB スレッド) | 現行フィルタ: `0xC0000005`・ダンプ 0 バイト (本番と同じ)。修正版: クラッシュせず該当の子を 1 件返す |
| ランダムなプロセス表 (循環なし 12,000 / 循環あり 12,000) | 循環なし: 旧実装と要素・順序が完全一致。循環あり: 全件終了し、結果集合が「到達可能な子孫」と完全一致 (重複・ルート混入なし) |
| Release ビルド / ユニットテスト | 警告ゼロ / 151/151 PASS (`build\Release` に反映済み) |

**PDB の所在 (重要):** 実機に配備中の修正前 v1.1.7 バイナリと対応する `UnLeaf_Service.exe` / `.pdb` (2026-08-31 23:57 ビルド) は `#BACKUP\20260926_BK\` に退避済み。`#dump\` の 9/2・9/23 のダンプの解析にはこの PDB が必須 (`build\Release` の PDB は修正版に置き換わった)。

**状態:** v1.1.8 としてリリース済み。実機で親 PID の循環が再発していないため、修正の実機での実証は未了。

**ダンプ運用の決定:** 内蔵ダンプ (`crash_handler`、`CrashDump` 既定 0) はコード変更なしで維持。確実な取得は OS 標準の WER LocalDumps を推奨し、手順を Engine_Specification §11.6 / README / README_EN に記載済み。内蔵ダンプ機能の廃止は別タスク (未着手)。実機 `UnLeaf.ini` は 2026-10-01 時点で `CrashDump=0` (変更はユーザー判断)。

**運用上の注意:**
- ダンプ解析にはそのバイナリに対応する PDB が必須。`build.ps1` は `build` ディレクトリを削除するため、配備したバイナリの PDB はリリースごとに別途保管すること (8 月分のダンプは v1.1.6 の PDB が無く関数名を解決できなかった)
- Fix 3 (`ReopenProcessHandle` の MSDN 準拠修正、コミット `924f207`) は適用済みのまま。Fix 1 (`WT_EXECUTEONLYONCE` → `WT_EXECUTEDEFAULT`) は、Incident #2/#3 が本件と同一原因なら不要。UNLEAF_RACE_DEBUG インフラ (CMakeLists option・scoped_handle.h・LOG_RACE マクロ) はコードに保持 (既定 OFF、Release への影響なし)

### Incident: DEGRADED_ETW — 孤児 ETW セッション (2026-09-27 確定・v1.1.8 で恒久対策)

- **症状**: 再起動のたびに、ETW セッションが 4 分後に Cold-dead を検知して `DEGRADED_ETW` へ縮退することを繰り返した
- **根本原因**: 9/23 04:10 にクラッシュしたプロセス (PID 5028) の `UnLeafProcessMonitor_5028` セッションが OS に残存 (`logman query -ets` で確認)。マシンは 9/16 以降再起動されておらず (高速スタートアップ) セッションが消えず、以後の新セッション (例 `UnLeafProcessMonitor_32600`) はイベントを配信できなかった
- **暫定対応 (実施済み)**: 管理者権限で `logman stop UnLeafProcessMonitor_5028 -ets` → `Restart-Service UnLeafService` → 0.7 秒後に `[ETW] First callback received` を確認
- **恒久対策 (v1.1.8)**: `ProcessMonitor::Start()` に `CleanupOrphanedSessions()` を追加 (`process_monitor.h/cpp`)。自 PID 以外の `UnLeafProcessMonitor_*` を `QueryAllTracesW` で検出し `ControlTraceW(STOP)`。管理者権限の隔離ラボ (`UnLeafProcessMonitor_LABTEST_*`) で自セッション温存・他セッション停止・無関係セッション不可侵を確認。非管理者のコンソール実行では no-op に縮退し回帰なし
- **未確認**: 次に孤児が発生した際の、実機での自動解消
- クラッシュ修正 (`collectDescendants`) とは別コード (ETW 側)

---

## 9. リリース履歴・手順

### リリース履歴 (GitHub Release)

| バージョン | 日付 | 内容 |
|-----------|------|------|
| v1.0.0 | 2026-03-06 | Open Source Engine Core 初版 (Phase A/B 長期計測合格) |
| v1.0.1 | 2026-03-09 | バグ修正 4 件・engine_logic 分離 + EnginePolicy・GitHub Actions CI 導入 |
| v1.0.2 | 2026-03-16 | ETW 信頼性改善・Manager ロギング統一・ウィンドウ位置保存・Virtual ListView ライブログ |
| v1.0.3 | 2026-03-25 | ログローテーション完全安定化・シーケンス逆転修正 |
| v1.1.0 | 2026-03-26 | メモリ安定化・RegistryPolicyManager v5・CPU 暴走対策・プロアクティブポリシー |
| v1.1.1 | 2026-04-10 | ProcessMonitor Hardening・CrashDump opt-in |
| v1.1.2 | 2026-04-20 | jobObjects_ ハンドルリーク修正・ETW ヒープ断片化抑制 |
| v1.1.3 | 2026-04-28 | EcoQoS 根本要件保証・ETW cold-dead 検知 |
| v1.1.4 | 2026-05-01 | ETW コールバック非ブロッキング化・観測性強化 |
| v1.1.5 | 2026-05-04 | ETW `MatchAnyKeyword` 根本修正・バッファ拡張 |
| v1.1.6 | 2026-06-12 | SCM Recovery Actions |
| v1.1.7 | 2026-09-01 | Manager UI 多言語化 + メニューバー (CHANGELOG 日付は 2026-08-31) |
| v1.1.8 | 2026-09-27 | InitialScan 無限再帰修正・孤児 ETW セッション除去・ライブログ表示ポリシー |
| v1.1.9 | 2026-10-01 | DEBUG 表示修正・ラベル i18n・設定ファイル一本化・バージョン表記修正 (Manager のみ) |

### リリース手順

1. `/docs-sync` でドキュメント・配布ページを同期する。バージョンを上げる場合は `types.h` の `VERSION` と `resources/version.h` を同時に更新する (バージョン変更はユーザーの明示指示が必要)
2. コミット → タグ → push → ZIP 作成 (ユーザー実施) → `gh release create` は **`docs/GitHub_CI_Operation.md` §10 のテンプレート**に従う。`git push origin main` ではタグは送られないため、`git push origin vX.Y.Z` を別途実行する。git commit / push はユーザーが行う
3. Release 公開後、ZIP の SHA-256 と最新スクリーンショットを `release.md` に反映してコミットする (v1.1.9 で実施)
4. 配布ページ (`D:\IDE\Claude\otimusya_Astro` (2026-12-01 に `D:\IDE\Antigravity` から移動) の `src/content/raw/unleaf.html` と `src/data/posts.ts` の `updatedDate`) は UnLeaf セッションから直接 commit・push してよい (リポジトリは `itbizmonky/neomusha-blog`)

---

## 10. 設計判断の記録 + バックログ

### 10-A. Manager UI 多言語化 + 基本メニュー (v1.1.7 リリース済み)

`src/manager/` 配下のみの改修 (Engine/Service 無変更)。実行計画・修正履歴は `.claude/plans/UI_Localization_Menu_Plan.md`。経緯: 1 回目 (9 言語) は「言語過多」「言語切替でレイアウトが崩れる」「ライブログは英語固定であるべき」の 3 点で全面切り戻し。2 回目 (v2) も「対象ラベル・ライブログのフォントが変わる」「ボタン文字が大きすぎる」と指摘され、言語追従フォントを 5 ボタンのみに縮小 (v3) して確定。

| 項目 | 現状 |
|------|------|
| UI 文字列の外部化 | JSON 原本 → ビルド時に C++ ヘッダへ埋め込み (実行時ファイル I/O なし)。日英 2 言語・48 キー (`strings_{ja,en}.json` → `scripts/gen_strings.ps1` → `generated/strings_data.h`) |
| レイアウト完全固定 | 言語切替で座標・サイズが一切変わらない。`ComputeLayoutMetrics`/`MeasureButtons` は言語非依存の固定リファレンスフォントで計測。対象 `LISTBOX` に `LBS_NOINTEGRALHEIGHT` |
| 言語追従フォント | 5 つのオーナードローボタン (`fonts_.btnFit`) のみ。英語は Bahnschrift → Segoe UI Variable Display → Segoe UI。サイズ上限は元の `fonts_.sm` と同じで、はみ出す場合のみ縮小するセーフティネット方式 (「最大化」はしない)。対象ラベル・ステータス・ライブログ全般は常に Yu Gothic UI 固定 |
| ライブログ | 表示エリア (列見出し・トグル・コンテキストメニュー・ログ本文・フォント) は翻訳・フォント切替とも対象外 (英語固定)。ただしラベル「ライブログ:」/「Live Log:」は v1.1.9 から言語に追従 |
| 言語設定の保存先 | v1.1.9 から `UnLeaf.ini [Manager] Language=ja/en`。旧 `manager_language.txt` は初回起動時に自動移行する (未リリース ① から、移行後も削除しない)。`Language` のキー・値のみ大文字小文字非依存 (他の `[Manager]` キーは従来どおり大文字小文字を区別)。`config.h/cpp` は公開 (OSS) Service ビルドにも入るため Manager 非公開型に依存させず、言語は文字列コード ("ja"/"en") で保持 |
| メニューバー | File > 終了 / 設定 > 言語 (`menu_bar.h/cpp`) |

### 10-B. ライブログ表示仕様 (v1.1.9 で確定)

- 3 つの独立したスイッチ: `LogLevel` (ERROR/ALERT/INFO/DEBUG。ファイルへ出力する範囲を Service 側で決定)・`LogEnabled` (出力の ON/OFF、Log Output トグル)・ビューア側の一時停止
- Manager のライブログは**表示のみ**の絞り込み (`log_display_policy.h`): DEBUG は常時表示 (opt-in 済みの意思表示のため)。INFO は既知の技術的メッセージ (VerifyAndRepair・起動配線・設定リロード内部など) を非表示。ERROR/ALERT 等は常時表示し、既知の ETW 警告は平易な英語に言い換える。`UnLeaf.log` 自体は全件保持
- Manager 自身のロガーレベルは既定 (INFO) のまま。`SetLogLevel()` を呼ぶのは Service プロセスの `engine_core.cpp` のみ
- **不採用 (ユーザー判断 2026-10-01): ログ停止インジケータ (赤チップ)**。理由: ① Log Output トグルの色で ON/OFF は既に判別できるため冗長。② 赤い「停止」表示は深刻なエラーが起きたと誤解されるおそれがある。再提案しないこと (経緯は Manager_Specification §G)

### 10-C. バージョン管理の一元化 (v1.1.9)

`resources/version.h` (`UNLEAF_VER_MAJOR/MINOR/PATCH/BUILD`) を `app.rc` / `service.rc` が共有する。バージョンアップ時は `types.h` の `VERSION` と同時に更新する (CLAUDE.md にルール化済み)。`.gitignore` で `!resources/version.h` を allowlist 済み (公開の `service.rc` が include するため必須)。

### 10-D. 第三者AIレビュー (xreview、2026-11-29 導入)

| 項目 | 現状 |
|------|------|
| 目的 | Claude の成果物 (実装計画・コード差分) を他社AIが独立してレビューし、設計と実装を良くする。ユーザーに届くのは、Claude とレビューAIの双方が OK したものだけにする。承認を取ることや議論すること自体は目的にしない |
| レビューAI | OpenAI Codex (GPT-6.2 Astra と Sol)。Codex CLI を読み取り専用のサンドボックスで、画面なしで実行する。認証は ChatGPT アカウントのサインイン。2往復目以降は、同じモデルなら前回の会話の続きとして送る |
| モデルと effort (2026-12-04〜) | クレジットの消費を抑えるため、Astra は high・xhigh だけを使う。Gate1 の 1 往復目は Astra high、中核 (`engine_core` の並行処理・ETW・IPC・セキュリティ。`-Core`) の Gate2 の 1 往復目は Astra xhigh、中核の直しの確認は Astra high。通常の Gate2 は Sol high、それ以外の直しの確認は Sol xhigh、軽い変更と設計書・テストの直しの確認は Sol medium。スクリプトが自動で選び、消費クレジット (概算) を表示する。続きの会話には変わった分だけを送り、毎回の固定の部分も絞った。削減の見込みは中核のタスクで 2〜3 割 (未実測。2〜3 タスク後に確かめる) |
| 関門 | Gate1 = コード変更を伴う計画（方向性だけを見る。原則1往復）、Gate2 = 差分（コード、および `docs/` 配下の設計書。docs-sync の更新や、設計書だけの変更も対象。実装の細部はここで見る）。どちらも最大3往復。製品のコードに blocker・major が残れば両論を並べてユーザーが判断し、それ以外は Claude が直して「上限で終了」と記録する |
| 収束の工夫 (2026-11-30〜) | ユーザーが承認した「守る範囲」（守る場面と守らない場面）を重大度の基準にし、範囲外の指摘はバックログに回す。2往復目以降の新しい重大な指摘は、前回の修正が原因のものだけにする。大きな改修は領域ごとに分け、それぞれ commit まで進める |
| 軽い変更とコミットの分割 (2026-12-01〜) | 軽い変更（`docs/` の設計書だけ、`resources/strings/` の文字列だけ）は effort medium の 1 往復。blocker・major が出たら通常どおり最大 3 往復、minor・nit だけなら仕分けて直し、再レビューせずに記録する。Engine の改修は、レビューは 1 回のまま、コミットを独立して戻せる単位に分ける（各コミットは単独でビルドとテストが通る） |
| 対象と往復の絞り込み (2026-12-02〜) | 送るのは製品・設計書の差分と、計画の設計・合否の基準だけ。測定の道具と手順の細部は送らず、測定の結果で確かめる。性能・遅延や原因の不確かな不具合は、実機で原因と効果を確かめてから計画を書く。途中で見つけた改善・調査は別のタスクにする。きっかけは STEP 2 ② で、13 往復・40 件の指摘の約 7 割が測定・設計書・文言に対するもので、不合格の原因はレビューではなく測定で見つかったこと |
| 報告 | 計画と完了報告の末尾にレビュー結果を付ける。Codex の指摘に反論・保留したものは、1件ずつ要点と理由を載せる（ユーザーが記録を開かなくても分かるようにする） |
| 選定理由 | Google の個人向けプランは、他社エージェントから CLI を呼ぶことを規約で認めていない。GitHub 上のレビューBotは push 後のレビューになるため、要件を満たさない |
| 実装 | `/xreview` スキル (`.claude/skills/xreview/`。.gitignore 対象)。設計書は `.claude/plans/ThirdParty_Review_Design.md`、レビューログは `.claude/reviews/` |
| 0 バイトのファイルの防止 (2026-12-04〜) | Codex が `>` を含む検索パターンをシェルに渡すと、引用符が崩れて `>` のあとの語が空のファイルとしてリポジトリに作られていた (読み取り専用のサンドボックスでも)。`reviewer_prompt.md` に `>`・`<` を書かない指示を足し、`run_review.ps1` は Codex の実行のたびに、その間にできた git 管理外の 0 バイトのファイルを消して `NOTE:` で知らせる (`Remove-StrayEmptyFiles`。`.git`・`build`・`dist`・バックアップ・`.claude\reviews` は見ない) |
| 実績 | 2026-11-30 に本番適用を開始。最初の改修を 4 つに分けた。1 つ目 (設定ファイル) は Gate1・Gate2 とも 3 往復で PASS (指摘は Gate1 が 6 → 1 → 1 件、Gate2 が 5 → 3 → 1 件)。Gate2 で、UTF-16 の INI を上書きする経路などの実際の不具合を見つけた。2 つ目 (登録名の検証) は Gate1 が 3 往復で PASS。Gate2 は 3 往復で合意不成立になり、ユーザーの判断で 4 回目に PASS (指摘は 5 → 3 → 2 → 0 件)。既存の `\\?\C:/` 形式のパスを消す経路と、`=` を含むパスでレジストリの設定を解除できない経路を見つけた。3 つ目 (レジストリ) は Gate1 が 3 往復 + 1 往復、Gate2 が 3 往復でどちらも合意不成立。Gate2 では、定期検証が追跡対象なしで止まる、修復が先行記録を通らない、同名の別パスを残すと外したパスの記録が残る、といった実際の不具合を見つけた。4 つ目 (サービス登録まわり) は Gate1 が 3 往復 + 1 往復、Gate2 が 3 往復でどちらも合意不成立。Gate1 では、予約済みの再起動との競合 (解除の間はサービスを無効にする方式へ)、旧版の Service が停止時に記録を消すこと (削除を失敗させる保持の方式へ) など、設計を見直す指摘を受けた。Gate2 では、保護が途切れる隙と、記録が残っているのに再開できる経路を見つけた |
| 今後 | 改修 4 つ完了 → Phase 2 (Stop フックで強制) → Phase 3 (5〜10タスク後に効果を評価)。利用条件が変わったときの扱いは設計書 §8 |

### 10-E. バックログ

| 項目 | 優先度 | フェーズ | 備考 |
|-----|--------|---------|-----|
| WDAC ポリシー対応 | 中 | C | ctest 直接実行 PASS を確認済み。現環境では実害なし |
| ThemePalette 構造体への `clr*_` 集約 | 低 | C | RGB 重複解消済み (§8.28)。テーマ切替の要望が出るまで保留 |
| 内蔵ダンプ機能 (`crash_handler`) の廃止検討 | 低 | C | ダンプが 0 バイトになる問題あり。当面は WER LocalDumps を推奨して維持。別タスク (未着手) |
| `docs/UI_RULES.md` のヘッダ・内容確認 | 低 | A | v1.1.7 の多言語化・メニューバーの反映要否が未確認 |
| `ProcessMonitor` のイベントの選別のテスト | 低 | B | 他のプロバイダーのイベントを `GetProviderEventCount()` が数えないことを、ETW のセッションなしで確かめる口がない (非公開の静的コールバックに偽のイベントを渡す必要がある)。STEP 2 ① の Gate2 で保留 |
| ETW のテストの監視プロセス | 低 | B | 並行する開始・停止のテストがデッドロックしたとき、期限切れの終了の直前に遅れたワーカーがセッションを開始しうる。終了の前の名前での停止にも期限がない。テストを監視する親プロセスが期限を持ち、子の終了後にそのテストのセッションを回収する構成を、次のテストの改修で検討する。STEP 2 ① の Gate2 で保留 |
| テストが Service の干渉で時々失敗する | 低 | B | 開発 PC の UnLeaf の Service は `claude.exe` を対象にしているので、Claude Code から起動したテストのプロセスも追跡し、スレッドの優先度を上げる (`ThreadThrottleTest.ConservativeModeRaisesOnlyLowPriorityThreads` が 1 回失敗。2026-12-05 に原因を確定)。直し方は別のセッションで計画中 (ユーザーの承認待ち) |
| CI の ETW のテストが時々失敗する | 低 | B | 原因は未確認。`ProcessMonitorTest.LowLatencySessionReportsALoweredThreadPriority` が GitHub Actions で時々失敗し、`20d87e1`（待つ間に下げ直す）の後の最初の CI も別の形（下げの通知は届くが、対象のスレッドのものがない）で失敗した。開発 PC では再現しない。`41055bb` で ETW のテストを 1 つずつ実行する手順に分け（再実行はしない）、失敗時に通知の PID・TID を出すようにした。`41055bb` の CI は成功（2026-12-04）。1 回の成功では改善を示せないので、以後の CI の成否を見て、次に失敗したらその記録から調べる（別のタスク） |
フェーズ定義:
- Phase A: 安全性・保守性強化 (コード変更小・リスク低)
- Phase B: テスト可能性向上 (関数抽出 + テストコード追加)
- Phase C: インフラ・UX 改善 (長期・条件付き)

### 10-F. 「瞬時の撲滅」の調査と実装 (2026-12-02〜12-03、STEP 2 ④)

ユーザーの依頼「EcoQoS が発火・再発火した瞬間に撲滅できる仕組みは可能か。ポーリングが CPU 負荷の原因ではないか」への調査の結果。

| 項目 | 結果 |
|------|------|
| EcoQoS の変化の通知 | **無い**。登録済みの ETW のプロバイダー (Kernel-Process・Kernel-Power・Kernel-Processor-Power・Win32k・ProcessStateManager など) にも、公開の資料にも見つからない。カーネルドライバーやフックは採らない |
| 確認の費用 | プロセス単位の状態の読み取り 0.18 µs、スレッド単位 0.12 µs (スレッドの EcoQoS も読める)。CPU を使うのは確認ではなく、確認で見つけたあとの強制 (PC 全体のスレッドの一覧 33 ms、STEP 2 ② の A5) と、ETW のイベントの量 (C11) |
| 除外・HIGH で防げるか | **防げない**。アプリが自分で付けた EcoQoS は、PowerThrottling の除外があっても、優先度が HIGH でも効く (i5-14400F で、付けると 99〜100% が E コアに移る。4 通りの組み合わせすべて)。除外が効くのは、OS が自分の判断で付ける場合 (`ControlMask=0`) だけ |
| OS の自動の付与 | デスクトップ・電源接続・ウィンドウのないプロセスでは再現しなかった。今の検出は `StateMask` だけを見るので、アプリが「OS 任せ」(`ControlMask=0`) に戻した状態は検出しない |
| 調査時の案 | (1) EcoQoS の付与と同時に起きるイベント (スレッドの生成、CPU の優先度の変更、前面のウィンドウの切り替え) でその場で確かめる。(2) 1 つのタイマーで全プロセスを安く見回る (250〜500 ms、`ControlMask` も確かめ、崩れた所だけ直す)。(3) A5 で強制を軽くする。前提の確認として、STEP 2 ② の測定 0 回目に E1 (同時に起きるイベント) と E2 (そのイベントの量) を入れた |
| 実装した内容 (2026-12-03) | 案 (1) のうち CPU の優先度の変更をきっかけにした確認と、案 (3) 相当の軽い強制 (STEP 2 ② の A5) に、スレッド単位の解除・確かめ直し・救済を加えた (§7)。前面のウィンドウの切り替えと、全プロセスの周期の見回り (案 (2)) は採らなかった。解除した後に、アプリが下げた優先度は戻さない |
| 測定の注意 | `claude.exe` が対象なので、Claude Code から起動したプロセスは UnLeaf に子として追跡される。効果の測定は WMI から起動する (`.claude/measure/eco_effect.ps1`)。速さ (スループット) は揺れが大きいので、E コアで動いた割合で判断する |

---

**Claude Code への指示**:
本ファイルは現在の作業状況を補足するための参考情報であり、設計判断は CLAUDE.md を最優先とする。
このファイルを読み込み、環境調査をスキップして作業を再開してください。
作業終了時には、必ずこのファイルを更新してください。
