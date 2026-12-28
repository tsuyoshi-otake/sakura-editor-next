# ビルド方法

<!-- TOC -->

- [ビルド方法](#ビルド方法)
  - [必要なツール](#必要なツール)
    - [サクラエディタ本体のビルド](#サクラエディタ本体のビルド)
    - [インストーラのビルド](#インストーラのビルド)
  - [ビルド手順](#ビルド手順)
    - [実行ファイルのみ](#実行ファイルのみ)
      - [GUI でビルド](#gui-でビルド)
      - [コマンドラインでビルド](#コマンドラインでビルド)
    - [すべてビルド](#すべてビルド)
  - [開発者向け情報](#開発者向け情報)
    - [ビルドで使用する環境変数](#ビルドで使用する環境変数)
    - [ビルドに使用されるバッチファイル](#ビルドに使用されるバッチファイル)
    - [x64 ビルドの増分検証](#x64-ビルドの増分検証)
    - [Output採用証跡台帳](#output採用証跡台帳)
    - [単体テストの実行](#単体テストの実行)
    - [SENP v2 runtimeの受入検査](#senp-v2-runtimeの受入検査)
    - [カバレッジマップによる影響テスト選択](#カバレッジマップによる影響テスト選択)
    - [デバッグ方法](#デバッグ方法)
    - [アセンブリ一覧の生成](#アセンブリ一覧の生成)
    - [githash.h の更新をスキップ](#githashh-の更新をスキップ)
    - [PowerShellによるZIPファイル処理の強制](#powershellによるzipファイル処理の強制)
    - [CIビルドのスキップ](#ciビルドのスキップ)
    - [Editor Core意味的負債台帳](#editor-core意味的負債台帳)
  - [MinGWビルド (実験的)](#mingwビルド-実験的)
    - [MinGWでのビルド方法](#mingwでのビルド方法)
  - [参考情報](#参考情報)
    - [Chocolatey関連](#chocolatey関連)
      - [Chocolateyのインストール](#chocolateyのインストール)
    - [Msys2関連](#msys2関連)
      - [Msys2のインストール](#msys2のインストール)
      - [Msys2コンソールを開く方法](#msys2コンソールを開く方法)
    - [MinGW w64関連](#mingw-w64関連)
      - [MinGW w64のインストール](#mingw-w64のインストール)

<!-- /TOC -->

## 必要なツール

### サクラエディタ本体のビルド

C++20をサポートするC++コンパイラーが必要です。

- [最新のVisual Studio][Visual Studio 最新版] (推奨)
- [以前のバージョンのVisual Studio][Visual Studio 以前のバージョン]
  - Visual Studio 2019 以降
- MinGW64 GCCコンパイラー

**補助ツールとして以下が必須です。**
|ツール名|exe名|説明|
|--|--|--|
|HTML Help Workshop|hhc.exe|Visual Studio同梱のもの|
|CMake|cmake.exe|Visual Studio同梱のもので可|
|PowerShell Core|pwsh.exe|Microsoft Storeなどからインストール|
|Rust toolchain|cargo.exe / rustc.exe|MSVCとMinGWが共有するネイティブRustアーカイブ、SENPのホスト・ツール・WASM拡張のビルドに使用します。`rust/native/rust-toolchain.toml`と`rust/senp/rust-toolchain.toml`がRust toolchain 1.96.0を固定するため、stableを別途選択しません。|
|[7-Zip](https://7-zip.opensource.jp/)|7z.exe|外部依存ファイルの解凍に使用します。|
|Locale Emulator|LEProc.exe|日本語環境以外でHTMLヘルプをビルドする場合に利用します。|
|Auto HotKey|AutoHotKey.exe|日本語環境以外でHTMLヘルプをビルドする場合にソースに腹持ちしたLocale Emulatorを展開する際に利用します。|

### インストーラのビルド

インストーラをビルドする場合のみ必要です。

- [Inno Setup](https://jrsoftware.org/isdl.php) (ISCC.exe)
  - 必須バージョン: 6.7.0 以降
  - 推奨バージョン: [innosetup-6.7.3.exe](https://files.jrsoftware.org/is/6/)

```pwsh
choco install InnoSetup -y
```

詳細は [インストーラビルドの仕組み](../installer/readme.md) を参照してください。

UTF-16走査バックエンドは`SAKURA_UTF16_BACKEND`で明示します。既定は`cpp`で、全9セルの
本番プロバイダーはC++です（Issue #239）。Rust実装は差分検証と、MSVCでの配布を伴わない
比較ビルド用に残します。MSVCとMinGWは共有のRust staticlibをビルド・リンクするため、
固定toolchainとCargoが必要です。
ネイティブ側は`rust/native`のCargoワークスペースから内部`rlib`の
`sakura-simd`と、唯一のRustリンク境界である`rust/native/sakura_native_ffi`の
`sakura_native_ffi.lib`をビルドします。SENPのホスト・ツール・WASM拡張は独立した
`rust/senp`ワークスペース、lockfile、target directoryでビルドされ、SENPだけの
変更ではネイティブstaticlibを再リンクしません。`sakura_native_ffi`がC ABIとpanic
containmentを所有し、各exportはpanicを型付き`InternalError`へ変換してC++へunwind
しません。allocation-freeのstrict UTF-8 primitiveは`no_std`の
`sakura-unicode-core`に分離し、CESU-8や各subsystem固有policyとは混在させません。
文書ファイルのコーデック方針（UTF-16LE/BEとUTF-32LE/BEの符号化済み改行走査）は、
`no_std`と`forbid(unsafe_code)`の`sakura-document-codec`が所有し、自身のC ABIは持たず、
`sakura_native_ffi`経由でのみ利用する比較専用の候補で、本番はC++が担います。

Output authorityは別の`SAKURA_OUTPUT_BACKEND`で明示し、MSVCの既定は`rust`、MinGWは`cpp`です。
MSVCで`cpp`を明示すればビルド単位で戻せます。UTF-16/SIMD backend、ISA dispatch、CPU feature
判定には影響しません。二つの選択は同じ`rust/native/sakura_native_ffi` staticlibを
共有するだけで、provider policyやlifecycleは共有しません。

MSBuildでは`/p:SAKURA_UTF16_BACKEND=cpp`（既定）または明示的な
`/p:SAKURA_UTF16_BACKEND=rust`、MSVCのCMakeでは`-DSAKURA_UTF16_BACKEND=cpp`（既定）
または`rust`を指定します。`rust`は配布を伴わない比較ビルド専用です。
MinGWは`-DSAKURA_UTF16_BACKEND=cpp`を明示します。
`both`、`auto`、空でない未知の値はハードエラーです。Rustワークスペースは
ネイティブなら`rust/native/rust-toolchain.toml`、SENPなら
`rust/senp/rust-toolchain.toml`の固定toolchainを選ぶため、Cargoは各ワークスペースの
ディレクトリを作業ディレクトリにして実行されます。MSBuildの通常のバックエンド・
パッケージ検証はCargoを起動しません。toolchainの導入状態を先に確認する診断時だけ、
`MSBuild.exe sakura_core/sakura.vcxproj /t:PreflightSakuraNativeFfiCargo`を明示的に
呼び出してください。実際のネイティブビルドでは必要なCargo buildが通常どおり実行されます。

Outputも同様にMSBuildでは`/p:SAKURA_OUTPUT_BACKEND=cpp|rust`、CMakeでは
`-DSAKURA_OUTPUT_BACKEND=cpp|rust`を指定します。MinGWは`cpp`固定です。Outputの
選択を変えても`SAKURA_UTF16_BACKEND`は変わらず、逆方向にも影響しません。

配布ビルド・インストーラ・ZIPは`SAKURA_UTF16_PRODUCTION_PACKAGE=true`と
`SAKURA_OUTPUT_PRODUCTION_PACKAGE=true`をそれぞれ設定します。UTF-16の配布用設定は
`SAKURA_UTF16_BACKEND=cpp`だけを受け付け、比較用の`rust`を拒否します。
OutputはIssue #274の独立した採用判断によりRustを既定とし、
`SAKURA_OUTPUT_PRODUCTION_PACKAGE=true`でも`cpp`と`rust`を受け付けます。
Outputのproduction判定はUTF-16のproductionフラグから推測しません。
`both`など未知のモードもCargo・コンパイル・パッケージ処理の前に拒否します。

`main` への push では、Release のソリューションと配布用アセンブリ一覧を別のランナーで並列にビルドします。
`ci listings produce` が作った実行ファイル、PDB、一覧をテスト前に受け取ります。
`ci listings adopt` は同じコミット・実行・試行であること、パッケージ構成、ビルド設定、各ファイルの SHA-256 を照合し、不一致なら停止します。
ダウンロードできない場合は `ci listings local` で製品だけをビルドします。最終的な実行ファイルをテストしてから配布物を作ります。
通常のローカルビルドと手動実行では従来の順序を維持します。

release promotionのexact Release compileと、CI通常の`MSBuild` step（Debug/Release）は、
job-globalではないstep-local環境で
`SAKURA_UTF16_BACKEND=cpp`、`SAKURA_OUTPUT_BACKEND=rust`、
`SAKURA_UTF16_PRODUCTION_PACKAGE=true`、`SAKURA_OUTPUT_PRODUCTION_PACKAGE=true`の4値を
`build-sln.bat`より前に設定します。2つのproductionフラグは検証だけでコンパイラ入力にならないため、
通常ビルドの成果物は変わりません（#376のA/Bで`sakura.exe`のSHA-256とmtimeが一致）。main pushの
Release jobはこの4値で作ったbytesを`Release build record`に記録し、release promotionは証明できる限り
再ビルドせずにそのbytesを出荷します（判定規則は`.github/CLAUDE.md`）。旧tag向けの`GITHUB_SHA`差し替えは従来どおりそのcmd子プロセスだけに
限定します。release provenanceは`x64`/`Release`と4値を`build_contract`へ記録し、distribution smokeは
archive展開やinstaller/application起動より前に、欠落、文字列以外、大小文字違い、backend不一致、`false`を拒否します。
これはRust Output / C++ UTF-16を証明するrelease専用contractです。2026-09-08のユーザー承認により、
既知の性能gate未達を受容し、Intel実機・長時間canaryを後回しにする例外です。これらを合格とは扱いません。
ローカル回帰・配布物同一性・起動終了検証は公開前の必須条件です。

## ビルド手順

### 実行ファイルのみ

#### GUI でビルド

Visual Studio で `sakura.sln` を開いてビルドします。

#### コマンドラインでビルド

用途に応じて次のコマンドを使い分けます。

ビルドのcanonical APIは、Python 3.10以上の標準ライブラリだけで動く
`py -3 tools/build/sakura_build.py`です。`sakura-build.bat`だけが全引数と終了コードを
無変更で転送する正規shimです。既存のnamed `build-*.bat`は旧構文を変換する暫定compatibility
adapterであり、厳密な無判断shimではありません。新規のCI、IDE、文書からは直接Python CLIを使い、
named batchはR10で削除します。

```cmd
sakura-build.bat manifest check
sakura-build.bat lint checkout-invariance
sakura-build.bat generate --check
sakura-build.bat graph check --all-contexts
sakura-build.bat build dev x64 Debug --jobs 8
```

`--jobs` は MSBuild/CMake へ渡す全体予算です。これは「飽和させてよい論理 CPU 数」
であり、node 数と compiler 数へ分割する積ではありません。MSBuild には `/m:jobs` と
`/p:CL_MPCount=jobs` をそのまま渡し、`--jobs 1` では `/m:1` と `/MP1` を明示します。
`tests1` は `sakura` を `ProjectReference` するため大きい 2 つの project は同時にコンパイルされず、
`/MP` は残りのファイル数を超えて子プロセスを作らないので、積は到達しない天井です。
x64 Debug の `sakura.sln` 完全再ビルド実測では `/m:16 /p:CL_MPCount=16` の `cl.exe` 同時数は
最大 17、常駐メモリは最大 2.3 GiB で、所要時間は 90.6 s から 60.8 s へ短縮しました。
詳細は Issue #201 を参照してください。
既存 batch shim の既定予算は論理 CPU 数で、`SAKURA_BUILD_JOBS` で上書きできます。
低レベルの task scheduling は MSBuild/CMake が担当し、CLI は独自 jobserver を実装しません。

| 用途 | コマンド | ビルドする範囲 |
|--|--|--|
| 普段の編集・動作確認 | `build-dev.bat` | `sakura_core\sakura.vcxproj` のみ |
| 本体と単体テストの確認 | `build-sln.bat` | `sakura.sln`（本体と `tests1`） |
| 配布成果物の作成 | `build-all.bat` | 本体、単体テスト、HTML ヘルプ、インストーラ、ZIP |

通常の編集では `build-dev.bat` を使用すると、`tests1` プロジェクトの評価・コンパイル・リンクを省略できます。単体テストのビルドや配布準備には `build-sln.bat` または `build-all.bat` を使用してください。

component graph の唯一の定義は `src/main/modules/modules.json` です。manifest変更後は
`sakura-build.bat generate` を明示的に実行し、CIや通常ビルドでは
`sakura-build.bat generate --check` により生成物のstalenessを検査します。通常ビルドが
生成済みproject fragmentを暗黙に書き換えることはありません。

schema v4 の `production_runtime_providers` は、既存6コンテキストで既定のビルドセレクターが
選ぶ本番プロバイダーを示します。Output は MSVC（MSBuild・CMake）で Rust、MinGW で C++ です。
UTF-16 と URI は全コンテキストで C++ が本番を担います。MSVC の明示的な
`SAKURA_OUTPUT_BACKEND=cpp` ロールバックはビルド側で選択できます。グラフは既定構成を投影します。
`test_build_model.py` は MSBuild と CMake のセレクター定義から既定値を読み取り、投影と比較します。

各コンテキストはツールチェーンに対応する `sakura_native_ffi` アーカイブをリンクします。
アーカイブの `cargo_target_triple` は Cargo のコンパイル先を示し、プロバイダーの
`cargo_target` はクレートのターゲット名です。両アーカイブは共通の
`rust/native/rust-toolchain.toml`、`sakura_unicode_core/Cargo.toml`、`sakura_document_codec/Cargo.toml` をビルド入力に持ちます。
UTF-16・Output・URI の Rust 比較実装は副作用のない `candidate-shadow` として記録します。
`active_runtime_providers` はそのコンテキストでリンクされる実装を示し、実行時に呼び出されることは
示しません。Output の Rust shadow は C++ の Output authority にだけ接続されるため
（`sakura_core/workbench/CWorkbenchRuntime.cpp`）、Rust が本番を担う MSVC の既定構成では起動しません。
URI の Rust 比較実装を呼び出すのは `tests1` の差分テストだけです。

文書のテキスト・Undo・レイアウトは `CEditDoc` 配下の既存 C++ 実装が所有し、
`document-text-undo-layout` の `legacy-production` として宣言します。同じドメインとコンテキストに
比較用プロバイダーを追加する場合は `candidate-shadow` を使用します。

エンコード済み EOL（UTF-16LE/BE・UTF-32LE/BE）の走査は `CFileLoad` と `CReadManager` の
既存 C++ 実装が所有し、`document-file-codec` の `legacy-production` として全 6 コンテキストで
宣言します。Rust の `sakura_document_codec` は副作用のない `candidate-shadow` で、MSVC の 4
コンテキストと MinGW の 2 コンテキストに 1 件ずつ記録します。呼び出すのは `tests1` の
`EncodedEolRustCandidate` 差分テストだけで、本番の読み込み経路は変わりません。MinGW レッグは
`Verify encoded EOL contract execution` と `Verify encoded EOL candidate execution` の 2 ステップで
`EncodedEolContract`（7 件以上）と `EncodedEolRustCandidate`（10 件以上）の実行を確認します。

UTF-8/CESU-8 の全バッファ変換（`CUtf8` / `CCesu8`）も、同じ `document-file-codec` の 2 つ目の能力として
Rust の `candidate-shadow` を持ちます。1 つのドメインは 1 コンテキストにつき本番プロバイダーを 1 件だけ
持つため、プロバイダー記録は能力ごとに増やさず、`sakura-document-file-codec-cpp-provider`、
`sakura-document-file-codec-rust-candidate`、`sakura-document-file-codec-rust-gnu-candidate` の 3 件を
EOL 走査と共有します。MinGW レッグは `Verify UTF-8 codec contract execution` と
`Verify UTF-8 codec candidate execution` の 2 ステップで `Utf8CodecContract`（7 件以上）と
`Utf8CodecRustCandidate`（15 件以上）の実行を確認します。呼び出すのは `tests1` の差分テストだけで、
本番の読み込み・保存経路は変わりません。

### 明示 package restore と runtime staging

canonical driver は native build の前に、選択component/contextの宣言済み package closure だけを
計画して restore します。MSBuild/CMake の project evaluation が manifest を発見して restore する経路は
無効であり、active root が無い/現在の closure と一致しない場合は compile 前に失敗します。

```cmd
py -3 tools/build/sakura_build.py package plan sakura_app --context msvc-x64-debug
py -3 tools/build/sakura_build.py package restore sakura_app --context msvc-x64-debug
py -3 tools/build/sakura_build.py package validate sakura_app --context msvc-x64-debug

rem まず削除候補だけを表示し、確認後に明示適用する
py -3 tools/build/sakura_build.py package gc --keep 3 --max-bytes 8589934592
py -3 tools/build/sakura_build.py package gc --keep 3 --max-bytes 8589934592 --apply
```

package input、追跡済みのvcpkg tool metadata/toolchain/triplet、host/target triplet、graph closure が同じなら、二度目の
`restore` は immutable cache entry を `reused` として再利用します。cache は
`build/pkg/v/e/<content-hash>`、active projection は `build/pkg/v/a/`、LRU 利用記録は
`build/pkg/v/u/`、restore lock は `build/pkg/v/l/` に分離します。GC は active/lock中のentryを
削除せず、LRU・保持数・容量の順で inactive entry のみを対象にします。cache root や active projection を
手で編集せず、不要な entry は必ずこの command で回収してください。

通常の `build dev`、`build solution`、`build distribution` は native build 成功後に、manifestで宣言した
runtime closure を空の configuration別 staging root へ配置します。stagingを単独で再検査/再作成する場合は次を
使用します。未申告の DLL、ZIP、辞書、他runner output は配置しません。

```cmd
py -3 tools/build/sakura_build.py stage runtime --context msvc-x64-debug --product sakura_app
```

`build/staging/<context>/sakura-editor/.sakura-runtime-stage.json` は staged source/destination/sha256 を持つ
deterministic receipt です。runtime asset の証跡は source が残っていることだけではなく、このreceiptと staged
content が現在の graph/output に一致することを確認します。
統合ターミナルの orchestration client は `terminal-tools/` 配下の `sakura-tmux.exe`、`tmux.exe`、
`sakura-harness.exe` として stage されます。このディレクトリは Sakura の interactive terminal child にだけ
PATH prepend され、Task、親プロセス、システム／ユーザー PATH は変更しません。
manifest の runtime edge witness はこの静的 stage 設定を指し、まだ link されていない product output を
`generate --check` 時に要求しません。output の存在・内容は `stage runtime` と receipt 検証で fail-closed に確認します。

R0の製品実行証跡は、静的なrepository台帳とは別に収集してから明示的にmergeします。

```cmd
sakura-build.bat inventory observe-product ^
  --context msvc-x64-debug --product sakura_app --jobs 1 ^
  --output build/evidence/r0/native-msbuild-product.json

rem generatorのExec実行まで観測する場合だけ、clean rebuildを明示する
sakura-build.bat inventory observe-product ^
  --context msvc-x64-debug --product sakura_app --jobs 1 --rebuild ^
  --output build/evidence/r0/native-msbuild-product.json

sakura-build.bat inventory snapshot-resource-ids ^
  --image ja-JP=x64/Debug/sakura.exe ^
  --image en-US=x64/Debug/sakura_lang_en_US.dll ^
  --image zh-CN=x64/Debug/sakura_lang_zh_CN.dll ^
  --accept-current

sakura-build.bat inventory observe-resources ^
  --context msvc-x64-debug --product sakura_app ^
  --native-evidence build/evidence/r0/native-msbuild-product.json ^
  --resource-id-baseline tools/build/baselines/sakura_resource_ids.json ^
  --compat-image en-US=x64/Debug/sakura_lang_en_US.dll ^
  --compat-image zh-CN=x64/Debug/sakura_lang_zh_CN.dll ^
  --output build/evidence/r0/native-resource-table.json

rem runtime、fixture、semantic state、wire protocol、stable test inventory を一つの証跡へ固定する
sakura-build.bat inventory observe-graduation ^
  --context msvc-x64-debug --product sakura_app ^
  --native-evidence build/evidence/r0/native-msbuild-product.json ^
  --resource-evidence build/evidence/r0/native-resource-table.json ^
  --output build/evidence/r0/repository-graduation.json

sakura-build.bat inventory repository ^
  --context msvc-x64-debug --product sakura_app --provider sakura_uri ^
  --native-evidence build/evidence/r0/native-msbuild-product.json ^
  --resource-evidence build/evidence/r0/native-resource-table.json ^
  --graduation-evidence build/evidence/r0/repository-graduation.json ^
  --output build/evidence/r0/repository-inventory.json --strict
```

`observe-product`はMSBuildの製品Buildが成功した後、`CL.read`/`CL.command`、`rc.read`、
`link.read`/`link.command` trackerと、今回の実行だけに属するdiagnostic logを解析します。diagnostic logは
PIDとUUIDで一意な一時pathへ出力し、成否にかかわらず収集後に削除します。翻訳単位、source-controlled
input、生成header/PCH、RC input、link object/resource/library、対象generator targetの終端状態を
repository-relativeな証跡として保存します。証跡にはgraph、context、product、観測source/生成物/trackerの
SHA-256を保持し、欠落、変更、別context、Build未実行のsnapshotはrepository台帳でblockerになります。
製品trackerはvcxprojで宣言された`IntDir`を評価して解決し、`app-avx2`や`app-o1`等の兄弟variantを
名前の類似だけで選びません。observerは内部propertyでそのBuildだけlink MAPを有効化します。MAPが得られる場合、
`Publics by Value` の exact seven `sakura_output_provider_*_v1` rowsと各rowのcontributing archive/memberを
provider-scoped evidenceとして保存し、MAPのhash/sizeと重複・不足を検証します。これは最終imageにprovider
symbol setが存在するprovider ABI closureの補助証明であり、一般の`selected_archive_member_evidence`をOutput provider選択証明へ
流用しません。Rust/C++ production selectorの識別は、既存のLTCG compile-log selector contractが担います。
同じRust archive/memberがC++ candidate経由でもlinkされ得るため、MAPの7 symbolsや同一memberだけではselectorを
識別できません。MAPが無い、形式を解釈できない、またはexact setを満たさない場合、Output link-size reportは
`incomplete`/fail-closedになります。Release LTCGでprovider libraryがlink command payloadへ現れない場合も、
trackerのrepository library inputとの和集合で照合します。MAP生成propertyは証跡収集専用で、通常buildの出力契約へは追加しません。
product-native evidenceはschema v4のままprovider fieldsを後方互換なlink拡張として保持し、既存generic consumerの
不在判定を変更しません。provider fieldsを使うconsumerだけがMAP形式・hash・exact setを必須として判定します。

最終imageをC1eのlink-size証跡へ結び付ける場合は、providerごとに`--final-image-stage-root`と
`--final-image-backend`を明示します。observerはlink直後の`sakura.exe`とMAPを同じcreate-new transactionへコピーし、
source hash、staged hash、sourceの再確認、receiptのfsync、directoryのatomic publishを行います。receiptにはraw payloadを
含めず、相対path、hash、size、platform/configuration、selector、元native evidence hashだけを持たせます。既存の
product-native JSONを上書きしてstageを表現せず、staged recordの`link.final_image_stage` bindingを発行します。binding時には
native観測の元EXE/MAP path・hash・sizeを変更しません。bound recordのhard hashはbindingを含む値ですが、consumerはbindingを
除いたcanonical source-native payloadを再計算し、receiptの`sourceNativeEvidenceSha256`と一致することを確認します。これにより
元のEXE/MAPが後から消えても、stage側のhash/sizeを最終image identityとして再検証できます。
reparse point、root escape、非regular file、既存stage、途中のsource変更は型付きfailureで停止します。

```cmd
py -3 tools/build/sakura_build.py inventory observe-product ^
  --context msvc-x64-release --product sakura_app --rebuild ^
  --final-image-backend cpp ^
  --final-image-stage-root build/evidence/output-final-image ^
  --output build/evidence/native-cpp.json
```

`--final-image-backend rust`でRust cellを別stageへ採取します。observerの通常出力（stage optionなし）は従来どおり
source/tlog freshnessのnative observationです。`evidence output-link-size`は4入力の互換性を維持しつつ、startup
manifestのfinal-image identityとnative recordのstage bindingが無い場合、`FINAL_IMAGE_STAGE_UNPROVEN`としてfail-closedにします。
receipt、EXE、MAP、native hard hashのどれかが後から変更された場合も、stageを再作成せずtyped failureになります。

`--final-image-backend`はstageの配置先を選ぶためのcaller assertionにすぎず、単独ではOutput providerの選択証明ではありません。
native evidenceにselector descriptorが存在する場合はその値も検査しますが、現行のnative観測ではselector fieldsが欠落する場合があります。
そのため厳格な`output-link-size` consumerが、startup manifestのprovider selector、expected backend、stage receipt、native hard hashを最後に突き合わせます。
manifestまたはstage receiptが示すselectorと一致しないlabelは`FINAL_IMAGE_STAGE_SELECTOR_MISMATCH`としてfail-closedになり、欠落したnative selectorを推測で補完しません。

### no-build final-image verify barrier

既に生成済みの bound product-native evidence と immutable final-image stage を、build / package
restore / graph evaluation なしで再検証する場合は、次の専用 barrier を使います。

```cmd
py -3 tools/build/sakura_build.py --format json evidence output-final-image-verify ^
  --native-evidence build/evidence/native-cpp.json ^
  --stage-root build/evidence/output-final-image/cpp ^
  --backend cpp --platform x64 --configuration Release ^
  --artifact-sha256 <sakura.exe-sha256> ^
  --artifact-size-bytes <sakura.exe-size-bytes>
```

この subcommand は parser dispatch 直後に bounded native JSON と stage の EXE/MAP/receipt だけを
読み、semantic graph、build manifest、package plan、MSBuild、Cargo、`inventory observe-product`
を読み込み／起動しません。成功時の JSON schema は次の固定 field を持ちます（raw payload は含みません）。

```json
{
  "ok": true,
  "payloadFree": true,
  "record": "output-final-image-binding-validation",
  "backend": "cpp",
  "platform": "x64",
  "configuration": "Release",
  "boundNativeEvidenceSha256": "sha256:<64-hex>",
  "sourceNativeEvidenceSha256": "sha256:<64-hex>",
  "stageId": "<stage-id>",
  "receiptPath": "<repository-relative-receipt>",
  "receiptSha256": "sha256:<64-hex>",
  "files": {
    "exe": {"path": "<path>", "sha256": "sha256:<64-hex>", "sizeBytes": 1},
    "map": {"path": "<path>", "sha256": "sha256:<64-hex>", "sizeBytes": 1}
  },
  "provider": {"mapSha256": "sha256:<64-hex>", "mapSizeBytes": 1, "memberCount": 1, "symbolCount": 1}
}
```

成功の終了コードは `0` です。入力 path、selector、artifact size、またはその他の usage
不整合は終了コード `2` とし、bound evidence、receipt、EXE/MAP、provider summary の不一致・改竄・
検証不能は終了コード `5` とします。失敗は必ず次の payload-free typed envelope だけを返します。

```json
{
  "ok": false,
  "payloadFree": true,
  "record": "output-final-image-binding-validation",
  "failureCode": "<stable-code>"
}
```

canonical JSON、native hash、receipt の所有者は `sakura_build_lib/output_final_image_evidence.py`
です。PowerShell producer はこの CLI を薄い process boundary として呼び、receipt / hash を再実装しません。
qualified producer の呼出しは observer の Rebuild を一回だけ行い、barrier を (1) observer 後、
(2) manifest生成・publication 前、(3) transaction directory の atomic move 後（move 済み native
evidence を入力）に、ちょうど三回実行します。いずれかが失敗した場合は publication を採用せず、
transaction / stage の所有 cleanup を確認します。cleanup を確認できない場合は
`cleanup-unverified` として残存数と主原因を保持し、採用判定は `decision=HOLD` /
`adoptionEligible=false` のままです。

staged/bound fixtureの単体テストはcanonical serializer、native source/bound hard hash再計算、receipt/file hash bindingの構造互換性だけを確認します。
product-nativeの完全なvalidatorはfreshなCL/link tlogとgraph/package provenanceを必要とするため、fixtureでtlog freshnessを迂回しません。
実機の`inventory observe-product --rebuild`成功後にのみ、生成されたnative recordを通常のproduct validatorへ渡してください。
なお、`output-link-size`のimmutable stageは最終EXE/MAPのpair identityとnative link観測の対応だけを証明します。startup producerが発行する
`runtimeStageReceiptSha256`（runtime DLL等のstage内容・dependency closure）はproducer/paired-runner側のruntime receipt検証が所有し、
link-size consumerはそのreceiptを再構成したり、未提示のruntime provenanceを推測したりしません。

通常のBuildでgeneratorがup-to-date skipになった場合は、target schedulingの観測であってExec実行の
観測ではありません。`--rebuild`は製品をclean rebuildして実際の`Exec` taskを観測するための証跡専用optionです。
全翻訳単位を再構築し、外部package処理も起動し得るため、通常の局所開発ループでは使用しません。generator
実行をgreenにするには、対象targetの実行だけでなく、その厳密なoutput pathが同じ観測のcompiler/RC/link
inputに現れ、producerとconsumerを相関できなければなりません。diagnostic logの時刻や所要時間、一時pathは
hard evidence hashへ含めません。

`build/<Platform>/CMakeTools`は本体と言語DLLが共有するgenerator workspaceです。通常のproject／言語DLLの
Clean・Rebuildはこのdirectoryを削除せず、各generator targetの`Inputs`／`Outputs`で必要な更新だけを行います。
完全なgenerator実行を採取する`inventory observe-product --rebuild`だけが、内部MSBuild propertyを明示して
共有workspaceを先にcleanします。このpropertyは通常のビルド操作用の公開環境変数ではありません。

CMakeがVisual Studio向けに生成する`add_custom_target`は、phony outputのため親buildごとに要求される場合があります。
この場合もobserverは実inputと実outputのcontent hashを比較し、変更がなければ展開、nested build、copy、state更新を
行いません。state fileは全outputの生成成功後だけ発行します。ctagsは親repositoryのgitlinkが指すexact commitを
lock内でarchive/buildし、submodule worktreeのdirty/untracked fileを入力にしません。runtime assetはsymlinkを
実providerへ解決してSHA-256で比較するため、同一内容のstageによってmtimeを更新しません。

`observe-resources`は、先に収集したnative product evidenceと現在の製品EXEのhashが一致する場合だけ、
そのEXEをWindowsのdata/image resourceとして開きます。アプリケーションのentry pointは実行しません。
PE resource tableのtype、name、language ID、size、content SHA-256を正規化し、100,000 entry、1 entry
64 MiB、合計512 MiBを上限として収集します。生成済み製品を再利用するため、このcommand自体はcompile、
link、package restoreを起動しません。

`snapshot-resource-ids`は、`sakura_rc.h`の数値mapping、各言語RC/RC2内で参照されるsymbol、実バイナリの
top-level resource IDとdialog/menu/accelerator/string block内部の数値IDを、content非依存のgolden baselineへ
保存します。出力先の既定値は`tools/build/baselines/sakura_resource_ids.json`です。既存baselineの内容を変更する
場合は`--compatibility-version`を増加させる必要があり、`--accept-current`の明示なしではsnapshotを作成できません。

`observe-resources`へbaselineと全言語imageを渡すと、現在のheader/source/image contractをbaselineと比較し、
一致した場合だけcanonical/nested numeric resource-ID compatibilityをobservedにします。日本語imageには検証済み
native productを必ず使用し、`--compat-image`では残りの言語roleを指定します。baseline、header、RC/RC2、imageの
SHA-256をresource evidenceへ保持するため、採取後の入力変更はvalidationでstaleになります。baselineを指定しない
従来のtop-level table観測も可能ですが、その場合は`RESOURCE_ID_COMPATIBILITY_UNOBSERVED`をblockerとして残します。

Debug製品には通常MAPがないため、link input setの観測だけでstatic archive内の採用memberを証明したとは
扱いません。内部propertyでMAPを採取しても、provider-scoped形式でexact symbol/memberを復元できなければ
Output provider evidenceは未証明のままです。またgeneratorのExecと消費先を相関できても、生成規則の`Inputs`/`DEPENDS`が完全であること、
RC inputの観測がresource table/ID互換であること、vcpkg targetの実行やtrackerの存在がrestore内容であることは
別の証明です。これらの未宣言・未観測gateが残る間、`--strict`は終了コード5を返します。

### Editor Core意味的負債台帳

Issue #18のR0/R1ゲートは、ビルド依存グラフとは別に、Editor Coreの意味的な結合を
再現可能なソース観測として記録します。schema v2では、入力集合をファイルシステム走査から
切り離し、`git ls-files --stage -z`のstage 0 regular fileだけで構成します。gitlink（submodule）、
`externals/`、生成されたmodule projection、vcpkg worktree/local registry、未追跡ファイルは
入力にしません。source/config/testのpath categoryごとに明示したruleだけを適用します。

PR 1Aではbaselineを更新せず、まず次でv2の観測だけを出力します。

```cmd
py -3 tools/build/sakura_build.py inventory semantic ^
  --collect-only ^
  --output build/evidence/r0/editor-core-semantic-v2.json
```

v2 inventoryはexact `source_commit`、scanner implementation hash、tracked source path-set hash、
scope definition hash、rule catalog hash、および`rule × path × line × column`のfindingを保存します。
比較時はbaseline commitからのrenameと不変行を追跡するため、別fileへの負債移動では相殺できません。
変更済みfileの既存負債は増加不可で、既存findingを持つ変更fileは少なくとも1件を減らす必要があります。
C/C++のincludeと完全修飾using宣言だけを変更する依存移行は、無関係な既存負債の削減対象から除外します。
この限定例外でもnew findingとfile間の負債移動は従来どおり失敗します。
新規first-party sourceの違反は0件から開始し、削除は純減、pure renameは同一負債として追跡します。
scanner/scope/rule catalogのhashがbaselineと異なる場合はfail-closedです。

v1 baselineは履歴資料であり、v2の`--strict`比較には使用できません。PR 1Bでは
`4c07ae0058273433e65266809a250304208a49a8` のclean exact commitからv2 baselineを受理した。
Git objectのLFとWindows worktreeのCRLFは同じ行内容として対応付け、scanner implementation hashも
改行表現を正規化してから計算するため、platformごとに既存debtを新規findingへ誤変換しない。先行する
受理recordはappend-only ledgerに残し、最終baselineへの置換も別recordとして追跡する。
`--collect-only`と`--strict`は併用できない。

`--accept-current`は通常の収集やCIから使えません。baselineを受理する開発者操作には、clean tree、
明示したfull HEAD SHA、現在scannerとpath-setの一致、non-CI environment、理由、tracking Issueを要求します。

```cmd
py -3 tools/build/sakura_build.py inventory semantic ^
  --accept-current --source-commit <40-character-HEAD-SHA> ^
  --reason "Reviewed v2 baseline acceptance" --tracking-issue 18
```

この操作はold/new baseline SHA、source commit、scanner/scope/rule/path-set hash、rule/file delta、理由、
Issue番号をbaseline横のimmutable history recordへ書きます。inventory/evidenceは一時ファイルからatomic
replaceし、同じ入力の通常収集で不要なmtime更新は発生しません。

### Semantic waiver policy (#389)

通常のscannerとbaseline comparisonは常に最初に実行します。厳密な例外を記録するledgerは
`tools/build/baselines/semantic-waivers.json`です。ファイルが存在しない、または`{"schema_version":1,"waivers":[]}`
の場合、例外はなく、strict gateの判定は従来どおりです。malformed ledgerや期限切れrecordは、strictの有無にかかわらず
fail-closedです。
`--baseline`で別のbaselineを指定した場合、同じdirectoryの`<baseline名>-waivers.json`を使います。
既定baselineの例外を別baselineへ流用しません。

各recordは`owner`、理由、正の`tracking_issue`、ISO日付の`created`/`expires`、full
`baseline_source_commit`を持ちます。`files`は対象ファイルごとの`sha256:<64 lowercase hex>`を保持し、比較時は
CRLF/CRをLFへ正規化して再計算します。`new_findings`は`rule_id`/`path`/`line`/`column`/`evidence_sha256`の
全一致、`missing_touched_reductions`は`path`/`baseline_finding_count`の全一致で指定します。各対象pathには必ず
fingerprintが必要で、record内のfingerprint対象と例外対象pathは一致させます。recordは同じbaseline commitを対象にし、
作成日は未来不可、期限は作成から90日以内です。日付判定はUTCで行います。

ledgerは記載された正確なfinding/reductionだけをwaiveします。stale target、重複、unknown/missing field、対象ファイルの
fingerprint差、path脱出、baseline差、期限切れは診断付きで拒否し、waiverを無視して通すことはありません。JSON出力では
元の`ok`、`new_findings`、`missing_touched_reductions`をraw comparisonとして保持し、別の`waiver_review`にwaived/
unwaived項目と`effective_ok`を出力します。`--strict`はraw `ok`ではなく、未waiveの項目が残らないことを判定します。

`.github/workflows/architecture-gates.yml`はPR、`main`へのpush、手動実行で常に
`architecture-gates` jobを生成する。path filterやjob条件を置かないので、documentation-only PRでも
required checkがpendingのままにはならない。baseline commitのancestor判定とblob比較に必要な履歴を
checkoutするため、workflowは`fetch-depth: 0`を使う。CI起動前にも同じlintを必須実行し、jobは次の4検証をfail-closedで順に実行する。
semantic graphが参照する`schema-v4.json`のhashもuniversal-newline textから計算するため、WindowsのCRLFと
LinuxのLFでcommitted projectionが相互にstaleになることはない。
legacy MSBuild project内の`ClCompile Include`はWindows pathとして解釈するため、Linux CIでも
consumer projectionのsource removalがWindows checkoutと一致する。

```cmd
py -3 tools/build/sakura_build.py --format json lint checkout-invariance
py -3 tools/build/sakura_build.py --format json inventory semantic --strict
py -3 tools/build/sakura_build.py generate --check
py -3 tools/build/sakura_build.py graph check --all-contexts
```

台帳はASTや所有権解析の代替ではありません。現在は、`GetDllShareData`/
`GetEditWnd`/`GetEditDoc`、生の`new`/`delete`、`catch (...)`、Win32型の言及、public mutable/raw pointer
state、private include、stop不能resource acquisition、test publicization、tests1全体リンク・filtered testの
ヒントを明示的なラチェット対象にしています。C++ codeの検出前にはcomment、ordinary/raw string、character
literalをmaskするため、それらに現れたpatternはfindingになりません。
source file/line/include数とCEditWnd/CEditView/CEditDoc/CEditApp/DLLSHAREDATAのhotspotは
診断情報です。R2以降のSelection/CaretまたはWorking Copyの縦切りでは、台帳を更新してから
型付きport、ライフサイクル、テストの独立性を別ゲートで証明します。

テストの保証集合は`src/test/test-inventory.json`で管理します。対象は`src/main/modules/modules.json`の
`kind: test`コンポーネントすべてです。`test_id`はsource-controlledな安定ID、`runtime.runner_id`と
`runtime.selector`は実行時mappingです。runner分割時は安定IDを維持し、runtime mappingだけを変更します。
discovery失敗、0件取得、重複ID/selector、fingerprint不一致は終了コード7で失敗します。

```cmd
rem 宣言済みrunnerをすべてx64 Debugでビルドしてから実行する
py -3 tools/build/sakura_build.py test inventory refresh-runtime src/test/test-inventory.json

py -3 tools/build/sakura_build.py test inventory verify-runtime src/test/test-inventory.json

rem 更新前の台帳と比べ、追加・削除・状態変更されたstable IDをレビューする
git show HEAD:src/test/test-inventory.json > "%TEMP%\test-inventory-head.json"
py -3 tools/build/sakura_build.py test inventory compare ^
  "%TEMP%\test-inventory-head.json" src/test/test-inventory.json
```

`compare`は2つの台帳をstable ID単位で比べます。追加・削除・状態変更が1件でもあれば`ok: false`
（終了コード7）なので、`added_test_ids`と`missing_test_ids`がこの変更の意図どおりかを確認します。
`collect`の出力は1 runner分しか持たないため、複数runnerの台帳と`compare`すると他runnerの
テストがすべて`missing_test_ids`になります。

`refresh-runtime`、`verify-runtime`、`inventory observe-graduation`は、`--runner`を省略すると宣言済み
runnerのDebug出力（生成runnerは`build/components/msvc-x64-debug/<id>/bin/<id>.exe`、`tests1`は
`x64/Debug/tests1.exe`）を使います。`--runner runner-id=executable`を指定する場合は宣言済みrunnerを
過不足なく列挙する必要があり、不足または未宣言のrunnerは`TEST_RUNNER_SET_UNDECLARED`で拒否します。

比較のhard gateはstable ID集合とenabled/disabled状態です。runner/selectorのremapは
明示的に報告しますが、stable IDが維持されていれば保証差分とは扱いません。baselineには
収集元revision、dirty状態、test executableのSHA-256を保存します。

`refresh-runtime`は既存selectorのsilent deleteを拒否します。意味を維持した名称変更は
`--remap stable-test-id=runner-id::selector`で、意図的に削除したテストは`--retire stable-test-id`で
明示し、retireしたIDはcommit messageに列挙します。まだdiscoverされるテストのretireは
`TEST_RETIRE_LIVE`で拒否します。無効なテストを有効なselectorへ戻す場合は、同じIDの
`--remap`と`--enable stable-test-id`を両方指定します。逆方向の無効化、未使用のID、
状態が変わらない指定は拒否します。`compare`は引き続き状態変更を差分として報告します。
新規selectorは保証追加としてstable ID集合へ加わります。更新後は
必ず`verify-runtime`を実行し、すべてのrunnerでmissing／unexpectedがともに0であることを確認します。
`collect`は1 runner分を新しい`tests1:` IDで作り直すため、`refresh-runtime`が管理する台帳への
上書きを`TEST_INVENTORY_COLLECT_WOULD_DROP`で拒否します（#324）。

```cmd
build-dev.bat <Platform> <Configuration>
```

既定のユーザープロファイルは実行ファイルの場所によらず、Windows の
%APPDATA%\sakura に保存されます。Debug/Release の切替、配布版の更新、
再インストール後も設定・拡張機能・プロファイルを共有できます。
実行ファイル隣接のポータブルプロファイルが必要な場合だけ、実行ファイルと
同じフォルダーに sakura.exe.ini を置き、[Settings] の MultiUser=0 を
明示してください。

**例: x64 の Debug 本体ビルド**
```cmd
build-dev.bat x64 Debug
```

本体と単体テストをまとめてビルドする場合は `build-sln.bat` を使用します。

```cmd
build-sln.bat <Platform> <Configuration>
```

**例: x64 の Release ビルド**
```cmd
build-sln.bat x64 Release
```

**Visual Studio 2019を指定してビルド**
```cmd
set NUM_VSVERSION=16
build-sln.bat x64 Release
```

参考: [MSBuildの検索について](./find-tools.md#msbuild) で `NUM_VSVERSION` の詳細を説明しています。

### すべてビルド

実行ファイル、ヘルプファイル、インストーラをすべてビルドします。

```cmd
build-all.bat <Platform> <Configuration>
```

**例: x64 の Release ビルド**
```cmd
build-all.bat x64 Release
```

x64 Release は、最小要件を AVX とする単一の `x64\Release\sakura.exe` を生成します。
AVX2 および AVX-512F/BW を使う処理はソース単位で分離してコンパイルし、プロセス起動時に
CPUID と XGETBV で CPU・OS の保存状態を一度だけ確認して、利用可能な最上位実装へ
関数ポインターを固定します。グローバルな AVX-512 ティアは、C++ バイトスキャナの
末尾処理が AVX2 実装へ委譲するため、AVX-512F/BW と OS 状態に加えて AVX2 も必要です。
比較用に残した Rust UTF-16 AVX-512BW カーネルも、同じ AVX2 と OS の保存状態を必要とします。
追加の ISA 別バイナリは生成しません。

### R1 candidate component pilot (URI)

Issue #15のR1基盤では、URIをcandidate vertical sliceとして検証します。これはL4独立性の完成、
`sakura_app`/`tests1`の置換、またはR1a完了の宣言ではありません。semantic graphと生成projectionの
確認は次のコマンドで行えます。

```cmd
py -3 tools/build/sakura_build.py manifest check
py -3 tools/build/sakura_build.py generate --check
py -3 tools/build/sakura_build.py graph check --all-contexts
py -3 tools/build/sakura_build.py inventory repository --context msvc-x64-debug --product sakura_app --provider sakura_uri
py -3 tools/build/sakura_build.py inventory repository --context msvc-x64-debug --product sakura_app --provider sakura_uri --strict
py -3 tools/build/sakura_build.py plan component sakura_uri_tests --context msvc-x64-debug --phases compile,link
py -3 tools/build/sakura_build.py plan component sakura_uri_tests --context cmake-msvc-x64-debug --phases compile,link
py -3 tools/build/sakura_build.py test component sakura_uri_tests --context msvc-x64-debug --jobs 1
py -3 tools/build/sakura_build.py test component sakura_uri_tests --context cmake-msvc-x64-debug --jobs 1
py -3 tools/build/sakura_build.py build fixture abi-pack-mismatch --context msvc-x64-debug
py -3 tools/build/sakura_build.py build fixture abi-iterator-mismatch --context msvc-x64-debug
py -3 tools/build/sakura_build.py build fixture abi-opaque-compatible --context msvc-x64-debug
py -3 tools/build/sakura_build.py path-matrix test component sakura_uri_tests --contexts msvc-x64-debug,cmake-msvc-x64-debug --jobs 1
py -3 tools/build/sakura_build.py verify rebuild-closure sakura_uri_tests --contexts msvc-x64-debug,cmake-msvc-x64-debug --jobs 1 --samples 5
```

`inventory repository`はR0 dependency/provenance台帳を
`build/evidence/r0/repository-inventory.json`へ保存します。baseline modeは収集に成功すればexit 0ですが、
それはL4独立性の合格を意味しません。`--strict`は未所有file、未申告include、未解決quoted include、
source内link directive、製品へのprovider source埋込み、CMake source glob、未分類package、global restore、
testからの製品object取り込み、共有resource ID header、stale graduation evidence、partial/not-observed classが一つでも残ればexit 5です。
台帳はMSBuild/CMakeの生成出力・入力・tool witness、RC/RC2 include、AdditionalDependencies/ProjectReference、
vcpkg manifest install triggerも構造化します。ただし、build定義の静的観測はnative compiler/linker/resource compiler/
package restoreの実行観測を代替しません。全witnessはevidence fileに保持し、端末出力は件数とhashの有界な要約にします。

2026-08-04のbaselineでは`collection_ok=true`、`graduation_ready=false`でした。URIは`sakura_app`に
`UriIdentity.cpp`が直接compileされる`embedded_in_product`状態であり、生成provider projectへの参照もmanifest edgeもありません。
したがってcomponent pilotの単独build成功だけをもって製品上の独立componentとは扱いません。

public usage closureとfinal static-link closureは別の情報です。`propagation=none`はpublic propagationを
止めますが、providerのprivate/transitive static archiveをfinal linkから削除しません。compile-only edgeは
providerのpublic include rootだけを渡し、MSBuild ProjectReferenceやCMake link targetを追加しません。
component stale checkはcommitted stampのcontent hashを使い、選択contextのnative closureだけを検査します。
全projectionの再描画、generated root全走査、別context専用provider追跡は行いません。repository全体の
stale/unexpected outputはfull `generate --check`が検査します。条件付きlink edgeのMSBuild
`ProjectReference`はactiveな`Configuration|Platform`だけで有効になり、同じMSBuild物理キーを複数contextへ
割り当てるmanifestは拒否されます。

public-type-onlyの`contract`/`aggregate`はsource/private state/runtime assetを持たないheader-only interfaceです。
MSBuildではUtility、CMakeではINTERFACEへ投影し、空archiveを作りません。component CMake childではtoolchain/package
discovery環境を除去しますが、legacy/full commandの環境は変更しません。

C++ contract edgeは、consumerとproviderのproject compile profileから契約種別が要求するfieldだけを比較します。
MSVC projectionはedge/field単位の`#pragma detect_mismatch`をforce-includeし、`default_pack`や
`iterator_debug_level`の不一致をLNK2038で名前付き拒否します。これはgraph checkを置き換えるものではありません。
opaque C handle契約は`abi_family`と`arch`だけを要求するため、C++内部のpack差を理由に過剰拒否しません。
上記3 fixtureは「期待したlink失敗」を成功として型付きterminal stateへ変換し、opaque fixtureは実行まで検証します。

`path-matrix`はnormal、ASCII space、日本語の3 checkoutを実際に作り、canonical component testとboundary
evidenceをMSBuild/CMakeで実行します。semantic graph hashとroot非依存hard evidence hashが3 caseで一致し、
最後にcandidate componentだけをmanifestから戻すstandalone revert rehearsalが成功した場合だけgreenです。
VS付属CMakeが日本語pathで異常終了する環境では、CMake childの間だけ同一checkoutを指す短いASCII junctionを
使用します。`os.path.samefile`で同一性を確認し、build treeに記録したidentityからevidence収集時のpath spellingを
再生成します。junctionはsuccess、failure、timeoutの終了経路で削除され、MSBuildとlegacy/full CMakeには適用しません。

`verify rebuild-closure`は元checkoutを変更せず、`~/tmp`配下の短い隔離コピーでclean、反復no-op、
private cpp、private header、public contract、MSBuild DesignTimeBuildを実行します。object、archive、executableの
mtime・size・SHA-256をphase間で比較し、期待したcompile/archive/link集合との過不足、生成projectionの
書換え、package restore、component test終了値をJSONへ保存します。既定出力は
`build/evidence/r1a/rebuild-closure/evidence.json`です。URI pilotはprivate headerを明示所有し、providerだけの
compile/archiveと対象test linkへ閉じることを検査します。PCH、resource、generated inputは所有しないため、
それらのmutationを検証したことにはなりません。

有効なCMake/Ninja component build treeでは、canonical CLIは毎回の明示configureを省略し、native build graphへ
直接渡します。source root、generator、configuration、cache、native build fileのいずれかが一致しない場合は
configureを実行します。CMakeLists等が変更された場合の自動再configureはNinja/Makefilesが所有します。

この作業時点で、manifest/graph check、generator再生成、tools/buildの69 unit tests、URIのMSBuild Debug
component test、MSBuild `/t:Rebuild`、CMake/Ninja `--clean-first` + CTest Debug、component-boundary evidenceを
実行済みです。MSBuild rebuildは`/MP1`でcl.exe/link.exeを実行し、0 warning/0 errorでした。CMakeは明示的な
MSVC toolchain environmentを構築した後、component childだけの環境分離を有効にして4 build stepsとCTest
1/1 passを確認しました。生成URI projectのDesignTimeBuild、ABI mismatch/opaque C fixture、基本path matrix/standalone revert、
両backendのclean/no-op/private cpp/private header/public contract rebuild closureは確認済みです。5回no-opのevidence-mode native child中央値は
MSBuild 363.451 ms、CMake/Ninja 73.755 msで、CMakeの明示configureは0回でした。MSBuild DesignTimeBuild中央値は
267.125 msです。これらは移行前比較のないbaseline-onlyであり、canonical CLI全体の改善率とは扱いません。
R0 repository inventoryは2,673 C/C++/resource候補と8,647 includeを走査し、未所有file 27、
未所有providerへのinclude 250、未解決quoted include 17、source link directive 17を記録しました。
さらにgenerated/resource/product-link/packageの静的provenanceを記録し、global vcpkg restore、`tests1`の
製品object取り込み、language resourceの未所有、共有resource ID headerをblockerにしました。MSBuild x64 Debugの
native product observationでは566翻訳単位、PCH create 1/use 556/none 9、source input 1,151、生成header 16、
link object 566、resource 1を観測し、`sakura_app -> sakura_uri`が`UriIdentity.obj`を直接linkするwitnessを得ました。
一方、selected archive member、generator実行、resource table、package restoreは未観測のままです。同一入力の再収集で
hard evidence hash、JSON SHA-256、mtimeが不変で、strictは規範終了コード5でした。
legacy Release、MinGW、R1bのjunction/long-path/response-file matrixは別gateとして未実行であり、未実行の結果を
passとは扱いません。詳細な採否と残余riskは[`docs/l4-component-build-r1a-status.md`](../docs/l4-component-build-r1a-status.md)
に記録します。

## 開発者向け情報

### ビルドで使用する環境変数

[ビルドで使用する環境変数](./build-envvars.md) を参照してください。

### ビルドに使用されるバッチファイル

[ビルドに使用されるバッチファイル](./build-batchfiles.md) を参照してください。

### x64 ビルドの増分検証

Windows Terminal の取り込みファイルの SHA-256 を検証するには、以下を実行します。

```pwsh
.\tools\verify-build-incremental.ps1 -ValidateImportedFiles
```

既にビルド済みの x64 構成について、ベースラインビルドと続く no-op ビルドの binlog を保存し、`sakura.exe` の更新時刻が変わらず、2 回目の診断ログに `cl.exe`、`link.exe`、`CL`、`Link` タスクがないことを確認するには、以下を実行します。Visual Studio の開発者コマンド プロンプト、または `msbuild.exe` が `PATH` にある PowerShell から実行してください。

```pwsh
.\tools\verify-build-incremental.ps1 -VerifyNoOpBuild -Platform x64 -Configuration Release
```

binlog と診断ログは `artifacts/build-verification/` に保存されます。個別の非公開 `.cpp` を確認する場合は `-ProbeCpp <path>` を加えます。対象が含まれる `.vcxproj` を表示し、一時的に更新時刻を進めてビルドした後、元の更新時刻へ復元します。テスト後にこのリポジトリに関連するプロセスだけを報告するには、`-ListSurvivors` を使用します。このスクリプトはプロセスを終了しません。

### Output採用証跡台帳

Issue #274 の Output provider比較結果は、producerが出力したpayload-free JSONをそのまま採用判定へ渡さず、
canonical JSONから再導出した不変レコードへ追記します。台帳は `records/` 配下に
`record-00000001-<record-sha256-prefix>.json` の形で保存されます。各レコードはsource evidenceのSHA-256、
前レコードのSHA-256、sequence、backend、`x64`/`Debug|Release`、source/selector/host/toolchain/package/corpus/command
のhashまたは有界なmetadata、artifact hash、結果statusを持ちます。ファイル名のexclusive create、canonical hash、
前レコードhash chainを検証するため、既存レコードの上書きや削除を前提にしません。`path`、raw command、text、
content等のpayload-bearing fieldは入力時に拒否し、failure/skipped/survivorを含む結果も破棄しません。
append時は台帳rootの`.append.lock`をexclusive createしてverify・sequence決定・record作成を一つのtransactionに
直列化します。プロセスが途中終了してlockまたは不完全recordを残した場合も自動復旧せず、verifyが検出して
fail-closedします。内容を確認してから、台帳所有者が原因を解消したうえで明示的に再実行してください。

backendはCLIのラベルを根拠にせず、source evidenceに含まれるartifact/provider観測、selector、configurationから
正規化します。paired reportやprovider analysisは両providerのartifactが観測された場合だけ `paired` として保持します。
必要なprovenanceが無い既存証跡（例: `verifier`だけを持つnative incremental evidence）は履歴として記録できますが、
欠落metadataを補完せず `complete=false` のままです。台帳の採用判定は常に `decision=HOLD`、
`adoptionEligible=false` であり、性能passやCLIの成功終了だけでproduction providerを切り替えません。

```cmd
rem payload-free producer evidenceを検査し、Output採用台帳へ一度だけ追記する
py -3 tools/build/sakura_build.py evidence output-append ^
  --source build/evidence/output-startup-smoke-<run>\results\paired-startup-<run>.json ^
  --ledger-dir build/evidence/output-adoption-ledger

rem レコード名、schema、canonical hash、source重複、sequence/hash chainを検証する
py -3 tools/build/sakura_build.py --format json evidence output-verify ^
  --ledger-dir build/evidence/output-adoption-ledger
```

`output-append` は既存台帳が一件でも壊れている場合、または同じsource evidence SHA-256が既にある場合に
fail-closedします。`output-verify` は欠落sequence、改竄されたrecord、別hashのファイル名、symlink/reparse point、
一時ファイル、未知のrecord fieldを検出し、payloadを表示せず型付きfailure codeだけをJSONで返します。台帳が空の場合の
headは `genesis` です。これはC1eの採用GO判定ではなく、Debug/Release・cpp/rustの実測、correctness/build/package/
provider workload/compatibility各gateと、Issue #274が要求する明示的なGO/NO-GO決定を後続工程で結び付けるための
append-only receiptです。

### Output link/MAP/size gate証跡

既存のproduct-native evidence二件（C++/Rust）とbuild manifest二件から、link入力と最終イメージの比較を行う場合は、
台帳v1とは独立した専用reportを生成します。完全なfinal-image-bound reportには、各構成の
`output-startup-build-manifest`（`sakura.exe`のhash/sizeを含む）が必要です。`output-provider-build-manifest`はtests1.exe
用なので入力として受理できますが、最終イメージを証明できず `FINAL_IMAGE_UNPROVEN` のincomplete reportになります。
次のコマンドは、両providerが同じclean source、`x64`、`Debug`または`Release`、`UTF16=cpp`、production package無効で
あること、selector proof、link command hash、MAP hash/size、静的Rust archive/member、provider symbolのexact-one証跡を
突き合わせます。

```cmd
py -3 tools/build/sakura_build.py --format json evidence output-link-size ^
  --cpp-native-evidence build/evidence/native-cpp.json ^
  --rust-native-evidence build/evidence/native-rust.json ^
  --cpp-manifest build/evidence/output-startup-cpp-manifest.json ^
  --rust-manifest build/evidence/output-startup-rust-manifest.json ^
  --output build/evidence/output-link-size.json ^
  --threshold-percent 5
```

reportは `payloadFree=true`、`decision=HOLD`、`adoptionEligible=false` を固定し、exe/MAPのraw pathやlink command、
archive member名は保存しません。入力から最終イメージ、MAP、member、static archive、provider symbolの証明が一つでも
不足・不一致・改竄されている場合は、推測せず `status=incomplete` と型付きfailure codeを記録します。`incomplete` の
reportは常にsize gate不合格です。すべての証明がそろっていてRustイメージの増分が5%を超える場合だけは、測定自体を
`status=complete` として保持し、`sizeGate.pass=false` として終了コード5を返します。これは証拠不足と実測gate失敗を
混同しないための扱いであり、いずれもproduction provider採用を許可しません。このreportはOutput adoption ledger v1を
変更せず、最終GO/NO-GO決定の代替にもなりません。

なお、product-native evidenceの一般的なarchive member差分やmanifestのarchive export一覧だけでは、最終イメージに
Output providerのmember/symbolが選択されたことを証明できません。selector proofのarchive/export契約と、最終linkに
おけるprovider-specific selectionは別の証跡です。producerが明示したprovider-scoped member/symbol evidenceが無い場合は
`PROVIDER_MEMBER_UNPROVEN` または `FINAL_PROVIDER_SYMBOL_UNPROVEN` として停止します。RustがC++より小さい場合の
`deltaBytes`は負値を許容しますが、サイズ・件数は常に非負でなければなりません。

### 単体テストの実行

`build-sln.bat` でビルドした構成の `tests1.exe` を実行します。

```cmd
x64\Debug\tests1.exe
```

`tests1.exe` には、実際のエディタ画面やダイアログを起動する UI・連携テストも含まれます。特に `WinMain/WinMainTest.*` は既定設定のテストプロファイルを使用するため、普段の設定とは異なる外観でエディタが起動します。

UI を起動しないローカル確認では、対象を確認して `--gtest_filter` で除外してください。現在のヘッドレス確認例は次のとおりです。

```cmd
x64\Debug\tests1.exe --gtest_filter=-MacroMgrTest.*:CPpaTest.*:SelectFileTest.*:FileDialog/FileDialogTest.*:CDlgProfileMgrTest.*:TrayWndTest.*:EditWndTest.*:WinMainFuncTest.*:WinMain/WinMainTest.*
```

このフィルターは UI・外部連携を含むテストを省くため、最終確認では必要なテストを別途実行してください。

GitHub-hosted runner は非対話セッションのため、標準 CI でも同じフィルターを環境変数 `GTEST_FILTER` から適用します。CI では CTest と Actions の両方に上限時間を設け、失敗時を含めてリポジトリ配下の `tests1.exe`、`sakura.exe`、および関連するカバレッジプロセスを検査・終了します。完全な UI・連携テストは、対話可能な Windows セッションで別途実行してください。

`main` への push の初回は、構成に依存しない `pytest` と `BuildToolTests` を MSVC の Debug と
MinGW の Release でそれぞれ1回実行します。各構成の C++ テストと実行件数の検査は維持します。
MSVC では CTest で最大3件を並列実行します。PR、手動実行、再実行、リリース昇格では
各ジョブで通常のテスト一式を実行します。

MinGW の Rust ソース更新後の再ビルド検証は、上記の初回 push で直前のコミットとの差分が
既存の C++ ファイルの変更だけの場合、Release に集約します。対象は `sakura_core/` と
`src/test/cpp/tests1/` 配下の `.cpp` と `.h` です。テスト台帳と `README.md`、`docs/` 配下の
Markdown の同時更新も対象です。ファイル追加・削除、ビルド定義や Rust の変更、
push 前のコミットが直接の親と一致しない場合、差分を取得できない場合は両構成で検証します。

`py -3 tools/build/sakura_build.py test components --context <context>` は、
`modules.json` に宣言された `kind: test`、`build_definition: generated` のランナーのうち、
指定のコンテキストに対応するものを宣言順に実行します。レガシーの `tests1` は対象外です。
ランナーのビルドやテストが失敗しても、残りのランナーを実行します。ランナーの実行前に構成エラー
（生成済みのビルド定義が古い場合の `GENERATED_MODEL_STALE` や、バックエンドターゲットが
1 件以外の場合など）を検出すると、そのエラーの終了コードでコマンドを直ちに終了します。
各ランナーの結果は `component-test <id> <passed|build_failed|test_failed>` の形式で 1 行ずつ表示し、
最後の行に成功したランナーの件数を表示します。全ランナーが成功した場合は
終了コード `0`、ビルド失敗が 1 件でもあれば `6`（`EXIT_BUILD`）、ビルド失敗がなくテスト失敗が
あれば `7`（`EXIT_TEST`）を返します。必須の MSVC ワークフローでは、Debug と Release の
両方でヘッドレステストの直後に実行します（#440）。

### SENP v2 runtimeの受入検査

`build-sln.bat x64 Debug`の後、`py -3 tools/verify-senp-runtime.py --offline`で、
実Wasm hostと応答停止・異常終了するpipe peerを検査できます。可視windowの起動やpackageの
インストールは行いません。locked dependencyのcacheが未準備の場合だけ`--offline`を省略します。
fixtureとlogは既定で`~/tmp/`へ保存し、childの期限、受入testのskip拒否、process回収を検査します。
`--output-dir`で専用保存先、`--tests1`で再build済みrunnerを指定できます。
`--prepare-only`はfixture作成だけで、検査合格とはしません。
テスト用環境変数とv1/v2境界は[runtime契約](../docs/senp-v2-runtime.md)を参照してください。

### カバレッジマップによる影響テスト選択（オフライン診断）

Issue #47 で作成した選択器は、OpenCppCoverage の Cobertura 断片をスイート単位で
統合し、変更ファイルを GoogleTest selector へ変換するオフライン診断として保持します。
GitHub Actions の producer/cache/consumer 経路は Issue #166 で廃止済みです。実測では
map 生成に 94.43 runner-minutes、1 PR あたりの削減は約 4.77 runner-minutes で、損益分岐は
同一 base を共有する 20 PR でした。最近の履歴で確認できた最大値は 2 PR のため、ホスト
CI は Debug/Release とも常に full headless suite を実行します。
マップのスキーマは [`tools/build/coverage-map.schema.json`](build/coverage-map.schema.json)
です。マップには main の `base_sha`、`tests1.exe` の SHA-256、テスト inventory の
guarantee fingerprint を保存するため、別の main 成果物を誤って再利用できません。
CLI の `coverage_cache_key` は `tia-map-windows-x64-<base-sha>-<schema-version>` 形式を
返しますが、現在これを読み書きする Actions cache はありません。

```cmd
py -3 tools/build/sakura_build.py test coverage-map merge ^
  --base-sha <main-sha> ^
  --test-binary x64/Debug/tests1.exe ^
  --inventory src/test/test-inventory.json ^
  --fragment FooTest.*::coverage/FooTest.xml ^
  --output coverage/coverage-map.json

py -3 tools/build/sakura_build.py --format json test coverage-map select ^
  --map coverage/coverage-map.json ^
  --inventory src/test/test-inventory.json ^
  --base-sha <main-sha> ^
  --modules-json src/main/modules/modules.json ^
  --changed-file M::sakura_core/CEditView.cpp ^
  --smoke-selector RequestService.CancellationIsTerminalBeforeTransport
```

スイート単位の収集を複数 runner に分割する場合は、同じ inventory・runner・除外 selector
から `plan` を作ります。各 shard は通常の `merge` で小さな partial map を作り、最後に
`merge-partials` で provenance が一致するものだけを統合します。巨大な Cobertura XML を
job 間で渡してはいけません。

```cmd
py -3 tools/build/sakura_build.py --format json test coverage-map plan ^
  --inventory src/test/test-inventory.json ^
  --runner-id tests1 ^
  --shard-index 0 --shard-count 8 ^
  --exclude-selector MacroMgrTest.* ^
  --output coverage/plan-0.json

py -3 tools/build/sakura_build.py --format json test coverage-map merge-partials ^
  --base-sha <main-sha> ^
  --inventory src/test/test-inventory.json ^
  --partial-map coverage/partial-0.json ^
  --partial-map coverage/partial-1.json ^
  --output coverage/coverage-map.json
```

`select` の `mode` は `selected`、`smoke`、`full` のいずれかです。マップ不在・SHA／inventory
不一致・Cobertura に存在しない production file・削除／rename・CMake/MSBuild/vcpkg/modules/
test-runner/PCH の変更・選択テストが全体の 65% 以上、または smoke selector の不整合は、
`full_fallback: true` と空の positive filter を返します。呼び出し側はこの結果を全件実行へ
渡し、0件成功として扱ってはいけません。Markdown等の文書だけが変更された場合は
`mode: smoke` となり、影響テスト数が0でも指定した smoke selector を必ず実行します。

`modules.json` の source/header/include root は module 単位の展開に使われるため、header や
inline/template の変更も同じ module の coverage suite を選べます。modules の所有範囲に
入らない production file は安全側に全件へフォールバックします。

この CLI をホスト CI に戻す場合は、map 生成コスト、実際の同一 base 再利用数、失敗率を
再計測し、生成側を含む runner-minutes で損益分岐を満たす設計にしてください。選択結果が
空、古い、または不明な場合にテスト0件を成功として扱ってはいけません。

### デバッグ方法

- [タスクトレイのメニュー項目をデバッグする方法](./debug-tasktray-menu.md)
- [大きなファイルの作成方法](./create-big-file.md)

### アセンブリ一覧の生成

通常の Visual Studio / MSBuild ビルドでは、コンパイル時間とディスク書き込みを抑えるため `.asm` 一覧を生成しません。調査目的で必要な場合は、環境変数 `SAKURA_GENERATE_ASSEMBLY_LISTINGS` を `1` に設定します。

```cmd
set SAKURA_GENERATE_ASSEMBLY_LISTINGS=1
build-dev.bat x64 Release
set SAKURA_GENERATE_ASSEMBLY_LISTINGS=
```

設定を切り替えた直後はコンパイラーオプションが変わるため、次のビルドで一度だけ再コンパイルが発生する場合があります。`build-all.bat` はスクリプト内だけで、配布 CI は Release の MSBuild ステップだけで、この設定を自動的に有効化します。CMake からビルドする場合は `-DSAKURA_GENERATE_ASSEMBLY_LISTINGS=ON` を指定します。

Release の全プログラム最適化では、製品オブジェクトに記録された `/Fa` 出力先が LTCG 時にも使われます。`cl.exe` が先に書く中間 listing は Link/LTCG が同じ出力先へ最終 listing を書く直前に製品プロジェクトが削除します。`tests1` はその製品 `/GL` オブジェクトを support archive 経由で再リンクするため、一覧付きの solution を一度にビルドすると tests1 の LTCG が製品用 `.asm` 出力先を再実行して `C1083 ... Permission denied` / `LNK1257` になり得ます。そこで一覧を要求した `build-sln.bat` と `build-all.bat` は、まず `SAKURA_GENERATE_ASSEMBLY_LISTINGS=false` を明示した solution build で tests1 を完了させ、次に `sakura_core\\sakura.vcxproj` だけを `true`・`/m:1` で再ビルドします。この第二段階の `/m:1` は tests1 の再リンクから製品 pass を隔離するためのもので、`/p:CL_MPCount` には通常どおり全予算が渡ります。出荷される listing を書くのは LTCG のコード生成段で、そこは製品プロジェクトの listing branch が `/CGTHREADS:1` で直列化します。コンパイル段まで直列化しても出力は変わらず（539 個の `.asm` が SHA-256 で完全一致）、332.78 秒中 103.75 秒を失うだけだったため、`MultiProcessorCompilation` の無効化は削除しました（Issue #203）。生の MSBuild solution build に listing を直接指定する代わりに、必ずこの canonical entry point を使ってください。

`build-sln.bat` と `build-all.bat` は、まず一覧を明示的に無効にした通常の solution ビルドで `tests1.exe` を完成させ、その後に `sakura_core\sakura.vcxproj` だけを一覧有効で再ビルドします。`tests1` は製品の `/GL` オブジェクトを再リンクするため、一覧有効なオブジェクトをそのまま与えると記録済みの製品用 `/Fa` パスへもう一度出力しようとするためです。この二段階化により、出荷する `sakura.exe` とその `.asm` は対応したまま、テストのリンクは一覧出力に触れません。一覧を生成しない通常ビルドの並列度と一段階の実行は変わりません。

### MSBuild の実行観測（バイナリログ／PerformanceSummary）

MSBuild ステップがどこで時間を使っているかを調べたいだけで、最適化・アセンブリ一覧・LTCG・ビルドターゲット・CI トリガーは何も変えたくない場合は、診断専用の環境変数を使います。`build-dev.bat`/`build-sln.bat`/`build-all.bat` のいずれで実行しても、内部で組み立てるすべての MSBuild コマンドラインに反映されます。

```cmd
set SAKURA_MSBUILD_BINLOG=%CD%\build\logs\msbuild.binlog
set SAKURA_MSBUILD_PERFORMANCE_SUMMARY=1
build-sln.bat x64 Release
set SAKURA_MSBUILD_BINLOG=
set SAKURA_MSBUILD_PERFORMANCE_SUMMARY=
```

`SAKURA_MSBUILD_BINLOG` はパスを設定すると `/bl:<パス>` を追加し、[MSBuild Structured Log Viewer](https://msbuildlog.com/) 等で開けるバイナリログを出力します。空文字列（空白のみを含む）を設定するのは明示的エラーです。`SAKURA_MSBUILD_PERFORMANCE_SUMMARY` は `1`/`true` で `/clp:PerformanceSummary` を追加してコンソール末尾にタスク別実行時間の要約を出力し、`0`/`false` は未設定と同じ無効な状態になります。それ以外の値はどちらの変数も明示的エラーとして失敗します。計測が終わったら両方とも解除してください。

### githash.h の更新をスキップ

ビルド時に git の commit hash を `githash.h` に出力します。これによりバイナリが commit hash から特定できますが、バイナリが変化しないリファクタリングでもバイナリが異なってしまいます。

検証を容易にするため、環境変数 `SKIP_CREATE_GITHASH` を `1` に設定することで commit hash の更新をスキップできます。

**注意:** `githash.h` が存在しない場合は、この環境変数に関係なく生成されます。

**実行例:**
```cmd
set SKIP_CREATE_GITHASH=1
build-sln.bat x64 Release
build-sln.bat x64 Debug
```

### PowerShellによるZIPファイル処理の強制

通常、`7z.exe` が利用可能な場合は自動的に使用されます（高速）。デバッグ目的で [PowerShellスクリプト](./zip/readme.md) を強制的に使用する場合:

```cmd
set FORCE_POWERSHELL_ZIP=1
build-sln.bat x64 Release
```

### Pull RequestではCIビルドをスキップしない

`main` は required checks で保護されています。ドキュメントのみの Pull Request でも必要な Workflow が起動して成功結果を報告するため、コミットメッセージに `[ci skip]` または `[skip ci]` を含めないでください。Workflow 自体が起動しないと required check が未報告のままになり、Pull Request をマージできません。

## MinGWビルド (実験的)

**警告:** 生成されるバイナリは正しく動作しません。

### MinGWでのビルド方法

[MinGW w64のインストール](#mingw-w64のインストール) を完了後、以下の方法でビルドできます。

MINGW64コンソールで以下を実行。
```bash
cmake -S . -B build/MinGW -DCMAKE_BUILD_TYPE=Debug -DBUILD_PLATFORM=MinGW
cmake --build build/MinGW
ctest --test-dir build/MinGW --output-on-failure
```

または、コマンドプロンプトで以下を実行。
```cmd
build-gnu.bat MinGW Debug
build-gnu.bat MinGW Release
```

## SENP native Viewの描画検証

`build-sln.bat x64 Debug`でtest targetを含めてbuildした後、次を実行する。

```powershell
pwsh -NoProfile -File tools/verify-senp-view-rendering.ps1 -Repetitions 2 -OutputDirectory "$env:USERPROFILE/tmp/senp-view-rendering"
```

専用の可視fixtureを一時表示するため、他のUI操作と同時に実行しない。
3テーマ・96/144/192 DPIでcollapse、resize、View/container移動を往復し、
`evidence.json`とscreen/PrintWindow/diff画像、検証processの終了証跡を保存する。
`-Repetitions 2`は144試行。stock EDIT bodyは状態保持のfixtureで、GitHub拡張の画面ではない。
`-ProbeSet TreeViews`を加えると実TreeView bodyのexpand/resize/scroll/refreshを同じ144試行で検証する。
各操作の前後でnative rowのtext/state、first visibleとgeometryを観測し、取得結果を模したfixtureで
表示・更新経路を検査する。GitHubのlive data接続を検査するものではない。
High Contrastはsystem colorから解決したpaletteを注入し、OS設定自体は変更しない。
PrintWindowの子control描画欠落は同一配置の追加取得を最大2回記録し、
元の実画面が全面再描画および追加取得で変化せず、独立したnoise floorを確認できた場合のみ区別する。
失敗画像を残し、閾値を緩めて合格にしない。通常のtest起動ではこのprobeは無効。

## 参考情報

### Chocolatey関連

#### Chocolateyのインストール

1. PowerShell管理者コンソールを開く:
   - Windowsタスクバーの検索窓に `powershell` と入力
   - `Windows PowerShell` を右クリックして「管理者として実行」

2. 以下のコマンドを実行:
   ```powershell
   Set-ExecutionPolicy Bypass -Scope Process -Force; [System.Net.ServicePointManager]::SecurityProtocol = [System.Net.ServicePointManager]::SecurityProtocol -bor 3072; iex ((New-Object System.Net.WebClient).DownloadString('https://chocolatey.org/install.ps1'))
   ```

3. インストール確認:
   ```powershell
   choco
   ```

詳細: [Chocolatey公式サイト](https://chocolatey.org/install)

### Msys2関連

#### Msys2のインストール

[Chocolatey](#chocolateyのインストール) をインストール後、PowerShell管理者コンソールで実行:

```powershell
choco install msys2 --params "/InstallDir:C:\msys64"
```

#### Msys2コンソールを開く方法

`C:\msys64\msys2.exe` を実行します。

### MinGW w64関連

#### MinGW w64のインストール

1. [Chocolatey](#chocolateyのインストール) をインストール
2. [Msys2](#msys2のインストール) をインストール
3. [Msys2コンソール](#msys2コンソールを開く方法) を開く
4. pacmanパッケージを最新化:
   ```bash
   pacman -Syuu
   ```
5. MinGW-w64をインストール:
   ```bash
   pacman -S --noconfirm mingw-w64-x86_64-gcc mingw-w64-x86_64-cmake mingw-w64-x86_64-make mingw-w64-x86_64-7zip
   ```

<!-- リンク定義 -->
[Visual Studio 以前のバージョン]: https://visualstudio.microsoft.com/ja/vs/older-downloads/ "Visual Studio 以前のバージョン"
[Visual Studio 最新版]: https://visualstudio.microsoft.com/ja/downloads/ "Visual Studio 最新版"
