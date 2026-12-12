/*
 * FAB - native script extensions of the AnyBOR 8028-fab profile
 * ============================================================
 *
 * Small helpers in C for script-driven mods that run as an arcade game on
 * top of the System Type "Arcade Machine". Registered only in the 8028-fab
 * profile; every function name starts with "fab_" so no existing mod is
 * affected. This file is #included at the end of openborscript.c (it uses
 * the script variant internals); fab_register_functions() is called by the
 * function registration of the script library.
 *
 *   fab_credit_mode()             0 System Type Default, 1 Arcade Machine with
 *                                 Free Play, 2 Arcade Machine with coins
 *   fab_hiscore_*, fab_slot_text  see fab_hiscore.c
 */

#include "fab/fab_helpers.c"
#include "fab/fab_hiscore.c"

/* 0: the game as its build runs it, 1: arcade machine with free play (always a
   credit), 2: arcade machine, coins give the credits. */
HRESULT fab_credit_mode(ScriptVariant **varlist, ScriptVariant **pretvar, int paramCount)
{
    (void)varlist;
    (void)paramCount;
    fab_ret_long(pretvar, !obor_system_type ? 0 : (obor_credits_option < 0 ? 1 : 2));
    return S_OK;
}

void fab_register_functions(List *list)
{
    List_InsertAfter(list, (void *)fab_credit_mode, "fab_credit_mode");
    List_InsertAfter(list, (void *)fab_hiscore_rank, "fab_hiscore_rank");
    List_InsertAfter(list, (void *)fab_hiscore_score, "fab_hiscore_score");
    List_InsertAfter(list, (void *)fab_hiscore_name, "fab_hiscore_name");
    List_InsertAfter(list, (void *)fab_hiscore_default, "fab_hiscore_default");
    List_InsertAfter(list, (void *)fab_hiscore_set_name, "fab_hiscore_set_name");
    List_InsertAfter(list, (void *)fab_slot_text, "fab_slot_text");
}
