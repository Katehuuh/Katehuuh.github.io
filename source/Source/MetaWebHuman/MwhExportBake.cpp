// Follows Epic's own code or material graph step by step: under Epic's terms (the Unreal Engine EULA), not under this repository's MIT licence (LICENSE).
#include "MwhExportBake.h"

#include "Async/ParallelFor.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/Paths.h"
#include "MwhExport.h"
#include "MwhTextureReadback.h"
#include "Tasks/Task.h"
#include "UObject/SoftObjectPath.h"

namespace MwhBakeImpl
{
	using MwhExport::EBake;
	using MwhExport::FBakeValues;

	/** A layer: the material's texture parameter, or (no parameter) a texture the material always has */
	struct FSource
	{
		const TCHAR* Parameter;
		const TCHAR* Path;
	};

	/** A value the formula needs, and what the material has where nobody sets it */
	struct FScalar
	{
		const TCHAR* Name;
		float Default;
	};
	struct FColour
	{
		const TCHAR* Name;
		FVector3f Default;
	};

	const TCHAR* const Lookdev = TEXT("/Game/MetaWebHuman/Creator/Lookdev_UHM/");

	// (the order is the formulas': the constants below)
	enum : int32 { HeadSkin, HeadCavity, HeadChest, HeadChestCavity, HeadRegions1, HeadRegions2, HeadFreckles, HeadWet, HeadShade, HeadUnderwear, HeadUnderwearMask, HeadFoundation, HeadBlusher, HeadEyes,
		HeadLips };
	const FSource HeadSources[] = { { nullptr, nullptr }, { TEXT("Cavity"), nullptr }, { TEXT("Color_CHEST"), nullptr }, { TEXT("Cavity_Chest"), nullptr },
		{ nullptr, TEXT("Skin/Textures/T_SkinAccentRegions_001") }, { nullptr, TEXT("Skin/Textures/T_SkinAccentRegions_002") }, { TEXT("FrecklesMask"), nullptr }, { TEXT("Wet Mask"), nullptr },
		{ nullptr, TEXT("Skin/Textures/Skin_Regions/T_extra_shadows") }, { TEXT("Underwear_Chest_BaseColor"), nullptr }, { TEXT("Underwear_Mask"), nullptr },
		{ TEXT("Makeup FoundationConcealer Mask"), nullptr }, { TEXT("Makeup Blusher Mask"), nullptr }, { TEXT("Makeup EyeMask"), nullptr }, { TEXT("Makeup Lipstick Mask"), nullptr } };
	enum : int32 { BodySkin, BodyCavity, BodyHands, BodyUnderwear, BodyUnderwearMask };
	const FSource BodySources[] = { { TEXT("Basecolor"), nullptr }, { TEXT("Cavity"), nullptr }, { nullptr, TEXT("Skin/Textures/Skin_Regions/T_HandAdjustment_Region") },
		{ TEXT("Underwear_Body_BaseColor"), nullptr }, { TEXT("Underwear_Mask"), nullptr } };
	enum : int32 { TeethColor, TeethMasks1, TeethMasks2 };
	const FSource TeethSources[] = { { TEXT("BaseColor"), nullptr }, { nullptr, TEXT("Teeth/Textures/T_Teeth_Masks_001") }, { nullptr, TEXT("Teeth/Textures/T_Teeth_Masks_002") } };
	enum : int32 { EyesSclera, EyesPattern, EyesNoise, EyesPicker, EyesVeins };
	const FSource EyesSources[] = { { TEXT("Sclera Basecolor"), nullptr }, { TEXT("Iris Pattern Masks"), nullptr }, { nullptr, TEXT("Common/Textures/T_TilingNoise_001") },
		{ nullptr, TEXT("Eye/Textures/T_iris_color_picker") }, { nullptr, TEXT("Eye/Textures/T_Veins_D") } };

