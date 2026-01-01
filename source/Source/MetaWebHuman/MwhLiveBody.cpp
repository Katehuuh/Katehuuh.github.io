// The body of the live MetaHuman (AMwhLiveFace): loaded on first use, evaluated by the Creator's body core on the face's
// task chain, written into the cooked body mesh, its skeleton rebound (reference pose override) so animation plays on the
// new body, and the face attached to it (leader pose on a matching reference pose).

#include "Animation/AnimSequence.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StreamableManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhAnimInstance.h"
#include "MwhAnimTypes.h"
#include "MwhBodyAppearance.h"
#include "MwhBodyTypes.h"
#include "MwhFaceAppearance.h"
#include "MwhLiveFace.h"
#include "MwhLiveFaceMailbox.h"
#include "MwhMeshBuffers.h"
#include "MwhPage.h"
#include "MwhSecFleshAsset.h"
#include "MwhSecondaryComponent.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Rendering/SkinWeightVertexBuffer.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhLiveBody, Log, All);

using MwhLive::MaxOf;
using MwhLive::Median;
using MwhLive::MemoryLine;

namespace
{
	FStreamableManager& BodyStreamable()
	{
		static FStreamableManager Manager;
		return Manager;
	}

	/** What the browser fetches ahead for the body: the body model's files (its template folder) and the body kit (mesh, map, skin material) */
	MwhWebPrefetch::FSpec BodyPrefetchSpec(const FString& TemplateDir, const FSoftObjectPath& KitPath, const TCHAR* Label, int32 Priority)
	{
		MwhWebPrefetch::FSpec Spec;
		Spec.Files.Add(TEXT("Engine/") + TemplateDir + TEXT("/"));
		Spec.Folders.Add(TEXT("=") + MwhWebPrefetch::FolderOf(KitPath));
		Spec.Label = Label;
		Spec.Priority = Priority;
		return Spec;
	}

	FMwhBodyRequest BodyRequest(EMwhBodyOp Op)
	{
		FMwhBodyRequest Request;
		Request.Op = Op;
		return Request;
	}

	/** What a LOD's skin weights need against what the cooked LOD holds: influences per vertex, the vertex buffer's count, the vertices
	 *  over it and those weighted to bones their section's map leaves out */
	FString WeightsVsCookedLod(const TArray<FSkelMeshSkinWeightInfo>& Weights, const FSkeletalMeshLODRenderData& LodData, int32 NumBones)
	{
		const int32 Buffer = int32(LodData.GetVertexBufferMaxBoneInfluences());
		int32 MostInfluences = 0;
		int32 OverBuffer = 0;
		int32 OutsideSection = 0;
		for (const FSkelMeshRenderSection& Section : LodData.RenderSections)
		{
			TBitArray<> InSection(false, NumBones);
			for (const FBoneIndexType Bone : Section.BoneMap)
			{
				if (InSection.IsValidIndex(Bone))
				{
					InSection[Bone] = true;
				}
			}
			const int32 End = FMath::Min(int32(Section.BaseVertexIndex + Section.NumVertices), Weights.Num());
			for (int32 Vertex = int32(Section.BaseVertexIndex); Vertex < End; ++Vertex)
			{
				int32 Count = 0;
				bool bOutside = false;
				for (int32 Index = 0; Index < MAX_TOTAL_INFLUENCES && Weights[Vertex].Weights[Index] > 0; ++Index)
				{
					++Count;
					const int32 Bone = Weights[Vertex].Bones[Index];
					bOutside |= !InSection.IsValidIndex(Bone) || !InSection[Bone];
				}
				MostInfluences = FMath::Max(MostInfluences, Count);
				OverBuffer += Count > Buffer ? 1 : 0;
				OutsideSection += bOutside ? 1 : 0;
			}
		}
		return FString::Printf(TEXT("vertices=%d influences_max=%d buffer=%d over_buffer=%d outside_section_map=%d"), Weights.Num(), MostInfluences,
			Buffer, OverBuffer, OutsideSection);
	}

	const TCHAR* BodyOpName(EMwhBodyOp Op)
	{
		switch (Op)
		{
		case EMwhBodyOp::Refresh: return TEXT("refresh");
		case EMwhBodyOp::ConstraintsEnd: return TEXT("constraints");
		case EMwhBodyOp::BlendEnd: return TEXT("blend");
		case EMwhBodyOp::SetType: return TEXT("type");
		case EMwhBodyOp::ParametricFit: return TEXT("fit");
		case EMwhBodyOp::Reset: return TEXT("reset");
		case EMwhBodyOp::SetState: return TEXT("state");
		case EMwhBodyOp::SetGlobalDelta: return TEXT("delta");
		default: return TEXT("live");
		}
	}
}

double AMwhLiveFace::GetBodyLoadingSeconds() const
{
	return BodyStatus == EBodyStatus::Loading ? FPlatformTime::Seconds() - BodyLoadStart : 0.0;
}

FVector AMwhLiveFace::GetBodyCenter() const
{
	if (BodyComponent && BodyComponent->GetSkeletalMeshAsset() && bFaceAttached)
	{
		// the pelvis to the head, in the middle (the A pose's height)
		return BodyComponent->Bounds.Origin;
	}
	return GetFaceCenter() - FVector(0.0, 0.0, 70.0);
}

