# Score Stream/API契約

この文書は現在のMCP/WebSocket API契約です。実際に送れる記譜・奏法は接続先の `getNotationCapabilities()` が返す範囲に限られます。

MCPとWebSocketは同じ型付きコマンド、検証、結果を使います。ScoreStreamが譜面の唯一の更新窓口です。外部payloadは小さく保ち、拍位置・長さ・拍子を分数文字列、ノートを `kind` と `notation` で表します。楽譜にMIDIノート番号や `requestId` を含めず、書込みには `expectedRevision` を使います。

WebSocketの既定接続先は `ws://127.0.0.1:8765` です。各要求はJSONテキストメッセージで、同一接続では応答を受けてから次を送ります。ブラウザーのOriginは `http(s)://localhost[:port]` または `http(s)://127.0.0.1[:port]` に限ります。Originなしのクライアントも接続できます。この制限は認証ではありません。

MCPは標準入出力の改行区切りJSON-RPC 2.0で、`initialize` のprotocolVersionは `2024-11-05` です。`tools/list` で引数schemaを確認します。例えば `getPlaybackStatus` の `arguments` は `{}` です。

`vp run serve` は標準のStreamable HTTP transportを `http://127.0.0.1:8766/mcp` で提供し、`--mcp-port` でポートを変更できます。HTTP MCPはProtocol Version `2025-06-18` 対応クライアントを主対象とし、stdioと同じツール、共有JSON Schema、ホストのコマンド結果・エラーを使います。複数のHTTPセッションは同じホストへ中継され、ホストWebSocket上では1要求ずつ応答を対応付けます。Originなしは許可し、Originがある場合はloopbackのHTTP(S) Originのみ許可します。Hostもloopback名とlisten portに限定し、許可OriginだけにCORS応答を返します。認証はなく、同一PC上の他プロセスと許可されたローカルOriginのページは信頼境界内です。

ホスト切断中に送信していない要求は失敗し、送信後に応答が届く前に切断された要求は結果不明です。いずれも自動再送しません。再接続後に譜面・テンポ状態とrevisionを再取得してから書込みを判断してください。

## データ型と不変条件

