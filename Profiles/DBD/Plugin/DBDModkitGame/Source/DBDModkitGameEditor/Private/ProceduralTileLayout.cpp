// The exact candidate rules, the weighted choice and the escape doors are a C++ port of the ProceduralMaps layout code of CUE4Parse
// (https://github.com/FabianFG/CUE4Parse, CUE4Parse/GameTypes/DBD/Objects/ProceduralMaps), Copyright (c) 2026 FabianFG,
// licensed under the Apache License, Version 2.0 (LICENSE-APACHE-2.0.txt in the plugin folder).
// Changed from the original: rewritten in C++, with relaxation stages for a cell without a match. See THIRD_PARTY_NOTICES.md in the plugin folder.

#include "ProceduralTileLayout.h"

#include "Algo/StableSort.h"

namespace ProceduralLayout
{
namespace
{
	// Relaxation stages of the candidate filter, tried after the exact rules find no candidate, in this order.
	enum class EStage : int32
	{
		DropDensity,  // Type, Number, Path
		DropPath,     // Type, Number, Density
		TypeNumber,   // Type, Number
	};

	bool HasUsableWeight(const FTileEntry& Tile)
	{
		return FMath::IsFinite(Tile.Weight) && Tile.Weight > 0.0;
	}

	bool CellMatchesDensity(int32 CellRawDensity, int32 TileRawDensity)
	{
		return CellRawDensity == DensityUnspecified || TileRawDensity == DensityUnspecified || CellRawDensity == TileRawDensity;
	}

	FPlacement MakePlacement(const TArray<FTileEntry>& Catalogue, int32 TileIndex, int32 X, int32 Y, int32 Flags)
	{
		const FTileEntry& Tile = Catalogue[TileIndex];
		FPlacement Placement;
		Placement.TileIndex = TileIndex;
		Placement.X = X;
		Placement.Y = Y;
		Placement.Flags = Flags;
		const bool bSwapped = (Flags & FlagDiagonal) != 0;
		Placement.BlockWidth = bSwapped ? Tile.Height : Tile.Width;
		Placement.BlockHeight = bSwapped ? Tile.Width : Tile.Height;
		return Placement;
	}

	int32 CountPlacements(const TArray<FPlacement>& Placements, int32 TileIndex)
	{
		int32 Count = 0;
		for (const FPlacement& Placement : Placements)
		{
			Count += Placement.TileIndex == TileIndex ? 1 : 0;
		}
		return Count;
	}

	int32 ChebyshevDistance(int32 AX, int32 AY, int32 BX, int32 BY)
	{
		return FMath::Max(FMath::Abs(AX - BX), FMath::Abs(AY - BY));
	}

	// Type of the relaxation filter: Any on either side matches.
	bool LegacyTypeMatches(int32 CellType, int32 TileType, const FTileTypes& Types)
	{
		return CellType == Types.Any || TileType == Types.Any || CellType == TileType;
	}

	bool StageUsesDensity(EStage Stage)
	{
		return Stage == EStage::DropPath;
	}

	bool StageUsesPath(EStage Stage)
	{
		return Stage == EStage::DropDensity;
	}

	// Footprint inside the map, every covered cell unoccupied with the same Type and Number as the anchor.
	bool BlockFits(const TArray<FCellData>& Cells, const TArray<uint8>& Covered, int32 MapWidth, int32 MapHeight, int32 X, int32 Y, int32 BlockWidth, int32 BlockHeight)
	{
		if (X + BlockWidth > MapWidth || Y + BlockHeight > MapHeight)
		{
			return false;
		}
		const FCellData& Anchor = Cells[Y * MapWidth + X];
		for (int32 DY = 0; DY < BlockHeight; ++DY)
		{
			for (int32 DX = 0; DX < BlockWidth; ++DX)
			{
				const int32 Index = (Y + DY) * MapWidth + (X + DX);
				const FCellData& Cell = Cells[Index];
				if (!Cell.bValid || Covered[Index] || Cell.Type != Anchor.Type || Cell.Number != Anchor.Number)
				{
					return false;
				}
			}
		}
		return true;
	}

