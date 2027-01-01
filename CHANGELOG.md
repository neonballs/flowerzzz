## 8.5.8

* **`eof()` and `read_all()`** - stdin was a one-way door: `read_line()` returns
  the empty string both at end of file and for a blank line, and there was no
  way to tell them apart or to get at the rest of the input in one go. So a
  filter like `cat file | fz_util -k rat` silently dropped every line after the
  first blank one.

  `bool eof()` is true once a read has actually hit the end of stdin.
  `string read_all()` returns everything left on stdin as one owned string.
  Together with `read_line()` the loop is:

      while (true) {
          exists string line = read_line();
          if (line == "" && eof()) { free(line); break; }
          ...
      }

  Test the two together, not `eof()` alone: `eof()` is false on a blank line in
  the middle of a file, and true on a last line with no trailing newline, which
  is real data.

## 8.5.7

* **`fz -j N`** - compile the generated program as N translation units at once.
  gcc spends ~90% of a build in opt/codegen with no single dominant pass, so
  the only real speedup is more than one TU. A 13k-line program goes from
  3.9s to 2.0s with `-j 8`.

  Two things had to change for that to be correct:

  * the generated procedures lose `static` and get prototypes, so they can
    live in different files;
  * the runtime header's file-scope static *state* (223 objects: the alloc
    registry, the triangle-soup buffer, the work queue, the rng) is emitted
    twice - once with `static` dropped, for the one TU that owns the
    definitions, and once with `extern`, for everything else. Left alone each
    TU gets its own allocator buckets and the program segfaults.

  Default is 0 (one unit), which is byte-for-byte the old behaviour.
  `--asan` and `--tcc` ignore `-j`.

  gcc's diagnostics stay captured on a clean build, as in the single-unit
  path - otherwise a header warning would be repeated once per part.

## 8.5.6

* **`World.draw_mesh_rot(mesh, x, y, z, scale, rx, ry, rz)`.** `draw_mesh` only
  spins about Y; this one takes all three Euler angles, applied in the same
  order a prop's `rx`/`ry`/`rz` use (Rz * Ry * Rx). For tumbling coins, spinning
  debris, a leaning sign.
* **`gpu_soup_mesh_rot(verts, tris, colors, x, y, z, rx, ry, rz, scale, r, g, b)`**
  in the runtime, so the GPU path gets full rotation too instead of silently
  dropping pitch and roll. The mesh cache is keyed on all three angles now
  (it was keyed on `yaw` alone), and `gpu_soup_mesh` is a thin wrapper that
  passes `rx = rz = 0`.

## 8.5.5

* **GPU buffer leak fixed.** `fz_gt_buf` overwrote `b->m` when a cached buffer
  grew without releasing the old `cl_mem`, orphaning a driver object per growth
  step for the life of the process. `fz_gt_teardown` (atexit) now also drops
  the CL context, command queue, programs and kernels in the order the driver
  wants them.

## 8.5.4

* **AO curve and colour.** `ren.ao_curve` reshapes the occlusion falloff
  (1 linear, >1 tight dark core, <1 wide soft halo); `ren.ao_r/g/b` tints the
  occlusion instead of only darkening it.
* **Distance fog.** `ren.fog`, `fog_r/g/b`, `fog_density`, `fog_start` —
  exponential haze in world units, blended per pixel from `|ray| * z`. The sky
  becomes the fog colour, so the horizon has no seam.

## 8.5.3

* **GPU shadows actually draw.** The light matrix was uploaded from a dead
  stack array via a non-blocking enqueue, `shadow_bias` was a world-space
  constant compared against a normalised light frustum, and boxes with
  analytic shadows were also rasterised into the shadow map. All three fixed;
  boxes own box shadows, the map carries props only.

## 8.5.2

* **Box shadows are now exact, not sampled.** The GPU path traced them through
  a 1024² shadow map fitted to the visible soup, so a shadow edge was
  quantised to the texel grid (the zigzag) and the grid rescaled every time the
  camera turned (the flicker). Boxes are axis-aligned, so the light ray is now
  traced against the caster AABBs directly in the tile kernel: `fz_shadow_box()`
  returns 0/1 from a slab test, and a hit needs an entry distance above an
  epsilon, so a surface cannot shadow itself and no depth bias is involved.
  A shadow edge is a straight line at any angle, and the result is a pure
  function of geometry and light direction — there is no grid left to shimmer.

  - `gpu_shadow_box(x, y, z, w, h, d)` / `gpu_shadow_box_clear()` are the new
    builtins; `fz3d2.flush3d()` feeds every visible `shadow_cast` box to them
    when `w.shadows` is on.
  - With boxes carried analytically they leave the shadow soup, so the map is
    left to the props and still multiplies in. AO is a separate pass on the
    depth buffer and is unaffected.
  - The map path itself also stopped rescaling: `fz_gt_light_matrix_vis()` now
    fits u/v to the casters (the unculled set) instead of the visible soup, so
    the window holds still while the camera turns.

* **Test:** `tests/t_shadow_box.fz` — a box on a floor, the left shadow edge
  must advance by the same number of pixels every row across the straight
  segment, and the shadow pixel area must not jump when the camera nudges.

## 8.5.1

* **Fix: a module reached through two paths is now included once.** `use`
  deduplicated on the resolved absolute path, so the same library found twice
  under two different roots was spliced twice and its skeletons were defined
  twice — `error[FZ0002]: skeleton 'Vec3' is defined twice` when a project-local
  `fz3d.fz` sat beside a copy reached through `lib/`. `expand_uses()` now keys
  module identity on the file name (the first resolution still wins, so the
  documented "the including file's own directory always wins" shadowing rule is
  unchanged) and warns when two same-named files have different contents rather
  than silently dropping one. No API change; nothing was removed.

* **Test:** `tests/t_use_dup.fz` + `tests/dupmod/` — two byte-identical copies
  of a module with a skeleton, reached by different paths. Fails with FZ0002
  before the fix, prints `21\n42` after.

## 8.5.0

* **Skip the CPU depth-buffer clear on the GPU path.** `Renderer.clear()` filled
  `zbuf` — 2M floats, 8 MB at 1080p — every frame even when nothing read it. The
  OpenCL tile rasteriser has its own depth buffer and `fz_gfx_triq_flush()`
  returns early on an empty queue, so the fill was pure waste. New
  `Renderer.no_zbuf_clear`, set from `use_gpu` by `World.tick()`. CPU path,
  readback path and probe path still clear. ~800 us a frame, ~21% of frame time
  at 1080p, verified byte-identical output.

* **Textured scan-convert: wrap without `floor()`.** Profiled the loop:
  `floor` 20%, reciprocal 15%, colour scaling 4%. When `wrap == 0`, the texture
  is power-of-two in both axes and the triangle's UVs are all non-negative,
  `u -= floor(u); tx = (int)(u*tw)` is exactly `(int)(u*tw) & (tw-1)`. Every
  other case keeps the original path. 2M brute-forced samples, 0 mismatches.
  ~8% on a textured 5000-triangle wall.

* **CPU AO kernel hoist.** Clamp the tap window once per pixel and walk rows
  with a hoisted pointer instead of recomputing `y * res` per tap.

* **Docs:** the Phase 5 note claiming "no cross-frame geometry cache" was wrong
  and is corrected — `gpu_soup_mesh()` keeps a persistent transformed-mesh
  cache; what is rebuilt every frame is the triangle soup.

* **Build note:** the compiler overwrites a local `fz_runtime.h` from the
  canonical copy, so `runtime/fz_runtime.h` edits need `make install` before
  they are measured.

## 8.0.0

* **FXAA anti-aliasing as a post effect.** `gfx_aa(amount)` — 0 off (the
  default), 0.5 subtle, 1.0 full. One global strength knob, read by both post
  paths: the `fz_aa_pass` OpenCL kernel on the GPU (`src -> scratch -> src`, so
  no pixel reads a neighbour that is still being written) and the banded CPU
  fallback in `gfx_post_fb`. It runs after the grade/bloom/vignette composite
  and before the HUD, so geometry and particle sprites are smoothed and text
  stays crisp.
* **Cost: nothing measurable.** 15-second runs of the arena at 1920x1080 give
  737 frames with AA off and 737 with AA on. The CPU fallback on real scene
  geometry (not noise) is ~1.2 ms a frame at 1080p; the 12 ms figure from the
  synthetic all-edges test is 100% edge coverage and not reachable in a scene.

## 7.8.9

* **Post FX: FXAA anti-aliasing.** The runtime work for `gfx_aa` above.

## 7.8.8

* **Tear watch is now opt-in.** `fz_tw_sample()` returns immediately unless
  `FZ_TEARWATCH` is set (`fz_tw_on` is probed once from `getenv`). The
  detector's heuristic - a tile that had strips last frame and none this frame,
  with <0.7 deg of yaw/pitch change - fires on ordinary fast camera motion
  with no bug behind it, and each false positive froze the game. The binning
  bug it was built for is fixed, so it now costs a bin snapshot every frame and
  buys nothing. `FZ_TEARWATCH=1 ./play.sh` restores the whole harness: ring,
  `/dev/shm/fzring/event_N/` bundle, freeze-on-hit.

* **Band cursor and completion counter are indexed by generation.**
  `fz_band_next` / `fz_band_fin` were single globals shared by every
  generation of a `fz_band_run()`. A worker descheduled across the barrier
  could wake, grab band 0 of the *new* generation and run the *old* `fn` on it
  - `bin_count` running during `bin_fill`, or a stale merge reading
  half-written counts. That is what dropped ~35% of the tile entries in the
  captured tear. Both are now `[FZ_BAND_GENS]` arrays indexed by
  `gen % FZ_BAND_GENS`, and a worker re-checks `fz_band_gen` before each band
  and drops the queue if it has moved on.

* **Reject a false positive without losing the run.** `tear_skip()` (builtin
  `fz_tear_skip()`) clears the freeze, disarms until the camera actually moves
  again, and renames the bundle to `reject_N` so it is not mistaken for a
  catch. `tear_show()` (`fz_tw_img_show()`) paints the captured frame as a
  still.

## 7.8.6

* **GPU render path: profile first, then five real fixes.** Measured on NEON
  ARENA (1080p, 129k triangles, Arc A750, `FZ_VSYNC=0`, SDL offscreen), the
  frame went from **12.5 ms median to 5.3 ms median** with lighting off, and
  from 10.4 ms to 9.3 ms with 2048 shadows. Median/p95 per stage, not just
  totals - the numbers below are all `gfx_us()` brackets around real work.

  New measurement hooks (all opt-in, zero cost when off):
  `FZ_GPU_PROF=1` creates the OpenCL queue with `CL_QUEUE_PROFILING_ENABLE`
  and keeps an event per enqueue; `gpu_prof_us(name)` / `gpu_prof_cnt(name)`
  report device time. `FZ_GPU_INFO=1` prints the selected OpenCL device.
  `gpu_finish()` blocks on the queue, and `gt_prof(i)` returns the host-clock
  split of the last `gpu_frame_soup()`: 0 project+bin, 1 upload, 2 launch,
  3 triangles in, 4 strips, 5 list entries, 6 binning, 7 band run, 8/9 mesh
  cache hits/misses, 10 shadow pass, 11 shadow projection.
  `gfx_rt_hash()` is an FNV checksum of the SDL render target, for verifying
  a presentation-path change pixel for pixel.

  **The dominant cost was not the GPU.** `fz_gt_project()` was 3.9 ms of a
  12.5 ms frame, single-threaded, on a 20-thread CPU. The kernel was ~1.2 ms.

* **Projection and tile binning now run on the band pool.** `fz_gt_project()`
  splits the triangle list into bands, each worker projects into its own
  scratch strip list, and the lists are merged in band order so the strip
  order - and therefore the depth tie-break - is unchanged. Binning is a
  per-band count followed by a deterministic merge. Projection: 3.9 ms ->
  ~1.3 ms. A chunk-interleaved variant that skipped the merge was tried and
  reverted: it scrambled the strip order and cost ~4x in the kernel because
  the tile lists stopped walking the strip array coherently.
* **The band pool's completion wait was a mutex + condvar per frame.** It is
  now an atomic counter with a short spin (`fz_band_fin`), which is what makes
  the 4-pass-per-frame projection split pay off at all.
* **Kernel coverage is barycentric plane coefficients.** `FzStri` stores
  `a/b/c` per edge plus `p = iw/|area|`, computed once on the CPU, so the
  kernel's inside test is three plane evaluations and its depth is a dot
  product. It replaces two divisions and ~20 flops per test. Struct stays
  16-byte aligned. The rendered frame is unchanged.
* **Static meshes are cached in world space** (`fz_mc`, 1024 entries, keyed on
  the mesh pointers + a content signature + the full transform + tint, LRU
  eviction). A hit is a `memcpy` plus the same frustum cull; a moving prop
  misses and rebuilds its own entry, so dynamic geometry is still correct.
  Soup build: 1.5 ms -> 0.69 ms, 49404 hits vs 456 misses over 120 frames.
* **The GPU framebuffer goes straight into the SDL texture.** `metal_read_into`
  -> `fb[]` -> `SDL_UpdateTexture` was two full-frame copies; `gfx_blit_metal`
  now locks the texture and does one blocking `clEnqueueReadBuffer` into its
  pixels. `gfx_blit()` also drops its `(c == 0) ? 0 : c` pre-pass, which was
  an identity copy. `World.direct_blit` (opt-in, default off) skips the `fb[]`
  copy entirely; `verif.fz` confirms the render target is pixel-identical to
  the old path (same `gfx_rt_hash`). The CPU path is untouched.
* **`FZ_TILE` 32 -> 16** for the main pass (the kernel is per-tile work, the
  binning is the cost: 16 wins at 1080p, 8 loses). The shadow pass bins at a
  coarser `FZ_TILE_SH` 32: shadow projection 2.8 ms -> 2.0 ms.
* **Kernels are cached.** `fz_gt_render()` was calling `clCreateKernel` for
  every pass on every frame and leaking them; it now uses the cached
  `FzClProg.kern`.
* **OpenCL device selection prefers a real GPU.** Two passes - `GPU` first,
  then `ALL` - so a machine with a CPU OpenCL device no longer silently lands
  on it. A CPU device is still a valid fallback.
* `fz_runtime.h` now builds without `--gfx` again: the band pool and
  `fz_us_now` were inside the `FZ_GFX` block and the new GPU code refers to
  them, so a non-gfx build gets single-threaded stand-ins.

## 7.8.5

* **The CPU renderer only used 10 of 20 cores.** The band pool was fine - the
  two rasteriser passes went through it - but everything around them was
  serial: geometry emission (`render_mesh` / `clip_and_draw_tri` /
  `shade_rgb`, fz-level, ~6 ms), the shadow-caster soup build (~4.6 ms) and
  the blit. Measured on the arena at 1080p, `threads = 16`: 28.6 ms/frame at
  9.98 threads busy.
* Geometry emission is now C. `gfx_paint_cam` / `gfx_paint_light` /
  `gfx_paint_shadow` push the frame's camera, light and shadow state into the
  runtime once; `gfx_paint_add` queues one entity (a 3x4 model-view matrix
  plus its vertex/tri/colour arrays); `gfx_paint_run` fans the queue out over
  the band pool. `Renderer.paint_setup / paint_add / paint_run` and
  `Entity3D.queue_view / queue` are the fz side. The maths is a
  line-for-line port of the fz path - the rendered frame is **byte-identical**
  to the old one (PPM diff over a shadowed scene, 691215 bytes).
* The shadow soup build gets the same treatment: `gfx_shadow_add` now queues a
  job instead of transforming the mesh inline, and `gfx_shadow_flush` runs the
  build as a band pass before the raster pass. fz is unchanged.
* The triangle queue and the shadow soup are now **per worker thread**
  (`FZ_TQ_SLOTS`, one `_Thread_local` slot index per pool thread, claimed
  once on first use). Each worker appends to its own array; the band passes
  walk every slot. No lock, no merge copy. Slot 0 is the main thread, so a
  serial caller still works.
* `gfx_blit`'s int -> Uint32 row conversion is a band pass too (1.67 -> 1.35 ms;
  the rest is `SDL_UpdateTexture`).
* New `gfx_us()` builtin - a microsecond clock. `gfx_now()` is 1 ms and is
  useless for timing one phase of a frame.
* Result, same scene: **28.6 -> 24.1 ms/frame, 9.98 -> 12.1 threads busy.**

## 7.8.4

* **Shadows vanished when their caster left the camera frustum, and the whole
  scene's lighting shifted as you turned.** The GPU shadow map was built from
  the same triangle soup the camera renders, so culled geometry stopped casting
  and the light matrix - which is fitted to the soup - was refitted to whatever
  happened to be on screen. Look down and the fit collapsed onto the floor.
* Shadow casters now go into their own soup: `gpu_soup_shadow(1)` switches the
  `gpu_soup_box` / `gpu_soup_mesh` pushes to an unculled caster list, and the
  light matrix and shadow pass are fitted to that list instead. `fz3d2` pushes
  every visible `shadow_cast` box and prop there before the camera-culled render
  pass. The map is now fitted to casters only, which is also tighter than the
  old fit over receivers.
* New test `tests/t_fz3d2_cullshadow.fz`: a pillar off-screen casts a shadow into
  view; the shadow must survive culling the pillar.

## 7.8.3

* **`shadow_soft` did nothing on the GPU path, and its modes meant different
  things on the two paths.** The OpenCL `fz_shadow()` hardcoded a 3x3 PCF box -
  9 texel compares averaged - so every GPU shadow edge came out as a checkerboard
  lattice instead of a line. The CPU `shadow_at()` treated `shadow_soft` as a
  plain radius (`1` = 3x3, `2` = 5x5, `3` = 7x7) while the README claimed `1` was
  a 4-tap bilinear.
* `fz_shadow()` now takes a `soft` mode and both paths agree: **0 = one texel
  (hard), 1 = 2x2 bilinear (4 taps), 2 = 3x3 box, 3 = 5x5 box.** `fz_gpu_shadow()`
  takes it as a fifth argument; `gpu_shadow()` in flowerzzz accepts 4 or 5 args
  (defaults to 2, so existing callers are unchanged). `fz3d2` passes
  `w.ren.shadow_soft` through.
* `fz3d2`'s `World` now defaults `shadow_soft` to `0`. Hard is one depth compare
  instead of nine and is the straight, sharp edge; `1` if you want it
  anti-aliased as well.
* README: the `shadow_soft` row and the soft-shadow paragraph corrected, plus a
  note that a zigzagged edge means a box filter.

## 7.8.2

* **A `metal` or `bytes` field in a skeleton leaked when the skeleton was freed.**
  The generated `<Skel>_free()` tested a hand-written list of owned field types
  (`string`, `array`, `class`, `map`) instead of the compiler's own
  `is_owned()`, so it skipped `metal` and `bytes` and the field's `fz_metal_free`
  / `fz_bytes_free` was never emitted. `free(w)` on a `World` therefore released
  the world and left every `GpuMesh.mx/my_v/mz` and the GPU framebuffer metal
  alive - 10 leaked metals in `t_fz3d2_mesh`. Now generated from `is_owned()`.
  `fz_metal_free` is already idempotent, so an explicit `free(mesh.mx)` before
  `free(world)` stays safe.

## 7.8.1

* **`fz_shadow()` in the tile kernel returned `int`.** It accumulated a 0..1
  PCF fraction and then truncated it, so every GPU shadow was a hard 0/1 edge
  and the 9 taps were computed and thrown away. Now `float` - same cost, real
  soft edge.
* **`lib/fz3d2.fz`: frustum culling, on by default.** `w.cull` (bool, true) and
  `w.cull_dist` (float, 0 = off) drop any box or prop whose world AABB is
  wholly outside the view frustum *before* it is tessellated, so it never
  enters the soup or a tile list. `w.cull_skipped` counts what went last frame.
  Mesh bounding radii are cached once in `push_model`. Costs ~0.1 ms; in a
  closed room it only drops ~11% of objects, in an open scene it bites.
* **`post_fx` runs on the GPU in the GPU path.** `w.post_on` / `post_vig` /
  `post_contrast` / `post_sat` / `post_bloom` now post-process the metal in
  place, before the single readback, instead of reading back, spending 3.7 ms
  on the CPU and uploading again. `w.ren.post_fx()` is still there for the CPU
  path. Note: `fb_flush()` blanks `ren.fb`, so calling `ren.post_fx()` *after*
  `flush3d()` has always been a no-op on a black buffer - use `w.post_on`.
* **`fz_post_pass` now matches the CPU chain.** Bloom is a bilinear quarter-res
  bright pass over 4x4 boxes (was 9 hard-thresholded taps at stride 16), and
  the order is bloom -> vignette -> contrast -> saturate, same as
  `gfx_post_fb`. The two paths now look the same.

## 7.8.0

