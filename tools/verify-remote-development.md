# リモート開発の検証ランナー (#318)

リポジトリのルートで `build-sln.bat x64 Debug` を実行してから、Windows の PowerShell 7.2 以降で起動します。Release の場合はビルド構成を合わせて `-Configuration Release` を指定します。

```powershell
pwsh -NoProfile -File tools/verify-remote-development.ps1 -Transport Wsl -Scenario save -FixtureRoot "$HOME\tmp\sakura-save-proof" -TimeoutSeconds 90
```

この例はテスト用の通信応答で保存時の契約を確認します。接続先での障害注入は未確認です。`-FixtureRoot` には、ローカル固定ドライブ上の新規または空のディレクトリを毎回指定します。リポジトリ内、ユーザーの `.ssh` 内、ジャンクション経由のパスは使えません。

## Linux 側に専用の試験データを作る

1. 破棄可能な Linux の試験用アカウントで、`tools/new-remote-development-fixture.py` を次のように実行します。Python 3 とシステムの Git 2.28 以降を使います。

   ```sh
   python3 -I tools/new-remote-development-fixture.py "$HOME/tmp/senext-proof-01"
   ```

   `files` の実接続試験には更新後の生成スクリプトで作った環境が必要です。編集用フォルダーの下の `file-kinds` にハードリンク、シンボリックリンク、名前付きパイプを用意します。各項目の種類・モード・リンク数と読み取り拒否の理由を照合し、既存の宛先への名前変更が拒否された後に、元のバイト列と宛先の版が変わらないことを検証します。後始末は試験が排他的に作成したファイルの版を指定して行います。

2. 成功時に表示される JSON の相対パスを、作成先の絶対パスに連結して Windows 側に設定します。`workspace` を `SAKURA_REMOTE_TEST_FOLDER`、`editFolder` を `SAKURA_REMOTE_TEST_EDIT_FOLDER`、`gitFolder` を書き込み試験用の `SAKURA_REMOTE_TEST_GIT_FOLDER` に使います。タスクを試験する場合は `taskFolder` を `SAKURA_REMOTE_TEST_TASK_FOLDER` に設定します。同期も試す場合は `syncFolder` を `SAKURA_REMOTE_TEST_SYNC_FOLDER` に設定し、`SAKURA_REMOTE_TEST_SYNC=1` を指定します。`SAKURA_REMOTE_TEST_GIT_FILE` は `Hello.txt`、`SAKURA_REMOTE_TEST_QUERY` は `senext-on-linux` です。
3. ポート転送も試す場合は Linux 側の別の端末で次のサーバーを起動し、Windows 側で `SAKURA_PORTS_TEST_HTTP_PORT` を `18080` に設定します。試験後はその端末で Ctrl+C を押して停止します。

   ```sh
   python3 -I -m http.server 18080 --bind 127.0.0.1 --directory "$HOME/tmp/senext-proof-01/http"
   ```

作成先は `$HOME/tmp` 配下の**まだ存在しない**ディレクトリに限ります。親ディレクトリは `$HOME/tmp` 自体を除いて事前に必要です。Git リポジトリ内やシンボリックリンク経由のパスは使えません。Windows の `-FixtureRoot` は別の空ディレクトリです。

両方の Git 作業先には、`main` が追跡する専用のローカル bare リポジトリ、変更済みの `Hello.txt`、別ファイルの `hello.txt` があります。`senext-git-fixture` には未追跡の `to-stage.txt` も用意されます。作成処理はネットワーク接続や既存データの削除を行いません。失敗した場合も途中のデータは残るので、再試行には新しい名前を使い、試験後は試験環境ごと破棄してください。

## 実機での検証

**破棄できる接続先と専用アカウントを使ってください。** 接続先には空でない有効なマシン ID が必要です。インポート直後の WSL で `/etc/machine-id` が空の場合、端末や Git 操作には進めません。次のコマンドの `-DisposableFixture` は、指定の Linux フォルダー、アカウント、SSH 設定が試験専用であることを実行者が確認した場合だけ付けます。ランナーは Linux 上のデータの所有者や用途を判別できません。

```powershell
pwsh -NoProfile -File tools/verify-remote-development.ps1 -Transport Ssh -Scenario All -FixtureRoot "$HOME\tmp\sakura-ssh-proof" -TimeoutSeconds 240 -DisposableFixture
```

