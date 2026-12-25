# Installed build: possible further trims (not implemented)

**Status: nothing on this page is implemented.** The release is built and trimmed as [installed-build-and-publishing.md](installed-build-and-publishing.md) describes. This page lists files the release contains that it could do without, with measured sizes, and what each removal needs before it can ship.

- Measured on release `DBDModkit-5.7.4-20261207`: release folder 27.49 GiB (212,998 files), archive 12.67 GiB. Sizes are GiB (2^30 bytes).
- No build, editor or AutomationTool run has been made with any of these files removed. "Static checks pass" means: the file listing, the release's smoke test log, the jmap, plugin descriptors, `Build.cs` files, the import tables of the editor binaries and the engine source show no use. The publish smoke test is the first real check for every item.
- The per-file data behind the figures (file listings, plugin lists with reasons, scripts) is in `SUBAGENTS\AustereLedger` (local, not in the repository); `REPORT.md` there has the full tables.

## Sizes

| | Release folder | Archive (`-mx=1`) |
|---|---|---|
| Release as built | 27.49 GiB | 12.67 GiB |
| Without the items whose static checks pass | 10.31 GiB | 3.19 GiB |
| Also without the items that need a test | 8.48 GiB | 2.58 GiB |
| Only plugin groups 1 to 6, libraries and programs | 13.03 GiB | 4.35 GiB |

## Items

"Removes" counts each file once, in the order of the rows.

| Item | Removes | State | Where it would go |
|---|---|---|---|
| Unused engine plugins (529 of 784) | 14.67 GiB | static checks pass | trim stage, list supplied by the profile |
| Libraries of other platforms: `.so`, `.so.*`, `.a`, `.dylib` | 1.50 GiB | static checks pass, with one exception (below) | `InstalledEngineFilters.xml` or trim stage |
| Debug builds of third-party libraries | 0.25 GiB | static checks pass | same |
| Catch2 `lib` folder, TextureShare SDK, `.sym`/`.debug`, third-party folders of other platforms | 0.12 GiB | static checks pass | same |
| Unused programs and Live Link Hub | 0.65 GiB | static checks pass; two editor buttons lose their target | `InstalledEngineBuild.xml` |
| Duplicate AutomationTool native libraries | 0.94 GiB | needs one AutomationTool run | filters or trim stage |
| Nine AutomationTool script modules | 0.42 GiB | needs the same run | filters or trim stage |
| Game target (`UnrealGame`) | 0.43 GiB | needs a test; `Package Project` stops working | `build-installed.cmd` |

## Unused engine plugins

A plugin is kept when any of these holds; every other plugin counts as unused:

- the release editor mounts it for the template project (`LogPluginManager: Mounting Engine plugin` lines of the smoke test log, 213 plugins);
- it is enabled by default or by the template;
- one of its modules is a `/Script/<Module>` package of the jmap (94 modules of engine plugins in the 10.3.2 jmap);
- a `Build.cs` or `Target.cs` under `Engine/Source` (outside `Programs`) names it;
- a kept plugin depends on it (descriptor reference, optional ones included, or a module named in a `Build.cs`).

This gives 255 kept and 529 unused plugins. 41 of the kept ones are used by the game and not mounted by the editor (for example `CommonUI`, `GameFeatures`, `ApexDestruction`, `ElectraPlayer`, `OnlineSubsystemSteam`; 0.15 GiB together).

| Group | Plugins | Removes |
|---|---|---|
| 1. MetaHuman (5 plugins; `MetaHumanCharacter` alone is 6.26 GiB) and `TextToSpeech` | 6 | 7.79 GiB |
| 2. Example and test plugins | 30 | 0.67 GiB |
| 3. Film and broadcast plugins | 138 | 1.64 GiB |
| 4. Neural network plugins | 16 | 0.86 GiB |
| 5. Phone, VR and online service plugins | 31 | 0.05 GiB |
| 6. Gameplay plugins the game does not use | 45 | 0.94 GiB |
| 7. Every other unused plugin (`USDCore` 0.83 GiB, `ProceduralVegetationEditor` 0.33 GiB, `NiagaraFluids`, `Water`, `Landmass`, `PCG`, ...) | 263 | 2.73 GiB |

- Groups 1 to 6 take 7.76 GiB of the archive for 11.94 GiB of files: MetaHuman content hardly compresses.
- Group 7 contains authoring tools a project can no longer enable once they are gone: the USD and Datasmith importers, `PCG`, `Water`, `Landmass`, `GeometryScripting`, `AlembicHairImporter`, `MotionWarping`, `PoseSearch`, `LiveLink`, `GameplayAbilities`. None is enabled in the editor, and the game has none of their modules.
- Plugins that look unused by category and must stay: `Paper2D` (`DBDModkitGame.uplugin` requires it), `ApexDestruction`, `SignificanceManager`, `OnlineFramework` and the three plugins it needs, `ElectraPlayer` and its codecs, `HairStrands`, `MovieRenderPipeline`, `DataRegistry` (jmap); `InterchangeTests`, `GooglePAD` and 12 small mobile plugins, `AnimationSharing`, `ArchVisCharacter`, `CharacterAI`, `PlasticSourceControl` (mounted).
- Removing a plugin folder the editor does not mount changes nothing at run time: the plugin manager adds binaries folders and content roots only for enabled plugins. A project can no longer enable such a plugin.
- The list is game specific (it follows the jmap), so it belongs to the profile. Applied in the trim stage, the smoke stage tests exactly what ships. This saves release size only. Build time and raw build size (36.8 GiB, of it 20.2 GiB `.pdb`) shrink only when the plugins are not compiled: `-DisablePlugin=<list>` on the editor compile of `InstalledEngineBuild.xml`, with the list passed in as a BuildGraph option.
- The jmap lists only modules with reflected types that the running game had loaded. A game plugin without such a module does not appear in it.

