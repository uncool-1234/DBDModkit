// The passes up to the edge objects (with bCue4ParseRules) and the generator rules are a C++ port of the ProceduralMaps layout code of CUE4Parse
// (https://github.com/FabianFG/CUE4Parse, CUE4Parse/GameTypes/DBD/Objects/ProceduralMaps), Copyright (c) 2026 FabianFG,
// licensed under the Apache License, Version 2.0 (LICENSE-APACHE-2.0.txt in the plugin folder).
// Changed from the original: rewritten in C++ on class template data, content spawners use their elements and not the preview class,
// element types without a pass in the original are placed as well, and the selection of spawners follows the game's own rules by default. See THIRD_PARTY_NOTICES.md in the plugin folder.

#include "ProceduralElementLayout.h"

#include "Algo/StableSort.h"

namespace ProceduralLayout
{
namespace
{
	constexpr int32 MaxClassDepth = 8;
	const TCHAR* const CornerTags[] = { TEXT("Quadrant_BottomRight"), TEXT("Quadrant_BottomLeft"), TEXT("Quadrant_TopLeft"), TEXT("Quadrant_TopRight") };

	FRandomStream MakeStream(int32 Seed, ERandomStream Index)
	{
		return MakeProceduralStream(Seed, static_cast<int32>(Index));
	}

	FRandomStream MakeStream(int32 Seed, EElement Type)
	{
		return MakeProceduralStream(Seed, static_cast<int32>(ERandomStream::GameplayPopulation) + static_cast<int32>(Type));
	}

	// Content of special events is absent from a regular match.
	bool IsEventAsset(const FString& ClassPath)
	{
		return ClassPath.Contains(TEXT("/SpecialEvents/"));
	}

	bool HasUsableWeight(const FWeightedClass& Element)
	{
		return FMath::IsFinite(Element.Weight) && Element.Weight > 0.f;
	}

	// Weighted choice with one draw of the stream. Fallback when no element has a usable weight.
	FString SelectClass(const TArray<FWeightedClass>& Elements, const FString& Fallback, FRandomStream& Stream)
	{
		double Total = 0.0;
		for (const FWeightedClass& Element : Elements)
		{
			Total += HasUsableWeight(Element) ? static_cast<double>(Element.Weight) : 0.0;
		}
		double Remaining = Stream.GetFraction() * Total;
		const FString* Selected = &Fallback;
		for (const FWeightedClass& Element : Elements)
		{
			if (!HasUsableWeight(Element))
			{
				continue;
			}
			Selected = &Element.ClassPath;
			if (Remaining < Element.Weight)
			{
				break;
			}
			Remaining -= Element.Weight;
		}
		return *Selected;
	}

	struct FSpawnPoint
	{
		const FTemplateComponent* Component = nullptr;
		FTransform Transform;
		bool bActive = true;
		const TArray<FWeightedClass>* Elements = nullptr; // set by a randomizer
		FString Name;
		int32 Host = INDEX_NONE; // actor whose class tree holds the point
		int32 Owner = INDEX_NONE; // tile, piece or basement the host belongs to
		bool bDirect = false; // a component of the host itself, not of a nested class
		bool bLostRandomizer = false; // in the list of a randomizer that did not pick it
		FString SortKey; // component and host name: the game's order within a type

		double GetWeight() const { return Component->Weight; }
		float GetCost() const { return Component->Kind == EComponentKind::Spawner ? Component->Cost : 1.f; }
		bool IsSpawner(EElement Type) const { return Component->Kind == EComponentKind::Spawner && Component->Type == Type && Component->SpawnCountMax != 0; }
		const TArray<FWeightedClass>& GetElements() const { return Elements ? *Elements : Component->Activated; }
	};

	// Actor whose class tree is searched for spawn points.
	struct FHost
	{
		FString Name;
		FString ClassPath;
		FTransform Transform;
		int32 Owner = INDEX_NONE;
		const FHostState* State = nullptr;
	};

	// Weighted selection of spawn points with spacing between the points that influence each other.
	class FPopulation
	{
	public:
		FPopulation(const TArray<const FSpawnPoint*>& InPoints, const FPopulationSettings& InSettings)
			: Settings(InSettings)
		{
			for (const FSpawnPoint* Point : InPoints)
			{
				if (FMath::IsFinite(Point->GetWeight()))
				{
					Points.Add(Point);
					Weights.Add(FMath::Max(0.0, Point->GetWeight()));
				}
			}
		}

		// The budget is the sum of the costs; MinDistance is in world units.
		TArray<const FSpawnPoint*> Select(int32 Minimum, int32 Maximum, float MinDistance, FRandomStream& Stream)
		{
			return Select(Minimum, Maximum, MinDistance, MinDistance / Settings.TileSize, Settings.MapWidth - 1, true, Stream);
		}

		// The budget is the number of points; Proximity is in tiles.
		TArray<const FSpawnPoint*> SelectCount(int32 Count, float Proximity, FRandomStream& Stream)
		{
			return Select(Count, Count, 0.f, Proximity, Settings.MapWidth, false, Stream);
		}

		// Scales the weights of the influenceable points by their distance to Position.
		void AdjustWeights(const FVector& Position, float Proximity, int32 Falloff, float MinimumFactor)
		{
			const double TileArea = Settings.TileSize > 0.f ? static_cast<double>(Settings.TileSize) * Settings.TileSize : 1600.0 * 1600.0;
			const double SafeFalloff = Falloff > 0 ? Falloff : 10;
			for (int32 Index = 0; Index < Points.Num(); ++Index)
			{
				if (!Points[Index]->Component->bInfluenceable)
				{
					continue;
				}
				// The squared distance in tiles is compared and scaled, not the distance.
				const double Distance = DistanceSquared(Points[Index]->Transform.GetLocation(), Position) / TileArea;
				const double Factor = Distance < static_cast<double>(Proximity) * Proximity
					? static_cast<double>(MinimumFactor)
					: FMath::Max(FMath::Max(static_cast<double>(MinimumFactor), 0.01), FMath::Min(Distance / SafeFalloff, 1.0));
				Weights[Index] *= Factor;
			}
		}

	private:
		TArray<const FSpawnPoint*> Select(int32 Minimum, int32 Maximum, float MinDistance, float Proximity, int32 Falloff, bool bUseCost, FRandomStream& Stream)
		{
			auto CostOf = [this, bUseCost](int32 Index) { return bUseCost ? Points[Index]->GetCost() : 1.f; };
			auto PriorityOf = [this](int32 Index) { return FMath::Max(1, Points[Index]->Component->PriorityTier); };

			TArray<int32> Remaining;
			for (int32 Index = 0; Index < Points.Num(); ++Index)
			{
				if (FMath::IsFinite(CostOf(Index)) && CostOf(Index) >= 0.f)
				{
					Remaining.Add(Index);
				}
			}
			TArray<int32> Selected, Rejected;
			float Cost = 0.f;
			const double MinDistanceSquared = static_cast<double>(MinDistance) * MinDistance;

			// Every point is drawn, also those that no longer fit the budget: the draws are part of the stream's sequence.
			while (Remaining.Num() > 0)
			{
				int32 Priority = -1;
				for (const int32 Index : Remaining)
				{
					Priority = Weights[Index] > 0.0 ? FMath::Max(Priority, PriorityOf(Index)) : Priority;
				}
				if (Priority < 0)
				{
					break;
				}
				double Total = 0.0;
				int32 Pick = INDEX_NONE;
				for (int32 Position = 0; Position < Remaining.Num(); ++Position)
				{
					if (PriorityOf(Remaining[Position]) == Priority)
					{
						Total += Weights[Remaining[Position]];
						Pick = Weights[Remaining[Position]] > 0.0 ? Position : Pick;
					}
				}
				double Roll = Stream.GetFraction() * Total;
				for (int32 Position = 0; Position < Remaining.Num(); ++Position)
				{
					if (PriorityOf(Remaining[Position]) != Priority)
					{
						continue;
					}
					if (Roll < Weights[Remaining[Position]])
					{
						Pick = Position;
						break;
					}
					Roll -= Weights[Remaining[Position]];
				}

				const int32 Index = Remaining[Pick];
				Remaining.RemoveAt(Pick);
				if (Cost + CostOf(Index) > Maximum)
				{
					continue;
				}
				const FVector Location = Points[Index]->Transform.GetLocation();
				const bool bTooClose = Points[Index]->Component->bInfluenceable && Selected.ContainsByPredicate([&](int32 Other)
				{
					return Points[Other]->Component->bInfluencer && DistanceSquared(Location, Points[Other]->Transform.GetLocation()) < MinDistanceSquared;
				});
				if (bTooClose)
				{
					Rejected.Add(Index);
					continue;
				}
				Selected.Add(Index);
				Cost += CostOf(Index);
				if (Proximity > 0.f && Points[Index]->Component->bInfluencer)
				{
					AdjustWeights(Location, Proximity, Falloff, Settings.OutOfProximityFactor);
				}
			}

			// Below the minimum: the highest tier first, then the point farthest from the selected ones.
			Rejected.Append(Remaining);
			while (Cost < Minimum && Rejected.Num() > 0)
			{
				int32 Best = INDEX_NONE;
				double BestDistance = 0.0;
				for (int32 Position = 0; Position < Rejected.Num(); ++Position)
				{
					const FSpawnPoint& Point = *Points[Rejected[Position]];
					double Distance = Selected.IsEmpty() ? 0.0 : TNumericLimits<double>::Max();
					for (const int32 Other : Selected)
					{
						Distance = FMath::Min(Distance, DistanceSquared(Point.Transform.GetLocation(), Points[Other]->Transform.GetLocation()));
					}
					const int32 Tier = Point.Component->PriorityTier;
					const int32 BestTier = Best == INDEX_NONE ? 0 : Points[Rejected[Best]]->Component->PriorityTier;
					if (Best == INDEX_NONE || Tier > BestTier || (Tier == BestTier && Distance > BestDistance))
					{
						Best = Position;
						BestDistance = Distance;
					}
				}
				const int32 Index = Rejected[Best];
				Rejected.RemoveAt(Best);
				if (Cost + CostOf(Index) > Maximum)
				{
					continue;
				}
				Selected.Add(Index);
				Cost += CostOf(Index);
			}

			TArray<const FSpawnPoint*> Result;
			for (const int32 Index : Selected)
			{
				Result.Add(Points[Index]);
			}
			return Result;
		}

		double DistanceSquared(const FVector& A, const FVector& B) const
		{
			FVector Delta = A - B;
			if (FMath::Abs(Delta.Z) > Settings.HeightAmplifierActivationHeight)
			{
				Delta.Z *= Settings.HeightAmplifier;
			}
			return Delta.SizeSquared();
		}

		const FPopulationSettings Settings;
		TArray<const FSpawnPoint*> Points;
		TArray<double> Weights;
	};

	// The game's weighted choice: a binary tree over a list, the sum of a half on each node. An entry that was drawn is switched off.
	class FWeightTree
	{
	public:
		FWeightTree() = default;

		explicit FWeightTree(const TArray<double>& InWeights)
			: Weights(InWeights)
		{
			for (double& Weight : Weights)
			{
				Weight = Limit(Weight);
			}
		}

