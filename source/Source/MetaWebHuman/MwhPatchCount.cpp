#include "MwhPatchCount.h"

#include "Algo/Count.h"
#include "HAL/IConsoleManager.h"

namespace
{
	TAutoConsoleVariable<int32> CVarPatchCount(TEXT("mwh.Debug.PatchCount"), 0,
		TEXT("1: mwh.record writes no frame; it counts the small patches of skin inside a garment in each (the skin in flat green: mwh.Debug.SkinKey 1) and prints a MWH_PATCH line"));

	constexpr int32 SmallestPatch = 6, LargestPatch = 2500;   // (pixels; above it is skin that is bare by design)
	constexpr int32 RingWidth = 4;                            // (pixels round a patch that have to be one cloth, beyond the blended pixel at its edge)
	constexpr int32 NearSkin = 8;                             // (bare skin this close: the patch is its edge)
	constexpr float SameCloth = 0.85f;                        // (of the ring's pixels)

	/** The 4-connected parts of a mask: every pixel's part (0 outside the mask) and each part's size and box */
	struct FParts
	{
		TArray<int32> Of;
		TArray<int32> Sizes;
		TArray<FIntRect> Boxes;   // (the last pixel included)

		FParts(int32 Width, int32 Height, const TBitArray<>& Mask)
		{
			Of.SetNumZeroed(Width * Height);
			Sizes.Add(0);
			Boxes.Add(FIntRect());
			TArray<int32> Open;
			for (TConstSetBitIterator<> It(Mask); It; ++It)
			{
				if (Of[It.GetIndex()] != 0)
				{
					continue;
				}
				const int32 Part = Sizes.Add(0);
				FIntRect Box(Width, Height, -1, -1);
				Of[It.GetIndex()] = Part;
				Open.Add(It.GetIndex());
				while (!Open.IsEmpty())
				{
					const int32 At = Open.Pop(EAllowShrinking::No);
					const int32 X = At % Width, Y = At / Width;
					++Sizes[Part];
					Box.Min = Box.Min.ComponentMin(FIntPoint(X, Y));
					Box.Max = Box.Max.ComponentMax(FIntPoint(X, Y));
					const int32 Next[4] = { X > 0 ? At - 1 : -1, X + 1 < Width ? At + 1 : -1, Y > 0 ? At - Width : -1, Y + 1 < Height ? At + Width : -1 };
					for (const int32 N : Next)
					{
						if (N >= 0 && Mask[N] && Of[N] == 0)
						{
							Of[N] = Part;
							Open.Add(N);
						}
					}
				}
				Boxes.Add(Box);
			}
		}
	};

	/** A small window of the frame as a mask, grown and shrunk by whole pixels */
	struct FWindow
	{
		FIntPoint Size;
		TArray<bool> On;

		explicit FWindow(FIntPoint InSize) : Size(InSize) { On.SetNumZeroed(Size.X * Size.Y); }

		bool At(int32 X, int32 Y) const { return X >= 0 && Y >= 0 && X < Size.X && Y < Size.Y && On[Y * Size.X + X]; }

		FWindow Grown(int32 Steps) const
		{
			FWindow Out = *this;
			for (int32 Step = 0; Step < Steps; ++Step)
			{
				const FWindow Was = Out;
				for (int32 Y = 0; Y < Size.Y; ++Y)
				{
					for (int32 X = 0; X < Size.X; ++X)
					{
						Out.On[Y * Size.X + X] = Was.At(X, Y) || Was.At(X - 1, Y) || Was.At(X + 1, Y) || Was.At(X, Y - 1) || Was.At(X, Y + 1);
					}
				}
			}
			return Out;
		}
	};

	FIntVector Rgb(const FColor& C) { return FIntVector(C.R, C.G, C.B); }

	/** A nail's colour with the skin in the key's green; an orange garment has it too */
	bool IsNail(const FIntVector& C) { return C.X > 90 && C.X > 1.5f * C.Y && C.Y > 1.6f * C.Z; }

	template <typename T>
	T Median(TArray<T>& Values)
	{
		// (as numpy: the mean of the middle two)
		Values.Sort();
		const int32 Half = Values.Num() / 2;
		return Values.Num() % 2 ? Values[Half] : (Values[Half - 1] + Values[Half]) / T(2);
	}

