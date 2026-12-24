# Third party notices

The plugin is under the MIT license of the repository, except for the parts below.

## CUE4Parse

- Source: https://github.com/FabianFG/CUE4Parse, `CUE4Parse/GameTypes/DBD/Objects/ProceduralMaps`
- Copyright (c) 2026 FabianFG
- License: Apache License, Version 2.0 ([LICENSE-APACHE-2.0.txt](LICENSE-APACHE-2.0.txt))
- Used in the module `DBDModkitGameEditor`, folder `Source/DBDModkitGameEditor/Private`:
  - `ProceduralTileLayout.cpp`, `ProceduralTileLayout.h`: tile selection and escape doors
  - `ProceduralElementLayout.cpp`, `ProceduralElementLayout.h`: borders, variations, quadrant pieces, basement, randomizers, gameplay elements, edge objects, generator rules
  - `ProceduralClassReader.cpp`: borders, randomizer spawners and generator reactions read from Blueprint scripts
- Changes: these files are a port from C# to C++ on Unreal Engine types. They read loaded classes and not cooked packages, relax the tile rules for a cell without a match, use the elements of content spawners and not their preview class, and place element types the original has no pass for.

The attributions in CUE4Parse's `NOTICE` file concern other parts of that library, none of which is used here.