void AMwhLiveFace::GetPosedGizmoWorldPositions(bool bWithBody, TArray<FVector>& Out) const
{
	const int32 Start = Out.Num();
	Out.Append(GizmoWorld);
	if (bWithBody)
	{
		Out.Append(BodyGizmoWorld);
	}
	// The pose the body shows now, as the outfit's CPU skin takes it (SkinOutfitAndBodyLod0): each bone's skinning goes from the rebound reference
	// pose (component space, where the handles were made) to the bone's place in the frame shown.
	if (!BodyComponent || !BodyComponent->IsVisible() || !bFaceAttached || BodyStatus != EBodyStatus::Ready || !BodyKit || !BodyKit->Mesh || BodyRefPose.IsEmpty())
	{
		return;
	}
	const FReferenceSkeleton& Skeleton = BodyKit->Mesh->GetRefSkeleton();
	const int32 NumBones = Skeleton.GetRawBoneNum();
	const TArray<FTransform>& Pose = BodyComponent->GetComponentSpaceTransforms();
	if (BodyRefPose.Num() != NumBones || Pose.Num() < NumBones)
	{
		return;
	}
	TArray<FTransform> RefCS;
	RefCS.SetNum(NumBones);
	for (int32 Bone = 0; Bone < NumBones; ++Bone)
	{
		const int32 Parent = Skeleton.GetRawParentIndex(Bone);
		RefCS[Bone] = Parent == INDEX_NONE ? BodyRefPose[Bone] : BodyRefPose[Bone] * RefCS[Parent];
	}
	// (every frame a handle shows: made only for the bones the handles follow, the head and the influences of the body handles' vertices)
	TArray<FMatrix> Skin;
	Skin.SetNumUninitialized(NumBones);
	TBitArray<> SkinMade(false, NumBones);
	const auto SkinOf = [&RefCS, &Pose, &Skin, &SkinMade](int32 Bone) -> const FMatrix&
	{
		if (!SkinMade[Bone])
		{
			Skin[Bone] = (RefCS[Bone].Inverse() * Pose[Bone]).ToMatrixWithScale();
			SkinMade[Bone] = true;
		}
		return Skin[Bone];
	};
	const FTransform& ToWorld = BodyComponent->GetComponentTransform();
	// the face's handles follow the head
	const int32 Head = Skeleton.FindRawBoneIndex(TEXT("head"));
	if (Head != INDEX_NONE)
	{
		const FMatrix& HeadSkin = SkinOf(Head);
		for (int32 Index = 0; Index < GizmoWorld.Num(); ++Index)
		{
			if (!GizmoWorld[Index].IsZero())
			{
				Out[Start + Index] = ToWorld.TransformPosition(HeadSkin.TransformPosition(ToWorld.InverseTransformPosition(GizmoWorld[Index])));
			}
		}
	}
	// each body handle follows the skin of the body vertex nearest to it (found again only when the handle has moved)
	if (!bWithBody || BodyLod0.IsEmpty() || BodyWeightsLod0.Num() != BodyLod0.Num())
	{
		return;
	}
	if (BodyGizmoVertex.Num() != BodyGizmoWorld.Num())
	{
		BodyGizmoVertex.Init(INDEX_NONE, BodyGizmoWorld.Num());
		BodyGizmoVertexAt.Init(FVector(TNumericLimits<double>::Max() * 0.25), BodyGizmoWorld.Num());
	}
	for (int32 Index = 0; Index < BodyGizmoWorld.Num(); ++Index)
	{
		if (BodyGizmoWorld[Index].IsZero())
		{
			continue;
		}
		const FVector Local = ToWorld.InverseTransformPosition(BodyGizmoWorld[Index]);
		if (BodyGizmoVertex[Index] == INDEX_NONE || FVector::DistSquared(Local, BodyGizmoVertexAt[Index]) > 0.09)
		{
			double Best = TNumericLimits<double>::Max();
			int32 BestVertex = INDEX_NONE;
			for (int32 Vertex = 0; Vertex < BodyLod0.Num(); ++Vertex)
			{
				const FVector3f& P = BodyLod0[Vertex];
				const double D = FMath::Square(double(P.X) - Local.X) + FMath::Square(double(P.Y) - Local.Y) + FMath::Square(double(P.Z) - Local.Z);
				if (D < Best)
				{
					Best = D;
					BestVertex = Vertex;
				}
			}
			BodyGizmoVertex[Index] = BestVertex;
			BodyGizmoVertexAt[Index] = Local;
		}
		if (!BodyWeightsLod0.IsValidIndex(BodyGizmoVertex[Index]))
		{
			continue;
		}
		const FSkelMeshSkinWeightInfo& W = BodyWeightsLod0[BodyGizmoVertex[Index]];
		FVector Sum = FVector::ZeroVector;
		double Total = 0.0;
		for (int32 K = 0; K < MAX_TOTAL_INFLUENCES && W.Weights[K] > 0; ++K)
		{
			if (Skin.IsValidIndex(int32(W.Bones[K])))
			{
				Sum += SkinOf(int32(W.Bones[K])).TransformPosition(Local) * double(W.Weights[K]);
				Total += double(W.Weights[K]);
			}
		}
		if (Total > 0.0)
		{
			Out[Start + GizmoWorld.Num() + Index] = ToWorld.TransformPosition(Sum / Total);
		}
	}
}

void AMwhLiveFace::LoadBody()
{
	if (BodyStatus != EBodyStatus::None)
	{
		return;
	}
	BodyStatus = EBodyStatus::Loading;
	BodyStatusText = TEXT("Loading the MetaHuman body");
	BodyLoadStart = FPlatformTime::Seconds();
	BodyPrefetchLoaded = 0;
	BodyPrefetchTotal = 0;
	UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_BODY_LOAD start %ls", *MemoryLine());
	if (MwhWebPrefetch::IsAvailable() && !BodyKitPath.ResolveObject())
	{
		// In the browser: the body's files fetched ahead, side by side; a failure of these downloads fails the body (the next use
		// tries again) instead of a sign that counts on while the engine's reader retries for minutes. (Priority 2, before the
		// hair: a preset's outfit size waits for the body; MwhLiveWardrobe.cpp, PrefetchPriority)
		BodyPrefetch = MwhWebPrefetch::Start(BodyPrefetchSpec(BodyTemplateDir, BodyKitPath, TEXT("body"), 2));
		if (BodyPrefetch)
		{
			UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_BODY_PREFETCH %ls", *MemoryLine());
			return;
		}
	}
	StartBodyKitLoad();
}

void AMwhLiveFace::WarmBody()
{
	if (BodyWarm || BodyStatus != EBodyStatus::None || !MwhWebPrefetch::IsAvailable() || BodyKitPath.ResolveObject())
	{
		return;
	}
	// what LoadBody's own prefetch reads (its job finds these blocks here, or on their way, and does not fetch them again)
	BodyWarm = MwhWebPrefetch::Start(BodyPrefetchSpec(BodyTemplateDir, BodyKitPath, TEXT("body (ahead)"), 20));
	if (BodyWarm)
	{
		UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_BODY_WARM start %ls", *MemoryLine());
	}
}

