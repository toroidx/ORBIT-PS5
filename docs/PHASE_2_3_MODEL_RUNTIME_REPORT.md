# Phase 2.3 Report — Model Intelligence, Runtime Audit & Resource Manager

**Repository:** `toroidx/ORBIT-PS5`  
**Target Console:** Jailbroken PS5 Digital Edition · Firmware **14.42**  
**App Identity (Unchanged):** `PPSA94700` · `UP9000-PPSA94700_00-ORBITCOMPANION01` · `ORBIT` (current: `0.2.3` / `param.json` `01.002.003`; Phase 2.3 originally shipped as `0.2.1` → `0.2.2`)  
**Verification Boundary:** Phase 2.2A **native launch & 7-page UI verified on PS5 FW 14.42**. **Model loading/inference on FW 14.42 and retail-game coexistence are NOT YET VERIFIED.** No large model weights were downloaded into this workspace.

---

## 1. Phase 2.3A — Model & Architecture Audit

### Exact Identity Behind the Catalogue's "Qwen 3.8 27B" Entry
Verified verbatim in `source/ps5lm/PS5LM-main/ps5/app/suggested.hpp:37–40` and live Hugging Face API metadata at the pinned commit:

| Field | Verified Value |
| :--- | :--- |
| Catalogue Name | `Qwen 3.8 27B` (decision: `false`) |
| Hugging Face Repo | `unsloth/Qwen3.8-27B-GGUF` (base model `Qwen/Qwen3.8-27B`, Apache 2.0) |
| Pinned Commit | `43f522df59109a037f64f1e29ab1eff5c00e8e1e` |
| File | `Qwen3.8-27B-UD-Q2_K_XL.gguf` |
| Exact File Size | `9,828,981,664` bytes (**9.15 GiB** / 9.83 GB decimal; matches ~9.2 GB displayed in UI) |
| SHA-256 | `fd4730dd8aad070517978752b63d530aeb1740d2283cab9fa24f1e404032ddb0` |
| Catalogue `mmproj` | **Empty `{}` (text-only in Suggested catalogue)** |
| Architecture Type | **Dense** (`Qwen3_5ForConditionalGeneration`, `model_type: "qwen3_5"`), **hybrid attention** |
| Layers / Dimensions | 64 base layers (48 Gated DeltaNet `linear_attention` + 16 `full_attention`, `full_attention_interval = 4`) + 1 native MTP layer (`mtp_num_hidden_layers = 1`); `hidden_size = 5120`, `intermediate_size = 17408`, `num_attention_heads = 24`, `num_key_value_heads = 4`, `head_dim = 256`, `vocab_size = 248320` |
| Linear Attention State | `linear_num_key_heads = 16`, `linear_num_value_heads = 48`, `linear_key_head_dim = 128`, `linear_value_head_dim = 128`, `linear_conv_kernel_dim = 4`, `mamba_ssm_dtype = "float32"` |
| Context Length | `max_position_embeddings = 262144` (262K trained; catalogue/planner targets **64k** on GPU with `q4_0` KV) |
| Multimodal Support | **Natively supports image & video** (`language_model_only: false`, `image_token_id: 248056`, `video_token_id: 248057`, `vision_config.model_type: "qwen3_5_vision"`, depth 27, hidden 1152, patch 16, spatial_merge 2, temporal_patch 2) |
| Separate Projector Required? | **Yes** — separate `mmproj` GGUF file required for image/video input |
| Matching `mmproj` in HF Repo | `mmproj-F16.gguf` (`927,607,488` B / **0.86 GiB**, SHA-256 `cbb841a9ee0636b2ec172f5bb8df2ea8dfeb01e90fe7c6126581d662a0b4e43e`) · `mmproj-BF16.gguf` (`931,146,432` B / **0.87 GiB**, SHA-256 `83ee4f4f205fa514161778c41df1ea14144faa0f713510893b63c2395f5c2d53`) |
| Standalone MTP File in HF Repo | `MTP/mtp-Qwen3.8-27B-Q4_0.gguf` (`1,369,590,656` B / 1.28 GiB) — note `UD-Q2_K_XL` already carries native MTP metadata used by `model_plan.cpp` |
| Recommended Sampling | `--temp 0.6 --top-p 0.95 --top-k 20 --min-p 0` (`model_plan.cpp:991–992`) |

