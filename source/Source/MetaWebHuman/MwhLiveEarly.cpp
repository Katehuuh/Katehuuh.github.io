// The character a visitor arrives with, on screen before the models that make it are loaded (mwh.Start.Early).
// The face and body models read 100 MB before they evaluate anything, the character herself needs half of that: her skin, hair and meshes, and the
// vertices the models would give her. Those vertices are written once by the native game (mwh.earlydump, Content/MwhRig/early_<preset>.bin) and put on
// the cooked meshes here. The models load behind her. What they evaluate meanwhile (the blank character, then her own states) is kept, not drawn, and
// goes on in one frame when she is whole in the models too: the same vertices, so nothing is to be seen.

#include "MwhLiveFace.h"

#include "Algo/AnyOf.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/PlatformTime.h"
#include "Misc/Crc.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhBodyModel.h"
#include "MwhBodyTypes.h"
#include "MwhCreatorTypes.h"
#include "MwhFaceAppearance.h"
#include "MwhFaceModel.h"
#include "MwhLiveFaceMailbox.h"
#include "MwhMeshBuffers.h"
#include "MwhPage.h"
#include "MwhPerf.h"
#include "MwhWebPrefetch.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"

/** What Content/MwhRig/early_<preset>.bin holds: both meshes' LOD0 as the models evaluate the character, and what the camera reads of the models */
struct FMwhEarlyCharacter
{
	static constexpr uint32 FileMagic = 0x4D574831;   // "MWH1"
	uint32 Magic = FileMagic;
	/** The states it was evaluated from (EarlyStateKey): a preset changed since is not shown early */
	uint32 StateKey = 0;
	TArray<FVector3f> FacePositions;
	TArray<uint8> FaceTangents;
	TArray<FVector3f> BodyPositions;
	TArray<uint8> BodyTangents;
	TArray<FTransform> BodyRefPose;
	int32 BodyType = INDEX_NONE;
	float BodyGlobalDelta = 1.f;
	TArray<FVector3f> Gizmos;
	TArray<FVector3f> Landmarks;
	/** GetDnaMeshBounds of the head and the two eyes, in the face component's space */
	TMap<int32, FBox> MeshBounds;

	void Serialize(FArchive& Ar)
	{
		Ar << Magic << StateKey;
		if (Magic != FileMagic)
		{
			Ar.SetError();
			return;
		}
		Ar << FacePositions << FaceTangents << BodyPositions << BodyTangents << BodyRefPose << BodyType << BodyGlobalDelta << Gizmos << Landmarks << MeshBounds;
	}
};

namespace
{
	/** The DNA meshes the camera's framings ask for: the head and the eyeballs (GetHeadBounds, GetEyesCenter) */
	constexpr int32 BoundMeshes[] = { 0, 3, 4 };

	uint32 EarlyStateKey(const TArray<uint8>& FaceState, const TArray<uint8>& BodyState)
	{
		return FCrc::MemCrc32(BodyState.GetData(), BodyState.Num(), FCrc::MemCrc32(FaceState.GetData(), FaceState.Num()));
	}

	/** Fills what New leaves out (a LOD it did not write, handles it does not name) from the update before it */
	void TakeLodsBefore(TArray<TArray<FVector3f>>& Positions, TArray<TArray<uint8>>& Tangents, TArray<TArray<FVector3f>>& OldPositions, TArray<TArray<uint8>>& OldTangents)
	{
		for (int32 Lod = 0; Lod < OldPositions.Num(); ++Lod)
		{
			if (Lod >= Positions.Num())
			{
				Positions.AddDefaulted();
			}
			if (Positions[Lod].IsEmpty())
			{
				Positions[Lod] = MoveTemp(OldPositions[Lod]);
				Tangents.SetNum(FMath::Max(Tangents.Num(), Lod + 1));
				if (OldTangents.IsValidIndex(Lod))
				{
					Tangents[Lod] = MoveTemp(OldTangents[Lod]);
				}
			}
		}
	}

