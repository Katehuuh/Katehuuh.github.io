// The history of edits: every edit the panel and the handles make is an entry that Undo and Redo (the arrows, Ctrl+Z and Ctrl+Y) step
// through; an entry holds the look, the shapes, what is worn, the lighting or the camera as they were. The rest of the controller is
// MwhSculptPlayerController.cpp.
#include "MwhSculptPlayerController.h"

#include "Framework/Application/SlateApplication.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "MwhBodyModel.h"
#include "MwhFaceModel.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhWebPrefetch.h"

namespace
{
	TAutoConsoleVariable<int32> CVarSkipSameShapes(TEXT("mwh.History.SkipSameShapes"), 1,
		TEXT("1 (the default): Undo and Redo load only the shape (the face's, the body's) that is another than the one on screen: undoing a face edit "
			"leaves the body, and with it the clothes, the hair, the soft tissue and the rig, alone. 0: both are loaded each time, as before cycle 8"),
		ECVF_Default);

	TAutoConsoleVariable<int32> CVarCameraSteps(TEXT("mwh.History.Camera"), 0,
		TEXT("0 (the default): framings, the lens and Orbit Selection are no steps of the history, as in the Creator: Undo takes back the last change of the "
			"character, whatever was looked at since. 1: each of them is a step, as before cycle 8"),
		ECVF_Default);
}

int32 AMwhSculptPlayerController::FHistoryShape::Set(const TArray<uint8>& State, const FHistoryShape& Like)
{
	constexpr int32 PartBytes = 4096;
	Size = State.Num();
	Parts.Reset(FMath::DivideAndRoundUp(Size, PartBytes));
	int32 Own = 0;
	for (int32 At = 0; At < Size; At += PartBytes)
	{
		const int32 Bytes = FMath::Min(PartBytes, Size - At);
		const int32 Index = Parts.Num();
		if (Like.Parts.IsValidIndex(Index) && Like.Parts[Index]->Num() == Bytes && FMemory::Memcmp(Like.Parts[Index]->GetData(), State.GetData() + At, Bytes) == 0)
		{
			Parts.Add(Like.Parts[Index]);
			continue;
		}
		Parts.Add(MakeShared<const TArray<uint8>>(State.GetData() + At, Bytes));
		Own += Bytes;
	}
	return Own;
}

TArray<uint8> AMwhSculptPlayerController::FHistoryShape::Get() const
{
	TArray<uint8> State;
	State.Reserve(Size);
	for (const TSharedPtr<const TArray<uint8>>& Part : Parts)
	{
		State.Append(*Part);
	}
	return State;
}

bool AMwhSculptPlayerController::FHistoryShape::Equals(const FHistoryShape& Other) const
{
	if (Size != Other.Size || Parts.Num() != Other.Parts.Num())
	{
		return false;
	}
	for (int32 Index = 0; Index < Parts.Num(); ++Index)
	{
		if (Parts[Index] != Other.Parts[Index] && *Parts[Index] != *Other.Parts[Index])
		{
			return false;
		}
	}
	return true;
}

int64 AMwhSculptPlayerController::FHistoryShape::BytesBeside(const FHistoryShape& Other) const
{
	int64 Bytes = 0;
	for (int32 Index = 0; Index < Parts.Num(); ++Index)
	{
		if (!Other.Parts.IsValidIndex(Index) || Other.Parts[Index] != Parts[Index])
		{
			Bytes += Parts[Index]->Num();
		}
	}
	return Bytes;
}

void AMwhSculptPlayerController::KeepShapes(FHistoryEntry& Entry, const TArray<uint8>& Face, const TArray<uint8>& Body)
{
	const int32 FaceOwn = Entry.FaceState.Set(Face, LastFaceShape);
	const int32 BodyOwn = Entry.BodyState.Set(Body, LastBodyShape);
	LastFaceShape = Entry.FaceState;
	if (!Entry.BodyState.IsEmpty())
	{
		LastBodyShape = Entry.BodyState;
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HISTORY_SHAPES %s own_kb=%d of_kb=%d undo=%d redo=%d"), *Entry.Label, (FaceOwn + BodyOwn) / 1024,
		(Face.Num() + Body.Num()) / 1024, UndoStack.Num(), RedoStack.Num()));
}

AMwhSculptPlayerController::FHistoryEntry AMwhSculptPlayerController::CaptureHistory(const FString& Label, bool bGeometry, bool bWholeCharacter)
{
	FHistoryEntry Entry;
	Entry.Label = Label;
	Entry.bGeometry = bGeometry;
	Entry.bWholeCharacter = bWholeCharacter;
	Entry.At = FPlatformTime::Seconds();
	Entry.Preset = AppliedPreset;
	Entry.Name = CharacterName;
	Entry.bNameOfMyPreset = bNameOfMyPreset;
	Entry.Mine = MineId;
	Entry.State = CharacterState;
	Entry.CompareSide = CompareSide;
	// an import brings its own light rotation (and a preset may, mwh.Preset.LightRotation): their entries keep the lighting as it was, as an environment step does
	Entry.bEnvironment = bWholeCharacter;
	if (const AMwhLiveFace* Face = GetFace())
	{
		Entry.Look = Face->GetLook();
		Entry.PresetKey = Face->GetPresetKey();
		Entry.HeadRig = Face->GetImportedHeadRig();
		Entry.BodyRig = Face->GetImportedBodyRig();
		if (bWholeCharacter)
		{
			Entry.Wardrobe = Face->GetWardrobe();
			Entry.Material = PreviewMaterial;
		}
		if (bGeometry)
		{
			// The shapes are the models' committed states, which the models' task replaces when an edit commits. While an edit is on its way
			// to them they are read on that task, after it (RequestHistoryStates): read here, the entry would hold the shapes from before that
			// edit, and the game thread would read a state the task is replacing
			if (Face->HasWorkInFlight())
			{
				Entry.bStatesPending = true;
			}
			else
			{
				KeepShapes(Entry, Face->SerializeFace(), Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Ready ? Face->SerializeBody() : TArray<uint8>());
			}
		}
	}
	CaptureKindState(Entry);
	return Entry;
}

