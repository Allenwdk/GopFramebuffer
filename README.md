# GopFramebuffer

UEFI GOP framebuffer and MobileFramebuffer integration.

CPU and GPU scanout are supported. With `vsync=<Hz>`, a work-loop timer sends the MobileFramebuffer vsync message to the compositor.

Swaps carry one full-screen surface: 8-bit BGRA, plain or in the one-plane compressed spelling, or half-float RGBA. With `dpu-scanout=2` the display pipes fetch an 8-bit surface themselves. A half-float surface cannot be fetched: the GPU client converts it into the scanout memory (`fb-gpu=1`), or the CPU does when no client takes it. `fb-half=2` reads half-float values as already encoded. A render server that takes the device for a virtual machine presents half float. `native_legacy_formats` counts the swaps of each format, the swaps refused for their format and the frames on each path.

Direct display keeps the first successful GPU fence snapshot for each swap. Busy or unavailable queries retry after 200 microseconds. Reaching 250 milliseconds records a slow wait; the current frame stays on screen until the target completes or the display family cancels the swap. Cancellation clears the pending fence timer and snapshot.

Run the fence-wait regression check with `python3 Test/check-fence-wait.py`. It compiles the display's fence-wait and cancellation methods against a simulated GPU with AddressSanitizer and UndefinedBehaviorSanitizer.

On macOS the first accepted swap hands the panel over: the kernel's progress meter is stopped, then its console is paused. The meter is the bar the kernel draws low on the screen from the moment it takes the display; left running, its timer keeps drawing into the boot framebuffer for about 24 minutes, and a blank frame in that time (the display asleep) shows the pieces drawn after it. `sysctl kern.progressmeterenable` reads 0 once the compositor has the panel. Run the check with `python3 Test/check-console-handoff.py`.

Build and interface details: [documentation](https://unixnu.com/drivers/gop-framebuffer). Component sources and dependencies: [catalog](https://unixnu.com/reference/components).

## Frame diagnostics

`gpu-trace=1` records display arrival, fence and latch in the kernel GPU ring. Repeated pending display queries are coalesced. See [GPU frame diagnostics](https://unixnu.com/porting/gpu-diagnostics) for fields and decoding.

Display traces obtain physical addresses from prepared direct-display slots. Validation records use address zero until a slot is mapped; the flip record supplies the mapped address. Observers do not prepare memory or query unwired descriptors.


## Uke 24A446 integration (2026-11-03)

The requested-scanout initialization correction and upstream fence/cancellation lifecycle are included in the user-accepted uke GPU baseline (kernel CRC `90B6BC701210D9DB`). Boot, icon/widget loading and Settings/Dock transitions are reported working after the corresponding Metal library fix. No isolated display-throughput or long-run timing result is inferred.

A pending direct scanout retry on the same validated queue head checks fence progress before repeating surface validation and scanout preparation. A completed fence is followed by the original checks before scanout. In diagnostic mode 2 the latch trace records the final status, including a timeout.

When the platform delivers a CP fence IRQ, direct scanout can recheck the waiting fence on its work loop. The notification alone cannot release a frame. The timer remains as a fallback.

The hard IRQ queues a coalesced callout at the default timer's priority. The callout takes the display work-loop gate for a fence recheck. The 200 µs timer remains until a recheck actually runs from the IRQ path, then changes to a 500 µs fallback.

For an all-layers-disabled swap on the direct path, fill the GOP buffer before programming the DPU flip. Keep the displayed direct slot pinned until the flip latches. A latch timeout retires the request without reporting a confirmed black scanout.

The macOS display attributes, the timing and color elements and the hot plug state follow the display driver of [macOS-DroidVM](https://github.com/Droid-VM/macOS-DroidVM), the DroidVM port booted with UniXNU.

The Uke 24A446 build can publish a secondary Legacy framebuffer with `uke-dp-desktop=1`. It registers a disconnected connector during display enumeration. The framebuffer's `external` property is an OSBoolean, and the provider's property of the same name is a four-byte OSData index. It sends the connection notification after the primary display completes its first swap and the board supplies the DP mode and scanout buffers. It uses the original IOMFB notification and swap completion paths. The DP connector removes its transfer callbacks under the framebuffer's work-loop gate before it retires the hardware and releases the buffers. The second instance accepts one BGRA, RGhA or two-plane b3a8 layer over black. It validates source and target rectangles independently and scales into the target rectangle when needed.
