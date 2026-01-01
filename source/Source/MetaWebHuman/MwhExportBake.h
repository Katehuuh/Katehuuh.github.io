#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"

#include <atomic>

class UMaterialInstanceDynamic;
class UTexture2D;

/** The maps that only the materials know (Docs/IMPORT_EXPORT.md, 3.5): the base colours of the head with accents, freckles and makeup, of the body, the teeth and
 *  the eyes, and the skin's sheen (SRMF: specular, roughness, metallic, and in the alpha the fuzz) of head and body. The Creator lets the editor's Texture Graph draw its materials onto a square; here the same formulas run on the CPU, on the textures the
 *  character wears now. Each formula was read out of the material's graph (Tools/uasset_graph.py) and compared with it number by number. */
namespace MwhExport
{
	enum class EBake : uint8 { Head, Body, Teeth, Eyes, HeadSrmf, BodySrmf };

	/** What a formula works on: values and pixels, no objects, so that a task may hold it */
	struct FBakeValues
	{
		EBake Kind = EBake::Body;
		/** (The head's two maps: the box Bake Make Up) */
		bool bMakeup = false;
		/** The map's side in pixels */
		int32 Size = 0;
		TMap<FName, float> Scalars;
		TMap<FName, FVector3f> Colors;
		struct FLayer
		{
			/** BGRA as the texture stores it; bSrgb: its colours are sRGB coded */
			TArray<FColor> Pixels;
			int32 Width = 0;
			int32 Height = 0;
			bool bSrgb = false;
		};
		/** In the order the formula knows them (the head's first is its synthesized skin) */
		TArray<FLayer> Layers;
		/** (SRMF) Specular, roughness and fuzz of the skin's regions. Their masks, the first layers, are added up here one by one as they are read, and freed */
		TArray<FVector3f> Regions;
		/** A task is at work on the layer read last */
		std::atomic<bool> bBusy{ false };
	};

	struct FBake
	{
		TSharedRef<FBakeValues> Values = MakeShared<FBakeValues>();
		/** The layers' textures, one for each layer; empty for one whose pixels are given (the head's skin, when it is the character's) */
		TArray<TStrongObjectPtr<UTexture2D>> Textures;
		int32 NextLayer = 0;
	};

	/** A material's values and textures as they are now; null, with the name of what was not there, when a texture is missing. Game thread */
	TSharedPtr<FBake> CaptureBake(EBake Kind, const UMaterialInstanceDynamic* Material, bool bMakeup, FString& OutMissing);

	/** The head's first layer: its skin as the export makes it (Size x Size, sRGB), taken over from the caller; it also sets the map's size */
	void SetHeadSkin(FBake& Bake, TArray<FColor>&& Pixels, int32 Size);
	/** The visitor's own Base Color of the face in its place (before SetHeadSkin) */
	void SetOwnHeadSkin(FBake& Bake, UTexture2D* Texture);

	/** Reads one more texture back; true once all are in. Game thread, call it again on a later tick while it is false. bOutFailed: one could not be read */
	bool ReadBakeLayer(FBake& Bake, bool& bOutFailed);

	/** The map's PNG file; the layers' pixels are freed. Any thread */
	bool MakeBake(FBakeValues& Values, TArray<uint8>& OutPng);
}
