/*
 * any/any_register.c - Registration of the script functions.
 * Part of any.c: #included by it, not compiled on its own.
 */

/* ============================================================ registration */

void any_register_functions(List *list)
{
    List_InsertAfter(list, (void *)any_profile, "any_profile");
    List_InsertAfter(list, (void *)any_profile_dump, "any_profile_dump");
    List_InsertAfter(list, (void *)any_nav_load, "any_nav_load");
    List_InsertAfter(list, (void *)any_nav_free, "any_nav_free");
    List_InsertAfter(list, (void *)any_nav_sample, "any_nav_sample");
    List_InsertAfter(list, (void *)any_nav_floor, "any_nav_floor");
    List_InsertAfter(list, (void *)any_nav_raycast, "any_nav_raycast");
    List_InsertAfter(list, (void *)any_nav_patch, "any_nav_patch");
    List_InsertAfter(list, (void *)any_nav_path, "any_nav_path");
    List_InsertAfter(list, (void *)any_camera, "any_camera");
    List_InsertAfter(list, (void *)any_postfx_load, "any_postfx_load");
    List_InsertAfter(list, (void *)any_postfx, "any_postfx");
    List_InsertAfter(list, (void *)any_postfx_bloom, "any_postfx_bloom");
    List_InsertAfter(list, (void *)any_postfx_flare, "any_postfx_flare");
    List_InsertAfter(list, (void *)any_rumble, "any_rumble");
    List_InsertAfter(list, (void *)any_quit, "any_quit");
    List_InsertAfter(list, (void *)any_postfx_zsplit, "any_postfx_zsplit");
    List_InsertAfter(list, (void *)any_postfx_bullet, "any_postfx_bullet");
    List_InsertAfter(list, (void *)any_postfx_lofi, "any_postfx_lofi");
    List_InsertAfter(list, (void *)any_postfx_screenquad, "any_postfx_screenquad");
    List_InsertAfter(list, (void *)any_postfx_grayscale, "any_postfx_grayscale");
    List_InsertAfter(list, (void *)any_scroll_load, "any_scroll_load");
    List_InsertAfter(list, (void *)any_scroll_active, "any_scroll_active");
    List_InsertAfter(list, (void *)any_scroll_show, "any_scroll_show");
    List_InsertAfter(list, (void *)any_scroll_frame, "any_scroll_frame");
    List_InsertAfter(list, (void *)any_scroll_offset, "any_scroll_offset");
    List_InsertAfter(list, (void *)any_scroll_anim, "any_scroll_anim");
    List_InsertAfter(list, (void *)any_scroll_alpha, "any_scroll_alpha");
    List_InsertAfter(list, (void *)any_scroll_uv, "any_scroll_uv");
    List_InsertAfter(list, (void *)any_scroll_fx, "any_scroll_fx");
    List_InsertAfter(list, (void *)any_postfx_post, "any_postfx_post");
    List_InsertAfter(list, (void *)any_postfx_vignette, "any_postfx_vignette");
}
