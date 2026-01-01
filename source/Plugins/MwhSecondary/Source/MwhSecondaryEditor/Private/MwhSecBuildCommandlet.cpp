#include "MwhSecBuildCommandlet.h"

#include "AssetCompilingManager.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/Parse.h"
#include "MwhSecFleshAsset.h"
#include "MwhSecFleshAssetBuilder.h"
#include "UObject/Package.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhSecBuild, Log, All);

int32 UMwhSecBuildCommandlet::Main(const FString& Params)
{
	FString MeshPath, OutPath, Description = FMwhSecFleshAssetBuilder::DefaultDescriptionFile();
	FParse::Value(*Params, TEXT("Mesh="), MeshPath);
	FParse::Value(*Params, TEXT("Out="), OutPath);
	FParse::Value(*Params, TEXT("Description="), Description);
	// -Variants=<folder> (a test of the description's numbers; nothing is saved to the project): every *.json of the folder is built as a description, and the
	// asset's arrays go to <name>.bin beside it (UMwhSecFleshAsset::AppendArrays), the build's report to <name>.txt
	FString VariantsDir;
	if (FParse::Value(*Params, TEXT("Variants="), VariantsDir) && !MeshPath.IsEmpty())
	{
		USkeletalMesh* VariantMesh = LoadObject<USkeletalMesh>(nullptr, *(MeshPath + TEXT(".") + FPackageName::GetShortName(MeshPath)));
		if (!VariantMesh)
		{
			UE_LOGF(LogMwhSecBuild, Error, "MWHSEC build: cannot load %ls", *MeshPath);
			return 1;
		}
		FAssetCompilingManager::Get().FinishCompilationForObjects({ VariantMesh });
		TArray<FString> Files;
		IFileManager::Get().FindFiles(Files, *(VariantsDir / TEXT("*.json")), true, false);
		int32 Failed = 0;
		for (const FString& File : Files)
		{
			UMwhSecFleshAsset* Variant = NewObject<UMwhSecFleshAsset>(GetTransientPackage());
			TArray<FString> VariantReport;
			FString VariantError;
			const double Start = FPlatformTime::Seconds();
			const bool bBuilt = FMwhSecFleshAssetBuilder::Build(VariantMesh, VariantsDir / File, Variant, VariantReport, VariantError);
			const FString Base = VariantsDir / FPaths::GetBaseFilename(File);
			TArray<uint8> Arrays;
			if (bBuilt)
			{
				Variant->AppendArrays(Arrays);
			}
			if (!bBuilt || !FFileHelper::SaveArrayToFile(Arrays, *(Base + TEXT(".bin"))))
			{
				VariantReport.Add(TEXT("FAILED: ") + VariantError);
				++Failed;
			}
			FFileHelper::SaveStringArrayToFile(VariantReport, *(Base + TEXT(".txt")));
			UE_LOGF(LogMwhSecBuild, Display, "MWHSEC build variant %ls: %ls, %.1f s, %d bytes", *File, bBuilt ? TEXT("built") : *VariantError, FPlatformTime::Seconds() - Start, Arrays.Num());
		}
		UE_LOGF(LogMwhSecBuild, Display, "MWHSEC build variants: %d of %d built", Files.Num() - Failed, Files.Num());
		return Failed == 0 && !Files.IsEmpty() ? 0 : 1;
	}
	if (MeshPath.IsEmpty() || OutPath.IsEmpty())
	{
		UE_LOGF(LogMwhSecBuild, Error, "MWHSEC build: -Mesh=<skeletal mesh package> and -Out=<asset package> are needed");
		return 1;
	}
	USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr, *(MeshPath + TEXT(".") + FPackageName::GetShortName(MeshPath)));
	if (!Mesh)
	{
		UE_LOGF(LogMwhSecBuild, Error, "MWHSEC build: cannot load %ls", *MeshPath);
		return 1;
	}
	FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
	TArray<FString> Report;
	FString Error;
	const UMwhSecFleshAsset* Asset = FMwhSecFleshAssetBuilder::BuildAndSave(Mesh, Description, OutPath, Report, Error);
	for (const FString& Line : Report)
	{
		UE_LOGF(LogMwhSecBuild, Display, "MWHSEC build %ls", *Line);
	}
	if (!Asset)
	{
		UE_LOGF(LogMwhSecBuild, Error, "MWHSEC build failed: %ls", *Error);
		return 1;
	}
	UE_LOGF(LogMwhSecBuild, Display, "MWHSEC build saved %ls", *OutPath);
	return 0;
}
