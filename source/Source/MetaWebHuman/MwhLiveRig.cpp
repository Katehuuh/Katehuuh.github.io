// The face rig and the animation preview of the live MetaHuman (AMwhLiveFace): the rig is made on the models' task
// (FMwhFaceRig: the predicted joint behaviour in the face state's DNA, aligned with the body), shown on the game thread
// (reference pose, skin weights, the DNAs RigLogic reads), and the Creator's template animations play on face and body.

#include "Animation/AnimSequence.h"
#include "Components/SkeletalMeshComponent.h"
#include "DNA.h"
#include "DNAAssetUserData.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StreamableManager.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhAnimInstance.h"
#include "MwhAnimTypes.h"
#include "MwhBodyTypes.h"
#include "DNAReader.h"
#include "DNAUtils.h"
#include "MwhDnaIO.h"
#include "MwhFaceAppearance.h"
#include "MwhFaceMorph.h"
#include "MwhFaceRig.h"
#include "MwhFaceVertexMap.h"
#include "MwhLiveFace.h"
#include "MwhLiveFaceMailbox.h"
#include "MwhPage.h"
#include "MwhPerf.h"
#include "MwhUtil.h"
#include "MwhWebcam.h"
#include "Rendering/ColorVertexBuffer.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Rendering/SkinWeightVertexBuffer.h"
#include "Rendering/StaticMeshVertexBuffer.h"
#include "RigLogic.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhLiveRig, Log, All);

using MwhLive::MaxOf;
using MwhLive::Median;
using MwhLive::MemoryLine;
using MwhLive::Percentile;

namespace
{
	TAutoConsoleVariable<bool> CVarBakedRigs(TEXT("mwh.Rig.Baked"), true,
		TEXT("An unedited preset is rigged with its baked rig (the Creator's cloud rig or the Bridge download's DNA, with its blend shapes as GPU morph "
			"targets) when there is one; 0: always the predicted joints-only rig"));

	TAutoConsoleVariable<bool> CVarImportedRigs(TEXT("mwh.Rig.Imported"), true,
		TEXT("A head or a body brought in with Import Whole Rig is driven by its own DNA (joints, skin weights, blend shapes) until its shape is edited; 0: by the rig made here "
			"(mwh.rig makes it again)"));

	TAutoConsoleVariable<bool> CVarMorphKeepCpu(TEXT("mwh.Morph.KeepCpu"), false,
		TEXT("Keeps the face's morph deltas on the CPU after the GPU buffers are made, so that mwh.facedump can add them (checks of the rig only)"));

	TAutoConsoleVariable<bool> CVarCorrectives(TEXT("mwh.Body.Correctives"), true,
		TEXT("Body correctives: RigLogic on the body's DNA drives the helper joints (the Creator's body post-process); 0: off, for comparisons"));

	TAutoConsoleVariable<bool> CVarTurntableWaits(TEXT("mwh.Turntable.WaitInTools"), true,
		TEXT("The turntable waits, the character facing front, while a tool with handles is open (Blend, Head Transform, Head Sculpt); 0: it turns on under the "
			"pointer (before)"));

	TAutoConsoleVariable<float> CVarRigAfterEdit(TEXT("mwh.Rig.AfterEdit"), 1.f,
		TEXT("A committed edit of the face or the body while a clip plays: the clip goes on (the body's motion and its soft tissue), its expressions and "
			"correctives wait, and the rig is made again once no edit has been in flight for this many seconds; < 0: the edit stops the clip (before)"));

	TAutoConsoleVariable<bool> CVarRigCancel(TEXT("mwh.Rig.Cancel"), true,
		TEXT("An edit of the face or the body stops a rig that is being made: the rig would not fit any more, and the edit would wait behind it for seconds; the rig is made "
			"again once the edits are quiet (mwh.Rig.AfterEdit). 0: the edit waits (before)"));

	TAutoConsoleVariable<bool> CVarRigKeepFace(TEXT("mwh.Rig.KeepFace"), true,
		TEXT("A face that is again what it was keeps its rig: the Teeth tool's shown expression does not count as another face once it is hidden (nothing is rigged while it "
			"shows), and an unedited preset's face, reached again by Undo, has its baked rig again. 0: every edit makes another face (before)"));

	TAutoConsoleVariable<float> CVarTurntableBack(TEXT("mwh.Turntable.Back"), 0.9f,
		TEXT("Turntable off: the character turns back to the front the shorter way round, in this many seconds from half a turn away and in less from nearer; 0: at once"));

	TAutoConsoleVariable<float> CVarWebcamFaceBlend(TEXT("mwh.Webcam.FaceBlend"), 0.3f,
		TEXT("The webcam's face comes in over the clip's and goes back to it over this many seconds; 0: from one frame to the next (before)"));

	TAutoConsoleVariable<bool> CVarPoseIdle(TEXT("mwh.Preview.PoseIdle"), true,
		TEXT("A pose row (a face clip with no body clip of its own) plays the Idle row's body under its face: the body breathes and sways, and its soft tissue and "
			"hair move with it; 0: the body stands still in the A pose, as in the Creator"));

	FStreamableManager& AnimStreamable()
	{
		static FStreamableManager Manager;
		return Manager;
	}

	/** The DNA RigLogic reads on a mesh (none: the mesh has no DNA) */
	void SetDnaOnMesh(USkeletalMesh* Mesh, UDNA* Dna)
	{
		Mesh->RemoveUserDataOfClass(UDNAAssetUserData::StaticClass());
		if (Dna)
		{
			UDNAAssetUserData* Data = NewObject<UDNAAssetUserData>(Mesh);
			Data->DNAAsset = Dna;
			Mesh->AddAssetUserData(Data);
		}
	}

	/** The face mesh's rig layout, read the first time it is needed */
	bool ReadRigLayoutOnce(TSharedPtr<FMwhFaceRigLayout>& Layout, USkeletalMesh* Mesh, const UMwhFaceVertexMap& Map, FString& OutError)
	{
		if (!Layout)
		{
			Layout = MakeShared<FMwhFaceRigLayout>();
			if (!FMwhFaceRigLayout::Read(Mesh, Map, *Layout, OutError))
			{
				Layout.Reset();
				return false;
			}
		}
		return true;
	}
}

bool AMwhLiveFace::AreCorrectivesOn()
{
	return CVarCorrectives.GetValueOnGameThread();
}

bool AMwhLiveFace::IsRigStale() const
{
	return RigStatus == ERigStatus::Ready && (RiggedFaceRevision != FaceRevision || RiggedBodyRevision != BodyRevision);
}

double AMwhLiveFace::GetRigSeconds() const
{
	return RigStatus == ERigStatus::Rigging ? FPlatformTime::Seconds() - RigStart : 0.0;
}

UMwhAnimInstance* AMwhLiveFace::FaceAnim() const
{
	return FaceComponent ? Cast<UMwhAnimInstance>(FaceComponent->GetAnimInstance()) : nullptr;
}

UMwhAnimInstance* AMwhLiveFace::BodyAnim() const
{
	return BodyComponent ? Cast<UMwhAnimInstance>(BodyComponent->GetAnimInstance()) : nullptr;
}

void AMwhLiveFace::OnModelCommitted(bool bBody, bool bExpressionOnly)
{
	if (bBody)
	{
		++BodyRevision;
	}
	else
	{
		// (with the Teeth tool's expression on it, the face is another one until the expression goes: OwnFaceRevision is the face without it)
		const bool bKeep = CVarRigKeepFace.GetValueOnGameThread();
		if (!bExpressionOnly || !bKeep)
		{
			OwnFaceRevision = ++LastFaceRevision;
		}
		FaceRevision = bKeep && Look.HeadModelSettings.Teeth.EnableShowTeethExpression ? ++LastFaceRevision : OwnFaceRevision;
	}
	// a rig made before no longer fits: its expressions and correctives stop until the preview rigs again (IsRigStale). The clip itself goes on
	// and the rig is made again once the edits are quiet (TickAnimation); with mwh.Rig.AfterEdit < 0 the edit stops the clip, as before
	RigQuietSince = FPlatformTime::Seconds();
	if (PreviewClip != INDEX_NONE && RigStatus == ERigStatus::Ready && CVarRigAfterEdit.GetValueOnGameThread() < 0.f)
	{
		PlayPreviewClip(INDEX_NONE);
	}
}

