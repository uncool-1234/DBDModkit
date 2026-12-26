# Map Generator: parity with the game, possible improvements (not implemented)

**Status: nothing under "Possible improvements" is implemented.** How the generator works is in [map-generator.md](map-generator.md), its gaps are in [limitations.md](limitations.md#map-generator). This page says how closely generated maps match real matches, how that is measured, and what could bring them closer.

## Measured parity

Maps generated in the editor from the seed and player count of a real DBD 10.3.2 match, compared with a dump of that match. A placed actor counts when the match has the same class within 5 units; yaw also agrees within 1 degree for all of them.

| Placed by the generator | `Hos_Treatment` | `Ion_level_01` | `Frm_Silo` |
|---|---|---|---|
| Tiles | 25 of 25 | 43 of 43 | 50 of 50 |
| Quadrant pieces | 15 of 15 | none on this map | none on this map |
| Generators | 7 of 7 | 5 of 5 | 5 of 5 |
| Hooks, with the theme's or killer's model | 10 of 10 | 11 of 11 | 8 of 8 |
| Totems, hatch, chests | 8 of 8 | 8 of 8 | 8 of 8 |
| Pallets (`Bookshelves`) | 15 of 15 | 19 of 19 | 16 of 16 |
| Content (`Generic`) | 235 of 235 | 156 of 156 | 222 of 222 |
| Edge objects | 14 of 14 | 168 of 168 | 26 of 26 |

For edge objects the match also has no actor that the generator leaves out.
Ten more tilemaps are generated in the editor with seed 12345 and five players: `Qtm_Level_01`, `Qtm_Level_02`, `Qui_Level_01`, `Qat_Lab`, `Wal_Level_01`, `LM_Liminal`, `Frm_Barn`, `Frm_Cornfield`, `Frm_Farmhouse` and `Frm_Slaughterhouse`. On these and the three match maps no cell is unresolved, no spawn fails and `template check` reports `moved=0`. The ten maps are not compared with a match; their objects are those of the same layout code run offline, except where the offline class data differs from the loaded classes (see [Offline checks](#offline-checks)). The other 52 tilemaps are checked offline only.

## Possible improvements

In the order of expected use.

1. **Passes that follow CUE4Parse.** Tile variations and the walls of the generator rules are not checked against the game's code. CUE4Parse `158f7469` (2026-12-23) has the same DBD layout code as the version these passes come from.
2. **Event tilemaps.** `Frm_Cornfield_Cake` gets no exits and no basement because its cells have no numbers; `Jnk_Scrapyard_Cake` gets no basement and, with some seeds, place holders. The game's rule for them is not known.
3. **Offerings, perks and killer items** that add or move chests, hooks, hatches or the basement. Needs the game's code and one match per offering.
4. **Theme spawners** are visited in the game's object table order, which is not known. Needs a dump of a map that has them.
5. **Generator class.** The rule (`ObjectSpawnModifier` of the spawn point) comes from the matches, 17 of 17; the place in the game's code is not found.
6. **Coverage.** Rules no compared match exercises (the fallback, adding pallets or hooks below the minimum, chest weights below 1, border spawners listed under several sides or on by default) are read from the code only.
7. **Border sides of turned tiles.** The game's code looks at the neighbour in the direction of the map, whatever the yaw of the tile; the generator turns the direction with the tile. No compared match has a turned tile with border sides. Of all tilemaps only `Ind_Mine` differs: on the tile at cell 4,5 the end post of the fence stands on the other side.

Dumps that would help most: an outdoor map with four survivors that has not been compared (edge objects and a blind test), a second indoor map such as `Qat_Lab` or `Fin_Hideout`, a map of `Eng_Street`, a second match on `Frm_Silo` or another map with corn, and a match with a known offering. A dump always comes from a client: matches run on dedicated servers.

## Test method

### Reference: dumps of real matches

An AssetGen mod (MapDump) writes the state of a running match to text files after the level is built: map, theme, player count, every tile with its cell, yaw and seed, spawners, every actor with class and transform, lights, and in its full mode the raw memory of the level builder. The dumps are game data and stay out of the repository.

The seed is not shown by the game. `find_seed.py` gets it from the tile seeds: they are consecutive states of random stream 5, which starts 1000 steps after the match seed. The builder's memory holds the 62 streams and confirms it; the number of draws of each stream shows which passes used it.

### Rules: the game's code, then the data

1. Find the pass in a memory dump of the game by its strings and class data, and read its code.
2. Write it as a Python prototype that computes the layout from the seed alone.
3. Compare the prototype with the dumps: the chosen spawners, their order, and the number of draws of each stream.
4. Port it to C++ and require the same result as the prototype on all tilemaps and several seeds.

A rule is called proven only when the code and the matches agree. Wrong seeds serve as a control: on `Frm_Silo` they give 2 to 10 of the 38 listed objects, the right seed gives 38.

### Blind tests

A rule that was fitted to a match says little about other maps. For a new dump, the prediction is written to a file with its hash first, and the dump is compared after that. Once a dump has been used as evidence, results on it are no longer blind.

| Match | Blind result |
|---|---|
| `Frm_Silo`, tiles | 50 of 50 positions, 22 of 50 classes; event tiles were in the catalogue |
| `Frm_Silo`, objects | 38 of 38 |
| `Hos_Treatment`, tiles | 25 of 25 |
| `Hos_Treatment`, quadrant pieces | 15 of 15, one with a wrong yaw |
| `Hos_Treatment`, pieces and content | 218 of 231 predicted actors, 75 door actors not predicted |
| `Hos_Treatment`, edge objects | 6 of 67 |

The present rules for content, quadrant yaw and edge objects were completed with the dumps, so they have no blind result yet. For edge objects the matches cannot tell apart complex and simple collision, whether child actors of the own tile block, and whether the response to pawns counts; these parts are read from the code only. That child actors of an actor placed by the tile's spawners do not block is inferred from two hay stacks of `Frm_Silo`, which touch the corn of a corn row of their own tile, and differs from the client code, by which they would block. Other rules fit the three matches as well. The server places the objects and its collision cannot be read from a client dump, so only the placements of more matches on corn maps can narrow it down.

### Offline checks

They need neither the editor nor a build of the project:

- the generator's layout code compiled on its own, run on class data exported with CUE4Parse and compared with the prototype and the dumps;
- all tilemaps with many seeds, looking for unresolved cells, place holders, missing exits or basement;
- the passes with CUE4Parse's rules switched on against CUE4Parse's own output;
- a compile and link check of the editor module.

They do not cover the reading of loaded Blueprints or the spawning.

The exported class data has traps of its own:

- Class names are not unique across themes (`BP_TL_St_MainBuilding` exists for three). Data looked up by the short name mixes them, so an offline `Qtm_Level_01` lacks three edge objects that parts of other themes' main buildings block.
- The saved collision responses of a component count only with the profile `Custom`; otherwise the engine takes those of the profile. A static mesh component without a saved `bUseDefaultCollision` has the profile of its mesh, even when a profile name is saved; only with a saved `false` does its own count.
- The hook, pallet and crow counts of a map can come from its row in the map table. Without the row, an offline `Qat_Lab` has 19 crows instead of 25.

### Checks in the editor

1. Build the plugin in a separate project (its own `Config`, `ModkitData` and DDC, junction to the plugin under test) with `-NoEngineChanges`, so the shared engine and the dev project stay untouched.
2. Run the editor with a Python script that calls `DBD.MapGenerator.Generate <tilemap> <seed> <output> Players=<n>` for each match and writes the actors of the level to a file. The script writes a marker file last, and the launcher stops the process it started.
3. Read the summary line: `unresolved`, `placeHolders`, `elementsFailed` and `movedComponents` should be 0.
4. Compare the actors with the dump by class, position and yaw, in both directions: what the match lacks, and what the generator lacks.
5. Generate the other tilemaps and compare the summary lines and tile hashes with the run before the change.
6. Open the saved maps one after the other and take screenshots. Load maps from the script body, one map per run: `load_level` ticks Slate while it loads, so a Slate tick callback that calls it is entered again and starts the same load once more, which can end in a stack overflow.

Actors the game makes for a running match (players, HUD, cosmetic helpers, window blockers) are only in the dump. `BP_LoudNoiseLevelObject` child actors are only in the generated map; why is not known.

## Tools

Local, not in the repository:

| What | Where |
|---|---|
| Dump mod, `find_seed.py`, `compare_maps.py`, dumps | `MapDump` mod folder |
| Test project, `gen.py`, `run.ps1`, `cmp_editor.py`, `shot2.py`, logs and actor lists | `SUBAGENTS\DiligentConcordat\editor` |
| Tile prototype, seed scan of all maps, findings | `SUBAGENTS\DiligentConcordat\gamecheck` |
| Object rules, code addresses | `SUBAGENTS\PatientConcordance` |
| Quadrant pieces, content: prototype, blind predictions | `SUBAGENTS\LucidConcomitance` |
| Edge objects: code addresses, prototype of the collision test, export of the collision, comparison with the C++ code | `SUBAGENTS\RigorousTestimony` |
