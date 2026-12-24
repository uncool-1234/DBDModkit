# Survivor play test

A generated map can be played in the editor: Play spawns a survivor (Dwight, `BP_CamperMale01`) at a survivor spawn point, with the game's locomotion animations, hair, accessories and outfits. Movement, camera and animation input are the editor plugin's own code; the game's native code has no implementation in the editor.

Code: `Profiles\DBD\Plugin\DBDModkitGame\Source\DBDModkitGameEditor\Private\Playtest`.

## Use

Generate a map with the Map Generator ([map-generator.md](map-generator.md)); the option `Survivor play test` is on by default (console argument `NoPlaytest` turns it off). Open the map and press Play.

| Input | Action |
|---|---|
| Mouse | look; the viewport captures the mouse when Play starts |
| W A S D | move relative to the camera |
| Shift | sprint while held (400 cm/s; walk 226, crouched 113 with or without Shift) |
| C | crouch on and off |
| 1, 2, 3 | next head, torso, legs |
| 4, 5 | previous, next outfit |

Console commands during Play: `PlaytestOutfit <id>`, `PlaytestItem <id>`, and `PlaytestCosmetics`, which logs every outfit and item id. The ids are the row names of the game's tables.

`Playtest.DumpObject <object path> <out file>` (any time) exports every property of an object; for a class also its default object and sparse class data (baked state machines, property bindings), for a data table its rows.

## How it works

- **Map**: the generator places a `PlayerStart` (label `PlayerStart_Survivor`, folder `Playtest`) at a survivor `TileSpawnPoint` chosen with the map seed, and sets the level's `DefaultGameMode` to `ADbdPlaytestGameMode`, which spawns the survivor with `ADbdPlaytestPlayerController`.
- **Animation** (`FDbdPlaytestAnimation`): the body pose comes from the linked anim layer `Survivor_Locomotion_Layer`. The main anim graph's own implementation of that layer outputs the reference pose (a T-pose), so `ABSub_Survivor00_Locomotion_Regular` is linked. The layer's native parent class `LocomotionSurvivorSubAnimInstance` has variables that the game's native code fills:
  - the clips, one per `_<name>Tag` variable, taken from the anim collection that the layer's defaults name for `Semantics.Survivor.Male`;
  - the movement values; the speed axis of the locomotion blend spaces is the speed divided by 400;
  - the transition rules of its state machine (idle, walk and run, crouch).
- **Cosmetics** (`FDbdPlaytestCosmetics`): the rows of the `CustomizationItemDB` and `OutfitDB` tables under `/S01` and in the `/DF_*` plugins. An item is a mesh that follows the pose of the survivor's mesh, material replacements, and accessory components. Hair and glasses are accessories: the head mesh itself is bald. An accessory's anim graph copies the pose of the mesh in its `_masterMesh` variable (`OwningCharacterSkeletalMesh` in Blueprints without the native accessory class).
- **Log**: category `LogDbdPlaytest`. `Log LogDbdPlaytest Verbose` adds, once per second, the speed, the layer's states, the mouse capture and the state of every accessory.

Accessories with physics nodes run their anim graph only with an engine that matches cooked node data by name (`MODKIT.md` of the engine fork, cooked Blueprint classes). With another engine they follow the body rigidly.

## Verification

2026-12-24, dev editor, DBD 10.3.2: idle, walk, run, turn, crouch and crouch walk reach their states and leave the reference pose; real mouse and key input turns, moves, sprints and crouches. All 213 items load and all their accessories match the body's bones. 3,170 cooked anim Blueprint classes load, 1,912 of them with node data matched by name.

## Limitations

In [limitations.md](limitations.md#survivor-play-test).
