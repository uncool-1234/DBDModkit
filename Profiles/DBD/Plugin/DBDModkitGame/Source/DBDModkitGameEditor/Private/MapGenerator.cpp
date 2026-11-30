#include "MapGenerator.h"
#include "CoreMinimal.h"

#include "Algo/StableSort.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "CoreGlobals.h"
#include "Editor.h"
#include "EditorLevelUtils.h"
#include "Engine/Blueprint.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/DataTable.h"
#include "Engine/LevelStreamingAlwaysLoaded.h"
#include "Engine/World.h"
#include "FileHelpers.h"
#include "Math/RandomStream.h"
#include "Math/Vector2D.h"
#include "Misc/Crc.h"
#include "Misc/PackageName.h"
#include "GameFramework/PlayerStart.h"
#include "GameFramework/WorldSettings.h"
#include "Playtest/DbdPlaytestGameMode.h"
#include "PaperTileLayer.h"
#include "PaperTileMap.h"
#include "UObject/UnrealType.h"

DEFINE_LOG_CATEGORY(LogDbdMapGenerator);

namespace
{
	// Cell size of the game's procedural grid (ProceduralGenerationData.ProceduralTileWidth/Height).
	constexpr float CellWorldSize = 1600.f;

	const TCHAR* TileMapFolderMarker = TEXT("/TiledMaps/Completed/");
	const TCHAR* TileBlueprintRoot = TEXT("/Game/Blueprints/Tiles/");
	const TCHAR* ThemeTableName = TEXT("LevelGen_ThemePropertiesDB");
	const TCHAR* LightTableName = TEXT("LevelGen_LightDataDB");
	const TCHAR* CommonTilePath = TEXT("00-Common");
	const TCHAR* ParadisePackage = TEXT("/Game/Maps/Paradise");
	const TCHAR* TilesFolder = TEXT("Tiles");
	const TCHAR* ElementsFolder = TEXT("Elements");
	const TCHAR* MapsTableName = TEXT("ProceduralMaps");
	const TCHAR* GenerationDataPackage = TEXT("/Game/ProceduralLevelGeneration/ProceduralGenerationData");
	const TCHAR* ExitGateType = TEXT("ExitGate");
	const TCHAR* BasementType = TEXT("MeatLocker_Big");
	const TCHAR* BasementAttachmentType = TEXT("Basement_Attachments");
	const TCHAR* LevelGeneratorClassPath = TEXT("/Game/ProceduralLevelGeneration/LevelGenerator.LevelGenerator_C");
	const TCHAR* ExitElementFolder = TEXT("/Interactable/Escape/");
	const TCHAR* GeneratorClassPath = TEXT("/Game/Blueprints/GameplayElements/Interactable/Generator/GeneratorStandard.GeneratorStandard_C");
	const TCHAR* GeneratorSpawnPointType = TEXT("InteractableObject");

	// Counts of objective elements that no game data defines (the game's own counts are not in the data).
	constexpr int32 AssumedGeneratorCount = 7;
	constexpr int32 AssumedSearchableCount = 3;
	constexpr int32 AssumedHatchCount = 1;
	constexpr int32 AssumedExitGateCount = 2;
	const TCHAR* LightingFolder = TEXT("Lighting");
	const TCHAR* BaseLayerName = TEXT("Base");
	const TCHAR* NumbersLayerName = TEXT("Numbers");
	const TCHAR* TypesLayerName = TEXT("Types");
	const TCHAR* PathsLayerName = TEXT("Paths");
	const TCHAR* BlockerTypeName = TEXT("Blocker");

	// Enum values of the game (jmap enums ETileType, EDensity, EPathType). A layer index k holds the value k+1.
	constexpr int32 TileTypeAny = 2;
	constexpr int32 DensityUnspecified = 0;
	constexpr int32 DensityEmpty = 4;
	constexpr int32 PathNone = 0;
	constexpr int32 PathIndexCount = 5; // Paths indexes 0..4 are Straight, DeadEnd, Corner, Crossroads, TJunction

	// Relaxation stages of the candidate filter, in the order they are tried.
	enum class EStage : int32
	{
		Full,         // Type, Number, Density, Path
		DropDensity,  // Type, Number, Path
		DropPath,     // Type, Number, Density
		TypeNumber,   // Type, Number
	};

	struct FCellData
	{
		bool bValid = false;
		int32 Type = 0;
		int32 Number = 0;
		int32 Density = 0; // 0 when none
		int32 Path = 0;    // EPathType value, 0 when none
		bool bFlipH = false;
		bool bFlipV = false;
		bool bFlipD = false;
	};

	struct FTileEntry
	{
		UClass* Class = nullptr;
		FString Name;
		FString AssetPath;
		int32 Type = 0;
		int32 Number = 0;
		bool bAnyNumber = false; // a Blocker tile with a MaximumCount and no Number matches every cell Number
		int32 Density = 0;
		int32 Path = 0;
		int32 Width = 1;
		int32 Height = 1;
		int32 MaximumCount = 0;
		int32 Spawned = 0;
	};

	struct FCandidate
	{
		int32 TileIndex = 0;
		bool bSwapped = false;
		int32 BlockWidth = 1;
		int32 BlockHeight = 1;
	};

	struct FPlacement
	{
		int32 TileIndex = 0;
		int32 X = 0;
		int32 Y = 0;
		int32 BlockWidth = 1;
		int32 BlockHeight = 1;
		int32 Yaw = 0;
	};

	bool Fail(FString& OutError, const FString& Message)
	{
		OutError = Message;
		UE_LOG(LogDbdMapGenerator, Error, TEXT("Map Generator: %s"), *Message);
		return false;
	}

	bool ReadStringField(const UStruct* Struct, const uint8* Container, const TCHAR* Field, FString& Out)
	{
		const FProperty* Prop = Struct->FindPropertyByName(FName(Field));
		if (!Prop)
		{
			return false;
		}
		const void* Value = Prop->ContainerPtrToValuePtr<void>(Container);
		if (const FStrProperty* StrProp = CastField<FStrProperty>(Prop))
		{
			Out = *static_cast<const FString*>(Value);
			return true;
		}
		if (const FNameProperty* NameProp = CastField<FNameProperty>(Prop))
		{
			Out = static_cast<const FName*>(Value)->ToString();
			return true;
		}
		if (const FTextProperty* TextProp = CastField<FTextProperty>(Prop))
		{
			Out = static_cast<const FText*>(Value)->ToString();
			return true;
		}
		return false;
	}

