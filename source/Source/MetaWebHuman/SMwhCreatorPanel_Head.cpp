// The Creator panel's Head & Body tools that shape the head: Blend (the head and the body), Head Transform, Head Sculpt, Teeth & Eyelashes

#include "Brushes/SlateColorBrush.h"
#include "Engine/Texture2D.h"
#include "MwhBodyTypes.h"
#include "MwhUiImages.h"
#include "SMwhCreatorPanelPrivate.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SConstraintCanvas.h"

#define LOCTEXT_NAMESPACE "MwhCreatorPanel"

namespace
{
	/** The Blend tool's camera buttons over the silhouette (the engine's "HoverHintOnly" button: the icon alone, a light under the pointer) */
	class SMwhHoverIcon : public SMwhClickable
	{
	public:
		SLATE_BEGIN_ARGS(SMwhHoverIcon) : _Size(FVector2D(16.0, 16.0)) {}
			SLATE_ARGUMENT(FString, Icon)
			SLATE_ARGUMENT(FVector2D, Size)
			SLATE_ARGUMENT(FText, Tip)
			SLATE_EVENT(FSimpleDelegate, OnClicked)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnClicked = InArgs._OnClicked;
			Tip = InArgs._Tip;
			ChildSlot
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(3.f, 2.f))
					.BorderBackgroundColor_Lambda([this]() { return FSlateColor(IsHovered() ? FLinearColor(1.f, 1.f, 1.f, bPressed ? 0.25f : 0.15f) : FLinearColor::Transparent); })
					[
						SNew(SMwhImage).Path(InArgs._Icon).Size(InArgs._Size)
					]
				];
		}
	};

	/** One of the Blend tool's three slots (SMetaHumanCharacterEditorBlendToolThumbnail): a rounded box (the Creator's dark grey, its selection blue
	 *  while the pointer or a dragged preset is over it, a little larger then), the preset's picture with the engine's close cross at its top right
	 *  while it holds one, the name under it ("None" when empty). A preset dropped on it fills it; a click arms it for the next click on a preset */
	class SMwhBlendSlot : public SMwhClickable
	{
	public:
		SLATE_BEGIN_ARGS(SMwhBlendSlot) {}
			SLATE_ATTRIBUTE(UTexture2D*, Image)
			/** The part of the image shown; all of it while WholeImage says so (a saved character's picture is a portrait already) */
			SLATE_ARGUMENT(FBox2f, ImageUV)
			SLATE_ATTRIBUTE(bool, WholeImage)
			SLATE_ARGUMENT(FVector2D, ImageSize)
			SLATE_ATTRIBUTE(FText, Label)
			SLATE_ATTRIBUTE(bool, Filled)
			SLATE_ATTRIBUTE(bool, Armed)
			SLATE_ARGUMENT(FText, Tip)
			SLATE_EVENT(FSimpleDelegate, OnClicked)
			SLATE_EVENT(FSimpleDelegate, OnCleared)
			SLATE_EVENT(TDelegate<void(int32)>, OnPresetDropped)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnClicked = InArgs._OnClicked;
			Tip = InArgs._Tip;
			OnPresetDropped = InArgs._OnPresetDropped;
			Image = InArgs._Image;
			const TAttribute<bool> Filled = InArgs._Filled;
			const TAttribute<bool> Armed = InArgs._Armed;
			const FSimpleDelegate OnCleared = InArgs._OnCleared;
			ImageBrush.DrawAs = ESlateBrushDrawType::Image;
			ImageBrush.ImageSize = InArgs._ImageSize;
			ImageBrush.SetUVRegion(InArgs._ImageUV);
			// (the Creator's Rounded.DefaultBrush and Rounded.SelectedBrush: linear 0.04 grey, and its selection colour #0275F7)
			static const FLinearColor SlotGrey(0.04f, 0.04f, 0.04f, 1.f);
			static const FLinearColor Selection = FLinearColor(FColor(2, 117, 247));
			ChildSlot
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(2.f)
					.BorderBackgroundColor_Lambda([this, Armed]() { return FSlateColor(IsHovered() || bDragOver || Armed.Get(false) ? Selection : SlotGrey); })
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)
						[
							SNew(SBox).WidthOverride(float(InArgs._ImageSize.X)).HeightOverride(float(InArgs._ImageSize.Y))
							[
								SNew(SOverlay)
								+ SOverlay::Slot()
								[
									SNew(SImage).Image_Lambda([this, UV = InArgs._ImageUV, WholeImage = InArgs._WholeImage]() -> const FSlateBrush*
										{
											static const FSlateColorBrush NoImage(MwhUi::Recessed);
											UTexture2D* Texture = Image.Get(nullptr);
											if (!Texture)
											{
												return &NoImage;
											}
											ImageBrush.SetUVRegion(WholeImage.Get(false) ? FBox2f(FVector2f(0.f, 0.f), FVector2f(1.f, 1.f)) : UV);
											ImageBrush.SetResourceObject(Texture);
											return &ImageBrush;
										})
								]
								+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Top)
								[
									SNew(SBox).Visibility_Lambda([Filled]() { return Filled.Get(false) ? EVisibility::Visible : EVisibility::Hidden; })
									[
										SNew(SMwhHoverIcon).Icon(TEXT("Common/Close")).Size(FVector2D(12.0, 12.0)).OnClicked(OnCleared)
									]
								]
							]
						]
						+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 3.f, 0.f, 0.f)
						[
							SNew(STextBlock).Text(InArgs._Label).Font(MwhUi::Font(8.f)).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
							.ColorAndOpacity(FSlateColor(MwhUi::Ink))
						]
					]
				];
		}
		virtual void OnDragEnter(const FGeometry&, const FDragDropEvent& Event) override
		{
			if (Event.GetOperationAs<FMwhPresetDragDrop>().IsValid())
			{
				SetDragOver(true);
			}
		}
		virtual void OnDragLeave(const FDragDropEvent&) override
		{
			SetDragOver(false);
		}
		virtual FReply OnDragOver(const FGeometry&, const FDragDropEvent& Event) override
		{
			return Event.GetOperationAs<FMwhPresetDragDrop>().IsValid() ? FReply::Handled() : FReply::Unhandled();
		}
		virtual FReply OnDrop(const FGeometry&, const FDragDropEvent& Event) override
		{
			SetDragOver(false);
			const TSharedPtr<FMwhPresetDragDrop> Operation = Event.GetOperationAs<FMwhPresetDragDrop>();
			if (!Operation.IsValid())
			{
				return FReply::Unhandled();
			}
			OnPresetDropped.ExecuteIfBound(Operation->Preset);
			return FReply::Handled();
		}

	private:
		void SetDragOver(bool bOver)
		{
			bDragOver = bOver;
			// (the Creator's slot grows by two pixels each side while a preset is over it)
			ChildSlot.SetPadding(bOver ? FMargin(-2.f) : FMargin(0.f));
		}

		TDelegate<void(int32)> OnPresetDropped;
		TAttribute<UTexture2D*> Image;
		mutable FSlateBrush ImageBrush;
		bool bDragOver = false;
	};

	/** A button of the engine's style with an icon before its text (the Blend tool's Reset Head and Reset Body: the reset-to-default icon) */
	class SMwhIconTextButton : public SMwhClickable
	{
	public:
		SLATE_BEGIN_ARGS(SMwhIconTextButton) {}
			SLATE_ARGUMENT(FString, Icon)
			SLATE_ARGUMENT(FText, Text)
			SLATE_ARGUMENT(FText, Tip)
			SLATE_EVENT(FSimpleDelegate, OnClicked)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnClicked = InArgs._OnClicked;
			Tip = InArgs._Tip;
			ChildSlot
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(8.f, 4.f))
					.BorderBackgroundColor_Lambda([this]() { return FSlateColor(bPressed ? MwhUi::PrimaryPress : IsHovered() ? MwhUi::Hover : MwhUi::Dropdown); })
					.HAlign(HAlign_Center)
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 4.f, 0.f)
						[
							SNew(SMwhImage).Path(InArgs._Icon).Size(FVector2D(16.0, 16.0))
						]
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
						[
							SNew(STextBlock).Text(InArgs._Text).Font(MwhUi::Font(9.f))
							.ColorAndOpacity_Lambda([this]() { return FSlateColor(IsHovered() ? MwhUi::ForegroundHover : MwhUi::Ink); })
						]
					]
				];
		}
	};
}

