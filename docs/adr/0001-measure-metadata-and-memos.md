# Measure metadata and generation memos remain measure-scoped

Measures carry explicit UTC creation and update timestamps, while legacy timestamps are inferred from UUIDv7 at read time without rewriting existing databases. Each batch memo belongs to its first affected measure, and only the current measure content and memo are retained; this avoids migration and revision-history machinery but does not restore prior score states. During a UI session, the memo display retains the last encountered memo across playback-position changes and resets on project switch or UI restart.