void AMwhSculptPlayerController::RequestHistoryStates(FHistoryEntry& Entry)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || !Entry.bStatesPending)
	{
		return;
	}
	struct FStates
	{
		TArray<uint8> Face;
		TArray<uint8> Body;
	};
	const TSharedRef<FStates> States = MakeShared<FStates>();
	const bool bBody = Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Ready;
	const int32 Id = Entry.Id;
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	Face->RunModelJob([States, bBody](FMwhFaceModel& FaceModel, FMwhBodyModel* BodyModel, FMwhFaceRig&)
		{
			States->Face = FaceModel.SerializeCommitted();
			if (bBody && BodyModel)
			{
				States->Body = BodyModel->SerializeCommitted();
			}
		},
		[Weak, States, Id]()
		{
			AMwhSculptPlayerController* Self = Weak.Get();
			if (!Self)
			{
				return;
			}
			for (TArray<FHistoryEntry>* Stack : { &Self->UndoStack, &Self->RedoStack })
			{
				for (FHistoryEntry& Held : *Stack)
				{
					if (Held.Id == Id && Held.bStatesPending)
					{
						Self->KeepShapes(Held, States->Face, States->Body);
						Held.bStatesPending = false;
						return;
					}
				}
			}
		});
}

void AMwhSculptPlayerController::PushHistory(FHistoryEntry&& Entry, bool bKeepRedo)
{
	if (IsHistoryQueued() && !bWaitedStep)
	{
		// (an Undo that still waits was pressed for the step that was the newest one then: taken after this one, it would take this one back)
		DropQueuedHistory(TEXT("another edit was made"));
		ShowToast(TEXT("Undo was let go: you changed something else before its turn came. Press it again if you still want it."), 4.0);
	}
	if (!bKeepRedo && !IsHolding() && FailedPreset != INDEX_NONE)
	{
		// (the visitor goes on with his own character: the message of a preset that did not come goes, and a link that waited for it)
		FailedPreset = INDEX_NONE;
		StartPresetIndex = INDEX_NONE;   // (the start's character picked later is a pick like any other, with its own clothes)
		LeaveShareLink();
	}
	Entry.Id = NextHistoryId++;
	UndoStack.Add(MoveTemp(Entry));
	RequestHistoryStates(UndoStack.Last());
	if (!bKeepRedo)
	{
		// (kept until the next step: an edit that is taken back, a colour cancelled, gives them back)
		ClearedRedoBy = RedoStack.IsEmpty() ? 0 : UndoStack.Last().Id;
		ClearedRedo = MoveTemp(RedoStack);
		RedoStack.Reset();
	}
	constexpr int32 MaxEntries = 64;
	if (UndoStack.Num() > MaxEntries)
	{
		UndoStack.RemoveAt(0, UndoStack.Num() - MaxEntries);
	}
	// ... and what their shapes take: the step of a preset shares nothing with the one before it, 3 MB each. The oldest go, but thirty stay, and so does an
	// unsaved character that another one took the place of: it is nowhere else
	constexpr int64 MaxBytes = 96 * 1024 * 1024;
	constexpr int32 FewestEntries = 30;
	const FHistoryShape Nothing = FHistoryShape();
	const FHistoryEntry* Newer = nullptr;
	int64 Bytes = 0;
	for (int32 Index = UndoStack.Num() - 1; Index >= 0; --Index)
	{
		const FHistoryEntry& Held = UndoStack[Index];
		if (!Held.bGeometry || Held.bStatesPending)
		{
			continue;
		}
		const FHistoryShape& NewerFace = Newer ? Newer->FaceState : Nothing;
		const FHistoryShape& NewerBody = Newer ? Newer->BodyState : Nothing;
		Bytes += Held.FaceState.BytesBeside(NewerFace) + Held.BodyState.BytesBeside(NewerBody);
		Bytes += Held.HeadRig && !(Newer && Newer->HeadRig == Held.HeadRig) ? Held.HeadRig->Num() : 0;
		Bytes += Held.BodyRig && !(Newer && Newer->BodyRig == Held.BodyRig) ? Held.BodyRig->Num() : 0;
		Newer = &Held;
		if (Bytes > MaxBytes && UndoStack.Num() - Index > FewestEntries)
		{
			const int32 Unsaved = UndoStack.IndexOfByPredicate([this](const FHistoryEntry& Other) { return Other.State == LeftUnsaved; });
			const int32 Dropped = Unsaved == INDEX_NONE ? Index + 1 : FMath::Min(Index + 1, Unsaved);
			if (Dropped > 0)
			{
				UndoStack.RemoveAt(0, Dropped);
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HISTORY_TRIMMED dropped=%d undo=%d"), Dropped, UndoStack.Num()));
			}
			break;
		}
	}
}

AMwhSculptPlayerController::FHistoryEntry AMwhSculptPlayerController::TakeBackLastStep()
{
	FHistoryEntry Entry = UndoStack.Pop();
	if (ClearedRedoBy == Entry.Id && RedoStack.IsEmpty())
	{
		RedoStack = MoveTemp(ClearedRedo);
		ClearedRedo.Reset();
		ClearedRedoBy = 0;
	}
	return Entry;
}

void AMwhSculptPlayerController::HoldAndRestore(const TSharedRef<const FHistoryEntry>& Entry, bool bFaceShape, bool bBodyShape)
{
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	BeginHold(Entry->Label, [Weak, Entry, bFaceShape, bBodyShape]()
		{
			if (AMwhSculptPlayerController* Self = Weak.Get())
			{
				Self->RestoreHistory(*Entry, bFaceShape, bBodyShape);
			}
		});
	// (after BeginHold, which clears it: the hold now puts this entry together)
	HoldEntry = Entry;
}

