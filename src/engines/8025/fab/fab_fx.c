/*
 * fab/fab_fx.c - Procedural pixel effects of scroll pieces: sea, floating
 * debris and dawn sky.
 * Part of fab.c: #included by it, not compiled on its own.
 *
 * Original implementation, written from a description of how each effect
 * looks and from the data its textures carry (fab/README.md, "fx lines"),
 * not from any shader code. The three kinds:
 *
 *   1 sea      a tile that slides sideways (parameter 0) while a flow texture
 *              bends it: the texture's red and blue channels say how far and
 *              in which direction a texel is pushed, green is its phase.
 *   2 debris   a sprite that bobs with the waves: the flow texture marks the
 *              texels that sway (blue is the strength), red 1 / green 0 marks
 *              the part under the water, which is not drawn.
 *   3 sky      a night sky with a moon, a day sky and a sun cross-faded by the
 *              dawn parameter.
 *
 * Every effect draws the pieces' texels with point sampling (pixel art)
 * except the day and sun layers of the sky, which are smooth gradients.
 */

#define FAB_FX_WAVE_TABLE_SIZE 1024

static float fab_fx_wave_table[FAB_FX_WAVE_TABLE_SIZE + 1];
static int fab_fx_wave_table_ready;

static const float FAB_FX_TWO_PI = 6.28318531f;

/* sin() of an angle in radians from a table with linear interpolation: the
   effects need a few million per frame and need no more than 1/1024 of a turn */
static float fab_fx_wave(float radians)
{
    float turns, position, fraction;
    int index;

    if(!fab_fx_wave_table_ready)
    {
        int i;

        for(i = 0; i <= FAB_FX_WAVE_TABLE_SIZE; i++)
        {
            fab_fx_wave_table[i] = sinf(FAB_FX_TWO_PI * (float)i / FAB_FX_WAVE_TABLE_SIZE);
        }
        fab_fx_wave_table_ready = 1;
    }
    turns = radians * (1.0f / FAB_FX_TWO_PI);
    turns -= floorf(turns);
    position = turns * FAB_FX_WAVE_TABLE_SIZE;
    index = (int)position;
    fraction = position - (float)index;
    return fab_fx_wave_table[index] + (fab_fx_wave_table[index + 1] - fab_fx_wave_table[index]) * fraction;
}

static int fab_fx_wrap(int value, int size)
{
    value %= size;
    return value < 0 ? value + size : value;
}

static int fab_fx_clamp_int(int value, int size)
{
    return value < 0 ? 0 : (value >= size ? size - 1 : value);
}

static float fab_fx_saturate(float value)
{
    return value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
}

static const unsigned char *fab_fx_texel(const fab_sc_image *image, int x, int y)
{
    return image->px + ((size_t)y * image->w + x) * 4;
}

/* a smooth sample (bilinear) of an image at normalised coordinates */
static void fab_fx_sample_smooth(const fab_sc_image *image, float u, float v, int repeat, float *rgba)
{
    float x = u * image->w - 0.5f, y = v * image->h - 0.5f;
    int x0 = (int)floorf(x), y0 = (int)floorf(y), channel;
    float fx = x - (float)x0, fy = y - (float)y0;
    int xs[2], ys[2];

    xs[0] = repeat ? fab_fx_wrap(x0, image->w) : fab_fx_clamp_int(x0, image->w);
    xs[1] = repeat ? fab_fx_wrap(x0 + 1, image->w) : fab_fx_clamp_int(x0 + 1, image->w);
    ys[0] = repeat ? fab_fx_wrap(y0, image->h) : fab_fx_clamp_int(y0, image->h);
    ys[1] = repeat ? fab_fx_wrap(y0 + 1, image->h) : fab_fx_clamp_int(y0 + 1, image->h);
    for(channel = 0; channel < 4; channel++)
    {
        float top = fab_fx_texel(image, xs[0], ys[0])[channel] * (1.0f - fx) + fab_fx_texel(image, xs[1], ys[0])[channel] * fx;
        float bottom = fab_fx_texel(image, xs[0], ys[1])[channel] * (1.0f - fx) + fab_fx_texel(image, xs[1], ys[1])[channel] * fx;

        rgba[channel] = (top * (1.0f - fy) + bottom * fy) * (1.0f / 255.0f);
    }
}