- `Measure { id: MeasureId, orderKey, timeSignature, notes, tempoChanges, createdAt, updatedAt, memo? }`。MeasureIdはScoreStreamが生成するUUIDv7で、編集後も変わりません。再生順は安定した `orderKey` で管理します。`memo` は任意のMarkdown生成メモで、未設定時は読取り結果から省略します。
- 小節の入力データは `{ timeSignature, notes, tempoChanges? }` で、IDや順序キーは含めません。ノート単位のIDは持ちません。新規・挿入小節で `tempoChanges` を省略するとイベントなしです。既存小節の置換では省略すると既存イベントを保持し、空配列は全消去、配列指定は全置換です。挿入・削除で残存小節のイベントを他の小節へ移しません。
- `ScoreNote { beatOffset, duration, kind, notation, velocity? }`。`kind` は `chord`、`singleNote`、`playKey` または `fx`。コードは `articulation` と任意の `shape` を持ちます。単音の `articulation` は省略時 `normal` となり、対応機能に含まれる場合は `legatoSlide`、`hammerOn`、`pullOff`、`trill` または `naturalHarmonics` も指定できます。Natural Harmonicsは `kind: "singleNote"` とHummingbirdキーラベル `E3–A6` を使い、番号付きFXとは別に扱います。`getNotationCapabilities().singleNoteArticulationRanges` は制限される奏法の範囲を示し、各奏法の記譜は個別に検証します。接続奏法は対象となる次音に記し、直前の単音が次音の開始後も重なることが必要です。小節境界をまたぐ接続も同じ規則で検証します。単音ラベルはNormal Keyの入力キー識別であり、実音の周波数や発音オクターブではありません。
- 同梱Hummingbirdプロファイルは単音奏法ごとにInstrument Selectキーを送ります。既定対応は `normal` = E1/MIDI 40、`legatoSlide` = C0/MIDI 24、`hammerOn` / `pullOff` = D1/MIDI 38（公式マニュアル p.18）です。選択キーはプロファイルに置き、`ScoreNote`にはarticulationだけを記録します。Kontakt側の割当が異なる場合はプロファイルを合わせる必要があります。
- 互換入力として単音に `connectedBy: "slide" | "hammerOn" | "pullOff"` を指定できます。新規保存と読戻しではそれぞれ `articulation: "legatoSlide" | "hammerOn" | "pullOff"` に正規化されます。`connectedBy` と `articulation` の同時指定、単音以外への指定、接続先が一意でない場合、重なりのない接続は拒否されます。接続奏法にアフタータッチは使いません。Web UIで奏法を編集する機能はありません。
- FXノートは数値文字列の `notation` と `articulation` を持ちます。正規articulationは `harmonicsFx`、`percussionFx`、`glissFx`、`noiseFx` です。Noiseはマニュアル上のFX4ラベルで、brush-strokeは観測された音の説明です。プロファイルに定義された選択キーとノートキーの組だけが有効で、未対応の組合せを推測しません。`getNotationCapabilities().fx` はarticulationごとに許可された数値文字列を返します。FXノートに `shape` は指定できません。
- 同一譜面のノートは、MIDI選択シーケンスや同一キーが競合しない場合に限り重ねられます。Kontakt上で音響的に同時発音する保証ではありません。
- `BeatOffset` / `BeatDuration` は四分音符単位の有理数で、JSONでは `"1/2"` のような文字列にします。拍子も `"4/4"` のような文字列です。拍子の分子・分母は正の整数、小節長は四分音符単位で `L = n × 4 ÷ d`。ノート開始は `0 <= beatOffset < L`、長さは正です。終端は小節線を越えてよく、小節線でノートを分割・再発音しません。
- `tempoChanges` は `{ beatOffset, bpm }` の配列です。`beatOffset` は小節頭からの四分音符基準の分数文字列、`bpm` は四分音符基準の有限な正値です。イベントは小節内の位置順に適用され、`0 <= beatOffset < L` を満たす必要があります。同じ拍位置を異なる分数表記で重複指定することも拒否します。音符のない小節にも指定でき、配列が省略された小節には暗黙の120 BPMイベントを保存しません。
- `ScorePosition { measureId, beatOffset }` はテンポ点と再生位置に使います。TempoMapは `defaultBpm` とScorePositionに結び付く点からなり、BPMは四分音符基準の正値です。
- ノートの開始位置・長さと拍子の分数は各成分128桁まで、ScorePositionの分数は各成分1234桁までです。再生時計の算出位置もScorePositionに使えるようにします。演算の中間値には別途4096ビットの上限があります。
- `MIDI`入力値、キースイッチ、CCは楽譜ではなく楽器プロファイルに置きます。FXの `notation` だけは対応表を参照する数値文字列の入力キーラベルで、スコアにMIDI値を直接保存する一般則の例外です。未対応の記譜・奏法・アクションは推測せず拒否します。

同梱Hummingbird profileは通常単音ラベル `E3–C7` と `normal`、`legatoSlide`、`hammerOn`、`pullOff`、`trill`、Natural Harmonics `E3–A6` の単音奏法に加え、中央区間のRMS閾値を達成したコード・shape・奏法20,832組と独立Play Key 3種類、およびユーザー承認済みの `pickingNoise`（44）・`mutedBrush`（45）を公開します。`chordAllowedShapeArticulations[コード][shape]` の配列が許可される奏法の正確な集合です。`chordAllowedShapes` と `chordAllowedArticulations` はそれぞれの集合であり、その直積が許可されるとは限りません。shape省略時は `chordDefaultShapes[コード]` を適用します。これらの追加フィールドがない既存profileは従来どおりです。RMS達成は意図した発音や音高の証明ではありません。詳細は[収録記録](verification/issue-111-exhaustive-capture.md)を参照してください。コード段階間隔は10 ms、単音は50 msです。

