// The Creator panel's Import > From Template (SMetaHumanCharacterEditorImportFromTemplateToolView: its rows, their order and their defaults), and the
// switch between Mesh Fit and Replace that it shares with From DNA

#include "SMwhCreatorPanelPrivate.h"

#define LOCTEXT_NAMESPACE "MwhCreatorPanel"

TSharedRef<SWidget> SMwhCreatorPanel::ImportModeRow(TFunction<void(bool)> SetReplace, TFunction<bool()> IsReplace)
{
	return ButtonRow({ LOCTEXT("ImportMeshFit", "Mesh Fit"), LOCTEXT("ImportReplace", "Replace") },
		[this, SetReplace](int32 Mode)
		{
			if (Controller.IsValid())
			{
				SetReplace(Mode == 1);
				Refresh();
			}
		},
		[this, IsReplace](int32 Mode) { return Controller.IsValid() && IsReplace() == (Mode == 1); });
}

void SMwhCreatorPanel::AddTemplateRows(const TSharedRef<SVerticalBox>& Box)
{
	using FOptions = AMwhSculptPlayerController::FTemplateOptions;
	const bool bReplace = Controller.IsValid() && Controller->TemplateOptions.bReplace;
	auto CanImport = [this]() { return Controller.IsValid() && Controller->IsViewReady() && !Controller->IsImporting() && !Controller->IsExporting(); };
	auto Has = [this](EMwhTemplateSlot Slot) { return Controller.IsValid() && !Controller->GetTemplateFile(Slot).IsEmpty(); };
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("FromTemplate", "From Template"))];
	Box->AddSlot().AutoHeight().Padding(0.f, 2.f)[ImportModeRow([this](bool bPicked) { Controller->TemplateOptions.bReplace = bPicked; }, [this]() { return Controller->TemplateOptions.bReplace; })];
	Box->AddSlot().AutoHeight()[Hint(bReplace
		? LOCTEXT("TemplateReplaceHint", "Gives the body the mesh of a file exactly as it is, also where the MetaHuman's own shapes do not reach. Its joints stay. The face stays as it is.")
		: LOCTEXT("TemplateFitHint", "Reshapes the character to a MetaHuman mesh that was changed in another program: export one (Export, Geometry Export), change its shape there, save it as .glb or .obj and choose it here. Its vertices and its UVs must stay."))];

	auto AddHeading = [&Box](const FText& Text)
	{
		Box->AddSlot().AutoHeight().Padding(2.f, 6.f, 2.f, 2.f)[SNew(STextBlock).Text(Text).Font(MwhUi::Font(9.f, true)).ColorAndOpacity(FSlateColor(MwhUi::Ink))];
	};
	auto AddFile = [this, &Box, CanImport](const FText& Label, EMwhTemplateSlot Slot, const FText& FileTip, TFunction<bool()> Usable)
	{
		auto Name = [this, Slot]() { return Controller.IsValid() ? Controller->GetTemplateFile(Slot) : FString(); };
		Box->AddSlot().AutoHeight()
			[
				PropertyRow(Label,
					SNew(SMwhButton).FontSize(9.f).Tip(FileTip)
					.Text_Lambda([Name]() { const FString File = Name(); return File.IsEmpty() ? LOCTEXT("DnaChoose", "Choose...") : FText::FromString(File.Len() > 28 ? File.Left(25) + TEXT("...") : File); })
					.Enabled_Lambda([CanImport, Usable]() { return CanImport() && Usable(); })
					.OnClicked_Lambda([this, Slot]() { if (Controller.IsValid()) { Controller->PickTemplateFile(Slot); } }),
					[Name]() { return !Name().IsEmpty(); },
					[this, Slot]() { if (Controller.IsValid()) { Controller->ClearTemplateFile(Slot); } },
					FileTip)
			];
	};
	auto AddOption = [this, &Box](const FText& Label, bool FOptions::* Field, const FText& OptionTip, TFunction<bool()> Usable)
	{
		const bool bDefault = FOptions().*Field;
		auto Get = [this, Field]() { return Controller.IsValid() && Controller->TemplateOptions.*Field; };
		Box->AddSlot().AutoHeight()
			[
				SNew(SMwhTip).Tip(OptionTip).Usable_Lambda([Usable]() { return Usable(); })
				[
					Check(Label, Get, [this, Field]() { if (Controller.IsValid()) { bool& bOn = Controller->TemplateOptions.*Field; bOn = !bOn; } }, OptionTip,
						[Get, bDefault]() { return Get() != bDefault; })
				]
			];
	};
	const auto Always = []() { return true; };
	const auto HasHead = [Has]() { return Has(EMwhTemplateSlot::Head); };
	const auto HasBody = [Has]() { return Has(EMwhTemplateSlot::Body); };

	AddHeading(LOCTEXT("TemplateAssets", "Assets"));
	if (!bReplace)
	{
		AddFile(LOCTEXT("TemplateHead", "Head Mesh"), EMwhTemplateSlot::Head,
			LOCTEXT("TemplateHeadTip", "The .glb or .obj file with the head. Eyes and teeth in the same file are taken with it"), Always);
		AddHeading(LOCTEXT("TemplateHeadParts", "Head Mesh Parts"));
		AddFile(LOCTEXT("TemplateLeftEye", "Left Eye Mesh"), EMwhTemplateSlot::LeftEye, LOCTEXT("TemplateLeftEyeTip", "The file with the left eye, if the head's file has none. Needs a Head Mesh"), HasHead);
		AddFile(LOCTEXT("TemplateRightEye", "Right Eye Mesh"), EMwhTemplateSlot::RightEye, LOCTEXT("TemplateRightEyeTip", "The file with the right eye, if the head's file has none. Needs a Head Mesh"), HasHead);
		AddFile(LOCTEXT("TemplateTeeth", "Teeth Mesh"), EMwhTemplateSlot::Teeth, LOCTEXT("TemplateTeethTip", "The file with the teeth, if the head's file has none. Needs a Head Mesh"), HasHead);
	}
	AddFile(LOCTEXT("TemplateBody", "Body Mesh"), EMwhTemplateSlot::Body, LOCTEXT("TemplateBodyTip", "The .glb or .obj file with the body"),
		[this]() { return Controller.IsValid() && (Controller->TemplateOptions.bReplace || !Controller->TemplateOptions.bIsolateHead); });
	if (bReplace)
	{
		AddFile(LOCTEXT("TemplateNeck", "Head Mesh for Neck Region"), EMwhTemplateSlot::Head,
			LOCTEXT("TemplateNeckTip", "The file with the head that belongs to the body: the neck follows it. Without one the neck follows the body"), Always);
	}
	AddOption(LOCTEXT("TemplateByUvs", "Match Vertices by UVs"), &FOptions::bMatchByUvs,
		LOCTEXT("TemplateByUvsTip", "Finds each of the MetaHuman's vertices by its UV coordinates: programs often save vertices in another order. Off: takes them in the file's order"), Always);

	if (!bReplace)
	{
		const auto Aligns = [this]() { return Controller.IsValid() && Controller->TemplateOptions.bAlignTranslation; };
		AddHeading(LOCTEXT("DnaHeadOptions", "Head Options"));
		AddOption(LOCTEXT("DnaAlignScale", "Align Scale"), &FOptions::bAlignScale,
			LOCTEXT("TemplateAlignScaleTip", "Brings the mesh's head to the size of the character's. Off: it keeps its own size. Needs Align Translation"), Aligns);
		AddOption(LOCTEXT("DnaAlignRotation", "Align Rotation"), &FOptions::bAlignRotation,
			LOCTEXT("TemplateAlignRotationTip", "Turns the mesh's head to face as the character does. Off: it keeps its own direction. Needs Align Translation"), Aligns);
		AddOption(LOCTEXT("DnaAlignTranslation", "Align Translation"), &FOptions::bAlignTranslation,
			LOCTEXT("TemplateAlignTranslationTip", "Moves the mesh's head to the character's. Off: it is fitted where it is, neither turned nor scaled"), Always);
		AddHeading(LOCTEXT("TemplateBodyOptions", "Body Options"));
		AddOption(LOCTEXT("TemplateAPose", "Target Mesh is in Metahuman A-pose"), &FOptions::bInAPose,
			LOCTEXT("TemplateAPoseTip", "The body mesh stands as an exported MetaHuman does, its arms held out and down. Off: it stands in another way and is brought into that pose"), Always);
		AddHeading(LOCTEXT("DnaAdvanced", "Advanced"));
		AddOption(LOCTEXT("DnaEstimateJoints", "Estimate Joints from Mesh"), &FOptions::bEstimateJoints,
			LOCTEXT("TemplateEstimateJointsTip", "Places the joints of the hands and the feet from the Body Mesh"), Always);
		AddOption(LOCTEXT("DnaIsolateHead", "Isolate Head from Body"), &FOptions::bIsolateHead,
			LOCTEXT("TemplateIsolateHeadTip", "Keeps the mesh's neck as it is, also when the body changes later: head and body may no longer meet. The Body Mesh is not used. Off: the neck follows the body"), Always);
	}
	else
	{
		const auto Never = []() { return false; };
		const auto Mesh = [this]() { return Controller.IsValid() && Controller->TemplateOptions.bReplaceMesh; };
		AddHeading(LOCTEXT("DnaBodyMesh", "Body Mesh"));
		AddOption(LOCTEXT("DnaReplaceMesh", "Replace Mesh"), &FOptions::bReplaceMesh, LOCTEXT("TemplateReplaceMeshTip", "The body gets the file's mesh. Needs a Body Mesh"), HasBody);
		AddOption(LOCTEXT("DnaAutoRigHelpers", "Auto-Rig Helper Joints"), &FOptions::bAutoRigHelperJoints,
			LOCTEXT("DnaAutoRigHelpersTip", "Moves the helper joints (twists, muscles) to fit the new mesh. Off: they stay where they are. Needs Replace Mesh"),
			[HasBody, Mesh]() { return HasBody() && Mesh(); });
		// (the Creator turns these two off for a mesh without a skeleton, which is what a .glb or an .obj is read as)
		AddHeading(LOCTEXT("DnaBodyJoints", "Body Joints"));
		for (const FText& Label : { LOCTEXT("DnaReplaceJoints", "Replace Body Joints"), LOCTEXT("DnaImportHelpers", "Import Helper Joints") })
		{
			const FText JointsTip = LOCTEXT("TemplateJointsTip", "A mesh file is read without its skeleton: the joints come from a body DNA (From DNA, Replace)");
			Box->AddSlot().AutoHeight()
				[
					SNew(SMwhTip).Tip(JointsTip).Usable_Lambda(Never)[Check(Label, Never, []() {}, JointsTip)]
				];
		}
	}
	Box->AddSlot().AutoHeight().Padding(2.f, 6.f)
		[
			SNew(SBox).WidthOverride(190.f)
			[
				SNew(SMwhButton).Text(LOCTEXT("DnaApply", "Apply")).FontSize(10.f)
				.Tip(bReplace ? LOCTEXT("TemplateReplaceApplyTip", "Give the body the file's mesh (Ctrl+Z brings the old one back)")
					: LOCTEXT("TemplateApplyTip", "Reshape the character to the files with these options (Ctrl+Z brings the old shape back)"))
				.Enabled_Lambda([this, CanImport]() { return CanImport() && Controller->CanApplyTemplate(); })
				.OnClicked_Lambda([this]() { if (Controller.IsValid()) { Controller->ApplyTemplate(); } })
			]
		];
	Box->AddSlot().AutoHeight()[IOStatusBlock(/*bImport*/ true)];
}

#undef LOCTEXT_NAMESPACE
