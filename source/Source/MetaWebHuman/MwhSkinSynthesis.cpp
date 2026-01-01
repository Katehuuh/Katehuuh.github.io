#include "MwhSkinSynthesis.h"

#include "Async/ParallelFor.h"
#include "HAL/IConsoleManager.h"
#include "MwhCreatorTypes.h"

#include <limits>

namespace
{
	TAutoConsoleVariable<int32> CVarFoundationFollowsTone(TEXT("mwh.Makeup.FoundationFollowsTone"), 1,
		TEXT("1 (the default): the foundation's colour is made again from the skin tone while a swatch of its palette is the choice, as the Creator does. "
			"0: it stays as it was picked, whatever the skin's tone becomes (before cycle 8)"),
		ECVF_Default);

	// Cubic convolution weights for the four taps around a sample at fraction T past tap 1 (taps at -1, 0, 1, 2)
	FORCEINLINE void CubicWeights(float T, float W[4])
	{
		constexpr float A = -0.75f;
		auto Near = [](float X) { return ((A + 2.f) * X - (A + 3.f)) * X * X + 1.f; };          // |x| <= 1
		auto Far = [](float X) { return ((A * X - 5.f * A) * X + 8.f * A) * X - 4.f * A; };      // 1 < |x| < 2
		W[0] = Far(T + 1.f);
		W[1] = Near(T);
		W[2] = Near(1.f - T);
		W[3] = 1.f - W[0] - W[1] - W[2];
	}

	FORCEINLINE bool Same(float A, float B)
	{
		return FMath::Abs(A - B) < std::numeric_limits<float>::epsilon();
	}

	/** The picker's (U, V) with the model's axis transform (1 flips U, 2 flips V, 3 both): its own inverse */
	FVector2f FlipAxes(const UMwhSkinModel& Model, FVector2f UV)
	{
		if (Model.AxisTransform == 1 || Model.AxisTransform == 3)
		{
			UV.X = 1.f - UV.X;
		}
		if (Model.AxisTransform == 2 || Model.AxisTransform == 3)
		{
			UV.Y = 1.f - UV.Y;
		}
		return UV;
	}

	/** The row of the v1 range table nearest below U (the table must not be empty) */
	FVector2f V1Range(const UMwhSkinModel& Model, float U)
	{
		const int32 Row = FMath::Clamp(int32((double(Model.V1Ranges.Num()) - 1.0) * double(U)), 0, Model.V1Ranges.Num() - 1);
		return Model.V1Ranges[Row];
	}

	/** The tone (sRGB) at the tone model's coordinates */
	FVector3f ToneAt(const UMwhSkinModel& Model, const FVector2f& ModelV)
	{
		return Model.ToneMean + Model.ToneBasisV0 * ModelV.X + Model.ToneBasisV1 * ModelV.Y;
	}

	/** Whether the model's tables and an index's low-frequency complement are all of the model's resolution */
	bool FitsModel(const UMwhSkinModel& Model, int32 Index, TConstArrayView<uint16> LFComplement)
	{
		const int32 Count = Model.Resolution * Model.Resolution * 3;
		return Model.Textures.IsValidIndex(Index) && LFComplement.Num() == Count && Model.Basis0.Num() == Count && Model.Basis1.Num() == Count
			&& Model.Basis2.Num() == Count && Model.YellowMask.Num() == Count;
	}

	/** The low-frequency albedo before the tone colour, per pixel channel: the tone model at V (with its masked yellowness grading of the v0
	 *  basis), plus the index's complement scaled by its gain */
	struct FLowFrequency
	{
		const UMwhSkinModel& Model;
		TConstArrayView<uint16> Complement;
		FVector3f CompMin;
		FVector3f CompRange;
		FVector2f V;
		float GainLF;
		float Yellowness;
		float Yellow[3];

		FLowFrequency(const UMwhSkinModel& InModel, const FMwhSkinTextureParams& P, TConstArrayView<uint16> InComplement, const FVector2f& InV,
			float InGainLF, float InYellowness)
			: Model(InModel), Complement(InComplement), CompMin(P.LFRangeMin), CompRange(P.LFRangeMax - P.LFRangeMin), V(InV), GainLF(InGainLF)
			, Yellowness(InYellowness), Yellow{ 1.2f * InYellowness, 0.25f * InYellowness, -2.f * InYellowness }
		{
		}