	/** Nothing of the start's character came for so long: it goes on without what is missing. (Measured from the last thing that came, never from the start:
	 *  over a slow link all of her takes minutes) */
	constexpr double EarlyIdleSeconds = 60.0;

	/** The largest distance between two sets of the same vertices, cm (negative: not the same number of them) */
	float LargestDistance(const TArray<FVector3f>& A, const TArray<FVector3f>& B)
	{
		if (A.Num() != B.Num())
		{
			return -1.f;
		}
		float Squared = 0.f;
		for (int32 Index = 0; Index < A.Num(); ++Index)
		{
			Squared = FMath::Max(Squared, FVector3f::DistSquared(A[Index], B[Index]));
		}
		return FMath::Sqrt(Squared);
	}
}

FString AMwhLiveFace::EarlyFile(const FString& PresetName)
{
	return FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir() / TEXT("MwhRig") / FString::Printf(TEXT("early_%s.bin"), *PresetName.ToLower().Replace(TEXT(" "), TEXT("_"))));
}

void AMwhLiveFace::BeginEarly(const UMwhFacePreset& Preset, const FString& File)
{
	if (EarlyStage != EEarly::None || bFaceModelStarted || Status != EStatus::Loading)
	{
		return;
	}
	EarlyStage = EEarly::Wanted;
	EarlySince = EarlyArrivedAt = FPlatformTime::Seconds();
	EarlyArrived = 0;
	EarlyBlankLook = Look;
	EarlyBlankWardrobe = Wardrobe;
	EarlyStateWanted = EarlyStateKey(Preset.FaceState, Preset.BodyState);
	EarlyRead = MakeShared<FMwhEarlyCharacter>();
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EARLY start seconds=%.2f"), GetLoadingSeconds()));
	// (on a task: the read waits for the download)
	EarlyReadTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Read = EarlyRead, File]()
		{
			TArray<uint8> Bytes;
			if (!FFileHelper::LoadFileToArray(Bytes, *File, FILEREAD_Silent))
			{
				Read->Magic = 0;
				return;
			}
			FMemoryReader Ar(Bytes);
			Read->Serialize(Ar);
			if (Ar.IsError())
			{
				Read->Magic = 0;
			}
		});
	// her look and what she wears need no model; the body's meshes neither (its model starts by itself once the face's is ready)
	LoadPreset(Preset, /*bOwnOutfit*/ false);
	Appearance->HoldFetches(false);
	LoadBody();
}

void AMwhLiveFace::DropEarly(const TCHAR* Why)
{
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EARLY dropped (%s)"), Why));
	EarlyStage = EEarly::None;
	EarlyRead.Reset();
	// (the blank character again: the start goes on as without it)
	SetLook(EarlyBlankLook);
	SetWardrobe(EarlyBlankWardrobe);
	StartFaceModel();
}

