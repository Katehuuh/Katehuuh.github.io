#pragma once

#include "CoreMinimal.h"
#include "Widgets/SLeafWidget.h"

/**
 * The Creator's accent regions as a picture of a head (SMetaHumanCharacterEditorAccentRegionsPanel): the head, and over it the regions' shapes,
 * each lit under the pointer and blue once picked. The pictures are the Creator's own (Content/MwhUi/SkinAccentRegions); a region is one of this
 * port's eight (Scalp, Forehead, Nose, Under Eye, Cheeks, Lips, Chin, Ears), a side of the face picks the same one as the other.
 */
class SMwhAccentMap : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SMwhAccentMap) {}
		/** The picked region (FMwhAccentRegions order) */
		SLATE_ATTRIBUTE(int32, Selected)
		SLATE_EVENT(TDelegate<void(int32)>, OnSelected)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& Geometry, const FSlateRect& CullingRect, FSlateWindowElementList& Out,
		int32 LayerId, const FWidgetStyle& Style, bool bParentEnabled) const override;
	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(200.0, 270.0); }
	virtual FReply OnMouseButtonUp(const FGeometry& Geometry, const FPointerEvent& Event) override;
	virtual FReply OnMouseMove(const FGeometry& Geometry, const FPointerEvent& Event) override;
	virtual void OnMouseLeave(const FPointerEvent& Event) override;
	virtual FReply OnMouseButtonDown(const FGeometry&, const FPointerEvent& Event) override
	{
		return Event.GetEffectingButton() == EKeys::LeftMouseButton ? FReply::Handled() : FReply::Unhandled();
	}

private:
	int32 ZoneAt(const FGeometry& Geometry, const FVector2f& ScreenPosition) const;
	TAttribute<int32> Selected;
	TDelegate<void(int32)> OnSelected;
	int32 HoverZone = INDEX_NONE;
	mutable FSlateBrush Brush;
};

/**
 * The teeth as the Creator's panel draws them (SMetaHumanCharacterEditorTeethSlidersPanel): a picture of the teeth, and on it ten handles, one for
 * each shape of the teeth: drag one along its arrow and that shape follows. The handle is a ring with an arrow while it rests; while it is held a
 * bar shows how far it goes and a dot where it is.
 */
class SMwhTeethDiagram : public SLeafWidget
{
public:
	/** One handle: its name, its range, its axis and where it sits on the 320 x 260 picture (from its middle) */
	struct FHandle
	{
		FText Label;
		float Min;
		float Max;
		bool bVertical;
		FVector2f Offset;
	};

	SLATE_BEGIN_ARGS(SMwhTeethDiagram) : _Scale(0.75f) {}
		SLATE_ARGUMENT(TArray<FHandle>, Handles)
		SLATE_ARGUMENT(float, Scale)
		SLATE_ATTRIBUTE(int32, Selected)
		SLATE_EVENT(TDelegate<float(int32)>, OnGetValue)
		SLATE_EVENT(TDelegate<void(int32)>, OnBegin)
		SLATE_EVENT(TDelegate<void(int32, float)>, OnChanged)
		SLATE_EVENT(FSimpleDelegate, OnCommitted)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& Geometry, const FSlateRect& CullingRect, FSlateWindowElementList& Out,
		int32 LayerId, const FWidgetStyle& Style, bool bParentEnabled) const override;
	/** (the picture, and to its right the room the handles' bars take: 380 across at full size) */
	virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(380.0 * Scale, 260.0 * Scale); }
	virtual FReply OnMouseButtonDown(const FGeometry& Geometry, const FPointerEvent& Event) override;
	virtual FReply OnMouseMove(const FGeometry& Geometry, const FPointerEvent& Event) override;
	virtual FReply OnMouseButtonUp(const FGeometry& Geometry, const FPointerEvent& Event) override;
	virtual void OnMouseLeave(const FPointerEvent& Event) override;

private:
	/** The box of a handle's slider (90 x 20 across, 20 x 90 up), in the widget's own space */
	FBox2f BoxOf(int32 Index, const FVector2f& Size) const;
	int32 HandleAt(const FGeometry& Geometry, const FVector2f& ScreenPosition) const;
	void SetFromPointer(const FGeometry& Geometry, const FVector2f& ScreenPosition);
	TArray<FHandle> Handles;
	float Scale = 0.75f;
	TAttribute<int32> Selected;
	TDelegate<float(int32)> OnGetValue;
	TDelegate<void(int32)> OnBegin;
	TDelegate<void(int32, float)> OnChanged;
	FSimpleDelegate OnCommitted;
	int32 Dragging = INDEX_NONE;
	int32 HoverHandle = INDEX_NONE;
	mutable FSlateBrush Brush;
};
