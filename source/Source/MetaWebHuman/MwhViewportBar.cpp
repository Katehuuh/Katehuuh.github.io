#include "MwhViewportBar.h"

#include "Brushes/SlateColorBrush.h"
#include "Brushes/SlateNoResource.h"
#include "Engine/Texture2D.h"
#include "Framework/Application/SlateApplication.h"
#include "MwhAnimBar.h"
#include "MwhColorPicker.h"
#include "MwhCreatorWidgets.h"
#include "MwhLiveFace.h"
#include "MwhSculptPlayerController.h"
#include "MwhStage.h"
#include "MwhUiImages.h"
#include "Rendering/DrawElements.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "MwhViewportBar"

namespace
{
	/** The Far View Plane box's highest number (cm), which stands for no far plane, as the Creator's */
	constexpr float FarPlaneTop = 100000.f;

	/** One of the toolbar's buttons: an icon, the current choice's name, a light frame that goes blue while its menu is open */
	class SMwhBarButton : public SMwhClickable
	{
	public:
		SLATE_BEGIN_ARGS(SMwhBarButton) : _IconOnly(false) {}
			SLATE_ATTRIBUTE(FText, Label)
			/** A picture under Content/MwhUi (an attribute: View Modes shows the mode's own icon) */
			SLATE_ATTRIBUTE(FString, Icon)
			SLATE_ARGUMENT(FText, Tip)
			SLATE_ATTRIBUTE(bool, Active)
			/** The icon alone, no label (the Creator's Debug menu and its overlay toggle) */
			SLATE_ARGUMENT(bool, IconOnly)
			SLATE_EVENT(FSimpleDelegate, OnClicked)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnClicked = InArgs._OnClicked;
			Active = InArgs._Active;
			Tip = InArgs._Tip;
			TSharedRef<SHorizontalBox> Content = SNew(SHorizontalBox);
			const TAttribute<FString> Icon = InArgs._Icon;
			const FString FirstIcon = Icon.Get(FString());
			const bool bIconOnly = InArgs._IconOnly && !FirstIcon.IsEmpty();
			if (!FirstIcon.IsEmpty())
			{
				Content->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, bIconOnly ? 0.f : 6.f, 0.f)
					[
						SNew(SMwhImage).Path(Icon).Size(FVector2D(FirstIcon.Contains(TEXT("Clay")) || FirstIcon.Contains(TEXT("Hair")) ? 20.0 : 16.0, 16.0))
					];
			}
			if (!bIconOnly)
			{
				Content->AddSlot().AutoWidth().VAlign(VAlign_Center)
					[
						SNew(STextBlock).Text(InArgs._Label).Font(MwhUi::Font(10.f))
						.ColorAndOpacity_Lambda([this]() { return FSlateColor(IsHovered() || Active.Get(false) ? MwhUi::ForegroundHover : MwhUi::Foreground); })
					];
			}
			ChildSlot
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(1.f)
					.BorderBackgroundColor_Lambda([this]() { return FSlateColor(Active.Get(false) ? MwhUi::Primary : MwhUi::Srgb(0x35, 0x35, 0x35)); })
					[
						// (an icon-only button is a square of the row's height: 16 px icon, 5 px round it, the frame)
						SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(bIconOnly ? FMargin(5.f, 5.f) : FMargin(9.f, 4.f))
						.BorderBackgroundColor_Lambda([this]()
							{
								return FSlateColor(bPressed ? MwhUi::PrimaryPress : Active.Get(false) ? MwhUi::Primary : IsHovered() ? MwhUi::Hover : MwhUi::Srgb(0x1A, 0x1A, 0x1A, 0xE0));
							})
						[
							Content
						]
					]
				];
		}

	private:
		TAttribute<bool> Active;
	};

	/** A menu row: the tick or dot of what is chosen, the label, a hover light */
	class SMwhMenuRow : public SMwhClickable
	{
	public:
		SLATE_BEGIN_ARGS(SMwhMenuRow) : _Dim(false), _bCheck(false) {}
			SLATE_ARGUMENT(FText, Label)
			SLATE_ARGUMENT(FText, Tip)
			SLATE_ATTRIBUTE(bool, Selected)
			SLATE_ATTRIBUTE(bool, Enabled)
			/** Written in grey, and still taken (a step of the history that is undone) */
			SLATE_ARGUMENT(bool, Dim)
			SLATE_ARGUMENT(bool, bCheck)
			SLATE_EVENT(FSimpleDelegate, OnClicked)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnClicked = InArgs._OnClicked;
			Selected = InArgs._Selected;
			Enabled = InArgs._Enabled.IsSet() ? InArgs._Enabled : TAttribute<bool>(true);
			Tip = InArgs._Tip;
			const bool bDim = InArgs._Dim;
			const bool bCheck = InArgs._bCheck;
			ChildSlot
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(6.f, 4.f))
					.BorderBackgroundColor_Lambda([this]() { return FSlateColor(IsHovered() && Enabled.Get(true) ? MwhUi::Hover : FLinearColor::Transparent); })
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 8.f, 0.f)
						[
							SNew(SBox).WidthOverride(14.f).HeightOverride(14.f)
							[
								SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(bCheck ? 3.f : 4.f)
								.BorderBackgroundColor_Lambda([bCheck]() { return FSlateColor(bCheck ? MwhUi::Input : FLinearColor::Transparent); })
								[
									SNew(SBorder).BorderImage(MwhUi::Rounded())
									.BorderBackgroundColor_Lambda([this]() { return FSlateColor(Selected.Get(false) ? MwhUi::Primary : FLinearColor::Transparent); })
								]
							]
						]
						+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
						[
							SNew(STextBlock).Text(InArgs._Label).Font(MwhUi::Font(10.f))
							.ColorAndOpacity_Lambda([this, bDim]() { return FSlateColor(!Enabled.Get(true) ? MwhUi::InkDim : IsHovered() ? MwhUi::ForegroundHover : bDim ? MwhUi::InkDim : MwhUi::Ink); })
						]
					]
				];
		}

	protected:
		/** (a greyed row takes the press, and its release does nothing) */
		virtual void Click() override
		{
			if (Enabled.Get(true))
			{
				OnClicked.ExecuteIfBound();
			}
		}

	private:
		TAttribute<bool> Selected;
		TAttribute<bool> Enabled;
	};

	/** The history's steps as the engine's Undo History window lists them: the oldest first, the one the character is at marked, the undone ones grey. A
	 *  click goes to the character as it was after that step, however many steps away; the list stays open */
	class SMwhHistoryList : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SMwhHistoryList) {}
			SLATE_ARGUMENT(TWeakObjectPtr<AMwhSculptPlayerController>, Controller)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			Controller = InArgs._Controller;
			static const FSlateColorBrush Thumb(FLinearColor(1.f, 1.f, 1.f, 0.18f));
			static const FSlateColorBrush ThumbHot(FLinearColor(1.f, 1.f, 1.f, 0.35f));
			static const FSlateNoResource None;
			static const FScrollBarStyle ListBar = FScrollBarStyle()
				.SetVerticalBackgroundImage(None).SetHorizontalBackgroundImage(None)
				.SetVerticalTopSlotImage(None).SetVerticalBottomSlotImage(None)
				.SetHorizontalTopSlotImage(None).SetHorizontalBottomSlotImage(None)
				.SetNormalThumbImage(Thumb).SetHoveredThumbImage(ThumbHot).SetDraggedThumbImage(ThumbHot)
				.SetThickness(6.f);
			static const FScrollBoxStyle ListBox = FScrollBoxStyle()
				.SetTopShadowBrush(None).SetBottomShadowBrush(None).SetLeftShadowBrush(None).SetRightShadowBrush(None);
			ChildSlot
				[
					SNew(SBox).WidthOverride(260.f).MaxDesiredHeight(380.f)
					[
						SAssignNew(Scroll, SScrollBox).Style(&ListBox).ScrollBarStyle(&ListBar)
						+ SScrollBox::Slot()
						[
							SAssignNew(Rows, SVerticalBox)
						]
					]
				];
		}

		virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override
		{
			SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
			// (the rows made a frame ago have their sizes now)
			if (const TSharedPtr<SWidget> At = ScrollTo.Pin())
			{
				Scroll->ScrollDescendantIntoView(At, /*InAnimateScroll*/ false);
				ScrollTo.Reset();
			}
			if (const AMwhSculptPlayerController* C = Controller.Get())
			{
				const uint32 Stamp = C->GetHistoryStamp();
				if (!Listed.IsSet() || Listed.GetValue() != Stamp)
				{
					Listed = Stamp;
					MakeRows(*C);
					// (rows made here come after this frame's layout pass: without a size of their own the list would be drawn empty for a frame at each click)
					Rows->SlatePrepass(AllottedGeometry.GetAccumulatedLayoutTransform().GetScale());
				}
			}
		}

	private:
		void MakeRows(const AMwhSculptPlayerController& C)
		{
			const TArray<FString> Labels = C.GetHistoryLabels();
			const int32 Done = C.NumUndo();
			Rows->ClearChildren();
			for (int32 Index = 0; Index <= Labels.Num(); ++Index)
			{
				// (row n is the character after its first n steps)
				const FText Label = Index == 0 ? LOCTEXT("HistoryStart", "Before these changes")
					: Labels[Index - 1].IsEmpty() ? LOCTEXT("HistoryEdit", "Edit") : FText::FromString(Labels[Index - 1]);
				const FText RowTip = Index == Done ? LOCTEXT("HistoryHereTip", "The character is here")
					: Index == 0 ? LOCTEXT("HistoryStartTip", "Undo every change in this list")
					: Index < Done ? LOCTEXT("HistoryBackTip", "Go back to the character as it was after this change")
					: LOCTEXT("HistoryForwardTip", "Go forward again to the character as it was after this change");
				const TSharedRef<SMwhMenuRow> RowWidget = SNew(SMwhMenuRow).Label(Label).Tip(RowTip).Selected(Index == Done).Dim(Index > Done)
					.OnClicked_Lambda([Weak = Controller, Index]()
						{
							if (AMwhSculptPlayerController* Player = Weak.Get())
							{
								Player->GoToHistory(Index);
							}
						});
				Rows->AddSlot().AutoHeight()[RowWidget];
				if (Index == Done)
				{
					ScrollTo = RowWidget;
				}
			}
		}

		TWeakObjectPtr<AMwhSculptPlayerController> Controller;
		TSharedPtr<SScrollBox> Scroll;
		TSharedPtr<SVerticalBox> Rows;
		/** The row to scroll into view, and the list the rows were made from (GetHistoryStamp) */
		TWeakPtr<SWidget> ScrollTo;
		TOptional<uint32> Listed;
	};

	float ViewportPanelReserve()
	{
		return MwhUi::PanelWidth();
	}
	constexpr float BarTop = 8.f;
	constexpr float BarHeight = 28.f;
	constexpr float HistoryLeft = 14.f;
}