	/** The stage: smooth grey that reaches the frame's edge */
	TBitArray<> FindStage(int32 Width, int32 Height, TConstArrayView<FColor> Pixels)
	{
		const auto Light = [&Pixels](int32 At) { return (int32(Pixels[At].R) + Pixels[At].G + Pixels[At].B) / 3; };
		TBitArray<> Grey(false, Pixels.Num());
		for (int32 At = 0; At < Pixels.Num(); ++At)
		{
			const FIntVector C = Rgb(Pixels[At]);
			if (FMath::Abs(C.X - C.Y) >= 9 || FMath::Abs(C.Y - C.Z) >= 9)
			{
				continue;
			}
			const int32 L = Light(At);
			const int32 Step = FMath::Max(At >= Width ? FMath::Abs(L - Light(At - Width)) : 0, At % Width > 0 ? FMath::Abs(L - Light(At - 1)) : 0);
			Grey[At] = Step < 5;
		}
		const FParts Parts(Width, Height, Grey);
		TBitArray<> Stage(false, Pixels.Num());
		for (TConstSetBitIterator<> It(Grey); It; ++It)
		{
			const FIntRect& Box = Parts.Boxes[Parts.Of[It.GetIndex()]];
			Stage[It.GetIndex()] = Box.Min.X == 0 || Box.Min.Y == 0 || Box.Max.X == Width - 1 || Box.Max.Y == Height - 1;
		}
		return Stage;
	}
}

bool MwhPatchCount::IsOn()
{
	return CVarPatchCount.GetValueOnGameThread() != 0;
}

int32 MwhPatchCount::FResult::Num(bool bSlivers) const
{
	return Algo::CountIf(Patches, [bSlivers](const FPatch& P) { return P.bSliver == bSlivers; });
}

FString MwhPatchCount::FResult::ToString() const
{
	FString Text = FString::Printf(TEXT("patches=%d slivers=%d skin_px=%d stage_px=%d at="), Num(false), Num(true), SkinPixels, StagePixels);
	for (int32 Index = 0; Index < FMath::Min(Patches.Num(), 12); ++Index)
	{
		const FPatch& P = Patches[Index];
		Text += FString::Printf(TEXT("%s%d:%d:%d%s:%02x%02x%02x"), Index ? TEXT(",") : TEXT(""), P.Centre.X, P.Centre.Y, P.Pixels, P.bSliver ? TEXT("s") : TEXT(""), P.Round.R,
			P.Round.G, P.Round.B);
	}
	return Patches.IsEmpty() ? Text + TEXT("-") : Text;
}

