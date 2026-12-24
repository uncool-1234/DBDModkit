#pragma once

#include "CoreMinimal.h"
#include "GameFramework/PlayerController.h"
#include "Playtest/DbdPlaytestAnimation.h"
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
	virtual void UpdateRotation(float DeltaTime) override;

private:
	// Adds the visible body parts as followers of the survivor's mesh, which carries the skeleton and the anim instance. Returns the number of parts attached.
	int32 AttachSurvivorParts(class ACharacter* Survivor);
	void ApplyInput(class ACharacter* Survivor);

	FDbdPlaytestAnimation Animation;
	double NextDiagnosticsTime = 0.0;
};