void SMwhViewportBar::Construct(const FArguments& InArgs)
{
	Controller = InArgs._Controller;
	TWeakObjectPtr<AMwhSculptPlayerController> Weak = Controller;
	auto Self = [Weak]() { return Weak.Get(); };
	// (it covers the whole viewport and takes no click itself: only its buttons, its menus and an open menu's catcher do)
	SetVisibility(EVisibility::SelfHitTestInvisible);

	SAssignNew(Row, SHorizontalBox);
	// (the buttons' names are made once: a label is asked for each frame)
	using EPreviewMaterial = AMwhSculptPlayerController::EPreviewMaterial;
	const FText MaterialNames[] = { LOCTEXT("Clay", "Clay"), LOCTEXT("Topology", "Topology"), LOCTEXT("Skin", "Skin") };
	TArray<FText> EnvironmentNames;
	for (const FString& Name : UMwhStageSubsystem::EnvironmentNames())
	{
		EnvironmentNames.Add(FText::FromString(FName::NameToDisplayString(Name, false)));
	}
	// (in EMwhFraming's order: the Creator's five, its selected point and the number keys' own)
	const FText CameraNames[] = { LOCTEXT("CamFace", "Face"), LOCTEXT("CamTorso", "Torso"), LOCTEXT("CamBody", "Body"), LOCTEXT("CamFar", "Far"), LOCTEXT("CamClose", "Close-up"),
		LOCTEXT("CamChest", "Chest"), LOCTEXT("CamFeet", "Feet"), LOCTEXT("CamHands", "Hands"), LOCTEXT("CamPoint", "Selected Point") };
	const FText QualityNames[] = { LOCTEXT("QHigh", "High"), LOCTEXT("QMedium", "Medium"), LOCTEXT("QEpic", "Epic") };
	const FText ViewModeNames[] = { LOCTEXT("VmUnlit", "Unlit"), LOCTEXT("VmDetail", "Detail Lighting"), LOCTEXT("VmLightOnly", "Lighting Only"), LOCTEXT("VmRefl", "Reflections"),
		LOCTEXT("VmLit", "Lit") };
	const FString UnlitIcon = TEXT("Viewport/ViewportUnlit");
	const FString LitIcon = TEXT("Viewport/ViewportLit");
	struct FSpec { EMenu Menu; FText Tip; TAttribute<FText> Label; TAttribute<FString> Icon; bool bIconOnly = false; };
	const TArray<FSpec> Specs = {
		{ EMenu::Material, LOCTEXT("MaterialTip", "Select preview material, show or hide the hair and the clothes"),
			TAttribute<FText>::CreateLambda([Self, Names = TArray<FText>(MaterialNames, 3)]() { AMwhSculptPlayerController* C = Self(); const EPreviewMaterial M = C ? C->GetPreviewMaterial() : EPreviewMaterial::Skin;
				return M == EPreviewMaterial::Clay ? Names[0] : M == EPreviewMaterial::Topology ? Names[1] : Names[2]; }),
			FString(TEXT("Viewport/ViewportClayMaterial")) },
		{ EMenu::Environment, LOCTEXT("EnvironmentTip", "Select environment"),
			TAttribute<FText>::CreateLambda([Self, EnvironmentNames, Fallback = LOCTEXT("Environment", "Environment")]() { AMwhSculptPlayerController* C = Self(); const int32 E = C ? C->GetEnvironment() : 0;
				return EnvironmentNames.IsValidIndex(E) ? EnvironmentNames[E] : Fallback; }),
			FString(TEXT("Viewport/ViewportEnvironment")) },
		{ EMenu::Camera, LOCTEXT("CameraTip", "Select camera framing"),
			TAttribute<FText>::CreateLambda([Self, Names = TArray<FText>(CameraNames, UE_ARRAY_COUNT(CameraNames))]() { AMwhSculptPlayerController* C = Self(); const int32 F = C ? int32(C->GetFraming()) : 0;
				return Names.IsValidIndex(F) ? Names[F] : Names[0]; }),
			FString(TEXT("Viewport/ViewportCamera")) },
		{ EMenu::Lod, LOCTEXT("LodTip", "Select LOD"), LOCTEXT("Lod0", "LOD0"), FString(TEXT("Viewport/ViewportLOD")) },
		{ EMenu::Quality, LOCTEXT("QualityTip", "Select rendering quality"),
			TAttribute<FText>::CreateLambda([Self, Names = TArray<FText>(QualityNames, 3)]() { AMwhSculptPlayerController* C = Self(); const int32 Q = C ? C->GetQualityProfile() : 0;
				return Q == 1 ? Names[0] : Q == 2 ? Names[1] : Names[2]; }),
			FString(TEXT("Viewport/ViewportQuality")) },
		// (5.9's View Modes entry: the current mode's name with that mode's icon, the engine's lit or unlit cube, and its tooltip)
		{ EMenu::ViewModes, LOCTEXT("ViewModesTip", "View mode settings for the current viewport."),
			TAttribute<FText>::CreateLambda([Self, Names = TArray<FText>(ViewModeNames, 5)]() { AMwhSculptPlayerController* C = Self(); const int32 V = C ? C->GetViewMode() : 0;
				return V == 1 ? Names[0] : V == 2 ? Names[1] : V == 3 ? Names[2] : V == 4 ? Names[3] : Names[4]; }),
			TAttribute<FString>::CreateLambda([Self, UnlitIcon, LitIcon]() { AMwhSculptPlayerController* C = Self(); return C && C->GetViewMode() == 1 ? UnlitIcon : LitIcon; }) },
		// (5.9's Debug entry has no label: the engine's visibility icon alone)
		{ EMenu::Debug, LOCTEXT("DebugTip", "Rendering debug options for SkeletalMeshes"), FText::GetEmpty(), FString(TEXT("Viewport/ViewportDebug")), true },
	};
	for (const FSpec& Spec : Specs)
	{
		Row->AddSlot().AutoWidth().Padding(3.f, 0.f)[MakeButton(Spec.Menu, Spec.Tip, Spec.Label, Spec.Icon, Spec.bIconOnly)];
	}
	// (the overlay toggle: the Creator's keyboard icon alone, blue while the viewport overlay is on)
	Row->AddSlot().AutoWidth().Padding(3.f, 0.f)
		[
			SNew(SMwhBarButton).Label(FText::GetEmpty()).Icon(FString(TEXT("Viewport/ViewportKeyboard"))).IconOnly(true).Tip(LOCTEXT("OverlayTip", "Toggle viewport overlay"))
			.Active_Lambda([Self]() { AMwhSculptPlayerController* C = Self(); return C && C->IsOverlayShown(); })
			.OnClicked_Lambda([Self, this]() { if (AMwhSculptPlayerController* C = Self()) { C->SetOverlayShown(!C->IsOverlayShown()); } CloseMenu(); })
		];

	TSharedRef<SOverlay> Layers = SNew(SOverlay).Visibility(EVisibility::SelfHitTestInvisible);
	// (a click anywhere else closes the open menu)
	SAssignNew(Catcher, SBorder).BorderImage(MwhUi::Solid()).BorderBackgroundColor(FLinearColor::Transparent)
		.Visibility_Lambda([this]() { return Open != EMenu::None ? EVisibility::Visible : EVisibility::Collapsed; })
		.OnMouseButtonDown_Lambda([this](const FGeometry&, const FPointerEvent&) { CloseMenu(); return FReply::Handled(); });
	Layers->AddSlot()[Catcher.ToSharedRef()];
	// the history's arrows and its list, top left
	const TSharedRef<SMwhButton> HistoryButton = SNew(SMwhButton).FontSize(10.f).Text(LOCTEXT("History", "History"))
		.Selected_Lambda([this]() { return Open == EMenu::History; })
		.Enabled_Lambda([Self]() { AMwhSculptPlayerController* C = Self(); return C && (C->CanUndo() || C->CanRedo()); })
		.Tip(LOCTEXT("HistoryTip", "Undo History: every change so far, by name. Click one to go back or forward to it in one step"))
		.OnClicked_Lambda([this]() { ShowBackgroundPicker(false); Open = Open == EMenu::History ? EMenu::None : EMenu::History; });
	Buttons.Add(uint8(EMenu::History), HistoryButton);
	Layers->AddSlot().HAlign(HAlign_Left).VAlign(VAlign_Top).Padding(FMargin(HistoryLeft, BarTop, 0.f, 0.f))
		[
			SAssignNew(HistoryRow, SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 4.f, 0.f)
			[
				SNew(SMwhButton).FontSize(10.f)
				.Text_Lambda([Self, Cache = MakeShared<MwhUi::TCachedText<int32>>()]()
					{
						AMwhSculptPlayerController* C = Self();
						const int32 N = C ? C->NumUndo() : 0;
						return Cache->Get(N, [N]() { return FText::Format(LOCTEXT("UndoFmt", "Undo{0}"), N ? FText::Format(LOCTEXT("Count", " ({0})"), N) : FText::GetEmpty()); });
					})
				.Enabled_Lambda([Self]() { AMwhSculptPlayerController* C = Self(); return C && C->CanUndo(); })
				.TipNow_Lambda([Self]()
					{
						AMwhSculptPlayerController* C = Self();
						const FString Step = C ? C->GetUndoLabel() : FString();
						return Step.IsEmpty() ? LOCTEXT("UndoTip", "Undo the last change (Ctrl+Z)") : FText::Format(LOCTEXT("UndoNamedTip", "Undo {0} (Ctrl+Z)"), FText::FromString(Step));
					})
				.OnClicked_Lambda([Self]() { if (AMwhSculptPlayerController* C = Self()) { C->Undo(); } })
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SMwhButton).FontSize(10.f)
				.Text_Lambda([Self, Cache = MakeShared<MwhUi::TCachedText<int32>>()]()
					{
						AMwhSculptPlayerController* C = Self();
						const int32 N = C ? C->NumRedo() : 0;
						return Cache->Get(N, [N]() { return FText::Format(LOCTEXT("RedoFmt", "Redo{0}"), N ? FText::Format(LOCTEXT("Count2", " ({0})"), N) : FText::GetEmpty()); });
					})
				.Enabled_Lambda([Self]() { AMwhSculptPlayerController* C = Self(); return C && C->CanRedo(); })
				.TipNow_Lambda([Self]()
					{
						AMwhSculptPlayerController* C = Self();
						const FString Step = C ? C->GetRedoLabel() : FString();
						return Step.IsEmpty() ? LOCTEXT("RedoTip", "Redo the change undone (Ctrl+Y)") : FText::Format(LOCTEXT("RedoNamedTip", "Redo {0} (Ctrl+Y)"), FText::FromString(Step));
					})
				.OnClicked_Lambda([Self]() { if (AMwhSculptPlayerController* C = Self()) { C->Redo(); } })
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 0.f, 0.f)
			[
				HistoryButton
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 0.f, 0.f)
			[
				SNew(SMwhButton).FontSize(10.f).Text(LOCTEXT("Compare", "Compare"))
				.Selected_Lambda([Self]() { AMwhSculptPlayerController* C = Self(); return C && C->IsComparing(); })
				.Enabled_Lambda([Self]() { AMwhSculptPlayerController* C = Self(); return C && C->IsViewReady() && !C->IsHolding(); })
				.Tip(LOCTEXT("CompareTip", "Compare two characters: the first press keeps this one as A. Change it or open another one, and each press switches between the two"))
				.OnClicked_Lambda([Self]() { if (AMwhSculptPlayerController* C = Self()) { C->Compare(); } })
			]
			+ SHorizontalBox::Slot().AutoWidth().Padding(1.f, 0.f, 0.f, 0.f)
			[
				SNew(SBox).Visibility_Lambda([Self]() { AMwhSculptPlayerController* C = Self(); return C && C->IsComparing() ? EVisibility::Visible : EVisibility::Collapsed; })
				[
					SNew(SMwhButton).FontSize(10.f).Text(LOCTEXT("CompareStop", "x"))
					.Tip(LOCTEXT("CompareStopTip", "Stop comparing and go on with the character on screen"))
					.OnClicked_Lambda([Self]() { if (AMwhSculptPlayerController* C = Self()) { C->StopComparing(); } })
				]
			]
		];
	// the animation bar at the foot of the picture beside the panel
	Layers->AddSlot().HAlign(HAlign_Fill).VAlign(VAlign_Bottom)
		.Padding(TAttribute<FMargin>::CreateLambda([]() { return FMargin(14.f, 0.f, ViewportPanelReserve() + 14.f, 50.f); }))
		[
			SAssignNew(Anim, SMwhAnimBar).Controller(Controller)
		];
	// the row, right of the picture's middle, left of the panel
	Layers->AddSlot().HAlign(HAlign_Right).VAlign(VAlign_Top)
		.Padding(TAttribute<FMargin>::CreateLambda([]() { return FMargin(0.f, BarTop, ViewportPanelReserve() + 10.f, 0.f); }))
		[
			Row.ToSharedRef()
		];
	// the menus, each under its button
	for (int32 Index = 1; Index <= 7; ++Index)
	{
		const EMenu Menu = EMenu(Index);
		TSharedRef<SWidget> Popup = MakePopup(Menu);
		Popups.Add(Popup);
		Layers->AddSlot().HAlign(HAlign_Right).VAlign(VAlign_Top)
			.Padding(TAttribute<FMargin>::CreateLambda([this, Index]() -> FMargin
				{
					// right edge of the menu = right edge of its button
					float Gap = 0.f;
					if (const TSharedPtr<SWidget> Button = Buttons.FindRef(uint8(Index)).Pin())
					{
						const FGeometry& R = Row->GetCachedGeometry();
						const FGeometry& B = Button->GetCachedGeometry();
						const float Scale = R.GetAbsoluteSize().X > 0.f ? R.GetLocalSize().X / R.GetAbsoluteSize().X : 1.f;
						Gap = FMath::Max(0.f, (R.GetAbsolutePosition().X + R.GetAbsoluteSize().X - (B.GetAbsolutePosition().X + B.GetAbsoluteSize().X)) * Scale);
					}
					return FMargin(0.f, BarTop + BarHeight + 4.f, ViewportPanelReserve() + 10.f + Gap, 0.f);
				}))
			[
				Popup
			];
	}
	{
		// (the history's list: its left edge is its button's)
		const TSharedRef<SWidget> List = MakePopup(EMenu::History);
		Popups.Add(List);
		Layers->AddSlot().HAlign(HAlign_Left).VAlign(VAlign_Top)
			.Padding(TAttribute<FMargin>::CreateLambda([this]() -> FMargin
				{
					float Offset = 0.f;
					if (const TSharedPtr<SWidget> Button = Buttons.FindRef(uint8(EMenu::History)).Pin())
					{
						const FGeometry& R = HistoryRow->GetCachedGeometry();
						const float Scale = R.GetAbsoluteSize().X > 0.f ? R.GetLocalSize().X / R.GetAbsoluteSize().X : 1.f;
						Offset = FMath::Max(0.f, (Button->GetCachedGeometry().GetAbsolutePosition().X - R.GetAbsolutePosition().X) * Scale);
					}
					return FMargin(HistoryLeft + Offset, BarTop + BarHeight + 4.f, 0.f, 0.f);
				}))
			[
				List
			];
	}
	ChildSlot[Layers];
}

