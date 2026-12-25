// The stream initialization and the exit orientation are a C++ port of the ProceduralMaps layout code of CUE4Parse
// (https://github.com/FabianFG/CUE4Parse, CUE4Parse/GameTypes/DBD/Objects/ProceduralMaps), Copyright (c) 2026 FabianFG,
// licensed under the Apache License, Version 2.0 (LICENSE-APACHE-2.0.txt in the plugin folder).
// Changed from the original: rewritten in C++; order, choice and orientation of the tiles follow the game. See THIRD_PARTY_NOTICES.md in the plugin folder.

#include "ProceduralTileLayout.h"

namespace ProceduralLayout
{
namespace
{
	constexpr int32 NoYaw = -1;
	constexpr double SmallestWeight = 1e-6;
	constexpr double LargestWeight = 1e6;
	constexpr double ZeroWeight = 1e-15;

	int32 FlagsFromYaw(int32 Yaw)
	{
		switch (Yaw)
		{
		case 90: return FlagHorizontal | FlagDiagonal;
		case 180: return FlagHorizontal | FlagVertical;
		case 270: return FlagVertical | FlagDiagonal;
		default: return 0;
		}
	}

	// The game's shuffle: every swap draws from the whole array.
	template <typename T>
	void ShuffleArray(TArray<T>& Items, FRandomStream& Stream)
	{
		if (Items.Num() <= 1)
		{
			return;
		}
		for (int32 Index = Items.Num() - 1; Index >= 0; --Index)
		{
			const int32 Other = Stream.RandHelper(Items.Num());
			if (Other != Index)
			{
				const T Item = Items[Index];
				Items[Index] = Items[Other];
				Items[Other] = Item;
			}
		}
	}

	// Escape door yaw of a Blocker cell at the border: the open side faces out. False for other cells.
	bool TryGetExitYaw(const TArray<FCellData>& Cells, int32 MapWidth, int32 MapHeight, int32 X, int32 Y, const FTileTypes& Types, int32& OutYaw)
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
		if (Left == Blocker && Right == Blocker)
		{
			OutYaw = Down > Blocker ? 0 : 180;
			return Down > Blocker ? Up == TileTypeNone : Up > Blocker && Down == TileTypeNone;
		}
		if (Up == Blocker && Down == Blocker)
		{
			OutYaw = Right > Blocker ? 270 : 90;
			return Right > Blocker ? Left == TileTypeNone : Left > Blocker && Right == TileTypeNone;
		}
		return false;
	}

	// Weighted choice in list order. A choice that does not fit is switched off and the draw repeated.
	class FWeightedPicker
	{
	public:
		void Add(int32 Item, double Weight)
		{
			if (Weight > ZeroWeight)
			{
				Items.Add(Item);
				Weights.Add(FMath::Clamp(Weight, SmallestWeight, LargestWeight));
			}
		}

		// Position of the choice, INDEX_NONE without a draw when nothing is left.
		int32 Pick(FRandomStream& Stream) const
		{
			double Total = 0.0;
			for (const double Weight : Weights)
			{
				Total += Weight;
			}
			if (Total <= ZeroWeight)
			{
				return INDEX_NONE;
			}
			double Remaining = FMath::Max(static_cast<double>(Stream.GetFraction()), SmallestWeight) * Total;
			int32 Last = INDEX_NONE;
			for (int32 Index = 0; Index < Weights.Num(); ++Index)
			{
				if (Weights[Index] <= ZeroWeight)
				{
					continue;
				}
				Last = Index;
				if (Remaining < Weights[Index])
				{
					break;
				}
				Remaining -= Weights[Index];
			}
			return Last;
		}

		int32 GetItem(int32 Position) const { return Items[Position]; }
		void SwitchOff(int32 Position) { Weights[Position] = 0.0; }

	private:
		TArray<int32> Items;
		TArray<double> Weights;
	};

