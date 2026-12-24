// PROTOTYPE (throwaway): run the model trials against the scratch MCP (18766) only.
// Usage: node run-trials.mjs <runId>:<model>:<promptKey> ...
import { spawnSync } from "node:child_process";
import { cpSync, mkdirSync, rmSync, readFileSync, writeFileSync } from "node:fs";
import path from "node:path";

const temp = process.env.TEMP;
const skill = path.join(temp, "humming-stream-composer-proto", "SKILL.md");
const prompts = {
  A: "humming-stream に、夏祭りの夜を思わせるにぎやかで跳ねる20小節の曲を追加して。",
  B: "humming-stream に、雨上がりの午後のしっとり切ないゆったりした20小節の曲を追加して。",
  C: "humming-stream に、深夜のハイウェイを走るようなクールで疾走感のある20小節の曲を追加して。",
};
const cfg = JSON.stringify({
  mcpServers: { hsproto: { type: "http", url: "http://127.0.0.1:18766/mcp", tools: ["*"] } },
});

for (const spec of process.argv.slice(2)) {
  const [runId, model, key] = spec.split(":");
  const dir = path.join(temp, "humming-trials", runId);
  rmSync(dir, { recursive: true, force: true });
  mkdirSync(path.join(dir, ".github", "skills", "humming-stream-composer"), { recursive: true });
  cpSync(skill, path.join(dir, ".github", "skills", "humming-stream-composer", "SKILL.md"));
  const started = Date.now();
  const result = spawnSync(
    "copilot",
    [
      "-p", prompts[key], "--model", model, "--additional-mcp-config", cfg,
      "--disable-mcp-server", "humming-stream", "--disable-builtin-mcps",
      "--available-tools", "hsproto", "skill", "--allow-tool=hsproto", "--allow-tool=skill",
      "--no-ask-user", "--share", path.join(dir, "transcript.md"), "--log-dir", path.join(dir, "logs"),
    ],
    { cwd: dir, encoding: "utf8", timeout: 20 * 60 * 1000 },
  );
  writeFileSync(path.join(dir, "stdout.txt"), (result.stdout ?? "") + (result.stderr ?? ""));
  console.log(`${runId} ${model} ${key} exit=${result.status} seconds=${Math.round((Date.now() - started) / 1000)}`);
}
