#include "GameVisibility.h"

#include "Components/MeshComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/CollisionProfile.h"
#include "EngineUtils.h"
#include "MapGenerator.h"
#include "SuzieShadowValues.h"

namespace
{
	// The game renders a component only when its DetailModeBitMask, a member of the game's USceneComponent, shares a bit with r.DetailModeBitMask.
	// PC has the value 1 ([SystemSettings] of the game's DefaultEngine.ini), bit 0 of EDetailModeBitMask.
	constexpr int64 PcDetailModeBitMask = 1;

	bool IsHiddenOnPc(const ISuzieShadowValues* ShadowValues, const USceneComponent* Component)
	{
		int64 Mask = 0;
		return ShadowValues && ShadowValues->Find(Component, TEXT("DetailModeBitMask"), Mask) && (Mask & PcDetailModeBitMask) == 0;
	}

	// Leaves the child actor and the attached components alone: the mask acts on the component itself.
	// Blueprints of the game (flickering lights) can switch bVisible during Play; the hidden-in-game flag holds against that.
	void HideComponent(USceneComponent* Component)
	{
		Component->SetVisibility(false);
		Component->SetHiddenInGame(true);
		if (UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Component))
		{
			Primitive->SetCastHiddenShadow(false);
			Primitive->SetAffectIndirectLightingWhileHidden(false);
		}
		// The game's code keeps the collision of such a mesh, which leaves an obstacle nobody can see. Shapes keep theirs: they are never rendered.
		if (UMeshComponent* Mesh = Cast<UMeshComponent>(Component))
		{
			if (UStaticMeshComponent* StaticMesh = Cast<UStaticMeshComponent>(Mesh))
			{
				StaticMesh->bUseDefaultCollision = false;
			}
			Mesh->SetCollisionProfileName(UCollisionProfile::NoCollision_ProfileName);
		}
	}
}

void HideComponentsNotShown(AActor* Actor, FHiddenComponentCounts& Counts)
{
	const ISuzieShadowValues* ShadowValues = ISuzieShadowValues::Get();
	TInlineComponentArray<USceneComponent*> Components(Actor);
	for (USceneComponent* Component : Components)
	{
		// Components that skip the main pass but still write depth hide the surface they overlap; the game does not show them.
		UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Component);
		if (Primitive && !Primitive->bRenderInMainPass && Primitive->bRenderInDepthPass)
		{
			Primitive->SetRenderInDepthPass(false);
			++Counts.DepthOnly;
		}
		// Components inside another component are the data of actor instances of some tiles, not placed components of the actor.
		if (Component->GetOuter() == Actor && IsHiddenOnPc(ShadowValues, Component))
		{
			HideComponent(Component);
			++Counts.Platform;
			UE_LOG(LogDbdMapGenerator, Verbose, TEXT("Map Generator: not on PC %s %s"), *Component->GetClass()->GetName(), *Component->GetPathName(Actor->GetOuter()));
		}
	}
}

void ADbdGameVisibility::BeginPlay()
{
	Super::BeginPlay();
	FHiddenComponentCounts Hidden;
	for (TActorIterator<AActor> It(GetWorld()); It; ++It)
	{
		if (It->IsChildActor())
		{
			HideComponentsNotShown(*It, Hidden);
		}
	}
	UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: Play, child actors depthOnlyHidden=%d platformHidden=%d"), Hidden.DepthOnly, Hidden.Platform);
}
