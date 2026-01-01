#include "MwhCreatorWidgets.h"

#include "Brushes/SlateColorBrush.h"
#include "Brushes/SlateNoResource.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Texture2D.h"
#include "Framework/Application/IInputProcessor.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "MwhUiImages.h"
#include "Rendering/DrawElements.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SMenuAnchor.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SConstraintCanvas.h"
#include "Widgets/Layout/SDPIScaler.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

namespace MwhUi
{
	FLinearColor Srgb(uint8 R, uint8 G, uint8 B, uint8 A)
	{
		return FLinearColor::FromSRGBColor(FColor(R, G, B, A));
	}

	static TAutoConsoleVariable<int32> CVarFoundationAsIs(TEXT("mwh.Makeup.FoundationAsIs"), 1,
		TEXT("1 (the default): the foundation's colour block, its palette and its picker show the colour's own values, as the Creator's do. 0: they are "
			"brightened once more and look too pale (before cycle 8)"),
		ECVF_Default);

	FLinearColor AsIs(const FLinearColor& Encoded)
	{
		return CVarFoundationAsIs.GetValueOnGameThread() != 0 ? FLinearColor::FromSRGBColor(Encoded.ToFColor(/*bSRGB*/ false)) : Encoded;
	}

	const FLinearColor Primary = Srgb(0x00, 0x70, 0xE0);
	const FLinearColor PrimaryHover = Srgb(0x0E, 0x86, 0xFF);
	const FLinearColor PrimaryPress = Srgb(0x00, 0x50, 0xA0);
	const FLinearColor Background = Srgb(0x15, 0x15, 0x15);
	const FLinearColor Recessed = Srgb(0x1A, 0x1A, 0x1A);
	const FLinearColor Header = Srgb(0x2F, 0x2F, 0x2F);
	const FLinearColor Hover = Srgb(0x57, 0x57, 0x57);
	const FLinearColor Input = Srgb(0x0F, 0x0F, 0x0F);
	const FLinearColor Dropdown = Srgb(0x38, 0x38, 0x38);
	const FLinearColor DropdownOutline = Srgb(0x4C, 0x4C, 0x4C);
	const FLinearColor Foreground = Srgb(0xC0, 0xC0, 0xC0);
	const FLinearColor ForegroundHover = Srgb(0xFF, 0xFF, 0xFF);
	const FLinearColor AccentBlue = Srgb(0x26, 0xBB, 0xFF);
	const FLinearColor Warning = Srgb(0xFF, 0xB8, 0x00);
	// (the side panel is opaque, as the Creator's: the character is centred beside it and never shows through it)
	const FLinearColor Panel = Recessed;
	const FLinearColor Row = Dropdown;
	const FLinearColor RowHover = Hover;
	const FLinearColor Accent = Primary;
	const FLinearColor Ink = Srgb(0xC8, 0xC8, 0xC8);
	const FLinearColor InkDim = Srgb(0x8E, 0x8E, 0x8E);
	const FLinearColor Track = Input;

	const FSlateBrush* Solid()
	{
		static const FSlateColorBrush Brush(FLinearColor::White);
		return &Brush;
	}

	const FSlateBrush* Rounded()
	{
		static const FSlateRoundedBoxBrush Brush(FLinearColor::White, 4.f);
		return &Brush;
	}

	const FSlateBrush* RoundedOutline(const FLinearColor& Fill, const FLinearColor& Outline, float Radius, float Width)
	{
		// (one brush for each look, made the first time it is asked for: a widget may ask each time it paints)
		using FKey = TTuple<FLinearColor, FLinearColor, float, float>;
		static TMap<FKey, TUniquePtr<FSlateRoundedBoxBrush>> Cache;
		const FKey Key(Fill, Outline, Radius, Width);
		if (const TUniquePtr<FSlateRoundedBoxBrush>* Found = Cache.Find(Key))
		{
			return Found->Get();
		}
		return Cache.Add(Key, MakeUnique<FSlateRoundedBoxBrush>(Fill, Radius, Outline, Width)).Get();
	}

	FSlateFontInfo Font(float Size, bool bBold)
	{
		// (the bold face is a typeface of the same font)
		FSlateFontInfo Info(GEngine ? GEngine->GetMediumFont() : nullptr, Size);
		if (bBold)
		{
			Info.TypefaceFontName = TEXT("Bold");
		}
		return Info;
	}

	namespace
	{
		constexpr float PanelWidthMin = 406.f;
		constexpr float PanelWidthMax = 760.f;
		float GPanelWidth = PanelWidthMin;

		/** The widest the panel may be in the window as it is now: 45 % of it, so that more than half stays the picture's */
		float PanelWidthMost()
		{
			FVector2D Window(0.0, 0.0);
			if (GEngine && GEngine->GameViewport)
			{
				GEngine->GameViewport->GetViewportSize(Window);
			}
			return Window.X > 1.0 && Window.Y > 1.0 ? FMath::Clamp(float(0.45 * 1080.0 * Window.X / Window.Y), PanelWidthMin, PanelWidthMax) : PanelWidthMax;
		}
	}

	float PanelWidth()
	{
		// (asked each time: a window made narrower takes the room from the panel, one made wide again gives it back)
		return FMath::Min(GPanelWidth, PanelWidthMost());
	}

	void SetPanelWidth(float Units)
	{
		GPanelWidth = FMath::Clamp(Units, PanelWidthMin, PanelWidthMost());
	}

	const FSpinBoxStyle& SpinStyle()
	{
		static const FSlateRoundedBoxBrush Back(Input, 4.f, Dropdown, 1.f);
		static const FSlateRoundedBoxBrush BackHot(Input, 4.f, Hover, 1.f);
		static const FSlateRoundedBoxBrush BackActive(Input, 4.f, Primary, 1.f);
		static const FSlateRoundedBoxBrush FillActive(Primary, 4.f, FLinearColor::Transparent, 1.f);
		static const FSlateRoundedBoxBrush FillHot(Hover, 4.f, FLinearColor::Transparent, 1.f);
		static const FSlateRoundedBoxBrush FillIdle(Dropdown, 4.f, FLinearColor::Transparent, 1.f);
		static const FSlateNoResource None;
		static const FSpinBoxStyle Style = FSpinBoxStyle()
			.SetBackgroundBrush(Back).SetHoveredBackgroundBrush(BackHot).SetActiveBackgroundBrush(BackActive)
			.SetActiveFillBrush(FillActive).SetHoveredFillBrush(FillHot).SetInactiveFillBrush(FillIdle)
			.SetArrowsImage(None).SetForegroundColor(FSlateColor(ForegroundHover))
			.SetTextPadding(FMargin(7.f, 2.5f, 7.f, 2.5f)).SetInsetPadding(FMargin(1.f));
		return Style;
	}

	namespace
	{
		FText GTip;
		double GTipSince = 0.0;
		FVector2f GTipAt = FVector2f::ZeroVector;
		bool GTipDismissed = false;
		FVector2f GTipDismissedAt = FVector2f::ZeroVector;
		/** Where the pointer was seen last (screen space) */
		FVector2f GPointerAt = FVector2f::ZeroVector;

		/** The widgets under the pointer that have a tooltip, the outermost first */
		struct FTipUnder
		{
			TWeakPtr<const SWidget> Owner;
			FText Text;
		};
		TArray<FTipUnder> GTipsUnder;

		bool IsInside(const SWidget& Widget, const SWidget& Outer)
		{
			for (TSharedPtr<SWidget> Above = Widget.GetParentWidget(); Above.IsValid(); Above = Above->GetParentWidget())
			{
				if (Above.Get() == &Outer)
				{
					return true;
				}
			}
			return false;
		}

		/** Takes a widget out of them, and those that are gone (a panel built again under the pointer); true when there was one */
		bool ForgetTip(const SWidget& Owner)
		{
			return GTipsUnder.RemoveAll([&Owner](const FTipUnder& Under)
				{
					const TSharedPtr<const SWidget> Widget = Under.Owner.Pin();
					return !Widget.IsValid() || Widget.Get() == &Owner;
				}) > 0;
		}

		/** Makes the innermost one's text the tooltip (the same text goes on as it is, shown or waiting) */
		void TakeInnermostTip()
		{
			const FText Text = GTipsUnder.IsEmpty() ? FText::GetEmpty() : GTipsUnder.Last().Text;
			if (!GTip.IdenticalTo(Text) && !GTip.EqualTo(Text))
			{
				SetTip(Text);
				GTipAt = GPointerAt;
			}
		}
	}

