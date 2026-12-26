#include "Playtest/DbdPlaytestInteraction.h"

#include "Animation/AnimInstance.h"
#include "Animation/AnimMontage.h"
#include "BlueprintScriptReader.h"
#include "Components/CapsuleComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/DataTable.h"
#include "Engine/GameViewportClient.h"
#include "Engine/OverlapResult.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameDataReflection.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Playtest/DbdPlaytestPlayerController.h"
#include "Styling/CoreStyle.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	const FName SurvivorAnimationTag(TEXT("AnimTag_Male")); // the play test's survivor, Dwight

	constexpr double PressMemory = 0.2;       // seconds a key press stays valid, for a press just before the zone
	constexpr double StandUpTime = 0.2;       // seconds given to a crouched survivor to stand up
	constexpr double TimeLimitMargin = 1.0;   // seconds an interaction may last beyond its montage
	constexpr double WalkSpeed = 226.0;       // cm/s, faster is sprinting
	constexpr double MinMoveSpeed = 10.0;     // cm/s, slower is standing
	constexpr float MinSnapTime = 0.05f;
	constexpr float MaxSnapTime = 0.5f;
	constexpr float MaxReach = 5.f;           // cm
	constexpr float PathRate = 30.f;          // samples of the root motion per second

	UClass* FindGameClass(const TCHAR* Name)
	{
		return FindObject<UClass>(nullptr, *FString::Printf(TEXT("/Script/DeadByDaylight.%s"), Name));
	}

	bool IsGameClass(const UObject* Object, const TCHAR* Name)
	{
		const UClass* Class = FindGameClass(Name);
		return Object && Class && Object->IsA(Class);
	}

	bool ReadBool(const UObject* Object, const TCHAR* Field)
	{
		bool bValue = false;
		ReadBoolField(Object->GetClass(), Object, Field, bValue);
		return bValue;
	}

	float ReadNumber(const UObject* Object, const TCHAR* Field, double Default = 0.0)
	{
		ReadNumberField(Object->GetClass(), Object, Field, Default);
		return static_cast<float>(Default);
	}

	UObject* ReadObject(const UObject* Object, FName Field)
	{
		const FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(Object->GetClass(), Field);
		return Property ? Property->GetObjectPropertyValue_InContainer(Object) : nullptr;
	}

	bool IsPalletState(const UObject* Pallet, const TCHAR* State)
	{
		FString Value;
		return ReadEnumNameField(Pallet->GetClass(), Pallet, TEXT("_state"), Value) && Value == State;
	}

	void WritePalletState(UObject* Pallet, const TCHAR* State)
	{
		if (const FEnumProperty* Property = FindFProperty<FEnumProperty>(Pallet->GetClass(), TEXT("_state")))
		{
			const int64 Value = Property->GetEnum()->GetValueByNameString(State);
			Property->GetUnderlyingProperty()->SetIntPropertyValue(Property->ContainerPtrToValuePtr<void>(Pallet), Value);
		}
	}

	// Value of a variable of the type DBDTunableRowHandle: a row of a table of tunable values, or the default value beside it.
	float ReadTunable(const UObject* Object, const TCHAR* Field)
	{
		const FStructProperty* HandleProperty = FindFProperty<FStructProperty>(Object->GetClass(), Field);
		if (!HandleProperty)
		{
			return 0.f;
		}
		const void* Handle = HandleProperty->ContainerPtrToValuePtr<void>(Object);
		double Value = 0.0;
		ReadNumberField(HandleProperty->Struct, Handle, TEXT("_defaultValue"), Value);

		const FStructProperty* RowProperty = FindFProperty<FStructProperty>(HandleProperty->Struct, TEXT("_dataTableRowHandle"));
		if (RowProperty && RowProperty->Struct == FDataTableRowHandle::StaticStruct())
		{
			const FDataTableRowHandle* RowHandle = RowProperty->ContainerPtrToValuePtr<FDataTableRowHandle>(Handle);
			const UDataTable* Table = RowHandle->DataTable;
			if (const uint8* const* Row = Table ? Table->GetRowMap().Find(RowHandle->RowName) : nullptr)
			{
				ReadNumberField(Table->GetRowStruct(), *Row, TEXT("Value"), Value);
			}
		}
		return static_cast<float>(Value);
	}

	TArray<FName> ReadNames(const UStruct* Struct, const void* Container, const TCHAR* Field)
	{
		TArray<FName> Names;
		const FArrayProperty* ArrayProperty = FindFProperty<FArrayProperty>(Struct, Field);
		if (ArrayProperty && ArrayProperty->Inner->IsA<FNameProperty>())
		{
			FScriptArrayHelper Helper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(Container));
			for (int32 Index = 0; Index < Helper.Num(); ++Index)
			{
				Names.Add(*reinterpret_cast<const FName*>(Helper.GetRawPtr(Index)));
			}
		}
		return Names;
	}

	void CollectZoneBindings(const TArray<FScriptExpression>& Expressions, TMap<FName, FName>& Out)
	{
		for (const FScriptExpression& Expression : Expressions)
		{
			if (Expression.Token == EX_Context && Expression.Children.Num() == 2 && Expression.Children[0].IsInstance())
			{
				const FScriptExpression& Call = Expression.Children[1];
				if (Call.IsCall(TEXT("AttachToZone")) && !Call.Children.IsEmpty() && Call.Children[0].IsInstance())
				{
					Out.Add(FName(Expression.Children[0].GetPropertyName()), FName(Call.Children[0].GetPropertyName()));
				}
			}
			CollectZoneBindings(Expression.Children, Out);
		}
	}
}

const TCHAR* FDbdPlaytestInteraction::DescribeKind(EKind Kind)
{
	switch (Kind)
	{
	case EKind::WindowFast: return TEXT("window fast");
	case EKind::WindowMedium: return TEXT("window medium");
	case EKind::WindowSlow: return TEXT("window slow");
	case EKind::PalletFast: return TEXT("pallet fast");
	case EKind::PalletSlow: return TEXT("pallet slow");
	case EKind::PulldownRunning: return TEXT("pull down running");
	default: return TEXT("pull down standing");
	}
}

