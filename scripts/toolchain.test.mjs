import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { readFile } from "node:fs/promises";
import path from "node:path";
import { fileURLToPath } from "node:url";
import test from "node:test";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");

for (const args of [["run", "serve", "--", "--help"], ["run", "--dry-run", "build"]]) {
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
  for (const file of ["pnpm-workspace.yaml", "pnpm-lock.yaml", ".node-version", "package.json", "web-ui/package.json", "scripts/serve.mjs"]) {
    assert.match(file, filter);
  }
  assert.doesNotMatch("README.md", filter);
});
