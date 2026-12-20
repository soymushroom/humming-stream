# Issue #140 単音connector検証記録

対象は単音の `legatoSlide`、`hammerOn`、`pullOff` と回復可能な再生警告です。ビブラート等のアフタータッチ奏法は #142、CC15による強制指定とSampled / Hybrid / Emulated切替は対象外です。

## 確認済み（自動試験、`84bc924` + 本記録）

Release構成のCTest 72件（`score|hummingbird|playback|midi`）が通過しました。

- 記譜・検証・保存: `humming_score_types`、`humming_score_storage`、`humming_score_commands`（`connectedBy` 旧入力の `articulation` への正規化、曖昧・非重なり・単音以外への指定の拒否、既存保存データの互換読取り、MCP schema）。
- MIDI順序: `humming_hummingbird_midi`、`humming_hummingbird_profile`（選択キー24 / 38、Normal Keyの重なり、小節境界をまたぐ音の長さ）。公開範囲 E3–C7 は変更していません。
- 再生・警告: `humming_playback_*`、`humming_score_playback_integration`（小節をまたぐ接続の再生、警告履歴と致命的 `lastError` の区別）。

## 未検証

- 実Kontakt / Hummingbirdでの120 BPM四分音符のPCM収録、RMS測定、個別聴取、MCP/API経由の再生は、この作業環境では実施していません。共有環境の実機と保存状態の所有者・範囲を確認できないためです。
- したがって、選択キー24 / 38が実機のKontakt設定で意図した奏法を発音することは、公式マニュアル（p.18）に基づく既定割当であり、実音では未確認です。
- RMSは発音の有無と大きさを示すだけで、スライド・ハンマリング・プリングという奏法そのものを証明できません。短い音と接続には、窓を絞った測定と個別聴取が別途必要です。

実機検証が完了するまで、これらの奏法を実音で確認済みとして公表しません。
