// The Creator panel's Body Params tool (Parametric, Fixed (Compatibility)), and the body's rows and views the Blend tool shows too

#include "Brushes/SlateColorBrush.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "HAL/IConsoleManager.h"
#include "MwhBodyTypes.h"
#include "MwhRowTips.h"
#include "SMwhCreatorPanelPrivate.h"
#include "Styling/SlateTypes.h"
#include "Widgets/Input/SSlider.h"

#define LOCTEXT_NAMESPACE "MwhCreatorPanel"

namespace
{
	TAutoConsoleVariable<int32> CVarFixedBodyTool(TEXT("mwh.Body.FixedTypesTool"), 0,
		TEXT("Body Params: 1 shows the sub-tool Fixed (Compatibility), the 18 fixed body types to pick from. 0 (the default) hides it, as the Creator does unless ")
		TEXT("its project setting for the compatibility bodies is on; a legacy preset's fixed body comes on either way."));

	/** A plain slider of a few stops (the Fixed (Compatibility) Height, the engine's AnimBlueprint.AssetPlayerSlider): a thin bar and a round
	 *  thumb, plain boxes (no style images in the web build) */
	const FSliderStyle& StopSliderStyle()
	{
		static const FSlateColorBrush Bar(MwhUi::Dropdown);
		static const FSlateColorBrush BarHot(MwhUi::Hover);
		static const FSlateRoundedBoxBrush Thumb(MwhUi::Foreground, 6.f, FLinearColor::Transparent, 0.f, FVector2f(12.f, 12.f));
		static const FSlateRoundedBoxBrush ThumbHot(MwhUi::ForegroundHover, 6.f, FLinearColor::Transparent, 0.f, FVector2f(12.f, 12.f));
		static const FSliderStyle Style = FSliderStyle()
			.SetNormalBarImage(Bar).SetHoveredBarImage(BarHot).SetDisabledBarImage(Bar)
			.SetNormalThumbImage(Thumb).SetHoveredThumbImage(ThumbHot).SetDisabledThumbImage(Thumb)
			.SetBarThickness(2.f);
		return Style;
	}

	/** The pin of a body measurement and of a group of them (the Creator's "ParametricBody.CheckBox" style: a 20 px image, unpinned, pinned or, for a group
	 *  with some of its rows pinned, mixed; no frame, no hover change, as the style has none) */
	class SMwhPinToggle : public SMwhClickable
	{
	public:
		SLATE_BEGIN_ARGS(SMwhPinToggle) {}
			/** 0 unpinned, 1 pinned, 2 mixed */
			SLATE_ATTRIBUTE(int32, State)
			SLATE_ARGUMENT(FText, Tip)
			SLATE_EVENT(FSimpleDelegate, OnClicked)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnClicked = InArgs._OnClicked;
			Tip = InArgs._Tip;
			State = InArgs._State;
			ChildSlot
				[
					SNew(SBox).WidthOverride(20.f).HeightOverride(20.f)
					[
						SNew(SMwhImage).Size(FVector2D(20.0, 20.0))
						.Path_Lambda([this]()
							{
								const int32 S = State.Get(0);
								return S == 1 ? FString(TEXT("ParametricBody/pinned_20")) : S == 2 ? FString(TEXT("ParametricBody/mixed_pinned_20")) : FString(TEXT("ParametricBody/unpinned_20"));
							})
					]
				];
		}

	private:
		TAttribute<int32> State;
	};
}

