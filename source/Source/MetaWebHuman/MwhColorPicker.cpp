#include "MwhColorPicker.h"

#include "Brushes/SlateColorBrush.h"
#include "Engine/Texture2D.h"
#include "MwhCreatorWidgets.h"
#include "MwhPage.h"
#include "MwhUiImages.h"
#include "Rendering/DrawElements.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SMenuAnchor.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SWrapBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "MwhColorPicker"

namespace
{
	float FromSrgb(float S)
	{
		S = FMath::Clamp(S, 0.f, 1.f);
		return S <= 0.04045f ? S / 12.92f : FMath::Pow((S + 0.055f) / 1.055f, 2.4f);
	}

	/** The engine picker's settings that outlive one picker (it keeps them in the editor's ini; here while the page is open) */
	bool GSrgbPreview = true;
	bool GHexLinear = false;
	bool GThemesShown = true;
	/** The spectrum in place of the wheel and its two sliders (the engine's CurrentMode) */
	bool GSpectrum = false;

	/** A colour as the preview blocks show it: as is with sRGB Preview, else its linear values shown uncorrected (the engine's "uncorrected
	 *  linear colors": each channel's value read as an sRGB one) */
	FLinearColor Preview(const FLinearColor& Linear, bool bSrgb)
	{
		return bSrgb ? FLinearColor(Linear.R, Linear.G, Linear.B, 1.f)
			: FLinearColor(FromSrgb(Linear.R), FromSrgb(Linear.G), FromSrgb(Linear.B), 1.f);
	}

	/** The hue and saturation wheel at full value, made once (sRGB bytes; the edge is anti-aliased by alpha) */
	UTexture2D* WheelTexture()
	{
		static TWeakObjectPtr<UTexture2D> Cached;
		if (Cached.IsValid())
		{
			return Cached.Get();
		}
		constexpr int32 Size = 192;
		UTexture2D* Texture = UTexture2D::CreateTransient(Size, Size, PF_B8G8R8A8);
		if (!Texture || !Texture->GetPlatformData() || Texture->GetPlatformData()->Mips.Num() == 0)
		{
			return nullptr;
		}
		Texture->AddToRoot();
		Texture->SRGB = true;
		Texture->Filter = TF_Bilinear;
		Texture->NeverStream = true;
		FTexture2DMipMap& Mip = Texture->GetPlatformData()->Mips[0];
		uint8* Data = static_cast<uint8*>(Mip.BulkData.Lock(LOCK_READ_WRITE));
		const float Half = Size * 0.5f;
		for (int32 Y = 0; Y < Size; ++Y)
		{
			for (int32 X = 0; X < Size; ++X)
			{
				const float Dx = (X + 0.5f - Half) / Half, Dy = (Y + 0.5f - Half) / Half;
				const float R = FMath::Sqrt(Dx * Dx + Dy * Dy);
				// (the engine's wheel, SColorWheel: the hue goes round clockwise from the right, red, yellow below it, cyan on the left)
				float Hue = FMath::RadiansToDegrees(FMath::Atan2(Dy, Dx));
				Hue = Hue < 0.f ? Hue + 360.f : Hue;
				const FLinearColor Rgb = FLinearColor(Hue, FMath::Min(R, 1.f), 1.f).HSVToLinearRGB();
				uint8* Pixel = Data + (Y * Size + X) * 4;
				Pixel[0] = uint8(FMath::Clamp(Rgb.B, 0.f, 1.f) * 255.f + 0.5f);
				Pixel[1] = uint8(FMath::Clamp(Rgb.G, 0.f, 1.f) * 255.f + 0.5f);
				Pixel[2] = uint8(FMath::Clamp(Rgb.R, 0.f, 1.f) * 255.f + 0.5f);
				Pixel[3] = uint8(FMath::Clamp((1.f - R) * Half, 0.f, 1.f) * 255.f + 0.5f);
			}
		}
		Mip.BulkData.Unlock();
		Texture->UpdateResource();
		Cached = Texture;
		return Texture;
	}
}

namespace
{
	/** The spectrum, made once: the hue from left to right; from the top to the middle the saturation from 0 to 1 at full value, from there down the value
	 *  from 1 to 0 */
	UTexture2D* SpectrumTexture()
	{
		static TWeakObjectPtr<UTexture2D> Cached;
		if (Cached.IsValid())
		{
			return Cached.Get();
		}
		constexpr int32 Wide = 192, High = 128;
		UTexture2D* Texture = UTexture2D::CreateTransient(Wide, High, PF_B8G8R8A8);
		if (!Texture || !Texture->GetPlatformData() || Texture->GetPlatformData()->Mips.Num() == 0)
		{
			return nullptr;
		}
		Texture->AddToRoot();
		Texture->SRGB = true;
		Texture->Filter = TF_Bilinear;
		Texture->NeverStream = true;
		FTexture2DMipMap& Mip = Texture->GetPlatformData()->Mips[0];
		uint8* Data = static_cast<uint8*>(Mip.BulkData.Lock(LOCK_READ_WRITE));
		for (int32 Y = 0; Y < High; ++Y)
		{
			const float Down = 2.f * (float(Y) + 0.5f) / float(High);
			for (int32 X = 0; X < Wide; ++X)
			{
				const float Hue = 360.f * (float(X) + 0.5f) / float(Wide);
				const FLinearColor Rgb = FLinearColor(Hue, FMath::Min(Down, 1.f), FMath::Min(2.f - Down, 1.f)).HSVToLinearRGB();
				uint8* Pixel = Data + (Y * Wide + X) * 4;
				Pixel[0] = uint8(FMath::Clamp(Rgb.B, 0.f, 1.f) * 255.f + 0.5f);
				Pixel[1] = uint8(FMath::Clamp(Rgb.G, 0.f, 1.f) * 255.f + 0.5f);
				Pixel[2] = uint8(FMath::Clamp(Rgb.R, 0.f, 1.f) * 255.f + 0.5f);
				Pixel[3] = 255;
			}
		}
		Mip.BulkData.Unlock();
		Texture->UpdateResource();
		Cached = Texture;
		return Texture;
	}
}

/** The spectrum (the engine's SColorSpectrum), as high as the wheel and as wide as the wheel with its sliders; the dot shows a colour that is on it (its
 *  saturation or its value at 1) */
