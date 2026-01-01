#pragma once

#include "GameFramework/PlayerController.h"
#include "MwhCharacterFile.h"
#include "MwhCreatorTypes.h"
#include "MwhImport.h"
#include "SMwhCreatorPanel.h"
#include "MwhSculptPlayerController.generated.h"

class ACameraActor;
class UMwhStageSubsystem;
class AMwhLiveFace;
class UTexture2D;
struct FStreamableHandle;

class SMwhViewportBar;
class SMwhTooltipLayer;

/**
 * The Creator screen's controls: the panel on the right (presets, blend, sculpt, teeth and eyelashes, skin, eyes, makeup),
 * the face handles in the Blend and Sculpt panels (Sculpt: the screen-space move of the Creator's head tool; Blend: the
 * Creator's blend circle of up to three presets around the dragged handle; the Blend panel shows the body's region handles too),
 * the Creator's mouse map (left-drag orbits, middle or Shift+left pans, right-drag and the wheel zoom, F frames the face or the
 * body), R to randomize, Backspace to reset, S to toggle symmetry. Scripted sequences (console commands
 * mwh.*, -ExecCmds, the web harness's exec= steps) run one step at a time through the same code as the mouse and panel.
 */
UCLASS()
class METAWEBHUMAN_API AMwhSculptPlayerController : public APlayerController
{
	GENERATED_BODY()

public:
	AMwhSculptPlayerController();

	AMwhLiveFace* GetFace() const;

	/** Handles as the HUD draws them: screen position (viewport pixels) and whether the handle faces the camera */
	struct FHandle
	{
		FVector2D Screen = FVector2D::ZeroVector;
		bool bVisible = false;
		/** Distance from the camera (a nearer handle wins a pick where two overlap) */
		float Depth = 0.f;
		/** The dot's radius as drawn (viewport pixels); a press picks the handle within it and a small margin */
		float Radius = 0.f;
		/** A body region's handle (the Blend panel shows the face's and the body's, as the Creator's Head & Body blend tool) */
		bool bBody = false;
	};
	const TArray<FHandle>& GetHandles() const { return Handles; }
	int32 GetHoverGizmo() const { return HoverGizmo; }
	/** The pointer pressed a handle that cannot start yet (the presets or the body are still loading) */
	bool IsHandlePending() const { return Mode == EMode::PendingHandle; }
	int32 GetActiveGizmo() const;
	float GetUiScale() const { return UiScale; }
	/** Everything drawn over the picture (the handles, the hints, the panel's hit test): off for scripts' clean shots (mwh.hud) */
	bool IsHudShown() const { return bHudShown; }
	/** The Creator's Overlay toggle (ViewportSettings.bShowViewportOverlays): the Status and Hotkeys blocks and the axes indicator */
	bool IsOverlayShown() const { return bOverlayShown; }
	void SetOverlayShown(bool bOn) { bOverlayShown = bOn; }
	/** The viewport menu's Show FPS (Ctrl+Shift+H) and Show Stats (Shift+L), as the engine's viewports have them: the frame rate, and the frame's
	 *  game thread, render thread and GPU times with the resolution it is drawn at (MwhPerf.h). The FPS line is on by default (a visitor who asks for
	 *  help can say how fast the page runs), Stats off; a visitor's choice holds while the page is open (nothing is stored); mwh.hud 0 hides both */
	bool IsFpsShown() const { return bShowFps; }
	bool IsStatsShown() const { return bShowStats; }
	void SetFpsShown(bool bOn);
	void SetStatsShown(bool bOn);
	bool IsScriptRunning() const { return !Script.IsEmpty() || ScriptStep.IsSet(); }
	/** The face handles show in the Blend and Sculpt panels; the Blend panel shows the body's region handles too (the Creator's one
	 *  Blend tool under Head & Body: the body's manipulators and the face's together). The handle list is the face's, then the body's.
	 *  Head Sculpt shows the landmarks as its handles (the same list, the landmarks' own) */
	bool AreHandlesShown() const { return Panel == EMwhPanel::Blend || Panel == EMwhPanel::Sculpt || Panel == EMwhPanel::HeadSculpt; }
	bool AreLandmarksShown() const { return Panel == EMwhPanel::HeadSculpt; }
	/** Head Sculpt: Ctrl is held (a click adds a landmark on the face or removes the one it is on; the landmarks show red, the Creator's marked state) */
	bool IsLandmarkToggleHeld() const;
	bool AreBodyHandlesShown() const { return Panel == EMwhPanel::Blend; }
	/** Whether a handle is a body region's (the list holds the face's handles, then on the Blend panel the body's) */
	bool IsBodyHandle(int32 Handle) const { return Handles.IsValidIndex(Handle) && Handles[Handle].bBody; }

	/** Console commands and the command line queue script lines here; the local controller runs them in order */
	static void QueueScriptLine(const FString& Line);

	// The panel's model
	EMwhPanel GetPanel() const { return Panel; }
	void SetPanel(EMwhPanel InPanel);
	/** The Teeth & Eyelashes tools' sub-tool (the Head's and the Materials': 0 Teeth, 1 Eyelashes; Teeth first, and each tool keeps its own while the
	 *  page is open, as the Creator remembers a tool's last sub-tool). The jaw is open while a Teeth sub-tool shows (the show-teeth expression) */
	int32 GetTeethSubTool(EMwhPanel Tool) const;
	void SetTeethSubTool(EMwhPanel Tool, int32 SubTool);
	/** The Skin tool's Show Hands (the Creator's bShowHands, in its Hands & Feet): the Creator's open-palm pose held, then the Hands framing; off (or
	 *  another tool), the clip and the framing from before. As in the Creator it needs the rig: it is offered only while the face is rigged
	 *  (Rig & Animate) and the pose is in the preview's clips */
	bool IsShowHands() const { return bShowHands; }
	bool CanShowHands() const;
	void SetShowHands(bool bOn);
	const FMwhFaceLook& GetLook() const;
	void ChangeLook(const FMwhFaceLook& NewLook);
	const UMwhPresetLibrary* GetPresetLibrary() const { return PresetLibrary; }
	/** The preset's tile image (loaded on first use; null until it is there) */
	UTexture2D* GetPresetThumbnail(int32 Index);
	void ApplyPreset(int32 Index);
	int32 GetAppliedPreset() const { return AppliedPreset; }
	/** The preset being put together under the hold (its tile shows the download); INDEX_NONE: none */
	int32 GetLoadingPreset() const { return IsHolding() ? HoldPreset : INDEX_NONE; }
	/** The preset whose own download failed (its tile says so; the Retry is in the picture); INDEX_NONE: none */
	int32 GetFailedPreset() const { return FailedPreset; }
	int32 FindPreset(const FString& Name) const;
	bool IsSymmetric() const;
	void SetSymmetric(bool bOn);
	void RandomizeFace();
	void ResetFace();
	UTexture2D* GetToneSwatch() const;
	UTexture2D* GetIrisPicker();
	const UMwhSkinModel* GetSkinModel() const;
	/** A texture set, preset or other on-demand data is being fetched */
	bool IsSkinLoading() const;
	bool IsFetching() const;

