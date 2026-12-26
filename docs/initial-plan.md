# Hummingbird 楽譜ストリーム設計

## 目的、範囲と仕様の優先関係
Windows環境で動作するヘッドレスVST3ホストサーバー（C++ / JUCE）を新規作成し、MCPとAPIから記号的な楽譜を生成・編集して、ローカルの `Kontakt 8.vst3`（Prominy Hummingbird）で自動演奏してください。Vite+とReact、WebSocketによるPCM再生は、演奏の確認などを支える機能とします。

`prototype/index.html` は探索用であり、仕様の根拠や実装の正本ではありません。試作との相違や矛盾は、この初期計画を優先してください。

> 単音記譜の変更（#45）は、以下の科学的音高を要求する記述に優先します。新規DBは`hummingbird-key-label-v1`を記録し、単音`notation`はHummingbird Normal Keyの`E3–C7`ラベルを表します。ラベルは入力キーの識別子であり、実音高を保証しません。科学的音高・識別なし・未知規約の旧DBは読取り可能なまま単音の書込みと再生を拒否し、自動変換しません。スケジュール上のノートは重なり得ますが、音響的な同時発音は保証しません。以下の旧音高測定の要件は現行の単音リリース条件ではなく、履歴として残します。

> 種類別の楽譜書式（#109）は、以下の旧 `ScoreNote` 書式より優先します。全種類は `beatOffset`、`duration`、`kind`、`notation` と任意の `velocity` を持ち、コードは `articulation` と任意の `shape` を持ちます。単音の `articulation` は省略時 `normal` となり、`normal`、`legatoSlide`、`hammerOn`、`pullOff` を扱います。Natural Harmonicsは下記の#141更新に従い、追加の単音奏法として扱います。レガート接続は対象の次音に記し、直前の単音が次音の開始時に保持されている必要があります。旧 `connectedBy` 入力は対応するarticulationへ正規化し、読戻しと新規保存では `articulation` だけを使います。独立 Play Key は `kind: "playKey"` とし、`articulation` や `shape` は持ちません。`shape` 省略時は従来のコード形状を使います。利用可能な奏法は `getNotationCapabilities` に示し、未評価の候補は同梱プロファイルに追加しません。検証専用プロファイルを明示して起動した場合の capabilities は、その非公開プロファイルの内容を返します。既存の小節データは変換・再保存せずに読み取り、shape を持つ新データだけを新しい内部形式で保存します。単音記法の識別は変更しません。

> Natural Harmonics（#141更新）は、マニュアル上のFX Instruments群に属する一方、譜面では音域を持つ単音奏法として表します。`kind: "singleNote"`、Normal Keyラベル `E3–A6`、`articulation: "naturalHarmonics"` を使い、選択キーC#1/MIDI 37と入力キー64–105の対応はプロファイルに置きます。これは番号付きFX1とは別機能であり、キー番号を楽譜へ露出しません。`getNotationCapabilities().singleNoteArticulationRanges` と検証はこの奏法の範囲を `E3–A6` に制限し、通常単音の `E3–C7` へ広げません。

> 番号付きFX記法（#141更新）は `kind: "fx"`、数値文字列の `notation` と `harmonicsFx` / `percussionFx` / `glissFx` / `noiseFx` のいずれかの `articulation` を使います。FX1はハーモニクス系、FX2はパーカッション、FX3はスライド／グリス、FX4はノイズ（聴取上のブラシストローク説明を併記）です。選択キーと発音キーの対応はHummingbirdプロファイルだけに置き、`getNotationCapabilities().fx` で許可された組合せだけを受理します。一般の `playKey` は維持します。承認済みのPicking Noise / Muted Brush Play Keyは下記の最終聴取決定に従います。同一キーリピートと未確認のFX入力は公開しません。

> #141のユーザー確認済みGood範囲はNatural Harmonics（選択キー37、入力64–105）、FX1 `harmonicsFx`（35、64–79）、FX2 `percussionFx`（39、64–97）、FX3 `glissFx`（34、64–81）、FX4 `noiseFx`（33、64–83）です。これらの正確な範囲だけを公開し、他の入力キー（108までを含む）は除外します。Picking Noise、Muted Brush、Trillは別途の最終聴取決定で公開されました。RMSのみから奏法や追加範囲を推定しません。

> #141の最終聴取決定（2026-12-21）：Picking Noise（`pickingNoise`、Play Key 44）、Muted Brush（`mutedBrush`、Play Key 45）、Trillはユーザーが聴取して公開を承認しました。Trillは `kind: "singleNote"`、`articulation: "trill"` とし、Normal Key範囲E3–C7全体で使います。選択キーはhammer-on / pull-offと共有のD1/MIDI 38で、Trill専用キーはありません。接続奏法と同様に直前の単音との重なりが必要です。同音リピートと#142は対象外です。この承認は音源の聴取範囲に対するもので、CC #44–#46は送信せず、Kontakt割当が既定と異なる場合はprofileを合わせる必要があります。RMSのみから奏法や追加範囲を推定しません。

> #111 の公開判断は、後述のC/G限定に優先します。四分音符の中央50%でRMS閾値を達成したコード・shape・奏法20,832組と独立Play Key 3種類を公開し、未達2,688組と独立Play Key 3種類は除外します。既存のC/G 2組を除き新規20,833組です。`getNotationCapabilities` の `chordAllowedShapeArticulations` が正確な組合せを、`chordDefaultShapes` が省略時のshapeを示します。RMS達成は各候補の音高、構成音、意図したshapeの発音を保証しません。計測条件と限界は[収録記録](verification/issue-111-exhaustive-capture.md)に残します。

> 再生準備と書込み検証に関する合意は、下記の「再生準備と演奏可能性の検証」および[ADR 0002](adr/0002-score-scheduling-validation.md)を優先します。これは実装予定の仕様であり、現行APIの動作を示すものではありません。末尾の旧実装手順にある、途中開始時の保持音の復元とコード段階の必須時間差の記述より優先します。

> Playing・Pausedでは現在小節を除く再生済み小節および開始前の小節を削除できます。WaitingForDataでは全小節を含む削除を受け付けます。過去のテンポイベントを削除しても現在テンポを過去から再構成せず、既に到達した実行時テンポを保ちます。[ADR 0003](adr/0003-delete-played-measures.md)および[楽譜ストリーム契約](score-stream-contract.md)を参照してください。再生待機中の巻き戻しは即時に再生を開始します（[ADR 0004](adr/0004-waiting-rewind-starts-immediately.md)）。

## 制約と実行環境
### 仮想MIDI・オーディオデバイスの禁止
Windowsの仮想MIDIドライバ（loopMIDI等）や仮想オーディオデバイス（VB-CABLE等）は一切使用しないこと。

### システム設定と実行範囲
アプリはユーザーのシステム設定を意図的に変更せず、既存の音源ライブラリやパッチなどのメディアを意図的に上書きしないこと。アプリのデータ保存はプロジェクトディレクトリ内とし、通常の処理はローカルサーバープロセスで完結させること。

Kontakt/Hummingbirdの実機検証は通常のWindowsホスト上で行ってよく、Kontaktの直接起動またはプロジェクト内の一時ホストを使用できる。Kontaktが通常動作に伴い独自の設定やキャッシュなどを書き込む可能性は許容し、その書き込み先や影響が完全に特定・隔離されることは要求しない。問題が生じた場合は分離環境への移行を検討すること。

### Windows固有の前提条件
#### 対象VST3パス
`C:\Program Files\Common Files\VST3\Kontakt 8.vst3`

#### ビルド環境
Windows 10/11 が対象です。Visual Studio 2026 Build Tools の MSVC C++ ツールセット、Windows SDK、CMake が必要です。Visual Studio IDE は不要です。Windows SDK 単体ではこのプロジェクトをビルドできません。依存ライブラリが Visual Studio 2026 に対応しない場合は、Visual Studio 2022 Build Tools を使ってください。

#### WebSocketライブラリ
WindowsでOpenSSL依存エラーが出ないよう、TLS不要のローカル専用構成（`ixwebsocket` の `USE_TLS=OFF` 設定、または `Boost.Beast` / `Simple-WebSocket-Server`）を採用すること。

