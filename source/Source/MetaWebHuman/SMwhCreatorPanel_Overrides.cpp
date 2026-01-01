// The Creator panel's Materials > Texture & Material Overrides: the visitor's own skin maps

#include "Engine/Texture2D.h"
#include "MwhFaceAppearance.h"
#include "MwhSkinMaps.h"
#include "SMwhCreatorPanelPrivate.h"

#define LOCTEXT_NAMESPACE "MwhCreatorPanel"

namespace MwhOverridesPanel
{
	/** A file's name as the row's button has room for it: its start and its end */
	static FString ShortName(const FString& Name)
	{
		constexpr int32 Most = 24;
		return Name.Len() <= Most ? Name : Name.Left(12) + TEXT("...") + Name.Right(9);
	}
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildMaterialsOverrides()
{
	// The Creator's tool is a details view of FMetaHumanCharacterTextureMaterialOverrides (SMetaHumanCharacterEditorTextureMaterialOverrideToolView): Texture
	// Overrides (the switch, the face's maps, the body's), Material Overrides (the switch, the materials, Inherit UI Parameters and Source Textures) and Viewport
	// (Show Teeth). Its lists take a map's kind and an asset; here every kind has its row, and the asset is a picture file
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	Box->AddSlot().AutoHeight()[FoldHeader(LOCTEXT("TextureOverrides", "Texture Overrides"), false)];
	Box->AddSlot().AutoHeight()
		[
			Toggle(LOCTEXT("EnableTextureOverrides", "Enable Texture Overrides"), [](FMwhFaceLook& L) -> bool& { return L.SkinSettings.TextureMaterialOverrides.bEnableTextureOverrides; })
		];
	Box->AddSlot().AutoHeight()[Hint(LOCTEXT("OwnMapsHint", "PNG or JPEG pictures, square, 256 to 4096 pixels a side."))];
	// (why the last file was not taken)
	Box->AddSlot().AutoHeight()
		[
			SNew(SBox).Padding(FMargin(2.f, 0.f, 2.f, 6.f))
			.Visibility_Lambda([this]() { return Controller.IsValid() && !Controller->GetSkinMapMessage().IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed; })
			[
				SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::Warning))
				.Text_Lambda([this]() { return Controller.IsValid() ? FText::FromString(Controller->GetSkinMapMessage()) : FText::GetEmpty(); })
			]
		];
	Box->AddSlot().AutoHeight()[FoldHeader(LOCTEXT("OwnMapsFace", "Face"), true)];
	for (int32 Map = 0; Map < MwhSkinMaps::FirstBodyMap; ++Map)
	{
		Box->AddSlot().AutoHeight()[OwnMapRow(Map)];
	}
	Box->AddSlot().AutoHeight()[FoldHeader(LOCTEXT("OwnMapsBody", "Body"), true)];
	for (int32 Map = MwhSkinMaps::FirstBodyMap; Map < MwhSkinMaps::Num; ++Map)
	{
		Box->AddSlot().AutoHeight()[OwnMapRow(Map)];
	}

	Box->AddSlot().AutoHeight()[FoldHeader(LOCTEXT("MaterialOverrides", "Material Overrides"), false)];
	for (const FText& Label : { LOCTEXT("EnableMaterialOverrides", "Enable Material Overrides"), LOCTEXT("InheritUIParameters", "Inherit UI Parameters and Source Textures") })
	{
		Box->AddSlot().AutoHeight()[ResetRow(SNew(SMwhCheck).Label(Label).Tip(RowTip(Label)).Checked(false).Enabled(false), nullptr, nullptr)];
	}

	Box->AddSlot().AutoHeight()[FoldHeader(LOCTEXT("OverridesViewport", "Viewport"), false)];
	Box->AddSlot().AutoHeight()
		[
			Check(LOCTEXT("OverridesShowTeeth", "Show Teeth"), [this]() { return Controller.IsValid() && Controller->IsOverrideTeeth(); },
				[this]() { if (Controller.IsValid()) { Controller->SetOverrideTeeth(!Controller->IsOverrideTeeth()); } }, FText::GetEmpty(),
				[this]() { return Controller.IsValid() && Controller->IsOverrideTeeth(); })
		];
	return Box;
}

TSharedRef<SWidget> SMwhCreatorPanel::OwnMapRow(int32 Map) const
{
	auto Overrides = [this]() -> const FMwhTextureMaterialOverrides*
	{
		const AMwhLiveFace* Face = LiveFace();
		return Face ? &Face->GetLook().SkinSettings.TextureMaterialOverrides : nullptr;
	};
	auto IsOn = [Overrides]() { const FMwhTextureMaterialOverrides* O = Overrides(); return O && O->bEnableTextureOverrides; };
	auto Own = [Overrides, Map]() -> const FMwhSkinMapOverride* { const FMwhTextureMaterialOverrides* O = Overrides(); return O ? MwhSkinMaps::Of(*O, Map) : nullptr; };
	auto UnderWay = [this, Map]() { return Controller.IsValid() && Controller->IsSkinMapUnderWay(Map); };
	auto Text = [this, Own, UnderWay, Map]()
	{
		if (UnderWay())
		{
			return LOCTEXT("OwnMapReading", "Reading...");
		}
		const FMwhSkinMapOverride* O = Own();
		if (!O)
		{
			return LOCTEXT("OwnMapNone", "Choose File");
		}
		const AMwhLiveFace* Face = LiveFace();
		const UMwhFaceAppearance* Appearance = Face ? Face->GetAppearance() : nullptr;
		return Appearance && Appearance->IsOwnMapDamaged(Map) ? LOCTEXT("OwnMapDamaged", "Cannot be read") : FText::FromString(MwhOverridesPanel::ShortName(O->File));
	};
	const FText Tip = FText::FromString(MwhSkinMaps::Get(Map).Tip);
	auto TipNow = [this, IsOn, Own, Map]()
	{
		if (!IsOn())
		{
			return LOCTEXT("OwnMapOffTip", "Turn on Enable Texture Overrides first.");
		}
		const FMwhSkinMapOverride* O = Own();
		if (!O)
		{
			return LOCTEXT("OwnMapNoneTip", "Click to choose a picture file for this map.");
		}
		const AMwhLiveFace* Face = LiveFace();
		const UMwhFaceAppearance* Appearance = Face ? Face->GetAppearance() : nullptr;
		const UTexture2D* Texture = Appearance && Appearance->GetOwnMaps().IsValidIndex(Map) ? Appearance->GetOwnMaps()[Map].Get() : nullptr;
		const FText Name = FText::FromString(O->File);
		return Texture ? FText::Format(LOCTEXT("OwnMapTip", "{0}, shown with {1} x {1} pixels. Click to choose another file; the arrow takes it off."), Name,
				FText::FromString(FString::FromInt(Texture->GetSizeX())))
			: FText::Format(LOCTEXT("OwnMapWaitTip", "{0}. Click to choose another file; the arrow takes it off."), Name);
	};
	return PropertyRow(FText::FromString(MwhSkinMaps::Get(Map).Label),
		SNew(SMwhButton)
		.Text_Lambda(Text)
		.TipNow_Lambda(TipNow)
		.Enabled_Lambda([IsOn, UnderWay]() { return IsOn() && !UnderWay(); })
		.OnClicked_Lambda([this, Map]() { if (Controller.IsValid()) { Controller->PickSkinMap(Map); } }),
		[IsOn, Own]() { return IsOn() && Own() != nullptr; },
		[this, Map]() { if (Controller.IsValid()) { Controller->ClearSkinMap(Map); } }, Tip);
}

#undef LOCTEXT_NAMESPACE