	// The Creator's manipulator settings (UMetaHumanCharacterEditorMeshEditingToolProperties, shared here by Blend and Sculpt; the Blend
	// tool's Show Manipulators): the handles' size (a multiple of their world size, 0..5), the sculpt drag's speed (mwh.Sculpt.Speed,
	// 0.01..1), whether the other handles hide while one is dragged (the Creator's default: yes), and the Blend handles shown at all
	float ManipulatorSize = 1.f;
	bool bHideWhileDragging = true;
	bool bShowManipulators = true;
	float GetManipulatorSpeed() const;
	void SetManipulatorSpeed(float Speed);
	/** The face handle's region in plain words ("Nose", "Cheekbone (left)"): the face model's template places its 22 handles */
	static FString FaceRegionName(int32 Gizmo);

	/** The hair's shadow on skin and cloth from the lights' deep shadow maps (mwh.Stage.HairDeepShadows), on by hand in the quality menu */
	bool IsSmoothHairShadows() const;
	void SetSmoothHairShadows(bool bOn);

	// Round 5 (UI): the Creator's viewport toolbar (Preview Material, Environment, Camera, LOD, Rendering Quality, View Modes, Debug, Overlay), the
	// history of edits and the keys and mouse that go with them (Docs/UX_ROUND.md round 5, UI)
	enum class EPreviewMaterial : uint8 { Topology, Skin, Clay };
	EPreviewMaterial GetPreviewMaterial() const { return PreviewMaterial; }
	void SetPreviewMaterial(EPreviewMaterial Material);
	/** Back to the Skin material where another one is shown: what the Creator does when a preset is applied (the preset's own material) and when
	 *  its Skin, Eyes, Makeup or Head Model tool opens ("if the preview material is not Editable, make it Editable") */
	void ShowSkinMaterial();
	/** The Light Rig Rotation (-270..270 degrees), set from the Environment menu or turned by L + left-drag */
	float GetLightRotation() const;
	void SetLightRotation(float Degrees);
	/** The environment's background colour (the Creator's default: gray) */
	const FLinearColor& GetBackgroundColor() const { return BackgroundColor; }
	void SetBackgroundColor(const FLinearColor& Color);
	/** The lens: the horizontal field of view across the visible part (the Creator's 18 degrees), as a focal length on 36 mm film, the near
	 *  and far view planes (cm), and the camera menu's reset */
	float GetFocalLengthMm() const;
	void SetFocalLengthMm(float Mm);
	float GetLensFov() const;
	void SetLensFov(float Degrees);
	float GetNearPlane() const { return NearPlane; }
	/** The view's near clipping plane (the Creator's viewport: 1 cm unless its camera menu changes it; a game view has the engine's 10 cm until told) */
	void SetNearPlane(float Cm);
	void ResetLens();
	/** The camera menu's framings (the Creator's Face, Body, Far, Hands and Feet) */
	void FrameCreator(EMwhFraming InFraming);
	/** Turns the camera round the character to this yaw (90 front, 270 back), taking back the pan since the last framing */
	void TurnView(float NewYaw);
	/** Rendering quality profiles (0 Epic, 1 High, 2 Medium: scalability levels), the view mode (0 Lit, 1 Unlit, 2 Detail Lighting, 3 Lighting
	 *  Only, 4 Reflections), the debug bones, the hair's smooth shadow */
	int32 GetQualityProfile() const { return QualityProfile; }
	void SetQualityProfile(int32 Index);
	/** The skin textures' detail (the Rendering Quality menu's second section): 0 Auto, 1 2K, 2 4K; whether the 4k set is on the skin, why
	 *  Auto does not give it now ("" when it would), and the 4k fetch's sign ("4K skin: 12 of 49 MB") */
	int32 GetSkinDetail() const;
	void SetSkinDetail(int32 Detail);
	bool IsSkin4kShown() const;
	/** The camera is within the Creator's face framing's distance of the head (Auto skin 4K: its maps show only from there on) */
	bool IsCameraNearFace() const;
	FString GetSkin4kWhyNot() const;
	FString GetSkin4kStatus() const;
	int32 GetViewMode() const { return ViewModeChoice; }
	void SetViewMode(int32 Index);
	/** The Debug menu's Bones, one for the face's skeleton and one for the body's (the Creator's Face and Body sections) */
	bool bDebugFaceBones = false;
	bool bDebugBodyBones = false;
	/** The history: every edit the panel and the handles make is an entry the arrows and Ctrl+Z / Ctrl+Y step through */
	bool CanUndo() const { return UndoStack.Num() > 0; }
	bool CanRedo() const { return RedoStack.Num() > 0; }
	int32 NumUndo() const { return UndoStack.Num(); }
	int32 NumRedo() const { return RedoStack.Num(); }
	/** A step is taken once the edits before it have reached the models' committed states (pressed while one is on its way, it waits for it) */
	void Undo();
	void Redo();
	/** Called before an edit changes something: pushes what the character is now as the entry the next Undo returns to. bGeometry also keeps the
	 *  face's and the body's shapes (a handle drag, a blend, a randomize, a reset; a slider of the look keeps the look only). The same label
	 *  within a moment of the last (a dragged slider's steps) is one entry. */
	/** bWholeCharacter: an edit that replaces the character (an import): the entry keeps what it wears too, and undoing it puts the old
	 *  character together under a hold, as a preset is, so the picture and the camera follow it back */
	void BeginEdit(const FString& Label, bool bGeometry = false, bool bWholeCharacter = false);
	/** Every edit from here to EndHistoryGroup under one label is one entry of the history, however far apart (a colour picker's opening:
	 *  each of its controls begins its own bursts); an entry from before the group is never joined. bDiscard: the group put everything back
	 *  (the picker's Cancel), so its entries go. A group still open once no popup is (its popup went with a rebuilt panel) ends by itself */
	void BeginHistoryGroup();
	void EndHistoryGroup(bool bDiscard);
	/** The pointer is over the panel, the toolbar or one of its menus (a press there is not the viewport's) */
	bool IsOverUi() const;
	/** The Creator's Orbit Selection (Ctrl + Alt + left click): the orbit goes round the point of the character's mesh under the pointer
	 *  (the face's or the body's, whichever the ray meets first; the plane through the orbit's centre only where it meets neither) */
	void OrbitSelection(const FVector2D& Pixel);

