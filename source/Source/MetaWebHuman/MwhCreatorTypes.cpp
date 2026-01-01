#include "MwhCreatorTypes.h"

#include "Engine/Engine.h"
#include "Engine/Texture2D.h"
#include "UObject/StrongObjectPtr.h"

UTexture2D* MwhUnderwear::PrintColorTexture()
{
	static TStrongObjectPtr<UTexture2D> Texture;
	if (!Texture.IsValid() && GEngine)
	{
		constexpr int32 Size = 4;
		UTexture2D* New = UTexture2D::CreateTransient(Size, Size, PF_B8G8R8A8, TEXT("MwhUnderwearPrintColor"));
		if (!New || !New->GetPlatformData() || New->GetPlatformData()->Mips.IsEmpty())
		{
			return nullptr;
		}
		FTexture2DMipMap& Mip = New->GetPlatformData()->Mips[0];
		uint8* Data = static_cast<uint8*>(Mip.BulkData.Lock(LOCK_READ_WRITE));
		for (int32 Pixel = 0; Pixel < Size * Size; ++Pixel)
		{
			Data[Pixel * 4 + 0] = 128;   // B
			Data[Pixel * 4 + 1] = 128;   // G
			Data[Pixel * 4 + 2] = 128;   // R
			Data[Pixel * 4 + 3] = 255;
		}
		Mip.BulkData.Unlock();
		New->SRGB = true;
		New->Filter = TF_Nearest;
		New->NeverStream = true;
		New->UpdateResource();
		Texture.Reset(New);
	}
	return Texture.Get();
}

const TCHAR* FMwhAccentRegions::RegionName(int32 Index)
{
	static const TCHAR* Names[Num] = { TEXT("Scalp"), TEXT("Forehead"), TEXT("Nose"), TEXT("UnderEye"), TEXT("Cheeks"), TEXT("Lips"),
		TEXT("Chin"), TEXT("Ears") };
	return Names[FMath::Clamp(Index, 0, Num - 1)];
}

FMwhAccentRegionProperties& FMwhAccentRegions::Region(int32 Index)
{
	switch (Index)
	{
	case 0: return Scalp;
	case 1: return Forehead;
	case 2: return Nose;
	case 3: return UnderEye;
	case 4: return Cheeks;
	case 5: return Lips;
	case 6: return Chin;
	default: return Ears;
	}
}
