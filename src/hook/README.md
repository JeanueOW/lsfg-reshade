# Adding a capture backend

Add the implementation to this directory as `<api>.cpp` and its name to `LSFG_APIS` in the root CMakeLists.txt. A static `BackendInit` at the end of the file registers it. Include `imgui.h` before `reshade.hpp` in units that use the overlay. ReShade may call init and uninit repeatedly. Register callbacks on every init. Install process-lifetime hooks once, in a safe callback after init, with `HookManager::queue` and `apply`. Always call the trampoline when unarmed. Use the full system module through `HookManager::system`.

For another DXGI API, implement `Capture` in `dxgi.hpp` and call `register_dxgi(api, name, factory)`. The factory receives the shadow chain and the original device or queue. Return null on unsupported devices. Override `adapter` for a D3D12 queue to identify its device by LUID. The wrapper handles the HWND, simulated fullscreen, presentation and shutdown. Drop all back-buffer references before returning from `drain`. Update per-buffer queues in `resized` when provided.

For other APIs, call `eligible` on the real HWND and use a `ShadowWindow` if the driver must still present. Create one `Session` on the creation thread with the hardware LUID. Roll back the entire redirect on failure. Synchronize the shadow geometry with `sync` before querying sizes. Serialize calls for one session without holding locks during graphics calls, waits or callbacks.

For each frame follow `present/session.hpp`. Import slots by generation and index.

- `Fence` is preferred. Signal the timeline after the copy and flush. When the slot asks for `hold`, make the queue wait for the gate of that slot after the signal, so that the next frame of the game does not compete with the engine. If the original present blocks until the gate opens, or if it is visible below an overlay, put the wait behind it. Skip the wait if the API cannot express it. That only costs latency.
- `Legacy` producers (D3D9Ex, D3D10) open handles supplied by the engine and pass an owning completion callback, which the engine thread polls.
- `Keyed` producers acquire key 0 and release key 1.

On copy failure cancel the reservation. Present the shadow, then throttle. Never submit test presents. Destroy the session before device-side imports, the shadow chain and its window.

Run the matching fgprobe matrix with `-Trace`. Confirm takeover in the ReShade log, pixel and timing checks in fgverify, and compare lifetime results to the corresponding control.
