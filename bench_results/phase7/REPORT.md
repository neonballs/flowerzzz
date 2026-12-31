# Phase 7 — CPU texture performance (2026-12-31)

**Profile (isolated loop, min-of-N, 5000-tri wall):**
floor 885 µs (20%), reciprocal 667 µs (15%), colour scaling 160 µs (3.6%).
Floor is the most expensive; optimised first.

**Change.** In `fz_raster_tex` (deferred queue — the hot path) and
`fz_gfx_tri_tex` (direct path): when `wrap==0`, `tw`/`th` are powers of two
and all three triangle UVs are non-negative, `u -= floor(u); tx=(int)(u*tw);
clamp` is exactly `(int)(u*tw) & (tw-1)` — no `floor`, no clamps.
Everything else keeps the original path unchanged.

Equivalence: 2M brute-forced samples, 0 mismatches (non-negative u).
Negative UVs, non-pow2 textures and clamp wrap take the original code.
Perspective-correct interpolation, API and memory untouched.

**Result** (5000-tri textured wall, CPU, 1080p, 60 frames, 6 runs):

| | min µs | median µs |
|---|---:|---:|
| before | 3908 | 4185 |
| after | 3529 | 3869 |

~9.7% (min), ~7.6% (median). Output brightness identical
(34.654504630929). Leaks 190 both. Zero compiler warnings.

Report: this file. CSVs alongside.