void AMwhLiveFace::TickBodyPrefetch()
{
	using MwhWebPrefetch::EState;
	if (BodyWarm)
	{
		const MwhWebPrefetch::FStatus W = MwhWebPrefetch::Get(BodyWarm);
		if (W.State == EState::Done || W.State == EState::Nothing || W.State == EState::Failed)
		{
			UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_BODY_WARM %ls bytes=%lld of %lld", W.State == EState::Failed ? TEXT("failed") : TEXT("done"), W.Loaded, W.Total);
			MwhWebPrefetch::Release(BodyWarm);
			BodyWarm = 0;
		}
	}
	if (!BodyPrefetch)
	{
		return;
	}
	const MwhWebPrefetch::FStatus S = MwhWebPrefetch::Get(BodyPrefetch);
	BodyPrefetchLoaded = S.Loaded;
	BodyPrefetchTotal = S.Total;
	if (S.State == EState::Done || S.State == EState::Nothing)
	{
		MwhWebPrefetch::Release(BodyPrefetch);
		BodyPrefetch = 0;
		UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_BODY_PREFETCHED bytes=%lld seconds=%.2f", S.Total, GetBodyLoadingSeconds());
		StartBodyKitLoad();
	}
	else if (S.State == EState::Failed || S.Quiet > 30.0)
	{
		MwhWebPrefetch::Cancel(BodyPrefetch);
		BodyPrefetch = 0;
		BodyStatus = EBodyStatus::Failed;
		BodyStatusText = S.State == EState::Failed ? TEXT("its download failed") : TEXT("its download stopped");
		UE_LOGF(LogMwhLiveBody, Error, "UE_RUN MWH_BODY_FAILED %ls (prefetch: %lld of %lld bytes)", *BodyStatusText, S.Loaded, S.Total);
	}
}

void AMwhLiveFace::StartBodyKitLoad()
{
	TWeakObjectPtr<AMwhLiveFace> Weak(this);
	// (the flesh asset of the secondary motion is in the kit's folder: fetched with it)
	TArray<FSoftObjectPath> Paths = { BodyKitPath };
	if (FleshAssetPath.IsValid())
	{
		Paths.Add(FleshAssetPath);
	}
	BodyKitLoad = BodyStreamable().RequestAsyncLoad(Paths, FStreamableDelegate::CreateLambda([Weak]()
		{
			if (AMwhLiveFace* Self = Weak.Get())
			{
				Self->OnBodyKitLoaded();
			}
		}), FStreamableManager::AsyncLoadHighPriority);
	if (!BodyKitLoad.IsValid())
	{
		OnBodyKitLoaded();
	}
}

void AMwhLiveFace::RetryBody()
{
	if (BodyStatus != EBodyStatus::Failed)
	{
		return;
	}
	UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_BODY_RETRY (%ls)", *BodyStatusText);
	if (!BodyKit)
	{
		BodyStatus = EBodyStatus::None;
		LoadBody();
		return;
	}
	// the kit is in: the body model starts again from Tick (its files are fetched again)
	BodyStatus = EBodyStatus::Loading;
	BodyStatusText = TEXT("Loading the MetaHuman body");
	BodyLoadStart = FPlatformTime::Seconds();
	BodyModel.Reset();
	bBodyModelStarted = false;
}

void AMwhLiveFace::OnBodyKitLoaded()
{
	BodyKitLoad.Reset();
	// (checks: mwh.Test.FailLoad body loads the body as if its download had failed)
	static const IConsoleVariable* FailLoad = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Test.FailLoad"));
	const FString FailText = FailLoad ? FailLoad->GetString() : FString();
	const bool bFail = !FailText.IsEmpty() && FailText != TEXT("none") && FString(TEXT("body")).Contains(FailText);
	BodyKit = bFail ? nullptr : Cast<UMwhBodyKit>(BodyKitPath.ResolveObject());
	if (!BodyKit || !BodyKit->Mesh || !BodyKit->Map)
	{
		BodyStatus = EBodyStatus::Failed;
		BodyStatusText = FString::Printf(TEXT("its download failed, or it is not in this build (%s)"), *BodyKitPath.ToString());
		UE_LOGF(LogMwhLiveBody, Error, "UE_RUN MWH_BODY_FAILED %ls", *BodyStatusText);
		return;
	}
	UE_LOGF(LogMwhLiveBody, Display, "MWH body kit loaded seconds=%.2f %ls", GetBodyLoadingSeconds(), *MemoryLine());
	FleshAsset = Cast<UMwhSecFleshAsset>(FleshAssetPath.ResolveObject());
	MwhMesh::MakeTangentMaskViews(BodyKit->Mesh);
	BodyComponent->SetSkeletalMeshAsset(BodyKit->Mesh);
	FString Error;
	if (!BodyAppearance->Init(BodyComponent, BodyKit->Material, Appearance ? Appearance->GetSkinModel() : nullptr, WornLook().SkinSettings.Skin, Error))
	{
		UE_LOGF(LogMwhLiveBody, Error, "MWH body appearance: %ls", *Error);
	}
	// (the toolbar's Topology preview chosen before the body arrived)
	if (bTopologyPreview)
	{
		BodyAppearance->SetTopology(true);
	}
	// the model starts on the face model's identity (StartBodyModel from Tick, once the face is ready)
}

void AMwhLiveFace::StartBodyModel()
{
	bBodyModelStarted = true;
	TArray<FMwhFaceLodLayout> Layouts;
	FString Error;
	if (!MwhMesh::ReadLayouts(BodyKit->Mesh, Layouts, Error))
	{
		OnBodyModelReady({}, false, TEXT("body: ") + Error);
		return;
	}
	FMwhBodyModel::FSkeletonLayout Skeleton;
	const FReferenceSkeleton& Ref = BodyKit->Mesh->GetRefSkeleton();
	Skeleton.RefPose = Ref.GetRawRefBonePose();
	for (int32 Bone = 0; Bone < Ref.GetRawBoneNum(); ++Bone)
	{
		Skeleton.Parents.Add(Ref.GetRawParentIndex(Bone));
	}
	const FString Engine = FPaths::EngineDir();
	FMwhBodyModelPaths Paths;
	Paths.TemplateDir = FPaths::ConvertRelativePathToFull(Engine / BodyTemplateDir);
	Paths.LegacyDir = FPaths::ConvertRelativePathToFull(Engine / FixedBodiesDir);
	UE_LOGF(LogMwhLiveBody, Display, "MWH body start lods=%d lod0_vertices=%d bones=%d %ls", Layouts.Num(), Layouts[0].NumVertices, Skeleton.RefPose.Num(),
		*MemoryLine());
	BodyModel = MakeShared<FMwhBodyModel>();
	// on its own task: the face keeps editing while the body's files arrive (it only reads the face identity)
	BodyInitTask = UE::Tasks::Launch(UE_SOURCE_LOCATION,
		[BodyModel = BodyModel, Mailbox = Mailbox, Paths, Identity = Model->GetIdentity(), Map = BodyKit->Map.Get(), Layouts = MoveTemp(Layouts),
		Skeleton = MoveTemp(Skeleton)]() mutable
		{
			FMwhLiveFaceMailbox::FResult Result;
			Result.bBodyInit = true;
			Result.bInitOk = BodyModel->Init(Paths, Identity, *Map, MoveTemp(Layouts), MoveTemp(Skeleton), Result.Error);
			Result.Report = BodyModel->InitReport();
			Mailbox->Push(MoveTemp(Result));
		});
}