		// Index of the drawn entry, INDEX_NONE when none is left. An empty tree does not advance the stream.
		int32 Pick(FRandomStream& Stream)
		{
			if (Weights.IsEmpty())
			{
				return INDEX_NONE;
			}
			int32 First = 0;
			int32 Last = Weights.Num() - 1;
			double Remaining = FMath::Max(static_cast<double>(Stream.GetFraction()), 1.e-6) * Sum(First, Last);
			while (First < Last)
			{
				const int32 Middle = First + (Last - First) / 2;
				const double Left = Sum(First, Middle);
				if (Remaining < Left)
				{
					Last = Middle;
					continue;
				}
				Remaining -= Left;
				First = Middle + 1;
				if (!(Remaining < Sum(First, Last)))
				{
					return INDEX_NONE;
				}
			}
			if (Weights[First] <= 0.0)
			{
				return INDEX_NONE;
			}
			Weights[First] = 0.0;
			return First;
		}

	private:
		static double Limit(double Weight) { return FMath::Abs(Weight) > 1.e-15 ? FMath::Clamp(Weight, 1.e-6, 1.e6) : 0.0; }

		double Sum(int32 First, int32 Last) const
		{
			if (First == Last)
			{
				return Weights[First];
			}
			const int32 Middle = First + (Last - First) / 2;
			return Limit(Sum(First, Middle) + Sum(Middle + 1, Last));
		}

		TArray<double> Weights;
	};

	// The spawners or spawn points of one type with the game's selection rules.
	class FGamePopulation
	{
	public:
		FGamePopulation(TArray<const FSpawnPoint*> Points, const FPopulationSettings& InSettings)
			: Settings(InSettings)
		{
			Algo::StableSort(Points, [](const FSpawnPoint* A, const FSpawnPoint* B) { return A->SortKey.Compare(B->SortKey, ESearchCase::IgnoreCase) < 0; });
			for (const FSpawnPoint* Point : Points)
			{
				Entries.Add({ Point, Point->bLostRandomizer ? 0.0 : Point->GetWeight(), false });
			}
			Rebuild();
		}

		// Scales the weights of the influenceable entries by their distance to Position. Proximity is in tiles.
		void AdjustWeights(const FVector& Position, float Proximity, float MinimumFactor)
		{
			const float ProximitySquared = Proximity * Proximity;
			const double TileArea = Settings.TileSize > 0.f ? static_cast<double>(Settings.TileSize) * Settings.TileSize : 1600.0 * 1600.0;
			const double Falloff = Settings.MapWidth > 0 ? Settings.MapWidth : 10;
			for (FEntry& Entry : Entries)
			{
				if (!Entry.Point->Component->bInfluenceable)
				{
					continue;
				}
				// The squared distance in tiles is compared and scaled, not the distance.
				const double Distance = DistanceSquared(Entry.Point->Transform.GetLocation(), Position) / TileArea;
				Entry.Weight *= Distance < ProximitySquared
					? static_cast<double>(MinimumFactor)
					: FMath::Max(FMath::Min(Distance / Falloff, 1.0), FMath::Max(static_cast<double>(MinimumFactor), 0.01));
			}
			Rebuild();
		}

		void RaiseWeights(double Minimum)
		{
			for (FEntry& Entry : Entries)
			{
				Entry.Weight = Entry.Weight < Minimum ? Minimum : Entry.Weight;
			}
			Rebuild();
		}

		// Adds Count entries. When no weight is left, bFallback takes the entry farthest from the selected ones.
		void SelectCount(int32 Count, float Proximity, float MinimumFactor, bool bFallback, FRandomStream& Stream)
		{
			for (int32 Step = 0; Step < Count; ++Step)
			{
				int32 Index = Draw(Stream);
				Index = Index == INDEX_NONE && bFallback ? FindFarthest([this](int32 Candidate) { return !Entries[Candidate].bSelected; }, TNumericLimits<float>::Max()) : Index;
				if (Index != INDEX_NONE)
				{
					Select(Index);
					AdjustWeights(Entries[Index].Point->Transform.GetLocation(), Proximity, MinimumFactor);
				}
			}
		}

		// Draws until no weight is left. The costs of the selected entries stay within Maximum; below Minimum the farthest active ones are added.
		void SelectSpaced(int32 Minimum, int32 Maximum, float MinDistance, FRandomStream& Stream)
		{
			const float DistanceLimit = Settings.TileSize * MinDistance;
			const float DistanceLimitSquared = DistanceLimit * DistanceLimit;
			float Cost = 0.f;
			for (int32 Step = 0; Step < Entries.Num(); ++Step)
			{
				const int32 Index = Draw(Stream);
				if (Index == INDEX_NONE)
				{
					continue;
				}
				FEntry& Entry = Entries[Index];
				Entry.Weight = 0.0;
				const FVector Location = Entry.Point->Transform.GetLocation();
				const bool bFits = Entry.Point->bActive && Cost + Entry.Point->GetCost() <= Maximum;
				if (!bFits || (Entry.Point->Component->bInfluenceable && Selected.ContainsByPredicate([&](const FSpawnPoint* Other)
				{
					return Other->Component->bInfluencer && DistanceSquared(Location, Other->Transform.GetLocation()) < DistanceLimitSquared;
				})))
				{
					Rebuild();
					continue;
				}
				Select(Index);
				Cost += Entry.Point->GetCost();
				AdjustWeights(Location, MinDistance, Settings.OutOfProximityFactor);
			}
			while (Cost < Minimum)
			{
				const int32 Index = FindFarthest([&](int32 Candidate)
				{
					return !Entries[Candidate].bSelected && Entries[Candidate].Point->bActive && Cost + Entries[Candidate].Point->GetCost() <= Maximum;
				}, TNumericLimits<float>::Max());
				if (Index == INDEX_NONE)
				{
					break;
				}
				Select(Index);
				Cost += Entries[Index].Point->GetCost();
			}
		}

		const TArray<const FSpawnPoint*>& GetSelected() const { return Selected; }

	private:
		struct FEntry
		{
			const FSpawnPoint* Point = nullptr;
			double Weight = 0.0;
			bool bSelected = false;
		};

		int32 TierOf(int32 Index) const { return FMath::Max(1, Entries[Index].Point->Component->PriorityTier); }

		void Select(int32 Index)
		{
			Entries[Index].Weight = 0.0;
			Entries[Index].bSelected = true;
			Selected.Add(Entries[Index].Point);
		}

		// The tree holds the entries with a weight of the highest tier that has any.
		void Rebuild()
		{
			int32 Tier = 1;
			for (int32 Index = 0; Index < Entries.Num(); ++Index)
			{
				Tier = Entries[Index].Weight > 0.0 ? FMath::Max(Tier, TierOf(Index)) : Tier;
			}
			TierEntries = TArray<int32>();
			TArray<double> Weights;
			for (int32 Index = 0; Index < Entries.Num(); ++Index)
			{
				if (Entries[Index].Weight > 0.0 && TierOf(Index) == Tier)
				{
					TierEntries.Add(Index);
					Weights.Add(Entries[Index].Weight);
				}
			}
			Tree = FWeightTree(Weights);
		}

		int32 Draw(FRandomStream& Stream)
		{
			int32 Pick = Tree.Pick(Stream);
			bool bTiers = false;
			for (int32 Index = 0; Index < Entries.Num(); ++Index)
			{
				bTiers |= TierOf(Index) > 1;
			}
			if (Pick == INDEX_NONE && bTiers)
			{
				Rebuild();
				Pick = Tree.Pick(Stream);
			}
			return Pick == INDEX_NONE ? INDEX_NONE : TierEntries[Pick];
		}

		// Highest tier first, then the largest distance to the nearest selected entry; without selected entries, to the nearest other candidate.
		template <typename FFilter>
		int32 FindFarthest(const FFilter& Filter, float NoDistance) const
		{
			int32 Best = INDEX_NONE;
			float BestDistance = 0.f;
			for (int32 Index = 0; Index < Entries.Num(); ++Index)
			{
				if (!Filter(Index))
				{
					continue;
				}
				const FVector Location = Entries[Index].Point->Transform.GetLocation();
				float Distance = NoDistance;
				for (int32 Other = 0; Other < Entries.Num(); ++Other)
				{
					if (Other != Index && (Selected.IsEmpty() ? Filter(Other) : Entries[Other].bSelected))
					{
						Distance = FMath::Min(Distance, static_cast<float>(DistanceSquared(Location, Entries[Other].Point->Transform.GetLocation())));
					}
				}
				const int32 Tier = Entries[Index].Point->Component->PriorityTier;
				const int32 BestTier = Best == INDEX_NONE ? 0 : Entries[Best].Point->Component->PriorityTier;
				if (Best == INDEX_NONE || Tier > BestTier || (Tier == BestTier && Distance > BestDistance))
				{
					Best = Index;
					BestDistance = Distance;
				}
			}
			return Best;
		}

		double DistanceSquared(const FVector& A, const FVector& B) const
		{
			FVector Delta = A - B;
			if (FMath::Abs(Delta.Z) > Settings.HeightAmplifierActivationHeight)
			{
				Delta.Z *= Settings.HeightAmplifier;
			}
			return Delta.SizeSquared();
		}

		const FPopulationSettings Settings;
		TArray<FEntry> Entries;
		TArray<const FSpawnPoint*> Selected;
		TArray<int32> TierEntries;
		FWeightTree Tree;
	};

	// Finds the vertices of the grid where paths enclose a room and the shape of each room.
	class FQuadrantFinder
	{
	public:
		explicit FQuadrantFinder(const FElementLayoutInput& InInput)
			: Input(InInput)
		{
			Processed.SetNumZeroed(Input.Cells.Num() * 4);
		}

		TArray<FQuadrant> Find()
		{
			TArray<FQuadrant> Result;
			for (int32 Y = 0; Y < Input.MapHeight; ++Y)
			{
				for (int32 X = 0; X < Input.MapWidth; ++X)
				{
					for (int32 Index = 0; Index < 4; ++Index)
					{
						FQuadrant Quadrant;
						if (FindAt({ X, Y, Index, 0 }, Quadrant))
						{
							Result.Add(Quadrant);
						}
					}
				}
			}
			return Result;
		}

	private:
		// Corner of a cell. Index: 0 bottom right, 1 bottom left, 2 top left, 3 top right.
		struct FCorner
		{
			int32 X = 0;
			int32 Y = 0;
			int32 Index = 0;
			int32 RotationOffset = 0;

			int32 Next() const { return (Index + 1) & 3; }
			int32 Previous() const { return (Index + 3) & 3; }
			int32 Direction() const { return ((Index + 1) & 3) * 90; }
		};

		bool FindAt(const FCorner& Origin, FQuadrant& Out)
		{
			if (!IsAvailable(Origin))
			{
				return false;
			}
			TArray<FCorner> Turns;
			int32 SideLengths[4] = {}; // by EDirection
			if (!TraceBoundary(Origin, Turns, SideLengths))
			{
				return FindLShape(Origin, Out);
			}
			FCorner Shared[4];
			for (const FCorner& Turn : Turns)
			{
				GetSharedCorners(Turn, Shared);
				for (const FCorner& Corner : Shared)
				{
					MarkProcessed(Corner);
				}
			}
			const FQuadrantShapeRule* Rule = Input.QuadrantShapes.FindByPredicate([&SideLengths](const FQuadrantShapeRule& Candidate)
			{
				for (const TPair<EDirection, int32>& Side : Candidate.SideLengths)
				{
					const int32 Length = Side.Key <= EDirection::Right ? SideLengths[static_cast<int32>(Side.Key)] : 0;
					if (Length != Side.Value)
					{
						return false;
					}
				}
				return true;
			});
			if (!Rule)
			{
				return false;
			}
			GetSharedCorners(Origin, Shared);
			for (const FCorner& Corner : Shared)
			{
				if (CellAt(Corner.X, Corner.Y).Type != Input.BuildingType)
				{
					Out = { Corner.X, Corner.Y, Corner.Index, Rule->Shape, Corner.RotationOffset };
					return true;
				}
			}
			return false;
		}

