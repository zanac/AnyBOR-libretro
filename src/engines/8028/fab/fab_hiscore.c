/*
 * fab/fab_hiscore.c - Access to the high score table from scripts.
 * Part of fab.c: #included by it, not compiled on its own.
 *
 *   fab_hiscore_rank(score)       0..9: the place the score would take in the
 *                                 table (the rule of the Hall of Fame screen:
 *                                 strictly above the entry), -1: not in the table
 *   fab_hiscore_score(i)          score of the entry i (0 is the best), clamped to 2^31-1
 *   fab_hiscore_name(i)           name of the entry i
 *   fab_hiscore_default(i, score, name)
 *                                 gives the entry i a starting value, like the default table of an
 *                                 arcade game, but only while that entry and all the ones below it
 *                                 are still empty and the entry above it is higher (so the table
 *                                 stays sorted and a saved table is never overwritten); 1 if set
 *   fab_hiscore_set_name(p, name) name the Hall of Fame saves for player p
 *                                 instead of the name of the character ("" removes it).
 *                                 The name of the player (used by "nosame" and by
 *                                 the select screen) is not touched.
 *   fab_slot_text(p, hide)        hide != 0: the engine does not draw the join text of the
 *                                 slot p (Credit n / Press Start / GAME OVER) while the player
 *                                 has no entity, so a script can draw its own; 0 gives it back
 */

/* ============================================================ high scores */

HRESULT fab_hiscore_rank(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG score = 0;
    int i, rank = -1;

    fab_arg_long(varlist, 0, paramCount, &score);
    for(i = 0; i < 10; i++)
    {
        if((uint64_t)(score < 0 ? 0 : score) > savescore.highsc[i])
        {
            rank = i;
            break;
        }
    }
    fab_ret_long(pretvar, rank);
    return S_OK;
}

HRESULT fab_hiscore_score(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG i = 0;
    uint64_t s;

    fab_arg_long(varlist, 0, paramCount, &i);
    if(i < 0 || i > 9) i = 0;
    s = savescore.highsc[i];
    fab_ret_long(pretvar, s > 0x7fffffffULL ? 0x7fffffff : (LONG)s);
    return S_OK;
}

HRESULT fab_hiscore_name(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG i = 0;

    fab_arg_long(varlist, 0, paramCount, &i);
    if(i < 0 || i > 9) i = 0;
    ScriptVariant_ChangeType(*pretvar, VT_STR);
    (*pretvar)->strVal = StrCache_CreateNewFrom(savescore.hscoren[i]);
    return S_OK;
}

HRESULT fab_hiscore_default(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG i = 0, score = 0;
    const char *name;
    int j, ok = 1;

    if(!fab_require_args("fab_hiscore_default", paramCount, 3)) return E_FAIL;
    fab_arg_long(varlist, 0, paramCount, &i);
    fab_arg_long(varlist, 1, paramCount, &score);
    name = fab_arg_str(varlist, 2, paramCount);
    if(i < 0 || i > 9 || score <= 0 || !name) return E_FAIL;
    for(j = i; j < 10; j++)
    {
        if(savescore.highsc[j] > 0) ok = 0;
    }
    if(i > 0 && savescore.highsc[i - 1] < (uint64_t)score) ok = 0;
    if(ok)
    {
        savescore.highsc[i] = (uint64_t)score;
        strncpy(savescore.hscoren[i], name, sizeof(savescore.hscoren[i]) - 1);
        savescore.hscoren[i][sizeof(savescore.hscoren[i]) - 1] = 0;
    }
    fab_ret_long(pretvar, ok);
    return S_OK;
}

HRESULT fab_hiscore_set_name(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG p = 0;
    const char *name;

    if(!fab_require_args("fab_hiscore_set_name", paramCount, 2)) return E_FAIL;
    fab_arg_long(varlist, 0, paramCount, &p);
    name = fab_arg_str(varlist, 1, paramCount);
    if(p < 0 || p >= MAX_PLAYERS || !name) return E_FAIL;
    strncpy(fab_hsname[p], name, MAX_NAME_LEN - 1);
    fab_hsname[p][MAX_NAME_LEN - 1] = 0;
    fab_ret_long(pretvar, 1);
    return S_OK;
}

HRESULT fab_slot_text(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    LONG p = 0, hide = 0;

    fab_arg_long(varlist, 0, paramCount, &p);
    fab_arg_long(varlist, 1, paramCount, &hide);
    if(p >= 0 && p < MAX_PLAYERS) fab_slot_hide[p] = hide ? 1 : 0;
    fab_ret_long(pretvar, 0);
    return S_OK;
}
