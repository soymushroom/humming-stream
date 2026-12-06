import assert from "node:assert/strict";
import { readdir, readFile, stat } from "node:fs/promises";
import path from "node:path";
import { fileURLToPath } from "node:url";
import test from "node:test";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const skillsRoot = path.join(root, ".github", "skills");

test("upstream skills are available from the repository skill directory", async () => {
  const entries = await readdir(skillsRoot, { withFileTypes: true });
  const imported = entries
    .filter((entry) => entry.isDirectory())
    .map((entry) => entry.name)
    .filter((name) => name.startsWith("pstack-") || name.startsWith("mattpocock-"));
  const groups = {
    pstack: imported.filter((name) => name.startsWith("pstack-")),
    mattpocock: imported.filter((name) => name.startsWith("mattpocock-")),
  };

  assert.equal(groups.pstack.length, 60);
  assert.equal(groups.mattpocock.length, 40);
  const skillNames = new Set();
  for (const name of imported) {
    const skillFile = path.join(skillsRoot, name, "SKILL.md");
    assert.ok((await stat(skillFile)).isFile(), `${name} must have a discoverable SKILL.md`);
    const frontmatter = (await readFile(skillFile, "utf8")).match(
      /^---\r?\n([\s\S]*?)\r?\n---(?:\r?\n|$)/,
    )?.[1];
    const skillName = frontmatter?.match(/^name:\s*(.*?)\s*$/m)?.[1];
    assert.equal(skillName, name);
    assert.match(skillName, /^[a-z0-9-]{1,64}$/);
    assert.ok(!skillNames.has(skillName), `${skillName} must be unique`);
    skillNames.add(skillName);
  }

  const sources = await readFile(path.join(skillsRoot, "SOURCES.md"), "utf8");
  assert.match(sources, /cursor\/plugins/);
  assert.match(sources, /mattpocock\/skills/);
  assert.match(sources, /sync-agent-skills/);
  assert.match(
    await readFile(path.join(skillsRoot, "pstack-ketchup-video", "SKILL.md"), "utf8"),
    /\.\.\/pstack-ketchup\/SKILL\.md/,
  );
  assert.match(
    await readFile(path.join(skillsRoot, "mattpocock-engineering-implement", "SKILL.md"), "utf8"),
    /Skill tool with "mattpocock-engineering-tdd"/,
  );
  assert.match(
    await readFile(path.join(skillsRoot, "pstack-poteto-help", "SKILL.md"), "utf8"),
    /github\.com\/cursor\/plugins\/blob\/ab87fbc2134ca71833bfb23e44ac4cb398960053\/pstack\/README\.md/,
  );
  await Promise.all(
    ["LICENSE-pstack", "LICENSE-mattpocock"].map(async (name) => {
      assert.match(await readFile(path.join(skillsRoot, "licenses", name), "utf8"), /MIT License/);
    }),
  );
});
