# Asset Loader (game asset filter)

The editor can hide game packages, so that a project asset can take a game asset's path. The common case: a material instance parented to a game material, saved at the path of a game material instance, replaces that instance for every mesh that uses it.

The engine reads a package filter once at startup; the Suzie Asset Loader window writes it. A change takes effect at the next editor start.

## Window

Toolbar button **Asset Loader** (level editor toolbar, User section; the tooltip shows the current mode and package count), or `Suzie.AssetLoader.Open`. Modal window "Choose assets to load":

| Mode | Loads | Left list ("Game assets") | Right list |
|---|---|---|---|
| All | every game asset | disabled | "Will load": every game asset |
| Only selected | the checked assets, plus their dependencies when **Load dependencies** is on | checkboxes | "Will load": the checked assets (dependencies are added at Apply and not listed) |
| All except selected | every game asset except the checked ones | checkboxes | "Will not load" |
| None | no game assets | disabled | "No game assets will load" |

- The left list holds every package of the game's premade asset registry (Name, Path, Type columns, search on name or path). Space or the context menu toggles the checks of the selected rows. The right list has a remove button per row and its own search. Counts read "M of N items" while a search is active.
- **Load dependencies** applies to Only selected; it is disabled in the other modes.
- **Mount non-vanilla pakchunks** (off by default, every mode): also mount containers in the game's Paks folder that are not the game's own, such as installed mods ([Containers](#containers)). Disabled when the profile has no vanilla list.
- Apply is disabled in Only selected with nothing checked (tooltip: "Select at least one asset, or choose None.").
- Apply writes both files below. When the result differs from the filter the editor started with, a prompt offers to restart; the restart goes through the editor's own restart (unsaved packages are offered for saving, the command line is kept).
- The window reads its own copy of the premade registry, so hidden packages stay listed and can be selected again.

## Dependencies

The cooked premade registry carries no dependency data. A package's dependencies are the imported packages of its package store entry (every package the loader must load first: parent materials, textures, material functions, parameter collections), followed recursively. The window reads them past the filter (`Modkit::FPackageFilterBypassScope`), so the closure is the same whatever filter is active. Example (DBD 10.2.2): `SK_SlushMachineIndoor01_REF` resolves to 30 packages, its material instance `MI_SlushMachine01` to 21. `Suzie.AssetLoader.Closure <long package name>` prints a closure (size and the first 20 members). The same imports are the hard edges of the Reference Viewer ([references.md](references.md)).

## Files (`<Project>\ModkitData`)

`AssetFilter.txt` is what the engine reads. Absent file = all packages visible.

```
; comments start with ; or #
Mode=AllowList          ; first non-comment line: Off, AllowList or DenyList
MountNonVanillaContainers=false   ; optional; default false
/Game/Materials/Masters/Deprecated_Basic/M_Basic_Emmisive
/Game/Textures/Props/Misc/T_SlushMachine01_BC
```

- AllowList: only the listed packages are visible. DenyList: the listed packages are hidden. Off: no filtering.
- `MountNonVanillaContainers=true|false` is read even with `-ModkitAllAssets` ([Containers](#containers)).
- One long package name per line; other lines are skipped with a warning. A missing or unknown `Mode` line means Off.
- Written by the window as: All → `Mode=Off`; None → `Mode=AllowList` with no lines; Only selected → `Mode=AllowList` with the checked packages (and their dependency closure when Load dependencies is on); All except selected → `Mode=DenyList` with the checked packages.

`AssetLoader.json` keeps the window's state (the engine does not read it):

```json
{ "mode": "OnlySelected", "load_dependencies": true, "mount_non_vanilla_containers": false, "selected": ["/Game/..."] }
```

`mode` is `All`, `OnlySelected`, `AllExceptSelected` or `None`. Without this file the window takes its initial state from `AssetFilter.txt`.

## Engine behaviour

The filter is read in `Misc/ModkitCore.cpp` while the modkit state is built, before the first container is mounted; afterwards it is read only and lock free. Log line: `Modkit: package filter '<file>': mode <Mode>, <n> packages listed.` A hidden package:

- is reported absent by the IoStore dispatcher (`DoesChunkExist` for its export bundle chunk), so `FPackageName::DoesPackageExist` is false and a loose project package at that path is used instead;
- has no package store entry (`FFilePackageStoreBackend::GetPackageStoreEntry` returns Missing);
- is removed from the premade asset registry after it is loaded (log: `Modkit: package filter removed <n> of <m> packages from the premade asset registry.`), so the Content Browser does not show it.

A visible package that imports a hidden one loads with that import null, unless a project asset exists at the hidden path.

Switches: `-ModkitAssetFilter=<file>` reads another filter file; `-ModkitAllAssets` ignores the filter (escape hatch when a filter hides too much). `Suzie.AssetFilter [<package>...]` prints the active filter and, per package, whether it is hidden, in the live registry, found by `DoesPackageExist`, and loaded from IoStore or as an uncooked file.

## Conflict check

In the editor (not in commandlets), Suzie checks the project content once startup completes. Every `.uasset`/`.umap` under `<Project>\Content` and `<Project>\Plugins` that maps to a package path is looked up in the mounted containers, with the filter applied:

- **Package conflict:** a project package at the path of a visible game package. The editor loads the project package (loose files take precedence in the editor), while a cook records the path as base game and keeps the game package. Fix: hide the game package (All except selected) so the project package becomes its replacement, or move the project asset. A project package at the path of a hidden game package is a replacement, not a conflict.
- **Mount conflict:** an enabled plugin with content that has the name of a game plugin. It takes the mount point `/<Name>/`, so the game plugin's root is not mapped to the project and project files placed for it are not packages (they are not counted).

Log: `Asset Loader: checked <n> project packages in <s> s, <n> conflict with visible game packages, <n> project plugins take a game plugin's mount point.`, then one warning per conflict (at most 100 package lines). In an interactive editor the conflicts also go to the message log page **Asset Loader** with a notification, and a modal dialog "Asset Loader" shows the counts. `Suzie.AssetLoader.Conflicts` runs the check again and writes to the log only. Folders named `Binaries`, `Intermediate`, `Saved`, `Source`, `Config`, `Resources`, `Shaders`, `Tools`, `ThirdParty` or starting with `.` are not searched.

## Mounted asset stripe

In the editor (not in commandlets), the Content Browser draws a caution stripe (the brush of "Development Only" Blueprint nodes, `Graph.Node.DevelopmentBanner`) behind the type label of every asset served by the mounted containers: in the tile view behind the type text under the name, across the full card width (also when the type text is hidden); in the list and column views behind the Type cell. An asset gets the stripe when its package is visible in the containers (the package filter applies) and no `.uasset` or `.umap` file exists at the package's path on disk (`<Project>/Content`, the project plugin folders of the game plugin roots, engine content). A project package that replaces a hidden game package, a project package at the path of a visible game package (a package conflict; the editor loads the project file) and engine content therefore have no stripe.

Suzie (`AssetLoader/MountedAssetCue.cpp`) binds the engine's `UE::ContentBrowser::OnGetAssetTypeBackground()` (`ContentBrowser/Public/AssetViewTypeBackground.h`) and caches the answer per package; the cache is cleared when the asset registry adds, removes or renames an asset and when a package is saved. The loose file test reads the physical file system, so files inside the game's `.pak` files do not count. `Suzie.MountedAssetCue [<package>...]` prints whether the hook is bound and, per package, the container result, the loose file and whether the stripe shows.

## Containers

The engine mounts only the game's own containers from the game's Paks folder and its subfolders; installed mods stay unmounted unless `MountNonVanillaContainers=true` or `-ModkitAllContainers`. `global.utoc` and containers outside the game's Paks folder are never filtered.

- The game's own containers come from the chunk table the game ships (DBD: `Config/DefaultDBDChunking.ini` in `pakchunk4-Windows.pak`), named by the profile's `[Containers]` keys `ChunkTableContainer`, `ChunkTableFile`, `ChunkTableSection` and `ChunkContainerName` ([profile-format.md](profile-format.md)). The engine mounts `ChunkTableContainer` first, reads every `PakId` of the section's `+PakDefinitions=` lines and its `LeftoverPakId`, and then mounts a container only when its name matches `ChunkContainerName` (`pakchunk<n>-Windows`) with `<n>` among those ids. Any other name is not the game's own. The table follows the installed game, so a game update needs no profile change. While non-vanilla containers are mounted, the table is not read.
- The table does not list every chunk the cooker assigns: DBD 10.3.1 ships chunk 4122 (the Liminal realm) without a table entry. When the profile names `[Containers] ChunkRegistryContainer` and the table alone would reject a container, the engine also reads the premade asset registry (`[AssetRegistry] PakPath`, in that container) and adds every chunk id of its assets to the game's own ids. The registry is read straight from its serialization (name batch and tag store skipped, asset records walked for their chunk ids; fixed tag store format only), without building an asset registry state. When every container in the Paks folder is already named by the table, the registry is not read.
- When the table cannot be read, the profile's `[Containers] VanillaList` (a file of container base names) is used if it has one; otherwise every container is mounted.
- Log lines: `Modkit: mounted <pak> first for the chunk table.`, `Modkit: chunk table '<file>' from <container>: <n> chunk ids.` (DBD 10.3.1: 338), or a warning `Modkit: chunk table ... could not be read ...` with the fallback; `Modkit: chunk registry '<file>' from <container>: <n> chunk ids of <m> assets, <k> not in the chunk table (read <r> ms, parse <p> ms).` (or a warning that it could not be read, after which only the table counts); per skipped file `Modkit: skipping non-vanilla container <file>.` and a summary with the count.

## Replacing a game material instance

1. Asset Loader: All except selected, check the game material instance, Apply, restart.
2. Create a Material Instance at the same path (folder and name), parent it to the game material, change parameters, save.
3. Meshes that use the game instance now load yours. Cook the replacement with the filter still active ([cooking.md](cooking.md)) and package it with the mod.
