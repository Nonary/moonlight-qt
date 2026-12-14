The optional benchmark uses the real PyroWave GPU encoder to prepare inputs,
then times native framing, independent LZ4 compression and client expansion with
exact coefficient-byte comparison. It reports CPU stages and modeled gigabit wire
time separately; GPU encode/decode, capture, parity calculation and presentation
are excluded. Previous Hybrid/XOR/reference-cache measurements do not apply.

Build tests/pyrowave/benchmark.pro in the moonlight-dev container, then run
`pyrowave_compression_benchmark 3840 2160 1.6 300`. Set VIBESHINE_SOURCE_DIR when
the sibling Vibeshine checkout is unavailable. A Vulkan GPU is required. The
benchmark is opt-in and absent from normal test builds. Use matched live sessions
to assess delivery and smoothness; modeled timing is not a link measurement.

## Steam Deck HDR rendering

The optional Linux benchmark in `deckrender/bench.pro` decodes a complete 4K
4:4:4 10-bit PyroWave frame into shared Vulkan surfaces and draws it with
libplacebo. Pass the matching Moonlight source and compiled build directories
to qmake as `MOONLIGHT_ROOT` and `MOONLIGHT_BUILD`. Run
`deckbench frame.pw - 1856` for offscreen timings. An output filename in place
of the dash enables readback of all three planes and the offscreen HDR target.
Set `PW_FSR=1` to force alternating interpolation and forward projection after
the first frame. This measures shader cost independently of the pacing worker.
`PW_PACED=1 PW_FPS=120` requests a 120 fps input clock. An offscreen run
does not measure physical presentation.

Inside a 4K Gamescope HDR session, set `PW_WSI=1` for a 116 fps source clock
and an HDR10 swapchain. FIFO matches the SteamOS Gaming Mode stream validated
on a docked OLED Deck. Set `PW_PRESENT_MODE=mailbox` to measure the effect of
replacing queued images. With `WAYLAND_DEBUG=client`, correlate
`set_present_time` requests and `past_present_timing` replies by ID. Exclude
warmup and teardown. Report the submitted rate and the number of submissions
with positive compositor feedback. Gamescope's periodic FPS counter counts
paint calls, and its predicted display times are distinct from optical evidence.
