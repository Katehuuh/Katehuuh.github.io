#pragma once

#include "CoreMinimal.h"

class UMwhFaceAnimatedMaps;
class UMwhSkinModel;
struct FMwhFaceLook;

/**
 * One animated albedo map (the Creator's wrinkle colour maps) for a tone, split as the neutral albedo is: the map the Creator
 * binds is saturate(2 * delta + 0.5) with delta(uv) = Cubic(LF)(uv) + Offset + Scale * hf(uv), hf the stored 8-bit
 * high-frequency map read as linear values in [0, 1] (the Creator's SynthesizeAlbedoAnimatedDelta).
 */
struct METAWEBHUMAN_API FMwhAnimatedTone
{
	int32 Resolution = 0;
	/** Resolution^2 RGB: gain_LF times the decoded low frequency, rows top to bottom */
	TArray<FVector3f> LF;
	FVector3f Offset = FVector3f::ZeroVector;
	FVector3f Scale = FVector3f::ZeroVector;
};

/**
 * The skin tone part of the Creator's face albedo, split so the GPU does the per-pixel work:
 *
 *   albedo_sRGB(uv) = saturate( Cubic(LF)(uv) + HFMatrix * hf(uv) )
 *
 * LF is a Resolution^2 image computed on the CPU for a tone and a face texture index (the tone model's low-frequency
 * albedo, the index's low-frequency complement scaled by its gain, the tone colour and the constant part of the graded
 * high frequency). Cubic is a separable cubic convolution (a = -0.75, clamped edges, texel centres at (i + 0.5) / N).
 * hf is the index's stored 8-bit high-frequency albedo read as linear values in [0, 1]; HFMatrix maps it to the graded
 * high frequency (value range, saturation, redness and gain of that index at that tone).
 */
struct METAWEBHUMAN_API FMwhSkinTone
{
	int32 Resolution = 0;
	/** Resolution^2 RGB, rows top to bottom (sRGB-encoded albedo values, before the high frequency is added) */
	TArray<FVector3f> LF;
	/** Rows of HFMatrix */
	FVector3f HFRowR = FVector3f::ZeroVector;
	FVector3f HFRowG = FVector3f::ZeroVector;
	FVector3f HFRowB = FVector3f::ZeroVector;

	/** The tone itself (sRGB, as the Creator's picker shows it) and the model coordinates it came from */
	FLinearColor ToneSRGB = FLinearColor::Black;
	FVector2f ModelV = FVector2f::ZeroVector;
	float GainLF = 1.f;
	float GainHF = 1.f;
	float RednessHF = 0.f;
	float SaturationHF = 1.f;
	float YellownessLF = 0.f;
	/** (EvaluateFull only: an animated map, encoded as the Creator stores its deltas) */
	bool bAnimatedDelta = false;
};

namespace MwhSkinSynthesis
{
	/** The Creator's UI tone coordinates (U, V in [0, 1]) -> the tone model's coordinates */
	METAWEBHUMAN_API FVector2f UIToModel(const UMwhSkinModel& Model, float U, float V);

	/** sRGB colour of a tone (the picker swatch) */
	METAWEBHUMAN_API FLinearColor ToneColor(const UMwhSkinModel& Model, float U, float V);

	/** Swatch Index of the Creator's foundation palette: 7 x 5 shifts of the skin's tone (value across, saturation down), sRGB values as the tone's are */
	METAWEBHUMAN_API FLinearColor FoundationSwatch(const FLinearColor& Tone, int32 Index);

	/**
	 * While a swatch of the palette is the foundation's choice (the default is swatch 0), its colour follows the skin's tone, as the Creator makes it
	 * again at every skin edit (UMetaHumanCharacterEditorSubsystem::ApplySkinSettings): made again when Look has another tone than Before, and when
	 * it was never made (a new look's transparent black, which the reset arrow puts back). A colour of the visitor's own, or a file's, stays
	 */
	METAWEBHUMAN_API void FollowSkinTone(const UMwhSkinModel& Model, const FMwhFaceLook* Before, FMwhFaceLook& Look);

	/**
	 * Legacy import: the Creator's tone coordinates (U, V) of a skin tone the old Creator made (the texture model's
	 * ProjectMigrationSkinTone: the tone's own model coordinates by least squares, then corrected for the mean colour the face texture
	 * Index's low-frequency complement adds, and projected again). ToneLinear is the MigrationInfo.json's linear colour; the
	 * complement is the index's (UMwhFaceTextureSet::LFComplement). Out of the model's ranges the result is clamped, as Epic's is.
	 */
	METAWEBHUMAN_API bool ProjectMigrationTone(const UMwhSkinModel& Model, int32 Index, TConstArrayView<uint16> LFComplement, const FLinearColor& ToneLinear,
		FVector2f& OutUV);

	/** A per-index parameter as a function of the tone U: (0 -> Extremes.X), (UChr -> Baseline), (1 -> Extremes.Y), linear between */
	METAWEBHUMAN_API float Piecewise(const FVector2f& Extremes, float X, float UChr, float Baseline);

	/** Fills Out for tone (U, V) and face texture Index; LFComplement is that index's stored complement; b4kAlbedo: the albedo
	 *  bound is the index's 4k one (its own value range) */
	METAWEBHUMAN_API bool Compute(const UMwhSkinModel& Model, int32 Index, TConstArrayView<uint16> LFComplement, float U, float V, FMwhSkinTone& Out,
		bool b4kAlbedo = false);

	/** Animated albedo map Map (0..2) of Maps' index for the tone U (the gains depend on U only) */
	METAWEBHUMAN_API bool ComputeAnimated(const UMwhSkinModel& Model, const UMwhFaceAnimatedMaps& Maps, int32 Map, float U, FMwhAnimatedTone& Out);

	/** CPU evaluation of an animated map on a Size^2 grid (texel centres), for checks: HF is Size^2 RGB8; Out is BGRA8, the
	 *  Creator's encoding (saturate(2 * delta + 0.5), truncated to 8 bits) */
	METAWEBHUMAN_API void EvaluateAnimatedFull(const FMwhAnimatedTone& Tone, TConstArrayView<uint8> HF, int32 Size, TArray<FColor>& Out);

	/** Body tone for the body material (rbias/gbias/bbias, rgain/ggain/bgain) */
	METAWEBHUMAN_API FVector3f BodyBias(const FLinearColor& ToneSRGB);
	METAWEBHUMAN_API FVector3f BodyGain(float U);

	/** Sclera tint that follows the skin tone (when an eye has no custom tint) */
	METAWEBHUMAN_API FLinearColor ScleraTint(float U);

	/** CPU evaluation of the formula above on a Size^2 grid (texel centres), for checks: HF is Size^2 RGB8; Out is BGRA8 sRGB */
	METAWEBHUMAN_API void EvaluateFull(const FMwhSkinTone& Tone, TConstArrayView<uint8> HF, int32 Size, TArray<FColor>& Out);
}
