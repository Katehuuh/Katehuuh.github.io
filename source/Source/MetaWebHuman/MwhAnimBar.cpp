#include "MwhAnimBar.h"

#include "MwhAnimTypes.h"
#include "MwhCreatorWidgets.h"
#include "MwhLiveFace.h"
#include "MwhSculptPlayerController.h"
#include "Rendering/DrawElements.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "MwhAnimBar"

namespace
{
	/** The scrub track: a thin bar of the clip's length with the Creator's near-white 2 x 20 thumb; a press or a drag sets the time (and holds it there) */
	class SMwhScrubTrack : public SMwhDragLeaf
	{
	public:
		SLATE_BEGIN_ARGS(SMwhScrubTrack) {}
			SLATE_ATTRIBUTE(float, Fraction)
			SLATE_ATTRIBUTE(bool, Enabled)
			SLATE_EVENT(TDelegate<void(float)>, OnScrub)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			Fraction = InArgs._Fraction;
			Enabled = InArgs._Enabled.IsSet() ? InArgs._Enabled : TAttribute<bool>(true);
			OnScrub = InArgs._OnScrub;
		}
		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle&, bool) const override
		{
			const FVector2f S = FVector2f(G.GetLocalSize());
			const bool bOn = Enabled.Get(true);
			// the bar: the engine's Menu.Background, black at half
			FSlateDrawElement::MakeBox(Out, LayerId, G.ToPaintGeometry(FVector2f(S.X, 18.f), FSlateLayoutTransform(FVector2f(0.f, (S.Y - 18.f) * 0.5f))),
				MwhUi::Rounded(), ESlateDrawEffect::None, FLinearColor(0.f, 0.f, 0.f, bOn ? 0.5f : 0.3f));
			if (bOn)
			{
				const float X = FMath::Clamp(Fraction.Get(0.f), 0.f, 1.f) * (S.X - 2.f);
				FSlateDrawElement::MakeBox(Out, LayerId + 1, G.ToPaintGeometry(FVector2f(2.f, 20.f), FSlateLayoutTransform(FVector2f(X, (S.Y - 20.f) * 0.5f))),
					MwhUi::Solid(), ESlateDrawEffect::None, MwhUi::Srgb(0xFC, 0xFA, 0xFA));
			}
			return LayerId + 2;
		}
		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(200.0, 22.0); }

	private:
		virtual bool CanDrag() const override { return Enabled.Get(true); }
		virtual void SetFromPointer(const FGeometry& G, const FPointerEvent& E) override
		{
			const FVector2D Local = G.AbsoluteToLocal(E.GetScreenSpacePosition());
			OnScrub.ExecuteIfBound(float(FMath::Clamp(Local.X / FMath::Max(1.0, G.GetLocalSize().X), 0.0, 1.0)));
		}
		TAttribute<float> Fraction;
		TAttribute<bool> Enabled;
		TDelegate<void(float)> OnScrub;
	};

	/** A transport button: a glyph drawn as shapes (play forwards or back, pause, stop), the engine's 20 px icon size; it holds the pointer while
	 *  pressed */
	class SMwhTransportButton : public TMwhClickable<SLeafWidget>
	{
	public:
		enum class EGlyph : uint8 { Backward, Forward, Pause, Stop };
		SLATE_BEGIN_ARGS(SMwhTransportButton) {}
			SLATE_ARGUMENT(FText, Tip)
			SLATE_ATTRIBUTE(uint8, Glyph)
			SLATE_ATTRIBUTE(bool, Active)
			SLATE_EVENT(FSimpleDelegate, OnClicked)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			Tip = InArgs._Tip;
			Glyph = InArgs._Glyph;
			Active = InArgs._Active;
			OnClicked = InArgs._OnClicked;
			bCaptures = true;
		}
		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle&, bool) const override
		{
			const FVector2f S = FVector2f(G.GetLocalSize());
			const FVector2f C = S * 0.5f;
			const bool bHot = IsHovered();
			if (bHot || Active.Get(false))
			{
				FSlateDrawElement::MakeBox(Out, LayerId, G.ToPaintGeometry(), MwhUi::Rounded(), ESlateDrawEffect::None, Active.Get(false) ? MwhUi::Primary : MwhUi::Hover);
			}
			const FLinearColor Color = bHot || Active.Get(false) ? MwhUi::ForegroundHover : MwhUi::Foreground;
			const EGlyph Shape = EGlyph(Glyph.Get(uint8(EGlyph::Forward)));
			auto Solid = [&](TConstArrayView<FVector2f> Points)
			{
				// (a convex shape as a fan of boxes would not do; filled by thick lines across it)
				for (int32 Row = 0; Row <= 16; ++Row)
				{
					const float Y = C.Y - 6.f + 12.f * float(Row) / 16.f;
					float Left = 1e9f, Right = -1e9f;
					for (int32 Edge = 0; Edge < Points.Num(); ++Edge)
					{
						const FVector2f A = Points[Edge], B = Points[(Edge + 1) % Points.Num()];
						if ((A.Y - Y) * (B.Y - Y) <= 0.f && !FMath::IsNearlyEqual(A.Y, B.Y))
						{
							const float X = A.X + (B.X - A.X) * (Y - A.Y) / (B.Y - A.Y);
							Left = FMath::Min(Left, X);
							Right = FMath::Max(Right, X);
						}
					}
					if (Right > Left)
					{
						TArray<FVector2f> Line = { FVector2f(Left, Y), FVector2f(Right, Y) };
						FSlateDrawElement::MakeLines(Out, LayerId + 1, G.ToPaintGeometry(), MoveTemp(Line), ESlateDrawEffect::None, Color, true, 1.1f);
					}
				}
			};
			switch (Shape)
			{
			case EGlyph::Forward:
				Solid({ FVector2f(C.X - 4.f, C.Y - 6.f), FVector2f(C.X + 6.f, C.Y), FVector2f(C.X - 4.f, C.Y + 6.f) });
				break;
			case EGlyph::Backward:
				Solid({ FVector2f(C.X + 4.f, C.Y - 6.f), FVector2f(C.X - 6.f, C.Y), FVector2f(C.X + 4.f, C.Y + 6.f) });
				break;
			case EGlyph::Pause:
				Solid({ FVector2f(C.X - 5.f, C.Y - 6.f), FVector2f(C.X - 1.5f, C.Y - 6.f), FVector2f(C.X - 1.5f, C.Y + 6.f), FVector2f(C.X - 5.f, C.Y + 6.f) });
				Solid({ FVector2f(C.X + 1.5f, C.Y - 6.f), FVector2f(C.X + 5.f, C.Y - 6.f), FVector2f(C.X + 5.f, C.Y + 6.f), FVector2f(C.X + 1.5f, C.Y + 6.f) });
				break;
			case EGlyph::Stop:
				Solid({ FVector2f(C.X - 5.f, C.Y - 5.f), FVector2f(C.X + 5.f, C.Y - 5.f), FVector2f(C.X + 5.f, C.Y + 5.f), FVector2f(C.X - 5.f, C.Y + 5.f) });
				break;
			}
			return LayerId + 2;
		}
		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(26.0, 24.0); }

	private:
		TAttribute<uint8> Glyph;
		TAttribute<bool> Active;
	};
}

