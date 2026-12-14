# ビルドで使用する環境変数

## GitHub Actions が定義する環境変数

|環境変数名|説明|値の例|
|--|--|--|
|GITHUB_ACTIONS|GitHub Actionsで実行中かどうか|`true`|
|GITHUB_EVENT_NAME|ワークフローをトリガしたイベント名|`pull_request`, `push`|
|GITHUB_REF_TYPE|リファレンスの種類|`branch`, `tag`|
|GITHUB_SERVER_URL|GitHubサーバーのURL|`https://github.com`|
|GITHUB_REPOSITORY|リポジトリのフルパス|`tsuyoshi-otake/sakura-editor-next`|
|GITHUB_SHA|コミットハッシュ (PRではマージコミット)|40桁のハッシュ値|

## CI が定義する環境変数

|変数名|定義条件|定義仕様|
|--|--|--|
|CI_ACCOUNT_NAME|常に|`github.actor`|
|CI_REPO_NAME|常に|`github.repository`|
|CI_BUILD_VERSION|常に|`github.run_id`|
|CI_BUILD_NUMBER|常に|`github.run_number`|
|SAKURA_CI_PYTHON_CONFIG|`main` への push の初回実行（昇格を除く）|CMake が `pytest` と `BuildToolTests` を登録する構成。MSVC は `Debug`、MinGW は `Release`。未設定、想定外の値、GitHub Actions 外では両構成に登録する。|
|CI_BUILD_URL|常に|`github.server_url`/`github.repository`/actions/runs/`github.run_id`|
|SAKURA_BUILD_SOURCE_SHA|常に|実際に checkout する不変のソースSHA (`inputs.source_sha`、なければ `github.sha`)。再利用Workflowでは `github.sha` が呼出元のWorkflow SHAを指すため、成果物の版情報にはこの値を使う。旧タグの `version.cmake` はこの変数をまだ読まないため、release promotion は MSBuild の子プロセス内だけ `GITHUB_SHA` を同じ値へ差し替える。GitHub Actions のジョブ環境自体は変更しない。|
|GITHUB_COMMIT_URL|常に|`github.server_url`/`github.repository`/commit/`SAKURA_BUILD_SOURCE_SHA`|
|GITHUB_PR_NUMBER|pull_request のみ|`github.event.pull_request.number`|
|GITHUB_PR_HEAD_SHORT_COMMIT|pull_request のみ|`github.event.pull_request.head.sha` の先頭8文字|
|GITHUB_PR_HEAD_COMMIT|pull_request のみ|`github.event.pull_request.head.sha`|
|GITHUB_PR_HEAD_URL|pull_request のみ|`github.server_url`/`github.repository`/pull/`github.event.pull_request.number`/commits/`github.event.pull_request.head.sha`|

## version.cmake が CI ビルドで生成するマクロ

|変数名|定義条件|定義仕様|
|--|--|--|
|BUILD_ENV_NAME|常に|"GHA"|
|GIT_REMOTE_ORIGIN_URL|常に|`GITHUB_SERVER_URL`/`GITHUB_REPOSITORY`|
|GIT_COMMIT_HASH|常に|`SAKURA_BUILD_SOURCE_SHA` が定義されていればその値、なければ `GITHUB_SHA`|
|BUILD_VERSION|.git がある|カレントブランチの累積コミット数|
|DEV_VERSION|32bit以外|(値なし)|
|CI_BUILD_NUMBER_INT|pull_request のみ|CI_BUILD_NUMBERを数値化。|
|CI_BUILD_NUMBER_LABEL|pull_request のみ|"Build %CI_BUILD_NUMBER%"|
|GITHUB_PR_NUMBER_INT|pull_request のみ|GITHUB_PR_NUMBERを数値化。|
|GITHUB_PR_NUMBER_LABEL|pull_request のみ|"PR %GITHUB_PR_NUMBER%"|
|GITHUB_TAG_NAME|タグビルドのみ|`GITHUB_REF_NAME`|

