#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "DbdPlaytestGameMode.generated.h"

// Game mode of the survivor play test: the player controller is ADbdPlaytestPlayerController and the pawn is the game's survivor Blueprint.
UCLASS(NotBlueprintable)
class ADbdPlaytestGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	ADbdPlaytestGameMode();

	virtual UClass* GetDefaultPawnClassForController_Implementation(AController* InController) override;
};
