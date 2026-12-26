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
  - the clips, one per `_<name>Tag` variable, taken from the anim collection that the layer's defaults name for `Semantics.Survivor.Male`. Every other anim graph of the body that names a collection gets its clips the same way;
  - the movement values; the speed axis of the locomotion blend spaces is the speed divided by 400;
  - the transition rules of its state machine (idle, walk and run, crouch).
- **Falls**: the main graph runs `ABSub_Survivor00_Fall`, whose state machine `Fall_SM` goes `Base`, `Walk2Fall`, `Fall` in the air, then `LandSoft`, or `FallToLand`, `LandHard`, `LandHardOut` when the survivor staggers, and back to `Base`.
  - The graphs see a fall (`InAir`) only when it reaches the survivor's `MinFallHeight` (50 cm): the survivor has fallen that far, or no walkable floor lies within the rest of that height. Stairs, bumps and drops of a few centimetres play no fall clip.
  - The stagger time is the survivor's curve `DropStaggerDuration` at the height between the highest point and the landing: none up to 125 cm, 0.5 s just above, 2 s from 500 cm. It counts down in `DropStaggerTimeLeft`.
  - Standing up (`LandHardOut`) starts when its clip fits into the rest of the stagger. Clip lengths and blend times come from the assets.
  - `LimitMoveSpeed` multiplies the walk, sprint and crouched speeds by the curve `DropStaggerMaxSpeed`, read as elapsed fraction of the stagger to fraction of the speed: no movement in the first quarter, then a rise to the full speed.
  - The game's native conditions are not readable; the transition rules, the use of `MinFallHeight` and the axes of `DropStaggerMaxSpeed` follow from the graph, the names and the values.
- **Cosmetics** (`FDbdPlaytestCosmetics`): the rows of the `CustomizationItemDB` and `OutfitDB` tables under `/S01` and in the `/DF_*` plugins. An item is a mesh that follows the pose of the survivor's mesh, material replacements, and accessory components. Hair and glasses are accessories: the head mesh itself is bald. An accessory's anim graph copies the pose of the mesh in its `_masterMesh` variable (`OwningCharacterSkeletalMesh` in Blueprints without the native accessory class).
- **Log**: category `LogDbdPlaytest`. `Log LogDbdPlaytest Verbose` adds, once per second, the speed, the layer's states, the mouse capture and the state of every accessory.

Accessories with physics nodes run their anim graph only with an engine that matches cooked node data by name (`MODKIT.md` of the engine fork, cooked Blueprint classes). With another engine they follow the body rigidly.

## Verification

2026-12-24, dev editor, DBD 10.3.2: idle, walk, run, turn, crouch and crouch walk reach their states and leave the reference pose; real mouse and key input turns, moves, sprints and crouches. All 213 items load and all their accessories match the body's bones. 3,170 cooked anim Blueprint classes load, 1,912 of them with node data matched by name.

2026-12-26, dev editor, DBD 10.3.2, in Play: drops of 5, 30 and 49 cm play no fall clip; 55 and 100 cm land soft (back to `Base` 0.3 to 0.5 s after the landing); 130, 300, 500 and 800 cm land hard (0.8, 1.2, 1.9, 1.9 s). Walking, sprinting and crouching off ledges, a second fall during the stagger, and outfit changes in the air and during the stagger return to `Base`. Stairs with 30 and 40 cm steps and a 27 degree slope play no fall clip. The hands stay at most 101 cm apart (123 cm in the reference pose).

## Limitations

In [limitations.md](limitations.md#survivor-play-test).
