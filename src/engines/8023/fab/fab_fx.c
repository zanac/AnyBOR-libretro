/*
 * any/fab_fx.c - Procedural pixel effects of scroll pieces (sea, debris, sky) and the fade quad.
 * Part of any.c: #included by it, not compiled on its own.
 */

/* ------------------------------------------------------------ fx pieces
   Native ports of two pixel shaders of a third-party game, written from
   their compiled code (DXBC -> SPIR-V -> GLSL); uniform names kept. Point
   sampling, Unity uv (v up), _Time.y = fab_sc.time.

   1 animated sea: the piece's image is the tile (_MainTex, repeat), the
     second image the _AnimTex (repeat); fp[0] = _Scroll (fab_scroll_set_effect_param);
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
   approximated by (1 - r)^2 of the distance r from the centre (1 at the
   rim): a Gaussian-like blob, a quarter of its peak half way out; a flat
   rectangle made the streaks hard lines that flashed by. */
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
                f = 1.0f - sqrtf(r2);
                f *= f;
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
   change through fab_scroll_set_visible */

//fab_scroll_set_recycler_active(path, on): a recycler (its object's active state)
HRESULT fab_scroll_set_recycler_active(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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

//fab_scroll_set_visible(path, on): every piece at or below that object
HRESULT fab_scroll_set_visible(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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

//fab_scroll_set_offset(path, dx, dy): a layer drawn moved by (dx, dy) world units
//(y up), e.g. a rigid layer no recycler moves
HRESULT fab_scroll_set_offset(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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

//fab_scroll_set_clip_time(root, t): the clip of an animated root at t seconds (frame
//1 + t x fps, the last one held); t < 0: the rest pose
HRESULT fab_scroll_set_clip_time(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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

//fab_scroll_set_alpha(path, a): the opacity (0..1) of every piece at or below that
//object path; returns the count
HRESULT fab_scroll_set_alpha(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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

//fab_scroll_set_texture_shift(path, px): the pieces of that path (or below it) drawn with
//their image shifted left by px, wrapping (a material whose texture offset
//scrolls, e.g. scrolling window quads); returns the count
HRESULT fab_scroll_set_texture_shift(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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

//fab_scroll_set_effect_param(path, k, value): parameter k of the native shader of every fx
//piece at or below that path (the sea's _Scroll: k 0); returns the count
HRESULT fab_scroll_set_effect_param(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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

//fab_scroll_update(dt, camleft): moves and recycles the active recyclers'
//layers (camleft: world x of the screen's left edge), then queues the shown
//pieces; once per frame
HRESULT fab_scroll_update(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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
        /* truncated as the engine's layers and panels are ((int)(offset -
           advancex)): rounded, a piece snapped half a pixel of camera travel
           apart from the panel beside it, and their seam shimmered while the
           camera crept (the Train's wagon sides) */
        x = (int)(q->col + (l->off + q->dx + l->ox) * FAB_SC_PPU - advancex);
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
            /* the sort id keeps pieces of the same depth in file order: with
               0 for all, the queue's sort (not stable) swapped them from one
               frame to the next (the Set's fallen spotlight and its shadow,
               both at depth 562, flickered) */
            z = q->depth;
            sid = j;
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