Natural Harmonicsは単音奏法としてプロファイルの選択キー37と入力キー64–105を使います。番号付きFXはプロファイルで許可された範囲だけを公開し、選択キーを50 ms先行させます。ユーザー確認済みのGood範囲はFX1 (`harmonicsFx`) キー35・入力64–79、FX2 (`percussionFx`) キー39・入力64–97、FX3 (`glissFx`) キー34・入力64–81、FX4 (`noiseFx`) キー33・入力64–83です。これらの対応はプロファイルに置き、スコアには通常の単音ラベルまたはFX番号文字列だけを記録します。Picking Noise（`pickingNoise`、Play Key 44）、Muted Brush（`mutedBrush`、Play Key 45）、`trill` はユーザーが聴取して公開を承認しました。`trill` は単音奏法としてNormal Key範囲E3–C7全体で使え、公式マニュアルp.18のhammer-on / pull-off / trill共有選択キー38を使います（Trill専用キーはありません）。接続奏法と同じく、直前の単音との重なりが必要です。Kontaktの割当が既定と異なる場合はprofileを合わせる必要があり、CC #44–#46は送信しません。同一キーリピートとアフタータッチ（#142）は公開しません。番号付きFXと単音の準備間隔は50 msです。`humming_stream_server.exe` はprofileを読み込まず、既定capabilitiesは空で、再生エンジンもありません。

### DB記法識別と旧DB

新しいDB作成時に限り、`metadata.single_note_notation` に `hummingbird-key-label-v1` を同一トランザクションで記録します。科学的音高記法の旧DBを新形式へ自動変換したり、既存ノートをキーラベルとして読み替えたり、旧DBに識別を後付けしたりしません。旧形式の切替は[単音記法切替手順](score-notation-cutover.md)に従います。識別なし・未知規約のDBは読取りを維持し、非対応の単音書込みと再生を拒否します。

## 書込みと検証

譜面変更には `applyScoreBatch(operations, expectedRevision, memo?)` または `applyScoreTempoBatch(operations, tempo, expectedRevision, memo?)` を使います。小節、イベント、生成メモは同じ候補・トランザクションで検証・確定し、revisionを一度だけ更新します。古いrevisionは拒否し、複数操作は候補状態へ記載順に適用した後、全体を一つのトランザクションで確定するか全体を拒否します。最終状態で、ノート開始位置、正の長さ、記譜・奏法の対応、およびテンポイベントの位置・BPM・重複を検証します。中間状態だけが不正で最終状態が妥当なバッチは受理できます。問題があれば小節ID、ノート配列の0始まり位置、理由と修正案を返します。保存拒否と事前検証はいずれも、判定できる演奏上の違反を一件で打ち切らず `details` にまとめます。版競合、プロファイル不在、読取り失敗など検証自体を完了できない場合は、違反結果ではなく実行エラーを返します。
譜面変更には `applyScoreBatch(operations, expectedRevision, memo?)` または `applyScoreTempoBatch(operations, tempo, expectedRevision, memo?)` を使います。小節、イベント、生成メモは同じ候補・トランザクションで検証・確定し、revisionを一度だけ更新します。古いrevisionは拒否し、複数操作は候補状態へ記載順に適用した後、全体を一つのトランザクションで確定するか全体を拒否します。最終状態で、ノート開始位置、正の長さ、記譜・奏法の対応、およびテンポイベントの位置・BPM・重複を検証します。中間状態だけが不正で最終状態が妥当なバッチは受理できます。最終状態が不正なら小節、イベント、メモ、revisionを部分更新しません。問題があれば小節ID、ノート配列の0始まり位置、理由と修正案を返します。保存拒否と事前検証はいずれも、判定できる演奏上の違反を一件で打ち切らず `details` にまとめます。版競合、プロファイル不在、読取り失敗など検証自体を完了できない場合は、違反結果ではなく実行エラーを返します。

保存前には `validateScoreBatch(operations, expectedRevision, memo?)` を使えます。これは `applyScoreBatch` と同じ候補構築・プロファイル・演奏スケジュール判定を使いますが、成功時は小節、メモ、revision、再生位置、待機状態を変えず `{"valid":true,"revision":<target revision>}` を返します。失敗時は保存時と同じ検証エラーを返し、古いrevisionやプロファイル不在も検証成功として扱いません。検証結果は予約ではなく、保存時に同じ候補と現在のrevisionで再検証します。

`applyScoreTempoBatch` の `tempo` は `{ defaultBpm, upsertPoints, deletePoints }` です。既存の `updateTempoMap` と同じ形式で、譜面操作とテンポ変更を同一revisionで確定します。削除、追加後のテンポ点を新しい拍子に対して検証するので、拍子変更と旧テンポ点の削除を同時に行えます。テンポ点は変更後に存在する小節IDを指定し、同じ要求で新規生成されるIDや削除済みIDは指定できません。両バッチの応答は `revision`、`inserted`、削除順の `deletedMeasureIds` です。再生中のテンポ変更には `updateTempoMap` と同じ制約が適用されます。譜面・テンポ・メモのいずれかが拒否されると全変更が取り消されます。

