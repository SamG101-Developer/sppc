---
name: no-locale-or-tz-at-init
description: "sppc_init sets no C locale and calls no tzset; a future local-time API calls tzset itself, and date formatting stays locale-free"
updated: 2026-12-15
---

`sppc_init` leaves the C library's locale as "C" and does not call `tzset` / `_tzset`. Both were removed on 2026-12-15.

**Why:** nothing read them. spp-stl's time module only uses `clock_gettime` / `clock_nanosleep`; sppc's text paths
(Windows console, WTF-8 names, errors) convert bytes themselves, not through the C locale. The calls cost about 22
syscalls on every start under glibc (mapping the 6.4 MB locale archive, then reading `/etc/localtime`). The locale was
hard-coded to `en_GB.UTF-8`, so it silently stayed "C" on any machine without that locale installed: a program's
behaviour depended on the machine.

**How to apply:** when std's time suite grows local time (a calendar date, a UTC offset), add an sppc wrapper over
`localtime_r` that calls `tzset` itself first. POSIX does not require `localtime_r` to do so, and on Windows use
`_tzset` before `_localtime64_s`. Pay that cost on first use, not in `sppc_init`. Keep date formatting in spp
(ISO 8601), not `strftime`, whose names and `%c`/`%x` follow `LC_TIME`. If a C library bound through FFI ever needs a
locale, set it in that binding, not globally at start.