	// (the masks of the skin's regions come first: MaskRegions)
	const int32 NumHeadMasks = 10, NumBodyMasks = 4;
	enum : int32 { HeadSrmfNoise = NumHeadMasks, HeadSrmfCavity, HeadSrmfChestCavity, HeadSrmfWet, HeadSrmfUnderwearMask, HeadSrmfFoundation, HeadSrmfBlusher, HeadSrmfEyes, HeadSrmfLips };
	const FSource HeadSrmfSources[] = { { nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_face_A_1") }, { nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_face_B_1") },
		{ nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_face_C_1") }, { nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_face_D_1") },
		{ nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_face_E_1") }, { nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_face_F_1") },
		{ nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_face_G_1") }, { nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_face_H_1") },
		{ nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_body_A_1") }, { nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_body_B_1") },
		{ nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_noises_1") }, { TEXT("Cavity"), nullptr }, { TEXT("Cavity_Chest"), nullptr }, { TEXT("Wet Mask"), nullptr },
		{ TEXT("Underwear_Mask"), nullptr }, { TEXT("Makeup FoundationConcealer Mask"), nullptr }, { TEXT("Makeup Blusher Mask"), nullptr }, { TEXT("Makeup EyeMask"), nullptr },
		{ TEXT("Makeup Lipstick Mask"), nullptr } };
	enum : int32 { BodySrmfNoise = NumBodyMasks, BodySrmfCavity, BodySrmfHands, BodySrmfUnderwearMask };
	const FSource BodySrmfSources[] = { { nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_body_A_2") }, { nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_body_B_2") },
		{ nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_body_C_2") }, { nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_body_D_2") },
		{ nullptr, TEXT("Skin/Textures/Skin_Regions/Regular/T_region_noises_2") }, { TEXT("Cavity"), nullptr }, { nullptr, TEXT("Skin/Textures/Skin_Regions/T_HandAdjustment_Region") },
		{ TEXT("Underwear_Mask"), nullptr } };
	// (the size the Creator writes them in)
	const int32 SrmfSize = 2048;

	const FVector3f White(1.f, 1.f, 1.f);
	const FVector3f NailColour(0.08333f, 0.f, 0.00466f);

	const TCHAR* const Regions[] = { TEXT("Cheeks"), TEXT("Chin"), TEXT("Ears"), TEXT("Forehead"), TEXT("Lips"), TEXT("UnderEye"), TEXT("Nose"), TEXT("Scalp") };
	const TCHAR* const Makeups[] = { TEXT("Foundation"), TEXT("Concealer"), TEXT("Blusher"), TEXT("Eye Primary"), TEXT("Eye Secondary"), TEXT("Lipstick") };

	// which region each channel of a mask is; the material has a specular, a roughness and a fuzz for each. The head has the first ten masks, the body the last four
	const TCHAR* const MaskRegions[][4] = {
		{ TEXT("Face Scalp"), TEXT("Face Auricular Main"), TEXT("Face Auricular Inner"), TEXT("Face Auricular Outer") },
		{ TEXT("Face Frontal Main"), TEXT("Face Frontal BetweenBrows"), TEXT("Face Nasal Main"), TEXT("Face Nasal Bridge") },
		{ TEXT("Face Nasal Creases"), TEXT("Face Nasal Tip"), TEXT("Face Nasal Nostrils"), TEXT("Face Nasal Holes") },
		{ TEXT("Face Oral Main"), TEXT("Face Oral Corners"), TEXT("Face Oral Mustache"), TEXT("Face Oral Lip Lower") },
		{ TEXT("Face Oral Lip Upper"), TEXT("Face Oral Inner"), TEXT("Face Orbital Main"), TEXT("Face Orbital Eyelids Lower") },
		{ TEXT("Face Orbital Eyelids Upper"), TEXT("Face Orbital Eyelids Edge"), TEXT("Face Orbital Carenculas"), TEXT("Face Orbital Crowsfeet") },
		{ TEXT("Face Orbital Eyebags"), TEXT("Face Orbital Brows"), TEXT("Face Temporal Main"), TEXT("Face Temporal Beard") },
		{ TEXT("Face Temporal Temples"), TEXT("Face Temporal Chin"), TEXT("Face Temporal Cheeks"), nullptr },
		{ TEXT("Body"), TEXT("Body Chest"), TEXT("Body Neck Main"), TEXT("Body Neck Throat") },
		{ TEXT("Body Neck Back"), TEXT("Body Arms Main"), TEXT("Body Arms Top"), TEXT("Body Hands Main") },
		{ TEXT("Body Hands Palm"), TEXT("Body Hands Nails"), TEXT("Body Legs"), TEXT("Body Feet Main") },
		{ TEXT("Body Feet Sole"), TEXT("Body Feet Nails"), nullptr, nullptr } };

	/** A layer that is a mask of regions: its row in MaskRegions, else INDEX_NONE */
	int32 MaskRow(EBake Kind, int32 Layer)
	{
		if (Kind == EBake::HeadSrmf)
		{
			return Layer < NumHeadMasks ? Layer : INDEX_NONE;
		}
		return Kind == EBake::BodySrmf && Layer < NumBodyMasks ? int32(UE_ARRAY_COUNT(MaskRegions)) - NumBodyMasks + Layer : INDEX_NONE;
	}

	const FScalar SkinScalars[] = { { TEXT("rgain"), 0.f }, { TEXT("ggain"), 0.f }, { TEXT("bgain"), 0.f }, { TEXT("rbias"), 192.867f }, { TEXT("gbias"), 145.079f }, { TEXT("bbias"), 126.621f },
		{ TEXT("Basecolor Global Hue"), 0.f }, { TEXT("Basecolor Global Saturation"), 0.f }, { TEXT("Basecolor Global Value"), 1.f }, { TEXT("Show Top Underwear"), 0.f },
		{ TEXT("Use Texture Override"), 0.f } };
	const FColour SkinColours[] = { { TEXT("Basecolor Concavity Color Multiply"), FVector3f(0.93437f, 0.93437f, 0.93437f) }, { TEXT("Basecolor Convexity Color Multiply"), White },
		{ TEXT("Basecolor Micro Cavity Color Multiply"), White }, { TEXT("Basecolor Global Multiply"), White } };
	const FScalar BodyScalars[] = { { TEXT("Palm Lightness"), 0.75f }, { TEXT("Palm Tint"), 0.5f }, { TEXT("Palm Cavity Darkness"), 0.15f }, { TEXT("Fingernail Tint Intensity"), 0.f },
		{ TEXT("Toenail Tint Intensity"), 0.f } };
	const FColour BodyColours[] = { { TEXT("Fingernail Tint Color"), NailColour }, { TEXT("Toenail Tint Color"), NailColour } };
	const FScalar HeadScalars[] = { { TEXT("Freckles"), 0.f }, { TEXT("FrecklesDensity"), 0.f }, { TEXT("FrecklesStrength"), 0.5f }, { TEXT("FrecklesSaturation"), 0.5f }, { TEXT("FrecklesToneShift"), 0.5f },
		{ TEXT("Eyelashes Shadow"), 0.45f }, { TEXT("Mouth Occlusion"), 0.7f } };
	const FColour HeadColours[] = { { TEXT("Wet Color Multiply"), FVector3f(0.95f, 0.95f, 0.95f) } };
	const FScalar SrmfScalars[] = { { TEXT("Specular Noise Low Multiply"), 1.f }, { TEXT("Specular Noise Mid Multiply"), 1.f }, { TEXT("Specular Noise High Multiply"), 1.f },
		{ TEXT("Roughness Noise Low Multiply"), 1.f }, { TEXT("Roughness Noise Mid Multiply"), 1.f }, { TEXT("Roughness Noise High Multiply"), 1.f }, { TEXT("Fuzz Noise Low Multiply"), 1.f },
		{ TEXT("Fuzz Noise Mid Multiply"), 1.f }, { TEXT("Fuzz Noise High Multiply"), 1.f }, { TEXT("Specular Concavity Multiply"), 1.f }, { TEXT("Specular Convexity Multiply"), 1.f },
		{ TEXT("Specular Micro Cavity Multiply"), 1.f }, { TEXT("Roughness Concavity Multiply"), 1.f }, { TEXT("Roughness Convexity Multiply"), 1.f },
		{ TEXT("Roughness Micro Cavity Multiply"), 1.f }, { TEXT("Specular Global Offset"), 0.f }, { TEXT("Specular Global Multiply"), 1.f }, { TEXT("Roughness Global Offset"), 0.f },
		{ TEXT("Roughness Global Multiply"), 1.f }, { TEXT("Roughness UI Multiply"), 1.f }, { TEXT("Show Top Underwear"), 0.f }, { TEXT("Use Texture Override"), 0.f } };
	const FScalar HeadSrmfScalars[] = { { TEXT("Wet Specular Value"), 0.5f }, { TEXT("Wet Roughness Value"), 0.05f } };
	const FScalar BodySrmfScalars[] = { { TEXT("Fingernail Roughness"), 0.5f }, { TEXT("Toenail Roughness"), 0.5f }, { TEXT("Fingernail Metallic"), 0.f }, { TEXT("Toenail Metallic"), 0.f } };
	const FScalar TeethScalars[] = { { TEXT("Teeth Basecolor Hue"), 0.f }, { TEXT("Teeth Basecolor Saturation"), 0.f }, { TEXT("Teeth Basecolor Value"), 0.75f }, { TEXT("Gums Basecolor Hue"), -0.03f },
		{ TEXT("Gums Basecolor Saturation"), 0.03f }, { TEXT("Gums Basecolor Value"), 0.65f }, { TEXT("Tongue Basecolor Hue"), 0.f }, { TEXT("Tongue Basecolor Saturation"), 0.f },
		{ TEXT("Tongue Basecolor Value"), 1.f }, { TEXT("Plaque Basecolor Hue"), 0.f }, { TEXT("Plaque Basecolor Saturation"), 0.f }, { TEXT("Plaque Basecolor Value"), 1.f },
		{ TEXT("Gum Line Basecolor Hue"), 0.f }, { TEXT("Gum Line Basecolor Saturation"), 0.f }, { TEXT("Gum Line Basecolor Value"), 0.72f }, { TEXT("Plaque Amount"), 0.f },
		{ TEXT("Mouth Occlusion Amount"), 1.5f } };
	const FColour TeethColours[] = { { TEXT("Teeth Basecolor Multiply"), White }, { TEXT("Gums Basecolor Multiply"), White }, { TEXT("Tongue Basecolor Multiply"), White },
		{ TEXT("Plaque Basecolor Multiply"), White }, { TEXT("Gum Line Basecolor Multiply"), FVector3f(1.f, 0.80546f, 0.65f) }, { TEXT("Teeth Edge Color Multiply"), FVector3f(0.84688f, 0.9102f, 1.f) } };
	const FScalar EyesScalars[] = { { TEXT("Cornea Size"), 0.16f }, { TEXT("Corneal Limbus Size"), 0.055f }, { TEXT("Corneal Limbus Density"), 0.5f }, { TEXT("Corneal Limbus Softness"), 0.02f },
		{ TEXT("Corneal Limbus Softness Variation Strength"), 0.01f }, { TEXT("Corneal Limbus Softness Variation Scale"), 0.6f }, { TEXT("Corneal Limbus Softness Variation Rotation"), 0.0384f },
		{ TEXT("Sclera Rotation"), 0.f }, { TEXT("Sclera Transmission Spread"), 0.01f }, { TEXT("Sclera Transmission Variation Strength"), 0.02f },
		{ TEXT("Sclera Transmission Variation Scale"), 0.35f }, { TEXT("Sclera Transmission Variation Rotation"), 0.f }, { TEXT("Sclera Corner Size"), 0.2f }, { TEXT("Sclera Corner Softness"), 0.15f },
		{ TEXT("Sclera Corner Variation Strength"), 0.07f }, { TEXT("Sclera Corner Variation Scale"), 1.12f }, { TEXT("Sclera Corner Variation Rotation"), 0.f },
		{ TEXT("Sclera Gradient Mask Softness"), 0.2f }, { TEXT("Sclera Gradient Mask Position"), 0.f }, { TEXT("Sclera Irritation Veins Opacity"), 0.f }, { TEXT("Sclera Irritation Area Size"), 0.16f },
		{ TEXT("Sclera Irritation Area Softness"), 0.15f }, { TEXT("Sclera Irritation Variation Strength"), 0.005f }, { TEXT("Sclera Irritation Variation Scale"), 1.f },
		{ TEXT("Sclera Irritation Variation Rotation"), 0.f }, { TEXT("Refraction Depth Scale"), 1.f }, { TEXT("Pupil Shift X"), 0.f }, { TEXT("Pupil Shift Y"), 0.f }, { TEXT("Pupil Dilation"), 1.f },
		{ TEXT("Pupil Feather Softness"), 0.2f }, { TEXT("Pupil Feather Strength"), 0.f }, { TEXT("Iris Scale"), 1.f }, { TEXT("Iris Rotation"), 0.f }, { TEXT("Iris Primary Color Hue"), 0.5f },
		{ TEXT("Iris Primary Color Value"), 0.3f }, { TEXT("Iris Secondary Color Hue"), 0.4f }, { TEXT("Iris Secondary Color Value"), 0.3f }, { TEXT("Iris Color Hue Variation"), 0.1f },
		{ TEXT("Iris Color Value Variation"), 0.1f }, { TEXT("Iris Saturation Variation"), 0.f }, { TEXT("Iris Color Blend Coverage"), 1.f }, { TEXT("Iris Color Blend Coverage Softness"), 0.5f },
		{ TEXT("Iris Color Blend Switch"), 0.f }, { TEXT("Iris Shadow Details Amount"), 0.f }, { TEXT("Iris Global Saturation"), 1.f }, { TEXT("Limbal Ring Size"), 0.f },
		{ TEXT("Limbal Ring Softness"), 0.04f } };
	// (the misspelling is the material's)
	const FColour EyesColours[] = { { TEXT("Sclera Color Multiply"), White }, { TEXT("Sclera Transmission Color (Mult)"), White }, { TEXT("Corneal Limbus Color (Mult)"), White },
		{ TEXT("Sclera Corner Color (Mult)"), FVector3f(0.65f, 0.5525f, 0.5525f) }, { TEXT("Sclera Gradient Mask Color Multiply"), FVector3f(1.12f, 1.12f, 1.12f) },
		{ TEXT("Scela Irriration Bloodshot Color (Mult)"), White }, { TEXT("Iris Shadow Details Color"), FVector3f(0.23125f, 0.13397f, 0.00675f) }, { TEXT("Iris Color Multiply"), White },
		{ TEXT("Limbal Ring Color (Mult)"), White } };

	// -----------------------------------------------------------------------------------------------------------------
	// Small tools
	// -----------------------------------------------------------------------------------------------------------------

	FVector3f Rgb(const FLinearColor& Colour) { return FVector3f(Colour.R, Colour.G, Colour.B); }
	FVector3f Mix(const FVector3f& A, const FVector3f& B, float Alpha) { return A + (B - A) * Alpha; }
	float Mix1(float A, float B, float Alpha) { return A + (B - A) * Alpha; }
	float Clamp01(float Value) { return FMath::Clamp(Value, 0.f, 1.f); }
	FVector3f Clamp01(const FVector3f& Value) { return FVector3f(Clamp01(Value.X), Clamp01(Value.Y), Clamp01(Value.Z)); }
	float Smooth(float Value) { const float X = Clamp01(Value); return X * X * (3.f - 2.f * X); }
	/** The Desaturation node's grey */
	FVector3f Grey(const FVector3f& Colour) { const float Value = Colour.X * 0.3f + Colour.Y * 0.59f + Colour.Z * 0.11f; return FVector3f(Value, Value, Value); }

	/** The material editor's RgbToHsv and HsvToRgb (hue 0 to 1) */
	FVector3f ToHsv(const FVector3f& C)
	{
		const FVector4f P = C.Y < C.Z ? FVector4f(C.Z, C.Y, -1.f, 2.f / 3.f) : FVector4f(C.Y, C.Z, 0.f, -1.f / 3.f);
		const FVector4f Q = C.X < P.X ? FVector4f(P.X, P.Y, P.W, C.X) : FVector4f(C.X, P.Y, P.Z, P.X);
		const float Chroma = Q.X - FMath::Min(Q.W, Q.Y);
		return FVector3f(FMath::Abs((Q.W - Q.Y) / (6.f * Chroma + 1e-10f) + Q.Z), Chroma / (Q.X + 1e-10f), Q.X);
	}

	FVector3f FromHsv(const FVector3f& Hsv)
	{
		const float H = Hsv.X * 6.f;
		const FVector3f Hue(Clamp01(FMath::Abs(H - 3.f) - 1.f), Clamp01(2.f - FMath::Abs(H - 2.f)), Clamp01(2.f - FMath::Abs(H - 4.f)));
		return ((Hue - White) * Hsv.Y + White) * Hsv.Z;
	}

	/** Hue and saturation moved, the value and the colour multiplied: the block that every one of these materials has */
	struct FHsvAdjust
	{
		float Hue = 0.f;
		float Saturation = 0.f;
		float Value = 1.f;
		FVector3f Multiply = White;

		FVector3f operator()(const FVector3f& Colour) const
		{
			const FVector3f Hsv = ToHsv(Colour);
			return FromHsv(FVector3f(Hsv.X + Hue, Hsv.Y + Saturation, Hsv.Z * Value)) * Multiply;
		}
	};

	/** The material's values by name (every name in the tables above is there: CaptureBake) */
	struct FLookup
	{
		const FBakeValues& Values;

		float S(const FString& Name) const
		{
			const float* const Found = Values.Scalars.Find(FName(*Name));
			return Found ? *Found : 0.f;
		}
		FVector3f C(const FString& Name) const
		{
			const FVector3f* const Found = Values.Colors.Find(FName(*Name));
			return Found ? *Found : White;
		}
		FHsvAdjust Adjust(const FString& Prefix) const { return { S(Prefix + TEXT(" Hue")), S(Prefix + TEXT(" Saturation")), S(Prefix + TEXT(" Value")), C(Prefix + TEXT(" Multiply")) }; }
	};

	/** A layer looked up as the graphics card does it: bilinear, repeating at the edges, its colours made linear first */
	struct FSampler
	{
		const FBakeValues::FLayer& Layer;

		FLinearColor Texel(int32 X, int32 Y) const
		{
			const FColor Pixel = Layer.Pixels[Y * Layer.Width + X];
			return Layer.bSrgb ? FLinearColor::FromSRGBColor(Pixel) : Pixel.ReinterpretAsLinear();
		}

		FLinearColor operator()(float U, float V) const
		{
			const float X = U * Layer.Width - 0.5f, Y = V * Layer.Height - 0.5f;
			const int32 X0 = FMath::FloorToInt32(X), Y0 = FMath::FloorToInt32(Y);
			const float FracX = X - X0, FracY = Y - Y0;
			auto Wrap = [](int32 Index, int32 Num) { const int32 Rest = Index % Num; return Rest < 0 ? Rest + Num : Rest; };
			const int32 Left = Wrap(X0, Layer.Width), Right = Wrap(X0 + 1, Layer.Width), Top = Wrap(Y0, Layer.Height), Bottom = Wrap(Y0 + 1, Layer.Height);
			// (a layer of the map's own size is met in the middle of its pixels)
			if (FracX < 1e-3f && FracY < 1e-3f)
			{
				return Texel(Left, Top);
			}
			const FLinearColor Upper = Texel(Left, Top) * (1.f - FracX) + Texel(Right, Top) * FracX;
			const FLinearColor Lower = Texel(Left, Bottom) * (1.f - FracX) + Texel(Right, Bottom) * FracX;
			return Upper * (1.f - FracY) + Lower * FracY;
		}
	};

	/** Half the size, the mean of four pixels each (in linear light): what the graphics card's next mip is */
	void Halve(FBakeValues::FLayer& Layer)
	{
		const int32 Width = Layer.Width / 2, Height = Layer.Height / 2;
		// (in place: a pixel is written behind the ones still to be read)
		for (int32 Y = 0; Y < Height; ++Y)
		{
			for (int32 X = 0; X < Width; ++X)
			{
				const FColor* const Upper = Layer.Pixels.GetData() + 2 * Y * Layer.Width + 2 * X;
				const FColor* const Lower = Upper + Layer.Width;
				FColor Mean;
				if (Layer.bSrgb)
				{
					Mean = ((FLinearColor::FromSRGBColor(Upper[0]) + FLinearColor::FromSRGBColor(Upper[1]) + FLinearColor::FromSRGBColor(Lower[0]) + FLinearColor::FromSRGBColor(Lower[1]))
						* 0.25f).ToFColorSRGB();
				}
				else
				{
					Mean = FColor(uint8((Upper[0].R + Upper[1].R + Lower[0].R + Lower[1].R + 2) / 4), uint8((Upper[0].G + Upper[1].G + Lower[0].G + Lower[1].G + 2) / 4),
						uint8((Upper[0].B + Upper[1].B + Lower[0].B + Lower[1].B + 2) / 4), uint8((Upper[0].A + Upper[1].A + Lower[0].A + Lower[1].A + 2) / 4));
				}
				Layer.Pixels[Y * Width + X] = Mean;
			}
		}
		Layer.Width = Width;
		Layer.Height = Height;
		Layer.Pixels.SetNum(Width * Height);
	}

	/** One formula of the pixel's place in the list, U and V over the whole map */
	template <typename PixelType>
	void FillPixels(int32 Size, TArray<FColor>& Out, const PixelType& Pixel)
	{
		Out.SetNumUninitialized(Size * Size);
		ParallelFor(Size, [&Out, &Pixel, Size](int32 Y)
			{
				const float V = (Y + 0.5f) / Size;
				for (int32 X = 0; X < Size; ++X)
				{
					Out[Y * Size + X] = Pixel(Y * Size + X, (X + 0.5f) / Size, V);
				}
			});
	}

	/** One formula of a colour (in linear light) over the whole map */
	template <typename FormulaType>
	void Fill(int32 Size, TArray<FColor>& Out, const FormulaType& Formula)
	{
		FillPixels(Size, Out, [&Formula](int32, float U, float V)
			{
				const FVector3f Colour = Formula(U, V);
				return FLinearColor(Colour.X, Colour.Y, Colour.Z).ToFColorSRGB();
			});
	}

	// -----------------------------------------------------------------------------------------------------------------
	// The skin: what the head's and the body's formulas share
	// -----------------------------------------------------------------------------------------------------------------

	struct FSkin
	{
		FVector3f Gain, Bias, Concavity, Convexity, Micro;
		FHsvAdjust Global;
		float Top = 0.f;
		/** The body's colour is the visitor's own picture: no tone over it, no palms and nails, and the head's own maps go down to the chest's edge */
		bool bOwn = false;

		explicit FSkin(const FLookup& P)
			: Gain(FVector3f(P.S(TEXT("rgain")), P.S(TEXT("ggain")), P.S(TEXT("bgain"))) * (6.f / 255.f))
			, Bias(FVector3f(P.S(TEXT("rbias")), P.S(TEXT("gbias")), P.S(TEXT("bbias"))) * (1.f / 255.f) - Gain * 0.5f)
			, Concavity(P.C(TEXT("Basecolor Concavity Color Multiply")))
			, Convexity(P.C(TEXT("Basecolor Convexity Color Multiply")))
			, Micro(P.C(TEXT("Basecolor Micro Cavity Color Multiply")))
			, Global(P.Adjust(TEXT("Basecolor Global")))
			, Top(P.S(TEXT("Show Top Underwear")))
			, bOwn(P.S(TEXT("Use Texture Override")) > 0.5f)
		{
		}

		/** The skin tone on a body texture, whose middle grey is the tone itself */
		FVector3f Tone(const FLinearColor& Texture) const { return bOwn ? Rgb(Texture) : Rgb(Texture) * Gain + Bias; }

		FVector3f Cavity(const FVector3f& Colour, const FLinearColor& Mask) const
		{
			FVector3f Result = Mix(Colour, Colour * Concavity, Mask.R);
			Result = Mix(Result, Result * Convexity, Mask.G);
			return Mix(Result, Result * Micro, Mask.B);
		}
	};

	void Body(const FBakeValues& Values, TArray<FColor>& Out)
	{
		const FLookup P{ Values };
		const FSkin Skin(P);
		const FSampler Texture{ Values.Layers[BodySkin] }, Cavity{ Values.Layers[BodyCavity] }, Hands{ Values.Layers[BodyHands] }, Underwear{ Values.Layers[BodyUnderwear] },
			UnderwearMask{ Values.Layers[BodyUnderwearMask] };
		const float PalmHue = 0.01f + 0.03f * P.S(TEXT("Palm Tint")), PalmLightness = P.S(TEXT("Palm Lightness")), PalmCavity = P.S(TEXT("Palm Cavity Darkness"));
		const float Fingernail = P.S(TEXT("Fingernail Tint Intensity")), Toenail = P.S(TEXT("Toenail Tint Intensity"));
		const FVector3f FingernailColour = P.C(TEXT("Fingernail Tint Color")), ToenailColour = P.C(TEXT("Toenail Tint Color"));
		Fill(Values.Size, Out, [&](float U, float V)
			{
				const FLinearColor Dark = Cavity(U, V), Hand = Hands(U, V), Print = UnderwearMask(U, V);
				FVector3f Colour = Skin.Cavity(Skin.Tone(Texture(U, V)), Dark);
				// palms and soles: the darker the skin, the lighter and yellower they are beside it
				const float Palm = Skin.bOwn ? 0.f : Hand.R + Hand.B;
				if (Palm > 0.f)
				{
					const FVector3f Hsv = ToHsv(Colour);
					const float Depth = Clamp01((0.55f - Hsv.Z) * 2.f), Light = PalmLightness * Depth;
					const FVector3f Lighter = Clamp01(FromHsv(FVector3f(FMath::Clamp(PalmHue * Depth + Hsv.X, 0.01f, 0.04f), Hsv.Y - 0.2f * Light, Hsv.Z + 0.175f * Light)));
					const FVector3f Before = Colour;
					Colour = Mix(Colour, Lighter, Palm);
					Colour = Mix(Colour, Colour * Before, Dark.R * Palm * PalmCavity);
				}
				if (!Skin.bOwn)
				{
					Colour = Mix(Colour, FingernailColour, Fingernail * Hand.G);
					Colour = Mix(Colour, ToenailColour, Toenail * Hand.A);
				}
				Colour = Skin.Global(Colour);
				if (Print.G > 0.f || Print.R > 0.f)
				{
					const FVector3f Cloth = Rgb(Underwear(U, V));
					Colour = Mix(Mix(Colour, Cloth, Print.G), Cloth, Print.R * Skin.Top);
				}
				return Colour;
			});
	}

	void Head(const FBakeValues& Values, TArray<FColor>& Out)
	{
		const FLookup P{ Values };
		const FSkin Skin(P);
		auto Layer = [&Values](int32 Index) { return FSampler{ Values.Layers[Index] }; };
		const FSampler Face = Layer(HeadSkin), Cavity = Layer(HeadCavity), Chest = Layer(HeadChest), ChestCavity = Layer(HeadChestCavity), Regions1 = Layer(HeadRegions1), Regions2 = Layer(HeadRegions2),
			FreckleMask = Layer(HeadFreckles), Wet = Layer(HeadWet), Shade = Layer(HeadShade), Underwear = Layer(HeadUnderwear), UnderwearMask = Layer(HeadUnderwearMask);
		// the accents: each region's lightness, saturation and redness, 0.5 the skin as it is
		struct FAccent
		{
			float Lightness, Saturation, Redness;
		};
		FAccent Accents[UE_ARRAY_COUNT(Regions)];
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Regions); ++Index)
		{
			const FString Name = FString(TEXT("SA_")) + Regions[Index];
			Accents[Index] = { 0.8f + 0.4f * P.S(Name + TEXT("Lightness")), 0.6f + 0.8f * P.S(Name + TEXT("Saturation")), 0.5f + P.S(Name + TEXT("Redness")) };
		}
		const float Freckles = P.S(TEXT("Freckles")), FreckleLimit = FMath::Min(P.S(TEXT("FrecklesDensity")) + 0.05f, 1.f) * Freckles, FrecklePower = P.S(TEXT("FrecklesStrength")) + 1.f,
			FreckleGrey = 0.5f - P.S(TEXT("FrecklesSaturation"));
		const float Shift = (P.S(TEXT("FrecklesToneShift")) - 0.5f) * 0.1f, Turn = 3.f * (Shift >= 0.f ? Shift : 1.f + Shift);
		const FVector3f Turns(Clamp01(Turn), Clamp01(Turn - 1.f), Clamp01(Turn - 2.f));
		const FVector3f WetColour = P.C(TEXT("Wet Color Multiply"));
		const float LashShadow = 1.f - P.S(TEXT("Eyelashes Shadow")), MouthShadow = 1.f - P.S(TEXT("Mouth Occlusion"));
		FVector3f MakeupColours[UE_ARRAY_COUNT(Makeups)];
		float MakeupOpacities[UE_ARRAY_COUNT(Makeups)];
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Makeups); ++Index)
		{
			const FString Name = FString(TEXT("Makeup ")) + Makeups[Index];
			MakeupColours[Index] = P.C(Name + TEXT(" Color"));
			MakeupOpacities[Index] = P.S(Name + TEXT(" Opacity"));
		}
		Fill(Values.Size, Out, [&](float U, float V)
			{
				// the chest at the bottom of the head's map is a body texture; the two meet in the last tenth
				const float Up = Skin.bOwn ? 1.f : Clamp01((1.f - V / 0.985f) * 10.f);
				FVector3f Colour = Rgb(Face(U, V));
				FLinearColor Dark = Cavity(U, V);
				if (Up < 1.f)
				{
					Colour = Mix(Skin.Tone(Chest(U, V)), Colour, Up);
					const FLinearColor ChestDark = ChestCavity(U, V);
					Dark = ChestDark + (Dark - ChestDark) * Up;
				}
				Colour = Skin.Cavity(Colour, Dark);

				// the accents, on brightness and the two colour differences
				{
					const float Luma = Colour.X * 0.299f + Colour.Y * 0.587f + Colour.Z * 0.114f;
					const FVector3f Before(Luma, (Colour.Z - Luma) * 0.564f, (Colour.X - Luma) * 0.713f);
					const FLinearColor First = Regions1(U, V), Second = Regions2(U, V);
					const float Weights[UE_ARRAY_COUNT(Regions)] = { First.R, First.G, First.B, First.A, Second.R, Second.G, Second.B, Second.A };
					FVector3f After = Before;
					for (int32 Index = 0; Index < UE_ARRAY_COUNT(Regions); ++Index)
					{
						if (Weights[Index] > 0.f)
						{
							const FAccent& Accent = Accents[Index];
							const FVector3f Changed(Clamp01(Accent.Lightness * Before.X), FMath::Clamp(Accent.Saturation * Before.Y, -0.5f, 0.5f),
								FMath::Clamp(Accent.Saturation * Accent.Redness * Before.Z, -0.5f, 0.5f));
							After = Mix(After, Changed, Weights[Index]);
						}
					}
					Colour = Clamp01(FVector3f(After.X + 1.402f * After.Z, After.X - 0.34414f * After.Y - 0.71414f * After.Z, After.X + 1.772f * After.Y));
				}

				if (Freckles > 0.f)
				{
					const FLinearColor Mask = FreckleMask(U, V);
					if (Mask.G < FreckleLimit)
					{
						const FVector3f Deep(FMath::Pow(Colour.X, FrecklePower), FMath::Pow(Colour.Y, FrecklePower), FMath::Pow(Colour.Z, FrecklePower));
						FVector3f Hued = Mix(Deep, FVector3f(Deep.Z, Deep.X, Deep.Y), Turns.X);
						Hued = Mix(Hued, FVector3f(Deep.Y, Deep.Z, Deep.X), Turns.Y);
						Hued = Mix(Hued, Deep, Turns.Z);
						Colour = Mix(Mix(Hued, Grey(Hued), FreckleGrey), Colour, Mask.R);
					}
				}
				Colour = Skin.Global(Colour);

				if (Values.bMakeup)
				{
					const FLinearColor Base = Layer(HeadFoundation)(U, V), Lids = Layer(HeadEyes)(U, V);
					const float Weights[UE_ARRAY_COUNT(Makeups)] = { Base.R, Base.G, Layer(HeadBlusher)(U, V).G, Lids.R, Lids.G, Layer(HeadLips)(U, V).G };
					for (int32 Index = 0; Index < UE_ARRAY_COUNT(Makeups); ++Index)
					{
						Colour = Mix(Colour, MakeupColours[Index], Weights[Index] * MakeupOpacities[Index]);
					}
				}

				Colour = Mix(Colour, Colour * WetColour, Wet(U, V).R);
				const FLinearColor Shadow = Shade(U, V);
				Colour = Colour * Mix1(1.f, LashShadow, Shadow.R) * Mix1(1.f, MouthShadow, Shadow.G);
				const float Print = UnderwearMask(U, V).B * Skin.Top;
				return Print > 0.f ? Mix(Colour, Rgb(Underwear(U, V)), Print) : Colour;
			});
	}

	void Teeth(const FBakeValues& Values, TArray<FColor>& Out)
	{
		const FLookup P{ Values };
		const FSampler Texture{ Values.Layers[TeethColor] }, Masks1{ Values.Layers[TeethMasks1] }, Masks2{ Values.Layers[TeethMasks2] };
		const FHsvAdjust Tooth = P.Adjust(TEXT("Teeth Basecolor")), Gums = P.Adjust(TEXT("Gums Basecolor")), Tongue = P.Adjust(TEXT("Tongue Basecolor")), Plaque = P.Adjust(TEXT("Plaque Basecolor")),
			GumLine = P.Adjust(TEXT("Gum Line Basecolor"));
		const FVector3f Edge = P.C(TEXT("Teeth Edge Color Multiply"));
		const float PlaqueAmount = FMath::Min(P.S(TEXT("Plaque Amount")), 1.f), Occlusion = P.S(TEXT("Mouth Occlusion Amount"));
		Fill(Values.Size, Out, [&](float U, float V)
			{
				const FVector3f Base = Rgb(Texture(U, V));
				const FLinearColor First = Masks1(U, V), Second = Masks2(U, V);
				const FVector3f White1 = Tooth(Base);
				FVector3f Colour = Mix(Gums(Base), Mix(White1, White1 * Edge, Second.G), First.R);
				Colour = Mix(Colour, Tongue(Base), First.A);
				if (PlaqueAmount > 0.f)
				{
					Colour = Mix(Colour, Plaque(Colour), First.R * Smooth(1.f - (1.f - First.G) / PlaqueAmount));
				}
				Colour = Mix(Colour, GumLine(Colour), Second.B);
				return Colour * FMath::Pow(FMath::Max(Second.R, 0.f), Occlusion);
			});
	}

	// -----------------------------------------------------------------------------------------------------------------
	// The skin's sheen: specular, roughness, metallic and fuzz in one picture (SRMF)
	// -----------------------------------------------------------------------------------------------------------------

	/** A mask's four regions into the sum. Weights: each channel's specular, roughness and fuzz */
	void AddMask(FBakeValues& Values, int32 Index)
	{
		const FLookup P{ Values };
		const int32 Row = MaskRow(Values.Kind, Index);
		FVector3f Weights[4];
		for (int32 Channel = 0; Channel < 4; ++Channel)
		{
			Weights[Channel] = FVector3f::ZeroVector;
			if (const TCHAR* const Region = MaskRegions[Row][Channel])
			{
				const FString Name = FString(TEXT(" ")) + Region;
				Weights[Channel] = FVector3f(P.S(FString(TEXT("Specular")) + Name), P.S(FString(TEXT("Roughness")) + Name), P.S(FString(TEXT("Fuzz")) + Name));
			}
		}
		// (the material takes the fuzz of these two the other way round: the lower lid's is on the upper's mask)
		if (Row == 4)
		{
			Weights[3].Z = P.S(TEXT("Fuzz Face Orbital Eyelids Upper"));
		}
		else if (Row == 5)
		{
			Weights[0].Z = P.S(TEXT("Fuzz Face Orbital Eyelids Lower"));
		}
		const int32 Size = Values.Size;
		if (Values.Regions.Num() != Size * Size)
		{
			Values.Regions.Init(FVector3f::ZeroVector, Size * Size);
		}
		const FSampler Mask{ Values.Layers[Index] };
		TArray<FVector3f>& Sums = Values.Regions;
		ParallelFor(Size, [&Sums, &Mask, &Weights, Size](int32 Y)
			{
				const float V = (Y + 0.5f) / Size;
				for (int32 X = 0; X < Size; ++X)
				{
					const FLinearColor Here = Mask((X + 0.5f) / Size, V);
					Sums[Y * Size + X] += Weights[0] * Here.R + Weights[1] * Here.G + Weights[2] * Here.B + Weights[3] * Here.A;
				}
			});
		Values.Layers[Index].Pixels.Empty();
	}

	struct FSheen
	{
		float Specular = 0.5f;
		float Roughness = 0.5f;
		float Metallic = 0.f;
		float Fuzz = 0.f;

		/** Cloth over the skin (its fuzz stays, as in the material) */
		void Cover(float Alpha)
		{
			Specular = Mix1(Specular, 0.5f, Alpha);
			Roughness = Mix1(Roughness, 1.f, Alpha);
		}
		FColor Pack() const { return FLinearColor(Specular, Roughness, Metallic, Fuzz).QuantizeRound(); }
	};

	/** What head and body share: the regions, the noises and the cavities */
	struct FSheenBase
	{
		const TArray<FVector3f>& Sums;
		// (the noises' picture has mid, low and high in red, green and blue; the fuzz takes them the other way: high, mid, low)
		FVector3f SpecularNoise, RoughnessNoise, FuzzNoise, SpecularCavity, RoughnessCavity;
		float SpecularOffset, SpecularMultiply, RoughnessOffset, RoughnessMultiply, Last, Top;
		/** (as FSkin's) */
		bool bOwn;

		explicit FSheenBase(const FLookup& P)
			: Sums(P.Values.Regions)
			, SpecularNoise(P.S(TEXT("Specular Noise Mid Multiply")), P.S(TEXT("Specular Noise Low Multiply")), P.S(TEXT("Specular Noise High Multiply")))
			, RoughnessNoise(P.S(TEXT("Roughness Noise Mid Multiply")), P.S(TEXT("Roughness Noise Low Multiply")), P.S(TEXT("Roughness Noise High Multiply")))
			, FuzzNoise(P.S(TEXT("Fuzz Noise High Multiply")), P.S(TEXT("Fuzz Noise Mid Multiply")), P.S(TEXT("Fuzz Noise Low Multiply")))
			, SpecularCavity(P.S(TEXT("Specular Concavity Multiply")), P.S(TEXT("Specular Convexity Multiply")), P.S(TEXT("Specular Micro Cavity Multiply")))
			, RoughnessCavity(P.S(TEXT("Roughness Concavity Multiply")), P.S(TEXT("Roughness Convexity Multiply")), P.S(TEXT("Roughness Micro Cavity Multiply")))
			, SpecularOffset(P.S(TEXT("Specular Global Offset")))
			, SpecularMultiply(P.S(TEXT("Specular Global Multiply")))
			, RoughnessOffset(P.S(TEXT("Roughness Global Offset")))
			, RoughnessMultiply(P.S(TEXT("Roughness Global Multiply")))
			, Last(P.S(TEXT("Roughness UI Multiply")))
			, Top(P.S(TEXT("Show Top Underwear")))
			, bOwn(P.S(TEXT("Use Texture Override")) > 0.5f)
		{
		}

		/** Three masks, each with what it multiplies by */
		static float Factor(const FVector3f& Multiply, const FLinearColor& Mask) { return Mix1(1.f, Multiply.X, Mask.R) * Mix1(1.f, Multiply.Y, Mask.G) * Mix1(1.f, Multiply.Z, Mask.B); }

		FSheen At(int32 Index, const FLinearColor& Noise, const FLinearColor& Dark) const
		{
			const FVector3f& Sum = Sums[Index];
			FSheen Sheen;
			Sheen.Specular = Sum.X * Factor(SpecularNoise, Noise) * Factor(SpecularCavity, Dark);
			Sheen.Roughness = Sum.Y * Factor(RoughnessNoise, Noise) * Factor(RoughnessCavity, Dark);
			Sheen.Fuzz = Sum.Z * Factor(FuzzNoise, Noise);
			return Sheen;
		}

		void Global(FSheen& Sheen) const
		{
			Sheen.Specular = (Sheen.Specular + SpecularOffset) * SpecularMultiply;
			Sheen.Roughness = (Sheen.Roughness + RoughnessOffset) * RoughnessMultiply;
		}
	};

	void BodySrmf(const FBakeValues& Values, TArray<FColor>& Out)
	{
		const FLookup P{ Values };
		const FSheenBase Base(P);
		const FSampler Noise{ Values.Layers[BodySrmfNoise] }, Cavity{ Values.Layers[BodySrmfCavity] }, Hands{ Values.Layers[BodySrmfHands] }, UnderwearMask{ Values.Layers[BodySrmfUnderwearMask] };
		const float FingernailRoughness = P.S(TEXT("Fingernail Roughness")), ToenailRoughness = P.S(TEXT("Toenail Roughness")), FingernailMetallic = P.S(TEXT("Fingernail Metallic")),
			ToenailMetallic = P.S(TEXT("Toenail Metallic"));
		FillPixels(Values.Size, Out, [&](int32 Index, float U, float V)
			{
				FSheen Sheen = Base.At(Index, Noise(U, V), Cavity(U, V));
				const FLinearColor Hand = Hands(U, V), Print = UnderwearMask(U, V);
				if (!Base.bOwn)
				{
					Sheen.Roughness = Mix1(Mix1(Sheen.Roughness, FingernailRoughness, Hand.G), ToenailRoughness, Hand.A);
					Sheen.Metallic = Mix1(FingernailMetallic * Hand.G, ToenailMetallic, Hand.A);
				}
				Base.Global(Sheen);
				Sheen.Cover(Print.G);
				Sheen.Cover(Print.R * Base.Top);
				Sheen.Roughness *= Base.Last;
				return Sheen.Pack();
			});
	}

	void HeadSrmf(const FBakeValues& Values, TArray<FColor>& Out)
	{
		const FLookup P{ Values };
		const FSheenBase Base(P);
		auto Layer = [&Values](int32 Index) { return FSampler{ Values.Layers[Index] }; };
		const FSampler Noise = Layer(HeadSrmfNoise), Cavity = Layer(HeadSrmfCavity), ChestCavity = Layer(HeadSrmfChestCavity), Wet = Layer(HeadSrmfWet), UnderwearMask = Layer(HeadSrmfUnderwearMask);
		const float WetSpecular = P.S(TEXT("Wet Specular Value")), WetRoughness = P.S(TEXT("Wet Roughness Value"));
		// (in the order of Makeups; only the last three have a metallic)
		struct FProduct
		{
			float Opacity, Specular, Roughness, Metallic;
		};
		FProduct Products[UE_ARRAY_COUNT(Makeups)];
		for (int32 Which = 0; Which < UE_ARRAY_COUNT(Makeups); ++Which)
		{
			const FString Name = FString(TEXT("Makeup ")) + Makeups[Which];
			Products[Which] = { P.S(Name + TEXT(" Opacity")), P.S(Name + TEXT(" Specular")), P.S(Name + TEXT(" Roughness")), P.S(Name + TEXT(" Metallic")) };
		}
		FillPixels(Values.Size, Out, [&](int32 Index, float U, float V)
			{
				// (the chest at the bottom of the head's map: as in Head)
				const float Up = Base.bOwn ? 1.f : Clamp01((1.f - V / 0.985f) * 10.f);
				FLinearColor Dark = Cavity(U, V);
				if (Up < 1.f)
				{
					const FLinearColor ChestDark = ChestCavity(U, V);
					Dark = ChestDark + (Dark - ChestDark) * Up;
				}
				FSheen Sheen = Base.At(Index, Noise(U, V), Dark);
				Base.Global(Sheen);

				if (Values.bMakeup)
				{
					const FLinearColor Under = Layer(HeadSrmfFoundation)(U, V), Lids = Layer(HeadSrmfEyes)(U, V);
					const float Weights[UE_ARRAY_COUNT(Makeups)] = { Under.R, Under.G, Layer(HeadSrmfBlusher)(U, V).G, Lids.R, Lids.G, Layer(HeadSrmfLips)(U, V).G };
					float Specular = Sheen.Specular, Roughness = Sheen.Roughness, Total = 0.f;
					for (int32 Which = 0; Which < UE_ARRAY_COUNT(Makeups); ++Which)
					{
						const FProduct& Product = Products[Which];
						const float Alpha = Weights[Which] * Product.Opacity;
						if (Which == UE_ARRAY_COUNT(Makeups) - 1)
						{
							// (the powders under the lipstick settle in the pores)
							Specular *= 1.f - Dark.B;
							Roughness *= (1.f - 0.2f * Dark.R) * (1.f + 0.3f * Dark.G);
						}
						Specular = Mix1(Specular, Product.Specular, Alpha);
						Roughness = Mix1(Roughness, Product.Roughness, Alpha);
						Sheen.Fuzz *= 1.f - Alpha;
						if (Which >= 3)
						{
							Sheen.Metallic = Mix1(Sheen.Metallic, Product.Metallic, Alpha);
						}
						Total += Alpha;
					}
					Total = Clamp01(Total);
					Sheen.Specular = Mix1(Sheen.Specular, FMath::Clamp(Specular, 0.f, 0.5f), Total);
					Sheen.Roughness = Mix1(Sheen.Roughness, FMath::Clamp(Roughness, 0.2f, 0.8f), Total);
				}

				const float Moist = Wet(U, V).R;
				Sheen.Specular = Mix1(Sheen.Specular, WetSpecular, Moist);
				Sheen.Roughness = Mix1(Sheen.Roughness, WetRoughness, Moist);
				Sheen.Fuzz *= 1.f - Moist;
				Sheen.Cover(UnderwearMask(U, V).B * Base.Top);
				Sheen.Roughness *= Base.Last;
				return Sheen.Pack();
			});
	}

	// The eye's axis against its surface and the depth of the iris under it, along the radius in steps of 0.025 of the map: the means around the circle of
	// T_Eye_N and T_EyeMidPlaneDisplacement (the second goes above 1, which no 8-bit picture can hold)
	const float EyeStep = 0.025f;
	const float EyeTilt[] = { 0.f, 0.1653f, 0.2582f, 0.3714f, 0.4657f, 0.5454f, 0.5763f, 0.593f, 0.6182f, 0.6562f, 0.6975f, 0.737f, 0.8102f };
	const float EyeDepth[] = { 1.6309f, 1.6226f, 1.6063f, 1.5763f, 1.5353f, 1.4831f, 1.4251f, 1.3637f, 1.3003f, 1.2328f, 1.1581f, 1.0853f, 0.9914f };

	float Along(const float (&Table)[13], float Radius)
	{
		const float At = FMath::Clamp(Radius / EyeStep, 0.f, 12.f);
		const int32 Index = FMath::Min(FMath::FloorToInt32(At), 11);
		return Mix1(Table[Index], Table[Index + 1], At - Index);
	}

	/** The eye materials' round mask: 1 inside Size, 0 outside, Softness wide; Centre is how much of that width lies inside */
	float Circle(float Radius, float Size, float Softness, float Centre)
	{
		return Smooth(1.f - (Radius - (Size - Softness * Centre)) / FMath::Max(Softness, 1e-5f));
	}

	/** U and V turned around the middle of the map */
	FVector2f Turned(float U, float V, float Angle)
	{
		float Sine = 0.f, Cosine = 1.f;
		FMath::SinCos(&Sine, &Cosine, Angle);
		return FVector2f(Cosine * (U - 0.5f) - Sine * (V - 0.5f) + 0.5f, Sine * (U - 0.5f) + Cosine * (V - 0.5f) + 0.5f);
	}

	/** An eye seen straight from the front, on a flat square (the Creator bakes the left one) */
	void Eyes(const FBakeValues& Values, TArray<FColor>& Out)
	{
		const FLookup P{ Values };
		const FSampler Sclera{ Values.Layers[EyesSclera] }, Pattern{ Values.Layers[EyesPattern] }, Noise{ Values.Layers[EyesNoise] }, Picker{ Values.Layers[EyesPicker] }, Veins{ Values.Layers[EyesVeins] };
		// a softness that a tiling noise varies around the circle
		struct FSoft
		{
			float Base, Strength, Scale, Angle;
		};
		auto MakeSoft = [&P](const TCHAR* Name, const TCHAR* Variation)
			{
				const FString Prefix = FString(Variation) + TEXT(" Variation ");
				return FSoft{ P.S(Name), P.S(Prefix + TEXT("Strength")), P.S(Prefix + TEXT("Scale")), P.S(Prefix + TEXT("Rotation")) };
			};
		auto Softness = [&Noise](const FSoft& Soft, float U, float V)
			{
				const FVector2f At = Turned(U * Soft.Scale, V * Soft.Scale, Soft.Angle);
				return Soft.Base + Soft.Strength * (1.f - 2.f * Noise(At.X, At.Y).R);
			};
		const FSoft LimbusSoft = MakeSoft(TEXT("Corneal Limbus Softness"), TEXT("Corneal Limbus Softness")), SpreadSoft = MakeSoft(TEXT("Sclera Transmission Spread"), TEXT("Sclera Transmission")),
			CornerSoft = MakeSoft(TEXT("Sclera Corner Softness"), TEXT("Sclera Corner")), RedSoft = MakeSoft(TEXT("Sclera Irritation Area Softness"), TEXT("Sclera Irritation"));
		const float Cornea = FMath::Max(P.S(TEXT("Cornea Size")), 1e-3f), LimbusSize = P.S(TEXT("Corneal Limbus Size")), LimbusDensity = P.S(TEXT("Corneal Limbus Density"));
		const float ScleraAngle = P.S(TEXT("Sclera Rotation")) * UE_TWO_PI, CornerSize = P.S(TEXT("Sclera Corner Size")), RedOpacity = P.S(TEXT("Sclera Irritation Veins Opacity")),
			RedSize = P.S(TEXT("Sclera Irritation Area Size"));
		const FVector3f ScleraColour = P.C(TEXT("Sclera Color Multiply")), SpreadColour = P.C(TEXT("Sclera Transmission Color (Mult)")), LimbusColour = P.C(TEXT("Corneal Limbus Color (Mult)")),
			CornerColour = P.C(TEXT("Sclera Corner Color (Mult)")), GradientColour = P.C(TEXT("Sclera Gradient Mask Color Multiply")), RedColour = P.C(TEXT("Scela Irriration Bloodshot Color (Mult)"));
		const float GradientInset = (1.f - P.S(TEXT("Sclera Gradient Mask Softness"))) * 0.5f, GradientFrom = GradientInset + P.S(TEXT("Sclera Gradient Mask Position")),
			GradientWidth = FMath::Max(1.f - 2.f * GradientInset, 1e-5f);
		const float DepthScale = P.S(TEXT("Refraction Depth Scale")), RimDepth = Along(EyeDepth, Cornea), ShiftX = P.S(TEXT("Pupil Shift X")), ShiftY = P.S(TEXT("Pupil Shift Y")),
			Dilation = P.S(TEXT("Pupil Dilation")), FeatherSoft = P.S(TEXT("Pupil Feather Softness")), FeatherStrength = P.S(TEXT("Pupil Feather Strength"));
		const float IrisScale = FMath::Max(P.S(TEXT("Iris Scale")), 1e-3f), IrisAngle = P.S(TEXT("Iris Rotation")) * UE_TWO_PI, RingSize = Cornea + 1.f - P.S(TEXT("Limbal Ring Size")),
			RingSoft = P.S(TEXT("Limbal Ring Softness"));
		const float BlendSoft = P.S(TEXT("Iris Color Blend Coverage Softness")), BlendFrom = P.S(TEXT("Iris Color Blend Coverage")) - BlendSoft, BlendWidth = FMath::Max(2.f * BlendSoft, 1e-5f),
			BlendSwitch = P.S(TEXT("Iris Color Blend Switch")), DetailAmount = P.S(TEXT("Iris Shadow Details Amount")), GlobalGrey = 1.f - P.S(TEXT("Iris Global Saturation")),
			SaturationVariation = P.S(TEXT("Iris Saturation Variation"));
		const FVector3f DetailColour = P.C(TEXT("Iris Shadow Details Color")), IrisColour = P.C(TEXT("Iris Color Multiply")), RingColour = P.C(TEXT("Limbal Ring Color (Mult)"));
		// the iris' two colours, each from its darker over its own to its lighter place in the picker
		struct FIrisColour
		{
			FVector3f Low, Mid, High;
		};
		auto Pick = [&P, &Picker](const TCHAR* Which)
			{
				const FString Name = FString(TEXT("Iris ")) + Which;
				const float Hue = P.S(Name + TEXT(" Color Hue")), Value = P.S(Name + TEXT(" Color Value")), HueStep = P.S(TEXT("Iris Color Hue Variation")), ValueStep = P.S(TEXT("Iris Color Value Variation"));
				return FIrisColour{ Rgb(Picker(Hue + HueStep, Value - ValueStep)), Rgb(Picker(Hue, Value)), Rgb(Picker(Hue - HueStep, Value + ValueStep)) };
			};
		const FIrisColour Primary = Pick(TEXT("Primary")), Secondary = Pick(TEXT("Secondary"));
		auto Shaded = [SaturationVariation](const FIrisColour& Of, float Relief)
			{
				const FVector3f Colour = Mix(Mix(Of.Low, Of.Mid, Clamp01(2.f * Relief)), Of.High, Clamp01(2.f * Relief - 1.f));
				return Mix(Colour, Grey(Colour), (2.f * Relief - 1.f) * SaturationVariation);
			};

		Fill(Values.Size, Out, [&](float U, float V)
			{
				const float DU = U - 0.5f, DV = V - 0.5f, Radius = FMath::Sqrt(DU * DU + DV * DV);
				const float Limbus = Mix1(1.f, Circle(Radius, Cornea, LimbusSize, 0.5f), LimbusDensity) * Circle(Radius, Cornea, Softness(LimbusSoft, U, V), 0.5f);

				// the white of the eye
				const FVector2f At = Turned(U, V, ScleraAngle);
				FVector3f White1 = Rgb(Sclera(At.X, At.Y)) * ScleraColour;
				White1 = Mix(White1, White1 * SpreadColour, Circle(Radius, Cornea, Softness(SpreadSoft, U, V), 0.f));
				White1 = Mix(White1, White1 * LimbusColour, Limbus);
				White1 = Mix(White1, White1 * CornerColour, 1.f - Circle(Radius, CornerSize, Softness(CornerSoft, U, V), 0.f));
				White1 = Mix(White1, White1 * GradientColour, Clamp01((1.f - U - GradientFrom) / GradientWidth));
				if (RedOpacity > 0.f)
				{
					const float Inside = Circle(Radius, RedSize, Softness(RedSoft, U, V), 0.5f);
					const FVector3f Vein = Rgb(Veins(At.X, At.Y));
					const FVector3f Shown = Mix(White, Mix(Vein, Clamp01(Vein * 2.f), Inside), RedOpacity);
					White1 = Mix(White1, Mix(White1, White1 * RedColour, RedOpacity), 1.f - Inside) * Mix(White, Shown, 1.f - Inside);
				}
				if (Limbus <= 0.f)
				{
					return White1;
				}

				// the iris under the cornea: where the bent ray meets it, then its own square, then the pupil's opening
				FVector2f Iris(U, V);
				if (Radius > 1e-6f)
				{
					const float Tilt = Along(EyeTilt, Radius), Upright = 1.f - Tilt * Tilt, CosU = DU / Radius, SinV = DV / Radius;
					const float Depth = FMath::Max(Along(EyeDepth, Radius) - RimDepth, 0.f) * DepthScale / (0.325f + 0.675f * Upright);
					const float Bend = -Cornea * Limbus * Depth * Tilt / FMath::Sqrt(FMath::Max(1.f - Tilt * Tilt * CosU * CosU, 1e-6f));
					Iris += FVector2f(Bend * CosU * FMath::Sqrt(Upright), Bend * SinV);
				}
				Iris = (Iris - FVector2f(0.5f, 0.5f)) / (2.f * Cornea);
				const float Shift = FMath::Pow(Clamp01((0.45f - Iris.Size()) * 4.f), 0.7f) * 0.1f;
				Iris += FVector2f(-Shift * ShiftX, Shift * ShiftY);
				const float Distance = Iris.Size();
				Iris *= Distance > 1e-6f ? 0.5f * (1.f - Clamp01((1.f - 2.f * Distance) * Dilation)) / Distance / IrisScale : 0.f;
				Iris = Turned(Iris.X + 0.5f, Iris.Y + 0.5f, IrisAngle);
				const float IrisRadius = (Iris - FVector2f(0.5f, 0.5f)).Size();

				const FLinearColor Relief = Pattern(Iris.X, Iris.Y);
				const FVector3f First = Shaded(Primary, Relief.R), Second = Shaded(Secondary, Relief.R);
				FVector3f Colour = Mix(Mix(Second, First, Smooth((1.f - Relief.B - BlendFrom) / BlendWidth)), Mix(First, Second, Smooth((1.f - Relief.R - BlendFrom) / BlendWidth)), BlendSwitch);
				Colour = Mix(Colour, Colour * Mix(DetailColour, White, Relief.G), DetailAmount);
				Colour = Mix(Colour, Grey(Colour), GlobalGrey) * IrisColour;
				Colour = Mix(Colour * RingColour, Colour, Circle(IrisRadius, RingSize, RingSoft, 0.5f));
				const float Pupil = Clamp01(FMath::Max(Circle(IrisRadius, 0.125f, 0.02f, 0.5f), Circle(IrisRadius, 0.125f, FeatherSoft, 0.2f) * FeatherStrength));
				return Mix(White1, Colour * (1.f - Pupil), Limbus);
			});
	}
}

