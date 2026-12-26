# Survivor play test

A generated map can be played in the editor: Play spawns a survivor (Dwight, `BP_CamperMale01`) at a survivor spawn point, with the game's locomotion animations, hair, accessories and outfits, and can vault windows, pull down pallets and vault them. Movement, camera, animation input and interactions are the editor plugin's own code; the game's native code has no implementation in the editor.

Code: `Profiles\DBD\Plugin\DBDModkitGame\Source\DBDModkitGameEditor\Private\Playtest`.

## Use

Generate a map with the Map Generator ([map-generator.md](map-generator.md)); the option `Survivor play test` is on by default (console argument `NoPlaytest` turns it off). Open the map and press Play.

| Input | Action |
|---|---|
| Mouse | look; the mouse is captured when Play starts and again on return from another window. Shift+F1 frees it, a click into the game captures it |
| W A S D | move relative to the camera |
| Shift | sprint while held (400 cm/s; walk 226, crouched 113 with or without Shift) |
| Ctrl (left or right) | crouch while held; releasing it always stands up, also after C |
| C | crouch on and off |
| Space | the interaction the prompt at the bottom shows: vault a window, pull down a pallet, vault a fallen pallet |
| 1, 2, 3 | next head, torso, legs |
| 4, 5 | previous, next outfit |

How a window is vaulted depends on the movement when Space is pressed: sprinting straight at it from at least 80 cm away is the fast vault, sprinting otherwise the medium one, anything else the slow one. A fallen pallet has a fast vault (sprinting) and a slow one.

A pallet is pulled down while running through below it, which throws it behind the survivor, or standing beside it. It always falls to the same side. The next Play session starts with all pallets up again; nothing of it is saved in the map.

A crouched survivor stands up first. Nothing is held during an interaction, and other input is ignored until it ends. None starts in the air or while the survivor staggers after a fall.

A key pressed together with Ctrl does not reach the editor's shortcuts while the game has the focus, both in the level viewport and in a play window of its own.

Mouse sensitivity: `PlaytestSensitivity <factor>` in the console during Play (1 is the default, 2 turns twice as fast). It is saved for the project (`[DbdPlaytest]` `MouseSensitivity` in `EditorPerProjectUserSettings.ini`).

Other console commands during Play: `PlaytestOutfit <id>`, `PlaytestItem <id>`, `PlaytestCosmetics`, which logs every outfit and item id, and `PlaytestInteract`, which does what Space does. The ids are the row names of the game's tables.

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
- **Interactions** (`FDbdPlaytestInteraction`): windows and pallets carry `InteractionDefinition` components; the ones with `SurvivorCanInteract` are used, and their native class tells what they do.
  - Range: the survivor's capsule `InteractionDetector` overlaps the zone box of a definition. The zone is the definition's attach parent, or the one the Blueprint passes to `AttachToZone`; that native function does nothing in the editor, so the pairs are read from the Blueprint's script.
  - Conditions: feet within `_allowedHeightDelta` (60 cm) of the definition, on the ground and not staggering after a fall, a free line to the starting place, and for a vault a place behind the obstacle where the survivor's capsule is free. Where the root motion ends too close to something, the survivor is moved up to 5 cm further or onto the line straight through the obstacle: the root motion of the fast pallet vault ends 1 cm inside the fallen pallet's collider, and that of the slow window vault 14 cm to the side. The speed and distance limits of the fast vault are the definition's (`_runVaultVelocityProjectionThreshold`, `minDistanceWithVaultable`).
  - Choice: the nearest side of an obstacle first, and on it the fastest vault, or the running pull down before the standing one. The running one needs a movement away from the pallet or through below it (`_maxDotproductThresholdForPulldownAccross`).
  - Montage: `UpdateMontage` of the definition names a row of the survivor's table `CamperAnimationMappings`; `InteractionTime` sets its play rate.
  - Movement: the survivor moves to the definition's place and turns to it (`SnapTime`; for the fast vault the time its distance takes at run speed), then follows the montage's root motion with its collision off. From `_enableGravityOnInteractionPercentCompleted` on, collision and gravity return at the first free place, and the movement component plays the rest of the root motion. If something closes that place during the vault, the survivor goes to the nearest free one or back to the start. A pull down crosses nothing: collision is back when its montage starts, and input returns after `InteractionTime`.
  - Pallet: the pull down sets the pallet's `_state` to `Falling` and `_isPulledDown` of its mesh's anim instance, which plays the fall. After `_fallDuration` (0.3 s) the Blueprint event `BP_OnFallen` switches the colliders and the state becomes `Fallen`.
- **Log**: category `LogDbdPlaytest`; every interaction logs its kind, montage and times at its start, and the distance at its end. `Log LogDbdPlaytest Verbose` adds, once per second, the speed, the layer's states, the mouse capture, the state of every accessory, and the interactions in range with the reason against each; it also logs every change of the prompt.

Accessories with physics nodes run their anim graph only with an engine that matches cooked node data by name (`MODKIT.md` of the engine fork, cooked Blueprint classes). With another engine they follow the body rigidly.

## Verification

2026-12-24, dev editor, DBD 10.3.2: idle, walk, run, turn, crouch and crouch walk reach their states and leave the reference pose; real mouse and key input turns, moves, sprints and crouches. All 213 items load and all their accessories match the body's bones. 3,170 cooked anim Blueprint classes load, 1,912 of them with node data matched by name.

2026-12-26, dev editor, DBD 10.3.2, in Play: drops of 5, 30 and 49 cm play no fall clip; 55 and 100 cm land soft (back to `Base` 0.3 to 0.5 s after the landing); 130, 300, 500 and 800 cm land hard (0.8, 1.2, 1.9, 1.9 s). Walking, sprinting and crouching off ledges, a second fall during the stagger, and outfit changes in the air and during the stagger return to `Base`. Stairs with 30 and 40 cm steps and a 27 degree slope play no fall clip. The hands stay at most 101 cm apart (123 cm in the reference pose).

Same day, interactions on `Jnk_GasStation02`, `Ion_level_01` and `Hos_Treatment` (seed 1, 44 windows, 51 pallets), every window and pallet from both sides: 246 window vaults (82 of each kind) and 204 pallet vaults (102 of each kind) end walking on the other side, and all 51 pallets fall, 17 of them pulled down while running. The 6 window sides that cannot be used are the low sides of `WindowStandard_Jump_Steep` and of windows with a floor 260 to 310 cm lower. Vaults from the high sides end in a fall with its landing.

## Limitations

In [limitations.md](limitations.md#survivor-play-test).