	void SetTip(const FText& Text)
	{
		GTip = Text;
		GTipSince = FPlatformTime::Seconds();
	}

	void EnterTip(const FText& Text, const FPointerEvent& Event)
	{
		if (!Text.IsEmpty())
		{
			SetTip(Text);
			MoveTip(Event.GetScreenSpacePosition());
		}
	}

	void ClearTip(const FText& Text)
	{
		if (GTip.IdenticalTo(Text) || GTip.EqualTo(Text))
		{
			GTip = FText::GetEmpty();
		}
	}

	void EnterTip(const FText& Text, const FGeometry& Geometry, const FPointerEvent& Event, const SWidget& Owner)
	{
		const bool bForgot = ForgetTip(Owner);
		// (an open drop-down list or colour popup lies inside the row that opened it for Slate: the pointer on it is not on the row)
		if (Text.IsEmpty() || !Geometry.IsUnderLocation(Event.GetScreenSpacePosition()))
		{
			if (bForgot)
			{
				TakeInnermostTip();
			}
			return;
		}
		GPointerAt = FVector2f(Event.GetScreenSpacePosition());
		// (Slate tells the innermost widget first when the pointer comes onto several at once)
		const int32 Inner = GTipsUnder.IndexOfByPredicate([&Owner](const FTipUnder& Under)
			{
				const TSharedPtr<const SWidget> Widget = Under.Owner.Pin();
				return Widget.IsValid() && IsInside(*Widget, Owner);
			});
		GTipsUnder.Insert(FTipUnder{ Owner.AsWeak(), Text }, Inner == INDEX_NONE ? GTipsUnder.Num() : Inner);
		TakeInnermostTip();
		MoveTip(GPointerAt);
	}

	void LeaveTip(const SWidget& Owner)
	{
		if (ForgetTip(Owner))
		{
			TakeInnermostTip();
		}
	}

	void RestTip(const FVector2f& At)
	{
		GPointerAt = At;
		if (!GTipsUnder.IsEmpty() && !GTip.IsEmpty() && !IsTipShown() && FVector2f::Distance(At, GTipAt) > 3.f)
		{
			GTipAt = At;
			GTipSince = FPlatformTime::Seconds();
		}
	}

	bool IsTipShown()
	{
		if (GTip.IsEmpty() || FPlatformTime::Seconds() - GTipSince <= 0.45)
		{
			return false;
		}
		// (a widget taken away under the pointer, as a rebuilt panel's row, is told of no leave: its tooltip goes with it)
		if (!GTipsUnder.IsEmpty() && !GTipsUnder.Last().Owner.IsValid())
		{
			return false;
		}
		// (none while the left button is held, as the engine's, Slate.AllowTooltipsWhileMouseDown: a drag that comes back onto its row enters the row again)
		return !FSlateApplication::IsInitialized() || !FSlateApplication::Get().GetPressedMouseButtons().Contains(EKeys::LeftMouseButton);
	}

	const FText& GetTip() { return GTip; }
	void MoveTip(const FVector2f& At)
	{
		GTipAt = At;
		if (GTipDismissed)
		{
			// (a widget under a pointer that has not moved since the press, as a rebuilt panel's, brings no tooltip)
			if (FVector2f::Distance(At, GTipDismissedAt) < 4.f)
			{
				GTip = FText::GetEmpty();
			}
			else
			{
				GTipDismissed = false;
			}
		}
	}
	const FVector2f& GetTipAt() { return GTipAt; }

	void DismissTip(const FVector2f& At)
	{
		GTip = FText::GetEmpty();
		GTipsUnder.Reset();
		GTipDismissed = true;
		GTipDismissedAt = At;
	}

	void Box(FSlateWindowElementList& Out, int32 Layer, const FGeometry& G, const FVector2f& Pos, const FVector2f& Size, const FLinearColor& Color,
		bool bRounded = false)
	{
		FSlateDrawElement::MakeBox(Out, Layer, G.ToPaintGeometry(Size, FSlateLayoutTransform(Pos)), bRounded ? Rounded() : Solid(),
			ESlateDrawEffect::None, Color);
	}
}

// -------------------------------------------------------------------------------------------------------------------
// Tooltips

void SMwhTip::Construct(const FArguments& InArgs)
{
	Tip = InArgs._Tip;
	if (InArgs._Usable.IsSet())
	{
		ChildSlot
			[
				SNew(SBox).IsEnabled(InArgs._Usable)
				[
					InArgs._Content.Widget
				]
			];
		return;
	}
	ChildSlot[InArgs._Content.Widget];
}

void SMwhTip::OnMouseEnter(const FGeometry& Geometry, const FPointerEvent& Event)
{
	SCompoundWidget::OnMouseEnter(Geometry, Event);
	MwhUi::EnterTip(Tip, Geometry, Event, *this);
}

void SMwhTip::OnMouseLeave(const FPointerEvent& Event)
{
	SCompoundWidget::OnMouseLeave(Event);
	MwhUi::LeaveTip(*this);
}

namespace
{
	/** Every mouse press takes the tooltip away, every move lets a waiting one wait on (before the widgets see them, and without taking them) */
	class FMwhPressWatcher : public IInputProcessor
	{
	public:
		virtual void Tick(const float, FSlateApplication&, TSharedRef<ICursor>) override {}
		virtual bool HandleMouseButtonDownEvent(FSlateApplication&, const FPointerEvent& Event) override
		{
			MwhUi::DismissTip(Event.GetScreenSpacePosition());
			return false;
		}
		virtual bool HandleMouseMoveEvent(FSlateApplication&, const FPointerEvent& Event) override
		{
			MwhUi::RestTip(Event.GetScreenSpacePosition());
			return false;
		}
		virtual const TCHAR* GetDebugName() const override { return TEXT("MwhPressWatcher"); }
	};
}

SMwhTooltipLayer::~SMwhTooltipLayer()
{
	if (PressWatcher.IsValid() && FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().UnregisterInputPreProcessor(PressWatcher);
	}
}

void SMwhTooltipLayer::Construct(const FArguments& InArgs)
{
	SetVisibility(EVisibility::HitTestInvisible);
	if (FSlateApplication::IsInitialized())
	{
		PressWatcher = MakeShared<FMwhPressWatcher>();
		FSlateApplication::Get().RegisterInputPreProcessor(PressWatcher);
	}
	TSharedRef<SBorder> Box = SNew(SBorder).BorderImage(MwhUi::RoundedOutline(MwhUi::Input, MwhUi::DropdownOutline, 4.f, 1.f)).Padding(FMargin(8.f, 5.f))
		.Visibility_Lambda([]()
			{
				return MwhUi::IsTipShown() ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
			})
		[
			SNew(STextBlock).Text_Lambda([]() { return MwhUi::GetTip(); }).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink)).WrapTextAt(300.f)
		];
	TWeakPtr<SBorder> WeakBox = Box;
	ChildSlot
		[
			SNew(SConstraintCanvas)
			+ SConstraintCanvas::Slot().Anchors(FAnchors(0.f, 0.f)).Alignment(FVector2D::ZeroVector).AutoSize(true)
			.Offset_Lambda([this, WeakBox]() -> FMargin
				{
					const FGeometry& G = GetTickSpaceGeometry();
					const FVector2f Local = G.AbsoluteToLocal(MwhUi::GetTipAt());
					const FVector2D Size = WeakBox.IsValid() ? WeakBox.Pin()->GetDesiredSize() : FVector2D(100.0, 24.0);
					FVector2D Pos(Local.X + 16.0, Local.Y + 22.0);
					const FVector2D Whole = G.GetLocalSize();
					if (Pos.X + Size.X > Whole.X - 6.0)
					{
						Pos.X = Whole.X - Size.X - 6.0;
					}
					if (Pos.Y + Size.Y > Whole.Y - 6.0)
					{
						Pos.Y = Local.Y - Size.Y - 10.0;
					}
					return FMargin(float(Pos.X), float(Pos.Y), 0.f, 0.f);
				})
			[
				Box
			]
		];
}

// -------------------------------------------------------------------------------------------------------------------
// The drawn value widgets

