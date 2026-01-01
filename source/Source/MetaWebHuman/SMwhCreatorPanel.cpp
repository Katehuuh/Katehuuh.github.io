// The Creator panel's core: the rail, the tools' strips, the look, and the rows every tool is made of. Each group of tools is a file of its own
// (SMwhCreatorPanel_Presets, _Head, _Body, _Materials, _HairClothing, _Rig, _IO); SMwhCreatorPanelPrivate.h has what they share.

#include "SMwhCreatorPanel.h"

#include "Brushes/SlateColorBrush.h"
#include "Brushes/SlateNoResource.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Containers/Ticker.h"
#include "Engine/Texture2D.h"
#include "Framework/Application/SlateApplication.h"
#include "MwhColorPicker.h"
#include "MwhRowTips.h"
#include "MwhUiImages.h"
#include "Rendering/DrawElements.h"
#include "SMwhCreatorPanelPrivate.h"
#include "Styling/SlateTypes.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SUniformGridPanel.h"
#include "Widgets/SLeafWidget.h"

#define LOCTEXT_NAMESPACE "MwhCreatorPanel"

namespace
{
	/** The character's row (its name, Save) at the panel's head, with the gap under it */
	constexpr float CharacterRowHeight = 34.f;
	/** The Creator's category column (MetaHumanCharacterEditorToolkitBuilder.cpp: CategoryColumnWidth; its labels wrap at 56 px) */
	constexpr float RailWidth = 72.f;

	/** A tool that changes the character: it waits while another character is being put together (Presets, Rig & Animate, Import and Export do not) */
	bool IsEditTool(EMwhPanel Tool)
	{
		switch (Tool)
		{
		case EMwhPanel::Presets:
		case EMwhPanel::Preview:
		case EMwhPanel::Import:
		case EMwhPanel::Export:
		case EMwhPanel::ExportDcc:
		case EMwhPanel::ExportDna:
		case EMwhPanel::ExportGeometry:
		case EMwhPanel::ExportMaterials:
		case EMwhPanel::Characters:
			return false;
		default:
			return true;
		}
	}

	const FScrollBarStyle& BarStyle()
	{
		static const FSlateColorBrush Thumb(FLinearColor(1.f, 1.f, 1.f, 0.18f));
		static const FSlateColorBrush ThumbHot(FLinearColor(1.f, 1.f, 1.f, 0.35f));
		static const FSlateNoResource None;
		static const FScrollBarStyle Style = FScrollBarStyle()
			.SetVerticalBackgroundImage(None).SetHorizontalBackgroundImage(None)
			.SetVerticalTopSlotImage(None).SetVerticalBottomSlotImage(None)
			.SetHorizontalTopSlotImage(None).SetHorizontalBottomSlotImage(None)
			.SetNormalThumbImage(Thumb).SetHoveredThumbImage(ThumbHot).SetDraggedThumbImage(ThumbHot)
			.SetThickness(6.f);
		return Style;
	}

	const FScrollBoxStyle& BoxStyle()
	{
		static const FSlateNoResource None;
		static const FScrollBoxStyle Style = FScrollBoxStyle()
			.SetTopShadowBrush(None).SetBottomShadowBrush(None).SetLeftShadowBrush(None).SetRightShadowBrush(None);
		return Style;
	}

	/** The search box: plain colour boxes and the runtime font, as the rest of the panel (no style images in the web build) */
	const FEditableTextBoxStyle& SearchStyle()
	{
		static const FSlateColorBrush Back(MwhUi::Row);
		static const FSlateColorBrush BackHot(MwhUi::RowHover);
		static const FTextBlockStyle Text = FTextBlockStyle().SetFont(MwhUi::Font(9.5f)).SetColorAndOpacity(FSlateColor(MwhUi::Ink))
			.SetSelectedBackgroundColor(FSlateColor(MwhUi::Accent * FLinearColor(1.f, 1.f, 1.f, 0.5f))).SetHighlightColor(MwhUi::Accent);
		static const FEditableTextBoxStyle Style = FEditableTextBoxStyle()
			.SetTextStyle(Text).SetFont(MwhUi::Font(9.5f))
			.SetBackgroundImageNormal(Back).SetBackgroundImageHovered(BackHot).SetBackgroundImageFocused(BackHot).SetBackgroundImageReadOnly(Back)
			.SetForegroundColor(FSlateColor(MwhUi::Ink)).SetFocusedForegroundColor(FSlateColor(MwhUi::Ink)).SetBackgroundColor(FSlateColor(FLinearColor::White))
			.SetPadding(FMargin(6.f, 4.f));
		return Style;
	}

