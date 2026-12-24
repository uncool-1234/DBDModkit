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
#include "Engine/Engine.h"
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
	const TCHAR* RealmTileMapMarker = TEXT("/ProceduralLevelGeneration/TiledMaps/");
	const TCHAR* TileBlueprintRoot = TEXT("/Game/Blueprints/Tiles/");
	const TCHAR* BaseDataPath = TEXT("/Game/Data");
	const TCHAR* PluginTileFolder = TEXT("Blueprints/Tiles");
	const TCHAR* AmbianceManagerActorClassPath = TEXT("/Script/GraphicsExtensions.GMAmbianceManagerActor");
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

	// Enum values of the game (jmap enums EDensity, EPathType). A layer index k holds the value k+1 of its enum. Tile type values are read by name (ReadTileTypes).
	constexpr int32 TileTypeNone = 0;
	constexpr int32 DensityUnspecified = 0;
	constexpr int32 DensityEmpty = 4;
	constexpr int32 PathNone = 0;

	// Stream index of the tile selection in DBD's layout code. A stream of index i starts after i * 200 advances of the seed.
	constexpr int32 TileSelectionStream = 4;
	constexpr int32 DefaultEscapeDoorCount = 2;

	// Paper2D flip flags as the game indexes them: horizontal 4, vertical 2, diagonal 1.
	constexpr int32 FlagDiagonal = 1;
	constexpr int32 FlagVertical = 2;
	constexpr int32 FlagHorizontal = 4;
	constexpr int32 QuarterTurnFlags = FlagVertical | FlagDiagonal;

	// Relaxation stages of the candidate filter, tried after the exact rules find no candidate, in this order.
	enum class EStage : int32
	{
		DropDensity,  // Type, Number, Path
		DropPath,     // Type, Number, Density
		TypeNumber,   // Type, Number
	};

	struct FTileTypes
	{
		int32 Blocker = TileTypeNone;
		int32 Any = TileTypeNone;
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

	int32 FlagsFromPaperTile(const FPaperTileInfo Info)
	{
		return (Info.HasFlag(EPaperTileFlags::FlipHorizontal) ? FlagHorizontal : 0) | (Info.HasFlag(EPaperTileFlags::FlipVertical) ? FlagVertical : 0) | (Info.HasFlag(EPaperTileFlags::FlipDiagonal) ? FlagDiagonal : 0);
	}

	// Stream of the game's layout code: the seed advanced StreamIndex * 200 times (DBD's stream initialization).
	FRandomStream MakeProceduralStream(int32 Seed, int32 StreamIndex)
	{
		FRandomStream Stream(Seed);
		for (int32 Step = 0; Step < StreamIndex * 200; ++Step)
		{
			Stream.GetUnsignedInt();
		}
		return Stream;
	}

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

	// Asset data of every asset of the class with the given name in any mounted root (the game and its plugins each carry their own copy of a table), the base game's copy first, then by package path.
	TArray<FAssetData> FindAssetsByName(const UClass* Class, const TCHAR* AssetName)
	{
		FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		IAssetRegistry& AssetRegistry = AssetRegistryModule.Get();
		AssetRegistry.WaitForCompletion();

		FARFilter Filter;
		Filter.ClassPaths.Add(Class->GetClassPathName());
		TArray<FAssetData> Assets;
		AssetRegistry.GetAssets(Filter, Assets);
		Assets.RemoveAll([AssetName](const FAssetData& Data) { return Data.AssetName != FName(AssetName); });

		const FString BasePackage = FString(BaseDataPath) + TEXT("/") + AssetName;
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

	// Value of the theme table's MapPath column that selects a tilemap: its folder under TiledMaps/Completed, or the mount root of a plugin ("/Root/") for a tilemap directly in the plugin's own TiledMaps folder. Empty for any other path.
	FString GetThemeMapPath(const FString& PackageName)
	{
		const int32 CompletedPos = PackageName.Find(TileMapFolderMarker, ESearchCase::IgnoreCase);
		if (CompletedPos != INDEX_NONE)
		{
			FString Folder;
			PackageName.Mid(CompletedPos + FCString::Strlen(TileMapFolderMarker)).Split(TEXT("/"), &Folder, nullptr);
			return Folder;
		}
		const int32 MarkerPos = PackageName.Find(RealmTileMapMarker, ESearchCase::IgnoreCase);
		if (MarkerPos <= 1 || PackageName.Mid(MarkerPos + FCString::Strlen(RealmTileMapMarker)).Contains(TEXT("/")))
		{
			return FString();
		}
		return PackageName.Left(MarkerPos + 1);
	}

	// A TilePath that starts with "/" names a plugin mount root; otherwise it is a folder under the game's tile Blueprints.
	FString GetThemeTileFolder(const FString& TilePath)
	{
		if (!TilePath.StartsWith(TEXT("/")))
		{
			return TilePath;
		}
		return (TilePath.EndsWith(TEXT("/")) ? TilePath : TilePath + TEXT("/")) + PluginTileFolder;
	}

	bool FindTheme(const FString& MapPathKey, FThemeInfo& OutTheme, FString& OutError)
	{
		for (const FAssetData& TableAsset : FindAssetsByName(UDataTable::StaticClass(), ThemeTableName))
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
				if (!ReadStringField(RowStruct, Row.Value, TEXT("MapPath"), MapPath) || MapPath != MapPathKey)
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
					OutTheme.TileFolders.Add(GetThemeTileFolder(TilePath));
				}
				if (!TilePath.StartsWith(TEXT("/")) && !OutTheme.TileFolders.Contains(CommonTilePath))
				{
					OutTheme.TileFolders.Add(CommonTilePath);
				}
				UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: theme row %s of %s (MapPath '%s', TilePath '%s')"), *Row.Key.ToString(), *TableAsset.PackageName.ToString(), *MapPathKey, *TilePath);
				return true;
			}
		}
		OutError = FString::Printf(TEXT("No %s row with MapPath '%s'"), ThemeTableName, *MapPathKey);
		return false;
	}

	bool IsExcludedTileName(const FString& Name)
	{
		return Name.Contains(TEXT("Backup")) || Name.Contains(TEXT("backup")) || Name.Contains(TEXT("_OLD")) || Name.Contains(TEXT("_old"));
	}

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

	// Value of an enumerator by its short name, read through the Type property of the tile class; -1 when the enum has no such name.
	int32 ReadTileTypeValue(const UClass* TileClass, const TCHAR* ShortName)
	{
		const FProperty* Prop = TileClass->FindPropertyByName(FName(TEXT("Type")));
		const UEnum* Enum = nullptr;
		if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(Prop))
		{
			Enum = EnumProp->GetEnum();
		}
		else if (const FByteProperty* ByteProp = CastField<FByteProperty>(Prop))
		{
			Enum = ByteProp->Enum;
		}
		if (!Enum)
		{
			return -1;
		}
		for (int32 Index = 0; Index < Enum->NumEnums(); ++Index)
		{
			FString Name = Enum->GetNameStringByIndex(Index);
			int32 Separator = INDEX_NONE;
			if (Name.FindLastChar(TEXT(':'), Separator))
			{
				Name.MidInline(Separator + 1);
			}
			if (Name == ShortName)
			{
				return static_cast<int32>(Enum->GetValueByIndex(Index));
			}
		}
		return -1;
	}

	bool ReadTileTypes(FTileTypes& OutTypes)
	{
		const UClass* TileClass = LoadObject<UClass>(nullptr, TEXT("/Script/DeadByDaylight.Tile"));
		if (!TileClass)
		{
			return false;
		}
		OutTypes.Blocker = ReadTileTypeValue(TileClass, BlockerTypeName);
		OutTypes.Any = ReadTileTypeValue(TileClass, TEXT("Any"));
		return OutTypes.Blocker > TileTypeNone && OutTypes.Any > TileTypeNone;
	}

	// Name of the EscapeTile class that a tile class derives from: the native class or the Blueprint copy. Empty when it derives from neither.
	FString FindEscapeBase(const UClass* Class)
	{
		for (const UClass* Current = Class; Current; Current = Current->GetSuperClass())
		{
			const UClass* Super = Current->GetSuperClass();
			if (!Super)
			{
				break;
			}
			const FString SuperName = Super->GetFName().ToString();
			if (SuperName == TEXT("EscapeTile") || SuperName == TEXT("EscapeTile_C"))
			{
				return SuperName;
			}
		}
		return FString();
	}

	TArray<FTileEntry> BuildTileCatalogue(const TArray<FString>& TileFolders, int32& OutSkippedOutOfWorld, int32& OutEscapeTiles)
	{
		OutSkippedOutOfWorld = 0;
		OutEscapeTiles = 0;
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
			Filter.PackagePaths.Add(FName(*(Folder.StartsWith(TEXT("/")) ? Folder : FString(TileBlueprintRoot) + Folder)));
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
			bool bOutOfWorld = false;
			ReadBoolField(Class, Cdo, TEXT("IsOutOfWorldTile"), bOutOfWorld);
			if (bOutOfWorld)
			{
				++OutSkippedOutOfWorld;
				continue;
			}
			FTileEntry Entry;
			Entry.Class = Class;
			Entry.Name = Name;
			Entry.AssetPath = Asset.GetObjectPathString();
			int64 Value = 0;
			if (ReadIntField(Class, Cdo, TEXT("Type"), Value)) Entry.Type = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("Density"), Value)) Entry.RawDensity = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("Path"), Value)) Entry.Path = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("Number"), Value)) Entry.Number = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("MaximumCount"), Value)) Entry.MaximumCount = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("MinimumSpacing"), Value)) Entry.MinimumSpacing = static_cast<int32>(Value);
			ReadNumberField(Class, Cdo, TEXT("Weight"), Entry.Weight);
			ReadBoolField(Class, Cdo, TEXT("Replacement"), Entry.bReplacement);
			Entry.Density = (Entry.RawDensity == DensityUnspecified || Entry.RawDensity == DensityEmpty) ? 0 : Entry.RawDensity;
			const FString EscapeBase = FindEscapeBase(Class);
			Entry.bEscape = !EscapeBase.IsEmpty();
			if (Entry.bEscape)
			{
				++OutEscapeTiles;
				UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: escape tile %s derives from %s type=%d number=%d path=%d weight=%g"), *Name, *EscapeBase, Entry.Type, Entry.Number, Entry.Path, Entry.Weight);
			}
			FVector2D Dimension(1.0, 1.0);
			ReadVector2DField(Class, Cdo, TEXT("Dimension"), Dimension);
			Entry.Width = FMath::Max(1, FMath::RoundToInt(Dimension.X));
			Entry.Height = FMath::Max(1, FMath::RoundToInt(Dimension.Y));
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

	// Yaw of a placement from its flags: none 0, horizontal+diagonal 90, horizontal+vertical 180, vertical+diagonal 270. Other combinations give 0 and return false.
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

	// Integer value of the EscapeDoorCount modifier in /Game/Data/GameTypeModifierDefaults (IntTunable entry of the Modifiers map).
	// bOutAbsent is set when the map has no entry for the modifier; false with bOutAbsent unset means the value cannot be read.
	bool ReadEscapeDoorCount(int32& OutCount, bool& bOutAbsent)
	{
		bOutAbsent = false;
		UObject* Defaults = LoadObject<UObject>(nullptr, TEXT("/Game/Data/GameTypeModifierDefaults.GameTypeModifierDefaults"));
		const FMapProperty* MapProp = Defaults ? CastField<FMapProperty>(Defaults->GetClass()->FindPropertyByName(FName(TEXT("Modifiers")))) : nullptr;
		const FStructProperty* ValueProp = MapProp ? CastField<FStructProperty>(MapProp->ValueProp) : nullptr;
		if (!MapProp || !ValueProp)
		{
			return false;
		}
		const FEnumProperty* KeyEnumProp = CastField<FEnumProperty>(MapProp->KeyProp);
		const FByteProperty* KeyByteProp = CastField<FByteProperty>(MapProp->KeyProp);
		const UEnum* KeyEnum = nullptr;
		if (KeyEnumProp)
		{
			KeyEnum = KeyEnumProp->GetEnum();
		}
		else if (KeyByteProp)
		{
			KeyEnum = KeyByteProp->Enum;
		}
		const FNumericProperty* KeyNumeric = KeyEnumProp ? KeyEnumProp->GetUnderlyingProperty() : CastField<FNumericProperty>(MapProp->KeyProp);
		if (!KeyEnum || !KeyNumeric)
		{
			return false;
		}
		FScriptMapHelper Helper(MapProp, MapProp->ContainerPtrToValuePtr<void>(Defaults));
		for (int32 Index = 0; Index < Helper.GetMaxIndex(); ++Index)
		{
			if (!Helper.IsValidIndex(Index))
			{
				continue;
			}
			const int64 KeyValue = KeyNumeric->GetSignedIntPropertyValue(Helper.GetKeyPtr(Index));
			FString KeyName = KeyEnum->GetNameStringByValue(KeyValue);
			int32 Separator = INDEX_NONE;
			if (KeyName.FindLastChar(TEXT(':'), Separator))
			{
				KeyName.MidInline(Separator + 1);
			}
			if (KeyName != TEXT("EscapeDoorCount"))
			{
				continue;
			}
			const void* Value = Helper.GetValuePtr(Index);
			FString SetType;
			int64 IntValue = 0;
			if (!ReadEnumNameField(ValueProp->Struct, Value, TEXT("SetType"), SetType) || SetType != TEXT("IntTunable") || !ReadIntField(ValueProp->Struct, Value, TEXT("_intValue"), IntValue))
			{
				return false;
			}
			OutCount = static_cast<int32>(IntValue);
			return true;
		}
		bOutAbsent = true;
		return false;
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

	struct FLightSetup
	{
		UClass* Class = nullptr;
		UObject* Ambiance = nullptr;
	};

	// The theme's row of the light table: a light actor class and/or an ambiance data asset.
	bool FindLightSetup(const FString& ThemeName, bool bLowLighting, FLightSetup& OutSetup)
	{
		const TCHAR* DetailsField = bLowLighting ? TEXT("LightingDetailsLowMedium") : TEXT("LightingDetailsHighUltra");
		for (const FAssetData& TableAsset : FindAssetsByName(UDataTable::StaticClass(), LightTableName))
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
			auto LoadSoftReference = [&](const TCHAR* Name) -> UObject*
			{
				const FSoftObjectProperty* SoftProp = CastField<FSoftObjectProperty>(DetailsProp->Struct->FindPropertyByName(FName(Name)));
				if (!SoftProp)
				{
					return nullptr;
				}
				const FSoftObjectPath Path = static_cast<const FSoftObjectPtr*>(SoftProp->ContainerPtrToValuePtr<void>(Details))->ToSoftObjectPath();
				return Path.IsNull() ? nullptr : Path.TryLoad();
			};
			OutSetup.Class = Cast<UClass>(LoadSoftReference(TEXT("LightBlueprint")));
			OutSetup.Ambiance = LoadSoftReference(TEXT("LightAmbiance"));
			UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: light row %s of %s (%s): blueprint=%s ambiance=%s"), *ThemeName, *TableAsset.PackageName.ToString(), DetailsField,
				OutSetup.Class ? *OutSetup.Class->GetName() : TEXT("none"), OutSetup.Ambiance ? *OutSetup.Ambiance->GetName() : TEXT("none"));
			return OutSetup.Class || OutSetup.Ambiance;
		}
		return false;
	}

	// Applies an ambiance data asset the way the game's ambiance manager does at its core: the manager actor owns one component per kind (post process, sky light, fog, ...) and takes the data asset's component of the same class. The world subsystem that drives transitions does not exist in the editor world, so the values are copied once. Returns the number of components copied.
	int32 ApplyAmbiance(UWorld* World, UObject* Ambiance)
	{
		UClass* ActorClass = LoadObject<UClass>(nullptr, AmbianceManagerActorClassPath);
		if (!ActorClass)
		{
			UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: class %s is not loaded"), AmbianceManagerActorClassPath);
			return 0;
		}
		AActor* Manager = World->SpawnActor<AActor>(ActorClass, FTransform::Identity);
		if (!Manager)
		{
			return 0;
		}
		Manager->SetActorLabel(TEXT("Lighting"));
		Manager->SetFolderPath(FName(LightingFolder));

		int32 Copied = 0;
		for (TFieldIterator<FObjectProperty> SourceProp(Ambiance->GetClass()); SourceProp; ++SourceProp)
		{
			if (!SourceProp->PropertyClass->IsChildOf(UActorComponent::StaticClass()))
			{
				continue;
			}
			UObject* Source = SourceProp->GetObjectPropertyValue_InContainer(Ambiance);
			if (!Source)
			{
				continue;
			}
			UObject* Target = nullptr;
			FString TargetName;
			for (TFieldIterator<FObjectProperty> TargetProp(ActorClass); TargetProp; ++TargetProp)
			{
				if (TargetProp->PropertyClass == SourceProp->PropertyClass)
				{
					Target = TargetProp->GetObjectPropertyValue_InContainer(Manager);
					TargetName = TargetProp->GetName();
					break;
				}
			}
			if (!Target)
			{
				UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: ambiance component %s (%s) has no counterpart on %s"), *SourceProp->GetName(), *SourceProp->PropertyClass->GetName(), *ActorClass->GetName());
				continue;
			}
			UEngine::FCopyPropertiesForUnrelatedObjectsParams CopyParams;
			CopyParams.bDoDelta = false;
			UEngine::CopyPropertiesForUnrelatedObjects(Source, Target, CopyParams);
			if (USceneComponent* Scene = Cast<USceneComponent>(Target))
			{
				Scene->MarkRenderStateDirty();
			}
			UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: ambiance %s -> %s"), *SourceProp->GetName(), *TargetName);
			++Copied;
		}
		return Copied;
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
		for (const FAssetData& TableAsset : FindAssetsByName(UDataTable::StaticClass(), MapsTableName))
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
			int32 Yaw = 0;
			YawFromFlags(Placement.Flags, Yaw);
			Joined += FString::Printf(TEXT("%s %d %d %d\n"), *Catalogue[Placement.TileIndex].Class->GetName(), Placement.X, Placement.Y, Yaw);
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
	const FString MapPathKey = GetThemeMapPath(Settings.TileMap.GetLongPackageName());
	if (MapPathKey.IsEmpty())
	{
		return Fail(OutError, FString::Printf(TEXT("Tile map is neither under %s nor directly in a plugin's %s folder: %s"), TileMapFolderMarker, RealmTileMapMarker, *Settings.TileMap.ToString()));
	}
	if (!FPackageName::IsValidLongPackageName(Settings.OutputPackage))
	{
		return Fail(OutError, FString::Printf(TEXT("Invalid output package: '%s'"), *Settings.OutputPackage));
	}

	FThemeInfo Theme;
	if (!FindTheme(MapPathKey, Theme, OutError))
	{
		return Fail(OutError, OutError);
	}

	int32 SkippedOutOfWorld = 0;
	int32 EscapeTileClasses = 0;
	TArray<FTileEntry> Catalogue = BuildTileCatalogue(Theme.TileFolders, SkippedOutOfWorld, EscapeTileClasses);
	Catalogue.Sort([](const FTileEntry& A, const FTileEntry& B) { return FCString::Strcmp(*A.AssetPath, *B.AssetPath) < 0; });
	FTileTypes Types;
	if (!ReadTileTypes(Types))
	{
		return Fail(OutError, TEXT("Tile types Blocker and Any are not in the Type enum of the tile class"));
	}
	UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: theme %s, %d tile classes in %s, %d escape tiles, %d out-of-world tile classes left out, tileTypes blocker=%d any=%d"),
		*Theme.Name, Catalogue.Num(), *FString::Join(Theme.TileFolders, TEXT(", ")), EscapeTileClasses, SkippedOutOfWorld, Types.Blocker, Types.Any);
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
	for (int32 Y = 0; Y < MapHeight; ++Y)
	{
		for (int32 X = 0; X < MapWidth; ++X)
		{
			FCellData& Cell = Cells[Y * MapWidth + X];
			int32 Index = 0;
			FPaperTileInfo BaseInfo;
			if (!GetLayerIndex(BaseLayer, X, Y, Index, &BaseInfo))
			{
				continue;
			}
			Cell.bValid = true;
			Cell.Type = Index + 1;
			Cell.Flags = FlagsFromPaperTile(BaseInfo);
			++CellCount;
			if (GetLayerIndex(NumbersLayer, X, Y, Index))
			{
				Cell.Number = Index + 1;
			}
			if (GetLayerIndex(TypesLayer, X, Y, Index))
			{
				const int32 Density = Index + 1;
				Cell.RawDensity = Density;
				Cell.Density = (Density == DensityUnspecified || Density == DensityEmpty) ? 0 : Density;
			}
			FPaperTileInfo PathInfo;
			if (GetLayerIndex(PathsLayer, X, Y, Index, &PathInfo))
			{
				Cell.Path = Index + 1;
				Cell.Flags = FlagsFromPaperTile(PathInfo);
			}
		}
	}

	// Tile phase: one stream for the regular picks and the escape replacements, in cell order.
	FRandomStream TileStream = MakeProceduralStream(Settings.Seed, TileSelectionStream);
	TArray<uint8> Covered;
	Covered.SetNumZeroed(MapWidth * MapHeight);
	TArray<FPlacement> Placements;
	int32 CoveredCount = 0;
	int32 UnresolvedCount = 0;
	int32 ExactCount = 0;
	int32 RelaxedDropDensity = 0, RelaxedDropPath = 0, RelaxedTypeNumber = 0;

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

			const FResolution Resolution = ResolveCell(Catalogue, Cells, Covered, MapWidth, MapHeight, X, Y, Types);
			if (Resolution.Candidates.IsEmpty())
			{
				++UnresolvedCount;
				UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: unresolved cell %d,%d type=%d number=%d density=%d path=%d"), X, Y, Cell.Type, Cell.Number, Cell.RawDensity, Cell.Path);
				continue;
			}
			if (Resolution.bExact)
			{
				++ExactCount;
			}
			else
			{
				switch (Resolution.Stage)
				{
				case EStage::DropDensity: ++RelaxedDropDensity; break;
				case EStage::DropPath: ++RelaxedDropPath; break;
				case EStage::TypeNumber: ++RelaxedTypeNumber; break;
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
			CoveredCount += Placement.BlockWidth * Placement.BlockHeight;
			Placements.Add(Placement);
			UE_LOG(LogDbdMapGenerator, Verbose, TEXT("Map Generator: place %s at %d,%d size %dx%d flags %d"), *Catalogue[Placement.TileIndex].Name, X, Y, Placement.BlockWidth, Placement.BlockHeight, Placement.Flags);
		}
	}

	// Escape doors: replacements of regular placements, then the remaining doors on Blocker cells with their own stream.
	int32 EscapeDoorCount = DefaultEscapeDoorCount;
	bool bEscapeDoorsAssumed = true;
	{
		int32 ReadCount = 0;
		bool bAbsent = false;
		if (ReadEscapeDoorCount(ReadCount, bAbsent))
		{
			EscapeDoorCount = ReadCount;
			bEscapeDoorsAssumed = false;
		}
		else if (bAbsent)
		{
			EscapeDoorCount = 0;
			bEscapeDoorsAssumed = false;
		}
	}
	UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: escapeDoors=%d assumed=%d"), EscapeDoorCount, bEscapeDoorsAssumed ? 1 : 0);

	auto CountEscapes = [&Catalogue](const TArray<FPlacement>& List)
	{
		int32 Count = 0;
		for (const FPlacement& Placement : List)
		{
			Count += Catalogue[Placement.TileIndex].bEscape ? 1 : 0;
		}
		return Count;
	};
	ReplaceForEscapes(Catalogue, Cells, MapWidth, MapHeight, FMath::Max(0, EscapeDoorCount - CountEscapes(Placements)), Types, Placements, TileStream);

	const TArray<FPlacement> ExistingEscapes = Placements.FilterByPredicate([&Catalogue](const FPlacement& Placement) { return Catalogue[Placement.TileIndex].bEscape; });
	FRandomStream EscapeStream = MakeProceduralStream(Settings.Seed, TileSelectionStream);
	const TArray<FPlacement> Doors = PlaceEscapeDoors(Catalogue, Cells, MapWidth, MapHeight, ExistingEscapes, FMath::Max(0, EscapeDoorCount - ExistingEscapes.Num()), Types, EscapeStream);
	for (const FPlacement& Door : Doors)
	{
		const int32 Index = Placements.IndexOfByPredicate([&Door](const FPlacement& Placement) { return Placement.X == Door.X && Placement.Y == Door.Y && Placement.BlockWidth == 1 && Placement.BlockHeight == 1; });
		if (Index != INDEX_NONE)
		{
			Placements[Index] = Door;
		}
	}
	const int32 EscapeCount = CountEscapes(Placements);

	const uint32 Hash = HashPlacements(Catalogue, Placements);

	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(false);
	if (!World)
	{
		return Fail(OutError, TEXT("Creating the new map failed"));
	}

	int32 UnmappedFlipCount = 0;
	TArray<AActor*> TileActors;
	for (const FPlacement& Placement : Placements)
	{
		const FTileEntry& Tile = Catalogue[Placement.TileIndex];
		int32 Yaw = 0;
		if (!YawFromFlags(Placement.Flags, Yaw))
		{
			++UnmappedFlipCount;
		}
		const float CenterX = (Placement.X + Placement.BlockWidth * 0.5f - MapWidth * 0.5f) * CellWorldSize;
		const float CenterY = (Placement.Y + Placement.BlockHeight * 0.5f - MapHeight * 0.5f) * CellWorldSize;
		const FTransform Transform(FRotator(0.f, static_cast<float>(Yaw), 0.f), FVector(CenterX, CenterY, 0.f));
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

	FRandomStream Stream(Settings.Seed);

	FElementStats ElementStats;
	if (Settings.bPopulateElements)
	{
		ElementStats = PopulateElements(World, TileActors, TileMapName, Stream);
	}

	TArray<FString> LightingParts;
	FLightSetup Light;
	if (FindLightSetup(Theme.Name, Settings.bLowLighting, Light))
	{
		if (Light.Class && Light.Class->IsChildOf(AActor::StaticClass()))
		{
			if (AActor* Lighting = World->SpawnActor<AActor>(Light.Class, FTransform::Identity))
			{
				Lighting->SetActorLabel(TEXT("Lighting"));
				Lighting->SetFolderPath(FName(LightingFolder));
				LightingParts.Add(Light.Class->GetName());
			}
		}
		if (Light.Ambiance && ApplyAmbiance(World, Light.Ambiance) > 0)
		{
			LightingParts.Add(Light.Ambiance->GetName());
		}
	}
	if (LightingParts.IsEmpty())
	{
		UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: no lighting for theme %s"), *Theme.Name);
	}
	const FString LightingSummary = LightingParts.IsEmpty() ? FString(TEXT("none")) : FString::Join(LightingParts, TEXT("+"));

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
		TEXT("Map Generator: %s seed=%d theme=%s cells=%d placed=%d covered=%d unresolved=%d exact=%d relaxed=%d/%d/%d escapes=%d unmappedFlip=%d elements=%d elementTypes=%d skippedSpawners=%d depthOnlyHidden=%d playtest=%d survivorStarts=%d lighting=%s backdrop=%s hash=%08x saved=%s"),
		*TileMapName, Settings.Seed, *Theme.Name, CellCount, Placements.Num(), CoveredCount, UnresolvedCount, ExactCount,
		RelaxedDropDensity, RelaxedDropPath, RelaxedTypeNumber, EscapeCount, UnmappedFlipCount, ElementStats.Spawned, ElementStats.TypeCount, ElementStats.SkippedSpawners, DepthOnlyHidden, Settings.bPlaytest ? 1 : 0, SurvivorStarts, *LightingSummary,
		bBackdropOk ? TEXT("ok") : TEXT("failed"), Hash, *Settings.OutputPackage);

	return true;
}
