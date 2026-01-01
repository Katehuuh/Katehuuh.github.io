// The legacy garments' materials: Epic's garment masters, read from their graphs (-Mode=MaterialDump), as one shader each. The formulas are in Source/MwhEditor/Materials/*.hlsl
// (two Custom nodes: the normal, then the colour with metallic, roughness and specular); this file makes the nodes round them and an instance's values from Epic's own instance.
#include "MwhLegacyFabric.h"

#include "AssetCompilingManager.h"
#include "EditorAssetLibrary.h"
#include "Engine/Texture2D.h"
#include "ImageCore.h"
#include "Interfaces/ITargetPlatform.h"
#include "Interfaces/ITargetPlatformManagerModule.h"
#include "MaterialEditingLibrary.h"
#include "Materials/Material.h"
#include "Materials/MaterialExpressionAppendVector.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionCustom.h"
#include "Materials/MaterialExpressionFresnel.h"
#include "Materials/MaterialExpressionLinearInterpolate.h"
#include "Materials/MaterialExpressionMultiply.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureCoordinate.h"
#include "Materials/MaterialExpressionTextureSampleParameter2D.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Misc/Compression.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhEditorUtils.h"
#include "TextureResource.h"

namespace
{
	const TCHAR* FlatNormal = TEXT("/Engine/EngineMaterials/DefaultNormal.DefaultNormal");
	const TCHAR* FlatBlack = TEXT("/Game/MetaWebHuman/Creator/Lookdev_UHM/Common/Textures/Placeholders/T_Flat_Black_M.T_Flat_Black_M");

	FString FullObjectPath(const FString& Package)
	{
		return Package.Contains(TEXT(".")) ? Package : Package + TEXT(".") + FPaths::GetBaseFilename(Package);
	}

	struct FTextureInput
	{
		const TCHAR* Name;
		bool bNormal;
		/** The tiling's parameter (and <tiling's name less "Tiling">StretchU, StretchV when it can stretch); none: the garment's own layout */
		const TCHAR* Tiling;
		float DefaultTiling;
		bool bStretch;
	};
	struct FScalarInput
	{
		const TCHAR* Name;
		float Default;
	};
	struct FColorInput
	{
		const TCHAR* Name;
		FLinearColor Default;
	};

	bool UsesWord(const FString& Code, const TCHAR* Word)
	{
		const int32 Len = FCString::Strlen(Word);
		auto IsWord = [](TCHAR C) { return FChar::IsAlnum(C) || C == TEXT('_'); };
		for (int32 At = Code.Find(Word, ESearchCase::CaseSensitive); At != INDEX_NONE; At = Code.Find(Word, ESearchCase::CaseSensitive, ESearchDir::FromStart, At + 1))
		{
			if ((At == 0 || !IsWord(Code[At - 1])) && (At + Len >= Code.Len() || !IsWord(Code[At + Len])))
			{
				return true;
			}
		}
		return false;
	}
}

