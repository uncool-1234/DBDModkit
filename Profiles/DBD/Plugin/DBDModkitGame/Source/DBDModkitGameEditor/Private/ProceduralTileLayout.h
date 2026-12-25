// Partly derived from CUE4Parse (Apache License, Version 2.0): see THIRD_PARTY_NOTICES.md in the plugin folder.

#pragma once

#include "CoreMinimal.h"
#include "Math/RandomStream.h"

// Tile layout of a procedural map: the tile class, anchor cell and orientation of every cell of the tilemap. Works on plain data only.
namespace ProceduralLayout
{
	// Enum values of the game (jmap enums EDensity, EPathType). A layer index k holds the value k+1 of its enum. Tile type values are read by name (ReadTileTypes).
	constexpr int32 TileTypeNone = 0;
	constexpr int32 DensityUnspecified = 0;
	constexpr int32 DensityEmpty = 4;
	constexpr int32 PathNone = 0;
	constexpr int32 PathCrossroads = 4;

	// Stream index of the tile selection in DBD's layout code. A stream of index i starts after i * 200 advances of the seed.
	constexpr int32 TileSelectionStream = 4;
	// Stream of the turns of single tiles without a path or with crossroads. The generator's own: no pass of CUE4Parse's list draws from it.
	constexpr int32 TileRotationStream = 100;

	// Paper2D flip flags as the game indexes them: horizontal 4, vertical 2, diagonal 1.
	constexpr int32 FlagDiagonal = 1;
	constexpr int32 FlagVertical = 2;
	constexpr int32 FlagHorizontal = 4;
	constexpr int32 QuarterTurnFlags = FlagVertical | FlagDiagonal;

	struct FTileTypes
	{
		int32 Blocker = TileTypeNone;
		int32 Any = TileTypeNone;
		int32 Building = TileTypeNone;
	};

	struct FCellData
	{
		bool bValid = false;
		int32 Type = 0;
		int32 Number = 0;
		int32 Density = 0;    // 0 when Unspecified or Empty; used by the relaxation stages
		int32 RawDensity = 0; // jmap value of the Types layer tile, 0 when the cell has none
		int32 Path = 0;       // EPathType value, 0 when none
		int32 Flags = 0;      // flip flags of the Base tile, overwritten by the Paths tile when the cell has a path
		int32 Tag = 0;        // ETileVariation value of the Tags layer, 0 when none
		int32 QuadrantRotation = 0; // tile of the sixth layer plus one: 1 to 4 force the yaw 0, 180, 270 or 90 of a room, 0 when none
	};

	struct FTileEntry
	{
		UClass* Class = nullptr;
		FString Name;
		FString AssetPath;
		int32 Type = 0;
		int32 Number = 0;
		int32 Density = 0;    // 0 when Unspecified or Empty; used by the relaxation stages
		int32 RawDensity = 0; // jmap value
		int32 Path = 0;
		int32 Width = 1;
		int32 Height = 1;
		int32 MaximumCount = 0;
		int32 MinimumSpacing = 0;
		double Weight = 1.0;
		bool bReplacement = false;
		bool bEscape = false;
	};

	// A tile at an anchor cell with flags. The footprint is the tile's size, swapped when the diagonal flag is set.
	struct FPlacement
	{
		int32 TileIndex = 0;
		int32 X = 0;
		int32 Y = 0;
		int32 Flags = 0;
		int32 BlockWidth = 1;
		int32 BlockHeight = 1;
	};

	struct FTileLayout
	{
		TArray<FPlacement> Placements;
		TArray<FIntPoint> UnresolvedCells;
		int32 CoveredCount = 0;
		int32 ExactCount = 0;
		int32 RelaxedDropDensity = 0;
		int32 RelaxedDropPath = 0;
		int32 RelaxedTypeNumber = 0;
	};

	// Stream of the game's layout code: the seed advanced StreamIndex * 200 times (DBD's stream initialization).
	FRandomStream MakeProceduralStream(int32 Seed, int32 StreamIndex);

	// Yaw of a placement from its flags: none 0, horizontal+diagonal 90, horizontal+vertical 180, vertical+diagonal 270. Other combinations give 0 and return false.
	bool YawFromFlags(int32 Flags, int32& OutYaw);

	// World position of the centre of a block of cells. CellOrigin is the centre of cell (0, 0).
	inline FVector2D GetBlockCentre(const FVector2D& CellOrigin, const FVector2D& TileSize, int32 X, int32 Y, int32 BlockWidth, int32 BlockHeight)
	{
		return FVector2D(CellOrigin.X + (X + (BlockWidth - 1) * 0.5) * TileSize.X, CellOrigin.Y + (Y + (BlockHeight - 1) * 0.5) * TileSize.Y);
	}

	// Lays out all cells, then the escape doors. Catalogue is sorted by asset path (ordinal).
	// bTurnTiles gives a random quarter turn to each 1x1 tile that is no escape tile, on a cell without flags, without path or with Crossroads, that is not a Blocker.
	FTileLayout BuildTileLayout(const TArray<FTileEntry>& Catalogue, const TArray<FCellData>& Cells, int32 MapWidth, int32 MapHeight, const FTileTypes& Types, int32 Seed, int32 EscapeDoorCount, bool bTurnTiles = true);
}
