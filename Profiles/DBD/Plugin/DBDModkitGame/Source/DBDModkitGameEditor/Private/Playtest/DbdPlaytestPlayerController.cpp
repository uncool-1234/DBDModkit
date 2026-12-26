#include "Playtest/DbdPlaytestPlayerController.h"

#include "Camera/CameraComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/SpringArmComponent.h"
#include "InputCoreTypes.h"
#include "Math/RotationMatrix.h"
#include "Misc/ConfigCacheIni.h"
#include "UnrealClient.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"

DEFINE_LOG_CATEGORY(LogDbdPlaytest);

namespace
{
	constexpr float MouseScale = 0.5f;
	constexpr float WalkMoveSpeed = 226.f;
	constexpr float SprintMoveSpeed = 400.f;
	constexpr float MinSensitivity = 0.05f;
	constexpr float MaxSensitivity = 20.f;
	const TCHAR* const SettingsSection = TEXT("DbdPlaytest");
	const TCHAR* const SensitivityKey = TEXT("MouseSensitivity");
}

void ADbdPlaytestPlayerController::BeginPlay()
{
	Super::BeginPlay();

	GConfig->GetFloat(SettingsSection, SensitivityKey, MouseSensitivity, GEditorPerProjectIni);
	MouseSensitivity = FMath::Clamp(MouseSensitivity, MinSensitivity, MaxSensitivity);

	SetShowMouseCursor(false);
	CaptureMouse();
}

// The editor viewport captures the mouse by itself only after a click into it. The input mode requests the focus, the lock and raw mouse movement,
// but not the capture.
void ADbdPlaytestPlayerController::CaptureMouse()
{
	SetInputMode(FInputModeGameOnly());
	ULocalPlayer* LocalPlayer = GetLocalPlayer();
	const TSharedPtr<SViewport> Widget = LocalPlayer && LocalPlayer->ViewportClient ? LocalPlayer->ViewportClient->GetGameViewportWidget() : nullptr;
	if (Widget.IsValid())
	{
		LocalPlayer->GetSlateOperations().CaptureMouse(Widget.ToSharedRef());
	}
}

// Leaving the window for another one ends the capture, and in the editor coming back does not restore it. A capture the user gave up with Shift+F1
// before leaving stays given up.
void ADbdPlaytestPlayerController::RestoreMouseCapture()
{
	const ULocalPlayer* LocalPlayer = GetLocalPlayer();
	UGameViewportClient* Client = LocalPlayer ? LocalPlayer->ViewportClient : nullptr;
	const TSharedPtr<SViewport> Widget = Client ? Client->GetGameViewportWidget() : nullptr;
	const TSharedPtr<SWindow> Window = Client ? Client->GetWindow() : nullptr;
	if (!Widget.IsValid() || !Window.IsValid())
	{
		return;
	}
	if (!Window->IsActive())
	{
		bWindowWasLeft = true;
		return;
	}
	if (bWindowWasLeft && bHadMouseCapture && !Widget->HasMouseCapture())
	{
		// A return by a click on the title bar leaves the mouse free until it is over the game.
		const FSlateApplication& Slate = FSlateApplication::Get();
		if (Slate.GetPressedMouseButtons().Num() == 0 && Widget->GetCachedGeometry().IsUnderLocation(Slate.GetCursorPos()))
		{
			CaptureMouse();
			bWindowWasLeft = false;
		}
		return;
	}
	bWindowWasLeft = false;
	bHadMouseCapture = Widget->HasMouseCapture();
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

	Cosmetics.Start(Survivor);
	Animation.Start(Survivor);
	Interaction.Start(Survivor);
}

void ADbdPlaytestPlayerController::OnUnPossess()
{
	Interaction.Stop();
	Super::OnUnPossess();
}

void ADbdPlaytestPlayerController::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	Interaction.Stop();
	Super::EndPlay(EndPlayReason);
}

void ADbdPlaytestPlayerController::UpdateRotation(float DeltaTime)
{
	// The engine applies and clears RotationInput inside PlayerTick, after this frame's input was read; mouse look must be added here.
	float DeltaX = 0.f, DeltaY = 0.f;
	GetInputMouseDelta(DeltaX, DeltaY);
	RotationInput.Yaw += DeltaX * MouseScale * MouseSensitivity;
	RotationInput.Pitch += DeltaY * MouseScale * MouseSensitivity;
	Super::UpdateRotation(DeltaTime);
}

bool ADbdPlaytestPlayerController::InputKey(const FInputKeyEventArgs& Params)
{
	const bool bHandled = Super::InputKey(Params);
	// Ctrl is held to crouch, so a key pressed with it is meant for the game. A key that is not reported as handled goes on to the editor's shortcuts
	// when Play runs in a window of its own: Ctrl+Shift+W would open the Widget Reflector and take the focus.
	const FModifierKeysState Modifiers = FSlateApplication::Get().GetModifierKeys();
	return bHandled || (Modifiers.IsControlDown() && !Modifiers.IsAltDown());
}