UMaterial* MwhLegacyFabric::MakeMaster(const FString& PackagePath, bool bJeans, TArray<FString>& Errors)
{
	const FString File = FPaths::ProjectDir() / TEXT("Source/MwhEditor/Materials") / FPaths::GetBaseFilename(PackagePath).RightChop(2) + TEXT(".hlsl");
	FString Code, Head, Rest, NormalCode, ShadeCode;
	if (!FFileHelper::LoadFileToString(Code, *File) || !Code.Split(TEXT("//== NORMAL"), &Head, &Rest) || !Rest.Split(TEXT("//== SHADE"), &NormalCode, &ShadeCode))
	{
		Errors.Add(TEXT("cannot read the material's code ") + File);
		return nullptr;
	}
	NormalCode = Head + NormalCode;
	ShadeCode = Head + ShadeCode;
	UMaterial* M = LoadObject<UMaterial>(nullptr, *FullObjectPath(PackagePath));
	if (M)
	{
		UMaterialEditingLibrary::DeleteAllMaterialExpressions(M);
	}
	else
	{
		M = Cast<UMaterial>(MwhEditor::CreateAsset(UMaterial::StaticClass(), PackagePath));
	}
	if (!M)
	{
		Errors.Add(TEXT("cannot create the material ") + PackagePath);
		return nullptr;
	}
	M->TwoSided = true;
	M->SetShadingModel(MSM_DefaultLit);
	M->SetMaterialUsage(MATUSAGE_SkeletalMesh);
	// (and on a garment's simulated cloth: without the flag the game draws the engine's grey checkered default material on a cloth section)
	M->SetMaterialUsage(MATUSAGE_Clothing);

	const FTextureInput FabricTextures[] = {
		{ TEXT("Mask"), false, nullptr }, { TEXT("AO"), false, nullptr }, { TEXT("NormalMap"), true, nullptr }, { TEXT("Stitch"), false, nullptr },
		{ TEXT("DetailNormal"), true, TEXT("DetailTiling"), 90.f, true }, { TEXT("DetailVariation"), false, TEXT("DetailTiling"), 90.f, true }, { TEXT("MacroVariation"), false, TEXT("MacroTiling"), 2.f, false },
		{ TEXT("B_DetailNormal"), true, TEXT("B_DetailTiling"), 90.f, true }, { TEXT("B_DetailVariation"), false, TEXT("B_DetailTiling"), 90.f, true }, { TEXT("B_MacroVariation"), false, TEXT("B_MacroTiling"), 2.f, false },
		{ TEXT("Pilling"), false, TEXT("PillTiling"), 5.f, false }, { TEXT("WrinkleNormal"), true, TEXT("WrinkleTiling"), 5.f, false } };
	// (the names of cycle 7 keep their meaning, the later ones start at "nothing": an instance made before looks as it did but for the overlay on light cloth)
	const FScalarInput FabricScalars[] = {
		{ TEXT("FabricDetail"), 1.f }, { TEXT("MaskSrgb"), 0.f }, { TEXT("AOSrgb"), 0.f }, { TEXT("UseB"), 1.f }, { TEXT("UseC"), 0.f }, { TEXT("Color2Alpha"), 1.f }, { TEXT("Color2FromStitch"), 0.f }, { TEXT("UseStitch"), 0.f }, { TEXT("StitchNormalStrength"), 0.f },
		{ TEXT("NormalStrength"), 1.f }, { TEXT("NormalStrengthWas"), -1.f }, { TEXT("FuzzExpWas"), -1.f }, { TEXT("DetailNormalStrength"), 0.7f }, { TEXT("B_DetailNormalStrength"), 0.7f }, { TEXT("UseDetailNormal"), 1.f }, { TEXT("B_UseDetailNormal"), 1.f },
		{ TEXT("AddDetailNormal"), 0.f }, { TEXT("B_AddDetailNormal"), 0.f }, { TEXT("DetailVariationStrength"), 0.3f }, { TEXT("B_DetailVariationStrength"), 0.3f }, { TEXT("UseDetailVariation"), 1.f },
		{ TEXT("B_UseDetailVariation"), 1.f }, { TEXT("AddDetailVariation"), 0.f }, { TEXT("B_AddDetailVariation"), 0.f }, { TEXT("UseSculptDetail"), 0.f }, { TEXT("B_UseSculptDetail"), 0.f },
		{ TEXT("MacroStrength"), 0.1f }, { TEXT("B_MacroStrength"), 0.1f }, { TEXT("UseMacro"), 1.f }, { TEXT("B_UseMacro"), 1.f }, { TEXT("AddMacro"), 0.f }, { TEXT("B_AddMacro"), 0.f },
		{ TEXT("WearStrength"), 0.f }, { TEXT("B_WearStrength"), 0.f }, { TEXT("UseDetailColor"), 0.f }, { TEXT("B_UseDetailColor"), 0.f }, { TEXT("DetailColorScale"), 2.f }, { TEXT("B_DetailColorScale"), 2.f }, { TEXT("ColorMult"), 0.f }, { TEXT("B_ColorMult"), 0.f },
		{ TEXT("VariationExpLow"), 1.f }, { TEXT("VariationExpHigh"), 1.f }, { TEXT("B_VariationExpLow"), 1.f }, { TEXT("B_VariationExpHigh"), 1.f }, { TEXT("VariationBlend"), 1.f }, { TEXT("B_VariationBlend"), 1.f },
		{ TEXT("BUseAColor"), 0.f }, { TEXT("BWhichColor"), 0.f }, { TEXT("PillNormalStrength"), 0.f }, { TEXT("PillColorStrength"), 0.f }, { TEXT("PillNotOnB"), 0.f }, { TEXT("WrinkleStrength"), 0.f },
		{ TEXT("Fuzz"), 1.f }, { TEXT("B_Fuzz"), 1.f }, { TEXT("FuzzExp"), 0.9f }, { TEXT("RoughnessMult"), 1.f }, { TEXT("B_RoughnessMult"), 1.f }, { TEXT("AnisoGloss"), 1.f }, { TEXT("B_AnisoGloss"), 1.f }, { TEXT("SpecLow"), 0.25f }, { TEXT("B_SpecLow"), 0.25f },
		{ TEXT("SpecSpread"), 0.f }, { TEXT("B_SpecSpread"), 0.f }, { TEXT("Metallic"), 0.f }, { TEXT("B_Metallic"), 0.f }, { TEXT("CMetalness"), 0.8f }, { TEXT("CUseMetalMap"), 0.f }, { TEXT("CRoughness"), 0.2f },
		{ TEXT("CUseRoughnessMap"), 0.f }, { TEXT("CSpecular"), 0.35f }, { TEXT("CUseAColor"), 0.f }, { TEXT("CPearl"), 0.f }, { TEXT("COcclusion"), 0.f } };
	const FColorInput FabricColors[] = { { TEXT("Color1"), FLinearColor(0.038f, 0.038f, 0.038f) }, { TEXT("Color2"), FLinearColor(0.038f, 0.258f, 1.f) }, { TEXT("ColorB"), FLinearColor(0.453f, 0.44f, 0.432f) },
		{ TEXT("ColorC"), FLinearColor(0.135f, 0.133f, 0.129f) } };
	const FTextureInput JeansTextures[] = {
		{ TEXT("Diffuse"), false, nullptr }, { TEXT("Mask"), false, nullptr }, { TEXT("AO"), false, nullptr }, { TEXT("NormalMap"), true, nullptr },
		{ TEXT("Weave"), false, TEXT("WeaveTiling"), 500.f, false }, { TEXT("WeaveNormal"), true, TEXT("WeaveTiling"), 500.f, false }, { TEXT("FoldNormal"), true, TEXT("FoldTiling"), 1.f, false },
		{ TEXT("FuzzNormal"), true, TEXT("FuzzTiling"), 10.f, false }, { TEXT("FuzzMask"), false, TEXT("FuzzTiling"), 10.f, false }, { TEXT("DetailDiffuse"), false, TEXT("DetailTiling"), 7.f, false } };
	const FScalarInput JeansScalars[] = {
		{ TEXT("FabricDetail"), 1.f }, { TEXT("MaskSrgb"), 0.f }, { TEXT("AOSrgb"), 0.f }, { TEXT("NormalGain"), 0.76f }, { TEXT("LeatherNormalGain"), 0.5f }, { TEXT("FoldFlatness"), 0.7f }, { TEXT("WeaveFlatness"), -2.f }, { TEXT("FuzzFlatness"), -7.f },
		{ TEXT("DiffusePower"), 1.05f }, { TEXT("DiffuseMult"), 2.2f }, { TEXT("StitchMult"), 5.f }, { TEXT("LeatherPower"), 1.f }, { TEXT("LeatherMult"), 1.f }, { TEXT("DetailStrength"), 2.f }, { TEXT("WeaveWhite"), 0.25f },
		{ TEXT("Lines"), 2.f }, { TEXT("SpecBasic"), 0.3f }, { TEXT("RoughLow"), 0.9f }, { TEXT("RoughHigh"), 2.f }, { TEXT("MetalRoughness"), 0.3f }, { TEXT("LeatherRoughness"), 0.8f }, { TEXT("ClothRoughMult"), 1.3f },
		{ TEXT("MetalRoughMult"), 1.3f }, { TEXT("LeatherRoughMult"), 0.85f }, { TEXT("UseRoughMap"), 0.8f }, { TEXT("MetalMult"), 0.f }, { TEXT("Roughness"), 0.82f }, { TEXT("DiffuseAmount"), 1.f } };
	const FColorInput JeansColors[] = { { TEXT("Color1"), FLinearColor(0.1f, 0.1f, 0.1f) }, { TEXT("Color2"), FLinearColor(0.1f, 0.1f, 0.1f) }, { TEXT("ColorB"), FLinearColor(0.1f, 0.1f, 0.1f) }, { TEXT("ColorC"), FLinearColor(0.1f, 0.1f, 0.1f) },
		{ TEXT("DivFabric"), FLinearColor(1.f, 1.f, 1.f) }, { TEXT("MetalTint"), FLinearColor(1.f, 1.f, 1.f) }, { TEXT("LeatherTint"), FLinearColor(1.f, 1.f, 1.f) } };
	const TConstArrayView<FTextureInput> Textures = bJeans ? MakeArrayView(JeansTextures) : MakeArrayView(FabricTextures);
	const TConstArrayView<FScalarInput> Scalars = bJeans ? MakeArrayView(JeansScalars) : MakeArrayView(FabricScalars);
	const TConstArrayView<FColorInput> Colors = bJeans ? MakeArrayView(JeansColors) : MakeArrayView(FabricColors);

	int32 Y = 0;
	auto Make = [&](UClass* Class, int32 X) { Y += 120; return UMaterialEditingLibrary::CreateMaterialExpression(M, Class, X, Y); };
	TMap<FString, UMaterialExpression*> Params;
	auto Scalar = [&](const FString& Name, float Default) -> UMaterialExpression*
	{
		if (UMaterialExpression** Found = Params.Find(Name))
		{
			return *Found;
		}
		UMaterialExpressionScalarParameter* E = Cast<UMaterialExpressionScalarParameter>(Make(UMaterialExpressionScalarParameter::StaticClass(), -1600));
		E->ParameterName = FName(Name);
		E->DefaultValue = Default;
		return Params.Add(Name, E);
	};
	UMaterialExpression* Detail = Scalar(TEXT("FabricDetail"), 1.f);
	UMaterialExpression* One = Make(UMaterialExpressionConstant::StaticClass(), -1600);
	Cast<UMaterialExpressionConstant>(One)->R = 1.f;
	UMaterialExpression* Coord = Make(UMaterialExpressionTextureCoordinate::StaticClass(), -1600);
	auto Multiply = [&](UMaterialExpression* A, UMaterialExpression* B)
	{
		UMaterialExpressionMultiply* E = Cast<UMaterialExpressionMultiply>(Make(UMaterialExpressionMultiply::StaticClass(), -1200));
		E->A.Connect(0, A);
		E->B.Connect(0, B);
		return E;
	};
	// (1 in the look of cycle 7, the parameter in the new one; worked out on the CPU)
	auto Switched = [&](const FString& Name)
	{
		UMaterialExpressionLinearInterpolate* E = Cast<UMaterialExpressionLinearInterpolate>(Make(UMaterialExpressionLinearInterpolate::StaticClass(), -1400));
		E->A.Connect(0, One);
		E->B.Connect(0, Scalar(Name, 1.f));
		E->Alpha.Connect(0, Detail);
		return E;
	};
	TMap<FString, UMaterialExpression*> TiledUvs;
	auto TiledUv = [&](const FTextureInput& T) -> UMaterialExpression*
	{
		if (UMaterialExpression** Found = TiledUvs.Find(T.Tiling))
		{
			return *Found;
		}
		UMaterialExpression* Tiling = Scalar(T.Tiling, T.DefaultTiling);
		if (T.bStretch)
		{
			const FString Stem = FString(T.Tiling).LeftChop(6);
			UMaterialExpressionAppendVector* Both = Cast<UMaterialExpressionAppendVector>(Make(UMaterialExpressionAppendVector::StaticClass(), -1200));
			Both->A.Connect(0, Multiply(Tiling, Switched(Stem + TEXT("StretchU"))));
			Both->B.Connect(0, Multiply(Tiling, Switched(Stem + TEXT("StretchV"))));
			Tiling = Both;
		}
		return TiledUvs.Add(T.Tiling, Multiply(Coord, Tiling));
	};
	for (const FTextureInput& T : Textures)
	{
		UMaterialExpressionTextureSampleParameter2D* E = Cast<UMaterialExpressionTextureSampleParameter2D>(Make(UMaterialExpressionTextureSampleParameter2D::StaticClass(), -800));
		E->ParameterName = T.Name;
		const bool bColor = FCString::Strcmp(T.Name, TEXT("Diffuse")) == 0;
		E->SamplerType = T.bNormal ? SAMPLERTYPE_Normal : bColor ? SAMPLERTYPE_Color : SAMPLERTYPE_Masks;
		// (one shared sampler: WebGPU has 16 a stage)
		E->SamplerSource = SSM_Wrap_WorldGroupSettings;
		E->Texture = LoadObject<UTexture>(nullptr, T.bNormal ? FlatNormal : bColor ? TEXT("/Engine/EngineResources/WhiteSquareTexture.WhiteSquareTexture") : FlatBlack);
		if (T.Tiling)
		{
			E->Coordinates.Connect(0, TiledUv(T));
		}
		Params.Add(T.Name, E);
	}
	for (const FColorInput& C : Colors)
	{
		UMaterialExpressionVectorParameter* E = Cast<UMaterialExpressionVectorParameter>(Make(UMaterialExpressionVectorParameter::StaticClass(), -1600));
		E->ParameterName = C.Name;
		E->DefaultValue = C.Default;
		Params.Add(C.Name, E);
	}
	for (const FScalarInput& S : Scalars)
	{
		Scalar(S.Name, S.Default);
	}
	// how much a surface turns away (the normal of the material, so after its node)
	UMaterialExpressionFresnel* Fresnel = Cast<UMaterialExpressionFresnel>(Make(UMaterialExpressionFresnel::StaticClass(), -800));
	Fresnel->Exponent = 1.f;
	if (!bJeans)
	{
		Fresnel->ExponentIn.Connect(0, Switched(TEXT("FuzzPower")));
	}
	Params.Add(TEXT("Facing"), Fresnel);
	auto Custom = [&](const FString& Text, const TCHAR* Description)
	{
		UMaterialExpressionCustom* E = Cast<UMaterialExpressionCustom>(Make(UMaterialExpressionCustom::StaticClass(), -300));
		E->Code = Text.Replace(TEXT("\r"), TEXT(""));
		E->Description = Description;
		E->OutputType = CMOT_Float3;
		E->Inputs.Reset();
		for (const TPair<FString, UMaterialExpression*>& P : Params)
		{
			if (UsesWord(Text, *P.Key))
			{
				FCustomInput& In = E->Inputs.AddDefaulted_GetRef();
				In.InputName = FName(P.Key);
				// (a mask with its alpha, output 5; the rest their first output)
				const UMaterialExpressionTextureSampleParameter2D* T = Cast<UMaterialExpressionTextureSampleParameter2D>(P.Value);
				In.Input.Connect(T && T->SamplerType == SAMPLERTYPE_Masks ? 5 : 0, P.Value);
			}
		}
		return E;
	};
	UMaterialExpressionCustom* Normal = Custom(NormalCode, TEXT("Normal"));
	UMaterialEditingLibrary::ConnectMaterialProperty(Normal, TEXT(""), MP_Normal);
	UMaterialExpressionCustom* Shade = Custom(ShadeCode, TEXT("Shade"));
	for (const TCHAR* Name : { TEXT("MetallicOut"), TEXT("RoughnessOut"), TEXT("SpecularOut"), TEXT("OcclusionOut") })
	{
		FCustomOutput& Out = Shade->AdditionalOutputs.AddDefaulted_GetRef();
		Out.OutputName = Name;
		Out.OutputType = CMOT_Float1;
	}
	Shade->RebuildOutputs();
	const TPair<const TCHAR*, EMaterialProperty> Outs[] = { { TEXT("return"), MP_BaseColor }, { TEXT("MetallicOut"), MP_Metallic }, { TEXT("RoughnessOut"), MP_Roughness }, { TEXT("SpecularOut"), MP_Specular }, { TEXT("OcclusionOut"), MP_AmbientOcclusion } };
	for (const TPair<const TCHAR*, EMaterialProperty>& Out : Outs)
	{
		if (!UMaterialEditingLibrary::ConnectMaterialProperty(Shade, Out.Key, Out.Value))
		{
			Errors.Add(FString::Printf(TEXT("%s: cannot connect %s"), *PackagePath, Out.Key));
		}
	}
	UMaterialEditingLibrary::RecompileMaterial(M);
	MwhEditor::SaveAsset(M);
	return M;
}

