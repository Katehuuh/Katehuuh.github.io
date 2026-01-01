#include "MwhBodyAppearance.h"

#include "Components/SkeletalMeshComponent.h"
#include "Dom/JsonObject.h"
#include "Engine/StreamableManager.h"
#include "Engine/Texture2D.h"
#include "HAL/FileManager.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhSkinMaps.h"
#include "MwhSkinSynthesis.h"
#include "MwhUtil.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhBodyAppearance, Log, All);

namespace
{
	FStreamableManager& BodyAppearanceStreamable()
	{
		static FStreamableManager Manager;
		return Manager;
	}

	/** Checks: the skin in one flat green, without its underwear print, so that a picture's test finds the skin that shows through a garment (Tools/garments/through_gate.py) */
	TAutoConsoleVariable<bool> CVarToneWithTexture(TEXT("mwh.Skin.ToneWithTexture"), true,
		TEXT("The Skin Tone past its middle: the body's and the chest's contrast changes to the other half's with that half's skin texture, when it is in; 0: at once, before the "
			"texture (before)"));

	TAutoConsoleVariable<int32> CVarSkinKey(TEXT("mwh.Debug.SkinKey"), 0, TEXT("1: the body's skin in flat green, without the underwear's print (a check of what shows through garments)"));

	FSoftObjectPath AssetPath(const FString& Package)
	{
		return FSoftObjectPath(Package + TEXT(".") + FPaths::GetBaseFilename(Package));
	}

	// The textures MwhBodyData -Mode=Copy put in /Game (by tone half, by surface map)
	const TCHAR* BodyTextures = TEXT("/Game/MetaWebHuman/BodyTextures");
}

UMwhBodyAppearance::UMwhBodyAppearance()
{
	PrimaryComponentTick.bCanEverTick = false;
}

int32 UMwhBodyAppearance::SurfaceId(int32 BodyTextureIndex)
{
	static const int32 Ids[9] = { 5, 18, 23, 12, 13, 15, 35, 11, 21 };
	return Ids[FMath::Clamp(BodyTextureIndex, 0, 8)];
}

bool UMwhBodyAppearance::Init(USkeletalMeshComponent* InBody, UMaterialInterface* Parent, const UMwhSkinModel* InSkinModel,
	const FMwhSkinProperties& InSkin, FString& OutError)
{
	Body = InBody;
	SkinModel = const_cast<UMwhSkinModel*>(InSkinModel);
	if (!Body || !Parent)
	{
		OutError = TEXT("no body mesh or no body material");
		return false;
	}
	Mid = UMaterialInstanceDynamic::Create(Parent, this, TEXT("MID_MwhBodySkin"));
	ShownTone = 0;
	bOwnColorShown = false;
	for (int32 Slot = 0; Slot < Body->GetNumMaterials(); ++Slot)
	{
		Body->SetMaterial(Slot, Mid);
	}
	bInitialized = true;
	Apply(InSkin, /*bForce*/ true);
	return true;
}

void UMwhBodyAppearance::Apply(const FMwhSkinProperties& InSkin, bool bForce)
{
	if (!bInitialized)
	{
		Skin = InSkin;
		return;
	}
	const bool bTextures = bForce || ToneHalf(Skin.U) != ToneHalf(InSkin.U) || Skin.BodyTextureIndex != InSkin.BodyTextureIndex
		|| Skin.UnderwearStyle != InSkin.UnderwearStyle;
	const bool bParameters = bForce || !FMwhSkinProperties::StaticStruct()->CompareScriptStruct(&Skin, &InSkin, PPF_None);
	Skin = InSkin;
	if (bParameters)
	{
		ApplyParameters();
	}
	if (bTextures)
	{
		ApplyTextures();
	}
}

float UMwhBodyAppearance::GainU(float U, int32 ShownHalf)
{
	if (ShownHalf == 0 || ShownHalf == ToneHalf(U) || !CVarToneWithTexture.GetValueOnGameThread())
	{
		return U;
	}
	return ShownHalf == 1 ? 0.4999f : 0.5f;
}