TSharedRef<SWidget> SMwhViewportBar::MakeButton(EMenu Menu, const FText& Tip, const TAttribute<FText>& Label, const TAttribute<FString>& Icon, bool bIconOnly)
{
	TSharedRef<SWidget> Button = SNew(SMwhBarButton).Label(Label).Icon(Icon)
		.IconOnly(bIconOnly).Tip(Tip)
		.Active_Lambda([this, Menu]() { return Open == Menu; })
		.OnClicked_Lambda([this, Menu]() { ShowBackgroundPicker(false); Open = Open == Menu ? EMenu::None : Menu; });
	Buttons.Add(uint8(Menu), Button);
	return Button;
}

TSharedRef<SWidget> SMwhViewportBar::MakePopup(EMenu Menu)
{
	return SNew(SBox).Visibility_Lambda([this, Menu]() { return Open == Menu ? EVisibility::Visible : EVisibility::Collapsed; })
		[
			SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(1.f).BorderBackgroundColor(FSlateColor(MwhUi::DropdownOutline))
			[
				SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(6.f, 6.f)).BorderBackgroundColor(FSlateColor(MwhUi::Header))
				[
					PopupFor(Menu)
				]
			]
		];
}

bool SMwhViewportBar::IsPointerOver() const
{
	if (Open != EMenu::None)
	{
		return true;   // (the catcher is under the pointer anywhere)
	}
	if ((Row.IsValid() && Row->IsHovered()) || (Anim.IsValid() && Anim->IsHovered()))
	{
		return true;
	}
	for (const TWeakPtr<SWidget>& Popup : Popups)
	{
		if (const TSharedPtr<SWidget> P = Popup.Pin())
		{
			if (P->GetVisibility().IsVisible() && P->IsHovered())
			{
				return true;
			}
		}
	}
	return false;
}

