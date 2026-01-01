#include "MwhBakeFaceCommandlet.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "DNAReader.h"
#include "DNAToSkelMeshMap.h"
#include "DNAUtils.h"
#include "Dom/JsonObject.h"
#include "EditorAssetLibrary.h"
#include "Engine/AssetUserData.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkinnedAssetCommon.h"
#include "Animation/Skeleton.h"
#include "HAL/PlatformTime.h"
#include "Materials/MaterialInterface.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "MwhEditorUtils.h"
#include "MwhFaceVertexMap.h"
#include "PhysicsEngine/PhysicsAsset.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "SkelMeshDNAUtils.h"
#include "UObject/Package.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhBakeFace, Log, All);

namespace
{
	using MwhEditor::ParamOr;
	using MwhEditor::SaveAsset;
	using MwhEditor::Str;
}

UMwhBakeFaceCommandlet::UMwhBakeFaceCommandlet()
{
	IsClient = false;
	IsEditor = true;
	IsServer = false;
	LogToConsole = true;
}

int32 UMwhBakeFaceCommandlet::Main(const FString& Params)
{
	const double Start = FPlatformTime::Seconds();
	const FString SourcePath = ParamOr(Params, TEXT("Source"), TEXT("/MetaHumanCharacter/Face/SKM_Face"));
	const FString DestPath = ParamOr(Params, TEXT("Dest"), TEXT("/Game/MetaWebHuman/Face/SKM_MwhFace"));
	const FString SkeletonPath = ParamOr(Params, TEXT("Skeleton"), TEXT("/Game/MetaWebHuman/Face/SK_MwhFace_Skeleton"));
	const FString MapPath = ParamOr(Params, TEXT("Map"), TEXT("/Game/MetaWebHuman/Face/DA_MwhFaceMap"));
	const FString DnaFile = ParamOr(Params, TEXT("Dna"),
		FPaths::ConvertRelativePathToFull(FPaths::EngineDir() / TEXT("Plugins/MetaHuman/MetaHumanCoreTechLib/Content/ArchetypeDNA/SKM_Face.dna")));
	const FString MaterialsFile = ParamOr(Params, TEXT("Materials"), FPaths::ProjectDir() / TEXT("Tools/editor/face_materials.json"));
	const FString ReportFile = ParamOr(Params, TEXT("Report"), FPaths::ProjectSavedDir() / TEXT("P2/bake_face.json"));

	TSharedRef<FJsonObject> Report = MakeShared<FJsonObject>();
	Report->SetStringField(TEXT("source"), SourcePath);
	Report->SetStringField(TEXT("dest"), DestPath);
	Report->SetStringField(TEXT("dna"), DnaFile);
	auto Finish = [&Report, &ReportFile, Start](int32 Code, const FString& Error)
	{
		Report->SetNumberField(TEXT("exit"), Code);
		Report->SetStringField(TEXT("error"), Error);
		Report->SetNumberField(TEXT("seconds"), FPlatformTime::Seconds() - Start);
		MwhEditor::WriteJson(Report, ReportFile);
		if (Code == 0)
		{
			UE_LOGF(LogMwhBakeFace, Display, "MWH bake ok (%.1f s) -> %ls", FPlatformTime::Seconds() - Start, *ReportFile);
		}
		else
		{
			UE_LOGF(LogMwhBakeFace, Error, "MWH bake FAILED: %ls (report %ls)", *Error, *ReportFile);
		}
		return Code;
	};

	// The slot -> material table
	TMap<FString, FString> SlotMaterials;
	{
		const TSharedPtr<FJsonObject> Json = MwhEditor::ReadJson(MaterialsFile);
		if (!Json)
		{
			return Finish(1, FString::Printf(TEXT("cannot read the material table %s"), *MaterialsFile));
		}
		for (const auto& Pair : Json->GetObjectField(TEXT("slots"))->Values)
		{
			SlotMaterials.Add(FString(Pair.Key), Pair.Value->AsString());
		}
	}

	// 1. The copies (fresh each run)
	USkeletalMesh* Source = LoadObject<USkeletalMesh>(nullptr, *SourcePath);
	if (!Source || !Source->GetSkeleton())
	{
		return Finish(1, FString::Printf(TEXT("cannot load %s (or it has no skeleton)"), *SourcePath));
	}
	for (const FString& Path : { DestPath, SkeletonPath, MapPath })
	{
		if (UEditorAssetLibrary::DoesAssetExist(Path) && !UEditorAssetLibrary::DeleteAsset(Path))
		{
			return Finish(1, FString::Printf(TEXT("cannot replace %s"), *Path));
		}
	}
	USkeleton* Skeleton = Cast<USkeleton>(UEditorAssetLibrary::DuplicateAsset(Source->GetSkeleton()->GetPathName(), SkeletonPath));
	USkeletalMesh* Mesh = Cast<USkeletalMesh>(UEditorAssetLibrary::DuplicateAsset(SourcePath, DestPath));
	if (!Skeleton || !Mesh)
	{
		return Finish(1, TEXT("duplicating the mesh or its skeleton failed"));
	}

	Mesh->PreEditChange(nullptr);
	Mesh->SetSkeleton(Skeleton);
	// the Creator's face physics asset (PHYS_Face, which the Creator sets on its face mesh) copied beside the mesh: the grooms'
	// simulation collides with its bodies (Epic's solver natively, MwhHairSim in the browser); the plugin's own stays uncooked
	UPhysicsAsset* Physics = nullptr;
	if (UPhysicsAsset* SourcePhysics = Source->GetPhysicsAsset())
	{
		const FString PhysicsPath = FPackageName::GetLongPackagePath(DestPath) / TEXT("PHYS_MwhFace");
		Physics = UEditorAssetLibrary::DoesAssetExist(PhysicsPath) ? LoadObject<UPhysicsAsset>(nullptr, *(PhysicsPath + TEXT(".PHYS_MwhFace")))
			: Cast<UPhysicsAsset>(UEditorAssetLibrary::DuplicateAsset(SourcePhysics->GetPathName(), PhysicsPath));
	}
	Mesh->SetPhysicsAsset(Physics);
	Report->SetStringField(TEXT("physics_asset"), Physics ? Physics->GetPathName() : FString(TEXT("none")));
	Mesh->SetShadowPhysicsAsset(nullptr);
	Mesh->SetLODSettings(nullptr);
	Mesh->SetPostProcessAnimBlueprint(nullptr);
	Mesh->SetSupportLODStreaming(FPerPlatformBool(false));
	Mesh->SetDefaultAnimatingRig(nullptr);
	for (const TSoftObjectPtr<USkeleton>& Compatible : TArray<TSoftObjectPtr<USkeleton>>(Skeleton->GetCompatibleSkeletons()))
	{
		Skeleton->RemoveCompatibleSkeleton(Compatible);
	}
	// asset user data that points at plugin content (the DNA asset) or only matters in the plugin's editor
	TArray<UClass*> DropClasses;
	TArray<TSharedPtr<FJsonValue>> UserData;
	if (const TArray<UAssetUserData*>* Data = Mesh->GetAssetUserDataArray())
	{
		for (const UAssetUserData* Item : *Data)
		{
			if (!Item)
			{
				continue;
			}
			const FString Name = Item->GetClass()->GetName();
			const bool bDrop = Name == TEXT("DNAAssetUserData") || Name == TEXT("AssetGuideline");
			UserData.Add(Str(Name + (bDrop ? TEXT(" (removed)") : TEXT(""))));
			if (bDrop)
			{
				DropClasses.AddUnique(Item->GetClass());
			}
		}
	}
	for (UClass* Class : DropClasses)
	{
		Mesh->RemoveUserDataOfClass(Class);
	}
	Report->SetArrayField(TEXT("user_data"), UserData);

	TArray<TSharedPtr<FJsonValue>> Slots;
	for (FSkeletalMaterial& Slot : Mesh->GetMaterials())
	{
		const FString SlotName = Slot.MaterialSlotName.ToString();
		if (const FString* MaterialPath = SlotMaterials.Find(SlotName))
		{
			UMaterialInterface* Material = LoadObject<UMaterialInterface>(nullptr, **MaterialPath);
			if (!Material)
			{
				return Finish(1, FString::Printf(TEXT("slot %s: cannot load %s"), *SlotName, **MaterialPath));
			}
			Slot.MaterialInterface = Material;
		}
		const FString Now = Slot.MaterialInterface ? Slot.MaterialInterface->GetPathName() : FString(TEXT("none"));
		Slots.Add(Str(SlotName + TEXT(" -> ") + Now));
	}
	Report->SetArrayField(TEXT("slots"), Slots);

	for (int32 Lod = 0; Lod < Mesh->GetLODNum(); ++Lod)
	{
		// keep a CPU copy of the vertex buffers in cooked builds (the runtime writes them, then uploads)
		Mesh->GetLODInfo(Lod)->bAllowCPUAccess = true;
	}
	Mesh->PostEditChange();
	Skeleton->SetPreviewMesh(Mesh, false);
	if (!SaveAsset(Skeleton) || !SaveAsset(Mesh))
	{
		return Finish(1, TEXT("saving the copies failed"));
	}

	// 2. The vertex map, from the copy's own imported model and the DNA the runtime evaluates
	TSharedPtr<IDNAReader> Dna = ReadDNAFromFile(DnaFile, EDNADataLayer::All);
	if (!Dna.IsValid())
	{
		return Finish(1, FString::Printf(TEXT("cannot read the DNA %s"), *DnaFile));
	}
	TUniquePtr<FDNAToSkelMeshMap> DnaMap(USkelMeshDNAUtils::CreateMapForUpdatingNeutralMesh(Dna.Get(), Mesh));
	FSkeletalMeshModel* Model = Mesh->GetImportedModel();
	if (!DnaMap || !Model)
	{
		return Finish(1, TEXT("the DNA to mesh map could not be made"));
	}

	UPackage* MapPackage = CreatePackage(*MapPath);
	UMwhFaceVertexMap* VertexMap = NewObject<UMwhFaceVertexMap>(MapPackage, *FPackageName::GetShortName(MapPath), RF_Public | RF_Standalone);
	VertexMap->SourceMesh = Mesh->GetPathName();
	VertexMap->SourceDna = FPaths::GetCleanFilename(DnaFile);
	for (int32 Index = 0; Index < Dna->GetMeshCount(); ++Index)
	{
		VertexMap->DnaMeshNames.Add(Dna->GetMeshName(uint16(Index)));
	}

	TArray<TSharedPtr<FJsonValue>> LodReports;
	for (int32 Lod = 0; Lod < Model->LODModels.Num(); ++Lod)
	{
		const FSkeletalMeshLODModel& LodModel = Model->LODModels[Lod];
		FMwhFaceLodVertexMap& Out = VertexMap->Lods.AddDefaulted_GetRef();
		const int32 Num = int32(LodModel.NumVertices);
		int32 FromOverlap = 0;
		const bool bHasMap = MwhEditor::BakeLodVertexMap(*DnaMap, LodModel, Lod, Out, FromOverlap);
		TArray<TSharedPtr<FJsonValue>> SectionReports;
		for (int32 SectionIndex = 0; SectionIndex < LodModel.Sections.Num(); ++SectionIndex)
		{
			const FSkelMeshSection& Section = LodModel.Sections[SectionIndex];
			const int32 Base = Section.GetVertexBufferIndex();
			int32 SectionUnmapped = 0;
			for (int32 Vertex = Base; Vertex < Base + Section.GetNumVertices(); ++Vertex)
			{
				SectionUnmapped += Out.DnaMesh[Vertex] < 0 ? 1 : 0;
			}
			const int32 FirstMesh = Section.GetNumVertices() > 0 ? Out.DnaMesh[Base] : -1;
			SectionReports.Add(Str(FString::Printf(TEXT("section %d base=%d vertices=%d material=%d dna_mesh=%s unmapped=%d"),
				SectionIndex, Base, Section.GetNumVertices(), Section.MaterialIndex,
				FirstMesh >= 0 ? *VertexMap->DnaMeshNames[FirstMesh] : TEXT("-"), SectionUnmapped)));
		}
		int32 Unmapped = 0;
		for (int16 M : Out.DnaMesh)
		{
			Unmapped += M < 0 ? 1 : 0;
		}
		TSharedRef<FJsonObject> LodReport = MakeShared<FJsonObject>();
		LodReport->SetNumberField(TEXT("lod"), Lod);
		LodReport->SetNumberField(TEXT("render_vertices"), Num);
		LodReport->SetBoolField(TEXT("dna_map"), bHasMap);
		LodReport->SetNumberField(TEXT("unmapped"), Unmapped);
		LodReport->SetNumberField(TEXT("filled_from_overlaps"), FromOverlap);
		LodReport->SetArrayField(TEXT("sections"), SectionReports);
		LodReports.Add(MakeShared<FJsonValueObject>(LodReport));
		UE_LOGF(LogMwhBakeFace, Display, "MWH bake lod%d render_vertices=%d unmapped=%d from_overlaps=%d", Lod, Num, Unmapped, FromOverlap);
	}
	Report->SetArrayField(TEXT("lods"), LodReports);
	FAssetRegistryModule::AssetCreated(VertexMap);
	if (!SaveAsset(VertexMap))
	{
		return Finish(1, TEXT("saving the vertex map failed"));
	}

	// 3. Nothing the game cooks from here may live in plugin content
	IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
	TArray<FString> Saved;
	for (const FString& Path : { DestPath, SkeletonPath, MapPath })
	{
		Saved.Add(FPackageName::LongPackageNameToFilename(Path, FPackageName::GetAssetPackageExtension()));
	}
	Registry.ScanFilesSynchronous(Saved, /*bForceRescan*/ true);
	int32 Checked = 0;
	const TArray<FString> Outside = MwhEditor::UnsafeReferences({ FName(*DestPath), FName(*SkeletonPath), FName(*MapPath) }, TEXT("/Game/"), {}, Checked);
	Report->SetNumberField(TEXT("packages_checked"), Checked);
	Report->SetArrayField(TEXT("outside_references"), MwhEditor::StrArray(Outside));
	if (!Outside.IsEmpty())
	{
		return Finish(2, FString::Printf(TEXT("%d references outside /Game, /Engine and /Script (see outside_references)"), Outside.Num()));
	}
	return Finish(0, FString());
}
