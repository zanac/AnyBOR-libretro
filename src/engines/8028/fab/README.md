# 8028-fab script extensions

Native functions for script-driven mods that run as an arcade game with the
System Type "Arcade Machine". They exist only in the 8028-fab profile and all
start with `fab_`, so no other profile or mod is affected.

| Function | Result |
| --- | --- |
| `fab_credit_mode()` | `0` System Type Default, `1` Arcade Machine with Free Play, `2` Arcade Machine with coins |
| `fab_hiscore_rank(score)` | the place (0-9) the score would take in the high score table, `-1` if it does not enter it |
| `fab_hiscore_score(i)` | score of the entry `i` (0 is the best) |
| `fab_hiscore_name(i)` | name of the entry `i` |
| `fab_hiscore_default(i, score, name)` | starting value of the entry `i`, only while it and the entries below it are empty (a saved table is never overwritten); `1` if set |
| `fab_hiscore_set_name(p, name)` | name the Hall of Fame saves for player `p` instead of the name of the character (`""` removes it) |
| `fab_slot_text(p, hide)` | `hide` non-zero: the engine does not draw the join text of the slot `p` (Credit / Press Start / GAME OVER) while it has no player, so a script can draw its own |

The coins, the credits, the continue and the return to the title are the ones of
the Arcade Machine mode; a script only reads and draws them.
