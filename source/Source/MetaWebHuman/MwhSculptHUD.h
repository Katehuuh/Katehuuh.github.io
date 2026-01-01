#pragma once

#include "CanvasItem.h"
#include "GameFramework/HUD.h"
#include "MwhSculptHUD.generated.h"

/** The sculpt screen's overlay: a loading sign until the face model is up, then the handles, a hint and two buttons */
UCLASS()
class METAWEBHUMAN_API AMwhSculptHUD : public AHUD
{
	GENERATED_BODY()

public:
	virtual void DrawHUD() override;

private:
	void DrawSpinner(const FVector2D& Center, float Radius, float Scale);
	void DrawRing(const FVector2D& Center, float Radius, const FLinearColor& Color, float Thickness);
	void DrawCircle(const FVector2D& Center, float Radius, const FLinearColor& Color);
	/** A translucent filled disc in one piece (a triangle fan) */
	void DrawDisc(const FVector2D& Center, float Radius, const FLinearColor& Color);
	void DrawTextAt(const FString& Text, UFont* Font, float X, float Y, float Scale, const FLinearColor& Color, bool bCentered);
	/** One line in the canvas's draw colour, as UCanvas::DrawText draws it; Width is the text's measured width */
	void DrawTextLine(const FString& Text, UFont* Font, float X, float Y, float Scale, float Width);
	/** A text's size on the canvas (UCanvas::TextSize), kept from frame to frame: measuring walks the text's glyphs, and each glyph asks the font
	 *  cache for its font again; a frame's texts are mostly the frame before's */
	FVector2f MeasureText(const UFont* Font, const FString& Text, float Scale);
	struct FTextSizeKey
	{
		FString Text;
		const UFont* Font = nullptr;
		float Scale = 1.f;
		bool operator==(const FTextSizeKey& Other) const { return Font == Other.Font && Scale == Other.Scale && Text.Equals(Other.Text, ESearchCase::CaseSensitive); }
		friend uint32 GetTypeHash(const FTextSizeKey& Key) { return HashCombineFast(HashCombineFast(FCrc::StrCrc32(*Key.Text), ::GetTypeHash(Key.Font)), ::GetTypeHash(Key.Scale)); }
	};
	TMap<FTextSizeKey, FVector2f> TextSizes;
	/** A filled ring between two radii, in one piece (the Creator's blend manipulators and drag circle) */
	void DrawAnnulus(const FVector2D& Center, float Outer, float Inner, const FLinearColor& Color);
	/** A translucent quad (two triangles; the corners in order round it) */
	void DrawQuad(const FVector2D* Corners, const FLinearColor& Color);
	/** The shape DrawDisc, DrawAnnulus and DrawQuad put together in Shape's triangles, drawn translucent in one piece */
	void DrawShape();
	/** The triangles of the shape being drawn, kept from one shape to the next: a frame of handles is many shapes */
	FCanvasTriangleItem Shape = FCanvasTriangleItem(FCanvasUVTri(), nullptr);
	/** The outline round these points (their convex hull), filled in one colour, its edge fading over about a pixel */
	void DrawConvex(TArray<FVector2D> Points, const FLinearColor& Color);
	/** The band between two outlines from one step to another, its two long edges fading as DrawConvex's */
	void DrawBand(const TArray<FVector2D>& Outer, const TArray<FVector2D>& Inner, int32 First, int32 Last, const FLinearColor& Color);
	/** The transform gizmo as the engine's meshes draw it (mwh.Gizmo.EngineLook) */
	void DrawEngineGizmo(const class AMwhSculptPlayerController& PC, float Scale);
	/** The Move tool's transform gizmo on the selected region (Translate, Rotate, Scale) */
	void DrawTransformGizmo(const class AMwhSculptPlayerController& PC, float Scale);
	/** The skeletons the Debug menu's Bones ask for (MwhSculptBones.cpp) */
	void DrawBones(const class AMwhSculptPlayerController& PC, const class AMwhLiveFace& Face, float Scale);
	/** The Creator's DrawInfos: a title at X, then rows of a key right-aligned to X and its value from X; returns the block's height */
	float DrawInfos(const FString& Title, const TArray<TPair<FString, FString>>& Rows, float X, float Y, const FLinearColor& KeyColor,
		const FLinearColor& ValueColor, float Scale);
};
