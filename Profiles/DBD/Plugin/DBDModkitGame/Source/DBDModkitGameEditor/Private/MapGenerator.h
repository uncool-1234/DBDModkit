#pragma once

#include "CoreMinimal.h"
#include "UObject/SoftObjectPath.h"

DECLARE_LOG_CATEGORY_EXTERN(LogDbdMapGenerator, Log, All);

struct FMapGeneratorSettings
{
	FSoftObjectPath TileMap;
	int32 Seed = 1;
	FString OutputPackage;
	bool bLowLighting = false;
	bool bPopulateElements = true;
	bool bPlaytest = true;
	int32 PlayerCount = 5; // survivors and killer
};

// Builds the level described by Settings, makes it the editor's current world and saves it to Settings.OutputPackage.
// Failures are logged under LogDbdMapGenerator and returned in OutError; no package is written before the tilemap is validated.
bool GenerateMap(const FMapGeneratorSettings& Settings, FString& OutError);

// Folder segment after ".../TiledMaps/Completed/" of a tilemap package path, e.g. "02-Junkyard". Empty when the path has no such segment.
FString GetMapGeneratorTileMapFolder(const FString& PackageName);

// Package path that a tilemap generates into by default: /Game/GeneratedMaps/<TileMapName>.
FString GetMapGeneratorDefaultOutput(const FString& TileMapName);
