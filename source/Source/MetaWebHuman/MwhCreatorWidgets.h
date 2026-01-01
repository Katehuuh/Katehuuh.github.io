#pragma once

#include "CoreMinimal.h"
#include "Framework/SlateDelegates.h"
#include "Input/DragAndDrop.h"
#include "InputCoreTypes.h"
#include "Styling/SlateBrush.h"
#include "Styling/SlateTypes.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SLeafWidget.h"

class UTexture2D;

/**
 * Look of the Creator panel: the Slate "Dark" theme's colours (Engine/Source/Runtime/SlateCore/Private/Styling/StyleColors.cpp, the
 * Creator's own style on top of it), plain colour boxes and the engine's runtime font (no style images, so the web build needs none)
 */
namespace MwhUi
{
	const FSlateBrush* Solid();
	const FSlateBrush* Rounded();
	/** A rounded box with an outline (the engine's input boxes and the picture tiles' frames) */
	const FSlateBrush* RoundedOutline(const FLinearColor& Fill, const FLinearColor& Outline, float Radius = 4.f, float Width = 1.f);
	FSlateFontInfo Font(float Size, bool bBold = false);
	/** The tool panel's width in units (1080 to the window's height): what of the window's right the picture, the viewport's bar and the overlays leave to
	 *  it. The visitor drags the panel's left edge to widen it, as the splitter of the Creator's, up to 45 % of the window; it is kept while the page is open */
	float PanelWidth();
	void SetPanelWidth(float Units);
	/** sRGB bytes to the linear colour Slate draws with */
	FLinearColor Srgb(uint8 R, uint8 G, uint8 B, uint8 A = 255);
	/** A colour whose values are sRGB ones already (the skin's tone, the foundation) as Slate has to get it to show them as they are: the engine's
	 *  colour block with UseSRGB off. mwh.Makeup.FoundationAsIs 0: drawn as if they were linear, too pale (before cycle 8) */
	FLinearColor AsIs(const FLinearColor& Encoded);
	/** The head and neck of a preset's portrait (the picture's upper middle): the presets' pictures were taken in a garment a preset no
	 *  longer puts on (UX round: no garment by default), so a tile shows the face it brings */
	inline FBox2f PortraitUV() { return FBox2f(FVector2f(0.2f, 0.0f), FVector2f(0.8f, 0.6f)); }

	// Slate Dark: Primary #0070E0 (hover #0E86FF, press #0050A0), Background #151515, Recessed #1A1A1A, Panel #242424, Header #2F2F2F,
	// Hover #575757, Input #0F0F0F, Dropdown and InputOutline #383838, DropdownOutline #4C4C4C, Foreground #C0C0C0 (hover #FFFFFF)
	extern const FLinearColor Primary;
	extern const FLinearColor PrimaryHover;
	extern const FLinearColor PrimaryPress;
	extern const FLinearColor Background;
	extern const FLinearColor Recessed;
	extern const FLinearColor Header;
	extern const FLinearColor Hover;
	extern const FLinearColor Input;
	extern const FLinearColor Dropdown;
	extern const FLinearColor DropdownOutline;
	extern const FLinearColor Foreground;
	extern const FLinearColor ForegroundHover;
	extern const FLinearColor AccentBlue;
	extern const FLinearColor Warning;
	// (the names the panel was written with: the same colours)
	extern const FLinearColor Panel;
	extern const FLinearColor Row;
	extern const FLinearColor RowHover;
	extern const FLinearColor Accent;
	extern const FLinearColor Ink;
	extern const FLinearColor InkDim;
	extern const FLinearColor Track;

	/** The engine's spin box look (FSpinBoxStyle, the Starship core style's values) built from plain boxes */
	const FSpinBoxStyle& SpinStyle();