namespace
{
	using MwhLegacyFabric::FContext;

	/** Epic's instance, read by name with the master's defaults */
	struct FEpic
	{
		UMaterialInterface* Material;
		bool On(const TCHAR* Name) const
		{
			bool b = false;
			FGuid Id;
			return Material->GetStaticSwitchParameterValue(FHashedMaterialParameterInfo(FName(Name)), b, Id) && b;
		}
		float Value(const TCHAR* Name, float Default) const
		{
			float V = Default;
			return Material->GetScalarParameterValue(FHashedMaterialParameterInfo(FName(Name)), V) ? V : Default;
		}
		/** The number as cycle 7 read it: the garment's own instance's, or the master's (not a parent's between them) */
		float Own(const TCHAR* Name, float Default) const
		{
			const UMaterialInstance* MI = Cast<UMaterialInstance>(Material);
			const FScalarParameterValue* V = MI ? MI->ScalarParameterValues.FindByPredicate([Name](const FScalarParameterValue& S) { return S.ParameterInfo.Name == FName(Name); }) : nullptr;
			return V ? V->ParameterValue : Default;
		}
		UTexture2D* Texture(const TCHAR* Name) const
		{
			UTexture* T = nullptr;
			return Material->GetTextureParameterValue(FHashedMaterialParameterInfo(FName(Name)), T) ? Cast<UTexture2D>(T) : nullptr;
		}
		/** Whether the garment's own instance names the texture (not a parent, not the master's default): the only ones cycle 7 drew */
		bool Names(const TCHAR* Name) const
		{
			const UMaterialInstance* MI = Cast<UMaterialInstance>(Material);
			return MI && MI->TextureParameterValues.ContainsByPredicate([Name](const FTextureParameterValue& V) { return V.ParameterInfo.Name == FName(Name) && V.ParameterValue; });
		}
		FLinearColor Color(const TCHAR* Name, const FLinearColor& Default) const
		{
			FLinearColor V = Default;
			return Material->GetVectorParameterValue(FHashedMaterialParameterInfo(FName(Name)), V) ? V : Default;
		}
	};

