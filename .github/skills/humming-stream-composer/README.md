# Humming Stream Composer

Compose, continue, and make targeted edits to Humming Stream scores from natural language. The skill uses its bundled lessons and the connected Humming Stream MCP; it does not need the application source or a composition script.

## Install

The directory containing this file and `SKILL.md` is the complete skill. Copy the entire directory, including `examples`, to your agent's skill directory (for example, `.github/skills/humming-stream-composer` for GitHub Copilot), then reload the agent's skills.

Alternatively, from the destination project, install a local distribution candidate:

```sh
npx skills add <path-to-skill-directory> --project --agent github-copilot --skill humming-stream-composer --copy
```

Select the appropriate `--agent` for other supported clients. The anticipated distribution repository is `soymushroom/humming-stream-composer`; it is not assumed to exist or be published. Once a distribution is available, follow its installation instructions.

Connect an MCP server that exposes the score, notation, validation, and playback tools required by [SKILL.md](SKILL.md). The skill refuses to write when a required tool is unavailable. Use an isolated score for experimentation; the examples are references, not commands to overwrite an existing score.

## Lessons and release status

The bundled [lessons](examples/README.md) include scores and single-performance audio for [青信号の裏拍](examples/green-light/README.md) and [返事のない坂](examples/unanswered-hill/README.md). The user listened to and approved both recordings on 2026-12-26. A successful save or recording alone does not substitute for human listening confirmation.