	/** The tooltip of what the pointer is over (the web has no second window for the engine's own): set on entering a widget that has one,
	 *  cleared on leaving it; the layer (SMwhTooltipLayer) shows it after a short rest */
	void SetTip(const FText& Text);
	/** The pointer came onto a widget with this tooltip (none when it is empty): SetTip, anchored where the pointer is */
	void EnterTip(const FText& Text, const FPointerEvent& Event);
	void ClearTip(const FText& Text);
	/** The same for a widget that can hold, or lie in, another one with a tooltip (a row and the button in it): the innermost one's shows, and the outer
	 *  one's comes back when the pointer goes from the inner widget into the rest of the outer one. Geometry: the widget's, OnMouseEnter's */
	void EnterTip(const FText& Text, const FGeometry& Geometry, const FPointerEvent& Event, const SWidget& Owner);
	void LeaveTip(const SWidget& Owner);
	/** The pointer moved (every move, before the widgets see it): a tooltip that does not show yet waits until the pointer rests, and comes there */
	void RestTip(const FVector2f& At);
	/** The pointer has rested long enough for the tooltip to show */
	bool IsTipShown();
	const FText& GetTip();
	/** Where the pointer is (screen space), the tooltip's anchor */
	void MoveTip(const FVector2f& At);
	const FVector2f& GetTipAt();
	/** A press takes the tooltip away (as the engine's does), and none comes back until the pointer has moved: a click on a rail tab must not
	 *  leave its tip over the panel it opened */
	void DismissTip(const FVector2f& At);

	/** Gives the keyboard back to the picture a frame later (a typed value entered, a drop-down's item picked), so the history's Ctrl+Z and the other
	 *  keys work at once. Not while a colour popup or a drop-down list is open: those close when the keyboard leaves them */
	void ReturnKeysToViewport();
	/** Whether Enter in a text box lets its keyboard focus go (SEditableTextBox's and SSpinBox's ClearKeyboardFocusOnCommit): not inside an open popup */
	bool ClearFocusOnEnter();

	/** One entry of a tile's menu: its name and what it does; greyed while Enabled says no (no tooltip: the tooltip layer is the viewport's, under the
	 *  menu, which hangs in the window) */
	struct FMenuItem
	{
		FText Label;
		FSimpleDelegate OnPicked;
		TAttribute<bool> Enabled = TAttribute<bool>(true);
	};
	/** A right click's menu at the pointer (At: screen space), in the drop-down lists' look: drawn in the page's one window over everything, closed by a
	 *  pick, by Esc and by a click outside it. Owner: the widget it belongs to */
	void OpenMenu(const TSharedRef<SWidget>& Owner, const FVector2f& At, const TArray<FMenuItem>& Items);

	/** A text made again only when what it shows changes (Key): a Slate attribute's lambda is asked every frame, and a formatted text is a new
	 *  one each time */
	template <typename KeyType>
	struct TCachedText
	{
		template <typename MakeType>
		const FText& Get(const KeyType& NewKey, MakeType&& Make)
		{
			if (!Text.IsSet() || !(Key == NewKey))
			{
				Key = NewKey;
				Text = Make();
			}
			return Text.GetValue();
		}

	private:
		KeyType Key{};
		TOptional<FText> Text;
	};
}

/**
 * What the UI's clickable widgets share (its buttons, tiles, menu rows, swatches, check boxes and drop-downs): the tooltip, shown while the
 * pointer is over the widget, and the click: a left press released over the widget (the press shows until then: bPressed; leaving the widget
 * drops it). A widget that holds the pointer while it is pressed (bCaptures: a check box, a section header, a drawn button) keeps its press when
 * the pointer leaves it, has the release wherever it happens, lets the pointer go then, and clicks when the release is over it. BaseType:
 * SCompoundWidget, or SLeafWidget for a widget that draws itself.
 */