### Selected `unsloth/Qwen3.8-27B-GGUF` Quantization Sizes (Pinned Commit)
| File | Bytes | GiB | PS5 12.1875 GiB Pool Assessment (Theory / Upstream) |
| :--- | ---: | ---: | :--- |
| `Qwen3.8-27B-UD-IQ1_S.gguf` | 6,192,222,208 | 5.77 | Fits easily; lowest quantization quality |
| `Qwen3.8-27B-UD-IQ1_M.gguf` | 6,729,166,848 | 6.27 | Fits easily; aggressive 1-bit quant |
| `Qwen3.8-27B-UD-IQ2_XXS.gguf` | 7,206,043,648 | 6.71 | Upstream tested (`82 s` load, slower kernels: ~15 vs ~20 tok/s) |
| `Qwen3.8-27B-UD-IQ2_S.gguf` | 8,371,970,048 | 7.80 | Best candidate if pairing with `mmproj-F16.gguf` (0.86 GiB) |
| **`Qwen3.8-27B-UD-Q2_K_XL.gguf`** | **9,828,981,664** | **9.15** | **Suggested text-only default; tight with 64k KV + UI (~1.14 GiB free on PS5 Slim)** |
| `Qwen3.8-27B-UD-IQ3_XXS.gguf` | 10,934,860,704 | 10.18 | Very tight; likely leaves insufficient KV/compute headroom |
| `Qwen3.8-27B-UD-IQ3_S.gguf` | 12,040,883,104 | 11.21 | **Does not fit** with KV, compute buffers, and UI |
| `Qwen3.8-27B-Q4_0.gguf` | 16,056,478,688 | 14.95 | **Does not fit** |

*(Note: `Bonsai 2 27B` ternary `Q2_0` at `7.10 GiB` is also present in `suggested.hpp:47–51`, marked not yet run on console by upstream.)*

### Comparison: `Qwen 3.8 27B` vs. Previous `Qwen3.5-9B` Targets

| Dimension | `Qwen 3.8 27B` (`unsloth` UD-Q2_K_XL) | `Qwen 3.5 9B` (`unsloth` Q4_K_M) | `Qwen3.5-9B Uncensored HauhauCS Aggressive` (Q4_K_M) |
| :--- | :--- | :--- | :--- |
| HF Repository | `unsloth/Qwen3.8-27B-GGUF` (pinned) | `unsloth/Qwen3.5-9B-GGUF` (pinned) | `HauhauCS/Qwen3.5-9B-Uncensored-HauhauCS-Aggressive` |
| Quant / Weights Size | `UD-Q2_K_XL` — **9.15 GiB** (`9.83 GB`) | `Q4_K_M` — **5.29 GiB** (`5.68 GB`) | `Q4_K_M` — **5.24 GiB** (`5.63 GB`) |
| Architecture | Dense hybrid (`qwen3_5`, 64L + MTP) | Dense hybrid (`qwen3_5`) | Dense hybrid (`qwen3_5`) |
| Vision Projector (`mmproj`) | Separate (`mmproj-F16.gguf` **0.86 GiB**; **not** in Suggested entry) | Separate (`mmproj-F16.gguf` **0.86 GiB**; **not** in Suggested entry) | Separate (`mmproj-...-BF16.gguf` **0.86 GiB**) |
| Weights + `mmproj` | **10.01 GiB** (tight! prefer `UD-IQ2_S` = 8.66 GiB if multimodal) | **6.15 GiB** | **6.10 GiB** |
| Upstream PS5 Speed (≤13.60, *not* FW 14.42) | **~19.8–22.9 tok/s** (26.2 tok/s JSON w/ MTP) | **~55 tok/s** (catalogue value) | Not measured by upstream (expected similar to 9B Q4_K_M) |
| Free Pool Headroom (12.19 GiB pool, 64k KV) | **~0.98–1.26 GiB free** (`q4_0` KV, text-only) | **~5.0–5.3 GiB free** (`q8_0` KV, text-only, comparable to Ornith-1.5-9B) | Expected ~5 GiB free text-only / ~4 GiB free w/ `mmproj` |
| Quality / Reasoning Tradeoff | Stronger 27B reasoning capacity at 2-bit quant | Much higher tok/s & headroom at clean 4-bit quant | Refusal-removed 9B at clean 4-bit quant + BF16 vision |
| Retail-Game Coexistence Headroom | **Very unlikely** (near-full direct pool) | Still unverified; far more flexible than 27B | Still unverified; far more flexible than 27B |

