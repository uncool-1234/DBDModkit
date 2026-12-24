#include "Playtest/DbdPlaytestPlayerController.h"

#include "Animation/AnimInstance.h"
#include "Camera/CameraComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/SpringArmComponent.h"
#include "InputCoreTypes.h"
#include "Math/RotationMatrix.h"
#include "UObject/UnrealType.h"

DEFINE_LOG_CATEGORY(LogDbdPlaytest);

namespace
{
	constexpr float MouseScale = 0.5f;
	constexpr float IdleSpeedThreshold = 10.f;
	constexpr int32 AnimVariableCount = 7;
	const TCHAR* const PartComponentPrefix = TEXT("PlaytestPart_");
	const TCHAR* const SurvivorPartMeshes[] =
	{
		TEXT("/S01/ArtAssets/Models/Heads/SKM_DF_Head00.SKM_DF_Head00"),
		TEXT("/S01/ArtAssets/Models/Torsos/SKM_DF_Torso01.SKM_DF_Torso01"),
		TEXT("/S01/ArtAssets/Models/Legs/SKM_DF_Leg01.SKM_DF_Leg01"),
	};

	bool IsNumericProperty(const FProperty* Property)
	{
		return Property && (CastField<FFloatProperty>(Property) || CastField<FDoubleProperty>(Property));
	}

	bool IsBoolProperty(const FProperty* Property)
	{
		return Property && CastField<FBoolProperty>(Property);
	}

	bool IsObjectProperty(const FProperty* Property)
	{
		return Property && CastField<FObjectPropertyBase>(Property);
	}

	void SetNumericProperty(FProperty* Property, UObject* Container, double Value)
	{
		if (FFloatProperty* FloatProperty = CastField<FFloatProperty>(Property))
		{
			FloatProperty->SetPropertyValue_InContainer(Container, static_cast<float>(Value));
		}
		else if (FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(Property))
		{
			DoubleProperty->SetPropertyValue_InContainer(Container, Value);
		}
	}

	double GetNumericProperty(FProperty* Property, UObject* Container)
	{
		if (FFloatProperty* FloatProperty = CastField<FFloatProperty>(Property))
		{
			return *FloatProperty->ContainerPtrToValuePtr<float>(Container);
		}
		if (FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(Property))
		{
			return *DoubleProperty->ContainerPtrToValuePtr<double>(Container);
		}
		return 0.0;
	}

	void SetBoolProperty(FProperty* Property, UObject* Container, bool bValue)
	{
		if (FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property))
		{
			BoolProperty->SetPropertyValue_InContainer(Container, bValue);
		}
	}
}

void ADbdPlaytestPlayerController::OnPossess(APawn* InPawn)
{
	Super::OnPossess(InPawn);

	ACharacter* Survivor = Cast<ACharacter>(InPawn);
	if (!Survivor)
	{
		return;
	}

	if (USpringArmComponent* SpringArm = Survivor->FindComponentByClass<USpringArmComponent>())
	{
		SpringArm->bUsePawnControlRotation = true;
	}
	if (UCameraComponent* Camera = Survivor->FindComponentByClass<UCameraComponent>())
	{
		Camera->bUsePawnControlRotation = false;
	}

	// The anim instance's multithreaded update reads the variables written in PlayerTick, so this controller ticks before the mesh.
	USkeletalMeshComponent* Mesh = Survivor->GetMesh();
	Mesh->PrimaryComponentTick.AddPrerequisite(this, PrimaryActorTick);

	// The survivor's mesh has no visible geometry, so a tick option that depends on it being rendered would freeze the pose of the parts.
	Mesh->VisibilityBasedAnimTickOption = EVisibilityBasedAnimTickOption::AlwaysTickPoseAndRefreshBones;
	const int32 Parts = AttachSurvivorParts(Survivor);
	UE_LOG(LogDbdPlaytest, Log, TEXT("Playtest: %d/%d survivor parts attached"), Parts, UE_ARRAY_COUNT(SurvivorPartMeshes));

	ResolvedAnimClass.Reset();
	bWarnedNoAnimInstance = false;
	if (UAnimInstance* AnimInstance = Mesh->GetAnimInstance())
	{
		ResolveAnimProperties(Survivor, AnimInstance);
	}
}

