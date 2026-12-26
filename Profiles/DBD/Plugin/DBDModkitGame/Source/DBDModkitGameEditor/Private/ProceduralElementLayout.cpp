// The passes up to the edge objects (with bCue4ParseRules) and the generator rules are a C++ port of the ProceduralMaps layout code of CUE4Parse
// (https://github.com/FabianFG/CUE4Parse, CUE4Parse/GameTypes/DBD/Objects/ProceduralMaps), Copyright (c) 2026 FabianFG,
// licensed under the Apache License, Version 2.0 (LICENSE-APACHE-2.0.txt in the plugin folder).
// Changed from the original: rewritten in C++ on class template data, content spawners use their elements and not the preview class,
// element types without a pass in the original are placed as well, and quadrant pieces, selection, content and edge objects follow the game's own rules by default. See THIRD_PARTY_NOTICES.md in the plugin folder.

#include "ProceduralElementLayout.h"

#include "Algo/Sort.h"
#include "Algo/StableSort.h"

namespace ProceduralLayout
{
namespace
{
	constexpr int32 MaxClassDepth = 8;
	constexpr double CharacterRadius = 125.0; // ProceduralGenerationData.CharacterCollisionRadius
	constexpr double SpawnerRadius = 100.0;   // ProceduralGenerationData.SpawnerCollisionRadius
	const TCHAR* const BorderObjectTag = TEXT("BorderObject");
	const TCHAR* const NoSpawnOutsideTag = TEXT("NoSpawnOutside");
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

	// Element a spawner of the game takes. One draw when there are elements; an entry without a class is passed over and keeps its share.
	FString PickElement(const TArray<FWeightedClass>& Elements, FRandomStream& Stream)
	{
		if (Elements.IsEmpty())
		{
			return FString();
		}
		float Total = 0.f;
		for (const FWeightedClass& Element : Elements)
		{
			Total += Element.Weight;
		}
		float Remaining = Stream.GetFraction() * Total;
		for (const FWeightedClass& Element : Elements)
		{
			if (Element.Weight < Remaining)
			{
				Remaining -= Element.Weight;
			}
			else if (!Element.ClassPath.IsEmpty())
			{
				return Element.ClassPath;
			}
		}
		return FString();
	}

	// Splits a trailing _<number> off a name the way FName does.
	int32 SplitNumber(FString& Name)
	{
		int32 Digits = 0;
		while (Digits < Name.Len() && FChar::IsDigit(Name[Name.Len() - 1 - Digits]))
		{
			++Digits;
		}
		const int32 Start = Name.Len() - Digits;
		if (Digits == 0 || Digits > 9 || Start < 2 || Name[Start - 1] != TEXT('_') || (Digits > 1 && Name[Start] == TEXT('0')))
		{
			return 0;
		}
		const int32 Number = FCString::Atoi(*Name.RightChop(Start)) + 1;
		Name = Name.Left(Start - 1);
		return Number;
	}

	// The order of FName::Compare: the text without case, then the number.
	bool IsNameBefore(const FString& A, const FString& B)
	{
		FString TextA = A, TextB = B;
		const int32 NumberA = SplitNumber(TextA);
		const int32 NumberB = SplitNumber(TextB);
		const int32 Order = TextA.Compare(TextB, ESearchCase::IgnoreCase);
		return Order != 0 ? Order < 0 : NumberA < NumberB;
	}

