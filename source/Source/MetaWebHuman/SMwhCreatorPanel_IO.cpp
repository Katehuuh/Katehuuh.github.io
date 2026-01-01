// The Creator panel's Import tool (From DNA: a character file, a legacy MetaHuman's DNA, a DCC export, DNA files) and its Export tools (the
// character file and the share link, DCC Export, DNA Export, Geometry Export, Materials Export: Docs/IMPORT_EXPORT.md)

#include "SMwhCreatorPanelPrivate.h"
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
	// tooltips from MetaHumanCharacterEditorCommands.cpp). From DNA is the one this port has; the others need tools a browser does not have
	{
		struct FImportTool { FText Label; FText Tip; const TCHAR* Icon; bool bAvailable; };
		const FImportTool Tools[] = {
			{ LOCTEXT("ImportCustomMesh", "From Custom Mesh"), LOCTEXT("ImportCustomMeshTip", "Not available in the browser (Create a MetaHuman by uploading your own 3D mesh): it needs the Creator's mesh fitting service."), TEXT("Tools/Tools_Import_FromCustomMesh"), false },
			{ LOCTEXT("ImportTemplate", "From Template"), LOCTEXT("ImportTemplateTip", "Not available in the browser (Generate a MetaHuman starting from a predefined template shape): it needs the Creator's template fitting."), TEXT("Tools/Tools_Import_FromTemplate"), false },
			{ LOCTEXT("ImportIdentity", "From Identity"), LOCTEXT("ImportIdentityTip", "Not available in the browser (Create a MetaHuman derived from an existing MetaHuman Identity asset): an Identity is an Unreal Engine asset."), TEXT("Tools/Tools_Import_FromIdentity"), false },
			{ LOCTEXT("ImportDna", "From DNA"), LOCTEXT("ImportDnaTip", "Import a MetaHuman directly from a DNA file."), TEXT("Tools/Tools_Import_FromDNA"), true },
		};
		TSharedRef<SUniformGridPanel> Palette = SNew(SUniformGridPanel).SlotPadding(FMargin(2.f));
		int32 Count = 0;
		for (const FImportTool& Tool : Tools)
		{
			Palette->AddSlot(Count % 2, Count / 2)
				[
					SNew(SMwhPaletteButton).Label(Tool.Label).Icon(Tool.Icon).Tip(Tool.Tip).Unavailable(!Tool.bAvailable).FontSize(8.5f)
					.Selected_Lambda([bAvailable = Tool.bAvailable]() { return bAvailable; })
				];
			++Count;
		}
		Box->AddSlot().AutoHeight()[SNew(SBox).Padding(FMargin(0.f, 0.f, 8.f, 6.f))[Palette]];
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
				.Tip(LOCTEXT("ChooseFilesTip", "Choose a .mwh file, a .dna file with its MigrationInfo.json, or a .zip DCC export"))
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
	Box->AddSlot().AutoHeight()[IOStatusBlock(/*bImport*/ true)];
	// (what the port reads and does not read is its own explanation, not the Creator's: its two sections start folded, once)
	if (!bImportNotesInit)
	{
		bImportNotesInit = true;
		for (const FText& Section : { LOCTEXT("ImportReads", "What it reads"), LOCTEXT("ImportNot", "Not in this port") })
		{
			Folded.Add(FoldId(EMwhPanel::Import, Section.ToString()));
		}
	}
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("ImportReads", "What it reads"))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("ImportReadsMwh", "A .mwh file: a character saved here (Export, Character File). Everything of it comes back exactly."))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("ImportReadsLegacy", "A MetaHuman of the old Creator, downloaded through Quixel Bridge or Fab (4.x): its .dna file and its MigrationInfo.json, from the MetaHuman's SourceAssets folder. The head is fitted to the DNA; the skin, eyes, makeup, hair and eyebrows come from MigrationInfo.json; the body is the fixed body it names. Its clothes are not read: it wears the Sports Set underwear."))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("ImportReadsDcc", "A MetaHuman Creator DCC export (a .zip with head.dna and body.dna): the head and the body are fitted to the DNA."))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("ImportReadsDna", "A head .dna and/or a body .dna: the Creator's From DNA tool. The face and body shapes are the DNA's; the look stays."))];
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("ImportNot", "Not in this port"))];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("ImportNotHint", "A MetaHuman Character asset (.uasset) cannot be opened in a browser: export it from the Unreal Editor (its Export tab: DCC Export or DNA Export) and bring those files. From Identity, From Template and From Custom Mesh need tools this port does not have."))];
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
		HintText = LOCTEXT("DccHint", "One ZIP for a DCC pipeline, in the Creator's DCC export layout: ExportManifest.json, head.dna and body.dna (the rig: joints and their behaviour), Maps/ (the face's textures as PNG files), and this port's own: the character as a .mwh file and the geometry as a .glb file.");
		ButtonText = LOCTEXT("DccButton", "Export DCC Package");
		ButtonTip = LOCTEXT("DccButtonTip", "Download the DCC package as a ZIP file");
		Kind = EKind::Dcc;
		break;
	case EMwhPanel::ExportDna:
		TitleText = LOCTEXT("DnaTitle", "DNA Export");
		HintText = LOCTEXT("DnaHint", "The head and the body as .dna files, as the Creator's DNA export writes them (source coordinate system): the shape, the joints and the rig's behaviour for the head. The head's rig is a joints rig (no blend shapes). Both in one ZIP.");
		ButtonText = LOCTEXT("DnaButton", "Export DNA");
		ButtonTip = LOCTEXT("DnaButtonTip", "Download the DNA files");
		Kind = EKind::Dna;
		break;
	case EMwhPanel::ExportGeometry:
		TitleText = LOCTEXT("GeometryTitle", "Geometry Export");
		HintText = LOCTEXT("GeometryHint", "The character's meshes as one .glb file (meters, Y up, facing +Z): head, eyes, eyelashes, teeth and the rest of the head, and the body, with their normals and texture coordinates. Highest detail (LOD 0). No skeleton: the rig is in the DNA export. The hair and the clothes the character wears are not included: only the body and the head's own meshes.");
		ButtonText = LOCTEXT("GeometryButton", "Export Geometry");
		ButtonTip = LOCTEXT("GeometryButtonTip", "Download the geometry as a .glb file");
		Kind = EKind::Geometry;
		break;
	case EMwhPanel::ExportMaterials:
		TitleText = LOCTEXT("MaterialsTitle", "Materials Export");
		HintText = LOCTEXT("MaterialsHint", "The face's skin textures as PNG files in one ZIP: Head_Basecolor (the albedo with the skin tone applied), Head_Normal and Head_Cavity. Makeup, freckles and accents are not baked into them (they are in the character file). The size is the skin texture the viewport shows: 2K, or 4K when Rendering Quality > Skin Textures has loaded it.");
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
	if (Tool == EMwhPanel::ExportDna)
	{
		Box->AddSlot().AutoHeight()[Check(LOCTEXT("DnaHead", "DNA Head"), [this]() { return bExportDnaHead; }, [this]() { bExportDnaHead = !bExportDnaHead; })];
		Box->AddSlot().AutoHeight()[Check(LOCTEXT("DnaBody", "DNA Body"), [this]() { return bExportDnaBody; }, [this]() { bExportDnaBody = !bExportDnaBody; })];
	}
	else if (Tool == EMwhPanel::ExportGeometry)
	{
		Box->AddSlot().AutoHeight()[Check(LOCTEXT("GeoHead", "Head"), [this]() { return bExportGeometryHead; }, [this]() { bExportGeometryHead = !bExportGeometryHead; })];
		Box->AddSlot().AutoHeight()[Check(LOCTEXT("GeoBody", "Body"), [this]() { return bExportGeometryBody; }, [this]() { bExportGeometryBody = !bExportGeometryBody; })];
		Box->AddSlot().AutoHeight()[Check(LOCTEXT("GeoMerged", "Full Body (head and body as one mesh)"), [this]() { return bExportGeometryMerged; },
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
				SNew(SMwhButton).Text(ButtonText).FontSize(10.f).Tip(ButtonTip).Enabled_Lambda(CanExport)
				.OnClicked_Lambda([this, Kind]()
					{
						if (!Controller.IsValid())
						{
							return;
						}
						AMwhSculptPlayerController::FExportOptions Options;
						Options.Kind = Kind;
						Options.bDnaHead = bExportDnaHead;
						Options.bDnaBody = bExportDnaBody;
						Options.bGeometryHead = bExportGeometryHead;
						Options.bGeometryBody = bExportGeometryBody;
						Options.bGeometryMerged = bExportGeometryMerged;
						Controller->StartExport(Options);
					})
			]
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