		// Follows the paths from the origin corner, turning at every free corner, until it returns to the origin's cell.
		bool TraceBoundary(const FCorner& Origin, TArray<FCorner>& OutTurns, int32 (&OutSideLengths)[4]) const
		{
			int32 X = Origin.X;
			int32 Y = Origin.Y;
			int32 Heading = Origin.Direction();
			int32 NextCorner = Origin.Next();
			for (int32 Step = 0; Step < Input.Cells.Num() * 4; ++Step)
			{
				Move(X, Y, Heading);
				if (!InBounds(X, Y))
				{
					return false;
				}
				const FCorner Corner = { X, Y, NextCorner, 0 };
				const bool bCanTurn = IsAvailable(Corner);
				if (!bCanTurn && !(HasPath(X, Y, Heading) && HasPath(X, Y, (Heading + 180) % 360)))
				{
					return false;
				}
				const EDirection Side = Heading == 0 ? EDirection::Up : Heading == 90 ? EDirection::Right : Heading == 180 ? EDirection::Down : EDirection::Left;
				++OutSideLengths[static_cast<int32>(Side)];
				if (!bCanTurn)
				{
					continue;
				}
				OutTurns.Add(Corner);
				Heading = (Heading + 90) % 360;
				NextCorner = Corner.Next();
				if (X == Origin.X && Y == Origin.Y)
				{
					return true;
				}
			}
			return false;
		}

		bool FindLShape(const FCorner& Origin, FQuadrant& Out)
		{
			if (CellAt(Origin.X, Origin.Y).Type == Input.BuildingType)
			{
				return false;
			}
			FCorner First = { Origin.X, Origin.Y, Origin.Next(), 0 };
			Move(First.X, First.Y, Origin.Direction());
			FCorner Second = { Origin.X, Origin.Y, Origin.Previous(), 0 };
			Move(Second.X, Second.Y, (Origin.Direction() + 90) % 360);
			if (!IsAvailable(First) || !IsAvailable(Second))
			{
				return false;
			}
			MarkProcessed(First);
			MarkProcessed(Second);
			MarkProcessed(Origin);
			Out = { Origin.X, Origin.Y, Origin.Index, EQuadrantShape::LShape, 0 };
			return true;
		}

		bool IsAvailable(const FCorner& Corner) const
		{
			FCorner Shared[4];
			GetSharedCorners(Corner, Shared);
			for (const FCorner& Current : Shared)
			{
				if (!InBounds(Current.X, Current.Y) || Processed[CornerIndex(Current)])
				{
					return false;
				}
			}
			return HasPath(Corner.X, Corner.Y, Corner.Direction()) && HasPath(Corner.X, Corner.Y, (Corner.Direction() + 90) % 360);
		}

		bool HasPath(int32 X, int32 Y, int32 Direction) const
		{
			const FCellData& Cell = CellAt(X, Y);
			int32 Yaw = 0;
			YawFromFlags(Cell.Flags, Yaw);
			const int32 Local = (Direction - Yaw + 360) % 360;
			switch (Cell.Path)
			{
			case 1: return Local == 0 || Local == 180; // Straight
			case 2: return Local == 270;               // DeadEnd
			case 3: return Local == 0 || Local == 270; // Corner
			case 4: return true;                       // Crossroads
			case 5: return Local == 90 || Local == 180 || Local == 270; // TJunction
			case 8: return true;                       // OrientedCrossroads
			default: return false;
			}
		}

		void MarkProcessed(const FCorner& Corner)
		{
			if (InBounds(Corner.X, Corner.Y) && CellAt(Corner.X, Corner.Y).Type != Input.BuildingType)
			{
				Processed[CornerIndex(Corner)] = 1;
			}
		}

		int32 CornerIndex(const FCorner& Corner) const { return (Corner.Y * Input.MapWidth + Corner.X) * 4 + Corner.Index; }
		bool InBounds(int32 X, int32 Y) const { return X >= 0 && X < Input.MapWidth && Y >= 0 && Y < Input.MapHeight; }
		const FCellData& CellAt(int32 X, int32 Y) const { return Input.Cells[Y * Input.MapWidth + X]; }

		static void Move(int32& X, int32& Y, int32 Direction)
		{
			switch (Direction)
			{
			case 0: --Y; break;
			case 90: ++X; break;
			case 180: ++Y; break;
			default: --X; break;
			}
		}

		// The corners of the four cells around the grid vertex of a corner, starting with the corner itself.
		static void GetSharedCorners(const FCorner& Corner, FCorner (&Out)[4])
		{
			auto IsRight = [](int32 Index) { return Index == 0 || Index == 3; };
			auto IsBottom = [](int32 Index) { return Index == 0 || Index == 1; };
			const int32 VertexX = Corner.X + (IsRight(Corner.Index) ? 1 : 0);
			const int32 VertexY = Corner.Y + (IsBottom(Corner.Index) ? 1 : 0);
			for (int32 Step = 0; Step < 4; ++Step)
			{
				const int32 Index = (Corner.Index + Step) & 3;
				Out[Step] = { VertexX - (IsRight(Index) ? 1 : 0), VertexY - (IsBottom(Index) ? 1 : 0), Index, -90 * Step };
			}
		}

		const FElementLayoutInput& Input;
		TArray<uint8> Processed;
	};

	// Runs the passes in order. Every pass draws from its own stream.
	class FElementLayoutBuilder
	{
	public:
		FElementLayoutBuilder(const FElementLayoutInput& InInput, IClassSource& InClasses)
			: Input(InInput)
			, Classes(InClasses)
			, ContentStream(MakeStream(InInput.Seed, ERandomStream::ActorSelection))
		{
		}

		FElementLayout Build()
		{
			for (const FTileInstance& Tile : Input.Tiles)
			{
				FHostState& Host = Layout.Hosts.AddDefaulted_GetRef();
				Host.Name = FString::Printf(TEXT("Tile_%d_%d"), Tile.X, Tile.Y);
				Host.ClassPath = Tile.ClassPath;
				Host.Transform = Tile.Transform;
			}
			ActivateBorders();
			SelectVariations();
			PlaceQuadrants();
			for (int32 Index = 0; Index < Layout.Hosts.Num(); ++Index)
			{
				const FHostState& State = Layout.Hosts[Index];
				Hosts.Add({ State.Name, State.ClassPath, State.Transform, Index, &State });
			}
			const int32 HostCount = Hosts.Num();
			PlaceBasement(HostCount);
			RunRandomizers(HostCount);
			CollectSpawnPoints();
			PlaceGameplayElements();
			PlaceEdgeObjects();
			ApplyGeneratorRules();
			PlaceOtherElements();
			PlaceContent();
			return MoveTemp(Layout);
		}

	private:
		void AddPass(const FString& Name, int32 Target, int32 Candidates, int32 Placed)
		{
			Layout.Passes.Add({ Name, Target, Candidates, Placed });
		}

		// False when the class does not load.
		bool AddActor(const TCHAR* Category, const FString& Name, const FString& ClassPath, const FTransform& Transform)
		{
			if (!Classes.Find(ClassPath))
			{
				return false;
			}
			Layout.Actors.Add({ Category, Name, ClassPath, Transform });
			return true;
		}

		// A side of a border tile is active when the neighbour cell on that side is a Blocker.
		void ActivateBorders()
		{
			int32 Sides = 0, Active = 0;
			for (int32 Index = 0; Index < Input.Tiles.Num(); ++Index)
			{
				const FTileInstance& Tile = Input.Tiles[Index];
				const FClassTemplate* Class = Tile.bBlocker ? Classes.Find(Tile.ClassPath) : nullptr;
				if (!Class)
				{
					continue;
				}
				for (const TPair<FString, EDirection>& Border : Class->Borders)
				{
					int32 OffsetX = 0, OffsetY = 0;
					switch (Border.Value)
					{
					case EDirection::Up: OffsetY = -1; break;
					case EDirection::Down: OffsetY = 1; break;
					case EDirection::Left: OffsetX = -1; break;
					case EDirection::Right: OffsetX = 1; break;
					case EDirection::UpLeft: OffsetX = -1; OffsetY = -1; break;
					case EDirection::UpRight: OffsetX = 1; OffsetY = -1; break;
					case EDirection::DownLeft: OffsetX = -1; OffsetY = 1; break;
					case EDirection::DownRight: OffsetX = 1; OffsetY = 1; break;
					}
					if (Tile.Flags & FlagDiagonal) Swap(OffsetX, OffsetY);
					if (Tile.Flags & FlagHorizontal) OffsetX = -OffsetX;
					if (Tile.Flags & FlagVertical) OffsetY = -OffsetY;
					const int32 X = Tile.X + OffsetX;
					const int32 Y = Tile.Y + OffsetY;
					const bool bActive = X >= 0 && X < Input.MapWidth && Y >= 0 && Y < Input.MapHeight && Input.Cells[Y * Input.MapWidth + X].Type == Input.BlockerType;
					Layout.Hosts[Index].Activation.Add(Border.Key, bActive);
					++Sides;
					Active += bActive ? 1 : 0;
				}
			}
			AddPass(TEXT("BorderSides"), Active, Sides, Active);
		}

		// Variation spawners of a tile on a tagged cell use the first class of that tag that loads.
		void SelectVariations()
		{
			int32 Spawners = 0, Selected = 0;
			for (int32 Index = 0; Index < Input.Tiles.Num(); ++Index)
			{
				const FTileInstance& Tile = Input.Tiles[Index];
				const int32 Tag = Input.Cells[Tile.Y * Input.MapWidth + Tile.X].Tag;
				const FClassTemplate* Class = Tag != 0 ? Classes.Find(Tile.ClassPath) : nullptr;
				if (!Class)
				{
					continue;
				}
				for (const FTemplateComponent& Component : Class->Components)
				{
					if (Component.Kind != EComponentKind::VariationSpawner)
					{
						continue;
					}
					++Spawners;
					const TPair<int32, FString>* Variation = Component.Variations.FindByPredicate([this, Tag](const TPair<int32, FString>& Candidate) { return Candidate.Key == Tag && Classes.Find(Candidate.Value); });
					if (Variation)
					{
						Layout.Hosts[Index].Variations.Add(Component.Variable, Variation->Value);
						++Selected;
					}
				}
			}
			AddPass(TEXT("Variations"), Spawners, Spawners, Selected);
		}