	// Components of a class in the order in which the game keeps those of a tile: by name.
	TArray<const FTemplateComponent*> SortByName(const FClassTemplate& Class, EComponentKind Kind)
	{
		TArray<const FTemplateComponent*> Result;
		for (const FTemplateComponent& Component : Class.Components)
		{
			if (Component.Kind == Kind)
			{
				Result.Add(&Component);
			}
		}
		Algo::StableSort(Result, [](const FTemplateComponent* A, const FTemplateComponent* B) { return IsNameBefore(A->Variable, B->Variable); });
		return Result;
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

	// Stream of an actor a spawner places. The parent stream advances once.
	FRandomStream MakeChildStream(FRandomStream& Parent)
	{
		const FRandomStream Child(static_cast<int32>(static_cast<uint32>(Parent.GetCurrentSeed()) + 1u));
		Parent.GetUnsignedInt();
		return Child;
	}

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
			Orders.SetNumZeroed(Input.Cells.Num() * 4);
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
							Quadrant.Order = Orders[CornerIndex({ Quadrant.X, Quadrant.Y, Quadrant.Corner, 0 })];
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
				if (!Processed[CornerIndex(Corner)])
				{
					Orders[CornerIndex(Corner)] = ++MarkCount;
				}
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
		TArray<int32> Orders; // by corner: rank of its first mark
		int32 MarkCount = 0;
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
				Host.Transform = GetActorTransform(Tile.ClassPath, Tile.Transform);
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
			if (!Input.bCue4ParseRules)
			{
				FindLair();
				RunRandomizersOfGame();
				CollectRegisteredPoints();
				PlaceGameplayElementsOfGame();
				ApplyGeneratorRules();
				DeactivateOutside();
				PlaceContentOfGame();
				PlaceEdgeObjectsOfGame();
				PlaceLateContent();
				return MoveTemp(Layout);
			}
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

		// The neighbour cell on a side of a tile is a Blocker. The game takes the side as a direction of the map, whatever the yaw of the tile; CUE4Parse turns it with the tile.
		bool HasBlockerAt(const FTileInstance& Tile, EDirection Side) const
		{
			int32 OffsetX = 0, OffsetY = 0;
			switch (Side)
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
			if (Input.bCue4ParseRules)
			{
				if (Tile.Flags & FlagDiagonal) Swap(OffsetX, OffsetY);
				if (Tile.Flags & FlagHorizontal) OffsetX = -OffsetX;
				if (Tile.Flags & FlagVertical) OffsetY = -OffsetY;
			}
			const int32 X = Tile.X + OffsetX;
			const int32 Y = Tile.Y + OffsetY;
			return X >= 0 && X < Input.MapWidth && Y >= 0 && Y < Input.MapHeight && Input.Cells[Y * Input.MapWidth + X].Type == Input.BlockerType;
		}

		// A Blocker on any side a spawner is listed under activates it; no side deactivates it, so without one it keeps its default.
		// CUE4Parse looks at the last side only, which also deactivates.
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
				for (const TPair<FString, TArray<EDirection>>& Border : Class->Borders)
				{
					bool bActive = false;
					if (Input.bCue4ParseRules)
					{
						bActive = HasBlockerAt(Tile, Border.Value.Last());
						Layout.Hosts[Index].Activation.Add(Border.Key, bActive);
					}
					else
					{
						for (const EDirection Side : Border.Value)
						{
							bActive |= HasBlockerAt(Tile, Side);
						}
						if (bActive)
						{
							Layout.Hosts[Index].Activation.Add(Border.Key, true);
						}
					}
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

		// Transform to spawn a class of a spawner with. The game puts the transform of a tile's root component on that of the spawner; spawning ignores it for a Blueprint root.
		FTransform GetSpawnTransform(const FString& ClassPath, const FTransform& SpawnerTransform)
		{
			const FClassTemplate* Class = Input.bCue4ParseRules ? nullptr : Classes.Find(ClassPath);
			return Class && Class->bTile && !Class->bNativeRoot ? Class->RootTransform * SpawnerTransform : SpawnerTransform;
		}

		// Transform of an actor after spawning, which adds the transform of a native root component.
		FTransform GetActorTransform(const FString& ClassPath, const FTransform& SpawnTransform)
		{
			const FClassTemplate* Class = Input.bCue4ParseRules ? nullptr : Classes.Find(ClassPath);
			return Class && Class->bNativeRoot ? Class->RootTransform * SpawnTransform : SpawnTransform;
		}

		void PlaceQuadrants()
		{
			Layout.Quadrants = FindQuadrants(Input);
			const bool bGame = !Input.bCue4ParseRules;
			TArray<int32> CellYaws;
			if (bGame)
			{
				// The game visits the cells row by row and the corners of a cell in the order in which they were marked.
				CellYaws = BuildCellYaws(Input.Cells, Input.BlockerType, Input.Seed);
				Algo::StableSort(Layout.Quadrants, [this](const FQuadrant& A, const FQuadrant& B)
				{
					const int32 CellA = A.Y * Input.MapWidth + A.X;
					const int32 CellB = B.Y * Input.MapWidth + B.X;
					return CellA != CellB ? CellA < CellB : A.Order < B.Order;
				});
			}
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
			FRandomStream PieceSeeds(static_cast<int32>(static_cast<uint32>(Stream.GetCurrentSeed()) + 1u));
			TArray<TPair<int32, const FTemplateComponent*>> Used; // tile, spawner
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
				if (bGame)
				{
					CellYaw = FMath::Max(0, CellYaws[CellIndex]);
				}
				const TCHAR* CornerTag = CornerTags[(Quadrant.Corner - CellYaw / 90 + 4) % 4];
				TArray<const FTemplateComponent*> Spawners;
				for (const FTemplateComponent* Spawner : SortByName(*Class, EComponentKind::Spawner))
				{
					// The game takes the first spawner of the corner, whatever its weight.
					if (Spawner->Type == EElement::QuadrantSpawn && HasTag(*Spawner, CornerTag) && (bGame ? Spawners.IsEmpty() : Spawner->Weight > 0.0))
					{
						Spawners.Add(Spawner);
					}
				}
				for (const FTemplateComponent* Candidate : Spawners)
				{
					const FTemplateComponent& Spawner = *Candidate;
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
					if (bGame)
					{
						const TPair<int32, const FTemplateComponent*> Key(TileIndex, Candidate);
						if (Used.Contains(Key))
						{
							continue;
						}
						Used.Add(Key);
						SpentSpawners.Add(Layout.Hosts[TileIndex].Name + TEXT("_") + Spawner.Variable);
					}
					FHostState Piece;
					Piece.Name = FString::Printf(TEXT("Quadrant_%d_%d_%d"), Quadrant.X, Quadrant.Y, Quadrant.Corner);
					Piece.ClassPath = ClassPath;
					const FTransform SpawnTransform = GetSpawnTransform(ClassPath, OrientRoom(Spawner.GetPlace(Layout.Hosts[TileIndex].Transform), Quadrant));
					Piece.Transform = GetActorTransform(ClassPath, SpawnTransform);
					// The piece gets the state of its spawner's stream after the choice of the element.
					FRandomStream PieceStream = MakeChildStream(PieceSeeds);
					PieceStream.GetUnsignedInt();
					Piece.StreamSeed = PieceStream.GetCurrentSeed();
					Layout.Actors.Add({ TEXT("Quadrant"), Piece.Name, ClassPath, SpawnTransform });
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
			float Total = 0.f;
			for (const FWeightedClass& Item : Pool)
			{
				Total += FMath::Max(0.f, Item.Weight);
			}
			if (Total <= 0.f)
			{
				return false;
			}
			float Remaining = Fraction * Total;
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
					Point.Transform = Component.GetPlace(Hosts[Index].Transform);
					Point.Host = Index;
				}
			}
			TArray<const FSpawnPoint*> CandidatePointers;
			for (const FSpawnPoint& Point : Candidates)
			{
				CandidatePointers.Add(&Point);
			}
			TArray<const FSpawnPoint*> Selected;
			FRandomStream Stream = MakeStream(Input.Seed, ERandomStream::BasementSelection);
			Selected = FPopulation(CandidatePointers, FPopulationSettings()).Select(1, 1, 0.f, Stream);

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
					const FTransform Transform = Component.GetPlace(Hosts[Index].Transform);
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
			FRandomStream Stream = MakeStream(Input.Seed, ERandomStream::ActorSelection);
			int32 Randomizers = 0, Spawners = 0, Placed = 0;
			for (int32 HostIndex = 0; HostIndex < HostCount; ++HostIndex)
			{
				const FHost Host = Hosts[HostIndex];
				const FClassTemplate* Class = Classes.Find(Host.ClassPath);
				if (!Class || !Class->Components.ContainsByPredicate([](const FTemplateComponent& Component) { return Component.Kind == EComponentKind::Randomizer; }))
				{
					continue;
				}
				FRandomStream ScriptStream = Stream;
				const TMap<FString, TArray<FString>> Bindings = ReadRandomizerSpawners(*Class, ScriptStream);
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
							Point.Transform = Spawner->GetPlace(Host.Transform);
						}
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
					const TArray<const FSpawnPoint*> Selected = FPopulation(PointPointers, FPopulationSettings()).SelectCount(Count, 0.f, Stream);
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
					const FString ClassPath = SelectClass(*Content.Value.Elements, FString(), Stream);
					const FString Name = Host.Name + TEXT("_") + Content.Key;
					const FTransform Transform = Content.Value.Component->GetPlace(Host.Transform);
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
				const FTransform ComponentTransform = Component.GetPlace(Transform);
				const FString ComponentName = Name + TEXT("_") + Component.Variable;
				if (Override && !*Override)
				{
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
				TArray<FString> Ancestry;
				VisitClassTree(Host.ClassPath, Host.Name, Host.Transform, Host.State, Ancestry,
					[this, &Host, Index](const FTemplateComponent& Component, const FTransform& Transform, const FString& Name, bool bActive, bool bDirect)
					{
						if (Component.Kind != EComponentKind::Spawner && Component.Kind != EComponentKind::SpawnPoint)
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
				Placed += AddActor(GetElementName(Type), Point->Name, ClassPath, Point->Transform) ? 1 : 0;
			}
			return Placed;
		}

		// The populations by the game's rules. The game registers the spawners and points of tiles and pieces; those of Blueprints nested in them follow their default.
		// A selection only sets which spawners are active: the content pass places the actors.
		void PlaceGameplayElementsOfGame()
		{
			const FPopulationSettings& Settings = Input.Settings;
			auto Finish = [this](EElement Type, int32 Target, const FGamePopulation& Population, const TArray<const FSpawnPoint*>& Spawners, const FString& DefaultClass)
			{
				for (const FSpawnPoint* Point : Spawners)
				{
					Layout.Hosts[Point->Host].Activation.Add(Point->Component->Variable, false);
				}
				for (const FSpawnPoint* Point : Population.GetSelected())
				{
					FHostState& State = Layout.Hosts[Point->Host];
					State.Activation.Add(Point->Component->Variable, true);
					SetSelectedElements(Type, *Point, DefaultClass, State);
					Layout.Selected.Add({ Type, Point->Name, Point->Transform.GetLocation() });
				}
				AddPass(GetElementName(Type), Target, Spawners.Num(), Population.GetSelected().Num());
			};

			{
				const TArray<const FSpawnPoint*> Spawners = FindRegistered(EElement::Hatch);
				FGamePopulation Population(Spawners, Settings);
				FRandomStream Stream = MakeStream(Input.Seed, ERandomStream::HatchSelection);
				Population.SelectCount(Input.HatchCount, Settings.HatchProximity, Settings.OutOfProximityFactor, true, Stream);
				Finish(EElement::Hatch, Input.HatchCount, Population, Spawners, FString());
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
				Finish(EElement::Searchable, Count, Population, Spawners, FString());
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
				Finish(Range.Type, Minimum, Population, Spawners, Range.DefaultClass);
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
				Finish(Range.Type, Count, Population, Spawners, Range.DefaultClass);
			}

		}

		// The elements of a selected spawner: those of the theme, and the class of the population when the spawner has none.
		void SetSelectedElements(EElement Type, const FSpawnPoint& Point, const FString& DefaultClass, FHostState& State)
		{
			TArray<FWeightedClass> Elements = Point.GetElements();
			bool bChanged = false;
			if (!DefaultClass.IsEmpty() && !Elements.ContainsByPredicate([](const FWeightedClass& Element) { return !Element.ClassPath.IsEmpty(); }))
			{
				Elements = { { DefaultClass, 1.f } };
				bChanged = true;
			}
			for (FWeightedClass& Element : Elements)
			{
				const FElementSubstitution* Substitution = Input.Substitutions.FindByPredicate([Type, &Element](const FElementSubstitution& Candidate)
				{
					return Candidate.Type == Type && (Candidate.From.IsEmpty() || Candidate.From == Element.ClassPath);
				});
				if (Substitution && !Element.ClassPath.IsEmpty() && Classes.Find(Substitution->To))
				{
					Element.ClassPath = Substitution->To;
					bChanged = true;
				}
			}
			if (bChanged)
			{
				State.Elements.Add(Point.Component->Variable, ElementStorage.Add_GetRef(MakeUnique<TArray<FWeightedClass>>(MoveTemp(Elements))).Get());
			}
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
				const FString& ObjectClass = Point->Component->ObjectClass;
				Placed += AddActor(TEXT("Generator"), Point->Name, Classes.Find(ObjectClass) ? ObjectClass : Input.GeneratorClass, Point->Transform) ? 1 : 0;
			}
			AddPass(TEXT("Generator"), Count, Points.Num(), Placed);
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

		// The spawner that holds the basement: the first one, by name, with an element on the tile the tile layout chose for it.
		void FindLair()
		{
			const int32 Index = Input.Tiles.IndexOfByPredicate([](const FTileInstance& Tile) { return Tile.bBasement; });
			const FClassTemplate* Class = Index != INDEX_NONE ? Classes.Find(Input.Tiles[Index].ClassPath) : nullptr;
			if (!Class)
			{
				return;
			}
			FHostState& State = Layout.Hosts[Index];
			for (const FTemplateComponent* Spawner : SortByName(*Class, EComponentKind::Spawner))
			{
				if (Spawner->Type == EElement::Basement_Attachments)
				{
					State.Activation.Add(Spawner->Variable, true);
				}
				const FWeightedClass* Element = Spawner->Type != EElement::MeatLocker_Big || bHasBasement ? nullptr
					: Spawner->Activated.FindByPredicate([this](const FWeightedClass& Candidate) { return HasUsableWeight(Candidate) && Classes.Find(Candidate.ClassPath); });
				if (Element)
				{
					LairName = State.Name + TEXT("_") + Spawner->Variable;
					LairClass = Element->ClassPath;
					const FTransform SpawnerTransform = Spawner->GetPlace(State.Transform);
					LairTransform = GetSpawnTransform(LairClass, SpawnerTransform);
					SpentSpawners.Add(LairName);
					BasementLocation = SpawnerTransform.GetLocation() + SpawnerTransform.GetRotation().RotateVector(FVector(330.0, 210.0, 20.0));
					bHasBasement = true;
				}
			}
		}

		// Runs the randomizers of one actor on its stream. The result goes to State.
		void RandomizeActor(const FClassTemplate& Class, const TMap<FString, TArray<FString>>& Bindings, const TArray<const FTemplateComponent*>& Randomizers, FRandomStream& Stream, FHostState& State)
		{
			for (const FTemplateComponent* Randomizer : Randomizers)
			{
				const TArray<FString>* Names = Bindings.Find(Randomizer->Variable);
				if (!Names || Randomizer->MaxPopulation <= 0 || Randomizer->MaxPopulation < Randomizer->MinPopulation)
				{
					continue;
				}
				TArray<const FTemplateComponent*> Spawners;
				TArray<double> Weights;
				for (const FString& Name : *Names)
				{
					if (const FTemplateComponent* Spawner = Class.Components.FindByPredicate([&Name](const FTemplateComponent& Component) { return Component.Kind == EComponentKind::Spawner && Component.Variable == Name; }))
					{
						Spawners.Add(Spawner);
						Weights.Add(Spawner->Weight);
						State.Activation.Add(Name, false);
					}
				}
				// The game leaves a randomizer without spawners before its first draw.
				if (Spawners.IsEmpty())
				{
					continue;
				}
				const int32 Minimum = FMath::Clamp(Randomizer->MinPopulation, 0, Spawners.Num());
				const int32 Maximum = FMath::Clamp(Randomizer->MaxPopulation, Minimum, Spawners.Num());
				const int32 Count = Minimum + static_cast<int32>(Stream.GetFraction() * (Maximum - Minimum + 1));
				FWeightTree Tree(Weights);
				for (int32 Step = 0; Step < Count; ++Step)
				{
					const int32 Pick = Tree.Pick(Stream);
					if (Pick == INDEX_NONE)
					{
						break;
					}
					State.Activation.Add(Spawners[Pick]->Variable, true);
				}
				// Active and inactive spawners take the content lists in turn; the last list serves the rest.
				int32 ActiveIndex = 0, InactiveIndex = 0;
				for (const FTemplateComponent* Spawner : Spawners)
				{
					const bool bActive = State.Activation[Spawner->Variable];
					const TArray<TArray<FWeightedClass>>& Lists = bActive ? Randomizer->ActivatedLists : Randomizer->DeactivatedLists;
					int32& ListIndex = bActive ? ActiveIndex : InactiveIndex;
					if (!Lists.IsEmpty())
					{
						State.Elements.Add(Spawner->Variable, &Lists[FMath::Min(ListIndex, Lists.Num() - 1)]);
					}
					++ListIndex;
				}
			}
		}

		// Every tile and piece has a stream of its own: its construction script draws first, then its randomizers. The rest of the stream serves its content.
		void RunRandomizersOfGame()
		{
			FRandomStream TileSeeds = MakeStream(Input.Seed, ERandomStream::TileSeeds);
			int32 Randomizers = 0;
			for (int32 Index = 0; Index < Layout.Hosts.Num(); ++Index)
			{
				FHostState& State = Layout.Hosts[Index];
				if (Index < Input.Tiles.Num())
				{
					State.StreamSeed = TileSeeds.GetCurrentSeed();
					TileSeeds.GetUnsignedInt();
				}
				const FClassTemplate* Class = Classes.Find(State.ClassPath);
				const TArray<const FTemplateComponent*> Sorted = Class ? SortByName(*Class, EComponentKind::Randomizer) : TArray<const FTemplateComponent*>();
				if (Sorted.IsEmpty())
				{
					continue;
				}
				Randomizers += Sorted.Num();
				FRandomStream Stream(State.StreamSeed);
				const TMap<FString, TArray<FString>> Bindings = ReadRandomizerSpawners(*Class, Stream);
				RandomizeActor(*Class, Bindings, Sorted, Stream, State);
				State.StreamSeed = Stream.GetCurrentSeed();
			}
			AddPass(TEXT("Randomized"), Randomizers, Randomizers, Randomizers);
		}

		// The spawners and points of tiles and pieces.
		void CollectRegisteredPoints()
		{
			for (int32 Index = 0; Index < Layout.Hosts.Num(); ++Index)
			{
				const FHost& Host = Hosts[Index];
				const FClassTemplate* Class = Classes.Find(Host.ClassPath);
				if (!Class)
				{
					continue;
				}
				const TArray<FString> UnselectedPoints = FindUnselectedPoints(Host.ClassPath);
				int32 NameStart = INDEX_NONE;
				Host.ClassPath.FindLastChar(TEXT('.'), NameStart);
				const FString ClassName = Host.ClassPath.RightChop(NameStart + 1);
				for (const FTemplateComponent& Component : Class->Components)
				{
					if ((Component.Kind != EComponentKind::Spawner && Component.Kind != EComponentKind::SpawnPoint) || UnselectedPoints.Contains(Component.Variable))
					{
						continue;
					}
					const bool* Override = Host.State->Activation.Find(Component.Variable);
					const TArray<FWeightedClass>* const* Elements = Host.State->Elements.Find(Component.Variable);
					FSpawnPoint& Point = SpawnPoints.AddDefaulted_GetRef();
					Point.Component = &Component;
					Point.Transform = Component.GetPlace(Host.Transform);
					Point.bActive = Override ? *Override : Component.Kind != EComponentKind::Spawner || Component.bActivatedByDefault;
					Point.Elements = Elements ? *Elements : nullptr;
					Point.bLostRandomizer = Override && !*Override;
					Point.Name = Host.Name + TEXT("_") + Component.Variable;
					Point.Host = Index;
					Point.Owner = Host.Owner;
					Point.bDirect = true;
					// Of two tiles of a class, the one that spawned later has the lower name number.
					Point.SortKey = FString::Printf(TEXT("%s%s_%d"), *Component.Variable, *ClassName, MAX_int32 - Index);
				}
			}
		}

		// On a cell without a yaw, a spawner tagged NoSpawnOutside is inactive when the three neighbour cells on its side of the tile are Blockers or lie off the map.
		void DeactivateOutside()
		{
			for (int32 Index = 0; Index < Input.Tiles.Num(); ++Index)
			{
				const FTileInstance& Tile = Input.Tiles[Index];
				const FClassTemplate* Class = Input.Cells[Tile.Y * Input.MapWidth + Tile.X].Path == PathNone ? Classes.Find(Tile.ClassPath) : nullptr;
				if (!Class)
				{
					continue;
				}
				FHostState& State = Layout.Hosts[Index];
				const FVector Centre = State.Transform.GetLocation();
				for (const FTemplateComponent& Spawner : Class->Components)
				{
					if (Spawner.Kind != EComponentKind::Spawner || !HasTag(Spawner, NoSpawnOutsideTag))
					{
						continue;
					}
					const FVector Location = Spawner.GetPlace(State.Transform).GetLocation();
					const int32 SideX = Tile.X + (Location.X > Centre.X ? 1 : -1);
					const int32 SideY = Tile.Y + (Location.Y > Centre.Y ? 1 : -1);
					if (IsOutside(SideX, Tile.Y) && IsOutside(Tile.X, SideY) && IsOutside(SideX, SideY))
					{
						State.Activation.Add(Spawner.Variable, false);
					}
				}
			}
		}

		bool IsOutside(int32 X, int32 Y) const
		{
			if (X < 0 || X >= Input.MapWidth || Y < 0 || Y >= Input.MapHeight)
			{
				return true;
			}
			const FCellData& Cell = Input.Cells[Y * Input.MapWidth + X];
			return !Cell.bValid || Cell.Type == Input.BlockerType;
		}

		// Actor the content pass or an edge object placed.
		struct FPlacedActor
		{
			FString ClassPath;
			FTransform Transform; // of the actor
			int32 Owner = INDEX_NONE; // host whose spawner placed it; none for actors nested deeper
			bool bBorderObject = false; // the builder gave it the tag BorderObject
		};

		// Spawner the game leaves for a pass after the edge objects.
		struct FLateSpawner
		{
			const FTemplateComponent* Component = nullptr;
			const TArray<FWeightedClass>* Elements = nullptr;
			FString Name;
			FTransform Transform; // of the actor that has the spawner
		};

		// One spawner by the game's rules: the actor it places draws from a stream of its own, and so does everything nested in it.
		void SpawnFrom(const FTemplateComponent& Spawner, const FString& Name, const FTransform& ActorTransform, bool bActive, const TArray<FWeightedClass>* Elements, int32 Host, FRandomStream& Parent, int32 Depth, bool bBorderObject = true)
		{
			const TArray<FWeightedClass>& List = Elements ? *Elements : bActive ? Spawner.Activated : Spawner.Deactivated;
			if (Spawner.Type == EElement::ThemeSpawner)
			{
				LateSpawners.Add({ &Spawner, &List, Name, ActorTransform });
				return;
			}
			if (Spawner.SpawnCountMax < 0 || Depth > MaxClassDepth)
			{
				return;
			}
			FRandomStream Stream = MakeChildStream(Parent);
			const FString ClassPath = PickElement(List, Stream);
			const FTransform Transform = GetSpawnTransform(ClassPath, Spawner.GetPlace(ActorTransform));
			if (ClassPath.IsEmpty() || IsEventAsset(ClassPath) || !AddActor(GetElementName(Spawner.Type), Name, ClassPath, Transform))
			{
				return;
			}
			const FTransform Actor = GetActorTransform(ClassPath, Transform);
			// The game spawns exit gates before the content, without the tag it gives all other content.
			const FClassTemplate* Class = Classes.Find(ClassPath);
			const bool bTagged = bBorderObject && !(Class && Class->bExitGate);
			PlacedActors.Add({ ClassPath, Actor, Host, bTagged });
			SpawnContentOf(ClassPath, Name, Actor, Stream, Depth + 1, bTagged);
		}

		// The spawners of an actor a spawner placed, in construction order. Its randomizers draw before them.
		void SpawnContentOf(const FString& ClassPath, const FString& Name, const FTransform& Transform, FRandomStream& Stream, int32 Depth, bool bBorderObject = true)
		{
			const FClassTemplate* Class = Classes.Find(ClassPath);
			if (!Class)
			{
				return;
			}
			FHostState State;
			TArray<const FTemplateComponent*> Randomizers;
			for (const FTemplateComponent& Component : Class->Components)
			{
				if (Component.Kind == EComponentKind::Randomizer)
				{
					Randomizers.Add(&Component);
				}
			}
			if (Randomizers.Num() > 0)
			{
				FRandomStream ScriptStream = Stream;
				const TMap<FString, TArray<FString>> Bindings = ReadRandomizerSpawners(*Class, ScriptStream);
				RandomizeActor(*Class, Bindings, Randomizers, Stream, State);
			}
			for (const FTemplateComponent& Component : Class->Components)
			{
				if (Component.Kind == EComponentKind::Spawner)
				{
					const bool* Override = State.Activation.Find(Component.Variable);
					const TArray<FWeightedClass>* const* Elements = State.Elements.Find(Component.Variable);
					SpawnFrom(Component, Name + TEXT("_") + Component.Variable, Transform, Override ? *Override : Component.bActivatedByDefault, Elements ? *Elements : nullptr, INDEX_NONE, Stream, Depth, bBorderObject);
				}
			}
			PlaceVariations(*Class, Name, Transform, nullptr, Depth);
		}

		// Variation spawners of an actor and of its child actors, and the walls a generator rule puts in the place of a component.
		void PlaceVariations(const FClassTemplate& Class, const FString& Name, const FTransform& Transform, const FHostState* State, int32 Depth)
		{
			for (const FTemplateComponent& Component : Class.Components)
			{
				const FString* Variation = State ? State->Variations.Find(Component.Variable) : nullptr;
				const bool* Override = State ? State->Activation.Find(Component.Variable) : nullptr;
				const FString ComponentName = Name + TEXT("_") + Component.Variable;
				const FTransform ComponentTransform = Component.GetPlace(Transform);
				if (Component.Kind == EComponentKind::ChildActor && !Variation)
				{
					const FClassTemplate* Child = Depth < MaxClassDepth && !(Override && !*Override) ? Classes.Find(Component.ChildClass) : nullptr;
					if (Child)
					{
						PlaceVariations(*Child, ComponentName, ComponentTransform, nullptr, Depth + 1);
					}
					continue;
				}
				const FString ClassPath = Variation ? *Variation : Component.Kind == EComponentKind::VariationSpawner ? Component.ChildClass : FString();
				if (!ClassPath.IsEmpty() && !IsEventAsset(ClassPath))
				{
					AddActor(TEXT("Variation"), ComponentName, ClassPath, ComponentTransform);
				}
			}
		}

		// The content of the basement, the tiles and the pieces. The stream of a tile advances once more for each of its spawners.
		void PlaceContentOfGame()
		{
			const int32 FirstActor = Layout.Actors.Num();
			if (bHasBasement && AddActor(TEXT("Basement"), TEXT("Basement"), LairClass, LairTransform))
			{
				FRandomStream Seeds = MakeStream(Input.Seed, ERandomStream::BasementContent);
				FRandomStream Stream(static_cast<int32>(static_cast<uint32>(Seeds.GetCurrentSeed()) + 1u));
				const FTransform Transform = GetActorTransform(LairClass, LairTransform);
				PlacedActors.Add({ LairClass, Transform, INDEX_NONE, false });
				SpawnContentOf(LairClass, TEXT("Basement"), Transform, Stream, 0);
			}
			AddPass(TEXT("Basement"), 1, bHasBasement ? 1 : 0, bHasBasement ? 1 : 0);
			for (int32 Index = 0; Index < Layout.Hosts.Num(); ++Index)
			{
				const FHostState& State = Layout.Hosts[Index];
				const FClassTemplate* Class = Classes.Find(State.ClassPath);
				if (!Class)
				{
					continue;
				}
				FRandomStream Stream(State.StreamSeed);
				for (const FTemplateComponent* Spawner : SortByName(*Class, EComponentKind::Spawner))
				{
					Stream.GetUnsignedInt();
					const FString Name = State.Name + TEXT("_") + Spawner->Variable;
					// Edge objects have a pass of their own, and a wall of a generator rule replaces its spawner.
					if ((Spawner->Type == EElement::EdgeObjects && Spawner->Weight > 0.0) || SpentSpawners.Contains(Name))
					{
						continue;
					}
					if (State.Variations.Contains(Spawner->Variable))
					{
						MakeChildStream(Stream);
						continue;
					}
					const bool* Override = State.Activation.Find(Spawner->Variable);
					const TArray<FWeightedClass>* const* Elements = State.Elements.Find(Spawner->Variable);
					SpawnFrom(*Spawner, Name, State.Transform, Override ? *Override : Spawner->bActivatedByDefault, Elements ? *Elements : nullptr, Index, Stream, 0);
				}
				PlaceVariations(*Class, State.Name, State.Transform, &State, 0);
			}
			AddPass(TEXT("Content"), Layout.Actors.Num() - FirstActor, Layout.Actors.Num() - FirstActor, Layout.Actors.Num() - FirstActor);
		}

		// Theme spawners: all of them, active. The game visits them in the order of its object table, which is not known; this is the order of the content.
		void PlaceLateContent()
		{
			FRandomStream Seeds = MakeStream(Input.Seed, ERandomStream::LateContent);
			FRandomStream Stream(static_cast<int32>(static_cast<uint32>(Seeds.GetCurrentSeed()) + 1u));
			const int32 Count = LateSpawners.Num();
			int32 Placed = 0;
			for (int32 Index = 0; Index < Count; ++Index)
			{
				const FLateSpawner Late = LateSpawners[Index];
				Stream.GetUnsignedInt();
				FRandomStream Child = MakeChildStream(Stream);
				const FString ClassPath = PickElement(Late.Elements->IsEmpty() ? Late.Component->Activated : *Late.Elements, Child);
				Placed += !ClassPath.IsEmpty() && AddActor(GetElementName(Late.Component->Type), Late.Name, ClassPath, Late.Component->GetPlace(Late.Transform)) ? 1 : 0;
			}
			if (Count > 0)
			{
				AddPass(GetElementName(EElement::ThemeSpawner), Count, Count, Placed);
			}
		}

		// Candidate or blocker of the edge objects: a spawner of a tile or piece with the size of its preview.
		struct FEdgeSpawner
		{
			const FTemplateComponent* Component = nullptr;
			int32 Host = INDEX_NONE;
			FTransform Transform;
			TArray<FBox> Bounds;
		};

		// Collision of the built map an edge object must not touch, in the world.
		struct FEdgeObstacle
		{
			TArray<FQueryShape> Shapes;
			FBox Bounds = FBox(ForceInit);
			TArray<FString> Tags;
			int32 Host = INDEX_NONE;
			int32 Owner = INDEX_NONE; // host whose spawner placed the actor of the component
		};

		// Tags that say nothing about what an edge object may touch.
		static bool IsNeutralTag(const FString& Tag)
		{
			return Tag == TEXT("None") || Tag.Equals(BorderObjectTag, ESearchCase::IgnoreCase) || Tag.Equals(NoSpawnOutsideTag, ESearchCase::IgnoreCase);
		}

		// An object with a tag, such as a door frame, meets only things with the same tag.
		static bool CanMeet(const FTemplateComponent& Object, const TArray<FString>& Tags)
		{
			return !Object.Tags.ContainsByPredicate([&Tags](const FString& Tag)
			{
				return !IsNeutralTag(Tag) && !Tags.ContainsByPredicate([&Tag](const FString& Other) { return Other.Equals(Tag, ESearchCase::IgnoreCase); });
			});
		}

		// Bounds of a preview class at a spawner: every part by itself, and only by its transform to its own parent.
		void AddPreviewBounds(const FString& ClassPath, const FTransform& Transform, double Margin, int32 Depth, TArray<FBox>& OutBounds)
		{
			const FClassTemplate* Class = Depth < MaxClassDepth ? Classes.Find(ClassPath) : nullptr;
			if (!Class)
			{
				return;
			}
			for (const FTemplateComponent& Component : Class->Components)
			{
				if (!Component.bPreviewPart)
				{
					continue;
				}
				for (const FBox& Box : Component.PreviewBounds)
				{
					OutBounds.Add(Box.TransformBy(Component.RelativeTransform).TransformBy(Transform).ExpandBy(Margin));
				}
				if (Component.Kind == EComponentKind::ChildActor)
				{
					AddPreviewBounds(Component.ChildClass, Transform, Margin, Depth + 1, OutBounds);
				}
			}
		}

		FEdgeSpawner MakeEdgeSpawner(const FTemplateComponent& Component, int32 Host)
		{
			FEdgeSpawner Result;
			Result.Component = &Component;
			Result.Host = Host;
			Result.Transform = Component.GetPlace(Layout.Hosts[Host].Transform);
			const FClassTemplate* Preview = Classes.Find(Component.Preview);
			AddPreviewBounds(Component.Preview, Result.Transform, Preview && Preview->ActorTags.Contains(TEXT("NoOffsetOnOverlapCheck")) ? 0.0 : CharacterRadius, 0, Result.Bounds);
			return Result;
		}

		static bool HasName(const TArray<FString>& Tags, const TCHAR* Name)
		{
			return Tags.ContainsByPredicate([Name](const FString& Tag) { return Tag.Equals(Name, ESearchCase::IgnoreCase); });
		}

		static void AddShape(const FQueryShape& Shape, const FTransform& Transform, FEdgeObstacle& Obstacle)
		{
			FQueryShape& World = Obstacle.Shapes.AddDefaulted_GetRef();
			World.Triangles = Shape.Triangles;
			for (const FVector& Point : Shape.Points)
			{
				const FVector Moved = Transform.TransformPosition(Point);
				World.Points.Add(Moved);
				Obstacle.Bounds += Moved;
			}
		}

		// The collision of an actor and its child actors that can block an edge object. Child actors take the tags of what they hang on. Those of a tile block the objects
		// of the same tile, which the tile itself does not; those of an actor that a tile's spawner placed do not, like that actor. The last part is inferred
		// from the Frm_Silo match; the game's client code gives child actors no owner.
		void AddObstacles(const FString& ClassPath, const FTransform& Transform, int32 Host, int32 Owner, const TArray<FString>& ParentTags, const FHostState* State, int32 Depth, TArray<FEdgeObstacle>& OutObstacles)
		{
			const FClassTemplate* Class = Classes.Find(ClassPath);
			if (!Class || Depth > MaxClassDepth)
			{
				return;
			}
			for (const FTemplateComponent& Component : Class->Components)
			{
				const bool bChild = Component.Kind == EComponentKind::ChildActor || Component.Kind == EComponentKind::VariationSpawner;
				if (!bChild && Component.Shapes.IsEmpty() && Component.CollisionMesh.IsEmpty())
				{
					continue;
				}
				TArray<FString> Tags = Component.Tags;
				Tags.Append(Class->ActorTags);
				Tags.Append(ParentTags);
				const FTransform ComponentTransform = Component.GetPlace(Transform);
				if (bChild)
				{
					const FString* Variation = State && Component.Kind == EComponentKind::VariationSpawner ? State->Variations.Find(Component.Variable) : nullptr;
					AddObstacles(Variation ? *Variation : Component.ChildClass, ComponentTransform, INDEX_NONE, Owner, Tags, nullptr, Depth + 1, OutObstacles);
				}
				const bool bBorder = HasName(Tags, BorderObjectTag);
				if (!(bBorder || (Component.bStopsPawns && HasName(Tags, TEXT("SpawnCheckCollision")))) || HasName(Tags, TEXT("IgnoreMapCollision")))
				{
					continue;
				}
				FEdgeObstacle Obstacle;
				for (const FQueryShape& Shape : Component.Shapes)
				{
					AddShape(Shape, ComponentTransform, Obstacle);
				}
				for (const FTransform& Instance : Component.CollisionInstances)
				{
					for (const FQueryShape& Shape : Classes.FindCollision(Component.CollisionMesh))
					{
						AddShape(Shape, Instance * ComponentTransform, Obstacle);
					}
				}
				if (!Obstacle.Shapes.IsEmpty())
				{
					Obstacle.Tags = MoveTemp(Tags);
					Obstacle.Host = bChild ? INDEX_NONE : Host;
					Obstacle.Owner = bChild ? INDEX_NONE : Owner;
					OutObstacles.Add(MoveTemp(Obstacle));
				}
			}
		}

		static bool Touches(const FBox& A, const FBox& B)
		{
			return A.Min.X <= B.Max.X && B.Min.X <= A.Max.X && A.Min.Y <= B.Max.Y && B.Min.Y <= A.Max.Y && A.Min.Z <= B.Max.Z && B.Min.Z <= A.Max.Z;
		}

		static bool Touches(const FBox& Box, const FEdgeObstacle& Obstacle)
		{
			return Touches(Box, Obstacle.Bounds) && Obstacle.Shapes.ContainsByPredicate([&Box](const FQueryShape& Shape)
			{
				if (Shape.Triangles.IsEmpty())
				{
					return TouchesHull(Box, Shape.Points);
				}
				for (int32 Index = 0; Index + 2 < Shape.Triangles.Num(); Index += 3)
				{
					if (TouchesTriangle(Box, Shape.Points[Shape.Triangles[Index]], Shape.Points[Shape.Triangles[Index + 1]], Shape.Points[Shape.Triangles[Index + 2]]))
					{
						return true;
					}
				}
				return false;
			});
		}

		// No axis separates them: the sides of the box, the normal of the triangle and the cross products of their edges.
		static bool TouchesTriangle(const FBox& Box, const FVector& A, const FVector& B, const FVector& C)
		{
			FBox Bounds(ForceInit);
			Bounds += A;
			Bounds += B;
			Bounds += C;
			if (!Touches(Box, Bounds))
			{
				return false;
			}
			const FVector Centre = Box.GetCenter();
			const FVector Extent = Box.GetExtent();
			const FVector Corners[3] = { A - Centre, B - Centre, C - Centre };
			auto IsSeparated = [&](const FVector& Axis)
			{
				const double Reach = FVector::DotProduct(Extent, Axis.GetAbs());
				const double First = FVector::DotProduct(Corners[0], Axis);
				const double Second = FVector::DotProduct(Corners[1], Axis);
				const double Third = FVector::DotProduct(Corners[2], Axis);
				return FMath::Min(First, FMath::Min(Second, Third)) > Reach || FMath::Max(First, FMath::Max(Second, Third)) < -Reach;
			};
			const FVector Edges[3] = { B - A, C - B, A - C };
			if (IsSeparated(FVector::CrossProduct(Edges[0], Edges[1])))
			{
				return false;
			}
			for (const FVector& Edge : Edges)
			{
				if (IsSeparated(FVector::CrossProduct(FVector(1.0, 0.0, 0.0), Edge)) || IsSeparated(FVector::CrossProduct(FVector(0.0, 1.0, 0.0), Edge))
					|| IsSeparated(FVector::CrossProduct(FVector(0.0, 0.0, 1.0), Edge)))
				{
					return false;
				}
			}
			return true;
		}

		// Gilbert-Johnson-Keerthi: whether the difference of the hull and the box holds the origin.
		static bool TouchesHull(const FBox& Box, const TArray<FVector>& Points)
		{
			const FVector Centre = Box.GetCenter();
			const FVector Extent = Box.GetExtent();
			FVector Middle(0.0, 0.0, 0.0);
			for (const FVector& Point : Points)
			{
				Middle = Middle + (Point - Centre);
			}
			auto FindSupport = [&](const FVector& Direction)
			{
				double Best = -TNumericLimits<double>::Max();
				FVector Result(0.0, 0.0, 0.0);
				for (const FVector& Point : Points)
				{
					const double Distance = FVector::DotProduct(Point - Centre, Direction);
					if (Distance > Best)
					{
						Best = Distance;
						Result = Point - Centre;
					}
				}
				return Result + FVector(Direction.X > 0.0 ? Extent.X : -Extent.X, Direction.Y > 0.0 ? Extent.Y : -Extent.Y, Direction.Z > 0.0 ? Extent.Z : -Extent.Z);
			};
			constexpr int32 MaxSteps = 60;
			FVector Simplex[4]; // the newest point last
			int32 Count = 1;
			Simplex[0] = FindSupport(Middle * -1.0);
			FVector Direction = Simplex[0] * -1.0;
			for (int32 Step = 0; Step < MaxSteps; ++Step)
			{
				const double Length = FMath::Sqrt(Direction.SizeSquared());
				if (Length < 1.e-9)
				{
					return true;
				}
				const FVector Point = FindSupport(Direction * (1.0 / Length));
				if (FVector::DotProduct(Point, Direction) < 0.0)
				{
					return false;
				}
				Simplex[Count++] = Point;
				if (ReduceSimplex(Simplex, Count, Direction))
				{
					return true;
				}
			}
			return true;
		}

		// Keeps the part of the simplex nearest to the origin and turns the direction from it to the origin. True when the simplex holds the origin.
		static bool ReduceSimplex(FVector (&Simplex)[4], int32& Count, FVector& Direction)
		{
			const FVector A = Simplex[Count - 1];
			const FVector ToOrigin = A * -1.0;
			auto KeepEdge = [&](const FVector& B)
			{
				const FVector Edge = B - A;
				if (FVector::DotProduct(Edge, ToOrigin) > 0.0)
				{
					Simplex[0] = B;
					Simplex[1] = A;
					Count = 2;
					Direction = FVector::CrossProduct(FVector::CrossProduct(Edge, ToOrigin), Edge);
				}
				else
				{
					Simplex[0] = A;
					Count = 1;
					Direction = ToOrigin;
				}
			};
			auto KeepTriangle = [&](const FVector& B, const FVector& C)
			{
				const FVector ToB = B - A;
				const FVector ToC = C - A;
				const FVector Normal = FVector::CrossProduct(ToB, ToC);
				if (FVector::DotProduct(FVector::CrossProduct(Normal, ToC), ToOrigin) > 0.0)
				{
					KeepEdge(FVector::DotProduct(ToC, ToOrigin) > 0.0 ? C : B);
				}
				else if (FVector::DotProduct(FVector::CrossProduct(ToB, Normal), ToOrigin) > 0.0)
				{
					KeepEdge(B);
				}
				else
				{
					const bool bAbove = FVector::DotProduct(Normal, ToOrigin) > 0.0;
					const FVector First = bAbove ? C : B;
					const FVector Second = bAbove ? B : C;
					Simplex[0] = First;
					Simplex[1] = Second;
					Simplex[2] = A;
					Count = 3;
					Direction = bAbove ? Normal : Normal * -1.0;
				}
			};
			if (Count == 2)
			{
				KeepEdge(Simplex[0]);
				return false;
			}
			if (Count == 3)
			{
				KeepTriangle(Simplex[1], Simplex[0]);
				return false;
			}
			const FVector Others[3] = { Simplex[2], Simplex[1], Simplex[0] };
			for (int32 Side = 0; Side < 3; ++Side)
			{
				const FVector B = Others[Side];
				const FVector C = Others[(Side + 1) % 3];
				FVector Normal = FVector::CrossProduct(B - A, C - A);
				if (FVector::DotProduct(Normal, Others[(Side + 2) % 3] - A) > 0.0)
				{
					Normal = Normal * -1.0;
				}
				if (FVector::DotProduct(Normal, ToOrigin) > 0.0)
				{
					KeepTriangle(B, C);
					return false;
				}
			}
			return true;
		}

		// The builder tags the actors it spawns, quadrant pieces included, but not the tiles.
		static TArray<FString> GetBuilderTags(bool bTagged)
		{
			TArray<FString> Tags;
			if (bTagged)
			{
				Tags.Add(BorderObjectTag);
			}
			return Tags;
		}

		// Edge objects by the game's rules: in random order, those with the most tags first, each only where its preview, widened by the radius of a character, touches
		// no tagged collision, no other edge object or border object of another tile and, for an object without tags, no place of a gameplay element.
		void PlaceEdgeObjectsOfGame()
		{
			TArray<FEdgeSpawner> Spawners;
			TArray<FEdgeSpawner> Blockers;
			TArray<FEdgeObstacle> Obstacles;
			for (int32 Index = 0; Index < Layout.Hosts.Num(); ++Index)
			{
				const FHostState& State = Layout.Hosts[Index];
				const FClassTemplate* Class = Classes.Find(State.ClassPath);
				if (!Class)
				{
					continue;
				}
				for (const FTemplateComponent* Spawner : SortByName(*Class, EComponentKind::Spawner))
				{
					const bool* Override = State.Activation.Find(Spawner->Variable);
					if (!(Spawner->Weight > 0.0) || !(Override ? *Override : Spawner->bActivatedByDefault))
					{
						continue;
					}
					if (Spawner->Type == EElement::EdgeObjects)
					{
						Spawners.Add(MakeEdgeSpawner(*Spawner, Index));
					}
					else if (Spawner->Type == EElement::EdgeObjectsBlocker || HasTag(*Spawner, BorderObjectTag))
					{
						Blockers.Add(MakeEdgeSpawner(*Spawner, Index));
					}
				}
				AddObstacles(State.ClassPath, State.Transform, Index, INDEX_NONE, GetBuilderTags(Index >= Input.Tiles.Num()), &State, 0, Obstacles);
			}
			int32 FirstPlaced = 0;
			auto AddPlacedObstacles = [&]()
			{
				for (; FirstPlaced < PlacedActors.Num(); ++FirstPlaced)
				{
					const FPlacedActor& Actor = PlacedActors[FirstPlaced];
					AddObstacles(Actor.ClassPath, Actor.Transform, INDEX_NONE, Actor.Owner, GetBuilderTags(Actor.bBorderObject), nullptr, 0, Obstacles);
				}
			};
			AddPlacedObstacles();

			TArray<TPair<int32, FBox>> Elements; // host, box around the place of a gameplay element
			for (const FSpawnPoint& Point : SpawnPoints)
			{
				const EElement Type = Point.Component->Type;
				const bool bElement = Point.Component->Kind == EComponentKind::SpawnPoint ? Point.Component->bInteractable
					: Type == EElement::Searchable || Type == EElement::MeatLocker_Small || Type == EElement::Totems || Type == EElement::Hatch || Type == EElement::Bookshelves;
				if (bElement && IsRegistered(Point))
				{
					const FVector Extent(CharacterRadius + SpawnerRadius, CharacterRadius + SpawnerRadius, CharacterRadius + SpawnerRadius);
					Elements.Add({ Point.Host, FBox(Point.Transform.GetLocation() - Extent, Point.Transform.GetLocation() + Extent) });
				}
			}

			FRandomStream Stream = MakeStream(Input.Seed, ERandomStream::EdgeObjects);
			TArray<const FEdgeSpawner*> Order;
			for (const FEdgeSpawner& Spawner : Spawners)
			{
				Order.Add(&Spawner);
			}
			for (int32 Index = Order.Num() - 1; Index >= 0 && Order.Num() > 1; --Index)
			{
				Order.Swap(Index, Stream.RandHelper(Order.Num()));
			}
			// The sort is not stable: objects with the same number of tags change places the way they do in the game.
			Algo::Sort(Order, [](const FEdgeSpawner* A, const FEdgeSpawner* B) { return A->Component->Tags.Num() > B->Component->Tags.Num(); });

			TArray<const FEdgeSpawner*> Chosen;
			for (const FEdgeSpawner& Blocker : Blockers)
			{
				Chosen.Add(&Blocker);
			}
			int32 Placed = 0;
			for (const FEdgeSpawner* Object : Order)
			{
				const FTemplateComponent& Component = *Object->Component;
				const bool bBlocked = Object->Bounds.ContainsByPredicate([&](const FBox& Box)
				{
					return Obstacles.ContainsByPredicate([&](const FEdgeObstacle& Obstacle)
						{
							return Obstacle.Host != Object->Host && Obstacle.Owner != Object->Host && CanMeet(Component, Obstacle.Tags) && Touches(Box, Obstacle);
						})
						|| Chosen.ContainsByPredicate([&](const FEdgeSpawner* Other)
						{
							return Other->Host != Object->Host && CanMeet(Component, Other->Component->Tags) && Other->Bounds.ContainsByPredicate([&Box](const FBox& OtherBox) { return Touches(Box, OtherBox); });
						})
						|| (Component.Tags.IsEmpty() && Elements.ContainsByPredicate([&](const TPair<int32, FBox>& Element) { return Element.Key != Object->Host && Touches(Box, Element.Value); }));
				});
				if (bBlocked)
				{
					continue;
				}
				Chosen.Add(Object);
				FRandomStream ObjectStream(static_cast<int32>(static_cast<uint32>(Stream.GetCurrentSeed()) + 1u));
				Stream.GetUnsignedInt();
				const FHostState& State = Layout.Hosts[Object->Host];
				SpawnFrom(Component, State.Name + TEXT("_") + Component.Variable, State.Transform, true, nullptr, Object->Host, ObjectStream, 0);
				AddPlacedObstacles();
				++Placed;
			}
			AddPass(GetElementName(EElement::EdgeObjects), Order.Num(), Order.Num(), Placed);
		}

		const FElementLayoutInput& Input;
		IClassSource& Classes;
		FElementLayout Layout;
		TArray<FHost> Hosts; // tiles and quadrant pieces, then the basement, attachments and randomized actors
		TArray<FSpawnPoint> SpawnPoints;
		TArray<const FSpawnPoint*> GeneratorPoints;
		TMap<FString, FString> ContentClasses; // by component name
		TMap<FString, TArray<FBox>> CollisionBoxes; // by class path
		TArray<TUniquePtr<TArray<FWeightedClass>>> ElementStorage; // element lists a selection made
		TArray<FString> SpentSpawners; // names of the spawners that placed their actor before the content pass
		TArray<FPlacedActor> PlacedActors; // by the content pass and the edge objects
		TArray<FLateSpawner> LateSpawners;
		FString LairName; // the spawner of the basement
		FString LairClass;
		FTransform LairTransform;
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
