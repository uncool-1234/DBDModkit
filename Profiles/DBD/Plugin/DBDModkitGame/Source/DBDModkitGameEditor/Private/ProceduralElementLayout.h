// Partly derived from CUE4Parse (Apache License, Version 2.0): see THIRD_PARTY_NOTICES.md in the plugin folder.

#pragma once

#include "CoreMinimal.h"
#include "ProceduralTileLayout.h"

// Layout passes that follow the tile layout: border sides, tile variations, quadrant pieces, basement, randomizers, gameplay elements, edge objects
// and the content of the remaining spawners. Works on plain data read from the tilemap and from class templates; spawns nothing.
namespace ProceduralLayout
{
	// EGameplayElementType of the game. The value is part of the random stream index of an element type.
	enum class EElement : uint8
	{
		Generic,
		MeatLocker_Small,
		TileLights,
		MeatLocker_Big,
		Searchable,
		EdgeObjects,
		LivingWorldObjects,
		Hatch,
		Bookshelves,
		Totems,
		QuadrantSpawn,
		EdgeObjectsBlocker,
		BreakableWalls,
		Escape,
		ThemeSpawner,
		Basement_Attachments,
		SteamPipe,
		SteamPipeButton,
		EventSpawner,
		BasementSeance,
		RealmSpawner,
		Cage,
		VoidSpawner,
		Count
	};

	const TCHAR* GetElementName(EElement Type);

	// EDBDDirection of the game.
	enum class EDirection : uint8 { Up, Down, Left, Right, UpLeft, UpRight, DownLeft, DownRight };

	// EQuadrantSpawnType of the game.
	enum class EQuadrantShape : uint8 { LShape, Square, RectX, RectY, Rect, None };

	// Random stream indices. BasementSelection and ActorSelection are those of CUE4Parse's EProceduralRandomStream; the others are the game's.
	enum class ERandomStream : int32
	{
		Default = 0,
		TileSeeds = 5, // one state per tile, in spawn order
		QuadrantSelection = 7,
		ChestCount = 11,
		HatchSelection = 15,
		BasementSelection = 16,
		ActorSelection = 20,
		GameplayPopulation = 21, // plus the element type
		SpawnPoints = 46, // plus the spawn point type
		BasementContent = 57,
		EdgeObjects = 59,
		LateContent = 60
	};

	constexpr int32 InteractablePointType = 5; // ETileSpawnPointType::InteractableObject

	struct FWeightedClass
	{
		FString ClassPath; // empty when the entry names no class
		float Weight = 1.f;
	};

	enum class EComponentKind : uint8 { Spawner, SpawnPoint, Randomizer, VariationSpawner, ChildActor, StaticMesh };

	// The convex hull of points, or a triangle mesh.
	struct FQueryShape
	{
		TArray<FVector> Points;
		TArray<int32> Triangles; // three indices of points each, empty for a hull
	};

	struct FTemplateComponent
	{
		FString Variable;
		EComponentKind Kind = EComponentKind::Spawner;
		FTransform Transform; // relative to the actor, or in the world when detached
		// The engine attaches no static component to a parent that is not static: it keeps its relative transform as its place in the world, wherever the actor is.
		bool bDetached = false;
		// Relative transforms from the root down to the component, only when one of them mirrors: the engine's product of mirrored transforms depends on the order.
		TArray<FTransform> MirroredLinks;
		TArray<FString> Tags;

		// Place in the world on an actor at a transform.
		FTransform GetPlace(const FTransform& Actor) const
		{
			if (bDetached || MirroredLinks.IsEmpty())
			{
				return bDetached ? Transform : Transform * Actor;
			}
			FTransform Place = Actor;
			for (const FTransform& Link : MirroredLinks)
			{
				Place = Link * Place;
			}
			return Place;
		}

		// Spawner; the weight, tier and influence fields are shared with SpawnPoint.
		EElement Type = EElement::Generic;
		bool bActivatedByDefault = true;
		double Weight = 1.0;
		int32 SpawnCountMax = 1;
		int32 PriorityTier = 1;
		float Cost = 1.f;
		bool bInfluenceable = true;
		bool bInfluencer = true;
		TArray<FWeightedClass> Activated;
		TArray<FWeightedClass> Deactivated;