MwhPatchCount::FResult MwhPatchCount::Count(int32 Width, int32 Height, TConstArrayView<FColor> Pixels)
{
	FResult Out;
	if (Width < 8 || Height < 8 || Pixels.Num() != Width * Height)
	{
		return Out;
	}
	TBitArray<> Key(false, Pixels.Num()), Pale(false, Pixels.Num());
	for (int32 At = 0; At < Pixels.Num(); ++At)
	{
		const FIntVector C = Rgb(Pixels[At]);
		Key[At] = C.Y > 24 && C.Y > 1.6f * C.X && C.Y > 1.6f * C.Z;
		Pale[At] = C.Y > 24 && C.Y > 1.3f * C.X && C.Y > 1.3f * C.Z;
	}
	const FParts Skin(Width, Height, Key);
	// (a bare back in bright light washes out to the key's threshold: specks of it pass, and none of them is large. With the looser green it is one large part)
	const FParts PaleSkin(Width, Height, Pale);
	const TBitArray<> Stage = FindStage(Width, Height, Pixels);
	Out.SkinPixels = Key.CountSetBits();
	Out.StagePixels = Stage.CountSetBits();
	for (int32 Part = 1; Part < Skin.Sizes.Num(); ++Part)
	{
		const FIntRect Box = Skin.Boxes[Part];
		// (a patch cut by the frame's edge is not judged)
		if (Skin.Sizes[Part] < SmallestPatch || Skin.Sizes[Part] > LargestPatch || Box.Min.X <= 1 || Box.Min.Y <= 1 || Box.Max.X >= Width - 2 || Box.Max.Y >= Height - 2)
		{
			continue;
		}
		const int32 Margin = RingWidth + 2;
		const FIntPoint From(FMath::Max(Box.Min.X - Margin, 0), FMath::Max(Box.Min.Y - Margin, 0));
		const FIntPoint To(FMath::Min(Box.Max.X + Margin + 1, Width), FMath::Min(Box.Max.Y + Margin + 1, Height));
		FWindow Me(To - From), AnySkin(To - From);
		FIntPoint Sum = FIntPoint::ZeroValue;
		int32 Nails = 0, OfPale = 0;
		const auto Pixel = [&From, Width](int32 X, int32 Y) { return (From.Y + Y) * Width + From.X + X; };
		for (int32 Y = 0; Y < Me.Size.Y; ++Y)
		{
			for (int32 X = 0; X < Me.Size.X; ++X)
			{
				const int32 At = Pixel(X, Y);
				const int32 W = Y * Me.Size.X + X;
				Me.On[W] = Skin.Of[At] == Part;
				AnySkin.On[W] = Skin.Of[At] > 0;
				OfPale = Me.On[W] ? PaleSkin.Of[At] : OfPale;
				Sum += Me.On[W] ? FIntPoint(From.X + X, From.Y + Y) : FIntPoint::ZeroValue;
				Nails += IsNail(Rgb(Pixels[At]));
			}
		}
		if (PaleSkin.Sizes[OfPale] > LargestPatch)
		{
			continue;
		}
		// the ring round it, without the innermost pixel (the two surfaces' blend)
		const FWindow Inner = Me.Grown(1), Outer = Me.Grown(RingWidth), Beside = AnySkin.Grown(1);
		int32 Ring = 0, StageInRing = 0;
		TArray<int32> Cloth;
		for (int32 Y = 0; Y < Me.Size.Y; ++Y)
		{
			for (int32 X = 0; X < Me.Size.X; ++X)
			{
				if (Outer.At(X, Y) && !Inner.At(X, Y))
				{
					++Ring;
					StageInRing += Stage[Pixel(X, Y)];
					if (!Beside.At(X, Y))
					{
						Cloth.Add(Pixel(X, Y));
					}
				}
			}
		}
		// (skin beside the stage is a limb's edge; a nail's colour: a finger or a toe. Where most of the cloth round it has that colour, it is the cloth's: every patch in the orange
		// Swing Dress was taken for a toe)
		const int32 NailsInCloth = Algo::CountIf(Cloth, [&Pixels](int32 At) { return IsNail(Rgb(Pixels[At])); });
		if (Ring < 8 || StageInRing > 0.03f * Ring || (Nails > 3 && NailsInCloth < 0.5f * Cloth.Num()) || Cloth.Num() < 8)
		{
			continue;
		}
		bool bBareSkinNear = false;
		for (int32 Y = FMath::Max(Box.Min.Y - NearSkin, 0); Y <= FMath::Min(Box.Max.Y + NearSkin, Height - 1) && !bBareSkinNear; ++Y)
		{
			for (int32 X = FMath::Max(Box.Min.X - NearSkin, 0); X <= FMath::Min(Box.Max.X + NearSkin, Width - 1) && !bBareSkinNear; ++X)
			{
				bBareSkinNear = Skin.Sizes[Skin.Of[Y * Width + X]] > LargestPatch;
			}
		}
		if (bBareSkinNear)
		{
			continue;
		}
		// (skin in the shade beside it, greenish but under the key's threshold: skin beside skin)
		int32 Greenish = 0;
		TArray<float> Red, Green, Light;
		for (const int32 At : Cloth)
		{
			const FIntVector C = Rgb(Pixels[At]);
			Greenish += C.Y > C.X + 8 && C.Y > C.Z + 8;
			const float S = float(C.X + C.Y + C.Z) + 1.f;
			Red.Add(C.X / S);
			Green.Add(C.Y / S);
			Light.Add(S / 3.f);
		}
		if (Greenish > 0.15f * Cloth.Num())
		{
			continue;
		}
		TArray<float> Sorted = Red;
		const float MidRed = Median(Sorted);
		Sorted = Green;
		const float MidGreen = Median(Sorted);
		Sorted = Light;
		const float MidLight = Median(Sorted);
		// (dark cloth: its chromaticity is noise, its lightness says it)
		const float Tolerance = 0.035f + 0.6f / FMath::Max(MidLight, 4.f);
		int32 Alike = 0;
		for (int32 Index = 0; Index < Cloth.Num(); ++Index)
		{
			Alike += FMath::Max(FMath::Abs(Red[Index] - MidRed), FMath::Abs(Green[Index] - MidGreen)) < Tolerance
				&& Light[Index] > 0.35f * MidLight - 6.f && Light[Index] < 2.6f * MidLight + 12.f;
		}
		if (Alike < SameCloth * Cloth.Num())
		{
			continue;
		}
		FPatch& Patch = Out.Patches.AddDefaulted_GetRef();
		Patch.Pixels = Skin.Sizes[Part];
		Patch.Centre = Sum / Patch.Pixels;
		Patch.Round = FColor(uint8(MidRed * 3.f * MidLight), uint8(MidGreen * 3.f * MidLight), uint8(FMath::Max(1.f - MidRed - MidGreen, 0.f) * 3.f * MidLight));
		Patch.bSliver = true;
		for (int32 Y = 0; Y < Me.Size.Y && Patch.bSliver; ++Y)
		{
			for (int32 X = 0; X < Me.Size.X && Patch.bSliver; ++X)
			{
				Patch.bSliver = !(Me.At(X, Y) && Me.At(X - 1, Y) && Me.At(X + 1, Y) && Me.At(X, Y - 1) && Me.At(X, Y + 1));
			}
		}
	}
	return Out;
}
