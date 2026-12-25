#include "SMapGeneratorWindow.h"
#include "CoreMinimal.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Editor.h"
#include "FileHelpers.h"
#include "Framework/Application/SlateApplication.h"
#include "MapGenerator.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "Misc/ScopedSlowTask.h"
#include "PaperTileMap.h"
#include "Styling/AppStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "DBDMapGenerator"

namespace
{
	const TCHAR* TileMapPathMarker = TEXT("/ProceduralLevelGeneration/TiledMaps/");
	const TCHAR* LowQualityLabel = TEXT("Low/Medium");
	const TCHAR* HighQualityLabel = TEXT("High/Ultra");
	constexpr int32 MaxPlayerCount = 5; // a full trial: four survivors and the killer
}

class SMapGeneratorWindow : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMapGeneratorWindow) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		QualityOptions.Add(MakeShared<FString>(HighQualityLabel));
		QualityOptions.Add(MakeShared<FString>(LowQualityLabel));
		SelectedQuality = QualityOptions[0];
		LoadTileMapEntries();
		ApplyFilter();

		ChildSlot
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(0.45f)
			.Padding(8.f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(SSearchBox)
					.OnTextChanged(this, &SMapGeneratorWindow::OnSearchChanged)
				]
				+ SVerticalBox::Slot()
				.FillHeight(1.f)
				.Padding(0.f, 6.f, 0.f, 0.f)
				[
					SAssignNew(ListView, SListView<FEntryPtr>)
					.ListItemsSource(&VisibleEntries)
					.SelectionMode(ESelectionMode::Single)
					.OnGenerateRow(this, &SMapGeneratorWindow::MakeRow)
					.OnSelectionChanged(this, &SMapGeneratorWindow::OnSelectionChanged)
				]
			]
			+ SHorizontalBox::Slot()
			.FillWidth(0.55f)
			.Padding(8.f)
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.f, 0.f, 0.f, 8.f)
				[
					SNew(STextBlock)
					.Text_Lambda([this]() -> FText
					{
						return Selected.IsValid()
							? FText::FromString(Selected->Folder + TEXT(" / ") + Selected->Name)
							: LOCTEXT("NoSelection", "No tilemap selected");
					})
					.Font(FAppStyle::GetFontStyle("PropertyWindow.BoldFont"))
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.f, 0.f, 0.f, 6.f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.f, 0.f, 8.f, 0.f)
					[
						SNew(STextBlock).Text(LOCTEXT("SeedLabel", "Seed"))
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					[
						SNew(SSpinBox<int32>)
						.MinValue(0)
						.MaxValue(2147483647)
						.Value_Lambda([this]() { return Seed; })
						.OnValueChanged_Lambda([this](int32 NewValue) { Seed = NewValue; })
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.Padding(8.f, 0.f, 0.f, 0.f)
					[
						SNew(SButton)
						.Text(LOCTEXT("RandomSeed", "Random"))
						.OnClicked(this, &SMapGeneratorWindow::OnRandomSeed)
					]
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.f, 0.f, 0.f, 6.f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.f, 0.f, 8.f, 0.f)
					[
						SNew(STextBlock).Text(LOCTEXT("PlayersLabel", "Players (survivors + killer)"))
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					[
						SNew(SSpinBox<int32>)
						.ToolTipText(LOCTEXT("PlayersTooltip", "Number of players in the match, the killer included: 5 is a full trial of four survivors and one killer. It sets the number of generators: 7 for five players, one fewer for each missing player."))
						.MinValue(1)
						.MaxValue(MaxPlayerCount)
						.Value_Lambda([this]() { return PlayerCount; })
						.OnValueChanged_Lambda([this](int32 NewValue) { PlayerCount = NewValue; })
					]
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.f, 0.f, 0.f, 6.f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.f, 0.f, 8.f, 0.f)
					[
						SNew(STextBlock).Text(LOCTEXT("LightingLabel", "Lighting quality"))
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					[
						SNew(SComboBox<FQualityPtr>)
						.OptionsSource(&QualityOptions)
						.InitiallySelectedItem(SelectedQuality)
						.OnGenerateWidget_Lambda([](FQualityPtr Item) -> TSharedRef<SWidget>
						{
							return SNew(STextBlock).Text(FText::FromString(*Item));
						})
						.OnSelectionChanged_Lambda([this](FQualityPtr Item, ESelectInfo::Type)
						{
							SelectedQuality = Item;
						})
						[
							SNew(STextBlock).Text_Lambda([this]() -> FText
							{
								return FText::FromString(SelectedQuality.IsValid() ? *SelectedQuality : FString());
							})
						]
					]
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.f, 0.f, 0.f, 6.f)
				[
					SNew(SCheckBox)
					.IsChecked_Lambda([this]() { return bPopulateElements ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bPopulateElements = State == ECheckBoxState::Checked; })
					[
						SNew(STextBlock).Text(LOCTEXT("ElementsLabel", "Populate gameplay elements (generators, hooks, pallets, ...)"))
					]
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.f, 0.f, 0.f, 6.f)
				[
					SNew(SCheckBox)
					.IsChecked_Lambda([this]() { return bPlaytest ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([this](ECheckBoxState State) { bPlaytest = State == ECheckBoxState::Checked; })
					[
						SNew(STextBlock).Text(LOCTEXT("PlaytestLabel", "Survivor play test"))
					]
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.f, 0.f, 0.f, 6.f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.f, 0.f, 8.f, 0.f)
					[
						SNew(STextBlock).Text(LOCTEXT("OutputLabel", "Output"))
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					[
						SAssignNew(OutputBox, SEditableTextBox)
						.OnTextChanged(this, &SMapGeneratorWindow::OnOutputChanged)
					]
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.f, 8.f, 0.f, 6.f)
				[
					SNew(SButton)
					.Text(LOCTEXT("GenerateButton", "Generate and Open"))
					.OnClicked(this, &SMapGeneratorWindow::OnGenerate)
				]
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text_Lambda([this]() { return Status; })
					.AutoWrapText(true)
				]
				+ SVerticalBox::Slot()
				.FillHeight(1.f)
				[
					SNew(SSpacer)
				]
			]
		];

		if (VisibleEntries.Num() > 0)
		{
			ListView->SetSelection(VisibleEntries[0]);
		}
		else
		{
			SetOutputPath(GetMapGeneratorDefaultOutput(FString()));
		}
	}