void AMwhLiveFace::TickEarly()
{
	if (EarlyStage == EEarly::None)
	{
		if (HeldWeights && UploadsInFlight == 0)
		{
			// (EndEarly's second half, in a frame of its own: the two together dropped one)
			const FMwhStepCost Cost(TEXT("early_weights"));
			const TSharedPtr<FMwhBodyUpdate> Weights = MoveTemp(HeldWeights);
			HeldWeights.Reset();
			ApplyBodySkinWeights(*Weights);
		}
		// (a map without the Creator's controller, which takes the decision at its first tick: the model starts all the same)
		if (!bFaceModelStarted && !bModelStartLeft && Status == EStatus::Loading && ++TicksWithoutModel > 120)
		{
			StartFaceModel();
		}
		return;
	}
	const bool bMeshesIn = BodyKit && BodyKit->Mesh && !BodyLayouts.IsEmpty();
	const uint64 Arrived = (uint64(FMath::Max<int64>(GetWardrobeLoadedBytes(), 0)) << 2) | (bMeshesIn ? 2u : 0u) | (Appearance && Appearance->IsLoading() ? 1u : 0u);
	if (Arrived != EarlyArrived || MwhWebPrefetch::IsLineDown())   // (over a connection that is gone nothing can come: it goes on once it is back)
	{
		EarlyArrived = Arrived;
		EarlyArrivedAt = FPlatformTime::Seconds();
	}
	const bool bIdle = FPlatformTime::Seconds() - EarlyArrivedAt > EarlyIdleSeconds;
	if (EarlyStage == EEarly::Wanted)
	{
		if (BodyStatus == EBodyStatus::Failed)
		{
			DropEarly(TEXT("the body did not load"));
			return;
		}
		if (EarlyReadTask.IsCompleted() && EarlyRead->Magic != FMwhEarlyCharacter::FileMagic)
		{
			DropEarly(TEXT("its file is not in this build"));
			return;
		}
		if (EarlyReadTask.IsCompleted() && bMeshesIn)
		{
			PutOnEarly();
			return;
		}
		// (the body's meshes tell nothing of how far they are: without them the host has to have refused a file)
		if (bIdle && (bMeshesIn || !MwhPage::StartFileProblem().IsEmpty()))
		{
			DropEarly(TEXT("nothing more of her came"));
		}
		return;
	}
	if (!bFaceModelStarted && (AreWornPiecesIn() || bIdle))
	{
		// (the models' files only now: before, they would take the link from her hair and skin)
		StartFaceModel();
		if (MwhWebPrefetch::IsAvailable())
		{
			WarmBodyModel();
		}
	}
}

void AMwhLiveFace::PutOnEarly()
{
	const FMwhStepCost Cost(TEXT("early_on"));
	const FMwhEarlyCharacter& E = *EarlyRead;
	const bool bFits = E.StateKey == EarlyStateWanted && !FaceLayouts.IsEmpty() && E.FacePositions.Num() == FaceLayouts[0].NumVertices
		&& E.FaceTangents.Num() == FaceLayouts[0].PackedTangents.Num() && E.BodyPositions.Num() == BodyLayouts[0].NumVertices
		&& E.BodyTangents.Num() == BodyLayouts[0].PackedTangents.Num() && E.BodyRefPose.Num() == BodyKit->Mesh->GetRefSkeleton().GetRawBoneNum();
	if (!bFits)
	{
		DropEarly(TEXT("its file is of other meshes or another preset: mwh.earlydump writes it again"));
		return;
	}
	if (Algo::AnyOf(OutfitLayers, [](const FMwhOutfitLayer& L) { return L.bOutfitPickWanted || !L.OutfitLoading.IsEmpty(); }))
	{
		// (a garment is fitted to the body the model gives, and picks its size by it)
		DropEarly(TEXT("a garment waits for the body model"));
		return;
	}
	const TSharedPtr<FMwhBodyUpdate> Body = MakeShared<FMwhBodyUpdate>();
	Body->bAllLods = true;
	Body->Positions.Add(E.BodyPositions);
	Body->PackedTangents.Add(E.BodyTangents);
	Body->RefPose = E.BodyRefPose;
	Body->BodyType = E.BodyType;
	Body->GlobalDelta = E.BodyGlobalDelta;
	Body->IssuedAt = FPlatformTime::Seconds();
	const TSharedPtr<FMwhFaceUpdate> Face = MakeShared<FMwhFaceUpdate>();
	Face->Positions.Add(E.FacePositions);
	Face->PackedTangents.Add(E.FaceTangents);
	Face->Gizmos = E.Gizmos;
	Face->Landmarks = E.Landmarks;
	Face->IssuedAt = Body->IssuedAt;
	EarlyBounds = E.MeshBounds;
	EarlyStage = EEarly::Shown;
	EarlyRead.Reset();
	ApplyBodyState(*Body);
	ApplyUpdate(Face, Body, EMwhFaceOp::BodyCommit);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EARLY on seconds=%.2f"), FPlatformTime::Seconds() - EarlySince));
}

