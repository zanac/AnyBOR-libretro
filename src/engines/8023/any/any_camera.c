/*
 * any/any_camera.c - Camera override.
 * Part of any.c: #included by it, not compiled on its own.
 */

/* ================================================================= camera */

static int any_cam_on = 0;
static float any_cam_x = 0, any_cam_y = 0;

//any_camera(on, x, y)
HRESULT any_camera(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG on = 0;
    DOUBLE x = 0, y = 0;

    any_arg_long(varlist, 0, paramCount, &on);
    any_arg_double(varlist, 1, paramCount, &x);
    any_arg_double(varlist, 2, paramCount, &y);
    any_cam_on = on ? 1 : 0;
    any_cam_x = x;
    any_cam_y = y;
    *pretvar = NULL;
    return S_OK;
}

/* Called by the engine right after update_scroller(). */
void any_camera_apply(void)
{
    if(!any_cam_on || !level)
    {
        return;
    }
    advancex = any_cam_x;
    advancey = any_cam_y;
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
