/*
 * fab/fab_credit.c - Arcade credits: coins, free play, continue countdown.
 * Part of fab.c: #included by it, not compiled on its own.
 *
 * The core option "Credit Setting" selects the mode (obor_credit_freeplay(),
 * obor_credit_arcade()). In arcade mode Select is no longer Esc: every press
 * inserts a coin (the credit of the pad's player with "Coin Slot = Each side",
 * a shared credit with "Both"), the game starts with no credits, and when the
 * last player dies a continue countdown runs. A coin restarts it, any other
 * button speeds it up, Start with a credit continues (the engine's own join).
 * When it reaches zero the engine's time-over path ends the game.
 */

extern int credits;
extern int noshare;
extern int level_completed;

#define FAB_CREDIT_MAX 99

/* the automatic continue screen (fab_continue_set) */
static int fab_continue_label_font = -1;
static int fab_continue_number_font = -1;
static int fab_continue_label_y = 0;
static int fab_continue_number_y = 0;
static int fab_continue_start_seconds = 0;
static char fab_continue_label_text[64];
/* the countdown itself */
static int fab_continue_running = 0;
static int fab_continue_ticks_left = 0;
static int fab_coin_inserted_this_frame = 0;     /* a coin was inserted since the last frame */
static int fab_select_was_held[MAX_PLAYERS];  /* Select was held at the last read */
static int fab_continue_script_owns_end = 0;       /* a script declared (fab_continue_manage) that it ends the game itself */
static int fab_continue_started_by_script = 0;      /* the countdown was started by a script (fab_continue_begin) */

static void fab_coin_insert(int p)
{
    if(obor_coin_each())
    {
        if(player[p].credits < FAB_CREDIT_MAX) player[p].credits++;
    }
    else if(credits < FAB_CREDIT_MAX)
    {
        credits++;
    }
    fab_coin_inserted_this_frame = 1;
    if(global_sample_list.one_up >= 0)
    {
        sound_play_sample(global_sample_list.one_up, 0, savedata.effectvol, savedata.effectvol, 100);
    }
}

/* Called by inputrefresh() right after the pads were read: free play keeps a
   credit available; in arcade mode Select becomes the coin button, in menus
   and in game. */
void fab_credit_read_pads(void)
{
    int p;

    if(obor_credit_freeplay())
    {
        for(p = 0; p < MAX_PLAYERS; p++)
        {
            if(player[p].credits < 1) player[p].credits = 1;
        }
        if(credits < 1) credits = 1;
        return;
    }
    if(!obor_credit_arcade()) return;

    noshare = obor_coin_each() ? 1 : 0;

    /* the engine decrements without checking in some start paths */
    if(credits < 0) credits = 0;
    for(p = 0; p < MAX_PLAYERS; p++)
    {
        if(player[p].credits < 0) player[p].credits = 0;
    }
    for(p = 0; p < MAX_PLAYERS; p++)
    {
        s_playercontrols *control = playercontrolpointers[p];

        /* the edge is found here: the pad layer derives its own "new" flags
           from the held ones, which are cleared below */
        int held = (control->keyflags & FLAG_ESC) != 0;

        /* the Esc button is the same key (port 0 Select) in every player control, so one press shows up
           as an edge in all of them: it is one coin, counted once */
        if(held && !fab_select_was_held[p] && p == 0) fab_coin_insert(p);
        fab_select_was_held[p] = held;
        control->newkeyflags &= ~FLAG_ESC;
        control->keyflags &= ~FLAG_ESC;
    }
}

static int fab_all_players_out(void)
{
    int p;

    for(p = 0; p < MAX_PLAYERS; p++)
    {
        if(player[p].ent || player[p].joining) return 0;
    }
    return 1;
}

/* 1 while a countdown (script or automatic) owns the end of the game; the
   engine's own time over then waits for it. */
int fab_continue_owns_game_end(void)
{
    return fab_continue_running || fab_continue_script_owns_end || fab_continue_start_seconds > 0;
}

