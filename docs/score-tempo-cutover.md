# 旧テンポ情報の手動切替

これは旧 `tempo_default` / `tempo_points` を破棄する互換性を破る操作です。旧テンポ点を小節イベントへ変換しません。保存済み既定テンポと全テンポ点が失われ、移行後の演奏速度は変わり得ます。既存小節のID、順序、拍子、音符、生成メモは保持されます。小節内に既に保存されている `tempoChanges` は変更しません。

通常のホスト起動と譜面読取りは、この切替を実行しません。通常運用中の読み書きでは旧テンポ情報が残ります。

## 手順

1. 対象プロジェクトのホスト、MCP、その他のDB利用プロセスを終了します。
2. リポジトリルートで移行ツールをReleaseビルドします。初回CMake configureにはネットワーク接続が必要です。

   ```powershell
   cmake -S .\vst-host-server -B .\build -G "Visual Studio 17 2022" -A x64
   cmake --build .\build --config Release --target humming_score_tempo_migration --parallel 1
   $tool = (Resolve-Path .\build\Release\humming_score_tempo_migration.exe).Path
   ```

3. 対象 `score_stream.db` の絶対パスを確認し、まず内容を読み取り専用で確認します。

   ```powershell
   & $tool --inspect "C:\project\score_stream.db"
   ```

   表示された既定BPMとテンポ点数を確認してください。移行はこれらを破棄し、イベントへ移しません。再起動後の現在テンポは120 BPMから始まり、以前と異なる速さで演奏されることがあります。

4. 出力と注意事項を確認した上でのみ、存在しないバックアップファイルのパスを指定して実行します。バックアップの親ディレクトリは事前に作成し、対象DBとは別の場所を選んでください。

   ```powershell
   & $tool --discard-legacy-tempo "C:\project\score_stream.db" --backup "D:\score-backups\score_stream-before-tempo-cutover.sqlite" --confirm-discard-legacy-tempo
   ```

   `--confirm-discard-legacy-tempo` と新しいバックアップパスの両方が必須です。既存ファイルへの上書きは拒否します。SQLiteの整合性と移行対象の値を確認したバックアップが作成できなければ、譜面DBは変更されません。DBがバックアップ作成中に変わった場合も移行を拒否します。バックアップが必要な場合に備え、結果を確認するまで保管してください。

   旧既定テンポが120 BPMでテンポ点が0件なら、破棄する値がないため変更もバックアップ作成も行いません。

5. 完了後、出力されたrevisionと既定テンポ・旧テンポ点数を確認し、ホストを再起動して譜面を読み取ります。譜面が現在の演奏プロファイルで再生できない場合、譜面は保持され、再生操作は理由を返します。

移行に必要な条件が欠けた場合や対象DBを特定できない場合は実行しないでください。このツールを本番DBに適用する許可は、issue、実装、隔離試験からは与えられません。