追加・挿入・置換、テンポ変更、両者の同時編集は、現在のプロファイルを使い、同一トランザクション内で候補の譜面全体を検証します。小節と先読み窓をまたぐ選択シーケンスと同一MIDIキーの競合を拒否し、ノートや選択時間を自動変更しません。既存譜面は読取り可能なまま保持し、現在のプロファイルで競合がなくなる修復だけを確定します。読取りは一小節ずつ有界に行い、読取り失敗や容量超過も書込み全体を拒否します。プロファイルがないscore-onlyサーバーは書込みを `PlaybackUnavailable` で拒否します。

競合時は `PlaybackScheduleConflict` の `details` に両ノートの `noteIndex`、`beatOffset`、`reason`、`conflictingWith`、`requiredIntervalSamples`、`actualIntervalSamples`、`sampleRate` と `suggestion` を返します。`conflictingWith` は競合相手の小節IDまたは未保存操作・小節位置とノート位置です。個別ノートに関する不正も同じ形式の詳細項目として返します。保存済み小節は `measureId`、未保存小節は要求内の0始まり `operationIndex` と `measureIndex` で示します。間隔は有効なHummingbirdプロファイルから算出した、指定 `sampleRate` におけるサンプル数です。端数がある場合は、競合が生じる開始位置での値を示します。再生・一時停止・待機中に保持音と候補ノートのトリガー・選択・shapeキーが競合するときは、候補ノートの位置を返します。WebSocket、stdio MCP、HTTP MCPはこの同じ診断詳細を返し、サーバーは音符を自動移動しません。

- `appendMeasures([{ timeSignature, notes, tempoChanges? }, ...])` は末尾に追加し、ScoreStreamがIDとorderKeyを割り当てます。WaitingForDataからの追記再開では、最初の追加小節のbeatOffset `0/1` の `tempoChanges` を最初のMIDI音符の発音計画に適用します。
- `insertMeasuresBefore(beforeMeasureId, measures)` は既存小節前へ空でない小節列を挿入します。存在しないID、再生位置より前の挿入、再生開始済み小節の変更は拒否します。新しいorderKeyは隣接キー間に割り当て、間隔が足りない範囲だけを同じトランザクション内で再配置します。既存MeasureIdと相対順序は変えず、各挿入小節の `tempoChanges` はその小節だけに属します。
- `replaceMeasureRange(firstMeasureId, measureCount, replacementMeasures)` は連続範囲の小節全体を置換します。件数は一致し、IDと相対順序は維持します。単一小節の編集は `measureCount: 1` を使います。ノート単位の編集や拍子だけの編集コマンドは設けません。
- `deleteMeasureRange(firstMeasureId, measureCount)` は先頭IDから正の件数（最大10000）の連続小節を削除します。Stoppedではアーカイブ済み小節や全小節も対象にでき、停止位置が削除されたら残る先頭小節に移り、空なら位置は `null` です。Playing・Pausedでは現在小節より前の再生済み小節、または開始前の小節を削除でき、現在小節や巻き戻し後の開始済み小節を含む範囲は拒否します。処理確認待ちの現在小節も保護します。現在の小節IDと拍位置は維持され、表示上の小節順は前に詰まります。アーカイブ済み小節も同じ条件です。WaitingForDataでは全小節を削除しても待機を続け、後の追記または同じバッチの追記から自動再開します。残る小節のID、相対順序、`tempoChanges` の所属は維持し、削除小節のイベントはその小節とともに削除します。削除小節に始まる未レンダーのノートとその小節のテンポ点も消え、すでに鳴っているノートの長さと残るテンポ点の小節への結び付きは変わりません。過去のテンポイベントを削除しても現在テンポを過去のイベントから再構成せず、既に到達した実行時テンポを維持します。イベント変更の将来への影響は次の未レンダー位置から適用され、レンダー済みの音声は一時的に残ることがあります。削除後の候補または実際の保持音と候補の間に演奏競合があれば全体を拒否します。削除済みIDは取得できず再利用されません。削除履歴や即時の物理的完全消去は保証しません。人への削除確認はクライアント側の責任です。
- 削除以外の再生中の編集は未再生小節に限り、開始済み小節を含む要求は全体拒否します。拍子変更では新しい小節長に対してノート開始位置を再検証し、自動短縮・移動はしません。
- `expectedRevision` はすべての譜面/テンポ書込みで必須です。応答が不明な場合、クライアントは状態を再取得してから新revisionの要求を作ります。要求追跡IDは任意のトランスポートメタデータに限り、冪等性や重複抑止には使いません。
- 両バッチコマンドの任意のcommand-level `memo` はMarkdown文字列です。追加・挿入・置換で影響を受ける小節のうち、再生順で最初の小節だけに保存します。非空文字列は現在のメモを置き換え、省略は保持、空文字列は消去します。メモの追加・変更・消去は対象小節の `updatedAt` と同じトランザクション/revisionで確定し、過去メモの履歴は作りません。保存対象の小節がない要求は `MemoTargetUnavailable` で拒否します。生成メモには元プロンプトと簡潔な結果・判断理由を含められますが、逐語的な内部思考過程は保存しません。
- ディスク容量上限に達した場合は `StorageLimitReached` を返して追記を停止します。古い譜面を黙って削除して容量を空けません。

