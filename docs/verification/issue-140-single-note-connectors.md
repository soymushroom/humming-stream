# Issue #140 単音connector検証記録

対象は単音の `legatoSlide`、`hammerOn`、`pullOff` と回復可能な再生警告です。ビブラート等のアフタータッチ奏法は #142、CC15による強制指定とSampled / Hybrid / Emulated切替は対象外です。

## 確認済み（自動試験、`84bc924` + 本記録）

Release構成のCTest 72件（`score|hummingbird|playback|midi`）が通過しました。

- 記譜・検証・保存: `humming_score_types`、`humming_score_storage`、`humming_score_commands`（`connectedBy` 旧入力の `articulation` への正規化、曖昧・非重なり・単音以外への指定の拒否、既存保存データの互換読取り、MCP schema）。
- MIDI順序: `humming_hummingbird_midi`、`humming_hummingbird_profile`（選択キー24 / 38、Normal Keyの重なり、小節境界をまたぐ音の長さ）。公開範囲 E3–C7 は変更していません。
- 再生・警告: `humming_playback_*`、`humming_score_playback_integration`（小節をまたぐ接続の再生、警告履歴と致命的 `lastError` の区別）。

## 製品経路の実機PCM確認（2026-12-21）

`scripts/issue-140-capture.mjs` を使い、同梱 `hummingbird.yaml` と Release の `humming_vst_host --serve --controlled-shutdown`（Kontakt 8.vst3）をWebSocket APIから操作しました。ホストは新規の分離projectで起動し、既存の検証用 `hummingbird_state.bin` はコピーのみを使いました（コピー元のSHA-256は実行前後とも `148BC7DC…A88E`、終了は `rollback` でコピーも保存せず、終了コード0）。ユーザーのproject・既存artifacts・プラグイン状態は変更していません。他のホスト／DAWプロセスが無いことを事前に確認しました。MCP 8766のHTTPリスナーは存在しなかったため起動せず、同じ `ScoreCommands` を使うWebSocket APIで代替しました（MCP層自体の実機再生はこの節ではなく下記「HTTP MCP（8766）経由の実機確認」で確認。MCP/WSの同一結果は自動試験で確認済み）。

- 入力: `applyScoreTempoBatch`（`expectedRevision: 0`、120 BPM、4小節）。Normal E3、`legatoSlide` E3→G3、`hammerOn` E3→G3、`pullOff` G3→E3、小節をまたぐ `legatoSlide`。`listMeasures` の読戻しで `articulation` が保存・復元され、Normalは省略されることを確認しました。
- 再生: `startPlayback` → `WaitingForData`、`lastError` なし、`warnings` 空、PCM欠落0フレーム、48 kHz、ピーク約0.21。
- RMS（Normal起点は直前125 msがデジタルゼロ。以降の列はその後の窓）:

| 音 | 直前125 ms | 0–125 ms | 125–375 ms |
|---|---|---|---|
| normal E3 | 0 | 0.041 | 0.060 |
| slide E3 / G3 target | 0.015 / 0.026 | 0.053 / 0.027 | 0.049 / 0.029 |
| hammer E3 / G3 target | 0.020 / 0.033 | 0.068 / 0.041 | 0.060 / 0.017 |
| pull G3 / E3 target | 0.014 / 0.017 | 0.065 / 0.039 | 0.033 / 0.024 |
| 小節跨ぎ E3 / G3 slide target | 0.018 / 0.033 | 0.069 / 0.036 | 0.060 / 0.024 |

全接続先で両窓のRMSは0.0001を超えました（値は実行ごとに多少変動します）。生PCM（`build\issue140-capture\capture.f32`、SHA-256 `C20F5159…CC27`）は未コミットのローカル成果物です。

## Web UI警告トースト

`web-ui` の `npm test`（`browser.mjs` を含む4本）が通過し、新しい警告の `警告 UnsupportedNotation … 該当イベントをスキップして再生を継続しました` トースト表示、同一警告の再表示抑止、致命的エラーとの区別を確認しました。

## 未検証・限界

- 今回の新しい音声は私が聴取していません。ユーザーは準備済みの #140 音声全体を公開可と承認済みですが、本実行分の聴取は未実施です。
- RMSは発音の有無と大きさのみを示し、スライド・ハンマリング・プリングという奏法そのもの、選択キー24 / 38が実機で適用されたこと、接続先固有の発音は証明できません。接続先の直前窓は前音と重なります。選択キーの送信と順序はMIDI単体試験とprofile試験での確認にとどまり、Kontakt内部の選択状態は読み出していません。
- 実Kontakt上で回復可能な個別イベント失敗を注入する試験はできていません（実プラグインに安全に失敗を起こす手段がないため）。警告履歴は `UnsupportedNotation` をスキップする本番経路の自動試験（`humming_playback_runtime`、`humming_plugin_host`、`humming_score_playback_integration`）で確認しています。選択・NoteOn/NoteOffの整合を保証できない失敗とプラグイン処理例外は致命的扱いのままです。
- 下記のHTTP MCP実機確認では音声（PCM）を購読しておらず、発音の有無・大きさは測っていません。
- HTTP MCP確認の終了は、TTYが無い環境のためREADMEのCtrl+C確認ではなく、serveプロセスツリーの停止でした。`savePluginState` は成功させましたが、ホストの制御終了（終了コード）は確認していません。

## HTTP MCP（8766）経由の実機確認（2026-12-21）

新規の分離project `projects\issue140-mcp-validation`（Git管理外、実行前は存在せず）に、検証用 `hummingbird_state.bin` をコピーして `vp run build` 後に `vp run serve -- --project projects\issue140-mcp-validation` を起動しました。起動前にhumming / Kontaktプロセスが無く、8766 / 8765 / 5173が空きであることを確認しました。コピー元のSHA-256は実行前後とも `148BC7DC…A88E` で不変です。

- `http://127.0.0.1:8766/mcp` のStreamable HTTPで `getNotationCapabilities`、`getPlaybackStatus`（`WaitingForData`、revision 0）、`getTempoMap`（120 BPM）を取得しました。
- `applyScoreTempoBatch`（`expectedRevision: 0`、120 BPM、4小節）でNormal E3、`legatoSlide`、`hammerOn`、`pullOff`、小節をまたぐ `legatoSlide` を適用し、revision 1になりました。`listMeasures` の読戻しで各 `articulation` が保存され、Normalは省略されました。
- `startPlayback` は成功し、状態は `Playing` → `WaitingForData`、`warnings` 空、`lastError` なしでした。`stopPlayback` 後は `Stopped`、`lastError` なしです。
- 終了後にhumming / Kontaktプロセスは残らず、8766 / 8765 / 5173は解放されました。

MCP層（HTTP）から同じ `ScoreCommands` を経由した適用・読戻し・再生開始と状態遷移の実機確認です。
