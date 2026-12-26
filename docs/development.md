# 開発・検証手順

この文書は開発者・運用者向けです。利用者向けの概要は[README](../README.md)、現行要件は[requirements](requirements.md)、APIの全契約は[Score Stream契約](score-stream-contract.md)を参照してください。

## 開発環境

- Windows 10/11、Git、CMake 3.24以降、C++20対応のMSVCとWindows SDKが必要です。Visual Studio IDEは不要です。CIはVisual Studio 2022 generatorを使います。依存ライブラリに応じて利用可能なBuild Toolsを選びます。
- Kontakt 8とProminy Hummingbirdは利用者が正規に用意します。既定VST3パスは `C:\Program Files\Common Files\VST3\Kontakt 8.vst3` です。
- Web UIはルートのpnpm workspaceと `pnpm-lock.yaml` で依存を固定します。Node.js 24.15.0（`.node-version`）、pnpm 10.32.1（`package.json`）、Vite+ 1.9.0（`web-ui/.vite-plus-version` とプロジェクト依存）を開発・CIで揃えます。CLIの導入手順は[Web UI README](../web-ui/README.md)を参照してください。
- `web-audio` は独立したES moduleです。`npm test` でNodeテストを実行でき、ブラウザー統合テストはREADME記載のコマンドで別途実行します。

## 一括build

VS 2022のC++ツール、Windows SDK、CMakeがPATHから利用できる状態で、リポジトリルートから実行します。

```powershell
vp install --frozen-lockfile
vp run build
```

`vp install` も通常のロック済み導入に使えます。CIではlockfileのずれを拒否するため `--frozen-lockfile` を指定します。ビルドは `web-ui/dist` と `build-vp/Release/humming_vst_host.exe` を生成し、score-onlyサーバーは含みません。初回CMake configureにはネットワーク接続が必要です。`build-vp` は専用キャッシュであり、既存の `build` やprojectデータは削除しません。

## Lintとフォーマット

ルートで固定依存を導入後、次を実行します。検査はファイルを変更せず、問題があれば失敗します。

```powershell
vp run lint
vp run format:check
```

自動修正は明示的に `vp run lint:fix`、整形は `vp run format` で実行します。対象はルートのJavaScript・TypeScript・JSON設定と `pnpm-workspace.yaml`、`scripts` と `web-ui` のJavaScript・TypeScript・JSON、`vst-host-server/schemas` の共有JSON Schema、およびComposer作例のJSON譜面です。C++、Markdown、生成物、依存物、および独立した `web-audio` は対象外です。CIも同じ読み取り専用の検査を実行します。

## Backendの個別buildとtest

`humming_stream_server.exe` はscore-onlyサーバーです。VST、再生エンジン、PCMはありません。VSTホストとは別のDB所有プロセスであり、実行中のホストへの中継ではありません。起動例とAPI上の制約は[backend README](../vst-host-server/README.md)を参照してください。

リポジトリルートのPowerShellで実行します。

```powershell
cmake -S .\vst-host-server -B .\build -G "Visual Studio 17 2022" -A x64
cmake --build .\build --config Release --target humming_vst_host humming_stream_server --parallel 1
ctest --test-dir .\build -C Release --output-on-failure --no-tests=error
```

Debug構成では `--config Debug` と `ctest -C Debug` を使います。CIはDebug/ReleaseのbuildとCTestを実行します。初回configureはFetchContent依存を取得するためネットワーク接続が必要です。異なるgeneratorや構成のCMake cacheを使い回さないでください。

CTestにはGUIや実プロセスを起動する試験が含まれます。共有環境や実機を使う検証は、所有者・実行範囲を確認してから行います。ビルド成功はKontaktの起動、発音、実音高、スピーカー出力を証明しません。

状態保存の自動テストでは、Stopped以外の拒否、停止receiptとノート終了処理の完了前の保存拒否、非ゼロ出力でも停止後に保存できること、取得/書込み中の再生・MIDI・状態変更の競合、遅延中のPCM位置、置換失敗後の旧状態保全、回復記録を確認します。制御終了が停止完了を待って保存すること、停止/保存の失敗時に旧状態ファイルを保持すること、1176/1177相当の残存ファイル、回復不能・確認不能時のファイル保持、未解決状態からの安全な起動拒否、GUI終了失敗・再試行も障害注入で検証します。実Kontaktの状態や発音は合成テストで確認済みと扱いません。

## Web UIの現在のコマンド

ルートで上記の依存導入を行い、`web-ui` ディレクトリで固定版Vite+ CLI経由でscriptsを実行します。