void AMwhLiveFace::OnBodyModelReady(const TArray<FString>& Report, bool bOk, const FString& Error)
{
	for (const FString& Line : Report)
	{
		UE_LOGF(LogMwhLiveBody, Display, "MWH init %ls", *Line);
	}
	if (!bOk)
	{
		BodyStatus = EBodyStatus::Failed;
		BodyStatusText = Error;
		UE_LOGF(LogMwhLiveBody, Error, "UE_RUN MWH_BODY_FAILED %ls", *Error);
		return;
	}
	BodyStatus = EBodyStatus::Ready;
	BodyStatusText.Reset();
	UE_LOGF(LogMwhLiveBody, Display, "MWH body loading frames=%d frame_med_ms=%.1f frame_max_ms=%.0f", BodyLoadingFrameMs.Num(),
		Median(BodyLoadingFrameMs), MaxOf(BodyLoadingFrameMs));
	UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_BODY_READY seconds=%.2f %ls", FPlatformTime::Seconds() - BodyLoadStart, *MemoryLine());
	// (gated: the controller freezes the picture first, then lets the body in: ReleaseBodyArrival)
	bBodyArrivalWaiting = true;
	if (!bGateBodyArrival)
	{
		ReleaseBodyArrival();
	}
}

void AMwhLiveFace::ReleaseBodyArrival()
{
	if (!bBodyArrivalWaiting)
	{
		return;
	}
	bBodyArrivalWaiting = false;
	if (BodyStatus != EBodyStatus::Ready)
	{
		return;
	}
	MwhPage::Line(TEXT("UE_RUN MWH_BODY_ARRIVAL released"));
	// the first evaluation: the body appears and the face moves onto it
	RefreshBody();
	// a preset picked before the body was there: its body
	if (!PendingBodyState.IsEmpty())
	{
		LoadBodyState(PendingBodyState);
		PendingBodyState.Reset();
	}
}

void AMwhLiveFace::ApplyBodyState(const FMwhBodyUpdate& Update)
{
	BodyConstraints = Update.Constraints;
	BodyType = Update.BodyType;
	BodyGlobalDelta = Update.GlobalDelta;
	const FTransform& ToWorld = BodyComponent->GetComponentTransform();
	BodyContoursWorld.SetNum(Update.Contours.Num());
	for (int32 Contour = 0; Contour < Update.Contours.Num(); ++Contour)
	{
		BodyContoursWorld[Contour].SetNum(Update.Contours[Contour].Num());
		for (int32 Point = 0; Point < Update.Contours[Contour].Num(); ++Point)
		{
			BodyContoursWorld[Contour][Point] = ToWorld.TransformPosition(Update.Contours[Contour][Point]);
		}
	}
	BodyGizmoWorld.SetNum(Update.Gizmos.Num());
	if (!Update.GizmoNames.IsEmpty())
	{
		BodyGizmoNames = Update.GizmoNames;
	}
	for (int32 Index = 0; Index < Update.Gizmos.Num(); ++Index)
	{
		BodyGizmoWorld[Index] = ToWorld.TransformPosition(FVector(Update.Gizmos[Index]));
	}
	if (Update.RefPose.Num() == BodyKit->Mesh->GetRefSkeleton().GetRawBoneNum())
	{
		BodyRefPose = Update.RefPose;
		BodyComponent->SetRefPoseOverride(BodyRefPose);
		// the outfit skins on the same rebound skeleton
		UpdateOutfitRefPose();
	}
	if (!bFaceAttached)
	{
		AttachFaceToBody();
	}
	if (!Update.Positions.IsEmpty() && !Update.Positions[0].IsEmpty())
	{
		FitBodyBounds(Update.Positions[0]);
	}
	// the face's reference pose: the body's bones as the body has them now, the face's own bones (the facial rig, under
	// the head) as the rig placed them (cooked before a rig), so the face's bind pose matches the body it follows
	if (bFaceAttached && FaceMesh && !BodyRefPose.IsEmpty())
	{
		UpdateFaceRefPose();
	}
}

void AMwhLiveFace::FitBodyBounds(const TArray<FVector3f>& Lod0)
{
	// Culling bounds for body and face from the body as it is now. The body has no physics asset, so its bounds are the
	// mesh asset's (fixed: bComponentUseFixedSkelBounds), and the face, a leader-pose follower, takes the same. The box
	// holds the A pose plus what the clips reach: hands over the head, a step or a lean to any side.
	FBox3f Box(ForceInit);
	for (const FVector3f& P : Lod0)
	{
		Box += P;
	}
	const float Height = Box.Max.Z - Box.Min.Z;
	if (!Box.IsValid || Height <= 1.f)
	{
		return;
	}
	BodyBox = Box;
	const FVector3f Center = Box.GetCenter();
	const FVector3f Min(FMath::Min(Box.Min.X, Center.X - 0.6f * Height), FMath::Min(Box.Min.Y, Center.Y - 0.6f * Height), Box.Min.Z - 0.1f * Height);
	const FVector3f Max(FMath::Max(Box.Max.X, Center.X + 0.6f * Height), FMath::Max(Box.Max.Y, Center.Y + 0.6f * Height), Box.Max.Z + 0.35f * Height);
	const FBoxSphereBounds Bounds = FBoxSphereBounds(FBox(FVector(Min), FVector(Max)));
	BodyKit->Mesh->SetImportedBounds(Bounds);
	BodyComponent->UpdateBounds();
	BodyComponent->MarkRenderTransformDirty();
	// the face (its own pose, copied from the body) takes the same box: a short body's head is not culled
	if (FaceMesh)
	{
		FaceMesh->SetImportedBounds(Bounds);
	}
	FaceComponent->UpdateBounds();
	FaceComponent->MarkRenderTransformDirty();
}

