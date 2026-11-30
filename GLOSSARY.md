# Humming Stream

Humming Streamで楽譜を通じてProminy Hummingbirdの演奏を扱う領域です。楽譜上の記号と、Hummingbirdで実現する演奏表現の意味を共有します。

## Language

**楽譜音高**:
単音記譜が要求する実音の高さです。科学的音高表記と十二平均律のA4 = 440Hzを基準とし、移調楽器の譜面上の音ではなく実音を表します。
_Avoid_: キーラベル、絶対音名だけによる曖昧な指定

**Hummingbirdキーラベル**:
Hummingbirdが入力キーの割り当てを示す音名表記です。発音する音の高さを保証するものではありません。
_Avoid_: 楽譜音高

**実音高**:
実際の発音の高さです。スペクトルの最大ピークの周波数と必ずしも一致しません。
_Avoid_: 入力キー番号

**Hummingbirdプロファイル**:
Prominy Hummingbirdで扱う楽譜記号と演奏表現の範囲です。
_Avoid_: 汎用楽器プロファイル

**コード／単音混在演奏**:
同じ演奏の中でコードと単音の両方を扱うことです。
_Avoid_: 混在再生

**User Chord**:
Hummingbirdで選択して演奏する、利用者が設定したコード形状です。
_Avoid_: ユーザーコード

**Auto Sustain**:
NoteOffの後も、次のNoteOnまたはHold/Stop Keyまで音を伸ばすHummingbirdの動作です。
_Avoid_: 自動サステイン