## 読取り・テンポ・再生コマンド

- `getPlaybackStatus()` は再生状態、位置、ScoreStream revision、未解除の致命的な `lastError`、有限件数の回復可能な `warnings` 履歴を返します。
- `listMeasures(afterOrderKey?, beforeOrderKey?, fromOrdinal?, summaryOnly?, limit)` は `orderKey` の排他的カーソルの後または前を取得します。`fromOrdinal` は全譜面の1始まりの番号から含めて取得し、遠く離れた位置への移動に使えます。3種類の開始位置の同時指定は拒否し、省略時は先頭から取得します。`limit` は1〜1000です。前方向も後方向も結果は楽譜順（昇順）で、`nextCursor` は同じ方向に続きを取得するためのキー、続きがなければ `null` です。各小節の `ordinal` は全譜面の1始まりの番号です。挿入・削除によって変わります。応答の `revision` と `totalCount` はそのページと同じ読取りスナップショットを表します。複数ページの結合時はrevisionを照合し、異なれば最初から読取り直してください。`summaryOnly: true` はID、順序キー、番号、日時と任意のメモだけを返し、拍子・ノートを読み込まず省略します。`getMeasure(measureId)` は小節を取得します。
- `listMemoWindow(fromIndex?, aroundMeasureId?, dayStart?, dayEnd?, limit)` は非空メモの概要を `updatedAt` 昇順、同時刻なら楽譜順で返します。`fromIndex` はメモ順の1始まり位置で、前後どちらへの移動にも使えます。`aroundMeasureId` はそのメモを含む窓を返し、メモのないIDでは `anchorIndex` が `null` です。`dayStart` と `dayEnd` はローカル日付の始まりと翌日始まりをUTCのISO日時に変換した範囲（始まりを含み終わりを含まない）で、当日の先頭、なければ直近の過去、さらに過去もなければ最初の未来を基準にします。開始指定は排他的で、いずれも省略時は先頭からです。`limit` は1〜1000、応答は `measures`、メモ順の `startIndex` と `anchorIndex`（基準なしは `null`）、メモの `totalCount`、スナップショットの `revision` を含みます。各概要の `ordinal` はメモ順ではなく全譜面での小節番号です。複数の窓を扱うときはrevisionを照合してください。
- `getScoreContinuations(measureId)` は指定小節の先頭へ以前の小節から継続するノートとrevisionを返します。各ノートの `beatOffset` は `0/1`、`duration` はその境界からの残り拍数です。指定小節より前の譜面を一小節ずつ走査し、同時継続音が10000を超える場合は `PlaybackLimitReached` を返します。ウィンドウ描画時はrangeのrevisionと照合してください。
- `getTempoMap()` はテンポ情報、`getNotationCapabilities()` は対応するコード記号、単音キーラベル範囲、奏法、profile内のFX記譜対応を返します。`chords` を省略すると従来どおり全候補を返します。配列を指定すると既知のコードだけを `chords`、`chordAllowedShapes`、`chordAllowedArticulations`、`chordAllowedShapeArticulations`、`chordDefaultShapes` に残し、未知名を重複を除いて `unknownChords` に返します。絞り込みでも `singleNotes`、`singleNoteRange`、`singleNoteArticulationRanges`、`playKeys`、`fx`、通常の `articulations` と `chordShapes` のうち該当コードに関係する情報は欠落させません。FXの数値文字列は入力キーラベルであり、未登録キーを追加で指定できません。
- `getStorageMetrics()` はホット譜面・アーカイブの使用量と上限、先読み上限、DB/アーカイブ領域の空き容量と必要な最低空き容量を返します。
- `updateTempoMap(defaultBpm, upsertPoints, deletePoints, expectedRevision)` はテンポマップを更新します。再生中は次の未レンダー位置から反映します。
- ホスト起動時の現在テンポは120 BPMです。`setPlaybackTempo(bpm, expectedRevision)` は正のBPMを次の未レンダー位置から現在テンポだけに適用します。`expectedRevision` は譜面revisionとの一致を確認しますが、この操作は保存済み譜面・テンポイベント・revisionを変更しません。結果の `revision` は変更前と同じ値です。
- テンポイベントは再生位置が実際に通過したときだけ現在テンポを更新します。停止・再開・シーク・スキップは現在テンポを維持し、飛ばしたイベントや移動先より前のイベントを適用しません。移動先ちょうどのイベントは適用します。ホスト再起動後は120 BPMから始めます。
- 譜面の保存時は記録イベントを含む意図した通し再生を検証します。手動テンポ変更は変更後のBPM、再生開始・シーク・スキップは実際の現在テンポと移動先以降のイベントで検証し、競合すればその操作だけを拒否します。既存譜面を変更・無効化したり、自動で減速・音符移動したりしません。
- `startPlayback(position)` は指定ScorePositionから再生します。指定位置より前に始まったノートは再発音せず、指定位置ちょうどとそれ以降のノートを再生します。起動時に保存済み譜面を自動再生しません。
- `seekPlayback(position)` は有効な保存済みScorePositionへ移動し、発音中のノートを終了します。位置より前に始まったノートは再発音しません。PlayingはPlayingのまま、PausedはPausedのまま、Stoppedは無音のままPausedへ移り、WaitingForDataは指定位置からPlayingになります。これは譜面revisionを変更しません。
- `pausePlayback()` は位置と発音中ノートを保持し、`resumePlayback()` はPaused時のみ受け付けます。再開時は新しいノートを再発音せず、位置をまたぐノートの残り時間を維持します。
- `stopPlayback()` は発音中ノートを終了しStoppedへ遷移します。`skipPlayback(direction, measureCount)` は前後の1/4/8小節へ移動し、範囲外は端へクランプします。スキップ時は発音中ノートを終了し、移動先より前に始まったノートは再発音しません。Playingは再生を継続し、Paused/Stoppedは各状態を維持します。WaitingForData中の前方スキップは待機を維持し、後方スキップは追加楽譜を待たず選択位置からPlayingを開始します（[ADR 0004](adr/0004-waiting-rewind-starts-immediately.md)）。通常の追記によるWaitingForDataからの自動再開は引き続き有効です。
- Playing中に前方へ指定数分スキップしても移動先が譜面末尾より先になる場合は、末尾に位置を合わせてWaitingForDataへ移ります。末尾ちょうどへの移動はPlayingを維持します。末尾待機中の前方スキップは位置と待機状態を変えず、追記後は最初の追加小節から常に自動再開します。末尾の小節を再演奏せず、新しい設定も追加しません。
- 再生状態・skipの要求に `requestId` は含めず、これらは譜面revisionを変更しません。通常追記でWaitingForDataから再開するときは自動開始するため、直後に重ねてstartしません。
- 状態は `Playing`、`Paused`、`Stopped`、`WaitingForData` です。ホストはSQLite、アーカイブ、ネットワークを再生スレッドから分離し、有限の先読みを使います。

