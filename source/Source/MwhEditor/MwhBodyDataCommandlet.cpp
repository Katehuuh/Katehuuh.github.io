#include "MwhBodyDataCommandlet.h"

#include "AnimationUtils.h"
#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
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
#include "Engine/Texture2D.h"
#include "HAL/PlatformTime.h"
#include "MaterialEditingLibrary.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "MwhBodyTypes.h"
#include "MwhEditorUtils.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "SkelMeshDNAUtils.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhBodyData, Log, All);

namespace
{
	using MwhEditor::CreatorCopyOf;
	using MwhEditor::IsGameSafe;
	using MwhEditor::ObjectPath;
	using MwhEditor::ParamOr;
	using MwhEditor::Str;

	const TCHAR* BodyRoot = TEXT("/Game/MetaWebHuman/Body");
	const TCHAR* BodyTexturesRoot = TEXT("/Game/MetaWebHuman/BodyTextures");

	// The Creator's 9 body textures (its BodyTextureIndex) pick these surface maps
	const int32 SurfaceIds[9] = { 5, 18, 23, 12, 13, 15, 35, 11, 21 };

	// Plugin content the body may reference (IsGameSafe): the animation compression codec's settings live in the engine's ACL
	// plugin, enabled by default
	const TCHAR* const GamePlugins[] = { TEXT("/ACLPlugin/") };

	bool ReplaceAsset(const FString& Package)
	{
		return !UEditorAssetLibrary::DoesAssetExist(Package) || UEditorAssetLibrary::DeleteAsset(Package);
	}

	/** A fresh copy of a Creator asset at Dest (an existing asset there is replaced) */
	UObject* Duplicate(const FString& Source, const FString& Dest, TArray<FString>& Errors)
	{
		if (!UEditorAssetLibrary::DoesAssetExist(Source))
		{
			Errors.Add(TEXT("missing ") + Source);
			return nullptr;
		}
		if (!ReplaceAsset(Dest))
		{
			Errors.Add(TEXT("cannot replace ") + Dest);
			return nullptr;
		}
		UObject* Copy = UEditorAssetLibrary::DuplicateAsset(Source, Dest);
		if (!Copy)
		{
			Errors.Add(FString::Printf(TEXT("duplicating %s -> %s failed"), *Source, *Dest));
		}
		return Copy;
	}

	/** A texture the body material sets by name: whole on load (no mip streaming, no virtual texture) */
	bool PrepareTexture(UTexture2D* Texture)
	{
		if (!Texture)
		{
			return false;
		}
		Texture->Modify();
		Texture->NeverStream = true;
		Texture->VirtualTextureStreaming = false;
		Texture->PostEditChange();
		return MwhEditor::SaveAsset(Texture);
	}

	/** The /Game texture a Creator texture reference becomes (P3's copy, or a copy made now under the same mapping) */
	UTexture* GameTexture(UTexture* Source, TArray<FString>& Errors, TArray<TSharedPtr<FJsonValue>>& Copied)
	{
		if (!Source)
		{
			return nullptr;
		}
		const FString Package = Source->GetOutermost()->GetName();
		if (IsGameSafe(Package, GamePlugins))
		{
			return Source;
		}
		const FString Dest = CreatorCopyOf(Package);
		if (Dest.IsEmpty())
		{
			Errors.Add(TEXT("a texture outside the Creator's content: ") + Package);
			return nullptr;
		}
		if (!UEditorAssetLibrary::DoesAssetExist(Dest))
		{
			UObject* Copy = UEditorAssetLibrary::DuplicateAsset(Package, Dest);
			if (!Copy || !MwhEditor::SaveAsset(Copy))
			{
				Errors.Add(TEXT("cannot copy ") + Package);
				return nullptr;
			}
			Copied.Add(Str(Package + TEXT(" -> ") + Dest));
		}
		return LoadObject<UTexture>(nullptr, *ObjectPath(Dest));
	}

	// ---------------------------------------------------------------------------------------------------------------
	// The body material: the Creator's MI_Skin_Body_MHC overrides on the copied head skin material
	// ---------------------------------------------------------------------------------------------------------------

