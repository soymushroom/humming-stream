export function memoWindow(measures, command, revision) {
  const sorted = measures
    .filter((measure) => measure.memo)
    .toSorted((a, b) => a.updatedAt.localeCompare(b.updatedAt) || a.ordinal - b.ordinal);
  let anchorIndex = null;
  if (command.aroundMeasureId) {
    const index = sorted.findIndex((measure) => measure.id === command.aroundMeasureId);
    if (index >= 0) anchorIndex = index + 1;
  } else if (command.dayStart && command.dayEnd) {
    let index = sorted.findIndex(
      (measure) => measure.updatedAt >= command.dayStart && measure.updatedAt < command.dayEnd,
    );
    if (index < 0) {
      index = sorted.findLastIndex((measure) => measure.updatedAt < command.dayStart);
      if (index < 0 && sorted.length) index = 0;
    }
    if (index >= 0) anchorIndex = index + 1;
  }
  const startIndex = anchorIndex
    ? Math.max(1, anchorIndex - Math.floor(command.limit / 2))
    : Math.max(1, command.fromIndex ?? 1);
  const page = sorted.slice(startIndex - 1, startIndex - 1 + command.limit);
  return {
    measures: page.map(({ notes: _notes, timeSignature: _timeSignature, ...summary }) => summary),
    revision,
    startIndex,
    anchorIndex,
    totalCount: sorted.length,
  };
}
