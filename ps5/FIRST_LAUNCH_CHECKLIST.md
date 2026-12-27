# ORBIT PS5 (`PPSA94700`) — First-Launch Safety Checklist (FW 14.42, No Model)

> **Purpose:** Verify native app registration, launch, rendering, input, offline Chat UI, diagnostics, clean exit, and log collection on PS5 Firmware **14.42** **before** installing any Qwen GGUF model.
> **Safety Rule:** Leave `/data/ORBIT/models/` empty (and do not create `app-args.txt` or `model.txt`). Verified in `ps5/app/settings.hpp` (`auto_load = false`) and `ps5/app/main.cpp` (`ServerState::no_model`): ORBIT does **not** automatically load any model or start inference on a plain launch.

---

## Pre-Flight (PC)

- [ ] Downloaded `orbit-ps5-PPSA94700-static` from a passing GitHub Actions run (`main`).
- [ ] Verified all files against `SHA256SUMS.txt` (`sha256sum -c --strict SHA256SUMS.txt`).
- [ ] Extracted `title/PPSA94700/` and transferred it to `/data/homebrew/PPSA94700/` (no nested `title/` or `PPSA94700/` folder; `launch-PPSA94700.elf` kept on PC).
- [ ] Confirmed **no** `.gguf` files are inside `/data/ORBIT/models/`, `/download0/ORBIT/models/`, or `/mnt/usb*/ORBIT/models/`.
- [ ] Confirmed `ftpsrv` / file access is ready on the console so logs can be retrieved afterward.

---

## First-Launch Verification (PS5 FW 14.42 — No Model)

Record **PASS / FAIL / NOTES** and exact error codes/screenshots for every item:

1. **ShadowMountPlus registration**
   - [ ] `ORBIT` (`PPSA94700`) appears in ShadowMountPlus and creates a Home screen icon with the ORBIT artwork.
   - Notes / FW / loader stack versions (`kstuff`, `ShadowMountPlus`, `HEN`, `elfldr`): ___________________

2. **Launch succeeds**
   - [ ] Launching `ORBIT` from the Home screen hides the splash screen without a crash or kernel panic.
   - [ ] Notice the expected no-model toast (`ORBIT: no models; copy a .gguf to ...`).

3. **Native interface renders**
   - [ ] ORBIT dark obsidian/cyan interface renders sharply at 1920×1080 with Manrope typography and the animated core emblem.
   - [ ] Home status honestly displays **`No Model Loaded`** / **`Offline Fallback`** (never falsely claims a model is connected).

4. **DualSense navigation works**
   - [ ] D-pad / left stick moves focus across cards and rows cleanly.
   - [ ] L1 / R1 switches dock tabs smoothly.
   - [ ] Cross confirms, Circle backs out, Triangle/Square trigger their documented actions.

5. **All 7 pages open without crashing**
   - [ ] **Home**
   - [ ] **Chat**
   - [ ] **Models** (shows empty/local list cleanly; do **not** download a model during this first smoke test)
   - [ ] **Memory** (empty state renders; optionally add and delete 1 test note to verify local JSON persistence)
   - [ ] **Settings** (ORBIT category shows Personality tone picker, loopback runtime info, memory backend)
   - [ ] **Console** (sensor charts render cleanly or gracefully report unavailable without crashing)
   - [ ] **API** (endpoint documentation screen renders cleanly)

6. **Chat UI opens without requiring a model**
   - [ ] Chat page opens with zero model loaded.
   - [ ] Sending a test prompt (Cross/Triangle OSK or Square quick prompt) returns an explicitly labeled amber **`OFFLINE`** fallback response without hanging or crashing.

7. **Console diagnostics work**
   - [ ] **Settings → Diagnostics** opens and displays live log lines (or clean empty state).
   - [ ] Check whether `memory at start` reports direct pool and flexible pool sizes.

8. **Clean exit**
   - [ ] Exit ORBIT cleanly using the PS button → **Close Game/App** (or by writing `/data/ORBIT/quit` over FTP, which triggers ORBIT's clean `LoadExec("exit")` shutdown path).
   - [ ] **Do NOT force-kill** the rendering title process via payload kill tools.
   - [ ] Confirm the PS5 returns cleanly to the Home screen with no hang or shutdown.

9. **Log retrieval (if app runs OR crashes)**
   - [ ] Retrieve logs from full storage (if HEN opened `/data`):
     - `/data/ORBIT/app.log`
     - `/data/ORBIT/llama.log` *(may not exist when no model started)*
     - `/data/ORBIT/orbit_config.json`
     - `/data/ORBIT/memories.json` *(if a note was saved)*
   - [ ] If `/data` was closed (sandboxed HEN), retrieve from app storage:
     - `/download0/ORBIT/app.log` (host path: `/mnt/sandbox/PPSA94700_000/download0/ORBIT/app.log`)
     - `/download0/ORBIT/data-closed` *(if created)*
   - [ ] If a kernel panic or immediate black screen occurs, record the exact last step, HEN/kstuff version, and `klogsrv` output (if running).

---

## Stop Gate

Do **NOT** copy or download a Qwen GGUF model until items **1–9** above are recorded cleanly on FW 14.42.
