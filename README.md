# Humming Stream

Humming StreamはWindows上でKontakt 8とProminy Hummingbirdをホストし、MCPまたはローカルWebSocket APIから譜面を操作する実験的なアプリです。ブラウザーのScore UIで譜面を確認し、再生を操作できます。

## 必要な環境

- Windows 10または11、Git、Node.js 24.15.0とpnpm 10.32.1（またはこれらを管理するVite+）。バージョンは `.node-version` と `package.json` に固定しています。
- Visual Studio 2022 Build ToolsのC++ツール、Windows SDK、CMake 3.24以降。Visual Studio IDEは不要です。
- 正規にインストール済みのKontakt 8 VST3とProminy Hummingbird。音源は同梱していません。
- 固定版Vite+ CLI。インストール手順は[Score UIのREADME](web-ui/README.md)を参照してください。

## インストールとビルド

リポジトリのルートでPowerShellを開き、次を実行します。初回のCMake configureにはネットワーク接続が必要です。

```powershell
vp install --frozen-lockfile
vp run build
```

UIは `web-ui\dist`、Releaseホストは `build-vp\Release\humming_vst_host.exe` に生成されます。ビルドはKontaktの起動や発音の成功を保証しません。

## 初回のKontakt設定

`vp run serve` はヘッドレスで起動するため、新しいprojectごとに先にGUIで音源を読み込んで保存します。以下は `projects\default` の例です。別のprojectでは両方のパスを同じprojectに変更してください。以下のコマンドはリポジトリルートから実行します。

1. 初めて使うprojectを作ります。既に `projects\default` がある場合は作り直さず、その内容を確認してください。

   ```powershell
   New-Item -ItemType Directory -Path .\projects\default -ErrorAction Stop
   ```

2. 次のコマンドで同じprojectからGUIホストを起動します。既定のVST3は `C:\Program Files\Common Files\VST3\Kontakt 8.vst3` です。別の場所にある場合は `--plugin "D:\Plugins\Kontakt 8.vst3"` を追加します。

   ```powershell
   $repo = (Resolve-Path .).Path
   $hostExe = Join-Path $repo 'build-vp\Release\humming_vst_host.exe'
   $profile = Join-Path $repo 'vst-host-server\instruments\hummingbird.yaml'
   Set-Location -LiteralPath (Join-Path $repo 'projects\default')
   & $hostExe --gui --profile $profile
   ```

3. KontaktのGUIで所有するHummingbirdの対象 `.nki` を手動で開き、読み込み完了を待ちます。元の音源やパッチを上書きしないでください。
4. プラグインの操作を終え、ホスト上部の **Stop** を押します。`Ready to save (rechecked on save)` を待ち、設定を触らずにウィンドウを閉じます。
5. 保存とホストの正常終了を確認します。project内に `hummingbird_state.bin` が作成されます。保存中はプラグインを操作しないでください。

状態保存は、停止要求の処理済みreceipt、ホスト管理ノートの終了、発音する未処理MIDIの消化を確認してから受け付けます。プラグイン出力の無音は保存条件ではありません。ブラウザーや耳で無音でもホストのStopped/Readyを示すものではないため、表示を確認して保存してください。拒否・失敗時は理由を確認し、報告された条件を解消してから必要に応じて再試行します。`PluginStateRecoveryRequired` では再保存せず、対象、バックアップ、一時ファイル、回復記録を保全して手動復旧します。[保存と復旧の詳細](docs/architecture.md)を参照してください。

## UIとホストを起動・終了する

初回設定後、リポジトリルートで実行します。

```powershell
vp run serve
```

`http://127.0.0.1:5173` を開きます。serveはUI、ヘッドレスホスト、HTTP MCPサーバーをすべて準備してから起動完了を表示します。ビルドや依存導入は行いません。既定projectは `projects\default` です。相対パスはリポジトリルート基準です。HTTP MCPの既定URLは `http://127.0.0.1:8766/mcp` です。

