#pragma once

#include "CoreMinimal.h"
#include "ProceduralElementLayout.h"
#include "UObject/StrongObjectPtr.h"

// Reads the class templates of the element layout from loaded Blueprint classes. A class is read once; nothing is spawned.
class FProceduralClassReader : public ProceduralLayout::IClassSource
{
public:
	FProceduralClassReader();

	// False when a component class of the game is not loaded: no element can be laid out then.
	bool IsReady() const;

	virtual const ProceduralLayout::FClassTemplate* Find(const FString& ClassPath) override;
	virtual const TArray<ProceduralLayout::FQueryShape>& FindCollision(const FString& MeshPath) override;

	UClass* FindClass(const FString& ClassPath) const;

	int32 NumClasses() const { return Classes.Num(); }
	// Paths that did not load as a Blueprint class.
	const TArray<FString>& GetMissingClasses() const { return MissingClasses; }

private:
	struct FEntry
	{
		TStrongObjectPtr<UClass> Class;
		TUniquePtr<ProceduralLayout::FClassTemplate> Template;
	};

	TMap<FString, FEntry> Classes;
	TMap<FString, TUniquePtr<TArray<ProceduralLayout::FQueryShape>>> Collisions; // by mesh path
	TArray<FString> MissingClasses;
	UClass* SpawnerClass = nullptr;
	UClass* SpawnPointClass = nullptr;
	UClass* PointSelectorClass = nullptr;
	UClass* RandomizerClass = nullptr;
	UClass* VariationSpawnerClass = nullptr;
	UClass* TileClass = nullptr;
	UClass* ExitGateClass = nullptr;
};
