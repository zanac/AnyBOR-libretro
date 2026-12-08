/*
 * FAB - native script extensions of the 8025_webm engine
 * ======================================================
 *
 * Generic helpers in C for script-driven OpenBOR mods, usable by any mod.
 * Compiled only into the
 * 8025_webm engine (-DFAB); every function name starts with "fab_" so no
 * existing mod is affected. This file is #included at the end of
 * openborscript.c (it uses the script variant and array internals);
 * fab_register_functions() is called by Script_LoadSystemFunctions().
 *
 * Reference: engines/8025/fab/README.md.
 *
 *   Profiler
 *     fab_profile(on)                 1: reset and start, 0: stop
 *     fab_profile_dump(n)             log the n script/native functions with
 *                                     the most self time
 *   Navigation map (free walkable area: z intervals per x column)
 *     fab_nav_load(path)              handle (cached per path) or 0
 *     fab_nav_free(h)                 forget a map (the next load re-reads it)
 *     fab_nav_sample(h, x, y, z, maxd, climb, out)
 *                                     nearest walkable point (out[0..2]); 1/0
 *     fab_nav_floor(h, x, y, z)       floor height under (x, z) at most 1
 *                                     above y; y when none
 *     fab_nav_raycast(h, ax, az, bx, bz, y, step, out)
 *                                     march a -> b: 1 when blocked, out[0..1]
 *                                     = last walkable point (b when clear)
 *     fab_nav_patch(h, name, on)      switch a named patch
 *   Camera
 *     fab_camera(on, x, y)            1: the engine's scroll is replaced by
 *                                     (x, y) every frame (level position
 *                                     follows x, so spawns "at" still work);
 *                                     0: back to the engine's scrolling
 *   Post effects (32-bit screens; what is queued below the split z is
 *   graded, the rest - HUD, texts - is drawn on top unchanged)
 *     fab_postfx_load(lut, curves)    a colour LUT file (N^3 RGB bytes, node
 *                                     (r,g,b) at ((b*N + g)*N + r)*3) applied
 *                                     before the bloom, and an optional
 *                                     per-channel table (3 x 256 bytes, R G B)
 *                                     applied after it ("" = none); 1/0
 *     fab_postfx(on, curves)          enable; curves 0 skips the table
 *     fab_postfx_bloom(intensity, threshold[, spread])
 *                                     Unity Standard Assets Bloom (High,
 *                                     2 blur iterations, spread 2.5 by
 *                                     default, Add); intensity 0 = off
 *     fab_postfx_flare(intensity, threshold, saturation, r, g, b, a, stretch)
 *                                     the Bloom's anamorphic lens flare
 *                                     (lensflareMode Anamorphic: horizontal
 *                                     streaks of the bright parts, tinted by
 *                                     flareColorA x a x intensity, added to
 *                                     the bloom); intensity 0 = off;
 *                                     fab_postfx_load turns it off
 *     fab_postfx_zsplit(z)            sprite-queue z where the grading stops
 *                                     (default HUD_Z)
 *     fab_postfx_bullet(vig, darkness, sharpness, contrast, red, density, box, aspect)
 *                                     the duel's bullet time after the bloom
 *                                     (docs/postfx.md 5): CC_ContrastVignette
 *                                     (vig 1, centre (0.71, 0.5), green/blue
 *                                     coeff 1, edge 0), Colorful.Letterbox
 *                                     (box 1, black, aspect), Colorful
 *                                     PhotoFilter colour (1, 0.5, 0.2) at
 *                                     density (> 0.01), and the LoFiPalette
 *                                     with it; all 0 = off
 *   fab_rumble(port, msec)            the pad of port vibrates msec ms (Input_PLAYER.
 *                                     VibrateGamepad), when its rumble option is on
 *     fab_postfx_lofi(lut, amount)    the LoFiPalette table: a 16^3 RGB file
 *                                     (node order as above), point sampled
 */

#include <time.h>
#include <math.h>
#include "fab/fab_prof.h"

#include "png.h"

/* ================================================================ helpers */

static int fab_arg_double(ScriptVariant **v, int i, int n, DOUBLE *out)
{
    if(i >= n || !v[i])
    {
        return 0;
    }
    return SUCCEEDED(ScriptVariant_DecimalValue(v[i], out));
}

static int fab_arg_long(ScriptVariant **v, int i, int n, LONG *out)
{
    if(i >= n || !v[i])
    {
        return 0;
    }
    return SUCCEEDED(ScriptVariant_IntegerValue(v[i], out));
}

static const char *fab_arg_str(ScriptVariant **v, int i, int n)
{
    if(i >= n || !v[i] || v[i]->vt != VT_STR)
    {
        return NULL;
    }
    return StrCache_Get(v[i]->strVal);
}

static Varlist *fab_arg_array(ScriptVariant **v, int i, int n)
{
    Varlist *a;

    if(i >= n || !v[i] || v[i]->vt != VT_PTR)
    {
        return NULL;
    }
    a = (Varlist *)v[i]->ptrVal;
    if(!a || a->magic != varlist_magic)
    {
        return NULL;
    }
    return a;
}

static void fab_array_set_double(Varlist *a, int index, double value)
{
    ScriptVariant tmp;

    ScriptVariant_Init(&tmp);
    ScriptVariant_ChangeType(&tmp, VT_DECIMAL);
    tmp.dblVal = value;
    Varlist_SetByIndex(a, index, &tmp);
}

static void fab_ret_long(ScriptVariant **pretvar, LONG value)
{
    ScriptVariant_ChangeType(*pretvar, VT_INTEGER);
    (*pretvar)->lVal = value;
}

static void fab_ret_double(ScriptVariant **pretvar, double value)
{
    ScriptVariant_ChangeType(*pretvar, VT_DECIMAL);
    (*pretvar)->dblVal = value;
}

/* =============================================================== profiler */

#define FAB_PROF_MAX   4096
#define FAB_PROF_STACK 256

typedef struct
{
    const char *name;
    unsigned long calls;
    double total;           /* inclusive seconds */
    double self;            /* exclusive seconds */
} fab_prof_entry;

typedef struct
{
    int entry;
    double start;
    double child;
} fab_prof_frame;

int fab_prof_on = 0;
static fab_prof_entry fab_prof_tab[FAB_PROF_MAX];
static int fab_prof_count = 0;
static fab_prof_frame fab_prof_stack[FAB_PROF_STACK];
static int fab_prof_depth = 0;
static double fab_prof_t0 = 0;