int32 ADbdPlaytestPlayerController::AttachSurvivorParts(ACharacter* Survivor)
{
	TInlineComponentArray<USkeletalMeshComponent*> Existing(Survivor);
	for (const USkeletalMeshComponent* Component : Existing)
	{
		if (Component->GetName().StartsWith(PartComponentPrefix))
		{
			return 0;
		}
	}

	USkeletalMeshComponent* Leader = Survivor->GetMesh();
	int32 Attached = 0;
	for (const TCHAR* Path : SurvivorPartMeshes)
	{
		USkeletalMesh* PartMesh = LoadObject<USkeletalMesh>(nullptr, Path);
		if (!PartMesh)
		{
			UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest: survivor part %s not found"), Path);
			continue;
		}
		USkeletalMeshComponent* Part = NewObject<USkeletalMeshComponent>(Survivor, FName(FString(PartComponentPrefix) + PartMesh->GetName()));
		Part->SetSkeletalMeshAsset(PartMesh);
		Part->SetupAttachment(Leader);
		Part->RegisterComponent();
		Part->SetLeaderPoseComponent(Leader);
		++Attached;
	}
	return Attached;
}

void ADbdPlaytestPlayerController::UpdateRotation(float DeltaTime)
{
	// The engine applies and clears RotationInput inside PlayerTick, after this frame's input was read; mouse look must be added here.
	float DeltaX = 0.f, DeltaY = 0.f;
	GetInputMouseDelta(DeltaX, DeltaY);
	RotationInput.Yaw += DeltaX * MouseScale;
	RotationInput.Pitch += DeltaY * MouseScale;
	Super::UpdateRotation(DeltaTime);
}

void ADbdPlaytestPlayerController::PlayerTick(float DeltaTime)
{
	Super::PlayerTick(DeltaTime);

	ACharacter* Survivor = Cast<ACharacter>(GetPawn());
	if (!Survivor)
	{
		return;
	}

	ApplyInput(Survivor);

	USkeletalMeshComponent* Mesh = Survivor->GetMesh();
	UAnimInstance* AnimInstance = Mesh ? Mesh->GetAnimInstance() : nullptr;
	if (!AnimInstance)
	{
		if (!bWarnedNoAnimInstance)
		{
			bWarnedNoAnimInstance = true;
			UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest: %s mesh has no anim instance, animation variables are not written"), *GetNameSafe(Survivor));
		}
		return;
	}

	if (ResolvedAnimClass.Get() != AnimInstance->GetClass())
	{
		ResolveAnimProperties(Survivor, AnimInstance);
	}

	FeedAnimProperties(Survivor, AnimInstance);
	LogDiagnostics(Survivor, AnimInstance);
}

void ADbdPlaytestPlayerController::ResolveAnimProperties(ACharacter* Survivor, UAnimInstance* AnimInstance)
{
	UClass* AnimClass = AnimInstance->GetClass();
	ResolvedAnimClass = AnimClass;

	TArray<FString> Missing;
	int32 Found = 0;
	auto Resolve = [&](FProperty*& Property, const TCHAR* Name)
	{
		Property = FindFProperty<FProperty>(AnimClass, Name);
		if (Property)
		{
			++Found;
		}
		else
		{
			Missing.Add(Name);
		}
	};
	Resolve(MaxSpeedProperty, TEXT("MaxSpeed"));
	Resolve(IsCrouchedProperty, TEXT("isCrouched"));
	Resolve(InAirProperty, TEXT("InAir"));
	Resolve(IdleProperty, TEXT("Idle"));
	Resolve(OwningSurvivorProperty, TEXT("_owningSurvivor"));
	Resolve(OwningPlayerProperty, TEXT("_owningPlayer"));
	Resolve(WalkAnimSpeedProperty, TEXT("_walkAnimSpeed"));

	auto CheckType = [](FProperty*& Property, bool bExpected, const TCHAR* Name)
	{
		if (Property && !bExpected)
		{
			UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest: %s has an unexpected type, not written"), Name);
			Property = nullptr;
		}
	};
	CheckType(MaxSpeedProperty, IsNumericProperty(MaxSpeedProperty), TEXT("MaxSpeed"));
	CheckType(IsCrouchedProperty, IsBoolProperty(IsCrouchedProperty), TEXT("isCrouched"));
	CheckType(InAirProperty, IsBoolProperty(InAirProperty), TEXT("InAir"));
	CheckType(IdleProperty, IsBoolProperty(IdleProperty), TEXT("Idle"));
	CheckType(OwningSurvivorProperty, IsObjectProperty(OwningSurvivorProperty), TEXT("_owningSurvivor"));
	CheckType(OwningPlayerProperty, IsObjectProperty(OwningPlayerProperty), TEXT("_owningPlayer"));
	CheckType(WalkAnimSpeedProperty, IsNumericProperty(WalkAnimSpeedProperty), TEXT("_walkAnimSpeed"));

	const USkeletalMeshComponent* Mesh = Survivor->GetMesh();
	UE_LOG(LogDbdPlaytest, Log, TEXT("Playtest: possessed %s mesh=%s anim=%s vars=%d/%d missing=%s"),
		*GetNameSafe(Survivor->GetClass()), Mesh ? *GetPathNameSafe(Mesh->GetSkeletalMeshAsset()) : TEXT("none"),
		*GetPathNameSafe(AnimClass), Found, AnimVariableCount, Missing.IsEmpty() ? TEXT("none") : *FString::Join(Missing, TEXT(",")));
}

