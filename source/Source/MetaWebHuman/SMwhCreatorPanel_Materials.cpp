// The Creator panel's Materials tools: Skin (the face's and the body's, with Hands & Feet, Freckles and Accents), Eyes, Makeup, Teeth & Eyelashes

#include "Async/Async.h"
#include "Dom/JsonObject.h"
#include "Engine/Texture2D.h"
#include "HAL/PlatformTime.h"
#include "JsonObjectConverter.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhColorPicker.h"
#include "MwhFaceAppearance.h"
#include "MwhSkinSynthesis.h"
#include "SMwhCreatorPanelPrivate.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Widgets/Layout/SUniformGridPanel.h"

#define LOCTEXT_NAMESPACE "MwhCreatorPanel"

namespace
{
	/** A palette colour of the Creator's colour picker (SMetaHumanCharacterEditorColorPalettePicker): a 30 x 30 square, 32 x 32 under the pointer,
	 *  framed in the engine's selected blue while it is the pick */
	class SMwhSwatch : public SMwhClickable
	{
	public:
		SLATE_BEGIN_ARGS(SMwhSwatch) {}
			SLATE_ATTRIBUTE(FLinearColor, Color)
			SLATE_ATTRIBUTE(bool, Selected)
			SLATE_EVENT(FSimpleDelegate, OnClicked)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnClicked = InArgs._OnClicked;
			const TAttribute<FLinearColor> Color = InArgs._Color;
			const TAttribute<bool> Selected = InArgs._Selected;
			ChildSlot
				[
					SNew(SBox).WidthOverride(32.f).HeightOverride(32.f).HAlign(HAlign_Center).VAlign(VAlign_Center)
					[
						SNew(SBox)
						.WidthOverride_Lambda([this]() { return IsHovered() ? 32.f : 30.f; })
						.HeightOverride_Lambda([this]() { return IsHovered() ? 32.f : 30.f; })
						[
							SNew(SBorder).BorderImage(MwhUi::Rounded()).Padding(FMargin(2.f))
							.BorderBackgroundColor_Lambda([Selected]() { return FSlateColor(Selected.Get(false) ? MwhUi::Primary : FLinearColor::Transparent); })
							[
								SNew(SBorder).BorderImage(MwhUi::Rounded()).BorderBackgroundColor_Lambda([Color]() { FLinearColor C = Color.Get(FLinearColor::Gray); C.A = 1.f; return FSlateColor(C); })
							]
						]
					]
				];
		}
		};

	/** One of the Creator's 12 eye presets: its name and its settings (Tools/ui_assets.py makes the pictures, the commandlet's -Mode=EyePresets this file) */
	struct FEyePreset
	{
		FString Name;
		TSharedPtr<FJsonObject> Settings;
	};

	/** The eye presets, read from Content/MwhUi/EyePresets/presets.json on a worker (empty until they are in; a read that failed goes again 15 s later) */
	const TArray<FEyePreset>& EyePresets()
	{
		static TArray<FEyePreset> Loaded;
		static TFuture<FString> Pending;
		static bool bStarted = false;
		static bool bDone = false;
		static double RetryAt = 0.0;
		if (!bStarted && FPlatformTime::Seconds() >= RetryAt)
		{
			bStarted = true;
			const FString Path = FPaths::ProjectContentDir() / TEXT("MwhUi/EyePresets/presets.json");
			Pending = Async(EAsyncExecution::ThreadPool, [Path]()
				{
					FString Text;
					FFileHelper::LoadFileToString(Text, *Path);
					return Text;
				});
		}
		if (bStarted && !bDone && Pending.IsReady())
		{
			TSharedPtr<FJsonObject> Root;
			const FString Text = Pending.Get();
			if (FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) && Root.IsValid())
			{
				for (const TSharedPtr<FJsonValue>& Value : Root->GetArrayField(TEXT("presets")))
				{
					const TSharedPtr<FJsonObject>* Entry = nullptr;
					const TSharedPtr<FJsonObject>* Settings = nullptr;
					if (Value->TryGetObject(Entry) && (*Entry)->TryGetObjectField(TEXT("settings"), Settings))
					{
						Loaded.Add({ (*Entry)->GetStringField(TEXT("name")), *Settings });
					}
				}
			}
			bDone = !Loaded.IsEmpty();
			if (!bDone)
			{
				bStarted = false;
				RetryAt = FPlatformTime::Seconds() + 15.0;
			}
		}
		return Loaded;
	}

	/** The pictures of an enum's values, one per value, named as the value is (Content/MwhUi/<Folder>/<Value>) */
	TArray<FString> EnumImages(const UEnum* Enum, const TCHAR* Folder)
	{
		TArray<FString> Out;
		for (int32 Index = 0; Index < Enum->NumEnums() - 1; ++Index)
		{
			Out.Add(FString::Printf(TEXT("%s/%s"), Folder, *Enum->GetNameStringByIndex(Index)));
		}
		return Out;
	}

	/** After a pick of List[At]: the face textures before and after it in the list come ahead (the one on the way the visitor went first), so the next
	 *  step shows at once */
	void FetchNeighbours(const AMwhLiveFace* Face, const TArray<int32>& List, int32 At, bool bBackward)
	{
		if (UMwhFaceAppearance* Appearance = Face ? Face->GetAppearance() : nullptr; Appearance && List.Num() > 1 && List.IsValidIndex(At))
		{
			const int32 Before = List[(At + List.Num() - 1) % List.Num()];
			const int32 After = List[(At + 1) % List.Num()];
			Appearance->FetchAhead(bBackward ? TArray<int32>{ Before, After } : TArray<int32>{ After, Before });
		}
	}

	/** A look's foundation colour (sRGB values): the skin tone's where a swatch is the choice and its colour was never made (the default) */
	FLinearColor FoundationColor(const AMwhSculptPlayerController* Controller, FMwhFaceLook Look)
	{
		if (const UMwhSkinModel* Model = Controller ? Controller->GetSkinModel() : nullptr)
		{
			MwhSkinSynthesis::FollowSkinTone(*Model, nullptr, Look);
		}
		return Look.MakeupSettings.Foundation.Color;
	}
}

TSharedRef<SWidget> SMwhCreatorPanel::NoMakeupHint(TFunction<bool(const FMwhFaceLook&)> IsNone) const
{
	return SNew(SBox).Visibility_Lambda([this, IsNone]() { return IsNone(Look()) ? EVisibility::Visible : EVisibility::Collapsed; })
		[
			Hint(LOCTEXT("NoMakeupHint", "Pick a makeup above: the colors and sliders change the picture only when one is on."))
		];
}

void SMwhCreatorPanel::EditEyes(FMwhFaceLook& L, TFunctionRef<void(FMwhEyeProperties&)> Edit) const
{
	if (EyeSide != 2)
	{
		Edit(L.EyesSettings.EyeLeft);
	}
	if (EyeSide != 1)
	{
		Edit(L.EyesSettings.EyeRight);
	}
}

