#include "MwhSkinMaps.h"

#include "Engine/Texture2D.h"
#include "Hash/xxhash.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "ImageCore.h"
#include "Misc/ScopeLock.h"
#include "Modules/ModuleManager.h"
#include "MwhCreatorTypes.h"
#include "MwhExport.h"
#include "Tasks/Pipe.h"
#include "Tasks/Task.h"
#include "TextureResource.h"

#include <atomic>

DEFINE_LOG_CATEGORY_STATIC(LogMwhSkinMaps, Log, All);

// (a named namespace: the module builds as unity files, where two files' unnamed namespaces would meet)
namespace MwhSkinMapsImpl
{
	using namespace MwhSkinMaps;

	// The parameters and what each is read as: FMetaHumanCharacterSkinMaterials' two name tables, SetFaceTextureProperties and SetBodyTextureProperties. The body's
	// and the chest's base colours are finished colours here (the tone is not laid over them, "Use Texture Override"), so they are sRGB pictures, as Unreal
	// imports a colour picture
	const FMap Table[] = {
		{ TEXT("FaceBasecolor"), TEXT("Base Color"), TEXT("Your own picture of the face's skin color. It takes the place of the skin tone and the face texture; makeup and freckles still go on top."),
			nullptr, false, false, false, true, TEXTUREGROUP_Character },
		{ TEXT("FaceBasecolorAnimatedCM1"), TEXT("Base Color Animated CM1"), TEXT("The first map of color changes that come with expressions. Middle grey changes nothing."),
			nullptr, false, false, false, false, TEXTUREGROUP_Character },
		{ TEXT("FaceBasecolorAnimatedCM2"), TEXT("Base Color Animated CM2"), TEXT("The second map of color changes that come with expressions. Middle grey changes nothing."),
			nullptr, false, false, false, false, TEXTUREGROUP_Character },
		{ TEXT("FaceBasecolorAnimatedCM3"), TEXT("Base Color Animated CM3"), TEXT("The third map of color changes that come with expressions. Middle grey changes nothing."),
			nullptr, false, false, false, false, TEXTUREGROUP_Character },
		{ TEXT("FaceNormal"), TEXT("Normal"), TEXT("The fine relief of the face's skin, as a normal map in Unreal's form (DirectX)."),
			TEXT("Normal"), false, false, true, true, TEXTUREGROUP_CharacterNormalMap },
		{ TEXT("FaceNormalAnimatedWM1"), TEXT("Normal Animated WM1"), TEXT("The first map of wrinkles that come with expressions."),
			TEXT("Normal Animated Delta wm1"), false, false, false, false, TEXTUREGROUP_CharacterNormalMap },
		{ TEXT("FaceNormalAnimatedWM2"), TEXT("Normal Animated WM2"), TEXT("The second map of wrinkles that come with expressions."),
			TEXT("Normal Animated Delta wm2"), false, false, false, false, TEXTUREGROUP_CharacterNormalMap },
		{ TEXT("FaceNormalAnimatedWM3"), TEXT("Normal Animated WM3"), TEXT("The third map of wrinkles that come with expressions."),
			TEXT("Normal Animated Delta wm3"), false, false, false, false, TEXTUREGROUP_CharacterNormalMap },
		{ TEXT("FaceCavity"), TEXT("Cavity"), TEXT("Where the face's pores and creases are: a grey picture, darker in the hollows."),
			TEXT("Cavity"), false, false, false, true, TEXTUREGROUP_CharacterSpecular },
		{ TEXT("BodyBasecolor"), TEXT("Body Base Color"), TEXT("Your own picture of the body's skin color, shown without the skin tone. The neck and chest then show the face's maps down to their edge: bring a Base Color that matches."),
			TEXT("Basecolor"), true, true, false, false, TEXTUREGROUP_Character },
		{ TEXT("BodyNormal"), TEXT("Body Normal"), TEXT("The fine relief of the body's skin, as a normal map in Unreal's form (DirectX)."),
			TEXT("Normal"), true, false, true, false, TEXTUREGROUP_CharacterNormalMap },
		{ TEXT("BodyCavity"), TEXT("Body Cavity"), TEXT("Where the body's pores and creases are: a grey picture, darker in the hollows."),
			TEXT("Cavity"), true, false, false, false, TEXTUREGROUP_CharacterSpecular },
		{ TEXT("BodyUnderwearBasecolor"), TEXT("Body Underwear Base Color"), TEXT("Your own picture of the underwear's color on the body."),
			TEXT("Underwear_Body_BaseColor"), true, true, false, false, TEXTUREGROUP_Character },
		{ TEXT("BodyUnderwearNormal"), TEXT("Body Underwear Normal"), TEXT("The folds and the weave of the underwear on the body, as a normal map."),
			TEXT("Underwear_Body_Normal"), true, false, true, false, TEXTUREGROUP_CharacterNormalMap },
		{ TEXT("ChestBasecolor"), TEXT("Chest Base Color"), TEXT("The skin color of the neck and chest, which belong to the head's mesh; the skin tone is laid over it. It does not show while Body Base Color is your own."),
			TEXT("Color_CHEST"), false, true, false, false, TEXTUREGROUP_Character },
		{ TEXT("ChestNormal"), TEXT("Chest Normal"), TEXT("The fine relief of the neck and chest. It does not show while Body Base Color is your own."),
			TEXT("Normal_CHEST"), false, false, true, false, TEXTUREGROUP_CharacterNormalMap },
		{ TEXT("ChestCavity"), TEXT("Chest Cavity"), TEXT("The pores and creases of the neck and chest. It does not show while Body Base Color is your own."),
			TEXT("Cavity_Chest"), false, false, false, false, TEXTUREGROUP_CharacterSpecular },
		{ TEXT("ChestUnderwearBasecolor"), TEXT("Chest Underwear Base Color"), TEXT("The underwear's color where it lies on the neck and chest."),
			TEXT("Underwear_Chest_BaseColor"), false, true, false, false, TEXTUREGROUP_Character },
		{ TEXT("ChestUnderwearNormal"), TEXT("Chest Underwear Normal"), TEXT("The underwear's folds and weave where it lies on the neck and chest."),
			TEXT("Underwear_Chest_Normal"), false, false, true, false, TEXTUREGROUP_CharacterNormalMap },
	};
	static_assert(UE_ARRAY_COUNT(Table) == MwhSkinMaps::Num);