template <typename BaseType>
class TMwhClickable : public BaseType
{
public:
	virtual FReply OnMouseButtonDown(const FGeometry&, const FPointerEvent& Event) override
	{
		if (Event.GetEffectingButton() != EKeys::LeftMouseButton || !CanPress())
		{
			return FReply::Unhandled();
		}
		bPressed = true;
		return bCaptures ? FReply::Handled().CaptureMouse(this->AsShared()) : FReply::Handled();
	}
	virtual FReply OnMouseButtonUp(const FGeometry& Geometry, const FPointerEvent& Event) override
	{
		if (!bPressed || Event.GetEffectingButton() != EKeys::LeftMouseButton)
		{
			return FReply::Unhandled();
		}
		bPressed = false;
		if (bCaptures ? Geometry.IsUnderLocation(Event.GetScreenSpacePosition()) : this->IsHovered())
		{
			Click();
		}
		return bCaptures ? FReply::Handled().ReleaseMouseCapture() : FReply::Handled();
	}
	virtual void OnMouseCaptureLost(const FCaptureLostEvent& CaptureLostEvent) override
	{
		BaseType::OnMouseCaptureLost(CaptureLostEvent);
		bPressed = false;
	}
	virtual void OnMouseEnter(const FGeometry& Geometry, const FPointerEvent& Event) override
	{
		BaseType::OnMouseEnter(Geometry, Event);
		MwhUi::EnterTip(Tip, Geometry, Event, *this);
	}
	virtual void OnMouseLeave(const FPointerEvent& Event) override
	{
		BaseType::OnMouseLeave(Event);
		// (Slate tells the widget that holds the pointer when the pointer leaves it too: its press stays, its release lets the pointer go)
		if (!this->HasMouseCapture())
		{
			bPressed = false;
		}
		MwhUi::LeaveTip(*this);
	}
	/** Its tooltip (test scripts: what a control that shows a picture alone is) */
	virtual FText GetTipText() const { return Tip; }

protected:
	/** Takes a left press (false: a greyed widget takes none) */
	virtual bool CanPress() const { return true; }
	/** The click: OnClicked */
	virtual void Click() { OnClicked.ExecuteIfBound(); }

	FText Tip;
	FSimpleDelegate OnClicked;
	bool bPressed = false;
	bool bCaptures = false;
};

using SMwhClickable = TMwhClickable<SCompoundWidget>;

/**
 * What the drawn value widgets share (the 2D picker, the colour wheel and its bars, the animation's scrub track): a left press takes the pointer
 * and sets the value from where it is, each move while held sets it again, the left release ends the edit. OnBegin and OnCommitted bracket it
 */
class SMwhDragLeaf : public SLeafWidget
{
public:
	virtual FReply OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event) override;
	virtual FReply OnMouseMove(const FGeometry& Geometry, const FPointerEvent& Event) override;
	virtual FReply OnMouseButtonUp(const FGeometry& Geometry, const FPointerEvent& Event) override;

protected:
	/** A press starts a drag (false: a greyed widget takes none) */
	virtual bool CanDrag() const { return true; }
	/** Sets the value from where the pointer is */
	virtual void SetFromPointer(const FGeometry& Geometry, const FPointerEvent& Event) = 0;

	FSimpleDelegate OnBegin;
	FSimpleDelegate OnCommitted;
	bool bDragging = false;
};

/** A wrapper that gives the widget inside it a tooltip (the Creator's UI_COMMAND tooltips) */
class SMwhTip : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMwhTip) {}
		SLATE_ARGUMENT(FText, Tip)
		/** The widget inside is greyed and takes no input while this says no; its tooltip still shows (a greyed widget itself gets no pointer events, and
		 *  the engine's own tooltips show on one all the same) */
		SLATE_ATTRIBUTE(bool, Usable)
		SLATE_DEFAULT_SLOT(FArguments, Content)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual void OnMouseEnter(const FGeometry& Geometry, const FPointerEvent& Event) override;
	virtual void OnMouseLeave(const FPointerEvent& Event) override;

private:
	FText Tip;
};

/** The one place a tooltip is drawn: a box by the pointer, over the whole viewport, never taking a click */
class SMwhTooltipLayer : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMwhTooltipLayer) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SMwhTooltipLayer() override;

private:
	/** Sees every press before the widgets do (and lets it through): MwhUi::DismissTip */
	TSharedPtr<class IInputProcessor> PressWatcher;
};

/**
 * A value row: label, the engine's spin box (drag the bar, click to type, Shift for fine and Ctrl for coarse steps), and the Creator's
 * reset arrow, shown only while the value differs from its default. The panel's sliders are all this.
 */