/* ---------------------------------------------------------------- sea */

static void fab_fx_draw_sea(s_screen *screen, int origin_x, int origin_y, const fab_sc_piece *piece, int left, int top, int right, int bottom)
{
    const fab_sc_image *tile = &fab_sc.img[piece->img], *flow = &fab_sc.img[piece->fxaux];
    const float seconds = fab_sc.time;
    const int slide = (int)floorf(piece->fp[0] * tile->w);
    int screen_x, screen_y;

    for(screen_y = top; screen_y < bottom; screen_y++)
    {
        unsigned char *out = (unsigned char *)screen->data + ((size_t)screen_y * screen->width + left) * 4;
        const int local_y = screen_y - origin_y;

        for(screen_x = left; screen_x < right; screen_x++, out += 4)
        {
            const int local_x = screen_x - origin_x;
            const unsigned char *bend = fab_fx_texel(flow, fab_fx_wrap(local_x, flow->w), fab_fx_wrap(local_y, flow->h));
            /* the wave travels with the screen x, so neighbouring pieces stay in step */
            const float phase = seconds * 1.7f + bend[1] * (FAB_FX_TWO_PI / 255.0f) + (float)screen_x * 0.021f;
            const float shift_x = (bend[0] * (1.0f / 127.5f) - 1.0f) * 3.0f * fab_fx_wave(phase);
            const float shift_y = (bend[2] * (1.0f / 127.5f) - 1.0f) * 1.5f * fab_fx_wave(phase * 0.8f + 1.3f);
            const unsigned char *texel = fab_fx_texel(tile, fab_fx_wrap(local_x + slide + (int)floorf(shift_x), tile->w),
                                                      fab_fx_wrap(local_y + (int)floorf(shift_y), tile->h));

            out[0] = texel[0];
            out[1] = texel[1];
            out[2] = texel[2];
        }
    }
}

/* ------------------------------------------------------------- debris */

/* How the flow texture classifies each sprite texel for the debris:
   FAB_FX_DRY      no sway can reach it: the plain sprite texel
   FAB_FX_SUBMERGED the whole neighbourhood is under water: nothing is drawn
   FAB_FX_WAVING   somewhere in between: the wave is evaluated */
enum { FAB_FX_WAVING = 0, FAB_FX_DRY = 1, FAB_FX_SUBMERGED = 2 };

/* the sway never moves a texel further than this many sprite pixels */
static int fab_fx_debris_reach(const fab_sc_piece *piece)
{
    const float amplitude = fabsf(piece->fp[0]) * 0.01f;
    const float pixels_per_unit = fabsf(piece->fp[10]);

    return pixels_per_unit > 0.0f ? (int)ceilf(amplitude / pixels_per_unit) + 1 : 1;
}

static void fab_fx_dry(fab_sc_piece *piece)
{
    const fab_sc_image *sprite = &fab_sc.img[piece->img], *flow = &fab_sc.img[piece->fxaux];
    const int reach = fab_fx_debris_reach(piece);
    int x, y, k;

    if(!sprite->px || !flow->px || flow->w != sprite->w || flow->h != sprite->h)
    {
        return;
    }
    piece->fxdry = malloc((size_t)sprite->w * sprite->h);
    if(!piece->fxdry)
    {
        return;
    }
    for(y = 0; y < sprite->h; y++)
    {
        for(x = 0; x < sprite->w; x++)
        {
            int all_dry = 1, all_submerged = 1;

            for(k = x - reach; k <= x + reach; k++)
            {
                const unsigned char *bend = fab_fx_texel(flow, fab_fx_clamp_int(k, flow->w), y);

                if(bend[0] || bend[1] || bend[2])
                {
                    all_dry = 0;
                }
                if(bend[0] != 255 || bend[1])
                {
                    all_submerged = 0;
                }
            }
            piece->fxdry[(size_t)y * sprite->w + x] = (unsigned char)(all_dry ? FAB_FX_DRY : (all_submerged ? FAB_FX_SUBMERGED : FAB_FX_WAVING));
        }
    }
}