	constexpr const TCHAR* EntryFolder = TEXT("maps/");

	/** The files, by key (the character's file is packed on a task) */
	struct FFiles
	{
		FCriticalSection Lock;
		TMap<FString, TSharedPtr<const TArray<uint8>>> ByKey;
	};
	FFiles& Files()
	{
		static FFiles Instance;
		return Instance;
	}

	struct FJob
	{
		FPixels Pixels;
		std::atomic<bool> bDone{ false };
	};
	/** The maps being unpacked, or ready and not taken yet (the game thread's) */
	TMap<TPair<int32, FString>, TSharedRef<FJob>>& Jobs()
	{
		static TMap<TPair<int32, FString>, TSharedRef<FJob>> Instance;
		return Instance;
	}
	/** One map after the other: a 4096 map takes some 150 MB while it is unpacked */
	UE::Tasks::FPipe& Pipe()
	{
		static UE::Tasks::FPipe& Instance = *new UE::Tasks::FPipe(UE_SOURCE_LOCATION);
		return Instance;
	}

	IImageWrapperModule& Images()
	{
		return FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
	}

	/** The picture's size from the file's head, without unpacking it; false with the reason where it cannot be a map */
	bool Measure(TConstArrayView<uint8> Bytes, int32& OutSide, FString& OutWhy)
	{
		OutSide = 0;
		if (Bytes.Num() > MostBytes)
		{
			OutWhy = FString::Printf(TEXT("is over %d MB"), int32(MostBytes >> 20));
			return false;
		}
		const TSharedPtr<IImageWrapper> Wrapper = Extension(Bytes) ? Images().CreateImageWrapper(Images().DetectImageFormat(Bytes.GetData(), Bytes.Num())) : nullptr;
		if (!Wrapper.IsValid())
		{
			OutWhy = TEXT("is not a PNG or JPEG picture");
			return false;
		}
		if (!Wrapper->SetCompressed(Bytes.GetData(), Bytes.Num()))
		{
			OutWhy = TEXT("cannot be read: the file is damaged");
			return false;
		}
		const int64 Width = Wrapper->GetWidth(), Height = Wrapper->GetHeight();
		if (Width != Height || Width < LeastSide || Width > MostSide || !FMath::IsPowerOfTwo(Width))
		{
			OutWhy = FString::Printf(TEXT("is %lld x %lld pixels. A map is a square of 256, 512, 1024, 2048 or 4096 pixels a side"), (long long)Width, (long long)Height);
			return false;
		}
		OutSide = int32(Width);
		return true;
	}

