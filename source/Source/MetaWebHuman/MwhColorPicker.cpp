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

	/** A colour as the preview blocks show it: as is with sRGB Preview, else its linear values shown uncorrected (the engine's "uncorrected
	 *  linear colors": each channel's value read as an sRGB one) */
	FLinearColor Preview(const FLinearColor& Linear)
	{
		return GSrgbPreview ? FLinearColor(Linear.R, Linear.G, Linear.B, 1.f)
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
		SLATE_ARGUMENT(FText, Tip)
		SLATE_EVENT(FSimpleDelegate, OnBegin)
		SLATE_EVENT(TDelegate<void(float)>, OnChanged)
		SLATE_EVENT(FSimpleDelegate, OnCommitted)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		Hsv = InArgs._Hsv;
		bSaturation = InArgs._Saturation;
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
		Stops.Add(FSlateGradientStop(FVector2D::ZeroVector, Preview(Top)));
		Stops.Add(FSlateGradientStop(FVector2D(S), Preview(Bottom)));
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
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		From = InArgs._From;
		To = InArgs._To;
		bHues = InArgs._Hues;
	}
	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(40.0, 3.0); }
	virtual int32 OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle&, bool) const override
	{
		const int32 NumStops = bHues ? 10 : 2;
		const FVector2f S = FVector2f(G.GetLocalSize());
		TArray<FSlateGradientStop> Gradient;
		Gradient.Reserve(NumStops);
		for (int32 Index = 0; Index < NumStops; ++Index)
		{
			const FLinearColor Stop = bHues ? FLinearColor((Index % 9) * 40.f, 1.f, 1.f).HSVToLinearRGB() : Index == 0 ? From.Get() : To.Get();
			Gradient.Add(FSlateGradientStop(FVector2D(S.X * float(Index) / float(NumStops - 1), 0.0), Preview(Stop)));
		}
		// (vertical bands: the colour changes from left to right)
		FSlateDrawElement::MakeGradient(Out, LayerId, G.ToPaintGeometry(), MoveTemp(Gradient), Orient_Vertical, ESlateDrawEffect::None);
		return LayerId + 1;
	}

private:
	TAttribute<FLinearColor> From;
	TAttribute<FLinearColor> To;
	bool bHues = false;
};

/** A recent colour's block (SThemeColorBlocksBar's SColorBlock: 14 px, rounded): its colour, a light frame under the pointer, a click takes it */
class SMwhRecentBlock : public SMwhClickable
{
public:
	SLATE_BEGIN_ARGS(SMwhRecentBlock) {}
		SLATE_ARGUMENT(FLinearColor, Color)
		SLATE_EVENT(FSimpleDelegate, OnClicked)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		OnClicked = InArgs._OnClicked;
		Tip = FText::FromString(InArgs._Color.ToFColor(true).ToHex());
		const FLinearColor Color = InArgs._Color;
		ChildSlot
			[
				SNew(SBox).WidthOverride(16.f).HeightOverride(16.f)
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(1.f)
					.BorderBackgroundColor_Lambda([this]() { return FSlateColor(IsHovered() ? MwhUi::ForegroundHover : FLinearColor::Transparent); })
					[
						SNew(SBorder).BorderImage(MwhUi::Rounded()).BorderBackgroundColor_Lambda([Color]() { return FSlateColor(Preview(Color)); })
					]
				]
			];
	}
};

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
	FColor Picked;
	if (MwhPage::PollScreenColor(Picked) == MwhPage::EScreenColorState::Picked)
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
	/** Counts the changes of the recent colours, so each picker knows when to make its blocks again */
	int32 GRecentsVersion = 0;
}