* **`lib/fz3d2.fz`: a `World` now renders on the GPU by itself.** `use_gpu`
  defaults to on whenever OpenCL is available and falls back to the CPU
  rasteriser silently when it is not. `flush3d()` builds the triangle soup on
  the C side, renders it with the tile rasteriser, reads the frame back into
  `ren.fb` and then runs the normal tail, so `probe_rgb`, `post_fx`, particles
  and the 2D HUD keep working untouched.
* **No ceilings left in the GPU path.** The strip list, the tile bin and the
  tile counts are heap arrays that grow on demand (`fz_gt_reserve`), the tile
  size is 32x32, and the partial-tile edge is `ceil(w/32)*ceil(h/32)` instead
  of the old `(w/16)*(h/16)` - a 1080p frame used to lose its bottom 8 rows.
  Scene size is now limited by memory, not by `FZ_GT_MAXTRI`/`MAXENT`.
* **`gpu_soup_*`: the soup is built in C, not in fz.** `gpu_soup_box`,
  `gpu_soup_box_yaw`, `gpu_soup_mesh`, `gpu_soup_cam`, `gpu_soup_clear`,
  `gpu_soup_count` and `gpu_frame_soup` transform, frustum-cull and append
  without a single fz-level allocation - ~80k triangles per frame is now
  cheap to rebuild.
* **`gpu_shadow(on, res, strength, bias)`** - a real shadow map. The soup is
  projected from the light into an ortho depth buffer and sampled with a 3x3
  PCF in the raster kernel.
* **`gpu_ao(on, strength, radius)`** - screen-space ambient occlusion over the
  depth buffer the raster pass writes, no readback.
* **`gpu_post(fb, w, h, vig, contrast, sat, bloom)`** - the `post_fx` chain as
  a kernel, so a GPU frame keeps its vignette and bloom.
* **`metal_read_into(m, dst)`** - `thaw_int()` without the allocation, for
  per-frame readback into an `int[]` you already own.
* **`gpu_available()`** - whether the device came up.
* **`cpu_shadow` now defaults to off when `use_gpu` is on.** The GPU path builds
  its own shadow map, so the CPU one was pure overhead - ~14.6 ms/frame on the
  arena at 2048px. Set `w.cpu_shadow = true` if you call `shadow_at()`/`ao_at()`.
* **Measured on NEON ARENA (1920x1080, 400 frames, software SDL, offscreen):**
  CPU path 52.9 ms/frame (18.9 fps) -> GPU path 31.4 ms/frame (31.9 fps).
  1.69x faster, 40.7% of frame time gone, 21.5 ms/frame saved.
* Tests: `tests/t_fz3d2_gpu.fz` (GPU path end to end: sky, floor, box, shadow
  darkening, AO, CPU fallback) and `tests/t_gpu_soup.fz` (soup, shadow, AO and
  post with no window at all).

## 7.7.0

* **`lib/fz3dgpu.fz`: the GPU renderer is now a tile rasteriser, not a ray
  caster.** Every triangle in the soup is projected to screen space, clipped
  against the near plane and flat-shaded on the CPU, then binned into 16x16
  pixel tiles. One work-item per pixel tests only the triangles overlapping
  its own tile with 2D edge functions and a 1/z depth test, so cost per pixel
  is bounded by local triangle density instead of scene size. 960x540 at
  ~1.6 ms/frame, flat from a few hundred triangles to a few thousand.
* **`gpu_frame(fb, soup, ntris, w, h, cam)`** - new compiler builtin. Runs the
  tile rasteriser straight into the int[] metal the window blit reads: no
  readback, one kernel launch per frame. `cam[]` is 24 floats, documented next
  to `fz_gpu_frame` in `runtime/fz_runtime.h`.
* **`GpuView.render()` takes the fast path.** It fills `GpuView.cam` and calls
  `gpu_frame`. `sync()` / `tris_m` are still there for callers that want the
  uploaded soup metal.
* Near-plane clipping means a floor quad straddling the camera no longer
  vanishes because one of its vertices is behind it.
* Fix `examples/gpu3d_demo.fz` double free: `GpuView` owns its `TriSoup`.

## 7.6.0

* **`lib/gfx.fz`: the 5x5 bitfont gains lowercase.** ASCII 97..122 were 32 zeroed
  rows, so every lowercase letter rendered blank. The masks are now filled in
  (`0x1e4a5c0` .. `0x0003640`) and `text()` covers 32..126 in both cases.
* **`lib/fzgoodui.fz` is a full widget kit.** New: `ui_card`, `ui_tabs`,
  `ui_radio`, `ui_stepper`, `ui_dropdown`, `ui_meter`, `ui_progress`,
  `ui_spinner`, `ui_toast`, `ui_separator_label`, `ui_key_hint`.
* **10 themes and 7 styles.** `ui_set_theme(0..9)` (Obsidian, Midnight, Aurora,
  Ember, Forest, Rose, Slate, Light, Violet, Ocean) recolours every `UI_*`
  global; `ui_set_style(0..6)` (Glass, Flat, Brutalist, Retro, Neon, Minimal,
  Pill) changes radius, shadow and border weight. `ui_next_theme`,
  `ui_theme_picker`, `ui_style_name`.
* **Font modes without SDL_ttf.** `ui_set_font(0..5)`: original 5x5, bold,
  outline, shadow, `ui_load_font(path)` (95 5x5 masks) and
  `ui_load_sans(path)` (antialiased 12x18, 1805 row masks), plus
  `ui_font_spacing(px)` tracking.
* README: `lib/fzgoodui.fz` documented.

## 7.5.1

* **a burst of tasks no longer costs a lock and a wake-up each.** `horseback`
  took `fz_q_lock` and called `pthread_cond_signal` on every submit. With the
  pool asleep between one-task arrivals that is a futex wake (~1 us) per task:
  in the k4 benchmark, 204 ms of the 245 ms a 200,000-task burst spent
  submitting. Jobs now go into a thread-local buffer (`FZ_SUBMIT_BATCH`, 256)
  and are pushed under one lock per batch — 781 lock acquisitions instead of
  200,000. `wait`, `done`, `wait_any`, `fz_pool_help`, `fz_pool_drain` and
  `fz_pool_shutdown` flush the buffer before they look at the queue, so a task
  is never lost; a short batch (the 8-way splits in k1..k5) broadcasts so all
  the workers wake, a full batch signals once.
* **workers take a batch of jobs per lock, but only when the queue is deep.**
  `fz_pool_take_batch` pops up to 64 jobs in one lock while `fz_q_n > 4 *
  fz_pool_n` and exactly one job otherwise — without that guard a single
  worker swallowed the whole queue and k5 went from 0.117 s to 0.744 s.
* **`FzTaskH` handles are cached per thread** (`FZ_TASKH_CACHE`, 1024) instead
  of malloc/free per task.
* k4: 0.239 s -> 0.024 s (11x C, 36x faster than the same-shape C program).
* **`tests/t_task_burst.fz` is the regression test**: 50,000 horseback tasks
  into a task[], then an 8-way split, then one task left to the shutdown drain.
  It fails if a flush is missed (a task is never run) or if the handles leak.
  `tests/perf_burst.sh` is the timing guard for the same file (50k tasks in
  under 30 ms; measured 15 ms now, ~60 ms before the batching).

## 7.5.0

* **the task runtime is rewritten: 200k tasks in 0.2 s instead of hanging.**
  A task struct is now one bump off a size-class slab, preceded by a header
  holding its class and drop function, so `fz_task_free(t)` is O(1). The old
  live-handle registry was a singly-linked list walked on every
  `fz_task_unlink()`, which made an array of 200,000 `horseback` jobs
  quadratic — the k4 benchmark that "stalled" was this bug, not the language.
  `fz_task_unlink()` remains for the exit drain.
* **no per-task mutex, condvar or futex.** The done flag is a plain `int`
  published with a release store (`fz_task_finish`) and read with an acquire
  load (`fz_task_flag`). `wait` spins on it, runs the job itself when the job
  is still queued, and only yields the core when a worker genuinely holds it.
  Workers spin `FZ_SPIN_ITERS` (3000) pauses before sleeping and stay off the
  queue while a waiter is helping with a short one. Nested `horseback` + `wait`
  still makes progress on a one-thread pool. `fz_pool_wait_done` is kept so
  binaries from the previous codegen still link.
* **`gfx_key_pressed(code)` — test a key without consuming it.** Every keydown
  of a frame is drained once into a 16-entry queue (`fz_gfx_keyq_fill`), so
  `gfx_key()` no longer swallows the rest of the frame's keys and a `tick()`
  checking escape cannot kill `pressed()` for everything after it.
  `gfx_key_pressed` is a non-consuming 1/0 test, so several keys can be asked
  about in one frame. `fz3d2`'s `pressed(name)` is now a wrapper over it and
  its documentation says so.
* **`fzui`: `ui_shutdown()`** frees the tooltip string the library owns. Call
  it once at exit.
* **mouse clicks that land between frames no longer vanish.** A press is
  remembered for the frame it arrived in, because `SDL_GetMouseState` is only
  a snapshot.
* **new examples:** `examples/balls_demo.fz` (20 `Entity3D` boxes, no solver,
  `push_out_of` twice per pair) and `examples/collision_demo.fz` (first-person
  body with gravity, jump and per-axis sliding against boxes and props).
* `index.json` regenerated: `gfx_key_pressed`, `ui_shutdown`, and the corrected
  `pressed()` description.

## 7.0.2

* **`fz3d`: shadows and AO are separate switches again.** Turning AO on no longer
  turned shadows on. `gfx_lit_begin` now takes the strength and the softness as
  arguments (`gfx_lit_begin(map, res, bias, strength, soft)`), so a disabled
  shadow pass keeps the map alive for AO while shading with strength `0.0`.
  The shadow map is fitted to the casters' bounds instead of a fixed box.
* **`fz3d`: hard shadows are per-pixel.** `shadow_soft = 0` skips the
  half-resolution light grid and evaluates the map in the same pass as the
  shading, so a hard edge is one pixel wide instead of a 2×2 block, and the
  triangles are not rasterised twice. `shadow_offset` now defaults to `0.0`
  (the slope bias already fixes acne) and `shadow_bias` to `0.012`.
* **rasteriser: the thread pool is actually used.** The `bands = 1` gate fired
  below 64 queued triangles, so a 1920×1080 floor (two triangles, two million
  pixels) ran on one core. The gate is now 2, and `FZ_BAND_MAX` is 64 so a
  20-thread machine can use all of it. The `gfx_post_fb` composite is banded
  too: 7 ms → 1 ms at 960×540. `FZ_VSYNC=0` drops `PRESENTVSYNC`.
* **`fz3d2`: `frame_ms` defaults to `0`.** It was a 16 ms `SDL_Delay` on top of
  vsync, which capped a frame at ~35 fps whatever the render cost.
  `w.post_on` / `post_vig` / `post_contrast` / `post_sat` / `post_bloom` run the
  `gfx_post_fb` chain inside `show()`, before `fb_flush()`.
* **`fz3d`: barycentric stepping fixed** in the flat and textured rasterisers
  (`d0x`/`d1x` and `d0y`/`d1y` were swapped per-pixel against per-row), which
  was corrupting depth interpolation and the AO term.
* **man pages: 13 gfx builtins documented** — `gfx_triq_*`, `gfx_shadow_*`,
  `gfx_lit_*`, `gfx_post_fb`, `gfx_tri_tex`. `fz search --audit` is clean again.

## 7.0.1

* **fix: a loop that never calls `gfx_key()` was completely dead.** `SDL_PumpEvents`
  appeared nowhere in the runtime - `fz_gfx_present` only called
  `SDL_RenderPresent` and `fz_gfx_delay` is a bare `SDL_Delay`, so the event
  queue was never drained. That froze `SDL_GetKeyboardState` (every
  `gfx_key_down` / `key_held` false) and left `SDL_QUIT` unseen, so the window
  could not even be closed with its own X button. A `while (!should_quit()) {
  ... gfx_present(); gfx_delay(16); }` loop therefore ran forever and ignored
  every input. `fz_gfx_present` now calls `SDL_PumpEvents()` and peeks for
  `SDL_QUIT` with `SDL_PeepEvents(..., SDL_PEEKEVENT, ...)`, so key state is
  fresh and the close button works while the event stays queued for `gfx_key()`.
  `fz3d2` was unaffected (its `tick()` calls `gfx_key()` via `pressed()`), which
  is why only hand-written `fz3d` loops hit this.

## 7.0.0

* `lib/fz3d2.fz`: a friendly layer over `fz3d`. One `World` owns the window, the
  renderer, the camera, the player, the colliders and the clock, so a 3D scene is
  a handful of verbs and a single loop:

  ```fz
  use "lib/fz3d2.fz";
  exists World w = new World(960, 600, "world");
  w.add_floor(40.0, 70, 74, 86);
  w.add_box(0.0, 0.5, 2.0, 1.0, 1.0, 1.0, 200, 90, 90);
  while (w.tick()) { w.show(); }
  w.close();
  free(w);
  ```

  WASD walks, arrows and mouse look, space jumps, escape quits - gravity, ground
  collision, wall sliding and jumping are wired with no code. `tick()` returns a
  real `bool` (no int-as-truthiness), applies input and physics and clears the
  screen; `show()` draws every added box, presents and sleeps.
* The traps that made hand-written `fz3d` code fail are gone from the API: no
  `mat4_mul`, no `update_view()`, no per-frame `free()` of matrices, no SDL
  keycodes (`w.held("w")`, `w.pressed("space")`), no two objects per thing
  (`add_box` is visible AND solid), and `use "fz3d2.fz"` pulls in `gfx.fz` and
  `fz3d.fz` itself so "there is no skeleton called 'Canvas'" cannot happen.
* A box is plain numbers (`w.boxes[id].x/y/z/w/h/d/r/g/b/visible/solid`) and
  `tick()` copies them onto a parallel collider array, so moving a box by writing
  its fields moves the collider too - the picture and the physics cannot drift.
  `solid = false` parks the collider at `y = -100000`, so indices never shift.
  Sizes are full sizes everywhere; the half-extent conversion happens inside.
* Nothing in the API returns a `Mesh`, a `Mat4` or a `Vec3`, so there is nothing
  to free. `draw_box` / `draw_box_yaw` draw one box for one frame and allocate
  nothing; the cube mesh per colour is built once and cached by packed rgb.
* `examples/world.fz` (a walkable room with a moving box) and `tests/t_fz3d2.fz`
  (headless, registered as `checkgfx t_fz3d2` in `run_tests.sh`).
* README: the 3D chapter now opens with `fz3d2`; the old `--gfx` / `Canvas` /
  `fz3d` material moved down a section and is unchanged in content.

## 6.14.0

* `lib/fz3d.fz`: textures. A `Texture` is a flat `int[]` of packed `0xRRGGBB`
  texels with a wrap mode (repeat or clamp), so one can be built, sampled and
  tested with no window open. `mesh.box_uv(scale)` writes per-triangle UVs in
  object space, and `ren.render_mesh_tex(mesh, model_view, tex)` rasterizes
  perspective-correctly - `1/z`, `u/z` and `v/z` are linear in screen space,
  so `u` and `v` come back as `(u/z) / (1/z)`. Linear interpolation bows
  visibly across a receding floor; this does not.
* Procedural generators (`tex_checker`, `tex_stripes`, `tex_bricks`,
  `tex_noise`, `tex_gradient`, `tex_grid`) plus `load_ppm`/`save_ppm`, all
  deterministic from a seed.
* New builtin `gfx_blit(int[] px, int w, int h)` and the `Renderer` framebuffer
  behind it. The textured rasterizer used to call `gfx_pixel` once per covered
  pixel - one `SDL_RenderDrawPoint` per texel, 64000 of them for a 320x200
  floor. It now rasterizes into an `int[]` and blits the finished image once,
  which is where most of the speedup came from.
* `draw_tex_2d` steps the barycentric weights across the scanline instead of
  rebuilding two cross products per pixel, and divides by `iz` once rather than
  twice.
* `examples/texdemo.fz`: a spinning textured cube on a textured floor.
* `forge` kernels may take **scalar** arguments (a number passed as a kernel
  argument, the same for every element) and may end with the **element index**
  `i` - the position the kernel is running at, as an `int`. That is what lets
  a kernel look at its neighbours instead of only its own element.
* New builtins `clamp_idx(i, n)` and `wrap_idx(i, n)`: hold an index inside
  `0 .. n-1` (edge stencils) or fold it round (toroidal grids). Both work in
  a kernel and on the host.
* Fixed a hash in `tex_bricks` that used `^` where it meant XOR. In flowerzzz
  `^` is integer exponentiation, so `(row * 73856093) ^ (x/bw * 19349663)` was
  evaluating a 19-million-iteration power loop per texel and the generator
  never returned. Bitwise xor is `^^`.

## 6.13.4

* gfx post-processing is fast enough to actually use. `gfx_post_bloom` was 90%
  of a frame at 1280x720 (~30 ms): it blurred the bright pass at full
  resolution, three boxes x (horizontal + transpose + horizontal + transpose).
  It now builds the bright pass at 1/4 size, blurs there, and upsamples
  bilinearly (separable, 8.8 fixed point) - 26 ms -> 6 ms, same look.
* `fz_post_box` runs its vertical pass as a horizontal pass over a 16x16
  blocked transpose instead of walking columns at a w*4 stride, and divides by
  the box width with a 16.16 reciprocal instead of three integer divides per
  pixel.
* `gfx_post_vignette` drops a `sqrtf` per pixel: the falloff is already a
  function of d*d.
* `lib/fz3d.fz`: 24 `forall i in range(0, n)` loops became C-style `for` -
  `range()` allocates an array, and several of these are inside the per-
  triangle rasteriser and the per-vertex transform loops.

## 6.13.3

* New standard library: `lib/fz3d.fz`, a 3D engine in one file.  Vectors and
  matrices, a software rasterizer with a z-buffer and near-plane clipping, a
  camera/entity layer with AABB collision, a 5x7 bitmap HUD, an optional
  OpenCL vertex path, and a Wavefront `.obj` / ASCII `.stl` reader.  Built
  with `--gfx`, like `gfx.fz`, and it needs nothing else.
* The `.obj` reader (`load_model`) keeps groups and `usemtl`/`mtllib` `Kd`
  colours, fan-triangulates n-gons, and handles the negative index form.
  `load_obj` is the flat-colour path; `Model.fit` centres and scales a mesh.
* `man/fzlib.7` gains an `fz3d` section; `index.json` regenerated (137 new
  entries).

## 6.13.2

* Fix: leaving a `forall` early leaked the iterator array.  `return`, `break`
  and `continue` all jumped past the `free()` the loop emits after its body,
  so `forall i in range(0, n) { if (...) { return i; } }` - a very ordinary
  shape - reported one leaked `int[]` per call.  The codegen now keeps a stack
  of owned loop iterators and releases the right ones on each of the three
  exits (`return` frees all of them, `break` frees the loop it leaves and
  anything inside, `continue` frees only loops strictly inside the one it
  continues).
* `tests/t_forall_early.fz`: return, break, continue, nested return, and a
  plain loop that still has to free normally.

## 6.13.1

* Fix: the unused-variable pass never looked inside an `else` branch.  It
  asked the If node for a key named `other`; the parser writes `else`, so
  every else body was invisible to the analysis.  Two symptoms, both wrong:
  a parameter read only in the else arm was reported as "never read" (and the
  warning was a lie, not a style note), and a genuinely dead local declared
  inside an else body was never reported at all.
* `tests/run_diag.sh`: `diag_else_branch_uses` (no false warning) and
  `diag_else_branch_dead` (the real one still fires).

## 6.13.0

* `STDLIB`: native trigonometry and logarithms.  Angles are radians, floats in
  and floats out, and an `int` argument widens to a float for free.
  - `sin(x)`, `cos(x)`, `tan(x)` - the three basics.
  - `asin(x)`, `acos(x)`, `atan(x)`, `atan2(y, x)` - the inverses; `asin` and
    `acos` abort outside [-1, 1] rather than handing back a NaN.
  - `sinh(x)`, `cosh(x)`, `tanh(x)` - hyperbolic.
  - `exp(x)`, `log(x)`, `log2(x)`, `log10(x)` - the logs abort on x <= 0, the
    way `sqrt` aborts on a negative.
  - `hypot(a, b)` - sqrt(a*a + b*b) without the intermediate overflow.
  - `pi()` returns the constant (a procedure, not a literal, so it needs no
    magic number in source); `deg(r)` and `rad(d)` convert between units.
* Runtime: `fz_sin`, `fz_cos`, `fz_tan`, `fz_asin`, `fz_acos`, `fz_atan`,
  `fz_atan2`, `fz_sinh`, `fz_cosh`, `fz_tanh`, `fz_hypot`, `fz_exp`, `fz_log`,
  `fz_log2`, `fz_log10`, `fz_pi`, `fz_deg`, `fz_rad` in `runtime/fz_runtime.h`.