WebSocketでは次のJSONコマンドを送ります。

```json
{"type":"seekPlayback","position":{"measureId":"<measureId>","beatOffset":"0/1"}}
```

MCPの `seekPlayback` は `position` に同じ `{ measureId, beatOffset }` を指定します。位置の小節が存在しない場合や、その拍位置が小節内にない場合は `MeasureNotFound` または `InvalidPosition` を返し、現在の再生状態を変更しません。要求に `requestId` は含めません。

開始・シーク・スキップの受理後、ホストは選択位置以降を現在のプロファイルとテンポで末尾まで、一小節ずつ有界に準備します。選択位置より前に始まるノートは再発音の対象外です。個別イベントだけで回復できる `UnsupportedNotation` / `InvalidScore` はそのイベントを飛ばして再生を続け、警告履歴に記録します。競合、読取り失敗、容量超過、計画競合、その他の致命的な準備失敗は計画を適用せず `lastError` に公開します。通常の窓切替が途切れなく準備できることは、この準備の成功だけでは保証されません。

## JSON例

```json
{
  "type": "applyScoreBatch",
  "expectedRevision": 42,
  "operations": [
    {
      "op": "appendMeasures",
      "measures": [
        {
          "timeSignature": "4/4",
          "notes": [
            { "beatOffset": "0/1", "duration": "1/2", "kind": "singleNote", "notation": "E3", "articulation": "normal" },
            { "beatOffset": "1/2", "duration": "1/2", "kind": "singleNote", "notation": "A6", "articulation": "naturalHarmonics" },
            { "beatOffset": "1/1", "duration": "1/1", "kind": "fx", "notation": "64", "articulation": "harmonicsFx" }
          ]
        }
      ]
    }
  ]
}
```