		FORCEINLINE float operator()(int32 Pixel, int32 C) const
		{
			const int32 E = Pixel * 3 + C;
			float B1 = Model.Basis1[E];
			if (Yellowness != 0.f)
			{
				const float Mask = Model.YellowMask[E];
				B1 = B1 * (1.f - Mask) + B1 * (1.f + Yellow[C]) * Mask;
			}
			const float Comp = CompMin[C] + (1.f / 65535.f) * float(Complement[E]) * CompRange[C];
			return Model.Basis0[E] + B1 * V.X + Model.Basis2[E] * V.Y + GainLF * Comp;
		}
	};
}

namespace MwhSkinSynthesis
{
	FVector2f UIToModel(const UMwhSkinModel& Model, float U, float V)
	{
		const FVector2f UV = FlipAxes(Model, FVector2f(FMath::Clamp(U, 0.f, 1.f), FMath::Clamp(V, 0.f, 1.f)));
		const float V0 = Model.V0Min + UV.X * (Model.V0Max - Model.V0Min);
		float V1 = 0.f;
		if (!Model.V1Ranges.IsEmpty())
		{
			const FVector2f Range = V1Range(Model, UV.X);
			V1 = Range.X + UV.Y * (Range.Y - Range.X);
		}
		return FVector2f(V0, V1);
	}

	FLinearColor ToneColor(const UMwhSkinModel& Model, float U, float V)
	{
		const FVector3f Tone = ToneAt(Model, UIToModel(Model, U, V));
		return FLinearColor(Tone.X, Tone.Y, Tone.Z, 1.f);
	}

	FLinearColor FoundationSwatch(const FLinearColor& Tone, int32 Index)
	{
		const float ValueStep = 2.f - float(Index % 7);
		const float SaturationStep = 1.f - FMath::Floor(float(Index) / 7.f);
		FLinearColor HSV = Tone.LinearRGBToHSV();
		HSV.G += 0.1f * SaturationStep;
		HSV.B *= 1.f + 0.1f * ValueStep;
		return HSV.HSVToLinearRGB().GetClamped();
	}

	void FollowSkinTone(const UMwhSkinModel& Model, const FMwhFaceLook* Before, FMwhFaceLook& Look)
	{
		FMwhFoundationMakeupProperties& Foundation = Look.MakeupSettings.Foundation;
		if (Foundation.PresetIndex == INDEX_NONE || CVarFoundationFollowsTone.GetValueOnGameThread() == 0)
		{
			return;
		}
		const FMwhSkinProperties& Skin = Look.SkinSettings.Skin;
		const bool bOtherTone = Before && (Before->SkinSettings.Skin.U != Skin.U || Before->SkinSettings.Skin.V != Skin.V);
		if (bOtherTone || Foundation.Color == FMwhFoundationMakeupProperties().Color)
		{
			Foundation.Color = FoundationSwatch(ToneColor(Model, Skin.U, Skin.V), Foundation.PresetIndex);
		}
	}

	namespace
	{
		/** The inverse of UIToModel (the texture model's VToVui): the tone's model coordinates to the picker's (U, V) */
		FVector2f ModelToUI(const UMwhSkinModel& Model, const FVector2f& V)
		{
			const float Span = Model.V0Max - Model.V0Min;
			const float U0 = FMath::Clamp(FMath::IsNearlyZero(Span) ? 0.f : (V.X - Model.V0Min) / Span, 0.f, 1.f);
			float V1 = 0.f;
			if (!Model.V1Ranges.IsEmpty())
			{
				const FVector2f Range = V1Range(Model, U0);
				const float Height = Range.Y - Range.X;
				V1 = FMath::Clamp(FMath::IsNearlyZero(Height) ? 0.f : (V.Y - Range.X) / Height, 0.f, 1.f);
			}
			return FlipAxes(Model, FVector2f(U0, V1));
		}

		/** The least-squares tone model coordinates of an sRGB colour: the pseudo-inverse of the tone basis (3 x 2) applied to the colour less the mean */
		FVector2f ProjectTone(const UMwhSkinModel& Model, const FVector3f& ToneSRGB)
		{
			const FVector3f& A = Model.ToneBasisV0;
			const FVector3f& B = Model.ToneBasisV1;
			const double Aa = FVector3f::DotProduct(A, A), Ab = FVector3f::DotProduct(A, B), Bb = FVector3f::DotProduct(B, B);
			const double Det = Aa * Bb - Ab * Ab;
			if (FMath::IsNearlyZero(Det))
			{
				return FVector2f::ZeroVector;
			}
			const FVector3f D = ToneSRGB - Model.ToneMean;
			const double Ad = FVector3f::DotProduct(A, D), Bd = FVector3f::DotProduct(B, D);
			return FVector2f(float((Bb * Ad - Ab * Bd) / Det), float((Aa * Bd - Ab * Ad) / Det));
		}
	}