bool FDbdPlaytestInteraction::IsVault(EKind Kind)
{
	return Kind != EKind::PulldownRunning && Kind != EKind::PulldownStanding;
}

// --- Definitions of windows and pallets

void FDbdPlaytestInteraction::Start(ACharacter* InSurvivor)
{
	Stop();
	Survivor = InSurvivor;
	Definitions.Reset();
	ZoneBindings.Reset();
	Clips.Reset();
	Warned.Reset();
	FallingPallets.Reset();
	PressTime = -1.0;
	LoadMappings();

	const UCapsuleComponent* Capsule = InSurvivor->GetCapsuleComponent();
	StandingRadius = Capsule->GetScaledCapsuleRadius();
	StandingHalfHeight = Capsule->GetScaledCapsuleHalfHeight();
	MaxRunSpeed = ReadNumber(InSurvivor->GetCharacterMovement(), TEXT("MaxRunSpeed"));
	if (MaxRunSpeed <= 0.0)
	{
		MaxRunSpeed = InSurvivor->GetCharacterMovement()->MaxWalkSpeed;
	}

	// Reading all definitions here also loads their montages, which would otherwise stall the game at the first window.
	int32 NumWindows = 0, NumPallets = 0, NumWindowDefinitions = 0, NumPalletDefinitions = 0;
	for (TActorIterator<AActor> It(InSurvivor->GetWorld()); It; ++It)
	{
		if (IsGameClass(*It, TEXT("Window")))
		{
			++NumWindows;
			NumWindowDefinitions += FindDefinitions(*It).Num();
		}
		else if (IsGameClass(*It, TEXT("Pallet")))
		{
			++NumPallets;
			NumPalletDefinitions += FindDefinitions(*It).Num();
		}
	}
	Detector = FindDetector();
	UE_LOG(LogDbdPlaytest, Log, TEXT("Playtest: interactions: %d windows (%d definitions), %d pallets (%d definitions), mapping table %s, detector %s"),
		NumWindows, NumWindowDefinitions, NumPallets, NumPalletDefinitions, Mappings.IsEmpty() ? TEXT("none") : *Mappings[0]->GetName(), *GetNameSafe(Detector.Get()));

	AddPrompt();
}

void FDbdPlaytestInteraction::LoadMappings()
{
	Mappings.Reset();
	const UObject* MontagePlayer = ReadObject(Survivor.Get(), TEXT("_montagePlayer"));
	if (!MontagePlayer)
	{
		return;
	}
	ForEachStructElement(MontagePlayer->GetClass(), MontagePlayer, TEXT("_contextualAnimationMappings"), [this](const UStruct* Struct, const void* Element)
	{
		FSoftObjectPath Path;
		if (ReadSoftPathField(Struct, Element, TEXT("AnimationMapping"), Path))
		{
			if (UDataTable* Table = Cast<UDataTable>(Path.TryLoad()))
			{
				Mappings.Emplace(Table);
			}
		}
	});
}

const TArray<FDbdPlaytestInteraction::FDefinition>& FDbdPlaytestInteraction::FindDefinitions(AActor* Actor)
{
	// Running an actor's construction script again, as an edit in the Details panel does, replaces its components.
	const TArray<FDefinition>* Known = Definitions.Find(Actor);
	if (Known && !Known->ContainsByPredicate([](const FDefinition& Definition) { return !Definition.Component.IsValid() || !Definition.Zone.IsValid(); }))
	{
		return *Known;
	}

	TArray<FDefinition> Found;
	const bool bWindow = IsGameClass(Actor, TEXT("Window"));
	const bool bPallet = IsGameClass(Actor, TEXT("Pallet"));
	TInlineComponentArray<USceneComponent*> Components(Actor);
	for (USceneComponent* Component : Components)
	{
		if (!(bWindow || bPallet) || !IsGameClass(Component, TEXT("InteractionDefinition")) || !ReadBool(Component, TEXT("SurvivorCanInteract")))
		{
			continue;
		}

		FDefinition Definition;
		if (IsGameClass(Component, TEXT("VaultDefinition")))
		{
			const bool bFast = IsGameClass(Component, TEXT("VaultFastDefinition"));
			if (bPallet)
			{
				Definition.Kind = bFast ? EKind::PalletFast : EKind::PalletSlow;
			}
			else if (IsGameClass(Component, TEXT("FastVaultThroughWindowDefinition")))
			{
				Definition.Kind = EKind::WindowFast;
				Definition.MinSpeedRatio = ReadTunable(Component, TEXT("_runVaultVelocityProjectionThreshold"));
				Definition.MinWindowDistance = ReadNumber(Component, TEXT("minDistanceWithVaultable"));
				Definition.SnapSpeed = MaxRunSpeed + ReadTunable(Component, TEXT("_windowFastVaultSpeedBoost"));
			}
			else
			{
				Definition.Kind = bFast ? EKind::WindowMedium : EKind::WindowSlow;
			}
			Definition.MaxHeightDelta = ReadNumber(Component, TEXT("_allowedHeightDelta"));
			Definition.ReleaseFraction = ReadNumber(Component, TEXT("_enableGravityOnInteractionPercentCompleted"), 1.0);
		}
		else if (bPallet && IsGameClass(Component, TEXT("PalletDropInteractionDefinition")))
		{
			Definition.Kind = ReadBool(Component, TEXT("_isStationary")) ? EKind::PulldownStanding : EKind::PulldownRunning;
			Definition.MaxHeightDelta = ReadNumber(Component, TEXT("InteractionHeightDeltaMax"));
			Definition.SnapSpeed = MaxRunSpeed + ReadTunable(Component, TEXT("_palletVacuumSpeedBoost"));
			Definition.MinHeadingDot = ReadNumber(Actor, TEXT("_maxDotproductThresholdForPulldownAccross"));
		}
		else
		{
			continue;
		}

		Definition.Component = Component;
		Definition.InteractionTime = ReadNumber(Component, TEXT("InteractionTime"));
		Definition.SnapTime = ReadNumber(Component, TEXT("SnapTime"));
		Definition.bScaleToTime = ReadBool(Component, TEXT("ScaleMainAnimationToTime"));
		Definition.EnterClip = FindClip(Component, TEXT("EnterMontage"));
		Definition.UpdateClip = FindClip(Component, TEXT("UpdateMontage"));
		Definition.Zone = FindZone(Component);
		if (Definition.Zone.IsValid() && Definition.UpdateClip.IsValid())
		{
			Found.Add(MoveTemp(Definition));
		}
	}
	return Definitions.Add(Actor, MoveTemp(Found));
}

