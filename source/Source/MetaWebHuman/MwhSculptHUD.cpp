#include "MwhSculptHUD.h"

#include "Camera/PlayerCameraManager.h"
#include "CanvasItem.h"
#include "CanvasTypes.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "GlobalRenderResources.h"
#include "Engine/Font.h"
#include "Engine/Texture2D.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Components/SkeletalMeshComponent.h"
#include "MwhAnimTypes.h"
#include "MwhBodyTypes.h"
#include "MwhCreatorWidgets.h"
#include "MwhFaceAppearance.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhPerf.h"
#include "MwhSculptPlayerController.h"

namespace
{
	const FLinearColor Ink(0.92f, 0.93f, 0.95f, 1.0f);
	const FLinearColor InkDim(0.70f, 0.72f, 0.76f, 0.9f);
	// (the Creator's AccentBlue, #26BBFF, the colour of its hotkey values; the toasts and the sculpt handles' highlight)
	const FLinearColor Accent = FLinearColor::FromSRGBColor(FColor(0x26, 0xBB, 0xFF));
	const FLinearColor Shade(0.02f, 0.02f, 0.03f, 0.55f);
	// (the Creator's markers, M_MoveTool_Gizmo's and M_SculptTool_Gizmo's own colours in linear light: under the pointer, and while dragged)
	const FLinearColor MarkerHover(0.178f, 0.176f, 1.0f, 1.0f);
	const FLinearColor MarkerDrag(0.449f, 0.448f, 1.0f, 1.0f);

	TAutoConsoleVariable<int32> CVarHandleHover(TEXT("mwh.Handles.HoverColor"), 1,
		TEXT("Head Transform's dots and Head Sculpt's landmarks: 1: the one under the pointer turns blue and a dragged one a lighter blue, as in the Creator. "
			"0 (before cycle 8): only a dragged or picked one changes its colour, and the dots stay while a part of the gizmo is dragged"));
}

void AMwhSculptHUD::DrawCircle(const FVector2D& Center, float Radius, const FLinearColor& Color)
{
	Canvas->K2_DrawPolygon(nullptr, Center, FVector2D(Radius, Radius), 24, Color);
}

void AMwhSculptHUD::DrawDisc(const FVector2D& Center, float Radius, const FLinearColor& Color)
{
	// one translucent shape (a triangle fan, and a rim that fades out over a pixel and a half): no overlapping pieces, so the fill is the same
	// everywhere, and the edge is smooth (the Creator's manipulator is a picture with smooth edges)
	// (a small dot, the Blend ring's centre, 49 of them a frame, needs few segments; a large disc, the dragged handle's, more)
	const int32 Segments = FMath::Clamp(int32(Radius * 3.0f), 12, 72);
	const float Feather = FMath::Min(0.75f, Radius * 0.35f);
	FLinearColor Clear = Color;
	Clear.A = 0.0f;
	TArray<FCanvasUVTri>& Tris = Shape.TriangleList;
	Tris.Reset();
	Tris.Reserve(Segments * 3);
	for (int32 K = 0; K < Segments; ++K)
	{
		const double A0 = UE_TWO_PI * K / Segments;
		const double A1 = UE_TWO_PI * (K + 1) / Segments;
		const FVector2D D0(FMath::Cos(A0), FMath::Sin(A0)), D1(FMath::Cos(A1), FMath::Sin(A1));
		FCanvasUVTri Tri;
		Tri.V0_UV = Tri.V1_UV = Tri.V2_UV = FVector2D::ZeroVector;
		Tri.V0_Pos = Center;
		Tri.V1_Pos = Center + D0 * (Radius - Feather);
		Tri.V2_Pos = Center + D1 * (Radius - Feather);
		Tri.V0_Color = Tri.V1_Color = Tri.V2_Color = Color;
		Tris.Add(Tri);
		// (the rim: two triangles from the full edge to the clear one)
		FCanvasUVTri A, B;
		A.V0_UV = A.V1_UV = A.V2_UV = B.V0_UV = B.V1_UV = B.V2_UV = FVector2D::ZeroVector;
		A.V0_Pos = Center + D0 * (Radius - Feather); A.V0_Color = Color;
		A.V1_Pos = Center + D0 * (Radius + Feather); A.V1_Color = Clear;
		A.V2_Pos = Center + D1 * (Radius - Feather); A.V2_Color = Color;
		B.V0_Pos = Center + D1 * (Radius - Feather); B.V0_Color = Color;
		B.V1_Pos = Center + D0 * (Radius + Feather); B.V1_Color = Clear;
		B.V2_Pos = Center + D1 * (Radius + Feather); B.V2_Color = Clear;
		Tris.Add(A);
		Tris.Add(B);
	}
	DrawShape();
}

void AMwhSculptHUD::DrawShape()
{
	Shape.Texture = GWhiteTexture;
	Shape.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(Shape);
}

void AMwhSculptHUD::DrawQuad(const FVector2D* Corners, const FLinearColor& Color)
{
	TArray<FCanvasUVTri>& Tris = Shape.TriangleList;
	Tris.Reset();
	for (int32 Half = 0; Half < 2; ++Half)
	{
		FCanvasUVTri Tri;
		Tri.V0_UV = Tri.V1_UV = Tri.V2_UV = FVector2D::ZeroVector;
		Tri.V0_Pos = Corners[0];
		Tri.V1_Pos = Corners[Half + 1];
		Tri.V2_Pos = Corners[Half + 2];
		Tri.V0_Color = Tri.V1_Color = Tri.V2_Color = Color;
		Tris.Add(Tri);
	}
	DrawShape();
}

namespace
{
	/** A triangle with a colour at each corner, for the canvas's list */
	void AddCanvasTriangle(TArray<FCanvasUVTri>& Tris, const FVector2D& A, const FLinearColor& ColorA, const FVector2D& B, const FLinearColor& ColorB, const FVector2D& C,
		const FLinearColor& ColorC)
	{
		FCanvasUVTri& Tri = Tris.AddDefaulted_GetRef();
		Tri.V0_UV = Tri.V1_UV = Tri.V2_UV = FVector2D::ZeroVector;
		Tri.V0_Pos = A;
		Tri.V1_Pos = B;
		Tri.V2_Pos = C;
		Tri.V0_Color = ColorA;
		Tri.V1_Color = ColorB;
		Tri.V2_Color = ColorC;
	}

	/** Half the width a solid shape's edge fades over (pixels) */
	constexpr double EdgeFade = 0.6;
}