TSharedPtr<MwhExport::FBake> MwhExport::CaptureBake(EBake Kind, const UMaterialInstanceDynamic* Material, bool bMakeup, FString& OutMissing)
{
	using namespace MwhBakeImpl;
	if (!Material)
	{
		OutMissing = TEXT("the material");
		return nullptr;
	}
	const TSharedPtr<FBake> Bake = MakeShared<FBake>();
	FBakeValues& Values = *Bake->Values;
	Values.Kind = Kind;
	Values.bMakeup = bMakeup;
	auto AddScalar = [&Values, Material](const FString& Name, float Default)
		{
			float Value = Default;
			Values.Scalars.Add(FName(*Name), Material->GetScalarParameterValue(FName(*Name), Value) ? Value : Default);
		};
	auto AddColour = [&Values, Material](const FString& Name, const FVector3f& Default)
		{
			FLinearColor Value;
			Values.Colors.Add(FName(*Name), Material->GetVectorParameterValue(FName(*Name), Value) ? Rgb(Value) : Default);
		};
	auto AddScalars = [&AddScalar](TConstArrayView<FScalar> List)
		{
			for (const FScalar& Scalar : List)
			{
				AddScalar(Scalar.Name, Scalar.Default);
			}
		};
	auto AddColours = [&AddColour](TConstArrayView<FColour> List)
		{
			for (const FColour& Colour : List)
			{
				AddColour(Colour.Name, Colour.Default);
			}
		};
	auto AddMakeup = [&AddScalar](const TCHAR* What, float Default)
		{
			for (const TCHAR* const Makeup : Makeups)
			{
				AddScalar(FString(TEXT("Makeup ")) + Makeup + TEXT(" ") + What, Default);
			}
		};
	auto AddRegions = [&AddScalar](int32 FirstRow, int32 NumRows)
		{
			for (int32 Row = FirstRow; Row < FirstRow + NumRows; ++Row)
			{
				for (const TCHAR* const Region : MaskRegions[Row])
				{
					if (Region)
					{
						AddScalar(FString(TEXT("Specular ")) + Region, 0.5f);
						AddScalar(FString(TEXT("Roughness ")) + Region, 0.5f);
						AddScalar(FString(TEXT("Fuzz ")) + Region, 0.f);
					}
				}
			}
		};
	TConstArrayView<FSource> Sources;
	switch (Kind)
	{
	case EBake::Head:
		Sources = HeadSources;
		AddScalars(SkinScalars);
		AddColours(SkinColours);
		AddScalars(HeadScalars);
		AddColours(HeadColours);
		for (const TCHAR* const Region : Regions)
		{
			for (const TCHAR* const What : { TEXT("Lightness"), TEXT("Saturation"), TEXT("Redness") })
			{
				AddScalar(FString(TEXT("SA_")) + Region + What, 0.5f);
			}
		}
		if (bMakeup)
		{
			AddMakeup(TEXT("Opacity"), 0.f);
			for (const TCHAR* const Makeup : Makeups)
			{
				AddColour(FString(TEXT("Makeup ")) + Makeup + TEXT(" Color"), White);
			}
		}
		break;
	case EBake::Body:
		Sources = BodySources;
		AddScalars(SkinScalars);
		AddColours(SkinColours);
		AddScalars(BodyScalars);
		AddColours(BodyColours);
		break;
	case EBake::Teeth:
		Sources = TeethSources;
		AddScalars(TeethScalars);
		AddColours(TeethColours);
		break;
	case EBake::Eyes:
		Sources = EyesSources;
		AddScalars(EyesScalars);
		AddColours(EyesColours);
		break;
	case EBake::HeadSrmf:
		Sources = HeadSrmfSources;
		Values.Size = SrmfSize;
		AddScalars(SrmfScalars);
		AddScalars(HeadSrmfScalars);
		AddRegions(MaskRow(Kind, 0), NumHeadMasks);
		if (bMakeup)
		{
			AddMakeup(TEXT("Opacity"), 0.f);
			AddMakeup(TEXT("Specular"), 0.8f);
			AddMakeup(TEXT("Roughness"), 0.6f);
			AddMakeup(TEXT("Metallic"), 0.f);
		}
		break;
	case EBake::BodySrmf:
		Sources = BodySrmfSources;
		Values.Size = SrmfSize;
		AddScalars(SrmfScalars);
		AddScalars(BodySrmfScalars);
		AddRegions(MaskRow(Kind, 0), NumBodyMasks);
		break;
	}
	// (without the makeup its four masks, the head's last, are not read)
	const int32 NumSources = bMakeup ? Sources.Num() : Kind == EBake::Head ? int32(HeadFoundation) : Kind == EBake::HeadSrmf ? int32(HeadSrmfFoundation) : Sources.Num();
	Values.Layers.SetNum(NumSources);
	Bake->Textures.SetNum(NumSources);
	for (int32 Index = 0; Index < NumSources; ++Index)
	{
		const FSource& Source = Sources[Index];
		if (!Source.Parameter && !Source.Path)
		{
			continue;
		}
		UTexture* Texture = nullptr;
		if (Source.Parameter)
		{
			Material->GetTextureParameterValue(FName(Source.Parameter), Texture);
		}
		else
		{
			// (the material holds it, so it is in memory)
			const FString Package = FString(Lookdev) + Source.Path;
			Texture = Cast<UTexture>(FSoftObjectPath(Package + TEXT(".") + FPaths::GetBaseFilename(Package)).ResolveObject());
		}
		UTexture2D* const Picture = Cast<UTexture2D>(Texture);
		if (!Picture)
		{
			OutMissing = Source.Parameter ? Source.Parameter : *FPaths::GetBaseFilename(Source.Path);
			return nullptr;
		}
		Bake->Textures[Index].Reset(Picture);
	}
	return Bake;
}