	// Candidates of a relaxation stage: the cell's flags, and the quarter turn for rectangular tiles.
	TArray<FPlacement> CollectLegacyCandidates(const TArray<FTileEntry>& Catalogue, const TArray<FCellData>& Cells, const TArray<uint8>& Covered, int32 MapWidth, int32 MapHeight, int32 X, int32 Y, EStage Stage, const FTileTypes& Types)
	{
		TArray<FPlacement> Candidates;
		const FCellData& Cell = Cells[Y * MapWidth + X];
		const bool bUseDensity = StageUsesDensity(Stage);
		const bool bUsePath = StageUsesPath(Stage);
		for (int32 TileIndex = 0; TileIndex < Catalogue.Num(); ++TileIndex)
		{
			const FTileEntry& Tile = Catalogue[TileIndex];
			if (!HasUsableWeight(Tile) || !LegacyTypeMatches(Cell.Type, Tile.Type, Types) || Tile.Number != Cell.Number)
			{
				continue;
			}
			if (bUseDensity && Cell.Density != 0 && Tile.Density != 0 && Tile.Density != Cell.Density)
			{
				continue;
			}
			if (bUsePath && Cell.Path != 0 && Tile.Path != Cell.Path)
			{
				continue;
			}
			const FPlacement Oriented = MakePlacement(Catalogue, TileIndex, X, Y, Cell.Flags);
			if (BlockFits(Cells, Covered, MapWidth, MapHeight, X, Y, Oriented.BlockWidth, Oriented.BlockHeight))
			{
				Candidates.Add(Oriented);
			}
			if (Tile.Width != Tile.Height)
			{
				const FPlacement Turned = MakePlacement(Catalogue, TileIndex, X, Y, QuarterTurnFlags);
				if (BlockFits(Cells, Covered, MapWidth, MapHeight, X, Y, Turned.BlockWidth, Turned.BlockHeight))
				{
					Candidates.Add(Turned);
				}
			}
		}
		return Candidates;
	}

	// Escape door flags of a Blocker cell at the border: the open side faces out. False for other cells.
	bool TryGetEscapeFlags(const TArray<FCellData>& Cells, int32 MapWidth, int32 MapHeight, int32 X, int32 Y, const FTileTypes& Types, int32& OutFlags)
	{
		auto TypeAt = [&Cells, MapWidth, MapHeight](int32 CellX, int32 CellY) -> int32
		{
			return CellX >= 0 && CellX < MapWidth && CellY >= 0 && CellY < MapHeight ? Cells[CellY * MapWidth + CellX].Type : TileTypeNone;
		};
		const int32 Blocker = Types.Blocker;
		const int32 Left = TypeAt(X - 1, Y);
		const int32 Right = TypeAt(X + 1, Y);
		const int32 Up = TypeAt(X, Y - 1);
		const int32 Down = TypeAt(X, Y + 1);

		OutFlags = 0;
		if (Left == Blocker && Right == Blocker)
		{
			if (Down > Blocker && Up == TileTypeNone)
			{
				return true;
			}
			if (Up > Blocker && Down == TileTypeNone)
			{
				OutFlags = FlagHorizontal | FlagVertical;
				return true;
			}
		}
		else if (Up == Blocker && Down == Blocker)
		{
			if (Right > Blocker && Left == TileTypeNone)
			{
				OutFlags = FlagVertical | FlagDiagonal;
				return true;
			}
			if (Left > Blocker && Right == TileTypeNone)
			{
				OutFlags = FlagHorizontal | FlagDiagonal;
				return true;
			}
		}
		return false;
	}

	// The footprint covers a cell whose escape door flags are the placement's flags.
	bool EscapeCanSpawn(const TArray<FCellData>& Cells, int32 MapWidth, int32 MapHeight, const FPlacement& Placement, const FTileTypes& Types)
	{
		if (Placement.X + Placement.BlockWidth > MapWidth || Placement.Y + Placement.BlockHeight > MapHeight)
		{
			return false;
		}
		for (int32 Y = Placement.Y; Y < Placement.Y + Placement.BlockHeight; ++Y)
		{
			for (int32 X = Placement.X; X < Placement.X + Placement.BlockWidth; ++X)
			{
				int32 Flags = 0;
				if (TryGetEscapeFlags(Cells, MapWidth, MapHeight, X, Y, Types, Flags) && Flags == Placement.Flags)
				{
					return true;
				}
			}
		}
		return false;
	}

