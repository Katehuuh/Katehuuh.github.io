#pragma once

#include "GameFramework/PlayerController.h"
#include "MwhCharacterFile.h"
#include "MwhCharacterLibrary.h"
#include "MwhCreatorTypes.h"
#include "MwhImport.h"
#include "MwhTemplateMatch.h"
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
 * body), X to randomize the face (in the tools with handles), S to toggle symmetry. Scripted sequences (console commands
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
	/** A world point in viewport pixels, by the camera's own matrices for this frame (the engine's cached view is one frame behind the camera moved in
	 *  this tick); false behind the camera */
	bool ProjectToScreen(const FVector& World, FVector2D& Out, float& OutDepth) const;
	/** How many pixels a centimetre takes at that depth */
	double PixelsPerCmAt(float Depth) const;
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
	/** They are on screen: not over the frozen picture of a hold (it shows the character before the change, the handles are the one's after it). What is
	 *  not drawn is not taken either: a press there turns the camera */
	bool AreHandlesDrawn() const { return AreHandlesShown() && (!IsHolding() || IsHoldQuiet()); }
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
	/** Materials > Texture & Material Overrides (MwhSculptSkinMaps.cpp). Opens the browser's file picker for one of the skin's maps (MwhSkinMaps::EMap) */
	void PickSkinMap(int32 Map);
	/** A file for a map: checked and unpacked, then put into the look as one step of the history; what is wrong with it is in GetSkinMapMessage */
	void SetSkinMap(int32 Map, FMwhFile&& File);
	void ClearSkinMap(int32 Map);
	const FString& GetSkinMapMessage() const { return SkinMapMessage; }
	/** A file for this map is being read or unpacked */
	bool IsSkinMapUnderWay(int32 Map) const;
	/** That tool's Show Teeth: off when the tool opens, and it goes off with the tool, as the Creator's */
	bool IsOverrideTeeth() const { return bOverrideTeeth; }
	void SetOverrideTeeth(bool bOn);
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
	/** MyPlan: the file of one of My Presets, read (PutOnMine) */
	void ApplyPreset(int32 Index, FMwhImportPlan* MyPlan = nullptr);
	int32 GetAppliedPreset() const { return AppliedPreset; }
	/** The preset being put together under the hold (its tile shows the download); INDEX_NONE: none */
	int32 GetLoadingPreset() const;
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

	// The Creator's manipulator settings (UMetaHumanCharacterEditorMeshEditingToolProperties, those of the tool open now; the Blend
	// tool's Show Manipulators): the handles' size (a multiple of their world size, 0..5), the sculpt drag's speed (mwh.Sculpt.Speed,
	// 0.01..1), whether the other handles hide while one is dragged (the Creator's default: yes), and the Blend handles shown at all
	float ManipulatorSize = 1.f;
	bool bHideWhileDragging = true;
	bool bShowManipulators = true;
	/** Size, Speed, Symmetric Manipulation and Hide While Dragging are each tool's own (Blend, Head Transform, Head Sculpt), as the Creator saves them under
	 *  the tool's name: the ones above are those of ManipulatorsTool, the last of the three that was open; the others' are kept here (SwitchManipulators) */
	struct FManipulatorSettings
	{
		float Size = 1.f;
		float Speed = 0.2f;
		bool bSymmetric = true;
		bool bHide = true;
	};
	TMap<EMwhPanel, FManipulatorSettings> ManipulatorsOf;
	TOptional<EMwhPanel> ManipulatorsTool;
	void SwitchManipulators();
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
	 *  its Eyes, Makeup or Materials > Teeth & Eyelashes tool opens (its Skin tool: from Topology only) */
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
	/** What lies wholly farther away is not drawn (cm; 0, the default: no such plane, "Infinity" in the camera menu) */
	float GetFarPlane() const { return FarPlane; }
	void SetFarPlane(float Cm);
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
	/** The Debug menu's Bones, one for the face's skeleton and one for the body's (the Creator's Face and Body sections), and how large each one's joints are
	 *  drawn (0 .. 1: their radius in cm) */
	bool bDebugFaceBones = false;
	bool bDebugBodyBones = false;
	float DebugFaceBoneSize = 1.f;
	float DebugBodyBoneSize = 1.f;
	/** The history: every edit the panel and the handles make is an entry the arrows and Ctrl+Z / Ctrl+Y step through */
	bool CanUndo() const { return UndoStack.Num() > 0; }
	bool CanRedo() const { return RedoStack.Num() > 0; }
	int32 NumUndo() const { return UndoStack.Num(); }
	int32 NumRedo() const { return RedoStack.Num(); }
	/** A step is taken once the edits before it have reached the models' committed states (pressed while one is on its way, it waits for it) */
	void Undo();
	void Redo();
	/** What the next Undo takes back and the next Redo brings again, by name (empty: nothing) */
	FString GetUndoLabel() const { return UndoStack.IsEmpty() ? FString() : UndoStack.Last().Label; }
	FString GetRedoLabel() const { return RedoStack.IsEmpty() ? FString() : RedoStack.Last().Label; }
	/** The history's steps by name, the oldest first: the NumUndo() that are done, then the undone ones */
	TArray<FString> GetHistoryLabels() const;
	/** Another number when that list is another one */
	uint32 GetHistoryStamp() const;
	/** Goes to the character as it was after the first NumDone steps of that list (0: before all of them), in one go, however many steps away */
	void GoToHistory(int32 NumDone);
	/** Called before an edit changes something: pushes what the character is now as the entry the next Undo returns to. bGeometry also keeps the
	 *  face's and the body's shapes (a handle drag, a blend, a randomize, a reset; a slider of the look keeps the look only). The same label
	 *  within a moment of the last (a dragged slider's steps) is one entry. */
	/** bWholeCharacter: an edit that replaces the character (an import): the entry keeps what it wears too, and undoing it puts the old
	 *  character together under a hold, as a preset is, so the picture and the camera follow it back */
	void BeginEdit(const FString& Label, bool bGeometry = false, bool bWholeCharacter = false);
	/** A preset, an undo or an import is being put together under the frozen picture: an edit now would act on a character nobody sees yet, and
	 *  be lost or stay without an undo step. True: the edit is not taken, and a message says so (presets, the camera and the panels stay open).
	 *  Once a piece has failed (the failure's Retry shows) edits are taken again: picking something else is the other way on. Not when the preset
	 *  itself did not arrive: the character of before is still the one there, unseen, and its edit would stand after the preset's step in the history */
	bool RefuseEditWhileHolding();
	/** A fixed body (Body > Fixed), a step of the history. The body picked last counts while its file is on its way: a click back on the one that is on
	 *  screen takes it back, a second click on the one that is coming does nothing */
	void PickFixedBody(int32 Type);
	/** The same without the message. (While the frozen frame is still on its way the hold has not begun its change: a failure shown then is an older one, and
	 *  an edit beside it would end the hold before the change runs) */
	bool IsHoldClosed() const { return IsStartArriving() || (IsHolding() && !bHoldQuiet && !bRestoringHistory && (bHoldCapturePending || FailedPreset != INDEX_NONE || IsHeldPresetToCome() || GetFailureText().IsEmpty())); }
	/** The preset under the hold is not on yet (its own asset still loads, or did not come): the character there is still the one before it, unseen */
	bool IsHeldPresetToCome() const { return IsHolding() && HoldPreset != INDEX_NONE && AppliedPreset != HoldPreset; }
	/** Undo would take the preset back that is being put together, or that failed: the character before it stays, or comes back (the failure's second button) */
	bool CanLeaveHeldPreset() const;
	/** Every edit from here to EndHistoryGroup under one label is one entry of the history, however far apart (a colour picker's opening:
	 *  each of its controls begins its own bursts); an entry from before the group is never joined. bDiscard: the group put everything back
	 *  (the picker's Cancel), so its entries go. A group still open once no popup is (its popup went with a rebuilt panel) ends by itself */
	void BeginHistoryGroup();
	void EndHistoryGroup(bool bDiscard);
	/** The pointer is over the panel, the toolbar or one of its menus (a press there is not the viewport's) */
	bool IsOverUi() const;
	/** The Creator's Orbit Selection (Ctrl + Alt + left click): the orbit goes round the point of the character's mesh under the pointer
	 *  (the face's or the body's, whichever the ray meets first), and F goes close to it. Beside the character the centre stays (mwh.Camera.PointOrbit).
	 *  True: the press goes on as an orbit */
	bool OrbitSelection(const FVector2D& Pixel);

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
		/** The axes and planes that this view shows end-on or edge-on (parts 0 to 5): neither drawn nor picked, as the engine's gizmo leaves them out */
		bool bHidden[6] = {};
		/** The engine's look (mwh.Gizmo.EngineLook): the solid parts on screen. An arrow is a shaft to HeadBase and a head (its tip and the rim of its base);
		 *  a ring is the band between two circles, of which the quarter towards the camera shows (QuarterSteps from Arc) and, while it is held, the whole;
		 *  the box is its eight corners. Depth: how far an arrow or a plane lies behind the gizmo's middle (the far ones are drawn first) */
		static constexpr int32 RingSteps = 48;
		static constexpr int32 QuarterSteps = RingSteps / 4;
		bool bEngineLook = false;
		FVector2D HeadBase[3] = { FVector2D::ZeroVector, FVector2D::ZeroVector, FVector2D::ZeroVector };
		TArray<FVector2D> Head[3];
		TArray<FVector2D> RingOuter[3];
		TArray<FVector2D> RingInner[3];
		int32 Arc[3] = {};
		TArray<FVector2D> Box;
		double Depth[6] = {};
		int32 Hover = INDEX_NONE;
		int32 Active = INDEX_NONE;
	};
	const FGizmoView& GetGizmoView() const { return GizmoView; }
	/** Head Sculpt with Ctrl held over bare skin: where a click would add a landmark, on screen: from the skin's vertex 5 cm along its normal, as the
	 *  Creator draws it. IsLandmarkPreviewOn: mwh.Landmarks.CtrlPreview, this line and only the landmark under the pointer marked red */
	struct FLandmarkSpot
	{
		bool bShown = false;
		FVector2D From = FVector2D::ZeroVector;
		FVector2D To = FVector2D::ZeroVector;
	};
	const FLandmarkSpot& GetLandmarkSpot() const { return LandmarkSpot; }
	bool IsLandmarkPreviewOn() const;
	/** The Creator's Align Neck to Body (Head Transform and Head Sculpt): the neck region reverted to the body's; one history step */
	void AlignNeckToBody();
	/** Show Measurements (Body Params): the pinned measurements' contours on the body, cyan, as the Creator draws them */
	bool bShowMeasurements = true;
	/** A camera command (a framing, the lens, a stored view, Orbit Selection; a step only with mwh.History.Camera 1), an environment change or a wardrobe change
	 *  as a history step: the next Undo puts the camera, the lighting or what is worn back (a drag of the camera is never one) */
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
		/** Where the press took the handle, from its middle: no part of the way (mwh.Blend.FromPress) */
		FVector2D Grab = FVector2D::ZeroVector;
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
	/** The slots' presets that did not arrive: asked for again, and what the drag waits for said over the view (a press on a blend handle) */
	void AskForBlendPresets();
	void EnsureDefaultBlendSlots();

	// The body
	/** The body's blend type, the Creator's (0 skeleton, 1 shape, 2 both); the slots are the head blend's */
	uint8 BodyBlendOption = 2;
	/** The region name of a body handle in plain words ("Chest", "Glutes", "Upper arm (left)"), empty for a face handle or an unknown one */
	FString GetHandleLabel(int32 Handle) const;
	/** Frames a body region so its handle is on screen: the camera turns to the side the handle is on (Glutes and Back: from behind) */
	void FocusBodyRegion(const FString& Region);
	/** A test's camera that rides a point of the body (mwh.Debug.FollowBone): the orbit's target is there now, the camera placed at once */
	void FollowTarget(const FVector& Location);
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
	/** A tile of the Blend library (the Creator's BlendToMetaHumanCharacterPreset): the whole head and body blended to the preset at full weight, with the
	 *  panel's Blend Space and Blend Type, as one history step; its menu takes the head or the body only. A preset not read yet is fetched first */
	enum class EPresetPart : uint8 { Both, Head, Body };
	void BlendToPreset(int32 Index, EPresetPart Part);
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
	/** The Creator's framings: its field of view and its FocusOnFace / FocusOnBody boxes, from the front (bRotate false: from where the view is) */
	void FrameView(EMwhFraming InFraming, bool bRotate = true);
	/** A UE_RUN MWH_VIEW line with where the camera is going (a tool opened, a framing): a tool change must leave its numbers alone */
	void LogView(const TCHAR* Why) const;
	/** The framing the view was last sent to, by the Camera menu, a key, a button or a tool: the Camera button's name and its menu's check */
	EMwhFraming GetFraming() const { return Framing; }
	/** An item was picked in the Wardrobe (Kind: the garment's, MwhWardrobe::KindOf; empty: hair, brows, lashes or a beard). The view stays as the visitor
	 *  has it, as the Creator's does, unless the place the item goes to is out of the picture: then it goes there and keeps its angle (mwh.Camera.WearView).
	 *  bNone: the section's None tile, which moves the view only as before cycle 8 (2) */
	void ShowWornPlace(const FString& Kind, bool bNone = false);
	/** The lighting environment (UMwhStageSubsystem::EnvironmentNames) */
	void SetEnvironment(int32 Index);
	int32 GetEnvironment() const;
	bool IsEnvironmentLoading() const;

	// Hair & Clothing
	/** Wears a wardrobe item (Slot: EMwhGroomSlot, INDEX_NONE for the outfits; an empty name takes it off; bToggle: an outfit item worn already is
	 *  taken off, as a tile clicked again). Step: the history step's name, for several calls that are one step (empty: named after the item) */
	void WearItem(int32 Slot, const FString& Name, bool bToggle = false, const FString& Step = FString());
	/** Takes one outfit item off (a history step; Step: as WearItem's) */
	void TakeOffOutfit(const FString& Name, const FString& Step = FString());
	/** A legacy preset's outfit (UMwhOutfitLibrary::PresetOutfits, by its name or a preset's that wore it): its garments put on with its colours, or taken
	 *  off when all of them are worn so (a tile clicked again); a history step. False: no such outfit */
	bool WearPresetOutfit(const FString& Name);
	/** A wardrobe tile or colour picker image (loaded on first use; null until it is there) */
	UTexture2D* GetWardrobeImage(const TSoftObjectPtr<UTexture2D>& Image);
	/** A tile image that could not be loaded (it is asked for again a while later) */
	bool IsWardrobeImageFailed(const TSoftObjectPtr<UTexture2D>& Image) const;

	// Import and export (Docs/IMPORT_EXPORT.md)
	/** Where a character that is imported comes from: files (or a link), New's blank one, the one an earlier visit kept on this browser, or a saved character,
	 *  opened (Mine) or put on as a preset (MyPreset) */
	enum class EImportFrom : uint8 { Files, New, Kept, Mine, MyPreset };
	/** Files a visitor gave (the picker, a drop) or a script named: what they are is decided; the import then starts, held like a preset
	 *  (the character on screen stays until the imported one is complete). Skipped: what the page left out (by extension and count) */
	void ImportFiles(TArray<FMwhFile>&& Files, const FString& Skipped = FString(), EImportFrom From = EImportFrom::Files);
	/** Opens the browser's file picker (bFolder: its folder picker); its files go to ImportFiles */
	void PickImportFiles(bool bFolder);
	/** From DNA's options (the Creator's Import tool, Mesh Fit: its labels and defaults, UMetaHumanCharacterImportFromDNAProperties). They count for DNA
	 *  files and DCC packages; the other imports have nothing to align */
	struct FDnaOptions
	{
		/** How the DNA's head is brought to the character's: all three, and it is only done when that head does not sit in place already */
		bool bAlignScale = true;
		bool bAlignRotation = true;
		bool bAlignTranslation = true;
		/** The hands' and feet's joints are placed from the body's mesh */
		bool bEstimateJoints = false;
		/** Mesh Fit: the head alone, and it no longer follows the body (the DNA Body is not used) */
		bool bIsolateHead = false;
		/** The tool's mode, for Apply: Replace, the body takes the DNA's mesh and joints as they are and the head's DNA gives the neck; or Mesh Fit */
		bool bReplace = false;
		/** Replace: the head and the body as their DNA files have them, with their own rigs; off: the body's mesh and joints, by the four below */
		bool bImportWholeRig = true;
		bool bReplaceMesh = true;
		bool bAutoRigHelperJoints = true;
		bool bReplaceBodyJoints = true;
		bool bImportHelperJoints = true;
	};
	FDnaOptions DnaOptions;
	/** The file, by name, that Apply fits the head or the body to (empty: none): picked for it, or the last DNA import's, to try other options on it */
	const FString& GetDnaFile(bool bBody) const { return bBody ? DnaFiles.BodyName : DnaFiles.HeadName; }
	/** Opens the browser's file picker; the DNA files picked wait for Apply */
	void PickDnaFiles();
	void ClearDnaFile(bool bBody);
	/** Whether Apply has something to do with the files and the mode chosen */
	bool CanApplyDna() const;
	void ApplyDna();
	bool IsImporting() const { return ImportJob.IsValid() || bFilesReading || bTemplateReading; }
	/** From Template's options (UMetaHumanCharacterImportFromTemplateProperties: its labels and defaults) */
	struct FTemplateOptions
	{
		/** The tool's mode: Replace, the body takes the mesh as it is; or Mesh Fit */
		bool bReplace = false;
		/** The vertices are found by their texture coordinates; off: by their order */
		bool bMatchByUvs = true;
		bool bAlignScale = true;
		bool bAlignRotation = true;
		bool bAlignTranslation = true;
		bool bInAPose = true;
		bool bEstimateJoints = false;
		/** Mesh Fit: the head alone, and it no longer follows the body (the Body Mesh is not used) */
		bool bIsolateHead = false;
		bool bReplaceMesh = true;
		bool bAutoRigHelperJoints = true;
	};
	FTemplateOptions TemplateOptions;
	/** The mesh file, by name, that Apply takes for a slot (empty: none) */
	FString GetTemplateFile(EMwhTemplateSlot Slot) const { return TemplateFiles[Slot].IsValid() ? TemplateFiles[Slot]->Name : FString(); }
	/** Opens the browser's file picker for a slot; the mesh picked waits for Apply */
	void PickTemplateFile(EMwhTemplateSlot Slot);
	void ClearTemplateFile(EMwhTemplateSlot Slot);
	/** Whether Apply has something to do with the files and the mode chosen */
	bool CanApplyTemplate() const;
	/** Note: what else to say when it is done */
	void ApplyTemplate(const FString& Note = FString());
	/** The Import tab's open tool: From Template, or From DNA. A mesh file dropped on the page opens From Template */
	bool IsTemplateTool() const { return bTemplateTool; }
	void OpenTemplateTool(bool bOpen);

	// The character's name, and what is not saved yet (MwhSculptSave.cpp)
	/** The name the panel's head shows and the files, links and packages carry. A preset brings its own; one a visitor gave stays when a preset is
	 *  picked, as the Creator's asset keeps its name */
	const FString& GetCharacterName() const { return CharacterName; }
	/** Gives the character a name (a history step); an empty one is not taken */
	void SetCharacterName(const FString& Name);
	static constexpr int32 MaxNameLength = 64;
	/** The character has edits no file holds: the star beside its name and in the tab's title, and the browser's question before the tab closes. A
	 *  preset as it comes, an opened character file and a saved character have none; a change of lighting alone is none, as in the Creator */
	bool IsUnsaved() const { return !SavedStates.Contains(CharacterState); }
	/** Save (the panel's button and Ctrl+S): the character's .mwh file, as Export > Character File makes it */
	void SaveCharacter();
	/** New: the blank character the app has before its first preset, as a new asset in the Creator: its shapes, look and Sports Set, in Topology, with the
	 *  Studio lighting. The character on screen goes into the history first, so Undo brings it back */
	void NewCharacter();
	/** A picture of the character as a PNG file (the Creator's Take High Res Screenshot, F9 in its viewport): the picture beside the panel at the size it is
	 *  drawn, without the panel, the handles and the overlays; a download on the page */
	void TakePicture();
	bool IsTakingPicture() const { return bPicturePending || bPictureWriting; }
	/** Compare two characters (in the Creator each has its own editor beside the other): the first press keeps the character on screen as A; from then on
	 *  each press switches between A and the one on screen last, B, in the same light and view. Until there is a B, an edited A is B; after that an edit
	 *  stays with the one it was made on. A switch is a history step, which the switch back takes away again */
	void Compare();
	bool IsComparing() const { return CompareA.IsValid(); }
	/** Lets both go; the character on screen stays */
	void StopComparing();
	/** This frame is read back for a picture: the HUD draws nothing into it */
	bool IsPicturePending() const { return bPicturePending; }
	/** The character an earlier visit left on this browser (only a visit whose storage box was ticked keeps one: Web/mwh-storage.js), offered once the
	 *  Creator is up; its name, empty when there is none or it was answered; and whether it had edits no file holds */
	FString GetKeptName() const { return bStartPresetHandled && IsViewReady() && !IsHolding() ? KeptName : FString(); }
	bool IsKeptUnsaved() const { return bKeptFileUnsaved; }
	void OpenKeptCharacter();
	void DismissKeptCharacter() { KeptName.Reset(); }

	// My Characters and My Presets (MwhSculptLibrary.cpp)
	/** The characters the visitor saved (Save, New Preset), newest first; those deleted are among them, not listed, while Undo can bring them back */
	const FMwhCharacterLibrary& GetMyCharacters() const { return MyCharacters; }
	/** The saved character that is on screen (its Id): the one opened, or the one Save made of it, which the next Save writes over; 0: none */
	int32 GetMyCharacter() const { return MineId; }
	/** It is on screen as its file has it (no edit, no preset put on it, no earlier state an Undo brought back): there is nothing to open */
	bool IsMyCharacterAsSaved(int32 Id) const { return Id != 0 && Id == MineId && CharacterState == MineState; }
	/** Its tile's picture; null while there is none */
	UTexture2D* GetMyPicture(int32 Id, bool bBody) const;
	/** The name of a preset by its number, a shipped one's or a saved character's (FMwhSavedCharacter::Index); empty: there is no such preset */
	FString GetPresetName(int32 Index) const;
	bool IsPreset(int32 Index) const;
	/** New Preset (the Creator's button under Reset Head and Reset Body): the character as it is now, saved under a name and put first in My Presets. The name
	 *  the box offers is one no other has */
	FString SuggestPresetName() const;
	void NewPreset(const FString& Name);
	bool IsMakingPreset() const { return PresetToMake.IsSet(); }
	/** Opens it in place of the character on screen, as its file would be imported (a history step) */
	void OpenMyCharacter(int32 Id);
	/** Each is a history step */
	void RenameMyCharacter(int32 Id, const FString& Name);
	void DuplicateMyCharacter(int32 Id);
	void DeleteMyCharacter(int32 Id);
	void SetMyPreset(int32 Id, bool bPreset);
	/** Its .mwh file, as a download */
	void DownloadMyCharacter(int32 Id);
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
		/** DCC Export: everything in one ZIP named ArchiveName (empty: the character's name), or else file by file into a folder the visitor picks */
		bool bCompressInZip = true;
		/** DCC Export: the makeup goes into the head's base colour */
		bool bBakeMakeup = false;
		FString ArchiveName;
		FString Directory;
	};
	/** Why an export with these options cannot start now, in words for the panel (its button is off then); null when it can */
	const TCHAR* WhyNoExport(const FExportOptions& Options) const;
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
	/** The connection is gone while something the visitor asked for is on its way (shown where the loading sign is; it goes on by itself); empty: no */
	FString GetConnectionText() const;
	/** A fixed body is on its way to the character */
	bool IsFixedBodyComing() const;
	/** ... and Undo would take it back (its step is the newest one), over a connection that is gone too */
	bool CanLeaveFixedBody() const { return IsFixedBodyComing() && BodyPick.Step != 0 && !UndoStack.IsEmpty() && UndoStack.Last().Id == BodyPick.Step; }
	/** The web's mobile renderer runs (the page could not start the desktop tier): the notice was dismissed */
	bool IsSimplifiedView() const;

	// Review round 1 (Docs/REVIEW1_FIXES.md)
	/**
	 * The first complete view was declared (the face model ready, the face on screen, nothing loading). Until then the panel is
	 * covered (its tiles do nothing: a pick before it would start a preset's downloads beside the start-up set, and show the
	 * character piece by piece), and a preset a script asks for waits for it (QueuedPreset). A start's character who was on screen
	 * before her models has to be in them too (IsStartArriving).
	 */
	bool IsViewReady() const { return IsFirstViewDone() && !IsStartArriving(); }
	/** The models' own first view alone */
	bool IsFirstViewDone() const { return bFirstViewDone || bStartValve; }
	/** The models are there, and the start's character who was on screen before them (mwh.Start.Early) goes into them now, in under a second. Until she is in,
	 *  they hold the blank character under her look, clothes and name: an edit would act on that one, unseen, and an Undo step would hold a mix of the two */
	bool IsStartArriving() const;
	/** The start's character is on screen and can be looked at; the models that edit her still load */
	bool IsEarlyView() const { return bEarlyReady && !IsViewReady(); }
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
	struct FHistoryEntry;
	/** What the pointer is doing: pressed on a handle that cannot start yet, dragging one, or moving the camera */
	enum class EMode : uint8 { None, PendingHandle, Handle, Orbit, Pan, Zoom, Light, Transform, PendingTransform };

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
	/** A ring held at a grazing view: its direction on screen where it was pressed (the pointer's way along it is the turn); zero: the turn is read
	 *  off the ring's plane */
	FVector2D GizmoTurnAlong = FVector2D::ZeroVector;
	/** The page harness reads where the handles are on screen from the line this writes (UE_RUN MWH_HANDLES): when the set of handles shown
	 *  changes (the panel, their number, the picked region, the gizmo mode) and a moment after a drag ends */
	uint32 LastHandlesKey = 0;
	double HandlesLogAfter = -1.0;
	double LastHandlesLogTime = 0.0;
	void LogHandlesIfChanged();
	void UpdateGizmoView();
	int32 PickGizmoPart(const FVector2D& Pixel) const;
	/** The landmark spot under the pointer; looked for again only when the pointer, the view of the head or its shape has changed */
	void UpdateLandmarkSpot(bool bPointer, const FVector2D& Pixel);
	FLandmarkSpot LandmarkSpot;
	bool bLandmarkSpotFound = false;
	FVector LandmarkSpotVertex = FVector::ZeroVector;
	FVector LandmarkSpotNormal = FVector::ZeroVector;
	FVector2D LandmarkSpotPixel = FVector2D::ZeroVector;
	FTransform LandmarkSpotView = FTransform::Identity;
	int32 LandmarkSpotRevision = INDEX_NONE;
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
	/** Every key as it is pressed: the modifiers held at that moment are kept for OnShortcutKey (false: the engine gets the key as well) */
	bool OnKeyEvent(FInputKeyEventArgs& Event);
	/** The binding of every key that is a shortcut, called at the tick, once for each press and in their order */
	void OnShortcutKey(FKey Key);
	struct FKeyPress
	{
		FKey Key;
		bool bCtrl = false;
		bool bShift = false;
		bool bAlt = false;
		bool bCmd = false;
	};
	/** The presses since the last tick, and the one whose shortcut is being carried out */
	TArray<FKeyPress> KeyPresses;
	FKeyPress KeyHeld;
	/** Ctrl, Cmd or Alt was down at the press: the letter is another command's, or a habit (Ctrl+S), not the tool's plain key */
	bool IsCommandKeyHeld() const;
	void OnRandomize();
	void OnToggleSymmetry();
	void OnFocusKey();
	/** The number keys: 1 to 6 frame the camera (Face, Head, Chest, Torso, Body, Feet); with Alt, 1 to 4 go back to a stored view, and with
	 *  Ctrl (the Creator's key; a browser keeps Ctrl+digit for its tabs) or Shift+Alt they store the view */
	void OnNumberKey(FKey Key);
	void OnBookmarkKey(int32 Slot, bool bStore);

	/** A camera drag (the Creator's mouse map: left orbits, middle pans, right zooms) starts or ends */
	void BeginCameraDrag(EMode DragMode);
	void EndPointerDrag();
	/** The pointer holds a handle or a part of the gizmo, or waits to */
	bool IsHandleHeld() const { return Mode == EMode::PendingHandle || Mode == EMode::Handle || Mode == EMode::PendingTransform || Mode == EMode::Transform; }
	/** Pushes the held handle's Undo step (PressStep) once its drag has changed something: a press that never starts or never moves leaves no step, and
	 *  the Redo steps stay. The models' committed shapes, which the step keeps, are those from before the drag until it ends */
	void TakePressStep();
	/** Head Sculpt, Ctrl + click: removes the landmark at the pixel, or adds one on the face there. False: neither is under the pixel */
	bool ToggleLandmark(const FVector2D& Pixel);
	/** Whether an edit of the face has to wait (the last one is still being committed, a fraction of a second): it is asked for again (Again) as soon as the
	 *  face takes it, instead of doing nothing and leaving an Undo step. Under a held drag, or while a preset or an import is put together, it is not
	 *  taken at all */
	bool FaceEditWaits(TFunction<void()> Again);
	void TickWaitingEdit();
	/** Before another character takes this one's place (a preset, an import, an Undo of either): a handle still held is let go, and what waits for the face
	 *  is dropped, so none of it lands on the new one */
	void DropHeldEdits();
	TFunction<void()> WaitingEdit;
	double WaitingEditSince = -1.0;
	/** An Undo or Redo was waiting already when the edit was asked for: it goes first (else the edit does) */
	bool bWaitingAfterHistory = false;

	/** Places the camera (snapped: the goal at once; otherwise the shown camera follows the goal, damped) and the stage's lights with it */
	void UpdateCamera(float DeltaTime);
	/** From now on the camera follows the goal damped (the visitor's input), until a script takes over */
	void SmoothCamera() { bSmoothView = true; }
	/** The shown camera is the goal at once (a character that changed under a frozen frame; a script) */
	void SnapCamera();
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
	/** What BlendToPreset asked for, until its shapes are with the models: the parts left to blend, and the shapes' edit counts as they were then (a head
	 *  or a body shaped while the preset was on its way is the newer choice) */
	struct FPresetBlend
	{
		int32 Index = INDEX_NONE;
		EPresetPart Left = EPresetPart::Both;
		int32 FaceRevision = 0;
		int32 BodyRevision = 0;
		bool bStepTaken = false;
	};
	TOptional<FPresetBlend> PresetBlend;
	void TickPresetBlend();
	/** No slot's preset is still on its way (one whose download failed is left out of the blend until it is there: FailedBlendPresets) */
	bool BlendPresetsReady() const;
	/** The blend slots' face states (bBody: body states), null where a slot holds none; whether any slot holds one */
	bool GetBlendStates(bool bBody, TArray<TSharedPtr<const TArray<uint8>>>& OutStates);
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
	/** How much of a box the picture beside the panel shows, seen from where the camera is going to: 1 all of it (or nothing but it), 0 none */
	double ShownShare(const FBox& Box) const;
	/** A distance given for the 30-degree lens over the window (the older framing scripts), at the camera's lens now: the same picture */
	float AtEditLensDistance(float Distance30) const;
	/** The Creator's framings (FocusOnFace / FocusOnBody, fitted as FocusViewportOnBox fits them in a viewport of the visible size).
	 *  HeadBounds: the face's GetHeadBounds when the caller has it (it reads every head vertex) */
	bool CreatorFraming(EMwhFraming InFraming, FVector& OutTarget, float& OutDistance, const FBox* HeadBounds = nullptr) const;

	/** Loads a preset asset (async) and runs Then with it */
	void WithPreset(int32 Index, TFunction<void(UMwhFacePreset*)> Then);
	/** Lets presets go that nothing uses now, past a dozen (3.3 MB each); one picked again is loaded again. Newest: the one that has just come */
	void DropSparePresets(int32 Newest);

	/** bLive: no frozen frame, the picture goes on (the start's own preset, on screen already: AMwhLiveFace::BeginEarly) */
	void BeginHold(const FString& Label, TFunction<void()> Then, bool bQuiet = false, bool bLive = false);
	void RequestHoldCapture();
	void OnHoldCaptured(int32 Width, int32 Height, const TArray<FColor>& Pixels);
	void TickHold();
	/** bWhole false: the character is not complete, or not the one the hold was for (an edit beside a piece that failed, a preset taken back) */
	void EndHold(const TCHAR* Why, bool bWhole = true);
	/** Takes back the preset a hold puts together: its downloads are let go, its Undo step goes (what could be redone before it can be again), and the
	 *  character before it stays, or is put together again if the hold had begun to change it (CanLeaveHeldPreset) */
	void LeaveHeldPreset(const TCHAR* Why);
	/** The asset of a preset that is not wanted any more stops loading, unless a blend slot waits for it; true: it was on its way */
	bool DropPresetLoad(int32 Index);
	/** What a hold is fetching for its character is let go: another character takes its place */
	void LetGoHeldFetches();
	/** No step was taken since the hold began with its character (beside a piece that failed, steps are) */
	bool IsHoldUntouched() const { return HoldStep == (UndoStack.IsEmpty() ? 0 : UndoStack.Last().Id); }
	/** A step of the history can take the place of what the hold puts together: beside a piece that failed any step; else one that replaces the whole
	 *  character (bWhole), over an Undo's character or an opened one */
	bool CanStepOverHold(bool bWhole) const;
	/** Puts a history entry's whole character together under a hold (an undo, a redo, and their Retry). bFaceShape, bBodyShape: whether the entry's
	 *  shape is another than the one on screen (RestoreHistory) */
	void HoldAndRestore(const TSharedRef<const FHistoryEntry>& Entry, bool bFaceShape, bool bBodyShape);
	/** The camera on the character again after a Shift+Ctrl blend changed the body's height (its glide, not a snap) */
	void TickReframeAfterBlendBoth();
	/** The look that belongs to the Run clip only: a soft front fill (mwh.Stage.RunFill) that eases in and out with the run */
	void UpdateRunLook();
	float AppliedRunFill = 0.f;
	/** Puts the camera back on the character after it moved: the last framing again, or (after an orbit) the same offset. EyesBefore: EyesOnActor then */
	void FollowCharacter(const FVector& EyesBefore, bool bSnap = true);
	/** The character's eyes in its actor's space, where a turn of the turntable is no move of the head: all the positions the camera follows are these */
	FVector EyesOnActor() const;
	void TickStartup();
	/** The start's preset on screen before the models (mwh.Start.Early): decides it at the first ticks, declares her when she is whole, and falls back */
	void TickEarlyStart();
	/** The preset mwh.Start.Preset names, for this visit (INDEX_NONE: none, a script's URL, the mobile renderer) */
	int32 FindStartPreset() const;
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
	/** The DNA files that wait for Apply (GetDnaFile), and the character's name they give; bDnaPick: the picker was opened for them */
	struct FDnaFiles
	{
		TSharedPtr<const TArray<uint8>> Head;
		TSharedPtr<const TArray<uint8>> Body;
		FString HeadName;
		FString BodyName;
		FString Name;
		/** They have been on a character already, and are kept to try other options on them: a preset picked after that lets them go */
		bool bApplied = false;
	};
	FDnaFiles DnaFiles;
	bool bDnaPick = false;
	/** Keeps a DNA import's files for Apply; another character's let them go (they are tens of MB) */
	void KeepDnaFiles(const FMwhImportPlan& Plan, bool bPicked);
	/** From Template (MwhSculptTemplate.cpp): the files the slots have; the slot the picker was opened for (Num: none); a file is being read */
	FMwhTemplateFiles TemplateFiles;
	EMwhTemplateSlot TemplatePick = EMwhTemplateSlot::Num;
	bool bTemplateReading = false;
	bool bTemplateTool = false;
	/** Reads mesh files on the models' task and gives the slots what is in them: for one slot (the head's brings its eyes and teeth), or for all (Num), as a
	 *  drop does, which Apply follows at once */
	void ReadTemplateFiles(TArray<FMwhFile>&& Files, EMwhTemplateSlot Slot, const FString& Skipped);
	/** An import cannot start now: said in the panel and in a toast */
	bool RefuseImport();
	/** Starts the import of what a plan holds, as a history step under a hold */
	void StartImport(FMwhImportPlan&& Plan, EImportFrom From);
	/** What the import under way puts on; Files when there is none (IsImporting) */
	EImportFrom GetImportFrom() const;
	struct FImportJob;
	struct FExportJob;
	TSharedPtr<FImportJob> ImportJob;
	TSharedPtr<FExportJob> ExportJob;
	FString CharacterName = TEXT("MetaHuman");
	/** Which state of the character is on screen: the number CharacterEdits had when it came about; Undo and Redo bring an entry's back, and an edit
	 *  that takes its own entry off the stack again (it changed nothing) sets it back to the entry's State */
	int32 CharacterState = 0;
	/** The states that need no saving (IsUnsaved): the start's, a preset's as it comes, an opened file's, those a file was written of */
	TSet<int32> SavedStates = { 0 };
	/** An unsaved character that a preset, an import or New took the place of (its state; INDEX_NONE: none): it is in the history only, so leaving asks for it
	 *  too, until Undo is back on it */
	int32 LeftUnsaved = INDEX_NONE;
	/** Another character is on (a preset's, an import's, New's): a state of its own. bSaved: it needs no saving; bLibrary: it comes from the app itself */
	void TakeNewState(bool bSaved, bool bLibrary);
	/** The name is one a visitor gave: neither a preset's nor the one a new character has */
	bool IsOwnName() const;
	/** The character took its name from one of My Presets (a shipped preset's is known by itself) */
	bool bNameOfMyPreset = false;
	// My Characters (MwhSculptLibrary.cpp)
	FMwhCharacterLibrary MyCharacters;
	/** The saved character on screen (GetMyCharacter), and the one an import is putting on */
	int32 MineId = 0;
	int32 ImportingMine = 0;
	/** The state (CharacterState) its file holds: the one it was opened or saved in last */
	int32 MineState = INDEX_NONE;
	/** Counts the characters asked for (PutOnMine): while a file is read the last click counts */
	int32 PutOnAsked = 0;
	int32 ShownLibraryRevision = 0;
	bool bLibraryTaken = false;
	void TickLibrary();
	/** This browser keeps nothing more: said once a visit, for so many seconds in all (another toast may stand between) */
	void TickStoreNotice();
	double StoreNoticeLeft = 10.0;
	bool StartLibraryStep(const TArray<FString>& Words);
	/** The name, the preset and the saved character that the character on screen has after an import */
	void TakeImportedName(const FString& Name, EImportFrom From);
	void PutOnMine(int32 Id, bool bAsPreset);
	/** Another command came: a pick that waits (its file is being read, or another character is being put on) is not wanted any more */
	void DropWaitingPick();
	/** Save's file into the list: over the character's own entry, or as a new one. State: the character's state it holds (FExportJob::CharacterState) */
	void KeepSaved(const TArray<uint8>& File, int32 State);
	/** Its file and its preset, read when they are needed (Then: at once if they are there; the file is null when it is gone) */
	void WithMyFile(int32 Id, TFunction<void(const TSharedPtr<const TArray<uint8>>&)> Then);
	void WithMyPreset(int32 Index, TFunction<void(UMwhFacePreset*)> Then);
	void TakeMyPreset(int32 Index, FMwhCharacterDocument& Document, bool bOk);
	void TickMyFiles();
	TMap<int32, TArray<TFunction<void(const TSharedPtr<const TArray<uint8>>&)>>> MyFilesWanted;
	TMap<int32, TArray<TFunction<void(UMwhFacePreset*)>>> MyPresetsWanted;
	/** New Preset at work: the name (set: one is being made), since when, the file once it is packed and the character's state it holds */
	TOptional<FString> PresetToMake;
	double PresetAskedAt = 0.0;
	bool bPresetUnderWay = false;
	TSharedPtr<const TArray<uint8>> PresetMade;
	int32 PresetMadeState = 0;
	void TickNewPreset();
	void FinishNewPreset();
	/** A change of a saved character as a history step (bCharacterName: the character on screen is renamed with it) */
	void ChangeMine(const FString& Label, const FMwhLibraryStep& To);
	void PushLibraryStep(const FString& Label, const FMwhLibraryStep& Back, bool bCharacterName = false);
	/** Steps over a history entry's change (Undo and Redo): returns the change that comes back over it */
	FMwhLibraryStep TakeLibraryStep(const FMwhLibraryStep& Step);
	void DropDeletedCharacters();
	/** Its line, or its file and pictures and then its line, into this browser's store (a visit that keeps its data) */
	void StoreMyLine(int32 Id);
	void StoreMyPictures(const FMwhSavedCharacter& Mine);
	void StoreMyFile(const FMwhSavedCharacter& Mine, const FString& FileBefore);
	/** The tiles that wait for their picture, and those the frame being read back is for (saved and made a preset: both have the same character) */
	TArray<FMwhPictureWish> PictureWishes;
	TArray<FMwhPictureWish> PictureItems;
	void WantPicture(int32 Id);
	void TickMyPicture();
	void KeepPicture(int32 Width, int32 Height, const TArray<FColor>& Pixels);
	/** No picture came of the frame: its tiles wait for another one, a few times at most */
	void WantPictureAgain();
	/** The square of the view (viewport pixels) that is a portrait, or shows the whole body; false: not to be seen from here */
	bool FindHeadInView(FVector2D& OutMiddle, double& OutSide) const;
	bool FindBodyInView(FVector2D& OutMiddle, double& OutSide) const;
	/** What the page was told last (its title, its question before leaving) */
	FString ShownName;
	bool bShownUnsaved = false;
	bool bShownAsk = false;
	void TickSaving();
	void OnSaveKey();
	/** A mouse button is held: a drag (a handle's, a slider's) is one state of the character from its press to its release */
	bool IsPointerDown() const;
	/** How the character is looked at, as its file keeps it; and put back (an import, New, and their undo) */
	FMwhViewSettings CaptureView() const;
	void ApplyView(const FMwhViewSettings& View);
	/** The document's name, light rotation and view (CaptureDocument, the autosave) */
	void DescribeDocument(FMwhCharacterDocument& OutDocument) const;
	/** A framing a file brought: taken when the hold ends, on the character it is for */
	TOptional<EMwhFraming> FramingAfterHold;
	void TakeFramingAfterHold();
	// the picture
	bool bPicturePending = false;
	bool bPictureWriting = false;
	double PictureAskedAt = 0.0;
	FDelegateHandle PictureShotHandle;
	/** Who asked for the picture, when it is not to be saved as a file of its own (the DCC export's thumbnail): it gets the pixels */
	using FPictureTaker = TFunction<void(const TSharedRef<TArray<FColor>>& Pixels, int32 Width, int32 Height)>;
	FPictureTaker PictureTaker;
	/** The next frame's picture for Taker; false (Taker never runs) when none can be taken now */
	bool AskPicture(FPictureTaker Taker);
	/** Has the next frame read back, for Picture or for the saved characters' tiles (PictureItems) */
	void AskForFrame();
	void OnPictureCaptured(int32 Width, int32 Height, const TArray<FColor>& Pixels);
	void EndPictureCapture();
	// the autosave (mwh.Autosave.Seconds): the character is written to this browser some seconds after an edit, in a visit that keeps its data
	/** The states of the character that come from the app itself (a preset as it comes, a new character): never kept */
	TSet<int32> LibraryStates = { 0 };
	/** The state kept last and whether it was unsaved then; the state seen last and since when it is quiet */
	int32 KeptState = 0;
	bool bKeptUnsaved = false;
	int32 QuietState = 0;
	double QuietSince = 0.0;
	/** The lighting (LightingKey) of the copy kept last, and the one seen last: other lighting is no edit (CharacterState), but the copy holds it */
	uint32 KeptLighting = 0;
	uint32 QuietLighting = 0;
	/** The environment, the light's rotation and the background as one number, to see that one of them has changed */
	uint32 LightingKey() const;
	bool bAutosaveUnderWay = false;
	void TickAutosave();
	void WriteKept(const TSharedRef<FMwhCharacterDocument>& Document, int32 State, bool bUnsaved, uint32 Lighting);
	/** The character an earlier visit kept (GetKeptName); asked for once */
	FString KeptName;
	bool bKeptFileUnsaved = false;
	/** Which saved character it is (FMwhSavedCharacter::Key): Save goes on writing over that one */
	FString KeptMine;
	bool bKeptAsked = false;
	/** Its file is on its way from the page (PollFiles) */
	bool bOpeningKept = false;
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
	/** Another character is put on (a preset, a history step): an export that has not taken its character yet ends, rather than write this one for it */
	void DropWaitingExport();
	void TickImportJob();
	void TickExportJob();
	/** The export's maps after the skin's own three: what the character has on now (with the package's thumbnail); then they are made one by one, true once
	 *  all are */
	void CaptureMoreMaps(FExportJob& Job);
	bool MakeMoreMaps(FExportJob& Job);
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
	/** What the hold puts together, when it is no preset (HoldPreset): a history entry (an undo, a redo, a failed import taken back), kept until the
	 *  character is complete, so a Retry puts it on again and a preset picked meanwhile gives it back to the history; or what an import wears */
	TSharedPtr<const FHistoryEntry> HoldEntry;
	TOptional<FMwhWardrobeSettings> HoldWardrobe;
	/** The body of that import, for a Retry of a fixed body whose file did not come */
	TArray<uint8> HoldBodyState;
	/** The newest Undo step when the hold was given its character (its Id; 0: none) */
	int32 HoldStep = 0;
	/** Something was put on the character under this hold: it is no longer the one of the frozen picture */
	bool bHoldChanged = false;
	/** A piece failed, and the visitor changed what is worn beside it: the hold ends unless that took the failure away (another pick for the piece) */
	bool bHoldEdited = false;
	/** The body of the hold's character did not load (a fixed one's file): the one on the models is still the body before */
	bool bHoldBodyFailed = false;
	/** When a refused edit was last logged (RefuseEditWhileHolding) */
	double EditRefusedAt = -1.0;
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
	/** A preset picked before the first view, or while one of My Characters is being put on: applied as soon as that is done */
	int32 QueuedPreset = INDEX_NONE;
	/** The start's own preset (mwh.Start.Preset) was asked for, or a script's URL took the start over: it is asked for once, after the first view */
	bool bStartPresetHandled = false;
	/** The preset the start puts on (it wears the Sports Set alone, not its own outfit: the default look); INDEX_NONE once applied */
	int32 StartPresetIndex = INDEX_NONE;
	bool bUrlScriptStart = false;
	/** The start's preset is put on screen before the models: decided; which one (INDEX_NONE: the ordinary start); declared (the cover is up no more) */
	bool bEarlyDecided = false;
	int32 EarlyPreset = INDEX_NONE;
	bool bEarlyReady = false;
	bool bGameReadySaid = false;
	int32 EarlyWaitTicks = 0;
	double EarlyWholeSince = -1.0;
	/** The hold without a frozen frame (BeginHold's bLive) */
	bool bHoldLive = false;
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
	/** Preset pictures (by index) and the iris picture that could not be loaded, and when: asked for again 15 s later, as a wardrobe picture is */
	TMap<int32, double> ThumbnailFailedAt;
	double IrisPickerFailedAt = -1.0;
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
	/** The view was widened for the webcam's Full body (once per start of the camera, not each time the tracker finds the body again) */
	bool bMocapWidened = false;
	/** A camera placed in the world (mwh.camera: a Creator capture's recorded camera), until a framing or an orbit */
	bool bAbsoluteCamera = false;
	FVector AbsoluteLocation = FVector::ZeroVector;
	FRotator AbsoluteRotation = FRotator::ZeroRotator;
	bool bPreviewLibraryShown = false;

	// Pointer interaction
	EMode Mode = EMode::None;
	/** The mouse button that started the current drag */
	FKey DragButton;
	/** The Creator's camera bookmarks (Ctrl+1..4 stores, 1..4 recalls): target, yaw, pitch, distance, lens */
	struct FBookmark { FVector Target; float Yaw; float Pitch; float Distance; float LensFov; };
	TArray<TOptional<FBookmark>> Bookmarks;   // (four, sized in the constructor)
	/** Orbit Selection's point on the character (unset: none picked yet), and whether F has still to go to it (the next F does, wherever the view is) */
	TOptional<FVector> SelectedPoint;
	bool bPointToFrame = false;
	/** F on the point: close up on it, from the front */
	void FramePoint();
	bool bBlendDrag = false;
	int32 PressGizmo = INDEX_NONE;
	/** The pressed part of the gizmo */
	int32 PressPart = INDEX_NONE;
	/** The held handle's Undo step, by name, from the press until it is pushed (TakePressStep); empty: none to push */
	FString PressStep;
	FVector2D PressPixel = FVector2D::ZeroVector;
	FVector2D LastPixel = FVector2D::ZeroVector;
	FVector DragPlanePoint = FVector::ZeroVector;
	FVector DragPlaneNormal = FVector::ForwardVector;
	FVector DragStartHit = FVector::ZeroVector;

	TArray<FHandle> Handles;
	/** How many of the handles are the face's (the body's follow on the Blend panel) */
	int32 NumFaceHandles = 0;
	/** Which of the face's handles the head itself hides in this view (empty: not known, and the side of the head they are on decides), and for what it was
	 *  found: the camera in the face's space, the face's shape, which the handles' places at rest go with, and the marker's radius (MwhSculptTools.cpp) */
	void UpdateHiddenHandles(const AMwhLiveFace& Face, const TArray<FVector>& Rest, float MarkerCm);
	TArray<bool> HiddenHandles;
	FVector HiddenFrom = FVector::ZeroVector;
	uint32 HiddenShape = 0;
	float HiddenMarkerCm = 0.f;
	double HiddenAt = 0.0;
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
	float FarPlane = 0.f;
	int32 QualityProfile = 0;
	int32 ViewModeChoice = 0;
	/** A shape's state as the history keeps it: in parts of 4 KB, a part that is as it was in the state kept before it shared with that one. A state
	 *  is 1.9 MB for the face and 1.3 MB for the body; a sculpted region changes 59 of the face's 472 parts, a blended one 87, and none of the
	 *  body's (measured on Ada), so 64 steps take some 20 MB instead of 209. (Deflate would only bring a face to 0.91 of its size) */
	struct FHistoryShape
	{
		TArray<TSharedPtr<const TArray<uint8>>> Parts;
		int32 Size = 0;
		bool IsEmpty() const { return Size == 0; }
		/** Keeps State, sharing Like's equal parts; returns the bytes that are its own */
		int32 Set(const TArray<uint8>& State, const FHistoryShape& Like);
		TArray<uint8> Get() const;
		bool Equals(const FHistoryShape& Other) const;
		/** The bytes of the parts that Other does not hold as well */
		int64 BytesBeside(const FHistoryShape& Other) const;
	};
	/** The shapes kept last: what the next ones are compared with */
	FHistoryShape LastFaceShape;
	FHistoryShape LastBodyShape;
	/** Fills an entry's shapes from the models' states */
	void KeepShapes(FHistoryEntry& Entry, const TArray<uint8>& Face, const TArray<uint8>& Body);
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
		/** The preset whose baked rig fits the face as it was (AMwhLiveFace::GetPresetKey), and the character's name (files and links carry it) */
		FString PresetKey;
		/** The rigs the head and the body came with, if they did (AMwhLiveFace::GetImportedHeadRig): the file's own bytes, shared, not copied */
		TSharedPtr<const TArray<uint8>> HeadRig;
		TSharedPtr<const TArray<uint8>> BodyRig;
		FString Name;
		/** The entry brings its name back (a name given, SetCharacterName; a whole character's entry always does) */
		bool bName = false;
		/** The saved character it was (MineId; a whole character's entry brings it back), and what the step did to one (Id 0: nothing) */
		int32 Mine = 0;
		bool bNameOfMyPreset = false;
		FMwhLibraryStep Library;
		/** The character's state (CharacterState) the entry returns to */
		int32 State = 0;
		/** CompareSide as it was: whether that character was Compare's A */
		int32 CompareSide = 0;
		/** The view before an import or New, which bring their own (bValid: this entry holds one) */
		FMwhViewSettings View;
		/** The wardrobe too (what it wears), for an edit that replaces the whole character */
		bool bWholeCharacter = false;
		/** ... and the preview material it was looked at in: a preset and an import show theirs in Skin (Compare's two: none, both are shown in the one that is on) */
		TOptional<EPreviewMaterial> Material;
		FMwhFaceLook Look;
		FHistoryShape FaceState;
		FHistoryShape BodyState;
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
		TOptional<FVector> CameraPoint;
		bool bCameraPointToFrame = false;
		/** Where the character's eyes were in that view (EyesOnActor) */
		FVector CameraEyes = FVector::ZeroVector;
	};
	/** A step is being put back: no entry is made by what it changes */
	bool bRestoringHistory = false;
	/** Pushes an entry of the given kind (Kind: 0 wardrobe, 1 environment, 2 camera, 3 the name); the steps of one burst of the same label are one entry */
	void PushKindEntry(const FString& Label, int32 Kind);
	/** Fills what an entry's kind holds (the wardrobe, the lighting, the camera) from the character as it is now */
	void CaptureKindState(FHistoryEntry& Entry) const;
	TArray<FHistoryEntry> UndoStack;
	TArray<FHistoryEntry> RedoStack;
	/** Compare's two characters (null: none) */
	TSharedPtr<const FHistoryEntry> CompareA;
	TSharedPtr<const FHistoryEntry> CompareB;
	/** The comparison's number (each A kept is a new one); CompareSide is that number while its A is on screen, with the edits made on it, else another */
	int32 CompareSerial = 0;
	int32 CompareSide = 0;
	/** The Undo step the last switch took (its Id): while it is the newest one, the switch back takes it away */
	int32 CompareStep = 0;
	int32 NextHistoryId = 1;
	/** BeginHistoryGroup: the id of the group's first entry (entries from it on are the group's), and whether it is open */
	int32 HistoryGroupFrom = 0;
	bool bHistoryGroup = false;
	/** The same label joins the last entry: within a moment of it, or always inside an open group (never across the group's start) */
	bool JoinsLastEntry(const FHistoryEntry& Last, const FString& Label, double Now, double Window) const;
	/** Undo (true) and Redo (false) presses waiting for the models to settle, oldest first, and since when the first one waits */
	TArray<bool> QueuedHistorySteps;
	double QueuedHistorySince = -1.0;
	/** The place in the history to go to (GoToHistory), before the steps above; INDEX_NONE: none waits */
	int32 QueuedHistoryPlace = INDEX_NONE;
	bool IsHistoryQueued() const { return !QueuedHistorySteps.IsEmpty() || QueuedHistoryPlace != INDEX_NONE; }
	/** Steps the history's entries over at once: each goes onto the other stack with the character as it was on its far side, and what they hold together is
	 *  put back in one restore */
	void JumpHistory(bool bUndo, int32 Steps);
	/** An edit is still on its way to the committed states (queued, on the models' task, being uploaded, a drag held, a hold): a step waits */
	bool IsHistoryBusy() const { return IsHolding() || IsStepBusy(/*bShapes*/ true, /*bWhole*/ false); }
	/** The same for steps of a kind. Without a shape (bShapes false: a colour, what is worn, the light, the name, the camera) they neither read nor load
	 *  one, so they do not wait for the models, a rig being made above all; and see CanStepOverHold */
	bool IsStepBusy(bool bShapes, bool bWhole) const;
	/** An edit that was asked for before an Undo, and waited for the models, takes its step now: that Undo is for it, and stays */
	bool bWaitedStep = false;
	/** The fixed body picked last: its type, the body's revision before and after it was asked for, and its Undo step (0: none) */
	struct FBodyPick
	{
		int32 Type = INDEX_NONE;
		int32 Before = 0;
		int32 After = 0;
		int32 Step = 0;
		/** Undo was pressed while its file waits for the connection (LetGoBodyReads) */
		bool bUndone = false;
	};
	FBodyPick BodyPick;
	/** A fixed body's file that the models' task waits for is not wanted any more. Over a connection that is gone it would hold up every edit after it: its
	 *  read ends, and its failure, which comes within BodyLetGoSeconds, is nobody's (TickIO) */
	void LetGoBodyReads(const FString& PathPart);
	double BodyLetGoAt = -1.0;
	static constexpr double BodyLetGoSeconds = 5.0;
	/** That body did not load: its step undoes nothing and goes, if nothing was done since */
	void TakeBackBodyPick();
	/** Undo and Redo presses that still wait are let go: the character they were pressed for is changed or replaced before their turn */
	void DropQueuedHistory(const TCHAR* Why);
	/** Takes the waiting steps, one per frame, each once the models are idle again */
	void TickHistory();
	/** The undo step a press took goes when its edit came to nothing (AMwhLiveFace::GetEmptyEdits): the ids from PressHistoryFrom on are that press's */
	void DropEmptyStep();
	int32 PressHistoryFrom = INDEX_NONE;
	int32 SeenEmptyEdits = 0;
	/** The entry that replaces the character with an entry's state (after pushing the current one onto the other stack); false if nothing was done */
	bool StepHistory(TArray<FHistoryEntry>& From, TArray<FHistoryEntry>& To);
	/** Before a step is taken over a hold (CanStepOverHold): a whole character's (bWhole) returns what the held one is to wear, which is not all on yet;
	 *  any other ends the hold, beside a piece that failed. Unset: what is worn is as the models have it */
	TOptional<FMwhWardrobeSettings> TakeHeldWardrobe(bool bWhole);
	FHistoryEntry CaptureHistory(const FString& Label, bool bGeometry, bool bWholeCharacter = false);
	/** Reads an entry's shapes on the models' task, after the edits queued before it (bStatesPending) */
	void RequestHistoryStates(FHistoryEntry& Entry);
	/** bFaceShape, bBodyShape false: that shape is on screen as the entry has it, and is not loaded again (a body's commit refits every garment, the
	 *  hair and the soft tissue, and makes the rig stale) */
	void RestoreHistory(const FHistoryEntry& Entry, bool bFaceShape = true, bool bBodyShape = true);
	/** Pushes an entry onto the undo stack (a new edit: the redo stack goes; bKeepRedo: a camera or a lighting step, which leaves the character as it
	 *  is, so what Redo brings back still fits it); at most MaxEntries of them, fewer when their shapes take much */
	void PushHistory(FHistoryEntry&& Entry, bool bKeepRedo = false);
	/** Takes the newest step off the undo stack as if it had not been made: what could be redone before it can be again */
	FHistoryEntry TakeBackLastStep();
	/** The redo steps the newest edit cleared, and that edit's entry (its Id; 0: none) */
	TArray<FHistoryEntry> ClearedRedo;
	int32 ClearedRedoBy = 0;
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
	/** The skin map a file was asked for last, and the files being unpacked, one for a map (another row can be picked meanwhile) */
	int32 SkinMapPick = INDEX_NONE;
	struct FSkinMapUnderWay
	{
		int32 Map = INDEX_NONE;
		FString File;
		FString Key;
	};
	TArray<FSkinMapUnderWay> SkinMapsUnderWay;
	FString SkinMapMessage;
	bool bOverrideTeeth = false;
	/** The files that came are the picked skin map: taken here (false: they are an import's) */
	bool TakeSkinMapFile(TArray<FMwhFile>& Files, const FString& Skipped);
	void TickSkinMaps();
	/** Forgets the files on their way for this map (INDEX_NONE: for every map, when another character comes) */
	void DropSkinMapsUnderWay(int32 Map = INDEX_NONE);
	/** A Teeth sub-tool is the one shown (its panel open and Teeth picked): the Creator opens the jaw then */
	bool IsTeethSubToolShown() const;
	/** The show-teeth expression follows a Teeth sub-tool being shown (bWasTeeth: whether one was before the change) */
	void SyncTeethExpression(bool bWasTeeth);
	/** Show Hands: on, what it put back when it goes off (the framing, the preview's face and body clips), and when it frames the hands (the
	 *  Creator waits for its pose to settle, at least 0.3 s) */
	bool bShowHands = false;
	EMwhFraming PreShowHandsFraming = EMwhFraming::Face;
	int32 PreShowHandsFaceClip = INDEX_NONE;
	int32 PreShowHandsBodyClip = INDEX_NONE;
	double ShowHandsFrameAt = 0.0;
	TSharedPtr<SMwhCreatorPanel> PanelWidget;
	TSharedPtr<SWidget> PanelRoot;
	int32 AppliedPreset = INDEX_NONE;
	int32 WantedPreset = INDEX_NONE;
	/** The preset whose body was asked for (ApplyBodyPreset) and is on its way, and the body as it was then: a body changed since is the newer choice */
	int32 WantedBodyPreset = INDEX_NONE;
	int32 WantedBodyRevision = 0;
	/** Blend slots' presets whose download failed (asked for again at the next press on a handle) */
	TSet<int32> FailedBlendPresets;
	// the character link: the one made, and one the page was opened with (decoded once its preset is there, then imported as a file is)
	FString ShareLink;
	FString ShareError;
	/** Make Link asked (the frame it was asked in): the link is built two frames on */
	bool bShareMaking = false;
	uint64 ShareAskedFrame = 0;
	double ShareAskedAt = 0.0;
	/** Copy Link pressed: the browser's answer is waited for */
	bool bShareCopying = false;
	/** Counts the character's changes (an edit, an undo or redo, a preset, an import); the link made last is of the count it was made at */
	int32 CharacterEdits = 0;
	int32 ShareLinkEdits = -1;
	void BuildShareLink();
	/** A link's character decoded: its face state written again by the face model (the link leaves out what the model derives), then imported */
	void FinishOpeningShareLink(FMwhCharacterDocument& Opened, bool bFaceRewritten);
	bool bShareCodeTaken = false;
	TArray<FMwhFile> PendingShareImport;
	/** A link's base: the character the app starts with (its look, wardrobe and light; its states, on the body it starts with, once that is
	 *  there), or a preset's states as this build writes them, taken as the hold that put it on ends (never later: an Undo brings the preset back
	 *  with the visitor's edits in it). The bases of the presets put on last are kept, the newest at the end */
	FMwhCharacterDocument StartDocument;
	bool bStartDocumentTaken = false;
	TArray<uint8> StartFaceState, StartBodyState;
	struct FShareBase
	{
		int32 Preset = INDEX_NONE;
		TArray<uint8> FaceState;
		TArray<uint8> BodyState;
	};
	TArray<FShareBase> ShareBases;
	/** The blank character's look, clothes and light, before a preset goes on screen */
	void TakeStartDocument();
	void TakeStartStates();
	void TakeShareBase(int32 Preset);
	/** Its second half: the base goes among the newest */
	void AddShareBase(FShareBase&& Base);
	/** The preset whose states are being read (TakeShareBase; INDEX_NONE: none) */
	int32 PendingShareBase = INDEX_NONE;
	const FShareBase* FindShareBase(int32 Preset) const;
	/** A link being opened: its code, waiting for its preset to be applied (INDEX_NONE: none) */
	FString OpeningShareCode;
	int32 OpeningSharePreset = INDEX_NONE;
	/** Its face state is being written again on the models' task; Serial: of the link that is opening (one that was left is not finished) */
	bool bOpeningShareRewrite = false;
	int32 OpeningShareSerial = 0;
	/** The history step its preset made (0: none): the link's import joins it */
	int32 OpeningShareStep = 0;
	void OpenShareLink(const FString& Code);
	/** The link being opened is given up (the visitor chose another character before it was there), and said so; nothing when none is */
	void LeaveShareLink();
	void TickShareLink();
	/** The base a link is made against: a preset (INDEX_NONE: the start character), false while its states are not there */
	bool ShareBase(int32 Index, FMwhCharacterDocument& OutBase) const;
	/** The preset among the ShareBases whose face and body this character's are closest to (INDEX_NONE: the start character's are) */
	int32 ClosestShareBase(const FMwhCharacterDocument& Shown) const;
	/** The preset the hold puts together (a hold for anything else: INDEX_NONE) */
	int32 HoldPreset = INDEX_NONE;
	TArray<int32> BlendSlots = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
	/** The slots' face and body states as the models get them, by preset: one shared copy each while the preset is in a slot (GetBlendStates) */
	TMap<int32, TSharedPtr<const TArray<uint8>>> BlendFaceStates;
	TMap<int32, TSharedPtr<const TArray<uint8>>> BlendBodyStates;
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
	/** A garment picked before the body was there: its kind, for ShowWornPlace once it is; what the view was last set for with mwh.Camera.WearView 2 (-1 nothing,
	 *  0 the clothes, 1 the hair) */
	FString PendingWornPlace;
	int32 WornFramed = -1;
	/** mwh.Input.Trace: the first camera move of a drag is logged with the page's clock, then the frame's render-thread and present times */
	uint64 TraceFrame = 0;
	/** A measurement drag: every constraint's pin and target as the drag sees them */
	TArray<bool> BodyDragActive;
	TArray<float> BodyDragTargets;
	bool bBodyMeasuring = false;
	/** A slider was taken while the last body change was still being uploaded: the drag starts as soon as the body takes it (its last value) */
	bool bBodyMeasureWaits = false;
	int32 BodyMeasureAsked = INDEX_NONE;
	float BodyMeasureAskedValue = 0.f;
	/** Pins changed (and a slider let go before its drag could start) while the body could not take an edit: the measurement, whether it is pinned,
	 *  and the value it is pinned at (unset: the one it has); taken as one step by TickBodyPins */
	TMap<int32, TPair<bool, TOptional<float>>> BodyPinsAsked;
	FString BodyPinsLabel;
	double BodyPinsSince = 0.0;
	/** An Undo or Redo was waiting already when the first of them was asked for: it goes first (else they do) */
	bool bPinsAfterHistory = false;
	void AskBodyPin(int32 Constraint, bool bPinned, const TOptional<float>& Value, const FString& Label);
	void TickBodyPins();
	bool bBodyFramed = false;
	/** The whole body asked for before it was there (with mwh.Camera.ToolView 1 by a body panel too): it is framed once it is there (any framing
	 *  since, the F key's or a view button's, settles it) */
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
		/** drag: with the pointer's own Undo step (mwh.stroke, mwh.blendstroke, mwh.blendboth) */
		bool bPointer = false;
		/** drag: a blend of the head and the body together (mwh.blendboth) */
		bool bBoth = false;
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
		/** ... presets' tiles instead */
		bool bPresetPicks = false;
	};
	TOptional<FStep> ScriptStep;
	/** mwh.after: lines that run at their time, whatever the step at hand waits for (tests of two actions inside one) */
	TArray<TPair<double, FString>> ScriptLater;
	void RunScriptLater();
	/** mwh.stroke: where the script holds the pointer */
	TOptional<FVector2D> ScriptPixel;

	/**
	 * mwh.record in the browser: each recorded frame is read back from the back buffer in its own frame (the game viewport's
	 * screenshot delegate) and written as a JPEG to Saved/MwhP2/rec/<name>_NNNN.jpg (the page's OPFS, which the page harness
	 * copies out at the end), with the engine's fixed time step on for the recording: frame k is game time k / 60 as natively,
	 * whatever the readback costs. Natively the frames are screenshots taken within the frame (Saved/MwhP2/shots).
	 * With mwh.Debug.PatchCount, on both: no frame is written, the patches of skin in it are counted (MwhPatchCount).
	 */
	void BeginWebRecording();
	void EndWebRecording();
	FDelegateHandle RecordShotHandle;
	FString RecordShotPath;
	bool bRecordFixedStepWas = false;
	double RecordFixedDeltaWas = 0.0;
	int32 RecordFramesWritten = 0;
};
