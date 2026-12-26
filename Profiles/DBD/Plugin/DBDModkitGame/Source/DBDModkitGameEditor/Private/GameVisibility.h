#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Info.h"
#include "GameVisibility.generated.h"

struct FHiddenComponentCounts
{
	int32 DepthOnly = 0;
	int32 Platform = 0;
};

// Hides the components of the actor that the game does not show on PC but the editor does, and removes the collision of the meshes among them.
void HideComponentsNotShown(AActor* Actor, FHiddenComponentCounts& Counts);

// Placed in every generated map. Play creates the child actors of a level anew, without the values changed on them in the map,
// so the components of all child actors are hidden again when Play begins.
UCLASS(NotPlaceable, NotBlueprintable)
class ADbdGameVisibility : public AInfo
{
	GENERATED_BODY()

protected:
	virtual void BeginPlay() override;
};
