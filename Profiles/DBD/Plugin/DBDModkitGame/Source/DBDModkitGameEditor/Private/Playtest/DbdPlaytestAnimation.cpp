#include "Playtest/DbdPlaytestAnimation.h"

#include "Animation/AnimClassInterface.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimNode_StateMachine.h"
#include "Animation/AnimationAsset.h"
#include "Animation/BlendSpace.h"
#include "Components/CapsuleComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Curves/CurveFloat.h"
#include "Engine/SkeletalMesh.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameplayTagContainer.h"
#include "Playtest/DbdPlaytestPlayerController.h"
#include "UObject/UnrealType.h"

namespace
{
	const TCHAR* const LocomotionLayerPath = TEXT("/Game/Characters/Campers/Common/AnimBP/AnimSubGraph/ABSub_Survivor00_Locomotion_Regular.ABSub_Survivor00_Locomotion_Regular_C");
	const FName SurvivorCollectionTag(TEXT("Semantics.Survivor.Male"));

	constexpr double IdleSpeedThreshold = 10.0;
	// The speed axes of the locomotion blend spaces are fractions of the run speed: run 1.0, walk 0.565 (226 cm/s), crouch 0.28 (113 cm/s).
	constexpr double RunSpeed = 400.0;
	constexpr double WalkSpeedFraction = 0.565;

	const FName FallMachineName(TEXT("Fall_SM"));

	const FGameplayTag* GetTag(const FProperty* Property, const void* Container)
	{
		const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
		return StructProperty && StructProperty->Struct == FGameplayTag::StaticStruct() ? StructProperty->ContainerPtrToValuePtr<FGameplayTag>(Container) : nullptr;
	}

	UObject* FindCollection(const UAnimInstance* AnimInstance)
	{
		const FArrayProperty* ArrayProperty = FindFProperty<FArrayProperty>(AnimInstance->GetClass(), TEXT("_taggedAnimCollections"));
		const FStructProperty* EntryProperty = ArrayProperty ? CastField<FStructProperty>(ArrayProperty->Inner) : nullptr;
		const FProperty* TagProperty = EntryProperty ? FindFProperty<FProperty>(EntryProperty->Struct, TEXT("Tag")) : nullptr;
		const FObjectPropertyBase* CollectionProperty = EntryProperty ? FindFProperty<FObjectPropertyBase>(EntryProperty->Struct, TEXT("AnimCollection")) : nullptr;
		if (!TagProperty || !CollectionProperty)
		{
			return nullptr;
		}
		FScriptArrayHelper Entries(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(AnimInstance));
		for (int32 Index = 0; Index < Entries.Num(); ++Index)
		{
			const FGameplayTag* Tag = GetTag(TagProperty, Entries.GetRawPtr(Index));
			if (Tag && Tag->GetTagName() == SurvivorCollectionTag)
			{
				if (const FSoftObjectProperty* SoftProperty = CastField<FSoftObjectProperty>(CollectionProperty))
				{
					return SoftProperty->GetPropertyValue_InContainer(Entries.GetRawPtr(Index)).LoadSynchronous();
				}
				return CollectionProperty->GetObjectPropertyValue_InContainer(Entries.GetRawPtr(Index));
			}
		}
		return nullptr;
	}

	// Collects tag -> clip of a collection and its parents; an entry of a collection wins over the same tag of its parent.
	void CollectClips(UObject* Collection, TMap<FName, UObject*>& OutClips)
	{
		TSet<UObject*> Visited;
		while (Collection && !Visited.Contains(Collection))
		{
			Visited.Add(Collection);
			for (const TCHAR* MapName : { TEXT("_taggedAnimSequences"), TEXT("_taggedAnimBlendspaces") })
			{
				const FMapProperty* MapProperty = FindFProperty<FMapProperty>(Collection->GetClass(), MapName);
				const FObjectPropertyBase* ValueProperty = MapProperty ? CastField<FObjectPropertyBase>(MapProperty->ValueProp) : nullptr;
				if (!ValueProperty)
				{
					continue;
				}
				FScriptMapHelper Map(MapProperty, MapProperty->ContainerPtrToValuePtr<void>(Collection));
				for (FScriptMapHelper::FIterator It(Map); It; ++It)
				{
					const FGameplayTag* Tag = reinterpret_cast<const FGameplayTag*>(Map.GetKeyPtr(It));
					UObject* Clip = ValueProperty->GetObjectPropertyValue(Map.GetValuePtr(It));
					if (Clip && !OutClips.Contains(Tag->GetTagName()))
					{
						OutClips.Add(Tag->GetTagName(), Clip);
					}
				}
			}
			const FObjectPropertyBase* ParentProperty = FindFProperty<FObjectPropertyBase>(Collection->GetClass(), TEXT("_parent"));
			Collection = ParentProperty ? ParentProperty->GetObjectPropertyValue_InContainer(Collection) : nullptr;
		}
	}