	// Round 6 (tools): Head Transform's gizmo modes (Q W E R), Head Sculpt's landmarks, Align Neck to Body, Show Measurements, and more history
	enum class EGizmoMode : uint8 { ScreenSpace, Translate, Rotate, Scale };
	EGizmoMode GetGizmoMode() const { return GizmoMode; }
	void SetGizmoMode(EGizmoMode InMode);
	int32 GetSelectedGizmo() const { return SelectedGizmo; }
	/** The selected region's transform gizmo as it is on screen (Translate, Rotate or Scale mode): the controller places and picks it, the HUD
	 *  draws it. Parts: 0 to 2 the X, Y and Z axes (arrows, rings), 3 to 5 the XY, XZ and YZ planes, 6 the uniform scale box */
	struct FGizmoView
	{
		bool bShown = false;
		EGizmoMode Mode = EGizmoMode::Translate;
		FVector2D Origin = FVector2D::ZeroVector;
		FVector2D Tip[3] = { FVector2D::ZeroVector, FVector2D::ZeroVector, FVector2D::ZeroVector };
		FVector2D Plane[3][4] = {};
		TArray<FVector2D> Ring[3];
		int32 Hover = INDEX_NONE;
		int32 Active = INDEX_NONE;
	};
	const FGizmoView& GetGizmoView() const { return GizmoView; }
	/** The Creator's Align Neck to Body (Head Transform and Head Sculpt): the neck region reverted to the body's; one history step */
	void AlignNeckToBody();
	/** Show Measurements (Body Params): the pinned measurements' contours on the body, cyan, as the Creator draws them */
	bool bShowMeasurements = true;
	/** A camera command (a framing, the lens, a stored view, Orbit Selection), an environment change or a wardrobe change as a history step:
	 *  the next Undo puts the camera, the lighting or what is worn back (a drag of the camera is not a step: the pointer would fill the history) */
	void BeginCameraEdit(const FString& Label);
	void BeginEnvironmentEdit(const FString& Label);
	void BeginWardrobeEdit(const FString& Label);

	// Blend
	int32 GetBlendSlot(int32 Slot) const { return BlendSlots.IsValidIndex(Slot) ? BlendSlots[Slot] : INDEX_NONE; }
	void SetBlendSlot(int32 Slot, int32 Preset);
	int32 ActiveBlendSlot = 0;
	/** The Creator's blend option: 0 proportions, 1 features, 2 both */
	uint8 BlendOption = 2;
	bool bBlendAllRegions = false;
	struct FBlendView
	{
		bool bActive = false;
		/** A body region's blend (the circle says "towards a body") */
		bool bBody = false;
		FVector2D Center = FVector2D::ZeroVector;
		FVector2D Handle = FVector2D::ZeroVector;
		float Radius = 0.f;
		TArray<float> Weights;
	};
	const FBlendView& GetBlendView() const { return BlendView; }
	/** Where the circle's preset items sit, unit directions in screen space (y down): top, lower left, lower right */
	static FVector2D BlendItemDirection(int32 Item);
	/** The three slots hold characters (face and body) for both blend panels, as the Creator's blend tool does: a head handle blends
	 *  the face towards their faces, a body handle the body towards their bodies. Until the visitor picks others the first time a blend
	 *  panel opens it fills them with three contrasting presets, so a handle dragged at once does something (UX round) */
	bool HasBlendPreset() const { return BlendSlots.ContainsByPredicate([](int32 Slot) { return Slot != INDEX_NONE; }); }
	void ClearBlendSlot(int32 Slot) { SetBlendSlot(Slot, INDEX_NONE); ActiveBlendSlot = Slot; }
	void EnsureDefaultBlendSlots();

	// The body
	/** The body's blend type, the Creator's (0 skeleton, 1 shape, 2 both); the slots are the head blend's */
	uint8 BodyBlendOption = 2;
	/** The region name of a body handle in plain words ("Chest", "Glutes", "Upper arm (left)"), empty for a face handle or an unknown one */
	FString GetHandleLabel(int32 Handle) const;
	/** Frames a body region so its handle is on screen: the camera turns to the side the handle is on (Glutes and Back: from behind) */
	void FocusBodyRegion(const FString& Region);
	/** A short message over the viewport ("Put a preset in a slot first"), shown for a few seconds */
	void ShowToast(const FString& Text, double Seconds = 3.5);
	const FString& GetToast() const { return Toast; }
	/** A handle the Glutes / Chest buttons just turned the camera to: it pulses for a moment (INDEX_NONE: none) */
	int32 GetPulseHandle() const { return FPlatformTime::Seconds() < PulseUntil ? PulseHandle : INDEX_NONE; }
	/** 1 .. 0 over the pulse's time, for the HUD's ring */
	float GetPulsePhase() const { return float(FMath::Clamp((PulseUntil - FPlatformTime::Seconds()) / 2.5, 0.0, 1.0)); }
	bool IsToastShown() const { return !Toast.IsEmpty() && FPlatformTime::Seconds() < ToastUntil; }
	/** A preset's body only (its face stays) */
	void ApplyBodyPreset(int32 Index);
	/** Measurement sliders: the range shown (the model's, widened by the multiplier when unlocked) */
	bool bBodyRangesUnlocked = false;
	float BodyRangeMultiplier = 2.5f;
	void BodyRange(const struct FMwhBodyConstraint& C, float& OutMin, float& OutMax) const;
	/** A measurement slider drag: it pins the measurement at the slider's value; a pin toggle is one step */
	bool BeginBodyMeasurement();
	void ChangeBodyMeasurement(int32 Constraint, float Value);
	void EndBodyMeasurement();
	void PinBodyMeasurement(int32 Constraint, bool bPinned);
	/** A group's pin (the Creator's header check box): the measurements together, one step */
	void PinBodyMeasurements(const TArray<int32>& Constraints, bool bPinned);
	int32 FindBodyConstraint(const FString& Name) const;
	/** Frames the camera on the face or the whole body. bRotate turns the camera to the front as well (the Creator's F key and its
	 *  camera menu: FocusOnSelectedFrame with bInRotate); a panel's own framing keeps the rotation (its focus request does not rotate) */
	void FrameCamera(bool bBody, bool bRotate = false);
	/** The F key and the viewport's Face / Body buttons: the framing turned to the front; the body is fetched first if it is not there
	 *  (the view goes to it once it is) */
	void FocusFrame(bool bBody);

	// The preview
	/** The Creator's framings: its field of view and its FocusOnFace / FocusOnBody boxes, from the front */
	void FrameView(EMwhFraming Framing);
	EMwhFraming GetFraming() const { return Framing; }
	/** The lighting environment (UMwhStageSubsystem::EnvironmentNames) */
	void SetEnvironment(int32 Index);
	int32 GetEnvironment() const;
	bool IsEnvironmentLoading() const;

	// Hair & Clothing
	/** Wears a wardrobe item (Slot: EMwhGroomSlot, INDEX_NONE for the outfit; an empty name takes it off) */
	void WearItem(int32 Slot, const FString& Name);
	/** A wardrobe tile or colour picker image (loaded on first use; null until it is there) */
	UTexture2D* GetWardrobeImage(const TSoftObjectPtr<UTexture2D>& Image);
	/** A tile image that could not be loaded (it is asked for again a while later) */
	bool IsWardrobeImageFailed(const TSoftObjectPtr<UTexture2D>& Image) const;