	/** The magnifier of an empty search box */
	class SMwhMagnifier : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SMwhMagnifier) {}
		SLATE_END_ARGS()

		void Construct(const FArguments&) {}
		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(14.0, 14.0); }
		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& Geometry, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle& Style, bool) const override
		{
			const FLinearColor Tint = MwhUi::InkDim * Style.GetColorAndOpacityTint();
			const FVector2f Glass(6.f, 6.f);
			TArray<FVector2f> Ring;
			for (int32 K = 0; K <= 16; ++K)
			{
				const float Angle = 2.f * UE_PI * float(K) / 16.f;
				Ring.Add(Glass + FVector2f(FMath::Cos(Angle), FMath::Sin(Angle)) * 4.f);
			}
			FSlateDrawElement::MakeLines(Out, LayerId, Geometry.ToPaintGeometry(), MoveTemp(Ring), ESlateDrawEffect::None, Tint, true, 1.4f);
			TArray<FVector2f> Handle = { FVector2f(9.f, 9.f), FVector2f(12.6f, 12.6f) };
			FSlateDrawElement::MakeLines(Out, LayerId, Geometry.ToPaintGeometry(), MoveTemp(Handle), ESlateDrawEffect::None, Tint, true, 1.8f);
			return LayerId;
		}
	};

	/** The fold arrow of a section header: a small filled triangle, down when open and right when folded (the panel's font has no triangle glyph) */
	class SMwhFoldArrow : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SMwhFoldArrow) {}
			SLATE_ATTRIBUTE(bool, Open)
			SLATE_ATTRIBUTE(FLinearColor, Color)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			Open = InArgs._Open;
			Color = InArgs._Color;
		}
		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(14.0, 14.0); }
		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& Geometry, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle& Style, bool) const override
		{
			const FVector2f C = Geometry.GetLocalSize() * 0.5f;
			const bool bOpen = Open.Get(true);
			const FLinearColor Tint = Color.Get(MwhUi::Foreground) * Style.GetColorAndOpacityTint();
			// the triangle as a stack of one pixel lines (a down arrow 9 wide, a right arrow 9 tall)
			for (int32 K = -4; K <= 4; ++K)
			{
				const float Reach = 4.5f - FMath::Abs(float(K)) * 0.5f - 0.5f;
				TArray<FVector2f> Line;
				if (bOpen)
				{
					Line = { FVector2f(C.X + K, C.Y - 2.5f), FVector2f(C.X + K, C.Y - 2.5f + Reach * 0.9f + 1.f) };
				}
				else
				{
					Line = { FVector2f(C.X - 2.5f, C.Y + K), FVector2f(C.X - 2.5f + Reach * 0.9f + 1.f, C.Y + K) };
				}
				FSlateDrawElement::MakeLines(Out, LayerId, Geometry.ToPaintGeometry(), MoveTemp(Line), ESlateDrawEffect::None, Tint, true, 1.2f);
			}
			return LayerId;
		}

	private:
		TAttribute<bool> Open;
		TAttribute<FLinearColor> Color;
	};

	/** A section header the panel can fold, as the Creator's tool panel draws it (SMetaHumanCharacterEditorToolPanel): a bar 24 high in the section's
	 *  label grey, the arrow and the name in the bold font; a click toggles (the press holds the pointer). The panel finds it by its tag (see
	 *  SMwhCreatorPanel::FoldRows) */
	class SMwhFoldHeader : public SMwhClickable
	{
	public:
		SLATE_BEGIN_ARGS(SMwhFoldHeader) : _Small(false) {}
			SLATE_ARGUMENT(FText, Text)
			SLATE_ARGUMENT(bool, Small)
			SLATE_ATTRIBUTE(bool, Open)
			SLATE_EVENT(FSimpleDelegate, OnToggle)
			/** What the bar carries at its right end (the body groups' pin: SMetaHumanCharacterEditorToolPanel's HeaderContent) */
			SLATE_NAMED_SLOT(FArguments, Trailing)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnClicked = InArgs._OnToggle;
			bCaptures = true;
			// (the label bar's top corners rounded, its bottom square where the section's body meets it)
			static const FSlateRoundedBoxBrush TopRounded(FLinearColor::White, FVector4(4.f, 4.f, 0.f, 0.f));
			ChildSlot
				[
					SNew(SBorder).BorderImage(&TopRounded).Padding(FMargin(4.f, 0.f))
					.BorderBackgroundColor(FSlateColor(InArgs._Small ? MwhUi::SubSectionLabel : MwhUi::SectionLabel))
					[
						SNew(SBox).HeightOverride(24.f)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 4.f, 0.f)
							[
								SNew(SMwhFoldArrow).Open(InArgs._Open)
								.Color_Lambda([this]() { return IsHovered() ? MwhUi::ForegroundHover : MwhUi::Foreground; })
							]
							+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
							[
								SNew(STextBlock).Text(InArgs._Text).Font(MwhUi::Font(InArgs._Small ? 9.5f : 10.f, true))
								.ColorAndOpacity_Lambda([this]() { return FSlateColor(IsHovered() ? MwhUi::ForegroundHover : MwhUi::Ink); })
							]
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
							[
								InArgs._Trailing.Widget
							]
						]
					]
				];
		}
	};

	/** A tab of the Creator's category column (FMetaHumanCharacterEditorToolkitBuilder::BuildCategoryColumnWidget with the editor's
	 *  "CategoryDrivenContentBuilderToolbarWithLabels" style): the 20 px icon 9 px from the top, the name under it in the small font, wrapped at
	 *  56 px, the primary colour while it is the open tab and the hover grey under the pointer */
	class SMwhCategoryTab : public SMwhClickable
	{
	public:
		SLATE_BEGIN_ARGS(SMwhCategoryTab) {}
			SLATE_ARGUMENT(FText, Label)
			SLATE_ARGUMENT(FString, Icon)
			SLATE_ARGUMENT(FText, Tip)
			SLATE_ATTRIBUTE(bool, Selected)
			SLATE_EVENT(FSimpleDelegate, OnClicked)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnClicked = InArgs._OnClicked;
			Tip = InArgs._Tip;
			const TAttribute<bool> Selected = InArgs._Selected;
			ChildSlot
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(0.f)
					.BorderBackgroundColor_Lambda([this, Selected]()
						{
							const bool bOn = Selected.Get(false);
							return FSlateColor(bOn ? (bPressed ? MwhUi::PrimaryPress : IsHovered() ? MwhUi::PrimaryHover : MwhUi::Primary)
								: IsHovered() ? MwhUi::Hover : FLinearColor::Transparent);
						})
					[
						SNew(SVerticalBox)
						+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 9.f, 0.f, 0.f)
						[
							SNew(SMwhImage).Path(InArgs._Icon).Size(FVector2D(20.0, 20.0))
						]
						+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(4.f, 5.f, 4.f, 9.f)
						[
							SNew(STextBlock).Text(InArgs._Label).Font(MwhUi::Font(8.f)).WrapTextAt(56.f).Justification(ETextJustify::Center)
							.ColorAndOpacity_Lambda([this, Selected]() { return FSlateColor(Selected.Get(false) || IsHovered() ? MwhUi::ForegroundHover : MwhUi::Foreground); })
						]
					]
				];
		}
	};

	/** The preset being dragged onto a blend slot, drawn under the pointer (the drag opens no window of its own on the web): its picture, a little
	 *  transparent */
	class SMwhDragGhost : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SMwhDragGhost) {}
			SLATE_ARGUMENT(TWeakObjectPtr<AMwhSculptPlayerController>, Controller)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			Controller = InArgs._Controller;
			Brush.DrawAs = ESlateBrushDrawType::Image;
			Brush.SetUVRegion(MwhUi::PortraitUV());
			SetVisibility(EVisibility::HitTestInvisible);
		}
		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D::ZeroVector; }
		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle&, bool) const override
		{
			const TSharedPtr<FMwhPresetDragDrop> Drag = MwhUi::PresetDrag();
			UTexture2D* Texture = Drag.IsValid() && Controller.IsValid() ? Controller->GetPresetThumbnail(Drag->Preset) : nullptr;
			if (!Texture)
			{
				return LayerId;
			}
			// (a saved character's picture is a portrait already)
			Brush.SetUVRegion(Drag->Preset >= FMwhCharacterLibrary::FirstIndex ? FBox2f(FVector2f(0.f, 0.f), FVector2f(1.f, 1.f)) : MwhUi::PortraitUV());
			const FVector2f At = G.AbsoluteToLocal(FSlateApplication::Get().GetCursorPos());
			const FVector2f Size(56.f, 56.f);
			Brush.SetResourceObject(Texture);
			Brush.ImageSize = FVector2D(Size);
			FSlateDrawElement::MakeBox(Out, LayerId, G.ToPaintGeometry(Size, FSlateLayoutTransform(At - Size * 0.5f)), &Brush, ESlateDrawEffect::None, FLinearColor(1.f, 1.f, 1.f, 0.8f));
			return LayerId + 1;
		}

	private:
		TWeakObjectPtr<AMwhSculptPlayerController> Controller;
		mutable FSlateBrush Brush;
	};

	/** The colour block of a UV colour row (SUVColorPicker's SColorBlock, its colour sampled from the picture at U, V): the picture's few pixels
	 *  round (U, V), a rounded box; a click opens or closes the picker; the hover grey frames it */
	class SMwhUVSwatch : public SMwhClickable
	{
	public:
		SLATE_BEGIN_ARGS(SMwhUVSwatch) {}
			SLATE_ATTRIBUTE(UTexture2D*, Image)
			SLATE_ATTRIBUTE(FVector2f, Value)
			SLATE_ARGUMENT(FText, Tip)
			SLATE_EVENT(FSimpleDelegate, OnClicked)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnClicked = InArgs._OnClicked;
			Tip = InArgs._Tip;
			Image = InArgs._Image;
			Value = InArgs._Value;
			Brush.DrawAs = ESlateBrushDrawType::RoundedBox;
			Brush.OutlineSettings = FSlateBrushOutlineSettings(2.f);
			ChildSlot
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(1.f)
					.BorderBackgroundColor_Lambda([this]() { return FSlateColor(IsHovered() ? MwhUi::Hover : MwhUi::Dropdown); })
					[
						SNew(SImage).Image_Lambda([this]() -> const FSlateBrush*
							{
								UTexture2D* Texture = Image.Get(nullptr);
								if (!Texture)
								{
									return MwhUi::Solid();
								}
								// (half a percent of the picture round the point: its colour there)
								const FVector2f At(FMath::Clamp(Value.Get().X, 0.005f, 0.995f), FMath::Clamp(Value.Get().Y, 0.005f, 0.995f));
								Brush.SetResourceObject(Texture);
								Brush.SetUVRegion(FBox2f(At - FVector2f(0.004f), At + FVector2f(0.004f)));
								return &Brush;
							})
						.ColorAndOpacity_Lambda([this]() { return Image.Get(nullptr) ? FSlateColor(FLinearColor::White) : FSlateColor(MwhUi::Track); })
					]
				];
		}

	private:
		TAttribute<UTexture2D*> Image;
		TAttribute<FVector2f> Value;
		mutable FSlateBrush Brush;
	};

	/** The panel's left edge: a drag makes the panel wider or narrower (MwhUi::PanelWidth), a light line while the pointer is on it */
	class SMwhPanelGrip : public SMwhDragLeaf
	{
	public:
		SLATE_BEGIN_ARGS(SMwhPanelGrip) {}
			/** The edge was let go */
			SLATE_EVENT(FSimpleDelegate, OnResized)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnBegin = FSimpleDelegate::CreateLambda([this]() { bPressing = true; });
			OnCommitted = InArgs._OnResized;
			SetCursor(EMouseCursor::ResizeLeftRight);
		}
		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(6.0, 0.0); }
		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& Geometry, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle&, bool) const override
		{
			// (the pointer held, not bDragging: that stays set when the window loses the pointer in the middle of a drag)
			const bool bHeld = HasMouseCapture();
			if (IsHovered() || bHeld)
			{
				FSlateDrawElement::MakeBox(Out, LayerId, Geometry.ToPaintGeometry(FVector2f(2.f, Geometry.GetLocalSize().Y), FSlateLayoutTransform()), MwhUi::Solid(),
					ESlateDrawEffect::None, bHeld ? MwhUi::Primary : MwhUi::Hover);
			}
			return LayerId;
		}

	protected:
		virtual void SetFromPointer(const FGeometry& Geometry, const FPointerEvent& Event) override
		{
			// (from where the press was, not from the edge: the edge is where the last frame drew it, and a frame can bring several moves)
			const float X = float(Event.GetScreenSpacePosition().X);
			if (bPressing)
			{
				bPressing = false;
				PressX = X;
				PressWidth = MwhUi::PanelWidth();
				return;
			}
			const float Scale = FMath::Max(Geometry.GetAccumulatedLayoutTransform().GetScale(), 0.01f);
			MwhUi::SetPanelWidth(PressWidth + (PressX - X) / Scale);
		}

	private:
		bool bPressing = false;
		float PressX = 0.f;
		float PressWidth = 0.f;
	};

	/** The tag a section header carries: its panel and its name, so the panel's folded sections are remembered by them (a sub-section's tag has
	 *  the second prefix: its rows take the sub-section's body grey) */
	const TCHAR* FoldTagPrefix = TEXT("MwhFold|");
	const TCHAR* SubFoldTagPrefix = TEXT("MwhFoldSub|");
}