	bool ProjectMigrationTone(const UMwhSkinModel& Model, int32 Index, TConstArrayView<uint16> LFComplement, const FLinearColor& ToneLinear, FVector2f& OutUV)
	{
		if (!FitsModel(Model, Index, LFComplement))
		{
			return false;
		}
		const int32 Res = Model.Resolution;
		const FMwhSkinTextureParams& P = Model.Textures[Index];
		// (the file's colour is linear; the tone model works in sRGB)
		auto ToSRGB = [](float X) { return X <= 0.0031308f ? X * 12.92f : 1.055f * FMath::Pow(X, 1.f / 2.4f) - 0.055f; };
		const FVector3f Tone(ToSRGB(ToneLinear.R), ToSRGB(ToneLinear.G), ToSRGB(ToneLinear.B));
		// the first estimate, close to the result
		const FVector2f V0 = ProjectTone(Model, Tone);
		const FVector2f UI0 = ModelToUI(Model, V0);
		// the mean colour of the low-frequency image the estimate gives (the tone model's, its yellowness grading, plus the complement)
		const FLowFrequency Low(Model, P, LFComplement, V0, Piecewise(P.GainLF, UI0.X, P.UChr, 1.f), Piecewise(P.YellownessLF, UI0.X, P.UChr, 0.f));
		double Sum[3] = { 0.0, 0.0, 0.0 };
		for (int32 Pixel = 0; Pixel < Res * Res; ++Pixel)
		{
			for (int32 C = 0; C < 3; ++C)
			{
				Sum[C] += double(Low(Pixel, C));
			}
		}
		const double Pixels = double(Res) * double(Res);
		const FVector3f Offset(float(Sum[0] / Pixels), float(Sum[1] / Pixels), float(Sum[2] / Pixels));
		OutUV = ModelToUI(Model, ProjectTone(Model, Tone - Offset));
		return true;
	}

	float Piecewise(const FVector2f& Extremes, float X, float UChr, float Baseline)
	{
		if (Same(X, UChr))
		{
			return Baseline;
		}
		if (Same(X, 0.f))
		{
			return Extremes.X;
		}
		if (Same(X, 1.f))
		{
			return Extremes.Y;
		}
		if (X < UChr)
		{
			const float T = X / UChr;
			return (1.f - T) * Extremes.X + T * Baseline;
		}
		const float T = (X - UChr) / (1.f - UChr);
		return (1.f - T) * Baseline + T * Extremes.Y;
	}