namespace
{
	/** Ends the typing in a text box before a press sets a value elsewhere. Slate moves the keyboard only after the press, and a text box commits its text
	 *  as the keyboard leaves it: its old number or hex code would go over the value just set */
	void FinishTyping(const SWidget& Pressed, const FPointerEvent& Event)
	{
		static const FName TextType(TEXT("SEditableText"));
		FSlateApplication& App = FSlateApplication::Get();
		const TSharedPtr<SWidget> Focused = App.GetUserFocusedWidget(Event.GetUserIndex());
		if (!Focused.IsValid() || Focused->GetType() != TextType)
		{
			return;
		}
		// (to where Slate takes it after the press: a colour popup's frame, which stays open, or the picture)
		for (TSharedPtr<SWidget> Above = Pressed.GetParentWidget(); Above.IsValid(); Above = Above->GetParentWidget())
		{
			if (Above->SupportsKeyboardFocus())
			{
				App.SetUserFocus(Event.GetUserIndex(), Above, EFocusCause::Mouse);
				return;
			}
		}
	}
}

FReply SMwhDragLeaf::OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event)
{
	if (Event.GetEffectingButton() != EKeys::LeftMouseButton || !CanDrag())
	{
		return FReply::Unhandled();
	}
	FinishTyping(*this, Event);
	bDragging = true;
	OnBegin.ExecuteIfBound();
	SetFromPointer(Geometry, Event);
	return FReply::Handled().CaptureMouse(SharedThis(this));
}

FReply SMwhDragLeaf::OnMouseMove(const FGeometry& Geometry, const FPointerEvent& Event)
{
	if (bDragging && HasMouseCapture())
	{
		SetFromPointer(Geometry, Event);
		return FReply::Handled();
	}
	return FReply::Unhandled();
}

FReply SMwhDragLeaf::OnMouseButtonUp(const FGeometry&, const FPointerEvent& Event)
{
	if (bDragging && Event.GetEffectingButton() == EKeys::LeftMouseButton)
	{
		bDragging = false;
		OnCommitted.ExecuteIfBound();
		return FReply::Handled().ReleaseMouseCapture();
	}
	return FReply::Unhandled();
}

// -------------------------------------------------------------------------------------------------------------------
// The reset arrow (the Creator's PropertyWindow.DiffersFromDefault box): a circular arrow, drawn as lines; it holds the pointer while pressed

class SMwhResetArrow : public TMwhClickable<SLeafWidget>
{
public:
	SLATE_BEGIN_ARGS(SMwhResetArrow) {}
		SLATE_EVENT(FSimpleDelegate, OnClicked)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		OnClicked = InArgs._OnClicked;
		bCaptures = true;
	}

	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& G, const FSlateRect& Cull, FSlateWindowElementList& Out, int32 LayerId,
		const FWidgetStyle& Style, bool bParentEnabled) const override
	{
		const FVector2f Size = FVector2f(G.GetLocalSize());
		const FVector2f C = Size * 0.5f;
		const bool bHot = IsHovered();
		const FLinearColor Color = bHot ? MwhUi::ForegroundHover : MwhUi::Foreground;
		if (bHot)
		{
			MwhUi::Box(Out, LayerId, G, FVector2f::ZeroVector, Size, MwhUi::Hover, true);
		}
		// an arc of 270 degrees from the upper right round to the top, and the arrow head at its end
		TArray<FVector2f> Points;
		Points.Reserve(17);
		const float R = 5.2f;
		for (int32 K = 0; K <= 16; ++K)
		{
			const float A = FMath::DegreesToRadians(-50.f - 270.f * float(K) / 16.f);
			Points.Add(C + FVector2f(FMath::Cos(A), FMath::Sin(A)) * R);
		}
		const FVector2f End = Points.Last();
		FSlateDrawElement::MakeLines(Out, LayerId + 1, G.ToPaintGeometry(), MoveTemp(Points), ESlateDrawEffect::None, Color, true, 1.5f);
		TArray<FVector2f> Head = { End + FVector2f(4.2f, -0.6f), End, End + FVector2f(0.2f, -4.4f) };
		FSlateDrawElement::MakeLines(Out, LayerId + 1, G.ToPaintGeometry(), MoveTemp(Head), ESlateDrawEffect::None, Color, true, 1.5f);
		return LayerId + 2;
	}

	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(22.0, 22.0); }
};

// -------------------------------------------------------------------------------------------------------------------
// Slider (the engine's spin box)

namespace MwhUi
{
	void ReturnKeysToViewport()
	{
		// (a frame later, once the widget has let its focus go)
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
			{
				if (FSlateApplication::IsInitialized() && !FSlateApplication::Get().AnyMenusVisible())
				{
					FSlateApplication::Get().SetAllUserFocusToGameViewport();
				}
				return false;
			}));
	}

	bool ClearFocusOnEnter()
	{
		return !FSlateApplication::IsInitialized() || !FSlateApplication::Get().AnyMenusVisible();
	}
}

namespace
{
	/**
	 * One edit of a spin box, opened once and closed once (OnBegin, then OnCommitted). The engine's spin box reports a value three ways: a slider
	 * drag (OnBeginSliderMovement, OnValueChanged per step, OnEndSliderMovement), a typed value (OnValueCommitted, then OnValueChanged with the
	 * same value) and a wheel or arrow step (OnValueChanged alone). Only the drag keeps the edit open between calls: a value changed outside a
	 * drag is an edit of its own, closed at once, and the OnValueChanged that follows a commit is not a new edit. (An edit left open holds what
	 * it opened: a body measurement keeps the body's constraint drag, which stops every face drag until the next measurement.)
	 */
	struct FSpinEdit
	{
		FSpinEdit(const FSimpleDelegate& InOnBegin, const TDelegate<void(float)>& InOnChanged, const FSimpleDelegate& InOnCommitted, const TAttribute<float>& InValue)
			: OnBegin(InOnBegin), OnChanged(InOnChanged), OnCommitted(InOnCommitted), Value(InValue)
		{
		}

		FSimpleDelegate OnBegin;
		TDelegate<void(float)> OnChanged;
		FSimpleDelegate OnCommitted;
		TAttribute<float> Value;
		bool bOpen = false;
		bool bSliding = false;
		TOptional<float> LastCommitted;
		/** The decimals the box writes, and the range it puts a typed number into */
		int32 Digits = 2;
		TAttribute<TOptional<float>> Min;
		TAttribute<TOptional<float>> Max;
		/** An arrow key steps the value now; and the box's text is the one from before such a step (it commits that text when the keyboard leaves it) */
		bool bStepping = false;
		bool bTextBehind = false;

		/** Whether V is the value as the box writes it, rounded to its decimals; or the range's end that the box makes of a value outside it (the Face
		 *  Filter Index's -1: a click in and out of the box must not put the first match on) */
		bool IsShown(float V) const
		{
			const float Now = Value.Get();
			const TOptional<float> Low = Min.Get(TOptional<float>());
			const TOptional<float> High = Max.Get(TOptional<float>());
			if ((Low.IsSet() && Now < Low.GetValue() && V == Low.GetValue()) || (High.IsSet() && Now > High.GetValue() && V == High.GetValue()))
			{
				return true;
			}
			const double Step = FMath::Pow(10.0, double(-Digits));
			return FMath::Abs(double(V) - double(Value.Get())) <= 0.501 * Step && FMath::IsNearlyEqual(double(V), FMath::RoundToDouble(double(V) / Step) * Step, 0.01 * Step);
		}

		void Begin()
		{
			if (!bOpen)
			{
				bOpen = true;
				OnBegin.ExecuteIfBound();
			}
		}
		void End()
		{
			if (bOpen)
			{
				bOpen = false;
				OnCommitted.ExecuteIfBound();
			}
		}
		void SliderBegin()
		{
			bSliding = true;
			LastCommitted.Reset();
			Begin();
		}
		void SliderEnd()
		{
			bSliding = false;
			End();
		}
		void Changed(float V)
		{
			if (bSliding || bOpen)
			{
				Begin();
				OnChanged.ExecuteIfBound(V);
				return;
			}
			// (a commit's echo: the value just committed, or the one shown)
			if ((LastCommitted.IsSet() && FMath::IsNearlyEqual(V, LastCommitted.GetValue(), 1e-5f)) || FMath::IsNearlyEqual(V, Value.Get(), 1e-5f))
			{
				return;
			}
			// a wheel or arrow step: an edit of its own
			Begin();
			OnChanged.ExecuteIfBound(V);
			End();
		}
		void Committed(float V, ETextCommit::Type Commit)
		{
			// (as the editor's shortcuts do after a spin box's commit; a drag's release commits as Enter does)
			if (Commit == ETextCommit::OnEnter)
			{
				MwhUi::ReturnKeysToViewport();
			}
			LastCommitted = V;
			const bool bOldText = bTextBehind && !bStepping;
			if (!bStepping)
			{
				bTextBehind = false;
			}
			// (no edit: the number it already had typed; the keyboard gone from a box where nothing was typed, whose text is the value's rounded number;
			// or the text from before an arrow's step, which would take the step back)
			if (!bOpen && (bOldText || FMath::IsNearlyEqual(V, Value.Get(), 1e-5f) || (Commit != ETextCommit::OnEnter && IsShown(V))))
			{
				return;
			}
			Begin();
			OnChanged.ExecuteIfBound(V);
			// (a drag still held keeps its edit: its release closes it)
			if (!bSliding)
			{
				End();
			}
		}
	};