	class FTileLayoutBuilder
	{
	public:
		FTileLayoutBuilder(const TArray<FTileEntry>& InCatalogue, const TArray<FCellData>& InCells, int32 InMapWidth, int32 InMapHeight, const FTileTypes& InTypes, int32 Seed)
			: Catalogue(InCatalogue)
			, Cells(InCells)
			, MapWidth(InMapWidth)
			, MapHeight(InMapHeight)
			, Types(InTypes)
			, SelectionStream(MakeProceduralStream(Seed, TileSelectionStream))
			, OrientationStream(MakeProceduralStream(Seed, TileOrientationStream))
		{
			Occupants.Init(INDEX_NONE, MapWidth * MapHeight);
			Counts.SetNumZeroed(Catalogue.Num());
			TurnPaths(Seed);
		}

		FTileLayout Build(int32 Seed, int32 ExitCount)
		{
			PlaceExits(Seed, ExitCount);
			PlaceBasement(Seed);
			FillCells(Seed);
			return MoveTemp(Layout);
		}

	private:
		// Yaw of every cell: none without a path, else the flags of the path tile and a random turn where the path has a symmetry.
		void TurnPaths(int32 Seed)
		{
			FRandomStream Stream = MakeProceduralStream(Seed, PathTurnStream);
			CellYaws.Init(NoYaw, Cells.Num());
			for (int32 Index = 0; Index < Cells.Num(); ++Index)
			{
				const FCellData& Cell = Cells[Index];
				if (!Cell.bValid || Cell.Path == PathNone)
				{
					continue;
				}
				int32 Yaw = 0;
				YawFromFlags(Cell.Flags, Yaw);
				if (Cell.Path == PathCrossroads)
				{
					Yaw += Stream.RandHelper(4) * 90;
				}
				else if (Cell.Path == PathStraight && Cell.Type != Types.Blocker)
				{
					Yaw += Stream.RandHelper(2) * 180;
				}
				CellYaws[Index] = Yaw % 360;
			}
		}

		int32 CellIndex(int32 X, int32 Y) const { return Y * MapWidth + X; }
		bool IsInside(int32 X, int32 Y) const { return X >= 0 && X < MapWidth && Y >= 0 && Y < MapHeight; }

		static int32 ComparedPath(int32 Path) { return Path == PathOrientationOnly || Path == PathUnspecified ? PathNone : Path; }

		bool IsCoveredByAny(int32 Type) const { return Type >= Types.Any && Type <= Types.Signature; }

		bool TypesMatch(int32 CellType, int32 TileType) const
		{
			return CellType == TileType || (CellType == Types.Any && IsCoveredByAny(TileType)) || (TileType == Types.Any && IsCoveredByAny(CellType));
		}

		bool PropertiesMatch(const FCellData& Cell, const FTileEntry& Tile, bool bAnyNumber = false) const
		{
			return TypesMatch(Cell.Type, Tile.Type)
				&& (bAnyNumber || Cell.Number == 0 || Cell.Number == Tile.Number)
				&& (Cell.RawDensity == DensityUnspecified || Tile.RawDensity == DensityUnspecified || Cell.RawDensity == Tile.RawDensity)
				&& ComparedPath(Cell.Path) == ComparedPath(Tile.Path);
		}

		// Cells with the tile's properties in row order, then shuffled. Exits go to cells of any number.
		TArray<FIntPoint> FindCells(const FTileEntry& Tile, FRandomStream& Stream) const
		{
			TArray<FIntPoint> Result;
			for (int32 Y = 0; Y < MapHeight; ++Y)
			{
				for (int32 X = 0; X < MapWidth; ++X)
				{
					if (PropertiesMatch(Cells[CellIndex(X, Y)], Tile, Tile.bEscape))
					{
						Result.Add(FIntPoint(X, Y));
					}
				}
			}
			ShuffleArray(Result, Stream);
			return Result;
		}