## Libraries

- `.so`, `.so.*`, `.a`, `.dylib` are Linux, Android and Mac libraries. Exception: `Engine/Binaries/ThirdParty/svn/Win64/iconv/*.so` are 212 Windows files (4 MB) that `UnrealEditor.target` lists as runtime dependencies; they stay.
- Debug builds of third-party libraries (`*_dbg.*`, `*_debug.lib`, `Debug/` folders, `libajantv2d.lib`, `opencv_world455d.lib`, `libsymsd.a`): the `Build.cs` files of the modules that use them pick them only for the Debug configuration, which an installed build does not offer.
- In `InstalledEngineFilters.xml` these are path patterns in `CopyEditorExceptionsWin64`. In the trim stage `*.a` and `*.dylib` work by name; `*.so` needs the svn exception and the `Debug/` folders need a path match.

## Programs

`UnrealInsights`, `UnrealFrontend`, `UnrealMultiUserServer`, `UnrealMultiUserSlateServer`, `BuildPatchTool`, `SwitchboardListener`, `SwitchboardListenerHelper`, `UnrealObjectPtrTool`, `UnrealPackageTool`, `ZenDashboard` and Live Link Hub. Without them the editor's buttons that start Unreal Insights and the Zen Dashboard find no program. Removing their `<Compile>` lines from `InstalledEngineBuild.xml` also saves build time.

## AutomationTool

- All 393 native libraries under `AutomationScripts/.../runtimes/*/native` and `AutomationUtils/.../runtimes/*/native` have a copy of the same name, size and SHA-1 under `AutomationTool/runtimes/<rid>/native`.
- Script modules no remaining script references: `AutomatedPerfTesting`, `CookedEditor`, `CrowdinLocalization`, `ICVFX`, `Insights`, `LiveLinkHub`, `LowLevelTests`, `Mutable`, `SmartlingLocalization`. A script folder and its `Engine/Intermediate/ScriptModules/<name>.Automation.json` go together: an installed AutomationTool fails on a record without its DLL.
- Test both need: `Cook Content` and `Package Project` from the editor of a release without them.

## Game target

- The release keeps 0.45 GiB of the game target: `UnrealGame.exe`, `UnrealGame-Win64-Shipping.exe`, two receipts, generated headers and 2,092 `.precompiled` manifests. The manifests list `.obj` files that the trim removes, so a C++ project's game target cannot link against the release; the game target serves `Package Project` of a content-only project.
- Without it: the command line cook and `Cook Content` keep working (by the engine source; not run), editor targets of C++ projects stay valid, `Package Project` stops with "Missing receipt", and the Shipping entry leaves the packaging configuration menu.
- It is `-set:HostPlatformEditorOnly=true` in `build-installed.cmd` and saves the build of two game configurations (5.45 GiB of the raw build). That switch also stops `CopyWin64Filter` and `CopyWin64Exceptions` from applying: `Engine/Binaries/ThirdParty/Vulkan` (415 MB) and `AppLocalDependencies` (10 MB) drop out, and the C# `bin`/`obj` folders under `Engine/Source/Programs` come in unless the general filter list excludes them.
- Test it needs: `Cook Content`, the command line cook of [cooking.md](cooking.md), and a `<Project>Editor Win64 Development` build of a project with one C++ module.
- [setup-other-machine.md](setup-other-machine.md) and [installed-build-and-publishing.md](installed-build-and-publishing.md) describe the release as containing the game target.

## Files that stay

| Files | Size | Reason |
|---|---|---|
| `OneSkyLocalization`, `XLocLocalization` script modules | 0.16 GiB | `Gauntlet.Automation` references both, `Turnkey.Automation` references Gauntlet, and the editor runs Turnkey |
| AutomationTool scripts of other platforms, Gauntlet | 0.61 GiB | same chain: Turnkey, Gauntlet, Android, IOS |
| `.natvis`, `.natstepfilter`, `.natjmc` | 1.4 MB | UBT passes them to the linker of dependent modules; a project module would miss a link input |
| `d3d12SDKLayers.dll`, Level Zero layer DLLs | 13 MB | listed in `UnrealEditor.target` |
| DebugGame editor | 2 MB | a C++ project runs the DebugGame Editor configuration with it |
| Engine support for other platforms (`Engine/Config/<Platform>`, `Engine/Binaries/Win64/Android`, platform `Build.cs` files) | 32 MB | listed in `UnrealEditor.target` or read by UBT |

## Archive compression level

Independent of the items above. The archive stage uses `7z -mx=1`. On a sample of every eighth file, `-mx=5` gives an archive 21 % smaller and `-mx=9` one 27 % smaller, for about 25 minutes of compression instead of 3 at `-mx=9`.
