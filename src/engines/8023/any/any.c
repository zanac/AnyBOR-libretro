/*
 * ANY_EXT - native script extensions of the AnyBOR 8023 engine
 * ============================================================
 *
 * Generic helpers in C for script-driven OpenBOR mods, usable by any mod.
 * Compiled only into the
 * 8023 engine (-DANY_EXT); every function name starts with "any_" so no
 * existing mod is affected. This file is #included at the end of
 * openborscript.c (it uses the script variant and array internals);
 * any_register_functions() is called by Script_LoadSystemFunctions().
 *
 * Reference: src/engines/8023/any/README.md.
 *
 *   Profiler
 *     any_profile(on)                 1: reset and start, 0: stop
 *     any_profile_dump(n)             log the n script/native functions with
 *                                     the most self time
 *   Navigation map (free walkable area: z intervals per x column)
 *     any_nav_load(path)              handle (cached per path) or 0
 *     any_nav_free(h)                 forget a map (the next load re-reads it)
 *     any_nav_sample(h, x, y, z, maxd, climb, out)
 *                                     nearest walkable point (out[0..2]); 1/0
 *     any_nav_floor(h, x, y, z)       floor height under (x, z) at most 1
 *                                     above y; y when none
 *     any_nav_raycast(h, ax, az, bx, bz, y, step, out)
 *                                     march a -> b: 1 when blocked, out[0..1]
 *                                     = last walkable point (b when clear)
 *     any_nav_patch(h, name, on)      switch a named patch
 *   Camera
 *     any_camera(on, x, y)            1: the engine's scroll is replaced by
 *                                     (x, y) every frame (level position
 *                                     follows x, so spawns "at" still work);
 *                                     0: back to the engine's scrolling
 *   Post effects (32-bit screens; what is queued below the split z is
 *   graded, the rest - HUD, texts - is drawn on top unchanged)
 *     any_postfx_load(lut, curves)    a colour LUT file (N^3 RGB bytes, node
 *                                     (r,g,b) at ((b*N + g)*N + r)*3) applied
 *                                     before the bloom, and an optional
 *                                     per-channel table (3 x 256 bytes, R G B)
 *                                     applied after it ("" = none); 1/0
 *     any_postfx(on, curves)          enable; curves 0 skips the table
 *     any_postfx_bloom(intensity, threshold[, spread])
 *                                     Unity Standard Assets Bloom (High,
 *                                     2 blur iterations, spread 2.5 by
 *                                     default, Add); intensity 0 = off
 *     any_postfx_flare(intensity, threshold, saturation, r, g, b, a, stretch)
 *                                     the Bloom's anamorphic lens flare
 *                                     (lensflareMode Anamorphic: horizontal
 *                                     streaks of the bright parts, tinted by
 *                                     flareColorA x a x intensity, added to
 *                                     the bloom); intensity 0 = off;
 *                                     any_postfx_load turns it off
 *     any_postfx_zsplit(z)            sprite-queue z where the grading stops
 *                                     (default HUD_Z)
 *     any_postfx_bullet(vig, darkness, sharpness, contrast, red, density, box, aspect)
 *                                     the duel's bullet time after the bloom
 *                                     (docs/postfx.md 5): CC_ContrastVignette
 *                                     (vig 1, centre (0.71, 0.5), green/blue
 *                                     coeff 1, edge 0), Colorful.Letterbox
 *                                     (box 1, black, aspect), Colorful
 *                                     PhotoFilter colour (1, 0.5, 0.2) at
 *                                     density (> 0.01), and the LoFiPalette
 *                                     with it; all 0 = off
 *   any_rumble(port, msec)            the pad of port vibrates msec ms (Input_PLAYER.
 *                                     VibrateGamepad), when its rumble option is on
 *     any_postfx_lofi(lut, amount)    the LoFiPalette table: a 16^3 RGB file
 *                                     (node order as above), point sampled
 */

#include <time.h>
#include <math.h>
#include "any/any_prof.h"

#include "png.h"

/* The modules (one translation unit with openborscript.c: they share its internals) */
#include "any/any_helpers.c"
#include "any/any_profiler.c"
#include "any/any_nav.c"
#include "any/any_camera.c"
#include "any/any_postfx.c"
#include "any/any_scroll.c"
#include "any/any_fx.c"
#include "any/any_register.c"