	bool IsPlaceholder(const UTexture2D* T)
	{
		// (a white square, a black mask: nothing to draw)
		return !T || T->GetName().Contains(TEXT("WhiteSquare")) || T->GetName().Contains(TEXT("black_mask"));
	}

	bool ReadLinear(UTexture2D* T, FImage& Out, int32 Size, FContext& Context)
	{
		FImage Image;
		if (!T || !T->Source.GetMipImage(Image, 0))
		{
			Context.Errors.Add(TEXT("cannot read the source of ") + GetNameSafe(T));
			return false;
		}
		Image.CopyTo(Out, ERawImageFormat::RGBA32F, EGammaSpace::Linear);
		if (T->AdjustBrightness != 1.f || T->AdjustBrightnessCurve != 1.f)
		{
			// (the texture's own brightness settings, which the engine applies when it builds it: the Sweater's lint is twice as light as its source. AdjustColorsOld in TextureCompressorModule.cpp)
			for (FLinearColor& P : Out.AsRGBA32F())
			{
				const float V = FMath::Max3(P.R, P.G, P.B), Now = V > 0.f ? FMath::Clamp(FMath::Pow(V * T->AdjustBrightness, T->AdjustBrightnessCurve), 0.f, 1.f) / V : 0.f;
				P = FLinearColor(P.R * Now, P.G * Now, P.B * Now, P.A);
			}
			Context.Lines.Add(FString::Printf(TEXT("  %s: brightness %.2f, curve %.2f"), *T->GetName(), T->AdjustBrightness, T->AdjustBrightnessCurve));
		}
		const int32 W = Size > 0 ? FMath::Min(Size, Out.SizeX) : Out.SizeX, H = Size > 0 ? FMath::Min(Size, Out.SizeY) : Out.SizeY;
		if (W != Out.SizeX || H != Out.SizeY)
		{
			FImage Small;
			Out.ResizeTo(Small, W, H, ERawImageFormat::RGBA32F, EGammaSpace::Linear);
			Out = MoveTemp(Small);
		}
		return true;
	}

	/** Writes a texture of ours from linear pixels (0 to 1): a mask (BC1, BC3 when its alpha is used). MipsLike: its smaller mips are made as that texture's
	 *  (Epic blurs those of its knits and denims: without that a fine weave draws ribs from afar) */
	UTexture2D* WriteMask(const FString& Path, const FImage& Linear, FContext& Context, const UTexture2D* MipsLike = nullptr)
	{
		FImage Bytes;
		Linear.CopyTo(Bytes, ERawImageFormat::BGRA8, EGammaSpace::Linear);
		UTexture2D* T = LoadObject<UTexture2D>(nullptr, *FullObjectPath(Path));
		if (!T)
		{
			T = Cast<UTexture2D>(MwhEditor::CreateAsset(UTexture2D::StaticClass(), Path));
		}
		T->Modify();
		T->PreEditChange(nullptr);
		T->Source.Init(Bytes);
		T->SRGB = false;
		T->CompressionSettings = TC_Masks;
		T->LODGroup = TEXTUREGROUP_World;
		T->MipGenSettings = MipsLike ? MipsLike->MipGenSettings : TEnumAsByte<TextureMipGenSettings>(TMGS_FromTextureGroup);
		T->NeverStream = true;
		T->PostEditChange();
		if (!MwhEditor::SaveAsset(T))
		{
			Context.Errors.Add(TEXT("cannot save ") + Path);
		}
		Context.Lines.Add(FString::Printf(TEXT("  texture %s %lldx%lld"), *FPaths::GetBaseFilename(Path), int64(Linear.SizeX), int64(Linear.SizeY)));
		return T;
	}

	UTexture2D* SharedAsset(const FString& Name, FContext& Context, FString& Path)
	{
		Path = Context.SharedFolder / Name;
		if (Context.UsedShared.Contains(Name))
		{
			return LoadObject<UTexture2D>(nullptr, *FullObjectPath(Path));
		}
		Context.UsedShared.Add(Name);
		return nullptr;
	}

	/** The size of a tiled texture: the Sweater's knit repeats only 16 to 22 times over the garment and is seen as close as the garment's own map (the leather of shoes, 1 to 4 times, looks the same at the usual size) */
	int32 SizeFor(float Tiling, const FContext& Context)
	{
		return Tiling >= 8.f && Tiling <= 32.f ? Context.TileSize * 2 : Context.TileSize;
	}

	/** (a tile of another size than the usual one has a name of its own: a finely tiled garment may use the same texture) */
	FString SizeSuffix(int32 Size, const FContext& Context)
	{
		return Size == Context.TileSize ? FString() : FString::Printf(TEXT("_%d"), Size);
	}

	/** A tiled variation: R its red as Epic's shader reads it (linear), G its colour against its own average (one part in Context.ColorScale; a knit's ridges are more than twice as light as its average), B its red as stored (what cycle 7 read).
	 *  Color: DetailTex_Color, which Epic divides by its smallest mip */
	UTexture2D* Variation(UTexture2D* Tone, UTexture2D* Color, int32 Size, FContext& Context)
	{
		const bool bColor = !IsPlaceholder(Color);
		if (!Tone && !bColor)
		{
			return nullptr;
		}
		FString Path;
		const FString Name = TEXT("TV_") + (Tone ? Tone->GetName() : FString(TEXT("flat"))) + (bColor ? TEXT("_") + Color->GetName() : FString()) + SizeSuffix(Size, Context);
		if (UTexture2D* Done = SharedAsset(Name, Context, Path))
		{
			return Done;
		}
		FImage T, C;
		if (Tone && !ReadLinear(Tone, T, Size, Context))
		{
			return nullptr;
		}
		if (bColor && !ReadLinear(Color, C, Size, Context))
		{
			return nullptr;
		}
		const FImage& Largest = !Tone || (bColor && C.SizeX > T.SizeX) ? C : T;
		const int32 W = Largest.SizeX, H = Largest.SizeY;
		auto Fit = [W, H](FImage& I)
		{
			if (I.SizeX > 0 && (I.SizeX != W || I.SizeY != H))
			{
				FImage R;
				I.ResizeTo(R, W, H, ERawImageFormat::RGBA32F, EGammaSpace::Linear);
				I = MoveTemp(R);
			}
		};
		Fit(T);
		Fit(C);
		FImage Out(W, H, 1, ERawImageFormat::RGBA32F, EGammaSpace::Linear);
		TArrayView64<FLinearColor> O = Out.AsRGBA32F();
		double Mean = 0.0;
		auto Lum = [](const FLinearColor& P) { return 0.3f * P.R + 0.59f * P.G + 0.11f * P.B; };
		if (bColor)
		{
			for (const FLinearColor& P : C.AsRGBA32F())
			{
				Mean += Lum(P);
			}
			Mean /= FMath::Max<int64>(O.Num(), 1);
		}
		float Scale = 2.f;
		if (bColor && Mean > 1e-4)
		{
			float Peak = 0.f;
			for (const FLinearColor& P : C.AsRGBA32F())
			{
				Peak = FMath::Max(Peak, float(Lum(P) / Mean));
			}
			Scale = FMath::Clamp(Peak, 1.f, 8.f);
		}
		Context.ColorScale.Add(Name, Scale);
		for (int64 I = 0; I < O.Num(); ++I)
		{
			const float V = Tone ? FMath::Clamp(T.AsRGBA32F()[I].R, 0.f, 1.f) : 0.5f;
			const float Ratio = bColor && Mean > 1e-4 ? float(Lum(C.AsRGBA32F()[I]) / Mean) : 1.f;
			const float Stored = !Tone || !Tone->SRGB ? V : (V <= 0.0031308f ? 12.92f * V : 1.055f * FMath::Pow(V, 1.f / 2.4f) - 0.055f);
			O[I] = FLinearColor(V, FMath::Clamp(Ratio / Scale, 0.f, 1.f), Stored, 1.f);
		}
		Context.Lines.Add(FString::Printf(TEXT("  %s: tone %s %s, scale %.2f, colour %s"), *Name, *GetNameSafe(Tone), Tone && Tone->SRGB ? TEXT("sRGB") : TEXT("linear"), Scale, bColor ? *Color->GetName() : TEXT("-")));
		return WriteMask(Path, Out, Context, Tone ? Tone : Color);
	}

