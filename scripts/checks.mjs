import { spawnSync } from "node:child_process";
import { readdirSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const mode = process.argv[2];
const extensions =
  mode === "lint" || mode === "lint:fix"
    ? /\.(?:[cm]?[jt]s|[jt]sx)$/
    : /\.(?:[cm]?[jt]s|[jt]sx|jsonc?)$/;
const rootFiles = readdirSync(root, { withFileTypes: true })
  .filter((entry) => entry.isFile() && extensions.test(entry.name))
  .map((entry) => entry.name);

let args;
if (mode === "lint" || mode === "lint:fix") {
  args = ["lint", "--deny-warnings", ...rootFiles, "scripts", "web-ui"];
  if (mode === "lint:fix") args.push("--fix");
} else if (mode === "format:check" || mode === "format") {
  args = [
    "fmt",
    mode === "format:check" ? "--check" : "--write",
    ...rootFiles,
    "pnpm-workspace.yaml",
    ".github/skills/humming-stream-composer/examples/**/*.json",
    "vst-host-server/schemas/**/*.{json,jsonc}",
    "scripts/**/*.{js,mjs,cjs,ts,mts,cts,jsx,tsx,json,jsonc}",
    "web-ui/**/*.{js,mjs,cjs,ts,mts,cts,jsx,tsx,json,jsonc}",
  ];
} else {
  throw new Error(`Unknown check: ${mode}`);
}

const result = spawnSync("vp", args, { cwd: root, stdio: "inherit" });
if (result.error) throw result.error;
process.exitCode = result.status ?? 1;
