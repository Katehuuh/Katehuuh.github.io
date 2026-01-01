// PUBLIC STUB. The formulas of the exported base colours and sheen maps (they follow Epic's material graphs, so their source is not published) are not in this source set.
// No map can be captured: the export goes on without Head_Basecolor's accents and makeup, Body_Basecolor, Eyes_Color, Teeth_Color and the SRMF maps, and its message names them.
#include "MwhExportBake.h"

#include "Engine/Texture2D.h"

TSharedPtr<MwhExport::FBake> MwhExport::CaptureBake(EBake Kind, const UMaterialInstanceDynamic* Material, bool bMakeup, FString& OutMissing)
{
	OutMissing = TEXT("the material's formula (not part of the public source set)");
	return nullptr;
}

void MwhExport::SetHeadSkin(FBake& Bake, TArray<FColor>&& Pixels, int32 Size) {}

void MwhExport::SetOwnHeadSkin(FBake& Bake, UTexture2D* Texture) {}

bool MwhExport::ReadBakeLayer(FBake& Bake, bool& bOutFailed)
{
	bOutFailed = true;
	return true;
}

bool MwhExport::MakeBake(FBakeValues& Values, TArray<uint8>& OutPng)
{
	return false;
}
