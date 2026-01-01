#include "MwhTextureStreaming.h"

#include "Components/MeshComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "GroomAsset.h"
#include "GroomComponent.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Materials/MaterialInterface.h"
#include "Misc/App.h"
#include "TextureResource.h"
#include "UObject/UObjectIterator.h"

namespace
{
	TAutoConsoleVariable<int32> CVarMarkDrawnTextures(TEXT("mwh.Streaming.MarkDrawnTextures"), PLATFORM_WASM ? 1 : 0,
		TEXT("Mark the textures of the materials drawn in the last second as drawn for the texture streamer (twice a second), for an "
			"RHI that does not set a texture's last render time (the WebGPU RHI): without it the streamer's unknown-reference rule "
			"and r.Streaming.FullyLoadUsedTextures see every texture as undrawn. 1 by default in the browser, 0 natively"));

	double GLastMark = 0.0;

	/** The card atlases of a groom component that draws its cards */
	void DrawnCardAtlases(const UGroomComponent* Groom, TArray<UTexture*>& Out)
	{
		if (Groom && Groom->GroomAsset && Groom->bUseCards)
		{
			MwhStreaming::CardAtlases(Groom->GroomAsset, Out);
		}
	}
}

namespace MwhStreaming
{
	void CardAtlases(const UGroomAsset* Groom, TArray<UTexture*>& Out)
	{
		if (!Groom)
		{
			return;
		}
		for (const FHairGroupsCardsSourceDescription& Cards : Groom->GetHairGroupsCards())
		{
			for (UTexture2D* Texture : Cards.Textures.Textures)
			{
				if (Texture)
				{
					Out.AddUnique(Texture);
				}
			}
		}
	}

	int32 MarkDrawnTextures(UWorld* World, bool bForce)
	{
		if (!World || (!bForce && CVarMarkDrawnTextures.GetValueOnGameThread() == 0))
		{
			return 0;
		}
		const double Now = FPlatformTime::Seconds();
		if (!bForce && Now - GLastMark < 0.5)
		{
			return 0;
		}
		GLastMark = Now;
		// (kept from one mark to the next, game thread only: no allocation twice a second)
		static TSet<UTexture*> Textures;
		static TArray<UMaterialInterface*> Materials;
		static TArray<UTexture*> Used;
		Textures.Reset();
		for (TObjectIterator<UPrimitiveComponent> It; It; ++It)
		{
			UPrimitiveComponent* C = *It;
			if (!C || C->GetWorld() != World || !C->IsRegistered() || !C->IsVisible() || !C->WasRecentlyRendered(1.0f))
			{
				continue;
			}
			Materials.Reset();
			C->GetUsedMaterials(Materials);
			for (const UMaterialInterface* Material : Materials)
			{
				if (Material)
				{
					Used.Reset();
					Material->GetUsedTextures(Used);
					Textures.Append(Used);
				}
			}
			if (const UGroomComponent* Groom = Cast<UGroomComponent>(C))
			{
				Used.Reset();
				DrawnCardAtlases(Groom, Used);
				Textures.Append(Used);
			}
		}
		// (the time the streamer compares against: FApp's, as UTexture::GetLastRenderTimeForStreaming is read in
		// FStreamingRenderAsset::UpdateDynamicData; the RHIs write the same double from the render thread)
		const double AppNow = FApp::GetCurrentTime();
		int32 Marked = 0;
		for (UTexture* Texture : Textures)
		{
			if (Texture && Texture->GetResource())
			{
				Texture->GetResource()->LastRenderTime = AppNow;
				++Marked;
			}
		}
		// (no texture is held until the next mark: the containers keep only their room)
		Textures.Reset();
		Materials.Reset();
		Used.Reset();
		return Marked;
	}

	int32 PrestreamAll(UWorld* World, float Seconds)
	{
		int32 Count = 0;
		TArray<UTexture*> Atlases;
		for (TObjectIterator<UPrimitiveComponent> It; It; ++It)
		{
			UPrimitiveComponent* C = *It;
			if (!C || C->GetWorld() != World || !C->IsRegistered() || !C->IsVisible())
			{
				continue;
			}
			UMeshComponent* Mesh = Cast<UMeshComponent>(C);
			if (!Mesh)
			{
				continue;
			}
			Mesh->PrestreamTextures(Seconds, false);
			Atlases.Reset();
			DrawnCardAtlases(Cast<UGroomComponent>(C), Atlases);
			for (UTexture* Texture : Atlases)
			{
				if (UTexture2D* T = Cast<UTexture2D>(Texture))
				{
					T->SetForceMipLevelsToBeResident(Seconds);
				}
			}
			++Count;
		}
		return Count;
	}
}