static double fab_now(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* Function name -> table entry (open addressing on an FNV-1a hash of the text). */
#define FAB_PROF_HASH 8192
static int fab_prof_hash[FAB_PROF_HASH];

static int fab_prof_find(const char *name)
{
    unsigned h = 2166136261u;
    const unsigned char *p;
    int i, k;

    for(p = (const unsigned char *)name; *p; p++)
    {
        h = (h ^ *p) * 16777619u;
    }
    for(i = 0; i < FAB_PROF_HASH; i++)
    {
        k = (h + i) & (FAB_PROF_HASH - 1);
        if(!fab_prof_hash[k])
        {
            if(fab_prof_count >= FAB_PROF_MAX)
            {
                return -1;
            }
            fab_prof_hash[k] = fab_prof_count + 1;
            fab_prof_tab[fab_prof_count].name = strdup(name);
            fab_prof_tab[fab_prof_count].calls = 0;
            fab_prof_tab[fab_prof_count].total = 0;
            fab_prof_tab[fab_prof_count].self = 0;
            return fab_prof_count++;
        }
        if(!strcmp(fab_prof_tab[fab_prof_hash[k] - 1].name, name))
        {
            return fab_prof_hash[k] - 1;
        }
    }
    return -1;
}

/* Call target pointer -> entry (cache in front of the name table). */
#define FAB_PROF_PTRS 8192
static const void *fab_prof_ptr_key[FAB_PROF_PTRS];
static int fab_prof_ptr_val[FAB_PROF_PTRS];

static int fab_prof_entry_of(Interpreter *pi, Instruction *call)
{
    const void *key = (const void *)call->ptheJumpTarget;   /* one union with functionRef */
    unsigned h = (unsigned)(((uintptr_t)key >> 3) * 2654435761u);
    int i, k, e;
    char buf[64];
    const char *name = NULL;

    for(i = 0; i < FAB_PROF_PTRS; i++)
    {
        k = (h + i) & (FAB_PROF_PTRS - 1);
        if(fab_prof_ptr_key[k] == key)
        {
            return fab_prof_ptr_val[k];
        }
        if(!fab_prof_ptr_key[k])
        {
            break;
        }
    }
    /* this engine keeps the jump target and the native function in one
       union: jumpTargetType tells which */
    if(call->jumpTargetType == INSTRUCTION_TARGET_JUMP && call->ptheJumpTarget)
    {
        extern const char *ImportCache_NameOf(const void *target);

        name = ImportCache_NameOf(call->ptheJumpTarget);
        if(!name)
        {
            snprintf(buf, sizeof(buf), "script@%p", key);
            name = buf;
        }
    }
    else if(call->jumpTargetType == INSTRUCTION_TARGET_FUNCTION && call->functionRef && pi && pi->ptheFunctionList)
    {
        if(List_Includes(pi->ptheFunctionList, call->functionRef))
        {
            name = List_GetName(pi->ptheFunctionList);
        }
    }
    if(!name)
    {
        snprintf(buf, sizeof(buf), "native@%p", key);
        name = buf;
    }
    e = fab_prof_find(name);
    if(i < FAB_PROF_PTRS)
    {
        fab_prof_ptr_key[k] = key;
        fab_prof_ptr_val[k] = e;
    }
    return e;
}

void fab_prof_enter_call(void *interpreter, void *callp)
{
    Instruction *call = (Instruction *)callp;
    fab_prof_frame *f;

    if(fab_prof_depth >= FAB_PROF_STACK)
    {
        fab_prof_depth++;
        return;
    }
    f = &fab_prof_stack[fab_prof_depth++];
    f->entry = fab_prof_entry_of((Interpreter *)interpreter, call);
    f->start = fab_now();
    f->child = 0;
}

static void fab_prof_enter(const char *name)
{
    fab_prof_frame *f;

    if(fab_prof_depth >= FAB_PROF_STACK)
    {
        fab_prof_depth++;
        return;
    }
    f = &fab_prof_stack[fab_prof_depth++];
    f->entry = fab_prof_find(name ? name : "?");
    f->start = fab_now();
    f->child = 0;
}

/*
 * Script call stack at a runtime error (printed by the interpreter after a
 * native function failed): the profiler's frames, outermost first. Empty
 * unless fab_profile(1) is on.
 */
void fab_prof_print_stack(void)
{
    int i, n = fab_prof_depth < FAB_PROF_STACK ? fab_prof_depth : FAB_PROF_STACK;

    if(!fab_prof_on || n <= 0)
    {
        return;
    }
    printf(" script stack (fab_profile):");
    for(i = 0; i < n; i++)
    {
        printf(" %s%s", i ? "> " : "", fab_prof_stack[i].entry >= 0 ? fab_prof_tab[fab_prof_stack[i].entry].name : "?");
    }
    printf("\n");
}

void fab_prof_leave(void)
{
    fab_prof_frame *f;
    double dt;

    if(fab_prof_depth <= 0)
    {
        return;
    }
    fab_prof_depth--;
    if(fab_prof_depth >= FAB_PROF_STACK)
    {
        return;
    }
    f = &fab_prof_stack[fab_prof_depth];
    dt = fab_now() - f->start;
    if(f->entry >= 0)
    {
        fab_prof_tab[f->entry].calls++;
        fab_prof_tab[f->entry].total += dt;
        fab_prof_tab[f->entry].self += dt - f->child;
    }
    if(fab_prof_depth > 0 && fab_prof_depth - 1 < FAB_PROF_STACK)
    {
        fab_prof_stack[fab_prof_depth - 1].child += dt;
    }
}

//fab_profile(on)
HRESULT fab_profile(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG on = 1;

    fab_arg_long(varlist, 0, paramCount, &on);
    if(on)
    {
        int i;

        for(i = 0; i < fab_prof_count; i++)
        {
            free((void *)fab_prof_tab[i].name);
        }
        memset(fab_prof_hash, 0, sizeof(fab_prof_hash));
        memset(fab_prof_ptr_key, 0, sizeof(fab_prof_ptr_key));
        fab_prof_count = 0;
        fab_prof_depth = 0;
        fab_prof_t0 = fab_now();
    }
    fab_prof_on = on ? 1 : 0;
    fab_prof_depth = 0;
    *pretvar = NULL;
    return S_OK;
}

static int fab_prof_cmp(const void *a, const void *b)
{
    double d = ((const fab_prof_entry *)b)->self - ((const fab_prof_entry *)a)->self;

    return d > 0 ? 1 : (d < 0 ? -1 : 0);
}

//fab_profile_dump(n)
HRESULT fab_profile_dump(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG n = 40;
    int i;
    double wall = fab_now() - fab_prof_t0, all = 0;
    fab_prof_entry *copy;

    fab_arg_long(varlist, 0, paramCount, &n);
    copy = malloc(sizeof(*copy) * (fab_prof_count ? fab_prof_count : 1));
    memcpy(copy, fab_prof_tab, sizeof(*copy) * fab_prof_count);
    qsort(copy, fab_prof_count, sizeof(*copy), fab_prof_cmp);
    for(i = 0; i < fab_prof_count; i++)
    {
        all += copy[i].self;
    }
    printf("FAB profile: %.3f s wall, %.3f s in profiled calls, %d functions\n", wall, all, fab_prof_count);
    printf("FAB profile: %10s %10s %10s %10s  %s\n", "self ms", "total ms", "calls", "us/call", "function");
    for(i = 0; i < fab_prof_count && i < n; i++)
    {
        printf("FAB profile: %10.2f %10.2f %10lu %10.2f  %s\n", copy[i].self * 1000.0, copy[i].total * 1000.0,
               copy[i].calls, copy[i].calls ? copy[i].total * 1e6 / copy[i].calls : 0.0, copy[i].name);
    }
    free(copy);
    *pretvar = NULL;
    return S_OK;
}

/* ========================================================= navigation map */

/*
 * File format (the "walk map"):
 *
 *   grid <x0> <z0> <cell> <columns>
 *   col <index> <n> <z0> <z1> <y0> <y1> [...]    n intervals of column index
 *   patch <name> <box|disc> <cx> <cz> <a> <b> <cos> <sin> <ylo> <yhi> <on>
 *   end
 *
 * Column i covers x0 + i cell ... x0 + (i + 1) cell; an interval is walkable
 * from z0 to z1 (cell centres, extended by half a cell) with the floor
 * height going linearly from y0 to y1. A patch removes the floor points
 * inside it (box: |local x| <= a, |local z| <= b in the frame rotated by
 * (cos, sin) about Y; disc: radius a) whose height is in [ylo, yhi].
 */

typedef struct
{
    float z0, z1, y0, y1;
} fab_nav_iv;

typedef struct
{
    char name[128];
    int box, on;
    float cx, cz, a, b, c, s, ylo, yhi;
} fab_nav_patch_t;

typedef struct
{
    char path[256];
    float x0, z0, cell;
    int ncols;
    int *first;             /* first interval of column i, ncols + 1 entries */
    fab_nav_iv *iv;
    int niv;
    fab_nav_patch_t *patch;
    int npatch;
} fab_nav_map;

#define FAB_NAV_MAX 16
static fab_nav_map *fab_navs[FAB_NAV_MAX + 1];

static void fab_nav_free_map(fab_nav_map *m)
{
    if(!m)
    {
        return;
    }
    free(m->first);
    free(m->iv);
    free(m->patch);
    free(m);
}

/* Reads a whole pak file into memory (NUL terminated). */
static char *fab_read_file(const char *path, size_t *len)
{
    int h = openpackfile(path, packfile);
    int size;
    char *buf;

    if(h < 0)
    {
        return NULL;
    }
    size = seekpackfile(h, 0, SEEK_END);
    seekpackfile(h, 0, SEEK_SET);
    buf = malloc(size + 1);
    if(!buf)
    {
        closepackfile(h);
        return NULL;
    }
    if(readpackfile(h, buf, size) != size)
    {
        free(buf);
        closepackfile(h);
        return NULL;
    }
    closepackfile(h);
    buf[size] = 0;
    if(len)
    {
        *len = size;
    }
    return buf;
}

static fab_nav_map *fab_nav_parse(const char *path)
{
    size_t len;
    char *buf = fab_read_file(path, &len), *line, *next, *tok, *save;
    fab_nav_map *m;
    int pass, col, n, k, cap_iv = 0, cap_p = 0, last = -1;
    int *count = NULL;

    if(!buf)
    {
        printf("fab_nav_load: cannot open %s\n", path);
        return NULL;
    }
    m = calloc(1, sizeof(*m));
    strncpy(m->path, path, sizeof(m->path) - 1);
    /* two passes: sizes, then data */
    for(pass = 0; pass < 2; pass++)
    {
        char *copy = strdup(buf);

        m->niv = 0;
        m->npatch = 0;
        for(line = copy; line && *line; line = next)
        {
            next = strpbrk(line, "\r\n");
            if(next)
            {
                *next++ = 0;
                while(*next == '\r' || *next == '\n')
                {
                    next++;
                }
            }
            tok = strtok_r(line, " \t", &save);
            if(!tok || tok[0] == '#')
            {
                continue;
            }
            if(!strcmp(tok, "grid"))
            {
                m->x0 = atof(strtok_r(NULL, " \t", &save));
                m->z0 = atof(strtok_r(NULL, " \t", &save));
                m->cell = atof(strtok_r(NULL, " \t", &save));
                m->ncols = atoi(strtok_r(NULL, " \t", &save));
                if(pass == 0)
                {
                    count = calloc(m->ncols + 1, sizeof(int));
                }
            }
            else if(!strcmp(tok, "col") && count)
            {
                col = atoi(strtok_r(NULL, " \t", &save));
                n = atoi(strtok_r(NULL, " \t", &save));
                if(col < 0 || col >= m->ncols)
                {
                    continue;
                }
                if(pass == 0)
                {
                    count[col] = n;
                    m->niv += n;
                    continue;
                }
                for(k = 0; k < n; k++)
                {
                    fab_nav_iv *v = &m->iv[m->first[col] + k];

                    v->z0 = atof(strtok_r(NULL, " \t", &save));
                    v->z1 = atof(strtok_r(NULL, " \t", &save));
                    v->y0 = atof(strtok_r(NULL, " \t", &save));
                    v->y1 = atof(strtok_r(NULL, " \t", &save));
                }
            }
            else if(!strcmp(tok, "patch"))
            {
                if(pass == 0)
                {
                    m->npatch++;
                    continue;
                }
                {
                    fab_nav_patch_t *p = &m->patch[m->npatch++];

                    strncpy(p->name, strtok_r(NULL, " \t", &save), sizeof(p->name) - 1);
                    p->box = !strcmp(strtok_r(NULL, " \t", &save), "box");
                    p->cx = atof(strtok_r(NULL, " \t", &save));
                    p->cz = atof(strtok_r(NULL, " \t", &save));
                    p->a = atof(strtok_r(NULL, " \t", &save));
                    p->b = atof(strtok_r(NULL, " \t", &save));
                    p->c = atof(strtok_r(NULL, " \t", &save));
                    p->s = atof(strtok_r(NULL, " \t", &save));
                    p->ylo = atof(strtok_r(NULL, " \t", &save));
                    p->yhi = atof(strtok_r(NULL, " \t", &save));
                    p->on = atoi(strtok_r(NULL, " \t", &save));
                }
            }
        }
        free(copy);
        if(pass == 0)
        {
            if(!count)
            {
                break;
            }
            m->first = calloc(m->ncols + 1, sizeof(int));
            for(col = 0; col < m->ncols; col++)
            {
                m->first[col + 1] = m->first[col] + count[col];
            }
            m->iv = calloc(m->niv ? m->niv : 1, sizeof(fab_nav_iv));
            m->patch = calloc(m->npatch ? m->npatch : 1, sizeof(fab_nav_patch_t));
        }
    }
    (void)cap_iv;
    (void)cap_p;
    (void)last;
    free(count);
    free(buf);
    if(!m->first)
    {
        fab_nav_free_map(m);
        printf("fab_nav_load: no grid in %s\n", path);
        return NULL;
    }
    printf("fab_nav_load: %s: %d columns, %d intervals, %d patches\n", path, m->ncols, m->niv, m->npatch);
    return m;
}

static fab_nav_map *fab_nav_get(ScriptVariant **v, int n)
{
    LONG h;

    if(!fab_arg_long(v, 0, n, &h) || h < 1 || h > FAB_NAV_MAX)
    {
        return NULL;
    }
    return fab_navs[h];
}

static int fab_nav_patched(const fab_nav_map *m, float x, float y, float z)
{
    int i;

    for(i = 0; i < m->npatch; i++)
    {
        const fab_nav_patch_t *p = &m->patch[i];
        float dx, dz;

        if(!p->on || y < p->ylo || y > p->yhi)
        {
            continue;
        }
        dx = x - p->cx;
        dz = z - p->cz;
        if(p->box)
        {
            float u = dx * p->c + dz * p->s, w = -dx * p->s + dz * p->c;

            if(fabsf(u) <= p->a && fabsf(w) <= p->b)
            {
                return 1;
            }
        }
        else if(dx * dx + dz * dz <= p->a * p->a)
        {
            return 1;
        }
    }
    return 0;
}

static float fab_nav_iv_y(const fab_nav_iv *v, float z)
{
    if(v->z1 - v->z0 < 0.001f)
    {
        return v->y0;
    }
    if(z < v->z0)
    {
        z = v->z0;
    }
    if(z > v->z1)
    {
        z = v->z1;
    }
    return v->y0 + (v->y1 - v->y0) * (z - v->z0) / (v->z1 - v->z0);
}

static int fab_nav_col(const fab_nav_map *m, float x)
{
    return (int)floorf((x - m->x0) / m->cell);
}

/*
 * Nearest point of column c to (y, z): distance^2 = dz^2 + (|dy| - climb)+^2
 * (a slope is followed in plan, another floor is far). Patched points are
 * skipped by stepping out of the patch along z.
 */
static int fab_nav_col_nearest(const fab_nav_map *m, int c, float y, float z, float climb,
                               float *bd, float *bz, float *by)
{
    int k, found = 0;
    float x, h = m->cell * 0.5f;

    if(c < 0 || c >= m->ncols)
    {
        return 0;
    }
    x = m->x0 + (c + 0.5f) * m->cell;
    for(k = m->first[c]; k < m->first[c + 1]; k++)
    {
        const fab_nav_iv *v = &m->iv[k];
        float z0 = v->z0 - h, z1 = v->z1 + h, pz = z, py, e, d;

        if(pz < z0)
        {
            pz = z0;
        }
        if(pz > z1)
        {
            pz = z1;
        }
        if(m->npatch && fab_nav_patched(m, x, fab_nav_iv_y(v, pz), pz))
        {
            float a = pz, b = pz;
            int ok = 0;

            while(a >= z0 || b <= z1)
            {
                a -= m->cell;
                b += m->cell;
                if(a >= z0 && !fab_nav_patched(m, x, fab_nav_iv_y(v, a), a))
                {
                    pz = a;
                    ok = 1;
                    break;
                }
                if(b <= z1 && !fab_nav_patched(m, x, fab_nav_iv_y(v, b), b))
                {
                    pz = b;
                    ok = 1;
                    break;
                }
            }
            if(!ok)
            {
                continue;
            }
        }
        py = fab_nav_iv_y(v, pz);
        e = fabsf(py - y) - climb;
        if(e < 0)
        {
            e = 0;
        }
        d = (pz - z) * (pz - z) + e * e;
        if(!found || d < *bd)
        {
            *bd = d;
            *bz = pz;
            *by = py;
            found = 1;
        }
    }
    return found;
}

static int fab_nav_sample_pt(const fab_nav_map *m, float x, float y, float z, float maxd, float climb,
                             float *ox, float *oy, float *oz)
{
    int c = fab_nav_col(m, x), k, side, kmax = (int)floorf(maxd / m->cell) + 1, found = 0;
    float best = maxd * maxd, d, pz, py, cx, dx;

    for(k = 0; k <= kmax; k++)
    {
        dx = (k - 1) * m->cell;
        if(k > 0 && found && dx * dx >= best)
        {
            break;
        }
        for(side = -1; side <= 1; side += 2)
        {
            if(k == 0 && side > 0)
            {
                continue;
            }
            if(!fab_nav_col_nearest(m, c + k * side, y, z, climb, &d, &pz, &py))
            {
                continue;
            }
            cx = (k == 0) ? x : m->x0 + (c + k * side + 0.5f) * m->cell - side * m->cell * 0.5f;
            d += (cx - x) * (cx - x);
            if(d <= best)
            {
                best = d;
                *ox = cx;
                *oy = py;
                *oz = pz;
                found = 1;
            }
        }
    }
    return found;
}

static int fab_nav_floor_at(const fab_nav_map *m, float x, float y, float z, float *out)
{
    int c = fab_nav_col(m, x), k, found = 0;
    float h = m->cell * 0.5f, best = -1e9f;

    if(c < 0 || c >= m->ncols)
    {
        return 0;
    }
    for(k = m->first[c]; k < m->first[c + 1]; k++)
    {
        const fab_nav_iv *v = &m->iv[k];
        float fy;

        if(z < v->z0 - h || z > v->z1 + h)
        {
            continue;
        }
        fy = fab_nav_iv_y(v, z);
        if(fy <= y + 1.0f && fy > best)
        {
            best = fy;
            found = 1;
        }
    }
    if(found)
    {
        *out = best;
    }
    return found;
}

static int fab_nav_on(const fab_nav_map *m, float x, float y, float z)
{
    int c = fab_nav_col(m, x), k;
    float h = m->cell * 0.5f;

    if(c < 0 || c >= m->ncols)
    {
        return 0;
    }
    for(k = m->first[c]; k < m->first[c + 1]; k++)
    {
        const fab_nav_iv *v = &m->iv[k];
        float fy;

        if(z < v->z0 - h || z > v->z1 + h)
        {
            continue;
        }
        fy = fab_nav_iv_y(v, z);
        if(fabsf(fy - y) <= 1.0f && !(m->npatch && fab_nav_patched(m, x, fy, z)))
        {
            return 1;
        }
    }
    return 0;
}

//fab_nav_load(path)
HRESULT fab_nav_load(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    const char *path = fab_arg_str(varlist, 0, paramCount);
    int i, slot = 0;
    fab_nav_map *m;

    if(!path)
    {
        printf("Function requires a path: fab_nav_load(path)\n");
        *pretvar = NULL;
        return E_FAIL;
    }
    for(i = 1; i <= FAB_NAV_MAX; i++)
    {
        if(fab_navs[i] && !strcmp(fab_navs[i]->path, path))
        {
            fab_ret_long(pretvar, i);
            return S_OK;
        }
        if(!fab_navs[i] && !slot)
        {
            slot = i;
        }
    }
    if(!slot)
    {
        /* reuse the oldest slot */
        slot = 1;
        fab_nav_free_map(fab_navs[1]);
        fab_navs[1] = NULL;
    }
    m = fab_nav_parse(path);
    fab_navs[slot] = m;
    fab_ret_long(pretvar, m ? slot : 0);
    return S_OK;
}

//fab_nav_free(h)
HRESULT fab_nav_free(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG h;

    *pretvar = NULL;
    if(fab_arg_long(varlist, 0, paramCount, &h) && h >= 1 && h <= FAB_NAV_MAX)
    {
        fab_nav_free_map(fab_navs[h]);
        fab_navs[h] = NULL;
    }
    return S_OK;
}

//fab_nav_sample(h, x, y, z, maxd, climb, out)
HRESULT fab_nav_sample(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    fab_nav_map *m = fab_nav_get(varlist, paramCount);
    DOUBLE x, y, z, d, climb;
    Varlist *out = fab_arg_array(varlist, 6, paramCount);
    float ox = 0, oy = 0, oz = 0;

    if(!m || !out || !fab_arg_double(varlist, 1, paramCount, &x) || !fab_arg_double(varlist, 2, paramCount, &y)
       || !fab_arg_double(varlist, 3, paramCount, &z) || !fab_arg_double(varlist, 4, paramCount, &d)
       || !fab_arg_double(varlist, 5, paramCount, &climb))
    {
        printf("Function requires: fab_nav_sample(handle, x, y, z, maxdist, climb, out_array)\n");
        *pretvar = NULL;
        return E_FAIL;
    }
    if(!fab_nav_sample_pt(m, x, y, z, d, climb, &ox, &oy, &oz))
    {
        fab_ret_long(pretvar, 0);
        return S_OK;
    }
    fab_array_set_double(out, 0, ox);
    fab_array_set_double(out, 1, oy);
    fab_array_set_double(out, 2, oz);
    fab_ret_long(pretvar, 1);
    return S_OK;
}

//fab_nav_floor(h, x, y, z)
HRESULT fab_nav_floor(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    fab_nav_map *m = fab_nav_get(varlist, paramCount);
    DOUBLE x, y, z;
    float f;

    if(!m || !fab_arg_double(varlist, 1, paramCount, &x) || !fab_arg_double(varlist, 2, paramCount, &y)
       || !fab_arg_double(varlist, 3, paramCount, &z))
    {
        printf("Function requires: fab_nav_floor(handle, x, y, z)\n");
        *pretvar = NULL;
        return E_FAIL;
    }
    fab_ret_double(pretvar, fab_nav_floor_at(m, x, y, z, &f) ? f : y);
    return S_OK;
}

//fab_nav_raycast(h, ax, az, bx, bz, y, step, out)
HRESULT fab_nav_raycast(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    fab_nav_map *m = fab_nav_get(varlist, paramCount);
    DOUBLE ax, az, bx, bz, y, step;
    Varlist *out = fab_arg_array(varlist, 7, paramCount);
    double len, t, x, z, lx, lz;
    float f;
    int i, n, blocked = 0;

    if(!m || !out || !fab_arg_double(varlist, 1, paramCount, &ax) || !fab_arg_double(varlist, 2, paramCount, &az)
       || !fab_arg_double(varlist, 3, paramCount, &bx) || !fab_arg_double(varlist, 4, paramCount, &bz)
       || !fab_arg_double(varlist, 5, paramCount, &y) || !fab_arg_double(varlist, 6, paramCount, &step) || step <= 0)
    {
        printf("Function requires: fab_nav_raycast(handle, ax, az, bx, bz, y, step, out_array)\n");
        *pretvar = NULL;
        return E_FAIL;
    }
    len = sqrt((bx - ax) * (bx - ax) + (bz - az) * (bz - az));
    lx = ax;
    lz = az;
    n = (int)floor(len / step) + 1;
    for(i = 1; i <= n && len > 0; i++)
    {
        t = i * step / len;
        if(t > 1)
        {
            t = 1;
        }
        x = ax + (bx - ax) * t;
        z = az + (bz - az) * t;
        if(!fab_nav_floor_at(m, x, y, z, &f))
        {
            f = y;
        }
        if(!fab_nav_on(m, x, f, z))
        {
            blocked = 1;
            break;
        }
        lx = x;
        lz = z;
        y = f;
    }
    fab_array_set_double(out, 0, blocked ? lx : bx);
    fab_array_set_double(out, 1, blocked ? lz : bz);
    fab_ret_long(pretvar, blocked);
    return S_OK;
}


/* the segment a -> b on the walk map at about height y (fab_nav_raycast's test) */
static int fab_nav_clear_y(const fab_nav_map *m, double ax, double az, double bx, double bz, float y, float *ey);

static int fab_nav_clear(const fab_nav_map *m, double ax, double az, double bx, double bz, float y)
{
    float ey;

    return fab_nav_clear_y(m, ax, az, bx, bz, y, &ey);
}

/* the same, with the floor height reached at b in *ey */
static int fab_nav_clear_y(const fab_nav_map *m, double ax, double az, double bx, double bz, float y, float *ey)
{
    double len = sqrt((bx - ax) * (bx - ax) + (bz - az) * (bz - az)), step = m->cell * 0.5, t;
    int i, n = (int)floor(len / step) + 1;
    float f;

    *ey = y;

    for(i = 1; i <= n && len > 0; i++)
    {
        double x, z;

        t = i * step / len;
        if(t > 1)
        {
            t = 1;
        }
        x = ax + (bx - ax) * t;
        z = az + (bz - az) * t;
        if(!fab_nav_floor_at(m, x, y, z, &f))
        {
            f = y;
        }
        if(!fab_nav_on(m, x, f, z))
        {
            return 0;
        }
        y = f;
    }
    *ey = y;
    return 1;
}

#define FAB_NP_MARGIN 20.0

static int fab_nav_path_search(const fab_nav_map *m, double ax, double az, double bx, double bz, float y,
                               int hasby, float by, float *ox, float *oz);

//fab_nav_path(h, ax, az, bx, bz, y, out): Utils.GetFirstPathNode - the first
//corner of a shortest walkable path from a to b (A* on the map's cells, 8
//neighbours, within FAB_NP_MARGIN units around both, then the farthest path
//cell seen straight from a; a point off the map first goes back to its
//nearest point); out[0..1]; returns 1 when found (b itself when the way is
//clear), 0 when no path (out = b). The answer is kept while a and b stay in
//their cells.
//fab_nav_path(h, ax, az, bx, bz, y, out, by): b is on the floor at height by
//(a balcony over the floor a stands on, reached by its stairs). The search
//then keeps two floors per cell (the ground under the stairs and the stairs)
//and ends on b's floor (within 1.5 u of by).
HRESULT fab_nav_path(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    fab_nav_map *m = fab_nav_get(varlist, paramCount);
    DOUBLE ax, az, bx, bz, y, by = 0;
    Varlist *out = fab_arg_array(varlist, 6, paramCount);
    float cell, ey;
    int res, hasby = paramCount > 7 && fab_arg_double(varlist, 7, paramCount, &by);

    if(!m || !out || !fab_arg_double(varlist, 1, paramCount, &ax) || !fab_arg_double(varlist, 2, paramCount, &az)
       || !fab_arg_double(varlist, 3, paramCount, &bx) || !fab_arg_double(varlist, 4, paramCount, &bz)
       || !fab_arg_double(varlist, 5, paramCount, &y))
    {
        printf("Function requires: fab_nav_path(handle, ax, az, bx, bz, y, out_array)\n");
        *pretvar = NULL;
        return E_FAIL;
    }
    fab_array_set_double(out, 0, bx);
    fab_array_set_double(out, 1, bz);
    if(fab_nav_clear_y(m, ax, az, bx, bz, (float)y, &ey) && (!hasby || fabsf(ey - (float)by) <= 1.5f))
    {
        fab_ret_long(pretvar, 1);
        return S_OK;
    }
    {
        /* a off the map (pushed there): first back to its nearest point */
        float f, ox, oy, oz;

        if(!fab_nav_floor_at(m, (float)ax, (float)y, (float)az, &f))
        {
            f = (float)y;
        }
        if(!fab_nav_on(m, (float)ax, f, (float)az))
        {
            /* (a point on the edge of two columns can be off the map here
               and on it for the sample, which then answers a itself: an
               actor sent to where it stands never moves; search from it) */
            if(fab_nav_sample_pt(m, (float)ax, (float)y, (float)az, 3.0f, 0.5f, &ox, &oy, &oz)
               && (ox - (float)ax) * (ox - (float)ax) + (oz - (float)az) * (oz - (float)az) > 0.0004f)
            {
                fab_array_set_double(out, 0, ox);
                fab_array_set_double(out, 1, oz);
                fab_ret_long(pretvar, 1);
                return S_OK;
            }
        }
    }
    cell = m->cell;
    {
        /* the last answer while a and b stay in their cells */
        static const fab_nav_map *lm = NULL;
        static int la = -1, lb = -1, lr = 0, lh = 0;
        static float lx = 0, lz = 0, lby = 0;
        int ca = (int)floor(ax / cell) * 65536 + (int)floor(az / cell), cb = (int)floor(bx / cell) * 65536 + (int)floor(bz / cell);

        if(lm == m && la == ca && lb == cb && lh == hasby && (!hasby || fabsf(lby - (float)by) < 0.5f))
        {
            fab_array_set_double(out, 0, lx);
            fab_array_set_double(out, 1, lz);
            fab_ret_long(pretvar, lr);
            return S_OK;
        }
        lm = m;
        la = ca;
        lb = cb;
        lh = hasby;
        lby = (float)by;
        res = fab_nav_path_search(m, ax, az, bx, bz, (float)y, hasby, (float)by, &lx, &lz);
        lr = res;
        fab_array_set_double(out, 0, lx);
        fab_array_set_double(out, 1, lz);
        fab_ret_long(pretvar, res);
        return S_OK;
    }
}

/* A* of fab_nav_path: 1 and the first corner in (*ox, *oz), or 0 (b) */
static int fab_nav_path_search(const fab_nav_map *m, double ax, double az, double bx, double bz, float y,
                               int hasby, float by, float *ox, float *oz)
{
    /* states: cell * nl + layer; with a target floor two floors per cell */
    int nl = hasby ? 2 : 1, fs = -1;
    float cell = m->cell, x0, z0, *g = NULL, *fl = NULL, *hf = NULL;
    int nx, nz, n, sa, sb, found = 0, *par = NULL, *heap = NULL, hn = 0, hcap, res = 0;
    unsigned char *st = NULL;

    *ox = (float)bx;
    *oz = (float)bz;
    x0 = (float)((ax < bx ? ax : bx) - FAB_NP_MARGIN);
    z0 = (float)((az < bz ? az : bz) - FAB_NP_MARGIN);
    nx = (int)(((ax > bx ? ax : bx) + FAB_NP_MARGIN - x0) / cell) + 1;
    nz = (int)(((az > bz ? az : bz) + FAB_NP_MARGIN - z0) / cell) + 1;
    if(nx < 2 || nz < 2 || (long)nx * nz > 2000000)
    {
        return 0;
    }
    n = nx * nz * nl;
    g = malloc(sizeof(float) * n);
    fl = malloc(sizeof(float) * n);
    par = malloc(sizeof(int) * n);
    hcap = n * 4;
    heap = malloc(sizeof(int) * hcap);
    hf = malloc(sizeof(float) * n);
    st = calloc(n, 1);              /* 0 new, 1 open, 2 closed, 3 blocked */
    if(!g || !fl || !par || !heap || !hf || !st)
    {
        goto done;
    }
#define FAB_NP_X(k) (x0 + (((k) / nl) % nx + 0.5f) * cell)
#define FAB_NP_Z(k) (z0 + (((k) / nl) / nx + 0.5f) * cell)
#define FAB_NP_H(k) (sqrtf((FAB_NP_X(k) - (float)bx) * (FAB_NP_X(k) - (float)bx) + (FAB_NP_Z(k) - (float)bz) * (FAB_NP_Z(k) - (float)bz)))
    sa = ((int)((az - z0) / cell) * nx + (int)((ax - x0) / cell)) * nl;
    sb = (int)((bz - z0) / cell) * nx + (int)((bx - x0) / cell);
    g[sa] = 0;
    fl[sa] = y;
    par[sa] = -1;
    st[sa] = 1;
    hf[sa] = FAB_NP_H(sa);
    heap[hn++] = sa;
    while(hn > 0)
    {
        int cur, k, dx, dz, cx, cz;

        /* pop the open cell of least g + h (binary heap; stale entries skipped) */
        cur = heap[0];
        heap[0] = heap[--hn];
        for(k = 0;;)
        {
            int l = 2 * k + 1, r = l + 1, mn = k, t;

            if(l < hn && hf[heap[l]] < hf[heap[mn]])
            {
                mn = l;
            }
            if(r < hn && hf[heap[r]] < hf[heap[mn]])
            {
                mn = r;
            }
            if(mn == k)
            {
                break;
            }
            t = heap[k];
            heap[k] = heap[mn];
            heap[mn] = t;
            k = mn;
        }
        if(st[cur] == 2)
        {
            continue;
        }
        st[cur] = 2;
        if(cur / nl == sb && (!hasby || fabsf(fl[cur] - by) <= 1.5f))
        {
            found = 1;
            fs = cur;
            break;
        }
        cx = (cur / nl) % nx;
        cz = (cur / nl) / nx;
        for(dz = -1; dz <= 1; dz++)
        {
            for(dx = -1; dx <= 1; dx++)
            {
                int nb, nbc, L, ex = cx + dx, ez = cz + dz;
                float px, pz, f, ng;

                if((!dx && !dz) || ex < 0 || ez < 0 || ex >= nx || ez >= nz)
                {
                    continue;
                }
                nbc = ez * nx + ex;
                if(nl == 1 && st[nbc] >= 2)
                {
                    continue;
                }
                px = FAB_NP_X(nbc * nl);
                pz = FAB_NP_Z(nbc * nl);
                if(!fab_nav_floor_at(m, px, fl[cur], pz, &f))
                {
                    f = fl[cur];
                }
                if(nbc == sb && hasby && fabsf(f - by) > 1.5f && fabsf(fl[cur] - by) <= 1.5f)
                {
                    /* b stands just off its floor's edge: its cell from that floor */
                    f = fl[cur];
                }
                if(!(nbc == sb && (!hasby || fabsf(f - by) <= 1.5f)) && !fab_nav_on(m, px, f, pz))
                {
                    if(nl == 1)
                    {
                        st[nbc] = 3;
                    }
                    continue;
                }
                nb = nbc;
                if(nl > 1)
                {
                    /* the cell's state of this floor, or a free one */
                    nb = -1;
                    for(L = 0; L < nl; L++)
                    {
                        if(st[nbc * nl + L] == 0 || fabsf(fl[nbc * nl + L] - f) <= 1.0f)
                        {
                            nb = nbc * nl + L;
                            break;
                        }
                    }
                    if(nb < 0 || st[nb] >= 2)
                    {
                        continue;
                    }
                }
                ng = g[cur] + cell * ((dx && dz) ? 1.41421356f : 1.0f);
                if(st[nb] == 1 && ng >= g[nb])
                {
                    continue;
                }
                g[nb] = ng;
                fl[nb] = f;
                par[nb] = cur;
                st[nb] = 1;
                hf[nb] = ng + FAB_NP_H(nb);
                if(hn < hcap)
                {
                    /* push (a cell may be in the heap twice: the old entry is
                       popped later and skipped as closed) */
                    int c2 = hn++;

                    heap[c2] = nb;
                    while(c2 > 0 && hf[heap[(c2 - 1) / 2]] > hf[heap[c2]])
                    {
                        int t = heap[c2];

                        heap[c2] = heap[(c2 - 1) / 2];
                        heap[(c2 - 1) / 2] = t;
                        c2 = (c2 - 1) / 2;
                    }
                }
            }
        }
    }
    if(found)
    {
        /* string pulling: the farthest cell of the path seen from a */
        int k, best;
        float ey;

        if(fs < 0)
        {
            fs = sb * nl;
        }
        k = fs;
        best = fs;
        while(k >= 0 && k != sa)
        {
            if(fab_nav_clear_y(m, ax, az, FAB_NP_X(k), FAB_NP_Z(k), y, &ey) && (!hasby || fabsf(ey - fl[k]) <= 1.0f))
            {
                best = k;
                break;
            }
            k = par[k];
        }
        if(best != fs)
        {
            *ox = FAB_NP_X(best);
            *oz = FAB_NP_Z(best);
        }
        else if(k != fs)
        {
            /* nothing seen straight (a starts at a wall): the first step */
            int f1 = fs;

            for(k = fs; k >= 0 && par[k] != sa && par[k] >= 0; k = par[k])
            {
                f1 = par[k];
            }
            *ox = FAB_NP_X(f1);
            *oz = FAB_NP_Z(f1);
        }
        res = 1;
    }
#undef FAB_NP_X
#undef FAB_NP_Z
#undef FAB_NP_H
done:
    free(g);
    free(fl);
    free(par);
    free(heap);
    free(hf);
    free(st);
    return res;
}

//fab_nav_patch(h, name, on)
HRESULT fab_nav_patch(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    fab_nav_map *m = fab_nav_get(varlist, paramCount);
    const char *name = fab_arg_str(varlist, 1, paramCount);
    LONG on;
    int i, found = 0;

    if(!m || !name || !fab_arg_long(varlist, 2, paramCount, &on))
    {
        printf("Function requires: fab_nav_patch(handle, name, on)\n");
        *pretvar = NULL;
        return E_FAIL;
    }
    for(i = 0; i < m->npatch; i++)
    {
        /* "<name>" and its numbered twins "<name>#<k>" (one owner, several obstacles) */
        size_t ln = strlen(name);
        if(!strcmp(m->patch[i].name, name)
           || (!strncmp(m->patch[i].name, name, ln) && m->patch[i].name[ln] == '#'))
        {
            m->patch[i].on = on ? 1 : 0;
            found = 1;
        }
    }
    fab_ret_long(pretvar, found);
    return S_OK;
}

/* ================================================================= camera */

static int fab_cam_on = 0;
static float fab_cam_x = 0, fab_cam_y = 0;

//fab_camera(on, x, y)
HRESULT fab_camera(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG on = 0;
    DOUBLE x = 0, y = 0;

    fab_arg_long(varlist, 0, paramCount, &on);
    fab_arg_double(varlist, 1, paramCount, &x);
    fab_arg_double(varlist, 2, paramCount, &y);
    fab_cam_on = on ? 1 : 0;
    fab_cam_x = x;
    fab_cam_y = y;
    *pretvar = NULL;
    return S_OK;
}

/* Called by the engine right after update_scroller(). */
void fab_camera_apply(void)
{
    if(!fab_cam_on || !level)
    {
        return;
    }
    advancex = fab_cam_x;
    advancey = fab_cam_y;
    if(advancex < 0)
    {
        advancex = 0;
    }
    if(advancey < 0)
    {
        advancey = 0;
    }
    level->pos = (int)advancex;
}


/* ============================================================ post effects */

static int fab_pfx_on = 0, fab_pfx_curves_on = 0, fab_pfx_n = 0, fab_pfx_have_curves = 0;
static int fab_pfx_zsplit = 0, fab_pfx_zsplit_set = 0;
static unsigned char *fab_pfx_lut = NULL;
static unsigned char fab_pfx_curves[3][256];
static double fab_pfx_intensity = 0.0, fab_pfx_threshold = 0.5, fab_pfx_spread = 2.5;
/* the anamorphic lens flare (Bloom.lensflareMode 1) */
static double fab_fl_intensity = 0.0, fab_fl_threshold = 0.3, fab_fl_sat = 0.75, fab_fl_stretch = 2.5;
static double fab_fl_col[4] = {0.4, 0.4, 0.8, 0.75};
static unsigned char *fab_pfx_a = NULL;        /* graded frame before the bloom, RGB */
/* duel bullet time (fab_postfx_bullet / fab_postfx_lofi) */
static int fab_bt_vig = 0, fab_bt_box = 0;
static double fab_bt_dark = 0, fab_bt_sharp = 0, fab_bt_contrast = 0, fab_bt_red = 1, fab_bt_density = 0,
              fab_bt_aspect = 16.0 / 9.0, fab_bt_lofi_amount = 0.17;
static unsigned char *fab_bt_lofi = NULL;      /* 16^3 RGB */
/* screen-quad fade (a level-complete wipe): F, shader time, noise 512^2 */
static double fab_sq_fade = 0, fab_sq_time = 0;
static unsigned char *fab_sq_noise = NULL;
/* Colorful Grayscale: blend amount, 0 off */
static double fab_gs_amount = 0;

/* Direct-mapped cache of graded colours (pixel art: few colours per frame). */
#define FAB_PFX_CACHE 65536
static unsigned int fab_pfx_ckey[FAB_PFX_CACHE];
static unsigned char fab_pfx_cval[FAB_PFX_CACHE][3];

static int fab_postfx_grading(void)
{
    return fab_pfx_on && fab_pfx_lut;
}

int fab_postfx_active(void)
{
    /* the screen quad's fade too: the level complete wipe of a level
       without grading) */
    return fab_postfx_grading() || fab_gs_amount > 0 || (fab_sq_fade > 0 && fab_sq_noise);
}

int fab_postfx_split(void)
{
    return fab_pfx_zsplit_set ? fab_pfx_zsplit : HUD_Z;
}

HRESULT fab_postfx_load(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    const char *lp = fab_arg_str(varlist, 0, paramCount), *cp = fab_arg_str(varlist, 1, paramCount);
    size_t len = 0;
    char *buf;
    int n;

    fab_ret_long(pretvar, 0);
    /* a level's post effects start without the lens flare (fab_postfx_flare) */
    fab_fl_intensity = 0.0;
    if(!lp)
    {
        return S_OK;
    }
    buf = fab_read_file(lp, &len);
    if(!buf)
    {
        printf("fab_postfx_load: cannot open %s\n", lp);
        return S_OK;
    }
    for(n = 2; n <= 256 && (size_t)n * n * n * 3 < len; n++)
    {
    }
    if((size_t)n * n * n * 3 != len)
    {
        printf("fab_postfx_load: %s is not an N^3 RGB table (%d bytes)\n", lp, (int)len);
        free(buf);
        return S_OK;
    }
    free(fab_pfx_lut);
    fab_pfx_lut = (unsigned char *)buf;
    memset(fab_pfx_ckey, 0, sizeof(fab_pfx_ckey));
    fab_pfx_n = n;
    fab_pfx_have_curves = 0;
    if(cp && cp[0])
    {
        buf = fab_read_file(cp, &len);
        if(buf && len == 768)
        {
            memcpy(fab_pfx_curves, buf, 768);
            fab_pfx_have_curves = 1;
        }
        else
        {
            printf("fab_postfx_load: bad curves file %s\n", cp);
        }
        free(buf);
    }
    fab_ret_long(pretvar, 1);
    return S_OK;
}

HRESULT fab_postfx(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG on = 0, curves = 1;

    fab_arg_long(varlist, 0, paramCount, &on);
    fab_arg_long(varlist, 1, paramCount, &curves);
    fab_pfx_on = on ? 1 : 0;
    fab_pfx_curves_on = curves ? 1 : 0;
    *pretvar = NULL;
    return S_OK;
}

HRESULT fab_postfx_bloom(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    DOUBLE i = 0, t = 0.5, s = 2.5;

    fab_arg_double(varlist, 0, paramCount, &i);
    fab_arg_double(varlist, 1, paramCount, &t);
    if(paramCount > 2)
    {
        fab_arg_double(varlist, 2, paramCount, &s);
    }
    fab_pfx_intensity = i;
    fab_pfx_threshold = t;
    fab_pfx_spread = s;
    *pretvar = NULL;
    return S_OK;
}

HRESULT fab_postfx_flare(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    DOUBLE v = 0;
    int i;

    fab_arg_double(varlist, 0, paramCount, &v);
    fab_fl_intensity = v;
    if(paramCount > 1 && fab_arg_double(varlist, 1, paramCount, &v))
    {
        fab_fl_threshold = v;
    }
    if(paramCount > 2 && fab_arg_double(varlist, 2, paramCount, &v))
    {
        fab_fl_sat = v;
    }
    for(i = 0; i < 4; i++)
    {
        if(paramCount > 3 + i && fab_arg_double(varlist, 3 + i, paramCount, &v))
        {
            fab_fl_col[i] = v;
        }
    }
    if(paramCount > 7 && fab_arg_double(varlist, 7, paramCount, &v))
    {
        fab_fl_stretch = v;
    }
    *pretvar = NULL;
    return S_OK;
}

/*
 * The anamorphic flare of Unity's Bloom (Standard Assets, legacy): the
 * quarter-size image's bright part (above the threshold, its saturation
 * scaled: lerp(luminance, colour, saturation)) tinted by flareColorA x a x
 * intensity, stretched horizontally (three stretch passes of growing width,
 * then hollywoodFlareBlurIterations 2 blurs: here box blurs of the same
 * reach, stretchWidth x {1, 2, 4, 2, 2} quarter-size texels x 4) and added
 * to the bloom (which the bloom intensity then scales).
 */
static void fab_fl_hblur(int *a, int w, int h, int r, int *tmp)
{
    int x, y, c, k, n = 2 * r + 1;

    for(y = 0; y < h; y++)
    {
        for(c = 0; c < 3; c++)
        {
            int sum = 0;
            for(k = -r; k <= r; k++)
            {
                int xx = k < 0 ? 0 : (k >= w ? w - 1 : k);
                sum += a[(y * w + xx) * 3 + c];
            }
            for(x = 0; x < w; x++)
            {
                int xo = x - r, xi = x + r + 1;
                tmp[(y * w + x) * 3 + c] = sum / n;
                xo = xo < 0 ? 0 : (xo >= w ? w - 1 : xo);
                xi = xi < 0 ? 0 : (xi >= w ? w - 1 : xi);
                sum += a[(y * w + xi) * 3 + c] - a[(y * w + xo) * 3 + c];
            }
        }
    }
    memcpy(a, tmp, (size_t)w * h * 3 * sizeof(int));
}

static void fab_fl_add(const unsigned char *src, unsigned char *bloom, int w, int h)
{
    int *a, *tmp, x, i, th = (int)(fab_fl_threshold * 255 + 0.5);
    double k = fab_fl_col[3] * fab_fl_intensity;
    static const int mul[5] = {1, 2, 4, 2, 2};

    a = malloc((size_t)w * h * 3 * sizeof(int));
    tmp = malloc((size_t)w * h * 3 * sizeof(int));
    if(!a || !tmp)
    {
        free(a);
        free(tmp);
        return;
    }
    for(x = 0; x < w * h; x++)
    {
        const unsigned char *s = src + x * 3;
        int r = s[0] > th ? s[0] - th : 0, g = s[1] > th ? s[1] - th : 0, b = s[2] > th ? s[2] - th : 0;
        double l = 0.299 * r + 0.587 * g + 0.114 * b;
        a[x * 3 + 0] = (int)((l + (r - l) * fab_fl_sat) * fab_fl_col[0] * k * 256);
        a[x * 3 + 1] = (int)((l + (g - l) * fab_fl_sat) * fab_fl_col[1] * k * 256);
        a[x * 3 + 2] = (int)((l + (b - l) * fab_fl_sat) * fab_fl_col[2] * k * 256);
    }
    for(i = 0; i < 5; i++)
    {
        int r = (int)(fab_fl_stretch * mul[i] * 4 * w / 160.0 + 0.5);
        fab_fl_hblur(a, w, h, r < 1 ? 1 : r, tmp);
    }
    for(x = 0; x < w * h * 3; x++)
    {
        int v = bloom[x] + (a[x] >> 8);
        bloom[x] = (unsigned char)(v > 255 ? 255 : (v < 0 ? 0 : v));
    }
    free(a);
    free(tmp);
}

//fab_quit(): quit the game (the main menu's QUIT, Application.Quit): the
//engine shuts down (its save, the logs) and the frontend closes the core
//(RETRO_ENVIRONMENT_SHUTDOWN); never returns
HRESULT fab_quit(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    *pretvar = NULL;
    borShutdown(0, "");
    return S_OK;
}

HRESULT fab_rumble(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG port = 0, ms = 0;

    fab_arg_long(varlist, 0, paramCount, &port);
    fab_arg_long(varlist, 1, paramCount, &ms);
    if(port >= 0 && port < MAX_PLAYERS && savedata.joyrumble[port])
    {
        control_rumble((int)port, 1, (int)ms);
    }
    *pretvar = NULL;
    return S_OK;
}

HRESULT fab_postfx_zsplit(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG z = 0;

    if(fab_arg_long(varlist, 0, paramCount, &z))
    {
        fab_pfx_zsplit = (int)z;
        fab_pfx_zsplit_set = 1;
    }
    *pretvar = NULL;
    return S_OK;
}


HRESULT fab_postfx_bullet(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG vig = 0, box = 0;
    DOUBLE d = 0, sh = 0, c = 0, r = 1, den = 0, asp = 16.0 / 9.0;

    fab_arg_long(varlist, 0, paramCount, &vig);
    fab_arg_double(varlist, 1, paramCount, &d);
    fab_arg_double(varlist, 2, paramCount, &sh);
    fab_arg_double(varlist, 3, paramCount, &c);
    fab_arg_double(varlist, 4, paramCount, &r);
    fab_arg_double(varlist, 5, paramCount, &den);
    fab_arg_long(varlist, 6, paramCount, &box);
    fab_arg_double(varlist, 7, paramCount, &asp);
    fab_bt_vig = vig ? 1 : 0;
    fab_bt_dark = d;
    fab_bt_sharp = sh;
    fab_bt_contrast = c;
    fab_bt_red = r;
    fab_bt_density = den;
    fab_bt_box = box ? 1 : 0;
    fab_bt_aspect = asp > 0 ? asp : 16.0 / 9.0;
    *pretvar = NULL;
    return S_OK;
}

/*
 * fab_postfx_grayscale(amount): Colorful's Grayscale on the camera's image,
 * after the grading (lum = 0.299 r + 0.587 g + 0.114 b, rgb = lerp(rgb, lum,
 * amount)); 0 = off. Works without the grading table.
 */
HRESULT fab_postfx_grayscale(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    DOUBLE a = 0;

    fab_arg_double(varlist, 0, paramCount, &a);
    fab_gs_amount = a < 0 ? 0 : (a > 1 ? 1 : a);
    *pretvar = NULL;
    return S_OK;
}

static void fab_gs_apply(unsigned char *a, int W, int H)
{
    int i, n = W * H, k = (int)(fab_gs_amount * 256 + 0.5);

    if(k <= 0)
    {
        return;
    }
    for(i = 0; i < n; i++, a += 3)
    {
        int l = (299 * a[0] + 587 * a[1] + 114 * a[2] + 500) / 1000;
        a[0] = (unsigned char)(a[0] + (((l - a[0]) * k) >> 8));
        a[1] = (unsigned char)(a[1] + (((l - a[1]) * k) >> 8));
        a[2] = (unsigned char)(a[2] + (((l - a[2]) * k) >> 8));
    }
}

static void fab_lut3(const unsigned char *L, int n, const unsigned char *src, unsigned char *dst);

/* The post LUT (after the bloom and the bullet-time effects) and the static
   contrast vignette (CC_ContrastVignette enabled in the scene) of a camera
   chain. */
static unsigned char *fab_pp_lut = NULL;
static int fab_pp_n = 0, fab_pv_on = 0;
static double fab_pv_c[2], fab_pv_d[4], fab_pv_k[3];
static unsigned int fab_pp_ckey[FAB_PFX_CACHE];
static unsigned char fab_pp_cval[FAB_PFX_CACHE][3];

//fab_postfx_post(path): an N^3 RGB table applied after the bloom ("" none)
HRESULT fab_postfx_post(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    const char *lp = fab_arg_str(varlist, 0, paramCount);
    size_t len = 0;
    char *buf;
    int n;

    fab_ret_long(pretvar, 0);
    free(fab_pp_lut);
    fab_pp_lut = NULL;
    fab_pp_n = 0;
    if(!lp || !lp[0])
    {
        return S_OK;
    }
    buf = fab_read_file(lp, &len);
    if(!buf)
    {
        printf("fab_postfx_post: cannot open %s\n", lp);
        return S_OK;
    }
    for(n = 2; n <= 256 && (size_t)n * n * n * 3 < len; n++)
    {
    }
    if((size_t)n * n * n * 3 != len)
    {
        printf("fab_postfx_post: %s is not an N^3 RGB table (%d bytes)\n", lp, (int)len);
        free(buf);
        return S_OK;
    }
    fab_pp_lut = (unsigned char *)buf;
    fab_pp_n = n;
    memset(fab_pp_ckey, 0, sizeof(fab_pp_ckey));
    fab_ret_long(pretvar, 1);
    return S_OK;
}

//fab_postfx_vignette(on, cx, cy, sharpness, darkness, contrast, kr, kg, kb, edge): a static
//CC_ContrastVignette after the post LUT
HRESULT fab_postfx_vignette(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG on = 0;
    DOUBLE v[9] = {0.5, 0.5, 0, 0, 0, 1, 1, 1, 0};
    int i;

    fab_arg_long(varlist, 0, paramCount, &on);
    for(i = 0; i < 9; i++)
    {
        fab_arg_double(varlist, i + 1, paramCount, &v[i]);
    }
    fab_pv_on = on != 0;
    fab_pv_c[0] = v[0];
    fab_pv_c[1] = v[1];
    fab_pv_d[0] = v[2] * 0.01;
    fab_pv_d[1] = v[3] * 0.02;
    fab_pv_d[2] = v[4] * 0.01;
    fab_pv_d[3] = v[8] * 0.01;
    fab_pv_k[0] = v[5];
    fab_pv_k[1] = v[6];
    fab_pv_k[2] = v[7];
    *pretvar = NULL;
    return S_OK;
}

static void fab_pp_apply(unsigned char *a, int W, int H)
{
    int x, y, ch;

    if(fab_pp_lut)
    {
        for(y = 0; y < W * H; y++)
        {
            unsigned char *p = a + (size_t)y * 3;
            unsigned int key = p[0] | (p[1] << 8) | (p[2] << 16) | 0x1000000u;
            unsigned int h = (key * 2654435761u) >> 16;

            if(fab_pp_ckey[h] != key)
            {
                fab_lut3(fab_pp_lut, fab_pp_n, p, fab_pp_cval[h]);
                fab_pp_ckey[h] = key;
            }
            p[0] = fab_pp_cval[h][0];
            p[1] = fab_pp_cval[h][1];
            p[2] = fab_pp_cval[h][2];
        }
    }
    if(!fab_pv_on)
    {
        return;
    }
    /* Hidden/CC_ContrastVignette: d = |uv - center| (uv y up),
       t = sat((d (Dx + Dy) - 0.8) / (Dx 0.799 - 0.8)), m = t^2 (3 - 2t),
       out = ((c - k) (1 - Dz (m - 1) - Dw) + k) m; the factor per row and
       column is cached in m per pixel */
    for(y = 0; y < H; y++)
    {
        double vy = (H - 1 - y + 0.5) / H - fab_pv_c[1];
        for(x = 0; x < W; x++)
        {
            unsigned char *p = a + ((size_t)y * W + x) * 3;
            double vx = (x + 0.5) / W - fab_pv_c[0], d = sqrt(vx * vx + vy * vy), t, m, f;

            t = (d * (fab_pv_d[0] + fab_pv_d[1]) - 0.8) / (fab_pv_d[0] * 0.799 - 0.8);
            t = t < 0 ? 0 : (t > 1 ? 1 : t);
            m = t * t * (3 - 2 * t);
            f = 1 - fab_pv_d[2] * (m - 1) - fab_pv_d[3];
            for(ch = 0; ch < 3; ch++)
            {
                double c = ((p[ch] / 255.0 - fab_pv_k[ch]) * f + fab_pv_k[ch]) * m;
                int i = (int)(c * 255.0 + 0.5);
                p[ch] = (unsigned char)(i < 0 ? 0 : (i > 255 ? 255 : i));
            }
        }
    }
}

HRESULT fab_postfx_lofi(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    const char *lp = fab_arg_str(varlist, 0, paramCount);
    DOUBLE a = 0.17;
    size_t len = 0;
    char *buf;

    fab_arg_double(varlist, 1, paramCount, &a);
    fab_ret_long(pretvar, 0);
    if(!lp)
    {
        return S_OK;
    }
    buf = fab_read_file(lp, &len);
    if(!buf || len != 16 * 16 * 16 * 3)
    {
        printf("fab_postfx_lofi: %s is not a 16^3 RGB table\n", lp);
        free(buf);
        return S_OK;
    }
    free(fab_bt_lofi);
    fab_bt_lofi = (unsigned char *)buf;
    fab_bt_lofi_amount = a;
    fab_ret_long(pretvar, 1);
    return S_OK;
}

/*
 * fab_postfx_screenquad(fade, time [, noise_path]): a screen-quad _FadeOut
 * on the graded frame (docs/level-complete.md 3): per pixel, uv snapped to the
 * frame grid, n = noise(0.3 v, 0.8 v + 0.05 cos(10 u + 4 t)) (red channel,
 * bilinear, repeat), u += 3 F (n + 0.2), u > 1 -> black. fade 0 = off.
 * noise_path: 512 x 512 bytes, top row first (loaded once).
 */
HRESULT fab_postfx_screenquad(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    DOUBLE f = 0, t = 0;
    const char *np = fab_arg_str(varlist, 2, paramCount);

    fab_arg_double(varlist, 0, paramCount, &f);
    fab_arg_double(varlist, 1, paramCount, &t);
    fab_sq_fade = f;
    fab_sq_time = t;
    if(np && !fab_sq_noise)
    {
        size_t len = 0;
        char *buf = fab_read_file(np, &len);
        if(buf && len == 512 * 512)
        {
            fab_sq_noise = (unsigned char *)buf;
        }
        else
        {
            printf("fab_postfx_screenquad: %s is not a 512^2 table\n", np);
            free(buf);
        }
    }
    fab_ret_long(pretvar, fab_sq_noise != NULL);
    return S_OK;
}

static double fab_sq_sample(double s, double t)
{
    /* Unity uv (v up) on the top-row-first table, bilinear, repeat */
    double x = s * 512 - 0.5, y = (1 - t) * 512 - 0.5, fx, fy;
    int x0, y0, x1, y1;

    x0 = (int)floor(x);
    y0 = (int)floor(y);
    fx = x - x0;
    fy = y - y0;
    x1 = ((x0 + 1) % 512 + 512) % 512;
    y1 = ((y0 + 1) % 512 + 512) % 512;
    x0 = (x0 % 512 + 512) % 512;
    y0 = (y0 % 512 + 512) % 512;
    return ((fab_sq_noise[y0 * 512 + x0] * (1 - fx) + fab_sq_noise[y0 * 512 + x1] * fx) * (1 - fy)
            + (fab_sq_noise[y1 * 512 + x0] * (1 - fx) + fab_sq_noise[y1 * 512 + x1] * fx) * fy) / 255.0;
}

/* on the 32-bit screen (4 bytes per pixel), after the curves: the quad shows the camera's render texture */
static void fab_sq_apply(unsigned char *a, int W, int H)
{
    int x, y, sx;
    unsigned char *row;

    if(fab_sq_fade <= 0 || !fab_sq_noise)
    {
        return;
    }
    row = malloc((size_t)W * 4);
    for(y = 0; y < H; y++)
    {
        double v = (H - 1 - y + 0.5) / H;
        memcpy(row, a + (size_t)y * W * 4, (size_t)W * 4);
        for(x = 0; x < W; x++)
        {
            double u = (x + 0.5) / W, n;
            unsigned char *d = a + ((size_t)y * W + x) * 4;
            n = fab_sq_sample(0.3 * v, 0.8 * v + 0.05 * cos(10 * u + 4 * fab_sq_time));
            u += 3 * fab_sq_fade * (n + 0.2);
            if(u > 1)
            {
                d[0] = d[1] = d[2] = 0;
                continue;
            }
            sx = (int)(u * W);
            sx = sx < 0 ? 0 : (sx >= W ? W - 1 : sx);
            d[0] = row[sx * 4];
            d[1] = row[sx * 4 + 1];
            d[2] = row[sx * 4 + 2];
        }
    }
    free(row);
}

static double fab_bt_sat(double v)
{
    return v < 0 ? 0 : (v > 1 ? 1 : v);
}

/* The bullet time chain on the graded RGB frame (vignette, letterbox, photo filter, lo-fi palette). */
static void fab_bt_apply(unsigned char *a, int W, int H)
{
    int x, y, ch, photo = fab_bt_density > 0.01;
    double Dx = fab_bt_sharp * 0.01, Dy = fab_bt_dark * 0.02, Dz = fab_bt_contrast * 0.01, Dw = 0.0;
    double k[3], off = 0;
    int top = 0, bot = H;

    if(!fab_bt_vig && !fab_bt_box && !photo)
    {
        return;
    }
    k[0] = fab_bt_red;
    k[1] = 1.0;
    k[2] = 1.0;
    if(fab_bt_box)
    {
        /* Letterbox: rows outside [off, 1 - off], off = (H - W / aspect) / 2 / H */
        off = (H - W / fab_bt_aspect) / 2.0 / H;
        if(off > 0)
        {
            top = (int)(off * H + 0.5);
            bot = H - top;
        }
    }
    for(y = 0; y < H; y++)
    {
        double vy = (H - 1 - y + 0.5) / H - 0.5;          /* uv y up */
        for(x = 0; x < W; x++)
        {
            unsigned char *p = a + ((size_t)y * W + x) * 3;
            double c[3], t, m, d, L, f;

            if(y < top || y >= bot)
            {
                p[0] = p[1] = p[2] = 0;
                continue;
            }
            for(ch = 0; ch < 3; ch++)
            {
                c[ch] = p[ch] / 255.0;
            }
            if(fab_bt_vig)
            {
                double vx = (x + 0.5) / W - 0.71;
                d = sqrt(vx * vx + vy * vy);
                t = fab_bt_sat((d * (Dx + Dy) - 0.8) / (Dx * 0.799 - 0.8));
                m = t * t * (3 - 2 * t);
                for(ch = 0; ch < 3; ch++)
                {
                    c[ch] = fab_bt_sat(((c[ch] - k[ch]) * (1 - Dz * (m - 1) - Dw) + k[ch]) * m);
                }
            }
            if(photo)
            {
                static const double col[3] = {1.0, 0.5, 0.2};
                L = c[0] * 0.222 + c[1] * 0.707 + c[2] * 0.071;
                for(ch = 0; ch < 3; ch++)
                {
                    f = col[ch] * fab_bt_sat(2 * L);
                    f = f + (1 - f) * fab_bt_sat(L - 0.5) * 2;
                    c[ch] = c[ch] + (f - c[ch]) * fab_bt_sat(L * fab_bt_density);
                }
                if(fab_bt_lofi)
                {
                    int r = (int)(fab_bt_sat(c[0]) * 15 + 0.5), g = (int)(fab_bt_sat(c[1]) * 15 + 0.5),
                        b = (int)(fab_bt_sat(c[2]) * 15 + 0.5);
                    const unsigned char *q = fab_bt_lofi + ((b * 16 + g) * 16 + r) * 3;
                    for(ch = 0; ch < 3; ch++)
                    {
                        c[ch] = c[ch] + fab_bt_lofi_amount * (q[ch] / 255.0 - c[ch]);
                    }
                }
            }
            for(ch = 0; ch < 3; ch++)
            {
                p[ch] = (unsigned char)(fab_bt_sat(c[ch]) * 255 + 0.5);
            }
        }
    }
}

static void fab_pfx_lookup_slow(const unsigned char *src, unsigned char *dst);

static void fab_pfx_lookup(const unsigned char *src, unsigned char *dst)
{
    unsigned int key = src[0] | (src[1] << 8) | (src[2] << 16) | 0x1000000u;
    unsigned int h = (key * 2654435761u) >> 16;

    if(fab_pfx_ckey[h] == key)
    {
        dst[0] = fab_pfx_cval[h][0];
        dst[1] = fab_pfx_cval[h][1];
        dst[2] = fab_pfx_cval[h][2];
        return;
    }
    fab_pfx_lookup_slow(src, dst);
    fab_pfx_ckey[h] = key;
    fab_pfx_cval[h][0] = dst[0];
    fab_pfx_cval[h][1] = dst[1];
    fab_pfx_cval[h][2] = dst[2];
}

/* Trilinear lookup of one 8-bit colour in the N^3 table. */
static void fab_pfx_lookup_slow(const unsigned char *src, unsigned char *dst)
{
    fab_lut3(fab_pfx_lut, fab_pfx_n, src, dst);
}

static void fab_lut3(const unsigned char *L, int n, const unsigned char *src, unsigned char *dst)
{
    int ch, i;
    int fr = src[0] * (n - 1), fg = src[1] * (n - 1), fb = src[2] * (n - 1);
    int r0 = fr / 255, g0 = fg / 255, b0 = fb / 255;
    int r1 = r0 < n - 1 ? r0 + 1 : r0, g1 = g0 < n - 1 ? g0 + 1 : g0, b1 = b0 < n - 1 ? b0 + 1 : b0;
    int wr = (fr - r0 * 255) * 256 / 255, wg = (fg - g0 * 255) * 256 / 255, wb = (fb - b0 * 255) * 256 / 255;
    int o[8];

    o[0] = ((b0 * n + g0) * n + r0) * 3;
    o[1] = ((b0 * n + g0) * n + r1) * 3;
    o[2] = ((b0 * n + g1) * n + r0) * 3;
    o[3] = ((b0 * n + g1) * n + r1) * 3;
    o[4] = ((b1 * n + g0) * n + r0) * 3;
    o[5] = ((b1 * n + g0) * n + r1) * 3;
    o[6] = ((b1 * n + g1) * n + r0) * 3;
    o[7] = ((b1 * n + g1) * n + r1) * 3;
    for(ch = 0; ch < 3; ch++)
    {
        int c00 = L[o[0] + ch] * (256 - wr) + L[o[1] + ch] * wr;
        int c01 = L[o[2] + ch] * (256 - wr) + L[o[3] + ch] * wr;
        int c10 = L[o[4] + ch] * (256 - wr) + L[o[5] + ch] * wr;
        int c11 = L[o[6] + ch] * (256 - wr) + L[o[7] + ch] * wr;
        int c0 = (c00 * (256 - wg) + c01 * wg) >> 8;
        int c1 = (c10 * (256 - wg) + c11 * wg) >> 8;
        i = (c0 * (256 - wb) + c1 * wb + (1 << 15)) >> 16;
        dst[ch] = (unsigned char)(i > 255 ? 255 : i);
    }
}

/* [1, 2, 1] / 4 separable tent with clamped edges (an 8-bit pass each way). */
static void fab_pfx_tent(unsigned char *q, int w, int h, unsigned char *tmp)
{
    int x, y, c;

    for(y = 0; y < h; y++)
    {
        for(x = 0; x < w; x++)
        {
            int xl = x > 0 ? x - 1 : 0, xr = x < w - 1 ? x + 1 : x;
            for(c = 0; c < 3; c++)
            {
                tmp[(y * w + x) * 3 + c] = (unsigned char)((q[(y * w + xl) * 3 + c] + 2 * q[(y * w + x) * 3 + c]
                                                            + q[(y * w + xr) * 3 + c] + 2) >> 2);
            }
        }
    }
    for(y = 0; y < h; y++)
    {
        int yu = y > 0 ? y - 1 : 0, yd = y < h - 1 ? y + 1 : y;
        for(x = 0; x < w; x++)
        {
            for(c = 0; c < 3; c++)
            {
                q[(y * w + x) * 3 + c] = (unsigned char)((tmp[(yu * w + x) * 3 + c] + 2 * tmp[(y * w + x) * 3 + c]
                                                          + tmp[(yd * w + x) * 3 + c] + 2) >> 2);
            }
        }
    }
}

/* BlurAndFlares pass 4: 9 bilinear taps at 0, +-1, +-2, +-3, +-5 x unit,
   weights 0.225, 0.15, 0.11, 0.075, 0.0525, folded into an integer kernel. */
static int fab_pfx_kernel(double unit, double *k, int maxr)
{
    static const double off[5] = {0, 1, 2, 3, 5}, wt[5] = {0.225, 0.15, 0.11, 0.075, 0.0525};
    int i, s, r = 0;

    for(i = 0; i <= 2 * maxr; i++)
    {
        k[i] = 0;
    }
    for(i = 0; i < 5; i++)
    {
        for(s = -1; s <= 1; s += 2)
        {
            double d = off[i] * unit * s, f;
            int d0;

            if(i == 0 && s > 0)
            {
                continue;
            }
            d0 = (int)floor(d);
            f = d - d0;
            if(d0 + 1 > maxr || d0 < -maxr)
            {
                continue;
            }
            k[d0 + maxr] += wt[i] * (1 - f);
            k[d0 + 1 + maxr] += wt[i] * f;
            if(abs(d0) + 1 > r)
            {
                r = abs(d0) + 1;
            }
        }
    }
    return r;
}

static void fab_pfx_blur(unsigned char *src, unsigned char *dst, int w, int h, double unit, unsigned char *tmp)
{
    double k[25];
    int R = 12, x, y, c, i, nt = 0, off[25], wt[25];

    fab_pfx_kernel(unit, k, R);
    for(i = 0; i <= 2 * R; i++)
    {
        if(k[i] > 0)
        {
            off[nt] = i - R;
            wt[nt] = (int)(k[i] * 65536 + 0.5);
            nt++;
        }
    }
    for(y = 0; y < h; y++)                        /* vertical */
    {
        for(x = 0; x < w; x++)
        {
            for(c = 0; c < 3; c++)
            {
                int v = 0;
                for(i = 0; i < nt; i++)
                {
                    int yy = y + off[i];
                    yy = yy < 0 ? 0 : (yy >= h ? h - 1 : yy);
                    v += wt[i] * src[(yy * w + x) * 3 + c];
                }
                v = (v + 32768) >> 16;
                tmp[(y * w + x) * 3 + c] = (unsigned char)(v > 255 ? 255 : v);
            }
        }
    }
    for(y = 0; y < h; y++)                        /* horizontal */
    {
        for(x = 0; x < w; x++)
        {
            for(c = 0; c < 3; c++)
            {
                int v = 0;
                for(i = 0; i < nt; i++)
                {
                    int xx = x + off[i];
                    xx = xx < 0 ? 0 : (xx >= w ? w - 1 : xx);
                    v += wt[i] * tmp[(y * w + xx) * 3 + c];
                }
                v = (v + 32768) >> 16;
                dst[(y * w + x) * 3 + c] = (unsigned char)(v > 255 ? 255 : v);
            }
        }
    }
}

/* Bilinear 2x upsample (texel centres), RGB: output texel 2i samples
   0.75 src i + 0.25 src i-1, 2i+1 samples 0.75 src i + 0.25 src i+1. */
static void fab_pfx_up2(const unsigned char *src, int w, int h, unsigned char *dst)
{
    int W = w * 2, H = h * 2, x, y, c;

    for(y = 0; y < H; y++)
    {
        int y0 = y >> 1, y1 = (y & 1) ? y0 + 1 : y0 - 1;
        y1 = y1 < 0 ? 0 : (y1 >= h ? h - 1 : y1);
        for(x = 0; x < W; x++)
        {
            int x0 = x >> 1, x1 = (x & 1) ? x0 + 1 : x0 - 1;
            const unsigned char *a, *b, *cc, *d;
            unsigned char *o = dst + (y * W + x) * 3;
            x1 = x1 < 0 ? 0 : (x1 >= w ? w - 1 : x1);
            a = src + (y0 * w + x0) * 3;
            b = src + (y0 * w + x1) * 3;
            cc = src + (y1 * w + x0) * 3;
            d = src + (y1 * w + x1) * 3;
            for(c = 0; c < 3; c++)
            {
                o[c] = (unsigned char)((9 * a[c] + 3 * b[c] + 3 * cc[c] + d[c] + 8) >> 4);
            }
        }
    }
}

/*
 * The camera chain on a 32-bit screen (docs/postfx.md 8): pre LUT, bloom
 * (4x4 max to a quarter, tent, threshold, two cumulative 9-tap blurs combined
 * with max, tent, 2x bilinear up twice, + intensity), the curves table.
 */
void fab_postfx_apply(s_screen *scr)
{
    int W, H, x, y, c, qw, qh, grading;
    unsigned char *px, *q = NULL, *t = NULL, *b0 = NULL, *b1 = NULL, *tmp = NULL, *u1 = NULL, *u2 = NULL, *fl = NULL;

    if(!fab_postfx_active() || !scr || scr->pixelformat != PIXEL_32)
    {
        return;
    }
    W = scr->width;
    H = scr->height;
    fab_pfx_a = realloc(fab_pfx_a, (size_t)W * H * 3);
    px = scr->data;
    grading = fab_postfx_grading();
    for(y = 0; y < H; y++)
    {
        for(x = 0; x < W; x++)
        {
            unsigned char *s = px + ((size_t)y * W + x) * 4, *d = fab_pfx_a + ((size_t)y * W + x) * 3;
            if(grading)
            {
                fab_pfx_lookup(s, d);
            }
            else
            {
                d[0] = s[0];
                d[1] = s[1];
                d[2] = s[2];
            }
        }
    }
    if(grading && fab_pfx_intensity > 0 && W % 4 == 0 && H % 4 == 0)
    {
        int th = (int)(fab_pfx_threshold * 255 + 0.5);
        qw = W / 4;
        qh = H / 4;
        q = malloc((size_t)qw * qh * 3);
        tmp = malloc((size_t)qw * qh * 3);
        b0 = malloc((size_t)qw * qh * 3);
        b1 = malloc((size_t)qw * qh * 3);
        u1 = malloc((size_t)qw * qh * 3 * 4);
        u2 = malloc((size_t)W * H * 3);
        for(y = 0; y < qh; y++)
        {
            for(x = 0; x < qw; x++)
            {
                for(c = 0; c < 3; c++)
                {
                    int m = 0, i, j;
                    for(j = 0; j < 4; j++)
                    {
                        for(i = 0; i < 4; i++)
                        {
                            int v = fab_pfx_a[((size_t)(y * 4 + j) * W + x * 4 + i) * 3 + c];
                            m = v > m ? v : m;
                        }
                    }
                    q[(y * qw + x) * 3 + c] = (unsigned char)m;
                }
            }
        }
        fab_pfx_tent(q, qw, qh, tmp);
        if(fab_fl_intensity > 0)
        {
            /* the flare's source: the quarter image before the bloom's threshold */
            fl = malloc((size_t)qw * qh * 3);
            if(fl)
            {
                memcpy(fl, q, (size_t)qw * qh * 3);
            }
        }
        for(x = 0; x < qw * qh * 3; x++)
        {
            q[x] = (unsigned char)(q[x] > th ? q[x] - th : 0);
        }
        /* BloomOptimized-style iterations: spread, then spread x 1.25 */
        fab_pfx_blur(q, b0, qw, qh, fab_pfx_spread * qh / 512.0, tmp);
        fab_pfx_blur(b0, b1, qw, qh, fab_pfx_spread * 1.25 * qh / 512.0, tmp);
        for(x = 0; x < qw * qh * 3; x++)
        {
            q[x] = b0[x] > b1[x] ? b0[x] : b1[x];
        }
        fab_pfx_tent(q, qw, qh, tmp);
        if(fl)
        {
            fab_fl_add(fl, q, qw, qh);
            free(fl);
            fl = NULL;
        }
        fab_pfx_up2(q, qw, qh, u1);
        fab_pfx_up2(u1, qw * 2, qh * 2, u2);
        {
            int ki = (int)(fab_pfx_intensity * 256 + 0.5);
            for(x = 0; x < W * H * 3; x++)
            {
                int v = fab_pfx_a[x] + ((ki * u2[x] + 128) >> 8);
                fab_pfx_a[x] = (unsigned char)(v > 255 ? 255 : v);
            }
        }
        free(q);
        free(tmp);
        free(b0);
        free(b1);
        free(u1);
        free(u2);
    }
    fab_bt_apply(fab_pfx_a, W, H);
    if(grading)
    {
        fab_pp_apply(fab_pfx_a, W, H);
    }
    fab_gs_apply(fab_pfx_a, W, H);
    for(y = 0; y < H; y++)
    {
        for(x = 0; x < W; x++)
        {
            unsigned char *d = px + ((size_t)y * W + x) * 4, *a = fab_pfx_a + ((size_t)y * W + x) * 3;
            if(grading && fab_pfx_have_curves && fab_pfx_curves_on)
            {
                d[0] = fab_pfx_curves[0][a[0]];
                d[1] = fab_pfx_curves[1][a[1]];
                d[2] = fab_pfx_curves[2][a[2]];
            }
            else
            {
                d[0] = a[0];
                d[1] = a[1];
                d[2] = a[2];
            }
        }
    }
    fab_sq_apply(px, W, H);
}


/* ===================================================== scrolling background */

/*
 * a ScrollRecycler-style scroller: layers of
 * sprites moved every frame by dt x v (per layer of a recycler) and
 * recycled to the right when they leave the camera on the left. The file
 * (pipeline/scroll_build.py):
 *
 *   level <x0> <top>         game x of the level picture's column 0, y + z of row 0
 *   image <n> <file>
 *   layer <index> <owner> <pad> "<path>"
 *   recycler <index> <active> <margin> <n> <layer> <v> ... "<path>"
 *   piece <layer> <image> <col> <row> <depth> <blend> <order> <group> <x> <half width> <on> "<path>"
 *   uv <px per second> "<path>"   the pieces at or below the path (listed
 *                            before) scroll their image left at that speed,
 *                            wrapping (a material whose texture offset moves
 *                            with _Time, e.g. scrolling windows)
 *   emitter <owner> <x> <y> <z> <depth> <dx> <dy> <dz> <ux> <uy> <uz> <vx> <vy> <vz> <radius> <rate>
 *           <life> <speed> <width> <length> <alpha min> <alpha max> "<path>"
 *   end
 *
 * An emitter is a particle system shown with its owner recycler: particles
 * start on the disc of the radius around (x, y, z) (axes u, v), fly along
 * d at the speed for the lifetime, and are drawn as white streaks (alpha
 * between the two values) of the length back along d, at the depth.
 *
 * col, row: image top-left in level pixels at rest; x, half width: world
 * units (FAB_SC_PPU pixels each). A piece is drawn when it is on and its
 * layer's owner recycler (if any) is active. group 0 is queued below the
 * level's bglayers (z MIN_INT, negative sort ids in file order), 1 at its
 * depth (sorted with the entities), 2 below the fglayers (FRONTPANEL_Z).
 *
 * The images are RGBA PNGs drawn by the core itself (sprite queue
 * callbacks, 32-bit screens): per-pixel alpha, blend 1 additive, 2 multiply
 * (the image is the multiplier). The engine's sprites are 8-bit indexed.
 */

#define FAB_SC_PPU 20.0f
#define FAB_SC_CAMW 32.0f       /* CameraManager.WORLD_CAMERA_WIDTH */
#define FAB_SC_MAXV 32

typedef struct
{
    int w, h;
    unsigned char *px;          /* RGBA */
} fab_sc_image;

typedef struct
{
    int layer, img, col, row, depth, blend, group, on, w, h;
    float x0, hw, dx, alpha, alpha0;
    char *path;
    int anim, nfr, *fr;         /* animated piece: anim index, frames (image, col, row; image -1 hidden) */
    int u;                      /* texture offset in px, wrapped (a scrolling material) */
    float uspeed, uacc;         /* "uv" line: px per second, accumulated */
    int fx, fxaux;              /* "fx" line: native shader kind (1 sea, 2 floating debris), its second image */
    unsigned char *fxdry;       /* debris: 1 where the shader is the plain sprite (no water texel near) */
    unsigned char *fxbuf;       /* sea: its last pixels (RGB, piece-local) */
    unsigned fxstamp;           /* sea: the frame they were drawn, their rectangle */
    int fxc0, fxc1, fxr0, fxr1;
    float fp[16], finv[6];      /* the shader's parameters; debris: uv -> image px (inverse of fp[10..15]) */
} fab_sc_piece;

static void fab_fx_dry(fab_sc_piece *q);

typedef struct
{
    int layer, nfr, fps, frame;
    char *path;
} fab_sc_anim;

typedef struct
{
    int owner, pad;
    float off, ox, oy;          /* recycler motion; script offset (fab_scroll_offset) */
    char *path;
} fab_sc_layer;

typedef struct
{
    int active, active0, margin, n;
    int layer[FAB_SC_MAXV];
    float v[FAB_SC_MAXV];
    char *path;
} fab_sc_rec;

#define FAB_SC_MAXP 256

typedef struct
{
    float x, y, z, a, t;
} fab_sc_particle;

typedef struct
{
    int owner, depth, n;
    float x, y, z, d[3], u[3], v[3], radius, rate, life, speed, width, length, amin, amax, acc;
    fab_sc_particle p[FAB_SC_MAXP];
} fab_sc_emitter;

static struct
{
    char path[256];
    int nimg, nlayer, nrec, npiece, nemit, nanim, ok;
    fab_sc_anim *anim;
    float x0, top;              /* "level <x0> <top>": game x of column 0, y + z of row 0 */
    float time;                 /* seconds since the file was loaded (Unity _Time.y of the fx shaders) */
    fab_sc_emitter *emit;
    fab_sc_image *img;
    fab_sc_layer *layer;
    fab_sc_rec *rec;
    fab_sc_piece *piece;
} fab_sc;

static void fab_fx_free(void);

static void fab_sc_free(void)
{
    int i;

    for(i = 0; i < fab_sc.nimg; i++)
    {
        free(fab_sc.img[i].px);
    }
    for(i = 0; i < fab_sc.nlayer; i++)
    {
        free(fab_sc.layer[i].path);
    }
    for(i = 0; i < fab_sc.nrec; i++)
    {
        free(fab_sc.rec[i].path);
    }
    for(i = 0; i < fab_sc.npiece; i++)
    {
        free(fab_sc.piece[i].path);
        free(fab_sc.piece[i].fr);
        free(fab_sc.piece[i].fxdry);
        free(fab_sc.piece[i].fxbuf);
    }
    for(i = 0; i < fab_sc.nanim; i++)
    {
        free(fab_sc.anim[i].path);
    }
    free(fab_sc.anim);
    free(fab_sc.img);
    free(fab_sc.layer);
    free(fab_sc.rec);
    free(fab_sc.piece);
    free(fab_sc.emit);
    memset(&fab_sc, 0, sizeof(fab_sc));
    fab_fx_free();
}

/* the quoted tail of a line ("<path>"), or "" */
static char *fab_sc_quoted(const char *line)
{
    const char *a = strchr(line, '"'), *b;
    char *r;

    if(!a || !(b = strrchr(line, '"')) || b <= a)
    {
        return strdup("");
    }
    r = malloc(b - a);
    memcpy(r, a + 1, b - a - 1);
    r[b - a - 1] = 0;
    return r;
}

static void fab_sc_reset(void)
{
    int i;

    for(i = 0; i < fab_sc.nlayer; i++)
    {
        fab_sc.layer[i].off = 0;
        fab_sc.layer[i].ox = 0;
        fab_sc.layer[i].oy = 0;
    }
    for(i = 0; i < fab_sc.nrec; i++)
    {
        fab_sc.rec[i].active = fab_sc.rec[i].active0;
    }
    for(i = 0; i < fab_sc.nemit; i++)
    {
        fab_sc.emit[i].n = 0;
        fab_sc.emit[i].acc = 0;
    }
    for(i = 0; i < fab_sc.nanim; i++)
    {
        fab_sc.anim[i].frame = 0;
    }
    fab_sc.time = 0;
}

/* an RGBA PNG of the pak */
static int fab_sc_load_png(const char *file, fab_sc_image *im)
{
    size_t len;
    char *buf = fab_read_file(file, &len);
    png_image pi;

    if(!buf)
    {
        return 0;
    }
    memset(&pi, 0, sizeof(pi));
    pi.version = PNG_IMAGE_VERSION;
    if(!png_image_begin_read_from_memory(&pi, buf, len))
    {
        free(buf);
        return 0;
    }
    pi.format = PNG_FORMAT_RGBA;
    im->w = pi.width;
    im->h = pi.height;
    im->px = malloc(PNG_IMAGE_SIZE(pi));
    if(!im->px || !png_image_finish_read(&pi, NULL, im->px, 0, NULL))
    {
        free(im->px);
        im->px = NULL;
        png_image_free(&pi);
        free(buf);
        return 0;
    }
    free(buf);
    return 1;
}

static int fab_sc_parse(const char *path)
{
    size_t len;
    char *buf = fab_read_file(path, &len), *line, *next;
    int pass;

    if(!buf)
    {
        printf("fab_scroll_load: cannot open %s\n", path);
        return 0;
    }
    for(pass = 0; pass < 2; pass++)
    {
        int ni = 0, nl = 0, nr = 0, np = 0, ne = 0, na = 0;
        char *copy = strdup(buf);

        for(line = copy; line && *line; line = next)
        {
            char kw[16] = "";

            next = strpbrk(line, "\r\n");
            if(next)
            {
                *next++ = 0;
                while(*next == '\r' || *next == '\n')
                {
                    next++;
                }
            }
            if(sscanf(line, "%15s", kw) != 1 || kw[0] == '#')
            {
                continue;
            }
            if(!strcmp(kw, "level"))
            {
                if(pass == 1)
                {
                    sscanf(line, "level %f %f", &fab_sc.x0, &fab_sc.top);
                }
            }
            else if(!strcmp(kw, "image"))
            {
                int n;
                char file[256];

                if(sscanf(line, "image %d %255s", &n, file) == 2)
                {
                    if(pass == 0)
                    {
                        if(n + 1 > ni)
                        {
                            ni = n + 1;
                        }
                    }
                    else if(n >= 0 && n < fab_sc.nimg)
                    {
                        if(!fab_sc_load_png(file, &fab_sc.img[n]))
                        {
                            printf("fab_scroll_load: cannot load %s\n", file);
                        }
                    }
                }
            }
            else if(!strcmp(kw, "layer"))
            {
                if(pass == 1)
                {
                    fab_sc_layer *l = &fab_sc.layer[nl];

                    sscanf(line, "layer %*d %d %d", &l->owner, &l->pad);
                    l->path = fab_sc_quoted(line);
                }
                nl++;
            }
            else if(!strcmp(kw, "recycler"))
            {
                if(pass == 1)
                {
                    fab_sc_rec *r = &fab_sc.rec[nr];
                    char *p = line;
                    int k, used;

                    sscanf(p, "recycler %*d %d %d %d%n", &r->active0, &r->margin, &r->n, &used);
                    p += used;
                    if(r->n > FAB_SC_MAXV)
                    {
                        r->n = FAB_SC_MAXV;
                    }
                    for(k = 0; k < r->n; k++)
                    {
                        sscanf(p, "%d %f%n", &r->layer[k], &r->v[k], &used);
                        p += used;
                    }
                    r->path = fab_sc_quoted(line);
                }
                nr++;
            }
            else if(!strcmp(kw, "emitter"))
            {
                if(pass == 1)
                {
                    fab_sc_emitter *e = &fab_sc.emit[ne];

                    sscanf(line, "emitter %d %f %f %f %d %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f %f",
                           &e->owner, &e->x, &e->y, &e->z, &e->depth, &e->d[0], &e->d[1], &e->d[2], &e->u[0],
                           &e->u[1], &e->u[2], &e->v[0], &e->v[1], &e->v[2], &e->radius, &e->rate, &e->life,
                           &e->speed, &e->width, &e->length, &e->amin, &e->amax);
                }
                ne++;
            }
            else if(!strcmp(kw, "piece"))
            {
                if(pass == 1)
                {
                    fab_sc_piece *q = &fab_sc.piece[np];
                    int order;

                    q->alpha = 1;
                    q->anim = -1;
                    sscanf(line, "piece %d %d %d %d %d %d %d %d %f %f %d %f", &q->layer, &q->img, &q->col, &q->row,
                           &q->depth, &q->blend, &order, &q->group, &q->x0, &q->hw, &q->on, &q->alpha);
                    q->path = fab_sc_quoted(line);
                }
                np++;
            }
            else if(!strcmp(kw, "fx"))
            {
                /* fx <kind> <second image> <p0> ... : the previous piece is drawn by a native shader */
                if(pass == 1 && np > 0)
                {
                    fab_sc_piece *q = &fab_sc.piece[np - 1];
                    char *p = line;
                    int k, used;

                    if(sscanf(p, "fx %d %d%n", &q->fx, &q->fxaux, &used) == 2)
                    {
                        p += used;
                        for(k = 0; k < 16 && sscanf(p, "%f%n", &q->fp[k], &used) == 1; k++)
                        {
                            p += used;
                        }
                    }
                    else
                    {
                        q->fx = 0;
                    }
                }
            }
            else if(!strcmp(kw, "uv"))
            {
                float sp = 0;

                if(pass == 1 && sscanf(line, "uv %f", &sp) == 1)
                {
                    char *path = fab_sc_quoted(line);
                    size_t ln = strlen(path);
                    int k;

                    for(k = 0; k < np; k++)
                    {
                        const char *pp = fab_sc.piece[k].path;

                        if(pp && !strncmp(pp, path, ln) && (pp[ln] == 0 || pp[ln] == '/'))
                        {
                            fab_sc.piece[k].uspeed = sp;
                        }
                    }
                    free(path);
                }
            }
            else if(!strcmp(kw, "anim"))
            {
                if(pass == 1)
                {
                    fab_sc_anim *an = &fab_sc.anim[na];

                    sscanf(line, "anim %*d %d %d %d", &an->layer, &an->nfr, &an->fps);
                    an->path = fab_sc_quoted(line);
                }
                na++;
            }
            else if(!strcmp(kw, "apiece"))
            {
                if(pass == 1)
                {
                    fab_sc_piece *q = &fab_sc.piece[np];
                    int order, used, k;
                    char *p = line, tok[64];

                    q->alpha = 1;
                    sscanf(p, "apiece %d %d %d %d %d %d%n", &q->anim, &q->depth, &q->blend, &order, &q->group, &q->on,
                           &used);
                    p += used;
                    if(q->anim < 0 || q->anim >= na)
                    {
                        q->anim = 0;
                    }
                    q->nfr = 0;
                    q->fr = NULL;
                    q->path = fab_sc_quoted(line);
                    /* frames up to the quoted path */
                    for(k = 0; sscanf(p, " %63s%n", tok, &used) == 1 && tok[0] != '"'; k++)
                    {
                        int im = -1, c = 0, r = 0;

                        p += used;
                        if(strcmp(tok, "-"))
                        {
                            sscanf(tok, "%d:%d:%d", &im, &c, &r);
                        }
                        q->fr = realloc(q->fr, sizeof(int) * 3 * (k + 1));
                        q->fr[k * 3] = im;
                        q->fr[k * 3 + 1] = c;
                        q->fr[k * 3 + 2] = r;
                        q->nfr = k + 1;
                    }
                    q->img = q->nfr ? q->fr[0] : -1;
                    q->col = q->nfr ? q->fr[1] : 0;
                    q->row = q->nfr ? q->fr[2] : 0;
                }
                np++;
            }
        }
        free(copy);
        if(pass == 0)
        {
            fab_sc.nimg = ni;
            fab_sc.nlayer = nl;
            fab_sc.nrec = nr;
            fab_sc.npiece = np;
            fab_sc.nemit = ne;
            fab_sc.emit = calloc(ne ? ne : 1, sizeof(*fab_sc.emit));
            fab_sc.nanim = na;
            fab_sc.anim = calloc(na ? na : 1, sizeof(*fab_sc.anim));
            fab_sc.img = calloc(ni ? ni : 1, sizeof(*fab_sc.img));
            fab_sc.layer = calloc(nl ? nl : 1, sizeof(*fab_sc.layer));
            fab_sc.rec = calloc(nr ? nr : 1, sizeof(*fab_sc.rec));
            fab_sc.piece = calloc(np ? np : 1, sizeof(*fab_sc.piece));
        }
    }
    free(buf);
    {
        int i;

        for(i = 0; i < fab_sc.npiece; i++)
        {
            fab_sc_piece *q = &fab_sc.piece[i];
            fab_sc_image *im = (q->img >= 0 && q->img < fab_sc.nimg) ? &fab_sc.img[q->img] : NULL;

            q->alpha0 = q->alpha;
            if(q->fr)
            {
                int k;

                q->layer = fab_sc.anim[q->anim].layer;
                for(k = 0; k < q->nfr; k++)
                {
                    int n = q->fr[k * 3];

                    if(n >= 0 && (n >= fab_sc.nimg || !fab_sc.img[n].px))
                    {
                        q->fr[k * 3] = -1;
                    }
                }
            }
            if(q->layer < 0 || q->layer >= fab_sc.nlayer)
            {
                q->layer = 0;
            }
            if(!q->fr && (!im || !im->px))
            {
                q->on = 0;
                q->img = -1;
            }
            q->w = im ? im->w : 0;
            q->h = im ? im->h : 0;
            if(q->fx && (q->fxaux < 0 || q->fxaux >= fab_sc.nimg || !fab_sc.img[q->fxaux].px))
            {
                q->fx = 0;
            }
            if(q->fx == 3)
            {
                /* the sky: fp[1], fp[2] the images of _Day and _Sun */
                int di = (int)q->fp[1], si = (int)q->fp[2];

                if(di < 0 || di >= fab_sc.nimg || !fab_sc.img[di].px || si < 0 || si >= fab_sc.nimg
                   || !fab_sc.img[si].px)
                {
                    q->fx = 0;
                }
                q->fp[15] = -1;
            }
            if(q->fx == 2)
            {
                /* the shader's rectangle; uv -> image px */
                float a = q->fp[10], b = q->fp[11], c = q->fp[12], d = q->fp[13], e = q->fp[14], f = q->fp[15];
                float det = a * e - b * d;

                q->w = (int)q->fp[2];
                q->h = (int)q->fp[3];
                if(det == 0)
                {
                    q->fx = 0;
                }
                else
                {
                    q->finv[0] = e / det;
                    q->finv[1] = -b / det;
                    q->finv[2] = (b * f - c * e) / det;
                    q->finv[3] = -d / det;
                    q->finv[4] = a / det;
                    q->finv[5] = (c * d - a * f) / det;
                    fab_fx_dry(q);
                }
            }
        }
    }
    strncpy(fab_sc.path, path, sizeof(fab_sc.path) - 1);
    fab_sc.ok = 1;
    return 1;
}

/* sprite queue callback: the piece's image at (x, y) of a 32-bit screen */
static void fab_sc_blit(s_screen *scr, int x, int y, void *arg)
{
    fab_sc_piece *q = (fab_sc_piece *)arg;
    fab_sc_image *im;
    int i, j, x0, y0, x1, y1;

    if(!scr || scr->pixelformat != PIXEL_32 || q->img < 0 || q->img >= fab_sc.nimg)
    {
        return;
    }
    im = &fab_sc.img[q->img];
    if(!im->px)
    {
        fprintf(stderr, "fab_sc_blit: image %d not loaded (%s)\n", q->img, q->path);
        return;
    }
    x0 = x < 0 ? 0 : x;
    y0 = y < 0 ? 0 : y;
    x1 = x + im->w > scr->width ? scr->width : x + im->w;
    y1 = y + im->h > scr->height ? scr->height : y + im->h;
    for(j = y0; j < y1; j++)
    {
        const unsigned char *row = im->px + (size_t)(j - y) * im->w * 4;
        const unsigned char *s = row + (size_t)(x0 - x) * 4;
        unsigned char *d = (unsigned char *)scr->data + ((size_t)j * scr->width + x0) * 4;
        int sx = ((x0 - x + q->u) % im->w + im->w) % im->w;

        for(i = x0; i < x1; i++, s += 4, d += 4)
        {
            if(q->u)
            {
                /* the texture wraps (a UV-scrolled material) */
                s = row + (size_t)sx * 4;
                if(++sx == im->w)
                {
                    sx = 0;
                }
            }
            unsigned a = s[3];

            if(q->alpha < 1)
            {
                a = (unsigned)(a * q->alpha + 0.5f);
            }
            if(!a)
            {
                continue;
            }
            if(q->blend == 3)
            {
                /* multiply by lerp(1, colour, alpha) (Particles/Multiply) */
                d[0] = (unsigned char)((d[0] * (255 * 255 - a * (255 - s[0])) + 32512) / 65025);
                d[1] = (unsigned char)((d[1] * (255 * 255 - a * (255 - s[1])) + 32512) / 65025);
                d[2] = (unsigned char)((d[2] * (255 * 255 - a * (255 - s[2])) + 32512) / 65025);
            }
            else if(q->blend == 2)
            {
                d[0] = (unsigned char)((d[0] * s[0] + 127) / 255);
                d[1] = (unsigned char)((d[1] * s[1] + 127) / 255);
                d[2] = (unsigned char)((d[2] * s[2] + 127) / 255);
            }
            else if(q->blend == 1)
            {
                unsigned r = d[0] + (s[0] * a + 127) / 255, g = d[1] + (s[1] * a + 127) / 255,
                         b = d[2] + (s[2] * a + 127) / 255;

                d[0] = r > 255 ? 255 : r;
                d[1] = g > 255 ? 255 : g;
                d[2] = b > 255 ? 255 : b;
            }
            else if(a == 255)
            {
                d[0] = s[0];
                d[1] = s[1];
                d[2] = s[2];
            }
            else
            {
                d[0] = (unsigned char)((s[0] * a + d[0] * (255 - a) + 127) / 255);
                d[1] = (unsigned char)((s[1] * a + d[1] * (255 - a) + 127) / 255);
                d[2] = (unsigned char)((s[2] * a + d[2] * (255 - a) + 127) / 255);
            }
        }
    }
}


/* ------------------------------------------------------------ fx pieces
   Native ports of two pixel shaders of a third-party game, written from
   their compiled code (DXBC -> SPIR-V -> GLSL); uniform names kept. Point
   sampling, Unity uv (v up), _Time.y = fab_sc.time.

   1 animated sea: the piece's image is the tile (_MainTex, repeat), the
     second image the _AnimTex (repeat); fp[0] = _Scroll (fab_scroll_fx);
     opaque. The screen x of the pixel (ComputeScreenPos) is used too.
   2 floating debris: the piece's image is the sprite (_MainTex), the
     second its _AnimTex region (same size, clamped); fp[0] _waveAmp,
     fp[1] _waveFreq, fp[2..3] the rectangle drawn (w, h), fp[4..9] its
     pixel centre (x + .5, y + .5) -> image px, fp[10..15] image px -> uv.
     Output premultiplied (Blend One OneMinusSrcAlpha). */

/* cos / sin from a table (4096 steps a turn, linear): the shaders' trigonometry
   is most of their cost */
#define FAB_FX_TRIG 4096
static float fab_fx_tab[FAB_FX_TRIG + 1];
static int fab_fx_tab_ok;

/* floor of a float in int range (no libm call) */
static int fab_fx_floor(float x)
{
    int i = (int)x;

    return i - (x < (float)i);
}

static float fab_fx_cos(float x)
{
    float t = x * (FAB_FX_TRIG / 6.28318530718f), f;
    int i;

    if(!fab_fx_tab_ok)
    {
        for(i = 0; i <= FAB_FX_TRIG; i++)
        {
            fab_fx_tab[i] = (float)cos(i * 6.283185307179586 / FAB_FX_TRIG);
        }
        fab_fx_tab_ok = 1;
    }
    i = (int)t;
    i -= t < (float)i;
    f = t - (float)i;
    i &= FAB_FX_TRIG - 1;
    return fab_fx_tab[i] + (fab_fx_tab[i + 1] - fab_fx_tab[i]) * f;
}

static float fab_fx_sin(float x)
{
    return fab_fx_cos(x - 1.57079632679f);
}

static void fab_fx_texel(const fab_sc_image *im, int x, int y, float *c)
{
    const unsigned char *p = im->px + ((size_t)y * im->w + x) * 4;

    c[0] = p[0] * (1.0f / 255);
    c[1] = p[1] * (1.0f / 255);
    c[2] = p[2] * (1.0f / 255);
    c[3] = p[3] * (1.0f / 255);
}

/* clamp, point; image px */
static void fab_fx_clamp(const fab_sc_image *im, float ix, float iy, float *c)
{
    int x = fab_fx_floor(ix), y = fab_fx_floor(iy);

    x = x < 0 ? 0 : (x >= im->w ? im->w - 1 : x);
    y = y < 0 ? 0 : (y >= im->h ? im->h - 1 : y);
    fab_fx_texel(im, x, y, c);
}

static int fab_fx_clampi(int v)
{
    return v > 255 ? 255 : v;
}

static float fab_fx_sat(float v)
{
    return v < 0 ? 0 : (v > 1 ? 1 : v);
}

/* the sea's per-texel constants (the parts of the shader that do not move):
   at texel k of the tile (and of its _AnimTex, the same size) */
typedef struct
{
    int img, aux, w, h;
    float *v;                   /* FAB_FX_SEAN floats a texel */
} fab_fx_seacache;

#define FAB_FX_SEAN 16
static fab_fx_seacache fab_fx_seac[4];

static void fab_fx_free(void)
{
    int i;

    for(i = 0; i < 4; i++)
    {
        free(fab_fx_seac[i].v);
    }
    memset(fab_fx_seac, 0, sizeof(fab_fx_seac));
}

static const float *fab_fx_seatab(const fab_sc_piece *q)
{
    const fab_sc_image *mt = &fab_sc.img[q->img], *at = &fab_sc.img[q->fxaux];
    fab_fx_seacache *c;
    int i, x, y;

    for(i = 0; i < 4; i++)
    {
        c = &fab_fx_seac[i];
        if(c->v && c->img == q->img && c->aux == q->fxaux)
        {
            return c->v;
        }
    }
    if(at->w != mt->w || at->h != mt->h)
    {
        return NULL;
    }
    for(i = 0; i < 4 && fab_fx_seac[i].v; i++)
    {
    }
    if(i == 4)
    {
        return NULL;
    }
    c = &fab_fx_seac[i];
    c->v = malloc(sizeof(float) * FAB_FX_SEAN * mt->w * mt->h);
    if(!c->v)
    {
        return NULL;
    }
    c->img = q->img;
    c->aux = q->fxaux;
    c->w = mt->w;
    c->h = mt->h;
    for(y = 0; y < mt->h; y++)
    {
        for(x = 0; x < mt->w; x++)
        {
            float *v = c->v + ((size_t)y * mt->w + x) * FAB_FX_SEAN, a[4], m[4];
            float u = (x + 0.5f) / mt->w, vv = 1.0f - (y + 0.5f) / mt->h, qq;

            fab_fx_texel(at, x, y, a);
            fab_fx_texel(mt, x, y, m);
            /* as the first sample (a, at the pixel's own uv) */
            v[0] = (float)cos(23 * u * a[0]);
            v[1] = (float)sin(23 * u * a[0]);
            v[2] = (float)cos(23 * vv * a[0]);
            v[3] = (float)sin(23 * vv * a[0]);
            v[4] = 0.5f * a[1] * 0.05f;
            /* as the second sample (b, at the displaced uv) */
            v[5] = (float)cos(15 * a[0] + 2 * a[1]);
            v[6] = (float)sin(15 * a[0] + 2 * a[1]);
            v[7] = ceilf(a[0]);
            v[8] = ceilf(a[0]) + a[1];
            qq = a[0] * 3.14f - a[1];
            v[9] = 5 * qq;
            v[10] = a[0] * (a[1] + a[0]) * 0.5f;
            v[11] = a[1] * 0.5f;
            /* the glint g = (max (cos, 0) / 2 v10)^2 v11 can not reach half a level: 0 */
            if(0.25f * v[10] * v[10] * v[11] < 0.5f / 255)
            {
                v[10] = 0;
            }
            /* the tile, premultiplied */
            v[12] = m[0] * m[3];
            v[13] = m[1] * m[3];
            v[14] = m[2] * m[3];
            v[15] = m[3];
        }
    }
    return c->v;
}

/* the sea at the piece's pixel (lx, ly); tc: cos / sin of 0.5 t and 2 t */
static void fab_fx_sea(const fab_sc_piece *q, const float *tab, int lx, int ly, float sx, const float *tc, float *o)
{
    const fab_sc_image *mt = &fab_sc.img[q->img];
    const float *a = tab + ((size_t)ly * mt->w + lx) * FAB_FX_SEAN, *b;
    float t = fab_sc.time, u = (lx + 0.5f) / mt->w, v = 1.0f - (ly + 0.5f) / mt->h;
    float w0, w2, u2, v2, r0w, c1, s, r3, x, m, g, k;
    int tx, ty;

    /* (cos (P + 0.5 t) + 1) / 2 * g * 0.05 */
    w0 = (a[0] * tc[0] - a[1] * tc[1] + 1) * a[4];
    w2 = (a[2] * tc[0] - a[3] * tc[1] + 1) * a[4];
    u2 = u - 0.8f * w0;
    v2 = v - 0.8f * w2;
    r0w = 2 * (v2 - 0.5f);
    u2 += q->fp[0] * 5 * (1 - v);
    /* the texel at (u2, v2), repeat */
    tx = fab_fx_floor(u2 * mt->w);
    ty = mt->h - 1 - fab_fx_floor(v2 * mt->h);
    while(tx < 0)
    {
        tx += mt->w;
    }
    while(tx >= mt->w)
    {
        tx -= mt->w;
    }
    while(ty < 0)
    {
        ty += mt->h;
    }
    while(ty >= mt->h)
    {
        ty -= mt->h;
    }
    b = tab + ((size_t)ty * mt->w + tx) * FAB_FX_SEAN;
    /* sin (2 t - B) */
    s = tc[3] * b[5] - tc[2] * b[6];
    r3 = b[7] * s;
    k = 0;
    if(r3 > 0)
    {
        /* the sparkle (m = 0 when r3 <= 0) */
        c1 = fab_fx_cos(100 * v2 * (v2 + fab_fx_sin(2 * u2)) + t);
        x = (c1 * (1 - v2) + w0 * (4 + r3)) * (0.2f + (0.5f - sx));
        x *= x;
        m = fab_fx_sat(r3 * (1 - fab_fx_sat(x * 100 + r0w)));
        k = (float)fab_fx_floor(v2 * m * s * b[8] * 80);
    }
    g = 0;
    if(b[10] != 0)
    {
        g = fab_fx_cos(2 * t - 10 * v2 - b[9]) * 0.5f;
        g = (g < 0 ? 0 : g) * b[10];
        g = g * g * b[11];
    }
    o[0] = fab_fx_sat(b[12] + g + 0.01f + v2 * k * 0.0375f);
    o[1] = fab_fx_sat(b[13] + g + 0.1f + v2 * k * 0.0875f);
    o[2] = fab_fx_sat(b[14] + g + 0.05f - v2 * k / 8 * 0.02f);
    o[3] = fab_fx_sat(b[15]);
}

static void fab_fx_debris(const fab_sc_piece *q, float lx, float ly, float *o)
{
    const fab_sc_image *mt = &fab_sc.img[q->img], *at = &fab_sc.img[q->fxaux];
    const float *f = q->fp, *iv = q->finv;
    float t = fab_sc.time, ix, iy, u, v, ow, du, b[4], c[4], al, h, g2, a;

    ix = f[4] * (lx + 0.5f) + f[5] * (ly + 0.5f) + f[6];
    iy = f[7] * (lx + 0.5f) + f[8] * (ly + 0.5f) + f[9];
    if(ix < 0 || iy < 0 || ix >= mt->w || iy >= mt->h)
    {
        o[0] = o[1] = o[2] = o[3] = 0;
        return;
    }
    if(q->fxdry && q->fxdry[(int)iy * mt->w + (int)ix] == 1)
    {
        /* above the water (no _AnimTex texel within the wobble): B = 0, the sprite's own texel */
        fab_fx_texel(mt, (int)ix, (int)iy, c);
        o[0] = c[0] * c[3] * c[3];
        o[1] = c[1] * c[3] * c[3];
        o[2] = c[2] * c[3] * c[3];
        o[3] = c[3] * c[3] * c[3];
        return;
    }
    u = f[10] * ix + f[11] * iy + f[12];
    v = f[13] * ix + f[14] * iy + f[15];
    ow = f[0] * fab_fx_cos(v * f[1] * (100 + 10 * t)) * 0.01f;
    fab_fx_clamp(at, iv[0] * (u + ow) + iv[1] * v + iv[2], iv[3] * (u + ow) + iv[4] * v + iv[5], b);
    du = b[0] * (1 - b[1]) * fab_fx_sin(v * b[2] + b[1]) * fab_fx_cos(b[2] * v * (1260 + 10 * t)) * 0.066f;
    fab_fx_clamp(mt, iv[0] * (u + du) + iv[1] * v + iv[2], iv[3] * (u + du) + iv[4] * v + iv[5], c);
    al = c[3] - b[0] * 0.5f * (2 - b[1]);
    h = fab_fx_cos((b[2] + b[1]) * (300 + t));
    g2 = b[1] * b[1];
    h = (h < 0 ? 0 : h) * g2 * g2 * g2;
    a = al + h;
    o[0] = fab_fx_sat((c[0] + h) * a * c[3]);
    o[1] = fab_fx_sat((c[1] + h) * a * c[3]);
    o[2] = fab_fx_sat((c[2] + h) * a * c[3]);
    o[3] = fab_fx_sat(a * a * c[3]);
}


/* debris: the image pixels where the shader reduces to the sprite (the
   _AnimTex is 0 at every texel the wobble can reach: B = 0, no displacement,
   no foam), for a plain copy */
static void fab_fx_dry(fab_sc_piece *q)
{
    const fab_sc_image *mt = &fab_sc.img[q->img], *at = &fab_sc.img[q->fxaux];
    float ua = q->fp[10], ub = q->fp[11];
    int r, x, y, k;

    if(!mt->px || !at->px || at->w != mt->w || at->h != mt->h || ub != 0 || ua == 0 || q->fp[13] != 0)
    {
        return;
    }
    /* the wobble: |_waveAmp| 0.01 in u, in image px, + 1 */
    r = (int)ceilf(fabsf(q->fp[0]) * 0.01f / fabsf(ua)) + 1;
    q->fxdry = malloc((size_t)mt->w * mt->h);
    if(!q->fxdry)
    {
        return;
    }
    for(y = 0; y < mt->h; y++)
    {
        for(x = 0; x < mt->w; x++)
        {
            int dry = 1, sunk = 1;

            for(k = x - r; k <= x + r && (dry || sunk); k++)
            {
                const unsigned char *p = at->px + ((size_t)y * at->w + (k < 0 ? 0 : (k >= at->w ? at->w - 1 : k))) * 4;

                if(p[0] || p[1] || p[2])
                {
                    dry = 0;
                }
                if(p[0] != 255 || p[1])
                {
                    sunk = 0;
                }
            }
            /* 1 dry; 2 under the water (B = (1, 0, b): alpha C.a - 1, nothing drawn for
               an opaque or a clear texel); 0 the shader */
            q->fxdry[(size_t)y * mt->w + x] = (unsigned char)(dry ? 1 : (sunk ? 2 : 0));
        }
    }
}

/* the sea's cost: the fx pieces are drawn every other frame from a cache
   (piece-local: the debris keep bobbing) when the sea takes over
   FAB_FX_SLOW_MS a frame (a slow device; the shaders' terms move slowly) */
#define FAB_FX_SLOW_MS 5.0
static unsigned fab_fx_frame;
static int fab_fx_slow;
static double fab_fx_cost, fab_fx_cost_frame;
static unsigned fab_fx_cost_at;

/* a texel of an RGBA image at Unity uv (v up): point or bilinear, repeat or clamp */
static void fab_fx_tex(const fab_sc_image *im, float u, float v, int bil, int rep, float *o)
{
    float x = u * im->w - 0.5f, y = (1 - v) * im->h - 0.5f, fx, fy, w[4];
    int ix[2], iy[2], k, c;

    if(!bil)
    {
        ix[0] = fab_fx_floor(x + 0.5f);
        iy[0] = fab_fx_floor(y + 0.5f);
        fx = fy = 0;
    }
    else
    {
        ix[0] = fab_fx_floor(x);
        iy[0] = fab_fx_floor(y);
        fx = x - ix[0];
        fy = y - iy[0];
    }
    ix[1] = ix[0] + 1;
    iy[1] = iy[0] + 1;
    for(k = 0; k < 2; k++)
    {
        if(rep)
        {
            ix[k] = (ix[k] % im->w + im->w) % im->w;
            iy[k] = (iy[k] % im->h + im->h) % im->h;
        }
        else
        {
            ix[k] = ix[k] < 0 ? 0 : (ix[k] >= im->w ? im->w - 1 : ix[k]);
            iy[k] = iy[k] < 0 ? 0 : (iy[k] >= im->h ? im->h - 1 : iy[k]);
        }
    }
    w[0] = (1 - fx) * (1 - fy);
    w[1] = fx * (1 - fy);
    w[2] = (1 - fx) * fy;
    w[3] = fx * fy;
    for(c = 0; c < 4; c++)
    {
        o[c] = (im->px[((size_t)iy[0] * im->w + ix[0]) * 4 + c] * w[0]
                + im->px[((size_t)iy[0] * im->w + ix[1]) * 4 + c] * w[1]
                + im->px[((size_t)iy[1] * im->w + ix[0]) * 4 + c] * w[2]
                + im->px[((size_t)iy[1] * im->w + ix[1]) * 4 + c] * w[3]) * (1.0f / 255);
    }
}

/* fx 3, sky with dawn (a native port of a pixel shader of a third-party
   game, from its compiled code): opaque; the piece's image is _MainTex (the night sky, point,
   repeat), the second image _Moon (point, clamp), fp[1] the image of _Day
   (bilinear, repeat), fp[2] of _Sun (bilinear, clamp), fp[0] = _Dawn.
   Rendered into the piece's cache when _Dawn changes. */
static void fab_fx_sky_render(fab_sc_piece *q)
{
    const fab_sc_image *mt = &fab_sc.img[q->img], *mo = &fab_sc.img[q->fxaux], *dy = &fab_sc.img[(int)q->fp[1]],
                       *sn = &fab_sc.img[(int)q->fp[2]];
    float d = q->fp[0], S[4], Mo[4], Dy[4], N[4], r1[4], r2[4], R2[4], r0[4];
    int i, j, c;

    for(j = 0; j < q->h; j++)
    {
        float v = 1 - (j + 0.5f) / q->h;

        for(i = 0; i < q->w; i++)
        {
            float u = (i + 0.5f) / q->w, w, a2, y0, qq, k, ax, t;
            unsigned char *o = q->fxbuf + ((size_t)j * q->w + i) * 3;

            fab_fx_tex(sn, (u + 0.4f * d * d - 0.3f) * (d + 0.9f) - (d - 0.1f) * 0.5f,
                       (v + 0.8f - 1.5f * d) * (d + 0.9f) - (d - 0.1f) * 0.5f, 1, 0, S);
            w = S[3] * fabsf(2 - d) * (1 - d);
            a2 = S[3] * S[3];
            r2[0] = (fabsf(2 - d) * S[3] + S[0]) * a2 * S[3];
            r2[1] = (S[1] - w * 0.5f) * a2 * S[3];
            r2[2] = (S[2] - w * 0.5f) * a2 * S[3];
            r2[3] = S[3] * S[3] * S[3];
            fab_fx_tex(dy, u, v, 1, 1, Mo);
            Mo[1] += (1 - d) * 0.5f * (1 - v);
            Mo[0] += (1 - d) * (1 - v);
            r1[0] = r2[0] * 4 + Mo[0];
            r1[1] = r2[1] * 4 + Mo[1];
            r1[2] = r2[2] * 4 + Mo[2];
            y0 = (0.4f * d * d - 0.1f) * (0.4f + u);
            y0 = 2 * y0 * y0 * y0;
            qq = 2 - y0 * y0;
            fab_fx_tex(mo, u + 0.5f * d, v - (10 * u + 2) * d, 0, 0, Dy);
            k = Dy[2] * 6;
            k = k < 0 ? 0 : (k > 2 ? 2 : k);
            k -= 50 * d;
            k = (k < 0 ? 0 : (k > 1 ? 1 : k)) * Dy[3];
            fab_fx_tex(mt, u + 0.4f * d, v, 0, 1, N);
            for(c = 0; c < 3; c++)
            {
                R2[c] = k * (Dy[c] - N[c]) + N[c];
            }
            ax = (1 - v) * d * R2[2];
            t = 3 * d * R2[2] * qq;
            r0[0] = t + 2 * qq * ax + R2[0];
            r0[1] = t + qq * ax + R2[1];
            r0[2] = t + R2[2];
            for(c = 0; c < 3; c++)
            {
                float vv = d * (r1[c] - r0[c]) + r0[c];

                o[c] = (unsigned char)(vv <= 0 ? 0 : (vv >= 1 ? 255 : (int)(vv * 255 + 0.5f)));
            }
        }
    }
    q->fp[15] = d;
}

static void fab_fx_sky(s_screen *scr, int x, int y, fab_sc_piece *q)
{
    int i, j, x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + q->w > scr->width ? scr->width : x + q->w, y1 = y + q->h > scr->height ? scr->height : y + q->h;
    unsigned a = q->alpha >= 1 ? 255 : (q->alpha <= 0 ? 0 : (unsigned)(q->alpha * 255 + 0.5f));

    if(!q->fxbuf)
    {
        q->fxbuf = calloc((size_t)q->w * q->h, 3);
        if(!q->fxbuf)
        {
            return;
        }
        q->fp[15] = -1;
    }
    if(q->fp[15] != q->fp[0])
    {
        fab_fx_sky_render(q);
    }
    if(!a)
    {
        return;
    }
    for(j = y0; j < y1; j++)
    {
        unsigned char *d = (unsigned char *)scr->data + ((size_t)j * scr->width + x0) * 4;
        const unsigned char *c = q->fxbuf + ((size_t)(j - y) * q->w + (x0 - x)) * 3;

        for(i = x0; i < x1; i++, d += 4, c += 3)
        {
            if(a == 255)
            {
                d[0] = c[0];
                d[1] = c[1];
                d[2] = c[2];
            }
            else
            {
                d[0] = (unsigned char)((c[0] * a + d[0] * (255 - a) + 127) / 255);
                d[1] = (unsigned char)((c[1] * a + d[1] * (255 - a) + 127) / 255);
                d[2] = (unsigned char)((c[2] * a + d[2] * (255 - a) + 127) / 255);
            }
        }
    }
}

/* sprite queue callback: a piece drawn by its native shader at (x, y) */
static void fab_sc_fx(s_screen *scr, int x, int y, void *arg)
{
    fab_sc_piece *q = (fab_sc_piece *)arg;
    int i, j, x0, y0, x1, y1;
    float o[4], pa = q->alpha, tc[4], t = fab_sc.time;
    const float *tab = NULL;
    const fab_sc_image *mt;
    double t0 = 0;

    if(!scr || scr->pixelformat != PIXEL_32 || q->img < 0 || q->img >= fab_sc.nimg || !fab_sc.img[q->img].px)
    {
        return;
    }
    if(q->fx == 3)
    {
        fab_fx_sky(scr, x, y, q);
        return;
    }
    mt = &fab_sc.img[q->img];
    x0 = x < 0 ? 0 : x;
    y0 = y < 0 ? 0 : y;
    x1 = x + q->w > scr->width ? scr->width : x + q->w;
    y1 = y + q->h > scr->height ? scr->height : y + q->h;
    if(q->fx == 1)
    {
        /* the sea: opaque, a cache of its pixels (piece-local) */
        if(!q->fxbuf)
        {
            q->fxbuf = calloc((size_t)q->w * q->h, 3);
        }
        if(fab_fx_slow && q->fxbuf && q->fxstamp + 1 == fab_fx_frame && x0 - x >= q->fxc0 && x1 - x <= q->fxc1
           && y0 - y >= q->fxr0 && y1 - y <= q->fxr1 && pa >= 1)
        {
            for(j = y0; j < y1; j++)
            {
                unsigned char *d = (unsigned char *)scr->data + ((size_t)j * scr->width + x0) * 4;
                const unsigned char *c = q->fxbuf + ((size_t)(j - y) * q->w + (x0 - x)) * 3;

                for(i = x0; i < x1; i++, d += 4, c += 3)
                {
                    d[0] = c[0];
                    d[1] = c[1];
                    d[2] = c[2];
                }
            }
            return;
        }
        tab = fab_fx_seatab(q);
        if(!tab)
        {
            return;
        }
        t0 = fab_now();
        tc[0] = fab_fx_cos(0.5f * t);
        tc[1] = fab_fx_sin(0.5f * t);
        tc[2] = fab_fx_cos(2 * t);
        tc[3] = fab_fx_sin(2 * t);
        for(j = y0; j < y1; j++)
        {
            unsigned char *d = (unsigned char *)scr->data + ((size_t)j * scr->width + x0) * 4;
            unsigned char *c = q->fxbuf ? q->fxbuf + ((size_t)(j - y) * q->w + (x0 - x)) * 3 : NULL;

            for(i = x0; i < x1; i++, d += 4)
            {
                unsigned char r, g, b;

                fab_fx_sea(q, tab, i - x, j - y, (i + 0.5f) / scr->width, tc, o);
                r = (unsigned char)(o[0] * o[3] * 255 + 0.5f);
                g = (unsigned char)(o[1] * o[3] * 255 + 0.5f);
                b = (unsigned char)(o[2] * o[3] * 255 + 0.5f);
                if(c)
                {
                    c[0] = r;
                    c[1] = g;
                    c[2] = b;
                    c += 3;
                }
                if(pa >= 1 && o[3] >= 1)
                {
                    d[0] = r;
                    d[1] = g;
                    d[2] = b;
                }
                else
                {
                    float k = 1 - o[3] * pa;

                    d[0] = (unsigned char)(fab_fx_sat(r * (1.0f / 255) * pa + d[0] * (1.0f / 255) * k) * 255 + 0.5f);
                    d[1] = (unsigned char)(fab_fx_sat(g * (1.0f / 255) * pa + d[1] * (1.0f / 255) * k) * 255 + 0.5f);
                    d[2] = (unsigned char)(fab_fx_sat(b * (1.0f / 255) * pa + d[2] * (1.0f / 255) * k) * 255 + 0.5f);
                }
            }
        }
        q->fxstamp = fab_fx_frame;
        q->fxc0 = x0 - x;
        q->fxc1 = x1 - x;
        q->fxr0 = y0 - y;
        q->fxr1 = y1 - y;
        /* the sea's time this frame (every sea piece), averaged */
        if(fab_fx_cost_at != fab_fx_frame)
        {
            if(fab_fx_cost_frame > 0)
            {
                fab_fx_cost = fab_fx_cost * 0.9 + fab_fx_cost_frame * 0.1;
                if(!fab_fx_slow && fab_fx_cost > FAB_FX_SLOW_MS)
                {
                    fab_fx_slow = 1;
                    printf("fab_scroll: the sea takes %.1f ms a frame: drawn every other frame\n", fab_fx_cost);
                }
            }
            fab_fx_cost_frame = 0;
            fab_fx_cost_at = fab_fx_frame;
        }
        fab_fx_cost_frame += (fab_now() - t0) * 1000.0;
        return;
    }
    /* the floating debris: premultiplied RGBA, cached as the sea's (piece-local) */
    if(fab_fx_slow && !q->fxbuf)
    {
        q->fxbuf = calloc((size_t)q->w * q->h, 4);
    }
    if(fab_fx_slow && q->fxbuf && q->fxstamp + 1 == fab_fx_frame && x0 - x >= q->fxc0 && x1 - x <= q->fxc1
       && y0 - y >= q->fxr0 && y1 - y <= q->fxr1)
    {
        for(j = y0; j < y1; j++)
        {
            unsigned char *d = (unsigned char *)scr->data + ((size_t)j * scr->width + x0) * 4;
            const unsigned char *c = q->fxbuf + ((size_t)(j - y) * q->w + (x0 - x)) * 4;

            for(i = x0; i < x1; i++, d += 4, c += 4)
            {
                unsigned a = c[3];

                if(!a && !c[0] && !c[1] && !c[2])
                {
                    continue;
                }
                if(pa < 1)
                {
                    a = (unsigned)(a * pa + 0.5f);
                    d[0] = (unsigned char)fab_fx_clampi((int)(c[0] * pa + 0.5f) + (d[0] * (255 - (int)a) + 127) / 255);
                    d[1] = (unsigned char)fab_fx_clampi((int)(c[1] * pa + 0.5f) + (d[1] * (255 - (int)a) + 127) / 255);
                    d[2] = (unsigned char)fab_fx_clampi((int)(c[2] * pa + 0.5f) + (d[2] * (255 - (int)a) + 127) / 255);
                    continue;
                }
                d[0] = (unsigned char)fab_fx_clampi(c[0] + (d[0] * (255 - (int)a) + 127) / 255);
                d[1] = (unsigned char)fab_fx_clampi(c[1] + (d[1] * (255 - (int)a) + 127) / 255);
                d[2] = (unsigned char)fab_fx_clampi(c[2] + (d[2] * (255 - (int)a) + 127) / 255);
            }
        }
        return;
    }
    for(j = y0; j < y1; j++)
    {
        unsigned char *d = (unsigned char *)scr->data + ((size_t)j * scr->width + x0) * 4;
        unsigned char *c = (fab_fx_slow && q->fxbuf) ? q->fxbuf + ((size_t)(j - y) * q->w + (x0 - x)) * 4 : NULL;
        const float *f = q->fp;

        for(i = x0; i < x1; i++, d += 4, c += c ? 4 : 0)
        {
            float k, lx = (float)(i - x) + 0.5f, ly = (float)(j - y) + 0.5f;
            float ix = f[4] * lx + f[5] * ly + f[6], iy = f[7] * lx + f[8] * ly + f[9];

            if(c)
            {
                c[0] = c[1] = c[2] = c[3] = 0;
            }
            if(ix < 0 || iy < 0 || ix >= mt->w || iy >= mt->h)
            {
                continue;
            }
            if(q->fxdry && q->fxdry[(int)iy * mt->w + (int)ix] == 2)
            {
                continue;
            }
            if(q->fxdry && q->fxdry[(int)iy * mt->w + (int)ix] == 1)
            {
                /* above the water: the sprite's texel (rgb a^2, a^3) */
                const unsigned char *s = mt->px + ((size_t)(int)iy * mt->w + (int)ix) * 4;

                if(!s[3])
                {
                    continue;
                }
                if(s[3] == 255)
                {
                    if(c)
                    {
                        c[0] = s[0];
                        c[1] = s[1];
                        c[2] = s[2];
                        c[3] = 255;
                    }
                    if(pa >= 1)
                    {
                        d[0] = s[0];
                        d[1] = s[1];
                        d[2] = s[2];
                        continue;
                    }
                }
            }
            fab_fx_debris(q, lx - 0.5f, ly - 0.5f, o);
            if(c)
            {
                c[0] = (unsigned char)(o[0] * 255 + 0.5f);
                c[1] = (unsigned char)(o[1] * 255 + 0.5f);
                c[2] = (unsigned char)(o[2] * 255 + 0.5f);
                c[3] = (unsigned char)(o[3] * 255 + 0.5f);
            }
            if(o[3] <= 0 && o[0] <= 0 && o[1] <= 0 && o[2] <= 0)
            {
                continue;
            }
            /* premultiplied: d = o + d (1 - a), the piece's opacity on both */
            k = 1 - o[3] * pa;
            d[0] = (unsigned char)(fab_fx_sat(o[0] * pa + d[0] * (1.0f / 255) * k) * 255 + 0.5f);
            d[1] = (unsigned char)(fab_fx_sat(o[1] * pa + d[1] * (1.0f / 255) * k) * 255 + 0.5f);
            d[2] = (unsigned char)(fab_fx_sat(o[2] * pa + d[2] * (1.0f / 255) * k) * 255 + 0.5f);
        }
    }
    if(fab_fx_slow && q->fxbuf)
    {
        q->fxstamp = fab_fx_frame;
        q->fxc0 = x0 - x;
        q->fxc1 = x1 - x;
        q->fxr0 = y0 - y;
        q->fxr1 = y1 - y;
    }
}

/* sprite queue callback: the streaks of an emitter (stretched billboards
   along -x or +x: horizontal, length and width in world units). The
   material is Unity's Default-Particle, a round soft blob: stretched, it
   fades to nothing at the ends and at the edges. Its coverage is
   approximated by (1 - r^2)^2 of the distance r from the centre (1 at the
   rim); a flat rectangle made the streaks hard lines that flashed by.) */
static void fab_sc_streaks(s_screen *scr, int x, int y, void *arg)
{
    fab_sc_emitter *e = (fab_sc_emitter *)arg;
    int k, i, j, w;

    if(!scr || scr->pixelformat != PIXEL_32)
    {
        return;
    }
    w = (int)(e->width * FAB_SC_PPU + 0.5f);
    if(w < 1)
    {
        w = 1;
    }
    for(k = 0; k < e->n; k++)
    {
        const fab_sc_particle *p = &e->p[k];
        /* the billboard reaches back from the particle, against its motion */
        float xa = p->x, xb = p->x - e->d[0] * e->length;
        int c0 = x + (int)floorf(((xa < xb ? xa : xb) - fab_sc.x0) * FAB_SC_PPU);
        int c1 = x + (int)floorf(((xa < xb ? xb : xa) - fab_sc.x0) * FAB_SC_PPU);
        int r0 = y + (int)floorf((fab_sc.top - (p->y + p->z)) * FAB_SC_PPU - w * 0.5f + 0.5f);
        float pa = p->a, cx = (c0 + c1) * 0.5f, hl = (c1 - c0) * 0.5f, cy = r0 + w * 0.5f, hw = w * 0.5f;

        if(pa <= 0.0f || hl <= 0.0f)
        {
            continue;
        }
        if(c0 < 0)
        {
            c0 = 0;
        }
        if(c1 > scr->width)
        {
            c1 = scr->width;
        }
        for(j = r0; j < r0 + w; j++)
        {
            unsigned char *d;
            float v = (j + 0.5f - cy) / hw;

            if(j < 0 || j >= scr->height)
            {
                continue;
            }
            d = (unsigned char *)scr->data + ((size_t)j * scr->width + c0) * 4;
            for(i = c0; i < c1; i++, d += 4)
            {
                float u = (i + 0.5f - cx) / hl, r2 = u * u + v * v, f;
                unsigned a;

                if(r2 >= 1.0f)
                {
                    continue;
                }
                f = (1.0f - r2) * (1.0f - r2);
                a = (unsigned)(pa * f * 255.0f + 0.5f);
                if(!a)
                {
                    continue;
                }
                d[0] = (unsigned char)((255 * a + d[0] * (255 - a) + 127) / 255);
                d[1] = (unsigned char)((255 * a + d[1] * (255 - a) + 127) / 255);
                d[2] = (unsigned char)((255 * a + d[2] * (255 - a) + 127) / 255);
            }
        }
    }
}

/* own generator: the engine's random sequence is left alone */
static unsigned fab_sc_seed = 12345u;

static float fab_sc_rand01(void)
{
    fab_sc_seed = fab_sc_seed * 1664525u + 1013904223u;
    return (float)(fab_sc_seed >> 8) / 16777216.0f;
}

//fab_scroll_load(path): "" unloads
HRESULT fab_scroll_load(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    const char *path = fab_arg_str(varlist, 0, paramCount);
    int i;

    if(!path)
    {
        printf("Function requires a path: fab_scroll_load(path)\n");
        *pretvar = NULL;
        return E_FAIL;
    }
    if(fab_sc.ok && !strcmp(fab_sc.path, path))
    {
        /* same file: back to the rest state */
        fab_sc_reset();
        for(i = 0; i < fab_sc.npiece; i++)
        {
            fab_sc.piece[i].dx = 0;
            fab_sc.piece[i].alpha = fab_sc.piece[i].alpha0;
        }
        fab_ret_long(pretvar, 1);
        return S_OK;
    }
    fab_sc_free();
    if(!path[0])
    {
        fab_ret_long(pretvar, 1);
        return S_OK;
    }
    fab_ret_long(pretvar, fab_sc_parse(path));
    fab_sc_reset();
    return S_OK;
}

/* the pieces' "on" flags of the file are reloaded with the file only: they
   change through fab_scroll_show */

//fab_scroll_active(path, on): a recycler (its object's active state)
HRESULT fab_scroll_active(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    const char *path = fab_arg_str(varlist, 0, paramCount);
    LONG on = 0;
    int i, found = 0;

    fab_arg_long(varlist, 1, paramCount, &on);
    for(i = 0; path && i < fab_sc.nrec; i++)
    {
        if(!strcmp(fab_sc.rec[i].path, path))
        {
            fab_sc.rec[i].active = on ? 1 : 0;
            found = 1;
        }
    }
    fab_ret_long(pretvar, found);
    return S_OK;
}

//fab_scroll_show(path, on): every piece at or below that object
HRESULT fab_scroll_show(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    const char *path = fab_arg_str(varlist, 0, paramCount);
    LONG on = 0;
    int i, found = 0;
    size_t ln;

    fab_arg_long(varlist, 1, paramCount, &on);
    if(!path)
    {
        fab_ret_long(pretvar, 0);
        return S_OK;
    }
    ln = strlen(path);
    for(i = 0; i < fab_sc.npiece; i++)
    {
        const char *p = fab_sc.piece[i].path;

        if(!strncmp(p, path, ln) && (p[ln] == 0 || p[ln] == '/'))
        {
            fab_sc.piece[i].on = on ? 1 : 0;
            found++;
        }
    }
    fab_ret_long(pretvar, found);
    return S_OK;
}

//fab_scroll_offset(path, dx, dy): a layer drawn moved by (dx, dy) world units
//(y up), e.g. a rigid layer no recycler moves
HRESULT fab_scroll_offset(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    const char *path = fab_arg_str(varlist, 0, paramCount);
    DOUBLE dx = 0, dy = 0;
    int i, found = 0;

    fab_arg_double(varlist, 1, paramCount, &dx);
    fab_arg_double(varlist, 2, paramCount, &dy);
    for(i = 0; path && i < fab_sc.nlayer; i++)
    {
        if(!strcmp(fab_sc.layer[i].path, path))
        {
            fab_sc.layer[i].ox = (float)dx;
            fab_sc.layer[i].oy = (float)dy;
            found = 1;
        }
    }
    fab_ret_long(pretvar, found);
    return S_OK;
}

//fab_scroll_anim(root, t): the clip of an animated root at t seconds (frame
//1 + t x fps, the last one held); t < 0: the rest pose
HRESULT fab_scroll_anim(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    const char *path = fab_arg_str(varlist, 0, paramCount);
    DOUBLE t = -1;
    int i, found = 0;

    fab_arg_double(varlist, 1, paramCount, &t);
    for(i = 0; path && i < fab_sc.nanim; i++)
    {
        fab_sc_anim *an = &fab_sc.anim[i];

        if(!strcmp(an->path, path))
        {
            an->frame = t < 0 ? 0 : 1 + (int)floor(t * an->fps + 1e-6);
            if(an->frame >= an->nfr)
            {
                an->frame = an->nfr - 1;
            }
            found = 1;
        }
    }
    fab_ret_long(pretvar, found);
    return S_OK;
}

//fab_scroll_alpha(path, a): the opacity (0..1) of every piece at or below that
//object path; returns the count
HRESULT fab_scroll_alpha(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    const char *path = fab_arg_str(varlist, 0, paramCount);
    DOUBLE a = 1;
    int i, found = 0;
    size_t ln;

    fab_arg_double(varlist, 1, paramCount, &a);
    if(!path)
    {
        fab_ret_long(pretvar, 0);
        return S_OK;
    }
    ln = strlen(path);
    for(i = 0; i < fab_sc.npiece; i++)
    {
        const char *p = fab_sc.piece[i].path;

        if(!strncmp(p, path, ln) && (p[ln] == 0 || p[ln] == '/'))
        {
            fab_sc.piece[i].alpha = a < 0 ? 0 : (a > 1 ? 1 : (float)a);
            found++;
        }
    }
    fab_ret_long(pretvar, found);
    return S_OK;
}

//fab_scroll_uv(path, px): the pieces of that path (or below it) drawn with
//their image shifted left by px, wrapping (a material whose texture offset
//scrolls, e.g. scrolling window quads); returns the count
HRESULT fab_scroll_uv(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    const char *path = fab_arg_str(varlist, 0, paramCount);
    LONG u = 0;
    int i, found = 0;
    size_t ln;

    fab_arg_long(varlist, 1, paramCount, &u);
    if(!path)
    {
        fab_ret_long(pretvar, 0);
        return S_OK;
    }
    ln = strlen(path);
    for(i = 0; i < fab_sc.npiece; i++)
    {
        const char *p = fab_sc.piece[i].path;

        if(!strncmp(p, path, ln) && (p[ln] == 0 || p[ln] == '/'))
        {
            fab_sc.piece[i].u = (int)u;
            found++;
        }
    }
    fab_ret_long(pretvar, found);
    return S_OK;
}

//fab_scroll_fx(path, k, value): parameter k of the native shader of every fx
//piece at or below that path (the sea's _Scroll: k 0); returns the count
HRESULT fab_scroll_fx(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    const char *path = fab_arg_str(varlist, 0, paramCount);
    LONG k = 0;
    DOUBLE v = 0;
    int i, found = 0;
    size_t ln;

    fab_arg_long(varlist, 1, paramCount, &k);
    fab_arg_double(varlist, 2, paramCount, &v);
    if(!path || k < 0 || k >= 16)
    {
        fab_ret_long(pretvar, 0);
        return S_OK;
    }
    ln = strlen(path);
    for(i = 0; i < fab_sc.npiece; i++)
    {
        const char *p = fab_sc.piece[i].path;

        if(fab_sc.piece[i].fx && !strncmp(p, path, ln) && (p[ln] == 0 || p[ln] == '/'))
        {
            fab_sc.piece[i].fp[k] = (float)v;
            found++;
        }
    }
    fab_ret_long(pretvar, found);
    return S_OK;
}

//fab_scroll_frame(dt, camleft): moves and recycles the active recyclers'
//layers (camleft: world x of the screen's left edge), then queues the shown
//pieces; once per frame
HRESULT fab_scroll_frame(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    DOUBLE dt = 0, cl = 0;
    int i, k, j;

    *pretvar = NULL;
    if(!fab_sc.ok || !fab_arg_double(varlist, 0, paramCount, &dt) || !fab_arg_double(varlist, 1, paramCount, &cl))
    {
        return S_OK;
    }
    fab_sc.time += (float)dt;
    fab_fx_frame++;
    for(i = 0; i < fab_sc.nrec; i++)
    {
        fab_sc_rec *r = &fab_sc.rec[i];

        if(!r->active)
        {
            continue;
        }
        for(k = 0; k < r->n; k++)
        {
            int li = r->layer[k];
            fab_sc_layer *l;

            if(li < 0 || li >= fab_sc.nlayer)
            {
                continue;
            }
            l = &fab_sc.layer[li];
            l->off += (float)dt * r->v[k];
            /* Layer.Recylce(extraMargin) */
            for(j = 0; j < fab_sc.npiece; j++)
            {
                fab_sc_piece *q = &fab_sc.piece[j];
                float x;

                if(q->layer != li)
                {
                    continue;
                }
                x = q->x0 + l->off + q->dx;
                if(x < (float)cl - r->margin - q->hw - l->pad)
                {
                    q->dx += FAB_SC_CAMW + r->margin * 2 + q->hw + l->pad;
                }
            }
        }
    }
    /* the scrolling materials (uv lines) */
    for(j = 0; j < fab_sc.npiece; j++)
    {
        fab_sc_piece *q = &fab_sc.piece[j];

        if(q->uspeed != 0 && q->img >= 0 && q->img < fab_sc.nimg && fab_sc.img[q->img].w > 0)
        {
            float w = (float)fab_sc.img[q->img].w;

            q->uacc = fmodf(q->uacc + (float)dt * q->uspeed, w);
            if(q->uacc < 0)
            {
                q->uacc += w;
            }
            q->u = (int)q->uacc;
        }
    }
    /* the emitters of the active recyclers: emission, motion, death */
    for(i = 0; i < fab_sc.nemit; i++)
    {
        fab_sc_emitter *e = &fab_sc.emit[i];

        if(e->owner >= 0 && e->owner < fab_sc.nrec && !fab_sc.rec[e->owner].active)
        {
            continue;
        }
        for(k = 0; k < e->n; k++)
        {
            fab_sc_particle *p = &e->p[k];

            p->t += (float)dt;
            if(p->t >= e->life)
            {
                e->p[k--] = e->p[--e->n];
                continue;
            }
            p->x += e->d[0] * e->speed * (float)dt;
            p->y += e->d[1] * e->speed * (float)dt;
            p->z += e->d[2] * e->speed * (float)dt;
        }
        e->acc += (float)dt * e->rate;
        while(e->acc >= 1.0f)
        {
            float r = e->radius * sqrtf(fab_sc_rand01()), th = 6.2831853f * fab_sc_rand01();
            float cu = r * cosf(th), cv = r * sinf(th);
            fab_sc_particle *p;

            e->acc -= 1.0f;
            if(e->n >= FAB_SC_MAXP)
            {
                continue;
            }
            p = &e->p[e->n++];
            p->x = e->x + e->u[0] * cu + e->v[0] * cv;
            p->y = e->y + e->u[1] * cu + e->v[1] * cv;
            p->z = e->z + e->u[2] * cu + e->v[2] * cv;
            p->a = e->amin + (e->amax - e->amin) * fab_sc_rand01();
            p->t = 0;
        }
        /* screen origin of the level: x = -advancex, row of y + z = 0 */
        /* (x, y): screen place of the level picture's top-left */
        spriteq_add_callback((int)floorf(-advancex + 0.5f), (int)floorf(-advancey + 0.5f), e->depth, 0, fab_sc_streaks, e);
    }
    for(j = 0; j < fab_sc.npiece; j++)
    {
        fab_sc_piece *q = &fab_sc.piece[j];
        fab_sc_layer *l = &fab_sc.layer[q->layer];
        int x, y, z, sid;

        if(q->fr)
        {
            /* animated piece: the frame of its clip (0: the rest pose, shown
               when on; the clip's frames show what the clip shows) */
            int f = fab_sc.anim[q->anim].frame;

            if(f >= q->nfr)
            {
                f = q->nfr - 1;
            }
            if(f == 0 && !q->on)
            {
                continue;
            }
            q->img = q->fr[f * 3];
            q->col = q->fr[f * 3 + 1];
            q->row = q->fr[f * 3 + 2];
            if(q->img < 0)
            {
                continue;
            }
            q->w = fab_sc.img[q->img].w;
            q->h = fab_sc.img[q->img].h;
        }
        else if(!q->on)
        {
            continue;
        }
        if(q->img < 0 || q->alpha <= 0 || (l->owner >= 0 && l->owner < fab_sc.nrec && !fab_sc.rec[l->owner].active))
        {
            continue;
        }
        x = (int)floorf(q->col + (l->off + q->dx + l->ox) * FAB_SC_PPU - advancex + 0.5f);
        y = (int)floorf(q->row - l->oy * FAB_SC_PPU - advancey + 0.5f);
        if(x >= videomodes.hRes || x + q->w <= 0 || y >= videomodes.vRes || y + q->h <= 0)
        {
            continue;
        }
        if(q->group == 0)
        {
            z = MIN_INT;
            sid = -1000000 + j;
        }
        else if(q->group == 1)
        {
            z = q->depth;
            sid = 0;
        }
        else
        {
            z = FRONTPANEL_Z;
            sid = -1000000 + j;
        }
        spriteq_add_callback(x, y, z, sid, q->fx ? fab_sc_fx : fab_sc_blit, q);
    }
    return S_OK;
}

/* ============================================================ registration */

void fab_register_functions(List *list)
{
    List_InsertAfter(list, (void *)fab_profile, "fab_profile");
    List_InsertAfter(list, (void *)fab_profile_dump, "fab_profile_dump");
    List_InsertAfter(list, (void *)fab_nav_load, "fab_nav_load");
    List_InsertAfter(list, (void *)fab_nav_free, "fab_nav_free");
    List_InsertAfter(list, (void *)fab_nav_sample, "fab_nav_sample");
    List_InsertAfter(list, (void *)fab_nav_floor, "fab_nav_floor");
    List_InsertAfter(list, (void *)fab_nav_raycast, "fab_nav_raycast");
    List_InsertAfter(list, (void *)fab_nav_patch, "fab_nav_patch");
    List_InsertAfter(list, (void *)fab_nav_path, "fab_nav_path");
    List_InsertAfter(list, (void *)fab_camera, "fab_camera");
    List_InsertAfter(list, (void *)fab_postfx_load, "fab_postfx_load");
    List_InsertAfter(list, (void *)fab_postfx, "fab_postfx");
    List_InsertAfter(list, (void *)fab_postfx_bloom, "fab_postfx_bloom");
    List_InsertAfter(list, (void *)fab_postfx_flare, "fab_postfx_flare");
    List_InsertAfter(list, (void *)fab_rumble, "fab_rumble");
    List_InsertAfter(list, (void *)fab_quit, "fab_quit");
    List_InsertAfter(list, (void *)fab_postfx_zsplit, "fab_postfx_zsplit");
    List_InsertAfter(list, (void *)fab_postfx_bullet, "fab_postfx_bullet");
    List_InsertAfter(list, (void *)fab_postfx_lofi, "fab_postfx_lofi");
    List_InsertAfter(list, (void *)fab_postfx_screenquad, "fab_postfx_screenquad");
    List_InsertAfter(list, (void *)fab_postfx_grayscale, "fab_postfx_grayscale");
    List_InsertAfter(list, (void *)fab_scroll_load, "fab_scroll_load");
    List_InsertAfter(list, (void *)fab_scroll_active, "fab_scroll_active");
    List_InsertAfter(list, (void *)fab_scroll_show, "fab_scroll_show");
    List_InsertAfter(list, (void *)fab_scroll_frame, "fab_scroll_frame");
    List_InsertAfter(list, (void *)fab_scroll_offset, "fab_scroll_offset");
    List_InsertAfter(list, (void *)fab_scroll_anim, "fab_scroll_anim");
    List_InsertAfter(list, (void *)fab_scroll_alpha, "fab_scroll_alpha");
    List_InsertAfter(list, (void *)fab_scroll_uv, "fab_scroll_uv");
    List_InsertAfter(list, (void *)fab_scroll_fx, "fab_scroll_fx");
    List_InsertAfter(list, (void *)fab_postfx_post, "fab_postfx_post");
    List_InsertAfter(list, (void *)fab_postfx_vignette, "fab_postfx_vignette");
#ifdef FAB_SAB_COMPAT
    /* the same functions under their old SAB names (engines/8025/sab) */
    List_InsertAfter(list, (void *)fab_profile, "sab_profile");
    List_InsertAfter(list, (void *)fab_profile_dump, "sab_profile_dump");
    List_InsertAfter(list, (void *)fab_nav_load, "sab_nav_load");
    List_InsertAfter(list, (void *)fab_nav_free, "sab_nav_free");
    List_InsertAfter(list, (void *)fab_nav_sample, "sab_nav_sample");
    List_InsertAfter(list, (void *)fab_nav_floor, "sab_nav_floor");
    List_InsertAfter(list, (void *)fab_nav_raycast, "sab_nav_raycast");
    List_InsertAfter(list, (void *)fab_nav_patch, "sab_nav_patch");
    List_InsertAfter(list, (void *)fab_nav_path, "sab_nav_path");
    List_InsertAfter(list, (void *)fab_camera, "sab_camera");
    List_InsertAfter(list, (void *)fab_postfx_load, "sab_postfx_load");
    List_InsertAfter(list, (void *)fab_postfx, "sab_postfx");
    List_InsertAfter(list, (void *)fab_postfx_bloom, "sab_postfx_bloom");
    List_InsertAfter(list, (void *)fab_postfx_flare, "sab_postfx_flare");
    List_InsertAfter(list, (void *)fab_rumble, "sab_rumble");
    List_InsertAfter(list, (void *)fab_quit, "sab_quit");
    List_InsertAfter(list, (void *)fab_postfx_zsplit, "sab_postfx_zsplit");
    List_InsertAfter(list, (void *)fab_postfx_bullet, "sab_postfx_bullet");
    List_InsertAfter(list, (void *)fab_postfx_lofi, "sab_postfx_lofi");
    List_InsertAfter(list, (void *)fab_postfx_screenquad, "sab_postfx_screenquad");
    List_InsertAfter(list, (void *)fab_postfx_grayscale, "sab_postfx_grayscale");
    List_InsertAfter(list, (void *)fab_scroll_load, "sab_scroll_load");
    List_InsertAfter(list, (void *)fab_scroll_active, "sab_scroll_active");
    List_InsertAfter(list, (void *)fab_scroll_show, "sab_scroll_show");
    List_InsertAfter(list, (void *)fab_scroll_frame, "sab_scroll_frame");
    List_InsertAfter(list, (void *)fab_scroll_offset, "sab_scroll_offset");
    List_InsertAfter(list, (void *)fab_scroll_anim, "sab_scroll_anim");
    List_InsertAfter(list, (void *)fab_scroll_alpha, "sab_scroll_alpha");
    List_InsertAfter(list, (void *)fab_scroll_uv, "sab_scroll_uv");
    List_InsertAfter(list, (void *)fab_scroll_fx, "sab_scroll_fx");
    List_InsertAfter(list, (void *)fab_postfx_post, "sab_postfx_post");
    List_InsertAfter(list, (void *)fab_postfx_vignette, "sab_postfx_vignette");
#endif
}