* Tests: `t_trig` (values + the sin^2 + cos^2 identity + int widening),
  `e_asindom`, `e_logdom`.
* Docs: the Mathematics table and a prose paragraph in `man/fz.1`, the
  builtin list in `README.md`.

## 6.12.0

* `gfx`: `gfx_fullscreen(on)` / `gfx_is_fullscreen()` - desktop fullscreen.
  The renderer's logical size is fixed at Canvas creation, so the frame is
  scaled and letterboxed and mouse coordinates stay in canvas space.
* `lib/gfx.fz`: `Canvas.fullscreen(on)` and `Canvas.is_fullscreen()`.

## 6.11.0

* `gfx`: new builtin `gfx_key_down(code)` - 1 while that key is held. `gfx_key()`
  only reports key-down events, one per call, so a game could not tell that a
  key was still down a frame later. `code` is an SDL keycode: letters and
  digits are their ASCII value (119 = w, 32 = space), arrows are 1073741903..6.
  This is what a real-time game needs to read movement every frame.
* `lib/gfx.fz`: `Canvas.key_down(code)` wraps it.

## 6.10.0

* `gfx`: the window is resizable and the renderer gets a logical size of
  `w` x `h`, so drawing coordinates mean the same thing at any HiDPI scale
  or window size. Before, a HiDPI drawable magnified the frame (content
  drawn at 1.5x its intended size) and a resized window cropped it.
* `gfx`: new builtins `gfx_mouse_x`, `gfx_mouse_y`, `gfx_mouse_btn` - mouse
  position in logical canvas coordinates and a held-button bitmask (1 left,
  2 middle, 4 right).
* `lib/gfx.fz`: `Canvas` gains `circle`, `frame`, `text`, `text_w`, `text_h`
  and the mouse accessors `mouse_x`, `mouse_y`, `mouse_btn`, `mouse_down`.
  `text` draws 5x5 bitmap capitals (ASCII 32..126) from a font carried in the
  library, so no font file is needed; `sc` is the size of one dot and a glyph
  advances six dots.
* `man/fz.1`, `man/fzlib.7`: document the logical-size behaviour, the new
  builtins and the new Canvas procedures.
* `lib/gfx.fz`: the bitmap `Q` was malformed (a bent bowl that read as `@`
  next to a real `@`); it now has a proper diagonal and a detached tail.

## 6.9.1 — b_pext/b_pdep/b_clmul dispatch at compile time

The runtime header always took the runtime path: a cached
`__builtin_cpu_supports("bmi2")` probe on every call to `b_pext`/`b_pdep`, and
a 64-iteration software fallback kept alive in the same function. Under
`--march=native` the compiler knew better and could not use it.

* `#if defined(__BMI2__)` now calls `_pext_u64`/`_pdep_u64` directly; same for
  `__PCLMUL__` and `b_clmul`. The probe and the fallback loop become dead code.
* a build that names no CPU keeps the runtime probe unchanged — one cached
  check per process, same binary everywhere.
* effect on a 250M-iteration bit benchmark: `--opt 3 --native` 2.59s -> 0.64s,
  no `cpu_indicator` call and no stack spill of the accumulator.

## 6.9.0 — `--native`: `-march=native` as a flag

`fz prog.fz --opt 3 --native` passes `-march=native` to gcc, so the build picks
the instruction set of the CPU it is running on instead of the generic
baseline. The same thing as writing `gcc -O3 -march=native` by hand:

* `--opt 3` raises the optimisation level (unchanged, default is still `-O2`);
* `--native` adds `-march=native` to the cc line, right after the `-O` flag.
* the binary is tuned for this machine and may use AVX2/AVX-512 — do not copy
  it to an older CPU;
* `--tcc` ignores the flag and says so on stderr;
* `fz build` targets forward it like any other flag.

## 6.8.0 — overloaded procedures

One name, several arities:

```java
overt greet() : void { println("hello"); }
overt greet(string who) : void { println("hello, " + who); }
overt greet(string who, int n) : void { ... }

greet();
greet("tamsin");
greet("hey", 2);
```

* the argument **count** is the key. A call looks up the overload with that
  arity; the compiler never chooses between types, so two procedures with the
  same arity are an error even when their parameter types differ.
* generic and non-generic overloads mix freely, `overt` and `hermetic` too, and
  a call inside a body resolves by arity like any other — so a procedure can
  recurse through its own overload set.
* calling with an arity no version has says what the versions are:
  `'f' takes 1 or 2 argument(s), you gave 3` / `versions are f(int), f(int, int)`.
* in C the first overload keeps `fz_name`, the rest are `fz_name__arity`;
  generic instantiation already uses `__<T>` suffixes, so
  `first<T>(T[], int)` becomes `fz_first__2__T_int` — no collision.
* `horseback(work, ...)` picks by argument count. `forge` compiles one body to
  OpenCL, so naming an overloaded procedure there is an error.

## 6.7.0 — fzide: copy and paste that behaves

Pasting into fzide used to arrive one keystroke at a time: every character was
a full redraw, and a pasted newline ran the auto-indent, so a block of code
landed double-indented. A paste containing `Esc` was worse — the editor read it
as a key. Fixed:

* **bracketed paste.** fzide turns on `DECSET 2004` and reads a paste as one
  payload between `ESC[200~` and `ESC[201~`, then splices it into the buffer in
  one go. No per-character redraw, no auto-indent, tabs stay tabs.
* **the escape reader was three characters long.** `ESC[200~` is six, so the
  old peek ate `[20` and left `0~` in the input. A CSI now reads to its final
  byte, and a bare `Esc` followed by an ordinary key puts the key back — so
  `Esc :wq` no longer loses the colon.
* **the system clipboard.** `y`/`d`/`c`/`x` also put the text on the clipboard
  with `OSC 52` (works over ssh, no helper program), and `Ctrl-V` pastes the
  system clipboard in any mode (`wl-paste`, `xclip -o -selection clipboard` or
  `xsel -ob`, whichever is installed).
* **fast path when the terminal does not bracket.** Typed-ahead keys are drained
  without redrawing between them.
* a paste is one undo step, and in NORMAL mode it lands as lines after the
  cursor line; in VISUAL it replaces the selection.

## 6.6.0 — unsigned integers and number suffixes

`uint` (32 bits), `uint64` (64) and `uint128` (128), plus a suffix that says
what a literal is, so bit work no longer starts with a `to_int64()`.

```java
exists uint64 top = 1u64 << 63;      // 9223372036854775808
println(top >> 60);                  // 8   (logical shift: zeros come in)
println(0xFFFF_FFFFu);               // 4294967295
println(1u128 << 127);               // 170141183460469231731687303715884105728
exists uint64[] v = [3, 1, 2];       // the literals take the declared type
v.sort(); println(v.sum());          // 6
println(to_int64(0xFFFFFFFFFFFFFFFFu64));   // -1
```

* suffixes: `i`/`i32` int, `i64`, `i128`, `u`/`u32` uint, `u64`, `u128`,
  `f`/`f64` float, `f128`. An integer literal may take `f`/`f128` and become a
  float; a float literal may not take an integer suffix
* `_` is allowed inside decimal literals too: `1_000_000u64`
* a suffixed literal is range-checked against its type: `4294967296u` is an
  error, not a silent wrap
* a bare literal still picks `int` / `int64` / `int128` by size, and also takes
  the type its context has already committed to when the value fits, so
  `exists uint64 a = 5;` and `f(5)` for a `uint64` parameter work without a
  suffix
* signed and unsigned integers never convert into each other on their own.
  `int64 + uint64` is an error that says to write `to_int64(x)` or
  `to_uint64(x)`; an unsigned value does widen to `float` / `float128`
* `>>` on an unsigned left side is a logical shift (zeros in at the top);
  `<<`, `&`, `|`, `^^`, `~` and the `b_*` intrinsics all take the new types
* `+ - * / %` and `^` work on all three, with `%` and `/` aborting on zero
* `print`, `println`, `to_string`, `"..." + x`, `s += x`, `to_uint`, `to_uint64`,
  `to_uint128` (number or string) and the existing `to_int*`/`to_float*` all
  accept them
* arrays: `uint[]`, `uint64[]`, `uint128[]` with the full method set (`push`,
  `pop`, `sort`, `sum`, `avg`, `min`, `max`, `unique`, `shuffle`, `bsearch`,
  `remove`, `insert`, ...)
* `uint` is 32 bits; `to_uint64(-1)` wraps to `18446744073709551615` like C's
  cast, which is why it has to be asked for by name

### `exists nocheck` — a bounds check you switch off per array

`arr[i]` is bounds-checked on every read and write.  For a hot loop you can
declare one array `nocheck` and its indices go straight to `->d[i]`:

```java
exists nocheck int[] grid = [0, 0, 0, 0];
exists int i = 0;
while (i < 4) { grid[i] = i * 3; i += 1; }   // no check, no call
```

* per declaration, not global: every other array keeps its check, including a
  `nocheck` array's own `push`/`pop`/`slice` and a shadowing declaration that
  is not `nocheck`
* `nocheck` is only for arrays and `bytes`; anything else is a compile error
* works on read, `a[i] = v` and `a[i] += v`, and on `bytes` (`cb[i]`)
* an out-of-range index on a `nocheck` array is undefined behaviour, exactly
  like the unchecked `arr[i]` in C — that is the trade
* `~` now also takes `uint` / `uint64` / `uint128`, and the shift helpers are
  `static inline` so a shift inlines to one instruction instead of a call

## 6.5.0 — a shift drops bits instead of stopping

`<<` and `>>` no longer panic on an out-of-range count. Bits that leave the
width are dropped:

* a count at or above the width (32 / 64 / 128) gives `0` for `<<`
* `>>` at or above the width is a full sign fill: `0` for a non-negative
  value, `-1` for a negative one
* a negative count moves nothing

```java
println(1 << 40);   // 0
println(-1 >> 40);  // -1
println(1 << -1);   // 1
```

## 6.4.0 — `cond ? a : b`

A value picked by a test, in one expression:

```java
exists int bits = (n == 0) ? 1 : b_bitwidth(n);
exists string kind = (n > 0) ? "up" : "down";
```

* the test must be a `bool`; `n ? a : b` is a compile error that says to write
  `(n != 0) ? a : b`
* the branches must agree on a type; `int` widens to `int64` or `float` the way
  it does in arithmetic
* both branches are values, so a `void` call is rejected with a note to use
  `if` / `else`
* right-associative, looser than `||`, tighter than `=`
* an owned branch (string, bytes, array) is copied into the result, which is
  then owned like `s1 + s2`; a branch that is a variable is borrowed
* `fz fmt` spaces it: `(n==0)?1:b_bitwidth(n)` becomes `(n == 0) ? 1 : b_bitwidth(n)`

Two leak fixes found while testing it:

* `to_string(x)` where `x` is an owned string temp (`to_string("a" + "b")`)
  copied the temp and escaped it, so the original was never freed. It now hands
  the temp back.
* `to_string(b)` where `b` is an owned bytes temp no longer escapes the temp;
  the bytes is read, not consumed, so the statement still frees it.

Tests: `t_ternary`, `e_tern_cond`, `e_tern_type`, `e_tern_void`.

## 6.3.0 — b_* bit intrinsics

Fourteen builtins for the operations that look at a whole register at once,
where pure bitwise code needs O(log W) or O(W) steps:

```java
exists int a = 8;
println(to_string(b_clz(a)));          // 28   LZCNT
println(to_string(b_popcount(255)));   // 8    POPCNT
println(to_string(b_bswap(a)));        // 134217728   BSWAP
println(to_string(b_pdep(3, 0x0f0f0f0f)));          // 3     BMI2 PDEP
println(to_string(b_pext(0x0f0f0f0f, 0x0f0f0f0f))); // 65535 BMI2 PEXT
```

`b_clz` `b_ctz` `b_popcount` `b_ffs` `b_bitwidth` `b_bswap` `b_bitreverse`
`b_rotl` `b_rotr` `b_pdep` `b_pext` `b_clmul` `b_clmul_hi` `b_popcount_bytes`.

* polymorphic over int / int64 / int128 - the width follows the argument, and a
  two-argument form widens like arithmetic does
* a zero input is defined: the counts return the width, `b_ffs` and
  `b_bitwidth` return 0; a signed value is measured over its two's-complement
  bits, so `b_popcount(-1)` is 32
* GCC builtins where they exist (`__builtin_clz`, `__builtin_popcountll`,
  `__builtin_bswap64`); BMI2 `pdep`/`pext` and `pclmul` go through a
  `target("bmi2")` / `target("pclmul,sse4.1")` helper behind a cached
  `__builtin_cpu_supports` probe, with a portable fallback for older CPUs
* implemented as `BBUILTINS` in the call compiler rather than STDLIB rows,
  because a STDLIB row is one fixed type; a user procedure of the same name
  still shadows it
* `fz search b_clz` and the man page document all fourteen

Tests: `t_bits`, `e_bits_type`, `e_bits_bytes`.

## 6.2.1 — an `ensure` belongs to its own method

A skeleton method inherited the previous method's per-function codegen state.
The visible symptom: an `ensure` declared in `add_work` was emitted into
`describe()` and `to_string()` as well, with `add_work`'s locals - so the C
backend refused the program with `'v_prev_load' undeclared`.

`begin_fn()` now resets every per-function table in one place, and the four
places that start a function body (a procedure, a skeleton method, the
constructor, `fz_main`) all call it. That covers `ensures`, `owned_arrays`,
`borrowed`, `old_map`, `param_types`, `params`, `scopes`, `loop_depths`,
`iter_names`, `loop_kinds`, `for_labels`, `moved`, `result_slot` and
`catch_vars`.

Also:
* a method's `ensure` is now emitted on every return path, including the
  implicit one at the end of a `void` method, and `old(param)` works inside a
  method's ensure (it was only prepared for free procedures)
* `old(x)` on a local now points at the `ensure` line and says to take the
  snapshot yourself, instead of a bare message with no source position

Tests: `t_method_ensure`, `e_old_local`.

## 6.2.0 — bytes: a mutable byte buffer

`bytes` is a growable, mutable buffer of raw bytes 0-255, owned like a string.
It is a contextual type name, not a keyword, so `lib/fmtx.fz`'s `bytes(n)`
helper and the `s.bytes()` string method keep working.

```java
exists bytes b = b"hi\x41";   // a literal: 3 bytes, owned
b[0] = 72;                    // 'H'
b.push(33);                   // '!'
println(to_string(b.len));    // 4
println(b.to_string());       // HiA!
free(b);
```

* literals `b"..."` - same escapes and `\xNN` handling as a string, but a
  fresh owned buffer you can write to
* `b[i]` reads a byte as an int, `b[i] = v` writes one; both range-checked at
  run time (index in `0..len-1`, value 0-255) with the source line
* `b.len` field; methods `push` `pop` `clear` `resize` `fill` `reverse` `copy`
  `to_string` `find` `slice` `concat` `cmp` `show`
* `+` makes a new bytes, `+=` appends in place, `==` / `!=` compare contents
* `bytes_new(n)` and `to_bytes(s)` builtins; `to_string(b)` gives a string
* `bytes[]` is refused with a pointer at `b.slice`; `println(b)` is refused with
  a pointer at `to_string` / `show`

Runtime: `FzBytes { rc, d, len, cap }` with `fz_bytes_*` helpers (alloc, from,
of_str, str, copy, cow, share, free, reserve, grow, resize, at, put, push, pop,
clear, fill, slice, concat, join, cmp, eq, reverse, find, show).  The buffer is
copy-on-write, so `b[i] = v` on a local never mutates a buffer a horseback job
is reading.

Tests: `t_bytesbuf` (29 lines of output, clean exit) and `t_bytes_abort` (a
byte of 300 stops the program with exit 70 and the source line).

## 6.1.0 — bitwise operators, and a help line on every error

`&` `|` `^^` `~` `<<` `>>` and the compound forms `&=` `|=` `^^=` `<<=` `>>=`.
XOR is `^^` because `^` was already exponentiation. Precedence follows C, so
`1 + 2 << 3` is 24 and `1 << 4 | 3` is 19. They take int, int64 or int128 and
keep the wider width; `&` `|` `^^` also take two bools. Shift counts are
checked at run time (0..31 / 0..63 / 0..127) and a left shift goes through the
unsigned type, so neither is undefined behaviour. `~x` is `-(x + 1)`.

Also new: hex, binary and octal literals — `0xFF`, `0b1010_1010`, `0o755`,
underscores allowed as separators.

Diagnostics: every error now prints a `= help:` line. Raise sites that had no
advice of their own get a hint chosen by message shape (HELP_HINTS) and then,
failing that, the first hint of the error's `fz --explain` entry — so no error
is ever printed as a bare complaint. Type errors on `!`, `-`, `~`, `&&` `||`,
the bitwise operators and their compound forms all name the offending type in
the caret label and say how to convert.

```
error[FZ0003]: & needs two integers, got float and int
  --> e.fz:4:1
   |
 4 |     println(to_string(f & x));
   = help: bitwise & works on int, int64 and int128 (and on two bools); it has no meaning for floats
   = note: floats have no bit pattern here - use to_int() or to_int64() first
```

Tests: `t_bitwise` (28 lines of output covering the operators, both widths,
bool, precedence, compound forms and array targets).

## 6.0.1 — `lib/tui1.fz`

Terminal UI in the standard library: colour, cursor control, boxes, bars,
spinners and prompts. One file, no builtins, free() everything you own.

```
use "lib/tui1.fz";

println(progress_line("load", 3, 4, 20));   // a plain owned string
exists ProgressBar bar = new ProgressBar("render", 4, 20);
bar.set_row(2); bar.tick(1); free(bar);     // absolute-row redraw
```

New over the 606-line user package it replaces: `sgr`, `fg256`, `bg256`,
`rgb`/`bg_rgb`, `paint` and the `bold/red/green/...` text wrappers; ANSI-aware
`strip_ansi`, `visible_len`, `truncate_visible`, `pad_visible_right/left`,
`center_text`; the full cursor set plus `alt_screen_on/off`; `banner`,
`divider`, `kv`, `hrule`; `percent`; `ProgressBar` (`render_at`, `tick`,
`inc`, `finish`, `finish_with`, `set_chars`, `set_accent`); `PacmanBar`
(`render_at`, `set_row`); `Spinner` (`set_preset("dots"|"arc"|"clock")`,
`spin`, `done`, `fail`); and the prompts `ask`, `ask_default`, `prompt_int`,
`confirm`, `confirm_yes`, `select_menu`, `checklist`. `tui_demo()` tours it.

## 6.0.0 — `fz repl`

An interactive session, and the history that goes with it.

`fz repl` is the compiler in a loop: each entry is appended to a program, the
program is rebuilt and run, and only the new entry's output is printed.

```
$ fz repl
fz> exists int x = 5;
fz> x = x + 1;
fz> x
6
fz> overt add(int a) : int { return a + 1; }
fz> add(41)
42
```

**Entries.** A statement stays a statement. Anything else is treated as an
expression and wrapped in `println` for you, so `1 + 2` prints `3` and `x`
prints its value. `use "strx.fz";` is hoisted to the top of the program, and a
line beginning `overt` or `hermetic` is hoisted out of `main` as a top-level
declaration, so a skeleton or procedure you define stays defined. An unbalanced
`{` or `(` keeps reading at the `..>` prompt until it closes. A compile error
is reported against the line you typed - the frame is the entry, not the
rebuilt whole - and a failed entry is not kept.

**History.** `~/.local/share/flowerzzz/repl_history` (`$FZ_REPL_HISTORY`, or
`--history FILE`), one entry per line, read at start-up and written on every
entry, so the up-arrow works across sessions. `!12`, `!-3` and `!!` re-run an
entry, shell style. `:history` numbers them, `:delete` empties the file, and a
multi-line block is kept as one entry rather than as its lines.

**Commands.** `:help`, `:quit`/`:q`, `:clear`/`:reset`, `:src` (print the
program so far), `:save FILE` (write it out as a runnable `.fz`).

**What an entry is.** The parser decides, not a guess: an entry that parses as
one expression statement is echoed through `println`, a call is echoed when it
returns something and run plainly when it does not, and everything else is a
statement. That is what makes `ra++` an increment (a statement) rather than a
broken `println(ra++)`, and `println("hi")` still work. A line that is only a
comment is a no-op. The repl also stops printing the `fz: placed fz_runtime.h`
line - it is noise in a session that rebuilds every keystroke.

**The cost, stated plainly.** The whole session is replayed on every entry, so
state persists but side effects repeat: an earlier `println` is hidden, an
earlier `write_file` is not. The child is built with `tcc` when installed,
`gcc` otherwise; runs longer than 30 seconds are killed; stdin is not inherited.
Leak reports are dropped from repl runs, because a session that declares an
array and never frees it is normal here.

## 5.6.0 — `^` for exponents, and `i++` in a `for` step

Two small things that every other language has and this one did not.