void AMwhSculptHUD::DrawConvex(TArray<FVector2D> Points, const FLinearColor& Color)
{
	// the outline: the points' convex hull, two chains from the leftmost point to the rightmost and back (Andrew)
	Points.Sort([](const FVector2D& A, const FVector2D& B) { return A.X < B.X || (A.X == B.X && A.Y < B.Y); });
	TArray<FVector2D> Hull;
	for (int32 Chain = 0; Chain < 2 && Points.Num() >= 3; ++Chain)
	{
		const int32 Start = Hull.Num();
		for (int32 Step = 0; Step < Points.Num(); ++Step)
		{
			const FVector2D& P = Points[Chain == 0 ? Step : Points.Num() - 1 - Step];
			while (Hull.Num() >= Start + 2 && FVector2D::CrossProduct(Hull.Last() - Hull.Last(1), P - Hull.Last()) <= 0.0)
			{
				Hull.Pop(EAllowShrinking::No);
			}
			Hull.Add(P);
		}
		// (the end of one chain is the beginning of the other)
		Hull.Pop(EAllowShrinking::No);
	}
	const int32 Num = Hull.Num();
	if (Num < 3)
	{
		return;
	}
	// each corner a little inside the outline in full colour, and a little outside it clear
	FLinearColor Clear = Color;
	Clear.A = 0.0f;
	FVector2D Middle = FVector2D::ZeroVector;
	TArray<FVector2D> Full, Faded;
	for (int32 Corner = 0; Corner < Num; ++Corner)
	{
		const FVector2D Before = (Hull[Corner] - Hull[(Corner + Num - 1) % Num]).GetSafeNormal();
		const FVector2D After = (Hull[(Corner + 1) % Num] - Hull[Corner]).GetSafeNormal();
		const FVector2D Out0(Before.Y, -Before.X), Out1(After.Y, -After.X);
		const FVector2D Out = (Out0 + Out1).GetSafeNormal();
		const FVector2D Offset = Out * (EdgeFade / FMath::Max(FVector2D::DotProduct(Out, Out0), 0.35));
		Full.Add(Hull[Corner] - Offset);
		Faded.Add(Hull[Corner] + Offset);
		Middle += Hull[Corner] / double(Num);
	}
	TArray<FCanvasUVTri>& Tris = Shape.TriangleList;
	Tris.Reset();
	for (int32 Corner = 0; Corner < Num; ++Corner)
	{
		const int32 Next = (Corner + 1) % Num;
		AddCanvasTriangle(Tris, Middle, Color, Full[Corner], Color, Full[Next], Color);
		AddCanvasTriangle(Tris, Full[Corner], Color, Faded[Corner], Clear, Full[Next], Color);
		AddCanvasTriangle(Tris, Full[Next], Color, Faded[Corner], Clear, Faded[Next], Clear);
	}
	DrawShape();
}

void AMwhSculptHUD::DrawBand(const TArray<FVector2D>& Outer, const TArray<FVector2D>& Inner, int32 First, int32 Last, const FLinearColor& Color)
{
	FLinearColor Clear = Color;
	Clear.A = 0.0f;
	const FLinearColor* Colors[4] = { &Clear, &Color, &Color, &Clear };
	// (across the band at one step: clear a little outside its outer edge, full a little inside it, and the same at its inner edge)
	auto Across = [&Outer, &Inner](int32 Step, FVector2D (&Out)[4])
	{
		const FVector2D Width = Outer[Step] - Inner[Step];
		const FVector2D Fade = Width.GetSafeNormal() * FMath::Min(EdgeFade, Width.Size() * 0.35);
		Out[0] = Outer[Step] + Fade;
		Out[1] = Outer[Step] - Fade;
		Out[2] = Inner[Step] + Fade;
		Out[3] = Inner[Step] - Fade;
	};
	TArray<FCanvasUVTri>& Tris = Shape.TriangleList;
	Tris.Reset();
	for (int32 Step = First; Step < Last && Outer.IsValidIndex(Step + 1) && Inner.IsValidIndex(Step + 1); ++Step)
	{
		FVector2D A[4], B[4];
		Across(Step, A);
		Across(Step + 1, B);
		for (int32 Strip = 0; Strip < 3; ++Strip)
		{
			AddCanvasTriangle(Tris, A[Strip], *Colors[Strip], B[Strip], *Colors[Strip], A[Strip + 1], *Colors[Strip + 1]);
			AddCanvasTriangle(Tris, A[Strip + 1], *Colors[Strip + 1], B[Strip], *Colors[Strip], B[Strip + 1], *Colors[Strip + 1]);
		}
	}
	if (!Tris.IsEmpty())
	{
		DrawShape();
	}
}

void AMwhSculptHUD::DrawEngineGizmo(const AMwhSculptPlayerController& PC, float S)
{
	// The engine's mesh gizmo (CombinedTransformGizmo.cpp, its default draw mode): X red, Y green, Z blue (AxisDisplayInfo::GetAxisColor, linear), the part
	// under the pointer pure yellow (GizmoRenderingUtil.cpp). A ring shows its quarter towards the camera at three quarters of the light, and while it is held
	// the whole ring in its own colour
	const AMwhSculptPlayerController::FGizmoView& G = PC.GetGizmoView();
	const FLinearColor Axis[3] = { FLinearColor(0.594f, 0.0197f, 0.0f), FLinearColor(0.1349f, 0.3959f, 0.0f), FLinearColor(0.0251f, 0.207f, 0.85f) };
	const FLinearColor Yellow(1.0f, 1.0f, 0.0f);
	auto Lit = [&G, &Yellow](int32 Part, const FLinearColor& Base) { return G.Active == Part || (G.Active == INDEX_NONE && G.Hover == Part) ? Yellow : Base; };
	switch (G.Mode)
	{
	case AMwhSculptPlayerController::EGizmoMode::Translate:
	{
		TArray<int32, TInlineAllocator<6>> Order = { 0, 1, 2, 3, 4, 5 };
		Order.Sort([&G](int32 A, int32 B) { return G.Depth[A] > G.Depth[B]; });
		for (const int32 Part : Order)
		{
			if (G.bHidden[Part] && G.Active != Part)
			{
				continue;
			}
			if (Part >= 3)
			{
				// (the planes are XY, XZ and YZ: each in the colour of the axis across it)
				DrawConvex(TArray<FVector2D>(G.Plane[Part - 3], 4), Lit(Part, Axis[5 - Part]));
				continue;
			}
			const FLinearColor Color = Lit(Part, Axis[Part]);
			const FVector2D Direction = (G.HeadBase[Part] - G.Origin).GetSafeNormal();
			const FVector2D Side = FVector2D(-Direction.Y, Direction.X) * 2.4 * S;
			DrawConvex({ G.Origin + Side, G.HeadBase[Part] + Side, G.HeadBase[Part] - Side, G.Origin - Side }, Color);
			DrawConvex(G.Head[Part], Color);
		}
		break;
	}
	case AMwhSculptPlayerController::EGizmoMode::Rotate:
		for (int32 K = 0; K < 3; ++K)
		{
			const bool bHeld = G.Active == K;
			if (G.bHidden[K] && !bHeld)
			{
				continue;
			}
			FLinearColor Color = bHeld ? Axis[K] : Lit(K, Axis[K]);
			Color.A = bHeld || G.Hover != K || G.Active != INDEX_NONE ? 0.75f : 1.0f;
			const int32 First = bHeld ? 0 : G.Arc[K];
			DrawBand(G.RingOuter[K], G.RingInner[K], First, bHeld ? AMwhSculptPlayerController::FGizmoView::RingSteps : First + AMwhSculptPlayerController::FGizmoView::QuarterSteps, Color);
		}
		break;
	case AMwhSculptPlayerController::EGizmoMode::Scale:
		DrawConvex(G.Box, Lit(6, FLinearColor(0.7f, 0.7f, 0.7f)));
		break;
	default:
		break;
	}
}