TSharedRef<SWidget> SMwhCreatorPanel::EyeSlider(const FText& Label, float Min, float Max, FEyeFloat Field, int32 Decimals, bool bNormalized, const FString& Section) const
{
	// (bNormalized: the Creator shows the value 0 to 1 over Min..Max, CreatePropertySpinBoxWidgetNormalized)
	FMwhEyeProperties DefaultEye;
	const float Range = FMath::Max(Max - Min, UE_KINDA_SMALL_NUMBER);
	auto ToShown = [bNormalized, Min, Range](float V) { return bNormalized ? (V - Min) / Range : V; };
	auto ToStored = [bNormalized, Min, Range](float V) { return bNormalized ? Min + FMath::Clamp(V, 0.f, 1.f) * Range : V; };
	return SNew(SMwhSlider).Label(Label).Tip(RowTip(Label, Section)).Min(bNormalized ? 0.f : Min).Max(bNormalized ? 1.f : Max).Decimals(bNormalized ? 2 : Decimals)
		.DefaultValue(TOptional<float>(ToShown(Field(DefaultEye))))
		.Value_Lambda([this, Field, ToShown]()
			{
				FMwhFaceLook L = Look();
				return ToShown(Field(EyeSide == 2 ? L.EyesSettings.EyeRight : L.EyesSettings.EyeLeft));
			})
		.OnBegin_Lambda([this, Step = EditStepName(Label, Section)]() { BeginEdit(Step); })
		.OnChanged_Lambda([this, Field, ToStored](float Value)
			{
				const float V = ToStored(Value);
				Change([this, &Field, V](FMwhFaceLook& L) { EditEyes(L, [&Field, V](FMwhEyeProperties& E) { Field(E) = V; }); });
			});
}

TSharedRef<SWidget> SMwhCreatorPanel::EyeColor(const FText& Label, FEyeColor Field) const
{
	// a colour row over the selected eye(s): it shows the left eye's (the right one's when Right is picked), and a change goes to the eyes the
	// Eyes switch names, as the sliders' do (Both: both eyes)
	FMwhEyeProperties DefaultEye;
	return ColorRow(Label,
		[this, Field]() { FMwhFaceLook L = Look(); return Field(EyeSide == 2 ? L.EyesSettings.EyeRight : L.EyesSettings.EyeLeft); },
		[this, Field](FMwhFaceLook& L, const FLinearColor& C) { EditEyes(L, [&Field, &C](FMwhEyeProperties& E) { Field(E) = C; }); },
		Field(DefaultEye));
}

void MwhCreatorPanel::PreloadEyePresets()
{
	EyePresets();
}