FBox2D SMwhViewportBar::GetRowRect() const
{
	if (!Row.IsValid())
	{
		return FBox2D(ForceInit);
	}
	const FGeometry& G = Row->GetCachedGeometry();
	const FVector2D Size = G.GetAbsoluteSize();
	if (Size.X <= 1.0)
	{
		return FBox2D(ForceInit);
	}
	return FBox2D(G.GetAbsolutePosition(), G.GetAbsolutePosition() + Size);
}

void SMwhViewportBar::CloseMenu()
{
	ShowBackgroundPicker(false);
	Open = EMenu::None;
}

void SMwhViewportBar::ShowBackgroundPicker(bool bShow)
{
	if (bShow == bBackgroundPicker)
	{
		return;
	}
	bBackgroundPicker = bShow;
	const TSharedPtr<SMwhColorPicker> Picker = BackgroundPicker.Pin();
	const AMwhSculptPlayerController* C = Controller.Get();
	if (!Picker.IsValid() || !C)
	{
		return;
	}
	if (bShow)
	{
		Picker->SetOld(C->GetBackgroundColor());
	}
	else if (!Picker->WasDiscarded())
	{
		Picker->Keep();
	}
}

void SMwhViewportBar::OpenMenu(int32 Index)
{
	ShowBackgroundPicker(false);
	Open = Index >= 1 && Index <= int32(EMenu::History) ? EMenu(Index) : EMenu::None;
}