TSharedRef<SWidget> SMwhCreatorPanel::TeethSubToolStrip(EMwhPanel Tool) const
{
	// the Creator's two sub-tools of Teeth & Eyelashes, Teeth first (MetaHumanCharacterEditorHeadModelTool.cpp: RegisterSubTools), with their tooltips
	const bool bMaterials = Tool == EMwhPanel::MaterialsTeethEyelashes;
	const TArray<TPair<FText, FText>> Names = {
		{ LOCTEXT("SubTeeth", "Teeth"), bMaterials ? LOCTEXT("SubTeethMatTip", "Teeth, customize the teeth’ material parameters") : LOCTEXT("SubTeethTip", "Teeth, parametrically adjust the teeth geometry") },
		{ LOCTEXT("SubEyelashes", "Eyelashes"), bMaterials ? LOCTEXT("SubLashesMatTip", "Eyelashes, customize the eyelashes’ material parameters") : LOCTEXT("SubLashesTip", "Eyelashes, selection of eyelash presets with corresponding grooms") },
	};
	return SubToolStrip(Names,
		[this, Tool]() { return Controller.IsValid() ? Controller->GetTeethSubTool(Tool) : 0; },
		[this, Tool](int32 Index) { if (Controller.IsValid()) { Controller->SetTeethSubTool(Tool, Index); } });
}

