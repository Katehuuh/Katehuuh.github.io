// The history of edits: every edit the panel and the handles make is an entry that Undo and Redo (the arrows, Ctrl+Z and Ctrl+Y) step
// through; an entry holds the look, the shapes, what is worn, the lighting or the camera as they were. The rest of the controller is
// MwhSculptPlayerController.cpp.
#include "MwhSculptPlayerController.h"

#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformTime.h"
#include "MwhBodyModel.h"
#include "MwhFaceModel.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"

AMwhSculptPlayerController::FHistoryEntry AMwhSculptPlayerController::CaptureHistory(const FString& Label, bool bGeometry, bool bWholeCharacter) const
{
	FHistoryEntry Entry;
	Entry.Label = Label;
	Entry.bGeometry = bGeometry;
	Entry.bWholeCharacter = bWholeCharacter;
	Entry.At = FPlatformTime::Seconds();
	Entry.Preset = AppliedPreset;
	// a preset and an import bring their own light rotation: their entries keep the lighting as it was, as an environment step does
	Entry.bEnvironment = bWholeCharacter;
	if (const AMwhLiveFace* Face = GetFace())
	{
		Entry.Look = Face->GetLook();
		if (bWholeCharacter)
		{
			Entry.Wardrobe = Face->GetWardrobe();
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
				Entry.FaceState = Face->SerializeFace();
				if (Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Ready)
				{
					Entry.BodyState = Face->SerializeBody();
				}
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
						Held.FaceState = MoveTemp(States->Face);
						Held.BodyState = MoveTemp(States->Body);
						Held.bStatesPending = false;
						return;
					}
				}
			}
		});
}

void AMwhSculptPlayerController::PushHistory(FHistoryEntry&& Entry)
{
	Entry.Id = NextHistoryId++;
	UndoStack.Add(MoveTemp(Entry));
	RequestHistoryStates(UndoStack.Last());
	RedoStack.Reset();
	constexpr int32 MaxEntries = 64;
	if (UndoStack.Num() > MaxEntries)
	{
		UndoStack.RemoveAt(0, UndoStack.Num() - MaxEntries);
	}
}

void AMwhSculptPlayerController::RestoreHistory(const FHistoryEntry& Entry)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face)
	{
		return;
	}
	// (putting a step back changes the lighting and the camera through the same calls a visitor's choices use: none of it is a new step)
	TGuardValue<bool> Restoring(bRestoringHistory, true);
	++CharacterEdits;
	if (Entry.bGeometry)
	{
		if (Entry.FaceState.Num() > 0)
		{
			FMwhFaceEdit Edit;
			Edit.State = MakeShared<const TArray<uint8>>(Entry.FaceState);
			Face->ApplyFaceEdit(Edit);
		}
		if (Entry.BodyState.Num() > 0)
		{
			Face->LoadBodyState(Entry.BodyState);
		}
		// (the Presets panel highlights the preset the character is again, or none)
		AppliedPreset = Entry.Preset;
	}
	// the show-teeth expression follows the panel that is open (the Teeth tool's), not the history: an entry made in the Teeth tool would
	// otherwise bring the open mouth back on another panel (as a preset keeps it, ApplyCharacter)
	FMwhFaceLook Look = Entry.Look;
	Look.HeadModelSettings.Teeth.EnableShowTeethExpression = Face->GetLook().HeadModelSettings.Teeth.EnableShowTeethExpression;
	Face->SetLook(Look);
	if (Entry.bWholeCharacter || Entry.bWardrobe)
	{
		// (what it wore: its grooms and outfit, fetched again if they were taken off)
		Face->SetWardrobe(Entry.Wardrobe);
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
		bFocusBody = Entry.bCameraBody;
		PanOffset = FVector::ZeroVector;
		bCameraFramed = false;
		bAbsoluteCamera = false;
		SmoothCamera();
	}
}

void AMwhSculptPlayerController::BeginEdit(const FString& Label, bool bGeometry, bool bWholeCharacter)
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || IsHolding() || bRestoringHistory)
	{
		return;
	}
	// (a link made before this edit is of another character now)
	++CharacterEdits;
	const double Now = FPlatformTime::Seconds();
	if (!bGeometry && UndoStack.Num() > 0)
	{
		// the steps of one drag (or one burst of clicks on one control) are one entry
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
	// (a cancelled group has put everything back itself: its entries would undo nothing)
	while (bDiscard && UndoStack.Num() > 0 && UndoStack.Last().Id >= HistoryGroupFrom)
	{
		UndoStack.Pop();
		++Dropped;
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HISTORY_GROUP end discard=%d dropped=%d undo=%d top=%s"), bDiscard ? 1 : 0, Dropped, UndoStack.Num(),
		UndoStack.Num() > 0 ? *UndoStack.Last().Label : TEXT("-")));
}