/* premultiplied "one, one minus source alpha" blend of a sprite texel */
static void fab_fx_blend_premultiplied(unsigned char *out, const unsigned char *texel, float opacity)
{
    const unsigned alpha = (unsigned)(texel[3] * opacity + 0.5f);

    if(!alpha)
    {
        return;
    }
    out[0] = (unsigned char)((texel[0] * alpha + out[0] * (255 - alpha) + 127) / 255);
    out[1] = (unsigned char)((texel[1] * alpha + out[1] * (255 - alpha) + 127) / 255);
    out[2] = (unsigned char)((texel[2] * alpha + out[2] * (255 - alpha) + 127) / 255);
}

static void fab_fx_draw_debris(s_screen *screen, int origin_x, int origin_y, const fab_sc_piece *piece, int left, int top, int right, int bottom)
{
    const fab_sc_image *sprite = &fab_sc.img[piece->img], *flow = &fab_sc.img[piece->fxaux];
    const float seconds = fab_sc.time, amplitude = piece->fp[0] * 0.01f, frequency = piece->fp[1];
    const float units_per_pixel = piece->fp[10];
    const int same_size = flow->w == sprite->w && flow->h == sprite->h;
    const float opacity = piece->alpha;
    int screen_x, screen_y;

    for(screen_y = top; screen_y < bottom; screen_y++)
    {
        unsigned char *out = (unsigned char *)screen->data + ((size_t)screen_y * screen->width + left) * 4;
        const float centre_y = (float)(screen_y - origin_y) + 0.5f;

        for(screen_x = left; screen_x < right; screen_x++, out += 4)
        {
            const float centre_x = (float)(screen_x - origin_x) + 0.5f;
            const int image_x = (int)floorf(piece->fp[4] * centre_x + piece->fp[5] * centre_y + piece->fp[6]);
            const int image_y = (int)floorf(piece->fp[7] * centre_x + piece->fp[8] * centre_y + piece->fp[9]);
            int source_x = image_x;
            int kind = FAB_FX_WAVING;

            if(image_x < 0 || image_y < 0 || image_x >= sprite->w || image_y >= sprite->h)
            {
                continue;
            }
            if(piece->fxdry)
            {
                kind = piece->fxdry[(size_t)image_y * sprite->w + image_x];
            }
            if(kind == FAB_FX_SUBMERGED)
            {
                continue;
            }
            if(kind == FAB_FX_WAVING && same_size)
            {
                const unsigned char *bend = fab_fx_texel(flow, image_x, image_y);

                if(bend[0] == 255 && bend[1] == 0)
                {
                    continue;
                }
                if(bend[2] && units_per_pixel != 0.0f)
                {
                    const float phase = seconds * frequency + bend[2] * (FAB_FX_TWO_PI / 255.0f) + (float)image_y * 0.35f;
                    const float sway = amplitude * (bend[2] * (1.0f / 255.0f)) * fab_fx_wave(phase);

                    source_x = fab_fx_clamp_int(image_x + (int)floorf(sway / units_per_pixel + 0.5f), sprite->w);
                }
            }
            fab_fx_blend_premultiplied(out, fab_fx_texel(sprite, source_x, image_y), opacity);
        }
    }
}

/* ---------------------------------------------------------------- sky */

/* the sky is rendered into the piece's own buffer when the dawn changes
   (the cache key is kept in fp[15]) and copied to the screen every frame */