class SMwhColorSpectrum : public SMwhDragLeaf
{
public:
	SLATE_BEGIN_ARGS(SMwhColorSpectrum) {}
		SLATE_ATTRIBUTE(FVector3f, Hsv)
		SLATE_EVENT(FSimpleDelegate, OnBegin)
		SLATE_EVENT(TDelegate<void(FVector3f)>, OnChanged)
		SLATE_EVENT(FSimpleDelegate, OnCommitted)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		Hsv = InArgs._Hsv;
		OnBegin = InArgs._OnBegin;
		OnChanged = InArgs._OnChanged;
		OnCommitted = InArgs._OnCommitted;
	}

	virtual int32 OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle&, bool) const override
	{
		const FVector2f S = FVector2f(G.GetLocalSize());
		if (UTexture2D* Texture = SpectrumTexture())
		{
			Brush.SetResourceObject(Texture);
			Brush.ImageSize = FVector2D(S);
			Brush.DrawAs = ESlateBrushDrawType::Image;
			FSlateDrawElement::MakeBox(Out, LayerId, G.ToPaintGeometry(S, FSlateLayoutTransform()), &Brush);
		}
		const FVector3f V = Hsv.Get();
		if (V.Y < 0.999f && V.Z < 0.999f)
		{
			return LayerId + 1;
		}
		const float Down = V.Z >= 0.999f ? 0.5f * FMath::Clamp(V.Y, 0.f, 1.f) : 1.f - 0.5f * FMath::Clamp(V.Z, 0.f, 1.f);
		const FVector2f P(FMath::Clamp(V.X / 360.f, 0.f, 1.f) * S.X, Down * S.Y);
		TArray<FVector2f> Circle;
		Circle.Reserve(29);
		for (int32 K = 0; K <= 28; ++K)
		{
			const float A = UE_TWO_PI * float(K) / 28.f;
			Circle.Add(P + FVector2f(FMath::Cos(A), FMath::Sin(A)) * 6.5f);
		}
		FSlateDrawElement::MakeLines(Out, LayerId + 1, G.ToPaintGeometry(), Circle, ESlateDrawEffect::None, FLinearColor::Black, true, 3.5f);
		FSlateDrawElement::MakeLines(Out, LayerId + 2, G.ToPaintGeometry(), MoveTemp(Circle), ESlateDrawEffect::None, FLinearColor::White, true, 1.5f);
		return LayerId + 3;
	}
	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(168.0, 128.0); }

private:
	virtual void SetFromPointer(const FGeometry& G, const FPointerEvent& E) override
	{
		const FVector2D Local = G.AbsoluteToLocal(E.GetScreenSpacePosition());
		const float Across = float(FMath::Clamp(Local.X / FMath::Max(1.0, G.GetLocalSize().X), 0.0, 1.0));
		const float Down = 2.f * float(FMath::Clamp(Local.Y / FMath::Max(1.0, G.GetLocalSize().Y), 0.0, 1.0));
		OnChanged.ExecuteIfBound(FVector3f(FMath::Min(360.f * Across, 359.9f), FMath::Min(Down, 1.f), FMath::Min(2.f - Down, 1.f)));
	}
	TAttribute<FVector3f> Hsv;
	TDelegate<void(FVector3f)> OnChanged;
	mutable FSlateBrush Brush;
};

/** The wheel: hue round, saturation out from the middle, drawn at the colour's value; the dot shows where the colour is */
class SMwhColorWheel : public SMwhDragLeaf
{
public:
	SLATE_BEGIN_ARGS(SMwhColorWheel) {}
		SLATE_ATTRIBUTE(FVector3f, Hsv)
		SLATE_EVENT(FSimpleDelegate, OnBegin)
		SLATE_EVENT(TDelegate<void(float, float)>, OnChanged)
		SLATE_EVENT(FSimpleDelegate, OnCommitted)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		Hsv = InArgs._Hsv;
		OnBegin = InArgs._OnBegin;
		OnChanged = InArgs._OnChanged;
		OnCommitted = InArgs._OnCommitted;
	}

	virtual int32 OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle&, bool) const override
	{
		const FVector2f S = FVector2f(G.GetLocalSize());
		const FVector3f V = Hsv.Get();
		if (UTexture2D* Texture = WheelTexture())
		{
			Brush.SetResourceObject(Texture);
			Brush.ImageSize = FVector2D(S);
			Brush.DrawAs = ESlateBrushDrawType::Image;
			// (the value is the linear colour's: the wheel is tinted by it)
			const float Dim = FMath::Clamp(V.Z, 0.f, 1.f);
			FSlateDrawElement::MakeBox(Out, LayerId, G.ToPaintGeometry(S, FSlateLayoutTransform()), &Brush, ESlateDrawEffect::None, FLinearColor(Dim, Dim, Dim, 1.f));
		}
		const float Radius = S.X * 0.5f;
		const float Angle = FMath::DegreesToRadians(V.X);
		const FVector2f P = FVector2f(Radius, Radius) + FVector2f(FMath::Cos(Angle), FMath::Sin(Angle)) * (FMath::Clamp(V.Y, 0.f, 1.f) * Radius);
		// the dot: one circle drawn twice, black and wide under white and thin
		TArray<FVector2f> Circle;
		Circle.Reserve(29);
		for (int32 K = 0; K <= 28; ++K)
		{
			const float A = UE_TWO_PI * float(K) / 28.f;
			Circle.Add(P + FVector2f(FMath::Cos(A), FMath::Sin(A)) * 6.5f);
		}
		FSlateDrawElement::MakeLines(Out, LayerId + 1, G.ToPaintGeometry(), Circle, ESlateDrawEffect::None, FLinearColor::Black, true, 3.5f);
		FSlateDrawElement::MakeLines(Out, LayerId + 2, G.ToPaintGeometry(), MoveTemp(Circle), ESlateDrawEffect::None, FLinearColor::White, true, 1.5f);
		return LayerId + 3;
	}
	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(128.0, 128.0); }

private:
	virtual void SetFromPointer(const FGeometry& G, const FPointerEvent& E) override
	{
		const FVector2D Local = G.AbsoluteToLocal(E.GetScreenSpacePosition());
		const FVector2D Half = G.GetLocalSize() * 0.5;
		const double Dx = (Local.X - Half.X) / Half.X, Dy = (Local.Y - Half.Y) / Half.Y;
		float Hue = float(FMath::RadiansToDegrees(FMath::Atan2(Dy, Dx)));
		Hue = Hue < 0.f ? Hue + 360.f : Hue;
		OnChanged.ExecuteIfBound(Hue, float(FMath::Min(1.0, FMath::Sqrt(Dx * Dx + Dy * Dy))));
	}
	TAttribute<FVector3f> Hsv;
	TDelegate<void(float, float)> OnChanged;
	mutable FSlateBrush Brush;
};