	// Import and export (Docs/IMPORT_EXPORT.md)
	/** Files a visitor gave (the picker, a drop) or a script named: what they are is decided; the import then starts, held like a preset
	 *  (the character on screen stays until the imported one is complete). Skipped: what the page left out (by extension and count) */
	void ImportFiles(TArray<FMwhFile>&& Files, const FString& Skipped = FString());
	/** Opens the browser's file picker (bFolder: its folder picker); its files go to ImportFiles */
	void PickImportFiles(bool bFolder);
	bool IsImporting() const { return ImportJob.IsValid() || bFilesReading; }
	/** What is exported: one kind of the Export tab's tools. Directory: where a native run or a script writes the files (a web page
	 *  downloads them instead) */
	struct FExportOptions
	{
		enum class EKind : uint8 { Character, Dcc, Dna, Geometry, Textures };
		EKind Kind = EKind::Character;
		bool bDnaHead = true;
		bool bDnaBody = true;
		bool bGeometryHead = true;
		bool bGeometryBody = true;
		bool bGeometryMerged = false;
		FString Directory;
	};
	void StartExport(const FExportOptions& Options);
	bool IsExporting() const { return ExportJob.IsValid(); }
	/** The importer's and the exporter's last message in plain words (what was read, what was left out, or why not), and whether it went wrong */
	const FString& GetIOMessage() const { return IOMessage; }
	bool IsIOMessageError() const { return bIOError; }
	/** The message is the importer's (shown on the Import panel), not the exporter's (the Export panel) */
	bool IsIOMessageFromImport() const { return bIOFromImport; }
	/** What a running import or export is doing now, with its seconds ("Importing Name: fitting the head, 12 s"); empty when none */
	FString GetIOStatus() const;
	/** The character as a document (face and body states, look, wardrobe, light rotation, name): what a .mwh holds */
	bool CaptureDocument(FMwhCharacterDocument& OutDocument) const;

	// A character as a link (MwhShareLink, Export > Character File): the edits from the last preset applied, in the address's fragment
	/** Makes the link of the character as it is now, against the last preset applied (ShareError says why not, when it cannot); a frame later,
	 *  so the panel shows that it is being made (a long one takes a moment) */
	void MakeShareLink();
	/** Puts the link on the clipboard (Copy Link): only one of the character as it is now */
	void CopyShareLink();
	/** The link made last (empty: none, or being made), its length in characters, and whether it is too long to share (a file instead) */
	const FString& GetShareLink() const { return ShareLink; }
	bool IsShareLinkLong() const { return ShareLink.Len() > MwhShareLinkLong; }
	const FString& GetShareError() const { return ShareError; }
	bool IsMakingShareLink() const { return bShareMaking; }
	/** Whether the link made last is of the character as it is now (no edit, undo, redo, preset or import since) */
	bool IsShareLinkCurrent() const { return !ShareLink.IsEmpty() && ShareLinkEdits == CharacterEdits; }
	static constexpr int32 MwhShareLinkLong = 300;

	// S0 (Docs/S0_RELEASE.md)
	/**
	 * The hold: while a preset is put together (its face, skin, grooms, body and outfit fetched and applied piece by piece), the
	 * viewport keeps showing the last complete character, frozen (a capture of the frame before the change), under the loading
	 * sign; the new character shows at once when every piece is on and its textures are in. A partial or mixed character is
	 * never on screen. The camera's framing follows the new character's head (a preset's body moves it).
	 */
	UTexture2D* GetHoldTexture() const { return HoldTexture; }
	bool IsHolding() const { return HoldSince >= 0.0; }
	/** A hold over a change that leaves the face where it is (the body's first arrival): the handles stay drawn and no sign shows */
	bool IsHoldQuiet() const { return IsHolding() && bHoldQuiet; }
	/** This frame is read back for the hold: the HUD draws nothing into it */
	bool IsHoldCapturePending() const { return bHoldCapturePending; }
	const FString& GetHoldLabel() const { return HoldLabel; }
	double GetHoldSeconds() const;
	/** The whole preset's download as one figure, "x of y MB" over every piece, the finished ones included (a piece that ends keeps its
	 *  size in both; a piece asked for later, as the outfit's size is once the body is evaluated, adds to y) */
	FString GetHoldBytesText() const;
	/** The same as a fraction, 0 to 1; below 0 while no size is known yet */
	float GetHoldFraction() const;
	/** Seconds since anything the hold waits for moved (a byte in, a piece done); 0 when it moved just now */
	double GetHoldIdleSeconds() const;
	/** Every piece of the character on screen and settled: nothing loading, fetching, fitting or being evaluated */
	bool IsCharacterSettled() const;
	/** A failed download the visitor can try again (shown where the loading sign is, with a Retry button); empty: none */
	FString GetFailureText() const;
	void RetryFailure();
	/** The web's mobile renderer runs (the page could not start the desktop tier): the notice was dismissed */
	bool IsSimplifiedView() const;

	// Review round 1 (Docs/REVIEW1_FIXES.md)
	/**
	 * The first complete view was declared (the face model ready, the face on screen, nothing loading). Until then the panel is
	 * covered (its tiles do nothing: a pick before it would start a preset's downloads beside the start-up set, and show the
	 * character piece by piece), and a preset a script asks for waits for it (QueuedPreset).
	 */
	bool IsViewReady() const { return bFirstViewDone || bStartValve; }
	int32 GetQueuedPreset() const { return QueuedPreset; }
	/**
	 * A start that cannot finish: the host refused a file of the game for good (the data worker's report, MwhPage), and the first
	 * view is still not there. Empty when none, or while the engine may still go on (the file problem is shown 15 s after it
	 * was first reported, and goes away if the start finishes after all).
	 */
	FString GetStartFailureText() const;
	/** The adapter's name for the simplified-view card, and the card's second action */
	void TryFullView() const;

protected:
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;
	virtual void SetupInputComponent() override;
	virtual void PlayerTick(float DeltaTime) override;

private:
	/** What the pointer is doing: pressed on a handle that cannot start yet, dragging one, or moving the camera */
	enum class EMode : uint8 { None, PendingHandle, Handle, Orbit, Pan, Zoom, Light, Transform };

