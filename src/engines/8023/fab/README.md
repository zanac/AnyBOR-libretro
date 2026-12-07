# FAB: native script extensions (engine `8025_webm`)

FAB adds C functions that OpenBOR scripts can call, for script-driven mods
whose per-frame work is too heavy for the interpreter. Every function is
generic: nothing in it depends on a particular game.

* Built only into the **`8025_webm`** engine (`-DFAB` in
  `libretro/engine.mk`); plain `8025` and the older engines are unchanged.
* Every new builtin is named `fab_*`: existing mods (e.g. *Streets of Rage X*,
  which uses `8025_webm` for its videos) call none of them, so they behave as
  before.
* The core's auto-detection picks `8025_webm` for a pak whose scripts call
  `fab_*` functions (`common/detect.c`); a `[ob8025_webm]` file-name tag
  works too.

Sources: `fab.c` (included at the end of `openborscript.c`), `fab_prof.h`
(interpreter hooks), `fab_heap.h` (script heap bookkeeping). Hooks in stock
files are all inside `#ifdef FAB`: `openborscript.c` (include, `free()`,
`array()` and the other heap allocations), `source/openborscript/index.c`
(registration), `source/scriptlib/Interpreter.c` (profiler),
`source/scriptlib/ImportCache.c` (function names for the profiler),
`openbor.c` (camera, after `update_scroller()`), `source/gamelib/spriteq.c`
(a queue entry that calls a C function: `spriteq_add_callback`).

## Engine change: O(1) `free()`

Stock 8025 finds a freed allocation with a linear scan of the script heap
list and removes it from the list's string-hash bucket, which every array
shares (name `"openbor_array"`): both cost O(live allocations). In a mod
with a few thousand live arrays `free()` took ~110 µs per call and two
thirds of the script time. With FAB, arrays are stored unnamed and a pointer
hash table finds the list node directly. Allocation, order and the shutdown
dump of leaked variants are unchanged.

Measured on a script-heavy test level (9000 frames, headless):
146 s → 44 s.

## Engine change: no platform scans without platforms

`check_edge()` (called from `check_gravity()` for every entity on the
ground, every frame) runs four `checkbase()` and four
`check_platform_between()`, each a scan of the whole entity list: eight
O(entities) scans per entity, O(entities²) per frame. A mod with many
entities and no `platform` in any model pays all of it for nothing. With
FAB, model loading counts the animations that get platform data (the only
place `animation->platform` is allocated); while the count is 0 every
`check_platform*()` returns NULL at once, which is exactly what the scan
would find. Mods that use platforms are unaffected.

Measured on a test level with many entities (headless, in-game
fights): ~18 fps → ~120-150 fps.

## Engine change: indexed pack table for the direct reader

The libretro glue opens files with the direct pak reader
(`packfile_mode(0)`): stock `openPackfile()` read the pak's table entry by
entry (several `read()` calls per entry) until the name matched, for every
file opened. With a test pak of 64,000 files
the start took about 30 minutes. With FAB the table is read once per pak
into a hash index (FNV-1a of the normalized name: case and slashes as the
stock comparison) and each open is a lookup; the lowest-numbered match wins,
as the scan would find it, and the entry's validity checks are unchanged.
The scan stays as the fallback when the index cannot be built.

Measured on that pak: start ~30 min → ~23 s.

## Functions

### Profiler

| Function | Description |
| --- | --- |
| `fab_profile(on)` | `1`: reset the counters and start; `0`: stop |
| `fab_profile_dump(n)` | print to the log the `n` functions (script or native) with the most self time: self ms, total ms, calls, µs per call |

While the profiler is on, a native function that fails (the interpreter's
"Script function 'x' returned an exception") also prints the script call
stack, outermost first (`script stack (fab_profile): a > b > c`).

Script functions are named from the import cache (`script@<address>` for
functions of the calling script itself).

### Navigation map

A free walkable area as z intervals per x column, with a floor height per
interval (linear: slopes, stairs) and named patches that remove parts of it
(obstacles that appear or go away). File format:

```
grid <x0> <z0> <cell> <columns>
col <index> <n> <z0> <z1> <y0> <y1> [...]      n intervals of column index
patch <name> <box|disc> <cx> <cz> <a> <b> <cos> <sin> <ylo> <yhi> <on>
end
```

Column `i` covers `x0 + i·cell … x0 + (i+1)·cell`; an interval is walkable
from `z0` to `z1` (cell centres ± half a cell), floor `y0 → y1`. A box patch
covers `|u| ≤ a, |w| ≤ b` in the frame rotated by `(cos, sin)` about Y, a
disc patch the radius `a`; either removes the floor points whose height is
in `[ylo, yhi]` while it is on. Units are whatever the mod uses.

