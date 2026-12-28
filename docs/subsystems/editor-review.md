# エディター本体の設計・実装レビュー

対象は `88c779185` を基準にした Windows 版。保存と復旧は実装とテストを追い、起動、画面、拡張機能、端末、リモートは状態を引き渡す箇所を中心に調べた。全ソースの逐行監査やすべての画面操作は対象に含めていない。

## 保存と復旧で修正したこと

| 条件 | 起きていたこと | 修正後の扱い |
| --- | --- | --- |
| 編集直後、定期バックアップの前にタブを閉じる | 閉じる処理が先に世代番号を取得し、強制保存がその世代を進めていた。閉じる操作が成功しても、古い番号での削除は拒否され、復旧候補が残る | [復旧処理](../../sakura_core/workbench/editor/persistence/EditorWorkingCopyLifecycleBridge.cpp)の `PrepareForClose` が書き出し後に世代を取得する。ファイルを読み替えるときも同じ手順を使う。キャンセルや書き出し失敗では復旧データを残す |
| 保存中の通知から同じ操作 ID で再び要求する | 保存不要、入力なし、古い版などの途中結果が先に記録され、呼び直した際に最初の成功を取得できなかった | [作業コピーの調停処理](../../sakura_core/workbench/editor/EditorWorkingCopyCoordinator.cpp)が ID を先に確保する。保存中でも別 ID の編集は受け付け、新しい編集を保存済みにしない |
| 期待する版を省略した要求と、最大の版番号を明示した要求が同じ ID を使う | 同じ要求とみなして以前の結果を返していた | 省略を数値と区別し、内容が異なる場合は `OperationIdConflict` を返す |
| 通常の文字入力、連続編集 | 実際のウィンドウから変更通知が届かなかった。通知を結ぶと、バックアップ作成によってセッション参照の保存に使う版が古くなり、タイマーが同じ内容を書き続けた | [ウィンドウ](../../sakura_core/window/CEditWnd.cpp)が安定した編集の版を通知する。[永続化アダプター](../../sakura_core/_main/ControlPlatformWorkingCopyPersistenceStore.cpp)が自分の書き込みで 1 だけ進んだ共有の版を、同じ時点で読んだレコードに反映する。他者による更新は競合として残す |
| 編集後、次のバックアップ前に保存 | 公開済みの内容は保存した版より古い。整理を辞退した後、閉じる際に再び整理や競合警告が発生した | 同じ文書で通知済みの後続版に限って、公開済みの世代と内容を照合して整理する。警告後に同じ文書を変更せず閉じる場合は再試行しない |
| 同じプロファイルで再起動 | 操作 ID の連番が初期値に戻り、保存先が前の起動時と異なる要求を拒否した | [復旧処理](../../sakura_core/workbench/editor/persistence/EditorWorkingCopyLifecycle.cpp)がインスタンスごとに識別子を生成し、操作の種類と連番と組み合わせる。同一要求を再送するときは ID を維持する |

操作 ID の再利用は調停処理のテストで再現した。[通常のウィンドウ](../../sakura_core/window/CEditWnd.cpp)は `NextEditorOperationId` で連番を採るため、通常のキー操作だけで同じ ID が発生するとは確認していない。編集内容の消失も確認していない。

文書一覧の作成では、各タブに対応する文書を先頭から探していた。`Snapshot` は文書キーから一覧の位置を引く索引を一度作り、タブを表示順に追加する。文書数を D、タブ数を I、調停処理が保持する一時状態の数を T とすると、キー長を一定としたときの対応付けは平均 O(D + I + T)。画面全体の応答時間は別に測る必要がある。

## 拡張機能の起動試験

[実際の Wasm を使う試験](../../src/test/cpp/tests1/senp/SenpRuntimeProcessTest.cpp) が、起動時にも通常の応答と同じ 12 秒で待機を打ち切っていた。[起動時の契約](../senp-v2-runtime.md) は既定で 30 秒。GitHub Issues の試験では、起動から最初のページ取得と次ページのカーソル確認までに約 20 秒かかった。実際の Wasm を起動する 2 ケースだけ、起動結果を受け取るまでの待機を `kMaximumColdStart` と通知の猶予 2 秒に合わせた。製品の期限、起動後の要求の期限、タイムアウトを検証するテストの判定条件は維持した。

[実際の GitHub に接続する試験](../../src/test/cpp/tests1/workbench/SenpLiveGitHubTest.cpp)では、拡張機能を登録する前の非表示通知で[ツリー](../../sakura_core/workbench/tree/SenpTreeProvider.cpp)が停止していた。初期状態で重複する非表示通知は無視し、登録後の表示で先頭ページを取得する。Actions の試験では、ジョブ一覧を持つ一時オブジェクトが列挙前に破棄されていた。読み取った結果を列挙が終わるまで保持し、取得失敗と空の一覧を区別する。