	UCurveFloat* GetCurve(const ACharacter* Survivor, const TCHAR* Name)
	{
		const FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(Survivor->GetClass(), Name);
		return Property ? Cast<UCurveFloat>(Property->GetObjectPropertyValue_InContainer(Survivor)) : nullptr;
	}

	double GetMinFallHeight(const ACharacter* Survivor)
	{
		const FFloatProperty* Property = FindFProperty<FFloatProperty>(Survivor->GetClass(), TEXT("MinFallHeight"));
		return Property ? Property->GetPropertyValue_InContainer(Survivor) : 0.0;
	}

	// Playing time of the blend space in this variable at a speed; its samples differ in length.
	double GetBlendSpaceLength(const UAnimInstance* AnimInstance, const TCHAR* Name, double Speed)
	{
		const FObjectPropertyBase* Property = FindFProperty<FObjectPropertyBase>(AnimInstance->GetClass(), Name);
		const UBlendSpace* BlendSpace = Property ? Cast<UBlendSpace>(Property->GetObjectPropertyValue_InContainer(AnimInstance)) : nullptr;
		TArray<FBlendSampleData> Samples;
		int32 TriangulationIndex = INDEX_NONE;
		return BlendSpace && BlendSpace->GetSamplesFromBlendInput(FVector(Speed, 0.0, 0.0), Samples, TriangulationIndex, true)
			? BlendSpace->GetAnimationLengthFromSampleData(Samples) : 0.0;
	}

	double GetCrossfade(const FBakedAnimationStateMachine& Machine, FName From, FName To)
	{
		for (const FAnimationTransitionBetweenStates& Transition : Machine.Transitions)
		{
			if (Machine.States.IsValidIndex(Transition.PreviousState) && Machine.States[Transition.PreviousState].StateName == From
				&& Machine.States.IsValidIndex(Transition.NextState) && Machine.States[Transition.NextState].StateName == To)
			{
				return Transition.CrossfadeDuration;
			}
		}
		return 0.0;
	}

	FString DescribeStateMachines(UAnimInstance* AnimInstance)
	{
		TArray<FString> States;
		if (const IAnimClassInterface* AnimClass = IAnimClassInterface::GetFromClass(AnimInstance->GetClass()))
		{
			for (int32 Index = 0; Index < AnimClass->GetBakedStateMachines().Num(); ++Index)
			{
				const FBakedAnimationStateMachine& Machine = AnimClass->GetBakedStateMachines()[Index];
				const FAnimNode_StateMachine* Node = AnimInstance->GetStateMachineInstanceFromName(Machine.MachineName);
				States.Add(FString::Printf(TEXT("%s:%s"), *Machine.MachineName.ToString(), Node ? *Node->GetCurrentStateName().ToString() : TEXT("none")));
			}
		}
		return FString::Join(States, TEXT(" "));
	}
}

void FDbdPlaytestAnimation::Start(ACharacter* Survivor)
{
	Properties.Reset();
	InstancesWithClips.Reset();
	bFalling = false;
	bInAir = false;
	StaggerDuration = 0.0;
	StaggerTimeLeft = 0.0;
	LayerClass = LoadClass<UAnimInstance>(nullptr, LocomotionLayerPath);
	if (!LayerClass.IsValid())
	{
		UE_LOG(LogDbdPlaytest, Error, TEXT("Playtest: locomotion layer %s not found"), LocomotionLayerPath);
	}
	Tick(Survivor);
}

