#include "Playtest/DbdPlaytestPlayerController.h"

#include "Camera/CameraComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Engine/SkeletalMesh.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/SpringArmComponent.h"
#include "InputCoreTypes.h"
#include "Math/RotationMatrix.h"
#include "UnrealClient.h"

DEFINE_LOG_CATEGORY(LogDbdPlaytest);

namespace
{
	constexpr float MouseScale = 0.5f;
	constexpr float WalkMoveSpeed = 226.f;
	constexpr float SprintMoveSpeed = 400.f;
	const TCHAR* const PartComponentPrefix = TEXT("PlaytestPart_");
	const TCHAR* const SurvivorPartMeshes[] =
	{
		TEXT("/S01/ArtAssets/Models/Heads/SKM_DF_Head00.SKM_DF_Head00"),
		TEXT("/S01/ArtAssets/Models/Torsos/SKM_DF_Torso01.SKM_DF_Torso01"),
		TEXT("/S01/ArtAssets/Models/Legs/SKM_DF_Leg01.SKM_DF_Leg01"),
	};
}

void ADbdPlaytestPlayerController::BeginPlay()
{
	Super::BeginPlay();

	// The editor viewport captures the mouse by itself only after a click into it; this input mode requests the capture and the focus at the start.
	SetInputMode(FInputModeGameOnly());
	SetShowMouseCursor(false);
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

	Animation.Start(Survivor);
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

	Animation.Tick(Survivor);

	const UWorld* World = GetWorld();
	if (World && World->GetTimeSeconds() >= NextDiagnosticsTime)
	{
		NextDiagnosticsTime = World->GetTimeSeconds() + 1.0;
		Animation.LogDiagnostics(Survivor);
		const ULocalPlayer* LocalPlayer = GetLocalPlayer();
		const FViewport* Viewport = LocalPlayer && LocalPlayer->ViewportClient ? LocalPlayer->ViewportClient->Viewport : nullptr;
		UE_LOG(LogDbdPlaytest, Verbose, TEXT("Playtest: mouse capture=%d focus=%d controlRotation=%s"),
			Viewport && Viewport->HasMouseCapture(), Viewport && Viewport->HasFocus(), *GetControlRotation().ToCompactString());
	}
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

	// The crouched speed is a value of its own (MaxWalkSpeedCrouched), so sprint has no effect while crouched.
	Survivor->GetCharacterMovement()->MaxWalkSpeed = IsInputKeyDown(EKeys::LeftShift) || IsInputKeyDown(EKeys::RightShift) ? SprintMoveSpeed : WalkMoveSpeed;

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
