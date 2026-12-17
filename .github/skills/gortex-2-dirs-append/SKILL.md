---
name: gortex-2-dirs-append
description: "Work in the . +2 dirs · append area — 27 symbols across 3 files (82% cohesion)"
---

# . +2 dirs · append

27 symbols | 3 files | 82% cohesion

## When to Use

Use this skill when working on files in:
- ``
- `.trae/skills/arduino-project-builder/scripts/scaffold_project.py`
- `.trae/skills/error-message-explainer/scripts/parse_errors.py`

## Key Files

| File | Symbols |
|------|---------|
| `` | lower, append |
| `.trae/skills/arduino-project-builder/scripts/scaffold_project.py` | project_type, project_name, generate_config_h, scaffold_project, project_type, ... |
| `.trae/skills/error-message-explainer/scripts/parse_errors.py` | errors, verbose, ParsedError, interactive_mode, parse_error, ... |

## Entry Points

- `.trae/skills/error-message-explainer/scripts/parse_errors.py::main`
- `.trae/skills/arduino-project-builder/scripts/scaffold_project.py::scaffold_project`

## Connected Communities

- **. +4 dirs** (8 cross-edges)
- **. +2 dirs · generate_snippet** (3 cross-edges)
- **. +2 dirs · items** (2 cross-edges)
- **. +1 dirs** (1 cross-edges)

## How to Explore

```
analyze(operation:"communities", id:"community-5")
explore(operation:"context", task:"understand . +2 dirs · append", format:"gcx")
relations(operation:"usages", target:{symbol:".trae/skills/error-message-explainer/scripts/parse_errors.py::main"}, format:"gcx")
```

_`format: "gcx"` returns the [GCX1 compact wire format](../../docs/wire-format.md) — round-trippable, ~27% fewer tokens than JSON. Drop it for JSON output; agents using `@gortex/wire` or the Go `github.com/gortexhq/gcx-go` package decode either._