void AMwhSculptPlayerController::RestoreHistory(const FHistoryEntry& Entry, bool bFaceShape, bool bBodyShape)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face)
	{
		return;
	}
	// (putting a step back changes the lighting and the camera through the same calls a visitor's choices use: none of it is a new step)
	TGuardValue<bool> Restoring(bRestoringHistory, true);
	bHoldChanged = IsHolding();
	++CharacterEdits;
	CharacterState = Entry.State;
	CompareSide = Entry.CompareSide;
	LeftUnsaved = LeftUnsaved == CharacterState ? INDEX_NONE : LeftUnsaved;
	if (Entry.bGeometry)
	{
		if (bFaceShape && !Entry.FaceState.IsEmpty())
		{
			FMwhFaceEdit Edit;
			Edit.State = MakeShared<const TArray<uint8>>(Entry.FaceState.Get());
			Face->ApplyFaceEdit(Edit);
		}
		if (bBodyShape && !Entry.BodyState.IsEmpty())
		{
			Face->LoadBodyState(Entry.BodyState.Get());
		}
		// (the Presets panel highlights the preset the character is again, or none)
		AppliedPreset = Entry.Preset;
	}
	if (Entry.bWholeCharacter || Entry.bName)
	{
		// (a preset and an import brought their own name: files, links and packages carry the one it had)
		CharacterName = Entry.Name;
		bNameOfMyPreset = Entry.bNameOfMyPreset;
	}
	if (Entry.bWholeCharacter)
	{
		MineId = Entry.Mine;
	}
	// the show-teeth expression follows the panel that is open (the Teeth tool's), not the history: an entry made in the Teeth tool would
	// otherwise bring the open mouth back on another panel (as a preset keeps it, ApplyCharacter)
	FMwhFaceLook Look = Entry.Look;
	Look.HeadModelSettings.Teeth.EnableShowTeethExpression = Face->GetLook().HeadModelSettings.Teeth.EnableShowTeethExpression;
	Face->SetLook(Look);
	if (Entry.bGeometry)
	{
		// (after the edits above, which each count as a change of the face: it is the preset's own face again, and its baked rig fits it, or it is not)
		Face->SetPresetKey(Entry.PresetKey);
	}
	// (of every step: a slider of the look, the head's scale or a tooth's length, ends the rig the head came with too, and its Undo brings that face back)
	Face->SetImportedRigs(Entry.HeadRig, Entry.BodyRig);
	if (Entry.bWholeCharacter || Entry.bWardrobe)
	{
		// (what it wore: its grooms and outfit, fetched again if they were taken off. The hair cards' switch is no part of a step on what is worn: the
		// Creator has it among its viewport's settings, FMetaHumanCharacterViewportSettings. Nor of a preset's step or Compare: only an import, which brings its
		// own, has the view before it in its entry)
		FMwhWardrobeSettings Worn = Entry.Wardrobe;
		if (!Entry.View.bValid)
		{
			Worn.bAlwaysUseHairCards = Face->GetWardrobe().bAlwaysUseHairCards;
		}
		Face->SetWardrobe(Worn, Entry.bWholeCharacter);
	}
	if (Entry.bEnvironment)
	{
		SetEnvironment(Entry.Environment);
		SetLightRotation(Entry.LightRotation);
		SetBackgroundColor(Entry.Background);
	}
	if (Entry.bCamera)
	{
		// the camera as it was: its goal, the lens, the framing the Camera menu shows; the picture glides back
		Target = Entry.CameraTarget;
		Yaw = Entry.CameraYaw;
		Pitch = Entry.CameraPitch;
		Distance = Entry.CameraDistance;
		SetLensFov(Entry.CameraLensFov);
		Framing = Entry.CameraFraming;
		SelectedPoint = Entry.CameraPoint;
		bPointToFrame = Entry.bCameraPointToFrame;
		if (IsHolding())
		{
			// (a jump over a camera step and a preset: the hold's end moves the camera on from the character that this view was on, not from the one on screen)
			HoldEyes = Entry.CameraEyes;
		}
		PanOffset = FVector::ZeroVector;
		bCameraFramed = false;
		bAbsoluteCamera = false;
		SmoothCamera();
	}
	// (after the camera: a view that names another framing than the camera's is the older of the two, JumpHistory)
	ApplyView(Entry.View);
	if (Entry.bWholeCharacter && Entry.Material.IsSet() && Entry.Material.GetValue() != PreviewMaterial)
	{
		// (after the view, for the same reason: a jump over an import and an older preset ends in the material that one was picked in)
		SetPreviewMaterial(Entry.Material.GetValue());
	}
}

bool AMwhSculptPlayerController::RefuseEditWhileHolding()
{
	if (!IsHoldClosed())
	{
		return false;
	}
	// (a light drag held through it asks every frame: one line a second)
	const double Now = FPlatformTime::Seconds();
	if (Now - EditRefusedAt > 1.0)
	{
		EditRefusedAt = Now;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EDIT_REFUSED holding=%s failed_preset=%d"), *HoldLabel, FailedPreset));
	}
	ShowToast(!GetConnectionText().IsEmpty() ? (CanLeaveHeldPreset() ? TEXT("The connection is gone, so the new character has to wait. Press Undo for the character before it.")
			: TEXT("The connection is gone, so the character has to wait. It goes on by itself once it is back."))
		: FailedPreset != INDEX_NONE ? (CanLeaveHeldPreset() ? TEXT("The preset did not load. Press Retry, or Undo for the character before it, or pick another preset.")
			: TEXT("The preset did not load. Press Retry or pick another preset first."))
		: TEXT("The character is still being put together. Try again in a moment."), 3.0);
	return true;
}

void AMwhSculptPlayerController::BeginEdit(const FString& Label, bool bGeometry, bool bWholeCharacter)
{
	const AMwhLiveFace* Face = GetFace();
	// (under a hold no edit is taken (RefuseEditWhileHolding), except under a quiet one, whose character is complete, and beside a failure; a whole
	// character picked over one that is not complete keeps the entry that one began with)
	const bool bHeld = bWholeCharacter ? IsHolding() && !bHoldQuiet : IsHoldClosed();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || bHeld || bRestoringHistory)
	{
		return;
	}
	if (IsHolding() && !bHoldQuiet && !bWholeCharacter)
	{
		// (beside a piece that failed: the visitor goes on with the character as it is, so he sees it. The message and its Retry stay)
		EndHold(TEXT("edited beside a failure"), /*bWhole*/ false);
	}
	// (a link made before this edit is of another character now)
	++CharacterEdits;
	const int32 StateBefore = CharacterState;
	const int32 SideBefore = CompareSide;
	if (!bWholeCharacter)
	{
		// (a preset or an import is a state of its own once it is there; until then, and if it fails, the character is the one it was)
		CharacterState = CharacterEdits;
		CompareSide = CompareB.IsValid() ? CompareSide : 0;   // (with no B yet, a changed A is B)
	}
	else
	{
		// (a skin map still being unpacked was picked for the character that goes)
		DropSkinMapsUnderWay();
	}
	const double Now = FPlatformTime::Seconds();
	if (!bGeometry && UndoStack.Num() > 0 && RedoStack.IsEmpty())
	{
		// the steps of one drag (or one burst of clicks on one control) are one entry (never with a step that Undo or Redo went back to: Redo
		// would keep steps that this edit has made out of date)
		FHistoryEntry& Last = UndoStack.Last();
		const double Window = Label.IsEmpty() ? 0.4 : 1.2;
		if (!Last.bGeometry && JoinsLastEntry(Last, Label, Now, Window))
		{
			Last.At = Now;
			return;
		}
	}
	FHistoryEntry Entry = CaptureHistory(Label, bGeometry, bWholeCharacter);
	Entry.At = Now;
	Entry.State = StateBefore;
	Entry.CompareSide = SideBefore;
	PushHistory(MoveTemp(Entry));
}

