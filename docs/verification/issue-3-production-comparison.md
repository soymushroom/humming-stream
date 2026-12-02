# Productionホスト経由のコード選択・単音比較

## 対象と保存範囲

2026-12-02、Windows上のKontakt 8 Player 8.14.1 / Hummingbird 1.26を、production Releaseホスト`474a7f31aec1cb5e47e99b3b3125d19ee7790232`（PR #41）で観測した。表示は`Hummingbird_stereo`で、特定のNKIファイル名との独立照合はしていない。

各runは元の検証状態を新規projectへコピーし、新規DBと私的な候補profileを使用した。OSの音声・MIDI機器を開かず、元パッチ・音源は保存していない。元状態のhashは各runの前後で不変。以下の値は対象コピーでの観測であり、未確認の音域・設定へ推測展開しない。

調律・移調は復元状態のままで、ホストから変更していない。同じ元状態の別コピーでMaster Tune `440.00 Hz`とInstrument Tune `0.00`を読取り済みだが、別MIDI transpose画面は未確認。この読取り試行はその後の通常閉鎖に失敗しており、正常終了の根拠には含めない。「移調なし」「全設定確認済み」ではなく、同じ保存状態の実音を限定測定した結果として扱う。

## 最初に見つかったホスト不具合

main `2b61860`では最初のCストラムが無音で再生エラーになった。同じprofileをproductionホストと合成VSTのMCPで駆動しても、`PlaybackScheduleConflict: insufficient MIDI pre-roll`を再現した。host固定の100msでは、100ms間隔のコード選択→形状→発音に必要な200msを確保できなかった。

PR #41はprofileから必要先行時間を導出し、既存100msの最小値と不足時の拒否を維持する。production-process回帰は先に赤、修正後は緑となった。既存のprofile拒否・既定起動・安全保存・GUI resizeを含む5件はDebug/Release各5/5成功。以下はその修正版の観測であり、未修正版の成功とは扱わない。

## 再現手順と入力

短音run `kontakt-gui-inspect-Q9qILu`では、60秒以上の読込み待ち後、同じ状態・同じプロセス内で次を順に実行した。各ケースは新しい4/4小節、offset 0/1、duration 2/1、120 BPM。MCPと同じ操作層のWebSocket APIで追記し、実際の小節IDを指定して開始した。ケース間は明示stopと連続94ブロック以上のステレオ無音を確認した。

共通: channel 1、velocity 100、stageGap 100ms、CC24 = 0、CC54 = 127。コードは選択NoteOnを発音200ms前、選択NoteOffと形状NoteOnを100ms前、形状NoteOffを発音時に送り、Strum NoteOn、1秒後にNoteOff。単音は選択40を100ms前、選択NoteOffとNormal Key NoteOnを発音時に送る。

| 譜面上の候補名 | 選択入力 | 形状 / 発音入力 |
| --- | --- | --- |
| C / strumDown | chordRecognition 0, 4, 7 | 113 / 48 |
| C3候補 / normal | no-legato 40 | Normal Key 72（未採用） |
| G / strumDown | chordRecognition 7, 11, 14 | 113 / 48 |
| E2 / normal | no-legato 40 | Normal Key 64 |
| User1Candidate / strumDown | instrumentSelectKey 32 | 113 / 48 |
| User2Candidate / strumDown | instrumentSelectKey 25 | 113 / 48 |

全6ケースで有限・非ゼロPCMとlastError nullを確認し、1秒ノートの非ゼロspanは全て1.069958秒だった。NoteOff後のrelease tailを含む値であり、楽譜終端のsampleから即座にゼロになるという意味ではない。最後にstop、無音確認、saveState成功、GUI close保存・終了0。

短音の撮影はNoteOff後だったため、別の新規コピー`kontakt-gui-inspect-NAlRbt`でUser1/2だけを再観測した。16/4小節、duration 12/1（6秒）、それ以外の入力は同じ。発音中のGUIは32で`user chord 1`、25で`user chord 2`を表示し、異なる有音フレット配置を同時に記録した。このrunもstop・保存・GUI終了0、元hash不変。

これにより選択キーとGUIのUser Chord名を対応付けた。ただし任意ルートへの変更方式や全形状を確認したわけではない。候補名をC/Gなどのコード記号へ読み替えず、User Chordの任意ルートmapは採用しない。

## 音高の比較

48kHzステレオPCMを保存し、検出onsetの120ms後・500ms後から各300msを解析した。単音の周期推定は既存の平均差分正規化・局所極小補間を両チャンネル別に使用し、既知E2/C3/440Hzとそれぞれ3倍の第2倍音を含む信号で誤差0.05Hz未満を確認した。コードはチャンネル平均のHann窓・131072点FFTの局所ピークを補間した。

| ケース | 代表的な観測 |
| --- | --- |
| Cストラム | 早期窓130.79 / 196.20 / 330.17 Hz、後期窓130.68 / 196.15 / 261.67 / 329.84 / 392.09 Hzなど |
| 入力72（C3候補） | 周期推定は左右・2窓で132.1899 / 131.6919 / 131.0268 / 131.2131 Hz。C3比+18.13 / +11.60 / +2.83 / +5.29 cent |
| Gストラム | 145.92 / 196.52 / 99.28 / 294.03 / 392.24 / 247.28 Hzなど。低G相当成分は約+22〜24 cent |
| 入力64（E2） | 周期推定82.3947 / 82.5264 / 82.5643 / 82.6256 Hz。E2比-0.26〜+4.59 cent |
| User1候補 | 104.07 / 157.05 / 311.51 / 262.04 Hzなど |
| User2候補 | 137.93 / 276.98 / 207.85 / 416.19 / 330.22 Hzなど |

Cストラムと入力72に近い約130.7Hzの成分があるが、それだけで混在整合を証明しない。入力72の早期周期推定は宣言した単音許容差±15 centを超え、部分音・チャンネル・時間窓で差もあるため、C3 mapは採用しない。これは原因や恒久的不整合を確定した結果ではなく、整合未確認という判断である。

FFTの複数ピークは独立した弦の基本音とは限らない。コードの転回形・オクターブ配置や全弦と単音の対応は未確定であり、最低成分の近さだけで混在を承認しない。User Chord候補も成分の観測であり、任意のコード名・ルート・形状の証明にはしない。

## 採用範囲と残る制限

- 40の単音選択、CC24 = 0、CC54 = 127、channel 1 / velocity 100 / 100msの根拠は、[単音選択](issue-6-single-selection.md)、[Auto Sustain](issue-4-auto-sustain.md)、[保存・復元再演](issue-8-score-save-cycle.md)と本runで対応付ける。
- E2→64は以前の孤立3反復と保存復元再演に加え、今回も宣言許容差内だった。他のキー、異名、奏法へは展開しない。
- 今回のC/GとUser Chordの選択・発音観測は、未確認のコード・全形状を公開する根拠にしない。公開profileへの採否はリリース範囲として別に決定する。
- 入力72は候補のまま、コード・単音混在はリリース対象外。実行時の検証flag、状態fingerprint、推測のオクターブ補正は追加しない。
- `PresetSlotManager` / `VirtualUnlock`診断の原因は未解明。正常終了・元hash不変とは別に残す。物理スピーカーの聴取も実施していない。