## 優先順に改善した設計

1. **文書操作と復旧データの整理。** [ウィンドウ](../../sakura_core/window/CEditWnd.cpp) が保存、別名保存、閉じる、再読み込み、ファイルの読み替え後の整理結果を確認する。文書操作の成功は維持する。ストレージ障害が起き、対象の世代を特定できるときは、利用者が整理だけを 1 回再試行できる。[復旧処理](../../sakura_core/workbench/editor/persistence/EditorWorkingCopyLifecycle.cpp) は確認中にロックを解放する。新しい編集や世代の競合を検出したら削除しない。再試行できない場合や再度失敗した場合は警告する。文書操作のキャンセル時には整理を開始しない。
2. **保存先の選択と書き込み。** [NativeDocumentSave](../../sakura_core/window/NativeDocumentSave.cpp) が保存先ダイアログ、上書き確認、警告音の制御、プラグイン通知を担当する。[CDocFileOperation](../../sakura_core/doc/CDocFileOperation.cpp) は保存設定の決定と文書リスナーの実行順序を管理する。[IDocSaveInteraction](../../sakura_core/doc/CDocFileOperation.h) を差し替え、選択の取り消し、書き込み前の中断、別名保存時の文字コード、改行、ファイルの同一性を確認できる。
3. **端末コマンドの依存範囲。** [TerminalTargetTypes.h](../../sakura_core/terminal/contract/TerminalTargetTypes.h) に型付き ID、対象の座標、分割方向を集めた。[TmuxCommandTypes.h](../../sakura_core/terminal/tmux/TmuxCommandTypes.h) はこの値型だけを使う。モデルとセッションはランタイムが管理する。既存の ID、コマンド、応答形式は維持した。

## 制限時間のあるテスト

