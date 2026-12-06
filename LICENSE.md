# Licences

This repository holds parts under two licences:

| Part | Licence |
|---|---|
| `NWiiRecomp/` (NWiiRecomp by Volodymyr Vovchok / BlackLine Interactive, with this port's runtime changes) | NWiiRecomp's modified MIT licence, **non-commercial**: see `NWiiRecomp/LICENSE` |
| The port's configuration, tools and tests (the files at the top level, `tools/`, `tests/`) | the same NWiiRecomp licence, as part of the port built on it |
| `modding/` (apmod, the Mod Manager and the example mods) | MIT: see `modding/LICENSE` |

In short: the port may be used, changed and shared for free, but not commercially (no sales, paid
builds, ads or paid subscriptions), and the credit to Volodymyr Vovchok / BlackLine Interactive must
stay. The mod tools may be used for anything, keeping their copyright notice.

Libraries fetched by the build keep their own licences (SDL2, Dear ImGui, toml++, Lua, libspng,
xxHash, nlohmann/json, glad, bc7enc / bc7e).

Release downloads also bundle programs that keep their own licences, each with its licence in the
release's `licenses/` folder: the Zig compiler (MIT, with LLVM's libc++, libc++abi and libunwind
under Apache 2.0 with LLVM exceptions), Wiimms ISO Tools' `wit` (GNU GPL v2 or later; unmodified,
run only as a separate program, with its source published beside each release), and CPython from
python-build-standalone (Python Software Foundation License, with the permissive licences of the
libraries built into it, such as OpenSSL under Apache 2.0) with numpy (BSD-3-Clause) and Pillow
(MIT-CMU).

No game code or data is part of this repository, under any licence. Harvest Moon: Animal Parade
and its content belong to their owners.
