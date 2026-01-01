#include "MwhExportMaps.h"

#include "ImageUtils.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhExport.h"

bool MwhExport::EncodeMap(EMap Kind, const FMwhAnimatedTone& Tone, TArray<FColor>& Pixels, int32 Width, int32 Height, TArray<uint8>& OutPng)
{
	if (Width <= 0 || Height <= 0 || Pixels.Num() != Width * Height)
	{
		return false;
	}
	switch (Kind)
	{
	case EMap::Normal:
		RebuildNormal(Pixels);
		break;
	case EMap::Animated:
	{
		if (Width != Height || Tone.LF.Num() != Tone.Resolution * Tone.Resolution || Tone.Resolution <= 0)
		{
			return false;
		}
		TArray<uint8> Rgb;
		Rgb.SetNumUninitialized(Pixels.Num() * 3);
		for (int32 Pixel = 0; Pixel < Pixels.Num(); ++Pixel)
		{
			Rgb[Pixel * 3 + 0] = Pixels[Pixel].R;
			Rgb[Pixel * 3 + 1] = Pixels[Pixel].G;
			Rgb[Pixel * 3 + 2] = Pixels[Pixel].B;
		}
		MwhSkinSynthesis::EvaluateAnimatedFull(Tone, Rgb, Width, Pixels);
		break;
	}
	case EMap::Eyelashes:
		// (the Creator's tint, a dark brown: mh.Character.DCCExport.EyelashesTint)
		for (FColor& Pixel : Pixels)
		{
			Pixel = FColor(0x1A, 0x12, 0x0F, Pixel.R);
		}
		return EncodePng(Pixels, Width, Height, OutPng);
	default:
		break;
	}
	return EncodeOpaquePng(Pixels, Width, Height, OutPng);
}

bool MwhExport::CutSquare(const TArray<FColor>& Pixels, int32 Width, int32 Height, const FVector2D& Centre, double HalfSize, int32 MaxSize, TArray<FColor>& Out, int32& OutSize)
{
	if (Width <= 0 || Height <= 0 || Pixels.Num() != Width * Height)
	{
		return false;
	}
	const int32 Side = FMath::Clamp(FMath::RoundToInt32(HalfSize * 2.0), 1, FMath::Min(Width, Height));
	const int32 Left = FMath::Clamp(FMath::RoundToInt32(Centre.X - Side * 0.5), 0, Width - Side);
	const int32 Top = FMath::Clamp(FMath::RoundToInt32(Centre.Y - Side * 0.5), 0, Height - Side);
	TArray<FColor> Square;
	Square.SetNumUninitialized(Side * Side);
	for (int32 Row = 0; Row < Side; ++Row)
	{
		FMemory::Memcpy(Square.GetData() + Row * Side, Pixels.GetData() + (Top + Row) * Width + Left, SIZE_T(Side) * sizeof(FColor));
	}
	OutSize = FMath::Min(Side, MaxSize);
	if (OutSize == Side)
	{
		Out = MoveTemp(Square);
	}
	else
	{
		FImageUtils::ImageResize(Side, Side, Square, OutSize, OutSize, Out, /*bLinearSpace*/ false);
	}
	return Out.Num() == OutSize * OutSize;
}

void MwhExport::ReadDccMasks(TArray<TPair<FString, TArray<uint8>>>& OutFiles)
{
	// (by name: a page's loose files cannot be listed)
	static const TCHAR* const Names[] = { TEXT("head_wm1_msk_01"), TEXT("head_wm1_msk_02"), TEXT("head_wm1_msk_03"), TEXT("head_wm1_msk_04"), TEXT("head_wm2_msk_01"),
		TEXT("head_wm2_msk_02"), TEXT("head_wm2_msk_03"), TEXT("head_wm3_msk_01"), TEXT("head_wm3_msk_02"), TEXT("head_wm13_msk_01") };
	const FString Folder = FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir() / TEXT("MwhRig/Dcc/Masks"));
	for (const TCHAR* const Name : Names)
	{
		const FString File = FString(Name) + TEXT(".tga");
		TArray<uint8> Bytes;
		// (a page that has no such file may be answered with an error page: a TGA's third byte is its kind, 2 or 3 plain, 10 or 11 packed)
		if (FFileHelper::LoadFileToArray(Bytes, *(Folder / File), FILEREAD_Silent) && Bytes.Num() > 18 && (Bytes[2] == 2 || Bytes[2] == 3 || Bytes[2] == 10 || Bytes[2] == 11))
		{
			OutFiles.Emplace(File, MoveTemp(Bytes));
		}
	}
}