private:
	struct FTileMapEntry
	{
		FString Folder;
		FString Name;
		FSoftObjectPath Path;
	};
	using FEntryPtr = TSharedPtr<FTileMapEntry>;
	using FQualityPtr = TSharedPtr<FString>;

	void LoadTileMapEntries()
	{
		FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		IAssetRegistry& AssetRegistry = AssetRegistryModule.Get();
		AssetRegistry.WaitForCompletion();

		FARFilter Filter;
		Filter.ClassPaths.Add(UPaperTileMap::StaticClass()->GetClassPathName());
		TArray<FAssetData> Assets;
		AssetRegistry.GetAssets(Filter, Assets);
		Assets.RemoveAll([](const FAssetData& Asset) { return !Asset.PackageName.ToString().Contains(TileMapPathMarker, ESearchCase::IgnoreCase); });
		Assets.Sort([](const FAssetData& A, const FAssetData& B) { return A.GetObjectPathString() < B.GetObjectPathString(); });

		AllEntries.Reset();
		for (const FAssetData& Asset : Assets)
		{
			FEntryPtr Entry = MakeShared<FTileMapEntry>();
			const FString PackageName = Asset.PackageName.ToString();
			Entry->Folder = GetMapGeneratorTileMapFolder(PackageName);
			if (Entry->Folder.IsEmpty())
			{
				PackageName.RightChop(1).Split(TEXT("/"), &Entry->Folder, nullptr);
			}
			Entry->Name = Asset.AssetName.ToString();
			Entry->Path = Asset.GetSoftObjectPath();
			AllEntries.Add(Entry);
		}
	}

	void ApplyFilter()
	{
		VisibleEntries.Reset();
		for (const FEntryPtr& Entry : AllEntries)
		{
			const FString Label = Entry->Folder + TEXT(" / ") + Entry->Name;
			if (SearchText.IsEmpty() || Label.Contains(SearchText, ESearchCase::IgnoreCase))
			{
				VisibleEntries.Add(Entry);
			}
		}
		if (ListView.IsValid())
		{
			ListView->RequestListRefresh();
		}
	}

	TSharedRef<ITableRow> MakeRow(FEntryPtr Entry, const TSharedRef<STableViewBase>& Owner)
	{
		return SNew(STableRow<FEntryPtr>, Owner)
			[
				SNew(STextBlock).Text(FText::FromString(Entry->Folder + TEXT(" / ") + Entry->Name))
			];
	}

	void OnSelectionChanged(FEntryPtr Entry, ESelectInfo::Type)
	{
		Selected = Entry;
		if (Selected.IsValid() && !bOutputEdited)
		{
			SetOutputPath(GetMapGeneratorDefaultOutput(Selected->Name));
		}
	}

	void OnSearchChanged(const FText& Text)
	{
		SearchText = Text.ToString();
		ApplyFilter();
	}

	void OnOutputChanged(const FText& Text)
	{
		if (!bSettingOutput)
		{
			bOutputEdited = true;
		}
	}

	void SetOutputPath(const FString& Path)
	{
		bSettingOutput = true;
		OutputBox->SetText(FText::FromString(Path));
		bSettingOutput = false;
	}

	FReply OnRandomSeed()
	{
		Seed = FMath::RandRange(1, 999999);
		return FReply::Handled();
	}

	FReply OnGenerate()
	{
		if (!Selected.IsValid())
		{
			Status = LOCTEXT("SelectFirst", "Select a tilemap first.");
			return FReply::Handled();
		}
		const FString Output = OutputBox->GetText().ToString().TrimStartAndEnd();
		if (!FPackageName::IsValidLongPackageName(Output))
		{
			FMessageDialog::Open(EAppMsgType::Ok, LOCTEXT("InvalidOutput", "The output must be a long package path such as /Game/GeneratedMaps/Name."));
			return FReply::Handled();
		}
		if (FPackageName::DoesPackageExist(Output)
			&& FMessageDialog::Open(EAppMsgType::YesNo, FText::Format(LOCTEXT("OverwriteFormat", "{0} already exists. Overwrite?"), FText::FromString(Output))) != EAppReturnType::Yes)
		{
			return FReply::Handled();
		}
		if (!FEditorFileUtils::SaveDirtyPackages(true, true, false))
		{
			return FReply::Handled();
		}

		FMapGeneratorSettings Settings;
		Settings.TileMap = Selected->Path;
		Settings.Seed = Seed;
		Settings.OutputPackage = Output;
		Settings.bLowLighting = SelectedQuality.IsValid() && *SelectedQuality == LowQualityLabel;
		Settings.bPopulateElements = bPopulateElements;
		Settings.bPlaytest = bPlaytest;
		Settings.PlayerCount = PlayerCount;

		FString Error;
		bool bGenerated = false;
		{
			FScopedSlowTask SlowTask(1.f, LOCTEXT("GeneratingTask", "Generating map"));
			SlowTask.MakeDialog();
			bGenerated = GenerateMap(Settings, Error);
		}
		if (bGenerated)
		{
			Status = FText::FromString(FString::Printf(TEXT("Generated %s"), *Output));
		}
		else
		{
			Status = FText::FromString(Error);
			FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Error));
		}
		return FReply::Handled();
	}

	TArray<FEntryPtr> AllEntries;
	TArray<FEntryPtr> VisibleEntries;
	TArray<FQualityPtr> QualityOptions;
	FQualityPtr SelectedQuality;
	FEntryPtr Selected;
	TSharedPtr<SListView<FEntryPtr>> ListView;
	TSharedPtr<SEditableTextBox> OutputBox;
	FString SearchText;
	int32 Seed = 1;
	int32 PlayerCount = FMapGeneratorSettings().PlayerCount;
	bool bOutputEdited = false;
	bool bPopulateElements = true;
	bool bPlaytest = true;
	bool bSettingOutput = false;
	FText Status;
};

void OpenMapGeneratorWindow()
{
	static TWeakPtr<SWindow> GWindow;
	if (TSharedPtr<SWindow> Existing = GWindow.Pin())
	{
		Existing->BringToFront();
		return;
	}
	TSharedRef<SWindow> Window = SNew(SWindow)
		.Title(LOCTEXT("WindowTitle", "Map Generator"))
		.ClientSize(FVector2D(980.f, 640.f))
		.SizingRule(ESizingRule::UserSized);
	Window->SetContent(SNew(SMapGeneratorWindow));
	FSlateApplication::Get().AddWindow(Window);
	GWindow = Window;
}

#undef LOCTEXT_NAMESPACE