		void PlaceQuadrants()
		{
			Layout.Quadrants = FindQuadrants(Input);
			TArray<int32> TileByCell;
			TileByCell.Init(INDEX_NONE, Input.Cells.Num());
			for (int32 Index = 0; Index < Input.Tiles.Num(); ++Index)
			{
				const FTileInstance& Tile = Input.Tiles[Index];
				for (int32 Y = Tile.Y; Y < Tile.Y + Tile.BlockHeight; ++Y)
				{
					for (int32 X = Tile.X; X < Tile.X + Tile.BlockWidth; ++X)
					{
						TileByCell[Y * Input.MapWidth + X] = Index;
					}
				}
			}

			// Weights decay with every use, per pool and map.
			TArray<FQuadrantCategory> Categories = Input.QuadrantCategories;
			FRandomStream Stream = MakeStream(Input.Seed, ERandomStream::QuadrantSelection);
			int32 Placed = 0;
			for (const FQuadrant& Quadrant : Layout.Quadrants)
			{
				const int32 CellIndex = Quadrant.Y * Input.MapWidth + Quadrant.X;
				const int32 TileIndex = TileByCell[CellIndex];
				const FClassTemplate* Class = TileIndex != INDEX_NONE ? Classes.Find(Input.Tiles[TileIndex].ClassPath) : nullptr;
				if (!Class)
				{
					continue;
				}
				// A single tile on a cell without flags can be turned by itself; its corners then follow its own flags.
				const FTileInstance& Tile = Input.Tiles[TileIndex];
				const bool bOwnYaw = !Tile.bBlocker && Tile.BlockWidth == 1 && Tile.BlockHeight == 1 && Input.Cells[CellIndex].Flags == 0;
				int32 CellYaw = 0;
				YawFromFlags(bOwnYaw ? Tile.Flags : Input.Cells[CellIndex].Flags, CellYaw);
				const TCHAR* CornerTag = CornerTags[(Quadrant.Corner - CellYaw / 90 + 4) % 4];
				for (const FTemplateComponent& Spawner : Class->Components)
				{
					if (Spawner.Kind != EComponentKind::Spawner || Spawner.Type != EElement::QuadrantSpawn || Spawner.Weight <= 0.0 || !HasTag(Spawner, CornerTag))
					{
						continue;
					}
					FQuadrantCategory* Category = nullptr;
					for (const FString& Tag : Spawner.Tags)
					{
						Category = Categories.FindByPredicate([&Tag](const FQuadrantCategory& Candidate) { return Candidate.Tag.Equals(Tag, ESearchCase::IgnoreCase); });
						if (Category)
						{
							break;
						}
					}
					if (!Category)
					{
						continue;
					}
					const EQuadrantShape PoolShape = Quadrant.Shape == EQuadrantShape::RectX || Quadrant.Shape == EQuadrantShape::RectY ? EQuadrantShape::Rect : Quadrant.Shape;
					TPair<EQuadrantShape, TArray<FWeightedClass>>* Pool = Category->Pools.FindByPredicate([PoolShape](const TPair<EQuadrantShape, TArray<FWeightedClass>>& Candidate) { return Candidate.Key == PoolShape; });
					FString ClassPath;
					if (!Pool || !SelectFromPool(Pool->Value, Stream, ClassPath))
					{
						continue;
					}
					// The game advances this stream ten times while it prepares the content of the selected piece.
					for (int32 Step = 0; Step < 10; ++Step)
					{
						Stream.GetUnsignedInt();
					}
					if (!Classes.Find(ClassPath))
					{
						continue;
					}
					FHostState Piece;
					Piece.Name = FString::Printf(TEXT("Quadrant_%d_%d_%d"), Quadrant.X, Quadrant.Y, Quadrant.Corner);
					Piece.ClassPath = ClassPath;
					Piece.Transform = OrientRoom(Spawner.Transform * Input.Tiles[TileIndex].Transform, Quadrant);
					Layout.Actors.Add({ TEXT("Quadrant"), Piece.Name, ClassPath, Piece.Transform });
					Layout.Hosts.Add(MoveTemp(Piece));
					++Placed;
					break;
				}
			}
			AddPass(TEXT("Quadrant"), Layout.Quadrants.Num(), Layout.Quadrants.Num(), Placed);
		}

		static bool HasTag(const FTemplateComponent& Component, const TCHAR* Tag)
		{
			return Component.Tags.ContainsByPredicate([Tag](const FString& Candidate) { return Candidate.Equals(Tag, ESearchCase::IgnoreCase); });
		}

		// One draw. The selected entry's weight is multiplied by the decay.
		bool SelectFromPool(TArray<FWeightedClass>& Pool, FRandomStream& Stream, FString& OutClassPath) const
		{
			// The draw precedes the check for an empty pool.
			const float Fraction = Stream.GetFraction();
			double Total = 0.0;
			for (const FWeightedClass& Item : Pool)
			{
				Total += FMath::Max(0.f, Item.Weight);
			}
			if (Total <= 0.0)
			{
				return false;
			}
			float Remaining = Fraction * static_cast<float>(Total);
			for (FWeightedClass& Item : Pool)
			{
				if (Item.Weight <= 0.f)
				{
					continue;
				}
				if (Remaining <= Item.Weight)
				{
					OutClassPath = Item.ClassPath;
					Item.Weight *= Input.QuadrantWeightDecay;
					return true;
				}
				Remaining -= Item.Weight;
			}
			return false;
		}

		// Yaw along the room's long axis, then the yaw the sixth tilemap layer forces when it fits the shape.
		FTransform OrientRoom(FTransform Transform, const FQuadrant& Quadrant) const
		{
			auto Normalize = [](int32 Yaw) { return (Yaw % 360 + 360) % 360; };
			int32 Yaw = Normalize(FMath::RoundToInt32(Transform.Rotator().Yaw) + Quadrant.RotationOffset);
			if ((Quadrant.Shape == EQuadrantShape::RectX && Yaw % 180 != 0) || (Quadrant.Shape == EQuadrantShape::RectY && Yaw % 180 == 0))
			{
				Yaw = (Yaw + 90) % 360;
			}

			FVector Location = Transform.GetLocation();
			// Position relative to the centre of cell (0, 0).
			const double GridX = Location.X - Input.CellOrigin.X;
			const double GridY = Location.Y - Input.CellOrigin.Y;
			const int32 CellX = static_cast<int32>(GridX / Input.TileSize.X);
			const int32 CellY = static_cast<int32>(GridY / Input.TileSize.Y);
			if (CellX >= 0 && CellX < Input.MapWidth && CellY >= 0 && CellY < Input.MapHeight)
			{
				int32 Forced = -1;
				switch (Input.Cells[CellY * Input.MapWidth + CellX].QuadrantRotation)
				{
				case 1: Forced = 0; break;
				case 2: Forced = 180; break;
				case 3: Forced = 270; break;
				case 4: Forced = 90; break;
				default: break;
				}
				const bool bFitsAxis = Quadrant.Shape == EQuadrantShape::RectX ? Forced % 180 == 0 : Quadrant.Shape == EQuadrantShape::RectY ? Forced % 180 == 90 : true;
				if (Forced >= 0 && bFitsAxis && Forced != Yaw)
				{
					// Turning a two cell room around its corner moves it to the other cell.
					if (Quadrant.Shape == EQuadrantShape::RectX)
					{
						Location.X += Forced == 0 ? -Input.TileSize.X : Input.TileSize.X;
					}
					else if (Quadrant.Shape == EQuadrantShape::RectY)
					{
						Location.Y += Forced == 90 ? -Input.TileSize.Y : Input.TileSize.Y;
					}
					Yaw = Forced;
				}
			}
			Transform.SetLocation(Location);
			Transform.SetRotation(FRotator(0.0, Yaw, 0.0).Quaternion());
			return Transform;
		}

		// One basement for the map; basement attachments use their activated elements on its tile or piece and the deactivated ones elsewhere.
		void PlaceBasement(int32 HostCount)
		{
			TArray<FSpawnPoint> Candidates;
			for (int32 Index = 0; Index < HostCount; ++Index)
			{
				const FClassTemplate* Class = Classes.Find(Hosts[Index].ClassPath);
				if (!Class)
				{
					continue;
				}
				for (const FTemplateComponent& Component : Class->Components)
				{
					if (Component.Kind != EComponentKind::Spawner || Component.Type != EElement::MeatLocker_Big || Component.SpawnCountMax == 0
						|| !Component.Activated.ContainsByPredicate([](const FWeightedClass& Element) { return Element.Weight > 0.f && !Element.ClassPath.IsEmpty(); }))
					{
						continue;
					}
					FSpawnPoint& Point = Candidates.AddDefaulted_GetRef();
					Point.Component = &Component;
					Point.Transform = Component.Transform * Hosts[Index].Transform;
					Point.Host = Index;
				}
			}
			TArray<const FSpawnPoint*> CandidatePointers;
			for (const FSpawnPoint& Point : Candidates)
			{
				CandidatePointers.Add(&Point);
			}
			TArray<const FSpawnPoint*> Selected;
			if (!Input.bCue4ParseRules)
			{
				// The basement is where the tile layout put its tile: that tile's first spawner with a basement.
				if (const FSpawnPoint* const* Lair = CandidatePointers.FindByPredicate([this](const FSpawnPoint* Point) { return Point->Host < Input.Tiles.Num() && Input.Tiles[Point->Host].bBasement; }))
				{
					Selected.Add(*Lair);
				}
			}
			else
			{
				FRandomStream Stream = MakeStream(Input.Seed, ERandomStream::BasementSelection);
				Selected = FPopulation(CandidatePointers, FPopulationSettings()).Select(1, 1, 0.f, Stream);
			}

			FRandomStream ElementStream = MakeStream(Input.Seed, ERandomStream::ActorSelection);
			int32 Placed = 0;
			if (Selected.Num() > 0)
			{
				const FString ClassPath = SelectClass(Selected[0]->Component->Activated, FString(), ElementStream);
				if (AddActor(TEXT("Basement"), TEXT("Basement"), ClassPath, Selected[0]->Transform))
				{
					Hosts.Add({ TEXT("Basement"), ClassPath, Selected[0]->Transform, Hosts.Num(), nullptr });
					BasementLocation = Selected[0]->Transform.GetLocation() + Selected[0]->Transform.GetRotation().RotateVector(FVector(330.0, 210.0, 20.0));
					bHasBasement = true;
					Placed = 1;
				}
			}
			AddPass(TEXT("Basement"), 1, Candidates.Num(), Placed);

			// The other spawners of a basement put their deactivated element, a floor or a cap, in its place.
			for (int32 Index = 0; Index < HostCount && !Input.bCue4ParseRules; ++Index)
			{
				const FClassTemplate* Class = Classes.Find(Hosts[Index].ClassPath);
				if (!Class)
				{
					continue;
				}
				for (const FTemplateComponent& Component : Class->Components)
				{
					if (Component.Kind != EComponentKind::Spawner || Component.Type != EElement::MeatLocker_Big || Component.SpawnCountMax < 0 || Component.Deactivated.IsEmpty()
						|| (Selected.Num() > 0 && Selected[0]->Component == &Component && Selected[0]->Host == Index))
					{
						continue;
					}
					const FString ClassPath = SelectClass(Component.Deactivated, FString(), ElementStream);
					const FString Name = Hosts[Index].Name + TEXT("_") + Component.Variable;
					const FTransform Transform = Component.Transform * Hosts[Index].Transform;
					if (AddActor(TEXT("Basement_Attachments"), Name, ClassPath, Transform))
					{
						Hosts.Add({ Name, ClassPath, Transform, Index, nullptr });
					}
				}
			}

			int32 Attachments = 0, AttachmentsPlaced = 0;
			for (int32 Index = 0; Index < HostCount; ++Index)
			{
				const FClassTemplate* Class = Classes.Find(Hosts[Index].ClassPath);
				if (!Class)
				{
					continue;
				}
				for (const FTemplateComponent& Component : Class->Components)
				{
					if (Component.Kind != EComponentKind::Spawner || Component.Type != EElement::Basement_Attachments)
					{
						continue;
					}
					++Attachments;
					const bool bBasementHost = Selected.Num() > 0 && Selected[0]->Host == Index;
					const FString ClassPath = SelectClass(bBasementHost ? Component.Activated : Component.Deactivated, FString(), ElementStream);
					const FString Name = Hosts[Index].Name + TEXT("_") + Component.Variable;
					const FTransform Transform = Component.Transform * Hosts[Index].Transform;
					if (AddActor(TEXT("Basement_Attachments"), Name, ClassPath, Transform))
					{
						Hosts.Add({ Name, ClassPath, Transform, Index, nullptr });
						++AttachmentsPlaced;
					}
				}
			}
			AddPass(TEXT("Basement_Attachments"), Attachments, Attachments, AttachmentsPlaced);
		}

