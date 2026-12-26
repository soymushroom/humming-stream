# 過去の検証記録

このディレクトリは、各記録に記載された時点・構成・条件での検証履歴です。記録された科学的音高の測定値や成功結果は、現行の単音記法、公開範囲、実音高、同時発音の保証ではありません。

現在の要件と公開条件は[要件](../requirements.md)、単音キーラベルの意味は[用語集](../../GLOSSARY.md)、現行の譜面/API契約は[Score Stream契約](../score-stream-contract.md)を参照してください。

[#163の後続曲テンポ検証](issue-163-following-tempo.md)は、隔離された合成譜面のKontakt PCM測定と、合成VSTによる発音間隔の回帰試験を区別して記録しています。

## 以前のREADMEに掲載した検証のまとめ

以下は過去の独立した試行の記録です。一連の初回セットアップを通した成功や、現在の環境での成功を示しません。

限定測定はKontakt 8 Player 8.14.1 / Hummingbird 1.26の `Hummingbird_stereo` 保存状態を対象とし、channel 1、velocity 100、no-legato選択40、100ms間隔、CC24 = 0、CC54 = 127を使用しました。旧科学的音高 `E2` の一キー測定と保存・復元試験であり、現在公開するNormal Keyラベルの全域、別の保存状態、または音高保証を意味しません。条件と限界は[当時の検証記録](issue-8-score-save-cycle.md)にあります。

空Kontaktからproduction `--gui`でNKIを手動選択し、後続操作まで同じrunで通す手順は未再実施でした。既存の検証状態を保全・再利用し、production GUIではその新規コピーのstop / 94zero / close保存を、ヘッドレスでは復元再演を確認しました。README由来MCPの追記・同ID置換・stale拒否は新規score-only DB、実Kontaktの発音・保存はproduction APIで確認しました。

[合成VSTの同一ホスト統合確認](synthetic-ui-vertical.md)では、main `2b61860`と同一のバックエンド・UI・PCMソースで、12小節の追記とノート表示、UIのpause / skip / stop / 再生 / 再接続、同一IDでの小節置換、実PcmClient / AudioWorkletの非ゼロ出力、停止後の無音と状態保存、正常終了0を確認しました。未対応単音は`InvalidScore`と詳細理由で拒否され、revisionは不変でした。既存の全55試験もDebug / Releaseとも通過しました。これは合成fixtureであり、Kontaktの音高・コード・混在演奏の証明ではありません。

[#38側の限定実機記録](https://github.com/soymushroom/humming-stream/blob/c66bf731625bd5d6869cee51ae0dcb7e8db69cf5/docs/verification/issue-8-score-save-cycle.md)では、production Releaseホスト、専用状態コピー、私的な単一E2 map、新規DBを使用し、初回追記発音、NoteOff、明示stop後の94ゼロブロック保存、終了、状態復元後の明示再演・再保存を確認しました。2回のホスト終了コードは0、元状態hashは不変、取得PCMのE2は宣言した±15 cent以内でした。単音map単位のDebug / Release各16試験と、統合側各11試験も同記録に区別されています。

追加の担当者報告（証跡ID `kontakt-browser-09R3Vf`）では、実Kontaktからmainと同一のPcmClient / AudioWorkletへ接続し、実ChromeのStartクリックで開始しました。私的なE2 / normal、新規DB・状態コピー限定で、463 packet / 231424出力framesを記録し、非ゼロ出力と送受・出力の同一peakを確認しました。この成功runではgap / invalid / drop / underrun / recoveryがすべて0、stop後のコピー保存とホスト終了は成功し、元hashは不変でした。Chromeは`--mute-audio`で、OS機器設定は変更せず、物理スピーカーでの聴取は未実施でした。

初回GUIの確認では、Kontakt子editorの遅れた拡大にホスト外枠が追従せず、client高さ89pxに対しeditor679pxとなる表示切れを発見しました。[PR #39](https://github.com/soymushroom/humming-stream/pull/39)は子boundsの変更へ追従する修正で、production-hostの遅延拡大・縮小回帰を含むGUI / 起動6試験がDebug / Releaseとも通過しました。修正版の実Kontakt freshコピー（`kontakt-gui-inspect-0sSgfZ`）もclient743px = editor679px + 安全panel64pxとなり、明示stop後のGUI close保存・終了0と元hash不変を確認しました。

別の読取り試行でMaster Tune `440.00 Hz`とInstrument Tune `0.00`を写真確認しました。別MIDI transpose画面は未確認で、「移調なし」「全設定確認済み」とは断定できません。この試行はその後の歯車操作後にhelperの通常閉鎖が失敗し、自分の状態コピーhostだけを終了したため、正常終了の証拠から除外しました。

[後続のproduction比較](issue-3-production-comparison.md)は、最初のコードで不足したhost pre-rollを[PR #41](https://github.com/soymushroom/humming-stream/pull/41)で修正した後、同じ状態・同じプロセスでC/Gストラム、候補C3、E2、User Chord1/2を観測しました。E2は左右・2窓とも許容差内でしたが、C3候補には+18.13 centがあり不採用でした。GUI名と有音フレット配置を対応付けても任意ルート変更方式は未確定で、混在の整合確認には至りませんでした。

[Issue #80の公開判定](issue-80-code-strum-publication.md)は当時のprofileと100 msの過去記録を区別した履歴です。その後の公開範囲と限界は[Issue #111の収録記録](issue-111-exhaustive-capture.md)を参照してください。

実音測定は旧profileのE2一鍵・同一保存構成に限ります。現行profileの全音域、別キー、コード・単音の混在、別奏法、別パッチの成功を示しません。先行ブラウザー試行では2回の復旧があり、接続境界と古い出力の扱いにあった計測ハーネスの誤りも修正されています。成功runのゼロ値を、常に復旧も欠落もない保証に一般化しません。

パッチ・調律・移調・キー・奏法・保存状態を変えた運用者は、専用コピーで再検証してください。候補音を孤立させたPCM測定、倍音との区別、NoteOff後の無音、stop / 保存 / 再起動後の再演を区別して記録します。ブラウザー出力と実スピーカーも別項目として確認します。ホストはプラグインfingerprintや音色設定を自動的に保証しません。