void FDbdPlaytestAnimation::Tick(ACharacter* Survivor)
{
	USkeletalMeshComponent* Mesh = Survivor->GetMesh();
	UAnimInstance* MainInstance = Mesh ? Mesh->GetAnimInstance() : nullptr;
	UClass* Layer = LayerClass.Get();
	if (!MainInstance || !Layer)
	{
		return;
	}

	UAnimInstance* LayerInstance = Mesh->GetLinkedAnimLayerInstanceByClass(Layer);
	if (!LayerInstance)
	{
		Mesh->LinkAnimClassLayers(Layer);
		LayerInstance = Mesh->GetLinkedAnimLayerInstanceByClass(Layer);
		UE_LOG(LogDbdPlaytest, Log, TEXT("Playtest: locomotion layer %s on %s: %s"), *Layer->GetName(), *GetNameSafe(MainInstance->GetClass()), LayerInstance ? TEXT("linked") : TEXT("not linked"));
	}

	for (auto It = InstancesWithClips.CreateIterator(); It; ++It)
	{
		if (!It->IsValid())
		{
			It.RemoveCurrent();
		}
	}
	Mesh->ForEachAnimInstance([this](UAnimInstance* AnimInstance)
	{
		if (AnimInstance && !InstancesWithClips.Contains(AnimInstance) && FindCollection(AnimInstance))
		{
			AssignClips(AnimInstance);
			InstancesWithClips.Add(AnimInstance);
		}
	});

	UpdateFall(Survivor);
	const FAnimState State = MakeState(Survivor);
	Mesh->ForEachAnimInstance([this, Survivor, &State](UAnimInstance* AnimInstance)
	{
		WriteState(Survivor, AnimInstance, State);
		WriteFallRules(AnimInstance, State);
	});
}

void FDbdPlaytestAnimation::UpdateFall(const ACharacter* Survivor)
{
	const UCharacterMovementComponent* Movement = Survivor->GetCharacterMovement();
	const double FeetZ = Movement->GetActorFeetLocation().Z;
	const bool bWasFalling = bFalling;
	bFalling = Movement->IsFalling();
	StaggerTimeLeft = FMath::Max(0.0, StaggerTimeLeft - Survivor->GetWorld()->GetDeltaSeconds());

	if (bFalling)
	{
		FallApexZ = bWasFalling ? FMath::Max(FallApexZ, FeetZ) : FeetZ;
		if (!bInAir)
		{
			// A fall counts from its start when no floor is near enough to end it before MinFallHeight. Steps, bumps and the release of a movement
			// close above the ground stay invisible to the graphs.
			const double HeightLeft = GetMinFallHeight(Survivor) - (FallApexZ - FeetZ);
			FFindFloorResult Floor;
			if (HeightLeft > 0.0)
			{
				Movement->ComputeFloorDist(Movement->UpdatedComponent->GetComponentLocation(), HeightLeft, HeightLeft, Floor, Survivor->GetCapsuleComponent()->GetScaledCapsuleRadius());
			}
			bInAir = !Floor.IsWalkableFloor();
			if (bInAir)
			{
				StaggerTimeLeft = 0.0;
			}
		}
	}
	else if (bWasFalling)
	{
		bInAir = false;
		const UCurveFloat* Curve = GetCurve(Survivor, TEXT("DropStaggerDuration"));
		const double Height = FallApexZ - FeetZ;
		const double Duration = Curve ? Curve->GetFloatValue(Height) : 0.0;
		if (Duration > StaggerTimeLeft)
		{
			StaggerDuration = Duration;
			StaggerTimeLeft = Duration;
		}
		UE_LOG(LogDbdPlaytest, Verbose, TEXT("Playtest: landed after %.1f cm, stagger %.2f s"), Height, StaggerTimeLeft);
	}
}