		// Spawner variables of each randomizer. The scripts draw random bools from the stream.
		static TMap<FString, TArray<FString>> ReadRandomizerSpawners(const FClassTemplate& Class, FRandomStream& Stream)
		{
			TMap<FString, TArray<FString>> Bindings = Class.RandomizerSpawners;
			for (const TArray<FScriptOp>& Script : Class.RandomizerScripts)
			{
				TMap<FString, bool> Bools;
				TMap<FString, TArray<FString>> Arrays;
				for (int32 Index = 0; Index < Script.Num(); ++Index)
				{
					const FScriptOp& Op = Script[Index];
					switch (Op.Kind)
					{
					case FScriptOp::EKind::RandomBool:
						Bools.Add(Op.Name, Stream.GetFraction() >= 0.5f);
						break;
					case FScriptOp::EKind::JumpIfNot:
						if (const bool* Value = Bools.Find(Op.Name); Value && !*Value)
						{
							Index = FMath::Max(Index, Op.Target - 1);
						}
						break;
					case FScriptOp::EKind::Jump:
						Index = FMath::Max(Index, Op.Target - 1);
						break;
					case FScriptOp::EKind::SetArray:
						Arrays.Add(Op.Name, Op.Items);
						break;
					case FScriptOp::EKind::Assign:
						if (const TArray<FString>* Spawners = Arrays.Find(Op.Source))
						{
							if (TArray<FString>* Binding = Bindings.Find(Op.Name))
							{
								*Binding = *Spawners;
							}
						}
						break;
					}
				}
			}
			return Bindings;
		}

		// A randomizer activates some of its spawners and can replace their elements. Generic spawners spawn here; the other types keep the result for their own pass.
		void RunRandomizers(int32 HostCount)
		{
			struct FContent
			{
				const FTemplateComponent* Component = nullptr;
				const TArray<FWeightedClass>* Elements = nullptr;
			};
			FRandomStream PassStream = MakeStream(Input.Seed, ERandomStream::ActorSelection);
			FRandomStream TileSeeds = MakeStream(Input.Seed, ERandomStream::TileSeeds);
			int32 Randomizers = 0, Spawners = 0, Placed = 0;
			for (int32 HostIndex = 0; HostIndex < HostCount; ++HostIndex)
			{
				const FHost Host = Hosts[HostIndex];
				// Every tile has a stream of its own; its construction script and its randomizers share it.
				const bool bTileStream = !Input.bCue4ParseRules && HostIndex < Input.Tiles.Num();
				FRandomStream TileStream(TileSeeds.GetCurrentSeed());
				TileSeeds.GetUnsignedInt();
				FRandomStream& Stream = bTileStream ? TileStream : PassStream;
				const FClassTemplate* Class = Classes.Find(Host.ClassPath);
				if (!Class || !Class->Components.ContainsByPredicate([](const FTemplateComponent& Component) { return Component.Kind == EComponentKind::Randomizer; }))
				{
					continue;
				}
				FRandomStream ScriptStream = Stream;
				const TMap<FString, TArray<FString>> Bindings = ReadRandomizerSpawners(*Class, bTileStream ? Stream : ScriptStream);
				FHostState& State = Layout.Hosts[HostIndex];
				TMap<FString, FContent> Contents;
				for (const FTemplateComponent& Randomizer : Class->Components)
				{
					const TArray<FString>* Names = Randomizer.Kind == EComponentKind::Randomizer ? Bindings.Find(Randomizer.Variable) : nullptr;
					if (!Names || Randomizer.MaxPopulation <= 0 || Randomizer.MaxPopulation < Randomizer.MinPopulation)
					{
						continue;
					}
					++Randomizers;
					TArray<FSpawnPoint> Points;
					for (const FString& Name : *Names)
					{
						const FTemplateComponent* Spawner = Class->Components.FindByPredicate([&Name](const FTemplateComponent& Component) { return Component.Kind == EComponentKind::Spawner && Component.Variable == Name; });
						if (Spawner)
						{
							FSpawnPoint& Point = Points.AddDefaulted_GetRef();
							Point.Component = Spawner;
							Point.Transform = Spawner->Transform * Host.Transform;
						}
					}
					// The game leaves a randomizer without spawners before its first draw.
					if (Points.IsEmpty() && !Input.bCue4ParseRules)
					{
						continue;
					}
					// A script can name a spawner twice: it is drawn once, but both entries count towards the population and take a content list.
					TArray<const FSpawnPoint*> PointPointers;
					for (const FSpawnPoint& Point : Points)
					{
						if (!PointPointers.ContainsByPredicate([&Point](const FSpawnPoint* Other) { return Other->Component == Point.Component; }))
						{
							PointPointers.Add(&Point);
						}
					}
					Spawners += PointPointers.Num();
					const int32 Minimum = FMath::Clamp(Randomizer.MinPopulation, 0, Points.Num());
					const int32 Maximum = FMath::Clamp(Randomizer.MaxPopulation, Minimum, Points.Num());
					const int32 Count = Minimum + static_cast<int32>(Stream.GetFraction() * (Maximum - Minimum + 1));
					TArray<const FSpawnPoint*> Selected;
					if (!Input.bCue4ParseRules)
					{
						TArray<double> Weights;
						for (const FSpawnPoint& Point : Points)
						{
							Weights.Add(Point.GetWeight());
						}
						FWeightTree Tree(Weights);
						for (int32 Step = 0; Step < Count; ++Step)
						{
							const int32 Pick = Tree.Pick(Stream);
							if (Pick == INDEX_NONE)
							{
								break;
							}
							Selected.Add(&Points[Pick]);
						}
					}
					else
					{
						Selected = FPopulation(PointPointers, FPopulationSettings()).SelectCount(Count, 0.f, Stream);
					}
					int32 ActiveIndex = 0, InactiveIndex = 0;
					for (const FSpawnPoint& Point : Points)
					{
						const bool bActive = Selected.ContainsByPredicate([&Point](const FSpawnPoint* Other) { return Other->Component == Point.Component; });
						const TArray<TArray<FWeightedClass>>& Lists = bActive ? Randomizer.ActivatedLists : Randomizer.DeactivatedLists;
						int32& ListIndex = bActive ? ActiveIndex : InactiveIndex;
						const TArray<FWeightedClass>* Elements = Lists.IsEmpty() ? nullptr : &Lists[FMath::Min(ListIndex, Lists.Num() - 1)];
						++ListIndex;

						const FString& Name = Point.Component->Variable;
						if (Point.Component->Type != EElement::Generic)
						{
							State.Activation.Add(Name, bActive);
							if (Elements)
							{
								State.Elements.Add(Name, Elements);
							}
							continue;
						}
						State.Activation.Add(Name, false);
						Contents.Add(Name, { Point.Component, Elements ? Elements : bActive ? &Point.Component->Activated : &Point.Component->Deactivated });
					}
				}
				for (const TPair<FString, FContent>& Content : Contents)
				{
					const FString ClassPath = SelectClass(*Content.Value.Elements, FString(), PassStream);
					const FString Name = Host.Name + TEXT("_") + Content.Key;
					const FTransform Transform = Content.Value.Component->Transform * Host.Transform;
					if (AddActor(TEXT("Randomized"), Name, ClassPath, Transform))
					{
						Hosts.Add({ Name, ClassPath, Transform, HostIndex, nullptr });
						++Placed;
					}
				}
			}
			AddPass(TEXT("Randomized"), Randomizers, Spawners, Placed);
		}

		// The class a component puts at its place without a pass of its own: a child actor, a variation, or the element of an active generic spawner. Empty when there is none.
		FString GetNestedClass(const FTemplateComponent& Component, const FString& Name, const FHostState* State)
		{
			if (State)
			{
				if (const FString* Variation = State->Variations.Find(Component.Variable))
				{
					return *Variation;
				}
			}
			if (Component.Kind == EComponentKind::ChildActor)
			{
				return Component.ChildClass;
			}
			if (Component.Kind == EComponentKind::VariationSpawner)
			{
				return IsEventAsset(Component.ChildClass) ? FString() : Component.ChildClass;
			}
			if (Component.Kind != EComponentKind::Spawner || Component.Type != EElement::Generic)
			{
				return FString();
			}
			const bool* Override = State ? State->Activation.Find(Component.Variable) : nullptr;
			if (!(Override ? *Override : Component.bActivatedByDefault) || Component.Tags.ContainsByPredicate([](const FString& Tag) { return Tag.StartsWith(TEXT("Quadrant_"), ESearchCase::CaseSensitive); }))
			{
				return FString();
			}
			if (const FString* Known = ContentClasses.Find(Name))
			{
				return *Known;
			}
			FString ClassPath;
			if (Component.Activated.Num() == 1)
			{
				ClassPath = HasUsableWeight(Component.Activated[0]) ? Component.Activated[0].ClassPath : FString();
			}
			else if (Component.Activated.Num() > 1)
			{
				ClassPath = SelectClass(Component.Activated, FString(), ContentStream);
			}
			if (IsEventAsset(ClassPath))
			{
				ClassPath.Reset();
			}
			ContentClasses.Add(Name, ClassPath);
			return ClassPath;
		}

