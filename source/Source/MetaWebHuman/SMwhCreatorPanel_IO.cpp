// The Creator panel's Import tool (From DNA: a character file, a legacy MetaHuman's DNA, a DCC export, DNA files) and its Export tools (the
// character file and the share link, DCC Export, DNA Export, Geometry Export, Materials Export: Docs/IMPORT_EXPORT.md)

#include "SMwhCreatorPanelPrivate.h"
#include "MwhPage.h"
#include "MwhPageFolder.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SUniformGridPanel.h"

#define LOCTEXT_NAMESPACE "MwhCreatorPanel"

TSharedRef<SWidget> SMwhCreatorPanel::IOStatusBlock(bool bImport) const
{
	// (the last message is shown where it belongs: an import's on the Import panel, an export's on the Export tab's)
	auto Mine = [this, bImport]() { return Controller.IsValid() && Controller->IsIOMessageFromImport() == bImport; };
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(2.f, 8.f, 2.f, 2.f)
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f, true)).ColorAndOpacity(FSlateColor(MwhUi::AccentBlue)).AutoWrapText(true)
			.Text_Lambda([this]() { return Controller.IsValid() ? FText::FromString(Controller->GetIOStatus()) : FText::GetEmpty(); })
			.Visibility_Lambda([this, bImport]()
				{
					// (a running import's status on the Import panel, a running export's on the Export tab's)
					return Controller.IsValid() && !Controller->GetIOStatus().IsEmpty() && (bImport ? Controller->IsImporting() : Controller->IsExporting())
						? EVisibility::Visible : EVisibility::Collapsed;
				})
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(2.f, 4.f, 2.f, 6.f)
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true)
			.Text_Lambda([this]() { return Controller.IsValid() ? FText::FromString(Controller->GetIOMessage()) : FText::GetEmpty(); })
			.ColorAndOpacity_Lambda([this]()
				{
					return FSlateColor(Controller.IsValid() && Controller->IsIOMessageError() ? FLinearColor(1.f, 0.46f, 0.4f) : MwhUi::Ink);
				})
			.Visibility_Lambda([this, Mine]() { return Mine() && !Controller->GetIOMessage().IsEmpty() && Controller->GetIOStatus().IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildImport()
{
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	// The Creator's Import palette (MetaHumanCharacterEditorModeToolkit.cpp: From Custom Mesh, From Template, From Identity, From DNA, two to a row, their
	// tooltips from MetaHumanCharacterEditorCommands.cpp). From Template and From DNA are the ones this port has. In the Creator the others work on the
	// computer too, without the cloud: From Custom Mesh fits the head to any mesh; an Identity is an editor asset
	const bool bTemplate = Controller.IsValid() && Controller->IsTemplateTool();
	{
		struct FImportTool { FText Label; FText Tip; const TCHAR* Icon; bool bAvailable; bool bTemplate = false; };
		const FImportTool Tools[] = {
			{ LOCTEXT("ImportCustomMesh", "From Custom Mesh"), LOCTEXT("ImportCustomMeshTip", "Fits a MetaHuman to a head mesh of your own. Not in this version. From Template takes a MetaHuman's own mesh, From DNA a MetaHuman's shape."), TEXT("Tools/Tools_Import_FromCustomMesh"), false },
			{ LOCTEXT("ImportTemplate", "From Template"), LOCTEXT("ImportTemplateTip", "Reshape the character to a MetaHuman mesh that was changed in another program (.glb, .obj)."), TEXT("Tools/Tools_Import_FromTemplate"), true, true },
			{ LOCTEXT("ImportIdentity", "From Identity"), LOCTEXT("ImportIdentityTip", "Makes a MetaHuman from a MetaHuman Identity. Not in a browser: an Identity is an asset only the Unreal Editor opens."), TEXT("Tools/Tools_Import_FromIdentity"), false },
			{ LOCTEXT("ImportDna", "From DNA"), LOCTEXT("ImportDnaTip", "Import a MetaHuman directly from a DNA file."), TEXT("Tools/Tools_Import_FromDNA"), true },
		};
		TSharedRef<SUniformGridPanel> Palette = SNew(SUniformGridPanel).SlotPadding(FMargin(2.f));
		int32 Count = 0;
		for (const FImportTool& Tool : Tools)
		{
			Palette->AddSlot(Count % 2, Count / 2)
				[
					SNew(SMwhPaletteButton).Label(Tool.Label).Icon(Tool.Icon).Tip(Tool.Tip).Unavailable(!Tool.bAvailable).FontSize(8.5f)
					.Selected_Lambda([this, Tool]() { return Tool.bAvailable && Controller.IsValid() && Controller->IsTemplateTool() == Tool.bTemplate; })
					.OnClicked_Lambda([this, Tool]() { if (Controller.IsValid()) { Controller->OpenTemplateTool(Tool.bTemplate); } })
				];
			++Count;
		}
		Box->AddSlot().AutoHeight()[SNew(SBox).Padding(FMargin(0.f, 0.f, 8.f, 6.f))[Palette]];
	}
	if (bTemplate)
	{
		AddTemplateRows(Box);
		return Box;
	}
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("FromDNA", "From DNA"))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("ImportIntro", "Bring a MetaHuman in from files: choose them here, or drop them anywhere on the page. The character on screen is replaced (Ctrl+Z brings it back)."))];
	auto CanImport = [this]() { return Controller.IsValid() && Controller->IsViewReady() && !Controller->IsImporting() && !Controller->IsExporting(); };
	Box->AddSlot().AutoHeight().Padding(2.f, 2.f)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 6.f, 0.f)
			[
				SNew(SMwhButton).Text(LOCTEXT("ChooseFiles", "Choose Files...")).FontSize(10.f).MinWidth(112.f)
				.Tip(LOCTEXT("ChooseFilesTip", "Choose a .mwh file, a .dna file with its MigrationInfo.json, a .zip DCC export, or a MetaHuman mesh (.glb, .obj)"))
				.Enabled_Lambda(CanImport)
				.OnClicked_Lambda([this]() { if (Controller.IsValid()) { Controller->PickImportFiles(false); } })
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SMwhButton).Text(LOCTEXT("ChooseFolder", "Choose Folder...")).FontSize(10.f).MinWidth(112.f)
				.Tip(LOCTEXT("ChooseFolderTip", "Choose a folder, for example a MetaHuman's SourceAssets folder from a Bridge or Fab download"))
				.Enabled_Lambda(CanImport)
				.OnClicked_Lambda([this]() { if (Controller.IsValid()) { Controller->PickImportFiles(true); } })
			]
		];
	// The Creator's From DNA (SMetaHumanCharacterEditorImportFromDNAToolView): its two modes, the DNA Head and DNA Body rows, then Head Options and Advanced
	// (Mesh Fit) or Body Mesh and Body Joints (Replace), Apply. The rows hold the last DNA import's files too, so other options can be tried on them
	const bool bReplace = Controller.IsValid() && Controller->DnaOptions.bReplace;
	Box->AddSlot().AutoHeight().Padding(0.f, 6.f, 0.f, 2.f)[ImportModeRow([this](bool bPicked) { Controller->DnaOptions.bReplace = bPicked; }, [this]() { return Controller->DnaOptions.bReplace; })];
	Box->AddSlot().AutoHeight()[Hint(bReplace
		? LOCTEXT("DnaReplaceHint", "Takes DNA files exactly as they are, also where the MetaHuman's own shapes do not reach. With Import Whole Rig: the head, the body and their rigs. Without it: the body's mesh and joints; a head DNA beside it gives the neck, and the face stays as it is.")
		: LOCTEXT("DnaMeshFitHint", "Fits the face and the body to DNA files, with the options below. The look stays as it is. Files chosen or dropped as above are fitted at once, with the same options."))];
	for (const bool bBody : { false, true })
	{
		auto Name = [this, bBody]() { return Controller.IsValid() ? Controller->GetDnaFile(bBody) : FString(); };
		Box->AddSlot().AutoHeight()
			[
				PropertyRow(bBody ? LOCTEXT("DnaBodyFile", "DNA Body") : LOCTEXT("DnaHeadFile", "DNA Head"),
					SNew(SMwhButton).FontSize(9.f)
					.Text_Lambda([Name]() { const FString File = Name(); return File.IsEmpty() ? LOCTEXT("DnaChoose", "Choose...") : FText::FromString(File.Len() > 28 ? File.Left(25) + TEXT("...") : File); })
					.Enabled_Lambda([this, CanImport, bBody]() { return CanImport() && !(bBody && !Controller->DnaOptions.bReplace && Controller->DnaOptions.bIsolateHead); })
					.OnClicked_Lambda([this]() { if (Controller.IsValid()) { Controller->PickDnaFiles(); } }),
					[Name]() { return !Name().IsEmpty(); },
					[this, bBody]() { if (Controller.IsValid()) { Controller->ClearDnaFile(bBody); } },
					bBody ? LOCTEXT("DnaBodyFileTip", "The .dna file with the body to fit to. Choose it alone or together with the head's") : LOCTEXT("DnaHeadFileTip", "The .dna file with the head to fit to. Choose it alone or together with the body's"))
			];
	}
	auto Option = [this](bool AMwhSculptPlayerController::FDnaOptions::* Field)
	{
		return [this, Field]() { return Controller.IsValid() && Controller->DnaOptions.*Field; };
	};
	auto AddOption = [this, &Box, Option](const FText& Label, bool AMwhSculptPlayerController::FDnaOptions::* Field, const FText& OptionTip, TFunction<bool()> Usable)
	{
		const bool bDefault = AMwhSculptPlayerController::FDnaOptions().*Field;
		Box->AddSlot().AutoHeight()
			[
				SNew(SMwhTip).Tip(OptionTip).Usable_Lambda([Usable]() { return Usable(); })
				[
					Check(Label, Option(Field), [this, Field]() { if (Controller.IsValid()) { bool& bOn = Controller->DnaOptions.*Field; bOn = !bOn; } }, OptionTip,
						[Get = Option(Field), bDefault]() { return Get() != bDefault; })
				]
			];
	};
	// (plain headings, no folds: a folded one would take Apply away with it)
	auto AddHeading = [&Box](const FText& Text)
	{
		Box->AddSlot().AutoHeight().Padding(2.f, 6.f, 2.f, 2.f)[SNew(STextBlock).Text(Text).Font(MwhUi::Font(9.f, true)).ColorAndOpacity(FSlateColor(MwhUi::Ink))];
	};
	const auto Always = []() { return true; };
	const auto Aligns = Option(&AMwhSculptPlayerController::FDnaOptions::bAlignTranslation);
	if (bReplace)
	{
		// (the whole rig brings the mesh and the joints with it: the rows under it are off then, as in the Creator)
		const auto HasFile = [this]() { return Controller.IsValid() && (!Controller->GetDnaFile(/*bBody*/ true).IsEmpty() || !Controller->GetDnaFile(/*bBody*/ false).IsEmpty()); };
		const auto HasBody = [this]() { return Controller.IsValid() && !Controller->DnaOptions.bImportWholeRig && !Controller->GetDnaFile(/*bBody*/ true).IsEmpty(); };
		AddOption(LOCTEXT("DnaWholeRig", "Import Whole Rig"), &AMwhSculptPlayerController::FDnaOptions::bImportWholeRig,
			LOCTEXT("DnaWholeRigTip", "Takes the head and the body with their own rigs: joints, skin weights and blend shapes as the files have them, until you change the shape. The head keeps its place when the body changes later. Off: only the body changes, by the options below. Needs a DNA Head or a DNA Body"), HasFile);
		const auto Mesh = Option(&AMwhSculptPlayerController::FDnaOptions::bReplaceMesh);
		const auto Joints = Option(&AMwhSculptPlayerController::FDnaOptions::bReplaceBodyJoints);
		AddHeading(LOCTEXT("DnaBodyMesh", "Body Mesh"));
		AddOption(LOCTEXT("DnaReplaceMesh", "Replace Mesh"), &AMwhSculptPlayerController::FDnaOptions::bReplaceMesh,
			LOCTEXT("DnaReplaceMeshTip", "The body gets the DNA's mesh. Off: only its joints change. Needs a DNA Body, and Import Whole Rig off"), HasBody);
		AddOption(LOCTEXT("DnaAutoRigHelpers", "Auto-Rig Helper Joints"), &AMwhSculptPlayerController::FDnaOptions::bAutoRigHelperJoints,
			LOCTEXT("DnaAutoRigHelpersTip", "Moves the helper joints (twists, muscles) to fit the new mesh. Off: they stay where they are. Needs Replace Mesh"),
			[HasBody, Mesh]() { return HasBody() && Mesh(); });
		AddHeading(LOCTEXT("DnaBodyJoints", "Body Joints"));
		AddOption(LOCTEXT("DnaReplaceJoints", "Replace Body Joints"), &AMwhSculptPlayerController::FDnaOptions::bReplaceBodyJoints,
			LOCTEXT("DnaReplaceJointsTip", "The body gets the DNA's joints, their places and their directions. Off: only its mesh changes. Needs a DNA Body, and Import Whole Rig off"), HasBody);
		AddOption(LOCTEXT("DnaImportHelpers", "Import Helper Joints"), &AMwhSculptPlayerController::FDnaOptions::bImportHelperJoints,
			LOCTEXT("DnaImportHelpersTip", "Takes the helper joints (twists, muscles) from the DNA too, not only the skeleton's own. Needs Replace Body Joints"),
			[HasBody, Joints]() { return HasBody() && Joints(); });
	}
	else
	{
		AddHeading(LOCTEXT("DnaHeadOptions", "Head Options"));
		AddOption(LOCTEXT("DnaAlignScale", "Align Scale"), &AMwhSculptPlayerController::FDnaOptions::bAlignScale,
			LOCTEXT("DnaAlignScaleTip", "Brings the DNA's head to the size of a MetaHuman's. Off: it keeps its own size. Needs Align Translation"), Aligns);
		AddOption(LOCTEXT("DnaAlignRotation", "Align Rotation"), &AMwhSculptPlayerController::FDnaOptions::bAlignRotation,
			LOCTEXT("DnaAlignRotationTip", "Turns the DNA's head to face as the character does. Off: it keeps its own direction. Needs Align Translation"), Aligns);
		AddOption(LOCTEXT("DnaAlignTranslation", "Align Translation"), &AMwhSculptPlayerController::FDnaOptions::bAlignTranslation,
			LOCTEXT("DnaAlignTranslationTip", "Moves the DNA's head to the character's. Off: it is fitted where it is, neither turned nor scaled"), Always);
		AddHeading(LOCTEXT("DnaAdvanced", "Advanced"));
		AddOption(LOCTEXT("DnaEstimateJoints", "Estimate Joints from Mesh"), &AMwhSculptPlayerController::FDnaOptions::bEstimateJoints,
			LOCTEXT("DnaEstimateJointsTip", "Places the joints of the hands and the feet from the DNA Body's mesh"), Always);
		AddOption(LOCTEXT("DnaIsolateHead", "Isolate Head from Body"), &AMwhSculptPlayerController::FDnaOptions::bIsolateHead,
			LOCTEXT("DnaIsolateHeadTip", "Keeps the DNA's neck as it is, also when the body changes later: head and body may no longer meet. The DNA Body is not used. Off: the neck follows the body"), Always);
	}
	Box->AddSlot().AutoHeight().Padding(2.f, 6.f)
		[
			SNew(SBox).WidthOverride(190.f)
			[
				SNew(SMwhButton).Text(LOCTEXT("DnaApply", "Apply")).FontSize(10.f)
				.Tip(bReplace ? LOCTEXT("DnaReplaceApplyTip", "Take the DNA files as chosen above (Ctrl+Z brings the old character back)")
					: LOCTEXT("DnaApplyTip", "Fit the character to the DNA files with these options (Ctrl+Z brings the old one back)"))
				.Enabled_Lambda([this, CanImport]() { return CanImport() && Controller->CanApplyDna(); })
				.OnClicked_Lambda([this]() { if (Controller.IsValid()) { Controller->ApplyDna(); } })
			]
		];
	Box->AddSlot().AutoHeight()[IOStatusBlock(/*bImport*/ true)];
	// (what the port reads and does not read is its own explanation, not the Creator's: its two sections start folded, once)
	if (!bImportNotesInit)
	{
		bImportNotesInit = true;
		for (const FText& Section : { LOCTEXT("ImportReads", "What it reads"), LOCTEXT("ImportNot", "What it cannot read") })
		{
			Folded.Add(FoldId(EMwhPanel::Import, Section.ToString()));
		}
	}
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("ImportReads", "What it reads"))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("ImportReadsMwh", "A .mwh file: a character saved here (Export, Character File). Everything of it comes back exactly."))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("ImportReadsLegacy", "A MetaHuman of the old Creator, downloaded through Quixel Bridge or Fab (4.x): its .dna file and its MigrationInfo.json, from the MetaHuman's SourceAssets folder. The head is fitted to the DNA; the skin, eyes, makeup, hair and eyebrows come from MigrationInfo.json; the body is the fixed body it names. Its clothes are not read: it wears the Sports Set underwear."))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("ImportReadsDcc", "A MetaHuman Creator DCC export (a .zip with head.dna and body.dna): the head and the body are fitted to the DNA."))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("ImportReadsDna", "A head .dna and/or a body .dna: the Creator's From DNA tool. The face and body shapes are the DNA's; the look stays."))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("ImportReadsMesh", "A MetaHuman's own mesh (.glb, .obj), changed in another program: the Creator's From Template tool. The head and the body take its shape; the look stays. No vertex may be added or removed, and the UVs must stay as they were."))];
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("ImportNot", "What it cannot read"))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("ImportNotHint", "A MetaHuman Character asset (.uasset) cannot be opened in a browser: export it from the Unreal Editor (its Export tab: DCC Export or DNA Export) and bring those files. Of mesh files only a MetaHuman's own (.glb, .obj) can be opened, by From Template: From Custom Mesh is off. A MetaHuman Identity is an asset only the Unreal Editor opens."))];
	return Box;
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildExport(EMwhPanel Tool)
{
	using EKind = AMwhSculptPlayerController::FExportOptions::EKind;
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	auto CanExport = [this]() { return Controller.IsValid() && Controller->IsViewReady() && !Controller->IsImporting() && !Controller->IsExporting(); };
	FText TitleText, HintText, ButtonText, ButtonTip;
	EKind Kind = EKind::Character;
	switch (Tool)
	{
	case EMwhPanel::ExportDcc:
		TitleText = LOCTEXT("DccTitle", "DCC Export");
		HintText = LOCTEXT("DccHint", "The character for a DCC tool, laid out as the Creator does it: ExportManifest.json, a thumbnail, head.dna and body.dna (the rig: joints and their behaviour), Maps/ (the face's base colour, normal, cavity and wrinkle maps, the base colours and normals of the body, the eyes and the teeth, the eyelashes, and how the skin of head and body shines: SRMF) and Masks/ (where the wrinkles work). With them this port's own: the character as a .mwh file and its meshes as a .glb file. Freckles and accents are in the face's base colour, makeup only with Bake Make Up.");
		ButtonText = LOCTEXT("DccButton", "Export DCC Package");
		ButtonTip = LOCTEXT("DccButtonTip", "Download the DCC package, or write its files into a folder");
		Kind = EKind::Dcc;
		break;
	case EMwhPanel::ExportDna:
		TitleText = LOCTEXT("DnaTitle", "DNA Export");
		HintText = LOCTEXT("DnaHint", "The head and the body as .dna files, as the Creator's DNA export writes them (source coordinate system): the shape, the joints and the rig's behaviour for the head. The head's rig is a joints rig (no blend shapes). Two files come in one ZIP.");
		ButtonText = LOCTEXT("DnaButton", "Export DNA");
		ButtonTip = LOCTEXT("DnaButtonTip", "Download the DNA files");
		Kind = EKind::Dna;
		break;
	case EMwhPanel::ExportGeometry:
		TitleText = LOCTEXT("GeometryTitle", "Geometry Export");
		HintText = LOCTEXT("GeometryHint", "The character's meshes as a .glb file (meters, Y up, facing +Z), on their skeleton and with their skin weights, so that they can be posed: the head with its eyes, eyelashes and teeth, and the body, at the highest detail (LOD 0). Head and body share one skeleton. Full Body is the two joined, in a file of its own; more than one file comes as a ZIP. The rig's controls are in the DNA export. The hair and the clothes the character wears are not included.");
		ButtonText = LOCTEXT("GeometryButton", "Export Geometry");
		ButtonTip = LOCTEXT("GeometryButtonTip", "Download the meshes with their skeleton");
		Kind = EKind::Geometry;
		break;
	case EMwhPanel::ExportMaterials:
		TitleText = LOCTEXT("MaterialsTitle", "Materials Export");
		HintText = LOCTEXT("MaterialsHint", "The face's skin textures as PNG files in one ZIP: Basecolor (with the skin tone applied), Normal and Cavity, and the wrinkle maps Basecolor_Animated CM1 to CM3 and Normal_Animated WM1 to WM3, which hold differences that a rig blends in. Makeup, freckles and accents are not baked into them (they are in the character file). The first three have the size of the skin the viewport shows: 2K, or 4K when Rendering Quality > Skin Textures has loaded it; the wrinkle maps are 1K.");
		ButtonText = LOCTEXT("MaterialsButton", "Export Materials");
		ButtonTip = LOCTEXT("MaterialsButtonTip", "Download the face textures as PNG files");
		Kind = EKind::Textures;
		break;
	default:
		TitleText = LOCTEXT("CharacterTitle", "Character File");
		HintText = LOCTEXT("CharacterHint", "Saves the character as a .mwh file, the current format of this port: the face and the body exactly as they are, the look (skin, eyes, makeup, teeth), the hair and the clothes. Import opens it again and the result is the same character. Take it to another browser, or keep it as a backup.");
		ButtonText = LOCTEXT("CharacterButton", "Save Character");
		ButtonTip = LOCTEXT("CharacterButtonTip", "Download the character as a .mwh file");
		Kind = EKind::Character;
		break;
	}
	Box->AddSlot().AutoHeight()[Title(TitleText)];
	Box->AddSlot().AutoHeight()[Hint(HintText)];
	// (what the tool's button asks for, as the boxes stand)
	auto Chosen = [this, Kind]()
	{
		AMwhSculptPlayerController::FExportOptions Options;
		Options.Kind = Kind;
		Options.bDnaHead = bExportDnaHead;
		Options.bDnaBody = bExportDnaBody;
		Options.bGeometryHead = bExportGeometryHead;
		Options.bGeometryBody = bExportGeometryBody;
		Options.bGeometryMerged = bExportGeometryMerged;
		Options.bCompressInZip = bExportDccZip;
		Options.bBakeMakeup = bExportDccMakeup;
		Options.ArchiveName = ExportArchiveName;
		return Options;
	};
	if (Tool == EMwhPanel::ExportDcc)
	{
		// (the Creator's option is off at first, with a folder to name before its button works; a page saves a file, so here it is on)
		const bool bCanUseFolder = MwhPage::CanSaveToFolder() || !MwhPage::CanTransferFiles();
		if (!bCanUseFolder)
		{
			bExportDccZip = true;
		}
		const FText ZipTip = bCanUseFolder
			? LOCTEXT("DccZipTip", "One ZIP file. Off: you pick a folder and the files are written into it, in a folder with the character's name")
			: LOCTEXT("DccZipOnlyTip", "This browser cannot write into a folder (Chrome and Edge on a computer can), so the files come as one ZIP");
		Box->AddSlot().AutoHeight()
			[
				Check(LOCTEXT("DccMakeup", "Bake Make Up"), [this]() { return bExportDccMakeup; }, [this]() { bExportDccMakeup = !bExportDccMakeup; },
					LOCTEXT("DccMakeupTip", "Put the makeup into the face's base colour and shine. Off: the skin without makeup"), [this]() { return bExportDccMakeup; })
			];
		Box->AddSlot().AutoHeight()
			[
				SNew(SMwhTip).Tip(ZipTip).Usable(bCanUseFolder)
				[
					Check(LOCTEXT("DccZip", "Compress in Zip File"), [this]() { return bExportDccZip; }, [this]() { bExportDccZip = !bExportDccZip; }, ZipTip, [this]() { return !bExportDccZip; })
				]
			];
		Box->AddSlot().AutoHeight()
			[
				SNew(SBox).Visibility_Lambda([this]() { return bExportDccZip ? EVisibility::Visible : EVisibility::Collapsed; })
				[
					PropertyRow(LOCTEXT("DccArchive", "Archive Name"),
						SNew(SEditableTextBox).Style(&MwhCreatorPanel::TextBoxStyle()).Font(MwhUi::Font(10.f)).MaximumLength(AMwhSculptPlayerController::MaxNameLength)
						.Text_Lambda([this, Cache = MakeShared<MwhUi::TCachedText<FString>>()]() { return Cache->Get(ExportArchiveName, [this]() { return FText::FromString(ExportArchiveName); }); })
						.HintText_Lambda([this, Cache = MakeShared<MwhUi::TCachedText<FString>>()]()
							{
								const FString Name = Controller.IsValid() ? Controller->GetCharacterName() : FString();
								return Cache->Get(Name, [&Name]() { return FText::FromString(Name); });
							})
						.SelectAllTextWhenFocused(true).RevertTextOnEscape(true)
						.OnTextCommitted_Lambda([this](const FText& Text, ETextCommit::Type Commit)
							{
								if (Commit != ETextCommit::OnCleared)
								{
									ExportArchiveName = Text.ToString().TrimStartAndEnd();
								}
								if (Commit == ETextCommit::OnEnter)
								{
									MwhUi::ReturnKeysToViewport();
								}
							}),
						[this]() { return !ExportArchiveName.IsEmpty(); }, [this]() { ExportArchiveName.Reset(); },
						LOCTEXT("DccArchiveTip", "The ZIP file's name. Empty: the character's name"))
				]
			];
	}
	else if (Tool == EMwhPanel::ExportDna)
	{
		Box->AddSlot().AutoHeight()[Check(LOCTEXT("DnaHead", "DNA Head"), [this]() { return bExportDnaHead; }, [this]() { bExportDnaHead = !bExportDnaHead; })];
		Box->AddSlot().AutoHeight()[Check(LOCTEXT("DnaBody", "DNA Body"), [this]() { return bExportDnaBody; }, [this]() { bExportDnaBody = !bExportDnaBody; })];
	}
	else if (Tool == EMwhPanel::ExportGeometry)
	{
		Box->AddSlot().AutoHeight()[Check(LOCTEXT("GeoHead", "Head Skeletal Mesh"), [this]() { return bExportGeometryHead; }, [this]() { bExportGeometryHead = !bExportGeometryHead; })];
		Box->AddSlot().AutoHeight()[Check(LOCTEXT("GeoBody", "Body Skeletal Mesh"), [this]() { return bExportGeometryBody; }, [this]() { bExportGeometryBody = !bExportGeometryBody; })];
		Box->AddSlot().AutoHeight()[Check(LOCTEXT("GeoMerged", "Full Body Skeletal Mesh"), [this]() { return bExportGeometryMerged; },
			[this]() { bExportGeometryMerged = !bExportGeometryMerged; })];
	}
	else if (Tool == EMwhPanel::ExportMaterials)
	{
		Box->AddSlot().AutoHeight().Padding(2.f, 2.f)
			[
				SNew(STextBlock).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink)).AutoWrapText(true)
				.Text_Lambda([this]() { return Controller.IsValid() && Controller->IsSkin4kShown() ? LOCTEXT("MapsAre4k", "The maps are 4096 px (the 4K skin set is on the skin).") : LOCTEXT("MapsAre2k", "The maps are 2048 px (the 2K skin set is on the skin: while the 4K set is still on its way, or when Skin Textures is set to 2K, or the browser's memory is short)."); })
			];
	}
	Box->AddSlot().AutoHeight().Padding(2.f, 6.f)
		[
			SNew(SBox).WidthOverride(190.f)
			[
				SNew(SMwhButton).Text(ButtonText).FontSize(10.f).Tip(ButtonTip).Enabled_Lambda([this, CanExport, Chosen]() { return CanExport() && !Controller->WhyNoExport(Chosen()); })
				.OnClicked_Lambda([this, Chosen]()
					{
						if (Controller.IsValid())
						{
							Controller->StartExport(Chosen());
						}
					})
			]
		];
	// (a button that is off says why, as the Creator's does)
	Box->AddSlot().AutoHeight().Padding(2.f, 0.f, 2.f, 4.f)
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink)).AutoWrapText(true)
			.Text_Lambda([this, Chosen]()
				{
					const TCHAR* const Why = Controller.IsValid() ? Controller->WhyNoExport(Chosen()) : nullptr;
					return Why ? FText::FromString(Why) : FText::GetEmpty();
				})
			.Visibility_Lambda([this, Chosen]() { return Controller.IsValid() && Controller->WhyNoExport(Chosen()) ? EVisibility::Visible : EVisibility::Collapsed; })
		];
	Box->AddSlot().AutoHeight()[IOStatusBlock(/*bImport*/ false)];
	if (Kind == EKind::Character)
	{
		// the character as a link: the edits from its preset in the address, nothing uploaded or stored; a long one is offered as the file above
		Box->AddSlot().AutoHeight().Padding(0.f, 10.f, 0.f, 0.f)[Title(LOCTEXT("ShareTitle", "Share as a Link"))];
		Box->AddSlot().AutoHeight()[Hint(LOCTEXT("ShareHint", "A link that opens this character: what you changed from its preset, packed into the address. Nothing is uploaded or stored anywhere. Many edits (the body's in particular) make a long link: then save the character file instead."))];
		Box->AddSlot().AutoHeight().Padding(2.f, 6.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 6.f, 0.f)
				[
					SNew(SBox).WidthOverride(120.f)
					[
						SNew(SMwhButton).Text(LOCTEXT("ShareMake", "Make Link")).FontSize(10.f).Tip(LOCTEXT("ShareMakeTip", "Make the link of the character as it is now"))
						.Enabled_Lambda([this, CanExport]() { return CanExport() && !Controller->IsMakingShareLink(); })
						.OnClicked_Lambda([this]() { if (Controller.IsValid()) { Controller->MakeShareLink(); } })
					]
				]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SBox).WidthOverride(120.f)
					[
						SNew(SMwhButton).Text(LOCTEXT("ShareCopy", "Copy Link")).FontSize(10.f).Tip(LOCTEXT("ShareCopyTip", "Put the link on the clipboard"))
						.Enabled_Lambda([this]() { return Controller.IsValid() && Controller->IsShareLinkCurrent() && !Controller->IsShareLinkLong(); })
						.OnClicked_Lambda([this]() { if (Controller.IsValid()) { Controller->CopyShareLink(); } })
					]
				]
			];
		// (a link too long to share: the character file, offered right there)
		Box->AddSlot().AutoHeight().Padding(2.f, 4.f)
			[
				SNew(SBox).WidthOverride(190.f)
				.Visibility_Lambda([this]() { return Controller.IsValid() && Controller->IsShareLinkCurrent() && Controller->IsShareLinkLong() ? EVisibility::Visible : EVisibility::Collapsed; })
				[
					SNew(SMwhButton).Text(LOCTEXT("ShareFile", "Save Character File")).FontSize(10.f).Tip(LOCTEXT("CharacterButtonTip", "Download the character as a .mwh file"))
					.Enabled_Lambda(CanExport)
					.OnClicked_Lambda([this]()
						{
							if (Controller.IsValid())
							{
								AMwhSculptPlayerController::FExportOptions Options;
								Options.Kind = AMwhSculptPlayerController::FExportOptions::EKind::Character;
								Controller->StartExport(Options);
							}
						})
				]
			];
		Box->AddSlot().AutoHeight().Padding(2.f, 2.f)
			[
				SNew(STextBlock).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink)).AutoWrapText(true)
				.WrappingPolicy(ETextWrappingPolicy::AllowPerCharacterWrapping)
				.Text_Lambda([this]()
					{
						if (!Controller.IsValid())
						{
							return FText::GetEmpty();
						}
						const FString& Link = Controller->GetShareLink();
						if (Controller->IsMakingShareLink())
						{
							return LOCTEXT("ShareMaking", "Making the link...");
						}
						if (!Controller->GetShareError().IsEmpty())
						{
							return FText::FromString(FString::Printf(TEXT("The link could not be made: %s."), *Controller->GetShareError()));
						}
						if (Link.IsEmpty())
						{
							return FText::GetEmpty();
						}
						if (!Controller->IsShareLinkCurrent())
						{
							return LOCTEXT("ShareStale", "The character has changed since this link was made: make it again to share it as it is now.");
						}
						if (Controller->IsShareLinkLong())
						{
							return FText::FromString(FString::Printf(TEXT("This character's edits make a long link (%s characters): too long to share well. Save the character file instead and send that: it opens as the same character."),
								*FText::AsNumber(Link.Len()).ToString()));
						}
						return FText::FromString(FString::Printf(TEXT("%s characters: %s"), *FText::AsNumber(Link.Len()).ToString(), *Link));
					})
			];
	}
	return Box;
}

#undef LOCTEXT_NAMESPACE