MCPではWebSocketの `type` を除いた同じ引数を使います。

停止中の連続小節を削除する例です。

```json
{"type":"applyScoreBatch","expectedRevision":42,"operations":[{"op":"deleteMeasureRange","firstMeasureId":"<measureId>","measureCount":2}]}
```

拍子と、その小節のテンポ点を同時に変更する例です。

```json
{"type":"applyScoreTempoBatch","expectedRevision":42,"operations":[{"op":"replaceMeasureRange","firstMeasureId":"<measureId>","measureCount":1,"replacementMeasures":[{"timeSignature":"2/4","notes":[]}]}],"tempo":{"defaultBpm":120,"upsertPoints":[{"position":{"measureId":"<measureId>","beatOffset":"1/1"},"bpm":100}],"deletePoints":[{"measureId":"<measureId>","beatOffset":"3/1"}]}}
```

次は新規DBに空小節を追加する例です。`expectedRevision: 0` は未編集DB用です。実際には直前に取得したrevisionを使ってください。待機中の追記は自動再開の対象です。

```json
{"type":"applyScoreBatch","expectedRevision":0,"operations":[{"op":"appendMeasures","measures":[{"timeSignature":"4/4","notes":[]}]}]}
```

`listMeasures` で小節IDを取得し、`getMeasure` で内容を確認できます。次は上の空小節だけを置換する例です。IDとrevisionは実際の値に置き換えてください。置換データは差分ではなく完成形です。既存のノートがある小節へ空配列を送ると、そのノートが消えます。

```json
{"type":"applyScoreBatch","expectedRevision":1,"operations":[{"op":"replaceMeasureRange","firstMeasureId":"<measureId>","measureCount":1,"replacementMeasures":[{"timeSignature":"3/4","notes":[]}]}]}
```

保存済み小節は例えば `{"type":"startPlayback","position":{"measureId":"<measureId>","beatOffset":"0/1"}}` で開始します。`stopPlayback` と `saveState` は別々に送り、停止状態と保存応答を確認します。通信タイムアウトは結果不明であり、再送前に接続し直して状態を確認してください。

## ホスト操作

`savePluginState()` とWebSocketの `{"type":"saveState"}` は同じ保存処理を呼び出します。停止完了の確認、排他、回復記録とエラーの契約は[アーキテクチャ](architecture.md)に従います。現在の公開APIは直接MIDI送信コマンドを提供しません。MIDI出力は譜面再生から行います。

## 非同期再生エラー