**Engineering Recommendation:** Keep **`Qwen3.5-9B` (Q4_K_M)** as the primary **balanced/multimodal/interactive** target (high speed, ~4–5× more headroom, safe `mmproj` fit, better suited for voice/companion responsiveness), and evaluate **`Qwen 3.8 27B`** as a **high-intelligence text-only mode** (`UD-Q2_K_XL` at 64k `q4_0` KV, or `UD-IQ2_S` + `mmproj-F16.gguf` if multimodal 27B is desired). **Do not remove 9B support or promote 27B to sole default until FW 14.42 hardware benchmarks pass.**

---

## 2. Phase 2.3B — Runtime Compatibility & Vulkan Audit

- **Pinned `llama.cpp` Commit:** `d2bceda3de6d61429b885f4f012bc983c6dcfd50`
- **PS5LM Patch Stack:** **75 patches** preserved intact (`52` root, `10` fleet, `4` ftpsrv, `4` mesa, `5` sdk).
- **Architecture Support:** `Qwen 3.8 27B` uses `qwen3_5` hybrid Gated DeltaNet + gated full attention + optional MTP + `qwen3_5_vision`. This architecture **is already supported by the pinned `llama.cpp` commit and existing PS5LM patches**:
  - `0013-qwen35-keeps-earlier-thinking.patch`
  - `0018-sampling-backend-sampling-with-a-budget-and-a-grammar.patch`
  - `0021-mtmd-warm-qwen-vl-at-the-image-cap.patch` (vision warming for Qwen VL)
  - `0029-server-seqrm-fallback.patch` (safe rewind fallback on hybrid recurrent state)
  - `0031–0033` (RDNA2 matvec rows, IQ/MMQ batch thresholds, IQ2/IQ3/Q8_1 Vulkan shaders)
  - `0035–0036` (lazy backend-sampling outputs & batched argmax — saves 100–250 MiB host buffers)
- **New CPU/Vulkan Kernels Required?** **No** for `UD-Q2_K_XL` / `UD-IQ2_S` text-only (upstream already built & ran both on RADV NAVI21).
- **PS5 RADV/Vulkan Compatibility:**
  - Verified by **upstream PS5LM** on PS5 Slim (FW ≤13.60): `Qwen3.8-27B UD-Q2_K_XL` (`64k q4_0`, `-ub 256`, `--backend-sampling`) ran at `140.2 tok/s` prompt / `19.8 tok/s` gen (`22.85 tok/s` stochastic / `26.22 tok/s` strict JSON with auto `draft-mtp`).
  - **NOT yet verified on ORBIT's PS5 FW 14.42** — RADV ioctl/shader stability on 14.42 requires a live model-loading test.
- **Target A Stock Baseline:** Untouched (`PPSA99575`).

---

## 3. Phase 2.3C — Memory Budget & Benchmark Plan

### Realistic Direct Memory Budget Estimate (`12.1875 GiB` Title Pool on Non-Pro PS5)
*(Figures labeled **budgeted** come from file sizes and `model_plan.cpp` formulas — NOT measured on FW 14.42.)*