UPrimitiveComponent* FDbdPlaytestInteraction::FindZone(USceneComponent* Definition)
{
	AActor* Actor = Definition->GetOwner();
	UPrimitiveComponent* Zone = nullptr;
	if (ReadBool(Definition, TEXT("AutoBindToParentZone")))
	{
		Zone = Cast<UPrimitiveComponent>(Definition->GetAttachParent());
	}
	if (!Zone)
	{
		for (const TPair<FName, FName>& Binding : ReadZoneBindings(Actor->GetClass()))
		{
			if (ReadObject(Actor, Binding.Key) == Definition)
			{
				Zone = Cast<UPrimitiveComponent>(ReadObject(Actor, Binding.Value));
			}
		}
	}
	const FString Name = FString::Printf(TEXT("%s.%s"), *Actor->GetClass()->GetName(), *Definition->GetName());
	if (!Zone && !Warned.Contains(Name))
	{
		Warned.Add(Name);
		UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest: no zone for %s"), *Name);
	}
	return Zone;
}

// A pallet's Blueprint binds its definitions to zones by calling the native function AttachToZone, which does nothing in the editor.
const TMap<FName, FName>& FDbdPlaytestInteraction::ReadZoneBindings(UClass* Class)
{
	if (const TMap<FName, FName>* Known = ZoneBindings.Find(Class))
	{
		return *Known;
	}
	TMap<FName, FName> Bindings;
	for (TFieldIterator<UFunction> It(Class); It; ++It)
	{
		if (Cast<UBlueprintGeneratedClass>(It->GetOwnerClass()))
		{
			CollectZoneBindings(FScriptParser::Parse(*It), Bindings);
		}
	}
	return ZoneBindings.Add(Class, MoveTemp(Bindings));
}

TSharedPtr<const FDbdPlaytestInteraction::FClip> FDbdPlaytestInteraction::FindClip(const USceneComponent* Definition, const TCHAR* Descriptor)
{
	const FStructProperty* DescriptorProperty = FindFProperty<FStructProperty>(Definition->GetClass(), Descriptor);
	const FNameProperty* IdProperty = DescriptorProperty ? FindFProperty<FNameProperty>(DescriptorProperty->Struct, TEXT("MontageID")) : nullptr;
	if (!IdProperty)
	{
		return nullptr;
	}
	const void* Value = DescriptorProperty->ContainerPtrToValuePtr<void>(Definition);
	const FName Id = IdProperty->GetPropertyValue_InContainer(Value);
	if (Id.IsNone())
	{
		return nullptr;
	}
	TArray<FName> Wanted = ReadNames(DescriptorProperty->Struct, Value, TEXT("Tags"));
	Wanted.Add(SurvivorAnimationTag);

	const FString Key = FString::Printf(TEXT("%s [%s]"), *Id.ToString(), *FString::JoinBy(Wanted, TEXT(" "), [](FName Tag) { return Tag.ToString(); }));
	if (const TSharedPtr<const FClip>* Known = Clips.Find(Key))
	{
		return *Known;
	}

	// Of the row's montages whose tags are all wanted, the one with the most tags.
	FSoftObjectPath Best;
	int32 BestTags = INDEX_NONE;
	for (const TStrongObjectPtr<UDataTable>& Table : Mappings)
	{
		if (const uint8* const* Row = Table->GetRowMap().Find(Id))
		{
			ForEachStructElement(Table->GetRowStruct(), *Row, TEXT("Mappings"), [&](const UStruct* Struct, const void* Element)
			{
				const TArray<FName> Tags = ReadNames(Struct, Element, TEXT("Tags"));
				const bool bMatches = !Tags.ContainsByPredicate([&Wanted](FName Tag) { return !Wanted.Contains(Tag); });
				if (bMatches && Tags.Num() > BestTags && ReadSoftPathField(Struct, Element, TEXT("MontageAsset"), Best))
				{
					BestTags = Tags.Num();
				}
			});
		}
	}

	TSharedPtr<FClip> Clip;
	if (UAnimMontage* Montage = Cast<UAnimMontage>(Best.TryLoad()))
	{
		Clip = MakeShared<FClip>();
		Clip->Montage.Reset(Montage);
		const float Length = Montage->GetPlayLength();
		const int32 NumSamples = FMath::CeilToInt(Length * PathRate) + 1;
		for (int32 Index = 0; Index < NumSamples; ++Index)
		{
			Clip->RootMotion.Add(Montage->ExtractRootMotionFromTrackRange(0.f, FMath::Min(Index / PathRate, Length), FAnimExtractContext()));
		}
	}
	else
	{
		UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest: no montage for %s"), *Key);
	}
	return Clips.Add(Key, Clip);
}

