#include "MwhDiagrams.h"

#include "Engine/Texture2D.h"
#include "MwhCreatorWidgets.h"
#include "MwhUiImages.h"
#include "Rendering/DrawElements.h"

namespace
{
	/** A picture of Content/MwhUi painted into a box (nothing until it has arrived) */
	void DrawPicture(FSlateWindowElementList& Out, int32 Layer, const FGeometry& G, FSlateBrush& Brush, FStringView Path, const FVector2f& At, const FVector2f& Size,
		const FLinearColor& Tint = FLinearColor::White, float Angle = 0.f)
	{
		UTexture2D* Texture = MwhUiImages::Get(Path);
		if (!Texture)
		{
			return;
		}
		Brush.SetResourceObject(Texture);
		Brush.ImageSize = FVector2D(Size);
		Brush.DrawAs = ESlateBrushDrawType::Image;
		if (FMath::IsNearlyZero(Angle))
		{
			FSlateDrawElement::MakeBox(Out, Layer, G.ToPaintGeometry(Size, FSlateLayoutTransform(At)), &Brush, ESlateDrawEffect::None, Tint);
		}
		else
		{
			FSlateDrawElement::MakeRotatedBox(Out, Layer, G.ToPaintGeometry(Size, FSlateLayoutTransform(At)), &Brush, ESlateDrawEffect::None, Angle,
				TOptional<FVector2D>(), FSlateDrawElement::RelativeToElement, Tint);
		}
	}

	struct FZone
	{
		const TCHAR* Image;
		int32 Region;
		FVector2f Center;
		FVector2f Size;
		const TCHAR* Label;
	};

	// the Creator's regions on its 200 x 270 picture of the head: where each sits and how large (centres), from its accent panel
	const FZone GZones[] = {
		{ TEXT("Scalp"), 0, FVector2f(100.f, 15.f), FVector2f(120.f, 30.f), TEXT("Scalp") },
		{ TEXT("Forehead"), 1, FVector2f(100.f, 55.f), FVector2f(165.f, 59.f), TEXT("Forehead") },
		{ TEXT("Nose"), 2, FVector2f(100.f, 140.f), FVector2f(50.f, 80.f), TEXT("Nose") },
		{ TEXT("UnderEyeLeft"), 3, FVector2f(52.f, 150.f), FVector2f(55.f, 40.f), TEXT("Under Eye") },
		{ TEXT("UnderEyeRight"), 3, FVector2f(150.f, 150.f), FVector2f(55.f, 40.f), TEXT("Under Eye") },
		{ TEXT("EarLeft"), 7, FVector2f(10.f, 155.f), FVector2f(21.f, 70.f), TEXT("Ear") },
		{ TEXT("EarRight"), 7, FVector2f(190.f, 155.f), FVector2f(21.f, 70.f), TEXT("Ear") },
		{ TEXT("CheekLeft"), 4, FVector2f(43.5f, 200.f), FVector2f(44.f, 90.f), TEXT("Cheek") },
		{ TEXT("CheekRight"), 4, FVector2f(155.f, 200.f), FVector2f(44.f, 90.f), TEXT("Cheek") },
		{ TEXT("Lips"), 5, FVector2f(100.f, 215.f), FVector2f(81.f, 46.f), TEXT("Lips") },
		{ TEXT("Chin"), 6, FVector2f(100.f, 250.f), FVector2f(81.f, 30.f), TEXT("Chin") },
	};

	/** A zone's pictures (SkinAccentRegions/<Image>Hover, its lit shape, and <Image>Line, its outline), made once */
	const FString& ZonePicture(int32 Zone, bool bLine)
	{
		static const TArray<FString> Pictures = []()
		{
			TArray<FString> Out;
			for (const FZone& Z : GZones)
			{
				Out.Add(FString::Printf(TEXT("SkinAccentRegions/%sHover"), Z.Image));
				Out.Add(FString::Printf(TEXT("SkinAccentRegions/%sLine"), Z.Image));
			}
			return Out;
		}();
		return Pictures[Zone * 2 + (bLine ? 1 : 0)];
	}
}

