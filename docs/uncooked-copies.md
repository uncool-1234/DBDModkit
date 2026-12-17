# Uncooked copies (editable skeletal meshes, animation sequences, Blueprints and animation Blueprints from cooked ones)

A cooked skeletal mesh has render data only (no source geometry), and a cooked animation sequence has compressed data only (no animation data model). A duplicate of either is not editable and a duplicate of a skeletal mesh does not cook. **Make Uncooked Skeletal Mesh Copy** and **Make Uncooked Animation Copy** build a new, uncooked asset from the cooked data: it opens in Persona with its source geometry or data model, can be edited and cooks like a project asset.

A cooked Blueprint or animation Blueprint exists only as its generated class and opens as a class-defaults Details tab. **Make Uncooked Blueprint Copy** and **Make Uncooked Anim Blueprint Copy** build a new Blueprint from that class: it opens in the Blueprint editor or the animation Blueprint editor with the original's parent class, components, variables, dispatchers, events and function stubs and its class default values. The logic is not recoverable, so every graph is empty. Cooked widgets have their own action, [widget-recreation.md](widget-recreation.md), which uses the same code for their members.

Code: `Suzie-fork\Source\Suzie\Private\UncookedCopy` (`SkeletalMeshCopy.cpp`, `AnimSequenceCopy.cpp`, `BlueprintCopy.cpp`: the copies; `BlueprintReconstruction.cpp`: the members of a Blueprint, shared with the widget recreation; `UncookedCopyMenu.cpp`: context menu; `UncookedCopyCommands.cpp`: console commands and comparison).

## Use

Right-click exactly one cooked skeletal mesh or animation sequence (subclasses included), Blueprint or animation Blueprint in the Content Browser and choose the entry in the `GetAssetActions` section. The entry is shown only for assets from cooked packages. The asset registry lists a cooked Blueprint under its class object (`/Path/BP_X.BP_X_C`, class `/Script/Engine.BlueprintGeneratedClass`; animation Blueprints: `/Script/Engine.AnimBlueprintGeneratedClass`); the Blueprint entry is shown for the first class only, widgets and animation Blueprints have their own. A save dialog opens at `/Game/UncookedCopies` with the source's name. The copy is created, the Content Browser selects it and Persona opens it. It is not saved automatically. An existing package at the chosen path is refused with a notification.

## Skeletal mesh

The copy is built from the render data of every LOD the cooked mesh has on disk (the mesh is streamed in completely first). Per LOD, the render data is converted to a mesh description and committed as the LOD's source model; the editor build then creates the render data of the copy.

| Original | Copy |
|---|---|
| Skeleton, reference skeleton | same skeleton, copied reference skeleton |
| Geometry, skin weights, UVs, normals, tangents, vertex colors | from the render data of each LOD, kept as they are (no reduction, no recomputed normals or tangents) |
| Materials | same slots; a slot without a name is named `Slot_<index>`; the per-LOD material map |
| Physics asset, shadow physics asset, post process AnimBP, LOD settings (screen size, hysteresis, CPU access, skin cache usage), default animating rig, bounds extensions, Nanite settings | same |
| Mesh-only sockets | duplicated |

The copy has no morph targets and no clothing: a cooked mesh keeps its morph deltas only in a GPU buffer without names, and the editor drops the morph targets of a cooked mesh at load. Vertices that the render data holds more than once with identical attributes are merged by the build, so a copy's vertex count can be smaller than the original's (triangle counts match, with a difference of at most a few degenerate triangles).

## Animation sequence

The compressed bone tracks and curves are sampled once per key and written into the copy's data model (`IAnimationDataController`: frame rate, number of frames, one bone track per compressed track, one float curve per compressed curve). The other properties of the sequence and its instanced subobjects (notifies, metadata, user data) are copied; notify tracks, which cooking strips, are recreated one per track index the notifies use. The copy keeps the original's bone and curve compression settings (the engine defaults when it has none) and recompresses with them.

An additive sequence whose base animation is cooked gets an uncooked copy of that base next to it (`<name>_Base`, reused when it exists) and references it: recompression of an additive sequence reads the raw data of its base, which a cooked base lacks. Saving through the console command saves both packages.

Sampling is limited by what the compression kept: the copy matches the game's playback, and precision the compression discarded is not recovered.

## Blueprint

The copy is a Blueprint of the original's parent class (a native or generated class, or a cooked Blueprint class). Members are created in this order, with a compile after the variables and another after the graphs:

| Original | Copy |
|---|---|
| Implemented interfaces | implemented |
| Component tree (`SimpleConstructionScript`) | the same nodes with the same names, attachment and property values; a root named `DefaultSceneRoot` fills the new Blueprint's default root node |
| Components inherited from a Blueprint parent with overridden values | the same overrides; an override that equals the inherited template is dropped by the compiler |
| Variables | member variables of the same name and pin type with the flags `Edit`, `BlueprintVisible`, `BlueprintReadOnly`, `DisableEditOnInstance`, `DisableEditOnTemplate`, `EditConst`, `ExposeOnSpawn`, `Transient`, `SaveGame`, `Interp`, `Config`, `AdvancedDisplay` and, for replicated variables, the replication condition and RepNotify function |
| Multicast delegate properties | event dispatchers with the signature's parameters |
| Events of the original, told apart from functions by the bytecode that calls the ubergraph function | override event nodes for events of the parent or of an interface (an event node the new Blueprint has as a disabled default node is enabled), custom event nodes for the others, with their parameters and replication flags |
| Overrides of parent functions that have outputs | override function graphs |
| Functions | function graphs with the same inputs, outputs and return value; pure, const, static and access flags |
| Component bound events (`UComponentDelegateBinding`) | bound event nodes |
| Class default object | the original's values, copied with the engine's cross-package property copy (including instanced subobjects, without comparing against the parent) |