void AMwhLiveFace::ApplyBodySkinWeights(const FMwhBodyUpdate& Update)
{
	if (!BodyKit || !BodyKit->Mesh)
	{
		return;
	}
	// the body model's skin weights (commits): what each LOD's vertex buffer holds at most, in its own bone order
	const FSkeletalMeshRenderData* RenderData = BodyKit->Mesh->GetResourceForRendering();
	if (!Update.SkinWeights.IsEmpty() && RenderData)
	{
		const FReferenceSkeleton& RefSkeleton = BodyKit->Mesh->GetRefSkeleton();
		int32 Applied = 0;
		for (int32 Lod = 0; Lod < Update.SkinWeights.Num() && Lod < RenderData->LODRenderData.Num(); ++Lod)
		{
			const FSkeletalMeshLODRenderData& LodData = RenderData->LODRenderData[Lod];
			if (Update.SkinWeights[Lod].Num() != int32(LodData.GetNumVertices()))
			{
				continue;
			}
			TArray<FSkelMeshSkinWeightInfo> Weights = Update.SkinWeights[Lod];
			// (the line below, LOD0's only: the skin model also weights helper and corrective joints that a LOD's section leaves out: the
			// half finger joints, the calf corrective root, neck_01 at the lowest LOD)
			const FString Lod0Fit = Lod == 0 ? WeightsVsCookedLod(Weights, LodData, RefSkeleton.GetRawBoneNum()) : FString();
			MwhMesh::FitWeightsToLod(Weights, LodData, RefSkeleton);
			BodyComponent->SetSkinWeightOverride(Lod, Weights);
			if (Lod == 0)
			{
				// (influences past the cooked buffer's count are dropped, bones outside a section's map give their weight to the nearest one
				// it has: a fixed body's own DNA weights need both more than the parametric body's)
				MwhPage::Line(TEXT("UE_RUN MWH_BODY_WEIGHTS lod=0 ") + Lod0Fit);
				BodyWeightsLod0 = MoveTemp(Weights);
				BodyModelWeightsLod0 = Update.SkinWeights[Lod];
			}
			++Applied;
		}
		UE_LOGF(LogMwhLiveBody, Verbose, "MWH body skin weights lods=%d ms=%.1f", Applied, Update.SkinWeightsMs);
		// the soft tissue skins its handles with the body's own weights
		OnBodyRestChanged(/*bCommitted*/ true);
		// a worn outfit takes the body's new skin weights (the Creator's resize graph transfers them onto a rigged outfit)
		if (Applied > 0)
		{
			LaunchOutfitFit();
		}
	}
	UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_BODY_SKIN_WEIGHTS ms=%.1f", Update.SkinWeightsMs);
}

void AMwhLiveFace::AttachFaceToBody()
{
	const FReferenceSkeleton& FaceRef = FaceMesh->GetRefSkeleton();
	const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
	FaceToBodyBone.Init(INDEX_NONE, FaceRef.GetRawBoneNum());
	int32 Shared = 0;
	TArray<FString> ParentMismatches;
	for (int32 Bone = 0; Bone < FaceRef.GetRawBoneNum(); ++Bone)
	{
		const int32 BodyBone = BodyRef.FindRawBoneIndex(FaceRef.GetBoneName(Bone));
		if (BodyBone == INDEX_NONE)
		{
			continue;
		}
		FaceToBodyBone[Bone] = BodyBone;
		++Shared;
		// a shared bone's local pose only carries over when both skeletons give it the same parent
		const int32 FaceParent = FaceRef.GetRawParentIndex(Bone);
		const int32 BodyParent = BodyRef.GetRawParentIndex(BodyBone);
		const FName A = FaceParent == INDEX_NONE ? NAME_None : FaceRef.GetBoneName(FaceParent);
		const FName B = BodyParent == INDEX_NONE ? NAME_None : BodyRef.GetBoneName(BodyParent);
		if (A != B)
		{
			ParentMismatches.Add(FaceRef.GetBoneName(Bone).ToString());
		}
	}
	UE_LOGF(LogMwhLiveBody, Display, "MWH body attach face_bones=%d shared=%d parent_mismatches=%d %ls", FaceRef.GetRawBoneNum(), Shared,
		ParentMismatches.Num(), *FString::Join(ParentMismatches, TEXT(",")));
	// The body plays its clip (and its correctives, once rigged) in the MetaHuman animation instance: with no clip it poses
	// the reference pose override, the A pose of the rebound skeleton (a component without an instance would pose the
	// cooked reference pose and undo the new proportions). The face runs its own instance: it copies the body's pose onto
	// the bones the two share each frame (the Creator's face post-process), then its rig's expressions.
	BodyComponent->SetAnimInstanceClass(UMwhAnimInstance::StaticClass());
	FaceComponent->SetAnimInstanceClass(UMwhAnimInstance::StaticClass());
	if (UMwhAnimInstance* Face = Cast<UMwhAnimInstance>(FaceComponent->GetAnimInstance()))
	{
		Face->SetLeader(BodyComponent, FaceToBodyBone);
		Face->SetControlCurves(FaceControlCurves);
	}
	// the face ticks after the body (it reads the body's finished pose); the body, attached under the face, would tick after
	// the face: a cycle. The attachment is a fixed transform, so the body needs no such order.
	BodyComponent->PrimaryComponentTick.RemovePrerequisite(FaceComponent, FaceComponent->PrimaryComponentTick);
	FaceComponent->PrimaryComponentTick.AddPrerequisite(BodyComponent, BodyComponent->PrimaryComponentTick);
	// This actor's tick reads the body's pose of the frame too (the outfit's pose correctives and trim, the cloth blend, the traces) and sets
	// what the face plays: it waits until the body's evaluation (on a worker) is finished. The skinned meshes' ticks are high priority, so the
	// body always takes what the frame before set, and the face, ready together with this tick, still ticks first. Without the order this tick
	// ran before the evaluation was done whenever the game thread got there first: it read the frame before's pose, and the face took this
	// frame's playback (Docs/CYCLE5.md, Integration: 1 to 2 % of frames in cycle 4, 13 % once the controller's frame got cheaper).
	AddTickPrerequisiteComponent(BodyComponent);
	// the bounds: the meshes' own, refitted to every new body (FitBodyBounds)
	BodyComponent->bComponentUseFixedSkelBounds = true;
	FaceComponent->bComponentUseFixedSkelBounds = true;
	BodyComponent->SetVisibility(true);
	bFaceAttached = true;
	// the body's soft tissue, its limb fix and its colliders (MwhLiveSecondary.cpp)
	AttachSecondary();
}

