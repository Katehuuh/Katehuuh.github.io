#include "MwhWardrobeDataCommandlet.h"

#include "Algo/Count.h"
#include "Async/ParallelFor.h"
#include "AssetCompilingManager.h"
#include "ClothingAsset.h"
#include "Engine/StaticMesh.h"
#include "Materials/Material.h"
#include "MwhBodyTypes.h"
#include "MwhSecClothAssetBuilder.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetToolsModule.h"
#include "ChaosOutfitAsset/CollectionOutfitFacade.h"
#include "ChaosOutfitAsset/Outfit.h"
#include "ChaosOutfitAsset/OutfitAsset.h"
#include "Chaos/CollectionPropertyFacade.h"
#include "Dataflow/DataflowGraph.h"
#include "Dataflow/DataflowInputOutput.h"
#include "Dataflow/DataflowNode.h"
#include "Dataflow/DataflowObject.h"
#include "Dom/JsonObject.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAABBTree3.h"
#include "DynamicMesh/MeshIndexMappings.h"
#include "DynamicMeshEditor.h"
#include "EditorAssetLibrary.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkinnedAssetCommon.h"
#include "Engine/Texture2D.h"
#include "GeometryScript/CreateNewAssetUtilityFunctions.h"
#include "GeometryScript/MeshBasicEditFunctions.h"
#include "GeometryScript/MeshBoneWeightFunctions.h"
#include "GroomAsset.h"
#include "GroomBindingAsset.h"
#include "GroomBindingBuilder.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "IAssetTools.h"
#include "Item/MetaHumanDefaultGroomPipeline.h"
#include "Item/MetaHumanGroomPipeline.h"
#include "Item/MetaHumanOutfitEditorPipeline.h"
#include "Item/MetaHumanOutfitPipeline.h"
#include "Materials/MaterialInterface.h"
#include "MetaHumanCharacter.h"
#include "MetaHumanCharacterEditorWardrobeSettings.h"
#include "MetaHumanCollection.h"
#include "MetaHumanInstance.h"
#include "MetaHumanWardrobeItem.h"
#include "MeshDescription.h"
#include "MeshDescriptionToDynamicMesh.h"
#include "MeshResizing/RBFInterpolation.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "MaterialEditingLibrary.h"
#include "Materials/MaterialExpressionAdd.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionLinearInterpolate.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionSaturate.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionAppendVector.h"
#include "Materials/MaterialExpressionFresnel.h"
#include "Materials/MaterialExpressionNormalize.h"
#include "Materials/MaterialExpressionPower.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Materials/MaterialExpressionTextureSampleParameter.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstanceConstant.h"
#include "MwhCreatorTypes.h"
#include "MwhEditorUtils.h"
#include "MwhHairSimAsset.h"
#include "MwhLegacyFabric.h"
#include "MwhOutfitFit.h"
#include "MwhWardrobeTypes.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "SkeletalMeshAttributes.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Serialization/ArchiveReplaceObjectRef.h"
#include "StaticMeshAttributes.h"
#include "Subsystem/MetaHumanCharacterBuild.h"
#include "UDynamicMesh.h"
#include "UObject/Package.h"
#include "UObject/UObjectHash.h"
#include "UObject/UnrealType.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhWardrobeData, Log, All);

namespace
{
	using MwhEditor::CopyRoot;
	using MwhEditor::CreatorCopyOf;
	using MwhEditor::IsGameSafe;
	using MwhEditor::ObjectPath;
	using MwhEditor::ParamOr;
	using MwhEditor::Str;
	using MwhEditor::StrArray;

	const TCHAR* WardrobeRoot = TEXT("/Game/MetaWebHuman/Wardrobe");
	const TCHAR* GroomBindingsFolder = TEXT("/MetaHumanCharacter/Optional/Grooms/Bindings");
	const TCHAR* FaceMeshPath = TEXT("/Game/MetaWebHuman/Face/SKM_MwhFace.SKM_MwhFace");
	const TCHAR* BodyMeshPath = TEXT("/Game/MetaWebHuman/Body/SKM_MwhBody.SKM_MwhBody");
	const TCHAR* BodySkeletonPath = TEXT("/Game/MetaWebHuman/Body/SK_MwhBody_Skeleton.SK_MwhBody_Skeleton");

	TSharedRef<FJsonValue> Num(double V) { return MakeShared<FJsonValueNumber>(V); }

	/** Packages the game may reference: its own, the engine's, and the content of the plugins it has (grooms: HairStrands, Niagara;
	 *  engine plugins on by default: one of the Creator's outfit materials uses an Interchange material function) */
	const TCHAR* const GamePlugins[] = { TEXT("/HairStrands/"), TEXT("/Niagara/"), TEXT("/InterchangeAssets/") };

	/**
	 * Copies the packages Roots need (them and every dependency outside the game's own content) to where CopyOf maps them
	 * (the Creator's: P3's mapping into /Game). A destination that exists already (P3's copies) is kept, and references to
	 * it are re-pointed all the same. A dependency CopyOf does not map is an error.
	 */
	bool CopyClosure(const TArray<FString>& Roots, TSharedRef<FJsonObject>& Report, const FString& Key, TArray<FString>& Errors,
		TFunctionRef<FString(const FString&)> CopyOf = CreatorCopyOf)
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		TArray<FName> Todo;
		for (const FString& Root : Roots)
		{
			Todo.AddUnique(FName(*Root));
		}
		TSet<FName> Seen;
		TMap<FString, FString> SourceAndDest;
		int32 Kept = 0;
		while (!Todo.IsEmpty())
		{
			const FName Package = Todo.Pop();
			if (Seen.Contains(Package))
			{
				continue;
			}
			Seen.Add(Package);
			const FString Dest = CopyOf(Package.ToString());
			if (Dest.IsEmpty())
			{
				Errors.Add(TEXT("a dependency outside the content being copied: ") + Package.ToString());
				continue;
			}
			if (FPackageName::DoesPackageExist(Dest))
			{
				++Kept;
			}
			else
			{
				SourceAndDest.Add(Package.ToString(), Dest);
			}
			TArray<FName> Dependencies;
			Registry.GetDependencies(Package, Dependencies, UE::AssetRegistry::EDependencyCategory::Package);
			for (const FName& Dependency : Dependencies)
			{
				// (what the mapping covers is copied even where the game could reference it as it is)
				if (!IsGameSafe(Dependency.ToString(), GamePlugins) || !CopyOf(Dependency.ToString()).IsEmpty())
				{
					Todo.Add(Dependency);
				}
			}
		}
		Report->SetNumberField(Key + TEXT("_packages"), Seen.Num());
		Report->SetNumberField(Key + TEXT("_kept"), Kept);
		Report->SetNumberField(Key + TEXT("_copied"), SourceAndDest.Num());
		if (SourceAndDest.IsEmpty())
		{
			return true;
		}
		UE_LOGF(LogMwhWardrobeData, Display, "MWH copy %ls: %d packages (%d already in /Game)", *Key, SourceAndDest.Num(), Kept);
		IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
		// existing destinations are part of the remapping too, so the copies reference them
		TMap<FString, FString> Remap = SourceAndDest;
		for (const FName& Package : Seen)
		{
			const FString Dest = CopyOf(Package.ToString());
			if (!Dest.IsEmpty() && !Remap.Contains(Package.ToString()))
			{
				Remap.Add(Package.ToString(), Dest);
			}
		}
		if (!AssetTools.AdvancedCopyPackages(SourceAndDest, /*bForceAutosave*/ false, /*bCopyOverAllDestinationOverlaps*/ false))
		{
			Errors.Add(TEXT("copying failed: ") + Key);
			return false;
		}
		// the copy re-points references among the packages it copied only: references to a package copied before (kept) are
		// re-pointed here, on every object of the new copies
		TMap<UObject*, UObject*> Replace;
		for (const TPair<FString, FString>& Pair : Remap)
		{
			if (SourceAndDest.Contains(Pair.Key))
			{
				continue;
			}
			UObject* From = FindObject<UObject>(nullptr, *ObjectPath(Pair.Key));
			UObject* To = From ? LoadObject<UObject>(nullptr, *ObjectPath(Pair.Value)) : nullptr;
			if (To)
			{
				Replace.Add(From, To);
			}
		}
		Report->SetNumberField(Key + TEXT("_repointed_kept"), Replace.Num());
		for (const TPair<FString, FString>& Pair : SourceAndDest)
		{
			UPackage* Package = Replace.IsEmpty() ? nullptr : FindPackage(nullptr, *Pair.Value);
			if (Package)
			{
				TArray<UObject*> Objects;
				GetObjectsWithPackage(Package, Objects, EGetObjectsFlags::IncludeNestedObjects);
				for (UObject* Object : Objects)
				{
					FArchiveReplaceObjectRef<UObject> Ar(Object, Replace, EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
				}
			}
		}
		int32 Saved = 0;
		for (const TPair<FString, FString>& Pair : SourceAndDest)
		{
			UPackage* Package = FindPackage(nullptr, *Pair.Value);
			UObject* Asset = Package ? FindObject<UObject>(Package, *FPackageName::GetShortName(Pair.Value)) : nullptr;
			if (Asset && MwhEditor::SaveAsset(Asset))
			{
				++Saved;
			}
			else
			{
				Errors.Add(TEXT("not saved: ") + Pair.Value);
			}
		}
		Report->SetNumberField(Key + TEXT("_saved"), Saved);
		return true;
	}

	/** What the copies still reference outside /Game, /Engine, /Script and the game's plugins */
	TArray<FString> OutsideReferences(const TArray<FString>& Folders)
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.ScanPathsSynchronous(Folders, /*bForceRescan*/ true);
		TArray<FString> Out;
		for (const FString& Folder : Folders)
		{
			TArray<FAssetData> Assets;
			Registry.GetAssetsByPath(FName(*Folder), Assets, /*bRecursive*/ true);
			for (const FAssetData& Asset : Assets)
			{
				TArray<FName> Dependencies;
				Registry.GetDependencies(Asset.PackageName, Dependencies, UE::AssetRegistry::EDependencyCategory::Package);
				for (const FName& Dependency : Dependencies)
				{
					if (!IsGameSafe(Dependency.ToString(), GamePlugins))
					{
						Out.AddUnique(Dependency.ToString() + TEXT(" <- ") + Asset.PackageName.ToString());
					}
				}
			}
		}
		return Out;
	}

	template<typename T>
	T* LoadCopy(const FString& SourcePackage)
	{
		const FString Dest = CreatorCopyOf(SourcePackage);
		return Dest.IsEmpty() ? nullptr : LoadObject<T>(nullptr, *ObjectPath(Dest));
	}

	FString PackageOf(const UObject* Object)
	{
		return Object ? Object->GetOutermost()->GetName() : FString();
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Material parameters: the Creator's pipeline tables as data
	// ---------------------------------------------------------------------------------------------------------------

	FMwhMaterialParam ConvertParam(const FMetaHumanMaterialParameter& In, bool& bOk)
	{
		FMwhMaterialParam Out;
		Out.Name = In.InstanceParameterName;
		Out.MaterialParam = In.MaterialParameter.Name;
		bOk = true;
		switch (In.ParameterType)
		{
		case EMetaHumanRuntimeMaterialParameterType::Toggle: Out.Type = EMwhMaterialParamType::Toggle; break;
		case EMetaHumanRuntimeMaterialParameterType::Scalar: Out.Type = EMwhMaterialParamType::Scalar; break;
		case EMetaHumanRuntimeMaterialParameterType::Vector: Out.Type = EMwhMaterialParamType::Vector; break;
		case EMetaHumanRuntimeMaterialParameterType::Texture: Out.Type = EMwhMaterialParamType::Texture; break;
		default: bOk = false; break;
		}
		switch (In.SlotTarget)
		{
		case EMetaHumanRuntimeMaterialParameterSlotTarget::SlotNames: Out.Slots = In.SlotNames; break;
		case EMetaHumanRuntimeMaterialParameterSlotTarget::SlotIndices: Out.SlotIndices = In.SlotIndices; break;
		default: break;
		}
		auto Meta = [&In](const TCHAR* Name) { const FString* V = In.PropertyMetadata.Find(Name); return V ? *V : FString(); };
		Out.Category = Meta(TEXT("GroomCategory"));
		if (Out.Category.IsEmpty())
		{
			Out.Category = Meta(TEXT("Category"));
		}
		const FString Min = Meta(TEXT("UIMin")).IsEmpty() ? Meta(TEXT("Min")) : Meta(TEXT("UIMin"));
		const FString Max = Meta(TEXT("UIMax")).IsEmpty() ? Meta(TEXT("Max")) : Meta(TEXT("UIMax"));
		Out.Min = Min.IsEmpty() ? 0.f : FCString::Atof(*Min);
		Out.Max = Max.IsEmpty() ? 1.f : FCString::Atof(*Max);
		Out.ColorPicker = Meta(TEXT("ColorPickerID"));
		const FString Channel = Meta(TEXT("ColorPickerChannel"));
		Out.ColorPickerChannel = Channel == TEXT("U") ? 0 : Channel == TEXT("V") ? 1 : INDEX_NONE;
		return Out;
	}

	FString TableKey(const TArray<FMwhMaterialParam>& Params)
	{
		FString Key;
		for (const FMwhMaterialParam& P : Params)
		{
			Key += FString::Printf(TEXT("%s|%s|%d|%s|%s|%s;"), *P.Name.ToString(), *P.MaterialParam.ToString(), int32(P.Type),
				*FString::JoinBy(P.Slots, TEXT(","), [](const FName& N) { return N.ToString(); }), *P.Category, *P.ColorPicker);
		}
		return Key;
	}

	/** The groom slot of a wardrobe item folder (Optional/Grooms/Bindings/<folder>) */
	int32 SlotOfFolder(const FString& Folder)
	{
		static const TPair<const TCHAR*, EMwhGroomSlot> Folders[] = { { TEXT("Hair"), EMwhGroomSlot::Hair }, { TEXT("Eyebrows"), EMwhGroomSlot::Eyebrows },
			{ TEXT("Eyelashes"), EMwhGroomSlot::Eyelashes }, { TEXT("Beards"), EMwhGroomSlot::Beard }, { TEXT("Mustaches"), EMwhGroomSlot::Mustache },
			{ TEXT("Peachfuzz"), EMwhGroomSlot::Peachfuzz } };
		for (const auto& F : Folders)
		{
			if (Folder == F.Key)
			{
				return int32(F.Value);
			}
		}
		return INDEX_NONE;
	}

	struct FGroomEntry
	{
		FString WardrobeItem;
		int32 Slot = INDEX_NONE;
		UMetaHumanWardrobeItem* Item = nullptr;
		UGroomBindingAsset* Shipped = nullptr;
		UGroomAsset* SourceGroom = nullptr;

		/** The item's name as the Creator lists it (WI_<name>): the groom library's key */
		FString Name() const { return FPackageName::GetShortName(WardrobeItem).RightChop(3); }
	};

	TArray<FGroomEntry> FindGroomItems(const FString& Filter, TArray<FString>& Errors)
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.ScanPathsSynchronous({ GroomBindingsFolder }, /*bForceRescan*/ true);
		TArray<FAssetData> Assets;
		Registry.GetAssetsByPath(FName(GroomBindingsFolder), Assets, /*bRecursive*/ true);
		Assets.Sort([](const FAssetData& A, const FAssetData& B) { return A.PackageName.LexicalLess(B.PackageName); });
		TArray<FString> Only;
		Filter.ParseIntoArray(Only, TEXT(","));
		TArray<FGroomEntry> Out;
		for (const FAssetData& Asset : Assets)
		{
			if (Asset.AssetClassPath.GetAssetName() != TEXT("MetaHumanWardrobeItem"))
			{
				continue;
			}
			// (by the item's name, WI_<groom>, before anything loads: a groom loads its whole hair description)
			if (!Only.IsEmpty() && !Only.Contains(Asset.AssetName.ToString().RightChop(3)))
			{
				continue;
			}
			FGroomEntry Entry;
			Entry.WardrobeItem = Asset.PackageName.ToString();
			Entry.Slot = SlotOfFolder(FPaths::GetCleanFilename(FPaths::GetPath(Entry.WardrobeItem)));
			Entry.Item = Cast<UMetaHumanWardrobeItem>(Asset.GetAsset());
			if (!Entry.Item || Entry.Slot == INDEX_NONE)
			{
				Errors.Add(TEXT("not a groom wardrobe item: ") + Entry.WardrobeItem);
				continue;
			}
			Entry.Shipped = Cast<UGroomBindingAsset>(Entry.Item->PrincipalAsset.LoadSynchronous());
			Entry.SourceGroom = Entry.Shipped ? Entry.Shipped->GetGroom() : nullptr;
			if (!Entry.SourceGroom)
			{
				Errors.Add(TEXT("no binding or groom: ") + Entry.WardrobeItem);
				continue;
			}
			Out.Add(Entry);
		}
		return Out;
	}

	/**
	 * -Mode=GroomTextures: each groom's baked texture (its pipeline's BakedGroomTexture, which the Creator's groom pipeline puts on
	 * the face material's <Slot>AttributeMap: SetFaceMaterialParameters), copied beside the groom (its download unit), and when the
	 * Creator's preview draws it at a face LOD: from GroomTextureMinLOD on, or from LOD 0 with Always Use Hair Cards when the
	 * groom's LOD transition ends in a texture. Writes those three fields into the groom library's existing items; reads the
	 * wardrobe items only (no binding or groom loads).
	 */
	int32 RunGroomTextures(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		TArray<FString> Errors;
		UMwhGroomLibrary* Library = LoadObject<UMwhGroomLibrary>(nullptr, *ObjectPath(FString(WardrobeRoot) / TEXT("DA_MwhGroomLibrary")));
		if (!Library)
		{
			Report->SetStringField(TEXT("error"), TEXT("no groom library (-Mode=Grooms first)"));
			return 1;
		}
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.ScanPathsSynchronous({ GroomBindingsFolder }, /*bForceRescan*/ true);
		TArray<FAssetData> Assets;
		Registry.GetAssetsByPath(FName(GroomBindingsFolder), Assets, /*bRecursive*/ true);
		struct FFound { FString Name; const UMetaHumanDefaultGroomPipeline* Pipeline = nullptr; };
		TArray<FFound> Found;
		TArray<FString> Roots;
		for (const FAssetData& Asset : Assets)
		{
			if (Asset.AssetClassPath.GetAssetName() != TEXT("MetaHumanWardrobeItem"))
			{
				continue;
			}
			const UMetaHumanWardrobeItem* Item = Cast<UMetaHumanWardrobeItem>(Asset.GetAsset());
			const UMetaHumanDefaultGroomPipeline* Pipeline = Item ? Cast<UMetaHumanDefaultGroomPipeline>(Item->GetPipeline()) : nullptr;
			const FString Name = Asset.AssetName.ToString().RightChop(3);
			if (!Pipeline || !Library->Find(Name))
			{
				continue;
			}
			Found.Add({ Name, Pipeline });
			if (!Pipeline->BakedGroomTexture.IsNull())
			{
				Roots.AddUnique(Pipeline->BakedGroomTexture.ToSoftObjectPath().GetLongPackageName());
			}
		}
		if (!CopyClosure(Roots, Report, TEXT("baked_textures"), Errors))
		{
			Report->SetArrayField(TEXT("errors"), StrArray(Errors));
			return 1;
		}
		TArray<TSharedPtr<FJsonValue>> Items;
		int32 WithTexture = 0;
		for (const FFound& F : Found)
		{
			FMwhGroomItem* Item = Library->Items.FindByPredicate([&F](const FMwhGroomItem& I) { return I.Name == F.Name; });
			const UMetaHumanDefaultGroomPipeline* P = F.Pipeline;
			UTexture2D* Copy = P->BakedGroomTexture.IsNull() ? nullptr : LoadCopy<UTexture2D>(P->BakedGroomTexture.ToSoftObjectPath().GetLongPackageName());
			if (!P->BakedGroomTexture.IsNull() && !Copy)
			{
				Errors.Add(TEXT("no copy of the baked texture of ") + F.Name);
			}
			Item->BakedTexture = Copy;
			Item->TextureMinLod = FMath::Max(P->GroomTextureMinLOD, 0);
			Item->bTextureWithCards = P->LODTransition == EHairLODTransition::StrandsToCardsAndTextureToTexture
				|| P->LODTransition == EHairLODTransition::StrandsToCardsAndTextureToMeshToTexture || P->LODTransition == EHairLODTransition::StrandsToTexture;
			WithTexture += Copy ? 1 : 0;
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("name"), F.Name);
			J->SetStringField(TEXT("baked_texture"), Copy ? Copy->GetPathName() : FString());
			J->SetNumberField(TEXT("min_lod"), Item->TextureMinLod);
			J->SetBoolField(TEXT("texture_with_cards"), Item->bTextureWithCards);
			Items.Add(MakeShared<FJsonValueObject>(J));
		}
		if (!MwhEditor::SaveAsset(Library))
		{
			Errors.Add(TEXT("saving the groom library failed"));
		}
		Report->SetArrayField(TEXT("items"), Items);
		Report->SetNumberField(TEXT("with_texture"), WithTexture);
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		UE_LOGF(LogMwhWardrobeData, Display, "MWH groom textures: %d grooms, %d with a baked texture", Found.Num(), WithTexture);
		return Errors.IsEmpty() ? 0 : 1;
	}

	/** The material slot the Creator's preview binds with: the shipped one, or 0 when a LOD of the face mesh lacks it */
	int32 PreviewMatchingSection(const UGroomBindingAsset* Shipped, const USkeletalMesh* Face)
	{
		const int32 Section = Shipped->GetMatchingSection();
		const FSkeletalMeshRenderData* RenderData = Face->GetResourceForRendering();
		if (Section <= 0 || !RenderData)
		{
			return Section;
		}
		for (const FSkeletalMeshLODRenderData& Lod : RenderData->LODRenderData)
		{
			if (!Lod.RenderSections.ContainsByPredicate([Section](const FSkelMeshRenderSection& S) { return S.MaterialIndex == uint16(Section); }))
			{
				return 0;
			}
		}
		return Section;
	}

	/**
	 * A copy of a groom head mesh (a binding's source mesh) with the one LOD the binding reads and nothing else: no DNA, no
	 * morph targets, no physics or post-process, its materials unset. The binding's transfer reads that LOD's positions, UVs
	 * and material sections only.
	 */
	USkeletalMesh* StrippedSourceHead(USkeletalMesh* Source, int32 Lod, TSharedRef<FJsonObject>& Report, TArray<FString>& Errors)
	{
		const FString Folder = FString(WardrobeRoot) / TEXT("SourceHeads");
		const FString MeshPath = Folder / Source->GetName();
		const FString SkeletonPath = Folder / (Source->GetName() + TEXT("_Skeleton"));
		if (USkeletalMesh* Existing = LoadObject<USkeletalMesh>(nullptr, *ObjectPath(MeshPath)))
		{
			return Existing;
		}
		USkeletalMesh* Mesh = Cast<USkeletalMesh>(UEditorAssetLibrary::DuplicateAsset(PackageOf(Source), MeshPath));
		USkeleton* Skeleton = Source->GetSkeleton() ? Cast<USkeleton>(UEditorAssetLibrary::DuplicateAsset(PackageOf(Source->GetSkeleton()), SkeletonPath)) : nullptr;
		if (!Mesh || !Skeleton)
		{
			Errors.Add(TEXT("cannot copy the groom head ") + Source->GetPathName());
			return nullptr;
		}
		if (Mesh->GetLODNum() > 1)
		{
			FMetaHumanCharacterEditorBuild::StripLODsFromMesh(Mesh, { Lod });
		}
		Mesh->PreEditChange(nullptr);
		Mesh->SetSkeleton(Skeleton);
		Mesh->SetPhysicsAsset(nullptr);
		Mesh->SetShadowPhysicsAsset(nullptr);
		Mesh->SetPostProcessAnimBlueprint(nullptr);
		Mesh->SetLODSettings(nullptr);
		Mesh->SetDefaultAnimatingRig(nullptr);
		Mesh->UnregisterAllMorphTarget();
		TArray<UClass*> UserData;
		if (const TArray<UAssetUserData*>* Data = Mesh->GetAssetUserDataArray())
		{
			for (const UAssetUserData* Item : *Data)
			{
				if (Item)
				{
					UserData.AddUnique(Item->GetClass());
				}
			}
		}
		for (UClass* Class : UserData)
		{
			Mesh->RemoveUserDataOfClass(Class);
		}
		for (FSkeletalMaterial& Slot : Mesh->GetMaterials())
		{
			Slot.MaterialInterface = nullptr;
		}
		Mesh->PostEditChange();
		Skeleton->SetPreviewMesh(Mesh, false);
		if (!MwhEditor::SaveAsset(Skeleton) || !MwhEditor::SaveAsset(Mesh))
		{
			Errors.Add(TEXT("saving the groom head failed: ") + MeshPath);
		}
		TSharedRef<FJsonObject> Head = MakeShared<FJsonObject>();
		Head->SetStringField(TEXT("source"), Source->GetPathName());
		Head->SetNumberField(TEXT("source_lods"), Source->GetLODNum());
		Head->SetNumberField(TEXT("kept_lod"), Lod);
		Head->SetNumberField(TEXT("lods"), Mesh->GetLODNum());
		Head->SetNumberField(TEXT("user_data_removed"), UserData.Num());
		Report->SetObjectField(Source->GetName(), Head);
		return Mesh;
	}

	/** A binding of Groom to the face mesh as the Creator's preview makes one from its shipped binding */
	UGroomBindingAsset* MakeBinding(const FString& Path, const UGroomBindingAsset* Shipped, UGroomAsset* Groom, USkeletalMesh* Source,
		USkeletalMesh* Face, int32 MatchingSection)
	{
		UGroomBindingAsset* Binding = Cast<UGroomBindingAsset>(MwhEditor::CreateAsset(UGroomBindingAsset::StaticClass(), Path));
		Binding->SetGroomBindingType(EGroomBindingMeshType::SkeletalMesh);
		Binding->SetGroom(Groom);
		Binding->SetSourceSkeletalMesh(Source);
		Binding->SetSourceMeshRequestedLOD(0);
		Binding->SetTargetSkeletalMesh(Face);
		Binding->SetTargetMeshRequestedMinLOD(Shipped->GetTargetMeshRequestedMinLOD());
		Binding->SetNumInterpolationPoints(Shipped->GetNumInterpolationPoints());
		Binding->SetMatchingSection(MatchingSection);
		Binding->SetTargetBindingAttribute(Shipped->GetTargetBindingAttribute());
		return Binding;
	}

	bool BuildBinding(UGroomBindingAsset* Binding)
	{
		Binding->Build();
		FAssetCompilingManager::Get().FinishCompilationForObjects({ Binding });
		return Binding->IsValid();
	}

	/** Every byte of a binding's root data (per group, per LOD, guides and strands) hashed in order */
	uint32 BindingHash(UGroomBindingAsset* Binding, int64& OutBytes, FString* OutLayout = nullptr)
	{
		uint32 Hash = 0;
		OutBytes = 0;
		// what it holds: per group, the guides' and the strands' root data per target LOD (LOD index: roots, unique triangles)
		if (OutLayout)
		{
			for (const UGroomBindingAsset::FHairGroupPlatformData& Group : Binding->GetHairGroupsPlatformData())
			{
				for (const TArray<FHairStrandsRootBulkData>* Datas : { &Group.SimRootBulkDatas, &Group.RenRootBulkDatas })
				{
					*OutLayout += Datas == &Group.SimRootBulkDatas ? TEXT("[sim") : TEXT(" ren");
					for (const FHairStrandsRootBulkData& Root : *Datas)
					{
						*OutLayout += FString::Printf(TEXT(" %d:%u/%u"), Root.Header.LODIndex, Root.Header.RootCount, Root.Header.UniqueTriangleCount);
					}
				}
				*OutLayout += FString::Printf(TEXT(" cards %d]"), Group.CardsRootBulkDatas.Num());
			}
		}
		auto HashContainer = [&Hash, &OutBytes](FHairBulkContainer& C)
		{
			FByteBulkData& Bulk = C.Data;
			const int64 Size = Bulk.GetBulkDataSize();
			if (Size <= 0)
			{
				return;
			}
			const void* Bytes = Bulk.LockReadOnly();
			Hash = FCrc::MemCrc32(Bytes, int32(Size), Hash);
			Bulk.Unlock();
			OutBytes += Size;
		};
		// (and each kind of buffer on its own: which part of the binding a change of the target reaches)
		uint32 Parts[7] = {};
		auto HashRoot = [&HashContainer, &Parts, &Hash](FHairStrandsRootBulkData& Root)
		{
			FHairBulkContainer* Buffers[7] = { &Root.Data.RootToUniqueTriangleIndexBuffer, &Root.Data.RootBarycentricBuffer,
				&Root.Data.UniqueTriangleIndexBuffer, &Root.Data.RestUniqueTrianglePositionBuffer, &Root.Data.MeshInterpolationWeightsBuffer,
				&Root.Data.MeshSampleIndicesAndSectionsBuffer, &Root.Data.RestSamplePositionsBuffer };
			for (int32 Part = 0; Part < 7; ++Part)
			{
				const uint32 Before = Hash;
				Hash = Parts[Part];
				HashContainer(*Buffers[Part]);
				Parts[Part] = Hash;
				Hash = FCrc::MemCrc32(&Parts[Part], sizeof(uint32), Before);
			}
		};
		for (UGroomBindingAsset::FHairGroupPlatformData& Group : Binding->GetHairGroupsPlatformData())
		{
			for (TArray<FHairStrandsRootBulkData>* Datas : { &Group.SimRootBulkDatas, &Group.RenRootBulkDatas })
			{
				for (FHairStrandsRootBulkData& Root : *Datas)
				{
					HashRoot(Root);
				}
			}
			for (TArray<FHairStrandsRootBulkData>& CardsLod : Group.CardsRootBulkDatas)
			{
				for (FHairStrandsRootBulkData& Root : CardsLod)
				{
					HashRoot(Root);
				}
			}
		}
		if (OutLayout)
		{
			*OutLayout += FString::Printf(TEXT(" parts tri=%08x bary=%08x utri=%08x restpos=%08x weights=%08x samples=%08x samplepos=%08x"),
				Parts[0], Parts[1], Parts[2], Parts[3], Parts[4], Parts[5], Parts[6]);
		}
		return Hash;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Grooms
	// ---------------------------------------------------------------------------------------------------------------

	int32 RunGrooms(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		TArray<FString> Errors;
		USkeletalMesh* Face = LoadObject<USkeletalMesh>(nullptr, FaceMeshPath);
		if (!Face)
		{
			Report->SetStringField(TEXT("error"), TEXT("no face mesh (P2: Tools/bake_face.ps1)"));
			return 1;
		}
		TArray<FGroomEntry> Entries = FindGroomItems(ParamOr(Params, TEXT("Items"), TEXT("")), Errors);
		UE_LOGF(LogMwhWardrobeData, Display, "MWH grooms: %d wardrobe items", Entries.Num());

		// 1. the grooms (and their materials, cards, textures), the tiles, the textures the pipelines set
		TArray<FString> Roots;
		TMap<FString, FString> ColorPickers;
		for (const FGroomEntry& E : Entries)
		{
			Roots.AddUnique(PackageOf(E.SourceGroom));
			if (!E.Item->ThumbnailImage.IsNull())
			{
				Roots.AddUnique(E.Item->ThumbnailImage.ToSoftObjectPath().GetLongPackageName());
			}
			if (const UMetaHumanGroomPipeline* Pipeline = Cast<UMetaHumanGroomPipeline>(E.Item->GetPipeline()))
			{
				// the highlights mask the default pipeline sets on every instance it makes
				const UMetaHumanDefaultGroomPipeline* Default = Cast<UMetaHumanDefaultGroomPipeline>(Pipeline);
				if (Default && !Default->HighlightsMask.IsNull())
				{
					Roots.AddUnique(Default->HighlightsMask.ToSoftObjectPath().GetLongPackageName());
				}
				for (const FMetaHumanMaterialParameter& P : Pipeline->RuntimeMaterialParameters)
				{
					const FString* Picker = P.PropertyMetadata.Find(TEXT("ColorPickerTexture"));
					const FString* Id = P.PropertyMetadata.Find(TEXT("ColorPickerID"));
					if (Picker && Id && FPackageName::DoesPackageExist(*Picker))
					{
						Roots.AddUnique(*Picker);
						ColorPickers.Add(*Id, *Picker);
					}
				}
			}
		}
		if (!CopyClosure(Roots, Report, TEXT("grooms"), Errors))
		{
			Report->SetArrayField(TEXT("errors"), StrArray(Errors));
			return 1;
		}

		// 2. the groom heads the bindings transfer from: one LOD each
		TSharedRef<FJsonObject> Heads = MakeShared<FJsonObject>();
		TMap<USkeletalMesh*, USkeletalMesh*> HeadCopies;
		for (const FGroomEntry& E : Entries)
		{
			USkeletalMesh* Source = E.Shipped->GetSourceSkeletalMesh();
			if (Source && !HeadCopies.Contains(Source))
			{
				HeadCopies.Add(Source, StrippedSourceHead(Source, FMath::Max(0, E.Shipped->GetSourceMeshRequestedLOD()), Heads, Errors));
			}
		}
		Report->SetObjectField(TEXT("source_heads"), Heads);

		// 3. a binding per groom, beside the copied groom (its folder is its download unit), and the library item (the library is
		// added to: the grooms are prepared in batches, -Items)
		const FString LibraryPath = FString(WardrobeRoot) / TEXT("DA_MwhGroomLibrary");
		UMwhGroomLibrary* Library = LoadObject<UMwhGroomLibrary>(nullptr, *ObjectPath(LibraryPath));
		if (!Library)
		{
			Library = Cast<UMwhGroomLibrary>(MwhEditor::CreateAsset(UMwhGroomLibrary::StaticClass(), LibraryPath));
		}
		TMap<FString, int32> Tables;
		for (int32 Index = 0; Index < Library->ParamTables.Num(); ++Index)
		{
			Tables.Add(TableKey(Library->ParamTables[Index].Params), Index);
		}
		TArray<TSharedPtr<FJsonValue>> Items;
		int32 Built = 0;
		for (const FGroomEntry& E : Entries)
		{
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			const FString Name = E.Name();
			J->SetStringField(TEXT("name"), Name);
			J->SetStringField(TEXT("groom"), E.SourceGroom->GetName());
			J->SetStringField(TEXT("slot"), MwhWardrobe::SlotName(EMwhGroomSlot(E.Slot)));
			J->SetStringField(TEXT("wardrobe_item"), E.WardrobeItem);
			UGroomAsset* Groom = LoadCopy<UGroomAsset>(PackageOf(E.SourceGroom));
			USkeletalMesh* Source = E.Shipped->GetSourceSkeletalMesh() ? HeadCopies.FindRef(E.Shipped->GetSourceSkeletalMesh()) : nullptr;
			if (!Groom || (E.Shipped->GetSourceSkeletalMesh() && !Source))
			{
				Errors.Add(TEXT("no copied groom or groom head for ") + Name);
				Items.Add(MakeShared<FJsonValueObject>(J));
				continue;
			}
			// (the groom's own build first: the binding reads its strands)
			FAssetCompilingManager::Get().FinishCompilationForObjects({ Groom });
			const int32 Section = PreviewMatchingSection(E.Shipped, Face);
			const FString BindingPath = FPaths::GetPath(PackageOf(Groom)) / (Name + TEXT("_Binding"));
			const double Start = FPlatformTime::Seconds();
			UGroomBindingAsset* Binding = MakeBinding(BindingPath, E.Shipped, Groom, Source, Face, Section);
			const bool bValid = BuildBinding(Binding);
			const double BuildMs = (FPlatformTime::Seconds() - Start) * 1000.0;
			int64 Bytes = 0;
			FString Layout;
			const uint32 Hash = bValid ? BindingHash(Binding, Bytes, &Layout) : 0;
			J->SetStringField(TEXT("binding_layout"), Layout);
			J->SetBoolField(TEXT("binding_valid"), bValid);
			J->SetNumberField(TEXT("binding_ms"), BuildMs);
			J->SetNumberField(TEXT("binding_bytes"), double(Bytes));
			J->SetStringField(TEXT("binding_hash"), FString::Printf(TEXT("%08x"), Hash));
			J->SetNumberField(TEXT("matching_section"), Section);
			J->SetNumberField(TEXT("shipped_matching_section"), E.Shipped->GetMatchingSection());
			J->SetNumberField(TEXT("interpolation_points"), E.Shipped->GetNumInterpolationPoints());
			J->SetStringField(TEXT("source_mesh"), E.Shipped->GetSourceSkeletalMesh() ? E.Shipped->GetSourceSkeletalMesh()->GetName() : TEXT(""));
			if (!bValid || !MwhEditor::SaveAsset(Binding))
			{
				Errors.Add(TEXT("binding not built or not saved: ") + BindingPath);
			}
			else
			{
				++Built;
			}

			Library->Items.RemoveAll([&Name](const FMwhGroomItem& I) { return I.Name == Name; });
			FMwhGroomItem& Item = Library->Items.AddDefaulted_GetRef();
			Item.Name = Name;
			Item.DisplayName = E.Item->ThumbnailName.ToString();
			Item.Slot = EMwhGroomSlot(E.Slot);
			Item.Binding = Binding;
			if (!E.Item->ThumbnailImage.IsNull())
			{
				Item.Thumbnail = LoadCopy<UTexture2D>(E.Item->ThumbnailImage.ToSoftObjectPath().GetLongPackageName());
			}
			for (const FHairGroupInfoWithVisibility& Info : Groom->GetHairGroupsInfo())
			{
				Item.Curves += Info.NumCurves;
				Item.Points += Info.NumCurveVertices;
			}
			Item.bHasCards = !Groom->GetHairGroupsCards().IsEmpty();
			for (const FHairGroupsPhysics& Physics : Groom->GetHairGroupsPhysics())
			{
				Item.bSimulation |= Physics.SolverSettings.EnableSimulation;
			}
			// the pipeline: its runtime parameter table, and what it sets on the materials before any instance value (its
			// own properties that name a parameter of the groom's materials: the highlights mask and its root distance)
			if (const UMetaHumanGroomPipeline* Pipeline = Cast<UMetaHumanGroomPipeline>(E.Item->GetPipeline()))
			{
				FMwhParamTable Table;
				for (const FMetaHumanMaterialParameter& P : Pipeline->RuntimeMaterialParameters)
				{
					bool bOk = false;
					const FMwhMaterialParam Param = ConvertParam(P, bOk);
					if (bOk)
					{
						Table.Params.Add(Param);
					}
				}
				const FString Key = TableKey(Table.Params);
				if (const int32* Existing = Tables.Find(Key))
				{
					Item.ParamTable = *Existing;
				}
				else
				{
					Item.ParamTable = Library->ParamTables.Add(Table);
					Tables.Add(Key, Item.ParamTable);
				}
				// what the default pipeline sets on every instance it makes before the instance values (its
				// OverrideInitialMaterialValues): the highlights' root distance and mask
				if (const UMetaHumanDefaultGroomPipeline* Default = Cast<UMetaHumanDefaultGroomPipeline>(Pipeline))
				{
					FMwhParamValue Distance;
					Distance.Name = TEXT("HighlightsRootDistance");
					Distance.Scalar = Default->HighlightsRootDistance;
					Item.InitialValues.Add(Distance);
					if (const UTexture* Mask = Default->HighlightsMask.IsNull() ? nullptr : LoadCopy<UTexture>(Default->HighlightsMask.ToSoftObjectPath().GetLongPackageName()))
					{
						FMwhParamValue MaskValue;
						MaskValue.Name = TEXT("HighlightsMask");
						MaskValue.Texture = FSoftObjectPath(Mask);
						Item.InitialValues.Add(MaskValue);
					}
					// (the face's baked groom texture shows from GroomTextureMinLOD on, or from LOD0 in card mode for the
					// texture transitions: reported, not reproduced)
					J->SetNumberField(TEXT("highlights_root_distance"), Default->HighlightsRootDistance);
					J->SetStringField(TEXT("highlights_mask"), Default->HighlightsMask.ToString());
					J->SetStringField(TEXT("baked_groom_texture"), Default->BakedGroomTexture.ToString());
					J->SetStringField(TEXT("lod_transition"), StaticEnum<EHairLODTransition>()->GetNameStringByValue(int64(Default->LODTransition)));
					J->SetNumberField(TEXT("groom_texture_min_lod"), Default->GroomTextureMinLOD);
				}
				J->SetStringField(TEXT("pipeline"), Pipeline->GetClass()->GetPathName());
			}
			J->SetNumberField(TEXT("curves"), Item.Curves);
			J->SetNumberField(TEXT("points"), Item.Points);
			J->SetBoolField(TEXT("cards"), Item.bHasCards);
			J->SetBoolField(TEXT("simulation"), Item.bSimulation);
			J->SetNumberField(TEXT("param_table"), Item.ParamTable);
			J->SetNumberField(TEXT("initial_values"), Item.InitialValues.Num());
			Items.Add(MakeShared<FJsonValueObject>(J));
			UE_LOGF(LogMwhWardrobeData, Display, "MWH groom %ls slot=%ls binding=%d ms=%.0f bytes=%lld curves=%d points=%d", *Name,
				MwhWardrobe::SlotName(EMwhGroomSlot(E.Slot)), bValid ? 1 : 0, BuildMs, Bytes, Item.Curves, Item.Points);
		}
		// the panel's order: by slot, then by name
		Library->Items.Sort([](const FMwhGroomItem& A, const FMwhGroomItem& B) { return A.Slot != B.Slot ? A.Slot < B.Slot : A.Name < B.Name; });

		// the eyelash types' grooms (the Creator's wardrobe settings: a wardrobe item WI_<groom> per type) and the colour
		// pickers' images
		const UMetaHumanCharacterEditorWardrobeSettings* Settings = GetDefault<UMetaHumanCharacterEditorWardrobeSettings>();
		TArray<TSharedPtr<FJsonValue>> Lashes;
		for (const TPair<EMetaHumanCharacterEyelashesType, FSoftObjectPath>& Pair : Settings->EyelashesTypeToAssetPath)
		{
			const FString TypeName = StaticEnum<EMetaHumanCharacterEyelashesType>()->GetNameStringByValue(int64(Pair.Key));
			const int64 Ours = StaticEnum<EMwhEyelashesType>()->GetValueByNameString(TypeName);
			const FString Groom = FPackageName::GetShortName(Pair.Value.GetLongPackageName()).RightChop(3);
			if (Ours != INDEX_NONE && Library->Find(Groom))
			{
				Library->EyelashTypeToItem.Add(uint8(Ours), Groom);
				Lashes.Add(Str(TypeName + TEXT(" -> ") + Groom));
			}
		}
		Report->SetArrayField(TEXT("eyelash_types"), Lashes);
		for (const TPair<FString, FString>& Picker : ColorPickers)
		{
			if (UTexture2D* Copy = LoadCopy<UTexture2D>(Picker.Value))
			{
				Library->ColorPickerImages.Add(Picker.Key, Copy);
			}
		}
		if (!MwhEditor::SaveAsset(Library))
		{
			Errors.Add(TEXT("saving the groom library failed"));
		}
		Report->SetArrayField(TEXT("items"), Items);
		Report->SetNumberField(TEXT("bindings_built"), Built);
		Report->SetNumberField(TEXT("param_tables"), Library->ParamTables.Num());
		const TArray<FString> Outside = OutsideReferences({ FString(CopyRoot) + TEXT("Optional/Grooms"), FString(WardrobeRoot) });
		Report->SetArrayField(TEXT("outside_references"), StrArray(Outside));
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		return !Errors.IsEmpty() ? 1 : !Outside.IsEmpty() ? 2 : 0;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Outfits
	// ---------------------------------------------------------------------------------------------------------------

	/** A mesh description vertex of a LOD -> one of the cooked render vertices it became (they share its position) */
	TMap<int32, int32> ImportToRenderVertex(const USkeletalMesh* Mesh, int32 Lod)
	{
		TMap<int32, int32> Out;
		const FSkeletalMeshModel* Model = Mesh->GetImportedModel();
		if (!Model || !Model->LODModels.IsValidIndex(Lod))
		{
			return Out;
		}
		const TArray<int32>& Map = Model->LODModels[Lod].MeshToImportVertexMap;
		for (int32 Render = 0; Render < Map.Num(); ++Render)
		{
			if (!Out.Contains(Map[Render]))
			{
				Out.Add(Map[Render], Render);
			}
		}
		return Out;
	}

	/**
	 * The Creator's merged head-and-body mesh (its outfit resizing's target) made from the game's face and body meshes, and
	 * for each of its LOD0 vertices the face or body render vertex it comes from (UMwhOutfitSizeData's sample encoding)
	 */
	bool MergedVertexSources(USkeletalMesh* Face, USkeletalMesh* Body, TArray<int32>& OutSource, TArray<FVector3f>& OutPositions,
		MwhOutfitFit::FBodySurface& OutSurface, TArray<FName>& OutSurfaceBones, TSharedRef<FJsonObject>& Report, TArray<FString>& Errors)
	{
		UE::MetaHuman::FMergedMeshMapping Mapping;
		USkeletalMesh* Merged = FMetaHumanCharacterEditorBuild::MergeHeadAndBody_CreateTransient(Face, Body, GetTransientPackage(), ELodUpdateOption::LOD0Only, &Mapping);
		if (!Merged || !Merged->HasMeshDescription(0))
		{
			Errors.Add(TEXT("the head and body merge failed"));
			return false;
		}
		const FMeshDescription* Description = Merged->GetMeshDescription(0);
		const int32 NumMerged = Description->Vertices().GetArraySize();
		OutSource.Init(INDEX_NONE, NumMerged);
		OutPositions.SetNumZeroed(NumMerged);
		for (const FVertexID V : Description->Vertices().GetElementIDs())
		{
			OutPositions[V.GetValue()] = Description->GetVertexPosition(V);
		}
		// the merged mesh as the surface the runtime fit transfers skin weights from (its weights in the body skeleton's bones: the
		// merge has given each facial bone's weight to its nearest ancestor the body has)
		{
			FSkeletalMeshConstAttributes Attributes(*Description);
			const FSkinWeightsVertexAttributesConstRef Skin = Attributes.GetVertexSkinWeights();
			TArray<MwhOutfitFit::FWeights> Weights;
			Weights.SetNum(NumMerged);
			for (const FVertexID V : Description->Vertices().GetElementIDs())
			{
				for (const UE::AnimationCore::FBoneWeight W : Skin.Get(V))
				{
					Weights[V.GetValue()].Add({ int32(W.GetBoneIndex()), W.GetWeight() });
				}
			}
			TArray<uint32> Indices;
			for (const FTriangleID T : Description->Triangles().GetElementIDs())
			{
				for (const FVertexID V : Description->GetTriangleVertices(T))
				{
					Indices.Add(uint32(V.GetValue()));
				}
			}
			OutSurface.AddPart(OutPositions, Indices, Weights);
			OutSurface.Build();
			OutSurfaceBones.Reset();
			for (int32 Bone = 0; Bone < Merged->GetRefSkeleton().GetRawBoneNum(); ++Bone)
			{
				OutSurfaceBones.Add(Merged->GetRefSkeleton().GetBoneName(Bone));
			}
		}
		int32 Mapped = 0, Unmapped = 0;
		auto MapPart = [&](const UE::MetaHuman::FMergedMeshMapping::FVertexMap& PartMap, USkeletalMesh* Part, bool bFace)
		{
			for (int32 Lod = 0; Lod < PartMap.OriginalLODVertexMap.Num(); ++Lod)
			{
				const UE::MetaHuman::FMergedMeshMapping::FLODVertexMap& LodMap = PartMap.OriginalLODVertexMap[Lod];
				if (!LodMap.IsValid() || LodMap.MergedMeshLODIndex != 0)
				{
					continue;
				}
				const TMap<int32, int32> ToRender = ImportToRenderVertex(Part, Lod);
				for (int32 Original = 0; Original < LodMap.OriginalMeshToMergedMesh.Num(); ++Original)
				{
					const int32 MergedVertex = LodMap.OriginalMeshToMergedMesh[Original].GetValue();
					const int32* Render = ToRender.Find(Original);
					if (MergedVertex < 0 || MergedVertex >= NumMerged)
					{
						continue;
					}
					if (!Render)
					{
						++Unmapped;
						continue;
					}
					// the sample encoding: a face vertex carries its LOD in bits 26..29 (the merge takes the face's LOD1)
					OutSource[MergedVertex] = bFace ? (UMwhOutfitSizeData::FaceSampleBit | (Lod << 26) | *Render) : *Render;
					++Mapped;
				}
				Report->SetNumberField(bFace ? TEXT("merge_face_lod") : TEXT("merge_body_lod"), Lod);
			}
		};
		MapPart(Mapping.BodyVertexMap, Body, false);
		MapPart(Mapping.FaceVertexMap, Face, true);
		Report->SetNumberField(TEXT("merged_vertices"), NumMerged);
		Report->SetNumberField(TEXT("merged_mapped"), Mapped);
		Report->SetNumberField(TEXT("merged_unmapped"), Unmapped);
		return true;
	}

	/** A one-size copy of an outfit asset, exported as a skeletal mesh on the game's body skeleton */
	USkeletalMesh* ExportSize(UChaosOutfitAsset* Outfit, const FString& SizeName, const FString& MeshPath, USkeleton* Skeleton, TArray<FString>& Errors,
		TArray<TSharedRef<const FManagedArrayCollection>>& OutLods)
	{
		const UChaosOutfit* Source = Outfit->GetOutfit();
		if (!Source)
		{
			Errors.Add(TEXT("the outfit asset has no source outfit: ") + Outfit->GetPathName());
			return nullptr;
		}
		UChaosOutfit* Single = NewObject<UChaosOutfit>(GetTransientPackage());
		Single->Append(*Source, SizeName);
		UChaosOutfitAsset* SingleAsset = NewObject<UChaosOutfitAsset>(GetTransientPackage());
		SingleAsset->Build(Single);
		OutLods = static_cast<const UChaosClothAssetBase*>(SingleAsset)->GetCollections(0);
		USkeletalMesh* Mesh = Cast<USkeletalMesh>(MwhEditor::CreateAsset(USkeletalMesh::StaticClass(), MeshPath));
		if (!SingleAsset->ExportToSkeletalMesh(*Mesh))
		{
			Errors.Add(TEXT("exporting the size failed: ") + SizeName);
			return nullptr;
		}
		Mesh->PreEditChange(nullptr);
		Mesh->SetSkeleton(Skeleton);
		Mesh->SetPhysicsAsset(nullptr);
		Mesh->SetSupportLODStreaming(FPerPlatformBool(false));
		for (FSkeletalMaterial& Slot : Mesh->GetMaterials())
		{
			// the copies of its materials (P3's mapping)
			if (Slot.MaterialInterface && !IsGameSafe(PackageOf(Slot.MaterialInterface), GamePlugins))
			{
				Slot.MaterialInterface = LoadCopy<UMaterialInterface>(PackageOf(Slot.MaterialInterface));
			}
		}
		for (int32 Lod = 0; Lod < Mesh->GetLODNum(); ++Lod)
		{
			// a CPU copy of every LOD's vertex buffers in cooked builds (the fit writes them)
			Mesh->GetLODInfo(Lod)->bAllowCPUAccess = true;
		}
		Mesh->PostEditChange();
		FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
		return Mesh;
	}

	/**
	 * Every bone the runtime fit's skin weight transfer can give a section of a size's mesh, in that section's bone map. The
	 * Creator's resize graph builds the cloth's skeletal mesh after the transfer, so its sections skin with every bone the
	 * transferred weights use; the game keeps the cooked mesh and overrides its weights (SetSkinWeightOverride), and a section
	 * skins only with the bones of its cooked bone map: a bone it lacks gives its weight to its nearest ancestor (the collar's
	 * share of the neck bones went to the spine, and the collar did not follow the neck). So, per LOD and polygon group (a
	 * section), the bones the transfer from the archetype's merged head-and-body mesh gives the group's vertices (closest point,
	 * the 12 strongest: a margin for other bodies) that the group's own weights lack get a token weight (1 %) on one of its
	 * vertices: the one with at most 4 influences of its own where that bone's transferred weight is largest. And each LOD holds
	 * 12 influences per vertex (below). The runtime replaces every weight, so the tokens only show with
	 * mwh.Outfit.TransferWeights 0.
	 */
	void AddTransferBones(USkeletalMesh* Mesh, const MwhOutfitFit::FBodySurface& Surface, const TArray<FName>& SurfaceBones, TSharedRef<FJsonObject>& J,
		TArray<FString>& Errors)
	{
		const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
		TArray<int32> MeshBoneOf;
		for (const FName& Name : SurfaceBones)
		{
			MeshBoneOf.Add(Ref.FindRawBoneIndex(Name));
		}
		constexpr float Token = 0.01f;
		constexpr int32 TransferredInfluences = 12;
		TArray<TSharedPtr<FJsonValue>> Lods;
		bool bChanged = false;
		for (int32 Lod = 0; Lod < Mesh->GetLODNum(); ++Lod)
		{
			FMeshDescription* Description = Mesh->HasMeshDescription(Lod) ? Mesh->GetMeshDescription(Lod) : nullptr;
			if (!Description)
			{
				continue;
			}
			FSkeletalMeshAttributes Attributes(*Description);
			FSkinWeightsVertexAttributesRef Skin = Attributes.GetVertexSkinWeights();
			// each group's vertices
			TMap<int32, TArray<FVertexID>> GroupVertices;
			for (const FTriangleID T : Description->Triangles().GetElementIDs())
			{
				TArray<FVertexID>& Vertices = GroupVertices.FindOrAdd(Description->GetTrianglePolygonGroup(T).GetValue());
				for (const FVertexID V : Description->GetTriangleVertices(T))
				{
					Vertices.AddUnique(V);
				}
			}
			int32 Added = 0;
			TArray<FString> AddedNames;
			for (TPair<int32, TArray<FVertexID>>& Group : GroupVertices)
			{
				TSet<int32> Own;
				for (const FVertexID V : Group.Value)
				{
					for (const UE::AnimationCore::FBoneWeight W : Skin.Get(V))
					{
						Own.Add(W.GetBoneIndex());
					}
				}
				// per transferred bone the group lacks: the vertex (with few influences of its own) where it weighs most
				TMap<int32, TPair<FVertexID, float>> Best;
				for (const FVertexID V : Group.Value)
				{
					const FVector3f P = Description->GetVertexPosition(V);
					int32 Triangle;
					FVector3f Bary;
					if (!Surface.ClosestPoint(P, Triangle, Bary))
					{
						continue;
					}
					MwhOutfitFit::FWeights Transferred;
					Surface.WeightsAt(Triangle, Bary, TransferredInfluences, Transferred);
					const bool bRoom = Skin.Get(V).Num() <= 4;
					for (const TPair<int32, float>& W : Transferred)
					{
						const int32 Bone = MeshBoneOf.IsValidIndex(W.Key) ? MeshBoneOf[W.Key] : INDEX_NONE;
						if (Bone == INDEX_NONE || Own.Contains(Bone) || W.Value <= 0.f || !bRoom)
						{
							continue;
						}
						TPair<FVertexID, float>* Entry = Best.Find(Bone);
						if (!Entry || W.Value > Entry->Value)
						{
							Best.Add(Bone, { V, W.Value });
						}
					}
				}
				for (const TPair<int32, TPair<FVertexID, float>>& B : Best)
				{
					TArray<UE::AnimationCore::FBoneWeight> Weights;
					for (const UE::AnimationCore::FBoneWeight W : Skin.Get(B.Value.Key))
					{
						Weights.Add(UE::AnimationCore::FBoneWeight(W.GetBoneIndex(), W.GetWeight() * (1.f - Token)));
					}
					Weights.Add(UE::AnimationCore::FBoneWeight(FBoneIndexType(B.Key), Token));
					Skin.Set(B.Value.Key, Weights);
					++Added;
					AddedNames.AddUnique(Ref.GetBoneName(B.Key).ToString());
				}
			}
			// Room for every influence the fit gives a vertex. The resize graph transfers 8 influences, then relaxes them
			// (CorrectSkinWeights' SmoothSkinWeights keeps up to MAX_TOTAL_INFLUENCES, 12), and the Creator builds the cloth's
			// mesh from that; the game overrides this mesh's weights, and an override holds at most the LOD's vertex buffer's
			// influence count, which the build takes from the most influences any vertex of the LOD has (and on the web from
			// the platform's DefaultBoneInfluenceLimit, 8, unless the LOD sets its own). So one vertex of each LOD gets 12
			// influences (its own and token weights of the bones the transfer gives it, strongest first), and the LOD asks for
			// 12 on every platform.
			const int32 Room = MAX_TOTAL_INFLUENCES;
			int32 MostOwn = 0;
			for (const FVertexID V : Description->Vertices().GetElementIDs())
			{
				MostOwn = FMath::Max(MostOwn, Skin.Get(V).Num());
			}
			int32 RoomTokens = 0;
			if (MostOwn < Room)
			{
				FVertexID BestVertex(INDEX_NONE);
				TArray<int32> BestExtra;
				int32 BestCount = 0;
				for (const FVertexID V : Description->Vertices().GetElementIDs())
				{
					int32 Triangle;
					FVector3f Bary;
					if (!Surface.ClosestPoint(Description->GetVertexPosition(V), Triangle, Bary))
					{
						continue;
					}
					MwhOutfitFit::FWeights Transferred;
					Surface.WeightsAt(Triangle, Bary, 3 * MAX_TOTAL_INFLUENCES, Transferred);
					TSet<int32> Own;
					for (const UE::AnimationCore::FBoneWeight W : Skin.Get(V))
					{
						Own.Add(W.GetBoneIndex());
					}
					TArray<int32> Extra;
					for (const TPair<int32, float>& W : Transferred)
					{
						const int32 Bone = MeshBoneOf.IsValidIndex(W.Key) ? MeshBoneOf[W.Key] : INDEX_NONE;
						if (Bone != INDEX_NONE && W.Value > 0.f && !Own.Contains(Bone) && !Extra.Contains(Bone))
						{
							Extra.Add(Bone);
						}
					}
					Extra.SetNum(FMath::Min(Extra.Num(), FMath::Max(0, Room - Own.Num())));
					if (Own.Num() + Extra.Num() > BestCount)
					{
						BestVertex = V;
						BestExtra = MoveTemp(Extra);
						BestCount = Own.Num() + BestExtra.Num();
						if (BestCount >= Room)
						{
							break;
						}
					}
				}
				// (a garment whose own weights name few joints, over skin that has few: any other joint makes the room as well)
				for (int32 Bone = 0; BestVertex.GetValue() != INDEX_NONE && Bone < MeshBoneOf.Num() && BestCount < Room; ++Bone)
				{
					const int32 Free = MeshBoneOf[Bone];
					bool bNamed = Free == INDEX_NONE || BestExtra.Contains(Free);
					for (const UE::AnimationCore::FBoneWeight W : Skin.Get(BestVertex))
					{
						bNamed |= int32(W.GetBoneIndex()) == Free;
					}
					if (!bNamed)
					{
						BestExtra.Add(Free);
						++BestCount;
					}
				}
				if (BestVertex.GetValue() != INDEX_NONE && !BestExtra.IsEmpty())
				{
					// (1.5/255 each: above the build's weight threshold, and only seen with mwh.Outfit.TransferWeights 0)
					constexpr float RoomToken = 0.006f;
					TArray<UE::AnimationCore::FBoneWeight> Weights;
					for (const UE::AnimationCore::FBoneWeight W : Skin.Get(BestVertex))
					{
						Weights.Add(UE::AnimationCore::FBoneWeight(W.GetBoneIndex(), W.GetWeight() * (1.f - RoomToken * BestExtra.Num())));
					}
					for (const int32 Bone : BestExtra)
					{
						Weights.Add(UE::AnimationCore::FBoneWeight(FBoneIndexType(Bone), RoomToken));
					}
					Skin.Set(BestVertex, Weights);
					RoomTokens = BestExtra.Num();
					MostOwn = FMath::Max(MostOwn, Weights.Num());
				}
			}
			FSkeletalMeshLODInfo* LodInfo = Mesh->GetLODInfo(Lod);
			if (LodInfo && LodInfo->BuildSettings.BoneInfluenceLimit != Room)
			{
				LodInfo->BuildSettings.BoneInfluenceLimit = Room;
				bChanged = true;
			}
			if (Added > 0 || RoomTokens > 0)
			{
				Mesh->CommitMeshDescription(Lod);
				bChanged = true;
			}
			if (MostOwn < Room)
			{
				Errors.Add(FString::Printf(TEXT("%s LOD%d: no vertex can hold %d influences (at most %d)"), *Mesh->GetName(), Lod, Room, MostOwn));
			}
			TSharedRef<FJsonObject> L = MakeShared<FJsonObject>();
			L->SetNumberField(TEXT("lod"), Lod);
			L->SetNumberField(TEXT("tokens"), Added);
			L->SetNumberField(TEXT("room_tokens"), RoomTokens);
			L->SetNumberField(TEXT("most_influences"), MostOwn);
			L->SetStringField(TEXT("bones"), FString::Join(AddedNames, TEXT(" ")));
			Lods.Add(MakeShared<FJsonValueObject>(L));
			UE_LOGF(LogMwhWardrobeData, Display, "MWH outfit %ls LOD%d: %d transfer bones added to its sections (%ls)", *Mesh->GetName(), Lod, Added,
				*FString::Join(AddedNames, TEXT(" ")));
		}
		J->SetArrayField(TEXT("transfer_bones"), Lods);
		if (bChanged)
		{
			Mesh->PreEditChange(nullptr);
			Mesh->PostEditChange();
			FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
			if (!Mesh->GetResourceForRendering())
			{
				Errors.Add(TEXT("no render data after adding the transfer bones: ") + Mesh->GetName());
			}
		}
	}

	/**
	 * The cloth's skin weight relax selection per LOD (its weight map named by the "RenderVertices::RelaxSkinWeightsSelection"
	 * property, as the resize graph's GetSkinningSelection reads it) onto the exported mesh's render vertices, by position (the
	 * export keeps the cloth's positions; a position shared by several cloth vertices takes the largest value)
	 */
	void RelaxSelection(const TArray<TSharedRef<const FManagedArrayCollection>>& Cloth, const USkeletalMesh* Mesh, UMwhOutfitSizeData& Data,
		TSharedRef<FJsonObject>& J, TArray<FString>& Errors)
	{
		const FSkeletalMeshRenderData* RenderData = Mesh->GetResourceForRendering();
		TArray<TSharedPtr<FJsonValue>> Lods;
		Data.RelaxSelection.Reset();
		for (int32 Lod = 0; Lod < Cloth.Num() && RenderData && Lod < RenderData->LODRenderData.Num(); ++Lod)
		{
			const Chaos::Softs::FCollectionPropertyConstFacade Properties(Cloth[Lod]);
			TSharedRef<FJsonObject> L = MakeShared<FJsonObject>();
			// (the graph's other corrections read their maps the same way: none of them has one on this cloth)
			for (const TCHAR* Kind : { TEXT("Prune"), TEXT("Relax"), TEXT("Hammer"), TEXT("Clamp"), TEXT("Normalize") })
			{
				const FName Key(FString::Printf(TEXT("RenderVertices::%sSkinWeightsSelection"), Kind));
				L->SetStringField(Kind, Properties.IsValid() && Properties.GetKeyNameIndex(Key) != INDEX_NONE ? Properties.GetStringValue(Key) : FString());
			}
			const FString MapName = L->GetStringField(TEXT("Relax"));
			const TManagedArray<float>* Map = MapName.IsEmpty() ? nullptr : Cloth[Lod]->FindAttribute<float>(FName(MapName), FName(TEXT("RenderVertices")));
			const TManagedArray<FVector3f>* Positions = Cloth[Lod]->FindAttribute<FVector3f>(FName(TEXT("RenderPosition")), FName(TEXT("RenderVertices")));
			FMwhLodVertexBytes& Out = Data.RelaxSelection.AddDefaulted_GetRef();
			const FPositionVertexBuffer& MeshPositions = RenderData->LODRenderData[Lod].StaticVertexBuffers.PositionVertexBuffer;
			Out.Values.SetNumZeroed(MeshPositions.GetNumVertices());
			if (Map && Positions)
			{
				TMap<FVector3f, float> ByPosition;
				for (int32 V = 0; V < Positions->Num(); ++V)
				{
					float& Value = ByPosition.FindOrAdd((*Positions)[V], 0.f);
					Value = FMath::Max(Value, (*Map)[V]);
				}
				int32 Selected = 0, Unmatched = 0;
				for (uint32 V = 0; V < MeshPositions.GetNumVertices(); ++V)
				{
					const float* Value = ByPosition.Find(MeshPositions.VertexPosition(V));
					Unmatched += Value ? 0 : 1;
					// (only above 0 matters to the relaxation: a small value stays above 0)
					Out.Values[V] = Value && *Value > 0.f ? uint8(FMath::Clamp(FMath::CeilToInt32(*Value * 255.f), 1, 255)) : 0;
					Selected += Out.Values[V] > 0 ? 1 : 0;
				}
				L->SetNumberField(TEXT("selected"), Selected);
				L->SetNumberField(TEXT("unmatched"), Unmatched);
				if (Unmatched > 0)
				{
					Errors.Add(FString::Printf(TEXT("%s LOD%d: %d mesh vertices without a cloth vertex at their position"), *Mesh->GetName(), Lod, Unmatched));
				}
			}
			Lods.Add(MakeShared<FJsonValueObject>(L));
		}
		J->SetArrayField(TEXT("skin_weight_selections"), Lods);
	}

	int32 RunOutfits(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		TArray<FString> Errors;
		USkeletalMesh* Face = LoadObject<USkeletalMesh>(nullptr, FaceMeshPath);
		USkeletalMesh* Body = LoadObject<USkeletalMesh>(nullptr, BodyMeshPath);
		USkeleton* Skeleton = LoadObject<USkeleton>(nullptr, BodySkeletonPath);
		if (!Face || !Body || !Skeleton)
		{
			Report->SetStringField(TEXT("error"), TEXT("no face or body mesh (P2, P4)"));
			return 1;
		}
		const FString ItemPath = ParamOr(Params, TEXT("WardrobeItem"), TEXT("/MetaHumanCharacter/Optional/Clothing/WI_DefaultGarment"));
		UMetaHumanWardrobeItem* Item = LoadObject<UMetaHumanWardrobeItem>(nullptr, *ObjectPath(ItemPath));
		UChaosOutfitAsset* Outfit = Item ? Cast<UChaosOutfitAsset>(Item->PrincipalAsset.LoadSynchronous()) : nullptr;
		if (!Outfit)
		{
			Report->SetStringField(TEXT("error"), TEXT("no outfit asset behind ") + ItemPath);
			return 1;
		}
		const FString Name = FPackageName::GetShortName(ItemPath).RightChop(3); // WI_<name>
		const FString Folder = FString(WardrobeRoot) / TEXT("Outfits") / Name;
		if (UEditorAssetLibrary::DoesDirectoryExist(Folder))
		{
			UEditorAssetLibrary::DeleteDirectory(Folder);
		}
		Report->SetStringField(TEXT("outfit"), Outfit->GetPathName());

		// 1. the materials, textures and hidden-face maps the sizes use
		const UMetaHumanOutfitPipeline* Pipeline = Cast<UMetaHumanOutfitPipeline>(Item->GetPipeline());
		const UMetaHumanOutfitEditorPipeline* EditorPipeline = Pipeline ? Cast<UMetaHumanOutfitEditorPipeline>(Pipeline->GetEditorPipeline()) : nullptr;
		TArray<FString> Roots;
		for (const FSkeletalMaterial& Material : Outfit->GetMaterials())
		{
			if (Material.MaterialInterface)
			{
				Roots.AddUnique(PackageOf(Material.MaterialInterface));
			}
		}
		if (EditorPipeline)
		{
			for (const UTexture2D* Map : { EditorPipeline->BodyHiddenFaceMapTexture.Texture.Get(), EditorPipeline->HeadHiddenFaceMapTexture.Texture.Get() })
			{
				if (Map)
				{
					Roots.AddUnique(PackageOf(Map));
				}
			}
		}
		if (!Item->ThumbnailImage.IsNull())
		{
			Roots.AddUnique(Item->ThumbnailImage.ToSoftObjectPath().GetLongPackageName());
		}
		if (!CopyClosure(Roots, Report, TEXT("outfit"), Errors))
		{
			Report->SetArrayField(TEXT("errors"), StrArray(Errors));
			return 1;
		}

		// 2. the merged mesh's vertices -> the face's and body's render vertices
		TArray<int32> MergedSource;
		TArray<FVector3f> MergedPositions;
		MwhOutfitFit::FBodySurface MergedSurface;
		TArray<FName> MergedBones;
		if (!MergedVertexSources(Face, Body, MergedSource, MergedPositions, MergedSurface, MergedBones, Report, Errors))
		{
			Report->SetArrayField(TEXT("errors"), StrArray(Errors));
			return 1;
		}

		// 3. each size: its mesh, its RBF onto the live MetaHuman's vertices
		UMwhOutfit* Asset = Cast<UMwhOutfit>(MwhEditor::CreateAsset(UMwhOutfit::StaticClass(), Folder / (TEXT("DA_") + Name)));
		Asset->Name = Name;
		const UE::Chaos::OutfitAsset::FCollectionOutfitConstFacade Facade(Outfit->GetOutfitCollection());
		TArray<TSharedPtr<FJsonValue>> Sizes;
		for (int32 Size = 0; Facade.IsValid() && Size < Facade.GetNumBodySizes(); ++Size)
		{
			const FString SizeName = Facade.GetBodySizeName(Size);
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("name"), SizeName);
			const UE::Chaos::OutfitAsset::FCollectionOutfitConstFacade::FRBFInterpolationDataWrapper Rbf = Facade.GetBodySizeInterpolationData(Size);
			if (Rbf.SampleIndices.IsEmpty())
			{
				Errors.Add(TEXT("no interpolation data: ") + SizeName);
				continue;
			}
			const FString SizeFolder = Folder / SizeName;
			TArray<TSharedRef<const FManagedArrayCollection>> Cloth;
			USkeletalMesh* Mesh = ExportSize(Outfit, SizeName, SizeFolder / (TEXT("SKM_") + Name + TEXT("_") + SizeName), Skeleton, Errors, Cloth);
			if (Mesh)
			{
				AddTransferBones(Mesh, MergedSurface, MergedBones, J, Errors);
			}
			if (!Mesh || !MwhEditor::SaveAsset(Mesh))
			{
				Errors.Add(TEXT("no mesh for ") + SizeName);
				continue;
			}
			UMwhOutfitSizeData* Data = Cast<UMwhOutfitSizeData>(MwhEditor::CreateAsset(UMwhOutfitSizeData::StaticClass(), SizeFolder / (TEXT("DA_") + Name + TEXT("_") + SizeName)));
			Data->Mesh = Mesh;
			// (one body part: the combined head and body mesh)
			const TArray<int32>& Samples = Rbf.SampleIndices[0];
			int32 Missing = 0;
			double Offset = 0.0;
			float MaxOffset = 0.f;
			for (int32 Sample = 0; Sample < Samples.Num(); ++Sample)
			{
				const int32 Vertex = Samples[Sample];
				const int32 Source = MergedSource.IsValidIndex(Vertex) ? MergedSource[Vertex] : INDEX_NONE;
				Missing += Source == INDEX_NONE ? 1 : 0;
				Data->SampleVertices.Add(Source);
				// how far the size's source body is from the game's archetype at the sample (topology check: a wrong vertex
				// order lands samples tens of cm apart)
				if (MergedPositions.IsValidIndex(Vertex))
				{
					const float D = FVector3f::Distance(MergedPositions[Vertex], Rbf.SampleRestPositions[0][Sample]);
					Offset += D;
					MaxOffset = FMath::Max(MaxOffset, D);
				}
			}
			Data->SampleRestPositions = Rbf.SampleRestPositions[0];
			Data->Weights = Rbf.InterpolationWeights[0];
			// where the resize graph relaxes the transferred skin weights: the cloth's relax selection map, onto the mesh's vertices
			RelaxSelection(Cloth, Mesh, *Data, J, Errors);
			const int32 Entries = Samples.Num() + 4;
			if (Data->Weights.Num() != Entries * Entries || Missing > 0)
			{
				Errors.Add(FString::Printf(TEXT("%s: %d samples, %d weights, %d samples without a vertex"), *SizeName, Samples.Num(), Data->Weights.Num(), Missing));
			}
			MwhEditor::SaveAsset(Data);
			FMwhOutfitSize& Entry = Asset->Sizes.AddDefaulted_GetRef();
			Entry.Name = SizeName;
			Entry.Measurements = Facade.GetBodySizeMeasurements(Size);
			Entry.Data = Data;
			J->SetNumberField(TEXT("samples"), Samples.Num());
			J->SetNumberField(TEXT("samples_on_face"), Algo::CountIf(Data->SampleVertices, [](int32 S) { return S != INDEX_NONE && (S & UMwhOutfitSizeData::FaceSampleBit); }));
			J->SetNumberField(TEXT("samples_missing"), Missing);
			J->SetNumberField(TEXT("sample_offset_mean_cm"), Samples.IsEmpty() ? 0.0 : Offset / Samples.Num());
			J->SetNumberField(TEXT("sample_offset_max_cm"), MaxOffset);
			J->SetNumberField(TEXT("weights"), Data->Weights.Num());
			J->SetNumberField(TEXT("lods"), Mesh->GetLODNum());
			J->SetNumberField(TEXT("lod0_vertices"), Mesh->GetResourceForRendering() ? Mesh->GetResourceForRendering()->LODRenderData[0].GetNumVertices() : 0);
			J->SetNumberField(TEXT("bones"), Mesh->GetRefSkeleton().GetRawBoneNum());
			TSharedRef<FJsonObject> M = MakeShared<FJsonObject>();
			for (const TPair<FString, float>& Measure : Entry.Measurements)
			{
				M->SetNumberField(Measure.Key, Measure.Value);
			}
			J->SetObjectField(TEXT("measurements"), M);
			TArray<FString> Slots;
			for (const FSkeletalMaterial& Slot : Mesh->GetMaterials())
			{
				Slots.Add(Slot.MaterialSlotName.ToString() + TEXT(" -> ") + (Slot.MaterialInterface ? Slot.MaterialInterface->GetPathName() : FString(TEXT("none"))));
			}
			J->SetArrayField(TEXT("slots"), StrArray(Slots));
			Sizes.Add(MakeShared<FJsonValueObject>(J));
			UE_LOGF(LogMwhWardrobeData, Display, "MWH outfit %ls size %ls samples=%d missing=%d offset_mean=%.2f max=%.2f", *Name, *SizeName, Samples.Num(), Missing,
				Samples.IsEmpty() ? 0.0 : Offset / Samples.Num(), MaxOffset);
		}
		Report->SetArrayField(TEXT("sizes"), Sizes);

		// 4. the resize graph's skin weight relaxation, the face LOD its merged mesh takes, the hidden-face maps, the parameters
		const FString GraphPath = ParamOr(Params, TEXT("ResizeGraph"), TEXT("/ChaosOutfitAsset/ResizeOutfitTemplate"));
		if (const UDataflow* Graph = LoadObject<UDataflow>(nullptr, *ObjectPath(GraphPath)))
		{
			const FInstancedPropertyBag& V = Graph->Variables;
			auto Bool = [&V](const TCHAR* Name) { const TValueOrError<bool, EPropertyBagResult> R = V.GetValueBool(Name); return R.HasValue() && R.GetValue(); };
			const TValueOrError<int32, EPropertyBagResult> Iterations = V.GetValueInt32(TEXT("SmoothingIterations"));
			const TValueOrError<float, EPropertyBagResult> Factor = V.GetValueFloat(TEXT("SmoothingFactor"));
			Asset->RelaxIterations = Bool(TEXT("RelaxSkinWeights")) && Bool(TEXT("TransferSkinWeights")) && Iterations.HasValue() ? Iterations.GetValue() : 0;
			Asset->RelaxFactor = Factor.HasValue() ? Factor.GetValue() : 0.5f;
		}
		else
		{
			Errors.Add(TEXT("no resize graph at ") + GraphPath);
		}
		Report->SetNumberField(TEXT("relax_iterations"), Asset->RelaxIterations);
		Report->SetNumberField(TEXT("relax_factor"), Asset->RelaxFactor);
		Asset->MergedFaceLod = int32(Report->GetNumberField(TEXT("merge_face_lod")));
		if (EditorPipeline)
		{
			Asset->BodyHiddenFaces = EditorPipeline->BodyHiddenFaceMapTexture.Texture ? LoadCopy<UTexture2D>(PackageOf(EditorPipeline->BodyHiddenFaceMapTexture.Texture)) : nullptr;
			Asset->HeadHiddenFaces = EditorPipeline->HeadHiddenFaceMapTexture.Texture ? LoadCopy<UTexture2D>(PackageOf(EditorPipeline->HeadHiddenFaceMapTexture.Texture)) : nullptr;
			const UE::MetaHuman::GeometryRemoval::FHiddenFaceMapSettings& S = EditorPipeline->BodyHiddenFaceMapTexture.Texture
				? EditorPipeline->BodyHiddenFaceMapTexture.Settings : EditorPipeline->HeadHiddenFaceMapTexture.Settings;
			Asset->HiddenFaceSettings = FVector3f(S.MaxCullValue, S.MinKeepValue, S.MaxShrinkDistance);
			Report->SetStringField(TEXT("body_hidden_faces"), Asset->BodyHiddenFaces.ToString());
			Report->SetStringField(TEXT("head_hidden_faces"), Asset->HeadHiddenFaces.ToString());
		}
		if (Pipeline)
		{
			for (const FMetaHumanMaterialParameter& P : Pipeline->RuntimeMaterialParameters)
			{
				bool bOk = false;
				const FMwhMaterialParam Param = ConvertParam(P, bOk);
				if (bOk)
				{
					Asset->Params.Params.Add(Param);
				}
			}
			Report->SetNumberField(TEXT("params"), Asset->Params.Params.Num());
		}
		MwhEditor::SaveAsset(Asset);

		// 5. the library
		const FString LibraryPath = FString(WardrobeRoot) / TEXT("DA_MwhOutfitLibrary");
		UMwhOutfitLibrary* Library = LoadObject<UMwhOutfitLibrary>(nullptr, *ObjectPath(LibraryPath));
		if (!Library)
		{
			Library = Cast<UMwhOutfitLibrary>(MwhEditor::CreateAsset(UMwhOutfitLibrary::StaticClass(), LibraryPath));
		}
		// (only the Creator's own outfits: an outfit of another source has no resize data the Creator would fit it with)
		Library->Items.RemoveAll([&Name](const FMwhOutfitItem& I) { return I.Name == Name || I.Source != TEXT("Core Data"); });
		FMwhOutfitItem& Entry = Library->Items.AddDefaulted_GetRef();
		Entry.Name = Name;
		Entry.DisplayName = Item->ThumbnailName.IsEmpty() ? FName::NameToDisplayString(Name, false) : Item->ThumbnailName.ToString();
		Entry.Outfit = Asset;
		Entry.Source = TEXT("Core Data");
		if (!Item->ThumbnailImage.IsNull())
		{
			Entry.Thumbnail = LoadCopy<UTexture2D>(Item->ThumbnailImage.ToSoftObjectPath().GetLongPackageName());
		}
		MwhEditor::SaveAsset(Library);

		const TArray<FString> Outside = OutsideReferences({ Folder, FString(CopyRoot) + TEXT("Optional/Clothing") });
		Report->SetArrayField(TEXT("outside_references"), StrArray(Outside));
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		return !Errors.IsEmpty() ? 1 : !Outside.IsEmpty() ? 2 : 0;
	}
	// ---------------------------------------------------------------------------------------------------------------
	// LegacyGarments: the old web Creator's clothes (skeletal meshes made for one of its 18 body types) as outfit sizes
	// ---------------------------------------------------------------------------------------------------------------

	const TCHAR* LegacyRoot = TEXT("/Game/MetaWebHuman/Wardrobe/Legacy");
	/** The game's own garments (-Mode=OwnGarments) */
	const TCHAR* OwnRoot = TEXT("/Game/MetaWebHuman/Wardrobe/Own");

	FLinearColor ColorOf(const TSharedPtr<FJsonObject>& Vectors, const TCHAR* Name, const FLinearColor& Default)
	{
		const TArray<TSharedPtr<FJsonValue>>* A = nullptr;
		if (Vectors.IsValid() && Vectors->TryGetArrayField(Name, A) && A->Num() >= 3)
		{
			return FLinearColor(float((*A)[0]->AsNumber()), float((*A)[1]->AsNumber()), float((*A)[2]->AsNumber()), 1.f);
		}
		return Default;
	}

	/** The one material every legacy garment uses (the old masters' layered fabric, reduced to what the browser can afford): the garment's
	 *  mask (G: the second fabric's region, B: the accent's, A: the weave's detail), its occlusion and normal map, and the colours the
	 *  old Creator let the visitor pick (Color 1 and 2 blended by the weave, Color B and C in the regions) */
	UMaterial* MakeLegacyMaster(TArray<FString>& Errors)
	{
		const FString Path = FString(LegacyRoot) / TEXT("M_MwhLegacyGarment");
		UMaterial* M = Cast<UMaterial>(MwhEditor::CreateAsset(UMaterial::StaticClass(), Path));
		if (!M)
		{
			Errors.Add(TEXT("cannot create the garment material"));
			return nullptr;
		}
		M->TwoSided = true;
		M->SetShadingModel(MSM_DefaultLit);
		// (without the usage flag the game, which cannot ask the editor to add it, draws the engine's grey world-grid material on a skeletal mesh)
		M->SetMaterialUsage(MATUSAGE_SkeletalMesh);
		// (each texture parameter has a default of its sampler type: without one the material does not compile, and the game draws the engine's
		// grey checkered default material)
		auto Tex = [M](const TCHAR* Name, EMaterialSamplerType Type, int32 Y)
		{
			UMaterialExpressionTextureSampleParameter2D* E = Cast<UMaterialExpressionTextureSampleParameter2D>(
				UMaterialEditingLibrary::CreateMaterialExpression(M, UMaterialExpressionTextureSampleParameter2D::StaticClass(), -900, Y));
			E->ParameterName = Name;
			E->SamplerType = Type;
			const TCHAR* Default = Type == SAMPLERTYPE_Normal ? TEXT("/Engine/EngineMaterials/DefaultNormal.DefaultNormal")
				: Type == SAMPLERTYPE_Color ? TEXT("/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture")
				: TEXT("/Game/MetaWebHuman/Creator/Lookdev_UHM/Common/Textures/Placeholders/T_Flat_Black_M.T_Flat_Black_M");
			E->Texture = LoadObject<UTexture>(nullptr, Default);
			return E;
		};
		auto Vec = [M](const TCHAR* Name, const FLinearColor& Default, int32 Y)
		{
			UMaterialExpressionVectorParameter* E = Cast<UMaterialExpressionVectorParameter>(
				UMaterialEditingLibrary::CreateMaterialExpression(M, UMaterialExpressionVectorParameter::StaticClass(), -900, Y));
			E->ParameterName = Name;
			E->DefaultValue = Default;
			return E;
		};
		auto Scalar = [M](const TCHAR* Name, float Default, int32 Y)
		{
			UMaterialExpressionScalarParameter* E = Cast<UMaterialExpressionScalarParameter>(
				UMaterialEditingLibrary::CreateMaterialExpression(M, UMaterialExpressionScalarParameter::StaticClass(), -900, Y));
			E->ParameterName = Name;
			E->DefaultValue = Default;
			return E;
		};
		auto Lerp = [M](UMaterialExpression* A, const TCHAR* AOut, UMaterialExpression* B, const TCHAR* BOut, UMaterialExpression* Alpha, const TCHAR* AlphaOut, int32 X, int32 Y)
		{
			UMaterialExpression* L = UMaterialEditingLibrary::CreateMaterialExpression(M, UMaterialExpressionLinearInterpolate::StaticClass(), X, Y);
			UMaterialEditingLibrary::ConnectMaterialExpressions(A, AOut, L, TEXT("A"));
			UMaterialEditingLibrary::ConnectMaterialExpressions(B, BOut, L, TEXT("B"));
			UMaterialEditingLibrary::ConnectMaterialExpressions(Alpha, AlphaOut, L, TEXT("Alpha"));
			return L;
		};
		UMaterialExpressionTextureSampleParameter2D* Mask = Tex(TEXT("Mask"), SAMPLERTYPE_Masks, 0);
		UMaterialExpressionTextureSampleParameter2D* AO = Tex(TEXT("AO"), SAMPLERTYPE_Masks, 260);
		UMaterialExpressionTextureSampleParameter2D* Normal = Tex(TEXT("NormalMap"), SAMPLERTYPE_Normal, 520);
		UMaterialExpressionTextureSampleParameter2D* Diffuse = Tex(TEXT("Diffuse"), SAMPLERTYPE_Color, 780);
		UMaterialExpressionVectorParameter* C1 = Vec(TEXT("Color1"), FLinearColor(0.1f, 0.1f, 0.1f), 1040);
		UMaterialExpressionVectorParameter* C2 = Vec(TEXT("Color2"), FLinearColor(0.1f, 0.1f, 0.1f), 1200);
		UMaterialExpressionVectorParameter* CB = Vec(TEXT("ColorB"), FLinearColor(0.1f, 0.1f, 0.1f), 1360);
		UMaterialExpressionVectorParameter* CC = Vec(TEXT("ColorC"), FLinearColor(0.1f, 0.1f, 0.1f), 1520);
		UMaterialExpressionScalarParameter* Roughness = Scalar(TEXT("Roughness"), 0.8f, 1680);
		UMaterialExpressionScalarParameter* DiffuseAmount = Scalar(TEXT("DiffuseAmount"), 0.f, 1760);
		// the weave: the occlusion map's green (the cloth's fine detail, a light grey on flat cloth and darker in folds and seams) scaled and
		// clamped: Color 1 where the cloth is flat, Color 2 in its folds (the mask's alpha has blocks in it: it showed as squares)
		UMaterialExpression* Doubled = UMaterialEditingLibrary::CreateMaterialExpression(M, UMaterialExpressionMultiply::StaticClass(), -600, 0);
		UMaterialEditingLibrary::ConnectMaterialExpressions(AO, TEXT("G"), Doubled, TEXT("A"));
		Cast<UMaterialExpressionMultiply>(Doubled)->ConstB = 1.5f;
		UMaterialExpression* Weave = UMaterialEditingLibrary::CreateMaterialExpression(M, UMaterialExpressionSaturate::StaticClass(), -420, 0);
		UMaterialEditingLibrary::ConnectMaterialExpressions(Doubled, TEXT(""), Weave, TEXT(""));
		UMaterialExpression* BaseA = Lerp(C2, TEXT(""), C1, TEXT(""), Weave, TEXT(""), -240, 120);
		UMaterialExpression* BaseB = Lerp(BaseA, TEXT(""), CB, TEXT(""), Mask, TEXT("G"), -60, 120);
		UMaterialExpression* BaseC = Lerp(BaseB, TEXT(""), CC, TEXT(""), Mask, TEXT("B"), 120, 120);
		// (a garment that carries its colour in a texture, the jeans' denim, shows it)
		UMaterialExpression* Final = Lerp(BaseC, TEXT(""), Diffuse, TEXT("RGB"), DiffuseAmount, TEXT(""), 300, 120);
		UMaterialEditingLibrary::ConnectMaterialProperty(Final, TEXT(""), MP_BaseColor);
		UMaterialEditingLibrary::ConnectMaterialProperty(Roughness, TEXT(""), MP_Roughness);
		UMaterialEditingLibrary::ConnectMaterialProperty(Normal, TEXT("RGB"), MP_Normal);
		UMaterialEditingLibrary::ConnectMaterialProperty(AO, TEXT("R"), MP_AmbientOcclusion);
		UMaterialEditingLibrary::RecompileMaterial(M);
		MwhEditor::SaveAsset(M);
		return M;
	}

	/** A legacy texture at the browser's size and the fitting compression: Kind 0 mask (BC7: it carries an alpha), 1 occlusion (BC1 mask),
	 *  2 normal map, 3 colour */
	UTexture2D* LegacyTexture(TMap<FString, UTexture2D*>& Cache, const FString& SourcePackage, const FString& Dest, int32 Kind, TArray<FString>& Errors)
	{
		if (UTexture2D** Found = Cache.Find(Dest))
		{
			return *Found;
		}
		if (UTexture2D* Existing = LoadObject<UTexture2D>(nullptr, *ObjectPath(Dest)))
		{
			// (a run before made it: its settings are the ones below)
			Cache.Add(Dest, Existing);
			return Existing;
		}
		UTexture2D* Source = LoadObject<UTexture2D>(nullptr, *ObjectPath(SourcePackage));
		if (!Source)
		{
			Errors.Add(TEXT("no texture ") + SourcePackage);
			return nullptr;
		}
		UTexture2D* T = Cast<UTexture2D>(UEditorAssetLibrary::DuplicateAsset(SourcePackage, Dest));
		if (!T)
		{
			Errors.Add(TEXT("cannot copy the texture ") + SourcePackage);
			return nullptr;
		}
		T->Modify();
		T->PreEditChange(nullptr);
		T->MaxTextureSize = 2048;
		T->NeverStream = true;
		T->VirtualTextureStreaming = false;
		T->MipGenSettings = TMGS_FromTextureGroup;
		T->SRGB = Kind == 3;
		T->CompressionSettings = Kind <= 1 ? TC_Masks : Kind == 2 ? TC_Normalmap : TC_Default;
		T->LODGroup = Kind == 2 ? TEXTUREGROUP_WorldNormalMap : TEXTUREGROUP_World;
		T->PostEditChange();
		MwhEditor::SaveAsset(T);
		Cache.Add(Dest, T);
		return T;
	}

	/**
	 * What a garment's materials draw from outside its own folder goes into its PrefetchFolders by name, and into those of every set that wears it: the tiled textures in
	 * Legacy/Shared (only its own, not the folder's) and the master. The browser's worker matches package names and knows no dependencies: without this the engine read them piece
	 * by piece after the prefetch, and the loading sign did not count them. A garment baked again has lost them (RunLegacyGarments), as it has lost its fabric: LegacyLook follows
	 */
	void NameSharedTextures(const TArray<FAssetData>& Assets, const FString& SharedFolder, TArray<FString>& Lines, TArray<FString>& Errors)
	{
		TMap<FString, TArray<FString>> Drawn; // a garment's Materials folder -> packages
		for (const FAssetData& Asset : Assets)
		{
			const UMaterialInstanceConstant* MI = Asset.AssetClassPath.GetAssetName() == TEXT("MaterialInstanceConstant") ? Cast<UMaterialInstanceConstant>(Asset.GetAsset()) : nullptr;
			if (!MI || !MI->Parent)
			{
				continue;
			}
			TArray<FString>& Packages = Drawn.FindOrAdd(FPackageName::GetLongPackagePath(Asset.PackageName.ToString()));
			Packages.AddUnique(MI->Parent->GetOutermost()->GetName());
			for (const FTextureParameterValue& V : MI->TextureParameterValues)
			{
				const FString Package = V.ParameterValue ? V.ParameterValue->GetOutermost()->GetName() : FString();
				if (FPackageName::GetLongPackagePath(Package) == SharedFolder)
				{
					Packages.AddUnique(Package);
				}
			}
		}
		for (const FAssetData& Asset : Assets)
		{
			UMwhOutfit* Outfit = Asset.AssetClassPath.GetAssetName() == UMwhOutfit::StaticClass()->GetFName() ? Cast<UMwhOutfit>(Asset.GetAsset()) : nullptr;
			if (!Outfit)
			{
				continue;
			}
			TArray<FString> Folders = Outfit->PrefetchFolders.FilterByPredicate([](const FString& F) { return F.EndsWith(TEXT("/Materials")); });
			TArray<FString> Packages;
			for (const FString& Folder : Folders)
			{
				for (const FString& Package : Drawn.FindRef(Folder))
				{
					Packages.AddUnique(Package);
				}
			}
			Packages.Sort();
			Folders.Append(Packages);
			Lines.Add(FString::Printf(TEXT("%s: %s"), *Outfit->GetName(), *FString::Join(Folders, TEXT(" "))));
			if (Folders != Outfit->PrefetchFolders)
			{
				Outfit->Modify();
				Outfit->PrefetchFolders = Folders;
				if (!MwhEditor::SaveAsset(Outfit))
				{
					Errors.Add(TEXT("cannot save ") + Outfit->GetPathName());
				}
			}
		}
	}

	/**
	 * -Mode=LegacyLook -Jobs=<the LegacyGarments job file> [-Only=<garment,...>] [-TileSize=1024] [-StitchSize=4096] [-LargeMapSize=4096] [-Sizes=1]: the legacy garments drawn as Epic's own materials draw them: those of
	 * M_fabric_simpler (and its fuzz option) take M_MwhLegacyFabric, the Jeans' take M_MwhLegacyJeans (MwhLegacyFabric.cpp), with the switches, numbers and textures of Epic's own
	 * instance, which is read as an asset (so the masters' default textures count too). The tiled textures go to Legacy/Shared; those nothing uses any more are deleted from there.
	 * The colour parameters keep their names. Every number and texture of every instance is in the report ("values"), and what each garment's fetch names ("prefetch").
	 * -SizesOf=<folder,...>: nothing is made, only what the textures below these folders weigh is reported
	 */
	int32 RunLegacyLook(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString SizesOf = ParamOr(Params, TEXT("SizesOf"), TEXT(""));
		if (!SizesOf.IsEmpty())
		{
			TArray<TSharedPtr<FJsonValue>> Sizes;
			TArray<FString> Folders;
			SizesOf.ParseIntoArray(Folders, TEXT(","));
			for (const FString& Folder : Folders)
			{
				for (const FString& Path : UEditorAssetLibrary::ListAssets(Folder, /*bRecursive*/ true))
				{
					if (UTexture2D* T = LoadObject<UTexture2D>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_Quiet))
					{
						int64 Raw = 0;
						const int64 Packed = MwhLegacyFabric::PackedSize(T, Raw);
						Sizes.Add(Str(FString::Printf(TEXT("%s||%s|%lld|%lld"), *FPackageName::GetLongPackagePath(Path), *T->GetName(), Raw, Packed)));
					}
				}
			}
			Report->SetArrayField(TEXT("sizes"), Sizes);
			return 0;
		}
		const TSharedPtr<FJsonObject> Jobs = MwhEditor::ReadJson(ParamOr(Params, TEXT("Jobs"), TEXT("")));
		if (!Jobs.IsValid())
		{
			Report->SetStringField(TEXT("error"), TEXT("needs -Jobs=<garment_jobs.json>"));
			return 1;
		}
		TArray<FString> Only;
		ParamOr(Params, TEXT("Only"), TEXT("")).ParseIntoArray(Only, TEXT(","));
		MwhLegacyFabric::FContext Context;
		Context.SharedFolder = FString(LegacyRoot) / TEXT("Shared");
		Context.TileSize = FCString::Atoi(*ParamOr(Params, TEXT("TileSize"), TEXT("1024")));
		Context.StitchSize = FCString::Atoi(*ParamOr(Params, TEXT("StitchSize"), TEXT("4096")));
		Context.LargeMapSize = FCString::Atoi(*ParamOr(Params, TEXT("LargeMapSize"), TEXT("4096")));
		UMaterial* Fabric = MwhLegacyFabric::MakeMaster(FString(LegacyRoot) / TEXT("M_MwhLegacyFabric"), false, Context.Errors);
		UMaterial* Jeans = MwhLegacyFabric::MakeMaster(FString(LegacyRoot) / TEXT("M_MwhLegacyJeans"), true, Context.Errors);
		TArray<FAssetData> Assets;
		FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().GetAssetsByPath(FName(LegacyRoot), Assets, /*bRecursive*/ true);
		for (const FAssetData& Asset : Assets)
		{
			const FString Name = Asset.AssetName.ToString();
			if (!Fabric || !Jeans || !Name.StartsWith(TEXT("MI_")) || Asset.AssetClassPath.GetAssetName() != TEXT("MaterialInstanceConstant"))
			{
				continue;
			}
			// MI_<Garment>_<the legacy material's name>
			const FString Folder = FPaths::GetPath(Asset.PackageName.ToString());
			const FString Garment = FPaths::GetPathLeaf(FPaths::GetPath(Folder));
			if (!Only.IsEmpty() && !Only.Contains(Garment))
			{
				continue;
			}
			const FString LegacyName = Name.Mid(3 + Garment.Len() + 1);
			FString LegacyPath;
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Entry : Jobs->GetObjectField(TEXT("materials"))->Values)
			{
				if (FPaths::GetBaseFilename(FString(Entry.Key)) == LegacyName)
				{
					LegacyPath = FString(Entry.Key);
				}
			}
			UMaterialInterface* Epic = LegacyPath.IsEmpty() ? nullptr : LoadObject<UMaterialInterface>(nullptr, *ObjectPath(LegacyPath));
			UMaterialInstanceConstant* MI = Cast<UMaterialInstanceConstant>(Asset.GetAsset());
			const FString Root = Epic && Epic->GetMaterial() ? Epic->GetMaterial()->GetName() : FString();
			const bool bFabric = Root.StartsWith(TEXT("M_fabric_simpler")), bJeans = Root == TEXT("M_jeans_nrm_custom_master");
			if (!MI || (!bFabric && !bJeans))
			{
				Context.Lines.Add(Name + TEXT(": kept (") + (Root.IsEmpty() ? FString(TEXT("no material of Epic's")) : Root) + TEXT(")"));
				continue;
			}
			Context.Lines.Add(Name + TEXT(": ") + Root);
			MI->Modify();
			MI->SetParentEditorOnly(bFabric ? Fabric : Jeans);
			bFabric ? MwhLegacyFabric::SetFabric(MI, Epic, Folder, Context) : MwhLegacyFabric::SetJeans(MI, Epic, Folder, Context);
			UMaterialEditingLibrary::UpdateMaterialInstance(MI);
			MwhEditor::SaveAsset(MI);
		}
		if (Only.IsEmpty() && Context.Errors.IsEmpty())
		{
			for (const FAssetData& Asset : Assets)
			{
				if (FPaths::GetPath(Asset.PackageName.ToString()) == Context.SharedFolder && !Context.UsedShared.Contains(Asset.AssetName.ToString()))
				{
					// (a garment made elsewhere may use it too)
					const TArray<FString> Users = UEditorAssetLibrary::FindPackageReferencersForAsset(Asset.PackageName.ToString(), /*bLoadAssetsToConfirm*/ true);
					Context.Lines.Add(Users.IsEmpty() ? FString::Printf(TEXT("  unused, deleted: %s %d"), *Asset.AssetName.ToString(), UEditorAssetLibrary::DeleteAsset(Asset.PackageName.ToString()) ? 1 : 0)
						: FString::Printf(TEXT("  kept for %s: %s"), *Users[0], *Asset.AssetName.ToString()));
				}
			}
		}
		TArray<FString> Prefetch, Values;
		NameSharedTextures(Assets, Context.SharedFolder, Prefetch, Context.Errors);
		for (const FAssetData& Asset : Assets)
		{
			const UMaterialInstanceConstant* MI = Asset.AssetClassPath.GetAssetName() == TEXT("MaterialInstanceConstant") ? Cast<UMaterialInstanceConstant>(Asset.GetAsset()) : nullptr;
			if (!MI)
			{
				continue;
			}
			for (const FScalarParameterValue& V : MI->ScalarParameterValues)
			{
				Values.Add(FString::Printf(TEXT("%s|%s|%g"), *MI->GetName(), *V.ParameterInfo.Name.ToString(), V.ParameterValue));
			}
			for (const FTextureParameterValue& V : MI->TextureParameterValues)
			{
				Values.Add(FString::Printf(TEXT("%s|%s|%s"), *MI->GetName(), *V.ParameterInfo.Name.ToString(), V.ParameterValue ? *V.ParameterValue->GetOutermost()->GetName() : TEXT("none")));
			}
		}
		Values.Sort();
		Report->SetArrayField(TEXT("prefetch"), StrArray(Prefetch));
		Report->SetArrayField(TEXT("values"), StrArray(Values));
		if (ParamOr(Params, TEXT("Sizes"), TEXT("0")) == TEXT("1"))
		{
			// what each garment's textures weigh: GPU bytes, and packed as a download
			TArray<TSharedPtr<FJsonValue>> Sizes;
			for (const FAssetData& Asset : Assets)
			{
				const UMaterialInstanceConstant* MI = Asset.AssetClassPath.GetAssetName() == TEXT("MaterialInstanceConstant") ? Cast<UMaterialInstanceConstant>(Asset.GetAsset()) : nullptr;
				for (int32 I = 0; MI && I < MI->TextureParameterValues.Num(); ++I)
				{
					if (UTexture2D* T = Cast<UTexture2D>(MI->TextureParameterValues[I].ParameterValue))
					{
						int64 Raw = 0;
						const int64 Packed = MwhLegacyFabric::PackedSize(T, Raw);
						Sizes.Add(Str(FString::Printf(TEXT("%s|%s|%s|%lld|%lld"), *MI->GetName(), *MI->TextureParameterValues[I].ParameterInfo.Name.ToString(), *T->GetName(), Raw, Packed)));
					}
				}
			}
			Report->SetArrayField(TEXT("sizes"), Sizes);
		}
		Report->SetArrayField(TEXT("instances"), StrArray(Context.Lines));
		Report->SetArrayField(TEXT("errors"), StrArray(Context.Errors));
		return Context.Errors.IsEmpty() ? 0 : 1;
	}

	/** A dump of a fixed body type (mwh.meshdump bt_<type>): What is pos (float3 per LOD0 render vertex), uv (float2) or idx (uint32 per index) */
	template <typename T>
	bool LoadBodyDumpArray(const FString& Dir, const FString& Type, const TCHAR* What, TArray<T>& Out)
	{
		TArray<uint8> Bytes;
		if (!FFileHelper::LoadFileToArray(Bytes, *(Dir / FString::Printf(TEXT("bt_%s_body_%s.bin"), *Type, What))) || Bytes.Num() % sizeof(T) != 0)
		{
			return false;
		}
		Out.SetNumUninitialized(Bytes.Num() / sizeof(T));
		FMemory::Memcpy(Out.GetData(), Bytes.GetData(), Bytes.Num());
		return true;
	}

	/** Farthest point sampling: Count indices of Candidates (ties: the lower index), the first the one nearest Points[0] */
	TArray<int32> FarthestPoints(TConstArrayView<FVector3f> Points, TConstArrayView<int32> Candidates, int32 Count)
	{
		TArray<int32> Out;
		if (Candidates.IsEmpty())
		{
			return Out;
		}
		TArray<float> Nearest;
		Nearest.Init(TNumericLimits<float>::Max(), Candidates.Num());
		int32 Pick = 0;
		for (int32 N = 0; N < Count && N < Candidates.Num(); ++N)
		{
			Out.Add(Candidates[Pick]);
			const FVector3f P = Points[Candidates[Pick]];
			float Best = -1.f;
			int32 BestIndex = 0;
			for (int32 I = 0; I < Candidates.Num(); ++I)
			{
				Nearest[I] = FMath::Min(Nearest[I], FVector3f::DistSquared(Points[Candidates[I]], P));
				if (Nearest[I] > Best)
				{
					Best = Nearest[I];
					BestIndex = I;
				}
			}
			Pick = BestIndex;
		}
		return Out;
	}

	/** The RBF a legacy garment is resized with: samples of the body type it was made for (FPS over the vertices near the garment, and a few
	 *  far ones that hold the affine part), the kernel sqrt(|p - s|^2 + 1) and its inverted system, as FRBFInterpolation stores it */
	bool MakeRbf(const TArray<FVector3f>& Body, TConstArrayView<FVector3f> Garment, int32 Near, int32 Far, UMwhOutfitSizeData& Data, TSharedRef<FJsonObject>& J)
	{
		// the body vertices within 10 cm of a garment vertex (a grid of the garment's vertices, 10 cm cells)
		constexpr float Reach = 10.f;
		TMap<FIntVector, TArray<int32>> Grid;
		for (int32 V = 0; V < Garment.Num(); ++V)
		{
			Grid.FindOrAdd(FIntVector(FMath::FloorToInt(Garment[V].X / Reach), FMath::FloorToInt(Garment[V].Y / Reach), FMath::FloorToInt(Garment[V].Z / Reach))).Add(V);
		}
		TArray<int32> NearCandidates, FarCandidates;
		for (int32 B = 0; B < Body.Num(); ++B)
		{
			const FIntVector Cell(FMath::FloorToInt(Body[B].X / Reach), FMath::FloorToInt(Body[B].Y / Reach), FMath::FloorToInt(Body[B].Z / Reach));
			bool bNear = false;
			for (int32 Dx = -1; Dx <= 1 && !bNear; ++Dx)
			{
				for (int32 Dy = -1; Dy <= 1 && !bNear; ++Dy)
				{
					for (int32 Dz = -1; Dz <= 1 && !bNear; ++Dz)
					{
						if (const TArray<int32>* Cell3 = Grid.Find(FIntVector(Cell.X + Dx, Cell.Y + Dy, Cell.Z + Dz)))
						{
							for (const int32 V : *Cell3)
							{
								if (FVector3f::DistSquared(Garment[V], Body[B]) < Reach * Reach)
								{
									bNear = true;
									break;
								}
							}
						}
					}
				}
			}
			(bNear ? NearCandidates : FarCandidates).Add(B);
		}
		TArray<int32> Samples = FarthestPoints(Body, NearCandidates, Near);
		Samples.Append(FarthestPoints(Body, FarCandidates, Far));
		const int32 N = Samples.Num();
		if (N < 16)
		{
			return false;
		}
		const int32 E = N + 4;
		TArray<double> M;
		M.SetNumZeroed(int64(E) * E);
		for (int32 I = 0; I < N; ++I)
		{
			const FVector3f& A = Body[Samples[I]];
			for (int32 K = 0; K < N; ++K)
			{
				M[int64(I) * E + K] = FMath::Sqrt(double(FVector3f::DistSquared(A, Body[Samples[K]])) + 1.0);
			}
			const double Affine[4] = { 1.0, A.X, A.Y, A.Z };
			for (int32 K = 0; K < 4; ++K)
			{
				M[int64(I) * E + N + K] = Affine[K];
				M[int64(N + K) * E + I] = Affine[K];
			}
		}
		// the inverse by Gauss-Jordan with partial pivoting (double)
		TArray<double> Inv;
		Inv.SetNumZeroed(int64(E) * E);
		for (int32 I = 0; I < E; ++I)
		{
			Inv[int64(I) * E + I] = 1.0;
		}
		for (int32 Col = 0; Col < E; ++Col)
		{
			int32 Pivot = Col;
			for (int32 R = Col + 1; R < E; ++R)
			{
				if (FMath::Abs(M[int64(R) * E + Col]) > FMath::Abs(M[int64(Pivot) * E + Col]))
				{
					Pivot = R;
				}
			}
			if (FMath::Abs(M[int64(Pivot) * E + Col]) < 1e-12)
			{
				return false;
			}
			if (Pivot != Col)
			{
				for (int32 K = 0; K < E; ++K)
				{
					Swap(M[int64(Pivot) * E + K], M[int64(Col) * E + K]);
					Swap(Inv[int64(Pivot) * E + K], Inv[int64(Col) * E + K]);
				}
			}
			const double Scale = 1.0 / M[int64(Col) * E + Col];
			for (int32 K = 0; K < E; ++K)
			{
				M[int64(Col) * E + K] *= Scale;
				Inv[int64(Col) * E + K] *= Scale;
			}
			for (int32 R = 0; R < E; ++R)
			{
				const double F = M[int64(R) * E + Col];
				if (R == Col || F == 0.0)
				{
					continue;
				}
				for (int32 K = 0; K < E; ++K)
				{
					M[int64(R) * E + K] -= F * M[int64(Col) * E + K];
					Inv[int64(R) * E + K] -= F * Inv[int64(Col) * E + K];
				}
			}
		}
		Data.SampleVertices = Samples;
		Data.SampleRestPositions.Reset();
		for (const int32 S : Samples)
		{
			Data.SampleRestPositions.Add(Body[S]);
		}
		Data.Weights.SetNumUninitialized(int64(E) * E);
		for (int64 I = 0; I < int64(E) * E; ++I)
		{
			Data.Weights[I] = float(Inv[I]);
		}
		J->SetNumberField(TEXT("rbf_near_candidates"), NearCandidates.Num());
		J->SetNumberField(TEXT("rbf_samples"), N);
		return true;
	}

	struct FLegacyPart
	{
		FString Type;     // top, bottom, shoes
		FString Garment;
		FString Mesh;     // package of the legacy skeletal mesh
		/** Our material instance per slot of the legacy mesh */
		TArray<UMaterialInterface*> Materials;
	};

	/** The legacy bones as indices in our skeleton: by name, a bone ours lacks (the garment's own helpers) takes the nearest ancestor ours has */
	TArray<int32> LegacyBoneMap(const FReferenceSkeleton& Legacy, const FReferenceSkeleton& Ours)
	{
		TArray<int32> Map;
		for (int32 Bone = 0; Bone < Legacy.GetRawBoneNum(); ++Bone)
		{
			int32 Walk = Bone;
			int32 Found = INDEX_NONE;
			while (Walk != INDEX_NONE && Found == INDEX_NONE)
			{
				Found = Ours.FindRawBoneIndex(Legacy.GetBoneName(Walk));
				Walk = Legacy.GetParentIndex(Walk);
			}
			Map.Add(Found == INDEX_NONE ? 0 : Found);
		}
		return Map;
	}

	/** A LOD built with every triangle it has. (A LOD added with AddLODInfo() comes with a reduction to half its triangles) */
	void BuildWhole(FSkeletalMeshLODInfo& Info)
	{
		Info.ReductionSettings.TerminationCriterion = SMTC_NumOfTriangles;
		Info.ReductionSettings.NumOfTrianglesPercentage = 1.f;
		Info.ReductionSettings.NumOfVertPercentage = 1.f;
		Info.ReductionSettings.MaxDeviationPercentage = 0.f;
		Info.bHasBeenSimplified = false;
	}

	/**
	 * One skeletal mesh on the game's body skeleton from legacy garment meshes (one part: a garment; several: a legacy preset's set as one
	 * mesh): their LODs (as many as every part has) rebuilt as mesh descriptions from the sources' render sections, vertex for vertex (a
	 * vertex a UV seam splits stays split), the skin weights re-indexed to our bones, one material slot per source slot.
	 */
	USkeletalMesh* BuildLegacyMesh(const TArray<FLegacyPart>& Parts, const FReferenceSkeleton& Ours, USkeleton* Skeleton, const FString& Path, TArray<FVector3f>& OutLod0Positions,
		TSharedRef<FJsonObject>& J, TArray<FString>& Errors)
	{
		TArray<USkeletalMesh*> Sources;
		int32 Lods = 99;
		for (const FLegacyPart& Part : Parts)
		{
			USkeletalMesh* S = LoadObject<USkeletalMesh>(nullptr, *ObjectPath(Part.Mesh));
			if (!S || !S->GetImportedModel())
			{
				Errors.Add(TEXT("no source mesh ") + Part.Mesh);
				return nullptr;
			}
			Sources.Add(S);
			Lods = FMath::Min(Lods, S->GetImportedModel()->LODModels.Num());
		}
		USkeletalMesh* Mesh = Cast<USkeletalMesh>(MwhEditor::CreateAsset(USkeletalMesh::StaticClass(), Path));
		Mesh->PreEditChange(nullptr);
		Mesh->SetRefSkeleton(Ours);
		Mesh->CalculateInvRefMatrices();
		Mesh->SetSkeleton(Skeleton);
		Mesh->SetPhysicsAsset(nullptr);
		FBoxSphereBounds Bounds(ForceInit);
		for (int32 P = 0; P < Sources.Num(); ++P)
		{
			Bounds = P == 0 ? Sources[P]->GetImportedBounds() : Bounds + Sources[P]->GetImportedBounds();
		}
		Mesh->SetImportedBounds(Bounds);
		TArray<FSkeletalMaterial> Materials;
		TArray<TArray<int32>> SlotOf; // per part: the new slot of each legacy slot
		for (int32 P = 0; P < Sources.Num(); ++P)
		{
			SlotOf.AddDefaulted();
			for (int32 Slot = 0; Slot < Sources[P]->GetMaterials().Num(); ++Slot)
			{
				SlotOf[P].Add(Materials.Num());
				UMaterialInterface* MI = Parts[P].Materials.IsValidIndex(Slot) ? Parts[P].Materials[Slot] : nullptr;
				if (!MI)
				{
					// (a legacy slot without a material, the hoodie's drawstrings: the part's first)
					for (UMaterialInterface* Other : Parts[P].Materials)
					{
						if (Other)
						{
							MI = Other;
							break;
						}
					}
				}
				// (a name of its own for each slot, imported name too: the mesh build joins the sections that share one, and a set drew all its
				// garments with its first one's material)
				const FName SlotName(*FString::Printf(TEXT("garment_%d"), Materials.Num()));
				FSkeletalMaterial Entry(MI, SlotName);
				Entry.MaterialSlotName = SlotName;
				Entry.ImportedMaterialSlotName = SlotName;
				Materials.Add(Entry);
			}
		}
		Mesh->SetMaterials(Materials);
		TArray<TArray<int32>> BoneMaps;
		for (USkeletalMesh* S : Sources)
		{
			BoneMaps.Add(LegacyBoneMap(S->GetRefSkeleton(), Ours));
		}
		for (int32 Lod = 0; Lod < Lods; ++Lod)
		{
			FMeshDescription Description;
			FSkeletalMeshAttributes Attributes(Description);
			Attributes.Register();
			int32 NumTexCoords = 1;
			for (USkeletalMesh* S : Sources)
			{
				NumTexCoords = FMath::Max(NumTexCoords, int32(S->GetImportedModel()->LODModels[Lod].NumTexCoords));
			}
			NumTexCoords = FMath::Clamp(NumTexCoords, 1, 4);
			TVertexAttributesRef<FVector3f> Positions = Attributes.GetVertexPositions();
			TVertexInstanceAttributesRef<FVector3f> Normals = Attributes.GetVertexInstanceNormals();
			TVertexInstanceAttributesRef<FVector3f> Tangents = Attributes.GetVertexInstanceTangents();
			TVertexInstanceAttributesRef<float> Signs = Attributes.GetVertexInstanceBinormalSigns();
			TVertexInstanceAttributesRef<FVector2f> UVs = Attributes.GetVertexInstanceUVs();
			TVertexInstanceAttributesRef<FVector4f> Colors = Attributes.GetVertexInstanceColors();
			TPolygonGroupAttributesRef<FName> SlotNames = Attributes.GetPolygonGroupMaterialSlotNames();
			FSkinWeightsVertexAttributesRef Skin = Attributes.GetVertexSkinWeights();
			UVs.SetNumChannels(NumTexCoords);
			// our skeleton's bones (the weights refer to them)
			Attributes.ReserveNewBones(Ours.GetRawBoneNum());
			for (int32 Bone = 0; Bone < Ours.GetRawBoneNum(); ++Bone)
			{
				const FBoneID Id = Attributes.CreateBone();
				Attributes.GetBoneNames()[Id] = Ours.GetBoneName(Bone);
				Attributes.GetBoneParentIndices()[Id] = Ours.GetParentIndex(Bone);
				Attributes.GetBonePoses()[Id] = Ours.GetRawRefBonePose()[Bone];
			}
			TArray<FPolygonGroupID> Groups;
			for (int32 Slot = 0; Slot < Materials.Num(); ++Slot)
			{
				const FPolygonGroupID G = Description.CreatePolygonGroup();
				SlotNames[G] = Materials[Slot].ImportedMaterialSlotName;
				Groups.Add(G);
			}
			for (int32 P = 0; P < Sources.Num(); ++P)
			{
				const FSkeletalMeshLODModel& Model = Sources[P]->GetImportedModel()->LODModels[Lod];
				for (const FSkelMeshSection& Section : Model.Sections)
				{
					const FPolygonGroupID Group = Groups[SlotOf[P].IsValidIndex(Section.MaterialIndex) ? SlotOf[P][Section.MaterialIndex] : 0];
					TArray<FVertexInstanceID> Instances;
					Instances.Reserve(Section.SoftVertices.Num());
					for (const FSoftSkinVertex& SV : Section.SoftVertices)
					{
						const FVertexID V = Description.CreateVertex();
						Positions[V] = SV.Position;
						if (Lod == 0)
						{
							OutLod0Positions.Add(SV.Position);
						}
						const FVertexInstanceID I = Description.CreateVertexInstance(V);
						Normals[I] = FVector3f(SV.TangentZ.X, SV.TangentZ.Y, SV.TangentZ.Z);
						Tangents[I] = SV.TangentX;
						Signs[I] = SV.TangentZ.W < 0.f ? -1.f : 1.f;
						for (int32 Channel = 0; Channel < NumTexCoords; ++Channel)
						{
							UVs.Set(I, Channel, SV.UVs[Channel]);
						}
						const FLinearColor Linear(SV.Color);
						Colors[I] = FVector4f(Linear.R, Linear.G, Linear.B, Linear.A);
						TMap<int32, float> Weights;
						for (int32 K = 0; K < MAX_TOTAL_INFLUENCES; ++K)
						{
							if (SV.InfluenceWeights[K] > 0 && Section.BoneMap.IsValidIndex(SV.InfluenceBones[K]))
							{
								const int32 Legacy = Section.BoneMap[SV.InfluenceBones[K]];
								const int32 Mapped = BoneMaps[P].IsValidIndex(Legacy) ? BoneMaps[P][Legacy] : 0;
								Weights.FindOrAdd(Mapped) += float(SV.InfluenceWeights[K]) / 65535.f;
							}
						}
						TArray<UE::AnimationCore::FBoneWeight> BoneWeights;
						for (const TPair<int32, float>& W : Weights)
						{
							BoneWeights.Add(UE::AnimationCore::FBoneWeight(FBoneIndexType(W.Key), W.Value));
						}
						Skin.Set(V, BoneWeights);
						Instances.Add(I);
					}
					for (uint32 T = 0; T < Section.NumTriangles; ++T)
					{
						FVertexInstanceID Corner[3];
						for (int32 C = 0; C < 3; ++C)
						{
							const uint32 Index = Model.IndexBuffer[Section.BaseIndex + T * 3 + C] - Section.BaseVertexIndex;
							Corner[C] = Instances[int32(Index)];
						}
						Description.CreateTriangle(Group, TArrayView<const FVertexInstanceID>(Corner, 3));
					}
				}
			}
			FSkeletalMeshLODInfo& Info = Mesh->AddLODInfo();
			if (const FSkeletalMeshLODInfo* Legacy = Sources[0]->GetLODInfo(Lod))
			{
				Info.ScreenSize = Legacy->ScreenSize;
				Info.LODHysteresis = Legacy->LODHysteresis;
			}
			// (LOD 0 whole. Until cycle 7a it was built at half its triangles. The lower LODs are each half of the one above it)
			if (Lod == 0)
			{
				BuildWhole(Info);
			}
			Info.bAllowCPUAccess = true;
			Info.BuildSettings.bRecomputeNormals = false;
			Info.BuildSettings.bRecomputeTangents = false;
			Info.BuildSettings.bUseMikkTSpace = false;
			Info.BuildSettings.bRemoveDegenerates = false;
			Info.BuildSettings.BoneInfluenceLimit = MAX_TOTAL_INFLUENCES;
			// (the LOD's model exists before its description does: the build fills it)
			FSkeletalMeshModel* Imported = Mesh->GetImportedModel();
			while (Imported->LODModels.Num() <= Lod)
			{
				Imported->LODModels.Add(new FSkeletalMeshLODModel());
			}
			Mesh->CreateMeshDescription(Lod, MoveTemp(Description));
			Mesh->CommitMeshDescription(Lod);
		}
		Mesh->SetSupportLODStreaming(FPerPlatformBool(false));
		J->SetNumberField(TEXT("lods"), Lods);
		return Mesh;
	}

	int32 RunLegacyGarments(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		TArray<FString> Errors;
		const TSharedPtr<FJsonObject> Jobs = MwhEditor::ReadJson(ParamOr(Params, TEXT("Jobs"), TEXT("")));
		const FString DumpDir = ParamOr(Params, TEXT("BodyDumps"), FPaths::ProjectSavedDir() / TEXT("MwhP2"));
		const int32 Near = FCString::Atoi(*ParamOr(Params, TEXT("Near"), TEXT("360")));
		const int32 Far = FCString::Atoi(*ParamOr(Params, TEXT("Far"), TEXT("40")));
		// -Only=<garment,garment|set:name,...> builds those only (a test); -Skip=sets leaves the presets' sets out
		const FString OnlyText = ParamOr(Params, TEXT("Only"), TEXT(""));
		TArray<FString> Only;
		OnlyText.ParseIntoArray(Only, TEXT(","));
		const bool bSkipSets = ParamOr(Params, TEXT("Skip"), TEXT("")).Contains(TEXT("sets"));
		// how the outfits fit (UMwhOutfit::bOwnSkinWeights, ClearanceCm): the garments' own authored weights, and the distance kept off the skin
		const bool bOwnWeights = ParamOr(Params, TEXT("OwnWeights"), TEXT("0")) != TEXT("0");
		const float Clearance = FCString::Atof(*ParamOr(Params, TEXT("Clearance"), TEXT("0")));
		TArray<FString> NoOwn;
		ParamOr(Params, TEXT("NoOwn"), TEXT("")).ParseIntoArray(NoOwn, TEXT("+"));
		USkeletalMesh* Face = LoadObject<USkeletalMesh>(nullptr, FaceMeshPath);
		USkeletalMesh* Body = LoadObject<USkeletalMesh>(nullptr, BodyMeshPath);
		USkeleton* Skeleton = LoadObject<USkeleton>(nullptr, BodySkeletonPath);
		if (!Jobs || !Face || !Body || !Skeleton)
		{
			Report->SetStringField(TEXT("error"), TEXT("needs -Jobs=<garment_jobs.json> (Tools/legacy_garment_jobs.py) and the face and body meshes"));
			return 1;
		}
		TArray<int32> MergedSource;
		TArray<FVector3f> MergedPositions;
		MwhOutfitFit::FBodySurface MergedSurface;
		TArray<FName> MergedBones;
		if (!MergedVertexSources(Face, Body, MergedSource, MergedPositions, MergedSurface, MergedBones, Report, Errors))
		{
			Report->SetArrayField(TEXT("errors"), StrArray(Errors));
			return 1;
		}
		const FReferenceSkeleton& Ours = Body->GetRefSkeleton();
		// the body types' positions
		TMap<FString, TArray<FVector3f>> Bodies;
		for (int32 T = 0; T < MwhBodyTypes::NumFixed; ++T)
		{
			TArray<FVector3f>& Out = Bodies.Add(MwhBodyTypes::FixedName(T));
			if (!LoadBodyDumpArray(DumpDir, MwhBodyTypes::FixedName(T), TEXT("pos"), Out))
			{
				Errors.Add(FString(TEXT("no body dump for ")) + MwhBodyTypes::FixedName(T) + TEXT(" in ") + DumpDir);
			}
		}
		const TArray<FVector3f>* Reference = Bodies.Find(TEXT("f_med_nrw"));
		if (!Reference || Reference->IsEmpty())
		{
			Report->SetArrayField(TEXT("errors"), StrArray(Errors));
			return 1;
		}
		// the size descriptor's vertices: spread over the body (limbs included), the same for every legacy outfit
		TArray<int32> All;
		for (int32 V = 0; V < Reference->Num(); ++V)
		{
			All.Add(V);
		}
		const TArray<int32> DescriptorVertices = FarthestPoints(*Reference, All, 64);

		UMaterial* Master = MakeLegacyMaster(Errors);
		if (!Master)
		{
			Report->SetArrayField(TEXT("errors"), StrArray(Errors));
			return 1;
		}
		TMap<FString, UTexture2D*> TextureCache;
		TMap<FString, UMaterialInterface*> Instances; // legacy material instance -> ours
		auto InstanceOf = [&](const FString& Garment, const FString& LegacyMaterial) -> UMaterialInterface*
		{
			if (UMaterialInterface** Found = Instances.Find(LegacyMaterial))
			{
				return *Found;
			}
			const TSharedPtr<FJsonObject>* Mat = nullptr;
			if (!Jobs->GetObjectField(TEXT("materials"))->TryGetObjectField(LegacyMaterial, Mat))
			{
				Errors.Add(TEXT("no material data for ") + LegacyMaterial);
				return nullptr;
			}
			const FString Folder = FString(LegacyRoot) / Garment / TEXT("Materials");
			UMaterialInstanceConstant* MI = Cast<UMaterialInstanceConstant>(MwhEditor::CreateAsset(UMaterialInstanceConstant::StaticClass(),
				Folder / (TEXT("MI_") + Garment + TEXT("_") + FPaths::GetBaseFilename(LegacyMaterial))));
			MI->SetParentEditorOnly(Master);
			const TSharedPtr<FJsonObject> Textures = (*Mat)->GetObjectField(TEXT("textures"));
			auto Bind = [&](std::initializer_list<const TCHAR*> LegacyNames, const TCHAR* Param, int32 Kind)
			{
				for (const TCHAR* Name : LegacyNames)
				{
					FString Source;
					if (Textures->TryGetStringField(Name, Source))
					{
						if (UTexture2D* T = LegacyTexture(TextureCache, Source, Folder / (TEXT("T_") + FPaths::GetBaseFilename(Source)), Kind, Errors))
						{
							UMaterialEditingLibrary::SetMaterialInstanceTextureParameterValue(MI, Param, T);
						}
						return true;
					}
				}
				return false;
			};
			Bind({ TEXT("Masks"), TEXT("Mask") }, TEXT("Mask"), 0);
			Bind({ TEXT("AO") }, TEXT("AO"), 1);
			Bind({ TEXT("normalmap"), TEXT("Normals") }, TEXT("NormalMap"), 2);
			const bool bDiffuse = Bind({ TEXT("Diffuse") }, TEXT("Diffuse"), 3);
			UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue(MI, TEXT("DiffuseAmount"), bDiffuse ? 1.f : 0.f);
			const TSharedPtr<FJsonObject> Vectors = (*Mat)->GetObjectField(TEXT("vectors"));
			UMaterialEditingLibrary::SetMaterialInstanceVectorParameterValue(MI, TEXT("Color1"), ColorOf(Vectors, TEXT("diffuse_color_1"), FLinearColor(0.1f, 0.1f, 0.1f)));
			UMaterialEditingLibrary::SetMaterialInstanceVectorParameterValue(MI, TEXT("Color2"), ColorOf(Vectors, TEXT("diffuse_color_2"), FLinearColor(0.1f, 0.1f, 0.1f)));
			UMaterialEditingLibrary::SetMaterialInstanceVectorParameterValue(MI, TEXT("ColorB"), ColorOf(Vectors, TEXT("B_diffuse_color_1"), FLinearColor(0.1f, 0.1f, 0.1f)));
			UMaterialEditingLibrary::SetMaterialInstanceVectorParameterValue(MI, TEXT("ColorC"), ColorOf(Vectors, TEXT("C_color"), FLinearColor(0.1f, 0.1f, 0.1f)));
			// (shoes are leather and rubber: shinier than cloth)
			UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue(MI, TEXT("Roughness"), Garment.Contains(TEXT("Shoes")) || LegacyMaterial.Contains(TEXT("_shs_")) ? 0.55f : 0.82f);
			UMaterialEditingLibrary::UpdateMaterialInstance(MI);
			MwhEditor::SaveAsset(MI);
			Instances.Add(LegacyMaterial, MI);
			return MI;
		};
		auto ColourParams = [](const FString& Prefix, TArray<int32> Slots, FMwhParamTable& Table)
		{
			const TCHAR* Names[4][2] = { { TEXT("Color 1"), TEXT("Color1") }, { TEXT("Color 2"), TEXT("Color2") }, { TEXT("Color B"), TEXT("ColorB") }, { TEXT("Color C"), TEXT("ColorC") } };
			for (const auto& N : Names)
			{
				FMwhMaterialParam P;
				P.Name = FName(*(Prefix.IsEmpty() ? FString(N[0]) : Prefix + TEXT(" ") + N[0]));
				P.MaterialParam = FName(N[1]);
				P.Type = EMwhMaterialParamType::Vector;
				P.SlotIndices = Slots;
				P.Category = Prefix.IsEmpty() ? TEXT("Colors") : Prefix;
				Table.Params.Add(P);
			}
		};
		auto LookValues = [](const FString& Prefix, const TSharedPtr<FJsonObject>& Look) -> TArray<FMwhParamValue>
		{
			TArray<FMwhParamValue> Out;
			if (!Look.IsValid())
			{
				return Out;
			}
			const TSharedPtr<FJsonObject>* V = nullptr;
			Look->TryGetObjectField(TEXT("vectors"), V);
			const TCHAR* Map[4][2] = { { TEXT("Color 1"), TEXT("diffuse_color_1") }, { TEXT("Color 2"), TEXT("diffuse_color_2") }, { TEXT("Color B"), TEXT("B_diffuse_color_1") }, { TEXT("Color C"), TEXT("C_color") } };
			for (const auto& N : Map)
			{
				const TArray<TSharedPtr<FJsonValue>>* A = nullptr;
				if (V && (*V)->TryGetArrayField(N[1], A) && A->Num() >= 3)
				{
					FMwhParamValue Value;
					Value.Name = FName(*(Prefix.IsEmpty() ? FString(N[0]) : Prefix + TEXT(" ") + N[0]));
					Value.Color = FLinearColor(float((*A)[0]->AsNumber()), float((*A)[1]->AsNumber()), float((*A)[2]->AsNumber()), 1.f);
					Out.Add(Value);
				}
			}
			return Out;
		};

		const FString LibraryPath = FString(WardrobeRoot) / TEXT("DA_MwhOutfitLibrary");
		UMwhOutfitLibrary* Library = LoadObject<UMwhOutfitLibrary>(nullptr, *ObjectPath(LibraryPath));
		if (!Library)
		{
			Errors.Add(TEXT("no outfit library (-Mode=Outfits first)"));
			Report->SetArrayField(TEXT("errors"), StrArray(Errors));
			return 1;
		}
		Library->Items.RemoveAll([&Only](const FMwhOutfitItem& I) { return I.Source.StartsWith(TEXT("Legacy")) && (Only.IsEmpty() || Only.Contains(I.Name) || Only.Contains(TEXT("set:") + I.Name)); });

		TArray<TSharedPtr<FJsonValue>> Done;
		const double Start = FPlatformTime::Seconds();
		// ---- one outfit per garment, a size per legacy body type it was made for
		for (const TSharedPtr<FJsonValue>& GV : Jobs->GetArrayField(TEXT("garments")))
		{
			const TSharedPtr<FJsonObject> G = GV->AsObject();
			const FString Name = G->GetStringField(TEXT("garment"));
			if (!Only.IsEmpty() && !Only.Contains(Name))
			{
				continue;
			}
			const FString Type = G->GetStringField(TEXT("type"));
			const FString Folder = FString(LegacyRoot) / Name;
			if (UEditorAssetLibrary::DoesDirectoryExist(Folder + TEXT("/Meshes")))
			{
				UEditorAssetLibrary::DeleteDirectory(Folder + TEXT("/Meshes"));
			}
			UMwhOutfit* Outfit = Cast<UMwhOutfit>(MwhEditor::CreateAsset(UMwhOutfit::StaticClass(), Folder / (TEXT("DA_") + Name)));
			Outfit->Name = Name;
			Outfit->LegacySlot = Type == TEXT("top") ? TEXT("Top") : Type == TEXT("bottom") ? TEXT("Bottom") : TEXT("Shoes");
			Outfit->Sizes.Reset();
			Outfit->Looks.Reset();
			Outfit->DescriptorVertices = DescriptorVertices;
			// (the own weights are the tops': their sleeves hold with the arms raised; trousers and shoes skin better with the body's
			// transferred weights, which leave no hole at the crotch: Docs/CONTENT_ROUND.md)
			// (-NoOwn=<garment,...> keeps the transferred weights for those: the shirt's own weights tore its hem)
			Outfit->bOwnSkinWeights = bOwnWeights && Type == TEXT("top") && !NoOwn.Contains(Name);
			Outfit->ClearanceCm = Clearance;
			// (LegacyLook adds the shared textures its fabric draws)
			Outfit->PrefetchFolders = { Folder / TEXT("Materials") };
			Outfit->RelaxIterations = 0;
			Outfit->MergedFaceLod = 1;
			Outfit->Params.Params.Reset();
			ColourParams(FString(), TArray<int32>(), Outfit->Params);
			TSet<FString> SeenLooks;
			for (const TSharedPtr<FJsonValue>& VV : G->GetArrayField(TEXT("variants")))
			{
				const TSharedPtr<FJsonObject> V = VV->AsObject();
				const FString BodyType = V->GetStringField(TEXT("body_type"));
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("garment"), Name);
				J->SetStringField(TEXT("body_type"), BodyType);
				const TArray<FVector3f>* Source = Bodies.Find(BodyType);
				if (!Source || Source->IsEmpty())
				{
					Errors.Add(TEXT("no body for ") + BodyType);
					continue;
				}
				FLegacyPart Part;
				Part.Type = Type;
				Part.Garment = Name;
				Part.Mesh = V->GetStringField(TEXT("mesh"));
				for (const TSharedPtr<FJsonValue>& S : V->GetArrayField(TEXT("slots")))
				{
					Part.Materials.Add(InstanceOf(Name, S->AsString()));
				}
				const FString SizeFolder = Folder / TEXT("Meshes") / BodyType;
				TArray<FVector3f> Lod0;
				USkeletalMesh* Mesh = BuildLegacyMesh({ Part }, Ours, Skeleton, SizeFolder / (TEXT("SKM_") + Name + TEXT("_") + BodyType), Lod0, J, Errors);
				if (!Mesh)
				{
					continue;
				}
				Mesh->PostEditChange();
				FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
				AddTransferBones(Mesh, MergedSurface, MergedBones, J, Errors);
				if (!MwhEditor::SaveAsset(Mesh))
				{
					Errors.Add(TEXT("cannot save ") + Mesh->GetName());
					continue;
				}
				UMwhOutfitSizeData* Data = Cast<UMwhOutfitSizeData>(MwhEditor::CreateAsset(UMwhOutfitSizeData::StaticClass(), SizeFolder / (TEXT("DA_") + Name + TEXT("_") + BodyType)));
				Data->Mesh = Mesh;
				if (!MakeRbf(*Source, Lod0, Near, Far, *Data, J))
				{
					Errors.Add(TEXT("no RBF for ") + Name + TEXT(" ") + BodyType);
					continue;
				}
				MwhEditor::SaveAsset(Data);
				FMwhOutfitSize& Size = Outfit->Sizes.AddDefaulted_GetRef();
				Size.Name = BodyType;
				Size.Data = Data;
				for (const int32 DV : DescriptorVertices)
				{
					Size.Descriptor.Add((*Source)[DV]);
				}
				J->SetNumberField(TEXT("lod0_vertices"), Lod0.Num());
				Done.Add(MakeShared<FJsonValueObject>(J));
				UE_LOGF(LogMwhWardrobeData, Display, "MWH legacy %ls %ls: %d vertices, %d samples (%.0f s)", *Name, *BodyType, Lod0.Num(), Data->SampleVertices.Num(), FPlatformTime::Seconds() - Start);
			}
			// the colour looks: every character's colours of this garment's materials, the first the default
			for (const TSharedPtr<FJsonValue>& VV : G->GetArrayField(TEXT("variants")))
			{
				for (const TSharedPtr<FJsonValue>& S : VV->AsObject()->GetArrayField(TEXT("slots")))
				{
					const TSharedPtr<FJsonObject>* Mat = nullptr;
					if (!Jobs->GetObjectField(TEXT("materials"))->TryGetObjectField(S->AsString(), Mat))
					{
						continue;
					}
					for (const TSharedPtr<FJsonValue>& LV : (*Mat)->GetArrayField(TEXT("looks")))
					{
						const TSharedPtr<FJsonObject> L = LV->AsObject();
						FMwhOutfitLook Look;
						Look.Name = L->GetStringField(TEXT("character"));
						Look.Values = LookValues(FString(), L);
						FString Key;
						for (const FMwhParamValue& Value : Look.Values)
						{
							Key += Value.Color.ToFColor(true).ToHex();
						}
						if (!Look.Values.IsEmpty() && !SeenLooks.Contains(Key))
						{
							SeenLooks.Add(Key);
							Outfit->Looks.Add(Look);
						}
					}
				}
			}
			if (!Outfit->Looks.IsEmpty())
			{
				Outfit->InitialValues = Outfit->Looks[0].Values;
			}
			MwhEditor::SaveAsset(Outfit);
			FMwhOutfitItem& Entry = Library->Items.AddDefaulted_GetRef();
			Entry.Name = Name;
			Entry.DisplayName = FName::NameToDisplayString(Name, false);
			Entry.Outfit = Outfit;
			Entry.Source = TEXT("Legacy");
		}
		// ---- the garments a legacy preset wears, as one mesh: a set per body type and trio
		TMap<FString, int32> SetParts; // set name -> slots per part, for the presets' values
		if (!bSkipSets)
		{
			for (const TSharedPtr<FJsonValue>& SV : Jobs->GetArrayField(TEXT("sets")))
			{
				const TSharedPtr<FJsonObject> S = SV->AsObject();
				const FString Name = S->GetStringField(TEXT("name"));
				if (!Only.IsEmpty() && !Only.Contains(TEXT("set:") + Name))
				{
					continue;
				}
				const FString BodyType = S->GetStringField(TEXT("body_type"));
				const FString Folder = FString(LegacyRoot) / TEXT("Sets") / Name;
				if (UEditorAssetLibrary::DoesDirectoryExist(Folder))
				{
					UEditorAssetLibrary::DeleteDirectory(Folder);
				}
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("set"), Name);
				const TArray<FVector3f>* Source = Bodies.Find(BodyType);
				if (!Source || Source->IsEmpty())
				{
					Errors.Add(TEXT("no body for ") + BodyType);
					continue;
				}
				TArray<FLegacyPart> Parts;
				TArray<TArray<int32>> PartSlots;
				int32 SlotCount = 0;
				for (const TSharedPtr<FJsonValue>& PV : S->GetArrayField(TEXT("parts")))
				{
					const TSharedPtr<FJsonObject> P = PV->AsObject();
					FLegacyPart Part;
					Part.Type = P->GetStringField(TEXT("type"));
					Part.Garment = P->GetStringField(TEXT("garment"));
					Part.Mesh = P->GetStringField(TEXT("mesh"));
					// its materials: the garment's variant for this body type has them in the garments list
					for (const TSharedPtr<FJsonValue>& GV : Jobs->GetArrayField(TEXT("garments")))
					{
						if (GV->AsObject()->GetStringField(TEXT("garment")) != Part.Garment)
						{
							continue;
						}
						for (const TSharedPtr<FJsonValue>& VV : GV->AsObject()->GetArrayField(TEXT("variants")))
						{
							if (VV->AsObject()->GetStringField(TEXT("mesh")) == Part.Mesh)
							{
								for (const TSharedPtr<FJsonValue>& Slot : VV->AsObject()->GetArrayField(TEXT("slots")))
								{
									Part.Materials.Add(InstanceOf(Part.Garment, Slot->AsString()));
								}
							}
						}
					}
					TArray<int32>& Slots = PartSlots.AddDefaulted_GetRef();
					for (int32 K = 0; K < Part.Materials.Num(); ++K)
					{
						Slots.Add(SlotCount++);
					}
					Parts.Add(Part);
				}
				TArray<FVector3f> Lod0;
				USkeletalMesh* Mesh = BuildLegacyMesh(Parts, Ours, Skeleton, Folder / (TEXT("SKM_") + Name), Lod0, J, Errors);
				if (!Mesh)
				{
					continue;
				}
				Mesh->PostEditChange();
				FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
				AddTransferBones(Mesh, MergedSurface, MergedBones, J, Errors);
				MwhEditor::SaveAsset(Mesh);
				UMwhOutfitSizeData* Data = Cast<UMwhOutfitSizeData>(MwhEditor::CreateAsset(UMwhOutfitSizeData::StaticClass(), Folder / (TEXT("DA_") + Name + TEXT("_Size"))));
				Data->Mesh = Mesh;
				if (!MakeRbf(*Source, Lod0, Near, Far, *Data, J))
				{
					Errors.Add(TEXT("no RBF for the set ") + Name);
					continue;
				}
				MwhEditor::SaveAsset(Data);
				UMwhOutfit* Outfit = Cast<UMwhOutfit>(MwhEditor::CreateAsset(UMwhOutfit::StaticClass(), Folder / (TEXT("DA_") + Name)));
				Outfit->Name = Name;
				Outfit->LegacySlot = TEXT("Set");
				Outfit->DescriptorVertices = DescriptorVertices;
				// (a set is one mesh: the body's transferred weights, which fit its trousers; its top's sleeves flare with the arms raised
				// on some bodies)
				Outfit->bOwnSkinWeights = false;
				Outfit->ClearanceCm = Clearance;
				for (const FLegacyPart& Part : Parts)
				{
					Outfit->PrefetchFolders.AddUnique(FString(LegacyRoot) / Part.Garment / TEXT("Materials"));
				}
				Outfit->RelaxIterations = 0;
				Outfit->MergedFaceLod = 1;
				FMwhOutfitSize& Size = Outfit->Sizes.AddDefaulted_GetRef();
				Size.Name = BodyType;
				Size.Data = Data;
				for (const int32 DV : DescriptorVertices)
				{
					Size.Descriptor.Add((*Source)[DV]);
				}
				for (int32 P = 0; P < Parts.Num(); ++P)
				{
					const FString Label = Parts[P].Type == TEXT("top") ? TEXT("Top") : Parts[P].Type == TEXT("bottom") ? TEXT("Bottom") : TEXT("Shoes");
					ColourParams(Label, PartSlots[P], Outfit->Params);
				}
				MwhEditor::SaveAsset(Outfit);
				FMwhOutfitItem& Entry = Library->Items.AddDefaulted_GetRef();
				Entry.Name = Name;
				Entry.DisplayName = Name;
				Entry.Outfit = Outfit;
				Entry.Source = TEXT("Legacy look");
				J->SetNumberField(TEXT("lod0_vertices"), Lod0.Num());
				Done.Add(MakeShared<FJsonValueObject>(J));
				UE_LOGF(LogMwhWardrobeData, Display, "MWH legacy set %ls: %d vertices, %d samples (%.0f s)", *Name, Lod0.Num(), Data->SampleVertices.Num(), FPlatformTime::Seconds() - Start);
			}
		}
		MwhEditor::SaveAsset(Library);

		// ---- what each legacy preset wears: its set and its own colours
		const UMwhPresetLibrary* Presets = LoadObject<UMwhPresetLibrary>(nullptr, TEXT("/Game/MetaWebHuman/Presets/DA_MwhPresetLibrary.DA_MwhPresetLibrary"));
		int32 Dressed = 0;
		if (Presets && !bSkipSets && Only.IsEmpty())
		{
			for (const TSharedPtr<FJsonValue>& PV : Jobs->GetArrayField(TEXT("presets")))
			{
				const TSharedPtr<FJsonObject> P = PV->AsObject();
				const FString PresetName = P->GetStringField(TEXT("preset"));
				// (the 2021 variants of the Creator's names are named so in the library: the legacy entry is the one in the Legacy group)
				int32 Found = INDEX_NONE;
				for (int32 I = Presets->LegacyStart; I >= 0 && I < Presets->Names.Num(); ++I)
				{
					if (Presets->Names[I].Replace(TEXT(" (2021)"), TEXT("")).Equals(PresetName, ESearchCase::IgnoreCase))
					{
						Found = I;
					}
				}
				UMwhFacePreset* Preset = Found != INDEX_NONE ? Presets->Presets[Found].LoadSynchronous() : nullptr;
				if (!Preset)
				{
					Errors.Add(TEXT("no legacy preset ") + PresetName);
					continue;
				}
				Preset->Wardrobe.bValid = true;
				Preset->Wardrobe.Outfit.Item = P->GetStringField(TEXT("set"));
				Preset->Wardrobe.Outfit.Values.Reset();
				const TSharedPtr<FJsonObject> Looks = P->GetObjectField(TEXT("looks"));
				for (const TPair<FString, TSharedPtr<FJsonValue>>& L : Looks->Values)
				{
					const FString Label = L.Key == TEXT("top") ? TEXT("Top") : L.Key == TEXT("bottom") ? TEXT("Bottom") : TEXT("Shoes");
					Preset->Wardrobe.Outfit.Values.Append(LookValues(Label, L.Value->AsObject()));
				}
				MwhEditor::SaveAsset(Preset);
				++Dressed;
			}
		}
		Report->SetNumberField(TEXT("presets_dressed"), Dressed);
		Report->SetArrayField(TEXT("built"), Done);
		Report->SetNumberField(TEXT("seconds_built"), FPlatformTime::Seconds() - Start);
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		return Errors.IsEmpty() ? 0 : 1;
	}

	/** A wardrobe tile's picture as a UI texture (null: no such file, or it cannot be saved) */
	UTexture2D* MakeTile(const FString& File, const FString& Path)
	{
		FImage Image;
		if (!FImageUtils::LoadImage(*File, Image))
		{
			return nullptr;
		}
		UTexture2D* T = Cast<UTexture2D>(MwhEditor::CreateAsset(UTexture2D::StaticClass(), Path));
		T->PreEditChange(nullptr);
		T->Source.Init(Image);
		T->SRGB = true;
		T->CompressionSettings = TC_Default;
		T->LODGroup = TEXTUREGROUP_UI;
		T->MipGenSettings = TMGS_NoMipmaps;
		T->MaxTextureSize = 256;
		T->NeverStream = true;
		T->PostEditChange();
		return MwhEditor::SaveAsset(T) ? T : nullptr;
	}

	/** The legacy garments' wardrobe tiles: -Tiles=<folder of tile_<garment>.png> (Tools/legacy_garment_sheets.py croptiles), as UI textures in the
	 *  legacy container, linked in the outfit library */
	int32 RunLegacyGarmentTiles(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString Tiles = ParamOr(Params, TEXT("Tiles"), TEXT(""));
		UMwhOutfitLibrary* Library = LoadObject<UMwhOutfitLibrary>(nullptr, *ObjectPath(FString(WardrobeRoot) / TEXT("DA_MwhOutfitLibrary")));
		if (!Library || Tiles.IsEmpty())
		{
			Report->SetStringField(TEXT("error"), TEXT("needs -Tiles=<folder> and the outfit library"));
			return 1;
		}
		int32 Made = 0;
		TArray<FString> Missing;
		for (FMwhOutfitItem& Item : Library->Items)
		{
			if (Item.Source != TEXT("Legacy"))
			{
				continue;
			}
			UTexture2D* T = MakeTile(Tiles / (TEXT("tile_") + Item.Name + TEXT(".png")), FString(LegacyRoot) / TEXT("Tiles") / (TEXT("T_Tile_") + Item.Name));
			if (!T)
			{
				Missing.Add(Item.Name);
				continue;
			}
			Item.Thumbnail = T;
			++Made;
		}
		Report->SetNumberField(TEXT("tiles_made"), Made);
		Report->SetArrayField(TEXT("missing"), StrArray(Missing));
		return MwhEditor::SaveAsset(Library) && Missing.IsEmpty() ? 0 : 1;
	}

	/**
	 * -Mode=PresetOutfits -Jobs=<jobs.json> [-Tiles=<folder of tile_preset_<preset>.png>]: the legacy presets' clothes as the Wardrobe offers them (cycle 7):
	 * per distinct set and colours (the jobs file's presets: Tools/legacy_garment_jobs.py) an outfit of the outfit library, its garments
	 * (the set's parts, the Wardrobe's own legacy garments) with the preset's colours, named after the first preset that wore it (presets that wore the same
	 * clothes in the same colours share one), and its tile (Tools/garments/preset_outfit_tiles.py renders and crops them; without -Tiles none)
	 */
	int32 RunPresetOutfits(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		UMwhOutfitLibrary* Library = LoadObject<UMwhOutfitLibrary>(nullptr, *ObjectPath(FString(WardrobeRoot) / TEXT("DA_MwhOutfitLibrary")));
		const TSharedPtr<FJsonObject> Jobs = MwhEditor::ReadJson(ParamOr(Params, TEXT("Jobs"), TEXT("")));
		const UMwhPresetLibrary* Presets = LoadObject<UMwhPresetLibrary>(nullptr, TEXT("/Game/MetaWebHuman/Presets/DA_MwhPresetLibrary.DA_MwhPresetLibrary"));
		if (!Library || !Jobs.IsValid() || !Jobs->HasTypedField<EJson::Array>(TEXT("presets")))
		{
			Report->SetStringField(TEXT("error"), TEXT("needs -Jobs=<jobs.json with presets> and the outfit library"));
			return 1;
		}
		const FString Tiles = ParamOr(Params, TEXT("Tiles"), TEXT(""));
		TArray<FString> Errors, Missing;
		// a legacy preset's name as the preset library shows it (the five that share a Creator preset's name are "<name> (2021)" there)
		auto Shown = [Presets](const FString& Raw)
		{
			for (int32 I = Presets ? Presets->LegacyStart : INDEX_NONE; I >= 0 && I < Presets->Names.Num(); ++I)
			{
				if (Presets->Names[I].Replace(TEXT(" (2021)"), TEXT("")).Equals(Raw, ESearchCase::IgnoreCase))
				{
					return Presets->Names[I];
				}
			}
			return Raw;
		};
		const TCHAR* Map[4][2] = { { TEXT("Color 1"), TEXT("diffuse_color_1") }, { TEXT("Color 2"), TEXT("diffuse_color_2") }, { TEXT("Color B"), TEXT("B_diffuse_color_1") }, { TEXT("Color C"), TEXT("C_color") } };
		struct FEntry { FString Key; FString Raw; FMwhPresetOutfit Outfit; };
		TArray<FEntry> Entries;
		TArray<TSharedPtr<FJsonValue>> PresetValues = Jobs->GetArrayField(TEXT("presets"));
		PresetValues.Sort([](const TSharedPtr<FJsonValue>& A, const TSharedPtr<FJsonValue>& B) { return A->AsObject()->GetStringField(TEXT("preset")) < B->AsObject()->GetStringField(TEXT("preset")); });
		for (const TSharedPtr<FJsonValue>& PV : PresetValues)
		{
			const TSharedPtr<FJsonObject> P = PV->AsObject();
			const FString Raw = P->GetStringField(TEXT("preset"));
			const FString Set = P->GetStringField(TEXT("set"));
			TArray<FMwhWornItem> Parts;
			if (!MwhWardrobe::SetParts(Set, TArray<FMwhParamValue>(), Parts))
			{
				Errors.Add(FString::Printf(TEXT("%s wears %s, which is no set of legacy garments"), *Raw, *Set));
				continue;
			}
			const TSharedPtr<FJsonObject>* Looks = nullptr;
			P->TryGetObjectField(TEXT("looks"), Looks);
			FString Key = Set;
			for (FMwhWornItem& Part : Parts)
			{
				const FString Kind = MwhWardrobe::KindOf(Library, Part.Item).ToLower();
				const TSharedPtr<FJsonObject>* Look = nullptr;
				const TSharedPtr<FJsonObject>* Vectors = nullptr;
				if (Looks && (*Looks)->TryGetObjectField(Kind, Look) && (*Look)->TryGetObjectField(TEXT("vectors"), Vectors))
				{
					for (const auto& N : Map)
					{
						const TArray<TSharedPtr<FJsonValue>>* A = nullptr;
						if ((*Vectors)->TryGetArrayField(N[1], A) && A->Num() >= 3)
						{
							FMwhParamValue& V = Part.Values.AddDefaulted_GetRef();
							V.Name = FName(N[0]);
							V.Color = FLinearColor(float((*A)[0]->AsNumber()), float((*A)[1]->AsNumber()), float((*A)[2]->AsNumber()), 1.f);
							Key += FString::Printf(TEXT("|%s %s %.4f %.4f %.4f"), *Part.Item, N[0], V.Color.R, V.Color.G, V.Color.B);
						}
					}
				}
			}
			if (FEntry* Same = Entries.FindByPredicate([&Key](const FEntry& E) { return E.Key == Key; }))
			{
				Same->Outfit.Presets.Add(Shown(Raw));
				continue;
			}
			FEntry& E = Entries.AddDefaulted_GetRef();
			E.Key = Key;
			E.Raw = Raw;
			E.Outfit.Name = Shown(Raw);
			E.Outfit.Presets.Add(E.Outfit.Name);
			E.Outfit.Parts = MoveTemp(Parts);
		}
		Library->PresetOutfits.Reset();
		TArray<TSharedPtr<FJsonValue>> Made;
		for (FEntry& E : Entries)
		{
			if (!Tiles.IsEmpty())
			{
				FImage Image;
				if (FImageUtils::LoadImage(*(Tiles / (TEXT("tile_preset_") + E.Raw + TEXT(".png"))), Image))
				{
					UTexture2D* T = Cast<UTexture2D>(MwhEditor::CreateAsset(UTexture2D::StaticClass(), FString(LegacyRoot) / TEXT("Tiles") / (TEXT("T_Tile_PresetOutfit_") + E.Raw.Replace(TEXT("-"), TEXT("_")))));
					T->PreEditChange(nullptr);
					T->Source.Init(Image);
					T->SRGB = true;
					T->CompressionSettings = TC_Default;
					T->LODGroup = TEXTUREGROUP_UI;
					T->MipGenSettings = TMGS_NoMipmaps;
					T->MaxTextureSize = 256;
					T->NeverStream = true;
					T->PostEditChange();
					if (MwhEditor::SaveAsset(T))
					{
						E.Outfit.Thumbnail = T;
					}
				}
				else
				{
					Missing.Add(E.Raw);
				}
			}
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("name"), E.Outfit.Name);
			J->SetStringField(TEXT("raw"), E.Raw);
			J->SetArrayField(TEXT("presets"), StrArray(E.Outfit.Presets));
			TArray<FString> PartNames;
			for (const FMwhWornItem& Part : E.Outfit.Parts)
			{
				PartNames.Add(FString::Printf(TEXT("%s (%d values)"), *Part.Item, Part.Values.Num()));
			}
			J->SetArrayField(TEXT("parts"), StrArray(PartNames));
			J->SetBoolField(TEXT("tile"), !E.Outfit.Thumbnail.IsNull());
			Made.Add(MakeShared<FJsonValueObject>(J));
			Library->PresetOutfits.Add(E.Outfit);
		}
		Report->SetArrayField(TEXT("outfits"), Made);
		Report->SetNumberField(TEXT("count"), Library->PresetOutfits.Num());
		Report->SetArrayField(TEXT("missing_tiles"), StrArray(Missing));
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		return MwhEditor::SaveAsset(Library) && Errors.IsEmpty() && Missing.IsEmpty() ? 0 : 1;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Presets: what each Core Data preset wears
	// ---------------------------------------------------------------------------------------------------------------

	TArray<FMwhParamValue> BagValues(const FInstancedPropertyBag& Bag)
	{
		TArray<FMwhParamValue> Out;
		const UPropertyBag* Struct = Bag.GetPropertyBagStruct();
		if (!Struct)
		{
			return Out;
		}
		for (const FPropertyBagPropertyDesc& Desc : Struct->GetPropertyDescs())
		{
			FMwhParamValue V;
			V.Name = Desc.Name;
			switch (Desc.ValueType)
			{
			case EPropertyBagPropertyType::Bool:
				if (const TValueOrError<bool, EPropertyBagResult> B = Bag.GetValueBool(Desc); B.HasValue())
				{
					V.Scalar = B.GetValue() ? 1.f : 0.f;
					Out.Add(V);
				}
				break;
			case EPropertyBagPropertyType::Float:
			case EPropertyBagPropertyType::Double:
				if (const TValueOrError<float, EPropertyBagResult> F = Bag.GetValueFloat(Desc); F.HasValue())
				{
					V.Scalar = F.GetValue();
					Out.Add(V);
				}
				break;
			case EPropertyBagPropertyType::Struct:
				if (const TValueOrError<FLinearColor*, EPropertyBagResult> C = Bag.GetValueStruct<FLinearColor>(Desc); C.HasValue() && C.GetValue())
				{
					V.Color = *C.GetValue();
					Out.Add(V);
				}
				break;
			case EPropertyBagPropertyType::Object:
				if (const TValueOrError<UObject*, EPropertyBagResult> O = Bag.GetValueObject(Desc); O.HasValue() && O.GetValue())
				{
					const FString Copy = CreatorCopyOf(PackageOf(O.GetValue()));
					V.Texture = FSoftObjectPath(Copy.IsEmpty() ? O.GetValue()->GetPathName() : ObjectPath(Copy));
					Out.Add(V);
				}
				break;
			default:
				break;
			}
		}
		return Out;
	}

	int32 RunPresets(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const UMwhPresetLibrary* Presets = LoadObject<UMwhPresetLibrary>(nullptr, TEXT("/Game/MetaWebHuman/Presets/DA_MwhPresetLibrary.DA_MwhPresetLibrary"));
		const UMwhGroomLibrary* Grooms = LoadObject<UMwhGroomLibrary>(nullptr, *ObjectPath(FString(WardrobeRoot) / TEXT("DA_MwhGroomLibrary")));
		const UMwhOutfitLibrary* Outfits = LoadObject<UMwhOutfitLibrary>(nullptr, *ObjectPath(FString(WardrobeRoot) / TEXT("DA_MwhOutfitLibrary")));
		if (!Presets || !Grooms)
		{
			Report->SetStringField(TEXT("error"), TEXT("no preset library (P3) or groom library (-Mode=Grooms)"));
			return 1;
		}
		TArray<FString> Errors;
		TArray<TSharedPtr<FJsonValue>> Items;
		// -Source=<folder of migrated characters> does the library's Legacy group (their names without the " (2021)" tag), else the Creator's
		const FString SourceFolder = ParamOr(Params, TEXT("Source"), TEXT(""));
		const int32 First = SourceFolder.IsEmpty() ? 0 : FMath::Max(0, Presets->LegacyStart);
		const int32 Last = SourceFolder.IsEmpty() ? Presets->NumCreator() : Presets->Names.Num();
		for (int32 Index = First; Index < Last; ++Index)
		{
			const FString& Name = Presets->Names[Index];
			UMwhFacePreset* Preset = Presets->Presets[Index].LoadSynchronous();
			const FString SourceName = Name.Replace(TEXT(" (2021)"), TEXT(""));
			const UMetaHumanCharacter* Source = LoadObject<UMetaHumanCharacter>(nullptr, SourceFolder.IsEmpty()
				? *FString::Printf(TEXT("/MetaHumanCharacter/Optional/Presets/%s.%s"), *SourceName, *SourceName)
				: *FString::Printf(TEXT("%s/%s.%s"), *SourceFolder, *SourceName, *SourceName));
			if (!Preset || !Source || !Source->GetInternalCollection())
			{
				Errors.Add(TEXT("cannot load preset ") + Name);
				continue;
			}
			const UMetaHumanCollection* Collection = Source->GetInternalCollection();
			const UMetaHumanInstance* Instance = Collection->GetDefaultInstance();
			const TMap<FMetaHumanPaletteItemPath, FInstancedPropertyBag> Overrides = Instance->GetOverriddenInstanceParameters();
			FMwhWardrobeSettings Wardrobe;
			Wardrobe.Grooms.SetNum(MwhWardrobe::NumGroomSlots);
			Wardrobe.bAlwaysUseHairCards = Source->ViewportSettings.bAlwaysUseHairCards;
			Wardrobe.bValid = true;
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("name"), Name);
			for (const FMetaHumanPipelineSlotSelection& Selection : Instance->GetSlotSelections())
			{
				const FMetaHumanCharacterPaletteItem* Item = Collection->GetItems().FindByPredicate(
					[&Selection](const FMetaHumanCharacterPaletteItem& I) { return I.SlotName == Selection.SlotName && I.GetItemKey() == Selection.SelectedItem; });
				if (!Item || !Item->WardrobeItem)
				{
					continue;
				}
				const UObject* Principal = Item->WardrobeItem->PrincipalAsset.LoadSynchronous();
				const FInstancedPropertyBag* Bag = Overrides.Find(Selection.GetSelectedItemPath());
				const TArray<FMwhParamValue> Values = Bag ? BagValues(*Bag) : TArray<FMwhParamValue>();
				const int32 Slot = MwhWardrobe::SlotFromName(Selection.SlotName.ToString());
				FString Worn;
				if (const UGroomBindingAsset* Binding = Cast<UGroomBindingAsset>(Principal); Binding && Binding->GetGroom() && Slot != INDEX_NONE)
				{
					Worn = FPackageName::GetShortName(Item->WardrobeItem->GetOutermost()->GetName()).RightChop(3);
					if (!Grooms->Find(Worn))
					{
						Errors.Add(FString::Printf(TEXT("%s wears %s, which is not in the groom library"), *Name, *Worn));
					}
					Wardrobe.Grooms[Slot].Item = Worn;
					Wardrobe.Grooms[Slot].Values = Values;
				}
				else if (Cast<UChaosOutfitAsset>(Principal))
				{
					Worn = FPackageName::GetShortName(Item->WardrobeItem->GetOutermost()->GetName()).RightChop(3);
					if (!Outfits || Outfits->IndexOf(Worn) == INDEX_NONE)
					{
						Errors.Add(FString::Printf(TEXT("%s wears the outfit %s, which is not in the outfit library"), *Name, *Worn));
					}
					Wardrobe.Outfit.Item = Worn;
					Wardrobe.Outfit.Values = Values;
				}
				else
				{
					continue;
				}
				J->SetStringField(Selection.SlotName.ToString(), FString::Printf(TEXT("%s (%d values)"), *Worn, Values.Num()));
			}
			Preset->Wardrobe = Wardrobe;
			// (the light rotation is a viewport setting the Creator stores with the character: the stage turns its rig by it)
			Preset->LightRotation = Source->ViewportSettings.LightRotation;
			Preset->bHasLightRotation = true;
			J->SetNumberField(TEXT("light_rotation"), Preset->LightRotation);
			J->SetBoolField(TEXT("saved"), MwhEditor::SaveAsset(Preset));
			Items.Add(MakeShared<FJsonValueObject>(J));
		}
		Report->SetArrayField(TEXT("presets"), Items);
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		return Errors.IsEmpty() ? 0 : 1;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// MigrationMap: the legacy groom options Epic's migration knows
	// ---------------------------------------------------------------------------------------------------------------

	/**
	 * -Mode=MigrationMap: Epic's MigrationDatabase asset (the old web Creator's option names per groom slot and the wardrobe item
	 * each one becomes) as JSON {"slots": {"Hair": {"SideSweptFringe": "Hair_S_SideSweptFringe", ...}, ...}}. Read through reflection:
	 * the asset's classes live in a private header of the migration module. Tools/io_tables.py turns the file into the table the
	 * browser's legacy import reads (Source/MetaWebHuman/MwhMigrationTables.inl).
	 */
	int32 RunMigrationMap(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		UObject* Database = LoadObject<UObject>(nullptr, TEXT("/MetaHumanCharacter/Optional/Migration/MigrationDatabase.MigrationDatabase"));
		if (!Database)
		{
			Report->SetStringField(TEXT("error"), TEXT("the MigrationDatabase asset is not there (the MetaHuman Creator's optional content)"));
			return 1;
		}
		const FMapProperty* Assets = CastField<FMapProperty>(Database->GetClass()->FindPropertyByName(TEXT("Assets")));
		const FEnumProperty* KeyProperty = Assets ? CastField<FEnumProperty>(Assets->KeyProp) : nullptr;
		const FObjectProperty* ValueProperty = Assets ? CastField<FObjectProperty>(Assets->ValueProp) : nullptr;
		if (!Assets || !KeyProperty || !ValueProperty)
		{
			Report->SetStringField(TEXT("error"), TEXT("the MigrationDatabase has another layout than expected"));
			return 1;
		}
		TSharedRef<FJsonObject> Slots = MakeShared<FJsonObject>();
		TArray<FString> Errors;
		int32 Total = 0;
		FScriptMapHelper Map(Assets, Assets->ContainerPtrToValuePtr<void>(Database));
		for (FScriptMapHelper::FIterator It = Map.CreateIterator(); It; ++It)
		{
			const void* KeyData = Map.GetKeyPtr(It);
			const int64 Value = KeyProperty->GetUnderlyingProperty()->GetSignedIntPropertyValue(KeyData);
			const FString Slot = KeyProperty->GetEnum()->GetNameStringByValue(Value);
			UObject* Collection = ValueProperty->GetObjectPropertyValue(Map.GetValuePtr(It));
			const FMapProperty* Mapping = Collection ? CastField<FMapProperty>(Collection->GetClass()->FindPropertyByName(TEXT("GroomAssetMapping"))) : nullptr;
			const FSoftObjectProperty* ItemProperty = Mapping ? CastField<FSoftObjectProperty>(Mapping->ValueProp) : nullptr;
			const FNameProperty* NameProperty = Mapping ? CastField<FNameProperty>(Mapping->KeyProp) : nullptr;
			if (!Mapping || !ItemProperty || !NameProperty)
			{
				Errors.Add(TEXT("no groom mapping for the slot ") + Slot);
				continue;
			}
			TSharedRef<FJsonObject> Options = MakeShared<FJsonObject>();
			FScriptMapHelper Items(Mapping, Mapping->ContainerPtrToValuePtr<void>(Collection));
			for (FScriptMapHelper::FIterator Item = Items.CreateIterator(); Item; ++Item)
			{
				const FName Option = NameProperty->GetPropertyValue(Items.GetKeyPtr(Item));
				const FSoftObjectPtr& Soft = *reinterpret_cast<const FSoftObjectPtr*>(Items.GetValuePtr(Item));
				// (the wardrobe item's package: WI_<item>; the library's names are the item's)
				const FString Package = FPackageName::GetShortName(Soft.ToSoftObjectPath().GetLongPackageName());
				Options->SetStringField(Option.ToString(), Package.StartsWith(TEXT("WI_")) ? Package.RightChop(3) : Package);
				++Total;
			}
			Slots->SetObjectField(Slot, Options);
		}
		Report->SetObjectField(TEXT("slots"), Slots);
		Report->SetNumberField(TEXT("options"), Total);
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		return Errors.IsEmpty() && Total > 0 ? 0 : 1;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Chunks
	// ---------------------------------------------------------------------------------------------------------------

	int32 RunChunks(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		struct FLabel { FString Folder; int32 Chunk; };
		const FString Grooms = FString(CopyRoot) + TEXT("Optional/Grooms");
		const TArray<FLabel> Labels = {
			// the wardrobe's shared pieces fetched with the first item: the groom heads, the tiles, the highlight masks
			{ FString(WardrobeRoot) / TEXT("SourceHeads"), 20 },
			{ Grooms / TEXT("Thumbnails"), 20 },
			{ Grooms / TEXT("HighlightsTextures"), 20 },
			// one folder per groom (its binding, groom, cards and textures together)
			{ Grooms / TEXT("GroomAssets/Hair"), 21 },
			{ Grooms / TEXT("GroomAssets/Eyebrows"), 22 },
			{ Grooms / TEXT("GroomAssets/Eyelashes"), 22 },
			{ Grooms / TEXT("GroomAssets/Peachfuzz"), 22 },
			{ Grooms / TEXT("GroomAssets/Beards"), 23 },
			{ Grooms / TEXT("GroomAssets/Mustaches"), 23 },
			// one folder per outfit size, the outfits' materials and textures
			{ FString(WardrobeRoot) / TEXT("Outfits"), 24 },
			{ FString(CopyRoot) + TEXT("Optional/Clothing"), 24 },
			// the legacy garments: their meshes by garment and body type, the shared materials and textures, the presets' sets (the
			// content round; a container of its own, nothing of it is read before a garment is worn)
			{ FString(LegacyRoot), 25 },
			{ FString(OwnRoot), 25 },
		};
		TArray<TSharedPtr<FJsonValue>> Out;
		bool bSaved = true;
		for (const FLabel& L : Labels)
		{
			if (!UEditorAssetLibrary::DoesDirectoryExist(L.Folder))
			{
				Out.Add(Str(L.Folder + TEXT(" (missing)")));
				continue;
			}
			// the folder's own assets only: a binding references the face mesh, and recursive management pulled the face mesh
			// and everything it references (290 MB) into every groom container
			bSaved &= MwhEditor::SaveChunkLabel(L.Folder, L.Chunk, /*Priority*/ 10, /*bApplyRecursively*/ false);
			Out.Add(Str(FString::Printf(TEXT("%s chunk %d"), *L.Folder, L.Chunk)));
		}
		Report->SetArrayField(TEXT("labels"), Out);
		return bSaved ? 0 : 1;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// HairSim
	// ---------------------------------------------------------------------------------------------------------------

	/**
	 * Links each groom's MwhHairSim asset into the library: the asset the plugin's commandlet built beside the groom's binding
	 * (-run=MwhHairSimBuild -Beside: <binding folder>/<groom>_Sim). It lives in the groom's folder, so the groom's chunk and its
	 * fetch in the browser carry it. A groom the Creator simulates without one is an error (build the assets first).
	 */
	int32 RunHairSim(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		UMwhGroomLibrary* Library = LoadObject<UMwhGroomLibrary>(nullptr, *ObjectPath(FString(WardrobeRoot) / TEXT("DA_MwhGroomLibrary")));
		if (!Library)
		{
			Report->SetStringField(TEXT("error"), TEXT("no groom library (-Mode=Grooms first)"));
			return 1;
		}
		TArray<FString> Errors;
		TArray<TSharedPtr<FJsonValue>> Items;
		int32 Linked = 0;
		for (FMwhGroomItem& Item : Library->Items)
		{
			const FString Binding = Item.Binding.ToSoftObjectPath().GetLongPackageName();
			const FString Package = FPackageName::GetLongPackagePath(Binding) / (Item.Name + TEXT("_Sim"));
			UMwhHairSimAsset* Asset = Binding.IsEmpty() ? nullptr : LoadObject<UMwhHairSimAsset>(nullptr, *ObjectPath(Package));
			Item.SimAsset = Asset;
			if (!Asset && Item.bSimulation)
			{
				Errors.Add(TEXT("no sim asset for ") + Item.Name + TEXT(" (") + Package + TEXT(")"));
			}
			if (Asset)
			{
				++Linked;
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("name"), Item.Name);
				J->SetStringField(TEXT("asset"), Package);
				J->SetBoolField(TEXT("usable"), Asset->IsUsable());
				J->SetNumberField(TEXT("groups"), Asset->Groups.Num());
				J->SetNumberField(TEXT("tracked_vertices"), Asset->TrackedVertices.Num());
				J->SetNumberField(TEXT("bones"), Asset->BoneNames.Num());
				Items.Add(MakeShared<FJsonValueObject>(J));
				UE_LOGF(LogMwhWardrobeData, Display, "MWH hair sim %ls -> %ls usable=%d groups=%d tracked=%d bones=%d", *Item.Name, *Package,
					Asset->IsUsable() ? 1 : 0, Asset->Groups.Num(), Asset->TrackedVertices.Num(), Asset->BoneNames.Num());
			}
		}
		Report->SetNumberField(TEXT("linked"), Linked);
		Report->SetNumberField(TEXT("simulated_in_creator"), Algo::CountIf(Library->Items, [](const FMwhGroomItem& I) { return I.bSimulation; }));
		Report->SetArrayField(TEXT("items"), Items);
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		const bool bSaved = MwhEditor::SaveAsset(Library);
		Report->SetBoolField(TEXT("saved"), bSaved);
		return Errors.IsEmpty() && bSaved ? 0 : 1;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Verify
	// ---------------------------------------------------------------------------------------------------------------

	/**
	 * Two bindings of the same groom against the same face topology (e.g. built on the archetype face and on a sculpted one):
	 * how many strand roots ride another triangle of the target's LOD 0, or the same triangle at other barycentrics, and how far
	 * the rest triangles of the triangles both use moved (per hair group, strands' roots)
	 */
	TSharedRef<FJsonObject> CompareRootsLod0(UGroomBindingAsset* A, UGroomBindingAsset* B)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		if (!A || !B || A->GetHairGroupsPlatformData().Num() != B->GetHairGroupsPlatformData().Num())
		{
			Out->SetStringField(TEXT("error"), TEXT("no bindings to compare"));
			return Out;
		}
		auto Read = [](FHairBulkContainer& C, TArray<uint8>& Bytes)
		{
			FByteBulkData& Bulk = C.Data;
			Bytes.SetNumUninitialized(int32(Bulk.GetBulkDataSize()));
			if (!Bytes.IsEmpty())
			{
				FMemory::Memcpy(Bytes.GetData(), Bulk.LockReadOnly(), Bytes.Num());
				Bulk.Unlock();
			}
		};
		int32 Roots = 0, OtherTriangle = 0, OtherBarycentric = 0;
		float RestMove = 0.f;
		for (int32 Group = 0; Group < A->GetHairGroupsPlatformData().Num(); ++Group)
		{
			FHairStrandsRootBulkData* RA = A->GetHairGroupsPlatformData()[Group].RenRootBulkDatas.FindByPredicate([](const FHairStrandsRootBulkData& R) { return R.Header.LODIndex == 0; });
			FHairStrandsRootBulkData* RB = B->GetHairGroupsPlatformData()[Group].RenRootBulkDatas.FindByPredicate([](const FHairStrandsRootBulkData& R) { return R.Header.LODIndex == 0; });
			if (!RA || !RB || RA->Header.RootCount != RB->Header.RootCount)
			{
				continue;
			}
			TArray<uint8> MapA, MapB, TriA, TriB, BarA, BarB, RestA, RestB;
			Read(RA->Data.RootToUniqueTriangleIndexBuffer, MapA); Read(RB->Data.RootToUniqueTriangleIndexBuffer, MapB);
			Read(RA->Data.UniqueTriangleIndexBuffer, TriA); Read(RB->Data.UniqueTriangleIndexBuffer, TriB);
			Read(RA->Data.RootBarycentricBuffer, BarA); Read(RB->Data.RootBarycentricBuffer, BarB);
			Read(RA->Data.RestUniqueTrianglePositionBuffer, RestA); Read(RB->Data.RestUniqueTrianglePositionBuffer, RestB);
			const uint32 MapStride = FMath::Max(1u, RA->Header.Strides.RootToUniqueTriangleIndexBufferStride);
			const uint32 TriStride = FMath::Max(1u, RA->Header.Strides.UniqueTriangleIndexBufferStride);
			const uint32 BarStride = FMath::Max(1u, RA->Header.Strides.RootBarycentricBufferStride);
			const uint32 RestStride = FMath::Max(1u, RA->Header.Strides.RestUniqueTrianglePositionBufferStride);
			for (uint32 Root = 0; Root < RA->Header.RootCount; ++Root)
			{
				if (int64(Root + 1) * MapStride > MapA.Num() || int64(Root + 1) * MapStride > MapB.Num())
				{
					break;
				}
				uint32 UA = 0, UB = 0, TA = 0, TB = 0;
				FMemory::Memcpy(&UA, MapA.GetData() + Root * MapStride, FMath::Min(4u, MapStride));
				FMemory::Memcpy(&UB, MapB.GetData() + Root * MapStride, FMath::Min(4u, MapStride));
				if (int64(UA + 1) * TriStride <= TriA.Num()) { FMemory::Memcpy(&TA, TriA.GetData() + UA * TriStride, FMath::Min(4u, TriStride)); }
				if (int64(UB + 1) * TriStride <= TriB.Num()) { FMemory::Memcpy(&TB, TriB.GetData() + UB * TriStride, FMath::Min(4u, TriStride)); }
				++Roots;
				if (TA != TB)
				{
					++OtherTriangle;
				}
				else if (int64(Root + 1) * BarStride <= BarA.Num() && int64(Root + 1) * BarStride <= BarB.Num()
					&& FMemory::Memcmp(BarA.GetData() + Root * BarStride, BarB.GetData() + Root * BarStride, BarStride) != 0)
				{
					++OtherBarycentric;
				}
				if (TA == TB && int64(UA + 1) * RestStride <= RestA.Num() && int64(UB + 1) * RestStride <= RestB.Num())
				{
					// (the rest triangle's floats, whatever their packing: how far it moved with the target's shape)
					const float* PA = reinterpret_cast<const float*>(RestA.GetData() + UA * RestStride);
					const float* PB = reinterpret_cast<const float*>(RestB.GetData() + UB * RestStride);
					for (uint32 K = 0; K < RestStride / 4; ++K)
					{
						RestMove = FMath::Max(RestMove, FMath::Abs(PA[K] - PB[K]));
					}
				}
			}
		}
		Out->SetNumberField(TEXT("roots"), Roots);
		Out->SetNumberField(TEXT("roots_on_another_triangle"), OtherTriangle);
		Out->SetNumberField(TEXT("roots_other_barycentrics"), OtherBarycentric);
		Out->SetNumberField(TEXT("rest_triangle_max_move_cm"), RestMove);
		UE_LOGF(LogMwhWardrobeData, Display, "MWH verify roots lod0: roots=%d on_another_triangle=%d other_barycentrics=%d rest_triangle_max_move_cm=%.4f",
			Roots, OtherTriangle, OtherBarycentric, RestMove);
		return Out;
	}

	int32 RunVerify(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		TArray<FString> Errors;
		USkeletalMesh* Face = LoadObject<USkeletalMesh>(nullptr, FaceMeshPath);
		if (!Face)
		{
			Report->SetStringField(TEXT("error"), TEXT("no face mesh"));
			return 1;
		}
		// a reshaped face as the game makes one: the face's own render data, every vertex of every LOD moved (scaled about the
		// head, pushed along x and down), its topology, UVs and sections untouched; put back after each binding
		FSkeletalMeshRenderData* FaceRender = Face->GetResourceForRendering();
		TArray<TArray<FVector3f>> RestPositions;
		// -ReshapeFrom=<file>: LOD 0 takes a real face's shape instead (float xyz per render vertex, as mwh.facedump writes it:
		// a preset's sculpted face, whose local changes no affine reshape has)
		TArray<FVector3f> Shape;
		const FString ShapeFile = ParamOr(Params, TEXT("ReshapeFrom"), TEXT(""));
		if (!ShapeFile.IsEmpty())
		{
			TArray<uint8> Bytes;
			if (FFileHelper::LoadFileToArray(Bytes, *ShapeFile) && FaceRender && Bytes.Num() == int32(FaceRender->LODRenderData[0].StaticVertexBuffers.PositionVertexBuffer.GetNumVertices() * sizeof(FVector3f)))
			{
				Shape.SetNumUninitialized(Bytes.Num() / sizeof(FVector3f));
				FMemory::Memcpy(Shape.GetData(), Bytes.GetData(), Bytes.Num());
			}
			else
			{
				Errors.Add(TEXT("-ReshapeFrom: unreadable or not the face's LOD 0 vertex count: ") + ShapeFile);
			}
			Report->SetStringField(TEXT("reshape_from"), ShapeFile);
		}
		auto Reshape = [FaceRender, &RestPositions, &Shape](bool bOn)
		{
			RestPositions.SetNum(FaceRender->LODRenderData.Num());
			for (int32 Lod = 0; Lod < FaceRender->LODRenderData.Num(); ++Lod)
			{
				FPositionVertexBuffer& Positions = FaceRender->LODRenderData[Lod].StaticVertexBuffers.PositionVertexBuffer;
				TArray<FVector3f>& Rest = RestPositions[Lod];
				if (Rest.IsEmpty())
				{
					Rest.SetNumUninitialized(Positions.GetNumVertices());
					for (uint32 V = 0; V < Positions.GetNumVertices(); ++V)
					{
						Rest[V] = Positions.VertexPosition(V);
					}
				}
				for (uint32 V = 0; V < Positions.GetNumVertices(); ++V)
				{
					const FVector3f Affine = Rest[V] * FVector3f(1.08f, 0.94f, 1.05f) + FVector3f(1.5f, 0.f, -2.f);
					Positions.VertexPosition(V) = !bOn ? Rest[V] : (!Shape.IsEmpty() ? (Lod == 0 ? Shape[V] : Rest[V]) : Affine);
				}
			}
		};
		Report->SetBoolField(TEXT("face_positions_cpu"), FaceRender && !FaceRender->LODRenderData.IsEmpty()
			&& FaceRender->LODRenderData[0].StaticVertexBuffers.PositionVertexBuffer.GetVertexData() != nullptr);

		TArray<FGroomEntry> Entries = FindGroomItems(ParamOr(Params, TEXT("Items"), TEXT("Hair_S_Coil,Eyebrows_M_SlightArch,Eyelashes_L_SlightCurl,Peachfuzz_M_Thin,Beard_M_Curly")), Errors);
		TArray<TSharedPtr<FJsonValue>> Items;
		int32 Same = 0;
		for (const FGroomEntry& E : Entries)
		{
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("name"), E.SourceGroom->GetName());
			UGroomAsset* Groom = LoadCopy<UGroomAsset>(PackageOf(E.SourceGroom));
			USkeletalMesh* Head = E.Shipped->GetSourceSkeletalMesh();
			USkeletalMesh* Stripped = Head ? LoadObject<USkeletalMesh>(nullptr, *ObjectPath(FString(WardrobeRoot) / TEXT("SourceHeads") / Head->GetName())) : nullptr;
			if (!Groom || (Head && !Stripped))
			{
				Errors.Add(TEXT("run -Mode=Grooms first: ") + E.SourceGroom->GetName());
				continue;
			}
			const int32 Section = PreviewMatchingSection(E.Shipped, Face);
			// the builder itself (not the derived data cache, which streams a binding's data in by LOD): every byte of every
			// group's root data as it builds
			FAssetCompilingManager::Get().FinishCompilationForObjects({ Groom });
			UGroomBindingAsset* LastHolder = nullptr;
			auto Hash = [&](USkeletalMesh* Source, USkeletalMesh* Target, const TCHAR* Tag)
			{
				FGroomBindingBuilder::FInput In;
				In.BindingType = EGroomBindingMeshType::SkeletalMesh;
				In.NumInterpolationPoints = E.Shipped->GetNumInterpolationPoints();
				In.MatchingSection = Section;
				In.TargetBindingAttribute = E.Shipped->GetTargetBindingAttribute();
				In.SourceMeshLOD = Source == Head ? FMath::Max(0, E.Shipped->GetSourceMeshRequestedLOD()) : 0;
				In.TargetMeshMinLOD = FMath::Max(0, E.Shipped->GetTargetMeshRequestedMinLOD());
				In.bHasValidTarget = Target != nullptr;
				In.GroomAsset = Groom;
				In.SourceSkeletalMesh = Source;
				In.TargetSkeletalMesh = Target;
				In.bForceUseRunningPlatform = true;
				const ITargetPlatform* Running = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
				UGroomBindingAsset* Holder = NewObject<UGroomBindingAsset>(GetTransientPackage());
				TArray<UGroomBindingAsset::FHairGroupPlatformData>& Groups = Holder->GetHairGroupsPlatformData();
				Groups.SetNum(Groom->GetNumHairGroups());
				bool bOk = true;
				for (int32 Group = 0; Group < Groups.Num(); ++Group)
				{
					bOk &= FGroomBindingBuilder::BuildBinding(In, uint32(Group), Running, Groups[Group]);
				}
				int64 Bytes = 0;
				FString Layout;
				const uint32 H = bOk ? BindingHash(Holder, Bytes, &Layout) : 0;
				J->SetStringField(Tag, FString::Printf(TEXT("%08x (%lld bytes) %s"), H, Bytes, *Layout));
				LastHolder = Holder;
				return H;
			};
			const uint32 Ours = Hash(Stripped, Face, TEXT("stripped_head_face"));
			UGroomBindingAsset* OursHolder = LastHolder;
			const uint32 FullHead = Hash(Head, Face, TEXT("full_head_face"));
			uint32 Reshaped = 0;
			if (FaceRender && FaceRender->LODRenderData[0].StaticVertexBuffers.PositionVertexBuffer.GetVertexData())
			{
				Reshape(true);
				Reshaped = Hash(Stripped, Face, TEXT("stripped_head_reshaped_face"));
				Reshape(false);
				// which roots another face shape binds elsewhere: each strand root's triangle and barycentrics at target LOD 0
				J->SetObjectField(TEXT("roots_lod0_archetype_vs_reshaped"), CompareRootsLod0(OursHolder, LastHolder));
			}
			const bool bSame = Ours != 0 && Ours == FullHead && Ours == Reshaped;
			Same += bSame ? 1 : 0;
			J->SetBoolField(TEXT("identical"), bSame);
			Items.Add(MakeShared<FJsonValueObject>(J));
			UE_LOGF(LogMwhWardrobeData, Display, "MWH verify binding %ls stripped=%08x full=%08x reshaped=%08x identical=%d", *E.SourceGroom->GetName(),
				Ours, FullHead, Reshaped, bSame ? 1 : 0);
		}
		Report->SetArrayField(TEXT("bindings"), Items);
		Report->SetNumberField(TEXT("bindings_identical"), Same);

		// the runtime RBF against MeshResizing's on the same points (a size of the outfit, its samples moved)
		const UMwhOutfitLibrary* Outfits = LoadObject<UMwhOutfitLibrary>(nullptr, *ObjectPath(FString(WardrobeRoot) / TEXT("DA_MwhOutfitLibrary")));
		const UMwhOutfit* Outfit = Outfits && !Outfits->Items.IsEmpty() ? Outfits->Items[0].Outfit.LoadSynchronous() : nullptr;
		const UMwhOutfitSizeData* Size = Outfit && !Outfit->Sizes.IsEmpty() ? Outfit->Sizes[0].Data.LoadSynchronous() : nullptr;
		if (Size)
		{
			TArray<FVector3f> Targets = Size->SampleRestPositions;
			for (int32 I = 0; I < Targets.Num(); ++I)
			{
				const FVector3f P = Targets[I];
				Targets[I] = P * FVector3f(1.06f, 1.1f, 0.97f) + FVector3f(0.5f * FMath::Sin(P.Z * 0.05f), 0.f, 1.f);
			}
			MwhOutfitFit::FRbf Rbf;
			MwhOutfitFit::Solve(*Size, Targets, Rbf);
			// the reference: FRBFInterpolation's formula written out in double, the samples taken in the same order
			double MaxDiff = 0.0;
			const FSkeletalMeshRenderData* RenderData = Size->Mesh ? Size->Mesh->GetResourceForRendering() : nullptr;
			const int32 N = Size->SampleRestPositions.Num();
			if (RenderData && Rbf.IsValid())
			{
				const FPositionVertexBuffer& Positions = RenderData->LODRenderData[0].StaticVertexBuffers.PositionVertexBuffer;
				TArray<FVector3d> Rows;
				Rows.SetNumZeroed(N + 4);
				for (int32 Row = 0; Row < N + 4; ++Row)
				{
					for (int32 S = 0; S < N; ++S)
					{
						Rows[Row] += double(Size->Weights[Row * (N + 4) + S]) * FVector3d(Targets[S] - Size->SampleRestPositions[S]);
					}
				}
				for (uint32 V = 0; V < Positions.GetNumVertices(); V += 7)
				{
					const FVector3f P = Positions.VertexPosition(V);
					FVector3d Ref = FVector3d(P);
					for (int32 S = 0; S < N; ++S)
					{
						const FVector3d D = FVector3d(P - Size->SampleRestPositions[S]);
						Ref += FMath::Sqrt(D.Dot(D) + 1.0) * Rows[S];
					}
					Ref += Rows[N] + Rows[N + 1] * P.X + Rows[N + 2] * P.Y + Rows[N + 3] * P.Z;
					MaxDiff = FMath::Max(MaxDiff, (Ref - FVector3d(Rbf.Deform(P))).Length());
				}
			}
			Report->SetNumberField(TEXT("rbf_samples"), N);
			Report->SetNumberField(TEXT("rbf_max_diff_cm_vs_double"), MaxDiff);
		}
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		return Errors.IsEmpty() ? 0 : 1;
	}
}

namespace
{
	/**
	 * The Creator's outfit resize graph as data: every node of the Dataflow asset (its type, its editable values as text, what
	 * feeds each input) and the graph's variables with their defaults, plus the outfit's collections (groups, attributes,
	 * counts: is there a simulation mesh, are there skin weight selection maps). The runtime fit follows these values.
	 */
	int32 RunResizeGraph(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString GraphPath = ParamOr(Params, TEXT("Graph"), TEXT("/ChaosOutfitAsset/ResizeOutfitTemplate"));
		UDataflow* Graph = LoadObject<UDataflow>(nullptr, *ObjectPath(GraphPath));
		if (!Graph || !Graph->GetDataflow())
		{
			Report->SetStringField(TEXT("error"), TEXT("no dataflow at ") + GraphPath);
			return 1;
		}
		Report->SetStringField(TEXT("graph"), Graph->GetPathName());
		TArray<TSharedPtr<FJsonValue>> Nodes;
		for (const TSharedPtr<FDataflowNode>& Node : Graph->GetDataflow()->GetNodes())
		{
			if (!Node)
			{
				continue;
			}
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("name"), Node->GetName().ToString());
			J->SetStringField(TEXT("type"), Node->GetType().ToString());
			if (const UScriptStruct* Struct = Node->TypedScriptStruct())
			{
				TSharedRef<FJsonObject> Values = MakeShared<FJsonObject>();
				for (TFieldIterator<FProperty> It(Struct); It; ++It)
				{
					const FProperty* Property = *It;
					if (Property->GetCPPType().Contains(TEXT("FManagedArrayCollection")))
					{
						continue; // (the data flowing through, not a setting)
					}
					FString Text;
					Property->ExportTextItem_Direct(Text, Property->ContainerPtrToValuePtr<void>(Node.Get()), nullptr, nullptr, PPF_None);
					Values->SetStringField(Property->GetName(), Text.Left(400));
				}
				J->SetObjectField(TEXT("values"), Values);
			}
			TSharedRef<FJsonObject> Inputs = MakeShared<FJsonObject>();
			for (const FDataflowInput* Input : Node->GetInputs())
			{
				const FDataflowOutput* From = Input ? Input->GetConnection() : nullptr;
				if (From && From->GetOwningNode())
				{
					Inputs->SetStringField(Input->GetName().ToString(), From->GetOwningNode()->GetName().ToString() + TEXT(".") + From->GetName().ToString());
				}
			}
			J->SetObjectField(TEXT("inputs"), Inputs);
			Nodes.Add(MakeShared<FJsonValueObject>(J));
		}
		Report->SetArrayField(TEXT("nodes"), Nodes);
		TSharedRef<FJsonObject> Variables = MakeShared<FJsonObject>();
		if (const UPropertyBag* Bag = Graph->Variables.GetPropertyBagStruct())
		{
			for (const FPropertyBagPropertyDesc& Desc : Bag->GetPropertyDescs())
			{
				FString Text;
				if (Desc.CachedProperty)
				{
					Desc.CachedProperty->ExportTextItem_Direct(Text, Desc.CachedProperty->ContainerPtrToValuePtr<void>(Graph->Variables.GetValue().GetMemory()), nullptr, nullptr, PPF_None);
				}
				Variables->SetStringField(Desc.Name.ToString(), Text.Left(400));
			}
		}
		Report->SetObjectField(TEXT("variables"), Variables);
		// the outfit the graph resizes: its collections' layout
		const FString ItemPath = ParamOr(Params, TEXT("WardrobeItem"), TEXT("/MetaHumanCharacter/Optional/Clothing/WI_DefaultGarment"));
		const UMetaHumanWardrobeItem* Item = LoadObject<UMetaHumanWardrobeItem>(nullptr, *ObjectPath(ItemPath));
		const UChaosOutfitAsset* Outfit = Item ? Cast<UChaosOutfitAsset>(Item->PrincipalAsset.LoadSynchronous()) : nullptr;
		if (Outfit)
		{
			TArray<TSharedPtr<FJsonValue>> Collections;
			auto Describe = [](const FManagedArrayCollection& C)
			{
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				for (const FName& Group : C.GroupNames())
				{
					TArray<FString> Names;
					for (const FName& Attribute : C.AttributeNames(Group))
					{
						Names.Add(Attribute.ToString());
					}
					J->SetStringField(FString::Printf(TEXT("%s (%d)"), *Group.ToString(), C.NumElements(Group)), FString::Join(Names, TEXT(", ")));
				}
				return J;
			};
			Collections.Add(MakeShared<FJsonValueObject>(Describe(Outfit->GetOutfitCollection())));
			for (const TSharedRef<const FManagedArrayCollection>& Piece : static_cast<const UChaosClothAssetBase*>(Outfit)->GetCollections(0))
			{
				Collections.Add(MakeShared<FJsonValueObject>(Describe(*Piece)));
			}
			Report->SetArrayField(TEXT("outfit_collections"), Collections);
		}
		return 0;
	}
}

namespace
{
	/** A material's base compiled for a usage (saved when that changed it); false when the base is not the game's to change */
	bool EnsureUsage(UMaterialInterface* Material, EMaterialUsage Usage, TArray<FString>& Changed, TArray<FString>& Errors)
	{
		UMaterial* Base = Material ? Material->GetMaterial() : nullptr;
		if (!Base)
		{
			return false;
		}
		const FString Package = Base->GetOutermost()->GetName();
		if (Base->GetUsageByFlag(Usage))
		{
			return true;
		}
		if (!Package.StartsWith(TEXT("/Game/")))
		{
			Errors.Add(FString::Printf(TEXT("%s: its base material %s is not the game's (usage %d)"), *Material->GetPathName(), *Package, int32(Usage)));
			return false;
		}
		Base->PreEditChange(nullptr);
		Base->SetUsageByFlag(Usage, true);
		Base->PostEditChange();
		Base->MarkPackageDirty();
		MwhEditor::SaveAsset(Base);
		Changed.AddUnique(Package);
		return true;
	}

	/**
	 * -Mode=Secondary: what the secondary motion (Docs/SM_INTEGRATION.md) needs of the game's content.
	 *  1. The body's skin material compiled for morph targets: the soft tissue reaches the picture as morph weights.
	 *  2. Each size of the Core Data outfit simulated by the engine's Chaos cloth: clothing assets made by MwhSecondary's
	 *     builder from the Creator's own simulation meshes beside the outfit (-SimMesh=<pattern: {outfit} {size} {lod}>,
	 *     -SimLod=1), skinned as the size's mesh is where each particle lies, its limits (max distance, backstop) read from
	 *     the gap to the body the size was made for; the assets list every bone of the mesh, in its order (the game skins
	 *     the fitted particles with the body's weights by mesh bone: MwhLiveSecondary.cpp). Made again on every run.
	 *  3. The sizes' materials compiled for clothing.
	 */
	int32 RunSecondary(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		TArray<FString> Errors, Changed;
		USkeletalMesh* Body = LoadObject<USkeletalMesh>(nullptr, BodyMeshPath);
		const UMwhBodyKit* Kit = LoadObject<UMwhBodyKit>(nullptr, TEXT("/Game/MetaWebHuman/Body/DA_MwhBodyKit.DA_MwhBodyKit"));
		if (!Body || !Kit)
		{
			Report->SetStringField(TEXT("error"), TEXT("no body mesh or body kit (MwhBodyData)"));
			return 1;
		}
		// 1. the body's skin material
		TArray<UMaterialInterface*> BodyMaterials = { Kit->Material.Get() };
		for (const FSkeletalMaterial& Slot : Body->GetMaterials())
		{
			BodyMaterials.Add(Slot.MaterialInterface);
		}
		for (UMaterialInterface* Material : BodyMaterials)
		{
			EnsureUsage(Material, MATUSAGE_MorphTargets, Changed, Errors);
		}

		// 2. the outfit's sizes
		const FString ItemPath = ParamOr(Params, TEXT("WardrobeItem"), TEXT("/MetaHumanCharacter/Optional/Clothing/WI_DefaultGarment"));
		UMetaHumanWardrobeItem* Item = LoadObject<UMetaHumanWardrobeItem>(nullptr, *ObjectPath(ItemPath));
		UChaosOutfitAsset* Outfit = Item ? Cast<UChaosOutfitAsset>(Item->PrincipalAsset.LoadSynchronous()) : nullptr;
		if (!Outfit)
		{
			Report->SetStringField(TEXT("error"), TEXT("no outfit asset behind ") + ItemPath);
			return 1;
		}
		const FString Name = FPackageName::GetShortName(ItemPath).RightChop(3); // WI_<name>
		const FString Folder = FString(WardrobeRoot) / TEXT("Outfits") / Name;
		const FString SimPattern = ParamOr(Params, TEXT("SimMesh"), TEXT("/MetaHumanCharacter/Optional/Clothing/{outfit}/ClothAssets/{size}/Meshes/DG_{size}_LOD{lod}sim"));
		const FString SimLod = ParamOr(Params, TEXT("SimLod"), TEXT("1"));
		const UE::Chaos::OutfitAsset::FCollectionOutfitConstFacade Facade(Outfit->GetOutfitCollection());
		TArray<TSharedPtr<FJsonValue>> Sizes;
		for (int32 Size = 0; Facade.IsValid() && Size < Facade.GetNumBodySizes(); ++Size)
		{
			const FString SizeName = Facade.GetBodySizeName(Size);
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("name"), SizeName);
			USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr, *ObjectPath(Folder / SizeName / (TEXT("SKM_") + Name + TEXT("_") + SizeName)));
			if (!Mesh)
			{
				Errors.Add(TEXT("no game mesh for size ") + SizeName + TEXT(" (-Mode=Outfits first)"));
				continue;
			}
			FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
			// (clothing made by an earlier run is taken off: it is made again)
			const TArray<TObjectPtr<UClothingAssetBase>> Old = Mesh->GetMeshClothingAssets();
			Mesh->PreEditChange(nullptr);
			for (UClothingAssetBase* Asset : Old)
			{
				if (Asset)
				{
					Asset->UnbindFromSkeletalMesh(Mesh, INDEX_NONE, INDEX_NONE);
				}
			}
			Mesh->GetMeshClothingAssets().Empty();
			Mesh->PostEditChange();
			FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });

			// the body the size was made for, in its reference pose: what the cloth's limits are read against
			TArray<FVector3f> BodyPositions;
			TArray<uint32> BodyIndices;
			for (const FSoftObjectPath& Path : Facade.GetBodySizeBodyPartsSkeletalMeshPaths(Size))
			{
				USkeletalMesh* Part = Cast<USkeletalMesh>(Path.TryLoad());
				const FSkeletalMeshModel* PartModel = Part ? Part->GetImportedModel() : nullptr;
				if (!PartModel || PartModel->LODModels.IsEmpty())
				{
					continue;
				}
				FAssetCompilingManager::Get().FinishCompilationForObjects({ Part });
				TArray<FSoftSkinVertex> Vertices;
				PartModel->LODModels[0].GetVertices(Vertices);
				const uint32 Base = uint32(BodyPositions.Num());
				for (const FSoftSkinVertex& Vertex : Vertices)
				{
					BodyPositions.Add(Vertex.Position);
				}
				for (const uint32 Index : PartModel->LODModels[0].IndexBuffer)
				{
					BodyIndices.Add(Base + Index);
				}
			}
			// the Creator's simulation mesh of the size, skinned as the size's mesh is where each particle lies
			const FString SimPath = SimPattern.Replace(TEXT("{outfit}"), *Name).Replace(TEXT("{size}"), *SizeName).Replace(TEXT("{lod}"), *SimLod);
			const UStaticMesh* SimMesh = LoadObject<UStaticMesh>(nullptr, *ObjectPath(SimPath));
			FMwhSecClothSource Source;
			Source.Name = FString::Printf(TEXT("%s_%s"), *Name, *SizeName);
			if (!SimMesh || BodyPositions.IsEmpty() || !FMwhSecClothAssetBuilder::SourceFromStaticMesh(SimMesh, Source) || !FMwhSecClothAssetBuilder::TransferSkin(Source, Mesh))
			{
				Errors.Add(FString::Printf(TEXT("size %s: no simulation mesh at %s, or no body (%d vertices)"), *SizeName, *SimPath, BodyPositions.Num()));
				continue;
			}
			// every bone of the mesh, in its order, as the assets' bones
			const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
			TArray<FName> AllBones;
			for (int32 Bone = 0; Bone < Ref.GetRawBoneNum(); ++Bone)
			{
				AllBones.Add(Ref.GetBoneName(Bone));
			}
			for (FClothVertBoneData& Bones : Source.BoneData)
			{
				for (int32 Influence = 0; Influence < Bones.NumInfluences; ++Influence)
				{
					Bones.BoneIndices[Influence] = uint16(FMath::Max(Ref.FindRawBoneIndex(Source.BoneNames[Bones.BoneIndices[Influence]]), 0));
				}
			}
			Source.BoneNames = AllBones;
			TArray<float> Gaps;
			FMwhSecClothAssetBuilder::Gaps(Source.Positions, BodyPositions, BodyIndices, Gaps);
			FMwhSecClothAssetBuilder::LimitsFromGap(Source, Gaps, FMwhSecClothLimitRule());
			TArray<FString> Lines;
			FString BindError;
			const int32 Bound = FMwhSecClothAssetBuilder::Bind(Mesh, Source, Lines, BindError);
			if (!BindError.IsEmpty() || Bound == 0)
			{
				Errors.Add(FString::Printf(TEXT("size %s: %s (%d bound)"), *SizeName, *BindError, Bound));
			}
			// 3. its materials compiled for clothing
			for (const FSkeletalMaterial& Slot : Mesh->GetMaterials())
			{
				EnsureUsage(Slot.MaterialInterface, MATUSAGE_Clothing, Changed, Errors);
			}
			FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
			if (!MwhEditor::SaveAsset(Mesh))
			{
				Errors.Add(TEXT("cannot save ") + Mesh->GetPathName());
			}
			TArray<float> Sorted(Gaps);
			Sorted.Sort();
			int32 Held = 0;
			for (const float Distance : Source.MaxDistance)
			{
				Held += Distance <= FMwhSecClothLimitRule().HeldDistance + 1.e-3f ? 1 : 0;
			}
			J->SetStringField(TEXT("simulation_mesh"), SimPath);
			J->SetNumberField(TEXT("particles"), Source.Positions.Num());
			J->SetNumberField(TEXT("triangles"), Source.Indices.Num() / 3);
			J->SetNumberField(TEXT("held_particles"), Held);
			J->SetNumberField(TEXT("gap_median_cm"), Sorted.IsEmpty() ? 0.f : Sorted[Sorted.Num() / 2]);
			J->SetNumberField(TEXT("gap_p90_cm"), Sorted.IsEmpty() ? 0.f : Sorted[Sorted.Num() * 9 / 10]);
			J->SetNumberField(TEXT("clothing_assets"), Mesh->GetMeshClothingAssets().Num());
			J->SetNumberField(TEXT("bound"), Bound);
			J->SetArrayField(TEXT("lines"), StrArray(Lines));
			Sizes.Add(MakeShared<FJsonValueObject>(J));
			UE_LOGF(LogMwhWardrobeData, Display, "MWH cloth %ls %ls: %d particles, %d held, %d clothing assets bound", *Name, *SizeName, Source.Positions.Num(), Held, Bound);
		}
		Report->SetArrayField(TEXT("sizes"), Sizes);
		Report->SetArrayField(TEXT("materials_changed"), StrArray(Changed));
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		return Errors.IsEmpty() ? 0 : 1;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// The legacy garments' hidden-face maps and cloth (Docs/CONTENT_ROUND.md, "Garments round")
// ---------------------------------------------------------------------------------------------------------------------

namespace
{
	/** One LOD of a skeletal mesh as positions and triangles (every section, indices into Positions) */
	void LodGeometry(const USkeletalMesh* Mesh, int32 Lod, TArray<FVector3f>& OutPositions, TArray<int32>& OutTriangles, TArray<FVector3f>* OutNormals = nullptr)
	{
		OutPositions.Reset();
		OutTriangles.Reset();
		if (OutNormals)
		{
			OutNormals->Reset();
		}
		const FSkeletalMeshModel* Model = Mesh ? Mesh->GetImportedModel() : nullptr;
		if (!Model || !Model->LODModels.IsValidIndex(Lod))
		{
			return;
		}
		const FSkeletalMeshLODModel& LodModel = Model->LODModels[Lod];
		for (const FSkelMeshSection& Section : LodModel.Sections)
		{
			const int32 Base = OutPositions.Num();
			for (const FSoftSkinVertex& Vertex : Section.SoftVertices)
			{
				OutPositions.Add(Vertex.Position);
				if (OutNormals)
				{
					OutNormals->Add(FVector3f(Vertex.TangentZ.X, Vertex.TangentZ.Y, Vertex.TangentZ.Z));
				}
			}
			for (uint32 Triangle = 0; Triangle < Section.NumTriangles; ++Triangle)
			{
				for (int32 Corner = 0; Corner < 3; ++Corner)
				{
					OutTriangles.Add(Base + int32(LodModel.IndexBuffer[Section.BaseIndex + Triangle * 3 + Corner]) - int32(Section.BaseVertexIndex));
				}
			}
		}
	}

	struct FHiddenMapRule
	{
		int32 Size = 1024;
		/** How far inside the body a ray starts (cloth cut for a body sits in its skin a little), and how far outside the body it may find the cloth (cm) */
		float InsetCm = 1.f;
		float ReachCm = 5.f;
		/** The cloth must face the way the ray goes: a garment's outer face that looks back at the ray is another part of the body's cloth, not the
		 *  cloth over this skin (the inner arm against the torso of a short-sleeved top) */
		float MinFacing = 0.3f;
		/** Mesh rings (edges) of the body from skin the garment does not cover: the map is 1 there and falls to 0 over this many rings, so the
		 *  skin right at the garment's edge stays, the skin well under it goes */
		int32 Rings = 3;
		/** Skin within this many cm of an open edge of the cloth is kept (0: no margin) */
		float EdgeMarginCm = 1.5f;
		/** A patch of skin no ray found the cloth from, with covered skin all round it, is under the cloth too when it is smaller than this (cm2; 0: not): the crease under a
		 *  breast, the groin and the back of a knee face no cloth within reach, and their skin came through the garment in a walk. Skin cut off by the mesh's own edge
		 *  (the neck) is no such patch; an ankle and a foot are larger */
		float FillCm2 = 250.f;
		/** A patch whose every point lies within this many cm of the body's lowest point is on the foot and never filled (-FootFill=12 for a sandal: the skin
		 *  between its straps is open; with the fill the Flip-Flops' toes and instep were culled, Docs/CYCLE7.md, Quick fixes); 0: feet filled as any patch */
		float FootCm = 0.f;
		/** The map's value on skin the caller keeps under the cloth (the underarm). 1: whole, as skin no cloth covers, and it comes through the cloth where the body
		 *  folds (the armpit's fold of a heavy body bent forward, the breast against the arm; Docs/CYCLE7.md, Tissue and clipping). Under the keep value (0.9): kept and
		 *  drawn in under the cloth, as far as the value says (the Creator's shrink), and the rings count from skin no cloth covers alone */
		float KeptValue = 1.f;
		/** The texture is read as sRGB: the pixels are stored encoded, so that the material reads the values */
		bool bSrgb = true;
	};

	/** A hidden-face map's pixels from a value per body vertex (1 the skin is kept, 0 culled, between: drawn in), Size x Size bytes, row 0 at v = 0. Returns how many are culled */
	int32 RasterHiddenFaceMap(TConstArrayView<uint32> BodyIndices, TConstArrayView<FVector2f> BodyUv, TConstArrayView<float> Value, int32 Size, bool bSrgb, TArray<uint8>& OutPixels)
	{
		// the values over the body's triangles in UV space (a pixel the triangles of two vertices' values share keeps the larger: skin is kept
		// where in doubt); pixels no triangle reaches take their neighbours' values
		TArray<float> Image;
		Image.Init(-1.f, Size * Size);
		for (int32 At = 0; At + 2 < BodyIndices.Num(); At += 3)
		{
			FVector2f Px[3];
			float V[3];
			// (the body's UVs sit in a tile of their own, u in 1..2: a map is read wrapped; the triangle moves into 0..1 as a whole)
			const FVector2f Tile(FMath::FloorToFloat(FMath::Min3(BodyUv[BodyIndices[At]].X, BodyUv[BodyIndices[At + 1]].X, BodyUv[BodyIndices[At + 2]].X)),
				FMath::FloorToFloat(FMath::Min3(BodyUv[BodyIndices[At]].Y, BodyUv[BodyIndices[At + 1]].Y, BodyUv[BodyIndices[At + 2]].Y)));
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				const int32 Vertex = int32(BodyIndices[At + Corner]);
				Px[Corner] = FVector2f((BodyUv[Vertex].X - Tile.X) * Size, (BodyUv[Vertex].Y - Tile.Y) * Size);
				V[Corner] = Value[Vertex];
			}
			const float Area = (Px[1].X - Px[0].X) * (Px[2].Y - Px[0].Y) - (Px[2].X - Px[0].X) * (Px[1].Y - Px[0].Y);
			if (FMath::Abs(Area) < 1.e-6f)
			{
				continue;
			}
			const int32 X0 = FMath::Clamp(FMath::FloorToInt32(FMath::Min3(Px[0].X, Px[1].X, Px[2].X)) - 1, 0, Size - 1), X1 = FMath::Clamp(FMath::CeilToInt32(FMath::Max3(Px[0].X, Px[1].X, Px[2].X)) + 1, 0, Size - 1);
			const int32 Y0 = FMath::Clamp(FMath::FloorToInt32(FMath::Min3(Px[0].Y, Px[1].Y, Px[2].Y)) - 1, 0, Size - 1), Y1 = FMath::Clamp(FMath::CeilToInt32(FMath::Max3(Px[0].Y, Px[1].Y, Px[2].Y)) + 1, 0, Size - 1);
			for (int32 Y = Y0; Y <= Y1; ++Y)
			{
				for (int32 X = X0; X <= X1; ++X)
				{
					const FVector2f C(X + 0.5f, Y + 0.5f);
					// barycentric weights, and each edge's distance in pixels (a pixel up to 0.6 outside counts: the triangle's border pixels)
					float W[3];
					bool bIn = true;
					for (int32 Corner = 0; Corner < 3 && bIn; ++Corner)
					{
						const FVector2f& A = Px[(Corner + 1) % 3];
						const FVector2f& B = Px[(Corner + 2) % 3];
						const float Edge = ((B.X - A.X) * (C.Y - A.Y) - (C.X - A.X) * (B.Y - A.Y)) / Area;
						W[Corner] = Edge;
						const float Length = FVector2f::Distance(A, B);
						bIn = Edge * FMath::Abs(Area) / FMath::Max(Length, 1.e-6f) >= -0.6f;
					}
					if (!bIn)
					{
						continue;
					}
					float Sum = 0.f;
					for (float& Weight : W)
					{
						Weight = FMath::Max(Weight, 0.f);
						Sum += Weight;
					}
					const float Interpolated = Sum > 0.f ? (W[0] * V[0] + W[1] * V[1] + W[2] * V[2]) / Sum : (V[0] + V[1] + V[2]) / 3.f;
					float& Pixel = Image[Y * Size + X];
					Pixel = FMath::Max(Pixel, Interpolated);
				}
			}
		}
		for (int32 Pass = 0; Pass < 12; ++Pass)
		{
			TArray<float> Next = Image;
			for (int32 Y = 0; Y < Size; ++Y)
			{
				for (int32 X = 0; X < Size; ++X)
				{
					if (Image[Y * Size + X] >= 0.f)
					{
						continue;
					}
					float Best = -1.f;
					for (int32 Dy = -1; Dy <= 1; ++Dy)
					{
						for (int32 Dx = -1; Dx <= 1; ++Dx)
						{
							const int32 Nx = X + Dx, Ny = Y + Dy;
							if (Nx >= 0 && Ny >= 0 && Nx < Size && Ny < Size)
							{
								Best = FMath::Max(Best, Image[Ny * Size + Nx]);
							}
						}
					}
					Next[Y * Size + X] = Best;
				}
			}
			Image = MoveTemp(Next);
		}
		OutPixels.SetNumUninitialized(Size * Size);
		int32 Black = 0;
		for (int32 I = 0; I < Size * Size; ++I)
		{
			const float V = Image[I] < 0.f ? 1.f : Image[I];
			// (a texture that is sRGB reads back as the value to the power 2.2: stored as its power 1/2.2, the material sees the value)
			OutPixels[I] = uint8(FMath::Clamp(FMath::RoundToInt32((bSrgb ? FMath::Pow(V, 1.f / 2.2f) : V) * 255.f), 0, 255));
			Black += V <= 0.1f ? 1 : 0;
		}
		return Black;
	}

	/**
	 * A hidden-face map (the Creator's: a body skin's UV image, 1 where the skin is kept and 0 where it is culled, the shades between shrinking
	 * the skin: FHiddenFaceMapSettings) from a garment's geometry against the body it was cut for. A body vertex is covered when the cloth lies
	 * over it (a ray along its outward normal finds a garment triangle that faces outward), the map is rasterised from the vertices' values
	 * over the body's triangles in UV space. Pixels: Size x Size bytes, row 0 at v = 0.
	 */
	bool MakeHiddenFaceMap(TConstArrayView<FVector3f> BodyPositions, TConstArrayView<uint32> BodyIndices, TConstArrayView<FVector2f> BodyUv,
		TConstArrayView<FVector3f> GarmentPositions, TConstArrayView<int32> GarmentTriangles, TConstArrayView<FVector3f> GarmentNormals, const FHiddenMapRule& Rule,
		TConstArrayView<uint8> KeepSkin, TArray<uint8>& OutPixels, TSharedRef<FJsonObject>& J)
	{
		const int32 NumVertices = BodyPositions.Num();
		if (NumVertices == 0 || BodyUv.Num() != NumVertices || BodyIndices.Num() < 3 || GarmentTriangles.Num() < 3)
		{
			return false;
		}
		// the body's vertices welded by place (a UV seam splits a vertex: both sides are one point of the skin)
		TMap<FIntVector, int32> AtPlace;
		TArray<int32> Welded;
		Welded.SetNumUninitialized(NumVertices);
		TArray<FVector3f> Points;
		for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
		{
			const FVector3f P = BodyPositions[Vertex];
			const FIntVector Place(FMath::RoundToInt32(P.X * 100.f), FMath::RoundToInt32(P.Y * 100.f), FMath::RoundToInt32(P.Z * 100.f));
			const int32* Found = AtPlace.Find(Place);
			Welded[Vertex] = Found ? *Found : AtPlace.Add(Place, Points.Add(P));
		}
		const int32 NumPoints = Points.Num();
		TArray<FVector3f> Normals;
		Normals.Init(FVector3f::ZeroVector, NumPoints);
		TArray<TArray<int32>> Neighbors;
		Neighbors.SetNum(NumPoints);
		for (int32 At = 0; At + 2 < BodyIndices.Num(); At += 3)
		{
			const int32 A = Welded[BodyIndices[At]], B = Welded[BodyIndices[At + 1]], C = Welded[BodyIndices[At + 2]];
			// (Unreal's front faces wind clockwise: (C - A) x (B - A) points out)
			const FVector3f N = FVector3f::CrossProduct(Points[C] - Points[A], Points[B] - Points[A]);
			Normals[A] += N;
			Normals[B] += N;
			Normals[C] += N;
			const int32 T[3] = { A, B, C };
			for (int32 E = 0; E < 3; ++E)
			{
				if (T[E] != T[(E + 1) % 3])
				{
					Neighbors[T[E]].AddUnique(T[(E + 1) % 3]);
					Neighbors[T[(E + 1) % 3]].AddUnique(T[E]);
				}
			}
		}
		// the garment as a mesh for ray casts; which way a triangle faces is its vertices' normals' (the old meshes' triangles do not all wind as the
		// engine's do: the material draws both sides)
		UE::Geometry::FDynamicMesh3 Garment;
		for (const FVector3f& P : GarmentPositions)
		{
			Garment.AppendVertex(FVector3d(P));
		}
		TArray<FVector3d> Facing;
		for (int32 At = 0; At + 2 < GarmentTriangles.Num(); At += 3)
		{
			const int32 Tid = Garment.AppendTriangle(GarmentTriangles[At], GarmentTriangles[At + 2], GarmentTriangles[At + 1]);
			if (Tid >= 0)
			{
				if (Facing.Num() <= Tid)
				{
					Facing.SetNumZeroed(Tid + 1);
				}
				Facing[Tid] = FVector3d(GarmentNormals[GarmentTriangles[At]] + GarmentNormals[GarmentTriangles[At + 1]] + GarmentNormals[GarmentTriangles[At + 2]]).GetSafeNormal();
			}
		}
		if (Garment.TriangleCount() == 0)
		{
			return false;
		}
		const UE::Geometry::FDynamicMeshAABBTree3 Tree(&Garment);
		TArray<uint8> Covered, Seen;
		Covered.Init(0, NumPoints);
		Seen.Init(0, NumPoints);
		ParallelFor(NumPoints, [&](int32 Point)
			{
				const FVector3f Normal = Normals[Point].GetSafeNormal();
				if (Normal.IsNearlyZero())
				{
					return;
				}
				const FVector3d Direction(Normal);
				UE::Geometry::IMeshSpatial::FQueryOptions Options;
				Options.MaxDistance = double(Rule.InsetCm + Rule.ReachCm);
				const FRay3d Ray(FVector3d(Points[Point]) - Direction * double(Rule.InsetCm), Direction);
				double T = 0.0;
				int32 Hit = INDEX_NONE;
				Seen[Point] = Tree.FindNearestHitTriangle(Ray, T, Hit, Options) ? 1 : 0;
				Options.TriangleFilterF = [&](int Triangle) { return Facing.IsValidIndex(Triangle) && FVector3d::DotProduct(Facing[Triangle], Direction) > double(Rule.MinFacing); };
				Covered[Point] = Tree.FindNearestHitTriangle(Ray, T, Hit, Options) ? 1 : 0;
			});
		int32 SeenCount = 0;
		for (const uint8 S : Seen)
		{
			SeenCount += S;
		}
		J->SetNumberField(TEXT("rays_hit_any_face"), SeenCount);
		if (Rule.FillCm2 > 0.f)
		{
			TArray<float> PointArea;
			PointArea.Init(0.f, NumPoints);
			TMap<uint64, int32> BodyEdges;
			for (int32 At = 0; At + 2 < BodyIndices.Num(); At += 3)
			{
				const int32 T[3] = { Welded[BodyIndices[At]], Welded[BodyIndices[At + 1]], Welded[BodyIndices[At + 2]] };
				const float Third = FVector3f::CrossProduct(Points[T[1]] - Points[T[0]], Points[T[2]] - Points[T[0]]).Size() / 6.f;
				for (int32 E = 0; E < 3; ++E)
				{
					PointArea[T[E]] += Third;
					const int32 A = T[E], B = T[(E + 1) % 3];
					if (A != B)
					{
						++BodyEdges.FindOrAdd((uint64(FMath::Min(A, B)) << 32) | uint64(FMath::Max(A, B)));
					}
				}
			}
			TArray<uint8> AtMeshEdge;
			AtMeshEdge.Init(0, NumPoints);
			for (const TPair<uint64, int32>& Edge : BodyEdges)
			{
				if (Edge.Value == 1)
				{
					AtMeshEdge[int32(Edge.Key >> 32)] = 1;
					AtMeshEdge[int32(Edge.Key & 0xffffffffu)] = 1;
				}
			}
			TArray<uint8> Visited;
			Visited.Init(0, NumPoints);
			TArray<int32> Patch;
			int32 Filled = 0, Patches = 0, FootPatches = 0;
			float LowestZ = FLT_MAX;
			for (const FVector3f& P : Points)
			{
				LowestZ = FMath::Min(LowestZ, P.Z);
			}
			float FilledArea = 0.f;
			for (int32 Seed = 0; Seed < NumPoints; ++Seed)
			{
				if (Covered[Seed] || Visited[Seed] || Neighbors[Seed].IsEmpty())
				{
					continue;
				}
				Patch.Reset();
				Patch.Add(Seed);
				Visited[Seed] = 1;
				float Area = 0.f;
				bool bEdge = false;
				float PatchTop = -FLT_MAX;
				for (int32 Head = 0; Head < Patch.Num(); ++Head)
				{
					Area += PointArea[Patch[Head]];
					PatchTop = FMath::Max(PatchTop, Points[Patch[Head]].Z);
					bEdge = bEdge || AtMeshEdge[Patch[Head]];
					for (const int32 Next : Neighbors[Patch[Head]])
					{
						if (!Covered[Next] && !Visited[Next])
						{
							Visited[Next] = 1;
							Patch.Add(Next);
						}
					}
				}
				const bool bFoot = Rule.FootCm > 0.f && PatchTop < LowestZ + Rule.FootCm;
				FootPatches += bFoot && !bEdge && Area < Rule.FillCm2 ? 1 : 0;
				if (!bEdge && !bFoot && Area < Rule.FillCm2)
				{
					for (const int32 Point : Patch)
					{
						Covered[Point] = 1;
					}
					Filled += Patch.Num();
					FilledArea += Area;
					++Patches;
				}
			}
			J->SetNumberField(TEXT("filled_points"), Filled);
			J->SetNumberField(TEXT("filled_patches"), Patches);
			J->SetNumberField(TEXT("filled_cm2"), FilledArea);
			J->SetNumberField(TEXT("foot_patches_kept"), FootPatches);
		}
		// Skin the caller keeps whatever the cloth does (the underarm: with the arms raised the cloth opens there, and what it opens on must be skin)
		int32 KeptByCaller = 0;
		TArray<uint8> KeptUnder;
		KeptUnder.Init(0, NumPoints);
		if (KeepSkin.Num() == NumVertices)
		{
			const bool bDrawnIn = Rule.KeptValue < 1.f;
			for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
			{
				if (KeepSkin[Vertex] && Covered[Welded[Vertex]] && !KeptUnder[Welded[Vertex]])
				{
					// (drawn in: it stays covered for the rings, and its value has a floor further down. 2: open skin whatever that value is, a sandal's toes)
					KeptUnder[Welded[Vertex]] = 1;
					Covered[Welded[Vertex]] = bDrawnIn && KeepSkin[Vertex] != 2 ? 1 : 0;
					++KeptByCaller;
				}
			}
			J->SetNumberField(TEXT("kept_by_rule"), KeptByCaller);
		}
		// Skin near an open edge of the cloth stays: the hem, the cuffs, the neckline, and the seams between panels that a pose opens (the sleeve's
		// edge and the torso's at the underarm: with the arms raised the gap between them shows the skin, and the background if that were culled)
		if (Rule.EdgeMarginCm > 0.f)
		{
			TMap<FIntVector, int32> GarmentAt;
			TArray<int32> Merged;
			Merged.SetNumUninitialized(GarmentPositions.Num());
			TArray<FVector3f> GarmentPoints;
			for (int32 V = 0; V < GarmentPositions.Num(); ++V)
			{
				const FVector3f P = GarmentPositions[V];
				const FIntVector Place(FMath::RoundToInt32(P.X * 100.f), FMath::RoundToInt32(P.Y * 100.f), FMath::RoundToInt32(P.Z * 100.f));
				const int32* Found = GarmentAt.Find(Place);
				Merged[V] = Found ? *Found : GarmentAt.Add(Place, GarmentPoints.Add(P));
			}
			TMap<uint64, int32> EdgeUses;
			for (int32 At = 0; At + 2 < GarmentTriangles.Num(); At += 3)
			{
				for (int32 E = 0; E < 3; ++E)
				{
					const int32 A = Merged[GarmentTriangles[At + E]], B = Merged[GarmentTriangles[At + (E + 1) % 3]];
					if (A != B)
					{
						++EdgeUses.FindOrAdd((uint64(FMath::Min(A, B)) << 32) | uint64(FMath::Max(A, B)));
					}
				}
			}
			// (the open edges, as points along them every 3 mm, in a grid of the margin's cells)
			const float Cell = Rule.EdgeMarginCm;
			TMap<FIntVector, TArray<FVector3f>> EdgeGrid;
			for (const TPair<uint64, int32>& Edge : EdgeUses)
			{
				if (Edge.Value != 1)
				{
					continue;
				}
				const FVector3f A = GarmentPoints[int32(Edge.Key >> 32)], B = GarmentPoints[int32(Edge.Key & 0xffffffffu)];
				const int32 Steps = FMath::Max(1, FMath::CeilToInt32(FVector3f::Distance(A, B) / 0.3f));
				for (int32 Step = 0; Step <= Steps; ++Step)
				{
					const FVector3f P = FMath::Lerp(A, B, float(Step) / float(Steps));
					EdgeGrid.FindOrAdd(FIntVector(FMath::FloorToInt32(P.X / Cell), FMath::FloorToInt32(P.Y / Cell), FMath::FloorToInt32(P.Z / Cell))).Add(P);
				}
			}
			int32 Kept = 0;
			for (int32 Point = 0; Point < NumPoints; ++Point)
			{
				if (!Covered[Point])
				{
					continue;
				}
				const FIntVector Centre(FMath::FloorToInt32(Points[Point].X / Cell), FMath::FloorToInt32(Points[Point].Y / Cell), FMath::FloorToInt32(Points[Point].Z / Cell));
				bool bNear = false;
				for (int32 Dz = -1; Dz <= 1 && !bNear; ++Dz)
				{
					for (int32 Dy = -1; Dy <= 1 && !bNear; ++Dy)
					{
						for (int32 Dx = -1; Dx <= 1 && !bNear; ++Dx)
						{
							if (const TArray<FVector3f>* Samples = EdgeGrid.Find(Centre + FIntVector(Dx, Dy, Dz)))
							{
								for (const FVector3f& S : *Samples)
								{
									if (FVector3f::DistSquared(S, Points[Point]) < Rule.EdgeMarginCm * Rule.EdgeMarginCm)
									{
										bNear = true;
										break;
									}
								}
							}
						}
					}
				}
				if (bNear)
				{
					Covered[Point] = 0;
					++Kept;
				}
			}
			J->SetNumberField(TEXT("kept_near_open_edges"), Kept);
		}
		// the rings from skin the garment does not cover (a breadth-first walk over the welded body's edges)
		TArray<int32> Ring;
		Ring.Init(Rule.Rings, NumPoints);
		TArray<int32> Queue;
		for (int32 Point = 0; Point < NumPoints; ++Point)
		{
			if (!Covered[Point])
			{
				Ring[Point] = 0;
				Queue.Add(Point);
			}
		}
		for (int32 Head = 0; Head < Queue.Num(); ++Head)
		{
			const int32 Point = Queue[Head];
			if (Ring[Point] + 1 >= Rule.Rings)
			{
				continue;
			}
			for (const int32 Next : Neighbors[Point])
			{
				if (Ring[Next] > Ring[Point] + 1)
				{
					Ring[Next] = Ring[Point] + 1;
					Queue.Add(Next);
				}
			}
		}
		int32 CoveredCount = 0, HiddenCount = 0;
		TArray<float> Value;
		Value.SetNumUninitialized(NumPoints);
		for (int32 Point = 0; Point < NumPoints; ++Point)
		{
			Value[Point] = FMath::Clamp(1.f - float(Ring[Point]) / float(Rule.Rings), 0.f, 1.f);
			if (KeptUnder[Point] && Rule.KeptValue < 1.f)
			{
				Value[Point] = FMath::Max(Value[Point], Rule.KeptValue);
			}
			CoveredCount += Covered[Point];
			HiddenCount += Value[Point] <= 0.f ? 1 : 0;
		}
		TArray<float> VertexValue;
		VertexValue.SetNumUninitialized(NumVertices);
		for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
		{
			VertexValue[Vertex] = Value[Welded[Vertex]];
		}
		const int32 Size = Rule.Size;
		const int32 Black = RasterHiddenFaceMap(BodyIndices, BodyUv, VertexValue, Size, Rule.bSrgb, OutPixels);
		J->SetNumberField(TEXT("body_points"), NumPoints);
		J->SetNumberField(TEXT("covered_points"), CoveredCount);
		J->SetNumberField(TEXT("hidden_points"), HiddenCount);
		J->SetNumberField(TEXT("culled_pixels_pct"), 100.0 * Black / double(Size * Size));
		return true;
	}

	/** A size's hidden-face map as a texture beside its data. It takes the settings of the Creator's map (Template: the skin material's sampler was made for it), at its own size */
	UTexture2D* SaveHiddenFaceMap(const UMwhOutfitSizeData& Data, const FString& Template, int32 Size, const TArray<uint8>& Pixels, TArray<FString>& Errors)
	{
		const FString Package = Data.GetOutermost()->GetName();
		const FString Dest = FPackageName::GetLongPackagePath(Package) / (TEXT("T_HiddenBody_") + FPackageName::GetShortName(Package).RightChop(3));
		UTexture2D* Map = LoadObject<UTexture2D>(nullptr, *ObjectPath(Dest));
		if (!Map)
		{
			Map = Cast<UTexture2D>(UEditorAssetLibrary::DuplicateAsset(Template, Dest));
		}
		if (!Map)
		{
			Errors.Add(TEXT("cannot make the texture ") + Dest);
			return nullptr;
		}
		Map->Modify();
		Map->PreEditChange(nullptr);
		Map->Source.Init(Size, Size, 1, 1, TSF_G8, Pixels.GetData());
		Map->MipGenSettings = TMGS_FromTextureGroup;
		Map->MaxTextureSize = 0;
		Map->NeverStream = true;
		Map->VirtualTextureStreaming = false;
		Map->PostEditChange();
		if (!MwhEditor::SaveAsset(Map))
		{
			Errors.Add(TEXT("cannot save ") + Dest);
			return nullptr;
		}
		return Map;
	}

	/**
	 * The vertices of a garment that lie in a stack of layers: another vertex within Reach cm and at least MinGap cm away, across the cloth (the vector to
	 * it lies along this vertex's normal, so it is not a neighbour in the same sheet): a placket, a pocket sewn on, a folded hem, a double collar.
	 * A simulation moves such layers by one surface and the render vertices that map onto it come out in the wrong order (grey flecks); they stay skinned.
	 */
	TArray<uint8> LayeredVertices(TConstArrayView<FVector3f> Positions, TConstArrayView<FVector3f> Normals, float ReachCm, float MinGapCm, float Perpendicular)
	{
		TArray<uint8> Out;
		Out.Init(0, Positions.Num());
		TMap<FIntVector, TArray<int32>> Grid;
		for (int32 V = 0; V < Positions.Num(); ++V)
		{
			Grid.FindOrAdd(FIntVector(FMath::FloorToInt32(Positions[V].X / ReachCm), FMath::FloorToInt32(Positions[V].Y / ReachCm), FMath::FloorToInt32(Positions[V].Z / ReachCm))).Add(V);
		}
		ParallelFor(Positions.Num(), [&](int32 V)
			{
				const FIntVector Centre(FMath::FloorToInt32(Positions[V].X / ReachCm), FMath::FloorToInt32(Positions[V].Y / ReachCm), FMath::FloorToInt32(Positions[V].Z / ReachCm));
				for (int32 Dz = -1; Dz <= 1; ++Dz)
				{
					for (int32 Dy = -1; Dy <= 1; ++Dy)
					{
						for (int32 Dx = -1; Dx <= 1; ++Dx)
						{
							if (const TArray<int32>* Items = Grid.Find(Centre + FIntVector(Dx, Dy, Dz)))
							{
								for (const int32 U : *Items)
								{
									const FVector3f D = Positions[V] - Positions[U];
									const float Length = D.Size();
									if (U != V && Length >= MinGapCm && Length <= ReachCm && FMath::Abs(FVector3f::DotProduct(D, Normals[V])) >= Perpendicular * Length)
									{
										Out[V] = 1;
										return;
									}
								}
							}
						}
					}
				}
			});
		return Out;
	}

	/** The legacy outfits of the library selected by -Only (garment names, or set:<name>; none given: all) */
	TArray<UMwhOutfit*> LegacyOutfits(const FString& OnlyText, const FString& Kind, TArray<FString>& Errors)
	{
		TArray<UMwhOutfit*> Out;
		const UMwhOutfitLibrary* Library = LoadObject<UMwhOutfitLibrary>(nullptr, *ObjectPath(FString(WardrobeRoot) / TEXT("DA_MwhOutfitLibrary")));
		if (!Library)
		{
			Errors.Add(TEXT("no outfit library (-Mode=Outfits, then LegacyGarments, first)"));
			return Out;
		}
		TArray<FString> Only;
		OnlyText.ParseIntoArray(Only, TEXT(","));
		for (const FMwhOutfitItem& Item : Library->Items)
		{
			const bool bSet = Item.Source == TEXT("Legacy look");
			const bool bGarment = Item.Source == TEXT("Legacy");
			if ((!bSet && !bGarment) || (Kind == TEXT("garments") && !bGarment) || (Kind == TEXT("sets") && !bSet))
			{
				continue;
			}
			if (!Only.IsEmpty() && !Only.Contains(Item.Name) && !Only.Contains(TEXT("set:") + Item.Name))
			{
				continue;
			}
			if (UMwhOutfit* Outfit = Item.Outfit.LoadSynchronous())
			{
				Out.Add(Outfit);
			}
		}
		return Out;
	}

	/**
	 * -Mode=LegacyHidden: each size of the legacy garments and sets gets a hidden-face map of its own, made from its mesh against the body type it
	 * was cut for (the Creator's garments come with such maps: the skin under the cloth is culled, so it cannot poke through, and the cloth need not
	 * stand off the skin by more than its own thickness). -Only=<garment|set:name,...> -Kind=garments|sets -Size=1024 -Inset= -Reach= -Rings=
	 * -Shrink=<cm: how far the skin at the edge of the hidden area is drawn in> -Template=<the Creator's body hidden-face map to take the texture settings from>
	 * -KeptValue=<the map's value on the underarm skin the cloth covers: 1 keeps it whole (until cycle 7), 0.25 keeps it drawn in by four fifths of -Shrink>
	 */
	int32 RunLegacyHidden(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		TArray<FString> Errors;
		const FString DumpDir = ParamOr(Params, TEXT("BodyDumps"), FPaths::ProjectSavedDir() / TEXT("MwhP2"));
		const FString Template = ParamOr(Params, TEXT("Template"), TEXT("/Game/MetaWebHuman/Creator/Optional/Clothing/DefaultGarment/ClothAssets/bodyShapeA/Textures/DG_BodyShapeA_BodyMask"));
		FHiddenMapRule Rule;
		Rule.Size = FCString::Atoi(*ParamOr(Params, TEXT("Size"), TEXT("1024")));
		Rule.InsetCm = FCString::Atof(*ParamOr(Params, TEXT("Inset"), TEXT("1.0")));
		Rule.ReachCm = FCString::Atof(*ParamOr(Params, TEXT("Reach"), TEXT("5.0")));
		Rule.Rings = FCString::Atoi(*ParamOr(Params, TEXT("Rings"), TEXT("3")));
		Rule.EdgeMarginCm = FCString::Atof(*ParamOr(Params, TEXT("Margin"), TEXT("0")));
		Rule.FillCm2 = FCString::Atof(*ParamOr(Params, TEXT("Fill"), TEXT("250")));
		Rule.FootCm = FCString::Atof(*ParamOr(Params, TEXT("FootFill"), TEXT("0")));
		Rule.KeptValue = FCString::Atof(*ParamOr(Params, TEXT("KeptValue"), TEXT("1")));
		const bool bOwnTops = ParamOr(Params, TEXT("OwnTops"), TEXT("1")) != TEXT("0");
		// -Cull=0: the skin under the cloth is only drawn in (-Shrink cm), never culled: a gap in the cloth then shows skin, not what lies behind it
		const bool bCull = ParamOr(Params, TEXT("Cull"), TEXT("1")) != TEXT("0");
		// -NoOwn=<garment+garment>: tops that keep the transferred weights (the hoodie's own weights tear it at the underarm with the arms raised, the shirt's
		// give it larger notches there than the transferred ones do)
		TArray<FString> NoOwn;
		ParamOr(Params, TEXT("NoOwn"), TEXT("")).ParseIntoArray(NoOwn, TEXT("+"));
		const float Shrink = FCString::Atof(*ParamOr(Params, TEXT("Shrink"), TEXT("0.3")));
		const UTexture2D* Reference = LoadObject<UTexture2D>(nullptr, *ObjectPath(Template));
		if (!Reference)
		{
			Report->SetStringField(TEXT("error"), TEXT("no template texture ") + Template);
			return 1;
		}
		Rule.bSrgb = Reference->SRGB;
		Report->SetStringField(TEXT("template_settings"), FString::Printf(TEXT("srgb=%d compression=%d size=%dx%d mips=%d filter=%d"), Reference->SRGB ? 1 : 0,
			int32(Reference->CompressionSettings), int32(Reference->Source.GetSizeX()), int32(Reference->Source.GetSizeY()), int32(Reference->Source.GetNumMips()), int32(Reference->Filter)));
		TMap<FString, TArray<FVector3f>> BodyPositions;
		TMap<FString, TArray<uint32>> BodyIndices;
		TMap<FString, TArray<FVector2f>> BodyUvs;
		TMap<FString, TArray<uint8>> Underarm;
		TArray<TSharedPtr<FJsonValue>> Done;
		const double Start = FPlatformTime::Seconds();
		// The underarm, where the skin is kept: where the body's skin weights are shared by the upper arm and the torso (a quarter at least each; the elbow, shared with the forearm, is not it)
		// and the surface does not face up (the top of the shoulder is covered). Until cycle 6's fix round 1 every clavicle bone counted as the arm's, clavicle_pec_l and _r
		// among them, which carry the breasts: the whole chest and the shoulder blades were kept under every top, and came through it in a run. The body's weights are one set for
		// every body type (mwh.outfitdump's _bodyweights.bin and _bones.txt, kept in the dump folder as body_weights.bin and body_bones.txt: 12 bone indices
		// of 4 bytes, then 12 weights of 1 byte, per LOD0 render vertex)
		TArray<uint8> BodyWeightBytes;
		// (A sandal's toes, -FootFill: they stand on its sole and are seen from the side. Drawn 8 mm into themselves as covered skin they ended in a torn edge above the sole)
		TSet<int32> MobileBones, TorsoBones, ToeBones;
		if (ParamOr(Params, TEXT("Underarm"), TEXT("1")) != TEXT("0") && FFileHelper::LoadFileToArray(BodyWeightBytes, *(DumpDir / TEXT("body_weights.bin"))))
		{
			FString BoneText;
			FFileHelper::LoadFileToString(BoneText, *(DumpDir / TEXT("body_bones.txt")));
			TArray<FString> Lines;
			BoneText.ParseIntoArrayLines(Lines);
			for (const FString& Line : Lines)
			{
				TArray<FString> Cells;
				Line.ParseIntoArray(Cells, TEXT("\t"));
				if (Cells.Num() >= 2 && Cells[1].StartsWith(TEXT("upperarm")))
				{
					MobileBones.Add(FCString::Atoi(*Cells[0]));
				}
				else if (Cells.Num() >= 2 && (Cells[1].StartsWith(TEXT("clavicle")) || Cells[1].StartsWith(TEXT("spine"))))
				{
					TorsoBones.Add(FCString::Atoi(*Cells[0]));
				}
				else if (Cells.Num() >= 2 && Rule.FootCm > 0.f && Cells[1].Contains(TEXT("toe_")))
				{
					ToeBones.Add(FCString::Atoi(*Cells[0]));
				}
			}
		}
		for (UMwhOutfit* Outfit : LegacyOutfits(ParamOr(Params, TEXT("Only"), TEXT("")), ParamOr(Params, TEXT("Kind"), TEXT("")), Errors))
		{
			for (FMwhOutfitSize& Size : Outfit->Sizes)
			{
				const FString& Type = Size.Name;
				if (!BodyPositions.Contains(Type) && !(LoadBodyDumpArray(DumpDir, Type, TEXT("pos"), BodyPositions.Add(Type)) && LoadBodyDumpArray(DumpDir, Type, TEXT("idx"), BodyIndices.Add(Type))
					&& LoadBodyDumpArray(DumpDir, Type, TEXT("uv"), BodyUvs.Add(Type))))
				{
					Errors.Add(TEXT("no body dump for ") + Type + TEXT(" in ") + DumpDir);
					continue;
				}
				if (!Underarm.Contains(Type) && !MobileBones.IsEmpty() && BodyWeightBytes.Num() == BodyPositions[Type].Num() * 60)
				{
					const TArray<FVector3f>& P = BodyPositions[Type];
					const TArray<uint32>& I = BodyIndices[Type];
					TArray<FVector3f> Normals;
					Normals.Init(FVector3f::ZeroVector, P.Num());
					for (int32 At = 0; At + 2 < I.Num(); At += 3)
					{
						const FVector3f N = FVector3f::CrossProduct(P[I[At + 2]] - P[I[At]], P[I[At + 1]] - P[I[At]]);
						Normals[I[At]] += N;
						Normals[I[At + 1]] += N;
						Normals[I[At + 2]] += N;
					}
					TArray<uint8>& Flags = Underarm.Add(Type);
					Flags.Init(0, P.Num());
					for (int32 V = 0; V < P.Num(); ++V)
					{
						float Mobile = 0.f, Torso = 0.f, Toe = 0.f;
						for (int32 Influence = 0; Influence < 12; ++Influence)
						{
							uint32 Bone;
							FMemory::Memcpy(&Bone, &BodyWeightBytes[V * 60 + Influence * 4], 4);
							const float Share = float(BodyWeightBytes[V * 60 + 48 + Influence]) / 255.f;
							Mobile += MobileBones.Contains(int32(Bone)) ? Share : 0.f;
							Torso += TorsoBones.Contains(int32(Bone)) ? Share : 0.f;
							Toe += ToeBones.Contains(int32(Bone)) ? Share : 0.f;
						}
						Flags[V] = Toe >= 0.25f ? 2 : Mobile >= 0.25f && Torso >= 0.25f && Normals[V].GetSafeNormal().Z < 0.3f ? 1 : 0;
					}
				}
				UMwhOutfitSizeData* Data = Size.Data.LoadSynchronous();
				USkeletalMesh* Mesh = Data ? Data->Mesh.Get() : nullptr;
				if (!Mesh)
				{
					Errors.Add(TEXT("no mesh for ") + Outfit->Name + TEXT(" ") + Type);
					continue;
				}
				FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
				TArray<FVector3f> GarmentPositions, GarmentNormals;
				TArray<int32> GarmentTriangles;
				LodGeometry(Mesh, 0, GarmentPositions, GarmentTriangles, &GarmentNormals);
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("outfit"), Outfit->Name);
				J->SetStringField(TEXT("size"), Type);
				TArray<uint8> Pixels;
				if (!MakeHiddenFaceMap(BodyPositions[Type], BodyIndices[Type], BodyUvs[Type], GarmentPositions, GarmentTriangles, GarmentNormals, Rule,
					Underarm.Contains(Type) ? TConstArrayView<uint8>(Underarm[Type]) : TConstArrayView<uint8>(), Pixels, J))
				{
					Errors.Add(TEXT("no hidden-face map for ") + Outfit->Name + TEXT(" ") + Type);
					continue;
				}
				if (const FString DebugFolder = ParamOr(Params, TEXT("DebugPng"), TEXT("")); !DebugFolder.IsEmpty())
				{
					FImage Image;
					Image.Init(Rule.Size, Rule.Size, ERawImageFormat::G8);
					FMemory::Memcpy(Image.RawData.GetData(), Pixels.GetData(), Pixels.Num());
					FImageUtils::SaveImageByExtension(*(DebugFolder / (Outfit->Name + TEXT("_") + Type + TEXT(".png"))), Image);
				}
				UTexture2D* Map = SaveHiddenFaceMap(*Data, Template, Rule.Size, Pixels, Errors);
				if (!Map)
				{
					continue;
				}
				Data->BodyHiddenFaces = Map;
				MwhEditor::SaveAsset(Data);
				Done.Add(MakeShared<FJsonValueObject>(J));
				UE_LOGF(LogMwhWardrobeData, Display, "MWH hidden %ls %ls: %d of %d skin points covered (%d hit by a ray from any side; %d in %d patches filled, %.0f cm2), %d hidden, %.1f %% of the map culled; garment %d vertices %d triangles (%.0f s)", *Outfit->Name, *Type,
					int32(J->GetNumberField(TEXT("covered_points"))), int32(J->GetNumberField(TEXT("body_points"))), int32(J->GetNumberField(TEXT("rays_hit_any_face"))),
					Rule.FillCm2 > 0.f ? int32(J->GetNumberField(TEXT("filled_points"))) : 0, Rule.FillCm2 > 0.f ? int32(J->GetNumberField(TEXT("filled_patches"))) : 0, Rule.FillCm2 > 0.f ? J->GetNumberField(TEXT("filled_cm2")) : 0.0,
					int32(J->GetNumberField(TEXT("hidden_points"))), J->GetNumberField(TEXT("culled_pixels_pct")), GarmentPositions.Num(), GarmentTriangles.Num() / 3, FPlatformTime::Seconds() - Start);
			}
			Outfit->HiddenFaceSettings = FVector3f(bCull ? 0.1f : -0.01f, 0.9f, Shrink);
			// the slots that skin with the garment's own weights: with the skin culled under it a top need not follow the body's corrective joints, and the
			// weights it was rigged with meet at the underarm (a top: all its slots; a set: its top's)
			Outfit->OwnWeightSlots.Reset();
			// (a set is named for its garments: "f_med_nrw_Hoodie_Jeans_Flats")
			const bool bKeepsTransferred = NoOwn.ContainsByPredicate([&Outfit](const FString& Garment) { return Outfit->Name == Garment || Outfit->Name.Contains(TEXT("_") + Garment + TEXT("_")); });
			if (bOwnTops && Outfit->LegacySlot == TEXT("Top") && !bKeepsTransferred)
			{
				const UMwhOutfitSizeData* First = !Outfit->Sizes.IsEmpty() ? Outfit->Sizes[0].Data.LoadSynchronous() : nullptr;
				for (int32 Slot = 0; First && First->Mesh && Slot < First->Mesh->GetMaterials().Num(); ++Slot)
				{
					Outfit->OwnWeightSlots.Add(Slot);
				}
			}
			else if (bOwnTops && Outfit->LegacySlot == TEXT("Set") && !bKeepsTransferred)
			{
				for (const FMwhMaterialParam& Param : Outfit->Params.Params)
				{
					if (Param.Category == TEXT("Top"))
					{
						for (const int32 Slot : Param.SlotIndices)
						{
							Outfit->OwnWeightSlots.AddUnique(Slot);
						}
					}
				}
			}
			MwhEditor::SaveAsset(Outfit);
		}
		Report->SetArrayField(TEXT("maps"), Done);
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		return Errors.IsEmpty() ? 0 : 1;
	}

	/**
	 * -Mode=LegacyWhole [-Only=] [-Kind=garments|sets]: LOD 0 of legacy garments made before cycle 7a built again with every triangle of its mesh description (they were built at
	 * half: BuildWhole). Their cloth is bound to the old LOD 0: -Mode=LegacyCloth after it, for the garments that have one
	 */
	int32 RunLegacyWhole(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		TArray<FString> Errors, Lines;
		for (UMwhOutfit* Outfit : LegacyOutfits(ParamOr(Params, TEXT("Only"), TEXT("")), ParamOr(Params, TEXT("Kind"), TEXT("")), Errors))
		{
			for (FMwhOutfitSize& Size : Outfit->Sizes)
			{
				UMwhOutfitSizeData* Data = Size.Data.LoadSynchronous();
				USkeletalMesh* Mesh = Data ? Data->Mesh.Get() : nullptr;
				FSkeletalMeshLODInfo* Info = Mesh ? Mesh->GetLODInfo(0) : nullptr;
				if (!Info || !Mesh->HasMeshDescription(0))
				{
					Errors.Add(TEXT("no mesh for ") + Outfit->Name + TEXT(" ") + Size.Name);
					continue;
				}
				FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
				const int32 Before = int32(Mesh->GetImportedModel()->LODModels[0].NumVertices);
				Mesh->PreEditChange(nullptr);
				BuildWhole(*Info);
				Mesh->PostEditChange();
				FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
				Lines.Add(FString::Printf(TEXT("%s %s: %d -> %d vertices"), *Outfit->Name, *Size.Name, Before, int32(Mesh->GetImportedModel()->LODModels[0].NumVertices)));
				UE_LOGF(LogMwhWardrobeData, Display, "MWH legacy whole %ls", *Lines.Last());
				if (!MwhEditor::SaveAsset(Mesh))
				{
					Errors.Add(TEXT("cannot save ") + Mesh->GetPathName());
				}
			}
		}
		Report->SetArrayField(TEXT("sizes"), StrArray(Lines));
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		return Errors.IsEmpty() ? 0 : 1;
	}

	/**
	 * -Mode=LegacyCloth: Chaos cloth on the parts of the legacy garments that hang free (a hoodie's hem and hood, a shirt's tails, loose sleeves and
	 * legs). Each size's mesh gets clothing assets made by MwhSecondary's builder (as -Mode=Secondary makes the Default Garment's), from the mesh's
	 * own lower LOD as the simulation mesh, skinned as LOD 0 is, its limits read from the gap to the body type the size was cut for; a piece of
	 * tight cloth is left skinned, and so are the layered parts. -Only=<garment|set:name,...> -Kind=garments|sets -SimParticles=<most particles to aim
	 * for> -MinFree=<share> -FreeCm= -NoCloth=<garment+garment> (left skinned) -LayerFreeBelow=<share of the height> -Dry=1 (only the numbers)
	 */
	int32 RunLegacyCloth(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		TArray<FString> Errors, Changed;
		const FString DumpDir = ParamOr(Params, TEXT("BodyDumps"), FPaths::ProjectSavedDir() / TEXT("MwhP2"));
		const int32 SimParticles = FCString::Atoi(*ParamOr(Params, TEXT("SimParticles"), TEXT("3200")));
		FMwhSecClothBindOptions Options;
		Options.MinFreeShare = FCString::Atof(*ParamOr(Params, TEXT("MinFree"), TEXT("0.02")));
		Options.FreeCm = FCString::Atof(*ParamOr(Params, TEXT("FreeCm"), TEXT("0.5")));
		const bool bDry = ParamOr(Params, TEXT("Dry"), TEXT("0")) != TEXT("0");
		// layered cloth stays skinned (-LayerReach=0: off): the largest gap of two layers, the smallest, how much of the vector between them lies along the normal,
		// and how near a particle must be to such a vertex to be held (cm)
		const float LayerReach = FCString::Atof(*ParamOr(Params, TEXT("LayerReach"), TEXT("1.5")));
		const float LayerMinGap = FCString::Atof(*ParamOr(Params, TEXT("LayerMinGap"), TEXT("0.12")));
		const float LayerPerp = FCString::Atof(*ParamOr(Params, TEXT("LayerPerp"), TEXT("0.85")));
		const float LayerHold = FCString::Atof(*ParamOr(Params, TEXT("LayerHold"), TEXT("2.0")));
		// -LayerFreeBelow=<share>: the layered hold left off in the lowest share of the garment's height (a T-shirt's hem band is two layers like its sleeves
		// and collar: held, the hem did not move; free, the sleeves' render vertices came apart at the armpit; 0: held everywhere)
		const float LayerFreeBelow = FCString::Atof(*ParamOr(Params, TEXT("LayerFreeBelow"), TEXT("0")));
		// -LayerHoldArmShare=<share>: the layered hold kept only where the arm's bones (upperarm, lowerarm, hand) skin a particle by at least this share: the
		// sleeves, whose free render vertices came apart at the armpit; a hood and a hem band, two layers too, hang free (cycle 7: the Hoodie's hood was held
		// by this rule and its cloth did not read; 0: the hold everywhere)
		const float LayerHoldArmShare = FCString::Atof(*ParamOr(Params, TEXT("LayerHoldArmShare"), TEXT("0")));
		// -NoCloth=<garment+garment>: garments left skinned, with no clothing asset (their sets too)
		TArray<FString> NoCloth;
		ParamOr(Params, TEXT("NoCloth"), TEXT("")).ParseIntoArray(NoCloth, TEXT("+"));
		FMwhSecClothLimitRule Rule;
		// (cloth within 2 cm of the body is held: a garment cut for another body is loose or tight by a few cm where it was fitted, and the simulation of a loose
		// sweater's chest let the skin through; the free-hanging parts, a hem, a hood, loose legs, are further out than that)
		Rule.TightGap = FCString::Atof(*ParamOr(Params, TEXT("TightGap"), TEXT("2.0")));
		Rule.Gain = FCString::Atof(*ParamOr(Params, TEXT("Gain"), TEXT("1.0")));
		Rule.MostDistance = FCString::Atof(*ParamOr(Params, TEXT("Most"), TEXT("4")));
		TMap<FString, TArray<FVector3f>> BodyPositions;
		TMap<FString, TArray<uint32>> BodyIndices;
		TArray<TSharedPtr<FJsonValue>> Done;
		const double Start = FPlatformTime::Seconds();
		for (UMwhOutfit* Outfit : LegacyOutfits(ParamOr(Params, TEXT("Only"), TEXT("")), ParamOr(Params, TEXT("Kind"), TEXT("")), Errors))
		{
			// (shoes are rigid: no cloth; in a set, the material slots of its shoes are named by the colour parameters' category)
			if (Outfit->LegacySlot == TEXT("Shoes"))
			{
				continue;
			}
			TSet<int32> ShoeSlots;
			for (const FMwhMaterialParam& Param : Outfit->Params.Params)
			{
				if (Param.Category == TEXT("Shoes"))
				{
					ShoeSlots.Append(Param.SlotIndices);
				}
			}
			const bool bNoClothHere = NoCloth.ContainsByPredicate([&Outfit](const FString& Garment) { return Outfit->Name == Garment || Outfit->Name.Contains(TEXT("_") + Garment + TEXT("_")); });
			for (FMwhOutfitSize& Size : Outfit->Sizes)
			{
				const FString& Type = Size.Name;
				if (!BodyPositions.Contains(Type))
				{
					// the body, and the head that sits on it (a collar has no body under it, only the neck: without it the cloth there is loose)
					TArray<FVector3f>& Positions = BodyPositions.Add(Type);
					TArray<uint32>& Indices = BodyIndices.Add(Type);
					TArray<FVector3f> FacePositions;
					TArray<uint32> FaceIndices;
					if (!LoadBodyDumpArray(DumpDir, Type, TEXT("pos"), Positions) || !LoadBodyDumpArray(DumpDir, Type, TEXT("idx"), Indices))
					{
						Errors.Add(TEXT("no body dump for ") + Type + TEXT(" in ") + DumpDir);
						continue;
					}
					FString FacePath = DumpDir / FString::Printf(TEXT("bt_%s_face_pos.bin"), *Type);
					TArray<uint8> Bytes;
					if (FFileHelper::LoadFileToArray(Bytes, *FacePath) && Bytes.Num() % sizeof(FVector3f) == 0)
					{
						FacePositions.SetNumUninitialized(Bytes.Num() / sizeof(FVector3f));
						FMemory::Memcpy(FacePositions.GetData(), Bytes.GetData(), Bytes.Num());
						Bytes.Reset();
						if (FFileHelper::LoadFileToArray(Bytes, *(DumpDir / FString::Printf(TEXT("bt_%s_face_idx.bin"), *Type))) && Bytes.Num() % sizeof(uint32) == 0)
						{
							FaceIndices.SetNumUninitialized(Bytes.Num() / sizeof(uint32));
							FMemory::Memcpy(FaceIndices.GetData(), Bytes.GetData(), Bytes.Num());
							const uint32 Offset = uint32(Positions.Num());
							Positions.Append(FacePositions);
							for (const uint32 Index : FaceIndices)
							{
								Indices.Add(Offset + Index);
							}
						}
					}
				}
				UMwhOutfitSizeData* Data = Size.Data.LoadSynchronous();
				USkeletalMesh* Mesh = Data ? Data->Mesh.Get() : nullptr;
				const FSkeletalMeshModel* Model = Mesh ? Mesh->GetImportedModel() : nullptr;
				if (!Model || Model->LODModels.IsEmpty())
				{
					Errors.Add(TEXT("no mesh for ") + Outfit->Name + TEXT(" ") + Type);
					continue;
				}
				FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
				if (!bDry)
				{
					// (clothing made by an earlier run is taken off: it is made again)
					const TArray<TObjectPtr<UClothingAssetBase>> Old = Mesh->GetMeshClothingAssets();
					Mesh->PreEditChange(nullptr);
					for (UClothingAssetBase* Asset : Old)
					{
						if (Asset)
						{
							Asset->UnbindFromSkeletalMesh(Mesh, INDEX_NONE, INDEX_NONE);
						}
					}
					Mesh->GetMeshClothingAssets().Empty();
					Mesh->PostEditChange();
					FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
				}
				// the simulation mesh: the first LOD from the third on with few enough particles (the last one a mesh has, when it has fewer). LOD 1 is half of LOD 0, twice the
				// particles the cloth needs (LOD 0 was itself built at half until cycle 7a, and LOD 1 was what LOD 2 is now)
				int32 SimLod = FMath::Min(2, Model->LODModels.Num() - 1);
				for (; SimLod + 1 < Model->LODModels.Num() && Model->LODModels[SimLod].NumVertices > uint32(SimParticles); ++SimLod)
				{
				}
				// every bone of the mesh, in its order, as the assets' bones (the game skins the fitted particles with the body's weights by mesh bone)
				const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
				TArray<FName> AllBones;
				for (int32 Bone = 0; Bone < Ref.GetRawBoneNum(); ++Bone)
				{
					AllBones.Add(Ref.GetBoneName(Bone));
				}
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("outfit"), Outfit->Name);
				J->SetStringField(TEXT("size"), Type);
				J->SetNumberField(TEXT("sim_lod"), SimLod);
				int32 Particles = 0, Free = 0, Bound = 0, Layered = 0;
				TArray<FString> Lines;
				// (where the garment lies in layers its simulation stays held: LOD 0's vertices that do, and the particles beside them)
				TArray<FVector3f> RenderPositions, RenderNormals;
				TArray<int32> RenderTriangles;
				LodGeometry(Mesh, 0, RenderPositions, RenderTriangles, &RenderNormals);
				const TArray<uint8> LayeredRender = LayerReach > 0.f ? LayeredVertices(RenderPositions, RenderNormals, LayerReach, LayerMinGap, LayerPerp) : TArray<uint8>();
				TMap<FIntVector, TArray<int32>> LayerGrid;
				for (int32 V = 0; V < LayeredRender.Num(); ++V)
				{
					if (LayeredRender[V])
					{
						LayerGrid.FindOrAdd(FIntVector(FMath::FloorToInt32(RenderPositions[V].X / LayerHold), FMath::FloorToInt32(RenderPositions[V].Y / LayerHold), FMath::FloorToInt32(RenderPositions[V].Z / LayerHold))).Add(V);
					}
				}
				for (int32 Section = 0; Section < Model->LODModels[SimLod].Sections.Num() && !bNoClothHere; ++Section)
				{
					if (ShoeSlots.Contains(int32(Model->LODModels[SimLod].Sections[Section].MaterialIndex)))
					{
						continue;
					}
					FMwhSecClothSource Source;
					Source.Name = FString::Printf(TEXT("%s_%s_%d"), *Outfit->Name, *Type, Section);
					if (!FMwhSecClothAssetBuilder::SourceFromSkeletalSection(Mesh, SimLod, Section, Source) || !FMwhSecClothAssetBuilder::TransferSkin(Source, Mesh))
					{
						continue;
					}
					for (FClothVertBoneData& Bones : Source.BoneData)
					{
						for (int32 Influence = 0; Influence < Bones.NumInfluences; ++Influence)
						{
							Bones.BoneIndices[Influence] = uint16(FMath::Max(Ref.FindRawBoneIndex(Source.BoneNames[Bones.BoneIndices[Influence]]), 0));
						}
					}
					Source.BoneNames = AllBones;
					TArray<float> Gaps;
					FMwhSecClothAssetBuilder::Gaps(Source.Positions, BodyPositions[Type], BodyIndices[Type], Gaps);
					FMwhSecClothAssetBuilder::LimitsFromGap(Source, Gaps, Rule);
					// Tight cloth is held for good: the engine draws a render vertex from the simulation wherever the particles it is mapped to may move 0.1 cm or more
					// (LimitsFromGap keeps 0.12 for held cloth, so that the Default Garment's follow the soft tissue), and a simulation mesh of a thousand particles
					// has not the body's curvature: the cloth cut across a breast's apex and the printed underwear showed through. Below 0.1 the render vertex skins,
					// pushed off the body vertex by vertex
					for (float& Distance : Source.MaxDistance)
					{
						Distance = Distance <= Rule.HeldDistance + 1.e-3f ? 0.f : Distance;
					}
					float LowestZ = TNumericLimits<float>::Max(), HighestZ = -TNumericLimits<float>::Max();
					for (const FVector3f& Q : RenderPositions)
					{
						LowestZ = FMath::Min(LowestZ, Q.Z);
						HighestZ = FMath::Max(HighestZ, Q.Z);
					}
					const float FreeBelowZ = LowestZ + LayerFreeBelow * FMath::Max(HighestZ - LowestZ, 0.f);
					for (int32 Particle = 0; Particle < Source.Positions.Num() && !LayerGrid.IsEmpty(); ++Particle)
					{
						const FVector3f P = Source.Positions[Particle];
						if (LayerFreeBelow > 0.f && P.Z < FreeBelowZ)
						{
							continue;
						}
						if (LayerHoldArmShare > 0.f && Source.BoneData.IsValidIndex(Particle))
						{
							const FClothVertBoneData& Bones = Source.BoneData[Particle];
							float Arm = 0.f;
							for (int32 Influence = 0; Influence < Bones.NumInfluences; ++Influence)
							{
								const FString Bone = Ref.GetBoneName(Bones.BoneIndices[Influence]).ToString();
								Arm += Bone.StartsWith(TEXT("upperarm")) || Bone.StartsWith(TEXT("lowerarm")) || Bone.StartsWith(TEXT("hand")) ? Bones.BoneWeights[Influence] : 0.f;
							}
							if (Arm < LayerHoldArmShare)
							{
								continue;
							}
						}
						const FIntVector Centre(FMath::FloorToInt32(P.X / LayerHold), FMath::FloorToInt32(P.Y / LayerHold), FMath::FloorToInt32(P.Z / LayerHold));
						bool bLayered = false;
						for (int32 Dz = -1; Dz <= 1 && !bLayered; ++Dz)
						{
							for (int32 Dy = -1; Dy <= 1 && !bLayered; ++Dy)
							{
								for (int32 Dx = -1; Dx <= 1 && !bLayered; ++Dx)
								{
									if (const TArray<int32>* Items = LayerGrid.Find(Centre + FIntVector(Dx, Dy, Dz)))
									{
										for (const int32 V : *Items)
										{
											if (FVector3f::DistSquared(RenderPositions[V], P) <= LayerHold * LayerHold)
											{
												bLayered = true;
												break;
											}
										}
									}
								}
							}
						}
						if (bLayered)
						{
							Source.MaxDistance[Particle] = 0.f;
							++Layered;
						}
					}
					Particles += Source.Positions.Num();
					for (const float Distance : Source.MaxDistance)
					{
						Free += Distance >= Options.FreeCm ? 1 : 0;
					}
					if (!bDry)
					{
						FString BindError;
						Bound += FMwhSecClothAssetBuilder::Bind(Mesh, Source, Lines, BindError, Options);
						if (!BindError.IsEmpty() && BindError != TEXT("no piece of the simulation mesh lies on a section without cloth"))
						{
							Errors.Add(FString::Printf(TEXT("%s %s section %d: %s"), *Outfit->Name, *Type, Section, *BindError));
						}
					}
				}
				J->SetNumberField(TEXT("particles"), Particles);
				J->SetNumberField(TEXT("layered_held_particles"), Layered);
				J->SetNumberField(TEXT("free_particles"), Free);
				J->SetNumberField(TEXT("bound"), Bound);
				J->SetArrayField(TEXT("lines"), StrArray(Lines));
				if (!bDry)
				{
					for (const FSkeletalMaterial& Slot : Mesh->GetMaterials())
					{
						EnsureUsage(Slot.MaterialInterface, MATUSAGE_Clothing, Changed, Errors);
					}
					FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
					if (!MwhEditor::SaveAsset(Mesh))
					{
						Errors.Add(TEXT("cannot save ") + Mesh->GetPathName());
					}
				}
				Done.Add(MakeShared<FJsonValueObject>(J));
				UE_LOGF(LogMwhWardrobeData, Display, "MWH legacy cloth %ls %ls: LOD %d, %d particles, %d free (%.0f %%), %d clothing assets bound (%.0f s)", *Outfit->Name, *Type, SimLod,
					Particles, Free, Particles > 0 ? 100.0 * Free / Particles : 0.0, Bound, FPlatformTime::Seconds() - Start);
			}
		}
		Report->SetArrayField(TEXT("sizes"), Done);
		Report->SetArrayField(TEXT("materials_changed"), StrArray(Changed));
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		return Errors.IsEmpty() ? 0 : 1;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// OwnGarments: the game's own skirt and dress (Tools/garments/own_garments.py, own_garments.json)
	// ---------------------------------------------------------------------------------------------------------------

	/** What own_garments.py writes for a garment and a body type (its write(): the two must agree) */
	struct FOwnGarmentFile
	{
		/** The bones its own skin weights name; per vertex and particle four of them and their weights */
		TArray<FString> Bones;
		struct FFour
		{
			uint8 Bone[4];
		};
		TArray<FVector3f> Positions, Normals;
		TArray<FVector2f> Uvs;
		TArray<float> Share;
		TArray<FIntVector> Triangles;
		TArray<FFour> VertexBones;
		TArray<FVector4f> VertexWeights;
		TArray<FVector3f> Particles;
		/** How far each particle may swing (cm), and its share of its own weights */
		TArray<float> Swing, ParticleShare;
		TArray<FIntVector> ParticleTriangles;
		TArray<FFour> ParticleBones;
		TArray<FVector4f> ParticleWeights;
		/** Per vertex of the body, how its skin is drawn under the garment (a hidden-face map's value) */
		TArray<float> Skin;
		/** Version 2's chunks (Tools/garments/patterns/pleats.py, coat.py). NTRI: how many of the particles' triangles, from the first on, make the cloth's normals (0: all). SECT: the
		 *  first triangle of a second section, which is skinned and not cloth (a lining, shorts under a skirt; none: every triangle is cloth) */
		int32 NormalTriangles = 0;
		int32 SecondSection = INDEX_NONE;
		/** VTRI: per vertex the particles' triangle of its own panel (0xFFFF: any; none: every vertex) */
		TArray<uint16> OwnTriangle;
		/** FOLD, RING: pleats of which only the knife edges are simulated (UMwhOutfitSizeData::ClothFolds, ClothFoldRule, ClothRing) */
		TArray<uint16> Folds, Ring;
		FVector3f FoldRule = FVector3f::ZeroVector;
		/** COVR: per vertex its cover depth (UMwhOutfitSizeData::CoverDepth). PIEC, PPIE: a garment of several pieces (none: of one): per vertex its piece's bit, per particle the bits of the pieces it is of */
		TArray<uint8> Piece, Cover, ParticlePiece;
		/** RIDE, RIDW: per vertex five triangles of particles it is drawn from and their weights (0: none; the first below 0: the triangle the engine finds; none: that for every vertex) */
		TArray<uint16> Ride;
		TArray<float> RideWeight;
		static constexpr int32 Rides = 5;   // (the shaders' most: NUM_INFLUENCES_PER_VERTEX)

		/** What follows version 1's content: chunks of a tag, a size and that many bytes; one it does not know is an error, not skipped */
		bool ReadChunks(const TArray<uint8>& Bytes, int64 At, uint32 Version, int32 NumParticles)
		{
			while (Version >= 2 && At + 8 <= Bytes.Num())
			{
				uint32 Size = 0;
				FMemory::Memcpy(&Size, Bytes.GetData() + At + 4, 4);
				const ANSICHAR* Tag = reinterpret_cast<const ANSICHAR*>(Bytes.GetData() + At);
				auto Is = [Tag](const ANSICHAR* Name) { return FMemory::Memcmp(Tag, Name, 4) == 0; };
				At += 8;
				if (At + int64(Size) > Bytes.Num())
				{
					return false;
				}
				auto Take = [&](auto& Out, int32 Count)
				{
					if (int64(Size) != int64(Count) * int64(sizeof(Out[0])))
					{
						return false;
					}
					Out.SetNumUninitialized(Count);
					FMemory::Memcpy(Out.GetData(), Bytes.GetData() + At, Size);
					return true;
				};
				TArray<int32> One;
				bool bRead = false;
				if (Is("VTRI"))
				{
					bRead = Take(OwnTriangle, Positions.Num());
				}
				else if (Is("FOLD") && Size >= sizeof(FoldRule) + 10 && (Size - sizeof(FoldRule)) % 10 == 0)
				{
					FMemory::Memcpy(&FoldRule, Bytes.GetData() + At, sizeof(FoldRule));
					Folds.SetNumUninitialized(int32(Size - sizeof(FoldRule)) / 2);
					FMemory::Memcpy(Folds.GetData(), Bytes.GetData() + At + sizeof(FoldRule), Size - sizeof(FoldRule));
					bRead = true;
				}
				else if (Is("RING") && Size % 6 == 0)
				{
					bRead = Take(Ring, int32(Size) / 2);
				}
				else if (Is("PIEC"))
				{
					bRead = Take(Piece, Positions.Num());
				}
				else if (Is("COVR"))
				{
					bRead = Take(Cover, Positions.Num());
				}
				else if (Is("PPIE"))
				{
					bRead = Take(ParticlePiece, NumParticles);
				}
				else if (Is("RIDE"))
				{
					bRead = Take(Ride, Positions.Num() * Rides * 3);
				}
				else if (Is("RIDW"))
				{
					bRead = Take(RideWeight, Positions.Num() * Rides);
				}
				else if (Is("NTRI") || Is("SECT"))
				{
					bRead = Take(One, 1);
					if (bRead)
					{
						(Is("NTRI") ? NormalTriangles : SecondSection) = One[0];
					}
				}
				if (!bRead)
				{
					return false;
				}
				At += Size;
			}
			// (the pieces come together or not at all; so do the rides)
			return At == Bytes.Num() && Piece.IsEmpty() == ParticlePiece.IsEmpty() && Ride.IsEmpty() == RideWeight.IsEmpty();
		}

		bool Load(const FString& File)
		{
			TArray<uint8> Bytes;
			if (!FFileHelper::LoadFileToArray(Bytes, *File) || Bytes.Num() < 32 || FMemory::Memcmp(Bytes.GetData(), "MWHG", 4) != 0)
			{
				return false;
			}
			uint32 Head[7];
			FMemory::Memcpy(Head, Bytes.GetData() + 4, sizeof(Head));
			int64 At = 4 + sizeof(Head);
			if ((Head[0] != 1 && Head[0] != 2) || At + int64(Head[6]) > Bytes.Num())
			{
				return false;
			}
			const FString Names = FString(FUTF8ToTCHAR(reinterpret_cast<const ANSICHAR*>(Bytes.GetData() + At), int32(Head[6])));
			Names.ParseIntoArray(Bones, TEXT("\n"));
			At += Head[6];
			auto Read = [&Bytes, &At](auto& Out, uint32 Count)
			{
				const int64 Size = int64(Count) * sizeof(Out[0]);
				if (At + Size > Bytes.Num())
				{
					return false;
				}
				Out.SetNumUninitialized(int32(Count));
				FMemory::Memcpy(Out.GetData(), Bytes.GetData() + At, Size);
				At += Size;
				return true;
			};
			const uint32 V = Head[1], T = Head[2], P = Head[3], PT = Head[4], B = Head[5];
			return Read(Positions, V) && Read(Normals, V) && Read(Uvs, V) && Read(Share, V) && Read(Triangles, T) && Read(VertexBones, V) && Read(VertexWeights, V)
				&& Read(Particles, P) && Read(Swing, P) && Read(ParticleShare, P) && Read(ParticleTriangles, PT) && Read(ParticleBones, P) && Read(ParticleWeights, P)
				&& Read(Skin, B) && ReadChunks(Bytes, At, Head[0], P);
		}
	};

	/**
	 * The engine binds a render vertex to the simulation triangle nearest to it, whatever piece of the garment that is of: a coat's trunk beside its sleeve was bound to the
	 * sleeve (and stayed behind when the trunk swung), a vent's side to the other side. Here such a vertex is bound again, to the nearest triangle of its own piece. Returns how many.
	 * The game does not see this: the engine builds the mesh anew from its description (USkeletalMesh::BuildLODModel) and binds the cloth anew with it. What the game draws from is the file's
	 * VTRI (UMwhOutfitSizeData::ClothTriangles), which a garment of several pieces has to bring
	 */
	int32 KeepPiecesApart(USkeletalMesh* Mesh, const FOwnGarmentFile& File, TArray<FString>& Errors)
	{
		if (File.Piece.IsEmpty())
		{
			return 0;
		}
		FSkeletalMeshModel* Model = Mesh->GetImportedModel();
		const UClothingAssetCommon* Asset = Mesh->GetMeshClothingAssets().IsEmpty() ? nullptr : Cast<UClothingAssetCommon>(Mesh->GetMeshClothingAssets()[0]);
		if (!Model || Model->LODModels.IsEmpty() || Model->LODModels[0].Sections.IsEmpty() || !Asset || Asset->LodData.IsEmpty())
		{
			Errors.Add(Mesh->GetName() + TEXT(": no cloth to keep the pieces apart in"));
			return 0;
		}
		FSkelMeshSection& Section = Model->LODModels[0].Sections[0];
		const FClothPhysicalMeshData& Physical = Asset->LodData[0].PhysicalMeshData;
		const FPointWeightMap* Limits = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance);
		if (!Section.ClothMappingDataLODs.IsValidIndex(0) || Section.ClothMappingDataLODs[0].Num() != Section.SoftVertices.Num() || !Limits || Limits->Values.Num() != Physical.Vertices.Num())
		{
			Errors.Add(Mesh->GetName() + TEXT(": its cloth is not mapped vertex by vertex"));
			return 0;
		}
		// (both meshes order their points anew: a point is known by its place; where two pieces meet it is of both)
		auto Place = [](const FVector3f& P) { return FIntVector(FMath::RoundToInt32(P.X * 100.f), FMath::RoundToInt32(P.Y * 100.f), FMath::RoundToInt32(P.Z * 100.f)); };
		TMap<FIntVector, uint8> VertexPiece, ParticlePiece;
		for (int32 V = 0; V < File.Positions.Num(); ++V)
		{
			VertexPiece.FindOrAdd(Place(File.Positions[V]), 0) |= File.Piece[V];
		}
		for (int32 P = 0; P < File.Particles.Num(); ++P)
		{
			ParticlePiece.FindOrAdd(Place(File.Particles[P]), 0) |= File.ParticlePiece[P];
		}
		TArray<uint8> Of;
		for (const FVector3f& P : Physical.Vertices)
		{
			Of.Add(ParticlePiece.FindRef(Place(P)));
		}
		TArray<FMeshToMeshVertData>& Mapping = Section.ClothMappingDataLODs[0];
		const FVector4f Unmade(9.f, 9.f, 9.f, 9.f);
		TArray<int32> Vertices;
		TArray<FMeshToMeshVertData> Entries, Made;
		TArray<FVector3f> At, Normals, Tangents;
		constexpr float Still = 0.1f;   // (the engine's own measure: a triangle of three such particles does not swing, and its vertices are skinned)
		constexpr uint16 Skinned = 0xFFFF;
		int32 Held = 0;
		for (int32 V = 0; V < Mapping.Num(); ++V)
		{
			const FVector3f X = Section.SoftVertices[V].Position;
			const uint8 Mine = VertexPiece.FindRef(Place(X));
			const uint16* Now = Mapping[V].SourceMeshVertIndices;
			if (Mine == 0 || (Of.IsValidIndex(Now[0]) && Of.IsValidIndex(Now[1]) && Of.IsValidIndex(Now[2]) && (Of[Now[0]] & Of[Now[1]] & Of[Now[2]] & Mine) != 0))
			{
				continue;
			}
			float Best = MAX_flt;
			int32 Corner[3] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
			for (int32 T = 0; T + 2 < Physical.Indices.Num(); T += 3)
			{
				const int32 A = Physical.Indices[T], B = Physical.Indices[T + 1], C = Physical.Indices[T + 2];
				if ((Of[A] & Of[B] & Of[C] & Mine) == 0)
				{
					continue;
				}
				const FVector Near = FMath::ClosestPointOnTriangleToPoint(FVector(X), FVector(Physical.Vertices[A]), FVector(Physical.Vertices[B]), FVector(Physical.Vertices[C]));
				const float D = float(FVector::DistSquared(Near, FVector(X)));
				if (D < Best)
				{
					Best = D;
					Corner[0] = A;
					Corner[1] = B;
					Corner[2] = C;
				}
			}
			if (Corner[0] == INDEX_NONE)
			{
				continue;
			}
			if (Limits->Values[Corner[0]] < Still && Limits->Values[Corner[1]] < Still && Limits->Values[Corner[2]] < Still)
			{
				Mapping[V].SourceMeshVertIndices[3] = Skinned;
				++Held;
				continue;
			}
			FMeshToMeshVertData& Entry = Entries.Add_GetRef(Mapping[V]);
			Entry.PositionBaryCoordsAndDist = Unmade;
			for (int32 K = 0; K < 3; ++K)
			{
				Entry.SourceMeshVertIndices[K] = uint16(Corner[K]);
			}
			Entry.SourceMeshVertIndices[3] = 0;
			Vertices.Add(V);
			At.Add(X);
			Normals.Add(FVector3f(Section.SoftVertices[V].TangentZ));
			Tangents.Add(Section.SoftVertices[V].TangentX);
		}
		float Off = 0.f;
		MwhOutfitFit::RefitClothMapping(Physical.Indices, Physical.Vertices, Vertices, Entries, At, Normals, Tangents, Made, Off);
		int32 Far = 0;
		for (int32 Index = 0; Index < Vertices.Num(); ++Index)
		{
			if (Made[Index].PositionBaryCoordsAndDist == Unmade)
			{
				Mapping[Vertices[Index]].SourceMeshVertIndices[3] = Skinned;   // (nothing of its piece near enough)
				++Far;
			}
			else
			{
				Mapping[Vertices[Index]] = Made[Index];
			}
		}
		{
			FScopedSkeletalMeshPostEditChange Changed(Mesh);
			Model->GenerateNewGUID();   // (the render data are built anew: they are cached by this)
		}
		UE_LOGF(LogMwhWardrobeData, Display, "MWH own garment %ls: %d vertices bound to their own piece again, %d skinned (their piece is still there), %d skinned (nothing near)",
			*Mesh->GetName(), Vertices.Num() - Far, Held, Far);
		return Vertices.Num() - Far + Held;
	}

	/**
	 * A garment that says so is drawn from five triangles of its cloth a vertex, weighted (FOwnGarmentFile::Ride): on one of 4 to 5 cm a fold is drawn in flat facets, with a saw
	 * tooth where it is sharp. The engine draws such a mapping (bUseMultipleInfluences), but its own way to make one takes whatever triangles lie near. It cannot be written into
	 * the mesh: at every load in the editor and before every cook the mesh is built again from its mesh description (which is made anew when it has none:
	 * PostLoadRecoverConvertLODModelsToMeshDescription) and its cloth bound the engine's way. So the engine makes the room, five entries a vertex, and the size's data say what goes
	 * in: OutRide per render vertex five times three particles (0xFFFF: skinned), OutWeight per vertex five weights of 255. The fit writes them. Returns the vertices so drawn
	 */
	int32 RideOnSeveral(USkeletalMesh* Mesh, const FOwnGarmentFile& File, TArray<uint16>& OutRide, TArray<uint8>& OutWeight, TArray<FString>& Errors)
	{
		constexpr int32 Rides = FOwnGarmentFile::Rides;
		constexpr uint16 Skinned = 0xFFFF;
		FSkeletalMeshModel* Model = Mesh->GetImportedModel();
		UClothingAssetCommon* Asset = Mesh->GetMeshClothingAssets().IsEmpty() ? nullptr : Cast<UClothingAssetCommon>(Mesh->GetMeshClothingAssets()[0]);
		if (!Model || Model->LODModels.IsEmpty() || Model->LODModels[0].Sections.IsEmpty() || !Asset || Asset->LodData.IsEmpty())
		{
			Errors.Add(Mesh->GetName() + TEXT(": no cloth to draw it from"));
			return 0;
		}
		// (both meshes order their points anew: a point is known by its place. The two sides of a seam have one place: they take the same triangles, and it stays shut)
		auto Place = [](const FVector3f& P) { return FIntVector(FMath::RoundToInt32(P.X * 100.f), FMath::RoundToInt32(P.Y * 100.f), FMath::RoundToInt32(P.Z * 100.f)); };
		TMap<FIntVector, int32> VertexAt, ParticleAt;
		for (int32 V = 0; V < File.Positions.Num(); ++V)
		{
			VertexAt.FindOrAdd(Place(File.Positions[V]), V);
		}
		const TArray<FVector3f>& Particles = Asset->LodData[0].PhysicalMeshData.Vertices;
		for (int32 P = 0; P < Particles.Num(); ++P)
		{
			ParticleAt.FindOrAdd(Place(Particles[P]), P);
		}
		TArray<int32> Baked;   // (the file's particle, as the asset has it)
		for (const FVector3f& P : File.Particles)
		{
			const int32* Found = ParticleAt.Find(Place(P));
			Baked.Add(Found ? *Found : INDEX_NONE);
		}
		// the engine's own triangle of each vertex, from the mapping of one: what swings at all, and what a vertex over the simulation's grid is drawn from
		TMap<FIntVector, FMeshToMeshVertData> NearAt;
		{
			const FSkelMeshSection& Section = Model->LODModels[0].Sections[0];
			if (!Section.ClothMappingDataLODs.IsValidIndex(0) || Section.ClothMappingDataLODs[0].Num() != Section.SoftVertices.Num())
			{
				Errors.Add(Mesh->GetName() + TEXT(": its cloth is not mapped vertex by vertex"));
				return 0;
			}
			for (int32 V = 0; V < Section.SoftVertices.Num(); ++V)
			{
				NearAt.FindOrAdd(Place(Section.SoftVertices[V].Position), Section.ClothMappingDataLODs[0][V]);
			}
		}
		{
			FScopedSkeletalMeshPostEditChange Changed(Mesh);
			Asset->LodData[0].bUseMultipleInfluences = true;
			Model->GenerateNewGUID();   // (the render data are built anew: they are cached by this)
		}
		FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
		const FSkeletalMeshRenderData* Built = Mesh->GetResourceForRendering();
		const FSkeletalMeshLODRenderData* Lod = Built && !Built->LODRenderData.IsEmpty() ? &Built->LODRenderData[0] : nullptr;
		if (!Lod || Lod->RenderSections.IsEmpty() || Lod->ClothVertexBuffer.GetClothIndexMapping().IsEmpty()
			|| Lod->ClothVertexBuffer.GetClothIndexMapping()[0].LODBiasStride != Lod->RenderSections[0].NumVertices * uint32(Rides))
		{
			Errors.Add(Mesh->GetName() + TEXT(": its render data have no room for several triangles a vertex"));
			return 0;
		}
		// (every render vertex of LOD 0, in their order: a second section's are skinned)
		const int32 NumCloth = int32(Lod->RenderSections[0].BaseVertexIndex + Lod->RenderSections[0].NumVertices);
		OutRide.Init(Skinned, int32(Lod->GetNumVertices()) * Rides * 3);
		OutWeight.Init(0, int32(Lod->GetNumVertices()) * Rides);
		int32 Several = 0, Lost = 0;
		for (int32 V = int32(Lod->RenderSections[0].BaseVertexIndex); V < NumCloth; ++V)
		{
			const FIntVector At = Place(Lod->StaticVertexBuffers.PositionVertexBuffer.VertexPosition(V));
			const FMeshToMeshVertData* Near = NearAt.Find(At);
			const int32* Of = VertexAt.Find(At);
			OutWeight[V * Rides] = 255;
			if (!Near || !Of)
			{
				++Lost;
				continue;
			}
			if (Near->SourceMeshVertIndices[3] == Skinned)
			{
				continue;
			}
			const bool bOwn = File.RideWeight[*Of * Rides] >= 0.f;
			Several += bOwn ? 1 : 0;
			for (int32 K = 0; K < Rides; ++K)
			{
				// (one that counts for nothing is the first's copy: the shader takes the mean of all five entries' share of the cloth)
				const float Weight = bOwn ? File.RideWeight[*Of * Rides + K] : K == 0 ? 1.f : 0.f;
				for (int32 C = 0; C < 3; ++C)
				{
					const int32 Particle = bOwn ? Baked[File.Ride[(*Of * Rides + (Weight > 0.f ? K : 0)) * 3 + C]] : int32(Near->SourceMeshVertIndices[C]);
					Lost += Particle < 0 ? 1 : 0;
					OutRide[(V * Rides + K) * 3 + C] = uint16(FMath::Max(Particle, 0));
				}
				OutWeight[V * Rides + K] = uint8(FMath::Clamp(FMath::RoundToInt32(Weight * 255.f), 0, 255));
			}
		}
		if (Lost > 0)
		{
			Errors.Add(FString::Printf(TEXT("%s: %d of its points are not in the file"), *Mesh->GetName(), Lost));
		}
		UE_LOGF(LogMwhWardrobeData, Display, "MWH own garment %ls: %d of %d vertices drawn from several triangles of its cloth", *Mesh->GetName(), Several, NumCloth);
		return Several;
	}

	/** A skeletal mesh of one LOD on the game's body skeleton from an own garment's file */
	USkeletalMesh* BuildOwnMesh(const FOwnGarmentFile& Data, const FReferenceSkeleton& Ours, USkeleton* Skeleton, UMaterialInterface* Material, UMaterialInterface* Under, const FString& Path)
	{
		USkeletalMesh* Mesh = Cast<USkeletalMesh>(MwhEditor::CreateAsset(USkeletalMesh::StaticClass(), Path));
		Mesh->PreEditChange(nullptr);
		Mesh->SetRefSkeleton(Ours);
		Mesh->CalculateInvRefMatrices();
		Mesh->SetSkeleton(Skeleton);
		Mesh->SetPhysicsAsset(nullptr);
		Mesh->SetImportedBounds(FBoxSphereBounds(FBox(FBox3f(Data.Positions))));
		const FName Slot(TEXT("garment_0"));
		FSkeletalMaterial Entry(Material, Slot);
		Entry.MaterialSlotName = Slot;
		Entry.ImportedMaterialSlotName = Slot;
		TArray<FSkeletalMaterial> Entries = { Entry };
		// (a second section: a slot of its own, so that the cloth is bound to the first alone)
		const bool bSecond = Data.SecondSection > 0 && Data.SecondSection < Data.Triangles.Num();
		const FName UnderSlot(TEXT("garment_1"));
		if (bSecond)
		{
			FSkeletalMaterial& Second = Entries.Add_GetRef(FSkeletalMaterial(Under ? Under : Material, UnderSlot));
			Second.MaterialSlotName = UnderSlot;
			Second.ImportedMaterialSlotName = UnderSlot;
		}
		Mesh->SetMaterials(Entries);
		FMeshDescription Description;
		FSkeletalMeshAttributes Attributes(Description);
		Attributes.Register();
		TVertexAttributesRef<FVector3f> Positions = Attributes.GetVertexPositions();
		TVertexInstanceAttributesRef<FVector3f> Normals = Attributes.GetVertexInstanceNormals();
		TVertexInstanceAttributesRef<FVector2f> UVs = Attributes.GetVertexInstanceUVs();
		FSkinWeightsVertexAttributesRef Skin = Attributes.GetVertexSkinWeights();
		UVs.SetNumChannels(1);
		Attributes.ReserveNewBones(Ours.GetRawBoneNum());
		for (int32 Bone = 0; Bone < Ours.GetRawBoneNum(); ++Bone)
		{
			const FBoneID Id = Attributes.CreateBone();
			Attributes.GetBoneNames()[Id] = Ours.GetBoneName(Bone);
			Attributes.GetBoneParentIndices()[Id] = Ours.GetParentIndex(Bone);
			Attributes.GetBonePoses()[Id] = Ours.GetRawRefBonePose()[Bone];
		}
		const FPolygonGroupID Group = Description.CreatePolygonGroup();
		Attributes.GetPolygonGroupMaterialSlotNames()[Group] = Slot;
		FPolygonGroupID SecondGroup = Group;
		if (bSecond)
		{
			SecondGroup = Description.CreatePolygonGroup();
			Attributes.GetPolygonGroupMaterialSlotNames()[SecondGroup] = UnderSlot;
		}
		TArray<int32> BoneOf;
		for (const FString& Name : Data.Bones)
		{
			BoneOf.Add(FMath::Max(Ours.FindRawBoneIndex(FName(*Name)), 0));
		}
		TArray<FVertexInstanceID> Instances;
		for (int32 V = 0; V < Data.Positions.Num(); ++V)
		{
			const FVertexID Vertex = Description.CreateVertex();
			Positions[Vertex] = Data.Positions[V];
			const FVertexInstanceID Instance = Instances.Add_GetRef(Description.CreateVertexInstance(Vertex));
			Normals[Instance] = Data.Normals[V];
			UVs.Set(Instance, 0, Data.Uvs[V]);
			TArray<UE::AnimationCore::FBoneWeight> Weights;
			for (int32 K = 0; K < 4; ++K)
			{
				if (Data.VertexWeights[V][K] > 0.f && BoneOf.IsValidIndex(Data.VertexBones[V].Bone[K]))
				{
					Weights.Add(UE::AnimationCore::FBoneWeight(FBoneIndexType(BoneOf[Data.VertexBones[V].Bone[K]]), Data.VertexWeights[V][K]));
				}
			}
			Skin.Set(Vertex, Weights);
		}
		for (int32 Triangle = 0; Triangle < Data.Triangles.Num(); ++Triangle)
		{
			const FIntVector& T = Data.Triangles[Triangle];
			const FVertexInstanceID Corners[3] = { Instances[T.X], Instances[T.Y], Instances[T.Z] };
			Description.CreateTriangle(bSecond && Triangle >= Data.SecondSection ? SecondGroup : Group, TArrayView<const FVertexInstanceID>(Corners, 3));
		}
		FSkeletalMeshLODInfo& Info = Mesh->AddLODInfo();
		Info.bAllowCPUAccess = true;
		BuildWhole(Info);
		Info.BuildSettings.bRecomputeNormals = false;
		Info.BuildSettings.bRecomputeTangents = true;
		Info.BuildSettings.bUseMikkTSpace = true;
		Info.BuildSettings.bRemoveDegenerates = false;
		Info.BuildSettings.BoneInfluenceLimit = MAX_TOTAL_INFLUENCES;
		FSkeletalMeshModel* Imported = Mesh->GetImportedModel();
		if (Imported->LODModels.IsEmpty())
		{
			Imported->LODModels.Add(new FSkeletalMeshLODModel());
		}
		Mesh->CreateMeshDescription(0, MoveTemp(Description));
		Mesh->CommitMeshDescription(0);
		Mesh->SetSupportLODStreaming(FPerPlatformBool(false));
		return Mesh;
	}

	/** One of the own garments' textures (own_garments_textures.py): a normal map (Kind 2) or masks (1) */
	UTexture2D* OwnTexture(const FString& File, const FString& Path, int32 Kind, TArray<FString>& Errors)
	{
		FImage Image;
		if (!FImageUtils::LoadImage(*File, Image))
		{
			Errors.Add(TEXT("no picture ") + File);
			return nullptr;
		}
		UTexture2D* T = Cast<UTexture2D>(MwhEditor::CreateAsset(UTexture2D::StaticClass(), Path));
		T->PreEditChange(nullptr);
		T->Source.Init(Image);
		T->SRGB = false;
		T->CompressionSettings = Kind == 2 ? TC_Normalmap : TC_Masks;
		T->LODGroup = Kind == 2 ? TEXTUREGROUP_CharacterNormalMap : TEXTUREGROUP_Character;
		T->PostEditChange();
		if (!MwhEditor::SaveAsset(T))
		{
			Errors.Add(TEXT("cannot save ") + Path);
		}
		return T;
	}

	/**
	 * M_MwhLegacyFabricThin: the fabric master as it stands, drawn as thin cloth that lets light through (the two-sided foliage model; what comes through is the cloth's own
	 * colour times "Transmission"). Lit from its own side only, the inside of a wide sleeve was black beside the white outside. A copy of the master, so that it follows
	 * what the master becomes: the copy carries the hash of the master's file it was made from (the tag "MwhThinOf") and is made anew when the master is another one (or with
	 * -ThinAnew=1), kept otherwise, since every new copy compiles its shaders again. (Not the files' times: a master copied in keeps its old time.) Only the own garments whose
	 * "material" has a "Transmission" above 0 take it.
	 */
	UMaterial* MakeThinFabricMaster(UMaterial* Master, bool bAnew, TArray<FString>& Errors)
	{
		const FString Path = FString(LegacyRoot) / TEXT("M_MwhLegacyFabricThin");
		const FString MasterPackage = Master->GetOutermost()->GetName();
		const FName MadeOf(TEXT("MwhThinOf"));
		const FMD5Hash MasterHash = FMD5Hash::HashFile(*FPackageName::LongPackageNameToFilename(MasterPackage, FPackageName::GetAssetPackageExtension()));
		if (!MasterHash.IsValid())
		{
			Errors.Add(TEXT("cannot read the fabric master's file: ") + MasterPackage);
			return nullptr;
		}
		const FString MasterIs = LexToString(MasterHash);
		if (UEditorAssetLibrary::DoesAssetExist(Path))
		{
			UMaterial* Kept = bAnew ? nullptr : LoadObject<UMaterial>(nullptr, *ObjectPath(Path));
			if (Kept && UEditorAssetLibrary::GetMetadataTag(Kept, MadeOf) != MasterIs)
			{
				Kept = nullptr;
			}
			if (Kept)
			{
				return Kept;
			}
			// (the old one is deleted first, as MwhEditor::CreateAsset makes an asset anew; then the editor's own copy of an asset, as the textures and meshes are copied)
			UEditorAssetLibrary::DeleteAsset(Path);
		}
		UMaterial* M = Cast<UMaterial>(UEditorAssetLibrary::DuplicateAsset(MasterPackage, Path));
		UMaterialEditorOnlyData* Data = M ? M->GetEditorOnlyData() : nullptr;
		UMaterialExpression* Colour = Data ? Data->BaseColor.Expression : nullptr;
		if (!Colour)
		{
			Errors.Add(TEXT("cannot make the thin fabric material: no copy of the fabric master, or nothing at its base colour"));
			return nullptr;
		}
		M->SetShadingModel(MSM_TwoSidedFoliage);
		UMaterialExpressionScalarParameter* Share = Cast<UMaterialExpressionScalarParameter>(
			UMaterialEditingLibrary::CreateMaterialExpression(M, UMaterialExpressionScalarParameter::StaticClass(), 300, 900));
		Share->ParameterName = TEXT("Transmission");
		Share->DefaultValue = 0.5f;
		UMaterialExpressionMultiply* Through = Cast<UMaterialExpressionMultiply>(
			UMaterialEditingLibrary::CreateMaterialExpression(M, UMaterialExpressionMultiply::StaticClass(), 500, 900));
		Through->A.Connect(Data->BaseColor.OutputIndex, Colour);
		Through->B.Connect(0, Share);
		UMaterialEditingLibrary::ConnectMaterialProperty(Through, TEXT(""), MP_SubsurfaceColor);
		UMaterialEditingLibrary::RecompileMaterial(M);
		UEditorAssetLibrary::SetMetadataTag(M, MadeOf, MasterIs);
		if (!MwhEditor::SaveAsset(M))
		{
			Errors.Add(TEXT("cannot save ") + Path);
		}
		return M;
	}

	/**
	 * -Mode=OwnGarments -Garments=<own_garments.json> -Files=<folder of <garment>_<type>.mwhg> -Textures=<folder> [-Tiles=<folder of tile_<garment>.png>] [-Only=<garment>]
	 * [-Types=<type,...>] [-LookOnly=1] [-Weave=1]: the game's own garments as outfits: per garment a size for each fixed body type (its mesh with its simulation mesh bound as Chaos cloth, the RBF that
	 * fits it to any body, how the skin under it is drawn), its material (M_MwhLegacyFabric with textures of its own), its colours, its tile and its entry in the library.
	 */
	int32 RunOwnGarments(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		TArray<FString> Errors, Lines;
		const FString Files = ParamOr(Params, TEXT("Files"), TEXT("")), Textures = ParamOr(Params, TEXT("Textures"), TEXT("")), Tiles = ParamOr(Params, TEXT("Tiles"), TEXT(""));
		const FString DumpDir = ParamOr(Params, TEXT("BodyDumps"), FPaths::ProjectSavedDir() / TEXT("MwhP2"));
		TArray<FString> Only, Types;
		ParamOr(Params, TEXT("Only"), TEXT("")).ParseIntoArray(Only, TEXT(","));
		ParamOr(Params, TEXT("Types"), TEXT("")).ParseIntoArray(Types, TEXT(","));
		const TSharedPtr<FJsonObject> Designs = MwhEditor::ReadJson(ParamOr(Params, TEXT("Garments"), TEXT("")));
		USkeletalMesh* Face = LoadObject<USkeletalMesh>(nullptr, FaceMeshPath);
		USkeletalMesh* Body = LoadObject<USkeletalMesh>(nullptr, BodyMeshPath);
		USkeleton* Skeleton = LoadObject<USkeleton>(nullptr, BodySkeletonPath);
		UMaterial* Master = LoadObject<UMaterial>(nullptr, *ObjectPath(FString(LegacyRoot) / TEXT("M_MwhLegacyFabric")));
		UMwhOutfitLibrary* Library = LoadObject<UMwhOutfitLibrary>(nullptr, *ObjectPath(FString(WardrobeRoot) / TEXT("DA_MwhOutfitLibrary")));
		const FString Template = TEXT("/Game/MetaWebHuman/Creator/Optional/Clothing/DefaultGarment/ClothAssets/bodyShapeA/Textures/DG_BodyShapeA_BodyMask");
		const UTexture2D* Reference = LoadObject<UTexture2D>(nullptr, *ObjectPath(Template));
		if (!Designs || !Face || !Body || !Skeleton || !Master || !Library || !Reference)
		{
			Report->SetStringField(TEXT("error"), TEXT("needs -Garments=<own_garments.json>, the face and body meshes, the fabric master (-Mode=LegacyLook) and the outfit library"));
			return 1;
		}
		TArray<int32> MergedSource;
		TArray<FVector3f> MergedPositions;
		MwhOutfitFit::FBodySurface MergedSurface;
		TArray<FName> MergedBones;
		if (!MergedVertexSources(Face, Body, MergedSource, MergedPositions, MergedSurface, MergedBones, Report, Errors))
		{
			Report->SetArrayField(TEXT("errors"), StrArray(Errors));
			return 1;
		}
		const FReferenceSkeleton& Ours = Body->GetRefSkeleton();
		TArray<FVector3f> ReferenceBody;
		LoadBodyDumpArray(DumpDir, TEXT("f_med_nrw"), TEXT("pos"), ReferenceBody);
		TArray<int32> All;
		for (int32 V = 0; V < ReferenceBody.Num(); ++V)
		{
			All.Add(V);
		}
		const TArray<int32> DescriptorVertices = FarthestPoints(ReferenceBody, All, 64);
		// ("size_by_shape": the trunk and the thighs alone; the reference's arms stand further out than 18 cm)
		TArray<int32> Trunk = All.FilterByPredicate([&ReferenceBody](int32 V) { const FVector3f& P = ReferenceBody[V]; return FMath::Abs(P.X) < 18.f && P.Z > 50.f && P.Z < 126.f; });
		const TArray<int32> ShapeVertices = FarthestPoints(ReferenceBody, Trunk, 64);
		// the weave, one for every own garment
		const FString Shared = FString(OwnRoot) / TEXT("Shared");
		// (a bake of some garments, -Only, leaves the weave of all of them as it is: its -Textures folder may hold an older one. A bake of all of them, the materials alone
		// (-LookOnly=1) or -Weave=1 make it from the folder; what is not there yet is made in any case)
		const bool bKeepWeave = !Only.IsEmpty() && ParamOr(Params, TEXT("Weave"), TEXT("0")) != TEXT("1") && ParamOr(Params, TEXT("LookOnly"), TEXT("0")) != TEXT("1");
		TArray<FString> WeaveLines;
		auto SharedTexture = [&](const TCHAR* Picture, const TCHAR* Asset, int32 Kind)
		{
			const FString Path = Shared / Asset;
			UTexture2D* Kept = bKeepWeave && UEditorAssetLibrary::DoesAssetExist(Path) ? LoadObject<UTexture2D>(nullptr, *ObjectPath(Path)) : nullptr;
			WeaveLines.Add(FString::Printf(TEXT("%s %s"), Asset, Kept ? TEXT("kept as it is (-Weave=1 makes it anew)") : *(TEXT("made from ") + Textures / Picture)));
			return Kept ? Kept : OwnTexture(Textures / Picture, Path, Kind, Errors);
		};
		UTexture2D* WeaveNormal = SharedTexture(TEXT("weave_normal.png"), TEXT("T_OwnWeave_Normal"), 2);
		UTexture2D* WeaveVariation = SharedTexture(TEXT("weave_variation.png"), TEXT("T_OwnWeave_Variation"), 1);
		UTexture2D* Macro = SharedTexture(TEXT("macro_variation.png"), TEXT("T_OwnMacro_Variation"), 1);
		TArray<TSharedPtr<FJsonValue>> Done;
		const double Start = FPlatformTime::Seconds();
		UMaterial* ThinMaster = nullptr;
		for (const TPair<FString, TSharedPtr<FJsonValue>>& Design : Designs->Values)
		{
			const FString Name(Design.Key);
			const TSharedPtr<FJsonObject> D = Design.Value->AsObject();
			// ("left_out": true: a garment that is not ready yet. Its design stays in the file; it has no entry in the library, so no tile and no download)
			if (D.IsValid() && D->HasTypedField<EJson::Boolean>(TEXT("left_out")) && D->GetBoolField(TEXT("left_out")))
			{
				const int32 Gone = Library->Items.RemoveAll([&Name](const FMwhOutfitItem& I) { return I.Name == Name; });
				Lines.Add(FString::Printf(TEXT("%s: left out%s"), *Name, Gone > 0 ? TEXT(", taken out of the library") : TEXT("")));
				continue;
			}
			if (!D.IsValid() || (!Only.IsEmpty() && !Only.Contains(Name)))
			{
				continue;
			}
			const FString Folder = FString(OwnRoot) / Name;
			UMaterialInstanceConstant* MI = Cast<UMaterialInstanceConstant>(MwhEditor::CreateAsset(UMaterialInstanceConstant::StaticClass(), Folder / TEXT("Materials") / (TEXT("MI_") + Name)));
			// ("material": { "Transmission": 0.5 }: thin cloth that lets light through, M_MwhLegacyFabricThin; without it, or at 0, the fabric master as it is)
			const TSharedPtr<FJsonObject> OwnScalars = D->GetObjectField(TEXT("material"));
			const bool bThin = OwnScalars.IsValid() && OwnScalars->HasTypedField<EJson::Number>(TEXT("Transmission")) && OwnScalars->GetNumberField(TEXT("Transmission")) > 0.0;
			if (bThin && !ThinMaster)
			{
				ThinMaster = MakeThinFabricMaster(Master, ParamOr(Params, TEXT("ThinAnew"), TEXT("0")) != TEXT("0"), Errors);
			}
			MI->SetParentEditorOnly(bThin && ThinMaster ? ThinMaster : Master);
			auto Texture = [&](const TCHAR* Param, UTexture2D* T) { if (T) { UMaterialEditingLibrary::SetMaterialInstanceTextureParameterValue(MI, Param, T); } };
			auto Own = [&](const TCHAR* What, int32 Kind)
			{
				return OwnTexture(Textures / FString::Printf(TEXT("%s_%s.png"), *Name, What), Folder / TEXT("Materials") / FString::Printf(TEXT("T_%s_%s"), *Name, What), Kind, Errors);
			};
			Texture(TEXT("NormalMap"), Own(TEXT("normal"), 2));
			Texture(TEXT("Mask"), Own(TEXT("mask"), 1));
			Texture(TEXT("AO"), Own(TEXT("ao"), 1));
			// (its threads, where its script draws them; a garment made without keeps none)
			const bool bStitch = FPaths::FileExists(Textures / Name + TEXT("_stitch.png"));
			if (bStitch)
			{
				Texture(TEXT("Stitch"), Own(TEXT("stitch"), 1));
			}
			UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue(MI, TEXT("UseStitch"), bStitch ? 1.f : 0.f);
			Texture(TEXT("DetailNormal"), WeaveNormal);
			Texture(TEXT("DetailVariation"), WeaveVariation);
			Texture(TEXT("MacroVariation"), Macro);
			// (a cloth of its own in place of the shared weave: "<garment>_weave_normal.png" and "_variation.png". The Wool Coat's brushed nap)
			if (FPaths::FileExists(Textures / Name + TEXT("_weave_normal.png")))
			{
				Texture(TEXT("DetailNormal"), Own(TEXT("weave_normal"), 2));
				Texture(TEXT("DetailVariation"), Own(TEXT("weave_variation"), 1));
			}
			// (how our weave shows on every garment, dark ones too: a thread's crown shines more than the gap beside it, and is a little lighter; a design's "material" may say otherwise)
			auto WeaveDefaults = [](UMaterialInstanceConstant* Instance)
			{
				UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue(Instance, TEXT("SpecSpread"), 0.2f);
				UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue(Instance, TEXT("VariationExpLow"), 1.5f);
				UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue(Instance, TEXT("VariationExpHigh"), 0.7f);
			};
			WeaveDefaults(MI);
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Scalar : D->GetObjectField(TEXT("material"))->Values)
			{
				UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue(MI, FName(*FString(Scalar.Key)), float(Scalar.Value->AsNumber()));
			}
			// (what is not cloth, a lining or shorts: the same fabric with maps of its own, "<garment>_under_*.png", and what "under" says differs)
			UMaterialInstanceConstant* UnderMI = nullptr;
			const TSharedPtr<FJsonObject>* Under = nullptr;
			if (D->TryGetObjectField(TEXT("under"), Under))
			{
				UnderMI = Cast<UMaterialInstanceConstant>(MwhEditor::CreateAsset(UMaterialInstanceConstant::StaticClass(), Folder / TEXT("Materials") / (TEXT("MI_") + Name + TEXT("_Under"))));
				UnderMI->SetParentEditorOnly(Master);
				auto UnderTexture = [&](const TCHAR* Param, UTexture2D* T) { if (T) { UMaterialEditingLibrary::SetMaterialInstanceTextureParameterValue(UnderMI, Param, T); } };
				UnderTexture(TEXT("NormalMap"), Own(TEXT("under_normal"), 2));
				UnderTexture(TEXT("Mask"), Own(TEXT("under_mask"), 1));
				UnderTexture(TEXT("AO"), Own(TEXT("under_ao"), 1));
				UnderTexture(TEXT("DetailNormal"), WeaveNormal);
				UnderTexture(TEXT("DetailVariation"), WeaveVariation);
				UnderTexture(TEXT("MacroVariation"), Macro);
				WeaveDefaults(UnderMI);
				for (const TSharedPtr<FJsonObject>& Values : { D->GetObjectField(TEXT("material")), *Under })
				{
					for (const TPair<FString, TSharedPtr<FJsonValue>>& Scalar : Values->Values)
					{
						UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue(UnderMI, FName(*FString(Scalar.Key)), float(Scalar.Value->AsNumber()));
					}
				}
			}
			// (-LookOnly=1: the materials and their textures, and the tile with -Tiles; the garment itself, its sizes and its colours in the library stay as they are)
			if (ParamOr(Params, TEXT("LookOnly"), TEXT("0")) == TEXT("1"))
			{
				const TArray<TSharedPtr<FJsonValue>>& Looks = D->GetArrayField(TEXT("looks"));
				for (UMaterialInstanceConstant* Instance : { MI, UnderMI })
				{
					if (Instance)
					{
						for (const TCHAR* Number : { TEXT("1"), TEXT("2") })
						{
							const TArray<TSharedPtr<FJsonValue>>* C = nullptr;
							if (!Looks.IsEmpty() && Looks[0]->AsObject()->TryGetArrayField(FString(TEXT("color")) + Number, C) && C->Num() == 3)
							{
								UMaterialEditingLibrary::SetMaterialInstanceVectorParameterValue(Instance, FName(FString(TEXT("Color")) + Number), FLinearColor(float((*C)[0]->AsNumber()), float((*C)[1]->AsNumber()), float((*C)[2]->AsNumber()), 1.f));
							}
						}
						UMaterialEditingLibrary::UpdateMaterialInstance(Instance);
						MwhEditor::SaveAsset(Instance);
					}
				}
				FMwhOutfitItem* Shown = Tiles.IsEmpty() ? nullptr : Library->Items.FindByPredicate([&Name](const FMwhOutfitItem& I) { return I.Name == Name; });
				if (UTexture2D* Tile = Shown ? MakeTile(Tiles / (TEXT("tile_") + Name + TEXT(".png")), FString(OwnRoot) / TEXT("Tiles") / (TEXT("T_Tile_") + Name)) : nullptr)
				{
					Shown->Thumbnail = Tile;
				}
				Done.Add(Str(Name + TEXT(": look only")));
				continue;
			}
			// (-Types: the other sizes stay)
			UMwhOutfit* Outfit = Types.IsEmpty() ? nullptr : LoadObject<UMwhOutfit>(nullptr, *ObjectPath(Folder / (TEXT("DA_") + Name)));
			if (!Outfit)
			{
				Outfit = Cast<UMwhOutfit>(MwhEditor::CreateAsset(UMwhOutfit::StaticClass(), Folder / (TEXT("DA_") + Name)));
			}
			Outfit->Name = Name;
			Outfit->LegacySlot = D->GetStringField(TEXT("slot"));
			Outfit->bDrapes = true;
			// ("cover": "arms_down": what a deep part of it covers is seen again when an arm goes up)
			FString Covers;
			Outfit->bCoversWhileArmsAreDown = D->TryGetStringField(TEXT("cover"), Covers) && Covers == TEXT("arms_down");
			// ("lie": how its fitted part lies on a body: { "taut": true, "edge_gap_cm": 0.28 })
			const TSharedPtr<FJsonObject>* LieSettings = nullptr;
			const bool bLies = D->TryGetObjectField(TEXT("lie"), LieSettings);
			Outfit->bTaut = bLies && (*LieSettings)->HasTypedField<EJson::Boolean>(TEXT("taut")) && (*LieSettings)->GetBoolField(TEXT("taut"));
			Outfit->EdgeGapCm = bLies && (*LieSettings)->HasTypedField<EJson::Number>(TEXT("edge_gap_cm")) ? float((*LieSettings)->GetNumberField(TEXT("edge_gap_cm"))) : 0.f;
			Outfit->bHidesTopUnderwear = D->HasTypedField<EJson::Boolean>(TEXT("hides_underwear_top")) && D->GetBoolField(TEXT("hides_underwear_top"));
			// ("sleeve_growth": 2.5: UMwhOutfit::SleeveGrowth)
			Outfit->SleeveGrowth = D->HasTypedField<EJson::Number>(TEXT("sleeve_growth")) ? float(D->GetNumberField(TEXT("sleeve_growth"))) : 0.f;
			Outfit->Drape.Reset();
			const TSharedPtr<FJsonObject>* Drape = nullptr;
			if (D->TryGetObjectField(TEXT("drape"), Drape))
			{
				for (const TPair<FString, TSharedPtr<FJsonValue>>& Value : (*Drape)->Values)
				{
					Outfit->Drape.Add(FString(Value.Key), float(Value.Value->AsNumber()));
				}
			}
			Outfit->bOwnSkinWeights = true;
			Outfit->ClearanceCm = 0.25f;
			Outfit->HiddenFaceSettings = FVector3f(0.1f, 0.9f, 0.8f);
			Outfit->RelaxIterations = 0;
			Outfit->MergedFaceLod = 1;
			Outfit->bSizeByShape = D->HasTypedField<EJson::Boolean>(TEXT("size_by_shape")) && D->GetBoolField(TEXT("size_by_shape"));
			Outfit->DescriptorVertices = Outfit->bSizeByShape ? ShapeVertices : DescriptorVertices;
			Outfit->PrefetchFolders = { Folder / TEXT("Materials"), Shared };
			Outfit->OwnWeightSlots.Reset();
			Outfit->Params.Params.Reset();
			for (const TCHAR* Number : { TEXT("1"), TEXT("2") })
			{
				FMwhMaterialParam& P = Outfit->Params.Params.AddDefaulted_GetRef();
				P.Name = FName(FString(TEXT("Color ")) + Number);
				P.MaterialParam = FName(FString(TEXT("Color")) + Number);
				P.Type = EMwhMaterialParamType::Vector;
				P.Category = TEXT("Colors");
			}
			Outfit->Looks.Reset();
			for (const TSharedPtr<FJsonValue>& L : D->GetArrayField(TEXT("looks")))
			{
				FMwhOutfitLook& Look = Outfit->Looks.AddDefaulted_GetRef();
				Look.Name = L->AsObject()->GetStringField(TEXT("name"));
				for (const TCHAR* Number : { TEXT("1"), TEXT("2") })
				{
					const TArray<TSharedPtr<FJsonValue>>& C = L->AsObject()->GetArrayField(FString(TEXT("color")) + Number);
					FMwhParamValue& Value = Look.Values.AddDefaulted_GetRef();
					Value.Name = FName(FString(TEXT("Color ")) + Number);
					Value.Color = FLinearColor(float(C[0]->AsNumber()), float(C[1]->AsNumber()), float(C[2]->AsNumber()), 1.f);
				}
			}
			if (!Outfit->Looks.IsEmpty())
			{
				Outfit->InitialValues = Outfit->Looks[0].Values;
				for (const FMwhParamValue& Value : Outfit->InitialValues)
				{
					for (UMaterialInstanceConstant* Instance : { MI, UnderMI })
					{
						if (Instance)
						{
							UMaterialEditingLibrary::SetMaterialInstanceVectorParameterValue(Instance, FName(*Value.Name.ToString().Replace(TEXT(" "), TEXT(""))), Value.Color);
						}
					}
				}
			}
			for (UMaterialInstanceConstant* Instance : { MI, UnderMI })
			{
				if (Instance)
				{
					UMaterialEditingLibrary::UpdateMaterialInstance(Instance);
					MwhEditor::SaveAsset(Instance);
				}
			}

			for (int32 T = 0; T < MwhBodyTypes::NumFixed; ++T)
			{
				const FString Type = MwhBodyTypes::FixedName(T);
				if (!Types.IsEmpty() && !Types.Contains(Type))
				{
					continue;
				}
				FOwnGarmentFile File;
				TArray<FVector3f> Source;
				TArray<uint32> BodyIndices;
				TArray<FVector2f> BodyUv;
				if (!File.Load(Files / (Name + TEXT("_") + Type + TEXT(".mwhg"))) || !LoadBodyDumpArray(DumpDir, Type, TEXT("pos"), Source) || !LoadBodyDumpArray(DumpDir, Type, TEXT("idx"), BodyIndices)
					|| !LoadBodyDumpArray(DumpDir, Type, TEXT("uv"), BodyUv) || File.Skin.Num() != Source.Num())
				{
					Errors.Add(TEXT("no garment file or body dump for ") + Name + TEXT(" ") + Type);
					continue;
				}
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("garment"), Name);
				J->SetStringField(TEXT("body_type"), Type);
				const FString SizeFolder = Folder / TEXT("Meshes") / Type;
				if (UEditorAssetLibrary::DoesDirectoryExist(SizeFolder))
				{
					UEditorAssetLibrary::DeleteDirectory(SizeFolder);
				}
				USkeletalMesh* Mesh = BuildOwnMesh(File, Ours, Skeleton, MI, UnderMI, SizeFolder / (TEXT("SKM_") + Name + TEXT("_") + Type));
				Mesh->PostEditChange();
				FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
				AddTransferBones(Mesh, MergedSurface, MergedBones, J, Errors);
				FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
				// the cloth: its simulation mesh, every bone of the mesh in its order (the game skins the fitted particles by mesh bone)
				const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
				FMwhSecClothSource Cloth;
				Cloth.Name = Name + TEXT("_") + Type;
				Cloth.Positions = File.Particles;
				for (const FIntVector& Triangle : File.ParticleTriangles)
				{
					Cloth.Indices.Append({ uint32(Triangle.X), uint32(Triangle.Y), uint32(Triangle.Z) });
				}
				for (int32 Bone = 0; Bone < Ref.GetRawBoneNum(); ++Bone)
				{
					Cloth.BoneNames.Add(Ref.GetBoneName(Bone));
				}
				for (int32 Particle = 0; Particle < File.Particles.Num(); ++Particle)
				{
					FClothVertBoneData& Bones = Cloth.BoneData.AddDefaulted_GetRef();
					for (int32 K = 0; K < 4; ++K)
					{
						if (File.ParticleWeights[Particle][K] > 0.f && File.Bones.IsValidIndex(File.ParticleBones[Particle].Bone[K]))
						{
							Bones.BoneIndices[Bones.NumInfluences] = uint16(FMath::Max(Ref.FindRawBoneIndex(FName(*File.Bones[File.ParticleBones[Particle].Bone[K]])), 0));
							Bones.BoneWeights[Bones.NumInfluences++] = File.ParticleWeights[Particle][K];
						}
					}
				}
				Cloth.MaxDistance = File.Swing;
				Cloth.BackstopDistance.Init(100.f, File.Particles.Num());
				FMwhSecClothBindOptions Options;
				Options.ForcedSection = 0;
				FString BindError;
				if (FMwhSecClothAssetBuilder::Bind(Mesh, Cloth, Lines, BindError, Options) != 1)
				{
					Errors.Add(FString::Printf(TEXT("%s %s: its cloth is not bound (%s)"), *Name, *Type, *BindError));
				}
				FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
				J->SetNumberField(TEXT("bound_again"), KeepPiecesApart(Mesh, File, Errors));
				TArray<uint16> Ride;
				TArray<uint8> RideWeight;
				if (!File.Ride.IsEmpty())
				{
					J->SetNumberField(TEXT("on_several_triangles"), RideOnSeveral(Mesh, File, Ride, RideWeight, Errors));
				}
				FAssetCompilingManager::Get().FinishCompilationForObjects({ Mesh });
				if (!MwhEditor::SaveAsset(Mesh))
				{
					Errors.Add(TEXT("cannot save ") + Mesh->GetName());
				}
				UMwhOutfitSizeData* Data = Cast<UMwhOutfitSizeData>(MwhEditor::CreateAsset(UMwhOutfitSizeData::StaticClass(), SizeFolder / (TEXT("DA_") + Name + TEXT("_") + Type)));
				Data->Mesh = Mesh;
				Data->ClothNormalTriangles = File.NormalTriangles;
				Data->ClothRide = MoveTemp(Ride);
				Data->ClothRideWeight = MoveTemp(RideWeight);
				Data->ClothFolds = File.Folds;
				Data->ClothFoldRule = File.FoldRule;
				Data->ClothRing = File.Ring;
				if (!File.Folds.IsEmpty() && !MwhOutfitFit::MakePleats(File.Folds, File.FoldRule, File.Ring, File.Particles.Num()))
				{
					Errors.Add(TEXT("pleats that do not name its particles: ") + Name + TEXT(" ") + Type);
				}
				if (!MakeRbf(Source, File.Positions, 360, 40, *Data, J))
				{
					Errors.Add(TEXT("no RBF for ") + Name + TEXT(" ") + Type);
				}
				// (the mesh build orders its vertices anew: each render vertex takes the share of the file's vertex at its place)
				TMap<FIntVector, float> ShareAt;
				TMap<FIntVector, uint8> CoverAt;
				TMap<FIntVector, uint16> TriangleAt;
				auto Place = [](const FVector3f& P) { return FIntVector(FMath::RoundToInt32(P.X * 100.f), FMath::RoundToInt32(P.Y * 100.f), FMath::RoundToInt32(P.Z * 100.f)); };
				for (int32 V = 0; V < File.Positions.Num(); ++V)
				{
					ShareAt.Add(Place(File.Positions[V]), File.Share[V]);
					if (File.Cover.IsValidIndex(V))
					{
						uint8& Depth = CoverAt.FindOrAdd(Place(File.Positions[V]), 255);
						Depth = FMath::Min(Depth, File.Cover[V]);
					}
					if (File.OwnTriangle.IsValidIndex(V))
					{
						TriangleAt.Add(Place(File.Positions[V]), File.OwnTriangle[V]);
					}
				}
				TArray<FVector3f> Built;
				TArray<int32> BuiltTriangles;
				LodGeometry(Mesh, 0, Built, BuiltTriangles);
				TArray<uint8>& Shares = Data->OwnShare.AddDefaulted_GetRef().Values;
				int32 Unplaced = 0;
				for (const FVector3f& P : Built)
				{
					const float* Share = ShareAt.Find(Place(P));
					Unplaced += Share ? 0 : 1;
					Shares.Add(uint8(FMath::RoundToInt32(255.f * FMath::Clamp(Share ? *Share : 0.f, 0.f, 1.f))));
					if (!File.Cover.IsEmpty())
					{
						Data->CoverDepth.Add(CoverAt.FindRef(Place(P)));
					}
					if (!File.OwnTriangle.IsEmpty())
					{
						// (vertices at one place, a texture seam's two, get one triangle)
						const uint16* Triangle = TriangleAt.Find(Place(P));
						Data->ClothTriangles.Add(Triangle ? *Triangle : uint16(0xFFFF));
					}
				}
				if (Unplaced > 0)
				{
					Errors.Add(FString::Printf(TEXT("%s %s: %d vertices without a share of their own weights"), *Name, *Type, Unplaced));
				}
				for (const float Share : File.ParticleShare)
				{
					Data->ParticleOwnShare.Add(uint8(FMath::RoundToInt32(255.f * FMath::Clamp(Share, 0.f, 1.f))));
				}
				constexpr int32 MapSize = 512;
				TArray<uint8> Pixels;
				RasterHiddenFaceMap(BodyIndices, BodyUv, File.Skin, MapSize, Reference->SRGB, Pixels);
				Data->BodyHiddenFaces = SaveHiddenFaceMap(*Data, Template, MapSize, Pixels, Errors);
				MwhEditor::SaveAsset(Data);
				FMwhOutfitSize* Size = Outfit->Sizes.FindByPredicate([&Type](const FMwhOutfitSize& S) { return S.Name == Type; });
				if (!Size)
				{
					Size = &Outfit->Sizes.AddDefaulted_GetRef();
				}
				Size->Name = Type;
				Size->Data = Data;
				Size->Descriptor.Reset();
				for (const int32 DV : Outfit->DescriptorVertices)
				{
					Size->Descriptor.Add(Source[DV]);
				}
				J->SetNumberField(TEXT("vertices"), Built.Num());
				J->SetNumberField(TEXT("particles"), File.Particles.Num());
				Done.Add(MakeShared<FJsonValueObject>(J));
				UE_LOGF(LogMwhWardrobeData, Display, "MWH own garment %ls %ls: %d vertices, %d particles (%.0f s)", *Name, *Type, Built.Num(), File.Particles.Num(), FPlatformTime::Seconds() - Start);
			}
			if (Outfit->Sizes.Num() != MwhBodyTypes::NumFixed)
			{
				Errors.Add(FString::Printf(TEXT("%s has %d sizes of %d"), *Name, Outfit->Sizes.Num(), MwhBodyTypes::NumFixed));
			}
			MwhEditor::SaveAsset(Outfit);
			FMwhOutfitItem* Entry = Library->Items.FindByPredicate([&Name](const FMwhOutfitItem& I) { return I.Name == Name; });
			if (!Entry)
			{
				Entry = &Library->Items.AddDefaulted_GetRef();
			}
			Entry->Name = Name;
			Entry->DisplayName = D->GetStringField(TEXT("label"));
			Entry->Outfit = Outfit;
			Entry->Source = TEXT("Own");
			if (UTexture2D* Tile = Tiles.IsEmpty() ? nullptr : MakeTile(Tiles / (TEXT("tile_") + Name + TEXT(".png")), FString(OwnRoot) / TEXT("Tiles") / (TEXT("T_Tile_") + Name)))
			{
				Entry->Thumbnail = Tile;
			}
		}
		MwhEditor::SaveAsset(Library);
		Report->SetArrayField(TEXT("built"), Done);
		Report->SetArrayField(TEXT("cloth"), StrArray(Lines));
		Report->SetArrayField(TEXT("weave"), StrArray(WeaveLines));
		Report->SetArrayField(TEXT("errors"), StrArray(Errors));
		return Errors.IsEmpty() ? 0 : 1;
	}
}

UMwhWardrobeDataCommandlet::UMwhWardrobeDataCommandlet()
{
	IsClient = false;
	IsEditor = true;
	IsServer = false;
	LogToConsole = true;
}

namespace
{
	/** -Mode=MaterialDump's graph of one material or material function, as data: every expression, its class, parameter, texture, constants, properties,
	 *  the expressions its inputs read ("<input><-<expression>.<output index>") and the material's outputs */
	void DumpMaterialGraph(const FString& Path, const TSharedRef<FJsonObject>& Report)
	{
		UObject* Object = Path.IsEmpty() ? nullptr : LoadObject<UObject>(nullptr, *Path);
		TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions;
		UMaterial* Material = Cast<UMaterial>(Object);
		UMaterialFunction* Function = Cast<UMaterialFunction>(Object);
		if (Material)
		{
			Expressions = Material->GetExpressions();
		}
		else if (Function)
		{
			Expressions = Function->GetExpressions();
		}
		else
		{
			Report->SetStringField(TEXT("error"), TEXT("no material or material function ") + Path);
		}
		TArray<TSharedPtr<FJsonValue>> Out;
		auto IndexOf = [&Expressions](const UMaterialExpression* E) { for (int32 I = 0; I < Expressions.Num(); ++I) { if (Expressions[I] == E) { return I; } } return -1; };
		for (int32 I = 0; I < Expressions.Num(); ++I)
		{
			UMaterialExpression* E = Expressions[I];
			if (!E)
			{
				continue;
			}
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetNumberField(TEXT("i"), I);
			J->SetStringField(TEXT("class"), E->GetClass()->GetName());
			TArray<FString> Captions;
			E->GetCaption(Captions);
			J->SetStringField(TEXT("caption"), FString::Join(Captions, TEXT(" | ")));
			if (!E->Desc.IsEmpty())
			{
				J->SetStringField(TEXT("desc"), E->Desc);
			}
			if (UMaterialExpressionParameter* P = Cast<UMaterialExpressionParameter>(E))
			{
				J->SetStringField(TEXT("param"), P->ParameterName.ToString());
			}
			if (UMaterialExpressionTextureSampleParameter* P = Cast<UMaterialExpressionTextureSampleParameter>(E))
			{
				J->SetStringField(TEXT("param"), P->ParameterName.ToString());
			}
			if (UMaterialExpressionTextureBase* T = Cast<UMaterialExpressionTextureBase>(E))
			{
				J->SetStringField(TEXT("texture"), T->Texture ? T->Texture->GetPathName() : TEXT(""));
			}
			if (UMaterialExpressionScalarParameter* S = Cast<UMaterialExpressionScalarParameter>(E))
			{
				J->SetNumberField(TEXT("default"), S->DefaultValue);
			}
			if (UMaterialExpressionConstant* C = Cast<UMaterialExpressionConstant>(E))
			{
				J->SetNumberField(TEXT("value"), C->R);
			}
			if (UMaterialExpressionMaterialFunctionCall* F = Cast<UMaterialExpressionMaterialFunctionCall>(E))
			{
				J->SetStringField(TEXT("function"), F->MaterialFunction ? F->MaterialFunction->GetPathName() : TEXT(""));
			}
			// (every property that is not its class's default: constants, channel masks, coordinate indices, defaults, custom code; inputs are under "in")
			TSharedRef<FJsonObject> Props = MakeShared<FJsonObject>();
			const UObject* Defaults = E->GetClass()->GetDefaultObject();
			for (TFieldIterator<FProperty> It(E->GetClass()); It; ++It)
			{
				const FProperty* Property = *It;
				const FString PropertyName = Property->GetName();
				const FStructProperty* Struct = CastField<FStructProperty>(Property);
				if (PropertyName.StartsWith(TEXT("MaterialExpression")) || PropertyName == TEXT("Material") || PropertyName == TEXT("Function") || PropertyName == TEXT("GraphNode")
					|| PropertyName == TEXT("ExpressionGUID") || PropertyName == TEXT("Outputs") || PropertyName == TEXT("FunctionInputs") || PropertyName == TEXT("FunctionOutputs")
					|| (Struct && Struct->Struct->GetName().EndsWith(TEXT("Input"))) || Property->Identical_InContainer(E, Defaults))
				{
					continue;
				}
				FString Value;
				Property->ExportText_InContainer(0, Value, E, Defaults, E, PPF_None);
				Props->SetStringField(PropertyName, Value.Left(600));
			}
			J->SetObjectField(TEXT("props"), Props);
			TArray<TSharedPtr<FJsonValue>> Outs;
			for (const FExpressionOutput& Output : E->GetOutputs())
			{
				Outs.Add(MakeShared<FJsonValueString>(Output.OutputName.ToString()));
			}
			J->SetArrayField(TEXT("outs"), Outs);
			TArray<TSharedPtr<FJsonValue>> Ins;
			for (FExpressionInputIterator It{ E }; It; ++It)
			{
				if (It->Expression)
				{
					Ins.Add(MakeShared<FJsonValueString>(FString::Printf(TEXT("%s<-%d.%d"), *E->GetInputName(It.Index).ToString(), IndexOf(It->Expression), It->OutputIndex)));
				}
			}
			J->SetArrayField(TEXT("in"), Ins);
			Out.Add(MakeShared<FJsonValueObject>(J));
		}
		Report->SetArrayField(TEXT("expressions"), Out);
		if (Material)
		{
			TSharedRef<FJsonObject> Outputs = MakeShared<FJsonObject>();
			for (int32 P = 0; P < MP_MAX; ++P)
			{
				if (FExpressionInput* In = Material->GetExpressionInputForProperty(EMaterialProperty(P)); In && In->Expression)
				{
					Outputs->SetStringField(FString::Printf(TEXT("%d"), P), FString::Printf(TEXT("%d.%d"), IndexOf(In->Expression), In->OutputIndex));
				}
			}
			Report->SetObjectField(TEXT("outputs"), Outputs);
			Report->SetStringField(TEXT("shading"), FString::Printf(TEXT("model=%d blend=%d two_sided=%d"), int32(Material->GetShadingModels().GetFirstShadingModel()), int32(Material->BlendMode), Material->TwoSided ? 1 : 0));
		}
	}
}

int32 UMwhWardrobeDataCommandlet::Main(const FString& Params)
{
	const double Start = FPlatformTime::Seconds();
	const FString Mode = ParamOr(Params, TEXT("Mode"), TEXT(""));
	const FString ReportFile = ParamOr(Params, TEXT("Report"), FPaths::ProjectSavedDir() / FString::Printf(TEXT("P5/wardrobe_%s.json"), *Mode.ToLower()));
	TSharedRef<FJsonObject> Report = MakeShared<FJsonObject>();
	Report->SetStringField(TEXT("mode"), Mode);
	// every package's dependencies known before anything is copied (a commandlet's registry has only what it scanned)
	FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get().SearchAllAssets(/*bSynchronousSearch*/ true);
	Report->SetNumberField(TEXT("registry_seconds"), FPlatformTime::Seconds() - Start);
	int32 Code = 1;
	if (Mode == TEXT("Grooms"))
	{
		Code = RunGrooms(Params, Report);
	}
	else if (Mode == TEXT("Outfits"))
	{
		Code = RunOutfits(Params, Report);
	}
	else if (Mode == TEXT("PresetOutfits"))
	{
		Code = RunPresetOutfits(Params, Report);
	}
	else if (Mode == TEXT("LegacyGarments"))
	{
		Code = RunLegacyGarments(Params, Report);
	}
	else if (Mode == TEXT("LegacyGarmentTiles"))
	{
		Code = RunLegacyGarmentTiles(Params, Report);
	}
	else if (Mode == TEXT("Presets"))
	{
		Code = RunPresets(Params, Report);
	}
	else if (Mode == TEXT("MigrationMap"))
	{
		Code = RunMigrationMap(Params, Report);
	}
	else if (Mode == TEXT("Chunks"))
	{
		Code = RunChunks(Params, Report);
	}
	else if (Mode == TEXT("Verify"))
	{
		Code = RunVerify(Params, Report);
	}
	else if (Mode == TEXT("ResizeGraph"))
	{
		Code = RunResizeGraph(Params, Report);
	}
	else if (Mode == TEXT("GroomTextures"))
	{
		Code = RunGroomTextures(Params, Report);
	}
	else if (Mode == TEXT("HairSim"))
	{
		Code = RunHairSim(Params, Report);
	}
	else if (Mode == TEXT("Secondary"))
	{
		Code = RunSecondary(Params, Report);
	}
	else if (Mode == TEXT("LegacyHidden"))
	{
		Code = RunLegacyHidden(Params, Report);
	}
	else if (Mode == TEXT("LegacyCloth"))
	{
		Code = RunLegacyCloth(Params, Report);
	}
	else if (Mode == TEXT("LegacyWhole"))
	{
		Code = RunLegacyWhole(Params, Report);
	}
	else if (Mode == TEXT("OwnGarments"))
	{
		Code = RunOwnGarments(Params, Report);
	}
	else if (Mode == TEXT("LegacyLook"))
	{
		Code = RunLegacyLook(Params, Report);
	}
	else if (Mode == TEXT("MaterialDump"))
	{
		// checks: a material's graph as data (-Material=<object path>; a material function too): every expression, its class, parameter, texture, constants,
		// the expressions its inputs read and the material's outputs (Docs/CYCLE7.md: the legacy fabric master against ours)
		const FString Path = ParamOr(Params, TEXT("Material"), TEXT(""));
		// (-Instances=<path,path,...>: material instances' static switches as they resolve, each with its parents', for the legacy garments' own)
		TArray<FString> InstancePaths;
		ParamOr(Params, TEXT("Instances"), TEXT("")).ParseIntoArray(InstancePaths, TEXT(","));
		TSharedRef<FJsonObject> Switches = MakeShared<FJsonObject>();
		for (const FString& InstancePath : InstancePaths)
		{
			UMaterialInstance* Instance = LoadObject<UMaterialInstance>(nullptr, *InstancePath);
			if (!Instance)
			{
				Switches->SetStringField(InstancePath, TEXT("not found"));
				continue;
			}
			TSharedRef<FJsonObject> One = MakeShared<FJsonObject>();
			TArray<FMaterialParameterInfo> Infos;
			TArray<FGuid> Ids;
			Instance->GetAllStaticSwitchParameterInfo(Infos, Ids);
			for (const FMaterialParameterInfo& Info : Infos)
			{
				bool bValue = false;
				FGuid Id;
				if (Instance->GetStaticSwitchParameterValue(Info, bValue, Id))
				{
					One->SetBoolField(Info.Name.ToString(), bValue);
				}
			}
			Switches->SetObjectField(InstancePath, One);
		}
		Report->SetObjectField(TEXT("switches"), Switches);
		// (-Materials=<path,path,...>: several graphs in one run, each under "dumps": a master's functions, the Jeans' master)
		TArray<FString> MaterialPaths;
		ParamOr(Params, TEXT("Materials"), TEXT("")).ParseIntoArray(MaterialPaths, TEXT(","));
		if (!Path.IsEmpty() || (InstancePaths.IsEmpty() && MaterialPaths.IsEmpty()))
		{
			DumpMaterialGraph(Path, Report);
		}
		if (!MaterialPaths.IsEmpty())
		{
			TSharedRef<FJsonObject> Dumps = MakeShared<FJsonObject>();
			for (const FString& MaterialPath : MaterialPaths)
			{
				TSharedRef<FJsonObject> One = MakeShared<FJsonObject>();
				DumpMaterialGraph(MaterialPath, One);
				Dumps->SetObjectField(MaterialPath, One);
			}
			Report->SetObjectField(TEXT("dumps"), Dumps);
		}
	}
	else
	{
		Report->SetStringField(TEXT("error"), TEXT("unknown -Mode (Grooms, GroomTextures, Outfits, LegacyGarments, LegacyGarmentTiles, LegacyHidden, LegacyWhole, LegacyCloth, OwnGarments, Presets, MigrationMap, Chunks, Verify, ResizeGraph, HairSim, Secondary)"));
	}
	Report->SetNumberField(TEXT("exit"), Code);
	Report->SetNumberField(TEXT("seconds"), FPlatformTime::Seconds() - Start);
	MwhEditor::WriteJson(Report, ReportFile);
	UE_LOGF(LogMwhWardrobeData, Display, "MWH wardrobe data %ls exit=%d (%.1f s) -> %ls", *Mode, Code, FPlatformTime::Seconds() - Start, *ReportFile);
	return Code;
}