TSharedRef<SWidget> SMwhCreatorPanel::BodyStatusLine() const
{
	return SNew(SBox).Padding(FMargin(2.f, 2.f, 2.f, 6.f))
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true)
			.ColorAndOpacity_Lambda([this]()
				{
					const AMwhLiveFace* Face = LiveFace();
					return FSlateColor(Face && Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Failed ? FLinearColor(1.f, 0.4f, 0.3f) : MwhUi::Accent);
				})
			.Text_Lambda([this]()
				{
					const AMwhLiveFace* Face = LiveFace();
					if (!Face)
					{
						return FText::GetEmpty();
					}
					switch (Face->GetBodyStatus())
					{
					case AMwhLiveFace::EBodyStatus::Loading:
						return FText::Format(LOCTEXT("BodyLoading", "Loading the body model and its data (the first time only)... {0} s"),
							FText::AsNumber(FMath::FloorToInt32(Face->GetBodyLoadingSeconds())));
					case AMwhLiveFace::EBodyStatus::Failed:
						// (the model's own reason is in the log: UE_RUN MWH_BODY_FAILED; the viewport's notice has the Retry)
						return LOCTEXT("BodyFailed", "The body could not be loaded: the download did not finish. Check your connection, then press Retry.");
					default:
						return FText::GetEmpty();
					}
				})
		];
}

int32 SMwhCreatorPanel::BodyConstraintIndex(FName Name) const
{
	if (const AMwhLiveFace* Face = LiveFace())
	{
		const TArray<FMwhBodyConstraint>& Constraints = Face->GetBodyConstraints();
		for (int32 I = 0; I < Constraints.Num(); ++I)
		{
			if (Constraints[I].Name == Name)
			{
				return I;
			}
		}
	}
	return INDEX_NONE;
}

FMwhBodyConstraint SMwhCreatorPanel::BodyConstraint(FName Name) const
{
	const AMwhLiveFace* Face = LiveFace();
	const int32 Index = BodyConstraintIndex(Name);
	return Face && Index != INDEX_NONE ? Face->GetBodyConstraints()[Index] : FMwhBodyConstraint();
}

int32 SMwhCreatorPanel::GroupPinState(const TArray<FName>& Names) const
{
	// (SMetaHumanCharacterEditorParametricConstraintsPanel::GetGroupPinCheckState)
	int32 Pinned = 0;
	for (const FName& Name : Names)
	{
		Pinned += BodyConstraint(Name).bActive ? 1 : 0;
	}
	return Pinned == 0 ? 0 : Pinned == Names.Num() ? 1 : 2;
}

void SMwhCreatorPanel::ToggleGroupPin(const TArray<FName>& Names) const
{
	// (OnGroupPinCheckStateChanged: a click on an unpinned or mixed group pins every row, on a fully pinned one releases them all)
	const AMwhLiveFace* Face = LiveFace();
	if (!Face)
	{
		return;
	}
	const bool bPin = GroupPinState(Names) != 1;
	TArray<int32> Indices;
	const TArray<FMwhBodyConstraint>& Constraints = Face->GetBodyConstraints();
	for (const FName& Name : Names)
	{
		for (int32 I = 0; I < Constraints.Num(); ++I)
		{
			if (Constraints[I].Name == Name)
			{
				Indices.Add(I);
			}
		}
	}
	Controller->PinBodyMeasurements(Indices, bPin);
}