// The capsule with which the survivor finds interactables: it overlaps their zones and is not the capsule the survivor collides with.
UCapsuleComponent* FDbdPlaytestInteraction::FindDetector() const
{
	const UPrimitiveComponent* Zone = nullptr;
	for (const TPair<TWeakObjectPtr<AActor>, TArray<FDefinition>>& Entry : Definitions)
	{
		if (!Entry.Value.IsEmpty())
		{
			Zone = Entry.Value[0].Zone.Get();
			break;
		}
	}
	TInlineComponentArray<UCapsuleComponent*> Capsules(Survivor.Get());
	for (UCapsuleComponent* Capsule : Capsules)
	{
		if (Zone && Capsule != Survivor->GetCapsuleComponent() && Capsule->IsQueryCollisionEnabled()
			&& Capsule->GetCollisionResponseToChannel(Zone->GetCollisionObjectType()) == ECR_Overlap && Zone->GetCollisionResponseToChannel(Capsule->GetCollisionObjectType()) == ECR_Overlap)
		{
			return Capsule;
		}
	}
	return Cast<UCapsuleComponent>(ReadObject(Survivor.Get(), TEXT("InteractionDetector")));
}

// --- Choice

bool FDbdPlaytestInteraction::IsSprinting() const
{
	return bSprintKey && !Survivor->bIsCrouched && Survivor->GetVelocity().Size2D() > WalkSpeed + 1.0;
}

double FDbdPlaytestInteraction::GetFloorHeight() const
{
	return Survivor->GetActorLocation().Z - Survivor->GetCapsuleComponent()->GetScaledCapsuleHalfHeight();
}

bool FDbdPlaytestInteraction::IsCapsuleFree(const FVector& Location) const
{
	const UCapsuleComponent* Capsule = Survivor->GetCapsuleComponent();
	return !Survivor->GetWorld()->OverlapBlockingTestByChannel(Location, FQuat::Identity, Capsule->GetCollisionObjectType(),
		FCollisionShape::MakeCapsule(StandingRadius, StandingHalfHeight), FCollisionQueryParams(SCENE_QUERY_STAT(PlaytestInteraction), false, Survivor.Get()),
		FCollisionResponseParams(Capsule->GetCollisionResponseToChannels()));
}

const TCHAR* FDbdPlaytestInteraction::FindObjection(const FDefinition& Definition, const AActor* Obstacle) const
{
	const USceneComponent* Component = Definition.Component.Get();
	if (!Component || !Definition.UpdateClip.IsValid())
	{
		return TEXT("gone");
	}
	if (!Survivor->GetCharacterMovement()->IsMovingOnGround())
	{
		return TEXT("in the air");
	}
	if (bStaggering)
	{
		return TEXT("staggers after a fall");
	}
	if (FMath::Abs(GetFloorHeight() - Component->GetComponentLocation().Z) > Definition.MaxHeightDelta)
	{
		return TEXT("height");
	}

	const FVector Forward = Component->GetForwardVector();
	if (IsGameClass(Obstacle, TEXT("Window")))
	{
		if (ReadBool(Obstacle, TEXT("_isBlockedByLevel")))
		{
			return TEXT("blocked by the level");
		}
		if (Definition.Kind != EKind::WindowSlow && !IsSprinting())
		{
			return TEXT("speed");
		}
		if (Definition.Kind == EKind::WindowFast)
		{
			if (FVector::DotProduct(Forward, Survivor->GetVelocity()) / MaxRunSpeed < Definition.MinSpeedRatio)
			{
				return TEXT("speed toward the window");
			}
			if (FVector::DotProduct(Forward, Obstacle->GetActorLocation() - Survivor->GetActorLocation()) < Definition.MinWindowDistance)
			{
				return TEXT("too close");
			}
		}
		return nullptr;
	}

	if (!IsPalletState(Obstacle, IsVault(Definition.Kind) ? TEXT("Fallen") : TEXT("Up")))
	{
		return TEXT("state");
	}
	if (Definition.Kind == EKind::PalletFast && !IsSprinting())
	{
		return TEXT("speed");
	}
	if (Definition.Kind == EKind::PulldownRunning)
	{
		// The survivor has run through below the pallet, or is about to, and pulls it down behind itself.
		const FVector Velocity = Survivor->GetVelocity();
		if (Velocity.Size2D() < MinMoveSpeed || FVector::DotProduct(Velocity.GetSafeNormal2D(), Forward) <= Definition.MinHeadingDot)
		{
			return TEXT("heading");
		}
	}
	return nullptr;
}

FTransform FDbdPlaytestInteraction::GetPathTransform(const FCandidate& Candidate, float Time) const
{
	const TArray<FTransform>& Samples = Candidate.Definition.UpdateClip->RootMotion;
	const float Position = FMath::Clamp(Time * Candidate.PlayRate * PathRate, 0.f, static_cast<float>(Samples.Num() - 1));
	const int32 Index = FMath::Min(FMath::FloorToInt(Position), Samples.Num() - 1);
	FTransform Root;
	Root.Blend(Samples[Index], Samples[FMath::Min(Index + 1, Samples.Num() - 1)], Position - Index);

	// Root motion is a movement of the mesh; the mesh sits turned below the actor.
	const FTransform Mesh = Survivor->GetMesh()->GetRelativeTransform();
	FTransform Result = Mesh.Inverse() * Root * Mesh * Candidate.Snap;
	Result.SetScale3D(Candidate.Snap.GetScale3D());
	if (Candidate.ReleaseTime > 0.f)
	{
		Result.AddToTranslation((Candidate.Shift + FVector(0.0, 0.0, Candidate.Rise)) * FMath::Min(Time / Candidate.ReleaseTime, 1.f));
	}
	return Result;
}

