---
name: gortex-ota-handler
description: "Work in the . · ota_handler area — 6 symbols across 2 files (94% cohesion)"
---

# . · ota_handler

6 symbols | 2 files | 94% cohesion

## When to Use

Use this skill when working on files in:
- `ota_server.cpp`
- `ota_server.h`

## Key Files

| File | Symbols |
|------|---------|
| `ota_server.cpp` | ota_init, ota_set_progress, ota_set_status, ota_handler, ota_get_status |
| `ota_server.h` | OTAStatus |

## Entry Points

- `ota_server.cpp::ota_handler`
- `ota_server.cpp::ota_init`

## Connected Communities

- **. · auth_verify** (1 cross-edges)

## How to Explore

```
analyze(operation:"communities", id:"community-8")
explore(operation:"context", task:"understand . · ota_handler", format:"gcx")
relations(operation:"usages", target:{symbol:"ota_server.cpp::ota_handler"}, format:"gcx")
```

_`format: "gcx"` returns the [GCX1 compact wire format](../../docs/wire-format.md) — round-trippable, ~27% fewer tokens than JSON. Drop it for JSON output; agents using `@gortex/wire` or the Go `github.com/gortexhq/gcx-go` package decode either._