	// Round 6 (tools): the Move tool's gizmo modes on the selected region, and Head Sculpt's landmark clicks
	EGizmoMode GizmoMode = EGizmoMode::ScreenSpace;
	int32 SelectedGizmo = INDEX_NONE;
	FGizmoView GizmoView;
	FVector GizmoOrigin = FVector::ZeroVector;
	FVector GizmoAxes[3] = { FVector::ForwardVector, FVector::RightVector, FVector::UpVector };
	/** The held part's start: the axis parameter or the plane point under the pointer, the angle swept so far, the pointer's press */
	double GizmoStartParam = 0.0;
	FVector GizmoStartHit = FVector::ZeroVector;
	FVector GizmoStartOrigin = FVector::ZeroVector;
	double GizmoLastAngle = 0.0;
	double GizmoAccumAngle = 0.0;
	FVector2D GizmoPressPixel = FVector2D::ZeroVector;
	/** The page harness reads where the handles are on screen from the line this writes (UE_RUN MWH_HANDLES): when the set of handles shown
	 *  changes (the panel, their number, the picked region, the gizmo mode) and a moment after a drag ends */
	uint32 LastHandlesKey = 0;
	double HandlesLogAfter = -1.0;
	double LastHandlesLogTime = 0.0;
	void LogHandlesIfChanged();
	void UpdateGizmoView();
	int32 PickGizmoPart(const FVector2D& Pixel) const;
	bool StartGizmoDrag(int32 Part, const FVector2D& Pixel);
	void MoveGizmoDrag(const FVector2D& Pixel);
	void EndGizmoDrag();
	/** Q W E R: the Move tool's modes */
	void OnGizmoKey(FKey Key);

	void OnLeftPressed();
	/** The right button zooms, the middle one pans */
	void OnCameraButtonPressed(FKey Button);
	void OnButtonReleased(FKey Button);
	void OnWheel(FKey Key);
	void OnRandomize();
	void OnReset();
	void OnToggleSymmetry();
	void OnFocusKey();
	/** The number keys: 1 to 6 frame the camera (Face, Head, Chest, Torso, Body, Feet); with Alt, 1 to 4 go back to a stored view, and with
	 *  Ctrl (the Creator's key; a browser keeps Ctrl+digit for its tabs) or Shift+Alt they store the view */
	void OnNumberKey(FKey Key);
	void OnBookmarkKey(int32 Slot, bool bStore);

	/** A camera drag (the Creator's mouse map: left orbits, middle pans, right zooms) starts or ends */
	void BeginCameraDrag(EMode DragMode);
	void EndPointerDrag();

	/** Places the camera (snapped: the goal at once; otherwise the shown camera follows the goal, damped) and the stage's lights with it */
	void UpdateCamera(float DeltaTime);
	/** From now on the camera follows the goal damped (the visitor's input), until a script takes over */
	void SmoothCamera() { bSmoothView = true; }
	/** The shown camera is the goal at once (a character that changed under a frozen frame; a script) */
	void SnapCamera();
	/** The camera's own matrices for this frame (the engine's cached view is one frame behind the camera moved in this tick) */
	bool ProjectToScreen(const FVector& World, FVector2D& Out, float& OutDepth) const;
	void UpdateHandles();
	bool MousePixel(FVector2D& Out) const;
	int32 PickHandle(const FVector2D& Pixel) const;
	bool RayToPlane(const FVector2D& Pixel, const FVector& PlanePoint, const FVector& PlaneNormal, FVector& OutHit) const;
	/** The lighting environments' subsystem (null without a world) */
	UMwhStageSubsystem* GetStage() const;

	bool StartHandleDrag(int32 Gizmo, const FVector2D& Pixel);
	void MoveHandleDrag(const FVector2D& Pixel);
	void EndHandleDrag();

	/** Blend: the circle sits around the pressed handle (the Creator's: 9 cm round it, in the plane facing the camera). A face handle
	 *  blends the face towards the slots' faces, a body handle the body towards their bodies; bAllRegions (Shift) every region of
	 *  that kind; bBoth (Shift+Ctrl) the whole body while dragging and the whole face with the same weights on release */
	bool StartBlendDrag(int32 Handle, const FVector2D& Pixel, bool bAllRegions, bool bBoth = false);
	void MoveBlendDrag(const FVector2D& Pixel);
	void EndBlendDrag();
	/** Shift+Ctrl's second half: the face's blend with the drag's weights, once the body's is committed */
	void TickBlendBoth();
	bool BlendPresetsReady() const;
	/** The blend slots' face states (bBody: body states), null where a slot holds none; whether any slot holds one */
	bool GetBlendStates(bool bBody, TArray<TSharedPtr<const TArray<uint8>>>& OutStates) const;
	/** The handles the panel shows (the face's, then on the Blend panel the body's), world space */
	const TArray<FVector>& HandleWorldPositions() const;
	/** The circle's radius in viewport pixels: 9 cm at the handle's depth, as the Creator's blend circle (kept usable on screen) */
	float BlendCircleRadius(int32 Handle) const;
	/** The horizontal shift of the picture's centre (normalised device units): the character is centred in the part of the window
	 *  beside the panel, as in the Creator's viewport */
	float ViewCentreShift() const;
	/** The part of the window the 3D view is seen in (viewport pixels across): the window beside the panel */
	float VisibleWidth() const;
	/** The camera's horizontal field of view across the whole window for a lens across the visible part (the Creator's 18 degrees span
	 *  its own viewport, beside its panel) */
	float CanvasFov(float Lens) const;
	/** tan of half the vertical field of view (the same on the whole window and on its visible part) */
	double TanHalfVertical() const;
	/** A distance given for the 30-degree lens over the window (the older framing scripts), at the camera's lens now: the same picture */
	float AtEditLensDistance(float Distance30) const;
	/** The Creator's framings (FocusOnFace / FocusOnBody, fitted as FocusViewportOnBox fits them in a viewport of the visible size).
	 *  HeadBounds: the face's GetHeadBounds when the caller has it (it reads every head vertex) */
	bool CreatorFraming(EMwhFraming InFraming, FVector& OutTarget, float& OutDistance, const FBox* HeadBounds = nullptr) const;

	/** Loads a preset asset (async) and runs Then with it */
	void WithPreset(int32 Index, TFunction<void(UMwhFacePreset*)> Then);

	void BeginHold(const FString& Label, TFunction<void()> Then, bool bQuiet = false);
	void RequestHoldCapture();
	void OnHoldCaptured(int32 Width, int32 Height, const TArray<FColor>& Pixels);
	void TickHold();
	void EndHold(const TCHAR* Why);
	/** The camera on the character again after a Shift+Ctrl blend changed the body's height (its glide, not a snap) */
	void TickReframeAfterBlendBoth();
	/** The look that belongs to the Run clip only: a soft front fill (mwh.Stage.RunFill) that eases in and out with the run */
	void UpdateRunLook();
	float AppliedRunFill = 0.f;
	/** Puts the camera back on the character after it moved: the last framing again, or (after an orbit) the same offset */
	void FollowCharacter(const FVector& EyesBefore, bool bSnap = true);
	void TickStartup();
	void BuildNotices();

	void RunScript(float DeltaTime);
	bool StartScriptStep(const FString& Line);
	void TakeShot(const FString& Name);
	bool SetLookField(const FString& Path, const FString& Value);
	void DumpLook(const FString& Name) const;