static void fab_fx_render_sky(fab_sc_piece *piece)
{
    const fab_sc_image *night = &fab_sc.img[piece->img], *moon = &fab_sc.img[piece->fxaux];
    const fab_sc_image *day = &fab_sc.img[(int)piece->fp[1]], *sun = &fab_sc.img[(int)piece->fp[2]];
    const float dawn = fab_fx_saturate(piece->fp[0]);
    const float blend = dawn * dawn * (3.0f - 2.0f * dawn);
    int x, y;

    for(y = 0; y < piece->h; y++)
    {
        const float v = ((float)y + 0.5f) / piece->h;

        for(x = 0; x < piece->w; x++)
        {
            const float u = ((float)x + 0.5f) / piece->w;
            const unsigned char *star = fab_fx_texel(night, fab_fx_wrap(x, night->w), fab_fx_wrap(y, night->h));
            const unsigned char *disc = fab_fx_texel(moon, fab_fx_clamp_int((int)(u * moon->w), moon->w), fab_fx_clamp_int((int)(v * moon->h), moon->h));
            float day_colour[4], sun_colour[4], colour[3];
            int channel;

            fab_fx_sample_smooth(day, u, v, 1, day_colour);
            fab_fx_sample_smooth(sun, u, v, 0, sun_colour);
            for(channel = 0; channel < 3; channel++)
            {
                const float moonlit = star[channel] + (disc[channel] - star[channel]) * (disc[3] * (1.0f / 255.0f));
                float lit = moonlit + (day_colour[channel] * 255.0f - moonlit) * blend;

                lit += (sun_colour[channel] * 255.0f - lit) * sun_colour[3] * blend;
                colour[channel] = lit;
            }
            piece->fxbuf[((size_t)y * piece->w + x) * 3 + 0] = (unsigned char)(fab_fx_saturate(colour[0] * (1.0f / 255.0f)) * 255.0f + 0.5f);
            piece->fxbuf[((size_t)y * piece->w + x) * 3 + 1] = (unsigned char)(fab_fx_saturate(colour[1] * (1.0f / 255.0f)) * 255.0f + 0.5f);
            piece->fxbuf[((size_t)y * piece->w + x) * 3 + 2] = (unsigned char)(fab_fx_saturate(colour[2] * (1.0f / 255.0f)) * 255.0f + 0.5f);
        }
    }
    piece->fp[15] = piece->fp[0];
}

static void fab_fx_draw_sky(s_screen *screen, int origin_x, int origin_y, fab_sc_piece *piece, int left, int top, int right, int bottom)
{
    const unsigned opacity = piece->alpha >= 1.0f ? 255 : (piece->alpha <= 0.0f ? 0 : (unsigned)(piece->alpha * 255.0f + 0.5f));
    int screen_x, screen_y;

    if(!piece->fxbuf)
    {
        piece->fxbuf = calloc((size_t)piece->w * piece->h, 3);
        if(!piece->fxbuf)
        {
            return;
        }
        piece->fp[15] = -1.0f;
    }
    if(piece->fp[15] != piece->fp[0])
    {
        fab_fx_render_sky(piece);
    }
    for(screen_y = top; screen_y < bottom; screen_y++)
    {
        unsigned char *out = (unsigned char *)screen->data + ((size_t)screen_y * screen->width + left) * 4;
        const unsigned char *sky = piece->fxbuf + ((size_t)(screen_y - origin_y) * piece->w + (left - origin_x)) * 3;

        for(screen_x = left; screen_x < right; screen_x++, out += 4, sky += 3)
        {
            out[0] = (unsigned char)((sky[0] * opacity + out[0] * (255 - opacity) + 127) / 255);
            out[1] = (unsigned char)((sky[1] * opacity + out[1] * (255 - opacity) + 127) / 255);
            out[2] = (unsigned char)((sky[2] * opacity + out[2] * (255 - opacity) + 127) / 255);
        }
    }
}

/* ----------------------------------------------------------- dispatch */

static void fab_fx_free(void)
{
    /* the effects keep their buffers in the pieces, which free them */
}

/* sprite queue callback: a piece drawn by one of the effects above */
static void fab_sc_fx(s_screen *screen, int x, int y, void *argument)
{
    fab_sc_piece *piece = (fab_sc_piece *)argument;
    int left, top, right, bottom;

    if(!screen || screen->pixelformat != PIXEL_32 || piece->img < 0 || piece->img >= fab_sc.nimg || !fab_sc.img[piece->img].px)
    {
        return;
    }
    left = x < 0 ? 0 : x;
    top = y < 0 ? 0 : y;
    right = x + piece->w > screen->width ? screen->width : x + piece->w;
    bottom = y + piece->h > screen->height ? screen->height : y + piece->h;
    if(left >= right || top >= bottom)
    {
        return;
    }
    if(piece->fx == 1)
    {
        fab_fx_draw_sea(screen, x, y, piece, left, top, right, bottom);
    }
    else if(piece->fx == 2)
    {
        fab_fx_draw_debris(screen, x, y, piece, left, top, right, bottom);
    }
    else if(piece->fx == 3)
    {
        fab_fx_draw_sky(screen, x, y, piece, left, top, right, bottom);
    }
}