bool AMwhSculptPlayerController::JoinsLastEntry(const FHistoryEntry& Last, const FString& Label, double Now, double Window) const
{
	if (Last.Label != Label)
	{
		return false;
	}
	if (bHistoryGroup)
	{
		// (inside a group its own entry takes every step, however long the visitor took; one from before the group is left alone)
		return Last.Id >= HistoryGroupFrom;
	}
	return Now - Last.At < Window;
}

void AMwhSculptPlayerController::BeginHistoryGroup()
{
	bHistoryGroup = true;
	HistoryGroupFrom = NextHistoryId;
}

void AMwhSculptPlayerController::EndHistoryGroup(bool bDiscard)
{
	if (!bHistoryGroup)
	{
		return;
	}
	bHistoryGroup = false;
	int32 Dropped = 0;
	// (a cancelled group has put the value it showed back, which is not all it wrote: a colour of both eyes shows the left one's. Its entries hold the
	// character as it was; one that replaced the character meanwhile, an import dropped on the page, is not the group's)
	while (bDiscard && UndoStack.Num() > 0 && UndoStack.Last().Id >= HistoryGroupFrom && !UndoStack.Last().bGeometry)
	{
		RestoreHistory(TakeBackLastStep(), /*bFaceShape*/ false, /*bBodyShape*/ false);
		++Dropped;
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HISTORY_GROUP end discard=%d dropped=%d undo=%d top=%s"), bDiscard ? 1 : 0, Dropped, UndoStack.Num(),
		UndoStack.Num() > 0 ? *UndoStack.Last().Label : TEXT("-")));
}

bool AMwhSculptPlayerController::IsStepBusy(bool bShapes, bool bWhole) const
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || (IsHolding() && !CanStepOverHold(bWhole)))
	{
		return true;
	}
	// (a pin, or a measurement let go, that waits for the body: it goes before an Undo pressed after it, as an edit of the face that waits does)
	if (!BodyPinsAsked.IsEmpty() && !bPinsAfterHistory)
	{
		return true;
	}
	// (an edit waiting for its turn; a drag, a blend or a look slider still held)
	if ((WaitingEdit && !bWaitingAfterHistory) || PendingFaceBlend.IsSet() || (PresetBlend.IsSet() && PresetBlend->bStepTaken) || Face->IsBlending() || Face->IsRigHeld())
	{
		return true;
	}
	// (an edit queued, on the models' task or being uploaded; the body arriving; an entry's shapes still being read)
	return bShapes && (Face->HasWorkInFlight() || Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Loading || Face->IsBodyArrivalWaiting());
}

void AMwhSculptPlayerController::DropQueuedHistory(const TCHAR* Why)
{
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HISTORY_DROPPED steps=%d place=%d (%s)"), QueuedHistorySteps.Num(), QueuedHistoryPlace, Why));
	QueuedHistorySteps.Reset();
	QueuedHistoryPlace = INDEX_NONE;
	QueuedHistorySince = -1.0;
}

void AMwhSculptPlayerController::DropEmptyStep()
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetEmptyEdits() == SeenEmptyEdits)
	{
		return;
	}
	SeenEmptyEdits = Face->GetEmptyEdits();
	// (a landmark's edit comes to nothing only on the models' task: a preset picked meanwhile is a step of its own, and stays)
	if (PressHistoryFrom != INDEX_NONE && UndoStack.Num() > 0 && UndoStack.Last().Id >= PressHistoryFrom && !UndoStack.Last().bWholeCharacter)
	{
		CharacterState = TakeBackLastStep().State;   // (nothing changed: a saved character still is, and Compare's A is still A)
	}
	PressHistoryFrom = INDEX_NONE;
}

