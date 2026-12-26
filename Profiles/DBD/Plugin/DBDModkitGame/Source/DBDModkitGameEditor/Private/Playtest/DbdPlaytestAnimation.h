#pragma once

#include "CoreMinimal.h"
#include "UObject/WeakObjectPtr.h"

class ACharacter;
class UAnimInstance;
class UCurveFloat;
class USkeletalMeshComponent;

// Does the work of the game's native animation code for one survivor: links the locomotion layer, assigns the clips of every anim graph from the anim
// collection its defaults name, tracks falls and the stagger after them, and writes the movement values and transition rules the cooked graphs read.
//
// The main anim graph's own implementation of the locomotion layer outputs the reference pose, so without the linked layer the body stays in it.
class FDbdPlaytestAnimation
{
public:
	void Start(ACharacter* Survivor);
	void Tick(ACharacter* Survivor);

	// Lowers the movement speeds while the survivor staggers after a fall. Called each frame after MaxWalkSpeed is set.
	void LimitMoveSpeed(ACharacter* Survivor) const;

	// True while the survivor falls or staggers after a fall. A landing counts as falling until the next Tick, which starts the stagger.
	bool IsFallingOrStaggering() const { return bFalling || StaggerTimeLeft > 0.0; }

	void LogDiagnostics(ACharacter* Survivor);

private:
	struct FAnimState
	{
		double Speed = 0.0;
		double Direction = 0.0;
		double WalkAnimSpeed = 0.0;
		bool bIdle = true;
		bool bCrouched = false;
		bool bInAir = false;
	};

	FAnimState MakeState(const ACharacter* Survivor) const;
	void UpdateFall(const ACharacter* Survivor);
	void WriteFallRules(UAnimInstance* AnimInstance, const FAnimState& State);
	void WriteState(ACharacter* Survivor, UAnimInstance* AnimInstance, const FAnimState& State);
	void AssignClips(UAnimInstance* AnimInstance);

	FProperty* FindProperty(const UClass* Class, FName Name);
	void WriteNumber(UAnimInstance* AnimInstance, FName Name, double Value);
	void WriteBool(UAnimInstance* AnimInstance, FName Name, bool bValue);
	void WriteObject(UAnimInstance* AnimInstance, FName Name, UObject* Value);

	TMap<TWeakObjectPtr<const UClass>, TMap<FName, FProperty*>> Properties;
	TWeakObjectPtr<UClass> LayerClass;
	TSet<TWeakObjectPtr<UAnimInstance>> InstancesWithClips;

	bool bFalling = false;
	// True from the moment a fall is known to reach the survivor's MinFallHeight until the landing; the graphs see only such falls.
	bool bInAir = false;
	double FallApexZ = 0.0;
	double StaggerDuration = 0.0;
	double StaggerTimeLeft = 0.0;
};
