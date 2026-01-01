#include "MwhTextureReadback.h"

#include "CanvasItem.h"
#include "CanvasTypes.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "RenderingThread.h"
#include "TextureResource.h"

bool MwhReadback::ReadTexture(UTexture2D* Texture, TArray<FColor>& OutPixels, int32& OutWidth, int32& OutHeight, bool bKeepSrgb)
{
	OutPixels.Reset();
	if (!Texture)
	{
		return false;
	}
	// (the top mip must be on the GPU; the skin's sets are not streamed, this makes sure)
	Texture->SetForceMipLevelsToBeResident(30.f);
	Texture->WaitForStreaming();
	if (!Texture->GetResource())
	{
		return false;
	}
	OutWidth = Texture->GetSizeX();
	OutHeight = Texture->GetSizeY();
	UTextureRenderTarget2D* Target = NewObject<UTextureRenderTarget2D>(GetTransientPackage());
	Target->bAutoGenerateMips = false;
	Target->ClearColor = FLinearColor::Black;
	// (an sRGB target codes what is drawn into it, and no gamma of the canvas comes on top)
	const bool bCoded = bKeepSrgb && Texture->SRGB;
	Target->TargetGamma = bCoded ? 1.f : 0.f;
	Target->InitCustomFormat(OutWidth, OutHeight, PF_B8G8R8A8, /*bInForceLinearGamma*/ !bCoded);
	Target->UpdateResourceImmediate(true);
	FTextureRenderTargetResource* Resource = Target->GameThread_GetRenderTargetResource();
	bool bOk = false;
	if (Resource)
	{
		FCanvas Canvas(Resource, nullptr, FGameTime::GetTimeSinceAppStart(), GMaxRHIFeatureLevel);
		Canvas.Clear(FLinearColor::Black);
		FCanvasTileItem Tile(FVector2D::ZeroVector, Texture->GetResource(), FVector2D(OutWidth, OutHeight), FLinearColor::White);
		Tile.BlendMode = SE_BLEND_Opaque;
		Canvas.DrawItem(Tile);
		Canvas.Flush_GameThread();
		FlushRenderingCommands();
		bOk = Resource->ReadPixels(OutPixels) && OutPixels.Num() == OutWidth * OutHeight;
	}
	Target->ReleaseResource();
	return bOk;
}