class SMwhSlider : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMwhSlider) : _Min(0.f), _Max(1.f), _Decimals(2), _TypedPastRange(false), _Highlight(false), _LabelFraction(0.45f), _ResetRoom(true), _Separator(true) {}
		SLATE_ATTRIBUTE(float, Value)
		SLATE_ATTRIBUTE(float, Min)
		SLATE_ATTRIBUTE(float, Max)
		SLATE_ARGUMENT(int32, Decimals)
		/** Min and Max bound the drag, the wheel and the arrow keys only: a typed number is taken as it is (a property with a UIMin and a UIMax and no
		 *  ClampMin and ClampMax) */
		SLATE_ARGUMENT(bool, TypedPastRange)
		SLATE_ARGUMENT(FText, Label)
		/** What the value resets to (the reset arrow shows while it differs); unset: no arrow */
		SLATE_ATTRIBUTE(TOptional<float>, DefaultValue)
		/** The arrow's click, for a row whose reset is not an edit to DefaultValue (a worn item's value is dropped); unset: OnChanged with DefaultValue */
		SLATE_EVENT(FSimpleDelegate, OnReset)
		/** Shown instead of the number when set and not empty (e.g. a target and what it measures) */
		SLATE_ATTRIBUTE(FString, ValueText)
		/** Draws the label in the accent colour (a pinned measurement) */
		SLATE_ATTRIBUTE(bool, Highlight)
		SLATE_ARGUMENT(FText, Tip)
		SLATE_ATTRIBUTE(float, LabelFraction)
		/** Keeps the room of the reset arrow when the row has no default (as the Creator's property rows do), so every box in a panel is as wide
		 *  as the next one; false gives the room to the box (a row with its own button beside it) */
		SLATE_ARGUMENT(bool, ResetRoom)
		/** The Creator's property rows end with a separator line (SMetaHumanCharacterEditorToolView: SSeparator, 1 px); false for a slider in a menu */
		SLATE_ARGUMENT(bool, Separator)
		SLATE_EVENT(FSimpleDelegate, OnBegin)
		SLATE_EVENT(TDelegate<void(float)>, OnChanged)
		SLATE_EVENT(FSimpleDelegate, OnCommitted)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

private:
	/** The spin box's text: ValueText while it has one, else its number */
	TOptional<FText> GetDisplayText() const;
	TAttribute<FString> ValueText;
	/** The value text last shown, and its text */
	mutable FString ShownString;
	mutable FText ShownText;
};

/** The engine-style numeric entry without a bar (a U or V box, the lens's focal length): click to type, drag to scrub */
class SMwhNumberBox : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMwhNumberBox) : _Min(0.f), _Max(1.f), _Decimals(2), _SliderExponent(1.f), _Width(70.f), _Delta(0.f) {}
		SLATE_ATTRIBUTE(float, Value)
		SLATE_ATTRIBUTE(float, Min)
		SLATE_ATTRIBUTE(float, Max)
		SLATE_ARGUMENT(int32, Decimals)
		/** A drag's steps grow with the value above 1 (a long range) */
		SLATE_ARGUMENT(float, SliderExponent)
		/** Shown instead of the number at the top of the range */
		SLATE_ARGUMENT(FText, MaxText)
		SLATE_ARGUMENT(float, Width)
		SLATE_ARGUMENT(float, Delta)
		SLATE_ARGUMENT(FText, Tip)
		SLATE_EVENT(FSimpleDelegate, OnBegin)
		SLATE_EVENT(TDelegate<void(float)>, OnChanged)
		SLATE_EVENT(FSimpleDelegate, OnCommitted)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
};

/**
 * A check box with its label. As the Creator's property rows lay it out (SMetaHumanCharacterEditorToolView::CreatePropertyCheckBoxWidget): the
 * label on the left and the box where a value row's box starts (the share LabelFraction of the row, as SMwhSlider's); or, BoxFirst, as the
 * engine's own check box with its text (the colour picker's sRGB Preview): the box, then the label. The square, the primary colour when on, a
 * tick. A press anywhere on the row toggles it
 */
class SMwhCheck : public SMwhClickable
{
public:
	SLATE_BEGIN_ARGS(SMwhCheck) : _BoxFirst(false), _LabelFraction(0.45f) {}
		SLATE_ATTRIBUTE(bool, Checked)
		SLATE_ATTRIBUTE(bool, Enabled)
		SLATE_ARGUMENT(FText, Label)
		SLATE_ARGUMENT(FText, Tip)
		SLATE_ARGUMENT(bool, BoxFirst)
		SLATE_ARGUMENT(float, LabelFraction)
		SLATE_EVENT(FSimpleDelegate, OnClicked)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

protected:
	virtual bool CanPress() const override { return Enabled.Get(true); }

private:
	TAttribute<bool> Checked;
	TAttribute<bool> Enabled;
};