void AMwhLiveFace::NoteFaceCommitted()
{
	// (the vertices are the last commit's only when no other edit is on its way)
	if (!CVarRigKeepFace.GetValueOnGameThread() || PresetKey.IsEmpty() || FaceLods.IsEmpty() || FaceLods[0].IsEmpty()
		|| Pending.ContainsByPredicate([](const FMwhLiveRequest& R) { return !R.Rig && !R.Job; }))
	{
		return;
	}
	const TArray<FVector3f>& Now = FaceLods[0];
	auto IsNow = [&Now](const TArray<FVector3f>& Then)
	{
		if (Then.Num() != Now.Num())
		{
			return false;
		}
		for (int32 Vertex = 0; Vertex < Now.Num(); ++Vertex)
		{
			if (!Now[Vertex].Equals(Then[Vertex], 0.001f))
			{
				return false;
			}
		}
		return true;
	};
	if (FaceRevision == PresetFaceRevision)
	{
		if (RigStatus == ERigStatus::Ready && RiggedFaceRevision != FaceRevision && RiggedPresetKey == PresetKey && IsNow(RiggedPresetVertices))
		{
			// (an Undo said ahead of this commit that the face is the preset's again, under a new number: it is the one the rig was made for)
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_RIG_FACE_AGAIN preset=%s revision=%d was=%d rigged=%d"), *PresetKey, RiggedFaceRevision, FaceRevision, RiggedFaceRevision));
			FaceRevision = RiggedFaceRevision;
			OwnFaceRevision = RiggedFaceRevision;
			PresetFaceRevision = RiggedFaceRevision;
		}
		PresetFaceVertices = Now;
		return;
	}
	if (FaceRevision != OwnFaceRevision || !IsNow(PresetFaceVertices))
	{
		return;
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_RIG_FACE_AGAIN preset=%s revision=%d was=%d rigged=%d"), *PresetKey, PresetFaceRevision, FaceRevision, RiggedFaceRevision));
	FaceRevision = PresetFaceRevision;
	OwnFaceRevision = PresetFaceRevision;
}

void AMwhLiveFace::CancelRig()
{
	// (without the rig made again after an edit there is nothing that would ask for it once more)
	if (RigCancel && CVarRigCancel.GetValueOnGameThread() && CVarRigAfterEdit.GetValueOnGameThread() >= 0.f)
	{
		if (!RigCancel->exchange(true, std::memory_order_relaxed))
		{
			RigCancelTime = FPlatformTime::Seconds();
		}
	}
}

void AMwhLiveFace::Rig(const FString& DumpTag, const FString& ReferenceDna, bool bMorph)
{
	if (Status != EStatus::Ready)
	{
		return;
	}
	if (!DumpTag.IsEmpty())
	{
		RigDumpTag = DumpTag;
	}
	RigReferenceDna = ReferenceDna;
	bRigMorph = bMorph;
	// an unedited preset with a baked rig (its cloud rig or Bridge DNA, blend shapes included) is rigged with that
	if (RigReferenceDna.IsEmpty() && CVarBakedRigs.GetValueOnGameThread() && !PresetKey.IsEmpty() && FaceRevision == PresetFaceRevision)
	{
		const FString Pack = GetRigPackPath(PresetKey);
		if (!Pack.IsEmpty())
		{
			RigReferenceDna = TEXT("pack:") + Pack;
			bRigMorph = true;
		}
	}
	if (RigStatus == ERigStatus::Rigging || LeaveRigForLater())
	{
		return;
	}
	RigStatus = ERigStatus::Rigging;
	RigStatusText = TEXT("Rigging the face");
	bRigAgain = false;
	RigStart = FPlatformTime::Seconds();
	UE_LOGF(LogMwhLiveRig, Display, "UE_RUN MWH_RIG_START body=%d %ls", int32(BodyStatus), *MemoryLine());
	// the rig is aligned with the body (its joints, the neck's skin weights) and drives the body's correctives
	if (BodyStatus != EBodyStatus::Ready)
	{
		bRigWanted = true;
		LoadBody();
		return;
	}
	StartRigRequest();
}

bool AMwhLiveFace::LeaveRigForLater()
{
	// (a check's rig, with a dump or a reference of its own, starts at once; without the rig made again after an edit nothing would ask for it once more)
	if (!bCharacterHeld || CVarRigAfterEdit.GetValueOnGameThread() < 0.f || !RigDumpTag.IsEmpty() || (!RigReferenceDna.IsEmpty() && !RigReferenceDna.StartsWith(TEXT("pack:"))))
	{
		return false;
	}
	bRigWanted = false;
	RigStatus = FaceDna ? ERigStatus::Ready : ERigStatus::None;
	RigStatusText.Reset();
	bRigAgain = true;
	MwhPage::Line(TEXT("UE_RUN MWH_RIG_LATER the character is being put together"));
	return true;
}

void AMwhLiveFace::StartRigRequest()
{
	bRigWanted = false;
	FString Error;
	if (!ReadRigLayoutOnce(FaceRigLayout, FaceMesh, *VertexMap, Error))
	{
		RigStatus = ERigStatus::Failed;
		RigStatusText = Error;
		UE_LOGF(LogMwhLiveRig, Error, "UE_RUN MWH_RIG_FAILED %ls", *Error);
		return;
	}
	if (!FaceRig)
	{
		FaceRig = MakeShared<FMwhFaceRig>();
	}
	PendingFaceDna = NewObject<UDNA>(this);
	PendingBodyDna = NewObject<UDNA>(this);
	TSharedPtr<FMwhRigRequest> Request = MakeShared<FMwhRigRequest>();
	Request->bPredict = !RigDumpTag.IsEmpty();
	// (a check's rig, with a dump or a reference of its own, runs to its end)
	const bool bCheck = !RigDumpTag.IsEmpty() || (!RigReferenceDna.IsEmpty() && !RigReferenceDna.StartsWith(TEXT("pack:")));
	RigCancel.Reset();
	if (!bCheck)
	{
		RigCancel = MakeShared<std::atomic<bool>>(false);
	}
	Request->Cancelled = RigCancel;
	Request->FaceRefPose = FaceComponent->GetRefPoseOverride() ? FaceComponent->GetRefPoseOverride()->RefBonePoses : FaceMesh->GetRefSkeleton().GetRawRefBonePose();
	Request->FaceDna = PendingFaceDna;
	Request->BodyDna = PendingBodyDna;
	const FString Content = FPaths::ProjectContentDir();
	Request->ModelDir = FPaths::ConvertRelativePathToFull(Content / RigModelDir);
	Request->BodyArchetypeDna = FPaths::ConvertRelativePathToFull(Content / BodyArchetypeDnaFile);
	Request->DumpTag = RigDumpTag;
	Request->ReferenceDna = RigReferenceDna;
	Request->bMorph = bRigMorph && !RigReferenceDna.IsEmpty();
	if (CVarImportedRigs.GetValueOnGameThread())
	{
		// (the face as it is now: under the Teeth tool's expression it is another one, as for a preset's rig)
		Request->HeadRigDna = RigReferenceDna.IsEmpty() && FaceRevision == OwnFaceRevision ? GetImportedHeadRig() : nullptr;
		Request->BodyRigDna = GetImportedBodyRig();
	}
	RigDumpTag.Reset();
	RigReferenceDna.Reset();
	bRigMorph = false;
	// the rig sees every request queued before it: it fits the face and body as they are once those are done
	RiggedFaceRevisionPending = FaceRevision;
	RiggedBodyRevisionPending = BodyRevision;
	FMwhLiveRequest Live;
	Live.Rig = Request;
	Enqueue(MoveTemp(Live));
}

void AMwhLiveFace::LaunchRig(const TSharedPtr<FMwhRigRequest>& Request)
{
	RunningTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Model = Model, BodyModel = BodyModel, Rig = FaceRig, Layout = FaceRigLayout, Mailbox = Mailbox, Request]()
		{
			FMwhLiveFaceMailbox::FResult Result;
			Result.Rig = MakeShared<FMwhRigResult>(Rig->Run(*Request, *Model, BodyModel.Get(), *Layout));
			Mailbox->Push(MoveTemp(Result));
		});
}

void AMwhLiveFace::UpdateFaceRefPose()
{
	if (!FaceMesh)
	{
		return;
	}
	const int32 NumBones = FaceMesh->GetRefSkeleton().GetRawBoneNum();
	TArray<FTransform> Pose = FaceRigPose.Num() == NumBones ? FaceRigPose : FaceMesh->GetRefSkeleton().GetRawRefBonePose();
	// the bones the face shares with the body: as the body has them now (its rebound skeleton)
	if (!BodyRefPose.IsEmpty())
	{
		for (int32 Bone = 0; Bone < NumBones && Bone < FaceToBodyBone.Num(); ++Bone)
		{
			if (BodyRefPose.IsValidIndex(FaceToBodyBone[Bone]))
			{
				Pose[Bone] = BodyRefPose[FaceToBodyBone[Bone]];
			}
		}
	}
	FaceComponent->SetRefPoseOverride(Pose);
	// the simulated grooms skin the face's tracked vertices with this pose, as the GPU does
	RefreshHairSims(/*bShape*/ false, /*bPose*/ true, /*bReset*/ false);
}

