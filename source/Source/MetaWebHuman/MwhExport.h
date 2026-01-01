#pragma once

#include "CoreMinimal.h"

class IDNAReader;
struct FMwhSkinTone;

/**
 * Export (Docs/IMPORT_EXPORT.md): what the Creator's Export tab writes, as bytes the page offers to the visitor as downloads. The pieces
 * here are pure (bytes in, bytes out); the controller gathers what they need (the DNAs from the models' task, the skin textures from
 * the GPU) and offers the files.
 */
namespace MwhExport
{
	/** Which meshes a GLB holds: the head (head, eyes, eyelashes, teeth, saliva, cartilage), the body, and with bMerged what it holds as one mesh */
	struct FGlbParts
	{
		bool bHead = true;
		bool bBody = true;
		/** The head and the body as one node, named as the file (the Creator's Full Body Skeletal Mesh) */
		bool bMerged = false;
		/** A fixed body's DNA is one "combined" mesh (the body and a head of its own): for each body vertex its index in that mesh
		 *  (FMwhBodyModel::BodyToCombinedLod0). Given, only the body's faces of a combined mesh are written: the head is the head DNA's */
		TArray<int32> BodyToCombined;
	};

	/**
	 * A binary glTF (.glb) of the character's LOD 0 geometry from its DNAs (the face's, the body's): one mesh per DNA mesh with its
	 * positions (meters, Y up, facing +Z: the DNA's source system is glTF's), normals and texture coordinates (the DNA's own, v flipped to
	 * glTF's top-left origin), all on one skeleton: the DNAs' joints by name, each once, with the skin weights (up to 12 joints a vertex, the
	 * strongest first), so that a head and a body in one file are posed together. How the face's joints move (the rig) is in the DNA export.
	 * Head or Body may be null when not wanted.
	 */
	METAWEBHUMAN_API bool BuildGlb(const IDNAReader* Head, const IDNAReader* Body, const FGlbParts& Parts, const FString& Name, TArray<uint8>& OutBytes,
		FString& OutError);

	/** The skin's maps as 8-bit images (Size x Size, BGRA, the albedo with the tone applied as the skin shows it; the normal with its blue
	 *  rebuilt; the cavity as grey), from the maps' pixels read back from the GPU (Pixels: BGRA, as read) */
	METAWEBHUMAN_API void BuildAlbedo(const FMwhSkinTone& Tone, const TArray<FColor>& HighFrequency, int32 Size, TArray<FColor>& Out);
	METAWEBHUMAN_API void RebuildNormal(TArray<FColor>& InOutPixels);

	/** How much fine detail a square map read back holds, 0 to about 1: the mean difference of the green channel between pixels 1 apart over
	 *  that between pixels 8 apart, on a grid over the middle of the map. A skin's high-frequency map is detail all over (about 0.45, measured on two characters); the
	 *  same map with only its small mips in is smooth, an upsampled picture (about 0.13). Negative when the map is too small to say. */
	METAWEBHUMAN_API float DetailRatio(const TArray<FColor>& Pixels, int32 Size);

	/** A PNG file of BGRA pixels, their alpha with them */
	bool EncodePng(const TArray<FColor>& Pixels, int32 Width, int32 Height, TArray<uint8>& OutBytes);
	/** An opaque PNG file of BGRA pixels (their alpha is set to 255 in place first: no copy of a large map) */
	METAWEBHUMAN_API bool EncodeOpaquePng(TArray<FColor>& InOutPixels, int32 Width, int32 Height, TArray<uint8>& OutBytes);

	/** A name usable in a file name: letters, digits, dash and underscore (the rest becomes an underscore); "MetaHuman" when nothing is left */
	METAWEBHUMAN_API FString SafeFileName(const FString& Name);
}