```powershell
Set-Location .\web-ui
vp run check
vp run build
vp run test
vp run dev
```

dev serverの既定URLは `http://127.0.0.1:5173`、APIの既定URLは `ws://127.0.0.1:8765` です。UIは編集、直接MIDI、PCM再生を行いません。UIを開いただけでは音は出ません。

## UIとヘッドレスホストの一括serve

Releaseホストが `build-vp\Release\humming_vst_host.exe` にあり、ルート依存が導入済みであることを確認してから、リポジトリルートで `vp run serve` を実行します。Releaseがない場合はserveが理由を表示して終了します。serveは暗黙のビルドや依存導入をしません。

```powershell
vp run serve
vp run serve -- --project projects\demo --plugin "D:\Plugins\Kontakt 8.vst3" --profile vst-host-server\instruments\hummingbird.yaml
vp run serve -- --mcp-port 9876
vp run test:serve
vp run test:http-mcp
vp run test:toolchain
```

既定project `projects\default` はGit管理外で、DB・状態ファイルを保持します。明示projectはリポジトリ外、または無視対象の `projects\` 以下に置きます。相対パスはリポジトリルート基準です。serveはHTTP MCPポート8766の使用可否を先に調べ、UI、ヘッドレスホスト、HTTP MCPの順に起動します。HTTP MCPはWebSocketホストへの接続とHTTP listenが完了してから準備完了を通知し、その前にserveはreadyを表示しません。UIは連続したHTTP応答でreadinessを確認します。別ポートには `--mcp-port` を指定します。起動失敗や予期しないサービス終了はserve全体の失敗となり、自分が起動したプロセスだけを後片付けします。readiness前のrollbackはホストに再生停止・pending状態処理の完了を要求しますが、新しいプラグイン状態保存は開始しません。通常終了と実行中の障害では、ホストの安全な停止確認後だけ状態保存を試み、終了失敗やタイムアウトを成功扱いしません。状態保存の安全性は保証しません。停止要求後120秒以内にホスト終了を確認できない場合は失敗を報告し、他の所有プロセスを閉じた後も、進行中の捕捉を壊さないためホスト終了を待ちます。したがってホスト処理自体が完了しない場合、serveは終了しないことがあります。vpがスクリプト終了時に子孫を終了する場合があるためです。ホスト側の既存状態ファイル排他ロックがprojectの単独所有を守ります。MCPクライアント起動、初回Kontakt GUI設定、個別起動コマンドは変更しません。

serve経由のMCPクライアントはStreamable HTTPで `http://127.0.0.1:8766/mcp` に接続します。stdioの既存 `--mcp` はクライアント自身がホストを起動する別方式で、serveが所有するprojectを同時に開かないでください。HTTP MCPにトークン認証はありません。Hostはloopbackに限定し、Originなしを許可しつつ `localhost` / `127.0.0.1` のHTTP(S) OriginだけをCORS対象にします。同一PC上の他プロセスと許可されたローカルOriginのページは信頼境界内であり、これは認証ではありません。LAN公開・ポート転送は行わないでください。ホスト切断後は再接続しますが、送信済みで応答前に切れたコマンドは結果不明として自動再送しません。

状態遷移は事前確認→UI起動→ホスト起動→HTTP MCP起動→実行→停止確認→HTTP MCP停止→ホスト保存・終了→UI終了です。起動中に失敗した場合はrollback終了を使い、再生と進行中の状態処理を閉じるよう要求しますが、状態保存を新たに開始しません。停止を断ると実行状態に戻ります。通常の保存前はブラウザーUIでStopを実行し、Playback stateがStoppedになったことを確認してください。承認時はserveの制御入力が既存のホスト終了・保存経路を呼び出し、ホストが保存条件を再確認します。保存失敗・タイムアウト・非ゼロ終了はエラーであり、成功扱いしません。ホスト終了のタイムアウト時は状態取得の安全を優先して強制終了せず、serve終了時の制御パイプEOFもホストに同じ安全な終了経路を要求します。UIの停止確認もできない場合はserveを失敗扱いします。起動失敗時もserveが停止を要求するのは自身が起動したプロセスに限ります。

起動失敗や予期しない子プロセス終了の後片付けでは、所有UIの停止とホストの安全な終了待ちを並行して行います。ホストが状態を保存中でも不要なUIを残さず、rollback中は新しい保存を開始しません。標準出力・標準エラーの接続切断はログ出力を止めるだけで、保存中のホストを巻き込むserveのクラッシュを起こさないよう扱います。

