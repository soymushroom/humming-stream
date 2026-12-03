# Humming Stream

Humming Streamで楽譜を通じてProminy Hummingbirdの演奏を扱う領域です。楽譜上の記号と、Hummingbirdで実現する演奏表現の意味を共有します。

## Language

**楽譜音高**:
譜面で単音を識別するための記号的な音名ラベルです。HummingbirdプロファイルではNormal Keyのキーラベルを使い、実際の周波数や発音オクターブを意味しません。
_Avoid_: 実音高

**Hummingbirdキーラベル**:
Hummingbirdの入力キーを識別する音名表記です。Normal Keyのキーラベルは、このプロジェクトの単音記法に使いますが、発音する実音高を保証しません。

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