void AMwhLiveFace::FinishBodyEdit()
{
	const double Commit = BodyCommitMs.IsEmpty() ? 0.0 : BodyCommitMs.Last();
	const bool bDrag = LastBodyCommitOp == EMwhBodyOp::ConstraintsEnd || LastBodyCommitOp == EMwhBodyOp::BlendEnd;
	if (bDrag)
	{
		++BodyEditCount;
		AllBodyUpdates.Append(BodyCurrent);
	}
	// (the skin weights follow the commit with a line of their own: MWH_BODY_SKIN_WEIGHTS)
	UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_BODY_EDIT %ls commit_ms=%.1f face_med_ms=%.1f solve_med_ms=%.1f mesh_med_ms=%.1f controls_med_ms=%.1f pose_med_ms=%.1f %ls",
		BodyOpName(LastBodyCommitOp), Commit, Median(BodyFaceMs), Median(BodyPartMs[0]), Median(BodyPartMs[1]), Median(BodyPartMs[2]),
		Median(BodyPartMs[3]), *MwhLive::TimingLine(BodyCurrent));
	if (bDrag)
	{
		BodyCurrent.Reset();
		BodyFaceMs.Reset();
		for (TArray<double>& Part : BodyPartMs)
		{
			Part.Reset();
		}
	}
	if (!IsBodyEditing() && !IsDragging())
	{
		BodyComponent->SetForcedLOD(0);
		FaceComponent->SetForcedLOD(0);
	}
	// on release, as the Creator: the grooms are bound again; the outfit takes the size for this body and is fitted to it
	OnWardrobeCommit(/*bBody*/ true);
}

// ---------------------------------------------------------------------------------------------------------------------
// Edits

bool AMwhLiveFace::StartBodyEdit()
{
	if (BodyStatus != EBodyStatus::Ready || IsBodyEditing() || IsDragging() || bTimingEdit || BodyCommitsInFlight > 0)
	{
		return false;
	}
	BodyCurrent.Reset();
	BodyFaceMs.Reset();
	// only LOD0 follows a drag
	BodyComponent->SetForcedLOD(1);
	FaceComponent->SetForcedLOD(1);
	return true;
}

bool AMwhLiveFace::BeginBodyConstraints()
{
	if (!StartBodyEdit())
	{
		return false;
	}
	bBodyConstraintDrag = true;
	LastBodyActive.Reset();
	LastBodyTargets.Reset();
	for (const FMwhBodyConstraint& C : BodyConstraints)
	{
		LastBodyActive.Add(C.bActive);
		LastBodyTargets.Add(C.bActive ? C.Target : C.Measured);
	}
	EnqueueBody(BodyRequest(EMwhBodyOp::ConstraintsBegin));
	return true;
}

void AMwhLiveFace::UpdateBodyConstraints(const TArray<bool>& Active, const TArray<float>& Targets)
{
	if (!bBodyConstraintDrag || (Active == LastBodyActive && Targets == LastBodyTargets))
	{
		return;
	}
	LastBodyActive = Active;
	LastBodyTargets = Targets;
	FMwhBodyRequest Request = BodyRequest(EMwhBodyOp::ConstraintsUpdate);
	Request.Active = Active;
	Request.Targets = Targets;
	EnqueueBody(MoveTemp(Request));
}

void AMwhLiveFace::EndBodyConstraints()
{
	if (!bBodyConstraintDrag)
	{
		return;
	}
	FMwhBodyRequest Request = BodyRequest(EMwhBodyOp::ConstraintsEnd);
	Request.Active = LastBodyActive;
	Request.Targets = LastBodyTargets;
	EnqueueBody(MoveTemp(Request));
	bBodyConstraintDrag = false;
}

void AMwhLiveFace::SetBodyConstraints(const TArray<bool>& Active, const TArray<float>& Targets)
{
	if (BeginBodyConstraints())
	{
		LastBodyActive = Active;
		LastBodyTargets = Targets;
		EndBodyConstraints();
	}
}

bool AMwhLiveFace::BeginBodyBlend(int32 Region, const TArray<TSharedPtr<const TArray<uint8>>>& States, uint8 Option)
{
	if ((Region != INDEX_NONE && !BodyGizmoWorld.IsValidIndex(Region)) || !StartBodyEdit())
	{
		return false;
	}
	bBodyBlending = true;
	LastBodyBlendWeights.Reset();
	FMwhBodyRequest Request = BodyRequest(EMwhBodyOp::BlendBegin);
	Request.Region = Region;
	Request.BlendStates = States;
	Request.BlendOption = Option;
	EnqueueBody(MoveTemp(Request));
	return true;
}

void AMwhLiveFace::UpdateBodyBlend(const TArray<float>& Weights)
{
	if (!bBodyBlending || Weights == LastBodyBlendWeights)
	{
		return;
	}
	LastBodyBlendWeights = Weights;
	FMwhBodyRequest Request = BodyRequest(EMwhBodyOp::BlendUpdate);
	Request.BlendWeights = Weights;
	EnqueueBody(MoveTemp(Request));
}

void AMwhLiveFace::EndBodyBlend()
{
	if (!bBodyBlending)
	{
		return;
	}
	FMwhBodyRequest Request = BodyRequest(EMwhBodyOp::BlendEnd);
	Request.BlendWeights = LastBodyBlendWeights;
	EnqueueBody(MoveTemp(Request));
	bBodyBlending = false;
}

void AMwhLiveFace::SetBodyType(int32 Type)
{
	FMwhBodyRequest Request = BodyRequest(EMwhBodyOp::SetType);
	Request.BodyType = Type;
	EnqueueBody(MoveTemp(Request));
}

void AMwhLiveFace::ParametricFitBody()
{
	EnqueueBody(BodyRequest(EMwhBodyOp::ParametricFit));
}