	/** An attribute made from another: bound only while the source is (one made from a fixed value is a fixed value, not asked for each frame) */
	template <typename ResultType, typename SourceType, typename FunctionType>
	TAttribute<ResultType> Derived(const TAttribute<SourceType>& Source, FunctionType Function)
	{
		if (!Source.IsBound())
		{
			return TAttribute<ResultType>(Function(Source.Get()));
		}
		return TAttribute<ResultType>::CreateLambda([Source, Function]() { return Function(Source.Get()); });
	}

	/** The engine's spin box, which tells its edit about an arrow key's step */
	class SMwhSpinBox : public SSpinBox<float>
	{
	public:
		TSharedPtr<FSpinEdit> Edit;

		virtual FReply OnKeyDown(const FGeometry& Geometry, const FKeyEvent& Event) override
		{
			const FKey Key = Event.GetKey();
			if (!Edit.IsValid() || (Key != EKeys::Up && Key != EKeys::Down && Key != EKeys::Left && Key != EKeys::Right))
			{
				return SSpinBox<float>::OnKeyDown(Geometry, Event);
			}
			// (its text box, when it has the keyboard, keeps the text it had)
			const bool bTyping = HasFocusedDescendants();
			Edit->bStepping = true;
			const FReply Reply = SSpinBox<float>::OnKeyDown(Geometry, Event);
			Edit->bStepping = false;
			Edit->bTextBehind = bTyping;
			return Reply;
		}
	};

	/** The engine's spin box of a value row and of a number box: the look, the digits, the edit (FSpinEdit); Args brings the range */
	TSharedRef<SWidget> MakeSpin(const TSharedRef<FSpinEdit>& Edit, int32 Digits, SSpinBox<float>::FArguments Args)
	{
		Args.Style(&MwhUi::SpinStyle()).Font(MwhUi::Font(9.f))
			// (as the Creator's boxes write it: one decimal at least, at the box's left: SNumericEntryBox's own defaults)
			.MinFractionalDigits(FMath::Min(Digits, 1)).MaxFractionalDigits(Digits)
			.Justification(ETextJustify::Left)
			.ClearKeyboardFocusOnCommit_Static(&MwhUi::ClearFocusOnEnter)
			.Value_Lambda([Edit]() { return Edit->Value.Get(); })
			.OnBeginSliderMovement_Lambda([Edit]() { Edit->SliderBegin(); })
			.OnValueChanged_Lambda([Edit](float V) { Edit->Changed(V); })
			.OnValueCommitted_Lambda([Edit](float V, ETextCommit::Type Commit) { Edit->Committed(V, Commit); })
			.OnEndSliderMovement_Lambda([Edit](float) { Edit->SliderEnd(); });
		Edit->Digits = Digits;
		Edit->Min = Args._MinValue;
		Edit->Max = Args._MaxValue;
		const TSharedRef<SMwhSpinBox> Spin = SArgumentNew(Args, SMwhSpinBox);
		Spin->Edit = Edit;
		return Spin;
	}

	/** A range's end as the engine's spin box takes it */
	TAttribute<TOptional<float>> SpinLimit(const TAttribute<float>& Limit)
	{
		return Derived<TOptional<float>>(Limit, [](float End) { return TOptional<float>(End); });
	}

	/** The widget in an SMwhTip when it has a tooltip */
	TSharedRef<SWidget> WithTip(const TSharedRef<SWidget>& Widget, const FText& Tip)
	{
		return Tip.IsEmpty() ? Widget : StaticCastSharedRef<SWidget>(SNew(SMwhTip).Tip(Tip)[Widget]);
	}
}

void SMwhSlider::Construct(const FArguments& InArgs)
{
	ValueText = InArgs._ValueText;
	const int32 Digits = FMath::Max(0, InArgs._Decimals);
	const TAttribute<bool> Highlight = InArgs._Highlight;
	const TAttribute<TOptional<float>> DefaultValue = InArgs._DefaultValue;
	const TSharedRef<FSpinEdit> Edit = MakeShared<FSpinEdit>(InArgs._OnBegin, InArgs._OnChanged, InArgs._OnCommitted, InArgs._Value);
	const TAttribute<TOptional<float>> Min = SpinLimit(InArgs._Min);
	const TAttribute<TOptional<float>> Max = SpinLimit(InArgs._Max);
	const TAttribute<TOptional<float>> NoLimit = TAttribute<TOptional<float>>(TOptional<float>());
	const TSharedRef<SWidget> Spin = MakeSpin(Edit, Digits, SSpinBox<float>::FArguments()
		.MinValue(InArgs._TypedPastRange ? NoLimit : Min).MaxValue(InArgs._TypedPastRange ? NoLimit : Max).MinSliderValue(Min).MaxSliderValue(Max)
		.Delta(Digits == 0 ? 1.f : 0.f)
		.OnGetDisplayValue_Lambda([this](float) { return GetDisplayText(); }));

	// (the share of the row the label gets: an attribute, so that a row can give its box more room while its text is long)
	auto LabelShare = [](float Fraction) { return FMath::Clamp(Fraction, 0.1f, 0.8f); };
	const bool bResetRoom = InArgs._ResetRoom;
	TSharedRef<SWidget> Row =
		SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(Derived<float>(InArgs._LabelFraction, LabelShare)).VAlign(VAlign_Center).Padding(2.f, 0.f, 6.f, 0.f)
		[
			// (the whole name: a long one, "Front Interscye Length", goes on a second line)
			SNew(STextBlock).Text(InArgs._Label).Font(MwhUi::Font(9.f)).AutoWrapText(true)
			.ColorAndOpacity_Lambda([Highlight]() { return FSlateColor(Highlight.Get(false) ? MwhUi::AccentBlue : MwhUi::Ink); })
		]
		+ SHorizontalBox::Slot().FillWidth(Derived<float>(InArgs._LabelFraction, [LabelShare](float Fraction) { return 1.f - LabelShare(Fraction); }))
		.VAlign(VAlign_Center)
		[
			Spin
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(3.f, 0.f, 0.f, 0.f)
		[
			SNew(SBox).WidthOverride(22.f).HeightOverride(22.f)
			.Visibility_Lambda([Edit, DefaultValue, bResetRoom]()
				{
					const TOptional<float> Default = DefaultValue.IsSet() ? DefaultValue.Get() : TOptional<float>();
					// (a slider with no default has no arrow: its room stays, as in the Creator's rows, or goes to the box)
					if (!Default.IsSet())
					{
						return bResetRoom ? EVisibility::Hidden : EVisibility::Collapsed;
					}
					return !FMath::IsNearlyEqual(Default.GetValue(), Edit->Value.Get(), 0.001f) ? EVisibility::Visible : EVisibility::Hidden;
				})
			[
				SNew(SMwhTip).Tip(NSLOCTEXT("MwhCreatorWidgets", "ResetValueTip", "Reset to the default value"))
				[
					SNew(SMwhResetArrow).OnClicked_Lambda([Edit, DefaultValue, OnReset = InArgs._OnReset]()
						{
							const TOptional<float> Default = DefaultValue.IsSet() ? DefaultValue.Get() : TOptional<float>();
							if (OnReset.IsBound())
							{
								OnReset.Execute();
							}
							else if (Default.IsSet())
							{
								Edit->Begin();
								Edit->OnChanged.ExecuteIfBound(Default.GetValue());
								Edit->End();
							}
						})
				]
			]
		];
	ChildSlot
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()
			[
				// (24 high, more for a name on two lines)
				SNew(SBox).MinDesiredHeight(24.f).Padding(FMargin(0.f, 1.f))
				[
					WithTip(Row, InArgs._Tip)
				]
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				InArgs._Separator ? MwhUi::Separator() : SNullWidget::NullWidget
			]
		];
}

