#include "MwhCreatorDataCommandlet.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "AssetToolsModule.h"
#include "Dom/JsonObject.h"
#include "EditorAssetLibrary.h"
#include "Engine/DataTable.h"
#include "Engine/PrimaryAssetLabel.h"
#include "Engine/Texture2D.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Subsystem/MetaHumanCharacterBodyTextureUtils.h"
#include "Subsystem/MetaHumanCharacterSkinMaterials.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "IAssetTools.h"
#include "ImageCore.h"
#include "ImageUtils.h"
#include "Interfaces/IPluginManager.h"
#include "JsonObjectConverter.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpression.h"
#include "MaterialEditingLibrary.h"
#include "Materials/MaterialExpressionComponentMask.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionConstant2Vector.h"
#include "Materials/MaterialExpressionConstant3Vector.h"
#include "Materials/MaterialExpressionConstant4Vector.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionStaticSwitchParameter.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTextureObjectParameter.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialExpressionMaterialFunctionCall.h"
#include "Materials/MaterialExpressionNamedReroute.h"
#include "Materials/MaterialExpressionReroute.h"
#include "Materials/MaterialExpressionStaticSwitch.h"
#include "Materials/MaterialExpressionTextureBase.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstance.h"
#include "MetaHumanCharacter.h"
#include "MetaHumanFaceTextureSynthesizer.h"
#include "Misc/FileHelper.h"
#include "Misc/ObjectThumbnail.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "MwhCharacterFile.h"
#include "MwhCreatorTypes.h"
#include "MwhEditorUtils.h"
#include "MwhSkinSynthesis.h"
#include "ObjectTools.h"
#include "UObject/GCObjectScopeGuard.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhCreatorData, Log, All);

namespace
{
	using MwhEditor::CopyRoot;
	using MwhEditor::CreatorMount;
	using MwhEditor::IsGameSafe;
	using MwhEditor::ParamOr;
	using MwhEditor::ReadJson;
	using MwhEditor::Str;

	FString CreatorContentDir()
	{
		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("MetaHumanCharacter"));
		return Plugin ? Plugin->GetContentDir() : FString();
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Inspect: every expression of a material (and of the functions it calls) with its inputs
	// ---------------------------------------------------------------------------------------------------------------

	TSharedRef<FJsonObject> DumpExpressions(TConstArrayView<TObjectPtr<UMaterialExpression>> Expressions, TSet<UMaterialFunctionInterface*>& Functions)
	{
		TMap<const UMaterialExpression*, int32> IndexOf;
		for (int32 Index = 0; Index < Expressions.Num(); ++Index)
		{
			IndexOf.Add(Expressions[Index], Index);
		}
		TArray<TSharedPtr<FJsonValue>> Nodes;
		for (int32 Index = 0; Index < Expressions.Num(); ++Index)
		{
			UMaterialExpression* E = Expressions[Index];
			TSharedRef<FJsonObject> N = MakeShared<FJsonObject>();
			N->SetNumberField(TEXT("i"), Index);
			N->SetStringField(TEXT("class"), E ? E->GetClass()->GetName().Replace(TEXT("MaterialExpression"), TEXT("")) : TEXT("null"));
			if (!E)
			{
				Nodes.Add(MakeShared<FJsonValueObject>(N));
				continue;
			}
			N->SetStringField(TEXT("name"), E->GetName());
			if (!E->Desc.IsEmpty())
			{
				N->SetStringField(TEXT("desc"), E->Desc);
			}
			if (E->GetParameterName() != NAME_None)
			{
				N->SetStringField(TEXT("param"), E->GetParameterName().ToString());
			}
			if (const UMaterialExpressionTextureBase* T = Cast<UMaterialExpressionTextureBase>(E))
			{
				N->SetStringField(TEXT("texture"), T->Texture ? T->Texture->GetPathName() : TEXT(""));
				N->SetNumberField(TEXT("sampler_type"), int32(T->SamplerType));
			}
			if (const UMaterialExpressionTextureSample* S = Cast<UMaterialExpressionTextureSample>(E))
			{
				N->SetNumberField(TEXT("sampler_source"), int32(S->SamplerSource));
				N->SetNumberField(TEXT("mip_mode"), int32(S->MipValueMode));
			}
			if (const UMaterialExpressionMaterialFunctionCall* F = Cast<UMaterialExpressionMaterialFunctionCall>(E))
			{
				N->SetStringField(TEXT("function"), F->MaterialFunction ? F->MaterialFunction->GetPathName() : TEXT(""));
				if (F->MaterialFunction)
				{
					Functions.Add(F->MaterialFunction);
				}
			}
			if (const UMaterialExpressionCustom* C = Cast<UMaterialExpressionCustom>(E))
			{
				N->SetStringField(TEXT("code"), C->Code);
			}
			// (constants and parameter defaults: what a gizmo's colours and weights are made of)
			if (const UMaterialExpressionConstant* K = Cast<UMaterialExpressionConstant>(E))
			{
				N->SetNumberField(TEXT("value"), K->R);
			}
			if (const UMaterialExpressionConstant2Vector* K2 = Cast<UMaterialExpressionConstant2Vector>(E))
			{
				N->SetStringField(TEXT("value"), FString::Printf(TEXT("%g %g"), K2->R, K2->G));
			}
			if (const UMaterialExpressionConstant3Vector* K3 = Cast<UMaterialExpressionConstant3Vector>(E))
			{
				N->SetStringField(TEXT("value"), K3->Constant.ToString());
			}
			if (const UMaterialExpressionConstant4Vector* K4 = Cast<UMaterialExpressionConstant4Vector>(E))
			{
				N->SetStringField(TEXT("value"), K4->Constant.ToString());
			}
			if (const UMaterialExpressionScalarParameter* SP = Cast<UMaterialExpressionScalarParameter>(E))
			{
				N->SetNumberField(TEXT("default"), SP->DefaultValue);
			}
			if (const UMaterialExpressionVectorParameter* VP = Cast<UMaterialExpressionVectorParameter>(E))
			{
				N->SetStringField(TEXT("default"), VP->DefaultValue.ToString());
			}
			if (const UMaterialExpressionNamedRerouteDeclaration* D = Cast<UMaterialExpressionNamedRerouteDeclaration>(E))
			{
				N->SetStringField(TEXT("reroute"), D->Name.ToString());
			}
			if (const UMaterialExpressionNamedRerouteUsage* U = Cast<UMaterialExpressionNamedRerouteUsage>(E))
			{
				N->SetNumberField(TEXT("decl"), U->Declaration && IndexOf.Contains(U->Declaration) ? IndexOf[U->Declaration] : -1);
				N->SetStringField(TEXT("reroute"), U->Declaration ? U->Declaration->Name.ToString() : TEXT(""));
			}
			TArray<TSharedPtr<FJsonValue>> Inputs;
			for (FExpressionInputIterator It{ E }; It; ++It)
			{
				const FExpressionInput* Input = It.Input;
				if (!Input->Expression)
				{
					continue;
				}
				TSharedRef<FJsonObject> I = MakeShared<FJsonObject>();
				I->SetStringField(TEXT("in"), E->GetInputName(It.Index).ToString());
				I->SetNumberField(TEXT("from"), IndexOf.Contains(Input->Expression) ? IndexOf[Input->Expression] : -1);
				I->SetNumberField(TEXT("out"), Input->OutputIndex);
				Inputs.Add(MakeShared<FJsonValueObject>(I));
			}
			N->SetArrayField(TEXT("inputs"), Inputs);
			Nodes.Add(MakeShared<FJsonValueObject>(N));
		}
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetArrayField(TEXT("nodes"), Nodes);
		return Out;
	}

	int32 RunInspect(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		TArray<FString> Paths;
		ParamOr(Params, TEXT("Materials"), TEXT("")).ParseIntoArray(Paths, TEXT(";"));
		TSharedRef<FJsonObject> Materials = MakeShared<FJsonObject>();
		TSet<UMaterialFunctionInterface*> Functions;
		for (const FString& Path : Paths)
		{
			UMaterial* Material = LoadObject<UMaterial>(nullptr, *Path);
			if (!Material)
			{
				Materials->SetStringField(Path, TEXT("not a UMaterial"));
				continue;
			}
			TSharedRef<FJsonObject> M = DumpExpressions(Material->GetExpressions(), Functions);
			TSharedRef<FJsonObject> Roots = MakeShared<FJsonObject>();
			if (const UMaterialEditorOnlyData* Data = Material->GetEditorOnlyData())
			{
				TConstArrayView<TObjectPtr<UMaterialExpression>> All = Material->GetExpressions();
				auto Root = [&Roots, &All](const TCHAR* Name, const FExpressionInput& Input)
				{
					if (Input.Expression)
					{
						Roots->SetNumberField(Name, All.Find(Input.Expression));
						Roots->SetNumberField(FString(Name) + TEXT("_out"), Input.OutputIndex);
					}
				};
				Root(TEXT("MaterialAttributes"), Data->MaterialAttributes);
				Root(TEXT("BaseColor"), Data->BaseColor);
				Root(TEXT("Normal"), Data->Normal);
				Root(TEXT("Roughness"), Data->Roughness);
				Root(TEXT("SubsurfaceColor"), Data->SubsurfaceColor);
			}
			M->SetObjectField(TEXT("roots"), Roots);
			Materials->SetObjectField(Path, M);
		}
		// the functions they call, transitively
		TSharedRef<FJsonObject> FunctionsJson = MakeShared<FJsonObject>();
		TSet<UMaterialFunctionInterface*> Done;
		while (true)
		{
			TArray<UMaterialFunctionInterface*> Todo;
			for (UMaterialFunctionInterface* F : Functions)
			{
				if (!Done.Contains(F))
				{
					Todo.Add(F);
				}
			}
			if (Todo.IsEmpty())
			{
				break;
			}
			for (UMaterialFunctionInterface* F : Todo)
			{
				Done.Add(F);
				if (UMaterialFunction* Function = Cast<UMaterialFunction>(F))
				{
					FunctionsJson->SetObjectField(Function->GetPathName(), DumpExpressions(Function->GetExpressions(), Functions));
				}
			}
		}
		Report->SetObjectField(TEXT("materials"), Materials);
		Report->SetObjectField(TEXT("functions"), FunctionsJson);
		return 0;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// CopyCreator: the Creator's preview materials and the textures its appliers pick, into /Game
	// ---------------------------------------------------------------------------------------------------------------

	TArray<FString> CreatorRoots()
	{
		TArray<FString> Roots = {
			TEXT("Materials/MI_Skin_Head_UI_LOD0"), TEXT("Materials/MI_Skin_Head_UI_LOD1"), TEXT("Materials/MI_Skin_Head_UI_LOD2"),
			TEXT("Materials/MI_Skin_Head_UI_LOD3"), TEXT("Materials/MI_Skin_Head_UI_LOD4"), TEXT("Materials/MI_Skin_Head_UI_LOD57"),
			TEXT("Materials/MI_Teeth_MHC_UI"), TEXT("Materials/MI_Eye_Left_MHC"), TEXT("Materials/MI_Eye_Right_MHC"),
			TEXT("Materials/MI_Eyelashes_LowerLODs"), TEXT("Materials/MI_Eyelashes_HigherLODs"), TEXT("Materials/M_Hide"),
			// the Topology preview material (the Creator's Default): the grey textured head, eyes, teeth and body
			TEXT("Materials/M_GrayTexture_Head"), TEXT("Materials/M_GrayTexture_Eyes"), TEXT("Materials/M_GrayTexture_Teeth"), TEXT("Materials/M_GrayTexture_Body"),
			TEXT("Lookdev_UHM/Eye/Materials/MI_eye_lacrimal_fluid_unified"), TEXT("Lookdev_UHM/Eye/Materials/MI_eye_occlusion_unified"),
			TEXT("Lookdev_UHM/Common/Textures/Placeholders/T_Flat_Black_M"),
			TEXT("Textures/ArtistDelights/Foundation/T_FoundationConcealer_001"),
			TEXT("Textures/Shared/1K/T_Underwear_M"),
			// the iris colour picker image (hue across, value down), as the Creator's eye panel shows it
			TEXT("Lookdev_UHM/Eye/Textures/T_iris_color_picker"),
		};
		for (const TCHAR* Type : { TEXT("ThinLiner"), TEXT("SoftSmokey"), TEXT("FullThinLiner"), TEXT("CatEye"), TEXT("PandaSmudge"),
			TEXT("DramaticSmudge"), TEXT("DoubleMod"), TEXT("ClassicBar") })
		{
			Roots.Add(FString::Printf(TEXT("Textures/ArtistDelights/EyeMakeup/T_EyeMakeup_%s"), Type));
		}
		for (const TCHAR* Type : { TEXT("Angled"), TEXT("Apple"), TEXT("LowSweep"), TEXT("HighCurve") })
		{
			Roots.Add(FString::Printf(TEXT("Textures/ArtistDelights/BlushMakeup/T_BlushMakeup_%s"), Type));
		}
		for (const TCHAR* Type : { TEXT("Natural"), TEXT("Hollywood"), TEXT("Cupid") })
		{
			Roots.Add(FString::Printf(TEXT("Textures/ArtistDelights/LipsMakeup/T_LipsMakeup_%s"), Type));
		}
		for (int32 Mask = 1; Mask <= 3; ++Mask)
		{
			Roots.Add(FString::Printf(TEXT("Textures/ArtistDelights/Freckles/T_Freckles_%03d"), Mask));
		}
		for (TCHAR Pattern = TEXT('A'); Pattern <= TEXT('I'); ++Pattern)
		{
			Roots.Add(FString::Printf(TEXT("Lookdev_UHM/Eye/Textures/Iris/T_Iris_%c_M"), Pattern));
			Roots.Add(FString::Printf(TEXT("Lookdev_UHM/Eye/Textures/Iris/T_Iris_%c_N"), Pattern));
		}
		for (const TCHAR* Type : { TEXT("S_Sparse"), TEXT("S_Fine"), TEXT("S_Thin"), TEXT("L_SlightCurl"), TEXT("L_Curl"), TEXT("L_ThickCurl") })
		{
			Roots.Add(FString::Printf(TEXT("Textures/Eyelashes/T_Eyelashes_%s_Coverage"), Type));
		}
		// the head's chest area: tone halves (V1, V2) and the body surface maps the Creator's 9 body textures map to
		for (int32 Tone = 1; Tone <= 2; ++Tone)
		{
			Roots.Add(FString::Printf(TEXT("Optional/BodyTextures/T_Skin_V%d_Chest_BC"), Tone));
		}
		for (int32 Id : { 5, 18, 23, 12, 13, 15, 35, 11, 21 })
		{
			Roots.Add(FString::Printf(TEXT("Optional/BodyTextures/SurfaceDetail/T_Chr%04d_Chest_N"), Id));
			Roots.Add(FString::Printf(TEXT("Optional/BodyTextures/SurfaceDetail/T_Chr%04d_Chest_Ca"), Id));
		}
		return Roots;
	}

	FString CopyDestination(const FString& Source)
	{
		const FString Copy = MwhEditor::CreatorCopyOf(Source);
		// another plugin's content: under its mount name
		return Copy.IsEmpty() ? FString(CopyRoot) + TEXT("_") + Source.RightChop(1) : Copy;
	}

	int32 RunCopyCreator(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.ScanPathsSynchronous({ TEXT("/MetaHumanCharacter") }, /*bForceRescan*/ true);

		FString Only;
		FParse::Value(*Params, TEXT("Only="), Only);
		TArray<FName> Roots;
		TArray<TSharedPtr<FJsonValue>> Missing;
		for (const FString& Root : CreatorRoots())
		{
			if (!Only.IsEmpty() && !Root.Contains(Only))
			{
				continue;
			}
			const FString Package = FString(CreatorMount) + Root;
			if (FPackageName::DoesPackageExist(Package))
			{
				Roots.Add(FName(*Package));
			}
			else
			{
				Missing.Add(Str(Package));
			}
		}
		Report->SetArrayField(TEXT("missing_roots"), Missing);

		// every plugin package they need (anything outside /Game, /Engine, /Script)
		TArray<FName> Closure;
		{
			TArray<FName> Todo = Roots;
			TSet<FName> Seen;
			while (!Todo.IsEmpty())
			{
				const FName Package = Todo.Pop();
				if (Seen.Contains(Package))
				{
					continue;
				}
				Seen.Add(Package);
				Closure.Add(Package);
				TArray<FName> Dependencies;
				Registry.GetDependencies(Package, Dependencies, UE::AssetRegistry::EDependencyCategory::Package);
				for (const FName& Dependency : Dependencies)
				{
					if (!IsGameSafe(Dependency.ToString()))
					{
						Todo.Add(Dependency);
					}
				}
			}
		}
		TMap<FString, FString> SourceAndDest;
		TArray<TSharedPtr<FJsonValue>> Copied;
		for (const FName& Package : Closure)
		{
			const FString Dest = CopyDestination(Package.ToString());
			if (!Only.IsEmpty() && FPackageName::DoesPackageExist(Dest))
			{
				continue;   // (an earlier copy: left as it is)
			}
			SourceAndDest.Add(Package.ToString(), Dest);
			Copied.Add(Str(Package.ToString() + TEXT(" -> ") + Dest));
		}
		Report->SetArrayField(TEXT("copies"), Copied);
		UE_LOGF(LogMwhCreatorData, Display, "MWH copy: %d roots, %d packages", Roots.Num(), SourceAndDest.Num());

		IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
		const bool bOk = AssetTools.AdvancedCopyPackages(SourceAndDest, /*bForceAutosave*/ false, /*bCopyOverAllDestinationOverlaps*/ true);
		Report->SetBoolField(TEXT("copied"), bOk);
		if (!bOk)
		{
			return 1;
		}
		// the copies are in memory with their references re-pointed; the copy's own save asks the (absent) user: save here
		int32 Saved = 0;
		TArray<TSharedPtr<FJsonValue>> NotSaved;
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
				NotSaved.Add(Str(Pair.Value + (Package ? TEXT(" (no asset)") : TEXT(" (not duplicated)"))));
			}
		}
		Report->SetNumberField(TEXT("saved"), Saved);
		Report->SetArrayField(TEXT("not_saved"), NotSaved);