// -------------------------------------------------------------------------------------------------------------------
// The accent map

void SMwhAccentMap::Construct(const FArguments& InArgs)
{
	Selected = InArgs._Selected;
	OnSelected = InArgs._OnSelected;
}

int32 SMwhAccentMap::OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle&, bool) const
{
	const FVector2f S = FVector2f(G.GetLocalSize());
	DrawPicture(Out, LayerId, G, Brush, TEXT("SkinAccentRegions/SkinAccentsHead"), FVector2f::ZeroVector, S);
	const FVector2f K = FVector2f(S.X / 200.f, S.Y / 270.f);
	const int32 Picked = Selected.Get(INDEX_NONE);
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(GZones); ++Index)
	{
		const FZone& Zone = GZones[Index];
		const bool bPicked = Zone.Region == Picked;
		const bool bHot = HoverZone != INDEX_NONE && GZones[HoverZone].Region == Zone.Region;
		if (!bPicked && !bHot)
		{
			continue;
		}
		const FVector2f Size = Zone.Size * K;
		const FVector2f At = Zone.Center * K - Size * 0.5f;
		DrawPicture(Out, LayerId + 1, G, Brush, ZonePicture(Index, false), At, Size,
			bPicked ? FLinearColor(MwhUi::Primary.R, MwhUi::Primary.G, MwhUi::Primary.B, 0.85f) : FLinearColor(1.f, 1.f, 1.f, 0.5f));
		if (bPicked)
		{
			DrawPicture(Out, LayerId + 2, G, Brush, ZonePicture(Index, true), At, Size, FLinearColor::White);
		}
	}
	return LayerId + 3;
}

int32 SMwhAccentMap::ZoneAt(const FGeometry& G, const FVector2f& ScreenPosition) const
{
	const FVector2f Local = FVector2f(G.AbsoluteToLocal(FVector2D(ScreenPosition)));
	const FVector2f S = FVector2f(G.GetLocalSize());
	const FVector2f P = FVector2f(Local.X * 200.f / S.X, Local.Y * 270.f / S.Y);
	int32 Best = INDEX_NONE;
	float BestDistance = TNumericLimits<float>::Max();
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(GZones); ++Index)
	{
		const FZone& Zone = GZones[Index];
		const FVector2f D = (P - Zone.Center) / (Zone.Size * 0.5f);
		// (an ellipse of the zone's size: the zones overlap at their corners)
		const float R = D.Size();
		if (R <= 1.f && R < BestDistance)
		{
			Best = Index;
			BestDistance = R;
		}
	}
	return Best;
}

FReply SMwhAccentMap::OnMouseMove(const FGeometry& G, const FPointerEvent& Event)
{
	const int32 Zone = ZoneAt(G, FVector2f(Event.GetScreenSpacePosition()));
	if (Zone != HoverZone)
	{
		HoverZone = Zone;
		if (Zone != INDEX_NONE)
		{
			MwhUi::SetTip(FText::FromString(GZones[Zone].Label));
		}
		else
		{
			MwhUi::ClearTip(MwhUi::GetTip());
		}
	}
	if (Zone != INDEX_NONE)
	{
		MwhUi::MoveTip(FVector2f(Event.GetScreenSpacePosition()));
	}
	return FReply::Unhandled();
}

void SMwhAccentMap::OnMouseLeave(const FPointerEvent& Event)
{
	SLeafWidget::OnMouseLeave(Event);
	HoverZone = INDEX_NONE;
	MwhUi::ClearTip(MwhUi::GetTip());
}

FReply SMwhAccentMap::OnMouseButtonUp(const FGeometry& G, const FPointerEvent& Event)
{
	if (Event.GetEffectingButton() == EKeys::LeftMouseButton)
	{
		const int32 Zone = ZoneAt(G, FVector2f(Event.GetScreenSpacePosition()));
		if (Zone != INDEX_NONE)
		{
			OnSelected.ExecuteIfBound(GZones[Zone].Region);
			return FReply::Handled();
		}
	}
	return FReply::Unhandled();
}