TSharedRef<SWidget> SMwhCreatorPanel::Measurement(FName Name, bool bDiagnostic) const
{
	const FMwhRowTip* Text = MwhRowTips::FindMeasurement(Name);
	// (the label by the table, not by the name: see FindMeasurement; a name the table lacks shows as it is)
	const FText Label = Text ? FText::FromString(Text->Label) : FText::FromName(Name);
	const FText Tip = Text ? FText::FromString(Text->Tip) : FText::FromName(Name);
	auto Index = [this, Name]() { return BodyConstraintIndex(Name); };
	auto Get = [this, Name]() { return BodyConstraint(Name); };
	// (the Creator's row, SMetaHumanCharacterEditorParametricConstraintView: the label, the spin box, the pin; a diagnostic row is greyed, read only and has no pin)
	const TSharedRef<SWidget> Slider = SNew(SMwhSlider).Label(Label).Tip(Tip).Decimals(bDiagnostic ? 2 : 1)
				.ResetRoom(false)
				// (one share, pinned or not: the box has room for "target (actual)", and nothing moves under a drag)
				.LabelFraction(0.4f)
			.Min_Lambda([this, Get]() { float Min = 0.f, Max = 1.f; Controller.IsValid() ? Controller->BodyRange(Get(), Min, Max) : void(); return Min; })
			.Max_Lambda([this, Get]() { float Min = 0.f, Max = 1.f; Controller.IsValid() ? Controller->BodyRange(Get(), Min, Max) : void(); return Max; })
			.Value_Lambda([Get, bDiagnostic]() { const FMwhBodyConstraint C = Get(); return C.bActive && !bDiagnostic ? C.Target : C.Measured; })
			.ValueText_Lambda([Get, bDiagnostic]()
				{
					const FMwhBodyConstraint C = Get();
					// (a pinned row always gives both: ParametricConstraintView's GetDisplayText)
					return C.bActive && !bDiagnostic
						? FString::Printf(TEXT("%.2f (%.2f actual)"), C.Target, C.Measured) : FString::Printf(TEXT("%.2f"), C.Measured);
				})
			.Highlight_Lambda([Get, bDiagnostic]() { return Get().bActive && !bDiagnostic; })
			.OnBegin_Lambda([this, bDiagnostic]() { if (Controller.IsValid() && !bDiagnostic) { Controller->BeginBodyMeasurement(); } })
			.OnChanged_Lambda([this, Index, bDiagnostic](float V) { if (Controller.IsValid() && !bDiagnostic) { Controller->ChangeBodyMeasurement(Index(), V); } })
			.OnCommitted_Lambda([this, bDiagnostic]() { if (Controller.IsValid() && !bDiagnostic) { Controller->EndBodyMeasurement(); } });
	if (bDiagnostic)
	{
		return SNew(SMwhTip).Tip(Tip).Usable(false)[SNew(SBox).Padding(FMargin(0.f, 2.f, 23.f, 2.f))[Slider]];
	}
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1.f).Padding(FMargin(0.f, 2.f))
		[
			Slider
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(FMargin(3.f, 2.f, 0.f, 2.f))
		[
			SNew(SMwhPinToggle)
			.State_Lambda([Get]() { return Get().bActive ? 1 : 0; })
			.Tip(LOCTEXT("PinTip", "Pin this measurement: the body is solved around the pinned ones. Dragging the slider pins it."))
			.OnClicked_Lambda([this, Index, Get]() { if (Controller.IsValid()) { Controller->PinBodyMeasurement(Index(), !Get().bActive); } })
		];
}

bool SMwhCreatorPanel::IsFixedBody() const
{
	const AMwhLiveFace* Face = LiveFace();
	return Face && Face->GetBodyType() != MwhBodyTypes::Blendable;
}

TSharedRef<SWidget> SMwhCreatorPanel::FixedBodyView(const FText& Warning, const FMargin& WarningPadding) const
{
	// the Creator's warning, then its Fixed Body Type section with Perform Parametric Fit (nothing to model or blend before the fit)
	TSharedRef<SVerticalBox> View = SNew(SVerticalBox).Visibility_Lambda([this]() { return IsFixedBody() ? EVisibility::Visible : EVisibility::Collapsed; });
	View->AddSlot().AutoHeight().Padding(WarningPadding)[WarningBox(Warning)];
	View->AddSlot().AutoHeight()[Title(LOCTEXT("FixedBodyType", "Fixed Body Type"))];
	View->AddSlot().AutoHeight().Padding(4.f)
		[
			SNew(SMwhButton).Text(LOCTEXT("PerformParametricFit", "Perform Parametric Fit")).FontSize(10.f)
			.OnClicked_Lambda([this]() { if (AMwhLiveFace* F = LiveFace()) { Controller->BeginEdit(TEXT("Parametric Fit"), true); F->ParametricFitBody(); } })
		];
	return View;
}

