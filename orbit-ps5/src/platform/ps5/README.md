# PS5 Platform Integration Checklist (Firmware 14.42)

This directory isolates **all** PS5-specific code from the portable `src/core/` and `src/providers/` modules.

Before filling in hardware adapters, confirm each item directly on your console and installed `PS5_PAYLOAD_SDK`:

1. **Toolchain & CRT:** Verify `prospero-clang++` builds and runs a minimal `main()` ELF cleanly on firmware 14.42 via your ELF loader.
2. **Writable storage path:** Confirm read/write access (e.g., `/data/orbit/`) for `FileMemoryStore` or `SqliteMemoryStore`.
3. **Networking sanity check:** Run `OpenAiHttpProvider::probe()` against `http://<oneplus-ip>:<port>/v1/models` to confirm POSIX sockets / `poll()` work in your loader context.
4. **Renderer (`IRenderer`):** Implement using your verified `libSceVideoOut` stub or SDL2 Prospero port. Render the dark canvas (`0xFF07090D`), cyan animated circular core (`0xFF22D3EE`), state indicator (`idle / listening / thinking / speaking`), and expandable conversation panel.
5. **Controller (`IInputController`):** Implement using verified `libScePad` stubs mapping D-pad / sticks / Cross / Circle / Options / Share into `orbit::platform::InputAction`.
6. **Audio (`IAudioOutput`, `IAudioInput`):** Treat `libSceAudioOut` and especially `libSceAudioIn` (DualSense mic / speaker) as unverified until tested on firmware 14.42. Keep `NullAudioInput` active unless mic capture succeeds safely.