void AMwhSculptPlayerController::TickHistory()
{
	DropEmptyStep();
	// (a group's popup went without closing, with its panel rebuilt under it: the group ends as a click outside would end it)
	if (bHistoryGroup && FSlateApplication::IsInitialized() && !FSlateApplication::Get().AnyMenusVisible())
	{
		EndHistoryGroup(/*bDiscard*/ false);
	}
	if (!IsHistoryQueued())
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	const bool bJump = QueuedHistoryPlace != INDEX_NONE;
	const int32 Place = bJump ? FMath::Clamp(QueuedHistoryPlace, 0, UndoStack.Num() + RedoStack.Num()) : 0;
	const bool bUndo = bJump ? Place < UndoStack.Num() : QueuedHistorySteps[0];
	const int32 Steps = bJump ? FMath::Abs(UndoStack.Num() - Place) : 1;
	if (bUndo && Steps > 0 && CanLeaveHeldPreset())
	{
		// (a preset still being put together, or one that failed: it is taken back now, not waited for and then taken off. A place further back is gone to from
		// the character before it)
		const FString Left = UndoStack.Last().Label;
		if (!bJump)
		{
			QueuedHistorySteps.RemoveAt(0);
		}
		else if (Steps == 1)
		{
			QueuedHistoryPlace = INDEX_NONE;
		}
		QueuedHistorySince = IsHistoryQueued() ? Now : -1.0;
		LeaveShareLink();
		LeaveHeldPreset(TEXT("undone"));
		ShowToast(FString::Printf(TEXT("Undo: %s"), *Left), 1.5);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_UNDO %s undo=%d redo=%d"), *Left, UndoStack.Num(), RedoStack.Num()));
		return;
	}
	if (bUndo && Steps > 0 && CanLeaveFixedBody() && MwhWebPrefetch::IsLineDown() && (BodyLetGoAt < 0.0 || Now - BodyLetGoAt > 1.0))
	{
		// (a fixed body whose file waits for the connection: the models would wait with it, and this Undo with them. Its read ends, and TickIO takes the step.
		// Asked for again each second: the read may not have begun, behind the file of a body picked before it, which goes first)
		BodyPick.bUndone = true;
		LetGoBodyReads(TEXT("FixedCompatibility/"));
	}
	TArray<FHistoryEntry>& From = bUndo ? UndoStack : RedoStack;
	bool bPending = false, bGeometry = false, bWhole = false;
	for (int32 Index = FMath::Max(0, From.Num() - Steps); Index < From.Num(); ++Index)
	{
		bPending |= From[Index].bStatesPending;
		bGeometry |= From[Index].bGeometry;
		bWhole |= From[Index].bWholeCharacter;
	}
	if (IsStepBusy(bGeometry || bWhole, bWhole) || bPending)
	{
		// (a step that changes the face or the body does not wait for a rig that will not fit it)
		if (bGeometry && GetFace())
		{
			GetFace()->CancelRig();
		}
		// (a character that stays busy, a download that stalls: the presses are dropped and the visitor told, rather than taken much later)
		if (Now - QueuedHistorySince > 30.0)
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HISTORY_DROPPED steps=%d"), QueuedHistorySteps.Num() + (bJump ? Steps : 0)));
			QueuedHistorySteps.Reset();
			QueuedHistoryPlace = INDEX_NONE;
			QueuedHistorySince = -1.0;
			ShowToast(TEXT("Undo and Redo wait for the character: it is still busy. Try again in a moment."), 3.0);
		}
		return;
	}
	if (bJump && Steps != 1)
	{
		QueuedHistoryPlace = INDEX_NONE;
		QueuedHistorySince = QueuedHistorySteps.IsEmpty() ? -1.0 : Now;
		if (Steps > 1)
		{
			JumpHistory(bUndo, Steps);
		}
		return;
	}
	// one step a frame: each step queues its own edit, which the next one waits for (a place one step away is that step)
	if (bJump)
	{
		QueuedHistoryPlace = INDEX_NONE;
	}
	else
	{
		QueuedHistorySteps.RemoveAt(0);
	}
	QueuedHistorySince = QueuedHistorySteps.IsEmpty() ? -1.0 : Now;
	const FString Label = From.IsEmpty() ? FString() : From.Last().Label;
	if (!StepHistory(From, bUndo ? RedoStack : UndoStack))
	{
		return;
	}
	ShowToast(Label.IsEmpty() ? FString(bUndo ? TEXT("Undo") : TEXT("Redo")) : FString::Printf(TEXT("%s: %s"), bUndo ? TEXT("Undo") : TEXT("Redo"), *Label), 1.5);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN %s %s undo=%d redo=%d"), bUndo ? TEXT("MWH_UNDO") : TEXT("MWH_REDO"), *Label, UndoStack.Num(), RedoStack.Num()));
}

bool AMwhSculptPlayerController::StepHistory(TArray<FHistoryEntry>& From, TArray<FHistoryEntry>& To)
{
	if (From.IsEmpty() || IsStepBusy(From.Last().bGeometry || From.Last().bWholeCharacter, From.Last().bWholeCharacter) || From.Last().bStatesPending)
	{
		return false;
	}
	const TOptional<FMwhWardrobeSettings> Coming = TakeHeldWardrobe(From.Last().bWholeCharacter);
	if (From.Last().bWholeCharacter)
	{
		// (a press on a handle that still waits for its drag would take the other character's)
		DropHeldEdits();
	}
	FHistoryEntry Entry = From.Pop();
	// (what the character is now goes onto the other stack, of the same kind, so stepping back again returns to it; nothing is on its way to
	// the models now (IsHistoryBusy), so their committed states are the character on screen)
	FHistoryEntry Now = CaptureHistory(Entry.Label, Entry.bGeometry, Entry.bWholeCharacter);
	Now.Id = NextHistoryId++;
	Now.At = 0.0;   // (no edit joins a step that was undone or redone)
	Now.bWardrobe = Entry.bWardrobe;
	Now.bEnvironment = Entry.bEnvironment;
	Now.bCamera = Entry.bCamera;
	Now.bName = Entry.bName;
	Now.Library = TakeLibraryStep(Entry.Library);
	if (Entry.View.bValid)
	{
		Now.View = CaptureView();
	}
	CaptureKindState(Now);
	if (Coming.IsSet())
	{
		Now.Wardrobe = Coming.GetValue();
	}
	// (a shape that is on screen as the entry has it stays: only what the step changed is loaded)
	const bool bSkipSame = CVarSkipSameShapes.GetValueOnGameThread() != 0;
	const bool bFaceShape = !bSkipSame || !Now.FaceState.Equals(Entry.FaceState);
	const bool bBodyShape = !bSkipSame || !Now.BodyState.Equals(Entry.BodyState);
	if (Entry.bGeometry)
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HISTORY_STEP %s face=%d body=%d"), *Entry.Label, bFaceShape ? 1 : 0, bBodyShape ? 1 : 0));
	}
	To.Add(MoveTemp(Now));
	if (Entry.bWholeCharacter)
	{
		// a preset or an import (and their redo) replaces the whole character, clothes and framing too: put together under a hold, so the
		// frame stays until it is complete and the camera follows its head back (the grooms and outfit are fetched again if need be)
		DropWaitingExport();
		if (&To == &UndoStack && IsUnsaved())
		{
			LeftUnsaved = CharacterState;   // (a redo puts the unsaved character away again, as the pick it repeats did: leaving asks for it)
		}
		LetGoHeldFetches();
		HoldAndRestore(MakeShared<const FHistoryEntry>(MoveTemp(Entry)), bFaceShape, bBodyShape);
		return true;
	}
	RestoreHistory(Entry, bFaceShape, bBodyShape);
	return true;
}