TSharedRef<SWidget> SMwhCreatorPanel::BodyDeltaSlider(const FText& Label, const FString& EditLabel) const
{
	return SNew(SMwhSlider).Label(Label).Tip(RowTip(INVTEXT("Body Delta"), TEXT("Body"))).Min(0.f).Max(1.f).Decimals(2).DefaultValue(TOptional<float>(1.f))
		.OnBegin_Lambda([this, EditLabel]() { BeginEdit(EditLabel, true); if (AMwhLiveFace* F = LiveFace()) { F->BeginBodyDelta(); } })
		.Value_Lambda([this]() { const AMwhLiveFace* F = LiveFace(); return F ? F->GetBodyGlobalDelta() : 1.f; })
		.OnChanged_Lambda([this](float V) { if (AMwhLiveFace* F = LiveFace()) { F->UpdateBodyDelta(V); } })
		.OnCommitted_Lambda([this]() { if (AMwhLiveFace* F = LiveFace()) { F->EndBodyDelta(); } });
}

void SMwhCreatorPanel::ResetBody() const
{
	if (AMwhLiveFace* F = LiveFace())
	{
		Controller->BeginEdit(TEXT("Reset Body"), true);
		F->ResetBody();
	}
}

int32 SMwhCreatorPanel::FixedHeight()
{
	const AMwhLiveFace* Face = LiveFace();
	const int32 Type = Face ? Face->GetBodyType() : MwhBodyTypes::Blendable;
	if (Type != FixedHeightType)
	{
		FixedHeightType = Type;
		if (Type != MwhBodyTypes::Blendable)
		{
			const FString Name = MwhBodyTypes::FixedName(Type);
			FixedBodyHeight = Name.Contains(TEXT("_srt_")) ? 0 : Name.Contains(TEXT("_tal_")) ? 2 : 1;
		}
	}
	return FixedBodyHeight;
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildBody()
{
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	Box->AddSlot().AutoHeight()[BodyStatusLine()];
	// The Creator's Body Params tool (SMetaHumanCharacterEditorBodyModelToolView): its sub-tool Parametric, and Fixed (Compatibility) where it is
	// shown (mwh.Body.FixedTypesTool), with the commands' tooltips; the Parametric views follow the body shown (fixed or parametric)
	TArray<TPair<FText, FText>> SubTools = { { LOCTEXT("Parametric", "Parametric"), LOCTEXT("ParametricTip", "Parametric Body Tool") } };
	if (CVarFixedBodyTool.GetValueOnGameThread() != 0)
	{
		SubTools.Add({ LOCTEXT("FixedCompatibility", "Fixed (Compatibility)"), LOCTEXT("FixedCompatibilityTip", "Fixed Compatibility Body Tool") });
	}
	else
	{
		BodyModelTab = 0;
	}
	SetSubTools(LOCTEXT("BodyTitle", "Body Params"), SubToolStrip(SubTools,
		[this]() { return BodyModelTab; },
		[this](int32 Index)
		{
			if (Index == BodyModelTab)
			{
				return;
			}
			if (Index == 1)
			{
				// (the Height slider starts at the height of the fixed body shown, FixedHeight, or average)
				FixedBodyHeight = 1;
				FixedHeightType = MwhBodyTypes::Blendable;
			}
			BodyModelTab = Index;
			Refresh();
		}));
	if (BodyModelTab == 0)
	{
		// The Parametric sub-tool on a fixed body: the Creator's warning and its Fixed Body Type section (nothing to model before the fit:
		// GetParametricSubToolFixedWarningVisibility)
		Box->AddSlot().AutoHeight()
			[
				FixedBodyView(LOCTEXT("FixedBodyWarning", "This Asset uses a Fixed Body type, Fixed Body types can't be modified or used for modelling without fitting them first to the Parametric Model. This is an approximation and can result in some visual differences."),
					FMargin(2.f, 4.f))
			];

		// The Parametric sub-tool on the parametric body: the measurements and the Body Parameters
		TSharedRef<SVerticalBox> Parametric = SNew(SVerticalBox).Visibility_Lambda([this]() { return IsFixedBody() ? EVisibility::Collapsed : EVisibility::Visible; });
		struct FGroup { FText Label; TArray<const TCHAR*> Names; };
		const TArray<FGroup> Groups = {
			{ LOCTEXT("Global", "Global"), { TEXT("Masculine/Feminine"), TEXT("Muscularity"), TEXT("Fat"), TEXT("Height") } },
			{ LOCTEXT("UpperTorso", "Upper Torso"), { TEXT("Across Shoulder"), TEXT("Shoulder to Apex"), TEXT("Front Interscye Length"), TEXT("Chest"),
				TEXT("Bust Span"), TEXT("Underbust"), TEXT("Neck to Waist") } },
			{ LOCTEXT("LowerTorso", "Lower Torso"), { TEXT("Waist"), TEXT("High Hip"), TEXT("Hip") } },
			{ LOCTEXT("Neck", "Neck"), { TEXT("Neck"), TEXT("Neck Base"), TEXT("Neck Length") } },
			{ LOCTEXT("Arms", "Arms"), { TEXT("Upper Arm Length"), TEXT("Lower Arm Length"), TEXT("Forearm"), TEXT("Bicep"), TEXT("Elbow"), TEXT("Wrist"),
				TEXT("Hand Circumference") } },
			{ LOCTEXT("Legs", "Legs"), { TEXT("Inseam"), TEXT("Thigh"), TEXT("Knee"), TEXT("Calf") } },
		};
		for (const FGroup& G : Groups)
		{
			// (each group's panel carries a pin in its header, the Creator's group pin: all of its rows, mixed while some are)
			TArray<FName> GroupNames;
			for (const TCHAR* Name : G.Names)
			{
				GroupNames.Add(FName(Name));
			}
			Parametric->AddSlot().AutoHeight()
				[
					FoldHeader(G.Label, false,
						SNew(SMwhPinToggle)
						.State_Lambda([this, GroupNames]() { return GroupPinState(GroupNames); })
						.Tip(LOCTEXT("GroupPinTip", "Pin or release every measurement of this group"))
						.OnClicked_Lambda([this, GroupNames]() { ToggleGroupPin(GroupNames); }))
				];
			for (const FName& Name : GroupNames)
			{
				Parametric->AddSlot().AutoHeight()[Measurement(Name)];
			}
		}
		// the measurements that are only read (greyed, no pin)
		Parametric->AddSlot().AutoHeight()[Title(LOCTEXT("Diagnostics", "Diagnostics"))];
		for (const TCHAR* Name : { TEXT("Shoulder Height"), TEXT("Rise") })
		{
			Parametric->AddSlot().AutoHeight()[Measurement(FName(Name), true)];
		}

		// the body's parameters, as the Creator's Body Parameters panel has them
		Parametric->AddSlot().AutoHeight()[Title(LOCTEXT("BodyParameters", "Body Parameters"))];
		// (the Creator's order: Show Measurements, Scale Ranges by Height, Unlock Body Ranges, the multiplier, Body Delta, Reset Body)
		Parametric->AddSlot().AutoHeight()
			[
				ControllerCheck(LOCTEXT("ShowMeasurements", "Show Measurements"), [](AMwhSculptPlayerController& C) -> bool& { return C.bShowMeasurements; },
					FText::GetEmpty(), true)
			];
		Parametric->AddSlot().AutoHeight()
			[
				Check(LOCTEXT("ScaleRangesByHeight", "Scale Ranges by Height"),
					[this]() { const AMwhLiveFace* F = LiveFace(); return F && F->bScaleBodyRangesWithHeight; },
					[this]() { if (AMwhLiveFace* F = LiveFace()) { F->bScaleBodyRangesWithHeight = !F->bScaleBodyRangesWithHeight; F->RefreshBody(); } },
					FText::GetEmpty(),
					[this]() { const AMwhLiveFace* F = LiveFace(); return F && !F->bScaleBodyRangesWithHeight; })
			];
		Parametric->AddSlot().AutoHeight()
			[
				ControllerCheck(LOCTEXT("UnlockBodyRanges", "Unlock Body Ranges"), [](AMwhSculptPlayerController& C) -> bool& { return C.bBodyRangesUnlocked; },
					FText::GetEmpty(), false)
			];
		Parametric->AddSlot().AutoHeight()
			[
				SNew(SMwhTip).Tip(RowTip(INVTEXT("Parameters Range Multiplier"))).Usable_Lambda([this]() { return Controller.IsValid() && Controller->bBodyRangesUnlocked; })
				[
					SNew(SMwhSlider).Label(LOCTEXT("ParametersRangeMultiplier", "Parameters Range Multiplier")).Min(1.f).Max(5.f).Decimals(2).LabelFraction(0.55f)
					.DefaultValue(TOptional<float>(2.5f))
					.Value_Lambda([this]() { return Controller.IsValid() ? Controller->BodyRangeMultiplier : 2.5f; })
					.OnChanged_Lambda([this](float V) { if (Controller.IsValid()) { Controller->BodyRangeMultiplier = V; } })
				]
			];
		Parametric->AddSlot().AutoHeight().Padding(FMargin(0.f, 2.f))[BodyDeltaSlider(LOCTEXT("BodyParamsDelta", "Body Delta"), TEXT("Body Delta"))];
		Parametric->AddSlot().AutoHeight().Padding(2.f)
			[
				SNew(SMwhButton).Text(LOCTEXT("ResetBody", "Reset Body")).FontSize(10.f)
				.OnClicked_Lambda([this]() { ResetBody(); })
			];
		Box->AddSlot().AutoHeight()[Parametric];
	}
	else
	{
		// The Fixed (Compatibility) sub-tool (SMetaHumanCharacterEditorFixedCompatibilityPanel): a Height slider of three stops, and the six bodies of that
		// height in the Creator's order (feminine, masculine; under, normal, over weight) as its 128 px pictures, the type's name as a tile's tooltip.
		// Each body is fetched the first time it is picked
		Box->AddSlot().AutoHeight().Padding(4.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4.f)
				[
					SNew(STextBlock).Text(LOCTEXT("FixedHeight", "Height")).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink))
				]
				+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center).Padding(4.f)
				[
					SNew(SSlider).Style(&StopSliderStyle()).MinValue(0.f).MaxValue(2.f).StepSize(1.f).MouseUsesStep(true)
					.Value_Lambda([this]() { return float(FixedHeight()); })
					.OnValueChanged_Lambda([this](float V) { FixedBodyHeight = FMath::Clamp(FMath::RoundToInt32(V), 0, 2); })
				]
			];
		auto TypeOf = [](const FString& Name)
		{
			for (int32 Index = 0; Index < MwhBodyTypes::NumFixed; ++Index)
			{
				if (Name == MwhBodyTypes::FixedName(Index))
				{
					return Index;
				}
			}
			return MwhBodyTypes::Blendable;
		};
		TSharedRef<SWrapBox> Tiles = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(2.0, 2.0));
		for (int32 Tile = 0; Tile < 6; ++Tile)
		{
			const FString Gender = Tile % 2 == 0 ? TEXT("f") : TEXT("m");
			const FString Weight = Tile / 2 == 0 ? TEXT("unw") : Tile / 2 == 1 ? TEXT("nrw") : TEXT("ovw");
			auto Name = [this, Gender, Weight]()
			{
				const int32 Height = FMath::Clamp(FixedHeight(), 0, 2);
				return FString::Printf(TEXT("%s_%s_%s"), *Gender, Height == 0 ? TEXT("srt") : Height == 1 ? TEXT("med") : TEXT("tal"), *Weight);
			};
			Tiles->AddSlot()
				[
					SNew(SMwhImageTile).Size(128.f)
					.Image_Lambda([Name]() { return TEXT("FixedBody/") + Name(); })
					.Tip_Lambda([Name]() { return FText::FromString(FName::NameToDisplayString(Name(), false)); })
					.Selected_Lambda([this, Name, TypeOf]() { const AMwhLiveFace* F = LiveFace(); return F && F->GetBodyType() == TypeOf(Name()); })
					.OnClicked_Lambda([this, Name, TypeOf]()
						{
							const int32 Type = TypeOf(Name());
							if (Controller.IsValid() && Type != MwhBodyTypes::Blendable)
							{
								Controller->PickFixedBody(Type);
							}
						})
				];
		}
		Box->AddSlot().AutoHeight().Padding(4.f)[Tiles];
	}
	return Box;
}

#undef LOCTEXT_NAMESPACE