void SMwhColorPicker::RefreshRecents()
{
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
				SNew(SMwhRecentBlock).Color(Recent)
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
	OnChanged = InArgs._OnChanged;
	OnBegin = InArgs._OnBegin;
	OnCommitted = InArgs._OnCommitted;
	OnClosed = InArgs._OnClosed;
	OldColor = Color.Get(FLinearColor::Black);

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
	auto Strip = [this](EChannel Channel) -> TSharedRef<SWidget>
	{
		switch (Channel)
		{
		case Red: return SNew(SMwhChannelStrip).From(FLinearColor::Black).To(FLinearColor::Red);
		case Green: return SNew(SMwhChannelStrip).From(FLinearColor::Black).To(FLinearColor::Green);
		case Blue: return SNew(SMwhChannelStrip).From(FLinearColor::Black).To(FLinearColor::Blue);
		case Alpha: return SNew(SMwhChannelStrip).From(MwhUi::Input)
			.To_Lambda([this]() { const FLinearColor C = Color.Get(FLinearColor::Black); return FLinearColor(C.R, C.G, C.B, 1.f); });
		case Hue: return SNew(SMwhChannelStrip).Hues(true);
		case Saturation: return SNew(SMwhChannelStrip)
			.From_Lambda([this]() { return FLinearColor(Hsv().X, 0.f, 1.f).HSVToLinearRGB(); })
			.To_Lambda([this]() { return FLinearColor(Hsv().X, 1.f, 1.f).HSVToLinearRGB(); });
		default: return SNew(SMwhChannelStrip)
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
	auto Block = [](TFunction<FLinearColor()> Get, const FText& Tip)
	{
		return SNew(SMwhTip).Tip(Tip)
			[
				SNew(SBox).HeightOverride(26.f)
				[
					SNew(SBorder).BorderImage(MwhUi::Rounded()).BorderBackgroundColor_Lambda([Get]() { return FSlateColor(Preview(Get())); })
				]
			];
	};
	// the recently used colours (SThemeColorBlocksBar on the Recents theme): a click takes one
	TSharedRef<SWrapBox> RecentBlocks = SAssignNew(RecentBox, SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(3.0, 3.0));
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
					SNew(SMwhColorWheel).Hsv_Lambda(HsvOf)
					.OnBegin_Lambda([this]() { OnBegin.ExecuteIfBound(); })
					.OnChanged_Lambda([this, HsvOf](float H, float S) { bKeep = true; ApplyHsv(H, S, HsvOf().Z); })
					.OnCommitted_Lambda([this]() { OnCommitted.ExecuteIfBound(); })
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(8.f, 0.f, 0.f, 0.f)
				[
					SNew(SMwhValueBar).Hsv_Lambda(HsvOf).Saturation(true).Tip(LOCTEXT("SaturationSliderToolTip", "Saturation"))
					.OnBegin_Lambda([this]() { OnBegin.ExecuteIfBound(); })
					.OnChanged_Lambda([this, HsvOf](float S) { bKeep = true; const FVector3f V = HsvOf(); ApplyHsv(V.X, S, V.Z); })
					.OnCommitted_Lambda([this]() { OnCommitted.ExecuteIfBound(); })
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(8.f, 0.f, 0.f, 0.f)
				[
					SNew(SMwhValueBar).Hsv_Lambda(HsvOf).Tip(LOCTEXT("ValueSliderToolTip", "Value"))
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
						Block([this]() { return Color.Get(FLinearColor::Black); }, LOCTEXT("NewColorBlockToolTip", "Preview of the currently selected color"))
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 2.f, 0.f, 0.f)
					[
						Block([this]() { return OldColor; }, LOCTEXT("OldColorBlockToolTip", "Preview of the previously selected color"))
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 8.f, 0.f, 0.f)
					[
						SNew(SMwhCheck).BoxFirst(true).Label(LOCTEXT("SRGBCheckboxLabel", "sRGB Preview"))
						.Tip(LOCTEXT("SRGBCheckboxToolTip", "When enabled, the preview swatch uses sRGB encoding to correct the colors for display.\nWhen disabled, the preview shows uncorrected linear colors."))
						.Checked_Lambda([]() { return GSrgbPreview; })
						.OnClicked_Lambda([]() { GSrgbPreview = !GSrgbPreview; })
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 8.f, 0.f, 0.f)
					[
						SNew(SHorizontalBox)
						// the engine's eyedropper button (48 x 28): the browser's own screen picker
						+ SHorizontalBox::Slot().AutoWidth()
						[
							SNew(SBox).WidthOverride(40.f).HeightOverride(26.f)
							[
								SNew(SMwhButton).ImageSize(FVector2D(16.0, 16.0)).MinWidth(40.f)
								.Tip(LOCTEXT("EyeDropperTip", "Activates the eye-dropper for selecting a colored pixel from any window."))
								.Enabled_Lambda([]() { return MwhPage::CanPickScreenColor(); })
								.Image_Lambda([]() { return MwhUiImages::Get(TEXT("Icons/EyeDropper")); })
								.OnClicked_Lambda([]() { MwhPage::PickScreenColor(); })
							]
						]
						// the colour themes button (its icon off while the themes are hidden)
						+ SHorizontalBox::Slot().AutoWidth().Padding(6.f, 0.f, 0.f, 0.f)
						[
							SNew(SBox).WidthOverride(40.f).HeightOverride(26.f)
							[
								SNew(SMwhButton).ImageSize(FVector2D(20.0, 20.0)).MinWidth(40.f)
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
					SNew(SEditableTextBox).Style(&HexStyle).Text_Lambda(HexText)
					.OnTextCommitted_Lambda([this](const FText& Text, ETextCommit::Type Commit)
						{
							if (Commit != ETextCommit::OnEnter && Commit != ETextCommit::OnUserMovedFocus)
							{
								return;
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
							OnBegin.ExecuteIfBound();
							bKeep = false;
							ApplyLinear(New);
							OnCommitted.ExecuteIfBound();
						})
				]
			]
			// the colour themes panel: the recently used colours
			+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 10.f, 0.f, 0.f)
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

TSharedRef<SWidget> SMwhColorPopup::MakePicker()
{
	TSharedRef<SMwhColorPicker> NewPicker = SNew(SMwhColorPicker)
		.Color(Color)
		.OnBegin(OnBegin)
		.OnChanged(OnChanged)
		.OnClosed_Lambda([this]() { if (Anchor.IsValid()) { Anchor->SetIsOpen(false); } });
	NewPicker->SetOld(Color.Get(FLinearColor::Black));
	Picker = NewPicker;
	TWeakPtr<SMwhColorPicker> Weak = NewPicker;
	return SNew(SMwhColorPopupFrame)
		.OnEscape_Lambda([Weak]() { if (const TSharedPtr<SMwhColorPicker> P = Weak.Pin()) { P->Cancel(); } })
		.OnEnter_Lambda([Weak]() { if (const TSharedPtr<SMwhColorPicker> P = Weak.Pin()) { P->Ok(); } })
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
						NewPicker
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