bool AMwhLiveFace::AreWornPiecesIn() const
{
	return !Algo::AnyOf(GroomSlots, [](const FGroomSlotState& S) { return !S.InFlight.IsEmpty() || (!S.Shown.IsEmpty() && (S.TexturesSince >= 0.0 || S.SimWaitSince >= 0.0)); })
		&& !(Appearance && Appearance->IsLoading());
}

bool AMwhLiveFace::HoldEarlyResult(bool bBody, bool bSkinWeights, EMwhBodyOp BodyOp, TSharedPtr<FMwhFaceUpdate>& Update, TSharedPtr<FMwhBodyUpdate>& BodyUpdate)
{
	if (bSkinWeights)
	{
		if (BodyUpdate)
		{
			HeldWeights = MoveTemp(BodyUpdate);
		}
		return true;
	}
	if (bBody && BodyUpdate)
	{
		if (HeldBody)
		{
			TakeLodsBefore(BodyUpdate->Positions, BodyUpdate->PackedTangents, HeldBody->Positions, HeldBody->PackedTangents);
			if (BodyUpdate->GizmoNames.IsEmpty())
			{
				BodyUpdate->GizmoNames = MoveTemp(HeldBody->GizmoNames);
			}
			if (BodyUpdate->RefPose.IsEmpty())
			{
				BodyUpdate->RefPose = MoveTemp(HeldBody->RefPose);
			}
		}
		HeldBody = MoveTemp(BodyUpdate);
		HeldBodyOp = BodyOp;
	}
	if (Update && !Update->bNothingChanged)
	{
		if (HeldFace)
		{
			TakeLodsBefore(Update->Positions, Update->PackedTangents, HeldFace->Positions, HeldFace->PackedTangents);
			if (Update->Gizmos.IsEmpty())
			{
				Update->Gizmos = MoveTemp(HeldFace->Gizmos);
			}
			if (Update->Landmarks.IsEmpty())
			{
				Update->Landmarks = MoveTemp(HeldFace->Landmarks);
			}
		}
		HeldFace = MoveTemp(Update);
	}
	Update.Reset();
	BodyUpdate.Reset();
	return false;
}

void AMwhLiveFace::EndEarly(const TCHAR* Why)
{
	if (EarlyStage == EEarly::None)
	{
		return;
	}
	if (EarlyStage == EEarly::Wanted)
	{
		DropEarly(Why);
		return;
	}
	const FMwhStepCost Cost(TEXT("early_end"));
	EarlyStage = EEarly::None;
	// how far the models' character is from the one shown until now (nothing to see: under 0.01 cm)
	// ("none": the models gave nothing to compare; negative: another number of vertices)
	const bool bFaceCompared = HeldFace && !HeldFace->Positions.IsEmpty() && !HeldFace->Positions[0].IsEmpty() && !FaceLods.IsEmpty();
	const bool bBodyCompared = HeldBody && !HeldBody->Positions.IsEmpty() && !HeldBody->Positions[0].IsEmpty();
	const float FaceCm = bFaceCompared ? LargestDistance(HeldFace->Positions[0], FaceLods[0]) : -1.f;
	const float BodyCm = bBodyCompared ? LargestDistance(HeldBody->Positions[0], BodyLod0) : -1.f;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EARLY end face_cm=%s body_cm=%s seconds=%.2f (%s)"), bFaceCompared ? *FString::Printf(TEXT("%.5f"), FaceCm) : TEXT("none"),
		bBodyCompared ? *FString::Printf(TEXT("%.5f"), BodyCm) : TEXT("none"), FPlatformTime::Seconds() - EarlySince, Why));
	StartFaceModel();   // (only if it has not)
	const TSharedPtr<FMwhFaceUpdate> Face = MoveTemp(HeldFace);
	const TSharedPtr<FMwhBodyUpdate> Body = MoveTemp(HeldBody);
	HeldFace.Reset();
	HeldBody.Reset();
	EarlyBounds.Reset();
	bEarlyShapeStays = bFaceCompared && bBodyCompared && FaceCm >= 0.f && BodyCm >= 0.f && FMath::Max(FaceCm, BodyCm) < 0.002f;
	if (Body)
	{
		ApplyBodyState(*Body);
		LastBodyCommitOp = HeldBodyOp;
		++BodyCommitsInFlight;
		BodyCommitMs.Add(Body->EvaluateMs + Body->BuildMs);
	}
	if (Face || Body)
	{
		ApplyUpdate(Face, Body, Body ? EMwhFaceOp::BodyCommit : EMwhFaceOp::Edit);
		NoteFaceCommitted();
	}
	// (the body's skin weights follow once these are written: TickEarly)
}