		// SpawnPoint
		bool bInteractable = false; // the point type InteractableObject: a generator location
		bool bNoPole = false;       // the preview is a generator without pole
		FString ObjectClass;        // class the point asks for, empty for the common one

		// Randomizer
		int32 MinPopulation = 0;
		int32 MaxPopulation = 0;
		TArray<TArray<FWeightedClass>> ActivatedLists;
		TArray<TArray<FWeightedClass>> DeactivatedLists;

		// ChildActor: the child class. VariationSpawner: the class without a tag.
		FString ChildClass;
		TArray<TPair<int32, FString>> Variations; // tile tag, class

		// StaticMesh and tagged box components: collision boxes relative to the component
		TArray<FBox> Boxes;

		// What an overlap query of the physics scene meets, relative to the component: shapes of its own, and those of a mesh once per instance.
		TArray<FQueryShape> Shapes;
		FString CollisionMesh; // for IClassSource::FindCollision, empty without collision
		TArray<FTransform> CollisionInstances;
		bool bStopsPawns = false; // blocks the channel Pawn and is not of the object type Ground

		// Spawner: the editor preview. The game measures an edge object by it.
		FString Preview;
		// StaticMesh and ChildActor that count for the size of a preview: at most one level below a root node of the class's own construction script.
		bool bPreviewPart = false;
		FTransform RelativeTransform; // to the parent component
		TArray<FBox> PreviewBounds; // StaticMesh that stops pawns: one box around the simple collision per instance
	};

	// One instruction of a construction script that assigns the spawners of randomizers.
	struct FScriptOp
	{
		enum class EKind : uint8
		{
			RandomBool, // Name = random bool
			JumpIfNot,  // to Target when Name is false
			Jump,       // to Target
			SetArray,   // Name = Items
			Assign      // spawners of the randomizer Name = the array Source
		};
		EKind Kind = EKind::SetArray;
		FString Name;
		FString Source;
		TArray<FString> Items;
		int32 Target = 0;
	};

	// Reaction of a tile to a generator at a spawn point with a tag. bWhenSpawned: Component spawns one of Elements when there is a generator; otherwise Component is removed when there is none.
	struct FGeneratorRule
	{
		FString Tag;
		FString Component;
		bool bWhenSpawned = false;
		TArray<FWeightedClass> Elements;
	};

	// Template of a Blueprint class: its components in construction order (base class first, depth first) and the data its scripts hold.
	struct FClassTemplate
	{
		FString ClassPath;
		FTransform RootTransform; // of the root component
		bool bNativeRoot = false; // the root comes from the native class
		bool bTile = false;       // derives from the game's Tile
		bool bExitGate = false;   // derives from the game's EscapeDoor
		TArray<FString> ActorTags;
		TArray<FTemplateComponent> Components;
		TMap<FString, TArray<EDirection>> Borders; // spawner variable, sides it is listed under, in the order of the list
		TMap<FString, TArray<FString>> RandomizerSpawners; // randomizer variable, spawner variables
		TArray<TArray<FScriptOp>> RandomizerScripts; // one per class, base class first
		TArray<FGeneratorRule> GeneratorRules;
		TArray<TArray<FString>> PointSelectors; // spawn point variables of each TileSpawnPointSelector; the tile keeps one of them
	};

	class IClassSource
	{
	public:
		virtual ~IClassSource() = default;
		// Null when the path is empty or does not load as a Blueprint class. The pointer stays valid for the lifetime of the source.
		virtual const FClassTemplate* Find(const FString& ClassPath) = 0;
		// The collision of a mesh for a query against complex collision. The reference stays valid for the lifetime of the source.
		virtual const TArray<FQueryShape>& FindCollision(const FString& MeshPath) = 0;
	};

	struct FQuadrantShapeRule
	{
		EQuadrantShape Shape = EQuadrantShape::None;
		TArray<TPair<EDirection, int32>> SideLengths;
	};

	struct FQuadrantCategory
	{
		FString Tag;
		TArray<TPair<EQuadrantShape, TArray<FWeightedClass>>> Pools;
	};

	struct FPopulationRange
	{
		EElement Type = EElement::Generic;
		FString DefaultClass;
		int32 Min = 0;
		int32 Max = 0;
		float MinDistance = 0.f; // in tiles
	};

	// Class the theme of the map uses instead of From in the selected spawners of a type. An empty From stands for every class.
	struct FElementSubstitution
	{
		EElement Type = EElement::Generic;
		FString From;
		FString To;
	};