	/** The pilling's normal (x, y as stored) and its lint (alpha) in one texture. Lint that colours is drawn at Epic's size: at half of it a fibre one pixel wide is half as light and no longer shows */
	UTexture2D* Pilling(UTexture2D* Normal, UTexture2D* Lint, int32 Size, FContext& Context)
	{
		FString Path;
		const FString Name = TEXT("TP_") + Normal->GetName() + (Lint ? TEXT("_") + Lint->GetName() : FString()) + SizeSuffix(Size, Context);
		if (UTexture2D* Done = SharedAsset(Name, Context, Path))
		{
			return Done;
		}
		FImage N, L;
		if (!ReadLinear(Normal, N, Size, Context) || (Lint && !ReadLinear(Lint, L, Size, Context)))
		{
			return nullptr;
		}
		if (Lint && (L.SizeX != N.SizeX || L.SizeY != N.SizeY))
		{
			FImage R;
			FImage& Small = L.SizeX > N.SizeX ? N : L;
			const FImage& Large = L.SizeX > N.SizeX ? L : N;
			Small.ResizeTo(R, Large.SizeX, Large.SizeY, ERawImageFormat::RGBA32F, EGammaSpace::Linear);
			Small = MoveTemp(R);
		}
		for (int64 I = 0; I < N.AsRGBA32F().Num(); ++I)
		{
			FLinearColor& P = N.AsRGBA32F()[I];
			P = FLinearColor(P.R, Normal->bFlipGreenChannel ? 1.f - P.G : P.G, 0.f, Lint ? L.AsRGBA32F()[I].R : 0.f);
		}
		return WriteMask(Path, N, Context, Normal);
	}

	/** A copy of one of Epic's textures: a normal map (bNormal) or a mask */
	UTexture2D* CopyOf(UTexture2D* Source, const FString& Folder, bool bNormal, int32 Size, FContext& Context)
	{
		if (!Source)
		{
			return nullptr;
		}
		const FString Name = TEXT("T_") + Source->GetName() + (Folder == Context.SharedFolder ? SizeSuffix(Size, Context) : FString()), Path = Folder / Name;
		if (Folder == Context.SharedFolder)
		{
			Context.UsedShared.Add(Name);
		}
		UTexture2D* T = LoadObject<UTexture2D>(nullptr, *FullObjectPath(Path));
		if (!T)
		{
			T = Cast<UTexture2D>(UEditorAssetLibrary::DuplicateAsset(Source->GetOutermost()->GetName(), Path));
		}
		if (!T)
		{
			Context.Errors.Add(TEXT("cannot copy ") + Source->GetPathName());
			return nullptr;
		}
		if (T->MaxTextureSize != Size || T->CompressionSettings != (bNormal ? TC_Normalmap : TC_Masks) || T->MipGenSettings != Source->MipGenSettings)
		{
			T->Modify();
			T->PreEditChange(nullptr);
			T->MaxTextureSize = Size;
			T->NeverStream = true;
			T->VirtualTextureStreaming = false;
			T->MipGenSettings = Source->MipGenSettings;
			T->SRGB = false;
			T->CompressionSettings = bNormal ? TC_Normalmap : TC_Masks;
			T->LODGroup = bNormal ? TEXTUREGROUP_WorldNormalMap : TEXTUREGROUP_World;
			T->PostEditChange();
			MwhEditor::SaveAsset(T);
			Context.Lines.Add(FString::Printf(TEXT("  texture %s %dx%d (source %lldx%lld)"), *Name, T->GetSizeX(), T->GetSizeY(), int64(Source->Source.GetSizeX()), int64(Source->Source.GetSizeY())));
		}
		return T;
	}

	/** Takes everything an earlier run of LegacyLook wrote out of an instance, so that the result is the same whatever it was: what stays is the bake's (RunLegacyGarments: the
	 *  garment's own maps, the colours, Roughness and DiffuseAmount) */
	void ForgetLastRun(UMaterialInstanceConstant* MI, const FContext& Context)
	{
		MI->ScalarParameterValues.RemoveAll([](const FScalarParameterValue& V) { return V.ParameterInfo.Name != TEXT("Roughness") && V.ParameterInfo.Name != TEXT("DiffuseAmount"); });
		MI->TextureParameterValues.RemoveAll([&Context](const FTextureParameterValue& V)
		{
			return !V.ParameterValue || V.ParameterInfo.Name == TEXT("Stitch") || FPaths::GetPath(V.ParameterValue->GetOutermost()->GetName()) == Context.SharedFolder;
		});
	}

	/** The garment's own mask or occlusion map (Name in our material, EpicName in Epic's), stored with a gamma where Epic's is: its painted wear and its roughness are read through that
	 *  curve, so a copy without it makes dark cloth lighter and leather dull. Cycle 7 read them raw: <Name>Srgb lets its look undo it */
	void SetGamma(UMaterialInstanceConstant* MI, const TCHAR* Name, UTexture2D* Epic, FContext& Context)
	{
		UTexture* Bound = nullptr;
		MI->GetTextureParameterValue(FHashedMaterialParameterInfo(FName(Name)), Bound);
		UTexture2D* T = Cast<UTexture2D>(Bound);
		if (Epic && !IsPlaceholder(Epic) && (!T || T->GetName() != TEXT("T_") + Epic->GetName()))
		{
			// (the men's Slacks name no mask of their own: Epic's then draws the master's default one, whose wear is not black)
			T = CopyOf(Epic, Context.SharedFolder, false, Context.TileSize, Context);
			UMaterialEditingLibrary::SetMaterialInstanceTextureParameterValue(MI, FName(Name), T);
		}
		const bool bOurs = T && Epic && T->GetName() == TEXT("T_") + Epic->GetName(), bSrgb = bOurs && Epic->SRGB;
		if (bOurs && T->SRGB != bSrgb)
		{
			T->Modify();
			T->PreEditChange(nullptr);
			T->CompressionSettings = bSrgb ? TC_Default : TC_Masks;
			T->SRGB = bSrgb;
			T->PostEditChange();
			if (!MwhEditor::SaveAsset(T))
			{
				Context.Errors.Add(TEXT("cannot save ") + T->GetPathName());
			}
		}
		Context.Lines.Add(FString::Printf(TEXT("  %s %s %s"), Name, *GetNameSafe(T), bSrgb ? TEXT("sRGB") : bOurs ? TEXT("linear") : TEXT("(not a copy of Epic's)")));
		UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue(MI, FName(FString(Name) + TEXT("Srgb")), bSrgb ? 1.f : 0.f);
	}

