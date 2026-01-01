#pragma once

#include "CoreMinimal.h"
#include "MwhExportBake.h"
#include "MwhSkinSynthesis.h"
#include "UObject/StrongObjectPtr.h"

class UTexture2D;

/** The pictures an export writes beside the skin's own three (base colour, normal, cavity: MwhExport.h): the wrinkle maps, the body's, the eyes', the
 *  teeth's and the eyelashes', the thumbnail, and the masks of the Creator's DCC export (Docs/IMPORT_EXPORT.md, 3.5) */
namespace MwhExport
{
	/** What a map's pixels, as they are read back from the GPU, still need */
	enum class EMap : uint8
	{
		/** Nothing: they are written as they are stored */
		Stored,
		/** A normal of two channels: its blue rebuilt */
		Normal,
		/** An animated base colour's high frequency: the low frequency and the tone added, in the Creator's encoding (0.5 + 2 x the difference) */
		Animated,
		/** The eyelashes' coverage: the Creator's dark tint with the coverage as its alpha */
		Eyelashes
	};

	struct FMap
	{
		/** The file's name without its extension: "Head_Normal_Animated_WM1" */
		FString Name;
		EMap Kind = EMap::Stored;
		TStrongObjectPtr<UTexture2D> Texture;
		/** (Animated only) */
		FMwhAnimatedTone Tone;
		/** A base colour made from several textures (then Kind and Texture mean nothing) */
		TSharedPtr<FBake> Bake;
		/** A map of the visitor's own (MwhSkinMaps' key): its file goes out as it came in (then Kind and Texture mean nothing) */
		FString OwnKey;
	};

	/** A map's PNG file from its pixels (BGRA, as read back; changed in place). Any thread */
	bool EncodeMap(EMap Kind, const FMwhAnimatedTone& Tone, TArray<FColor>& Pixels, int32 Width, int32 Height, TArray<uint8>& OutPng);

	/** The square around Centre (pixels; HalfSize to each side) cut out of a picture, moved to lie inside it, at most MaxSize a side */
	bool CutSquare(const TArray<FColor>& Pixels, int32 Width, int32 Height, const FVector2D& Centre, double HalfSize, int32 MaxSize, TArray<FColor>& Out, int32& OutSize);

	/** The masks the Creator puts into every DCC export (where each wrinkle map works on the face), from Content/MwhRig/Dcc/Masks; those that are not in
	 *  this build are left out. Reads files: not on the game thread */
	void ReadDccMasks(TArray<TPair<FString, TArray<uint8>>>& OutFiles);
}