	/** The picture as it is stored, 8 bits a channel: no colour conversion */
	bool Unpack(TConstArrayView<uint8> Bytes, FImage& OutImage, int32& OutSide, FString& OutWhy)
	{
		if (!Measure(Bytes, OutSide, OutWhy))
		{
			return false;
		}
		if (!Images().DecompressImage(Bytes.GetData(), Bytes.Num(), OutImage) || OutImage.SizeX != OutSide || OutImage.SizeY != OutSide)
		{
			OutWhy = TEXT("cannot be read: the file is damaged");
			return false;
		}
		OutImage.GammaSpace = EGammaSpace::Linear;
		OutImage.ChangeFormat(ERawImageFormat::BGRA8, EGammaSpace::Linear);
		return true;
	}

	/** The next mip: each pixel the mean of four */
	TArray64<uint8> Halve(const TArray64<uint8>& Pixels, int32 Side)
	{
		const int64 Half = Side / 2, Stride = int64(Side) * 4;
		TArray64<uint8> Out;
		Out.SetNumUninitialized(Half * Half * 4);
		uint8* To = Out.GetData();
		for (int64 Y = 0; Y < Half; ++Y)
		{
			const uint8* A = Pixels.GetData() + 2 * Y * Stride;
			const uint8* B = A + Stride;
			for (int64 X = 0; X < Half; ++X, A += 8, B += 8, To += 4)
			{
				for (int32 C = 0; C < 4; ++C)
				{
					To[C] = uint8((int32(A[C]) + A[C + 4] + B[C] + B[C + 4] + 2) >> 2);
				}
			}
		}
		return Out;
	}

	void MakePixels(TConstArrayView<uint8> Bytes, const FMap& Map, int32 Most, FPixels& Out)
	{
		int32 Side = 0;
		TArray64<uint8> Pixels;
		{
			FImage Image;
			if (!Unpack(Bytes, Image, Side, Out.Error))
			{
				return;
			}
			Pixels = MoveTemp(Image.RawData);
		}
		while (Side > Most)
		{
			Pixels = Halve(Pixels, Side);
			Side /= 2;
		}
		Out.Side = Side;
		Out.Format = Map.bTwoChannels ? PF_R8G8 : PF_B8G8R8A8;
		for (;;)
		{
			TArray64<uint8> Next;
			if (Side > 1)
			{
				Next = Halve(Pixels, Side);
			}
			if (Map.bTwoChannels)
			{
				// (blue, green, red, alpha in memory: red and green are kept, the material makes blue from them)
				const int64 Count = int64(Side) * Side;
				TArray64<uint8> Two;
				Two.SetNumUninitialized(Count * 2);
				for (int64 P = 0; P < Count; ++P)
				{
					Two[2 * P] = Pixels[4 * P + 2];
					Two[2 * P + 1] = Pixels[4 * P + 1];
				}
				Pixels = MoveTemp(Two);
			}
			Out.Mips.Add(MoveTemp(Pixels));
			if (Side == 1)
			{
				return;
			}
			Pixels = MoveTemp(Next);
			Side /= 2;
		}
	}
}

namespace MwhSkinMaps
{
	using namespace MwhSkinMapsImpl;

	const FMap& Get(int32 Map)
	{
		return Table[FMath::Clamp(Map, 0, int32(MwhSkinMaps::Num) - 1)];
	}

