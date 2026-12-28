<h1 align="center">
  <img src=".github/assets/sakura-editor-next-hero.png" alt="Sakura Editor NEXT">
</h1>

<p align="center">
  サクラエディタをベースに、ファイル編集、検索、Git 操作、ターミナルをひとつのウィンドウにまとめた Windows 用テキストエディタです。
</p>

<p align="center">
  <a href="https://github.com/tsuyoshi-otake/sakura-editor-next/actions/workflows/build-sakura.yml"><img src="https://github.com/tsuyoshi-otake/sakura-editor-next/actions/workflows/build-sakura.yml/badge.svg" alt="Build"></a>
  <img src="https://img.shields.io/badge/Windows%2011-x64-0078D4.svg" alt="Windows 11 x64">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-Zlib-lightgrey.svg" alt="zlib License"></a>
</p>

<p align="center">
  <a href="https://github.com/tsuyoshi-otake/sakura-editor-next/releases/latest"><strong>最新版をダウンロード</strong></a> ・
  <a href="#基本操作">基本操作</a> ・
  <a href="#ターミナル">ターミナル</a> ・
  <a href="#リモート開発">WSL・SSH</a> ・
  <a href="#機能別ガイド">機能別ガイド</a> ・
  <a href="CONTRIBUTING.md">ビルドとテスト</a>
</p>

## ダウンロード

**動作環境は Windows 11（ビルド 22000 以降）の x64 版、AVX 対応 CPU です。**

