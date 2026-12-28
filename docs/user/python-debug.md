# Windows で Python をデバッグする

ローカルの Python ファイルを起動し、ブレークポイントで停止して変数を確認できます。
実行中のプロセスへの接続、外部端末、リモート環境、ほかの言語のデバッグには対応していません。

## 初回の設定

1. ターミナルで `python -I -m debugpy --version` を実行します。バージョンが表示される Python を `PATH` から起動できるようにしてください。エディターはアダプターを自動でインストールしません。
2. 信頼できるプロジェクトのフォルダーを開きます。
3. フォルダー直下の `.vscode/launch.json` に次の起動構成を保存します。既存の設定がある場合は、`configurations` 配列に `Python` の項目だけを追加します。

```json
{
  "version": "0.2.0",
  "configurations": [
    {
      "name": "Python",
      "type": "debugpy",
      "request": "launch",
      "program": "${file}",
      "console": "internalConsole"
    }
  ]
}
```

## 実行と停止

1. Python ファイルを開き、停止したい行で <kbd>F9</kbd> を押します。
2. ［実行とデバッグ］で「Python」を選び、<kbd>F5</kbd> を押します。
3. 停止したら変数と呼び出し履歴を確認します。<kbd>Ctrl</kbd>+<kbd>Shift</kbd>+<kbd>Y</kbd> でデバッグ コンソールを開けます。入力した式は対象プロセスで実行されます。
4. 続行するには <kbd>F5</kbd>、終了するには <kbd>Shift</kbd>+<kbd>F5</kbd> を押します。

[基本操作に戻る](../../README.md#基本操作)
