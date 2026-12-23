import assert from "node:assert/strict";
import { accessSync, constants, rmSync } from "node:fs";
import { resolve } from "node:path";
import { chromium } from "playwright";
import { WebSocketServer } from "ws";
import { createServer } from "vite";
import { memoWindow } from "./memo-fixture.mjs";

const measures = Array.from({ length: 120 }, (_, index) => ({
  id: `00000000-0000-7000-8000-${String(index + 1).padStart(12, "0")}`,
  orderKey: String(index + 1).padStart(16, "0"),
  ordinal: index + 1,
  createdAt: "2026-01-01T00:00:00.000Z",
  updatedAt: new Date(Date.UTC(2026, 0, index + 1, 12)).toISOString(),
  memo: `Memo ${index + 1}`,
  timeSignature: "4/4",
  notes: [],
}));
const state = {
  position: { measureId: measures[0].id, beatOffset: "0/1" },
  playback: "Paused",
  revision: 1,
  commands: [],
  delayAnchor: false,
  anchorDelayed: false,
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
      if (state.delayAnchor && command.aroundMeasureId && command.limit > 1) {
        state.delayAnchor = false;
        state.anchorDelayed = true;
        setTimeout(() => {
          if (socket.readyState === socket.OPEN) socket.send(JSON.stringify(response));
        }, 600);
        return;
      }
    } else if (command.type === "listMeasures") {
      let start = command.fromOrdinal ? command.fromOrdinal - 1 : 0;
      let end = measures.length;
      if (command.afterOrderKey)
        start = measures.findIndex((measure) => measure.orderKey === command.afterOrderKey) + 1;
      if (command.beforeOrderKey) {
        end = measures.findIndex((measure) => measure.orderKey === command.beforeOrderKey);
        start = Math.max(0, end - command.limit);
      } else end = Math.min(end, start + command.limit);
      const page = measures.slice(start, end);
      response = {
        measures: page,
        revision: state.revision,
        totalCount: measures.length,
        nextCursor: null,
      };
    } else if (command.type === "getMeasure") {
      response = { measure: measures.find((measure) => measure.id === command.measureId) };
    } else if (command.type === "getTempoMap") {
      response = { defaultBpm: 120, points: [], revision: state.revision };
    } else if (command.type === "getScoreContinuations") {
      response = { notes: [], revision: state.revision };
    } else if (command.type === "getPlaybackStatus") {
      response = {
        state: state.playback,
        position: state.position,
        revision: state.revision,
        lastError: null,
        warnings: [],
      };
    } else if (command.type === "seekPlayback") {
      state.position = command.position;
      if (state.playback === "Stopped") state.playback = "Paused";
      else if (state.playback === "WaitingForData") state.playback = "Playing";
    }
    socket.send(JSON.stringify(response));
  }),
);
const vite = await createServer({ server: { host: "127.0.0.1", port: 0 }, logLevel: "error" });
const profilePath = resolve(".memo-window-profile");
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
  assert.ok(chrome);
  browser = await chromium.launchPersistentContext(profilePath, {
    executablePath: chrome,
    headless: true,
    viewport: { width: 1280, height: 800 },
    timezoneId: "UTC",
  });
  const componentPage = await browser.newPage();
  await componentPage.goto(
    `http://127.0.0.1:${vite.httpServer.address().port}/tests/memo-startup.html`,
  );
  await componentPage
    .locator('[data-memo-id="00000000-0000-7000-8000-000000000080"][aria-pressed="true"]')
    .waitFor({ timeout: 5000 });
  assert.match(await componentPage.locator(".memo-reader").innerText(), /Startup memo/);
  assert.equal(
    await componentPage
      .locator('.memo-calendar [role="gridcell"]:has(button[data-date="2026-03-21"])')
      .getAttribute("aria-selected"),
    "true",
  );
  await componentPage.close();
  const page = await browser.newPage();
  await page.addInitScript((url) => {
    window.__SCORE_WS_URL__ = url;
  }, `ws://127.0.0.1:${server.address().port}`);
  await page.goto(`http://127.0.0.1:${vite.httpServer.address().port}`);
  await page.locator(`[data-memo-id="${measures[0].id}"][aria-pressed="true"]`).waitFor();
  assert.ok((await page.locator("[data-memo-id]").count()) < 30, "memo details are bounded");
  assert.ok(state.commands.some((command) => command.type === "listMemoWindow"));
  const list = page.locator(".memo-list");
  await list.evaluate((element) => {
    element.scrollTop = element.scrollHeight;
  });
  await page.locator(`[data-memo-id="${measures[119].id}"]`).waitFor();
  assert.equal(
    await page.locator(`[data-memo-id="${measures[0].id}"]`).count(),
    0,
    "old details are evicted",
  );
  assert.match(await page.locator(".memo-reader").innerText(), /Memo 1/);
  await list.evaluate((element) => {
    element.scrollTop = 0;
  });
  await page.locator(`[data-memo-id="${measures[0].id}"]`).waitFor();
  assert.equal(
    await page.locator(`[data-memo-id="${measures[119].id}"]`).count(),
    0,
    "reverse scroll reloads and evicts",
  );
  state.playback = "Playing";
  state.position = { measureId: measures[79].id, beatOffset: "0/1" };
  await page.locator(`[data-memo-id="${measures[79].id}"][aria-pressed="true"]`).waitFor();
  assert.match(await page.locator(".memo-reader").innerText(), /Memo 80/);
  assert.ok(
    (await list.evaluate((element) => element.scrollTop)) > 0,
    "playback follows an unloaded memo",
  );
  const seekCount = state.commands.filter((command) => command.type === "seekPlayback").length;
  await page.locator('.memo-calendar button[data-date="2026-03-22"]').click();
  await page.locator(`[data-memo-id="${measures[80].id}"]`).waitFor();
  assert.match(await page.locator(".memo-reader").innerText(), /Memo 80/);
  assert.equal(state.position.measureId, measures[79].id, "calendar browsing does not seek");
  assert.equal(state.playback, "Playing", "calendar browsing does not alter playback state");
  assert.equal(
    state.commands.filter((command) => command.type === "seekPlayback").length,
    seekCount,
  );
  await page.locator(`[data-memo-id="${measures[80].id}"]`).click();
  for (
    let attempt = 0;
    state.commands.filter((c) => c.type === "seekPlayback").length === seekCount && attempt < 100;
    attempt++
  )
    await new Promise((ok) => setTimeout(ok, 20));
  assert.deepEqual(state.commands.filter((command) => command.type === "seekPlayback").at(-1), {
    type: "seekPlayback",
    position: { measureId: measures[80].id, beatOffset: "0/1" },
  });
  assert.equal(state.playback, "Playing");
  for (const [before, after] of [
    ["Paused", "Paused"],
    ["Stopped", "Paused"],
    ["WaitingForData", "Playing"],
  ]) {
    state.playback = before;
    await page.waitForTimeout(900);
    const count = state.commands.filter((command) => command.type === "seekPlayback").length;
    await page.locator(`[data-memo-id="${measures[80].id}"]`).click();
    for (
      let attempt = 0;
      state.commands.filter((c) => c.type === "seekPlayback").length === count && attempt < 100;
      attempt++
    )
      await new Promise((ok) => setTimeout(ok, 20));
    assert.equal(state.playback, after, `seek transition from ${before}`);
  }
  state.playback = "Stopped";
  state.position = { measureId: measures[79].id, beatOffset: "0/1" };
  state.delayAnchor = true;
  state.anchorDelayed = false;
  const startupPage = await browser.newPage();
  await startupPage.addInitScript((url) => {
    window.__SCORE_WS_URL__ = url;
  }, `ws://127.0.0.1:${server.address().port}`);
  await startupPage.goto(`http://127.0.0.1:${vite.httpServer.address().port}`);
  for (let attempt = 0; !state.anchorDelayed && attempt < 200; attempt++)
    await new Promise((ok) => setTimeout(ok, 10));
  assert.equal(state.anchorDelayed, true);
  await startupPage.locator(".memo-list").evaluate((element) => {
    element.style.flex = "0 0 150px";
  });
  await startupPage.locator(`[data-memo-id="${measures[79].id}"][aria-pressed="true"]`).waitFor();
  assert.match(await startupPage.locator(".memo-reader").innerText(), /Memo 80/);
  await startupPage.close();
  for (const measure of measures) delete measure.memo;
  state.revision++;
  await page.waitForFunction(() => document.querySelector(".memo-reader").innerText === "", null, {
    timeout: 5000,
  });
  const emptyPage = await browser.newPage();
  await emptyPage.addInitScript((url) => {
    window.__SCORE_WS_URL__ = url;
  }, `ws://127.0.0.1:${server.address().port}`);
  await emptyPage.goto(`http://127.0.0.1:${vite.httpServer.address().port}`);
  await emptyPage.locator(".measure").first().waitFor();
  await emptyPage.waitForTimeout(300);
  assert.equal(await emptyPage.locator("[data-memo-id]").count(), 0);
  assert.equal(await emptyPage.locator(".memo-reader").innerText(), "");
  const today = new Date().toISOString().slice(0, 10);
  assert.equal(
    await emptyPage
      .locator(`.memo-calendar [role="gridcell"]:has(button[data-date="${today}"])`)
      .getAttribute("aria-selected"),
    "true",
  );
  await emptyPage.close();
  console.log("Bounded memo window browser tests passed.");
} finally {
  await browser?.close();
  await vite.close();
  for (const client of server.clients) client.terminate();
  await new Promise((ok) => server.close(ok));
  rmSync(profilePath, { recursive: true, force: true });
}