void AMwhLiveFace::OnRigDone(FMwhRigResult& Result)
{
	RigCancel.Reset();
	if (Result.bCancelled)
	{
		// stopped by an edit (CancelRig): the rig before it, if any, stays on the mesh and is stale; TickAnimation asks again once the edits are quiet
		PendingFaceDna = nullptr;
		PendingBodyDna = nullptr;
		RigStatus = FaceDna ? ERigStatus::Ready : ERigStatus::None;
		RigStatusText.Reset();
		bRigAgain = true;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_RIG_CANCELLED ran_ms=%.0f latency_ms=%.0f asked_ms=%.0f step=%s"), Result.TotalMs,
			(FPlatformTime::Seconds() - RigStart) * 1000.0, (FPlatformTime::Seconds() - RigCancelTime) * 1000.0, Result.Step));
		return;
	}
	RigMs.Add(Result.TotalMs);
	for (const FString& Line : Result.Report)
	{
		UE_LOGF(LogMwhLiveRig, Display, "MWH rig %ls", *Line);
	}
	if (!Result.bOk)
	{
		RigStatus = ERigStatus::Failed;
		RigStatusText = TEXT("The rig could not be made: ") + Result.Error;
		PendingFaceDna = nullptr;
		PendingBodyDna = nullptr;
		UE_LOGF(LogMwhLiveRig, Error, "UE_RUN MWH_RIG_FAILED %ls", *Result.Error);
		return;
	}
	const double ApplyStart = FPlatformTime::Seconds();
	// ApplyFaceDNA's JointsOnly update: the joints, the skin weights, the DNA (the face vertices are the model's already)
	FaceRigPose = MoveTemp(Result.FaceRefPose);
	UpdateFaceRefPose();
	int32 WeightLods = 0;
	for (int32 Lod = 0; Lod < Result.FaceSkinWeights.Num(); ++Lod)
	{
		if (!Result.FaceSkinWeights[Lod].IsEmpty())
		{
			FaceComponent->SetSkinWeightOverride(Lod, Result.FaceSkinWeights[Lod]);
			++WeightLods;
		}
	}
	// (the scalp hair meets the face's skin as these weights move it: its spheres are made again)
	if (!Result.FaceSkinWeights.IsEmpty() && !Result.FaceSkinWeights[0].IsEmpty())
	{
		FaceWeightsLod0 = Result.FaceSkinWeights[0];
		++FaceSkinSerial;
	}
	// a baked rig's blend shapes as the face's morph targets: before the DNA is on the mesh (RigLogic maps their names when it reads it)
	if (Result.Morph)
	{
		FString MorphError;
		const double MorphStart = FPlatformTime::Seconds();
		const FString MemoryBefore = MemoryLine();
		bMorphActive = MwhFaceMorph::Apply(FaceMesh, FaceComponent, *Result.Morph, MorphError);
		const FString ApplyLine = FString::Printf(TEXT("UE_RUN MWH_MORPH_APPLY ok=%d targets=%d deltas=%lld encoded_mb=%.1f apply_ms=%.0f build_ms=%.0f rig_ms=%.0f %s %s before: %s after: %s"), bMorphActive ? 1 : 0,
			Result.Morph->Targets.Num(), Result.Morph->NumDeltas, Result.Morph->Encoded.Num() / 1048576.0, (FPlatformTime::Seconds() - MorphStart) * 1000.0, Result.Morph->BuildMs,
			(FPlatformTime::Seconds() - RigStart) * 1000.0, *Result.Check, *MorphError, *MemoryBefore, *MemoryLine());
		UE_LOGF(LogMwhLiveRig, Display, "%ls", *ApplyLine);
		MwhPage::Line(ApplyLine); // (a Shipping build logs nothing else of the rig)
		MorphKept = CVarMorphKeepCpu.GetValueOnGameThread() ? Result.Morph : nullptr;
		Result.Morph.Reset();
	}
	else if (bMorphActive)
	{
		MwhFaceMorph::Clear(FaceMesh, FaceComponent);
		bMorphActive = false;
		MorphKept.Reset();
		const TCHAR* ClearLine = TEXT("UE_RUN MWH_MORPH_CLEAR the face's rig is predicted again");
		UE_LOGF(LogMwhLiveRig, Display, "%ls", ClearLine);
		MwhPage::Line(ClearLine);
	}
	if (FaceDna && Appearance)
	{
		// (the rig before this one, 12 to 45 MB on the page, is unreferenced now: collected with the replaced skins, two seconds later, instead of piling up until the
		// engine's timer. A rig that was cancelled or failed has filled no DNA)
		Appearance->CollectLater();
	}
	FaceDna = PendingFaceDna;
	SetDnaOnMesh(FaceMesh, FaceDna);
	if (Result.bBodyDna)
	{
		BodyDna = PendingBodyDna;
		if (BodyKit && BodyKit->Mesh)
		{
			SetDnaOnMesh(BodyKit->Mesh, BodyDna);
		}
	}
	PendingFaceDna = nullptr;
	PendingBodyDna = nullptr;
	if (Result.BodySkinWeights && RiggedBodyRevisionPending == BodyRevision && ImportedWeightsRevision != BodyRevision)
	{
		// (once for a body: its next edit brings the body model's weights back with it)
		ApplyBodySkinWeights(*Result.BodySkinWeights);
		ImportedWeightsRevision = BodyRevision;
	}
	// a reference rig's blend shapes show at held frames; the face goes back to its own vertices when it is replaced
	const bool bHadReference = ReferenceRig.IsValid() && ReferenceShownClip != INDEX_NONE;
	ReferenceRig = Result.Reference;
	ReferenceRigLogic = Result.ReferenceRigLogic;
	ReferenceShownClip = INDEX_NONE;
	ReferenceShownTime = -1.f;
	if (bHadReference)
	{
		FMwhFaceRequest Refresh;
		Refresh.Op = EMwhFaceOp::Reference;
		Enqueue(MoveTemp(Refresh));
	}
	FaceControlCurves = Result.ControlCurves;
	if (UMwhAnimInstance* Face = FaceAnim())
	{
		Face->SetControlCurves(FaceControlCurves);
		Face->RefreshRig();
	}
	if (UMwhAnimInstance* Body = BodyAnim())
	{
		Body->RefreshRig();
	}
	RiggedFaceRevision = RiggedFaceRevisionPending;
	RiggedPresetKey.Reset();
	RiggedPresetVertices.Empty();
	RiggedBodyRevision = RiggedBodyRevisionPending;
	RigStatus = ERigStatus::Ready;
	RigStatusText.Reset();
	const double ApplyMs = (FPlatformTime::Seconds() - ApplyStart) * 1000.0;
	const double LatencyMs = (FPlatformTime::Seconds() - RigStart) * 1000.0;
	const FString Line = FString::Printf(TEXT("predicted=%d total_ms=%.0f latency_ms=%.0f predict_ms=%.0f model_load_ms=%.0f read_ms=%.0f inflate_ms=%.0f multiply_ms=%.0f hf_ms=%.0f bytes_read=%lld state_to_dna_ms=%.0f behaviour_ms=%.0f body_dna_ms=%.0f joints_ms=%.0f neck_ms=%.0f build_ms=%.0f face_dna_init_ms=%.0f body_dna_init_ms=%.0f apply_ms=%.1f weight_lods=%d body_dna=%d resident_mb=%.1f coef_change=%.6f scale_change=%.6f"),
		Result.bPredicted ? 1 : 0, Result.TotalMs, LatencyMs, Result.Predict.TotalMs, Result.Predict.LoadMs, Result.Predict.ReadMs, Result.Predict.InflateMs,
		Result.Predict.MultiplyMs, Result.Predict.HighFrequencyMs, Result.Predict.BytesRead, Result.StateToDnaMs, Result.BehaviourMs, Result.BodyDnaMs,
		Result.JointsMs, Result.NeckMs, Result.BuildMs, Result.FaceDnaInitMs, Result.BodyDnaInitMs, ApplyMs, WeightLods, Result.bBodyDna ? 1 : 0,
		FaceRig ? double(FaceRig->ResidentBytes()) / (1024.0 * 1024.0) : 0.0, Result.CoefficientChange, Result.ScaleChange);
	UE_LOGF(LogMwhLiveRig, Display, "UE_RUN MWH_RIG %ls %ls", *Line, *MemoryLine());
	// the face's reference pose and skin weights are the rig's now: the grooms are bound to it again
	RebindGrooms();
	PlayWantedPreview();
}

