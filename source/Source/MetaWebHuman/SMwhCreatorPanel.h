#pragma once

#include "CoreMinimal.h"
#include "MwhCreatorTypes.h"
#include "MwhDiagrams.h"
#include "Widgets/SCompoundWidget.h"

class AMwhLiveFace;
class AMwhSculptPlayerController;
class SBox;
struct FEditableTextBoxStyle;
struct FMwhBodyConstraint;
struct FMwhSavedCharacter;
namespace MwhUi
{
	struct FMenuItem;
}

/** The Creator's panels, in its own categories */
enum class EMwhPanel : uint8
{
	Presets,
	Blend,
	/** Head Transform (the Creator's Move tool) */
	Sculpt,
	/** Head Sculpt (the Creator's Sculpt tool): the landmarks */
	HeadSculpt,
	TeethEyelashes,
	Skin,
	Eyes,
	Makeup,
	MaterialsTeethEyelashes,
	/** Materials > Texture & Material Overrides: the visitor's own skin maps */
	MaterialsOverrides,
	/** The body: its model (parametric measurements, fixed types, parameters, animation), its blend, its material */
	Body,
	BodyBlend,
	/** (the body's skin is in the Creator's one Skin tool: this opens Skin) */
	BodySkin,
	/** The animation preview (the face rigged, the Creator's template animations), lighting, camera framing, turntable */
	Preview,
	/** Hair & Clothing (the Creator's palette): the Wardrobe picks the grooms and the outfit, the Costume edits what is worn */
	Wardrobe,
	Costume,
	/** The Creator's Import palette (From DNA: a character file, a legacy MetaHuman's DNA and MigrationInfo.json, a DCC export, DNA files)
	 *  and Export palette (Docs/IMPORT_EXPORT.md): Export is the character file (.mwh, this port's current format), then the Creator's
	 *  four tools: DCC Export, DNA Export, Geometry Export, Materials Export */
	Import,
	Export,
	ExportDcc,
	ExportDna,
	ExportGeometry,
	ExportMaterials,
	/** My Characters: the ones the visitor saved, with their pictures (the head row's Open; no tab of the rail has it) */
	Characters
};

/** The Creator's camera framings (its Face, Body and Far frames, and an upper-body frame between them), and the number keys' others:
 *  FaceClose (1: the face fills the picture), Face (2: head and shoulders, the Creator's), Chest (3), UpperBody (4: the torso), Body (5), Feet (6) */
enum class EMwhFraming : uint8
{
	Face,
	UpperBody,
	Body,
	Far,
	FaceClose,
	Chest,
	Feet,
	/** The Creator's Hands framing: both hands' joints (FocusOnHands) */
	Hands,
	/** The Creator's Selected Point: a box of 10 cm round the point Orbit Selection picked (F) */
	SelectedPoint
};

inline bool MwhIsBodyPanel(EMwhPanel Panel)
{
	return Panel == EMwhPanel::Body || Panel == EMwhPanel::BodyBlend || Panel == EMwhPanel::BodySkin;
}

/** What a preset library's tiles do besides a click: a double click, a right click's menu (at this place on the screen), a drag onto a blend slot, and
 *  the tooltip that says so */
struct FMwhPresetTileActions
{
	TFunction<void(int32)> OnDoubleClick;
	TFunction<void(int32, const FVector2f&)> OnMenu;
	bool bDraggable = false;
	FText Tip;
};

/**
 * The panel on the right: the Creator's rail (Presets, Import, Head & Body, Materials, Hair & Clothing, Export, and this port's Rig & Animate),
 * each tab's tools and the open tool's controls. Every control reads and writes the character through the controller, so a preset or a script
 * changes what the panel shows.
 *
 * Its code is a file to each group of tools: SMwhCreatorPanel.cpp has the rail, the tools' strips and the rows every tool is made of, and
 * SMwhCreatorPanel_Presets, _Head, _Body, _Materials, _HairClothing, _Rig and _IO the tools (the sections below name them);
 * SMwhCreatorPanelPrivate.h has what more than one of them shows.
 */
