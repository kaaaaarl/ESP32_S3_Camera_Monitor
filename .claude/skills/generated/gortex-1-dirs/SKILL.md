---
name: gortex-1-dirs
description: "Work in the . +1 dirs area — 5 symbols across 2 files (75% cohesion)"
---

# . +1 dirs

5 symbols | 2 files | 75% cohesion

## When to Use

Use this skill when working on files in:
- ``
- `tools/compress_html.py`

## Key Files

| File | Symbols |
|------|---------|
| `` | upper |
| `tools/compress_html.py` | var_name, output_file, compress_to_header, input_file |

## Entry Points

- `tools/compress_html.py::compress_to_header`

## Connected Communities

- **. +4 dirs** (1 cross-edges)

## How to Explore

```
analyze(operation:"communities", id:"community-17")
explore(operation:"context", task:"understand . +1 dirs", format:"gcx")
relations(operation:"usages", target:{symbol:"tools/compress_html.py::compress_to_header"}, format:"gcx")
```

_`format: "gcx"` returns the [GCX1 compact wire format](../../docs/wire-format.md) — round-trippable, ~27% fewer tokens than JSON. Drop it for JSON output; agents using `@gortex/wire` or the Go `github.com/gortexhq/gcx-go` package decode either._