TOptional<FMwhWardrobeSettings> AMwhSculptPlayerController::TakeHeldWardrobe(bool bWhole)
{
	TOptional<FMwhWardrobeSettings> Coming;
	if (IsHolding() && !bWhole)
	{
		// (a step beside a piece that failed: seen, as an edit there is)
		EndHold(TEXT("a step beside a failure"), /*bWhole*/ false);
	}
	else if (IsHolding() && IsHoldUntouched())
	{
		// (its hair and clothes are not all on: the character on the models wears what was there before in their places)
		Coming = HoldEntry.IsValid() ? TOptional<FMwhWardrobeSettings>(HoldEntry->Wardrobe) : HoldWardrobe;
	}
	return Coming;
}

void AMwhSculptPlayerController::JumpHistory(bool bUndo, int32 Steps)
{
	TArray<FHistoryEntry>& From = bUndo ? UndoStack : RedoStack;
	TArray<FHistoryEntry>& To = bUndo ? RedoStack : UndoStack;
	Steps = FMath::Min(Steps, From.Num());
	// what the steps hold together: the character as it is now, in all of it
	bool bGeometry = false;
	bool bWholeCharacter = false;
	bool bView = false;
	FHistoryEntry Kinds;
	for (int32 Index = From.Num() - Steps; Index < From.Num(); ++Index)
	{
		const FHistoryEntry& Entry = From[Index];
		bGeometry |= Entry.bGeometry;
		bWholeCharacter |= Entry.bWholeCharacter;
		bView |= Entry.View.bValid;
		Kinds.bWardrobe |= Entry.bWardrobe;
		Kinds.bEnvironment |= Entry.bEnvironment;
		Kinds.bCamera |= Entry.bCamera;
		Kinds.bName |= Entry.bName;
	}
	const TOptional<FMwhWardrobeSettings> Coming = TakeHeldWardrobe(bWholeCharacter);
	if (bWholeCharacter)
	{
		// (a press on a handle that still waits for its drag would take the other character's)
		DropHeldEdits();
		DropWaitingExport();
	}
	FHistoryEntry Shown = CaptureHistory(From.Last().Label, bGeometry, bWholeCharacter);
	Shown.At = 0.0;   // (as StepHistory)
	Shown.bWardrobe = Kinds.bWardrobe;
	Shown.bEnvironment = Kinds.bEnvironment;
	Shown.bCamera = Kinds.bCamera;
	Shown.bName = Kinds.bName;
	CaptureKindState(Shown);
	if (Coming.IsSet())
	{
		Shown.Wardrobe = Coming.GetValue();
	}
	if (bView)
	{
		Shown.View = CaptureView();
	}
	const FHistoryShape FaceBefore = Shown.FaceState;
	const FHistoryShape BodyBefore = Shown.BodyState;
	for (int32 Step = 0; Step < Steps; ++Step)
	{
		const FHistoryEntry Entry = From.Pop();
		// (onto the other stack: what the character is on this side of the step, of the step's own kind, as StepHistory keeps it)
		FHistoryEntry Back = Shown;
		Back.Label = Entry.Label;
		Back.Id = NextHistoryId++;
		Back.bGeometry = Entry.bGeometry;
		Back.bWholeCharacter = Entry.bWholeCharacter;
		Back.bWardrobe = Entry.bWardrobe;
		Back.bEnvironment = Entry.bEnvironment;
		Back.bCamera = Entry.bCamera;
		Back.bName = Entry.bName;
		Back.Library = TakeLibraryStep(Entry.Library);
		if (!Entry.bGeometry)
		{
			Back.FaceState = FHistoryShape();
			Back.BodyState = FHistoryShape();
		}
		if (!Entry.View.bValid)
		{
			Back.View = FMwhViewSettings();
		}
		To.Add(MoveTemp(Back));
		if (!bUndo && Entry.bWholeCharacter && !SavedStates.Contains(Shown.State))
		{
			LeftUnsaved = Shown.State;   // (as StepHistory: a redo puts this unsaved character away again)
		}
		// (and on its other side: what the step holds takes the place of what was there)
		Shown.Look = Entry.Look;
		Shown.HeadRig = Entry.HeadRig;
		Shown.BodyRig = Entry.BodyRig;
		Shown.State = Entry.State;
		Shown.CompareSide = Entry.CompareSide;
		if (Entry.bGeometry)
		{
			if (!Entry.FaceState.IsEmpty())
			{
				Shown.FaceState = Entry.FaceState;
			}
			if (!Entry.BodyState.IsEmpty())
			{
				Shown.BodyState = Entry.BodyState;
			}
			Shown.Preset = Entry.Preset;
			Shown.PresetKey = Entry.PresetKey;
		}
		if (Entry.bWholeCharacter || Entry.bName)
		{
			Shown.Name = Entry.Name;
			Shown.bNameOfMyPreset = Entry.bNameOfMyPreset;
		}
		if (Entry.bWholeCharacter || Entry.bWardrobe)
		{
			// (the hair cards' switch only from an import's step, as step by step: RestoreHistory)
			const bool bCards = Entry.View.bValid ? Entry.Wardrobe.bAlwaysUseHairCards : Shown.Wardrobe.bAlwaysUseHairCards;
			Shown.Wardrobe = Entry.Wardrobe;
			Shown.Wardrobe.bAlwaysUseHairCards = bCards;
		}
		if (Entry.bWholeCharacter)
		{
			Shown.Mine = Entry.Mine;
			Shown.Label = Entry.Label;
			Shown.Material = Entry.Material;
		}
		if (Entry.bEnvironment)
		{
			Shown.Environment = Entry.Environment;
			Shown.LightRotation = Entry.LightRotation;
			Shown.Background = Entry.Background;
		}
		if (Entry.bCamera)
		{
			Shown.CameraTarget = Entry.CameraTarget;
			Shown.CameraYaw = Entry.CameraYaw;
			Shown.CameraPitch = Entry.CameraPitch;
			Shown.CameraDistance = Entry.CameraDistance;
			Shown.CameraLensFov = Entry.CameraLensFov;
			Shown.CameraFraming = Entry.CameraFraming;
			Shown.CameraPoint = Entry.CameraPoint;
			Shown.bCameraPointToFrame = Entry.bCameraPointToFrame;
			Shown.CameraEyes = Entry.CameraEyes;
			if (Shown.View.bValid)
			{
				// (an import stepped over before this holds the framing it began with: from here on it is this step's)
				TGuardValue<EMwhFraming> FramingThen(Framing, Entry.CameraFraming);
				Shown.View.Camera = CaptureView().Camera;
			}
		}
		if (Entry.View.bValid)
		{
			Shown.View = Entry.View;
		}
	}
	const bool bSkipSame = CVarSkipSameShapes.GetValueOnGameThread() != 0;
	const bool bFaceShape = !bSkipSame || !FaceBefore.Equals(Shown.FaceState);
	const bool bBodyShape = !bSkipSame || !BodyBefore.Equals(Shown.BodyState);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HISTORY_JUMP %s steps=%d whole=%d face=%d body=%d undo=%d redo=%d"), bUndo ? TEXT("back") : TEXT("forward"), Steps,
		bWholeCharacter ? 1 : 0, bGeometry && bFaceShape ? 1 : 0, bGeometry && bBodyShape ? 1 : 0, UndoStack.Num(), RedoStack.Num()));
	ShowToast(FString::Printf(TEXT("%s: %d steps"), bUndo ? TEXT("Undo") : TEXT("Redo"), Steps), 1.5);
	if (bWholeCharacter)
	{
		LetGoHeldFetches();
		HoldAndRestore(MakeShared<const FHistoryEntry>(MoveTemp(Shown)), bFaceShape, bBodyShape);
		return;
	}
	RestoreHistory(Shown, bFaceShape, bBodyShape);
}

