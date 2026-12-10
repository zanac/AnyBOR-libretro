/*
 * fab/fab_postfx.c - Post effects: colour grading, bloom, flare, vignette, grayscale, lo-fi palette.
 * Part of fab.c: #included by it, not compiled on its own.
 */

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
/* duel bullet time (fab_cinematic_set / fab_cinematic_load_palette) */
static int fab_bt_vig = 0, fab_bt_box = 0;
static double fab_bt_dark = 0, fab_bt_sharp = 0, fab_bt_contrast = 0, fab_bt_red = 1, fab_bt_density = 0,
              fab_bt_aspect = 16.0 / 9.0, fab_bt_lofi_amount = 0.17;
static unsigned char *fab_bt_lofi = NULL;      /* 16^3 RGB */
/* screen-quad fade (a level-complete wipe): F, shader time, noise 512^2 */
static double fab_dissolve_fade = 0, fab_dissolve_time = 0;
static unsigned char *fab_dissolve_noise = NULL;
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
    return fab_postfx_grading() || fab_gs_amount > 0 || (fab_dissolve_fade > 0 && fab_dissolve_noise);
}

int fab_postfx_split(void)
{
    return fab_pfx_zsplit_set ? fab_pfx_zsplit : HUD_Z;
}

HRESULT fab_grade_load(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    const char *lp = fab_arg_str(varlist, 0, paramCount), *cp = fab_arg_str(varlist, 1, paramCount);
    size_t len = 0;
    char *buf;
    int n;

    fab_ret_long(pretvar, 0);
    /* a level's post effects start without the lens flare (fab_flare_set) */
    fab_fl_intensity = 0.0;
    if(!lp)
    {
        return S_OK;
    }
    buf = fab_read_file(lp, &len);
    if(!buf)
    {
        printf("fab_grade_load: cannot open %s\n", lp);
        return S_OK;
    }
    for(n = 2; n <= 256 && (size_t)n * n * n * 3 < len; n++)
    {
    }
    if((size_t)n * n * n * 3 != len)
    {
        printf("fab_grade_load: %s is not an N^3 RGB table (%d bytes)\n", lp, (int)len);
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
            printf("fab_grade_load: bad curves file %s\n", cp);
        }
        free(buf);
    }
    fab_ret_long(pretvar, 1);
    return S_OK;
}

HRESULT fab_grade_enable(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG on = 0, curves = 1;

    fab_arg_long(varlist, 0, paramCount, &on);
    fab_arg_long(varlist, 1, paramCount, &curves);
    fab_pfx_on = on ? 1 : 0;
    fab_pfx_curves_on = curves ? 1 : 0;
    *pretvar = NULL;
    return S_OK;
}