/** A 2D picker over an image (the tone picker, the iris colour picker): click or drag to set (U, V) in [0, 1] */
class SMwh2DPicker : public SMwhDragLeaf
{
public:
	SLATE_BEGIN_ARGS(SMwh2DPicker) : _Size(FVector2D(260.0, 180.0)) {}
		SLATE_ATTRIBUTE(FVector2f, Value)
		SLATE_ATTRIBUTE(UTexture2D*, Image)
		/** The marker's picture (the Creator's 21 x 22 crosshair), drawn centred on the value; unset: a ring */
		SLATE_ATTRIBUTE(UTexture2D*, Marker)
		SLATE_ARGUMENT(FVector2D, Size)
		SLATE_EVENT(FSimpleDelegate, OnBegin)
		SLATE_EVENT(TDelegate<void(FVector2f)>, OnChanged)
		SLATE_EVENT(FSimpleDelegate, OnCommitted)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& Geometry, const FSlateRect& CullingRect, FSlateWindowElementList& Out,
		int32 LayerId, const FWidgetStyle& Style, bool bParentEnabled) const override;
	virtual FVector2D ComputeDesiredSize(float) const override { return Size; }

private:
	virtual void SetFromPointer(const FGeometry& Geometry, const FPointerEvent& Event) override;
	TAttribute<FVector2f> Value;
	TAttribute<UTexture2D*> Image;
	TAttribute<UTexture2D*> Marker;
	FVector2D Size;
	TDelegate<void(FVector2f)> OnChanged;
	mutable FSlateBrush ImageBrush;
	mutable FSlateBrush MarkerBrush;
};

/** A right click on a button, at this place on the screen: its menu opens there (MwhUi::OpenMenu) */
DECLARE_DELEGATE_OneParam(FMwhMenuAt, const FVector2f&);

/** A button: text (and optionally an image above it), a selected state, a hover tint */
class SMwhButton : public SMwhClickable
{
public:
	SLATE_BEGIN_ARGS(SMwhButton) : _ImageUV(FBox2f(FVector2f(0.f, 0.f), FVector2f(1.f, 1.f))), _MinWidth(0.f), _ImageSize(FVector2D::ZeroVector), _FontSize(10.f) {}
		SLATE_ATTRIBUTE(FText, Text)
		SLATE_ATTRIBUTE(bool, Selected)
		SLATE_ATTRIBUTE(bool, Enabled)
		SLATE_ATTRIBUTE(UTexture2D*, Image)
		/** The part of the image shown (UV, 0..1; a preset's portrait cropped to the head) */
		SLATE_ARGUMENT(FBox2f, ImageUV)
		/** Shown in the image's place while there is no image (still loading, failed, or a tile without one) */
		SLATE_ATTRIBUTE(FText, ImageCaption)
		SLATE_ATTRIBUTE(FLinearColor, Swatch)
		/** A small mark in the image's top right corner (a preset tile's "queued"), in the accent blue; empty: none */
		SLATE_ATTRIBUTE(FText, Badge)
		/** The Creator's tile state icon (a picture under Content/MwhUi, e.g. "Icons/ContentActive") in a dark pill at the image's bottom left;
		 *  empty: none */
		SLATE_ATTRIBUTE(FString, BadgeIcon)
		/** A thin white line round it, inside a selected tile's blue (a Wardrobe tile Ctrl-clicked for the Accessory buttons, worn or not) */
		SLATE_ATTRIBUTE(bool, Marked)
		SLATE_ARGUMENT(float, MinWidth)
		SLATE_ARGUMENT(FVector2D, ImageSize)
		SLATE_ARGUMENT(float, FontSize)
		/** The tooltip (shown by the tooltip layer) */
		SLATE_ARGUMENT(FText, Tip)
		/** A tooltip that changes: asked for each time the pointer comes in, in Tip's place */
		SLATE_ATTRIBUTE(FText, TipNow)
		SLATE_EVENT(FSimpleDelegate, OnClicked)
		/** A click with Ctrl or Shift held (without it bound, such a click is a plain click) */
		SLATE_EVENT(FSimpleDelegate, OnModifiedClicked)
		/** A double click (the Creator's asset tiles: Toggle); its first click was a click */
		SLATE_EVENT(FSimpleDelegate, OnDoubleClicked)
		/** A right click (pressed and released over it) */
		SLATE_EVENT(FMwhMenuAt, OnMenu)
		/** Bound: a press that moves becomes a drag (the delegate returns the reply that begins it); a press that does not is still a click */
		SLATE_EVENT(FOnDragDetected, OnDragDetected)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual FReply OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event) override;
	/** (Slate sends the second press of a double click here instead of to OnMouseButtonDown on a desktop; the web's application never does
	 *  (Docs/CYCLE4.md), so OnMouseButtonDown finds a double click itself: two left presses on the tile within DoubleClickSeconds) */
	virtual FReply OnMouseButtonDoubleClick(const FGeometry& Geometry, const FPointerEvent& Event) override
	{
		if (OnDoubleClickedEvent.IsBound() && Event.GetEffectingButton() == EKeys::LeftMouseButton && Enabled.Get())
		{
			LastPressSeconds = -1.0;
			OnDoubleClickedEvent.Execute();
			return FReply::Handled();
		}
		return OnMouseButtonDown(Geometry, Event);
	}
	virtual void OnMouseEnter(const FGeometry& Geometry, const FPointerEvent& Event) override
	{
		if (TipNow.IsSet())
		{
			Tip = TipNow.Get();
		}
		SMwhClickable::OnMouseEnter(Geometry, Event);
	}
	virtual FReply OnMouseButtonUp(const FGeometry& Geometry, const FPointerEvent& Event) override;
	/** Its state as drawn (test scripts: where a control is and whether it acts) */
	bool IsButtonEnabled() const { return Enabled.Get(); }
	bool IsButtonSelected() const { return Selected.Get(); }
	virtual FText GetTipText() const override { return TipNow.IsSet() ? TipNow.Get() : Tip; }
	/** Two left presses this close in time (s) and place (slate units) are a double click (Windows' default time) */
	static constexpr double DoubleClickSeconds = 0.5;
	static constexpr float DoubleClickSlop = 8.f;
	virtual FReply OnDragDetected(const FGeometry& Geometry, const FPointerEvent& Event) override;

