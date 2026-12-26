# Survivor play test

A generated map can be played in the editor: Play spawns a survivor (Dwight, `BP_CamperMale01`) at a survivor spawn point, with the game's locomotion animations, hair, accessories and outfits, and can vault windows. Movement, camera, animation input and interactions are the editor plugin's own code; the game's native code has no implementation in the editor.

Code: `Profiles\DBD\Plugin\DBDModkitGame\Source\DBDModkitGameEditor\Private\Playtest`.

## Use

Generate a map with the Map Generator ([map-generator.md](map-generator.md)); the option `Survivor play test` is on by default (console argument `NoPlaytest` turns it off). Open the map and press Play.

| Input | Action |
|---|---|
| Mouse | look; the viewport captures the mouse when Play starts |
| W A S D | move relative to the camera |
| Shift | sprint while held (400 cm/s; walk 226, crouched 113 with or without Shift) |
| Ctrl (left or right) | crouch while held; releasing it always stands up, also after C |
| C | crouch on and off |
| Space | the interaction the prompt at the bottom shows: vault a window |
| 1, 2, 3 | next head, torso, legs |
| 4, 5 | previous, next outfit |

How a window is vaulted depends on the movement when Space is pressed: sprinting straight at it from at least 80 cm away is the fast vault, sprinting otherwise the medium one, anything else the slow one. A crouched survivor stands up first. Nothing is held during a vault, and other input is ignored until it ends.

A key pressed together with Ctrl does not reach the editor's shortcuts while the game has the focus, both in the level viewport and in a play window of its own.

Console commands during Play: `PlaytestOutfit <id>`, `PlaytestItem <id>`, `PlaytestCosmetics`, which logs every outfit and item id, and `PlaytestInteract`, which does what Space does. The ids are the row names of the game's tables.

`Playtest.DumpObject <object path> <out file>` (any time) exports every property of an object; for a class also its default object and sparse class data (baked state machines, property bindings), for a data table its rows.

## How it works

- **Map**: the generator places a `PlayerStart` (label `PlayerStart_Survivor`, folder `Playtest`) at a survivor `TileSpawnPoint` chosen with the map seed, and sets the level's `DefaultGameMode` to `ADbdPlaytestGameMode`, which spawns the survivor with `ADbdPlaytestPlayerController`.
- **Animation** (`FDbdPlaytestAnimation`): the body pose comes from the linked anim layer `Survivor_Locomotion_Layer`. The main anim graph's own implementation of that layer outputs the reference pose (a T-pose), so `ABSub_Survivor00_Locomotion_Regular` is linked. The layer's native parent class `LocomotionSurvivorSubAnimInstance` has variables that the game's native code fills:
  - the clips, one per `_<name>Tag` variable, taken from the anim collection that the layer's defaults name for `Semantics.Survivor.Male`;
  - the movement values; the speed axis of the locomotion blend spaces is the speed divided by 400;
  - the transition rules of its state machine (idle, walk and run, crouch).
- **Cosmetics** (`FDbdPlaytestCosmetics`): the rows of the `CustomizationItemDB` and `OutfitDB` tables under `/S01` and in the `/DF_*` plugins. An item is a mesh that follows the pose of the survivor's mesh, material replacements, and accessory components. Hair and glasses are accessories: the head mesh itself is bald. An accessory's anim graph copies the pose of the mesh in its `_masterMesh` variable (`OwningCharacterSkeletalMesh` in Blueprints without the native accessory class).
- **Interactions** (`FDbdPlaytestInteraction`): windows and pallets carry `InteractionDefinition` components; the ones with `SurvivorCanInteract` are used, and their native class tells what they do.
  - Range: the survivor's capsule `InteractionDetector` overlaps the zone box of a definition. The zone is the definition's attach parent, or the one the Blueprint passes to `AttachToZone`; that native function does nothing in the editor, so the pairs are read from the Blueprint's script.
  - Conditions: feet within `_allowedHeightDelta` (60 cm) of the definition, on the ground, a free line to the starting place, and a place behind the window where the survivor's capsule is free. The speed and distance limits of the fast vault are the definition's (`_runVaultVelocityProjectionThreshold`, `minDistanceWithVaultable`).
  - Montage: `UpdateMontage` of the definition names a row of the survivor's table `CamperAnimationMappings`; `InteractionTime` sets its play rate.
  - Movement: the survivor moves to the definition's place and turns to it (`SnapTime`; for the fast vault the time its distance takes at run speed), then follows the montage's root motion with its collision off. From `_enableGravityOnInteractionPercentCompleted` on, collision and gravity return at the first free place, and the movement component plays the rest of the root motion. If something closes that place during the vault, the survivor goes to the nearest free one or back to the start.
- **Log**: category `LogDbdPlaytest`; every interaction logs its kind, montage and times at its start, and the distance at its end. `Log LogDbdPlaytest Verbose` adds, once per second, the speed, the layer's states, the mouse capture, the state of every accessory, and the interactions in range with the reason against each; it also logs every change of the prompt.

Accessories with physics nodes run their anim graph only with an engine that matches cooked node data by name (`MODKIT.md` of the engine fork, cooked Blueprint classes). With another engine they follow the body rigidly.

## Verification

2026-12-24, dev editor, DBD 10.3.2: idle, walk, run, turn, crouch and crouch walk reach their states and leave the reference pose; real mouse and key input turns, moves, sprints and crouches. All 213 items load and all their accessories match the body's bones. 3,170 cooked anim Blueprint classes load, 1,912 of them with node data matched by name.

## Limitations

In [limitations.md](limitations.md#survivor-play-test).
