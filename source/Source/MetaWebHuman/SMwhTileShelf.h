#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

/** What the panel keeps of a shelf while the panel is built again: its height, how far its tiles are scrolled, and whether they were laid out when it was
 *  last on screen (they are again from the first frame on: no blank frame where the visitor had scrolled to) */
struct FMwhShelfMemory
{
	float Height = 0.f;
	float Offset = 0.f;
	bool bNear = false;
};

/**
 * A Wardrobe section's tiles as the Creator's asset view shows them (SMetaHumanCharacterEditorAssetsView: 320 high at most, with a scroll bar of its
 * own). They are laid out only while the shelf is in the panel's view or just outside it: the tiles of a section further down ask for no picture and
 * cost no frame. Out of view the shelf keeps the height it had; before its first time there, the one its maker guessed (Memory's Height).
 */
class SMwhTileShelf : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMwhTileShelf) : _MaxHeight(0.f), _Filtered(false) {}
		/** The height past which the tiles scroll; 0: as high as they are */
		SLATE_ARGUMENT(float, MaxHeight)
		SLATE_ARGUMENT(TSharedPtr<FMwhShelfMemory>, Memory)
		/** A search hides some of the tiles: they are laid out wherever the shelf is, and its height is not remembered */
		SLATE_ATTRIBUTE(bool, Filtered)
		SLATE_DEFAULT_SLOT(FArguments, Content)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements,
		int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;

protected:
	virtual FVector2D ComputeDesiredSize(float LayoutScaleMultiplier) const override;

private:
	bool IsLaidOut() const;

	float MaxHeight = 0.f;
	TAttribute<bool> Filtered;
	TSharedPtr<FMwhShelfMemory> Memory;
	/** The last frame the shelf was painted in: Slate paints what lies in the scrolling view and an eighth of its height beyond */
	mutable uint64 PaintedAt = 0;
};
