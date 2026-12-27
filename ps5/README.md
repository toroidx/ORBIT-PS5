# ORBIT `ps5/` Target Subsystem Directory

This directory defines ORBIT's progressive native PS5 layout without prematurely moving build-coupled files before the PS5 cross-compiler is online.

Currently, the **single active PS5 working foundation** lives in `source/ps5lm/PS5LM-main/` (forked from PS5LM `0.13.0`; pristine original kept in `PS5LM.zip`).

## Planned Subsystem Migration (Phase 2.1B → Phase 4)

| Target Path | Source in Working Foundation | Phase |
| :--- | :--- | :---: |
| `ps5/runtime/` | `compat_app.c`, `cpp_runtime.cpp`, `heap_info.*`, `log_sink.*`, `storage.*`, `launch_app.c`, `sce_sys/param.json`, `patches/sdk/` | Phase 2.1B |
| `ps5/inference/` | `model_plan.*`, `activity.cpp`, `patches/*.patch`, `patches/mesa/` (RADV + `llama-server` loopback bridge to `orbit-ps5/src/providers/`) | Phase 2.1B |
| `ps5/graphics/` | `display.*`, symbol-isolated `libps5lm_gl.a` wrapper, ORBIT orb & panel renderer (replacing `dashboard.cpp`) | Phase 4 |
| `ps5/input/` | `usb_input.*` + `hui::ps5::Pad` mapped to `orbit::platform::IInputController` | Phase 4 |
| `ps5/audio/` | `hui::ps5::AudioOut` chimes + isolated FW 14.42 DualSense speaker/mic probe | Phase 7 |
