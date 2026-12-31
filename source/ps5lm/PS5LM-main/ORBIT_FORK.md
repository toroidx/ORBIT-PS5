# ORBIT PS5 Working Foundation

This directory (`source/ps5lm/PS5LM-main/`) is **ORBIT's working PS5 foundation**, forked from PS5LM `0.13.0` (`PS5LM.zip` remains untouched at the repository root as the pristine original backup).

- **Not a separate app:** ORBIT is transforming this foundation directly into one unified native PS5 homebrew application.
- **License:** GPL-3.0-or-later (`LICENSE` preserved verbatim).
- **Identity (Phase 2.1A provisional):**
  - Title Name: `ORBIT`
  - Title ID: `PPSA94700` *(provisional — verify non-collision on target PS5)*
  - Content ID: `UP9000-PPSA94700_00-ORBITCOMPANION01`
  - Version: `0.2.4` (`ORBIT_VERSION`, `param.json` `contentVersion`: `01.002.004`; `PS5LM_VERSION` aliased temporarily)
  - Storage: `/data/ORBIT` (fallback `/download0/ORBIT`)
  - Log prefix: `orbit-app:`
- **Unmodified low-level layers:** All 75 patches under `patches/` (`52` root, `10` fleet, `4` ftpsrv, `4` mesa, `5` sdk), Vulkan/RADV integration, `cpp_runtime.cpp`, `heap_info.*`, `log_sink.*`, and `model_plan.*` are preserved intact.
- **Archive status:** Extracted ZIP — **not a Git checkout** (`git submodule update` will not work here). Use root `scripts/setup-ps5-deps.sh` to fetch exact pinned third-party sources.
- **Next step (Phase 2.1B):** Integrate `orbit-ps5/` C++17 core directly into the build and replace the inherited `dashboard.cpp` UI with ORBIT's native interface.
