# サブシステム別の設計資料

日常の変更ルールは各ディレクトリの `CLAUDE.md` にあります。ここでは仕様の理由、VS Code との差異、障害の再現条件を扱います。

[エディター本体の設計・実装レビュー](editor-review.md) に、保存と復旧で修正した問題、残る課題、再検証の手順をまとめています。

| 調べたいこと | 資料 |
| --- | --- |
| 起動・プロセス間通信・保存 | [Control とエディターの責務](platform.md) ・ [編集・保存・復旧](workbench/editor.md) |
| ウィンドウと描画 | [フレームとタブ](window.md) ・ [テーマと TextMate](theme.md) ・ [Markdown](markdown.md) |
| ワークベンチとファイル操作 | [ビューとコマンド](workbench.md) ・ [Explorer](workbench/explorer.md) ・ [検索と置換](workbench/search.md) ・ [ソース管理](workbench/scm.md) |
| 実行とリモート開発 | [Terminal](terminal.md) ・ [タスク・診断・出力](workbench/tasks.md) ・ [WSL・SSH](remote.md) |
| 配布と検証 | [SENP と GitHub 連携](senp.md) ・ [更新と再起動](update.md) ・ [テスト](tests.md) ・ [CI とリリース](ci.md) |

[利用方法](../../README.md) ・ [開発環境の準備](../../CONTRIBUTING.md) ・ [ビルドの詳細](../../tools/build.md)
