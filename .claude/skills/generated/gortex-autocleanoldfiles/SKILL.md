---
name: gortex-autocleanoldfiles
description: "Work in the . · autoCleanOldFiles area — 8 symbols across 1 files (96% cohesion)"
---

# . · autoCleanOldFiles

8 symbols | 1 files | 96% cohesion

## When to Use

Use this skill when working on files in:
- `sd_read_write.cpp`

## Key Files

| File | Symbols |
|------|---------|
| `sd_read_write.cpp` | stopVideoRecording, autoCleanOldFiles, checkSDSpaceNeedsCleanup, getFileInfoList, sortFilesByTime, ... |

## Entry Points

- `sd_read_write.cpp::startVideoRecording`
- `sd_read_write.cpp::writeVideoFrame`
- `sd_read_write.cpp::stopVideoRecording`

## Connected Communities

- **. · savePhotoToSD** (1 cross-edges)

## How to Explore

```
analyze(operation:"communities", id:"community-9")
explore(operation:"context", task:"understand . · autoCleanOldFiles", format:"gcx")
relations(operation:"usages", target:{symbol:"sd_read_write.cpp::startVideoRecording"}, format:"gcx")
```

_`format: "gcx"` returns the [GCX1 compact wire format](../../docs/wire-format.md) — round-trippable, ~27% fewer tokens than JSON. Drop it for JSON output; agents using `@gortex/wire` or the Go `github.com/gortexhq/gcx-go` package decode either._