// -------------------------------------------------------------------------------------------------------------------
// The teeth diagram

void SMwhTeethDiagram::Construct(const FArguments& InArgs)
{
	Handles = InArgs._Handles;
	Scale = InArgs._Scale;
	Selected = InArgs._Selected;
	OnGetValue = InArgs._OnGetValue;
	OnBegin = InArgs._OnBegin;
	OnChanged = InArgs._OnChanged;
	OnCommitted = InArgs._OnCommitted;
}

FBox2f SMwhTeethDiagram::BoxOf(int32 Index, const FVector2f& Size) const
{
	const FHandle& H = Handles[Index];
	// (from the picture's middle: the picture is 320 x 260 at the scale, at the widget's left)
	const FVector2f Middle = FVector2f(160.f, 130.f) * Scale;
	const FVector2f BoxSize = (H.bVertical ? FVector2f(20.f, 90.f) : FVector2f(90.f, 20.f)) * Scale;
	const FVector2f TopLeft = Middle + H.Offset * Scale;
	return FBox2f(TopLeft, TopLeft + BoxSize);
}

int32 SMwhTeethDiagram::OnPaint(const FPaintArgs&, const FGeometry& G, const FSlateRect&, FSlateWindowElementList& Out, int32 LayerId, const FWidgetStyle&, bool) const
{
	const FVector2f S = FVector2f(G.GetLocalSize());
	DrawPicture(Out, LayerId, G, Brush, TEXT("Teeth/teeth-preview"), FVector2f::ZeroVector, FVector2f(320.f, 260.f) * Scale);
	for (int32 Index = 0; Index < Handles.Num(); ++Index)
	{
		const FHandle& H = Handles[Index];
		const FBox2f Box = BoxOf(Index, S);
		const FVector2f C = (Box.Min + Box.Max) * 0.5f;
		const bool bHeld = Dragging == Index;
		const bool bHot = HoverHandle == Index || Selected.Get(INDEX_NONE) == Index;
		const float Ring = 24.f * Scale;
		if (bHeld)
		{
			// the held handle: the bar it travels along and the dot where it is (the Creator's thumb, its pressed picture)
			const FVector2f A = H.bVertical ? FVector2f(C.X, Box.Max.Y) : FVector2f(Box.Min.X, C.Y);
			const FVector2f B = H.bVertical ? FVector2f(C.X, Box.Min.Y) : FVector2f(Box.Max.X, C.Y);
			TArray<FVector2f> Line = { A, B };
			FSlateDrawElement::MakeLines(Out, LayerId + 1, G.ToPaintGeometry(), Line, ESlateDrawEffect::None, FLinearColor::White, true, 2.f);
			const float Range = H.Max - H.Min;
			const float T = Range > 0.f ? FMath::Clamp((OnGetValue.IsBound() ? OnGetValue.Execute(Index) : H.Min) - H.Min, 0.f, Range) / Range : 0.f;
			const FVector2f Thumb = FMath::Lerp(A, B, T);
			DrawPicture(Out, LayerId + 3, G, Brush, TEXT("Teeth/teeth-handler-pressed"), Thumb - FVector2f(13.f * Scale + 2.f), FVector2f(26.f * Scale + 4.f));
		}
		// the ring: empty at rest, full while held (blue under the pointer)
		DrawPicture(Out, LayerId + 2, G, Brush, bHeld ? TEXT("Teeth/teeth-preview-circle-pressed") : TEXT("Teeth/teeth-preview-elipse"), C - FVector2f(Ring * 0.5f), FVector2f(Ring),
			bHot && !bHeld ? MwhUi::AccentBlue : FLinearColor::White);
		if (!bHeld)
		{
			// the arrow along the handle's axis
			DrawPicture(Out, LayerId + 4, G, Brush, TEXT("Teeth/teeth-preview-arrow"), C - FVector2f(7.f * Scale, 3.f * Scale), FVector2f(14.f * Scale, 6.f * Scale),
				FLinearColor::White, H.bVertical ? -UE_HALF_PI : 0.f);
		}
	}
	return LayerId + 5;
}