	// Footprint inside the map, every covered cell unoccupied and with the anchor's Type, Path, Number and Flags, and a density the tile matches.
	bool CanPlace(const TArray<FCellData>& Cells, const TArray<uint8>& Covered, int32 MapWidth, int32 MapHeight, const FPlacement& Placement, const FTileEntry& Tile)
	{
		if (Placement.X + Placement.BlockWidth > MapWidth || Placement.Y + Placement.BlockHeight > MapHeight)
		{
			return false;
		}
		const FCellData& Anchor = Cells[Placement.Y * MapWidth + Placement.X];
		for (int32 Y = Placement.Y; Y < Placement.Y + Placement.BlockHeight; ++Y)
		{
			for (int32 X = Placement.X; X < Placement.X + Placement.BlockWidth; ++X)
			{
				const int32 Index = Y * MapWidth + X;
				const FCellData& Cell = Cells[Index];
				if (Covered[Index] || !Cell.bValid || Cell.Type != Anchor.Type || !CellMatchesDensity(Cell.RawDensity, Tile.RawDensity) || Cell.Path != Anchor.Path || Cell.Number != Anchor.Number || Cell.Flags != Anchor.Flags)
				{
					return false;
				}
			}
		}
		return true;
	}

	// Candidates of the exact rules for cell (X, Y), in catalogue order.
	TArray<FPlacement> CollectExactCandidates(const TArray<FTileEntry>& Catalogue, const TArray<FCellData>& Cells, const TArray<uint8>& Covered, int32 MapWidth, int32 MapHeight, int32 X, int32 Y, const FTileTypes& Types)
	{
		TArray<FPlacement> Candidates;
		const FCellData& Cell = Cells[Y * MapWidth + X];
		for (int32 TileIndex = 0; TileIndex < Catalogue.Num(); ++TileIndex)
		{
			const FTileEntry& Tile = Catalogue[TileIndex];
			if (Tile.bEscape && (Tile.Path == PathNone || Tile.Number == 0))
			{
				continue;
			}
			if (!HasUsableWeight(Tile))
			{
				continue;
			}
			if (Cell.Type != Types.Any && Tile.Type != Cell.Type)
			{
				continue;
			}
			if (!CellMatchesDensity(Cell.RawDensity, Tile.RawDensity))
			{
				continue;
			}
			if (Cell.Number != 0 && Tile.Number != Cell.Number)
			{
				continue;
			}
			if (Tile.Path != Cell.Path)
			{
				continue;
			}

			if (Tile.bEscape)
			{
				for (const int32 Flags : { 0, FlagHorizontal | FlagVertical, FlagVertical | FlagDiagonal, FlagHorizontal | FlagDiagonal })
				{
					const FPlacement Escape = MakePlacement(Catalogue, TileIndex, X, Y, Flags);
					if (EscapeCanSpawn(Cells, MapWidth, MapHeight, Escape, Types) && CanPlace(Cells, Covered, MapWidth, MapHeight, Escape, Tile))
					{
						Candidates.Add(Escape);
					}
				}
				continue;
			}

			const FPlacement Placement = MakePlacement(Catalogue, TileIndex, X, Y, Cell.Flags);
			if (CanPlace(Cells, Covered, MapWidth, MapHeight, Placement, Tile))
			{
				Candidates.Add(Placement);
			}
			// A rectangular tile without path or flags can also lie across the other axis.
			if (Cell.Path != PathNone || Cell.Flags != 0 || Tile.Width == Tile.Height)
			{
				continue;
			}
			const FPlacement Turned = MakePlacement(Catalogue, TileIndex, X, Y, QuarterTurnFlags);
			if (CanPlace(Cells, Covered, MapWidth, MapHeight, Turned, Tile))
			{
				Candidates.Add(Turned);
			}
		}
		return Candidates;
	}