void AMwhLiveFace::ResetBody()
{
	EnqueueBody(BodyRequest(EMwhBodyOp::Reset));
}

void AMwhLiveFace::SetBodyGlobalDelta(float Delta)
{
	FMwhBodyRequest Request = BodyRequest(EMwhBodyOp::SetGlobalDelta);
	Request.GlobalDelta = Delta;
	EnqueueBody(MoveTemp(Request));
}

void AMwhLiveFace::RefreshBody()
{
	EnqueueBody(BodyRequest(EMwhBodyOp::Refresh));
}

void AMwhLiveFace::LoadBodyState(const TArray<uint8>& State)
{
	FMwhBodyRequest Request = BodyRequest(EMwhBodyOp::SetState);
	Request.State = MakeShared<TArray<uint8>>(State);
	EnqueueBody(MoveTemp(Request));
}

TArray<uint8> AMwhLiveFace::SerializeBody() const
{
	return BodyModel && BodyStatus == EBodyStatus::Ready ? BodyModel->SerializeCommitted() : TArray<uint8>();
}

// ---------------------------------------------------------------------------------------------------------------------
// Animation

TArray<FString> AMwhLiveFace::GetAnimationNames() const
{
	TArray<FString> Names;
	if (BodyKit)
	{
		for (const FMwhBodyAnimation& A : BodyKit->Animations)
		{
			Names.Add(A.Name);
		}
	}
	return Names;
}

void AMwhLiveFace::PlayAnimation(int32 Index)
{
	if (!BodyKit || !bFaceAttached)
	{
		return;
	}
	AnimationIndex = BodyKit->Animations.IsValidIndex(Index) ? Index : INDEX_NONE;
	AnimationLoad.Reset();
	// (a body clip of its own: the preview's clip, if any, stops)
	PreviewClip = INDEX_NONE;
	WantedPreviewClip = INDEX_NONE;
	PlayingFaceClip = nullptr;
	if (AnimationIndex == INDEX_NONE)
	{
		// the A pose: the rebound reference pose
		PlayingAnimation = nullptr;
		AnimTime = 0.0;
		UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_ANIM none");
		return;
	}
	const FSoftObjectPath Path = BodyKit->Animations[AnimationIndex].Sequence.ToSoftObjectPath();
	auto Start = [this, Path]()
	{
		UAnimSequence* Sequence = Cast<UAnimSequence>(Path.ResolveObject());
		AnimationLoad.Reset();
		if (!Sequence)
		{
			UE_LOGF(LogMwhLiveBody, Warning, "MWH animation %ls is not in this build", *Path.ToString());
			return;
		}
		// the MetaHuman animation instance plays it at the actor's clock (TickAnimation), held while AnimationHoldTime >= 0
		PlayingAnimation = Sequence;
		AnimTime = 0.0;
		bAnimPaused = false;
		NoteBodyPoseSet(/*bCloth*/ false);
		UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_ANIM %ls length=%.2f", *Sequence->GetName(), Sequence->GetPlayLength());
	};
	if (Path.ResolveObject())
	{
		Start();
		return;
	}
	TWeakObjectPtr<AMwhLiveFace> Weak(this);
	AnimationLoad = BodyStreamable().RequestAsyncLoad(Path, FStreamableDelegate::CreateLambda([Weak, Start]()
		{
			if (Weak.IsValid())
			{
				Start();
			}
		}), FStreamableManager::AsyncLoadHighPriority);
}