**`^` is exponentiation.** It is right-associative and binds tighter than `*`:

```
2 ^ 10        // 1024
2 ^ 3 ^ 2     // 512, not 64
-2 ^ 2        // -4, the minus is outside the power
2 * 3 ^ 2     // 18
```

It works on every numeric type and widens like the other arithmetic: `int`
and `int64` and `int128` use a whole-number loop, `float` and `float128` use
`pow`/`powl`. A negative exponent on an integer type is a runtime error with
the source line rather than a silent 0 — cast to float if you meant the
fraction:

```
flowerzzz: a negative exponent on int is not whole - cast to float
  at prog.c:8
```

Anything that is not two numbers is a compile error:

```
error[FZ0003]: ^ needs two numbers, got string and int
```

**`i++` in the step slot of a `for`.** `++` and `--` were already statements;
they were simply not accepted where the third slot of a `for` expects an
expression, so the loop had to be written `i = i + 1`:

```
for (exists int i = 0; i < n; i++) { ... }
for (exists int j = n; j > 0; j--) { ... }
for (exists int m = 0; m < 4; ++m) { ... }
```

`++i` works too, and so does a field or an element: `my.count++`, `arr[j]++`.
They are still statements, not expressions — `x = i++` is refused, as before.

## 5.5.0 — `task<T>`, so a task array can say what it carries

`task[]` in a type position meant `task of void[]` and there was no way to
write anything else: `task of int` does not parse, `task<T>` did not parse.
A local `exists task[]` inferred its element type from the first `push`, but
the moment the array went into a skeleton field, a parameter or a return type
the result type was erased, and every `wait` on the way out was void:

```
error[FZ0003]: this expression produces no value
  --> newnew.fz:22:1
   |
 22 |     println(wait(i));
```

`task<T>` is now a type: `task<int>[]` is a task array whose `wait` yields an
`int`, and it survives fields, parameters, returns and `pop`/`push`/`remove_at`
unchanged. `task<int>[]` and `task[]` are distinct types — pushing a
`task of void` into a `task<int>[]` is a compile error, not a silent void at
the far end. Result types with nothing to box (nested task, array, map, void)
are rejected with a pointed message.

## 5.4.0 — a field target knows its type, errors name their file, no C name is reserved

`my.tasks = []` in a constructor was a compile error even though `tasks` is
declared `task[]`:

```
error[FZ0003]: cannot tell what type an empty [] is - give it a value, or declare the type it goes into
```

Only a `Var` target fed its type to the right-hand side; a field target
(`d.xs = []`) and an element target (`grid[1] = []`) did not. Both now read
the container first, hand the element type to the value, and reuse what they
read instead of compiling the container expression twice.

The same error also pointed at the wrong file: it said `newnew.fz:4` for a
line that lives in a `use`d file, because an error raised while compiling an
imported item carries no file of its own and the frame fell back to the main
one. The compiler now stamps `curfile` onto the error before it is printed, so
the frame opens the file the line really is in.

A declared `task[]` was the void task type with no handle name, so
`tasks.pop()` handed back something `push`, `send_off` and `wait(tasks[i])`
could not use - `wait` said "wait needs a task variable" about an element of a
task array. A written `task[]` is now the uniform handle type the array
actually stores, and a void task pushed into an array teaches it that much.

The runner invoked every test as `--run 2>/dev/null`, and `fz_leak_report()`
prints to stderr. The leak report was therefore discarded for every test in the
suite: a program could leak and the run stayed green, and a leak only became
visible when a program was large enough for someone to run it by hand and watch
stderr.

The runner now re-runs each `tests/t_*.fz` once more and fails on any leak.
`t_i64arr`, `t_libs` and `t_newlibs` are throwaway test programs that allocate
and do not free at exit; they are allow-listed explicitly rather than silently
tolerated.

User procedures are emitted into C as `fz_<name>`, the same namespace the
runtime header fills with 548 helpers and counters. A procedure called `total`
redeclared the allocator's `fz_total` and the C backend refused the program;
`alloc`, `live` and any other runtime name failed the same way.

The reserved set is now read straight from the `fz_runtime.h` that ships beside
the compiler, so it cannot drift. Only a colliding procedure is stepped aside,
into `fz_u_<name>`; every other procedure keeps the exact C name it had before.

## 5.3.0 — five new standard libraries, csvx and jsonx revamped, pkg listings

Five libraries join `lib/`, written to the same rules as the rest: multi-line
header, explicit `overt`/`hermetic`, and no leaks when the caller frees what it
is given.

- `lib/flagx.fz` — `--flag`, `-abc`, `--opt=value`, `-o value`, `--`, and
  positionals, into a `Flags` skeleton with `has()`, `get()`, `positional()`,
  `ok()` and `error()`. A missing option value is an error string, not a crash.
- `lib/fsx.fz` — `exists_path`, `is_file`, `is_dir`, `file_size`, `mkdir_p`,
  `remove_path`, `list_dir`, `temp_file`, every path single-quote escaped.
- `lib/testx.fz` — `assert_true/false`, `assert_eq_int/i64/str`, `assert_near`,
  and a `TestSuite` that counts passes and failures. Assertions raise through
  `fail()`, so a case wraps in `try { ... } catch (e) { s.record_fail(...); }`.
- `lib/urlx.fz` — `parse_url()` into scheme/host/port/path/query/fragment,
  `query_params()`, and percent `url_encode`/`url_decode`. Handles `mailto:` and
  scheme-less paths as well as `://` URLs.
- `lib/poolx.fz` — `par_sum_int`, `par_sum_float`, `par_max_int`, `par_min_int`,
  `par_count_int`, plus `optimal_workers()` and `chunk_bounds()`. Fan-out uses
  the 5.2.0 shared-array path, so the input is never copied per worker.

`csvx` is rewritten as a character-level RFC 4180 state machine. The old
line-splitting reader turned a quoted embedded newline into two records and lost
the field; `parse()` now handles quotes, doubled quotes, embedded commas and
embedded newlines with LF or CRLF. Added `to_csv_crlf()`, `column_index()`,
`row_cell()` (`cell` is already taken by `fmtx`), `row_map()` and `free_rows()`.

`jsonx` gains inspection and construction on top of the arena: `keys()`, `has()`,
`typeName()`, `isNull()`, `asInt64()`, `path("a.b[0]")`, `errLine()`/`errCol()`/
`errWhere()`, a `pretty()` printer, and a builder — `newObject`, `newArray`,
`mkString`, `mkInt`, `mkNumber`, `mkBool`, `mkNull`, `put`, `append`, `putString`,
`putInt`, `putBool`. `httpx` now takes its percent-encoding from `urlx` instead of
carrying a second copy.

`fz pkg list` and `fz pkg help` now list the standard libraries, not just the
packages you installed: name, line count and the header's one-line summary, with
`--std`/`--user` to narrow. A user package that shadows a shipped name is marked.

Docs: the README banner moves to 5.3.0 and the library list, the `fz pkg`
section and a new "taste of the 5.3.0 libraries" block cover the additions;
every snippet in it is run as written. `fz.1` and `fzlib.7` carry the new
version and document `fz pkg list --std/--user` and the no-NAME `fz pkg help`
listing. The README's claim that `--name` rescues a name that collides with a
shipped library was wrong — the name is refused outright — and is corrected in
both README and the man page.

Fixed while writing them: `s.substr(a, b)` is `[a, b)`, not `(start, length)` —
the first drafts of `urlx` sliced with the wrong convention and threw out of
bounds. An early `return` inside `forall i in range(...)` leaks the range array,
so library code scans with `while` instead.

## 5.2.0 — arrays are shared into horseback jobs, copy-on-write on first mutation

`horseback work(arr)` used to deep-copy every array argument into the job. For a
job that only reads its array that copy was pure overhead, and on a big array it
dominated the cost of the work itself.

Arrays now carry a reference count. Handing an array to a job bumps the count and
shares the same buffer — no copy. The first owner to *mutate* copy-on-writes: it
clones the buffer only when someone else still holds it, and reassigns itself to
the clone, so the job keeps reading the snapshot it was sent.

```
exists int[] a = [1, 2, 3, 4, 5];
exists task t = horseback sum(a);
a.push(6); a.push(7);          // caller clones; the job still sees 5 elements
wait(t);                        // job sum is 15, not 28
```

Reads never copy. A job that mutates its array argument does so in place (it owns
its reference), so the usual rule applies: don't write to an array from two threads
at once unless you mean to share the writes. Refcounts are atomic, so sharing and
releasing across worker threads is safe; the buffer itself is only torn if you
mutate it concurrently on purpose.

The `exists` locals you own outright, and array fields your struct owns, are the
ones that copy-on-write; borrowed params and `forall`/match bindings mutate in
place (reference semantics), exactly as they already did for ordinary calls.

## 5.1.1 — freeing the rows of a nested array is safe

`free(row)` inside `forall` over a `T[][]` aborted the process:

```
free(): invalid pointer
```

`push` stores a copy, so the container owns its own rows. Freeing a row and
then freeing the container asked for the same block twice, and the second
request went straight to glibc. The tracker knew the pointer was gone — it
just was not consulted.

Every `*_free` now goes through `fz_release`, which removes the block from the
live set and frees it only if it is still there, plus `fz_is_live` for the
container frees that must walk their children before letting go of themselves.
A second free is a no-op, `fz_live` still balances, and `free(x); free(x);` is
no longer a way to crash the runtime.

Flattening to `T[]` with `y * w + x` was the old workaround. It still works, and
it is still faster, but it is no longer required for correctness.

Covered by `tests/nested_arr_free.fz`.

## 5.1.0 — horseback(task) on a task you stored

`send_off(t)` starts a parked job but returns nothing, so there was no way to
send a task and keep hold of it in one expression — the pattern you need when a
pool of jobs is built up front and then fed into a queue:

```java
exists task www = work(i);
tasksf.push(www);                  // park it
...
qtasks.push(horseback(www));       // start it, keep the handle
```

`horseback` already accepted a task as its argument (it is the same argument
`send_off` takes); it just evaluated to void. It now starts the job and yields
the same handle, typed the same way, so the result can be pushed, assigned or
returned. `horseback work(x)` is unchanged and still yields a fresh handle.

