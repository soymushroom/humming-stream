// PROTOTYPE (throwaway): send the three rejection cases from the handoff in ONE batch
// to the dry-run tool, and check that all violations come back together.
import { connect } from "./host.mjs";

const host = connect();
await host.ready;
const caps = await host.call({ type: "getNotationCapabilities", chords: ["G"] });
const note = caps.singleNotes.find((n) => n === "E4") ?? caps.singleNotes[10];
const perc = Object.entries(caps.fx).find(([k]) => k === "percussionFx")?.[1]?.[0];
console.log("single note", note, "percussion fx", perc);

const chord = (beatOffset, duration = "1/1") => ({
  beatOffset, duration, kind: "chord", notation: "G", articulation: "strumDown", shape: "shape1",
});
const single = (beatOffset, duration, extra = {}) => ({
  beatOffset, duration, kind: "singleNote", notation: note, articulation: "normal", ...extra,
});

const measures = [
  { timeSignature: "1/1", notes: [single("0/1", "1/1"), chord("0/1")] }, // case 1: chord + single at the same instant
  { timeSignature: "1/1", notes: [single("0/1", "2/1"), chord("1/1"), single("3/2", "1/1", { articulation: "legatoSlide", connectedBy: "slide" })].map((n) => {
    if (n.connectedBy) { delete n.articulation; }
    return n;
  }) }, // case 2: connection across a chord
  { timeSignature: "1/1", notes: [{ beatOffset: "0/1", duration: "1/4", kind: "fx", notation: perc ?? "1", articulation: "percussionFx" }, chord("1/16")] }, // case 3a
  { timeSignature: "1/1", notes: [{ beatOffset: "0/1", duration: "1/4", kind: "fx", notation: perc ?? "1", articulation: "percussionFx" }, chord("1/32")] }, // case 3b
  { timeSignature: "1/1", notes: [{ beatOffset: "0/1", duration: "1/4", kind: "playKey", notation: caps.playKeys[0] }, chord("1/16")] }, // case 3c
];

const status = await host.call({ type: "getPlaybackStatus" });
const batch = { operations: [{ op: "appendMeasures", measures }], expectedRevision: status.revision };
const verdict = await host.call({ type: "validateScoreBatch", ...batch });
console.log("validate ->", JSON.stringify(verdict, null, 1));
const after = await host.call({ type: "getPlaybackStatus" });
console.log("revision before/after validate:", status.revision, after.revision);

const applied = await host.call({ type: "applyScoreBatch", ...batch });
console.log("apply (rejected, scratch score only) ->", applied.error?.code, applied.error?.details?.length, "details");
console.log("revision after rejected apply:", (await host.call({ type: "getPlaybackStatus" })).revision);
host.close();
