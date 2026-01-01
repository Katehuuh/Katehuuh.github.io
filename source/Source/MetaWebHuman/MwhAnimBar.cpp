#include "MwhAnimBar.h"

#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "MwhAnimTypes.h"
#include "MwhCreatorWidgets.h"
#include "MwhLiveFace.h"
#include "MwhSculptPlayerController.h"
#include "Rendering/DrawElements.h"
#include "Rendering/SlateRenderer.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "MwhAnimBar"

namespace
{
	TAutoConsoleVariable<int32> CVarAnimBar(TEXT("mwh.Ui.AnimBar"), 1,
		TEXT("The animation bar's layout, read when the page's interface is made. 1 (the default): the scrub bar first, with the clip's frame numbers and the wide reddish "
			"handle, the buttons at the right end, as the Creator's. 0: the buttons at the left and a plain bar, as before cycle 8"));

	/** The scrub track: the clip's length with its frame numbers and the engine's wide handle; a press or a drag sets the time (and holds it there) */
	class SMwhScrubTrack : public SMwhDragLeaf
	{
	public:
		SLATE_BEGIN_ARGS(SMwhScrubTrack) : _Numbers(true) {}
			SLATE_ATTRIBUTE(float, Fraction)
			/** The clip's last frame (they count from 0) */
			SLATE_ATTRIBUTE(int32, LastFrame)
			SLATE_ATTRIBUTE(bool, Enabled)
			/** The frame numbers and the wide handle; otherwise a plain bar with a near-white 2 x 20 thumb */
			SLATE_ARGUMENT(bool, Numbers)
			SLATE_EVENT(TDelegate<void(float)>, OnScrub)
			/** The press, before its first OnScrub, and the release */
			SLATE_EVENT(FSimpleDelegate, OnScrubBegin)
			SLATE_EVENT(FSimpleDelegate, OnScrubEnd)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			Fraction = InArgs._Fraction;
			LastFrame = InArgs._LastFrame;
			Enabled = InArgs._Enabled.IsSet() ? InArgs._Enabled : TAttribute<bool>(true);
			bNumbers = InArgs._Numbers;
			OnScrub = InArgs._OnScrub;
			OnBegin = InArgs._OnScrubBegin;
			OnCommitted = InArgs._OnScrubEnd;
			// (the last number and the handle at either end stop at the bar's edge, as the engine's)
			SetClipping(EWidgetClipping::ClipToBounds);
		}
		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle&, bool) const override
		{
			const FVector2f S = FVector2f(G.GetLocalSize());
			const bool bOn = Enabled.Get(true);
			// the bar: the engine's Menu.Background, black at half
			FSlateDrawElement::MakeBox(Out, LayerId, G.ToPaintGeometry(FVector2f(S.X, 18.f), FSlateLayoutTransform(FVector2f(0.f, (S.Y - 18.f) * 0.5f))),
				MwhUi::Rounded(), ESlateDrawEffect::None, FLinearColor(0.f, 0.f, 0.f, bOn ? 0.5f : 0.3f));
			if (bOn && bNumbers)
			{
				PaintFrames(G, S, Out, LayerId + 1);
				// the engine's handle: half as wide as the bar is high, reddish, half transparent, its middle on the time
				const float X = FMath::Clamp(Fraction.Get(0.f), 0.f, 1.f) * S.X;
				FSlateDrawElement::MakeBox(Out, LayerId + 3, G.ToPaintGeometry(FVector2f(S.Y * 0.5f, S.Y), FSlateLayoutTransform(FVector2f(X - S.Y * 0.25f, 0.f))),
					MwhUi::Solid(), ESlateDrawEffect::None, FLinearColor(1.f, 0.1f, 0.1f, 0.5f));
				return LayerId + 4;
			}
			if (bOn)
			{
				const float X = FMath::Clamp(Fraction.Get(0.f), 0.f, 1.f) * (S.X - 2.f);
				FSlateDrawElement::MakeBox(Out, LayerId + 1, G.ToPaintGeometry(FVector2f(2.f, 20.f), FSlateLayoutTransform(FVector2f(X, (S.Y - 20.f) * 0.5f))),
					MwhUi::Solid(), ESlateDrawEffect::None, MwhUi::Srgb(0xFC, 0xFA, 0xFA));
			}
			return LayerId + 2;
		}
		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(200.0, 22.0); }
		virtual void OnMouseCaptureLost(const FCaptureLostEvent& CaptureLostEvent) override
		{
			SMwhDragLeaf::OnMouseCaptureLost(CaptureLostEvent);
			// (a drag the window took away, whose release never comes: it ends here)
			if (bDragging)
			{
				bDragging = false;
				OnCommitted.ExecuteIfBound();
			}
		}

	private:
		/** The frames along the bar as the engine's scrub widget has them: a line and the frame's number wherever 50 px are free, a short line half way */
		void PaintFrames(const FGeometry& G, const FVector2f& S, FSlateWindowElementList& Out, int32 LayerId) const
		{
			constexpr float Apart = 50.f;
			const int32 Last = LastFrame.Get(0);
			if (Last <= 0 || S.X < Apart)
			{
				return;
			}
			const float PerFrame = S.X / float(Last);
			// (every 1, 2, 5, 10, 20, 50 ... frames: the engine's steps are any number, as 13 or 17)
			int32 Step = 1;
			for (int32 Round = 0; float(Step) * PerFrame < Apart; ++Round)
			{
				Step = Round % 3 == 1 ? Step / 2 * 5 : Step * 2;
			}
			if (Step != LabelStep || Last != LabelLast)
			{
				LabelStep = Step;
				LabelLast = Last;
				Labels.Reset();
				for (int32 Frame = 0; Frame <= Last; Frame += Step)
				{
					Labels.Add(FString::FromInt(Frame));
				}
			}
			const FSlateFontInfo Font = MwhUi::Font(9.f);
			FLinearColor Line = MwhUi::Ink;
			Line.A = 0.6f;
			auto DrawTick = [&](float X, float Height)
			{
				FSlateDrawElement::MakeBox(Out, LayerId, G.ToPaintGeometry(FVector2f(1.f, Height), FSlateLayoutTransform(FVector2f(X, (S.Y - Height) * 0.5f))),
					MwhUi::Solid(), ESlateDrawEffect::None, Line);
			};
			for (int32 Index = 0; Index < Labels.Num(); ++Index)
			{
				const float X = float(Index * Step) * PerFrame;
				DrawTick(X, 18.f);
				FSlateDrawElement::MakeText(Out, uint32(LayerId + 1), G.ToPaintGeometry(FVector2f(Apart, 16.f), FSlateLayoutTransform(FVector2f(X + 3.f, 3.f))), Labels[Index], Font,
					ESlateDrawEffect::None, MwhUi::Ink);
				if (Step > 2)
				{
					DrawTick(X + float(Step) * 0.5f * PerFrame, 9.f);
				}
			}
		}
		virtual bool CanDrag() const override { return Enabled.Get(true); }
		virtual void SetFromPointer(const FGeometry& G, const FPointerEvent& E) override
		{
			const FVector2D Local = G.AbsoluteToLocal(E.GetScreenSpacePosition());
			OnScrub.ExecuteIfBound(float(FMath::Clamp(Local.X / FMath::Max(1.0, G.GetLocalSize().X), 0.0, 1.0)));
		}
		TAttribute<float> Fraction;
		TAttribute<int32> LastFrame;
		TAttribute<bool> Enabled;
		bool bNumbers = true;
		TDelegate<void(float)> OnScrub;
		/** The numbers' texts, made again when their step or the clip's length changes */
		mutable TArray<FString> Labels;
		mutable int32 LabelStep = 0;
		mutable int32 LabelLast = 0;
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
	// the scrub track is dragged over a clip that plays: held where the pointer is, it goes on from there at the release, as the Creator's (one that is paused stays so)
	const TSharedRef<bool> PlaysOn = MakeShared<bool>(false);
	// a clip is on, going forwards or backwards, not paused and not held at a time
	auto Playing = [Face, PlaysOn](bool bBackward)
	{
		return [Face, PlaysOn, bBackward]()
		{
			const AMwhLiveFace* F = Face();
			return F && F->GetPreviewClip() != INDEX_NONE && (*PlaysOn || !F->IsAnimationPaused()) && (F->GetAnimationRate() < 0.f) == bBackward;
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
				F->SetAnimationRate(Rate);
				F->PlayPickedClips();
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
				F->SetAnimationPaused(false);
			}
		};
	};
	// (the time's text is made again only when the hundredths it shows change)
	const FText NoClip = LOCTEXT("NoClip", "No animation");
	const TSharedRef<MwhUi::TCachedText<FVector2f>> TimeText = MakeShared<MwhUi::TCachedText<FVector2f>>();
	// (always two decimals, and room for the clip's last time from the start: a text that changes its length as it counts moves the scrub track's end)
	auto Seconds = [](float S)
	{
		const FNumberFormattingOptions Two = FNumberFormattingOptions().SetMinimumFractionalDigits(2).SetMaximumFractionalDigits(2);
		return FText::AsNumber(S, &Two);
	};
	// (the frame that is nearest to the time, then the time and the length)
	auto TimeOf = [Seconds](const FVector2f& Shown, int32 LastFrame)
	{
		const int32 Frame = Shown.Y > 0.f ? FMath::Clamp(FMath::RoundToInt32(Shown.X / Shown.Y * float(LastFrame)), 0, LastFrame) : 0;
		return FText::Format(LOCTEXT("TimeFrameFmt", "Frame {0}   {1} / {2} s"), FText::AsNumber(Frame, &FNumberFormattingOptions::DefaultNoGrouping()), Seconds(Shown.X), Seconds(Shown.Y));
	};
	const TSharedRef<FVector2f> TimeRoom = MakeShared<FVector2f>(0.f, 0.f);   // (a clip's length, and the width its last time takes)
	// (the engine's transport control: the direction that plays shows the pause sign)
	const TSharedRef<SWidget> Buttons = SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
		[
			SNew(SMwhTransportButton).Tip(LOCTEXT("BackwardTip2", "Play backward (pause while it plays)"))
			.Glyph_Lambda([Playing]() { return uint8(Playing(true)() ? EGlyph::Pause : EGlyph::Backward); }).Active_Lambda(Playing(true)).OnClicked_Lambda(Play(true))
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2.f, 0.f, 0.f, 0.f)
		[
			SNew(SMwhTransportButton).Tip(LOCTEXT("ForwardTip", "Play forward (pause while it plays)"))
			.Glyph_Lambda([Playing]() { return uint8(Playing(false)() ? EGlyph::Pause : EGlyph::Forward); }).Active_Lambda(Playing(false)).OnClicked_Lambda(Play(false))
		]
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2.f, 0.f, 0.f, 0.f)
		[
			SNew(SMwhTransportButton).Tip(LOCTEXT("StopTip", "Stop (the A pose)")).Glyph(uint8(EGlyph::Stop))
			.OnClicked_Lambda([Face]() { if (AMwhLiveFace* F = Face()) { F->StopPreview(); } })
		];
	const bool bAsCreator = CVarAnimBar.GetValueOnGameThread() != 0;
	ChildSlot
		[
			SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(6.f, 3.f)).BorderBackgroundColor(FSlateColor(MwhUi::Srgb(0x1A, 0x1A, 0x1A, 0xD8)))
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, bAsCreator ? 0.f : 6.f, 0.f)
				[
					bAsCreator ? SNullWidget::NullWidget : Buttons
				]
				+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
				[
					SNew(SMwhScrubTrack).Numbers(bAsCreator)
					.LastFrame_Lambda([Face]() { const AMwhLiveFace* F = Face(); return F ? F->GetAnimationLastFrame() : 0; })
					.Enabled_Lambda([Face]() { const AMwhLiveFace* F = Face(); return F && F->GetPreviewClip() != INDEX_NONE; })
					.Fraction_Lambda([Face]() { const AMwhLiveFace* F = Face(); const float L = F ? F->GetAnimationLength() : 0.f; return L > 0.f ? float(FMath::Fmod(F->GetAnimationTime(), L)) / L : 0.f; })
					.OnScrub_Lambda([Face](float Fraction) { if (AMwhLiveFace* F = Face()) { const float L = F->GetAnimationLength(); if (L > 0.f) { F->SetAnimationTime(Fraction * L * 0.9999f); } } })
					.OnScrubBegin_Lambda([Face, PlaysOn]() { const AMwhLiveFace* F = Face(); *PlaysOn = F && !F->IsAnimationPaused(); })
					.OnScrubEnd_Lambda([Face, PlaysOn]()
						{
							AMwhLiveFace* F = Face();
							if (F && *PlaysOn)
							{
								F->SetAnimationTime(-1.f);
							}
							*PlaysOn = false;
						})
				]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8.f, 0.f, 8.f, 0.f)
				[
					SNew(STextBlock).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink)).Justification(ETextJustify::Right)
					.MinDesiredWidth_Lambda([Face, TimeOf, TimeRoom]()
						{
							const AMwhLiveFace* F = Face();
							const float L = F ? F->GetAnimationLength() : 0.f;
							if (L <= 0.f)
							{
								return 0.f;
							}
							if (TimeRoom->X != L)
							{
								const TSharedRef<FSlateFontMeasure> Measure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
								*TimeRoom = FVector2f(L, FMath::CeilToFloat(FVector2f(Measure->Measure(TimeOf(FVector2f(L, L), F->GetAnimationLastFrame()), MwhUi::Font(9.f))).X));
							}
							return TimeRoom->Y;
						})
					.Text_Lambda([Face, NoClip, TimeText, Seconds, TimeOf]()
						{
							const AMwhLiveFace* F = Face();
							const float L = F ? F->GetAnimationLength() : 0.f;
							if (L <= 0.f)
							{
								return NoClip;
							}
							const FVector2f Shown(FMath::RoundToFloat(float(FMath::Fmod(F->GetAnimationTime(), L)) * 100.f) / 100.f, FMath::RoundToFloat(L * 100.f) / 100.f);
							// (a shape tool holds the rest pose: said, so a still character is not taken for a stopped clip)
							if (F->IsEditPoseHeld())
							{
								return FText::Format(LOCTEXT("TimeHeldFmt", "{0} / {1} s, still while this tool edits the shape"), Seconds(Shown.X), Seconds(Shown.Y));
							}
							return TimeText->Get(Shown, [&Shown, &TimeOf, F]() { return TimeOf(Shown, F->GetAnimationLastFrame()); });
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
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(bAsCreator ? 10.f : 0.f, 0.f, 0.f, 0.f)
				[
					bAsCreator ? Buttons : SNullWidget::NullWidget
				]
			]
		];
}

#undef LOCTEXT_NAMESPACE