		// Cells of the 3x3 block around a cell, itself included, that have the same properties.
		int32 CountEqualNeighbours(const FIntPoint& Point) const
		{
			const FCellData& Cell = Cells[CellIndex(Point.X, Point.Y)];
			const int32 Yaw = CellYaws[CellIndex(Point.X, Point.Y)];
			int32 Count = 0;
			for (int32 Y = Point.Y - 1; Y <= Point.Y + 1; ++Y)
			{
				for (int32 X = Point.X - 1; X <= Point.X + 1; ++X)
				{
					if (!IsInside(X, Y))
					{
						continue;
					}
					const FCellData& Other = Cells[CellIndex(X, Y)];
					const int32 OtherYaw = CellYaws[CellIndex(X, Y)];
					Count += TypesMatch(Cell.Type, Other.Type)
						&& (Cell.Number == 0 || Cell.Number == Other.Number)
						&& (Cell.RawDensity == DensityUnspecified || Other.RawDensity == DensityUnspecified || Cell.RawDensity == Other.RawDensity)
						&& ComparedPath(Cell.Path) == ComparedPath(Other.Path)
						&& (Yaw == NoYaw || OtherYaw == NoYaw || Yaw == OtherYaw) ? 1 : 0;
				}
			}
			return Count;
		}

		// First cell of a block of the size that covers the cell and lies on free cells with the tile's properties. A block of more than one cell draws among all of them.
		bool FindBlock(const FTileEntry& Tile, const FIntPoint& Point, int32 Width, int32 Height, FIntPoint& OutFirst)
		{
			if (Width == 1 && Height == 1)
			{
				OutFirst = Point;
				return true;
			}
			TArray<FIntPoint> Blocks;
			for (int32 FirstY = Point.Y - Height + 1; FirstY <= Point.Y; ++FirstY)
			{
				for (int32 FirstX = Point.X - Width + 1; FirstX <= Point.X; ++FirstX)
				{
					bool bFits = true;
					for (int32 Y = FirstY; Y < FirstY + Height && bFits; ++Y)
					{
						for (int32 X = FirstX; X < FirstX + Width && bFits; ++X)
						{
							bFits = IsInside(X, Y) && Occupants[CellIndex(X, Y)] == INDEX_NONE && PropertiesMatch(Cells[CellIndex(X, Y)], Tile);
						}
					}
					if (bFits)
					{
						Blocks.Add(FIntPoint(FirstX, FirstY));
					}
				}
			}
			if (Blocks.IsEmpty())
			{
				return false;
			}
			OutFirst = Blocks[OrientationStream.RandHelper(Blocks.Num())];
			return true;
		}

		// Block and yaw of a tile on a cell. Without a given yaw, one of the yaws that fit is drawn.
		bool FitTile(const FTileEntry& Tile, const FIntPoint& Point, int32& InOutYaw, FIntPoint& OutFirst)
		{
			const bool bSwapped = InOutYaw == 90 || InOutYaw == 270;
			FIntPoint First;
			const bool bFits = FindBlock(Tile, Point, bSwapped ? Tile.Height : Tile.Width, bSwapped ? Tile.Width : Tile.Height, First);
			if (InOutYaw != NoYaw)
			{
				OutFirst = First;
				return bFits;
			}
			FIntPoint TurnedFirst = First;
			const bool bTurnedFits = Tile.Width == Tile.Height ? bFits : FindBlock(Tile, Point, Tile.Height, Tile.Width, TurnedFirst);
			TArray<TPair<int32, FIntPoint>> Options;
			if (bFits)
			{
				Options.Add(TPair<int32, FIntPoint>(0, First));
				Options.Add(TPair<int32, FIntPoint>(180, First));
			}
			if (bTurnedFits)
			{
				Options.Add(TPair<int32, FIntPoint>(90, TurnedFirst));
				Options.Add(TPair<int32, FIntPoint>(270, TurnedFirst));
			}
			if (Options.IsEmpty())
			{
				return false;
			}
			const TPair<int32, FIntPoint>& Option = Options[OrientationStream.RandHelper(Options.Num())];
			InOutYaw = Option.Key;
			OutFirst = Option.Value;
			return true;
		}

