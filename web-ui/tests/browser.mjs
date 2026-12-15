import assert from "node:assert/strict";
import { accessSync, constants, rmSync } from "node:fs";
import { createServer as createNetServer } from "node:net";
import { resolve } from "node:path";
import { chromium } from "playwright";
import { WebSocketServer } from "ws";
import { createServer } from "vite";

let measures = Array.from({ length: 12 }, (_, index) => {
  const number = String(index + 1).padStart(2, "0");
  return {
    id: `m-${number}`,
    orderKey: `order-${number}`,
    createdAt: `2026-01-${number}T03:04:05.000Z`,
    updatedAt: `2026-01-${number}T06:07:08.000Z`,
    ...(index === 1
      ? { memo: "Generated memo from m-02" }
      : index === 5
        ? { memo: "Generated memo from m-06" }
        : {}),
    timeSignature: "4/4",
    notes:
      index === 0
        ? [
            {
              beatOffset: "0/1",
              duration: "1/4",
              kind: "singleNote",
              notation: "C4",
            },
            {
              beatOffset: "2/1",
              duration: "10/1",
              kind: "chord",
              notation: "C",
              articulation: "strumDown",
              shape: "shape1",
            },
            {
              beatOffset: "1/2",
              duration: "1/2",
              kind: "singleNote",
              notation: "E4",
              articulation: "normal",
            },
            {
              beatOffset: "1/1",
              duration: "1/4",
              kind: "playKey",
              notation: "noise",
            },
          ]
        : index === 4
          ? [
              {
                beatOffset: "1/1",
                duration: "1/1",
                kind: "chord",
                notation: "Am",
                articulation: "normal",
              },
            ]
          : [],
  };
});

const state = {
  playback: {
    state: "Stopped",
    position: null,
    revision: 0,
    lastError: null,
  },
  defaultBpm: 96,
  tempoPoints: [],
  playbackUnavailable: false,
  staleNextTempo: false,
  delayNextSkip: false,
  delayStatusAfterSkip: false,
  delayNextStatus: false,
  failStatusAfterSkip: false,
  failNextStatus: false,
  delayNextHydration: false,
  releaseHydration: null,
  bumpRevisionOnHydration: false,
  visibleMeasureCount: measures.length,
  commands: [],
  apiSocket: null,
  pcmSocket: null,
};

async function waitForSkipAfter(count) {
  const deadline = Date.now() + 3000;
  let skips = state.commands.filter((command) => command.type === "skipPlayback");
  while (skips.length === count && Date.now() < deadline) {
    await new Promise((resolveWait) => setTimeout(resolveWait, 10));
    skips = state.commands.filter((command) => command.type === "skipPlayback");
  }
  assert.equal(skips.length, count + 1, "one new skip command is received");
  return skips.at(-1);
}

async function waitForSeekAfter(count) {
  const deadline = Date.now() + 3000;
  let seeks = state.commands.filter((command) => command.type === "seekPlayback");
  while (seeks.length === count && Date.now() < deadline) {
    await new Promise((resolveWait) => setTimeout(resolveWait, 10));
    seeks = state.commands.filter((command) => command.type === "seekPlayback");
  }
  assert.equal(seeks.length, count + 1, "one new seek command is received");
  return seeks.at(-1);
}

async function waitForStatusAfter(count) {
  const deadline = Date.now() + 3000;
  let statuses = state.commands.filter((command) => command.type === "getPlaybackStatus");
  while (statuses.length === count && Date.now() < deadline) {
    await new Promise((resolveWait) => setTimeout(resolveWait, 10));
    statuses = state.commands.filter((command) => command.type === "getPlaybackStatus");
  }
  assert.ok(statuses.length > count, "a playback status update is received");
}

async function waitForPcmSocket() {
  const deadline = Date.now() + 5000;
  while (!state.pcmSocket && Date.now() < deadline)
    await new Promise((resolveWait) => setTimeout(resolveWait, 10));
  assert.ok(state.pcmSocket, "PCM socket connects");
  return state.pcmSocket;
}

const apiServer = new WebSocketServer({ host: "127.0.0.1", port: 0 });
await new Promise((resolveListen, reject) => {
  apiServer.once("listening", resolveListen);
  apiServer.once("error", reject);
});

apiServer.on("connection", (socket) => {
  state.apiSocket = socket;
  socket.on("message", (raw) => {
    const command = JSON.parse(raw.toString());
    state.commands.push(command);
    const reply = (value) => socket.send(JSON.stringify(value));
    const measureIndex = (id) => measures.findIndex((measure) => measure.id === id);
    switch (command.type) {
      case "subscribePcm":
        state.pcmSocket = socket;
        break;
      case "listMeasures": {
        const available = measures.slice(0, state.visibleMeasureCount);
        const start = command.afterOrderKey
          ? available.findIndex((measure) => measure.orderKey === command.afterOrderKey) + 1
          : 0;
        const page = available.slice(start, start + 4);
        reply({
          measures: page,
          nextCursor:
            start + page.length < available.length ? (page.at(-1)?.orderKey ?? null) : null,
        });
        break;
      }
      case "getMeasure":
        if (state.delayNextHydration) {
          state.delayNextHydration = false;
          state.releaseHydration = () => {
            if (socket.readyState === socket.OPEN) {
              if (state.bumpRevisionOnHydration) {
                state.bumpRevisionOnHydration = false;
                state.playback = { ...state.playback, revision: state.playback.revision + 1 };
              }
              reply({ measure: measures.find((measure) => measure.id === command.measureId) });
            }
          };
        } else {
          reply({ measure: measures.find((measure) => measure.id === command.measureId) });
        }
        break;
      case "getPlaybackStatus":
        if (state.failNextStatus) {
          state.failNextStatus = false;
          reply({ error: { code: "InternalError", message: "status unavailable" } });
        } else if (state.delayNextStatus) {
          const delay = state.delayNextStatus === true ? 1500 : state.delayNextStatus;
          state.delayNextStatus = false;
          setTimeout(() => {
            if (socket.readyState === socket.OPEN) reply(state.playback);
          }, delay);
        } else {
          reply(
            state.playbackUnavailable
              ? {
                  error: {
                    code: "PlaybackUnavailable",
                    message: "playback engine is not implemented",
                  },
                }
              : state.playback,
          );
        }
        break;
      case "getTempoMap":
        reply({
          defaultBpm: state.defaultBpm,
          points: state.tempoPoints,
          revision: state.playback.revision,
        });
        break;
      case "startPlayback":
        state.playback = { ...state.playback, state: "Playing", position: command.position };
        reply({});
        break;
      case "pausePlayback":
        state.playback = { ...state.playback, state: "Paused" };
        reply({});
        break;
      case "resumePlayback":
        state.playback = { ...state.playback, state: "Playing" };
        reply({});
        break;
      case "stopPlayback":
        state.playback = {
          ...state.playback,
          state: "Stopped",
          position: { measureId: measures[0].id, beatOffset: "0/1" },
        };
        reply({});
        break;
      case "skipPlayback": {
        const current = Math.max(
          0,
          measureIndex(state.playback.position?.measureId ?? measures[0].id),
        );
        const delta = command.direction === "next" ? command.measureCount : -command.measureCount;
        const destination = Math.max(0, Math.min(measures.length - 1, current + delta));
        state.playback = {
          ...state.playback,
          position: { measureId: measures[destination].id, beatOffset: "0/1" },
        };
        if (state.delayNextSkip) {
          state.delayNextSkip = false;
          setTimeout(() => {
            if (socket.readyState === socket.OPEN) reply({});
          }, 1500);
        } else {
          reply({});
          if (state.delayStatusAfterSkip) {
            state.delayNextStatus = state.delayStatusAfterSkip;
            state.delayStatusAfterSkip = false;
          }
          if (state.failStatusAfterSkip) {
            state.failStatusAfterSkip = false;
            state.failNextStatus = true;
          }
        }
        break;
      }
      case "seekPlayback": {
        state.playback = {
          ...state.playback,
          state:
            state.playback.state === "Stopped"
              ? "Paused"
              : state.playback.state === "WaitingForData"
                ? "Playing"
                : state.playback.state,
          position: command.position,
        };
        reply({});
        break;
      }
      case "setPlaybackTempo":
        if (state.staleNextTempo) {
          state.staleNextTempo = false;
          state.playback = { ...state.playback, revision: 7 };
          reply({ error: { code: "RevisionConflict", message: "stale revision" } });
        } else if (command.expectedRevision !== state.playback.revision) {
          reply({ error: { code: "RevisionConflict", message: "stale revision" } });
        } else {
          const position = state.playback.position ?? {
            measureId: measures[0].id,
            beatOffset: "0/1",
          };
          state.tempoPoints = state.tempoPoints.filter(
            (point) =>
              point.position.measureId !== position.measureId ||
              point.position.beatOffset !== position.beatOffset,
          );
          state.tempoPoints.push({ position, bpm: command.bpm });
          state.playback = { ...state.playback, revision: state.playback.revision + 1 };
          reply({
            revision: state.playback.revision,
            position,
          });
        }
        break;
      default:
        reply({ error: { code: "InvalidArgument", message: `Unknown command: ${command.type}` } });
    }
  });
});