void AMwhLiveFace::PlayWantedPreview()
{
	if (WantedPreviewClip != INDEX_NONE || WantedPreviewFaceClip != INDEX_NONE)
	{
		const int32 Clip = WantedPreviewClip;
		const int32 FaceClip = WantedPreviewFaceClip;
		WantedPreviewClip = INDEX_NONE;
		WantedPreviewFaceClip = INDEX_NONE;
		PlayPreviewClips(FaceClip, Clip);
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// The animation preview

void AMwhLiveFace::OpenPreview()
{
	if (Status != EStatus::Ready)
	{
		return;
	}
	if (BodyStatus == EBodyStatus::None)
	{
		LoadBody();
	}
	if (AnimLibrary || AnimLibraryLoad.IsValid())
	{
		bPreviewOpening = true;
		PlayDefaultPreview();
		return;
	}
	UE_LOGF(LogMwhLiveRig, Display, "UE_RUN MWH_PREVIEW_OPEN %ls", *MemoryLine());
	const double Start = FPlatformTime::Seconds();
	bPreviewOpening = true;
	TWeakObjectPtr<AMwhLiveFace> Weak(this);
	AnimLibraryLoad = AnimStreamable().RequestAsyncLoad(AnimLibraryPath, FStreamableDelegate::CreateLambda([Weak, Start]()
		{
			AMwhLiveFace* Self = Weak.Get();
			if (!Self)
			{
				return;
			}
			Self->AnimLibraryLoad.Reset();
			Self->AnimLibrary = Cast<UMwhAnimLibrary>(Self->AnimLibraryPath.ResolveObject());
			UE_LOGF(LogMwhLiveRig, Display, "UE_RUN MWH_PREVIEW_LIBRARY clips=%d ms=%.0f", Self->AnimLibrary ? Self->AnimLibrary->Clips.Num() : 0,
				(FPlatformTime::Seconds() - Start) * 1000.0);
			if (Self->bPreviewOpening)
			{
				Self->PlayDefaultPreview();
			}
		}), FStreamableManager::AsyncLoadHighPriority);
}

void AMwhLiveFace::PlayDefaultPreview()
{
	if (!AnimLibrary || PreviewClip != INDEX_NONE || WantedPreviewClip != INDEX_NONE || WantedPreviewFaceClip != INDEX_NONE || IsPreviewClipLoading())
	{
		return;
	}
	if (!bPreviewStopped)
	{
		PlayPreviewClip(AnimLibrary->DefaultClip);
	}
	else if (!IsRigReady())
	{
		// (the rig all the same, which the clip would have asked for: Show Hands and the next clip need it)
		Rig();
	}
}

void AMwhLiveFace::StopPreview()
{
	SetAnimationTime(-1.f);
	bPreviewStopped = true;
	PlayPreviewClip(INDEX_NONE);
}

bool AMwhLiveFace::IsPreviewLoading() const
{
	return AnimLibraryLoad.IsValid() || IsPreviewClipLoading() || RigStatus == ERigStatus::Rigging || BodyStatus == EBodyStatus::Loading;
}

bool AMwhLiveFace::IsPreviewClipLoading() const
{
	return PreviewClipLoad.IsValid();
}

int32 AMwhLiveFace::GetPickedFaceClip() const
{
	const bool bWaits = WantedPreviewClip != INDEX_NONE || WantedPreviewFaceClip != INDEX_NONE;
	return bWaits ? WantedPreviewFaceClip : IsPreviewClipLoading() ? LoadingPreviewFaceClip : GetPreviewFaceClip();
}

int32 AMwhLiveFace::GetPickedBodyClip() const
{
	const bool bWaits = WantedPreviewClip != INDEX_NONE || WantedPreviewFaceClip != INDEX_NONE;
	const int32 Clip = bWaits ? WantedPreviewClip : IsPreviewClipLoading() ? LoadingPreviewClip : GetPreviewBodyClip();
	return AnimLibrary && AnimLibrary->Clips.IsValidIndex(Clip) && AnimLibrary->Clips[Clip].Body.IsNull() ? AnimLibrary->Find(TEXT("Idle")) : Clip;
}

int32 AMwhLiveFace::GetPickedClip() const
{
	if (WantedPreviewClip != INDEX_NONE || WantedPreviewFaceClip != INDEX_NONE)
	{
		return WantedPreviewClip != INDEX_NONE ? WantedPreviewClip : WantedPreviewFaceClip;
	}
	if (IsPreviewClipLoading())
	{
		return LoadingPreviewClip != INDEX_NONE ? LoadingPreviewClip : LoadingPreviewFaceClip;
	}
	return PreviewClip;
}

void AMwhLiveFace::PlayPickedClips()
{
	if (GetPickedClip() == INDEX_NONE)
	{
		SetAnimationTime(-1.f);
		PlayPreviewClip(AnimLibrary ? AnimLibrary->DefaultClip : 0);
	}
	else if (!IsPreviewLoading())
	{
		// (what waits for a rig that failed, as it was picked: GetPickedBodyClip names Idle's row for a whole pose, and that tile would light up instead)
		PlayPreviewClips(WantedPreviewFaceClip, WantedPreviewClip);
	}
}

float AMwhLiveFace::GetAnimationLength() const
{
	float Length = PlayingAnimation ? PlayingAnimation->GetPlayLength() : 0.f;
	if (PlayingFaceClip)
	{
		Length = FMath::Max(Length, PlayingFaceClip->GetLength());
	}
	return Length;
}

int32 AMwhLiveFace::GetAnimationLastFrame() const
{
	// (the longer of the two parts, which is the length the bar shows)
	const float BodyLength = PlayingAnimation ? PlayingAnimation->GetPlayLength() : 0.f;
	if (PlayingFaceClip && PlayingFaceClip->GetLength() > BodyLength)
	{
		return FMath::Max(PlayingFaceClip->NumFrames - 1, 0);
	}
	return PlayingAnimation ? FMath::Max(PlayingAnimation->GetNumberOfSampledKeys() - 1, 0) : 0;
}

void AMwhLiveFace::SetAnimationPaused(bool bPaused)
{
	bAnimPaused = bPaused;
	if (!bPaused)
	{
		// (a dragged time bar holds the clock too: playing goes on from there)
		AnimationHoldTime = -1.f;
	}
	UE_LOGF(LogMwhLiveRig, Display, "UE_RUN MWH_ANIM_PAUSED %d time=%.2f", bPaused ? 1 : 0, AnimTime);
}

void AMwhLiveFace::SetEditPoseHeld(bool bHeld)
{
	if (bHeld == bEditPoseHeld)
	{
		return;
	}
	bEditPoseHeld = bHeld;
	// (the body jumps to the rest pose and back: the tissue and the cloth take it at rest instead of as a blow; the hair finds the jump itself)
	if (PlayingAnimation || PlayingFaceClip || IsMocapDriving())
	{
		NoteBodyPoseSet(/*bCloth*/ true);
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EDIT_POSE held=%d clip=%d face_clip=%d time=%.2f"), bHeld ? 1 : 0, PreviewClip, PreviewFaceClip, AnimTime));
}

void AMwhLiveFace::SetTurntable(float DegreesPerSecond)
{
	TurntableSpeed = DegreesPerSecond;
	TurntableBackFrom = 0.f;
	if (FMath::IsNearlyZero(DegreesPerSecond))
	{
		TurntableYaw = FMath::UnwindDegrees(TurntableYaw);
		if (!FMath::IsNearlyZero(TurntableYaw) && !bEditPoseHeld && CVarTurntableBack.GetValueOnGameThread() > 0.f)
		{
			// (back to the front in TickAnimation)
			TurntableBackFrom = TurntableYaw;
			TurntableBackTime = 0.f;
			return;
		}
		FaceFront();
	}
}

void AMwhLiveFace::FaceFront()
{
	const bool bTurned = !FMath::IsNearlyZero(TurntableYaw);
	TurntableYaw = 0.f;
	TurntableBackFrom = 0.f;
	SetActorRotation(FRotator::ZeroRotator);
	if (bTurned)
	{
		// (a turn in one frame is no motion: the cloth and the tissue go with the body instead of being whipped round it)
		NoteBodyPoseSet(/*bCloth*/ true);
	}
}

void AMwhLiveFace::CancelClipLoad(TSharedPtr<FStreamableHandle>& Load)
{
	// (a load let go without a cancel still calls back when it is in, and its clip then took the place of the one picked after it)
	if (Load.IsValid())
	{
		Load->CancelHandle();
		Load.Reset();
	}
}

void AMwhLiveFace::PlayPreviewClip(int32 Index)
{
	PlayPreviewClips(Index, Index);
}

void AMwhLiveFace::PlayPreviewClips(int32 FaceIndex, int32 BodyIndex)
{
	// The Creator's Preview Scene Details picks the face clip and the body clip separately; a template row (Idle, AngerA, ...) is both of its own.
	// A face clip of one row can play with the body clip of another; PreviewClip is the body's row (the face's when there is no body clip), and
	// PreviewFaceClip the face's
	CancelClipLoad(PreviewClipLoad);
	const bool bFace = AnimLibrary && AnimLibrary->Clips.IsValidIndex(FaceIndex) && !AnimLibrary->Clips[FaceIndex].Face.IsNull();
	const bool bBody = AnimLibrary && AnimLibrary->Clips.IsValidIndex(BodyIndex) && !AnimLibrary->Clips[BodyIndex].Body.IsNull();
	// A whole pose row (a face clip, no body clip): the Idle row's body plays under it (CVarPoseIdle); the row stays the one picked
	int32 BodyClip = BodyIndex;
	if (bFace && !bBody && FaceIndex == BodyIndex && CVarPoseIdle.GetValueOnGameThread())
	{
		const int32 Idle = AnimLibrary->Find(TEXT("Idle"));
		if (AnimLibrary->Clips.IsValidIndex(Idle) && !AnimLibrary->Clips[Idle].Body.IsNull())
		{
			BodyClip = Idle;
		}
	}
	const bool bBodyPlays = bBody || BodyClip != BodyIndex;
	if (!bFace && !bBody)
	{
		const bool bWasPlaying = PreviewClip != INDEX_NONE;
		PreviewClip = INDEX_NONE;
		PreviewFaceClip = INDEX_NONE;
		WantedPreviewClip = INDEX_NONE;
		WantedPreviewFaceClip = INDEX_NONE;
		bRigAgain = bRigAgain && MwhWebcam::IsOn();   // (the webcam still waits for a rig that an edit stopped)
		PlayingFaceClip = nullptr;
		if (bWasPlaying)
		{
			PlayingAnimation = nullptr;
			AnimTime = 0.0;
			// (the time the stopped clip was held at is not the next clip's)
			AnimationHoldTime = -1.f;
		}
		UE_LOGF(LogMwhLiveRig, Display, "UE_RUN MWH_PREVIEW_CLIP none");
		return;
	}
	const int32 Index = bBody ? BodyIndex : FaceIndex;
	// (a clip is picked: no longer stopped. The Skin tool's Show Hands pose is no pick: what was stopped before it is stopped after it)
	bPreviewStopped = bPreviewStopped && !AnimLibrary->Clips[Index].IsListed();
	// expressions need the face's rig: rig first (the preview's loading sign shows), then play
	if (!IsRigReady())
	{
		WantedPreviewClip = bBodyPlays ? BodyIndex : INDEX_NONE;
		WantedPreviewFaceClip = bFace ? FaceIndex : INDEX_NONE;
		Rig();
		return;
	}
	WantedPreviewClip = INDEX_NONE;
	WantedPreviewFaceClip = INDEX_NONE;
	CancelClipLoad(AnimationLoad);
	TArray<FSoftObjectPath> Paths;
	if (bFace)
	{
		Paths.Add(AnimLibrary->Clips[FaceIndex].Face.ToSoftObjectPath());
	}
	if (bBodyPlays)
	{
		Paths.Add(AnimLibrary->Clips[BodyClip].Body.ToSoftObjectPath());
	}
	const double Start = FPlatformTime::Seconds();
	auto Play = [this, Index, FaceIndex, BodyClip, bFace, bBodyPlays, Start]()
	{
		PreviewClipLoad.Reset();
		const FMwhAnimClip& C = AnimLibrary->Clips[Index];
		PlayingFaceClip = bFace ? AnimLibrary->Clips[FaceIndex].Face.Get() : nullptr;
		PlayingAnimation = bBodyPlays ? AnimLibrary->Clips[BodyClip].Body.Get() : nullptr;
		PreviewClip = Index;
		PreviewFaceClip = bFace ? FaceIndex : INDEX_NONE;
		AnimationIndex = INDEX_NONE;
		// a pose no motion led to: the garment's cloth starts from it, and the soft tissue is told (at a high play rate the pose is not found by its size alone; the hair finds it itself)
		NoteBodyPoseSet(/*bCloth*/ true);
		// from the start, or held where SetAnimationTime asked for (or at the face clip's strongest frame)
		if (bHoldAtPeak && PlayingFaceClip)
		{
			AnimationHoldTime = PlayingFaceClip->GetPeakTime();
		}
		bHoldAtPeak = false;
		AnimTime = AnimationHoldTime >= 0.f ? double(AnimationHoldTime) : 0.0;
		bAnimPaused = false;
		AnimFrameMs.Reset();
		UE_LOGF(LogMwhLiveRig, Display, "UE_RUN MWH_PREVIEW_CLIP %ls face=%d body=%d length=%.2f hold=%.2f load_ms=%.0f %ls", *C.Name, PlayingFaceClip ? 1 : 0,
			PlayingAnimation ? 1 : 0, GetAnimationLength(), AnimationHoldTime, (FPlatformTime::Seconds() - Start) * 1000.0, *MemoryLine());
	};
	bool bLoaded = true;
	for (const FSoftObjectPath& Path : Paths)
	{
		bLoaded &= Path.ResolveObject() != nullptr;
	}
	if (bLoaded)
	{
		Play();
		return;
	}
	LoadingPreviewClip = bBodyPlays ? BodyIndex : INDEX_NONE;
	LoadingPreviewFaceClip = bFace ? FaceIndex : INDEX_NONE;
	TWeakObjectPtr<AMwhLiveFace> Weak(this);
	PreviewClipLoad = AnimStreamable().RequestAsyncLoad(Paths, FStreamableDelegate::CreateLambda([Weak, Play]()
		{
			if (Weak.IsValid())
			{
				Play();
			}
		}), FStreamableManager::AsyncLoadHighPriority);
}

void AMwhLiveFace::TickAnimation(float DeltaSeconds)
{
	const bool bPlaying = PlayingAnimation || PlayingFaceClip;
	// (a shape tool open: the clock waits, the clip goes on from here when the tool is left)
	if (bPlaying && !bAnimPaused && AnimationHoldTime < 0.f && !bEditPoseHeld)
	{
		AnimTime += double(DeltaSeconds) * double(AnimRate);
		if (AnimRate < 0.f && AnimTime < 0.0)
		{
			// (playing backwards: from the start round to the end)
			const double Length = GetAnimationLength();
			AnimTime = Length > 0.0 ? FMath::Fmod(AnimTime, Length) + Length : 0.0;
		}
		AnimFrameMs.Add(double(FMwhPerf::Get().LastFrameMs()));
	}
	if (!FMath::IsNearlyZero(TurntableSpeed))
	{
		if (bEditPoseHeld && CVarTurntableWaits.GetValueOnGameThread())
		{
			// (a shape tool open: the turn waits as the clip does, facing front, where the tools' framings look for the face, and starts again from there)
			if (TurntableYaw != 0.f)
			{
				TurntableYaw = 0.f;
				SetActorRotation(FRotator::ZeroRotator);
				NoteBodyPoseSet(/*bCloth*/ true);
			}
		}
		else
		{
			TurntableYaw = FMath::Fmod(TurntableYaw + TurntableSpeed * DeltaSeconds, 360.f);
			SetActorRotation(FRotator(0.f, TurntableYaw, 0.f));
		}
	}
	else if (!FMath::IsNearlyZero(TurntableBackFrom))
	{
		// switched off: back to the front, starting and ending gently, no faster from near than from far (a shape tool opened meanwhile has it at once)
		TurntableBackTime += DeltaSeconds;
		const float Seconds = CVarTurntableBack.GetValueOnGameThread() * FMath::Sqrt(FMath::Abs(TurntableBackFrom) / 180.f);
		if (bEditPoseHeld)
		{
			FaceFront();
		}
		else if (TurntableBackTime >= Seconds)
		{
			TurntableYaw = 0.f;
			TurntableBackFrom = 0.f;
			SetActorRotation(FRotator::ZeroRotator);
		}
		else
		{
			TurntableYaw = TurntableBackFrom * (1.f - FMath::SmoothStep(0.f, 1.f, TurntableBackTime / Seconds));
			SetActorRotation(FRotator(0.f, TurntableYaw, 0.f));
		}
	}
	// RigLogic runs only on a rig that fits the face and body as they are (the Creator unrigs on an edit)
	// (and not while an edit is in flight: the rig is "ready" through a drag or a fit, but the reference pose it was made for is not the body's any more)
	const bool bHeldByEdit = IsRigReady() && IsRigHeld();
	if (bHeldByEdit != bRigHeldLogged)
	{
		bRigHeldLogged = bHeldByEdit;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_RIG_HOLD %d clip=%d drag=%d body_edit=%d fit=%d commits=%d"), bHeldByEdit ? 1 : 0, PreviewClip, IsDragging() ? 1 : 0,
			IsBodyEditing() ? 1 : 0, bFitting ? 1 : 0, BodyCommitsInFlight));
	}
	// a clip that plays on through an edit (OnModelCommitted): rigged again once no edit has been in flight for mwh.Rig.AfterEdit seconds; the
	// clip is not stopped or restarted, its expressions and correctives come back when the rig is applied
	{
		const double Now = FPlatformTime::Seconds();
		if (IsRigHeld())
		{
			RigQuietSince = Now;
		}
		const float AfterEdit = CVarRigAfterEdit.GetValueOnGameThread();
		// (not while a shape tool holds the rest pose: nothing animates until it is left, and each handle drag would rig again; nor while the Teeth tool
		// shows its expression: the face without it is the one to rig; nor under a frozen picture, which would stay for the seconds of the rig)
		const bool bTeethShown = CVarRigKeepFace.GetValueOnGameThread() && Look.HeadModelSettings.Teeth.EnableShowTeethExpression;
		if (AfterEdit >= 0.f && !bEditPoseHeld && !bTeethShown && !bCharacterHeld && !IsRigHeld() && Now - RigQuietSince >= double(AfterEdit))
		{
			if (bRigAgain && IsRigReady())
			{
				// (what cancelled the rig was undone: the one on the mesh fits)
				bRigAgain = false;
				PlayWantedPreview();
			}
			else if (RigStatus != ERigStatus::Rigging && (bRigAgain || (IsRigStale() && (PreviewClip != INDEX_NONE || PlayingFaceClip || MwhWebcam::IsOn()))))
			{
				// (the webcam drives the face through the rig too, with no clip on)
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_RIG_AFTER_EDIT clip=%d time=%.2f quiet=%.2f again=%d"), PreviewClip, AnimTime, Now - RigQuietSince, bRigAgain ? 1 : 0));
				Rig();
			}
		}
	}
	const bool bRig = IsRigReady() && !IsRigHeld();
	// (the body's correctives need only the body the rig was made for: they go on through an edit of the face, a held look slider's steps too, and while the
	// face is rigged again)
	const bool bBodyInHand = IsBodyEditing() || bFitting || BodyCommitsInFlight > 0;
	const bool bBodyRig = CVarRigKeepFace.GetValueOnGameThread() ? RiggedBodyRevision == BodyRevision && !bBodyInHand : bRig;
	// the webcam (Docs/WEBCAM_ROUND.md): while it solves a face, its controls are the face's clip; the body keeps its own. Off, the face is
	// back to its clip or, with none, the neutral pose
	// (a shape tool open: the neutral face, no clip and no webcam)
	const UMwhFaceClip* FaceClip = bEditPoseHeld ? nullptr : PlayingFaceClip;
	if (bEditPoseHeld)
	{
		LiveFaceWeight = 0.f;
	}
	else
	{
		// (it comes in and goes over a fraction of a second, as the webcam's body does: the last controls stay under the clip's while they go)
		const UMwhFaceClip* Live = bRig ? MwhWebcam::UpdateLiveClip() : nullptr;
		if (Live)
		{
			LiveFace = Live;
		}
		const float FaceBlend = CVarWebcamFaceBlend.GetValueOnGameThread();
		const float Step = FaceBlend > 0.f ? DeltaSeconds / FaceBlend : 1.f;
		LiveFaceWeight = FMath::Clamp(LiveFaceWeight + (Live ? Step : -Step), 0.f, 1.f);
	}
	// the face's animated maps (the Creator's wrinkle maps) are fetched once a face clip plays on the rig
	if (Appearance)
	{
		Appearance->SetAnimatedMapsWanted(bRig && (FaceClip != nullptr || LiveFaceWeight > 0.f));
	}
	const double Time = AnimationHoldTime >= 0.f ? double(AnimationHoldTime) : AnimTime;
	// the webcam's body (MwhLiveMocap.cpp): while it tracks the body, its samples are the body's pose (the body clip stops; the face keeps its own;
	// while the webcam's pose comes in or goes, the clip plays under it)
	const bool bMocap = TickMocap();
	if (UMwhAnimInstance* Body = BodyAnim())
	{
		FMwhPlayback Playback;
		// (a shape tool open: the rest pose, the A pose a character the Creator edits stands in)
		Playback.Sequence = bMocap || bEditPoseHeld ? nullptr : PlayingAnimation;
		Playback.Time = Time;
		Playback.bRigLogic = bBodyRig && BodyDna && AreCorrectivesOn();
		Playback.Soles = GetSoles();
		// the limb fix after the correctives, and a reach test (MwhLiveSecondary.cpp)
		FillSecondaryPlayback(Playback);
		Body->SetPlayback(Playback);
	}
	if (UMwhAnimInstance* Face = FaceAnim())
	{
		FMwhPlayback Playback;
		Playback.FaceClip = FaceClip;
		Playback.LiveFace = LiveFace.Get();
		Playback.LiveFaceWeight = FMath::SmoothStep(0.f, 1.f, LiveFaceWeight);
		Playback.Time = Time;
		Playback.bRigLogic = bRig && FaceDna;
		Face->SetPlayback(Playback);
	}
	if (ReferenceRig)
	{
		UpdateReferenceFrame();
	}
	TraceBones();
}

void AMwhLiveFace::UpdateReferenceFrame()
{
	// a reference rig's blend shapes, at a held frame of a face clip: the face mesh has no morph targets, so their offsets
	// go into its vertices (the face model evaluates the committed face and adds them); the face's own vertices otherwise
	const bool bHeld = ReferenceRigLogic && PlayingFaceClip && AnimationHoldTime >= 0.f && IsRigReady() && !IsRigHeld() && Status == EStatus::Ready;
	const int32 Clip = bHeld ? PreviewClip : INDEX_NONE;
	const float Time = bHeld ? AnimationHoldTime : -1.f;
	if (Clip == ReferenceShownClip && Time == ReferenceShownTime)
	{
		return;
	}
	ReferenceShownClip = Clip;
	ReferenceShownTime = Time;
	TSharedPtr<TArray<TTuple<int32, int32, FVector3f>>> Offsets = MakeShared<TArray<TTuple<int32, int32, FVector3f>>>();
	if (bHeld)
	{
		const double Start = FPlatformTime::Seconds();
		TArray<float> Values;
		PlayingFaceClip->Evaluate(Time, false, Values);
		TMap<FName, float> Controls;
		for (int32 Curve = 0; Curve < PlayingFaceClip->Curves.Num() && Curve < Values.Num(); ++Curve)
		{
			Controls.Add(PlayingFaceClip->Curves[Curve], Values[Curve]);
		}
		FMwhFaceRig::ReferenceBlendShapeOffsets(*ReferenceRig, *ReferenceRigLogic, Controls, *Offsets);
		UE_LOGF(LogMwhLiveRig, Display, "UE_RUN MWH_REFERENCE_FRAME clip=%d time=%.2f offsets=%d ms=%.1f", Clip, Time, Offsets->Num(),
			(FPlatformTime::Seconds() - Start) * 1000.0);
	}
	FMwhFaceRequest Request;
	Request.Op = EMwhFaceOp::Reference;
	Request.VertexOffsets = Offsets;
	Enqueue(MoveTemp(Request));
}

FTransform AMwhLiveFace::PlaceInWorld(const USceneComponent* Component, bool bFront) const
{
	const FTransform& ToWorld = Component->GetComponentTransform();
	if (!bFront || FMath::IsNearlyZero(TurntableYaw))
	{
		return ToWorld;
	}
	// (the actor's only rotation is the turntable's)
	const FTransform& Actor = GetActorTransform();
	return ToWorld.GetRelativeTransform(Actor) * FTransform(FQuat::Identity, Actor.GetLocation(), Actor.GetScale3D());
}

FBox AMwhLiveFace::GetDnaMeshBounds(int32 DnaMesh, bool bFront) const
{
	FBox Box(ForceInit);
	const FTransform ToWorld = PlaceInWorld(FaceComponent, bFront);
	if (IsEarly())
	{
		// (the model is another character's until her states are in: the bounds written with her vertices)
		const FBox* Early = EarlyBounds.Find(DnaMesh);
		return Early && Early->IsValid ? Early->TransformBy(ToWorld) : Box;
	}
	if (Model && Status == EStatus::Ready)
	{
		FDnaMeshBounds& Kept = DnaMeshBounds.FindOrAdd(DnaMesh);
		if (Kept.Model == Model.Get() && Kept.Serial == Model->CommittedVerticesSerial() && Kept.ToWorld.Identical(&ToWorld, 0))
		{
			return Kept.Box;
		}
		// a LOD0 mesh of the DNA as committed (the A pose), Y up -> the cooked mesh's Z up
		const TArray<FVector3f>& V = Model->CommittedVertices();
		const int32 First = Model->MeshStart(DnaMesh);
		const int32 Count = Model->MeshVertexCount(DnaMesh);
		for (int32 Index = First; First != INDEX_NONE && Index < First + Count && Index < V.Num(); ++Index)
		{
			Box += ToWorld.TransformPosition(FVector(V[Index].X, V[Index].Z, V[Index].Y));
		}
		Kept.Model = Model.Get();
		Kept.Serial = Model->CommittedVerticesSerial();
		Kept.ToWorld = ToWorld;
		Kept.Box = Box;
	}
	return Box;
}

FBox AMwhLiveFace::GetHeadBounds(bool bFront) const
{
	// the head mesh (DNA mesh 0)
	const FBox Box = GetDnaMeshBounds(0, bFront);
	return Box.IsValid ? Box : FBox::BuildAABB(GetFaceCenter(), FVector(18.0, 11.0, 25.0));
}

FVector AMwhLiveFace::GetEyesCenter() const
{
	// the two eyeballs (DNA meshes 3 and 4)
	FBox Box = GetDnaMeshBounds(3);
	Box += GetDnaMeshBounds(4);
	return Box.IsValid ? Box.GetCenter() : GetFaceCenter();
}

FBox AMwhLiveFace::GetBodyBounds(bool bFront) const
{
	FBox Box = GetHeadBounds(bFront);
	if (BodyBox.IsValid && BodyComponent)
	{
		const FTransform ToWorld = PlaceInWorld(BodyComponent, bFront);
		Box += ToWorld.TransformPosition(FVector(BodyBox.Min));
		Box += ToWorld.TransformPosition(FVector(BodyBox.Max));
	}
	return Box;
}

void AMwhLiveFace::LogRigStats(const FString& Tag) const
{
	const double FrameMedian = Median(AnimFrameMs);
	const double FrameP95 = Percentile(AnimFrameMs, 0.95);
	UE_LOGF(LogMwhLiveRig, Display, "UE_RUN MWH_RIG_STATS tag=%ls rigs=%d rig_med_ms=%.0f rig_max_ms=%.0f status=%d stale=%d clip=%d frames=%d frame_med_ms=%.2f frame_p95_ms=%.2f fps_med=%.1f fps_p5=%.1f correctives=%d %ls",
		*Tag, RigMs.Num(), Median(RigMs), MaxOf(RigMs), int32(RigStatus), IsRigStale() ? 1 : 0, PreviewClip, AnimFrameMs.Num(), FrameMedian,
		FrameP95, FrameMedian > 0.0 ? 1000.0 / FrameMedian : 0.0, FrameP95 > 0.0 ? 1000.0 / FrameP95 : 0.0, AreCorrectivesOn() ? 1 : 0, *MemoryLine());
}

// ---------------------------------------------------------------------------------------------------------------------
// Checks of the face rig (Docs/RIG_ROUND.md)

void AMwhLiveFace::ScanClipControls(const FString& ClipName, const TArray<FString>& Words) const
{
	const int32 Index = AnimLibrary ? AnimLibrary->Find(ClipName) : INDEX_NONE;
	const UMwhFaceClip* Clip = AnimLibrary && AnimLibrary->Clips.IsValidIndex(Index) ? AnimLibrary->Clips[Index].Face.LoadSynchronous() : nullptr;
	if (!Clip || Clip->NumFrames <= 0 || Clip->Values.Num() != Clip->NumFrames * Clip->Curves.Num())
	{
		UE_LOGF(LogMwhLiveRig, Display, "UE_RUN MWH_CLIPSCAN clip=%ls none (no face clip)", *ClipName);
		return;
	}
	const int32 NumCurves = Clip->Curves.Num();
	UE_LOGF(LogMwhLiveRig, Display, "UE_RUN MWH_CLIPSCAN clip=%ls frames=%d fps=%.2f length=%.3f controls=%d", *ClipName, Clip->NumFrames, Clip->FrameRate, Clip->GetLength(), NumCurves);
	for (int32 Curve = 0; Curve < NumCurves; ++Curve)
	{
		const FString Name = Clip->Curves[Curve].ToString();
		bool bWanted = Words.IsEmpty();
		for (const FString& Word : Words)
		{
			bWanted |= Word == TEXT("*") || Name.Contains(Word, ESearchCase::IgnoreCase);
		}
		if (!bWanted)
		{
			continue;
		}
		int32 Best = 0;
		uint16 BestValue = 0;
		for (int32 Frame = 0; Frame < Clip->NumFrames; ++Frame)
		{
			const uint16 Value = Clip->Values[int64(Frame) * NumCurves + Curve];
			if (Value > BestValue)
			{
				BestValue = Value;
				Best = Frame;
			}
		}
		if (BestValue == 0)
		{
			continue;
		}
		// the other controls at that frame: a clean sweep has none
		double Others = 0.0;
		int32 Active = 0;
		for (int32 Other = 0; Other < NumCurves; ++Other)
		{
			const uint16 Value = Clip->Values[int64(Best) * NumCurves + Other];
			if (Other != Curve && Value > 655)
			{
				Others += Value / 65535.0;
				++Active;
			}
		}
		UE_LOGF(LogMwhLiveRig, Display, "UE_RUN MWH_CLIPSCAN control=%ls time=%.3f value=%.3f other_active=%d other_sum=%.2f", *Name, double(Best) / double(Clip->FrameRate),
			BestValue / 65535.0, Active, Others);
	}
}

FString AMwhLiveFace::GetRigPackPath(const FString& FaceName)
{
	FString Key;
	for (const TCHAR C : FaceName)
	{
		Key.AppendChar(FChar::IsAlnum(C) || C == TEXT('-') || C == TEXT('(') || C == TEXT(')') ? C : TEXT('_'));
	}
	const FString Path = FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir() / TEXT("MwhRig/Packs") / (Key + TEXT(".mwhrig")));
	return IFileManager::Get().FileExists(*Path) ? Path : FString();
}