Not in the copy: the logic (bytecode), local variables, comments, categories and tooltips (stripped by the cook), and the nodes the compiler generates from graph nodes: input action, axis and key events (`InpActEvt_...`), timelines (the component property, its track properties and its update, finished and event functions), sequence entry points, the construction script body. The preview mesh of an animation Blueprint is not set.

Variable names whose compile-time generated properties belong to nodes (`UberGraphFrame`, timeline tracks) are skipped; every skip is logged (`Blueprint copy skip variable|bound event|event ...`).

## Animation Blueprint

The copy is created by the animation Blueprint factory with the original's parent class and target skeleton (a template when the original has none) and is filled by the same code as a Blueprint, except that there is no component tree. The properties the anim compiler generates from the anim graph (one struct property per anim node and subsystem, `AnimGraphNode_*`, `bUsingCopyPoseFromMesh`) and the `AnimGraph` function are left out, and the anim graph stays the empty default one: it is editor-only data that the cook strips.

An animation layer interface (parent class `AnimLayerInterface`) is refused. An animation Blueprint whose parent is a cooked animation Blueprint is created but does not compile: the anim compiler rebuilds the inherited anim graph from the parent Blueprint, which a cooked parent does not have (`AnimGraphNode_Root ... already exists` errors).

## Console commands

- `Suzie.UncookedCopy <source asset path> <destination package> [save]`: creates a copy (`<source>` as `/Path/Name.Name`; a Blueprint or animation Blueprint as `/Path/BP_X`, `/Path/BP_X.BP_X` or `/Path/BP_X.BP_X_C`), logs the comparison and with `save` saves the package (and the additive base copy).
- `Suzie.CompareUncookedCopy <source asset path> <copy asset path>`: logs the comparison.

Comparison lines:

- `Blueprint copy compare '<copy class>' vs '<source class>': <n> checked, <n> missing; components <n>/<n>; component overrides <n>/<n>; component values <n> checked, <n> differ; defaults <n> checked, <n> differ; counts match|differ.` (`Anim Blueprint copy compare` for animation Blueprints.) Variables, dispatchers and functions are compared by name and parameter names, bound events by component and delegate, components by name; component and override values and class defaults by exported text, left out when they hold references into the object itself, transient or editor-only. A copy line before it summarises the creation: `Blueprint copy '<dest>' from '<source>': parent ...; interfaces ...; components <copy>/<source>; component overrides ...; variables ...; dispatchers ...; overrides ...; events ...; bound events ...; functions ...; skipped ...; compile <status> errors <n> warnings <n>.`; compile messages are logged as `Blueprint copy compile error|warning: ...`.

- `Skeletal mesh copy compare '<copy>' vs '<source>': LODs <n>/<n>; LOD<i> v<copy>/<source> t<copy>/<source> ...; materials ...; morph targets ...; sockets ...; counts match|differ.`
- `Animation copy compare '<copy>' vs '<source>': bone tracks ...; keys ...; frames ...; play length ...; curves ...; notifies ...; additive ...; max difference at 2 times: translation ..., rotation ... deg, scale ...; counts match|differ.` The sampled difference compares the compressed original with the copy's raw data at 37% and 81% of the play length over all tracks.

## Cooking

A copy cooks with the commands in [cooking.md](cooking.md) (`-PACKAGE=/Game/UncookedCopies/<Name>`); it references the game's skeleton, materials, compression settings, parent Blueprints and other assets by path.

## Engine support

`SkeletalMeshModelingToolsModule.cpp` (`modkit-core`): with a game profile active, the Persona toggle of the skeletal mesh editing tools does nothing for a mesh with no mesh description in any LOD (cooked meshes); a copy has one.

## Verification

2026-12-17, dev editor, DBD 10.3.2 data: 7 skeletal meshes (a four-LOD character body with 9 materials, a 4-LOD head, a 1-LOD weapon, a creature, parts) and 12 animation sequences (two additive, two with curves, five with 14 to 80 notifies, one of 48 s) are copied and saved; all reload after an editor restart and open in Persona. LOD count, triangle count and material count match for every mesh; vertex counts match for two of seven and are 0.1 to 1.5 percent smaller for the rest. Bone track, key, frame, curve and notify counts and the play length match for every animation; the largest sampled difference is 0.0001 in translation and 0.06 degrees in rotation. A copied mesh, a copied animation and a copied additive animation with its base cook without errors (4 packages).

2026-12-17, dev editor, DBD 10.3.2 data: all 294 Blueprints of the sweep list are copied; every copy has 0 missing members (one with two components of names with spaces, since fixed) and 0 component value differences, and the class defaults equal the original's except `BodyInstance` of 12 Blueprints (the project's collision channel names add a channel to the exported response list); 293 compile without errors (one overrides a parent function with a by-reference input and fails at the call to the parent function). Of the 110 animation Blueprints, 107 are copied (three animation layer interfaces are refused), 103 compile without errors and 4 children of a cooked animation Blueprint do not compile. A set of 20 Blueprints (components up to 305, up to 34 component overrides, children of cooked Blueprints, interfaces, bound events, 120 variables) and 10 animation Blueprints is saved, reloaded in a new editor process, recompiled without errors, compared (0 missing, 0 component value differences) and opened in the Blueprint and animation Blueprint editor. A copied Blueprint, a copied animation Blueprint, a copied widget recreation and a Blueprint with 49 components and 14 component overrides cook without errors (4 packages).