protected:
	virtual bool CanPress() const override { return Enabled.Get(); }
	virtual void Click() override { bModified ? OnModifiedClicked.ExecuteIfBound() : OnClicked.ExecuteIfBound(); }

private:
	FSimpleDelegate OnModifiedClicked;
	FSimpleDelegate OnDoubleClickedEvent;
	FMwhMenuAt OnMenuEvent;
	bool bMenuPressed = false;
	/** The last left press that could begin a double click (-1: none) and where it was (screen space) */
	double LastPressSeconds = -1.0;
	FVector2f LastPressAt = FVector2f::ZeroVector;
	FOnDragDetected OnDragDetectedEvent;
	TAttribute<bool> Selected;
	TAttribute<bool> Enabled;
	TAttribute<bool> Marked;
	TAttribute<FText> TipNow;
	TAttribute<UTexture2D*> Image;
	mutable FSlateBrush ImageBrush;
	bool bModified = false;
};

/** A picture of Content/MwhUi painted at a given size (the Creator's icons and its tool pictures), tinted; nothing until it has been read */
class SMwhImage : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SMwhImage) : _Size(FVector2D(16.0, 16.0)) {}
		SLATE_ATTRIBUTE(FString, Path)
		SLATE_ARGUMENT(FVector2D, Size)
		SLATE_ATTRIBUTE(FLinearColor, Tint)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& Geometry, const FSlateRect& CullingRect, FSlateWindowElementList& Out,
		int32 LayerId, const FWidgetStyle& Style, bool bParentEnabled) const override;
	virtual FVector2D ComputeDesiredSize(float) const override { return Size; }

private:
	TAttribute<FString> Path;
	FVector2D Size;
	TAttribute<FLinearColor> Tint;
	mutable FSlateBrush Brush;
};

/** A picture tile of the Creator's tile views (SMetaHumanCharacterEditorTileView, its TableViewRow style; the Environment menu's tiles): the picture
 *  alone with 4 px round it, the engine's selection frame in the Creator's selection colour round the picked one and in a faint grey under the
 *  pointer, the name as its tooltip */