	int32 Find(const FString& Name)
	{
		for (int32 Map = 0; Map < MwhSkinMaps::Num; ++Map)
		{
			if (Name == Table[Map].Name)
			{
				return Map;
			}
		}
		return INDEX_NONE;
	}

	const FMwhSkinMapOverride* Of(const FMwhTextureMaterialOverrides& Overrides, int32 Map)
	{
		const TCHAR* Name = Get(Map).Name;
		return Overrides.Maps.FindByPredicate([Name](const FMwhSkinMapOverride& Own) { return Own.Map == Name; });
	}

	bool Check(TConstArrayView<uint8> Bytes, const FString& FileName, int32& OutSide, FString& OutWhy)
	{
		FString Why;
		if (Measure(Bytes, OutSide, Why))
		{
			return true;
		}
		OutWhy = FString::Printf(TEXT("%s %s."), *FileName, *Why);
		return false;
	}

	const TCHAR* Extension(TConstArrayView<uint8> Bytes)
	{
		if (Bytes.Num() > 24 && Bytes[0] == 0x89 && Bytes[1] == 'P' && Bytes[2] == 'N' && Bytes[3] == 'G')
		{
			return TEXT("png");
		}
		return Bytes.Num() > 24 && Bytes[0] == 0xff && Bytes[1] == 0xd8 && Bytes[2] == 0xff ? TEXT("jpg") : nullptr;
	}

	FString Keep(TArray<uint8>&& Bytes)
	{
		if (!Extension(Bytes))
		{
			return FString();
		}
		const FString Key = FString::Printf(TEXT("%016llx"), (unsigned long long)FXxHash64::HashBuffer(Bytes.GetData(), uint64(Bytes.Num())).Hash);
		FScopeLock Guard(&Files().Lock);
		if (!Files().ByKey.Contains(Key))
		{
			Files().ByKey.Add(Key, TSharedPtr<const TArray<uint8>>(MakeShared<TArray<uint8>>(MoveTemp(Bytes))));
		}
		return Key;
	}

	TSharedPtr<const TArray<uint8>> File(const FString& Key)
	{
		FScopeLock Guard(&Files().Lock);
		return Files().ByKey.FindRef(Key);
	}

	bool AsPng(const FString& Key, TArray<uint8>& OutPng)
	{
		const TSharedPtr<const TArray<uint8>> Bytes = File(Key);
		if (!Bytes.IsValid())
		{
			return false;
		}
		if (FCString::Strcmp(Extension(*Bytes), TEXT("png")) == 0)
		{
			OutPng = *Bytes;
			return true;
		}
		FImage Image;
		int32 Side = 0;
		FString Why;
		if (!Unpack(*Bytes, Image, Side, Why))
		{
			return false;
		}
		TArray<FColor> Pixels;
		Pixels.Append(Image.AsBGRA8().GetData(), Side * Side);
		return MwhExport::EncodeOpaquePng(Pixels, Side, Side, OutPng);
	}

	TArray<TPair<FString, TSharedPtr<const TArray<uint8>>>> Entries(const FMwhTextureMaterialOverrides& Overrides)
	{
		TArray<TPair<FString, TSharedPtr<const TArray<uint8>>>> Out;
		TSet<FString> Added;
		for (const FMwhSkinMapOverride& Own : Overrides.Maps)
		{
			const TSharedPtr<const TArray<uint8>> Bytes = File(Own.Key);
			// (a file two maps use is in there once)
			if (Bytes.IsValid() && !Added.Contains(Own.Key))
			{
				Added.Add(Own.Key);
				Out.Emplace(FString::Printf(TEXT("%s%s.%s"), EntryFolder, *Own.Key, Extension(*Bytes)), Bytes);
			}
		}
		return Out;
	}

	bool IsEntry(const FString& Name)
	{
		return Name.StartsWith(EntryFolder, ESearchCase::IgnoreCase) && (Name.EndsWith(TEXT(".png")) || Name.EndsWith(TEXT(".jpg")));
	}

