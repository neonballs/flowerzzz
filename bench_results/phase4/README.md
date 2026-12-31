# Phase 4 — presentation-path investigation

Date: 2026-12-31
Machine: Intel i7-12700KF, Arc A750 (DG2, Mesa 26.3.3), 16 GB DDR5, Arch `linux-zen`
Scene: NEON ARENA, 1920x1080, GPU path, AO + post, `--ring 0`

## Outcome

**The existing direct-blit path stays the default.** No alternative beat it repeatably.
`FZ_BLIT_STAGE=1` remains as an opt-in experiment.

## 1. Available presentation mechanisms

| Layer | Finding |
|---|---|
| SDL renderer | OpenGL on both `offscreen` and `x11` |
| Drivers present | opengl, opengles2, vulkan, gpu, software |
| GL context | `Mesa Intel(R) Arc(tm) A750 Graphics (DG2)`, GL 4.6 Compatibility |
| `SDL_GL_GetCurrentContext()` | non-NULL on the calling thread |
| `SDL_GL_BindTexture` | works, returns the texture's GL handle |
| OpenCL platform | Intel(R) OpenCL Graphics (discrete), NEO |
| `cl_khr_gl_sharing` | **advertised in the device extension string** |

## 2. Zero-copy presentation — NOT AVAILABLE

The extension is advertised but non-functional in this driver. Four standalone probes,
each against a real SDL GL context:

| Attempt | Result |
|---|---|
| `CL_GL_CONTEXT_KHR` + `CL_GLX_DISPLAY_KHR` (x11) | `clCreateContext` → **CL_INVALID_PROPERTY (-64)** |
| `CL_GL_CONTEXT_KHR` + `CL_EGL_DISPLAY_KHR` (offscreen) | `clCreateContext` → **CL_INVALID_PROPERTY (-64)** |
| `CL_GL_CONTEXT_KHR` alone | context creates (err 0), but `clCreateFromGLBuffer` → **CL_OUT_OF_RESOURCES (-5)** |
| no GL properties (control) | `clCreateFromGLBuffer` → CL_INVALID_CONTEXT (-34), as expected |

Interpretation: with a display handle the context creation is rejected outright; without
one the context is created but is not actually GL-aware, so no GL object can be shared.
Re-test this if a different OpenCL runtime ever ships working `cl_khr_gl_sharing`.

## 3. Staged transfer (the viable alternative)

Raw bandwidth, 8.29 MB (1920x1080 ARGB):

| Path | Time | Bandwidth |
|---|---:|---:|
| `clEnqueueReadBuffer` (current default) | 1579 us | 5.25 GB/s |
| `clEnqueueCopyBuffer` -> `CL_MEM_ALLOC_HOST_PTR` | 161 us | 51 GB/s |
| CPU memcpy from the persistent mapping | 333 us | 24.9 GB/s |
| **Copy + memcpy combined** | **425 us** | **19.5 GB/s** |

Also: GPU fill of a host-visible buffer is *faster* than of device memory
(214 us vs 315 us), and the mapping reads at 25 GB/s — the host-visible buffer lands in
pinned system RAM, not VRAM.

Implemented as `FZ_BLIT_STAGE=1` (off by default).

## 4. Correctness

Byte-exact. Instrumented comparison against a blocking `clEnqueueReadBuffer` of the same
source, on a populated frame:

```
VERIFY frame 0..7: 0 of 2073600 differ (nonzero 2073600)
```

Two bugs were found and fixed, both in the experimental path:

- **`clEnqueueCopyBuffer` takes `src_buffer` before `dst_buffer`.** They were reversed,
  so the copy wrote the zeroed staging buffer *into* the framebuffer — silently blanking
  the frame.
- **The persistent mapping is not coherent with a device->device copy.** The CPU kept
  reading the buffer's initial contents. An unmap/remap per frame is required.

## 5. Performance — the alternative does not win

300 frames / 60 warm:

| Config | mean | median | p95 | fps |
|---|---:|---:|---:|---:|
| offscreen, direct | 4.816 | 4.513 | 7.273 | 208 |
| offscreen, staged | 4.729 | 4.651 | 5.639 | 211 |
| x11 uncapped, direct | 4.375 | 4.292 | 5.101 | 229 |
| x11 uncapped, staged | 4.530 | 4.533 | 4.862 | 221 |

Confirmation, 500 frames / 100 warm, offscreen:

| Config | mean | median | p95 | render | tick |
|---|---:|---:|---:|---:|---:|
| direct | 4.380 | 4.351 | 4.894 | 3.630 | 0.750 |
| staged | 4.818 | 4.807 | 5.319 | 3.742 | 1.076 |

The staged path wins in one 300-frame run and loses in another; it loses clearly at 500
frames. The isolated 425 us-vs-1579 us transfer win does not survive the real frame loop.

## 6. Resource lifecycle

- `fz_blit_stage_free()` releases the staging `cl_mem` and clears state; called from
  `fz_gfx_end()`.
- Measured: exactly **1 allocation, 1 release** per process with `FZ_BLIT_STAGE=1`
  (`fz_stg_allocs` counter + `FZ_BLIT_STAGE_DEBUG=1`).
- With `FZ_BLIT_STAGE` unset: **zero allocations** (release path never entered).
- Disabled-path cost: **18.8 ns/frame** including the measurement `getenv`; the real
  path is a cached static int check, i.e. ~1 ns/frame out of a 4.4 ms frame.

## 7. Frame budget (direct path, 1920x1080)

| Component | Time |
|---|---:|
| geometry soup assembly | ~0.16 ms |
| GPU kernel + wait | ~0.5 ms |
| device-to-host transfer | ~1.2 ms |
| SDL unlock/render-copy | ~0.9 ms |
| tick | ~0.75 ms |
| remainder (driver overhead) | ~1.0 ms |

Both the transfer and the SDL upload are ~8 MB moves. Eliminating them needs either
GPU-side interop (unavailable) or a lower internal resolution (ruled out as default).

## 8. Data files

`bench_*.csv` — one value per line: `tag value`. `*_tick.csv` are the paired tick-time
series (bench_arena writes both). Tags: `f_off_s{0,1}` / `f_x11_s{0,1}` = 300-frame
comparison, `g_off_s{0,1}` = 500-frame confirmation, `final`, `postclean` = post-cleanup
sanity runs, `leak*` / `lk*` = lifecycle checks, `ovh*` = overhead measurement.

Re-run with:

```
SDL_VIDEODRIVER=offscreen fz bench_arena.fz --gfx --opt 3 --native --run -- \
    --path gpu --ao 1 --post 1 --ring 0 --frames 300 --warm 60 --tag TAG
```