		bool HasTileWithin(int32 TileIndex, const FIntPoint& Point, int32 Distance) const
		{
			const FTileEntry& Tile = Catalogue[TileIndex];
			for (int32 DX = -Distance; DX <= Distance; ++DX)
			{
				for (int32 DY = -Distance; DY <= Distance; ++DY)
				{
					if ((DX == 0 && DY == 0) || !IsInside(Point.X + DX, Point.Y + DY))
					{
						continue;
					}
					if (Tile.bDiagonalSpacing && FMath::RoundToInt(FMath::Sqrt(static_cast<float>(DX * DX + DY * DY))) > Distance)
					{
						continue;
					}
					const int32 Other = Occupants[CellIndex(Point.X + DX, Point.Y + DY)];
					if (Other != INDEX_NONE && (Other == TileIndex || (Tile.bTypeSpacing && Catalogue[Other].Type == Tile.Type)))
					{
						return true;
					}
				}
			}
			return false;
		}

		bool HasSpacing(int32 TileIndex, const FIntPoint& Point, bool bIgnoreMaximum) const
		{
			const FTileEntry& Tile = Catalogue[TileIndex];
			if (Tile.MinimumSpacing > 0 && HasTileWithin(TileIndex, Point, Tile.MinimumSpacing))
			{
				return false;
			}
			if (bIgnoreMaximum || Tile.MaximumSpacing <= 0)
			{
				return true;
			}
			bool bAnyPlaced = Counts[TileIndex] > 0;
			for (int32 Other = 0; Other < Catalogue.Num() && Tile.bTypeSpacing && !bAnyPlaced; ++Other)
			{
				bAnyPlaced = Counts[Other] > 0 && Catalogue[Other].Type == Tile.Type;
			}
			return !bAnyPlaced || HasTileWithin(TileIndex, Point, Tile.MaximumSpacing + 1);
		}

		bool TryPlace(int32 TileIndex, const FIntPoint& Point, bool bIgnoreMaximum = false)
		{
			const FTileEntry& Tile = Catalogue[TileIndex];
			if (Tile.MaximumCount > 0 && Counts[TileIndex] >= Tile.MaximumCount)
			{
				return false;
			}
			int32 Yaw = CellYaws[CellIndex(Point.X, Point.Y)];
			if (Tile.bEscape)
			{
				if (!TryGetExitYaw(Cells, MapWidth, MapHeight, Point.X, Point.Y, Types, Yaw))
				{
					return false;
				}
			}
			else if (Tile.Type == Types.Blocker && Yaw == NoYaw)
			{
				Yaw = 0;
			}
			FIntPoint First;
			if (!FitTile(Tile, Point, Yaw, First) || !HasSpacing(TileIndex, First, bIgnoreMaximum))
			{
				return false;
			}

			FPlacement Placement;
			Placement.TileIndex = TileIndex;
			Placement.X = First.X;
			Placement.Y = First.Y;
			Placement.Flags = FlagsFromYaw(Yaw);
			const bool bSwapped = Yaw == 90 || Yaw == 270;
			Placement.BlockWidth = bSwapped ? Tile.Height : Tile.Width;
			Placement.BlockHeight = bSwapped ? Tile.Width : Tile.Height;
			for (int32 Y = First.Y; Y < First.Y + Placement.BlockHeight; ++Y)
			{
				for (int32 X = First.X; X < First.X + Placement.BlockWidth; ++X)
				{
					Occupants[CellIndex(X, Y)] = TileIndex;
				}
			}
			++Counts[TileIndex];
			Layout.CoveredCount += Placement.BlockWidth * Placement.BlockHeight;
			Layout.PlaceHolderCount += Tile.bPlaceHolder ? 1 : 0;
			Layout.Placements.Add(Placement);
			return true;
		}