void UMwhBodyAppearance::ApplyTone()
{
	// the tone (the Creator's body texture utility: bias = tone^2.2 * 256, gain from U)
	if (SkinModel)
	{
		const FVector3f Bias = MwhSkinSynthesis::BodyBias(MwhSkinSynthesis::ToneColor(*SkinModel, Skin.U, Skin.V));
		const FVector3f Gain = MwhSkinSynthesis::BodyGain(GainU(Skin.U, ShownTone));
		Mid->SetScalarParameterValue(TEXT("rbias"), Bias.X);
		Mid->SetScalarParameterValue(TEXT("gbias"), Bias.Y);
		Mid->SetScalarParameterValue(TEXT("bbias"), Bias.Z);
		Mid->SetScalarParameterValue(TEXT("rgain"), Gain.X);
		Mid->SetScalarParameterValue(TEXT("ggain"), Gain.Y);
		Mid->SetScalarParameterValue(TEXT("bgain"), Gain.Z);
	}
	const bool bKey = CVarSkinKey.GetValueOnGameThread() != 0;
	if (bKey)
	{
		for (const TCHAR* Name : { TEXT("rbias"), TEXT("bbias"), TEXT("rgain"), TEXT("ggain"), TEXT("bgain") })
		{
			Mid->SetScalarParameterValue(Name, 0.f);
		}
		Mid->SetScalarParameterValue(TEXT("gbias"), 250.f);
	}
	bKeyShown = bKey;
}

void UMwhBodyAppearance::ApplyParameters()
{
	ApplyTone();
	const bool bKey = bKeyShown;
	// underwear and its micro mask (the skin's setting only: the Creator never changes it for clothing), roughness, no texture override
	// (a print on the skin: the top shows where the style has one, and the cloth's micro detail never)
	const bool bTop = Skin.bShowTopUnderwear && MwhUnderwear::HasTop(Skin.UnderwearStyle) && !bKey;
	Mid->SetScalarParameterValue(TEXT("Show Top Underwear"), bTop ? 1.f : 0.f);
	Mid->SetScalarParameterValue(TEXT("Micro MaskB Strength"), 0.f);
	Mid->SetScalarParameterValue(TEXT("Roughness UI Multiply"), Skin.Roughness);
	Mid->SetScalarParameterValue(TEXT("Use Texture Override"), bOwnColorShown ? 1.f : 0.f);
	// the face texture index's skin parameter overrides apply to the body too: reset to the material's, then the index's row
	if (SkinModel)
	{
		for (const FName& Name : SkinModel->OverrideParameterNames)
		{
			float Value = 0.f;
			if (Mid->Parent && Mid->Parent->GetScalarParameterValue(Name, Value))
			{
				Mid->SetScalarParameterValue(Name, Value);
			}
		}
		if (SkinModel->ParameterOverrides.IsValidIndex(Skin.FaceTextureIndex))
		{
			for (const TPair<FName, float>& Override : SkinModel->ParameterOverrides[Skin.FaceTextureIndex].Scalars)
			{
				Mid->SetScalarParameterValue(Override.Key, Override.Value);
			}
		}
	}
	// palms and nails
	Mid->SetScalarParameterValue(TEXT("Palm Lightness"), Skin.PalmLightness);
	Mid->SetScalarParameterValue(TEXT("Palm Tint"), Skin.PalmTint);
	Mid->SetScalarParameterValue(TEXT("Palm Cavity Darkness"), Skin.PalmCavityDarkness);
	Mid->SetVectorParameterValue(TEXT("Fingernail Tint Color"), Skin.FingernailTintColor);
	Mid->SetScalarParameterValue(TEXT("Fingernail Tint Intensity"), Skin.FingernailTintIntensity);
	Mid->SetScalarParameterValue(TEXT("Fingernail Metallic"), Skin.FingernailMetallic);
	Mid->SetScalarParameterValue(TEXT("Fingernail Roughness"), Skin.FingernailRoughness);
	Mid->SetVectorParameterValue(TEXT("Toenail Tint Color"), Skin.ToenailTintColor);
	Mid->SetScalarParameterValue(TEXT("Toenail Tint Intensity"), Skin.ToenailTintIntensity);
	Mid->SetScalarParameterValue(TEXT("Toenail Metallic"), Skin.ToenailMetallic);
	Mid->SetScalarParameterValue(TEXT("Toenail Roughness"), Skin.ToenailRoughness);
}