		// Calls OnComponent(Component, Transform, Name, bActive, bDirect) for every component of the class tree and OnNested(Component, ClassPath, Transform, Name, bDirect) for every nested class.
		template <typename FOnComponent, typename FOnNested>
		void VisitClassTree(const FString& ClassPath, const FString& Name, const FTransform& Transform, const FHostState* State, TArray<FString>& Ancestry, const FOnComponent& OnComponent, const FOnNested& OnNested)
		{
			const FClassTemplate* Class = Classes.Find(ClassPath);
			if (!Class || Ancestry.Num() >= MaxClassDepth || Ancestry.Contains(Class->ClassPath))
			{
				return;
			}
			const bool bDirect = Ancestry.IsEmpty();
			Ancestry.Add(Class->ClassPath);
			for (const FTemplateComponent& Component : Class->Components)
			{
				const bool* Override = State ? State->Activation.Find(Component.Variable) : nullptr;
				const FTransform ComponentTransform = Component.Transform * Transform;
				const FString ComponentName = Name + TEXT("_") + Component.Variable;
				if (Override && !*Override)
				{
					if (!Input.bCue4ParseRules)
					{
						OnComponent(Component, ComponentTransform, ComponentName, false, bDirect);
					}
					continue;
				}
				OnComponent(Component, ComponentTransform, ComponentName, Override ? *Override : Component.Kind != EComponentKind::Spawner || Component.bActivatedByDefault, bDirect);
				const FString NestedClass = GetNestedClass(Component, ComponentName, State);
				if (!NestedClass.IsEmpty() && Classes.Find(NestedClass))
				{
					OnNested(Component, NestedClass, ComponentTransform, ComponentName, bDirect);
					VisitClassTree(NestedClass, ComponentName, ComponentTransform, nullptr, Ancestry, OnComponent, OnNested);
				}
			}
			Ancestry.Pop();
		}

		void CollectSpawnPoints()
		{
			for (int32 Index = 0; Index < Hosts.Num(); ++Index)
			{
				const FHost& Host = Hosts[Index];
				const TArray<FString> UnselectedPoints = Input.bCue4ParseRules ? TArray<FString>() : FindUnselectedPoints(Host.ClassPath);
				int32 NameStart = INDEX_NONE;
				Host.ClassPath.FindLastChar(TEXT('.'), NameStart);
				const FString ClassName = Host.ClassPath.RightChop(NameStart + 1);
				TArray<FString> Ancestry;
				VisitClassTree(Host.ClassPath, Host.Name, Host.Transform, Host.State, Ancestry,
					[this, &Host, &UnselectedPoints, &ClassName, Index](const FTemplateComponent& Component, const FTransform& Transform, const FString& Name, bool bActive, bool bDirect)
					{
						if ((Component.Kind != EComponentKind::Spawner && Component.Kind != EComponentKind::SpawnPoint) || (bDirect && UnselectedPoints.Contains(Component.Variable)))
						{
							return;
						}
						FSpawnPoint& Point = SpawnPoints.AddDefaulted_GetRef();
						Point.Component = &Component;
						Point.Transform = Transform;
						Point.bActive = bActive;
						Point.Name = Name;
						Point.Host = Index;
						Point.Owner = Host.Owner;
						Point.bDirect = bDirect;
						if (bDirect && Host.State)
						{
							const TArray<FWeightedClass>* const* Elements = Host.State->Elements.Find(Component.Variable);
							Point.Elements = Elements ? *Elements : nullptr;
							Point.bLostRandomizer = !bActive && Host.State->Activation.Find(Component.Variable);
						}
						if (bDirect)
						{
							// Of two tiles of a class, the one that spawned later has the lower name number.
							Point.SortKey = FString::Printf(TEXT("%s%s_%d"), *Component.Variable, *ClassName, MAX_int32 - Index);
						}
					},
					[](const FTemplateComponent&, const FString&, const FTransform&, const FString&, bool) {});
			}
		}

		// Points a selector of the class switches off. The game draws among the points of a selector but does not stop at the hit, so with equal weights the last one stays.
		TArray<FString> FindUnselectedPoints(const FString& ClassPath)
		{
			TArray<FString> Result;
			const FClassTemplate* Class = Classes.Find(ClassPath);
			for (int32 Index = 0; Class && Index < Class->PointSelectors.Num(); ++Index)
			{
				FString Last;
				for (const FTemplateComponent& Component : Class->Components)
				{
					if (Component.Kind != EComponentKind::SpawnPoint || !(Component.Weight > 0.0) || !Class->PointSelectors[Index].Contains(Component.Variable) || Result.Contains(Component.Variable))
					{
						continue;
					}
					if (!Last.IsEmpty())
					{
						Result.Add(Last);
					}
					Last = Component.Variable;
				}
			}
			return Result;
		}

		TArray<const FSpawnPoint*> FindSpawners(EElement Type, bool bActiveOnly) const
		{
			TArray<const FSpawnPoint*> Result;
			for (const FSpawnPoint& Point : SpawnPoints)
			{
				if (Point.IsSpawner(Type) && !Point.bLostRandomizer && (!bActiveOnly || Point.bActive))
				{
					Result.Add(&Point);
				}
			}
			return Result;
		}

		int32 PlaceSelected(EElement Type, const TArray<const FSpawnPoint*>& Points, const FString& DefaultClass, FRandomStream& Stream)
		{
			int32 Placed = 0;
			for (const FSpawnPoint* Point : Points)
			{
				FString ClassPath = SelectClass(Point->GetElements(), Point->Elements ? FString() : DefaultClass, Stream);
				if (ClassPath.IsEmpty() && !Input.bCue4ParseRules)
				{
					// The game gives a selected spawner the class of its population, or takes the first element when no element has a weight.
					ClassPath = !DefaultClass.IsEmpty() || Point->GetElements().IsEmpty() ? DefaultClass : Point->GetElements()[0].ClassPath;
				}
				Placed += AddActor(GetElementName(Type), Point->Name, ClassPath, Point->Transform) ? 1 : 0;
			}
			return Placed;
		}

		// The populations by the game's rules. The game registers the spawners and points of tiles and pieces; those of Blueprints nested in them follow their default.
		void PlaceGameplayElementsOfGame()
		{
			const FPopulationSettings& Settings = Input.Settings;
			FRandomStream ElementStream = MakeStream(Input.Seed, ERandomStream::ActorSelection);
			TArray<const FSpawnPoint*> Chosen;
			TArray<EElement> Types;
			const int32 FirstActor = Layout.Actors.Num();

			auto Finish = [&](EElement Type, int32 Target, const FGamePopulation& Population, int32 Candidates, const FString& DefaultClass)
			{
				AddPass(GetElementName(Type), Target, Candidates, PlaceSelected(Type, Population.GetSelected(), DefaultClass, ElementStream));
				Chosen.Append(Population.GetSelected());
				Types.Add(Type);
			};

			{
				const TArray<const FSpawnPoint*> Spawners = FindRegistered(EElement::Hatch);
				FGamePopulation Population(Spawners, Settings);
				FRandomStream Stream = MakeStream(Input.Seed, ERandomStream::HatchSelection);
				Population.SelectCount(Input.HatchCount, Settings.HatchProximity, Settings.OutOfProximityFactor, true, Stream);
				Finish(EElement::Hatch, Input.HatchCount, Population, Spawners.Num(), FString());
			}

			{
				FRandomStream CountStream = MakeStream(Input.Seed, ERandomStream::ChestCount);
				const float CurveValue = Input.ChestCurve ? Input.ChestCurve(CountStream.GetFraction()) : 0.f;
				const int32 Count = FMath::Max(0, static_cast<int32>(FMath::RoundHalfFromZero(CurveValue)) + Input.ChestCountModifier);
				const TArray<const FSpawnPoint*> Spawners = FindRegistered(EElement::Searchable);
				FGamePopulation Population(Spawners, Settings);
				Population.RaiseWeights(1.0);
				FRandomStream Stream = MakeStream(Input.Seed, EElement::Searchable);
				// The first chest is a population of its own; each population draws its number first.
				Stream.GetFraction();
				Population.SelectCount(FMath::Min(Count, 1), Settings.ChestProximity, Settings.OutOfProximityFactor, true, Stream);
				Stream.GetFraction();
				Population.SelectCount(FMath::Max(0, Count - 1), Settings.ChestProximity, Settings.OutOfProximityFactor, true, Stream);
				Finish(EElement::Searchable, Count, Population, Spawners.Num(), FString());
			}

			for (const FPopulationRange& Range : Input.Managed)
			{
				const int32 Minimum = FMath::Max(0, Range.Min);
				const int32 Maximum = FMath::Max(0, Range.Max);
				const TArray<const FSpawnPoint*> Spawners = FindRegistered(Range.Type);
				FGamePopulation Population(Spawners, Settings);
				if (Range.Type == EElement::MeatLocker_Small && bHasBasement)
				{
					Population.AdjustWeights(BasementLocation, Settings.HookProximityToBasement, 0.f);
				}
				FRandomStream Stream = MakeStream(Input.Seed, Range.Type);
				Population.SelectSpaced(Minimum, Maximum, FMath::Max(0.f, Range.MinDistance), Stream);
				Finish(Range.Type, Minimum, Population, Spawners.Num(), Range.DefaultClass);
			}

			PlaceGenerators();

			for (const FPopulationRange& Range : Input.Populations)
			{
				if (!IsGamePopulation(Range))
				{
					continue;
				}
				const TArray<const FSpawnPoint*> Spawners = FindRegistered(Range.Type);
				FGamePopulation Population(Spawners, Settings);
				FRandomStream Stream = MakeStream(Input.Seed, Range.Type);
				const int32 Minimum = FMath::Max(0, Range.Min);
				const int32 Maximum = FMath::Max(Minimum, Range.Max);
				const int32 Count = Spawners.IsEmpty() ? 0 : Minimum + static_cast<int32>(Stream.GetFraction() * (Maximum - Minimum + 1));
				Population.SelectCount(Count, Range.Type == EElement::Totems ? Settings.TotemProximity : 0.f, Settings.OutOfProximityFactor, Range.Type == EElement::Totems, Stream);
				Finish(Range.Type, Count, Population, Spawners.Num(), Range.DefaultClass);
			}

			Types.Add(EElement::BreakableWalls);
			PlaceUnselected(Types, Chosen, FirstActor, ElementStream);
		}

		// Theme spawners have no count of their own: all of them spawn.
		static bool IsGamePopulation(const FPopulationRange& Range)
		{
			return Range.Type != EElement::ThemeSpawner && Range.Type != EElement::Searchable;
		}

		int32 GetGeneratorCount() const
		{
			if (Input.GeneratorCount > 0)
			{
				return Input.GeneratorCount;
			}
			const int32 Players = FMath::Min(FMath::Max(Input.PlayerCount, 1), Input.MaxSurvivors + Input.MaxKillers);
			return FMath::Max(1, Players + Input.ExtraGeneratorCount - Input.MaxKillers);
		}

		void PlaceGenerators()
		{
			TArray<const FSpawnPoint*> Points;
			for (const FSpawnPoint& Point : SpawnPoints)
			{
				if (Point.Component->Kind == EComponentKind::SpawnPoint && Point.Component->bInteractable && IsRegistered(Point))
				{
					Points.Add(&Point);
				}
			}
			FGamePopulation Population(Points, Input.Settings);
			FRandomStream Stream = MakeProceduralStream(Input.Seed, static_cast<int32>(ERandomStream::SpawnPoints) + InteractablePointType);
			const int32 Count = GetGeneratorCount();
			// The game passes no factor for near points here, so they always drop out.
			Population.SelectCount(Count, Input.Settings.GeneratorProximity, 0.f, true, Stream);
			GeneratorPoints = Population.GetSelected();
			int32 Placed = 0;
			for (const FSpawnPoint* Point : GeneratorPoints)
			{
				Placed += AddActor(TEXT("Generator"), Point->Name, Point->Component->bNoPole ? Input.GeneratorNoPoleClass : Input.GeneratorClass, Point->Transform) ? 1 : 0;
			}
			AddPass(TEXT("Generator"), Count, Points.Num(), Placed);
		}

