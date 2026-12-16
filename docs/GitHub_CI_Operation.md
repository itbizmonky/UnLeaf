# UnLeaf GitHub CI 運用手順書

Version: v2.0.0
最終更新: 2026-12-16

---

## CI Purpose

GitHub Actions CI は以下を保証する。

- **Automatic build verification**: push / pull_request のたびに Windows 環境でビルドを実行し、コンパイルエラーを即時検出する
- **Automatic unit test execution**: ctest により `tests/` のユニットテスト (2026-12-16 時点で 547 件) をすべて自動実行する。CI は公開のソースだけでビルドするので (`src/manager` がない)、Manager のテスト (159 件、`src/manager/tests.cmake`) は含まない。開発 PC では両方で 706 件
- **Prevention of broken commits**: ビルド失敗・テスト失敗のコミットが main ブランチに混入することを防ぐ

---

## 1. 目的

本手順書は、UnLeaf プロジェクトに導入された **GitHub Actions CI/CD 基盤**の運用方法を定義する。

CI により以下を自動化する。

* ソースコードの自動ビルド
* ユニットテスト実行（ctest）
* リグレッションの早期検出

---

## 2. CI 構成概要

CI workflow

```
.github/workflows/build.yml
```

処理フロー

```
Checkout                     (actions/checkout@v4)
↓
Setup CMake                  (lukka/get-cmake@latest)
↓
Restore build cache          (actions/cache@v4。§2.1)
↓
Configure                    cmake -S . -B build
↓
Build                        cmake --build build --config Release
↓
Run tests                    ctest ... -E '^ProcessMonitorTest\.' -j 4   (ETW 以外を並列で)
↓
Run ETW tests one at a time  ctest ... -R '^ProcessMonitorTest\.' -j 1   (前の手順が失敗しても実行)
```

- どちらの ctest も `-C Release --output-on-failure --no-tests=error` (テストが 0 件なら失敗)。
- ETW のテスト (`ProcessMonitorTest.*`) は、同じプロバイダーの本物の ETW セッションを開始するので、1 つずつ実行する。GitHub Actions の Windows のランナーは管理者で動くので、ETW のテストも実行される (開発 PC の管理者でない ctest では、これらは Skipped になる)。

実行環境

```
Runner : windows-latest
Build  : CMake
Test   : ctest
```

---

## 2.1 ビルドキャッシュ

CI は FetchContent の依存ライブラリ (GoogleTest / nlohmann_json) をキャッシュする。

| 項目 | 値 |
|------|-----|
| キャッシュパス | `build/_deps` |
| キャッシュキー | `${{ runner.os }}-cmake-${{ hashFiles('**/CMakeLists.txt') }}` |
| restore-keys | `${{ runner.os }}-cmake-` |

> `build/_deps` には FetchContent でダウンロードされる依存ライブラリのみが格納される。ビルド成果物 (.obj, .exe) は含まれないため、キャッシュサイズが小さく安定し、cache hit 率が高い。`hashFiles('**/CMakeLists.txt')` により、サブプロジェクトの CMakeLists.txt 変更も検知できる。

---

## 3. CI 実行トリガー

CI は以下で実行される。

| イベント         | CI |
| ------------ | -- |
| push         | 実行 |
| pull_request | 実行 |

---

## 4. 標準開発フロー

```
コード修正
↓
ローカル build
↓
ローカル ctest
↓
commit
↓
push
↓
GitHub Actions 実行
↓
成功 → 完了
失敗 → 修正
```

---

## 5. 開発手順

### ブランチ作成

```
git checkout -b feature/xxx
```

### ローカルビルド

```
cmake -S . -B build
cmake --build build --config Release
```

(Visual Studio のジェネレーターは複数の構成を持つので、構成はビルドとテストのときに `--config` / `-C` で選ぶ)

### ローカルテスト

```
ctest --test-dir build -C Release --output-on-failure -j 8
```

ETW のテストと、フォルダーの権限のテスト (`InstallAclElevated.*`) は、管理者で実行したときだけ動く (管理者でなければ Skipped)。

### commit

```
git add .
git commit -m "message"
```

### push

```
git push origin feature/xxx
```

---

## 6. CI確認

GitHub

```
Repository
↓
Actions
↓
build
```

---

## 7. CI成功条件

```
Build succeeded
All tests passed
```

---

## 8. CI失敗時

```
Actions
↓
build
↓
Run tests / Run ETW tests one at a time
```

失敗ログを確認して修正する。

---

## 9. 運用ルール

Rule1
push 前にローカルテスト実行

Rule2
CI failure を放置しない

Rule3
main ブランチは常に buildable に保つ

Rule4
大きな変更は Pull Request を使用

---

## 10. リリース手順テンプレート

バージョンアップ (`types.h` の `VERSION` 変更) を伴うリリース時の、コミットから GitHub Release 公開までのコマンド定型手順。`vX.Y.Z` は実際のバージョン番号に置き換える。

### 前提

以下が完了していること（`/docs-sync` スキルで一括確認可能）。

```
src/common/types.h        : VERSION = L"X.Y.Z"
resources/version.h       : UNLEAF_VER_MAJOR/MINOR/PATCH
docs/Engine_Specification.md   : バージョンヘッダ・Changelog
docs/Manager_Specification.md  : バージョンヘッダ・Changelog（.gitignore 対象、git add 不要）
CHANGELOG.md / README.md / README_EN.md / release.md : 最新エントリ追記済み
```

### 10.1 変更内容の確認

```bash
git status --short
```

`src/manager/**`・`docs/Manager_Specification.md`・`resources/app.rc` 等は allowlist 外（gitignore 対象）のため表示されない。表示された公開対象ファイルのみを次のステップで `add` する。

### 10.2 commit

```bash
git add <公開対象ファイルを列挙 — 上記 status の出力に基づく>
git commit -m "release: vX.Y.Z — <変更内容の要約>"
```

### 10.3 tag

```bash
git tag -a vX.Y.Z -m "UnLeaf vX.Y.Z"
```

### 10.4 push（本体・タグは別コマンド）

```bash
git push origin main
git push origin vX.Y.Z
```

> **注意**: `git push origin main` だけではタグは送信されない（v1.1.8 リリース時に実際に漏れた失敗例）。タグは必ず個別に `git push origin vX.Y.Z`（または `git push origin --tags`）で送ること。

### 10.5 配布用 ZIP 作成

`build/Release/UnLeaf_Service.exe` / `UnLeaf_Manager.exe` 等を `UnLeaf_vX.Y.Z.zip` にまとめる（この作業はユーザー自身が実施）。

### 10.6 GitHub Release 公開

`release.md` の内容をそのまま Release 本文として使う（タイトル行 `# 🍃 UnLeaf vX.Y.Z — <summary>` は `--title` に流用）。

```bash
gh release create vX.Y.Z UnLeaf_vX.Y.Z.zip \
  --title "🍃 UnLeaf vX.Y.Z — <変更内容の要約>" \
  --notes-file release.md
```

確認:

```bash
gh release view vX.Y.Z
```

---

## 11. CI構成ファイル

```
.github/workflows/build.yml
```

---

## 12. 将来拡張

* clang-tidy
* coverage
* matrix build

---

## 13. 運用メリット

```
自動ビルド
自動テスト
品質保証
リグレッション検出
```