const TCHAR* FDbdPlaytestInteraction::BuildPath(const FDefinition& Definition, AActor* Obstacle, FCandidate& Out) const
{
	const USceneComponent* Component = Definition.Component.Get();
	const UCapsuleComponent* Capsule = Survivor->GetCapsuleComponent();
	const FVector Place = Component->GetComponentLocation();
	const float Length = Definition.UpdateClip->Montage->GetPlayLength();

	Out = FCandidate();
	Out.Definition = Definition;
	Out.Obstacle = Obstacle;
	Out.Snap = FTransform(FRotator(0.0, Component->GetComponentRotation().Yaw, 0.0), FVector(Place.X, Place.Y, GetFloorHeight() + StandingHalfHeight), Survivor->GetActorScale3D());
	Out.PlayRate = Definition.bScaleToTime && Definition.InteractionTime > 0.f ? Length / Definition.InteractionTime : 1.f;
	Out.Duration = Length / Out.PlayRate;

	const UWorld* World = Survivor->GetWorld();
	const FCollisionResponseParams Responses(Capsule->GetCollisionResponseToChannels());
	FCollisionQueryParams Params(SCENE_QUERY_STAT(PlaytestInteraction), false, Survivor.Get());
	FCollisionQueryParams WayParams = Params;
	WayParams.AddIgnoredActor(Obstacle);
	if (World->LineTraceTestByChannel(Survivor->GetActorLocation(), Out.Snap.GetLocation(), Capsule->GetCollisionObjectType(), WayParams, Responses))
	{
		return TEXT("way to the start blocked");
	}
	if (!IsVault(Definition.Kind))
	{
		return nullptr;
	}

	// The survivor gets its collision back at the first free place after the release fraction. The floor there may be higher than at the start,
	// up to the height from which the definition can be used.
	const UCharacterMovementComponent* Movement = Survivor->GetCharacterMovement();
	const FCollisionShape Shape = FCollisionShape::MakeCapsule(StandingRadius, StandingHalfHeight);
	const FVector MaxRise(0.0, 0.0, FMath::Max(Place.Z + Definition.MaxHeightDelta - GetFloorHeight(), 0.0));
	const FVector Feet(0.0, 0.0, StandingHalfHeight);
	// A round capsule touches a walkable slope at most this much above the floor below its centre. One that rests higher stands on an edge beside it,
	// such as the window sill.
	const double MaxEdgeHeight = StandingRadius * (1.0 / Movement->GetWalkableFloorZ() - 1.0);
	const FVector Forward = Out.Snap.GetRotation().GetForwardVector();
	const FVector Right = Out.Snap.GetRotation().GetRightVector();
	const auto FindRelease = [&](bool bStraight, float Reach)
	{
		for (float Time = Out.Duration * Definition.ReleaseFraction; Time <= Out.Duration + UE_KINDA_SMALL_NUMBER; Time += 1.f / PathRate)
		{
			FVector Location = GetPathTransform(Out, Time).GetLocation();
			const FVector Shift = Forward * Reach - (bStraight ? Right * FVector::DotProduct(Location - Out.Snap.GetLocation(), Right) : FVector::ZeroVector);
			Location += Shift;
			float Rise = 0.f;
			bool bFree = IsCapsuleFree(Location);
			FHitResult Rest, Below;
			if (!bFree && World->SweepSingleByChannel(Rest, Location + MaxRise, Location, FQuat::Identity, Capsule->GetCollisionObjectType(), Shape, Params, Responses)
				&& !Rest.bStartPenetrating && Movement->IsWalkable(Rest)
				&& World->LineTraceSingleByChannel(Below, Location + MaxRise - Feet, Location - Feet - FVector(0.0, 0.0, MaxEdgeHeight), Capsule->GetCollisionObjectType(), WayParams, Responses)
				&& Rest.Location.Z - StandingHalfHeight - Below.Location.Z <= MaxEdgeHeight)
			{
				Rise = static_cast<float>(Rest.Location.Z - Location.Z) + UCharacterMovementComponent::MIN_FLOOR_DIST;
				bFree = true;
			}
			if (bFree)
			{
				Out.ReleaseTime = Time;
				Out.Rise = Rise;
				Out.Shift = Shift;
				return true;
			}
		}
		return false;
	};
	// The root motion of the fast pallet vault ends with the capsule 1 cm inside the collider of the fallen pallet, and that of the slow window vault
	// 14 cm beside the line straight through the window, on which the definition stands.
	return FindRelease(false, 0.f) || FindRelease(false, MaxReach) || FindRelease(true, 0.f) || FindRelease(true, MaxReach) ? nullptr : TEXT("no free space behind");
}