void SMwhCreatorPanel::Construct(const FArguments& InArgs)
{
	Controller = InArgs._Controller;
	// (the eye presets' file starts reading now: a few KB, so the Eyes tool has its tiles' names when it opens)
	MwhCreatorPanel::PreloadEyePresets();
	// The rail as the Creator's 5.9 has it (MetaHumanCharacterEditorCommands.cpp, its tooltips; MetaHumanCharacterEditorStyle.cpp, its icons): a
	// tab holds the tools its palette lists
	Tabs = {
		{ LOCTEXT("Presets", "Presets"), LOCTEXT("PresetsTabTip", "Browse and apply pre-built MetaHuman templates. Gives a starting point for appearance before diving into custom adjustments."),
			TEXT("Rail/Ribbon_Library"), { EMwhPanel::Presets } },
		{ LOCTEXT("Import", "Import"), LOCTEXT("ImportTabTip", "Import external mesh or data to drive your MetaHuman's head and body shape."), TEXT("Rail/Ribbon_Import"), { EMwhPanel::Import } },
		// (a tab with one tool shows no strip)
		{ LOCTEXT("HeadAndBody", "Head & Body"), LOCTEXT("HeadAndBodyTip", "Main editing workspace for sculpting the head shape, blending features, and configuring body proportions."),
			// (the palette's own order, MetaHumanCharacterEditorModeToolkit.cpp BodyCommands; its first tool, Blend, opens with the tab)
			TEXT("Rail/Ribbon_Body"), { EMwhPanel::Blend, EMwhPanel::Body, EMwhPanel::Sculpt, EMwhPanel::HeadSculpt, EMwhPanel::TeethEyelashes } },
		{ LOCTEXT("Materials", "Materials"), LOCTEXT("MaterialsTip", "Use the materials controls to customize the character's skin, eyes, makeup, and teeth."),
			// (the Creator's five, in its order: the body's skin, its hands and feet are in the one Skin tool)
			TEXT("Rail/Ribbon_Materials"), { EMwhPanel::Skin, EMwhPanel::Eyes, EMwhPanel::Makeup, EMwhPanel::MaterialsOverrides, EMwhPanel::MaterialsTeethEyelashes } },
		{ LOCTEXT("HairAndClothing", "Hair & Clothing"), LOCTEXT("HairAndClothingTip", "Select and style your MetaHuman's hairstyle, eyebrows, eyelashes, facial hair and clothing from a library of groom assets."),
			TEXT("Rail/Ribbon_HairAndClothing"), { EMwhPanel::Wardrobe, EMwhPanel::Costume } },
		{ LOCTEXT("Export", "Export"), LOCTEXT("ExportTip", "Download the MetaHuman assets to your Unreal Engine project or export source files for use in a DCC pipeline."),
			TEXT("Rail/Export"), { EMwhPanel::Export, EMwhPanel::ExportDcc, EMwhPanel::ExportDna, EMwhPanel::ExportGeometry, EMwhPanel::ExportMaterials } },
		// (this port's own: the rig and the Creator's template animations; the icon is the Creator's rig button's)
		{ LOCTEXT("Animate", "Rig & Animate"), LOCTEXT("AnimateTip", "Rig the face and play the Creator's template animations on the face and body, and light and frame the character."),
			TEXT("Rail/Rig"), { EMwhPanel::Preview } },
	};
	TabTool.Reset();
	for (const FTab& Tab : Tabs)
	{
		TabTool.Add(Tab.Tools[0]);
	}
	TSharedRef<SVerticalBox> Rail = SNew(SVerticalBox);
	for (int32 TabIndex = 0; TabIndex < Tabs.Num(); ++TabIndex)
	{
		Rail->AddSlot().AutoHeight().Padding(0.f, 1.f)
			[
				SNew(SMwhCategoryTab).Label(Tabs[TabIndex].Label).Icon(Tabs[TabIndex].Icon).Tip(Tabs[TabIndex].Tip)
				.Selected_Lambda([this, TabIndex]() { return Controller.IsValid() && TabOf(Controller->GetPanel()) == TabIndex; })
				.OnClicked_Lambda([this, TabIndex]()
					{
						if (Controller.IsValid())
						{
							Controller->SetPanel(TabTool.IsValidIndex(TabIndex) ? TabTool[TabIndex] : Tabs[TabIndex].Tools[0]);
						}
					})
			];
	}

	ChildSlot
		[
			SNew(SBox).WidthOverride_Lambda([]() { return FOptionalSize(MwhUi::PanelWidth()); })
			[
				SNew(SOverlay)
				+ SOverlay::Slot()
				[
					// (the top is the character's row, below: CharacterRow)
					SNew(SBorder).BorderImage(MwhUi::Solid()).BorderBackgroundColor(FSlateColor(MwhUi::Panel)).Padding(FMargin(6.f, 6.f + CharacterRowHeight, 6.f, 6.f))
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth()
						[
							SNew(SBox).WidthOverride(RailWidth)[Rail]
						]
						+ SHorizontalBox::Slot().FillWidth(1.f).Padding(6.f, 0.f, 0.f, 0.f)
						[
							// The tools of the tab stay at the top (the Creator's palette); under them the content column: its scrollbar always
							// takes its place, so a panel whose content grows past (or shrinks under) the height never changes the text's width,
							// and a hint never re-wraps under the controls (the Wardrobe jumped 14 px)
							SNew(SVerticalBox)
							+ SVerticalBox::Slot().AutoHeight()
							[
								SAssignNew(StripBox, SBox)
							]
							+ SVerticalBox::Slot().FillHeight(1.f)
							[
								SNew(SOverlay)
								+ SOverlay::Slot()
								[
									SNew(SVerticalBox)
									+ SVerticalBox::Slot().FillHeight(1.f)
									[
										SAssignNew(Scroll, SScrollBox).Style(&BoxStyle()).ScrollBarStyle(&BarStyle()).ScrollBarAlwaysVisible(true)
										+ SScrollBox::Slot()
										[
											SAssignNew(Content, SBox)
										]
									]
									// a tool's fixed footer, outside the scrolling part (the Wardrobe's Accessory toolbar, as the Creator's wardrobe tool view adds
									// it after its scroll box: SMetaHumanCharacterEditorWardrobeToolView.cpp)
									+ SVerticalBox::Slot().AutoHeight()
									[
										SAssignNew(FooterBox, SBox)
									]
								]
								// Until the first view (the face model started, its face on screen) the tools do nothing: a slider would act on a face that is
								// not there. A preset tile does not wait: its pick is queued and goes in the moment the view is ready (UX round).
								+ SOverlay::Slot()
								[
									// While a character is being put together under the frozen picture (a preset, an undo, an import) the tools that edit it wait
									// the same way: a press says so (RefuseEditWhileHolding)
									SNew(SBorder)
									.Visibility_Lambda([this]()
										{
											const bool bCovered = Controller.IsValid() && (Controller->IsViewReady() ? IsEditTool(Controller->GetPanel()) && Controller->IsHoldClosed()
												: Controller->GetPanel() != EMwhPanel::Presets);
											return bCovered ? EVisibility::Visible : EVisibility::Collapsed;
										})
									.OnMouseButtonDown_Lambda([this](const FGeometry&, const FPointerEvent&)
										{
											if (Controller.IsValid())
											{
												Controller->RefuseEditWhileHolding();
											}
											return FReply::Handled();
										})
									.BorderImage(MwhUi::Solid()).BorderBackgroundColor(FSlateColor(FLinearColor(0.02f, 0.02f, 0.03f, 0.35f)))
								]
							]
						]
					]
				]
				+ SOverlay::Slot().VAlign(VAlign_Top).Padding(6.f, 6.f, 6.f, 0.f)
				[
					CharacterRow([this]() { ToggleCharacters(); })
				]
				// The start's one line, a banner along the panel's foot: it covers nothing (the tiles' names stay readable and clickable)
				+ SOverlay::Slot().VAlign(VAlign_Bottom)
				[
					SNew(SBorder)
					.Visibility_Lambda([this]() { return Controller.IsValid() && !Controller->IsViewReady() ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
					.BorderImage(MwhUi::Solid()).BorderBackgroundColor(FSlateColor(FLinearColor(0.02f, 0.02f, 0.03f, 0.92f))).Padding(FMargin(12.f, 8.f))
					[
						SNew(STextBlock).Font(MwhUi::Font(10.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink)).AutoWrapText(true)
						.Text_Lambda([this, Queued = LOCTEXT("PanelQueued", "The Creator is starting up. Your pick is saved and loads as soon as it is ready."),
							Waits = LOCTEXT("PanelWaits", "The Creator is starting up. Pick a preset now and it loads as soon as it is ready; the other tools open in a moment."),
							Early = LOCTEXT("PanelEarly", "You can turn and light the character already. The editing tools are still loading; pick a preset now and it loads as soon as they are ready.")]()
							{
								return Controller.IsValid() && Controller->GetQueuedPreset() != INDEX_NONE ? Queued : Controller.IsValid() && Controller->IsEarlyView() ? Early : Waits;
							})
					]
				]
				+ SOverlay::Slot().VAlign(VAlign_Bottom)
				[
					KeptCharacterRow()
				]
				+ SOverlay::Slot().HAlign(HAlign_Left)
				[
					// (the Blend tool's picture is made for the width it opens at)
					SNew(SMwhPanelGrip).OnResized_Lambda([this]() { if (Shown == EMwhPanel::Blend) { Refresh(); } })
				]
				// a preset dragged onto a blend slot, under the pointer
				+ SOverlay::Slot()
				[
					SNew(SMwhDragGhost).Controller(Controller)
				]
			]
		];
	Refresh();
}

void SMwhCreatorPanel::Refresh()
{
	if (!Controller.IsValid() || !Content.IsValid())
	{
		return;
	}
	const EMwhPanel Before = Shown;
	Shown = Controller->GetPanel();
	if (Shown != Before)
	{
		if (Scroll.IsValid())
		{
			ScrollOffsets.Add(Before, Scroll->GetScrollOffset());
		}
		// (a name that was being typed for a saved character stays behind with its tool)
		RenamingId = 0;
		bNamingPreset = false;
	}
	// (a tool that has a fixed footer or sub-tools sets them while it builds)
	PanelFooter.Reset();
	PanelSubTools.Reset();
	TSharedRef<SWidget> Body = SNullWidget::NullWidget;
	switch (Shown)
	{
	case EMwhPanel::Presets: Body = BuildPresets(); break;
	case EMwhPanel::Blend: Body = BuildBlend(); break;
	case EMwhPanel::Sculpt: Body = BuildSculpt(); break;
	case EMwhPanel::HeadSculpt: Body = BuildHeadSculpt(); break;
	case EMwhPanel::TeethEyelashes: Body = BuildTeethEyelashes(); break;
	case EMwhPanel::Skin: Body = BuildSkin(); break;
	case EMwhPanel::Eyes: Body = BuildEyes(); break;
	case EMwhPanel::Makeup: Body = BuildMakeup(); break;
	case EMwhPanel::MaterialsTeethEyelashes: Body = BuildMaterialsTeethEyelashes(); break;
	case EMwhPanel::MaterialsOverrides: Body = BuildMaterialsOverrides(); break;
	case EMwhPanel::Body: Body = BuildBody(); break;
	case EMwhPanel::BodyBlend: Body = BuildBlend(); break;
	case EMwhPanel::BodySkin: Body = BuildSkin(); break;
	case EMwhPanel::Preview: Body = BuildPreview(); break;
	case EMwhPanel::Wardrobe: Body = BuildWardrobe(); break;
	case EMwhPanel::Costume: Body = BuildCostume(); break;
	case EMwhPanel::Characters: Body = BuildCharacters(); break;
	case EMwhPanel::Import:
		Body = BuildImport();
		break;
	case EMwhPanel::Export:
	case EMwhPanel::ExportDcc:
	case EMwhPanel::ExportDna:
	case EMwhPanel::ExportGeometry:
	case EMwhPanel::ExportMaterials:
		Body = BuildExport(Shown);
		break;
	}
	// the section headers fold the rows under them (FoldRows)
	if (Body->GetType() == FName(TEXT("SVerticalBox")))
	{
		FoldRows(static_cast<SVerticalBox&>(Body.Get()));
	}
	const int32 Tab = TabOf(Shown);
	if (TabTool.IsValidIndex(Tab))
	{
		TabTool[Tab] = Shown;
	}
	if (StripBox.IsValid())
	{
		StripBox->SetContent(ToolHead());
	}
	Content->SetContent(Body);
	if (FooterBox.IsValid())
	{
		FooterBox->SetContent(PanelFooter.IsValid() ? PanelFooter.ToSharedRef() : SNullWidget::NullWidget);
	}
	// another tool opens where it was left, at its top the first time (UpdateActiveToolViewStatus); a rebuild of the same tool stays where it is
	if (Before != Shown && Scroll.IsValid())
	{
		Scroll->SetScrollOffset(ScrollOffsets.FindRef(Shown));
	}
}

bool SMwhCreatorPanel::IsInUse() const
{
	if (!FSlateApplication::IsInitialized())
	{
		return false;
	}
	const FSlateApplication& App = FSlateApplication::Get();
	if (App.GetPressedMouseButtons().Num() > 0 || App.AnyMenusVisible())
	{
		return true;
	}
	// (a number box being typed into, or the search box: both are a SEditableText inside)
	const TSharedPtr<SWidget> Focused = App.GetKeyboardFocusedWidget();
	return Focused.IsValid() && Focused->GetType() == FName(TEXT("SEditableText")) && HasFocusedDescendants();
}

int32 SMwhCreatorPanel::TabOf(EMwhPanel Panel) const
{
	for (int32 Index = 0; Index < Tabs.Num(); ++Index)
	{
		if (Tabs[Index].Tools.Contains(Panel))
		{
			return Index;
		}
	}
	return INDEX_NONE;
}

TSharedRef<SWidget> SMwhCreatorPanel::HeadBar(const FText& Name) const
{
	// (ToolkitStyle.cpp: the title's bold 10, the header grey)
	return SNew(SBorder).BorderImage(MwhUi::Solid()).BorderBackgroundColor(FSlateColor(MwhUi::Header)).Padding(FMargin(8.f, 3.f))
		[
			SNew(STextBlock).Text(Name).Font(MwhUi::Font(10.f, true)).ColorAndOpacity(FSlateColor(MwhUi::Foreground))
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::ToolHead() const
{
	const int32 Tab = TabOf(Shown);
	if (Shown == EMwhPanel::Characters)
	{
		return SNew(SBox).Padding(FMargin(0.f, 0.f, 6.f, 4.f))[HeadBar(LOCTEXT("MyCharacters", "My Characters"))];
	}
	if (!Tabs.IsValidIndex(Tab))
	{
		return SNullWidget::NullWidget;
	}
	TSharedRef<SVerticalBox> Head = SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 6.f, 4.f)[HeadBar(Tabs[Tab].Label)];
	// (a tab with one tool shows no strip)
	if (Tabs[Tab].Tools.Num() > 1)
	{
		Head->AddSlot().AutoHeight()[ToolStrip()];
	}
	if (PanelSubTools.IsValid())
	{
		Head->AddSlot().AutoHeight().Padding(0.f, 0.f, 6.f, 0.f)[PanelSubTools.ToSharedRef()];
	}
	return Head;
}

void SMwhCreatorPanel::SetSubTools(const FText& ToolName, const TSharedRef<SWidget>& Strip)
{
	PanelSubTools = SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()[HeadBar(ToolName)]
		+ SVerticalBox::Slot().AutoHeight()[Strip];
}

TSharedRef<SWidget> SMwhCreatorPanel::ToolStrip() const
{
	// the Creator's tools, their tooltips (MetaHumanCharacterEditorCommands.cpp) and icons (MetaHumanCharacterEditorStyle.cpp: Makeup and the
	// Materials Teeth & Eyelashes take the head model's icon there too)
	struct FToolName { EMwhPanel Panel; FText Label; FText Tip; const TCHAR* Icon; };
	static const TArray<FToolName> Names = {
		{ EMwhPanel::Body, LOCTEXT("ToolBody", "Body Params"), LOCTEXT("ToolBodyTip", "Control your character's body shape using parametric or fixed modes."), TEXT("Tools/Tools_Body_Model") },
		{ EMwhPanel::Blend, LOCTEXT("ToolBlend", "Blend"), LOCTEXT("ToolBlendTip", "Blend between up to four existing MetaHuman presets to create a unique face and body. Drag blending handles to weight the influence of each source character."), TEXT("Tools/Tools_Body_Blend") },
		{ EMwhPanel::TeethEyelashes, LOCTEXT("ToolTeethEyelashes", "Teeth & Eyelashes"), LOCTEXT("ToolTeethEyelashesTip", "Granular customization for your character's teeth and eyelashes."), TEXT("Tools/Tools_Head_Model") },
		{ EMwhPanel::Sculpt, LOCTEXT("ToolSculpt", "Head Transform"), LOCTEXT("ToolSculptTip", "Make broad adjustments to the position of your character's facial features."), TEXT("Tools/ScreenSpaceMove") },
		{ EMwhPanel::HeadSculpt, LOCTEXT("ToolHeadSculpt", "Head Sculpt"), LOCTEXT("ToolHeadSculptTip", "Make fine adjustments to a smaller area of your character's face."), TEXT("Tools/Manipulator_SculptHead") },
		{ EMwhPanel::Skin, LOCTEXT("ToolSkin", "Skin"), LOCTEXT("ToolSkinTip", "Skin, edit the Character's look through skin parameters, textures, and accents"), TEXT("Tools/Tools_Materials_Skin") },
		{ EMwhPanel::Eyes, LOCTEXT("ToolEyes", "Eyes"), LOCTEXT("ToolEyesTip", "Eyes, select from presets and customize the look of the Character's eyes"), TEXT("Tools/Tools_Materials_Eyes") },
		{ EMwhPanel::Makeup, LOCTEXT("ToolMakeup", "Makeup"), LOCTEXT("ToolMakeupTip", "Makeup, select from presets and customize the makeup of the face's regions"), TEXT("Tools/Tools_Head_Model") },
		{ EMwhPanel::MaterialsOverrides, LOCTEXT("ToolMatOverrides", "Texture & Material Overrides"), LOCTEXT("ToolMatOverridesTip", "Put your own pictures on the skin in place of the character's maps"), TEXT("Rail/Ribbon_Materials") },
		{ EMwhPanel::MaterialsTeethEyelashes, LOCTEXT("ToolMatTeeth", "Teeth & Eyelashes"), LOCTEXT("ToolMatTeethTip", "Teeth and Eyelashes, select and configure the materials details of teeth and eyelashes"), TEXT("Tools/Tools_Head_Model") },
		{ EMwhPanel::Wardrobe, LOCTEXT("ToolWardrobe", "Selection"), LOCTEXT("ToolWardrobeTip", "Selection, Select clothing and hair to accessorize the Character"), TEXT("Tools/Tools_HnC_Selection") },
		{ EMwhPanel::Costume, LOCTEXT("ToolCostume", "Details"), LOCTEXT("ToolCostumeTip", "Details, change the parameters for each selected clothing and groom accessory"), TEXT("Tools/Tools_HnC_Details") },
		{ EMwhPanel::Export, LOCTEXT("ToolExportCharacter", "Character File"), LOCTEXT("ToolExportCharacterTip", "Save the character as a .mwh file, this port's own format: everything of it, exactly. Import opens it again."), TEXT("Tools/Export") },
		{ EMwhPanel::ExportDcc, LOCTEXT("DCCExport", "DCC Export"), LOCTEXT("DCCExportTip", "Export character data for DCC tools"), TEXT("Tools/Export") },
		{ EMwhPanel::ExportDna, LOCTEXT("DNAExport", "DNA Export"), LOCTEXT("DNAExportTip", "Export character DNA data"), TEXT("Tools/Export") },
		{ EMwhPanel::ExportGeometry, LOCTEXT("GeometryExport", "Geometry Export"), LOCTEXT("GeometryExportTip", "Export character geometry data"), TEXT("Tools/Export") },
		{ EMwhPanel::ExportMaterials, LOCTEXT("MaterialsExport", "Materials Export"), LOCTEXT("MaterialsExportTip", "Export character materials data"), TEXT("Tools/Export") },
	};
	// (the slim palette toolbar's uniform blocks: two columns, 4 px apart)
	TSharedRef<SUniformGridPanel> Strip = SNew(SUniformGridPanel).SlotPadding(FMargin(2.f));
	const int32 Tab = TabOf(Shown);
	int32 Count = 0;
	if (Tabs.IsValidIndex(Tab))
	{
		for (const EMwhPanel Tool : Tabs[Tab].Tools)
		{
			for (const FToolName& Name : Names)
			{
				if (Name.Panel == Tool)
				{
					Strip->AddSlot(Count % 2, Count / 2)
						[
							SNew(SMwhPaletteButton).Label(Name.Label).Icon(Name.Icon).Tip(Name.Tip)
							.Selected_Lambda([this, Tool]() { return Controller.IsValid() && Controller->GetPanel() == Tool; })
							.OnClicked_Lambda([this, Tool]() { if (Controller.IsValid()) { Controller->SetPanel(Tool); } })
						];
					++Count;
				}
			}
		}
	}
	return SNew(SBox).Padding(FMargin(0.f, 0.f, 8.f, 6.f))[Strip];
}

TSharedRef<SWidget> SMwhCreatorPanel::SubToolStrip(const TArray<TPair<FText, FText>>& Names, TFunction<int32()> Selected, TFunction<void(int32)> OnPick) const
{
	// a tool's sub-tools as the Creator shows them (FMetaHumanCharacterEditorModeToolkit::CreateSubToolsToolbar): the slim palette toolbar, each
	// with the sub-tool dot
	TSharedRef<SUniformGridPanel> Strip = SNew(SUniformGridPanel).SlotPadding(FMargin(2.f));
	// (the Creator's panel is wider than this column: a name that would be cut short, "Fixed (Compatibility)", gets a row of its own)
	bool bStacked = false;
	for (const TPair<FText, FText>& Name : Names)
	{
		bStacked |= Name.Key.ToString().Len() > 16;
	}
	for (int32 Index = 0; Index < Names.Num(); ++Index)
	{
		Strip->AddSlot(bStacked ? 0 : Index % 2, bStacked ? Index : Index / 2)
			[
				SNew(SMwhPaletteButton).Label(Names[Index].Key).Tip(Names[Index].Value).Icon(TEXT("Tools/SubTools_Dot"))
				.Selected_Lambda([Selected, Index]() { return Selected() == Index; })
				.OnClicked_Lambda([OnPick, Index]() { OnPick(Index); })
			];
	}
	return SNew(SBox).Padding(FMargin(0.f, 2.f, 0.f, 6.f))[Strip];
}

void SMwhCreatorPanel::ScrollTo(float Offset)
{
	if (Scroll.IsValid())
	{
		Scroll->SetScrollOffset(Offset);
	}
}

// -------------------------------------------------------------------------------------------------------------------
// The character and its look

AMwhLiveFace* SMwhCreatorPanel::LiveFace() const
{
	return Controller.IsValid() ? Controller->GetFace() : nullptr;
}

FMwhFaceLook SMwhCreatorPanel::Look() const
{
	return Controller.IsValid() ? Controller->GetLook() : FMwhFaceLook();
}

void SMwhCreatorPanel::Change(TFunctionRef<void(FMwhFaceLook&)> Edit, const FString& Label) const
{
	if (!Controller.IsValid())
	{
		return;
	}
	if (!Label.IsEmpty())
	{
		Controller->BeginEdit(Label);
	}
	FMwhFaceLook L = Controller->GetLook();
	Edit(L);
	Controller->ChangeLook(L);
}

void SMwhCreatorPanel::BeginEdit(const FString& Label, bool bGeometry) const
{
	if (Controller.IsValid())
	{
		Controller->BeginEdit(Label, bGeometry);
	}
}

// -------------------------------------------------------------------------------------------------------------------
// Rows

FName SMwhCreatorPanel::FoldId(EMwhPanel Panel, const FString& Section, bool bSmall)
{
	return FName(*FString::Printf(TEXT("%s%d|%s"), bSmall ? SubFoldTagPrefix : FoldTagPrefix, int32(Panel), *Section));
}

TSharedRef<SWidget> SMwhCreatorPanel::FoldHeader(const FText& Text, bool bSmall, TSharedPtr<SWidget> Trailing) const
{
	// a section header the visitor can fold (the Creator's tool panels are foldouts): the state is the panel's, kept by the section's name, so it
	// stays across a rebuild and a visit to another tool. FoldRows hides the rows under a folded header
	// The Creator's sections are its tool panels (SMetaHumanCharacterEditorToolPanel, 4 px apart in the tool view): a label bar and a body of their
	// own greys; a small header is a sub-section, one level down (Hands & Feet in Skin)
	const FName Id = FoldId(Shown, Text.ToString(), bSmall);
	return SNew(SBox).Tag(Id).Padding(bSmall ? FMargin(0.f, 4.f, 0.f, 0.f) : FMargin(0.f, 8.f, 0.f, 0.f))
		[
			SNew(SMwhFoldHeader).Text(Text).Small(bSmall)
			.Open_Lambda([this, Id]() { return !FoldSet(Id).Contains(Id); })
			.OnToggle_Lambda([this, Id]() { TSet<FName>& Set = FoldSet(Id); if (Set.Contains(Id)) { Set.Remove(Id); } else { Set.Add(Id); } })
			.Trailing()[Trailing.IsValid() ? Trailing.ToSharedRef() : SNullWidget::NullWidget]
		];
}

TSet<FName>& SMwhCreatorPanel::FoldSet(FName Id) const
{
	const bool bLibrary = !LibraryFold.IsNone() && Id == LibraryFold;
	const FString& Search = bLibrary ? LibrarySearch() : WardrobeSearch;
	if (Search.IsEmpty() || !(bLibrary || WardrobeFoldIds.Contains(Id)))
	{
		return Folded;
	}
	if (SearchFoldsText != Search)
	{
		SearchFoldsText = Search;
		SearchFolds.Reset();
	}
	return SearchFolds;
}

TSharedRef<SWidget> SMwhCreatorPanel::Title(const FText& Text) const
{
	return FoldHeader(Text, false);
}

void SMwhCreatorPanel::FoldRows(SVerticalBox& Box) const
{
	// The rows under a section header go with it when it is folded: each is wrapped in a box that collapses with the header's state, and that
	// box is the section's body (its grey, 4 px in from the sides), so a section reads as the Creator's tool panel does. A vertical box inside one
	// (a row group) is looked through for its own headers first. A small header belongs to the large one above it: it and its rows go with that one too
	FName Current, Parent;
	bool bSub = false;
	auto Shows = [this](FName Id, FName Above)
	{
		return MakeAttributeLambda([this, Id, Above]()
			{
				return FoldSet(Id).Contains(Id) || (Above != Id && !Above.IsNone() && FoldSet(Above).Contains(Above)) ? EVisibility::Collapsed : EVisibility::Visible;
			});
	};
	const FName ColumnType(TEXT("SVerticalBox"));
	for (int32 Index = 0; Index < Box.NumSlots(); ++Index)
	{
		SVerticalBox::FSlot& Slot = Box.GetSlot(Index);
		const TSharedRef<SWidget> Row = Slot.GetWidget();
		const FString RowTag = Row->GetTag().ToString();
		if (RowTag.StartsWith(FoldTagPrefix) || RowTag.StartsWith(SubFoldTagPrefix))
		{
			Current = Row->GetTag();
			bSub = RowTag.StartsWith(SubFoldTagPrefix);
			if (!bSub)
			{
				Parent = Current;
			}
			else if (!Parent.IsNone())
			{
				Slot.AttachWidget(SNew(SBox).Visibility(Shows(Parent, Parent))[Row]);
			}
			continue;
		}
		if (Row->GetType() == ColumnType)
		{
			FoldRows(static_cast<SVerticalBox&>(Row.Get()));
		}
		if (!Current.IsNone())
		{
			// (the row's own padding and alignment go inside the body, so the body's grey runs from row to row and side to side)
			const FMargin Padding = Slot.GetPadding();
			const EHorizontalAlignment Align = Slot.GetHorizontalAlignment();
			Slot.SetPadding(FMargin(0.f));
			Slot.SetHorizontalAlignment(HAlign_Fill);
			Slot.AttachWidget(SNew(SBorder).BorderImage(MwhUi::Solid()).HAlign(Align)
				.Padding(FMargin(Padding.Left + 4.f, Padding.Top, Padding.Right + 4.f, Padding.Bottom))
				.BorderBackgroundColor(FSlateColor(bSub ? MwhUi::SubSectionBody : MwhUi::SectionBody))
				.Visibility(Shows(Current, Parent))[Row]);
		}
	}
}

TSharedRef<SWidget> SMwhCreatorPanel::Hint(const FText& Text) const
{
	return SNew(SBox).Padding(FMargin(2.f, 2.f, 2.f, 6.f))
		[
			SNew(STextBlock).Text(Text).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::InkDim)).AutoWrapText(true)
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::WarningBox(const FText& Text) const
{
	return SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(8.f, 6.f)).BorderBackgroundColor(FSlateColor(MwhUi::Srgb(0x3A, 0x30, 0x14)))
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::Warning)).Text(Text)
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::SearchBox(const FText& HintText, TFunction<FString&()> Text) const
{
	// (the engine's search box: a magnifier while it is empty, a cross that clears it while it is not, both at its right end)
	const TSharedRef<SEditableTextBox> Edit = SNew(SEditableTextBox).Style(&SearchStyle()).HintText(HintText)
		.Text(FText::FromString(Text()))
		.OnTextChanged_Lambda([Text](const FText& NewText) { Text() = NewText.ToString().TrimStartAndEnd(); });
	const TWeakPtr<SEditableTextBox> WeakEdit = Edit;
	return SNew(SOverlay)
		+ SOverlay::Slot()
		[
			Edit
		]
		+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Center).Padding(0.f, 0.f, 6.f, 0.f)
		[
			SNew(SMwhMagnifier).Visibility_Lambda([Text]() { return Text().IsEmpty() ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
		]
		+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Center).Padding(0.f, 0.f, 2.f, 0.f)
		[
			SNew(SMwhButton).Text(FText::FromString(TEXT("\u00D7"))).FontSize(10.f).Tip(LOCTEXT("ClearSearch", "Clear the search"))
			.Visibility_Lambda([Text]() { return Text().IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
			.OnClicked_Lambda([Text, WeakEdit]()
				{
					Text().Reset();
					if (const TSharedPtr<SEditableTextBox> Pinned = WeakEdit.Pin())
					{
						Pinned->SetText(FText::GetEmpty());
					}
				})
		];
}

const FEditableTextBoxStyle& MwhCreatorPanel::TextBoxStyle()
{
	return SearchStyle();
}

TSharedRef<SWidget> SMwhCreatorPanel::CharacterRow(TFunction<void()> OnOpen) const
{
	TWeakObjectPtr<AMwhSculptPlayerController> Weak = Controller;
	auto CanSave = [Weak]() { const AMwhSculptPlayerController* C = Weak.Get(); return C && C->IsViewReady() && !C->IsImporting() && !C->IsExporting(); };
	// (what the box shows, entered or not: its GetText gives the name it is bound to)
	const TSharedRef<TOptional<FString>> Typed = MakeShared<TOptional<FString>>();
	TSharedRef<SEditableTextBox> NameBox = SNew(SEditableTextBox).Style(&SearchStyle()).Font(MwhUi::Font(10.f))
		.Text_Lambda([Weak, Cache = MakeShared<MwhUi::TCachedText<FString>>()]()
			{
				const FString Name = Weak.IsValid() ? Weak->GetCharacterName() : FString();
				return Cache->Get(Name, [&Name]() { return FText::FromString(Name); });
			})
		.MaximumLength(AMwhSculptPlayerController::MaxNameLength).SelectAllTextWhenFocused(true).RevertTextOnEscape(true)
		.OnTextChanged_Lambda([Typed](const FText& Text) { *Typed = Text.ToString(); })
		.OnTextCommitted_Lambda([Weak, Typed](const FText& Text, ETextCommit::Type Commit)
			{
				Typed->Reset();
				if (Weak.IsValid() && Commit != ETextCommit::OnCleared)
				{
					Weak->SetCharacterName(Text.ToString());
				}
				if (Commit == ETextCommit::OnEnter)
				{
					MwhUi::ReturnKeysToViewport();
				}
			});
	// (Ctrl+S while the name is typed: the name as it stands, and saved under it)
	NameBox->SetOnKeyDownHandler(FOnKeyDown::CreateLambda([Weak, Typed](const FGeometry&, const FKeyEvent& Event)
		{
			if (Event.GetKey() != EKeys::S || !Event.IsControlDown() || !Weak.IsValid())
			{
				return FReply::Unhandled();
			}
			if (Typed->IsSet())
			{
				Weak->SetCharacterName(Typed->GetValue());
			}
			Weak->SaveCharacter();
			return FReply::Handled();
		}));
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
		[
			SNew(SMwhTip).Tip(LOCTEXT("NameTip", "The character's name. Its files, links and packages carry it; a name you give stays when you pick a preset."))
			[
				NameBox
			]
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(3.f, 0.f, 6.f, 0.f)
		[
			// (hidden with its star, or an empty spot would say so of a saved character)
			SNew(SMwhTip).Tip(LOCTEXT("UnsavedTip", "This character has changes that are in no file yet. Save writes them to one."))
			.Visibility_Lambda([Weak]() { return Weak.IsValid() && Weak->IsUnsaved() ? EVisibility::Visible : EVisibility::Hidden; })
			[
				SNew(SBox).WidthOverride(8.f)
				[
					SNew(STextBlock).Text(LOCTEXT("UnsavedStar", "*")).Font(MwhUi::Font(12.f, true)).ColorAndOpacity(FSlateColor(MwhUi::Ink))
				]
			]
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
		[
			SNew(SMwhButton).Text(LOCTEXT("Save", "Save")).FontSize(10.f)
			.Tip(LOCTEXT("SaveTip", "Save the character: in My Characters (Open), and as a .mwh file (Ctrl+S)"))
			.Enabled_Lambda(CanSave)
			.OnClicked_Lambda([Weak]() { if (Weak.IsValid()) { Weak->SaveCharacter(); } })
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4.f, 0.f, 0.f, 0.f)
		[
			SNew(SMwhButton).Text(LOCTEXT("New", "New")).FontSize(10.f)
			.Tip(LOCTEXT("NewTip", "Start a new character: the blank head and body, without a preset's skin, hair and clothes. Undo brings this one back"))
			.Enabled_Lambda(CanSave)
			.OnClicked_Lambda([Weak]() { if (Weak.IsValid()) { Weak->NewCharacter(); } })
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4.f, 0.f, 0.f, 0.f)
		[
			SNew(SMwhButton).Text(LOCTEXT("OpenCharacters", "Open")).FontSize(10.f)
			.Tip(LOCTEXT("OpenCharactersTip", "My Characters: the ones you saved, with their pictures. Click again to go back to the tool you were in"))
			.Selected_Lambda([Weak]() { return Weak.IsValid() && Weak->GetPanel() == EMwhPanel::Characters; })
			.Enabled_Lambda([Weak]() { return Weak.IsValid() && Weak->IsViewReady(); })
			.OnClicked_Lambda(OnOpen)
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4.f, 0.f, 0.f, 0.f)
		[
			SNew(SMwhButton).Text(LOCTEXT("Picture", "Picture")).FontSize(10.f)
			.Tip(LOCTEXT("PictureTip", "Save a picture of the character as a PNG file, at the size it is drawn here, without the panel and the overlays (F9)"))
			.Enabled_Lambda([Weak]() { const AMwhSculptPlayerController* C = Weak.Get(); return C && C->IsViewReady() && !C->IsTakingPicture(); })
			.OnClicked_Lambda([Weak]() { if (Weak.IsValid()) { Weak->TakePicture(); } })
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::KeptCharacterRow() const
{
	TWeakObjectPtr<AMwhSculptPlayerController> Weak = Controller;
	auto CanOpen = [Weak]() { const AMwhSculptPlayerController* C = Weak.Get(); return C && !C->IsImporting() && !C->IsExporting(); };
	return SNew(SBorder)
		.Visibility_Lambda([Weak]() { return Weak.IsValid() && !Weak->GetKeptName().IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
		.BorderImage(MwhUi::Solid()).BorderBackgroundColor(FSlateColor(MwhUi::Header)).Padding(FMargin(12.f, 8.f))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
			[
				SNew(STextBlock).Font(MwhUi::Font(10.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink)).AutoWrapText(true)
				.Text_Lambda([Weak, Cache = MakeShared<MwhUi::TCachedText<FString>>()]()
					{
						const FString Name = Weak.IsValid() ? Weak->GetKeptName() : FString();
						const bool bUnsaved = Weak.IsValid() && Weak->IsKeptUnsaved();
						return Cache->Get(Name, [&Name, bUnsaved]()
							{
								return FText::Format(bUnsaved ? LOCTEXT("KeptUnsaved", "Your character from last time is still here: {0}, with changes that were not saved to a file.")
									: LOCTEXT("Kept", "Your character from last time is still here: {0}."), FText::FromString(Name));
							});
					})
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8.f, 0.f, 4.f, 0.f)
			[
				SNew(SMwhButton).Text(LOCTEXT("KeptOpen", "Open")).FontSize(10.f)
				.Tip(LOCTEXT("KeptOpenTip", "Open that character in place of this one. Undo brings this one back"))
				.Enabled_Lambda(CanOpen)
				.OnClicked_Lambda([Weak]() { if (Weak.IsValid()) { Weak->OpenKeptCharacter(); } })
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SMwhButton).Text(LOCTEXT("KeptNo", "Not Now")).FontSize(10.f)
				.Tip(LOCTEXT("KeptNoTip", "Go on with this character. The other one stays on this browser until you edit this one"))
				.OnClicked_Lambda([Weak]() { if (Weak.IsValid()) { Weak->DismissKeptCharacter(); } })
			]
		];
}

TSharedRef<SWidget> SMwhCreatorPanel::ButtonRow(const TArray<FText>& Labels, TFunction<void(int32)> OnPick, TFunction<bool(int32)> IsSelected) const
{
	TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);
	for (int32 Index = 0; Index < Labels.Num(); ++Index)
	{
		Row->AddSlot().FillWidth(1.f).Padding(2.f)
			[
				SNew(SMwhButton).Text(Labels[Index]).FontSize(9.f)
				.Selected(IsSelected ? TAttribute<bool>::CreateLambda([IsSelected, Index]() { return IsSelected(Index); }) : TAttribute<bool>())
				.OnClicked_Lambda([OnPick, Index]() { OnPick(Index); })
			];
	}
	return Row;
}

FString SMwhCreatorPanel::EditStepName(const FText& Label, const FString& Section)
{
	return Section.IsEmpty() ? Label.ToString() : Section + TEXT(" ") + Label.ToString();
}

FText SMwhCreatorPanel::RowTip(const FText& Label, const FString& Section) const
{
	return MwhRowTips::Of(Shown, Label.ToString(), Section);
}

TSharedRef<SWidget> SMwhCreatorPanel::Slider(const FText& Label, float Min, float Max, FLookFloat Field, int32 Decimals, const FString& Section) const
{
	// (the reset arrow returns to what a new look holds: the Creator's default of the property)
	FMwhFaceLook DefaultLook;
	const float Default = Field(DefaultLook);
	return SNew(SMwhSlider).Label(Label).Tip(RowTip(Label, Section)).Min(Min).Max(Max).Decimals(Decimals).DefaultValue(TOptional<float>(Default))
		.Value_Lambda([this, Field]() { FMwhFaceLook L = Look(); return Field(L); })
		.OnBegin_Lambda([this, Step = EditStepName(Label, Section)]() { BeginEdit(Step); })
		.OnChanged_Lambda([this, Field](float V) { Change([&Field, V](FMwhFaceLook& L) { Field(L) = V; }); });
}

TSharedRef<SWidget> SMwhCreatorPanel::SliderNormalized(const FText& Label, float Min, float Max, FLookFloat Field) const
{
	// (the Creator shows these 0 to 1 over the property's ClampMin..ClampMax: CreatePropertyNumericEntryNormalized, two decimals)
	FMwhFaceLook DefaultLook;
	const float Range = FMath::Max(Max - Min, UE_KINDA_SMALL_NUMBER);
	const float Default = (Field(DefaultLook) - Min) / Range;
	return SNew(SMwhSlider).Label(Label).Tip(RowTip(Label)).Min(0.f).Max(1.f).Decimals(2).DefaultValue(TOptional<float>(Default))
		.Value_Lambda([this, Field, Min, Range]() { FMwhFaceLook L = Look(); return (Field(L) - Min) / Range; })
		.OnBegin_Lambda([this, Label]() { BeginEdit(Label.ToString()); })
		.OnChanged_Lambda([this, Field, Min, Range](float V) { Change([&Field, V, Min, Range](FMwhFaceLook& L) { Field(L) = Min + FMath::Clamp(V, 0.f, 1.f) * Range; }); });
}

TSharedRef<SWidget> SMwhCreatorPanel::Check(const FText& Label, TFunction<bool()> Get, TFunction<void()> Toggle, const FText& Tip, TFunction<bool()> Differs) const
{
	// (the Creator's check box row: its reset sets the default back, which for a check box is the other state)
	return ResetRow(
		SNew(SMwhCheck).Label(Label).Tip(Tip.IsEmpty() ? RowTip(Label) : Tip)
		.Checked_Lambda([Get]() { return Get(); })
		.OnClicked_Lambda([Toggle]() { Toggle(); }),
		Differs, Differs ? Toggle : TFunction<void()>());
}

TSharedRef<SWidget> SMwhCreatorPanel::Toggle(const FText& Label, TFunction<bool&(FMwhFaceLook&)> Field, const FText& Tip) const
{
	FMwhFaceLook DefaultLook;
	const bool bDefault = Field(DefaultLook);
	auto Get = [this, Field]() { FMwhFaceLook L = Look(); return Field(L); };
	return Check(Label, Get,
		[this, Field, Label]() { Change([&Field](FMwhFaceLook& L) { Field(L) = !Field(L); }, Label.ToString()); }, Tip,
		[Get, bDefault]() { return Get() != bDefault; });
}

TSharedRef<SWidget> SMwhCreatorPanel::ControllerCheck(const FText& Label, TFunction<bool&(AMwhSculptPlayerController&)> Setting, const FText& Tip, bool bDefault) const
{
	return Check(Label, [this, Setting]() { return Controller.IsValid() && Setting(*Controller.Get()); },
		[this, Setting]() { if (Controller.IsValid()) { bool& bValue = Setting(*Controller.Get()); bValue = !bValue; } }, Tip,
		[this, Setting, bDefault]() { return Controller.IsValid() && Setting(*Controller.Get()) != bDefault; });
}

TSharedRef<SWidget> SMwhCreatorPanel::ResetRow(TSharedRef<SWidget> Row, TFunction<bool()> Differs, TFunction<void()> Reset) const
{
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SBox).MinDesiredHeight(24.f).Padding(FMargin(0.f, 1.f))
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)[Row]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(3.f, 0.f, 0.f, 0.f)
				[
					MwhUi::ResetButton(Differs, FSimpleDelegate::CreateLambda([Reset]() { if (Reset) { Reset(); } }))
				]
			]
		]
		+ SVerticalBox::Slot().AutoHeight()[MwhUi::Separator()];
}

TSharedRef<SWidget> SMwhCreatorPanel::PropertyRow(const FText& Label, TSharedRef<SWidget> Value, TFunction<bool()> Differs, TFunction<void()> Reset, const FText& Tip) const
{
	// (SMwhSlider's geometry: the label's share 0.45 of what the reset arrow leaves, the value's the rest)
	TSharedRef<SWidget> Row = SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(0.45f).VAlign(VAlign_Center).Padding(2.f, 0.f, 6.f, 0.f)
		[
			SNew(STextBlock).Text(Label).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::Ink))
		]
		+ SHorizontalBox::Slot().FillWidth(0.55f).VAlign(VAlign_Center)
		[
			Value
		];
	return ResetRow(SNew(SMwhTip).Tip(Tip.IsEmpty() ? RowTip(Label) : Tip)[Row], Differs, Reset);
}