class SMwhImageTile : public SMwhClickable
{
public:
	SLATE_BEGIN_ARGS(SMwhImageTile) : _Size(128.f) {}
		SLATE_ATTRIBUTE(FString, Image)
		SLATE_ARGUMENT(float, Size)
		SLATE_ATTRIBUTE(FText, Tip)
		SLATE_ATTRIBUTE(bool, Selected)
		SLATE_EVENT(FSimpleDelegate, OnClicked)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	/** (the tile's tooltip follows what it shows) */
	virtual void OnMouseEnter(const FGeometry& Geometry, const FPointerEvent& Event) override;
	virtual FText GetTipText() const override { return TipAttribute.Get(); }

private:
	TAttribute<FText> TipAttribute;
};

/**
 * The Creator's drop-down (SMetaHumanCharacterEditorComboBox, its text combo box): the current item's name and a down arrow in the engine's
 * input box; a click lists the items under it. The list is drawn in the page's one window over everything (SMenuAnchor in the current
 * window: the web build has no second window), and a click outside it closes it.
 */
class SMwhCombo : public SMwhClickable
{
public:
	SLATE_BEGIN_ARGS(SMwhCombo) : _MinWidth(120.f) {}
		SLATE_ARGUMENT(TArray<FText>, Items)
		SLATE_ATTRIBUTE(int32, Selected)
		SLATE_ATTRIBUTE(bool, Enabled)
		SLATE_ARGUMENT(float, MinWidth)
		SLATE_ARGUMENT(FText, Tip)
		SLATE_EVENT(TDelegate<void(int32)>, OnPicked)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual FReply OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event) override;

protected:
	virtual bool CanPress() const override { return Enabled.Get(); }
	/** Opens the list, or closes it */
	virtual void Click() override;

private:
	TSharedRef<SWidget> MakeList();
	/** Whether the list was open when the press began: the press itself closes it (the keyboard leaves it), and its release must not open it again */
	bool bOpenAtPress = false;
	TArray<FText> Items;
	TAttribute<int32> Selected;
	TAttribute<bool> Enabled;
	TDelegate<void(int32)> OnPicked;
	TSharedPtr<class SMenuAnchor> Anchor;
};

/** A preset dragged from a library tile onto a blend slot (the Creator's FMetaHumanCharacterAssetViewItemDragDropOp). It opens no decorator
 *  window (the web build has one window): the panel draws the dragged tile under the pointer itself */
class FMwhPresetDragDrop : public FDragDropOperation
{
public:
	DRAG_DROP_OPERATOR_TYPE(FMwhPresetDragDrop, FDragDropOperation)

	int32 Preset = INDEX_NONE;

	static TSharedRef<FMwhPresetDragDrop> New(int32 InPreset)
	{
		TSharedRef<FMwhPresetDragDrop> Operation = MakeShared<FMwhPresetDragDrop>();
		Operation->Preset = InPreset;
		Operation->Construct();
		return Operation;
	}
	virtual TSharedPtr<SWidget> GetDefaultDecorator() const override { return nullptr; }
};

namespace MwhUi
{
	/** The Creator's reset-to-default button (PropertyWindow.DiffersFromDefault, a 22 x 22 box), for a row that is not a slider: it shows while
	 *  Differs() is true, and keeps its room while hidden */
	TSharedRef<SWidget> ResetButton(TFunction<bool()> Differs, FSimpleDelegate OnClicked);
	/** The line under each of the Creator's property rows (SSeparator, 1 px, Starship's "Separator": the recessed colour); another colour: a
	 *  menu's rule (the drop-down outline), the teeth parameters' lines (the drop-down grey) */
	TSharedRef<SWidget> Separator(const FLinearColor& Color = Recessed);
	/** The Creator's tool panel colours (SMetaHumanCharacterEditorToolPanel: linear greys): a section's label bar and its body, at the top level
	 *  and one level down (a sub-section, Hands & Feet in Skin) */
	extern const FLinearColor SectionLabel;
	extern const FLinearColor SectionBody;
	extern const FLinearColor SubSectionLabel;
	extern const FLinearColor SubSectionBody;
	/** The drag that is under way, if it is a preset's (null otherwise) */
	TSharedPtr<FMwhPresetDragDrop> PresetDrag();
}
