---
name: gortex-2-dirs-items
description: "Work in the . +2 dirs · items area — 5 symbols across 3 files (67% cohesion)"
---

# . +2 dirs · items

5 symbols | 3 files | 67% cohesion

## When to Use

Use this skill when working on files in:
- ``
- `.trae/skills/arduino-code-generator/scripts/generate_snippet.py`
- `.trae/skills/arduino-project-builder/scripts/scaffold_project.py`

## Key Files

| File | Symbols |
|------|---------|
| `` | items |
| `.trae/skills/arduino-code-generator/scripts/generate_snippet.py` | main, list_patterns |
| `.trae/skills/arduino-project-builder/scripts/scaffold_project.py` | list_project_types, main |

## Entry Points

- `.trae/skills/arduino-code-generator/scripts/generate_snippet.py::main`
- `.trae/skills/arduino-project-builder/scripts/scaffold_project.py::main`

## Connected Communities

- **. +4 dirs** (2 cross-edges)
- **. +2 dirs · append** (1 cross-edges)
- **. +2 dirs · generate_snippet** (1 cross-edges)

## How to Explore

```
analyze(operation:"communities", id:"community-4")
explore(operation:"context", task:"understand . +2 dirs · items", format:"gcx")
relations(operation:"usages", target:{symbol:".trae/skills/arduino-code-generator/scripts/generate_snippet.py::main"}, format:"gcx")
```

_`format: "gcx"` returns the [GCX1 compact wire format](../../docs/wire-format.md) — round-trippable, ~27% fewer tokens than JSON. Drop it for JSON output; agents using `@gortex/wire` or the Go `github.com/gortexhq/gcx-go` package decode either._