void AMwhLiveFace::SetAnimationTime(float Seconds)
{
	// held at a time (the preview's clock keeps its place), or playing again from there
	AnimationHoldTime = Seconds;
	if (Seconds >= 0.f)
	{
		AnimTime = Seconds;
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Checks

void AMwhLiveFace::DumpMeshes(const FString& Name) const
{
	const FString Dir = FPaths::ProjectSavedDir() / TEXT("MwhP2");
	for (const bool bBody : { true, false })
	{
		USkeletalMesh* Mesh = bBody ? (BodyKit ? BodyKit->Mesh.Get() : nullptr) : (FaceComponent ? FaceComponent->GetSkeletalMeshAsset() : nullptr);
		FString Report;
		const bool bOk = MwhMesh::DumpLod0(Mesh, Dir / (Name + (bBody ? TEXT("_body") : TEXT("_face"))), Report);
		UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_MESHDUMP name=%ls_%ls ok=%d %ls", *Name, bBody ? TEXT("body") : TEXT("face"), bOk ? 1 : 0, *Report);
	}
}

void AMwhLiveFace::DumpBodyVertices(const FString& Name) const
{
	if (BodyModel && BodyStatus == EBodyStatus::Ready)
	{
		UE_LOGF(LogMwhLiveBody, Display, "%ls", *MwhLive::WriteVertexDump(Name, BodyModel->CommittedVertices()));
	}
}

void AMwhLiveFace::LogSkinWeights(const FString& Tag) const
{
	const FSkeletalMeshRenderData* RenderData = BodyKit && BodyKit->Mesh ? BodyKit->Mesh->GetResourceForRendering() : nullptr;
	if (!RenderData || RenderData->LODRenderData.IsEmpty() || BodyWeightsLod0.IsEmpty())
	{
		UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_SKIN_WEIGHTS tag=%ls none", *Tag);
		return;
	}
	const FSkeletalMeshLODRenderData& Lod = RenderData->LODRenderData[0];
	const FSkinWeightVertexBuffer* Cooked = Lod.GetSkinWeightVertexBuffer();
	if (!Cooked || !Cooked->GetNeedsCPUAccess() || int32(Cooked->GetNumVertices()) != BodyWeightsLod0.Num())
	{
		UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_SKIN_WEIGHTS tag=%ls no CPU copy of the cooked weights", *Tag);
		return;
	}
	double Sum = 0.0;
	float Max = 0.f;
	int32 Over5 = 0;
	for (const FSkelMeshRenderSection& Section : Lod.RenderSections)
	{
		for (uint32 Vertex = Section.BaseVertexIndex; Vertex < Section.BaseVertexIndex + Section.NumVertices; ++Vertex)
		{
			TMap<int32, float> Diff;
			const FSkinWeightInfo C = Cooked->GetVertexSkinWeights(Vertex);
			const FSkelMeshSkinWeightInfo& N = BodyWeightsLod0[Vertex];
			for (int32 I = 0; I < MAX_TOTAL_INFLUENCES; ++I)
			{
				if (C.InfluenceWeights[I] > 0 && Section.BoneMap.IsValidIndex(C.InfluenceBones[I]))
				{
					Diff.FindOrAdd(Section.BoneMap[C.InfluenceBones[I]]) += C.InfluenceWeights[I] / 65535.f;
				}
				if (N.Weights[I] > 0)
				{
					Diff.FindOrAdd(N.Bones[I]) -= N.Weights[I] / 255.f;
				}
			}
			float Total = 0.f;
			for (const TPair<int32, float>& D : Diff)
			{
				Total += FMath::Abs(D.Value);
			}
			Total *= 0.5f;
			Sum += Total;
			Max = FMath::Max(Max, Total);
			Over5 += Total > 0.05f ? 1 : 0;
		}
	}
	// Render vertices split at a UV or normal seam share a position; they must share their weights too, or the seam opens
	// when the body moves
	const FPositionVertexBuffer& Positions = Lod.StaticVertexBuffers.PositionVertexBuffer;
	int32 SplitPairs = 0, NewDiffer = 0, CookedDiffer = 0;
	if (Positions.GetNumVertices() == uint32(BodyWeightsLod0.Num()) && Positions.GetAllowCPUAccess())
	{
		TMap<FVector3f, int32> First;
		for (int32 Vertex = 0; Vertex < BodyWeightsLod0.Num(); ++Vertex)
		{
			const FVector3f P = Positions.VertexPosition(Vertex);
			const int32* Other = First.Find(P);
			if (!Other)
			{
				First.Add(P, Vertex);
				continue;
			}
			++SplitPairs;
			const FSkelMeshSkinWeightInfo& A = BodyWeightsLod0[*Other];
			const FSkelMeshSkinWeightInfo& B = BodyWeightsLod0[Vertex];
			NewDiffer += FMemory::Memcmp(A.Bones, B.Bones, sizeof(A.Bones)) != 0 || FMemory::Memcmp(A.Weights, B.Weights, sizeof(A.Weights)) != 0 ? 1 : 0;
			const FSkinWeightInfo CA = Cooked->GetVertexSkinWeights(*Other);
			const FSkinWeightInfo CB = Cooked->GetVertexSkinWeights(Vertex);
			CookedDiffer += FMemory::Memcmp(&CA, &CB, sizeof(FSkinWeightInfo)) != 0 ? 1 : 0;
		}
	}
	UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_SKIN_WEIGHTS tag=%ls vertices=%d diff_mean=%.4f diff_max=%.4f over_5pct=%d split_pairs=%d split_new_differ=%d split_cooked_differ=%d",
		*Tag, BodyWeightsLod0.Num(), Sum / FMath::Max(1, BodyWeightsLod0.Num()), Max, Over5, SplitPairs, NewDiffer, CookedDiffer);
}

void AMwhLiveFace::LogSeam(const FString& Tag) const
{
	if (!BodyModel || !Model || BodyStatus != EBodyStatus::Ready)
	{
		return;
	}
	// the combined mesh starts with the head's vertices: a body vertex mapped below the head's count is a neck seam vertex,
	// where the face's head vertex of that index must meet the body
	const TArray<FVector3f>& Face = Model->CommittedVertices();
	const TArray<FVector3f>& Body = BodyModel->CommittedVertices();
	const int32 HeadStart = Model->MeshStart(0);
	const int32 HeadCount = Model->MeshVertexCount(0);
	int32 Pairs = 0;
	double Sum = 0.0;
	float Max = 0.f;
	for (int32 Combined : BodyModel->BodyToCombinedLod0())
	{
		if (Combined < 0 || Combined >= HeadCount || HeadStart == INDEX_NONE || !Face.IsValidIndex(HeadStart + Combined) || !Body.IsValidIndex(Combined))
		{
			continue;
		}
		const float Gap = (Face[HeadStart + Combined] - Body[Combined]).Size();
		Sum += Gap;
		Max = FMath::Max(Max, Gap);
		++Pairs;
	}
	UE_LOGF(LogMwhLiveBody, Display, "UE_RUN MWH_SEAM tag=%ls pairs=%d gap_mean_cm=%.5f gap_max_cm=%.5f", *Tag, Pairs, Pairs ? Sum / Pairs : 0.0, Max);
}

void AMwhLiveFace::LogBones(const FString& Tag) const
{
	// where face and body are posed now: bounds, the LOD each draws, and a few bones as each component has them
	for (const USkeletalMeshComponent* Component : { static_cast<const USkeletalMeshComponent*>(FaceComponent), static_cast<const USkeletalMeshComponent*>(BodyComponent) })
	{
		if (!Component)
		{
			continue;
		}
		FString Line = FString::Printf(TEXT("UE_RUN MWH_BONES tag=%s %s lod=%d bounds=(%.1f %.1f %.1f)+-(%.1f %.1f %.1f)"), *Tag,
			Component == FaceComponent ? TEXT("face") : TEXT("body"), Component->GetPredictedLODLevel(),
			Component->Bounds.Origin.X, Component->Bounds.Origin.Y, Component->Bounds.Origin.Z,
			Component->Bounds.BoxExtent.X, Component->Bounds.BoxExtent.Y, Component->Bounds.BoxExtent.Z);
		// (world space, to 0.001 cm: the look-parity checks compare them with the Creator capture's anchor joints)
		for (const TCHAR* Name : { TEXT("head"), TEXT("neck_01"), TEXT("neck_02"), TEXT("FACIAL_C_FacialRoot"), TEXT("FACIAL_C_Jaw"), TEXT("FACIAL_L_Eye"),
			TEXT("FACIAL_R_Eye"), TEXT("FACIAL_C_NoseTip"), TEXT("FACIAL_L_Ear"), TEXT("FACIAL_R_Ear"), TEXT("FACIAL_C_LipUpper"), TEXT("FACIAL_C_LipLower") })
		{
			if (Component->GetBoneIndex(Name) != INDEX_NONE)
			{
				const FVector At = Component->GetBoneLocation(Name);
				Line += FString::Printf(TEXT(" %s=(%.3f %.3f %.3f)"), Name, At.X, At.Y, At.Z);
			}
		}
		UE_LOGF(LogMwhLiveBody, Display, "%ls", *Line);
	}
}
