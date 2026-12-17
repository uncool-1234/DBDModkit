# Cooked Niagara viewer

Cooked Niagara packages carry no editor node graphs, so the Niagara editor cannot open them. With a game profile active, a cooked `NiagaraSystem` or `NiagaraEmitter` (package flags cooked or filtered editor data) opens in a read-only viewer instead (engine, `NiagaraEditor/Private/Toolkits/CookedNiagaraViewerToolkit.*`, `CookedNiagaraViewport.*`; routing in `AssetDefinition_NiagaraSystem.cpp` and `AssetDefinition_NiagaraEmitter.cpp`). Uncooked Niagara assets open the normal editor.

## Tabs

- Preview: a viewport that plays the system in an advanced preview scene (orbit camera, `F` focuses the bounds). The overlay shows active or inactive, the particle count, the CPU and GPU emitter counts and a Restart button. A finished system plays again after one second. About two seconds after the start the viewer logs one line, `LogCookedNiagaraViewer: Preview of '<path>': active=.. particles=.. peak=.. cpuEmitters=.. gpuEmitters=.. assetCpu=.. assetGpu=.. ready=.. valid=..`.
- System: the exposed (user) parameters and the system's properties in a read-only Details panel.
- Emitters: the list of emitter handles (disabled ones marked) with sim target, bounds mode and the Details of each renderer. Opening an emitter object of a cooked system (not an asset of its own) shows this tab alone; a standalone emitter has no preview.

The asset cannot be saved from the viewer.

## Routing

`UAssetEditorSubsystem::OpenEditorForAsset` checks the profile's `[AssetEditors] GenericEditorClass` list before the asset definition's `OpenAssets`; a class in that list never reaches the viewer ([profile-format.md](profile-format.md)).

## GPU emitters

`UNiagaraScript::DidScriptCompilationSucceed(true)` requires a complete shader map for the GPU script. A system with an enabled GPU emitter is therefore not valid for simulation here: its component deactivates at once (`active=0`, no emitter instances) and the overlay says so. Systems with CPU emitters only play (`valid=1`).