bool FDbdPlaytestInteraction::FindCandidate(FCandidate& Out, TArray<FString>* OutReasons)
{
	if (Survivor.IsValid() && !Detector.IsValid())
	{
		Detector = FindDetector();
	}
	const UCapsuleComponent* Capsule = Detector.Get();
	if (!Survivor.IsValid() || !Capsule)
	{
		return false;
	}
	TArray<FOverlapResult> Overlaps;
	Survivor->GetWorld()->ComponentOverlapMulti(Overlaps, Capsule, Capsule->GetComponentLocation(), Capsule->GetComponentQuat(), FComponentQueryParams(SCENE_QUERY_STAT(PlaytestInteraction), Survivor.Get()));
	TSet<const UPrimitiveComponent*> Zones;
	TSet<AActor*> Obstacles;
	for (const FOverlapResult& Overlap : Overlaps)
	{
		AActor* Actor = Overlap.GetActor();
		if (Overlap.GetComponent() && (IsGameClass(Actor, TEXT("Window")) || IsGameClass(Actor, TEXT("Pallet"))))
		{
			Zones.Add(Overlap.GetComponent());
			Obstacles.Add(Actor);
			// Reads the definitions of an actor that is new to the world now: below, pointers into the map of definitions are held.
			FindDefinitions(Actor);
		}
	}

	// The definitions that start on one side of an obstacle. The running pull down leads away from the obstacle, all others across it.
	struct FSide
	{
		AActor* Obstacle;
		FVector Place; // from the obstacle
		double Distance;
		double Facing;
		TArray<const FDefinition*> Definitions;
	};
	TArray<FSide> Sides;
	const auto AddReason = [OutReasons](const AActor* Obstacle, const FDefinition& Definition, const TCHAR* Reason)
	{
		if (OutReasons)
		{
			OutReasons->Add(FString::Printf(TEXT("%s.%s: %s"), *Obstacle->GetName(), *GetNameSafe(Definition.Component.Get()), Reason));
		}
	};
	for (AActor* Obstacle : Obstacles)
	{
		for (const FDefinition& Definition : FindDefinitions(Obstacle))
		{
			if (!Zones.Contains(Definition.Zone.Get()))
			{
				continue;
			}
			if (const TCHAR* Objection = FindObjection(Definition, Obstacle))
			{
				AddReason(Obstacle, Definition, Objection);
				continue;
			}
			const FVector Forward = Definition.Component->GetForwardVector();
			const double Distance = FVector::Dist2D(Survivor->GetActorLocation(), Definition.Component->GetComponentLocation());
			const FVector Velocity = Survivor->GetVelocity();
			const FVector Heading = Velocity.Size2D() > MinMoveSpeed ? Velocity.GetSafeNormal2D() : Survivor->GetActorForwardVector();
			const double Facing = FVector::DotProduct(Heading, Forward);
			const FVector Place = Definition.Component->GetComponentLocation() - Obstacle->GetActorLocation();
			FSide* Side = Sides.FindByPredicate([Obstacle, &Place](const FSide& Other) { return Other.Obstacle == Obstacle && FVector::DotProduct(Other.Place.GetSafeNormal2D(), Place) > 0.0; });
			if (!Side)
			{
				Side = &Sides.Add_GetRef({ Obstacle, Place, Distance, Facing });
			}
			Side->Distance = FMath::Min(Side->Distance, Distance);
			Side->Facing = FMath::Max(Side->Facing, Facing);
			Side->Definitions.Add(&Definition);
		}
	}

	// The nearest side first; of two equally near ones (to 1 cm) the one the survivor heads across.
	Sides.Sort([](const FSide& A, const FSide& B)
	{
		const int64 DistanceA = FMath::RoundToInt64(A.Distance), DistanceB = FMath::RoundToInt64(B.Distance);
		return DistanceA != DistanceB ? DistanceA < DistanceB : A.Facing > B.Facing;
	});
	for (FSide& Side : Sides)
	{
		// The kinds are declared from the fastest to the slowest.
		Side.Definitions.Sort([](const FDefinition& A, const FDefinition& B) { return A.Kind < B.Kind; });
		for (const FDefinition* Definition : Side.Definitions)
		{
			const TCHAR* Objection = BuildPath(*Definition, Side.Obstacle, Out);
			AddReason(Side.Obstacle, *Definition, Objection ? Objection : TEXT("available"));
			if (!Objection)
			{
				return true;
			}
		}
	}
	return false;
}

// --- Action

double FDbdPlaytestInteraction::GetTime() const
{
	return Survivor->GetWorld()->GetTimeSeconds();
}

void FDbdPlaytestInteraction::Tick(const FInput& Input)
{
	if (!Survivor.IsValid())
	{
		return;
	}
	bSprintKey = Input.bSprinting;
	bStaggering = Input.bStaggering;

	for (int32 Index = FallingPallets.Num() - 1; Index >= 0; --Index)
	{
		if (GetTime() >= FallingPallets[Index].LandingTime)
		{
			LandPallet(FallingPallets[Index].Pallet.Get());
			FallingPallets.RemoveAt(Index);
		}
	}

	switch (Phase)
	{
	case EPhase::StandUp:
		if (!Survivor->bIsCrouched)
		{
			BeginSnap();
		}
		else if (GetTime() - PhaseStart > StandUpTime)
		{
			End(TEXT("no room to stand up"));
		}
		break;
	case EPhase::Snap: TickSnap(); break;
	case EPhase::Path: TickPath(); break;
	case EPhase::Released: TickReleased(); break;
	default: break;
	}
	if (IsActive())
	{
		PressTime = -1.0;
		UpdatePrompt(nullptr);
		return;
	}

	if (Input.bPressed)
	{
		PressTime = GetTime();
	}
	FCandidate Candidate;
	const bool bAvailable = FindCandidate(Candidate);
	if (bAvailable && PressTime >= 0.0 && GetTime() - PressTime <= PressMemory)
	{
		Begin(Candidate);
		UpdatePrompt(nullptr);
		return;
	}
	UpdatePrompt(bAvailable ? &Candidate : nullptr);
}

bool FDbdPlaytestInteraction::Interact()
{
	FCandidate Candidate;
	if (IsActive() || !FindCandidate(Candidate))
	{
		return false;
	}
	Begin(Candidate);
	return true;
}

void FDbdPlaytestInteraction::Begin(const FCandidate& Candidate)
{
	Active = Candidate;
	PressTime = -1.0;
	ReleasedAt = -1.0;
	ActionStart = PhaseStart = GetTime();
	if (Survivor->bIsCrouched)
	{
		Survivor->UnCrouch();
		Phase = EPhase::StandUp;
		return;
	}
	BeginSnap();
}

void FDbdPlaytestInteraction::BeginSnap()
{
	StartTransform = Survivor->GetActorTransform();
	StartSpeed = Survivor->GetVelocity().Size2D();
	PhaseStart = GetTime();
	Phase = EPhase::Snap;

	const FDefinition& Definition = Active.Definition;
	const float Distance = static_cast<float>(FVector::Dist2D(StartTransform.GetLocation(), Active.Snap.GetLocation()));
	SnapDuration = FMath::Clamp(Definition.SnapSpeed > 0.f ? Distance / Definition.SnapSpeed : Definition.SnapTime, MinSnapTime, MaxSnapTime);
	const double SpeedRatio = FVector::DotProduct(Active.Snap.GetRotation().GetForwardVector(), Survivor->GetVelocity()) / MaxRunSpeed;
	UE_LOG(LogDbdPlaytest, Log, TEXT("Playtest: %s %s.%s montage=%s time=%.2f snap=%.0f/%.2f release=%.2f rise=%.0f speedRatio=%.2f"), DescribeKind(Definition.Kind),
		*GetNameSafe(Active.Obstacle.Get()), *GetNameSafe(Definition.Component.Get()), *Definition.UpdateClip->Montage->GetName(), Active.Duration, Distance, SnapDuration,
		Active.ReleaseTime, Active.Rise, SpeedRatio);

	// Without a movement mode the movement component still advances the pose, but discards the montage's root motion and moves nothing.
	UCapsuleComponent* Capsule = Survivor->GetCapsuleComponent();
	SavedCollision = Capsule->GetCollisionEnabled();
	bMovementTaken = true;
	Capsule->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Survivor->GetCharacterMovement()->SetMovementMode(MOVE_None);
	PlayClip(Definition.EnterClip, 1.f);
}

