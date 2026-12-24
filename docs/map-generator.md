# Map Generator

An editor tool of the `DBDModkitGame` plugin (module `DBDModkitGameEditor`, `Profiles\DBD\Plugin\DBDModkitGame\Source\DBDModkitGameEditor`) that builds a saved `.umap` from one of the game's map tilemaps: a tile Blueprint in every cell, the theme's lighting, the gameplay elements the tiles spawn, and the `Paradise` sublevel. The module loads only when the modkit is active, in the editor, outside commandlets.

## Using it

- Toolbar: the button `Map Generator` sits right of `Asset Loader` in the level editor toolbar and opens the window (one instance; an open window is brought to the front).
- Window: the left list shows every `PaperTileMap` in a package path containing `/ProceduralLevelGeneration/TiledMaps/` (the game and its plugins) as `Folder / Name`, with a search box. `Folder` is the realm folder under `Completed`, or the plugin's mount root for a plugin tilemap. The right side has `Seed` (`Random` button), `Lighting quality` (`High/Ultra` or `Low/Medium`), check boxes for the gameplay elements and the survivor play test ([survivor-playtest.md](survivor-playtest.md), on by default), `Output` (default `/Game/GeneratedMaps/<Name>`, follows the selection until edited) and `Generate and Open`. An existing output package asks for confirmation, unsaved changes of the current level ask to be saved, and errors show in a message dialog.
- Console: `DBD.MapGenerator.Open` opens the window. `DBD.MapGenerator.Generate <TileMapObjectPath> <Seed> <OutputPackage> [Low] [NoElements] [NoPlaytest]` generates without dialogs and overwrites an existing package; for example `DBD.MapGenerator.Generate /Game/ProceduralLevelGeneration/TiledMaps/Completed/02-Junkyard/Jnk_Garage.Jnk_Garage 1 /Game/GeneratedMaps/Jnk_Garage`.
- Output: a new blank map is built, saved to the output package (`<Project>\Content\GeneratedMaps\<Name>.umap` by default) and stays open. The same tilemap and seed give the same map (the summary line's `hash` covers the ordered list of class, anchor and yaw).
- Log: category `LogDbdMapGenerator`. One summary line per run, preceded by `theme` (tile classes, escape tiles, left-out classes, the Blocker and Any type values) and `escapeDoors=<n> assumed=<0|1>`:
  `Map Generator: <TileMap> seed=<n> theme=<Name> cells=<n> placed=<tiles> covered=<cells> unresolved=<cells> exact=<cells> relaxed=<b>/<c>/<d> escapes=<n> unmappedFlip=<n> elements=<n> elementTypes=<n> skippedSpawners=<n> depthOnlyHidden=<n> playtest=<0|1> survivorStarts=<n> lighting=<light class and/or ambiance asset, or none> backdrop=<ok|failed> hash=<8 hex> saved=<package>`.
  One `Warning` line per unresolved cell, one `element <Type> target=<n> spawners=<n> spawned=<n> assumed=<0|1> short=<n>` line per element kind, and `Log LogDbdMapGenerator Verbose` adds one line per placed tile.

## Data it reads

All game data comes from the mounted containers through the asset registry and reflection on the Suzie generated classes; the plugin has no C++ types of the game.

- Tilemap (`UPaperTileMap`): the layers `Base`, `Numbers`, `Types`, `Paths` by name. A cell value is the Paper2D packed index (bits 31/30/29 flip horizontal/vertical/diagonal, the low 29 bits the tile index). The tile index k of a layer is the value k+1 of the matching enum: `Base` gives `ETileType`, `Numbers` the tile number, `Types` gives `EDensity`, `Paths` gives `EPathType` (Straight, DeadEnd, Corner, Crossroads, TJunction, OrientationOnly, Unspecified, OrientedCrossroads). A cell without a `Base` entry is outside the map.
- Tables: `LevelGen_ThemePropertiesDB`, `LevelGen_LightDataDB` and `ProceduralMaps` are searched in every mounted root: the base game's copy under `/Game/Data` first, then the DLC and plugin copies by package path. Each log line that reads a row names the row and its table.
- Theme: the row of `LevelGen_ThemePropertiesDB` whose `MapPath` equals the tilemap's key gives `Name` and `TilePath`. The key is the folder under `TiledMaps/Completed` for a base-game tilemap, and the plugin's mount root with slashes (`/Realm_26Liminal/`) for a tilemap directly in the plugin's own `TiledMaps` folder. A relative `TilePath` gives the tile folders `<TilePath>` and `00-Common` under `/Game/Blueprints/Tiles`. A `TilePath` that starts with `/` is a plugin mount root and gives the single tile folder `<TilePath>Blueprints/Tiles`.
- Tile catalogue: the Blueprint classes `BP_TL_*` (not `Backup`/`_OLD`) in the theme's tile folders, children of `/Script/DeadByDaylight.Tile`. Cooked packages hold only the generated class, so the registry is searched for both `UBlueprint` and `UBlueprintGeneratedClass`. The class default object supplies `Type`, `Density`, `Path`, `Number`, `Dimension` and `MaximumCount`. Classes whose default object has `IsOutOfWorldTile` set are left out; replacement tiles stay in the catalogue. Escape tiles are the classes that derive from `EscapeTile` (the native class or its Blueprint copy). The `theme` log line reports the escape and left-out counts.
- Lighting: the row of `LevelGen_LightDataDB` named like the theme gives `LightingDetailsHighUltra` or `LightingDetailsLowMedium`, each with a `LightBlueprint` (an actor class, spawned at the origin) and a `LightAmbiance` (an `AmbianceManagerDataAsset`). For an ambiance asset the generator spawns the `GMAmbianceManagerActor` and, for each component property of the asset (post process, directional light, sky light, height fog, sky dome, adaptive shadow map source, cull distance volume, volumetric cloud, sky atmosphere), copies the component's values onto the actor's component property of the same class. A theme can have either or both.
- `Paradise`: `/Game/Maps/Paradise` is the game's post-game (end-of-match scoreboard) scene. The game's `ProceduralLevel` streams it as an always-loaded sublevel, and the generator adds it the same way. Its actors lie in the negative x/y quadrant about 10000 units below the map plane; it does not surround the map.
- Spawners: tile components of the classes `ActorSpawner` (`Type`, `ActivatedSceneElement`, `DeactivatedSceneElement`, `ActivatedByDefault`, `SpawnPriorityTier`) and `TileSpawnPoint` (`TileSpawnPointType`).
- Counts and spacing: `ProceduralMaps` (row named like the tilemap, from any root: `HookMin/MaxCount`, `BookShelvesMin/MaxCount`, `LivingWorldObjectsMin/MaxCount`, `HookMinDistance`, `BookShelvesMinDistance`), `ProceduralGenerationData` (`ElementsPopulation`, `ManagedElementsPopulation` with `MinDistance`), and the `LevelGenerator` defaults (`MinProximityBetweenGenerators`, `...Chests`, `...Hatches`, in tiles).

## Tile selection

- A cell's values: `Type` is the `Base` value (`ETileType`), `Number` the `Numbers` value, `RawDensity` the `Types` value (`EDensity`, 0 when the cell has none), `Path` the `Paths` shape, and `Flags` the flip bits of the `Base` tile, replaced by the flip bits of the `Paths` tile when the cell has a shape. Flags are horizontal 4, vertical 2, diagonal 1.
- Cells are processed row by row. A cell covered by a placement, or without a `Base` entry, is skipped.
- Candidates of a cell, in catalogue order (sorted by asset path, ordinal). A tile is a candidate only when its Weight is finite and positive and its Type is equal to the cell's Type, or the cell's Type is `Any`. Its Path must equal the cell's Path (both None included), and a cell Number other than 0 must equal the tile's Number. Density matches when either side is Unspecified or both are equal; Empty is a value of its own.
- A regular tile is a candidate in the cell's flags. It is also a candidate in the quarter-turn flags 3 when the cell has no path, no flags and the tile is not square. The footprint is the tile's size, swapped when the diagonal flag is set. It fits when it lies in the map, every covered cell is unoccupied, and every covered cell has the anchor's Type, Path, Number and Flags and a density the tile matches.
- An escape tile with a Path and a Number other than 0 is a candidate in each of the flags 0, 6, 3 and 5 whose door faces out (see Escape doors) when it fits.
- The candidates are grouped by a priority key, and the smallest key wins, in this order: the larger footprint; a regular tile before an escape tile; a regular tile before a replacement tile; a tile below its `MaximumCount` before one at it; a tile not closer (Chebyshev) than its `MinimumSpacing` to a previous placement of the same tile before one that is.
- The winning group is sorted by asset path (ordinal). One draw of the tile stream, scaled to the group's total weight, picks the tile: the first candidate whose weight exceeds the remaining value wins, and the last candidate wins when none does.
- When a cell has no candidate, the relaxation stages of the legacy filter are tried in order: without Density, without Path, then Type and Number only. The first stage with a candidate supplies the candidates, which are picked in the same way and counted as `relaxed`. A cell without candidates in every stage is `unresolved` and stays empty.
- The tile phase draws from `MakeProceduralStream(Seed, 4)`: the seed advanced 800 times. This follows the stream offsets of the DBD layout code in CUE4Parse (`ProceduralMaps`). The gameplay elements and the basement draw from the seed's own stream after the tile phase.

## Escape doors

- The door count is the `EscapeDoorCount` modifier of `/Game/Data/GameTypeModifierDefaults`. A map without an entry for it has 0 doors; a value that cannot be read gives 2 doors and `assumed=1`.
- Replacement pass: while doors are missing, the first regular placement (in placement order) of an escape-capable type is replaced by a multi-cell escape tile of the same Type, Path and Number, with the same footprint, that can spawn there, chosen by weight from the tile stream.
- Placement pass: the remaining doors go on Blocker cells at the border, where the open side faces out, chosen by weight from a second stream of the same index. A door replaces the 1x1 regular placement at its cell.
- Blocker cells are the candidates of the door pass only when their open side faces out (flags 0, 6, 3 or 5); other Blocker cells are not.

## Placement

- One cell is 1600 units (`ProceduralGenerationData.ProceduralTileWidth`). The grid is centred on the world origin: cell (x, y) is at ((x + 0.5 - W/2) * 1600, (y + 0.5 - H/2) * 1600, 0), a multi-cell tile at the centre of its block. Tilemap X maps to world X and tilemap Y to world Y.
- Yaw comes from the placement's flags: 0 gives 0, 5 gives 90, 6 gives 180, 3 gives 270. Other flags give 0 and count `unmappedFlip`.
- Tile actors are labelled `<TileName>_<x>_<y>` in the folder `Tiles`.
- Primitive components of the spawned actors that have `bRenderInMainPass` off (navigation helper meshes, shadow planes, aura outline meshes) get `bRenderInDepthPass` off as well: depth alone would hide the surface they overlap. Custom depth stays as it is. The summary line counts them as `depthOnlyHidden`.

## Gameplay elements

Elements are spawned at the world transform of the tile components and labelled `<Type>_<n>` in the folder `Elements/<Type>`. `NoElements` (or the window check box) skips them.

- Per spawner `Type`, the target count is a range from the first source that has one: the `ProceduralMaps` row (hooks, pallets, living world objects; `-1` means none), `ManagedElementsPopulation`, the `ElementsPopulation` entry with an unspecified spawn point type, else an assumed count (below), else every spawner that is active by default. Spawners are shuffled by the seed stream and ordered by descending `SpawnPriorityTier`; the element is chosen by `Weight`.
- The game type `Bookshelves` is the pallet (`BP_Pallet`), `MeatLocker_Small` is the hook.
- Spacing: a spawner closer (2D) than the type's minimum distance to an element already chosen of that type is skipped; a shortfall is reported as `short=<n>`. Distances come from the map row, `ManagedElementsPopulation`, and for chests, hatches and generators from the `LevelGenerator` defaults.
- Generators: tile spawn points of type `InteractableObject`, class `GeneratorStandard`.
- Chests: `Searchable` spawners (`BP_Chest`). Hatch: `Hatch` spawners (`BP_Hatch01`). Exit gates: spawners whose element is an escape Blueprint under `Interactable/Escape`; the two farthest apart are used. They exist only on escape tiles the tilemap placed.
- Basement: one `MeatLocker_Big` spawner of the placed tiles, chosen by the seed stream, spawns its element; `Basement_Attachments` spawners use the activated element on the basement's tile and the deactivated element elsewhere.
- Assumed counts (the data has none; logged `assumed=1`): generators 7, chests 3, hatch 1, exit gates 2.
- `ElementsPopulation` entries with a Blueprint and a spawn point type other than unspecified, survivor or killer spawn a Blueprint at that many matching spawn points. Survivor and killer spawn points spawn nothing.
