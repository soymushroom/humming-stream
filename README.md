# Humming Stream

Windows上でKontakt / HummingbirdをVST3としてホストし、永続化した楽譜をMCPまたはローカルWebSocket APIから操作する実験的なアプリケーションです。ホストはPCMをWebSocketで配信でき、独立した`web-audio`レシーバーがAudioWorkletで再生します。レシーバーは現在Score UIには統合されていません。仮想MIDIケーブルや仮想オーディオドライバーは使いません。

> 公開`hummingbird.yaml`の単音はHummingbirdのNormal Keyラベル`E3–C7`を入力キーとして扱います。ラベルは実音高の保証ではありません。コードmapと単音のストラム奏法は未公開です。過去の科学的音高`E2`の測定記録は現行profileの全音域の検証ではありません。

設計の正本は[初期計画](docs/initial-plan.md)、音高などの用語は[GLOSSARY](GLOSSARY.md)です。下位READMEには実装途中の履歴もあるため、現行の起動・PCM配信については本書と実装を参照してください。

## 必要なもの

- Windows 10 / 11、Git、CMake 3.24以降、C++20をビルドできるMSVCとWindows SDK。IDE自体は不要ですが、Windows SDKだけでは不足します。計画の第一候補はVS 2026 Build Toolsで、依存ライブラリが未対応ならVS 2022 Build Toolsを使います。以下のコマンドはVS 2022用です。
- 正規にインストールし、利用可能にしたKontakt 8のVST3とHummingbird。プラグイン、音源、サンプルはこのリポジトリには含まれません。
- Web UIにはNode.js / npmと固定版Vite+ CLI。導入手順は[Web UI README](web-ui/README.md)を参照してください。固定済みVite / ReactプラグインのNode要件は`^20.19.0 || >=22.12.0`です。例えばNode.js 24を使用できます。
- PCMの手動確認にはAudioWorkletに対応するブラウザーと48 kHzのAudioContext。後述の静的配信例だけはPython 3も使います。

## ビルド

VS 2022のC++ビルド環境とCMakeを利用できるPowerShellで、リポジトリのルートから実行します。Web UIとVSTホストReleaseを一括ビルドします。

```powershell
vp install --frozen-lockfile
vp run build
```

生成先は `web-ui\dist` と `build-vp\Release\humming_vst_host.exe` です。score-onlyサーバーは含みません。以下の個別ビルドは引き続き利用でき、後述の起動例もこちらの `build` を使います。

```powershell
cmake -S .\vst-host-server -B .\build -G "Visual Studio 17 2022" -A x64
cmake --build .\build --config Release --target humming_vst_host humming_stream_server --parallel 1
```

初回configureはJUCE、IXWebSocket、yaml-cpp、SQLiteを取得するため通信が必要です。依存は[CMakeLists.txt](vst-host-server/CMakeLists.txt)に固定されています。別のgeneratorや構成のキャッシュを使い回さず、専用のbuildディレクトリを使ってください。Debugの場合は`--config Debug`と実行ファイルの`Debug`ディレクトリを対応させます。

| 実行ファイル | 用途 |
| --- | --- |
| `build\Release\humming_vst_host.exe` | 実VST3の処理、楽譜再生、プラグイン状態保存、API / PCM配信 |
| `build\Release\humming_stream_server.exe` | 楽譜保存・編集API / MCPのみ。VST、再生エンジン、PCMはありません |

ビルドはアプリケーションの起動や実機での発音確認ではありません。全CTestの実行にはGUI・実プロセスを起動する試験も含まれるため、共有環境で無条件に実行しないでください。

## UIとヘッドレスホストの一括起動

依存導入とReleaseビルドを済ませてから、リポジトリルートで実行します。serveはビルドや依存導入を行いません。

```powershell
vp install --frozen-lockfile
vp run build
vp run serve
```

既定では `projects\default` に譜面DBとホスト状態を保存します。この領域はGit管理外で、次回もそのまま再利用されます。別のproject、Kontakt VST3、またはprofileは指定できます。相対パスはリポジトリルート基準です。