int32 SMwhTeethDiagram::HandleAt(const FGeometry& G, const FVector2f& ScreenPosition) const
{
	const FVector2f Local = FVector2f(G.AbsoluteToLocal(FVector2D(ScreenPosition)));
	const FVector2f S = FVector2f(G.GetLocalSize());
	int32 Best = INDEX_NONE;
	float BestDistance = TNumericLimits<float>::Max();
	for (int32 Index = 0; Index < Handles.Num(); ++Index)
	{
		const FBox2f Box = BoxOf(Index, S);
		if (Box.IsInside(Local))
		{
			const float D = FVector2f::Distance(Local, (Box.Min + Box.Max) * 0.5f);
			if (D < BestDistance)
			{
				Best = Index;
				BestDistance = D;
			}
		}
	}
	return Best;
}

void SMwhTeethDiagram::SetFromPointer(const FGeometry& G, const FVector2f& ScreenPosition)
{
	if (Dragging == INDEX_NONE)
	{
		return;
	}
	const FVector2f Local = FVector2f(G.AbsoluteToLocal(FVector2D(ScreenPosition)));
	const FBox2f Box = BoxOf(Dragging, FVector2f(G.GetLocalSize()));
	const FHandle& H = Handles[Dragging];
	// (across: left is the least; up: the bottom is the least, as the Creator's slider turned a quarter)
	const float T = H.bVertical ? (Box.Max.Y - Local.Y) / FMath::Max(1.f, Box.Max.Y - Box.Min.Y) : (Local.X - Box.Min.X) / FMath::Max(1.f, Box.Max.X - Box.Min.X);
	OnChanged.ExecuteIfBound(Dragging, FMath::Lerp(H.Min, H.Max, FMath::Clamp(T, 0.f, 1.f)));
}

FReply SMwhTeethDiagram::OnMouseButtonDown(const FGeometry& G, const FPointerEvent& Event)
{
	if (Event.GetEffectingButton() != EKeys::LeftMouseButton)
	{
		return FReply::Unhandled();
	}
	const int32 Index = HandleAt(G, FVector2f(Event.GetScreenSpacePosition()));
	if (Index == INDEX_NONE)
	{
		return FReply::Unhandled();
	}
	Dragging = Index;
	OnBegin.ExecuteIfBound(Index);
	SetFromPointer(G, FVector2f(Event.GetScreenSpacePosition()));
	return FReply::Handled().CaptureMouse(SharedThis(this));
}

FReply SMwhTeethDiagram::OnMouseMove(const FGeometry& G, const FPointerEvent& Event)
{
	if (Dragging != INDEX_NONE && HasMouseCapture())
	{
		SetFromPointer(G, FVector2f(Event.GetScreenSpacePosition()));
		return FReply::Handled();
	}
	const int32 Hover = HandleAt(G, FVector2f(Event.GetScreenSpacePosition()));
	if (Hover != HoverHandle)
	{
		HoverHandle = Hover;
		if (Hover != INDEX_NONE)
		{
			MwhUi::SetTip(Handles[Hover].Label);
		}
		else
		{
			MwhUi::ClearTip(MwhUi::GetTip());
		}
	}
	if (Hover != INDEX_NONE)
	{
		MwhUi::MoveTip(FVector2f(Event.GetScreenSpacePosition()));
	}
	return FReply::Unhandled();
}

FReply SMwhTeethDiagram::OnMouseButtonUp(const FGeometry& G, const FPointerEvent& Event)
{
	if (Dragging != INDEX_NONE && Event.GetEffectingButton() == EKeys::LeftMouseButton)
	{
		Dragging = INDEX_NONE;
		OnCommitted.ExecuteIfBound();
		return FReply::Handled().ReleaseMouseCapture();
	}
	return FReply::Unhandled();
}

void SMwhTeethDiagram::OnMouseLeave(const FPointerEvent& Event)
{
	SLeafWidget::OnMouseLeave(Event);
	if (Dragging == INDEX_NONE)
	{
		HoverHandle = INDEX_NONE;
		MwhUi::ClearTip(MwhUi::GetTip());
	}
}
