import assert from "node:assert/strict";
import { accessSync, constants, rmSync } from "node:fs";
import { resolve } from "node:path";
import { chromium } from "playwright";
import { WebSocketServer } from "ws";
import { createServer } from "vite";
import { memoWindow } from "./memo-fixture.mjs";

const measures = Array.from({ length: 100 }, (_, index) => ({
  id: `00000000-0000-7000-8000-${String(index + 1).padStart(12, "0")}`,
  orderKey: String(index + 1).padStart(16, "0"),
  ordinal: index + 1,
  createdAt: "2026-01-01T00:00:00.000Z",
  updatedAt: "2026-01-01T00:00:00.000Z",
  ...(index === 79 ? { memo: "Far memo" } : {}),
  timeSignature: "4/4",
  ...(index === 0
    ? {
        tempoChanges: [
          { beatOffset: "0/1", bpm: 96 },
          { beatOffset: "2/1", bpm: 108 },
        ],
      }
    : {}),
  notes:
    index === 0
      ? [{ beatOffset: "0/1", duration: "2400/1", kind: "singleNote", notation: "C4" }]
      : index === 46
        ? [
            {
              beatOffset: "0/1",
              duration: "24/1",
              kind: "chord",
              notation: "G",
              articulation: "strumDown",
            },
          ]
        : [],
}));
const state = {
  position: { measureId: measures[0].id, beatOffset: "0/1" },
  playback: "Stopped",
  revision: 1,
  bumpOnStartLookup: false,
  commands: [],
};
const server = new WebSocketServer({ host: "127.0.0.1", port: 0 });
await new Promise((ok) => server.once("listening", ok));
server.on("connection", (socket) =>
  socket.on("message", (raw) => {
    const command = JSON.parse(raw.toString());
    state.commands.push(command);
    let response = {};
    if (command.type === "listMemoWindow") {
      response = memoWindow(measures, command, state.revision);
    } else if (command.type === "listMeasures") {
      if (state.bumpOnStartLookup && command.fromOrdinal === 1 && !command.summaryOnly) {
        state.bumpOnStartLookup = false;
        state.revision++;
      }
      let start = 0;
      let end = measures.length;
      if (command.fromOrdinal) start = command.fromOrdinal - 1;
      if (command.afterOrderKey)
        start = measures.findIndex((measure) => measure.orderKey === command.afterOrderKey) + 1;
      if (command.beforeOrderKey)
        end = measures.findIndex((measure) => measure.orderKey === command.beforeOrderKey);
      if (command.beforeOrderKey) start = Math.max(0, end - command.limit);
      else end = Math.min(end, start + command.limit);
      const page = measures.slice(start, end);
      response = {
        measures: command.summaryOnly
          ? page.map(({ notes: _notes, timeSignature: _timeSignature, ...summary }) => summary)
          : page,
        revision: state.revision,
        totalCount: measures.length,
        nextCursor: command.beforeOrderKey
          ? start > 0
            ? page[0].orderKey
            : null
          : end < measures.length
            ? page.at(-1).orderKey
            : null,
      };
    } else if (command.type === "getMeasure") {
      response = { measure: measures.find((measure) => measure.id === command.measureId) };
    } else if (command.type === "getScoreContinuations") {
      const target = measures.find((measure) => measure.id === command.measureId);
      response = {
        revision: state.revision,
        notes: [
          ...(target.ordinal === 1
            ? []
            : [
                {
                  ...measures[0].notes[0],
                  duration: `${2400 - 4 * (target.ordinal - 1)}/1`,
                },
              ]),
          ...(target.ordinal > 47 && target.ordinal < 53
            ? [
                {
                  ...measures.find((measure) => measure.notes[0]?.notation === "G").notes[0],
                  duration: `${24 - 4 * (target.ordinal - 47)}/1`,
                },
              ]
            : []),
        ],
      };
    } else if (command.type === "getPlaybackStatus") {
      response = {
        state: state.playback,
        position: state.position,
        revision: state.revision,
        lastError: null,
        warnings: [],
      };
    } else if (command.type === "startPlayback") {
      state.playback = "Playing";
      state.position = command.position;
    } else if (command.type === "pausePlayback") {
      state.playback = "Paused";
    } else if (command.type === "stopPlayback") {
      state.playback = "Stopped";
      state.position = { measureId: measures[0].id, beatOffset: "0/1" };
    } else if (command.type === "seekPlayback") {
      state.position = command.position;
      if (state.playback === "Stopped") state.playback = "Paused";
    }
    socket.send(JSON.stringify(response));
  }),
);
const vite = await createServer({ server: { host: "127.0.0.1", port: 0 }, logLevel: "error" });
const profilePath = resolve(".score-window-profile");
let browser;
try {
  await vite.listen();
  const chrome = [
    process.env.CHROME_PATH,
    "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
    "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
  ]
    .filter(Boolean)
    .find((path) => {
      try {
        accessSync(path, constants.X_OK);
        return true;
      } catch {
        return false;
      }
    });
  assert.ok(chrome, "Chrome or Edge must be installed");
  browser = await chromium.launchPersistentContext(profilePath, {
    executablePath: chrome,
    headless: true,
    viewport: { width: 1280, height: 800 },
  });
  const page = await browser.newPage();
  await page.addInitScript((url) => {
    window.__SCORE_WS_URL__ = url;
  }, `ws://127.0.0.1:${server.address().port}`);
  await page.goto(`http://127.0.0.1:${vite.httpServer.address().port}`);
  await page.locator(".measure").first().waitFor();
  assert.equal(
    state.commands.some((command) => command.type === "getTempoMap"),
    false,
    "score window startup reads measure-scoped tempo without the tempo map command",
  );
  await page.getByRole("button", { name: "再生", exact: true }).waitFor({ state: "visible" });
  assert.ok((await page.locator(".measure").count()) < 20, "initial score details are bounded");
  assert.ok(
    state.commands.filter((c) => c.type === "getMeasure").length < 20,
    "initial loading does not hydrate the entire score",
  );
  assert.equal(await page.locator(".measure").first().getAttribute("data-ordinal"), "1");
  await page.locator(`[data-memo-id="${measures[79].id}"]`).waitFor();
  assert.equal(
    await page.locator(`[data-measure-id="${measures[79].id}"]`).count(),
    0,
    "memo list remains complete without retaining distant score details",
  );
  await page.getByRole("button", { name: "再生", exact: true }).click();
  await page.waitForFunction(() => !document.querySelector('[aria-label="一時停止"]').disabled);
  assert.ok(
    (await page.locator("#score-canvas").evaluate((el) => el.scrollLeft)) < 10,
    "the first measure stays at the start while playing",
  );
  state.position = { measureId: measures[1].id, beatOffset: "0/1" };
  await page.locator(`[data-measure-id="${measures[1].id}"][data-current="true"]`).waitFor();
  await page.locator(`[data-memo-id="${measures[79].id}"]`).click();
  await page.locator(`[data-measure-id="${measures[79].id}"][data-current="true"]`).waitFor();
  assert.equal(state.playback, "Playing", "timeline seek preserves playing state");
  state.position = { measureId: measures[50].id, beatOffset: "0/1" };
  await page.locator(`[data-measure-id="${measures[50].id}"]`).waitFor({ timeout: 5000 });
  const current = page.locator(`[data-measure-id="${measures[50].id}"]`);
  assert.equal(await current.getAttribute("data-ordinal"), "51");
  await current.locator('[data-continues-from-previous="true"]').first().waitFor({ timeout: 5000 });
  assert.ok(
    await current
      .locator(".measure-head")
      .innerText()
      .then((text) => text.includes("51") && text.includes(measures[50].id.slice(-12))),
  );
  const offset = await page.locator("#score-canvas").evaluate((canvas) => {
    const current = canvas.querySelector('[data-current="true"]');
    return current.getBoundingClientRect().left - canvas.getBoundingClientRect().left;
  });
  assert.ok(offset > 180 && offset < 260, `playing measure is second visible: ${offset}`);
  assert.ok((await page.locator(".measure").count()) < 20, "seek evicts old details");
  assert.equal(await page.locator(`[data-measure-id="${measures[0].id}"]`).count(), 0);
  const continuationReads = state.commands.filter((c) => c.type === "getScoreContinuations").length;
  state.position = { measureId: measures[51].id, beatOffset: "0/1" };
  await page.locator(`[data-measure-id="${measures[51].id}"][data-current="true"]`).waitFor();
  await page
    .locator(`[data-measure-id="${measures[51].id}"]`)
    .getByLabel("コード G 継続")
    .waitFor();
  await page.waitForTimeout(100);
  assert.equal(
    state.commands.filter((c) => c.type === "getScoreContinuations").length,
    continuationReads,
    "adjacent playback reuses bounded continuation state",
  );
  await page.getByRole("button", { name: "一時停止" }).click();
  const canvas = page.locator("#score-canvas");
  const beforePaging = state.commands.filter(
    (c) => c.type === "listMeasures" && c.beforeOrderKey,
  ).length;
  await canvas.evaluate((el) => {
    el.scrollLeft -= 3 * 228;
    el.dispatchEvent(new Event("scroll"));
  });
  for (let attempt = 0; attempt < 100; attempt++) {
    if (
      state.commands.filter((c) => c.type === "listMeasures" && c.beforeOrderKey).length >
      beforePaging
    )
      break;
    await new Promise((ok) => setTimeout(ok, 20));
  }
  assert.ok(
    state.commands.filter((c) => c.type === "listMeasures" && c.beforeOrderKey).length >
      beforePaging,
    "scrolling backward fetches the preceding order-key range",
  );
  await canvas.evaluate((el) => {
    el.scrollLeft = 0;
    el.dispatchEvent(new Event("scroll"));
  });
  await page.locator(`[data-measure-id="${measures[0].id}"]`).waitFor();
  assert.ok((await canvas.evaluate((el) => el.scrollLeft)) < 10, "paused scroll is preserved");
  await page.locator(`[data-memo-id="${measures[79].id}"]`).click();
  for (let attempt = 0; state.position.measureId !== measures[79].id && attempt < 100; attempt++)
    await new Promise((ok) => setTimeout(ok, 20));
  assert.equal(
    state.position.measureId,
    measures[79].id,
    "timeline seek reaches an unloaded measure",
  );
  assert.equal(state.playback, "Paused", "seeking preserves paused state");
  assert.ok(
    (await canvas.evaluate((el) => el.scrollLeft)) < 10,
    "paused seeking preserves manual scroll",
  );
  await canvas.evaluate((el) => {
    el.scrollLeft = 3 * 228;
    el.dispatchEvent(new Event("scroll"));
  });
  await page.locator(`[data-measure-id="${measures[9].id}"]`).waitFor();
  assert.ok(
    state.commands.some((c) => c.type === "listMeasures" && c.beforeOrderKey),
    "backward navigation uses an order-key range",
  );
  assert.ok(
    state.commands.some((c) => c.type === "listMeasures" && c.afterOrderKey),
    "forward navigation uses an order-key range",
  );
  assert.ok((await page.locator(".measure").count()) < 20, "reload remains bounded");
  await canvas.evaluate((el) => {
    el.scrollLeft = 0;
    el.dispatchEvent(new Event("scroll"));
  });
  const secondId = measures[1].id;
  measures.splice(1, 0, {
    ...measures[0],
    id: "00000000-0000-7000-8000-999999999999",
    orderKey: "0000000000000001a",
    notes: [],
  });
  measures.forEach((measure, index) => {
    measure.ordinal = index + 1;
  });
  state.revision++;
  await page.locator(`[data-measure-id="${secondId}"][data-ordinal="3"]`).waitFor();
  measures.splice(1, 1);
  measures.forEach((measure, index) => {
    measure.ordinal = index + 1;
  });
  state.revision++;
  await page.locator(`[data-measure-id="${secondId}"][data-ordinal="2"]`).waitFor();
  await page.getByRole("button", { name: "停止", exact: true }).click();
  await page.waitForFunction(() => document.querySelector('[aria-label="停止"]').disabled);
  await canvas.evaluate((el) => {
    el.scrollLeft = 70 * 228;
    el.dispatchEvent(new Event("scroll"));
  });
  await page.locator(`[data-measure-id="${measures[70].id}"]`).waitFor();
  state.bumpOnStartLookup = true;
  await page.getByRole("button", { name: "再生", exact: true }).click();
  await page.waitForFunction(() => !document.querySelector('[aria-label="一時停止"]').disabled);
  assert.equal(
    state.position.measureId,
    measures[0].id,
    "starting while scrolled away still starts at the beginning of the score",
  );
  assert.equal(state.bumpOnStartLookup, false, "start tolerates a newly observed score revision");
  console.log("Bounded score window browser tests passed.");
} finally {
  await browser?.close();
  await vite.close();
  for (const client of server.clients) client.terminate();
  await new Promise((ok) => server.close(ok));
  rmSync(profilePath, { recursive: true, force: true });
}