		// Spawners of these types that took no part in a selection spawn when they are active; an inactive one spawns its deactivated element.
		// The actors placed since FirstActor bring active spawners of their own.
		void PlaceUnselected(const TArray<EElement>& Types, const TArray<const FSpawnPoint*>& Chosen, int32 FirstActor, FRandomStream& Stream)
		{
			int32 Candidates = 0, Placed = 0;
			for (const FSpawnPoint& Point : SpawnPoints)
			{
				const EElement Type = Point.Component->Type;
				if (Point.Component->Kind != EComponentKind::Spawner || Point.Component->SpawnCountMax < 0 || !Types.Contains(Type) || Chosen.Contains(&Point))
				{
					continue;
				}
				const bool bActive = Point.bActive && (Type == EElement::BreakableWalls || !IsRegistered(Point));
				const TArray<FWeightedClass>& Elements = bActive || Point.bLostRandomizer ? Point.GetElements() : Point.Component->Deactivated;
				if (Elements.IsEmpty() || (Point.bLostRandomizer && !Point.Elements))
				{
					continue;
				}
				++Candidates;
				Placed += AddActor(GetElementName(Type), Point.Name, SelectClass(Elements, FString(), Stream), Point.Transform) ? 1 : 0;
			}
			int32 RoundEnd = Layout.Actors.Num();
			for (int32 Index = FirstActor, Depth = 0; Index < RoundEnd && Depth < MaxClassDepth;)
			{
				const FActorPlacement Actor = Layout.Actors[Index];
				TArray<FString> Ancestry;
				VisitClassTree(Actor.ClassPath, Actor.Name, Actor.Transform, nullptr, Ancestry,
					[&](const FTemplateComponent& Component, const FTransform& Transform, const FString& Name, bool bActive, bool)
					{
						if (Component.Kind == EComponentKind::Spawner && bActive && Component.SpawnCountMax >= 0 && Types.Contains(Component.Type) && !Component.Activated.IsEmpty())
						{
							++Candidates;
							Placed += AddActor(GetElementName(Component.Type), Name, SelectClass(Component.Activated, FString(), Stream), Transform) ? 1 : 0;
						}
					},
					[](const FTemplateComponent&, const FString&, const FTransform&, const FString&, bool) {});
				if (++Index == RoundEnd)
				{
					RoundEnd = Layout.Actors.Num();
					++Depth;
				}
			}
			AddPass(TEXT("FixedElements"), Candidates, Candidates, Placed);
		}

		bool IsRegistered(const FSpawnPoint& Point) const
		{
			return Point.bDirect && Point.Host < Layout.Hosts.Num() && Point.GetWeight() > 0.0;
		}

		TArray<const FSpawnPoint*> FindRegistered(EElement Type) const
		{
			TArray<const FSpawnPoint*> Result;
			for (const FSpawnPoint& Point : SpawnPoints)
			{
				if (Point.Component->Kind == EComponentKind::Spawner && Point.Component->Type == Type && IsRegistered(Point))
				{
					Result.Add(&Point);
				}
			}
			return Result;
		}

		void PlaceGameplayElements()
		{
			if (!Input.bCue4ParseRules)
			{
				PlaceGameplayElementsOfGame();
				return;
			}
			const FPopulationSettings& Settings = Input.Settings;
			FRandomStream ElementStream = MakeStream(Input.Seed, ERandomStream::ActorSelection);

			for (const FPopulationRange& Range : Input.Populations)
			{
				if (Range.Type != EElement::Totems)
				{
					continue;
				}
				FRandomStream Stream = MakeStream(Input.Seed, Range.Type);
				const int32 Minimum = FMath::Max(0, Range.Min);
				const int32 Maximum = FMath::Max(Minimum, Range.Max);
				const int32 Count = Minimum + static_cast<int32>(Stream.GetFraction() * (Maximum - Minimum + 1));
				const TArray<const FSpawnPoint*> Spawners = FindSpawners(Range.Type, false);
				const TArray<const FSpawnPoint*> Selected = FPopulation(Spawners, Settings).SelectCount(Count, Settings.TotemProximity, Stream);
				AddPass(GetElementName(Range.Type), Count, Spawners.Num(), PlaceSelected(Range.Type, Selected, Range.DefaultClass, ElementStream));
			}

			for (const FPopulationRange& Range : Input.Managed)
			{
				if (Range.Type != EElement::MeatLocker_Small && Range.Type != EElement::Bookshelves)
				{
					continue;
				}
				FRandomStream Stream = MakeStream(Input.Seed, Range.Type);
				const int32 Minimum = FMath::Max(0, Range.Min);
				const int32 Maximum = FMath::Max(Minimum, Range.Max);
				const TArray<const FSpawnPoint*> Spawners = FindSpawners(Range.Type, true);
				FPopulation Population(Spawners, Settings);
				if (Range.Type == EElement::MeatLocker_Small && bHasBasement)
				{
					Population.AdjustWeights(BasementLocation, Settings.HookProximityToBasement, Settings.MapWidth, 0.f);
				}
				const TArray<const FSpawnPoint*> Selected = Population.Select(Minimum, Maximum, FMath::Max(0.f, Range.MinDistance) * static_cast<float>(Input.TileSize.X), Stream);
				AddPass(GetElementName(Range.Type), Maximum, Spawners.Num(), PlaceSelected(Range.Type, Selected, Range.DefaultClass, ElementStream));
			}

			{
				FRandomStream CountStream = MakeStream(Input.Seed, ERandomStream::ChestCount);
				const float CurveValue = Input.ChestCurve ? Input.ChestCurve(CountStream.GetFraction()) : 0.f;
				const int32 Count = FMath::Max(0, static_cast<int32>(FMath::RoundHalfFromZero(CurveValue)) + Input.ChestCountModifier);
				FRandomStream Stream = MakeStream(Input.Seed, EElement::Searchable);
				Stream.GetFraction();
				const TArray<const FSpawnPoint*> Spawners = FindSpawners(EElement::Searchable, false);
				const TArray<const FSpawnPoint*> Selected = FPopulation(Spawners, Settings).SelectCount(Count, Settings.ChestProximity, Stream);
				AddPass(GetElementName(EElement::Searchable), Count, Spawners.Num(), PlaceSelected(EElement::Searchable, Selected, FString(), ElementStream));
			}

			{
				TArray<const FSpawnPoint*> Spawners = FindSpawners(EElement::BreakableWalls, true);
				Spawners.RemoveAll([](const FSpawnPoint* Point) { return !(Point->GetWeight() > 0.0); });
				AddPass(GetElementName(EElement::BreakableWalls), Spawners.Num(), Spawners.Num(), PlaceSelected(EElement::BreakableWalls, Spawners, FString(), ElementStream));
			}

			{
				TArray<const FSpawnPoint*> Points;
				for (const FSpawnPoint& Point : SpawnPoints)
				{
					if (Point.Component->Kind == EComponentKind::SpawnPoint && Point.Component->bInteractable)
					{
						Points.Add(&Point);
					}
				}
				FRandomStream Stream = MakeStream(Input.Seed, ERandomStream::Default);
				const float MinDistance = Settings.TileSize * Settings.GeneratorProximity;
				TArray<const FSpawnPoint*> Selected;
				for (int32 Attempt = 0; Attempt < Points.Num() && Selected.Num() < Input.GeneratorCount; ++Attempt)
				{
					const TArray<const FSpawnPoint*> Candidates = FPopulation(Points, Settings).Select(0, Input.GeneratorCount, MinDistance, Stream);
					if (Candidates.Num() > Selected.Num())
					{
						Selected = Candidates;
					}
				}
				int32 Placed = 0;
				for (const FSpawnPoint* Point : Selected)
				{
					Placed += AddActor(TEXT("Generator"), Point->Name, Point->Component->bNoPole ? Input.GeneratorNoPoleClass : Input.GeneratorClass, Point->Transform) ? 1 : 0;
				}
				GeneratorPoints = Selected;
				AddPass(TEXT("Generator"), Input.GeneratorCount, Points.Num(), Placed);
			}

			{
				FRandomStream Stream = MakeStream(Input.Seed, ERandomStream::HatchSelection);
				const TArray<const FSpawnPoint*> Spawners = FindSpawners(EElement::Hatch, false);
				const TArray<const FSpawnPoint*> Selected = FPopulation(Spawners, Settings).SelectCount(Input.HatchCount, Settings.HatchProximity, Stream);
				AddPass(GetElementName(EElement::Hatch), Input.HatchCount, Spawners.Num(), PlaceSelected(EElement::Hatch, Selected, FString(), ElementStream));
			}
		}

		// Collision boxes of a class and its nested classes, relative to the actor.
		TArray<FBox> GetCollisionBoxes(const FString& ClassPath, TArray<FString>& Ancestry)
		{
			const FClassTemplate* Class = Classes.Find(ClassPath);
			if (!Class)
			{
				return {};
			}
			if (const TArray<FBox>* Known = CollisionBoxes.Find(Class->ClassPath))
			{
				return *Known;
			}
			if (Ancestry.Num() >= MaxClassDepth || Ancestry.Contains(Class->ClassPath))
			{
				return {};
			}
			Ancestry.Add(Class->ClassPath);
			TArray<FBox> Boxes;
			for (const FTemplateComponent& Component : Class->Components)
			{
				for (const FBox& Box : Component.Boxes)
				{
					Boxes.Add(Box.TransformBy(Component.Transform));
				}
				FString NestedClass;
				if (Component.Kind == EComponentKind::ChildActor || Component.Kind == EComponentKind::VariationSpawner)
				{
					NestedClass = Component.Kind == EComponentKind::VariationSpawner && IsEventAsset(Component.ChildClass) ? FString() : Component.ChildClass;
				}
				else if (Component.Kind == EComponentKind::Spawner && Component.Type == EElement::Generic && Component.bActivatedByDefault
					&& !Component.Tags.ContainsByPredicate([](const FString& Tag) { return Tag.StartsWith(TEXT("Quadrant_"), ESearchCase::CaseSensitive); }))
				{
					const FWeightedClass* Element = Component.Activated.FindByPredicate([this](const FWeightedClass& Candidate) { return HasUsableWeight(Candidate) && Classes.Find(Candidate.ClassPath); });
					NestedClass = Element && !IsEventAsset(Element->ClassPath) ? Element->ClassPath : FString();
				}
				if (!NestedClass.IsEmpty())
				{
					for (const FBox& Box : GetCollisionBoxes(NestedClass, Ancestry))
					{
						Boxes.Add(Box.TransformBy(Component.Transform));
					}
				}
			}
			Ancestry.Pop();
			CollisionBoxes.Add(Class->ClassPath, Boxes);
			return Boxes;
		}

		TArray<FBox> GetWorldBoxes(const FString& ClassPath, const FTransform& Transform)
		{
			TArray<FString> Ancestry;
			TArray<FBox> Boxes = GetCollisionBoxes(ClassPath, Ancestry);
			for (FBox& Box : Boxes)
			{
				Box = Box.TransformBy(Transform);
			}
			return Boxes;
		}

