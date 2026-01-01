// The body of the live MetaHuman (AMwhLiveFace): loaded on first use, evaluated by the Creator's body core on the face's
// task chain, written into the cooked body mesh, its skeleton rebound (reference pose override) so animation plays on the
// new body, and the face attached to it (leader pose on a matching reference pose).

#include "Animation/AnimSequence.h"
#include "MwhPerf.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StreamableManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/Crc.h"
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
	TAutoConsoleVariable<bool> CVarRingsFollowPose(TEXT("mwh.Body.RingsFollowPose"), true,
		TEXT("Show Measurements: the rings go with the skin they lie on while a clip moves the body; 0: they stay where the body's A pose has them (before)"));

	/** The skinning of the body as it stands now, as the outfit's CPU skin takes it (SkinOutfitAndBodyLod0): each bone's goes from the rebound
	 *  reference pose (component space, where the model's handles and contours are) to the bone's place in the frame shown. (Every frame that shows
	 *  a handle or a ring: a bone's matrix is made only when something asks for it) */
	struct FPosedBodySkin
	{
		FPosedBodySkin(const FReferenceSkeleton& InSkeleton, const TArray<FTransform>& RefPose, const TArray<FTransform>& InPose)
			: Pose(&InPose), Made(false, InSkeleton.GetRawBoneNum())
		{
			const int32 NumBones = InSkeleton.GetRawBoneNum();
			RefCS.SetNum(NumBones);
			Skin.SetNumUninitialized(NumBones);
			for (int32 Bone = 0; Bone < NumBones; ++Bone)
			{
				const int32 Parent = InSkeleton.GetRawParentIndex(Bone);
				RefCS[Bone] = Parent == INDEX_NONE ? RefPose[Bone] : RefPose[Bone] * RefCS[Parent];
			}
		}

		const FMatrix& Of(int32 Bone)
		{
			if (!Made[Bone])
			{
				Skin[Bone] = (RefCS[Bone].Inverse() * (*Pose)[Bone]).ToMatrixWithScale();
				Made[Bone] = true;
			}
			return Skin[Bone];
		}

		/** A point of the rest pose moved with a vertex's skin weights (as it is where the vertex has none) */
		FVector Move(const FSkelMeshSkinWeightInfo& W, const FVector& Local)
		{
			FVector Sum = FVector::ZeroVector;
			double Total = 0.0;
			for (int32 K = 0; K < MAX_TOTAL_INFLUENCES && W.Weights[K] > 0; ++K)
			{
				if (Skin.IsValidIndex(int32(W.Bones[K])))
				{
					Sum += Of(int32(W.Bones[K])).TransformPosition(Local) * double(W.Weights[K]);
					Total += double(W.Weights[K]);
				}
			}
			return Total > 0.0 ? Sum / Total : Local;
		}

	private:
		const TArray<FTransform>* Pose;
		TArray<FTransform> RefCS;
		TArray<FMatrix> Skin;
		TBitArray<> Made;
	};

	/** The vertex nearest to a point, among all or among the given ones (INDEX_NONE: there are none) */
	int32 NearestVertex(const TArray<FVector3f>& Vertices, const FVector& Point, const TArray<int32>* Among = nullptr)
	{
		double Best = TNumericLimits<double>::Max();
		int32 BestVertex = INDEX_NONE;
		const int32 Count = Among ? Among->Num() : Vertices.Num();
		for (int32 K = 0; K < Count; ++K)
		{
			const int32 Vertex = Among ? (*Among)[K] : K;
			const FVector3f& P = Vertices[Vertex];
			const double D = FMath::Square(double(P.X) - Point.X) + FMath::Square(double(P.Y) - Point.Y) + FMath::Square(double(P.Z) - Point.Z);
			if (D < Best)
			{
				Best = D;
				BestVertex = Vertex;
			}
		}
		return BestVertex;
	}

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

	TAutoConsoleVariable<bool> CVarBodyDeltaLive(TEXT("mwh.Body.DeltaLive"), true,
		TEXT("The Global Delta slider moves the body as a measurement's drag does (LOD 0 alone, the garment held) and commits once, when it is let go; 0: every step commits the "
			"whole body, its garments' fits and its hair (before)"));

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