/* One frame of the continue countdown, the same for both ways it can run:
   a coin sets it back to its start value, a press of any button skips what is
   left of the current second, then one frame of time passes. */
static void fab_continue_advance_clock(void)
{
    int p, ticks_per_second = global_config.counter_speed, into_second;

    if(fab_coin_inserted_this_frame)
    {
        fab_continue_ticks_left = fab_continue_start_seconds * ticks_per_second;
        fab_coin_inserted_this_frame = 0;
    }
    for(p = 0; p < MAX_PLAYERS; p++)
    {
        if(player[p].newkeys & FLAG_ANYBUTTON)
        {
            into_second = fab_continue_ticks_left % ticks_per_second;
            fab_continue_ticks_left -= into_second ? into_second : ticks_per_second;
            break;
        }
    }
    if(fab_continue_ticks_left > 0) fab_continue_ticks_left--;
    if(fab_continue_ticks_left < 0) fab_continue_ticks_left = 0;
}

/* Called by the engine every level frame, after update_scroller(). Two ways
   for the countdown to run:
   - started by a script (fab_continue_begin): only the clock runs here, the
     script draws the number and decides what zero means;
   - automatic (fab_continue_set): detects that every player is out, draws the
     label and the number itself and ends the game at zero. */
void fab_credit_frame_update(void)
{
    int p, seconds_ticks;

    if(!obor_credit_arcade() || !level) return;
    seconds_ticks = global_config.counter_speed;

    if(fab_continue_running && fab_continue_started_by_script)
    {
        /* started by a script: the script draws it and decides what the end
           means; here only the clock, the coins and the keys */
        fab_continue_advance_clock();
        return;
    }
    if(fab_continue_start_seconds <= 0) return;

    if(!fab_continue_running)
    {
        int someone_played = 0;

        for(p = 0; p < MAX_PLAYERS; p++)
        {
            if(player[p].hasplayed) someone_played = 1;
        }
        if(someone_played && fab_all_players_out() && !level_completed)
        {
            fab_continue_running = 1;
            fab_continue_ticks_left = fab_continue_start_seconds * seconds_ticks;
        }
        fab_coin_inserted_this_frame = 0;
        return;
    }

    if(!fab_all_players_out())
    {
        fab_continue_running = 0;          /* somebody continued */
        return;
    }

    fab_continue_advance_clock();

    if(fab_continue_ticks_left <= 0)
    {
        fab_continue_running = 0;
        timeleft = 0;
        time_over();
        return;
    }
    timeleft = fab_continue_ticks_left + 1;   /* the engine's own count must not end it first */

    {
        int shown = (fab_continue_ticks_left + seconds_ticks - 1) / seconds_ticks;

        font_printf(_strmidx(fab_continue_label_font, "%s", fab_continue_label_text), fab_continue_label_y,
                    fab_continue_label_font, 0, "%s", fab_continue_label_text);
        font_printf(_strmidx(fab_continue_number_font, "%d", shown), fab_continue_number_y,
                    fab_continue_number_font, 0, "%d", shown);
    }
}

/* fab_continue_set(label_font, number_font, label_y, number_y, "label", seconds):
   the continue screen of the arcade credits: the label and the countdown
   number (centred, drawn with the given fonts at the given y), and the
   seconds it counts from. All required; without it no countdown runs. */
