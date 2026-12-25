#include "CoreMinimal.h"

#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "MapGenerator.h"
#include "Misc/ModkitCore.h"
#include "Modules/ModuleInterface.h"
#include "Modules/ModuleManager.h"
#include "Styling/AppStyle.h"
#include "SMapGeneratorWindow.h"
#include "ToolMenus.h"

#define LOCTEXT_NAMESPACE "DBDMapGenerator"

namespace
{
	const FName GToolMenuOwner(TEXT("DBDMapGenerator"));
	const FName GLevelToolbarUserMenu(TEXT("LevelEditor.LevelEditorToolBar.User"));
	const FName GAssetLoaderSection(TEXT("AssetLoader"));
	const FName GMapGeneratorSection(TEXT("DBDMapGenerator"));
	FDelegateHandle GStartupHandle;
	IConsoleObject* GGenerateCommand = nullptr;
	IConsoleObject* GOpenCommand = nullptr;

	void RegisterToolbarButton()
	{
		FToolMenuOwnerScoped OwnerScoped(GToolMenuOwner);
		UToolMenus* ToolMenus = UToolMenus::Get();
		ToolMenus->AddSection(GLevelToolbarUserMenu, GMapGeneratorSection, FText::GetEmpty(), FToolMenuInsert(GAssetLoaderSection, EToolMenuInsertType::After));
		UToolMenu* Menu = ToolMenus->ExtendMenu(GLevelToolbarUserMenu);
		FToolMenuSection& Section = Menu->FindOrAddSection(GMapGeneratorSection);
		FToolMenuEntry& Entry = Section.AddEntry(FToolMenuEntry::InitToolBarButton(
			FName(TEXT("DBDMapGenerator.Open")),
			FUIAction(FExecuteAction::CreateStatic(&OpenMapGeneratorWindow)),
			LOCTEXT("ButtonLabel", "Map Generator"),
			LOCTEXT("ButtonTooltip", "Generate a level from one of the game's map tilemaps."),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Level")));
		Entry.StyleNameOverride = "CalloutToolbar";
		UE_LOG(LogDbdMapGenerator, Log, TEXT("Map Generator: toolbar button registered"));
	}

	void GenerateFromConsole(const TArray<FString>& Args)
	{
		if (Args.Num() < 3)
		{
			UE_LOG(LogDbdMapGenerator, Error, TEXT("Usage: DBD.MapGenerator.Generate <TileMapObjectPath> <Seed> <OutputPackageName> [Low] [NoElements] [NoPlaytest] [Players=<n>]"));
			return;
		}
		FMapGeneratorSettings Settings;
		Settings.TileMap = FSoftObjectPath(Args[0]);
		Settings.Seed = FCString::Atoi(*Args[1]);
		Settings.OutputPackage = Args[2];
		for (int32 ArgIndex = 3; ArgIndex < Args.Num(); ++ArgIndex)
		{
			Settings.bLowLighting |= Args[ArgIndex].Equals(TEXT("Low"), ESearchCase::IgnoreCase);
			Settings.bPopulateElements &= !Args[ArgIndex].Equals(TEXT("NoElements"), ESearchCase::IgnoreCase);
			Settings.bPlaytest &= !Args[ArgIndex].Equals(TEXT("NoPlaytest"), ESearchCase::IgnoreCase);
			FParse::Value(*Args[ArgIndex], TEXT("Players="), Settings.PlayerCount);
		}
		FString Error;
		GenerateMap(Settings, Error);
	}
}

class FDBDModkitGameEditorModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		if (!Modkit::IsActive() || !GIsEditor || IsRunningCommandlet())
		{
			return;
		}
		GStartupHandle = UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateStatic(&RegisterToolbarButton));
		GGenerateCommand = IConsoleManager::Get().RegisterConsoleCommand(
			TEXT("DBD.MapGenerator.Generate"),
			TEXT("Generates a level: DBD.MapGenerator.Generate <TileMapObjectPath> <Seed> <OutputPackageName> [Low] [NoElements] [NoPlaytest] [Players=<n>]"),
			FConsoleCommandWithArgsDelegate::CreateStatic(&GenerateFromConsole));
		GOpenCommand = IConsoleManager::Get().RegisterConsoleCommand(
			TEXT("DBD.MapGenerator.Open"),
			TEXT("Opens the Map Generator window."),
			FConsoleCommandDelegate::CreateStatic(&OpenMapGeneratorWindow));
	}

	virtual void ShutdownModule() override
	{
		if (GOpenCommand)
		{
			IConsoleManager::Get().UnregisterConsoleObject(GOpenCommand);
			GOpenCommand = nullptr;
		}
		if (GGenerateCommand)
		{
			IConsoleManager::Get().UnregisterConsoleObject(GGenerateCommand);
			GGenerateCommand = nullptr;
		}
		if (GStartupHandle.IsValid())
		{
			UToolMenus::UnRegisterStartupCallback(GStartupHandle);
			GStartupHandle.Reset();
		}
		if (UToolMenus* ToolMenus = UToolMenus::TryGet())
		{
			ToolMenus->UnregisterOwnerByName(GToolMenuOwner);
		}
	}
};

IMPLEMENT_MODULE(FDBDModkitGameEditorModule, DBDModkitGameEditor)

#undef LOCTEXT_NAMESPACE