	/** The size of a garment's own map: 2048, and Context.LargeMapSize where Epic's draws its weave or its slubs in it, which 2048 loses (measured beside Epic's; the other garments' maps show the same at 2048) */
	void SetMapSize(UMaterialInstanceConstant* MI, const TCHAR* Name, UTexture2D* Epic, FContext& Context)
	{
		const TCHAR* const Fine[] = { TEXT("btm_shorts_N"), TEXT("btm_slacks_Mask") };
		UTexture* Bound = nullptr;
		MI->GetTextureParameterValue(FHashedMaterialParameterInfo(FName(Name)), Bound);
		UTexture2D* T = Cast<UTexture2D>(Bound);
		if (!T || !Epic || T->GetName() != TEXT("T_") + Epic->GetName() || FPaths::GetPath(T->GetOutermost()->GetName()) == Context.SharedFolder)
		{
			return;
		}
		bool bFine = false;
		for (const TCHAR* F : Fine)
		{
			bFine |= Epic->GetName() == F;
		}
		const int32 Size = bFine ? Context.LargeMapSize : 2048;
		if (T->MaxTextureSize != Size)
		{
			T->Modify();
			T->PreEditChange(nullptr);
			T->MaxTextureSize = Size;
			T->PostEditChange();
			if (!MwhEditor::SaveAsset(T))
			{
				Context.Errors.Add(TEXT("cannot save ") + T->GetPathName());
			}
			Context.Lines.Add(FString::Printf(TEXT("  %s %s now %d (Epic's %lld)"), Name, *T->GetName(), Size, int64(Epic->Source.GetSizeX())));
		}
	}
}