TSharedRef<SWidget> SMwhViewportBar::MenuRow(const FText& Label, TFunction<bool()> Selected, TFunction<void()> Action, bool bCheck, TFunction<bool()> Enabled,
	const FText& Tip)
{
	TSharedRef<SMwhMenuRow> RowWidget = SNew(SMwhMenuRow).Label(Label).Tip(Tip).bCheck(bCheck)
		.Selected_Lambda([Selected]() { return Selected ? Selected() : false; })
		.Enabled_Lambda([Enabled]() { return Enabled ? Enabled() : true; })
		.OnClicked_Lambda([this, Action, bCheck]() { if (Action) { Action(); } if (!bCheck) { CloseMenu(); } });
	return RowWidget;
}

TSharedRef<SWidget> SMwhViewportBar::MenuHeader(const FText& Label)
{
	return SNew(SBox).Padding(FMargin(6.f, 6.f, 6.f, 3.f))
		[
			SNew(STextBlock).Text(Label).Font(MwhUi::Font(9.f, true)).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
		];
}

TSharedRef<SWidget> SMwhViewportBar::NumberRow(const FText& Label, TFunction<float()> Get, TFunction<void(float)> Set, float Min, float Max, int32 Decimals,
	const FText& Tip, float SliderExponent, const FText& MaxText)
{
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center).Padding(8.f, 2.f, 8.f, 2.f)
		[
			SNew(STextBlock).Text(Label).Font(MwhUi::Font(10.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink))
		]
		+ SHorizontalBox::Slot().AutoWidth().Padding(0.f, 2.f, 4.f, 2.f)
		[
			SNew(SMwhNumberBox).Width(100.f).Min(Min).Max(Max).Decimals(Decimals).SliderExponent(SliderExponent).MaxText(MaxText).Tip(Tip)
			.Value_Lambda([Get]() { return Get(); })
			.OnChanged_Lambda([Set](float V) { Set(V); })
		];
}