	UPROPERTY(Transient)
	TObjectPtr<ACameraActor> OrbitCamera;

	UPROPERTY(Transient)
	TObjectPtr<UMwhPresetLibrary> PresetLibrary;

	UPROPERTY(Transient)
	TMap<int32, TObjectPtr<UMwhFacePreset>> LoadedPresets;

	UPROPERTY(Transient)
	TMap<int32, TObjectPtr<UTexture2D>> LoadedThumbnails;

	// Import and export (MwhSculptIO.cpp)
	struct FImportJob;
	struct FExportJob;
	TSharedPtr<FImportJob> ImportJob;
	TSharedPtr<FExportJob> ExportJob;
	FString CharacterName = TEXT("MetaHuman");
	/** Imports that have ended (done or failed), for a script that waits for a drop made by the page's test harness (mwh.waitimport) */
	int32 ImportsFinished = 0;
	FString IOMessage;
	bool bIOError = false;
	bool bIOFromImport = false;
	/** The page's files are being read into memory (PollFiles) */
	bool bFilesReading = false;
	FString FilesProgress;
	void TickIO();
	void FinishImport(FString Message, bool bError);
	void FinishExport(FString Message, bool bError);
	void TickImportJob();
	void TickExportJob();
	void SetIOMessage(const FString& Message, bool bError, bool bFromImport);
	/** The script verbs mwh.import <paths> and mwh.export <kind> [<directory>] (native runs and the test harness) */
	bool RunIOVerb(const FString& Verb, const TArray<FString>& Words);

	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> IrisPicker;

	UPROPERTY(Transient)
	TMap<FSoftObjectPath, TObjectPtr<UTexture2D>> WardrobeImages;

	// The hold (S0)
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> HoldTexture;
	FString HoldLabel;
	double HoldSince = -1.0;
	bool bHoldQuiet = false;
	double HoldSettledSince = -1.0;
	FVector HoldEyes = FVector::ZeroVector;
	bool bHoldCapturePending = false;
	/** The frozen frame is not asked for yet: the face is not on screen yet (RequestHoldCapture once it is) */
	bool bHoldCaptureWaitsForFace = false;
	double HoldCaptureAskedAt = 0.0;
	TFunction<void()> HoldThen;
	FDelegateHandle HoldShotHandle;
	/** The hold's progress: what it waits for (bytes in, pieces still on their way) when it last changed, and when */
	uint64 HoldProgressKey = 0;
	double HoldProgressAt = -1.0;
	/** Nothing the hold waits for moved for HoldStuckSeconds: shown as a failure with its Retry (never the partial character) */
	bool bHoldStuck = false;
	/** The hold's download figure: the bytes of the pieces that finished, and what the pieces on their way had in and wanted at the last tick */
	int64 HoldFinishedBytes = 0;
	int64 HoldLastLoaded = 0;
	int64 HoldLastTotal = 0;
	/** The camera was last placed by a framing (FrameView or FrameCamera), not moved by the visitor since */
	bool bCameraFramed = true;
	bool bLastFramingView = false;
	/** How far the visitor's pans have moved the look-at since the camera was last placed by a framing (Front and Back take it back) */
	FVector PanOffset = FVector::ZeroVector;
	uint8 FollowBodyStatus = 0;
	FVector FollowEyes = FVector::ZeroVector;
	/** A Shift+Ctrl blend (the head and the body together) ended: once both are committed the camera follows the head where the body's height
	 *  moved it (the eyes as they were when the drag started) */
	bool bReframeAfterBlendBoth = false;
	FVector BlendBothEyes = FVector::ZeroVector;
	// The start (S0): the first complete view, the page's URL script, the notices
	bool bFirstViewDone = false;
	/** A preset asked for before the first view (a script's pick, never a tile's: the panel is covered): applied when the view is ready */
	int32 QueuedPreset = INDEX_NONE;
	/** The start's own preset (mwh.Start.Preset) was asked for, or a script's URL took the start over: it is asked for once, after the first view */
	bool bStartPresetHandled = false;
	bool bUrlScriptStart = false;
	/** The panel opened although the first view was not declared (the face model was ready for 30 s): see TickStartup */
	bool bStartValve = false;
	bool bStartFailureLogged = false;
	double FaceReadySince = -1.0;
	/** When the page first reported a refused file of the game (seconds, FPlatformTime; negative: none yet) */
	mutable double StartProblemSince = -1.0;
	bool bTierNoticeShown = false;
	bool bTierNoticeDismissed = false;
	TSharedPtr<SWidget> NoticeRoot;
	/** A preset whose own asset could not be loaded (its index; INDEX_NONE: none) */
	int32 FailedPreset = INDEX_NONE;

	TMap<FSoftObjectPath, TSharedPtr<FStreamableHandle>> WardrobeImageLoads;
	TMap<FSoftObjectPath, double> WardrobeImageFailedAt;
	int32 ShownWardrobeRevision = -1;

	mutable TWeakObjectPtr<AMwhLiveFace> CachedFace;

	// Orbit camera: Target, Yaw, Pitch and Distance are where the camera is going; the shown camera (View*) follows them damped
	FVector Target = FVector(0.0, 0.0, 160.0);
	bool bTargetFromFace = false;
	float Yaw = 90.0f;
	float Pitch = 0.0f;
	float Distance = 115.0f;
	FVector ViewTarget = FVector(0.0, 0.0, 160.0);
	float ViewYaw = 90.0f;
	float ViewPitch = 0.0f;
	float ViewDistance = 115.0f;
	bool bSmoothView = false;
	/** The cursor the engine was last asked to show (EMouseCursor::Type) */
	TEnumAsByte<EMouseCursor::Type> AppliedCursor = EMouseCursor::Default;
	float FieldOfView = 30.0f;
	EMwhFraming Framing = EMwhFraming::Face;
	/** The webcam's Full body drove the body last tick (its start widens the whole-body framing once) */
	bool bWasMocapDriving = false;
	/** A camera placed in the world (mwh.camera: a Creator capture's recorded camera), until a framing or an orbit */
	bool bAbsoluteCamera = false;
	FVector AbsoluteLocation = FVector::ZeroVector;
	FRotator AbsoluteRotation = FRotator::ZeroRotator;
	bool bPreviewLibraryShown = false;

	// Pointer interaction
	EMode Mode = EMode::None;
	/** The mouse button that started the current drag */
	FKey DragButton;
	/** The Creator's camera bookmarks (Ctrl+1..4 stores, 1..4 recalls): target, yaw, pitch, distance */
	struct FBookmark { FVector Target; float Yaw; float Pitch; float Distance; };
	TArray<TOptional<FBookmark>> Bookmarks;   // (four, sized in the constructor)
	bool bFocusBody = false;
	bool bBlendDrag = false;
	int32 PressGizmo = INDEX_NONE;
	FVector2D PressPixel = FVector2D::ZeroVector;
	FVector2D LastPixel = FVector2D::ZeroVector;
	FVector DragPlanePoint = FVector::ZeroVector;
	FVector DragPlaneNormal = FVector::ForwardVector;
	FVector DragStartHit = FVector::ZeroVector;