```powershell
vp run serve -- --project projects\demo --plugin "D:\Plugins\Kontakt 8.vst3" --profile vst-host-server\instruments\hummingbird.yaml
```

serveはUIとヘッドレスVSTホストだけを起動し、KontaktのGUI設定は行いません。ライフサイクルは「事前確認→UI起動→ホスト起動→実行→停止確認→ホスト保存・終了→UI終了」です。`Ctrl+C`の確認をキャンセルすると実行状態に戻ります。終了するにはブラウザーUIでStopを実行し、Playback stateがStoppedになったことを確認してから承認してください。ホストは終了時にも既存の保存条件を再確認します。保存失敗や終了を確認できないタイムアウトは非成功です。停止要求後120秒以内に終了を確認できない場合も、状態取得中の可能性があるためホストを強制終了せず、終了するまでserveを稼働させます（vpはスクリプト終了時に子孫プロセスを終了させることがあります）。制御パイプEOFにも安全なホスト終了経路を要求します。起動失敗時と終了時に停止するのは、このserveコマンドが起動したプロセスだけです。同じprojectはホストの既存排他ロックにより同時に所有できません。

初回Kontakt GUI設定、個別の `--gui` / `--serve` 起動、およびMCPクライアントによるホスト起動は従来どおり別手順です。MCPホストとserveを同じprojectに重ねて起動しないでください。初回GUI設定と保存条件は[独立したproject領域](#独立したproject領域を作る)を参照してください。

## 独立したproject領域を作る

**実行時の作業ディレクトリがproject領域です。** ホストはここに`score_stream.db`、`score_archive`、`hummingbird_state.bin`と保存・復旧関連ファイルを置きます。`--db`や`--state`で保存先を指定するCLIはありません。

既存DBや状態ファイルを使い回さず、まず新しい領域を作ります。次の例はリポジトリのルートから実行し、隣に一意なprojectを作ります。

```powershell
$repo = (Resolve-Path .).Path
$hostExe = Join-Path $repo 'build\Release\humming_vst_host.exe'
$profile = Join-Path $repo 'vst-host-server\instruments\hummingbird.yaml'
$project = Join-Path (Split-Path $repo -Parent) ('humming-project-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $project | Out-Null
Set-Location -LiteralPath $project
```

実行ファイルとprofileのパスは移動前に絶対パスにしています。profileの既定値は**作業ディレクトリからの相対パス**なので、独立projectでは必ず`--profile`を指定します。既定のプラグインは`C:\Program Files\Common Files\VST3\Kontakt 8.vst3`です。別の場所なら`--plugin`に対象VST3の絶対パスを指定します。ディレクトリの自動スキャンはしません。

同じprojectを複数プロセスで開かず、APIポートも所有するものだけを使います。元の音源・`.nki`・パッチを上書きしないでください。既存データの検証が必要なら、所有者が正常終了させた後のproject全体を専用領域にコピーします。稼働中DBの本体だけをコピーしたり、WAL / SHM・アーカイブを捨てたりしません。復旧マーカーを削除して起動を強行することもしません。

この分離はホストのDB・状態ファイルの分離です。Kontakt自身の設定、キャッシュ、ライセンス情報まで隔離するものではありません。

## 初回GUI設定と安全な保存

以下は**実プラグインを起動する操作**です。作業者が起動可能な時間帯・領域でのみ行ってください。前節の変数とprojectを使います。

```powershell
& $hostExe --gui --serve --profile $profile
```

1. KontaktのGUIから、所有するHummingbirdの対象`.nki`を手動で選択し、サンプルの読込完了を待ちます。NKIの自動探索・自動選択はありません。Kontakt側で元パッチを上書き保存しないでください。
2. 必要な編集・手動試聴を終え、鍵盤・ペダルを離してから、**ホスト上部の`Stop`**を押します。Kontakt内の停止操作やブラウザーのPCM切断だけでは代替できません。
3. ホストの`Ready to save (rechecked on save)`表示を待ちます。明示stopの処理完了と、その後のプラグイン全出力チャンネルの有限値・厳密なゼロが94ブロック連続で必要です。48 kHz / 512 samplesでは約1秒分ですが、単に1秒待つことや耳で無音を判断することとは異なります。
4. 設定を触らずウィンドウを閉じます。ホストが状態を保存して正常終了したことと、project内の`hummingbird_state.bin`を確認します。保存中はプラグインを操作しません。保存失敗や復旧要求を成功扱いして次へ進まないでください。

起動直後や末尾到達の`WaitingForData`、`Paused`、ブラウザーで無音、という条件だけでは保存できません。保存時にも停止・無音条件を再確認します。音が出続けてreadyにならない場合は、条件を緩めたり元データを消したりせず、状態を調査してください。

保存ファイルの形式検査は行いますが、Kontaktが意味的に同じ音色・設定を復元したことまでは、JUCEの復元APIの戻り値だけでは確認できません。後述の再演・PCM測定が別途必要です。

**履歴上の限定測定**はKontakt 8 Player 8.14.1 / Hummingbird 1.26の`Hummingbird_stereo`保存状態を対象とし、channel 1、velocity 100、no-legato選択40、100ms間隔、CC24 = 0、CC54 = 127を使用しました。これは旧科学的音高`E2`の一キー測定と保存・復元試験であり、現在公開するNormal Keyラベルの全域、別の保存状態、または音高保証を意味しません。条件・結果・限界は[当時の検証記録](docs/verification/issue-8-score-save-cycle.md)に保全しています。現在のprofileと実機状態が一致することはホストが検出しないため、実機利用時の確認は専用コピー上で行い、元データやパッチを上書きしないでください。

## 通常のヘッドレス起動

同じprojectで、GUIを指定せずに起動します。新しいPowerShellでは`$repo`・`$hostExe`・`$profile`・`$project`を実際の保存先から設定し直してください。

```powershell
Set-Location -LiteralPath $project
& $hostExe --serve --profile $profile
```

GUIは既定では開きません。保存済み状態があれば検査・復旧チェック後に読み込み、48 kHz / 512 samplesでプラグイン処理を開始します。ホスト自身はOSのオーディオ / MIDIデバイスを開かず、API有効時にブラウザー用PCMを配信します。

再生状態は起動時`WaitingForData`で、**保存済み譜面の自動再演はしません**。保存済み小節はIDと拍位置を指定して`startPlayback`します。待機中の新規追記は自動で追加範囲の再生を開始するため、追記直後に重ねてstartを送らないでください。

CLIのAPI有効化には注意が必要です。**完全に引数なしの起動だけはAPIが既定で有効**ですが、`--profile`や`--gui`などを付ける場合は`--serve`または`--mcp`を明示します。`--port N`はそれらとの併用で、既定は8765です。

## MCPとWebSocket API

### MCPクライアントから使う

stdio型MCPクライアントに次を設定します。設定ファイルの形式はクライアントによって異なります。

| 設定 | 値 |
| --- | --- |
| 実行ファイル | ビルドした`humming_vst_host.exe`の絶対パス |
| 引数 | `--mcp --profile <profileの絶対パス>`。必要なら`--plugin`と`--port`も指定 |
| 作業ディレクトリ | 専用projectの絶対パス。指定できないクライアントでは起動ラッパー側で固定 |
| 入出力 | stdin / stdoutをパイプで保持。stdoutにラッパーのログを混ぜない |

`--mcp`はWebSocket APIも同時に有効にします。既に`--serve`で起動したホストへ接続するproxyではありません。**同じprojectで別のMCPホストを追加起動しないでください。** MCPを使う場合はそのプロセスを単一のホストとし、UIは同じホストのWebSocketへ接続します。

実装は改行区切りJSON-RPC 2.0で、`initialize`のprotocolVersionは`2024-11-05`です。`tools/list`で利用可能な引数schemaを確認します。例えば`tools/call`の`getPlaybackStatus`には`arguments: {}`、`applyScoreBatch`にはWebSocket版から`type`を除いた引数を渡します。プラグイン保存tool名は`savePluginState`です。

GUIなしのMCPホストはstdin EOFで受理済み保存の完了を待って終了する経路を持ちますが、**EOFは新規保存を開始する操作ではありません**。切断前にstopと保存成功を確認してください。MCPクライアントによる強制終了を正常保存と見なさないでください。

### WebSocket API

接続先は`ws://127.0.0.1:8765`です。HTTP REST APIではありません。ブラウザーのOriginは`http(s)://localhost[:port]`または`http(s)://127.0.0.1[:port]`が対象で、`file://`や外部サイトから利用するものではありません。認証付きの公開サービスでもないため、LAN公開やポート転送はしません。

各要求は1つのJSONテキストメッセージです。同一接続では**応答を受けてから次を送る**方式にします。まず`getPlaybackStatus`と`getNotationCapabilities`を取得し、現在のrevisionと対応記譜を確認してください。

```json
{"type":"getPlaybackStatus"}
```

```json
{"type":"getNotationCapabilities"}
```

空の新規DBに、発音しない`4/4`の空小節を追記する例です。`expectedRevision: 0`は未編集DB用で、実際には直前に取得したrevisionを使います。

```json
{
  "type": "applyScoreBatch",
  "expectedRevision": 0,
  "operations": [
    {"op": "appendMeasures", "measures": [{"timeSignature": "4/4", "notes": []}]}
  ]
}
```

この追記も待機中なら自動開始の対象です。保存済み小節の一覧は`{"type":"listMeasures","limit":100}`で取得し、返された小節IDと`beatOffset: "0/1"`などの位置で明示startします。IDはクライアントが追加要求に割り当てるものではありません。

編集には完成形の小節を送ります。まず`stopPlayback`を送り、新しい`getPlaybackStatus`で停止状態とrevisionを取得します。次は**前節で作成した空小節だけ**を`3/4`へ置換する例です。`firstMeasureId`は`listMeasures`で取得したIDへ、`expectedRevision`は取得した整数へ置き換えてください（前節の追記だけなら1）。`replacementMeasures`は差分ではなく全ノートを含む完成形であり、実データへ空配列の例をそのまま送るとノートを消すので使用しません。

```json
{
  "type": "applyScoreBatch",
  "expectedRevision": 1,
  "operations": [
    {
      "op": "replaceMeasureRange",
      "firstMeasureId": "<listMeasuresで取得した空小節のID>",
      "measureCount": 1,
      "replacementMeasures": [{"timeSignature": "3/4", "notes": []}]
    }
  ]
}
```

取得は`{"type":"getMeasure","measureId":"<実際の小節ID>"}`です。置換後も同じIDで内容を確認します。古いrevisionの拒否後は譜面とstatusを再取得し、新しい要求を作ります。MCPでも`applyScoreBatch`へ`type`以外の同じ引数を渡します。

保存済み譜面の明示開始例です。`measureId`は取得した実際のIDに置き換えます。初回追記の自動開始と重ねて送らないでください。

```json
{"type":"startPlayback","position":{"measureId":"<listMeasuresで取得した小節ID>","beatOffset":"0/1"}}
```

```json
{"type":"stopPlayback"}
```

```json
{"type":"saveState"}
```

最後の2要求も順番に送り、stop後の新鮮なstatusと保存の応答を確認します。WebSocketの保存名は`saveState`、MCPでは`savePluginState`です。

譜面のノートは`kind`・`notation`・`articulation`と分数文字列の`beatOffset`・`duration`を持ちます。拍の単位は四分音符なので、120 BPMで`duration: "2/1"`は1秒です。楽譜にMIDI番号や`requestId`を埋め込まず、譜面・テンポ変更の古い書込みは`expectedRevision`で拒否します。完全な操作・テンポ仕様は[計画のコマンド契約](docs/initial-plan.md#コマンド契約)を参照してください。

VSTホスト・新規DBのcapabilitiesに`E3`と`normal`が現れることを確認した後、専用の新しい小節の`notes`配列へ入れる発音確認用ノートは次です。前述の空小節を実データと取り違えず、現在のrevisionで追記します。score-only serverの既定capabilitiesとは区別してください。

```json
{"kind":"singleNote","notation":"E3","articulation":"normal","beatOffset":"0/1","duration":"2/1"}
```

`E3`は入力キーのラベルであり、取得PCMの周波数やオクターブを指定・保証しません。

要求成功は非同期の計画反映や発音成功を保証しません。`getPlaybackStatus.lastError`を確認し、非nullなら原因を調査します。明示stopと新しいstatusによるエラー解除確認前にstart / resume / skipを繰り返さないでください。通信timeoutは「操作が失敗した」とは限らず、結果不明です。接続を破棄し、再接続後に譜面・テンポ・statusを取得してから判断し、変更要求を無条件に再送しません。

| 保存時のエラー | 扱い |
| --- | --- |
| `PluginStateNotStopped` | Waiting / Pausedを含め、明示stopの条件を満たしていません |
| `PluginStateNotSilent` | stop後の全出力無音条件をまだ満たしていません |
| `PluginStateBusy` | 別の保存が処理中です。並行要求を積みません |
| `PluginStateTimeout` | 保存結果は不確定です。進行中処理と保存先を確認し、盲目的に再送しません |
| `PluginStateRecoveryRequired` | 関連ファイルを保全して復旧を調査します。マーカー削除で回避しません |

応答を受け取った`PluginStateNotSilent`は未保存の明示的拒否です。無音条件を満たしてから新たに保存要求を出せますが、通信timeoutによる結果不明とは区別してください。

`humming_stream_server.exe`単体もWebSocketと`--mcp`を提供しますが、VSTホストとは別のDB所有プロセスです。再生は`PlaybackUnavailable`、プラグイン保存は`PluginStateUnavailable`となり、稼働中VSTホストを遠隔操作する中継にはなりません。

## Web UI

別のPowerShellをリポジトリのルートで開きます。ホストは前節までの専用projectから起動したものを使います。

```powershell
vp install --frozen-lockfile
Set-Location .\web-ui
vp run check
vp run build
vp run dev
```

Viteが表示するURL（既定`http://127.0.0.1:5173`）をブラウザーで開きます。設定は`strictPort: true`なので、使用中なら別ポートへ自動移動せず失敗します。接続先APIの既定は`ws://127.0.0.1:8765`です。ホスト側ポートを変える場合は、アプリ読込前の`window.__SCORE_WS_URL__`設定が必要です。

UIは小節表示と再生・pause・resume・stop・skip・テンポ操作を行います。**譜面編集、直接MIDI送信、PCM再生は行いません。** UIを開いただけでは音は出ません。再接続時は譜面・テンポ・statusの再取得後に操作が有効になります。再生エンジンのないscore-only serverへの接続時には再生操作を無効にします。

## 独立PCMクライアント

`web-audio`はUIから独立したES moduleです。`npm run dev`や`npm run build`はありません。最小の手動確認では、別のPowerShellで`web-audio`だけをlocalhostに静的配信できます。`$repo`は実際のリポジトリの絶対パスに設定します。

```powershell
python -m http.server 8000 --bind 127.0.0.1 --directory "$repo\web-audio"
```

`http://127.0.0.1:8000/`を開き、そのページの開発者コンソールで次を実行すると接続・切断ボタンを追加できます。これは手動確認用で、完成した音声UIではありません。実際の`start()`は**表示したボタンを人がクリック**して呼び出します。

```js
const { PcmClient } = await import("./src/pcm-client.js");
const pcm = new PcmClient({ onState: (state) => console.log(state) });
for (const [label, run] of [
  ["PCM接続", () => pcm.start()],
  ["PCM切断", () => pcm.stop()]
]) {
  const button = document.createElement("button");
  button.textContent = label;
  button.onclick = () => { void run().catch(console.error); };
  document.body.append(button);
}
```

ホストの既定ポート以外を使う場合はconstructorの`url`で指定します。同時PCM購読は1接続だけです。UIの制御接続とは分け、他のPCM購読者がいない状態で接続してください。

音声は48 kHz / stereoで、AudioContextが48 kHzでなければ拒否します。`playing`通知は購読ackを意味し、最初の音声到達・正しい音高・実スピーカーの成功を保証しません。PCM切断はAudioContextと購読を閉じるだけで、**ホストの楽譜を停止しません**。

既知のPCM欠落は無音で埋め、unknown-data underrunは回数制限付きで再購読しますが、連続無欠落再生の保証ではありません。再接続で古い音声を再演せず、新しい位置から始めます。停止・安全保存の判定はブラウザーの聴感ではなくホストが行います。詳細は[PCM契約](docs/pcm-stream-contract.md)と[クライアント説明](web-audio/README.md)を参照してください。

## 新規DB・旧データの扱い

明示的な単音mapと旧DB保護は#38で導入されています。新旧のDBを混同しないでください。

新規DBの作成時だけ、Normal Keyラベル規約`hummingbird-key-label-v1`を内部DBに永続識別します。科学的音高・識別なし・未知規約の既存DBは読取りを維持しますが、単音の新規書込み・現在mapでの単音再生を拒否し、capabilitiesからも単音を除外します。元ノートとrevisionを保全し、自動変換・移行API・小節別の規約併存は追加しません。

**Normal Keyラベルの単音譜面は、別の新規project / 新規DBを作成してください。** 空小節だけの旧DBも自動的に新規規約へ移行されません。旧DBの削除・識別の手動追記・ノートのオクターブ補正で回避しないでください。

`schemaVersion: 2`の`singleNoteMappings`は、Normal Keyラベルと入力キーを明示的に対応させます。表記は完全一致で、異名同音や隣接音を推測しません。旧単音譜面を無言で新しい意味に読み替えてはいけません。

公開profileは`E3` / `normal`→64から`C7`→108までのラベルを明示します。コードmapは空です。異名同音やUser Chordを利用者が推測で追加する手順は設けません。

## 確認済みの範囲と再検証責任

手順の照合は複数の独立runに分けています。空Kontaktからproduction `--gui`でNKIを手動選択し、後続操作まで同じrunで通す手順は未再実施です。既存の検証状態を保全・再利用し、production GUIではその新規コピーのstop / 94zero / close保存を、ヘッドレスでは復元再演を確認しました。README由来MCPの追記・同ID置換・stale拒否は新規score-only DB、実Kontaktの発音・保存はproduction APIで確認しており、これらを一続きの初回セットアップ成功とは扱いません。

[合成VSTの同一ホスト統合確認](docs/verification/synthetic-ui-vertical.md)では、main `2b61860`と同一のバックエンド・UI・PCMソースで、12小節の追記とノート表示、UIのpause / skip / stop / 再生 / 再接続、同一IDでの小節置換、実PcmClient / AudioWorkletの非ゼロ出力、停止後の無音と状態保存、正常終了0を確認しました。未対応単音は`InvalidScore`と詳細理由で拒否され、revisionは不変でした。既存の全55試験もDebug / Releaseとも通過しています。これは合成fixtureであり、Kontaktの音高・コード・混在演奏の証明ではありません。

[#38側の限定実機記録](https://github.com/soymushroom/humming-stream/blob/c66bf731625bd5d6869cee51ae0dcb7e8db69cf5/docs/verification/issue-8-score-save-cycle.md)では、production Releaseホスト、専用状態コピー、私的な単一E2 map、新規DBを使用し、初回追記発音、NoteOff、明示stop後の94ゼロブロック保存、終了、状態復元後の明示再演・再保存を確認しています。2回のホスト終了コードは0、元状態hashは不変、取得PCMのE2は宣言した±15 cent以内でした。単音map単位のDebug / Release各16試験と、統合側各11試験も同記録に区別されています。

追加の担当者報告（証跡ID `kontakt-browser-09R3Vf`）では、実Kontaktからmainと同一のPcmClient / AudioWorkletへ接続し、実ChromeのStartクリックで開始しました。私的なE2 / normal、新規DB・状態コピー限定で、463 packet / 231424出力framesを記録し、非ゼロ出力と送受・出力の同一peakを確認しています。この成功runではgap / invalid / drop / underrun / recoveryがすべて0、stop後のコピー保存とホスト終了は成功し、元hashは不変でした。ただしChromeは`--mute-audio`で、OS機器設定は変更せず、**物理スピーカーでの聴取は未実施**です。

初回GUIの確認では、Kontakt子editorの遅れた拡大にホスト外枠が追従せず、client高さ89pxに対しeditor679pxとなる表示切れを発見しました。[PR #39](https://github.com/soymushroom/humming-stream/pull/39)は子boundsの変更へ追従する修正で、production-hostの遅延拡大・縮小回帰を含むGUI / 起動6試験がDebug / Releaseとも通過しています。修正版の実Kontakt freshコピー（`kontakt-gui-inspect-0sSgfZ`）もclient743px = editor679px + 安全panel64pxとなり、明示stop後のGUI close保存・終了0と元hash不変を確認しました。#39を含まない旧版では、このGUI手順の表示に支障があります。

別の読取り試行でMaster Tune `440.00 Hz`とInstrument Tune `0.00`を写真確認しました。別MIDI transpose画面は未確認で、「移調なし」「全設定確認済み」とは断定しません。この試行はその後の歯車操作後にhelperの通常閉鎖が失敗し、自分の状態コピーhostだけを終了したため、正常終了の証拠から除外しています。前段のfreshコピーの正常終了とは別の試行です。

[後続のproduction比較](docs/verification/issue-3-production-comparison.md)は、最初のコードで不足したhost pre-rollを[PR #41](https://github.com/soymushroom/humming-stream/pull/41)で修正した後、同じ状態・同じプロセスでC/Gストラム、候補C3、E2、User Chord1/2を観測しています。E2は左右・2窓とも許容差内でしたが、C3候補には+18.13 centがあり不採用。GUI名と有音フレット配置を対応付けても任意ルート変更方式は未確定で、**整合確認に至らず混在は対象外**です。比較の実施を混在成功とは扱いません。

**上記の実音測定は旧profileのE2一鍵・同一保存構成に限ります。** 現行profileの全音域、別キー、コード・単音の混在、別奏法、別パッチの成功を示しません。先行ブラウザー試行では2回の復旧があり、接続境界と古い出力の扱いにあった計測ハーネスの誤りも修正されています。上記成功runのゼロ値を、常に復旧も欠落もない保証に一般化しません。GUIウィンドウが開くこと、形式的に状態復元できること、UIの模擬試験が通ることも、実音検証の代わりにはなりません。

パッチ・調律・移調・キー・奏法・保存状態を変えた運用者は、専用コピーで再検証します。候補音を孤立させたPCM測定、倍音との区別、NoteOff後の無音、stop / 保存 / 再起動後の再演を区別して記録し、ブラウザー出力と実スピーカーも別項目として確認してください。ホストがプラグインfingerprintや音色設定を自動的に保証するものではありません。

開発用の`web-ui`の`npm test`はheadless Chromeを起動します。`web-audio`の`npm test`はNode試験で、`node .\browser-test\run.js`は別のChrome / OfflineAudioContext試験です。これらの模擬音源・オフライン試験だけではKontaktや実出力デバイスの成功になりません。実機・GUI・ブラウザー試験は所有者と実行範囲を合意してから行います。