TSharedRef<SWidget> SMwhCreatorPanel::ComboRow(const FText& Label, const TArray<FText>& Items, TFunction<int32()> Get, TFunction<void(int32)> Set, int32 Default,
	const FText& Tip) const
{
	return PropertyRow(Label,
		SNew(SMwhCombo).Items(Items).MinWidth(100.f)
		.Selected_Lambda([Get]() { return Get(); })
		.OnPicked_Lambda([Set](int32 Item) { Set(Item); }),
		[Get, Default]() { return Get() != Default; },
		[Set, Default]() { Set(Default); }, Tip);
}

TSharedRef<SWidget> SMwhCreatorPanel::UVColorRow(const FText& Label, TFunction<UTexture2D*()> Image, TFunction<FVector2f()> Get, TFunction<void(FVector2f)> Set,
	const FString& EditLabel, FVector2f Default, FVector2D PictureSize, const FText& ULabel, const FText& VLabel, TFunction<void()> OnBegin, TFunction<void()> OnReset) const
{
	// The Creator's row: the label, the colour block (the picture's colour at U, V), the reset arrow while U or V is not the default. Its block opens
	// a window titled with the label: the picture with the crosshair, then U and V (or the row's own names for them) as number boxes, two decimals.
	// Here the block opens the same beside the row; each drag in it is a step of the history, as there
	TSharedRef<TWeakPtr<SMwhColorPopup>> Popup = MakeShared<TWeakPtr<SMwhColorPopup>>();
	auto Begin = [this, EditLabel, OnBegin]() { OnBegin ? OnBegin() : BeginEdit(EditLabel); };
	auto Number = [Get, Set, Begin](const FText& Name, bool bU)
	{
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(0.25f).VAlign(VAlign_Center).Padding(10.f, 0.f, 4.f, 0.f)
			[
				SNew(STextBlock).Text(Name).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::Ink))
			]
			+ SHorizontalBox::Slot().FillWidth(0.75f).Padding(0.f, 1.f, 40.f, 1.f)
			[
				SNew(SMwhNumberBox).Width(140.f).Min(0.f).Max(1.f).Decimals(2).Tip(Name)
				.Value_Lambda([Get, bU]() { return bU ? Get().X : Get().Y; })
				.OnBegin_Lambda(Begin)
				.OnChanged_Lambda([Get, Set, bU](float V) { const FVector2f UV = Get(); Set(bU ? FVector2f(V, UV.Y) : FVector2f(UV.X, V)); })
			];
	};
	auto MakePicture = [Image, Get, Set, Begin, Number, PictureSize, ULabel, VLabel]() -> TSharedRef<SWidget>
	{
		return SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Left)
			[
				SNew(SMwh2DPicker).Size(PictureSize * 1.5)
				.Image_Lambda([Image]() { return Image(); })
				.Marker_Lambda([]() { return MwhUiImages::Get(TEXT("SkinToneCrosshair")); })
				.Value_Lambda([Get]() { return Get(); })
				.OnBegin_Lambda(Begin)
				.OnChanged_Lambda([Set](FVector2f UV) { Set(UV); })
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 8.f, 0.f, 0.f)[Number(ULabel.IsEmpty() ? LOCTEXT("ULabel", "U") : ULabel, true)]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 5.f, 0.f, 0.f)[Number(VLabel.IsEmpty() ? LOCTEXT("VLabel", "V") : VLabel, false)];
	};
	TSharedRef<SMwhColorPopup> Row = SNew(SMwhColorPopup).Title(Label).MakeContent(MakePicture)
		[
			PropertyRow(Label,
				SNew(SBox).HeightOverride(20.f)
				[
					SNew(SMwhUVSwatch).Tip(FText::Format(LOCTEXT("UVColorTip", "{0}: click to pick it on its picture"), Label))
					.Image_Lambda([Image]() { return Image(); })
					.Value_Lambda([Get]() { return Get(); })
					.OnClicked_Lambda([Popup]() { if (const TSharedPtr<SMwhColorPopup> P = Popup->Pin()) { P->Toggle(); } })
				],
				[Get, Default]() { const FVector2f UV = Get(); return !FMath::IsNearlyEqual(UV.X, Default.X, 0.001f) || !FMath::IsNearlyEqual(UV.Y, Default.Y, 0.001f); },
				[Begin, Set, Default, OnReset]()
				{
					if (OnReset)
					{
						OnReset();
						return;
					}
					Begin();
					Set(Default);
				})
		];
	*Popup = Row;
	return Row;
}

