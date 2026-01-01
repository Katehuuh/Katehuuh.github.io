#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

/**
 * The Creator's colour picker as the engine's standard one lays out (SColorPicker, which the Creator's colour rows open: SMetaHumanCharacterEditor
 * ToolView::OnColorBlockMouseButtonDown): the hue and saturation wheel with its saturation and value sliders; the new colour over the old one;
 * sRGB Preview; the eyedropper and the colour themes button; R, G, B and A and H, S and V (the engine's linear values: R G B A 0 to 1, hue in
 * degrees, saturation and value of the linear colour); the hex entry, sRGB or linear; the recently used colours (the engine's Recents theme); OK and
 * Cancel. The engine's own widget needs the Slate style images and a window of its own, neither of which the web build has, so this one is drawn
 * from plain boxes and a wheel made in code, under the row that opened it. Its eyedropper is the browser's (Chrome and Edge's EyeDropper,
 * MwhPage::PickScreenColor): a click on its button opens the browser's own magnifier over the screen, and the colour a click there takes comes back
 * here; where the browser has none the button is greyed. Cancel puts the old colour back (one change of its own, as the Creator's
 * OnColorPickerCancelled is); OK keeps the colour and, when it differs from the old one, puts it first in the recent colours.
 */
class SMwhColorPicker : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMwhColorPicker) {}
		/** The colour (linear) the picker shows and edits */
		SLATE_ATTRIBUTE(FLinearColor, Color)
		/** Gives this picker an sRGB Preview box of its own that starts like this (the engine's sRGBOverride: off for a colour whose values are
		 *  sRGB ones already); unset, it has the one all pickers share */
		SLATE_ARGUMENT(TOptional<bool>, SrgbPreview)
		SLATE_EVENT(FSimpleDelegate, OnBegin)
		SLATE_EVENT(TDelegate<void(FLinearColor)>, OnChanged)
		SLATE_EVENT(FSimpleDelegate, OnCommitted)
		/** OK or Cancel was pressed (Cancel has put the old colour back first): the owner closes the picker */
		SLATE_EVENT(FSimpleDelegate, OnClosed)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	/** Takes the browser eyedropper's colour once it has answered */
	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;
	/** The colour the picker was opened with (the "old" block, and what Cancel puts back) */
	void SetOld(const FLinearColor& Old) { OldColor = Old; KeptColor = FLinearColor(-1.f, -1.f, -1.f, -1.f); bDiscarded = false; }
	/** The recently used colours, the newest first (the engine's Recents theme), shared by every picker while the page is open */
	static TArray<FLinearColor>& Recents();
	/** The colours the visitor put by (the engine's colour themes; one set here), the newest first: every picker shows them, for the visit, and on this
	 *  browser when the visit keeps its data (MwhPage::StoreInt) */
	static TArray<FLinearColor>& Saved();
	static void SaveColor(const FLinearColor& Linear);
	static void RemoveSaved(int32 Index);
	/** OK without closing: a colour that differs from the old one goes first in the recent colours */
	void Keep();
	/** Cancel without closing: the old colour back (through the owner's change) */
	void Discard();
	/** The OK and Cancel buttons: Keep or Discard, then the owner closes the picker */
	void Ok();
	void Cancel();
	/** Cancel (or Discard) put the old colour back since the picker was opened */
	bool WasDiscarded() const { return bDiscarded; }

