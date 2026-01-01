#include "SMwhTileShelf.h"

#include "Brushes/SlateColorBrush.h"
#include "Brushes/SlateNoResource.h"
#include "CoreGlobals.h"
#include "Styling/SlateTypes.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBar.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SOverlay.h"

namespace
{
	/** Frames without a paint before the tiles are let go: more than one, so that a frame Slate did not draw blinks nothing */
	constexpr uint64 ShelfGraceFrames = 10;

	const FScrollBarStyle& ShelfBarStyle()
	{
		static const FSlateColorBrush Thumb(FLinearColor(1.f, 1.f, 1.f, 0.3f));
		static const FSlateColorBrush ThumbHot(FLinearColor(1.f, 1.f, 1.f, 0.5f));
		static const FSlateNoResource Nothing;
		static const FScrollBarStyle Style = FScrollBarStyle()
			.SetVerticalBackgroundImage(Nothing).SetHorizontalBackgroundImage(Nothing)
			.SetVerticalTopSlotImage(Nothing).SetVerticalBottomSlotImage(Nothing)
			.SetHorizontalTopSlotImage(Nothing).SetHorizontalBottomSlotImage(Nothing)
			.SetNormalThumbImage(Thumb).SetHoveredThumbImage(ThumbHot).SetDraggedThumbImage(ThumbHot)
			.SetThickness(5.f);
		return Style;
	}

	const FScrollBoxStyle& ShelfScrollStyle()
	{
		static const FSlateNoResource Nothing;
		static const FScrollBoxStyle Style = FScrollBoxStyle()
			.SetTopShadowBrush(Nothing).SetBottomShadowBrush(Nothing).SetLeftShadowBrush(Nothing).SetRightShadowBrush(Nothing);
		return Style;
	}
}

void SMwhTileShelf::Construct(const FArguments& InArgs)
{
	MaxHeight = InArgs._MaxHeight;
	Filtered = InArgs._Filtered;
	Memory = InArgs._Memory.IsValid() ? InArgs._Memory : MakeShared<FMwhShelfMemory>();
	PaintedAt = Memory->bNear ? GFrameCounter : 0;

	TSharedRef<SWidget> Tiles = InArgs._Content.Widget;
	if (MaxHeight > 0.f)
	{
		// (the bar lies over the tiles' right edge: beside them it would leave room for two across)
		const TSharedRef<SScrollBar> Bar = SNew(SScrollBar).Style(&ShelfBarStyle()).Thickness(FVector2D(5.0, 5.0)).Padding(FMargin(0.f));
		const TSharedRef<SScrollBox> Rows = SNew(SScrollBox).Style(&ShelfScrollStyle()).ExternalScrollbar(Bar)
			.OnUserScrolled_Lambda([Kept = Memory](float Offset) { Kept->Offset = Offset; })
			+ SScrollBox::Slot()
			[
				InArgs._Content.Widget
			];
		Rows->SetScrollOffset(Memory->Offset);
		Tiles = SNew(SOverlay)
			+ SOverlay::Slot()
			[
				Rows
			]
			+ SOverlay::Slot().HAlign(HAlign_Right)
			[
				Bar
			];
	}
	ChildSlot
		[
			SNew(SBox).Visibility_Lambda([this]() { return IsLaidOut() ? EVisibility::SelfHitTestInvisible : EVisibility::Collapsed; })
			[
				Tiles
			]
		];
}

bool SMwhTileShelf::IsLaidOut() const
{
	return Filtered.Get(false) || (PaintedAt != 0 && GFrameCounter <= PaintedAt + ShelfGraceFrames);
}

int32 SMwhTileShelf::OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements,
	int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
{
	// (not during a search: every section without a match lies in view then, with no height, and all their pictures would be asked for as it is cleared)
	if (!Filtered.Get(false))
	{
		PaintedAt = GFrameCounter;
	}
	return SCompoundWidget::OnPaint(Args, AllottedGeometry, MyCullingRect, OutDrawElements, LayerId, InWidgetStyle, bParentEnabled);
}

FVector2D SMwhTileShelf::ComputeDesiredSize(float LayoutScaleMultiplier) const
{
	// (by the state its tiles were measured in this frame, not by asking IsLaidOut again)
	const bool bLaidOut = ChildSlot.GetWidget()->GetVisibility() != EVisibility::Collapsed;
	const bool bFiltered = Filtered.Get(false);
	if (!bFiltered)
	{
		Memory->bNear = bLaidOut;
	}
	if (!bLaidOut)
	{
		return FVector2D(0.0, double(Memory->Height));
	}
	FVector2D Size = SCompoundWidget::ComputeDesiredSize(LayoutScaleMultiplier);
	if (MaxHeight > 0.f)
	{
		Size.Y = FMath::Min(Size.Y, double(MaxHeight));
	}
	if (Size.Y > 1.0 && !bFiltered)
	{
		Memory->Height = float(Size.Y);
	}
	return Size;
}