void FDbdPlaytestAnimation::LimitMoveSpeed(ACharacter* Survivor) const
{
	// The curve's time axis is the elapsed fraction of the stagger, its value the fraction of the normal speed.
	const UCurveFloat* Curve = StaggerTimeLeft > 0.0 ? GetCurve(Survivor, TEXT("DropStaggerMaxSpeed")) : nullptr;
	const float Scale = Curve ? FMath::Clamp(Curve->GetFloatValue(1.0 - StaggerTimeLeft / StaggerDuration), 0.f, 1.f) : 1.f;
	UCharacterMovementComponent* Movement = Survivor->GetCharacterMovement();
	Movement->MaxWalkSpeed *= Scale;
	Movement->MaxWalkSpeedCrouched = CastChecked<UCharacterMovementComponent>(Movement->GetArchetype())->MaxWalkSpeedCrouched * Scale;
}

void FDbdPlaytestAnimation::AssignClips(UAnimInstance* AnimInstance)
{
	TMap<FName, UObject*> Clips;
	UObject* Collection = FindCollection(AnimInstance);
	CollectClips(Collection, Clips);

	// Every clip variable has a companion variable that holds its tag: _asStandIdle and _asStandIdleTag.
	int32 Assigned = 0;
	TArray<FString> Missing;
	for (TFieldIterator<FProperty> It(AnimInstance->GetClass()); It; ++It)
	{
		const FGameplayTag* Tag = GetTag(*It, AnimInstance);
		FString ClipName = It->GetName();
		if (!Tag || !(ClipName.RemoveFromEnd(TEXT("Tag")) || ClipName.RemoveFromEnd(TEXT("Flag"))))
		{
			continue;
		}
		FObjectPropertyBase* ClipProperty = FindFProperty<FObjectPropertyBase>(AnimInstance->GetClass(), *ClipName);
		if (!ClipProperty)
		{
			ClipProperty = FindFProperty<FObjectPropertyBase>(AnimInstance->GetClass(), *(ClipName + TEXT("Animation")));
		}
		if (!ClipProperty)
		{
			continue;
		}
		UObject* const* Clip = Clips.Find(Tag->GetTagName());
		if (Clip && (*Clip)->IsA(ClipProperty->PropertyClass))
		{
			ClipProperty->SetObjectPropertyValue_InContainer(AnimInstance, *Clip);
			++Assigned;
		}
		else
		{
			Missing.Add(FString::Printf(TEXT("%s (%s%s)"), *ClipProperty->GetName(), *Tag->ToString(), Clip ? TEXT(", other class") : TEXT("")));
		}
	}
	UE_LOG(LogDbdPlaytest, Log, TEXT("Playtest: %s: collection %s, %d tags; %d clips assigned, missing: %s"),
		*AnimInstance->GetClass()->GetName(), *GetPathNameSafe(Collection), Clips.Num(), Assigned, Missing.IsEmpty() ? TEXT("none") : *FString::Join(Missing, TEXT(", ")));
}

FDbdPlaytestAnimation::FAnimState FDbdPlaytestAnimation::MakeState(const ACharacter* Survivor) const
{
	const FVector Velocity = Survivor->GetVelocity();
	FAnimState State;
	State.Speed = Velocity.Size2D();
	State.bIdle = State.Speed < IdleSpeedThreshold;
	State.bCrouched = Survivor->bIsCrouched;
	State.bInAir = bInAir;
	State.WalkAnimSpeed = State.bIdle ? 0.0 : State.Speed / RunSpeed;
	State.Direction = State.bIdle ? 0.0 : FRotator::NormalizeAxis(Velocity.Rotation().Yaw - Survivor->GetActorRotation().Yaw);
	return State;
}

