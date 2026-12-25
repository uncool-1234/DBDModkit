#include "MapGenerator.h"
#include "GameDataReflection.h"
#include "ProceduralClassReader.h"
#include "ProceduralElementLayout.h"
#include "ProceduralTileLayout.h"
#include "CoreMinimal.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "CoreGlobals.h"
#include "Editor.h"
#include "EditorLevelUtils.h"
#include "Engine/Blueprint.h"
#include "Components/ChildActorComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Curves/CurveFloat.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/DataTable.h"
#include "Engine/Engine.h"
#include "Engine/LevelStreamingAlwaysLoaded.h"
#include "Engine/World.h"
#include "FileHelpers.h"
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

using namespace ProceduralLayout;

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
	const TCHAR* EventTableName = TEXT("LevelGen_EventSubstitutionsDB");
	const TCHAR* LightTableName = TEXT("LevelGen_LightDataDB");
	const TCHAR* CommonTilePath = TEXT("00-Common");
	const TCHAR* ParadisePackage = TEXT("/Game/Maps/Paradise");
	const TCHAR* TilesFolder = TEXT("Tiles");
	const TCHAR* ElementsFolder = TEXT("Elements");
	const TCHAR* MapsTableName = TEXT("ProceduralMaps");
	const TCHAR* GenerationDataPackage = TEXT("/Game/ProceduralLevelGeneration/ProceduralGenerationData");
	const TCHAR* LevelGeneratorClassPath = TEXT("/Game/ProceduralLevelGeneration/LevelGenerator.LevelGenerator_C");
	const TCHAR* ExitElementFolder = TEXT("/Interactable/Escape/");
	const TCHAR* GeneratorClassPath = TEXT("/Game/Blueprints/GameplayElements/Interactable/Generator/GeneratorStandard.GeneratorStandard_C");
	const TCHAR* GeneratorNoPoleClassPath = TEXT("/Game/Blueprints/GameplayElements/Interactable/Generator/GeneratorNoPole.GeneratorNoPole_C");

	// Counts used when GameTypeModifierDefaults has no usable value. A negative generator count there means that the match rules decide.
	constexpr int32 DefaultHatchCount = 1;
	constexpr int32 DefaultEscapeDoorCount = 2;
	const TCHAR* LightingFolder = TEXT("Lighting");
	const TCHAR* BaseLayerName = TEXT("Base");
	const TCHAR* NumbersLayerName = TEXT("Numbers");
	const TCHAR* TypesLayerName = TEXT("Types");
	const TCHAR* PathsLayerName = TEXT("Paths");
	const TCHAR* TagsLayerName = TEXT("Tags");
	// Optional layer that forces the yaw of quadrant pieces; found by position.
	constexpr int32 QuadrantRotationLayer = 5;
	const TCHAR* BlockerTypeName = TEXT("Blocker");

	int32 FlagsFromPaperTile(const FPaperTileInfo Info)
	{
		return (Info.HasFlag(EPaperTileFlags::FlipHorizontal) ? FlagHorizontal : 0) | (Info.HasFlag(EPaperTileFlags::FlipVertical) ? FlagVertical : 0) | (Info.HasFlag(EPaperTileFlags::FlipDiagonal) ? FlagDiagonal : 0);
	}

	bool Fail(FString& OutError, const FString& Message)
	{
		OutError = Message;
		UE_LOG(LogDbdMapGenerator, Error, TEXT("Map Generator: %s"), *Message);
		return false;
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
		TArray<FElementSubstitution> Substitutions;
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

	// Classes the theme puts in the place of the game's common ones, the hooks for example.
	void ReadSubstitutions(const UStruct* RowStruct, const void* Row, TArray<FElementSubstitution>& OutSubstitutions)
	{
		OutSubstitutions.Reset();
		ForEachStructElement(RowStruct, Row, TEXT("SubstitutionElements"), [&OutSubstitutions](const UStruct* Struct, const void* Element)
		{
			int64 Type = 0;
			if (!ReadIntField(Struct, Element, TEXT("_type"), Type) || Type < 0 || Type >= static_cast<int64>(EElement::Count))
			{
				return;
			}
			ForEachStructElement(Struct, Element, TEXT("_replacements"), [&OutSubstitutions, Type](const UStruct* ReplacementStruct, const void* Replacement)
			{
				FSoftObjectPath From, To;
				ReadSoftPathField(ReplacementStruct, Replacement, TEXT("_elementToReplace"), From);
				if (ReadSoftPathField(ReplacementStruct, Replacement, TEXT("_elementToReplaceWith"), To) && !To.IsNull())
				{
					OutSubstitutions.Add({ static_cast<EElement>(Type), From.IsNull() ? FString() : From.ToString(), To.ToString() });
				}
			});
		});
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
				if (!OutTheme.TileFolders.Contains(CommonTilePath))
				{
					OutTheme.TileFolders.Add(CommonTilePath);
				}
				ReadSubstitutions(RowStruct, Row.Value, OutTheme.Substitutions);
				UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: theme row %s of %s (MapPath '%s', TilePath '%s')"), *Row.Key.ToString(), *TableAsset.PackageName.ToString(), *MapPathKey, *TilePath);
				return true;
			}
		}
		OutError = FString::Printf(TEXT("No %s row with MapPath '%s'"), ThemeTableName, *MapPathKey);
		return false;
	}

	// Name endings of the tiles that belong to an event or a game mode. The game leaves them out unless that event or mode runs; the tilemaps made for one end the same way.
	TArray<FString> ReadEventTileSuffixes(const FString& TileMapName)
	{
		TArray<FString> Suffixes;
		for (const FAssetData& TableAsset : FindAssetsByName(UDataTable::StaticClass(), EventTableName))
		{
			const UDataTable* Table = Cast<UDataTable>(TableAsset.GetAsset());
			if (!Table || !Table->GetRowStruct())
			{
				continue;
			}
			for (const TPair<FName, uint8*>& Row : Table->GetRowMap())
			{
				FString Suffix;
				if (ReadStringField(Table->GetRowStruct(), Row.Value, TEXT("_eventTileSuffix"), Suffix) && !Suffix.IsEmpty() && !TileMapName.EndsWith(Suffix))
				{
					Suffixes.AddUnique(Suffix);
				}
			}
		}
		return Suffixes;
	}

	// Tile Blueprints by name, so that the prop Blueprints in the tile folders are not loaded.
	bool IsTileName(const FString& Name, const TArray<FString>& EventSuffixes)
	{
		return (Name.Contains(TEXT("_TL_")) || Name.Contains(TEXT("Tile"))) && !EventSuffixes.ContainsByPredicate([&Name](const FString& Suffix) { return Name.EndsWith(Suffix); });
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
		OutTypes.Building = ReadTileTypeValue(TileClass, TEXT("Building"));
		OutTypes.Signature = ReadTileTypeValue(TileClass, TEXT("Signature"));
		return OutTypes.Blocker > TileTypeNone && OutTypes.Any > TileTypeNone && OutTypes.Building > TileTypeNone && OutTypes.Signature > TileTypeNone;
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

	// The tile lists EscapeDoor (value 0) among its AvailableEscapeTypes.
	bool HasEscapeDoor(const UClass* Class, const void* Cdo)
	{
		const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Class->FindPropertyByName(TEXT("AvailableEscapeTypes")));
		if (!ArrayProperty)
		{
			return false;
		}
		const FEnumProperty* EnumProperty = CastField<FEnumProperty>(ArrayProperty->Inner);
		const FNumericProperty* ItemProperty = EnumProperty ? EnumProperty->GetUnderlyingProperty() : CastField<FNumericProperty>(ArrayProperty->Inner);
		if (!ItemProperty)
		{
			return false;
		}
		FScriptArrayHelper Helper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(Cdo));
		for (int32 Index = 0; Index < Helper.Num(); ++Index)
		{
			if (ItemProperty->GetSignedIntPropertyValue(Helper.GetRawPtr(Index)) == 0)
			{
				return true;
			}
		}
		return false;
	}

	TArray<FTileEntry> BuildTileCatalogue(const TArray<FString>& TileFolders, const FString& TileMapName, int32& OutSkippedOutOfWorld, int32& OutEscapeTiles)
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

		const TArray<FString> EventSuffixes = ReadEventTileSuffixes(TileMapName);
		UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: event tile suffixes left out: %s"), *FString::Join(EventSuffixes, TEXT(", ")));
		for (const FAssetData& Asset : Assets)
		{
			FString Name = Asset.AssetName.ToString();
			Name.RemoveFromEnd(TEXT("_C"));
			if (!IsTileName(Name, EventSuffixes))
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
			Entry.PackagePath = Asset.PackageName.ToString();
			int64 Value = 0;
			if (ReadIntField(Class, Cdo, TEXT("Type"), Value)) Entry.Type = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("Density"), Value)) Entry.RawDensity = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("Path"), Value)) Entry.Path = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("Number"), Value)) Entry.Number = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("MaximumCount"), Value)) Entry.MaximumCount = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("MinimumSpacing"), Value)) Entry.MinimumSpacing = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("MaximumSpacing"), Value)) Entry.MaximumSpacing = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("SpawnPriorityTier"), Value)) Entry.PriorityTier = static_cast<int32>(Value);
			if (ReadIntField(Class, Cdo, TEXT("BasementType"), Value)) Entry.BasementType = static_cast<int32>(Value);
			ReadBoolField(Class, Cdo, TEXT("TypeSpacing"), Entry.bTypeSpacing);
			ReadBoolField(Class, Cdo, TEXT("DiagonalSpacing"), Entry.bDiagonalSpacing);
			ReadBoolField(Class, Cdo, TEXT("PlaceHolder"), Entry.bPlaceHolder);
			Entry.bExitDoor = HasEscapeDoor(Class, Cdo);
			ReadNumberField(Class, Cdo, TEXT("Weight"), Entry.Weight);
			ReadBoolField(Class, Cdo, TEXT("Replacement"), Entry.bReplacement);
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

	// Integer value of a modifier in /Game/Data/GameTypeModifierDefaults (IntTunable entry of the Modifiers map).
	// bOutAbsent is set when the map has no entry for the modifier; false with bOutAbsent unset means the value cannot be read.
	bool ReadIntModifier(const TCHAR* ModifierName, int32& OutCount, bool& bOutAbsent)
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
			if (KeyName != ModifierName)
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

	// Value of a modifier; Default when it is absent, unreadable or below Minimum.
	int32 ReadCountModifier(const TCHAR* ModifierName, int32 Default, int32 Minimum)
	{
		int32 Value = 0;
		bool bAbsent = false;
		const bool bRead = ReadIntModifier(ModifierName, Value, bAbsent);
		const int32 Result = bRead && Value >= Minimum ? Value : Default;
		UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: %s=%d default=%d"), ModifierName, Result, bRead && Value >= Minimum ? 0 : 1);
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

	TArray<FPopulationRange> ReadPopulationRanges(const UObject* Data, const TCHAR* Field)
	{
		TArray<FPopulationRange> Ranges;
		ForEachStructElement(Data->GetClass(), Data, Field, [&Ranges](const UStruct* Struct, const void* Element)
		{
			FString SpawnPointType;
			if (ReadEnumNameField(Struct, Element, TEXT("TileSpawnPointType"), SpawnPointType) && SpawnPointType != TEXT("Unspecified"))
			{
				return;
			}
			FPopulationRange Range;
			int64 Value = 0;
			if (!ReadIntField(Struct, Element, TEXT("Type"), Value) || Value < 0 || Value >= static_cast<int64>(EElement::Count))
			{
				return;
			}
			Range.Type = static_cast<EElement>(Value);
			FSoftObjectPath Blueprint;
			if (ReadSoftPathField(Struct, Element, TEXT("GameplayElementBlueprint"), Blueprint) && !Blueprint.IsNull())
			{
				Range.DefaultClass = Blueprint.ToString();
			}
			if (ReadIntField(Struct, Element, TEXT("MinPopulation"), Value)) Range.Min = static_cast<int32>(Value);
			if (ReadIntField(Struct, Element, TEXT("MaxPopulation"), Value)) Range.Max = static_cast<int32>(Value);
			double Distance = 0.0;
			ReadNumberField(Struct, Element, TEXT("MinDistance"), Distance);
			Range.MinDistance = static_cast<float>(Distance);
			Ranges.Add(MoveTemp(Range));
		});
		return Ranges;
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

	// Quadrant shapes and piece pools of ProceduralGenerationData.
	void ReadQuadrantData(const UObject* Data, FElementLayoutInput& Input)
	{
		auto ReadEnumValue = [](const UStruct* Struct, const void* Element, const TCHAR* Field)
		{
			int64 Value = 0;
			ReadIntField(Struct, Element, Field, Value);
			return static_cast<uint8>(Value);
		};
		ForEachStructElement(Data->GetClass(), Data, TEXT("QuadrantSpawnTypeProperties"), [&](const UStruct* Struct, const void* Element)
		{
			FQuadrantShapeRule& Rule = Input.QuadrantShapes.AddDefaulted_GetRef();
			Rule.Shape = static_cast<EQuadrantShape>(ReadEnumValue(Struct, Element, TEXT("QuadrantSpawnType")));
			ForEachStructElement(Struct, Element, TEXT("SectionLenghts"), [&](const UStruct* SectionStruct, const void* Section)
			{
				int64 Length = 0;
				ReadIntField(SectionStruct, Section, TEXT("Length"), Length);
				Rule.SideLengths.Add(TPair<EDirection, int32>(static_cast<EDirection>(ReadEnumValue(SectionStruct, Section, TEXT("Direction"))), static_cast<int32>(Length)));
			});
		});
		ForEachStructElement(Data->GetClass(), Data, TEXT("QuadrantSpawnCategories"), [&](const UStruct* Struct, const void* Element)
		{
			FQuadrantCategory& Category = Input.QuadrantCategories.AddDefaulted_GetRef();
			ReadStringField(Struct, static_cast<const uint8*>(Element), TEXT("QuadrantSpawnTag"), Category.Tag);
			ForEachStructElement(Struct, Element, TEXT("Items"), [&](const UStruct* ItemStruct, const void* Item)
			{
				TArray<FWeightedClass> Pool;
				ForEachStructElement(ItemStruct, Item, TEXT("Elements"), [&](const UStruct* PieceStruct, const void* Piece)
				{
					FSoftObjectPath Path;
					double Weight = 1.0;
					ReadSoftPathField(PieceStruct, Piece, TEXT("Element"), Path);
					ReadNumberField(PieceStruct, Piece, TEXT("Weight"), Weight);
					Pool.Add({ Path.IsNull() ? FString() : Path.ToString(), static_cast<float>(Weight) });
				});
				Category.Pools.Add(TPair<EQuadrantShape, TArray<FWeightedClass>>(static_cast<EQuadrantShape>(ReadEnumValue(ItemStruct, Item, TEXT("Type"))), MoveTemp(Pool)));
			});
		});
	}

	// Populations, distances and counts of the element layout. Missing data leaves the defaults and is logged.
	void ReadElementData(const FString& TileMapName, FElementLayoutInput& Input)
	{
		TArray<FAssetData> DataAssets;
		FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		AssetRegistryModule.Get().GetAssetsByPackageName(FName(GenerationDataPackage), DataAssets);
		const UObject* Data = DataAssets.Num() > 0 ? DataAssets[0].GetAsset() : nullptr;
		if (Data)
		{
			double Width = 0.0, Height = 0.0;
			ReadNumberField(Data->GetClass(), Data, TEXT("ProceduralTileWidth"), Width);
			ReadNumberField(Data->GetClass(), Data, TEXT("ProceduralTileHeight"), Height);
			if (Width != CellWorldSize || Height != CellWorldSize)
			{
				UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: the game's tile size is %g x %g, the generator uses %g"), Width, Height, CellWorldSize);
			}
			ReadQuadrantData(Data, Input);
			Input.Populations = ReadPopulationRanges(Data, TEXT("ElementsPopulation"));
			Input.Managed = ReadPopulationRanges(Data, TEXT("ManagedElementsPopulation"));
			const FObjectPropertyBase* CurveProperty = CastField<FObjectPropertyBase>(Data->GetClass()->FindPropertyByName(TEXT("SurvivorItemPopulationProbability")));
			if (const UCurveFloat* Curve = CurveProperty ? Cast<UCurveFloat>(CurveProperty->GetObjectPropertyValue_InContainer(Data)) : nullptr)
			{
				Input.ChestCurve = [Curve](float Fraction) { return Curve->GetFloatValue(Fraction); };
			}
			else
			{
				UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: %s has no chest curve, no chests are placed"), GenerationDataPackage);
			}
		}
		else
		{
			UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: %s not found: no quadrant pieces, totems, hooks, pallets or chests"), GenerationDataPackage);
		}

		TMap<FString, double> MapRow;
		ReadMapRow(TileMapName, MapRow);
		auto OverrideRange = [&MapRow](FPopulationRange& Range, const TCHAR* MinField, const TCHAR* MaxField, const TCHAR* DistanceField)
		{
			const double* Min = MapRow.Find(MinField);
			const double* Max = MapRow.Find(MaxField);
			const double* Distance = DistanceField ? MapRow.Find(DistanceField) : nullptr;
			if (Min && *Min >= 0.0) Range.Min = static_cast<int32>(*Min);
			if (Max && *Max >= 0.0) Range.Max = static_cast<int32>(*Max);
			if (Distance && *Distance >= 0.0) Range.MinDistance = static_cast<float>(*Distance);
		};
		for (FPopulationRange& Range : Input.Managed)
		{
			if (Range.Type == EElement::MeatLocker_Small)
			{
				OverrideRange(Range, TEXT("HookMinCount"), TEXT("HookMaxCount"), TEXT("HookMinDistance"));
			}
			else if (Range.Type == EElement::Bookshelves)
			{
				OverrideRange(Range, TEXT("BookShelvesMinCount"), TEXT("BookShelvesMaxCount"), TEXT("BookShelvesMinDistance"));
			}
		}
		for (FPopulationRange& Range : Input.Populations)
		{
			if (Range.Type == EElement::LivingWorldObjects)
			{
				OverrideRange(Range, TEXT("LivingWorldObjectsMinCount"), TEXT("LivingWorldObjectsMaxCount"), nullptr);
			}
		}

		if (const UClass* Builder = LoadObject<UClass>(nullptr, LevelGeneratorClassPath))
		{
			auto ReadSetting = [Builder](const TCHAR* Field, float& Out)
			{
				double Value = 0.0;
				if (ReadNumberField(Builder, Builder->GetDefaultObject(), Field, Value))
				{
					Out = static_cast<float>(Value);
				}
			};
			ReadSetting(TEXT("MinProximityBetweenGenerators"), Input.Settings.GeneratorProximity);
			ReadSetting(TEXT("MinProximityBetweenChests"), Input.Settings.ChestProximity);
			ReadSetting(TEXT("MinProximityBetweenTotems"), Input.Settings.TotemProximity);
			ReadSetting(TEXT("MinProximityBetweenHatches"), Input.Settings.HatchProximity);
			ReadSetting(TEXT("SmallMeatLockerMinProximityFromKillerLair"), Input.Settings.HookProximityToBasement);
			ReadSetting(TEXT("FactorToAdjustToWhenOutOfProximity"), Input.Settings.OutOfProximityFactor);
			ReadSetting(TEXT("HeightAmplifier"), Input.Settings.HeightAmplifier);
			ReadSetting(TEXT("HeightAmplifierActivationHeight"), Input.Settings.HeightAmplifierActivationHeight);
			ReadSetting(TEXT("QuadTileWeightRateOfDecay"), Input.QuadrantWeightDecay);
			float ExtraGenerators = static_cast<float>(Input.ExtraGeneratorCount);
			ReadSetting(TEXT("ExtraGeneratorCount"), ExtraGenerators);
			Input.ExtraGeneratorCount = static_cast<int32>(ExtraGenerators);
		}
		else
		{
			UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: %s not found, using the native defaults of the level builder"), LevelGeneratorClassPath);
		}
		Input.GeneratorCount = ReadCountModifier(TEXT("GeneratorCount"), 0, 0);
		Input.MaxSurvivors = ReadCountModifier(TEXT("MaxSurvivorsToStartMatch"), Input.MaxSurvivors, 0);
		Input.MaxKillers = ReadCountModifier(TEXT("MaxKillersToStartMatch"), Input.MaxKillers, 0);
		Input.HatchCount = ReadCountModifier(TEXT("EscapeHatchCount"), DefaultHatchCount, 0);
		Input.ChestCountModifier = ReadCountModifier(TEXT("InGameChestCountModifier"), 0, MIN_int32);
		Input.GeneratorClass = GeneratorClassPath;
		Input.GeneratorNoPoleClass = GeneratorNoPoleClassPath;
	}

	// Exit gate elements live under Interactable/Escape and have "Escape" in their name; hatches and blockers share the folder.
	bool IsExitGateElement(const FString& ClassPath)
	{
		const FString Name = FPackageName::ObjectPathToObjectName(ClassPath);
		return ClassPath.Contains(ExitElementFolder) && Name.Contains(TEXT("Escape")) && !Name.Contains(TEXT("Blocker"));
	}

	struct FElementStats
	{
		int32 Spawned = 0;
		int32 Failed = 0;
		int32 ExitGates = 0;
		int32 MovedComponents = 0;
		int32 MissingClasses = 0;
	};

	// Compares the components of the spawned tiles with the templates the layout was computed from. Returns the number that is absent or elsewhere.
	int32 CountMovedComponents(const TArray<AActor*>& TileActors, const FElementLayoutInput& Input, FProceduralClassReader& Reader)
	{
		int32 Moved = 0, Compared = 0;
		for (int32 Index = 0; Index < TileActors.Num(); ++Index)
		{
			const FClassTemplate* Template = Reader.Find(Input.Tiles[Index].ClassPath);
			if (!Template)
			{
				continue;
			}
			TInlineComponentArray<USceneComponent*> Components(TileActors[Index]);
			for (const FTemplateComponent& Expected : Template->Components)
			{
				USceneComponent* const* Component = Components.FindByPredicate([&Expected](const USceneComponent* Candidate) { return Candidate->GetName() == Expected.Variable; });
				const FTransform Transform = Expected.Transform * TileActors[Index]->GetActorTransform();
				++Compared;
				if (!Component || !(*Component)->GetComponentLocation().Equals(Transform.GetLocation(), 1.0) || !(*Component)->GetComponentQuat().Equals(Transform.GetRotation(), 0.01))
				{
					++Moved;
					UE_LOG(LogDbdMapGenerator, Verbose, TEXT("Map Generator: component %s of %s %s"), *Expected.Variable, *TileActors[Index]->GetActorLabel(), Component ? TEXT("is not where its template puts it") : TEXT("is absent"));
				}
			}
		}
		UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: template check components=%d moved=%d"), Compared, Moved);
		return Moved;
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

	// Lays out and spawns everything but the tiles.
	FElementStats PopulateElements(UWorld* World, const TArray<AActor*>& TileActors, const FElementLayoutInput& Input)
	{
		FElementStats Stats;
		FProceduralClassReader Reader;
		if (!Reader.IsReady())
		{
			UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: a spawner class of the game is not loaded, no elements spawned"));
			return Stats;
		}
		const FElementLayout Layout = BuildElementLayout(Input, Reader);
		for (const FPassCount& Pass : Layout.Passes)
		{
			UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: element %s target=%d spawners=%d spawned=%d short=%d"), *Pass.Name, Pass.Target, Pass.Candidates, Pass.Placed, FMath::Max(0, Pass.Target - Pass.Placed));
		}

		TMap<FString, int32> Numbers;
		for (const FActorPlacement& Placement : Layout.Actors)
		{
			const FString Category = IsExitGateElement(Placement.ClassPath) ? FString(TEXT("ExitGate")) : Placement.Category;
			int32& Number = Numbers.FindOrAdd(Category);
			FActorSpawnParameters SpawnParameters;
			SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
			AActor* Actor = World->SpawnActor<AActor>(Reader.FindClass(Placement.ClassPath), Placement.Transform, SpawnParameters);
			if (!Actor)
			{
				UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: spawning element %s (%s) failed"), *Placement.Name, *Placement.ClassPath);
				++Stats.Failed;
				continue;
			}
			UE_LOG(LogDbdMapGenerator, Verbose, TEXT("Map Generator: element %s_%d is %s"), *Category, Number, *Placement.Name);
			Actor->SetActorLabel(FString::Printf(TEXT("%s_%d"), *Category, Number++));
			Actor->SetFolderPath(FName(FString(ElementsFolder) / Category));
			++Stats.Spawned;
		}
		const int32* ExitGates = Numbers.Find(TEXT("ExitGate"));
		Stats.ExitGates = ExitGates ? *ExitGates : 0;

		Stats.MovedComponents = CountMovedComponents(TileActors, Input, Reader);
		for (const TPair<int32, FString>& Removed : Layout.RemovedChildActors)
		{
			TInlineComponentArray<UChildActorComponent*> Children(TileActors[Removed.Key]);
			for (UChildActorComponent* Child : Children)
			{
				if (Child->GetName() == Removed.Value)
				{
					Child->SetChildActorClass(nullptr);
				}
			}
		}
		for (const FString& Missing : Reader.GetMissingClasses())
		{
			UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: element class %s did not load"), *Missing);
		}
		Stats.MissingClasses = Reader.GetMissingClasses().Num();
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
	TArray<FTileEntry> Catalogue = BuildTileCatalogue(Theme.TileFolders, TileMapName, SkippedOutOfWorld, EscapeTileClasses);
	Catalogue.Sort([](const FTileEntry& A, const FTileEntry& B) { return FCString::Stricmp(*A.PackagePath, *B.PackagePath) < 0; });
	FTileTypes Types;
	if (!ReadTileTypes(Types))
	{
		return Fail(OutError, TEXT("Tile types Blocker, Any, Building and Signature are not in the Type enum of the tile class"));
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
	const UPaperTileLayer* TagsLayer = FindTileLayer(TileMap, TagsLayerName);
	const UPaperTileLayer* RotationLayer = TileMap->TileLayers.IsValidIndex(QuadrantRotationLayer) ? TileMap->TileLayers[QuadrantRotationLayer].Get() : nullptr;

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
				Cell.RawDensity = Index + 1;
			}
			if (GetLayerIndex(TagsLayer, X, Y, Index))
			{
				Cell.Tag = Index + 1;
			}
			if (GetLayerIndex(RotationLayer, X, Y, Index))
			{
				Cell.QuadrantRotation = Index + 1;
			}
			FPaperTileInfo PathInfo;
			if (GetLayerIndex(PathsLayer, X, Y, Index, &PathInfo))
			{
				Cell.Path = Index + 1;
				Cell.Flags = FlagsFromPaperTile(PathInfo);
			}
		}
	}

	int32 EscapeDoorCount = DefaultEscapeDoorCount;
	bool bEscapeDoorsAssumed = true;
	{
		int32 ReadCount = 0;
		bool bAbsent = false;
		if (ReadIntModifier(TEXT("EscapeDoorCount"), ReadCount, bAbsent))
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

	const FTileLayout Layout = BuildTileLayout(Catalogue, Cells, MapWidth, MapHeight, Types, Settings.Seed, EscapeDoorCount);
	const TArray<FPlacement>& Placements = Layout.Placements;
	for (const FIntPoint& Point : Layout.UnresolvedCells)
	{
		const FCellData& Cell = Cells[Point.Y * MapWidth + Point.X];
		UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: unresolved cell %d,%d type=%d number=%d density=%d path=%d"), Point.X, Point.Y, Cell.Type, Cell.Number, Cell.RawDensity, Cell.Path);
	}
	int32 EscapeCount = 0;
	for (const FPlacement& Placement : Placements)
	{
		EscapeCount += Catalogue[Placement.TileIndex].bEscape ? 1 : 0;
		UE_LOG(LogDbdMapGenerator, Verbose, TEXT("Map Generator: place %s at %d,%d size %dx%d flags %d"), *Catalogue[Placement.TileIndex].Name, Placement.X, Placement.Y, Placement.BlockWidth, Placement.BlockHeight, Placement.Flags);
	}

	const uint32 Hash = HashPlacements(Catalogue, Placements);

	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(false);
	if (!World)
	{
		return Fail(OutError, TEXT("Creating the new map failed"));
	}

	int32 UnmappedFlipCount = 0;
	TArray<AActor*> TileActors;
	FElementLayoutInput ElementInput;
	for (const FPlacement& Placement : Placements)
	{
		const FTileEntry& Tile = Catalogue[Placement.TileIndex];
		int32 Yaw = 0;
		if (!YawFromFlags(Placement.Flags, Yaw))
		{
			++UnmappedFlipCount;
		}
		const FVector2D Centre = GetBlockCentre(ElementInput.CellOrigin, FVector2D(CellWorldSize, CellWorldSize), Placement.X, Placement.Y, Placement.BlockWidth, Placement.BlockHeight);
		const FTransform Transform(FRotator(0.f, static_cast<float>(Yaw), 0.f), FVector(Centre.X, Centre.Y, 0.0));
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
		const bool bBasement = Layout.bBasement && TileActors.Num() - 1 == Layout.ExitCount; // the first tile after the exits
		ElementInput.Tiles.Add({ Tile.Class->GetPathName(), Transform, Tile.Type == Types.Blocker, Placement.X, Placement.Y, Placement.Flags, Placement.BlockWidth, Placement.BlockHeight, bBasement });
	}

	FElementStats ElementStats;
	if (Settings.bPopulateElements)
	{
		ElementInput.Cells = Cells;
		ElementInput.MapWidth = MapWidth;
		ElementInput.MapHeight = MapHeight;
		ElementInput.BlockerType = Types.Blocker;
		ElementInput.BuildingType = Types.Building;
		ElementInput.TileSize = FVector2D(CellWorldSize, CellWorldSize);
		ElementInput.Seed = Settings.Seed;
		ElementInput.PlayerCount = Settings.PlayerCount;
		ElementInput.Substitutions = Theme.Substitutions;
		ElementInput.Settings.TileSize = CellWorldSize;
		ElementInput.Settings.MapWidth = MapWidth;
		ReadElementData(TileMapName, ElementInput);
		ElementStats = PopulateElements(World, TileActors, ElementInput);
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
		TEXT("Map Generator: %s seed=%d theme=%s cells=%d placed=%d covered=%d unresolved=%d placeHolders=%d escapes=%d basement=%d unmappedFlip=%d elements=%d elementsFailed=%d exitGates=%d movedComponents=%d missingClasses=%d depthOnlyHidden=%d playtest=%d survivorStarts=%d lighting=%s backdrop=%s hash=%08x saved=%s"),
		*TileMapName, Settings.Seed, *Theme.Name, CellCount, Placements.Num(), Layout.CoveredCount, Layout.UnresolvedCells.Num(), Layout.PlaceHolderCount,
		EscapeCount, Layout.bBasement ? 1 : 0, UnmappedFlipCount, ElementStats.Spawned, ElementStats.Failed, ElementStats.ExitGates, ElementStats.MovedComponents, ElementStats.MissingClasses, DepthOnlyHidden, Settings.bPlaytest ? 1 : 0, SurvivorStarts, *LightingSummary,
		bBackdropOk ? TEXT("ok") : TEXT("failed"), Hash, *Settings.OutputPackage);

	return true;
}
