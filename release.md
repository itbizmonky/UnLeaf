# 🍃  UnLeaf v2.0.0 — EcoQoS をより速く・より確実に外すエンジン + Manager の刷新

Windows 11 / 10 向けゼロオーバーヘッド EcoQoS オプティマイザ **UnLeaf** のメジャーアップデート **v2.0.0** をリリースしました。
エンジン (`UnLeaf_Service.exe`) と Manager の両方を大きく改修しました。設定ファイル (`UnLeaf.ini`) と対象の一覧は、そのまま引き継がれます。

- README: [English](README_EN.md) | [日本語](README.md)
- 詳細な仕様はこちら: [Technical specifications](docs/Engine_Specification.md)
- 変更の一覧: [CHANGELOG](CHANGELOG.md)

---

## ⚡ v2.0.0 の変更点 (What's New)

### 🚀 EcoQoS をより速く外す

同じ PC で v1.1.9 と交互に測った結果です。

| 項目 | v1.1.9 | v2.0.0 |
|------|--------|--------|
| EcoQoS が付いてから外すまで (中央値) | 約 1.1 秒 | 約 26 ms |
| 対象を 1 つ起動したときの捕捉 | 約 2 秒 | 約 28 ms |
| 対象を 30 個同時に起動したとき | 1.1〜1.5 秒 | 約 0.2 秒 |
| 起動 1 回あたりの CPU | 49〜55 ms | 0〜2 ms |
| メモリ (作業セット) | 約 11.8 MB | 約 8.2 MB |
| 待機時の CPU (論理 CPU 1 個に対して) | 約 0.1% | 約 0.1% (同等) |

### 🧵 スレッド単位の EcoQoS も外す

v1.0.0 から、個々のスレッドに付いた EcoQoS が外れていなかった不具合を修正しました。また、対象が優先度を下げたときにもすぐ確かめるため、アプリが自分で付けた EcoQoS も素早く外れます。

### 👶 子プロセスの取りこぼしを修正

親の追跡の前に起動した子、起動してすぐ終了する親 (ランチャー型のアプリ) の子、プロセス ID の再利用による取り違え、設定の読み込みで追跡が外れる問題、名前の違うリンク先、長いパス (257〜260 文字) などを修正しました。

### 🗂️ レジストリの扱いを改善

- レジストリに書くのは、設定した対象だけになりました。以前は、対象が起動した子プロセスの名前 (ビルドツール、ブラウザー、インストーラーなど) にも書いていました。すでに書かれた値は、サービスの停止・登録解除・最初の設定の同期で元に戻ります。
- UnLeaf が変えた値と元の値を記録し、ほかのツールが設定した値は消さずに元に戻します。記録の形式が新しくなりました (旧版の記録は自動で変換されます)。

### 🛡️ 安定性とセキュリティの強化

- 長い名前やパスのログで、サービスが止まることがある不具合を修正しました。
- ETW (プロセスの監視) の回復を強化しました。
- 設定ファイル・IPC (Manager とサービスの通信)・インストール先のフォルダーの扱いを強化しました。
- 対象の名前は追加のときに確かめます (よく使う ASCII の記号は使えます)。設定の保存は一括で行い、読めない設定ファイルは上書きしません。

### 🎨 Manager の刷新

- 新しいデザイン: 行ごとのスイッチ、実行中の数、入力中の候補、並べ替え、状態の帯、配色 (UnLeaf 標準 / Windows に合わせる)。
- ライブログは、選んだ言語 (日本語 / 英語) の平易な文で表示します。ON/OFF のスイッチと、1 分ごとの回数の行があります。コピーと書き出しは元のログの行のままで、`UnLeaf.log` も変わりません。
- 起動が速くなり (窓が見えるまで約 77 ms)、待機時の負荷も下がりました。
- ヘルプのメニューを追加しました: 画像つきの使い方・公式配布ページ・GitHub へのリンク (管理者の権限ではなく、いつものブラウザーで開きます) と、バージョン情報 (Manager とサービスの版、ライセンス、正規の配布元。2 つの版が違えば警告します)。
- 状態の帯の表示を、「保護しています」「保護できていません」から、何をしているかを表す「効率モードを解除しています」「効率モードを解除できていません」に変えました (英語は「Lifting Efficiency mode」。効率モードはタスクマネージャーでの EcoQoS の呼び名です)。

---

## 📦 一般ユーザーの方へ (インストール方法)

ソースコードをビルドする必要はありません。今すぐ使い始めることができます。

1. [Releases](../../releases) ページにアクセスします。
2. 最新の `UnLeaf_v2.0.0.zip` をダウンロードし、管理者だけが変更できるフォルダー (例: `C:\UnLeaf`) に解凍します。
3. `UnLeaf_Manager.exe` を実行します (初回のみ、サービス登録のために管理者権限の確認ダイアログが出ます)。
4. 最適化したいアプリ (例: `discord.exe`, `obs64.exe`) をリストに追加し、「サービス登録・実行」を押すだけです。
5. あとは Manager を閉じても、静かなエンジンが常にあなたの PC を守り続けます。

> 管理者以外のアカウントでも変更できるフォルダーに置いた場合は、Manager のライブログに置き場所の案内が出ます。動作に影響はありません。

### 既存ユーザーの方へ (v1.1.x からの更新)

1. Manager を閉じます。
2. 管理者のコマンドプロンプトで `sc stop UnLeafService` を実行し、サービスを停止します。
3. `UnLeaf_Service.exe` と `UnLeaf_Manager.exe` を上書きします。
4. `sc start UnLeafService` でサービスを開始します。

サービスの再登録は不要です。レジストリの記録は新しい形式に自動で変換されます。

> **旧版に戻す場合**: 先に v2.0.0 の Manager で「サービス登録解除」を行ってください。旧版は新しい形式の記録を読めません。

---

## 🛠️ 開発者・ギーク向け (ビルド手順)

本リポジトリには、UnLeaf の心臓である `UnLeaf_Service` の完全なソースコードが含まれています。

### ビルドコマンド
```powershell
git clone https://github.com/itbizmonky/UnLeaf.git
cd UnLeaf
mkdir build
cd build
cmake ..
cmake --build . --config Release
```

### テスト実行
```powershell
ctest --test-dir build -C Release --output-on-failure
# 管理者の権限が要るテストは、管理者でない実行ではスキップされます
```

---

## ⚠️ 既知の問題

特になし。

---

**Build Note:**
- Windows Native C++ / Compiled with MSVC
- SHA-256: (FFE33246A7ECA904C25E2E032FE298D3330529D06AB32650230BFB80CE888EBF)

---

### UnLeaf promotional photos
<img width="1376" height="768" alt="Gemini_Generated_Image_wg9r5cwg9r5cwg9r" src="https://github.com/user-attachments/assets/a7c0f3eb-866c-43f8-b421-36df078e5fb9" />

### UnLeaf Manager UI
**Dark Color**
<img width="560" height="446" alt="UnLeaf Manager (dark)" src="https://pub-b819119e85ec4307b813cdad4c8af5a9.r2.dev/unleaf/unleaf_e8586dfc.png" />
**Light Color**
<img width="560" height="446" alt="UnLeaf Manager (light)" src="https://pub-b819119e85ec4307b813cdad4c8af5a9.r2.dev/unleaf/unleaf_1e6a3433.png" />