TArray<int32> SMwhCreatorPanel::FilteredTextures() const
{
	TArray<int32> Out;
	const UMwhSkinModel* Model = Controller.IsValid() ? Controller->GetSkinModel() : nullptr;
	if (!Model)
	{
		return Out;
	}
	const int32 Attributes = Model->AttributeNames.Num();
	for (int32 Index = 0; Index < Model->NumTextures; ++Index)
	{
		bool bKeep = Model->HasTextureSet.IsValidIndex(Index) && Model->HasTextureSet[Index];
		for (int32 A = 0; bTextureFilters && bKeep && A < Attributes && A < TextureFilters.Num(); ++A)
		{
			const int32 Value = Model->AttributeValues.IsValidIndex(A * Model->NumTextures + Index) ? Model->AttributeValues[A * Model->NumTextures + Index] : 0;
			bKeep = TextureFilters[A] < 0 || TextureFilters[A] == Value;
		}
		if (bKeep)
		{
			Out.Add(Index);
		}
	}
	return Out;
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildSkin()
{
	// The Creator's one Skin tool (SMetaHumanCharacterEditorSkinToolView), the face's skin and the body's: its Skin section (Skin Tone, Body Texture
	// Index, Use Texture Index Filters with the attribute drop-downs and Face Filter Index, Face Texture Index, Texture Position Offset, Roughness,
	// Show Top Underwear, the Hands & Feet sub-section), then Freckles and Accents
	const UMwhSkinModel* Model = Controller.IsValid() ? Controller->GetSkinModel() : nullptr;
	FMwhSkinProperties DefaultSkin;
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("SkinTitle", "Skin"))];
	// (the body's texture and its hands and feet need the body: its loading line while it comes)
	Box->AddSlot().AutoHeight()[BodyStatusLine()];
	Box->AddSlot().AutoHeight()
		[
			UVColorRow(LOCTEXT("SkinTone", "Skin Tone"), [this]() { return Controller.IsValid() ? Controller->GetToneSwatch() : nullptr; },
				[this]() { const FMwhFaceLook L = Look(); return FVector2f(L.SkinSettings.Skin.U, L.SkinSettings.Skin.V); },
				[this](FVector2f UV) { Change([UV](FMwhFaceLook& L) { L.SkinSettings.Skin.U = FMath::Clamp(UV.X, 0.f, 1.f); L.SkinSettings.Skin.V = FMath::Clamp(UV.Y, 0.f, 1.f); }); },
				TEXT("Skin Tone"), FVector2f(DefaultSkin.U, DefaultSkin.V), FVector2D(250.0, 150.0))
		];
	// (the Creator's spin box, 0 to 8: the property's UIMin and UIMax)
	Box->AddSlot().AutoHeight()
		[
			SNew(SMwhSlider).Label(LOCTEXT("BodyTextureIndex", "Body Texture Index")).Min(0.f).Max(8.f).Decimals(0)
			.DefaultValue(TOptional<float>(float(DefaultSkin.BodyTextureIndex))).Tip(RowTip(INVTEXT("Body Texture Index")))
			.Value_Lambda([this]() { return float(Look().SkinSettings.Skin.BodyTextureIndex); })
			.OnBegin_Lambda([this]() { BeginEdit(TEXT("Body Texture Index")); })
			.OnChanged_Lambda([this](float V) { const int32 Index = FMath::Clamp(FMath::RoundToInt32(V), 0, 8); Change([Index](FMwhFaceLook& L) { L.SkinSettings.Skin.BodyTextureIndex = Index; }); })
		];

	// The texture rows (CreateSkinToolViewSkinSection): the Use Texture Index Filters check box; while it is on, a drop-down per attribute ("---"
	// first: any value) and the Face Filter Index (the place in the filtered list); then the Face Texture Index, greyed while the filters are on.
	// Previous and Next step through the list (this port's)
	Box->AddSlot().AutoHeight()
		[
			Check(LOCTEXT("UseTextureIndexFilters", "Use Texture Index Filters"), [this]() { return bTextureFilters; }, [this]() { bTextureFilters = !bTextureFilters; },
				FText::GetEmpty(), [this]() { return bTextureFilters; })
		];
	auto FiltersShown = [this]() { return bTextureFilters ? EVisibility::Visible : EVisibility::Collapsed; };
	if (Model)
	{
		if (TextureFilters.Num() != Model->AttributeNames.Num())
		{
			TextureFilters.Init(-1, Model->AttributeNames.Num());
		}
		for (int32 A = 0; A < Model->AttributeValueNames.Num(); ++A)
		{
			TArray<FString> Parts;
			Model->AttributeValueNames[A].ParseIntoArray(Parts, TEXT("|"));
			TArray<FText> Items = { FText::FromString(TEXT("---")) };
			for (int32 P = 1; P < Parts.Num(); ++P)
			{
				Items.Add(FText::FromString(Parts[P]));
			}
			Box->AddSlot().AutoHeight()
				[
					SNew(SVerticalBox).Visibility_Lambda(FiltersShown)
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(SMwhTip).Tip(RowTip(INVTEXT("Texture Filter")))
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().FillWidth(0.3f).VAlign(VAlign_Center).Padding(14.f, 0.f, 4.f, 0.f)
							[
								SNew(STextBlock).Text(FText::FromString(Parts.IsEmpty() ? FString() : Parts[0])).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink))
							]
							+ SHorizontalBox::Slot().FillWidth(0.7f).Padding(4.f, 2.f, 26.f, 2.f)
							[
								SNew(SMwhCombo).Items(Items).MinWidth(100.f)
								.Selected_Lambda([this, A]() { return TextureFilters.IsValidIndex(A) ? TextureFilters[A] + 1 : 0; })
								.OnPicked_Lambda([this, A](int32 Item) { if (TextureFilters.IsValidIndex(A)) { TextureFilters[A] = Item - 1; } })
							]
						]
					]
					+ SVerticalBox::Slot().AutoHeight()[MwhUi::Separator()]
				];
		}
		Box->AddSlot().AutoHeight()
			[
				SNew(SMwhTip).Tip(RowTip(INVTEXT("Face Filter Index"))).Visibility_Lambda(FiltersShown)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(0.3f).VAlign(VAlign_Center).Padding(10.f, 0.f, 4.f, 0.f)
					[
						SNew(STextBlock).Text(LOCTEXT("FaceFilterIndex", "Face Filter Index")).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::Ink)).AutoWrapText(true)
					]
					+ SHorizontalBox::Slot().FillWidth(0.7f).Padding(4.f, 2.f, 26.f, 2.f)
					[
						// (0 to the last match, as SetEnableSkinFilter sets it at each filter; -1 while the face on is no match; greyed with no match. One match
						// alone keeps a range of 1: the engine's box divides by it)
						SNew(SMwhNumberBox).Width(150.f).Min(0.f).Decimals(0).Delta(1.f)
						.IsEnabled_Lambda([this]() { return !FilteredTextures().IsEmpty(); })
						.Max_Lambda([this]() { return float(FMath::Max(1, FilteredTextures().Num() - 1)); })
						.Value_Lambda([this]() { return float(FilteredTextures().Find(Look().SkinSettings.Skin.FaceTextureIndex)); })
						.OnBegin_Lambda([this]() { BeginEdit(TEXT("Face Texture")); })
						.OnChanged_Lambda([this](float V)
							{
								const TArray<int32> List = FilteredTextures();
								if (!List.IsEmpty())
								{
									const int32 At = FMath::Clamp(FMath::RoundToInt32(V), 0, List.Num() - 1);
									const int32 Index = List[At];
									const bool bBackward = Index < Look().SkinSettings.Skin.FaceTextureIndex;
									Change([Index](FMwhFaceLook& L) { L.SkinSettings.Skin.FaceTextureIndex = Index; });
									FetchNeighbours(LiveFace(), List, At, bBackward);
								}
							})
					]
				]
			];
	}
	// (the Creator's spin box over every face texture; a texture with no set in this build is passed over to the nearest one that has)
	Box->AddSlot().AutoHeight()
		[
			SNew(SMwhTip).Tip(RowTip(INVTEXT("Face Texture Index"))).Usable_Lambda([this]() { return !bTextureFilters; })
			[
				SNew(SMwhSlider).Label(LOCTEXT("FaceTextureIndex", "Face Texture Index")).Min(0.f).Max(float(FMath::Max(1, Model ? Model->NumTextures : 1) - 1)).Decimals(0)
				.DefaultValue(TOptional<float>(float(DefaultSkin.FaceTextureIndex)))
				.Value_Lambda([this]() { return float(Look().SkinSettings.Skin.FaceTextureIndex); })
				// (each control of the panel is a step of its own in the history: the face texture's box and buttons are one, "Face Texture")
				.OnBegin_Lambda([this]() { BeginEdit(TEXT("Face Texture")); })
				.OnChanged_Lambda([this](float V)
					{
						const TArray<int32> List = FilteredTextures();
						if (List.IsEmpty())
						{
							return;
						}
						const int32 Wanted = FMath::RoundToInt32(V);
						int32 Index = List[0];
						for (const int32 Candidate : List)
						{
							Index = FMath::Abs(Candidate - Wanted) < FMath::Abs(Index - Wanted) ? Candidate : Index;
						}
						const bool bBackward = Index < Look().SkinSettings.Skin.FaceTextureIndex;
						Change([Index](FMwhFaceLook& L) { L.SkinSettings.Skin.FaceTextureIndex = Index; });
						FetchNeighbours(LiveFace(), List, List.Find(Index), bBackward);
					})
			]
		];
	Box->AddSlot().AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1.f).Padding(2.f)
			[
				SNew(SMwhButton).Text(LOCTEXT("Prev", "Previous")).FontSize(9.f).OnClicked_Lambda([this]()
					{
						const TArray<int32> List = FilteredTextures();
						const int32 At = List.Find(Look().SkinSettings.Skin.FaceTextureIndex);
						if (!List.IsEmpty())
						{
							const int32 To = At <= 0 ? List.Num() - 1 : At - 1;
							const int32 Index = List[To];
							Change([Index](FMwhFaceLook& L) { L.SkinSettings.Skin.FaceTextureIndex = Index; }, TEXT("Face Texture"));
							FetchNeighbours(LiveFace(), List, To, /*bBackward*/ true);
						}
					})
			]
			+ SHorizontalBox::Slot().FillWidth(1.f).Padding(2.f)
			[
				SNew(SMwhButton).Text(LOCTEXT("Next", "Next")).FontSize(9.f).OnClicked_Lambda([this]()
					{
						const TArray<int32> List = FilteredTextures();
						const int32 At = List.Find(Look().SkinSettings.Skin.FaceTextureIndex);
						if (!List.IsEmpty())
						{
							const int32 To = (At + 1) % List.Num();
							const int32 Index = List[To];
							Change([Index](FMwhFaceLook& L) { L.SkinSettings.Skin.FaceTextureIndex = Index; }, TEXT("Face Texture"));
							FetchNeighbours(LiveFace(), List, To, /*bBackward*/ false);
						}
					})
			]
		];
	Box->AddSlot().AutoHeight().Padding(2.f, 2.f, 2.f, 2.f)
		[
			SNew(STextBlock).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
			.Text_Lambda([this]()
				{
					const int32 Index = Look().SkinSettings.Skin.FaceTextureIndex;
					const TArray<int32> List = FilteredTextures();
					const bool bLoading = Controller.IsValid() && Controller->IsSkinLoading();
					// (the 2k skin shows first; the 4k one follows, swapped in whole: its fetch is named here, and the 4K it is showing)
					const FString FourK = Controller.IsValid() ? Controller->GetSkin4kStatus() : FString();
					const bool b4kShown = Controller.IsValid() && Controller->IsSkin4kShown();
					return FText::Format(LOCTEXT("TextureLine", "Face texture {0}   ({1} of {2} shown){3}{4}"), FText::AsNumber(Index),
						FText::AsNumber(List.Find(Index) + 1), FText::AsNumber(List.Num()), bLoading ? LOCTEXT("Fetching", "   fetching...") : FText::GetEmpty(),
						!FourK.IsEmpty() ? FText::FromString(TEXT("   ") + FourK) : b4kShown ? LOCTEXT("Shown4k", "   4K") : FText::GetEmpty());
				})
		];
	// (Texture Position Offset, the face's HighFrequencyDelta: right after Face Texture Index, as it feeds the same synthesized texture)
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("TexturePositionOffset", "Texture Position Offset"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.FaceEvaluationSettings.HighFrequencyDelta; })];
	Box->AddSlot().AutoHeight()[SliderNormalized(LOCTEXT("Roughness", "Roughness"), 0.85f, 1.15f, [](FMwhFaceLook& L) -> float& { return L.SkinSettings.Skin.Roughness; })];
	{
		// this port's own (UX round): the underwear printed on the skin, one of its styles; the Creator has one underwear and Show Top Underwear
		TArray<FText> UnderwearLabels;
		for (int32 Index = 0; Index < MwhUnderwear::NumStyles; ++Index)
		{
			UnderwearLabels.Add(FText::FromString(MwhUnderwear::DisplayName(EMwhUnderwearStyle(Index))));
		}
		Box->AddSlot().AutoHeight()
			[
				ComboRow(LOCTEXT("UnderwearStyle", "Underwear"), UnderwearLabels, [this]() { return int32(Look().SkinSettings.Skin.UnderwearStyle); },
					[this](int32 Style)
					{
						Change([Style](FMwhFaceLook& L) { L.SkinSettings.Skin.UnderwearStyle = EMwhUnderwearStyle(Style); L.SkinSettings.Skin.bShowTopUnderwear = true; }, TEXT("Underwear"));
					},
					int32(DefaultSkin.UnderwearStyle))
			];
	}
	// (the Creator's check box, on by default: the styles with a top lose it, Briefs and Thong have none to lose)
	Box->AddSlot().AutoHeight()[Toggle(LOCTEXT("ShowTopUnderwear", "Show Top Underwear"), [](FMwhFaceLook& L) -> bool& { return L.SkinSettings.Skin.bShowTopUnderwear; })];
	AddHandsAndFeet(*Box);

	// Freckles (CreateSkinToolViewFrecklesSection): Density, Strength, Saturation, Tone Shift, then the masks
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("FrecklesTitle", "Freckles"))];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("Density", "Density"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.SkinSettings.Freckles.Density; })];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("Strength", "Strength"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.SkinSettings.Freckles.Strength; })];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("FSaturation", "Saturation"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.SkinSettings.Freckles.Saturation; }, 2, TEXT("Freckles"))];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("ToneShift", "Tone Shift"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.SkinSettings.Freckles.ToneShift; })];
	Box->AddSlot().AutoHeight()
		[
			TileChoice({ TEXT("Freckles/Freckles_000"), TEXT("Freckles/Freckles_001"), TEXT("Freckles/Freckles_002"), TEXT("Freckles/Freckles_003") },
				{ LOCTEXT("None", "None"), LOCTEXT("Type1", "Type 1"), LOCTEXT("Type2", "Type 2"), LOCTEXT("Type3", "Type 3") },
				[](const FMwhFaceLook& L) { return int32(L.SkinSettings.Freckles.Mask); },
				[](FMwhFaceLook& L, int32 V) { L.SkinSettings.Freckles.Mask = EMwhFrecklesMask(V); }, TEXT("Freckles"))
		];

	Box->AddSlot().AutoHeight()[Title(LOCTEXT("AccentsTitle", "Accents"))];
	{
		// the Creator's head with its regions to pick (hover lights a region, a click picks it)
		Box->AddSlot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 4.f)
			[
				SNew(SMwhAccentMap).Selected_Lambda([this]() { return AccentRegion; })
				.OnSelected_Lambda([this](int32 Region) { AccentRegion = Region; })
			];
		Box->AddSlot().AutoHeight().HAlign(HAlign_Center).Padding(0.f, 0.f, 0.f, 4.f)
			[
				SNew(STextBlock).Font(MwhUi::Font(9.f)).ColorAndOpacity(FSlateColor(MwhUi::AccentBlue))
				.Text_Lambda([this]() { return FText::FromString(FName::NameToDisplayString(FMwhAccentRegions::RegionName(AccentRegion), false)); })
			];
		Box->AddSlot().AutoHeight()[MwhUi::Separator()];
		const int32* Region = &AccentRegion;
		Box->AddSlot().AutoHeight()[Slider(LOCTEXT("Redness", "Redness"), 0.f, 1.f, [Region](FMwhFaceLook& L) -> float& { return L.SkinSettings.Accents.Region(*Region).Redness; })];
		Box->AddSlot().AutoHeight()[Slider(LOCTEXT("ASaturation", "Saturation"), 0.f, 1.f, [Region](FMwhFaceLook& L) -> float& { return L.SkinSettings.Accents.Region(*Region).Saturation; }, 2, TEXT("Accents"))];
		Box->AddSlot().AutoHeight()[Slider(LOCTEXT("Lightness", "Lightness"), 0.f, 1.f, [Region](FMwhFaceLook& L) -> float& { return L.SkinSettings.Accents.Region(*Region).Lightness; })];
	}

	// The Creator's last section of Skin (CreateTextureSourceSection: 2k, 4k or 8k for every map, then map by map). Here the face's maps come in 2K and 4K,
	// all of them at once: the same choice as the viewport's Rendering Quality menu has under Skin Textures
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("TextureSources", "Textures Sources"))];
	{
		TSharedRef<SHorizontalBox> Choices = SNew(SHorizontalBox);
		const TPair<FText, FText> Details[] = {
			{ LOCTEXT("TextureAuto", "Auto"), LOCTEXT("TextureAutoTip", "4K close to the face when this computer has the memory for it, otherwise 2K") },
			{ LOCTEXT("Texture2k", "2K"), LOCTEXT("Texture2kTip", "The smaller download, for a weaker graphics card") },
			{ LOCTEXT("Texture4k", "4K"), LOCTEXT("Texture4kTip", "Always 4K: about 49 MB for each face texture you pick") } };
		for (int32 Detail = 0; Detail < 3; ++Detail)
		{
			Choices->AddSlot().FillWidth(1.f).Padding(2.f)
				[
					SNew(SMwhButton).Text(Details[Detail].Key).Tip(Details[Detail].Value).FontSize(9.f)
					.Selected_Lambda([this, Detail]() { return Controller.IsValid() && Controller->GetSkinDetail() == Detail; })
					.OnClicked_Lambda([this, Detail]() { if (Controller.IsValid()) { Controller->SetSkinDetail(Detail); } })
				];
		}
		Box->AddSlot().AutoHeight().Padding(0.f, 2.f)[Choices];
		Box->AddSlot().AutoHeight().Padding(2.f, 2.f, 2.f, 6.f)
			[
				SNew(STextBlock).Font(MwhUi::Font(9.f)).AutoWrapText(true).ColorAndOpacity(FSlateColor(MwhUi::InkDim))
				.Text_Lambda([this, Cache = MakeShared<MwhUi::TCachedText<FString>>()]()
					{
						// (the 4K fetch while it runs, else what is on the face now)
						const FString Fetch = Controller.IsValid() ? Controller->GetSkin4kStatus() : FString();
						const bool b4k = Controller.IsValid() && Controller->IsSkin4kShown();
						return Cache->Get(!Fetch.IsEmpty() ? Fetch : FString(b4k ? TEXT("4") : TEXT("2")), [&Fetch, b4k]()
							{
								return !Fetch.IsEmpty() ? FText::FromString(Fetch)
									: b4k ? LOCTEXT("TextureShows4k", "The face shows its 4K maps.") : LOCTEXT("TextureShows2k", "The face shows its 2K maps.");
							});
					})
			];
	}
	return Box;
}

