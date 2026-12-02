# GopFramebuffer

UEFI GOP framebuffer and MobileFramebuffer integration, forked from [UniXNU/GopFramebuffer](https://github.com/UniXNU/GopFramebuffer) with Xiaomi Pad 7 (`uke`) display extensions.

CPU and GPU scanout are supported. With `vsync=<Hz>`, a work-loop timer sends the MobileFramebuffer vsync message to the compositor.

Swaps carry one full-screen surface: 8-bit BGRA, plain or in the one-plane compressed spelling, or half-float RGBA. With `dpu-scanout=2` the display pipes fetch an 8-bit surface themselves. A half-float surface cannot be fetched: the GPU client converts it into the scanout memory (`fb-gpu=1`), or the CPU does when no client takes it. `fb-half=2` reads half-float values as already encoded. A render server that takes the device for a virtual machine presents half float. `native_legacy_formats` counts the swaps of each format, the swaps refused for their format and the frames on each path.

Direct display keeps the first successful GPU fence snapshot for each swap. Busy or unavailable queries retry after 200 microseconds. Reaching 250 milliseconds records a slow wait; the current frame stays on screen until the target completes or the display family cancels the swap. Cancellation clears the pending fence timer and snapshot.

Run the fence-wait regression check with `python3 Test/check-fence-wait.py`. It compiles the display's fence-wait and cancellation methods against a simulated GPU with AddressSanitizer and UndefinedBehaviorSanitizer.

On macOS the first accepted swap hands the panel over: the kernel's progress meter is stopped, then its console is paused. `sysctl kern.progressmeterenable` reads 0 once the compositor has the panel. Run the check with `python3 Test/check-console-handoff.py`.

Build and interface details: [documentation](https://unixnu.com/drivers/gop-framebuffer). Component sources and dependencies: [catalog](https://unixnu.com/reference/components).

## Frame diagnostics

`gpu-trace=1` records display arrival, fence and latch in the kernel GPU ring. Repeated pending display queries are coalesced. See [GPU frame diagnostics](https://unixnu.com/porting/gpu-diagnostics) for fields and decoding.

Display traces obtain physical addresses from prepared direct-display slots. Validation records use address zero until a slot is mapped; the flip record supplies the mapped address. Observers do not prepare memory or query unwired descriptors.

The macOS display attributes, timing and color elements and hot-plug state follow the display driver of [macOS-DroidVM](https://github.com/Droid-VM/macOS-DroidVM).

## Uke extensions

- **IRQ-driven fence rechecks**: A pending direct-scanout retry checks fence progress before repeating validation/preparation. When the platform delivers a CP fence IRQ, a coalesced callout rechecks the waiting fence under the display work-loop gate and relaxes the fallback polling timer from 200 µs to 500 µs.
- **All-layers-disabled scanout**: Fills the GOP buffer before programming the DPU flip and keeps the displayed direct slot pinned until latch; latch timeout retires cleanly without reporting a confirmed black scanout.
- **Secondary DisplayPort framebuffer (`uke-dp-desktop=1`)**: Publishes an optional secondary Legacy framebuffer that connects after the primary display's first swap and accepts one BGRA, RGhA or two-plane `b3a8` layer with independent source/target rectangle validation and scaling.