void ADbdPlaytestPlayerController::ApplyInput(ACharacter* Survivor)
{
	const float Forward = (IsInputKeyDown(EKeys::W) ? 1.f : 0.f) - (IsInputKeyDown(EKeys::S) ? 1.f : 0.f);
	const float Right = (IsInputKeyDown(EKeys::D) ? 1.f : 0.f) - (IsInputKeyDown(EKeys::A) ? 1.f : 0.f);
	const FRotationMatrix YawMatrix(FRotator(0.f, GetControlRotation().Yaw, 0.f));
	if (Forward != 0.f)
	{
		Survivor->AddMovementInput(YawMatrix.GetUnitAxis(EAxis::X), Forward);
	}
	if (Right != 0.f)
	{
		Survivor->AddMovementInput(YawMatrix.GetUnitAxis(EAxis::Y), Right);
	}

	if (WasInputKeyJustPressed(EKeys::C))
	{
		if (Survivor->bIsCrouched)
		{
			Survivor->UnCrouch();
		}
		else
		{
			Survivor->GetCharacterMovement()->GetNavAgentPropertiesRef().bCanCrouch = true;
			Survivor->Crouch();
		}
	}
}

void ADbdPlaytestPlayerController::FeedAnimProperties(ACharacter* Survivor, UAnimInstance* AnimInstance)
{
	UCharacterMovementComponent* Movement = Survivor->GetCharacterMovement();
	SetNumericProperty(MaxSpeedProperty, AnimInstance, Movement->GetMaxSpeed());
	SetBoolProperty(IsCrouchedProperty, AnimInstance, Survivor->bIsCrouched);
	SetBoolProperty(InAirProperty, AnimInstance, Movement->IsFalling());
	SetBoolProperty(IdleProperty, AnimInstance, Survivor->GetVelocity().Size2D() < IdleSpeedThreshold);

	if (FObjectPropertyBase* SurvivorProperty = CastField<FObjectPropertyBase>(OwningSurvivorProperty))
	{
		if (Survivor->IsA(SurvivorProperty->PropertyClass))
		{
			SurvivorProperty->SetObjectPropertyValue_InContainer(AnimInstance, Survivor);
		}
	}
	if (FObjectPropertyBase* PlayerProperty = CastField<FObjectPropertyBase>(OwningPlayerProperty))
	{
		if (Survivor->IsA(PlayerProperty->PropertyClass))
		{
			PlayerProperty->SetObjectPropertyValue_InContainer(AnimInstance, Survivor);
		}
	}
}

void ADbdPlaytestPlayerController::LogDiagnostics(ACharacter* Survivor, UAnimInstance* AnimInstance)
{
	UWorld* World = GetWorld();
	if (!World || World->GetTimeSeconds() < NextDiagnosticsTime)
	{
		return;
	}
	NextDiagnosticsTime = World->GetTimeSeconds() + 1.0;

	UCharacterMovementComponent* Movement = Survivor->GetCharacterMovement();
	const float Speed2D = Survivor->GetVelocity().Size2D();
	const FString WalkAnimSpeed = WalkAnimSpeedProperty ? FString::SanitizeFloat(GetNumericProperty(WalkAnimSpeedProperty, AnimInstance)) : TEXT("n/a");
	const FString Mode = StaticEnum<EMovementMode>()->GetNameStringByValue(static_cast<int64>(Movement->MovementMode));
	UE_LOG(LogDbdPlaytest, Verbose, TEXT("Playtest: speed2D=%.1f MaxSpeed=%.1f Idle=%s InAir=%s isCrouched=%s walkAnimSpeed=%s mode=%s"),
		Speed2D, Movement->GetMaxSpeed(), Speed2D < IdleSpeedThreshold ? TEXT("true") : TEXT("false"),
		Movement->IsFalling() ? TEXT("true") : TEXT("false"), Survivor->bIsCrouched ? TEXT("true") : TEXT("false"),
		*WalkAnimSpeed, *Mode);
}