void UMwhBodyAppearance::ApplyTextures()
{
	const int32 Tone = ToneHalf(Skin.U);
	const int32 Surface = SurfaceId(Skin.BodyTextureIndex);
	const TCHAR* HemColor = MwhUnderwear::ColorAsset(Skin.UnderwearStyle);
	TArray<FSoftObjectPath> Paths = {
		AssetPath(FString::Printf(TEXT("%s/Tone/T_Skin_V%d_Body_BC"), BodyTextures, Tone)),
		AssetPath(FString::Printf(TEXT("%s/S%04d/T_Chr%04d_Body_N"), BodyTextures, Surface, Surface)),
		AssetPath(FString::Printf(TEXT("%s/S%04d/T_Chr%04d_Body_Ca"), BodyTextures, Surface, Surface)),
		// the print is flat (no folds, no weave): a flat normal and a flat colour (with the Creator's darker hems where the style has
		// them), its mask the style's
		FSoftObjectPath(MwhUnderwear::FlatNormalAsset()),
		FSoftObjectPath(MwhUnderwear::MaskAsset(Skin.UnderwearStyle)) };
	const bool bHemColor = HemColor != nullptr;
	if (bHemColor)
	{
		Paths.Add(FSoftObjectPath(HemColor));
	}
	static const TCHAR* Parameters[] = { TEXT("Basecolor"), TEXT("Normal"), TEXT("Cavity"), TEXT("Underwear_Body_Normal"), TEXT("Underwear_Mask"),
		TEXT("Underwear_Body_BaseColor") };
	WithTextures(Paths, [this, bHemColor, Tone](const TArray<UObject*>& Loaded)
		{
			for (int32 Index = 0; Index < Loaded.Num() && Index < UE_ARRAY_COUNT(Parameters); ++Index)
			{
				if (UTexture* Texture = Cast<UTexture>(Loaded[Index]))
				{
					Mid->SetTextureParameterValue(Parameters[Index], Texture);
				}
				else
				{
					UE_LOGF(LogMwhBodyAppearance, Warning, "MWH body texture %ls is not in this build", Parameters[Index]);
				}
			}
			// (the skin's texture is this half's now: the gain goes with it, in the same frame)
			if (Tone != ShownTone && Loaded.IsValidIndex(0) && Cast<UTexture>(Loaded[0]))
			{
				ShownTone = Tone;
				ApplyTone();
			}
			UTexture* Print = MwhUnderwear::PrintColorTexture();
			if (Print && (!bHemColor || !Loaded.IsValidIndex(5) || !Cast<UTexture>(Loaded[5])))
			{
				Mid->SetTextureParameterValue(TEXT("Underwear_Body_BaseColor"), Print);
			}
			CharacterTextures.Reset();
			for (UObject* Object : Loaded)
			{
				CharacterTextures.Add(Object);
			}
			// the visitor's own maps over them
			for (int32 Map = MwhSkinMaps::FirstBodyMap; Map < OwnMaps.Num(); ++Map)
			{
				if (OwnMaps[Map] && MwhSkinMaps::Get(Map).bOnBody)
				{
					Mid->SetTextureParameterValue(FName(MwhSkinMaps::Get(Map).Parameter), OwnMaps[Map]);
				}
			}
			// (only now: the character's own texture may have had to load again, and until then the visitor's stays, without the tone over it)
			bOwnColorShown = OwnMaps.IsValidIndex(MwhSkinMaps::BodyColor) && OwnMaps[MwhSkinMaps::BodyColor] != nullptr;
			Mid->SetScalarParameterValue(TEXT("Use Texture Override"), bOwnColorShown ? 1.f : 0.f);
			UE_LOGF(LogMwhBodyAppearance, Display, "UE_RUN MWH_BODY_TEXTURES tone=%d surface=%d", ToneHalf(Skin.U), SurfaceId(Skin.BodyTextureIndex));
		});
}

UTexture2D* UMwhBodyAppearance::GetNormalMap() const
{
	UTexture* Value = nullptr;
	return Mid && Mid->GetTextureParameterValue(FName(TEXT("Normal")), Value) ? Cast<UTexture2D>(Value) : nullptr;
}

void UMwhBodyAppearance::SetOwnMaps(const TArray<TObjectPtr<UTexture2D>>& Maps, uint32 Serial)
{
	if (!bInitialized || !Mid || Serial == OwnMapsSerial)
	{
		return;
	}
	OwnMapsSerial = Serial;
	OwnMaps = Maps;
	ApplyParameters();
	ApplyTextures();
}

void UMwhBodyAppearance::ApplyDebug()
{
	if (bInitialized && Mid && bKeyShown != (CVarSkinKey.GetValueOnGameThread() != 0))
	{
		ApplyParameters();
	}
}

void UMwhBodyAppearance::SetClay(bool bClay)
{
	if (bInitialized && Mid)
	{
		Mid->SetScalarParameterValue(TEXT("ClayMaterial"), bClay ? 1.f : 0.f);
	}
}

