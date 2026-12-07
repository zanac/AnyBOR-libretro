/*
 * FAB - O(1) bookkeeping of the script heap (engine 8025_webm, -DFAB).
 *
 * Stock 8025 keeps every script allocation (array(), allocscript(), ...) in
 * the list "scriptheap" under a name ("openbor_array"), so free() finds it
 * by a linear scan of the list and removes it from the list's string-hash
 * bucket, where every array shares one name: both are O(number of live
 * allocations). A script-driven mod with a few thousand live arrays spent
 * most of its frame time in free() (100+ us per call).
 *
 * With FAB the arrays are kept unnamed (no string-hash bucket) and a pointer
 * hash table maps each allocation to its list node, so free() is O(1).
 * Behaviour is unchanged: same allocations, same order in the list, same
 * shutdown dump (unnamed array nodes print as "openbor_array").
 */
#ifndef FAB_HEAP_H
#define FAB_HEAP_H

#include <stdint.h>
#include <stdlib.h>

typedef struct
{
    void *key;              /* NULL: empty, (void *)1: deleted */
    Node *node;
} fab_heap_slot;

static fab_heap_slot *fab_heap_tab = NULL;
static size_t fab_heap_cap = 0, fab_heap_used = 0, fab_heap_fill = 0;

#define FAB_HEAP_DELETED ((void *)1)

static size_t fab_heap_hash(void *p)
{
    uint64_t x = (uint64_t)(uintptr_t)p;

    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    return (size_t)x;
}

static void fab_heap_put_raw(void *key, Node *node)
{
    size_t i = fab_heap_hash(key) & (fab_heap_cap - 1);

    while(fab_heap_tab[i].key && fab_heap_tab[i].key != FAB_HEAP_DELETED)
    {
        i = (i + 1) & (fab_heap_cap - 1);
    }
    if(!fab_heap_tab[i].key)
    {
        fab_heap_fill++;
    }
    fab_heap_tab[i].key = key;
    fab_heap_tab[i].node = node;
    fab_heap_used++;
}

static void fab_heap_grow(void)
{
    fab_heap_slot *old = fab_heap_tab;
    size_t n = fab_heap_cap, i;

    /* sized from the live entries (tombstones are dropped by the rehash) */
    fab_heap_cap = 4096;
    while(fab_heap_used * 4 >= fab_heap_cap)
    {
        fab_heap_cap *= 2;
    }
    fab_heap_tab = calloc(fab_heap_cap, sizeof(fab_heap_slot));
    fab_heap_used = fab_heap_fill = 0;
    for(i = 0; i < n; i++)
    {
        if(old[i].key && old[i].key != FAB_HEAP_DELETED)
        {
            fab_heap_put_raw(old[i].key, old[i].node);
        }
    }
    free(old);
}

/* Records allocation `key` stored in list node `node`. */
static void fab_heap_add(void *key, Node *node)
{
    if(!key || !node)
    {
        return;
    }
    if((fab_heap_fill + 1) * 2 >= fab_heap_cap)
    {
        fab_heap_grow();
    }
    fab_heap_put_raw(key, node);
}

static Node *fab_heap_find(void *key)
{
    size_t i;

    if(!fab_heap_cap || !key)
    {
        return NULL;
    }
    i = fab_heap_hash(key) & (fab_heap_cap - 1);
    while(fab_heap_tab[i].key)
    {
        if(fab_heap_tab[i].key == key)
        {
            return fab_heap_tab[i].node;
        }
        i = (i + 1) & (fab_heap_cap - 1);
    }
    return NULL;
}

static void fab_heap_del(void *key)
{
    size_t i;

    if(!fab_heap_cap || !key)
    {
        return;
    }
    i = fab_heap_hash(key) & (fab_heap_cap - 1);
    while(fab_heap_tab[i].key)
    {
        if(fab_heap_tab[i].key == key)
        {
            fab_heap_tab[i].key = FAB_HEAP_DELETED;
            fab_heap_tab[i].node = NULL;
            fab_heap_used--;
            return;
        }
        i = (i + 1) & (fab_heap_cap - 1);
    }
}

static void fab_heap_clear(void)
{
    free(fab_heap_tab);
    fab_heap_tab = NULL;
    fab_heap_cap = fab_heap_used = fab_heap_fill = 0;
}

#endif