	bool Compute(const UMwhSkinModel& Model, int32 Index, TConstArrayView<uint16> LFComplement, float U, float V, FMwhSkinTone& Out, bool b4kAlbedo)
	{
		if (!FitsModel(Model, Index, LFComplement))
		{
			return false;
		}
		const int32 Res = Model.Resolution;
		const FMwhSkinTextureParams& P = Model.Textures[Index];
		U = FMath::Clamp(U, 0.f, 1.f);
		V = FMath::Clamp(V, 0.f, 1.f);

		Out.Resolution = Res;
		Out.ModelV = UIToModel(Model, U, V);
		Out.GainLF = Piecewise(P.GainLF, U, P.UChr, 1.f);
		Out.GainHF = Piecewise(P.GainHF, U, P.UChr, 1.f);
		Out.RednessHF = Piecewise(P.RednessHF, U, P.UChr, 0.f);
		Out.SaturationHF = Piecewise(P.SaturationHF, U, P.UChr, 1.f);
		Out.YellownessLF = Piecewise(P.YellownessLF, U, P.UChr, 0.f);
		const FVector3f Tone = ToneAt(Model, Out.ModelV);
		Out.ToneSRGB = FLinearColor(Tone.X, Tone.Y, Tone.Z, 1.f);

		// The graded high frequency is linear in the stored value t: gain * redness * saturation * (min + range * t).
		// Saturation pulls each channel towards the mean of the three; redness scales red.
		// (the range of the albedo that is bound: the 4k one has its own)
		const FVector3f HFMin = b4kAlbedo ? P.HFRangeMin4k : P.HFRangeMin;
		const FVector3f HFMax = b4kAlbedo ? P.HFRangeMax4k : P.HFRangeMax;
		const FVector3f Range = HFMax - HFMin;
		const float Sat = Out.SaturationHF;
		const float Mix = (1.f - Sat) / 3.f;
		const float RowScale[3] = { Out.GainHF * (1.f - Out.RednessHF), Out.GainHF, Out.GainHF };
		FVector3f Rows[3];
		FVector3f Constant;
		for (int32 Row = 0; Row < 3; ++Row)
		{
			FVector3f L(Mix, Mix, Mix);
			L[Row] += Sat;
			Rows[Row] = FVector3f(L.X * Range.X, L.Y * Range.Y, L.Z * Range.Z) * RowScale[Row];
			Constant[Row] = FVector3f::DotProduct(L, HFMin) * RowScale[Row];
		}
		Out.HFRowR = Rows[0];
		Out.HFRowG = Rows[1];
		Out.HFRowB = Rows[2];

		// Low frequency: the tone model (with its masked yellowness grading of the v0 basis), plus this index's complement
		const FLowFrequency Low(Model, P, LFComplement, Out.ModelV, Out.GainLF, Out.YellownessLF);
		Out.LF.SetNumUninitialized(Res * Res);
		for (int32 Pixel = 0; Pixel < Res * Res; ++Pixel)
		{
			FVector3f& Dst = Out.LF[Pixel];
			for (int32 C = 0; C < 3; ++C)
			{
				Dst[C] = Low(Pixel, C) + Tone[C] + Constant[C];
			}
		}
		return true;
	}

	FVector3f BodyBias(const FLinearColor& ToneSRGB)
	{
		return FVector3f(float(FMath::Pow(double(ToneSRGB.R), 2.2) * 256.0), float(FMath::Pow(double(ToneSRGB.G), 2.2) * 256.0),
			float(FMath::Pow(double(ToneSRGB.B), 2.2) * 256.0));
	}

	FVector3f BodyGain(float U)
	{
		// Two quadratics per channel (light and dark halves of the tone range), coefficients (x^2, x, 1)
		static const float Light[3][3] = { { 111.976f, -141.994f, 57.f }, { 55.9888f, -69.9972f, 28.f }, { 39.992f, -49.998f, 20.f } };
		static const float Dark[3][3] = { { 56.f, -130.f, 81.f }, { 16.f, -40.f, 26.f }, { -8.f, 6.f, 4.f } };
		const float (*C)[3] = U < 0.5f ? Light : Dark;
		FVector3f Out;
		for (int32 Channel = 0; Channel < 3; ++Channel)
		{
			Out[Channel] = C[Channel][0] * U * U + C[Channel][1] * U + C[Channel][2];
		}
		return Out;
	}

	FLinearColor ScleraTint(float U)
	{
		return FMath::Lerp(FLinearColor::White, FLinearColor(0.77f, 0.71f, 0.68f), U);
	}

	bool ComputeAnimated(const UMwhSkinModel& Model, const UMwhFaceAnimatedMaps& Maps, int32 Map, float U, FMwhAnimatedTone& Out)
	{
		const int32 Res = Model.Resolution;
		const int32 Count = Res * Res * 3;
		if (!Model.Textures.IsValidIndex(Maps.Index) || Map < 0 || Map > 2 || Maps.ColorLF.Num() != 3 * Count || Maps.LFRangeMin.Num() != 3
			|| Maps.LFRangeMax.Num() != 3 || Maps.HFRangeMin.Num() != 3 || Maps.HFRangeMax.Num() != 3)
		{
			return false;
		}
		const FMwhSkinTextureParams& P = Model.Textures[Maps.Index];
		U = FMath::Clamp(U, 0.f, 1.f);
		const float GainLF = Piecewise(P.GainLF, U, P.UChr, 1.f);
		const float GainHF = Piecewise(P.GainHF, U, P.UChr, 1.f);
		Out.Resolution = Res;
		Out.Offset = Maps.HFRangeMin[Map] * GainHF;
		Out.Scale = (Maps.HFRangeMax[Map] - Maps.HFRangeMin[Map]) * GainHF;
		const FVector3f Min = Maps.LFRangeMin[Map];
		const FVector3f Range = Maps.LFRangeMax[Map] - Maps.LFRangeMin[Map];
		const uint16* LF = Maps.ColorLF.GetData() + Map * Count;
		Out.LF.SetNumUninitialized(Res * Res);
		for (int32 Pixel = 0; Pixel < Res * Res; ++Pixel)
		{
			for (int32 C = 0; C < 3; ++C)
			{
				Out.LF[Pixel][C] = GainLF * (Min[C] + (1.f / 65535.f) * float(LF[Pixel * 3 + C]) * Range[C]);
			}
		}
		return true;
	}