void UMwhBodyAppearance::SetTopology(bool bOn)
{
	if (!bInitialized || !Mid || !Body || bTopology == bOn)
	{
		return;
	}
	if (bOn && !GrayBody)
	{
		UMaterialInterface* Parent = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/MetaWebHuman/Creator/Materials/M_GrayTexture_Body.M_GrayTexture_Body"));
		GrayBody = Parent ? UMaterialInstanceDynamic::Create(Parent, this, TEXT("MID_MwhBodyGray")) : nullptr;
		if (!GrayBody)
		{
			UE_LOGF(LogMwhBodyAppearance, Warning, "MWH topology: the grey body material is not in the content");
			return;
		}
	}
	bTopology = bOn;
	ApplyClothing();
	for (int32 Slot = 0; Slot < Body->GetNumMaterials(); ++Slot)
	{
		Body->SetMaterial(Slot, bOn ? GrayBody : Mid);
	}
	UE_LOGF(LogMwhBodyAppearance, Display, "UE_RUN MWH_TOPOLOGY body %d", bOn ? 1 : 0);
}

void UMwhBodyAppearance::SetClothing(UTexture* HiddenFaces, const FVector3f& HiddenFaceSettings)
{
	ClothingMap = HiddenFaces;
	ClothingSettings = HiddenFaceSettings;
	ApplyClothing();
}

void UMwhBodyAppearance::ApplyClothing()
{
	if (!bInitialized || !Mid)
	{
		return;
	}
	ApplyDebug();
	// (the Creator's preview: FMetaHumanCharacterBodyTextureUtils::SetMaterialHiddenFacesTexture, or the material's own no-op map when nothing is worn.
	// Its grey Topology body has the same hider function, MF_body_hider: without the map the covered skin came through the garments in that preview)
	for (UMaterialInstanceDynamic* Skinned : { Mid.Get(), GrayBody.Get() })
	{
		if (!Skinned)
		{
			continue;
		}
		UTexture* Value = ClothingMap;
		if (!Value && Skinned->Parent)
		{
			Skinned->Parent->GetTextureParameterValue(FName(TEXT("HideMaskTexture")), Value);
		}
		Skinned->SetTextureParameterValue(TEXT("HideMaskTexture"), Value);
		if (ClothingMap)
		{
			Skinned->SetScalarParameterValue(TEXT("HideMaskMaxCullValue"), ClothingSettings.X);
			Skinned->SetScalarParameterValue(TEXT("HideMaskMinKeepValue"), ClothingSettings.Y);
			Skinned->SetScalarParameterValue(TEXT("HideMaskMaxShrinkDistance"), ClothingSettings.Z);
		}
	}
}

void UMwhBodyAppearance::WithTextures(const TArray<FSoftObjectPath>& Paths, TFunction<void(const TArray<UObject*>&)> Then)
{
	TArray<UObject*> Objects;
	const bool bAll = MwhUtil::ResolveAll(Paths, Objects);
	// a newer request: the older one must not apply when it lands, nor when it has landed in this frame and its callback still waits
	if (TexturesLoad.IsValid())
	{
		TexturesLoad->CancelHandle();
	}
	TexturesLoad.Reset();
	if (bAll)
	{
		Then(Objects);
		return;
	}
	TWeakObjectPtr<UMwhBodyAppearance> Weak(this);
	TSharedPtr<FStreamableHandle> Handle = BodyAppearanceStreamable().RequestAsyncLoad(Paths, FStreamableDelegate::CreateLambda([Weak, Paths, Then]()
		{
			UMwhBodyAppearance* Self = Weak.Get();
			if (!Self)
			{
				return;
			}
			Self->TexturesLoad.Reset();
			TArray<UObject*> Loaded;
			MwhUtil::ResolveAll(Paths, Loaded);
			Then(Loaded);
		}), FStreamableManager::AsyncLoadHighPriority);
	if (Handle.IsValid() && Handle->IsLoadingInProgress())
	{
		TexturesLoad = Handle;
	}
}

bool UMwhBodyAppearance::DumpParameters(const FString& File) const
{
	if (!Mid)
	{
		return false;
	}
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
		Vectors->SetStringField(P.ParameterInfo.Name.ToString(), FString::Printf(TEXT("%.6f,%.6f,%.6f,%.6f"), P.ParameterValue.R, P.ParameterValue.G,
			P.ParameterValue.B, P.ParameterValue.A));
	}
	TSharedRef<FJsonObject> Textures = MakeShared<FJsonObject>();
	for (const FTextureParameterValue& P : Mid->TextureParameterValues)
	{
		Textures->SetStringField(P.ParameterInfo.Name.ToString(), P.ParameterValue ? P.ParameterValue->GetName() : TEXT("None"));
	}
	M->SetObjectField(TEXT("scalar"), Scalars);
	M->SetObjectField(TEXT("vector"), Vectors);
	M->SetObjectField(TEXT("texture"), Textures);
	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetObjectField(TEXT("body_shader_shader"), M);
	FString Text;
	FJsonSerializer::Serialize(Root, TJsonWriterFactory<>::Create(&Text));
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(File), true);
	return FFileHelper::SaveStringToFile(Text, *File);
}
