#pragma once

#include "CoreMinimal.h"
#include "GameFramework/PlayerController.h"
#include "Playtest/DbdPlaytestAnimation.h"
#include "Playtest/DbdPlaytestCosmetics.h"
#include "Playtest/DbdPlaytestInteraction.h"
#include "DbdPlaytestPlayerController.generated.h"

DECLARE_LOG_CATEGORY_EXTERN(LogDbdPlaytest, Log, All);

// Drives the possessed survivor from keyboard and mouse and runs its animation (FDbdPlaytestAnimation) and interactions (FDbdPlaytestInteraction).
UCLASS(NotBlueprintable)
class ADbdPlaytestPlayerController : public APlayerController
{
	GENERATED_BODY()

public:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void OnPossess(APawn* InPawn) override;
	virtual void OnUnPossess() override;
	virtual void PlayerTick(float DeltaTime) override;
	virtual bool InputKey(const FInputKeyEventArgs& Params) override;
	virtual void UpdateRotation(float DeltaTime) override;

	// Console commands during play. Ids are the row names of the game's cosmetic tables, listed by PlaytestCosmetics.
	UFUNCTION(Exec, BlueprintCallable, Category = "Playtest")
	bool PlaytestOutfit(FName OutfitId);
	UFUNCTION(Exec, BlueprintCallable, Category = "Playtest")
	bool PlaytestItem(FName ItemId);
	UFUNCTION(Exec, BlueprintCallable, Category = "Playtest")
	void PlaytestCosmetics();
	// Starts the best available interaction, as the key does. Returns whether there was one.
	UFUNCTION(Exec, BlueprintCallable, Category = "Playtest")
	bool PlaytestInteract();
	// Multiplies the speed of the mouse look; 1 is the default. Saved in the editor's settings for the project.
	UFUNCTION(Exec, BlueprintCallable, Category = "Playtest")
	void PlaytestSensitivity(float Sensitivity);

private:
	bool IsSprintKeyDown() const;
	void ApplyInput(class ACharacter* Survivor);
	void ApplyCosmeticKeys(class ACharacter* Survivor);
	void CaptureMouse();
	void RestoreMouseCapture();

	FDbdPlaytestAnimation Animation;
	FDbdPlaytestCosmetics Cosmetics;
	FDbdPlaytestInteraction Interaction;
	double NextDiagnosticsTime = 0.0;
	float MouseSensitivity = 1.f;
	bool bHadMouseCapture = false;
	bool bWindowWasLeft = false;
	bool bCrouchToggled = false;
	bool bCrouchWasHeld = false;
};
