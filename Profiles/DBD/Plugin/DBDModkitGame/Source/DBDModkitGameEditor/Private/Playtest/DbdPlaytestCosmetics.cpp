#include "Playtest/DbdPlaytestCosmetics.h"

#include "Algo/AnyOf.h"
#include "Animation/AnimClassInterface.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimNode_StateMachine.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/DataTable.h"
#include "Engine/SkeletalMesh.h"
#include "GameFramework/Character.h"
#include "Materials/MaterialInterface.h"
#include "Playtest/DbdPlaytestPlayerController.h"
#include "UObject/UnrealType.h"

namespace
{
	// Content roots that hold this survivor's tables: the character plugin and the plugins of single outfits.
	const TCHAR* const TableRoots[] = { TEXT("/S01/"), TEXT("/DF_") };
	const FName DefaultOutfitId(TEXT("D_outfit_01"));
	const TCHAR* const PartCategories[FDbdPlaytestCosmetics::PartCount] = { TEXT("SurvivorHead"), TEXT("SurvivorTorso"), TEXT("SurvivorLegs") };

	template <typename T>
	T* LoadSoft(const UStruct* Type, const void* Container, const TCHAR* Name, FString* OutMissing = nullptr)
	{
		const FSoftObjectProperty* Property = FindFProperty<FSoftObjectProperty>(Type, Name);
		if (!Property)
		{
			return nullptr;
		}
		const FSoftObjectPtr& Pointer = Property->GetPropertyValue_InContainer(Container);
		T* Object = Cast<T>(Pointer.LoadSynchronous());
		if (!Object && !Pointer.IsNull() && OutMissing)
		{
			*OutMissing = Pointer.ToString();
		}
		return Object;
	}

	// Calls Visit(element struct, element) for the elements of an array of structs.
	template <typename FVisitor>
	void ForEachStruct(const UStruct* Type, const void* Container, const TCHAR* ArrayName, FVisitor&& Visit)
	{
		const FArrayProperty* ArrayProperty = FindFProperty<FArrayProperty>(Type, ArrayName);
		const FStructProperty* ElementProperty = ArrayProperty ? CastField<FStructProperty>(ArrayProperty->Inner) : nullptr;
		if (!ElementProperty)
		{
			return;
		}
		FScriptArrayHelper Elements(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(Container));
		for (int32 Index = 0; Index < Elements.Num(); ++Index)
		{
			Visit(ElementProperty->Struct, Elements.GetRawPtr(Index));
		}
	}

	void ReplaceMaterials(USkeletalMeshComponent* Component, const UStruct* Type, const void* Container)
	{
		ForEachStruct(Type, Container, TEXT("MaterialsMap"), [Component](const UScriptStruct* Entry, const void* Data)
		{
			FString Missing;
			const UMaterialInterface* From = LoadSoft<UMaterialInterface>(Entry, Data, TEXT("From"));
			UMaterialInterface* To = LoadSoft<UMaterialInterface>(Entry, Data, TEXT("To"), &Missing);
			if (!To)
			{
				UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest: material %s not found"), *Missing);
				return;
			}
			for (int32 Slot = 0; Slot < Component->GetNumMaterials(); ++Slot)
			{
				if (From && Component->GetMaterial(Slot) == From)
				{
					Component->SetMaterial(Slot, To);
				}
			}
		});
	}

	// False for a cooked anim class whose stored node layouts differ from this engine's structs: the engine then leaves its anim graph without a
	// root node, and the component stays in the reference pose.
	bool HasUsableAnimGraph(const UAnimInstance* AnimInstance)
	{
		const IAnimClassInterface* AnimClass = IAnimClassInterface::GetFromClass(AnimInstance->GetClass());
		return AnimClass && !AnimClass->GetAnimBlueprintFunctions().IsEmpty() && AnimClass->GetAnimBlueprintFunctions()[0].OutputPoseNodeProperty;
	}

	void WriteObject(UObject* Object, const TCHAR* Name, UObject* Value)
	{
		const FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(Object->GetClass(), Name);
		if (Property && Value->IsA(Property->PropertyClass))
		{
			Property->SetObjectPropertyValue_InContainer(Object, Value);
		}
	}

	void WriteFlag(UObject* Object, const TCHAR* Name, bool bValue)
	{
		if (const FBoolProperty* Property = FindFProperty<FBoolProperty>(Object->GetClass(), Name))
		{
			Property->SetPropertyValue_InContainer(Object, bValue);
		}
	}
}