TArray<FString> AMwhSculptPlayerController::GetHistoryLabels() const
{
	TArray<FString> Labels;
	Labels.Reserve(UndoStack.Num() + RedoStack.Num());
	for (const FHistoryEntry& Entry : UndoStack)
	{
		Labels.Add(Entry.Label);
	}
	for (int32 Index = RedoStack.Num() - 1; Index >= 0; --Index)
	{
		Labels.Add(RedoStack[Index].Label);
	}
	return Labels;
}

uint32 AMwhSculptPlayerController::GetHistoryStamp() const
{
	// (an entry's number is its own, and an entry that changes its stack gets a new one)
	uint32 Stamp = HashCombineFast(GetTypeHash(UndoStack.Num()), GetTypeHash(RedoStack.Num()));
	for (const TArray<FHistoryEntry>* Stack : { &UndoStack, &RedoStack })
	{
		for (const FHistoryEntry& Entry : *Stack)
		{
			Stamp = HashCombineFast(Stamp, GetTypeHash(Entry.Id));
		}
	}
	return Stamp;
}

void AMwhSculptPlayerController::GoToHistory(int32 NumDone)
{
	if (NumDone != UndoStack.Num() || IsHistoryQueued())
	{
		DropWaitingPick();
		// (a place says where to end, whatever was pressed before it and still waits; taken in TickHistory, as Undo and Redo are)
		QueuedHistorySteps.Reset();
		QueuedHistoryPlace = FMath::Max(0, NumDone);
		QueuedHistorySince = QueuedHistorySince < 0.0 ? FPlatformTime::Seconds() : QueuedHistorySince;
		TickHistory();
	}
}

void AMwhSculptPlayerController::Undo()
{
	if (UndoStack.Num() > 0)
	{
		DropWaitingPick();
		// (taken in TickHistory: at once when nothing is on its way, else once the last edit has reached the committed states)
		QueuedHistorySteps.Add(true);
		QueuedHistorySince = QueuedHistorySince < 0.0 ? FPlatformTime::Seconds() : QueuedHistorySince;
		TickHistory();
	}
}

void AMwhSculptPlayerController::Redo()
{
	if (RedoStack.Num() > 0)
	{
		DropWaitingPick();
		QueuedHistorySteps.Add(false);
		QueuedHistorySince = QueuedHistorySince < 0.0 ? FPlatformTime::Seconds() : QueuedHistorySince;
		TickHistory();
	}
}

void AMwhSculptPlayerController::OnUndoKey()
{
	if (!IsScriptRunning() && Mode == EMode::None)
	{
		Undo();
	}
}

void AMwhSculptPlayerController::OnRedoKey()
{
	if (!IsScriptRunning() && Mode == EMode::None)
	{
		Redo();
	}
}

void AMwhSculptPlayerController::CaptureKindState(FHistoryEntry& Entry) const
{
	// what an entry of its kind holds, as it is now: the wardrobe, the lighting or the camera
	if (Entry.bWardrobe)
	{
		if (const AMwhLiveFace* Face = GetFace())
		{
			Entry.Wardrobe = Face->GetWardrobe();
		}
	}
	if (Entry.bEnvironment)
	{
		Entry.Environment = GetEnvironment();
		Entry.LightRotation = GetLightRotation();
		Entry.Background = GetBackgroundColor();
	}
	if (Entry.bCamera)
	{
		Entry.CameraTarget = Target;
		Entry.CameraYaw = Yaw;
		Entry.CameraPitch = Pitch;
		Entry.CameraDistance = Distance;
		Entry.CameraLensFov = GetLensFov();
		Entry.CameraFraming = Framing;
		Entry.CameraPoint = SelectedPoint;
		Entry.bCameraPointToFrame = bPointToFrame;
		Entry.CameraEyes = EyesOnActor();
	}
}