	TArray<FHandle> Handles;
	/** How many of the handles are the face's (the body's follow on the Blend panel) */
	int32 NumFaceHandles = 0;
	mutable TArray<FVector> HandleWorld;
	int32 HoverGizmo = INDEX_NONE;
	/** The viewport toolbar's box (handles under it are neither drawn nor picked) */
	FBox2D ToolbarRect = FBox2D(ForceInit);
	float UiScale = 1.0f;
	bool bHudShown = true;
	bool bOverlayShown = true;
	bool bShowFps = true;
	bool bShowStats = false;

	// Round 5 (UI). A new character opens in Topology, as the Creator's (EMetaHumanCharacterSkinPreviewMaterial::Default); a preset, an import and a
	// look tool show the skin (ShowSkinMaterial)
	EPreviewMaterial PreviewMaterial = EPreviewMaterial::Topology;
	bool bStartMaterialShown = false;
	FLinearColor BackgroundColor = FLinearColor::Gray;
	float NearPlane = 1.f;
	int32 QualityProfile = 0;
	int32 ViewModeChoice = 0;
	/** One entry of the history: what the character was before an edit (the look; with bGeometry the face's and body's states too) */
	struct FHistoryEntry
	{
		FString Label;
		/** The entry's own number (an import that fails takes back only the entry it pushed; the shapes read on the models' task find their entry) */
		int32 Id = 0;
		bool bGeometry = false;
		/** The face's and the body's shapes are still being read on the models' task (an edit before this one was on its way to them) */
		bool bStatesPending = false;
		/** The preset the character was (the Presets panel's highlight), INDEX_NONE for an edited or imported one */
		int32 Preset = INDEX_NONE;
		/** The wardrobe too (what it wears), for an edit that replaces the whole character */
		bool bWholeCharacter = false;
		FMwhFaceLook Look;
		TArray<uint8> FaceState;
		TArray<uint8> BodyState;
		FMwhWardrobeSettings Wardrobe;
		double At = 0.0;
		/** Round 6: the entry also holds what it wears (a wardrobe step), the lighting (an environment step) or the camera (a camera step) */
		bool bWardrobe = false;
		bool bEnvironment = false;
		bool bCamera = false;
		int32 Environment = 0;
		float LightRotation = 0.f;
		FLinearColor Background = FLinearColor::Gray;
		FVector CameraTarget = FVector::ZeroVector;
		float CameraYaw = 0.f;
		float CameraPitch = 0.f;
		float CameraDistance = 0.f;
		float CameraLensFov = 18.f;
		EMwhFraming CameraFraming = EMwhFraming::Face;
		bool bCameraBody = false;
	};
	/** A step is being put back: no entry is made by what it changes */
	bool bRestoringHistory = false;
	/** Pushes an entry of the given kind (Kind: 0 wardrobe, 1 environment, 2 camera); the steps of one burst of the same label are one entry */
	void PushKindEntry(const FString& Label, int32 Kind);
	/** Fills what an entry's kind holds (the wardrobe, the lighting, the camera) from the character as it is now */
	void CaptureKindState(FHistoryEntry& Entry) const;
	TArray<FHistoryEntry> UndoStack;
	TArray<FHistoryEntry> RedoStack;
	int32 NextHistoryId = 1;
	/** BeginHistoryGroup: the id of the group's first entry (entries from it on are the group's), and whether it is open */
	int32 HistoryGroupFrom = 0;
	bool bHistoryGroup = false;
	/** The same label joins the last entry: within a moment of it, or always inside an open group (never across the group's start) */
	bool JoinsLastEntry(const FHistoryEntry& Last, const FString& Label, double Now, double Window) const;
	/** Undo (true) and Redo (false) presses waiting for the models to settle, oldest first, and since when the first one waits */
	TArray<bool> QueuedHistorySteps;
	double QueuedHistorySince = -1.0;
	/** An edit is still on its way to the committed states (queued, on the models' task, being uploaded, a drag held, a hold): a step waits */
	bool IsHistoryBusy() const;
	/** Takes the waiting steps, one per frame, each once the models are idle again */
	void TickHistory();
	/** The entry that replaces the character with an entry's state (after pushing the current one onto the other stack); false if nothing was done */
	bool StepHistory(TArray<FHistoryEntry>& From, TArray<FHistoryEntry>& To);
	FHistoryEntry CaptureHistory(const FString& Label, bool bGeometry, bool bWholeCharacter = false) const;
	/** Reads an entry's shapes on the models' task, after the edits queued before it (bStatesPending) */
	void RequestHistoryStates(FHistoryEntry& Entry);
	void RestoreHistory(const FHistoryEntry& Entry);
	/** Pushes an entry onto the undo stack (a new edit: the redo stack goes), at most MaxHistoryEntries */
	void PushHistory(FHistoryEntry&& Entry);
	TSharedPtr<SMwhViewportBar> ViewportBar;
	TSharedPtr<SWidget> TooltipRoot;
	/** L + left-drag turns the light rig: the pointer's x when the drag began and the rotation then */
	float LightDragStartRotation = 0.f;
	float LightDragStartX = 0.f;
	void OnUndoKey();
	void OnRedoKey();
	void OnToggleFpsKey() { SetFpsShown(!bShowFps); }
	void OnToggleStatsKey() { SetStatsShown(!bShowStats); }