	// Integer value of an int, byte or enum property (enum properties are read through their underlying numeric property).
	bool ReadIntField(const UStruct* Struct, const void* Container, const TCHAR* Field, int64& Out)
	{
		const FProperty* Prop = Struct->FindPropertyByName(FName(Field));
		if (!Prop)
		{
			return false;
		}
		const void* Value = Prop->ContainerPtrToValuePtr<void>(Container);
		if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(Prop))
		{
			Out = EnumProp->GetUnderlyingProperty()->GetSignedIntPropertyValue(Value);
			return true;
		}
		if (const FNumericProperty* NumProp = CastField<FNumericProperty>(Prop))
		{
			Out = NumProp->GetSignedIntPropertyValue(Value);
			return true;
		}
		return false;
	}

	bool ReadVector2DField(const UStruct* Struct, const void* Container, const TCHAR* Field, FVector2D& Out)
	{
		const FStructProperty* StructProp = CastField<FStructProperty>(Struct->FindPropertyByName(FName(Field)));
		if (!StructProp || StructProp->Struct != TBaseStructure<FVector2D>::Get())
		{
			return false;
		}
		Out = *static_cast<const FVector2D*>(StructProp->ContainerPtrToValuePtr<void>(Container));
		return true;
	}

	bool ReadBoolField(const UStruct* Struct, const void* Container, const TCHAR* Field, bool& Out)
	{
		const FBoolProperty* Prop = CastField<FBoolProperty>(Struct->FindPropertyByName(FName(Field)));
		if (!Prop)
		{
			return false;
		}
		Out = Prop->GetPropertyValue(Prop->ContainerPtrToValuePtr<void>(Container));
		return true;
	}

	// Enum value name of an enum or byte property without the "EnumName::" prefix.
	bool ReadEnumNameField(const UStruct* Struct, const void* Container, const TCHAR* Field, FString& Out)
	{
		const FProperty* Prop = Struct->FindPropertyByName(FName(Field));
		if (!Prop)
		{
			return false;
		}
		const void* Value = Prop->ContainerPtrToValuePtr<void>(Container);
		const UEnum* Enum = nullptr;
		int64 Number = 0;
		if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(Prop))
		{
			Enum = EnumProp->GetEnum();
			Number = EnumProp->GetUnderlyingProperty()->GetSignedIntPropertyValue(Value);
		}
		else if (const FByteProperty* ByteProp = CastField<FByteProperty>(Prop))
		{
			Enum = ByteProp->Enum;
			Number = ByteProp->GetPropertyValue(Value);
		}
		if (!Enum)
		{
			return false;
		}
		Out = Enum->GetNameStringByValue(Number);
		int32 Separator = INDEX_NONE;
		if (Out.FindLastChar(TEXT(':'), Separator))
		{
			Out.MidInline(Separator + 1);
		}
		return true;
	}

	// Asset data of every asset with the given name under the package path, base-game copies before DLC copies, then by package path.
	TArray<FAssetData> FindAssetsByName(const UClass* Class, const TCHAR* PackagePath, const TCHAR* AssetName)
	{
		FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		IAssetRegistry& AssetRegistry = AssetRegistryModule.Get();
		AssetRegistry.WaitForCompletion();

		FARFilter Filter;
		Filter.ClassPaths.Add(Class->GetClassPathName());
		Filter.PackagePaths.Add(FName(PackagePath));
		Filter.bRecursivePaths = true;
		TArray<FAssetData> Assets;
		AssetRegistry.GetAssets(Filter, Assets);
		Assets.RemoveAll([AssetName](const FAssetData& Data) { return Data.AssetName != FName(AssetName); });

		const FString BasePackage = FString(PackagePath) + TEXT("/") + AssetName;
		Assets.Sort([&BasePackage](const FAssetData& A, const FAssetData& B)
		{
			const bool bABase = A.PackageName.ToString() == BasePackage;
			const bool bBBase = B.PackageName.ToString() == BasePackage;
			if (bABase != bBBase)
			{
				return bABase;
			}
			return A.PackageName.ToString() < B.PackageName.ToString();
		});
		return Assets;
	}

	struct FThemeInfo
	{
		FString Name;
		TArray<FString> TileFolders;
	};

	bool FindTheme(const FString& MapFolder, FThemeInfo& OutTheme, FString& OutError)
	{
		for (const FAssetData& TableAsset : FindAssetsByName(UDataTable::StaticClass(), TEXT("/Game/Data"), ThemeTableName))
		{
			const UDataTable* Table = Cast<UDataTable>(TableAsset.GetAsset());
			if (!Table || !Table->GetRowStruct())
			{
				continue;
			}
			const UScriptStruct* RowStruct = Table->GetRowStruct();
			for (const TPair<FName, uint8*>& Row : Table->GetRowMap())
			{
				FString MapPath;
				if (!ReadStringField(RowStruct, Row.Value, TEXT("MapPath"), MapPath) || MapPath != MapFolder)
				{
					continue;
				}
				FString TilePath;
				ReadStringField(RowStruct, Row.Value, TEXT("TilePath"), TilePath);
				if (!ReadStringField(RowStruct, Row.Value, TEXT("Name"), OutTheme.Name) || OutTheme.Name.IsEmpty())
				{
					OutTheme.Name = Row.Key.ToString();
				}
				OutTheme.TileFolders.Reset();
				if (!TilePath.IsEmpty())
				{
					OutTheme.TileFolders.Add(TilePath);
				}
				if (!OutTheme.TileFolders.Contains(CommonTilePath))
				{
					OutTheme.TileFolders.Add(CommonTilePath);
				}
				return true;
			}
		}
		OutError = FString::Printf(TEXT("No %s row with MapPath '%s'"), ThemeTableName, *MapFolder);
		return false;
	}

	bool IsExcludedTileName(const FString& Name)
	{
		return Name.Contains(TEXT("Backup")) || Name.Contains(TEXT("backup")) || Name.Contains(TEXT("_OLD")) || Name.Contains(TEXT("_old"));
	}

	TArray<FTileEntry> BuildTileCatalogue(const TArray<FString>& TileFolders, int32& OutSkippedEvent)
	{
		OutSkippedEvent = 0;
		TArray<FTileEntry> Catalogue;
		UClass* TileClass = LoadObject<UClass>(nullptr, TEXT("/Script/DeadByDaylight.Tile"));
		if (!TileClass)
		{
			UE_LOG(LogDbdMapGenerator, Error, TEXT("Map Generator: class /Script/DeadByDaylight.Tile is not loaded"));
			return Catalogue;
		}

		FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		IAssetRegistry& AssetRegistry = AssetRegistryModule.Get();
		AssetRegistry.WaitForCompletion();

		// Cooked packages hold only the generated class; project Blueprints are listed as UBlueprint.
		FARFilter Filter;
		Filter.ClassPaths.Add(UBlueprint::StaticClass()->GetClassPathName());
		Filter.ClassPaths.Add(UBlueprintGeneratedClass::StaticClass()->GetClassPathName());
		Filter.bRecursiveClasses = true;
		Filter.bRecursivePaths = true;
		for (const FString& Folder : TileFolders)
		{
			Filter.PackagePaths.Add(FName(*(FString(TileBlueprintRoot) + Folder)));
		}
		TArray<FAssetData> Assets;
		AssetRegistry.GetAssets(Filter, Assets);
		Assets.Sort([](const FAssetData& A, const FAssetData& B) { return A.GetObjectPathString() < B.GetObjectPathString(); });

		for (const FAssetData& Asset : Assets)
		{
			FString Name = Asset.AssetName.ToString();
			Name.RemoveFromEnd(TEXT("_C"));
			if (!Name.StartsWith(TEXT("BP_TL_")) || IsExcludedTileName(Name) || Catalogue.ContainsByPredicate([&Name](const FTileEntry& Entry) { return Entry.Name == Name; }))
			{
				continue;
			}
			UObject* AssetObject = Asset.GetAsset();
			UClass* Class = Cast<UClass>(AssetObject);
			if (const UBlueprint* Blueprint = Cast<UBlueprint>(AssetObject))
			{
				Class = Blueprint->GeneratedClass.Get();
			}
			if (!Class || !Class->IsChildOf(TileClass))
			{
				continue;
			}

			const void* Cdo = Class->GetDefaultObject();
			bool bReplacement = false, bOutOfWorld = false;
			ReadBoolField(Class, Cdo, TEXT("Replacement"), bReplacement);
			ReadBoolField(Class, Cdo, TEXT("IsOutOfWorldTile"), bOutOfWorld);
			if (bReplacement || bOutOfWorld)
			{
				++OutSkippedEvent;
				continue;
			}
			FTileEntry Entry;
			Entry.Class = Class;
			Entry.Name = Name;
			Entry.AssetPath = Asset.GetObjectPathString();
			int64 Value = 0;
			if (ReadIntField(Class, Cdo, TEXT("Type"), Value)) Entry.Type = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("Density"), Value)) Entry.Density = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("Path"), Value)) Entry.Path = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("Number"), Value)) Entry.Number = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("MaximumCount"), Value)) Entry.MaximumCount = static_cast<int32>(Value);
			FString TypeName;
			ReadEnumNameField(Class, Cdo, TEXT("Type"), TypeName);
			Entry.bAnyNumber = Entry.Number == 0 && Entry.MaximumCount > 0 && TypeName == BlockerTypeName;
			FVector2D Dimension(1.0, 1.0);
			ReadVector2DField(Class, Cdo, TEXT("Dimension"), Dimension);
			Entry.Width = FMath::Max(1, FMath::RoundToInt(Dimension.X));
			Entry.Height = FMath::Max(1, FMath::RoundToInt(Dimension.Y));
			if (Entry.Density == DensityUnspecified || Entry.Density == DensityEmpty)
			{
				Entry.Density = 0;
			}
			if (Entry.Path == PathNone)
			{
				Entry.Path = 0;
			}
			Catalogue.Add(MoveTemp(Entry));
		}
		return Catalogue;
	}

	const UPaperTileLayer* FindTileLayer(const UPaperTileMap* TileMap, const TCHAR* Name)
	{
		for (const UPaperTileLayer* Layer : TileMap->TileLayers)
		{
			if (Layer && Layer->LayerName.ToString() == Name)
			{
				return Layer;
			}
		}
		return nullptr;
	}

	// Cell has a valid tile of the layer and the layer index of that tile.
	bool GetLayerIndex(const UPaperTileLayer* Layer, int32 X, int32 Y, int32& OutIndex, FPaperTileInfo* OutInfo = nullptr)
	{
		if (!Layer)
		{
			return false;
		}
		const FPaperTileInfo Info = Layer->GetCell(X, Y);
		if (!Info.IsValid())
		{
			return false;
		}
		OutIndex = Info.GetTileIndex();
		if (OutInfo)
		{
			*OutInfo = Info;
		}
		return true;
	}

	// Yaw of a path cell from its flip bits. False when the flip combination has no mapping.
	// With this mapping the fence arms of the border tiles of Jnk_Garage all end at a neighbouring fence tile; the other seven combinations of
	// quarter-turn offset and sign leave at most 44 of the 56 arms connected.
	bool GetPathYaw(const FCellData& Cell, int32& OutYaw)
	{
		const int32 Flips = (Cell.bFlipH ? 4 : 0) | (Cell.bFlipV ? 2 : 0) | (Cell.bFlipD ? 1 : 0);
		switch (Flips)
		{
		case 0: OutYaw = 0; return true;     // none
		case 5: OutYaw = 90; return true;    // H + D
		case 6: OutYaw = 180; return true;   // H + V
		case 3: OutYaw = 270; return true;   // V + D
		default: OutYaw = 0; return false;
		}
	}

	bool TypeMatches(int32 CellType, int32 TileType)
	{
		return CellType == TileTypeAny || TileType == TileTypeAny || CellType == TileType;
	}

	bool StageUsesDensity(EStage Stage)
	{
		return Stage == EStage::Full || Stage == EStage::DropPath;
	}

	bool StageUsesPath(EStage Stage)
	{
		return Stage == EStage::Full || Stage == EStage::DropDensity;
	}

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

	TArray<FCandidate> CollectCandidates(const TArray<FTileEntry>& Catalogue, const TArray<FCellData>& Cells, const TArray<uint8>& Covered, int32 MapWidth, int32 MapHeight, int32 X, int32 Y, EStage Stage)
	{
		TArray<FCandidate> Candidates;
		const FCellData& Cell = Cells[Y * MapWidth + X];
		const bool bUseDensity = StageUsesDensity(Stage);
		const bool bUsePath = StageUsesPath(Stage);
		for (int32 TileIndex = 0; TileIndex < Catalogue.Num(); ++TileIndex)
		{
			const FTileEntry& Tile = Catalogue[TileIndex];
			if (!TypeMatches(Cell.Type, Tile.Type) || (!Tile.bAnyNumber && Tile.Number != Cell.Number))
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
			for (const bool bSwapped : { false, true })
			{
				if (bSwapped && Tile.Width == Tile.Height)
				{
					continue;
				}
				const int32 BlockWidth = bSwapped ? Tile.Height : Tile.Width;
				const int32 BlockHeight = bSwapped ? Tile.Width : Tile.Height;
				if (BlockFits(Cells, Covered, MapWidth, MapHeight, X, Y, BlockWidth, BlockHeight))
				{
					Candidates.Add({ TileIndex, bSwapped, BlockWidth, BlockHeight });
				}
			}
		}
		return Candidates;
	}

	TArray<FCandidate> KeepLargestFootprint(const TArray<FCandidate>& Candidates)
	{
		int32 LargestArea = 0;
		for (const FCandidate& Candidate : Candidates)
		{
			LargestArea = FMath::Max(LargestArea, Candidate.BlockWidth * Candidate.BlockHeight);
		}
		return Candidates.FilterByPredicate([LargestArea](const FCandidate& Candidate) { return Candidate.BlockWidth * Candidate.BlockHeight == LargestArea; });
	}

	bool IsExhausted(const FTileEntry& Tile)
	{
		return Tile.MaximumCount > 0 && Tile.Spawned >= Tile.MaximumCount;
	}

	// Candidates of the first relaxation stage that has a tile within its MaximumCount, reduced to the largest footprint that fits.
	// When every stage only has exhausted tiles, the first stage with candidates is used and OutOverMax is set. Empty when no stage has any.
	TArray<FCandidate> ResolveCell(const TArray<FTileEntry>& Catalogue, const TArray<FCellData>& Cells, const TArray<uint8>& Covered, int32 MapWidth, int32 MapHeight, int32 X, int32 Y, EStage& OutStage, bool& OutOverMax)
	{
		OutOverMax = false;
		bool bHaveFallback = false;
		TArray<FCandidate> Fallback;
		EStage FallbackStage = EStage::Full;
		for (int32 StageIndex = 0; StageIndex < 4; ++StageIndex)
		{
			const EStage Stage = static_cast<EStage>(StageIndex);
			TArray<FCandidate> Candidates = CollectCandidates(Catalogue, Cells, Covered, MapWidth, MapHeight, X, Y, Stage);
			if (Candidates.IsEmpty())
			{
				continue;
			}
			if (!bHaveFallback)
			{
				bHaveFallback = true;
				Fallback = Candidates;
				FallbackStage = Stage;
			}
			Candidates.RemoveAll([&Catalogue](const FCandidate& Candidate) { return IsExhausted(Catalogue[Candidate.TileIndex]); });
			if (Candidates.Num() > 0)
			{
				OutStage = Stage;
				return KeepLargestFootprint(Candidates);
			}
		}
		OutStage = FallbackStage;
		OutOverMax = bHaveFallback;
		return KeepLargestFootprint(Fallback);
	}

	bool FindLightClass(const FString& ThemeName, bool bLowLighting, UClass*& OutClass)
	{
		const TCHAR* DetailsField = bLowLighting ? TEXT("LightingDetailsLowMedium") : TEXT("LightingDetailsHighUltra");
		for (const FAssetData& TableAsset : FindAssetsByName(UDataTable::StaticClass(), TEXT("/Game/Data"), LightTableName))
		{
			const UDataTable* Table = Cast<UDataTable>(TableAsset.GetAsset());
			if (!Table || !Table->GetRowStruct())
			{
				continue;
			}
			uint8* const* RowPtr = Table->GetRowMap().Find(FName(*ThemeName));
			if (!RowPtr)
			{
				continue;
			}
			const UScriptStruct* RowStruct = Table->GetRowStruct();
			const FStructProperty* DetailsProp = CastField<FStructProperty>(RowStruct->FindPropertyByName(FName(DetailsField)));
			if (!DetailsProp)
			{
				return false;
			}
			const uint8* Details = DetailsProp->ContainerPtrToValuePtr<uint8>(*RowPtr);
			const FProperty* BlueprintProp = DetailsProp->Struct->FindPropertyByName(TEXT("LightBlueprint"));
			const FSoftObjectProperty* SoftProp = CastField<FSoftObjectProperty>(BlueprintProp);
			if (!SoftProp)
			{
				return false;
			}
			const FSoftObjectPtr* Ptr = static_cast<const FSoftObjectPtr*>(SoftProp->ContainerPtrToValuePtr<void>(Details));
			const FSoftObjectPath Path = Ptr->ToSoftObjectPath();
			if (Path.IsNull())
			{
				return false;
			}
			OutClass = Cast<UClass>(Path.TryLoad());
			return OutClass != nullptr;
		}
		return false;
	}

	struct FElementSpawner
	{
		USceneComponent* Component = nullptr;
		FString TypeName;
		TArray<TPair<FSoftObjectPath, float>> Elements;
		TArray<TPair<FSoftObjectPath, float>> DeactivatedElements;
		bool bActivatedByDefault = true;
		int32 Tier = 0;
	};

	struct FPopulationEntry
	{
		FString TypeName;
		FString SpawnPointType;
		FSoftObjectPath Blueprint;
		int32 Min = 0;
		int32 Max = 0;
		double MinDistance = 0.0; // in tiles, 0 when the entry has none
	};

	struct FElementStats
	{
		int32 Spawned = 0;
		int32 TypeCount = 0;
		int32 SkippedSpawners = 0;
	};

	bool ReadNumberField(const UStruct* Struct, const void* Container, const TCHAR* Field, double& Out)
	{
		const FNumericProperty* Prop = CastField<FNumericProperty>(Struct->FindPropertyByName(FName(Field)));
		if (!Prop)
		{
			return false;
		}
		const void* Value = Prop->ContainerPtrToValuePtr<void>(Container);
		Out = Prop->IsFloatingPoint() ? Prop->GetFloatingPointPropertyValue(Value) : static_cast<double>(Prop->GetSignedIntPropertyValue(Value));
		return true;
	}

	bool ReadSoftPathField(const UStruct* Struct, const void* Container, const TCHAR* Field, FSoftObjectPath& Out)
	{
		const FSoftObjectProperty* Prop = CastField<FSoftObjectProperty>(Struct->FindPropertyByName(FName(Field)));
		if (!Prop)
		{
			return false;
		}
		Out = static_cast<const FSoftObjectPtr*>(Prop->ContainerPtrToValuePtr<void>(Container))->ToSoftObjectPath();
		return true;
	}

	// Calls Visit(StructType, ElementPtr) for each element of an array-of-struct property.
	template <typename FVisit>
	void ForEachStructElement(const UStruct* Struct, const void* Container, const TCHAR* Field, FVisit Visit)
	{
		const FArrayProperty* ArrayProp = CastField<FArrayProperty>(Struct->FindPropertyByName(FName(Field)));
		const FStructProperty* InnerProp = ArrayProp ? CastField<FStructProperty>(ArrayProp->Inner) : nullptr;
		if (!InnerProp)
		{
			return;
		}
		FScriptArrayHelper Helper(ArrayProp, ArrayProp->ContainerPtrToValuePtr<void>(Container));
		for (int32 Index = 0; Index < Helper.Num(); ++Index)
		{
			Visit(InnerProp->Struct, Helper.GetRawPtr(Index));
		}
	}

	TArray<FPopulationEntry> ReadPopulationEntries(const UObject* Data, const TCHAR* Field)
	{
		TArray<FPopulationEntry> Entries;
		ForEachStructElement(Data->GetClass(), Data, Field, [&Entries](const UStruct* Struct, const void* Element)
		{
			FPopulationEntry Entry;
			ReadEnumNameField(Struct, Element, TEXT("Type"), Entry.TypeName);
			ReadEnumNameField(Struct, Element, TEXT("TileSpawnPointType"), Entry.SpawnPointType);
			ReadSoftPathField(Struct, Element, TEXT("GameplayElementBlueprint"), Entry.Blueprint);
			int64 Value = 0;
			if (ReadIntField(Struct, Element, TEXT("MinPopulation"), Value)) Entry.Min = static_cast<int32>(Value);
			if (ReadIntField(Struct, Element, TEXT("MaxPopulation"), Value)) Entry.Max = static_cast<int32>(Value);
			ReadNumberField(Struct, Element, TEXT("MinDistance"), Entry.MinDistance);
			Entries.Add(MoveTemp(Entry));
		});
		return Entries;
	}

	// Count and distance fields of the tilemap's row in the ProceduralMaps table.
	bool ReadMapRow(const FString& TileMapName, TMap<FString, double>& OutFields)
	{
		for (const FAssetData& TableAsset : FindAssetsByName(UDataTable::StaticClass(), TEXT("/Game/Data"), MapsTableName))
		{
			const UDataTable* Table = Cast<UDataTable>(TableAsset.GetAsset());
			if (!Table || !Table->GetRowStruct())
			{
				continue;
			}
			uint8* const* Row = Table->GetRowMap().Find(FName(*TileMapName));
			if (!Row)
			{
				continue;
			}
			for (const TCHAR* Field : { TEXT("HookMinCount"), TEXT("HookMaxCount"), TEXT("BookShelvesMinCount"), TEXT("BookShelvesMaxCount"), TEXT("LivingWorldObjectsMinCount"), TEXT("LivingWorldObjectsMaxCount"), TEXT("HookMinDistance"), TEXT("BookShelvesMinDistance") })
			{
				double Value = 0;
				if (ReadNumberField(Table->GetRowStruct(), *Row, Field, Value))
				{
					OutFields.Add(Field, Value);
				}
			}
			return true;
		}
		return false;
	}

	void SpawnElement(UWorld* World, UClass* Class, const FTransform& Transform, const FString& TypeName, int32 Index)
	{
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		if (AActor* Actor = World->SpawnActor<AActor>(Class, Transform, SpawnParameters))
		{
			Actor->SetActorLabel(FString::Printf(TEXT("%s_%d"), *TypeName, Index));
			Actor->SetFolderPath(FName(FString(ElementsFolder) / TypeName));
		}
		else
		{
			UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: spawning element %s_%d (%s) failed"), *TypeName, Index, *Class->GetName());
		}
	}

	template <typename T>
	void ShuffleWithStream(TArray<T>& Items, FRandomStream& Stream)
	{
		for (int32 Index = Items.Num() - 1; Index > 0; --Index)
		{
			Items.Swap(Index, Stream.RandRange(0, Index));
		}
	}

	// {class, weight} entries of an array property of structs holding a soft class "SceneElement" and a "Weight".
	void ReadWeightedElements(const UStruct* Struct, const void* Container, const TCHAR* Field, TArray<TPair<FSoftObjectPath, float>>& Out)
	{
		ForEachStructElement(Struct, Container, Field, [&Out](const UStruct* ElementStruct, const void* Element)
		{
			FSoftObjectPath Path;
			if (!ReadSoftPathField(ElementStruct, Element, TEXT("SceneElement"), Path) || Path.IsNull())
			{
				return;
			}
			double Weight = 1.0;
			ReadNumberField(ElementStruct, Element, TEXT("Weight"), Weight);
			Out.Add(TPair<FSoftObjectPath, float>(Path, static_cast<float>(FMath::Max(Weight, 0.0))));
		});
	}

	// Weighted random element of the list, loaded; null when it does not load as an actor class.
	UClass* ChooseElementClass(const TArray<TPair<FSoftObjectPath, float>>& Elements, FRandomStream& Stream)
	{
		float TotalWeight = 0.f;
		for (const TPair<FSoftObjectPath, float>& Element : Elements) TotalWeight += Element.Value;
		float Roll = Stream.FRand() * TotalWeight;
		const TPair<FSoftObjectPath, float>* Chosen = &Elements.Last();
		for (const TPair<FSoftObjectPath, float>& Element : Elements)
		{
			if (Roll < Element.Value)
			{
				Chosen = &Element;
				break;
			}
			Roll -= Element.Value;
		}
		UClass* Class = Cast<UClass>(Chosen->Key.TryLoad());
		if (!Class || !Class->IsChildOf(AActor::StaticClass()))
		{
			UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: element class %s did not load"), *Chosen->Key.ToString());
			return nullptr;
		}
		return Class;
	}

	// Minimum distance in tiles between two objectives of a kind, from the LevelGenerator defaults; 0 when absent.
	double ReadLevelGeneratorDistance(const TCHAR* Field)
	{
		const UClass* Class = LoadObject<UClass>(nullptr, LevelGeneratorClassPath);
		double Value = 0.0;
		if (Class)
		{
			ReadNumberField(Class, Class->GetDefaultObject(), Field, Value);
		}
		return FMath::Max(Value, 0.0);
	}

	// Indexes into Locations in order, skipping any closer than MinDistance (2D) to an index already taken, until Target are taken.
	TArray<int32> PickSpaced(const TArray<FVector>& Locations, int32 Target, double MinDistance)
	{
		TArray<int32> Picks;
		for (int32 Index = 0; Index < Locations.Num() && Picks.Num() < Target; ++Index)
		{
			const bool bTooClose = MinDistance > 0.0 && Picks.ContainsByPredicate([&](int32 Taken) { return FVector::Dist2D(Locations[Taken], Locations[Index]) < MinDistance; });
			if (!bTooClose)
			{
				Picks.Add(Index);
			}
		}
		return Picks;
	}

	// Exit gate elements live under Interactable/Escape and have "Escape" in their name; hatches and blockers share the folder.
	bool IsExitGateElement(const FSoftObjectPath& Path)
	{
		const FString Name = Path.GetAssetName();
		return Path.ToString().Contains(ExitElementFolder) && Name.Contains(TEXT("Escape")) && !Name.Contains(TEXT("Blocker"));
	}

	// Moves the two spawners that are farthest apart (2D) to the front; with fewer than two spawners the order is unchanged.
	void OrderFarthestPairFirst(TArray<FElementSpawner>& Spawners)
	{
		double Best = -1.0;
		int32 BestA = 0, BestB = 0;
		for (int32 A = 0; A < Spawners.Num(); ++A)
		{
			for (int32 B = A + 1; B < Spawners.Num(); ++B)
			{
				const double Distance = FVector::DistSquared2D(Spawners[A].Component->GetComponentLocation(), Spawners[B].Component->GetComponentLocation());
				if (Distance > Best)
				{
					Best = Distance;
					BestA = A;
					BestB = B;
				}
			}
		}
		if (Best >= 0.0)
		{
			Spawners.Swap(0, BestA);
			Spawners.Swap(1, BestB == 0 ? BestA : BestB);
		}
	}

	// TileSpawnPoint components of the tile actors: tile by tile, each tile's components by name.
	TArray<USceneComponent*> CollectTileSpawnPoints(const TArray<AActor*>& TileActors, const UClass* SpawnPointClass)
	{
		TArray<USceneComponent*> SpawnPoints;
		for (AActor* Tile : TileActors)
		{
			TArray<USceneComponent*> Components;
			Tile->GetComponents(Components);
			Components.Sort([](const USceneComponent& A, const USceneComponent& B) { return A.GetName() < B.GetName(); });
			for (USceneComponent* Component : Components)
			{
				if (Component->IsA(SpawnPointClass))
				{
					SpawnPoints.Add(Component);
				}
			}
		}
		return SpawnPoints;
	}

	// Places the play test's player start on a Survivor spawn point, or at the world origin when the tiles have none.
	// The point is drawn with its own stream, so the element picks are unaffected. Returns the number of Survivor spawn points.
	int32 SpawnPlaytestStart(UWorld* World, const TArray<AActor*>& TileActors, int32 Seed)
	{
		FVector Location = FVector::ZeroVector;
		FRotator Rotation = FRotator::ZeroRotator;
		TArray<USceneComponent*> Survivors;
		if (UClass* SpawnPointClass = LoadObject<UClass>(nullptr, TEXT("/Script/DeadByDaylight.TileSpawnPoint")))
		{
			for (USceneComponent* Point : CollectTileSpawnPoints(TileActors, SpawnPointClass))
			{
				FString PointType;
				if (ReadEnumNameField(SpawnPointClass, Point, TEXT("TileSpawnPointType"), PointType) && PointType == TEXT("Survivor"))
				{
					Survivors.Add(Point);
				}
			}
		}
		if (Survivors.IsEmpty())
		{
			UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: no Survivor spawn point, play test starts at the world origin"));
		}
		else
		{
			FRandomStream PlayStream(Seed);
			const USceneComponent* Point = Survivors[PlayStream.RandRange(0, Survivors.Num() - 1)];
			Location = Point->GetComponentLocation();
			Rotation = FRotator(0.f, Point->GetComponentRotation().Yaw, 0.f);
		}
		Location += FVector(0.f, 0.f, 100.f);

		if (APlayerStart* Start = World->SpawnActor<APlayerStart>(APlayerStart::StaticClass(), Location, Rotation))
		{
			Start->SetActorLabel(TEXT("PlayerStart_Survivor"));
			Start->SetFolderPath(FName(TEXT("Playtest")));
		}
		World->GetWorldSettings()->DefaultGameMode = ADbdPlaytestGameMode::StaticClass();
		return Survivors.Num();
	}

	// Spawns the gameplay elements of the ActorSpawner and TileSpawnPoint components of the tile actors.
	FElementStats PopulateElements(UWorld* World, const TArray<AActor*>& TileActors, const FString& TileMapName, FRandomStream& Stream)
	{
		FElementStats Stats;
		UClass* SpawnerClass = LoadObject<UClass>(nullptr, TEXT("/Script/DeadByDaylight.ActorSpawner"));
		UClass* SpawnPointClass = LoadObject<UClass>(nullptr, TEXT("/Script/DeadByDaylight.TileSpawnPoint"));
		if (!SpawnerClass || !SpawnPointClass)
		{
			UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: ActorSpawner or TileSpawnPoint class is not loaded, no elements spawned"));
			return Stats;
		}

		TMap<FString, TArray<FElementSpawner>> SpawnersByType;
		TArray<FElementSpawner> Basements, Attachments;
		const TArray<USceneComponent*> SpawnPoints = CollectTileSpawnPoints(TileActors, SpawnPointClass);
		for (AActor* Tile : TileActors)
		{
			TArray<USceneComponent*> Components;
			Tile->GetComponents(Components);
			Components.Sort([](const USceneComponent& A, const USceneComponent& B) { return A.GetName() < B.GetName(); });
			for (USceneComponent* Component : Components)
			{
				if (!Component->IsA(SpawnerClass))
				{
					continue;
				}
				FElementSpawner Spawner;
				Spawner.Component = Component;
				ReadEnumNameField(SpawnerClass, Component, TEXT("Type"), Spawner.TypeName);
				ReadBoolField(SpawnerClass, Component, TEXT("ActivatedByDefault"), Spawner.bActivatedByDefault);
				int64 Tier = 0;
				if (ReadIntField(SpawnerClass, Component, TEXT("SpawnPriorityTier"), Tier)) Spawner.Tier = static_cast<int32>(Tier);
				ReadWeightedElements(SpawnerClass, Component, TEXT("ActivatedSceneElement"), Spawner.Elements);
				ReadWeightedElements(SpawnerClass, Component, TEXT("DeactivatedSceneElement"), Spawner.DeactivatedElements);
				if (Spawner.TypeName == BasementAttachmentType && (!Spawner.Elements.IsEmpty() || !Spawner.DeactivatedElements.IsEmpty()))
				{
					Attachments.Add(MoveTemp(Spawner));
					continue;
				}
				if (Spawner.Elements.IsEmpty())
				{
					++Stats.SkippedSpawners;
					continue;
				}
				if (Spawner.TypeName == BasementType)
				{
					Basements.Add(MoveTemp(Spawner));
					continue;
				}
				if (Spawner.TypeName == TEXT("Escape") || IsExitGateElement(Spawner.Elements[0].Key))
				{
					Spawner.TypeName = ExitGateType;
				}
				SpawnersByType.FindOrAdd(Spawner.TypeName).Add(MoveTemp(Spawner));
			}
		}

		TMap<FString, double> MapRow;
		ReadMapRow(TileMapName, MapRow);
		TArray<FPopulationEntry> Population, Managed;
		TArray<FAssetData> DataAssets;
		FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		AssetRegistryModule.Get().GetAssetsByPackageName(FName(GenerationDataPackage), DataAssets);
		if (DataAssets.Num() > 0 && DataAssets[0].GetAsset())
		{
			Population = ReadPopulationEntries(DataAssets[0].GetAsset(), TEXT("ElementsPopulation"));
			Managed = ReadPopulationEntries(DataAssets[0].GetAsset(), TEXT("ManagedElementsPopulation"));
		}
		else
		{
			UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: %s not found, using spawner defaults"), GenerationDataPackage);
		}

		auto RowRange = [&MapRow](const TCHAR* MinField, const TCHAR* MaxField, int32& OutMin, int32& OutMax)
		{
			const double* Min = MapRow.Find(MinField);
			const double* Max = MapRow.Find(MaxField);
			if (Min && Max && *Min >= 0)
			{
				OutMin = static_cast<int32>(*Min);
				OutMax = static_cast<int32>(FMath::Max(*Min, *Max));
				return true;
			}
			return false;
		};

		TArray<FString> TypeNames;
		SpawnersByType.GetKeys(TypeNames);
		TypeNames.Sort();
		for (const FString& TypeName : TypeNames)
		{
			TArray<FElementSpawner>& Spawners = SpawnersByType[TypeName];
			int32 Min = 0, Max = 0;
			bool bRanged = false;
			if (TypeName == TEXT("MeatLocker_Small")) bRanged = RowRange(TEXT("HookMinCount"), TEXT("HookMaxCount"), Min, Max);
			else if (TypeName == TEXT("Bookshelves")) bRanged = RowRange(TEXT("BookShelvesMinCount"), TEXT("BookShelvesMaxCount"), Min, Max);
			else if (TypeName == TEXT("LivingWorldObjects")) bRanged = RowRange(TEXT("LivingWorldObjectsMinCount"), TEXT("LivingWorldObjectsMaxCount"), Min, Max);
			bool bAssumed = false;
			if (!bRanged)
			{
				const FPopulationEntry* Entry = Managed.FindByPredicate([&TypeName](const FPopulationEntry& E) { return E.TypeName == TypeName; });
				if (!Entry)
				{
					Entry = Population.FindByPredicate([&TypeName](const FPopulationEntry& E) { return E.TypeName == TypeName && E.SpawnPointType == TEXT("Unspecified"); });
				}
				if (Entry)
				{
					Min = Entry->Min;
					Max = FMath::Max(Entry->Min, Entry->Max);
					bRanged = true;
				}
			}
			if (!bRanged)
			{
				const int32 Assumed = TypeName == TEXT("Searchable") ? AssumedSearchableCount : TypeName == TEXT("Hatch") ? AssumedHatchCount : TypeName == ExitGateType ? AssumedExitGateCount : 0;
				if (Assumed > 0)
				{
					Min = Max = Assumed;
					bRanged = true;
					bAssumed = true;
				}
			}

			int32 Target = 0;
			if (bRanged)
			{
				if (TypeName == ExitGateType)
				{
					OrderFarthestPairFirst(Spawners);
				}
				else
				{
					ShuffleWithStream(Spawners, Stream);
					Algo::StableSort(Spawners, [](const FElementSpawner& A, const FElementSpawner& B) { return A.Tier > B.Tier; });
				}
				Target = FMath::Min(Stream.RandRange(Min, Max), Spawners.Num());
			}
			else
			{
				Spawners.RemoveAll([](const FElementSpawner& S) { return !S.bActivatedByDefault; });
				Target = Spawners.Num();
			}

			double MinDistance = 0.0;
			if (const FPopulationEntry* ManagedEntry = Managed.FindByPredicate([&TypeName](const FPopulationEntry& E) { return E.TypeName == TypeName; }))
			{
				MinDistance = ManagedEntry->MinDistance;
			}
			const double* RowDistance = TypeName == TEXT("MeatLocker_Small") ? MapRow.Find(TEXT("HookMinDistance")) : TypeName == TEXT("Bookshelves") ? MapRow.Find(TEXT("BookShelvesMinDistance")) : nullptr;
			if (RowDistance && *RowDistance > 0.0)
			{
				MinDistance = *RowDistance;
			}
			if (TypeName == TEXT("Searchable")) MinDistance = ReadLevelGeneratorDistance(TEXT("MinProximityBetweenChests"));
			else if (TypeName == TEXT("Hatch")) MinDistance = ReadLevelGeneratorDistance(TEXT("MinProximityBetweenHatches"));
			TArray<FVector> Locations;
			for (const FElementSpawner& Candidate : Spawners)
			{
				Locations.Add(Candidate.Component->GetComponentLocation());
			}
			const TArray<int32> Picks = bRanged ? PickSpaced(Locations, Target, MinDistance * CellWorldSize) : PickSpaced(Locations, Target, 0.0);
			const int32 Short = Target - Picks.Num();

			int32 Spawned = 0;
			for (const int32 PickIndex : Picks)
			{
				const FElementSpawner& Spawner = Spawners[PickIndex];
				if (UClass* Class = ChooseElementClass(Spawner.Elements, Stream))
				{
					SpawnElement(World, Class, Spawner.Component->GetComponentTransform(), TypeName, Spawned);
					++Spawned;
				}
			}
			UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: element %s target=%d spawners=%d spawned=%d assumed=%d short=%d"), *TypeName, Target, Spawners.Num(), Spawned, bAssumed ? 1 : 0, Short);
			Stats.Spawned += Spawned;
			++Stats.TypeCount;
		}

		const AActor* BasementTile = nullptr;
		if (Basements.Num() > 0)
		{
			const FElementSpawner& Basement = Basements[Stream.RandRange(0, Basements.Num() - 1)];
			BasementTile = Basement.Component->GetOwner();
			int32 Spawned = 0;
			if (UClass* Class = ChooseElementClass(Basement.Elements, Stream))
			{
				SpawnElement(World, Class, Basement.Component->GetComponentTransform(), TEXT("Basement"), 0);
				Spawned = 1;
			}
			UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: element Basement target=1 spawners=%d spawned=%d assumed=0 short=0 tile=%s"), Basements.Num(), Spawned, *BasementTile->GetActorLabel());
			Stats.Spawned += Spawned;
			++Stats.TypeCount;
		}
		else
		{
			UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: element Basement target=0 spawners=0 spawned=0 assumed=0 short=0"));
		}

		// Attachments of a basement tile use the activated elements, those of every other tile the deactivated ones.
		int32 AttachmentsSpawned = 0;
		for (const FElementSpawner& Attachment : Attachments)
		{
			const TArray<TPair<FSoftObjectPath, float>>& Elements = Attachment.Component->GetOwner() == BasementTile ? Attachment.Elements : Attachment.DeactivatedElements;
			if (Elements.IsEmpty())
			{
				continue;
			}
			if (UClass* Class = ChooseElementClass(Elements, Stream))
			{
				SpawnElement(World, Class, Attachment.Component->GetComponentTransform(), BasementAttachmentType, AttachmentsSpawned);
				++AttachmentsSpawned;
			}
		}
		if (Attachments.Num() > 0)
		{
			UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: element %s target=%d spawners=%d spawned=%d assumed=0 short=0"), BasementAttachmentType, Attachments.Num(), Attachments.Num(), AttachmentsSpawned);
			Stats.Spawned += AttachmentsSpawned;
			++Stats.TypeCount;
		}

		if (!SpawnersByType.Contains(ExitGateType))
		{
			UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: element %s target=0 spawners=0 spawned=0 assumed=1 short=0"), ExitGateType);
		}

		if (UClass* GeneratorClass = LoadObject<UClass>(nullptr, GeneratorClassPath))
		{
			TArray<USceneComponent*> Matching;
			for (USceneComponent* Point : SpawnPoints)
			{
				FString PointType;
				if (ReadEnumNameField(SpawnPointClass, Point, TEXT("TileSpawnPointType"), PointType) && PointType == GeneratorSpawnPointType)
				{
					Matching.Add(Point);
				}
			}
			ShuffleWithStream(Matching, Stream);
			TArray<FVector> Locations;
			for (const USceneComponent* Point : Matching)
			{
				Locations.Add(Point->GetComponentLocation());
			}
			const TArray<int32> Picks = PickSpaced(Locations, AssumedGeneratorCount, ReadLevelGeneratorDistance(TEXT("MinProximityBetweenGenerators")) * CellWorldSize);
			for (int32 Index = 0; Index < Picks.Num(); ++Index)
			{
				SpawnElement(World, GeneratorClass, Matching[Picks[Index]]->GetComponentTransform(), TEXT("Generator"), Index);
			}
			UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: element Generator target=%d spawners=%d spawned=%d assumed=1 short=%d"), AssumedGeneratorCount, Matching.Num(), Picks.Num(), AssumedGeneratorCount - Picks.Num());
			Stats.Spawned += Picks.Num();
			++Stats.TypeCount;
		}
		else
		{
			UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: generator class %s did not load"), GeneratorClassPath);
		}

		for (const FPopulationEntry& Entry : Population)
		{
			if (Entry.Blueprint.IsNull() || Entry.SpawnPointType == TEXT("Unspecified") || Entry.SpawnPointType == TEXT("Survivor") || Entry.SpawnPointType == TEXT("Killer"))
			{
				continue;
			}
			UClass* Class = Cast<UClass>(Entry.Blueprint.TryLoad());
			if (!Class || !Class->IsChildOf(AActor::StaticClass()))
			{
				continue;
			}
			TArray<USceneComponent*> Matching;
			for (USceneComponent* Point : SpawnPoints)
			{
				FString PointType;
				if (ReadEnumNameField(SpawnPointClass, Point, TEXT("TileSpawnPointType"), PointType) && PointType == Entry.SpawnPointType)
				{
					Matching.Add(Point);
				}
			}
			ShuffleWithStream(Matching, Stream);
			const int32 Target = FMath::Min(Stream.RandRange(Entry.Min, FMath::Max(Entry.Min, Entry.Max)), Matching.Num());
			const FString Name = FString(TEXT("SpawnPoint_")) + Entry.SpawnPointType;
			for (int32 Index = 0; Index < Target; ++Index)
			{
				SpawnElement(World, Class, Matching[Index]->GetComponentTransform(), Name, Index);
			}
			UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: element %s target=%d spawners=%d spawned=%d"), *Name, Target, Matching.Num(), Target);
			Stats.Spawned += Target;
			++Stats.TypeCount;
		}
		return Stats;
	}

	uint32 HashPlacements(const TArray<FTileEntry>& Catalogue, const TArray<FPlacement>& Placements)
	{
		FString Joined;
		for (const FPlacement& Placement : Placements)
		{
			Joined += FString::Printf(TEXT("%s %d %d %d\n"), *Catalogue[Placement.TileIndex].Class->GetName(), Placement.X, Placement.Y, Placement.Yaw);
		}
		return FCrc::StrCrc32(*Joined);
	}
}