HRESULT fab_continue_set(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG label_font = 0, number_font = 0, label_y = 0, number_y = 0, seconds = 0;
    const char *label;

    *pretvar = NULL;
    if(!fab_require_args("fab_continue_set", paramCount, 6)) return E_FAIL;
    fab_arg_long(varlist, 0, paramCount, &label_font);
    fab_arg_long(varlist, 1, paramCount, &number_font);
    fab_arg_long(varlist, 2, paramCount, &label_y);
    fab_arg_long(varlist, 3, paramCount, &number_y);
    label = fab_arg_str(varlist, 4, paramCount);
    fab_arg_long(varlist, 5, paramCount, &seconds);
    if(!label || seconds < 1) return E_FAIL;
    fab_continue_label_font = (int)label_font;
    fab_continue_number_font = (int)number_font;
    fab_continue_label_y = (int)label_y;
    fab_continue_number_y = (int)number_y;
    fab_continue_start_seconds = (int)seconds;
    strncpy(fab_continue_label_text, label, sizeof(fab_continue_label_text) - 1);
    fab_continue_label_text[sizeof(fab_continue_label_text) - 1] = 0;
    return S_OK;
}

/* fab_credit_mode(): 0 Credit Setting Off, 1 Free Play, 2 On (arcade) */
HRESULT fab_credit_mode(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    fab_ret_long(pretvar, obor_credit_arcade() ? 2 : (obor_credit_freeplay() ? 1 : 0));
    return S_OK;
}

/* fab_credits_get(player): the credits the player can use (the shared ones
   unless Coin Slot is Each side) */
HRESULT fab_credits_get(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG p = 0;

    fab_arg_long(varlist, 0, paramCount, &p);
    if(p < 0 || p >= MAX_PLAYERS) p = 0;
    fab_ret_long(pretvar, noshare ? player[p].credits : credits);
    return S_OK;
}

/* fab_continue_manage(on): a script that runs its own game over declares it,
   so the engine's time over (all players out, no credits) does not end the
   game before the countdown. Without it, or fab_continue_set, the stock end
   applies in arcade mode too. */
HRESULT fab_continue_manage(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG on = 0;

    *pretvar = NULL;
    if(!fab_require_args("fab_continue_manage", paramCount, 1)) return E_FAIL;
    fab_arg_long(varlist, 0, paramCount, &on);
    fab_continue_script_owns_end = on ? 1 : 0;
    return S_OK;
}

/* fab_continue_begin(seconds): start the continue countdown from a script
   (for games that handle their own game over). A coin restarts it from
   `seconds`, any button speeds it up. The script reads it with
   fab_continue_remaining(), draws it and ends it with fab_continue_end(). */
HRESULT fab_continue_begin(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG seconds = 0;

    *pretvar = NULL;
    if(!fab_require_args("fab_continue_begin", paramCount, 1)) return E_FAIL;
    fab_arg_long(varlist, 0, paramCount, &seconds);
    if(seconds < 1) return E_FAIL;
    fab_continue_start_seconds = (int)seconds;
    fab_continue_ticks_left = (int)seconds * global_config.counter_speed;
    fab_continue_running = 1;
    fab_continue_started_by_script = 1;
    fab_coin_inserted_this_frame = 0;
    return S_OK;
}

/* fab_continue_remaining(): the seconds the countdown shows (rounded up);
   0 when it ran out or is not running */
HRESULT fab_continue_remaining(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    int cs = global_config.counter_speed;

    fab_ret_long(pretvar, (fab_continue_running && fab_continue_started_by_script && cs > 0) ? (fab_continue_ticks_left + cs - 1) / cs : 0);
    return S_OK;
}

/* fab_continue_end(): stop the countdown started by fab_continue_begin */
HRESULT fab_continue_end(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    fab_continue_running = 0;
    fab_continue_started_by_script = 0;
    *pretvar = NULL;
    return S_OK;
}

/* fab_credit_spend(player): use one credit (the player's own with Coin Slot
   Each side, else the shared one); 1 if there was one, else 0 */
HRESULT fab_credit_spend(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG p = 0;
    int ok = 0;

    fab_arg_long(varlist, 0, paramCount, &p);
    if(p < 0 || p >= MAX_PLAYERS) p = 0;
    if(noshare)
    {
        if(player[p].credits > 0) { player[p].credits--; ok = 1; }
    }
    else if(credits > 0)
    {
        credits--;
        ok = 1;
    }
    fab_ret_long(pretvar, ok);
    return S_OK;
}
