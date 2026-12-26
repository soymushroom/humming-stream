import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdir, readFile, writeFile, unlink } from "node:fs/promises";
import path from "node:path";
import { fileURLToPath } from "node:url";
import test from "node:test";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");

test("lint rejects errors in root and UI JavaScript without rewriting files", async () => {
  const files = [
    path.join(root, `root-lint-probe-${process.pid}.mjs`),
    path.join(root, "web-ui", "src", `ui-lint-probe-${process.pid}.mjs`),
  ];
  const created = [];
  const source = "const unused = 1;\n";
  try {
    for (const file of files) {
      await writeFile(file, source, { flag: "wx" });
      created.push(file);
    }
    const result = spawnSync("vp", ["run", "lint"], {
      cwd: root,
      encoding: "utf8",
      timeout: 30000,
    });
    assert.ifError(result.error);
    assert.notEqual(result.status, 0);
    for (const file of files) {
      assert.match(result.stdout + result.stderr, new RegExp(path.basename(file)));
      assert.equal(await readFile(file, "utf8"), source);
    }
    assert.match(result.stdout + result.stderr, /web-ui[/\\]src/);
  } finally {
    for (const file of created) await unlink(file);
  }
});

test("format check rejects unformatted configuration and lesson scores without rewriting files", async () => {
  const files = [
    path.join(root, `root-format-probe-${process.pid}.json`),
    path.join(root, "web-ui", `ui-format-probe-${process.pid}.json`),
    path.join(root, "vst-host-server", "schemas", `schema-format-probe-${process.pid}.json`),
    path.join(
      root,
      ".github",
      "skills",
      "humming-stream-composer",
      "examples",
      "green-light",
      `score-format-probe-${process.pid}.json`,
    ),
  ];
  const created = [];
  const source = '{"value":1}';
  try {
    for (const file of files) {
      await writeFile(file, source, { flag: "wx" });
      created.push(file);
    }
    const result = spawnSync("vp", ["run", "format:check"], {
      cwd: root,
      encoding: "utf8",
      timeout: 30000,
    });
    assert.ifError(result.error);
    assert.notEqual(result.status, 0);
    for (const file of files) {
      assert.match(result.stdout + result.stderr, new RegExp(path.basename(file)));
      assert.equal(await readFile(file, "utf8"), source);
    }
  } finally {
    for (const file of created) await unlink(file);
  }
});

test("checks ignore Markdown, C++, generated UI output and dependencies", async () => {
  const files = [
    path.join(root, "web-ui", `excluded-${process.pid}.md`),
    path.join(root, "web-ui", `excluded-${process.pid}.cpp`),
    path.join(root, "web-ui", "dist", `excluded-${process.pid}.mjs`),
    path.join(root, "web-ui", "node_modules", `excluded-${process.pid}.mjs`),
  ];
  const created = [];
  const source = "this is not valid JavaScript {{{\n";
  try {
    for (const file of files) {
      await mkdir(path.dirname(file), { recursive: true });
      await writeFile(file, source, { flag: "wx" });
      created.push(file);
    }
    for (const command of ["lint", "format:check"]) {
      const result = spawnSync("vp", ["run", command], {
        cwd: root,
        encoding: "utf8",
        timeout: 30000,
      });
      assert.ifError(result.error);
      assert.equal(result.status, 0, result.stdout + result.stderr);
    }
    for (const file of files) assert.equal(await readFile(file, "utf8"), source);
  } finally {
    for (const file of created) await unlink(file);
  }
});

for (const args of [
  ["run", "serve", "--", "--help"],
  ["run", "--dry-run", "build"],
]) {
  test(`vp ${args.join(" ")} recognizes the project`, () => {
    const result = spawnSync("vp", args, { cwd: root, encoding: "utf8", timeout: 30000 });
    assert.ifError(result.error);
    assert.equal(result.status, 0, result.stderr);
    assert.doesNotMatch(result.stdout + result.stderr, /This project does not use vite-plus/i);
  });
}

test("CI runs for workspace and toolchain changes but not documentation alone", async () => {
  const workflow = await readFile(path.join(root, ".github", "workflows", "score-ui.yml"), "utf8");
  const pattern = workflow.match(/\$_ -match '([^']+)'/)?.[1];
  assert.ok(pattern, "missing CI change filter");
  const filter = new RegExp(pattern);
  for (const file of [
    "pnpm-workspace.yaml",
    "pnpm-lock.yaml",
    ".node-version",
    ".gitattributes",
    "package.json",
    "vite.config.ts",
    ".oxlintrc.json",
    "web-ui/package.json",
    "scripts/serve.mjs",
    "scripts/http-mcp.mjs",
    "scripts/http-mcp.test.mjs",
    "vst-host-server/schemas/mcp-tools.json",
    ".github/skills/humming-stream-composer/examples/green-light/score.json",
  ]) {
    assert.match(file, filter);
  }
  assert.doesNotMatch("README.md", filter);
});

test("shared JSON schemas are checked out with LF line endings", () => {
  const result = spawnSync(
    "git",
    ["check-attr", "eol", "--", "vst-host-server/schemas/mcp-tools.json"],
    { cwd: root, encoding: "utf8" },
  );
  assert.ifError(result.error);
  assert.equal(result.status, 0, result.stderr);
  assert.match(result.stdout, /vst-host-server\/schemas\/mcp-tools\.json: eol: lf/);
});

test("composer lesson scores are checked out with LF line endings", () => {
  const file = ".github/skills/humming-stream-composer/examples/green-light/score.json";
  const result = spawnSync("git", ["check-attr", "eol", "--", file], {
    cwd: root,
    encoding: "utf8",
  });
  assert.ifError(result.error);
  assert.equal(result.status, 0, result.stderr);
  assert.match(result.stdout, /score\.json: eol: lf/);
});

test("CI runs non-mutating lint and format checks", async () => {
  const workflow = await readFile(path.join(root, ".github", "workflows", "score-ui.yml"), "utf8");
  assert.match(workflow, /run: vp run lint\s/);
  assert.match(workflow, /run: vp run format:check\s/);
  assert.match(workflow, /run: vp run test:http-mcp\s/);
  assert.doesNotMatch(workflow, /run: vp run (?:lint:fix|format)\s/);
});