| Component | `Qwen 3.8 27B UD-Q2_K_XL` (64k `q4_0`, text-only) | `Qwen 3.8 27B UD-IQ2_S` + `mmproj-F16` (vision) | `Qwen 3.5 9B Q4_K_M` + `mmproj-F16` (64k `q8_0`) |
| :--- | ---: | ---: | ---: |
| Weights (exact file size) | 9.15 GiB | 7.80 GiB | 5.29 GiB (5.24 HauhauCS) |
| Vision projector (`mmproj`) | 0.00 GiB | 0.86 GiB | 0.86 GiB |
| KV cache + hybrid state (budgeted/upstream) | ~0.75–1.00 GiB | ~0.75–1.00 GiB | ~0.70–1.00 GiB |
| Vulkan compute + host reserve (`model_plan.cpp:1101`) | ~0.75–1.03 GiB (`-ub 64–512`) | ~1.50+ GiB (0.25 enc + 0.50 causal vision headroom) | ~1.50+ GiB (incl. vision headroom) |
| ORBIT native UI (`ps5-opengl` + Dashboard) | ~0.35 GiB | ~0.35 GiB | ~0.35 GiB |
| OS Flexible pool (separate `kernel.flexibleMemorySize`) | 256 MiB fixed | 256 MiB fixed | 256 MiB fixed |
| **Estimated Pool Free** | **~0.9–1.3 GiB** *(upstream: 1.14 GiB @ `-ub 256`)* | **~0.9–1.5 GiB** *(upstream comment `model_plan.hpp:128`)* | **~3.2–4.2 GiB** *(unverified)* |
| **Retail-Game Coexistence Margin** | **None / Unsafe** | **None / Unsafe** | **Unverified / Likely insufficient for AAA titles** |

**Critical Unloading Discovery (`CONSOLE.md:226`):** Unloading a model in-process leaves GPU memory leaked (`11.01 GiB → 5.77 GiB` free on `Qwen3.8-27B UD-IQ2_XXS` 64k). Safe unloading **must** restart the process via `sceSystemServiceLoadExec("/app0/eboot.bin", nullptr)` after writing `"none"` to `model.txt`.

### Required FW 14.42 Hardware Benchmark Plan
Run strictly in ascending risk order (`Qwen3.5-0.8B` → `Qwen3.5-9B Q4_K_M` → `Qwen3.8-27B UD-Q2_K_XL` → `mmproj` tests), logging `app.log` and `orbit_runtime_status.txt` for every run:
1. **Model Load Test:** Cold load duration (s), zero `VK_ERROR_DEVICE_LOST`, exact `sceKernelGetDirectMemorySize()` and `avail` before/after load.
2. **Peak Memory:** Lowest `direct_pool_free`, `flexible_free`, and `cpu_heap_peak` during prefill & generation.
3. **Generation Speed:** Steady-state `tok/s` (default sampling, thinking on/off, MTP on/off where supported).
4. **Prompt Processing Speed:** `tok/s` on 512 / 4,096 / 6,830-token prompts at `-ub 64/128/256`.
5. **Context Growth:** Free direct memory at 8k, 16k, 32k, and 64k active tokens.
6. **Image Inference (9B / 27B `UD-IQ2_S` + `mmproj`):** Single screenshot latency, peak free memory, and repeated 25–100 image run to detect vision-buffer shrinkage.
7. **Repeated Inference / Leak Check:** 20 consecutive turns + idle trim (`ps5lm::heap_trim()`) verifying `direct_pool_free` stabilizes.
8. **Stability & Safe Unload:** `LoadExec` restart restores the full direct-memory pool; verify clean persistence of `/data/ORBIT/`.

---

## 4. Phase 2.3D — Central ORBIT Resource Manager (Implemented)

Added portable C++17 module:
- `orbit-ps5/src/core/resource_manager.hpp`
- `orbit-ps5/src/core/resource_manager.cpp`
- `orbit-ps5/tests/resource_manager_tests.cpp` (**6/6 host tests passing**)

