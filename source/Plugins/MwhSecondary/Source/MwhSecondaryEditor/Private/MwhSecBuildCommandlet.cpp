#include "MwhSecBuildCommandlet.h"

#include "AssetCompilingManager.h"
#include "Engine/SkeletalMesh.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "MwhSecFleshAsset.h"
#include "MwhSecFleshAssetBuilder.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhSecBuild, Log, All);

int32 UMwhSecBuildCommandlet::Main(const FString& Params)
{
	FString MeshPath, OutPath, Description = FMwhSecFleshAssetBuilder::DefaultDescriptionFile();
	FParse::Value(*Params, TEXT("Mesh="), MeshPath);
	FParse::Value(*Params, TEXT("Out="), OutPath);
	FParse::Value(*Params, TEXT("Description="), Description);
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
