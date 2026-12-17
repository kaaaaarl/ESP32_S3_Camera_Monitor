---
name: gortex-savephototosd
description: "Work in the . · savePhotoToSD area — 4 symbols across 1 files (71% cohesion)"
---

# . · savePhotoToSD

4 symbols | 1 files | 71% cohesion

## When to Use

Use this skill when working on files in:
- `sd_read_write.cpp`

## Key Files

| File | Symbols |
|------|---------|
| `sd_read_write.cpp` | tm, writejpg, savePhotoToSD, generateTimestampFilename |

## How to Explore

```
analyze(operation:"communities", id:"community-11")
explore(operation:"context", task:"understand . · savePhotoToSD", format:"gcx")
```

_`format: "gcx"` returns the [GCX1 compact wire format](../../docs/wire-format.md) — round-trippable, ~27% fewer tokens than JSON. Drop it for JSON output; agents using `@gortex/wire` or the Go `github.com/gortexhq/gcx-go` package decode either._
