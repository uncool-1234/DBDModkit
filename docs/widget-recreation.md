# Widget recreation (editable Widget Blueprint from a cooked widget)

A cooked game widget exists only as its generated class (`UWidgetBlueprintGeneratedClass`, for example `WBP_CoreLobby_C`); there is no Widget Blueprint, so it opens as a class-defaults Details tab. **Create Editable Recreation** builds a new, uncooked Widget Blueprint from that class: the widget tree and animations are editable in the Widget Designer, and every variable, dispatcher, event and function of the original is present as an empty stub.

Code: `Suzie-fork\Source\Suzie\Private\WidgetRecreation` (`WidgetRecreation.cpp`: creation, comparison, console commands; `WidgetRecreationMenu.cpp`: context menu).

## Use

Right-click exactly one cooked widget in the Content Browser (type "Compiled Widget Blueprint") and choose **Create Editable Recreation**. A save dialog opens at `/Game/Recreations` with the widget's name without `_C`. The recreation is created, the Content Browser selects it and its editor opens. It is not saved automatically. An existing package at the chosen path is refused with a notification.

The asset registry lists a cooked widget under its class object (`/Path/WBP_X.WBP_X_C`, class `/Script/UMG.WidgetBlueprintGeneratedClass`); the context menu is `ContentBrowser.AssetContextMenu.WidgetBlueprintGeneratedClass`, section `GetAssetActions`. The entry is shown only for assets from cooked packages.

## What the recreation contains

| Original | Recreation |
|---|---|
| Parent class | the same parent class (the original's super class) |
| Widget tree (widgets, slots, properties) | a duplicate of the class's widget tree archetype; widget names unchanged |
| Animations | duplicates; their bindings find widgets by name |
| Implemented interfaces | implemented (interface functions as the stock interface graphs) |
| Variables of the class | member variables of the same name and pin type; flags `Edit`, `BlueprintVisible`, `BlueprintReadOnly`, `DisableEditOnInstance`, `ExposeOnSpawn`, `Transient`, `SaveGame`, `Interp`, `Config` carried over |
| Multicast delegate properties | event dispatchers with the signature's parameters |
| Overrides of parent events | override event nodes in the event graph |
| Overrides of parent functions | override function graphs |
| Custom events (no outputs) | custom event nodes with the same parameters |
| Functions | function graphs with the same inputs, outputs and return value; pure, const, static and access flags |
| Component bound events (`UComponentDelegateBinding`) | bound event nodes, for example "On Clicked (Button_X)" |
| Class defaults | values of the original's class default object, for properties of the same name and type that differ from the parent's defaults (transient and instanced properties excluded) |

All graphs are empty. Widgets whose name equals a property of the parent class are not variables in the recreation (the compiler cannot create a second property of that name); UMG assigns such widgets to the parent's property by name when the widget is initialized (`UWidgetBlueprintGeneratedClass::InitializeWidgetStatic`, `WidgetBlueprintGeneratedClass.cpp`). A cooked parent class carries no `BindWidget` metadata.

Not in the recreation: the original's logic (bytecode), property bindings of widgets (`FDelegateRuntimeBinding`), interface events, and everything cooking strips (comments, categories, tooltips, local variables, designer flags).

## Console commands

- `Suzie.RecreateWidget <source> <destination package> [save]`: creates a recreation (`<source>` as `/Path/WBP_X` or `/Path/WBP_X.WBP_X_C`), compares it with the source, and with `save` saves the package. Logs `Widget recreation '<dest>' from '<source>': parent ...; widgets <n>/<n source>; animations ...; compile <status> errors <n> warnings <n>.` and one `Widget recreation skip` line per member it leaves out.
- `Suzie.CompareWidgetRecreation <source> <destination asset>`: lists members of the source that the recreation lacks (`Missing '<name>' (<kind>)`) and logs `<checked> checked, <missing> missing.` Variables and functions are compared by name and parameter names; bound events by component and delegate.

## Verification

2026-11-26, dev editor: `/DBDUICore/Lobby/WBP_CoreLobby` → 40 of 40 widgets, compile `UpToDate` with 0 errors, 22 members checked, 0 missing; the saved recreation loads in a new editor process with 0 missing and recompiles without errors, and opens in the Widget Designer. A sample of 30 cooked widgets (every 22nd of 671): all compile without errors, 0 missing.