TOptional<FText> SMwhSlider::GetDisplayText() const
{
	if (!ValueText.IsSet())
	{
		return TOptional<FText>();
	}
	const FString& Text = ValueText.Get();
	if (Text.IsEmpty())
	{
		return TOptional<FText>();
	}
	// (the text is made again only when it changes: the spin box asks for it each frame)
	if (!Text.Equals(ShownString, ESearchCase::CaseSensitive) || ShownText.IsEmpty())
	{
		ShownString = Text;
		ShownText = FText::FromString(Text);
	}
	return ShownText;
}

void SMwhNumberBox::Construct(const FArguments& InArgs)
{
	const TSharedRef<FSpinEdit> Edit = MakeShared<FSpinEdit>(InArgs._OnBegin, InArgs._OnChanged, InArgs._OnCommitted, InArgs._Value);
	const TAttribute<TOptional<float>> Min = SpinLimit(InArgs._Min);
	const TAttribute<TOptional<float>> Max = SpinLimit(InArgs._Max);
	SSpinBox<float>::FArguments Args;
	Args.MinValue(Min).MaxValue(Max).MinSliderValue(Min).MaxSliderValue(Max).Delta(InArgs._Delta).SliderExponent(InArgs._SliderExponent);
	if (!InArgs._MaxText.IsEmpty())
	{
		Args.OnGetDisplayValue_Lambda([Most = InArgs._Max, Text = InArgs._MaxText](float V) { return V >= Most.Get() ? TOptional<FText>(Text) : TOptional<FText>(); });
	}
	const TSharedRef<SWidget> Spin = MakeSpin(Edit, FMath::Max(0, InArgs._Decimals), Args);
	ChildSlot
		[
			SNew(SBox).WidthOverride(InArgs._Width).HeightOverride(24.f).Padding(FMargin(0.f, 1.f))
			[
				WithTip(Spin, InArgs._Tip)
			]
		];
}

// -------------------------------------------------------------------------------------------------------------------
// Check box

namespace
{
	/** The check box's square (16 px): the input grey with its outline, or the primary colour with a white tick when on */
	class SMwhCheckMark : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SMwhCheckMark) {}
			SLATE_ATTRIBUTE(bool, Checked)
			SLATE_ATTRIBUTE(bool, Enabled)
			SLATE_ATTRIBUTE(bool, Hot)
			SLATE_ATTRIBUTE(bool, Pressed)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			Checked = InArgs._Checked;
			Enabled = InArgs._Enabled;
			Hot = InArgs._Hot;
			Pressed = InArgs._Pressed;
		}
		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(16.0, 16.0); }
		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle& Style,
			bool bParentEnabled) const override
		{
			const bool bOn = Checked.Get(false);
			const bool bHot = Hot.Get(false);
			const float Box = 16.f;
			const FVector2f At(0.f, (float(G.GetLocalSize().Y) - Box) * 0.5f);
			const FLinearColor Fill = bOn ? (Pressed.Get(false) ? MwhUi::PrimaryPress : bHot ? MwhUi::PrimaryHover : MwhUi::Primary) : MwhUi::Input;
			const FLinearColor Edge = bOn ? Fill : (bHot ? MwhUi::Hover : MwhUi::Dropdown);
			// (a greyed check box is drawn at the engine's disabled opacity)
			const FLinearColor Tint = Style.GetColorAndOpacityTint() * FLinearColor(1.f, 1.f, 1.f, bParentEnabled && Enabled.Get(true) ? 1.f : 0.45f);
			FSlateDrawElement::MakeBox(Out, LayerId, G.ToPaintGeometry(FVector2f(Box, Box), FSlateLayoutTransform(At)), MwhUi::Rounded(), ESlateDrawEffect::None, Edge * Tint);
			FSlateDrawElement::MakeBox(Out, LayerId + 1, G.ToPaintGeometry(FVector2f(Box - 2.f, Box - 2.f), FSlateLayoutTransform(At + FVector2f(1.f, 1.f))), MwhUi::Rounded(),
				ESlateDrawEffect::None, Fill * Tint);
			if (bOn)
			{
				TArray<FVector2f> Tick = { At + FVector2f(3.5f, 8.3f), At + FVector2f(6.6f, 11.4f), At + FVector2f(12.4f, 4.8f) };
				FSlateDrawElement::MakeLines(Out, LayerId + 2, G.ToPaintGeometry(), Tick, ESlateDrawEffect::None, FLinearColor::White * Tint, true, 1.8f);
			}
			return LayerId + 3;
		}

	private:
		TAttribute<bool> Checked;
		TAttribute<bool> Enabled;
		TAttribute<bool> Hot;
		TAttribute<bool> Pressed;
	};
}

void SMwhCheck::Construct(const FArguments& InArgs)
{
	Checked = InArgs._Checked;
	Enabled = InArgs._Enabled.IsSet() ? InArgs._Enabled : TAttribute<bool>(true);
	Tip = InArgs._Tip;
	OnClicked = InArgs._OnClicked;
	// (a press holds the pointer: the release toggles it when it is over the row)
	bCaptures = true;
	// (a greyed check box still shows its tooltip, which says why: Enabled gates the click and the look, not Slate's own enabled state)
	const TSharedRef<SWidget> Mark = SNew(SMwhCheckMark).Checked(Checked).Enabled(Enabled)
		.Hot_Lambda([this]() { return IsHovered() && Enabled.Get(true); })
		.Pressed_Lambda([this]() { return bPressed; });
	const TSharedRef<SWidget> Text = SNew(STextBlock).Text(InArgs._Label).Font(MwhUi::Font(9.f)).AutoWrapText(true)
		.ColorAndOpacity_Lambda([this]() { return FSlateColor(!Enabled.Get(true) ? MwhUi::InkDim : IsHovered() ? MwhUi::ForegroundHover : MwhUi::Ink); });
	if (InArgs._BoxFirst)
	{
		ChildSlot
			[
				SNew(SBox).MinDesiredHeight(22.f)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2.f, 0.f, 8.f, 0.f)[Mark]
					+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)[Text]
				]
			];
		return;
	}
	const float LabelShare = FMath::Clamp(InArgs._LabelFraction, 0.1f, 0.8f);
	ChildSlot
		[
			SNew(SBox).MinDesiredHeight(22.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(LabelShare).VAlign(VAlign_Center).Padding(2.f, 0.f, 6.f, 0.f)[Text]
				+ SHorizontalBox::Slot().FillWidth(1.f - LabelShare).VAlign(VAlign_Center).HAlign(HAlign_Left)[Mark]
			]
		];
}

// -------------------------------------------------------------------------------------------------------------------
// 2D picker

void SMwh2DPicker::Construct(const FArguments& InArgs)
{
	Value = InArgs._Value;
	Image = InArgs._Image;
	Marker = InArgs._Marker;
	Size = InArgs._Size;
	OnBegin = InArgs._OnBegin;
	OnChanged = InArgs._OnChanged;
	OnCommitted = InArgs._OnCommitted;
}

int32 SMwh2DPicker::OnPaint(const FPaintArgs& Args, const FGeometry& G, const FSlateRect& CullingRect, FSlateWindowElementList& Out,
	int32 LayerId, const FWidgetStyle& Style, bool bParentEnabled) const
{
	const FVector2f S = FVector2f(G.GetLocalSize());
	if (UTexture2D* Texture = Image.Get())
	{
		ImageBrush.SetResourceObject(Texture);
		ImageBrush.ImageSize = FVector2D(S);
		ImageBrush.DrawAs = ESlateBrushDrawType::Image;
		FSlateDrawElement::MakeBox(Out, LayerId, G.ToPaintGeometry(S, FSlateLayoutTransform()), &ImageBrush);
	}
	else
	{
		MwhUi::Box(Out, LayerId, G, FVector2f::ZeroVector, S, MwhUi::Row);
	}
	const FVector2f V = Value.Get();
	const FVector2f P(FMath::Clamp(V.X, 0.f, 1.f) * S.X, FMath::Clamp(V.Y, 0.f, 1.f) * S.Y);
	if (UTexture2D* Mark = Marker.IsSet() ? Marker.Get() : nullptr)
	{
		// the Creator's crosshair picture (21 x 22), its centre on the value
		MarkerBrush.SetResourceObject(Mark);
		MarkerBrush.ImageSize = FVector2D(21.0, 22.0);
		MarkerBrush.DrawAs = ESlateBrushDrawType::Image;
		FSlateDrawElement::MakeBox(Out, LayerId + 1, G.ToPaintGeometry(FVector2f(21.f, 22.f), FSlateLayoutTransform(P - FVector2f(10.5f, 11.f))), &MarkerBrush);
		return LayerId + 2;
	}
	// the marker: a dark ring around a light dot
	MwhUi::Box(Out, LayerId + 1, G, P - FVector2f(7.f), FVector2f(14.f), FLinearColor(0.f, 0.f, 0.f, 0.8f), true);
	MwhUi::Box(Out, LayerId + 2, G, P - FVector2f(4.f), FVector2f(8.f), FLinearColor::White, true);
	return LayerId + 3;
}