void FDbdPlaytestInteraction::MoveSurvivor(const FTransform& Transform, const FVector& Velocity) const
{
	Survivor->SetActorLocationAndRotation(Transform.GetLocation(), Transform.GetRotation(), false, nullptr, ETeleportType::TeleportPhysics);
	// The locomotion animation below the montage reads the velocity.
	Survivor->GetCharacterMovement()->Velocity = Velocity;
	Survivor->GetCharacterMovement()->UpdateComponentVelocity();
}

void FDbdPlaytestInteraction::TickSnap()
{
	const double Alpha = (GetTime() - PhaseStart) / SnapDuration;
	FTransform Transform;
	Transform.Blend(StartTransform, Active.Snap, static_cast<float>(FMath::Min(Alpha, 1.0)));
	const FVector Way = Active.Snap.GetLocation() - StartTransform.GetLocation();
	MoveSurvivor(Transform, Way.GetSafeNormal2D() * FMath::Min(Way.Size2D() / SnapDuration, StartSpeed));
	if (Alpha >= 1.0)
	{
		BeginPath();
	}
}

void FDbdPlaytestInteraction::BeginPath()
{
	PhaseStart = GetTime();
	Phase = EPhase::Path;
	PlayClip(Active.Definition.UpdateClip, Active.PlayRate);
	if (!IsVault(Active.Definition.Kind))
	{
		// Nothing is crossed: the survivor stands or runs beside the pallet with its collision.
		ReleasedAt = 0.0;
		RestoreMovement();
		Phase = EPhase::Released;
		if (AActor* Pallet = Active.Obstacle.Get())
		{
			DropPallet(Pallet);
		}
	}
}

float FDbdPlaytestInteraction::PlayClip(const TSharedPtr<const FClip>& Clip, float Rate) const
{
	UAnimInstance* AnimInstance = Survivor->GetMesh()->GetAnimInstance();
	return AnimInstance && Clip.IsValid() ? AnimInstance->Montage_Play(Clip->Montage.Get(), Rate) : 0.f;
}

void FDbdPlaytestInteraction::TickPath()
{
	const float Time = static_cast<float>(GetTime() - PhaseStart);
	const FTransform Transform = GetPathTransform(Active, Time);
	const float DeltaTime = FMath::Max(Survivor->GetWorld()->GetDeltaSeconds(), UE_KINDA_SMALL_NUMBER);
	FVector Velocity = (Transform.GetLocation() - Survivor->GetActorLocation()) / DeltaTime;
	Velocity.Z = 0.0;
	MoveSurvivor(Transform, Velocity);

	if (Time >= Active.ReleaseTime && IsCapsuleFree(Transform.GetLocation()))
	{
		ReleasedAt = Time;
		RestoreMovement();
		Phase = EPhase::Released;
	}
	else if (Time >= Active.Duration)
	{
		RestoreMovement();
		FVector Spot = Transform.GetLocation();
		const bool bSpot = Survivor->GetWorld()->FindTeleportSpot(Survivor.Get(), Spot, Transform.Rotator());
		Survivor->SetActorLocation(bSpot ? Spot : StartTransform.GetLocation(), false, nullptr, ETeleportType::TeleportPhysics);
		UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest: interaction ended without free space, moved to the %s"), bSpot ? TEXT("nearest free place") : TEXT("start"));
		End(TEXT("no free space"));
	}
}

void FDbdPlaytestInteraction::TickReleased()
{
	const UAnimInstance* AnimInstance = Survivor->GetMesh()->GetAnimInstance();
	UAnimMontage* Montage = Active.Definition.UpdateClip->Montage.Get();
	const double Time = GetTime() - PhaseStart;
	// A vault ends with its montage, a pull down with its time. A montage that blends out is active, but no longer playing.
	const bool bRuns = IsVault(Active.Definition.Kind) ? AnimInstance && AnimInstance->Montage_IsPlaying(Montage) : Time < Active.Definition.InteractionTime;
	if (!bRuns || Time > Active.Duration + TimeLimitMargin)
	{
		End(TEXT("done"));
	}
}

void FDbdPlaytestInteraction::RestoreMovement()
{
	if (bMovementTaken && Survivor.IsValid())
	{
		Survivor->GetCapsuleComponent()->SetCollisionEnabled(SavedCollision);
		UCharacterMovementComponent* Movement = Survivor->GetCharacterMovement();
		FFindFloorResult Floor;
		Movement->FindFloor(Survivor->GetActorLocation(), Floor, false);
		Movement->SetMovementMode(Floor.IsWalkableFloor() ? MOVE_Walking : MOVE_Falling);
	}
	bMovementTaken = false;
}

void FDbdPlaytestInteraction::End(const TCHAR* Result)
{
	RestoreMovement();
	UE_LOG(LogDbdPlaytest, Log, TEXT("Playtest: interaction ended %s t=%.2f released=%.2f moved=%.0f mode=%s: %s"), *GetNameSafe(Active.Obstacle.Get()), GetTime() - ActionStart, ReleasedAt,
		FVector::Dist2D(Survivor->GetActorLocation(), Active.Snap.GetLocation()), *Survivor->GetCharacterMovement()->GetMovementName(), Result);
	Phase = EPhase::None;
	Active = FCandidate();
}