/** The wheel's saturation and value sliders (the engine's vertical SColorSlider): the colour at 1 at the top down to 0, a white handle at the value */
class SMwhValueBar : public SMwhDragLeaf
{
public:
	SLATE_BEGIN_ARGS(SMwhValueBar) : _Saturation(false) {}
		SLATE_ATTRIBUTE(FVector3f, Hsv)
		/** The saturation slider (the colour at full saturation down to white) instead of the value slider (down to black) */
		SLATE_ARGUMENT(bool, Saturation)
		SLATE_ATTRIBUTE(bool, SrgbPreview)
		SLATE_ARGUMENT(FText, Tip)
		SLATE_EVENT(FSimpleDelegate, OnBegin)
		SLATE_EVENT(TDelegate<void(float)>, OnChanged)
		SLATE_EVENT(FSimpleDelegate, OnCommitted)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		Hsv = InArgs._Hsv;
		bSaturation = InArgs._Saturation;
		SrgbPreview = InArgs._SrgbPreview;
		Tip = InArgs._Tip;
		OnBegin = InArgs._OnBegin;
		OnChanged = InArgs._OnChanged;
		OnCommitted = InArgs._OnCommitted;
	}

	virtual int32 OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle&, bool) const override
	{
		const FVector2f S = FVector2f(G.GetLocalSize());
		const FVector3f V = Hsv.Get();
		// (SColorPicker::GetGradientStartColor / EndColor: saturation from (H, 0, 1) to (H, 1, 1), value from (H, S, 0) to (H, S, 1), linear colours)
		const FLinearColor Top = bSaturation ? FLinearColor(V.X, 1.f, 1.f).HSVToLinearRGB() : FLinearColor(V.X, V.Y, 1.f).HSVToLinearRGB();
		const FLinearColor Bottom = bSaturation ? FLinearColor(V.X, 0.f, 1.f).HSVToLinearRGB() : FLinearColor(V.X, V.Y, 0.f).HSVToLinearRGB();
		TArray<FSlateGradientStop> Stops;
		const bool bSrgb = SrgbPreview.Get(true);
		Stops.Add(FSlateGradientStop(FVector2D::ZeroVector, Preview(Top, bSrgb)));
		Stops.Add(FSlateGradientStop(FVector2D(S), Preview(Bottom, bSrgb)));
		// (Slate's gradient orientation names its bands: horizontal bands change colour from the top down)
		FSlateDrawElement::MakeGradient(Out, LayerId, G.ToPaintGeometry(), MoveTemp(Stops), Orient_Horizontal, ESlateDrawEffect::None, FVector4f(3.f, 3.f, 3.f, 3.f));
		const float Y = (1.f - FMath::Clamp(bSaturation ? V.Y : V.Z, 0.f, 1.f)) * S.Y;
		FSlateDrawElement::MakeBox(Out, LayerId + 1, G.ToPaintGeometry(FVector2f(S.X + 4.f, 4.f), FSlateLayoutTransform(FVector2f(-2.f, Y - 2.f))),
			MwhUi::RoundedOutline(FLinearColor::White, FLinearColor::Black, 2.f, 1.f), ESlateDrawEffect::None, FLinearColor::White);
		return LayerId + 2;
	}
	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(12.0, 128.0); }
	virtual void OnMouseEnter(const FGeometry& Geometry, const FPointerEvent& Event) override
	{
		SMwhDragLeaf::OnMouseEnter(Geometry, Event);
		MwhUi::EnterTip(Tip, Event);
	}
	virtual void OnMouseLeave(const FPointerEvent& Event) override
	{
		SMwhDragLeaf::OnMouseLeave(Event);
		MwhUi::ClearTip(Tip);
	}

private:
	virtual void SetFromPointer(const FGeometry& G, const FPointerEvent& E) override
	{
		const FVector2D Local = G.AbsoluteToLocal(E.GetScreenSpacePosition());
		OnChanged.ExecuteIfBound(float(FMath::Clamp(1.0 - Local.Y / FMath::Max(1.0, G.GetLocalSize().Y), 0.0, 1.0)));
	}
	TAttribute<FVector3f> Hsv;
	bool bSaturation = false;
	TAttribute<bool> SrgbPreview;
	FText Tip;
	TDelegate<void(float)> OnChanged;
};

/** The gradient under a channel's number box (the engine's SColorSlider draws its channel's range under its spin box): From to To, or the hues */
class SMwhChannelStrip : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SMwhChannelStrip) : _Hues(false) {}
		SLATE_ATTRIBUTE(FLinearColor, From)
		SLATE_ATTRIBUTE(FLinearColor, To)
		/** The hue's strip: red round the hues to red again (From and To unused) */
		SLATE_ARGUMENT(bool, Hues)
		SLATE_ATTRIBUTE(bool, SrgbPreview)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		From = InArgs._From;
		To = InArgs._To;
		bHues = InArgs._Hues;
		SrgbPreview = InArgs._SrgbPreview;
	}
	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(40.0, 3.0); }
	virtual int32 OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle&, bool) const override
	{
		const int32 NumStops = bHues ? 10 : 2;
		const FVector2f S = FVector2f(G.GetLocalSize());
		const bool bSrgb = SrgbPreview.Get(true);
		TArray<FSlateGradientStop> Gradient;
		Gradient.Reserve(NumStops);
		for (int32 Index = 0; Index < NumStops; ++Index)
		{
			const FLinearColor Stop = bHues ? FLinearColor((Index % 9) * 40.f, 1.f, 1.f).HSVToLinearRGB() : Index == 0 ? From.Get() : To.Get();
			Gradient.Add(FSlateGradientStop(FVector2D(S.X * float(Index) / float(NumStops - 1), 0.0), Preview(Stop, bSrgb)));
		}
		// (vertical bands: the colour changes from left to right)
		FSlateDrawElement::MakeGradient(Out, LayerId, G.ToPaintGeometry(), MoveTemp(Gradient), Orient_Vertical, ESlateDrawEffect::None);
		return LayerId + 1;
	}

private:
	TAttribute<FLinearColor> From;
	TAttribute<FLinearColor> To;
	bool bHues = false;
	TAttribute<bool> SrgbPreview;
};

/** A recent colour's block (SThemeColorBlocksBar's SColorBlock: 14 px, rounded): its colour, a light frame under the pointer, a click takes it */
class SMwhRecentBlock : public SMwhClickable
{
public:
	SLATE_BEGIN_ARGS(SMwhRecentBlock) {}
		SLATE_ARGUMENT(FLinearColor, Color)
		SLATE_ATTRIBUTE(bool, SrgbPreview)
		SLATE_EVENT(FSimpleDelegate, OnClicked)
		/** A right click: takes the colour out of its set (unset: nothing) */
		SLATE_EVENT(FSimpleDelegate, OnRemoved)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		OnClicked = InArgs._OnClicked;
		OnRemoved = InArgs._OnRemoved;
		const FText Hex = FText::FromString(InArgs._Color.ToFColor(true).ToHex());
		Tip = OnRemoved.IsBound() ? FText::Format(LOCTEXT("SavedColorTip", "{0}\nClick to use it, right-click to remove it."), Hex) : Hex;
		const FLinearColor Color = InArgs._Color;
		const TAttribute<bool> SrgbPreview = InArgs._SrgbPreview;
		ChildSlot
			[
				SNew(SBox).WidthOverride(16.f).HeightOverride(16.f)
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(1.f)
					.BorderBackgroundColor_Lambda([this]() { return FSlateColor(IsHovered() ? MwhUi::ForegroundHover : FLinearColor::Transparent); })
					[
						SNew(SBorder).BorderImage(MwhUi::Rounded()).BorderBackgroundColor_Lambda([Color, SrgbPreview]() { return FSlateColor(Preview(Color, SrgbPreview.Get(true))); })
					]
				]
			];
	}
	virtual FReply OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event) override
	{
		if (Event.GetEffectingButton() == EKeys::RightMouseButton && OnRemoved.IsBound())
		{
			// (the picker makes its blocks again in its next Tick: this one lives through its own click)
			OnRemoved.Execute();
			return FReply::Handled();
		}
		return SMwhClickable::OnMouseButtonDown(Geometry, Event);
	}

private:
	FSimpleDelegate OnRemoved;
};

