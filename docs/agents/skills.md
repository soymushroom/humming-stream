# Repository agent skills

Repository skills are discovered from `.github/skills/<skill-name>/SKILL.md`. The project-owned `soymushroom-mode` skill lives there alongside vendored skills from pstack and Matt Pocock.

The upstream snapshots, pinned revisions, included directories, and license files are recorded in `.github/skills/SOURCES.md`. Vendored directories and frontmatter names are generated; source skill names and relative links are mapped to source-prefixed repository IDs to prevent collisions. Do not edit them directly. To update either collection, change its pinned revision in `scripts/sync-agent-skills.mjs`, then run:

```sh
pnpm run sync:agent-skills
```

Review the generated skill and license changes before committing. The sync script keeps all skill files and supporting assets together, and removes only previously generated skill directories listed in its manifest.