void FDbdPlaytestInteraction::Stop()
{
	RestoreMovement();
	Phase = EPhase::None;
	Active = FCandidate();
	if (Survivor.IsValid() && Survivor->GetWorld() && !Survivor->GetWorld()->bIsTearingDown)
	{
		for (const FFallingPallet& Falling : FallingPallets)
		{
			LandPallet(Falling.Pallet.Get());
		}
	}
	FallingPallets.Reset();
	if (PromptRoot.IsValid())
	{
		if (UGameViewportClient* Viewport = Survivor.IsValid() && Survivor->GetWorld() ? Survivor->GetWorld()->GetGameViewport() : nullptr)
		{
			Viewport->RemoveViewportWidgetContent(PromptRoot.ToSharedRef());
		}
	}
	PromptRoot.Reset();
	Prompt.Reset();
	Survivor.Reset();
}

// --- Pallet

// The pallet falls to the same side whoever pulls it. Its mesh plays the fall and stays down as soon as the variable of its anim instance is set.
void FDbdPlaytestInteraction::DropPallet(AActor* Pallet)
{
	const UClass* AnimClass = FindObject<UClass>(nullptr, TEXT("/Script/DBDAnimation.PalletAnimInstance"));
	const UAnimInstance* Animated = nullptr;
	TInlineComponentArray<USkeletalMeshComponent*> Meshes(Pallet);
	for (const USkeletalMeshComponent* Mesh : Meshes)
	{
		UAnimInstance* AnimInstance = Mesh->GetAnimInstance();
		const FBoolProperty* PulledDown = AnimInstance && AnimClass && AnimInstance->IsA(AnimClass) ? FindFProperty<FBoolProperty>(AnimInstance->GetClass(), TEXT("_isPulledDown")) : nullptr;
		if (PulledDown)
		{
			PulledDown->SetPropertyValue_InContainer(AnimInstance, true);
			Animated = AnimInstance;
		}
	}
	if (!Animated)
	{
		UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest: pallet %s has no animation of its fall"), *Pallet->GetName());
	}
	WritePalletState(Pallet, TEXT("Falling"));
	FallingPallets.Add({ Pallet, GetTime() + ReadNumber(Pallet, TEXT("_fallDuration")) });
}

void FDbdPlaytestInteraction::LandPallet(AActor* Pallet) const
{
	if (!Pallet)
	{
		return;
	}
	// The Blueprint's event switches the pallet's colliders, but only before the state is Fallen.
	if (UFunction* Event = Pallet->FindFunction(TEXT("BP_OnFallen")))
	{
		Pallet->ProcessEvent(Event, nullptr);
	}
	UPrimitiveComponent* Up = Cast<UPrimitiveComponent>(ReadObject(Pallet, TEXT("_upPalletCollider")));
	UPrimitiveComponent* Down = Cast<UPrimitiveComponent>(ReadObject(Pallet, TEXT("_downedPalletCollider")));
	if (Up && Up->IsCollisionEnabled())
	{
		Up->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	}
	if (Down && !Down->IsCollisionEnabled())
	{
		Down->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
	}
	WritePalletState(Pallet, TEXT("Fallen"));
	UE_LOG(LogDbdPlaytest, Log, TEXT("Playtest: pallet %s fallen, colliders up=%d down=%d"), *Pallet->GetName(), Up && Up->IsCollisionEnabled(), Down && Down->IsCollisionEnabled());
}

// --- Prompt and log

void FDbdPlaytestInteraction::AddPrompt()
{
	UGameViewportClient* Viewport = Survivor->GetWorld()->GetGameViewport();
	if (!Viewport)
	{
		return;
	}
	PromptRoot = SNew(SOverlay)
		.Visibility(EVisibility::HitTestInvisible)
		+ SOverlay::Slot()
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Bottom)
		.Padding(0.f, 0.f, 0.f, 160.f)
		[
			SAssignNew(Prompt, STextBlock)
			.Font(FCoreStyle::GetDefaultFontStyle("Regular", 36))
			.ColorAndOpacity(FLinearColor::White)
			.ShadowColorAndOpacity(FLinearColor::Black)
			.ShadowOffset(FVector2D(1.0, 1.0))
			.Visibility(EVisibility::Collapsed)
		];
	Viewport->AddViewportWidgetContent(PromptRoot.ToSharedRef());
}

void FDbdPlaytestInteraction::UpdatePrompt(const FCandidate* Candidate)
{
	const TCHAR* Text = !Candidate ? TEXT("") : IsVault(Candidate->Definition.Kind) ? TEXT("Space  Vault") : TEXT("Space  Pull Down");
	if (Prompt.IsValid())
	{
		Prompt->SetText(FText::FromString(Text));
		Prompt->SetVisibility(Candidate ? EVisibility::HitTestInvisible : EVisibility::Collapsed);
	}
	const FString Line = Candidate ? FString::Printf(TEXT("'%s' %s.%s"), Text, *GetNameSafe(Candidate->Obstacle.Get()), *GetNameSafe(Candidate->Definition.Component.Get())) : FString(TEXT("none"));
	if (Line != PromptLog)
	{
		PromptLog = Line;
		UE_LOG(LogDbdPlaytest, Verbose, TEXT("Playtest: prompt %s"), *Line);
	}
}

void FDbdPlaytestInteraction::LogDiagnostics()
{
	if (IsActive() || !Survivor.IsValid())
	{
		return;
	}
	FCandidate Candidate;
	TArray<FString> Reasons;
	FindCandidate(Candidate, &Reasons);
	if (!Reasons.IsEmpty())
	{
		UE_LOG(LogDbdPlaytest, Verbose, TEXT("Playtest: in range: %s"), *FString::Join(Reasons, TEXT("; ")));
	}
}