Wired into:
- `orbit-ps5/Makefile`, `orbit-ps5/CMakeLists.txt`
- `source/ps5lm/PS5LM-main/scripts/build-app.sh` (Target B only; Target A untouched)
- `scripts/test-orbit-app-host.sh`
- `source/ps5lm/PS5LM-main/ps5/app/orbit_app.{hpp,cpp}`
- `source/ps5lm/PS5LM-main/ps5/app/main.cpp` (forwards **real** `sceKernel*` + `heap_figures()` readings in `log_memory()`; leaves Vulkan counters explicitly `unmeasured` until queried directly)

Key capabilities:
- **Strict Honesty (No Fake Telemetry):** Every byte counter uses `MeasuredBytes { bytes, measured }`. Unmeasured defaults stay `PressureLevel::Unknown` — never falsely reporting `Normal` or `0` usage. Planned `ModelBudget` is kept strictly separate from measured `MemorySnapshot`.
- **Pressure Classification with Hysteresis:** `Normal` / `Elevated` (`< 1,280 MiB` direct or `< 48 MiB` flex) / `Critical` (`< 512 MiB` direct or `< 24 MiB` flex) with `128 MiB` / `8 MiB` hysteresis bands.
- **KV & Context Policy:** `recommended_ctx_limit()` clamps context to `65536` (`Normal`/`Unknown`), `32768` (`Elevated`), or `4096` (`Critical`).
- **Single-Slot GPU Scheduler:** Enforces 1 in-flight GPU inference; defers `Background` work under `Elevated` pressure; refuses GPU turns under `Critical` pressure (running cleanup hooks first and falling back cleanly to zero-GPU offline recall when `auto_fallback` is enabled).
- **Vision Buffer Pool Accounting:** Tracks reusable buffer handles, high-water marks, reuse hits, and automatically purges idle buffers when pressure escalates.
- **Safe Unload Planning:** Defaults to `UnloadStrategy::RestartProcessLoadExec`, sets `unload_pending`, invokes cleanup hooks, and outputs the exact `LoadExec` action required to reclaim leaked GPU direct memory.
- **Diagnostics:** Written to `orbit_runtime_status.txt` and logged via `status_summary()` with explicit `(measured)` / `(budgeted)` / `unmeasured` labels.

---

## 5. Planned Roadmap Notes: Phases 2.4–2.8 (Design Only — Not Implemented)

- **Phase 2.4 — Real-Time Visual Intelligence (`2.4A`–`2.4E`):**
  - *Platform constraint:* A standalone foreground PS5 homebrew title **cannot automatically read another running retail game's framebuffer**.
  - Planned staged paths: `2.4A` manual screenshot import (`/data/ORBIT/inbox/`, USB, LAN upload), `2.4B` Capture Gallery read feasibility probe on FW 14.42, `2.4C` external HDMI capture card / Remote Play bridge from PC/phone, `2.4D` `orbit-vision` preprocessing + Resource Manager buffer reuse, `2.4E` grounded game-state prompts using `mmproj`.
- **Phase 2.5 — Game Knowledge & Retrieval:** Expand `GameNotesManager` with per-game structured guides, checklists, and lightweight local keyword/BM25 retrieval (zero heavy embedding model required on PS5).
- **Phase 2.6 — Persistent Memory:** Evolve `FileMemoryStore` with memory compaction, relevance scoring, pinned facts, and optional desktop/LAN sync export/import while keeping JSON atomic writes rock-solid on PS5.
- **Phase 2.7 — Voice & Audio:** Tier 1 phone/LAN Web Speech STT/TTS (`orbit-client`), Tier 2 TV `AudioOut` state chimes (`hui::ps5::AudioOut`), Tier 3 isolated FW 14.42 probe for DualSense speaker & `libSceAudioIn` microphone ownership.
- **Phase 2.8 — Persistent Gaming Companion:** Separate experimental R&D track measuring real retail-game memory coexistence, `ShellUI` overlay feasibility, DualSense summon chord arbitration, and thin-client LAN fallback (`Go / No-Go / Hybrid` report).