private:
	bool bDiscarded = false;
	/** This picker's own sRGB Preview box (unset: the shared one) */
	TOptional<bool> OwnSrgbPreview;
	bool IsSrgbPreview() const;
	/** The browser eyedropper's request this picker waits for (0: none) */
	int32 ScreenRequest = 0;
	/** The colour Keep last put in the recent colours */
	FLinearColor KeptColor = FLinearColor(-1.f, -1.f, -1.f, -1.f);
	TAttribute<FLinearColor> Color;
	TDelegate<void(FLinearColor)> OnChanged;
	FSimpleDelegate OnBegin;
	FSimpleDelegate OnCommitted;
	FSimpleDelegate OnClosed;
	FLinearColor OldColor = FLinearColor::Black;
	/** The hue and saturation the wheel shows: kept while the value is zero or the colour grey (the hue is lost in the colour then) */
	mutable float KeptHue = 0.f;
	mutable float KeptSaturation = 0.f;
	bool bKeep = false;
	/** The recent colours' blocks, made again when the list changes (another picker's OK) */
	TSharedPtr<class SWrapBox> RecentBox;
	int32 RecentsShown = -1;
	/** The put-by colours' blocks, the same way */
	TSharedPtr<class SWrapBox> SavedBox;
	int32 SavedShown = -1;
	void RefreshRecents();
	/** The colour's hue (degrees), saturation and value, of the linear colour as the engine's picker has them */
	FVector3f Hsv() const;
	/** Sets red, green and blue from sRGB values (0 to 1: the eyedropper's pixel), the alpha kept */
	void ApplySrgb(float R, float G, float B);
	/** Sets the colour (linear), the alpha as given */
	void ApplyLinear(const FLinearColor& New);
	void ApplyHsv(float H, float S, float V);
};

/**
 * A colour row whose colour block opens the colour picker as a popup, as the Creator's colour rows open the engine's SColorPicker in a
 * window of its own. The row (this widget's content) is the anchor and its block calls Toggle. The picker opens beside the row toward the
 * picture (left of the panel; to the right only when there is no room there), level with the row, so the controls under the row stay in
 * view; it is drawn in the page's one window over everything (SMenuAnchor in the current window: the web build has no second window).
 * A click outside it, Enter or OK keeps the colour; Esc or Cancel puts the old one back. Everything one opening changes is one step of
 * the history: OnOpened and OnClosed (true: cancelled) bracket it for the owner (AMwhSculptPlayerController::BeginHistoryGroup).
 */
class SMwhColorPopup : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMwhColorPopup) {}
		SLATE_DEFAULT_SLOT(FArguments, Content)
		/** The colour (linear) the picker shows and edits */
		SLATE_ATTRIBUTE(FLinearColor, Color)
		/** The picker's title (the row's label) */
		SLATE_ARGUMENT(FText, Title)
		/** What the popup shows in place of the colour picker (a picture to pick the colour on, a palette), made at each opening. Esc and Enter close it */
		SLATE_ARGUMENT(TFunction<TSharedRef<SWidget>()>, MakeContent)
		/** Esc over MakeContent's widget, before the popup closes */
		SLATE_EVENT(FSimpleDelegate, OnEscape)
		SLATE_EVENT(FSimpleDelegate, OnBegin)
		SLATE_EVENT(TDelegate<void(FLinearColor)>, OnChanged)
		SLATE_EVENT(FSimpleDelegate, OnOpened)
		SLATE_EVENT(TDelegate<void(bool)>, OnClosed)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	/** The colour block's click: opens the picker, or closes it keeping the colour */
	void Toggle();
	void Close();
	bool IsOpen() const;

private:
	TSharedRef<SWidget> MakePicker();
	void OnOpenChanged(bool bOpen);
	TAttribute<FLinearColor> Color;
	FText Title;
	TFunction<TSharedRef<SWidget>()> MakeContent;
	FSimpleDelegate OnEscape;
	FSimpleDelegate OnBegin;
	TDelegate<void(FLinearColor)> OnChanged;
	FSimpleDelegate OnOpened;
	TDelegate<void(bool)> OnClosed;
	TSharedPtr<class SMenuAnchor> Anchor;
	TWeakPtr<SMwhColorPicker> Picker;
	/** When the picker last closed: the click on the block that closed it (a click outside the picker) does not open it again */
	double ClosedAt = -1.0;
	bool bOpenNotified = false;
};