TSharedRef<SWidget> SMwhCreatorPanel::Color(const FText& Label, FLookColor Field, const FString& Section) const
{
	FMwhFaceLook DefaultLook;
	return ColorRow(Label, [this, Field]() { FMwhFaceLook L = Look(); return Field(L); }, [Field](FMwhFaceLook& L, const FLinearColor& C) { Field(L) = C; },
		Field(DefaultLook), Section);
}

TSharedRef<SWidget> SMwhCreatorPanel::ColorRow(const FText& Label, TFunction<FLinearColor()> Current, TFunction<void(FMwhFaceLook&, const FLinearColor&)> Set,
	const FLinearColor& Default, const FString& Section) const
{
	const FString Step = EditStepName(Label, Section);
	// The Creator's colour row (CreatePropertyColorPickerWidget): the label, the colour block, the reset arrow while it is not the default. The block
	// opens the engine's colour picker in a window of its own: here a popup beside the row (SMwhColorPopup), one step of the history per opening
	return ColorPopup(Label, Current,
		[this, Set](FLinearColor C) { Change([&Set, C](FMwhFaceLook& L) { Set(L, C); }); },
		FSimpleDelegate::CreateLambda([this, Step]() { BeginEdit(Step); }),
		[this, &Label, &Section, &Step, &Current, &Set, &Default](TFunction<void()> Toggle)
		{
			return PropertyRow(Label,
				SNew(SBox).HeightOverride(20.f)
				[
					ColorBlock(Current, Toggle)
				],
				[Current, Default]() { return !Current().Equals(Default, 0.0005f); },
				[this, Set, Step, Default]() { Change([&Set, Default](FMwhFaceLook& L) { Set(L, Default); }, Step); }, RowTip(Label, Section));
		});
}