音声は自動では始まりません。ブラウザーで **音声を有効化** を押すとPCMを購読します。**音声を切断** は譜面の再生を止めず、譜面の停止も音声接続を切断しません。HTTP MCPからの再生も同じ接続で受信します。購読承認やPCM受信は発音や可聴音の保証ではありません。エラー時は理由を確認し、音声を再度有効化してください。

別の新規projectを使う前に、[初回のKontakt設定](#初回のkontakt設定)の両方の `projects\default` を、例えば `projects\demo` に変更して実行します。GUI起動時もserveと同じVST3とprofileを指定し、保存成功とGUIホストの終了を確認してください。同じprojectのホストを同時に起動しないでください。既存projectは作り直さず、内容と回復記録を確認し、無断で状態ファイルを上書きしないでください。状態ファイルがない場合でもヘッドレスホストは起動できますが、音源が読み込まれず再生が無音になることがあります。

設定済みprojectと別のVST3を指定する例です。

```powershell
vp run serve -- --project projects\demo --plugin "D:\Plugins\Kontakt 8.vst3" --profile vst-host-server\instruments\hummingbird.yaml
vp run serve -- --mcp-port 9876
```

終了するには、ブラウザーの **停止** を押し、必要に応じてMCPの `getPlaybackStatus` で `Stopped` を確認します。serveのターミナルで `Ctrl+C` を押し、確認に `y` と入力します。HTTP MCPを閉じ、ホストが既存の安全条件で保存して終了した後にUIが終了します。確認を断ると全サービスは動作を続けます。HTTP MCPポートが使用中なら、serveは他プロセスを停止せず起動前に失敗します。保存失敗や終了確認のタイムアウトは成功ではありません。120秒を超えてもホストは強制終了せず、終了までserveを稼働させます。

ホストは起動時に保存済み譜面を自動再生しません。保存済み譜面はUIまたはAPIで明示的に再生します。データ待機中の新規追記は自動再開の対象です。

Score UIの生成メモ一覧からメモを選ぶと、対応する小節の先頭へシークし、選択したMarkdownメモを表示します。再生中・一時停止中はその状態を保ち、停止中は一時停止状態で位置だけを選びます。データ待機中は選択位置から再生します。カレンダーの日付選択は一覧のスクロールだけで、メモ選択やシークは行いません。失敗や通信エラーは4秒間トーストで通知します。応答がない場合は操作結果が不明です。受理応答後に再生状態を取得できない場合は操作は受理済みですが状態は未確認です。いずれも再接続後に状態を確認し、操作を自動的に繰り返しません。

## projectとバックアップ

ホストの作業ディレクトリがprojectです。`score_stream.db`、`score_archive`、`hummingbird_state.bin` と回復関連ファイルを保持します。既定の `projects\default` はGit管理外で、次回も再利用されます。serveのprojectはリポジトリ外、またはリポジトリ内の `projects\` 以下に置いてください。

バックアップはホストの正常終了後にprojectディレクトリ全体をコピーしてください。稼働中のDB本体だけをコピーしたり、WAL、SHM、アーカイブ、回復ファイルを捨てたりしないでください。復旧マーカーを削除して起動を強行しないでください。Kontakt自身の設定、キャッシュ、ライセンス情報はproject分離の対象外です。

## MCPとWebSocket API

譜面の作成・編集はMCPまたはWebSocket APIから行います。[Score Stream/API契約](docs/score-stream-contract.md)にコマンド、記譜形式、例があります。変更前にrevisionと `getNotationCapabilities` を取得し、譜面・テンポの書き込みには `expectedRevision` を指定してください。

serveで起動したホストを複数のMCPクライアントから操作する場合は、Streamable HTTP対応クライアントを `http://127.0.0.1:8766/mcp` に接続します。クライアントによって設定形式は異なりますが、HTTP endpointの例は次のとおりです。

```json
{
  "type": "http",
  "url": "http://127.0.0.1:8766/mcp"
}
```

既定以外のHTTP MCPポートを使う場合は `vp run serve -- --mcp-port 9876` のように起動し、クライアントURLも同じポートにします。stdio方式を使う場合は従来どおりMCPクライアントから `humming_vst_host.exe` を直接起動します。実行ファイルとprofileに絶対パスを指定し、作業ディレクトリをprojectに設定してください。引数は `--mcp --profile <profileの絶対パス>` です。必要なら `--plugin` と `--port` を追加します。クライアントが作業ディレクトリを設定できない場合はラッパーで固定し、標準出力にログを混ぜないでください。

stdioの `--mcp` は自分で起動したホストがprojectを所有します。serveへの中継ではありません。**同じprojectをstdioホストと `vp run serve` から同時に開かないでください。** MCPホスト使用時にUIを使う方法は[開発手順](docs/development.md)を参照してください。MCP切断前に明示停止と `savePluginState` の成功を確認してください。stdinのEOFは新規保存を開始しません。

WebSocketの既定接続先は `ws://127.0.0.1:8765` です。認証はなく、HTTP MCPとWebSocketの両方でローカルプロセスはアクセスできます。HTTP MCPはOriginなしを許可し、Originがある場合は `http(s)://localhost` または `http(s)://127.0.0.1` のみ許可します。これはブラウザーからのCSRF・DNS rebinding対策であり、認証ではありません。同一PC上の他プロセスと許可されたローカルOriginのページは信頼境界内です。LAN公開やポート転送をしないでください。応答前に切断された書込みは結果不明で、自動再送されません。再接続後に状態とrevisionを再取得してから操作を判断してください。

## 現在の制限と安全性

- Score UIは譜面表示、再生制御とPCM受信を行い、譜面編集、テンポ変更や直接MIDI送信は行いません。UIを開いただけでは音は出ません。
- [Web Audioレシーバー](web-audio/README.md)はAudioWorklet対応ブラウザーと48 kHzのAudioContextを必要とし、PCM購読は一つに限られます。利用できない場合も譜面操作は継続できます。
- 同梱profileが公開する記譜は `getNotationCapabilities` で確認できます。単音はNormal Keyラベル `E3` から `C7` の`normal`に加え、`legatoSlide`・`hammerOn`・`pullOff`・`trill`（同範囲）と、`naturalHarmonics`（`E3`〜`A6`）を受け付けます。`fx`は`harmonicsFx`・`percussionFx`・`glissFx`・`noiseFx`の承認済み範囲、`playKey`は`fingerReleaseFretNoise`・`glissDown`・`fretPositionChangeNoise`・`pickingNoise`・`mutedBrush`、`chord`はprofileが定義するコード・シェイプ・奏法の組合せのみ受け付けます。範囲外と未対応の組合せは拒否されます。ラベルは入力キーの識別子であり、実音高やオクターブの保証ではありません。アフタータッチを使う奏法（ビブラート等）と同音リピートは未対応です。スケジュール上の重なりは音響的な同時発音を保証しません。
- 科学的音高、識別なし、未知規約の旧DBは読み取れますが、単音の書き込みと再生を拒否します。自動変換せず、新しい単音譜面には別の新規projectを使ってください。[単音記法切替手順](docs/score-notation-cutover.md)を参照してください。
- コマンドの受理は発音成功を保証しません。`getPlaybackStatus` の致命的な `lastError` は停止と原因修正が必要ですが、回復可能な `warnings` は該当イベントを飛ばして再生を継続した履歴です。プラグインの設定や実音をホストが自動検証することはありません。
- 仮想MIDIケーブルや仮想オーディオデバイスは使いません。実機を使う前に専用コピーで設定と出力を確認してください。

開発・score-onlyサーバー・テストは[開発手順](docs/development.md)、過去の限定的な実機・合成検証は[検証記録](docs/verification/README.md)を参照してください。過去の結果は現在の環境や公開音域全体の成功を示しません。