		// Theme part of a tile number: the numbers 171 to 180 belong to theme 18. Tiles for every theme have the number 0.
		static int32 ThemeOfNumber(int32 Number) { return FMath::DivideAndRoundUp(Number, 10); }

		void PlaceExits(int32 Seed, int32 ExitCount)
		{
			FRandomStream Stream = MakeProceduralStream(Seed, ExitStream);
			int32 Theme = 0;
			for (const FCellData& Cell : Cells)
			{
				Theme = FMath::Max(Theme, ThemeOfNumber(Cell.Number));
			}
			TArray<int32> ExitTiles;
			for (int32 Index = 0; Index < Catalogue.Num(); ++Index)
			{
				if (Catalogue[Index].bExitDoor && IsInBank(Catalogue[Index]))
				{
					ExitTiles.Add(Index);
				}
			}
			for (int32 Exit = 0; Exit < ExitCount; ++Exit)
			{
				TArray<int32> Shuffled = ExitTiles;
				ShuffleArray(Shuffled, Stream);
				auto IsOfTheme = [this, &Shuffled](int32 Number) { return Shuffled.FilterByPredicate([this, Number](int32 Tile) { return ThemeOfNumber(Catalogue[Tile].Number) == Number; }); };
				TArray<int32> Candidates = IsOfTheme(Theme);
				if (Candidates.IsEmpty())
				{
					Candidates = IsOfTheme(0);
				}
				// A second attempt gives up the maximum distance to the exit that is already there.
				if (!TryPlaceExit(Candidates, Stream, false) && !(Exit > 0 && TryPlaceExit(Candidates, Stream, true)))
				{
					return;
				}
				++Layout.ExitCount;
				Stream.GetUnsignedInt(); // drawn by the game for the door actor of the tile
			}
		}

		bool TryPlaceExit(const TArray<int32>& Candidates, FRandomStream& Stream, bool bIgnoreMaximum)
		{
			for (const int32 TileIndex : Candidates)
			{
				for (const FIntPoint& Point : FindCells(Catalogue[TileIndex], Stream))
				{
					if (Occupants[CellIndex(Point.X, Point.Y)] == INDEX_NONE && TryPlace(TileIndex, Point, bIgnoreMaximum))
					{
						return true;
					}
				}
			}
			return false;
		}

		// The basement tiles are listed by basement type, the types in the order of their first tile.
		void PlaceBasement(int32 Seed)
		{
			FRandomStream Stream = MakeProceduralStream(Seed, BasementCellStream);
			TArray<int32> BasementTypes;
			for (const FTileEntry& Tile : Catalogue)
			{
				if (Tile.BasementType != 0 && !Tile.bEscape && IsInBank(Tile))
				{
					BasementTypes.AddUnique(Tile.BasementType);
				}
			}
			FWeightedPicker Picker;
			for (const int32 BasementType : BasementTypes)
			{
				for (int32 Index = 0; Index < Catalogue.Num(); ++Index)
				{
					if (Catalogue[Index].BasementType == BasementType && !Catalogue[Index].bEscape && IsInBank(Catalogue[Index]))
					{
						Picker.Add(Index, Catalogue[Index].Weight);
					}
				}
			}
			while (!Layout.bBasement)
			{
				const int32 Position = Picker.Pick(SelectionStream);
				if (Position == INDEX_NONE)
				{
					return;
				}
				Picker.SwitchOff(Position);
				const int32 TileIndex = Picker.GetItem(Position);
				// Lone cells first, so that a small tile does not take a cell of a larger building. The engine's sort is not stable, and the game uses the same one.
				TArray<FIntPoint> Points = FindCells(Catalogue[TileIndex], Stream);
				Points.Sort([this](const FIntPoint& A, const FIntPoint& B) { return CountEqualNeighbours(A) < CountEqualNeighbours(B); });
				for (const FIntPoint& Point : Points)
				{
					if (Occupants[CellIndex(Point.X, Point.Y)] == INDEX_NONE && TryPlace(TileIndex, Point))
					{
						Layout.bBasement = true;
						break;
					}
				}
			}
		}

