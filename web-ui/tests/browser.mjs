import assert from "node:assert/strict";
import { accessSync, constants, rmSync } from "node:fs";
import { resolve } from "node:path";
import { chromium } from "playwright";
import { WebSocketServer } from "ws";
import { createServer } from "vite";
import { memoWindow } from "./memo-fixture.mjs";

const measures = Array.from({ length: 12 }, (_, index) => ({
  id: index === 3 ? "measure-123456789012" : `m-${String(index + 1).padStart(2, "0")}`,
  orderKey: `order-${String(index + 1).padStart(2, "0")}`,
  ordinal: index + 1,
  createdAt: "2026-01-01T00:00:00.000Z",
  updatedAt: `2026-01-${String(index + 1).padStart(2, "0")}T12:00:00.000Z`,
  ...(index === 0
    ? {
        tempoChanges: [
          { beatOffset: "0/1", bpm: 96 },
          { beatOffset: "2/1", bpm: 108 },
        ],
      }
    : {}),
  ...(index === 1
    ? {
        memo: "# Memo heading\n\nFirst line\ncontinued line\n\nSecond paragraph.\n\n- item\n\n| A | B |\n| - | - |\n| 1 | 2 |\n\n<script>window.memoAttack = 1</script>\n\n[bad](javascript:alert(1))",
      }
    : index === 5
      ? { memo: "Second memo", updatedAt: "2026-01-02T12:00:00.000Z" }
      : index === 8
        ? { memo: "Later memo" }
        : {}),
  timeSignature: "4/4",
  notes:
    index === 0
      ? [
          { beatOffset: "0/1", duration: "1/4", kind: "singleNote", notation: "C4" },
          {
            beatOffset: "2/1",
            duration: "10/1",
            kind: "chord",
            notation: "C",
            articulation: "strumDown",
            shape: "shape1",
          },
          { beatOffset: "1/1", duration: "1/4", kind: "playKey", notation: "noise" },
          {
            beatOffset: "3/1",
            duration: "1/4",
            kind: "fx",
            notation: "64",
            articulation: "harmonicsFx",
          },
        ]
      : [],
}));
const state = {
  playback: { state: "Stopped", position: null, revision: 0, lastError: null, warnings: [] },
  commands: [],
  pcmSocket: null,
  apiSocket: null,
  playbackUnavailable: false,
  failStatusAfterSkip: false,
  failNextStatus: false,
  delayNextSkip: false,
  delayNextHydration: false,
  releaseHydration: null,
};
const server = new WebSocketServer({ host: "127.0.0.1", port: 0 });
await new Promise((ok, fail) => {
  server.once("listening", ok);
  server.once("error", fail);
});
server.on("connection", (socket) => {
  socket.on("message", (raw) => {
    const command = JSON.parse(raw.toString());
    if (command.type !== "subscribePcm") state.apiSocket = socket;
    state.commands.push(command);
    const reply = (value) => socket.send(JSON.stringify(value));
    switch (command.type) {
      case "listMemoWindow":
        reply(memoWindow(measures, command, state.playback.revision));
        break;
      case "subscribePcm":
        state.pcmSocket = socket;
        reply({ type: "pcmSubscription", ok: true });
        break;
      case "listMeasures": {
        let start = command.fromOrdinal
          ? command.fromOrdinal - 1
          : command.afterOrderKey
            ? measures.findIndex((measure) => measure.orderKey === command.afterOrderKey) + 1
            : 0;
        const end = command.beforeOrderKey
          ? measures.findIndex((measure) => measure.orderKey === command.beforeOrderKey)
          : Math.min(measures.length, start + command.limit);
        if (command.beforeOrderKey) start = Math.max(0, end - command.limit);
        const page = measures.slice(start, end);
        const response = {
          measures: command.summaryOnly
            ? page.map(({ notes: _notes, timeSignature: _timeSignature, ...summary }) => summary)
            : page,
          revision: state.playback.revision,
          totalCount: measures.length,
          nextCursor: command.beforeOrderKey
            ? start > 0
              ? page[0].orderKey
              : null
            : end < measures.length
              ? page.at(-1).orderKey
              : null,
        };
        if (state.delayNextHydration && !command.summaryOnly && command.fromOrdinal === 1) {
          state.delayNextHydration = false;
          state.releaseHydration = () => {
            state.playback = { ...state.playback, revision: state.playback.revision + 1 };
            if (socket.readyState === socket.OPEN) reply(response);
          };
        } else reply(response);
        break;
      }
      case "getMeasure":
        if (state.delayNextHydration) {
          state.delayNextHydration = false;
          state.releaseHydration = () => {
            state.playback = { ...state.playback, revision: state.playback.revision + 1 };
            if (socket.readyState === socket.OPEN)
              reply({ measure: measures.find((measure) => measure.id === command.measureId) });
          };
        } else {
          reply({ measure: measures.find((measure) => measure.id === command.measureId) });
        }
        break;
      case "getScoreContinuations": {
        const index = measures.findIndex((measure) => measure.id === command.measureId);
        const remaining = 12 - index * 4;
        reply({
          revision: state.playback.revision,
          notes:
            index > 0 && remaining > 0
              ? [{ ...measures[0].notes[1], beatOffset: "0/1", duration: `${remaining}/1` }]
              : [],
        });
        break;
      }
      case "getPlaybackStatus":
        if (state.failNextStatus) {
          state.failNextStatus = false;
          reply({ error: { code: "InternalError", message: "status unavailable" } });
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
        const index = Math.max(
          0,
          measures.findIndex((measure) => measure.id === state.playback.position?.measureId),
        );
        const delta = command.direction === "next" ? command.measureCount : -command.measureCount;
        const target = Math.max(0, Math.min(measures.length - 1, index + delta));
        state.playback = {
          ...state.playback,
          position: { measureId: measures[target].id, beatOffset: "0/1" },
        };
        if (state.delayNextSkip) {
          state.delayNextSkip = false;
          setTimeout(() => {
            if (socket.readyState === socket.OPEN) reply({});
          }, 1600);
        } else {
          reply({});
        }
        if (state.failStatusAfterSkip) {
          state.failStatusAfterSkip = false;
          state.failNextStatus = true;
        }
        break;
      }
      case "seekPlayback":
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
      default:
        reply({ error: { code: "InvalidArgument", message: "Unknown command" } });
    }
  });
});
const vite = await createServer({ server: { host: "127.0.0.1", port: 0 }, logLevel: "error" });
let browser;
const profilePath = resolve(".browser-profile");
try {
  await vite.listen();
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
  assert.ok(chromePath, "Chrome or Edge must be installed");
  browser = await chromium.launchPersistentContext(profilePath, {
    executablePath: chromePath,
    headless: true,
    viewport: { width: 1280, height: 800 },
    timezoneId: "Asia/Tokyo",
    args: ["--mute-audio", "--no-first-run", "--no-default-browser-check"],
  });
  const page = await browser.newPage();
  const errors = [];
  page.on("pageerror", (error) => errors.push(error.message));
  await page.addInitScript((url) => {
    window.__SCORE_WS_URL__ = url;
    const originalSetTimeout = window.setTimeout.bind(window);
    window.setTimeout = (callback, delay, ...args) =>
      originalSetTimeout(callback, delay === 10000 ? 800 : delay, ...args);
    const resume = AudioContext.prototype.resume;
    AudioContext.prototype.resume = function () {
      window.__audioGesture = navigator.userActivation.isActive;
      return resume.call(this);
    };
  }, `ws://127.0.0.1:${server.address().port}`);
  await page.goto(`http://127.0.0.1:${vite.httpServer.address().port}`);
  await page.locator(".measure").first().waitFor();
  assert.equal(
    state.commands.some((command) => command.type === "getTempoMap"),
    false,
    "initial score loading does not depend on the retired tempo map command",
  );

  assert.equal(await page.getByText("HUMMING STREAM").count(), 0);
  assert.equal(await page.getByText(/BPM|API 接続|再生状態:/).count(), 0);
  assert.equal(await page.getByRole("button", { name: /譜面を拡大|譜面を縮小/ }).count(), 0);
  assert.equal(await page.locator(".score-context, .live-error").count(), 0);
  assert.equal(await page.getByRole("region", { name: "生成メモのタイムライン" }).count(), 1);
  assert.equal(await page.getByRole("region", { name: "スコア" }).count(), 1);
  assert.equal(await page.getByRole("region", { name: "選択した生成メモ" }).count(), 1);
  assert.equal(await page.locator(".score-row").count(), 1);
  assert.equal(
    await page.locator('[data-measure-id="m-01"] .measure-head strong').innerText(),
    "01 · m-01",
  );
  assert.equal(
    await page.locator('[data-measure-id="m-02"] .measure-head strong').innerText(),
    "02 · m-02",
  );
  assert.equal(
    await page.locator('[data-measure-id="measure-123456789012"] .measure-head strong').innerText(),
    "04 · 123456789012",
  );
  const scoreGeometry = () =>
    page.locator("#score-canvas").evaluate((canvas) => {
      const measure = canvas.querySelector(".measure");
      const body = measure.querySelector(".measure-body");
      const note = body.querySelector(".note");
      const dock = document.querySelector(".player-dock");
      return {
        canvasHeight: canvas.clientHeight,
        scrollHeight: canvas.scrollHeight,
        measureHeight: measure.getBoundingClientRect().height,
        bodyHeight: body.getBoundingClientRect().height,
        noteHeight: note.getBoundingClientRect().height,
        noteFontSize: getComputedStyle(note).fontSize,
        noteTop: note.getBoundingClientRect().top - body.getBoundingClientRect().top,
        guideTop:
          body.querySelector("span").getBoundingClientRect().top - body.getBoundingClientRect().top,
        dockBottom: dock.getBoundingClientRect().bottom,
      };
    });
  const normalScore = await scoreGeometry();
  assert.ok(Math.abs(normalScore.measureHeight - (normalScore.canvasHeight - 24)) < 2);
  await page.setViewportSize({ width: 1280, height: 1080 });
  const tallScore = await scoreGeometry();
  assert.ok(tallScore.measureHeight > normalScore.measureHeight + 250);
  assert.ok(tallScore.noteTop > normalScore.noteTop);
  assert.ok(tallScore.guideTop > normalScore.guideTop);
  assert.equal(tallScore.noteHeight, normalScore.noteHeight);
  assert.equal(tallScore.noteFontSize, normalScore.noteFontSize);
  await page.setViewportSize({ width: 1280, height: 180 });
  const shortScore = await scoreGeometry();
  assert.ok(shortScore.measureHeight >= 220);
  assert.ok(shortScore.scrollHeight > shortScore.canvasHeight);
  assert.ok(Math.abs(shortScore.dockBottom - 180) < 2);
  assert.ok(
    await page.locator("#score-canvas").evaluate((element) => {
      element.scrollTop = element.scrollHeight;
      return element.scrollTop > 0;
    }),
  );
  assert.ok(Math.abs((await scoreGeometry()).dockBottom - 180) < 2);
  await page.setViewportSize({ width: 1280, height: 800 });
  assert.equal(await page.getByLabel("単音 C4").count(), 1);
  assert.equal(await page.getByLabel("コード C shape1", { exact: true }).count(), 1);
  assert.equal(await page.getByLabel("Play Key noise").count(), 1);
  assert.equal(await page.getByLabel("FX 64").count(), 1);
  await page.locator('[data-memo-id="m-09"]').waitFor();
  assert.deepEqual(
    await page
      .locator(".memo-list [data-memo-id]")
      .evaluateAll((items) => items.map((item) => item.dataset.memoId)),
    ["m-02", "m-06", "m-09"],
  );
  const timelineItem = page.locator('[data-memo-id="m-02"]');
  for (const label of [
    "小節No 2",
    "小節ID m-02",
    "作成日時 2026/01/01 09:00",
    "更新日時 2026/01/02 21:00",
  ]) {
    assert.equal(await timelineItem.getByRole("group", { name: label, exact: true }).count(), 1);
  }
  assert.equal(await timelineItem.locator(".memo-measure-title").count(), 0);
  const chipFlow = await timelineItem.locator(".memo-measure-metadata").evaluate((container) => {
    const chips = [...container.querySelectorAll('[role="group"]')];
    const rows = Map.groupBy(chips, (chip) => chip.getBoundingClientRect().top);
    const rowBoxes = [...rows.values()].map((row) =>
      row.map((chip) => chip.getBoundingClientRect()),
    );
    const style = getComputedStyle(container);
    const preview = container.nextElementSibling.getBoundingClientRect();
    return {
      flexWrap: style.flexWrap,
      count: chips.length,
      rows: rows.size,
      rowGap: style.rowGap,
      columnGap: style.columnGap,
      chipLineGap:
        Math.min(...rowBoxes[1].map((box) => box.top)) -
        Math.max(...rowBoxes[0].map((box) => box.bottom)),
      chipBodyGap: preview.top - Math.max(...rowBoxes.at(-1).map((box) => box.bottom)),
    };
  });
  assert.equal(chipFlow.flexWrap, "wrap");
  assert.equal(chipFlow.count, 4);
  assert.ok(chipFlow.rows > 1, "all timeline chips share one wrapping flow");
  assert.ok(
    Math.abs(chipFlow.chipLineGap - parseFloat(chipFlow.columnGap)) < 0.1,
    `wrapped chip rows use the same gap as adjacent chips: ${JSON.stringify(chipFlow)}`,
  );
  assert.ok(
    Math.abs(chipFlow.chipBodyGap - 17) < 2,
    `chip-to-body spacing stays unchanged: ${JSON.stringify(chipFlow)}`,
  );
  assert.equal(
    await timelineItem.getByRole("group", { name: "小節No 2" }).locator("svg.lucide-hash").count(),
    1,
  );
  assert.equal(
    await timelineItem
      .getByRole("group", { name: /作成日時/ })
      .locator("svg.lucide-plus")
      .count(),
    1,
  );
  assert.equal(
    await timelineItem
      .getByRole("group", { name: /更新日時/ })
      .locator("svg.lucide-pencil")
      .count(),
    1,
  );
  assert.equal(await page.getByRole("separator", { name: "タイムライン幅を変更" }).count(), 0);
  const calendarGeometry = await page.locator(".memo-calendar").evaluate((wrapper) => {
    const wrapperBox = wrapper.getBoundingClientRect();
    const calendarBox = wrapper.firstElementChild.getBoundingClientRect();
    const style = getComputedStyle(wrapper);
    const leftPadding = parseFloat(style.paddingLeft);
    const rightPadding = parseFloat(style.paddingRight);
    const contentCenter = (wrapperBox.left + leftPadding + wrapperBox.right - rightPadding) / 2;
    return {
      paneWidth: wrapper.parentElement.getBoundingClientRect().width,
      leftPadding,
      rightPadding,
      centerOffset: Math.abs((calendarBox.left + calendarBox.right) / 2 - contentCenter),
      dividerWidth: parseFloat(
        getComputedStyle(wrapper.parentElement.nextElementSibling).borderLeftWidth,
      ),
      gridLeftMargin:
        wrapper.querySelector('[role="grid"] [role="columnheader"]').getBoundingClientRect().left -
        wrapper.parentElement.getBoundingClientRect().left,
      gridRightMargin:
        wrapper.parentElement.getBoundingClientRect().right -
        [...wrapper.querySelectorAll('[role="grid"] [role="columnheader"]')]
          .at(-1)
          .getBoundingClientRect().right,
    };
  });
  assert.equal(calendarGeometry.paneWidth, 300);
  assert.equal(calendarGeometry.leftPadding, calendarGeometry.rightPadding);
  assert.ok(calendarGeometry.centerOffset < 0.1);
  assert.equal(calendarGeometry.dividerWidth, 1);
  assert.ok(
    Math.abs(calendarGeometry.gridLeftMargin - calendarGeometry.gridRightMargin) < 1,
    `calendar grid has equal side margins: ${JSON.stringify(calendarGeometry)}`,
  );
  const timelineChipBoxes = await timelineItem.evaluate((item) => {
    const itemBox = item.getBoundingClientRect();
    return [...item.querySelectorAll('[role="group"]')].map((chip) => {
      const box = chip.getBoundingClientRect();
      return { left: box.left, right: box.right, itemLeft: itemBox.left, itemRight: itemBox.right };
    });
  });
  assert.ok(
    timelineChipBoxes.every((box) => box.left >= box.itemLeft && box.right <= box.itemRight),
    `metadata chips fit the fixed timeline width: ${JSON.stringify(timelineChipBoxes)}`,
  );
  const previewGeometry = await page.locator('[data-memo-id="m-02"]').evaluate((item) => {
    const preview = item.querySelector(".line-clamp-2");
    const style = getComputedStyle(preview);
    return {
      previewHeight: preview.getBoundingClientRect().height,
      lineHeight: parseFloat(style.lineHeight),
      previewBottom: preview.getBoundingClientRect().bottom,
      contentBottom:
        item.getBoundingClientRect().bottom - parseFloat(getComputedStyle(item).paddingBottom),
    };
  });
  assert.ok(
    Math.abs(previewGeometry.previewHeight - previewGeometry.lineHeight * 2) <= 0.1 &&
      previewGeometry.previewBottom <= previewGeometry.contentBottom + 0.1,
    `two complete preview lines fit inside the timeline item: ${JSON.stringify(previewGeometry)}`,
  );
  state.playback = {
    ...state.playback,
    state: "Playing",
    position: { measureId: "m-06", beatOffset: "0/1" },
  };
  await page.waitForFunction(
    () => document.querySelector('[data-memo-id="m-06"]')?.getAttribute("aria-pressed") === "true",
  );
  assert.equal(
    await page.locator(".memo-reader").innerText(),
    "m-06\n2026/01/01 09:00\n2026/01/02 21:00\nSecond memo",
  );
  state.playback = {
    ...state.playback,
    position: { measureId: "m-07", beatOffset: "0/1" },
  };
  await page.waitForFunction(
    () =>
      document.querySelector('[data-measure-id="m-07"]')?.getAttribute("data-current") === "true",
  );
  assert.equal(
    await page.locator('[data-measure-id="m-07"] .measure-head strong').innerText(),
    "07 · m-07",
  );
  assert.notEqual(
    await page
      .locator('[data-measure-id="m-07"]')
      .evaluate((element) => getComputedStyle(element).backgroundColor),
    await page
      .locator('[data-measure-id="m-06"]')
      .evaluate((element) => getComputedStyle(element).backgroundColor),
  );
  assert.equal(await page.locator('[data-memo-id="m-06"]').getAttribute("aria-pressed"), "true");
  state.playback = { ...state.playback, state: "Stopped", position: null };
  await page.waitForFunction(() => !document.querySelector('[aria-label="再生"]').disabled);
  await page.locator("#score-canvas").evaluate((element) => {
    element.scrollLeft = 0;
  });
  await page.locator('[data-measure-id="m-02"]').waitFor();
  assert.equal(
    await page.locator('[data-measure-id="m-02"] [data-continues-from-previous="true"]').count(),
    1,
  );
  assert.ok(state.commands.some((command) => command.type === "listMeasures"));
  assert.equal(state.commands.filter((command) => command.type === "getMeasure").length, 0);
  assert.ok(state.commands.every((command) => !("requestId" in command)));
  await page.getByRole("button", { name: "音声を有効化" }).click();
  await page.getByRole("button", { name: "音声を切断" }).waitFor();
  for (let attempt = 0; !state.pcmSocket && attempt < 100; attempt++)
    await new Promise((ok) => setTimeout(ok, 20));
  assert.ok(state.pcmSocket, "audio toggle subscribes to PCM");
  assert.equal(await page.evaluate(() => window.__audioGesture), true);
  await page.getByRole("button", { name: "音声を切断" }).click();
  await page.getByRole("button", { name: "音声を有効化" }).waitFor();

  const dock = page.getByRole("region", { name: "再生操作" });
  assert.equal(await dock.evaluate((element) => getComputedStyle(element).position), "sticky");
  await page.getByRole("button", { name: "再生", exact: true }).click();
  await page.waitForFunction(() => !document.querySelector('[aria-label="一時停止"]').disabled);
  assert.deepEqual(
    state.commands.find((command) => command.type === "startPlayback"),
    { type: "startPlayback", position: { measureId: "m-01", beatOffset: "0/1" } },
  );
  await page.getByRole("button", { name: "一時停止" }).click();
  await page.waitForFunction(() => !document.querySelector('[aria-label="再生"]').disabled);
  await page.getByRole("button", { name: "再生", exact: true }).click();
  await page.waitForFunction(() => !document.querySelector('[aria-label="一時停止"]').disabled);
  assert.ok(state.commands.some((command) => command.type === "resumePlayback"));
  for (const [label, direction, count] of [
    ["1小節戻る", "previous", 1],
    ["4小節戻る", "previous", 4],
    ["8小節戻る", "previous", 8],
    ["1小節進む", "next", 1],
    ["4小節進む", "next", 4],
    ["8小節進む", "next", 8],
  ]) {
    await page.getByRole("button", { name: label }).click();
    await page.waitForFunction(() => !document.querySelector('[aria-label="1小節進む"]').disabled);
    assert.deepEqual(state.commands.filter((command) => command.type === "skipPlayback").at(-1), {
      type: "skipPlayback",
      direction,
      measureCount: count,
    });
  }
  await page.evaluate(() => {
    document.body.tabIndex = -1;
    document.body.focus();
  });
  await page.keyboard.press("ArrowLeft");
  await page.waitForFunction(() => !document.querySelector('[aria-label="1小節進む"]').disabled);
  assert.deepEqual(state.commands.filter((command) => command.type === "skipPlayback").at(-1), {
    type: "skipPlayback",
    direction: "previous",
    measureCount: 1,
  });
  await page.keyboard.press("Space");
  await page.waitForFunction(() => !document.querySelector('[aria-label="再生"]').disabled);
  await page.evaluate(() => document.body.focus());
  await page.keyboard.press("Escape");
  await page.waitForFunction(() => document.querySelector('[aria-label="停止"]').disabled);
  assert.ok(state.commands.some((command) => command.type === "stopPlayback"));

  await page.locator('[data-memo-id="m-02"]').click();
  assert.deepEqual(state.commands.filter((command) => command.type === "seekPlayback").at(-1), {
    type: "seekPlayback",
    position: { measureId: "m-02", beatOffset: "0/1" },
  });
  assert.equal(await page.locator(".memo-reader h1").innerText(), "Memo heading");
  assert.equal(
    await page.locator(".memo-reader header").innerText(),
    "m-02\n2026/01/01 09:00\n2026/01/02 21:00",
  );
  const metadata = page.locator(".memo-reader header");
  for (const label of ["小節ID m-02", "作成日時 2026/01/01 09:00", "更新日時 2026/01/02 21:00"]) {
    const chip = metadata.getByRole("group", { name: label, exact: true });
    assert.equal(await chip.count(), 1);
    assert.ok((await chip.locator("svg").count()) >= 1);
  }
  const createdChip = metadata.getByRole("group", { name: /作成日時/ });
  const updatedChip = metadata.getByRole("group", { name: /更新日時/ });
  assert.equal(await createdChip.locator("svg").count(), 1);
  assert.equal(await createdChip.locator("svg.lucide-plus").count(), 1);
  assert.equal(await updatedChip.locator("svg").count(), 1);
  assert.equal(await updatedChip.locator("svg.lucide-pencil").count(), 1);
  assert.equal(await metadata.locator("svg.lucide-clock, svg.lucide-clock-plus").count(), 0);
  assert.equal(await metadata.locator("button, a, [role=button]").count(), 0);
  const chipBoxes = await metadata.locator("[aria-label]").evaluateAll((chips) =>
    chips.map((chip) => ({
      x: chip.getBoundingClientRect().x,
      y: chip.getBoundingClientRect().y,
    })),
  );
  assert.ok(chipBoxes[0].x < chipBoxes[1].x && chipBoxes[1].x < chipBoxes[2].x);
  assert.equal(chipBoxes[0].y, chipBoxes[2].y);
  assert.equal(await metadata.evaluate((element) => getComputedStyle(element).flexWrap), "wrap");
  await metadata.evaluate((element) => {
    element.style.width = "170px";
  });
  const wrappedRows = await metadata
    .locator('[role="group"]')
    .evaluateAll((chips) => chips.map((chip) => chip.getBoundingClientRect().y));
  assert.ok(wrappedRows[2] > wrappedRows[0], "chips wrap at narrow widths");
  await metadata.evaluate((element) => {
    element.style.width = "";
  });
  const paragraphs = page.locator(".memo-reader").getByRole("paragraph");
  assert.equal(await paragraphs.nth(0).innerText(), "First line continued line");
  assert.equal(await paragraphs.nth(1).innerText(), "Second paragraph.");
  const paragraphGap = await paragraphs
    .nth(0)
    .evaluate(
      (paragraph) =>
        paragraph.nextElementSibling.getBoundingClientRect().top -
        paragraph.getBoundingClientRect().bottom,
    );
  assert.ok(paragraphGap >= 12, "blank-line paragraphs have visible separation");
  assert.equal(await page.locator(".memo-reader li").innerText(), "item");
  assert.equal(await page.locator(".memo-reader table td").count(), 2);
  assert.equal(await page.locator(".memo-reader script").count(), 0);
  assert.equal(await page.evaluate(() => window.memoAttack), undefined);
  assert.equal(await page.locator('.memo-reader a[href^="javascript:"]').count(), 0);
  if (process.env.SCORE_UI_SCREENSHOT) {
    const scrollLeft = await page
      .locator("#score-canvas")
      .evaluate((element) => element.scrollLeft);
    await page.setViewportSize({ width: 1920, height: 1080 });
    await page.locator("#score-canvas").evaluate((element) => {
      element.scrollLeft = 0;
    });
    await page.locator('[data-measure-id="m-01"] .note').first().waitFor();
    await page.screenshot({ path: process.env.SCORE_UI_SCREENSHOT });
    await page.setViewportSize({ width: 1280, height: 800 });
    await page.locator("#score-canvas").evaluate((element, left) => {
      element.scrollLeft = left;
    }, scrollLeft);
  }
  await page.locator(".memo-list").evaluate((list) => {
    list.style.flex = "0 0 60px";
    list.scrollTop = 0;
  });
  await page.locator('.memo-calendar button[data-date="2026-01-04"]').click();
  const distances = await page.locator(".memo-list").evaluate((list) => {
    const top = list.getBoundingClientRect().top;
    return ["m-06", "m-09"].map((id) =>
      Math.abs(list.querySelector(`[data-memo-id="${id}"]`).getBoundingClientRect().top - top),
    );
  });
  assert.ok(distances[0] < distances[1], "empty day scrolls to nearest earlier memo");
  assert.equal(await page.locator(".memo-reader h1").innerText(), "Memo heading");
  await page.locator(".memo-list").evaluate((list) => {
    list.style.flex = "";
  });
  const seekCount = state.commands.filter((command) => command.type === "seekPlayback").length;
  await page
    .locator('.memo-calendar [role="gridcell"] button:not([aria-disabled="true"])')
    .first()
    .click();
  assert.equal(
    state.commands.filter((command) => command.type === "seekPlayback").length,
    seekCount,
  );
  assert.equal(await page.locator(".memo-reader h1").innerText(), "Memo heading");

  const workspace = page.locator(".workspace");
  const widths = () =>
    workspace.evaluate((element) =>
      [".memo-timeline", ".score-column", ".memo-reader"].map(
        (selector) => element.querySelector(selector).getBoundingClientRect().width,
      ),
    );
  assert.equal((await widths())[0], 300);
  const readerSeparator = page.getByRole("separator", { name: "Markdown幅を変更" });
  const separatorBox = await readerSeparator.boundingBox();
  await page.mouse.move(separatorBox.x + separatorBox.width / 2, separatorBox.y + 24);
  await page.mouse.down();
  await page.mouse.move(separatorBox.x + separatorBox.width / 2 - 20, separatorBox.y + 24);
  await page.mouse.up();
  assert.equal((await widths())[2], 520);
  assert.equal((await widths())[0], 300);
  await readerSeparator.focus();
  const skipsBeforeResize = state.commands.filter(
    (command) => command.type === "skipPlayback",
  ).length;
  await page.keyboard.press("ArrowLeft");
  assert.equal((await widths())[2], 540);
  assert.equal((await widths())[0], 300);
  assert.equal(
    state.commands.filter((command) => command.type === "skipPlayback").length,
    skipsBeforeResize,
  );
  await page.setViewportSize({ width: 700, height: 700 });
  assert.ok(
    await page
      .locator(".workspace-viewport")
      .evaluate((element) => element.scrollWidth > element.clientWidth),
  );
  assert.ok((await widths()).every((width) => width > 0));
  assert.equal((await widths())[0], 300);
  await page.setViewportSize({ width: 1280, height: 800 });

  const beforeTimeout = state.commands.length;
  state.delayNextSkip = true;
  state.delayNextHydration = true;
  await page.getByRole("button", { name: "1小節進む" }).click();
  await page
    .getByRole("region", { name: "Notifications" })
    .getByText(/結果は不明/)
    .waitFor();
  for (let attempt = 0; !state.releaseHydration && attempt < 200; attempt++)
    await new Promise((ok) => setTimeout(ok, 10));
  assert.ok(state.releaseHydration, "reconnection reloads the score");
  assert.equal(await page.getByRole("button", { name: "1小節進む" }).isDisabled(), true);
  state.releaseHydration();
  await page.locator(".measure").first().waitFor({ timeout: 5000 });
  await page.waitForFunction(() => !document.querySelector('[aria-label="1小節進む"]').disabled);
  assert.equal(
    state.commands.slice(beforeTimeout).filter((command) => command.type === "skipPlayback").length,
    1,
  );
  assert.ok(
    state.commands
      .slice(beforeTimeout)
      .filter((command) => command.type === "listMeasures" && !command.afterOrderKey).length >= 2,
    "a revision change during hydration reloads the score",
  );

  const skipsBeforeFailure = state.commands.filter(
    (command) => command.type === "skipPlayback",
  ).length;
  state.failStatusAfterSkip = true;
  await page.getByRole("button", { name: "1小節進む" }).click();
  await page
    .getByRole("region", { name: "Notifications" })
    .getByText(/操作は成功.*状態.*確認/)
    .waitFor();
  await page.locator(".measure").first().waitFor({ timeout: 10000 });
  await page.waitForFunction(() => !document.querySelector('[aria-label="1小節進む"]').disabled);
  assert.equal(
    state.commands.filter((command) => command.type === "skipPlayback").length,
    skipsBeforeFailure + 1,
  );

  state.apiSocket.terminate();
  await page
    .getByRole("region", { name: "Notifications" })
    .getByText(/接続が切断/)
    .waitFor({ timeout: 5000 });
  await page.locator(".measure").first().waitFor({ timeout: 10000 });

  state.playback = {
    ...state.playback,
    warnings: [
      {
        id: 1,
        code: "UnsupportedNotation",
        message: "skipped unsupported score event",
        revision: 0,
        position: { measureId: "m-02", beatOffset: "1/2" },
        details: [{ measureId: "m-02", noteIndex: 1, reason: "unmapped pitch" }],
      },
    ],
  };
  await page
    .getByRole("region", { name: "Notifications" })
    .getByText(/警告 UnsupportedNotation.*skipped unsupported score event/)
    .waitFor({ timeout: 5000 });
  const notifications = page.getByRole("region", { name: "Notifications" });
  state.playback = {
    ...state.playback,
    warnings: [
      ...state.playback.warnings,
      {
        id: 2,
        code: "UnsupportedNotation",
        message: "second skipped score event",
        revision: 0,
        position: { measureId: "m-03", beatOffset: "1/2" },
        details: [{ measureId: "m-03", noteIndex: 2, reason: "unmapped pitch" }],
      },
      {
        id: 3,
        code: "UnsupportedNotation",
        message: "third skipped score event",
        revision: 0,
        position: { measureId: "m-04", beatOffset: "1/2" },
        details: [{ measureId: "m-04", noteIndex: 3, reason: "unmapped pitch" }],
      },
    ],
  };
  await notifications.getByText(/second skipped score event/).waitFor({ timeout: 5000 });
  await notifications.getByText(/third skipped score event/).waitFor({ timeout: 5000 });
  assert.equal(await notifications.getByText(/skipped unsupported score event/).count(), 1);
  assert.equal(await page.getByRole("button", { name: "再生", exact: true }).isDisabled(), false);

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
  const toast = page
    .getByRole("region", { name: "Notifications" })
    .getByText(/UnsupportedNotation.*unsupported pitch/);
  await toast.waitFor({ timeout: 5000 });
  assert.equal(await page.getByRole("button", { name: "再生", exact: true }).isDisabled(), true);
  assert.equal(await page.getByRole("button", { name: "1小節進む" }).isDisabled(), true);
  assert.equal(await page.getByRole("button", { name: "停止", exact: true }).isEnabled(), true);
  await page.waitForTimeout(3000);
  assert.equal(await toast.isVisible(), true);
  await toast.waitFor({ state: "hidden", timeout: 6000 });
  await page.waitForTimeout(1000);
  assert.equal(await toast.isVisible(), false, "polling does not re-show the same latched error");
  assert.equal(await page.getByRole("button", { name: "再生", exact: true }).isDisabled(), true);
  await page.getByRole("button", { name: "停止", exact: true }).click();
  await page.waitForFunction(() => !document.querySelector('[aria-label="停止"]').disabled);
  assert.equal(await page.getByRole("button", { name: "再生", exact: true }).isDisabled(), true);
  state.playback = { ...state.playback, lastError: null };
  await page.waitForFunction(() => !document.querySelector('[aria-label="再生"]').disabled);
  assert.equal(
    state.commands.filter((command) => ["setPlaybackTempo"].includes(command.type)).length,
    0,
  );
  const audioPage = await browser.newPage();
  await audioPage.addInitScript((url) => {
    window.__SCORE_WS_URL__ = url;
    window.AudioContext = class {
      constructor() {
        throw new Error("synthetic audio failure");
      }
    };
  }, `ws://127.0.0.1:${server.address().port}`);
  await audioPage.goto(`http://127.0.0.1:${vite.httpServer.address().port}`);
  await audioPage.getByRole("button", { name: "音声を有効化" }).click();
  const audioToast = audioPage
    .getByRole("region", { name: "Notifications" })
    .getByText(/synthetic audio failure/);
  await audioToast.waitFor();
  await audioToast.waitFor({ state: "hidden", timeout: 6000 });
  await audioPage.getByRole("button", { name: "音声を有効化" }).click();
  await audioToast.waitFor({ timeout: 5000 });
  await audioPage.close();
  state.playbackUnavailable = true;
  const unavailable = await browser.newPage();
  await unavailable.addInitScript((url) => {
    window.__SCORE_WS_URL__ = url;
  }, `ws://127.0.0.1:${server.address().port}`);
  await unavailable.goto(`http://127.0.0.1:${vite.httpServer.address().port}`);
  await unavailable.locator(".measure").first().waitFor();
  await unavailable
    .getByRole("region", { name: "Notifications" })
    .getByText(/playback engine is not implemented/)
    .waitFor({ timeout: 5000 });
  assert.equal(
    await unavailable.getByRole("button", { name: "再生", exact: true }).isDisabled(),
    true,
  );
  await unavailable.close();
  assert.deepEqual(errors, []);
  console.log(
    "Browser UI tests passed: three-pane layout, score, transport, memo, resizing and toasts.",
  );
} finally {
  await browser?.close();
  await vite.close();
  for (const client of server.clients) client.terminate();
  await new Promise((ok) => server.close(ok));
  rmSync(profilePath, { recursive: true, force: true });
}