[最新リリースの Assets](https://github.com/tsuyoshi-otake/sakura-editor-next/releases/latest) から、使い方に合うファイルを 1 つ選んでください。

| 使い方 | ダウンロードするファイル | 起動方法 |
| --- | --- | --- |
| インストールして使う | `sakura_install*.exe` | インストーラーを実行し、セットアップ後に Sakura Editor NEXT を起動します |
| インストールせずに使う | `sakura-*-Exe.zip` | ZIP をすべて展開し、同じフォルダー内の `sakura.exe` を起動します |

どちらも起動時に CPU に合わせて AVX、AVX2、AVX-512F/BW の処理を自動で選びます。

## 基本操作

**ファイルを 1 つ開くには <kbd>Ctrl</kbd>+<kbd>O</kbd> を押します。** フォルダー内の複数のファイルを調べながら編集する場合は、次の手順で始められます。

1. <kbd>Ctrl</kbd>+<kbd>K</kbd> を押し、5 秒以内に <kbd>Ctrl</kbd>+<kbd>O</kbd> を押して作業フォルダーを選びます。
2. 左の「エクスプローラー」でファイルを開きます。見出しや関数の一覧は「アウトライン」に表示されます。
3. <kbd>Ctrl</kbd>+<kbd>F</kbd> で文書内の文字を検索します。次の一致箇所には <kbd>F3</kbd> で移動できます。
4. 本文を編集し、<kbd>Ctrl</kbd>+<kbd>S</kbd> で保存します。別名で保存するには <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>S</kbd> を押します。

**フォルダー全体から探す**には、左端の虫眼鏡をクリックして検索語を入力し、結果から目的の行を開きます。操作の名前から探す場合は <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>P</kbd> でコマンドパレットを開きます。

### 画面を切り替える

左端のアイコンでエクスプローラー、検索、ソース管理、実行とデバッグ、拡張機能を切り替えます。

| 操作 | キー | 初期状態 |
| --- | --- | --- |
| 左のサイドバーを切り替える | <kbd>Ctrl</kbd>+<kbd>B</kbd> | エクスプローラーなどを表示 |
| 下のパネルを切り替える | <kbd>Ctrl</kbd>+<kbd>J</kbd> | 非表示。問題、出力、ターミナルなどを表示できます |
| 右のサイドバーを切り替える | <kbd>Ctrl</kbd>+<kbd>Alt</kbd>+<kbd>B</kbd> | 非表示で空。左端のアイコンやサイドバーのタイトルをドラッグして移せます |

### よく使うショートカット

| 操作 | キー |
| --- | --- |
| 最近開いた項目を表示 | <kbd>Ctrl</kbd>+<kbd>R</kbd> |
| すべて保存 | <kbd>Ctrl</kbd>+<kbd>K</kbd> → <kbd>S</kbd> |
| エディターを閉じる | <kbd>Ctrl</kbd>+<kbd>W</kbd> |
| フォルダーを閉じる | <kbd>Ctrl</kbd>+<kbd>K</kbd> → <kbd>F</kbd> |
| 表示を拡大・縮小・リセット | <kbd>Ctrl</kbd>+<kbd>+</kbd> ／ <kbd>Ctrl</kbd>+<kbd>-</kbd> ／ <kbd>Ctrl</kbd>+<kbd>0</kbd> |
| Markdown のソースとプレビューを切り替える | <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>V</kbd> |
| 拡張機能を開く | <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>X</kbd> |

「→」の後のキーは 5 秒以内に押してください。

Markdown の本文とプレビューを左右に並べるには、Markdown ファイルを開き、タブバーのプレビューボタンを押します。もう一度押すと本文だけに戻ります。

## ターミナル

<kbd>Ctrl</kbd>+<kbd>@</kbd>（英語配列では <kbd>Ctrl</kbd>+<kbd>&#96;</kbd>）で下部のターミナルを開きます。Windows では既定で PowerShell、WSL・SSH で開いたフォルダーでは接続先の Bash が起動します。

- **作業場所を確認する**には `pwd` を入力して Enter を押します。
- **ターミナルを広げる**には、上端を上にドラッグするか、コマンドパレットで「パネルの最大化の切り替え」を選びます。
- **編集に戻る**には本文をクリックします。ターミナル内では <kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>V</kbd> は貼り付けになり、<kbd>Ctrl</kbd>+<kbd>J</kbd> などはシェルに送られます。

## リモート開発

**WSL・SSH 接続は試験機能です。** [接続前の準備](docs/remote-development.md#接続前の準備)を済ませてください。

1. 新しい空のウィンドウで左下のリモートアイコンを押し、WSL または SSH を選びます。
2. WSL のディストリビューション名または SSH の接続先の別名と、Linux の絶対パスを指定し、一覧からフォルダーを開きます。
3. 左下に目的の接続先が表示されたら、ターミナルを開いて `pwd` で作業場所を確認します。
4. 接続先に導入済みの **Claude Code** は `claude`、**Codex** は `codex` で起動します。各ツールの利用設定は接続先のユーザーごとに必要です。

**「パスを貼り付け」** は、画像やファイルを転送した後に使います。確認画面で接続先とパスを確かめて「はい」を選ぶと、元の Bash の入力行に Linux の絶対パスが入ります。Enter は送りません。貼り付け待ちの間に「取り消し」を選ぶと、入力せずに終わります。起動中の AI ツールへの直接添付には使えません。

[CLI の起動確認とファイル転送の例](docs/user/terminal.md#リモート端末での操作) ・ [保存・再接続・ポート転送](docs/remote-development.md)

## 機能別ガイド

| やりたいこと | 操作と詳しい手順 |
| --- | --- |
| 数式や PDF を確認する | [Markdown の数式と TeX・PDF](docs/tex.md) |
| ターミナルでコピー・貼り付けをする | [キー操作、画像の扱い、Ctrl+A の設定](docs/user/terminal.md) |
| Git・GitHub を使う | ソース管理には Git、Pull Requests・Issues・Actions には GitHub CLI 2.93.0 以上が必要です。[設定とトラブルシューティング](docs/user/git-github-cli-troubleshooting.md)（[English](docs/user/git-github-cli-troubleshooting.en.md)・[简体中文](docs/user/git-github-cli-troubleshooting.zh-CN.md)） |
| Python をデバッグする | ローカルの Python と debugpy を使います。[起動構成とブレークポイント](docs/user/python-debug.md) |
| 拡張機能を管理する | Projects、GitHub 連携、構文強調などは組み込みです。[SENP パッケージの追加と削除](docs/user/extensions.md) |

### 利用上の注意

- エディターウィンドウは同時に 16 個まで開けます。
- 言語はファイル名、ファイル名パターン、拡張子の順に判定し、一致しないときだけ先頭行を使います。
- 拡張機能には独自形式の SENP を使います。VS Code の拡張機能は実行できません。

## プロジェクト情報

Sakura Editor NEXT は [サクラエディタ](https://github.com/sakura-editor/sakura) から派生したプロジェクトです。

- [開発環境・ビルド・テスト](CONTRIBUTING.md) ・ [設計資料](docs/subsystems/README.md) ・ [SENP パッケージ仕様](docs/senp-package-format.md)
- [開発版のビルド](https://github.com/tsuyoshi-otake/sakura-editor-next/actions/workflows/build-sakura.yml?query=branch%3Amain) ・ [リリース一覧](https://github.com/tsuyoshi-otake/sakura-editor-next/releases)
- [セキュリティ情報](https://github.com/tsuyoshi-otake/sakura-editor-next/security/advisories) ・ [zlib License](LICENSE)