	// Priority of a candidate, smaller is preferred: larger footprint first, then the tiles not escape, not replacement, below MaximumCount and spaced.
	int64 PriorityKey(const FPlacement& Candidate, const TArray<FTileEntry>& Catalogue, const TArray<FPlacement>& Placements)
	{
		const FTileEntry& Tile = Catalogue[Candidate.TileIndex];
		const bool bReached = Tile.MaximumCount > 0 && CountPlacements(Placements, Candidate.TileIndex) >= Tile.MaximumCount;
		bool bViolatesSpacing = false;
		for (const FPlacement& Previous : Placements)
		{
			if (Previous.TileIndex == Candidate.TileIndex && ChebyshevDistance(Previous.X, Previous.Y, Candidate.X, Candidate.Y) <= Tile.MinimumSpacing)
			{
				bViolatesSpacing = true;
				break;
			}
		}
		const int64 Bits = (Tile.bEscape ? 8 : 0) | (Tile.bReplacement ? 4 : 0) | (bReached ? 2 : 0) | (bViolatesSpacing ? 1 : 0);
		return -static_cast<int64>(Candidate.BlockWidth) * Candidate.BlockHeight * 16 + Bits;
	}

	// Index of the weighted pick among the candidates: one draw of the stream scaled to the total weight; the last candidate when the roll passes them all.
	int32 WeightedIndex(const TArray<FPlacement>& Candidates, const TArray<FTileEntry>& Catalogue, FRandomStream& Stream)
	{
		double Total = 0.0;
		for (const FPlacement& Candidate : Candidates)
		{
			Total += Catalogue[Candidate.TileIndex].Weight;
		}
		double Remaining = static_cast<double>(Stream.GetFraction()) * Total;
		for (int32 Index = 0; Index < Candidates.Num(); ++Index)
		{
			const double Weight = Catalogue[Candidates[Index].TileIndex].Weight;
			if (Remaining < Weight)
			{
				return Index;
			}
			Remaining -= Weight;
		}
		return Candidates.Num() - 1;
	}

	// Picks one candidate of the best priority group, ordered by asset path (ordinal), with a weighted draw. Candidates must not be empty.
	FPlacement ChooseCandidate(const TArray<FPlacement>& Candidates, const TArray<FTileEntry>& Catalogue, const TArray<FPlacement>& Placements, FRandomStream& Stream)
	{
		TArray<int64> Keys;
		Keys.Reserve(Candidates.Num());
		int64 BestKey = 0;
		for (int32 Index = 0; Index < Candidates.Num(); ++Index)
		{
			Keys.Add(PriorityKey(Candidates[Index], Catalogue, Placements));
			if (Index == 0 || Keys[Index] < BestKey)
			{
				BestKey = Keys[Index];
			}
		}
		TArray<FPlacement> Group;
		for (int32 Index = 0; Index < Candidates.Num(); ++Index)
		{
			if (Keys[Index] == BestKey)
			{
				Group.Add(Candidates[Index]);
			}
		}
		Algo::StableSort(Group, [&Catalogue](const FPlacement& A, const FPlacement& B)
		{
			return FCString::Strcmp(*Catalogue[A.TileIndex].AssetPath, *Catalogue[B.TileIndex].AssetPath) < 0;
		});
		return Group[WeightedIndex(Group, Catalogue, Stream)];
	}

	struct FResolution
	{
		TArray<FPlacement> Candidates;
		bool bExact = false;
		EStage Stage = EStage::DropDensity;
	};

	// Exact candidates of the cell; when there are none, the first relaxation stage of the legacy filter that has one.
	FResolution ResolveCell(const TArray<FTileEntry>& Catalogue, const TArray<FCellData>& Cells, const TArray<uint8>& Covered, int32 MapWidth, int32 MapHeight, int32 X, int32 Y, const FTileTypes& Types)
	{
		FResolution Resolution;
		Resolution.Candidates = CollectExactCandidates(Catalogue, Cells, Covered, MapWidth, MapHeight, X, Y, Types);
		if (!Resolution.Candidates.IsEmpty())
		{
			Resolution.bExact = true;
			return Resolution;
		}
		for (int32 StageIndex = 0; StageIndex < 3; ++StageIndex)
		{
			const EStage Stage = static_cast<EStage>(StageIndex);
			Resolution.Candidates = CollectLegacyCandidates(Catalogue, Cells, Covered, MapWidth, MapHeight, X, Y, Stage, Types);
			if (!Resolution.Candidates.IsEmpty())
			{
				Resolution.Stage = Stage;
				break;
			}
		}
		return Resolution;
	}

