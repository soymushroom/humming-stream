import { spawnSync } from "node:child_process";
import { cp, mkdir, mkdtemp, readFile, readdir, rm, writeFile } from "node:fs/promises";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const skillsRoot = path.join(root, ".github", "skills");
const manifestPath = path.join(skillsRoot, ".agent-skills-manifest.json");
const sources = [
  {
    name: "pstack",
    repository: "cursor/plugins",
    revision: "ab87fbc2134ca71833bfb23e44ac4cb398960053",
    skillsPath: "pstack/skills",
    licensePath: "pstack/LICENSE",
    licenseFile: "LICENSE-pstack",
  },
  {
    name: "mattpocock",
    repository: "mattpocock/skills",
    revision: "c31e1691f9d22911b0819d8bf8e4624fdf190a9f",
    skillsPath: "skills",
    licensePath: "LICENSE",
    licenseFile: "LICENSE-mattpocock",
  },
];

function git(args, cwd) {
  const result = spawnSync("git", args, { cwd, stdio: "inherit" });
  if (result.error) throw result.error;
  if (result.status !== 0) throw new Error(`git ${args.join(" ")} failed`);
}

function gitFile(args, cwd) {
  const result = spawnSync("git", args, { cwd, encoding: "utf8" });
  if (result.error) throw result.error;
  if (result.status !== 0) throw new Error(`git ${args.join(" ")} failed`);
  return result.stdout;
}

async function findSkillDirectories(directory) {
  const entries = await readdir(directory, { withFileTypes: true });
  const hasSkillFile = entries.some((entry) => entry.isFile() && entry.name === "SKILL.md");
  if (hasSkillFile) return [directory];

  const nested = await Promise.all(
    entries
      .filter((entry) => entry.isDirectory())
      .map((entry) => findSkillDirectories(path.join(directory, entry.name))),
  );
  return nested.flat();
}