## 楽譜ストリーム、保存と再生
### データモデルと編集規則
  - `ScoreStream` を楽譜データの唯一の更新窓口とすること。正本は `vst-host-server/score_stream.db` のマニフェストとプロジェクトディレクトリ内のアーカイブセグメントで構成し、再生済みの小節も自動削除せず、IDで取得・編集できるようにすること。アーカイブは削除ではなく、同じ `MeasureId` で再取得できる低頻度ストレージとすること。演奏スレッドは再生位置の前後にある有界な先読み分だけをメモリに保持し、曲が長くなってもメモリ使用量が増え続けないようにすること。ディスク容量の上限に近づいた場合はデータを黙って削除せず、`StorageLimitReached` を返して追記を停止すること。
  - 小節は `Measure { id: MeasureId, orderKey, timeSignature, notes, tempoChanges? }` とすること。`tempoChanges` は小節頭からの四分音符基準の分数文字列 `beatOffset` と有限の正値 `bpm` を持つイベント列で、小節内で位置順に適用すること。イベントは小節の長さ未満の位置に限り、同じ位置の重複を拒否すること。新規小節の省略はイベントなし、既存小節の置換での省略は維持、空配列は消去、配列指定は全置換とすること。`MeasureId` は `UUIDv7` とし、新しいIDは `ScoreStream` が生成して編集後も変えないこと。再生順は隣接小節の間に割り当てられる安定した `orderKey` で管理し、IDの生成時刻を再生順として扱わないこと。挿入時は隣接キーの間に新しいキーを割り当て、隙間がなくなった範囲だけを同じトランザクション内で再配置すること。既存の小節IDと相対順序は変えないこと。
  - `BeatOffset` と `BeatDuration` は分子と正の分母で表す四分音符単位の有理数とすること。各ノートは `ScoreNote { beatOffset: BeatOffset, duration: BeatDuration, kind, notation, articulation, velocity? }` とし、ノート単位のIDは持たせないこと。`kind` は `chord` または `singleNote` とし、`notation` はコード記号または音名とオクターブを表す文字列とすること。任意の `velocity` は整数1–127とし、省略時は楽器プロファイルの値を使うこと。MIDIノート番号は楽譜に直接記録しないこと。
  - 共通の位置型を `ScorePosition { measureId, beatOffset: BeatOffset }` とすること。テンポ指定と再生位置の返却に使うこと。楽譜の取得・編集は小節IDを単位とし、ノートIDによる指定は行わないこと。
  - 各小節に正の整数の分子と分母からなる拍子を持たせ、拍子変更を小節ごとに表現すること。小節の長さを四分音符単位で `L = 分子 × 4 ÷ 分母` とすること。ノートは `0 <= beatOffset < L` と `duration > 0` を満たすこと。ノート終端 `beatOffset + duration` は `L` を超えてよい。BPMは正の値とすること。
  - 単音の記譜規約は新規DBのスキーマ作成時に限り、内部の `metadata.single_note_notation` へ `scientific-pitch-v1` として同一トランザクションで保存すること。識別なし、または未知の規約の既存DBへ識別を後付けせず、元のノートとリビジョンを保全して参照を維持すること。このDBでは現在のmapと同名でも単音の追加・挿入・置換を拒否し、保存済み単音の再生計画も `UnsupportedNotation` で拒否すること。コードとテンポは従来の検証を維持すること。旧単音の自動変換、移行API、小節別の規約併存は設けず、外部payloadも変更しないこと。
  - 新しい単音譜面を作成する場合は、既存DBを使用中のプロセスを終了し、既存DBとアーカイブをそのまま保持する。別の新規プロジェクトディレクトリに新しいDBとアーカイブを作成し、科学的音高表記で新しい譜面を入力すること。既存DBの識別情報を手動変更して新規扱いにしたり、既存ノートを自動コピー・補正したりしないこと。
  - 小節線をまたぐ音は、一つのノートとその長さで表すこと。小節ごとに分割せず、小節線では再発音しないこと。再生時は指定された長さの終端でノートを終了すること。
  - テンポ変更は小節データの `tempoChanges` にのみ保存すること。BPMは四分音符を基準とし、小節にイベントがない場合に暗黙のテンポ指示を保存しないこと。
  - 単音記譜の楽譜音高は科学的音高表記と十二平均律の `A4 = 440Hz` を基準とし、`C4` は約261.63Hz、`E3` は約164.81Hzの実音を要求すること。ギターの移調記譜による暗黙のオクターブ移動は行わないこと。Hummingbirdマニュアルの `E1 = MIDI 40` はキー割当表示の換算だけに用い、楽譜音高からNormal Keyの入力番号への対応には流用しないこと。その対応はKontakt上の実音測定で確定すること。単音単独も楽譜音高どおりの発音を確認するまではリリース対象外とすること。コード／単音混在演奏では、加えて同じHummingbirdパッチで単音のNormal Keyとコード／ストラムの実際の発音が音程上整合することを確認し、確認できるまではリリース対象外とすること。
  - 拍子の変更は再生を開始していない小節にだけ適用すること。新しい小節長で全ノートの開始位置を再検証すること。開始位置が範囲外なら拍子変更を含むトランザクション全体を拒否すること。ノート終端の範囲検証、ノートの自動短縮、開始位置の自動移動は行わないこと。再生中のテンポ変更は次の未レンダー位置から適用すること。
  - MCPとAPIのアダプターは同じ `ScoreStream` 操作を呼び出すこと。小節の取得・置換、末尾への追加、任意位置への複数小節の挿入、再生位置の取得、再生開始位置の指定、手動テンポ設定を提供すること。一回の `applyScoreBatch` で小節とその `tempoChanges` を複数小節に適用でき、全変更を一つのトランザクションで適用するか、全て拒否すること。ローカルAPIは `127.0.0.1` のみで待ち受けること。
  - 書き込みは期待するストリームリビジョンを受け取ること。要求の追跡が必要な場合は、サーバーが内部用のUUIDv7を生成し、ログや診断情報に記録すること。クライアントから要求追跡IDを受け取る場合も、楽譜操作のペイロードではなく任意のトランスポートメタデータとして扱い、重複判定や再適用の抑止には使わないこと。再送を安全に行う場合は、クライアントが現在のリビジョンまたは再生状態を取得してから新しい要求を作ること。古い編集で新しいデータを上書きしないため、リビジョン検証は必須とすること。全操作を候補状態に適用した後、ノートの開始位置、正の長さ、未定義の楽譜記号を最終状態に対して検証すること。ノート終端と小節終端の比較は行わないこと。一つでも不正なら全体を拒否し、問題の小節ID、ノート配列の0始まりの位置、理由を返すこと。途中状態だけが不正で最終状態が妥当な一括編集は受理すること。
  - 楽譜編集は小節全体を単位とすること。再生中はまだ再生を開始していない小節だけを置換し、開始済み小節を含む編集要求は全体を拒否すること。小節の挿入位置は現在の再生位置より前に置かないこと。テンポイベントの編集も小節と同じrevision・トランザクションで確定すること。

### 保存容量とアーカイブ
  - 楽譜データは論理的には無期限に保持すること。物理的には、現在の再生範囲と近接範囲をホット領域、過去の確定範囲を読み取り専用のアーカイブセグメントとして管理すること。アーカイブへの移動は削除ではなく、`MeasureId` と順序キーで再取得できる状態を保つこと。
  - アーカイブと先読みキューには個別の有限容量上限と監視値を持たせること。上限超過時は明示的なエラーを返し、古い楽譜を暗黙に削除しないこと。上限の具体的な数値は初期計画では定めず、実装時および負荷検証時に決定すること。

### ストリーム再生と先読み
  - 再生状態は `Playing` と `WaitingForData` で管理すること。起動時は `WaitingForData` とし、保存済み小節を先頭から自動再演奏しないこと。再生中に次の小節データがなくなった場合は `WaitingForData` に移り、新たなノートの開始を待つこと。すでに開始したノートは小節をまたいでも指定された長さを保ち、終端でノートを終了すること。
  - `WaitingForData` 中に追加データを受理したら、必要なMIDI準備後に追加範囲の先頭から自動再開すること。準備中は楽譜位置を保持し、既に鳴っているノートもその分だけ延長して指定された楽譜上の終端まで維持すること。保存済みデータを再生する場合は、MCPまたはAPIで `ScorePosition` を指定し、その位置から再生を開始すること。指定位置より前に始まったノートは再発音しないこと。
  - 再生スレッドはSQLite、アーカイブセグメント、ネットワークを直接操作せず、検証済みの不変な先読みデータを受け取ること。先読みは時間または小節数で上限を持たせ、再生済みの範囲を解放して次の範囲を補充すること。書き込みは単一の順序付きストリームを保つため一か所で直列化し、変更後の先読みデータをまとめて公開すること。
  - アーカイブ済みの小節を編集するときは、既存セグメントを直接変更せず、新しいセグメントを書いてマニフェストを一回のトランザクションで差し替えること。`MeasureId` から現在のセグメントを解決できるインデックスを保持すること。

## VSTホスト、MIDI変換とオーディオ

### バックエンド技術構成
#### 技術スタック
C++20 / CMake / JUCEをFetchContentで取得 / SQLite / WebSocketサーバー (`ws://127.0.0.1:8765`)

### Kontaktホストとオーディオレンダリング
  1. **GUIメッセージループの確保:** KontaktのVST3はWindowsのメッセージループ（`juce::JUCEApplicationBase` のイベントループ）が回っていないと初期化や大容量サンプルのバックグラウンド読み込みが停止するため、コンソールアプリではなく `juce::JUCEApplication` ベースのイベントループを回すこと。
  2. **初回セットアップ用ウィンドウモード:** コマンドライン引数 `--gui` を付けて起動した時だけ Kontakt のエディタウィンドウ（`createEditor()`）を表示し、ユーザーが手動で Prominy Hummingbird（`.nki`）をロードして、WebSocket経由またはウィンドウ閉鎖時に上記の安全な保存条件のもとで `./hummingbird_state.bin` へ保存できるようにすること。
  3. **通常ヘッドレスモード:** 引数なしで起動した際はウィンドウを一切表示せず、上記の回復確認を通過し、起動時に `./hummingbird_state.bin` が存在すれば `setStateInformation()` で自動復元すること。
  4. **オーディオレンダリング:**
     - サンプルレート: `48000Hz` / バッファサイズ: `512 samples`
     - OSのオーディオデバイスは開かず、Windowsの高精度タイマーで駆動する専用レンダースレッドから `plugin->processBlock(buffer, midiBuffer)` を呼び出すこと。48kHzで512サンプル単位の処理周期を維持し、JUCEのメッセージループやネットワーク待ちでレンダーを塞がないこと。例外として、上記条件を満たす停止中の状態取得時だけ `processBlock` を一時停止できる。
     - 状態取得中もレンダースレッドは512サンプル単位の無音PCMを生成し、サンプル位置を通常どおり進めること。楽譜の再生位置は `Stopped` のままとし、取得後は次のPCM位置からプラグインのレンダーを再開すること。送信キューでの破棄は通常どおり監視し、欠落を状態取得による再生位置の進行と取り違えないこと。
     - レンダースレッドからWebSocket送信を直接行わないこと。単調増加するサンプル位置とステレオPCMデータ（Float32 Interleaved）を有限容量のキューに渡し、別スレッドからバイナリフレームで送信すること。キューが満杯の場合は最古の未送信ブロックを破棄し、破棄数を監視情報に記録して、レンダースレッドを止めないこと。
  5. **WebSocket JSONコマンド対応:**
     - MCPとAPIからの楽譜操作を自動演奏の主要な制御手段とすること。
     - `{"type": "saveState"}` で現在のVST3ステートを `./hummingbird_state.bin` に保存すること。

