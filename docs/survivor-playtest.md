# Survivor play test (archived prototype)

Branch `archive/survivor-playtest` of the modkit repository (2 commits on top of `ef0ebcf`, not merged into `main`) holds a prototype that lets a survivor (Dwight, `BP_CamperMale01`) run around a Map Generator level in Play-In-Editor. `main` does not contain it.

## What the branch adds

- Map Generator: option `bPlaytest` (window check box "Survivor play test", console argument `NoPlaytest`). It places a `PlayerStart` (label `PlayerStart_Survivor`, folder `Playtest`) at a survivor `TileSpawnPoint` chosen with the map seed, and sets the level's `DefaultGameMode` to `ADbdPlaytestGameMode`. The summary line gains `playtest=` and `survivorStarts=`.
- `ADbdPlaytestGameMode` (editor module of `DBDModkitGame`, folder `Private\Playtest`): spawns `/Game/Characters/Campers/Blueprints/BP_CamperMale01` with `ADbdPlaytestPlayerController`.
- `ADbdPlaytestPlayerController`:
  - WASD movement relative to the control yaw; C toggles crouch.
  - Mouse look, added in `UpdateRotation`.
  - The spring arm follows the control rotation.
  - Attaches `SKM_DF_Head00`, `SKM_DF_Torso01` and `SKM_DF_Leg01` as leader-pose followers of the character mesh `SKM_DF_DSkeleton`, a skeleton without visible geometry.
  - Writes the anim instance variables that the game's native code sets (`MaxSpeed`, `isCrouched`, `InAir`, `Idle`, `_owningSurvivor`, `_owningPlayer`, `_walkAnimSpeed`) by reflection every tick.

## State on the branch

- Works: PIE starts on a generated map without errors, the survivor spawns and is possessed, and WASD movement (226 walk, 113 crouch) works. The third-person camera works and Dwight is visible.
- Does not work:
  - The body stays in T-pose. Only the face animation (eye blinks, breathing) plays, so the locomotion state machine of `AB_Survivor_M01` does not take the fed variables or needs others.
  - The mouse is not captured by the viewport, so it cannot turn indefinitely.
- Missing: sprint, the game's camera logic, interactions.
- The head and leg meshes are a guess; only the torso is confirmed as Dwight's.

Editor runs, scripts and screenshots of the prototype are in `SUBAGENTS\NimbleInquest` (research) and `SUBAGENTS\NimbleTrajectory` (implementation).