/** The new or the old colour's preview block: a click puts the colour by (the engine adds it to the colour theme), a plus under the pointer says so */
class SMwhPreviewBlock : public SMwhClickable
{
public:
	SLATE_BEGIN_ARGS(SMwhPreviewBlock) {}
		SLATE_ATTRIBUTE(FLinearColor, Shown)
		SLATE_ARGUMENT(FText, Tip)
		SLATE_EVENT(FSimpleDelegate, OnClicked)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		OnClicked = InArgs._OnClicked;
		Tip = InArgs._Tip;
		const TAttribute<FLinearColor> Shown = InArgs._Shown;
		ChildSlot
			[
				SNew(SBox).HeightOverride(26.f)
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).HAlign(HAlign_Center).VAlign(VAlign_Center).Padding(0.f)
					.BorderBackgroundColor_Lambda([Shown]() { return FSlateColor(Shown.Get()); })
					[
						SNew(STextBlock).Text(FText::FromString(TEXT("+"))).Font(MwhUi::Font(13.f, true))
						.Visibility_Lambda([this]() { return IsHovered() ? EVisibility::HitTestInvisible : EVisibility::Hidden; })
						.ColorAndOpacity_Lambda([Shown]() { return FSlateColor(Shown.Get().GetLuminance() > 0.35f ? FLinearColor::Black : FLinearColor::White); })
					]
				]
			];
	}
};

bool SMwhColorPicker::IsSrgbPreview() const
{
	return OwnSrgbPreview.Get(GSrgbPreview);
}

TArray<FLinearColor>& SMwhColorPicker::Recents()
{
	static TArray<FLinearColor> List;
	return List;
}

void SMwhColorPicker::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
	RefreshRecents();
	// the browser's eyedropper answered: the colour it took becomes the picker's colour, as the engine's picker takes its eyedropper's
	// (its own question's answer: another picker on screen may have asked)
	FColor Picked = FColor::Black;
	const MwhPage::EScreenColorState Answer = ScreenRequest != 0 ? MwhPage::PollScreenColor(ScreenRequest, Picked) : MwhPage::EScreenColorState::Idle;
	if (Answer != MwhPage::EScreenColorState::Picking)
	{
		ScreenRequest = 0;
	}
	if (Answer == MwhPage::EScreenColorState::Picked)
	{
		OnBegin.ExecuteIfBound();
		bKeep = true;
		ApplySrgb(Picked.R / 255.f, Picked.G / 255.f, Picked.B / 255.f);
		OnCommitted.ExecuteIfBound();
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EYEDROPPER %02X%02X%02X"), Picked.R, Picked.G, Picked.B));
	}
}

FVector3f SMwhColorPicker::Hsv() const
{
	// (the hue and saturation are kept while the colour is grey or black: the colour holds no hue then)
	const FLinearColor Linear = Color.Get(FLinearColor::Black).LinearRGBToHSV();
	float H = Linear.R, S = Linear.G;
	if (bKeep && (S < 0.0005f || Linear.B < 0.0005f))
	{
		H = KeptHue;
		S = Linear.B < 0.0005f ? KeptSaturation : S;
	}
	else
	{
		KeptHue = H;
		KeptSaturation = S;
	}
	return FVector3f(H, S, Linear.B);
}

namespace
{
	/** Counts the changes of the recent colours and of the put-by ones, so each picker knows when to make its blocks again */
	int32 GRecentsVersion = 0;
	int32 GSavedVersion = 0;
	constexpr int32 MaxSavedColors = 32;

	FString SavedColorKey(int32 Index)
	{
		return FString::Printf(TEXT("mwh.color.%d"), Index);
	}

	/** The put-by colours changed: every picker shows them, and the browser keeps them where the visit keeps its data */
	void StoreSavedColors(const TArray<FLinearColor>& List)
	{
		++GSavedVersion;
		for (int32 Index = 0; Index < List.Num(); ++Index)
		{
			MwhPage::StoreInt(SavedColorKey(Index), int32(List[Index].ToFColor(true).DWColor()));
		}
		MwhPage::StoreInt(TEXT("mwh.color.count"), List.Num());
	}
}

TArray<FLinearColor>& SMwhColorPicker::Saved()
{
	static TArray<FLinearColor> List;
	static bool bRead = false;
	if (!bRead)
	{
		bRead = true;
		const int32 Num = FMath::Clamp(MwhPage::StoredInt(TEXT("mwh.color.count"), 0), 0, MaxSavedColors);
		for (int32 Index = 0; Index < Num; ++Index)
		{
			List.Add(FLinearColor(FColor(uint32(MwhPage::StoredInt(SavedColorKey(Index), -1)))));
		}
	}
	return List;
}

void SMwhColorPicker::SaveColor(const FLinearColor& Linear)
{
	TArray<FLinearColor>& List = Saved();
	const FColor Bytes = Linear.ToFColor(true);
	List.RemoveAll([Bytes](const FLinearColor& Other) { return Other.ToFColor(true) == Bytes; });
	List.Insert(Linear, 0);
	List.SetNum(FMath::Min(List.Num(), MaxSavedColors));
	StoreSavedColors(List);
}

void SMwhColorPicker::RemoveSaved(int32 Index)
{
	TArray<FLinearColor>& List = Saved();
	if (List.IsValidIndex(Index))
	{
		List.RemoveAt(Index);
		StoreSavedColors(List);
	}
}

void SMwhColorPicker::RefreshRecents()
{
	if (SavedBox.IsValid() && SavedShown != GSavedVersion)
	{
		SavedShown = GSavedVersion;
		SavedBox->ClearChildren();
		const TArray<FLinearColor>& List = Saved();
		for (int32 Index = 0; Index < List.Num(); ++Index)
		{
			SavedBox->AddSlot()
				[
					SNew(SMwhRecentBlock).Color(List[Index]).SrgbPreview_Lambda([this]() { return IsSrgbPreview(); })
					.OnClicked_Lambda([this, Put = List[Index]]()
						{
							OnBegin.ExecuteIfBound();
							bKeep = true;
							ApplyLinear(Put);
							OnCommitted.ExecuteIfBound();
						})
					.OnRemoved_Lambda([Index]() { RemoveSaved(Index); })
				];
		}
	}
	if (!RecentBox.IsValid() || RecentsShown == GRecentsVersion)
	{
		return;
	}
	RecentsShown = GRecentsVersion;
	RecentBox->ClearChildren();
	for (const FLinearColor& Recent : Recents())
	{
		RecentBox->AddSlot()
			[
				SNew(SMwhRecentBlock).Color(Recent).SrgbPreview_Lambda([this]() { return IsSrgbPreview(); })
				.OnClicked_Lambda([this, Recent]()
					{
						OnBegin.ExecuteIfBound();
						bKeep = true;
						ApplyLinear(Recent);
						OnCommitted.ExecuteIfBound();
					})
			];
	}
}