	// Replaces regular placements by multi-cell escape tiles while escape doors are missing.
	void ReplaceForEscapes(const TArray<FTileEntry>& Catalogue, const TArray<FCellData>& Cells, int32 MapWidth, int32 MapHeight, int32 Missing, const FTileTypes& Types, TArray<FPlacement>& Placements, FRandomStream& Stream)
	{
		for (int32 Index = 0; Index < Placements.Num() && Missing > 0; ++Index)
		{
			const FPlacement Current = Placements[Index];
			const FTileEntry& CurrentTile = Catalogue[Current.TileIndex];
			if (CurrentTile.bEscape)
			{
				continue;
			}
			const FCellData& Anchor = Cells[Current.Y * MapWidth + Current.X];
			TArray<FPlacement> Replacements;
			for (int32 TileIndex = 0; TileIndex < Catalogue.Num(); ++TileIndex)
			{
				const FTileEntry& Tile = Catalogue[TileIndex];
				if (!Tile.bEscape || Tile.Width * Tile.Height <= 1 || Tile.Type != CurrentTile.Type || Tile.Path != CurrentTile.Path || Tile.Number != CurrentTile.Number)
				{
					continue;
				}
				if (!CellMatchesDensity(Anchor.RawDensity, Tile.RawDensity) || !HasUsableWeight(Tile))
				{
					continue;
				}
				if (Tile.MaximumCount > 0 && CountPlacements(Placements, TileIndex) >= Tile.MaximumCount)
				{
					continue;
				}
				const FPlacement Candidate = MakePlacement(Catalogue, TileIndex, Current.X, Current.Y, Current.Flags);
				if (Candidate.BlockWidth == Current.BlockWidth && Candidate.BlockHeight == Current.BlockHeight && EscapeCanSpawn(Cells, MapWidth, MapHeight, Candidate, Types))
				{
					Replacements.Add(Candidate);
				}
			}
			if (Replacements.IsEmpty())
			{
				continue;
			}
			Algo::StableSort(Replacements, [&Catalogue](const FPlacement& A, const FPlacement& B)
			{
				return FCString::Strcmp(*Catalogue[A.TileIndex].AssetPath, *Catalogue[B.TileIndex].AssetPath) < 0;
			});
			Placements[Index] = Replacements[WeightedIndex(Replacements, Catalogue, Stream)];
			--Missing;
		}
	}