void MwhLegacyFabric::SetFabric(UMaterialInstanceConstant* MI, UMaterialInterface* EpicMaterial, const FString& GarmentFolder, FContext& Context)
{
	const FEpic E{ EpicMaterial };
	auto Set = [&](const FString& Name, float V) { UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue(MI, FName(Name), V); };
	auto Bind = [&](const FString& Name, UTexture2D* T) { if (T) { UMaterialEditingLibrary::SetMaterialInstanceTextureParameterValue(MI, FName(Name), T); } return T != nullptr; };
	ForgetLastRun(MI, Context);
	const bool bB = E.On(TEXT("MaterialB option"));
	Set(TEXT("UseB"), bB ? 1.f : 0.f);
	Set(TEXT("UseC"), E.On(TEXT("DoMaterialC")) ? 1.f : 0.f);
	SetGamma(MI, TEXT("Mask"), E.Texture(TEXT("Masks")), Context);
	SetGamma(MI, TEXT("AO"), E.Texture(TEXT("AO")), Context);
	SetMapSize(MI, TEXT("NormalMap"), E.Texture(TEXT("normalmap")), Context);
	SetMapSize(MI, TEXT("Mask"), E.Texture(TEXT("Masks")), Context);
	// the stitch texture: Color 2 on a thread, where the garment has one of its own (the master's default is black)
	UTexture2D* Stitch = E.Texture(TEXT("CustomStitch"));
	const bool bStitch = !IsPlaceholder(Stitch);
	if (bStitch)
	{
		FImage S;
		const FString Path = GarmentFolder / TEXT("TS_") + Stitch->GetName();
		if (ReadLinear(Stitch, S, Context.StitchSize, Context))
		{
			for (FLinearColor& P : S.AsRGBA32F())
			{
				P = FLinearColor(P.R, P.R, P.R, 1.f);
			}
			Context.Lines.Add(FString::Printf(TEXT("  %s source %lldx%lld"), *Stitch->GetName(), int64(Stitch->Source.GetSizeX()), int64(Stitch->Source.GetSizeY())));
			Bind(TEXT("Stitch"), WriteMask(Path, S, Context));
		}
	}
	Set(TEXT("UseStitch"), bStitch ? 1.f : 0.f);
	const bool bFromStitch = E.On(TEXT("CustomStitchtx_diffuse_color_2"));
	Set(TEXT("Color2Alpha"), bFromStitch ? 0.f : 1.f);
	Set(TEXT("Color2FromStitch"), bFromStitch ? 1.f : 0.f);
	Set(TEXT("StitchNormalStrength"), E.Value(TEXT("normal_CustomStitch_strength"), 0.f));
	Set(TEXT("NormalStrength"), E.Value(TEXT("normal_strength"), 1.f));
	Set(TEXT("NormalStrengthWas"), E.Own(TEXT("normal_strength"), 1.f));
	Set(TEXT("BUseAColor"), E.On(TEXT("B_UseAColor")) ? 1.f : 0.f);
	Set(TEXT("BWhichColor"), E.Value(TEXT("B_useAcolor_1or2"), 0.f));
	const bool bFuzz = E.On(TEXT("DoFuzz"));
	Set(TEXT("Fuzz"), bFuzz ? E.Value(TEXT("A_FuzzAmount"), 1.f) : 0.f);
	Set(TEXT("B_Fuzz"), bFuzz ? E.Value(TEXT("B_FuzzAmount"), 1.f) : 0.f);
	Set(TEXT("FuzzExp"), E.Value(TEXT("FuzzExp"), 0.9f));
	Set(TEXT("FuzzExpWas"), E.Own(TEXT("FuzzExp"), 0.9f));
	Set(TEXT("FuzzPower"), E.Value(TEXT("FuzzPower"), 1.f));
	// the two layers: Use* what cycle 7 drew (only textures the garment's own instance names), Add* what Epic draws (its parents' and the master's default textures too).
	// Both are always written: the master's default of Use* is 1, for the garments made against cycle 7's master
	for (const bool bLayerB : { false, true })
	{
		const FString P = bLayerB ? TEXT("B_") : TEXT("");
		auto Name = [&P](const TCHAR* N) { return P + N; };
		const bool bLayer = !bLayerB || bB;
		UTexture2D* DetailNormal = E.Texture(*Name(TEXT("detailTex_normal")));
		const int32 DetailSize = SizeFor(E.Value(*Name(TEXT("DetailTex_UVTtiling")), 90.f), Context);
		const bool bNormal = bLayer && E.On(*Name(TEXT("DoDetailNormal"))) && DetailNormal && Bind(Name(TEXT("DetailNormal")), CopyOf(DetailNormal, Context.SharedFolder, true, DetailSize, Context));
		Set(Name(TEXT("AddDetailNormal")), bNormal ? 1.f : 0.f);
		Set(Name(TEXT("UseDetailNormal")), bNormal && E.Names(*Name(TEXT("detailTex_normal"))) ? 1.f : 0.f);
		const bool bSculpt = E.On(*Name(TEXT("DoSculptDetail")));
		const bool bVaries = bLayer && E.On(*Name(TEXT("DoDetailVariation")));
		UTexture2D* Tone = E.Texture(*Name(TEXT("DetailTex_Variation")));
		// (Epic draws it whatever DoDetailColor says: that switch only feeds an overlay)
		UTexture2D* Color = E.Texture(*Name(TEXT("DetailTex_Color")));
		const bool bColor = bLayer && !IsPlaceholder(Color);
		const bool bTone = bLayer && !bSculpt && Tone != nullptr;
		if (bTone || bColor)
		{
			UTexture2D* Varied = Variation(bTone ? Tone : nullptr, Color, DetailSize, Context);
			Bind(Name(TEXT("DetailVariation")), Varied);
			const float* Scale = Varied ? Context.ColorScale.Find(Varied->GetName()) : nullptr;
			Set(Name(TEXT("DetailColorScale")), Scale ? *Scale : 2.f);
		}
		Set(Name(TEXT("AddDetailVariation")), bVaries ? 1.f : 0.f);
		Set(Name(TEXT("UseDetailVariation")), bVaries && !bSculpt && E.Names(*Name(TEXT("DetailTex_Variation"))) ? 1.f : 0.f);
		Set(Name(TEXT("UseSculptDetail")), bSculpt ? 1.f : 0.f);
		Set(Name(TEXT("UseDetailColor")), bColor ? 1.f : 0.f);
		Set(Name(TEXT("ColorMult")), E.Value(*Name(TEXT("detailColor_txMult")), 0.f));
		const bool bMacro = bLayer && E.On(*Name(TEXT("DoMacroVariation"))) && Bind(Name(TEXT("MacroVariation")), Variation(E.Texture(*Name(TEXT("MacroTex_Variation"))), nullptr, Context.TileSize, Context));
		Set(Name(TEXT("AddMacro")), bMacro ? 1.f : 0.f);
		Set(Name(TEXT("UseMacro")), bMacro && E.Names(*Name(TEXT("MacroTex_Variation"))) ? 1.f : 0.f);
		Set(Name(TEXT("DetailTiling")), E.Value(*Name(TEXT("DetailTex_UVTtiling")), 90.f));
		Set(Name(TEXT("DetailStretchU")), E.Value(*Name(TEXT("DetailTex_U_distort")), 1.f));
		Set(Name(TEXT("DetailStretchV")), E.Value(*Name(TEXT("DetailTex_V_distort")), 1.f));
		Set(Name(TEXT("DetailNormalStrength")), E.Value(*Name(TEXT("DetailTex_NormalStrength")), 0.7f));
		Set(Name(TEXT("DetailVariationStrength")), E.Value(*Name(TEXT("DetailTex_VariationStrength")), 0.3f));
		Set(Name(TEXT("MacroTiling")), E.Value(*Name(TEXT("MacroTex_UvTiling")), 2.f));
		Set(Name(TEXT("MacroStrength")), E.Value(*Name(TEXT("MacroTexStrength")), 0.1f));
		Set(Name(TEXT("WearStrength")), E.On(*Name(TEXT("DoPaintedWear"))) ? E.Value(*Name(TEXT("WearMaskStrength")), 0.f) : 0.f);
		Set(Name(TEXT("VariationExpLow")), E.Value(*Name(TEXT("VariationExpLow")), 2.f));
		Set(Name(TEXT("VariationExpHigh")), E.Value(*Name(TEXT("VariationExpHigh")), 0.5f));
		Set(Name(TEXT("VariationBlend")), E.Value(*Name(TEXT("VariationBlendOverlayAmount")), 1.f));
		Set(Name(TEXT("RoughnessMult")), E.Value(*Name(TEXT("RoughnessMap_MultValue")), 1.f));
		// Epic stretches the highlight of shirts, shorts and leggings along the thread (GGX with alpha (1 + a) and alpha (1 - a)), in a mesh pass of its own that draws the garment once more.
		// Ours is a round one with the same peak: alpha sqrt(1 - a^2), alpha being the roughness squared
		const float Aniso = E.On(*Name(TEXT("DoAnisotropic"))) ? FMath::Clamp(FMath::Abs(E.Value(*Name(TEXT("Anisotropy")), 0.f)), 0.f, 0.95f) : 0.f;
		Set(Name(TEXT("AnisoGloss")), FMath::Pow(1.f - Aniso * Aniso, 0.25f));
		const float SpecLow = E.Value(*Name(TEXT("SpecLow")), 0.25f);
		Set(Name(TEXT("SpecLow")), SpecLow);
		Set(Name(TEXT("SpecSpread")), bSculpt || bTone ? E.Value(*Name(TEXT("specHigh")), 0.5f) - SpecLow : 0.f);
		Set(Name(TEXT("Metallic")), E.Value(*Name(TEXT("Metallic")), 0.f));
	}
	// the pilling and the wrinkles (a normal of a hundredth, the T-shirts', is not worth a texture; the leggings' lint, tiled 3 times, never shows)
	const bool bPill = E.On(TEXT("DoPill"));
	const float PillNormal = bPill ? E.Value(TEXT("pilling_normal_strength"), 0.01f) : 0.f, PillColor = bPill ? E.Value(TEXT("pilling_diffuse_strength"), 0.f) : 0.f;
	UTexture2D* PillMap = E.Texture(TEXT("Pill_n_map"));
	const bool bPills = PillMap && (PillNormal > 0.02f || PillColor > 0.f) && Bind(TEXT("Pilling"), Pilling(PillMap, PillColor > 0.f ? E.Texture(TEXT("Pilling_A")) : nullptr, PillColor >= 1.f && E.Value(TEXT("pilling_UV_tiling"), 5.f) >= 4.f ? Context.TileSize * 2 : Context.TileSize, Context));
	Set(TEXT("PillNormalStrength"), bPills ? PillNormal : 0.f);
	Set(TEXT("PillColorStrength"), bPills ? PillColor : 0.f);
	Set(TEXT("PillTiling"), E.Value(TEXT("pilling_UV_tiling"), 5.f));
	Set(TEXT("PillNotOnB"), E.On(TEXT("B_substractMatBfromPiling ")) ? 1.f : 0.f);
	const bool bWrinkles = E.On(TEXT("DoWrinkles")) && Bind(TEXT("WrinkleNormal"), CopyOf(E.Texture(TEXT("Wrinkle_normal")), Context.SharedFolder, true, Context.TileSize, Context));
	Set(TEXT("WrinkleStrength"), bWrinkles ? E.Value(TEXT("wrinkle_normal_strength"), 0.2f) : 0.f);
	Set(TEXT("WrinkleTiling"), E.Value(TEXT("wrinkle_UV_tiling"), 5.f));
	// material C
	const bool bPearl = E.On(TEXT("C_UsePearlyColor"));
	Set(TEXT("CMetalness"), E.Value(TEXT("c_metalness value"), 0.8f));
	Set(TEXT("CRoughness"), E.Value(TEXT("C_roughness value"), 0.2f));
	Set(TEXT("CSpecular"), E.Value(TEXT("C_specular value"), 0.35f));
	Set(TEXT("CUseRoughnessMap"), E.On(TEXT("C- use roughness map")) ? 1.f : 0.f);
	Set(TEXT("CUseMetalMap"), E.On(TEXT("C- use metallic map")) ? 1.f : 0.f);
	Set(TEXT("CUseAColor"), E.On(TEXT("C_UseAColor")) ? 1.f : 0.f);
	Set(TEXT("CPearl"), bPearl ? E.Value(TEXT("C_pearlyCol"), 0.2f) : 0.f);
	Set(TEXT("COcclusion"), E.Value(TEXT("C_AOMultAmount"), 0.f));
}