void FDbdPlaytestAnimation::WriteState(ACharacter* Survivor, UAnimInstance* AnimInstance, const FAnimState& State)
{
	WriteObject(AnimInstance, TEXT("_owningSurvivor"), Survivor);
	WriteObject(AnimInstance, TEXT("_owningPlayer"), Survivor);

	// Main graph.
	WriteNumber(AnimInstance, TEXT("MaxSpeed"), Survivor->GetCharacterMovement()->GetMaxSpeed());
	WriteBool(AnimInstance, TEXT("isCrouched"), State.bCrouched);
	WriteBool(AnimInstance, TEXT("InAir"), State.bInAir);
	WriteNumber(AnimInstance, TEXT("DropStaggerTimeLeft"), StaggerTimeLeft);
	WriteBool(AnimInstance, TEXT("Idle"), State.bIdle);
	WriteBool(AnimInstance, TEXT("_isMale"), true);

	// Movement values of the locomotion layer.
	WriteNumber(AnimInstance, TEXT("_walkAnimSpeed"), State.WalkAnimSpeed);
	WriteNumber(AnimInstance, TEXT("_strafingSpeed"), State.WalkAnimSpeed);
	WriteNumber(AnimInstance, TEXT("_direction"), State.Direction);
	// The standing blend space clamps its speed axis at the walk speed; slower movement plays the walk clip at a lower rate.
	WriteNumber(AnimInstance, TEXT("_locomotionPlayrate"), State.bIdle ? 1.0 : FMath::Min(State.WalkAnimSpeed / WalkSpeedFraction, 1.0));
	WriteBool(AnimInstance, TEXT("_isIdle"), State.bIdle);
	WriteBool(AnimInstance, TEXT("_isRunning"), !State.bIdle && !State.bCrouched);
	WriteBool(AnimInstance, TEXT("_isCrouching"), State.bCrouched);
	WriteBool(AnimInstance, TEXT("_isHealthy"), true);

	// Transition rules of the locomotion layer's state machine. A healthy survivor on foot always leaves the main conduit toward locomotion;
	// the rules not written here (crawl, dead, look-at) keep their default false.
	WriteBool(AnimInstance, TEXT("_mainConduitToConduitToLocomotionRule"), true);
	WriteBool(AnimInstance, TEXT("_conduitToLocomotionToCrouchRule"), State.bCrouched);
	WriteBool(AnimInstance, TEXT("_conduitToLocomotionToWalkRunRule"), !State.bCrouched && !State.bIdle);
	WriteBool(AnimInstance, TEXT("_conduitToLocomotionToStandIdle"), !State.bCrouched && State.bIdle);
}

// The fall graph's state machine: Base -> Walk2Fall -> Fall while in the air, then LandSoft -> Base without a stagger, or
// FallToLand -> LandHard -> LandHardOut -> Base with one. The transitions without a rule here follow from the clip's remaining time.
void FDbdPlaytestAnimation::WriteFallRules(UAnimInstance* AnimInstance, const FAnimState& State)
{
	const FAnimNode_StateMachine* Node = AnimInstance->GetStateMachineInstanceFromName(FallMachineName);
	const IAnimClassInterface* AnimClass = Node ? IAnimClassInterface::GetFromClass(AnimInstance->GetClass()) : nullptr;
	const FBakedAnimationStateMachine* Machine = AnimClass ? AnimClass->GetBakedStateMachines().FindByPredicate(
		[](const FBakedAnimationStateMachine& Candidate) { return Candidate.MachineName == FallMachineName; }) : nullptr;
	if (!Machine)
	{
		return;
	}
	const FName Current = Node->GetCurrentStateName();
	const double Elapsed = Node->GetCurrentStateElapsedTime();

	const bool bStaggered = StaggerTimeLeft > 0.0;
	WriteBool(AnimInstance, TEXT("_walkToFallToFallToLandRule"), !State.bInAir && bStaggered);
	WriteBool(AnimInstance, TEXT("_fallToFallToLandRule"), !State.bInAir && bStaggered);
	WriteBool(AnimInstance, TEXT("_walkToFallToLandSoftRule"), !State.bInAir && !bStaggered);
	WriteBool(AnimInstance, TEXT("_fallToLandSoftRule"), !State.bInAir && !bStaggered);

	const double LandLength = GetBlendSpaceLength(AnimInstance, TEXT("_bsLand"), State.WalkAnimSpeed);
	WriteBool(AnimInstance, TEXT("_landSoftToBaseRule"), State.bInAir
		|| (Current == TEXT("LandSoft") && Elapsed >= LandLength - GetCrossfade(*Machine, TEXT("LandSoft"), TEXT("Base"))));

	// Standing up starts when its clip fits into the rest of the stagger, but not before the impact pose is fully blended in.
	const bool bStandUp = StaggerTimeLeft <= GetBlendSpaceLength(AnimInstance, TEXT("_bsHardLandOut"), State.WalkAnimSpeed);
	WriteBool(AnimInstance, TEXT("_fallToLandToLandHardOutRule"), bStandUp && Current == TEXT("FallToLand")
		&& Elapsed >= GetCrossfade(*Machine, TEXT("Fall"), TEXT("FallToLand")));
	WriteBool(AnimInstance, TEXT("_landHardToLandHardOutRule"), bStandUp);
}

