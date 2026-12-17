---
name: gortex-servo-handler
description: "Work in the . · servo_handler area — 10 symbols across 2 files (89% cohesion)"
---

# . · servo_handler

10 symbols | 2 files | 89% cohesion

## When to Use

Use this skill when working on files in:
- `app_httpd.cpp`
- `servo_control.cpp`

## Key Files

| File | Symbols |
|------|---------|
| `app_httpd.cpp` | servo_handler |
| `servo_control.cpp` | servo_getPanAngle, constrainAngle, servo_moveRelative, servo_setPosition, servo_setPan, ... |

## Entry Points

- `app_httpd.cpp::servo_handler`

## Connected Communities

- **. · auth_verify** (2 cross-edges)
- **. · parse_get_var** (1 cross-edges)

## How to Explore

```
analyze(operation:"communities", id:"community-12")
explore(operation:"context", task:"understand . · servo_handler", format:"gcx")
relations(operation:"usages", target:{symbol:"app_httpd.cpp::servo_handler"}, format:"gcx")
```

_`format: "gcx"` returns the [GCX1 compact wire format](../../docs/wire-format.md) — round-trippable, ~27% fewer tokens than JSON. Drop it for JSON output; agents using `@gortex/wire` or the Go `github.com/gortexhq/gcx-go` package decode either._