void FDbdPlaytestCosmetics::LoadTables()
{
	TArray<FAssetData> Assets;
	FAssetRegistryModule::GetRegistry().GetAssetsByClass(UDataTable::StaticClass()->GetClassPathName(), Assets, true);
	for (const FAssetData& Asset : Assets)
	{
		const FString Package = Asset.PackageName.ToString();
		const bool bItems = Asset.AssetName == TEXT("CustomizationItemDB");
		if ((!bItems && Asset.AssetName != TEXT("OutfitDB")) || !Algo::AnyOf(TableRoots, [&Package](const TCHAR* Root) { return Package.StartsWith(Root); }))
		{
			continue;
		}
		UDataTable* Table = Cast<UDataTable>(Asset.GetAsset());
		const UScriptStruct* RowStruct = Table ? Table->GetRowStruct() : nullptr;
		if (!RowStruct)
		{
			UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest: cosmetic table %s not loaded"), *Package);
			continue;
		}
		Tables.Emplace(Table);

		const FEnumProperty* CategoryProperty = FindFProperty<FEnumProperty>(RowStruct, TEXT("category"));
		const FArrayProperty* OutfitItemsProperty = FindFProperty<FArrayProperty>(RowStruct, TEXT("OutfitItems"));
		for (const TPair<FName, uint8*>& Row : Table->GetRowMap())
		{
			if (bItems && CategoryProperty)
			{
				const int64 Value = CategoryProperty->GetUnderlyingProperty()->GetSignedIntPropertyValue(CategoryProperty->ContainerPtrToValuePtr<void>(Row.Value));
				const FString Category = CategoryProperty->GetEnum()->GetNameStringByValue(Value);
				for (int32 Part = 0; Part < PartCount; ++Part)
				{
					if (Category == PartCategories[Part])
					{
						Items.Add(Row.Key, { RowStruct, Row.Value, Part });
						ItemsOfPart[Part].Add(Row.Key);
					}
				}
			}
			else if (!bItems && OutfitItemsProperty && CastField<FNameProperty>(OutfitItemsProperty->Inner))
			{
				Outfits.Add({ Row.Key, *OutfitItemsProperty->ContainerPtrToValuePtr<TArray<FName>>(Row.Value) });
			}
		}
	}

	for (TArray<FName>& Ids : ItemsOfPart)
	{
		Ids.Sort(FNameLexicalLess());
	}
	Outfits.Sort([](const FOutfit& A, const FOutfit& B)
	{
		return (A.Id == DefaultOutfitId) != (B.Id == DefaultOutfitId) ? A.Id == DefaultOutfitId : A.Id.LexicalLess(B.Id);
	});
	UE_LOG(LogDbdPlaytest, Log, TEXT("Playtest: %d cosmetic tables, %d heads, %d torsos, %d legs, %d outfits"),
		Tables.Num(), ItemsOfPart[0].Num(), ItemsOfPart[1].Num(), ItemsOfPart[2].Num(), Outfits.Num());
}

void FDbdPlaytestCosmetics::Start(ACharacter* Survivor)
{
	if (Tables.IsEmpty())
	{
		LoadTables();
	}
	if (!WearOutfit(Survivor, DefaultOutfitId))
	{
		UE_LOG(LogDbdPlaytest, Error, TEXT("Playtest: default outfit %s not complete"), *DefaultOutfitId.ToString());
	}
}

bool FDbdPlaytestCosmetics::WearItem(ACharacter* Survivor, FName ItemId)
{
	const FItem* Item = Items.Find(ItemId);
	if (!Item)
	{
		UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest: unknown cosmetic item %s"), *ItemId.ToString());
		return false;
	}
	FString Missing;
	USkeletalMesh* ItemMesh = LoadSoft<USkeletalMesh>(Item->RowStruct, Item->Row, TEXT("ItemMesh"), &Missing);
	if (!ItemMesh)
	{
		UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest: item %s has no mesh (%s)"), *ItemId.ToString(), *Missing);
		return false;
	}

	TArray<TWeakObjectPtr<USkeletalMeshComponent>>& Worn = WornComponents[Item->Part];
	for (const TWeakObjectPtr<USkeletalMeshComponent>& Component : Worn)
	{
		if (Component.IsValid())
		{
			Component->DestroyComponent();
		}
	}
	Worn.Reset();

	USkeletalMeshComponent* Leader = Survivor->GetMesh();
	USkeletalMeshComponent* Body = NewObject<USkeletalMeshComponent>(Survivor);
	Body->SetSkeletalMeshAsset(ItemMesh);
	Body->SetupAttachment(Leader);
	Body->RegisterComponent();
	Body->SetLeaderPoseComponent(Leader);
	ReplaceMaterials(Body, Item->RowStruct, Item->Row);
	Worn.Add(Body);

	const int32 Expected = AddAccessories(Survivor, *Item, Worn);
	WornItems[Item->Part] = ItemId;
	UE_LOG(LogDbdPlaytest, Verbose, TEXT("Playtest: wearing %s: %s, %d/%d accessories"), *ItemId.ToString(), *ItemMesh->GetName(), Worn.Num() - 1, Expected);
	return Worn.Num() - 1 == Expected;
}

