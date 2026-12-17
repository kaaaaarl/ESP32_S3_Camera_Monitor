---
name: gortex-auth-verify
description: "Work in the . · auth_verify area — 27 symbols across 3 files (87% cohesion)"
---

# . · auth_verify

27 symbols | 3 files | 87% cohesion

## When to Use

Use this skill when working on files in:
- `app_httpd.cpp`
- `auth.cpp`
- `auth.h`

## Key Files

| File | Symbols |
|------|---------|
| `app_httpd.cpp` | stream_handler, jpg_encode_stream, index_handler, capture_handler, enable_led, ... |
| `auth.cpp` | get_client_ip, find_ip_auth, auth_verify_basic, auth_verify_ip, base64_decode, ... |
| `auth.h` | auth_session_t, auth_result_t, ip_auth_t |

## Entry Points

- `app_httpd.cpp::stream_handler`
- `app_httpd.cpp::capture_handler`
- `app_httpd.cpp::index_handler`
- `auth.cpp::auth_verify_basic`
- `auth.cpp::auth_verify_session`

## Connected Communities

- **. · savePhotoToSD** (1 cross-edges)
- **. · led_set_color** (1 cross-edges)

## How to Explore

```
analyze(operation:"communities", id:"community-3")
explore(operation:"context", task:"understand . · auth_verify", format:"gcx")
relations(operation:"usages", target:{symbol:"app_httpd.cpp::stream_handler"}, format:"gcx")
```

_`format: "gcx"` returns the [GCX1 compact wire format](../../docs/wire-format.md) — round-trippable, ~27% fewer tokens than JSON. Drop it for JSON output; agents using `@gortex/wire` or the Go `github.com/gortexhq/gcx-go` package decode either._