void SMwhColorPicker::Construct(const FArguments& InArgs)
{
	Color = InArgs._Color;
	OwnSrgbPreview = InArgs._SrgbPreview;
	OnChanged = InArgs._OnChanged;
	OnBegin = InArgs._OnBegin;
	OnCommitted = InArgs._OnCommitted;
	OnClosed = InArgs._OnClosed;
	OldColor = Color.Get(FLinearColor::Black);
	auto IsSrgb = [this]() { return IsSrgbPreview(); };

	auto HsvOf = [this]() { return Hsv(); };
	// A channel's row (SColorPicker::MakeColorSpinBox): its letter, its number (R G B A of the linear colour 0 to 1; the hue in degrees; the
	// saturation and value 0 to 1) and its gradient under it
	enum EChannel { Red, Green, Blue, Alpha, Hue, Saturation, Value };
	auto Read = [this](EChannel Channel) -> float
	{
		const FLinearColor C = Color.Get(FLinearColor::Black);
		const FVector3f V = Hsv();
		switch (Channel)
		{
		case Red: return C.R;
		case Green: return C.G;
		case Blue: return C.B;
		case Alpha: return C.A;
		case Hue: return V.X;
		case Saturation: return V.Y;
		default: return V.Z;
		}
	};
	auto Write = [this](EChannel Channel, float NewValue)
	{
		bKeep = true;
		if (Channel <= Alpha)
		{
			FLinearColor C = Color.Get(FLinearColor::Black);
			(Channel == Red ? C.R : Channel == Green ? C.G : Channel == Blue ? C.B : C.A) = FMath::Clamp(NewValue, 0.f, 1.f);
			ApplyLinear(C);
			return;
		}
		FVector3f V = Hsv();
		(Channel == Hue ? V.X : Channel == Saturation ? V.Y : V.Z) = NewValue;
		ApplyHsv(V.X, V.Y, V.Z);
	};
	// the channel's range under its number: black to the colour's red, green or blue; the input grey to the colour (alpha); the hues; the
	// saturation and the value from 0 to 1 at the colour's other two
	auto Strip = [this, IsSrgb](EChannel Channel) -> TSharedRef<SWidget>
	{
		switch (Channel)
		{
		case Red: return SNew(SMwhChannelStrip).SrgbPreview_Lambda(IsSrgb).From(FLinearColor::Black).To(FLinearColor::Red);
		case Green: return SNew(SMwhChannelStrip).SrgbPreview_Lambda(IsSrgb).From(FLinearColor::Black).To(FLinearColor::Green);
		case Blue: return SNew(SMwhChannelStrip).SrgbPreview_Lambda(IsSrgb).From(FLinearColor::Black).To(FLinearColor::Blue);
		case Alpha: return SNew(SMwhChannelStrip).SrgbPreview_Lambda(IsSrgb).From(MwhUi::Input)
			.To_Lambda([this]() { const FLinearColor C = Color.Get(FLinearColor::Black); return FLinearColor(C.R, C.G, C.B, 1.f); });
		case Hue: return SNew(SMwhChannelStrip).SrgbPreview_Lambda(IsSrgb).Hues(true);
		case Saturation: return SNew(SMwhChannelStrip).SrgbPreview_Lambda(IsSrgb)
			.From_Lambda([this]() { return FLinearColor(Hsv().X, 0.f, 1.f).HSVToLinearRGB(); })
			.To_Lambda([this]() { return FLinearColor(Hsv().X, 1.f, 1.f).HSVToLinearRGB(); });
		default: return SNew(SMwhChannelStrip).SrgbPreview_Lambda(IsSrgb)
			.From_Lambda([this]() { const FVector3f V = Hsv(); return FLinearColor(V.X, V.Y, 0.f).HSVToLinearRGB(); })
			.To_Lambda([this]() { const FVector3f V = Hsv(); return FLinearColor(V.X, V.Y, 1.f).HSVToLinearRGB(); });
		}
	};
	auto Row = [this, Read, Write, Strip](const FText& Letter, const FText& Tip, EChannel Channel)
	{
		return StaticCastSharedRef<SWidget>(
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 4.f, 0.f)
			[
				SNew(SBox).WidthOverride(12.f)[SNew(STextBlock).Text(Letter).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink))]
			]
			+ SHorizontalBox::Slot().AutoWidth()
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SMwhNumberBox).Width(108.f).Min(0.f).Max(Channel == Hue ? 359.9f : 1.f).Decimals(Channel == Hue ? 1 : 3).Tip(Tip)
					.Value_Lambda([Read, Channel]() { return Read(Channel); })
					.OnBegin_Lambda([this]() { OnBegin.ExecuteIfBound(); })
					.OnChanged_Lambda([Write, Channel](float V) { Write(Channel, V); })
					.OnCommitted_Lambda([this]() { OnCommitted.ExecuteIfBound(); })
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(2.f, 0.f, 2.f, 3.f)
				[
					SNew(SBox).WidthOverride(104.f).HeightOverride(3.f)
					[
						Strip(Channel)
					]
				]
			]);
	};
	auto HexText = [this]() -> FText
	{
		// (SColorPicker::HandleHexBoxText: the colour's bytes with its alpha, sRGB or linear)
		return FText::FromString(Color.Get(FLinearColor::Black).ToFColor(!GHexLinear).ToHex());
	};
	static const FSlateColorBrush HexBack(MwhUi::Input);
	static const FSlateColorBrush HexBackHot(MwhUi::Hover);
	static const FTextBlockStyle HexText1 = FTextBlockStyle().SetFont(MwhUi::Font(9.f)).SetColorAndOpacity(FSlateColor(MwhUi::Ink));
	static const FEditableTextBoxStyle HexStyle = FEditableTextBoxStyle().SetTextStyle(HexText1).SetFont(MwhUi::Font(9.f))
		.SetBackgroundImageNormal(HexBack).SetBackgroundImageHovered(HexBackHot).SetBackgroundImageFocused(HexBackHot).SetBackgroundImageReadOnly(HexBack)
		.SetForegroundColor(FSlateColor(MwhUi::Ink)).SetFocusedForegroundColor(FSlateColor(MwhUi::Ink)).SetBackgroundColor(FSlateColor(FLinearColor::White))
		.SetPadding(FMargin(8.f, 3.f));
	auto Block = [IsSrgb](TFunction<FLinearColor()> Get, const FText& BlockTip)
	{
		return SNew(SMwhPreviewBlock).Tip(BlockTip)
			.Shown_Lambda([Get, IsSrgb]() { return Preview(Get(), IsSrgb()); })
			.OnClicked_Lambda([Get]() { GThemesShown = true; SaveColor(Get()); });
	};
	auto WheelShown = []() { return GSpectrum ? EVisibility::Collapsed : EVisibility::Visible; };
	// the recently used colours (SThemeColorBlocksBar on the Recents theme): a click takes one
	TSharedRef<SWrapBox> RecentBlocks = SAssignNew(RecentBox, SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(3.0, 3.0));
	TSharedRef<SWrapBox> SavedBlocks = SAssignNew(SavedBox, SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(3.0, 3.0));
	RefreshRecents();

	ChildSlot
		[
			SNew(SVerticalBox)
			// the wheel with its saturation and value sliders, and the right column: new over old, sRGB Preview, the eyedropper and the themes button
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SMwhColorSpectrum).Hsv_Lambda(HsvOf)
					.Visibility_Lambda([]() { return GSpectrum ? EVisibility::Visible : EVisibility::Collapsed; })
					.OnBegin_Lambda([this]() { OnBegin.ExecuteIfBound(); })
					.OnChanged_Lambda([this](FVector3f V) { bKeep = true; ApplyHsv(V.X, V.Y, V.Z); })
					.OnCommitted_Lambda([this]() { OnCommitted.ExecuteIfBound(); })
				]
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SMwhColorWheel).Hsv_Lambda(HsvOf).Visibility_Lambda(WheelShown)
					.OnBegin_Lambda([this]() { OnBegin.ExecuteIfBound(); })
					.OnChanged_Lambda([this, HsvOf](float H, float S) { bKeep = true; ApplyHsv(H, S, HsvOf().Z); })
					.OnCommitted_Lambda([this]() { OnCommitted.ExecuteIfBound(); })
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(8.f, 0.f, 0.f, 0.f)
				[
					SNew(SMwhValueBar).Visibility_Lambda(WheelShown).Hsv_Lambda(HsvOf).SrgbPreview_Lambda(IsSrgb).Saturation(true).Tip(LOCTEXT("SaturationSliderToolTip", "Saturation"))
					.OnBegin_Lambda([this]() { OnBegin.ExecuteIfBound(); })
					.OnChanged_Lambda([this, HsvOf](float S) { bKeep = true; const FVector3f V = HsvOf(); ApplyHsv(V.X, S, V.Z); })
					.OnCommitted_Lambda([this]() { OnCommitted.ExecuteIfBound(); })
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(8.f, 0.f, 0.f, 0.f)
				[
					SNew(SMwhValueBar).Visibility_Lambda(WheelShown).Hsv_Lambda(HsvOf).SrgbPreview_Lambda(IsSrgb).Tip(LOCTEXT("ValueSliderToolTip", "Value"))
					.OnBegin_Lambda([this]() { OnBegin.ExecuteIfBound(); })
					.OnChanged_Lambda([this, HsvOf](float V) { bKeep = true; const FVector3f H = HsvOf(); ApplyHsv(H.X, H.Y, V); })
					.OnCommitted_Lambda([this]() { OnCommitted.ExecuteIfBound(); })
				]
				+ SHorizontalBox::Slot().FillWidth(1.f).Padding(12.f, 0.f, 2.f, 0.f)
				[
					SNew(SVerticalBox)
					// (MakeColorPreviewBox: the new colour on top, the old one under it)
					+ SVerticalBox::Slot().AutoHeight()
					[
						Block([this]() { return Color.Get(FLinearColor::Black); }, LOCTEXT("NewColorTip", "The new color. Click to add it to your colors below."))
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f, 0.f, 0.f)
					[
						Block([this]() { return OldColor; }, LOCTEXT("OldColorTip", "The color as it was. Click to add it to your colors below."))
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 8.f, 0.f, 0.f)
					[
						SNew(SMwhCheck).BoxFirst(true).Label(LOCTEXT("SRGBCheckboxLabel", "sRGB Preview"))
						.Tip(LOCTEXT("SRGBCheckboxToolTip", "When enabled, the preview swatch uses sRGB encoding to correct the colors for display.\nWhen disabled, the preview shows uncorrected linear colors."))
						.Checked_Lambda(IsSrgb)
						.OnClicked_Lambda([this]()
							{
								bool& bPreview = OwnSrgbPreview.IsSet() ? OwnSrgbPreview.GetValue() : GSrgbPreview;
								bPreview = !bPreview;
							})
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 8.f, 0.f, 0.f)
					[
						SNew(SHorizontalBox)
						// the engine's eyedropper button (48 x 28): the browser's own screen picker
						+ SHorizontalBox::Slot().AutoWidth()
						[
							SNew(SBox).WidthOverride(34.f).HeightOverride(26.f)
							[
								SNew(SMwhButton).ImageSize(FVector2D(16.0, 16.0)).MinWidth(34.f)
								.Tip(LOCTEXT("EyeDropperTip", "Activates the eye-dropper for selecting a colored pixel from any window."))
								.Enabled_Lambda([]() { return MwhPage::CanPickScreenColor(); })
								.Image_Lambda([]() { return MwhUiImages::Get(TEXT("Icons/EyeDropper")); })
								.OnClicked_Lambda([this]() { ScreenRequest = MwhPage::PickScreenColor(); })
							]
						]
						// the mode button: the picture of the one a click brings
						+ SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 0.f, 0.f)
						[
							SNew(SBox).WidthOverride(34.f).HeightOverride(26.f)
							[
								SNew(SMwhButton).ImageSize(FVector2D(18.0, 18.0)).MinWidth(34.f)
								.Tip(LOCTEXT("ColorModeTip", "Switch between the color wheel and the spectrum"))
								.Image_Lambda([]() { return GSpectrum ? WheelTexture() : SpectrumTexture(); })
								.OnClicked_Lambda([]() { GSpectrum = !GSpectrum; })
							]
						]
						// the colour themes button (its icon off while the themes are hidden)
						+ SHorizontalBox::Slot().AutoWidth().Padding(4.f, 0.f, 0.f, 0.f)
						[
							SNew(SBox).WidthOverride(34.f).HeightOverride(26.f)
							[
								SNew(SMwhButton).ImageSize(FVector2D(20.0, 20.0)).MinWidth(34.f)
								.Tip(LOCTEXT("ShowHideThemesButtonTooltip", "Toggle visibility of color themes"))
								.Image_Lambda([]() { return MwhUiImages::Get(GThemesShown ? TEXT("Icons/ColorThemes") : TEXT("Icons/ColorThemesOff")); })
								.OnClicked_Lambda([]() { GThemesShown = !GThemesShown; })
							]
						]
					]
				]
			]
			// R G B A, then H S V
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 12.f, 0.f, 0.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()[Row(LOCTEXT("RedSliderLabel", "R"), LOCTEXT("RedSliderToolTip", "Red"), Red)]
					+ SVerticalBox::Slot().AutoHeight()[Row(LOCTEXT("GreenSliderLabel", "G"), LOCTEXT("GreenSliderToolTip", "Green"), Green)]
					+ SVerticalBox::Slot().AutoHeight()[Row(LOCTEXT("BlueSliderLabel", "B"), LOCTEXT("BlueSliderToolTip", "Blue"), Blue)]
					+ SVerticalBox::Slot().AutoHeight()[Row(LOCTEXT("AlphaSliderLabel", "A"), LOCTEXT("AlphaSliderToolTip", "Alpha"), Alpha)]
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(14.f, 0.f, 0.f, 0.f)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()[Row(LOCTEXT("HueSliderLabel", "H"), LOCTEXT("HueSliderToolTip", "Hue"), Hue)]
					+ SVerticalBox::Slot().AutoHeight()[Row(LOCTEXT("SaturationSliderLabel", "S"), LOCTEXT("SaturationSliderToolTip", "Saturation"), Saturation)]
					+ SVerticalBox::Slot().AutoHeight()[Row(LOCTEXT("ValueSliderLabel", "V"), LOCTEXT("ValueSliderToolTip", "Value"), Value)]
				]
			]
			// the hex mode (Hex sRGB or Hex Linear) and the hex entry
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 4.f, 0.f, 0.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SMwhCombo).MinWidth(96.f)
					.Items({ LOCTEXT("HexMenuText_SRGB", "Hex sRGB"), LOCTEXT("HexMenuText_Linear", "Hex Linear") })
					.Tip(LOCTEXT("HexMenuToolTip", "Hex sRGB: the color in sRGB encoding, as web pages and image editors write it. Hex Linear: the color's linear values."))
					.Selected_Lambda([]() { return GHexLinear ? 1 : 0; })
					.OnPicked_Lambda([](int32 Item) { GHexLinear = Item == 1; })
				]
				+ SHorizontalBox::Slot().FillWidth(1.f).Padding(6.f, 0.f, 2.f, 0.f)
				[
					SNew(SEditableTextBox).Style(&HexStyle).Text_Lambda(HexText).ClearKeyboardFocusOnCommit_Static(&MwhUi::ClearFocusOnEnter)
					// (no this: a click outside a popup closes it first, and the box commits when the keyboard leaves it after that, with the picker gone)
					.OnTextCommitted_Lambda([Weak = TWeakPtr<SMwhColorPicker>(SharedThis(this)), Colour = Color, Begin = OnBegin, Change = OnChanged, Done = OnCommitted](const FText& Text, ETextCommit::Type Commit)
						{
							if (Commit != ETextCommit::OnEnter && Commit != ETextCommit::OnUserMovedFocus)
							{
								return;
							}
							if (Commit == ETextCommit::OnEnter)
							{
								MwhUi::ReturnKeysToViewport();
							}
							FString S = Text.ToString().TrimStartAndEnd();
							S.RemoveFromStart(TEXT("#"));
							bool bHex = S.Len() == 6 || S.Len() == 8;
							for (int32 Index = 0; bHex && Index < S.Len(); ++Index)
							{
								bHex = FChar::IsHexDigit(S[Index]);
							}
							if (!bHex)
							{
								return;
							}
							// (SColorPicker::HandleHexInputTextCommitted: sRGB bytes are made linear; six digits keep an opaque alpha)
							const FColor C = FColor::FromHex(S);
							FLinearColor New = GHexLinear ? FLinearColor(C.R / 255.f, C.G / 255.f, C.B / 255.f, C.A / 255.f)
								: FLinearColor(FromSrgb(C.R / 255.f), FromSrgb(C.G / 255.f), FromSrgb(C.B / 255.f), C.A / 255.f);
							// (the colour it already has: the box left after Enter, or without a change, is no edit)
							if (C == Colour.Get(FLinearColor::Black).ToFColor(!GHexLinear))
							{
								return;
							}
							Begin.ExecuteIfBound();
							if (const TSharedPtr<SMwhColorPicker> Picker = Weak.Pin())
							{
								Picker->bKeep = false;
							}
							Change.ExecuteIfBound(New);
							Done.ExecuteIfBound();
						})
				]
			]
			// the colour themes panel: the colours put by, then the recently used ones
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 10.f, 0.f, 0.f)
			[
				SNew(SBorder).BorderImage(MwhUi::Rounded()).BorderBackgroundColor(FSlateColor(MwhUi::Background)).Padding(FMargin(6.f))
				.Visibility_Lambda([]() { return GThemesShown ? EVisibility::Visible : EVisibility::Collapsed; })
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Top).Padding(0.f, 0.f, 6.f, 0.f)
					[
						SNew(SMwhImage).Path(TEXT("Icons/ColorThemes")).Size(FVector2D(16.0, 16.0))
					]
					+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
					[
						SNew(SOverlay)
						+ SOverlay::Slot()
						[
							SNew(SBox).MinDesiredHeight(16.f)[SavedBlocks]
						]
						+ SOverlay::Slot().VAlign(VAlign_Center)
						[
							SNew(STextBlock).Font(MwhUi::Font(8.5f)).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
							.Visibility_Lambda([]() { return Saved().IsEmpty() ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
							.Text(LOCTEXT("SavedEmpty", "Your colors: click the new color to add it"))
						]
					]
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 4.f, 0.f, 0.f)
			[
				SNew(SBox).Visibility_Lambda([]() { return GThemesShown ? EVisibility::Visible : EVisibility::Collapsed; })
				[
					SNew(SMwhTip).Tip(LOCTEXT("RecentsThemeToolTipText", "Recently used colors"))
					[
						SNew(SBorder).BorderImage(MwhUi::Rounded()).BorderBackgroundColor(FSlateColor(MwhUi::Background)).Padding(FMargin(6.f))
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Top).Padding(0.f, 0.f, 6.f, 0.f)
							[
								SNew(SMwhImage).Path(TEXT("Icons/Recent")).Size(FVector2D(16.0, 16.0))
							]
							+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
							[
								SNew(SBox).MinDesiredHeight(16.f)[RecentBlocks]
							]
						]
					]
				]
			]
			// OK and Cancel (the dialog buttons)
			+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right).Padding(0.f, 10.f, 2.f, 0.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SMwhButton).Text(LOCTEXT("OKButton", "OK")).FontSize(9.5f).MinWidth(72.f).OnClicked_Lambda([this]() { Ok(); })
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(6.f, 0.f, 0.f, 0.f)
				[
					SNew(SMwhButton).Text(LOCTEXT("CancelButton", "Cancel")).FontSize(9.5f).MinWidth(72.f).OnClicked_Lambda([this]() { Cancel(); })
				]
			]
		];
}

