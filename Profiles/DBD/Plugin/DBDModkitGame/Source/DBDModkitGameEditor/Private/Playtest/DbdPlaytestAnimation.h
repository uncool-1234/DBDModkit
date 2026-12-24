#pragma once

#include "CoreMinimal.h"
#include "UObject/WeakObjectPtr.h"

class ACharacter;
class UAnimInstance;
class USkeletalMeshComponent;

// Does the work of the game's native animation code for one survivor: links the locomotion layer, assigns the layer's clips from the anim collection
// its defaults name, and writes the movement values and transition rules the cooked graphs read.
//
// The main anim graph's own implementation of the locomotion layer outputs the reference pose, so without the linked layer the body stays in it.
class FDbdPlaytestAnimation
{
public:
	void Start(ACharacter* Survivor);
	void Tick(ACharacter* Survivor);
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

	static FAnimState MakeState(const ACharacter* Survivor);
	void WriteState(ACharacter* Survivor, UAnimInstance* AnimInstance, const FAnimState& State);
	void AssignClips(UAnimInstance* LayerInstance);

	FProperty* FindProperty(const UClass* Class, FName Name);
	void WriteNumber(UAnimInstance* AnimInstance, FName Name, double Value);
	void WriteBool(UAnimInstance* AnimInstance, FName Name, bool bValue);
	void WriteObject(UAnimInstance* AnimInstance, FName Name, UObject* Value);

	TMap<TWeakObjectPtr<const UClass>, TMap<FName, FProperty*>> Properties;
	TWeakObjectPtr<UClass> LayerClass;
	TWeakObjectPtr<UAnimInstance> LayerInstanceWithClips;
};