	// Escape doors on Blocker cells. Existing holds the escape placements already made.
	TArray<FPlacement> PlaceEscapeDoors(const TArray<FTileEntry>& Catalogue, const TArray<FCellData>& Cells, int32 MapWidth, int32 MapHeight, const TArray<FPlacement>& Existing, int32 Count, const FTileTypes& Types, FRandomStream& Stream)
	{
		TArray<FPlacement> Result;
		if (Count <= 0)
		{
			return Result;
		}
		TArray<int32> EscapeTiles;
		for (int32 TileIndex = 0; TileIndex < Catalogue.Num(); ++TileIndex)
		{
			const FTileEntry& Tile = Catalogue[TileIndex];
			if (Tile.bEscape && Tile.Width == 1 && Tile.Height == 1 && HasUsableWeight(Tile))
			{
				EscapeTiles.Add(TileIndex);
			}
		}
		EscapeTiles.Sort([&Catalogue](int32 A, int32 B)
		{
			return FCString::Strcmp(*Catalogue[A].AssetPath, *Catalogue[B].AssetPath) < 0;
		});

		TArray<FPlacement> Candidates;
		for (int32 Y = 0; Y < MapHeight; ++Y)
		{
			for (int32 X = 0; X < MapWidth; ++X)
			{
				const FCellData& Cell = Cells[Y * MapWidth + X];
				int32 Flags = 0;
				if (Cell.Type != Types.Blocker || !TryGetEscapeFlags(Cells, MapWidth, MapHeight, X, Y, Types, Flags))
				{
					continue;
				}
				for (const int32 TileIndex : EscapeTiles)
				{
					const FTileEntry& Tile = Catalogue[TileIndex];
					if ((Cell.Number == 0 || Tile.Number == 0 || Cell.Number == Tile.Number) && Cell.Path == Tile.Path && CellMatchesDensity(Cell.RawDensity, Tile.RawDensity))
					{
						Candidates.Add(MakePlacement(Catalogue, TileIndex, X, Y, Flags));
					}
				}
			}
		}

		// A door is not placed in the footprint of an existing door, within spacing of one, or past the tile's MaximumCount.
		Candidates.RemoveAll([&Catalogue, &Existing](const FPlacement& Candidate)
		{
			const FTileEntry& CandidateTile = Catalogue[Candidate.TileIndex];
			for (const FPlacement& Door : Existing)
			{
				const bool bInside = Candidate.X >= Door.X && Candidate.X < Door.X + Door.BlockWidth && Candidate.Y >= Door.Y && Candidate.Y < Door.Y + Door.BlockHeight;
				const int32 Spacing = FMath::Max(Catalogue[Door.TileIndex].MinimumSpacing, CandidateTile.MinimumSpacing);
				if (bInside || ChebyshevDistance(Candidate.X, Candidate.Y, Door.X, Door.Y) <= Spacing)
				{
					return true;
				}
			}
			return CandidateTile.MaximumCount > 0 && CountPlacements(Existing, Candidate.TileIndex) >= CandidateTile.MaximumCount;
		});

		while (Result.Num() < Count && Candidates.Num() > 0)
		{
			const FPlacement Selected = Candidates[WeightedIndex(Candidates, Catalogue, Stream)];
			Result.Add(Selected);
			const FTileEntry& SelectedTile = Catalogue[Selected.TileIndex];
			Candidates.RemoveAll([&](const FPlacement& Candidate)
			{
				const FTileEntry& CandidateTile = Catalogue[Candidate.TileIndex];
				if (ChebyshevDistance(Candidate.X, Candidate.Y, Selected.X, Selected.Y) <= FMath::Max(SelectedTile.MinimumSpacing, CandidateTile.MinimumSpacing))
				{
					return true;
				}
				return CandidateTile.MaximumCount > 0 && CountPlacements(Result, Candidate.TileIndex) + CountPlacements(Existing, Candidate.TileIndex) >= CandidateTile.MaximumCount;
			});
		}
		return Result;
	}

	// One draw per turnable placement, in placement order: one of the four yaws. The layers of the tilemap give these cells no orientation.
	void TurnFreeTiles(const TArray<FTileEntry>& Catalogue, const TArray<FCellData>& Cells, int32 MapWidth, const FTileTypes& Types, TArray<FPlacement>& Placements, FRandomStream& Stream)
	{
		const int32 Turns[] = { 0, FlagHorizontal | FlagDiagonal, FlagHorizontal | FlagVertical, FlagVertical | FlagDiagonal };
		for (FPlacement& Placement : Placements)
		{
			const FCellData& Cell = Cells[Placement.Y * MapWidth + Placement.X];
			if (Placement.BlockWidth == 1 && Placement.BlockHeight == 1 && !Catalogue[Placement.TileIndex].bEscape && Cell.Type != Types.Blocker && (Cell.Path == PathNone || Cell.Path == PathCrossroads) && Cell.Flags == 0)
			{
				Placement.Flags = Turns[Stream.RandHelper(static_cast<int32>(UE_ARRAY_COUNT(Turns)))];
			}
		}
	}
}

	FRandomStream MakeProceduralStream(int32 Seed, int32 StreamIndex)
	{
		FRandomStream Stream(Seed);
		for (int32 Step = 0; Step < StreamIndex * 200; ++Step)
		{
			Stream.GetUnsignedInt();
		}
		return Stream;
	}

