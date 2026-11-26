# 🍃  UnLeaf v1.1.9 — Managerライブログ表示不具合修正 + 設定ファイル一本化 + バージョン表記修正

Windows 11 / 10 向けゼロオーバーヘッド EcoQoS オプティマイザ **UnLeaf** のパッチリリース **v1.1.9** をリリースしました。
本リリースは Manager 側の不具合修正のみです。エンジン (`UnLeaf_Service.exe`) の EcoQoS 解除ロジックに変更はありません。

- README: [English](README_EN.md) | [日本語](README.md)
- 詳細な仕様はこちら: [Technical specifications](docs/Engine_Specification.md)

---

## ⚡ v1.1.9 の変更点 (What's New)

### 🐛 DEBUGログが表示されない不具合を修正

`UnLeaf.ini` の `[Logging]` セクションで `LogLevel=DEBUG` を有効化しても、Manager のライブログに詳細ログが一切表示されない不具合を修正しました。ログファイル (`UnLeaf.log`) 自体には常に正しく記録されており、Manager の表示側だけの問題でした。DEBUG モードで詳細な診断ログを確認したいユーザーへの影響のみで、通常利用(既定の INFO レベル)には影響ありません。

### 🌐 ライブログラベルの多言語化

「ライブログ (Live Log):」という日英併記の固定表記を、表示言語に応じて「ライブログ:」/「Live Log:」に分離しました。v1.1.7 の多言語化作業で見落とされていたラベルです。ライブログの表示エリア自体(列見出し・トグル・右クリックメニュー・ログ本文)は、引き続き英語固定のままです。

### 🗂️ 設定ファイルの一本化

言語設定の保存先だった専用ファイル `manager_language.txt` を廃止し、`UnLeaf.ini` の `[Manager]` セクションに統合しました。既存ユーザーの方は初回起動時に自動で移行されるため、現在選択中の言語がリセットされることはありません(手動操作は不要です)。

### 🔧 バージョン表記の修正

`UnLeaf_Service.exe`・`UnLeaf_Manager.exe` のファイルプロパティ(右クリック→プロパティ→詳細)に表示されるバージョンが、実際のリリースバージョンに関わらず `1.0.0.0` のまま更新されていなかった不具合を修正しました。表示のみの修正で、動作への影響はありません。

---

## 📦 一般ユーザーの方へ (インストール方法)

ソースコードをビルドする必要はありません。今すぐ使い始めることができます。

1. [Releases](../../releases) ページにアクセスします。
2. 最新の `UnLeaf_v1.1.9.zip` をダウンロードし、任意のフォルダに解凍します。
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
- SHA-256: (541FE83CA8FD7F4CA6AC70498B3602BC536F9CCDFFA514E6A9204A51CA70773F)

---

### UnLeaf promotional photos
<img width="1376" height="768" alt="Gemini_Generated_Image_wg9r5cwg9r5cwg9r" src="https://github.com/user-attachments/assets/a7c0f3eb-866c-43f8-b421-36df078e5fb9" />

### Comparison of UnLeaf before and after use
![unleaf_before_after](https://github.com/user-attachments/assets/3d35e6d2-548d-4bc7-8678-946ec2a2c05a)

### UnLeaf Manager UI
<img width="546" height="439" alt="スクリーンショット 2026-10-01 085243" src="https://github.com/user-attachments/assets/4b7034fd-105e-4bda-a233-e9037ae21e17" />

### EcoQoS before and after images
<img width="1024" height="559" alt="EcoQoS before and after images" src="https://github.com/user-attachments/assets/02ae2b76-6eb1-4eca-83fc-aff15763ef15" />