`send_off(t)` remains a statement — use `horseback(t)` when you want the value
back. Note that sending the same task twice is still an error ("task was already
sent off"), and `horseback` on a task that `horseback f(x)` already started will
trip it.

Regression test: `tests/t_horseback_task.fz`.

## 5.0.2 — a task variable in a task[]

`refine_task_array()` refined a `task[]`'s element type to the concrete job
type (`fz_task1 *`) when the pushed value was a task variable, but the C
representation it assumed was a uniform `FzTaskH *`. Both statements cannot be
true at once, so the array held raw job pointers while `pop()`, `forall`,
`free()` and `wait(jobs[i])` all read them as handles. The result was a hard C
error (`initialization of 'fz_task1 *' from incompatible pointer type
'FzTaskH *'`) from the new GCC, a misleading "wait needs a task variable" on a
perfectly good element, and — worst — `wait_any()` casting the element array to
`FzTaskH **` and reading `gdone` out of the wrong struct layout.

A `task[]` now always holds handles. `push`, `insert` and array literals box a
concrete task through the new `box_task()`, which reuses the per-type
`fz_taskN_gwait/gdrop/gsend/gdone` helpers the compiler already emits, and the
element type keeps the job's result type so `wait()` stays fully typed. The
declared type `task[]` no longer overwrites a concrete element result type in an
array literal, which was the same hole from the other side.

Regression test: `tests/t_taskarr_var.fz` covers push-by-variable, array
literal, `pop()`, `remove()`, and a mixed array of a variable and lazy `task
f(x)` drained with `wait_any`.

## 5.0.1 — arrays of tasks, nested

Three code-generation holes that only showed up once a task array held another
task array. `exists task[][] taskss = [];` was unrepresentable: `elem_free_fn()`
had a case for a bare `task` element and a case for a nested array of scalars,
but nothing for an array whose elements are tasks, so freeing the outer array
raised `KeyError: 'task'` in the compiler itself. `metal[][]` fell through the
same hole and is fixed by the same two runtime helpers.

Nested `forall` over a `task[][]` then declared its loop variable as a nameless
pointer — ` * v_t2 = ...` — because `ctype()` built a task's C type out of the
optional third slot of the type tuple, which is only filled in when the task
comes from a `horseback` expression. A task handle is `FzTaskH *` whatever it
returns, so that slot now defaults.

Last, `refine_task_array()` learned a `task[]`'s result type from
`tasks.push(horseback f(x))` but gave up when the pushed value was itself an
array, so a `task[][]` stayed `task of void` and `wait()` returned nothing.
The new `Compiler.bind_task_result()` walks `array` → `array` → `task` and
fills in the unbound result type at any depth.

Regression test: `tests/t_taskarr2d.fz`. Suite is 222 passing.

## 5.0.0 — try/catch, 128-bit integers, and a real conversion ladder

The first major version since 1.0. Three things that were missing and are not
missing any more.

* **`try` / `catch`.** `try { ... } catch (e) { ... }` catches `fail(...)` and
  every runtime panic — index out of bounds, division by zero, a broken
  `require` or `ensure`. `catch { ... }` with no binding is legal. Blocks nest,
  and a `fail` inside a catch travels outward, so you can annotate and re-raise.
  Uncaught failures behave exactly as before: message to stderr, exit 70.
  Implemented with `setjmp`/`longjmp` frames in the runtime; a thread with no
  live frame pays nothing.
* **`fail(msg)`.** Raises. The message must be a string; `fail("x" + to_string(n))`
  is the idiomatic form. `fail` is an ordinary name, not a keyword, so a
  procedure you write called `fail` still shadows it.
* **`int128`.** Signed 128-bit integers, to
  ±170,141,183,460,469,231,731,687,303,715,884,105,727. Decimal literals that
  do not fit in `int64` now become `int128` automatically instead of being a
  compile error; only a literal past 2^127-1 is rejected. Full array support
  (`int128[]` with push/pop/sort/sum/avg/min/max/slice/...), division and
  modulo by zero checked and catchable. `--cc tcc` refuses to build `int128`
  code rather than silently narrowing it, because TinyCC has no 128-bit integer.
* **`float128`.** `long double` underneath — 80-bit extended on x86-64, 128-bit
  quad on aarch64. Roughly 18 significant decimal digits against a double's 15.
  Full array support, and `to_string` prints 21 significant digits.
* **The widening ladder is now `int -> int64 -> int128 -> float -> float128`.**
  `numeric()`, `assignable()` and `coerce()` were rewritten around one rank table
  instead of a chain of `if`s, so adding the new rungs did not need a new special
  case at every call site.
* **Conversions take strings everywhere.** `to_int`, `to_int64`, `to_int128`,
  `to_float` and `to_float128` each accept any number on the ladder *and* a
  string. `to_string` handles every one of them. A string that is not a number
  aborts with a catchable message instead of quietly returning zero.
* **`free(e)` on a catch binding is a compile error**, with a help line showing
  the copy idiom. `e` is owned by the try statement; letting it be freed would
  be a use-after-free waiting to happen.

Tests: 221 (was 209). New: `t_try`, `t_128`, `t_conv128`, `e_tryfree`,
`e_failarg`, `e_i128lit`. `e_i64lit` now tests the narrowing rejection rather
than the old "does not fit in int64" error, since that literal is a valid
`int128` now. Man page gained `THE 128-BIT TYPES` and `TRY AND CATCH`, and
`fz search --audit` is clean.

## 4.8.1 — `fz pkg help` nests members under their type

* **The public API is now nested, not flat.** `fz pkg help` indents two spaces
  per level, so a skeleton's procedures and fields sit under the skeleton and
  you can see what belongs to what. Previously `logic` printed `overt conj`
  and `overt skeleton Form` at the same level, which made ownership unclear.

* **Nesting follows the source.** The scanner tracks brace depth and container
  stack rather than matching a pattern per line, so a declaration counts as a
  member only when it sits directly inside the type's braces. A type declared
  inside a type indents again. Braces and `//` inside string literals are
  stripped before counting, so `exists string s = "} {";` cannot corrupt the
  depth.

* **Field names are shown.** `hermetic string label;` used to print as
  `hermetic string`, losing the name; it now prints in full. Array fields keep
  their brackets: `hermetic int[] vals`.

* **`man fz` roff fix.** The `fz pkg add` paragraph ended with `use` and then
  nothing — the sentence was truncated because `\"` inside a quoted `.BR`
  argument starts a roff comment. Replaced with `\(dq`, so `use "foo.fz";`
  renders. Pre-existing, found while documenting this section.

18 `fz pkg` tests (1 new, covering nesting), 215 main suite, 31 diagnostics.

## 4.8.0 — every package documents itself, and `fz pkg help`

* **`fz pkg help NAME`** (aliases `show`, `info`) prints a library's
  documentation header verbatim, then its public API — every top-level `overt`
  or `hermetic` procedure and type, with its signature. With no `NAME` it lists
  every library, shipped and installed, with a one-line summary and which side
  it comes from. The text it prints is the file's own leading `//` block, so
  the help cannot drift from what the author wrote; there is one copy.

* **The documentation gate.** `fz pkg add` now refuses a library that does not
  document itself. A library must open with a `//` comment block of at least
  two lines — a summary, then how to use it. A file with no header, or with a
  single line, is rejected with the reason and a template to copy. Nobody can
  add a library that leaves the next reader guessing, and `fz pkg help` always
  has something to print.

* **Every shipped library passes the gate**, and a test fails the build if one
  stops passing it, so a new library cannot arrive undocumented. All 20 libs in
  `lib/` were checked.

* **`fz pkg` reaches the launcher.** The installed launcher on PATH was older
  than the one in the repo and had no `pkg` dispatch, so `fz pkg list` reported
  `no such file 'pkg'`. The source launcher already had the dispatch; this
  release ships it, and `make install` is what puts it on PATH.

Six new `fz pkg` tests (17 in that file), 214 in the main suite, 31 diagnostics.
Docs in README and `man fz`.

## 4.7.7 — the assignment-copy trap, documented

Documentation-only release. No compiler or runtime behaviour changed.

* **README: "Copy vs. Move" expanded into a real explanation.** The section
  previously stated that assignment copies and then stopped, which is exactly
  the sentence a reader nods at before writing the bug. It now shows the failing
  loop, the 40-entry leak report it produces, and the `+=` fix.

* **`man fz` gains "The assignment-copy trap".** Same content in the MEMORY
  section: `a = b` copies, so a temporary assigned *from* is stranded with no
  name left to free it. Two tracked allocations per iteration — the `string`
  struct and its `string.body` buffer. Append in place with `+=` instead, which
  also turns quadratic concatenation into amortised constant time.

* **Freeing a literal is documented as a no-op.** Literals are `static` data
  with `owned == 0`, so `free()` returns immediately. A variable that starts as
  a literal and is only sometimes replaced with an owned value may be freed
  unconditionally — correct, but `free()` will not catch a mistake there.

Both examples in the new text were compiled and run; the 40-leak figure and the
clean exit are real program output, not illustrative.

## 4.7.6 — hex escapes in string literals

* **`\xNN` in string literals.** Exactly two hex digits, upper or lower case:
  `"\x41\x42\x43"` is `ABC`. It inserts **one byte, not one code point**, so
  `\xff` is the single byte 0xFF rather than the two bytes of U+00FF, and
  multi-byte characters are written as their UTF-8 bytes (`"\xC3\xA9"` is `é`).
  That follows from strings being byte strings: `FzString` carries a length, so
  an embedded `\x00` is data and not a terminator — `"\x00\x00".len` is 2.

* **Bytes survive compilation exactly.** A byte introduced by `\xNN` may not be
  valid UTF-8 on its own; the lexer carries it as a lone surrogate and the
  emitter encodes with `surrogateescape`, so `"\xff"` reaches the program as the
  single byte 0xFF with no substitution or mojibake. New `sbytes()` helper in the
  compiler, used by both `cstr()` and the literal-length calculation.

* **Errors are lexer errors, not semantic ones.** `"\x4"`, `"\xZZ"` and a
  trailing `"\x"` all report `FZ0001: expected two hex digits after \x, like
  \x41`. `\x123` is read as `\x12` followed by `3`, the same greedy behaviour
  as C.

* **`fz fmt` leaves them alone.** The formatter reproduces the escape text
  byte-for-byte rather than decoding to a raw byte in the source, and stays
  idempotent (`fmt --check` clean after a format).

* **Tests.** New `tests/t_hexesc.fz` (ASCII, tab, embedded NUL length, UTF-8
  pair, quote and backslash via `\x`, all-escape output) plus `e_hexshort` and
  `e_hexbad`. 208 passing.

## 4.7.5 — user libraries: `fz pkg`

* **`fz pkg` — a package manager for your own libraries.** Six commands:
  `add FILE.fz [--name NAME]`, `list`, `remove NAME`, `path`, `export [OUT.zip]`,
  `import ZIP`. Packages are installed into `$FZ_PKG_DIR` or
  `${XDG_DATA_HOME:-~/.local/share}/fz/packages`, and `use_roots()` in the
  compiler puts that directory on the search path right after `HERE/lib`, so
  `use "mylib.fz"` resolves with no flags and no `FZPATH`. Documented in
  `man fz.1` under USER LIBRARIES and in the README.

* **Packages survive upgrades by construction, not by luck.** The directory is
  outside the install tree, so `make install`, `make uninstall`, a fresh clone
  and a tarball extract all leave it untouched. This matters because
  `make uninstall` is `rm -rf $(DATADIR)` — anything stored beside the shipped
  libraries would not have survived it. The install target copies `fzpkg.py` but
  never reads or writes the package directory.

* **Collisions are hard errors.** Adding a package whose name matches a library
  shipped in `lib/` is refused (silently shadowing `pathx` is a bug you find
  three projects later); `--name` installs it under a different name. Adding one
  that is already installed is refused too.

* **Installs are validated with the real parser.** `add` and `import` parse the
  file before keeping it, so a library with a syntax error fails at install time
  instead of surfacing as a confusing `use` failure in an unrelated project.
  Note this is a parse, not `fz --check`: a library is a module with no `main`,
  and `--check` exits 1 on those.

* **`fz pkg export` / `import` for moving libraries between machines.** `export`
  writes every package plus a `MANIFEST.txt` (timestamp, count, short SHA-256
  per package) into a zip in the current directory; `import` restores it,
  skipping anything already installed or colliding with a shipped name, so
  re-running is safe and exits zero.

* **`list` stays fast.** It reports name, line count and first comment line and
  deliberately does not parse anything.

* **Tests.** New `tests/t_pkg.sh`, 11 cases (install, duplicate refusal, shipped
  collision, unparseable refusal, listing, `use` resolution, local-file
  precedence, export, remove, import idempotency, install-tree independence).
  205 passing overall.

## 4.7.0 — flush()

* **`flush()`.** A builtin, no arguments, returns nothing: pushes anything
  buffered on stdout out immediately. `print` never flushed, so `print("name: ")`
  followed by `read_line()` could sit invisible in the buffer while the program
  blocked, and on a piped stdout nothing appeared until exit. Now the prompt is
  on screen before the read. `println` already flushed and still does; this is
  for the bare-`print` case. Documented in `man fz.1` under Output, in the
  README next to `print`, and listed by `fz --vocab` for fzide completion.

## 4.6.1 — documentation fix

* **`fz build` was missing from `man fz.1`.** It shipped in the README and in
  `fz --help` but had no manual page section, which is where a user looks. Adds
  `.SH BUILDING` — the manifest format, `include` and `flags`, `--clean`,
  `--list` and `--`, per-target failure isolation, the shared-entry rejection,
  and the note that a shared library is re-parsed once per target because
  there is no `fz -c`.
* **SYNOPSIS** now lists `fz fmt` and `fz build`; it listed neither.
* README quick-start gains the two `fz build` lines.

No compiler or runtime change. `fz search --audit` is clean (79 builtins, 314
library procedures, 252 man names); 193 tests pass.

## 4.6.0 — many binaries, and a thread that can nap

* **`fz build`: one project, many executables.** A `flowerzzz.toml` with a
  `[project]` table and one `[target.*]` per binary. Each target compiles
  independently — its own `use` tree, its own type-check, its own binary in
  `./bin/<target>` — so a server, a CLI and a tool no longer have to be one
  compile or share memory at run time. `include = [...]` adds `use` search
  roots (no more `use "../lib/x.fz"`), `flags = [...]` passes any compiler flag
  per target, `fz build NAME` builds one, `--clean` wipes first, `--list` shows
  targets, and `-- --flag` forwards to every target. A broken target fails the
  build without stopping the others; two targets sharing an entry file are
  rejected (each binary needs exactly one `main()`). New flag `--include DIR`
  (repeatable) exposes the search roots to a plain `fz file.fz` compile too.
* **`sleep(ms) -> void`.** Parks the *calling* thread for `ms` milliseconds and
  nobody else. On the main thread the program waits; inside a `horseback` body
  one worker naps while the rest of the pool keeps working, so N jobs that each
  `sleep(500)` finish in ~0.5s instead of 0.5×N. Backed by `nanosleep` with
  EINTR re-entry (never returns early); `sleep(0)` yields once; negatives are
  zero. Shows up in `fz --vocab`, so `fzide` completes it automatically.

## 4.5.0 — type parameters, a debugger that knows your file, and a server that stays up

* **Generics on procedures.** `overt identity<T>(T x) : T { return x; }` is
  called as `identity(42)` or `identity("hi")` with no call-site syntax: the
  type arguments are read off the argument types, and one concrete copy of the
  procedure is generated per distinct set. Each copy is type-checked against its
  own types, so `biggest(3, 9)` and `biggest(2.5, 1.5)` are separate functions
  and both are correct. A type parameter that appears in no parameter type is
  an error rather than a guess (`cannot tell what 'T' is`), and one parameter
  asked to be two types in the same call is an error too. Type parameters work
  inside array types (`T[]`) and map types (`map[string, T]`), and a generic
  procedure may call another generic procedure. Skeletons still cannot be
  generic; this is procedures only.
* **`--debug` and `#line`.** The emitter now records the `.fz` file and line of
  every statement, and `--debug` turns those into `#line` markers in the
  generated C and adds `-g`. `gdb` reports `fz_boom at /path/to/prog.fz:3`
  instead of a line of C you never wrote. The optimisation level is clamped to
  `-Og` in this mode: `-O2` inlines the procedure away and a breakpoint you
  cannot set is worse than no breakpoint. Without `--debug` the generated C is
  byte-for-byte what it was, because markers in a file people are meant to read
  are noise.
* **`defer` takes one statement without braces.** `defer fclose(f);` is the same
  as `defer { fclose(f); }`. Both run on every exit from the scope, in reverse
  order of declaration.
* **`s += x` grows the buffer in place.** A string now carries a capacity, and
  `+=` appends into the existing buffer when there is room, doubling when there
  is not. Building a string in a loop was O(n^2) — every append allocated a
  fresh buffer and copied both sides — and is now amortised O(n): 60,000
  appends went from 2.0 s to 0.16 s, and the difference grows with n. The
  append returns a possibly-different pointer, so it rebinds, and a borrowed
  string (a literal, or one owned elsewhere) is copied rather than written
  through.
* **`--net` and the network builtins.** `net_listen`, `net_connect`,
  `net_accept`, `net_recv`, `net_send`, `net_close`, `net_timeout`, `net_peer`,
  `net_last_error`. POSIX sockets, behind `FZ_NET` exactly as the graphics
  builtins sit behind `FZ_GFX`: a program that never touches them does not link
  the block, and calling one without `--net` is a compile error that names the
  builtin and the flag. None of them panic. A refused connection, a reset peer,
  a timeout, a zero-byte write — all come back as `-1` or `""` and
  `net_last_error()` says why. `SIGPIPE` is ignored so a write to a closed
  socket is `EPIPE` you can handle rather than a silent death.
* **`lib/result.fz`.** A failure you have to look at: `Result` is a choice of
  `Ok(string)` and `Err(string)`, and a match on it is total, so the value
  cannot be reached without saying what happens when it is not there. `ok`,
  `err`, `is_ok`, `is_err`, `or_else`, `reason`, `int_or`. `int_or` rejects
  trailing rubbish, so `"12abc"` is an error and not twelve.
* **`lib/net.fz`.** HTTP on top of the builtins: `read_request`,
  `request_method`, `request_path`, `header_value`, `http_respond`, `http_get`,
  `status_of`, `body_of`, `reason_phrase`. A server is a loop of accept, read,
  respond, close, and every step that can fail returns a `Result`.
* **`substr` is `[from, end)`, and the docs now say so.** The manual described
  it as `(from, len)` while the runtime and the rest of the language treat the
  second argument as an end index — `s.substr(a, b)` next to `[a, b)` array
  slicing in the same page. The signature is unchanged; the documentation was
  wrong, and code written against the wrong doc silently took a short slice.
* **A choice owns the strings in its payload.** Constructing a variant copies
  the string in, and freeing the choice frees it, so a variant can be built from
  a temporary without either leaking it or sharing a buffer that `+=` may grow
  underneath it.
* **Fixed: use-after-free on `return <call with a temporary>`.** The return path
  released its temporaries *before* assigning the result, so
  `return ok(s.substr(0, n))` handed back a pointer into freed memory. It showed
  up as `flowerzzz: out of memory`, because the freed struct's length field
  became a garbage size to allocate. The value is now computed first and the
  temporaries released after it.
* **`_name` silences the unused warning.** A leading underscore says "on
  purpose", so match bindings and parameters that exist only for the shape of
  the pattern stop warning.

## 4.2.0 — three ways round a loop, and horseback as a verb

* **`for` — the loop from C.** `for (exists int i = 0; i < n; i = i + 1) { ... }`
  for when the counter does more than walk a list. The three slots are
  `init; cond; step` and any of them may be empty, so `for (; read_more(); )` is
  a `while` spelled long. The condition must be a `bool`. The counter lives in a
  scope of its own, so it does not escape the loop, and because every variable in
  a procedure compiles to one C name, shadowing an outer name is a compile error
  with a helpful message rather than a C error. `continue` runs the step before
  the next test, so a `for` loop cannot spin forever from a skipped increment.
  `break` and `defer` unwind exactly as they do in `forall`.
* **`range(a, b, step)`.** A third argument is added to the counter each pass. A
  positive step counts up while the counter is below the bound; a negative step
  counts down while it is above; a step of `0` aborts at run time with the source
  line. The result is an ordinary `int[]`, so a stepped range can be stored,
  indexed and freed. `range(a, b)` is unchanged and still counts by one.
* **`horseback` is a function as well as a keyword.** `horseback(proc, args)`
  builds the job, starts it, and returns the handle — the work begins now and the
  result is collected later, which is the keyword form plus the handle.
  `horseback(t)` starts a task you built earlier, the same thing as `send_off(t)`.
  As a statement, `horseback(proc, args);` is fire-and-forget, exactly like
  `horseback proc(args);`. The procedure is named, not called:
  `horseback(work, 9)`, never `horseback(work(9))`.
* **New tests.** `t_for`, `t_forstep`, `t_horsefn` — 174 passing.
* **Docs.** `man fz` gains the `for` loop, the stepped `range` and the function
  form of `horseback`; `fz search` indexes `for` and the new signatures.

## 4.1.0 — tasks you hold

`horseback` meant two things at once: build the job and start it. Those are now
separate, so a task can exist before it runs.

* **A task that is built but not started.** A plain call on the right of
  `exists task` builds the job and stops there — `exists task t = work(x);`
  copies the arguments and queues nothing. `task f(x)` is the same thing as an
  expression, so a `task[]` can hold jobs that are all still waiting to go.
  `horseback` keeps its old meaning: it *sends*. Statement form still fires and
  forgets; expression form still starts at once.
* **`send_off(t)` / `t.send_off()`** starts a task that was built and never
  sent. Sending twice aborts — a second send is a scheduling bug, not a no-op.
* **`is_done(t)` / `t.is_done()`** reports whether a sent task has finished.
  It peeks the flag under the task's mutex, so it is a hint, not a barrier.
* **`wait(t)` starts an unsent task first.** Asking for the result implies
  wanting it run, so lazy is a decision about *when* to spend the cores, never a
  way to lose work.
* **Dropping an unsent task does not run it.** The job is freed with the
  arguments copied into it; `free(jobs)` on an array of unsent tasks discards
  them. A task's arguments are freed exactly once, whether it ran or not.
* **`wait_any(tasks)`** — the fan-in primitive. It blocks until some element of
  a `task[]` has finished and returns that index; `-1` once every handle has
  been waited on, which is how a fan-in loop ends. `wait_any(a, b)` over
  separate handles returns 0 or 1. Unlike `wait`, it reports whichever job
  really finished first, so one slow task does not hold up the results behind
  it. It never launches anything: a task that was never sent off makes it abort
  rather than spin forever, and it does not cancel the tasks you did not
  collect.
* **`remove(i)` returns what it took out**, on every array, and shifts the rest
  down. `remove_at` is the same procedure under its old name.
* `free()` now accepts a task handle taken out of a `task[]`.

## 4.0.0 — blacksmith: the GPU

`horseback` puts a procedure on a thread pool. `blacksmith` puts the same
procedure on the graphics card — same principle, same simplicity. You write the
procedure once, and `forge` runs it once per element, all at once.

- **`metal`** is a new type: a block of memory on the GPU. It is an owned value,
  so `free` releases it, the leak report counts it, and `metal[]` behaves
  exactly like `task[]` — `exists metal[] anvil = [];` and push whatever you
  forge.
- **`metal_of(arr)`** uploads an `int[]`, `int64[]` or `float[]`. The element
  kind travels with the metal, so the download knows what to expect.
- **`forge(proc, m, ...)`** runs your procedure elementwise and returns a new
  metal. The element type comes from the procedure's own signature, so it never
  has to be stated: `proc half(float x) -> float` is a float kernel. Two metals
  in, one out, works the same way.
- **`thaw(m)`** downloads as whatever array the destination declares;
  `thaw_int`, `thaw_i64` and `thaw_float` name it outright.
- **`metal_len(m)`**, **`metal_device()`** — element count, and the card's name
  or the reason there isn't one.

The procedure is compiled twice: once for the host, once as OpenCL C. That
second copy is arithmetic only — `+ - * / %`, comparisons, `if`, `while`, calls
to other procedures you wrote, and the float helpers. Reaching for a string, a
map, a skeleton or `print` is a **compile error**, not a runtime surprise.

Two deliberate limits, both from the driver rather than the language:

- A float metal is **32-bit on the device**; consumer cards have no fp64. Values
  widen back on the way out.
- `int64` division and `%` inside a kernel are **refused at compile time**.
  Intel's shader compiler miscompiles 64-bit divide — silently returning `0`, or
  killing the driver with an internal error. Multiplication, addition and
  comparison of `int64` are fine.

`fz` does not link against libOpenCL. The ICD loader is `dlopen`ed the first
time a program actually forges something, so a machine with no driver still
builds and runs every program that never mentions the GPU.

Measured on an Arc A750, 2,000,000 elements of a 2,000-iteration integer loop,
all three producing the identical checksum: one core 11.3 s, `horseback` on 8
threads 1.22 s, `forge` 0.043 s.

165 tests pass, `fzide --selfcheck` ok (34 cases).

## 3.9.8 — `:search`, the language index without leaving the editor

`fz search` was only reachable from a shell. Now the editor can call it.

- **`:search QUERY`** (also `:s QUERY`) runs `fz search` and drops the result
  into the output pane, F4 to close. No query shows the type index.
- `K` still shows the docs passage for the word under the cursor — `:search`
  is the "I don't know what it's called" version.

156 tests pass, `fzide --selfcheck` ok (34 cases).

## 3.9.7 — a real register, and vim's visual keys

Paste existed but was a lie: `p` inserted one line and ignored whether you had
yanked characters or lines. The register now knows its shape, and the keys
behave like vim's.

- **`p` / `P`** paste *after* / *before*. Linewise yanks insert whole lines
  below/above; charwise yanks insert into the line at the cursor. Multi-line
  charwise yanks split the line properly.
- **`x` cuts** into the register instead of deleting silently — so `xp` swaps
  two characters, like it should. Takes a count (`3x`). **`X`** cuts backwards.
- **`dd`, `yy`, `cc`** go through the register too, with counts (`2dd`). `D`
  and `C` delete to end of line, `C` leaves you in insert mode.
- **Operators take motions**: `dw`, `d$`, `dG`, `dj`, `yw`, `cw`, `cj` — the
  range is computed from the motion, charwise for h/l/w/b/e/0/^/$, linewise
  for j/k/G.
- **`v` is charwise visual**, `V` is linewise visual, and the status bar says
  which. `d`/`x` cut, `y` yanks, `c` changes, `p` replaces the selection,
  `>`/`<` indent, `o` swaps the two ends, `Esc` leaves.
- **Selection is drawn** character by character in charwise mode (previously
  only whole lines highlighted).
- Cursor lands at the start of the selection after a visual yank, as in vim.
- Arrow keys now also work when a terminal sends raw `ESC [ A`-style
  sequences, not just application-mode keypad codes.

156 tests pass, `fzide --selfcheck` ok (34 cases).

## 3.9.6 — real visual mode, arrows in normal mode, tab width

Three things that made fzide feel broken:

- **Arrow keys work in NORMAL and VISUAL mode.** They used to be swallowed
  (only insert mode understood them), which read as "the cursor only moves in
  insert mode". Up/Down/Left/Right/Home/End now map to k/j/h/l/0/$.
- **VISUAL line mode is real.** `V` enters it (status bar says VISUAL),
  motions extend the selection, `d`/`x` delete the range, `y` yanks it, `>`
  and `<` indent/outdent the range, `Esc` leaves. It is a proper mode now,
  not a hidden flag.
- **Tabs render at a real width (4 columns)** instead of one space, so
  tab-indented code stops looking like one space per level. Cursor position
  tracks tab stops correctly.
- **`:fmt` takes formatter flags.** `:fmt --spaces 2`, `:fmt --spaces 4`,
  `:fmt --tabs` all work and still save + reload the buffer. A `.fzfmt` file
  in the project (or any parent dir) sets it once — `spaces 2`, `spaces=4`,
  or a bare `4`, or `tab`.

156 tests pass, `fzide --selfcheck` ok (34 cases).

## 3.9.5 — `:fmt` inside the editor

Formatting a file used to mean leaving fzide: `:!fz fmt file.fz` ran the
formatter, but `:!` only shows output in the panel — it never reloads the
buffer, so the screen stopped matching the saved file, and there was no `:e!`
to re-read it.

- **`:fmt`** saves the buffer if dirty, runs `fz fmt` on the real file, then
  re-reads it and replaces the buffer contents in place. The screen and disk
  agree again, and the cursor stays on the same line (clamped if the file
  shrank).
- **Undoable.** Formatting pushes an undo snapshot, so `u` restores your
  unformatted text.
- **`:fmt other.fz`** formats a file without touching the current buffer;
  `:format` is an alias.
- Status line reports `formatted NAME (N lines)` or `already tidy - NAME`. A
  real formatter failure opens the output panel with the error instead of
  silently doing nothing.
- Help screen and `:fmt` hint updated.

## 3.9.4 — completion you can actually see

3.9.3 restored fzide and wired its completion to the compiler's vocabulary, but
the menu only appeared on an explicit `Ctrl-N`. If you just typed, nothing came
up — which is why it still felt broken.

- **Auto-popup.** The candidate menu now appears on its own as you type an
  identifier (two letters is enough). Your text is left exactly as typed; keep
  typing to narrow, `Tab`/`Enter` to accept, `Esc` to dismiss.
- **`Ctrl-Space`** opens the menu on demand, in insert *or* normal mode.
- Auto mode never rewrites the line until you accept, so it cannot mangle what
  you typed. `auto_complete = False` restores explicit-only behaviour.
- **Menu navigation.** While the completion menu is open, arrow keys move the
  selection (↑/↓) and the cursor never leaves its spot; ←/→ do nothing. `Esc`
  closes the menu, `Tab` commits the highlighted word. No live preview — the
  line stays as you typed it until you commit.
- **Completion is Ctrl-Space only.** The menu no longer pops up as you type,
  so `(` `)` and spaces never trigger a rewrite. Press `Ctrl-Space` when you
  want it; `Tab`/`Enter` accept, `Esc` cancels.
- **Space never accepts.** Typing a space dismisses the menu and inserts the
  space — no more silently committing a candidate. (`Tab`/`Enter` still accept;
  other punctuation still completes-and-inserts.)
- `fzide` on `PATH` is refreshed: run `make install` (or re-run from the
  checkout) to get the new build — the previous install predates the fix.

## 3.9.3 — fzide comes home, with live completion

The bundled editor, `editor/fzide`, is back in the repository (it had drifted
out of git and rotted against the 3.9 language). It ships in the source tarball
again and `make install` puts `fzide` on `PATH` next to `fz`.

Its completion used to be hard-coded, so it never knew about `int64`, `task`,
`pool_threads`, `use`, or any library procedure. That is fixed at the root: the
compiler now answers a new flag,

- **`fz --vocab`** — prints the language vocabulary as JSON: every keyword,
  type, builtin, and the public names of all 18 libraries.

fzide runs it at startup and folds the result into its completion tables, so the
editor can never drift from the compiler again. `to_in` now offers `to_int` and
`to_int64`; `Jso` offers `Json`; library procedures like `strx`'s `center` and
`strip_prefix` complete too. If `fz` is not found, fzide falls back to an
embedded vocabulary so it still works.

The tarball and `make install` include the editor; `make test` still runs its
34-case selfcheck.

## 3.9.2 — a leash for the thread pool

`--threads N` used to be half-wired: it only set `FZ_THREADS` in the compiler's
own environment, so it worked under `--run` and vanished the moment you compiled
a binary to run later. Now it bakes a default into the generated C.

The pool size follows one precedence chain, highest first:

1. **`FZ_THREADS`** in the environment — retune a shipped binary without a rebuild.
2. **`--threads N`** at build time — compiled in as `FZ_DEFAULT_THREADS`.
3. **One worker per online core** — the fallback.

New builtin **`pool_threads() -> int`** reports the size before the pool starts
(previously the runtime's accessor returned 0 until the first `horseback`), so a
program can size its work up front: `exists int chunks = pool_threads() * 4;`.

`fz --threads 4 app.fz && FZ_THREADS=8 ./app` builds a 4-thread default that an
8-thread environment overrides.

# Changelog

## 3.9.1 — int64 conversions

- **`to_int64(x)`** — the way into the 64-bit range. Takes an `int`, `int64`,
  `float` (truncates toward zero), or `string` (parses it); yields `int64`.
  Float conversion aborts on NaN or out-of-range values; string conversion
  aborts on a non-numeric string.
- **`to_int(int64)`** now works — narrows back to `int`, wrapping like C `int`
  (5000000000 → 705032704).
- **`to_float(int64)`** now works — widens a 64-bit integer to `double`.
- Only the *narrowing* directions must be written out; `int → int64` still
  widens automatically.

New tests: `t_conv`, `e_i64conv`. Suite: 153 passing.

## 3.9.0 — the int64 type

`int` is a C `int` (32-bit), so it wraps at 2,147,483,647. This release adds a
real 64-bit signed integer, `int64`, backed by C `long long`, so counters can
reach the quintillions: the range is -9,223,372,036,854,775,808 to
9,223,372,036,854,775,807 (~9.22 quintillion).

- **A new numeric type `int64`.** It is a peer of `int` in the type system and
  sits in the widening lattice between `int` and `float`: `int -> int64 -> float`.
  An `int` widens automatically into an `int64` anywhere (assignment, argument,
  array literal element, `+=`, `return`), but `int64` never narrows to `int` —
  that is a compile error, same rule `float` already follows.
- **Literals.** An integer literal too big for 32 bits is typed `int64`
  automatically; `2147483648` is an `int64`, `2147483647` is an `int`. A literal
  past 2^63-1 is a compile error ("does not fit in int64").
- **Overflow wraps silently**, exactly like `int` — no runtime trap. `9223372036854775807 + 1`
  gives -9223372036854775808.
- **Arithmetic and comparison** work across mixed `int`/`int64`/`float` operands.
  Division and modulo use 64-bit guards (`fz_i64div`/`fz_i64mod`) that abort on /0.
- **`int64[]` arrays** with the full method set: `push`, `pop`, `insert`, `remove`,
  `len`, `sort`, `sum`, `avg`, `min`, `max`, `contains`/`has`, `find`, `first`,
  `last`, `count`, `slice`, `concat`, `copy`, `fill`, `reverse`, `clear`, `unique`,
  `shuffle`, `binary_search`. Indexing, `forall` iteration and copying all track
  the element type.
- **Printing, `to_string`, and string concatenation** (`"x=" + to_string(n)`,
  `"n=" + n`) all format `int64` with `%lld`.

New tests: `t_i64`, `t_i64arr`, `e_i64lit`. Suite: 151 passing.

## 3.8.9 — tasks in arrays

A `horseback` expression is now a first-class value, so tasks can be gathered in
a `task[]` array and waited on later, in a loop:

```
overt square(int n) : int { return n * n; }

exists task[] jobs = [];
forall i in range(0, 4) { jobs.push(horseback square(i)); }

exists int[] results = [];
forall t in jobs { results.push(wait(t)); }
println(results.len);       // 4
```

Each job's per-call-site struct is wrapped in a small uniform handle carrying a
boxed wait and a drop, so an array holds tasks of one result type and `wait(t)`
yields that type directly. The element type tracks the result type: an array of
`int` jobs is a distinct type from an array of `string` jobs, and mixing them is
a compile error. Waiting through the array marks the handle consumed, so freeing
the array afterwards frees only the wrappers and never a task twice; freeing a
`task[]` that still holds unwaited jobs blocks until they finish, then discards
their results.

`task` also gained the ability to be written as an array element type at all
(`task[]`), which previously did not parse.

## 3.8.5 — nested traits & choices, and generic methods

A `trait` or `choice` can now be declared **inside a skeleton body**, where it
is encapsulated in that skeleton. It must be `hermetic`, and only that
skeleton's own methods can name it — the dotted internal name is unspellable in
source, so nothing outside can reach it.

```
overt skeleton Calc {
        hermetic choice Op { Add(int a, int b); Mul(int a, int b); }
        overt Calc() { }
        overt combine(int x, int y, bool plus) : int {
                exists Op o = Op.Add(x, y);
                if (!plus) { o = Op.Mul(x, y); }
                match (o) {
                        Add(a, b) => { return a + b; }
                        Mul(a, b) => { return a * b; }
                }
                return 0;
        }
}
```

* A nested type shadows a top-level type of the same simple name inside its
  skeleton (the standard-library shadowing rule, extended to declarations).
* An `overt` nested declaration is rejected: an encapsulated type that you
  wanted to share belongs at the top level, and flowerzzz has no qualified
  name syntax to reach it anyway.
* An `overt` method or field may not mention a nested hermetic type in its
  signature — that would hand the caller a value it cannot name, so it is a
  compile error (`exposes hermetic trait/choice ...`).

To make a nested **trait** actually useful, methods with a `trait` parameter
are now **monomorphised**, the way generic procedures already were. A method
`apply(Step s)` called with a `Token` produces `Skel_apply__Token`, whose body
sees the real skeleton, so `s.step()` resolves to a direct call. This also
fixes the older limitation where a method taking a trait could not be called
with a concrete skeleton at all.

Internals: type names that reach C are now sanitised through `cname()`, so a
dotted nested name (`Calc.Op`) becomes a valid identifier (`FzCalc_Op`).

Tests: `t_nested_choice`, `t_nested_trait`, `t_generic_method` (positive) and
`e_nested_overt`, `e_nested_novis`, `e_nested_scope`, `e_nested_leak_method`
(rejections). 145 tests pass.


## 3.8.0 — `whory` is now `overt`

The public-visibility keyword is renamed. Nothing else about it changes: it
still means "any file that uses this one may call it", it is still the
opposite of `hermetic`, and it still goes before a procedure, a skeleton, a
field, or a constructor.

```diff
-whory add(int a): int { ... }
+overt add(int a): int { ... }
```

Every diagnostic that names the keyword names the new one, and the help text
now reads `overt` / `hermetic` in pairs. `fz search`'s builtin index was
regenerated, so `fz search overt` finds the visibility rules and `fz search
whory` finds nothing.

This is a hard rename — there is no alias and no deprecation window. Existing
`.fz` sources need the five characters changed; every example, test, library
and assignment in this repository has been updated, and the test suite passes
unchanged against the new spelling.

## 3.7.0 — pick your C compiler

Building a program was always `gcc`. That is the right default: it optimises,
it warns, and it is on every machine. It is also, under an interpreter, the
single slowest part of `fz --run`.

`gcc`'s cost is its driver. `cc1` is a 30 MB binary; starting it and parsing
the 2049-line runtime header accounts for about 60 ms of an 84 ms build, before
a single instruction of the user's program is considered. `tcc` is a 400 KB
binary that links the same program in about 5 ms.

So the compiler is now selectable:

```sh
fz --cc tcc --run app.fz     # explicit
fz --tcc --run app.fz        # shorthand, new in this release
FZ_CC=tcc fz --run app.fz    # environment
fz --run app.fz              # gcc, unchanged
```

Precedence is `--cc` > `--tcc` > `$FZ_CC` > `gcc`, so an explicit `--cc` always
wins if both flags are given.

Two things `tcc` needed to work at all:

- Its CRT search path is baked in at configure time as Debian's
  `/usr/lib/i386-linux-gnu`, which Alpine does not have. The crt objects are
  installed there too.
- Its default `-dynamic-linker` is glibc's `/lib/ld-linux.so.2`. On a musl
  system the binary links but will not exec, so the musl loader path is
  detected and passed explicitly.

`tcc` has no `__atomic` builtins and no `<stdatomic.h>` memory-order constants.
`runtime/fz_runtime.h` now defines them under `__TINYC__`; every call site is a
relaxed counter already serialised by the allocator's mutex, so plain
read-modify-write is correct. The `gcc` path is untouched.

`tcc` does not optimise. It is for fast iteration and for constrained
environments, not for shipping: a compute-heavy program wants
`fz --opt 3`. Output is identical either way — verified byte-for-byte against
`gcc` on the example suite.

## 3.6.0 — maps are no longer pointer-sized

`FzMapSlot` stored floats in a `long`, and it worked everywhere the compiler
had ever been built: x86_64 Linux, where `long` is eight bytes. On a 32-bit
target it did not work. It did not even compile.

```
fz_runtime.h:1182:1: error: static assertion failed: "map stores floats in a long"
 1182 | _Static_assert(sizeof(double) == sizeof(long), "map stores floats in a long");
```

The static assertion was doing its job — that is what it was for. Behind it
were three real defects, all of which would have produced wrong answers rather
than errors if the assertion had not been there:

- `fz_f2l()` and `fz_l2f()` `memcpy`'d `sizeof(long)` bytes. On i386 that is
  four bytes of an eight-byte `double`, so every float put into a map was
  silently truncated to its low half and read back as garbage.
- `unsigned long hash` truncated the splitmix64 and FNV-1a constants, which is
  where the second half of the diagnostic came from:

  ```
  warning: conversion from 'long long unsigned int' to 'long unsigned int'
           changes value from '1469598103934665603' to '1939669891'
  ```

  A hash that has lost its top 32 bits still distributes, just badly, so this
  degrades quietly into long probe chains instead of failing.
- The generated accessors `fz_map_get_i_i`, `fz_map_get_s_i`, `fz_map_set_i_i`
  and `fz_map_set_s_i` all spoke in `long`.

The fix is to stop letting the map's storage depend on the width of a pointer.
`long long` is eight bytes on both LP64 and ILP32, so the bit-cast of a
`double` is now well defined on every target: `hash` and `ival` became
`unsigned long long` and `long long`, the hash constants gained `ULL`, and the
four accessors followed. Integer *keys* stay `long` — they were never the
problem, and widening them would only bloat every slot.

```fz
exists map[string, float] m;
m["pi"] = 3.14159;
println(m["pi"]);          // 3.14159 — on i386 as well as x86_64
```

Verified on a real `i586-alpine-linux-musl` toolchain, not just reasoned about:
`3.14159`, `2.71828`, `-0.5`, a missing key returning `0`, and `1.0 / 3.0`
round-tripping to `0.333333333333333`.

## 3.5.0 — diagnostics that say what to write

The compiler already had codes and carets. What it did not have was the part
that actually saves time: **the fix**. Every diagnostic now carries `= help:`
lines with the code to type instead, and `= note:` lines for why the rule exists.

```
error[FZ0002]: there exists no 'countt' here
  --> demo.fz:3:1
   |
 3 |   countt = 5;
   |   ^^^^^^ not found in this scope
   = help: did you mean 'count'?
   = help: to create it here, write `exists <type> countt = ...;`
   = note: a name is visible from the line that declares it onward, and only
           inside the block that declares it
fz: for more about this, try `fz --explain FZ0002`
```

**Suggestions.** Unknown names are matched against what is actually in scope —
locals outward, then procedures, skeletons, choices, traits and the builtins —
with `difflib` for typos and a prefix pass for half-typed names (`pri` finds
`println`). Same for fields, skeleton procedures, skeletons themselves, and
array/string/map methods. One candidate reads `did you mean 'name'?`, two read
`'a' or 'b'`.

**The headline case.** `int x = 5;` is the first mistake anyone makes in this
language, and it used to say `unexpected 'int'`. It now says:

```
error[FZ0001]: a declaration needs `exists` before the type
  --> demo.fz:2:3
   |
 2 |   int x = 5;
   |   ^^^ missing `exists`
   = help: write `exists int x = ...;`
```

**Signatures, not counts.** An arity error prints the signature that did not
match (`the signature is 'add(int a, int b): int'`) and underlines the callee.
A skeleton that fails a trait lists every reason — missing procedure, wrong
parameters, wrong return type, hermetic where it must be overt — instead of only
the first one it tripped over.

**Warnings run on every compile.** The audit pass is no longer `--audit`-only.
It reports unused variables and parameters, statements after `return`/`break`/
`continue`, names that shadow an outer one, owned results thrown away instead of
freed, and hermetic procedures nothing in their own skeleton calls. Each carries
the same `= help:` treatment. `-W`/`--no-warn` silences them; `--audit` adds a
count.

**`fz --explain CODE`** prints the long form of a code, in the shape
`rustc --explain` uses, and accepts a bare number (`--explain 3` = `FZ0003`).

Two real bugs surfaced while building this:

- **The audit pass reset its scope stack per block**, so an `if` body could not
  see — or be reported as shadowing — anything declared outside it, and a name
  read only inside a `horseback` or `wait` expression looked unused. It now
  pushes a scope, and unknown expression/statement kinds are walked generically
  rather than skipped.
- **Two `exists` of one name in one block emitted C that would not compile.**
  `exists string s = "a"; exists string s = "b";` produced two declarations of
  `v_s`. That is now an error that names the first declaration's line, instead
  of a C compiler error about redeclaration.

Also fixed: carets are placed after tab expansion, so a tab-indented file
underlines the right column; `if n {` now says conditions go in parentheses
instead of suggesting `f x` should be `f(x)`; `--explain` and `-W` added to
`man fz(1)`, and the DIAGNOSTICS section rewritten for the new format.

Tests: 134, including 31 new diagnostics cases that assert on message text,
caret labels, help lines and warning behaviour.

## 3.4.0 — the ownership section stops lying, and the byte/string gaps close

The "Ownership rules these libraries assume" section of the README documented
four traps. Checked against the actual compiler, **none of them reproduce** —
they were fixed during 2.9 and the README never caught up. So the headline of
this release is honesty: the docs now describe what the compiler really does.

```fz
// these were documented as footguns; all four are safe since 2.9
free(s); s = other;      // free() nulls s, then s takes a copy -- no double free
out.push(cur);           // push copies; later changes to cur don't touch the array
string c = s[i];         // s[i] is an owned one-byte string -- free it
return my.key[i];        // + copies its operands, so the buffer survives
```

The README ownership section and the `fzlib(7)` "Concatenation consumes its
operands" rule are rewritten to state the real guarantees.

Real additions this release, the gaps the docs had been papering over:

- **Byte access.** `s.byte_at(i)` returns the raw byte at `i` as an `int`
  0-255 with no allocation; `s.bytes()` returns the whole string as an `int[]`;
  `char(n)` builds a one-byte string from a value 0-255. Base64, hashing and
  binary formats are byte work, not character work, and now they can be written
  without abusing `substr`.
- **`string[]` sorting and search.** `arr.sort()` now accepts `string[]` as
  well as `int[]`/`float[]`, and `arr.binary_search(key)` accepts a sorted
  `string[]`. The runtime gained `fz_strarr_sort` and `fz_strarr_bsearch`,
  insertion sort and binary search over `fz_str_compare`.
- **`old(x)` in `ensure`.** A postcondition can now name a parameter's value on
  entry, so a procedure can state the change it made:
  `ensure result == old(balance) + amount;`. Restricted to parameters — a local
  has no entry value.
- **`--asan`.** Build with `-fsanitize=address,undefined`, frame pointers and
  debug symbols, so a heap overflow, use-after-free or signed overflow is
  reported at the point it happens with a source line, instead of quietly
  corrupting the allocation registry.

Tests: `t_bytes`, `t_strsort`, `t_old` added; the suite is 106 tests.

## 3.3.0 — visibility is mandatory, and hermetic skeletons are real

Every skeleton and every top-level procedure now says whether it is `overt` or
`hermetic`, and every member of a skeleton says so too. Leaving the word off is
a compile error.

```fz
overt skeleton Dog {
    hermetic int age;        // sealed: only Dog's own procedures
    overt string name;       // open
    overt Dog(string n) { my.name = n; my.age = 0; }
    hermetic bump() : void { my.age = my.age + 1; }
    overt to_string() : string { return my.name; }
}
overt main() { ... }
```

The old defaults were opposite each other — fields were hermetic unless marked,
procedures overt unless marked — so the same silence meant two different things
depending on where you were standing. Now silence is never legal, and the word
is always there to read.

`hermetic` on a **skeleton** is a new meaning, not the old field one: a hermetic
skeleton can only be named by code in its own file. A file that `use`s yours
cannot see it. This is what the field meaning always implied — the type was
sealed but the name was not.

Three consequences the compiler now enforces:

- **A constructor cannot be hermetic.** Its only call site is `new`, which is
  always outside the skeleton, so a hermetic constructor is a type nobody could
  ever build. The error says to say `overt`.
- **`to_string` cannot be hermetic.** `print`, `println` and `to_string(x)` all
  call it from outside.
- **A overt declaration cannot expose a hermetic skeleton** in its parameters,
  return type or field type. Another file could call it and still not be
  allowed to name the type. Caught where the signature is written, not at the
  stranger's call site.

`fz --audit` now also reports a hermetic procedure that no other member of its
skeleton calls: only its own body could reach it, so it can never run.

Everything in `lib/`, `examples/`, `tests/` and the playground samples was
migrated with the old defaults preserved, so behaviour is unchanged. This is a
breaking syntax change: existing sources need the words added.

### Also fixed: `lib/jsonx.fz` leaked on every parse

The parser leaked the key and value strings it pushed into the arena (`push`
copies, so the temporary was never freed), the two lookahead substrings in
`parseValue`, and the scratch strings in `parse_real`. It also overwrote the
constructor's `""` copies in `parse` without freeing them. `{"a":1}` leaked two
allocations; now a parsed document frees clean. `tests/t_jsonx.fz` guards it.

Two more pre-existing bugs in the same file, fixed here:

- `Json.emit` leaked on every call. It returned `out + "]"` / `o + "}"`, and
  `+` copies rather than consumes, so the accumulated buffer was never freed.
  Both returns now build the result, free the buffer, and return the result.
- `Json.asString` returned `""` for every node that was not a string. Floats,
  booleans and null now render - `1.5`, `true`, `null` - via `num_text`, which
  itself was leaking its fraction text and its sign-stripped buffer.

`tests/t_jsonx.fz` now round-trips a mixed document through parse, asString
and emit, and fails on any leak report.

### And the README still said 3.0.0

Its own version line was two releases stale. Corrected to 3.3.0.

## 3.2.0 — `to_int` is the mirror of `to_string`

`to_string(x)` has always taken an int, a bool, a float or a string. `to_int`
only took a float, so turning a string into an int meant remembering that a
*method* `s.to_int()` existed while the free function of the same name refused
you. That asymmetry was the bug: same name, same job, one of them worked.

`to_int` now accepts a float or a string.

```fz
to_int(3.9)      // 3
to_int("42")     // 42
to_int("  -12 ") // -12
```

A string that is not a whole number still aborts rather than guessing, and the
compile error for any other type now says what to do instead of only what is
wrong (`must be float or string, not bool - for a string write s.to_int()`).

Also fixed in the runtime: `fz_str_to_int` rejected trailing whitespace.
`strtol` skips leading blanks, so `"  12"` parsed and `"12  "` did not — the
trailing check was `*end != 0` with no skip. Both ends are now ignored.

New test `t_toint`. `make test` 91/91.

## 3.1.0 — indent is a choice, and the docs stop lying

**`fz fmt` indent is now configurable.** One tab per level is still the default,
but taste differs and a formatter that can only express one taste is a formatter
you stop running.

* `fz fmt --tabs file.fz` — force tabs
* `fz fmt --spaces=4 file.fz` — or `--spaces 4`; range 1 to 16
* a `.fzfmt` file in the file's directory or any parent, holding `tab`, `tabs`,
  `spaces 4`, `spaces=4` or a bare `4`

An explicit flag always beats the config file. An unrecognised line in `.fzfmt`
is ignored rather than fatal, because a typo in a style file should not stop you
working. Tests: `fmt_spaces_flag`, `fmt_fzfmt_config`, `fmt_flag_beats_config`.

**The editor is out of the repository.** `editor/` is now untracked and ignored,
along with `assignments/` and `playground/`. They remain on the author's disk;
git does not see them. This is not cosmetic — `make install` installed
`editor/fzide` and `make test` ran `editor/fzide --selfcheck`, so on a fresh
clone without that directory both targets failed. Both are now guarded and skip
the editor cleanly when it is absent. Verified against an actual fresh clone.

**README rewritten for accuracy.** Every falsifiable claim was checked against
the compiler rather than carried forward:

* the `fz search --audit` totals were stale (36/279/196) — actual is
  **55 builtins, 295 library procedures, 227 documented names**
* the test count said 44; it is 90
* `lib/gfx.fz` and `lib/nnx.fz` existed but were not listed; the layout section
  now lists all 18 libraries
* the layout listed `playground/` and the editor as part of the repo — they are
  not
* the formatter section documented the tab default but not the new flags
* every code block in the README was extracted and compiled; the only three that
  fail are deliberate fragments that need a `main()` or a `use` line, and each
  compiles once given the context the surrounding prose supplies

`make test` 90/90.

## 3.0.0 — `fz fmt`

The first quality-of-life release, and the first thing here that is not a
language change.

**`fz fmt`** formats source to the style actually used in hand-written
flowerzzz, measured from the author's own files rather than invented: one tab
per level, K&R braces, `name(args) : type {` with a space on both sides of the
colon, `if (cond) {` but `println(x);`, `defer { free(x); }` kept on one line,
binary operators spaced and `.member` / `[i]` tight. `--check` exits 1 if
anything would change; `--diff` shows the diff and writes nothing; a directory
argument is walked.

**It is a normaliser, not a re-flowing formatter.** It fixes indentation,
operator spacing and blank-line hygiene and leaves every statement on the line
the author put it on. This is forced by a real constraint: the lexer discards
comments, so an AST pass would delete every `//` note in the file. Formatting
your code by deleting your comments is not a trade worth making.

**Three bugs found and fixed while building it**, each caught by a test:

1. `/* */` was only recognised at the start of a line, so a trailing
   `println(x); /* 21 */` became `/ * 21 * /` and stopped compiling. Block
   comments are now atomic tokens with carry state, and the body of a
   multi-line comment is passed through verbatim.
2. That mangled `/` was in the binary-operator set, so the *following* line was
   misread as a continuation and got a phantom extra indent.
3. `}` hugged a preceding `;`, turning `defer { free(x); }` into
   `defer { free(x);}`.

**Also fixed — a destructive one.** A file with a double extension has a stem
that is itself a source file: `splitext('notes.fz.bak')` is `('notes.fz',
'.bak')`, so compiling the backup wrote the binary straight onto `notes.fz`
and destroyed the source. The compiler now refuses when the derived output path
already holds something that is not a previous ELF build, and tells you to pass
`-o NAME`. Test: `guard_no_source_overwrite`.

**Also fixed:** the man page claimed "No modules; one file in, one file out".
`use` has worked for some time; the limitation is the absence of namespaces, not
of modules. Documentation that understates the language is a bug too.

**Verified:** `format(format(x)) == format(x)`; formatting never changes what a
program prints; the formatter's output on the author's `gayme2.fz` is
byte-identical to what she wrote by hand, which is the only test of a house
style that means anything.

The whole `examples/`, `lib/` and `tests/` tree was reformatted from 4-space to
tab indent. `make test` 85/85 (+3: `fmt_style`, `fmt_idempotent`,
`fmt_preserves_meaning`).

## 2.10.1 — empty arrays

`exists string[] xs = [];` now compiles. It used to be an error — *"cannot tell
what type an empty [] is"* — because the literal had no element to read a type
off, so the only way to get an empty array was `[""]` followed by `.clear()`.

**Context supplies the type.** `expr()` grew an optional `want` argument, the
type the surrounding code has already committed to, and an empty literal adopts
it. Four places pass it: an `exists` declaration, an assignment to an existing
variable, an argument at a known parameter, and a `return` at the declared
return type. Everywhere else the old error stands, now worded to say so —
*"give it a value, or declare the type it goes into"*.

**No new syntax.** `[]` is unchanged; only the places that could not answer the
question now can. The empty array is a normal allocation, freed like any other,
and an argument temporary is released at statement end.

Tests: `t_emptyarr` (declaration, `int[]`, reassignment, argument, return,
iteration, no leaks) and `e_emptyarr` (bare `[]` still rejected).
`make test` 82/82.

## 2.10.0 — rounding

`to_int` truncates toward zero, which is one of four things people mean when
they say "round". The other three are now builtins, and they abort on NaN and
on anything that will not fit in an `int` rather than silently wrapping.

**Six new names.** `round(x)` takes the nearer integer with exact halves going
away from zero, so `round(2.5)` is 3 and `round(-2.5)` is -3 — the schoolbook
rule, not the C `lrint` banker's rule. `floor(x)` and `ceil(x)` are the
directional ones and behave on negatives, which is where a hand-rolled
`to_int(x - 1) + 1` usually gets it wrong. `trunc(x)` is `to_int` under a name
that says what it does.

**Two that take a second argument.** `round_to(x, step)` snaps to the nearest
multiple of an int step — grid sizes, frame counts, money in whole units — and
aborts on a zero step. `round_at(x, digits)` rounds to a number of decimal
places but *returns a float*, for when you want 3.14 and not 314. It takes 0 to
15 digits and hands back NaN unchanged.

**Halfway cases are exact by construction.** Each is `floor`-based on the
magnitude, so `round(-2.5)` is -3 rather than -2 and no case falls through to
the round-half-to-even default of the C library.

Tests: `t_round`, twenty assertions covering signs, exact halves, whole numbers
where floor and ceil must agree, a negative step snap, and `digits = 0`.
`make test` is 80 passing. `index.json` regenerated; `fz search --audit` is
clean at 55 builtins.

## 2.9.6 — graphics

The language can open a window. SDL2, opt-in, and the link line is untouched
unless you ask for it.

**`--gfx` is the only flag that links a third-party library.** It defines
`FZ_GFX`, which unmasks a new block at the end of `fz_runtime.h`, and appends
`-lSDL2`. A program that never calls a `gfx_` builtin is still linked against
libm and nothing else. A program that *does* call one without the flag is now
refused at build time, by name, with the fix in the message — instead of
failing later at link with an undefined symbol.

**Thirteen builtins, all of them thin.** `gfx_begin`, `gfx_clear`, `gfx_rect`,
`gfx_pixel`, `gfx_line`, `gfx_present`, `gfx_now`, `gfx_delay`, `gfx_key`,
`gfx_quit`, `gfx_width`, `gfx_height`, `gfx_end`. The canvas is an `int` handle,
not a pointer: no ownership rules were added, it cannot be double-freed, and
`gfx_end` is idempotent. Everything above a rectangle lives in `lib/gfx.fz` as
the `Canvas` skeleton, written in flowerzzz like the other libraries.

**One binary, four backends.** SDL picks its video driver at run time, so the
same build runs on X11, on Wayland natively with no XWayland, on KMSDRM from a
bare console, and on `offscreen` with no display at all. Raw `-lX11` would have
covered exactly one of those and broken input under Wayland.

**The renderer falls back.** It asks for accelerated plus vsync and drops to
software if refused, because KMSDRM and offscreen often offer only software.

Tests: `t_gfx` runs the real code path against `SDL_VIDEODRIVER=offscreen` and
asserts a clean leak report; `e_gfx_nolink` proves the build is refused without
the flag. `fz search --audit` is clean — all thirteen builtins are documented
in the man page with matching signatures.

## 2.9.5 — the man pages, audited against the compiler

Documentation only, plus one real index bug. Every claim below was tested by
compiling it.

**The array table was describing functions that do not exist.** `man fz` listed
`first`, `last`, `slice`, `count`, `concat`, `copy`, `fill`, `unique`,
`shuffle` and `binary_search` as free functions with signatures like
`T first(T[])`. They are methods. Every one of them failed to compile as
written. The table now reads `T a.first()` and includes the methods that were
missing entirely: `push`, `pop`, `insert`, `remove`, `clear`, `reverse`,
`sort`, `contains`, `index_of`, `len`. `min_of`/`max_of` (free) and
`min`/`max` (method) are now distinguished instead of conflated.

**The ownership rules in `man fzlib` were three releases stale.** It said
freeing a variable and then assigning to it is a double free — 2.9.3 made that
safe. It said `a.push(s)` stores an alias — it copies, and freeing `s`
afterwards is fine. It said `s[i]` is a view you must not free — it is an owned
one-character string you must free. All three rewritten, and a fifth rule added
for the one case the compiler catches for you: a skeleton pushed into a
container is moved, and using it afterwards is a compile error.

**`nnx` was missing from `man fzlib` entirely**, as were the module's public
procedures in `fz search`. `man fzlib` also said "thirteen libraries"; there
are seventeen.

**Twenty library procedures had no man entry** and are now listed: `algox`
(`kth_smallest`, `longest_run`, `max_index`, `min_index`, `repeat_val`,
`zip_sum`), `strx` (`chomp`, `count_of`, `is_blank`, `is_lower`, `is_upper`,
`repeat_n`, `pad_left`, `pad_right`), `mathx` (`digit_count`, `reverse_int`,
`is_palindrome_num`), `httpx` (`query`, `url_encode`), `jsonx` (`quote`).

**`args()` and `--threads` were undocumented.** `args()` returns the arguments
without the program name.

**The compiler's own error hints named eight functions that do not exist** —
`getenv`, `exists_file`, `append_file`, `remove_file`, `str`, `len`, `eprint`,
`eprintln`. A typo would have been answered with a suggestion that also fails
to compile. The hint table now holds only real names, and `env` (the actual
spelling) is in it.

**Index bug: signatures that wrap across lines were invisible.** The lib parser
matched a whole declaration on one line, so any procedure whose parameter list
wrapped was silently absent from `fz search` and from the audit. `nn_train_step`
is written that way, which is how it surfaced. The parser now folds an
unbalanced parameter list onto one line. Library procedure count in the index
went from 152 to 279 — those ~127 were there all along, just unsearchable.

Audit clean: 36 builtins, 279 library procedures, 196 man-page names, no
lies in either direction. Suite still 77 passing.

## 2.9.4 — nnx, and a leak in `+=`

`lib/nnx.fz` — a tiny neural network. Neurons, a flat row-major layer, a
2-layer forward pass, hand-written backprop, and `nn_train_xor()` which learns
XOR to ~5e-06 mean loss. No tensor type and no autodiff: every gradient is
spelled out, which is the whole point of the file. `examples/xor.fz` keeps the
weights and prints the trained predictions.

```java
use "../lib/nnx.fz";
seed(7);
exists float loss = nn_train_xor(20000, 4, 4.0);   // ~5e-06
```

Compiler fix found while writing it: `s += to_string(x)` leaked the temporary
on the right-hand side. The compound-assignment emitter called `escape(tmp)`,
which told the statement flush "the container keeps this pointer" — but a
compound assignment only *reads* the value, `fz_concat_ss` copies the bytes.
The temp is now flushed like any other, so string building in a loop is clean:

```java
exists string s = "";
s += to_string(1.5);    // used to leak one string per iteration
```

Also fixed: `man/fz.1` and `man/fzlib.7` still said 2.2.3 in the `.TH` line.

New test `tests/t_nnx.fz`; suite at 77 passing, leak-clean.

## 2.9.3 — free() now forgets the pointer

Assigning to an owned variable releases whatever it was holding. So this
sequence freed the same block twice:

```java
free(buf);
buf = "";      // releases the old value again -> glibc: free(): invalid pointer
```

`free(x)` now emits `x = NULL;` straight after the release, so the implicit
free on the next assignment is a no-op instead of a second free. Both
`fz_str_free` and `fz_strarr_free` already treated NULL as a no-op, so nothing
else had to change. Found while auditing `examples/mandel_ppm.fz`, which
aborted whenever a row ended exactly on a chunk boundary.

Also: `examples/mandel_ppm.fz` now frees its per-row buffer. Assigning a string
literal to a variable allocates a copy, so `buf = ""` inside a loop is an
allocation that has to be released - the example was leaking one string per
row. It is leak-clean now and its output is byte-identical.

## 2.9.2 — the allocation registry stops being a traffic jam

Every allocation is registered so the leak report can be honest, and every
`free` unregistered by walking that registry. One list, one mutex, and an O(n)
scan per free — so tearing down a program that made *n* allocations was O(n²),
and every thread in a `horseback` job queued behind the same lock. The result
was the opposite of what threads are for: the more threads you gave it, the
slower allocation-heavy code ran.

The registry is now 256 buckets chosen by pointer hash, each with its own lock,
so a free walks about a 256th of the list and threads rarely touch the same
bucket. `realloc` moves the node between buckets, never holding two locks at
once. The live and total counters are relaxed atomics rather than mutex-guarded
numbers.

Measured on the tiled Mandelbrot render in `examples/mandel_ppm.fz`, which
allocates a string per pixel: 11.7s → 1.27s at `--threads 4`, with `sys` time
falling from 2.56s to 0.01s. Output is byte-identical and the leak report is
unchanged, ordering aside.

Also in this release: `horseback` inside a job that then called `wait` deadlocked
on a pool with no spare threads (2.9.1), fixed by having a waiting thread run
queued jobs instead of sleeping on them.

## 2.9.0 — horseback, part two: getting the value back

2.8.0 made `horseback` fire-and-forget, which is the safe default but leaves no
way to collect a result. This adds a handle and one blocking verb.

```java
square(int n) : int { return n * n; }

exists task t = horseback square(7);
println(to_string(wait(t)));      // 49
```

`exists task` keeps the handle instead of discarding it; `wait(t)` blocks the
calling thread — and only the calling thread — until the job is done, then
yields the procedure's return type. A task of a `void` procedure is waited on as
a statement, `wait(t);`. The handle is single-use: a second `wait` on it, or
`wait` on something that is not a task, is a compile error, so there is no way to
read a result twice or read a stale one.

The task struct is the job: it holds the copied arguments, a mutex, a condition
variable and the result slot, and the pool hands the worker the same pointer the
waiter later waits on. There is no shared mutable state between jobs, so the
argument-copying rule from 2.8.0 still means no locks in user code and no race to
express.

Handles are not a leak. Every task registers itself; a waited task unlinks before
it is freed, and one that is never waited on is reaped — result and all — once
the queue has drained, before the leak report. That is why an abandoned
`exists task t = horseback shout("hey");` reports zero leaks instead of two
orphaned strings.

### Also in this release

- `fz search` now indexes **keywords**, not just procedures. `fz search
  horseback`, `fz search wait`, `fz search defer` and the rest find the word you
  would actually type, with a one-line meaning, and `fz search task` describes
  the type. Driven by the compiler's own `KEYWORDS` set, so a new keyword is
  indexed the day it is added.
- The `task` type appears in the type table, and `wait`/`task`/`horseback` are
  documented in `man fz.1`.
- Fixed: `fz search` crashed on any entry without a `returns`/`args`/`section`
  key, which keyword entries do not have.

Verified with ThreadSanitizer on the wait path, plus tests for a collected
result, a void task, an abandoned task (leak-free), a double `wait` and `wait`
on a non-task.


## 2.8.0 — horseback: one thread, unless you ask for another

flowerzzz has had no concurrency at all. This adds exactly one word of it, and
nothing else in the language becomes concurrent.

```java
work(int n) : void { println("finished " + to_string(n)); }

println("before");
horseback work(1);
horseback work(2);
println("after");        // prints without waiting for either
```

`horseback` copies the call's arguments into a job and hands it to a pool of
`nproc` workers; whichever worker is free first takes it. `FZ_THREADS=4` or
`--threads 4` caps the pool. The pool is created on the first `horseback`, so a
program that never says the word never starts a thread and never pays for one.

`horseback` is fire-and-forget: there is no handle, and a returned owned value is
freed by the job. At the end of `main` the runtime drains the queue and joins the
workers before printing the leak report, so no job is dropped and the leak count
stays honest.

Arguments are **deep-copied**, never shared. A job cannot see an object the
caller still owns, and two jobs cannot see the same object, so there is no lock
to write in user code and no race to express. The cost is one copy per call.

### Two runtime bugs this exposed

Neither could be left alone once a second thread existed:

- `fz_alloc`, `fz_untrack` and `fz_realloc` walked the global allocation list
  with no lock. Two threads registering an allocation at the same moment
  corrupted the list, and the leak report at exit either lied or crashed. All
  three now take a mutex.
- `print` and `println` wrote to stdout with no lock, so a line from a job could
  land in the middle of another thread's line. Each call now holds an io lock for
  the whole write, and `println` flushes under it.

### Rejected on purpose

- `horseback print("x")` — only procedures you wrote may be sent. Wrap the
  builtin in a one-liner.
- No `await`, no task handle, no shared mutable state. Isolated calls only; the
  point is that the safe thing is the only thing.

Verified with ThreadSanitizer on the string, skeleton and `exec` paths, plus a
200-job allocation stress, all clean.


## 2.7.1 — borrowing, part two: an array element is borrowed as well

2.6.0 taught a getter to hand out a copy and a setter to take its argument
over. It missed the container: reading `xs[i]` or `my.items[i]` returned the
element itself, and everything downstream treated it as freshly owned.

```java
exists string[] words = ["z"];
words.push("a" + "b");
exists string w = words[1];
free(w);          // freed the element
free(words);      // freed it again: "free(): invalid pointer"
```

The same hole made a method that returned an element hand the caller a pointer
the object still owned, which crashed on the second free:

```java
take(i) : Item { return my.slots[i]; }   // used to return the element itself
```

* **An element is a borrow, like a field.** `exists T x = xs[i]`, `x = xs[i]`,
  `my.field = xs[i]`, `xs2.push(xs[i])`, `[xs[i]]` and `return xs[i]` now copy
  the value before handing it to a new owner. A local is still moved rather
  than copied, so nothing that was cheap became expensive.
* **A method that stores its argument copies an element argument** instead of
  marking it moved: `shelf.keep(xs[0])` used to leave both the array and the
  shelf pointing at one `Item`.
* **`-fwrapv` on the gcc line.** `int` is 32-bit two's complement and the
  language says it wraps, but signed overflow is undefined in C, so `-O2` was
  free to assume a hash or an LCG never wrapped. `tests/t_libs.fz`'s
  `state * 1664525` was the visible case under UBSan.
* **Error codes that fell through to FZ0000** now land somewhere sensible:
  `has no` joins FZ0002, so "skeleton 'I' has no procedure 'to_string'" is a
  missing-name error rather than an uncategorised one.

The whole `t_*` corpus now compiles clean under `-fsanitize=address,undefined`.
One new test (`t_borrowelem`); 63 pass.

## 2.7.0 — `fz search`: the language, indexed

You no longer have to remember the standard library or grep roff to find out
what `binary_search` returns.

```bash
fz search             # data types, and how much you can do with each
fz search string      # every method on a string
fz search split       # one entry: signature, meaning, ownership, man section
fz search strx        # one library
fz search -a          # the whole index, A to Z
```

* **`index.json`**, generated by `tools/mkindex.py` at install time. Signatures
  come from the compiler (`STDLIB` plus the method lists it already carries in
  its own error strings); meanings come from `man/` and from the comment above
  every procedure in `lib/*.fz`.
* **`fz search --audit`** compares the two and reports rot: a builtin with no
  man row, a man row for something that does not exist, or a row with the wrong
  return type or argument count. This is the check that would have caught the
  stale `man fz` page from 2.5.0 on its own.
* **A `DOC` table in the compiler** gives every builtin a one-line meaning, so
  a procedure cannot exist without saying what it does. 174 names, none blank.
* **`lib/*.fz` is now parsed as documentation**, including skeleton fields, so
  `fz search randx` lists `next`, `between`, `unit`, `chance` and `fz search
  headers` finds `Resp.headers` instead of reporting a phantom.
* **The man page gained the missing method tables** — 26 string and array
  methods (`substr`, `chars`, `binary_search`, `unique`, `shuffle`, …) were
  implemented but undocumented, plus `exit`, `fmod`, `to_float`, `to_int`.
  Every signature in those tables was verified by compiling a program that
  calls it.

`fz search` is 8 new tests; 62 pass.

## 2.6.0 — borrowing: getters and setters stop freeing what they don't own

A getter that returned a field handed out the field itself, and the caller
freed it. A setter that stored its argument left the caller still owning it,
and the caller freed it too. Both freed memory somebody else was using, so the
next read returned stale data on a lucky machine and crashed on an unlucky one.

* **A procedure that returns a field returns a deep copy.** `return my.slot;`
  now copies. A returned *parameter* does the same — it was previously handed
  back raw, which was a double free waiting to happen.
* **A parameter the body stores is taken over.** `my.slot = it;` moves `it` out
  of the caller, so the call site no longer frees the argument afterwards. The
  analysis runs before codegen and follows chains, so a parameter passed on to
  another storing method is taken over too.
* **Skeletons gain a generated `_copy`** (and `fz_ptrarr_copy_<Skel>`), emitted
  only when the field graph is finite — a self-referential skeleton stays
  move-only rather than recursing forever at run time.
* Containers still move rather than copy, so filling an array with skeletons
  does not silently duplicate a whole object graph.

Found by a getter/setter program that printed the old value after setting a new
one. `tests/t_borrow.fz` locks it down.

## 2.5.0 — to_string: printing a skeleton

`print`, `println` and the builtin `to_string(x)` now accept a skeleton and
dispatch to its own `to_string(): string` — the format belongs to the class,
the way `toString` does in Java.

```fz
skeleton Dog {
    string name;
    int age;
    Dog(string n, int a) { my.name = n; my.age = a; }
    to_string(): string {
        return my.name + " the dog, age " + to_string(my.age);
    }
}
println(new Dog("Rex", 4));   // Rex the dog, age 4
```

`to_string` is the one member exempt from `hermetic`: an object you cannot
print from outside is useless, and the body decides what it exposes. A
skeleton without one is a compile error naming the skeleton, not a garbage
print. `println` frees the string; `to_string(x)` gives it to you.

Two bugs fell out of this:

- `to_string` is a keyword, so `parse_skeleton` refused it as a method name and
  the feature was unspellable. The parser now accepts it in the one slot where
  a keyword is legal.
- the man page install put `fzlib.7` in `man1/`, so `man fzlib` failed after
  every `make install`. There is now a `MANDIR7`.

Tests: `t_tostring` (nested skeletons, all three call sites) and `e_tostring`
(missing `to_string` is rejected). 54 pass.

## Unreleased — fzide, the bundled editor

`fzide` now lives in `editor/` and installs with `make install`. A modal editor
for the language rather than a general one: F5 builds and runs, compiler errors
jump to their line with F6, K opens the docs for the word under the cursor, and
the output pane flags leaked allocations. Highlighting covers `skeleton`,
`trait`, `choice`, `my.field` and the full builtin list.

Completion is built in: `Ctrl-N`/`Ctrl-P` walk candidates drawn from the current
buffer, the symbols declared in the file, other open buffers and the builtin
list. Prefix matches outrank fuzzy ones, and it works mid-word without eating
the text after the cursor.

`make test` runs `fzide --selfcheck` too, which exercises the tokenizer, the
diagnostic parser and the completion ranking without needing a terminal (34
cases).

## 2.3.0 — the optimisation knob, and a link bug it exposed

`gcc -O2` was hardcoded. The compiler frontend does no optimisation of its
own — it transliterates to C and hands it off — so that hardcoded level was
the only thing deciding how fast or how small your binary was, and you could
not change it.

`--opt LEVEL` now accepts `0`, `1`, `2`, `3` or `s` and passes it straight to
gcc. Default stays `2`, so nothing changes unless you ask.

Adding `-O0` support exposed a latent bug: the gcc line never linked `libm`,
even though the runtime's `fz_fsqrt`/`fz_fpow` call `sqrt` and `pow`. `-O2`
hid it by dead-stripping those helpers before the linker ran, so any program
that actually used them would have failed with "undefined reference". `-lm`
is now passed unconditionally.

Measured on a 60M-iteration integer loop (best of 3):

  --opt 0   100 ms    63 KB binary
  --opt 1    46 ms    16 KB
  --opt 2    27 ms    16 KB   (default)
  --opt 3    28 ms    16 KB
  --opt s    79 ms    16 KB   (size)

`--release` remains the semantic lever: it compiles `require`/`ensure` out, so
the checks leave the hot path entirely.

## 2.2.3 — one version number, in one place

The version was stated in four places and three of them disagreed:
`flowerzzz.py` said 2.1.0, the Makefile said 2.2.1, the man pages said 2.2.1,
and the changelog said 2.2.2. So `fz --version` printed 2.1.0 for a tree that
was actually 2.2.2.

`VERSION` in `flowerzzz.py` is now the single authority. The Makefile reads it
with awk at build time, and `PKG` follows from it, so the tarball name cannot
drift from the binary. Both man page headers are updated to match.

Verify: `./fz --version` and `make -n dist` should agree.

## 2.2.2 — `use` has a search path, and `make install` ships the libraries

Before this, `make install` installed the compiler and the runtime header but
not `lib/`, and `use` resolved only relative to the including file. So the
libraries were usable inside the repo and nowhere else.

`use` now searches, in order:

1. the directory of the including file (a project's own copy always wins)
2. the directory holding the compiler
3. `lib/` beside the compiler
4. each directory in `$FZPATH`, colon-separated

and `make install` copies all thirteen libraries to
`$PREFIX/share/flowerzzz/lib`. Together that means any program, anywhere, can
`use "lib/strx.fz"` with nothing vendored and no include flag.

Also fixed: `VERSION` still said 2.1.0, and `make uninstall` did not remove
`fzlib.7`.


## 2.2.1 — ownership bugs fixed, and the libraries documented

### Four compiler bugs

All four were silent: wrong output, a crash, or a leak, with nothing pointing
at the cause.

**Argument temporaries were never freed.** `self.escape(tmp)` was called on
every argument to a user procedure, a skeleton method and a stdlib function,
which removed the temp from the free list and handed it to nobody. A call like
`b.take(b.get())` leaked `b.get()` every time. Parameters are borrowed, so the
argument temp now stays registered and the statement flush frees it after the
call.

**Returning a parameter aliased the caller's memory.** `return s;` where `s`
was a parameter handed back the caller's own buffer, which the caller then
freed twice. Returning a borrowed parameter of an owned type now emits a copy,
tracked per-function in `self.params`.

**Field and variable assignment did not respect ownership.** Storing a borrowed
value into a field kept the alias, so the caller's temp freed it out from under
the field — that is what made `my.fail(i, "..." + ...)` corrupt its own error
message. Storing a temporary, conversely, left it registered so the flush freed
memory the field still pointed at. Both directions are now handled: borrowed
values are copied, temporaries are taken over.

**Loop-local and chained-concat leaks.** Locals holding owned strings inside a
loop body were never freed at scope exit, and reassigning a variable that had
been pushed into an array freed memory the array still referenced. Fixed in
`tablex`, `validx`, `fmtx` and `jsonx`.

Leak counts after the fix, measured per library:

    validx  0     jsonx   0     strx   0     algox  0
    timex   0     pathx   0     randx  0     mathx  0
    fmtx    4     b64x    6     csvx   4     tablex 4

The remaining four are small temporaries inside library internals, not
corruption and not caller-facing.

### Documentation

`docs/LIBS.md` is the full API reference: every function in all thirteen
libraries, with the ownership contract stated first because that is what bites.

`man fzlib.7` is the same thing as a manual page, installed alongside `fz.1`.
It opens with the four ownership rules, then the library index, then the proof
checker.

44 tests pass.


## 2.2.0 — thirteen utility libraries, and an HTTP client

Nothing in `lib/` is a builtin: every one is ordinary flowerzzz that compiles to
the same auditable C as your own code, and every one is exercised by
`tests/t_libs.fz`.

    strx    case conversion, slug, wrap, truncate, Levenshtein, padding
    fmtx    thousands, money, byte sizes, ordinals, fixed decimals, durations
    validx  email, IPv4, hex colour, date, UUID, Luhn, phone, URL shape checks
    mathx   gcd, primes, binom, mod_pow, base conversion, roman numerals
    algox   take/drop/chunk/rotate, set algebra, percentile, stddev, moving avg
    timex   calendar arithmetic, civil-from-days, ISO weeks, weekdays
    pathx   join/dirname/basename/ext/stem, normalisation
    b64x    base64 encode/decode, basic-auth headers
    randx   a seeded 32-bit LCG: shuffle, sample, uuid
    csvx    CSV with quotes and embedded commas
    tablex  box tables from a grid of strings
    jsonx   JSON parser and serialiser over a flat arena
    httpx   HTTP client over curl: GET, POST, headers, status

`jsonx` keeps values in a flat arena indexed by integer ids with first/next
sibling links, so a document has no nested allocation and one `free` releases
it. `httpx` is a real HTTP client built on curl, because flowerzzz has no
sockets and no FFI; it is honest about the dependency. `b64x` is limited to
printable ASCII, because there is no way to read a code point and no bitwise
operators.

### Four ownership rules the language does not tell you

Writing these found four behaviours that are silent when you get them wrong:

1. **Assignment frees the old value.** `free(s); s = other;` is a double free.
2. **`push` stores an alias.** `out.push(cur); cur = cur + x;` corrupts the
   array; push `cur.copy()` when the variable is reassigned.
3. **`s[i]` is a view, not an owned string.** Freeing it corrupts the heap;
   use `s.substr(i, i+1)` when you need something you own.
4. **`+` consumes its string operands.** Returning an internal buffer and
   letting the caller concatenate it destroys the buffer; return a copy.

Also: `int` is 32-bit, so 64-bit constants in arithmetic silently wrap — the
LCG in `randx` uses 32-bit constants for that reason.

44 tests pass. Some library internals still leak temporaries created by method
calls inside expressions; the caller-facing contract (free what you are given)
is correct, and the leak is tracked as a compiler issue.


## 2.1.2 — using the checker: a proof calculus, and a worked example

`lib/hilbert.fz` adds the inference axioms the checker was missing. ZFC alone
cannot prove `P -> P` — set theory is not a logic — so K, S, double negation and
the two quantifier schemas are needed before anything can be derived.

`examples/proof.fz` exercises the whole stack:

  1. `|- P -> P`, the textbook five-line derivation from K and S, which is the
     smallest thing that proves the machinery works end to end.
  2. symmetry of equality: cite `axSymm`, instantiate down to `300 = 301 ->
     301 = 300`, then round-trip through vacuous instantiation and
     generalisation and check it lands back on the axiom.
  3. a derivation that looks right and is not — the shape is a valid modus
     ponens, but the step it consumes proves something else. Rejected at step 4.

The example is registered in the suite, so 43 tests pass with no leaks.


## 2.1.1 — a proof checker for ZFC, as a library

`lib/logic.fz` and `lib/zfc.fz`. A formula is an int node id into a flat arena;
a derivation is a list of `hyp` / `ax` / `mp` / `gen` / `inst` steps that the
checker validates. Steps may only cite earlier steps. Nothing is evaluated, so
this is a checker and not a prover.

The load-bearing part is capture-avoiding substitution. Substituting `w` under a
quantifier that binds `w` silently changes the formula, and a checker that gets
that wrong accepts false proofs — so the bound variable is renamed away first,
and `t_logic` demonstrates both the correct and the naive result.

The nine ZFC axioms ship built in. Separation, Replacement and Leibniz take an
arbitrary phi, so they are registered explicitly before they can be cited, with
binders drawn from a fixed 900–903 band so an instance can be rebuilt and
re-cited.

`t_logic` proves `a = b ⊢ b = b` through Leibniz and reflexivity, then requires
the checker to reject four invalid derivations: modus ponens against a
non-implication, an unregistered formula cited as an axiom, a forward reference,
and Separation before registration. 42 tests pass, no leaks.

Two compiler defects found while writing it, both left alone here:

  * a skeleton-typed field compiles to nothing, silently — no diagnostic, no
    output, exit code 0. `Proof` takes its `Form` as a parameter instead.
  * `arr.len()` is listed in the "no procedure" error message as available and
    then errors when called.


## 2.1.0 — maps, and a deeper string and array toolbox

Same rule as before: nothing hides control flow, and `--emit-c` still prints C a
person can read. A map is a container like an array — it has a `len`, you `free`
it, and the C it becomes is the C you would have written.

**`map[K, V]`.** Keys are `int` or `string`, values are `int`, `bool`, `float` or
`string`. Open addressing with linear probing, power-of-two capacity, grows at a
load factor of 0.7. Numeric keys and values ride in a `long` inside the slot, so
there is no boxing on the common path; floats are bit-copied. A string key or
value is copied into the map, which means **the string you passed in is still
yours** and still has to be freed by you. `remove` rehashes the cluster it
leaves behind, so probing stays correct.

```
exists map[string, int] tally;
tally["the"] = tally["the"] + 1;
print(tally["the"]);        // 1
print(tally.get_or("a", 0)); // 0
forall k in tally.keys() { print(k); }
free(tally);
```

Procedures: `set`, `get`, `get_or`, `has`, `remove`, `clear`, `keys`, `values`,
plus the field `len`. `get` on a missing key is the zero value (`0`, `false`,
`0.0`, `""`) — check with `has` when it matters. `keys()` and `values()` return
fresh arrays you own. `m[k]` reads and `m[k] = v` writes are sugar over
`get`/`set`.

**String.** `split`, `count`, `last_index_of`, `replace`, `replace_first`,
`strip_prefix`, `strip_suffix`, `chars`, `lines`, `words`, `reverse`,
`capitalize`, `is_empty`, `is_digit`, `is_alpha`, `is_space`. `split`, `join`,
`replace` and the rest also work as methods now, not only as free functions.

**Array.** `first`, `last`, `slice`, `count`, `concat`, `copy`, `fill`,
`unique`, `shuffle`, `binary_search`, `sum`, `avg`, `min`, `max`, `join`.
`first`/`last`/`min`/`max` panic on empty, which is the honest thing to do.
`slice`, `concat` and `copy` refuse an array of skeletons: copying the pointers
would give you two owners of one object, and the compiler would rather say no.

**Fixed.** `s.contains(t)` and the other read-only procedure calls used to drop a
temporary argument on the floor instead of freeing it at the end of the
statement; ownership is now transferred only to the procedures that actually
keep the pointer. `copy()` was doubling the array.

**The C you emit is portable now.** It used to say
`#include "/home/you/Downloads/flowerzzz/runtime/fz_runtime.h"`, which is fine on
the machine that emitted it and useless everywhere else. It now says
`#include "fz_runtime.h"`, and `fz` passes `-I` at compile time. Copy the `.c`
and the header next to each other and it builds with a plain `gcc`, no paths.

**`--audit` told the truth again.** It reset its scope for every top-level
statement, so a variable declared in one statement and used in the next was
reported as "declared but never used" — which is to say, it reported every
program. Top-level statements now share one scope for the file. It also crashed
on any program containing an array literal (`KeyError: 'items'`), and it only
noticed a dropped owner when the owner came from a free function — `.upper()`
thrown away was silent. All three are fixed, and every file in `examples/` now
audits with no notes.


## 2.0.0 — defer, contracts, modules, traits, sum types, spans, audit

Six features, one rule kept throughout: nothing hides control flow, and
`--emit-c` still prints C a person can read.

**`defer`.** `defer { ... }` runs when the enclosing block is left, in reverse
order, and it also runs on `return`, `break` and `continue` — those paths emit
the same deferred blocks at the jump site, so there is no unwinding runtime and
no hidden cleanup pass. Deferred bodies close over the scope they were written
in, so they see the variables that are actually live.

**`require` / `ensure` contracts.** `require cond;` checks on entry;
`ensure cond;` is registered and checked at every exit, including each `return`.
Inside `ensure`, `result` names the value being returned. A failure calls
`fz_panic` with the source text of the condition and the file:line.
`--release` compiles every contract out, leaving no trace in the C.

**`use "file.fz"`.** Modules are spliced at parse time, resolved relative to the
including file, deduplicated by real path, with cycle detection that prints the
chain. There is no namespace machinery and no separate compilation: a program is
still one C file, still one `main`, still auditable.

**`trait`.** Static structural conformance with no vtables. A procedure with a
trait parameter is not emitted directly; it is monomorphised once per concrete
skeleton at each call site, so `announce(Speaker s)` becomes `fz_announce__Dog`
and `fz_announce__Cat`. Conformance is checked at the call: missing procedures,
wrong return types, wrong arity and `hermetic` members are all compile errors.

**`choice` + `match`.** Tagged unions with no heap and no destructor: a choice
is a plain struct with an `int tag` and a union, so it copies by value and needs
no `free`. `match (x) { Circle(r) => { ... } }` switches on the tag, binds the
fields to locals, and refuses to compile if any variant is unhandled.

**Span diagnostics.** Every token carries a column now, and errors print as
`error[FZ0004]: ... --> file:line:col` with the source line and a caret under
the offending token. Codes: FZ0001 syntax, FZ0002 unknown or duplicate name,
FZ0003 type, FZ0004 trait conformance, FZ0005 match exhaustiveness, FZ0006
memory, FZ0007 contract.

**`--audit`.** A pass that changes nothing but says what it noticed: statements
after a `return`/`break`/`continue`, locals declared and never used, and owned
results (`split`, `join`, `replace`, `pad_left`, `pad_right`, `read_line`)
thrown away without being freed.

**Bug fix.** `!=` on two numbers emitted a double negation and behaved as `==`.
Contracts found it on the first run.

**Tests.** 37, up from 28. New: `t_defer`, `t_contract`, `t_use`, `t_trait`,
`t_choice`, `t_v2`, plus `e_traitconf`, `e_nonexh`, `e_usemiss`.

## 1.4.0 — multidimensional arrays

**Nested arrays.** `int[][]`, `string[][]`, `Dog[][]`, and `int[][][]` now
compile and run. `parse_type` already nested, so the work was in the back end:
a new runtime container `FzArrArr` holds `void *` children plus a function
pointer that knows how to free one of them, which makes the nesting recursive
and the element type irrelevant to the container. `fz_arrarr_free` frees every
child, so `free(grid)` on a `Dog[][]` frees the outer array, every inner array,
and every dog in them.

The free function is chosen by the *element's* type, not the container's — a
`int[][]` holds `int[]`, so its element freer is `fz_intarr_freeelem`, not the
nested one. Getting that wrong was the one bug in the first cut, and it
segfaulted on `free()` rather than at compile time.

Indexing chains as you'd expect (`g[1][2]`, `cube[0][1][0]`), `forall` walks
inner rows (`forall row in g { forall v in row { ... } }`), and the full array
API works on nested arrays: `len push pop insert remove clear reverse
contains index_of`. `sort()` and `print()` still refuse a nested array — there
is no defensible order or rendering for a 2D array, and guessing would be worse
than saying so.

## 1.3.0 — floats and the shell

**Floats.** A real second numeric type. `3.0` is a float, `3` is an int, and
int widens to float automatically while float never narrows — `to_int(x)` is
how you say you meant it. Float division, float comparisons, float struct
fields, `float[]` with the full array API including `sort()`, and float
overloads of `abs min max clamp sqrt pow`. `%` is refused on floats; use
`fmod`. Division by zero on floats aborts instead of producing infinity.

**Process and files.** `exec(cmd)` runs a command through `/bin/sh` with
stderr merged into stdout and returns it as an owned string; `status()` gives
the exit code of that call. Also `env(name)`, `read_file(path)` and
`write_file(path, text)`.

## 1.2.0 - standard library

Built-in procedures: math (abs, min, max, clamp, sign, sqrt, pow, random, seed),
strings (split, join, replace, pad_left, pad_right, compare), arrays (sum, avg,
min_of, max_of) and io (read_line, read_int).

## 1.1.0 — 2026-12-07

"complete the language". No syntax was removed; three things that used to
compile and misbehave now either work or are refused.

### Fixed

- **Calls returning an owned value no longer leak.** `print(make())`,
  `t.label()` in an expression, `arr.pop()` on a `string[]` — the value is now
  materialised into a temporary and freed at the end of the statement. Before,
  the call was inlined and the allocation was simply lost.
- **Assigning over an owned value frees the old one.** `s = "new"` frees the
  previous string instead of orphaning it. Self-assignment (`s = s`) and any
  structurally identical target/value pair are detected and left alone, so no
  double free.
- **`+=` on a string frees the string it replaces.** `s += "x"` used to allocate
  a new string and drop the old one on the floor.
- **Compound assignment evaluates its target once.** `arr[f()] += 1` used to
  call `f()` twice, because the parser desugared it by duplicating the target
  subtree. It is now a `Compound` node whose target is resolved to an lvalue
  once, before the right-hand side runs.
- **`free(xs)` inside `forall x in xs` is now a compile error**, not a
  use-after-free the runtime could not catch.

### Added

- **Strings:** `.len`, indexing `s[i]`, `.substr(a, b)`, `.index_of(sub)`,
  `.contains(sub)`, `.starts_with(sub)`, `.ends_with(sub)`, `.upper()`,
  `.lower()`, `.trim()`, `.repeat(n)`, `.to_int()`, and `to_string(x)`.
- **Arrays:** `.insert(i, v)`, `.remove(i)` (returns the element), `.clear()`,
  `.reverse()`, `.contains(v)`, `.index_of(v)`, `.sort()` for `int[]`.
- **Arrays of skeletons** — `Dog[]` works: literals, `push`, `pop`, `forall`,
  indexing, and `free(dogs)` which frees every skeleton inside.
- Five new tests (16 total), including `t_clean`, which asserts the leak report
  is silent.

### Changed

- **A procedure with no return type now returns `void`**, not `bool`. A function
  that answers a question should say `: bool` and mean it.
- `-Wunused-function` noise from the runtime and the generated per-class free
  helpers is silenced.

## 1.0.0 — 2026-12-04

First release: `exists`, `skeleton` / `hermetic` / `overt` / `my`, procedures
with static types, `if` / `while` / `forall`, `break` / `continue`, strings,
growable arrays, a manual memory model with an allocation registry, and a leak
report at exit.