HRESULT fab_bloom_set(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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

HRESULT fab_flare_set(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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

//fab_quit_game(): quit the game (the main menu's QUIT, Application.Quit): the
//engine shuts down (its save, the logs) and the frontend closes the core
//(RETRO_ENVIRONMENT_SHUTDOWN); never returns
HRESULT fab_quit_game(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    *pretvar = NULL;
    borShutdown(0, "");
    return S_OK;
}

HRESULT fab_pad_rumble(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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

HRESULT fab_grade_set_split_z(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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


HRESULT fab_cinematic_set(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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
 * fab_grayscale_set(amount): Colorful's Grayscale on the camera's image,
 * after the grading (lum = 0.299 r + 0.587 g + 0.114 b, rgb = lerp(rgb, lum,
 * amount)); 0 = off. Works without the grading table.
 */
HRESULT fab_grayscale_set(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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

//fab_grade_load_final(path): an N^3 RGB table applied after the bloom ("" none)
HRESULT fab_grade_load_final(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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
        printf("fab_grade_load_final: cannot open %s\n", lp);
        return S_OK;
    }
    for(n = 2; n <= 256 && (size_t)n * n * n * 3 < len; n++)
    {
    }
    if((size_t)n * n * n * 3 != len)
    {
        printf("fab_grade_load_final: %s is not an N^3 RGB table (%d bytes)\n", lp, (int)len);
        free(buf);
        return S_OK;
    }
    fab_pp_lut = (unsigned char *)buf;
    fab_pp_n = n;
    memset(fab_pp_ckey, 0, sizeof(fab_pp_ckey));
    fab_ret_long(pretvar, 1);
    return S_OK;
}

//fab_vignette_set(on, cx, cy, sharpness, darkness, contrast, kr, kg, kb, edge): a static
//CC_ContrastVignette after the post LUT
HRESULT fab_vignette_set(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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

HRESULT fab_cinematic_load_palette(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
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
        printf("fab_cinematic_load_palette: %s is not a 16^3 RGB table\n", lp);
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
 * fab_dissolve_set(fade, time [, noise_path]): the dissolve to black (see
 * fab_dissolve_apply). fade 0..1, 0 = off; time in seconds drives the noise's
 * drift. noise_path: 512 x 512 bytes, top row first (loaded once, the first
 * call that gives it). Returns 1 when the noise table is loaded.
 */
HRESULT fab_dissolve_set(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    DOUBLE f = 0, t = 0;
    const char *np = fab_arg_str(varlist, 2, paramCount);

    fab_arg_double(varlist, 0, paramCount, &f);
    fab_arg_double(varlist, 1, paramCount, &t);
    fab_dissolve_fade = f;
    fab_dissolve_time = t;
    if(np && !fab_dissolve_noise)
    {
        size_t len = 0;
        char *buf = fab_read_file(np, &len);
        if(buf && len == 512 * 512)
        {
            fab_dissolve_noise = (unsigned char *)buf;
        }
        else
        {
            printf("fab_dissolve_set: %s is not a 512^2 table\n", np);
            free(buf);
        }
    }
    fab_ret_long(pretvar, fab_dissolve_noise != NULL);
    return S_OK;
}

static double fab_dissolve_sample(double s, double t)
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
    return ((fab_dissolve_noise[y0 * 512 + x0] * (1 - fx) + fab_dissolve_noise[y0 * 512 + x1] * fx) * (1 - fy)
            + (fab_dissolve_noise[y1 * 512 + x0] * (1 - fx) + fab_dissolve_noise[y1 * 512 + x1] * fx) * fy) / 255.0;
}

/*
 * The dissolve, on the 32-bit screen after the grading: a jagged edge sweeps
 * from the left to the right as the fade grows. Left of the edge the frame is
 * black; just right of it the picture is smeared sideways from the edge, then
 * it returns to normal. The edge is bent by the noise table, which drifts with
 * time, so the sweep looks torn rather than straight. Fade 1 is all black.
 */
static void fab_dissolve_apply(unsigned char *frame, int width, int height)
{
    const double edge_base = fab_dissolve_fade * 1.5 - 0.25;
    const double jaggedness = 0.4, smear_width = 0.08;
    unsigned char *original_row;
    int x, y;

    if(fab_dissolve_fade <= 0 || !fab_dissolve_noise)
    {
        return;
    }
    original_row = malloc((size_t)width * 4);
    if(!original_row)
    {
        return;
    }
    for(y = 0; y < height; y++)
    {
        const double v = (y + 0.5) / height;
        unsigned char *row = frame + (size_t)y * width * 4;

        memcpy(original_row, row, (size_t)width * 4);
        for(x = 0; x < width; x++)
        {
            const double u = (x + 0.5) / width;
            const double noise = fab_dissolve_sample(v * 0.7 + 0.1 * sin(3.0 * fab_dissolve_time + 5.0 * u), u * 0.3 + 0.2 * fab_dissolve_time);
            const double edge = edge_base + (noise - 0.5) * jaggedness;
            unsigned char *pixel = row + (size_t)x * 4;

            if(u < edge)
            {
                pixel[0] = pixel[1] = pixel[2] = 0;
            }
            else if(u < edge + smear_width)
            {
                int source = (int)(edge * width + 0.5) + (int)((u - edge) * width * 0.15);

                source = source < 0 ? 0 : (source >= width ? width - 1 : source);
                pixel[0] = original_row[source * 4];
                pixel[1] = original_row[source * 4 + 1];
                pixel[2] = original_row[source * 4 + 2];
            }
        }
    }
    free(original_row);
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
    fab_dissolve_apply(px, W, H);
}