	UMaterialInstanceConstant* MakeBodyMaterial(TSharedRef<FJsonObject>& Report, TArray<FString>& Errors)
	{
		UMaterialInstanceConstant* Source = LoadObject<UMaterialInstanceConstant>(nullptr,
			TEXT("/MetaHumanCharacter/Materials/MI_Skin_Body_MHC.MI_Skin_Body_MHC"));
		UMaterialInstanceConstant* SourceParent = Source ? Cast<UMaterialInstanceConstant>(Source->Parent) : nullptr;
		const FString ParentCopy = SourceParent ? CreatorCopyOf(SourceParent->GetOutermost()->GetName()) : FString();
		UMaterialInstanceConstant* Parent = ParentCopy.IsEmpty() ? nullptr : LoadObject<UMaterialInstanceConstant>(nullptr, *ObjectPath(ParentCopy));
		if (!Source || !Parent)
		{
			Errors.Add(TEXT("the Creator's body material or the copied head skin material is missing (run MwhCreatorData -Mode=CopyCreator, SkinMaterial)"));
			return nullptr;
		}
		const FString Path = FString(BodyRoot) / TEXT("MI_MwhBody_Skin");
		UMaterialInstanceConstant* Mic = Cast<UMaterialInstanceConstant>(MwhEditor::CreateAsset(UMaterialInstanceConstant::StaticClass(), Path));
		UMaterialEditingLibrary::SetMaterialInstanceParent(Mic, Parent);

		TArray<TSharedPtr<FJsonValue>> Copied;
		int32 Scalars = 0, Vectors = 0, Textures = 0, Switches = 0;
		for (const FScalarParameterValue& P : Source->ScalarParameterValues)
		{
			Scalars += UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue(Mic, P.ParameterInfo.Name, P.ParameterValue, P.ParameterInfo.Association) ? 1 : 0;
		}
		for (const FVectorParameterValue& P : Source->VectorParameterValues)
		{
			Vectors += UMaterialEditingLibrary::SetMaterialInstanceVectorParameterValue(Mic, P.ParameterInfo.Name, P.ParameterValue, P.ParameterInfo.Association) ? 1 : 0;
		}
		for (const FTextureParameterValue& P : Source->TextureParameterValues)
		{
			UTexture* Texture = GameTexture(P.ParameterValue, Errors, Copied);
			Textures += UMaterialEditingLibrary::SetMaterialInstanceTextureParameterValue(Mic, P.ParameterInfo.Name, Texture, P.ParameterInfo.Association) ? 1 : 0;
		}
		// static switches that the body material sets differently from the head's (IsBody and its kin)
		TArray<FName> SwitchNames;
		UMaterialEditingLibrary::GetStaticSwitchParameterNames(Source, SwitchNames);
		TArray<TSharedPtr<FJsonValue>> SwitchReport;
		for (const FName& Name : SwitchNames)
		{
			const bool bValue = UMaterialEditingLibrary::GetMaterialInstanceStaticSwitchParameterValue(Source, Name);
			if (bValue != UMaterialEditingLibrary::GetMaterialInstanceStaticSwitchParameterValue(Parent, Name))
			{
				UMaterialEditingLibrary::SetMaterialInstanceStaticSwitchParameterValue(Mic, Name, bValue, EMaterialParameterAssociation::GlobalParameter, false);
				SwitchReport.Add(Str(FString::Printf(TEXT("%s=%d"), *Name.ToString(), bValue ? 1 : 0)));
				++Switches;
			}
		}
		// the body keeps the Creator's own albedo path (its tone albedo with bias and gain); the head synthesizes its albedo
		UMaterialEditingLibrary::SetMaterialInstanceStaticSwitchParameterValue(Mic, TEXT("MWH Synthesized Albedo"), false,
			EMaterialParameterAssociation::GlobalParameter, false);
		UMaterialEditingLibrary::UpdateMaterialInstance(Mic);
		Mic->PostEditChange();

		TSharedRef<FJsonObject> M = MakeShared<FJsonObject>();
		M->SetStringField(TEXT("path"), Path);
		M->SetStringField(TEXT("parent"), ParentCopy);
		M->SetNumberField(TEXT("scalars"), Scalars);
		M->SetNumberField(TEXT("vectors"), Vectors);
		M->SetNumberField(TEXT("textures"), Textures);
		M->SetArrayField(TEXT("switches"), SwitchReport);
		M->SetArrayField(TEXT("textures_copied"), Copied);
		M->SetBoolField(TEXT("saved"), MwhEditor::SaveAsset(Mic));
		Report->SetObjectField(TEXT("material"), M);
		return Mic;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Textures the body appliers pick by tone and body texture index
	// ---------------------------------------------------------------------------------------------------------------

	void CopyBodyTextures(TSharedRef<FJsonObject>& Report, TArray<FString>& Errors)
	{
		TArray<TPair<FString, FString>> Copies;
		for (int32 Tone = 1; Tone <= 2; ++Tone)
		{
			Copies.Add({ FString::Printf(TEXT("/MetaHumanCharacter/Optional/BodyTextures/T_Skin_V%d_Body_BC"), Tone),
				FString::Printf(TEXT("%s/Tone/T_Skin_V%d_Body_BC"), BodyTexturesRoot, Tone) });
		}
		for (int32 Id : SurfaceIds)
		{
			for (const TCHAR* Map : { TEXT("N"), TEXT("Ca") })
			{
				Copies.Add({ FString::Printf(TEXT("/MetaHumanCharacter/Optional/BodyTextures/SurfaceDetail/T_Chr%04d_Body_%s"), Id, Map),
					FString::Printf(TEXT("%s/S%04d/T_Chr%04d_Body_%s"), BodyTexturesRoot, Id, Id, Map) });
			}
		}
		// (the underwear textures are P3's copies, which the material instance references)
		TArray<TSharedPtr<FJsonValue>> Out;
		for (const TPair<FString, FString>& Copy : Copies)
		{
			UTexture2D* Texture = Cast<UTexture2D>(Duplicate(Copy.Key, Copy.Value, Errors));
			const bool bOk = PrepareTexture(Texture);
			Out.Add(Str(FString::Printf(TEXT("%s -> %s %s %dx%d"), *Copy.Key, *Copy.Value, bOk ? TEXT("ok") : TEXT("FAILED"),
				Texture ? int32(Texture->Source.GetSizeX()) : 0, Texture ? int32(Texture->Source.GetSizeY()) : 0)));
			if (!bOk)
			{
				Errors.Add(TEXT("texture ") + Copy.Value);
			}
		}
		Report->SetArrayField(TEXT("textures"), Out);
	}

	// ---------------------------------------------------------------------------------------------------------------
	// The maps: body DNA vertex -> render vertex per LOD, DNA joint -> bone
	// ---------------------------------------------------------------------------------------------------------------

	UMwhBodyMap* BakeMap(USkeletalMesh* Mesh, const FString& DnaFile, TSharedRef<FJsonObject>& Report, TArray<FString>& Errors)
	{
		TSharedPtr<IDNAReader> Dna = ReadDNAFromFile(DnaFile, EDNADataLayer::All);
		if (!Dna.IsValid())
		{
			Errors.Add(TEXT("cannot read the body DNA ") + DnaFile);
			return nullptr;
		}
		TUniquePtr<FDNAToSkelMeshMap> DnaMap(USkelMeshDNAUtils::CreateMapForUpdatingNeutralMesh(Dna.Get(), Mesh));
		FSkeletalMeshModel* Model = Mesh->GetImportedModel();
		if (!DnaMap || !Model)
		{
			Errors.Add(TEXT("the body DNA to mesh map could not be made"));
			return nullptr;
		}
		UMwhBodyMap* Map = Cast<UMwhBodyMap>(MwhEditor::CreateAsset(UMwhBodyMap::StaticClass(), FString(BodyRoot) / TEXT("DA_MwhBodyMap")));
		Map->SourceMesh = Mesh->GetPathName();
		Map->SourceDna = FPaths::GetCleanFilename(DnaFile);
		for (int32 Index = 0; Index < Dna->GetMeshCount(); ++Index)
		{
			Map->DnaMeshNames.Add(Dna->GetMeshName(uint16(Index)));
		}

		TArray<TSharedPtr<FJsonValue>> LodReports;
		for (int32 Lod = 0; Lod < Model->LODModels.Num(); ++Lod)
		{
			const FSkeletalMeshLODModel& LodModel = Model->LODModels[Lod];
			FMwhFaceLodVertexMap& Out = Map->Lods.AddDefaulted_GetRef();
			const int32 Num = int32(LodModel.NumVertices);
			int32 FromOverlap = 0;
			const bool bHasMap = MwhEditor::BakeLodVertexMap(*DnaMap, LodModel, Lod, Out, FromOverlap);
			int32 Unmapped = 0;
			TSet<int32> Meshes;
			for (int32 Vertex = 0; Vertex < Num; ++Vertex)
			{
				Unmapped += Out.DnaMesh[Vertex] < 0 ? 1 : 0;
				Meshes.Add(Out.DnaMesh[Vertex]);
			}
			TArray<FString> MeshNames;
			for (int32 M : Meshes)
			{
				MeshNames.Add(Map->DnaMeshNames.IsValidIndex(M) ? Map->DnaMeshNames[M] : TEXT("-"));
			}
			TSharedRef<FJsonObject> L = MakeShared<FJsonObject>();
			L->SetNumberField(TEXT("lod"), Lod);
			L->SetNumberField(TEXT("render_vertices"), Num);
			L->SetNumberField(TEXT("sections"), LodModel.Sections.Num());
			L->SetBoolField(TEXT("dna_map"), bHasMap);
			L->SetNumberField(TEXT("unmapped"), Unmapped);
			L->SetNumberField(TEXT("filled_from_overlaps"), FromOverlap);
			L->SetStringField(TEXT("dna_meshes"), FString::Join(MeshNames, TEXT(",")));
			LodReports.Add(MakeShared<FJsonValueObject>(L));
			if (Unmapped > 0)
			{
				Errors.Add(FString::Printf(TEXT("lod %d: %d render vertices without a DNA vertex"), Lod, Unmapped));
			}
		}
		Report->SetArrayField(TEXT("lods"), LodReports);

		const FReferenceSkeleton& RefSkeleton = Mesh->GetRefSkeleton();
		int32 Unbound = 0;
		TArray<TSharedPtr<FJsonValue>> UnboundNames;
		for (int32 Joint = 0; Joint < int32(Dna->GetJointCount()); ++Joint)
		{
			const FName Name(*Dna->GetJointName(uint16(Joint)));
			const int32 Bone = RefSkeleton.FindBoneIndex(Name);
			Map->JointNames.Add(Name);
			Map->JointParents.Add(int32(Dna->GetJointParentIndex(uint16(Joint))));
			Map->JointToBone.Add(Bone);
			if (Bone == INDEX_NONE)
			{
				++Unbound;
				UnboundNames.Add(Str(Name.ToString()));
			}
		}
		Report->SetNumberField(TEXT("dna_joints"), Map->JointNames.Num());
		Report->SetNumberField(TEXT("mesh_bones"), RefSkeleton.GetRawBoneNum());
		Report->SetNumberField(TEXT("joints_without_bone"), Unbound);
		Report->SetArrayField(TEXT("joints_without_bone_names"), UnboundNames);
		if (!MwhEditor::SaveAsset(Map))
		{
			Errors.Add(TEXT("saving the body map failed"));
		}
		return Map;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Copy
	// ---------------------------------------------------------------------------------------------------------------

	int32 RunCopy(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.ScanPathsSynchronous({ TEXT("/MetaHumanCharacter") }, /*bForceRescan*/ true);
		TArray<FString> Errors;
		TArray<FString> Created;

		const FString MeshSource = ParamOr(Params, TEXT("Source"), TEXT("/MetaHumanCharacter/Body/IdentityTemplate/SKM_Body"));
		const FString DnaFile = ParamOr(Params, TEXT("Dna"),
			FPaths::ConvertRelativePathToFull(FPaths::EngineDir() / TEXT("Plugins/MetaHuman/MetaHumanCoreTechLib/Content/ArchetypeDNA/SKM_Body.dna")));
		// name=path;...  (the first one plays when the body is ready)
		const FString AnimationList = ParamOr(Params, TEXT("Animations"),
			TEXT("Idle=/MetaHumanCharacter/Optional/Animation/UEFNAnimPreset/Locomotion/AS_MH_Neutral_Stand_Idle_Loop;")
			TEXT("Range of motion=/MetaHumanCharacter/Optional/Animation/TemplateAnimations/Technical_Loops/BodyROM/mhc_body_rom_body;")
			TEXT("Walk=/MetaHumanCharacter/Optional/Animation/UEFNAnimPreset/Locomotion/AS_MH_Neutral_Walk_Loop_F"));

		// a fresh copy: the previous one goes first (deleted assets linger in memory until collected; the chunk labels
		// go too, so -Mode=Chunks runs after this)
		for (const TCHAR* Folder : { BodyRoot, BodyTexturesRoot })
		{
			if (UEditorAssetLibrary::DoesDirectoryExist(Folder))
			{
				UEditorAssetLibrary::DeleteDirectory(Folder);
			}
		}
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

		// 1. The mesh and its skeleton
		USkeletalMesh* Source = LoadObject<USkeletalMesh>(nullptr, *ObjectPath(MeshSource));
		if (!Source || !Source->GetSkeleton())
		{
			Report->SetStringField(TEXT("error"), TEXT("cannot load the body mesh ") + MeshSource);
			return 1;
		}
		const FString MeshPath = FString(BodyRoot) / TEXT("SKM_MwhBody");
		const FString SkeletonPath = FString(BodyRoot) / TEXT("SK_MwhBody_Skeleton");
		Report->SetStringField(TEXT("source_mesh"), MeshSource);
		Report->SetStringField(TEXT("source_skeleton"), Source->GetSkeleton()->GetPathName());
		Report->SetStringField(TEXT("source_post_process"), Source->GetPostProcessAnimBlueprint() ? Source->GetPostProcessAnimBlueprint()->GetPathName() : TEXT(""));
		USkeleton* Skeleton = Cast<USkeleton>(Duplicate(Source->GetSkeleton()->GetOutermost()->GetName(), SkeletonPath, Errors));
		USkeletalMesh* Mesh = Cast<USkeletalMesh>(Duplicate(MeshSource, MeshPath, Errors));
		if (!Skeleton || !Mesh)
		{
			Report->SetStringField(TEXT("error"), FString::Join(Errors, TEXT("; ")));
			UE_LOGF(LogMwhBodyData, Error, "MWH body copy failed: %ls", *FString::Join(Errors, TEXT("; ")));
			return 1;
		}
		Mesh->PreEditChange(nullptr);
		Mesh->SetSkeleton(Skeleton);
		Mesh->SetPhysicsAsset(nullptr);
		Mesh->SetShadowPhysicsAsset(nullptr);
		Mesh->SetLODSettings(nullptr);
		Mesh->SetPostProcessAnimBlueprint(nullptr);
		Mesh->SetSupportLODStreaming(FPerPlatformBool(false));
		Mesh->SetDefaultAnimatingRig(nullptr);
		for (const TSoftObjectPtr<USkeleton>& Compatible : TArray<TSoftObjectPtr<USkeleton>>(Skeleton->GetCompatibleSkeletons()))
		{
			Skeleton->RemoveCompatibleSkeleton(Compatible);
		}
		TArray<UClass*> DropClasses;
		TArray<TSharedPtr<FJsonValue>> UserData;
		if (const TArray<UAssetUserData*>* Data = Mesh->GetAssetUserDataArray())
		{
			for (const UAssetUserData* Item : *Data)
			{
				if (Item)
				{
					const FString Name = Item->GetClass()->GetName();
					const bool bDrop = Name == TEXT("DNAAssetUserData") || Name == TEXT("AssetGuideline");
					UserData.Add(Str(Name + (bDrop ? TEXT(" (removed)") : TEXT(""))));
					if (bDrop)
					{
						DropClasses.AddUnique(Item->GetClass());
					}
				}
			}
		}
		for (UClass* Class : DropClasses)
		{
			Mesh->RemoveUserDataOfClass(Class);
		}
		Report->SetArrayField(TEXT("user_data"), UserData);

		// animation plays on the copied skeleton: translations from the skeleton's (the rebound body's) reference pose, the
		// pelvis scaled to it, the root as animated
		int32 RetargetChanges = 0;
		{
			const FReferenceSkeleton& Ref = Skeleton->GetReferenceSkeleton();
			for (int32 Bone = 0; Bone < Ref.GetRawBoneNum(); ++Bone)
			{
				const FName Name = Ref.GetBoneName(Bone);
				const EBoneTranslationRetargetingMode::Type Wanted = Bone == 0 ? EBoneTranslationRetargetingMode::Animation
					: Name == TEXT("pelvis") ? EBoneTranslationRetargetingMode::AnimationScaled : EBoneTranslationRetargetingMode::Skeleton;
				if (Skeleton->GetBoneTranslationRetargetingMode(Bone) != Wanted)
				{
					Skeleton->SetBoneTranslationRetargetingMode(Bone, Wanted, false);
					++RetargetChanges;
				}
			}
			Report->SetNumberField(TEXT("skeleton_bones"), Ref.GetRawBoneNum());
			Report->SetNumberField(TEXT("retarget_modes_changed"), RetargetChanges);
		}

		// 2. The material
		UMaterialInstanceConstant* Material = MakeBodyMaterial(Report, Errors);
		TArray<TSharedPtr<FJsonValue>> Slots;
		for (FSkeletalMaterial& Slot : Mesh->GetMaterials())
		{
			if (Material)
			{
				Slot.MaterialInterface = Material;
			}
			Slots.Add(Str(Slot.MaterialSlotName.ToString() + TEXT(" -> ") + (Slot.MaterialInterface ? Slot.MaterialInterface->GetPathName() : FString(TEXT("none")))));
		}
		Report->SetArrayField(TEXT("slots"), Slots);

		for (int32 Lod = 0; Lod < Mesh->GetLODNum(); ++Lod)
		{
			// keep a CPU copy of the vertex buffers in cooked builds (the runtime writes them, then uploads)
			Mesh->GetLODInfo(Lod)->bAllowCPUAccess = true;
		}
		Mesh->PostEditChange();
		Skeleton->SetPreviewMesh(Mesh, false);
		if (!MwhEditor::SaveAsset(Skeleton) || !MwhEditor::SaveAsset(Mesh))
		{
			Errors.Add(TEXT("saving the mesh or skeleton failed"));
		}
		Created.Append({ MeshPath, SkeletonPath, FString(BodyRoot) / TEXT("MI_MwhBody_Skin") });

		// 3. Textures, maps
		CopyBodyTextures(Report, Errors);
		UMwhBodyMap* Map = BakeMap(Mesh, DnaFile, Report, Errors);
		Created.Add(FString(BodyRoot) / TEXT("DA_MwhBodyMap"));

		// 4. Animations on the copied skeleton
		TArray<FMwhBodyAnimation> Animations;
		TArray<TSharedPtr<FJsonValue>> AnimReports;
		TArray<FString> Entries;
		AnimationList.ParseIntoArray(Entries, TEXT(";"));
		for (const FString& Entry : Entries)
		{
			FString Name, Path;
			if (!Entry.Split(TEXT("="), &Name, &Path))
			{
				continue;
			}
			const FString Safe = FPaths::MakeValidFileName(Name).Replace(TEXT(" "), TEXT(""));
			// the first animation (the idle) belongs to the kit; the others are fetched when picked (their own container)
			const FString Dest = (Animations.IsEmpty() ? FString(BodyRoot) : FString(BodyRoot) / TEXT("Animations")) / (TEXT("AS_Mwh") + Safe);
			UAnimSequence* Anim = Cast<UAnimSequence>(Duplicate(Path, Dest, Errors));
			TSharedRef<FJsonObject> A = MakeShared<FJsonObject>();
			A->SetStringField(TEXT("name"), Name);
			A->SetStringField(TEXT("source"), Path);
			if (Anim)
			{
				const bool bReplaced = Anim->ReplaceSkeleton(Skeleton, /*bConvertSpaces*/ false);
				// no references back into the MetaHuman plugin: the copied mesh (the same reference pose) as the preview and as
				// the retarget source the animation was authored on, the project's default curve compression
				Anim->SetPreviewMesh(Mesh);
				Anim->SetRetargetSourceAsset(Mesh);
				Anim->UpdateRetargetSourceAssetData();
				Anim->CurveCompressionSettings = FAnimationUtils::GetDefaultAnimationCurveCompressionSettings();
				Anim->PostEditChange();
				A->SetBoolField(TEXT("skeleton_replaced"), bReplaced);
				A->SetNumberField(TEXT("seconds"), Anim->GetPlayLength());
				A->SetBoolField(TEXT("saved"), MwhEditor::SaveAsset(Anim));
				FMwhBodyAnimation& Out = Animations.AddDefaulted_GetRef();
				Out.Name = Name;
				Out.Sequence = Anim;
				Created.Add(Dest);
			}
			AnimReports.Add(MakeShared<FJsonValueObject>(A));
		}
		Report->SetArrayField(TEXT("animations"), AnimReports);

		// 5. The kit
		UMwhBodyKit* Kit = Cast<UMwhBodyKit>(MwhEditor::CreateAsset(UMwhBodyKit::StaticClass(), FString(BodyRoot) / TEXT("DA_MwhBodyKit")));
		Kit->Mesh = Mesh;
		Kit->Map = Map;
		Kit->Material = Material;
		Kit->Animations = Animations;
		if (!MwhEditor::SaveAsset(Kit))
		{
			Errors.Add(TEXT("saving the kit failed"));
		}
		Created.Add(FString(BodyRoot) / TEXT("DA_MwhBodyKit"));

		// 6. Nothing the game cooks from here may live in plugin content
		TArray<FString> Files;
		for (const FString& Path : Created)
		{
			Files.Add(FPackageName::LongPackageNameToFilename(Path, FPackageName::GetAssetPackageExtension()));
		}
		Registry.ScanPathsSynchronous({ BodyRoot, BodyTexturesRoot }, true);
		Registry.ScanFilesSynchronous(Files, true);
		TArray<FName> Packages;
		for (const FString& Path : Created)
		{
			Packages.Add(FName(*Path));
		}
		int32 Checked = 0;
		const TArray<FString> Outside = MwhEditor::UnsafeReferences(Packages, BodyRoot, GamePlugins, Checked);
		Report->SetNumberField(TEXT("packages_checked"), Checked);
		Report->SetArrayField(TEXT("outside_references"), MwhEditor::StrArray(Outside));
		Report->SetArrayField(TEXT("errors"), MwhEditor::StrArray(Errors));
		return !Errors.IsEmpty() ? 1 : !Outside.IsEmpty() ? 2 : 0;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Chunks
	// ---------------------------------------------------------------------------------------------------------------

	int32 RunChunks(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		struct FLabel { FString Folder; int32 Chunk; };
		TArray<FLabel> Labels = {
			// the kit: mesh, maps, material, the idle (it plays at once)
			{ BodyRoot, 3 },
			// the other animations, fetched when picked
			{ FString(BodyRoot) / TEXT("Animations"), 4 },
			{ FString(BodyTexturesRoot) / TEXT("Tone"), 5 },
		};
		for (int32 Id : SurfaceIds)
		{
			Labels.Add({ FString::Printf(TEXT("%s/S%04d"), BodyTexturesRoot, Id), 6 });
		}
		TArray<TSharedPtr<FJsonValue>> Out;
		bool bSaved = true;
		for (const FLabel& L : Labels)
		{
			// (the animation folder's own label outranks the kit folder's)
			bSaved &= MwhEditor::SaveChunkLabel(L.Folder, L.Chunk, L.Folder.EndsWith(TEXT("Animations")) ? 20 : 10, /*bApplyRecursively*/ false);
			Out.Add(Str(FString::Printf(TEXT("%s chunk %d"), *L.Folder, L.Chunk)));
		}
		Report->SetArrayField(TEXT("labels"), Out);
		return bSaved ? 0 : 1;
	}
}

UMwhBodyDataCommandlet::UMwhBodyDataCommandlet()
{
	IsClient = false;
	IsEditor = true;
	IsServer = false;
	LogToConsole = true;
}

int32 UMwhBodyDataCommandlet::Main(const FString& Params)
{
	const double Start = FPlatformTime::Seconds();
	const FString Mode = ParamOr(Params, TEXT("Mode"), TEXT(""));
	const FString ReportFile = ParamOr(Params, TEXT("Report"), FPaths::ProjectSavedDir() / FString::Printf(TEXT("P4/body_%s.json"), *Mode.ToLower()));
	TSharedRef<FJsonObject> Report = MakeShared<FJsonObject>();
	Report->SetStringField(TEXT("mode"), Mode);
	int32 Code = 1;
	if (Mode == TEXT("Copy"))
	{
		Code = RunCopy(Params, Report);
	}
	else if (Mode == TEXT("Chunks"))
	{
		Code = RunChunks(Params, Report);
	}
	else
	{
		Report->SetStringField(TEXT("error"), TEXT("unknown -Mode (Copy, Chunks)"));
	}
	Report->SetNumberField(TEXT("exit"), Code);
	Report->SetNumberField(TEXT("seconds"), FPlatformTime::Seconds() - Start);
	MwhEditor::WriteJson(Report, ReportFile);
	UE_LOGF(LogMwhBodyData, Display, "MWH body data %ls exit=%d (%.1f s) -> %ls", *Mode, Code, FPlatformTime::Seconds() - Start, *ReportFile);
	return Code;
}
