# Map Generator

An editor tool of the `DBDModkitGame` plugin (module `DBDModkitGameEditor`, `Profiles\DBD\Plugin\DBDModkitGame\Source\DBDModkitGameEditor`) that builds a saved `.umap` from one of the game's map tilemaps: a tile Blueprint in every cell, the theme's lighting, the gameplay elements the tiles spawn, and the `Paradise` sublevel. The module loads only when the modkit is active, in the editor, outside commandlets.

## Using it

- Toolbar: the button `Map Generator` sits right of `Asset Loader` in the level editor toolbar and opens the window (one instance; an open window is brought to the front).
- Window: the left list shows every `PaperTileMap` under `/Game/ProceduralLevelGeneration/TiledMaps/Completed` as `Folder / Name`, with a search box. The right side has `Seed` (`Random` button), `Lighting quality` (`High/Ultra` or `Low/Medium`), a check box for the gameplay elements, `Output` (default `/Game/GeneratedMaps/<Name>`, follows the selection until edited) and `Generate and Open`. An existing output package asks for confirmation, unsaved changes of the current level ask to be saved, and errors show in a message dialog.
- Console: `DBD.MapGenerator.Open` opens the window. `DBD.MapGenerator.Generate <TileMapObjectPath> <Seed> <OutputPackage> [Low] [NoElements]` generates without dialogs and overwrites an existing package; for example `DBD.MapGenerator.Generate /Game/ProceduralLevelGeneration/TiledMaps/Completed/02-Junkyard/Jnk_Garage.Jnk_Garage 1 /Game/GeneratedMaps/Jnk_Garage`.
- Output: a new blank map is built, saved to the output package (`<Project>\Content\GeneratedMaps\<Name>.umap` by default) and stays open. The same tilemap and seed give the same map (the summary line's `hash` covers the ordered tile list).
- Log: category `LogDbdMapGenerator`. One summary line per run:
  `Map Generator: <TileMap> seed=<n> theme=<Name> cells=<n> placed=<tiles> covered=<cells> unresolved=<cells> overMax=<n> relaxed=<b>/<c>/<d> unmappedFlip=<n> unknownPath=<n> elements=<n> elementTypes=<n> skippedSpawners=<n> depthOnlyHidden=<n> lighting=<class> backdrop=<ok|failed> hash=<8 hex> saved=<package>`.
  One `Warning` line per unresolved cell, one `element <Type> target=<n> spawners=<n> spawned=<n> assumed=<0|1> short=<n>` line per element kind, and `Log LogDbdMapGenerator Verbose` adds one line per placed tile.

## Data it reads

All game data comes from the mounted containers through the asset registry and reflection on the Suzie generated classes; the plugin has no C++ types of the game.

- Tilemap (`UPaperTileMap`): the layers `Base`, `Numbers`, `Types`, `Paths` by name. A cell value is the Paper2D packed index (bits 31/30/29 flip horizontal/vertical/diagonal, the low 29 bits the tile index). The tile index k of a layer is the value k+1 of the matching enum: `Base` gives `ETileType`, `Numbers` the tile number, `Types` gives `EDensity`, `Paths` gives the path shape (indices 0 to 4: Straight, DeadEnd, Corner, Crossroads, TJunction; higher indices are counted as `unknownPath` and give no constraint). A cell without a `Base` entry is outside the map.
- Theme: the DataTable `LevelGen_ThemePropertiesDB` (base and DLC copies under `/Game/Data`). The row whose `MapPath` equals the tilemap folder gives `Name` and `TilePath`; the tile folders are that `TilePath` and `00-Common`.
- Tile catalogue: the Blueprint classes `BP_TL_*` (not `Backup`/`_OLD`) under `/Game/Blueprints/Tiles/<TilePath>`, children of `/Script/DeadByDaylight.Tile`. Cooked packages hold only the generated class, so the registry is searched for both `UBlueprint` and `UBlueprintGeneratedClass`. The class default object supplies `Type`, `Density`, `Path`, `Number`, `Dimension` and `MaximumCount`. Classes whose default object has `Replacement` or `IsOutOfWorldTile` set (event tiles such as the Vastfall landmarks and the Halloween void tiles) are left out; the `theme` log line reports how many.
- Lighting: the DataTable `LevelGen_LightDataDB`; the row named like the theme gives `LightingDetailsHighUltra.LightBlueprint` or `LightingDetailsLowMedium.LightBlueprint`, spawned at the origin.
- `Paradise`: `/Game/Maps/Paradise` is the game's post-game (end-of-match scoreboard) scene. The game's `ProceduralLevel` streams it as an always-loaded sublevel, and the generator adds it the same way. Its actors lie in the negative x/y quadrant about 10000 units below the map plane; it does not surround the map.
- Spawners: tile components of the classes `ActorSpawner` (`Type`, `ActivatedSceneElement`, `DeactivatedSceneElement`, `ActivatedByDefault`, `SpawnPriorityTier`) and `TileSpawnPoint` (`TileSpawnPointType`).
- Counts and spacing: `ProceduralMaps` (row named like the tilemap: `HookMin/MaxCount`, `BookShelvesMin/MaxCount`, `LivingWorldObjectsMin/MaxCount`, `HookMinDistance`, `BookShelvesMinDistance`), `ProceduralGenerationData` (`ElementsPopulation`, `ManagedElementsPopulation` with `MinDistance`), and the `LevelGenerator` defaults (`MinProximityBetweenGenerators`, `...Chests`, `...Hatches`, in tiles).

## Tile selection

- Cells are processed row by row. A multi-cell tile (`Dimension` larger than 1x1) is valid only when its block, in either orientation, lies in the map, is uncovered, and every cell of it has the same `Base` and `Number`.
- A Blocker tile with `Number` 0 and a `MaximumCount` (the escape tiles of several themes) matches every cell number; every other tile needs an equal number. Candidates come from the first relaxation stage that has a usable tile: (1) Type, Number, Density and Path equal; (2) without Density; (3) without Path; (4) Type and Number only. Type `Any` matches every tile type; Density constrains only when the cell and the tile both have one, Path whenever the cell has one. In a stage, tiles at their `MaximumCount` are removed; when a stage has only exhausted tiles the next stage is tried, and when every stage is exhausted the first stage's tiles are reused (`overMax`).
- Of the remaining candidates only those with the largest footprint that fits are kept, so a 2x2 block takes a 2x2 tile when one fits. The pick is uniform with `FRandomStream(Seed)`; the game's tile weights are not used.
- Cells without a tile in any stage are `unresolved` and stay empty.

## Placement

- One cell is 1600 units (`ProceduralGenerationData.ProceduralTileWidth`). The grid is centred on the world origin: cell (x, y) is at ((x + 0.5 - W/2) * 1600, (y + 0.5 - H/2) * 1600, 0), a multi-cell tile at the centre of its block. Tilemap X maps to world X and tilemap Y to world Y.
- Yaw of a cell with a path shape comes from the flip bits of its `Paths` cell: none 0, horizontal+diagonal 90, horizontal+vertical 180, vertical+diagonal 270; other combinations give 0 (`unmappedFlip`). With this mapping the fence arms of the border tiles of `Jnk_Garage` all end at a neighbouring fence tile. A cell without a path shape gets a random multiple of 90; a swapped multi-cell block adds 90.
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
