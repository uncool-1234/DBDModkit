#pragma once

#include "CoreMinimal.h"
#include "GameFramework/PlayerController.h"
#include "DbdPlaytestPlayerController.generated.h"

DECLARE_LOG_CATEGORY_EXTERN(LogDbdPlaytest, Log, All);

// Drives the possessed survivor from keyboard and mouse and writes the animation variables that the game's native code would write.
UCLASS(NotBlueprintable)
class ADbdPlaytestPlayerController : public APlayerController
{
	GENERATED_BODY()

public:
	virtual void OnPossess(APawn* InPawn) override;
	virtual void PlayerTick(float DeltaTime) override;
	virtual void UpdateRotation(float DeltaTime) override;

private:
	// Adds the visible body parts as followers of the survivor's mesh, which carries the skeleton and the anim instance. Returns the number of parts attached.
	int32 AttachSurvivorParts(class ACharacter* Survivor);
	// Resolves the animation variables of the mesh's current anim instance class; re-run when the class changes.
	void ResolveAnimProperties(class ACharacter* Survivor, class UAnimInstance* AnimInstance);
	void FeedAnimProperties(class ACharacter* Survivor, class UAnimInstance* AnimInstance);
	void LogDiagnostics(class ACharacter* Survivor, class UAnimInstance* AnimInstance);
	void ApplyInput(class ACharacter* Survivor);

	TWeakObjectPtr<class USkeletalMeshComponent> CachedMesh;
	TWeakObjectPtr<UClass> ResolvedAnimClass;
	bool bWarnedNoAnimInstance = false;

	FProperty* MaxSpeedProperty = nullptr;
	FProperty* IsCrouchedProperty = nullptr;
	FProperty* InAirProperty = nullptr;
	FProperty* IdleProperty = nullptr;
	FProperty* OwningSurvivorProperty = nullptr;
	FProperty* OwningPlayerProperty = nullptr;
	FProperty* WalkAnimSpeedProperty = nullptr;

	double NextDiagnosticsTime = 0.0;
};