void AMwhLiveFace::WriteEarlyFile(const UMwhFacePreset& Preset, const FString& File)
{
	if (Status != EStatus::Ready || BodyStatus != EBodyStatus::Ready || HasWorkInFlight() || EarlyStage != EEarly::None)
	{
		MwhPage::Line(TEXT("UE_RUN MWH_EARLY_FILE failed: the models are not idle"));
		return;
	}
	const TSharedRef<FMwhEarlyCharacter> E = MakeShared<FMwhEarlyCharacter>();
	E->StateKey = EarlyStateKey(Preset.FaceState, Preset.BodyState);
	for (const int32 Mesh : BoundMeshes)
	{
		E->MeshBounds.Add(Mesh, GetDnaMeshBounds(Mesh).TransformBy(GetFaceTransform().Inverse()));
	}
	TWeakObjectPtr<AMwhLiveFace> Weak(this);
	// (as LaunchNext evaluates a body's commit: the body, then the face on it)
	RunModelJob([E](FMwhFaceModel& FaceModel, FMwhBodyModel* StartBody, FMwhFaceRig&)
		{
			FMwhBodyRequest BodyRequest;
			BodyRequest.Op = EMwhBodyOp::Refresh;
			const TSharedPtr<FMwhBodyUpdate> Body = StartBody ? StartBody->Apply(BodyRequest) : TSharedPtr<FMwhBodyUpdate>();
			if (!Body || !Body->Evaluation || Body->Positions.IsEmpty())
			{
				return;
			}
			FMwhFaceRequest FaceRequest;
			FaceRequest.Op = EMwhFaceOp::BodyCommit;
			FaceRequest.Body = Body->Evaluation;
			const TSharedPtr<FMwhFaceUpdate> Face = FaceModel.Apply(FaceRequest);
			if (!Face || Face->Positions.IsEmpty())
			{
				return;
			}
			E->BodyPositions = Body->Positions[0];
			E->BodyTangents = Body->PackedTangents[0];
			E->BodyRefPose = Body->RefPose;
			E->BodyType = Body->BodyType;
			E->BodyGlobalDelta = Body->GlobalDelta;
			E->FacePositions = Face->Positions[0];
			E->FaceTangents = Face->PackedTangents[0];
			E->Gizmos = Face->Gizmos;
			E->Landmarks = Face->Landmarks;
		},
		[Weak, E, File]()
		{
			const AMwhLiveFace* Self = Weak.Get();
			if (!Self || E->FacePositions.IsEmpty())
			{
				MwhPage::Line(TEXT("UE_RUN MWH_EARLY_FILE failed: the models gave nothing"));
				return;
			}
			TArray<uint8> Bytes;
			FMemoryWriter Ar(Bytes);
			E->Serialize(Ar);
			const bool bOk = FFileHelper::SaveArrayToFile(Bytes, *File);
			// (against what is drawn: the character on screen has to be the preset as it comes, nothing edited)
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_EARLY_FILE %s bytes=%d face=%d body=%d shown_face_cm=%.5f shown_body_cm=%.5f %s"), bOk ? TEXT("written") : TEXT("failed:"),
				Bytes.Num(), E->FacePositions.Num(), E->BodyPositions.Num(), LargestDistance(E->FacePositions, Self->FaceLods.IsEmpty() ? TArray<FVector3f>() : Self->FaceLods[0]),
				LargestDistance(E->BodyPositions, Self->BodyLod0), *File));
		});
}