void AMwhSculptHUD::DrawTransformGizmo(const AMwhSculptPlayerController& PC, float S)
{
	// The engine's transform gizmo as the Creator's Move tool shows it on a picked region: X red, Y green, Z blue, the part the pointer is on (or
	// holds) yellow. Translate: three arrows and the three plane squares between them; Rotate: a ring round each axis; Uniform Scale: a box at the
	// centre with a stub and a small box on each axis
	const AMwhSculptPlayerController::FGizmoView& G = PC.GetGizmoView();
	if (!G.bShown)
	{
		return;
	}
	if (G.bEngineLook)
	{
		DrawEngineGizmo(PC, S);
		return;
	}
	const FLinearColor Axis[3] = { FLinearColor::FromSRGBColor(FColor(0xE5, 0x39, 0x35)), FLinearColor::FromSRGBColor(FColor(0x43, 0xA0, 0x47)),
		FLinearColor::FromSRGBColor(FColor(0x1E, 0x88, 0xE5)) };
	const FLinearColor Yellow = FLinearColor::FromSRGBColor(FColor(0xFD, 0xD8, 0x35));
	auto Lit = [&G, &Yellow](int32 Part, const FLinearColor& Base) { return G.Active == Part || (G.Active == INDEX_NONE && G.Hover == Part) ? Yellow : Base; };
	const float Line = 2.0f * S;
	switch (G.Mode)
	{
	case AMwhSculptPlayerController::EGizmoMode::Translate:
		for (int32 P = 0; P < 3; ++P)
		{
			if (G.bHidden[3 + P] && G.Active != 3 + P)
			{
				continue;
			}
			// (the plane squares first, under the arrows)
			FLinearColor Fill;
			if (G.Active == 3 + P || G.Hover == 3 + P)
			{
				Fill = Yellow;
			}
			else
			{
				const int32 Pairs[3][2] = { { 0, 1 }, { 0, 2 }, { 1, 2 } };
				Fill = (Axis[Pairs[P][0]] + Axis[Pairs[P][1]]) * 0.5f;
			}
			Fill.A = 0.45f;
			DrawQuad(G.Plane[P], Fill);
			for (int32 K = 0; K < 4; ++K)
			{
				DrawLine(float(G.Plane[P][K].X), float(G.Plane[P][K].Y), float(G.Plane[P][(K + 1) % 4].X), float(G.Plane[P][(K + 1) % 4].Y), FLinearColor(Fill.R, Fill.G, Fill.B, 0.9f), 1.0f);
			}
		}
		for (int32 K = 0; K < 3; ++K)
		{
			if (G.bHidden[K] && G.Active != K)
			{
				continue;
			}
			const FLinearColor Color = Lit(K, Axis[K]);
			const FVector2D Direction = (G.Tip[K] - G.Origin).GetSafeNormal();
			const FVector2D Side(-Direction.Y, Direction.X);
			const FVector2D Base = G.Tip[K] - Direction * 11.0 * S;
			DrawLine(float(G.Origin.X), float(G.Origin.Y), float(Base.X), float(Base.Y), Color, Line);
			// the arrow head: a filled triangle
			const FVector2D Head[4] = { G.Tip[K], Base + Side * 5.0 * S, Base - Side * 5.0 * S, G.Tip[K] };
			DrawQuad(Head, Color);
		}
		break;
	case AMwhSculptPlayerController::EGizmoMode::Rotate:
		for (int32 K = 0; K < 3; ++K)
		{
			const FLinearColor Color = Lit(K, Axis[K]);
			for (int32 Step = 0; (!G.bHidden[K] || G.Active == K) && Step + 1 < G.Ring[K].Num(); ++Step)
			{
				DrawLine(float(G.Ring[K][Step].X), float(G.Ring[K][Step].Y), float(G.Ring[K][Step + 1].X), float(G.Ring[K][Step + 1].Y), Color, Line);
			}
		}
		break;
	case AMwhSculptPlayerController::EGizmoMode::Scale:
	{
		const FLinearColor Color = Lit(6, FLinearColor(0.85f, 0.85f, 0.85f));
		for (int32 K = 0; K < 3; ++K)
		{
			const FVector2D Stub = G.Origin + (G.Tip[K] - G.Origin) * 0.6;
			DrawLine(float(G.Origin.X), float(G.Origin.Y), float(Stub.X), float(Stub.Y), Color, Line);
			const FVector2D Box[4] = { Stub + FVector2D(-4, -4) * S, Stub + FVector2D(4, -4) * S, Stub + FVector2D(4, 4) * S, Stub + FVector2D(-4, 4) * S };
			DrawQuad(Box, Color);
		}
		const FVector2D Box[4] = { G.Origin + FVector2D(-7, -7) * S, G.Origin + FVector2D(7, -7) * S, G.Origin + FVector2D(7, 7) * S, G.Origin + FVector2D(-7, 7) * S };
		DrawQuad(Box, Color);
		break;
	}
	default:
		break;
	}
}

void AMwhSculptHUD::DrawRing(const FVector2D& Center, float Radius, const FLinearColor& Color, float Thickness)
{
	const int32 Segments = 48;
	for (int32 K = 0; K < Segments; ++K)
	{
		const double A0 = UE_TWO_PI * K / Segments;
		const double A1 = UE_TWO_PI * (K + 1) / Segments;
		DrawLine(float(Center.X + FMath::Cos(A0) * Radius), float(Center.Y + FMath::Sin(A0) * Radius),
			float(Center.X + FMath::Cos(A1) * Radius), float(Center.Y + FMath::Sin(A1) * Radius), Color, Thickness);
	}
}

void AMwhSculptHUD::DrawAnnulus(const FVector2D& Center, float Outer, float Inner, const FLinearColor& Color)
{
	// one translucent shape (strips of triangles between circles): no overlapping pieces, so the ring is the same colour all round. Its two edges
	// fade out over a pixel and a half, so they are smooth: the circles are the faded outer edge, the full outer edge, the full inner edge and the
	// faded inner edge (a thin ring is all fade)
	// (a segment per pixel of radius: a 28 px ring is 28 segments, its corners 0.2 px off the circle)
	const int32 Segments = FMath::Clamp(int32(Outer), 24, 64);
	const float Feather = FMath::Min(0.75f, (Outer - Inner) * 0.35f);
	FLinearColor Clear = Color;
	Clear.A = 0.0f;
	const float Radii[4] = { Outer + Feather, Outer - Feather, Inner + Feather, Inner - Feather };
	const FLinearColor* Colors[4] = { &Clear, &Color, &Color, &Clear };
	TArray<FCanvasUVTri>& Tris = Shape.TriangleList;
	Tris.Reset();
	Tris.Reserve(Segments * 6);
	for (int32 K = 0; K < Segments; ++K)
	{
		const double A0 = UE_TWO_PI * K / Segments;
		const double A1 = UE_TWO_PI * (K + 1) / Segments;
		const FVector2D D0(FMath::Cos(A0), FMath::Sin(A0)), D1(FMath::Cos(A1), FMath::Sin(A1));
		for (int32 Band = 0; Band < 3; ++Band)
		{
			const FVector2D O0 = Center + D0 * Radii[Band], O1 = Center + D1 * Radii[Band];
			const FVector2D I0 = Center + D0 * Radii[Band + 1], I1 = Center + D1 * Radii[Band + 1];
			FCanvasUVTri A, B;
			A.V0_Pos = O0; A.V1_Pos = O1; A.V2_Pos = I0;
			A.V0_Color = A.V1_Color = *Colors[Band]; A.V2_Color = *Colors[Band + 1];
			B.V0_Pos = I0; B.V1_Pos = O1; B.V2_Pos = I1;
			B.V0_Color = *Colors[Band + 1]; B.V1_Color = *Colors[Band]; B.V2_Color = *Colors[Band + 1];
			for (FCanvasUVTri* Tri : { &A, &B })
			{
				Tri->V0_UV = Tri->V1_UV = Tri->V2_UV = FVector2D::ZeroVector;
				Tris.Add(*Tri);
			}
		}
	}
	DrawShape();
}

float AMwhSculptHUD::DrawInfos(const FString& Title, const TArray<TPair<FString, FString>>& Rows, float X, float Y, const FLinearColor& KeyColor,
	const FLinearColor& ValueColor, float Scale)
{
	// The Creator's DrawInfos (FMetaHumanCharacterViewportClient): the title at X, then each row: its key (and a colon) right-aligned to X and its
	// value from X
	UFont* Large = GEngine->GetLargeFont();
	UFont* Small = GEngine->GetMediumFont();
	const float TitleH = MeasureText(Large, Title, 1.0f * Scale).Y;
	DrawTextAt(Title, Large, X, Y, 1.0f * Scale, KeyColor, false);
	float Top = Y + TitleH + 8.0f * Scale;
	const float Scale2 = 0.95f * Scale;
	for (const TPair<FString, FString>& Row : Rows)
	{
		const FString Key = Row.Key.IsEmpty() ? FString(TEXT(":")) : Row.Key + TEXT(":");
		const FVector2f KeySize = MeasureText(Small, Key, Scale2);
		const float KeyW = KeySize.X, KeyH = KeySize.Y;
		DrawTextAt(Key, Small, X - KeyW - 3.0f * Scale, Top, Scale2, KeyColor, false);
		DrawTextAt(Row.Value, Small, X + 3.0f * Scale, Top, Scale2, ValueColor, false);
		Top += KeyH + 3.0f * Scale;
	}
	return Top - Y;
}