FString GetMapGeneratorTileMapFolder(const FString& PackageName)
{
	const int32 MarkerPos = PackageName.Find(TileMapFolderMarker, ESearchCase::IgnoreCase);
	if (MarkerPos == INDEX_NONE)
	{
		return FString();
	}
	const FString Rest = PackageName.Mid(MarkerPos + FCString::Strlen(TileMapFolderMarker));
	FString Folder;
	if (!Rest.Split(TEXT("/"), &Folder, nullptr))
	{
		return FString();
	}
	return Folder;
}

FString GetMapGeneratorDefaultOutput(const FString& TileMapName)
{
	return FString(TEXT("/Game/GeneratedMaps/")) + TileMapName;
}

bool GenerateMap(const FMapGeneratorSettings& Settings, FString& OutError)
{
	UPaperTileMap* TileMap = Cast<UPaperTileMap>(Settings.TileMap.TryLoad());
	if (!TileMap)
	{
		return Fail(OutError, FString::Printf(TEXT("Tile map not found: %s"), *Settings.TileMap.ToString()));
	}
	const FString TileMapName = Settings.TileMap.GetAssetName();
	const FString MapFolder = GetMapGeneratorTileMapFolder(Settings.TileMap.GetLongPackageName());
	if (MapFolder.IsEmpty())
	{
		return Fail(OutError, FString::Printf(TEXT("Tile map is not under %s: %s"), TileMapFolderMarker, *Settings.TileMap.ToString()));
	}
	if (!FPackageName::IsValidLongPackageName(Settings.OutputPackage))
	{
		return Fail(OutError, FString::Printf(TEXT("Invalid output package: '%s'"), *Settings.OutputPackage));
	}

	FThemeInfo Theme;
	if (!FindTheme(MapFolder, Theme, OutError))
	{
		return Fail(OutError, OutError);
	}

	int32 SkippedEventTiles = 0;
	const TArray<FTileEntry> Catalogue = [&Theme, &SkippedEventTiles]()
	{
		TArray<FTileEntry> Result = BuildTileCatalogue(Theme.TileFolders, SkippedEventTiles);
		Result.Sort([](const FTileEntry& A, const FTileEntry& B) { return A.AssetPath < B.AssetPath; });
		return Result;
	}();
	UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: theme %s, %d tile classes in %s, %d event or out-of-world tile classes left out"), *Theme.Name, Catalogue.Num(), *FString::Join(Theme.TileFolders, TEXT(", ")), SkippedEventTiles);
	if (Catalogue.IsEmpty())
	{
		return Fail(OutError, FString::Printf(TEXT("No tile classes for theme %s"), *Theme.Name));
	}

	const int32 MapWidth = TileMap->MapWidth;
	const int32 MapHeight = TileMap->MapHeight;
	if (MapWidth <= 0 || MapHeight <= 0)
	{
		return Fail(OutError, FString::Printf(TEXT("Tile map %s has no cells"), *TileMapName));
	}

	const UPaperTileLayer* BaseLayer = FindTileLayer(TileMap, BaseLayerName);
	const UPaperTileLayer* NumbersLayer = FindTileLayer(TileMap, NumbersLayerName);
	const UPaperTileLayer* TypesLayer = FindTileLayer(TileMap, TypesLayerName);
	const UPaperTileLayer* PathsLayer = FindTileLayer(TileMap, PathsLayerName);

	TArray<FCellData> Cells;
	Cells.SetNum(MapWidth * MapHeight);
	int32 CellCount = 0;
	int32 UnknownPathCount = 0;
	for (int32 Y = 0; Y < MapHeight; ++Y)
	{
		for (int32 X = 0; X < MapWidth; ++X)
		{
			FCellData& Cell = Cells[Y * MapWidth + X];
			int32 Index = 0;
			if (!GetLayerIndex(BaseLayer, X, Y, Index))
			{
				continue;
			}
			Cell.bValid = true;
			Cell.Type = Index + 1;
			++CellCount;
			if (GetLayerIndex(NumbersLayer, X, Y, Index))
			{
				Cell.Number = Index + 1;
			}
			if (GetLayerIndex(TypesLayer, X, Y, Index))
			{
				const int32 Density = Index + 1;
				Cell.Density = (Density == DensityUnspecified || Density == DensityEmpty) ? 0 : Density;
			}
			FPaperTileInfo PathInfo;
			if (GetLayerIndex(PathsLayer, X, Y, Index, &PathInfo))
			{
				if (Index < PathIndexCount)
				{
					Cell.Path = Index + 1;
					Cell.bFlipH = PathInfo.HasFlag(EPaperTileFlags::FlipHorizontal);
					Cell.bFlipV = PathInfo.HasFlag(EPaperTileFlags::FlipVertical);
					Cell.bFlipD = PathInfo.HasFlag(EPaperTileFlags::FlipDiagonal);
				}
				else
				{
					++UnknownPathCount;
				}
			}
		}
	}

	FRandomStream Stream(Settings.Seed);
	TArray<uint8> Covered;
	Covered.SetNumZeroed(MapWidth * MapHeight);
	TArray<FTileEntry> Spawnable = Catalogue;
	TArray<FPlacement> Placements;
	int32 RelaxedDropDensity = 0, RelaxedDropPath = 0, RelaxedTypeNumber = 0;
	int32 UnmappedFlipCount = 0;
	int32 CoveredCount = 0;
	int32 UnresolvedCount = 0;
	int32 OverMaxCount = 0;

	for (int32 Y = 0; Y < MapHeight; ++Y)
	{
		for (int32 X = 0; X < MapWidth; ++X)
		{
			const int32 Index = Y * MapWidth + X;
			const FCellData& Cell = Cells[Index];
			if (!Cell.bValid || Covered[Index])
			{
				continue;
			}

			EStage Stage = EStage::Full;
			bool bOverMax = false;
			TArray<FCandidate> Candidates = ResolveCell(Spawnable, Cells, Covered, MapWidth, MapHeight, X, Y, Stage, bOverMax);
			if (Candidates.IsEmpty())
			{
				++UnresolvedCount;
				UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: unresolved cell %d,%d type=%d number=%d density=%d path=%d"), X, Y, Cell.Type, Cell.Number, Cell.Density, Cell.Path);
				continue;
			}
			switch (Stage)
			{
			case EStage::DropDensity: ++RelaxedDropDensity; break;
			case EStage::DropPath: ++RelaxedDropPath; break;
			case EStage::TypeNumber: ++RelaxedTypeNumber; break;
			default: break;
			}

			if (bOverMax)
			{
				++OverMaxCount;
			}

			const FCandidate Picked = Candidates[Stream.RandRange(0, Candidates.Num() - 1)];
			FPlacement Placement;
			Placement.TileIndex = Picked.TileIndex;
			Placement.X = X;
			Placement.Y = Y;
			Placement.BlockWidth = Picked.BlockWidth;
			Placement.BlockHeight = Picked.BlockHeight;
			if (Cell.Path != 0)
			{
				if (!GetPathYaw(Cell, Placement.Yaw))
				{
					++UnmappedFlipCount;
				}
			}
			else
			{
				Placement.Yaw = 90 * Stream.RandRange(0, 3);
			}
			if (Picked.bSwapped)
			{
				Placement.Yaw = (Placement.Yaw + 90) % 360;
			}

			for (int32 DY = 0; DY < Placement.BlockHeight; ++DY)
			{
				for (int32 DX = 0; DX < Placement.BlockWidth; ++DX)
				{
					Covered[(Y + DY) * MapWidth + (X + DX)] = 1;
				}
			}
			CoveredCount += Placement.BlockWidth * Placement.BlockHeight;
			++Spawnable[Picked.TileIndex].Spawned;
			Placements.Add(Placement);
			UE_LOG(LogDbdMapGenerator, Verbose, TEXT("Map Generator: place %s at %d,%d size %dx%d yaw %d"), *Spawnable[Picked.TileIndex].Name, X, Y, Placement.BlockWidth, Placement.BlockHeight, Placement.Yaw);
		}
	}

	const uint32 Hash = HashPlacements(Spawnable, Placements);

	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(false);
	if (!World)
	{
		return Fail(OutError, TEXT("Creating the new map failed"));
	}

	TArray<AActor*> TileActors;
	for (const FPlacement& Placement : Placements)
	{
		const FTileEntry& Tile = Spawnable[Placement.TileIndex];
		const float CenterX = (Placement.X + Placement.BlockWidth * 0.5f - MapWidth * 0.5f) * CellWorldSize;
		const float CenterY = (Placement.Y + Placement.BlockHeight * 0.5f - MapHeight * 0.5f) * CellWorldSize;
		const FTransform Transform(FRotator(0.f, static_cast<float>(Placement.Yaw), 0.f), FVector(CenterX, CenterY, 0.f));
		FActorSpawnParameters SpawnParameters;
		SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		AActor* Actor = World->SpawnActor<AActor>(Tile.Class, Transform, SpawnParameters);
		if (!Actor)
		{
			return Fail(OutError, FString::Printf(TEXT("Spawning %s at %d,%d failed"), *Tile.Name, Placement.X, Placement.Y));
		}
		Actor->SetActorLabel(FString::Printf(TEXT("%s_%d_%d"), *Tile.Name, Placement.X, Placement.Y));
		Actor->SetFolderPath(FName(TilesFolder));
		TileActors.Add(Actor);
	}

	FElementStats ElementStats;
	if (Settings.bPopulateElements)
	{
		ElementStats = PopulateElements(World, TileActors, TileMapName, Stream);
	}

	FString LightingSummary = TEXT("none");
	UClass* LightClass = nullptr;
	if (FindLightClass(Theme.Name, Settings.bLowLighting, LightClass) && LightClass->IsChildOf(AActor::StaticClass()))
	{
		AActor* Lighting = World->SpawnActor<AActor>(LightClass, FTransform::Identity);
		if (Lighting)
		{
			Lighting->SetActorLabel(TEXT("Lighting"));
			Lighting->SetFolderPath(FName(LightingFolder));
			LightingSummary = LightClass->GetName();
		}
	}
	else
	{
		UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: no lighting blueprint for theme %s"), *Theme.Name);
	}

	// Components that skip the main pass but still write depth hide the surface they overlap; the game does not show them.
	int32 DepthOnlyHidden = 0;
	for (AActor* Actor : World->PersistentLevel->Actors)
	{
		if (!Actor)
		{
			continue;
		}
		TInlineComponentArray<UPrimitiveComponent*> Primitives(Actor);
		for (UPrimitiveComponent* Primitive : Primitives)
		{
			if (!Primitive->bRenderInMainPass && Primitive->bRenderInDepthPass)
			{
				Primitive->SetRenderInDepthPass(false);
				++DepthOnlyHidden;
			}
		}
	}

	int32 SurvivorStarts = 0;
	if (Settings.bPlaytest)
	{
		SurvivorStarts = SpawnPlaytestStart(World, TileActors, Settings.Seed);
	}

	const bool bBackdropOk = UEditorLevelUtils::AddLevelToWorld(World, ParadisePackage, ULevelStreamingAlwaysLoaded::StaticClass()) != nullptr;
	if (!bBackdropOk)
	{
		UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: adding %s failed"), ParadisePackage);
	}

	if (!UEditorLoadingAndSavingUtils::SaveMap(World, Settings.OutputPackage))
	{
		return Fail(OutError, FString::Printf(TEXT("Saving %s failed"), *Settings.OutputPackage));
	}

	UE_LOG(LogDbdMapGenerator, Log,
		TEXT("Map Generator: %s seed=%d theme=%s cells=%d placed=%d covered=%d unresolved=%d overMax=%d relaxed=%d/%d/%d unmappedFlip=%d unknownPath=%d elements=%d elementTypes=%d skippedSpawners=%d depthOnlyHidden=%d playtest=%d survivorStarts=%d lighting=%s backdrop=%s hash=%08x saved=%s"),
		*TileMapName, Settings.Seed, *Theme.Name, CellCount, Placements.Num(), CoveredCount, UnresolvedCount, OverMaxCount,
		RelaxedDropDensity, RelaxedDropPath, RelaxedTypeNumber, UnmappedFlipCount, UnknownPathCount, ElementStats.Spawned, ElementStats.TypeCount, ElementStats.SkippedSpawners, DepthOnlyHidden, Settings.bPlaytest ? 1 : 0, SurvivorStarts, *LightingSummary,
		bBackdropOk ? TEXT("ok") : TEXT("failed"), Hash, *Settings.OutputPackage);
	return true;
}
