/* SPDX-License-Identifier: BSD-3-Clause
 * Copyright (c) 2026 retrodiv <retrodiv@proton.me> */
#ifndef ANYBOR_MASTER_REVISION_H
#define ANYBOR_MASTER_REVISION_H

#include <stdint.h>
#include "anybor_abi.h"

extern uint32_t obor_profile_build;
extern uint32_t obor_profile_features;

/* Selects the behavior of a master revision before `revision`. The controller
 * branch descends from master 8020 and carries none of the later master
 * changes. An unset profile runs the physical engine as built. */
static inline int obor_master_revision_below(uint32_t revision)
{
    return (obor_profile_features & OBOR_PROFILE_NCC_8023) != 0 ||
           (obor_profile_build != 0 && obor_profile_build < revision);
}

/* The controller-branch profile runs the code added by its profile patches. */
static inline int obor_profile_is_ncc(void)
{
    return (obor_profile_features & OBOR_PROFILE_NCC_8023) != 0;
}

/* The 8028-fab profile runs the file-cache change added for it: a blocked
 * reader is served first. The other 8028 profiles keep the original behavior. */
/* Credit Setting = Free Play: a credit is always available (8028-fab only) */
static inline int obor_credit_freeplay(void)
{
    return (obor_profile_features & OBOR_PROFILE_FAB_8028) &&
           (obor_profile_features & OBOR_PROFILE_CREDIT_FREEPLAY);
}

/* Credit Setting = On: arcade credits. Select is a coin, the game starts with
   none, a continue countdown runs at the last death (8028-fab only) */
static inline int obor_credit_arcade(void)
{
    return (obor_profile_features & OBOR_PROFILE_FAB_8028) &&
           (obor_profile_features & OBOR_PROFILE_CREDIT_ARCADE);
}

/* Coin Slot = Each side: one coin slot and credit counter per player instead
   of one shared pool (only meaningful with arcade credits) */
static inline int obor_coin_each(void)
{
    return obor_credit_arcade() && (obor_profile_features & OBOR_PROFILE_COIN_EACH);
}

static inline int obor_profile_is_fab(void)
{
    return (obor_profile_features & OBOR_PROFILE_FAB_8028) != 0;
}

#endif