bool AMwhLiveFace::BuildRigPack(const FString& Name, const FString& SourceDna, const FString& OutPath, FString& OutReport)
{
	if (!FaceMesh || !VertexMap || Status != EStatus::Ready)
	{
		OutReport = TEXT("the face is not ready");
		return false;
	}
	const double Start = FPlatformTime::Seconds();
	FString Error;
	if (!ReadRigLayoutOnce(FaceRigLayout, FaceMesh, *VertexMap, Error))
	{
		OutReport = Error;
		return false;
	}
	const bool bLegacy = SourceDna.StartsWith(TEXT("legacy:"));
	const FString Path = bLegacy ? SourceDna.Mid(7) : SourceDna;
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Path))
	{
		OutReport = TEXT("cannot read ") + Path;
		return false;
	}
	// (read as the game reads a baked rig's DNA)
	const TSharedPtr<IDNAReader> Dna = bLegacy ? MwhDna::ReadSource(Bytes, /*bGeometryOnly*/ false) : ReadDNAFromBuffer(&Bytes, EDNADataLayer::All);
	if (!Dna)
	{
		OutReport = TEXT("cannot read the DNA ") + Path;
		return false;
	}
	const FMwhFaceRigLayout::FLod& Lod0 = FaceRigLayout->Lods[0];
	TArray<FIntPoint> Sections;
	for (const FMwhFaceRigLayout::FSection& S : Lod0.Sections)
	{
		Sections.Add(FIntPoint(S.FirstVertex, S.NumVertices));
	}
	FMwhRigPack Pack;
	Pack.Name = Name;
	Pack.Family = bLegacy ? TEXT("legacy") : TEXT("cloud");
	Pack.Morph = MwhFaceMorph::Build(*Dna, Lod0.DnaMesh, Lod0.DnaVertex, Sections, Error);
	if (!Pack.Morph || !MwhFaceMorph::Encode(FaceMesh, *Pack.Morph, Error))
	{
		OutReport = TEXT("morph targets: ") + Error;
		return false;
	}
	if (!MwhDna::StripBlendShapeDeltas(Bytes, Pack.Dna, &Error))
	{
		OutReport = Error;
		return false;
	}
	if (!MwhFaceMorph::WritePack(OutPath, Pack, Error))
	{
		OutReport = Error;
		return false;
	}
	OutReport = FString::Printf(TEXT("%s: %d targets, %lld deltas, encoded %.1f MB, DNA %.1f -> %.1f MB, %.1f s -> %s"), *Name, Pack.Morph->Targets.Num(), Pack.Morph->NumDeltas,
		Pack.Morph->Encoded.Num() / 1048576.0, Bytes.Num() / 1048576.0, Pack.Dna.Num() / 1048576.0, FPlatformTime::Seconds() - Start, *OutPath);
	return true;
}