int32 FDbdPlaytestCosmetics::AddAccessories(ACharacter* Survivor, const FItem& Item, TArray<TWeakObjectPtr<USkeletalMeshComponent>>& OutComponents)
{
	int32 Expected = 0;
	ForEachStruct(Item.RowStruct, Item.Row, TEXT("SocketAttachements"), [&](const UScriptStruct* Entry, const void* Data)
	{
		++Expected;
		FString Missing;
		UClass* AccessoryClass = LoadSoft<UClass>(Entry, Data, TEXT("AccessoryBlueprint"), &Missing);
		if (!AccessoryClass || !AccessoryClass->IsChildOf<USkeletalMeshComponent>())
		{
			UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest: accessory %s is not a skeletal mesh component class"), AccessoryClass ? *AccessoryClass->GetPathName() : *Missing);
			return;
		}
		const FNameProperty* SocketProperty = FindFProperty<FNameProperty>(Entry, TEXT("SocketName"));
		const FName Socket = SocketProperty ? SocketProperty->GetPropertyValue_InContainer(Data) : NAME_None;

		USkeletalMeshComponent* Leader = Survivor->GetMesh();
		USkeletalMeshComponent* Accessory = NewObject<USkeletalMeshComponent>(Survivor, AccessoryClass);
		if (USkeletalMesh* AccessoryMesh = LoadSoft<USkeletalMesh>(Entry, Data, TEXT("SkeletalMesh")))
		{
			Accessory->SetSkeletalMeshAsset(AccessoryMesh);
		}
		Accessory->SetupAttachment(Leader, Socket);
		Accessory->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		// The accessory's anim graph copies the pose of _masterMesh, which must be finished for this frame.
		Accessory->PrimaryComponentTick.AddPrerequisite(Leader, Leader->PrimaryComponentTick);
		Accessory->RegisterComponent();
		ReplaceMaterials(Accessory, Entry, Data);
		UAnimInstance* AnimInstance = Accessory->GetAnimInstance();
		if (AnimInstance && HasUsableAnimGraph(AnimInstance))
		{
			WriteObject(AnimInstance, TEXT("_masterMesh"), Leader);
			// The name of the same variable in anim Blueprints that do not derive from the game's native accessory class.
			WriteObject(AnimInstance, TEXT("OwningCharacterSkeletalMesh"), Leader);
			WriteObject(AnimInstance, TEXT("_owningPlayer"), Survivor);
			WriteFlag(AnimInstance, TEXT("_isInGame"), true);
			WriteFlag(AnimInstance, TEXT("_isMale"), true);
		}
		else
		{
			// Follows the survivor rigidly: bones that only the accessory has keep their place relative to their parent bone.
			Accessory->SetLeaderPoseComponent(Leader);
			UE_LOG(LogDbdPlaytest, Verbose, TEXT("Playtest: accessory %s follows the body without its anim graph"), *AccessoryClass->GetName());
		}
		OutComponents.Add(Accessory);
	});
	return Expected;
}

bool FDbdPlaytestCosmetics::WearOutfit(ACharacter* Survivor, FName OutfitId)
{
	const int32 Index = Outfits.IndexOfByPredicate([OutfitId](const FOutfit& Outfit) { return Outfit.Id == OutfitId; });
	if (Index == INDEX_NONE)
	{
		UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest: unknown outfit %s"), *OutfitId.ToString());
		return false;
	}
	OutfitIndex = Index;
	bool bComplete = true;
	for (const FName ItemId : Outfits[Index].Items)
	{
		bComplete &= WearItem(Survivor, ItemId);
	}
	return bComplete;
}

FString FDbdPlaytestCosmetics::StepItem(ACharacter* Survivor, int32 Part, int32 Direction)
{
	const TArray<FName>& Ids = ItemsOfPart[Part];
	if (Ids.IsEmpty())
	{
		return FString();
	}
	const int32 Index = (FMath::Max(Ids.Find(WornItems[Part]), 0) + Direction + Ids.Num()) % Ids.Num();
	WearItem(Survivor, Ids[Index]);
	return FString::Printf(TEXT("%s (%d/%d)"), *Ids[Index].ToString(), Index + 1, Ids.Num());
}

