#pragma once

#include "CoreMinimal.h"
#include "Engine/TextureDefines.h"
#include "PixelFormat.h"

class UTexture2D;
struct FMwhSkinMapOverride;
struct FMwhTextureMaterialOverrides;

/**
 * The visitor's own skin maps (Materials > Texture & Material Overrides). The look names them (FMwhTextureMaterialOverrides: which map, the file's name
 * and its key), so an Undo step costs nothing; the files themselves are kept here once each, in memory, for as long as the page is open. A character
 * file (.mwh) carries the ones it uses. A file is unpacked, with its mips, on a task of its own.
 */
namespace MwhSkinMaps
{
	/** The maps, in the order of the Creator's two lists (EFaceTextureType, EBodyTextureType). Its Body Underwear Mask is not among them: here that mask
	 *  is the print which keeps the body covered */
	enum EMap : int32
	{
		FaceColor,
		FaceColorCM1,
		FaceColorCM2,
		FaceColorCM3,
		FaceNormal,
		FaceNormalWM1,
		FaceNormalWM2,
		FaceNormalWM3,
		FaceCavity,
		BodyColor,
		BodyNormal,
		BodyCavity,
		BodyUnderwearColor,
		BodyUnderwearNormal,
		ChestColor,
		ChestNormal,
		ChestCavity,
		ChestUnderwearColor,
		ChestUnderwearNormal,
		Num
	};
	constexpr int32 FirstBodyMap = BodyColor;

	struct FMap
	{
		/** Its name in the files */
		const TCHAR* Name;
		/** The Creator's label, and the row's tooltip */
		const TCHAR* Label;
		const TCHAR* Tip;
		/** The material's texture parameter; null: the skin albedo's or an animated map's, which the material makes from two images (UMwhFaceAppearance) */
		const TCHAR* Parameter;
		/** On the body's material (else on the face's: the chest's maps are the head mesh's neck and chest) */
		bool bOnBody;
		bool bSRGB;
		/** A normal map that is read from red and green alone */
		bool bTwoChannels;
		/** Shown with up to 4096 pixels a side (the others with 2048, as this port's own) */
		bool b4k;
		TextureGroup Group;
	};
	METAWEBHUMAN_API const FMap& Get(int32 Map);
	/** The map of that name in the files; INDEX_NONE: none */
	METAWEBHUMAN_API int32 Find(const FString& Name);

	/** The look's map of that kind; null: the character's own is used */
	METAWEBHUMAN_API const FMwhSkinMapOverride* Of(const FMwhTextureMaterialOverrides& Overrides, int32 Map);

	/** The largest file, and the sizes a map can have (a square, a power of two) */
	constexpr int64 MostBytes = int64(64) << 20;
	constexpr int32 LeastSide = 256;
	constexpr int32 MostSide = 4096;

	/** Whether the file can be a skin map: its format, its size, its shape. OutWhy says in plain words why not. The game thread's */
	METAWEBHUMAN_API bool Check(TConstArrayView<uint8> Bytes, const FString& FileName, int32& OutSide, FString& OutWhy);

	/** Keeps a file and gives its key (the same file twice has one key); empty: it is no PNG and no JPEG file. Any thread */
	METAWEBHUMAN_API FString Keep(TArray<uint8>&& Bytes);
	/** The file of a key; null when it is not here. Any thread */
	METAWEBHUMAN_API TSharedPtr<const TArray<uint8>> File(const FString& Key);
	/** "png" or "jpg", by the file's first bytes; null: neither */
	METAWEBHUMAN_API const TCHAR* Extension(TConstArrayView<uint8> Bytes);

	/** The file of a key as a PNG file: its own bytes, or a JPEG's picture written as a PNG. Any thread */
	METAWEBHUMAN_API bool AsPng(const FString& Key, TArray<uint8>& OutPng);

	/** The look's maps as entries of a character file: "maps/<key>.png" */
	METAWEBHUMAN_API TArray<TPair<FString, TSharedPtr<const TArray<uint8>>>> Entries(const FMwhTextureMaterialOverrides& Overrides);
	/** Whether a path inside a character file is a map's */
	METAWEBHUMAN_API bool IsEntry(const FString& Name);
	/** After a character file was read: drops what the look names and nobody has, or what is no map (a file is anyone's). The number of maps dropped;
	 *  OutLost: their files' names */
	METAWEBHUMAN_API int32 Tidy(FMwhTextureMaterialOverrides& Overrides, TArray<FString>* OutLost = nullptr);

	/** A map ready for the graphics card */
	struct FPixels
	{
		EPixelFormat Format = PF_B8G8R8A8;
		int32 Side = 0;
		TArray<TArray64<uint8>> Mips;
		/** Why there are none */
		FString Error;
	};
	enum class EState : uint8 { Working, Ready, Failed };
	/** Starts to unpack the file of a key for a map, or says how far that is. Ready: the pixels are kept until Take. The game thread's */
	METAWEBHUMAN_API EState Request(const FString& Key, int32 Map, FString* OutError = nullptr);
	/** The texture of a map that is ready (its pixels are let go). The game thread's */
	METAWEBHUMAN_API UTexture2D* Take(const FString& Key, int32 Map);
	/** Lets go of the pixels nobody took. The game thread's */
	METAWEBHUMAN_API void DropPixels();
}