| 対象 | 実行前に設定する環境変数 |
|---|---|
| 共通 | `SAKURA_REMOTE_TEST_FOLDER` に試験用 Linux ディレクトリの正規絶対パスを設定します。 |
| Wsl | `SAKURA_REMOTE_TEST_WSL_DISTRO` に試験用ディストリビューション名を設定します。 |
| Ssh | `SAKURA_REMOTE_TEST_SSH_HOST` に試験用の別名、`SAKURA_REMOTE_TEST_SSH_CONFIG` に使い捨ての OpenSSH 設定ファイルの絶対 Windows パスを設定します。鍵と既知のホストはその設定内で試験専用の絶対パスを指定し、ホスト鍵を事前に検証します。 |
| Git・検索 | 試験フォルダーを Git リポジトリのルートにします。`SAKURA_REMOTE_TEST_GIT_FILE` に追跡中で未ステージの変更があるファイルの相対パス、`SAKURA_REMOTE_TEST_QUERY` に変更行と現在のファイルに含まれる文字列を指定します。 |
| Git のステージ操作 | 専用の `SAKURA_REMOTE_TEST_GIT_FOLDER` を設定した場合だけ、生成した初期コミットと変更一覧を確認してから、Linux の Git を許可してファイルと変更ブロックをステージ・解除します。履歴と一覧も取得します。`Hello.txt` と `hello.txt` の区別、コミット版とステージ版の内容、対象の版が存在しないときのエラーも確認します。コミットやネットワーク同期は行いません。中断時は新しい試験データを作成してください。 |
| Git の同期 | `SAKURA_REMOTE_TEST_SYNC=1` と新しく生成した `SAKURA_REMOTE_TEST_SYNC_FOLDER`（末尾は `/senext-sync-fixture`）の両方が必要です。WSL と SSH それぞれの `pull`、`rebase`、`conflict` で、専用のローカル bare リポジトリだけを相手に取り込み、リベース後の送信と自動退避の復元、競合時の送信中止を検査します。ブランチと作業ファイルを変更します。各接続方式で1回限りの試験です。再試行には新しいルートを使ってください。 |
| タスク | 専用の `SAKURA_REMOTE_TEST_TASK_FOLDER`（末尾は `/senext-tasks-fixture`）で、生成した `.vscode/tasks.json` と Python スクリプトだけを使います。指定すると接続先のユーザー権限で実行します。ビルドの意図的な失敗（終了コード 7）、大文字と小文字を区別した診断先、Bash の引数・環境変数・作業フォルダー、成功（終了コード 0）、中断後の終了確認を試験します。実機のダイアログや行のダブルクリックは別途確認します。 |
| 画像・ファイル転送 | `SAKURA_REMOTE_TEST_TRANSFER=1` を明示した場合だけ、専用の Bash に引用符を含むファイル名を渡します。Linux の Python で公開ファイルの権限、PNG のハッシュ、寸法、透過画素、テキストのバイト列を照合します。Windows 側の形式変換とペイン操作は別のテストです。 |
| 名前変更・監視 | 置換と同じ `SAKURA_REMOTE_TEST_EDIT_FOLDER` に新規の専用サブフォルダーを作ります。別接続からの作成を検出し、大小文字だけの変更、既存の宛先や古い版の拒否、空でないフォルダーの削除拒否を確認します。試験で作成した項目だけを版指定で削除します。 |
| ファイルを開く | `files` は `SAKURA_REMOTE_TEST_EDIT_FOLDER` 内の `markdown` を使います。ファイル選択画面から `Badge.svg` と `badge.svg`、`Next 名.md` の版と読み込み内容を照合し、リンクは選択できないことを確認します。接続先には書き込みません。 |
| Markdown・TeX | `SAKURA_REMOTE_TEST_EDIT_FOLDER` に準備スクリプトが作成する `markdown` と `tex` が必要です。`workspace-features` は本文の数式・コード・リンク、大小文字の異なる SVG、`Preview 名.pdf` の全バイトと 2 ページの描画位置、大小文字の違う名前と外部リンクの拒否を検査します。TeX コンパイラーは不要です。古い試験環境は新しい使い捨てルートに作り直してください。独自の 1 ページ PDF との比較は [追加手順](../sakura_core/tex/CLAUDE.md#reproducing-the-integration-checks) にあります。 |
| 置換・別名保存・設定 | `SAKURA_REMOTE_TEST_EDIT_FOLDER` に末尾が `/senext-edit-fixture` の別の試験用ディレクトリを指定します。配下の `.vscode/settings.json` に `{"editor.minimap.enabled":false,"editor.guides.indentation":false}` を用意してください。試験は `WSL edit 名.txt` または `SSH edit 名.txt` を新規作成して一箇所を置換します。単語単位の検索では同じ UTF-8、UTF-16 LE・BE（いずれも BOM 付き）の文書をローカルと接続先に用意します。日本語と英単語の一致位置、プレビュー、置換後の全バイトを照合します。一括置換は一意な名前の 3 ファイルを新規作成し、大小文字を保持した 6 件の置換後に BOM、絵文字、改行を含む全バイトを照合します。別の試行では、検索後に 2 件目を書き換え、1 件目だけが保存されて 2 件目の変更と 3 件目の元の内容が残ることを確認します。さらに 1 件目の保存確認時に中止し、残り 2 件の版と内容が変わらないことも検証します。別名保存では大小文字だけが異なる2つの名前を使い、新規作成、上書き、古い版の拒否、保存先切り替え後の通常保存を確認します。別接続では Linux の書き込み成功応答をテスト用の通信層で1回だけ破棄し、再接続後の照合、未保存の編集、書き込み回数を確認します。作成が確定したファイルだけを読み戻し、版を指定して削除します。Markdown に別名保存した後に見出しを追加し、アウトラインに未保存の項目が含まれ、接続先のファイルは変わらないことも確認します。試験前から存在するファイルには書き込みません。失敗で残った試験データは調査後に試験環境と一緒に破棄してください。 |
| ポート | `SAKURA_PORTS_TEST_HTTP_PORT` に試験用 HTTP サーバーのポートを指定します。[応答内容と起動条件](../sakura_core/workbench/ports/CLAUDE.md#explicit-remote-fixtures)を参照してください。 |

`-Scenario` は [#318 の表](https://github.com/tsuyoshi-otake/sakura-editor-next/issues/318)の 23 ID または `All` です。`terminal` は 5 項目を集約します。同じ GoogleTest ケースを参照する項目があっても、一度の実行で各ケースを 1 回だけ起動します。共通の実機試験では Git と検索、または PTY の起動・入出力・ジョブ制御を一緒に確認します。

配布の試験では、同じディレクトリの `sakura.exe` と `tests1.exe` が持つエージェント本体・端末用のリソースをバイト単位で照合します。非対応のプロトコルを返す試験用の接続を拒否しても、接続済みのセッションでファイル情報を取得できることも確認します。配布物の署名、別バージョン間の更新・復旧、オフライン導入の検証は別途必要です。

## 結果の読み方

- `result.json` は各シナリオ、実行したケース名、未実行の理由、Windows のジョブ終了確認を記録します。`cases.xml` は検証済み GoogleTest 出力から診断本文とソースパスを除いたものです。対象ケースがない場合は XML を生成しません。
- **終了コード 2** は一部確認済み (`partial`) または未確認 (`not-covered`) です。実機の指定が不足したケースは `not-run`、GoogleTest のスキップは `skipped` と記録します。個別の `passed` だけでは Windows の操作と Linux 側の状態を通したシナリオ全体の合格にはなりません。全件合格用の終了コード 0 は現在返しません。
- **終了コード 1** はテスト失敗、指定ケースの欠落、起動失敗、タイムアウト、または回収失敗を示します。入力が無効な場合は証拠ディレクトリを変更せず終了します。
- タイムアウトは全ケース共通で、終了確認の時間も含みます。ランナーは自分のジョブと一時プロファイルだけを片付けます。Linux 側のプロセス一覧やユーザーが別に起動した HTTP サーバーは管理しません。Windows の回収成功だけで Linux 側の停止を判断しないでください。


### ブラウザーで転送先を確認する

専用の HTTP フィクスチャを起動し、上記の接続先と `SAKURA_PORTS_TEST_HTTP_PORT` を設定します。
`SAKURA_PORTS_TEST_BROWSER=1` をテストプロセスだけに設定し、`tests1.exe` で
`PortForwardingController.WslWorkspaceLoopbackForwarding` または
`PortForwardingController.SshWorkspaceLoopbackForwarding` を単独実行します。
最初の転送が成功すると Windows 側の URL が標準出力に表示されます。
45秒以内にその URL をブラウザーで開き、本文 `sakura-ports-ok` を確認してください。
テスト終了後はリスナーが閉じます。テストの合格だけではブラウザー表示を確認したことにはなりません。
