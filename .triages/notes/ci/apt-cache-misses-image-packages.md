---
name: apt-cache-misses-image-packages
description: "cache-apt-pkgs-action can restore a package set missing a dependency the runner image used to have; x32's qemu lost libpmem.so.1"
updated: 2026-12-15
---

`awalsh128/cache-apt-pkgs-action` saves only what its install pulled in. A dependency already on the runner image
when the cache was saved is not in it, and once a newer image drops that package the restored set is incomplete.
On 2026-12-15 the x32 job's `qemu-system-x86_64` (Ubuntu's 8.2.2) failed to load: `libpmem.so.1` missing, though
the cache restored "successfully". The check step piped `--version` into `head`, and the default `bash -e` has no
pipefail, so it passed; the job failed later, in "Test in the VM", with exit 127.

**Why:** a cache that restores cleanly but lacks a library looks like a broken test step, not a broken install.
**How to apply:** when a tool from a cached apt install cannot load a library, bump that step's `version:` to make the
cache rebuild from a fresh install. Checks of such tools capture the output before showing it (`first_line` in the
x32 job's check), so a tool that cannot run fails the check itself.