TArray<FVector> AMwhLiveFace::GetBodyGizmoWorldPositions() const
{
	return BodyComponent ? PointsToWorld(BodyGizmoLocal, BodyComponent->GetComponentTransform()) : TArray<FVector>();
}

bool AMwhLiveFace::HasPosedBody() const
{
	if (!BodyComponent || !BodyComponent->IsVisible() || !bFaceAttached || BodyStatus != EBodyStatus::Ready || !BodyKit || !BodyKit->Mesh || BodyRefPose.IsEmpty())
	{
		return false;
	}
	const int32 NumBones = BodyKit->Mesh->GetRefSkeleton().GetRawBoneNum();
	return BodyRefPose.Num() == NumBones && BodyComponent->GetComponentSpaceTransforms().Num() >= NumBones;
}

void AMwhLiveFace::GetPosedGizmoWorldPositions(bool bWithBody, TArray<FVector>& Out) const
{
	const int32 Start = Out.Num();
	Out.Append(GetGizmoWorldPositions());
	if (bWithBody)
	{
		Out.Append(GetBodyGizmoWorldPositions());
	}
	if (!HasPosedBody())
	{
		return;
	}
	const FReferenceSkeleton& Skeleton = BodyKit->Mesh->GetRefSkeleton();
	FPosedBodySkin Skin(Skeleton, BodyRefPose, BodyComponent->GetComponentSpaceTransforms());
	const FTransform& ToWorld = BodyComponent->GetComponentTransform();
	// the face's handles follow the head
	const int32 Head = Skeleton.FindRawBoneIndex(TEXT("head"));
	if (Head != INDEX_NONE)
	{
		const FMatrix& HeadSkin = Skin.Of(Head);
		for (int32 Index = 0; Index < GizmoLocal.Num(); ++Index)
		{
			FVector& Point = Out[Start + Index];
			if (!GizmoLocal[Index].IsZero())
			{
				Point = ToWorld.TransformPosition(HeadSkin.TransformPosition(ToWorld.InverseTransformPosition(Point)));
			}
		}
	}
	// each body handle follows the skin of the body vertex nearest to it (found again only when the handle has moved)
	if (!bWithBody || BodyLod0.IsEmpty() || BodyWeightsLod0.Num() != BodyLod0.Num())
	{
		return;
	}
	if (BodyGizmoVertex.Num() != BodyGizmoLocal.Num())
	{
		BodyGizmoVertex.Init(INDEX_NONE, BodyGizmoLocal.Num());
		BodyGizmoVertexAt.Init(FVector(TNumericLimits<double>::Max() * 0.25), BodyGizmoLocal.Num());
	}
	for (int32 Index = 0; Index < BodyGizmoLocal.Num(); ++Index)
	{
		const FVector& Local = BodyGizmoLocal[Index];
		if (Local.IsZero())
		{
			continue;
		}
		if (BodyGizmoVertex[Index] == INDEX_NONE || FVector::DistSquared(Local, BodyGizmoVertexAt[Index]) > 0.09)
		{
			BodyGizmoVertex[Index] = NearestVertex(BodyLod0, Local);
			BodyGizmoVertexAt[Index] = Local;
		}
		if (BodyWeightsLod0.IsValidIndex(BodyGizmoVertex[Index]))
		{
			Out[Start + GizmoLocal.Num() + Index] = ToWorld.TransformPosition(Skin.Move(BodyWeightsLod0[BodyGizmoVertex[Index]], Local));
		}
	}
}