void MwhExport::SetHeadSkin(FBake& Bake, TArray<FColor>&& Pixels, int32 Size)
{
	FBakeValues& Values = *Bake.Values;
	if (Values.Kind == EBake::Head && Values.Layers.IsValidIndex(MwhBakeImpl::HeadSkin))
	{
		Values.Size = Size;
		if (Bake.Textures[MwhBakeImpl::HeadSkin].IsValid())
		{
			// (SetOwnHeadSkin: the character's is not needed)
			Pixels.Empty();
			return;
		}
		FBakeValues::FLayer& Layer = Values.Layers[MwhBakeImpl::HeadSkin];
		Layer.Pixels = MoveTemp(Pixels);
		Layer.Width = Layer.Height = Size;
		Layer.bSrgb = true;
	}
}

void MwhExport::SetOwnHeadSkin(FBake& Bake, UTexture2D* Texture)
{
	if (Bake.Values->Kind == EBake::Head && Bake.Textures.IsValidIndex(MwhBakeImpl::HeadSkin))
	{
		Bake.Textures[MwhBakeImpl::HeadSkin].Reset(Texture);
	}
}

bool MwhExport::ReadBakeLayer(FBake& Bake, bool& bOutFailed)
{
	bOutFailed = false;
	const TSharedRef<FBakeValues> Values = Bake.Values;
	if (Values->bBusy)
	{
		return false;
	}
	while (Bake.Textures.IsValidIndex(Bake.NextLayer) && !Bake.Textures[Bake.NextLayer].IsValid())
	{
		++Bake.NextLayer;
	}
	if (!Bake.Textures.IsValidIndex(Bake.NextLayer))
	{
		return true;
	}
	const int32 Index = Bake.NextLayer++;
	UTexture2D* const Texture = Bake.Textures[Index].Get();
	FBakeValues::FLayer& Layer = Values->Layers[Index];
	// (the head's skin is sRGB coded whatever its texture says: the material takes the curve off itself)
	Layer.bSrgb = Texture->SRGB || (Values->Kind == EBake::Head && Index == MwhBakeImpl::HeadSkin);
	if (!MwhReadback::ReadTexture(Texture, Layer.Pixels, Layer.Width, Layer.Height, /*bKeepSrgb*/ true))
	{
		bOutFailed = true;
		return true;
	}
	if (Values->Size == 0)
	{
		// (the first texture is the colour itself: the map has its size)
		Values->Size = Layer.Width;
	}
	const bool bMask = MwhBakeImpl::MaskRow(Values->Kind, Index) != INDEX_NONE;
	if ((Layer.Width == Layer.Height && Layer.Width > Values->Size) || bMask)
	{
		Values->bBusy = true;
		UE::Tasks::Launch(UE_SOURCE_LOCATION, [Values, Index, bMask]()
			{
				FBakeValues::FLayer& Large = Values->Layers[Index];
				while (Large.Width == Large.Height && Large.Width > Values->Size && Large.Width % 2 == 0)
				{
					MwhBakeImpl::Halve(Large);
				}
				if (bMask)
				{
					MwhBakeImpl::AddMask(*Values, Index);
				}
				Values->bBusy = false;
			});
	}
	return false;
}