	void EvaluateAnimatedFull(const FMwhAnimatedTone& Tone, TConstArrayView<uint8> HF, int32 Size, TArray<FColor>& Out)
	{
		// as EvaluateFull: the same resize of the low frequency, then the Creator's encoding of the delta
		FMwhSkinTone Neutral;
		Neutral.Resolution = Tone.Resolution;
		Neutral.LF = Tone.LF;
		for (FVector3f& L : Neutral.LF)
		{
			L += Tone.Offset;
		}
		Neutral.HFRowR = FVector3f(Tone.Scale.X, 0.f, 0.f);
		Neutral.HFRowG = FVector3f(0.f, Tone.Scale.Y, 0.f);
		Neutral.HFRowB = FVector3f(0.f, 0.f, Tone.Scale.Z);
		Neutral.bAnimatedDelta = true;
		EvaluateFull(Neutral, HF, Size, Out);
	}

	void EvaluateFull(const FMwhSkinTone& Tone, TConstArrayView<uint8> HF, int32 Size, TArray<FColor>& Out)
	{
		const int32 Res = Tone.Resolution;
		Out.SetNumUninitialized(Size * Size);
		if (Res <= 0 || HF.Num() != Size * Size * 3 || Tone.LF.Num() != Res * Res)
		{
			FMemory::Memzero(Out.GetData(), Out.Num() * sizeof(FColor));
			return;
		}
		// (an animated map: the Creator stores saturate(2 * delta + 0.5))
		const float Gain = Tone.bAnimatedDelta ? 2.f : 1.f;
		const float Bias = Tone.bAnimatedDelta ? 0.5f : 0.f;
		// Taps and weights along one axis (the same for x and y)
		TArray<int32> Taps;
		TArray<float> Weights;
		Taps.SetNumUninitialized(Size * 4);
		Weights.SetNumUninitialized(Size * 4);
		for (int32 X = 0; X < Size; ++X)
		{
			const float F = (float(X) + 0.5f) * float(Res) / float(Size) - 0.5f;
			const int32 I = FMath::FloorToInt32(F);
			CubicWeights(F - float(I), &Weights[X * 4]);
			for (int32 K = 0; K < 4; ++K)
			{
				Taps[X * 4 + K] = FMath::Clamp(I - 1 + K, 0, Res - 1);
			}
		}
		// Horizontal pass over the low-resolution rows, then vertical
		TArray<FVector3f> Rows;
		Rows.SetNumUninitialized(Res * Size);
		for (int32 Y = 0; Y < Res; ++Y)
		{
			for (int32 X = 0; X < Size; ++X)
			{
				FVector3f Sum = FVector3f::ZeroVector;
				for (int32 K = 0; K < 4; ++K)
				{
					Sum += Tone.LF[Y * Res + Taps[X * 4 + K]] * Weights[X * 4 + K];
				}
				Rows[Y * Size + X] = Sum;
			}
		}
		ParallelFor(Size, [&](int32 Y)
			{
				for (int32 X = 0; X < Size; ++X)
				{
					FVector3f Value = FVector3f::ZeroVector;
					for (int32 K = 0; K < 4; ++K)
					{
						Value += Rows[Taps[Y * 4 + K] * Size + X] * Weights[Y * 4 + K];
					}
					const uint8* Texel = &HF[(Y * Size + X) * 3];
					const FVector3f T(float(Texel[0]) / 255.f, float(Texel[1]) / 255.f, float(Texel[2]) / 255.f);
					Value.X += FVector3f::DotProduct(Tone.HFRowR, T);
					Value.Y += FVector3f::DotProduct(Tone.HFRowG, T);
					Value.Z += FVector3f::DotProduct(Tone.HFRowB, T);
					auto Byte = [Gain, Bias](float C) { return uint8(FMath::Clamp(C * Gain + Bias, 0.f, 1.f) * 255.f); };
					Out[Y * Size + X] = FColor(Byte(Value.X), Byte(Value.Y), Byte(Value.Z), 255);
				}
			});
	}
}