class SMwhCreatorPanel : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMwhCreatorPanel) {}
		SLATE_ARGUMENT(TWeakObjectPtr<AMwhSculptPlayerController>, Controller)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	/** Shows the controller's current panel (call after it changes) */
	void Refresh();
	/** The visitor is using a control: a mouse button is held, a popup is open, or a text or number box of the panel has the keys */
	bool IsInUse() const;
	/** The Wardrobe's search text, its picked tiles (Section: EMwhGroomSlot, or NumGroomSlots for an outfit) and their actions
	 *  (the same as the panel's controls; scripts use them too) */
	void SetWardrobeSearch(const FString& Text);
	/** The Wardrobe's section (0..5 the groom slots, 6 the Outfits) unfolded (test scripts: mwh.wardrobetab) */
	void SetWardrobeSection(int32 Section);
	/** Logs where the Wardrobe's tiles, section headers and Accessory buttons are on the canvas (UE_RUN MWH_UI_AT; test scripts: mwh.uiwhere) */
	void LogWardrobeWidgets() const;
	void TogglePicked(int32 Section, const FString& Item);
	void WearPicked();
	void TakeOffPicked();
	/** The Accessory toolbar's Prepare and Unprepare on the picked tiles */
	void PreparePicked(bool bPrepare);
	/** A garment's Size row (the Costume tool's, under the garment) */
	TSharedRef<SWidget> OutfitSizeRow(int32 Layer);
	/** A wardrobe pick that took a full outfit off says so for a while (the Default Garment is a top and a bottom in one) */
	FText WardrobeNote;
	double WardrobeNoteUntil = 0.0;
	void WearTile(int32 Section, const FString& Name);
	int32 NumPicked() const { return WardrobePicked.Num(); }
	/** Scrolls the panel's content (scripts: a control below the fold in a shot) */
	void ScrollTo(float Offset);