bool MwhExport::MakeBake(FBakeValues& Values, TArray<uint8>& OutPng)
{
	if (Values.Size <= 0)
	{
		return false;
	}
	const bool bSrmf = Values.Kind == EBake::HeadSrmf || Values.Kind == EBake::BodySrmf;
	for (int32 Index = 0; Index < Values.Layers.Num(); ++Index)
	{
		if (MwhBakeImpl::MaskRow(Values.Kind, Index) != INDEX_NONE)
		{
			// (already in the sum, and freed)
			continue;
		}
		const FBakeValues::FLayer& Layer = Values.Layers[Index];
		if (Layer.Width <= 0 || Layer.Height <= 0 || Layer.Pixels.Num() != Layer.Width * Layer.Height)
		{
			return false;
		}
	}
	if (bSrmf && Values.Regions.Num() != Values.Size * Values.Size)
	{
		return false;
	}
	TArray<FColor> Pixels;
	switch (Values.Kind)
	{
	case EBake::Head:
		MwhBakeImpl::Head(Values, Pixels);
		break;
	case EBake::Body:
		MwhBakeImpl::Body(Values, Pixels);
		break;
	case EBake::Teeth:
		MwhBakeImpl::Teeth(Values, Pixels);
		break;
	case EBake::Eyes:
		MwhBakeImpl::Eyes(Values, Pixels);
		break;
	case EBake::HeadSrmf:
		MwhBakeImpl::HeadSrmf(Values, Pixels);
		break;
	case EBake::BodySrmf:
		MwhBakeImpl::BodySrmf(Values, Pixels);
		break;
	}
	Values.Layers.Empty();
	Values.Regions.Empty();
	if (bSrmf)
	{
		// (the alpha is the fuzz)
		return EncodePng(Pixels, Values.Size, Values.Size, OutPng);
	}
	return EncodeOpaquePng(Pixels, Values.Size, Values.Size, OutPng);
}
