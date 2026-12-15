import ReactDOM from "react-dom/client";
import { Theme } from "@astryxdesign/core/theme";
import { neutralTheme } from "@astryxdesign/theme-neutral/built";
import { MemoTimeline } from "../src/MemoTimeline";
import "../src/style.css";

const memo = {
  id: "00000000-0000-7000-8000-000000000080",
  orderKey: "80",
  ordinal: 80,
  createdAt: "2026-03-20T12:00:00.000Z",
  updatedAt: "2026-03-21T12:00:00.000Z",
  memo: "Startup memo",
};

ReactDOM.createRoot(document.getElementById("root")!).render(
  <Theme theme={neutralTheme}>
    <MemoTimeline
      revision={1}
      playbackMeasureId={memo.id}
      playbackState="Paused"
      loadWindow={async (anchor) => ({
        measures: [memo],
        revision: 1,
        startIndex: 1,
        totalCount: 1,
        anchorIndex: "aroundMeasureId" in anchor ? 1 : null,
      })}
      onLoadError={(error) => {
        throw error;
      }}
    >
      <div />
    </MemoTimeline>
  </Theme>,
);