- [ログ表示](../../src/test/cpp/tests1/workbench/SenpTextResourceViewTest.cpp) が 60 秒を超えた主因は、Full Page Heap がシステムの Rich Edit 内のメモリ確保も計測することだった。[計測用コピーの手順](tests.md#per-image-diagnostics) をこの 1 件だけに適用した。64 KiB × 512 回を 60 秒以内に追加し、全文の一致、長さ、追加回数、全置換がないことを確認する。コントロールと診断設定は変更しない。
- [子プロセスの終了](../../src/test/cpp/tests1/platform/BoundedProcessRunnerTest.cpp) では、テスト本体の再起動だけで 1.8 秒を使い切ることがあった。[専用の子プロセス](../../src/test/cpp/fixtures/bounded-process-test-child.cpp) が孫を起動する。生存中に開いた同じハンドルで、タイムアウト後 1 秒以内の終了を確認する。標準入出力の試験も同じプログラムで行い、パイプ容量を超える転送、入力の終了、出力上限を検証する。[GitHub CLI の環境変数テスト](../../src/test/cpp/tests1/senp/GhToolPolicyTest.cpp) でも同じ子プロセスを使い、3 秒以内に変数が除去されたことと、変数が残る場合に検出できることを確認する。

## 状態を引き渡す箇所

| 操作 | 調査の入口と確認する条件 |
| --- | --- |
| 起動と終了 | [CEditApp](../../sakura_core/CEditApp.cpp) が [CWorkbenchRuntime](../../sakura_core/workbench/CWorkbenchRuntime.cpp) を所有する。通知中の停止要求は `Busy` になり得る。終了を判定するときは、通知、設定の書き戻し、ファイル監視、タスクの停止まで確認する |
| 画面と拡張機能 | `CEditWnd::CloseWorkbench` と [CSenpWindowExtensions::Close](../../sakura_core/workbench/SenpWindowExtensions.cpp) を追う。表示を隠す操作と、拡張機能の所有権を解放する操作を分ける。[SENP の設計](senp.md) |
| ターミナルとタスク | [CTerminalTool](../../sakura_core/terminal/window/CTerminalTool.cpp) がワークスペースの表示を切り替える。[TaskExecutionService](../../sakura_core/workbench/tasks/TaskExecutionService.cpp) が実行中のタスクを停止する。表示を閉じただけでプロセスの終了と判定しない。[端末の設計](terminal.md) |
| リモートでの保存と終了 | [RemoteEditor](../../sakura_core/remote/editor/RemoteEditor.cpp) が応答喪失と保存後の再編集を判定する。[ウィンドウ側](../../sakura_core/window/CEditWnd_Remote.cpp) は閉じる対象、接続世代、文書の版を再確認する。実機確認は [WSL と SSH の手順](remote.md#functional-matrix-and-verification-464-458) を使う |

## 保存画面の追加検証

[上書きバックアップと文書データ取得の試験](../../src/test/cpp/tests1/test-window.cpp)では、テストがキーマクロに渡したパスの `\t` がタブ文字として解釈されていた。両方とも `std::quoted` でパスをエスケープし、実際に開いた文書のパスを照合する。配置先に依存せず検出できるよう、フォルダー名は小文字の t から始め、引用符を含める。製品のマクロ構文は維持した。

## 復旧警告を実画面で確認する

1. 専用の新しいプロファイルを指定して一時ファイルを開く。1 文字入力し、プロファイルの `.sakura-platform/storage-v1.bin` の更新後に、何も入力しなければ更新が止まることを確認する。
2. この検証用ファイルだけを読み取りで開き、共有モードに読み書きを指定し、削除共有を外す。文書を上書き保存する。確認画面の既定は「いいえ」。文書の内容と最終更新日時、復旧データのハッシュを記録する。
3. ロックを解放して「はい」を選ぶと、復旧データの整理だけが進む。「いいえ」を選んだ場合は復旧データが変わらない。ロックを保持して「はい」を選ぶと、古いデータが残る可能性を知らせる警告が 1 回表示される。各条件に別の検証用プロファイルを使う。
4. ロックを解放する。どの選択でも、確認画面から戻った後に文書の内容と更新日時が変わらず、再編集せずに閉じても警告が繰り返されないことを確認する。再試行成功後は同じプロファイルで再起動し、新しい入力で再びバックアップできることを確かめる。

## 条件付きテストの切り分け

[実行条件の一覧](tests.md#conditional-native-tests)を使い、通常実行でスキップされた `テストスイート名.ケース名` を、個別実行で成功したものと照合する。無効化されたケースや無人実行の対象外のケースは別に集計する。実行に必要な接続先や環境変数がない場合は、通常実行でもスキップ表示が残る。

署名確認の試験は Git for Windows の `mingw64` と `ucrt64` の両方を候補にする。元のバイナリの署名を確認してから、試験用コピーの 1 バイトを変更し、検証失敗を確認する。子プロセスでのハンドル継承は親テストから起動したときだけ検証可能で、親の終了コードに加え子の XML で判定する。

## 再検証

[テスト実行時の注意](../../src/test/CLAUDE.md#running-tests) に従い、リポジトリ直下で x64 Debug をビルドしてから実行する。

| Verify | Expect |
| --- | --- |
| `x64\Debug\tests1.exe --gtest_filter=EditorWorkingCopyCoordinator.*:EditorCoreService.*` | 再入しても保存は 1 回。古い完了は再編集を消さず、共有文書のタブ順が保たれる |
| `x64\Debug\tests1.exe --gtest_filter=EditorWorkingCopyLifecycle*.*:CEditDocWorkingCopy*.*:ControlPlatformWorkingCopyPersistenceStore.*` | 古い世代での削除、キャンセル、失敗時は復旧候補が残る。正常終了時はセッションの参照が先に外れ、該当世代だけが削除される |
| `py -3 tools/build/sakura_build.py graph check --all-contexts` | 宣言されたコンポーネントの全構成で `failures` が空 |
| `cl /nologo /std:c++20 /EHsc /Y- /I sakura_core /showIncludes /Zs sakura_core\terminal\tmux\TmuxArgumentParser.cpp` | Visual Studio の x64 開発者プロンプトで実行する。端末内の参照はパーサー、コマンド型、対象の値型だけで、モデルやセッションを読み込まない |
| `py -3 tools/architecture/include_layers.py report` | 契約層からワークベンチモデルへの上向き参照が 0 件。未解決の参照は別集計 |
| `x64\Debug\tests1.exe --gtest_filter=SenpTextResourceViewTest.*:BoundedProcessRunner.TimeoutOwnsAndTerminatesTheChildProcessTree` | 32 MiB の追加、読み上げ、長距離スクロール、孫プロセスの終了を確認できる |

保存画面を表示できる環境では、無人実行と分けて次を実行する。上書き前のファイルのバックアップ作成、文書データのパス、新旧の「名前を付けて保存」ダイアログのキャンセル経路を確認する。

```cmd
x64\Debug\tests1.exe --gtest_filter=EditWndTest.FileSaveWithBackupAgent001:EditWndTest.GetDocDataObject001:FileDialog/FileDialogTest.DoModalSaveDlg101/*
```

[設計資料の一覧](README.md) ・ [作業コピーの契約](workbench/editor.md) ・ [既存のリファクタリング計画](../agent-locality-refactoring-plan.md)