リポジトリルートから `Set-Location .\web-audio; npm test` でNodeテストを実行します。AudioWorkletを使うブラウザー統合テストは[Web Audio README](../web-audio/README.md)の手順を参照してください。

## 分離したprojectの起動

ホストの作業ディレクトリがproject保存領域です。そこに `score_stream.db`、`score_archive`、`hummingbird_state.bin` と回復関連ファイルが置かれます。DBを複数プロセスから同時に開かず、作業ディレクトリ全体を無断で削除しません。NKI、音源、パッチを上書きしません。

リポジトリルートから、ビルド済みホストとprofileを絶対パスにし、別のprojectディレクトリで起動します。

```powershell
$repo = (Resolve-Path .).Path
$hostExe = Join-Path $repo 'build\Release\humming_vst_host.exe'
$profile = Join-Path $repo 'vst-host-server\instruments\hummingbird.yaml'
$project = Join-Path (Split-Path $repo -Parent) ('humming-project-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $project | Out-Null
Set-Location -LiteralPath $project
& $hostExe --gui --serve --profile $profile
```

profileの既定値は作業ディレクトリ相対なので、分離projectでは `--profile` を指定します。Kontaktの場所が既定と違うときだけ `--plugin` に正確なVST3パスを指定します。`--serve` はWebSocket APIを有効にし、`--mcp` はMCPとWebSocketの両方を有効にします。別のMCPホストを同じprojectに追加起動しません。

GUIで対象NKIを手動で選び、読込み完了後に操作します。状態保存前にホスト上のStopを実行し、Playback stateがStopped/Readyになったことを確認します。保存処理は停止receipt、ホスト管理ノートの終了、発音する未処理MIDIの消化を確認します。プラグイン出力の無音は条件ではなく、ブラウザーの無音もホストの停止状態を示しません。詳細な状態保存契約は[アーキテクチャ](architecture.md)を参照してください。

`--gui` ではKontaktエディターを開き、初回は利用者がNKIを読み込みます。GUIのStopでホストを停止し、Stopped/Ready表示を待ってから保存または終了を選びます。保存拒否・失敗時は理由を確認し、表示された条件を解消してから必要に応じて再試行します。無音だけでは拒否理由は解消されません。`PluginStateRecoveryRequired` の場合は再保存せず、エラーに示された対象・バックアップ・一時ファイル・回復記録を保全して手動復旧します。GUIを閉じる操作も同じ保存条件を通り、保存未完了時はウィンドウを維持します。

通常のヘッドレス起動は同じprojectから次のように行います。

```powershell
Set-Location -LiteralPath $project
& $hostExe --serve --profile $profile
```

起動時はWaitingForDataで、保存済み譜面を自動再演奏しません。明示的なScorePositionから再生します。末尾待機中の新規追記は自動再開するため、追記直後にstartを重ねません。

起動時に未解決のプラグイン状態回復記録がある場合は、保存状態の通常復元より先に確認し、初回起動扱いで上書きせず停止します。回復記録がなく状態ファイルがあればプラグイン状態を復元します。保存状態がない初回起動ではGUIを使ってNKIを手動で読み込んでください。

## PCM underrunの計測

`scripts/pcm-underrun-probe.mjs` は、projectのコピーを実Kontaktホストで起動し、再生中のPCMブロック到着をブラウザー受信側(4096フレームのprebuffer後に実時間で再生)と同じ基準で判定します。元のprojectは変更しません。`pnpm install` 済みのリポジトリルートで実行します。

```powershell
node scripts\pcm-underrun-probe.mjs build-vp\Release\humming_vst_host.exe projects\default build\probe\run1 25
```

再生期限に遅れたブロックまたは欠落があると終了コード1です。`summary.json` に生産レート、到着間隔、最大遅れ、`pcmStats` を、`arrivals.csv` にブロックごとの遅れを記録します。`PROBE_NO_PLAY=1` で再生なしの対照を、`PROBE_LAST_MEASURES=N` で末尾N小節からの再生を取れます。実機の負荷やスケジューラに依存するため、1回の結果で判断せず複数回実行してください。

## 手動検証と履歴

APIのMCP/WebSocket引数と例は[Score Stream契約](score-stream-contract.md)を参照してください。PCMクライアントの手動確認にはAudioWorklet対応ブラウザーが必要です。48 kHz以外のAudioContextは対象外です。PCM切断はホスト再生を停止しません。

`docs/verification/` は過去の実行記録です。そこに記録された科学的音高の測定値や成功結果は履歴であり、現在のNormal Keyラベル記法、公開範囲、音響保証を示しません。