void AMwhSculptPlayerController::PushKindEntry(const FString& Label, int32 Kind)
{
	const AMwhLiveFace* Face = GetFace();
	// (the camera is free under a hold, but no step: the character it frames is not the one on screen)
	// (and while an Undo or a Redo waits for its turn, a look from closer by or in another light is no step: it would be the newest one, and that Undo's)
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || (Kind == 2 ? IsHolding() : IsHoldClosed()) || bRestoringHistory
		|| ((Kind == 1 || Kind == 2) && IsHistoryQueued()))
	{
		return;
	}
	if (IsHolding() && !bHoldQuiet)
	{
		// (beside a piece that failed, as BeginEdit. A pick of something to wear may be the way out of the failure: TickHold ends the hold if it is not)
		if (Kind == 0)
		{
			bHoldEdited = true;
		}
		else
		{
			EndHold(TEXT("edited beside a failure"), /*bWhole*/ false);
		}
	}
	if (Kind == 2 && CVarCameraSteps.GetValueOnGameThread() == 0)
	{
		return;
	}
	// (what is worn and the light's rotation are in a character link; the camera is not)
	const int32 StateBefore = CharacterState;
	const int32 SideBefore = CompareSide;
	CharacterEdits += Kind == 2 ? 0 : 1;
	if (Kind == 0 || Kind == 3)
	{
		// (other lighting is saved with the character, but is no edit of it: the Creator's environment menu does not mark its asset either)
		CharacterState = CharacterEdits;
		CompareSide = CompareB.IsValid() ? CompareSide : 0;   // (as BeginEdit)
	}
	// (a look from closer by or in another light, between an Undo and its Redo: the character is as it was, so what was undone can still come back)
	const bool bKeepRedo = Kind == 1 || Kind == 2;
	const double Now = FPlatformTime::Seconds();
	if (UndoStack.Num() > 0 && (bKeepRedo || RedoStack.IsEmpty()))
	{
		// the steps of one burst on one control (a colour dragged, a size clicked through) are one entry
		FHistoryEntry& Last = UndoStack.Last();
		const bool bSameKind = (Kind == 0 && Last.bWardrobe) || (Kind == 1 && Last.bEnvironment) || (Kind == 2 && Last.bCamera);
		if (bSameKind && JoinsLastEntry(Last, Label, Now, 1.2))
		{
			Last.At = Now;
			return;
		}
	}
	FHistoryEntry Entry = CaptureHistory(Label, /*bGeometry*/ false, /*bWholeCharacter*/ false);
	Entry.At = Now;
	Entry.State = StateBefore;
	Entry.CompareSide = SideBefore;
	Entry.bWardrobe = Kind == 0;
	Entry.bEnvironment = Kind == 1;
	Entry.bCamera = Kind == 2;
	Entry.bName = Kind == 3;
	CaptureKindState(Entry);
	PushHistory(MoveTemp(Entry), bKeepRedo);
}

void AMwhSculptPlayerController::BeginCameraEdit(const FString& Label)
{
	PushKindEntry(Label, 2);
}

void AMwhSculptPlayerController::BeginEnvironmentEdit(const FString& Label)
{
	PushKindEntry(Label, 1);
}

void AMwhSculptPlayerController::BeginWardrobeEdit(const FString& Label)
{
	PushKindEntry(Label, 0);
}

void AMwhSculptPlayerController::Compare()
{
	if (!IsViewReady() || IsHistoryBusy() || IsImporting() || IsExporting() || IsPointerDown())
	{
		ShowToast(TEXT("The character is still busy. Try again in a moment."), 3.0);
		return;
	}
	// (with no B yet, a changed A is B; with both there, a change made on A is A's)
	const bool bShowsA = CompareA.IsValid() && (CharacterState == CompareA->State || (CompareB.IsValid() && CompareSide == CompareSerial));
	if (bShowsA && !CompareB.IsValid())
	{
		ShowToast(TEXT("This is the character kept to compare with. Change it or open another one, then press Compare."), 5.0);
		return;
	}
	// (nothing is on its way to the models (IsHistoryBusy), so the shapes are read here and now)
	FHistoryEntry Now = CaptureHistory(CharacterName, /*bGeometry*/ true, /*bWholeCharacter*/ true);
	Now.bEnvironment = false;   // (both are shown in the light that is on, and in the preview material)
	Now.Material.Reset();
	if (!CompareA.IsValid())
	{
		CompareSide = ++CompareSerial;
		CompareStep = 0;
		Now.CompareSide = CompareSide;
		CompareA = MakeShared<const FHistoryEntry>(MoveTemp(Now));
		ShowToast(FString::Printf(TEXT("%s is kept as A. Change it or open another character, then press Compare to switch between the two."), *CharacterName), 5.0);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_COMPARE kept state=%d"), CharacterState));
		return;
	}
	const TSharedRef<const FHistoryEntry> Other = (bShowsA ? CompareB : CompareA).ToSharedRef();
	const bool bSkipSame = CVarSkipSameShapes.GetValueOnGameThread() != 0;
	const bool bFaceShape = !bSkipSame || !Now.FaceState.Equals(Other->FaceState);
	const bool bBodyShape = !bSkipSame || !Now.BodyState.Equals(Other->BodyState);
	// (the one on screen is kept with its edits: A's own, or what stands against A, which is what was on screen last)
	CompareSide = bShowsA ? CompareSerial : 0;
	Now.CompareSide = CompareSide;
	(bShowsA ? CompareA : CompareB) = MakeShared<const FHistoryEntry>(MoveTemp(Now));
	LeftUnsaved = IsUnsaved() ? CharacterState : LeftUnsaved;   // (leaving asks for the one that is put away, too)
	if (!UndoStack.IsEmpty() && UndoStack.Last().Id == CompareStep && UndoStack.Last().State == Other->State)
	{
		// (nothing was done since the switch that put this one on: back again is that switch undone, so looking to and fro fills no history, and the Redo
		// steps come back with the character they are of)
		TakeBackLastStep();
		CompareStep = 0;
	}
	else
	{
		const int32 TopBefore = UndoStack.IsEmpty() ? 0 : UndoStack.Last().Id;
		BeginEdit(TEXT("Compare"), /*bGeometry*/ true, /*bWholeCharacter*/ true);
		CompareStep = !UndoStack.IsEmpty() && UndoStack.Last().Id != TopBefore ? UndoStack.Last().Id : 0;
	}
	HoldAndRestore(Other, bFaceShape, bBodyShape);
	ShowToast(FString::Printf(TEXT("%s: %s"), bShowsA ? TEXT("B") : TEXT("A"), *Other->Name), 3.0);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_COMPARE to=%s state=%d face=%d body=%d"), bShowsA ? TEXT("B") : TEXT("A"), Other->State, bFaceShape ? 1 : 0, bBodyShape ? 1 : 0));
}

void AMwhSculptPlayerController::StopComparing()
{
	CompareA.Reset();
	CompareB.Reset();
	MwhPage::Line(TEXT("UE_RUN MWH_COMPARE stopped"));
}