		static bool Overlaps(const FBox& A, const FBox& B)
		{
			return FMath::Min(A.Max.X, B.Max.X) - FMath::Max(A.Min.X, B.Min.X) > UE_KINDA_SMALL_NUMBER
				&& FMath::Min(A.Max.Y, B.Max.Y) - FMath::Max(A.Min.Y, B.Min.Y) > UE_KINDA_SMALL_NUMBER
				&& FMath::Min(A.Max.Z, B.Max.Z) - FMath::Max(A.Min.Z, B.Min.Z) > UE_KINDA_SMALL_NUMBER;
		}

		// Edge objects (door frames, fences between tiles) in random order, highest tier first, each only where it overlaps nothing of another tile.
		void PlaceEdgeObjects()
		{
			TArray<const FSpawnPoint*> Candidates = FindSpawners(EElement::EdgeObjects, true);
			Candidates.RemoveAll([](const FSpawnPoint* Point) { return !(Point->GetWeight() > 0.0); });
			struct FBlocker
			{
				int32 Owner = INDEX_NONE;
				FBox Bounds;
				TArray<FBox> Boxes;
			};
			auto MakeBlocker = [](int32 Owner, TArray<FBox> Boxes)
			{
				FBlocker Blocker;
				Blocker.Owner = Owner;
				Blocker.Bounds = FBox(ForceInit);
				for (const FBox& Box : Boxes)
				{
					Blocker.Bounds += Box;
				}
				Blocker.Boxes = MoveTemp(Boxes);
				return Blocker;
			};
			TArray<FBlocker> Blockers;
			if (Candidates.Num() > 0)
			{
				// Actors spawned for a tile block that tile's edge objects as well: only the tile itself is exempt.
				for (int32 Index = 0; Index < Hosts.Num(); ++Index)
				{
					Blockers.Add(MakeBlocker(Index, GetWorldBoxes(Hosts[Index].ClassPath, Hosts[Index].Transform)));
				}
			}

			FRandomStream Stream = MakeStream(Input.Seed, ERandomStream::EdgeObjects);
			for (int32 Index = Candidates.Num() - 1; Index >= 0; --Index)
			{
				Candidates.Swap(Index, static_cast<int32>(Stream.GetFraction() * Candidates.Num()));
			}
			Algo::StableSort(Candidates, [](const FSpawnPoint* A, const FSpawnPoint* B) { return A->Component->PriorityTier > B->Component->PriorityTier; });

			int32 Placed = 0;
			for (const FSpawnPoint* Point : Candidates)
			{
				FRandomStream ElementStream(static_cast<int32>(Stream.GetUnsignedInt() + 1u));
				const FString ClassPath = SelectClass(Point->GetElements(), FString(), ElementStream);
				if (!Classes.Find(ClassPath))
				{
					continue;
				}
				FBlocker Object = MakeBlocker(Point->Owner, GetWorldBoxes(ClassPath, Point->Transform));
				const bool bBlocked = Blockers.ContainsByPredicate([&Object](const FBlocker& Blocker)
				{
					if (Blocker.Owner == Object.Owner || Object.Boxes.IsEmpty() || Blocker.Boxes.IsEmpty() || !Overlaps(Object.Bounds, Blocker.Bounds))
					{
						return false;
					}
					return Object.Boxes.ContainsByPredicate([&Blocker](const FBox& Box)
					{
						return Blocker.Boxes.ContainsByPredicate([&Box](const FBox& Other) { return Overlaps(Box, Other); });
					});
				});
				if (bBlocked)
				{
					continue;
				}
				Placed += AddActor(GetElementName(EElement::EdgeObjects), Point->Name, ClassPath, Point->Transform) ? 1 : 0;
				Blockers.Add(MoveTemp(Object));
			}
			AddPass(GetElementName(EElement::EdgeObjects), Candidates.Num(), Candidates.Num(), Placed);
		}

		// Walls and doors that depend on whether a generator spawned at a tagged point of the tile.
		void ApplyGeneratorRules()
		{
			FRandomStream Stream = MakeStream(Input.Seed, ERandomStream::ActorSelection);
			int32 Rules = 0, Applied = 0;
			for (int32 Index = 0; Index < Input.Tiles.Num(); ++Index)
			{
				const FClassTemplate* Class = Classes.Find(Input.Tiles[Index].ClassPath);
				if (!Class || Class->GeneratorRules.IsEmpty())
				{
					continue;
				}
				TArray<FString> Tags;
				for (const FSpawnPoint* Point : GeneratorPoints)
				{
					if (Point->Host == Index && Point->bDirect)
					{
						Tags.Append(Point->Component->Tags);
					}
				}
				FHostState& State = Layout.Hosts[Index];
				for (const FGeneratorRule& Rule : Class->GeneratorRules)
				{
					++Rules;
					if (Tags.Contains(Rule.Tag) != Rule.bWhenSpawned)
					{
						continue;
					}
					++Applied;
					const FString ClassPath = Rule.bWhenSpawned ? SelectClass(Rule.Elements, FString(), Stream) : FString();
					if (Classes.Find(ClassPath))
					{
						State.Variations.Add(Rule.Component, ClassPath);
						State.Activation.Remove(Rule.Component);
						continue;
					}
					State.Variations.Remove(Rule.Component);
					State.Activation.Add(Rule.Component, false);
					if (Class->Components.ContainsByPredicate([&Rule](const FTemplateComponent& Component) { return Component.Variable == Rule.Component && Component.Kind == EComponentKind::ChildActor; }))
					{
						Layout.RemovedChildActors.AddUnique(TPair<int32, FString>(Index, Rule.Component));
					}
				}
			}
			AddPass(TEXT("GeneratorRules"), Rules, Rules, Applied);
		}

		// Element types without a pass above: a random count within the type's range, highest tier first, or every active spawner when the type has no range.
		void PlaceOtherElements()
		{
			for (int32 TypeIndex = 0; TypeIndex < static_cast<int32>(EElement::Count); ++TypeIndex)
			{
				const EElement Type = static_cast<EElement>(TypeIndex);
				switch (Type)
				{
				case EElement::Generic:
				case EElement::MeatLocker_Small:
				case EElement::MeatLocker_Big:
				case EElement::Searchable:
				case EElement::EdgeObjects:
				case EElement::Hatch:
				case EElement::Bookshelves:
				case EElement::Totems:
				case EElement::QuadrantSpawn:
				case EElement::BreakableWalls:
				case EElement::Basement_Attachments:
					continue;
				default:
					break;
				}
				auto IsType = [Type](const FPopulationRange& Candidate) { return Candidate.Type == Type; };
				const FPopulationRange* Range = Input.Managed.FindByPredicate(IsType);
				Range = Range ? Range : Input.Populations.FindByPredicate(IsType);
				if (!Input.bCue4ParseRules && Range && IsGamePopulation(*Range))
				{
					continue;
				}
				TArray<const FSpawnPoint*> Spawners = FindSpawners(Type, Range == nullptr);
				Spawners.RemoveAll([](const FSpawnPoint* Point) { return !Point->GetElements().ContainsByPredicate([](const FWeightedClass& Element) { return HasUsableWeight(Element) && !Element.ClassPath.IsEmpty(); }); });
				if (Spawners.IsEmpty())
				{
					continue;
				}
				FRandomStream Stream = MakeStream(Input.Seed, Type);
				const int32 Available = Spawners.Num();
				int32 Target = Available;
				if (Range)
				{
					for (int32 Index = Spawners.Num() - 1; Index > 0; --Index)
					{
						Spawners.Swap(Index, Stream.RandRange(0, Index));
					}
					Algo::StableSort(Spawners, [](const FSpawnPoint* A, const FSpawnPoint* B) { return A->Component->PriorityTier > B->Component->PriorityTier; });
					Target = Stream.RandRange(FMath::Max(0, Range->Min), FMath::Max3(0, Range->Min, Range->Max));
					Spawners.SetNum(FMath::Min(Target, Available));
				}
				AddPass(GetElementName(Type), Target, Available, PlaceSelected(Type, Spawners, FString(), Stream));
			}
		}

		// Generic and variation spawners anywhere in the class trees of the placed actors. Child actors come with their parent.
		void PlaceContent()
		{
			TArray<FHost> Roots;
			for (int32 Index = 0; Index < Input.Tiles.Num(); ++Index)
			{
				Roots.Add(Hosts[Index]);
			}
			for (const FActorPlacement& Actor : Layout.Actors)
			{
				const FHostState* State = Layout.Hosts.FindByPredicate([&Actor](const FHostState& Candidate) { return Candidate.Name == Actor.Name; });
				Roots.Add({ Actor.Name, Actor.ClassPath, Actor.Transform, INDEX_NONE, State });
			}
			int32 Placed = 0;
			for (const FHost& Root : Roots)
			{
				TArray<FString> Ancestry;
				VisitClassTree(Root.ClassPath, Root.Name, Root.Transform, Root.State, Ancestry,
					[](const FTemplateComponent&, const FTransform&, const FString&, bool, bool) {},
					[this, &Placed](const FTemplateComponent& Component, const FString& ClassPath, const FTransform& Transform, const FString& Name, bool)
					{
						if (Component.Kind != EComponentKind::ChildActor)
						{
							Layout.Actors.Add({ Component.Kind == EComponentKind::VariationSpawner ? TEXT("Variation") : TEXT("Generic"), Name, ClassPath, Transform });
							++Placed;
						}
					});
			}
			AddPass(TEXT("Content"), Placed, Placed, Placed);
		}

		const FElementLayoutInput& Input;
		IClassSource& Classes;
		FElementLayout Layout;
		TArray<FHost> Hosts; // tiles and quadrant pieces, then the basement, attachments and randomized actors
		TArray<FSpawnPoint> SpawnPoints;
		TArray<const FSpawnPoint*> GeneratorPoints;
		TMap<FString, FString> ContentClasses; // by component name
		TMap<FString, TArray<FBox>> CollisionBoxes; // by class path
		FRandomStream ContentStream;
		FVector BasementLocation = FVector::ZeroVector;
		bool bHasBasement = false;
	};
}

	const TCHAR* GetElementName(EElement Type)
	{
		static const TCHAR* const Names[] = {
			TEXT("Generic"), TEXT("MeatLocker_Small"), TEXT("TileLights"), TEXT("MeatLocker_Big"), TEXT("Searchable"), TEXT("EdgeObjects"),
			TEXT("LivingWorldObjects"), TEXT("Hatch"), TEXT("Bookshelves"), TEXT("Totems"), TEXT("QuadrantSpawn"), TEXT("EdgeObjectsBlocker"),
			TEXT("BreakableWalls"), TEXT("Escape"), TEXT("ThemeSpawner"), TEXT("Basement_Attachments"), TEXT("SteamPipe"), TEXT("SteamPipeButton"),
			TEXT("EventSpawner"), TEXT("BasementSeance"), TEXT("RealmSpawner"), TEXT("Cage"), TEXT("VoidSpawner") };
		static_assert(UE_ARRAY_COUNT(Names) == static_cast<int32>(EElement::Count));
		return Type < EElement::Count ? Names[static_cast<int32>(Type)] : TEXT("None");
	}

	TArray<FQuadrant> FindQuadrants(const FElementLayoutInput& Input)
	{
		return FQuadrantFinder(Input).Find();
	}

	FElementLayout BuildElementLayout(const FElementLayoutInput& Input, IClassSource& Classes)
	{
		return FElementLayoutBuilder(Input, Classes).Build();
	}
}
