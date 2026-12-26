# Map Generator

An editor tool of the `DBDModkitGame` plugin (module `DBDModkitGameEditor`, `Profiles\DBD\Plugin\DBDModkitGame\Source\DBDModkitGameEditor`) that builds a saved `.umap` from one of the game's map tilemaps: a tile Blueprint in every cell, the pieces between tiles, the content and gameplay elements the tiles spawn, the theme's lighting, and the `Paradise` sublevel. The module loads only when the modkit is active, in the editor, outside commandlets.

How closely generated maps match real matches, how that is tested and what could be improved: [map-generator-parity.md](map-generator-parity.md).

## Using it

- Toolbar: the button `Map Generator` sits right of `Asset Loader` in the level editor toolbar and opens the window (one instance; an open window is brought to the front).
- Window: the left list shows every `PaperTileMap` in a package path containing `/ProceduralLevelGeneration/TiledMaps/` (the game and its plugins) as `Folder / Name`, with a search box. `Folder` is the realm folder under `Completed`, or the plugin's mount root for a plugin tilemap. The right side has `Seed` (`Random` button), `Players (survivors + killer)` (1 to 5, default 5), `Lighting quality` (`High/Ultra` or `Low/Medium`), check boxes for the gameplay elements and the survivor play test ([survivor-playtest.md](survivor-playtest.md), on by default), `Output` (default `/Game/GeneratedMaps/<Name>`, follows the selection until edited) and `Generate and Open`. An existing output package asks for confirmation, unsaved changes of the current level ask to be saved, and errors show in a message dialog.
- Console: `DBD.MapGenerator.Open` opens the window. `DBD.MapGenerator.Generate <TileMapObjectPath> <Seed> <OutputPackage> [Low] [NoElements] [NoPlaytest] [Players=<n>]` generates without dialogs and overwrites an existing package; for example `DBD.MapGenerator.Generate /Game/ProceduralLevelGeneration/TiledMaps/Completed/02-Junkyard/Jnk_Garage.Jnk_Garage 1 /Game/GeneratedMaps/Jnk_Garage`.
- Output: a new blank map is built, saved to the output package (`<Project>\Content\GeneratedMaps\<Name>.umap` by default) and stays open. The same tilemap and seed give the same map (the summary line's `hash` covers the ordered list of class, anchor and yaw).
- Log: category `LogDbdMapGenerator`. One summary line per run, preceded by `theme` (tile classes, escape tiles, left-out classes, the Blocker and Any type values) and `escapeDoors=<n> assumed=<0|1>`:
  `Map Generator: <TileMap> seed=<n> theme=<Name> cells=<n> placed=<tiles> covered=<cells> unresolved=<cells> placeHolders=<n> escapes=<n> basement=<0|1> unmappedFlip=<n> elements=<n> elementsFailed=<n> exitGates=<n> movedComponents=<n> missingClasses=<n> depthOnlyHidden=<n> platformHidden=<n> playtest=<0|1> survivorStarts=<n> lighting=<light class and/or ambiance asset, or none> backdrop=<ok|failed> hash=<8 hex> saved=<package>`.
  One `Warning` line per unresolved cell, one `element <Pass> target=<n> spawners=<n> spawned=<n> short=<n>` line per layout pass, one `<Modifier>=<n> default=<0|1>` line per count read from the game type modifiers, and one line per element class that did not load. `template check components=<n> moved=<n>` compares the components of the spawned tiles with the class templates the layout was computed from; `moved` counts the ones that are absent or elsewhere and is 0 when the layout applies to the map. `Log LogDbdMapGenerator Verbose` adds one line per placed tile, element and moved component.

## Data it reads

All game data comes from the mounted containers through the asset registry and reflection on the Suzie generated classes; the plugin has no C++ types of the game.

- Tilemap (`UPaperTileMap`): the layers `Base`, `Numbers`, `Types`, `Paths`, `Tags` by name, and the optional sixth layer by position. A cell value is the Paper2D packed index (bits 31/30/29 flip horizontal/vertical/diagonal, the low 29 bits the tile index). The tile index k of a layer is the value k+1 of the matching enum: `Base` gives `ETileType`, `Numbers` the tile number, `Types` gives `EDensity`, `Paths` gives `EPathType` (Straight, DeadEnd, Corner, Crossroads, TJunction, OrientationOnly, Unspecified, OrientedCrossroads), `Tags` gives `ETileVariation`. The sixth layer forces the yaw of the piece on its cell: 1 is 0, 2 is 180, 3 is 270, 4 is 90. A cell without a `Base` entry is outside the map.
- Tables: `LevelGen_ThemePropertiesDB`, `LevelGen_LightDataDB` and `ProceduralMaps` are searched in every mounted root: the base game's copy under `/Game/Data` first, then the DLC and plugin copies by package path. Each log line that reads a row names the row and its table.
- Theme: the row of `LevelGen_ThemePropertiesDB` whose `MapPath` equals the tilemap's key gives `Name` and `TilePath`. The key is the folder under `TiledMaps/Completed` for a base-game tilemap, and the plugin's mount root with slashes (`/Realm_26Liminal/`) for a tilemap directly in the plugin's own `TiledMaps` folder. A relative `TilePath` gives the tile folders `<TilePath>` and `00-Common` under `/Game/Blueprints/Tiles`. A `TilePath` that starts with `/` is a plugin mount root and gives the single tile folder `<TilePath>Blueprints/Tiles`.
- Tile catalogue: the Blueprint classes in the theme's tile folder and in `00-Common`, sub-folders included, that are children of `/Script/DeadByDaylight.Tile`, sorted by package path without case. Cooked packages hold only the generated class, so the registry is searched for both `UBlueprint` and `UBlueprintGeneratedClass`; only names with `_TL_` or `Tile` are loaded. A tile whose name ends with an `_eventTileSuffix` of a `LevelGen_EventSubstitutionsDB` table (`_Calm`, `_Cake`, ...) belongs to an event or a game mode and is left out, unless the tilemap's name ends the same way. The class default object supplies `Type`, `Density`, `Path`, `Number`, `Dimension`, `Weight`, `MaximumCount`, `MinimumSpacing`, `MaximumSpacing`, `TypeSpacing`, `DiagonalSpacing`, `SpawnPriorityTier`, `PlaceHolder`, `Replacement`, `BasementType` and `AvailableEscapeTypes`. Classes whose default object has `IsOutOfWorldTile` set are left out and counted.
- Lighting: the row of `LevelGen_LightDataDB` named like the theme gives `LightingDetailsHighUltra` or `LightingDetailsLowMedium`, each with a `LightBlueprint` (an actor class, spawned at the origin) and a `LightAmbiance` (an `AmbianceManagerDataAsset`). For an ambiance asset the generator spawns the `GMAmbianceManagerActor` and, for each component property of the asset (post process, directional light, sky light, height fog, sky dome, adaptive shadow map source, cull distance volume, volumetric cloud, sky atmosphere), copies the component's values onto the actor's component property of the same class. A theme can have either or both.
- `Paradise`: `/Game/Maps/Paradise` is the game's post-game (end-of-match scoreboard) scene. The game's `ProceduralLevel` streams it as an always-loaded sublevel, and the generator adds it the same way. Its actors lie in the negative x/y quadrant about 10000 units below the map plane; it does not surround the map.
- Class templates: the components of a tile, piece or prop Blueprint come from its construction script nodes, base class first and depth first, with the overrides of the child classes. Used are `ActorSpawner` (`Type`, `ActivatedSceneElement`, `DeactivatedSceneElement`, `ActivatedByDefault`, `Weight`, `SpawnCountMax`, `SpawnPriorityTier`, `Cost`, `WeightInfluenceable`, `WeightInfluencer`, `Visualization`, component tags), `TileSpawnPoint`, `ObjectRandomizer` and `ActorSpawnerRandomizer`, `ActorVariationSpawner`, child actor components, the collision of static mesh, box, sphere and capsule components, and the transform of the root component.
- Component places: a component has the place the engine gives it when the actor is spawned. A static component is not attached to a parent that is not static; it keeps its relative transform as its place in the world, wherever the actor is. A component on a socket or bone starts from it, for a skeletal mesh in the reference pose. With a mirrored (negative) scale the transforms are multiplied from the actor down, as the engine does, because the order matters then. The mobility of a native root component comes from the default object of the native class ([limitations.md](limitations.md#map-generator)).
- Blueprint scripts: the sides of a border tile, the spawners of a randomizer and the reactions of a tile to a generator are assigned in Blueprint functions (`UserConstructionScript`, `OnSetSpawnObject`). The reader parses their bytecode; it does not run it.
- `ProceduralGenerationData`: `QuadrantSpawnTypeProperties`, `QuadrantSpawnCategories`, `ElementsPopulation`, `ManagedElementsPopulation`, and the curve `SurvivorItemPopulationProbability` (chest count).
- `ProceduralMaps`: the row named like the tilemap, from any root, overrides counts and distances of hooks (`Hook...`) and pallets (`BookShelves...`) and the counts of living world objects; `-1` means no override.
- `LevelGenerator` defaults: `MinProximityBetweenGenerators`, `...Chests`, `...Totems`, `...Hatches`, `SmallMeatLockerMinProximityFromKillerLair`, `FactorToAdjustToWhenOutOfProximity`, `HeightAmplifier`, `HeightAmplifierActivationHeight`, `ExtraGeneratorCount`, `QuadTileWeightRateOfDecay`. Distances are in tiles.
- `GameTypeModifierDefaults`: `EscapeDoorCount`, `GeneratorCount` (0 or below derives the number from the players), `MaxSurvivorsToStartMatch`, `MaxKillersToStartMatch`, `EscapeHatchCount`, `InGameChestCountModifier`.

## Tile selection

The layout (`ProceduralTileLayout`) follows the game's own algorithm: a seed gives the tiles, cells and yaws of a match with that seed. It works on plain data and runs without the editor. The seed of a match is its start time in seconds since 1970 plus the milliseconds of that time.

- A cell's values: `Type` is the `Base` value (`ETileType`), `Number` the `Numbers` value, `RawDensity` the `Types` value (`EDensity`, 0 when the cell has none), `Path` the `Paths` shape, and `Flags` the flip bits of the `Base` tile, replaced by the flip bits of the `Paths` tile when the cell has a shape. Flags are horizontal 4, vertical 2, diagonal 1.
- Random streams: stream `i` is `MakeProceduralStream(Seed, i)`, the seed advanced `i * 200` times. A shuffle goes from the last index to the first and swaps each entry with one drawn from the whole list.
- Properties match when the types are equal (`Any` covers the types from itself to `Signature`), the cell has no number or the tile's number, either density is `Unspecified` or both are equal, and the paths are equal (`OrientationOnly` and `Unspecified` count as none).

The steps, in this order:

1. Yaw of the cells (stream 3, row by row): a cell with a path has the yaw of its flags. A `Crossroads` cell gets a random quarter turn, a `Straight` cell that is no Blocker a random half turn. A cell without a path has no yaw.
2. Exits (stream 8): `EscapeDoorCount` of `/Game/Data/GameTypeModifierDefaults`, 0 for a map without an entry, 2 with `assumed=1` when it cannot be read. The tiles with the escape type `EscapeDoor` are shuffled; those of the theme (tile numbers 171 to 180 are theme 18, the theme of the map is the highest one of its cells) come before those with the number 0. The cells that match a tile in all but the number are shuffled, and the first one where the tile fits gets it. An exit fits on a border cell between two Blockers, its open side facing out. When no cell fits, a second try ignores `MaximumSpacing`.
3. Basement: a tile with a `BasementType` is drawn by weight (stream 4). Its matching cells are shuffled (stream 9) and sorted by the number of equal cells around them, lone cells first. When it fits nowhere, the next tile is drawn.
4. The other cells, column by column and then shuffled (stream 2). For a free cell, the tiles of its type are tried by priority: `SpawnPriorityTier`, plus 10000 per covered cell for a tile larger than 1x1; place holders have priority 0. Within a priority a tile is drawn by weight (stream 4) until one fits; a tile that does not fit is not drawn again for this cell. A place holder fits every cell of its type. A cell where nothing fits is `unresolved` and stays empty.

A tile fits when its properties match, fewer than `MaximumCount` are placed, a block of its size that covers the cell is free and matches, and the spacing holds: no tile of the class within `MinimumSpacing` cells and, once one is placed, one within `MaximumSpacing + 1` cells. `TypeSpacing` counts tiles of the same type, `DiagonalSpacing` makes the distance a radius.

Orientation (stream 6): a tile larger than one cell draws one of the blocks that fit. On a cell without a yaw it also draws one of the yaws that fit (0, 180, 90, 270); a Blocker gets 0 and an exit the yaw of its cell.

## Placement

- One cell is 1600 units (`ProceduralGenerationData.ProceduralTileWidth`). The centre of cell (0, 0) is the world origin. A tile at cell (x, y) with a footprint of w x h cells is centred at ((x + (w - 1) / 2) * 1600, (y + (h - 1) / 2) * 1600, 0). Tilemap X maps to world X and tilemap Y to world Y.
- Yaw comes from the placement's flags: 0 gives 0, 5 gives 90, 6 gives 180, 3 gives 270. Other flags give 0 and count `unmappedFlip`.
- Tile actors are labelled `<TileName>_<x>_<y>` in the folder `Tiles`.
- Primitive components of the spawned actors that have `bRenderInMainPass` off (navigation helper meshes, shadow planes, aura outline meshes) get `bRenderInDepthPass` off as well: depth alone would hide the surface they overlap. Custom depth stays as it is. The summary line counts them as `depthOnlyHidden`.
- Scene components of the spawned actors, child actors included, that the game does not show on PC are made invisible. The game's `USceneComponent` has a `DetailModeBitMask` (default -1, all platforms) and renders a component only when the mask shares a bit with `r.DetailModeBitMask`, which is 1 on PC (`[SystemSettings]` of the game's `DefaultEngine.ini`; bit 0 PC, 1 console, 3 Switch of `EDetailModeBitMask`). The game's tiles hold the merged or simplified meshes, lights and reflection captures of other platforms next to those of PC. The editor's class lacks the member; its value comes from [the kept shadow values](schema-shadow-properties.md#kept-values). The component's own rendering is switched off (`bVisible`, `bHiddenInGame` because Blueprints of the game switch `bVisible` during Play, and the flags that let a hidden primitive cast shadows or light), and a mesh gets the collision profile `NoCollision`, so that nothing invisible stands in the way. Shapes such as trigger boxes keep their collision. Child actor components create their actor, and attached components keep their own mask. The game tests the mask only where it creates render state, so by its code such a mesh keeps its collision there. Edge objects are placed before this step and still see that collision. The summary line counts them as `platformHidden`; `Verbose` lists them.
- The generator places the actor `GameVisibility` (`ADbdGameVisibility`) in the map. Play creates the child actors of a level anew, without the values changed on them in the map; when Play begins, this actor hides the components of both rules on all child actors again. Child actors that appear later during Play are not covered.

## Pieces and elements

Everything after the tiles is laid out as data first (`ProceduralElementLayout`, no engine objects) and spawned afterwards. Border sides, quadrant pieces, selection, content and edge objects follow the game's rules; variations and generator rules follow CUE4Parse's `ProceduralMaps` code, except where this page says otherwise. `FElementLayoutInput::bCue4ParseRules` switches every pass to CUE4Parse's rules; it is off and serves the offline comparison. Actors are labelled `<Category>_<n>` in the folder `Elements/<Category>`. `NoElements` (or the window check box) skips all of it and leaves the bare tiles.

A pass draws from `MakeProceduralStream(Seed, <index>)`. The game's indices are: tile seeds 5, quadrant pieces 7, chest count 11, hatch 15, a population of type `t` 21 + `t` (`EGameplayElementType`), spawn points of type `t` 46 + `t` (`ETileSpawnPointType`, generators 51), basement content 57, edge objects 59, late content 60.

1. Border sides: the `Borders` list of a border tile names the spawners of each side, and a spawner can be listed under several sides, such as the fences around a corner. A spawner is active when the neighbour cell on any of its sides is a Blocker. The sides are directions of the map (`Up` is -Y, `Right` is +X) and do not turn with the tile. A side only activates: without a Blocker the spawner keeps its `ActivatedByDefault`. With `bCue4ParseRules` the sides turn with the tile, the last one in the list decides alone, and it also deactivates.
2. Variations: on a cell with a tag, the `ActorVariationSpawner` components use the first class of that tag; without a tag or a match, the component's default class.
3. Quadrant pieces: see [Quadrant pieces](#quadrant-pieces).
4. Basement: on the tile the tile layout chose for it, at the tile's first `MeatLocker_Big` spawner by name with an element. That tile's `Basement_Attachments` are active, those of other tiles are not.
5. Randomizers: a randomizer activates a random number of its spawners and can give each its own elements. Every tile and piece has its own stream. The seed of a tile is the state of stream 5 after as many draws as tiles were placed before it. The construction script draws from it first, then each randomizer, by name, its number and its spawners. A randomizer without spawners draws nothing.
6. Populations: see [Selection](#selection). A selection only sets which spawners are active.
7. Generator rules: a tile that reacts to a generator at a tagged point spawns the matching wall, or loses the door of a point without one.
8. Content: see [Content](#content).
9. Edge objects: see [Edge objects](#edge-objects).
10. Theme spawners: all of them, active.

### Quadrant pieces

- The corners of the cells are visited row by row (bottom right, bottom left, top left, top right). From a corner whose two sides are paths, the paths around it are followed clockwise. When they return to the start, the number of steps per direction gives the shape (`QuadrantSpawnTypeProperties`: square, 2x1 or 1x2 rectangle); otherwise the corner is an L shape when both neighbour corners are free. A corner belongs to one shape. Cells of the type Building hold no piece.
- The pieces are chosen cell by cell, row by row. The corner is turned back by the yaw of the cell, the random turn of its path included. The tile's first spawner, by name, with the tag of that corner (`Quadrant_*`) places the piece; its weight does not matter. Its `QCT_*` tag names the category, the shape the pool.
- One draw of stream 7 chooses a piece by weight. The weight of the chosen one is multiplied by `QuadTileWeightRateOfDecay` for the rest of the map, and the stream skips ten draws.
- The yaw is that of the spawner plus the turn of the shape. A rectangle is turned to its long axis. The sixth layer then forces a yaw that fits the axis; a rectangle that it turns moves by one cell.
- The transform of the root component of a piece's class is put on that of the spawner (`BP_Quad_Hos_Sqr_Bed_0P_01` is turned by 90 degrees this way).

### Selection

Candidates of a type are the spawners (for generators the `InteractableObject` spawn points) that are components of a tile or a quadrant piece and have a weight above 0. They are sorted by component name followed by actor name, without case; of two tiles of a class, the one placed later comes first. Spawners of Blueprints nested in a tile take no part: they spawn when they are active by default.

- Draw: only the candidates of the highest `SpawnPriorityTier` that still has a weight take part. The fraction (at least 1e-6) times the sum of their weights is walked through the list. Weights are limited to 1e-6 .. 1e6. A drawn candidate has the weight 0 from then on.
- Distance: after each choice, the weight of every influenceable candidate of the type is multiplied by a factor. With `d` the squared distance in tiles, it is `FactorToAdjustToWhenOutOfProximity` below the squared minimum distance and `d / map width` beyond it, limited to 0.01 .. 1. A height difference above `HeightAmplifierActivationHeight` counts `HeightAmplifier` times.
- Fallback: when no weight is left, hatch, chests, totems and generators take the candidate of the highest tier that is farthest from the chosen ones.

The types, in the game's order:

| Type | Number | Distance |
|---|---|---|
| Hatch | `EscapeHatchCount` | `MinProximityBetweenHatches` |
| Chests | curve value at the fraction of stream 11 plus `InGameChestCountModifier`; the first chest and the others are two populations | `MinProximityBetweenChests` |
| Pallets, hooks | the sum of `Cost` stays within the maximum; drawing goes on until no weight is left | `MinDistance` of the population, also a hard limit between a candidate and the chosen influencers |
| Generators | `GeneratorCount` when above 0, else players + `ExtraGeneratorCount` - `MaxKillersToStartMatch` | `MinProximityBetweenGenerators` |
| Totems | random within the range | `MinProximityBetweenTotems` |
| Tile lights, living world objects, void spawners | random within the range | 0 |

- The range of a type draws one fraction even when minimum and maximum are equal; each chest population does so too.
- Pallets and hooks: a drawn candidate that is inactive (its randomizer did not pick it), too expensive or too near is dropped. Below the minimum, the dropped active ones are added, highest tier first and then farthest from the chosen ones. Before the hooks, the basement counts as a chosen hook at `SmallMeatLockerMinProximityFromKillerLair`; its position is 330, 210, 20 units from its spawner, turned with it.
- Players are the survivors and the killer, from 1 to `MaxSurvivorsToStartMatch` + `MaxKillersToStartMatch`. The default is 5, a full trial, which gives 7 generators; the field of the window or `Players=<n>` of the console command sets the number, for example 3 for a match of two survivors.
- A `TileSpawnPointSelector` keeps one of the spawn points it lists and sets the weight of the others to 0. The game's draw does not stop at the hit, so with equal weights the last point in component order stays.
- Breakable walls: every active one.
- A chosen spawner without a usable element gets the class of its population. The elements of the chosen spawners are replaced by those of the theme (`SubstitutionElements` of its row, for example the hooks of `Ion`).
- The other spawners of these types are inactive.
- A generator has the class its spawn point names (`ObjectSpawnModifier`: `GeneratorShort`, `GeneratorIndoor`, `GeneratorNoPole`), else `GeneratorStandard`.

### Content

Every spawner of the tiles, the pieces and the basement places one of its elements: of `ActivatedSceneElement` when it is active, else of `DeactivatedSceneElement`.

- On a cell without a path, a spawner tagged `NoSpawnOutside` is inactive when the three neighbour cells on its side of the tile (beside, above or below, and diagonal) are Blockers or lie off the map.
- The spawners of a tile are taken by name, in the order of `FName`: the text without case, then the number. Its stream, in the state its randomizers left, advances once per spawner.
- A spawner that may spawn (`SpawnCountMax` not used up) gives its actor a stream of its own, whose seed is the state of the parent stream plus 1. The parent stream then advances once more.
- One draw of the new stream chooses the element: the fraction times the sum of the weights is walked through the list. An entry without a class is passed over when the walk ends on it. A spawner without elements draws nothing.
- The placed actor continues with the same stream: its randomizers draw first, then its spawners follow in construction order by the same rules, without the additional draw. Spawners of child actors do not spawn.
- A piece has the seed its spawner's stream had after the choice; the pieces' spawners draw from a stream that starts at the seed of stream 7 plus 1.
- A spawner's `Visualization` is an editor preview and is not placed. Elements under a `SpecialEvents` folder are left out.

### Edge objects

The spawners of the type `EdgeObjects` on tiles and pieces (door frames, fences, trees, hay stacks) that are active and have a weight are shuffled with stream 59 and sorted by their number of component tags, most first, with the engine's sort, which is not stable. Each one is placed unless its size blocks it. The size is that of the static meshes of the preview class that stop pawns, widened by 125 units (`CharacterCollisionRadius`), as boxes along the world axes. It is blocked by

- tagged collision of the built map, see below;
- a placed edge object of another tile, an `EdgeObjectsBlocker` spawner or an active spawner tagged `BorderObject`;
- for an object without tags, a place of a chest, hook, totem, hatch, pallet or generator of another tile, used or not, as a box of 225 units to each side.

An object with a tag other than `BorderObject` and `NoSpawnOutside`, such as `DoorFrame`, is blocked only by things with the same tag. The seed of an object's stream is the state of stream 59 plus 2; only placed objects advance the stream.

The game tests the collision with one overlap query per box: all object types, complex collision. A component that it meets blocks the object when all of this is true:

- it has the tag `BorderObject`, or it has the tag `SpawnCheckCollision`, blocks the channel `Pawn` and is not of the object type `Ground`. The tags of a component are its own, those of its actor and, for a child actor, those of the component and the actor it hangs on, upwards;
- it does not have the tag `IgnoreMapCollision`;
- it belongs neither to the tile or piece of the object nor to an actor whose owner is that tile (what its spawners placed). The child actors of the tile or piece itself do block. The layout also leaves out the child actors of an actor that the tile's spawners placed. That part is inferred: the game's client code gives child actors no owner, so by it they would block, but the `Frm_Silo` match has two hay stacks that touch the corn of a corn row of their own tile.

The game's level builder gives every actor it spawns the tag `BorderObject`: quadrant pieces, content, everything nested in content, and edge objects. Tiles, the basement actor and the exit gates with their content do not get it, so of these only what is tagged in the Blueprint blocks.

The layout makes the same test on data (`AddObstacles`, `Touches`): the triangles of a mesh from its cooked physics data, or its simple shapes when the mesh uses simple collision as complex; box, sphere and capsule components. The hull of points stands for spheres and capsules. A mesh component with `bUseDefaultCollision` has the collision settings of its mesh, whatever profile its template names. `BP_CollisionTool` creates its shape in its construction script, so the reader takes it from the settings of the child actor component.

### Notes

- Exit gates are content of the escape tiles; elements whose class is a child of `/Script/DeadByDaylight.EscapeDoor` get the category `ExitGate` (label, folder and `exitGates=` of the summary line). The hatch and the escape blockers have other native classes and do not count.
- Survivor, killer and item spawn points spawn nothing.
- A pass without its data places nothing and is logged; the map is still saved.

`ProceduralTileLayout` and `ProceduralElementLayout` use only containers, math types and `FRandomStream`, so they can be compiled and compared with CUE4Parse's output outside the editor. CUE4Parse centres the grid on the world origin and turns no tile, so the comparison sets the origin of the element layout accordingly and leaves the turn out (`bTurnTiles` of `BuildTileLayout`). The ported files and their license are listed in `THIRD_PARTY_NOTICES.md` of the plugin.
