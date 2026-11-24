# References of game packages (Reference Viewer)

The Reference Viewer, Find Referencers and the asset registry's dependency queries read the live asset registry. The game's premade registry carries no dependency data, and the editor does not gather cooked IoStore packages, so Suzie writes dependency edges for the mounted game packages into the live registry: hard edges from package imports and soft edges from a scan of each package's name map, refined when a package is opened.

Code: `Suzie-fork\Source\Suzie\Private\References` (scan, refinement, commands) and the engine function `Modkit::SetDependencies` (`Engine\Source\Runtime\AssetRegistry\Public\AssetRegistry\ModkitAssetRegistry.h`, `modkit-core`), which replaces one package's dependencies in the live registry.

## Startup scan

Runs in the editor (not in commandlets) when the modkit is active, after the engine loop is initialized and the asset registry has finished its initial search.

- **Game packages:** registry packages without asset package data, outside `/Script/`. Packages the editor gathers from disk (project, loose engine content) have package data and keep their own gathered dependencies. Packages hidden by the package filter ([asset-loader.md](asset-loader.md)) are not in the registry and take no part.
- **Hard edges:** the imported packages of the package store entry (`Hard | Game` package dependencies).
- **Soft edges:** each entry of the package's name map (zen package header of its `ExportBundleData` chunk, read without loading the package) that is the long name of another registry package and not a hard import (`Game` package dependencies). An FName keeps a trailing `_<n>` without leading zero as a number, and a name map stores names without numbers, so an entry also matches every registry package whose name is the entry plus such a number.
- The scan runs on background-priority worker threads; the results are appended to the registry on the game thread in slices of 10,000 packages, one slice per tick. Closing the editor stops a running scan.

Log lines (`LogSuzie`):

```
Game references: scanning <n> packages.
Game references: scanned <n> packages in <s> s: <n> hard edges, <n> soft edges from name maps (<n> through numbered names); <n> without store entry, <n> header errors, <n> unknown imports.
Game references: applied <n> packages in <n> slices, game thread <ms> ms total, largest slice <ms> ms.
```

DBD 10.2.2 on the build PC: 184,346 packages in 140-170 s; 440,261 hard and 82,440 soft edges (24,065 through numbered names); 0.6-0.9 s game thread in total, largest slice under 100 ms.

## Refinement

When a game package's asset opens in an asset editor (`UAssetEditorSubsystem::OnAssetOpenedInEditor`), or with `Suzie.References.Refine`, the loaded package's soft references replace the name-map soft edges of that package; hard edges stay.

- The collector serializes the tagged properties of each object in the package against its archetype, as a saved package stores them, plus the rows of data tables. Class and struct objects are skipped; their default values belong to the class default object. Values inherited unchanged from an archetype are references of the package that defines them.
- A name-map soft edge that the collector does not find is removed only when the collector serialized its name-map entry (as a plain FName, or as a soft reference with another number). An edge whose entry the collector never reached is kept.
- Log: `Game references: refined <package>: <n> soft (<n> added, <n> removed, <n> kept unverified vs name map, <n> unknown).` `unknown` counts soft references to packages that are not in the registry; they get no edge.

## Commands and switch

| Command | Does |
|---|---|
| `Suzie.References <long package name>` | scan result (hard, name-map soft, refined soft), the live registry's package dependency and referencer counts, and the hard closure size |
| `Suzie.References.Refine <long package name>` | loads the package if needed and refines it |
| `Suzie.References.Check <long package name>` | collector against a reflection walk over all property values and data table rows; the walk also counts values inherited from archetypes, so `onlyReflection` > 0 is expected for instances of classes with defaults |
| `Suzie.References.Stats` | scan totals; the packages with the most name-map soft edges and a few with 1 to 10 |

`-SuzieNoGameReferences` disables the scan and the refinement.

## Verification (DBD 10.2.2, 2026-11-24)

- `Suzie.References` hard closure equals `Suzie.AssetLoader.Closure`: `SK_SlushMachineIndoor01_REF` 30, `MI_SlushMachine01` 21 (root included).
- Refinement on 14 packages (data tables with 2 to 524 soft references, anim blueprints, level tile blueprints): collector equal to the reflection walk minus inherited values; the refined set equals the name-map set on all 14 (0 added, 0 removed).
