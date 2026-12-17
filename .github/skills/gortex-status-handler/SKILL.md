---
name: gortex-status-handler
description: "Work in the . · status_handler area — 5 symbols across 2 files (91% cohesion)"
---

# . · status_handler

5 symbols | 2 files | 91% cohesion

## When to Use

Use this skill when working on files in:
- `app_httpd.cpp`
- `sd_read_write.cpp`

## Key Files

| File | Symbols |
|------|---------|
| `app_httpd.cpp` | status_handler, print_reg |
| `sd_read_write.cpp` | getSDFreeSpaceMB, getSDUsedSpaceMB, getSDTotalSpaceMB |

## Entry Points

- `app_httpd.cpp::status_handler`

## Connected Communities

- **. · auth_verify** (2 cross-edges)

## How to Explore

```
analyze(operation:"communities", id:"community-2")
explore(operation:"context", task:"understand . · status_handler", format:"gcx")
relations(operation:"usages", target:{symbol:"app_httpd.cpp::status_handler"}, format:"gcx")
```

_`format: "gcx"` returns the [GCX1 compact wire format](../../docs/wire-format.md) — round-trippable, ~27% fewer tokens than JSON. Drop it for JSON output; agents using `@gortex/wire` or the Go `github.com/gortexhq/gcx-go` package decode either._