void SMwh2DPicker::SetFromPointer(const FGeometry& G, const FPointerEvent& Event)
{
	const FVector2D Local = G.AbsoluteToLocal(Event.GetScreenSpacePosition());
	const FVector2D S = G.GetLocalSize();
	OnChanged.ExecuteIfBound(FVector2f(float(FMath::Clamp(Local.X / FMath::Max(1.0, S.X), 0.0, 1.0)),
		float(FMath::Clamp(Local.Y / FMath::Max(1.0, S.Y), 0.0, 1.0))));
}

// -------------------------------------------------------------------------------------------------------------------
// Button

void SMwhButton::Construct(const FArguments& InArgs)
{
	OnClicked = InArgs._OnClicked;
	OnModifiedClicked = InArgs._OnModifiedClicked;
	OnDoubleClickedEvent = InArgs._OnDoubleClicked;
	OnMenuEvent = InArgs._OnMenu;
	OnDragDetectedEvent = InArgs._OnDragDetected;
	Selected = InArgs._Selected;
	Enabled = InArgs._Enabled.IsSet() ? InArgs._Enabled : TAttribute<bool>(true);
	Marked = InArgs._Marked.IsSet() ? InArgs._Marked : TAttribute<bool>(false);
	Image = InArgs._Image;
	Tip = InArgs._Tip;
	TipNow = InArgs._TipNow;
	const TAttribute<FText> Badge = InArgs._Badge;
	const TAttribute<FString> BadgeIcon = InArgs._BadgeIcon;
	const TAttribute<FLinearColor> Swatch = InArgs._Swatch;
	const bool bImage = InArgs._ImageSize.X > 0.0;
	const bool bSwatch = Swatch.IsSet();
	ImageBrush.ImageSize = InArgs._ImageSize;
	ImageBrush.DrawAs = ESlateBrushDrawType::Image;
	ImageBrush.SetUVRegion(InArgs._ImageUV);

	// (a colour alone: a colour row's block, as the engine's SColorBlock with the Creator's corners of 2 px. It fills its box; laid out as a button, with
	// room for a name under it, the colour hung 5 px out of a row of 20)
	if (bSwatch && !bImage && !InArgs._Text.IsBound() && InArgs._Text.Get(FText::GetEmpty()).IsEmpty())
	{
		static const FSlateRoundedBoxBrush BlockBrush(FLinearColor::White, 2.f);
		ChildSlot
			[
				SNew(SBox).MinDesiredWidth(InArgs._MinWidth).MinDesiredHeight(18.f)
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(1.f)
					.BorderBackgroundColor_Lambda([this]() { return FSlateColor(IsHovered() && Enabled.Get() ? MwhUi::Hover : MwhUi::Dropdown); })
					[
						SNew(SBorder).BorderImage(&BlockBrush).BorderBackgroundColor_Lambda([Swatch]() { return FSlateColor(Swatch.Get()); })
					]
				]
			];
		return;
	}

	TSharedRef<SVerticalBox> Content = SNew(SVerticalBox);
	if (bImage)
	{
		Content->AddSlot().AutoHeight().HAlign(HAlign_Center)
			[
				SNew(SBox).WidthOverride(float(InArgs._ImageSize.X)).HeightOverride(float(InArgs._ImageSize.Y))
				[
					SNew(SOverlay)
					+ SOverlay::Slot()
					[
						// (the picture, or the track grey while there is none)
						SNew(SImage).Image_Lambda([this]() -> const FSlateBrush*
							{
								static const FSlateColorBrush NoImage(MwhUi::Track);
								UTexture2D* Texture = Image.Get();
								if (!Texture)
								{
									return &NoImage;
								}
								ImageBrush.SetResourceObject(Texture);
								return &ImageBrush;
							})
					]
					+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center)
					[
						SNew(STextBlock).Font(MwhUi::Font(InArgs._FontSize * 1.6f)).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
						.Text(InArgs._ImageCaption)
						.Visibility_Lambda([this]() { return Image.Get() ? EVisibility::Collapsed : EVisibility::HitTestInvisible; })
					]
					// the Creator's state icons in a dark rounded pill at the bottom left (SMetaHumanCharacterAssetViewItem's "Extra state")
					+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Bottom).Padding(FMargin(2.f, 0.f, 0.f, 3.f))
					[
						SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(3.f, 2.f))
						.BorderBackgroundColor(FSlateColor(FLinearColor(0.f, 0.f, 0.f, 0.68f)))
						.Visibility_Lambda([BadgeIcon]() { return BadgeIcon.Get(FString()).IsEmpty() ? EVisibility::Collapsed : EVisibility::HitTestInvisible; })
						[
							// (nothing until the picture is in)
							SNew(SBox).WidthOverride(14.f).HeightOverride(14.f)
							[
								SNew(SMwhImage).Path(BadgeIcon).Size(FVector2D(14.0, 14.0))
							]
						]
					]
					+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Top).Padding(2.f)
					[
						SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(4.f, 0.f))
						.BorderBackgroundColor(FSlateColor(FLinearColor(0.f, 0.f, 0.f, 0.7f)))
						.Visibility_Lambda([Badge]() { return Badge.Get().IsEmpty() ? EVisibility::Collapsed : EVisibility::HitTestInvisible; })
						[
							SNew(STextBlock).Font(MwhUi::Font(InArgs._FontSize, true)).Text(Badge).ColorAndOpacity(FSlateColor(MwhUi::AccentBlue))
						]
					]
				]
			];
	}
	if (bSwatch)
	{
		Content->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 2.f)
			[
				SNew(SBox).HeightOverride(16.f)
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).BorderBackgroundColor_Lambda([Swatch]() { return FSlateColor(Swatch.Get()); })
				]
			];
	}
	// (a tile's name wraps under its picture: tiles keep one width)
	Content->AddSlot().AutoHeight().HAlign(bImage ? HAlign_Fill : HAlign_Center)
		[
			SNew(STextBlock).Text(InArgs._Text).Font(MwhUi::Font(InArgs._FontSize)).AutoWrapText(bImage).Justification(ETextJustify::Center)
			.ColorAndOpacity_Lambda([this]()
				{
					return FSlateColor(!Enabled.Get() ? MwhUi::InkDim : (IsHovered() || Selected.Get(false)) ? MwhUi::ForegroundHover : MwhUi::Ink);
				})
		];

	ChildSlot
		[
			SNew(SBox).MinDesiredWidth(InArgs._MinWidth)
			[
				// (a picture tile that is selected: the engine's selected-tile blue round it; a marked one, a thin light line inside that, so the two
				// states read apart and together)
				SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(2.f))
				.BorderBackgroundColor_Lambda([this, bImage]()
					{
						return FSlateColor(bImage && Selected.Get(false) ? MwhUi::Primary : FLinearColor::Transparent);
					})
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(1.f))
					.BorderBackgroundColor_Lambda([this]() { return FSlateColor(Marked.Get() ? MwhUi::ForegroundHover : FLinearColor::Transparent); })
					[
						SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(4.f, 2.f))
						.BorderBackgroundColor_Lambda([this, bImage]()
							{
								const bool bSelected = Selected.Get(false);
								const bool bHot = IsHovered() && Enabled.Get();
								if (bSelected && !bImage)
								{
									return FSlateColor(bPressed ? MwhUi::PrimaryPress : bHot ? MwhUi::PrimaryHover : MwhUi::Primary);
								}
								return FSlateColor(bPressed && bHot ? MwhUi::PrimaryPress : bHot ? MwhUi::Hover : bImage ? MwhUi::Header : MwhUi::Dropdown);
							})
						[
							Content
						]
					]
				]
			]
		];
}