	// Defaults are those of the game's native ProceduralLevelBuilder.
	struct FPopulationSettings
	{
		float TileSize = 1600.f;
		int32 MapWidth = 0;
		float GeneratorProximity = 0.5f;
		float ChestProximity = 1.f;
		float TotemProximity = 1.f;
		float HatchProximity = 1.f;
		float HookProximityToBasement = 1.5f;
		float OutOfProximityFactor = 0.f;
		float HeightAmplifier = 3.f;
		float HeightAmplifierActivationHeight = 350.f;
	};

	struct FTileInstance
	{
		FString ClassPath;
		FTransform Transform;
		bool bBlocker = false;
		int32 X = 0;
		int32 Y = 0;
		int32 Flags = 0;
		int32 BlockWidth = 1;
		int32 BlockHeight = 1;
		bool bBasement = false; // holds the basement of the map
	};

	struct FElementLayoutInput
	{
		TArray<FCellData> Cells;
		int32 MapWidth = 0;
		int32 MapHeight = 0;
		int32 BlockerType = 0;
		int32 BuildingType = 0;
		FVector2D TileSize = FVector2D(1600.0, 1600.0);
		FVector2D CellOrigin = FVector2D(0.0, 0.0); // world position of the centre of cell (0, 0)
		int32 Seed = 0;
		TArray<FTileInstance> Tiles; // in the game's spawn order
		bool bCue4ParseRules = false; // the selection rules of CUE4Parse instead of the game's

		TArray<FQuadrantShapeRule> QuadrantShapes;
		TArray<FQuadrantCategory> QuadrantCategories;
		float QuadrantWeightDecay = 0.01f;

		FPopulationSettings Settings;
		TArray<FPopulationRange> Populations; // ElementsPopulation
		TArray<FPopulationRange> Managed;     // ManagedElementsPopulation with the overrides of the map's row
		int32 GeneratorCount = 0; // fixed number of the game mode; 0 derives it from the players
		int32 PlayerCount = 5;    // survivors and killer: a full trial of four survivors and one killer
		int32 MaxSurvivors = 4;
		int32 MaxKillers = 1;
		int32 ExtraGeneratorCount = 3;
		int32 HatchCount = 0;
		TFunction<float(float)> ChestCurve; // chest count of a random fraction
		int32 ChestCountModifier = 0;
		FString GeneratorClass;
		FString GeneratorNoPoleClass;
		TArray<FElementSubstitution> Substitutions;
	};

	struct FQuadrant
	{
		int32 X = 0;
		int32 Y = 0;
		int32 Corner = 0;
		EQuadrantShape Shape = EQuadrantShape::LShape;
		int32 RotationOffset = 0;
		int32 Order = 0; // rank of the corner's first mark among all corners
	};

	struct FActorPlacement
	{
		FString Category;
		FString Name;
		FString ClassPath;
		FTransform Transform;
	};

	// Spawner a selection chose, in the order of the choice.
	struct FSelectedSpawner
	{
		EElement Type = EElement::Generic;
		FString Name;
		FVector Location;
	};

	struct FPassCount
	{
		FString Name;
		int32 Target = 0;
		int32 Candidates = 0;
		int32 Placed = 0;
	};

	// State of a tile or a quadrant piece after all passes.
	struct FHostState
	{
		FString Name;
		FString ClassPath;
		FTransform Transform;
		TMap<FString, bool> Activation;    // component variable
		TMap<FString, FString> Variations; // component variable, class
		TMap<FString, const TArray<FWeightedClass>*> Elements; // spawner variable, elements set by a randomizer
		int32 StreamSeed = 0; // state of the random stream the tile or piece owns
	};

	struct FElementLayout
	{
		TArray<FQuadrant> Quadrants;
		TArray<FHostState> Hosts; // the tiles in input order, then the quadrant pieces
		TArray<FActorPlacement> Actors;
		TArray<TPair<int32, FString>> RemovedChildActors; // tile index, child actor component variable
		TArray<FPassCount> Passes;
		TArray<FSelectedSpawner> Selected;
	};

	TArray<FQuadrant> FindQuadrants(const FElementLayoutInput& Input);

	FElementLayout BuildElementLayout(const FElementLayoutInput& Input, IClassSource& Classes);
}