### 楽譜からMIDIへの変換と実機検証
#### Hummingbirdの変換とリリース条件
- `vst-host-server/instruments/hummingbird.yaml` にHummingbird用プロファイルを定義すること。コード名は論理アクションIDへ対応させること。単音の楽譜音高はアダプターで実音測定済みの対応に従ってMIDI入力番号へ変換し、単音楽器のNormal Keyで発音すること。論理アクションはコードと単音楽器の選択を行い、`articulation` は発音トリガーを選ぶ。両者から、順序付きMIDIアクションを生成すること。キースイッチ、ノート、CCを区別して扱うこと。対応していない記譜やアクションは推測せず、明示的なエラーを返すこと。
- MIDI発音のNoteOnにはイベント単位の `velocity` を使い、省略時はHummingbirdプロファイルの値（現在100）を使うこと。キースイッチなどイベントの発音トリガー以外のNoteOnはプロファイル値を維持すること。
- Hummingbirdのコード楽器では、コード選択後に一つのNormal Key、Strum Key、またはArpeggio Keyで発音をトリガーする。Strum Key一回が一回のストロークとなる。単音楽器ではStrum Keyが同じ音の再トリガーになるため、コード楽器以外にはストラム記譜を公開しないこと。
- 単音記譜は `{ kind: "singleNote", notation: "C4" }` のように楽譜音高を表し、articulationに対応する単音Instrument Selectキーを選んでからNormal Keyで発音すること。既定キーは `normal` = E1/MIDI 40、`legatoSlide` = C0/MIDI 24、`hammerOn` / `pullOff` = D1/MIDI 38（公式マニュアルp.18、キー番号はp.132の対応表から換算）。選択キーとNormal Keyには小さな時間差を付けること。楽譜音高と入力番号の対応および対応音域はプロファイルに記録し、キーラベルや標準MIDI音高の換算だけから推定しないこと。未確認のオクターブ補正は実装しないこと。コードと単音はリリース条件を満たした範囲で同じ楽譜に混在できること。キー割当はKontakt上で変更できるため、実際の設定を優先すること。単音奏法はプロファイルで確認できたものだけを公開すること。
- `ScoreNote` の `articulation` はコードの発音トリガー選択と単音の奏法を表す。単音の `normal`、`legatoSlide`、`hammerOn`、`pullOff` はNormal Keyを使い、接続奏法は直前の単音を次音の開始後も保持する。接続先が一意でない場合、単音以外への指定、重なりのない接続は拒否する。ストラム奏法はコードにだけ適用し、単音にストラム奏法を指定するなど、記譜と奏法の組み合わせが不正なら拒否すること。ストラムパターンは拍位置と奏法を持つ複数の `ScoreNote` として表し、VSTに未確認のパターン再生機能を仮定しないこと。Hummingbirdの自動ストローク方向はホストの再生位置情報が必要なため、初期実装では方向を明示するStrum Keyを使うこと。自動方向を使う場合は、再生中のTransport状態と拍位置をVSTへ渡すこと。
- Hummingbirdの入力順は、楽器またはコードの選択、既定のコード形状キーまたは設定済みUser Chordの選択、発音トリガーとすること。コード段階間隔は10 msを運用値として選択する。今回の聴取ではgapごとの音声差を確認できなかったための判断であり、全条件で実機確認された最短値やマニュアル上の時間差の最小値を証明しない。単音用段階間隔50 msは独立して維持する。根拠と未確認範囲は[Issue #100の判断記録](verification/issue-100-chord-stage-gap-decision.md)を参照すること。楽譜には任意のフレット形状を設けず、Hummingbird側で選択できるコード形状だけを扱うこと。
- コード再生はHybridに固定し、起動時にCC #24へ0を送ること。ストローク速度や弦ごとの設定は変更しないこと。
- HummingbirdのAuto SustainはNoteOff後も次のNoteOnまたはHold/Stop Keyまで音を伸ばす。楽譜の `duration` と一致させるため、初期実装ではCC #54でAuto Sustainを無効にすること。マニュアル133ページは0–63をON、64–127をOFFと記載している。対象設定で無効値とNoteOffの動作をKontaktで確認し、検証済み値をプロファイルに記録すること。これを有効にする場合は、各ノート終端で音を止める方法を別途検証すること。
- 初回はHummingbird用の固定プロファイルを一つだけ実装し、利用者がキーやCCの割り当てを編集する機能は提供しないこと。楽譜の形式は楽器固有のMIDI値から分離し、将来のVST追加ではプロファイルで対応すること。複数のVSTに共通する抽象ホストは、実際に2種類目を追加するときまで作らないこと。同梱profileで公開するコード／奏法は、履歴記録にあるC/G認識、shape 1、down-strumに限定すること。コード用のMIDI段階間隔は10 msを運用値とするが、今回の聴取結果から最短値や音響上の安全性を一般化しないこと。単音用段階間隔は50 msのまま独立させること。これは他のコード、shape、奏法への新たな実機検証を意味しないこと。
- 実際のキー割り当て、Code/User Chordの選択、CC #54によるAuto Sustainの無効化値、単音の楽譜音高と実音高の対応、および単音とコード／ストラムのピッチ整合は、リリース前に実際のKontakt/Hummingbirdで検証すること。未確認の割り当てや値は推測・創作せず、実機で確認した値だけを確定すること。
- 単音の音高検証では、使用する保存状態・チューニング／移調設定・奏法・入力番号・測定条件・音高判定方法と許容差を記録すること。既知周波数の信号でサンプルレート解釈と解析を確認し、先行音のない孤立単音を複数回測定すること。公開する音域・奏法の対応を確認し、一部のキーの結果だけから全域へ一定のオクターブ補正を外挿しないこと。最大スペクトルピークや非ゼロRMSだけでは音高確認済みとせず、倍音系列と時間波形の周期などからオクターブの曖昧さを検討し、判定不能な音は未確認のままとすること。コード／単音混在演奏ではコードの転回形とオクターブ配置を考慮し、最低成分の一致だけで整合を判断しないこと。
- 実機検証は外部のセットアップ／リリースゲートとし、アプリの実行時強制にはしないこと。プラグインや保存状態のフィンガープリント検出、アプリ内の検証フラグ、起動時プロンプト、状態のハッシュ化は行わないこと。運用者がプラグイン状態を手動変更した後の再検証を担い、実行時は保存済みプラグイン状態を信頼すること。
- 未対応の構成は運用上の対象外とすること。能力の検証が未完了または失敗した場合は、影響する機能だけを運用上のリリース対象から外すこと。単音の楽譜音高と実音高の対応が未確認なら単音単独とコード／単音混在演奏を対象外とし、発音の有無だけを確認した単音を検証済みモードとして扱わないこと。単音の対応が確認済みでもコードとのピッチ整合が未確認ならコード／単音混在演奏は対象外とすること。独立に検証済みのコード演奏などは利用可能なままにできること。

#### YAMLプロファイルの基本構造
`notationMappings.chords` はコード記号を論理アクションIDへ対応させること。楽譜入力で `kind: "singleNote"` を指定したノートは `logicalActions.singleNote` を直接使う。`logicalActions` はコードや単音楽器の選択を指定し、`articulations` はコードと単音に共通する発音トリガーを選ぶ。トリガーは `logicalActions` に重ねて定義せず、アダプターは選択とトリガーを順番にMIDIメッセージへ展開すること。単音の `notation` は楽譜音高を記録し、アダプターが実音測定済みの対応でMIDI入力番号へ変換する。以下のキーマップはマニュアルに記載された既定値を示し、単音の楽譜音高と入力番号の対応は未確定のため掲載しない。Strum KeyのMIDIノート番号はキーラベルから換算している。各キーはカスタマイズできるため、実際のKontakt設定に合わせて確認すること。

`chordSelection.method` は `instrumentSelectKey` または `chordRecognition` とすること。後者では `midiNotes` に設定済みのコード認識入力を記録すること。山括弧で囲んだ値は実際のプロファイルを作るときに置き換えること。

`midi.singleNoteMappings` は科学的音高表記の文字列から、実音測定済みのMIDI入力番号（0–127）への明示mapとすること。記載した表記だけをcapabilitiesへ公開し、連続音域、異名同音、キーラベルからの推測展開やオクターブ補正は行わないこと。空mapは単音未対応を意味し、測定候補値は公開mapへ追加しないこと。

```yaml
schemaVersion: 2
instrumentId: hummingbird
midi:
  channel: "<configured MIDI channel>"
  singleNoteMappings: {} # Score-pitch mapping is not yet verified.
  chordShapeKeys:
    shape1: 113 # F7, root string 6
    shape2: 114 # F#7, root string 5
    shape3: 115 # G7, root string 4
    shape4: 116 # G#7, root string 3
    shape5: 117 # A7, root string 2
  strumKeys:
    fullDown: 48 # C2
    fullUp: 49 # C#2
    muteDown: 50 # D2
    muteUp: 51 # D#2
    lowerStringsDown: 54 # F#2
    lowerStringsUp: 56 # G#2
    upperStringsDown: 58 # A#2
    upperStringsUp: 61 # C#3
  controllers:
    forcedShapeSelect: 53
    strokeDirection: 58
    strokeResolution: 57
    autoSustain: 54
  controllerValues:
    autoSustainOff: "<verified CC value>"

notationMappings:
  chords:
    "<chord-symbol>": "<logical-action-id>"

logicalActions:
  "<logical-action-id>":
    chordSelection:
      method: instrumentSelectKey
      midiNotes: ["<configured key>"]
    shapeSelection:
      method: keySwitch
      midiNote: "<configured chord-shape key>"
  singleNote:
    instrumentSelection:
      method: instrumentSelectKey
      midiNote: 40 # E1, single note without legato

articulations:
  normal:
    trigger: normalKey
  legatoSlide:
    trigger: normalKey
    selectionKey: 24 # C0, single legato slide
  hammerOn:
    trigger: normalKey
    selectionKey: 38 # D1, hammer-on & pull-off / trill
  pullOff:
    trigger: normalKey
    selectionKey: 38
  strumDown:
    triggerKey: fullDown
  strumUp:
    triggerKey: fullUp
  mutedStrumDown:
    triggerKey: muteDown
  mutedStrumUp:
    triggerKey: muteUp
  lowerStringsDown:
    triggerKey: lowerStringsDown
  lowerStringsUp:
    triggerKey: lowerStringsUp
  upperStringsDown:
    triggerKey: upperStringsDown
  upperStringsUp:
    triggerKey: upperStringsUp
```

`logicalActions` にあるコマンドは選択、形状選択、発音の順に実行し、同一時刻での実行は下記の実機比較で確認された場合に限ること。単音ではarticulationに対応するInstrument Selectキーを選んでからNormal Keyを送ること。legatoSlide、hammerOn、pullOffは次の単音に適用し、通常のNormal Keyの重なりで接続する。アフタータッチを送らない。コードと単音は同じ楽譜で混在できる。キースイッチと発音トリガーには同じMIDIチャンネルを使うこと。HummingbirdのInstrument Select、Strum Key、コード形状キーは変更できるため、プロファイルはKontakt側の設定と一致させること。コード形状キーをCC #53で選ぶ場合は、その選択が後続ノートにも残るため、設定を明示的に解除または更新すること。自動ストローク方向を使う場合はCC #58で方向モードを設定し、CC #57で拍位置の分解能を設定すること。

Strum Keyの既定値は、C2が全弦ダウン、C#2が全弦アップ、D2とD#2が消音ストローク、F#2とG#2が低音弦、A#2とC#3が高音弦である。消音ストロークは弦4–6を消音し、弦1–3を停止する。低音弦キーは弦4–6を鳴らし、弦1–3を止めず再発音もしない。高音弦キーは弦1–3を鳴らし、弦4–6を止めず再発音もしない。コード形状キーはF7からA7までの5つで、弦6から弦2をルートとする形状を選ぶ。

これらの既定値と入力順は、[Prominy Hummingbird User Manual](https://prominy.com/data/pdf/manual/en/Hummingbird/Hummingbird_user_manual.pdf) の16、18、20、22、25–26、34–38、40–41、49–54ページに基づく。弦番号は1が最高音、6が最低音である。マニュアルはStrum Keyを音名で示し、ストラムキーのMIDI番号はそのキーラベルから換算している。換算はマニュアルに記載されたE1 = 40、F7 = 113の対応に合わせる。このキー割当表示ではC-2がMIDI 0となるが、楽譜音高の科学的音高表記とは別であり、Normal Keyの実音高を保証しない。コード形状キーのMIDI番号はマニュアルに明記されている。

コードの選択入力や各User Chordの対応値は、マニュアルの図表とKontakt上の設定を確認してから埋めること。Hummingbirdマニュアルのコード形状表は図として掲載されているため、未確認の形状を推測しないこと。参照する論理アクションIDはすべて `logicalActions` に定義すること。

### プラグイン状態の安全な保存
- 保存は `Stopped` のときだけ受理すること。`Playing`、`Paused`、`WaitingForData` は `PluginStateNotStopped` で拒否すること。状態名だけでは停止処理の完了を意味しないため、停止要求の処理済みreceipt、ホストが管理する全ノートの終了、発音する未処理MIDIの消化を確認すること。起動時の `WaitingForData` から保存する場合も、まず停止を要求すること。通常終了時の `vp run serve` は利用者が事前にUIでStopを押さなくてもホストが停止を要求し、停止完了後に保存すること。
- プラグイン出力の無音・非有限値の観測は保存条件にしないこと。出力に音や残響があっても、処理済み停止receipt、停止中の処理状態、状態ファイルの妥当性、排他制御など他の条件を満たせば保存できること。停止状態は残響、任意のプラグイン内部状態、エディタ上のユーザー操作、未発音の遅延音や将来の発音がないことを保証しない。ユーザーはパッチ読込や演奏などの操作を終えてから停止・保存し、状態取得が完了するまでプラグインを操作しないこと。未送信音声キューやブラウザー内の音声の消費完了も保証しないこと。
- 保存の受理、停止完了の再確認、状態取得中の排他を、再生制御、直接MIDIおよびプラグイン状態を変更するコマンドと競合しないよう直列化すること。先に受け付けた直接MIDIや状態変更を完了または取り消してから、受理時に `Stopped` と停止処理完了を再確認し、次のブロックとの境界で `processBlock` の完了を待ってから、メッセージスレッドで `getStateInformation()` を呼ぶこと。取得と `processBlock` は並行させないこと。停止または処理状態が未確定なら `PluginStateBusy`、レンダー失敗など確認不能なら `PluginStateUnavailable` で保存を拒否すること。受理後、取得が終わるまでは再生開始、すべての直接MIDI（NoteOff、CC、キースイッチを含む）および状態変更コマンドを `PluginStateBusy` で拒否し、取得終了後にレンダーを再開すること。取得中に失敗しても、取得が実際に戻るまで排他を解除しないこと。
- 取得した状態のファイル書き込みは取得後に別スレッドで行い、レンダーやメッセージループをディスク待ちで塞がないこと。書き込み完了までは別の保存を `PluginStateBusy` で拒否すること。保存成功は書き込みと対象ファイルへの配置完了を確認してから返すこと。保存中の終了もこの完了または失敗を処理すること。
- 初回保存を含め、対象パスへの新状態の配置前に回復記録をプロジェクト内へ保存し、その書き込み完了を確認すること。記録には旧対象の有無、対象・新状態の絶対パス、既存対象がある場合のバックアップの絶対パスを含め、初回保存ではバックアップなしと明記すること。記録できなければ配置しないこと。失敗やプロセス中断でも未解決の記録が次回起動時に検出され、対象がないことだけで真の初回と判定されないこと。
- 既存の状態ファイルを置換する場合は、同一ボリューム内の一意で未使用のバックアップパスを指定して `ReplaceFileW` を使用すること。新状態は別の一時ファイルへ書き終えてから配置し、既存バックアップを上書きしないこと。[Microsoftの契約](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-replacefilew)では1176と1177で残存パスが異なるため、失敗を「元のパスが必ず維持される」と解釈しないこと。
- 書き込み・置換失敗時は旧内容の保全を優先し、対象と関連ファイルの所在・内容を確認して必要な復旧を試みること。元の対象パスに旧内容が維持または復元されたことを確認できた場合も、保存自体は `PluginStateError` として失敗を返すこと。復旧が失敗した場合、または旧内容の保全・復元を確認できない場合は専用エラー `PluginStateRecoveryRequired` とし、成功や通常の保存失敗として扱わないこと。旧対象がなかった初回保存の失敗は、対象が作成されなかったことを確認できれば `PluginStateError` とし、配置結果が不明なら `PluginStateRecoveryRequired` とすること。
- 復旧不能・未確認時は、残存する対象、旧内容のバックアップ、新状態の一時ファイルおよび回復記録を保持し、自動クリーンアップ・自動再試行・追加の保存による上書きを行わないこと。GUIとMCP/WebSocketのエラー情報に、対象・バックアップ・新状態・回復記録の絶対パス、各パスの確認結果（存在・欠落・確認不能）、書き込み・置換・復旧それぞれの失敗段階と取得できたOSエラーを示すこと。GUIを閉じず、保持ファイルの保全と手動復旧・確認が必要な旨を案内すること。通常の保存再試行は復旧問題が明示的に解決された後にのみ許可すること。
- 回復記録を解決済みにするのは、保存成功を確認した後、旧内容の復旧・確認が完了した後、または初回保存で対象が作成されなかったことと関連ファイルの状態を確認した後だけとすること。記録の更新や回復用ファイルの後始末に失敗した場合も、未解決の情報を黙って捨てず、保持したパスと失敗を通知すること。
- 起動時は通常の状態復元より先に未解決の回復記録や対応するバックアップ・一時ファイルを確認すること。対象が欠落・読取不能、または保存結果が不明な場合は `PluginStateRecoveryRequired` を通知し、初回起動とみなして無言で初期状態を採用・保存したり、回復候補を自動削除・選択したりしないこと。GUIなしでも診断を出して通常起動を中止すること。回復情報のない真の初回セットアップとは区別すること。
- この保全・復旧契約は、アプリが回復可能な旧内容を意図的に破棄しないことと、復旧失敗・不明を明示することを要求する。元パスへの復元や、ディスク障害・電源断・外部プロセスによる変更まで含む完全なデータ保全は保証しないこと。バックアップ名を指定しただけで保全成功と判定しないこと。
- MCPとWebSocketの保存応答は同じ成功・エラー意味を持つこと。通信切断や応答待ちのタイムアウトは保存失敗の証明ではなく、結果不明として扱うこと。取得のタイムアウトであっても実行中のプラグイン呼び出しを強制終了せず、その復帰までは再生開始を拒否すること。再試行は現在の停止完了状態を再確認してから行うこと。
- GUI閉鎖時は同じ保存条件を適用し、保存成功後に閉じること。拒否または保存失敗時はエディタを開いたまま理由を表示し、復旧問題がなければ停止完了の確認後に再試行できること。`PluginStateRecoveryRequired` の場合は上記の回復案内を優先すること。保存失敗を黙って無視したり、既存の状態ファイルを破棄したりしないこと。
- `--gui` 単独でも、ホストのGUIに停止操作と保存状態の表示・再試行操作を用意すること。パッチの操作を終えたユーザーが停止を選ぶと、APIや再生UIなしで通常の停止処理を経て `Stopped` に移行する。再生ランタイムがない場合もホスト側で同じ停止状態と保存判定を提供すること。「停止処理中」「保存可能」または失敗理由を表示し、停止完了後にユーザーが閉鎖または再試行を選んで保存すること。確認できない・保存できない場合はウィンドウを維持し、上記の復旧・再試行条件に従うこと。
- 状態保存のテストでは、停止以外の拒否、処理済みstop receipt前の保存拒否、停止後に非ゼロ出力でも保存できること、取得と再生開始・非発音のCCやキースイッチを含む直接MIDI・状態変更コマンドの競合、先行コマンドの完了後の再判定、遅い取得・書き込み中のPCM位置、書き込み失敗時の旧内容保全と復旧、GUI閉鎖失敗、通信切断とタイムアウトを検証すること。通常終了時の制御入力が停止を要求し、receipt確認後に保存成功すること、停止・保存失敗時に直前の有効な状態ファイルを保持することを合成データと障害注入で検証すること。1176・1177相当の残存状態、復旧失敗・確認不能、回復用ファイルの保持と通知、未解決状態での再保存拒否・再起動時の無言初期化防止も検証すること。初回保存も回復記録の保存失敗時に配置されないこと、記録後の配置前・配置中・配置後の未解決のままの中断や失敗を次回起動で検出できることを検証すること。実プラグインの並行安全性や取得時間は仮定しないこと。

## MCP/APIコマンドと検証契約
### コマンド契約
MCPとローカルAPIは同じ型付きコマンドを公開し、`ScoreStream` とテンポマップの操作を呼び出すこと。外部入力はアダプターで型と範囲を検証してから渡し、書き込み成功時は対象データの新しいリビジョンを返すこと。

### 参照
`getPlaybackStatus()` は再生状態、再生位置、`ScoreStream` のリビジョン、未解除の致命的な非同期再生エラー `lastError`、有限件数の回復可能な `warnings` 履歴を返す。`listMeasures` は `orderKey` の排他的カーソルの前後、または全譜面の1始まり番号から楽譜順に範囲を返す。各小節の全譜面番号と同一スナップショットのrevision、総数を含める。`listMemoWindow` は更新日時順の有界なメモ範囲と全譜面番号を返す。メタデータのみの読取りと、表示範囲外から継続するノートの読取りもサポートする。具体的な引数と結果は[読取り契約](score-stream-contract.md#読取りテンポ再生コマンド)に従う。`getMeasure(measureId)` は指定小節の拍子、ノート、テンポイベントを取得する。`getNotationCapabilities()` は利用可能なコード記号、単音記譜の音域、奏法を返すこと。MIDIノート番号などの楽器固有値は記譜能力として公開しないこと。テンポマップ専用の `getTempoMap`、`updateTempoMap`、`applyScoreTempoBatch` は公開せず、テンポイベントは `applyScoreBatch` の小節データで読み書きすること。

### 楽譜編集
`applyScoreBatch(operations, expectedRevision, memo?)` は複数の `measureId` を対象とする操作を一括適用する。
- 任意のcommand-level `memo` はMarkdown文字列とし、追加・挿入・置換で影響を受ける小節のうち再生順で最初の一小節に保存する。省略は既存値を保持し、非空文字列は置換、空文字列は消去とする。小節への影響がない要求は拒否し、メモの変更は小節の `updatedAt` と一括操作のrevision/transactionに含める。過去メモの履歴は保持しない。生成メモには元プロンプトと簡潔な結果・判断理由を含められるが、逐語的な内部思考過程は保存しない。
- `appendMeasures([{timeSignature, notes}...])` は複数小節を末尾に追加する。`ScoreStream` が小節IDと順序キーを割り当てる。
- `insertMeasuresBefore(beforeMeasureId, measures)` は既存の `beforeMeasureId` の開始位置に、空でない小節配列を挿入する。各小節は `{timeSignature, notes}` とし、配列の順序を再生順にする。`beforeMeasureId` が存在しない場合は全体を拒否する。再生中は挿入位置を現在の再生位置より前に置かないこと。`ScoreStream` が新しいUUIDv7と順序キーを割り当て、隣接キーの間に挿入できない場合だけ対象範囲を同じトランザクション内で再配置すること。既存の小節ID、ノート、相対順序は維持する。先頭への挿入は先頭小節IDを指定すること。末尾への追加には `appendMeasures` を使うこと。
- `insertMeasuresBefore` は `expectedRevision` で保護する。要求の応答を受信できずに再送する場合も、クライアントが状態を取得してから新しいリビジョンで要求を作ること。
- `replaceMeasureRange(firstMeasureId, measureCount, replacementMeasures)` は指定範囲の小節全体を置換する。`firstMeasureId` を再生順で解決し、その小節から連続する既存小節を選ぶ。各置換データは `{timeSignature, notes}` とし、配列の長さは `measureCount` と一致させる。`measureCount` は正の整数とする。小節が存在しない場合や件数が合わない場合は全体を拒否する。
- 範囲置換では各小節のIDと順序キーを維持する。範囲の挿入、削除、並べ替えには使わない。
- `deleteMeasureRange(firstMeasureId, measureCount)` は連続範囲を削除し、削除IDと新revisionを返す。現行の対応状態は冒頭の注記を参照する。削除小節に始まるノートとテンポ点を除き、残るID・順序・テンポ点の結び付きと先行ノートの長さを維持する。Stoppedではアーカイブや全小節も削除できる。削除後の候補検証、譜面とテンポの原子性、停止位置の修正を行い、削除確認はクライアントに委ねる。
- 単一小節の編集にも `replaceMeasureRange` を `measureCount: 1` で使う。ノート単位の取得・追加・更新・削除コマンドや、拍子だけを変更するコマンドは設けない。
- バッチ内の操作を記載順に候補状態へ適用する。全操作の完了後、影響を受ける全小節のノート開始位置と正の長さを最終状態で検証する。ノート終端は小節境界を越えてよい。中間状態だけが不正で最終状態が妥当な場合は拒否しない。
- 最終状態が不正な場合、再生を開始した小節を置換する場合、または再生済み位置より前に挿入する場合は、バッチ全体を拒否する。問題の小節ID、ノート配列の0始まりの位置、理由を返す。

### 送信する楽譜のJSON形式
WebSocket APIのコマンドは `type` で識別し、MCPには同じコマンド引数を渡すこと。次の例は `insertMeasuresBefore` で既存小節の前に小節を挿入する要求を表す。

```json
{
  "type": "applyScoreBatch",
  "expectedRevision": 42,
  "operations": [
    {
      "op": "insertMeasuresBefore",
      "beforeMeasureId": "01900000-0000-7000-8000-000000000001",
      "measures": [
        {
          "timeSignature": "4/4",
          "notes": [
            { "beatOffset": "0/1", "duration": "1/8", "kind": "chord", "notation": "C", "articulation": "strumDown" },
            { "beatOffset": "1/2", "duration": "1/2", "kind": "singleNote", "notation": "E4", "articulation": "normal" },
            { "beatOffset": "1/1", "duration": "1/8", "kind": "chord", "notation": "C", "articulation": "strumUp" },
            { "beatOffset": "3/2", "duration": "1/2", "kind": "singleNote", "notation": "G4", "articulation": "normal" },
            { "beatOffset": "2/1", "duration": "1/8", "kind": "chord", "notation": "C", "articulation": "strumDown" },
            { "beatOffset": "5/2", "duration": "1/2", "kind": "singleNote", "notation": "A4", "articulation": "normal" },
            { "beatOffset": "11/4", "duration": "1/8", "kind": "chord", "notation": "C", "articulation": "mutedStrumDown" },
            { "beatOffset": "3/1", "duration": "1/8", "kind": "chord", "notation": "C", "articulation": "strumUp" },
            { "beatOffset": "7/2", "duration": "1/2", "kind": "singleNote", "notation": "G4", "articulation": "normal" }
          ]
        },
        {
          "timeSignature": "4/4",
          "notes": [
            { "beatOffset": "0/1", "duration": "1/8", "kind": "chord", "notation": "Am", "articulation": "strumDown" },
            { "beatOffset": "1/2", "duration": "1/2", "kind": "singleNote", "notation": "C5", "articulation": "normal" },
            { "beatOffset": "5/4", "duration": "1/8", "kind": "chord", "notation": "Am", "articulation": "strumUp" },
            { "beatOffset": "7/4", "duration": "1/4", "kind": "singleNote", "notation": "B4", "articulation": "normal" },
            { "beatOffset": "9/4", "duration": "1/8", "kind": "chord", "notation": "Am", "articulation": "mutedStrumDown" },
            { "beatOffset": "5/2", "duration": "1/8", "kind": "chord", "notation": "Am", "articulation": "strumDown" },
            { "beatOffset": "3/1", "duration": "1/2", "kind": "singleNote", "notation": "A4", "articulation": "normal" },
            { "beatOffset": "7/2", "duration": "1/8", "kind": "chord", "notation": "Am", "articulation": "strumUp" }
          ]
        },
        {
          "timeSignature": "4/4",
          "notes": [
            { "beatOffset": "0/1", "duration": "1/2", "kind": "singleNote", "notation": "A4", "articulation": "normal" },
            { "beatOffset": "3/4", "duration": "1/8", "kind": "chord", "notation": "F", "articulation": "strumDown" },
            { "beatOffset": "3/2", "duration": "1/2", "kind": "singleNote", "notation": "C5", "articulation": "normal" },
            { "beatOffset": "2/1", "duration": "1/8", "kind": "chord", "notation": "F", "articulation": "strumUp" },
            { "beatOffset": "5/2", "duration": "1/2", "kind": "singleNote", "notation": "A4", "articulation": "normal" },
            { "beatOffset": "13/4", "duration": "1/8", "kind": "chord", "notation": "F", "articulation": "mutedStrumDown" },
            { "beatOffset": "7/2", "duration": "1/8", "kind": "chord", "notation": "F", "articulation": "strumDown" },
            { "beatOffset": "15/4", "duration": "1/4", "kind": "singleNote", "notation": "G4", "articulation": "normal" }
          ]
        },
        {
          "timeSignature": "4/4",
          "notes": [
            { "beatOffset": "0/1", "duration": "1/8", "kind": "chord", "notation": "G", "articulation": "strumDown" },
            { "beatOffset": "1/2", "duration": "1/2", "kind": "singleNote", "notation": "B4", "articulation": "normal" },
            { "beatOffset": "3/2", "duration": "1/8", "kind": "chord", "notation": "G", "articulation": "strumUp" },
            { "beatOffset": "2/1", "duration": "1/2", "kind": "singleNote", "notation": "D5", "articulation": "normal" },
            { "beatOffset": "11/4", "duration": "1/8", "kind": "chord", "notation": "G", "articulation": "mutedStrumDown" },
            { "beatOffset": "3/1", "duration": "1/8", "kind": "chord", "notation": "G", "articulation": "strumDown" },
            { "beatOffset": "13/4", "duration": "1/4", "kind": "singleNote", "notation": "B4", "articulation": "normal" },
            { "beatOffset": "15/4", "duration": "1/8", "kind": "singleNote", "notation": "C5", "articulation": "normal" }
          ]
        }
      ]
    }
  ]
}
```

小節データには `MeasureId` と `orderKey` を含めないこと。追加・挿入時は `ScoreStream` が割り当て、応答と `getMeasure` の結果に含めること。`replaceMeasureRange` では先頭小節ID、小節数、同じ件数の完成形配列を送ること。JSONの拍位置、長さ、拍子は `"1/2"`、`"1/8"`、`"4/4"` のような分数文字列で表すこと。ノートは `kind` と `notation` を持ち、`kind` が `chord` なら `notation` はコード記号、`singleNote` なら音名とオクターブとすること。`articulation` は選択したプロファイルのキーを指定すること。任意の `velocity` は整数1–127で指定し、省略時は楽器プロファイルの値を使うこと。楽譜データにMIDIノート番号を含めないこと。要求追跡IDは楽譜操作のペイロードに含めず、必要な場合だけ任意のトランスポートメタデータとして扱うこと。このJSON例は、`C | Am | F | G` のストラムと単音を組み合わせたソロギターの要求例である。コード記号と奏法のMIDI対応は、HummingbirdプロファイルとKontakt上の設定を確認してから確定すること。

### テンポ
`applyScoreBatch(operations, expectedRevision, memo?)` は小節のノートと `tempoChanges` を一体として保存する。新規小節で `tempoChanges` を省略するとイベントなし、置換での省略は既存イベントを維持し、空配列は消去、配列は全置換とする。`setPlaybackTempo(bpm, expectedRevision)` は現在テンポだけを変更する一時的な操作であり、楽譜やrevisionを変更しない。

### 再生
再生状態は `Playing`、`Paused`、`Stopped`、`WaitingForData` とすること。

- `startPlayback(position)` は保存済みストリームの指定位置から再生を開始する。指定位置より前に始まったノートは再発音せず、指定位置以降に始まるノートを先頭から再生すること。
- `pausePlayback()` は再生位置と現在鳴っているノートを保持して停止する。再開時は新しいノートを再発音せず、位置をまたぐノートの残りの演奏時間だけを維持すること。
- `resumePlayback()` は `Paused` の位置から再開すること。`Paused` 以外の状態では要求を拒否すること。
- `stopPlayback()` は再生位置を先頭の有効な `ScorePosition` に戻し、鳴っているノートを終了して `Stopped` にすること。
- `skipPlayback(direction, measureCount)` は現在位置を前後の小節へ移動する。`direction` は `previous` または `next`、`measureCount` は `1`、`4`、`8` とすること。境界を越える場合は先頭または末尾にクランプすること。
- スキップ時に再生中のノートを終了し、移動先以降に始まるノートを再生すること。移動先より前に始まったノートは再発音しないこと。`Playing` は再生を継続し、`Paused` は `Paused` を維持し、`Stopped` は `Stopped` を維持すること。`WaitingForData` 中の前方向スキップは待機を維持し、後方向スキップは追記を待たずに移動先から `Playing` を開始すること。
- `Playing` 中の前方スキップで指定数分の移動先が譜面末尾より先になる場合は、末尾へクランプして直ちに `WaitingForData` に移ること。末尾ちょうどへの移動では再生を続け、末尾の小節を再演奏しないこと。末尾待機中の前方スキップは待機位置を変えず、追記後は最初の追加小節から自動再開すること。追記による自動再開は常時有効とし、設定を追加しないこと。
- 通常の追記で `WaitingForData` から再開する場合は、追加受理後に再生エンジンが自動で開始するため、別の再生コマンドを要求しないこと。
- ホスト起動時の現在テンポは120 BPMとする。手動操作 `setPlaybackTempo(bpm, expectedRevision)` は次の未レンダー位置から現在テンポだけを変え、保存譜面、テンポイベント、revisionを変更しない。古い `expectedRevision` は拒否し、MCPとAPIは同じ検証を使うこと。
- 現在テンポは実際に通過したイベントで変わる。停止・再開・シーク・スキップは現在値を保ち、飛ばしたイベントを適用しない。移動先より前のイベントからテンポを再構成せず、移動先ちょうどのイベントは適用する。再起動時は120 BPMへ戻る。
- 保存時は記録されたイベントを含む意図した通し再生を検証する。手動テンポ変更は提案BPM、開始・移動時は実際の現在テンポを起点に移動先以降を検証する。競合した場合は該当操作だけを拒否し、保存譜面は変更・無効化しない。
- 再生中の手動テンポ変更で次音までの時間が楽器選択の先行時間より短くなる場合は、安全チェックや選択待ちを短縮せず、不足分だけ準備時間を追加すること。その間は受理済みの次の未レンダー位置で楽譜時間を保持し、保持中ノートの終了も同じ時間だけ延長すること。準備中の再変更では初回開始用の先行時間全体を積み増さず、残りの準備時間と新しい計画に必要な不足分だけを使うこと。

### 再生準備と演奏可能性の検証
- MIDI選択・形状・発音に必要な準備を、実際のプロファイルとMIDIアクションから一貫して計算し、開始・シーク、待機後の追記再開、再生中の変更、通常の先読み窓切替に適用すること。通常の窓切替では境界より前に必要な準備を行い、楽譜位置や音価を変えないこと。ストレージ遅延などで計画が間に合わない場合は、不完全なMIDIを送らず楽譜位置を進めないこと。例外時の無音や遅延はあり得る。
- 追加・挿入・置換とテンポ変更は、編集後の楽譜全体について現在の演奏プロファイルで確定できるMIDI選択シーケンスや同一キーの競合を、小節・先読み窓の境界も含めて検証すること。競合が残る候補状態は全体を拒否し、音符の移動・削除、選択時間の短縮や未検証の選択操作の省略・共有を自動で行わないこと。必要なプロファイルがない場合や検証を完了できない場合も成功扱いにしないこと。検証は有界な読取りを使い、楽譜全体をメモリへ載せることを要求しない。
- 書込みと検証は同一リビジョンの楽譜・テンポ・プロファイルを対象とし、競合や読取り失敗、古い `expectedRevision` があれば一括変更全体を確定しないこと。譜面とテンポの両方を一つのトランザクションで変更する手段を設け、既存の個別操作は維持すること。楽譜・テンポpayloadに `requestId` を追加しないこと。
- 既存譜面は自動変更・削除せず読取り可能に保つこと。別のプロファイルで開いた場合も現在のプロファイルで再検証し、競合を明示すること。既存の競合の修復は、変更後の全譜面から競合が解消される場合にのみ確定し、部分的な修復状態を保存しないこと。
- 再生開始時は指定位置以降を検証し、対象範囲の競合を理由付きで拒否すること。指定位置より前に始まったノートは、その位置をまたいでいても再発音しないこと。通常再生中の小節をまたぐノート、ポーズ後の再開、再生中のテンポ変更では既に発音したノートを維持すること。競合の診断には関係する両ノートの小節・位置、理由と該当する必要間隔・実際の間隔を含め、未保存の小節は確定していないIDではなく一括操作内の位置で示すこと。
- C/Gのshape 1・down-strumについて0・10・25・50・100 msの比較を行ったが、聴取ではgapごとの音声差を確認できず、ユーザー判断で10 msを選択した。これは全対象条件で確認された最短候補ではない。shapeやストラム方向の聴感判定も行っていない。0 msの画面表示は100 ms対照と異なったが、発音時の内部状態や実音のshapeを証明するものではない。記録と制約は[Issue #100の判断記録](verification/issue-100-chord-stage-gap-decision.md)に残し、未確認範囲を越える保証を主張しないこと。
- 公開コマンド境界で、全譜面の候補検証と一括rollback、境界をまたぐ競合、テンポ変更、プロファイル不在・変更、検証不能、譜面とテンポの同時修復、指定位置より前の音を鳴らさない開始・シークを検証すること。通常窓境界の拍頭や近傍の音が、MIDI順序・音価・楽譜時間を保って継続すること、待機後の追記と再生中の変更では不足分だけ準備することも検証すること。

再生位置の取得、スキップ、停止、再開、BPM変更の要求から `requestId` を除外すること。要求追跡は任意のトランスポートメタデータとし、再生操作の重複抑止には使わないこと。

WebSocketは次のコマンドを公開すること。

```json
{"type":"pausePlayback"}
{"type":"resumePlayback"}
{"type":"stopPlayback"}
{"type":"skipPlayback","direction":"next","measureCount":4}
{"type":"setPlaybackTempo","bpm":96,"expectedRevision":42}
```

MCPは同じ引数名を使い、`setPlaybackTempo` はリビジョン検証を行うこと。スキップと再生状態コマンドは楽譜リビジョンを変更しないこと。

### 非同期再生エラー
- `startPlayback` などの成功応答は、要求の同期検証と受理が完了したことを示し、非同期の先読み・楽譜変換・再生計画の準備／反映や実際の発音の成功を保証しないこと。初回開始だけでなく、再開・スキップ・再生中の楽譜／テンポ変更の反映、先読み窓の継続、`WaitingForData` からの自動再開でも、受理後の失敗を以下の同じ契約で公開すること。
- `getPlaybackStatus` の正常応答には常に `lastError` と `warnings` を含めること。致命的な非同期失敗が未解除なら `lastError` に、イベント単位で回復できる失敗は該当イベントを飛ばして再生を継続し、最大32件の履歴 `warnings` に公開すること。`null` は計画準備完了・実際の発音・全曲検証済みを保証せず、旧サーバー等によるフィールド欠落も補完せず契約未対応として扱うこと。同期的な要求拒否は従来の応答の `error` で返し、既存の `lastError` を消したり置き換えたりしないこと。

```ts
type PlaybackErrorView = {
  code: string;
  message: string;
  revision: number | null;
  position: ScorePositionView | null;
  details: Array<{ measureId: string; noteIndex?: number; reason: string }>;
};

type PlaybackWarningView = PlaybackErrorView & {
  id: number;
  revision: number;
  position: ScorePositionView;
};
```

- エラー内の `revision` は失敗した処理が対象とした楽譜スナップショットのリビジョン、`position` は判明している失敗対象の位置とすること。特定できない値は `null`、追加情報がなければ `details: []` とし、現在値や要求開始位置を失敗箇所と偽って埋めないこと。ノートを特定できる検証失敗では元の小節IDと0始まりの `noteIndex` を含めること。先読み中の将来位置や開始位置をまたぐノートの元位置は、実際に到達した再生位置とは区別すること。トップレベルの `revision` は従来どおり取得時のストリームリビジョンであり、エラー内の値とは異なってよい。
- イベント単位で飛ばせるプロファイル非対応は警告として出し、入力時に検出できる誤りは引き続き同期的に拒否すること。不正な保存イベント、競合、容量上限、保存データの読取り失敗、複数イベントのMIDI競合など、安全に継続できない失敗は致命的な `lastError` として扱うこと。警告は `id` で識別し、致命的エラーを警告に格下げしないこと。
- `code` はメッセージの文字列解析ではなく失敗原因の型・検証結果から分類すること。イベント単位で回復できるプロファイル非対応は `UnsupportedNotation` の警告とし、不正な保存イベント、致命的な不正位置・古いスナップショット・容量超過・MIDI競合・読取り失敗は対応する `lastError` に分類すること。原因を分類できない例外は `InternalError` とし、クライアントには安全な説明を返し、詳細診断はログへ残すこと。`message` は人向けであり、クライアントの分岐は `code` に基づくこと。
- 現在有効な処理の非同期失敗が確定したら、その失敗と `Stopped` への移行を同じ同期化された状態として公開すること。失敗した候補計画は反映せず、以後の楽譜由来のNoteOn・選択キー等の新規MIDIを停止し、既に発行したノートと保持中の選択キーの終了処理を最初の処理可能なレンダーブロックで行うこと。失敗した計画の一部だけを発行したり、古い計画で演奏を続けたりしないこと。トップレベルの再生位置は最後に確認できた位置で固定し、未確定なら `null` とすること。エラー時の `Stopped` はノート終了処理や残響消失の完了を意味せず、状態保存は停止処理の完了を別途確認すること。ホストがレンダー可能な間はプラグイン処理とPCMタイムラインを継続し、失敗済み計画の楽譜位置を進めないこと。
- `getPlaybackStatus` は、計画作成・時計の追従・先読みを再実行せずに状態とエラーの整合したスナップショットを取得できること。ワーカーが失敗・停止していても、その失敗を同じ処理の再例外で隠さないこと。状態取得自身や通信が失敗した場合は結果不明であり、エラーなしや再生成功とは解釈しないこと。MCPとWebSocketは同じ情報を返すこと。最小契約ではプッシュ通知を必須にせず、クライアントは受理後と再生監視中に状態を取得して失敗を確認すること。
- `lastError` はプロセス内で未解除の失敗を保持するラッチとすること。状態取得、再接続、楽譜の編集、正常な待機・停止保守処理だけでは解除しないこと。保持中は `startPlayback`、`resumePlayback`、`skipPlayback` を `InvalidPlaybackState` で拒否し、明示的な `stopPlayback` による確認・停止が必要な旨を返すこと。追記による自動再開と自動再試行も行わないこと。楽譜の参照・修正と停止要求は引き続き利用できること。
- 解除は、失敗後に明示的に受理した `stopPlayback` に対応する停止処理と、ホストが管理するノート・選択キーの終了処理の完了を確認したときだけ行うこと。停止要求への受理応答だけでは解除せず、クライアントは `getPlaybackStatus` で `Stopped` かつ `lastError: null` を確認してから必要な修正と新しい開始要求を行うこと。停止中の追加失敗も公開し、それ以前に受理した停止要求で新しい失敗を消さないこと。解除は原因の修復や将来の再生成功を保証しないこと。エラーは永続化を必須とせず、プロセス再起動時は `null` としてよいが、既存どおり自動再演奏はせず、再開始時に再検証すること。
- エラーの公開・解除、候補計画の反映、停止・再開始は処理世代と対応付けて直列化すること。取り消された古い処理の成功・失敗が、新しい世代の再生状態やエラーを上書きしたり、エラーを解除したりしないこと。処理世代は内部管理でよく、コマンドペイロードに `requestId` を追加しないこと。失敗通知・解除は楽譜データやそのリビジョンを変更せず、既存ノートの音名・オクターブを自動変換しないこと。
- 契約の検証は内部エラー文字列の確認だけで済ませず、MCP／WebSocketの公開コマンド境界で行うこと。保存済みの個別未対応イベントでは、後続の対応イベントが演奏され、`lastError: null` と元位置を含む警告が返ることを確認すること。容量上限・競合・読取り失敗・未知例外は致命的な `lastError` として停止し、警告に格下げされないことを合成データと障害注入で検証すること。

### ホスト補助・診断
`savePluginState()` は現在のVST状態を保存し、既存のWebSocket JSONコマンド `{"type":"saveState"}` と同じ処理を呼び出す。直接MIDI送信は `sendNoteOn`、`sendNoteOff`、`sendCC` などの診断用途に限定し、楽譜生成の主経路にしないこと。

### 楽譜操作の要件確認
LLMは小節単位で取得・置換でき、複数小節は先頭ID、小節数、完成形の配列で一括置換できる。`insertMeasuresBefore` は先頭IDを指定して任意位置に複数小節を挿入し、既存IDを保ったまま再生順を更新する。ノートの開始位置は小節内に制限し、長さは小節線を越えて指定できる。拍子変更とノート変更は同じ小節置換で反映し、最終状態だけを検証する。ノートIDや小節またぎの分割を必要としない。単音は音名とオクターブで表し、MIDIノート番号はアダプターで変換する。末尾への追加は `appendMeasures`、待機状態からの自動再開と保存済み位置からの再生は再生状態規則と `startPlayback` で扱う。テンポの独立管理と記譜記号の楽器拡張は、それぞれ専用コマンドとYAMLプロファイルで扱える。

## フロントエンド（Vite+ / React）
### Web UIの構成と設計判断
Web UIは、リサイズ可能な全高3ペイン（カレンダー／メモタイムライン、楽譜、Markdown）とする。TailwindとAstryx Neutralを使い、Astryx Calendar、Markdown、Toast、Iconを利用する。LucideのglyphはAstryx Icon経由で表示し、StyleXおよび独自CSSは作成しない。既存のReact楽譜レンダラーは維持する。必要なコンポーネントをこの構成で実現できない場合は代用品を実装せずプレースホルダーを置き、その不足を報告する。レイアウト、読み込み、操作および選択状態の詳細と、UIスタック／範囲読取りの判断は[ADR 0005](adr/0005-three-pane-score-player.md)を参照する。

旧ビジュアライザ／UI案のうち、再生ラインを画面幅の20–25%に固定すること、右から左へ進行すること、複数行へ折り返して縦スクロールすること、ズーム、可視のBPM・状態・エラー表示は現行仕様ではない。現行表示は一段の横長譜面で時間を左から右へ進める。これらの置換は表示・操作に限り、譜面データの意味、再生エンジン、サーバー側テンポ機能、MCP/APIのコマンド契約を変更しない。

ペインはカードを使わず全高で構成し、ブランド表示、接続／状態表示、メトリクス列、現在小節やメモの別個の詳細パネル、補助説明、カード類を置かない。右ペインのMarkdown表示は3ペイン構成の一部として維持する。狭い画面でも3列を維持し、レイアウトを折り畳まずページを水平方向にスクロールさせる。

### 低遅延PCMストリーミング再生 (`AudioWorklet`)
  - WebSocketのバイナリフレームで受信したサンプル位置と `Float32Array` をリングバッファに格納し、`AudioWorkletProcessor` でブラウザの `AudioContext` から再生すること。サンプル位置に欠落があればその区間を無音で埋めること。

### 楽譜表示と動的範囲読取り
- 楽譜は `listMeasures` の有界な範囲と範囲外から継続するノートの読取りから描画し、楽譜ストリームの編集UIは提供しないこと。時間軸は `orderKey` に従い左から右へ進め、一度に一段の小節列を表示すること。拍子と小節内の有理数比率から幅を求め、分数値を丸めずに描画幅へ変換すること。コード記号を開始位置に表示し、ストラムは方向を示す横線または矢印で表示すること。単音は音名・オクターブを表示し、垂直方向のピッチレーンに配置すること。小節線をまたぐ音は小節境界を越えて長方形または線で継続表示し、境界で再発音を示さないこと。
- 可視範囲とその前後およそ1画面分の小節だけを保持し、それ以外の詳細データは破棄すること。必要になった範囲は再取得する。読取り契約はスコアを `orderKey`、メモを `updatedAt` でそれぞれ独立に順序付けた前後両方向のウィンドウをサポートすること。双方の範囲結果は各小節の全譜面を通した `orderKey` 順の1始まりの小節番号を提供し、挿入・削除後は振り直す。具体的なエンドポイント名やpayloadのフィールド名はここでは定義せず、契約スキーマは実装時に決める。
- 再生中は現在小節を可視範囲の左から2番目に置き、スコア先頭では最初の小節を先頭位置に置く。再生中に小節が変わるたび追従する。停止中または一時停止中は手動スクロール位置を保ち、再生位置への自動追従で上書きしない。ズームや複数行折り返しは設けない。

フロントエンドで使う描画データは、次の構造に正規化すること。

```ts
type ScorePositionView = {
  measureId: string;
  beatOffset: string;
};

type MeasureView = {
  id: string;
  orderKey: string;
  timeSignature: string;
  notes: Array<{
    beatOffset: string;
    duration: string;
    kind: "chord" | "singleNote";
    notation: string;
    articulation: "normal" | "strumDown" | "strumUp" | "mutedStrumDown" |
      "mutedStrumUp" | "lowerStringsDown" | "lowerStringsUp" |
      "upperStringsDown" | "upperStringsUp" | "legatoSlide" |
      "hammerOn" | "pullOff";
  }>;
};

type PlaybackView = {
  state: "Playing" | "Paused" | "Stopped" | "WaitingForData";
  position: ScorePositionView | null;
  revision: number;
  lastError: PlaybackErrorView | null;
  warnings: PlaybackWarningView[];
};
```

描画はこの正規化データだけを受け取るコンポーネント境界を持たせること。分数の文字列、バックエンドのリビジョン、スキップ結果をパースしたり再計算したりするコンポーネントを分散させないこと。

### メモ、カレンダー、再生操作
- 左ペインはカレンダーとメモタイムライン、中央ペインは楽譜、右ペインは選択中メモのMarkdown表示とする。メモは measure-scoped のまま、メモ自体のidentityには小節IDを、日付には小節の `createdAt`／`updatedAt` を再利用する。タイムラインは `updatedAt` 昇順とし、同時刻なら楽譜順とする。各項目は全譜面における小節番号と小節ID末尾12文字をタイトルに、`updatedAt` をサブテキストに表示する。Markdownの見出しには小節IDと `createdAt`／`updatedAt` を表示する。本文は小さめの文字で最大2行表示する。日時はローカル時刻の `YYYY/MM/DD HH:mm` とし、現在小節の表示には日付を添えない。
- 再生位置がメモを持つ小節へ入ると、該当タイムライン項目を選択し、カレンダーをその `updatedAt` の日付に合わせ、項目をスクロールしてMarkdownを表示する。メモのない小節へ進んでも最後のメモ選択を維持する。起動時は現在の再生位置にメモがあればそれを表示し、なければ今日を表示する。
- カレンダーの日付を手動選択した場合は、その日付を選択状態にし、同日の項目があればその位置へスクロールする。なければ直近の過去項目、さらにそれもなければ最初の未来項目へスクロールする。この操作では選択中メモ、Markdown、再生位置／状態を変更しない。メモが一件もない場合は空表示とする。
- タイムライン項目のクリックはそのメモを選択してMarkdownを表示し、カレンダーの日付を合わせ、既存の `seekPlayback` で小節の開始位置へシークする。`Playing` と `Paused` は維持し、`Stopped` は `Paused`、`WaitingForData` は `Playing` に遷移する。
- 中央ペイン下部にstickyな再生バーを置き、再生／一時停止／停止、前後1・4・8小節スキップ、音声の有効／無効を操作できるようにする。既存のキーボードによる再生／一時停止／停止／スキップ操作も維持するが、ショートカットのヒント表示とテンポ変更ショートカットは設けない。BPM操作およびフロントエンドからのテンポ変更API呼出しは行わない。サーバーのテンポマップ／再生テンポ機能は維持する。再生バーはカード枠なしとする。
- 再生ボタンは `Paused` なら `resumePlayback()`、`Stopped` なら先頭の有効な位置を指定した `startPlayback(position)` を呼び、`WaitingForData` では保存済み先頭または末尾から再生を開始する。スキップボタンは方向と小節数を `skipPlayback` に渡す。操作にはアクセシブルな名称を与える。
- エラーと新しい警告はAstryx Toastで表示し、4秒後に自動で隠す。インライン表示は設けない。再生要求の受理を発音成功と扱わず、致命的な `lastError` は再生操作を無効化して明示停止を案内し、`warnings` の新規項目は該当イベントを飛ばしたことを通知する。通信失敗をエラー解除と扱わず、状態を再取得する。MIDI直接送信は診断用途に限定し、楽譜生成／編集の主経路はMCPとAPIとする。

## 実装と検証手順
1. `/vst-host-server` に楽譜データ型、SQLite保存、アーカイブセグメント、ホット領域と先読みの上限、小節単位の取得・置換、範囲置換と挿入、MCPとAPIの操作を実装してください。先頭・途中への挿入、無効な挿入先と再生済み位置への挿入の拒否、挿入後のIDと相対順序維持、順序キーの局所再配置、範囲の件数不一致、小節外のノート開始の拒否、小節を越えるノート終端の受け入れ、拍子とノートを同時に変えた最終状態、一括更新の原子性をテストしてください。古い `expectedRevision` を拒否すること、容量上限で `StorageLimitReached` を返すこともテストしてください。単音記譜は科学的音高表記で表し、実音測定済みのNormal Key対応がない楽譜音高を拒否することをテストしてください。テンポと未対応記号の検証もテストしてください。
2. HummingbirdのYAMLプロファイルと楽譜変換、再生状態遷移、未レンダー小節への編集反映を実装してください。同じ楽譜でコード／単音混在演奏を行い、各記譜に対応するMIDIアクションが拍位置順に演奏されることをテストしてください。コードではコード選択、形状選択、articulationによる発音トリガーの順で、同じMIDIチャンネル上に時間差付きで送ることをテストしてください。単音記譜では各ノートの直前に単音楽器を選択し、楽譜音高を実音測定済みの対応でMIDI入力番号へ変換してNormal Keyで発音することをテストしてください。キーラベルの換算が楽譜音高の変換と混同されず、未確認のオクターブ補正を使わないこともテストしてください。単音単独のリリース前に、公開する音域・奏法で科学的音高表記の要求と実音高の対応をKontakt上で確認してください。コード／単音混在演奏のリリース前には、加えてNormal Keyの単音と同じパッチのコード／ストラム音源のピッチ整合を確認してください。合成テストでMIDIアクションが正しく生成されるだけでは実音の検証完了としないでください。単音にストラム奏法を指定するなど、記譜と奏法の不正な組み合わせを拒否することもテストしてください。各ストラム記譜が指定したStrum Keyを一度だけ発火し、複数のストラム記譜が指定位置の順に演奏されることもテストしてください。Auto Sustainを無効にした状態でNoteOffが楽譜の終端に一致することもテストしてください。未対応のコードと単音奏法を拒否すること、楽譜に任意のフレット形状を公開しないこと、Kontakt側で変更したキー割り当てをプロファイルへ反映することを確認してください。ノートが小節線で再発音せず、指定長さの終端で終了することをテストしてください。指定位置からの再生で位置をまたぐノートを復元することもテストしてください。データ待機中に既存ノートの終端を保ち、追加小節を受けて再開する動作もテストしてください。
3. JUCE VST3ホストと専用レンダースレッドを接続し、生成したPCMをWebSocketと `AudioWorklet` で再生してください。レンダースレッドがメッセージループやネットワーク送信で停止しないこと、PCM欠落時に再生位置がずれないことを確認してください。
4. ReactフロントエンドにADR 0005に沿う3ペインUI、1段の左から右へ進む楽譜、範囲読取り、メモ／カレンダー連動、sticky再生バーを実装してください。再生時の2番目小節追従、開始位置・手動スクロールの維持、前後の範囲再取得、カレンダー選択とタイムライン選択の異なる作用、各再生状態でのシーク遷移、Toastの自動非表示を検証してください。テンポ変更APIはUIから呼び出さないでください。バックエンドでは古いリビジョンによる楽譜とテンポの変更を拒否することをテストしてください。
5. READMEにMCPとAPIによる楽譜追加・編集、自動演奏、再生管理、初回の `--gui` によるHummingbird読み込み、通常のヘッドレス起動手順を記載してください。