void SMwhAnimBar::Construct(const FArguments& InArgs)
{
	Controller = InArgs._Controller;
	TWeakObjectPtr<AMwhSculptPlayerController> Weak = Controller;
	auto Face = [Weak]() -> AMwhLiveFace* { AMwhSculptPlayerController* C = Weak.Get(); return C ? C->GetFace() : nullptr; };
	using EGlyph = SMwhTransportButton::EGlyph;
	// a clip is on, going forwards or backwards, not paused
	auto Playing = [Face](bool bBackward)
	{
		return [Face, bBackward]()
		{
			const AMwhLiveFace* F = Face();
			return F && F->GetPreviewClip() != INDEX_NONE && !F->IsAnimationPaused() && (F->GetAnimationRate() < 0.f) == bBackward;
		};
	};
	// plays a clip (the library's default when none is chosen), in a direction; on the clip that plays it pauses or turns round
	auto Play = [Face](bool bBackward)
	{
		return [Face, bBackward]()
		{
			AMwhLiveFace* F = Face();
			if (!F)
			{
				return;
			}
			const float Rate = FMath::Abs(F->GetAnimationRate() == 0.f ? 1.f : F->GetAnimationRate()) * (bBackward ? -1.f : 1.f);
			if (F->GetPreviewClip() == INDEX_NONE)
			{
				const UMwhAnimLibrary* L = F->GetAnimLibrary();
				F->SetAnimationRate(Rate);
				F->SetAnimationTime(-1.f);
				F->PlayPreviewClip(L ? L->DefaultClip : 0);
				return;
			}
			const bool bSameWay = (F->GetAnimationRate() < 0.f) == bBackward;
			if (bSameWay && !F->IsAnimationPaused())
			{
				F->SetAnimationPaused(true);
			}
			else
			{
				F->SetAnimationRate(Rate);
				F->SetAnimationTime(-1.f);
				F->SetAnimationPaused(false);
			}
		};
	};
	// (the time's text is made again only when the hundredths it shows change)
	const FText NoClip = LOCTEXT("NoClip", "No animation");
	const TSharedRef<MwhUi::TCachedText<FVector2f>> TimeText = MakeShared<MwhUi::TCachedText<FVector2f>>();
	ChildSlot
		[
			SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(6.f, 3.f)).BorderBackgroundColor(FSlateColor(MwhUi::Srgb(0x1A, 0x1A, 0x1A, 0xD8)))
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SMwhTransportButton).Tip(LOCTEXT("BackwardTip", "Play backward")).Glyph(uint8(EGlyph::Backward)).Active_Lambda(Playing(true)).OnClicked_Lambda(Play(true))
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2.f, 0.f, 0.f, 0.f)
				[
					SNew(SMwhTransportButton).Tip(LOCTEXT("ForwardTip", "Play forward (pause while it plays)"))
					.Glyph_Lambda([Playing]() { return uint8(Playing(false)() ? EGlyph::Pause : EGlyph::Forward); }).Active_Lambda(Playing(false)).OnClicked_Lambda(Play(false))
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2.f, 0.f, 6.f, 0.f)
				[
					SNew(SMwhTransportButton).Tip(LOCTEXT("StopTip", "Stop (the A pose)")).Glyph(uint8(EGlyph::Stop))
					.OnClicked_Lambda([Face]() { if (AMwhLiveFace* F = Face()) { F->SetAnimationTime(-1.f); F->PlayPreviewClip(INDEX_NONE); } })
				]
				+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
				[
					SNew(SMwhScrubTrack)
					.Enabled_Lambda([Face]() { const AMwhLiveFace* F = Face(); return F && F->GetPreviewClip() != INDEX_NONE; })
					.Fraction_Lambda([Face]() { const AMwhLiveFace* F = Face(); const float L = F ? F->GetAnimationLength() : 0.f; return L > 0.f ? float(FMath::Fmod(F->GetAnimationTime(), L)) / L : 0.f; })
					.OnScrub_Lambda([Face](float Fraction) { if (AMwhLiveFace* F = Face()) { const float L = F->GetAnimationLength(); if (L > 0.f) { F->SetAnimationTime(Fraction * L * 0.9999f); } } })
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8.f, 0.f, 8.f, 0.f)
				[
					SNew(STextBlock).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink))
					.Text_Lambda([Face, NoClip, TimeText]()
						{
							const AMwhLiveFace* F = Face();
							const float L = F ? F->GetAnimationLength() : 0.f;
							if (L <= 0.f)
							{
								return NoClip;
							}
							const FVector2f Shown(FMath::RoundToFloat(float(FMath::Fmod(F->GetAnimationTime(), L)) * 100.f) / 100.f, FMath::RoundToFloat(L * 100.f) / 100.f);
							return TimeText->Get(Shown, [&Shown]() { return FText::Format(LOCTEXT("TimeFmt", "{0} / {1} s"), FText::AsNumber(Shown.X), FText::AsNumber(Shown.Y)); });
						})
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 4.f, 0.f)
				[
					SNew(STextBlock).Text(LOCTEXT("PlayRate", "Play Rate")).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink))
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SMwhNumberBox).Width(64.f).Min(0.05f).Max(10.f).Decimals(2).Tip(LOCTEXT("PlayRateTip", "How fast the animation plays: 1 is as authored (the Creator's range, 0.05 to 10)"))
					.Value_Lambda([Face]() { const AMwhLiveFace* F = Face(); return F ? FMath::Abs(F->GetAnimationRate()) : 1.f; })
					.OnChanged_Lambda([Face](float V) { if (AMwhLiveFace* F = Face()) { F->SetAnimationRate((F->GetAnimationRate() < 0.f ? -1.f : 1.f) * FMath::Max(0.05f, V)); } })
				]
			]
		];
}

#undef LOCTEXT_NAMESPACE