const apiPort = apiServer.address().port;
const portProbe = createNetServer();
await new Promise((resolveListen) => portProbe.listen(0, "127.0.0.1", resolveListen));
const webPort = portProbe.address().port;
await new Promise((resolveClose) => portProbe.close(resolveClose));
const vite = await createServer({
  server: { host: "127.0.0.1", port: webPort },
  logLevel: "error",
});
let browser;
const profilePath = resolve(".browser-profile");

try {
  await vite.listen();
  const webPort = vite.httpServer.address().port;
  const chromePath = [
    process.env.CHROME_PATH,
    "C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
    "C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe",
  ]
    .filter(Boolean)
    .find((candidate) => {
      try {
        accessSync(candidate, constants.X_OK);
        return true;
      } catch {
        return false;
      }
    });
  assert.ok(chromePath, "Chrome or Edge must be installed for isolated browser tests");

  browser = await chromium.launchPersistentContext(profilePath, {
    executablePath: chromePath,
    headless: true,
    viewport: { width: 1280, height: 800 },
    args: ["--mute-audio", "--no-first-run", "--no-default-browser-check"],
  });
  const savedPlayback = state.playback;
  state.visibleMeasureCount = 0;
  const loadingPage = await browser.newPage();
  await loadingPage.addInitScript((url) => {
    window.__SCORE_WS_URL__ = url;
  }, `ws://127.0.0.1:${apiPort}`);
  await loadingPage.goto(`http://127.0.0.1:${webPort}`);
  await loadingPage.getByText("停止中", { exact: true }).waitFor();
  const loadingDock = loadingPage.getByRole("region", { name: "再生操作" });
  assert.equal(await loadingDock.getByText("再生状態: 停止中", { exact: true }).count(), 1);
  state.visibleMeasureCount = 1;
  state.playback = { ...state.playback, revision: 1 };
  await loadingPage.locator(".measure[data-measure-id]").waitFor({ timeout: 5000 });
  state.visibleMeasureCount = measures.length;
  state.playback = {
    state: "WaitingForData",
    position: { measureId: measures.at(-1).id, beatOffset: "95999/24000" },
    revision: 2,
    lastError: null,
  };
  await loadingPage.getByText("データ待機中", { exact: true }).waitFor();
  assert.equal(await loadingDock.getByText("再生状態: データ待機中", { exact: true }).count(), 1);
  await loadingPage.locator(".measure[data-measure-id]").nth(11).waitFor({ timeout: 5000 });
  assert.equal(await loadingPage.getByText("楽譜を読み込んでいます…", { exact: true }).count(), 0);
  await loadingPage.close();
  state.playback = savedPlayback;

  const savedMeasures = measures;
  measures = Array.from({ length: 36 }, (_, index) => ({
    id: `timeline-${index}`,
    orderKey: String(index).padStart(2, "0"),
    createdAt: "2026-01-01T00:00:00.000Z",
    updatedAt:
      index < 12
        ? "2026-01-14T02:00:00.000Z"
        : index < 24
          ? "2026-01-12T02:00:00.000Z"
          : "2026-01-16T02:00:00.000Z",
    memo:
      index === 0
        ? `# Heading\n\n- item\n\n> quote\n\n\`\`\`js\ncode()\n\`\`\`\n\n| A | B |\n| - | - |\n| 1 | 2 |\n\n<script>window.memoAttack = 1</script>\n\n[bad](javascript:alert(1))\n\n${Array.from({ length: 80 }, (_, line) => `Additional Markdown paragraph ${line + 1}.`).join("\n\n")}`
        : `Memo ${index}`,
    timeSignature: "4/4",
    notes: [],
  }));
  state.visibleMeasureCount = measures.length;
  const timelineContext = await browser.browser().newContext({
    viewport: { width: 1280, height: 800 },
    timezoneId: "America/Los_Angeles",
  });
  const timelinePage = await timelineContext.newPage();
  await timelinePage.addInitScript((url) => {
    window.__SCORE_WS_URL__ = url;
  }, `ws://127.0.0.1:${apiPort}`);
  await timelinePage.goto(`http://127.0.0.1:${webPort}`);
  const memoList = timelinePage.locator(".memo-list");
  await memoList.locator("[data-memo-id]").nth(35).waitFor();
  const review = timelinePage.getByRole("region", { name: "選択した生成メモ" });
  const monthInput = timelinePage.getByLabel("カレンダーの月");
  const currentMonth = await timelinePage.evaluate(() => {
    const now = new Date();
    return `${now.getFullYear()}-${String(now.getMonth() + 1).padStart(2, "0")}`;
  });
  assert.equal(await monthInput.inputValue(), currentMonth);
  assert.equal(await review.locator("article").count(), 0);
  assert.deepEqual(
    (
      await memoList
        .locator("[data-memo-id]")
        .evaluateAll((items) => items.map((item) => item.dataset.memoId))
    ).slice(0, 14),
    [
      ...Array.from({ length: 12 }, (_, index) => `timeline-${index + 12}`),
      "timeline-0",
      "timeline-1",
    ],
    "sort by instant then playback order",
  );
  await monthInput.fill("2026-01");
  const beforeCommands = state.commands.filter((command) =>
    ["startPlayback", "skipPlayback", "seekPlayback"].includes(command.type),
  ).length;
  const calendarTop = await timelinePage
    .locator(".memo-calendar")
    .evaluate((el) => el.getBoundingClientRect().top);
  await timelinePage.getByRole("button", { name: "2026-01-12", exact: true }).click();
  assert.equal(await review.locator("article").count(), 0, "calendar does not select a memo");
  assert.equal(
    await memoList.evaluate((list) => {
      const top = list.getBoundingClientRect().top;
      return [...list.querySelectorAll("[data-memo-id]")]
        .find((item) => item.getBoundingClientRect().bottom > top + 1)
        ?.getAttribute("data-memo-id");
    }),
    "timeline-0",
    "the first memo on the next local date is visible at the top",
  );
  assert.equal(
    state.commands.filter((command) =>
      ["startPlayback", "skipPlayback", "seekPlayback"].includes(command.type),
    ).length,
    beforeCommands,
    "calendar navigation does not change playback",
  );
  assert.equal(
    await timelinePage.locator(".memo-calendar").evaluate((el) => el.getBoundingClientRect().top),
    calendarTop,
  );
  await memoList.locator('[data-memo-id="timeline-0"]').click();
  assert.deepEqual(
    state.commands.filter((command) => command.type === "seekPlayback").at(-1),
    { type: "seekPlayback", position: { measureId: "timeline-0", beatOffset: "0/1" } },
    "memo selection seeks to the selected measure's first beat",
  );
  assert.equal(await monthInput.inputValue(), "2026-01");
  assert.equal(
    await timelinePage
      .getByRole("button", { name: "2026-01-13", exact: true })
      .getAttribute("aria-pressed"),
    "true",
  );
  assert.equal(await review.locator("h1").innerText(), "Heading");
  assert.equal(await review.locator("li").innerText(), "item");
  assert.equal(await review.locator("blockquote").innerText(), "quote");
  assert.equal(await review.locator("pre code").innerText(), "code()\n");
  assert.equal(await review.locator("table td").count(), 2);
  assert.equal(await review.locator("script").count(), 0);
  assert.match(await review.innerText(), /<script>window\.memoAttack = 1<\/script>/);
  assert.equal(await timelinePage.evaluate(() => window.memoAttack), undefined);
  assert.ok(!(await review.locator("a").getAttribute("href"))?.startsWith("javascript:"));
  await timelinePage.getByRole("button", { name: "2026-01-11", exact: true }).click();
  assert.equal(
    await review.locator("h1").innerText(),
    "Heading",
    "date navigation preserves selection",
  );
  assert.equal(
    await memoList.evaluate((list) => list.scrollTop),
    0,
    "same-day navigation reaches the first memo",
  );
  await timelinePage.getByRole("button", { name: "2026-01-31", exact: true }).click();
  assert.equal(await review.locator("h1").innerText(), "Heading");
  assert.equal(
    await memoList.evaluate((list) => list.scrollTop + list.clientHeight >= list.scrollHeight - 1),
    true,
  );
  assert.equal(
    state.commands.filter((command) =>
      ["startPlayback", "skipPlayback", "seekPlayback"].includes(command.type),
    ).length,
    beforeCommands + 1,
  );
  const workspace = timelinePage.locator(".workspace");
  const workspaceViewport = timelinePage.locator(".workspace-viewport");
  const scoreStage = timelinePage.locator(".score-stage");
  const dock = timelinePage.getByRole("region", { name: "再生操作" });
  const columnWidths = async () =>
    workspace.evaluate((element) => {
      const [timeline, score, reader] = [
        element.querySelector(".memo-timeline"),
        element.querySelector(".score-column"),
        element.querySelector(".memo-reader"),
      ];
      return [timeline, score, reader].map((column) => column.getBoundingClientRect().width);
    });
  let widths = await columnWidths();
  assert.deepEqual(widths, [300, widths[1], 500], "memo columns start at the approved widths");
  assert.ok(widths[1] >= 360, "the score retains its minimum width");
  const dockBounds = await dock.boundingBox();
  const stageBounds = await scoreStage.boundingBox();
  assert.equal(await dock.evaluate((element) => getComputedStyle(element).position), "absolute");
  assert.ok(dockBounds.width < stageBounds.width, "the transport floats inside the score column");
  assert.ok(
    Math.abs(dockBounds.x + dockBounds.width / 2 - (stageBounds.x + stageBounds.width / 2)) < 2,
    "the floating transport stays centered over the score",
  );

  const timelineSeparator = timelinePage.getByRole("separator", { name: "タイムライン幅を変更" });
  const timelineSeparatorBox = await timelineSeparator.boundingBox();
  await timelinePage.mouse.move(
    timelineSeparatorBox.x + timelineSeparatorBox.width / 2,
    timelineSeparatorBox.y + 24,
  );
  await timelinePage.mouse.down();
  await timelinePage.mouse.move(
    timelineSeparatorBox.x + timelineSeparatorBox.width / 2 - 20,
    timelineSeparatorBox.y + 24,
  );
  await timelinePage.mouse.up();
  widths = await columnWidths();
  assert.equal(widths[0], 280, "dragging the timeline separator narrows the column");
  const narrowedTimelineBox = await timelineSeparator.boundingBox();
  await timelinePage.mouse.move(
    narrowedTimelineBox.x + narrowedTimelineBox.width / 2,
    narrowedTimelineBox.y + 24,
  );
  await timelinePage.mouse.down();
  await timelinePage.mouse.move(
    narrowedTimelineBox.x + narrowedTimelineBox.width / 2 + 1000,
    narrowedTimelineBox.y + 24,
  );
  await timelinePage.mouse.up();
  widths = await columnWidths();
  assert.equal(widths[1], 360, "the score cannot be resized below its minimum width");

  const readerSeparator = timelinePage.getByRole("separator", { name: "Markdown幅を変更" });
  const readerSeparatorBox = await readerSeparator.boundingBox();
  await timelinePage.mouse.move(
    readerSeparatorBox.x + readerSeparatorBox.width / 2,
    readerSeparatorBox.y + 24,
  );
  await timelinePage.mouse.down();
  await timelinePage.mouse.move(
    readerSeparatorBox.x + readerSeparatorBox.width / 2 + 1000,
    readerSeparatorBox.y + 24,
  );
  await timelinePage.mouse.up();
  widths = await columnWidths();
  assert.equal(widths[2], 320, "the Markdown column cannot be resized below its minimum");
  await readerSeparator.focus();
  await timelinePage.keyboard.press("ArrowLeft");
  assert.equal((await columnWidths())[2], 340, "keyboard controls can widen the Markdown column");
  await timelinePage.keyboard.press("ArrowRight");
  assert.equal((await columnWidths())[2], 320, "keyboard controls can narrow the Markdown column");
  const expandedTimelineBox = await timelineSeparator.boundingBox();
  await timelinePage.mouse.move(
    expandedTimelineBox.x + expandedTimelineBox.width / 2,
    expandedTimelineBox.y + 24,
  );
  await timelinePage.mouse.down();
  await timelinePage.mouse.move(
    expandedTimelineBox.x + expandedTimelineBox.width / 2 - 1000,
    expandedTimelineBox.y + 24,
  );
  await timelinePage.mouse.up();
  widths = await columnWidths();
  assert.equal(widths[0], 240, "the timeline cannot be resized below its minimum width");

  await timelinePage.setViewportSize({ width: 700, height: 700 });
  assert.ok(
    await workspaceViewport.evaluate((element) => element.scrollWidth > element.clientWidth),
    "a narrow viewport keeps all three columns and scrolls horizontally",
  );
  widths = await columnWidths();
  assert.ok(widths[0] >= 240 && widths[1] >= 360 && widths[2] >= 320);
  await workspaceViewport.evaluate((element) => {
    element.scrollLeft = element.scrollWidth;
  });
  const readerPane = timelinePage.locator(".memo-reader");
  assert.ok(await readerPane.evaluate((element) => element.scrollHeight > element.clientHeight));
  await readerPane.evaluate((element) => {
    element.scrollTop = element.scrollHeight;
  });
  assert.ok(
    await readerPane.evaluate((element) => element.scrollTop > 0),
    "long Markdown remains vertically scrollable",
  );

  await timelinePage.reload();
  widths = await columnWidths();
  assert.deepEqual(widths, [300, widths[1], 500], "panel widths reset after reloading");
  await timelineContext.close();
  measures = savedMeasures;
  state.visibleMeasureCount = measures.length;
  state.playback = savedPlayback;

  const page = await browser.newPage();
  const browserErrors = [];
  page.on("pageerror", (error) => browserErrors.push(error.message));
  await page.addInitScript((url) => {
    window.__SCORE_WS_URL__ = url;
    const resume = AudioContext.prototype.resume;
    AudioContext.prototype.resume = function () {
      window.__audioGesture = navigator.userActivation.isActive;
      return resume.call(this);
    };
    const originalSetTimeout = window.setTimeout.bind(window);
    window.setTimeout = (callback, delay, ...args) =>
      originalSetTimeout(callback, delay === 10000 ? 1000 : delay, ...args);
  }, `ws://127.0.0.1:${apiPort}`);
  await page.goto(`http://127.0.0.1:${webPort}`, { waitUntil: "networkidle" });
  await page.getByText("API 接続中").waitFor();
  await page.locator(".measure[data-measure-id]").nth(11).waitFor();

  const timeline = page.getByRole("region", { name: "生成メモのタイムライン" });
  const reader = page.getByRole("region", { name: "選択した生成メモ" });
  assert.equal(await reader.locator("article").count(), 0, "no memo is selected initially");
  assert.deepEqual(
    await timeline
      .locator("[data-memo-id]")
      .evaluateAll((items) => items.map((item) => item.dataset.memoId)),
    ["m-02", "m-06"],
  );
  await page.getByText("音声: 切断中").waitFor();
  assert.equal(await page.getByRole("button", { name: "音声を有効化" }).isEnabled(), true);
  await page.getByRole("button", { name: "音声を有効化" }).click();
  await page.getByText("音声: 接続中").waitFor();
  await waitForPcmSocket();
  assert.equal(await page.evaluate(() => window.__audioGesture), true);
  state.pcmSocket.send(JSON.stringify({ type: "pcmSubscription", ok: true }));
  await page.getByText("音声: 購読承認済み（データ待ち）").waitFor();
  const pcmBlock = Buffer.alloc(4104);
  state.pcmSocket.send(pcmBlock);
  await page.getByText("音声: PCM受信中").waitFor();
  await page.getByRole("button", { name: "音声を切断" }).click();
  await page.getByText("音声: 切断中").waitFor();
  state.pcmSocket = null;
  await page.getByRole("button", { name: "音声を有効化" }).click();
  await waitForPcmSocket();
  state.pcmSocket.send(JSON.stringify({ type: "pcmSubscription", ok: false }));
  await page.getByText(/PCM subscription rejected/).waitFor();
  assert.equal(await page.getByRole("button", { name: "音声を有効化" }).isEnabled(), true);
  state.pcmSocket = null;
  await page.getByRole("button", { name: "音声を有効化" }).click();
  await waitForPcmSocket();
  state.pcmSocket.send(JSON.stringify({ type: "pcmSubscription", ok: true }));
  await page.getByText("音声: 購読承認済み（データ待ち）").waitFor();
  for (let block = 0; block < 4; block++) {
    const data = Buffer.alloc(4104);
    data.writeBigUInt64LE(BigInt(block * 512));
    state.pcmSocket.send(data);
  }
  state.pcmSocket = null;
  await page.getByText(/音声: 復旧中/).waitFor();
  await waitForPcmSocket();
  state.pcmSocket.send(JSON.stringify({ type: "pcmSubscription", ok: false }));
  await page.getByText(/PCM subscription rejected/).waitFor();
  assert.equal(await page.getByRole("button", { name: "音声を有効化" }).isEnabled(), true);
  state.pcmSocket = null;
  await page.getByRole("button", { name: "音声を有効化" }).click();
  await waitForPcmSocket();
  state.pcmSocket.send(JSON.stringify({ type: "pcmSubscription", ok: true }));
  await page.getByText("音声: 購読承認済み（データ待ち）").waitFor();
  state.pcmSocket.close();
  await page.getByText(/PCM WebSocket closed/).waitFor();
  assert.equal(await page.getByRole("button", { name: "音声を有効化" }).isEnabled(), true);
  for (const [scenario, expected] of [
    ["unsupported", "AudioWorklet is not supported"],
    ["rate", "AudioContext must support 48000 Hz"],
    ["failure", "synthetic audio startup failure"],
    ["resume", "synthetic resume failure"],
    ["hung-resume", "Audio startup timed out"],
    ["hung-module", "Audio startup timed out"],
  ]) {
    const unsupportedPage = await browser.newPage();
    await unsupportedPage.addInitScript(
      ({ url, scenario }) => {
        window.__SCORE_WS_URL__ = url;
        window.__audioAttempts = 0;
        if (scenario.startsWith("hung-")) {
          const setTimeout = window.setTimeout.bind(window);
          window.setTimeout = (callback, delay, ...args) =>
            setTimeout(callback, delay === 5000 ? 50 : delay, ...args);
        }
        window.AudioContext = class {
          constructor() {
            window.__audioAttempts++;
            if (scenario === "failure") throw new Error("synthetic audio startup failure");
            this.sampleRate = scenario === "rate" ? 44100 : 48000;
            this.state = "suspended";
            if (scenario === "resume") this.audioWorklet = { addModule: async () => {} };
            if (scenario.startsWith("hung-")) {
              this.audioWorklet = {
                addModule: () =>
                  scenario === "hung-module" ? new Promise(() => {}) : Promise.resolve(),
              };
            }
          }
          async resume() {
            if (scenario === "hung-resume") return new Promise(() => {});
            if (scenario === "hung-module") {
              this.state = "running";
              return;
            }
            throw new Error("synthetic resume failure");
          }
          async close() {
            this.state = "closed";
          }
        };
      },
      { url: `ws://127.0.0.1:${apiPort}`, scenario },
    );
    await unsupportedPage.goto(`http://127.0.0.1:${webPort}`);
    await unsupportedPage.getByRole("button", { name: "音声を有効化" }).click();
    await unsupportedPage.getByText(new RegExp(expected)).waitFor();
    assert.equal(
      await unsupportedPage.getByRole("button", { name: "音声を有効化" }).isEnabled(),
      true,
    );
    await unsupportedPage.getByText("API 接続中").waitFor();
    if (scenario.startsWith("hung-")) {
      await unsupportedPage.getByRole("button", { name: "音声を有効化" }).click();
      await unsupportedPage.waitForFunction(() => window.__audioAttempts === 2);
      await unsupportedPage.getByText(new RegExp(expected)).waitFor();
      assert.equal(
        await unsupportedPage.getByRole("button", { name: "音声を有効化" }).isEnabled(),
        true,
      );
    }
    await unsupportedPage.close();
  }

  assert.equal(await page.locator(".measure[data-measure-id]").count(), 12);
  assert.equal(await page.getByLabel("単音 C4").count(), 1);
  assert.equal(await page.getByLabel("Play Key noise").count(), 1);
  assert.equal(await page.getByLabel("コード C shape1", { exact: true }).count(), 1);
  assert.equal(await page.locator(".score-row").count(), 1);
  assert.equal(await page.getByText("96 BPM").count(), 1);
  assert.equal(
    await page.getByRole("button", { name: "再生", exact: true }).getAttribute("aria-label"),
    "再生",
  );
  assert.equal(await page.locator(".playhead").count(), 0, "beat-position bar is removed");
  assert.equal(
    await page.locator('[data-measure-id="m-02"] [data-continues-from-previous="true"]').count(),
    1,
    "a note crossing a bar line continues without restarting",
  );
  assert.equal(
    await page.locator('[data-measure-id="m-03"] [data-continues-from-previous="true"]').count(),
    1,
    "a note lasting several bars remains visible in each crossed measure",
  );
  assert.ok(state.commands.some((command) => command.type === "listMeasures"));
  assert.ok(state.commands.filter((command) => command.type === "getMeasure").length >= 12);
  assert.ok(state.commands.every((command) => !("requestId" in command)));
  assert.equal(
    await page.locator(".note.is-active, .note.is-completed").count(),
    0,
    "notes do not display playback progress",
  );
  assert.equal(
    await page.locator(".measure[data-current='true']").count(),
    0,
    "an unknown playback position must not mark the first measure current",
  );
  await page.getByRole("button", { name: "再生", exact: true }).click();
  await page.getByText("再生中", { exact: true }).waitFor();
  const playerDock = page.getByRole("region", { name: "再生操作" });
  assert.equal(await playerDock.getByText("再生状態: 再生中", { exact: true }).count(), 1);
  assert.deepEqual(
    state.commands.find((command) => command.type === "startPlayback"),
    { type: "startPlayback", position: { measureId: "m-01", beatOffset: "0/1" } },
  );
  await page.getByRole("button", { name: "一時停止" }).click();
  await page.getByText("一時停止", { exact: true }).waitFor();
  assert.equal(await playerDock.getByText("再生状態: 一時停止", { exact: true }).count(), 1);
  await page.getByRole("button", { name: "再生", exact: true }).click();
  await page.getByText("再生中", { exact: true }).waitFor();
  assert.ok(state.commands.some((command) => command.type === "resumePlayback"));
  await page.getByRole("button", { name: "停止", exact: true }).click();
  await page.getByText("停止中", { exact: true }).waitFor();

  state.playback = {
    ...state.playback,
    lastError: {
      code: "UnsupportedNotation",
      message: "unsupported pitch",
      revision: 0,
      position: { measureId: "m-02", beatOffset: "1/2" },
      details: [{ measureId: "m-02", noteIndex: 1, reason: "unmapped pitch" }],
    },
  };
  await page.getByText(/UnsupportedNotation/).waitFor({ timeout: 3000 });
  assert.match(await page.getByRole("alert").innerText(), /unsupported pitch/);
  assert.match(await page.getByRole("alert").innerText(), /m-02.*1\/2/);
  assert.match(await page.getByRole("alert").innerText(), /unmapped pitch/);
  assert.equal(await page.getByRole("button", { name: "再生", exact: true }).isDisabled(), true);
  assert.equal(await page.getByRole("button", { name: "1小節進む" }).isDisabled(), true);
  assert.equal(await page.getByRole("button", { name: "停止", exact: true }).isEnabled(), true);
  const startsBeforeErrorKey = state.commands.filter(
    (command) => command.type === "startPlayback",
  ).length;
  await page.evaluate(() => {
    document.body.tabIndex = -1;
    document.body.focus();
  });
  await page.keyboard.press("Space");
  assert.equal(
    state.commands.filter((command) => command.type === "startPlayback").length,
    startsBeforeErrorKey,
  );
  await page.getByRole("button", { name: "停止", exact: true }).click();
  assert.equal(
    await page.getByRole("button", { name: "再生", exact: true }).isDisabled(),
    true,
    "stop acknowledgement alone must not clear the error",
  );
  state.playback = { ...state.playback, lastError: null };
  await page.waitForFunction(() => !document.querySelector('[aria-label="再生"]').disabled);

  for (const [label, direction, count] of [
    ["1小節戻る", "previous", 1],
    ["4小節戻る", "previous", 4],
    ["8小節戻る", "previous", 8],
    ["1小節進む", "next", 1],
    ["4小節進む", "next", 4],
    ["8小節進む", "next", 8],
  ]) {
    if (label === "8小節進む") state.delayStatusAfterSkip = 300;
    const skipsBeforeClick = state.commands.filter(
      (command) => command.type === "skipPlayback",
    ).length;
    await page.getByRole("button", { name: label }).click();
    assert.deepEqual(
      await waitForSkipAfter(skipsBeforeClick),
      { type: "skipPlayback", direction, measureCount: count },
      `the ${label} command is sent with the API's exact arguments`,
    );
  }
  await page.waitForFunction(() => !document.querySelector('[aria-label="1小節戻る"]').disabled);
  const skipsBeforeKey = state.commands.filter((command) => command.type === "skipPlayback").length;
  await page.getByRole("button", { name: "1小節戻る" }).focus();
  await page.keyboard.press("Enter");
  assert.deepEqual(
    await waitForSkipAfter(skipsBeforeKey),
    { type: "skipPlayback", direction: "previous", measureCount: 1 },
    "native keyboard activation sends the named skip action",
  );
  await page.waitForFunction(() => !document.querySelector('[aria-label="再生"]').disabled);

  await page.evaluate(() => {
    document.body.tabIndex = -1;
    document.body.focus();
  });
  await page.keyboard.press("Space");
  await page.getByText("再生中", { exact: true }).waitFor();
  await page.keyboard.press("Space");
  await page.getByText("一時停止", { exact: true }).waitFor();
  await page.keyboard.press("Escape");
  await page.getByText("停止中", { exact: true }).waitFor();
  assert.ok(state.commands.some((command) => command.type === "pausePlayback"));

  await page.getByRole("button", { name: "譜面を縮小" }).focus();
  await page.keyboard.press("Enter");
  assert.equal(await page.getByText("95%", { exact: true }).count(), 1);
  await page.getByRole("button", { name: "譜面を拡大" }).focus();
  await page.keyboard.press("Enter");
  assert.equal(await page.getByText("100%", { exact: true }).count(), 1);
  for (let step = 0; step < 5; step++) {
    await page.getByRole("button", { name: "譜面を縮小" }).click();
  }
  assert.equal(await page.getByText("75%", { exact: true }).count(), 1);
  const wrappedRows = await page.locator(".score-row").count();
  assert.ok(wrappedRows > 1, "low zoom wraps at complete measure boundaries");
  assert.equal(await page.locator(".measure[data-measure-id]").count(), 12);
  assert.equal(await page.locator(".wrap-turn").count(), wrappedRows - 1);
  const perRow = await page.locator(".score-row").first().locator(".measure").count();
  const scoreWidth = await page.locator(".score-canvas").evaluate((element) => element.clientWidth);
  assert.equal(
    perRow,
    Math.max(1, Math.floor(scoreWidth / 171)),
    "row width uses the full viewport without reserving space for a beat-position bar",
  );

  for (let step = 0; step < 5; step++) {
    await page.getByRole("button", { name: "譜面を拡大" }).click();
  }
  const horizontalScroll = page.locator(".row-scroll").first();
  await horizontalScroll.hover();
  await page.mouse.wheel(350, 0);
  await page.waitForFunction(() => document.querySelector(".row-scroll").scrollLeft > 0);
  assert.equal(
    await page.getByRole("button", { name: "現在小節へ戻る" }).getAttribute("aria-pressed"),
    "false",
  );
  await page.getByRole("button", { name: "現在小節へ戻る" }).focus();
  await page.keyboard.press("Enter");
  assert.equal(
    await page.getByRole("button", { name: "現在小節へ戻る" }).getAttribute("aria-pressed"),
    "true",
  );
  await page.getByRole("button", { name: "8小節進む" }).click();
  await page.waitForFunction(() => document.querySelector(".row-scroll").scrollLeft > 0);
  assert.ok(await horizontalScroll.evaluate((element) => element.scrollLeft > 0));
  const setPlaybackPosition = async (measureId, beatOffset) => {
    const statusCount = state.commands.filter(
      (command) => command.type === "getPlaybackStatus",
    ).length;
    state.playback = {
      ...state.playback,
      state: "Playing",
      position: { measureId, beatOffset },
      lastError: null,
    };
    await waitForStatusAfter(statusCount);
    await page.waitForFunction(
      ({ id }) => {
        const measure = document.querySelector(`[data-measure-id="${id}"]`);
        return measure?.getAttribute("data-current") === "true";
      },
      { id: measureId },
    );
    await page.waitForTimeout(50);
  };
  await setPlaybackPosition("m-02", "0/1");
  assert.equal(
    await page.locator(".summary-item:nth-child(2) strong").innerText(),
    "2 / 12",
    "current measure remains visible without displaying beat progress",
  );
  const followedMeasure = await horizontalScroll.evaluate((element) => element.scrollLeft);
  await setPlaybackPosition("m-02", "2/1");
  await page.waitForTimeout(100);
  assert.equal(
    await horizontalScroll.evaluate((element) => element.scrollLeft),
    followedMeasure,
    "beat progress within a measure does not move the score",
  );
  await setPlaybackPosition("m-03", "0/1");
  assert.ok(
    (await horizontalScroll.evaluate((element) => element.scrollLeft)) > followedMeasure,
    "changing the current measure advances the score by a measure",
  );
  await setPlaybackPosition("m-02", "0/1");
  const expectedLocalDate = (value) =>
    page.evaluate(
      (timestamp) =>
        new Intl.DateTimeFormat(undefined, {
          dateStyle: "medium",
          timeStyle: "short",
        }).format(new Date(timestamp)),
      value,
    );
  const currentMeasureDates = page.locator(".measure-metadata");
  const memoPanel = page.locator(".generation-memo");
  await memoPanel.waitFor();
  assert.equal(await memoPanel.getByText("Generated memo from m-02").count(), 1);
  assert.equal(await memoPanel.locator(".memo-source-id").innerText(), "m-02");
  assert.equal(
    await memoPanel.locator("time").nth(0).innerText(),
    await expectedLocalDate(measures[1].createdAt),
  );
  assert.equal(
    await memoPanel.locator("time").nth(1).innerText(),
    await expectedLocalDate(measures[1].updatedAt),
  );
  const seeksBeforeMemoSelection = state.commands.filter(
    (command) => command.type === "seekPlayback",
  ).length;
  await page.locator('.memo-list [data-memo-id="m-06"]').click();
  assert.deepEqual(await waitForSeekAfter(seeksBeforeMemoSelection), {
    type: "seekPlayback",
    position: { measureId: "m-06", beatOffset: "0/1" },
  });
  assert.equal(await page.locator(".memo-reader").getByText("Generated memo from m-06").count(), 1);
  const seeksBeforeCalendarNavigation = state.commands.filter(
    (command) => command.type === "seekPlayback",
  ).length;
  await page.getByRole("button", { name: "2026-01-11", exact: true }).click();
  await page.waitForTimeout(50);
  assert.equal(
    state.commands.filter((command) => command.type === "seekPlayback").length,
    seeksBeforeCalendarNavigation,
    "calendar navigation only scrolls and never seeks",
  );
  await setPlaybackPosition("m-02", "0/1");
  assert.equal(
    await currentMeasureDates.locator("time").nth(0).getAttribute("datetime"),
    measures[1].createdAt,
  );
  await setPlaybackPosition("m-03", "0/1");
  assert.equal(
    await currentMeasureDates.locator("time").nth(0).getAttribute("datetime"),
    measures[2].createdAt,
  );
  assert.equal(
    await currentMeasureDates.locator("time").nth(1).getAttribute("datetime"),
    measures[2].updatedAt,
  );
  assert.equal(await currentMeasureDates.locator(".current-measure-id").innerText(), "m-03");
  assert.equal(
    await currentMeasureDates.locator("time").nth(0).innerText(),
    await expectedLocalDate(measures[2].createdAt),
  );
  assert.equal(
    await currentMeasureDates.locator("time").nth(1).innerText(),
    await expectedLocalDate(measures[2].updatedAt),
  );
  assert.equal(await memoPanel.locator(".memo-source-id").innerText(), "m-02");
  assert.equal(
    await memoPanel.locator("time").nth(0).innerText(),
    await expectedLocalDate(measures[1].createdAt),
  );
  assert.equal(
    await memoPanel.locator("time").nth(1).innerText(),
    await expectedLocalDate(measures[1].updatedAt),
  );
  const measureReadsBeforePolling = state.commands.filter(
    (command) => command.type === "getMeasure",
  ).length;
  await page.waitForTimeout(1600);
  assert.equal(
    state.commands.filter((command) => command.type === "getMeasure").length,
    measureReadsBeforePolling,
    "playback polling does not refetch measures or memos",
  );
  await page.getByRole("button", { name: "一時停止" }).click();
  await page.getByText("一時停止", { exact: true }).waitFor();
  assert.equal(await memoPanel.locator(".memo-source-id").innerText(), "m-02");
  await page.getByRole("button", { name: "再生", exact: true }).click();
  await page.getByText("再生中", { exact: true }).waitFor();
  await page.getByRole("button", { name: "1小節進む" }).click();
  await page.waitForFunction(
    () =>
      document.querySelector('[data-measure-id="m-04"]')?.getAttribute("data-current") === "true",
  );
  assert.equal(await memoPanel.locator(".memo-source-id").innerText(), "m-02");
  await page.getByRole("button", { name: "1小節戻る" }).click();
  await page.waitForFunction(
    () =>
      document.querySelector('[data-measure-id="m-03"]')?.getAttribute("data-current") === "true",
  );
  assert.equal(await memoPanel.locator(".memo-source-id").innerText(), "m-02");
  await setPlaybackPosition("m-04", "0/1");
  await setPlaybackPosition("m-07", "0/1");
  assert.equal(await memoPanel.locator(".memo-source-id").innerText(), "m-06");
  await setPlaybackPosition("m-03", "0/1");
  assert.equal(await memoPanel.locator(".memo-source-id").innerText(), "m-06");
  await setPlaybackPosition("m-01", "0/1");
  assert.equal(await memoPanel.locator(".memo-source-id").innerText(), "m-02");
  await setPlaybackPosition("m-07", "0/1");
  assert.equal(await memoPanel.locator(".memo-source-id").innerText(), "m-06");
  await page.getByRole("button", { name: "停止", exact: true }).click();
  await page.getByText("停止中", { exact: true }).waitFor();
  assert.equal(await memoPanel.locator(".memo-source-id").innerText(), "m-06");
  await page.reload({ waitUntil: "networkidle" });
  await page.locator(".measure[data-measure-id]").nth(11).waitFor();
  assert.equal(await page.locator(".generation-memo").count(), 0);
  await setPlaybackPosition("m-02", "0/1");
  await page.locator(".generation-memo").waitFor();
  state.playback = {
    ...state.playback,
    position: { measureId: "m-03", beatOffset: "0/1" },
  };
  assert.ok(state.apiSocket);
  state.apiSocket.terminate();
  await page.getByText("API 未接続").waitFor();
  await page.getByText("API 接続中").waitFor();
  await page.locator(".measure[data-measure-id]").nth(11).waitFor();
  assert.equal(await page.locator(".memo-source-id").innerText(), "m-02");
  state.playback = {
    ...state.playback,
    position: { measureId: "m-07", beatOffset: "0/1" },
  };
  assert.ok(state.apiSocket);
  state.apiSocket.terminate();
  await page.getByText("API 未接続").waitFor();
  await page.getByText("API 接続中").waitFor();
  await page.locator(".measure[data-measure-id]").nth(11).waitFor();
  assert.equal(await page.locator(".memo-source-id").innerText(), "m-06");

  const originalMeasures = measures;
  measures = measures.map((measure, index) => ({
    ...measure,
    id: index < 7 ? measure.id : `project-b-${String(index + 1).padStart(2, "0")}`,
    orderKey: `project-b-order-${String(index + 1).padStart(2, "0")}`,
    memo: undefined,
  }));
  state.playback = {
    ...state.playback,
    position: { measureId: measures[2].id, beatOffset: "0/1" },
    revision: state.playback.revision + 1,
  };
  assert.ok(state.apiSocket);
  state.apiSocket.terminate();
  await page.getByText("API 未接続").waitFor();
  await page.getByText("API 接続中").waitFor();
  await page.locator(`[data-measure-id="${measures[11].id}"]`).waitFor();
  assert.equal(await page.locator(".generation-memo").count(), 0);
  assert.equal(await page.locator(".current-measure-id").innerText(), "m-03");
  measures = originalMeasures;
  state.playback = {
    ...state.playback,
    state: "Stopped",
    position: { measureId: measures[0].id, beatOffset: "0/1" },
    lastError: null,
  };
  await page.reload({ waitUntil: "networkidle" });
  await page.locator(".measure[data-measure-id]").nth(11).waitFor();
  assert.equal(
    await page.locator(".note.is-active, .note.is-completed").count(),
    0,
    "notes are not highlighted according to playback progress",
  );

  const commandsBeforeTyping = state.commands.length;
  const bpmInput = page.getByRole("spinbutton", { name: "テンポ BPM" });
  await bpmInput.fill("0");
  await bpmInput.press("Enter");
  assert.equal(
    state.commands
      .slice(commandsBeforeTyping)
      .filter((command) => command.type === "setPlaybackTempo").length,
    0,
    "a non-positive BPM is rejected before it reaches the API",
  );
  await bpmInput.fill("112.5");
  assert.equal(
    state.commands
      .slice(commandsBeforeTyping)
      .filter((command) => command.type === "setPlaybackTempo").length,
    0,
    "typing alone never sends a tempo command",
  );
  const revisionBeforeTempo = state.playback.revision;
  state.staleNextTempo = true;
  await bpmInput.press("Enter");
  await page.getByText("112.5 BPM").waitFor();
  const tempoWrites = state.commands.filter((command) => command.type === "setPlaybackTempo");
  assert.equal(tempoWrites.at(-2).bpm, 112.5);
  assert.equal(tempoWrites.at(-2).expectedRevision, revisionBeforeTempo);
  assert.equal(tempoWrites.at(-1).bpm, 112.5);
  assert.equal(tempoWrites.at(-1).expectedRevision, 7);
  const staleWriteIndex = state.commands.lastIndexOf(tempoWrites.at(-2));
  const retryIndex = state.commands.lastIndexOf(tempoWrites.at(-1));
  assert.ok(
    state.commands
      .slice(staleWriteIndex + 1, retryIndex)
      .some((command) => command.type === "getPlaybackStatus"),
    "a stale revision triggers a fresh status read before the retry",
  );
  assert.ok(tempoWrites.every((command) => !("requestId" in command)));

  state.playback = {
    state: "WaitingForData",
    position: { measureId: "m-06", beatOffset: "2/1" },
    revision: state.playback.revision,
    lastError: null,
  };
  await page.getByText("データ待機中", { exact: true }).waitFor();
  await page.getByRole("button", { name: "再生", exact: true }).focus();
  await page.keyboard.press("Enter");
  await page.getByText("再生中", { exact: true }).waitFor();
  assert.deepEqual(
    state.commands.filter((command) => command.type === "startPlayback").at(-1),
    { type: "startPlayback", position: { measureId: "m-06", beatOffset: "2/1" } },
    "restarting while waiting uses the saved playback position",
  );
  const beforeTimeout = state.commands.length;
  state.delayNextSkip = true;
  state.delayNextHydration = true;
  state.bumpRevisionOnHydration = true;
  await page.getByRole("button", { name: "1小節進む" }).click();
  await page
    .getByRole("alert")
    .getByText(/操作の結果は不明/)
    .waitFor();
  await page.getByText("API 未接続").waitFor();
  assert.equal(await page.getByRole("button", { name: "1小節進む" }).isDisabled(), true);
  await page.getByText("API 接続中").waitFor();
  while (!state.releaseHydration) await new Promise((resolveWait) => setTimeout(resolveWait, 5));
  assert.equal(
    await page.getByRole("button", { name: "1小節進む" }).isDisabled(),
    true,
    "transport stays disabled until the score and current status have been reloaded",
  );
  state.releaseHydration();
  await page.locator(".measure[data-measure-id]").nth(11).waitFor();
  await page.getByText("7 / 12", { exact: true }).waitFor();
  assert.equal(await page.getByRole("button", { name: "1小節進む" }).isEnabled(), true);
  assert.match(
    await page.getByRole("alert").innerText(),
    /操作の結果は不明/,
    "reconnection does not erase the uncertain result warning",
  );
  assert.equal(
    state.commands
      .slice(beforeTimeout)
      .filter(
        (command) =>
          command.type === "skipPlayback" &&
          command.direction === "next" &&
          command.measureCount === 1,
      ).length,
    1,
    "an uncertain skip is never automatically replayed",
  );
  assert.ok(
    state.commands.slice(beforeTimeout).some((command) => command.type === "listMeasures"),
    "the score is reloaded on the new connection",
  );
  assert.ok(
    state.commands
      .slice(beforeTimeout)
      .filter((command) => command.type === "listMeasures" && !command.afterOrderKey).length >= 2,
    "a revision change during reloading triggers a fresh score read",
  );
  await page.getByRole("button", { name: "1小節進む" }).click();
  await page.getByText("8 / 12", { exact: true }).waitFor();
  const beforeStatusTimeout = state.commands.length;
  state.delayStatusAfterSkip = true;
  await page.getByRole("button", { name: "1小節進む" }).click();
  await page.getByText("API 未接続").waitFor();
  const statusFailureMessage = await page.getByRole("alert").innerText();
  assert.match(
    statusFailureMessage,
    /操作は成功.*状態.*確認/,
    "a successful skip followed by a failed status read must be reported as successful but unconfirmed",
  );
  assert.doesNotMatch(
    statusFailureMessage,
    /操作の結果は不明/,
    "the UI must not imply that the already acknowledged skip has an unknown result",
  );
  assert.equal(await page.getByRole("button", { name: "1小節進む" }).isDisabled(), true);
  await page.getByText("API 接続中").waitFor();
  await page.getByText("9 / 12", { exact: true }).waitFor();
  assert.match(await page.getByRole("alert").innerText(), /操作は成功.*状態.*確認/);
  assert.equal(
    state.commands
      .slice(beforeStatusTimeout)
      .filter(
        (command) =>
          command.type === "skipPlayback" &&
          command.direction === "next" &&
          command.measureCount === 1,
      ).length,
    1,
    "an acknowledged skip must never be automatically repeated",
  );

  const beforeStatusError = state.commands.length;
  state.failStatusAfterSkip = true;
  await page.getByRole("button", { name: "1小節進む" }).click();
  await page.getByText("API 未接続").waitFor();
  assert.match(await page.getByRole("alert").innerText(), /操作は成功.*状態.*確認/);
  assert.equal(
    await page.getByRole("button", { name: "1小節進む" }).isDisabled(),
    true,
    "even a status error without a transport timeout invalidates the displayed state",
  );
  await page.getByText("API 接続中").waitFor();
  await page.getByText("10 / 12", { exact: true }).waitFor();
  assert.equal(
    state.commands
      .slice(beforeStatusError)
      .filter(
        (command) =>
          command.type === "skipPlayback" &&
          command.direction === "next" &&
          command.measureCount === 1,
      ).length,
    1,
    "a status error does not replay a successful skip",
  );
  const lastError = state.playback.lastError;
  delete state.playback.lastError;
  await page.getByText("API 未接続").waitFor();
  assert.equal(
    await page.getByRole("button", { name: "再生", exact: true }).isDisabled(),
    true,
    "a server without lastError cannot enable transport",
  );
  assert.match(await page.getByRole("alert").innerText(), /再生状態を確認できません/);
  state.playback.lastError = lastError;
  await page.getByText("API 接続中").waitFor();
  await page.waitForFunction(() => !document.querySelector('[aria-label="1小節進む"]').disabled);
  state.playbackUnavailable = true;
  await page.getByText("再生エンジン未提供", { exact: true }).waitFor();
  assert.equal(
    await playerDock.getByText("再生状態: 再生エンジン未提供", { exact: true }).count(),
    1,
  );
  assert.equal(await page.getByRole("button", { name: "再生", exact: true }).isDisabled(), true);
  assert.deepEqual(browserErrors, [], `browser runtime errors: ${browserErrors.join("; ")}`);
  console.log(
    "Browser UI tests passed: API normalization, note continuation, controls, keyboard, wrapping, follow, tempo conflict.",
  );
} finally {
  await browser?.close();
  await vite.close();
  await new Promise((resolveClose) => apiServer.close(resolveClose));
  rmSync(profilePath, { recursive: true, force: true });
}