void SMwhColorPicker::ApplySrgb(float R, float G, float B)
{
	const FLinearColor Old = Color.Get(FLinearColor::Black);
	OnChanged.ExecuteIfBound(FLinearColor(FromSrgb(R), FromSrgb(G), FromSrgb(B), Old.A));
}

void SMwhColorPicker::ApplyLinear(const FLinearColor& New)
{
	OnChanged.ExecuteIfBound(New);
}

void SMwhColorPicker::ApplyHsv(float H, float S, float V)
{
	const FLinearColor Old = Color.Get(FLinearColor::Black);
	const float Hue = FMath::Fmod(H + 360.f, 360.f);
	FLinearColor New = FLinearColor(Hue, FMath::Clamp(S, 0.f, 1.f), FMath::Clamp(V, 0.f, 1.f)).HSVToLinearRGB();
	New.A = Old.A;
	KeptHue = Hue;
	KeptSaturation = FMath::Clamp(S, 0.f, 1.f);
	OnChanged.ExecuteIfBound(New);
}

void SMwhColorPicker::Ok()
{
	Keep();
	OnClosed.ExecuteIfBound();
}

void SMwhColorPicker::Cancel()
{
	Discard();
	OnClosed.ExecuteIfBound();
}

void SMwhColorPicker::Keep()
{
	// (SColorPicker::HandleOkButtonClicked: a colour that differs from the old one goes first in the recents, the oldest dropped past 46; once)
	const FLinearColor Current = Color.Get(FLinearColor::Black);
	if (Current.Equals(KeptColor, 1e-4f))
	{
		return;
	}
	KeptColor = Current;
	if (!Current.Equals(OldColor, 1e-4f))
	{
		TArray<FLinearColor>& List = Recents();
		List.RemoveAll([&Current](const FLinearColor& C) { return C.Equals(Current, 1e-3f); });
		List.Insert(Current, 0);
		if (List.Num() > 46)
		{
			List.SetNum(46);
		}
		++GRecentsVersion;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_COLOR_PICKER ok %s recents=%d"), *Current.ToFColor(true).ToHex(), List.Num()));
	}
}

