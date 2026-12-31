# Phase 5 — rendering scalability

Date: 2026-12-31
Machine: Intel i7-12700KF (20 threads), Arc A750, 16 GB DDR5, Arch `linux-zen`
Program: `bench_scaling.fz` (in `~/Projects/envenv/arena`)
Driver: `SDL_VIDEODRIVER=offscreen`, 300 measured frames, 50 warm-up, fixed seed 12345
Outputs: `bench_*.csv` (28 runs), `summary.csv`, `phase5_charts.png`

No renderer code was modified in this phase.

---

## 0. The headline

**Frame time is dominated by fixed per-frame costs, not by scene complexity.**

At 1920x1080 with the GPU path, 500 objects (6,000 triangles):

| stage | us | share |
|---|---:|---:|
| tick + CPU framebuffer clear | 821 | 19.7% |
| geometry submission (soup build) | 32 | 0.8% |
| GPU raster | 860 | 20.6% |
| presentation (blit / texture upload) | 2,457 | 58.9% |
| **frame total** | **4,170** | |

Ten times the objects costs 1.31x the raster time and **less** total frame time
(3,873 -> 3,712 us, within noise). Twenty-five times the triangles costs 1.74x the
raster time and 1.22x the frame.

The renderer does not hit a scalability wall inside the tested range. What it hits
is a **fixed 3.3 ms floor** (tick + clear + present) that no geometry change touches.

---

## 1. Scaling curves

### Object count (GPU, 1080p)

| objects | tris | geo us | GPU us | pres us | frame us |
|---:|---:|---:|---:|---:|---:|
| 100 | 1,200 | 7.7 | 650.5 | 2,434 | 3,873 |
| 500 | 6,000 | 32.1 | 860.4 | 2,456 | 4,170 |
| 1000 | 12,000 | 62.0 | 852.4 | 2,187 | 3,712 |

Geometry submission is **exactly linear** (8.0x for 10x objects).

**Correction (Phase 6):** two distinct mechanisms, often conflated:

- `gpu_soup_mesh()` in the runtime *does* keep a **persistent transformed-mesh
  cache** (`fz_mc[]`, keyed on buffer pointers + geometry signature +
  transform). A static object re-transforms nothing after its first frame.
- The **triangle soup** (the flat Stri list handed to the kernel) is still
  rebuilt from scratch every frame, so submission stays linear in triangle
  count regardless of the mesh cache.

The cache is therefore working as designed and is not a scalability limit —
the per-frame soup assembly is. It was not modified in Phase 6. Raster time is **sublinear** (1.31x for 10x objects): the boxes are
small on screen, so per-pixel work saturates while per-triangle work grows.

### Triangle count (GPU, 1080p, one full-screen wall)

| tris | geo us | GPU us | frame us |
|---:|---:|---:|---:|
| 1,000 | 4.9 | 628.1 | 3,516 |
| 5,000 | 19.6 | 771.8 | 3,791 |
| 10,000 | 40.3 | 837.3 | 3,799 |
| 25,000 | 106.1 | 1,094.5 | 4,280 |

Submission scales linearly (21.8x for 25x triangles — the small shortfall is
fixed per-mesh overhead). Raster is **sublinear** (1.74x for 25x) because the
wall covers the same pixels regardless of subdivision: the cost is per-pixel,
not per-triangle, until triangle count gets large.

### Screen coverage / overdraw (GPU, 1080p)

| overlapping full-screen layers | GPU us |
|---:|---:|
| 1 | 451.9 |
| 4 | 616.5 |
| 16 | 1,394.8 |

**Linear in overdraw** (3.09x for 16x layers; the intercept is the fixed
kernel/clear cost). This is the one axis where the rasteriser is genuinely
exposed: 16 layers of full-screen quads costs ~940 us of pure fill.

### Textures (CPU path, 5,000-triangle wall)

| | raster us |
|---|---:|
| flat | 242.7 |
| textured | 4,207.2 |

**17.3x.** Texture sampling on the CPU path is by far the most expensive thing
measured in this phase. The GPU kernel cannot sample textures at all (flat-shaded
only), so this axis is CPU-only by necessity — see Â§3.

### Path comparison (1080p)

| scene | CPU us | GPU us |
|---|---:|---:|
| 500 boxes | 2,715 | 3,689 |
| 5,000 tris | 3,268 | 3,791 |

The **CPU path is faster** for these scenes. The GPU path pays a full-frame
readback/upload on top of its raster, and the scenes are too light for the
rasteriser to win that back.

### Resolution (960x540 diagnostic)

| scene | 960x540 us | 1920x1080 us |
|---|---:|---:|
| 500 boxes | 1,211 | 4,170 |
| 25,000 tris | 1,582 | 4,280 |

Frame time scales ~3.4x for 4x the pixels — the fixed costs are pixel-proportional
(the clear and the upload), not constant.