void SMwhCreatorPanel::AddHandsAndFeet(SVerticalBox& Box) const
{
	// The Skin section's Hands & Feet sub-section (one level down): Show Hands (greyed until the character is rigged, its tooltip says why), the
	// palms, the fingernails and the toenails, by the properties' display names
	using S = FMwhSkinProperties;
	auto Member = [](float S::* M) { return [M](S& Skin) -> float& { return Skin.*M; }; };
	auto SkinColor = [this](const FText& Label, FLinearColor S::* M) { return Color(Label, [M](FMwhFaceLook& L) -> FLinearColor& { return L.SkinSettings.Skin.*M; }); };
	Box.AddSlot().AutoHeight()[FoldHeader(LOCTEXT("HandsAndFeet", "Hands & Feet"), /*bSmall*/ true)];
	Box.AddSlot().AutoHeight()
		[
			ResetRow(
				SNew(SMwhCheck).Label(LOCTEXT("ShowHands", "Show Hands"))
				.Tip(RowTip(INVTEXT("Show Hands")))
				.Enabled_Lambda([this]() { return Controller.IsValid() && (Controller->IsShowHands() || Controller->CanShowHands()); })
				.Checked_Lambda([this]() { return Controller.IsValid() && Controller->IsShowHands(); })
				.OnClicked_Lambda([this]() { if (Controller.IsValid()) { Controller->SetShowHands(!Controller->IsShowHands()); } }),
				[this]() { return Controller.IsValid() && Controller->IsShowHands(); },
				[this]() { if (Controller.IsValid()) { Controller->SetShowHands(false); } })
		];
	Box.AddSlot().AutoHeight()[SkinSlider(LOCTEXT("PalmLightness", "Palm Lightness"), 0.f, 1.f, Member(&S::PalmLightness))];
	Box.AddSlot().AutoHeight()[SkinSlider(LOCTEXT("PalmTint", "Palm Tint"), 0.f, 1.f, Member(&S::PalmTint))];
	Box.AddSlot().AutoHeight()[SliderNormalized(LOCTEXT("PalmCavityDarkness", "Palm Cavity Darkness"), 0.f, 0.5f, [](FMwhFaceLook& L) -> float& { return L.SkinSettings.Skin.PalmCavityDarkness; })];
	Box.AddSlot().AutoHeight()[SkinColor(LOCTEXT("FingernailTintColor", "Fingernail Tint Color"), &S::FingernailTintColor)];
	Box.AddSlot().AutoHeight()[SkinSlider(LOCTEXT("FingernailTintIntensity", "Fingernail Tint Intensity"), 0.f, 1.f, Member(&S::FingernailTintIntensity))];
	Box.AddSlot().AutoHeight()[SkinSlider(LOCTEXT("FingernailMetallic", "Fingernail Metallic"), 0.f, 1.f, Member(&S::FingernailMetallic))];
	Box.AddSlot().AutoHeight()[SkinSlider(LOCTEXT("FingernailRoughness", "Fingernail Roughness"), 0.f, 1.f, Member(&S::FingernailRoughness))];
	Box.AddSlot().AutoHeight()[SkinColor(LOCTEXT("ToenailTintColor", "Toenail Tint Color"), &S::ToenailTintColor)];
	Box.AddSlot().AutoHeight()[SkinSlider(LOCTEXT("ToenailTintIntensity", "Toenail Tint Intensity"), 0.f, 1.f, Member(&S::ToenailTintIntensity))];
	Box.AddSlot().AutoHeight()[SkinSlider(LOCTEXT("ToenailMetallic", "Toenail Metallic"), 0.f, 1.f, Member(&S::ToenailMetallic))];
	Box.AddSlot().AutoHeight()[SkinSlider(LOCTEXT("ToenailRoughness", "Toenail Roughness"), 0.f, 1.f, Member(&S::ToenailRoughness))];
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildEyes()
{
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	// The Creator's Presets section first (SMetaHumanCharacterEditorEyesToolView::CreateEyesToolViewPresetsSection): its 12 pictures, a click
	// sets both eyes' settings whole ("Set Eyes Preset"), the tooltip is the preset's name
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("EyePresetsTitle", "Presets"))];
	{
		// (the Creator's tile view: the picture alone, a 128 px cell, the preset's name as the tooltip, nothing selected)
		TSharedRef<SWrapBox> Tiles = SNew(SWrapBox).UseAllottedSize(true).InnerSlotPadding(FVector2D(0.0, 0.0));
		for (int32 Index = 0; Index < 12; ++Index)
		{
			const FString Picture = FString::Printf(TEXT("EyePresets/Eye_%02d"), Index + 1);
			Tiles->AddSlot()
				[
					SNew(SMwhImageTile).Size(120.f).Image(Picture)
					// (the names come in with the presets' file, a moment after the panel)
					.Tip_Lambda([Index]()
						{
							const TArray<FEyePreset>& Presets = EyePresets();
							return Presets.IsValidIndex(Index) ? FText::FromString(Presets[Index].Name) : FText::Format(LOCTEXT("EyePresetN", "Eye Preset {0}"), Index + 1);
						})
					// (the Creator's tile view applies a preset on a double click; the browser build's page sends no double clicks, so
					// here a click applies it)
					.OnClicked_Lambda([this, Index]()
						{
							const TArray<FEyePreset>& Loaded = EyePresets();
							if (Loaded.IsValidIndex(Index))
							{
								const TSharedPtr<FJsonObject> Settings = Loaded[Index].Settings;
								Change([&Settings](FMwhFaceLook& L) { FJsonObjectConverter::JsonObjectToUStruct(Settings.ToSharedRef(), FMwhEyesSettings::StaticStruct(), &L.EyesSettings, 0, 0); },
									TEXT("Set Eyes Preset"));
							}
						})
				];
		}
		Box->AddSlot().AutoHeight().Padding(0.f, 0.f, 0.f, 4.f)[Tiles];
	}
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("EyesTitle", "Eyes"))];
	{
		Box->AddSlot().AutoHeight()
			[
				ButtonRow({ LOCTEXT("BothEyes", "Both"), LOCTEXT("LeftEye", "Left"), LOCTEXT("RightEye", "Right") },
					[this](int32 Side) { EyeSide = Side; }, [this](int32 Side) { return EyeSide == Side; })
			];
	}
	auto Iris = [](float FMwhEyeIrisProperties::* M) { return [M](FMwhEyeProperties& E) -> float& { return E.Iris.*M; }; };
	FMwhEyeProperties DefaultEye;
	// the iris colours on the Creator's iris colour picture (CreatePropertyUVColorPickerWidget, T_iris_color_picker): the selected eye's colour in the
	// block, a change to the eyes the switch names
	auto IrisColor = [this, &DefaultEye](const FText& Label, bool bPrimary)
	{
		return UVColorRow(Label, [this]() { return Controller.IsValid() ? Controller->GetIrisPicker() : nullptr; },
			[this, bPrimary]()
			{
				const FMwhFaceLook L = Look();
				const FMwhEyeIrisProperties& I = ShownEye(L).Iris;
				return bPrimary ? FVector2f(I.PrimaryColorU, I.PrimaryColorV) : FVector2f(I.SecondaryColorU, I.SecondaryColorV);
			},
			[this, bPrimary](FVector2f UV)
			{
				Change([this, UV, bPrimary](FMwhFaceLook& L)
					{
						EditEyes(L, [&UV, bPrimary](FMwhEyeProperties& E)
							{
								(bPrimary ? E.Iris.PrimaryColorU : E.Iris.SecondaryColorU) = FMath::Clamp(UV.X, 0.f, 1.f);
								(bPrimary ? E.Iris.PrimaryColorV : E.Iris.SecondaryColorV) = FMath::Clamp(UV.Y, 0.f, 1.f);
							});
					});
			},
			bPrimary ? TEXT("Iris Primary Colour") : TEXT("Iris Secondary Colour"),
			bPrimary ? FVector2f(DefaultEye.Iris.PrimaryColorU, DefaultEye.Iris.PrimaryColorV) : FVector2f(DefaultEye.Iris.SecondaryColorU, DefaultEye.Iris.SecondaryColorV),
			FVector2D(250.0, 90.0));
	};
	TArray<FText> Patterns;
	TArray<FString> IrisImages;
	for (int32 P = 1; P <= 9; ++P)
	{
		// (the names of EMetaHumanCharacterEyesIrisPattern's values: Iris 001 to Iris 009)
		Patterns.Add(FText::FromString(FString::Printf(TEXT("Iris %03d"), P)));
		IrisImages.Add(FString::Printf(TEXT("EyesIris/Iris_thumbnail_%03d"), P));
	}
	// The Creator's Iris section (CreateEyesToolViewIrisSection), in its order and by the properties' display names; its normalized spin boxes show
	// 0 to 1 over the property's range. (Color Blend Softness is a property the view does not show)
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("IrisTitle", "Iris"))];
	Box->AddSlot().AutoHeight()
		[
			TileChoice(IrisImages, Patterns, [this](const FMwhFaceLook& L) { return int32(ShownEye(L).Iris.IrisPattern); },
				[this](FMwhFaceLook& L, int32 V) { EditEyes(L, [V](FMwhEyeProperties& E) { E.Iris.IrisPattern = EMwhIrisPattern(V); }); }, TEXT("Iris Pattern"))
		];
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("IrisRotation", "Rotation"), 0.f, 1.f, Iris(&FMwhEyeIrisProperties::IrisRotation), 2, false, TEXT("Iris"))];
	Box->AddSlot().AutoHeight()[IrisColor(LOCTEXT("IrisPrimaryColor", "Primary Color"), true)];
	Box->AddSlot().AutoHeight()[IrisColor(LOCTEXT("IrisSecondaryColor", "Secondary Color"), false)];
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("ColorBlend", "Color Blend"), 0.f, 1.f, Iris(&FMwhEyeIrisProperties::ColorBlend))];
	Box->AddSlot().AutoHeight()
		[
			ComboRow(LOCTEXT("BlendMethod", "Blend Method"), { LOCTEXT("Radial", "Radial"), LOCTEXT("Structural", "Structural") },
				[this]() { const FMwhFaceLook L = Look(); return int32(ShownEye(L).Iris.BlendMethod); },
				[this](int32 V) { Change([this, V](FMwhFaceLook& L) { EditEyes(L, [V](FMwhEyeProperties& E) { E.Iris.BlendMethod = EMwhEyesBlendMethod(V); }); }, TEXT("Blend Method")); },
				int32(DefaultEye.Iris.BlendMethod))
		];
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("ShadowDetails", "Shadow Details"), 0.f, 1.f, Iris(&FMwhEyeIrisProperties::ShadowDetails))];
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("LimbalSize", "Limbal Ring Size"), 0.6f, 0.85f, Iris(&FMwhEyeIrisProperties::LimbalRingSize), 3, true)];
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("LimbalSoftness", "Limbal Ring Softness"), 0.02f, 0.15f, Iris(&FMwhEyeIrisProperties::LimbalRingSoftness), 3, true)];
	Box->AddSlot().AutoHeight()[EyeColor(LOCTEXT("LimbalColor", "Limbal Ring Color"), [](FMwhEyeProperties& E) -> FLinearColor& { return E.Iris.LimbalRingColor; })];
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("GlobalSaturation", "Global Saturation"), 0.f, 4.f, Iris(&FMwhEyeIrisProperties::GlobalSaturation), 2, true)];
	Box->AddSlot().AutoHeight()[EyeColor(LOCTEXT("GlobalTint", "Global Tint"), [](FMwhEyeProperties& E) -> FLinearColor& { return E.Iris.GlobalTint; })];
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("PupilTitle", "Pupil"))];
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("Dilation", "Dilation"), 0.85f, 1.2f, [](FMwhEyeProperties& E) -> float& { return E.Pupil.Dilation; }, 3, true)];
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("Feather", "Feather"), 0.f, 1.f, [](FMwhEyeProperties& E) -> float& { return E.Pupil.Feather; }, 2, true)];
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("CorneaTitle", "Cornea"))];
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("CorneaSize", "Size"), 0.145f, 0.185f, [](FMwhEyeProperties& E) -> float& { return E.Cornea.Size; }, 3, true)];
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("LimbusSoftness", "Limbus Softness"), 0.03f, 0.15f, [](FMwhEyeProperties& E) -> float& { return E.Cornea.LimbusSoftness; }, 3, true)];
	Box->AddSlot().AutoHeight()[EyeColor(LOCTEXT("LimbusColor", "Limbus Color"), [](FMwhEyeProperties& E) -> FLinearColor& { return E.Cornea.LimbusColor; })];
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("ScleraTitle", "Sclera"))];
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("ScleraRotation", "Rotation"), 0.f, 1.f, [](FMwhEyeProperties& E) -> float& { return E.Sclera.Rotation; }, 2, false, TEXT("Sclera"))];
	{
		// Use Custom Tint (the selected eye's, set on the eyes the switch names), and Tint greyed while it is off, as the Creator's
		auto CustomTint = [this]() { const FMwhFaceLook L = Look(); return ShownEye(L).Sclera.bUseCustomTint; };
		Box->AddSlot().AutoHeight()
			[
				Check(LOCTEXT("UseCustomTint", "Use Custom Tint"), CustomTint,
					[this, CustomTint]()
					{
						const bool bOn = !CustomTint();
						Change([this, bOn](FMwhFaceLook& L) { EditEyes(L, [bOn](FMwhEyeProperties& E) { E.Sclera.bUseCustomTint = bOn; }); }, TEXT("Use Custom Tint"));
					},
					FText::GetEmpty(), [CustomTint, bDefault = DefaultEye.Sclera.bUseCustomTint]() { return CustomTint() != bDefault; })
			];
		Box->AddSlot().AutoHeight()
			[
				SNew(SMwhTip).Tip(RowTip(INVTEXT("Tint"))).Usable_Lambda(CustomTint)
				[
					EyeColor(LOCTEXT("ScleraTint", "Tint"), [](FMwhEyeProperties& E) -> FLinearColor& { return E.Sclera.Tint; })
				]
			];
	}
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("TransmissionSpread", "Transmission Spread"), 0.03f, 0.2f, [](FMwhEyeProperties& E) -> float& { return E.Sclera.TransmissionSpread; }, 3, true)];
	Box->AddSlot().AutoHeight()[EyeColor(LOCTEXT("TransmissionColor", "Transmission Color"), [](FMwhEyeProperties& E) -> FLinearColor& { return E.Sclera.TransmissionColor; })];
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("VascularityIntensity", "Vascularity Intensity"), 0.f, 2.f, [](FMwhEyeProperties& E) -> float& { return E.Sclera.VascularityIntensity; }, 2, true)];
	Box->AddSlot().AutoHeight()[EyeSlider(LOCTEXT("VascularityCoverage", "Vascularity Coverage"), 0.1f, 0.4f, [](FMwhEyeProperties& E) -> float& { return E.Sclera.VascularityCoverage; }, 3, true)];
	return Box;
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildMakeup()
{
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	Box->AddSlot().AutoHeight()[Title(LOCTEXT("FoundationTitle", "Foundation"))];
	Box->AddSlot().AutoHeight()[Toggle(LOCTEXT("ApplyFoundation", "Apply Foundation"), [](FMwhFaceLook& L) -> bool& { return L.MakeupSettings.Foundation.bApplyFoundation; })];
	{
		// The Creator's Foundation colour row (CreatePropertyPalettePickerWidget, SMetaHumanCharacterEditorColorPalettePicker): the label "Color", the colour
		// block, the reset arrow while it is not the default. The block opens a window with PRESET (the 7 x 5 palette of shifts of the skin tone) and CUSTOM
		// (the colour picker); here it opens beside the row, as the other colour rows' picker does
		TSharedRef<TWeakPtr<SMwhColorPopup>> Popup = MakeShared<TWeakPtr<SMwhColorPopup>>();
		TSharedRef<int32> Mode = MakeShared<int32>(0);
		TSharedRef<TWeakPtr<SMwhColorPicker>> Picker = MakeShared<TWeakPtr<SMwhColorPicker>>();
		const FMwhFaceLook DefaultLook;
		const FLinearColor DefaultColor = DefaultLook.MakeupSettings.Foundation.Color;
		const int32 DefaultPreset = DefaultLook.MakeupSettings.Foundation.PresetIndex;
		auto Current = [this]() { return FoundationColor(Controller.Get(), Look()); };
		// (the colour's values are sRGB ones already: block, swatches and picker show them as they are, UseSRGBInColorBlock(false))
		const bool bAsIs = !MwhUi::AsIs(FLinearColor(0.5f, 0.5f, 0.5f)).Equals(FLinearColor(0.5f, 0.5f, 0.5f), 0.01f);
		// (the choice the picker was opened with: its Cancel puts a swatch back as the swatch, which goes on following the skin's tone)
		TSharedRef<TPair<int32, FLinearColor>> Old = MakeShared<TPair<int32, FLinearColor>>(int32(INDEX_NONE), FLinearColor::Black);
		auto KeepOld = [this, Picker, Current, Old]()
		{
			if (const TSharedPtr<SMwhColorPicker> P = Picker->Pin())
			{
				Old->Key = Look().MakeupSettings.Foundation.PresetIndex;
				Old->Value = Current();
				P->SetOld(Old->Value);
			}
		};
		auto MakeContent = [this, Mode, Picker, Popup, Current, Old, KeepOld, bAsIs]() -> TSharedRef<SWidget>
		{
			TSharedRef<SMwhColorPicker> PickerWidget = SNew(SMwhColorPicker)
				.Color_Lambda([Current]() { return Current(); })
				.SrgbPreview(bAsIs ? TOptional<bool>(false) : TOptional<bool>())
				.OnBegin_Lambda([this]() { BeginEdit(TEXT("Foundation Colour")); })
				.OnChanged_Lambda([this, Old](FLinearColor C)
					{
						const int32 Preset = C.Equals(Old->Value, 1e-6f) ? Old->Key : INDEX_NONE;
						Change([C, Preset](FMwhFaceLook& L) { L.MakeupSettings.Foundation.PresetIndex = Preset; L.MakeupSettings.Foundation.Color = C; });
					})
				.OnClosed_Lambda([Popup]() { if (const TSharedPtr<SMwhColorPopup> P = Popup->Pin()) { P->Close(); } });
			*Picker = PickerWidget;
			KeepOld();
			// (the segmented switch, then the palette or the picker)
			const TSharedRef<SWidget> Switch = ButtonRow({ LOCTEXT("FoundationPreset", "PRESET"), LOCTEXT("FoundationCustom", "CUSTOM") },
				[Mode, KeepOld](int32 M)
				{
					*Mode = M;
					if (M == 1)
					{
						KeepOld();
					}
				},
				[Mode](int32 M) { return *Mode == M; });
			TSharedRef<SUniformGridPanel> Palette = SNew(SUniformGridPanel).SlotPadding(FMargin(2.f));
			for (int32 Index = 0; Index < 35; ++Index)
			{
				auto Swatch = [this, Index]()
				{
					const FMwhFaceLook L = Look();
					const UMwhSkinModel* Model = Controller.IsValid() ? Controller->GetSkinModel() : nullptr;
					const FLinearColor Base = Model ? MwhSkinSynthesis::ToneColor(*Model, L.SkinSettings.Skin.U, L.SkinSettings.Skin.V) : FLinearColor::Gray;
					return MwhSkinSynthesis::FoundationSwatch(Base, Index);
				};
				Palette->AddSlot(Index % 7, Index / 7)
					[
						// (V-07: the Creator's palette tiles, 30 x 30 and 32 x 32 on hover; seven to a row, five rows)
						SNew(SBox).HAlign(HAlign_Center)
						[
							SNew(SMwhSwatch).Color_Lambda([Swatch]() { return MwhUi::AsIs(Swatch()); })
							.Selected_Lambda([this, Index]() { return Look().MakeupSettings.Foundation.PresetIndex == Index; })
							.OnClicked_Lambda([this, Index, Swatch]()
								{
									const FLinearColor C = Swatch();
									Change([Index, C](FMwhFaceLook& L) { L.MakeupSettings.Foundation.PresetIndex = Index; L.MakeupSettings.Foundation.Color = C; }, TEXT("Foundation Colour"));
								})
						]
					];
			}
			return SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()[Switch]
				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 4.f, 0.f, 0.f)
				[
					SNew(SBox).Visibility_Lambda([Mode]() { return *Mode == 0 ? EVisibility::Visible : EVisibility::Collapsed; })[Palette]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 4.f, 0.f, 0.f)
				[
					SNew(SBox).Visibility_Lambda([Mode]() { return *Mode == 1 ? EVisibility::Visible : EVisibility::Collapsed; })[PickerWidget]
				];
		};
		const TSharedRef<SMwhColorPopup> ColorRowWidget = SNew(SMwhColorPopup).Title(LOCTEXT("FoundationColor", "Color")).MakeContent(MakeContent)
			// (Esc in CUSTOM puts the old colour back, as the picker's Cancel; any other way out keeps the colour, and puts it in the recent ones)
			.OnEscape_Lambda([Mode, Picker]() { if (const TSharedPtr<SMwhColorPicker> P = Picker->Pin(); P.IsValid() && *Mode == 1) { P->Discard(); } })
			.OnClosed_Lambda([Mode, Picker](bool) { if (const TSharedPtr<SMwhColorPicker> P = Picker->Pin(); P.IsValid() && *Mode == 1 && !P->WasDiscarded()) { P->Keep(); } })
			[
				PropertyRow(LOCTEXT("FoundationColor", "Color"),
					SNew(SBox).HeightOverride(20.f)
					[
						ColorBlock([Current]() { return MwhUi::AsIs(Current()); }, [Popup]() { if (const TSharedPtr<SMwhColorPopup> P = Popup->Pin()) { P->Toggle(); } })
					],
					[this, DefaultColor, DefaultPreset]()
					{
						// (the default is swatch 0: the colour it has on this skin)
						const FMwhFaceLook L = Look();
						FMwhFaceLook Default = L;
						Default.MakeupSettings.Foundation.Color = DefaultColor;
						Default.MakeupSettings.Foundation.PresetIndex = DefaultPreset;
						return L.MakeupSettings.Foundation.PresetIndex != DefaultPreset
							|| !FoundationColor(Controller.Get(), L).Equals(FoundationColor(Controller.Get(), Default), 0.004f);
					},
					[this, DefaultColor, DefaultPreset]()
					{
						Change([DefaultColor, DefaultPreset](FMwhFaceLook& L) { L.MakeupSettings.Foundation.Color = DefaultColor; L.MakeupSettings.Foundation.PresetIndex = DefaultPreset; }, TEXT("Foundation Colour"));
					})
			];
		*Popup = ColorRowWidget;
		Box->AddSlot().AutoHeight()[ColorRowWidget];
	}
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("Intensity", "Intensity"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.MakeupSettings.Foundation.Intensity; }, 2, TEXT("Foundation"))];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("FRoughness", "Roughness"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.MakeupSettings.Foundation.Roughness; }, 2, TEXT("Foundation"))];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("Concealer", "Concealer"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.MakeupSettings.Foundation.Concealer; })];

	Box->AddSlot().AutoHeight()[Title(LOCTEXT("EyeMakeupTitle", "Eyes"))];
	Box->AddSlot().AutoHeight()
		[
			TileChoice(EnumImages(StaticEnum<EMwhEyeMakeupType>(), TEXT("EyeMakeup")), MwhCreatorPanel::EnumLabels(StaticEnum<EMwhEyeMakeupType>()), [](const FMwhFaceLook& L) { return int32(L.MakeupSettings.Eyes.Type); },
				[](FMwhFaceLook& L, int32 V) { L.MakeupSettings.Eyes.Type = EMwhEyeMakeupType(V); }, TEXT("Eye Makeup"))
		];
	// (a colour changes nothing while no makeup is picked: the Creator's colours are greyed out there; here a line says so)
	Box->AddSlot().AutoHeight()[NoMakeupHint([](const FMwhFaceLook& L) { return L.MakeupSettings.Eyes.Type == EMwhEyeMakeupType::None; })];
	Box->AddSlot().AutoHeight()[Color(LOCTEXT("EyePrimary", "Primary Color"), [](FMwhFaceLook& L) -> FLinearColor& { return L.MakeupSettings.Eyes.PrimaryColor; })];
	Box->AddSlot().AutoHeight()[Color(LOCTEXT("EyeSecondary", "Secondary Color"), [](FMwhFaceLook& L) -> FLinearColor& { return L.MakeupSettings.Eyes.SecondaryColor; })];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("ERoughness", "Roughness"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.MakeupSettings.Eyes.Roughness; }, 2, TEXT("Eye Makeup"))];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("EOpacity", "Opacity"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.MakeupSettings.Eyes.Opacity; }, 2, TEXT("Eye Makeup"))];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("EMetalness", "Metalness"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.MakeupSettings.Eyes.Metalness; }, 2, TEXT("Eye Makeup"))];

	Box->AddSlot().AutoHeight()[Title(LOCTEXT("BlushTitle", "Blush"))];
	Box->AddSlot().AutoHeight()
		[
			TileChoice(EnumImages(StaticEnum<EMwhBlushMakeupType>(), TEXT("BlushMakeup")), MwhCreatorPanel::EnumLabels(StaticEnum<EMwhBlushMakeupType>()), [](const FMwhFaceLook& L) { return int32(L.MakeupSettings.Blush.Type); },
				[](FMwhFaceLook& L, int32 V) { L.MakeupSettings.Blush.Type = EMwhBlushMakeupType(V); }, TEXT("Blush"))
		];
	Box->AddSlot().AutoHeight()[NoMakeupHint([](const FMwhFaceLook& L) { return L.MakeupSettings.Blush.Type == EMwhBlushMakeupType::None; })];
	Box->AddSlot().AutoHeight()[Color(LOCTEXT("BlushColor", "Color"), [](FMwhFaceLook& L) -> FLinearColor& { return L.MakeupSettings.Blush.Color; }, TEXT("Blush"))];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("BIntensity", "Intensity"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.MakeupSettings.Blush.Intensity; }, 2, TEXT("Blush"))];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("BRoughness", "Roughness"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.MakeupSettings.Blush.Roughness; }, 2, TEXT("Blush"))];

	Box->AddSlot().AutoHeight()[Title(LOCTEXT("LipsTitle", "Lips"))];
	Box->AddSlot().AutoHeight()
		[
			TileChoice(EnumImages(StaticEnum<EMwhLipsMakeupType>(), TEXT("LipsMakeup")), MwhCreatorPanel::EnumLabels(StaticEnum<EMwhLipsMakeupType>()), [](const FMwhFaceLook& L) { return int32(L.MakeupSettings.Lips.Type); },
				[](FMwhFaceLook& L, int32 V) { L.MakeupSettings.Lips.Type = EMwhLipsMakeupType(V); }, TEXT("Lips"))
		];
	Box->AddSlot().AutoHeight()[NoMakeupHint([](const FMwhFaceLook& L) { return L.MakeupSettings.Lips.Type == EMwhLipsMakeupType::None; })];
	Box->AddSlot().AutoHeight()[Color(LOCTEXT("LipsColor", "Color"), [](FMwhFaceLook& L) -> FLinearColor& { return L.MakeupSettings.Lips.Color; }, TEXT("Lips"))];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("LRoughness", "Roughness"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.MakeupSettings.Lips.Roughness; }, 2, TEXT("Lips"))];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("LOpacity", "Opacity"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.MakeupSettings.Lips.Opacity; }, 2, TEXT("Lips"))];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("LMetalness", "Metalness"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.MakeupSettings.Lips.Metalness; }, 2, TEXT("Lips"))];
	return Box;
}