void ADbdPlaytestPlayerController::PlayerTick(float DeltaTime)
{
	Super::PlayerTick(DeltaTime);
	RestoreMouseCapture();

	ACharacter* Survivor = Cast<ACharacter>(GetPawn());
	if (!Survivor)
	{
		return;
	}

	if (!Interaction.IsActive())
	{
		ApplyInput(Survivor);
	}
	ApplyCosmeticKeys(Survivor);

	FDbdPlaytestInteraction::FInput InteractionInput;
	InteractionInput.bPressed = WasInputKeyJustPressed(EKeys::SpaceBar);
	InteractionInput.bSprinting = IsSprintKeyDown();
	InteractionInput.bStaggering = Animation.IsFallingOrStaggering();
	Interaction.Tick(InteractionInput);
	if (Interaction.IsActive())
	{
		// An interaction makes a crouched survivor stand up; afterwards only a held key crouches it again.
		bCrouchToggled = false;
	}

	Animation.Tick(Survivor);
	Cosmetics.Tick(Survivor);

	const UWorld* World = GetWorld();
	if (World && World->GetTimeSeconds() >= NextDiagnosticsTime)
	{
		NextDiagnosticsTime = World->GetTimeSeconds() + 1.0;
		Animation.LogDiagnostics(Survivor);
		Cosmetics.LogDiagnostics(Survivor);
		Interaction.LogDiagnostics();
		const ULocalPlayer* LocalPlayer = GetLocalPlayer();
		const FViewport* Viewport = LocalPlayer && LocalPlayer->ViewportClient ? LocalPlayer->ViewportClient->Viewport : nullptr;
		UE_LOG(LogDbdPlaytest, Verbose, TEXT("Playtest: mouse capture=%d focus=%d controlRotation=%s"),
			Viewport && Viewport->HasMouseCapture(), Viewport && Viewport->HasFocus(), *GetControlRotation().ToCompactString());
	}
}

bool ADbdPlaytestPlayerController::IsSprintKeyDown() const
{
	return IsInputKeyDown(EKeys::LeftShift) || IsInputKeyDown(EKeys::RightShift);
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
	Survivor->GetCharacterMovement()->MaxWalkSpeed = IsSprintKeyDown() ? SprintMoveSpeed : WalkMoveSpeed;
	Animation.LimitMoveSpeed(Survivor);

	const bool bCrouchHeld = IsInputKeyDown(EKeys::LeftControl) || IsInputKeyDown(EKeys::RightControl);
	if (WasInputKeyJustPressed(EKeys::C))
	{
		bCrouchToggled = !bCrouchToggled;
	}
	if (bCrouchWasHeld && !bCrouchHeld)
	{
		bCrouchToggled = false;
	}
	bCrouchWasHeld = bCrouchHeld;

	// The movement component crouches and stands up to match this flag on every update, so standing up below a low ceiling happens once there is room.
	// ACharacter::Crouch cannot be used for it: it has no effect while the survivor is still crouched below such a ceiling.
	UCharacterMovementComponent* Movement = Survivor->GetCharacterMovement();
	Movement->GetNavAgentPropertiesRef().bCanCrouch = true;
	Movement->bWantsToCrouch = bCrouchHeld || bCrouchToggled;
}

void ADbdPlaytestPlayerController::ApplyCosmeticKeys(ACharacter* Survivor)
{
	FString Worn;
	const FKey PartKeys[FDbdPlaytestCosmetics::PartCount] = { EKeys::One, EKeys::Two, EKeys::Three };
	for (int32 Part = 0; Part < FDbdPlaytestCosmetics::PartCount; ++Part)
	{
		if (WasInputKeyJustPressed(PartKeys[Part]))
		{
			Worn = Cosmetics.StepItem(Survivor, Part, 1);
		}
	}
	if (WasInputKeyJustPressed(EKeys::Four))
	{
		Worn = Cosmetics.StepOutfit(Survivor, -1);
	}
	if (WasInputKeyJustPressed(EKeys::Five))
	{
		Worn = Cosmetics.StepOutfit(Survivor, 1);
	}
	if (!Worn.IsEmpty())
	{
		constexpr uint64 MessageKey = 0x504C4159;
		GEngine->AddOnScreenDebugMessage(MessageKey, 3.f, FColor::White, Worn);
	}
}

bool ADbdPlaytestPlayerController::PlaytestOutfit(FName OutfitId)
{
	ACharacter* Survivor = Cast<ACharacter>(GetPawn());
	return Survivor && Cosmetics.WearOutfit(Survivor, OutfitId);
}

bool ADbdPlaytestPlayerController::PlaytestItem(FName ItemId)
{
	ACharacter* Survivor = Cast<ACharacter>(GetPawn());
	return Survivor && Cosmetics.WearItem(Survivor, ItemId);
}

void ADbdPlaytestPlayerController::PlaytestSensitivity(float Sensitivity)
{
	MouseSensitivity = FMath::Clamp(Sensitivity, MinSensitivity, MaxSensitivity);
	GConfig->SetFloat(SettingsSection, SensitivityKey, MouseSensitivity, GEditorPerProjectIni);
	GConfig->Flush(false, GEditorPerProjectIni);
	ClientMessage(FString::Printf(TEXT("Mouse sensitivity %.2f"), MouseSensitivity));
}

void ADbdPlaytestPlayerController::PlaytestCosmetics()
{
	Cosmetics.LogList();
}

bool ADbdPlaytestPlayerController::PlaytestInteract()
{
	return Interaction.Interact();
}
