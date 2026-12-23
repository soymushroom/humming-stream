// PROTOTYPE (throwaway): check filtered capabilities and the revision of the scratch score.
import { connect } from "./host.mjs";

const host = connect();
await host.ready;
const full = await host.call({ type: "getNotationCapabilities" });
const small = await host.call({ type: "getNotationCapabilities", chords: ["G", "Em", "Nope"] });
console.log("full bytes", JSON.stringify(full).length, "filtered bytes", JSON.stringify(small).length);
console.log("unknownChords", small.unknownChords, "chords", small.chords);
console.log("shapes for G", JSON.stringify(small.chordAllowedShapeArticulations?.G).slice(0, 300));
console.log("defaults", JSON.stringify(small.chordDefaultShapes));
console.log("status", JSON.stringify(await host.call({ type: "getPlaybackStatus" })));
host.close();
