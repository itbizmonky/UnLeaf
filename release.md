# 🍃  UnLeaf v1.1.8 — サービスクラッシュ修正 + ETW監視の安定化

Windows 11 / 10 向けゼロオーバーヘッド EcoQoS オプティマイザ **UnLeaf** のパッチリリース **v1.1.8** をリリースしました。
本リリースはエンジン (`UnLeaf_Service.exe`) の安定性修正 2 件と、Manager のライブログ表示改善を含みます。EcoQoS 解除ロジック自体に変更はありません。

- README: [English](README_EN.md) | [日本語](README.md)
- 詳細な仕様はこちら: [Technical specifications](docs/Engine_Specification.md)

---

## ⚡ v1.1.8 の変更点 (What's New)

### 🛠️ サービスのクラッシュ修正 (稀な条件下のスタックオーバーフロー)

対象プロセスの子孫を辿る内部処理が、特定の稀な条件 (既存の対象プロセスの元の親プロセスが終了し、その PID が対象自身の子プロセスに再利用されるケース) で無限再帰に陥り、サービスがスタックオーバーフローで異常終了する不具合を修正しました。通常の利用では発生しない条件のみで発症します。

### 📡 ETW監視の安定化 (残骸セッションの自動除去)

サービスが `Stop()` を経由せず終了した場合 (クラッシュ等)、その監視セッションが OS 上に残り続けることがありました。Windows の高速スタートアップが有効な環境では、この残骸は OS の完全な再起動まで消えず、以後サービスを再起動するたびに監視が縮退モードに陥っていました。起動時に自分以外の残骸セッションを自動検出・除去するようにし、この問題を解消しました。

### 📝 Managerライブログの表示改善

ライブログに表示される内部ログのうち、一般ユーザーには意味の分かりにくい技術的な内容 (定期的な整合性チェック等) を非表示にしました。エラー・警告は引き続き必ず表示され、既知の警告は平易な英語の説明に言い換えられます。ログファイル自体は変更されず、全件がこれまでどおり記録されます。

---

## 📦 一般ユーザーの方へ (インストール方法)

ソースコードをビルドする必要はありません。今すぐ使い始めることができます。

1. [Releases](../../releases) ページにアクセスします。
2. 最新の `UnLeaf_v1.1.8.zip` をダウンロードし、任意のフォルダに解凍します。
3. `UnLeaf_Manager.exe` を実行します (初回のみ、サービス登録のために管理者権限の確認ダイアログが出ます)。
4. 最適化したいアプリ (例: `discord.exe`, `obs64.exe`) をリストに追加し、「Start Service」を押すだけです。
5. あとは Manager を閉じても、静かなエンジンが常にあなたの PC を守り続けます。

> **既存ユーザーの方へ**: Manager でサービスを停止し、上書きインストール後にサービスを再起動してください。サービスの再登録 (アンインストール→インストール) は不要です。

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
# Expected: 151/151 tests passed
```

---

## ⚠️ 既知の問題

特になし。

---

**Build Note:**
- Windows Native C++ / Compiled with MSVC
- SHA-256: (TBD)

---

### UnLeaf promotional photos
<img width="1376" height="768" alt="Gemini_Generated_Image_wg9r5cwg9r5cwg9r" src="https://github.com/user-attachments/assets/a7c0f3eb-866c-43f8-b421-36df078e5fb9" />

### Comparison of UnLeaf before and after use
![unleaf_before_after](https://github.com/user-attachments/assets/3d35e6d2-548d-4bc7-8678-946ec2a2c05a)

### UnLeaf Manager UI
<img width="546" height="439" alt="スクリーンショット 2026-04-12 175809" src="https://github.com/user-attachments/assets/29f6411c-2061-4a15-b5cd-81db993ad608" />

### EcoQoS before and after images
<img width="1024" height="559" alt="EcoQoS before and after images" src="https://github.com/user-attachments/assets/02ae2b76-6eb1-4eca-83fc-aff15763ef15" />