FProperty* FDbdPlaytestAnimation::FindProperty(const UClass* Class, FName Name)
{
	TMap<FName, FProperty*>& ClassProperties = Properties.FindOrAdd(Class);
	if (FProperty** Found = ClassProperties.Find(Name))
	{
		return *Found;
	}
	return ClassProperties.Add(Name, FindFProperty<FProperty>(Class, Name));
}

void FDbdPlaytestAnimation::WriteNumber(UAnimInstance* AnimInstance, FName Name, double Value)
{
	FProperty* Property = FindProperty(AnimInstance->GetClass(), Name);
	if (FFloatProperty* FloatProperty = CastField<FFloatProperty>(Property))
	{
		FloatProperty->SetPropertyValue_InContainer(AnimInstance, static_cast<float>(Value));
	}
	else if (FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(Property))
	{
		DoubleProperty->SetPropertyValue_InContainer(AnimInstance, Value);
	}
}

void FDbdPlaytestAnimation::WriteBool(UAnimInstance* AnimInstance, FName Name, bool bValue)
{
	if (FBoolProperty* Property = CastField<FBoolProperty>(FindProperty(AnimInstance->GetClass(), Name)))
	{
		Property->SetPropertyValue_InContainer(AnimInstance, bValue);
	}
}

void FDbdPlaytestAnimation::WriteObject(UAnimInstance* AnimInstance, FName Name, UObject* Value)
{
	FObjectPropertyBase* Property = CastField<FObjectPropertyBase>(FindProperty(AnimInstance->GetClass(), Name));
	if (Property && Value->IsA(Property->PropertyClass))
	{
		Property->SetObjectPropertyValue_InContainer(AnimInstance, Value);
	}
}

void FDbdPlaytestAnimation::LogDiagnostics(ACharacter* Survivor)
{
	USkeletalMeshComponent* Mesh = Survivor->GetMesh();
	UAnimInstance* LayerInstance = Mesh && LayerClass.IsValid() ? Mesh->GetLinkedAnimLayerInstanceByClass(LayerClass.Get()) : nullptr;
	const FAnimState State = MakeState(Survivor);

	// Sum over all bones of the rotation away from the reference pose, in degrees; close to 0 while the body is in the reference pose.
	double TotalOffset = 0.0;
	const FReferenceSkeleton* RefSkeleton = Mesh && Mesh->GetSkeletalMeshAsset() ? &Mesh->GetSkeletalMeshAsset()->GetRefSkeleton() : nullptr;
	double MaxOffset = 0.0;
	FName MaxBone;
	if (RefSkeleton)
	{
		const TArray<FTransform> Local = Mesh->GetBoneSpaceTransforms();
		for (int32 Index = 1; Index < FMath::Min(Local.Num(), RefSkeleton->GetRawBoneNum()); ++Index)
		{
			const double Angle = FMath::RadiansToDegrees(Local[Index].GetRotation().AngularDistance(RefSkeleton->GetRefBonePose()[Index].GetRotation()));
			TotalOffset += Angle;
			if (Angle > MaxOffset)
			{
				MaxOffset = Angle;
				MaxBone = RefSkeleton->GetBoneName(Index);
			}
		}
	}
	UE_LOG(LogDbdPlaytest, Verbose, TEXT("Playtest: speed=%.1f animSpeed=%.3f direction=%.1f idle=%d crouched=%d layer=%s states=[%s] refPoseOffset=%.0f max=%.1f (%s)"),
		State.Speed, State.WalkAnimSpeed, State.Direction, State.bIdle, State.bCrouched, *GetNameSafe(LayerInstance),
		LayerInstance ? *DescribeStateMachines(LayerInstance) : TEXT(""), TotalOffset, MaxOffset, *MaxBone.ToString());
}