void AMwhSculptHUD::DrawTextAt(const FString& Text, UFont* Font, float X, float Y, float Scale, const FLinearColor& Color, bool bCentered)
{
	const float W = MeasureText(Font, Text, Scale).X;
	const float Left = bCentered ? X - W * 0.5f : X;
	// a soft shadow keeps text readable over a bright background
	Canvas->SetDrawColor(FColor(0, 0, 0, 160));
	DrawTextLine(Text, Font, Left + 1.5f * Scale, Y + 1.5f * Scale, Scale, W);
	Canvas->SetDrawColor(Color.ToFColor(true));
	DrawTextLine(Text, Font, Left, Y, Scale, W);
}

namespace
{
	TAutoConsoleVariable<int32> CVarHudTextKept(TEXT("mwh.Hud.TextKept"), 1,
		TEXT("The overlay's texts: 1 (the default) keeps each text's measured size from frame to frame and draws a text that fits as one line; "
			"0 measures and wraps every text every frame, as UCanvas::DrawText does (the same picture; for comparisons)"),
		ECVF_Default);
}

FVector2f AMwhSculptHUD::MeasureText(const UFont* Font, const FString& Text, float Scale)
{
	if (CVarHudTextKept.GetValueOnGameThread() == 0)
	{
		float W = 0.0f, H = 0.0f;
		Canvas->TextSize(Font, Text, W, H, Scale, Scale);
		return FVector2f(W, H);
	}
	FTextSizeKey Key;
	Key.Text = Text;
	Key.Font = Font;
	Key.Scale = Scale;
	if (const FVector2f* Kept = TextSizes.Find(Key))
	{
		return *Kept;
	}
	// (texts that change every frame, a readout's numbers, would fill the map: it starts again)
	if (TextSizes.Num() >= 1024)
	{
		TextSizes.Reset();
	}
	float W = 0.0f, H = 0.0f;
	Canvas->TextSize(Font, Text, W, H, Scale, Scale);
	return TextSizes.Add(MoveTemp(Key), FVector2f(W, H));
}

void AMwhSculptHUD::DrawTextLine(const FString& Text, UFont* Font, float X, float Y, float Scale, float Width)
{
	// UCanvas::DrawText first wraps the text to the canvas's width, which measures it again glyph by glyph (two more of those passes for each
	// text and its shadow: a third of the game thread's HUD time, Docs/CYCLE5.md, Performance 2). A text that fits in the room it has, with
	// no line break and no blank at either end, comes out of that pass as one line, itself; it is drawn here as DrawText draws that line.
	// Any other text takes DrawText's own way
	const float Room = Canvas->ClipX - (Canvas->OrgX + X);
	const bool bOneLine = !Text.IsEmpty() && Width > 0.f && Width < 0.9f * Room && !FChar::IsWhitespace(Text[0]) && !FChar::IsWhitespace(Text[Text.Len() - 1])
		&& !Text.Contains(TEXT("\n"), ESearchCase::CaseSensitive) && !Text.Contains(TEXT("\r"), ESearchCase::CaseSensitive);
	if (!bOneLine || !Font || !Canvas->Canvas || CVarHudTextKept.GetValueOnGameThread() == 0)
	{
		Canvas->DrawText(Font, Text, X, Y, Scale, Scale);
		return;
	}
	FCanvasTextItem Item(FVector2D::ZeroVector, FText::FromString(Text), Font, Canvas->DrawColor);
	Item.Scale = FVector2D(Scale, Scale);
	Item.BlendMode = SE_BLEND_Translucent;
	Canvas->Canvas->DrawItem(Item, Canvas->OrgX + X, Canvas->OrgY + Y);
}

void AMwhSculptHUD::DrawSpinner(const FVector2D& Center, float Radius, float Scale)
{
	const int32 Dots = 12;
	const double Turn = FMath::Fmod(FPlatformTime::Seconds() * 0.9, 1.0);
	for (int32 Dot = 0; Dot < Dots; ++Dot)
	{
		const double Angle = (double(Dot) / Dots) * UE_TWO_PI;
		// the lit dot runs round; the others fade behind it
		const double Behind = FMath::Fmod(Turn - double(Dot) / Dots + 1.0, 1.0);
		const float Alpha = float(0.15 + 0.85 * FMath::Pow(1.0 - Behind, 3.0));
		const FVector2D P = Center + FVector2D(FMath::Cos(Angle), FMath::Sin(Angle)) * Radius;
		DrawCircle(P, 3.2f * Scale, FLinearColor(Ink.R, Ink.G, Ink.B, Alpha));
	}
}