TSharedRef<SWidget> SMwhViewportBar::PopupFor(EMenu Menu)
{
	TWeakObjectPtr<AMwhSculptPlayerController> Weak = Controller;
	auto Self = [Weak]() { return Weak.Get(); };
	auto Face = [Weak]() -> AMwhLiveFace* { const AMwhSculptPlayerController* C = Weak.Get(); return C ? C->GetFace() : nullptr; };
	using EPM = AMwhSculptPlayerController::EPreviewMaterial;
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	auto Add = [&Box](TSharedRef<SWidget> W) { Box->AddSlot().AutoHeight()[W]; };
	switch (Menu)
	{
	case EMenu::History:
		Add(MenuHeader(LOCTEXT("UndoHistoryHeader", "Undo History")));
		Add(SNew(SMwhHistoryList).Controller(Controller));
		break;
	case EMenu::Material:
		Add(SNew(SBox).WidthOverride(190.f)[MenuHeader(LOCTEXT("PreviewMaterialHeader", "Preview Material"))]);
		Add(MenuRow(LOCTEXT("MatTopology", "Topology"), [Self]() { return Self() && Self()->GetPreviewMaterial() == EPM::Topology; }, [Self]() { if (Self()) { Self()->SetPreviewMaterial(EPM::Topology); } }));
		Add(MenuRow(LOCTEXT("MatSkin", "Skin"), [Self]() { return Self() && Self()->GetPreviewMaterial() == EPM::Skin; }, [Self]() { if (Self()) { Self()->SetPreviewMaterial(EPM::Skin); } }));
		Add(MenuRow(LOCTEXT("MatClay", "Clay"), [Self]() { return Self() && Self()->GetPreviewMaterial() == EPM::Clay; }, [Self]() { if (Self()) { Self()->SetPreviewMaterial(EPM::Clay); } }));
		// (the Creator's Preview Settings tab, Grooms > Preview and Outfit Clothing > Preview: beside every tool, so the scalp is seen while sculpting and the
		// skin while the body is edited; the Wardrobe's two buttons are the same switches. A view setting: no step of the history, as there)
		Add(MwhUi::Separator(MwhUi::DropdownOutline));
		Add(MenuHeader(LOCTEXT("ShowHeader", "Show")));
		Add(MenuRow(LOCTEXT("ShowHair", "Hair"), [Face]() { return Face() && !Face()->AreGroomsHidden(); }, [Face]() { if (AMwhLiveFace* F = Face()) { F->SetGroomsHidden(!F->AreGroomsHidden()); } }, true,
			nullptr, LOCTEXT("ShowHairTip", "Show or hide the hair, eyebrows, eyelashes and beard, in every tool: they stay on the character")));
		Add(MenuRow(LOCTEXT("ShowClothes", "Clothes"), [Face]() { return Face() && !Face()->IsOutfitHidden(); }, [Face]() { if (AMwhLiveFace* F = Face()) { F->SetOutfitHidden(!F->IsOutfitHidden()); } }, true,
			nullptr, LOCTEXT("ShowClothesTip", "Show or hide the clothes, in every tool: they stay on the character")));
		break;
	case EMenu::Environment:
		Add(EnvironmentMenu());
		break;
	case EMenu::Camera:
		Add(CameraMenu());
		break;
	case EMenu::Lod:
	{
		Add(SNew(SBox).WidthOverride(200.f)[MenuHeader(LOCTEXT("LodHeader", "Level of Detail"))]);
		// (the Creator's menu, greyed as the Creator's is while the character is unrigged: LOD0 only. The browser build draws LOD0 rigged too, so the
		// other levels and Auto stay greyed, and their tip says why)
		for (int32 Lod = 0; Lod < 8; ++Lod)
		{
			Add(MenuRow(FText::Format(LOCTEXT("LodFmt", "LOD{0}"), Lod), [Lod]() { return Lod == 0; }, []() {}, false, [Lod]() { return Lod == 0; },
				Lod == 0 ? FText::GetEmpty() : LOCTEXT("LodLockedTip", "Not available in the browser: it always draws LOD0 (the Creator offers the other levels once the character is rigged)")));
		}
		Add(MenuRow(LOCTEXT("LodAuto", "Auto"), []() { return false; }, []() {}, false, []() { return false; },
			LOCTEXT("LodLockedTip2", "Not available in the browser: it always draws LOD0 (the Creator offers the other levels once the character is rigged)")));
		Add(MwhUi::Separator(MwhUi::DropdownOutline));
		// (the Creator's is on whether the character is rigged or not, as this one; the same switch is at the end of Hair & Clothing > Details)
		Add(MenuRow(LOCTEXT("HairCards", "Always Use Hair Cards"), [Face]() { return Face() && Face()->GetWardrobe().bAlwaysUseHairCards; },
			[Face]() { if (AMwhLiveFace* F = Face()) { F->SetAlwaysUseHairCards(!F->GetWardrobe().bAlwaysUseHairCards); } }, true, nullptr,
			LOCTEXT("HairCardsTip", "Toggle always use hair cards on groom components: the hair as cards instead of strands, and the card eyelashes")));
		break;
	}
	case EMenu::Quality:
		Add(SNew(SBox).WidthOverride(230.f)[MenuHeader(LOCTEXT("QualityHeader", "Rendering Quality Selection"))]);
		Add(MenuRow(LOCTEXT("QualityEpic", "Epic"), [Self]() { return Self() && Self()->GetQualityProfile() == 0; }, [Self]() { if (Self()) { Self()->SetQualityProfile(0); } }, false, nullptr,
			LOCTEXT("QualityEpicTip", "Everything on, at full resolution")));
		Add(MenuRow(LOCTEXT("QualityHigh", "High"), [Self]() { return Self() && Self()->GetQualityProfile() == 1; }, [Self]() { if (Self()) { Self()->SetQualityProfile(1); } }, false, nullptr,
			LOCTEXT("QualityHighTip", "70 % of the resolution, no global illumination: faster on a large screen")));
		Add(MenuRow(LOCTEXT("QualityMedium", "Medium"), [Self]() { return Self() && Self()->GetQualityProfile() == 2; }, [Self]() { if (Self()) { Self()->SetQualityProfile(2); } }, false, nullptr,
			LOCTEXT("QualityMediumTip", "Half the resolution, no shadows and no light scattered in the skin: the fastest")));
		Add(MwhUi::Separator(MwhUi::DropdownOutline));
		// (the skin's texture detail: the 2k set shows first, the 4k set swaps in once it has arrived; a weaker GPU keeps 2K)
		Add(SNew(SBox).WidthOverride(230.f)[MenuHeader(LOCTEXT("SkinDetailHeader", "Skin Textures"))]);
		Add(MenuRow(LOCTEXT("SkinDetailAuto", "Auto (4K when this computer can)"), [Self]() { return Self() && Self()->GetSkinDetail() == 0; },
			[Self]() { if (Self()) { Self()->SetSkinDetail(0); } }, false, nullptr,
			LOCTEXT("SkinDetailAutoTip", "The 4K skin on the desktop renderer while the browser's memory has the room; otherwise 2K")));
		Add(MenuRow(LOCTEXT("SkinDetail2k", "2K"), [Self]() { return Self() && Self()->GetSkinDetail() == 1; }, [Self]() { if (Self()) { Self()->SetSkinDetail(1); } }, false, nullptr,
			LOCTEXT("SkinDetail2kTip", "The 2K skin only: the smaller download, for a weaker graphics card")));
		Add(MenuRow(LOCTEXT("SkinDetail4k", "4K"), [Self]() { return Self() && Self()->GetSkinDetail() == 2; }, [Self]() { if (Self()) { Self()->SetSkinDetail(2); } }, false, nullptr,
			LOCTEXT("SkinDetail4kTip", "The 4K skin whenever it is in this build (about 49 MB for each face texture)")));
		Add(MwhUi::Separator(MwhUi::DropdownOutline));
		Add(MenuRow(LOCTEXT("SmoothHair", "Smooth hair shadows"), [Self]() { return Self() && Self()->IsSmoothHairShadows(); },
			[Self]() { if (Self()) { Self()->SetSmoothHairShadows(!Self()->IsSmoothHairShadows()); } }, true, nullptr,
			LOCTEXT("SmoothHairTip", "Softer hair shadows on the skin and the shirt; less like the Creator's at rest")));
		break;
	case EMenu::ViewModes:
	{
		Add(SNew(SBox).WidthOverride(190.f)[MenuHeader(LOCTEXT("ViewModesHeader", "View Modes"))]);
		// (the entries of 5.9's menu in its order: the engine's list, then the Creator's own submenus. Mode is the controller's view mode, -1 for an entry the
		// browser build does not have: Lit and Unlit are shading flags the Shipping renderer keeps, Detail Lighting and Lighting Only two values of the view
		// (MwhSetNeutralMaterials), the debug views are stripped from it; shown, greyed, as the Creator greys what it cannot do)
		struct FViewModeEntry { FText Label; int32 Mode; };
		const FViewModeEntry Entries[] = {
			{ LOCTEXT("VmLit2", "Lit"), 0 }, { LOCTEXT("VmUnlit2", "Unlit"), 1 }, { LOCTEXT("VmWire2", "Wireframe"), -1 },
			{ LOCTEXT("VmDetail2", "Detail Lighting"), 2 }, { LOCTEXT("VmLightOnly2", "Lighting Only"), 3 }, { LOCTEXT("VmRefl2", "Reflections"), 4 },
			{ LOCTEXT("VmBuffer2", "Buffer Visualization"), -1 }, { LOCTEXT("VmNanite2", "Nanite Visualization"), -1 }, { LOCTEXT("VmLumen2", "Lumen"), -1 },
			{ LOCTEXT("VmSubstrate2", "Substrate"), -1 }, { LOCTEXT("VmVsm2", "Virtual Shadow Map"), -1 } };
		for (const FViewModeEntry& Entry : Entries)
		{
			const int32 Mode = Entry.Mode;
			const bool bHas = Mode >= 0 && Mode <= 3;
			Add(MenuRow(Entry.Label, [Self, Mode]() { return Mode >= 0 && Self() && Self()->GetViewMode() == Mode; }, [Self, Mode]() { if (Self() && Mode >= 0) { Self()->SetViewMode(Mode); } },
				false, [bHas]() { return bHas; }, Mode == 2 ? LOCTEXT("VmDetailTip", "Everything in one grey with a faint gloss, to judge the light and the fine shape (Alt+5; again: back to Lit)")
				: Mode == 3 ? LOCTEXT("VmLightOnlyTip", "Everything in one grey without gloss, to judge the light alone (Alt+6; again: back to Lit)")
				: bHas ? FText::GetEmpty() : LOCTEXT("ViewModeNotTip", "Not available in the browser: this view mode is not in the browser build")));
		}
		break;
	}
	case EMenu::Debug:
	{
		// 5.9's two sections, Face and Body, each with Bones, Normals, Tangents and Binormals; the bones draw, the other three are greyed
		auto Section = [this, &Add, Self](const FText& Header, bool bBody)
		{
			Add(SNew(SBox).WidthOverride(200.f)[MenuHeader(Header)]);
			Add(MenuRow(LOCTEXT("DebugBones", "Bones"), [Self, bBody]() { return Self() && (bBody ? Self()->bDebugBodyBones : Self()->bDebugFaceBones); },
				[Self, bBody]() { if (Self()) { bool& bFlag = bBody ? Self()->bDebugBodyBones : Self()->bDebugFaceBones; bFlag = !bFlag; } }, true, nullptr,
				bBody ? LOCTEXT("DebugBodyBonesTip", "Draw the skeleton of the body") : LOCTEXT("DebugFaceBonesTip", "Draw the skeleton of the face")));
			// (the Creator's slider under a ticked Bones)
			Add(SNew(SBox).Padding(FMargin(22.f, 0.f, 4.f, 2.f))
				.Visibility_Lambda([Self, bBody]() { return Self() && (bBody ? Self()->bDebugBodyBones : Self()->bDebugFaceBones) ? EVisibility::Visible : EVisibility::Collapsed; })
				[
					SNew(SMwhSlider).Label(LOCTEXT("DebugBoneSize", "Bone Size")).Min(0.f).Max(1.f).Decimals(2).ResetRoom(false).Separator(false)
					.Tip(LOCTEXT("DebugBoneSizeTip", "How large the joints are drawn: their radius in cm. At 0 the bones are thin lines"))
					.Value_Lambda([Self, bBody]() { return !Self() ? 1.f : bBody ? Self()->DebugBodyBoneSize : Self()->DebugFaceBoneSize; })
					.OnChanged_Lambda([Self, bBody](float V) { if (Self()) { (bBody ? Self()->DebugBodyBoneSize : Self()->DebugFaceBoneSize) = FMath::Clamp(V, 0.f, 1.f); } })
				]);
			Add(MenuRow(LOCTEXT("DebugNormals", "Normals"), []() { return false; }, []() {}, true, []() { return false; }, LOCTEXT("DebugNotTip", "Not part of this port")));
			Add(MenuRow(LOCTEXT("DebugTangents", "Tangents"), []() { return false; }, []() {}, true, []() { return false; }, LOCTEXT("DebugNotTip2", "Not part of this port")));
			Add(MenuRow(LOCTEXT("DebugBinormals", "Binormals"), []() { return false; }, []() {}, true, []() { return false; }, LOCTEXT("DebugNotTip3", "Not part of this port")));
		};
		Section(LOCTEXT("DebugFace", "Face"), false);
		Add(MwhUi::Separator(MwhUi::DropdownOutline));
		Section(LOCTEXT("DebugBody", "Body"), true);
		// the engine's viewport commands Show FPS and Show Stats (their tooltips and keys): FPS on from the start, Stats off until asked for
		Add(MwhUi::Separator(MwhUi::DropdownOutline));
		Add(SNew(SBox).WidthOverride(200.f)[MenuHeader(LOCTEXT("DebugPerformance", "Performance and Stats"))]);
		Add(MenuRow(LOCTEXT("ShowFps", "Show FPS"), [Self]() { return Self() && Self()->IsFpsShown(); }, [Self]() { if (Self()) { Self()->SetFpsShown(!Self()->IsFpsShown()); } }, true, nullptr,
			LOCTEXT("ShowFpsTip", "Toggles showing frames per second in this viewport (Ctrl+Shift+H)")));
		Add(MenuRow(LOCTEXT("ShowStats", "Show Stats"), [Self]() { return Self() && Self()->IsStatsShown(); }, [Self]() { if (Self()) { Self()->SetStatsShown(!Self()->IsStatsShown()); } }, true, nullptr,
			LOCTEXT("ShowStatsTip", "Toggles showing the frame's game thread, render thread and GPU times in this viewport (Shift+L)")));
		break;
	}
	default:
		break;
	}
	return Box;
}