TSharedRef<SWidget> SMwhCreatorPanel::BlendSlotsRow() const
{
	// The Creator's Blend Preset Selection (SMetaHumanCharacterEditorBlendToolPanel::Construct) at 0.62 of its size or more, the scale that fits its 482 px
	// (the silhouette 197 x 310, 20 px, the circle 250 across and the slots reaching 140 px right of its centre) in this panel's content column:
	// on the left the silhouette with the head and the body camera buttons, on the right the circle with the three slots (100 x 130) at
	// (0, -80), (-90, 70) and (90, 70) from its centre. One set for the head and the body (a slot holds a character: its face for a head handle,
	// its body for a body handle). A preset dragged from the library below fills the slot it is dropped on; a click on a slot, then on a preset,
	// does the same; the cross empties it.
	// (0.62 in the 299 px the panel leaves at its least width, up to its full size in a panel made wider)
	const float S = FMath::Clamp(0.62f * (MwhUi::PanelWidth() - 107.f) / 299.f, 0.62f, 1.f);
	const FVector2D SlotSize(100.f * S, 130.f * S);
	const FVector2D ImageSize(SlotSize.X - 4.f, SlotSize.X - 4.f);
	const FVector2D Offsets[3] = { FVector2D(0.f, -80.f * S), FVector2D(-90.f * S, 70.f * S), FVector2D(90.f * S, 70.f * S) };
	TSharedRef<SConstraintCanvas> Canvas = SNew(SConstraintCanvas);
	for (int32 Slot = 0; Slot < 3; ++Slot)
	{
		Canvas->AddSlot().Anchors(FAnchors(0.5f)).Offset(FMargin(float(Offsets[Slot].X), float(Offsets[Slot].Y))).AutoSize(true)
			[
				SNew(SBox).WidthOverride(float(SlotSize.X)).HeightOverride(float(SlotSize.Y))
				[
					SNew(SMwhBlendSlot).ImageSize(ImageSize).ImageUV(MwhUi::PortraitUV())
					.WholeImage_Lambda([this, Slot]() { return Controller.IsValid() && Controller->GetBlendSlot(Slot) >= FMwhCharacterLibrary::FirstIndex; })
					.Tip(LOCTEXT("BlendSlotTip", "Drag up to three different MetaHuman presets here to be able to mix and match their features on your current MetaHuman."))
					.Image_Lambda([this, Slot]() { return Controller.IsValid() ? Controller->GetPresetThumbnail(Controller->GetBlendSlot(Slot)) : nullptr; })
					.Filled_Lambda([this, Slot]() { return Controller.IsValid() && Controller->GetBlendSlot(Slot) != INDEX_NONE; })
					.Label_Lambda([this, Slot]()
						{
							const FString Name = Controller.IsValid() ? Controller->GetPresetName(Controller->GetBlendSlot(Slot)) : FString();
							return !Name.IsEmpty() ? FText::FromString(Name) : LOCTEXT("EmptySlot", "None");
						})
					.Armed_Lambda([this, Slot]() { return bBlendSlotArmed && Controller.IsValid() && Controller->ActiveBlendSlot == Slot; })
					.OnClicked_Lambda([this, Slot]() { if (Controller.IsValid()) { Controller->ActiveBlendSlot = Slot; ChosenBlendSlot = Slot; bBlendSlotArmed = true; } })
					.OnCleared_Lambda([this, Slot]() { if (Controller.IsValid()) { Controller->ClearBlendSlot(Slot); } })
					.OnPresetDropped_Lambda([this, Slot](int32 Preset)
						{
							if (Controller.IsValid())
							{
								Controller->ActiveBlendSlot = Slot;
								ChosenBlendSlot = Slot;
								Controller->SetBlendSlot(Slot, Preset);
							}
						})
				]
			];
	}
	auto CameraButton = [this](bool bBody)
	{
		return SNew(SMwhHoverIcon).Icon(TEXT("Common/Camera")).Size(FVector2D(16.0, 16.0))
			.Tip(bBody ? LOCTEXT("CameraFocusBodyTip", "Click to focus the camera on the body.") : LOCTEXT("CameraFocusHeadTip", "Click to focus the camera on the head."))
			.OnClicked_Lambda([this, bBody]() { if (Controller.IsValid()) { Controller->FrameCamera(bBody); } });
	};
	return SNew(SBox).Padding(FMargin(0.f, 20.f * S)).HAlign(HAlign_Left)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SOverlay)
				+ SOverlay::Slot()
				[
					SNew(SMwhImage).Path(TEXT("Common/BlendTool_Human")).Size(FVector2D(197.0 * S, 310.0 * S))
				]
				+ SOverlay::Slot()
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 7.f * S, 0.f, 0.f)[CameraButton(false)]
					+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 40.f * S, 0.f, 0.f)[CameraButton(true)]
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(20.f * S, 10.f * S, 0.f, 10.f * S)
			[
				SNew(SOverlay)
				+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center)
				[
					SNew(SMwhImage).Path(TEXT("Common/BlendTool_Circle")).Size(FVector2D(250.0 * S, 250.0 * S))
				]
				+ SOverlay::Slot().Padding(4.f * S)
				[
					Canvas
				]
			]
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::BlendPrompt(const FText& HandleJob) const
{
	// one line in the panel's accent colour: what to do next. With nothing in the slots it is the slots; with something it is the handle.
	return SNew(SBox).Padding(FMargin(2.f, 0.f, 2.f, 6.f))
		[
			SNew(STextBlock).Font(MwhUi::Font(10.f, true)).AutoWrapText(true)
			.ColorAndOpacity_Lambda([this]() { return FSlateColor(Controller.IsValid() && !Controller->HasBlendPreset() ? MwhUi::Accent : MwhUi::Ink); })
			.Text_Lambda([this, HandleJob]()
				{
					return Controller.IsValid() && !Controller->HasBlendPreset()
						? LOCTEXT("BlendFillSlots", "The slots are empty: drag a preset from the library below onto a slot (or click a slot, then a preset).")
						: HandleJob;
				})
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::ManipulatorRows(bool bSculpt) const
{
	// The Creator's manipulator settings (UMetaHumanCharacterEditorMeshEditingToolProperties): its Blend tool shows Manipulator Size and
	// Show Manipulators under Parameters, its Sculpt tool Size, Speed and Hide While Dragging under Manipulator (each tool has its own)
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	Box->AddSlot().AutoHeight().Padding(FMargin(0.f, 2.f))
		[
			SNew(SMwhSlider).Label(bSculpt ? LOCTEXT("ManipSize", "Size") : LOCTEXT("ManipulatorSize", "Manipulator Size")).Min(0.f).Max(5.f).Decimals(2)
			.DefaultValue(TOptional<float>(1.f)).Tip(RowTip(bSculpt ? INVTEXT("Size") : INVTEXT("Manipulator Size")))
			.Value_Lambda([this]() { return Controller.IsValid() ? Controller->ManipulatorSize : 1.f; })
			.OnChanged_Lambda([this](float V) { if (Controller.IsValid()) { Controller->ManipulatorSize = V; } })
		];
	if (bSculpt)
	{
		Box->AddSlot().AutoHeight().Padding(FMargin(0.f, 2.f))
			[
				SNew(SMwhSlider).Label(LOCTEXT("ManipSpeed", "Speed")).Min(0.01f).Max(1.f).Decimals(2)
				.DefaultValue(TOptional<float>(0.2f)).Tip(RowTip(INVTEXT("Speed")))
				.Value_Lambda([this]() { return Controller.IsValid() ? Controller->GetManipulatorSpeed() : 0.2f; })
				.OnChanged_Lambda([this](float V) { if (Controller.IsValid()) { Controller->SetManipulatorSpeed(V); } })
			];
		// (the Creator's order: Size, Speed, Symmetric Manipulation, Hide While Dragging)
		Box->AddSlot().AutoHeight()
			[
				SymmetricCheck(LOCTEXT("SymmetricManipulationS", "Symmetric Manipulation"))
			];
	}
	// (both check boxes are on by default in the Creator's tool properties)
	if (bSculpt)
	{
		Box->AddSlot().AutoHeight()[ControllerCheck(LOCTEXT("HideWhileDragging", "Hide While Dragging"), [](AMwhSculptPlayerController& C) -> bool& { return C.bHideWhileDragging; },
			FText::GetEmpty(), true)];
	}
	else
	{
		Box->AddSlot().AutoHeight()[ControllerCheck(LOCTEXT("ShowManipulators", "Show Manipulators"), [](AMwhSculptPlayerController& C) -> bool& { return C.bShowManipulators; },
			FText::GetEmpty(), true)];
	}
	return Box;
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildBlend()
{
	// The Creator's one Blend tool under Head & Body, in its order (SMetaHumanCharacterEditorBlendToolView, SMetaHumanCharacterEditorBlendToolPanel):
	// Blend Preset Selection (the silhouette with the head and body cameras, the three slots, Reset Head and Reset Body, the preset library with its
	// search and Thumbnail Type: a preset is dragged onto a slot), the fixed body's warning and Perform Parametric Fit, Parameters (Manipulator Size,
	// Show Manipulators), Head Blend Settings (Blend Space, Symmetric Manipulation, Delta, Head Scale, Align Neck to Body), Body Blend Settings
	// (Blend Type, Delta). Then what this port adds: buttons that find the chest, waist, hips and glutes, and the selected slot's whole body
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	Box->AddSlot().AutoHeight()[BodyStatusLine()];
	// on a fixed body: the Creator's warning and its Fixed Body Type section (SMetaHumanCharacterEditorBlendToolView: GetFixedBodyWarningVisibility),
	// before the slots, whose sections the Creator hides until the fit. Here they stay: a drag on the body starts the fit by itself
	Box->AddSlot().AutoHeight()
		[
			FixedBodyView(LOCTEXT("BlendFixedBodyWarning", "This Asset uses a Fixed Body type, Fixed Body types can't be modified or used for blending without fitting them first to the Parametric Model. This is an approximation and can result in some visual differences."),
				FMargin(2.f, 2.f, 2.f, 0.f))
		];
	Box->AddSlot().AutoHeight()[BlendPrompt(LOCTEXT("BlendHandleJob", "Drag a handle towards one of the three presets, or double-click a preset below to take its whole head and body."))];

	Box->AddSlot().AutoHeight()[Title(LOCTEXT("BlendPresetSelection", "Blend Preset Selection"))];
	// (the silhouette's two camera buttons are the Creator's head and body focus)
	Box->AddSlot().AutoHeight()[BlendSlotsRow()];
	Box->AddSlot().AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.f).Padding(4.f)
			[
				SNew(SMwhIconTextButton).Icon(TEXT("Icons/ResetToDefault")).Text(LOCTEXT("ResetHead", "Reset Head"))
				.Tip(LOCTEXT("ResetHeadTip", "Resets all head blend and sculpt parameters back to their default values, clearing any manual head customisation."))
				.OnClicked_Lambda([this]() { if (Controller.IsValid()) { Controller->ResetFace(); } })
			]
			+ SHorizontalBox::Slot().FillWidth(1.f).Padding(4.f)
			[
				SNew(SMwhIconTextButton).Icon(TEXT("Icons/ResetToDefault")).Text(LOCTEXT("ResetBody", "Reset Body"))
				.Tip(LOCTEXT("ResetBodyTip", "Resets all body blend, sculpt and parameter settings back to their default values, clearing any manual body customisation."))
				.OnClicked_Lambda([this]() { ResetBody(); })
			]
		];
	Box->AddSlot().AutoHeight().Padding(4.f, 4.f, 4.f, 10.f)[NewPresetRow()];
	// the Creator's library under the slots (its asset views panel: the search box, Thumbnail Type, the tiles): a click selects a tile, a double click
	// blends the head and the body to the preset in whole, a right click offers one of the two (SMetaHumanCharacterEditorBlendToolView's
	// OnBlendToolItemActivated, OnBlendToolItemApplyHeadOnly, OnBlendToolItemApplyBodyOnly), a drag puts it in a slot; and, this port's own, a slot
	// clicked first takes the next tile clicked
	Box->AddSlot().AutoHeight()[PresetLibraryBar()];
	Box->AddSlot().AutoHeight()[PresetNoMatch(/*bWithLegacy*/ false)];
	using EPresetPart = AMwhSculptPlayerController::EPresetPart;
	FMwhPresetTileActions TileActions;
	TileActions.bDraggable = true;
	TileActions.Tip = LOCTEXT("BlendTileTip", "Double-click to give your MetaHuman this preset's head and body. Right-click for the head or the body only. Drag it onto a slot to blend towards it.");
	TileActions.OnDoubleClick = [this](int32 Index)
	{
		BlendTile = Index;
		if (Controller.IsValid())
		{
			Controller->BlendToPreset(Index, EPresetPart::Both);
		}
	};
	TileActions.OnMenu = [this](int32 Index, const FVector2f& At)
	{
		BlendTile = Index;
		const TWeakObjectPtr<AMwhSculptPlayerController> Weak = Controller;
		auto Apply = [Weak, Index](EPresetPart Part)
		{
			return FSimpleDelegate::CreateLambda([Weak, Index, Part]() { if (Weak.IsValid()) { Weak->BlendToPreset(Index, Part); } });
		};
		TArray<MwhUi::FMenuItem> Items;
		Items.SetNum(2);
		Items[0].Label = LOCTEXT("ApplyHeadOnly", "Apply Head Only");
		Items[0].OnPicked = Apply(EPresetPart::Head);
		Items[1].Label = LOCTEXT("ApplyBodyOnly", "Apply Body Only");
		Items[1].OnPicked = Apply(EPresetPart::Body);
		// (greyed until the body has loaded)
		Items[1].Enabled = TAttribute<bool>::CreateLambda([Weak]()
			{
				const AMwhLiveFace* Face = Weak.IsValid() ? Weak->GetFace() : nullptr;
				return Face && Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Ready;
			});
		if (const TSharedPtr<FMwhSavedCharacter> Mine = Weak.IsValid() ? Weak->GetMyCharacters().FindIndex(Index) : nullptr)
		{
			Items.Append(MyMenu(Mine->Id, /*bGallery*/ false));
		}
		MwhUi::OpenMenu(AsShared(), At, Items);
	};
	auto PickTile = [this](int32 Index)
	{
		BlendTile = Index;
		if (Controller.IsValid() && bBlendSlotArmed)
		{
			// (SetBlendSlot moves on to the next slot to fill)
			ChosenBlendSlot = Controller->ActiveBlendSlot;
			Controller->SetBlendSlot(Controller->ActiveBlendSlot, Index);
			bBlendSlotArmed = false;
		}
	};
	auto IsPicked = [this](int32 Index) { return BlendTile == Index; };
	Box->AddSlot().AutoHeight()[PresetsHeader(/*bSmall*/ true)];
	Box->AddSlot().AutoHeight().Padding(0.f, 4.f, 0.f, 0.f)[MyPresetGrid(PickTile, IsPicked, TileActions)];
	Box->AddSlot().AutoHeight().Padding(0.f, 4.f)
		[
			PresetGrid(PickTile, IsPicked, 112.f, /*bLegacy*/ false, TileActions)
		];

	Box->AddSlot().AutoHeight()[Title(LOCTEXT("BlendParameters", "Parameters"))];
	Box->AddSlot().AutoHeight()[ManipulatorRows(/*bSculpt*/ false)];

	Box->AddSlot().AutoHeight()[Title(LOCTEXT("HeadBlendSettings", "Head Blend Settings"))];
	Box->AddSlot().AutoHeight()
		[
			// (the property's display name "Blend Space", EBlendOptions: Proportions, Features, Both; Both by default)
			ComboRow(LOCTEXT("BlendSpace", "Blend Space"), { LOCTEXT("Proportions", "Proportions"), LOCTEXT("Features", "Features"), LOCTEXT("Both", "Both") },
				[this]() { return Controller.IsValid() ? int32(Controller->BlendOption) : 2; },
				[this](int32 Option) { if (Controller.IsValid()) { Controller->BlendOption = uint8(Option); } }, 2)
		];
	Box->AddSlot().AutoHeight()
		[
			SymmetricCheck(LOCTEXT("SymmetricManipulation", "Symmetric Manipulation"))
		];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("HeadDelta", "Delta"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.FaceEvaluationSettings.GlobalDelta; })];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("BlendHeadScale", "Head Scale"), 0.8f, 1.3f, [](FMwhFaceLook& L) -> float& { return L.FaceEvaluationSettings.HeadScale; })];
	Box->AddSlot().AutoHeight().Padding(4.f, 6.f, 4.f, 4.f)
		[
			SNew(SMwhButton).Text(LOCTEXT("BlendResetFaceNeck", "Align Neck to Body")).FontSize(10.f).Tip(LOCTEXT("BlendResetFaceNeckToolTip", "Reverts the neck region and aligns it to the body."))
			.OnClicked_Lambda([this]() { if (Controller.IsValid()) { Controller->AlignNeckToBody(); } })
		];

	// (not on a fixed body, as the Creator's tool hides the section: its delta would put the parametric body in the fixed one's place)
	auto OnParametric = [this](const TSharedRef<SWidget>& OnlyThere)
	{
		OnlyThere->SetVisibility(MakeAttributeLambda([this]() { return IsFixedBody() ? EVisibility::Collapsed : EVisibility::Visible; }));
		return OnlyThere;
	};
	Box->AddSlot().AutoHeight()[OnParametric(Title(LOCTEXT("BodyBlendSettings", "Body Blend Settings")))];
	Box->AddSlot().AutoHeight()
		[
			// (EBodyBlendOptions: Skeleton, Shape, Both; Both by default)
			OnParametric(ComboRow(LOCTEXT("BlendType", "Blend Type"), { LOCTEXT("Skeleton", "Skeleton"), LOCTEXT("Shape", "Shape"), LOCTEXT("BodyBoth", "Both") },
				[this]() { return Controller.IsValid() ? int32(Controller->BodyBlendOption) : 2; },
				[this](int32 Option) { if (Controller.IsValid()) { Controller->BodyBlendOption = uint8(Option); } }, 2))
		];
	Box->AddSlot().AutoHeight()[OnParametric(BodyDeltaSlider(LOCTEXT("BodyDelta", "Delta"), TEXT("Body Delta")))];
	Box->AddSlot().AutoHeight().Padding(2.f, 4.f, 2.f, 0.f)
		[
			Hint(LOCTEXT("BlendShiftHint", "Shift + drag: every region of the face (or of the body). Shift + Ctrl + drag: the head and the body together."))
		];

	// what this port adds below the Creator's sections: buttons that find the body's regions, and the selected slot's whole body (the Creator's tile
	// menu has Apply Body Only)
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("BodyRegions", "Find a body region"))];
	Box->AddSlot().AutoHeight().Padding(0.f, 2.f)
		[
			ButtonRow({ LOCTEXT("RegionChest", "Chest"), LOCTEXT("RegionWaist", "Waist"), LOCTEXT("RegionHips", "Hips"), LOCTEXT("RegionGlutes", "Glutes") },
				[this, Regions = TArray<FString>({ TEXT("spine_04"), TEXT("spine_03"), TEXT("pelvis"), TEXT("gluteus") })](int32 Index)
				{
					if (Controller.IsValid())
					{
						Controller->FocusBodyRegion(Regions[Index]);
					}
				})
		];
	Box->AddSlot().AutoHeight().Padding(2.f, 2.f, 2.f, 4.f)
		[
			// (it names the preset whose body it applies: the slot clicked or filled last)
			SNew(SMwhButton).FontSize(9.f)
			.Text_Lambda([this]()
				{
					const FString Name = Controller.IsValid() ? Controller->GetPresetName(Controller->GetBlendSlot(ChosenBlendSlot)) : FString();
					return !Name.IsEmpty() ? FText::Format(LOCTEXT("UseNamedPresetBody", "Apply {0}'s body"), FText::FromString(Name))
						: LOCTEXT("UsePresetBody", "Apply the selected slot's body");
				})
			.Tip(LOCTEXT("UsePresetBodyTip", "Gives your MetaHuman the whole body of the preset in the slot you clicked or filled last. Click another slot to choose its body."))
			.Enabled_Lambda([this]() { return Controller.IsValid() && Controller->GetBlendSlot(ChosenBlendSlot) != INDEX_NONE; })
			.OnClicked_Lambda([this]()
				{
					if (Controller.IsValid() && Controller->GetBlendSlot(ChosenBlendSlot) != INDEX_NONE)
					{
						Controller->ApplyBodyPreset(Controller->GetBlendSlot(ChosenBlendSlot));
					}
				})
		];
	return Box;
}

