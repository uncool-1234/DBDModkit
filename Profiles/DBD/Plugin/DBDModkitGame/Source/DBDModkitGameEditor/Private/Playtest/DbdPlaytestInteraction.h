#pragma once

#include "CoreMinimal.h"
#include "Engine/EngineTypes.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtr.h"

class ACharacter;
class STextBlock;
class SWidget;
class UAnimMontage;
class UCapsuleComponent;
class UDataTable;
class UPrimitiveComponent;
class USceneComponent;

// Does the work of the game's native interaction code for one survivor at windows and pallets: finds the interaction definition that applies
// to where the survivor stands and how it moves, shows a prompt, moves the survivor along the root motion of the definition's montage, and lets
// a pallet fall.
//
// What an interaction needs, plays and how long it takes is read from the InteractionDefinition components of the window or pallet.
class FDbdPlaytestInteraction
{
public:
	struct FInput
	{
		bool bPressed = false;
		bool bSprinting = false;  // the sprint key is held
		bool bStaggering = false; // falls, or staggers after a fall
	};

	void Start(ACharacter* InSurvivor);
	void Tick(const FInput& Input);
	// Gives the survivor back to its movement component and removes the prompt.
	void Stop();
	// While an interaction runs it moves the survivor: movement, sprint and crouch input have to be ignored.
	bool IsActive() const { return Phase != EPhase::None; }
	// Starts the best available interaction, as a key press does. False when there is none.
	bool Interact();
	void LogDiagnostics();

private:
	enum class EKind : uint8
	{
		WindowFast,
		WindowMedium,
		WindowSlow,
		PalletFast,
		PalletSlow,
		PulldownRunning,
		PulldownStanding,
	};

	enum class EPhase : uint8
	{
		None,
		StandUp,  // a crouched survivor stands up first
		Snap,     // to the place where the montage starts
		Path,     // along the montage's root motion, without collision
		Released, // root motion with collision and gravity: the rest of a vault, all of a pull down
	};

	// A montage and its root motion, sampled at PathRate in the space of the mesh.
	struct FClip
	{
		TStrongObjectPtr<UAnimMontage> Montage;
		TArray<FTransform> RootMotion;
	};

	struct FDefinition
	{
		TWeakObjectPtr<USceneComponent> Component;
		TWeakObjectPtr<UPrimitiveComponent> Zone;
		EKind Kind = EKind::WindowSlow;
		TSharedPtr<const FClip> EnterClip; // may be null
		TSharedPtr<const FClip> UpdateClip;
		float InteractionTime = 0.f;
		float SnapTime = 0.f;
		float SnapSpeed = 0.f; // when set, the time of the snap follows from its length
		bool bScaleToTime = false;
		float MaxHeightDelta = 0.f;
		float ReleaseFraction = 1.f;   // vaults: part of the interaction after which collision and gravity return
		float MinSpeedRatio = 0.f;     // fast window vault
		float MinWindowDistance = 0.f; // fast window vault
		float MinHeadingDot = 0.f;     // running pull down
	};

	struct FCandidate
	{
		FDefinition Definition;
		TWeakObjectPtr<AActor> Obstacle;
		FTransform Snap;          // of the actor
		float PlayRate = 1.f;
		float Duration = 0.f;     // of the montage at PlayRate
		float ReleaseTime = 0.f;  // the first time at or after the release fraction at which the capsule is free
		float Rise = 0.f;         // height of the floor at the release above the floor at the start
		FVector Shift = FVector::ZeroVector; // horizontal way the survivor is moved off the root motion by the release
	};

	struct FFallingPallet
	{
		TWeakObjectPtr<AActor> Pallet;
		double LandingTime = 0.0;
	};

	static const TCHAR* DescribeKind(EKind Kind);
	static bool IsVault(EKind Kind);

	const TArray<FDefinition>& FindDefinitions(AActor* Actor);
	UPrimitiveComponent* FindZone(USceneComponent* Definition);
	const TMap<FName, FName>& ReadZoneBindings(UClass* Class);
	TSharedPtr<const FClip> FindClip(const USceneComponent* Definition, const TCHAR* Descriptor);
	UCapsuleComponent* FindDetector() const;
	void LoadMappings();

	// The best interaction at the survivor's place. OutReasons, when given, receives one entry per definition in range.
	bool FindCandidate(FCandidate& Out, TArray<FString>* OutReasons = nullptr);
	// Null when the definition applies to the survivor's state, otherwise the reason against it.
	const TCHAR* FindObjection(const FDefinition& Definition, const AActor* Obstacle) const;
	const TCHAR* BuildPath(const FDefinition& Definition, AActor* Obstacle, FCandidate& Out) const;
	FTransform GetPathTransform(const FCandidate& Candidate, float Time) const;

	void Begin(const FCandidate& Candidate);
	void BeginSnap();
	void BeginPath();
	void TickSnap();
	void TickPath();
	void TickReleased();
	void RestoreMovement();
	void End(const TCHAR* Result);

	void DropPallet(AActor* Pallet);
	void LandPallet(AActor* Pallet) const;

	bool IsSprinting() const;
	double GetFloorHeight() const;
	bool IsCapsuleFree(const FVector& Location) const;
	double GetTime() const;
	float PlayClip(const TSharedPtr<const FClip>& Clip, float Rate) const;
	void MoveSurvivor(const FTransform& Transform, const FVector& Velocity) const;

	void AddPrompt();
	void UpdatePrompt(const FCandidate* Candidate);

	TWeakObjectPtr<ACharacter> Survivor;
	TWeakObjectPtr<UCapsuleComponent> Detector;
	double MaxRunSpeed = 0.0;
	float StandingRadius = 0.f;
	float StandingHalfHeight = 0.f;

	TArray<TStrongObjectPtr<UDataTable>> Mappings;
	TMap<FString, TSharedPtr<const FClip>> Clips; // by montage id and tags
	TMap<TWeakObjectPtr<AActor>, TArray<FDefinition>> Definitions;
	TMap<TWeakObjectPtr<UClass>, TMap<FName, FName>> ZoneBindings; // definition variable -> zone variable
	TSet<FString> Warned;

	bool bSprintKey = false;
	bool bStaggering = false;
	double PressTime = -1.0;

	EPhase Phase = EPhase::None;
	FCandidate Active;
	FTransform StartTransform;
	double PhaseStart = 0.0;
	double ActionStart = 0.0;
	double ReleasedAt = -1.0;
	float SnapDuration = 0.f;
	double StartSpeed = 0.0;
	bool bMovementTaken = false;
	TEnumAsByte<ECollisionEnabled::Type> SavedCollision = ECollisionEnabled::QueryAndPhysics;

	TArray<FFallingPallet> FallingPallets;

	TSharedPtr<STextBlock> Prompt;
	TSharedPtr<SWidget> PromptRoot;
	FString PromptLog;
};