private:
	using FLookFloat = TFunction<float&(FMwhFaceLook&)>;
	using FLookColor = TFunction<FLinearColor&(FMwhFaceLook&)>;
	using FEyeFloat = TFunction<float&(FMwhEyeProperties&)>;
	using FEyeColor = TFunction<FLinearColor&(FMwhEyeProperties&)>;

	// ---------------------------------------------------------------------------------------------------------------------------------------------
	// SMwhCreatorPanel.cpp: the rail and the tools' strips, the character and its look, the rows every tool is made of

	TWeakObjectPtr<AMwhSculptPlayerController> Controller;
	TSharedPtr<SBox> Content;
	/** The tab's name, its tools and the open tool's sub-tools, above the scrolling content (ToolHead) */
	TSharedPtr<SBox> StripBox;
	/** The open tool's sub-tool switch with the tool's name over it, which the tool's Build sets (SetSubTools); none for most tools */
	TSharedPtr<SWidget> PanelSubTools;
	TSharedPtr<class SScrollBox> Scroll;
	/** Where each tool was scrolled to when it was left: it opens there again (the Creator's ToolNameToLastScrollOffsetMap) */
	TMap<EMwhPanel, float> ScrollOffsets;
	/** Under the scrolling content: the tool's fixed footer (PanelFooter, which the tool's Build sets; none for most tools) */
	TSharedPtr<SBox> FooterBox;
	TSharedPtr<SWidget> PanelFooter;
	EMwhPanel Shown = EMwhPanel::Presets;

	/** The Creator's rail (5.9): Presets, Import, Head & Body, Materials, Hair & Clothing, Export (and this port's Rig & Animate); each tab holds
	 *  tools, shown as a strip over the tool's panel */
	struct FTab
	{
		FText Label;
		FText Tip;
		/** The tab's icon under Content/MwhUi (the Creator's Ribbon_* icons) */
		FString Icon;
		TArray<EMwhPanel> Tools;
	};
	TArray<FTab> Tabs;
	TArray<EMwhPanel> TabTool;
	int32 TabOf(EMwhPanel Panel) const;
	TSharedRef<SWidget> ToolStrip() const;
	/** What stands over the tool's panel: the tab's name, its tools where it has more than one, and the open tool's sub-tools under its name */
	TSharedRef<SWidget> ToolHead() const;
	/** The bar of a name in ToolHead */
	TSharedRef<SWidget> HeadBar(const FText& Name) const;
	/** Sets the open tool's sub-tools (Strip: a SubToolStrip), under the tool's name; they stay in place while the tool's rows scroll */
	void SetSubTools(const FText& ToolName, const TSharedRef<SWidget>& Strip);
	/** The Creator's sub-tool switch of a tool (its slim palette toolbar: two columns of a dot icon and a name); Selected and OnPick by index */
	TSharedRef<SWidget> SubToolStrip(const TArray<TPair<FText, FText>>& Names, TFunction<int32()> Selected, TFunction<void(int32)> OnPick) const;

	/** The character on screen (null until it is there) */
	AMwhLiveFace* LiveFace() const;
	FMwhFaceLook Look() const;
	/** Edits the look. A label starts (or, within a moment on the same label, continues) a history entry: Ctrl+Z comes back to what it was */
	void Change(TFunctionRef<void(FMwhFaceLook&)> Edit, const FString& Label = FString()) const;
	/** Starts (or, within a moment on the same label, continues) a history entry for an edit the control then makes itself (a slider's drag);
	 *  bGeometry: the entry keeps the face's and the body's shapes too */
	void BeginEdit(const FString& Label, bool bGeometry = false) const;

	TSharedRef<SWidget> Title(const FText& Text) const;
	/** A section header that folds the rows under it (Title is the large one, bSmall the Blend tool's sub-sections); the folded ones are
	 *  remembered while the page is open, by panel and name */
	TSharedRef<SWidget> FoldHeader(const FText& Text, bool bSmall, TSharedPtr<SWidget> Trailing = nullptr) const;
	/** The name a section is remembered by in Folded (a tool adds it there for a section that starts folded) */
	static FName FoldId(EMwhPanel Panel, const FString& Section, bool bSmall = false);
	void FoldRows(class SVerticalBox& Box) const;
	mutable TSet<FName> Folded;
	/** The set a section's fold is kept in now: Folded, or SearchFolds for the Wardrobe's sections and the preset library's while their search has a text
	 *  (a search opens them all; what the visitor folds then is folded for that text only) */
	TSet<FName>& FoldSet(FName Id) const;
	TSharedRef<SWidget> Hint(const FText& Text) const;
	/** The Creator's warning (SWarningOrErrorBox): the text in the warning colour on its dark amber box */
	TSharedRef<SWidget> WarningBox(const FText& Text) const;
	/** A library's search box; Text gives where the text is kept (the trimmed text, at each change) */
	TSharedRef<SWidget> SearchBox(const FText& HintText, TFunction<FString&()> Text) const;
	/** The panel's head: the character's name (a box to type in, a star while it has unsaved edits) and what is done with the whole character. OnOpen: its
	 *  Open button (ToggleCharacters) */
	TSharedRef<SWidget> CharacterRow(TFunction<void()> OnOpen) const;
	/** The character an earlier visit kept on this browser, offered along the panel's foot until it is opened or let go */
	TSharedRef<SWidget> KeptCharacterRow() const;
	/** Buttons side by side, each as wide as the next: a switch (IsSelected says which is on) or plain actions (IsSelected unset) */
	TSharedRef<SWidget> ButtonRow(const TArray<FText>& Labels, TFunction<void(int32)> OnPick, TFunction<bool(int32)> IsSelected = nullptr) const;
	/** What the history calls the edit of a row: its label, after its section's name where another row has the same label (Section; empty: none). The edits of
	 *  one name made within a moment are one step, whatever row they came from */
	static FString EditStepName(const FText& Label, const FString& Section);
	/** A row's tooltip, by its label (and its section's name, EditStepName's): the table in MwhRowTips.cpp has them all. The rows below take it by
	 *  themselves; a Tip given to one goes before it */
	FText RowTip(const FText& Label, const FString& Section = FString()) const;
	TSharedRef<SWidget> Slider(const FText& Label, float Min, float Max, FLookFloat Field, int32 Decimals = 2, const FString& Section = FString()) const;
	/** A slider the Creator shows 0 to 1 over its property's range (CreatePropertySpinBoxWidgetNormalized: its ClampMin and ClampMax) */
	TSharedRef<SWidget> SliderNormalized(const FText& Label, float Min, float Max, FLookFloat Field) const;
	/** A check box row as the Creator's (label, box, the reset arrow while Differs says the value is not the default; Differs unset: no arrow) */
	TSharedRef<SWidget> Check(const FText& Label, TFunction<bool()> Get, TFunction<void()> Toggle, const FText& Tip = FText::GetEmpty(),
		TFunction<bool()> Differs = nullptr) const;
	TSharedRef<SWidget> Toggle(const FText& Label, TFunction<bool&(FMwhFaceLook&)> Field, const FText& Tip = FText::GetEmpty()) const;
	/** The check box row of one of the controller's own settings (Setting gives it; bDefault: what its reset arrow puts back) */
	TSharedRef<SWidget> ControllerCheck(const FText& Label, TFunction<bool&(AMwhSculptPlayerController&)> Setting, const FText& Tip, bool bDefault) const;
	/** A row (label and value already in it) with the reset arrow and the separator line */
	TSharedRef<SWidget> ResetRow(TSharedRef<SWidget> Row, TFunction<bool()> Differs, TFunction<void()> Reset) const;
	/** The Creator's property row (SMetaHumanCharacterEditorToolView: the label, the value's widget, the reset arrow shown while Differs, the
	 *  separator line under it), with SMwhSlider's geometry; Differs unset: no arrow, its room kept */
	TSharedRef<SWidget> PropertyRow(const FText& Label, TSharedRef<SWidget> Value, TFunction<bool()> Differs = nullptr, TFunction<void()> Reset = nullptr,
		const FText& Tip = FText::GetEmpty()) const;
	/** The Creator's drop-down row (CreatePropertyComboBoxWidget): the items, the one picked, the reset to Default */
	TSharedRef<SWidget> ComboRow(const FText& Label, const TArray<FText>& Items, TFunction<int32()> Get, TFunction<void(int32)> Set, int32 Default,
		const FText& Tip = FText::GetEmpty()) const;
	/** The Creator's UV colour row (CreatePropertyUVColorPickerWidget, SUVColorPicker): the colour of its picture at (U, V) in a block; a click opens
	 *  the picture with the crosshair and the U and V boxes beside the row (SMwhColorPopup, as the other colour rows). OnBegin: the start of an
	 *  edit that is not one of the look's (EditLabel's); OnReset: the arrow's click where a reset is not an edit to Default */
	TSharedRef<SWidget> UVColorRow(const FText& Label, TFunction<UTexture2D*()> Image, TFunction<FVector2f()> Get, TFunction<void(FVector2f)> Set,
		const FString& EditLabel, FVector2f Default, FVector2D PictureSize, const FText& ULabel = FText::GetEmpty(), const FText& VLabel = FText::GetEmpty(),
		TFunction<void()> OnBegin = nullptr, TFunction<void()> OnReset = nullptr) const;
	TSharedRef<SWidget> Color(const FText& Label, FLookColor Field, const FString& Section = FString()) const;
	/** The colour row with its own reading and writing of the colour (an eye's colour goes to the eyes the Eyes switch names) */
	TSharedRef<SWidget> ColorRow(const FText& Label, TFunction<FLinearColor()> Current, TFunction<void(FMwhFaceLook&, const FLinearColor&)> Set,
		const FLinearColor& Default, const FString& Section = FString()) const;
	/** A colour row's block: the colour (opaque); its tooltip "Click to change the color" */
	TSharedRef<SWidget> ColorBlock(TFunction<FLinearColor()> Current, TFunction<void()> OnClicked, float MinWidth = 0.f) const;
	/** A row whose colour block opens the colour picker beside it (SMwhColorPopup), everything one opening changes one step of the history. MakeRow
	 *  lays the row out and gives its block the click it is handed */
	TSharedRef<SWidget> ColorPopup(const FText& Title, TFunction<FLinearColor()> Current, TFunction<void(FLinearColor)> Set, FSimpleDelegate OnBegin,
		TFunctionRef<TSharedRef<SWidget>(TFunction<void()> Toggle)> MakeRow) const;
	/** A choice shown as picture tiles (Images are paths under Content/MwhUi, one per label) */
	TSharedRef<SWidget> TileChoice(const TArray<FString>& Images, const TArray<FText>& Labels, TFunction<int32(const FMwhFaceLook&)> Get,
		TFunction<void(FMwhFaceLook&, int32)> Set, const FString& EditLabel) const;

	// ---------------------------------------------------------------------------------------------------------------------------------------------
	// SMwhCreatorPanel_Presets.cpp: the Presets tool and the preset library (the Blend tool shows it too)

	TSharedRef<SWidget> BuildPresets();
	/** The preset tiles: the Creator's, or (bLegacy) the Legacy group's (their tiles and data are fetched only once their group is open).
	 *  Actions: what the Blend tool's tiles do besides a click */
	TSharedRef<SWidget> PresetGrid(TFunction<void(int32)> OnPick, TFunction<bool(int32)> IsSelected, float Tile, bool bLegacy = false,
		const FMwhPresetTileActions& Actions = FMwhPresetTileActions()) const;
	/** Presets: the Legacy group is closed until opened (a plain header; nothing of it is read before) */
	bool bLegacyOpen = false;
	/** Wardrobe > Outfits: the Legacy preset outfits group, closed until opened (its pictures load when it opens) */
	bool bPresetOutfitsOpen = false;
	/** The library's search text (a tile shows only when its name has it), whether tiles show the body (the Creator's Thumbnail Type) and the
	 *  tiles whose head icon flipped them from that */
	mutable FString PresetSearch;
	/** The Blend tool's library has its own search (each of the Creator's asset views panels has its own box) */
	mutable FString BlendSearch;
	/** The search of the library the panel shows (the Presets tool's, or the Blend tool's) */
	FString& LibrarySearch() const { return Shown == EMwhPanel::Blend ? BlendSearch : PresetSearch; }
	bool bPresetBodies = false;
	mutable TSet<int32> BodyTiles;
	/** The search box and the Thumbnail Type buttons above a preset grid (the Creator's asset views panel: the Presets tool's library and the
	 *  Blend tool's) */
	TSharedRef<SWidget> PresetLibraryBar();
	/** The header over the Creator's preset tiles, which folds them away ("My Presets", its asset views panel's); gone while a search shows none of them.
	 *  LibraryFold: the id the open tool's one is folded by */
	TSharedRef<SWidget> PresetsHeader(bool bSmall);
	FName LibraryFold;
	/** The line a search that matches no preset shows (never an empty library) */
	TSharedRef<SWidget> PresetNoMatch(bool bWithLegacy) const;

	// ---------------------------------------------------------------------------------------------------------------------------------------------
	// SMwhCreatorPanel_Library.cpp: the characters the visitor saved

	/** The tiles of My Presets that are the visitor's own, before the shipped ones (the Creator's Individual Assets); Actions as PresetGrid's, with a menu of
	 *  their own where it has none */
	TSharedRef<SWidget> MyPresetGrid(TFunction<void(int32)> OnPick, TFunction<bool(int32)> IsSelected, const FMwhPresetTileActions& Actions);
	TSharedRef<SWidget> MyTile(const TSharedRef<FMwhSavedCharacter>& Mine, TFunction<void(int32)> OnPick, TFunction<bool(int32)> IsSelected,
		const FMwhPresetTileActions& Actions, bool bGallery);
	/** What a right click on such a tile offers (bGallery: in My Characters) */
	TArray<MwhUi::FMenuItem> MyMenu(int32 Id, bool bGallery);
	/** The New Preset button, and in its place, once clicked, the box for the name */
	TSharedRef<SWidget> NewPresetRow();
	bool bNamingPreset = false;
	FString NewPresetName;
	/** The saved character whose tile shows a box for a new name (0: none) */
	int32 RenamingId = 0;
	TSharedRef<SWidget> BuildCharacters();
	FString CharacterSearch;
	/** The head row's Open: shows My Characters, or goes back to the tool that was open before */
	void ToggleCharacters();
	EMwhPanel BeforeCharacters = EMwhPanel::Presets;

	// ---------------------------------------------------------------------------------------------------------------------------------------------
	// SMwhCreatorPanel_Head.cpp: Blend, Head Transform, Head Sculpt, Teeth & Eyelashes

	TSharedRef<SWidget> BuildBlend();
	/** The Blend tool's Blend Preset Selection, as SMetaHumanCharacterEditorBlendToolPanel lays it out: the silhouette with its head and body camera
	 *  buttons, and the circle with the three slots in a triangle (one set for the head and the body: a slot holds a character). A preset is
	 *  dragged onto a slot; a click on a slot, then on a preset, does the same */
	TSharedRef<SWidget> BlendSlotsRow() const;
	/** The slot a click on a preset fills: shown once the visitor has clicked a slot (the Creator has no such state: it drags) */
	mutable bool bBlendSlotArmed = false;
	/** The blend slot the visitor clicked, filled or dropped a preset on last: the one whose body the Blend tool's button applies (the controller's
	 *  ActiveBlendSlot is the next one a tile fills) */
	mutable int32 ChosenBlendSlot = 0;
	/** The Blend library's selected tile, the last one clicked (INDEX_NONE: none): a click selects it, as in the Creator */
	int32 BlendTile = INDEX_NONE;
	/** The one line that says what to do now: the slots' state, then the handle's job */
	TSharedRef<SWidget> BlendPrompt(const FText& HandleJob) const;
	/** The Creator's manipulator rows: Blend's Manipulator Size and Show Manipulators, or Sculpt's Size, Speed, Hide While Dragging */
	TSharedRef<SWidget> ManipulatorRows(bool bSculpt) const;
	/** The Symmetric Manipulation check box (Blend's Head Blend Settings and Sculpt's Manipulator) */
	TSharedRef<SWidget> SymmetricCheck(const FText& Label) const;
	TSharedRef<SWidget> BuildSculpt();
	/** Head Sculpt: the landmark tool's panel (Manipulator, Head Parameters) */
	TSharedRef<SWidget> BuildHeadSculpt();
	/** The Creator's Head Parameters rows both face tools end with: Face Delta, Head Size, Reset Head Parameters, Align Neck to Body */
	TSharedRef<SWidget> HeadParameterRows() const;
	TSharedRef<SWidget> BuildTeethEyelashes();
	/** The Teeth & Eyelashes tools' switch (Teeth, Eyelashes: the controller keeps which, per tool, and opens the jaw on Teeth) */
	TSharedRef<SWidget> TeethSubToolStrip(EMwhPanel Tool) const;
	/** The teeth diagram's ten handles, their numbers in the look, and the diagram itself; the one held last */
	static const TArray<SMwhTeethDiagram::FHandle>& TeethHandles();
	static float FMwhTeethProperties::* TeethMember(int32 Handle);
	TSharedRef<SWidget> TeethDiagram();
	/** The handle the number box edits (the Creator's Editable Property, Tooth Length at first) */
	int32 TeethHandle = 3;

	// ---------------------------------------------------------------------------------------------------------------------------------------------
	// SMwhCreatorPanel_Body.cpp: Body Params, and the body's rows and views the Blend tool shows too

	TSharedRef<SWidget> BuildBody();
	/** The body's loading or failure line (empty once it is there) */
	TSharedRef<SWidget> BodyStatusLine() const;
	/** The body shown is one of the fixed (compatibility) types, not the parametric one */
	bool IsFixedBody() const;
	/** What a body tool shows on a fixed body, as the Creator's: the warning (the tool's own words), then the Fixed Body Type section with Perform
	 *  Parametric Fit; shown only while the body is a fixed one */
	TSharedRef<SWidget> FixedBodyView(const FText& Warning, const FMargin& WarningPadding) const;
	/** The body's Global Delta row (Body Params' and the Blend tool's, each with its label and its history entry) */
	TSharedRef<SWidget> BodyDeltaSlider(const FText& Label, const FString& EditLabel) const;
	/** Reset Body: the body back to its default, one step of the history */
	void ResetBody() const;
	/** One measurement of the parametric body (by the model's constraint name); bDiagnostic: a read-only row, greyed, with no pin */
	TSharedRef<SWidget> Measurement(FName Name, bool bDiagnostic = false) const;
	/** The pin state of a group of measurements (0 none pinned, 1 all, 2 some: the Creator's mixed pin) and the click on it (a mixed group pins all) */
	int32 GroupPinState(const TArray<FName>& Names) const;
	void ToggleGroupPin(const TArray<FName>& Names) const;
	/** A body measurement's place among the body's constraints (INDEX_NONE while the body is not there), and what it is now (inactive and empty
	 *  then) */
	int32 BodyConstraintIndex(FName Name) const;
	FMwhBodyConstraint BodyConstraint(FName Name) const;
	/** Body Params' sub-tool: 0 Parametric, 1 Fixed (Compatibility) */
	int32 BodyModelTab = 0;
	/** Fixed (Compatibility): the Height slider's stop (0 short, 1 average, 2 tall), and the body type it was last set from: each time a fixed body of
	 *  another type is on (picked here, by a preset, an import or an Undo) FixedHeight sets the stop to that body's, and the visitor moves it from there */
	int32 FixedBodyHeight = 1;
	int32 FixedHeightType = INDEX_NONE;
	int32 FixedHeight();

	// ---------------------------------------------------------------------------------------------------------------------------------------------
	// SMwhCreatorPanel_Materials.cpp: Skin, Eyes, Makeup, Teeth & Eyelashes

	TSharedRef<SWidget> BuildSkin();
	/** The Skin tool's Hands & Feet sub-section (SMetaHumanCharacterEditorSkinToolView::CreateSkinToolViewHandsAndFeetSkinSubSection) */
	void AddHandsAndFeet(class SVerticalBox& Box) const;
	TSharedRef<SWidget> SkinSlider(const FText& Label, float Min, float Max, TFunction<float&(FMwhSkinProperties&)> Field) const;
	/** The filtered face texture list (the Creator's texture filters, when Use Texture Index Filters is on; every texture otherwise) */
	TArray<int32> FilteredTextures() const;
	/** The Skin tool's Use Texture Index Filters (off at first, as the Creator's) */
	bool bTextureFilters = false;
	/** Texture filters per attribute: -1 any */
	TArray<int32> TextureFilters;
	int32 AccentRegion = 0;
	TSharedRef<SWidget> BuildEyes();
	/** Eyes: 0 both, 1 left, 2 right */
	int32 EyeSide = 0;
	/** The eye whose values the Eyes tool's rows show (the left one; the right one while Right is picked), and an edit of the eyes the switch
	 *  names (Both: both eyes, the left one first) */
	const FMwhEyeProperties& ShownEye(const FMwhFaceLook& L) const { return EyeSide == 2 ? L.EyesSettings.EyeRight : L.EyesSettings.EyeLeft; }
	void EditEyes(FMwhFaceLook& L, TFunctionRef<void(FMwhEyeProperties&)> Edit) const;
	TSharedRef<SWidget> EyeSlider(const FText& Label, float Min, float Max, FEyeFloat Field, int32 Decimals = 2, bool bNormalized = false, const FString& Section = FString()) const;
	TSharedRef<SWidget> EyeColor(const FText& Label, FEyeColor Field) const;
	TSharedRef<SWidget> BuildMakeup();
	/** The line under a makeup's type tiles that says its colours change nothing while the type is None (shown only then) */
	TSharedRef<SWidget> NoMakeupHint(TFunction<bool(const FMwhFaceLook&)> IsNone) const;
	TSharedRef<SWidget> BuildMaterialsTeethEyelashes();
	/** SMwhCreatorPanel_Overrides.cpp: Texture & Material Overrides, and its row of one map (MwhSkinMaps::EMap) */
	TSharedRef<SWidget> BuildMaterialsOverrides();
	TSharedRef<SWidget> OwnMapRow(int32 Map) const;

	// ---------------------------------------------------------------------------------------------------------------------------------------------
	// SMwhCreatorPanel_HairClothing.cpp: the Wardrobe (Selection) and the Costume (Details)

	TSharedRef<SWidget> BuildWardrobe();
	TSharedRef<SWidget> BuildCostume();
	/** What the wardrobe is fetching or fitting, with its seconds (empty when nothing) */
	TSharedRef<SWidget> WardrobeStatusLine() const;
	/** The Costume's controls of one worn item (Slot: EMwhGroomSlot, or INDEX_NONE for the outfit); ItemName names it in the history ("Hair Roughness") */
	TSharedRef<SWidget> WornItemControls(int32 Slot, const FString& ItemName);
	/** Wardrobe: the section last worn from (EMwhGroomSlot, or NumGroomSlots for the outfits) */
	int32 WardrobeSection = 0;
	/** Wardrobe: the search text (tiles of every section whose name has it), and the tiles picked with Ctrl or Shift (section,
	 *  item; in the order picked) that Wear and Take Off act on */
	FString WardrobeSearch;
	TArray<TPair<int32, FString>> WardrobePicked;
	/** Wardrobe: the height and the scroll position of each section's tiles (by section), kept while the panel is built again */
	TMap<int32, TSharedPtr<struct FMwhShelfMemory>> WardrobeShelves;
	/** Wardrobe: its sections' fold ids (by section), whether their first folds were set, the sections folded during a search and that search's text */
	TArray<FName> WardrobeFoldIds;
	bool bWardrobeFoldsInit = false;
	mutable TSet<FName> SearchFolds;
	mutable FString SearchFoldsText;
	/** Wardrobe: each tile's label (by "section|item"), for the marked tiles */
	TMap<FString, FString> WardrobeLabels;
	/** Wardrobe: its tiles, section headers and Accessory buttons (LogWardrobeWidgets) */
	TMap<FString, TWeakPtr<SWidget>> WardrobeWidgets;
	/** The picks the Accessory buttons act on: those in an open section that the search (if any) shows */
	TArray<TPair<int32, FString>> ShownPicks() const;

	// ---------------------------------------------------------------------------------------------------------------------------------------------
	// SMwhCreatorPanel_Rig.cpp: Rig & Animate (the rig, the clips, the webcam, the camera, the turntable)

	TSharedRef<SWidget> BuildPreview();
	/** The rig's state (rigging, failed) and the preview's loading, empty when nothing waits */
	TSharedRef<SWidget> PreviewStatusLine() const;
	/** Rig & Animate: the Face Animation and Body Animation lists start folded (once) */
	bool bAnimPickersInit = false;

	// ---------------------------------------------------------------------------------------------------------------------------------------------
	// SMwhCreatorPanel_IO.cpp: Import and Export (Docs/IMPORT_EXPORT.md)

	/** The file picker and what was read, and the Creator's four export tools beside the character file */
	TSharedRef<SWidget> BuildImport();
	TSharedRef<SWidget> BuildExport(EMwhPanel Tool);
	/** SMwhCreatorPanel_Template.cpp: From Template's rows; the switch between Mesh Fit and Replace that both tools begin with (SetReplace and IsReplace are
	 *  asked while the controller is there) */
	void AddTemplateRows(const TSharedRef<class SVerticalBox>& Box);
	TSharedRef<SWidget> ImportModeRow(TFunction<void(bool)> SetReplace, TFunction<bool()> IsReplace);
	/** The status line of a running import or export, and the last message (an error in red) */
	TSharedRef<SWidget> IOStatusBlock(bool bImport) const;
	/** Import: the sections that say what the port reads and does not read start folded (once) */
	bool bImportNotesInit = false;
	/** The Export tab's options, kept while the panel is rebuilt */
	bool bExportDnaHead = true;
	bool bExportDnaBody = true;
	bool bExportGeometryHead = true;
	bool bExportGeometryBody = true;
	bool bExportGeometryMerged = false;
	bool bExportDccZip = true;
	bool bExportDccMakeup = false;
	FString ExportArchiveName;
};