[CI が定義した環境変数](#ci-が定義する環境変数)はそのまま定義されます。

## version.cmake がローカルビルドで生成するマクロ

|変数名|定義条件|定義仕様|
|--|--|--|
|BUILD_ENV_NAME|常に|"Local"|
|BUILD_VERSION|.git がある|カレントブランチの累積コミット数|
|GIT_COMMIT_HASH|.git がある|`git show -s --format=%H`|
|GIT_SHORT_COMMIT_HASH|.git がある|GIT_COMMIT_HASH の先頭8文字|
|GIT_REMOTE_ORIGIN_URL|.git がある|`git config --get remote.origin.url`|

## ローカルビルドで使用する環境変数

|変数名|既定値|説明|
|--|--|--|
|NUM_VSVERSION|インストール済みの最新バージョン|使用する Visual Studio のメジャーバージョン。例: `16` は Visual Studio 2019、`17` は Visual Studio 2022。詳細は [MSBuild の検索について](./find-tools.md#msbuild) を参照。|
|CMD_MSBUILD|自動検出|canonical CLIが使用する `MSBuild.exe` の明示パス。未設定時はPATHとvswhereで探索する。|
|SAKURA_BUILD_JOBS|論理CPU数|既存 `build-*.bat` 互換shimがcanonical CLIへ渡す全体並列予算。正の整数を指定する。canonical CLIを直接使う場合は `--jobs` を優先する。この値は MSBuild へ `/m:<値>` と `/p:CL_MPCount=<値>` の両方としてそのまま渡る。論理CPU数より小さくするとコンパイル並列度がその値まで下がる。配布ビルドの assembly listing pass は `/m:1` 固定だが、`/p:CL_MPCount` にはこの値がそのまま渡る。|
|SakuraSkipModulesCheck|`false`|MSBuild内部用の緊急診断escape hatch。`true`でread-only manifest stamp検査を省略する。通常開発・CI・配布では設定せず、この値を使った成果物を検証済みと扱わない。|

CMakeには同じ目的のcache option `SAKURA_SKIP_MODULES_CHECK=ON` がある。これも診断専用であり、通常のMinGW/CIビルドでは使用しない。
|SAKURA_GENERATE_ASSEMBLY_LISTINGS|未設定（無効）|`1` または `true` の場合、MSVC の `/FAsu` を有効にして `.asm` 一覧を生成する。Release 製品 listing pass は `cl.exe` の中間 `.asm` を Link 直前に削除し、LTCG が同じ出力先へ最終 listing を書く。`tests1` は製品 `/GL` object を archive 経由で再リンクし、object に記録された `/Fa` 出力先を LTCG で再利用する。そのため `build-sln.bat` / `build-all.bat` は solution と tests1 をこの値を明示的に `false` にした第一段階で完成させ、製品 `sakura.vcxproj` だけを `true`・`/m:1` にした第二段階で再ビルドする。第二段階の `/m:1` はプロジェクト単位の隔離だけを担い、コンパイルは `/p:CL_MPCount=SAKURA_BUILD_JOBS` で並列に走る。製品 listing branch はリンカーに `/CGTHREADS:1` を渡し、最終 listing を書く LTCG 段を直列化する（Issue #203）。値を切り替えた次のビルドでは再コンパイルが発生する場合がある。`build-all.bat` は配布成果物のためパッケージング段階では常に `1` を保持する。`main` への push ではソリューションのビルド中だけ `0` に切り替え、別のランナーで作成した一覧と実行ファイルをテスト前に検証して取り込む。取得できない場合は同じランナーで製品のみ再ビルドする。CI (`build-sakura.yml`) の Release ビルドは `pull_request` 以外のトリガー（`push`/`workflow_dispatch`）でのみ `1` を設定し、`pull_request` では `0` のままにする。`zipArtifacts.bat` は値が `1`/`true` でない場合、`.asm` の収集と `Asm` zip の生成を必須とせず skip する。|
|SAKURA_DEV_BUILD_TARGET|`Build`|診断専用。`build-dev.bat` が実行する MSBuild ターゲットを上書きする。`Build` 以外では成果物が完成しない場合があるため、通常は設定せず、使用後は解除する。|
|SAKURA_UTF16_BACKEND|MSVC:`cpp` / MinGW:`cpp`|UTF-16走査の明示バックエンド。既定は`cpp`で、全9セルの本番プロバイダーはC++（Issue #239）。MSVCでは配布を伴わない比較ビルドに限り`rust`を選べる。MinGWは`cpp`だけを受け付け、Rustは差分検証用にリンクする。`both`、`auto`、未知の値はMSBuild/CMakeが拒否する。インストーラとZIPは`SakuraUtf16Backend`に記録された実行ファイルの値も検証し、`cpp`を要求する。|
|SAKURA_OUTPUT_BACKEND|MSVC:`rust` / MinGW:`cpp`|Output authorityの明示バックエンド。UTF-16/SIMD dispatchとは独立する。MSVCはIssue #274によりRustを既定とし、`cpp`の明示選択がビルド単位のrollbackとなる。値はexact lowercaseの`cpp`または`rust`だけを受け付け、大文字、空白、`both`、`auto`、未知の値、MinGWの`rust`を拒否する。MSBuildでは未設定だけが`rust`既定となり、定義済み空の環境変数と明示的な`/p:SAKURA_OUTPUT_BACKEND=`は拒否する。CMakeはcompiler識別後に未設定時の既定を確定し、明示`-D`が環境変数より優先され、既存cacheが再configure時の環境変数変更より優先される。|
|SAKURA_UTF16_PRODUCTION_PACKAGE|`false`|配布ビルド、インストーラ、ZIPが`true`に設定するUTF-16専用の契約フラグ。配布用設定は`SAKURA_UTF16_BACKEND=cpp`だけを受け付ける。インストーラとZIPは作業開始前に`sakura.exe`の`SakuraUtf16Backend`が`cpp`であることも確認する。このマーカーを持たない旧ビルドは拒否する。MSBuildとCMakeの配布用ビルドでは比較用テレメトリーも拒否する。将来のRust本番採用には独立した変更とレビューが必要。|
|SAKURA_OUTPUT_PRODUCTION_PACKAGE|`false`|配布ビルド、インストーラ、ZIPが`true`に設定するOutput専用の契約フラグ。Issue #274によりMSVCの`cpp`と`rust`を受け付け、UTF-16のproductionフラグから推測しない。公開用のexact provenanceは別途Rust Outputを要求する。MSBuild/canonical CLIではexact lowercaseの`true`または`false`を指定し、未設定だけが`false`既定となる（定義済み空の環境変数と明示的な`/p:SAKURA_OUTPUT_PRODUCTION_PACKAGE=`は拒否）。CMake directでは既存互換の`ON`/`OFF`/`TRUE`/`FALSE`（および`1`/`0`/`YES`/`NO`）を明示的に受け付ける。CMakeは既存cacheが再configure時の環境変数変更より優先され、切り替えには明示的な`-D`が必要。それ以外は暗黙変換せず拒否する。|
|SAKURA_MSBUILD_BINLOG|未設定（無効）|診断専用。`msbuild_command` が構築するすべての MSBuild 呼び出し（`build-dev.bat`/`build-sln.bat`/`build-all.bat`）に `/bl:<パス>` を追加し、MSBuild バイナリログを指定パスへ出力する。値は空文字列であってはならず、設定した場合は空白のみの値も含めて明示的エラーになる。ビルド最適化・アセンブリ一覧・LTCG・ビルドターゲットには影響しない。計測が終わったら解除する。|
|SAKURA_MSBUILD_PERFORMANCE_SUMMARY|未設定（無効）|診断専用。`1` または `true` の場合、`msbuild_command` が構築するすべての MSBuild 呼び出しに `/clp:PerformanceSummary` を追加し、コンソールログの末尾にタスク別実行時間の要約を出力する。`0` または `false` は明示的に無効（未設定と同じ挙動）。それ以外の値は明示的エラーになる（無効値を暗黙に無効側へ倒さない）。ビルド最適化・アセンブリ一覧・LTCG・ビルドターゲットには影響しない。|

release promotionのexact `x64`/`Release` compileと、CI通常の`MSBuild` step（Debug/Release）は、
そのstep内で4つのselector/production変数を`cpp`/`rust`/`true`/`true`へ明示します（#376）。
job-global環境には昇格させません。2つのproductionフラグは検証専用でコンパイラ入力にならないため、
通常ビルドの成果物は変わらず、main push Releaseの成果物をrelease promotionがそのまま再利用できます。
同じexact値はrelease provenanceの`build_contract`へ記録され、distribution smokeがpayload実行前に
型と大小文字を含めて照合します。Issue #274の2026-09-08承認は性能gate未達を受容し、Intel実機・長時間canaryを後回しにする例外です。未検証項目を合格とは扱いません。

## SENP v2受入検査の環境変数

`tools/verify-senp-runtime.py`が子testの環境へ設定する変数です。通常のアプリ起動や
配布内容を変更するbuild optionではありません。

|変数|用途|
|---|---|
|`SAKURA_SENP_RUNTIME_FIXTURES`|専用native peer、実v2 Wasm component、scenarioを含む作業ディレクトリ。未設定時は`SenpRuntimeProcess`がskipし、受入runnerはskipを不合格にします。|
|`SENP_PROTOCOL_OUTPUT`|C++またはRust codecが正規化した共通fixtureのJSONL出力先。|
|`SENP_PROTOCOL_PEER_FILE`|反対側のcodec出力を検証するJSONL入力先。runnerは依存順に設定します。|
|`SAKURA_SENP_TEST_COMPONENT`|旧v1の実component回帰試験に使う、Debug build済みIndent Rainbow component。|
|`SAKURA_SENP_VIEW_PROBE`|描画runnerが専用子testだけへ`1`を設定します。disabledのnative View probeを最大120秒の外部キャプチャ対象にするtest専用変数です。通常アプリには影響しません。|

詳細と実行順は[SENP v2 runtime契約](../docs/senp-v2-runtime.md)を参照してください。

## zipArtifacts.bat で設定する環境変数

### 生成する環境変数

|生成する環境変数|説明|有効性|
----|----|----
|ALPHA|alphaバージョンの場合1|x64ビルドの場合|
|BUILD_ACCOUNT|CIのビルドアカウント名|sakuraeditor用のアカウントの場合空|
|TAG_NAME|"tag_"+tag名|tagが有効な場合|
|BUILD_NUMBER|"build"+ビルド番号|CIビルド以外の場合"buildLocal"|
|PR_NAME|"PR"+PR番号|CIでのPRのビルドのみ有効|
|SHORTHASH|commithashの先頭8文字|実体はGIT_SHORT_COMMIT_HASH|
|RELEASE_PHASE|"alpha"または空|x64ビルドの場合のみ有効|
|BASENAME|成果物のzipファイル名(拡張子含まない部分)|常に有効|
|WORKDIR|作業用フォルダー|常に有効|
|WORKDIR_LOG|ログファイル用の作業用フォルダー|常に有効|
|WORKDIR_EXE|実行ファイル(一般向け)用の作業用フォルダー|常に有効|
|WORKDIR_DEV|開発者向け成果物用の作業用フォルダー|常に有効|
|WORKDIR_INST|インストーラ用の作業用フォルダー|常に有効|
|WORKDIR_ASM|アセンブラ出力用の作業用フォルダー|常に有効|
|OUTFILE|成果物のzipファイル名|常に有効|
|OUTFILE_LOG|ログファイルの成果物のzipファイル名|常に有効|
|OUTFILE_EXE|実行ファイル(一般向け)の成果物のzipファイル名|常に有効|
|OUTFILE_DEV|開発者向け成果物のzipファイル名|常に有効|
|OUTFILE_INST|インストーラの成果物のzipファイル名|常に有効|
|OUTFILE_ASM|アセンブラ出力の成果物のzipファイル名|常に有効|