TSharedRef<SWidget> SMwhCreatorPanel::HeadParameterRows() const
{
	// The Creator's Head Parameters (SMetaHumanCharacterEditorFaceToolView::CreateHeadParametersViewSection): Global Delta, Head Scale, Reset Head
	// Parameters ("Reverts the face back to default.") and Align Neck to Body ("Reverts the neck region and aligns it to the body.")
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()[Slider(LOCTEXT("GlobalDelta", "Global Delta"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.FaceEvaluationSettings.GlobalDelta; })]
		+ SVerticalBox::Slot().AutoHeight()[Slider(LOCTEXT("HeadScale", "Head Scale"), 0.8f, 1.3f, [](FMwhFaceLook& L) -> float& { return L.FaceEvaluationSettings.HeadScale; })]
		+ SVerticalBox::Slot().AutoHeight().Padding(4.f)
		[
			SNew(SMwhButton).Text(LOCTEXT("ResetFace", "Reset Head Parameters")).FontSize(10.f).Tip(LOCTEXT("ResetFaceToolTip", "Reverts the face back to default."))
			.OnClicked_Lambda([this]() { if (Controller.IsValid()) { Controller->ResetFace(); } })
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(4.f)
		[
			SNew(SMwhButton).Text(LOCTEXT("ResetFaceNeck", "Align Neck to Body")).FontSize(10.f).Tip(LOCTEXT("ResetFaceNeckToolTip", "Reverts the neck region and aligns it to the body."))
			.OnClicked_Lambda([this]() { if (Controller.IsValid()) { Controller->AlignNeckToBody(); } })
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::SymmetricCheck(const FText& Label) const
{
	return Check(Label, [this]() { return Controller.IsValid() && Controller->IsSymmetric(); },
		[this]() { if (Controller.IsValid()) { Controller->SetSymmetric(!Controller->IsSymmetric()); } }, FText::GetEmpty(),
		[this]() { return Controller.IsValid() && !Controller->IsSymmetric(); });
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildSculpt()
{
	// The Creator's Move tool (SMetaHumanCharacterEditorFaceMoveToolView): the gizmo selection (Screen Space, Translate, Rotate, Uniform Scale; the
	// keys Q W E R), then Manipulator (Size, Speed, Symmetric Manipulation, Hide While Dragging) and Head Parameters
	using EGizmoMode = AMwhSculptPlayerController::EGizmoMode;
	struct FGizmoChoice { EGizmoMode Mode; const TCHAR* Icon; FText Name; };
	const FGizmoChoice Choices[] = {
		{ EGizmoMode::ScreenSpace, TEXT("Icons/ScreenSpaceMove"), LOCTEXT("GizmoScreenSpace", "Screen Space") },
		{ EGizmoMode::Translate, TEXT("Icons/Manipulator_Translate"), LOCTEXT("GizmoTranslate", "Translate") },
		{ EGizmoMode::Rotate, TEXT("Icons/Manipulator_Rotate"), LOCTEXT("GizmoRotate", "Rotate") },
		{ EGizmoMode::Scale, TEXT("Icons/Manipulator_Scale"), LOCTEXT("GizmoScale", "Uniform Scale") },
	};
	TSharedRef<SHorizontalBox> Modes = SNew(SHorizontalBox);
	for (const FGizmoChoice& Choice : Choices)
	{
		const EGizmoMode Mode = Choice.Mode;
		const FString Icon = Choice.Icon;
		Modes->AddSlot().AutoWidth().Padding(2.f, 0.f)
			[
				SNew(SBox).WidthOverride(44.f).HeightOverride(36.f)
				[
					SNew(SMwhButton).ImageSize(FVector2D(24.0, 24.0)).MinWidth(44.f).Tip(Choice.Name)
					.Image_Lambda([Icon]() { return MwhUiImages::Get(Icon); })
					.Selected_Lambda([this, Mode]() { return Controller.IsValid() && Controller->GetGizmoMode() == Mode; })
					.OnClicked_Lambda([this, Mode]() { if (Controller.IsValid()) { Controller->SetGizmoMode(Mode); } })
				]
			];
	}
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()[Hint(LOCTEXT("SculptHint", "Q, W, E and R pick the mode. Click a dot to put a gizmo on that region (Translate, Rotate, Scale), or drag it as it is (Screen Space). Drag the background to orbit; X randomizes."))]
		+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 2.f, 0.f, 6.f)[Modes]
		+ SVerticalBox::Slot().AutoHeight()[FoldHeader(LOCTEXT("SculptManipulator", "Manipulator"), false)]
		+ SVerticalBox::Slot().AutoHeight()[ManipulatorRows(/*bSculpt*/ true)]
		+ SVerticalBox::Slot().AutoHeight()[FoldHeader(LOCTEXT("HeadParameters", "Head Parameters"), false)]
		+ SVerticalBox::Slot().AutoHeight()[HeadParameterRows()];
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildHeadSculpt()
{
	// The Creator's Sculpt tool (SMetaHumanCharacterEditorFaceSculptToolView): Manipulator and Head Parameters. Its markers are the face model's
	// landmarks: drag one to reshape a small area; with Ctrl held, click the face to add one, click a marker to remove it
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()[Hint(LOCTEXT("HeadSculptHint", "Drag a landmark to reshape a small area of the face. Hold Ctrl and click the face to add a landmark, or click a landmark to remove it."))]
		+ SVerticalBox::Slot().AutoHeight()[FoldHeader(LOCTEXT("SculptManipulatorLandmarks", "Manipulator"), false)]
		+ SVerticalBox::Slot().AutoHeight()[ManipulatorRows(/*bSculpt*/ true)]
		+ SVerticalBox::Slot().AutoHeight()[FoldHeader(LOCTEXT("HeadParametersLandmarks", "Head Parameters"), false)]
		+ SVerticalBox::Slot().AutoHeight()[HeadParameterRows()];
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildTeethEyelashes()
{
	auto Teeth = [](float FMwhTeethProperties::* Member) { return [Member](FMwhFaceLook& L) -> float& { return L.HeadModelSettings.Teeth.*Member; }; };
	// The Creator's Teeth & Eyelashes tool (SMetaHumanCharacterEditorHeadModelToolView): its Teeth and Eyelashes sub-tools, Teeth first. The jaw
	// opens while Teeth is the one shown (the controller sets the show-teeth expression by sub-tool, as the Creator's sub-tool does)
	const bool bTeeth = !Controller.IsValid() || Controller->GetTeethSubTool(EMwhPanel::TeethEyelashes) == 0;
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	SetSubTools(LOCTEXT("TeethEyelashesTitle", "Teeth & Eyelashes"), TeethSubToolStrip(EMwhPanel::TeethEyelashes));
	if (bTeeth)
	{
		// Parameters (CreateTeethSubToolViewParametersSection): the picture with its ten handles; the Editable Property drop-down (the enum's order),
		// its number and reset; Variation; Jaw Open
		static float FMwhTeethProperties::* const EditableOrder[10] = { &FMwhTeethProperties::ToothLength, &FMwhTeethProperties::ToothSpacing,
			&FMwhTeethProperties::UpperShift, &FMwhTeethProperties::LowerShift, &FMwhTeethProperties::Overbite, &FMwhTeethProperties::Overjet,
			&FMwhTeethProperties::WornDown, &FMwhTeethProperties::Polycanine, &FMwhTeethProperties::RecedingGums, &FMwhTeethProperties::Narrowness };
		auto HandleOf = [](int32 Editable)
		{
			for (int32 Handle = 0; Handle < 10; ++Handle)
			{
				if (TeethMember(Handle) == EditableOrder[FMath::Clamp(Editable, 0, 9)])
				{
					return Handle;
				}
			}
			return 0;
		};
		TArray<FText> EditableNames;
		for (int32 Editable = 0; Editable < 10; ++Editable)
		{
			EditableNames.Add(TeethHandles()[HandleOf(Editable)].Label);
		}
		Box->AddSlot().AutoHeight()[FoldHeader(LOCTEXT("TeethParameters", "Parameters"), false)];
		Box->AddSlot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 4.f)[TeethDiagram()];
		Box->AddSlot().AutoHeight().Padding(0.f, 2.f)[MwhUi::Separator(MwhUi::Dropdown)];
		Box->AddSlot().AutoHeight().Padding(2.f, 2.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center).Padding(0.f, 0.f, 6.f, 0.f)
				[
					SNew(SMwhCombo).Items(EditableNames).MinWidth(120.f).Tip(RowTip(INVTEXT("Editable Property")))
					.Selected_Lambda([this, HandleOf]()
						{
							for (int32 Editable = 0; Editable < 10; ++Editable)
							{
								if (HandleOf(Editable) == TeethHandle)
								{
									return Editable;
								}
							}
							return 0;
						})
					.OnPicked_Lambda([this, HandleOf](int32 Editable) { TeethHandle = HandleOf(Editable); })
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SBox).WidthOverride(120.f)
					[
						// (the range of the shape picked: four of them go from 0 to 1, MetaHumanCharacterTeeth.h)
						SNew(SMwhNumberBox).Width(120.f).Decimals(2)
						.Min_Lambda([this]() { return TeethHandles()[FMath::Clamp(TeethHandle, 0, 9)].Min; })
						.Max_Lambda([this]() { return TeethHandles()[FMath::Clamp(TeethHandle, 0, 9)].Max; })
						.Value_Lambda([this]() { return Look().HeadModelSettings.Teeth.*TeethMember(TeethHandle); })
						.OnBegin_Lambda([this]() { BeginEdit(TeethHandles()[FMath::Clamp(TeethHandle, 0, 9)].Label.ToString()); })
						.OnChanged_Lambda([this](float V)
							{
								const int32 Handle = FMath::Clamp(TeethHandle, 0, 9);
								const SMwhTeethDiagram::FHandle& H = TeethHandles()[Handle];
								Change([Handle, V, &H](FMwhFaceLook& L) { L.HeadModelSettings.Teeth.*TeethMember(Handle) = FMath::Clamp(V, H.Min, H.Max); });
							})
					]
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(3.f, 0.f, 0.f, 0.f)
				[
					// (every teeth shape's default is 0)
					MwhUi::ResetButton([this]() { return !FMath::IsNearlyZero(Look().HeadModelSettings.Teeth.*TeethMember(TeethHandle), 0.001f); },
						FSimpleDelegate::CreateLambda([this]()
							{
								const int32 Handle = FMath::Clamp(TeethHandle, 0, 9);
								Change([Handle](FMwhFaceLook& L) { L.HeadModelSettings.Teeth.*TeethMember(Handle) = 0.f; }, TeethHandles()[Handle].Label.ToString());
							}))
				]
			];
		Box->AddSlot().AutoHeight().Padding(0.f, 2.f)[MwhUi::Separator(MwhUi::Dropdown)];
		Box->AddSlot().AutoHeight()[Slider(LOCTEXT("Variation", "Variation"), 0.f, 1.f, Teeth(&FMwhTeethProperties::Variation))];
		Box->AddSlot().AutoHeight()[Slider(LOCTEXT("JawOpen", "Jaw Open"), 0.f, 1.f, Teeth(&FMwhTeethProperties::JawOpen))];
	}
	else
	{
		// Style (the eyelash types' pictures) and Grooms (Enable Grooms: the type's eyelash groom, strands, or only the face's card eyelashes when off)
		Box->AddSlot().AutoHeight()[FoldHeader(LOCTEXT("EyelashesStyle", "Style"), false)];
		Box->AddSlot().AutoHeight()
			[
				TileChoice({ TEXT("Eyelashes/None"), TEXT("Eyelashes/Sparse"), TEXT("Eyelashes/ShortFine"), TEXT("Eyelashes/Thin"), TEXT("Eyelashes/SlightCurl"),
						TEXT("Eyelashes/LongCurl"), TEXT("Eyelashes/ThickCurl") },
					MwhCreatorPanel::EnumLabels(StaticEnum<EMwhEyelashesType>()),
					[](const FMwhFaceLook& L) { return int32(L.HeadModelSettings.Eyelashes.Type); },
					[](FMwhFaceLook& L, int32 V) { L.HeadModelSettings.Eyelashes.Type = EMwhEyelashesType(V); }, TEXT("Eyelashes"))
			];
		Box->AddSlot().AutoHeight()[FoldHeader(LOCTEXT("EyelashesGrooms", "Grooms"), false)];
		Box->AddSlot().AutoHeight()[Toggle(LOCTEXT("EnableLashGrooms", "Enable Grooms"), [](FMwhFaceLook& L) -> bool& { return L.HeadModelSettings.Eyelashes.bEnableGrooms; })];
	}
	// (the Creator's Head Teeth & Eyelashes view has no Face section: Texture Position Offset is in Skin, Delta and Head Scale in Blend and the
	// head tools' Head Parameters)
	return Box;
}

const TArray<SMwhTeethDiagram::FHandle>& SMwhCreatorPanel::TeethHandles()
{
	// the Creator's ten handles on its 320 x 260 picture (SMetaHumanCharacterEditorTeethSlidersPanel): the range of each, its axis, and where its
	// slider sits from the picture's middle
	static const TArray<SMwhTeethDiagram::FHandle> Handles = {
		{ LOCTEXT("TNarrowness", "Narrowness"), 0.f, 1.f, false, FVector2f(-140.f, -30.f) },
		{ LOCTEXT("TRecedingGums", "Receding Gums"), 0.f, 1.f, true, FVector2f(-75.f, -30.f) },
		{ LOCTEXT("TPolycanine", "Polycanine"), 0.f, 1.f, true, FVector2f(-25.f, -30.f) },
		{ LOCTEXT("TToothLength", "Tooth Length"), -1.f, 1.f, true, FVector2f(70.f, -15.f) },
		{ LOCTEXT("TUpperShift", "Upper Shift"), -1.f, 1.f, false, FVector2f(70.f, -75.f) },
		{ LOCTEXT("TOverbite", "Overbite"), -1.f, 1.f, false, FVector2f(120.f, -40.f) },
		{ LOCTEXT("TWornDown", "Worn Down"), 0.f, 1.f, true, FVector2f(-100.f, 40.f) },
		{ LOCTEXT("TToothSpacing", "Tooth Spacing"), -1.f, 1.f, false, FVector2f(-25.f, 70.f) },
		{ LOCTEXT("TLowerShift", "Lower Shift"), -1.f, 1.f, false, FVector2f(40.f, 80.f) },
		{ LOCTEXT("TOverjet", "Overjet"), -1.f, 1.f, false, FVector2f(130.f, 20.f) },
	};
	return Handles;
}

float FMwhTeethProperties::* SMwhCreatorPanel::TeethMember(int32 Handle)
{
	using T = FMwhTeethProperties;
	static float T::* const Members[10] = { &T::Narrowness, &T::RecedingGums, &T::Polycanine, &T::ToothLength, &T::UpperShift, &T::Overbite, &T::WornDown,
		&T::ToothSpacing, &T::LowerShift, &T::Overjet };
	return Members[FMath::Clamp(Handle, 0, 9)];
}

TSharedRef<SWidget> SMwhCreatorPanel::TeethDiagram()
{
	return SNew(SMwhTeethDiagram).Handles(TeethHandles()).Scale(0.72f)
		.Selected_Lambda([this]() { return TeethHandle; })
		.OnGetValue_Lambda([this](int32 Index) -> float { return Look().HeadModelSettings.Teeth.*TeethMember(Index); })
		.OnBegin_Lambda([this](int32 Index) { TeethHandle = Index; BeginEdit(TeethHandles()[Index].Label.ToString()); })
		.OnChanged_Lambda([this](int32 Index, float V) { Change([Index, V](FMwhFaceLook& L) { L.HeadModelSettings.Teeth.*TeethMember(Index) = V; }); });
}

#undef LOCTEXT_NAMESPACE