		// what the copies still reference outside /Game, /Engine, /Script
		TArray<FString> Files;
		for (const TPair<FString, FString>& Pair : SourceAndDest)
		{
			Files.Add(FPackageName::LongPackageNameToFilename(Pair.Value, FPackageName::GetAssetPackageExtension()));
		}
		Registry.ScanFilesSynchronous(Files, /*bForceRescan*/ true);
		TArray<TSharedPtr<FJsonValue>> Outside;
		for (const TPair<FString, FString>& Pair : SourceAndDest)
		{
			TArray<FName> Dependencies;
			Registry.GetDependencies(FName(*Pair.Value), Dependencies, UE::AssetRegistry::EDependencyCategory::Package);
			for (const FName& Dependency : Dependencies)
			{
				if (!IsGameSafe(Dependency.ToString()))
				{
					Outside.Add(Str(Dependency.ToString() + TEXT(" <- ") + Pair.Value));
				}
			}
		}
		Report->SetArrayField(TEXT("outside_references"), Outside);
		return Outside.IsEmpty() ? 0 : 2;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// SkinModel: the tone model and per-index texture sets
	// ---------------------------------------------------------------------------------------------------------------

	/** One array of the TS model archive (compressed.ar): rows x columns of WordSize-byte values */
	struct FTsArray
	{
		int32 Rows = 0;
		int32 Columns = 0;
		int32 WordSize = 0;
		TArray<uint8> Data;

		template<typename T> const T* As() const { return reinterpret_cast<const T*>(Data.GetData()); }
		int64 Count() const { return int64(Rows) * Columns; }
	};

	/** Reads the next array; bKeep false decompresses and drops it (the archive has no index to skip by) */
	bool ReadTsArray(FArchive& Ar, FTsArray& Out, bool bKeep)
	{
		int32 Size = 0;
		Ar << Out.Rows << Out.Columns << Out.WordSize << Size;
		if (Ar.IsError() || Size < 0)
		{
			return false;
		}
		if (Size > 0)
		{
			TArray<uint8> Buffer;
			Buffer.SetNumUninitialized(Size);
			Ar.SerializeCompressedNew(Buffer.GetData(), Size, NAME_Oodle, NAME_Oodle, COMPRESS_BiasMemory);
			if (bKeep)
			{
				Out.Data = MoveTemp(Buffer);
			}
		}
		return !Ar.IsError();
	}

	/** The parts of the Creator's texture synthesis model the runtime needs (the archive layout: 6 model arrays, then
	 *  per map 0..3 the albedo HF, albedo LF and normal HF arrays, then cavity HF) */
	struct FTsModel
	{
		FTsArray LFModel, Mean, Scales, Basis, V1Ranges, YellowMask;
		FTsArray AlbedoLF0;
	};

	bool ReadTsModel(const FString& File, FTsModel& Out, FString& Error)
	{
		TUniquePtr<FArchive> Ar(IFileManager::Get().CreateFileReader(*File));
		if (!Ar)
		{
			Error = TEXT("cannot open ") + File;
			return false;
		}
		FTsArray* Model[6] = { &Out.LFModel, &Out.Mean, &Out.Scales, &Out.Basis, &Out.V1Ranges, &Out.YellowMask };
		for (int32 Index = 0; Index < 6; ++Index)
		{
			int32 Type = -1;
			*Ar << Type;
			if (Type != Index || !ReadTsArray(*Ar, *Model[Index], true))
			{
				Error = FString::Printf(TEXT("model array %d unreadable (type %d)"), Index, Type);
				return false;
			}
		}
		for (int32 Map = 0; Map < 4; ++Map)
		{
			FTsArray Skip;
			if (!ReadTsArray(*Ar, Skip, false))
			{
				Error = FString::Printf(TEXT("albedo HF %d unreadable"), Map);
				return false;
			}
			FTsArray LF;
			if (!ReadTsArray(*Ar, Map == 0 ? Out.AlbedoLF0 : LF, Map == 0))
			{
				Error = FString::Printf(TEXT("albedo LF %d unreadable"), Map);
				return false;
			}
			if (Map == 0)
			{
				// the LF complements are all we need; the rest of the archive is the editor's own 1k maps
				break;
			}
		}
		return true;
	}

	FVector2f Pair(const TSharedPtr<FJsonObject>& J, const TCHAR* Name)
	{
		const TArray<TSharedPtr<FJsonValue>>& A = J->GetArrayField(Name);
		return FVector2f(float(A[0]->AsNumber()), float(A[1]->AsNumber()));
	}

	void Range(const TArray<TSharedPtr<FJsonValue>>& Ranges, int32 Map, FVector3f& Min, FVector3f& Max)
	{
		const TArray<TSharedPtr<FJsonValue>>& R = Ranges[Map]->AsArray();
		Min = FVector3f(float(R[0]->AsNumber()), float(R[1]->AsNumber()), float(R[2]->AsNumber()));
		Max = FVector3f(float(R[3]->AsNumber()), float(R[4]->AsNumber()), float(R[5]->AsNumber()));
	}

	UTexture2D* MakeTexture(const FString& PackagePath, const FImage& Image, bool bSRGB, TextureCompressionSettings Compression,
		TextureGroup Group, int32 MaxSize)
	{
		UTexture2D* Texture = Cast<UTexture2D>(MwhEditor::CreateAsset(UTexture2D::StaticClass(), PackagePath));
		Texture->PreEditChange(nullptr);
		Texture->Source.Init(Image);
		Texture->SRGB = bSRGB;
		Texture->CompressionSettings = Compression;
		Texture->LODGroup = Group;
		Texture->MipGenSettings = TMGS_FromTextureGroup;
		Texture->MaxTextureSize = MaxSize;
		Texture->VirtualTextureStreaming = false;
		// one face texture set is fetched and shown whole when it is picked (no mip streaming on the web)
		Texture->NeverStream = true;
		Texture->PostEditChange();
		return Texture;
	}

	FString SetPath(int32 Index)
	{
		return FString::Printf(TEXT("/Game/MetaWebHuman/FaceTextures/HF_%03d"), Index);
	}