TSharedRef<SWidget> SMwhCreatorPanel::BuildMaterialsTeethEyelashes()
{
	// The Creator's Materials Teeth & Eyelashes tool (SMetaHumanCharacterEditorHeadMaterialsToolView): the same two sub-tools, Teeth first; Teeth
	// opens the jaw here too (its sub-tool sets the show-teeth expression), and its Material section ends with Jaw Open
	const bool bTeeth = !Controller.IsValid() || Controller->GetTeethSubTool(EMwhPanel::MaterialsTeethEyelashes) == 0;
	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	SetSubTools(LOCTEXT("MatTeethEyelashesTitle", "Teeth & Eyelashes"), TeethSubToolStrip(EMwhPanel::MaterialsTeethEyelashes));
	Box->AddSlot().AutoHeight()[FoldHeader(LOCTEXT("TeethMaterial", "Material"), false)];
	if (bTeeth)
	{
		Box->AddSlot().AutoHeight()[Color(LOCTEXT("TeethColor", "Teeth Color"), [](FMwhFaceLook& L) -> FLinearColor& { return L.HeadModelSettings.Teeth.TeethColor; })];
		Box->AddSlot().AutoHeight()[Color(LOCTEXT("GumColor", "Gum Color"), [](FMwhFaceLook& L) -> FLinearColor& { return L.HeadModelSettings.Teeth.GumColor; })];
		Box->AddSlot().AutoHeight()[Color(LOCTEXT("PlaqueColor", "Plaque Color"), [](FMwhFaceLook& L) -> FLinearColor& { return L.HeadModelSettings.Teeth.PlaqueColor; })];
		Box->AddSlot().AutoHeight()[Slider(LOCTEXT("PlaqueAmount", "Plaque Amount"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.HeadModelSettings.Teeth.PlaqueAmount; })];
		Box->AddSlot().AutoHeight()[Slider(LOCTEXT("MatJawOpen", "Jaw Open"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.HeadModelSettings.Teeth.JawOpen; })];
		return Box;
	}
	// The Eyelashes sub-tool's Material: Dye Color; Color, the melanin and the redness on the Creator's hair colour picture (T_HairColorImage), its U
	// and V named Melanin and Redness; Roughness. Its Salt & Pepper and Lightness are commented out of that tool in this Creator version and no
	// applier reads them, so they are not shown here either
	const AMwhLiveFace* Current = LiveFace();
	const UMwhGroomLibrary* Library = Current ? Current->GetGroomLibrary() : nullptr;
	const TSoftObjectPtr<UTexture2D> Picker = Library ? Library->ColorPickerImages.FindRef(TEXT("Hair Color")) : nullptr;
	FMwhFaceLook DefaultLook;
	Box->AddSlot().AutoHeight()[Color(LOCTEXT("DyeColor", "Dye Color"), [](FMwhFaceLook& L) -> FLinearColor& { return L.HeadModelSettings.Eyelashes.DyeColor; })];
	Box->AddSlot().AutoHeight()
		[
			UVColorRow(LOCTEXT("LashColor", "Color"),
				[this, Picker]() { return Controller.IsValid() && !Picker.IsNull() ? Controller->GetWardrobeImage(Picker) : nullptr; },
				[this]() { const FMwhEyelashesProperties& E = Look().HeadModelSettings.Eyelashes; return FVector2f(E.Melanin, E.Redness); },
				[this](FVector2f UV)
				{
					Change([UV](FMwhFaceLook& L)
						{
							L.HeadModelSettings.Eyelashes.Melanin = FMath::Clamp(UV.X, 0.f, 1.f);
							L.HeadModelSettings.Eyelashes.Redness = FMath::Clamp(UV.Y, 0.f, 1.f);
						});
				},
				TEXT("Eyelash Colour"), FVector2f(DefaultLook.HeadModelSettings.Eyelashes.Melanin, DefaultLook.HeadModelSettings.Eyelashes.Redness),
				FVector2D(260.0, 130.0), LOCTEXT("LashMelanin", "Melanin"), LOCTEXT("LashRedness", "Redness"))
		];
	Box->AddSlot().AutoHeight()[Slider(LOCTEXT("LashRoughness", "Roughness"), 0.f, 1.f, [](FMwhFaceLook& L) -> float& { return L.HeadModelSettings.Eyelashes.Roughness; }, 2, TEXT("Eyelashes"))];
	return Box;
}

TSharedRef<SWidget> SMwhCreatorPanel::SkinSlider(const FText& Label, float Min, float Max, TFunction<float&(FMwhSkinProperties&)> Field) const
{
	return Slider(Label, Min, Max, [Field](FMwhFaceLook& L) -> float& { return Field(L.SkinSettings.Skin); });
}

#undef LOCTEXT_NAMESPACE