	// The panel
	EMwhPanel Panel = EMwhPanel::Presets;
	/** The sub-tool of Head > Teeth & Eyelashes and of Materials > Teeth & Eyelashes (GetTeethSubTool) */
	int32 TeethSubTools[2] = { 0, 0 };
	/** A Teeth sub-tool is the one shown (its panel open and Teeth picked): the Creator opens the jaw then */
	bool IsTeethSubToolShown() const;
	/** The show-teeth expression follows a Teeth sub-tool being shown (bWasTeeth: whether one was before the change) */
	void SyncTeethExpression(bool bWasTeeth);
	/** Show Hands: on, what it put back when it goes off (the framing, the preview's face and body clips), and when it frames the hands (the
	 *  Creator waits for its pose to settle, at least 0.3 s) */
	bool bShowHands = false;
	/** (the framing before: a framing of the Camera menu or the keys, or a tool's own face or body framing) */
	bool bPreShowHandsFramingView = false;
	bool bPreShowHandsFocusBody = false;
	EMwhFraming PreShowHandsFraming = EMwhFraming::Face;
	int32 PreShowHandsFaceClip = INDEX_NONE;
	int32 PreShowHandsBodyClip = INDEX_NONE;
	double ShowHandsFrameAt = 0.0;
	TSharedPtr<SMwhCreatorPanel> PanelWidget;
	TSharedPtr<SWidget> PanelRoot;
	int32 AppliedPreset = INDEX_NONE;
	int32 WantedPreset = INDEX_NONE;
	// the character link: the one made, and one the page was opened with (decoded once its preset is there, then imported as a file is)
	FString ShareLink;
	FString ShareError;
	/** Make Link asked (the frame it was asked in): the link is built two frames on */
	bool bShareMaking = false;
	uint64 ShareAskedFrame = 0;
	/** Counts the character's changes (an edit, an undo or redo, a preset, an import); the link made last is of the count it was made at */
	int32 CharacterEdits = 0;
	int32 ShareLinkEdits = -1;
	void BuildShareLink();
	/** A link's character decoded: its face state written again by the face model (the link leaves out what the model derives), then imported */
	void FinishOpeningShareLink(FMwhCharacterDocument& Opened, bool bFaceRewritten);
	bool bShareCodeTaken = false;
	TArray<FMwhFile> PendingShareImport;
	/** A link's base: the character the app starts with (its look, wardrobe and light; its states, the body's once it is there), and the
	 *  last preset's states as this build writes them once it is applied (its index) */
	FMwhCharacterDocument StartDocument;
	TArray<uint8> StartFaceState, StartBodyState;
	TArray<uint8> PresetFaceState, PresetBodyState;
	int32 PresetStatesOf = INDEX_NONE;
	/** A link being opened: its code, waiting for its preset to be applied (INDEX_NONE: none) */
	FString OpeningShareCode;
	int32 OpeningSharePreset = INDEX_NONE;
	void OpenShareLink(const FString& Code);
	void TickShareLink();
	/** The base a link is made against: the preset applied last (INDEX_NONE: the start character), false while its states are not there */
	bool ShareBase(int32 Index, FMwhCharacterDocument& OutBase) const;
	/** The preset the hold puts together (a hold for anything else: INDEX_NONE) */
	int32 HoldPreset = INDEX_NONE;
	TArray<int32> BlendSlots = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
	FString Toast;
	double ToastUntil = 0.0;
	int32 PulseHandle = INDEX_NONE;
	double PulseUntil = 0.0;
	bool bDefaultSlotsFilled = false;
	bool bBodyBlendDrag = false;
	/** Shift+Ctrl: the whole body blended while dragging; the whole face takes the same weights once the body is done */
	bool bBlendBoth = false;
	TOptional<TArray<float>> PendingFaceBlend;
	/** The F key or the Body button asked for the body before it was there: framed (turned to the front) once it is */
	bool bBodyFrameRotate = false;
	/** mwh.Input.Trace: the first camera move of a drag is logged with the page's clock, then the frame's render-thread and present times */
	uint64 TraceFrame = 0;
	/** A measurement drag: every constraint's pin and target as the drag sees them */
	TArray<bool> BodyDragActive;
	TArray<float> BodyDragTargets;
	bool bBodyMeasuring = false;
	bool bBodyFramed = false;
	/** A body panel opened on a view that is not the body's: the body is framed once it is there (any framing since, the F key's or a
	 *  view button's, settles it) */
	bool bBodyFramePending = false;
	uint8 ShownBodyStatus = 0;
	FBlendView BlendView;
	TMap<int32, TSharedPtr<FStreamableHandle>> PresetLoads;
	TMap<int32, TSharedPtr<FStreamableHandle>> ThumbnailLoads;
	TSharedPtr<FStreamableHandle> IrisPickerLoad;

	// Script: one step at a time; a step ends when its own work is done and the face is idle
	TArray<FString> Script;
	struct FStep
	{
		FString Verb;
		double Start = 0.0;
		double Duration = 0.0;
		int32 Gizmo = INDEX_NONE;
		/** The handle the drag starts on (a whole blend: any handle on screen) */
		int32 Handle = INDEX_NONE;
		FVector2D From = FVector2D::ZeroVector;
		FVector2D To = FVector2D::ZeroVector;
		bool bDragStarted = false;
		bool bReleased = false;
		bool bBlend = false;
		/** drag: a body region in the body's blend circle */
		bool bBody = false;
		int32 FramesAfter = 0;
		/** drag: a shot taken at the end of the motion while the handle is still held (the live LOD0 state) */
		FString HoldShot;
		double HoldUntil = 0.0;
		/** fps, tonesweep: frame times and tone update times (ms) over the step */
		FString Tag;
		TArray<double> FrameMs;
		TArray<double> ToneMs;
		/** fps: the CPU hair solvers' frames over the step (the browser): the largest and the summed groom solve (wall time on the
		 *  workers), the game thread's share (ms), the highest quality level, the grooms simulated */
		TArray<double> SimMaxMs;
		TArray<double> SimSumMs;
		TArray<double> SimGameMs;
		TArray<double> SimRenderWaitMs;
		int32 SimQuality = 0;
		int32 SimGrooms = 0;
		/** fps: the secondary motion's frames (ms): the soft tissue's solve on its worker, the game thread's part and the end-of-frame
		 *  wait, the limb fix in the body's animation, the garment's Chaos cloth (its own measure), and the most cloth particles */
		TArray<double> SecFleshMs;
		TArray<double> SecGameMs;
		TArray<double> SecWaitMs;
		TArray<double> SecLimbMs;
		TArray<double> SecClothMs;
		int32 SecClothParticles = 0;
		/** fps: the tissue's largest displacement over the step (cm), and whether the secondary motion was on in any frame */
		float SecMaxCm = 0.f;
		bool bSecActive = false;
		/** bodyset: the measurement and the values the slider moves between */
		int32 Constraint = INDEX_NONE;
		float FromValue = 0.f;
		float ToValue = 0.f;
		/** picks: items worn one after another every Duration seconds without waiting for them (a visitor clicking through tiles) */
		int32 Slot = INDEX_NONE;
		TArray<FString> Picks;
		int32 NextPick = 0;
		double LastPickAt = 0.0;
	};
	TOptional<FStep> ScriptStep;

	/**
	 * mwh.record in the browser: each recorded frame is read back from the back buffer in its own frame (the game viewport's
	 * screenshot delegate) and written as a JPEG to Saved/MwhP2/rec/<name>_NNNN.jpg (the page's OPFS, which the page harness
	 * copies out at the end), with the engine's fixed time step on for the recording: frame k is game time k / 60 as natively,
	 * whatever the readback costs. Natively the frames are screenshots taken within the frame (Saved/MwhP2/shots).
	 */
	void BeginWebRecording();
	void EndWebRecording();
	FDelegateHandle RecordShotHandle;
	FString RecordShotPath;
	bool bRecordFixedStepWas = false;
	double RecordFixedDeltaWas = 0.0;
	int32 RecordFramesWritten = 0;
};