bool AMwhSculptPlayerController::IsHistoryBusy() const
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || IsHolding())
	{
		return true;
	}
	// (an edit queued, on the models' task or being uploaded; a drag or a blend still held; the body arriving; an entry's shapes still being read)
	return Face->HasWorkInFlight() || Face->IsDragging() || Face->IsBlending() || Face->IsBodyEditing()
		|| Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Loading || Face->IsBodyArrivalWaiting();
}

void AMwhSculptPlayerController::TickHistory()
{
	// (a group's popup went without closing, with its panel rebuilt under it: the group ends as a click outside would end it)
	if (bHistoryGroup && FSlateApplication::IsInitialized() && !FSlateApplication::Get().AnyMenusVisible())
	{
		EndHistoryGroup(/*bDiscard*/ false);
	}
	if (QueuedHistorySteps.IsEmpty())
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	const TArray<FHistoryEntry>& Next = QueuedHistorySteps[0] ? UndoStack : RedoStack;
	if (IsHistoryBusy() || (!Next.IsEmpty() && Next.Last().bStatesPending))
	{
		// (a character that stays busy, a download that stalls: the presses are dropped and the visitor told, rather than taken much later)
		if (Now - QueuedHistorySince > 30.0)
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HISTORY_DROPPED steps=%d"), QueuedHistorySteps.Num()));
			QueuedHistorySteps.Reset();
			QueuedHistorySince = -1.0;
			ShowToast(TEXT("Undo and Redo wait for the character: it is still busy. Try again in a moment."), 3.0);
		}
		return;
	}
	// one step a frame: each step queues its own edit, which the next one waits for
	const bool bUndo = QueuedHistorySteps[0];
	QueuedHistorySteps.RemoveAt(0);
	QueuedHistorySince = QueuedHistorySteps.IsEmpty() ? -1.0 : Now;
	TArray<FHistoryEntry>& From = bUndo ? UndoStack : RedoStack;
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
	if (From.IsEmpty() || IsHistoryBusy() || From.Last().bStatesPending)
	{
		return false;
	}
	FHistoryEntry Entry = From.Pop();
	// (what the character is now goes onto the other stack, of the same kind, so stepping back again returns to it; nothing is on its way to
	// the models now (IsHistoryBusy), so their committed states are the character on screen)
	FHistoryEntry Now = CaptureHistory(Entry.Label, Entry.bGeometry, Entry.bWholeCharacter);
	Now.Id = NextHistoryId++;
	Now.bWardrobe = Entry.bWardrobe;
	Now.bEnvironment = Entry.bEnvironment;
	Now.bCamera = Entry.bCamera;
	CaptureKindState(Now);
	To.Add(MoveTemp(Now));
	if (Entry.bWholeCharacter)
	{
		// a preset or an import (and their redo) replaces the whole character, clothes and framing too: put together under a hold, so the
		// frame stays until it is complete and the camera follows its head back (the grooms and outfit are fetched again if need be)
		TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
		BeginHold(Entry.Label, [Weak, Entry]()
			{
				if (AMwhSculptPlayerController* Self = Weak.Get())
				{
					Self->RestoreHistory(Entry);
				}
			});
		return true;
	}
	RestoreHistory(Entry);
	return true;
}

void AMwhSculptPlayerController::Undo()
{
	if (UndoStack.Num() > 0)
	{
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
		Entry.bCameraBody = bFocusBody;
	}
}

void AMwhSculptPlayerController::PushKindEntry(const FString& Label, int32 Kind)
{
	const AMwhLiveFace* Face = GetFace();
	if (!Face || Face->GetStatus() != AMwhLiveFace::EStatus::Ready || IsHolding() || bRestoringHistory)
	{
		return;
	}
	// (what is worn and the light's rotation are in a character link; the camera is not)
	CharacterEdits += Kind == 2 ? 0 : 1;
	const double Now = FPlatformTime::Seconds();
	if (UndoStack.Num() > 0)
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
	Entry.bWardrobe = Kind == 0;
	Entry.bEnvironment = Kind == 1;
	Entry.bCamera = Kind == 2;
	CaptureKindState(Entry);
	PushHistory(MoveTemp(Entry));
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