TSharedRef<SWidget> SMwhViewportBar::EnvironmentMenu()
{
	TWeakObjectPtr<AMwhSculptPlayerController> Weak = Controller;
	auto Self = [Weak]() { return Weak.Get(); };
	const TSharedRef<SMwhColorPicker> Picker = SNew(SMwhColorPicker)
		.Color_Lambda([Self]() { return Self() ? Self()->GetBackgroundColor() : FLinearColor::Gray; })
		.OnChanged_Lambda([Self](FLinearColor C) { if (Self()) { Self()->SetBackgroundColor(C); } })
		.OnClosed_Lambda([this]() { ShowBackgroundPicker(false); });
	BackgroundPicker = Picker;
	// (the Creator's tile view: the pictures alone, two to a row of the 310 px menu, the name as the tooltip)
	TSharedRef<SWrapBox> Tiles = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(0.0, 0.0));
	const TArray<FString>& Names = UMwhStageSubsystem::EnvironmentNames();
	for (int32 Index = 0; Index < Names.Num(); ++Index)
	{
		const FString Path = FString::Printf(TEXT("Viewport/Studio/%s"), Names[Index] == TEXT("TextureBooth") ? TEXT("Studio") : *Names[Index]);
		Tiles->AddSlot()
			[
				SNew(SMwhImageTile).Size(120.f).Image(Path).Tip(FText::FromString(FName::NameToDisplayString(Names[Index], false)))
				.Selected_Lambda([Self, Index]() { return Self() && Self()->GetEnvironment() == Index; })
				.OnClicked_Lambda([Self, Index]() { if (Self()) { Self()->SetEnvironment(Index); } })
			];
	}
	return SNew(SBox).WidthOverride(310.f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()[MenuHeader(LOCTEXT("EnvHeader", "Environment"))]
			+ SVerticalBox::Slot().AutoHeight().Padding(4.f, 0.f)[Tiles]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 6.f, 0.f, 0.f)[MwhUi::Separator(MwhUi::DropdownOutline)]
			// the background colour: the swatch opens the colour editor, the arrow takes the Creator's gray back
			+ SVerticalBox::Slot().AutoHeight().Padding(8.f, 8.f, 8.f, 2.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
				[
					SNew(STextBlock).Text(LOCTEXT("BackgroundColor", "Background Color")).Font(MwhUi::Font(10.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink))
				]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SBox).WidthOverride(60.f).HeightOverride(22.f)
					[
						SNew(SMwhButton).Text(FText::GetEmpty()).Swatch_Lambda([Self]() { FLinearColor C = Self() ? Self()->GetBackgroundColor() : FLinearColor::Gray; C.A = 1.f; return C; })
						.Tip(LOCTEXT("BackgroundTip", "Change the background color"))
						.OnClicked_Lambda([this]() { ShowBackgroundPicker(!bBackgroundPicker); })
					]
				]
				// (the Creator's reset arrow, shown while the colour is not its gray)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(3.f, 0.f, 0.f, 0.f)
				[
					MwhUi::ResetButton([Self]() { return Self() && !Self()->GetBackgroundColor().Equals(FLinearColor::Gray, 0.002f); },
						FSimpleDelegate::CreateLambda([Self]() { if (Self()) { Self()->SetBackgroundColor(FLinearColor::Gray); } }))
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(8.f, 4.f)
			[
				SNew(SBox).Visibility_Lambda([this]() { return bBackgroundPicker ? EVisibility::Visible : EVisibility::Collapsed; })
				[
					Picker
				]
			]
			// the light rig's rotation, -270 to 270 degrees
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 4.f, 0.f, 4.f)
			[
				SNew(SBox).Padding(FMargin(4.f, 0.f))
				[
					SNew(SMwhSlider).Label(LOCTEXT("LightRotation", "Light Rig Rotation")).Min(-270.f).Max(270.f).Decimals(2).LabelFraction(0.5f).Separator(false)
					.Tip(LOCTEXT("LightRotationTip", "Rotates the light rig around the character. Hold L and drag in the picture to turn it by hand."))
					.DefaultValue(TOptional<float>(0.f))
					.Value_Lambda([Self]() { return Self() ? Self()->GetLightRotation() : 0.f; })
					.OnChanged_Lambda([Self](float V) { if (Self()) { Self()->SetLightRotation(V); } })
				]
			]
		];
}