FReply SMwhButton::OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event)
{
	// (a tile with a menu takes the right press, so the panel's list does not scroll by it; the menu opens on the release)
	if (OnMenuEvent.IsBound() && Event.GetEffectingButton() == EKeys::RightMouseButton && Enabled.Get())
	{
		bMenuPressed = true;
		return FReply::Handled();
	}
	// a double click found here (the web sends both presses here): the second press is the double click, not a press of its own (no click on
	// its release)
	if (OnDoubleClickedEvent.IsBound() && Event.GetEffectingButton() == EKeys::LeftMouseButton && Enabled.Get())
	{
		const double Now = FPlatformTime::Seconds();
		const FVector2f At = FVector2f(Event.GetScreenSpacePosition());
		const float Scale = FMath::Max(Geometry.Scale, 0.01f);
		if (LastPressSeconds >= 0.0 && Now - LastPressSeconds <= DoubleClickSeconds && FVector2f::Distance(At, LastPressAt) / Scale <= DoubleClickSlop)
		{
			LastPressSeconds = -1.0;
			bPressed = false;
			OnDoubleClickedEvent.Execute();
			return FReply::Handled();
		}
		LastPressSeconds = Now;
		LastPressAt = At;
	}
	const FReply Reply = SMwhClickable::OnMouseButtonDown(Geometry, Event);
	if (!Reply.IsEventHandled())
	{
		return Reply;
	}
	bModified = OnModifiedClicked.IsBound() && (Event.IsControlDown() || Event.IsShiftDown() || Event.IsCommandDown());
	// (a tile that can be dragged: Slate starts the drag once the pointer has moved a few pixels with the button down)
	return OnDragDetectedEvent.IsBound() ? FReply::Handled().DetectDrag(SharedThis(this), EKeys::LeftMouseButton) : Reply;
}

FReply SMwhButton::OnMouseButtonUp(const FGeometry& Geometry, const FPointerEvent& Event)
{
	if (OnMenuEvent.IsBound() && Event.GetEffectingButton() == EKeys::RightMouseButton)
	{
		const bool bOpen = bMenuPressed && Enabled.Get();
		bMenuPressed = false;
		if (bOpen)
		{
			OnMenuEvent.Execute(FVector2f(Event.GetScreenSpacePosition()));
		}
		return FReply::Handled();
	}
	return SMwhClickable::OnMouseButtonUp(Geometry, Event);
}

FReply SMwhButton::OnDragDetected(const FGeometry& Geometry, const FPointerEvent& Event)
{
	if (!OnDragDetectedEvent.IsBound())
	{
		return FReply::Unhandled();
	}
	// (a drag is not a click: the release lands on the drop target)
	bPressed = false;
	return OnDragDetectedEvent.Execute(Geometry, Event);
}

// -------------------------------------------------------------------------------------------------------------------
// Picture

void SMwhImage::Construct(const FArguments& InArgs)
{
	Path = InArgs._Path;
	Size = InArgs._Size;
	Tint = InArgs._Tint.IsSet() ? InArgs._Tint : TAttribute<FLinearColor>(FLinearColor::White);
	Brush.DrawAs = ESlateBrushDrawType::Image;
	Brush.ImageSize = Size;
}

int32 SMwhImage::OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle& Style, bool) const
{
	if (UTexture2D* Texture = MwhUiImages::Get(Path.Get(FString())))
	{
		Brush.SetResourceObject(Texture);
		FSlateDrawElement::MakeBox(Out, LayerId, G.ToPaintGeometry(), &Brush, ESlateDrawEffect::None, Tint.Get() * Style.GetColorAndOpacityTint());
	}
	return LayerId + 1;
}

void SMwhImageTile::Construct(const FArguments& InArgs)
{
	OnClicked = InArgs._OnClicked;
	TipAttribute = InArgs._Tip;
	const TAttribute<bool> Selected = InArgs._Selected;
	static const FLinearColor Selection = FLinearColor(FColor(2, 117, 247));
	ChildSlot
		[
			SNew(SOverlay)
			+ SOverlay::Slot()
			[
				// (the selector: TileView_Selector, a frame, tinted by the state)
				SNew(SMwhImage).Path(TEXT("Common/TileView_Selector")).Size(FVector2D(InArgs._Size + 8.f, InArgs._Size + 8.f))
				.Tint_Lambda([this, Selected]() { return Selected.Get(false) ? Selection : IsHovered() ? FLinearColor(0.6f, 0.6f, 0.6f, 0.4f) : FLinearColor::Transparent; })
			]
			+ SOverlay::Slot().Padding(4.f)
			[
				SNew(SMwhImage).Path(InArgs._Image).Size(FVector2D(InArgs._Size, InArgs._Size))
			]
		];
}

void SMwhImageTile::OnMouseEnter(const FGeometry& Geometry, const FPointerEvent& Event)
{
	Tip = TipAttribute.Get(FText::GetEmpty());
	SMwhClickable::OnMouseEnter(Geometry, Event);
}

// -------------------------------------------------------------------------------------------------------------------
// Drop-down

namespace
{
	/** The drop-down's arrow: a small down chevron (the panel's font has no triangle glyph) */
	class SMwhComboArrow : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SMwhComboArrow) {}
			SLATE_ATTRIBUTE(FLinearColor, Color)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs) { Color = InArgs._Color; }
		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(12.0, 12.0); }
		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle& Style, bool) const override
		{
			const FVector2f C = FVector2f(G.GetLocalSize()) * 0.5f;
			TArray<FVector2f> Chevron = { C + FVector2f(-3.5f, -1.5f), C + FVector2f(0.f, 2.f), C + FVector2f(3.5f, -1.5f) };
			FSlateDrawElement::MakeLines(Out, LayerId, G.ToPaintGeometry(), Chevron, ESlateDrawEffect::None, Color.Get(MwhUi::Foreground) * Style.GetColorAndOpacityTint(), true, 1.4f);
			return LayerId + 1;
		}

	private:
		TAttribute<FLinearColor> Color;
	};

	/** An open drop-down list's frame: it has the keyboard while the list is open, so a click anywhere else closes the list (Slate closes a menu that
	 *  loses the keyboard) and Esc does (only the list: a colour popup it is in stays) */
	class SMwhComboList : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SMwhComboList) {}
			SLATE_DEFAULT_SLOT(FArguments, Content)
			SLATE_EVENT(FSimpleDelegate, OnEscape)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnEscape = InArgs._OnEscape;
			ChildSlot[InArgs._Content.Widget];
		}
		virtual bool SupportsKeyboardFocus() const override { return true; }
		virtual FReply OnKeyDown(const FGeometry&, const FKeyEvent& Event) override
		{
			if (Event.GetKey() != EKeys::Escape)
			{
				return FReply::Unhandled();
			}
			OnEscape.ExecuteIfBound();
			return FReply::Handled();
		}
		virtual FReply OnMouseButtonDown(const FGeometry&, const FPointerEvent&) override
		{
			// (the list's thin edge: neither a pick nor a click on the drop-down under it)
			return FReply::Handled();
		}

	private:
		FSimpleDelegate OnEscape;
	};

	/** One item of an open drop-down list or of a tile's menu: its name, the hover light, the picked one in the primary colour, a greyed one dim */
	class SMwhComboRow : public SMwhClickable
	{
	public:
		SLATE_BEGIN_ARGS(SMwhComboRow) {}
			SLATE_ARGUMENT(FText, Label)
			SLATE_ATTRIBUTE(bool, Selected)
			SLATE_ATTRIBUTE(bool, Enabled)
			SLATE_EVENT(FSimpleDelegate, OnClicked)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnClicked = InArgs._OnClicked;
			Enabled = InArgs._Enabled;
			const TAttribute<bool> Selected = InArgs._Selected;
			ChildSlot
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(8.f, 3.f))
					.BorderBackgroundColor_Lambda([this, Selected]() { return FSlateColor(IsHovered() && CanPress() ? MwhUi::Hover : Selected.Get(false) ? MwhUi::Primary : FLinearColor::Transparent); })
					[
						SNew(STextBlock).Text(InArgs._Label).Font(MwhUi::Font(9.f))
						.ColorAndOpacity_Lambda([this, Selected]() { return FSlateColor(!CanPress() ? MwhUi::InkDim : IsHovered() || Selected.Get(false) ? MwhUi::ForegroundHover : MwhUi::Ink); })
					]
				];
		}

	protected:
		virtual bool CanPress() const override { return Enabled.Get(true); }

	private:
		TAttribute<bool> Enabled;
	};
}

