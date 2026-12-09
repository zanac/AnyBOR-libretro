/*
 * any/fab_scroll.c - Scrolling background layers and emitters.
 * Part of any.c: #included by it, not compiled on its own.
 */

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
    float off, ox, oy;          /* recycler motion; script offset (fab_scroll_set_offset) */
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
