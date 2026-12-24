#include "Playtest/DbdPlaytestGameMode.h"

#include "Playtest/DbdPlaytestPlayerController.h"

ADbdPlaytestGameMode::ADbdPlaytestGameMode()
{
	PlayerControllerClass = ADbdPlaytestPlayerController::StaticClass();
}

UClass* ADbdPlaytestGameMode::GetDefaultPawnClassForController_Implementation(AController* InController)
{
	const TCHAR* SurvivorClassPath = TEXT("/Game/Characters/Campers/Blueprints/BP_CamperMale01.BP_CamperMale01_C");
	if (UClass* SurvivorClass = LoadClass<APawn>(nullptr, SurvivorClassPath))
	{
		return SurvivorClass;
	}
	UE_LOG(LogDbdPlaytest, Error, TEXT("Playtest: survivor class %s not found"), SurvivorClassPath);
	return Super::GetDefaultPawnClassForController_Implementation(InController);
}