		static bool IsInBank(const FTileEntry& Tile) { return !Tile.bReplacement && Tile.Weight > 0.0; }

		// Larger tiles come before smaller ones, place holders last.
		static int32 GetPriority(const FTileEntry& Tile)
		{
			const int32 SizeBonus = Tile.Width > 1 || Tile.Height > 1 ? Tile.Width * Tile.Height * 10000 : 0;
			return Tile.bPlaceHolder ? 0 : Tile.PriorityTier + SizeBonus;
		}

		void FillCells(int32 Seed)
		{
			TArray<FIntPoint> Order;
			for (int32 X = 0; X < MapWidth; ++X)
			{
				for (int32 Y = 0; Y < MapHeight; ++Y)
				{
					Order.Add(FIntPoint(X, Y));
				}
			}
			FRandomStream OrderStream = MakeProceduralStream(Seed, CellOrderStream);
			ShuffleArray(Order, OrderStream);
			for (const FIntPoint& Point : Order)
			{
				const int32 Index = CellIndex(Point.X, Point.Y);
				if (Cells[Index].bValid && Occupants[Index] == INDEX_NONE && !FillCell(Point))
				{
					Layout.UnresolvedCells.Add(Point);
				}
			}
		}

		bool FillCell(const FIntPoint& Point)
		{
			const FCellData& Cell = Cells[CellIndex(Point.X, Point.Y)];
			TArray<int32> Tiles;
			TArray<int32> Priorities;
			for (int32 Index = 0; Index < Catalogue.Num(); ++Index)
			{
				const FTileEntry& Tile = Catalogue[Index];
				if (!Tile.bEscape && IsInBank(Tile) && (Tile.Type == Cell.Type || (Cell.Type == Types.Any && IsCoveredByAny(Tile.Type))))
				{
					Tiles.Add(Index);
					Priorities.AddUnique(GetPriority(Tile));
				}
			}
			Priorities.Sort([](int32 A, int32 B) { return A > B; });
			for (const int32 Priority : Priorities)
			{
				FWeightedPicker Picker;
				for (const int32 Index : Tiles)
				{
					if (GetPriority(Catalogue[Index]) == Priority)
					{
						Picker.Add(Index, Catalogue[Index].Weight);
					}
				}
				for (int32 Position = Picker.Pick(SelectionStream); Position != INDEX_NONE; Position = Picker.Pick(SelectionStream))
				{
					const int32 TileIndex = Picker.GetItem(Position);
					if ((Catalogue[TileIndex].bPlaceHolder || PropertiesMatch(Cell, Catalogue[TileIndex])) && TryPlace(TileIndex, Point))
					{
						return true;
					}
					Picker.SwitchOff(Position);
				}
			}
			return false;
		}

		const TArray<FTileEntry>& Catalogue;
		const TArray<FCellData>& Cells;
		const int32 MapWidth;
		const int32 MapHeight;
		const FTileTypes Types;
		FRandomStream SelectionStream;
		FRandomStream OrientationStream;
		TArray<int32> CellYaws;
		TArray<int32> Occupants; // tile index per cell
		TArray<int32> Counts;    // placements per tile
		FTileLayout Layout;
	};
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

	FTileLayout BuildTileLayout(const TArray<FTileEntry>& Catalogue, const TArray<FCellData>& Cells, int32 MapWidth, int32 MapHeight, const FTileTypes& Types, int32 Seed, int32 ExitCount)
	{
		return FTileLayoutBuilder(Catalogue, Cells, MapWidth, MapHeight, Types, Seed).Build(Seed, ExitCount);
	}
}
