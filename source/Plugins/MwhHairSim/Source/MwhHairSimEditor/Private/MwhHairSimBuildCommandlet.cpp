#include "MwhHairSimBuildCommandlet.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "GroomAsset.h"
#include "GroomBindingAsset.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Modules/ModuleManager.h"
#include "MwhHairSimAsset.h"
#include "MwhHairSimAssetBuilder.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhHairSimBuildCommandlet, Log, All);

int32 UMwhHairSimBuildCommandlet::Main(const FString& Params)
{
	FString BindingList, BindingsPath, OutPath, Suffix = TEXT("_Sim");
	FParse::Value(*Params, TEXT("Bindings="), BindingList);
	FParse::Value(*Params, TEXT("BindingsPath="), BindingsPath);
	FParse::Value(*Params, TEXT("Out="), OutPath);
	FParse::Value(*Params, TEXT("Suffix="), Suffix);
	const bool bAll = FParse::Param(*Params, TEXT("All"));
	// -Beside: each asset in its binding's own folder (a project that delivers a groom's folder as one unit gets it with the groom)
	const bool bBeside = FParse::Param(*Params, TEXT("Beside"));
	if ((OutPath.IsEmpty() && !bBeside) || (BindingList.IsEmpty() && BindingsPath.IsEmpty()))
	{
		UE_LOGF(LogMwhHairSimBuildCommandlet, Error, "MWHHAIR build: needs -Out=<folder> or -Beside, and -Bindings=<package+package...> or -BindingsPath=<folder>");
		return 1;
	}

	TArray<FString> Packages;
	BindingList.ParseIntoArray(Packages, TEXT("+"));
	if (!BindingsPath.IsEmpty())
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.ScanPathsSynchronous({ BindingsPath }, /*bForceRescan*/ true);
		TArray<FAssetData> Assets;
		Registry.GetAssetsByPath(FName(*BindingsPath), Assets, /*bRecursive*/ true);
		const FTopLevelAssetPath BindingClass = UGroomBindingAsset::StaticClass()->GetClassPathName();
		for (const FAssetData& Asset : Assets)
		{
			if (Asset.AssetClassPath == BindingClass)
			{
				Packages.AddUnique(Asset.PackageName.ToString());
			}
		}
	}

	int32 Built = 0, Skipped = 0, Failed = 0;
	for (const FString& Package : Packages)
	{
		const FString Name = FPackageName::GetShortName(Package);
		UGroomBindingAsset* Binding = LoadObject<UGroomBindingAsset>(nullptr, *(Package + TEXT(".") + Name));
		if (!Binding)
		{
			UE_LOGF(LogMwhHairSimBuildCommandlet, Error, "MWHHAIR build %ls: not a groom binding", *Package);
			++Failed;
			continue;
		}
		// (a groom whose groups never simulate needs no asset)
		if (!bAll && !FMwhHairSimAssetBuilder::GroomSimulates(Binding->GetGroom()))
		{
			UE_LOGF(LogMwhHairSimBuildCommandlet, Display, "MWHHAIR build %ls: skipped (its groom does not simulate)", *Package);
			++Skipped;
			continue;
		}
		FString Base = Name;
		Base.RemoveFromEnd(TEXT("_Binding"));
		const FString Target = (bBeside ? FPackageName::GetLongPackagePath(Package) : OutPath) / (Base + Suffix);
		FString Error;
		if (const UMwhHairSimAsset* Asset = FMwhHairSimAssetBuilder::BuildAndSave(Binding, Target, Error))
		{
			UE_LOGF(LogMwhHairSimBuildCommandlet, Display, "MWHHAIR build %ls -> %ls: ok (usable=%d)", *Package, *Target, Asset->IsUsable() ? 1 : 0);
			++Built;
		}
		else
		{
			UE_LOGF(LogMwhHairSimBuildCommandlet, Error, "MWHHAIR build %ls: %ls", *Package, *Error);
			++Failed;
		}
	}
	UE_LOGF(LogMwhHairSimBuildCommandlet, Display, "MWHHAIR build done: built=%d skipped=%d failed=%d", Built, Skipped, Failed);
	return Failed == 0 ? 0 : 1;
}