void SMwhColorPicker::Discard()
{
	// (SColorPicker::DiscardColor: the old colour back, through the owner's change; a popup's owner makes the whole opening one step that
	// this takes back, an inline picker's makes it a step of its own)
	bDiscarded = true;
	if (!Color.Get(FLinearColor::Black).Equals(OldColor, 1e-6f))
	{
		OnBegin.ExecuteIfBound();
		ApplyLinear(OldColor);
		OnCommitted.ExecuteIfBound();
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_COLOR_PICKER cancel %s"), *OldColor.ToFColor(true).ToHex()));
	}
}

namespace
{
	/** The popup's frame: takes the keyboard when it opens, so Esc cancels and Enter keeps (keys a control inside it does not use come here) */
	class SMwhColorPopupFrame : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SMwhColorPopupFrame) {}
			SLATE_DEFAULT_SLOT(FArguments, Content)
			SLATE_EVENT(FSimpleDelegate, OnEscape)
			SLATE_EVENT(FSimpleDelegate, OnEnter)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnEscape = InArgs._OnEscape;
			OnEnter = InArgs._OnEnter;
			ChildSlot[InArgs._Content.Widget];
		}
		virtual bool SupportsKeyboardFocus() const override { return true; }
		virtual FReply OnKeyDown(const FGeometry& Geometry, const FKeyEvent& Event) override
		{
			if (Event.GetKey() == EKeys::Escape)
			{
				OnEscape.ExecuteIfBound();
				return FReply::Handled();
			}
			if (Event.GetKey() == EKeys::Enter)
			{
				OnEnter.ExecuteIfBound();
				return FReply::Handled();
			}
			return FReply::Unhandled();
		}
		virtual FReply OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event) override
		{
			// (a click on the frame's empty parts is the picker's: it neither falls through to the picture nor closes the picker)
			return FReply::Handled().SetUserFocus(SharedThis(this), EFocusCause::Mouse);
		}

	private:
		FSimpleDelegate OnEscape;
		FSimpleDelegate OnEnter;
	};
}