| Function | Description |
| --- | --- |
| `fab_nav_load(path)` | load a map from the pak; returns a handle (the same one for the same path), 0 on error |
| `fab_nav_free(h)` | forget a map (patches back to their file state on the next load) |
| `fab_nav_sample(h, x, y, z, maxd, climb, out)` | nearest walkable point within `maxd`; distance = plan distance plus the height difference beyond `climb`; writes `out[0..2]` = x, y, z; returns 1 or 0 |
| `fab_nav_floor(h, x, y, z)` | floor height under (x, z): the highest at most 1 above `y`; `y` when there is none |
| `fab_nav_raycast(h, ax, az, bx, bz, y, step, out)` | march from a to b in `step` units; returns 1 when the way is blocked; `out[0..1]` = last walkable point (b when clear) |
| `fab_nav_patch(h, name, on)` | switch every patch of that name; returns 1 if found |
| `fab_nav_path(h, ax, az, bx, bz, y, out)` | Unity's `Utils.GetFirstPathNode`: the first corner of a shortest walkable path from a to b (A* on the map's cells within 20 units around both, then the farthest path cell seen straight from a; a point off the map first goes back to its nearest point); `out[0..1]`; 1 when found (b itself when the way is clear), 0 when there is no path (out = b); the answer is kept while a and b stay in their cells |

### Camera

| Function | Description |
| --- | --- |
| `fab_camera(on, x, y)` | `1`: the engine's scroll position is set to (x, y) pixels every frame, after the engine's own scrolling; the level position follows x, so `at` spawns still work; `0`: back to the engine's scrolling |

### Game

| Function | Description |
| --- | --- |
| `fab_quit()` | quits the game (the main menu's QUIT): the engine's shutdown, then the frontend closes the core (`RETRO_ENVIRONMENT_SHUTDOWN`); never returns |

### Post effects

A colour grade and a bloom applied to the 32-bit screen of a running level
(not during the pause menu). The sprite queue is drawn in two parts: what
lies below the split z is drawn, graded, then the rest (HUD, script texts)
is drawn on top unchanged. Nothing happens until a script enables it, so
other mods are not affected.

| Function | Description |
| --- | --- |
| `fab_postfx_load(lut, curves)` | `lut`: a file of N³ RGB bytes (any N up to 256), node (r, g, b) at byte `((b·N + g)·N + r)·3`, looked up trilinearly before the bloom (results cached per colour); `curves`: an optional file of 3 × 256 bytes (R, G, B tables) applied after the bloom, `""` for none. Returns 1 on success |
| `fab_postfx(on, curves)` | enable / disable; `curves` 0 skips the tables (e.g. a scene where the game disables its curves) |
| `fab_postfx_bloom(intensity, threshold)` | Unity Standard Assets `Bloom` (quality High, 2 blur iterations, spread 2.5, Add): 4×4 max to a quarter-size image, [1, 2, 1] tent, `max(c − threshold, 0)`, two cumulative 9-tap blurs combined with max, tent, two bilinear 2× upsamples, `+ intensity ·` the result. Intensity 0 turns it off |
| `fab_postfx_post(lut)` | a second N³ table applied after the bloom and the bullet time (same format as `fab_postfx_load`); `""` clears it |
| `fab_postfx_vignette(on, cx, cy, sharp, dark, contrast, kr, kg, kb, edge)` | Colorful `CC_ContrastVignette` after the post table, static weights per pixel; `on` 0 turns it off |
| `fab_postfx_zsplit(z)` | sprite-queue z where the grading stops (default `HUD_Z`) |
| `fab_postfx_grayscale(amount)` | Colorful `Grayscale` after the grading and the bloom: `rgb = lerp(rgb, 0.299 r + 0.587 g + 0.114 b, amount)`, below the z split; works with the grading off (the frame is then only greyed); 0 = off |

Cost: about 3.5 ms per 640×360 frame on the build machine (one thread).
Against an exact floating-point reference of the same chain the engine
output differs by 0.5 levels on average (max 6).

### Scrolling backgrounds

Unity's `ScrollRecycler` (an endless background: layers of sprites moving
left at their own speed, each sprite moved to the right again when it leaves
the camera on the left), drawn by the core: the images are RGBA PNGs blitted
with per-pixel alpha on the 32-bit screen (the engine's own sprites are
8-bit indexed), each at its place in the sprite queue. One scroll file is
loaded at a time.

```
level <x0> <top>                        world x of the level picture's column 0, y + z of its row 0
image <n> <file>                        RGBA PNG of the pak
layer <index> <owner> <pad> "<path>"    owner: the recycler shown with it (-1: always shown)
recycler <index> <active> <margin> <n> <layer> <v> ... "<path>"
piece <layer> <image> <col> <row> <depth> <blend> <order> <group> <x> <half width> <on> [<alpha>] "<path>"
uv <px per second> "<path>"
fx <kind> <image> <p0> ...                the previous piece drawn by a native shader
anim <index> <layer> <frames> <fps> "<root>"
apiece <anim> <depth> <blend> <order> <group> <on> <image:col:row | -> ... "<path>"
emitter <owner> <x> <y> <z> <depth> <dx> <dy> <dz> <ux> <uy> <uz> <vx> <vy> <vz> <radius> <rate>
        <life> <speed> <width> <length> <alpha min> <alpha max> "<path>"
end
```

