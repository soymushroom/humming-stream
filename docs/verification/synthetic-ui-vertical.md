# 合成VSTと実ホスト・UI・PCMの縦切り確認

## 対象と制約

2026-12-02、productionの`humming_vst_host.exe`と合成VSTを、新規project・DBで起動した。既存のReact UIと独立したPcmClient / AudioWorkletを、同じホストへ接続した。Chromeはミュートし、OS機器設定や他者プロセスを変更していない。

- バックエンドのビルド・試験source: `330b74f014eb07aa25be108d79346bbe025dfa70`。
- UI・PCM source: `886052f524e4a430f9a5de1afd527be6deeef74e`。
- マージ後main: `2b618602b1104342796a6b0221a88390e8519ee0`。バックエンドの`src`・`tests`・`CMakeLists.txt`・`instruments`、およびUI・PCMの各対象が、それぞれ上記の検証sourceと無差分であることを確認した。
- production Release実行ファイルSHA-256: `8B595E95A686B214BFA677CEFC9156009543581850C75D7C9FA03191321003B9`。

合成専用profileはchannel 5、selection 17、E2→入力40、間隔100msとした。`HUMMING_SYNTHETIC_SILENT=1`で合成VSTの右チャンネルの診断flags出力を無音化した。左は発音中0.25、NoteOffで0になる。**これは架空のテスト用割当であり、Kontaktの音高mapではない。公開profileへ転記しない。**

## 結果

成功証跡ID: `synthetic-vertical-5ab1a7e4bb93494a84823b795ff07394`。

| 操作・観測 | 結果 |
| --- | --- |
| 空DB起動 | WaitingForData、position null、revision 0、lastError null |
| 未記載G2の追記 | InvalidScore、noteIndex 0、unsupported single note or articulation。revision 0と無音を維持 |
| E2を含む12小節を追記 | 自動再生を開始し、UI再取得で12小節とE2を表示 |
| UI操作 | pause、Pausedのまま1小節skip、stop、再生、再stopが実ホストへ反映 |
| 小節編集 | 最後の小節を全置換して3/4へ変更。同じIDでgetMeasureを確認 |
| PCM | 実Startボタンクリックで開始。180224出力frames中38720非ゼロ、peak 0.25、非有限値0 |
| 停止後出力 | 末尾50176ゼロframes。94 × 512 = 48128 frames以上を確認 |
| 保存・再取得 | ホストのsaveState成功と状態ファイルを確認。UI再接続後も3/4とlastError null |
| 終了 | stdin EOFでproductionホスト正常終了0。強制終了なし |

この2026-12-02の検証sourceでは、ブラウザーのゼロ観測はホストの保存条件の代わりではなく、saveState自体がStopped、stop固有receiptと全出力94連続ゼロなどを判定した。これは当時の実装に対する履歴であり、現在の保存条件ではない。現行実装では停止receipt、ホスト管理ノートの終了、発音する未処理MIDIの消化を確認し、プラグイン出力の無音は要求しない。取得待ち・取得中の無音PCMやwriter中の排他は、この短いUI確認とは別に既存の統合試験で確認している。

同じバックエンドsourceの全buildと既存CTestは、Debug 55/55（291.17秒）、Release 55/55（354.00秒）を通過した。#38の固定head `d5cd58b`の通常CIも2件成功した。

先行ハーネスは、編集時のInvalidScoreを再生時のUnsupportedNotationと誤って期待して失敗した。終了処理のHTTP接続待ちもあり、所有Chromeだけを終了して回収した（ホスト終了0）。期待を実契約と照合し、検証用HTTP接続の終了処理を修正して、別の新規領域で上記成功を得た。先行試行は成功証拠に含めず、製品ソース・保存条件・既存試験は変更していない。

## 証明しないこと

これは合成VSTの実装・UI統合の確認である。実Kontaktの音高、User Chord、形状、別奏法、全音域・コード混在、物理スピーカー、Kontaktの意味的な状態復元の証明ではない。実機の限定結果は[楽譜再生と保存・復元](issue-8-score-save-cycle.md)を参照する。未確認音高・混在の公開ゲートと空の公開mapは維持する。
