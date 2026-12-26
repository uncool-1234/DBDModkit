#pragma once

#include "CoreMinimal.h"
#include "GameFramework/PlayerController.h"
#include "Playtest/DbdPlaytestAnimation.h"
#include "Playtest/DbdPlaytestCosmetics.h"
#include "DbdPlaytestPlayerController.generated.h"

DECLARE_LOG_CATEGORY_EXTERN(LogDbdPlaytest, Log, All);

// Drives the possessed survivor from keyboard and mouse and runs its animation (FDbdPlaytestAnimation).
UCLASS(NotBlueprintable)
class ADbdPlaytestPlayerController : public APlayerController
{
	GENERATED_BODY()

public:
	virtual void BeginPlay() override;
	virtual void OnPossess(APawn* InPawn) override;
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

private:
	void ApplyInput(class ACharacter* Survivor);
	void ApplyCosmeticKeys(class ACharacter* Survivor);

	FDbdPlaytestAnimation Animation;
	FDbdPlaytestCosmetics Cosmetics;
	double NextDiagnosticsTime = 0.0;
	bool bCrouchToggled = false;
	bool bCrouchWasHeld = false;
};