TSharedRef<SWidget> SMwhCreatorPanel::ColorBlock(TFunction<FLinearColor()> Current, TFunction<void()> OnClicked, float MinWidth) const
{
	return SNew(SMwhButton).Text(FText::GetEmpty()).MinWidth(MinWidth).Tip(LOCTEXT("ColorTip", "Click to change the color"))
		.Swatch_Lambda([Current]() { FLinearColor C = Current(); C.A = 1.f; return C; })
		.OnClicked_Lambda([OnClicked]() { OnClicked(); });
}

TSharedRef<SWidget> SMwhCreatorPanel::ColorPopup(const FText& Title, TFunction<FLinearColor()> Current, TFunction<void(FLinearColor)> Set, FSimpleDelegate OnBegin,
	TFunctionRef<TSharedRef<SWidget>(TFunction<void()> Toggle)> MakeRow) const
{
	// (everything one opening of the picker changes is one step of the history: the controller's history group, from its opening to its closing)
	TSharedRef<TWeakPtr<SMwhColorPopup>> Popup = MakeShared<TWeakPtr<SMwhColorPopup>>();
	TSharedRef<SMwhColorPopup> Row = SNew(SMwhColorPopup).Title(Title)
		.Color_Lambda([Current]() { return Current(); })
		.OnBegin(OnBegin)
		.OnChanged_Lambda([Set](FLinearColor C) { Set(C); })
		.OnOpened_Lambda([this]() { if (Controller.IsValid()) { Controller->BeginHistoryGroup(); } })
		.OnClosed_Lambda([this](bool bCancelled) { if (Controller.IsValid()) { Controller->EndHistoryGroup(bCancelled); } })
		[
			MakeRow([Popup]() { if (const TSharedPtr<SMwhColorPopup> P = Popup->Pin()) { P->Toggle(); } })
		];
	*Popup = Row;
	return Row;
}

