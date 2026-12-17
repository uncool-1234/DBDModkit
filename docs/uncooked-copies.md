# Uncooked copies (editable skeletal meshes and animation sequences from cooked ones)

A cooked skeletal mesh has render data only (no source geometry), and a cooked animation sequence has compressed data only (no animation data model). A duplicate of either is not editable and a duplicate of a skeletal mesh does not cook. **Make Uncooked Skeletal Mesh Copy** and **Make Uncooked Animation Copy** build a new, uncooked asset from the cooked data: it opens in Persona with its source geometry or data model, can be edited and cooks like a project asset.

Code: `Suzie-fork\Source\Suzie\Private\UncookedCopy` (`SkeletalMeshCopy.cpp`, `AnimSequenceCopy.cpp`: the copies; `UncookedCopyMenu.cpp`: context menu; `UncookedCopyCommands.cpp`: console commands and comparison).

## Use

Right-click exactly one cooked skeletal mesh or animation sequence (subclasses included) in the Content Browser and choose the entry in the `GetAssetActions` section. The entry is shown only for assets from cooked packages. A save dialog opens at `/Game/UncookedCopies` with the source's name. The copy is created, the Content Browser selects it and Persona opens it. It is not saved automatically. An existing package at the chosen path is refused with a notification.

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

## Console commands

- `Suzie.UncookedCopy <source asset path> <destination package> [save]`: creates a copy (`<source>` as `/Path/Name.Name`), logs the comparison and with `save` saves the package (and the additive base copy).
- `Suzie.CompareUncookedCopy <source asset path> <copy asset path>`: logs the comparison.

Comparison lines:

- `Skeletal mesh copy compare '<copy>' vs '<source>': LODs <n>/<n>; LOD<i> v<copy>/<source> t<copy>/<source> ...; materials ...; morph targets ...; sockets ...; counts match|differ.`
- `Animation copy compare '<copy>' vs '<source>': bone tracks ...; keys ...; frames ...; play length ...; curves ...; notifies ...; additive ...; max difference at 2 times: translation ..., rotation ... deg, scale ...; counts match|differ.` The sampled difference compares the compressed original with the copy's raw data at 37% and 81% of the play length over all tracks.

## Cooking

A copy cooks with the commands in [cooking.md](cooking.md) (`-PACKAGE=/Game/UncookedCopies/<Name>`); it references the game's skeleton, materials and compression settings by path.

## Engine support

`SkeletalMeshModelingToolsModule.cpp` (`modkit-core`): with a game profile active, the Persona toggle of the skeletal mesh editing tools does nothing for a mesh with no mesh description in any LOD (cooked meshes); a copy has one.

## Verification

2026-12-17, dev editor, DBD 10.3.2 data: 7 skeletal meshes (a four-LOD character body with 9 materials, a 4-LOD head, a 1-LOD weapon, a creature, parts) and 12 animation sequences (two additive, two with curves, five with 14 to 80 notifies, one of 48 s) are copied and saved; all reload after an editor restart and open in Persona. LOD count, triangle count and material count match for every mesh; vertex counts match for two of seven and are 0.1 to 1.5 percent smaller for the rest. Bone track, key, frame, curve and notify counts and the play length match for every animation; the largest sampled difference is 0.0001 in translation and 0.06 degrees in rotation. A copied mesh, a copied animation and a copied additive animation with its base cook without errors (4 packages).
