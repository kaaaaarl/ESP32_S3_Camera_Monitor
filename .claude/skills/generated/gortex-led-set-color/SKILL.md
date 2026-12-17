---
name: gortex-led-set-color
description: "Work in the . · led_set_color area — 6 symbols across 2 files (95% cohesion)"
---

# . · led_set_color

6 symbols | 2 files | 95% cohesion

## When to Use

Use this skill when working on files in:
- `led_control.cpp`
- `led_control.h`

## Key Files

| File | Symbols |
|------|---------|
| `led_control.cpp` | led_set_status, led_set_color, led_task, led_init, led_photo_flash |
| `led_control.h` | LEDStatus |

## Entry Points

- `led_control.cpp::led_task`
- `led_control.cpp::led_init`

## How to Explore

```
analyze(operation:"communities", id:"community-7")
explore(operation:"context", task:"understand . · led_set_color", format:"gcx")
relations(operation:"usages", target:{symbol:"led_control.cpp::led_task"}, format:"gcx")
```

_`format: "gcx"` returns the [GCX1 compact wire format](../../docs/wire-format.md) — round-trippable, ~27% fewer tokens than JSON. Drop it for JSON output; agents using `@gortex/wire` or the Go `github.com/gortexhq/gcx-go` package decode either._