### Motion, AO, post

| config | frame us |
|---|---:|
| 500 boxes, static | 3,707 |
| 500 boxes, moving | 3,710 |
| 500 boxes, AO on | 3,882 |
| 500 boxes, post on | 3,955 |

Motion is free (the per-frame transform is already rebuilt). AO and post are
inside the noise at this scene size.

### Memory

Peak RSS 271.0 / 272.1 / 275.4 MB at 100 / 500 / 1000 objects. Growth is
~4 KB per object — the soup arrays, no leak. No allocation-growth problem.

---

## 2. Where the time actually goes

A 1080p GPU frame, 500 objects:

```
tick + clear   821 us  ####################################
geo submit      32 us  #
GPU raster     860 us  ########################################
present       2456 us  ##############################################################
```

**Presentation is 59% of the frame.** It is an 8.29 MB move (1920x1080 int)
from the metal framebuffer to an SDL texture, every frame. At 960x540 it drops
to ~610 us, confirming it is pixel-proportional.

**tick + clear is 20%.** `World.tick()` calls `ren.clear(sky)` unconditionally,
which memsets the full 2M-int CPU framebuffer — even on the GPU path, where the
OpenCL kernel clears its own buffer and the CPU array is thrown away. That is
~820 us of pure waste per frame on the GPU path.

**Geometry submission is 0.8%.** It is linear but small: 106 us for 25,000
triangles. Optimising it would move the frame time by ~2%.

---

## 3. Texture-axis caveat (control requirement)

The GPU tile rasteriser (`fz_tile_raster`) is **flat-shaded only** — it has no
sampler, no UV, no texture path. A "textured" GPU run would be a lie, so the
texture axis was measured on the CPU path only, using `render_mesh_tex` with a
256x256 checker texture and real UVs. Both sides were verified to render
(mean brightness 76 flat / 35 textured, non-black).

---

## 4. Scalability limits found

1. **Presentation bandwidth** — the hard ceiling. 2.4 ms of every 1080p frame is
   the framebuffer upload, independent of scene.
2. **Redundant CPU clear** — 0.8 ms/frame on the GPU path, fully avoidable.
3. **CPU texture sampling** — 17x the flat cost; unusable for textured scenes.
4. **Overdraw** — the only geometry axis that scales linearly with cost.
5. Geometry submission and object count are **not** limits in the tested range.

---

## 5. Three recommended optimisations, ranked by measured impact

1. **Stop clearing the CPU framebuffer on the GPU path** (~820 us, ~20% of frame).
   Caveat: two identical 500-object GPU runs gave 4,170 and 3,689 us frame means
   (13% run-to-run spread), so treat sub-10% differences as noise.
   `World.tick()` calls `ren.clear()` before `flush3d()` knows which path will run.
   Skipping it when `use_gpu` is true removes the single largest self-inflicted cost.
   Verified: the GPU kernel clears its own buffer, so the CPU array is dead data.

2. **Cut the presentation upload** (~1.2-1.5 ms, ~35%). The Phase 4 staged-transfer
   work already showed a 425 us device->host path vs 1,579 us for the blocking
   read; that win was lost in the SDL upload, not the transfer. The remaining
   cost is `SDL_UpdateTexture` of 8 MB. A smaller internal resolution with a
   GPU-side upscale, or a persistent texture surface, is the next thing to try.

3. **Move texture sampling off the CPU** (17x on the texture axis). Either add a
   sampler to the OpenCL tile kernel, or keep textured scenes on a reduced
   resolution. Measured: 4,207 us vs 243 us at 5,000 triangles.

Deliberately **not** recommended: persistent geometry caching or visibility
rejection. Geometry submission is 0.8% of the frame; culling cannot pay for
itself when the frame is dominated by a fixed upload.

---

## 6. Reproduction

```
cd ~/Projects/envenv/arena
./run_scaling.sh                      # the whole matrix, ~2m20s

# one configuration
SDL_VIDEODRIVER=offscreen fz bench_scaling.fz --gfx --opt 3 --native --run -- \
    --scene objs --n 500 --path gpu --frames 300 --warm 50 --tag objs_500 \
    --out ~/.src/flowerzzz/bench_results/phase5
```

`bench_scaling.fz` axes: `--scene objs|tris|cover`, `--n`, `--motion`, `--tex`,
`--path gpu|cpu`, `--ao`, `--post`, `--w`, `--h`, `--frames`, `--warm`, `--seed`,
`--tag`, `--out`, `--probe`.

All outputs are written to `~/.src/flowerzzz/bench_results/phase5` on real disk,
never `/tmp`.

Per-run CSV fields: `frame_mean/median/p95/min/max_us`, `tick_mean_us`,
`geo_mean_us`, `gpu_mean_us`, `post_mean_us`, `pres_mean_us`, `peak_rss_kb`,
`mean_brightness`, plus the config echoed back.
