#include "CoreMinimal.h"

#if !UE_BUILD_SHIPPING

#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "Layout/ArrangedChildren.h"
#include "Layout/Geometry.h"
#include "Layout/SlateRect.h"
#include "MwhCreatorWidgets.h"
#include "MwhPage.h"
#include "Widgets/Input/SEditableText.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

/**
 * mwh.Ui.Places: one line for each text, control and scrolling part of the interface as it is arranged now, open popups and menus too, for test
 * scripts that click as a visitor does: a control is found by the text on it, beside it or in its tooltip, not by a pixel that the next
 * layout moves. It changes nothing and waits for nothing (a script step waits until nothing loads).
 */
namespace
{
	struct FMwhPlacesLog
	{
		int32 Count = 0;

		/** Up: the number of the nearest widget above this one that has a line itself (-1: none); Clip: what of the canvas its parents show */
		void Visit(const FArrangedWidget& Arranged, const FSlateRect& Clip, int32 Up, bool bUsable)
		{
			const SWidget& Widget = Arranged.Widget.Get();
			const FVector2f At = FVector2f(Arranged.Geometry.GetAbsolutePosition());
			const FVector2f Size = FVector2f(Arranged.Geometry.GetAbsoluteSize());
			const bool bUsableHere = bUsable && Widget.IsEnabled();
			const FString Type = Widget.GetTypeAsString();
			FString Text;
			bool bLine = false, bSelected = false, bAsks = true;
			if (Type == TEXT("STextBlock"))
			{
				Text = static_cast<const STextBlock&>(Widget).GetText().ToString();
				bLine = !Text.IsEmpty();
			}
			else if (Type == TEXT("SEditableText"))
			{
				Text = static_cast<const SEditableText&>(Widget).GetText().ToString();
				bLine = true;
			}
			else if (Type == TEXT("SScrollBox"))
			{
				const SScrollBox& Box = static_cast<const SScrollBox&>(Widget);
				Text = FString::Printf(TEXT("offset=%.1f end=%.1f"), Box.GetScrollOffset(), Box.GetScrollOffsetOfEnd());
				bLine = true;
			}
			else if (Type.StartsWith(TEXT("SMwh")))
			{
				bLine = true;
				if (Clickables().Contains(Type))
				{
					Text = static_cast<const SMwhClickable&>(Widget).GetTipText().ToString();
				}
				else if (Type == TEXT("SMwhTransportButton") || Type == TEXT("SMwhResetArrow"))
				{
					Text = static_cast<const TMwhClickable<SLeafWidget>&>(Widget).GetTipText().ToString();
				}
				if (Type == TEXT("SMwhButton"))
				{
					bAsks = static_cast<const SMwhButton&>(Widget).IsButtonEnabled();
					bSelected = static_cast<const SMwhButton&>(Widget).IsButtonSelected();
				}
			}
			int32 Mine = Up;
			if (bLine && Size.X >= 1.f && Size.Y >= 1.f)
			{
				Mine = Count++;
				const FVector2f Middle = At + Size * 0.5f;
				const bool bInView = Middle.X >= Clip.Left && Middle.X <= Clip.Right && Middle.Y >= Clip.Top && Middle.Y <= Clip.Bottom;
				Text.ReplaceInline(TEXT("\r"), TEXT(""));
				Text.ReplaceInline(TEXT("\n"), TEXT(" "));
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PLACE n=%d up=%d type=%s x=%.0f y=%.0f w=%.0f h=%.0f in_view=%d enabled=%d selected=%d text=%s"), Mine, Up, *Type,
					At.X, At.Y, Size.X, Size.Y, bInView ? 1 : 0, bUsableHere && bAsks ? 1 : 0, bSelected ? 1 : 0, *Text.Left(80)));
			}
			FSlateRect Inside = Clip;
			if (Widget.GetClipping() != EWidgetClipping::Inherit)
			{
				Inside = FSlateRect(FMath::Max(Clip.Left, At.X), FMath::Max(Clip.Top, At.Y), FMath::Min(Clip.Right, At.X + Size.X), FMath::Min(Clip.Bottom, At.Y + Size.Y));
			}
			FArrangedChildren Children(EVisibility::Visible);
			Widget.ArrangeChildren(Arranged.Geometry, Children);
			for (int32 Index = 0; Index < Children.Num(); ++Index)
			{
				Visit(Children[Index], Inside, Mine, bUsableHere);
			}
		}

	private:
		/** The widgets made on SMwhClickable, by the names they are made with */
		static const TSet<FString>& Clickables()
		{
			static const TSet<FString> Names = { TEXT("SMwhButton"), TEXT("SMwhImageTile"), TEXT("SMwhCheck"), TEXT("SMwhCombo"), TEXT("SMwhComboRow"), TEXT("SMwhPaletteButton"),
				TEXT("SMwhRecentBlock"), TEXT("SMwhPreviewBlock"), TEXT("SMwhBarButton"), TEXT("SMwhMenuRow"), TEXT("SMwhFoldHeader"), TEXT("SMwhCategoryTab"), TEXT("SMwhUVSwatch"),
				TEXT("SMwhPinToggle"), TEXT("SMwhHoverIcon"), TEXT("SMwhBlendSlot"), TEXT("SMwhIconTextButton"), TEXT("SMwhSwatch") };
			return Names;
		}
	};

	FAutoConsoleCommand GPlacesCommand(TEXT("mwh.Ui.Places"),
		TEXT("Logs where every text, control and scrolling part of the interface is on the canvas now (UE_RUN MWH_PLACE, device pixels; then UE_RUN MWH_PLACES n=), for tests that click"),
		FConsoleCommandDelegate::CreateLambda([]()
		{
			if (!FSlateApplication::IsInitialized())
			{
				return;
			}
			TArray<TSharedRef<SWindow>> Windows;
			FSlateApplication::Get().GetAllVisibleWindowsOrdered(Windows);
			FMwhPlacesLog Log;
			for (const TSharedRef<SWindow>& Window : Windows)
			{
				const FGeometry Geometry = Window->GetWindowGeometryInScreen();
				const FVector2f At = FVector2f(Geometry.GetAbsolutePosition());
				const FVector2f Size = FVector2f(Geometry.GetAbsoluteSize());
				Log.Visit(FArrangedWidget(Window, Geometry), FSlateRect(At.X, At.Y, At.X + Size.X, At.Y + Size.Y), -1, true);
			}
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PLACES n=%d"), Log.Count));
		}));
}

#endif
