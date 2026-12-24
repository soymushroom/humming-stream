// PROTOTYPE (throwaway): print measure ids/ordinals of the scratch score (port 18765 only).
import { connect } from "./host.mjs";

const host = connect();
await host.ready;
console.log(JSON.stringify(await host.call({ type: "getPlaybackStatus" })));
const list = await host.call({ type: "listMeasures", limit: 1000, summaryOnly: true });
console.log(JSON.stringify(list).slice(0, 1500));
host.close();
