// PUBLIC STUB. The builder of the hair solver's asset (it evaluates the groom binding as the engine's shaders do, so its source is not published) is not in this source set:
// nothing is built, and every call says so.
#include "MwhHairSimAssetBuilder.h"

bool FMwhHairSimAssetBuilder::Build(UGroomBindingAsset* Binding, UMwhHairSimAsset* Out, FString& OutError)
{
	OutError = TEXT("the hair solver's asset builder is not part of the public source set");
	return false;
}

UMwhHairSimAsset* FMwhHairSimAssetBuilder::BuildAndSave(UGroomBindingAsset* Binding, const FString& PackagePath, FString& OutError)
{
	OutError = TEXT("the hair solver's asset builder is not part of the public source set");
	return nullptr;
}

bool FMwhHairSimAssetBuilder::GroomSimulates(const UGroomAsset* Groom)
{
	return false;
}

FString FMwhHairSimAssetBuilder::Describe(const UMwhHairSimAsset* Asset)
{
	return FString();
}