bool AMwhLiveFace::DumpSkinnedFace(const FString& Tag, bool bInfo, FString& OutReport) const
{
	const FSkeletalMeshRenderData* RenderData = FaceMesh ? FaceMesh->GetResourceForRendering() : nullptr;
	if (!FaceComponent || !RenderData || RenderData->LODRenderData.IsEmpty() || Status != EStatus::Ready)
	{
		OutReport = TEXT("the face is not ready");
		return false;
	}
	const FSkeletalMeshLODRenderData& Lod = RenderData->LODRenderData[0];
	const FPositionVertexBuffer& Positions = Lod.StaticVertexBuffers.PositionVertexBuffer;
	const FSkinWeightVertexBuffer* Weights = FaceComponent->GetSkinWeightBuffer(0);
	if (!Positions.GetVertexData() || !Weights || !Weights->GetDataVertexBuffer() || !Weights->GetDataVertexBuffer()->GetWeightData()
		|| int32(Weights->GetNumVertices()) != int32(Positions.GetNumVertices()))
	{
		OutReport = TEXT("LOD 0 keeps no CPU copy of its positions or skin weights");
		return false;
	}
	const int32 Num = int32(Positions.GetNumVertices());
	const TArray<FMatrix44f>& FromAsset = FaceMesh->GetRefBasesInvMatrix();
	const FSkelMeshRefPoseOverride* Override = FaceComponent->GetRefPoseOverride().Get();
	const TArray<FMatrix44f>& RefInv = Override && Override->RefBasesInvMatrix.Num() == FromAsset.Num() ? Override->RefBasesInvMatrix : FromAsset;
	const TArray<FTransform>& ComponentSpace = FaceComponent->GetComponentSpaceTransforms();
	if (ComponentSpace.Num() < RefInv.Num())
	{
		OutReport = TEXT("the face has no pose yet");
		return false;
	}
	TArray<FMatrix44f> RefToLocal;
	RefToLocal.SetNumUninitialized(RefInv.Num());
	for (int32 Bone = 0; Bone < RefInv.Num(); ++Bone)
	{
		RefToLocal[Bone] = RefInv[Bone] * FMatrix44f(ComponentSpace[Bone].ToMatrixWithScale());
	}

	TArray<FVector3f> Skinned, Rest, SkinnedBase;
	TArray<uint16> Dominant;
	Skinned.SetNumUninitialized(Num);
	SkinnedBase.SetNumUninitialized(Num);
	// (the skinned vertices of the lids' region and their 3x3 skin matrices: what the morph targets' offsets are moved by; written for mwh.Morph.KeepCpu checks)
	TArray<int32> LidVertices;
	TArray<float> LidMatrices;
	Rest.SetNumUninitialized(Num);
	Dominant.SetNumZeroed(Num);
	// the component's active morph targets: each one's index among the mesh's (INDEX_NONE: not the mesh's) and its weight
	const TArray<TObjectPtr<UMorphTarget>>& Targets = FaceMesh->GetMorphTargets();
	TArray<TPair<int32, float>> ActiveTargets;
	for (const TPair<const UMorphTarget*, int32>& Active : FaceComponent->ActiveMorphTargets)
	{
		ActiveTargets.Emplace(Targets.IndexOfByKey(Active.Key),
			FaceComponent->MorphTargetWeights.IsValidIndex(Active.Value) ? FaceComponent->MorphTargetWeights[Active.Value] : 0.f);
	}
	// (those that move the face and whose deltas were kept on the CPU)
	auto IsKept = [this](const TPair<int32, float>& Target) { return MorphKept && MorphKept->Models.IsValidIndex(Target.Key) && FMath::Abs(Target.Value) >= 1e-6f; };
	// the face's morph targets, at the weights the component holds, move the rest position before the skin does (the deltas are kept for
	// this check by mwh.Morph.KeepCpu 1: the GPU buffers cannot be read back here)
	TArray<FVector3f> MorphOffset;
	int32 ActiveMorphs = 0;
	float MaxMorphWeight = 0.f;
	if (MorphKept)
	{
		MorphOffset.SetNumZeroed(Num);
		for (const TPair<int32, float>& Target : ActiveTargets)
		{
			if (IsKept(Target))
			{
				++ActiveMorphs;
				MaxMorphWeight = FMath::Max(MaxMorphWeight, FMath::Abs(Target.Value));
				for (const FMorphTargetDelta& Delta : MorphKept->Models[Target.Key].Vertices)
				{
					MorphOffset[Delta.SourceIdx] += Delta.PositionDelta * Target.Value;
				}
			}
		}
	}
	for (const FSkelMeshRenderSection& Section : Lod.RenderSections)
	{
		for (uint32 Local = 0; Local < Section.NumVertices; ++Local)
		{
			const int32 Vertex = int32(Section.BaseVertexIndex + Local);
			FVector3f Position = Positions.VertexPosition(Vertex);
			Rest[Vertex] = Position;
			if (!MorphOffset.IsEmpty())
			{
				Position += MorphOffset[Vertex];
			}
			const FSkinWeightInfo Info = Weights->GetVertexSkinWeights(uint32(Vertex));
			FVector3f Sum = FVector3f::ZeroVector, SumBase = FVector3f::ZeroVector;
			float Mat[9] = { 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f, 0.f };
			float Total = 0.f, Strongest = -1.f;
			for (int32 Influence = 0; Influence < MAX_TOTAL_INFLUENCES; ++Influence)
			{
				const float Weight = float(Info.InfluenceWeights[Influence]);
				if (Weight > 0.f && Section.BoneMap.IsValidIndex(Info.InfluenceBones[Influence]))
				{
					const int32 Bone = int32(Section.BoneMap[Info.InfluenceBones[Influence]]);
					Sum += RefToLocal[Bone].TransformPosition(Position) * Weight;
					SumBase += RefToLocal[Bone].TransformPosition(Rest[Vertex]) * Weight;
					for (int32 Cell = 0; Cell < 9; ++Cell)
					{
						Mat[Cell] += RefToLocal[Bone].M[Cell / 3][Cell % 3] * Weight;
					}
					Total += Weight;
					if (Weight > Strongest)
					{
						Strongest = Weight;
						Dominant[Vertex] = uint16(Bone);
					}
				}
			}
			Skinned[Vertex] = Total > 0.f ? Sum / Total : Position;
			SkinnedBase[Vertex] = Total > 0.f ? SumBase / Total : Rest[Vertex];
			if (Total > 0.f && !MorphOffset.IsEmpty() && FMath::Abs(Rest[Vertex].X) < 6.5f && Rest[Vertex].Y > 8.f && Rest[Vertex].Y < 13.f && Rest[Vertex].Z > 164.5f && Rest[Vertex].Z < 169.f)
			{
				LidVertices.Add(Vertex);
				for (int32 Cell = 0; Cell < 9; ++Cell)
				{
					LidMatrices.Add(Mat[Cell] / Total);
				}
			}
		}
	}
	const FString Dir = FPaths::ProjectSavedDir() / TEXT("MwhRig");
	IFileManager::Get().MakeDirectory(*Dir, true);
	auto SaveBytes = [&Dir](const FString& Name, const void* Data, int64 Bytes)
	{
		TArrayView<const uint8> View(static_cast<const uint8*>(Data), Bytes);
		return FFileHelper::SaveArrayToFile(View, *(Dir / Name));
	};
	bool bOk = SaveBytes(Tag + TEXT("_lod0.f32"), Skinned.GetData(), int64(Num) * sizeof(FVector3f));
	// every bone's skinning matrix in this pose (the reference pose to the pose, component space; 16 floats, row-vector layout)
	bOk &= SaveBytes(Tag + TEXT("_skinmats.f32"), RefToLocal.GetData(), int64(RefToLocal.Num()) * sizeof(FMatrix44f));
	if (!MorphOffset.IsEmpty())
	{
		// the same pose with the morph targets left out (the rig's joints alone), the active morph targets and their weights, and what each does to the
		// skinned lids' region at weight 1 (the skinned offset of every target at every vertex of it), to compare with the Creator's frame
		bOk &= SaveBytes(Tag + TEXT("_lod0_nomorph.f32"), SkinnedBase.GetData(), int64(Num) * sizeof(FVector3f));
		TMap<int32, int32> LidSlot;
		for (int32 Slot = 0; Slot < LidVertices.Num(); ++Slot)
		{
			LidSlot.Add(LidVertices[Slot], Slot);
		}
		TArray<uint8> LidBytes;
		const int32 LidCount = LidVertices.Num();
		FString Names;
		int32 Written = 0;
		LidBytes.AddUninitialized(8 + LidCount * 4);
		FMemory::Memcpy(LidBytes.GetData() + 4, &LidCount, 4);
		FMemory::Memcpy(LidBytes.GetData() + 8, LidVertices.GetData(), LidCount * 4);
		for (const TPair<int32, float>& Target : ActiveTargets)
		{
			if (!IsKept(Target))
			{
				continue;
			}
			const int32 Index = Target.Key;
			const float Weight = Target.Value;
			TArray<float> PerVertex;
			PerVertex.SetNumZeroed(LidCount * 3);
			for (const FMorphTargetDelta& Delta : MorphKept->Models[Index].Vertices)
			{
				if (const int32* Slot = LidSlot.Find(int32(Delta.SourceIdx)))
				{
					const float* M = &LidMatrices[*Slot * 9];
					const FVector3f& D = Delta.PositionDelta;
					PerVertex[*Slot * 3] = D.X * M[0] + D.Y * M[3] + D.Z * M[6];
					PerVertex[*Slot * 3 + 1] = D.X * M[1] + D.Y * M[4] + D.Z * M[7];
					PerVertex[*Slot * 3 + 2] = D.X * M[2] + D.Y * M[5] + D.Z * M[8];
				}
			}
			LidBytes.Append(reinterpret_cast<const uint8*>(&Weight), 4);
			LidBytes.Append(reinterpret_cast<const uint8*>(PerVertex.GetData()), PerVertex.Num() * 4);
			Names += FString::Printf(TEXT("%d\t%ls\t%.6f\n"), Index, *Targets[Index]->GetName(), Weight);
			++Written;
		}
		FMemory::Memcpy(LidBytes.GetData(), &Written, 4);
		// after the targets: the whole morph offset of each of those vertices before the skin (3 floats) and its 3x3 skin matrix (9, row-vector layout: v * M)
		for (int32 Slot = 0; Slot < LidCount; ++Slot)
		{
			LidBytes.Append(reinterpret_cast<const uint8*>(&MorphOffset[LidVertices[Slot]]), 12);
		}
		LidBytes.Append(reinterpret_cast<const uint8*>(LidMatrices.GetData()), LidMatrices.Num() * 4);
		bOk &= SaveBytes(Tag + TEXT("_morphlid.bin"), LidBytes.GetData(), LidBytes.Num());
		bOk &= FFileHelper::SaveStringToFile(Names, *(Dir / (Tag + TEXT("_morphs.txt"))));
	}
	if (bInfo)
	{
		bOk &= SaveBytes(Tag + TEXT("_lod0_rest.f32"), Rest.GetData(), int64(Num) * sizeof(FVector3f));
		// the static vertex normals (the frames the grooms' roots turn with)
		TArray<FVector3f> Normals;
		Normals.SetNumUninitialized(Num);
		for (int32 Vertex = 0; Vertex < Num; ++Vertex)
		{
			Normals[Vertex] = FVector3f(Lod.StaticVertexBuffers.StaticMeshVertexBuffer.VertexTangentZ(Vertex));
		}
		bOk &= SaveBytes(Tag + TEXT("_lod0_nrm.f32"), Normals.GetData(), int64(Num) * sizeof(FVector3f));
		// the triangles (the normals check recomputes normals from them)
		TArray<uint32> Indices;
		Lod.MultiSizeIndexContainer.GetIndexBuffer(Indices);
		bOk &= SaveBytes(Tag + TEXT("_lod0_idx.u32"), Indices.GetData(), int64(Indices.Num()) * sizeof(uint32));
		// a reference rig's own vertex normals on the render vertices (the Creator's rigged face takes its normals from the DNA)
		if (ReferenceRig && VertexMap && VertexMap->Lods.IsValidIndex(0))
		{
			const FMwhFaceLodVertexMap& Map = VertexMap->Lods[0];
			// (the DNA's normals are indexed apart from its positions: each vertex layout binds a position to a normal, as the Creator's
			// UpdateBaseMesh reads them)
			TArray<TArray<int32>> PositionToNormal;
			PositionToNormal.SetNum(ReferenceRig->GetMeshCount());
			for (int32 Mesh = 0; Mesh < PositionToNormal.Num(); ++Mesh)
			{
				PositionToNormal[Mesh].Init(INDEX_NONE, int32(ReferenceRig->GetVertexPositionCount(uint16(Mesh))));
				for (uint32 Layout = 0; Layout < ReferenceRig->GetVertexLayoutCount(uint16(Mesh)); ++Layout)
				{
					const FVertexLayout L = ReferenceRig->GetVertexLayout(uint16(Mesh), Layout);
					if (PositionToNormal[Mesh].IsValidIndex(L.Position))
					{
						PositionToNormal[Mesh][L.Position] = L.Normal;
					}
				}
			}
			TArray<FVector3f> DnaNormals;
			DnaNormals.SetNumZeroed(Num);
			for (int32 Vertex = 0; Vertex < Num && Vertex < Map.DnaMesh.Num(); ++Vertex)
			{
				const int32 Mesh = Map.DnaMesh[Vertex], DnaVertex = Map.DnaVertex[Vertex];
				if (PositionToNormal.IsValidIndex(Mesh) && PositionToNormal[Mesh].IsValidIndex(DnaVertex) && PositionToNormal[Mesh][DnaVertex] >= 0
					&& uint32(PositionToNormal[Mesh][DnaVertex]) < ReferenceRig->GetVertexNormalCount(uint16(Mesh)))
				{
					const FVector N = ReferenceRig->GetVertexNormal(uint16(Mesh), uint32(PositionToNormal[Mesh][DnaVertex]));
					DnaNormals[Vertex] = MwhUtil::DnaToMesh(FVector3f(N)).GetSafeNormal();
				}
			}
			bOk &= SaveBytes(Tag + TEXT("_lod0_dnanrm.f32"), DnaNormals.GetData(), int64(Num) * sizeof(FVector3f));
		}
		// the skin weights as the GPU has them: per vertex MAX_TOTAL_INFLUENCES mesh bone indices (uint16) then as many weights (uint16)
		TArray<uint16> SkinData;
		SkinData.SetNumZeroed(Num * MAX_TOTAL_INFLUENCES * 2);
		for (const FSkelMeshRenderSection& Section : Lod.RenderSections)
		{
			for (uint32 Local = 0; Local < Section.NumVertices; ++Local)
			{
				const int32 Vertex = int32(Section.BaseVertexIndex + Local);
				const FSkinWeightInfo Info = Weights->GetVertexSkinWeights(uint32(Vertex));
				for (int32 Influence = 0; Influence < MAX_TOTAL_INFLUENCES; ++Influence)
				{
					const bool bValid = Info.InfluenceWeights[Influence] > 0 && Section.BoneMap.IsValidIndex(Info.InfluenceBones[Influence]);
					SkinData[Vertex * MAX_TOTAL_INFLUENCES * 2 + Influence] = bValid ? uint16(Section.BoneMap[Info.InfluenceBones[Influence]]) : uint16(0);
					SkinData[Vertex * MAX_TOTAL_INFLUENCES * 2 + MAX_TOTAL_INFLUENCES + Influence] = bValid ? uint16(Info.InfluenceWeights[Influence]) : uint16(0);
				}
			}
		}
		bOk &= SaveBytes(Tag + TEXT("_lod0_skin.u16"), SkinData.GetData(), int64(SkinData.Num()) * sizeof(uint16));
		// the vertex colours (RGBA): the face's blue channel is what marks the vertices whose weights the Creator takes from the DNA
		const FColorVertexBuffer& ColorBuffer = Lod.StaticVertexBuffers.ColorVertexBuffer;
		TArray<uint8> Colors;
		Colors.SetNumZeroed(Num * 4);
		for (int32 Vertex = 0; Vertex < Num && int32(ColorBuffer.GetNumVertices()) == Num; ++Vertex)
		{
			const FColor Color = ColorBuffer.VertexColor(Vertex);
			Colors[Vertex * 4] = Color.R;
			Colors[Vertex * 4 + 1] = Color.G;
			Colors[Vertex * 4 + 2] = Color.B;
			Colors[Vertex * 4 + 3] = Color.A;
		}
		bOk &= SaveBytes(Tag + TEXT("_lod0_color.u8"), Colors.GetData(), Colors.Num());
		bOk &= SaveBytes(Tag + TEXT("_lod0_dom.u16"), Dominant.GetData(), int64(Num) * sizeof(uint16));
		TArray<uint8> DnaMap;
		const FMwhFaceLodVertexMap* Map = VertexMap && VertexMap->Lods.IsValidIndex(0) ? &VertexMap->Lods[0] : nullptr;
		DnaMap.SetNumZeroed(Num * 6);
		for (int32 Vertex = 0; Map && Vertex < Num && Vertex < Map->DnaMesh.Num(); ++Vertex)
		{
			FMemory::Memcpy(DnaMap.GetData() + Vertex * 6, &Map->DnaMesh[Vertex], 2);
			FMemory::Memcpy(DnaMap.GetData() + Vertex * 6 + 2, &Map->DnaVertex[Vertex], 4);
		}
		bOk &= SaveBytes(Tag + TEXT("_lod0_dna.bin"), DnaMap.GetData(), DnaMap.Num());
		FString Json = FString::Printf(TEXT("{\"vertices\":%d,\"sections\":["), Num);
		for (int32 Section = 0; Section < Lod.RenderSections.Num(); ++Section)
		{
			const FSkelMeshRenderSection& S = Lod.RenderSections[Section];
			Json += FString::Printf(TEXT("%s{\"base\":%u,\"num\":%u,\"material\":%d}"), Section ? TEXT(",") : TEXT(""), S.BaseVertexIndex, S.NumVertices, int32(S.MaterialIndex));
		}
		Json += TEXT("],\"bones\":[");
		const FReferenceSkeleton& Ref = FaceMesh->GetRefSkeleton();
		for (int32 Bone = 0; Bone < Ref.GetRawBoneNum(); ++Bone)
		{
			Json += FString::Printf(TEXT("%s\"%s\""), Bone ? TEXT(",") : TEXT(""), *Ref.GetBoneName(Bone).ToString());
		}
		Json += TEXT("]}");
		bOk &= FFileHelper::SaveStringToFile(Json, *(Dir / (Tag + TEXT("_lod0_info.json"))));
	}
	// (what the component holds, whether or not the deltas were kept on the CPU: a baked rig's are on the GPU only)
	int32 ComponentActive = 0;
	float ComponentMaxWeight = 0.f;
	for (const TPair<int32, float>& Target : ActiveTargets)
	{
		if (FMath::Abs(Target.Value) >= 1e-6f)
		{
			++ComponentActive;
			ComponentMaxWeight = FMath::Max(ComponentMaxWeight, FMath::Abs(Target.Value));
		}
	}
	OutReport = FString::Printf(TEXT("%d vertices written to %s morphs_active=%d morph_weight_max=%.3f component_morphs_active=%d component_morph_weight_max=%.3f morph_targets=%d"), Num,
		*(Dir / (Tag + TEXT("_lod0.f32"))), ActiveMorphs, MaxMorphWeight, ComponentActive, ComponentMaxWeight, Targets.Num());
	return bOk;
}