	int32 RunSkinModel(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString TsDir = ParamOr(Params, TEXT("Ts"), CreatorContentDir() / TEXT("Optional/TextureSynthesis/TS-1.3-F_UE_res-1024_nchr-153"));
		const FString FacesDir = ParamOr(Params, TEXT("Faces"), FPaths::ProjectSavedDir() / TEXT("Cloud/face"));
		const int32 HFResolution = FCString::Atoi(*ParamOr(Params, TEXT("HFResolution"), TEXT("2048")));
		const FString IndicesText = ParamOr(Params, TEXT("Indices"), TEXT("all"));
		// the cavity map as the Creator's preview shows it: the cloud's 2k map, compressed as a mask (BC1, linear); its pores
		// occlude the specular (Docs/PARITY_SKIN.md: at 1k the skin reads shinier and smoother than the Creator's)
		const int32 CavitySize = FCString::Atoi(*ParamOr(Params, TEXT("CavitySize"), TEXT("2048")));
		const TextureCompressionSettings CavityCompression = ParamOr(Params, TEXT("CavityCompression"), TEXT("Masks")) == TEXT("BC7") ? TC_BC7 : TC_Masks;
		Report->SetNumberField(TEXT("cavity_size"), CavitySize);
		Report->SetStringField(TEXT("ts"), TsDir);
		Report->SetStringField(TEXT("faces"), FacesDir);

		const TSharedPtr<FJsonObject> TsParams = ReadJson(TsDir / TEXT("ts_params.json"));
		if (!TsParams)
		{
			Report->SetStringField(TEXT("error"), TEXT("cannot read ts_params.json"));
			return 1;
		}
		const TSharedPtr<FJsonObject> ModelJson = TsParams->GetObjectField(TEXT("model"));
		const TSharedPtr<FJsonObject> Characters = TsParams->GetObjectField(TEXT("characters"));
		const int32 Res = int32(ModelJson->GetNumberField(TEXT("resolution_LF")));
		const int32 NumTextures = int32(ModelJson->GetNumberField(TEXT("n_characters")));
		const int32 Count = Res * Res * 3;

		const double ReadStart = FPlatformTime::Seconds();
		FTsModel Ts;
		FString Error;
		if (!ReadTsModel(TsDir / TEXT("compressed.ar"), Ts, Error))
		{
			Report->SetStringField(TEXT("error"), Error);
			return 1;
		}
		Report->SetNumberField(TEXT("archive_read_s"), FPlatformTime::Seconds() - ReadStart);
		auto Shape = [](const FTsArray& A) { return FString::Printf(TEXT("%dx%d w%d"), A.Rows, A.Columns, A.WordSize); };
		TSharedRef<FJsonObject> Shapes = MakeShared<FJsonObject>();
		Shapes->SetStringField(TEXT("lf_model"), Shape(Ts.LFModel));
		Shapes->SetStringField(TEXT("mean"), Shape(Ts.Mean));
		Shapes->SetStringField(TEXT("basis"), Shape(Ts.Basis));
		Shapes->SetStringField(TEXT("v1_ranges"), Shape(Ts.V1Ranges));
		Shapes->SetStringField(TEXT("yellow_mask"), Shape(Ts.YellowMask));
		Shapes->SetStringField(TEXT("albedo_lf0"), Shape(Ts.AlbedoLF0));
		Report->SetObjectField(TEXT("shapes"), Shapes);
		if (Ts.LFModel.Rows != 3 || Ts.LFModel.Columns != Count || Ts.LFModel.WordSize != 4 || Ts.Mean.Count() != 3
			|| Ts.Basis.Rows != 3 || Ts.Basis.Columns != 2 || Ts.V1Ranges.Columns != 2 || Ts.YellowMask.Count() != Count
			|| Ts.AlbedoLF0.Rows != NumTextures || Ts.AlbedoLF0.Columns != Count || Ts.AlbedoLF0.WordSize != 2)
		{
			Report->SetStringField(TEXT("error"), TEXT("unexpected model array shapes"));
			return 1;
		}

		UMwhSkinModel* Model = Cast<UMwhSkinModel>(MwhEditor::CreateAsset(UMwhSkinModel::StaticClass(), TEXT("/Game/MetaWebHuman/Skin/DA_MwhSkinModel")));
		// kept through the garbage collections between the texture sets
		TGCObjectScopeGuard<UMwhSkinModel> KeepModel(Model);
		Model->ModelVersion = ModelJson->GetStringField(TEXT("ts_version"));
		Model->Resolution = Res;
		Model->NumTextures = NumTextures;
		const float* LF = Ts.LFModel.As<float>();
		Model->Basis0 = TArray<float>(LF, Count);
		Model->Basis1 = TArray<float>(LF + Count, Count);
		Model->Basis2 = TArray<float>(LF + 2 * Count, Count);
		Model->YellowMask = TArray<float>(Ts.YellowMask.As<float>(), Count);
		const float* Mean = Ts.Mean.As<float>();
		const float* Basis = Ts.Basis.As<float>(); // 3 x 2, row-major
		Model->ToneMean = FVector3f(Mean[0], Mean[1], Mean[2]);
		Model->ToneBasisV0 = FVector3f(Basis[0], Basis[2], Basis[4]);
		Model->ToneBasisV1 = FVector3f(Basis[1], Basis[3], Basis[5]);
		const TArray<TSharedPtr<FJsonValue>>& V0Range = ModelJson->GetArrayField(TEXT("v0_range"));
		Model->V0Min = FCString::Atof(*V0Range[0]->AsString());
		Model->V0Max = FCString::Atof(*V0Range[1]->AsString());
		Model->AxisTransform = int32(ModelJson->GetNumberField(TEXT("v_ui_axis_transform")));
		for (int32 Row = 0; Row < Ts.V1Ranges.Rows; ++Row)
		{
			Model->V1Ranges.Add(FVector2f(Ts.V1Ranges.As<float>()[Row * 2], Ts.V1Ranges.As<float>()[Row * 2 + 1]));
		}
		const FString HFKey = FString::FromInt(HFResolution);
		for (int32 Index = 0; Index < NumTextures; ++Index)
		{
			const TSharedPtr<FJsonObject> C = Characters->GetObjectField(FString::Printf(TEXT("chr_%04d"), Index + 1));
			FMwhSkinTextureParams& P = Model->Textures.AddDefaulted_GetRef();
			P.GainLF = Pair(C, TEXT("gain_LF"));
			P.GainHF = Pair(C, TEXT("gain_HF"));
			P.RednessHF = Pair(C, TEXT("redness_HF"));
			P.SaturationHF = Pair(C, TEXT("saturation_HF"));
			P.YellownessLF = Pair(C, TEXT("yellowness_LF"));
			P.UChr = float(C->GetNumberField(TEXT("v_ui_chr_0")));
			const TSharedPtr<FJsonObject> Ranges = C->GetObjectField(TEXT("colour_ranges"));
			Range(Ranges->GetArrayField(TEXT("LF")), 0, P.LFRangeMin, P.LFRangeMax);
			Range(Ranges->GetObjectField(TEXT("HF"))->GetArrayField(HFKey), 0, P.HFRangeMin, P.HFRangeMax);
		}
		// the Creator's texture filters
		if (const TSharedPtr<FJsonObject> Attributes = ReadJson(TsDir / TEXT("texture_attributes.json")))
		{
			for (const TSharedPtr<FJsonValue>& Name : Attributes->GetArrayField(TEXT("order")))
			{
				const TSharedPtr<FJsonObject> A = Attributes->GetObjectField(TEXT("attributes"))->GetObjectField(Name->AsString());
				Model->AttributeNames.Add(Name->AsString());
				FString Names = Name->AsString();
				for (const TSharedPtr<FJsonValue>& V : A->GetArrayField(TEXT("names")))
				{
					Names += TEXT("|") + V->AsString();
				}
				Model->AttributeValueNames.Add(Names);
				for (const TSharedPtr<FJsonValue>& V : A->GetArrayField(TEXT("values")))
				{
					Model->AttributeValues.Add(uint8(V->AsNumber()));
				}
			}
		}

		// the Creator's per-index skin parameter overrides (reset to the material's defaults, then the index's row)
		Model->ParameterOverrides.SetNum(NumTextures);
		if (const UDataTable* Table = LoadObject<UDataTable>(nullptr, TEXT("/MetaHumanCharacter/Materials/DT_SkinMaterialParameterOverrides.DT_SkinMaterialParameterOverrides")))
		{
			TSet<FName> AllNames;
			int32 RowCount = 0;
			for (const TPair<FName, uint8*>& Row : Table->GetRowMap())
			{
				const FMetaHumanCharacterSkinMaterialOverrideRow* Overrides = reinterpret_cast<const FMetaHumanCharacterSkinMaterialOverrideRow*>(Row.Value);
				const int32 Index = FCString::Atoi(*Row.Key.ToString());
				for (const TPair<FName, float>& Value : Overrides->ScalarParameterValues)
				{
					AllNames.Add(Value.Key);
					if (Model->ParameterOverrides.IsValidIndex(Index) && Row.Key.ToString().IsNumeric())
					{
						Model->ParameterOverrides[Index].Scalars.Add(Value.Key, Value.Value);
					}
				}
				++RowCount;
			}
			Model->OverrideParameterNames = AllNames.Array();
			Model->OverrideParameterNames.Sort([](const FName& A, const FName& B) { return A.LexicalLess(B); });
			Report->SetNumberField(TEXT("override_rows"), RowCount);
			Report->SetNumberField(TEXT("override_parameters"), Model->OverrideParameterNames.Num());
		}
		else
		{
			Report->SetStringField(TEXT("override_table"), TEXT("missing"));
		}

		// per-index sets: textures from the baked folder, the LF complement from the archive
		TArray<int32> Indices;
		if (IndicesText == TEXT("all"))
		{
			for (int32 Index = 0; Index < NumTextures; ++Index)
			{
				Indices.Add(Index);
			}
		}
		else
		{
			TArray<FString> Parts;
			IndicesText.ParseIntoArray(Parts, TEXT(","));
			for (const FString& Part : Parts)
			{
				FString A, B;
				if (Part.Split(TEXT("-"), &A, &B))
				{
					for (int32 Index = FCString::Atoi(*A); Index <= FCString::Atoi(*B); ++Index)
					{
						Indices.Add(Index);
					}
				}
				else
				{
					Indices.Add(FCString::Atoi(*Part));
				}
			}
		}
		Model->HasTextureSet.Init(false, NumTextures);
		for (int32 Index = 0; Index < NumTextures; ++Index)
		{
			Model->HasTextureSet[Index] = UEditorAssetLibrary::DoesAssetExist(SetPath(Index) / FString::Printf(TEXT("DA_HF_%03d"), Index));
		}
		TArray<TSharedPtr<FJsonValue>> Sets;
		const double SetsStart = FPlatformTime::Seconds();
		for (int32 Index : Indices)
		{
			if (Index < 0 || Index >= NumTextures)
			{
				continue;
			}
			const FString Dir = FacesDir / FString::Printf(TEXT("hf_%03d"), Index);
			FImage Albedo, Normal, Cavity;
			const bool bFiles = FImageUtils::LoadImage(*(Dir / TEXT("Basecolor_2k.png")), Albedo)
				&& FImageUtils::LoadImage(*(Dir / TEXT("Normal_2k.png")), Normal) && FImageUtils::LoadImage(*(Dir / TEXT("Cavity_2k.png")), Cavity);
			TSharedRef<FJsonObject> S = MakeShared<FJsonObject>();
			S->SetNumberField(TEXT("index"), Index);
			if (!bFiles || Albedo.SizeX != HFResolution || Normal.SizeX != HFResolution)
			{
				S->SetStringField(TEXT("error"), TEXT("missing or wrong-sized baked maps"));
				Sets.Add(MakeShared<FJsonValueObject>(S));
				continue;
			}
			S->SetStringField(TEXT("formats"), FString::Printf(TEXT("albedo %d normal %d cavity %d"), int32(Albedo.Format), int32(Normal.Format), int32(Cavity.Format)));
			const FString Base = SetPath(Index);
			const FString Tag = FString::Printf(TEXT("HF_%03d"), Index);
			UMwhFaceTextureSet* Set = Cast<UMwhFaceTextureSet>(MwhEditor::CreateAsset(UMwhFaceTextureSet::StaticClass(), Base / (TEXT("DA_") + Tag)));
			Set->Index = Index;
			Set->Albedo = MakeTexture(Base / (TEXT("T_") + Tag + TEXT("_Albedo")), Albedo, false, TC_BC7, TEXTUREGROUP_Character, 0);
			Set->Normal = MakeTexture(Base / (TEXT("T_") + Tag + TEXT("_Normal")), Normal, false, TC_Normalmap, TEXTUREGROUP_CharacterNormalMap, 0);
			Set->Cavity = MakeTexture(Base / (TEXT("T_") + Tag + TEXT("_Cavity")), Cavity, false, CavityCompression, TEXTUREGROUP_CharacterSpecular, CavitySize);
			Set->LFComplement = TArray<uint16>(Ts.AlbedoLF0.As<uint16>() + int64(Index) * Count, Count);
			const bool bSaved = MwhEditor::SaveAsset(Set->Albedo) && MwhEditor::SaveAsset(Set->Normal) && MwhEditor::SaveAsset(Set->Cavity)
				&& MwhEditor::SaveAsset(Set);
			S->SetBoolField(TEXT("saved"), bSaved);
			Model->HasTextureSet[Index] = bSaved;
			Sets.Add(MakeShared<FJsonValueObject>(S));
			UE_LOGF(LogMwhCreatorData, Display, "MWH skin set %d saved=%d (%.0f s)", Index, bSaved ? 1 : 0, FPlatformTime::Seconds() - SetsStart);
			if (Sets.Num() % 8 == 0)
			{
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			}
		}
		Report->SetArrayField(TEXT("sets"), Sets);
		int32 Available = 0;
		for (bool b : Model->HasTextureSet)
		{
			Available += b ? 1 : 0;
		}
		Report->SetNumberField(TEXT("sets_available"), Available);
		return MwhEditor::SaveAsset(Model) ? 0 : 1;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// SkinSets4k: per face texture index the cloud's 4k maps, as a set of their own beside the 2k one
	// ---------------------------------------------------------------------------------------------------------------

	FString SetPath4k(int32 Index)
	{
		return FString::Printf(TEXT("/Game/MetaWebHuman/FaceTextures4k/HF_%03d"), Index);
	}

	/**
	 * The 4k set of each index: albedo (BC7), normal (BC5) and cavity (BC1) as the 2k set is compressed, whole (no mip streaming),
	 * in a folder of their own that the chunk step puts in a container beside the others; the 2k set stays what loads first (it
	 * carries the index's low-frequency complement). The model gets each index's 4096 value range of the albedo and the flag.
	 * -Faces=<folder of hf_NNN/{Basecolor,Normal,Cavity}_4k.png>, -Indices=all|a,b|a-b, -HFResolution=4096.
	 */
	int32 RunSkinSets4k(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString TsDir = ParamOr(Params, TEXT("Ts"), CreatorContentDir() / TEXT("Optional/TextureSynthesis/TS-1.3-F_UE_res-1024_nchr-153"));
		const FString FacesDir = ParamOr(Params, TEXT("Faces"), FPaths::ProjectSavedDir() / TEXT("Cloud/face4k"));
		const int32 Resolution = FCString::Atoi(*ParamOr(Params, TEXT("HFResolution"), TEXT("4096")));
		const FString IndicesText = ParamOr(Params, TEXT("Indices"), TEXT("all"));
		Report->SetStringField(TEXT("faces"), FacesDir);
		UMwhSkinModel* Model = LoadObject<UMwhSkinModel>(nullptr, TEXT("/Game/MetaWebHuman/Skin/DA_MwhSkinModel.DA_MwhSkinModel"));
		const TSharedPtr<FJsonObject> TsParams = ReadJson(TsDir / TEXT("ts_params.json"));
		if (!Model || !TsParams)
		{
			Report->SetStringField(TEXT("error"), TEXT("run -Mode=SkinModel first (or ts_params.json unreadable)"));
			return 1;
		}
		TGCObjectScopeGuard<UMwhSkinModel> KeepModel(Model);
		const TSharedPtr<FJsonObject> Characters = TsParams->GetObjectField(TEXT("characters"));
		const FString HFKey = FString::FromInt(Resolution);
		for (int32 Index = 0; Index < Model->Textures.Num(); ++Index)
		{
			const TSharedPtr<FJsonObject> C = Characters->GetObjectField(FString::Printf(TEXT("chr_%04d"), Index + 1));
			FMwhSkinTextureParams& P = Model->Textures[Index];
			Range(C->GetObjectField(TEXT("colour_ranges"))->GetObjectField(TEXT("HF"))->GetArrayField(HFKey), 0, P.HFRangeMin4k, P.HFRangeMax4k);
		}
		TArray<int32> Indices;
		if (IndicesText == TEXT("all"))
		{
			for (int32 Index = 0; Index < Model->NumTextures; ++Index)
			{
				Indices.Add(Index);
			}
		}
		else
		{
			TArray<FString> Parts;
			IndicesText.ParseIntoArray(Parts, TEXT(","));
			for (const FString& Part : Parts)
			{
				FString A, B;
				if (Part.Split(TEXT("-"), &A, &B))
				{
					for (int32 Index = FCString::Atoi(*A); Index <= FCString::Atoi(*B); ++Index)
					{
						Indices.Add(Index);
					}
				}
				else
				{
					Indices.Add(FCString::Atoi(*Part));
				}
			}
		}
		Model->HasTextureSet4k.Init(false, Model->NumTextures);
		for (int32 Index = 0; Index < Model->NumTextures; ++Index)
		{
			Model->HasTextureSet4k[Index] = UEditorAssetLibrary::DoesAssetExist(SetPath4k(Index) / FString::Printf(TEXT("DA_HF4k_%03d"), Index));
		}
		TArray<TSharedPtr<FJsonValue>> Sets;
		const double SetsStart = FPlatformTime::Seconds();
		int32 Done = 0;
		for (int32 Index : Indices)
		{
			if (Index < 0 || Index >= Model->NumTextures)
			{
				continue;
			}
			const FString Dir = FacesDir / FString::Printf(TEXT("hf_%03d"), Index);
			FImage Albedo, Normal, Cavity;
			const bool bFiles = FImageUtils::LoadImage(*(Dir / TEXT("Basecolor_4k.png")), Albedo) && FImageUtils::LoadImage(*(Dir / TEXT("Normal_4k.png")), Normal)
				&& FImageUtils::LoadImage(*(Dir / TEXT("Cavity_4k.png")), Cavity);
			TSharedRef<FJsonObject> S = MakeShared<FJsonObject>();
			S->SetNumberField(TEXT("index"), Index);
			if (!bFiles || Albedo.SizeX != Resolution || Normal.SizeX != Resolution || Cavity.SizeX != Resolution)
			{
				S->SetStringField(TEXT("error"), TEXT("missing or wrong-sized baked maps"));
				Sets.Add(MakeShared<FJsonValueObject>(S));
				continue;
			}
			const FString Base = SetPath4k(Index);
			const FString Tag = FString::Printf(TEXT("HF4k_%03d"), Index);
			UMwhFaceTextureSet* Set = Cast<UMwhFaceTextureSet>(MwhEditor::CreateAsset(UMwhFaceTextureSet::StaticClass(), Base / (TEXT("DA_") + Tag)));
			Set->Index = Index;
			// (the same compression as the 2k set; the low-frequency complement stays with the 2k set)
			Set->Albedo = MakeTexture(Base / (TEXT("T_") + Tag + TEXT("_Albedo")), Albedo, false, TC_BC7, TEXTUREGROUP_Character, 0);
			Set->Normal = MakeTexture(Base / (TEXT("T_") + Tag + TEXT("_Normal")), Normal, false, TC_Normalmap, TEXTUREGROUP_CharacterNormalMap, 0);
			Set->Cavity = MakeTexture(Base / (TEXT("T_") + Tag + TEXT("_Cavity")), Cavity, false, TC_Masks, TEXTUREGROUP_CharacterSpecular, 0);
			const bool bSaved = MwhEditor::SaveAsset(Set->Albedo) && MwhEditor::SaveAsset(Set->Normal) && MwhEditor::SaveAsset(Set->Cavity) && MwhEditor::SaveAsset(Set);
			S->SetBoolField(TEXT("saved"), bSaved);
			Model->HasTextureSet4k[Index] = bSaved;
			Sets.Add(MakeShared<FJsonValueObject>(S));
			++Done;
			UE_LOGF(LogMwhCreatorData, Display, "MWH skin set 4k %d saved=%d (%.0f s, %d done)", Index, bSaved ? 1 : 0, FPlatformTime::Seconds() - SetsStart, Done);
			// (the editor keeps what it compresses: one set's textures are 160 MB of source and 53 MB of compressed data)
			if (Done % 4 == 0)
			{
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			}
		}
		Report->SetArrayField(TEXT("sets"), Sets);
		int32 Available = 0;
		for (bool b : Model->HasTextureSet4k)
		{
			Available += b ? 1 : 0;
		}
		Report->SetNumberField(TEXT("sets_4k_available"), Available);
		return MwhEditor::SaveAsset(Model) ? 0 : 1;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Presets
	// ---------------------------------------------------------------------------------------------------------------

	UTexture2D* SaveThumbnail(const UMetaHumanCharacter* Preset, const FString& PackagePath)
	{
		const FString File = FPackageName::LongPackageNameToFilename(Preset->GetOutermost()->GetName(), FPackageName::GetAssetPackageExtension());
		const FName FullName(*Preset->GetFullName());
		FThumbnailMap Thumbnails;
		if (!ThumbnailTools::LoadThumbnailsFromPackage(File, { FullName }, Thumbnails))
		{
			return nullptr;
		}
		FObjectThumbnail* Thumbnail = Thumbnails.Find(FullName);
		if (!Thumbnail || Thumbnail->IsEmpty())
		{
			return nullptr;
		}
		const TArray<uint8>& Pixels = Thumbnail->GetUncompressedImageData();
		const int32 W = Thumbnail->GetImageWidth();
		const int32 H = Thumbnail->GetImageHeight();
		if (Pixels.Num() != W * H * 4)
		{
			return nullptr;
		}
		FImage Image(W, H, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
		FMemory::Memcpy(Image.RawData.GetData(), Pixels.GetData(), Pixels.Num());
		UTexture2D* Texture = MakeTexture(PackagePath, Image, true, TC_Default, TEXTUREGROUP_UI, 256);
		Texture->MipGenSettings = TMGS_NoMipmaps;
		Texture->PostEditChange();
		return MwhEditor::SaveAsset(Texture) ? Texture : nullptr;
	}

	/**
	 * -Source=<package folder of migrated MetaHuman Characters, e.g. /Game/LegacyPresets> makes the Legacy group: the old web
	 * Creator's presets as Epic's migration made them (the project's own Migration Action), their data in
	 * /Game/MetaWebHuman/PresetsLegacy (two containers of their own, the chunk step), appended to the library after the Creator's
	 * (LegacyStart). Without it: the Creator's own presets, the library made afresh.
	 */
	int32 RunPresets(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString SourceFolder = ParamOr(Params, TEXT("Source"), TEXT(""));
		const bool bLegacy = !SourceFolder.IsEmpty();
		const FString LibraryPath = TEXT("/Game/MetaWebHuman/Presets/DA_MwhPresetLibrary");
		const FString DataRoot = bLegacy ? TEXT("/Game/MetaWebHuman/PresetsLegacy") : TEXT("/Game/MetaWebHuman/Presets");
		TArray<FString> Files;
		const FString Pattern = bLegacy ? FPackageName::LongPackageNameToFilename(SourceFolder) / TEXT("*.uasset") : CreatorContentDir() / TEXT("Optional/Presets/*.uasset");
		IFileManager::Get().FindFiles(Files, *Pattern, true, false);
		Files.Sort();
		UMwhPresetLibrary* Library = nullptr;
		if (bLegacy)
		{
			Library = LoadObject<UMwhPresetLibrary>(nullptr, *(LibraryPath + TEXT(".DA_MwhPresetLibrary")));
			if (!Library)
			{
				Report->SetStringField(TEXT("error"), TEXT("make the Creator's presets first (no library)"));
				return 1;
			}
			// (the legacy entries of an earlier run go)
			const int32 Keep = Library->LegacyStart == INDEX_NONE ? Library->Names.Num() : Library->LegacyStart;
			Library->Names.SetNum(Keep);
			Library->Presets.SetNum(Keep);
			Library->Thumbnails.SetNum(Keep);
			Library->LegacyStart = Keep;
		}
		else
		{
			Library = Cast<UMwhPresetLibrary>(MwhEditor::CreateAsset(UMwhPresetLibrary::StaticClass(), LibraryPath));
		}
		TArray<TSharedPtr<FJsonValue>> Items;
		for (const FString& File : Files)
		{
			FString Name = FPaths::GetBaseFilename(File);
			const FString Path = bLegacy ? FString::Printf(TEXT("%s/%s.%s"), *SourceFolder, *Name, *Name)
				: FString::Printf(TEXT("/MetaHumanCharacter/Optional/Presets/%s.%s"), *Name, *Name);
			TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
			Item->SetStringField(TEXT("name"), Name);
			UMetaHumanCharacter* Source = LoadObject<UMetaHumanCharacter>(nullptr, *Path);
			if (!Source)
			{
				Item->SetStringField(TEXT("error"), TEXT("cannot load"));
				Items.Add(MakeShared<FJsonValueObject>(Item));
				continue;
			}
			const FString Safe = Name.Replace(TEXT("-"), TEXT("_"));
			UMwhFacePreset* Preset = Cast<UMwhFacePreset>(MwhEditor::CreateAsset(UMwhFacePreset::StaticClass(),
				FString::Printf(TEXT("%s/Items/DA_Preset_%s"), *DataRoot, *Safe)));
			// (a legacy preset that has a Creator preset of its name, five of them, shows as the 2021 one)
			if (bLegacy && Library->Names.IndexOfByPredicate([&Name](const FString& N) { return N.Equals(Name, ESearchCase::IgnoreCase); }) != INDEX_NONE)
			{
				Name += TEXT(" (2021)");
			}
			Preset->DisplayName = Name;
			const FSharedBuffer State = Source->GetFaceStateData();
			Preset->FaceState = TArray<uint8>(static_cast<const uint8*>(State.GetData()), int32(State.GetSize()));
			const FSharedBuffer BodyState = Source->GetBodyStateData();
			Preset->BodyState = TArray<uint8>(static_cast<const uint8*>(BodyState.GetData()), int32(BodyState.GetSize()));
			Item->SetNumberField(TEXT("body_state_bytes"), Preset->BodyState.Num());
			// a preset whose body is a DNA (not a body state) would show its state's body here, not its own
			Item->SetBoolField(TEXT("body_dna"), Source->HasBodyDNA());
			Item->SetBoolField(TEXT("fixed_body_type"), Source->bFixedBodyType);
			TArray<FString> Missing;
			MwhEditor::CopyStructByName(FMetaHumanCharacterSkinSettings::StaticStruct(), &Source->SkinSettings, FMwhSkinSettings::StaticStruct(),
				&Preset->Look.SkinSettings, Missing, TEXT("Skin."));
			MwhEditor::CopyStructByName(FMetaHumanCharacterMakeupSettings::StaticStruct(), &Source->MakeupSettings, FMwhMakeupSettings::StaticStruct(),
				&Preset->Look.MakeupSettings, Missing, TEXT("Makeup."));
			MwhEditor::CopyStructByName(FMetaHumanCharacterEyesSettings::StaticStruct(), &Source->EyesSettings, FMwhEyesSettings::StaticStruct(),
				&Preset->Look.EyesSettings, Missing, TEXT("Eyes."));
			MwhEditor::CopyStructByName(FMetaHumanCharacterHeadModelSettings::StaticStruct(), &Source->HeadModelSettings, FMwhHeadModelSettings::StaticStruct(),
				&Preset->Look.HeadModelSettings, Missing, TEXT("Head."));
			MwhEditor::CopyStructByName(FMetaHumanCharacterFaceEvaluationSettings::StaticStruct(), &Source->FaceEvaluationSettings,
				FMwhFaceEvaluationSettings::StaticStruct(), &Preset->Look.FaceEvaluationSettings, Missing, TEXT("FaceEval."));
			TArray<TSharedPtr<FJsonValue>> MissingJson;
			for (const FString& M : Missing)
			{
				MissingJson.Add(Str(M));
			}
			Item->SetArrayField(TEXT("missing"), MissingJson);
			Item->SetNumberField(TEXT("face_state_bytes"), Preset->FaceState.Num());
			Item->SetNumberField(TEXT("face_texture_index"), Preset->Look.SkinSettings.Skin.FaceTextureIndex);
			Item->SetStringField(TEXT("tone"), FString::Printf(TEXT("%.4f,%.4f"), Preset->Look.SkinSettings.Skin.U, Preset->Look.SkinSettings.Skin.V));
			// (a migrated character has no thumbnail: the legacy tiles are rendered by the game, -Mode=LegacyTiles)
			UTexture2D* Thumbnail = bLegacy ? nullptr : SaveThumbnail(Source, FString::Printf(TEXT("%s/Thumbnails/T_Preset_%s"), *DataRoot, *Safe));
			Item->SetBoolField(TEXT("thumbnail"), Thumbnail != nullptr);
			Item->SetStringField(TEXT("display"), Name);
			const bool bSaved = MwhEditor::SaveAsset(Preset);
			Item->SetBoolField(TEXT("saved"), bSaved);
			Library->Names.Add(Name);
			Library->Presets.Add(Preset);
			Library->Thumbnails.Add(Thumbnail);
			Items.Add(MakeShared<FJsonValueObject>(Item));
			UE_LOGF(LogMwhCreatorData, Display, "MWH preset %ls state=%d missing=%d thumb=%d", *Name, Preset->FaceState.Num(), Missing.Num(), Thumbnail ? 1 : 0);
		}
		Report->SetArrayField(TEXT("presets"), Items);
		return MwhEditor::SaveAsset(Library) ? 0 : 1;
	}

	/**
	 * -Mode=MwhPresets -Source=<folder of .mwh files> [-Display=File=Shown~name;...] (~ is a space): a preset from each character file the game's own
	 * import wrote (Docs/IMPORT_EXPORT.md: a legacy import's mwh.export character), added to the Legacy group (or replacing the entry of
	 * its name): the character exactly as the import made it (face and body states, look, wardrobe, light), in
	 * /Game/MetaWebHuman/PresetsLegacy/Items. Its tile is made by the game (Tools/legacy_tiles.py, then -Mode=LegacyTiles).
	 */
	int32 RunMwhPresets(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString SourceFolder = ParamOr(Params, TEXT("Source"), TEXT(""));
		const FString LibraryPath = TEXT("/Game/MetaWebHuman/Presets/DA_MwhPresetLibrary");
		TMap<FString, FString> Shown;
		{
			TArray<FString> Pairs;
			ParamOr(Params, TEXT("Display"), TEXT("")).ParseIntoArray(Pairs, TEXT(";"), true);
			for (const FString& Pair : Pairs)
			{
				FString Key, Value;
				if (Pair.Split(TEXT("="), &Key, &Value))
				{
					// (a command line carries no spaces: ~ is one)
					Shown.Add(Key.TrimStartAndEnd(), Value.TrimStartAndEnd().Replace(TEXT("~"), TEXT(" ")));
				}
			}
		}
		UMwhPresetLibrary* Library = LoadObject<UMwhPresetLibrary>(nullptr, *(LibraryPath + TEXT(".DA_MwhPresetLibrary")));
		if (!Library || Library->LegacyStart == INDEX_NONE || SourceFolder.IsEmpty())
		{
			Report->SetStringField(TEXT("error"), TEXT("needs -Source=<folder of .mwh files> and a library with a Legacy group (-Mode=Presets -Source=...)"));
			return 1;
		}
		TGCObjectScopeGuard<UMwhPresetLibrary> Keep(Library);
		TArray<FString> Files;
		IFileManager::Get().FindFiles(Files, *(SourceFolder / TEXT("*.mwh")), true, false);
		Files.Sort();
		TArray<TSharedPtr<FJsonValue>> Items;
		int32 Failed = 0;
		for (const FString& File : Files)
		{
			const FString Name = FPaths::GetBaseFilename(File);
			TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
			Item->SetStringField(TEXT("file"), File);
			TArray<uint8> Bytes;
			FMwhCharacterDocument Document;
			FString Error;
			if (!FFileHelper::LoadFileToArray(Bytes, *(SourceFolder / File)) || !MwhCharacterFile::Unpack(Bytes, Document, Error))
			{
				Item->SetStringField(TEXT("error"), Error.IsEmpty() ? TEXT("cannot read") : Error);
				Items.Add(MakeShared<FJsonValueObject>(Item));
				++Failed;
				continue;
			}
			const FString Display = Shown.Contains(Name) ? Shown[Name] : Name;
			const FString Safe = Name.Replace(TEXT("-"), TEXT("_")).Replace(TEXT(" "), TEXT("_"));
			UMwhFacePreset* Preset = Cast<UMwhFacePreset>(MwhEditor::CreateAsset(UMwhFacePreset::StaticClass(),
				FString::Printf(TEXT("/Game/MetaWebHuman/PresetsLegacy/Items/DA_Preset_%s"), *Safe)));
			Preset->DisplayName = Display;
			Preset->FaceState = Document.FaceState;
			Preset->BodyState = Document.BodyState;
			Preset->Look = Document.Look;
			// the preset brings no underwear of its own (the visitor's pick), and the character wears no garment
			Preset->Look.SkinSettings.Skin.UnderwearStyle = EMwhUnderwearStyle::None;
			Preset->Wardrobe = Document.Wardrobe;
			Preset->Wardrobe.Outfit = FMwhWornItem();
			Preset->Wardrobe.OutfitSize.Reset();
			Preset->bHasLightRotation = Document.bHasLightRotation;
			Preset->LightRotation = Document.LightRotation;
			Item->SetNumberField(TEXT("face_state_bytes"), Preset->FaceState.Num());
			Item->SetNumberField(TEXT("body_state_bytes"), Preset->BodyState.Num());
			Item->SetStringField(TEXT("display"), Display);
			TArray<TSharedPtr<FJsonValue>> Worn;
			for (int32 Slot = 0; Slot < Preset->Wardrobe.Grooms.Num(); ++Slot)
			{
				Worn.Add(Str(FString::Printf(TEXT("%s=%s"), MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *Preset->Wardrobe.Grooms[Slot].Item)));
			}
			Item->SetArrayField(TEXT("grooms"), Worn);
			const bool bSaved = MwhEditor::SaveAsset(Preset);
			Item->SetBoolField(TEXT("saved"), bSaved);
			if (!bSaved)
			{
				++Failed;
			}
			// (the library's entry of that name is replaced, else the preset is the Legacy group's last)
			int32 At = Library->Names.IndexOfByPredicate([&Display](const FString& N) { return N.Equals(Display, ESearchCase::IgnoreCase); });
			if (At == INDEX_NONE || At < Library->LegacyStart)
			{
				At = Library->Names.Num();
				Library->Names.Add(Display);
				Library->Presets.Add(Preset);
				Library->Thumbnails.Add(nullptr);
			}
			else
			{
				Library->Presets[At] = Preset;
			}
			Items.Add(MakeShared<FJsonValueObject>(Item));
			UE_LOGF(LogMwhCreatorData, Display, "MWH mwh preset %ls (%ls) at %d", *Display, *File, At);
		}
		Report->SetArrayField(TEXT("presets"), Items);
		return MwhEditor::SaveAsset(Library) && Failed == 0 ? 0 : 1;
	}

	/**
	 * The Legacy group's tiles: -Tiles=<folder of <preset name>.png>, 256 x 256 renders of each preset made by the game itself
	 * (Tools/legacy_tiles.py), as UI textures in /Game/MetaWebHuman/PresetsLegacy/Thumbnails, linked in the library.
	 */
	int32 RunLegacyTiles(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString Tiles = ParamOr(Params, TEXT("Tiles"), TEXT(""));
		UMwhPresetLibrary* Library = LoadObject<UMwhPresetLibrary>(nullptr, TEXT("/Game/MetaWebHuman/Presets/DA_MwhPresetLibrary.DA_MwhPresetLibrary"));
		if (!Library || Library->LegacyStart == INDEX_NONE || Tiles.IsEmpty())
		{
			Report->SetStringField(TEXT("error"), TEXT("needs -Tiles=<folder> and a library with a Legacy group (-Mode=Presets -Source=...)"));
			return 1;
		}
		TGCObjectScopeGuard<UMwhPresetLibrary> Keep(Library);
		int32 Made = 0;
		TArray<TSharedPtr<FJsonValue>> Missing;
		// -Only=<name>;<name> (~ is a space): just those presets' tiles (a preset added after the group was made)
		TArray<FString> Only;
		ParamOr(Params, TEXT("Only"), TEXT("")).Replace(TEXT("~"), TEXT(" ")).ParseIntoArray(Only, TEXT(";"), true);
		for (int32 Index = Library->LegacyStart; Index < Library->Names.Num(); ++Index)
		{
			const FString Name = Library->Names[Index];
			if (!Only.IsEmpty() && !Only.Contains(Name))
			{
				continue;
			}
			const FString Safe = Name.Replace(TEXT("-"), TEXT("_")).Replace(TEXT(" "), TEXT("_")).Replace(TEXT("("), TEXT("")).Replace(TEXT(")"), TEXT(""));
			FImage Image;
			if (!FImageUtils::LoadImage(*(Tiles / Name + TEXT(".png")), Image))
			{
				Missing.Add(Str(Name));
				continue;
			}
			UTexture2D* Texture = MakeTexture(FString::Printf(TEXT("/Game/MetaWebHuman/PresetsLegacy/Thumbnails/T_Preset_%s"), *Safe), Image, true, TC_Default, TEXTUREGROUP_UI, 256);
			Texture->MipGenSettings = TMGS_NoMipmaps;
			Texture->PostEditChange();
			if (MwhEditor::SaveAsset(Texture))
			{
				Library->Thumbnails[Index] = Texture;
				++Made;
			}
		}
		Report->SetNumberField(TEXT("tiles_made"), Made);
		Report->SetArrayField(TEXT("missing"), Missing);
		return MwhEditor::SaveAsset(Library) && Missing.IsEmpty() ? 0 : 1;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// AnimatedMaps: per face texture index the Creator's wrinkle maps (three animated albedo, three wrinkle normal maps)
	// ---------------------------------------------------------------------------------------------------------------

	FString AnimatedPath(int32 Index)
	{
		return FString::Printf(TEXT("/Game/MetaWebHuman/FaceAnimatedMaps/HF_%03d"), Index);
	}

	/** The animated albedo maps' low frequency (maps 1..3) of the TS model archive, per index (rows) */
	bool ReadTsAnimatedLF(const FString& File, TArray<FTsArray>& Out, FString& Error)
	{
		TUniquePtr<FArchive> Ar(IFileManager::Get().CreateFileReader(*File));
		if (!Ar)
		{
			Error = TEXT("cannot open ") + File;
			return false;
		}
		for (int32 Index = 0; Index < 6; ++Index)
		{
			int32 Type = -1;
			*Ar << Type;
			FTsArray Skip;
			if (Type != Index || !ReadTsArray(*Ar, Skip, false))
			{
				Error = FString::Printf(TEXT("model array %d unreadable (type %d)"), Index, Type);
				return false;
			}
		}
		Out.SetNum(3);
		for (int32 Map = 0; Map < 4; ++Map)
		{
			FTsArray Skip;
			if (!ReadTsArray(*Ar, Skip, false) || !ReadTsArray(*Ar, Map == 0 ? Skip : Out[Map - 1], Map > 0) || (Map < 3 && !ReadTsArray(*Ar, Skip, false)))
			{
				Error = FString::Printf(TEXT("map %d unreadable"), Map);
				return false;
			}
		}
		return true;
	}

	/** An 8-bit RGB image's channels as stored (no gamma conversion), Size^2 * 3 */
	bool LoadRgb8(const FString& File, TArray<uint8>& Out, int32& OutSize, FImage* OutImage = nullptr)
	{
		FImage Image;
		if (!FImageUtils::LoadImage(*File, Image) || Image.SizeX != Image.SizeY)
		{
			return false;
		}
		if (Image.Format != ERawImageFormat::BGRA8)
		{
			Image.ChangeFormat(ERawImageFormat::BGRA8, Image.GammaSpace);
		}
		OutSize = Image.SizeX;
		Out.SetNumUninitialized(OutSize * OutSize * 3);
		const FColor* Src = reinterpret_cast<const FColor*>(Image.RawData.GetData());
		for (int32 P = 0; P < OutSize * OutSize; ++P)
		{
			Out[P * 3 + 0] = Src[P].R;
			Out[P * 3 + 1] = Src[P].G;
			Out[P * 3 + 2] = Src[P].B;
		}
		if (OutImage)
		{
			*OutImage = MoveTemp(Image);
		}
		return true;
	}

	/**
	 * The Creator's 12 eye presets (Content/Tools/EyePresets/EyePresets, a data asset of its Eyes tool: a name, the eyes' settings and a thumbnail
	 * each) written as one JSON file the game reads on demand, Content/MwhUi/EyePresets/presets.json: each preset's settings as the game's own
	 * FMwhEyesSettings (read by property name from the Creator's struct, so the game needs none of the Creator's editor code) and the picture
	 * Tools/ui_assets.py cut out of its texture (Eye_NN). The asset's class is private to the Creator's editor module, so it is read through
	 * reflection.
	 */
	int32 RunEyePresets(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString Path = FString(CreatorMount) + TEXT("Tools/EyePresets/EyePresets.EyePresets");
		UObject* Asset = LoadObject<UObject>(nullptr, *Path);
		const FArrayProperty* List = Asset ? CastField<FArrayProperty>(Asset->GetClass()->FindPropertyByName(TEXT("Presets"))) : nullptr;
		const FStructProperty* Element = List ? CastField<FStructProperty>(List->Inner) : nullptr;
		if (!Element)
		{
			Report->SetStringField(TEXT("error"), TEXT("cannot read the Creator's eye presets asset (Presets)"));
			return 1;
		}
		const FNameProperty* NameProperty = CastField<FNameProperty>(Element->Struct->FindPropertyByName(TEXT("PresetName")));
		const FStructProperty* SettingsProperty = CastField<FStructProperty>(Element->Struct->FindPropertyByName(TEXT("EyesSettings")));
		const FSoftObjectProperty* ThumbnailProperty = CastField<FSoftObjectProperty>(Element->Struct->FindPropertyByName(TEXT("Thumbnail")));
		if (!NameProperty || !SettingsProperty || !ThumbnailProperty)
		{
			Report->SetStringField(TEXT("error"), TEXT("the eye preset struct has not the properties PresetName, EyesSettings and Thumbnail"));
			return 1;
		}
		FScriptArrayHelper Helper(List, List->ContainerPtrToValuePtr<void>(Asset));
		TArray<TSharedPtr<FJsonValue>> Presets;
		for (int32 Index = 0; Index < Helper.Num(); ++Index)
		{
			const void* Item = Helper.GetRawPtr(Index);
			FMwhEyesSettings Mine;
			TArray<FString> Missing;
			MwhEditor::CopyStructByName(SettingsProperty->Struct, SettingsProperty->ContainerPtrToValuePtr<void>(Item), FMwhEyesSettings::StaticStruct(), &Mine, Missing, TEXT("Eyes."));
			TSharedRef<FJsonObject> Settings = MakeShared<FJsonObject>();
			FJsonObjectConverter::UStructToJsonObject(FMwhEyesSettings::StaticStruct(), &Mine, Settings, 0, 0);
			const FString Picture = ThumbnailProperty->GetPropertyValue_InContainer(Item).ToSoftObjectPath().GetAssetName();
			// (T_EyePreset_007 is the picture Eye_07)
			int32 Number = 0;
			const int32 Underscore = Picture.Find(TEXT("_"), ESearchCase::IgnoreCase, ESearchDir::FromEnd);
			if (Underscore != INDEX_NONE)
			{
				Number = FCString::Atoi(*Picture.Mid(Underscore + 1));
			}
			TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
			Entry->SetStringField(TEXT("name"), NameProperty->GetPropertyValue_InContainer(Item).ToString());
			Entry->SetStringField(TEXT("picture"), FString::Printf(TEXT("EyePresets/Eye_%02d"), Number));
			Entry->SetObjectField(TEXT("settings"), Settings);
			Entry->SetNumberField(TEXT("fields_missing"), Missing.Num());
			Presets.Add(MakeShared<FJsonValueObject>(Entry));
			UE_LOGF(LogMwhCreatorData, Display, "MWH eye preset %d %ls picture=%ls missing=%d", Index, *NameProperty->GetPropertyValue_InContainer(Item).ToString(), *Picture, Missing.Num());
		}
		TSharedRef<FJsonObject> File = MakeShared<FJsonObject>();
		File->SetArrayField(TEXT("presets"), Presets);
		const FString Out = ParamOr(Params, TEXT("Out"), FPaths::ProjectContentDir() / TEXT("MwhUi/EyePresets/presets.json"));
		const bool bOk = MwhEditor::WriteJson(File, Out);
		Report->SetNumberField(TEXT("presets"), Presets.Num());
		Report->SetStringField(TEXT("out"), Out);
		return bOk && Presets.Num() > 0 ? 0 : 1;
	}

	int32 RunAnimatedMaps(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString TsDir = ParamOr(Params, TEXT("Ts"), CreatorContentDir() / TEXT("Optional/TextureSynthesis/TS-1.3-F_UE_res-1024_nchr-153"));
		const FString FacesDir = ParamOr(Params, TEXT("Faces"), FPaths::ProjectSavedDir() / TEXT("Cloud/face"));
		// the size the maps ship at: the plan's 1k (the Creator's preview binds the cloud's 2k maps; Docs/PARITY_SKIN.md, AN-12)
		const int32 MaxSize = FCString::Atoi(*ParamOr(Params, TEXT("MaxSize"), TEXT("1024")));
		const FString IndicesText = ParamOr(Params, TEXT("Indices"), TEXT("all"));
		// cases checked against the Creator's synthesizer: "<index>:<u>,..." (empty: none)
		const FString VerifyText = ParamOr(Params, TEXT("Verify"), TEXT("16:0.787081,0:0.15,0:0.85,101:0.6"));
		const UMwhSkinModel* Model = LoadObject<UMwhSkinModel>(nullptr, TEXT("/Game/MetaWebHuman/Skin/DA_MwhSkinModel.DA_MwhSkinModel"));
		const TSharedPtr<FJsonObject> TsParams = ReadJson(TsDir / TEXT("ts_params.json"));
		if (!Model || !TsParams)
		{
			Report->SetStringField(TEXT("error"), TEXT("run -Mode=SkinModel first (or ts_params.json unreadable)"));
			return 1;
		}
		const TSharedPtr<FJsonObject> Characters = TsParams->GetObjectField(TEXT("characters"));
		const int32 Res = Model->Resolution;
		const int32 Count = Res * Res * 3;
		TArray<FTsArray> LF;
		FString Error;
		const double ReadStart = FPlatformTime::Seconds();
		if (!ReadTsAnimatedLF(TsDir / TEXT("compressed.ar"), LF, Error))
		{
			Report->SetStringField(TEXT("error"), Error);
			return 1;
		}
		Report->SetNumberField(TEXT("archive_read_s"), FPlatformTime::Seconds() - ReadStart);
		for (const FTsArray& A : LF)
		{
			if (A.Rows != Model->NumTextures || A.Columns != Count || A.WordSize != 2)
			{
				Report->SetStringField(TEXT("error"), FString::Printf(TEXT("unexpected animated LF shape %dx%d w%d"), A.Rows, A.Columns, A.WordSize));
				return 1;
			}
		}
		TArray<int32> Indices;
		if (IndicesText == TEXT("all"))
		{
			for (int32 Index = 0; Index < Model->NumTextures; ++Index)
			{
				Indices.Add(Index);
			}
		}
		else
		{
			TArray<FString> Parts;
			IndicesText.ParseIntoArray(Parts, TEXT(","));
			for (const FString& Part : Parts)
			{
				FString A, B;
				if (Part.Split(TEXT("-"), &A, &B))
				{
					for (int32 Index = FCString::Atoi(*A); Index <= FCString::Atoi(*B); ++Index)
					{
						Indices.Add(Index);
					}
				}
				else
				{
					Indices.Add(FCString::Atoi(*Part));
				}
			}
		}

		// per index: the cloud's maps (the Creator's download: the animated albedo maps' high frequency, the wrinkle normal
		// deltas) and the archive's low frequency, with the ranges they decode with (the high frequency's at its own 2k)
		TArray<TSharedPtr<FJsonValue>> Sets;
		const double SetsStart = FPlatformTime::Seconds();
		int32 Written = 0;
		for (int32 Index : Indices)
		{
			const FString Dir = FacesDir / FString::Printf(TEXT("hf_%03d"), Index);
			TSharedRef<FJsonObject> S = MakeShared<FJsonObject>();
			S->SetNumberField(TEXT("index"), Index);
			const TSharedPtr<FJsonObject> C = Characters->GetObjectField(FString::Printf(TEXT("chr_%04d"), Index + 1));
			const TSharedPtr<FJsonObject> Ranges = C ? C->GetObjectField(TEXT("colour_ranges")) : nullptr;
			FImage Images[6];
			bool bFiles = Ranges.IsValid();
			for (int32 Map = 0; Map < 3 && bFiles; ++Map)
			{
				bFiles &= FImageUtils::LoadImage(*(Dir / FString::Printf(TEXT("CM%d_2k.png"), Map + 1)), Images[Map])
					&& FImageUtils::LoadImage(*(Dir / FString::Printf(TEXT("WM%d_2k.png"), Map + 1)), Images[3 + Map]);
			}
			if (!bFiles)
			{
				S->SetStringField(TEXT("error"), TEXT("missing cloud maps or ranges"));
				Sets.Add(MakeShared<FJsonValueObject>(S));
				continue;
			}
			const FString HFKey = FString::FromInt(Images[0].SizeX);
			const FString Base = AnimatedPath(Index);
			const FString Tag = FString::Printf(TEXT("HF_%03d"), Index);
			UMwhFaceAnimatedMaps* Maps = Cast<UMwhFaceAnimatedMaps>(MwhEditor::CreateAsset(UMwhFaceAnimatedMaps::StaticClass(), Base / (TEXT("DA_") + Tag + TEXT("_Animated"))));
			Maps->Index = Index;
			bool bSaved = true;
			for (int32 Map = 0; Map < 3; ++Map)
			{
				// (the Creator: albedo deltas as HDR-compressed linear, wrinkle normal deltas TC_Default linear, both not sRGB)
				UTexture2D* Color = MakeTexture(Base / FString::Printf(TEXT("T_%s_CM%d"), *Tag, Map + 1), Images[Map], false, TC_BC7, TEXTUREGROUP_Character, MaxSize);
				UTexture2D* Normal = MakeTexture(Base / FString::Printf(TEXT("T_%s_WM%d"), *Tag, Map + 1), Images[3 + Map], false, TC_Default,
					TEXTUREGROUP_CharacterNormalMap, MaxSize);
				Maps->ColorHF.Add(Color);
				Maps->NormalDelta.Add(Normal);
				bSaved &= MwhEditor::SaveAsset(Color) && MwhEditor::SaveAsset(Normal);
				FVector3f Min, Max;
				Range(Ranges->GetArrayField(TEXT("LF")), Map + 1, Min, Max);
				Maps->LFRangeMin.Add(Min);
				Maps->LFRangeMax.Add(Max);
				Range(Ranges->GetObjectField(TEXT("HF"))->GetArrayField(HFKey), Map + 1, Min, Max);
				Maps->HFRangeMin.Add(Min);
				Maps->HFRangeMax.Add(Max);
				Maps->ColorLF.Append(LF[Map].As<uint16>() + int64(Index) * Count, Count);
			}
			bSaved &= MwhEditor::SaveAsset(Maps);
			Written += bSaved ? 1 : 0;
			S->SetBoolField(TEXT("saved"), bSaved);
			S->SetStringField(TEXT("hf_range_key"), HFKey);
			Sets.Add(MakeShared<FJsonValueObject>(S));
			UE_LOGF(LogMwhCreatorData, Display, "MWH animated maps %d saved=%d (%.0f s)", Index, bSaved ? 1 : 0, FPlatformTime::Seconds() - SetsStart);
			if (Sets.Num() % 8 == 0)
			{
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			}
		}
		Report->SetArrayField(TEXT("sets"), Sets);
		Report->SetNumberField(TEXT("sets_written"), Written);

		// the runtime formula (MwhSkinSynthesis::ComputeAnimated, the material's synthesis) against the Creator's own synthesizer
		// on the same cloud maps at their full size, map by map
		if (!VerifyText.IsEmpty())
		{
			FMetaHumanFaceTextureSynthesizer Synthesizer;
			if (!Synthesizer.Init(TsDir, 8))
			{
				Report->SetStringField(TEXT("verify_error"), TEXT("the Creator's synthesizer did not initialise"));
				return 1;
			}
			const FString OutDir = FPaths::ProjectSavedDir() / TEXT("Look/animated_verify");
			IFileManager::Get().MakeDirectory(*OutDir, true);
			TArray<TSharedPtr<FJsonValue>> Results;
			int32 Worst = 0;
			TArray<FString> Cases;
			VerifyText.ParseIntoArray(Cases, TEXT(","));
			for (const FString& Case : Cases)
			{
				FString IndexText, UText;
				Case.Split(TEXT(":"), &IndexText, &UText);
				const int32 Index = FCString::Atoi(*IndexText);
				const float U = FCString::Atof(*UText);
				const UMwhFaceAnimatedMaps* Maps = LoadObject<UMwhFaceAnimatedMaps>(nullptr,
					*FString::Printf(TEXT("%s/DA_HF_%03d_Animated.DA_HF_%03d_Animated"), *AnimatedPath(Index), Index, Index));
				const FString Dir = FacesDir / FString::Printf(TEXT("hf_%03d"), Index);
				TStaticArray<TArray<uint8>, 4> HFMaps;
				int32 Size = 0;
				bool bOk = Maps && LoadRgb8(Dir / TEXT("Basecolor_2k.png"), HFMaps[0], Size);
				for (int32 Map = 1; Map <= 3 && bOk; ++Map)
				{
					int32 MapSize = 0;
					bOk &= LoadRgb8(Dir / FString::Printf(TEXT("CM%d_2k.png"), Map), HFMaps[Map], MapSize) && MapSize == Size;
				}
				for (int32 Map = 0; Map < 3 && bOk; ++Map)
				{
					TSharedRef<FJsonObject> R = MakeShared<FJsonObject>();
					R->SetStringField(TEXT("case"), FString::Printf(TEXT("index=%d u=%.4f map=cm%d"), Index, U, Map + 1));
					FImage Theirs(Size, Size, ERawImageFormat::BGRA8, EGammaSpace::Linear);
					FMetaHumanFaceTextureSynthesizer::FTextureSynthesisParams SynthParams;
					SynthParams.SkinUVFromUI = FVector2f(U, 0.5f);
					SynthParams.HighFrequencyIndex = Index;
					SynthParams.MapType = static_cast<FMetaHumanFaceTextureSynthesizer::EMapType>(Map + 1);
					FMwhAnimatedTone Tone;
					TArray<FColor> Ours;
					const bool bTheirs = Synthesizer.SynthesizeAlbedoWithHF(SynthParams, HFMaps, Theirs);
					const bool bOurs = MwhSkinSynthesis::ComputeAnimated(*Model, *Maps, Map, U, Tone);
					if (!bTheirs || !bOurs)
					{
						R->SetStringField(TEXT("error"), FString::Printf(TEXT("synthesis failed creator=%d ours=%d"), bTheirs ? 1 : 0, bOurs ? 1 : 0));
						Results.Add(MakeShared<FJsonValueObject>(R));
						Worst = 255;
						continue;
					}
					MwhSkinSynthesis::EvaluateAnimatedFull(Tone, HFMaps[Map + 1], Size, Ours);
					const FColor* T = reinterpret_cast<const FColor*>(Theirs.RawData.GetData());
					int32 MaxDiff = 0;
					int64 Off1 = 0, OffMore = 0;
					double Sum = 0.0, Spread = 0.0;
					for (int32 P = 0; P < Size * Size; ++P)
					{
						const int32 D = FMath::Max3(FMath::Abs(int32(T[P].R) - Ours[P].R), FMath::Abs(int32(T[P].G) - Ours[P].G), FMath::Abs(int32(T[P].B) - Ours[P].B));
						MaxDiff = FMath::Max(MaxDiff, D);
						Off1 += D == 1 ? 1 : 0;
						OffMore += D > 1 ? 1 : 0;
						Sum += D;
						Spread += FMath::Abs(int32(T[P].G) - 128);
					}
					Worst = FMath::Max(Worst, MaxDiff);
					R->SetNumberField(TEXT("max_diff"), MaxDiff);
					R->SetNumberField(TEXT("pixels_off_by_1"), double(Off1));
					R->SetNumberField(TEXT("pixels_off_by_more"), double(OffMore));
					R->SetNumberField(TEXT("mean_diff"), Sum / double(Size * Size));
					// (how far the Creator's map is from a flat delta at all: a check that compares two flat images proves nothing)
					R->SetNumberField(TEXT("creator_mean_abs_green_minus_128"), Spread / double(Size * Size));
					const FString Stem = OutDir / FString::Printf(TEXT("cm%d_i%03d_u%03d"), Map + 1, Index, FMath::RoundToInt32(U * 100));
					FImageUtils::SaveImageByExtension(*(Stem + TEXT("_creator.png")), Theirs);
					FImageUtils::SaveImageByExtension(*(Stem + TEXT("_ours.png")), FImageView(Ours.GetData(), Size, Size, EGammaSpace::Linear));
					Results.Add(MakeShared<FJsonValueObject>(R));
					UE_LOGF(LogMwhCreatorData, Display, "MWH animated verify %ls max=%d off1=%lld more=%lld", *R->GetStringField(TEXT("case")), MaxDiff, Off1, OffMore);
				}
				if (!bOk)
				{
					Worst = 255;
				}
			}
			Report->SetArrayField(TEXT("verify"), Results);
			Report->SetNumberField(TEXT("verify_max_diff"), Worst);
		}
		return Written == Indices.Num() ? 0 : 1;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Chunks: on-demand categories as cook chunks (one container each, Web/DELIVERY.md chapter 2)
	// ---------------------------------------------------------------------------------------------------------------

	int32 RunChunks(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const int32 SetsPerChunk = FCString::Atoi(*ParamOr(Params, TEXT("SetsPerChunk"), TEXT("20")));
		// (a label's asset name is its primary asset ID: unique across the project, or the asset manager keeps one of two and
		// drops the other's chunk rule; Suffix tells apart folders of the same name)
		struct FLabel { FString Folder; int32 Chunk; FString Suffix; };
		TArray<FLabel> Labels = {
			{ TEXT("/Game/MetaWebHuman/Presets"), 1 },
			// what the appliers pick by name: makeup, freckles and eyelash masks, iris patterns, the chest's body textures
			{ FString(CopyRoot) + TEXT("Textures"), 2 },
			{ FString(CopyRoot) + TEXT("Lookdev_UHM/Eye/Textures/Iris"), 2 },
			// (only the chest's folder of the Creator's Optional content: a directory label covers its subfolders, and the
			// grooms and clothing under Optional have their own containers, MwhWardrobeData -Mode=Chunks; two labels on one
			// package put it in both containers)
			{ FString(CopyRoot) + TEXT("Optional/BodyTextures"), 2 },
		};
		// face texture sets: a few containers of consecutive indices (each set stays contiguous inside its container)
		for (int32 Index = 0; Index < 153; ++Index)
		{
			if (UEditorAssetLibrary::DoesDirectoryExist(SetPath(Index)))
			{
				Labels.Add({ SetPath(Index), 10 + Index / FMath::Max(1, SetsPerChunk) });
			}
		}
		// the 4k sets (fetched after the first view and swapped in for the 2k set): a few big containers of consecutive indices, chunks
		// 40 up (not many: each container costs a directory read and a size probe at boot)
		const int32 SetsPerChunk4k = FCString::Atoi(*ParamOr(Params, TEXT("SetsPerChunk4k"), TEXT("40")));
		for (int32 Index = 0; Index < 153; ++Index)
		{
			if (UEditorAssetLibrary::DoesDirectoryExist(SetPath4k(Index)))
			{
				Labels.Add({ SetPath4k(Index), 40 + Index / FMath::Max(1, SetsPerChunk4k), TEXT("_4k") });
			}
		}
		// the Legacy presets' data and their tiles: containers of their own (the tiles are read when the group is opened, a preset
		// when it is picked; neither is in the start-up read)
		if (UEditorAssetLibrary::DoesDirectoryExist(TEXT("/Game/MetaWebHuman/PresetsLegacy/Items")))
		{
			Labels.Add({ TEXT("/Game/MetaWebHuman/PresetsLegacy/Items"), 50, TEXT("_Legacy") });
		}
		if (UEditorAssetLibrary::DoesDirectoryExist(TEXT("/Game/MetaWebHuman/PresetsLegacy/Thumbnails")))
		{
			Labels.Add({ TEXT("/Game/MetaWebHuman/PresetsLegacy/Thumbnails"), 51, TEXT("_Legacy") });
		}
		// their animated maps (the wrinkle maps, fetched with the animation preview, not with the set): containers of their own
		const int32 AnimatedPerChunk = FCString::Atoi(*ParamOr(Params, TEXT("AnimatedPerChunk"), TEXT("40")));
		for (int32 Index = 0; Index < 153; ++Index)
		{
			if (UEditorAssetLibrary::DoesDirectoryExist(AnimatedPath(Index)))
			{
				Labels.Add({ AnimatedPath(Index), 30 + Index / FMath::Max(1, AnimatedPerChunk), TEXT("_Animated") });
			}
		}
		TArray<TSharedPtr<FJsonValue>> Out;
		bool bSaved = true;
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		int32 Removed = 0;
		for (const FLabel& L : Labels)
		{
			// one label per folder: any other label left in it (an older name) goes
			const FString Name = TEXT("PAL_") + FPaths::GetCleanFilename(L.Folder) + L.Suffix;
			Registry.ScanPathsSynchronous({ L.Folder }, false);
			TArray<FAssetData> InFolder;
			Registry.GetAssetsByPath(FName(*L.Folder), InFolder, /*bRecursive*/ false);
			for (const FAssetData& Asset : InFolder)
			{
				if (Asset.IsInstanceOf<UPrimaryAssetLabel>() && Asset.AssetName.ToString() != Name)
				{
					Removed += UEditorAssetLibrary::DeleteAsset(Asset.GetObjectPathString()) ? 1 : 0;
				}
			}
			bSaved &= MwhEditor::SaveChunkLabel(L.Folder, L.Chunk, /*Priority*/ 10, /*bApplyRecursively*/ false, L.Suffix);
			Out.Add(Str(FString::Printf(TEXT("%s chunk %d"), *L.Folder, L.Chunk)));
		}
		Report->SetArrayField(TEXT("labels"), Out);
		Report->SetNumberField(TEXT("old_labels_removed"), Removed);

		// the textures the appliers pick by name arrive whole when they are picked (no mip streaming: on the web the small
		// mips would show first, a makeup liner or a freckle mask as a blur)
		int32 Whole = 0;
		for (const FLabel& L : Labels)
		{
			if (L.Chunk != 2)
			{
				continue;
			}
			Registry.ScanPathsSynchronous({ L.Folder }, true);
			TArray<FAssetData> Assets;
			Registry.GetAssetsByPath(FName(*L.Folder), Assets, /*bRecursive*/ true);
			for (const FAssetData& Asset : Assets)
			{
				UTexture2D* Texture = Asset.IsInstanceOf<UTexture2D>() ? Cast<UTexture2D>(Asset.GetAsset()) : nullptr;
				if (Texture && !Texture->NeverStream)
				{
					Texture->Modify();
					Texture->NeverStream = true;
					Texture->PostEditChange();
					bSaved &= MwhEditor::SaveAsset(Texture);
					++Whole;
				}
			}
		}
		Report->SetNumberField(TEXT("textures_set_never_stream"), Whole);
		return bSaved ? 0 : 1;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// SkinMaterial: the albedo synthesis inside the (copied) Creator skin material
	// ---------------------------------------------------------------------------------------------------------------

	/** The synthesis nodes' common HLSL: Sum, the cubic convolution (a = -0.75, clamped edges) of a low-frequency image (LFSize^2
	 *  texels, point-read) at UV, as the Creator's synthesizer resizes its low frequency. The images share one texture, LF, side
	 *  by side (LFTiles, MwhFaceAppearance): tile LFTile is this node's (0 the skin albedo's, 1-3 the animated albedo maps').
	 *  One texture, not four: WebGPU allows 48 sampled textures per shader stage, and the Creator's skin pixel shader with the
	 *  synthesis uses 48 so (51 with a texture per image: its pipeline failed and the browser drew nothing) */
	const TCHAR* CubicLFCode = TEXT(R"HLSL(const float A = -0.75;
float2 F = UV * LFSize - 0.5;
float2 I = floor(F);
float2 T = F - I;
float4 WX, WY;
{
	float t = T.x; float u = t + 1.0; float s = 1.0 - t;
	WX.x = ((A * u - 5.0 * A) * u + 8.0 * A) * u - 4.0 * A;
	WX.y = ((A + 2.0) * t - (A + 3.0)) * t * t + 1.0;
	WX.z = ((A + 2.0) * s - (A + 3.0)) * s * s + 1.0;
	WX.w = 1.0 - WX.x - WX.y - WX.z;
}
{
	float t = T.y; float u = t + 1.0; float s = 1.0 - t;
	WY.x = ((A * u - 5.0 * A) * u + 8.0 * A) * u - 4.0 * A;
	WY.y = ((A + 2.0) * t - (A + 3.0)) * t * t + 1.0;
	WY.z = ((A + 2.0) * s - (A + 3.0)) * s * s + 1.0;
	WY.w = 1.0 - WY.x - WY.y - WY.z;
}
int Last = int(LFSize) - 1;
float3 Sum = 0;
[unroll] for (int j = 0; j < 4; ++j)
{
	int y = clamp(int(I.y) - 1 + j, 0, Last);
	float3 Row = 0;
	[unroll] for (int i = 0; i < 4; ++i)
	{
		int x = clamp(int(I.x) - 1 + i, 0, Last);
		Row += LF.Load(int3(x + int(LFTile) * (Last + 1), y, 0)).rgb * WX[i];
	}
	Sum += Row * WY[j];
}
)HLSL");

	/** The skin albedo: Sum plus the graded high frequency (HF times the rows), saturated, then sRGB-decoded (the Creator's
	 *  albedo is an sRGB texture) */
	const FString SynthesisCode = FString(CubicLFCode) + TEXT(R"HLSL(float3 Srgb = saturate(Sum + float3(dot(RowR, HF), dot(RowG, HF), dot(RowB, HF)));
float3 Lo = Srgb / 12.92;
float3 Hi = pow((Srgb + 0.055) / 1.055, 2.4);
return lerp(Hi, Lo, step(Srgb, 0.04045));)HLSL");

	/** An animated albedo map (the Creator's SynthesizeAlbedoAnimatedDelta): delta = Sum (gain_LF times the decoded low
	 *  frequency) + Offset + Scale * HF, stored as the Creator binds it, saturate(2 * delta + 0.5); Enabled 0: the Creator's flat
	 *  placeholder (0.5, no delta) */
	const FString AnimatedSynthesisCode = FString(CubicLFCode)
		+ TEXT(R"HLSL(return lerp(float3(0.5, 0.5, 0.5), saturate(2.0 * (Sum + Offset + Scale * HF) + 0.5), Enabled);)HLSL");

	template<typename T>
	T* NewExpression(UObject* Owner, int32 X, int32 Y)
	{
		if (UMaterial* Material = Cast<UMaterial>(Owner))
		{
			return Cast<T>(UMaterialEditingLibrary::CreateMaterialExpression(Material, T::StaticClass(), X, Y));
		}
		return Cast<T>(UMaterialEditingLibrary::CreateMaterialExpressionInFunction(CastChecked<UMaterialFunction>(Owner), T::StaticClass(), X, Y));
	}

	TConstArrayView<TObjectPtr<UMaterialExpression>> ExpressionsOf(UObject* Owner)
	{
		if (UMaterial* Material = Cast<UMaterial>(Owner))
		{
			return Material->GetExpressions();
		}
		return CastChecked<UMaterialFunction>(Owner)->GetExpressions();
	}

	/** Whether a texture input leads (through reroutes and static switches) to the texture parameter Name */
	bool TracesToParameter(const FExpressionInput& Input, FName Name, int32 Depth = 0)
	{
		const UMaterialExpression* E = Input.Expression;
		if (!E || Depth > 32)
		{
			return false;
		}
		if (E->GetParameterName() == Name && Cast<UMaterialExpressionTextureBase>(E))
		{
			return true;
		}
		if (const UMaterialExpressionReroute* R = Cast<UMaterialExpressionReroute>(E))
		{
			return TracesToParameter(R->Input, Name, Depth + 1);
		}
		if (const UMaterialExpressionNamedRerouteUsage* U = Cast<UMaterialExpressionNamedRerouteUsage>(E))
		{
			return U->Declaration && TracesToParameter(U->Declaration->Input, Name, Depth + 1);
		}
		if (const UMaterialExpressionStaticSwitch* S = Cast<UMaterialExpressionStaticSwitch>(E))
		{
			return TracesToParameter(S->A, Name, Depth + 1) || TracesToParameter(S->B, Name, Depth + 1);
		}
		return false;
	}

	/** Inserts the synthesis behind a sample of the Creator's albedo in Owner (a material or a function) */
	bool AddSynthesis(UObject* Owner, UMaterialExpressionTextureSample* Basecolor, UTexture* LinearDefault, TSharedRef<FJsonObject>& Out)
	{
		const int32 X = Basecolor->MaterialExpressionEditorX;
		const int32 Y = Basecolor->MaterialExpressionEditorY;

		// the high-frequency albedo: sampled like the Creator's albedo (same coordinates and sampler), as linear values
		UMaterialExpressionTextureSampleParameter2D* HF = NewExpression<UMaterialExpressionTextureSampleParameter2D>(Owner, X, Y + 260);
		HF->ParameterName = TEXT("MWH HF Albedo");
		HF->Group = TEXT("MWH Skin Synthesis");
		HF->Texture = LinearDefault;
		HF->SamplerType = SAMPLERTYPE_LinearColor;
		HF->SamplerSource = Basecolor->SamplerSource;
		HF->MipValueMode = Basecolor->MipValueMode;
		HF->Coordinates = Basecolor->Coordinates;
		HF->MipValue = Basecolor->MipValue;
		HF->AutomaticViewMipBias = Basecolor->AutomaticViewMipBias;
		HF->AutomaticViewMipBiasValue = Basecolor->AutomaticViewMipBiasValue;

		UMaterialExpressionTextureObjectParameter* LF = NewExpression<UMaterialExpressionTextureObjectParameter>(Owner, X, Y + 520);
		LF->ParameterName = TEXT("MWH LF Albedo");
		LF->Group = TEXT("MWH Skin Synthesis");
		LF->Texture = LinearDefault;
		LF->SamplerType = SAMPLERTYPE_LinearColor;

		UMaterialExpressionScalarParameter* Size = NewExpression<UMaterialExpressionScalarParameter>(Owner, X, Y + 640);
		Size->ParameterName = TEXT("MWH LF Size");
		Size->Group = TEXT("MWH Skin Synthesis");
		Size->DefaultValue = 128.f;

		UMaterialExpressionVectorParameter* Rows[3];
		const TCHAR* RowNames[3] = { TEXT("MWH HF Row R"), TEXT("MWH HF Row G"), TEXT("MWH HF Row B") };
		for (int32 Row = 0; Row < 3; ++Row)
		{
			Rows[Row] = NewExpression<UMaterialExpressionVectorParameter>(Owner, X, Y + 720 + Row * 120);
			Rows[Row]->ParameterName = RowNames[Row];
			Rows[Row]->Group = TEXT("MWH Skin Synthesis");
			Rows[Row]->DefaultValue = FLinearColor(Row == 0 ? 1.f : 0.f, Row == 1 ? 1.f : 0.f, Row == 2 ? 1.f : 0.f, 0.f);
		}

		UMaterialExpression* UV = Basecolor->Coordinates.Expression;
		int32 UVOutput = Basecolor->Coordinates.OutputIndex;
		if (!UV)
		{
			UV = NewExpression<UMaterialExpressionTextureCoordinate>(Owner, X - 200, Y + 400);
			UVOutput = 0;
		}

		UMaterialExpressionCustom* Synth = NewExpression<UMaterialExpressionCustom>(Owner, X + 350, Y + 400);
		Synth->Description = TEXT("MWH synthesized skin albedo");
		Synth->Code = SynthesisCode;
		Synth->OutputType = CMOT_Float3;
		Synth->Inputs.Reset();
		auto AddInput = [Synth](const TCHAR* Name, UMaterialExpression* From, int32 OutputIndex)
		{
			FCustomInput& Input = Synth->Inputs.AddDefaulted_GetRef();
			Input.InputName = Name;
			Input.Input.Expression = From;
			Input.Input.OutputIndex = OutputIndex;
		};
		UMaterialExpressionConstant* Tile = NewExpression<UMaterialExpressionConstant>(Owner, X, Y + 1080);
		Tile->R = 0.f;
		AddInput(TEXT("HF"), HF, 0);
		AddInput(TEXT("UV"), UV, UVOutput);
		AddInput(TEXT("LF"), LF, 0);
		AddInput(TEXT("LFSize"), Size, 0);
		AddInput(TEXT("LFTile"), Tile, 0);
		AddInput(TEXT("RowR"), Rows[0], 0);
		AddInput(TEXT("RowG"), Rows[1], 0);
		AddInput(TEXT("RowB"), Rows[2], 0);

		// a static switch keeps the Creator's own albedo path (true: synthesis)
		UMaterialExpressionStaticSwitchParameter* Switch = NewExpression<UMaterialExpressionStaticSwitchParameter>(Owner, X + 650, Y + 100);
		Switch->ParameterName = TEXT("MWH Synthesized Albedo");
		Switch->Group = TEXT("MWH Skin Synthesis");
		Switch->DefaultValue = true;

		// every consumer of the albedo's colour now reads the switch
		int32 Rewired = 0, Components = 0, KeptAlpha = 0;
		// a copy: masks are added to the graph while it is walked
		TArray<UMaterialExpression*> All;
		for (UMaterialExpression* E : ExpressionsOf(Owner))
		{
			All.Add(E);
		}
		for (UMaterialExpression* E : All)
		{
			if (!E || E == Switch)
			{
				continue;
			}
			for (FExpressionInputIterator It{ E }; It; ++It)
			{
				FExpressionInput* Input = It.Input;
				if (Input->Expression != Basecolor)
				{
					continue;
				}
				if (Input->OutputIndex == 0 || Input->OutputIndex == 5)
				{
					Input->Expression = Switch;
					Input->OutputIndex = 0;
					++Rewired;
				}
				else if (Input->OutputIndex >= 1 && Input->OutputIndex <= 3)
				{
					UMaterialExpressionComponentMask* Mask = NewExpression<UMaterialExpressionComponentMask>(Owner, X + 850, Y + 100 + Components * 80);
					Mask->R = Input->OutputIndex == 1;
					Mask->G = Input->OutputIndex == 2;
					Mask->B = Input->OutputIndex == 3;
					Mask->Input.Expression = Switch;
					Input->Expression = Mask;
					Input->OutputIndex = 0;
					++Components;
				}
				else
				{
					++KeptAlpha;
				}
			}
		}
		Switch->A.Expression = Synth;
		Switch->A.OutputIndex = 0;
		Switch->B.Expression = Basecolor;
		Switch->B.OutputIndex = 0;
		Out->SetNumberField(TEXT("rewired"), Rewired);
		Out->SetNumberField(TEXT("component_masks"), Components);
		Out->SetNumberField(TEXT("alpha_kept"), KeptAlpha);
		Out->SetBoolField(TEXT("uv_from_sampler"), Basecolor->Coordinates.Expression != nullptr);
		return Rewired + Components > 0;
	}

	int32 RunSkinMaterial(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString MaterialPath = ParamOr(Params, TEXT("Material"),
			FString(CopyRoot) + TEXT("Lookdev_UHM/Skin/Materials/M_skin_unified_UI.M_skin_unified_UI"));
		UMaterial* Material = LoadObject<UMaterial>(nullptr, *MaterialPath);
		UTexture* LinearDefault = LoadObject<UTexture>(nullptr, *(FString(CopyRoot) + TEXT("Lookdev_UHM/Common/Textures/Placeholders/T_Flat_Grey_linear.T_Flat_Grey_linear")));
		if (!Material || !LinearDefault)
		{
			Report->SetStringField(TEXT("error"), TEXT("run -Mode=CopyCreator first (material or linear placeholder missing)"));
			return 1;
		}
		// the albedo sampler, in the material or in a (copied) function it calls
		TArray<UObject*> Owners = { Material };
		TSet<UObject*> Seen;
		TArray<TPair<UObject*, UMaterialExpressionTextureSample*>> Found;
		bool bAlreadyDone = false;
		while (!Owners.IsEmpty())
		{
			UObject* Owner = Owners.Pop();
			if (Seen.Contains(Owner))
			{
				continue;
			}
			Seen.Add(Owner);
			for (UMaterialExpression* E : ExpressionsOf(Owner))
			{
				// a sample of the Creator's albedo: the parameter itself, or a sample of the texture object it feeds
				UMaterialExpressionTextureSample* S = Cast<UMaterialExpressionTextureSample>(E);
				if (S && !S->IsA<UMaterialExpressionTextureObjectParameter>())   // (a texture object is not a sample)
				{
					bAlreadyDone |= S->GetParameterName() == TEXT("MWH HF Albedo");
					if (S->GetParameterName() == TEXT("Basecolor") || TracesToParameter(S->TextureObject, TEXT("Basecolor")))
					{
						Found.Add({ Owner, S });
					}
				}
				if (UMaterialExpressionMaterialFunctionCall* Call = Cast<UMaterialExpressionMaterialFunctionCall>(E))
				{
					UMaterialFunction* Function = Cast<UMaterialFunction>(Call->MaterialFunction);
					if (Function && Function->GetPathName().StartsWith(CopyRoot))
					{
						Owners.Add(Function);
					}
				}
			}
		}
		Report->SetNumberField(TEXT("basecolor_samplers"), Found.Num());
		if (bAlreadyDone)
		{
			Report->SetStringField(TEXT("error"), TEXT("the material already has the synthesis (rerun CopyCreator for a fresh copy)"));
			return 1;
		}
		TArray<TSharedPtr<FJsonValue>> Edits;
		TSet<UMaterialFunction*> EditedFunctions;
		for (const TPair<UObject*, UMaterialExpressionTextureSample*>& Pair : Found)
		{
			TSharedRef<FJsonObject> E = MakeShared<FJsonObject>();
			E->SetStringField(TEXT("owner"), Pair.Key->GetPathName());
			E->SetStringField(TEXT("sample"), Pair.Value->GetName());
			E->SetBoolField(TEXT("ok"), AddSynthesis(Pair.Key, Pair.Value, LinearDefault, E));
			Edits.Add(MakeShared<FJsonValueObject>(E));
			if (UMaterialFunction* Function = Cast<UMaterialFunction>(Pair.Key))
			{
				EditedFunctions.Add(Function);
			}
		}
		Report->SetArrayField(TEXT("edits"), Edits);
		if (Found.IsEmpty())
		{
			Report->SetStringField(TEXT("error"), TEXT("no Basecolor sampler found"));
			return 1;
		}
		bool bSaved = true;
		for (UMaterialFunction* Function : EditedFunctions)
		{
			UMaterialEditingLibrary::UpdateMaterialFunction(Function, nullptr);
			bSaved &= MwhEditor::SaveAsset(Function);
		}
		UMaterialEditingLibrary::RecompileMaterial(Material);
		bSaved &= MwhEditor::SaveAsset(Material);
		Report->SetBoolField(TEXT("saved"), bSaved);
		return bSaved ? 0 : 1;
	}

	/** The low-frequency atlas's texture parameter in Owner (the skin albedo's own name: one texture binding for every synthesis
	 *  node, the compiler merging texture parameters of one name and default) */
	UMaterialExpressionTextureObjectParameter* SharedLFParameter(UObject* Owner, UTexture* LinearDefault)
	{
		for (UMaterialExpression* E : ExpressionsOf(Owner))
		{
			UMaterialExpressionTextureObjectParameter* P = Cast<UMaterialExpressionTextureObjectParameter>(E);
			if (P && P->ParameterName == TEXT("MWH LF Albedo"))
			{
				return P;
			}
		}
		UMaterialExpressionTextureObjectParameter* LF = NewExpression<UMaterialExpressionTextureObjectParameter>(Owner, -2400, 240);
		LF->ParameterName = TEXT("MWH LF Albedo");
		LF->Group = TEXT("MWH Skin Synthesis");
		LF->Texture = LinearDefault;
		LF->SamplerType = SAMPLERTYPE_LinearColor;
		return LF;
	}

	/**
	 * Brings synthesis nodes made before the low-frequency atlas up to date: each node's code (the tile offset), an LFTile input
	 * (0 the skin albedo, N the animated map cmN), the animated nodes reading the shared "MWH LF Albedo", and the per-map
	 * "MWH Animated LF cmN" parameters removed.
	 */
	int32 UpdateSynthesisNodes(UMaterial* Material, UMaterialFunction* Function, UTexture* LinearDefault, TSharedRef<FJsonObject>& Report)
	{
		TArray<UObject*> Owners = { Material };
		TArray<UMaterialFunctionInterface*> Dependent;
		Material->GetDependentFunctions(Dependent);
		for (UMaterialFunctionInterface* F : Dependent)
		{
			if (UMaterialFunction* MF = Cast<UMaterialFunction>(F))
			{
				Owners.AddUnique(MF);
			}
		}
		Owners.AddUnique(Function);
		TArray<TSharedPtr<FJsonValue>> Nodes;
		TSet<UMaterialFunction*> Changed;
		int32 Updated = 0, Animated = 0;
		for (UObject* Owner : Owners)
		{
			TArray<UMaterialExpressionCustom*> Customs;
			for (UMaterialExpression* E : ExpressionsOf(Owner))
			{
				UMaterialExpressionCustom* C = Cast<UMaterialExpressionCustom>(E);
				if (C && C->Description.StartsWith(TEXT("MWH synthesized")))
				{
					Customs.Add(C);
				}
			}
			for (UMaterialExpressionCustom* C : Customs)
			{
				const FString AnimatedPrefix(TEXT("MWH synthesized animated albedo cm"));
				const bool bAnimated = C->Description.StartsWith(AnimatedPrefix);
				const int32 Tile = bAnimated ? FCString::Atoi(*C->Description.RightChop(AnimatedPrefix.Len())) : 0;
				C->Code = bAnimated ? AnimatedSynthesisCode : SynthesisCode;
				FCustomInput* TileInput = C->Inputs.FindByPredicate([](const FCustomInput& I) { return I.InputName == TEXT("LFTile"); });
				if (!TileInput)
				{
					TileInput = &C->Inputs.AddDefaulted_GetRef();
					TileInput->InputName = TEXT("LFTile");
				}
				UMaterialExpressionConstant* Constant = NewExpression<UMaterialExpressionConstant>(Owner, C->MaterialExpressionEditorX - 250,
					C->MaterialExpressionEditorY + 300);
				Constant->R = float(Tile);
				TileInput->Input.Expression = Constant;
				TileInput->Input.OutputIndex = 0;
				if (bAnimated)
				{
					FCustomInput* LFInput = C->Inputs.FindByPredicate([](const FCustomInput& I) { return I.InputName == TEXT("LF"); });
					if (LFInput)
					{
						LFInput->Input.Expression = SharedLFParameter(Owner, LinearDefault);
						LFInput->Input.OutputIndex = 0;
					}
				}
				Nodes.Add(Str(FString::Printf(TEXT("%s: %s tile %d"), *Owner->GetName(), *C->Description, Tile)));
				++Updated;
				Animated += bAnimated ? 1 : 0;
				if (UMaterialFunction* MF = Cast<UMaterialFunction>(Owner))
				{
					Changed.Add(MF);
				}
			}
		}
		// the per-map textures go
		TArray<UMaterialExpression*> Old;
		for (UMaterialExpression* E : ExpressionsOf(Function))
		{
			if (E && E->GetParameterName().ToString().StartsWith(TEXT("MWH Animated LF cm")))
			{
				Old.Add(E);
			}
		}
		for (UMaterialExpression* E : Old)
		{
			UMaterialEditingLibrary::DeleteMaterialExpressionInFunction(Function, E);
		}
		Report->SetArrayField(TEXT("updated_nodes"), Nodes);
		Report->SetNumberField(TEXT("per_map_lf_removed"), Old.Num());
		// (the skin albedo's synthesis sits behind every sample of the Creator's albedo: several nodes; one per animated map)
		if (Animated != 3 || Updated - Animated < 1)
		{
			Report->SetStringField(TEXT("error"), FString::Printf(TEXT("%d animated and %d skin albedo synthesis nodes found (3 and at least 1 expected): "
				"nothing saved"), Animated, Updated - Animated));
			return 1;
		}
		bool bSaved = true;
		for (UMaterialFunction* MF : Changed)
		{
			UMaterialEditingLibrary::UpdateMaterialFunction(MF, nullptr);
			bSaved &= MwhEditor::SaveAsset(MF);
		}
		UMaterialEditingLibrary::RecompileMaterial(Material);
		bSaved &= MwhEditor::SaveAsset(Material);
		Report->SetBoolField(TEXT("saved"), bSaved);
		return bSaved ? 0 : 1;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// AnimatedMaterial: the animated albedo maps' synthesis inside the (copied) Creator skin material
	// ---------------------------------------------------------------------------------------------------------------

	/**
	 * In the Creator's animated-maps function (MF_skin_animated), each "Basecolor Animated Delta cmN" sample is replaced by the
	 * synthesis of that map for the tone (AnimatedSynthesisCode): its high frequency sampled as the delta was (same coordinates
	 * and sampler), its low frequency computed on the CPU (MwhSkinSynthesis::ComputeAnimated) and read from tile N of the skin
	 * albedo's low-frequency texture ("MWH LF Albedo", CubicLFCode). "MWH Animated Maps" (0 until the maps are bound) keeps the
	 * delta at the Creator's flat placeholder, 0.5, so a face whose maps have not arrived is the neutral skin. The wrinkle normal
	 * maps need no change: the Creator binds the stored deltas as they are. Run again on an edited copy, it updates the
	 * synthesis nodes in place (UpdateSynthesisNodes).
	 */
	int32 RunAnimatedMaterial(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString FunctionPath = ParamOr(Params, TEXT("Function"),
			FString(CopyRoot) + TEXT("Lookdev_UHM/Skin/Material_Functions/MF_skin_animated.MF_skin_animated"));
		const FString MaterialPath = ParamOr(Params, TEXT("Material"),
			FString(CopyRoot) + TEXT("Lookdev_UHM/Skin/Materials/M_skin_unified_UI.M_skin_unified_UI"));
		UMaterialFunction* Function = LoadObject<UMaterialFunction>(nullptr, *FunctionPath);
		UMaterial* Material = LoadObject<UMaterial>(nullptr, *MaterialPath);
		UTexture* LinearDefault = LoadObject<UTexture>(nullptr, *(FString(CopyRoot) + TEXT("Lookdev_UHM/Common/Textures/Placeholders/T_Flat_Grey_linear.T_Flat_Grey_linear")));
		if (!Function || !Material || !LinearDefault)
		{
			Report->SetStringField(TEXT("error"), TEXT("run -Mode=CopyCreator first (function, material or linear placeholder missing)"));
			return 1;
		}
		TArray<UMaterialExpression*> All;
		for (UMaterialExpression* E : ExpressionsOf(Function))
		{
			All.Add(E);
			if (E && E->GetParameterName() == TEXT("MWH Animated Maps"))
			{
				// (a copy edited before the low-frequency images shared one texture)
				return UpdateSynthesisNodes(Material, Function, LinearDefault, Report);
			}
		}
		UMaterialExpressionScalarParameter* Enabled = NewExpression<UMaterialExpressionScalarParameter>(Function, -2400, 0);
		Enabled->ParameterName = TEXT("MWH Animated Maps");
		Enabled->Group = TEXT("MWH Skin Synthesis");
		Enabled->DefaultValue = 0.f;
		UMaterialExpressionScalarParameter* Size = NewExpression<UMaterialExpressionScalarParameter>(Function, -2400, 120);
		Size->ParameterName = TEXT("MWH LF Size");
		Size->Group = TEXT("MWH Skin Synthesis");
		Size->DefaultValue = 128.f;
		UMaterialExpressionTextureObjectParameter* SharedLF = SharedLFParameter(Function, LinearDefault);
		TArray<TSharedPtr<FJsonValue>> Edits;
		int32 Done = 0;
		for (int32 Map = 1; Map <= 3; ++Map)
		{
			const FName DeltaName(*FString::Printf(TEXT("Basecolor Animated Delta cm%d"), Map));
			UMaterialExpressionTextureSample* Delta = nullptr;
			for (UMaterialExpression* E : All)
			{
				UMaterialExpressionTextureSample* S = Cast<UMaterialExpressionTextureSample>(E);
				if (S && !S->IsA<UMaterialExpressionTextureObjectParameter>() && S->GetParameterName() == DeltaName)
				{
					Delta = S;
				}
			}
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("map"), DeltaName.ToString());
			if (!Delta)
			{
				J->SetStringField(TEXT("error"), TEXT("no sample of the parameter"));
				Edits.Add(MakeShared<FJsonValueObject>(J));
				continue;
			}
			const int32 X = Delta->MaterialExpressionEditorX;
			const int32 Y = Delta->MaterialExpressionEditorY;
			auto Name = [Map](const TCHAR* What) { return FName(*FString::Printf(TEXT("MWH Animated %s cm%d"), What, Map)); };

			UMaterialExpressionTextureSampleParameter2D* HF = NewExpression<UMaterialExpressionTextureSampleParameter2D>(Function, X - 400, Y + 260);
			HF->ParameterName = Name(TEXT("HF"));
			HF->Group = TEXT("MWH Skin Synthesis");
			HF->Texture = LinearDefault;
			HF->SamplerType = SAMPLERTYPE_LinearColor;
			HF->SamplerSource = Delta->SamplerSource;
			HF->MipValueMode = Delta->MipValueMode;
			HF->Coordinates = Delta->Coordinates;
			HF->MipValue = Delta->MipValue;
			HF->AutomaticViewMipBias = Delta->AutomaticViewMipBias;
			HF->AutomaticViewMipBiasValue = Delta->AutomaticViewMipBiasValue;

			UMaterialExpressionConstant* Tile = NewExpression<UMaterialExpressionConstant>(Function, X - 400, Y + 520);
			Tile->R = float(Map);

			UMaterialExpressionVectorParameter* Offset = NewExpression<UMaterialExpressionVectorParameter>(Function, X - 400, Y + 640);
			Offset->ParameterName = Name(TEXT("Offset"));
			Offset->Group = TEXT("MWH Skin Synthesis");
			Offset->DefaultValue = FLinearColor(0.f, 0.f, 0.f, 0.f);
			UMaterialExpressionVectorParameter* Scale = NewExpression<UMaterialExpressionVectorParameter>(Function, X - 400, Y + 760);
			Scale->ParameterName = Name(TEXT("Scale"));
			Scale->Group = TEXT("MWH Skin Synthesis");
			Scale->DefaultValue = FLinearColor(0.f, 0.f, 0.f, 0.f);

			UMaterialExpression* UV = Delta->Coordinates.Expression;
			int32 UVOutput = Delta->Coordinates.OutputIndex;
			if (!UV)
			{
				UV = NewExpression<UMaterialExpressionTextureCoordinate>(Function, X - 600, Y + 400);
				UVOutput = 0;
			}

			UMaterialExpressionCustom* Synth = NewExpression<UMaterialExpressionCustom>(Function, X - 50, Y + 400);
			Synth->Description = FString::Printf(TEXT("MWH synthesized animated albedo cm%d"), Map);
			Synth->Code = AnimatedSynthesisCode;
			Synth->OutputType = CMOT_Float3;
			Synth->Inputs.Reset();
			auto AddInput = [Synth](const TCHAR* InputName, UMaterialExpression* From, int32 OutputIndex)
			{
				FCustomInput& Input = Synth->Inputs.AddDefaulted_GetRef();
				Input.InputName = InputName;
				Input.Input.Expression = From;
				Input.Input.OutputIndex = OutputIndex;
			};
			AddInput(TEXT("HF"), HF, 0);
			AddInput(TEXT("UV"), UV, UVOutput);
			AddInput(TEXT("LF"), SharedLF, 0);
			AddInput(TEXT("LFSize"), Size, 0);
			AddInput(TEXT("LFTile"), Tile, 0);
			AddInput(TEXT("Offset"), Offset, 0);
			AddInput(TEXT("Scale"), Scale, 0);
			AddInput(TEXT("Enabled"), Enabled, 0);

			// every consumer of the delta's colour now reads the synthesis
			int32 Rewired = 0, Masks = 0, Other = 0;
			for (UMaterialExpression* E : All)
			{
				if (!E || E == Delta)
				{
					continue;
				}
				for (FExpressionInputIterator It{ E }; It; ++It)
				{
					FExpressionInput* Input = It.Input;
					if (Input->Expression != Delta)
					{
						continue;
					}
					if (Input->OutputIndex == 0 || Input->OutputIndex == 5)
					{
						Input->Expression = Synth;
						Input->OutputIndex = 0;
						++Rewired;
					}
					else if (Input->OutputIndex >= 1 && Input->OutputIndex <= 3)
					{
						UMaterialExpressionComponentMask* Mask = NewExpression<UMaterialExpressionComponentMask>(Function, X + 200, Y + 100 + Masks * 80);
						Mask->R = Input->OutputIndex == 1;
						Mask->G = Input->OutputIndex == 2;
						Mask->B = Input->OutputIndex == 3;
						Mask->Input.Expression = Synth;
						Input->Expression = Mask;
						Input->OutputIndex = 0;
						++Masks;
					}
					else
					{
						++Other;
					}
				}
			}
			J->SetNumberField(TEXT("rewired"), Rewired);
			J->SetNumberField(TEXT("component_masks"), Masks);
			J->SetNumberField(TEXT("other_outputs_kept"), Other);
			J->SetBoolField(TEXT("uv_from_sampler"), Delta->Coordinates.Expression != nullptr);
			Done += Rewired + Masks > 0 ? 1 : 0;
			Edits.Add(MakeShared<FJsonValueObject>(J));
		}
		Report->SetArrayField(TEXT("edits"), Edits);
		if (Done != 3)
		{
			Report->SetStringField(TEXT("error"), FString::Printf(TEXT("%d of 3 animated albedo samples replaced: nothing saved"), Done));
			return 1;
		}
		UMaterialEditingLibrary::UpdateMaterialFunction(Function, nullptr);
		bool bSaved = MwhEditor::SaveAsset(Function);
		UMaterialEditingLibrary::RecompileMaterial(Material);
		bSaved &= MwhEditor::SaveAsset(Material);
		Report->SetBoolField(TEXT("saved"), bSaved);
		return bSaved ? 0 : 1;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// Verify: the runtime formula against the Creator's own synthesizer
	// ---------------------------------------------------------------------------------------------------------------

	int32 RunVerify(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString TsDir = ParamOr(Params, TEXT("Ts"), CreatorContentDir() / TEXT("Optional/TextureSynthesis/TS-1.3-F_UE_res-1024_nchr-153"));
		const FString FacesDir = ParamOr(Params, TEXT("Faces"), FPaths::ProjectSavedDir() / TEXT("Cloud/face"));
		const FString OutDir = ParamOr(Params, TEXT("Out"), FPaths::ProjectSavedDir() / TEXT("P3/verify"));
		const UMwhSkinModel* Model = LoadObject<UMwhSkinModel>(nullptr, TEXT("/Game/MetaWebHuman/Skin/DA_MwhSkinModel.DA_MwhSkinModel"));
		if (!Model)
		{
			Report->SetStringField(TEXT("error"), TEXT("run -Mode=SkinModel first"));
			return 1;
		}
		const double InitStart = FPlatformTime::Seconds();
		FMetaHumanFaceTextureSynthesizer Synthesizer;
		if (!Synthesizer.Init(TsDir, 8))
		{
			Report->SetStringField(TEXT("error"), TEXT("the Creator's synthesizer did not initialise"));
			return 1;
		}
		Report->SetNumberField(TEXT("synthesizer_init_s"), FPlatformTime::Seconds() - InitStart);

		// tone swatch and body gain against the Creator's
		TArray<TSharedPtr<FJsonValue>> Tones;
		double MaxTone = 0.0, MaxGain = 0.0;
		for (float U : { 0.f, 0.13f, 0.5f, 0.787081f, 1.f })
		{
			for (float V : { 0.f, 0.4f, 1.f })
			{
				const FLinearColor Theirs = Synthesizer.GetSkinTone(FVector2f(U, V));
				const FLinearColor Ours = MwhSkinSynthesis::ToneColor(*Model, U, V);
				const FVector3f TheirGain = Synthesizer.GetBodyAlbedoGain(FVector2f(U, V));
				const FVector3f OurGain = MwhSkinSynthesis::BodyGain(U);
				MaxTone = FMath::Max(MaxTone, double(FMath::Max3(FMath::Abs(Theirs.R - Ours.R), FMath::Abs(Theirs.G - Ours.G), FMath::Abs(Theirs.B - Ours.B))));
				MaxGain = FMath::Max(MaxGain, double((TheirGain - OurGain).GetAbsMax()));
			}
		}
		Report->SetNumberField(TEXT("tone_max_abs_diff"), MaxTone);
		Report->SetNumberField(TEXT("body_gain_max_abs_diff"), MaxGain);

		// albedo at 2k for a few (tone, index) pairs
		struct FCase { float U, V; int32 Index; };
		const FCase Cases[] = { { 0.15f, 0.25f, 0 }, { 0.85f, 0.75f, 0 }, { 0.787081f, 1.f, 16 }, { 0.3f, 0.6f, 47 }, { 0.6f, 0.1f, 101 },
			{ 0.0f, 0.0f, 7 }, { 1.0f, 1.0f, 152 } };
		TArray<TSharedPtr<FJsonValue>> Results;
		IFileManager::Get().MakeDirectory(*OutDir, true);
		for (const FCase& Case : Cases)
		{
			TSharedRef<FJsonObject> R = MakeShared<FJsonObject>();
			R->SetStringField(TEXT("case"), FString::Printf(TEXT("u=%.4f v=%.4f index=%d"), Case.U, Case.V, Case.Index));
			FImage HF;
			const FString HFFile = FacesDir / FString::Printf(TEXT("hf_%03d/Basecolor_2k.png"), Case.Index);
			const UMwhFaceTextureSet* Set = LoadObject<UMwhFaceTextureSet>(nullptr,
				*FString::Printf(TEXT("%s/DA_HF_%03d.DA_HF_%03d"), *SetPath(Case.Index), Case.Index, Case.Index));
			if (!FImageUtils::LoadImage(*HFFile, HF) || !Set)
			{
				R->SetStringField(TEXT("error"), TEXT("no baked map or set"));
				Results.Add(MakeShared<FJsonValueObject>(R));
				continue;
			}
			// the stored 8-bit values as they are (no gamma conversion)
			if (HF.Format != ERawImageFormat::BGRA8)
			{
				HF.ChangeFormat(ERawImageFormat::BGRA8, HF.GammaSpace);
			}
			const int32 Size = HF.SizeX;
			TStaticArray<TArray<uint8>, 4> HFMaps;
			HFMaps[0].SetNumUninitialized(Size * Size * 3);
			const FColor* Src = reinterpret_cast<const FColor*>(HF.RawData.GetData());
			for (int32 P = 0; P < Size * Size; ++P)
			{
				HFMaps[0][P * 3 + 0] = Src[P].R;
				HFMaps[0][P * 3 + 1] = Src[P].G;
				HFMaps[0][P * 3 + 2] = Src[P].B;
			}
			FImage Theirs(Size, Size, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
			FMetaHumanFaceTextureSynthesizer::FTextureSynthesisParams SynthParams;
			SynthParams.SkinUVFromUI = FVector2f(Case.U, Case.V);
			SynthParams.HighFrequencyIndex = Case.Index;
			SynthParams.MapType = FMetaHumanFaceTextureSynthesizer::EMapType::Base;
			const double T0 = FPlatformTime::Seconds();
			const bool bTheirs = Synthesizer.SynthesizeAlbedoWithHF(SynthParams, HFMaps, Theirs);
			const double T1 = FPlatformTime::Seconds();
			FMwhSkinTone Tone;
			TArray<FColor> Ours;
			const bool bOurs = MwhSkinSynthesis::Compute(*Model, Case.Index, Set->LFComplement, Case.U, Case.V, Tone);
			const double T2 = FPlatformTime::Seconds();
			MwhSkinSynthesis::EvaluateFull(Tone, HFMaps[0], Size, Ours);
			R->SetNumberField(TEXT("creator_ms"), (T1 - T0) * 1000.0);
			R->SetNumberField(TEXT("lf_ms"), (T2 - T1) * 1000.0);
			if (!bTheirs || !bOurs)
			{
				R->SetStringField(TEXT("error"), FString::Printf(TEXT("synthesis failed creator=%d ours=%d"), bTheirs ? 1 : 0, bOurs ? 1 : 0));
				Results.Add(MakeShared<FJsonValueObject>(R));
				continue;
			}
			const FColor* T = reinterpret_cast<const FColor*>(Theirs.RawData.GetData());
			int32 MaxDiff = 0;
			int64 Diff1 = 0, DiffMore = 0;
			double Sum = 0.0;
			for (int32 P = 0; P < Size * Size; ++P)
			{
				const int32 D = FMath::Max3(FMath::Abs(int32(T[P].R) - Ours[P].R), FMath::Abs(int32(T[P].G) - Ours[P].G), FMath::Abs(int32(T[P].B) - Ours[P].B));
				MaxDiff = FMath::Max(MaxDiff, D);
				Diff1 += D == 1 ? 1 : 0;
				DiffMore += D > 1 ? 1 : 0;
				Sum += D;
			}
			R->SetNumberField(TEXT("max_diff"), MaxDiff);
			R->SetNumberField(TEXT("pixels_off_by_1"), double(Diff1));
			R->SetNumberField(TEXT("pixels_off_by_more"), double(DiffMore));
			R->SetNumberField(TEXT("mean_diff"), Sum / double(Size * Size));
			R->SetStringField(TEXT("params"), FString::Printf(TEXT("gLF=%.4f gHF=%.4f red=%.4f sat=%.4f yel=%.4f v=(%.5f,%.5f) tone=(%.4f,%.4f,%.4f)"),
				Tone.GainLF, Tone.GainHF, Tone.RednessHF, Tone.SaturationHF, Tone.YellownessLF, Tone.ModelV.X, Tone.ModelV.Y, Tone.ToneSRGB.R,
				Tone.ToneSRGB.G, Tone.ToneSRGB.B));
			const FString Stem = OutDir / FString::Printf(TEXT("albedo_u%03d_v%03d_i%03d"), FMath::RoundToInt32(Case.U * 100), FMath::RoundToInt32(Case.V * 100), Case.Index);
			FImageUtils::SaveImageByExtension(*(Stem + TEXT("_creator.png")), Theirs);
			FImageUtils::SaveImageByExtension(*(Stem + TEXT("_ours.png")), FImageView(Ours.GetData(), Size, Size, EGammaSpace::sRGB));
			Results.Add(MakeShared<FJsonValueObject>(R));
			UE_LOGF(LogMwhCreatorData, Display, "MWH verify %ls max=%d off1=%lld more=%lld", *R->GetStringField(TEXT("case")), MaxDiff, Diff1, DiffMore);
		}
		Report->SetArrayField(TEXT("albedo"), Results);
		return 0;
	}
}

namespace
{
	// ---------------------------------------------------------------------------------------------------------------
	// Reference: the Creator's own appliers and synthesizer for a list of looks (the validation's ground truth)
	// ---------------------------------------------------------------------------------------------------------------

	/** Sets a field of a struct by a dotted path (ImportText of the value), as the game's mwh.set does */
	bool SetByPath(const UStruct* Struct, void* Container, const FString& Path, const FString& Value)
	{
		TArray<FString> Parts;
		Path.ParseIntoArray(Parts, TEXT("."));
		for (int32 Index = 0; Index < Parts.Num(); ++Index)
		{
			FProperty* Prop = Struct ? Struct->FindPropertyByName(FName(*Parts[Index])) : nullptr;
			if (!Prop)
			{
				return false;
			}
			void* ValuePtr = Prop->ContainerPtrToValuePtr<void>(Container);
			if (Index == Parts.Num() - 1)
			{
				return Prop->ImportText_Direct(*Value, ValuePtr, nullptr, PPF_None) != nullptr;
			}
			const FStructProperty* StructProp = CastField<FStructProperty>(Prop);
			if (!StructProp)
			{
				return false;
			}
			Struct = StructProp->Struct;
			Container = ValuePtr;
		}
		return false;
	}

	TSharedRef<FJsonObject> DumpMid(const UMaterialInstance* Mid)
	{
		TSharedRef<FJsonObject> M = MakeShared<FJsonObject>();
		M->SetStringField(TEXT("parent"), Mid->Parent ? Mid->Parent->GetName() : TEXT(""));
		TSharedRef<FJsonObject> Scalars = MakeShared<FJsonObject>();
		for (const FScalarParameterValue& P : Mid->ScalarParameterValues)
		{
			Scalars->SetNumberField(P.ParameterInfo.Name.ToString(), P.ParameterValue);
		}
		TSharedRef<FJsonObject> Vectors = MakeShared<FJsonObject>();
		for (const FVectorParameterValue& P : Mid->VectorParameterValues)
		{
			Vectors->SetStringField(P.ParameterInfo.Name.ToString(), FString::Printf(TEXT("%.6f,%.6f,%.6f,%.6f"), P.ParameterValue.R,
				P.ParameterValue.G, P.ParameterValue.B, P.ParameterValue.A));
		}
		TSharedRef<FJsonObject> Textures = MakeShared<FJsonObject>();
		for (const FTextureParameterValue& P : Mid->TextureParameterValues)
		{
			FString Value = TEXT("None");
			if (P.ParameterValue)
			{
				Value = P.ParameterValue->GetName();
			}
			else if (Mid->Parent)
			{
				// a null override shows the parent's texture
				UTexture* Default = nullptr;
				Mid->Parent->GetTextureParameterValue(P.ParameterInfo, Default);
				Value = FString::Printf(TEXT("None (parent: %s)"), Default ? *Default->GetName() : TEXT("None"));
			}
			Textures->SetStringField(P.ParameterInfo.Name.ToString(), Value);
		}
		M->SetObjectField(TEXT("scalar"), Scalars);
		M->SetObjectField(TEXT("vector"), Vectors);
		M->SetObjectField(TEXT("texture"), Textures);
		return M;
	}

	int32 RunReference(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		const FString ListFile = ParamOr(Params, TEXT("Faces"), FPaths::ProjectDir() / TEXT("Tools/p3_reference_faces.json"));
		const FString HFDir = ParamOr(Params, TEXT("HF"), FPaths::ProjectSavedDir() / TEXT("Cloud/face"));
		const FString OutDir = ParamOr(Params, TEXT("Out"), FPaths::ProjectSavedDir() / TEXT("P3/reference"));
		const FString TsDir = ParamOr(Params, TEXT("Ts"), CreatorContentDir() / TEXT("Optional/TextureSynthesis/TS-1.3-F_UE_res-1024_nchr-153"));
		const TSharedPtr<FJsonObject> List = ReadJson(ListFile);
		if (!List)
		{
			Report->SetStringField(TEXT("error"), TEXT("cannot read the face list ") + ListFile);
			return 1;
		}
		FMetaHumanFaceTextureSynthesizer Synthesizer;
		if (!Synthesizer.Init(TsDir, 8))
		{
			Report->SetStringField(TEXT("error"), TEXT("the Creator's synthesizer did not initialise"));
			return 1;
		}
		IFileManager::Get().MakeDirectory(*OutDir, true);

		// the reference skin instances: our copies with the Creator's own albedo path (the synthesis switched off); native checks only
		for (const TCHAR* Lod : { TEXT("LOD0"), TEXT("LOD1"), TEXT("LOD2"), TEXT("LOD3"), TEXT("LOD4"), TEXT("LOD57") })
		{
			UMaterialInterface* Parent = LoadObject<UMaterialInterface>(nullptr,
				*FString::Printf(TEXT("%sMaterials/MI_Skin_Head_UI_%s.MI_Skin_Head_UI_%s"), CopyRoot, Lod, Lod));
			if (!Parent)
			{
				continue;
			}
			UMaterialInstanceConstant* Mic = Cast<UMaterialInstanceConstant>(MwhEditor::CreateAsset(UMaterialInstanceConstant::StaticClass(),
				FString::Printf(TEXT("/Game/MwhTest/Reference/MI_Skin_Head_UI_%s_Ref"), Lod)));
			Mic->SetParentEditorOnly(Parent);
			Mic->SetStaticSwitchParameterValueEditorOnly(FMaterialParameterInfo(TEXT("MWH Synthesized Albedo")), false);
			Mic->PostEditChange();
			MwhEditor::SaveAsset(Mic);
		}

		TArray<TSharedPtr<FJsonValue>> Faces;
		for (const TSharedPtr<FJsonValue>& Entry : List->GetArrayField(TEXT("faces")))
		{
			const TSharedPtr<FJsonObject> F = Entry->AsObject();
			const FString Name = F->GetStringField(TEXT("name"));
			const FString PresetName = F->GetStringField(TEXT("preset"));
			TSharedRef<FJsonObject> R = MakeShared<FJsonObject>();
			R->SetStringField(TEXT("name"), Name);
			UMetaHumanCharacter* Preset = LoadObject<UMetaHumanCharacter>(nullptr,
				*FString::Printf(TEXT("/MetaHumanCharacter/Optional/Presets/%s.%s"), *PresetName, *PresetName));
			if (!Preset)
			{
				R->SetStringField(TEXT("error"), TEXT("no preset ") + PresetName);
				Faces.Add(MakeShared<FJsonValueObject>(R));
				continue;
			}
			// the preset's settings, then the face's overrides (same field paths as the game's mwh.set)
			FMetaHumanCharacterSkinSettings Skin = Preset->SkinSettings;
			FMetaHumanCharacterMakeupSettings Makeup = Preset->MakeupSettings;
			FMetaHumanCharacterEyesSettings Eyes = Preset->EyesSettings;
			FMetaHumanCharacterHeadModelSettings Head = Preset->HeadModelSettings;
			TArray<TSharedPtr<FJsonValue>> Bad;
			for (const TPair<FString, TSharedPtr<FJsonValue>>& Set : F->GetObjectField(TEXT("set"))->Values)
			{
				FString Section, Rest;
				Set.Key.Split(TEXT("."), &Section, &Rest);
				const FString Value = Set.Value->AsString();
				bool bOk = false;
				if (Section == TEXT("SkinSettings")) { bOk = SetByPath(FMetaHumanCharacterSkinSettings::StaticStruct(), &Skin, Rest, Value); }
				else if (Section == TEXT("MakeupSettings")) { bOk = SetByPath(FMetaHumanCharacterMakeupSettings::StaticStruct(), &Makeup, Rest, Value); }
				else if (Section == TEXT("EyesSettings")) { bOk = SetByPath(FMetaHumanCharacterEyesSettings::StaticStruct(), &Eyes, Rest, Value); }
				else if (Section == TEXT("HeadModelSettings")) { bOk = SetByPath(FMetaHumanCharacterHeadModelSettings::StaticStruct(), &Head, Rest, Value); }
				if (!bOk)
				{
					Bad.Add(Str(Set.Key));
				}
			}
			R->SetArrayField(TEXT("unknown_fields"), Bad);

			// the Creator's preview instances and its appliers
			FMetaHumanCharacterFaceMaterialSet Set = FMetaHumanCharacterSkinMaterials::GetHeadPreviewMaterialInstance(EMetaHumanCharacterSkinPreviewMaterial::Editable, false);
			UMaterialInstanceDynamic* Body = FMetaHumanCharacterSkinMaterials::GetBodyPreviewMaterialInstance(EMetaHumanCharacterSkinPreviewMaterial::Editable, false);
			FMetaHumanCharacterSkinMaterials::ApplySkinParametersToMaterials(Set, Body, Skin);
			FMetaHumanCharacterSkinMaterials::ApplyFoundationMakeupToMaterial(Set, Makeup.Foundation, false);
			FMetaHumanCharacterSkinMaterials::ApplyEyeMakeupToMaterial(Set, Makeup.Eyes, false);
			FMetaHumanCharacterSkinMaterials::ApplyBlushMakeupToMaterial(Set, Makeup.Blush, false);
			FMetaHumanCharacterSkinMaterials::ApplyLipsMakeupToMaterial(Set, Makeup.Lips, false);
			FMetaHumanCharacterEyesSettings EyesApplied = Eyes;
			for (FMetaHumanCharacterEyeProperties* Eye : { &EyesApplied.EyeLeft, &EyesApplied.EyeRight })
			{
				if (!Eye->Sclera.bUseCustomTint)
				{
					// the Creator's tone-following sclera tint (its private helper's formula)
					Eye->Sclera.Tint = FMath::Lerp(FLinearColor::White, FLinearColor(0.77f, 0.71f, 0.68f), Skin.Skin.U);
				}
			}
			FMetaHumanCharacterSkinMaterials::ApplyEyeSettingsToMaterial(Set, EyesApplied);
			FMetaHumanCharacterSkinMaterials::ApplyEyelashesPropertiesToMaterial(Set, Head.Eyelashes, /*bAlwaysUseCards*/ true);
			FMetaHumanCharacterSkinMaterials::ApplyTeethPropertiesToMaterial(Set, Head.Teeth);
			// body tone on the head (the Creator's body texture utility: bias = tone^2.2 * 256, gain from U)
			const FVector2f UV(Skin.Skin.U, Skin.Skin.V);
			const FLinearColor Tone = Synthesizer.GetSkinTone(UV);
			const FVector3f Gain = Synthesizer.GetBodyAlbedoGain(UV);
			Set.ForEachSkinMaterial<UMaterialInstanceDynamic>([&Tone, &Gain](EMetaHumanCharacterSkinMaterialSlot, UMaterialInstanceDynamic* Mid)
				{
					Mid->SetScalarParameterValue(TEXT("rbias"), float(FMath::Pow(double(Tone.R), 2.2) * 256.0));
					Mid->SetScalarParameterValue(TEXT("gbias"), float(FMath::Pow(double(Tone.G), 2.2) * 256.0));
					Mid->SetScalarParameterValue(TEXT("bbias"), float(FMath::Pow(double(Tone.B), 2.2) * 256.0));
					Mid->SetScalarParameterValue(TEXT("rgain"), Gain.X);
					Mid->SetScalarParameterValue(TEXT("ggain"), Gain.Y);
					Mid->SetScalarParameterValue(TEXT("bgain"), Gain.Z);
				});
			{
				static const int32 Surfaces[9] = { 5, 18, 23, 12, 13, 15, 35, 11, 21 };
				const int32 Surface = Surfaces[FMath::Clamp(Skin.Skin.BodyTextureIndex, 0, 8)];
				const int32 ToneHalf = Skin.Skin.U < 0.5f ? 1 : 2;
				TMap<EBodyTextureType, TObjectPtr<UTexture2D>> BodyTextures;
				auto Load = [](const FString& P) { return LoadObject<UTexture2D>(nullptr, *(P + TEXT(".") + FPaths::GetBaseFilename(P))); };
				BodyTextures.Add(EBodyTextureType::Body_Underwear_Mask, Load(TEXT("/MetaHumanCharacter/Textures/Shared/1K/T_Underwear_M")));
				BodyTextures.Add(EBodyTextureType::Chest_Basecolor, Load(FString::Printf(TEXT("/MetaHumanCharacter/Optional/BodyTextures/T_Skin_V%d_Chest_BC"), ToneHalf)));
				BodyTextures.Add(EBodyTextureType::Chest_Normal, Load(FString::Printf(TEXT("/MetaHumanCharacter/Optional/BodyTextures/SurfaceDetail/T_Chr%04d_Chest_N"), Surface)));
				BodyTextures.Add(EBodyTextureType::Chest_Cavity, Load(FString::Printf(TEXT("/MetaHumanCharacter/Optional/BodyTextures/SurfaceDetail/T_Chr%04d_Chest_Ca"), Surface)));
				for (auto It = BodyTextures.CreateIterator(); It; ++It)
				{
					if (!It.Value())
					{
						It.RemoveCurrent();
					}
				}
				FMetaHumanCharacterBodyTextureUtils::UpdateBodyMaterialFromSkinProperties(Skin.Skin, BodyTextures, Set, Body);
			}

			TSharedRef<FJsonObject> Dump = MakeShared<FJsonObject>();
			static const TCHAR* SkinSlotNames[] = { TEXT("head_shader_shader"), TEXT("head_LOD1_shader_shader"), TEXT("head_LOD2_shader_shader"),
				TEXT("head_LOD3_shader_shader"), TEXT("head_LOD4_shader_shader"), TEXT("head_LOD57_shader_shader") };
			for (int32 Slot = 0; Slot < 6; ++Slot)
			{
				if (const TObjectPtr<UMaterialInstance>* Mid = Set.Skin.Find(EMetaHumanCharacterSkinMaterialSlot(Slot)))
				{
					Dump->SetObjectField(SkinSlotNames[Slot], DumpMid(*Mid));
				}
			}
			Dump->SetObjectField(TEXT("eyeLeft_shader_shader"), DumpMid(Set.EyeLeft));
			Dump->SetObjectField(TEXT("eyeRight_shader_shader"), DumpMid(Set.EyeRight));
			Dump->SetObjectField(TEXT("eyeshell_shader_shader"), DumpMid(Set.EyeShell));
			Dump->SetObjectField(TEXT("eyeEdge_shader_shader"), DumpMid(Set.LacrimalFluid));
			Dump->SetObjectField(TEXT("teeth_shader_shader"), DumpMid(Set.Teeth));
			Dump->SetObjectField(TEXT("eyelashes_shader_shader"), DumpMid(Set.Eyelashes));
			Dump->SetObjectField(TEXT("eyelashes_HiLOD_shader_shader"), DumpMid(Set.EyelashesHiLods));
			MwhEditor::WriteJson(Dump, OutDir / (Name + TEXT("_params.json")));

			// the Creator's 2k albedo for this tone and index, as a texture (as the Creator stores a downloaded one)
			const int32 Index = Skin.Skin.FaceTextureIndex;
			FImage HF;
			if (FImageUtils::LoadImage(*(HFDir / FString::Printf(TEXT("hf_%03d/Basecolor_2k.png"), Index)), HF))
			{
				if (HF.Format != ERawImageFormat::BGRA8)
				{
					HF.ChangeFormat(ERawImageFormat::BGRA8, HF.GammaSpace);
				}
				const int32 Size = HF.SizeX;
				TStaticArray<TArray<uint8>, 4> HFMaps;
				HFMaps[0].SetNumUninitialized(Size * Size * 3);
				const FColor* Src = reinterpret_cast<const FColor*>(HF.RawData.GetData());
				for (int32 P = 0; P < Size * Size; ++P)
				{
					HFMaps[0][P * 3 + 0] = Src[P].R;
					HFMaps[0][P * 3 + 1] = Src[P].G;
					HFMaps[0][P * 3 + 2] = Src[P].B;
				}
				FImage Albedo(Size, Size, ERawImageFormat::BGRA8, EGammaSpace::sRGB);
				FMetaHumanFaceTextureSynthesizer::FTextureSynthesisParams SynthParams;
				SynthParams.SkinUVFromUI = UV;
				SynthParams.HighFrequencyIndex = Index;
				SynthParams.MapType = FMetaHumanFaceTextureSynthesizer::EMapType::Base;
				if (Synthesizer.SynthesizeAlbedoWithHF(SynthParams, HFMaps, Albedo))
				{
					FImageUtils::SaveImageByExtension(*(OutDir / (Name + TEXT("_albedo.png"))), Albedo);
					UTexture2D* Texture = MakeTexture(FString::Printf(TEXT("/Game/MwhTest/Reference/T_Ref_%s_Albedo"), *Name), Albedo, true, TC_Default,
						TEXTUREGROUP_Character, 0);
					R->SetBoolField(TEXT("albedo"), MwhEditor::SaveAsset(Texture));
				}
			}
			R->SetNumberField(TEXT("face_texture_index"), Index);
			R->SetStringField(TEXT("tone"), FString::Printf(TEXT("%.4f,%.4f"), UV.X, UV.Y));
			Faces.Add(MakeShared<FJsonValueObject>(R));
			UE_LOGF(LogMwhCreatorData, Display, "MWH reference %ls done", *Name);
		}
		Report->SetArrayField(TEXT("faces"), Faces);
		return 0;
	}
}

UMwhCreatorDataCommandlet::UMwhCreatorDataCommandlet()
{
	IsClient = false;
	IsEditor = true;
	IsServer = false;
	LogToConsole = true;
}

int32 UMwhCreatorDataCommandlet::Main(const FString& Params)
{
	const double Start = FPlatformTime::Seconds();
	const FString Mode = ParamOr(Params, TEXT("Mode"), TEXT(""));
	const FString ReportFile = ParamOr(Params, TEXT("Report"), FPaths::ProjectSavedDir() / FString::Printf(TEXT("P3/creator_%s.json"), *Mode.ToLower()));
	TSharedRef<FJsonObject> Report = MakeShared<FJsonObject>();
	Report->SetStringField(TEXT("mode"), Mode);
	int32 Code = 1;
	if (Mode == TEXT("Inspect"))
	{
		Code = RunInspect(Params, Report);
	}
	else if (Mode == TEXT("CopyCreator"))
	{
		Code = RunCopyCreator(Params, Report);
	}
	else if (Mode == TEXT("SkinModel"))
	{
		Code = RunSkinModel(Params, Report);
	}
	else if (Mode == TEXT("SkinSets4k"))
	{
		Code = RunSkinSets4k(Params, Report);
	}
	else if (Mode == TEXT("LegacyTiles"))
	{
		Code = RunLegacyTiles(Params, Report);
	}
	else if (Mode == TEXT("Presets"))
	{
		Code = RunPresets(Params, Report);
	}
	else if (Mode == TEXT("MwhPresets"))
	{
		Code = RunMwhPresets(Params, Report);
	}
	else if (Mode == TEXT("EyePresets"))
	{
		Code = RunEyePresets(Params, Report);
	}
	else if (Mode == TEXT("Verify"))
	{
		Code = RunVerify(Params, Report);
	}
	else if (Mode == TEXT("SkinMaterial"))
	{
		Code = RunSkinMaterial(Params, Report);
	}
	else if (Mode == TEXT("Chunks"))
	{
		Code = RunChunks(Params, Report);
	}
	else if (Mode == TEXT("AnimatedMaps"))
	{
		Code = RunAnimatedMaps(Params, Report);
	}
	else if (Mode == TEXT("AnimatedMaterial"))
	{
		Code = RunAnimatedMaterial(Params, Report);
	}
	else if (Mode == TEXT("Reference"))
	{
		Code = RunReference(Params, Report);
	}
	else
	{
		Report->SetStringField(TEXT("error"), TEXT("unknown -Mode (Inspect, CopyCreator, SkinModel, SkinMaterial, AnimatedMaps, AnimatedMaterial, Presets, MwhPresets, Verify, Chunks, Reference)"));
	}
	Report->SetNumberField(TEXT("exit"), Code);
	Report->SetNumberField(TEXT("seconds"), FPlatformTime::Seconds() - Start);
	MwhEditor::WriteJson(Report, ReportFile);
	UE_LOGF(LogMwhCreatorData, Display, "MWH creator data %ls exit=%d (%.1f s) -> %ls", *Mode, Code, FPlatformTime::Seconds() - Start, *ReportFile);
	return Code;
}