	bool YawFromFlags(int32 Flags, int32& OutYaw)
	{
		switch (Flags)
		{
		case 0: OutYaw = 0; return true;
		case FlagHorizontal | FlagDiagonal: OutYaw = 90; return true;
		case FlagHorizontal | FlagVertical: OutYaw = 180; return true;
		case FlagVertical | FlagDiagonal: OutYaw = 270; return true;
		default: OutYaw = 0; return false;
		}
	}

	FTileLayout BuildTileLayout(const TArray<FTileEntry>& Catalogue, const TArray<FCellData>& Cells, int32 MapWidth, int32 MapHeight, const FTileTypes& Types, int32 Seed, int32 EscapeDoorCount, bool bTurnTiles)
	{
		FTileLayout Layout;
		TArray<FPlacement>& Placements = Layout.Placements;

		// One stream for the regular picks and the escape replacements, in cell order.
		FRandomStream TileStream = MakeProceduralStream(Seed, TileSelectionStream);
		TArray<uint8> Covered;
		Covered.SetNumZeroed(MapWidth * MapHeight);
		for (int32 Y = 0; Y < MapHeight; ++Y)
		{
			for (int32 X = 0; X < MapWidth; ++X)
			{
				const int32 Index = Y * MapWidth + X;
				if (!Cells[Index].bValid || Covered[Index])
				{
					continue;
				}
				const FResolution Resolution = ResolveCell(Catalogue, Cells, Covered, MapWidth, MapHeight, X, Y, Types);
				if (Resolution.Candidates.IsEmpty())
				{
					Layout.UnresolvedCells.Add(FIntPoint(X, Y));
					continue;
				}
				if (Resolution.bExact)
				{
					++Layout.ExactCount;
				}
				else
				{
					switch (Resolution.Stage)
					{
					case EStage::DropDensity: ++Layout.RelaxedDropDensity; break;
					case EStage::DropPath: ++Layout.RelaxedDropPath; break;
					case EStage::TypeNumber: ++Layout.RelaxedTypeNumber; break;
					}
				}

				const FPlacement Placement = ChooseCandidate(Resolution.Candidates, Catalogue, Placements, TileStream);
				for (int32 DY = 0; DY < Placement.BlockHeight; ++DY)
				{
					for (int32 DX = 0; DX < Placement.BlockWidth; ++DX)
					{
						Covered[(Y + DY) * MapWidth + (X + DX)] = 1;
					}
				}
				Layout.CoveredCount += Placement.BlockWidth * Placement.BlockHeight;
				Placements.Add(Placement);
			}
		}

		// Escape doors: replacements of regular placements, then the remaining doors on Blocker cells with their own stream.
		auto IsEscape = [&Catalogue](const FPlacement& Placement) { return Catalogue[Placement.TileIndex].bEscape; };
		ReplaceForEscapes(Catalogue, Cells, MapWidth, MapHeight, FMath::Max(0, EscapeDoorCount - Placements.FilterByPredicate(IsEscape).Num()), Types, Placements, TileStream);

		const TArray<FPlacement> ExistingEscapes = Placements.FilterByPredicate(IsEscape);
		FRandomStream EscapeStream = MakeProceduralStream(Seed, TileSelectionStream);
		const TArray<FPlacement> Doors = PlaceEscapeDoors(Catalogue, Cells, MapWidth, MapHeight, ExistingEscapes, FMath::Max(0, EscapeDoorCount - ExistingEscapes.Num()), Types, EscapeStream);
		for (const FPlacement& Door : Doors)
		{
			const int32 Index = Placements.IndexOfByPredicate([&Door](const FPlacement& Placement) { return Placement.X == Door.X && Placement.Y == Door.Y && Placement.BlockWidth == 1 && Placement.BlockHeight == 1; });
			if (Index != INDEX_NONE)
			{
				Placements[Index] = Door;
			}
		}

		if (bTurnTiles)
		{
			FRandomStream RotationStream = MakeProceduralStream(Seed, TileRotationStream);
			TurnFreeTiles(Catalogue, Cells, MapWidth, Types, Placements, RotationStream);
		}
		return Layout;
	}
}