void AMwhSculptHUD::DrawHUD()
{
	Super::DrawHUD();
	AMwhSculptPlayerController* PC = Cast<AMwhSculptPlayerController>(GetOwningPlayerController());
	if (!PC || !Canvas)
	{
		return;
	}
	const AMwhLiveFace* Face = PC->GetFace();
	const float S = PC->GetUiScale();
	const float W = Canvas->ClipX;
	const float H = Canvas->ClipY;
	UFont* Large = GEngine->GetLargeFont();
	UFont* Medium = GEngine->GetMediumFont();
	if (PC->IsHoldCapturePending() || PC->IsPicturePending())
	{
		return;   // (the frame the hold freezes, or a picture is taken of: the scene only)
	}
	// The hold: the last complete character, frozen, while the next one is put together (its loading sign is drawn on it)
	if (UTexture2D* Held = PC->GetHoldTexture())
	{
		Canvas->K2_DrawTexture(Held, FVector2D::ZeroVector, FVector2D(W, H), FVector2D::ZeroVector, FVector2D::UnitVector,
			FLinearColor::White, BLEND_Opaque);
	}

	if (!PC->GetStartFailureText().IsEmpty())
	{
		return;   // (the start cannot finish: the controller's card says so, with Reload, where this overlay would spin on)
	}
	if (!Face || (Face->GetStatus() == AMwhLiveFace::EStatus::Loading && !PC->IsEarlyView()))
	{
		// the face model takes seconds to start (much longer on the web): say so, and show that it is working
		DrawRect(FLinearColor(0.0f, 0.0f, 0.0f, 0.35f), 0.0f, H * 0.5f - 90.0f * S, W, 180.0f * S);
		DrawSpinner(FVector2D(W * 0.5f, H * 0.5f - 30.0f * S), 22.0f * S, S);
		DrawTextAt(TEXT("Loading the MetaHuman face model"), Large, W * 0.5f, H * 0.5f + 8.0f * S, 1.15f * S, Ink, true);
		const int32 Seconds = Face ? FMath::FloorToInt32(Face->GetLoadingSeconds()) : 0;
		DrawTextAt(FString::Printf(TEXT("%d s"), Seconds), Medium, W * 0.5f, H * 0.5f + 42.0f * S, 1.0f * S, InkDim, true);
		return;
	}
	if (Face->GetStatus() == AMwhLiveFace::EStatus::Failed)
	{
		DrawRect(FLinearColor(0.15f, 0.0f, 0.0f, 0.6f), 0.0f, H * 0.5f - 60.0f * S, W, 120.0f * S);
		// (the model's own reason is in the log: MWH face)
		DrawTextAt(TEXT("The face model could not start"), Large, W * 0.5f, H * 0.5f - 24.0f * S, 1.1f * S, Ink, true);
		DrawTextAt(TEXT("Reload the page to try again. If it keeps happening, your browser or graphics card may not support the Creator."), Medium,
			W * 0.5f, H * 0.5f + 12.0f * S, 1.0f * S, InkDim, true);
		return;
	}
	if (!PC->IsHudShown())
	{
		return;
	}

	// the Debug menu's bones, whether the overlay's texts are on or off (not over a frozen frame, as the handles below)
	if (!PC->IsHolding() || PC->IsHoldQuiet())
	{
		DrawBones(*PC, *Face, S);
	}

	// Handles (Blend and Sculpt): the primary action of those panels. The Blend panel's are the Creator's Blend manipulators (M_BlendTool_Gizmo, read
	// back from the Creator's own viewport, Saved/R5/ui/creator_blend): a hollow ring and a small centre dot, white at a fifth of the light, one
	// size (1.8 cm x the Manipulator Size) for every face and body handle, no change under the pointer (its material has no Hover). The Sculpt panel's are dots
	// with a dark edge that turn blue under the pointer; the one a button just turned the camera to pulses.
	const TArray<AMwhSculptPlayerController::FHandle>& Handles = PC->GetHandles();
	const int32 Active = PC->GetActiveGizmo();
	// (a part of the transform gizmo under the pointer is what a press takes: then no dot is lit)
	const int32 Hover = PC->GetGizmoView().Hover == INDEX_NONE ? PC->GetHoverGizmo() : INDEX_NONE;
	const AMwhSculptPlayerController::FBlendView& Blend = PC->GetBlendView();
	const bool bBlendPanel = PC->GetPanel() == EMwhPanel::Blend;
	// (the ring's light: the Creator's 20 % in linear light, over the picture it is about this much in the display's own)
	const FLinearColor RestLight(1.0f, 1.0f, 1.0f, 0.45f);
	// (not over a frozen frame: the hold's picture is the character before the change, the handles the character after it)
	if (PC->AreHandlesDrawn())
	{
		const int32 Pulse = PC->GetPulseHandle();
		// (the handle a button just turned the camera to: a ring that grows out of it and fades)
		auto DrawPulse = [this, PC, S](const FVector2D& At, float Radius)
		{
			const float Wave = FMath::Frac(float(FPlatformTime::Seconds()) * 1.4f);
			DrawRing(At, Radius + (4.0f + 26.0f * Wave) * S, FLinearColor(Accent.R, Accent.G, Accent.B, PC->GetPulsePhase() * (1.0f - Wave)), 2.5f * S);
		};
		// the Creator's Hide While Dragging (on by default, in its Sculpt tool): while one handle is dragged, the others are not drawn
		const bool bHideOthers = !bBlendPanel && PC->bHideWhileDragging && Active != INDEX_NONE && !PC->IsHandlePending();
		// (a part of the transform gizmo held: every dot goes, the picked region's too, as in the Creator's Move tool)
		const bool bGizmoHeld = PC->GetGizmoView().bShown && PC->GetGizmoView().Active != INDEX_NONE;
		const bool bHideAll = bGizmoHeld && PC->bHideWhileDragging && CVarHandleHover.GetValueOnGameThread() != 0;
		for (int32 Index = 0; Index < Handles.Num(); ++Index)
		{
			const AMwhSculptPlayerController::FHandle& Handle = Handles[Index];
			if (!Handle.bVisible || bHideAll || (Blend.bActive && Index == Active) || (bHideOthers && Index != Active))
			{
				continue;
			}
			if (bBlendPanel)
			{
				// (the ring's stroke is a fifth of its radius in the Creator's picture, measured from its capture)
				DrawAnnulus(Handle.Screen, Handle.Radius, Handle.Radius * 0.79f, RestLight);
				DrawDisc(Handle.Screen, FMath::Max(Handle.Radius * 0.16f, 0.8f), RestLight);
				if (Index == Pulse)
				{
					DrawPulse(Handle.Screen, Handle.Radius);
				}
				continue;
			}
			// Head Sculpt's landmarks: with Ctrl held the one under the pointer is red, the Creator's marked state (a click removes it); Head Transform's
			// picked region (Translate, Rotate, Scale) stays lit under its gizmo
			const bool bLandmark = PC->AreLandmarksShown();
			const bool bMarked = bLandmark && PC->IsLandmarkToggleHeld() && (Index == Hover || !PC->IsLandmarkPreviewOn());
			const bool bPicked = !bLandmark && Index == PC->GetSelectedGizmo() && PC->GetGizmoMode() != AMwhSculptPlayerController::EGizmoMode::ScreenSpace;
			const FLinearColor Red(1.0f, 0.18f, 0.15f, 1.0f);
			const bool bHot = Index == Active || Index == Hover || bPicked;
			// (the dot's size is the controller's, which picks within it). As the Creator draws them (read back from its viewport, Saved/TOOLS/creator_dots.png):
			// the Move tool's a grey disc (sRGB 174 as the capture reads, over skin and hair 150 to 179; 0.42 in linear light) inside a translucent dark ring, the Sculpt tool's landmark a thin hollow ring with a dark edge; the one
			// under the pointer (or picked for its gizmo) turns blue, a dragged one a lighter blue, a marked landmark red
			const float R = Handle.Radius > 0.0f ? Handle.Radius : 6.5f * S;
			const bool bPressed = Index == Active || bPicked;
			const bool bHoverColor = CVarHandleHover.GetValueOnGameThread() != 0;
			const FLinearColor Lit = Index == Active || (bPicked && bGizmoHeld) ? MarkerDrag : MarkerHover;
			if (Index == Pulse)
			{
				DrawPulse(Handle.Screen, R);
			}
			if (bLandmark)
			{
				// (a ring 7 px across: a 1.2 px light stroke between two fainter dark edges, the middle clear)
				const float Ring = R - 0.7f * S;
				DrawAnnulus(Handle.Screen, Ring + 1.8f * S, Ring - 1.2f * S, FLinearColor(0.0f, 0.0f, 0.0f, 0.33f));
				DrawAnnulus(Handle.Screen, Ring + 0.6f * S, Ring - 0.6f * S, bMarked ? Red : bHoverColor && bHot ? Lit
					: bPressed ? FLinearColor(0.30f, 0.30f, 1.0f, 1.0f) : FLinearColor(0.72f, 0.72f, 0.72f, 0.95f));
			}
			else
			{
				DrawDisc(Handle.Screen, R + 3.5f * S, FLinearColor(0.0f, 0.0f, 0.0f, 0.30f));
				DrawDisc(Handle.Screen, R, bHoverColor && bHot ? Lit : bPressed ? FLinearColor(0.62f, 0.55f, 0.95f, 1.0f) : FLinearColor(0.42f, 0.42f, 0.42f, 1.0f));
			}
			if (bHot || Index == Pulse)
			{
				const FString Label = bPicked ? FString() : PC->GetHandleLabel(Index);   // (the region under its own gizmo needs no name: it would sit over the arrows)
				if (!Label.IsEmpty())
				{
					float TW = 0.0f, TH = 0.0f;
					{ const FVector2f Measured = MeasureText(Medium, Label, 0.9f * S); TW = Measured.X; TH = Measured.Y; }
					const float PillX = float(Handle.Screen.X) + R + 8.0f * S;
					const float PillY = float(Handle.Screen.Y) - TH * 0.5f - 3.0f * S;
					DrawRect(FLinearColor(0.0f, 0.0f, 0.0f, 0.72f), PillX, PillY, TW + 14.0f * S, TH + 6.0f * S);
					DrawTextAt(Label, Medium, PillX + 7.0f * S, PillY + 3.0f * S, 0.9f * S, Ink, false);
				}
			}
		}
		// Ctrl over bare skin in Head Sculpt: the line that stands where a click would add a landmark
		if (const AMwhSculptPlayerController::FLandmarkSpot& Spot = PC->GetLandmarkSpot(); Spot.bShown)
		{
			DrawLine(float(Spot.From.X), float(Spot.From.Y), float(Spot.To.X), float(Spot.To.Y), FLinearColor(1.0f, 0.0f, 0.0f, 1.0f), 1.5f * S);
		}
		// pressed, but the blend cannot start yet (the presets or the body are still arriving): the handle says it is waiting
		if (PC->IsHandlePending() && Handles.IsValidIndex(Active) && Handles[Active].bVisible)
		{
			DrawSpinner(Handles[Active].Screen, 16.0f * S, 0.8f * S);
		}
	}

	// The Move tool's gizmo on the picked region (Translate, Rotate, Scale)
	if (PC->GetPanel() == EMwhPanel::Sculpt && (!PC->IsHolding() || PC->IsHoldQuiet()))
	{
		DrawTransformGizmo(*PC, S);
	}
	// Show Measurements (the Creator's default on): the contour of each pinned measurement drawn in cyan over the body, as its Body Params tool
	// draws them (UMetaHumanCharacterEditorBodyModelTool::Render, SDPG_MAX: in front of the mesh)
	if (PC->GetPanel() == EMwhPanel::Body && PC->bShowMeasurements && !PC->IsHolding() && Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Ready)
	{
		for (const TArray<FVector>& Contour : Face->GetBodyContoursWorld())
		{
			// (each point projected once, as the handles are: the engine's own call builds the whole view again for every point)
			FVector2D A = FVector2D::ZeroVector, B = FVector2D::ZeroVector;
			float Depth = 0.0f;
			bool bHasA = false;
			for (const FVector& Point : Contour)
			{
				const bool bHasB = PC->ProjectToScreen(Point, B, Depth);
				if (bHasA && bHasB)
				{
					DrawLine(float(A.X), float(A.Y), float(B.X), float(B.Y), FLinearColor(0.0f, 1.0f, 1.0f, 1.0f), 1.5f * S);
				}
				A = B;
				bHasA = bHasB;
			}
		}
	}

	// The blend circle, as the Creator draws it (UMetaHumanCharacterEditorMeshBlendTool, M_AncestryCircle, M_CatalogItem, M_CatalogHandler; its viewport
	// read back in Saved/R5/ui/creator_blend): a thin white ring 9 cm x Size round the dragged handle, three items on it at 90, 210 and 330
	// degrees and one where the handle began, each a circle in a quad 1.8 cm x Size across: a thin ring while its weight is 0, the hole closing as
	// the weight rises, the colour from dark grey to white (the three presets' weights, and the centre's 1 - their sum), and the handle a full
	// disc where the pointer is. No spokes, no names, no text: nothing else is drawn.
	if (Blend.bActive)
	{
		const float Ring = Blend.Radius;
		const float ItemR = 0.1f * Ring;
		constexpr float MinCircle = 0.0642860f;
		auto DrawItem = [this, ItemR](const FVector2D& At, float Weight)
		{
			const float W = FMath::Clamp(Weight, 0.0f, 1.0f);
			// (ColorLow 0.12 linear, ColorHigh 1; here the display's own grey: dark to white)
			const float Grey = FMath::Lerp(0.5f, 0.9f, W);
			DrawAnnulus(At, ItemR, ItemR * FMath::Lerp(1.0f - 2.0f * MinCircle, 0.0f, W), FLinearColor(Grey, Grey, Grey, FMath::Lerp(0.6f, 1.0f, W)));
		};
		// the ring: 0.09 cm of a 9 cm ring (a hundredth of its radius), never thinner than a pixel and a third
		const float Line = FMath::Max(0.01f * Ring, 1.35f);
		DrawAnnulus(Blend.Center, Ring + 0.5f * Line, Ring - 0.5f * Line, FLinearColor(0.9f, 0.9f, 0.9f, 1.0f));
		float Sum = 0.0f;
		for (int32 Item = 0; Item < 3; ++Item)
		{
			const float Weight = Blend.Weights.IsValidIndex(Item) ? Blend.Weights[Item] : 0.0f;
			Sum += Weight;
			DrawItem(Blend.Center + AMwhSculptPlayerController::BlendItemDirection(Item) * Ring, Weight);
		}
		DrawItem(Blend.Center, 1.0f - Sum);
		DrawDisc(Blend.Handle, ItemR, FLinearColor(0.9f, 0.9f, 0.9f, 1.0f));
	}

	// The Creator's Status block (top left, under the toolbar's row) and Hotkeys block (top right of the picture beside the panel), drawn as its
	// viewport does (DrawInfos at x = 140 and at the width less 210, y = 20 there; under the toolbar row here), with the Overlay toggle
	float WaitTop = 56.0f * S;
	float PerfTop = 56.0f * S;
	if (PC->IsOverlayShown())
	{
		auto Resolution = [](bool bAvailable) { return bAvailable ? FString(TEXT("2k")) : FString(TEXT("Unavailable")); };
		TArray<TPair<FString, FString>> Status;
		const FString FourK = Face->GetAppearance() ? Face->GetAppearance()->FourKStatusText() : FString();
		// (the Creator names no sizes while the visitor's own maps are on)
		const bool bOwnMaps = Face->GetLook().SkinSettings.TextureMaterialOverrides.bEnableTextureOverrides;
		Status.Add({ TEXT("Texture Sources"), bOwnMaps ? FString(TEXT("Overrides")) : FourK.IsEmpty() ? FString(TEXT("Up to date")) : FourK });
		// (the face's maps as they are on the skin: the 2k set shows first, the 4k set when it has been swapped in)
		const FString FaceMaps = Face->GetAppearance() && Face->GetAppearance()->IsShowing4k() ? FString(TEXT("4k")) : Resolution(true);
		const bool bAnimMaps = Face->GetAppearance() && Face->GetAppearance()->GetShownAnimatedIndex() != INDEX_NONE;
		const bool bBody = Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Ready;
		if (!bOwnMaps)
		{
			Status.Add({ TEXT("Face"), FString::Printf(TEXT("Albedo: %s Normal: %s"), *FaceMaps, *FaceMaps) });
			Status.Add({ FString(), FString::Printf(TEXT("Cavity %s: Anim. Maps: %s"), *FaceMaps, bAnimMaps ? TEXT("1k") : TEXT("Unavailable")) });
			Status.Add({ TEXT("Body"), FString::Printf(TEXT("Albedo: %s Normal: %s"), *Resolution(bBody), *Resolution(bBody)) });
			Status.Add({ FString(), FString::Printf(TEXT("Cavity: %s, Masks: %s"), *Resolution(bBody), *Resolution(bBody)) });
		}
		Status.Add({ TEXT("Body Type"), Face->GetBodyType() == MwhBodyTypes::Blendable ? TEXT("Parametric") : TEXT("Fixed") });
		// (the rig that is on the face: one an edit has made stale drives nothing until the preview rigs again)
		Status.Add({ TEXT("Rig State"), Face->GetRigStatus() == AMwhLiveFace::ERigStatus::Rigging ? TEXT("Pending")
			: !Face->IsRigReady() ? TEXT("Unrigged") : Face->HasRigBlendShapes() ? TEXT("Joints and Blend Shapes") : TEXT("Joints Only") });
		const float StatusHeight = DrawInfos(TEXT("Status"), Status, 150.0f * S, 56.0f * S, FLinearColor::White, FLinearColor(0.5f, 0.5f, 0.5f, 1.0f), S);
		WaitTop = 56.0f * S + StatusHeight + 14.0f * S;

		TArray<TPair<FString, FString>> Hotkeys;
		Hotkeys.Add({ TEXT("Orbit Selection"), TEXT("CTRL + ALT + LMB Click") });
		Hotkeys.Add({ TEXT("Orbit"), TEXT("LMB Drag") });
		Hotkeys.Add({ TEXT("Pan"), TEXT("MMB") });
		Hotkeys.Add({ TEXT("Zoom"), TEXT("RMB Drag") });
		if (PC->GetPanel() == EMwhPanel::Blend)
		{
			Hotkeys.Add({ TEXT("SHIFT"), TEXT("blend all features") });
			Hotkeys.Add({ TEXT("SHIFT+CTRL"), TEXT("blend all head and body features") });
		}
		else if (PC->GetPanel() == EMwhPanel::HeadSculpt)
		{
			// (the Creator's Sculpt tool: FMetaHumanCharacterViewportClient::SetShortcuts)
			Hotkeys.Add({ TEXT("CTRL"), TEXT("toggle markers") });
		}
		PerfTop = 56.0f * S + DrawInfos(TEXT("Hotkeys"), Hotkeys, W - MwhUi::PanelWidth() * S - 210.0f * S, 56.0f * S, FLinearColor::White, Accent, S) + 14.0f * S;

		// the axes indicator the Creator's overlay draws at the foot of its viewport (X red, Y green, Z blue), turned with the camera
		if (PC->PlayerCameraManager)
		{
			const FRotationMatrix Camera(PC->PlayerCameraManager->GetCameraRotation());
			const FVector Right = Camera.GetUnitAxis(EAxis::Y), Up = Camera.GetUnitAxis(EAxis::Z);
			const FVector2D Origin(44.0f * S, H - 112.0f * S);
			const struct { FVector Axis; FLinearColor Color; const TCHAR* Name; } Axes[] = {
				{ FVector(1, 0, 0), FLinearColor(1.0f, 0.25f, 0.2f), TEXT("X") }, { FVector(0, 1, 0), FLinearColor(0.35f, 0.9f, 0.3f), TEXT("Y") },
				{ FVector(0, 0, 1), FLinearColor(0.3f, 0.55f, 1.0f), TEXT("Z") } };
			for (const auto& Axis : Axes)
			{
				const FVector2D End = Origin + FVector2D(FVector::DotProduct(Axis.Axis, Right), -FVector::DotProduct(Axis.Axis, Up)) * 26.0f * S;
				DrawLine(float(Origin.X), float(Origin.Y), float(End.X), float(End.Y), Axis.Color, 2.0f * S);
				DrawTextAt(Axis.Name, Medium, float(End.X) + (End.X >= Origin.X ? 3.0f : -11.0f) * S, float(End.Y) - 7.0f * S, 0.7f * S, Axis.Color, false);
			}
		}
	}

	// The viewport menu's Show FPS and Show Stats (Ctrl+Shift+H and Shift+L): the engine's own numbers for the frame. Show FPS is on by default,
	// one small grey line in the picture's bottom right corner (under the animation bar, beside the panel), so a visitor can say how fast the
	// page runs; Show Stats (off by default) is a block at the picture's top right under the Hotkeys block. The windows are half a second, so
	// the numbers can be read
	if (PC->IsFpsShown() || PC->IsStatsShown())
	{
		const FMwhPerfWindow Perf = FMwhPerf::Get().Window(0.5);
		const float RightX = W - MwhUi::PanelWidth() * S - 16.0f * S;
		float Y = PerfTop;
		if (PC->IsFpsShown())
		{
			const FString Text = FString::Printf(TEXT("FPS: %.1f (%.1f ms)"), Perf.Fps, Perf.FrameMs);
			float TextW = 0.0f, TextH = 0.0f;
			{ const FVector2f Measured = MeasureText(Medium, Text, 1.0f * S); TextW = Measured.X; TextH = Measured.Y; }
			DrawTextAt(Text, Medium, RightX - TextW, H - TextH - 8.0f * S, 1.0f * S, FLinearColor(0.78f, 0.78f, 0.78f, 0.9f), false);
		}
		if (PC->IsStatsShown())
		{
			int32 SizeX = 0, SizeY = 0;
			PC->GetViewportSize(SizeX, SizeY);
			const FString Scaled = Perf.bDynamicResolution ? FString::Printf(TEXT(" at %.0f %% (dynamic)"), Perf.Resolution * 100.0f) : FString();
			TArray<TPair<FString, FString>> Rows;
			Rows.Add({ TEXT("Frame"), FString::Printf(TEXT("%.1f ms (95th %.1f, longest %.0f)"), Perf.FrameMs, Perf.FrameP95Ms, Perf.FrameMaxMs) });
			Rows.Add({ TEXT("Game"), FString::Printf(TEXT("%.1f ms"), Perf.GameMs) });
			Rows.Add({ TEXT("Render"), FString::Printf(TEXT("%.1f ms"), Perf.RenderMs) });
			Rows.Add({ TEXT("GPU"), Perf.GpuMs > 0.0f ? FString::Printf(TEXT("%.1f ms"), Perf.GpuMs) : FString(TEXT("not timed by this browser")) });
			Rows.Add({ TEXT("Resolution"), FString::Printf(TEXT("%d x %d%s"), SizeX, SizeY, *Scaled) });
			// (a picture held a second display frame is the judder a moving body shows: the game missed that display frame)
			if (MwhPage::DisplayHz() > 0.f)
			{
				Rows.Add({ TEXT("Display"), FString::Printf(TEXT("%.1f Hz, %.1f pictures held twice a second"), MwhPage::DisplayHz(), MwhPage::HeldPicturesPerSecond()) });
			}
			float SolveMax = 0.f, SolveSum = 0.f, HairGame = 0.f;
			int32 Quality = 0, Grooms = 0;
			Face->GetHairSimFrame(SolveMax, SolveSum, HairGame, Quality, Grooms);
			if (Grooms > 0)
			{
				Rows.Add({ TEXT("Hair"), FString::Printf(TEXT("%d groom%s, solve %.1f ms, level %d"), Grooms, Grooms == 1 ? TEXT("") : TEXT("s"), SolveMax, Quality) });
			}
			const FMwhSecondaryFrame Sec = Face->GetSecondaryFrame();
			if (Sec.bActive)
			{
				Rows.Add({ TEXT("Body"), FString::Printf(TEXT("tissue %.2f ms, cloth %.2f ms"), Sec.FleshMs, Sec.ClothMs) });
			}
			DrawInfos(TEXT("Stats"), Rows, RightX - 300.0f * S, Y, FLinearColor::White, FLinearColor(0.75f, 0.75f, 0.75f, 1.0f), S);
		}
	}

	// Waits: one compact sign at the top left, under the Status block, never over the MetaHuman (the change it waits for stays in view):
	// what is being fetched or computed, and for how long that one has taken. The longer waits first: the body's first fetch, a
	// fixed body's fit, a rig, the preview's clips, a lighting change, a wardrobe fetch (only a fetch: a refit after an edit, or a
	// size worn before in this visit, is not one), past half a second so a fetch from the browser's cache does not flash it;
	// then the short ones (the full-detail evaluation after a release, a texture set, the outfit refitted to the body).
	FString Wait;
	double Seconds = -1.0;
	bool bShort = false;
	bool bBig = false;
	if (!PC->GetFailureText().IsEmpty())
	{
		// (a failed download: its text and Retry take the sign's place, the controller's notice row)
	}
	else if (!PC->GetConnectionText().IsEmpty())
	{
		// (what it waits for is the connection: the same row says so)
	}
	else if (Face->IsEarly())
	{
		// (the start's character can be looked at; what edits her is on its way. The panel's banner says so while it is open)
		Wait = TEXT("Loading the editing tools");
	}
	else if (PC->IsHolding() && !PC->IsHoldQuiet())
	{
		// a preset being put together: its name, what is on its way (the wardrobe's line names the body too) and the whole preset's
		// bytes as one figure; larger than the short waits' sign, as it is the longest wait a visitor has
		FString Detail = Face->IsWardrobeLoading() || Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Loading ? Face->GetWardrobeLoadingText(/*bWithBytes*/ false) : FString();
		Detail.RemoveFromStart(TEXT("Loading "));
		const FString Bytes = PC->GetHoldBytesText();
		Wait = FString::Printf(TEXT("Loading %s%s%s"), *PC->GetHoldLabel(), Detail.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(": %s"), *Detail),
			Bytes.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(" (%s)"), *Bytes));
		// no byte for a while: say so (the data worker tries again by itself; a failure shows where this sign is, with Retry)
		if (PC->GetHoldIdleSeconds() >= 8.0)
		{
			Wait += FString::Printf(TEXT("  -  connection problem, trying again (%d s)"), FMath::FloorToInt32(PC->GetHoldIdleSeconds()));
		}
		Seconds = PC->GetHoldSeconds();
		bBig = true;
	}
	else if (Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Loading)
	{
		// (the wardrobe's line names every fetch on its way, the body's among them, with their bytes: the panels show the same)
		Wait = Face->GetWardrobeLoadingText();
		Seconds = Face->GetWardrobeLoadingSeconds();
	}
	else if (Face->IsFitting())
	{
		Wait = TEXT("Fitting a parametric body to the fixed body");
		Seconds = Face->GetFitSeconds();
	}
	else if (Face->GetRigStatus() == AMwhLiveFace::ERigStatus::Rigging)
	{
		Wait = TEXT("Rigging the face for animation");
		Seconds = Face->GetRigSeconds();
	}
	else if (PC->GetPanel() == EMwhPanel::Preview && Face->IsPreviewLoading())
	{
		Wait = TEXT("Loading the animation");
	}
	else if (Face->GetAppearance() && Face->GetAppearance()->IsAnimatedMapsLoading())
	{
		// (the expression already plays; its skin creases come with these maps)
		Wait = TEXT("Loading the skin's wrinkle maps");
		Seconds = Face->GetAppearance()->AnimatedMapsLoadingSeconds();
	}
	else if (PC->IsEnvironmentLoading())
	{
		Wait = TEXT("Loading the lighting");
	}
	else if (Face->IsWardrobeLoading() && Face->GetWardrobeLoadingSeconds() > 0.5)
	{
		Wait = Face->GetWardrobeLoadingText();
		Seconds = Face->GetWardrobeLoadingSeconds();
	}
	else if (PC->IsFetching())
	{
		Wait = TEXT("Fetching");
		bShort = true;
	}
	else if (Face->GetOutfitFitSeconds() > 0.3)
	{
		Wait = TEXT("Fitting the outfit");
		bShort = true;
	}
	else if (Face->BusySeconds() > 0.2 && !Face->IsDragging() && !Face->IsBodyEditing())
	{
		Wait = TEXT("Updating");
		bShort = true;
	}
	if (!Wait.IsEmpty())
	{
		const FString Line = Seconds >= 0.0 ? FString::Printf(TEXT("%s   %d s"), *Wait, FMath::FloorToInt32(Seconds)) : Wait;
		float TW = 0.0f, TH = 0.0f;
		const float Size = (bBig ? 1.2f : 0.9f) * S;
		{ const FVector2f Measured = MeasureText(Medium, Line, Size); TW = Measured.X; TH = Measured.Y; }
		const float X = 36.0f * S, Y = WaitTop, Pad = 8.0f * S, Spin = (bBig ? 34.0f : 26.0f) * S;
		DrawRect(FLinearColor(0.0f, 0.0f, 0.0f, bShort ? 0.25f : 0.45f), X - Pad, Y, Spin + TW + 2.0f * Pad, TH + 2.0f * Pad);
		DrawSpinner(FVector2D(X + (bBig ? 12.0f : 9.0f) * S, Y + Pad + TH * 0.5f), (bBig ? 9.5f : 7.0f) * S, (bBig ? 0.75f : 0.55f) * S);
		DrawTextAt(Line, Medium, X + Spin, Y + Pad, Size, bShort ? InkDim : Ink, false);
	}
	// (a failed download, with its Retry, shows where this sign is: the controller's notice row, S0)

	// Hint: what this panel is for, in one line, then how to move around (the Creator's mouse map)
	const EMwhPanel P = PC->GetPanel();
	const bool bSlots = PC->HasBlendPreset();
	const TCHAR* Hint = P == EMwhPanel::Blend ? (bSlots ? TEXT("Drag a face or body handle towards a character to blend") : TEXT("Put a preset in a slot, then drag a handle"))
		: P == EMwhPanel::Sculpt ? (PC->GetGizmoMode() == AMwhSculptPlayerController::EGizmoMode::ScreenSpace ? TEXT("Drag a handle to reshape the face") : TEXT("Click a handle, then drag its gizmo"))
		: P == EMwhPanel::HeadSculpt ? TEXT("Drag a landmark; Ctrl + click adds or removes one")
		// (a fixed body has nothing to drag: its measurements are the model's until Perform Parametric Fit)
		: P == EMwhPanel::Body ? (Face->GetBodyType() != MwhBodyTypes::Blendable ? TEXT("Fit this body to the parametric model to shape it") : TEXT("Drag a measurement to shape the body"))
		: P == EMwhPanel::Preview ? TEXT("Pick an animation to see the face and body move")
		: P == EMwhPanel::Wardrobe ? TEXT("Pick hair, facial hair and clothes: a top, a bottom and shoes, or an outfit")
		: P == EMwhPanel::Characters ? TEXT("Pick a saved character to open it")
		: P == EMwhPanel::Costume ? TEXT("Change the colours of what is worn") : TEXT("MetaWebHuman");
	FString HintText = Hint;
	if (P == EMwhPanel::Preview && Face->GetPreviewClip() != INDEX_NONE)
	{
		// (an animation is on: what plays, not what to do to start one)
		const UMwhAnimLibrary* Library = Face->GetAnimLibrary();
		HintText = Library && Library->Clips.IsValidIndex(Face->GetPreviewClip())
			? FString::Printf(TEXT("%s: %s"), Face->IsAnimationPaused() ? TEXT("Paused") : TEXT("Playing"), *Library->Clips[Face->GetPreviewClip()].Name)
			: FString(TEXT("Pick another animation, or stop"));
	}
	if (P == EMwhPanel::Preview && Face->IsMocapDriving())
	{
		// (the webcam has the body: the clip waits)
		HintText = TEXT("Your camera moves the body");
	}
	// (what the panel is for, one line at the foot of the picture beside the panel: the Creator's tools carry their text in the panel)
	if (PC->IsOverlayShown() && HintText != TEXT("MetaWebHuman"))
	{
		DrawTextAt(HintText, Large, (W - MwhUi::PanelWidth() * S) * 0.5f, H - 112.0f * S, 0.95f * S, Ink, true);
	}
	// a message for what the visitor just tried ("put a preset in a slot first"), where they are looking
	if (PC->IsToastShown())
	{
		float TW = 0.0f, TH = 0.0f;
		{ const FVector2f Measured = MeasureText(Medium, PC->GetToast(), 1.05f * S); TW = Measured.X; TH = Measured.Y; }
		const float CX = (W - MwhUi::PanelWidth() * S) * 0.5f, CY = H * 0.5f - TH * 0.5f;
		DrawRect(FLinearColor(0.0f, 0.0f, 0.0f, 0.78f), CX - TW * 0.5f - 18.0f * S, CY - 10.0f * S, TW + 36.0f * S, TH + 20.0f * S);
		DrawTextAt(PC->GetToast(), Medium, CX, CY, 1.05f * S, Accent, true);
	}
	if (PC->IsSimplifiedView())
	{
		// (the web's mobile renderer: the notice said why at the start)
		DrawTextAt(TEXT("Simplified view: this GPU or browser cannot run the full Creator"), Medium, 36.0f * S, H - 48.0f * S, 0.95f * S, Accent, false);
	}
	// What this is: not Epic's tool (the page's cards say it too)
	DrawTextAt(MwhPage::Disclaimer(), Medium, 36.0f * S, H - 24.0f * S, 0.8f * S, InkDim, false);
}