FString FDbdPlaytestCosmetics::StepOutfit(ACharacter* Survivor, int32 Direction)
{
	if (Outfits.IsEmpty())
	{
		return FString();
	}
	const int32 Index = (FMath::Max(OutfitIndex, 0) + Direction + Outfits.Num()) % Outfits.Num();
	WearOutfit(Survivor, Outfits[Index].Id);
	return FString::Printf(TEXT("%s (%d/%d)"), *Outfits[Index].Id.ToString(), Index + 1, Outfits.Num());
}

void FDbdPlaytestCosmetics::Tick(ACharacter* Survivor)
{
	const double Speed = Survivor->GetVelocity().Size2D();
	for (const TArray<TWeakObjectPtr<USkeletalMeshComponent>>& Components : WornComponents)
	{
		for (const TWeakObjectPtr<USkeletalMeshComponent>& Component : Components)
		{
			if (UAnimInstance* AnimInstance = Component.IsValid() ? Component->GetAnimInstance() : nullptr)
			{
				// The event graph of some accessories writes this one itself, from a native function that has no code in the editor.
				WriteObject(AnimInstance, TEXT("OwningCharacterSkeletalMesh"), Survivor->GetMesh());
				WriteFlag(AnimInstance, TEXT("_isMoving"), Speed > 10.0);
				WriteFlag(AnimInstance, TEXT("_isRunning"), Speed > 300.0);
				WriteFlag(AnimInstance, TEXT("_isOwnerCrouching"), Survivor->bIsCrouched);
			}
		}
	}
}

void FDbdPlaytestCosmetics::LogList() const
{
	for (const FOutfit& Outfit : Outfits)
	{
		UE_LOG(LogDbdPlaytest, Display, TEXT("Playtest: outfit %s: %s"), *Outfit.Id.ToString(),
			*FString::JoinBy(Outfit.Items, TEXT(", "), [](FName Id) { return Id.ToString(); }));
	}
	for (int32 Part = 0; Part < PartCount; ++Part)
	{
		UE_LOG(LogDbdPlaytest, Display, TEXT("Playtest: %s: %s"), PartCategories[Part],
			*FString::JoinBy(ItemsOfPart[Part], TEXT(", "), [](FName Id) { return Id.ToString(); }));
	}
}

void FDbdPlaytestCosmetics::LogDiagnostics(const ACharacter* Survivor) const
{
	const USkeletalMeshComponent* Leader = Survivor->GetMesh();
	const FName HeadBone(TEXT("joint_Head_01"));
	for (const TArray<TWeakObjectPtr<USkeletalMeshComponent>>& Components : WornComponents)
	{
		for (const TWeakObjectPtr<USkeletalMeshComponent>& Component : Components)
		{
			UAnimInstance* AnimInstance = Component.IsValid() ? Component->GetAnimInstance() : nullptr;
			if (!AnimInstance)
			{
				continue;
			}
			FString States;
			if (const IAnimClassInterface* AnimClass = IAnimClassInterface::GetFromClass(AnimInstance->GetClass()))
			{
				for (const FBakedAnimationStateMachine& Machine : AnimClass->GetBakedStateMachines())
				{
					const FAnimNode_StateMachine* Node = AnimInstance->GetStateMachineInstanceFromName(Machine.MachineName);
					States += FString::Printf(TEXT("%s:%s "), *Machine.MachineName.ToString(), Node ? *Node->GetCurrentStateName().ToString() : TEXT("none"));
				}
			}
			FString Source = TEXT("no copy node");
			for (TFieldIterator<FStructProperty> It(AnimInstance->GetClass()); It; ++It)
			{
				if (It->Struct->GetName() == TEXT("AnimNode_CopyPoseFromMesh"))
				{
					const FWeakObjectProperty* SourceProperty = FindFProperty<FWeakObjectProperty>(It->Struct, TEXT("SourceMeshComponent"));
					Source = GetNameSafe(SourceProperty ? SourceProperty->GetObjectPropertyValue_InContainer(It->ContainerPtrToValuePtr<void>(AnimInstance)) : nullptr);
				}
			}
			const bool bHasHead = Component->GetBoneIndex(HeadBone) != INDEX_NONE;
			const double Offset = bHasHead ? FVector::Distance(Component->GetBoneLocation(HeadBone), Leader->GetBoneLocation(HeadBone)) : -1.0;
			UE_LOG(LogDbdPlaytest, Verbose, TEXT("Playtest: accessory %s states=[%s] source=%s headOffset=%.1f"),
				*Component->GetName(), *States.TrimEnd(), *Source, Offset);
		}
	}
}
