# Current limitations

Present state of gaps; nothing here is a plan.

## Generated types

- Game functions of generated classes are script stubs (empty bodies) unless the `DBDModkitGame` plugin registers a native implementation for them. Calls to the 25 stub functions do nothing.
- Jmap property values that name an object which does not exist at generation time keep the constructor's value (startup log: `unresolvedObjects`; a reference into a class default object is counted as `cdoInternal`). Of stock engine classes only the properties listed in the profile take the game's defaults ([native-type-generation.md](native-type-generation.md#game-defaults-of-stock-classes)); an omitted value of any other property whose default differs loads with the editor's default.
- Jmap values of members the editor does not have (for example stock members deprecated in 5.7.4) are not applied.
- Values of instanced properties are applied only when every object reference in them lies inside the class default object. A value with a reference to another object, or to the default object itself, is not applied, and the property keeps the constructor's value.
- When a Blueprint replaces the class of a native component with a derived class, a value that the native class sets to the default of the original component class cannot be told from an unset one; the component keeps the default of the derived class.
- Jmap property values of a kind the editor's property cannot take (for example an enum constant the editor's enum lacks, such as `EDetailMode::DM_Lowest`) keep the constructor's value (startup log: `typeMismatch`, 1820 for DBD 10.3.1).
- Jmap property values that the editor's type cannot take keep the constructor's value (startup log: `typeMismatch`; for example `DM_Lowest` of `EDetailMode`, a constant the editor's enum lacks).
- Generated instances have no destructor-call property, and no `InitializationArchetype__<Class>` archetype is created.
- Disabled nested default subobjects of a native parent are not detected.
- Generated `UTexture` subclasses are constructible only through the engine `Texture.h` default bodies; they have no resource.
- Two Chaos cloth structs (`ChaosClothAssetLodTransitionDataCache`, `ChaosClothSimulationLodModel`) and four other stock structs that append data natively are generated as plain structs (reported at startup as natively serialized without struct ops): `ChooserPlayerSettings`, `CommonInputActionDataBase`, `SoftDataRegistryOrTable`, `OpenColorIODisplayConfiguration`.
- `FTableRowBase` casts in `CSVImportFactory.cpp` and `CompositeDataTable.cpp` are not guarded.
- Every editor start parses the jmap (about 9 s for DBD 10.3.1); every user needs the jmap of their game version.

## Functions

- Static functions of Blueprint function libraries that have no native implementation are not generated. A call to one aborts the script with a logged Blueprint exception ([troubleshooting.md](troubleshooting.md)).
- Five game functions have a different signature than the editor's and no native implementation: `MeshComponent::SetOverlayMaterial`, `PlayerController::ClientWasKicked`, `PlayerInput::SetBind`, and the delegate signatures `PlayMontageCallbackProxy::OnMontageEnded` and `OnMontageBlendingOut`. They keep the editor's signature.

## Blueprints

- 16-bit integers (and enums with a 16-bit underlying type) can only be read. A read copies 2 bytes into an int pin: int16 values are not sign-extended (-1 reads as 65535), and a read straight into an int variable keeps that variable's upper 2 bytes, so the variable must be 0 beforehand. There is no Set node, Make or Set Members pin for them, and function inputs and containers of 16-bit integers have no pin.
- Enums with a 2, 4 or 8 byte underlying type are integer pins. They connect like integers. Suzie gives the pins of getters, function calls, events and Break/Make struct nodes the enum pin colour, a tooltip that lists the enum's values, and, on input pins, a value picker next to the number box (`Source/Suzie/Private/EnumIntegerPins`); the engine gives their variables the enum colour in the node picker and the My Blueprint panel. Other pins of these types, such as a Set node's output or the parameters of an overridden function's entry node, are plain integer pins. Unsigned 32 and 64 bit values show as signed.
- The Set Property By Name nodes do not handle unsigned integers or enums wider than a byte; on such a property they do nothing.
- Assets that use members exposed by the Blueprint exposure settings report compile errors in an editor where the settings are off.
- Game functions carry no metadata other than the `WorldContext`, `Latent`/`LatentInfo` and `ExposeOnSpawn` entries derived at generation ([native-type-generation.md](native-type-generation.md#builders)): Target pins are not defaulted to self, helper pins (`HidePin`, `InternalUseParam`) are visible, enum and bool parameters do not expand into exec pins, and private, protected, internal and deprecated functions are listed like public ones. Functions of cooked Blueprints carry no metadata.
- Enums with a value outside 0 to 255 cannot be Blueprint variable types.
- Interface-filtered class pickers list a cooked Blueprint class only once it is loaded (cooked asset registry entries do not record implemented interfaces).
- Members of a cooked Blueprint class appear in the node picker once the class is loaded.
- "Edit Parent Class" does nothing in a child Blueprint of a cooked class, and the "Replicated Blueprint" Content Browser filter never matches a cooked Blueprint.

## Schema

- Values of the roughly 160 game members that stock engine classes lack are read and discarded; the editor cannot show them.
- One schema override provider exists; it applies to game schemas only and shadows are never saved.
- Saving cooked assets back is not supported.

## Materials and shaders

- Cooked materials have no expression graph; the Material Editor shows the root node and the preview of the cooked shaders. Its Stats panel describes the empty graph (Shader Count 0), not the cooked shaders.
- `FGPUCullingInstancedStaticMeshVertexFactory` loads as null slots and is not rendered; project materials cook without it, so in the game they have no shaders for it on instanced static meshes. The custom pass stand-in types (`TCustomVS`, `FCustomNoDepthPS`) compile only in cooks; the editor does not render that pass. Their bytecode is verified for the local and instanced static mesh vertex factories without world position offset; other vertex factories and materials with world position offset are not compared. Diagnostic code that dereferences shader pipeline lists outside the guarded functions (`GetShaderPipelineList`, `GetShaderList`, `GetOutdatedTypes`, `Validate` are null safe) is unaudited.
- Some materials on the APEX cloth vertex factory (`M_CAMPER`, `M_CAMPER_CUST`, `M_Slasher`, `M_Slasher_Burn`) log `Incomplete material X, missing (TShadowDepthPS...)`; they fall back to the default material.
- Lights whose cooked `FTranslucentLightingInjectPS` has another parameter layout do not light translucent surfaces through the translucency lighting volume.
- Cooked Niagara GPU emitters do not simulate: the system is not valid for simulation because the GPU script has no complete shader map ([cooked-niagara.md](cooked-niagara.md)).
- The uniform buffer alias and the uniform buffer translation exist for D3D12 only. The translation supports a single GPU (no `-MaxGPUCount` above 1).
- Defaults for game uniform buffer members the editor lacks (black or white textures, a point sampler, zero constants) are verified on the sweeps (300 materials on a sphere), not on full game scenes.
- `BP_ST_Basement01` (default material shader map) and `BP_TL_St_2x2_Shrine_Hti` (native DestructibleMesh payload) load with logged errors.
- Lights without a draw distance of their own, new ones in project maps included, fade out from 15 m to 35 m of the camera, as in the game ([native-type-generation.md](native-type-generation.md#game-defaults-of-stock-classes)). An overview of a map from above therefore shows few of its local lights; `r.LightMaxDrawDistanceScale 10` in the console shows them all.
- Static switches and base property overrides of a MIC with a cooked parent are not available.
- The MIC editor shows cooked parameters under "Global ..." groups (cooked data has no group names).

## Assets and editors

- Cooked Blueprints, AnimBPs and Widgets open as class-defaults Details tabs only: no Widget Designer, no graph editors (no Blueprint asset exists in cooked data). Uncooked copies of them have editors ([uncooked-copies.md](uncooked-copies.md#blueprint), [widget-recreation.md](widget-recreation.md)); their graphs are empty.
- A widget recreation ([widget-recreation.md](widget-recreation.md)) has empty graphs: the original's logic, its widget property bindings and its input events are not recreated. Animations of recreations have not been checked in the Widget Designer beyond opening it.
- An uncooked Blueprint or animation Blueprint copy ([uncooked-copies.md](uncooked-copies.md#blueprint)) has empty graphs: the logic, input events, timelines, local variables and the anim graph are not recreated. An override of a parent function with a by-reference input compiles with an error at the call to the parent function until it is wired. An animation layer interface cannot be copied, and a copy of an animation Blueprint whose parent is a cooked animation Blueprint does not compile (the anim compiler needs the parent Blueprint's anim graph).
- Cooked animations (AnimSequence, AnimMontage) have no animation data model. Persona plays them, but its timeline shows no curve, attribute or additive tracks. The curve and bone track edit actions (Remove Curves, Delete All Curves, add curve or metadata, Remove Bone Tracks, Re-zero) do nothing on them. Other Persona tools that read the data model (find and replace curves, the curve editor tab) are not guarded. An uncooked copy of an AnimSequence has a data model ([uncooked-copies.md](uncooked-copies.md)); there is none for an AnimMontage.
- The mounted asset stripe is drawn in the new Content Browser style only, not at the Tiny thumbnail size (which has no name area), and not in list or column views whose Type column is hidden.
- Cooked skeletal meshes report no mesh description; the Persona LOD menu shows them as generated. An uncooked copy ([uncooked-copies.md](uncooked-copies.md)) has no morph targets and no clothing, merges render vertices that are identical, and keeps the sampled precision of the cooked animation data; a copy of an additive animation needs an uncooked copy of its cooked base animation.
- Cooked Niagara systems and emitters open in a read-only viewer without node graphs or module stack ([cooked-niagara.md](cooked-niagara.md)). A standalone cooked emitter has no preview, and the preview of a system with a GPU emitter does not play.
- Cooked `/HairStrands` Dataflow templates (engine plugin content) hang their editor; this is stock editor behaviour with these engine assets.
- The package filter takes effect at the next editor start. A visible game package that imports a hidden one gets a null import unless a project asset exists at the hidden path. The Asset Loader resolves dependencies from package imports only (hard references); soft references are not followed.
- Cooking ([cooking.md](cooking.md)): project materials cook with inline shader code compiled against the game's uniform buffer layouts ([cooked-materials-shaders.md](cooked-materials-shaders.md#cooked-layouts)). Only the layout hashes in the cooked code are checked; whether the game renders such materials is untested, and the game's own shader source changes beyond its uniform buffer layouts are unknown. Render passes that exist only in the game have no shaders in a project material's shader map. A command line cook with an explicit `-PACKAGE`/`-COOKDIR` but without `-CookSkipRequests` includes engine packages the game does not contain. A copy of a cooked game StaticMesh does not cook ("Bad MeshDescription"): cooked meshes have no source mesh data. A duplicate of a cooked skeletal mesh does not cook either; the uncooked copy action builds one that does.
- Game package references ([references.md](references.md)): soft references of a package that has not been opened come from a name-map scan; a package path stored as a plain FName shows as a soft reference, and an entry that names a package with a trailing number also names every numbered variant of it. Soft references held in strings or in native serialization other than data table rows are not found. Refinement lasts for the editor session. The game has no package size data, so the Size Map shows no sizes. `FShaderMapResource::IsValidShaderIndex` call sites and the D3D12 root CBV skip are not added.
- A game update needs a new jmap and the layout steps of [game-update.md](game-update.md); the profile is validated for DBD 10.3.1 only.

## Map Generator

- The tile layout is the game's for DBD 10.3.2. It gives every tile, cell and yaw of four real matches, two on `Ion_level_01` and one each on `Frm_Silo` and `Hos_Treatment`, in the game's order. Other maps are not compared with a match.
- Offerings and special game modes that change the basement tile, the exits or the tilemap are not modelled. Tiles of an event are used only for tilemaps made for it; the numbers of `Frm_Cornfield_Cake` are missing, so it gets no exits and no basement tile.
- Generators, hooks, pallets, totems, chests and the hatch follow the game's rules for DBD 10.3.2 and give the places of three real matches, on `Ion_level_01`, `Frm_Silo` and `Hos_Treatment`, from the seed and player count. Other maps are not compared with a match. Rules that these matches do not exercise (the fallback, adding pallets or hooks below the minimum, chest weights below 1) are read from the game's code only.
- Quadrant pieces, content and edge objects follow the game's rules for DBD 10.3.2 and give every piece, every placed class and every edge object of the same three matches. This is measured on maps generated in the editor. Border sides, tile variations and the walls of the generator rules still follow CUE4Parse's code.
- The test of edge objects against the collision of the map reads the components of the Blueprint classes. Collision that a construction script creates is missing, except that of `BP_CollisionTool`; so is that of skeletal meshes and other component types, and spline meshes count undeformed. Spheres and capsules are hulls of points on their surface.
- The places of components are those of the Blueprint's nodes with skeletal meshes in the reference pose. Components that a construction script attaches (the door panels of the exit gates) or that an animation moves (the televisions of `BP_HOS_SR_CentralModule01`, the horses of `BP_LM_Carousel_01`) are elsewhere on the spawned actor.
- A Blueprint that sets the native root component back to the default mobility of its component class is read as unchanged: the layout then uses the mobility of the native class.
- Theme spawners are visited in the order of the content; the game's order is that of its object table and is not known. No compared map has one.
- Offerings, perks and killer items that add or move chests, hooks or hatches are not modelled.
- Candidates at exactly the same distance keep the list's order when a missing element is added; the game's sort does not define it.
- With CUE4Parse's rules switched on, the passes are compared with CUE4Parse outside the editor, on class data read by CUE4Parse. They agree on the same tile catalogue except where the generator uses a spawner's elements and CUE4Parse its preview class, and for the distances below. The reading of the same data from loaded Blueprints, the bytecode parser and the spawning are not covered by that comparison.
- Distances are compared in double precision, CUE4Parse uses single precision: a spawner exactly one tile away from a chosen one can be weighted differently.
- The ambiance asset of a theme (for example the Liminal realm) is copied once onto the `GMAmbianceManagerActor`. The game's ambiance manager is a world subsystem that does not exist in the editor world, so transitions, the weather and FX parameters of the asset and the manager's own blending are not applied.
- A theme `TilePath` that starts with `/` is read as `<TilePath>Blueprints/Tiles`; the game's own rule is in its code and is not in the data. The map-specific components of `LevelGen_MapSpecificComponentsDB` are not spawned.
- Tilemaps in sub-folders of a plugin's `TiledMaps` folder (the Calamari game mode's) are listed but cannot be generated: the theme key is only a `Completed` folder or a plugin mount root.
- Exit gates are content of escape tiles, so a map whose tile layout places none has none.
- Quadrant pieces appear only where the paths of the tilemap enclose a shape and the tile at its corner has a quadrant spawner with a category. Indoor maps such as `Hos_Treatment` have them; on the outdoor maps the only shapes are corners of the fence, whose tiles have no such spawner.
- Survivor, killer and item spawn points and event content are not placed. Cage spawners that are active by default spawn the cage of the Calamari game mode.
- Right after generation, some static mesh components with `bUseDefaultCollision` (mostly the first component of a mesh) have the collision of their template: the engine skips a mesh that is still compiling when its component is registered. They take that of the mesh when the map is played or loaded. Others only report the profile name of their template; their responses are those of the mesh.
- A static mesh component that gets its mesh in a construction script after it was registered keeps the collision of its own profile, also when the map is loaded or played, because the engine reads the collision of a mesh only when a component is registered. The code of the game's `SetStaticMesh` does the same, so the generator does not correct it; the collision in a match has not been measured. Seen on the grass of `BP_Random_TallGrass_01`, which stops the survivor in the two areas behind the exit gates of `Ukr_Saloon`.
- The generated map is not checked for collision, navigation or walkability, and gameplay Blueprints run no game logic in the editor. The survivor play test ([survivor-playtest.md](survivor-playtest.md)) runs its own movement and animation code.
- Components that the game does not show on PC (`platformHidden`) are only made invisible. That the game keeps their collision and creates the child actors of such components is read from its code, which tests the detail mode mask only where it creates render state; that the child actors exist is also seen in a match (26 on `Hos_Treatment`). An invisible component with collision can therefore stand in the way. No component whose collision counts for edge objects has such a mask on the three compared maps, so the matches do not test this.
- Whether the actors of such child actor components are visible in the game is not known; the generator shows them.
- The `Paradise` sublevel is added unchanged below the map plane; it is the post-game scene and is not a surround.

## Survivor play test

- One survivor (Dwight). The only interactions are vaulting windows and pallets and pulling pallets down; a fallen pallet cannot be broken or lifted. No injured, crawling, carried or dead states, no look-at of the head.
- A fall that starts while the survivor stands up from an earlier one shows the fall clips only after that clip: the graph has no transition from `LandHardOut` into a fall.
- Movement and camera are not the game's: speeds are constants apart from the stagger after a fall, and the camera is the survivor Blueprint's spring arm on the control rotation.
- Crouching does not lower the survivor's collision: the half height of the crouched capsule in the game's data is the standing one (80 cm).
- Of a vault or a pull down only the data is the game's (times, distances, montages, limits). Which kind a movement gives is decided by the play test's own reading of that data, and the camera does not turn with it.
- A window whose floor on one side is more than 60 cm below its definition, such as the low side of `WindowStandard_Jump_Steep`, can only be vaulted from the other side.
- `bHardLinkChain`, a property of the game's `AnimNode_AnimDynamics`, has no effect; chains of accessories that use it can move differently than in the game.
- The crowns of the heads `DF_Head01_4A` and `DF_Head01_5A` float tilted behind the head, and the tip of the hat of `DF_outfit_013` hangs back; neither is compared with the game.
- Foot sliding is measured for walking only.

## Packaging and tooling

- The installed build has no Debug/DebugGame/Test game configurations and no prebuilt DDC; symbols ship unstripped. It cannot rebuild engine modules from source; plugin sources are included for reference and plugin rebuilds with Visual Studio.
- No second game profile exists; the `game/dbd` `FShaderMapContent` field makes the installed build specific to DBD.
- `check-layers.ps1` is a text grep, not a parser.
- The container filter takes a container named like the game's (`pakchunk<n>-Windows`) with an id of the game's chunk table as the game's own; a mod container with such a name is mounted ([asset-loader.md](asset-loader.md#containers)).
- No tool detects or derives a changed container cipher or pak footer; a game update that changes them shows only as containers that fail to mount. The reference is CUE4Parse ([container-cipher-mounting.md](container-cipher-mounting.md)).
- The `FShaderMapContent` field is compiled into the engine (`game/dbd`). Uniform buffer layouts are profile data, but a new game version needs a minidump and `oatmealf-5.7` to regenerate them, so a jmap alone does not give a working editor for a game version whose layouts differ. Only additive layout changes can be translated.
- No tool lists the cooked uniform buffer layout hashes or memory image type layouts offline; a layout difference is found through the `oatmealf-5.7` report and the editor log ([game-update.md](game-update.md)).
- Editor sweeps cannot run in parallel.
