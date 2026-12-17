---
name: gortex-4-dirs
description: "Work in the . +4 dirs area — 31 symbols across 5 files (88% cohesion)"
---

# . +4 dirs

31 symbols | 5 files | 88% cohesion

## When to Use

Use this skill when working on files in:
- ``
- `.trae/skills/arduino-code-generator/scripts/generate_snippet.py`
- `.trae/skills/arduino-project-builder/scripts/scaffold_project.py`
- `.trae/skills/circuit-debugger/scripts/generate_debug_sketch.py`
- `tools/verify_gzip.py`

## Key Files

| File | Symbols |
|------|---------|
| `` | split, startswith, strip, format, endswith, ... |
| `.trae/skills/arduino-code-generator/scripts/generate_snippet.py` | interactive_mode |
| `.trae/skills/arduino-project-builder/scripts/scaffold_project.py` | generate_platformio_ini, libraries, board, interactive_mode, project_name |
| `.trae/skills/circuit-debugger/scripts/generate_debug_sketch.py` | r2, generate_serial_loopback, vref, pins, generate_adc_checker, ... |
| `tools/verify_gzip.py` | header_file, verify_gzip |

## Entry Points

- `.trae/skills/circuit-debugger/scripts/generate_debug_sketch.py::interactive_mode`
- `.trae/skills/circuit-debugger/scripts/generate_debug_sketch.py::main`
- `.trae/skills/arduino-code-generator/scripts/generate_snippet.py::interactive_mode`
- `.trae/skills/arduino-project-builder/scripts/scaffold_project.py::interactive_mode`
- `tools/verify_gzip.py::verify_gzip`

## Connected Communities

- **. +2 dirs · append** (6 cross-edges)
- **. +2 dirs · generate_snippet** (2 cross-edges)

## How to Explore

```
analyze(operation:"communities", id:"community-0")
explore(operation:"context", task:"understand . +4 dirs", format:"gcx")
relations(operation:"usages", target:{symbol:".trae/skills/circuit-debugger/scripts/generate_debug_sketch.py::interactive_mode"}, format:"gcx")
```

_`format: "gcx"` returns the [GCX1 compact wire format](../../docs/wire-format.md) — round-trippable, ~27% fewer tokens than JSON. Drop it for JSON output; agents using `@gortex/wire` or the Go `github.com/gortexhq/gcx-go` package decode either._