void MwhLegacyFabric::SetJeans(UMaterialInstanceConstant* MI, UMaterialInterface* EpicMaterial, const FString& GarmentFolder, FContext& Context)
{
	const FEpic E{ EpicMaterial };
	auto Set = [&](const TCHAR* Name, const TCHAR* Epic, float Default) { UMaterialEditingLibrary::SetMaterialInstanceScalarParameterValue(MI, Name, E.Value(Epic, Default)); };
	auto Bind = [&](const TCHAR* Name, UTexture2D* T) { if (T) { UMaterialEditingLibrary::SetMaterialInstanceTextureParameterValue(MI, Name, T); } };
	auto Color = [&](const TCHAR* Name, const TCHAR* Epic) { UMaterialEditingLibrary::SetMaterialInstanceVectorParameterValue(MI, Name, E.Color(Epic, FLinearColor::White)); };
	// (two channels of a texture as red and green)
	auto Pair = [&](const TCHAR* Path, bool bAlphaFirst) -> UTexture2D*
	{
		UTexture2D* Source = LoadObject<UTexture2D>(nullptr, *FullObjectPath(Path));
		FString Dest;
		if (UTexture2D* Done = SharedAsset(TEXT("TM_") + FPaths::GetBaseFilename(Path), Context, Dest))
		{
			return Done;
		}
		FImage I;
		if (!ReadLinear(Source, I, Context.TileSize, Context))
		{
			return nullptr;
		}
		for (FLinearColor& P : I.AsRGBA32F())
		{
			P = FLinearColor(bAlphaFirst ? P.A : P.R, P.G, 0.f, 1.f);
		}
		return WriteMask(Dest, I, Context, Source);
	};
	ForgetLastRun(MI, Context);
	SetGamma(MI, TEXT("Mask"), E.Texture(TEXT("Mask")), Context);
	SetGamma(MI, TEXT("AO"), E.Texture(TEXT("AO")), Context);
	Bind(TEXT("Weave"), Pair(TEXT("/Game/MetaHumans/Common/Materials/Textures/Clothing/Micros/micro_jeans_tile_M"), true));
	Bind(TEXT("FuzzMask"), Pair(TEXT("/Game/MetaHumans/Common/Materials/Jeans/btm_jeans_nrm_fuzz_M"), false));
	Bind(TEXT("DetailDiffuse"), Variation(E.Texture(TEXT("detail_diffuse")), nullptr, Context.TileSize, Context));
	Bind(TEXT("WeaveNormal"), CopyOf(E.Texture(TEXT("tileable_weave_2")), Context.SharedFolder, true, Context.TileSize, Context));
	Bind(TEXT("FuzzNormal"), CopyOf(E.Texture(TEXT("tileable_fuzz_n")), Context.SharedFolder, true, Context.TileSize, Context));
	UTexture2D* Fold = E.Texture(TEXT("memory_fold_n"));
	const bool bTiledFold = Fold && Fold->GetName().Contains(TEXT("tileable"));
	Bind(TEXT("FoldNormal"), CopyOf(Fold, bTiledFold ? Context.SharedFolder : GarmentFolder, true, Context.TileSize, Context));
	Set(TEXT("WeaveTiling"), TEXT("tileable_weave_scale_uv"), 500.f);
	Set(TEXT("FoldTiling"), TEXT("memoryfold_n_repeat_uvs"), 1.f);
	Set(TEXT("FuzzTiling"), TEXT("fuzz_n_scale_uv"), 10.f);
	Set(TEXT("DetailTiling"), TEXT("detail_UV_tiling"), 7.f);
	Set(TEXT("NormalGain"), TEXT("normal gain"), 0.76f);
	Set(TEXT("LeatherNormalGain"), TEXT("leather normal gain"), 0.5f);
	Set(TEXT("FoldFlatness"), TEXT("memoryfold_n_flatten"), 0.7f);
	Set(TEXT("WeaveFlatness"), TEXT("tileable_weave_n_flatten"), -2.f);
	Set(TEXT("FuzzFlatness"), TEXT("fuzz_n_flattnes"), -7.f);
	Set(TEXT("DiffusePower"), TEXT("Diffuse_power"), 1.05f);
	Set(TEXT("DiffuseMult"), TEXT("Diffuse_mult"), 2.2f);
	Set(TEXT("StitchMult"), TEXT("Diffuse_mult_stitch"), 5.f);
	Set(TEXT("LeatherPower"), TEXT("Leather Diffuse_power"), 1.f);
	Set(TEXT("LeatherMult"), TEXT("Leather Diffuse_mult"), 1.f);
	Set(TEXT("DetailStrength"), TEXT("detail_diffuse_strength"), 2.f);
	Set(TEXT("WeaveWhite"), TEXT("weave_white_d"), 0.25f);
	Set(TEXT("Lines"), TEXT("lines_d"), 2.f);
	Set(TEXT("SpecBasic"), TEXT("spec_basic_intensity"), 0.3f);
	Set(TEXT("RoughLow"), TEXT("detailRoughnessLow"), 0.9f);
	Set(TEXT("RoughHigh"), TEXT("detailRoughnessHi"), 2.f);
	Set(TEXT("MetalRoughness"), TEXT("metal roughness"), 0.3f);
	Set(TEXT("LeatherRoughness"), TEXT("Leather roughness"), 0.8f);
	Set(TEXT("ClothRoughMult"), TEXT("ClothRoughnessMapMultValue"), 1.3f);
	Set(TEXT("MetalRoughMult"), TEXT("MetalRoughnessMapMultValue"), 1.3f);
	Set(TEXT("LeatherRoughMult"), TEXT("LeatherRoughnessMapMultValue"), 0.85f);
	Set(TEXT("UseRoughMap"), TEXT("useRoughnessMap"), 0.8f);
	Set(TEXT("MetalMult"), TEXT("MetalMultValue"), 0.f);
	Color(TEXT("DivFabric"), TEXT("div_fabric"));
	Color(TEXT("MetalTint"), TEXT("Metal Tint"));
	Color(TEXT("LeatherTint"), TEXT("Leather Tint"));
}

int64 MwhLegacyFabric::PackedSize(UTexture2D* T, int64& OutRaw)
{
	OutRaw = 0;
	// (a commandlet has no texture built for itself: the one a cook would store is asked for)
	const ITargetPlatform* Platform = GetTargetPlatformManagerRef().GetRunningTargetPlatform();
	T->BeginCacheForCookedPlatformData(Platform);
	for (const double End = FPlatformTime::Seconds() + 60.0; !T->IsCachedCookedPlatformDataLoaded(Platform) && FPlatformTime::Seconds() < End;)
	{
		FAssetCompilingManager::Get().ProcessAsyncTasks();
		FPlatformProcess::Sleep(0.005f);
	}
	FTexturePlatformData* Data = nullptr;
	for (const TPair<FString, FTexturePlatformData*>& Cooked : *T->GetCookedPlatformData())
	{
		Data = Cooked.Value ? Cooked.Value : Data;
	}
	if (!Data || Data->Mips.IsEmpty())
	{
		return -1;
	}
	if (!Data->TryInlineMipData(0, T->GetPathName()))
	{
		return -2;
	}
	int64 Packed = 0;
	for (FTexture2DMipMap& Mip : Data->Mips)
	{
		const int64 Bytes = Mip.BulkData.GetBulkDataSize();
		if (const void* From = Bytes > 0 ? Mip.BulkData.LockReadOnly() : nullptr)
		{
			int64 Size = 0;
			FCompression::CompressMemoryBound(NAME_Oodle, Size, Bytes);
			TArray64<uint8> To;
			To.SetNumUninitialized(Size);
			OutRaw += Bytes;
			Packed += FCompression::CompressMemory(NAME_Oodle, To.GetData(), Size, From, Bytes) ? Size : Bytes;
			Mip.BulkData.Unlock();
		}
	}
	return Packed;
}