要求の成功応答は同期検証と受理のみを意味し、計画反映や発音成功を保証しません。この非同期処理契約は初回開始だけでなく、resume、skip、再生中の譜面/テンポ変更、先読み継続、WaitingForDataからの追記後の自動再開にも適用します。`getPlaybackStatus` は副作用なく状態、致命的なエラー、回復可能な警告履歴の整合したsnapshotを返し、常に `lastError` と `warnings` を含みます。未解除エラーがない場合だけ `lastError` は `null` です。古いサーバー等でフィールドが欠ける場合は契約未対応として扱い、補完しません。同期的な要求拒否はその要求の通常エラーとして返し、既存の `lastError` を消したり置き換えたりしません。

`PlaybackErrorView` は `code`、人向け `message`、対象snapshotの `revision`、判明している `position`、詳細 `details` を持ちます。これはstatus最上位の現在revisionとは別です。特定できない値は `null`、詳細がない場合は空配列です。ノート固有の検証失敗では元の小節IDとnoteIndexを返し、失敗箇所を現在位置や要求開始位置で偽って埋めません。代表的な分類は `UnsupportedNotation`、`InvalidScore`、`InvalidPosition`、`MeasureNotFound`、`RevisionConflict`、`ReadAheadLimitReached`、`PlaybackLimitReached`、`PlaybackScheduleConflict`、`StorageError`、`InternalError` です。分類はエラーメッセージ文字列から推測しません。

回復可能な警告は `id`、`code`、`message`、失敗イベントの `revision` / `position` / `details` を持ち、最新32件を履歴として返します。クライアントは `id` で新しい警告を識別し、警告済みイベントを再生成功や致命的な `lastError` と混同しません。

```ts
type PlaybackErrorView = {
  code: string;
  message: string;
  revision: number | null;
  position: ScorePositionView | null;
  details: ScoreValidationDetailView[];
};

type ScoreValidationLocationView = {
  measureId?: string;
  noteIndex?: number;
  beatOffset?: string;
  operationIndex?: number;
  measureIndex?: number;
};

type ScoreValidationDetailView = ScoreValidationLocationView & {
  reason: string;
  suggestion: string;
  conflictingWith?: ScoreValidationLocationView;
  requiredIntervalSamples?: number;
  actualIntervalSamples?: number;
  sampleRate?: number;
};

type PlaybackWarningView = PlaybackErrorView & {
  id: number;
  revision: number;
  position: ScorePositionView;
};
```

`code` は原因から分類します。イベント単位で回復できるプロファイル非対応は `UnsupportedNotation` として警告履歴に記録し、そのイベントだけを飛ばします。その他の不正保存イベント、位置・小節・リビジョン、先読み/再生資源の上限、MIDIスケジュール・計画反映の競合、保存データの読取り・破損など、再生継続が安全でない失敗は致命的な `lastError` とします。分類不能な例外だけを `InternalError` とし、安全な説明をクライアントへ返して詳細はログに残します。

受理後の処理が失敗した場合、候補計画を適用せず、エラーとStoppedへの移行を同じ同期状態として公開し、失敗計画からの新しい譜面由来MIDIを停止します。発行済みノートと保持中の選択キーを最初に処理可能なレンダーブロックで終了し、失敗済み計画の位置を進めません。位置が確定できなければ `null` とします。ホストがレンダー可能な間はPCMタイムラインを継続します。状態取得・通信失敗は成功やエラーなしを意味しません。

`lastError` はプロセス内ラッチです。状態取得、再接続、編集、正常な保守処理や同期的な要求拒否では解除・置換しません。保持中は再生開始/resume/skipを `InvalidPlaybackState` で拒否しますが、譜面参照・修正とstopは利用できます。解除は失敗後に明示受理したstopに対応する停止処理と、管理下ノートおよび選択キーの終了を確認した後だけです。stop受理だけでは解除せず、停止処理中の新たな失敗も以前のエラーを消しません。クライアントは新しいstatusでStoppedかつ `lastError: null` を確認してから再開します。自動再試行・追記による自動再開は行いません。エラーは永続化を必須としませんが、プロセス再起動後も自動再生せず、次回開始時に再検証します。処理世代を使い、取り消された古い処理が現在状態やエラーを上書きしないようにします。

契約検証は内部エラー文字列だけで済ませず、MCP/WebSocketの公開境界で行います。回復可能な未対応イベントでは、後続の対応イベントが再生されること、`lastError` が `null` のまま警告が元位置・revision付きで状態に出ることを確認します。致命的な障害は引き続き `Stopped` と `lastError` に現れ、警告として隠れないことも検証します。
