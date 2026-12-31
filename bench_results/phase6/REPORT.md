# Phase 6 — report (2026-12-31)

**P1 — redundant CPU clear: fixed.** `Renderer.clear()` filled `zbuf`
(2M floats, 8 MB) every frame. The GPU path never reads it — the OpenCL
tile rasteriser has its own depth buffer and `fz_gfx_triq_flush` returns
early on an empty queue. Added `Renderer.no_zbuf_clear`, set by `World.tick()`
from `use_gpu`; the CPU path and the GPU readback path still clear.

1080p, 500 objects, GPU, 300 frames / 50 warm, alternating A/B:

| | tick µs | frame µs |
|---|---:|---:|
| before | 645 / 789 | 3455 / 3747 |
| after | 8 / 7 | 2910 / 2815 |

~800 µs, ~21% — above the 13% run noise (ranges do not overlap).
Identical output (mean brightness) for GPU+AO+post, GPU+post, CPU+AO.
Leak count unchanged (4162 both). CPU path and probe path preserved.

**P2 — CPU AO.** Kernel window clamped once and row pointer hoisted out of
the tap loop (no algorithm change). CPU AO cost 4696 → 4351 µs (7%).
Brightness unchanged.

**P3 — texture hot loop.** `fz_gfx_tri_tex` per-pixel loop: `1.0/iz`
division, `floor()` for wrap, and three `/255` channel scales per pixel.
Documented only; no pipeline change.

No warnings. Report: this file.