TSharedRef<SWidget> SMwhViewportBar::CameraMenu()
{
	TWeakObjectPtr<AMwhSculptPlayerController> Weak = Controller;
	auto Self = [Weak]() { return Weak.Get(); };
	auto Frame = [Self](EMwhFraming F) { return [Self, F]() { if (Self()) { Self()->FrameCreator(F); } }; };
	auto IsFrame = [Self](EMwhFraming F) { return [Self, F]() { return Self() && Self()->GetFraming() == F; }; };
	auto Lens = [Self](float Mm)
	{
		return StaticCastSharedRef<SWidget>(
			SNew(SBox).Padding(FMargin(2.f, 0.f))
			[
				SNew(SMwhButton).Text(FText::Format(LOCTEXT("LensFmt", "{0}mm"), int32(Mm))).FontSize(10.f)
				.Tip(FText::Format(LOCTEXT("LensTip", "Set focal length to {0}mm"), int32(Mm)))
				.OnClicked_Lambda([Self, Mm]() { if (Self()) { Self()->SetFocalLengthMm(Mm); } })
			]);
	};
	return SNew(SBox).WidthOverride(260.f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()[MenuHeader(LOCTEXT("FramingHeader", "Framing"))]
			+ SVerticalBox::Slot().AutoHeight()[MenuRow(LOCTEXT("FrameFace", "Face"), IsFrame(EMwhFraming::Face), Frame(EMwhFraming::Face), false, nullptr, LOCTEXT("FrameFaceTip", "Focus camera on character face."))]
			+ SVerticalBox::Slot().AutoHeight()[MenuRow(LOCTEXT("FrameBody", "Body"), IsFrame(EMwhFraming::Body), Frame(EMwhFraming::Body), false, nullptr, LOCTEXT("FrameBodyTip", "Focus camera on character body."))]
			+ SVerticalBox::Slot().AutoHeight()[MenuRow(LOCTEXT("FrameFar", "Far"), IsFrame(EMwhFraming::Far), Frame(EMwhFraming::Far), false, nullptr, LOCTEXT("FrameFarTip", "Far out look at the character"))]
			+ SVerticalBox::Slot().AutoHeight()[MenuRow(LOCTEXT("FrameHands", "Hands"), IsFrame(EMwhFraming::Hands), Frame(EMwhFraming::Hands), false, nullptr, LOCTEXT("FrameHandsTip", "Focus camera on character hands."))]
			+ SVerticalBox::Slot().AutoHeight()[MenuRow(LOCTEXT("FrameFeet", "Feet"), IsFrame(EMwhFraming::Feet), Frame(EMwhFraming::Feet), false, nullptr, LOCTEXT("FrameFeetTip", "Focus camera on character feet."))]
			// (this port's own: the character seen from the front and from the back, where the viewport's buttons used to turn it)
			+ SVerticalBox::Slot().AutoHeight()[MenuRow(LOCTEXT("FrameFront", "Front view"), []() { return false; }, [Self]() { if (Self()) { Self()->TurnView(90.f); } }, false, nullptr,
				LOCTEXT("FrameFrontTip", "Turn the camera round to the front of the character"))]
			+ SVerticalBox::Slot().AutoHeight()[MenuRow(LOCTEXT("FrameBack", "Back view"), []() { return false; }, [Self]() { if (Self()) { Self()->TurnView(270.f); } }, false, nullptr,
				LOCTEXT("FrameBackTip", "Turn the camera round to the back of the character"))]
			+ SVerticalBox::Slot().AutoHeight()[MwhUi::Separator(MwhUi::DropdownOutline)]
			+ SVerticalBox::Slot().AutoHeight()[MenuHeader(LOCTEXT("LensHeader", "Lens Presets"))]
			+ SVerticalBox::Slot().AutoHeight().Padding(4.f, 0.f, 4.f, 4.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1.f)[Lens(35.f)]
				+ SHorizontalBox::Slot().FillWidth(1.f)[Lens(50.f)]
				+ SHorizontalBox::Slot().FillWidth(1.f)[Lens(100.f)]
			]
			+ SVerticalBox::Slot().AutoHeight()[MwhUi::Separator(MwhUi::DropdownOutline)]
			+ SVerticalBox::Slot().AutoHeight()[MenuHeader(LOCTEXT("ViewHeader", "View"))]
			+ SVerticalBox::Slot().AutoHeight()
			[
				NumberRow(LOCTEXT("FocalLength", "Focal Length (mm)"), [Self]() { return Self() ? Self()->GetFocalLengthMm() : 79.f; },
					[Self](float V) { if (Self()) { Self()->SetFocalLengthMm(V); } }, 1.f, 1000.f, 4, LOCTEXT("FocalLengthTip", "Focal length in mm. Changes the field of view."))
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				NumberRow(LOCTEXT("FieldOfView", "Field of View"), [Self]() { return Self() ? Self()->GetLensFov() : 18.f; },
					[Self](float V) { if (Self()) { Self()->SetLensFov(V); } }, 5.f, 170.f, 4, LOCTEXT("FovTip", "Sets the field of view of the viewport's camera."))
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				NumberRow(LOCTEXT("NearPlane", "Near View Plane"), [Self]() { return Self() ? Self()->GetNearPlane() : 1.f; },
					[Self](float V) { if (Self()) { Self()->SetNearPlane(V); } }, 0.001f, 100.f, 4, LOCTEXT("NearTip", "Sets the near clipping plane of the viewport's camera (cm)."))
			]
			// (the Creator's Far View Plane: "Infinity" at the top of its range, which is no plane at all)
			+ SVerticalBox::Slot().AutoHeight()
			[
				NumberRow(LOCTEXT("FarPlane", "Far View Plane"), [Self]() { return Self() && Self()->GetFarPlane() > 0.f ? Self()->GetFarPlane() : FarPlaneTop; },
					[Self](float V) { if (Self()) { Self()->SetFarPlane(V >= FarPlaneTop ? 0.f : V); } }, 0.01f, FarPlaneTop, 4,
					LOCTEXT("FarTip", "Leaves out everything that begins farther from the camera than this (cm). At the top of the range nothing is left out."), 3.f,
					LOCTEXT("Infinity", "Infinity"))
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(8.f, 4.f, 8.f, 2.f)
			[
				SNew(SMwhButton).Text(LOCTEXT("ResetCamera", "Reset Camera Defaults")).FontSize(10.f)
				.Tip(LOCTEXT("ResetCameraTip2", "Set the field of view and both view planes back to their defaults"))
				.OnClicked_Lambda([Self]() { if (Self()) { Self()->ResetLens(); } })
			]
			// (the Creator's Speed section: its one switch. The wheel zoom here is a share of the distance to the character, as that switch makes the editor's, so it is shown on and greyed)
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 4.f, 0.f, 0.f)[MwhUi::Separator(MwhUi::DropdownOutline)]
			+ SVerticalBox::Slot().AutoHeight()[MenuHeader(LOCTEXT("SpeedHeader", "Speed"))]
			+ SVerticalBox::Slot().AutoHeight()
			[
				MenuRow(LOCTEXT("DistanceSpeed", "Distance-based Camera Speed"), []() { return true; }, []() {}, true, []() { return false; },
					LOCTEXT("DistanceSpeedTip", "Not available in the browser as a switch: the wheel zoom always moves a share of the distance to the character"))
			]
		];
}

#undef LOCTEXT_NAMESPACE