TArray<TArray<FVector>> AMwhLiveFace::GetBodyContoursWorld() const
{
	TArray<TArray<FVector>> Out;
	if (!BodyComponent || BodyContoursLocal.IsEmpty())
	{
		return Out;
	}
	const FTransform& ToWorld = BodyComponent->GetComponentTransform();
	TOptional<FPosedBodySkin> Skin;
	if (CVarRingsFollowPose.GetValueOnGameThread() && HasPosedBody() && !BodyLod0.IsEmpty() && BodyWeightsLod0.Num() == BodyLod0.Num())
	{
		Skin.Emplace(BodyKit->Mesh->GetRefSkeleton(), BodyRefPose, BodyComponent->GetComponentSpaceTransforms());
	}
	// (the contours are the pinned measurements', in the measurements' order: ApplyBodyState takes both from one update)
	TArray<int32, TInlineAllocator<64>> Pinned;
	for (int32 Index = 0; Index < BodyConstraints.Num(); ++Index)
	{
		if (BodyConstraints[Index].bActive)
		{
			Pinned.Add(Index);
		}
	}
	Out.SetNum(BodyContoursLocal.Num());
	for (int32 Contour = 0; Contour < BodyContoursLocal.Num(); ++Contour)
	{
		const TArray<FVector>& Local = BodyContoursLocal[Contour];
		const TArray<int32>* Vertices = nullptr;
		if (Skin.IsSet() && !Local.IsEmpty() && Pinned.IsValidIndex(Contour))
		{
			TArray<int32>& Found = BodyContourVertex.FindOrAdd(Pinned[Contour]);
			if (Found.Num() != Local.Num())
			{
				// (the vertices round the ring first, then the nearest of those to each point: a ring has some 200 points, the body tens of thousands
				// of vertices)
				const FBox Near = FBox(Local).ExpandBy(3.0);
				TArray<int32> Among;
				for (int32 Vertex = 0; Vertex < BodyLod0.Num(); ++Vertex)
				{
					if (Near.IsInsideOrOn(FVector(BodyLod0[Vertex])))
					{
						Among.Add(Vertex);
					}
				}
				Found.Reset(Local.Num());
				for (const FVector& P : Local)
				{
					Found.Add(NearestVertex(BodyLod0, P, Among.IsEmpty() ? nullptr : &Among));
				}
			}
			Vertices = &Found;
		}
		Out[Contour].Reserve(Local.Num());
		for (int32 Point = 0; Point < Local.Num(); ++Point)
		{
			// (the height's line stands in the body's middle axis, on no skin: it stays)
			const bool bOnAxis = FMath::IsNearlyZero(Local[Point].X, 1.0e-3) && FMath::IsNearlyZero(Local[Point].Y, 1.0e-3);
			const bool bMoves = Vertices && !bOnAxis && BodyWeightsLod0.IsValidIndex((*Vertices)[Point]);
			Out[Contour].Add(ToWorld.TransformPosition(bMoves ? Skin->Move(BodyWeightsLod0[(*Vertices)[Point]], Local[Point]) : Local[Point]));
		}
	}
	return Out;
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
	// (the start's character before the models needs the meshes alone: the model's files follow, WarmBodyModel)
	if (MwhWebPrefetch::IsAvailable() && !BodyKitPath.ResolveObject() && !IsEarlyWanted())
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

void AMwhLiveFace::WarmBodyModel()
{
	if (!BodyWarm && !bBodyModelStarted && MwhWebPrefetch::IsAvailable())
	{
		BodyWarm = MwhWebPrefetch::Start(BodyPrefetchSpec(BodyTemplateDir, BodyKitPath, TEXT("body model (ahead)"), 20));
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
	if (IsEarlyWanted() && BodyLayouts.IsEmpty())
	{
		// (the model starts from the cooked buffers: read before the early character's vertices are written into them)
		FString LayoutError;
		if (!MwhMesh::ReadLayouts(BodyKit->Mesh, BodyLayouts, LayoutError))
		{
			BodyLayouts.Reset();
		}
	}
	BodyComponent->SetSkeletalMeshAsset(BodyKit->Mesh);
	BodyComponent->SetForcedLOD(RestingLod());
	FString Error;
	if (!BodyAppearance->Init(BodyComponent, BodyKit->Material, Appearance ? Appearance->GetSkinModel() : nullptr, WornLook().SkinSettings.Skin, Error))
	{
		UE_LOGF(LogMwhLiveBody, Error, "MWH body appearance: %ls", *Error);
	}
	// (the toolbar's Topology or Clay preview chosen before the body arrived)
	if (bTopologyPreview)
	{
		BodyAppearance->SetTopology(true);
	}
	if (bClayForDrag)
	{
		BodyAppearance->SetClay(true);
	}
	// the model starts on the face model's identity (StartBodyModel from Tick, once the face is ready)
}

void AMwhLiveFace::StartBodyModel()
{
	bBodyModelStarted = true;
	TArray<FMwhFaceLodLayout> Layouts = BodyLayouts;   // (kept until the model is up: a Retry starts from them again)
	FString Error;
	if (Layouts.IsEmpty() && !MwhMesh::ReadLayouts(BodyKit->Mesh, Layouts, Error))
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
	BodyLayouts.Empty();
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
	// (the two states as they are then, read on the models' task between that and whatever is asked for next)
	const TSharedRef<FStartBodyStates> States = MakeShared<FStartBodyStates>();
	TWeakObjectPtr<AMwhLiveFace> Weak(this);
	RunModelJob([States](FMwhFaceModel& FaceModel, FMwhBodyModel* StartBody, FMwhFaceRig&)
		{
			States->Face = FaceModel.SerializeCommitted();
			if (StartBody)
			{
				States->Body = StartBody->SerializeCommitted();
			}
		},
		[Weak, States]()
		{
			if (AMwhLiveFace* Self = Weak.Get())
			{
				Self->StartBodyStates = States;
			}
		});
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
	BodyContoursLocal = Update.Contours;
	BodyGizmoLocal.SetNum(Update.Gizmos.Num());
	if (!Update.GizmoNames.IsEmpty())
	{
		BodyGizmoNames = Update.GizmoNames;
	}
	for (int32 Index = 0; Index < Update.Gizmos.Num(); ++Index)
	{
		BodyGizmoLocal[Index] = FVector(Update.Gizmos[Index]);
	}
	if (Update.RefPose.Num() == BodyKit->Mesh->GetRefSkeleton().GetRawBoneNum())
	{
		bool bSamePose = BodyRefPose.Num() == Update.RefPose.Num();
		for (int32 Bone = 0; bSamePose && Bone < BodyRefPose.Num(); ++Bone)
		{
			bSamePose = BodyRefPose[Bone].Equals(Update.RefPose[Bone], 1.e-4f);
		}
		BodySurfaceSerial += bSamePose ? 0 : 1;
		BodyJointsFrame = bSamePose ? BodyJointsFrame : GFrameCounter;
		BodyRefPose = Update.RefPose;
		WaitForOutfitCloth();
		BodyComponent->SetRefPoseOverride(BodyRefPose);
		// the garments skin on the same rebound skeleton
		ForEachOutfitLayer([this](int32) { UpdateOutfitRefPose(); });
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

/** The body's skin weights as its component takes them: per LOD the override's buffer, LOD 0's weights, and that LOD's line (UE_RUN MWH_BODY_WEIGHTS) */
struct FMwhBodyOverride
{
	TArray<TUniquePtr<FSkinWeightVertexBuffer>> Buffers;
	TArray<FSkelMeshSkinWeightInfo> Lod0;
	FString Lod0Fit;
};

void AMwhLiveFace::MakeBodyOverride(const USkeletalMesh& Mesh, FMwhBodyUpdate& Update)
{
	const FSkeletalMeshRenderData* RenderData = Mesh.GetResourceForRendering();
	const FReferenceSkeleton& RefSkeleton = Mesh.GetRefSkeleton();
	TSharedPtr<FMwhBodyOverride> Out = MakeShared<FMwhBodyOverride>();
	Out->Buffers.SetNum(Update.SkinWeights.Num());
	for (int32 Lod = 0; RenderData && Lod < Update.SkinWeights.Num() && Lod < RenderData->LODRenderData.Num(); ++Lod)
	{
		const FSkeletalMeshLODRenderData& LodData = RenderData->LODRenderData[Lod];
		if (Update.SkinWeights[Lod].Num() != int32(LodData.GetNumVertices()))
		{
			continue;
		}
		TArray<FSkelMeshSkinWeightInfo> Weights = Update.SkinWeights[Lod];
		if (Lod == 0)
		{
			Out->Lod0Fit = WeightsVsCookedLod(Weights, LodData, RefSkeleton.GetRawBoneNum());
		}
		MwhMesh::FitWeightsToLod(Weights, LodData, RefSkeleton);
		Out->Buffers[Lod] = MwhMesh::MakeWideSkinWeights(LodData, Weights, int32(LodData.GetVertexBufferMaxBoneInfluences()), /*bAsCooked*/ true);
		if (Lod == 0)
		{
			Out->Lod0 = MoveTemp(Weights);
		}
	}
	Update.Override = Out;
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
		int32 Applied = 0, Ready = 0;
		FMwhLaps Laps(TEXT("body_weights"));
		WaitForOutfitCloth();
		Laps.At(TEXT("wait"));
		uint32 Sum = 0;
		for (int32 Lod = 0; Lod < Update.SkinWeights.Num() && Lod < RenderData->LODRenderData.Num(); ++Lod)
		{
			const FSkeletalMeshLODRenderData& LodData = RenderData->LODRenderData[Lod];
			if (Update.SkinWeights[Lod].Num() != int32(LodData.GetNumVertices()))
			{
				continue;
			}
			TArray<FSkelMeshSkinWeightInfo> Weights;
			// (LOD0's only: the skin model also weights helper and corrective joints that a LOD's section leaves out: the
			// half finger joints, the calf corrective root, neck_01 at the lowest LOD)
			FString Lod0Fit;
			FMwhBodyOverride* const Made = Update.Override.Get();
			if (Made && Made->Buffers.IsValidIndex(Lod) && MwhMesh::GiveSkinWeights(BodyComponent, Lod, MoveTemp(Made->Buffers[Lod])))
			{
				Weights = Lod == 0 ? MoveTemp(Made->Lod0) : TArray<FSkelMeshSkinWeightInfo>();
				Lod0Fit = Made->Lod0Fit;
				++Ready;
			}
			else
			{
				Weights = Update.SkinWeights[Lod];
				Lod0Fit = Lod == 0 ? WeightsVsCookedLod(Weights, LodData, RefSkeleton.GetRawBoneNum()) : FString();
				MwhMesh::FitWeightsToLod(Weights, LodData, RefSkeleton);
				Laps.At(TEXT("to_lod"));
				if (IsOutfitQuick())
				{
					MwhMesh::RetireSkinWeights(BodyComponent, Lod);
				}
				BodyComponent->SetSkinWeightOverride(Lod, Weights);
			}
			Laps.At(TEXT("override"));
			if (const FSkinWeightVertexBuffer* Buffer = FMwhLaps::IsOn() && BodyComponent->LODInfo.IsValidIndex(Lod) ? BodyComponent->LODInfo[Lod].OverrideSkinWeights : nullptr)
			{
				// (the buffers of two runs are the same when this is)
				Sum = FCrc::MemCrc32(Buffer->GetDataVertexBuffer()->GetWeightData(), int32(Buffer->GetDataVertexBuffer()->GetVertexDataSize()), Sum);
				Laps.At(TEXT("sum"));
			}
			if (Lod == 0)
			{
				// (influences past the cooked buffer's count are dropped, bones outside a section's map give their weight to the nearest one
				// it has: a fixed body's own DNA weights need both more than the parametric body's)
				MwhPage::Line(TEXT("UE_RUN MWH_BODY_WEIGHTS lod=0 ") + Lod0Fit);
				BodyWeightsLod0 = MoveTemp(Weights);
				const TArray<FSkelMeshSkinWeightInfo>& Given = Update.SkinWeights[Lod];
				const bool bSameWeights = BodyModelWeightsLod0.Num() == Given.Num()
					&& FMemory::Memcmp(BodyModelWeightsLod0.GetData(), Given.GetData(), Given.Num() * sizeof(FSkelMeshSkinWeightInfo)) == 0;
				BodySurfaceSerial += bSameWeights ? 0 : 1;
				BodyModelWeightsLod0 = Given;
			}
			++Applied;
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_BODY_WEIGHTS_SET lods=%d by_task=%d sum=%08x"), Applied, Ready, Sum));
		Laps.At(TEXT("rest"));
		// the soft tissue skins its handles with the body's own weights
		OnBodyRestChanged(/*bCommitted*/ true);
		Laps.At(TEXT("rest_changed"));
		// a worn outfit takes the body's new skin weights (the Creator's resize graph transfers them onto a rigged outfit)
		if (Applied > 0)
		{
			// (from the skin out: a garment over another is fitted once that one is. The size first when it waits for this: a fit of the size before would be thrown away)
			for (const int32 Layer : MwhWardrobe::LayersFromSkinOut)
			{
				FScopedOutfitLayer Scope(*this, Layer);
				if (OL->bOutfitPickWanted && CanPickOutfitSize())
				{
					PickOutfitSizeForBody();
				}
				else
				{
					LaunchOutfitFit();
				}
			}
		}
		Laps.At(TEXT("fits"));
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
	const bool bDrag = LastBodyCommitOp == EMwhBodyOp::ConstraintsEnd || LastBodyCommitOp == EMwhBodyOp::BlendEnd
		|| (LastBodyCommitOp == EMwhBodyOp::SetGlobalDelta && !BodyFaceMs.IsEmpty());   // (the slider's release; a script's one step has no live ones before it)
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
		BodyComponent->SetForcedLOD(RestingLod());
		FaceComponent->SetForcedLOD(RestingLod());
	}
	// on release, as the Creator: the grooms are bound again; the outfit takes the size for this body and is fitted to it
	OnWardrobeCommit(/*bBody*/ true);
}

// ---------------------------------------------------------------------------------------------------------------------
// Edits

bool AMwhLiveFace::CanStartBodyEdit() const
{
	return BodyStatus == EBodyStatus::Ready && !IsBodyEditing() && !IsDragging() && !bTimingEdit && BodyCommitsInFlight == 0;
}

bool AMwhLiveFace::CanStartBodyConstraints() const
{
	return CanStartBodyEdit() && !bBodyAnswerWaits && !bBodyHeld && !Pending.ContainsByPredicate([](const FMwhLiveRequest& Request) { return Request.Body.IsValid(); });
}

bool AMwhLiveFace::StartBodyEdit()
{
	if (!CanStartBodyEdit())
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
	if (!CanStartBodyConstraints() || !StartBodyEdit())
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
	if ((Region != INDEX_NONE && !BodyGizmoLocal.IsValidIndex(Region)) || !StartBodyEdit())
	{
		return false;
	}
	bBodyBlending = true;
	LastBodyBlendWeights.Reset();
	HeadBlendStates.Reset();
	FMwhBodyRequest Request = BodyRequest(EMwhBodyOp::BlendBegin);
	Request.Region = Region;
	Request.BlendStates = States;
	Request.BlendOption = Option;
	EnqueueBody(MoveTemp(Request));
	return true;
}

void AMwhLiveFace::BlendHeadWithBody(const TArray<TSharedPtr<const TArray<uint8>>>& FaceStates, uint8 Option, bool bSymmetric)
{
	if (bBodyBlending)
	{
		HeadBlendStates = FaceStates;
		HeadBlendOption = Option;
		bHeadBlendSymmetric = bSymmetric;
	}
}

void AMwhLiveFace::UpdateBodyBlend(const TArray<float>& Weights)
{
	// (a press that has not left the circle's middle is no step yet)
	if (!bBodyBlending || Weights == LastBodyBlendWeights || (LastBodyBlendWeights.IsEmpty() && !Weights.ContainsByPredicate([](float W) { return W > 0.f; })))
	{
		return;
	}
	LastBodyBlendWeights = Weights;
	FMwhBodyRequest Request = BodyRequest(EMwhBodyOp::BlendUpdate);
	Request.BlendWeights = Weights;
	Request.HeadBlendStates = HeadBlendStates;
	Request.HeadBlendOption = HeadBlendOption;
	Request.bHeadBlendSymmetric = bHeadBlendSymmetric;
	EnqueueBody(MoveTemp(Request));
}

void AMwhLiveFace::EndBodyBlend()
{
	if (!bBodyBlending)
	{
		return;
	}
	if (LastBodyBlendWeights.IsEmpty())
	{
		// a handle pressed and let go without a move: the body stays as it is, and so do its rig, the hair and the garments
		bBodyBlending = false;
		++EmptyEdits;
		EnqueueBody(BodyRequest(EMwhBodyOp::BlendCancel));
		MwhPage::Line(TEXT("UE_RUN MWH_DRAG_NOTHING body=1"));
		if (!IsDragging())
		{
			BodyComponent->SetForcedLOD(RestingLod());
			FaceComponent->SetForcedLOD(RestingLod());
		}
		return;
	}
	const bool bSameBody = !LastBodyBlendWeights.ContainsByPredicate([](float W) { return W > 0.f; });
	if (bSameBody)
	{
		// (back in the middle before the release: the commit below shows the body it began with again, and there is nothing to undo, as in EndBlend)
		++EmptyEdits;
	}
	// (the same body: the rig it came with stays its own, as in RefreshBody)
	const bool bKeepRig = bSameBody && ImportedBodyRevision == BodyRevision;
	FMwhBodyRequest Request = BodyRequest(EMwhBodyOp::BlendEnd);
	Request.BlendWeights = LastBodyBlendWeights;
	Request.HeadBlendStates = MoveTemp(HeadBlendStates);
	Request.HeadBlendOption = HeadBlendOption;
	Request.bHeadBlendSymmetric = bHeadBlendSymmetric;
	HeadBlendStates.Reset();
	EnqueueBody(MoveTemp(Request));
	ImportedBodyRevision = bKeepRig ? BodyRevision : ImportedBodyRevision;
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
	if (BodyType != MwhBodyTypes::Blendable)
	{
		// (a fixed body is no parametric one: the delta would build the mesh anew from the controls of the body before it, under the fixed type's name)
		MwhPage::Line(TEXT("UE_RUN MWH_BODY_DELTA_REFUSED fixed body"));
		return;
	}
	FMwhBodyRequest Request = BodyRequest(EMwhBodyOp::SetGlobalDelta);
	Request.GlobalDelta = Delta;
	EnqueueBody(MoveTemp(Request));
}

void AMwhLiveFace::BeginBodyDelta()
{
	BodyDeltaWanted.Reset();
	bBodyDeltaDrag = CVarBodyDeltaLive.GetValueOnGameThread() && BodyType == MwhBodyTypes::Blendable && (bBodyDeltaDrag || StartBodyEdit());
}

void AMwhLiveFace::UpdateBodyDelta(float Delta)
{
	if (BodyType != MwhBodyTypes::Blendable || (BodyDeltaWanted.IsSet() && BodyDeltaWanted.GetValue() == Delta))
	{
		return;
	}
	BodyDeltaWanted = Delta;
	if (!CVarBodyDeltaLive.GetValueOnGameThread())
	{
		SetBodyGlobalDelta(Delta);
		return;
	}
	// (pressed while the edit before was still being committed: the drag begins as soon as it can)
	if (!bBodyDeltaDrag && !StartBodyEdit())
	{
		return;
	}
	bBodyDeltaDrag = true;
	FMwhBodyRequest Request = BodyRequest(EMwhBodyOp::GlobalDeltaUpdate);
	Request.GlobalDelta = Delta;
	EnqueueBody(MoveTemp(Request));
}

void AMwhLiveFace::EndBodyDelta()
{
	const bool bDragged = bBodyDeltaDrag;
	bBodyDeltaDrag = false;
	// (not once a fixed body picked before came on under the drag: SetBodyGlobalDelta would refuse it, and the coarse LOD of the drag would stay)
	if (BodyDeltaWanted.IsSet() && CVarBodyDeltaLive.GetValueOnGameThread() && BodyType == MwhBodyTypes::Blendable)
	{
		SetBodyGlobalDelta(BodyDeltaWanted.GetValue());
	}
	else if (bDragged)
	{
		// (pressed and let go in place: nothing to commit, every LOD as before)
		BodyComponent->SetForcedLOD(RestingLod());
		FaceComponent->SetForcedLOD(RestingLod());
	}
	BodyDeltaWanted.Reset();
}

void AMwhLiveFace::RefreshBody()
{
	// (the same body: the rig it came with stays its own)
	const bool bOwnRig = ImportedBodyRevision == BodyRevision;
	EnqueueBody(BodyRequest(EMwhBodyOp::Refresh));
	ImportedBodyRevision = bOwnRig ? BodyRevision : ImportedBodyRevision;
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

bool AMwhLiveFace::TakeStartBodyStates(TArray<uint8>& OutFace, TArray<uint8>& OutBody)
{
	if (!StartBodyStates.IsValid() || StartBodyStates->Face.IsEmpty() || StartBodyStates->Body.IsEmpty())
	{
		return false;
	}
	OutFace = MoveTemp(StartBodyStates->Face);
	OutBody = MoveTemp(StartBodyStates->Body);
	StartBodyStates.Reset();
	return true;
}

FString AMwhLiveFace::TakeBodyProblem()
{
	FString Out = MoveTemp(BodyProblem);
	BodyProblem.Reset();
	return Out;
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
	CancelClipLoad(AnimationLoad);
	// (a body clip of its own: the preview's clip stops, if any, and one that waits for the face's rig or its download does not start after it)
	CancelClipLoad(PreviewClipLoad);
	bPreviewOpening = false;
	// (the A pose picked here while the preview's clip played stops that clip for good, as its own Stop does)
	bPreviewStopped = AnimationIndex == INDEX_NONE && (bPreviewStopped || PreviewClip != INDEX_NONE);
	PreviewClip = INDEX_NONE;
	PreviewFaceClip = INDEX_NONE;
	WantedPreviewClip = INDEX_NONE;
	WantedPreviewFaceClip = INDEX_NONE;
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
		const FString Report = MwhLive::WriteVertexDump(Name, BodyModel->CommittedVertices());   // (not inside a log line: DumpVertices)
		MwhPage::Line(Report);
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
	// (each garment shown: the LOD it draws, its bounds, its leader's, and its feet bones as it is posed: checks of a garment drawn in one view and not another)
	for (int32 Layer = 0; Layer < MwhWardrobe::NumOutfitLayers; ++Layer)
	{
		const USkeletalMeshComponent* Component = OutfitLayers[Layer].OutfitComponent;
		if (!Component || !Component->GetSkinnedAsset())
		{
			continue;
		}
		const USkinnedMeshComponent* Leader = Component->LeaderPoseComponent.Get();
		FString Line = FString::Printf(TEXT("UE_RUN MWH_BONES tag=%s outfit%d=%s lod=%d visible=%d rendered=%d bounds=(%.1f %.1f %.1f)+-(%.1f %.1f %.1f) leader=%s leader_lod=%d"),
			*Tag, Layer, *Component->GetSkinnedAsset()->GetName(), Component->GetPredictedLODLevel(), Component->IsVisible() ? 1 : 0,
			Component->WasRecentlyRendered(0.2f) ? 1 : 0, Component->Bounds.Origin.X, Component->Bounds.Origin.Y, Component->Bounds.Origin.Z,
			Component->Bounds.BoxExtent.X, Component->Bounds.BoxExtent.Y, Component->Bounds.BoxExtent.Z, Leader ? *Leader->GetName() : TEXT("-"),
			Leader ? Leader->GetPredictedLODLevel() : -1);
		for (const TCHAR* Name : { TEXT("foot_l"), TEXT("foot_r") })
		{
			if (Component->GetBoneIndex(Name) != INDEX_NONE)
			{
				const FVector At = Component->GetBoneLocation(Name);
				Line += FString::Printf(TEXT(" %s=(%.1f %.1f %.1f)"), Name, At.X, At.Y, At.Z);
			}
		}
		UE_LOGF(LogMwhLiveBody, Display, "%ls", *Line);
	}
}