void SMwhColorPopup::Construct(const FArguments& InArgs)
{
	Color = InArgs._Color;
	Title = InArgs._Title;
	MakeContent = InArgs._MakeContent;
	OnEscape = InArgs._OnEscape;
	OnBegin = InArgs._OnBegin;
	OnChanged = InArgs._OnChanged;
	OnOpened = InArgs._OnOpened;
	OnClosed = InArgs._OnClosed;
	ChildSlot
		[
			SAssignNew(Anchor, SMenuAnchor)
			.Method(EPopupMethod::UseCurrentWindow)
			// (to the row's left: over the picture beside the panel; Slate puts it on the right when the window has no room on the left)
			.Placement(MenuPlacement_MenuLeft)
			.OnGetMenuContent_Lambda([this]() { return MakePicker(); })
			.OnMenuOpenChanged_Lambda([this](bool bOpen) { OnOpenChanged(bOpen); })
			[
				InArgs._Content.Widget
			]
		];
}

bool SMwhColorPopup::IsOpen() const
{
	return Anchor.IsValid() && Anchor->IsOpen();
}

void SMwhColorPopup::Toggle()
{
	if (!Anchor.IsValid())
	{
		return;
	}
	if (Anchor->IsOpen())
	{
		Anchor->SetIsOpen(false);
		return;
	}
	// (the press on the block that closed the picker, a click outside it, is not one that opens it again)
	if (FPlatformTime::Seconds() - ClosedAt < 0.3)
	{
		return;
	}
	Anchor->SetIsOpen(true, /*bFocusMenu*/ true);
}

void SMwhColorPopup::Close()
{
	if (Anchor.IsValid())
	{
		Anchor->SetIsOpen(false);
	}
}

TSharedRef<SWidget> SMwhColorPopup::MakePicker()
{
	TSharedPtr<SWidget> Shown;
	FSimpleDelegate Escape, Enter;
	if (MakeContent)
	{
		Shown = MakeContent();
		Escape.BindLambda([this]() { OnEscape.ExecuteIfBound(); Close(); });
		Enter.BindLambda([this]() { Close(); });
	}
	else
	{
		TSharedRef<SMwhColorPicker> NewPicker = SNew(SMwhColorPicker)
			.Color(Color)
			.OnBegin(OnBegin)
			.OnChanged(OnChanged)
			.OnClosed_Lambda([this]() { Close(); });
		NewPicker->SetOld(Color.Get(FLinearColor::Black));
		Picker = NewPicker;
		TWeakPtr<SMwhColorPicker> Weak = NewPicker;
		Escape.BindLambda([Weak]() { if (const TSharedPtr<SMwhColorPicker> P = Weak.Pin()) { P->Cancel(); } });
		Enter.BindLambda([Weak]() { if (const TSharedPtr<SMwhColorPicker> P = Weak.Pin()) { P->Ok(); } });
		Shown = NewPicker;
	}
	return SNew(SMwhColorPopupFrame)
		.OnEscape(Escape)
		.OnEnter(Enter)
		[
			// the engine's picker window: a title bar, the picker on the panel's grey (the drop-down list's outline)
			SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(1.f).BorderBackgroundColor(FSlateColor(MwhUi::DropdownOutline))
			[
				SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(10.f, 6.f, 10.f, 10.f)).BorderBackgroundColor(FSlateColor(MwhUi::Header))
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)
					[
						SNew(STextBlock).Text(Title.IsEmpty() ? LOCTEXT("PopupTitle", "Color Picker") : Title).Font(MwhUi::Font(9.5f, true)).ColorAndOpacity(FSlateColor(MwhUi::Ink))
					]
					+ SVerticalBox::Slot().AutoHeight()
					[
						Shown.ToSharedRef()
					]
				]
			]
		];
}

void SMwhColorPopup::OnOpenChanged(bool bOpen)
{
	if (bOpen)
	{
		if (!bOpenNotified)
		{
			bOpenNotified = true;
			OnOpened.ExecuteIfBound();
			MwhPage::Line(TEXT("UE_RUN MWH_COLOR_PICKER open"));
		}
		return;
	}
	ClosedAt = FPlatformTime::Seconds();
	if (!bOpenNotified)
	{
		return;
	}
	bOpenNotified = false;
	// closed by a click outside it (or the block): the colour is kept, as OK keeps it
	const TSharedPtr<SMwhColorPicker> P = Picker.Pin();
	const bool bCancelled = P.IsValid() && P->WasDiscarded();
	if (P.IsValid() && !bCancelled)
	{
		P->Keep();
	}
	Picker.Reset();
	OnClosed.ExecuteIfBound(bCancelled);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_COLOR_PICKER closed cancelled=%d"), bCancelled ? 1 : 0));
}

#undef LOCTEXT_NAMESPACE
