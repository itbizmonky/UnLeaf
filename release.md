# 🍃  UnLeaf v1.1.7 — Manager UI 多言語化 + 基本メニューバー

Windows 11 / 10 向けゼロオーバーヘッド EcoQoS オプティマイザ **UnLeaf** のマイナーリリース **v1.1.7** をリリースしました。
本リリースは Manager UI のみの改修です。エンジン (`UnLeaf_Service.exe`) の EcoQoS 解除ロジックに変更はありません。

- README: [English](README_EN.md) | [日本語](README.md)
- 詳細な仕様はこちら: [Technical specifications](docs/Engine_Specification.md)

---

## ⚡ v1.1.7 の変更点 (What's New)

### 🌐 Manager UI 多言語化(日本語・英語)

UI文字列を JSON 原本から抽出し、ビルド時に C++ ヘッダへ埋め込む方式で日本語・英語の2言語切替に対応しました。実行時に外部ファイルを読み込むことは一切ありません。

| 項目 | 内容 |
|------|------|
| 対応言語 | 日本語 / 英語 |
| 初期言語 | OS の UI 言語 (日本語ロケールなら日本語、それ以外は英語) |
| 言語の記憶 | 一度切り替えると `manager_language.txt` に保存され、次回起動時に復元 |
| 切替方法 | メニューバー「設定」→「言語」 |

### 📋 基本メニューバーの追加

これまでメニューバーが無く「終了」への導線がトレイアイコンの右クリックのみだった点を改善しました。

- **File** メニュー: 終了
- **設定** メニュー: 言語 (日本語 / English)

Help・About・詳細設定ダイアログは今回のスコープ外とし、今後の別リリースで追加予定です。

### 🎨 レイアウト完全固定 + ボタン専用フォント

言語切替や初期表示言語の違いによって、ボタンやラベルの座標・サイズが一切変化しない設計にしました。

- レイアウト計算 (`ComputeLayoutMetrics` / `MeasureButtons`) は、表示に使うフォントとは独立した固定リファレンスフォントで計測するよう分離
- 対象プロセスリストの `LISTBOX` に `LBS_NOINTEGRALHEIGHT` を追加し、フォント変更による意図しない高さの自動調整を防止
- サービス/対象操作ボタン (5個) のみ、英語表示時に Windows 標準搭載の `Bahnschrift` フォント (フォールバック: Segoe UI Variable Display → Segoe UI) を使用。日本語表示は引き続き Yu Gothic UI
- ボタンフォントのサイズは本文サイズ (12pt) を上限とし、収まらない場合のみ自動縮小するセーフティネット方式

### 🔒 ライブログは完全に対象外

ライブログ (ラベル・列見出し・トグルボタン・右クリックメニュー・フォント) は今回の多言語化・フォント変更の対象外とし、該当コードは一切変更していません。表示言語に関わらず常に現状のまま動作します。

---

## 📦 一般ユーザーの方へ (インストール方法)

ソースコードをビルドする必要はありません。今すぐ使い始めることができます。

1. [Releases](../../releases) ページにアクセスします。
2. 最新の `UnLeaf_v1.1.7.zip` をダウンロードし、任意のフォルダに解凍します。
3. `UnLeaf_Manager.exe` を実行します (初回のみ、サービス登録のために管理者権限の確認ダイアログが出ます)。
4. 最適化したいアプリ (例: `discord.exe`, `obs64.exe`) をリストに追加し、「Start Service」を押すだけです。
5. あとは Manager を閉じても、静かなエンジンが常にあなたの PC を守り続けます。

> **既存ユーザーの方へ**: 上書きインストールで問題ありません。サービスの再登録は不要です (Manager UI のみの変更のため)。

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

特になし。日英2回起動の実機比較で全コントロールの座標・サイズが完全一致することを確認済みです。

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