TSharedRef<SWidget> SMwhCreatorPanel::TileChoice(const TArray<FString>& Images, const TArray<FText>& Labels, TFunction<int32(const FMwhFaceLook&)> Get,
	TFunction<void(FMwhFaceLook&, int32)> Set, const FString& EditLabel) const
{
	// The Creator's tile view (SMetaHumanCharacterEditorTileView): the picture alone in a 128 px cell with 4 px round it, the name only as its
	// tooltip, the engine's selection frame round the one that is picked. The row wraps as the panel's width allows: two to a row here
	TSharedRef<SWrapBox> Wrap = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(0.0, 0.0));
	for (int32 Index = 0; Index < Labels.Num(); ++Index)
	{
		const FString Path = Images.IsValidIndex(Index) ? Images[Index] : FString();
		Wrap->AddSlot()
			[
				SNew(SMwhImageTile).Size(120.f).Image(Path).Tip(Labels[Index])
				.Selected_Lambda([this, Get, Index]() { return Get(Look()) == Index; })
				.OnClicked_Lambda([this, Set, Index, EditLabel]() { Change([&Set, Index](FMwhFaceLook& L) { Set(L, Index); }, EditLabel); })
			];
	}
	return SNew(SBox).Padding(FMargin(0.f, 3.f))[Wrap];
}

#undef LOCTEXT_NAMESPACE
