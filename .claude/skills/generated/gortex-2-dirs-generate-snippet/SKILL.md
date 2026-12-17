---
name: gortex-2-dirs-generate-snippet
description: "Work in the . +2 dirs · generate_snippet area — 10 symbols across 3 files (67% cohesion)"
---

# . +2 dirs · generate_snippet

10 symbols | 3 files | 67% cohesion

## When to Use

Use this skill when working on files in:
- ``
- `.trae/skills/arduino-code-generator/scripts/generate_snippet.py`
- `.trae/skills/arduino-project-builder/scripts/scaffold_project.py`

## Key Files

| File | Symbols |
|------|---------|
| `` | replace, get |
| `.trae/skills/arduino-code-generator/scripts/generate_snippet.py` | pattern, board, kwargs, generate_snippet |
| `.trae/skills/arduino-project-builder/scripts/scaffold_project.py` | generate_readme, board, project_type, project_name |

## Connected Communities

- **. +4 dirs** (3 cross-edges)
- **. +2 dirs · append** (1 cross-edges)

## How to Explore

```
analyze(operation:"communities", id:"community-6")
explore(operation:"context", task:"understand . +2 dirs · generate_snippet", format:"gcx")
```

_`format: "gcx"` returns the [GCX1 compact wire format](../../docs/wire-format.md) — round-trippable, ~27% fewer tokens than JSON. Drop it for JSON output; agents using `@gortex/wire` or the Go `github.com/gortexhq/gcx-go` package decode either._
