using UnrealBuildTool;

// Editor-only code of the DBD profile: the Map Generator tool. Kept apart from DBDModkitGame, which Suzie loads during type generation.
public class DBDModkitGameEditor : ModuleRules
{
	public DBDModkitGameEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;
		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Core", "CoreUObject", "Engine", "Slate", "SlateCore", "InputCore", "ToolMenus", "UnrealEd", "LevelEditor",
			"AssetRegistry", "Paper2D", "GameplayTags", "Chaos", "ChaosCore", "PhysicsCore", "Suzie",
		});
	}
}