	int32 Tidy(FMwhTextureMaterialOverrides& Overrides, TArray<FString>* OutLost)
	{
		const int32 Before = Overrides.Maps.Num();
		TSet<FString> Seen;
		Overrides.Maps.RemoveAll([&Seen, OutLost](FMwhSkinMapOverride& Own)
			{
				bool bTwice = false;
				Seen.Add(Own.Map, &bTwice);
				Own.File.LeftInline(120);
				const int32 Map = Find(Own.Map);
				const bool bLost = Map == INDEX_NONE || !File(Own.Key).IsValid();
				if (bLost && !bTwice && OutLost)
				{
					OutLost->AddUnique(!Own.File.IsEmpty() ? Own.File : Map != INDEX_NONE ? FString(Get(Map).Label) : Own.Map.Left(40));
				}
				return bTwice || bLost;
			});
		return Before - Overrides.Maps.Num();
	}

	EState Request(const FString& Key, int32 Map, FString* OutError)
	{
		check(IsInGameThread());
		const TPair<int32, FString> Id(Map, Key);
		if (const TSharedRef<FJob>* Found = Jobs().Find(Id))
		{
			const FJob& Job = Found->Get();
			if (!Job.bDone.load(std::memory_order_acquire))
			{
				return EState::Working;
			}
			if (OutError)
			{
				*OutError = Job.Pixels.Error;
			}
			return Job.Pixels.Mips.IsEmpty() ? EState::Failed : EState::Ready;
		}
		const TSharedRef<FJob> Job = MakeShared<FJob>();
		Jobs().Add(Id, Job);
		const TSharedPtr<const TArray<uint8>> Bytes = File(Key);
		if (!Bytes.IsValid())
		{
			Job->Pixels.Error = TEXT("is not here any more");
			Job->bDone.store(true, std::memory_order_release);
			return Request(Key, Map, OutError);
		}
		// (the module is there before the task asks for it)
		Images();
		const int32 Most = Get(Map).b4k ? MostSide : 2048;
		Pipe().Launch(UE_SOURCE_LOCATION, [Job, Bytes, Map, Most]()
			{
				MakePixels(*Bytes, Get(Map), Most, Job->Pixels);
				Job->bDone.store(true, std::memory_order_release);
			});
		return EState::Working;
	}

	UTexture2D* Take(const FString& Key, int32 Map)
	{
		check(IsInGameThread());
		const TPair<int32, FString> Id(Map, Key);
		const TSharedRef<FJob>* Found = Jobs().Find(Id);
		if (!Found || !(*Found)->bDone.load(std::memory_order_acquire) || (*Found)->Pixels.Mips.IsEmpty())
		{
			return nullptr;
		}
		const TSharedRef<FJob> Job = *Found;
		Jobs().Remove(Id);
		const FPixels& Pixels = Job->Pixels;
		UTexture2D* Texture = UTexture2D::CreateTransient(Pixels.Side, Pixels.Side, Pixels.Format);
		if (!Texture)
		{
			return nullptr;
		}
		Texture->SRGB = Get(Map).bSRGB;
		Texture->LODGroup = Get(Map).Group;
		Texture->NeverStream = true;
		FTexturePlatformData* Data = Texture->GetPlatformData();
		int32 Side = Pixels.Side;
		for (int32 Index = 0; Index < Pixels.Mips.Num(); ++Index, Side = FMath::Max(1, Side / 2))
		{
			if (Index > 0)
			{
				Data->Mips.Add(new FTexture2DMipMap(Side, Side, 1));
			}
			FTexture2DMipMap& Mip = Data->Mips[Index];
			Mip.BulkData.Lock(LOCK_READ_WRITE);
			FMemory::Memcpy(Mip.BulkData.Realloc(Pixels.Mips[Index].Num()), Pixels.Mips[Index].GetData(), Pixels.Mips[Index].Num());
			Mip.BulkData.Unlock();
		}
		Texture->UpdateResource();
		UE_LOGF(LogMwhSkinMaps, Display, "UE_RUN MWH_OWN_MAP %ls side=%d mips=%d", Get(Map).Name, Pixels.Side, Pixels.Mips.Num());
		return Texture;
	}

	void DropPixels()
	{
		check(IsInGameThread());
		// (one still at work is let go of too: its task holds what it writes)
		Jobs().Reset();
	}
}
