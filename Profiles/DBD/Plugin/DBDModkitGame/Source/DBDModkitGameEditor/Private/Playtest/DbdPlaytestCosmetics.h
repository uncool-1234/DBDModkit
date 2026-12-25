#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"

class ACharacter;
class UDataTable;
class USkeletalMeshComponent;

// Dresses the survivor from the game's cosmetic tables. An item (table CustomizationItemDB) is one body part: a mesh that follows the pose of the
// survivor's mesh, material replacements, and accessory components such as hair and glasses. An outfit (table OutfitDB) is a list of items.
class FDbdPlaytestCosmetics
{
public:
	// Loads the tables of the survivor and puts on the default items.
	void Start(ACharacter* Survivor);
	// Writes the owner state that the accessories' anim instances read.
	void Tick(ACharacter* Survivor);

	bool WearItem(ACharacter* Survivor, FName ItemId);
	bool WearOutfit(ACharacter* Survivor, FName OutfitId);
	// Steps through the items of a body part (0 head, 1 torso, 2 legs) or through the outfits. Returns what is worn now, for display.
	FString StepItem(ACharacter* Survivor, int32 Part, int32 Direction);
	FString StepOutfit(ACharacter* Survivor, int32 Direction);
	void LogList() const;
	// Per accessory: anim state, pose source and how far its head bone is from the survivor's.
	void LogDiagnostics(const ACharacter* Survivor) const;

	static constexpr int32 PartCount = 3;

private:
	struct FItem
	{
		const UScriptStruct* RowStruct = nullptr;
		const uint8* Row = nullptr;
		int32 Part = INDEX_NONE;
	};

	struct FOutfit
	{
		FName Id;
		TArray<FName> Items;
	};

	void LoadTables();
	int32 AddAccessories(ACharacter* Survivor, const FItem& Item, TArray<TWeakObjectPtr<USkeletalMeshComponent>>& OutComponents);

	TArray<TStrongObjectPtr<UDataTable>> Tables;
	TMap<FName, FItem> Items;
	TArray<FName> ItemsOfPart[PartCount];
	TArray<FOutfit> Outfits;

	TArray<TWeakObjectPtr<USkeletalMeshComponent>> WornComponents[PartCount];
	FName WornItems[PartCount];
	int32 OutfitIndex = INDEX_NONE;
};