function getSkillName(contents) {
  const frontmatter = getFrontmatter(contents, "upstream SKILL.md");
  const name = frontmatter[1].match(/^name:\s*(.*?)\s*$/m)?.[1];
  if (!name) throw new Error("Every imported SKILL.md must define a name in its frontmatter");
  return name.replace(/^["']|["']$/g, "");
}

function getFrontmatter(contents, source) {
  const frontmatter = contents.match(/^---\r?\n([\s\S]*?)\r?\n---(?:\r?\n|$)/);
  if (!frontmatter) throw new Error(`Missing frontmatter in ${source}`);
  return frontmatter;
}

function escapeRegExp(value) {
  return value.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
}

function rewriteSkillReferences(contents, names) {
  let rewritten = contents;
  for (const [original, replacement] of names) {
    const name = escapeRegExp(original);
    rewritten = rewritten.replace(
      new RegExp(`(^|[\\s"'\\x60(])/${name}(?=$|[\\s"'\\x60),.!?:;])`, "gm"),
      (_match, prefix) => `${prefix}/${replacement}`,
    );
    rewritten = rewritten.replace(
      new RegExp(`(Skill tool with\\s+)(["'\\x60])${name}\\2`, "gi"),
      (_match, prefix, quote) => `${prefix}${quote}${replacement}${quote}`,
    );
  }
  return rewritten;
}

function rewriteMarkdownLinks(contents, skill, skills, checkout, source) {
  const linkPattern = /(!?\[[^\]]*\]\()(<[^>]+>|[^)\s]+)([^)]*\))/g;
  return contents.replace(linkPattern, (match, opening, wrappedTarget, closing) => {
    const target = wrappedTarget.startsWith("<") ? wrappedTarget.slice(1, -1) : wrappedTarget;
    if (/^(?:[a-z][a-z\d+.-]*:|\/\/|#)/i.test(target)) return match;

    const suffixIndex = target.search(/[?#]/);
    const linkPath = suffixIndex < 0 ? target : target.slice(0, suffixIndex);
    const suffix = suffixIndex < 0 ? "" : target.slice(suffixIndex);
    if (!linkPath) return match;

    const sourceTarget = path.resolve(path.dirname(skill.currentFile), linkPath);
    const targetSkill = skills.find(
      (candidate) =>
        sourceTarget === candidate.sourceDirectory ||
        sourceTarget.startsWith(`${candidate.sourceDirectory}${path.sep}`),
    );
    let rewrittenPath;
    if (targetSkill) {
      if (targetSkill === skill) return match;
      const targetRelative = path.relative(targetSkill.sourceDirectory, sourceTarget);
      const outputTarget = path.join(skillsRoot, targetSkill.name, targetRelative);
      const outputFile = path.join(
        skillsRoot,
        skill.name,
        path.relative(skill.sourceDirectory, skill.currentFile),
      );
      rewrittenPath = path
        .relative(path.dirname(outputFile), outputTarget)
        .split(path.sep)
        .join("/");
      if (!rewrittenPath.startsWith(".")) rewrittenPath = `./${rewrittenPath}`;
    } else {
      const repositoryPath = path.relative(checkout, sourceTarget);
      if (repositoryPath.startsWith("..")) return match;
      rewrittenPath = `https://github.com/${source.repository}/blob/${source.revision}/${repositoryPath
        .split(path.sep)
        .join("/")}${suffix}`;
      return `${opening}${rewrittenPath}${closing}`;
    }

    const outputTarget = `${rewrittenPath}${suffix}`;
    return `${opening}${wrappedTarget.startsWith("<") ? `<${outputTarget}>` : outputTarget}${closing}`;
  });
}

async function rewriteSkillFiles(skill, skills, checkout, source, nameMap) {
  async function visit(directory) {
    for (const entry of await readdir(directory, { withFileTypes: true })) {
      const file = path.join(directory, entry.name);
      if (entry.isDirectory()) {
        await visit(file);
      } else if (entry.isFile() && entry.name.endsWith(".md")) {
        let contents = await readFile(file, "utf8");
        if (entry.name === "SKILL.md" && path.dirname(file) === skill.stagedDirectory) {
          const frontmatter = getFrontmatter(contents, file);
          const updatedFrontmatter = frontmatter[1].replace(/^name:\s*.*$/m, `name: ${skill.name}`);
          contents = contents.replace(frontmatter[1], updatedFrontmatter);
        }
        contents = rewriteSkillReferences(contents, nameMap);
        contents = rewriteMarkdownLinks(
          contents,
          {
            ...skill,
            currentFile: path.join(
              skill.sourceDirectory,
              path.relative(skill.stagedDirectory, file),
            ),
          },
          skills,
          checkout,
          source,
        );
        await writeFile(file, contents);
      }
    }
  }

  await visit(skill.stagedDirectory);
}

async function loadSource(source, temporaryRoot) {
  const checkout = path.join(temporaryRoot, source.name);
  const url = `https://github.com/${source.repository}.git`;
  git(["clone", "--filter=blob:none", "--no-checkout", "--depth=1", url, checkout], root);
  git(["sparse-checkout", "init", "--cone"], checkout);
  git(["sparse-checkout", "set", source.skillsPath], checkout);
  git(["fetch", "--depth=1", "origin", source.revision], checkout);
  git(["checkout", "--detach", source.revision], checkout);
  const actualRevision = spawnSync("git", ["rev-parse", "HEAD"], {
    cwd: checkout,
    encoding: "utf8",
  });
  if (actualRevision.error) throw actualRevision.error;
  if (actualRevision.status !== 0 || actualRevision.stdout.trim() !== source.revision) {
    throw new Error(`Could not check out pinned revision for ${source.name}`);
  }
  return checkout;
}

async function readPreviousManifest() {
  try {
    return JSON.parse(await readFile(manifestPath, "utf8"));
  } catch (error) {
    if (error.code === "ENOENT") return { generatedDirectories: [] };
    throw error;
  }
}

async function main() {
  const temporaryRoot = await mkdtemp(path.join(os.tmpdir(), "humming-stream-skills-"));
  try {
    const previousManifest = await readPreviousManifest();
    if (!Array.isArray(previousManifest.generatedDirectories)) {
      throw new Error("The generated skills manifest must list its managed directories");
    }
    const generated = [];
    const entries = [];

    for (const source of sources) {
      const checkout = await loadSource(source, temporaryRoot);
      const sourceSkillsRoot = path.join(checkout, source.skillsPath);
      const sourceSkillDirectories = (await findSkillDirectories(sourceSkillsRoot)).sort();
      if (sourceSkillDirectories.length === 0) {
        throw new Error(`No SKILL.md files found in ${source.repository}/${source.skillsPath}`);
      }

      const skills = await Promise.all(
        sourceSkillDirectories.map(async (directory) => {
          const contents = await readFile(path.join(directory, "SKILL.md"), "utf8");
          const sourceName = getSkillName(contents);
          const relative = path.relative(sourceSkillsRoot, directory).split(path.sep).join("-");
          return {
            sourceDirectory: directory,
            sourceName,
            name: `${source.name}-${relative}`,
          };
        }),
      );
      const nameMap = new Map(skills.map((skill) => [skill.sourceName, skill.name]));

      for (const skill of skills) {
        const stagedPath = path.join(temporaryRoot, "generated", skill.name);
        await mkdir(path.dirname(stagedPath), { recursive: true });
        await cp(skill.sourceDirectory, stagedPath, { recursive: true });
        skill.stagedDirectory = stagedPath;
        generated.push(skill.name);
        entries.push({
          source: source.name,
          name: skill.name,
          upstreamName: skill.sourceName,
          upstreamPath: path.relative(checkout, skill.sourceDirectory).split(path.sep).join("/"),
        });
      }

      for (const skill of skills) {
        await rewriteSkillFiles(skill, skills, checkout, source, nameMap);
      }

      const stagedLicense = path.join(temporaryRoot, "licenses", source.licenseFile);
      await mkdir(path.dirname(stagedLicense), { recursive: true });
      await writeFile(
        stagedLicense,
        gitFile(["show", `${source.revision}:${source.licensePath}`], checkout),
      );
    }

    for (const name of previousManifest.generatedDirectories) {
      if (
        typeof name !== "string" ||
        (!name.startsWith("pstack-") && !name.startsWith("mattpocock-")) ||
        path.basename(name) !== name
      ) {
        throw new Error(`Refusing to remove an invalid generated skill directory: ${name}`);
      }
      await rm(path.join(skillsRoot, name), { recursive: true, force: true });
    }

    await mkdir(skillsRoot, { recursive: true });
    for (const name of generated) {
      await cp(path.join(temporaryRoot, "generated", name), path.join(skillsRoot, name), {
        recursive: true,
      });
    }
    const licensesPath = path.join(skillsRoot, "licenses");
    await mkdir(licensesPath, { recursive: true });
    for (const source of sources) {
      await cp(
        path.join(temporaryRoot, "licenses", source.licenseFile),
        path.join(licensesPath, source.licenseFile),
      );
    }

    await writeFile(
      manifestPath,
      `${JSON.stringify({ generatedDirectories: generated, entries }, null, 2)}\n`,
    );
    const sourceLines = [
      "# Vendored agent skills",
      "",
      "These skill directories are generated snapshots. Do not edit them directly; update the pinned revisions in `scripts/sync-agent-skills.mjs` and run `pnpm run sync:agent-skills`.",
      "",
      "| Source | Revision | Included path | Skills | License |",
      "| --- | --- | --- | ---: | --- |",
      ...sources.map((source) => {
        const count = entries.filter((entry) => entry.source === source.name).length;
        return `| [${source.repository}](https://github.com/${source.repository}) | \`${source.revision}\` | \`${source.skillsPath}\` | ${count} | [MIT](licenses/${source.licenseFile}) |`;
      }),
      "",
      "Skill directories and frontmatter names are prefixed with their source name to keep the two collections distinct. Internal skill references and relative links are rewritten to the imported IDs; links to files outside the imported skill directories point to the pinned upstream revision. Each upstream license is included above.",
      "",
    ];
    await writeFile(path.join(skillsRoot, "SOURCES.md"), sourceLines.join("\n"));
  } finally {
    await rm(temporaryRoot, { recursive: true, force: true });
  }
}

await main();
