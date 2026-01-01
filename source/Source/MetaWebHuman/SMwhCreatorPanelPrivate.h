#pragma once

// What the Creator panel's files share (SMwhCreatorPanel.cpp and SMwhCreatorPanel_*.cpp, and no other file): the widgets more than one group of
// tools shows and the helpers more than one of them calls. MwhCreatorWidgets.h has the widgets the whole screen shares.

#include "CoreMinimal.h"
#include "MwhCreatorWidgets.h"
#include "MwhLiveFace.h"
#include "MwhSculptPlayerController.h"
#include "SMwhCreatorPanel.h"
#include "UObject/Class.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

struct FEditableTextBoxStyle;

/** A button of the Creator's tool palette and sub-tool switches (the editor's "SlimPaletteToolBar": uniform blocks 33 high in two columns, the
 *  20 px icon with 8 px each side, the name beside it, the dropdown grey, the primary colour while it is the active one) */
class SMwhPaletteButton : public SMwhClickable
{
public:
	SLATE_BEGIN_ARGS(SMwhPaletteButton) : _Unavailable(false), _FontSize(9.5f) {}
		SLATE_ARGUMENT(FText, Label)
		SLATE_ARGUMENT(FString, Icon)
		SLATE_ARGUMENT(FText, Tip)
		SLATE_ATTRIBUTE(bool, Selected)
		/** A tool this port does not have: shown greyed, its tooltip says why, a click does nothing */
		SLATE_ARGUMENT(bool, Unavailable)
		SLATE_ARGUMENT(float, FontSize)
		SLATE_EVENT(FSimpleDelegate, OnClicked)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		OnClicked = InArgs._Unavailable ? FSimpleDelegate() : InArgs._OnClicked;
		Tip = InArgs._Tip;
		const TAttribute<bool> Selected = InArgs._Selected;
		const bool bUnavailable = InArgs._Unavailable;
		// (the Creator's panel is wider than this column: "Texture & Material Overrides" takes two lines)
		const bool bTwoLines = InArgs._Label.ToString().Len() > 22;
		ChildSlot
			[
				SNew(SBox).HeightOverride(33.f)
				[
					SNew(SBorder).BorderImage(MwhUi::RoundedOutline(FLinearColor::White, FLinearColor(0.f, 0.f, 0.f, 0.8f), 4.f, 0.5f)).Padding(0.f)
					.BorderBackgroundColor_Lambda([this, Selected, bUnavailable]()
						{
							const bool bOn = Selected.Get(false);
							return FSlateColor(bUnavailable ? MwhUi::Dropdown : bOn ? (IsHovered() ? MwhUi::PrimaryHover : MwhUi::Primary) : IsHovered() ? MwhUi::Hover : MwhUi::Dropdown);
						})
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8.f, 4.f)
						[
							SNew(SMwhImage).Path(InArgs._Icon).Size(FVector2D(20.0, 20.0)).Tint(bUnavailable ? FLinearColor(1.f, 1.f, 1.f, 0.35f) : FLinearColor::White)
						]
						+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center).Padding(0.f, 0.f, 4.f, 0.f)
						[
							SNew(STextBlock).Text(InArgs._Label).Font(MwhUi::Font(bTwoLines ? 8.5f : InArgs._FontSize)).AutoWrapText(bTwoLines).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
							.ColorAndOpacity_Lambda([this, Selected, bUnavailable]()
								{
									return bUnavailable ? FSlateColor(MwhUi::InkDim) : FSlateColor(Selected.Get(false) || IsHovered() ? MwhUi::ForegroundHover : MwhUi::Foreground);
								})
						]
					]
				]
			];
	}
};

namespace MwhCreatorPanel
{
	/** The panel's text boxes: plain colour boxes and the runtime font (SMwhCreatorPanel.cpp) */
	const FEditableTextBoxStyle& TextBoxStyle();

	/** The names of an enum's values in words ("SlightCurl": "Slight Curl"), one per value: a tile choice's labels */
	inline TArray<FText> EnumLabels(const UEnum* Enum)
	{
		TArray<FText> Out;
		for (int32 Index = 0; Index < Enum->NumEnums() - 1; ++Index)
		{
			Out.Add(FText::FromString(FName::NameToDisplayString(Enum->GetNameStringByIndex(Index), false)));
		}
		return Out;
	}

	/** Starts reading the Eyes tool's presets (a few KB, on a worker) when the panel is made, so the tool has its tiles' names when it opens
	 *  (SMwhCreatorPanel_Materials.cpp) */
	void PreloadEyePresets();
}