void SMwhCombo::Construct(const FArguments& InArgs)
{
	Items = InArgs._Items;
	Selected = InArgs._Selected;
	Enabled = InArgs._Enabled.IsSet() ? InArgs._Enabled : TAttribute<bool>(true);
	OnPicked = InArgs._OnPicked;
	Tip = InArgs._Tip;
	SAssignNew(Anchor, SMenuAnchor)
		.Method(EPopupMethod::UseCurrentWindow)
		.Placement(MenuPlacement_ComboBox)
		.OnGetMenuContent_Lambda([this]() { return MakeList(); })
		[
			// the engine's input box: the recessed fill, an outline that lights under the pointer and while the list is open
			SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(1.f)
			.BorderBackgroundColor_Lambda([this]() { return FSlateColor(Anchor.IsValid() && Anchor->IsOpen() ? MwhUi::Primary : IsHovered() && Enabled.Get() ? MwhUi::Hover : MwhUi::Dropdown); })
			[
				SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(7.f, 2.f, 4.f, 2.f)).BorderBackgroundColor(FSlateColor(MwhUi::Input))
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
					[
						SNew(STextBlock).Font(MwhUi::Font(9.f))
						.Text_Lambda([this]() { const int32 Index = Selected.Get(INDEX_NONE); return Items.IsValidIndex(Index) ? Items[Index] : FText::GetEmpty(); })
						.ColorAndOpacity_Lambda([this]() { return FSlateColor(!Enabled.Get() ? MwhUi::InkDim : IsHovered() ? MwhUi::ForegroundHover : MwhUi::Ink); })
					]
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(4.f, 0.f, 0.f, 0.f)
					[
						SNew(SMwhComboArrow).Color_Lambda([this]() { return Enabled.Get() ? MwhUi::Foreground : MwhUi::InkDim; })
					]
				]
			]
		];
	ChildSlot
		[
			SNew(SBox).MinDesiredWidth(InArgs._MinWidth).HeightOverride(22.f)
			[
				Anchor.ToSharedRef()
			]
		];
}

TSharedRef<SWidget> SMwhCombo::MakeList()
{
	TSharedRef<SVerticalBox> List = SNew(SVerticalBox);
	for (int32 Index = 0; Index < Items.Num(); ++Index)
	{
		List->AddSlot().AutoHeight()
			[
				SNew(SMwhComboRow).Label(Items[Index])
				.Selected_Lambda([this, Index]() { return Selected.Get(INDEX_NONE) == Index; })
				.OnClicked_Lambda([this, Index]()
					{
						if (Anchor.IsValid())
						{
							Anchor->SetIsOpen(false);
						}
						MwhUi::ReturnKeysToViewport();
						OnPicked.ExecuteIfBound(Index);
					})
			];
	}
	return SNew(SMwhComboList)
		.OnEscape_Lambda([this]()
			{
				if (Anchor.IsValid())
				{
					Anchor->SetIsOpen(false);
				}
				MwhUi::ReturnKeysToViewport();
			})
		[
			SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(1.f).BorderBackgroundColor(FSlateColor(MwhUi::DropdownOutline))
			[
				SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(2.f, 3.f)).BorderBackgroundColor(FSlateColor(MwhUi::Header))
				[
					List
				]
			]
		];
}

FReply SMwhCombo::OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event)
{
	bOpenAtPress = Anchor.IsValid() && Anchor->IsOpen();
	return SMwhClickable::OnMouseButtonDown(Geometry, Event);
}

void SMwhCombo::Click()
{
	if (Anchor.IsValid())
	{
		Anchor->SetIsOpen(!bOpenAtPress, /*bFocusMenu*/ !bOpenAtPress);
	}
}

namespace MwhUi
{
	void OpenMenu(const TSharedRef<SWidget>& Owner, const FVector2f& At, const TArray<FMenuItem>& Items)
	{
		if (!FSlateApplication::IsInitialized() || Items.IsEmpty())
		{
			return;
		}
		auto Close = []()
		{
			FSlateApplication::Get().DismissAllMenus();
			ReturnKeysToViewport();
		};
		TSharedRef<SVerticalBox> List = SNew(SVerticalBox);
		for (const FMenuItem& Item : Items)
		{
			List->AddSlot().AutoHeight()
				[
					SNew(SMwhComboRow).Label(Item.Label).Enabled(Item.Enabled)
					.OnClicked_Lambda([Close, OnPicked = Item.OnPicked]()
						{
							Close();
							OnPicked.ExecuteIfBound();
						})
				];
		}
		// (a pushed menu hangs in the window itself, outside the game viewport's scale, which is 2 at 4K: it takes the scale its owner is drawn at)
		const TSharedPtr<SWindow> Window = FSlateApplication::Get().FindWidgetWindow(Owner);
		const float WindowScale = FSlateApplication::Get().GetApplicationScale() * (Window.IsValid() ? Window->GetDPIScaleFactor() : 1.f);
		const float OwnerScale = Owner->GetTickSpaceGeometry().GetAccumulatedLayoutTransform().GetScale();
		// (the frame takes the keyboard while the menu is open: Slate closes a menu that loses it, so a click anywhere else closes this one)
		const TSharedRef<SWidget> Frame = SNew(SMwhComboList)
			.OnEscape_Lambda(Close)
			[
				SNew(SDPIScaler).DPIScale(OwnerScale / FMath::Max(WindowScale, 0.01f))
				[
					SNew(SBorder).BorderImage(Rounded()).Padding(1.f).BorderBackgroundColor(FSlateColor(DropdownOutline))
					[
						SNew(SBorder).BorderImage(Rounded()).Padding(FMargin(2.f, 3.f)).BorderBackgroundColor(FSlateColor(Header))
						[
							List
						]
					]
				]
			];
		FSlateApplication::Get().PushMenu(Owner, FWidgetPath(), Frame, At, FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu), /*bFocusImmediately*/ true,
			FVector2f::ZeroVector, TOptional<EPopupMethod>(EPopupMethod::UseCurrentWindow));
	}

	TSharedRef<SWidget> ResetButton(TFunction<bool()> Differs, FSimpleDelegate OnClicked)
	{
		return SNew(SBox).WidthOverride(22.f).HeightOverride(22.f)
			.Visibility_Lambda([Differs]() { return Differs && Differs() ? EVisibility::Visible : EVisibility::Hidden; })
			[
				SNew(SMwhTip).Tip(NSLOCTEXT("MwhCreatorWidgets", "ResetValueTip", "Reset to the default value"))
				[
					SNew(SMwhResetArrow).OnClicked(OnClicked)
				]
			];
	}

	TSharedRef<SWidget> Separator(const FLinearColor& Color)
	{
		return SNew(SBox).HeightOverride(1.f)
			[
				SNew(SBorder).BorderImage(Solid()).Padding(0.f).BorderBackgroundColor(FSlateColor(Color))
			];
	}

	// (linear greys, as SMetaHumanCharacterEditorToolPanel sets them: the top level's label 0.03 and body 0.02, the middle level's 0.02 and 0.015)
	const FLinearColor SectionLabel(0.03f, 0.03f, 0.03f, 1.f);
	const FLinearColor SectionBody(0.02f, 0.02f, 0.02f, 1.f);
	const FLinearColor SubSectionLabel(0.02f, 0.02f, 0.02f, 1.f);
	const FLinearColor SubSectionBody(0.015f, 0.015f, 0.015f, 1.f);

	TSharedPtr<FMwhPresetDragDrop> PresetDrag()
	{
		if (!FSlateApplication::IsInitialized() || !FSlateApplication::Get().IsDragDropping())
		{
			return nullptr;
		}
		const TSharedPtr<FDragDropOperation> Operation = FSlateApplication::Get().GetDragDroppingContent();
		return Operation.IsValid() && Operation->IsOfType<FMwhPresetDragDrop>() ? StaticCastSharedPtr<FMwhPresetDragDrop>(Operation) : nullptr;
	}
}