Units: 20 pixels per world unit, y up, screen row = 20 · (top − (y + z)).
Every frame an active recycler moves each of its layers by `dt · v`, then
every piece of the layer whose world x is left of the camera's left edge
− margin − half width − pad moves right by 32 + 2 · margin + half width +
pad (the camera is 32 units wide). A piece is drawn when it is on and its
layer's owner is active (or it has none): group 0 below the level's
bglayers (z `MIN_INT`, file order), group 1 at its depth (sorted with the
entities), group 2 below the fglayers (`FRONTPANEL_Z`); blend 0 alpha, 1
additive, 2 multiply (the image is the multiplier), 3 multiply by
lerp(1, colour, image alpha × piece alpha) (`Particles/Multiply`). An emitter (shown with its owner) starts `rate`
particles per second on the disc of `radius` around (x, y, z) (axes u, v),
moves them along d at `speed` for `life` seconds and draws each as a white
horizontal streak `length` long back along d, `width` thick, alpha random in
[min, max], at its depth. An animated piece (`apiece`) has one image per
frame of its `anim` (a baked Unity Animation clip; `-` hidden): frame 0 is
the rest pose, drawn when the piece is on, the others are drawn as the clip
shows them; it is on the anim's layer. A piece's alpha (default 1) scales
its image's alpha. A `uv <px per second> "<path>"` line (after the pieces)
makes the pieces at or below the path scroll their image left at that
speed, wrapping: a material whose texture offset moves with time (Unity
`_Time`, the game seconds of `fab_scroll_frame`).

An `fx` line (after a piece) draws that piece with a native port of a
pixel shader, per pixel on the 32-bit screen (point sampling,
Unity uv with v up, `_Time.y` = the seconds since the file was loaded,
trigonometry from a table):

| kind | shader | the piece's image | `<image>` | parameters |
| --- | --- | --- | --- | --- |
| 1 | animated sea (a tile scrolled and wobbled by a texture) | the tile (repeat) | its `_AnimTex` (repeat, same size) | p0 `_Scroll` (set by `fab_scroll_fx`) |
| 2 | floating debris (a sprite bobbing on the waterline) | the sprite, unprojected | its `_AnimTex` region (same size, clamped) | p0 `_waveAmp`, p1 `_waveFreq`, p2-3 the drawn rectangle (w, h), p4-9 its pixel centre → image px (affine), p10-15 image px → uv (affine) |
| 3 | sky with dawn (a night sky, a moon, a day image and a sun blended by `_Dawn`) | `_MainTex` (point, repeat) | `_Moon` (point, clamp) | p0 `_Dawn` (set by `fab_scroll_fx`), p1 the image of `_Day` (bilinear, repeat), p2 of `_Sun` (bilinear, clamp) |

The sea's static per-texel terms are computed once (a table of 16 floats a
texel); its output is opaque, the debris' premultiplied (`Blend One
OneMinusSrcAlpha`). A debris pixel whose `_AnimTex` neighbourhood (the
wobble's reach) is all 0 is the sprite's texel, one that is all under the
water (red 1, green 0) draws nothing: only the waterline runs the shader.
When the sea takes over 5 ms a frame (averaged), every fx piece is drawn
every other frame from a cache of its pixels (piece-local, so the debris
keep moving): a slow device. The sky (opaque, the piece's alpha blends it)
is rendered into a cache when `_Dawn` changes.

Origin: the three `fx` kinds and the `fab_postfx_screenquad` fade
reimplement pixel shaders of a third-party game, written from their compiled
code; their uniform names (`_AnimTex`, `_Scroll`, `_Dawn`, ...) are kept.

| Function | Description |
| --- | --- |
| `fab_scroll_load(path)` | load a scroll file (`""` unloads); the same path again resets it (layers back, recyclers to their file state); returns 1 on success |
| `fab_scroll_active(path, on)` | switch a recycler (its object's active state); 1 if found |
| `fab_scroll_show(path, on)` | show / hide every piece at or below that object path; returns the count |
| `fab_scroll_offset(path, dx, dy)` | draw a layer moved by (dx, dy) world units (a rigid layer no recycler moves, e.g. a shaking vehicle) |
| `fab_scroll_anim(root, t)` | the clip of an animated root at t seconds (frame 1 + t · fps, the last one held); t < 0: the rest pose (frame 0); 1 if found |
| `fab_scroll_alpha(path, a)` | the opacity (0…1) of every piece at or below that object path (the image's alpha × a); returns the count |
| `fab_scroll_uv(path, px)` | the image of every piece at or below that path drawn shifted left by px, wrapping (set by hand; a `uv` line moves it by itself); returns the count |
| `fab_scroll_fx(path, k, value)` | parameter k of the native shader of every fx piece at or below that path (the sea's `_Scroll`: k 0); returns the count |
| `fab_scroll_frame(dt, camleft)` | once per frame: move and recycle (camleft: world x of the screen's left edge), then queue the shown pieces |
