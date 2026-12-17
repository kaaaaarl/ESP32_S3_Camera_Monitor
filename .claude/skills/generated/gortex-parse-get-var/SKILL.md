---
name: gortex-parse-get-var
description: "Work in the . · parse_get_var area — 11 symbols across 1 files (93% cohesion)"
---

# . · parse_get_var

11 symbols | 1 files | 93% cohesion

## When to Use

Use this skill when working on files in:
- `app_httpd.cpp`

## Key Files

| File | Symbols |
|------|---------|
| `app_httpd.cpp` | pll_handler, bmp_handler, ra_filter_init, parse_get, greg_handler, ... |

## Entry Points

- `app_httpd.cpp::cmd_handler`
- `app_httpd.cpp::win_handler`
- `app_httpd.cpp::startCameraServer`
- `app_httpd.cpp::bmp_handler`
- `app_httpd.cpp::greg_handler`

## Connected Communities

- **. · auth_verify** (1 cross-edges)

## How to Explore

```
analyze(operation:"communities", id:"community-1")
explore(operation:"context", task:"understand . · parse_get_var", format:"gcx")
relations(operation:"usages", target:{symbol:"app_httpd.cpp::cmd_handler"}, format:"gcx")
```

_`format: "gcx"` returns the [GCX1 compact wire format](../../docs/wire-format.md) — round-trippable, ~27% fewer tokens than JSON. Drop it for JSON output; agents using `@gortex/wire` or the Go `github.com/gortexhq/gcx-go` package decode either._
