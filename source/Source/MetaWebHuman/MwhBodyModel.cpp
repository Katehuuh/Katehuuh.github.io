#include "MwhBodyModel.h"

#include "CoreGlobals.h"
#include "DNAReader.h"
#include "DNAUtils.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "MetaHumanBodyType.h"
#include "MetaHumanCoreTechMeshUtils.h"
#include "MetaHumanRigEvaluatedState.h"
#include "Misc/Paths.h"
#include "MwhBodyTypes.h"
#include "MwhDnaIO.h"
#include "MwhMeshBuffers.h"
#include "MwhPage.h"
#include "MwhMetaHumanCharacterBodyIdentity.h"
#include "MwhMetaHumanCharacterIdentity.h"
#include "MwhStateCheck.h"
#include "MwhUtil.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhBodyModel, Log, All);

namespace
{
	using FBodyIdentity = FMetaHumanCharacterBodyIdentity;
	using FBodyState = FMetaHumanCharacterBodyIdentity::FState;

	using MwhUtil::DnaToMesh;
	using MwhUtil::Fnv1a64;
	using MwhUtil::MsSince;
	using MwhUtil::ToBuffer;

	EMwhBodyBlendOptions BlendOption(uint8 Option)
	{
		return Option == 0 ? EMwhBodyBlendOptions::Skeleton : Option == 1 ? EMwhBodyBlendOptions::Shape : EMwhBodyBlendOptions::Both;
	}

	EMetaHumanBodyType ToCoreType(int32 BodyType)
	{
		return BodyType >= 0 && BodyType < MwhBodyTypes::NumFixed ? EMetaHumanBodyType(BodyType) : EMetaHumanBodyType::BlendableBody;
	}

	static_assert(MwhBodyTypes::NumFixed == int32(EMetaHumanBodyType::BlendableBody), "the byte of a blendable body's state");

	/** The body type a serialized state carries: FState::Serialize appends it as one byte after the core's state */
	int32 SerializedBodyType(const TArray<uint8>& State)
	{
		return !State.IsEmpty() && State.Last() < uint8(EMetaHumanBodyType::BlendableBody) ? int32(State.Last()) : MwhBodyTypes::Blendable;
	}

	TAutoConsoleVariable<int32> CVarFitJoints(TEXT("mwh.Body.FitJoints"), 1,
		TEXT("The skeleton the parametric fit of a fixed body gets: 1 the body model's own joints for the fitted shape, as a body made with the model has them (its mesh at rest is the same); 0 every joint of the fixed skeleton, as the Creator's fit takes them"));
	TAutoConsoleVariable<float> CVarFitVertexDeltas(TEXT("mwh.Body.FitVertexDeltas"), 1.f,
		TEXT("How much of what the model's shapes cannot reach of the fixed body's mesh (its vertex deltas) the parametric fit keeps: 1 all (the fixed body's shape at rest); less bends more like a body made with the model and moves the shape at rest (0.5: 0.4 cm at p95 on Vivian)"));

	/** A vertex's influences (mesh bone, weight): the strongest, renormalised, in 8 bits that add up to 255 */
	FSkelMeshSkinWeightInfo PackInfluences(TArray<TPair<int32, float>, TInlineAllocator<16>>& Influences)
	{
		Influences.Sort([](const TPair<int32, float>& A, const TPair<int32, float>& B) { return A.Value > B.Value || (A.Value == B.Value && A.Key < B.Key); });
		Influences.SetNum(FMath::Min(Influences.Num(), int32(MAX_TOTAL_INFLUENCES)));
		float Sum = 0.f;
		for (const TPair<int32, float>& I : Influences)
		{
			Sum += I.Value;
		}
		FSkelMeshSkinWeightInfo W;
		if (Influences.IsEmpty() || Sum <= 0.f)
		{
			W.Weights[0] = 255;
			return W;
		}
		int32 Total = 0;
		for (int32 Index = 0; Index < Influences.Num(); ++Index)
		{
			W.Bones[Index] = Influences[Index].Key;
			W.Weights[Index] = uint8(FMath::Clamp(FMath::RoundToInt32(Influences[Index].Value / Sum * 255.f), 0, 255));
			Total += W.Weights[Index];
		}
		// the rounding's remainder goes to the strongest influence
		W.Weights[0] = uint8(FMath::Clamp(int32(W.Weights[0]) + 255 - Total, 0, 255));
		return W;
	}

	/** Distances between two sets of points (cm): mean, 95th percentile, largest */
	FVector3f DistanceStats(TConstArrayView<FVector3f> A, TConstArrayView<FVector3f> B)
	{
		TArray<float> D;
		D.Reserve(FMath::Min(A.Num(), B.Num()));
		double Sum = 0.0;
		for (int32 Index = 0; Index < A.Num() && Index < B.Num(); ++Index)
		{
			D.Add(FVector3f::Distance(A[Index], B[Index]));
			Sum += D.Last();
		}
		if (D.IsEmpty())
		{
			return FVector3f::ZeroVector;
		}
		D.Sort();
		return FVector3f(float(Sum / D.Num()), D[FMath::Min(D.Num() - 1, int32(D.Num() * 0.95f))], D.Last());
	}

	/**
	 * The blendable body fitted to the fixed body it is now. The Creator's fit (SelectLegacyBody) solves the model to the fixed mesh, keeps the
	 * rest as vertex deltas and takes over every joint of the fixed skeleton as joint deltas. The blendable body's skin weights and correctives
	 * (its RBF pose drivers and their helper joints) are the model's, made for the model's skeleton: on the fixed skeleton (Vivian's joints lie
	 * 1.3 cm from the model's on average, 3.6 at most) a raised arm creases the armpit and kinks the shoulder's outline, where a body made with the model stays
	 * smooth. mwh.Body.FitJoints 1 (the default) gives the fitted body the model's own joints for its shape; its mesh at rest is unchanged.
	 */
	void FitFromFixed(FBodyState& State)
	{
		if (State.GetMetaHumanBodyType() == EMetaHumanBodyType::BlendableBody)
		{
			return;
		}
		const double Start = FPlatformTime::Seconds();
		State.SetMetaHumanBodyType(EMetaHumanBodyType::BlendableBody, /*bFitFromLegacy*/ true);
		const bool bModelJoints = CVarFitJoints.GetValueOnAnyThread() != 0;
		const float Deltas = FMath::Clamp(CVarFitVertexDeltas.GetValueOnAnyThread(), 0.f, 1.f);
		// the model's own joints and shape for the fitted body: its deltas scaled to nothing (they scale the joint deltas too)
		FBodyState Model(State);
		Model.SetGlobalDeltaScale(0.f);
		const TArray<FVector3f> FixedJoints = State.GetJointTranslations();
		const TArray<FVector3f> ModelJoints = Model.GetJointTranslations();
		const FVector3f JointGap = DistanceStats(FixedJoints, ModelJoints);
		const FMetaHumanRigEvaluatedState FixedMesh = State.GetVerticesAndVertexNormals();
		const FMetaHumanRigEvaluatedState ModelMesh = Model.GetVerticesAndVertexNormals();
		const FVector3f MeshGap = DistanceStats(FixedMesh.Vertices, ModelMesh.Vertices);
		if (bModelJoints)
		{
			// (SetJointTranslations takes the engine's axes, which GetJointTranslations does not give: Y and Z swapped back)
			TArray<FVector3f> Swapped;
			Swapped.Reserve(ModelJoints.Num());
			for (const FVector3f& Joint : ModelJoints)
			{
				Swapped.Add(FVector3f(Joint.X, Joint.Z, Joint.Y));
			}
			State.SetJointTranslations(Swapped, /*bImportHelperJoints*/ true);
		}
		if (Deltas < 1.f)
		{
			// (the global delta scales the joint deltas too: with the model's joints there are none left to scale)
			State.SetGlobalDeltaScale(Deltas);
		}
		const FVector3f JointsAfter = DistanceStats(State.GetJointTranslations(), ModelJoints);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_BODY_FIT model_joints=%d vertex_deltas=%.2f fixed_vs_model_joints_cm=%.2f/%.2f/%.2f fixed_vs_model_mesh_cm=%.2f/%.2f/%.2f joints_vs_model_after_cm=%.2f/%.2f/%.2f ms=%.0f"),
			bModelJoints ? 1 : 0, Deltas, JointGap.X, JointGap.Y, JointGap.Z, MeshGap.X, MeshGap.Y, MeshGap.Z, JointsAfter.X, JointsAfter.Y, JointsAfter.Z, MsSince(Start)));
	}
}

struct FMwhBodyModel::FImpl
{
	/** Why the last request failed (TakeError) */
	FString Error;
	FMwhBodyModelPaths Paths;
	TSharedPtr<FBodyIdentity> Identity;
	TSharedPtr<FBodyState> State;
	/** The state a slider or blend drag began with (every step restarts from it: the result depends on the controls only) */
	TSharedPtr<FBodyState> DragBegin;
	/** The state the current request evaluates */
	TSharedPtr<FBodyState> Next;
	int32 BlendRegion = INDEX_NONE;
	uint8 BlendOptionValue = 2;
	TArray<TSharedPtr<FBodyState>> BlendStates;
	TMap<TSharedPtr<const TArray<uint8>>, TSharedPtr<FBodyState>> PresetStateCache;
	/** +1, or -1 when the evaluated normals point into the body (checked against the cooked mesh) */
	float NormalSign = 1.0f;
	double ApplyStart = 0.0;
	/** The constraints' ranges of the last commit (a live step measures only: the ranges cost a solve per constraint) */
	TArray<FMwhMetaHumanCharacterBodyConstraint> CommittedConstraints;
	/** The handles' region names went to the game with an earlier update */
	bool bGizmoNamesSent = false;
	/** The Creator's body mesh DNA (the base of the body's StateToDna), read when a rig first asks for the body's DNA */
	TSharedPtr<IDNAReader> ArchetypeDna;

	struct FLod
	{
		bool bValid = false;
		bool bHighPrecisionTangents = false;
		/** Per render vertex: index into the evaluated vertex array (every LOD of the combined mesh), or -1 */
		TArray<int32> Flat;
		/** Per render vertex: its vertex in the body DNA's mesh of that LOD (DnaSkinWeights) */
		TArray<int32> DnaVertex;
		/** The body model's LOD this render LOD maps to (its vertices start at LodOffsets[DnaLod] in the evaluated array) */
		int32 DnaLod = INDEX_NONE;
		TArray<FVector3f> TangentX;
		TArray<float> BinormalSign;
		TArray<FVector3f> Positions;
		TArray<uint8> PackedTangents;
	};
	TArray<FLod> Lods;
	TArray<int32> LodOffsets;

	/** The rebound skeleton: DNA joints -> bones, the cooked reference pose the joints not in the DNA keep */
	TArray<int32> JointToBone;
	TArray<int32> JointParents;
	FSkeletonLayout Skeleton;
	TArray<FTransform> CookedComponentPose;

	/** The state a slider or blend drag starts from: the committed one; a fixed body has no parametric model, so a drag on
	 *  it starts from its parametric fit, made once here (several seconds) rather than at every step */
	TSharedPtr<FBodyState> BeginEdit() const
	{
		TSharedPtr<FBodyState> Begin = MakeShared<FBodyState>(*State);
		if (Begin->GetMetaHumanBodyType() != EMetaHumanBodyType::BlendableBody)
		{
			const double Start = FPlatformTime::Seconds();
			FitFromFixed(*Begin);
			UE_LOGF(LogMwhBodyModel, Display, "MWH body edit starts from the fixed body's parametric fit (%.0f ms)", MsSince(Start));
		}
		return Begin;
	}
};

FMwhBodyModel::FMwhBodyModel()
	: Impl(MakeUnique<FImpl>())
{
}

FMwhBodyModel::~FMwhBodyModel() = default;

bool FMwhBodyModel::Init(const FMwhBodyModelPaths& Paths, const TSharedPtr<FMetaHumanCharacterIdentity>& FaceIdentity, const UMwhBodyMap& Map,
	TArray<FMwhFaceLodLayout>&& Layouts, FSkeletonLayout&& Skeleton, FString& OutError)
{
	const double Start = FPlatformTime::Seconds();
	Impl->Paths = Paths;
	Impl->Identity = MakeShared<FBodyIdentity>();
	// no legacy folder: the fixed bodies are read one at a time when first picked (EnsureLegacyBody)
	if (!Impl->Identity->Init(Paths.TemplateDir, Paths.TemplateDir / TEXT("NoLegacyBodies"), FaceIdentity))
	{
		OutError = FString::Printf(TEXT("the body model did not initialise from %s"), *Paths.TemplateDir);
		return false;
	}
	Impl->State = Impl->Identity->CreateState();
	if (!Impl->State)
	{
		OutError = TEXT("the body model made no state");
		return false;
	}
	// the Creator evaluates the body in its A pose, not posed
	Impl->State->SetEvaluatePose(false);
	Report.Add(FString::Printf(TEXT("body_identity_init_s=%.2f joints=%d constraints=%d lod0_combined_vertices=%d"), FPlatformTime::Seconds() - Start,
		Impl->State->GetNumberOfJoints(), Impl->State->GetNumberOfConstraints(), Impl->Identity->GetNumLOD0MeshVertices(true)));

	const FMetaHumanRigEvaluatedState Archetype = Impl->State->GetVerticesAndVertexNormals();
	const TArray<int32> PerLod = Impl->State->GetNumVerticesPerLOD();
	const int32 NumEvaluated = Archetype.Vertices.Num();
	for (int32 Lod = 0, Offset = 0; Lod < PerLod.Num(); Offset += PerLod[Lod++])
	{
		Impl->LodOffsets.Add(Offset);
	}

	// Where each body DNA vertex sits in the evaluated array: ask the core with an array whose entries hold their own index
	TArray<FVector3f> Indices;
	Indices.SetNumUninitialized(NumEvaluated);
	for (int32 Index = 0; Index < NumEvaluated; ++Index)
	{
		Indices[Index] = FVector3f(float(Index), 0.0f, 0.0f);
	}

	const int32 NumLods = FMath::Min(Layouts.Num(), Map.Lods.Num());
	Impl->Lods.SetNum(Layouts.Num());
	for (int32 LodIndex = 0; LodIndex < NumLods; ++LodIndex)
	{
		const FMwhFaceLodVertexMap& LodMap = Map.Lods[LodIndex];
		FMwhFaceLodLayout& Layout = Layouts[LodIndex];
		FImpl::FLod& Lod = Impl->Lods[LodIndex];
		if (LodMap.NumRenderVertices != Layout.NumVertices || LodMap.DnaMesh.Num() != Layout.NumVertices || LodMap.DnaVertex.Num() != Layout.NumVertices)
		{
			Report.Add(FString::Printf(TEXT("body lod%d SKIPPED: the cooked LOD has %d vertices, the map %d"), LodIndex, Layout.NumVertices, LodMap.NumRenderVertices));
			continue;
		}
		Lod.bHighPrecisionTangents = Layout.bHighPrecisionTangents;
		if (Layout.PackedTangents.Num() != Layout.NumVertices * MwhMesh::TangentStride(Layout.bHighPrecisionTangents))
		{
			Report.Add(FString::Printf(TEXT("body lod%d SKIPPED: tangent buffer of %d bytes for %d vertices"), LodIndex, Layout.PackedTangents.Num(), Layout.NumVertices));
			continue;
		}
		Lod.Flat.SetNumUninitialized(Layout.NumVertices);
		Lod.DnaVertex = LodMap.DnaVertex;
		int32 Mapped = 0;
		float MaxError = 0.0f;
		for (int32 Vertex = 0; Vertex < Layout.NumVertices; ++Vertex)
		{
			const int32 DnaLod = LodMap.DnaMesh[Vertex];
			const int32 DnaVertex = LodMap.DnaVertex[Vertex];
			if (DnaLod < 0 || DnaLod >= PerLod.Num() || DnaVertex < 0)
			{
				Lod.Flat[Vertex] = INDEX_NONE;
				continue;
			}
			// GetVertex hands the vertex back Z up: X carries the index
			const int32 Flat = FMath::RoundToInt32(Impl->State->GetVertex(Indices, DnaLod, DnaVertex).X);
			if (Flat < 0 || Flat >= NumEvaluated)
			{
				Lod.Flat[Vertex] = INDEX_NONE;
				continue;
			}
			Lod.Flat[Vertex] = Flat;
			Lod.DnaLod = DnaLod;
			++Mapped;
			MaxError = FMath::Max(MaxError, (DnaToMesh(Archetype.Vertices[Flat]) - Layout.Positions[Vertex]).GetAbsMax());
		}
		Lod.TangentX = MoveTemp(Layout.TangentX);
		Lod.BinormalSign = MoveTemp(Layout.BinormalSign);
		Lod.Positions = MoveTemp(Layout.Positions);
		Lod.PackedTangents = MoveTemp(Layout.PackedTangents);
		Lod.bValid = true;
		Report.Add(FString::Printf(TEXT("body lod%d vertices=%d mapped=%d model_vs_cooked_max_cm=%.4f"), LodIndex, Lod.Flat.Num(), Mapped, MaxError));
	}

	// The evaluated normals must point the way the cooked ones do (outwards)
	if (Impl->Lods.IsValidIndex(0) && Impl->Lods[0].bValid)
	{
		const FImpl::FLod& Lod = Impl->Lods[0];
		double Sum = 0.0;
		for (int32 Vertex = 0; Vertex < Lod.Flat.Num(); ++Vertex)
		{
			if (Lod.Flat[Vertex] != INDEX_NONE)
			{
				Sum += FVector3f::DotProduct(MwhMesh::CookedNormal(Lod.PackedTangents.GetData(), Lod.bHighPrecisionTangents, Vertex),
					DnaToMesh(Archetype.VertexNormals[Lod.Flat[Vertex]]).GetSafeNormal());
			}
		}
		Impl->NormalSign = Sum < 0.0 ? -1.0f : 1.0f;
		Report.Add(FString::Printf(TEXT("body normals_vs_cooked_mean_dot=%.4f sign=%.0f"), Sum / FMath::Max(1, Lod.Flat.Num()), Impl->NormalSign));
	}

	// The joints: the DNA's order is the body model's (the Creator maps them the same way onto its body mesh)
	if (Map.JointToBone.Num() != Impl->State->GetNumberOfJoints() || Map.JointParents.Num() != Map.JointToBone.Num())
	{
		OutError = FString::Printf(TEXT("the body map has %d joints, the body model %d"), Map.JointToBone.Num(), Impl->State->GetNumberOfJoints());
		return false;
	}
	Impl->JointToBone = Map.JointToBone;
	Impl->JointParents = Map.JointParents;
	Impl->Skeleton = MoveTemp(Skeleton);
	Impl->CookedComponentPose.SetNum(Impl->Skeleton.RefPose.Num());
	for (int32 Bone = 0; Bone < Impl->Skeleton.RefPose.Num(); ++Bone)
	{
		const int32 Parent = Impl->Skeleton.Parents[Bone];
		Impl->CookedComponentPose[Bone] = Parent == INDEX_NONE ? Impl->Skeleton.RefPose[Bone] : Impl->Skeleton.RefPose[Bone] * Impl->CookedComponentPose[Parent];
	}

	CommittedVerticesData = Archetype.Vertices;
	BodyToCombined = Impl->Identity->GetBodyToCombinedMapping();
	Report.Add(FString::Printf(TEXT("body_model_init_total_s=%.2f evaluated_vertices=%d lods=%d body_lod0_vertices=%d"), FPlatformTime::Seconds() - Start,
		NumEvaluated, PerLod.Num(), BodyToCombined.Num()));
	return true;
}

bool FMwhBodyModel::EnsureLegacyBody(int32 BodyType)
{
	if (BodyType < 0 || BodyType >= MwhBodyTypes::NumFixed)
	{
		return true;
	}
	const EMetaHumanBodyType Type = ToCoreType(BodyType);
	if (Impl->Identity->HasLegacyBody(Type))
	{
		return true;
	}
	const double Start = FPlatformTime::Seconds();
	const bool bOk = Impl->Identity->AddLegacyBody(Type, Impl->Paths.LegacyDir / FString(MwhBodyTypes::FixedName(BodyType)) + TEXT(".dna"));
	UE_LOGF(LogMwhBodyModel, Display, "MWH body fixed type %ls loaded=%d (%.0f ms)", MwhBodyTypes::FixedName(BodyType), bOk ? 1 : 0, MsSince(Start));
	if (!bOk)
	{
		// (its file comes over the network, the first time it is asked for)
		Impl->Error = TEXT("The body could not be loaded: its download did not finish. Check your connection and try again.");
	}
	return bOk;
}

FString FMwhBodyModel::TakeError()
{
	FString Out = MoveTemp(Impl->Error);
	Impl->Error.Reset();
	return Out;
}

TSharedPtr<FMwhBodyUpdate> FMwhBodyModel::Apply(const FMwhBodyRequest& Request)
{
	if (!Impl->State)
	{
		return nullptr;
	}
	Impl->ApplyStart = FPlatformTime::Seconds();
	bool bAllLods = true;
	bool bCommit = true;
	switch (Request.Op)
	{
	case EMwhBodyOp::Refresh:
		Impl->Next = Impl->State;
		break;

	case EMwhBodyOp::ConstraintsBegin:
		Impl->DragBegin = Impl->BeginEdit();
		return nullptr;

	case EMwhBodyOp::ConstraintsUpdate:
	case EMwhBodyOp::ConstraintsEnd:
	{
		bCommit = Request.Op == EMwhBodyOp::ConstraintsEnd;
		bAllLods = bCommit;
		Impl->Next = MakeShared<FBodyState>(Impl->DragBegin ? *Impl->DragBegin : *Impl->State);
		// a fixed body has no parametric model: pinning a measurement makes it blendable again (the Creator's panel only
		// offers the sliders on the blendable body)
		FitFromFixed(*Impl->Next);
		// (the committed constraints give the order; their ranges are not needed here and cost a solve each to get)
		TArray<FMwhMetaHumanCharacterBodyConstraint> Constraints = Impl->CommittedConstraints.IsEmpty() || Impl->Next->GetMetaHumanBodyType() != Impl->State->GetMetaHumanBodyType()
			? Impl->Next->GetBodyConstraints(false) : Impl->CommittedConstraints;
		for (int32 Index = 0; Index < Constraints.Num(); ++Index)
		{
			if (Request.Active.IsValidIndex(Index) && Request.Targets.IsValidIndex(Index))
			{
				Constraints[Index].bIsActive = Request.Active[Index];
				Constraints[Index].TargetMeasurement = Request.Targets[Index];
			}
		}
		Impl->Next->EvaluateBodyConstraints(Constraints);
		break;
	}

	case EMwhBodyOp::BlendBegin:
	{
		Impl->DragBegin = Impl->BeginEdit();
		Impl->BlendRegion = Request.Region;
		Impl->BlendOptionValue = Request.BlendOption;
		Impl->BlendStates.Reset();
		// (as the face's: what an earlier blend read of a preset this one does not use goes)
		for (auto It = Impl->PresetStateCache.CreateIterator(); It; ++It)
		{
			if (!Request.BlendStates.Contains(It.Key()))
			{
				It.RemoveCurrent();
			}
		}
		for (const TSharedPtr<const TArray<uint8>>& Serialized : Request.BlendStates)
		{
			TSharedPtr<FBodyState> PresetState;
			if (Serialized.IsValid())
			{
				if (TSharedPtr<FBodyState>* Cached = Impl->PresetStateCache.Find(Serialized))
				{
					PresetState = *Cached;
				}
				// (a body whose file did not load is left out of this blend and asked for again at the next)
				else if (EnsureLegacyBody(SerializedBodyType(*Serialized)))
				{
					PresetState = MakeShared<FBodyState>(*Impl->State);
					if (!PresetState->Deserialize(ToBuffer(*Serialized)))
					{
						PresetState.Reset();
					}
					Impl->PresetStateCache.Add(Serialized, PresetState);
				}
			}
			Impl->BlendStates.Add(PresetState);
		}
		return nullptr;
	}

	case EMwhBodyOp::BlendCancel:
		Impl->DragBegin.Reset();
		Impl->BlendStates.Reset();
		Impl->PresetStateCache.Reset();
		return nullptr;

	case EMwhBodyOp::BlendUpdate:
	case EMwhBodyOp::BlendEnd:
	{
		if (!Impl->DragBegin)
		{
			return nullptr;
		}
		bCommit = Request.Op == EMwhBodyOp::BlendEnd;
		bAllLods = bCommit;
		if (bCommit && !Request.BlendWeights.ContainsByPredicate([](float W) { return W > 0.f; }))
		{
			// (released in the middle, or a mere click on a handle: nothing blended, no Undo step, and a fixed body stays the body it is, not its
			// parametric fit)
			Impl->Next = Impl->State;
			break;
		}
		Impl->Next = MakeShared<FBodyState>(*Impl->DragBegin);
		FitFromFixed(*Impl->Next);
		TArray<TPair<float, const FBodyState*>> Pairs;
		for (int32 Index = 0; Index < Impl->BlendStates.Num(); ++Index)
		{
			if (Impl->BlendStates[Index] && Request.BlendWeights.IsValidIndex(Index))
			{
				Pairs.Add({ Request.BlendWeights[Index], Impl->BlendStates[Index].Get() });
			}
		}
		if (!Pairs.IsEmpty())
		{
			Impl->Next->BlendPresets(Impl->BlendRegion, Pairs, BlendOption(Impl->BlendOptionValue));
		}
		break;
	}

	case EMwhBodyOp::SetType:
		if (!EnsureLegacyBody(Request.BodyType))
		{
			return nullptr;
		}
		Impl->Next = MakeShared<FBodyState>(*Impl->State);
		Impl->Next->SetMetaHumanBodyType(ToCoreType(Request.BodyType));
		break;

	case EMwhBodyOp::ParametricFit:
		Impl->Next = MakeShared<FBodyState>(*Impl->State);
		FitFromFixed(*Impl->Next);
		break;

	case EMwhBodyOp::Reset:
		Impl->Next = MakeShared<FBodyState>(*Impl->State);
		Impl->Next->Reset();
		Impl->Next->SetEvaluatePose(false);
		break;

	case EMwhBodyOp::SetState:
		if (!Request.State.IsValid() || !EnsureLegacyBody(SerializedBodyType(*Request.State)))
		{
			return nullptr;
		}
		Impl->Next = MakeShared<FBodyState>(*Impl->State);
		if (!Impl->Next->Deserialize(ToBuffer(*Request.State)))
		{
			UE_LOGF(LogMwhBodyModel, Warning, "MWH body: the serialized state did not load");
			return nullptr;
		}
		Impl->Next->SetEvaluatePose(false);
		break;

	case EMwhBodyOp::GlobalDeltaUpdate:
	case EMwhBodyOp::SetGlobalDelta:
		bCommit = Request.Op == EMwhBodyOp::SetGlobalDelta;
		bAllLods = bCommit;
		if (Impl->State->GetMetaHumanBodyType() != EMetaHumanBodyType::BlendableBody)
		{
			// (moved while a fixed body picked before was still on its way: that body has no delta, and stays as it is)
			Impl->Next = Impl->State;
			break;
		}
		Impl->Next = MakeShared<FBodyState>(*Impl->State);
		Impl->Next->SetGlobalDeltaScale(Request.GlobalDelta);
		break;

	case EMwhBodyOp::FitToDna:
	{
		Impl->Error.Reset();
		if (Request.TargetVertices.IsValid())
		{
			// From Template: the body's mesh, already in the model's order
			TArray<FVector3f> Target = *Request.TargetVertices;
			if (Target.Num() != Impl->Identity->GetNumLOD0MeshVertices(false))
			{
				Impl->Error = TEXT("The body mesh does not have the MetaHuman body's vertices.");
				return nullptr;
			}
			if (!FitBody(Request, nullptr, MoveTemp(Target)))
			{
				return nullptr;
			}
			break;
		}
		if (!Request.DnaBytes.IsValid())
		{
			return nullptr;
		}
		FString Why;
		const TSharedPtr<IDNAReader> Dna = MwhDna::ReadSource(*Request.DnaBytes, /*bGeometryOnly*/ false, &Why);
		if (!Dna.IsValid())
		{
			Impl->Error = Why;
			return nullptr;
		}
		if (!MwhDna::IsBody(*Dna))
		{
			Impl->Error = FString::Printf(TEXT("This DNA file is not a MetaHuman body (%s)."), *MwhDna::Describe(*Dna));
			return nullptr;
		}
		// The Creator's own way (UMetaHumanCharacterEditorSubsystem::ImportFromBodyDna, "Import Whole Rig": its older FitToBodyDna is deprecated and
		// leaves the head off the body): the DNA's LOD 0 body mesh, as the legacy reader gives it (the engine's Z up), conformed to the body
		// model, a target in the A pose; the joints follow the model's shape.
		// The body DNA of a fixed body type (every legacy character's, and the 66 legacy presets') holds the combined mesh of the Creator's merged
		// head and body (combined_lod0_mesh) and not the body mesh alone: the body's vertices are the combined mesh's at BodyToCombined, the
		// mapping the model keeps and the export used to leave the head out of the GLB.
		const bool bCombined = MwhDna::IsCombinedBody(*Dna);
		uint16 MeshIndex = 0;
		for (uint16 Mesh = 0; Mesh < Dna->GetMeshCount(); ++Mesh)
		{
			if (Dna->GetMeshName(Mesh) == (bCombined ? TEXT("combined_lod0_mesh") : TEXT("body_lod0_mesh")))
			{
				MeshIndex = Mesh;
				break;
			}
		}
		const int32 NumVertices = int32(Dna->GetVertexPositionCount(MeshIndex));
		const int32 Expected = Impl->Identity->GetNumLOD0MeshVertices(bCombined);
		if (NumVertices != Expected)
		{
			Impl->Error = FString::Printf(TEXT("This body DNA has %d vertices in its %s mesh; a MetaHuman body has %d (it is not a MetaHuman body, or one of another topology)."),
				NumVertices, bCombined ? TEXT("combined head and body") : TEXT("first"), Expected);
			return nullptr;
		}
		const TArrayView<const float> Xs = Dna->GetVertexPositionXs(MeshIndex), Ys = Dna->GetVertexPositionYs(MeshIndex), Zs = Dna->GetVertexPositionZs(MeshIndex);
		const int32 NumBody = bCombined ? BodyToCombined.Num() : NumVertices;
		TArray<FVector3f> Vertices;
		Vertices.SetNumUninitialized(NumBody);
		for (int32 Vertex = 0; Vertex < NumBody; ++Vertex)
		{
			const int32 At = bCombined ? BodyToCombined[Vertex] : Vertex;
			if (At < 0 || At >= NumVertices)
			{
				Impl->Error = TEXT("This body DNA's combined mesh does not match the MetaHuman body's layout.");
				return nullptr;
			}
			Vertices[Vertex] = FVector3f(Xs[At], Ys[At], Zs[At]);
		}
		if (!FitBody(Request, Dna, MoveTemp(Vertices)))
		{
			return nullptr;
		}
		break;
	}
	}
	return Evaluate(bAllLods, bCommit, Request);
}

bool FMwhBodyModel::FitBody(const FMwhBodyRequest& Request, const TSharedPtr<IDNAReader>& Dna, TArray<FVector3f>&& Vertices)
{
	const double Start = FPlatformTime::Seconds();
	// The head's neck with the body: the combined mesh begins with the head's vertices, and the body's own take their places in it, as the Creator joins
	// the two (GetMeshForBodyConforming)
	TArray<FVector3f> Neck;
	if (Request.NeckVertices.IsValid())
	{
		Neck = *Request.NeckVertices;
	}
	else if (Request.NeckDnaBytes.IsValid())
	{
		FString Why;
		const TSharedPtr<IDNAReader> Head = MwhDna::ReadSource(*Request.NeckDnaBytes, /*bGeometryOnly*/ true, &Why);
		if (!Head.IsValid() || !MwhDna::IsHead(*Head))
		{
			Impl->Error = Head.IsValid() ? FString::Printf(TEXT("The head's DNA file is not a MetaHuman head (%s)."), *MwhDna::Describe(*Head)) : Why;
			return false;
		}
		for (uint32 Vertex = 0; Vertex < Head->GetVertexPositionCount(0); ++Vertex)
		{
			Neck.Add(FVector3f(Head->GetVertexPosition(0, Vertex)));
		}
	}
	if (!Neck.IsEmpty())
	{
		// (a head of another topology leaves places of the combined mesh empty, or takes the body's)
		const int32 NumHead = Neck.Num(), NumCombined = Impl->Identity->GetNumLOD0MeshVertices(true);
		int32 NumBeyond = 0;
		for (const int32 At : BodyToCombined)
		{
			NumBeyond += At >= NumHead ? 1 : 0;
		}
		if (NumHead + NumBeyond != NumCombined || BodyToCombined.Num() != Vertices.Num())
		{
			Impl->Error = FString::Printf(TEXT("The head mesh has %d vertices, not a MetaHuman head's."), NumHead);
			return false;
		}
		Neck.SetNumZeroed(NumCombined);
		for (int32 Vertex = 0; Vertex < BodyToCombined.Num(); ++Vertex)
		{
			if (Neck.IsValidIndex(BodyToCombined[Vertex]))
			{
				Neck[BodyToCombined[Vertex]] = Vertices[Vertex];
			}
		}
		Vertices = MoveTemp(Neck);
	}
	TSharedPtr<FBodyState> Fitted = MakeShared<FBodyState>(*Impl->State);
	if (!Request.bReplaceMesh && !Request.bReplaceJoints)
	{
		if (!Fitted->Conform(Vertices, TArray<FVector3f>(), Request.bTargetInAPose, /*bEstimateJointsFromMesh*/ Request.bDnaEstimateJoints))
		{
			Impl->Error = Dna.IsValid() ? FString::Printf(TEXT("The body in this DNA file could not be fitted to the MetaHuman body model (%s)."), *MwhDna::Describe(*Dna))
				: FString(TEXT("The body mesh could not be fitted to the MetaHuman body model."));
			return false;
		}
	}
	else
	{
		// The Creator's Replace: the state's own mesh and joints give way to the file's, whatever the model can reach. (A fixed body has no mesh of its own to
		// change: its fit has. The fit to the file starts anew and needs none)
		if (!Request.bReplaceFitsFirst)
		{
			FitFromFixed(*Fitted);
		}
		else if (!Fitted->Conform(Vertices, TArray<FVector3f>(), Request.bTargetInAPose, /*bEstimateJointsFromMesh*/ false))
		{
			Impl->Error = TEXT("The body in this file could not be fitted to the MetaHuman body model.");
			return false;
		}
		if (Request.bReplaceMesh)
		{
			// (the global delta scales what the file's mesh has beyond the model: all of it counts)
			Fitted->SetGlobalDeltaScale(1.f);
			if (!Fitted->SetMesh(Vertices, Request.bReplaceFitsHelpers))
			{
				Impl->Error = TEXT("The body's mesh could not be replaced: it does not fit the MetaHuman body's layout.");
				return false;
			}
		}
		if (Request.bReplaceJoints)
		{
			TArray<FVector3f> Translations, Rotations;
			const int32 NumJoints = Dna.IsValid() ? int32(Dna->GetJointCount()) : 0;
			bool bOk = NumJoints > 0 && NumJoints == Fitted->GetNumberOfJoints();
			for (int32 Joint = 0; Joint < NumJoints && bOk; ++Joint)
			{
				bOk = int32(Dna->GetJointParentIndex(uint16(Joint))) < NumJoints;
				// (the reader gives the angles in another order than the engine's: as the Creator's GetJointsForBodyConforming takes them)
				const FVector Angles = Dna->GetNeutralJointRotation(uint16(Joint));
				Rotations.Add(FVector3f(float(FMath::DegreesToRadians(Angles.Z)), float(FMath::DegreesToRadians(Angles.X)), float(FMath::DegreesToRadians(Angles.Y))));
				bOk &= FMath::IsFinite(Rotations.Last().X) && FMath::IsFinite(Rotations.Last().Y) && FMath::IsFinite(Rotations.Last().Z);
			}
			if (bOk)
			{
				Translations = UE::MetaHuman::GetJointWorldTranslations(Dna);
				bOk = !Translations.ContainsByPredicate([](const FVector3f& T) { return T.ContainsNaN(); });
			}
			if (!bOk || Translations.Num() != NumJoints || !Fitted->SetJointTranslations(Translations, Request.bReplaceTakesHelpers)
				|| !Fitted->SetJointRotations(Rotations, Request.bReplaceTakesHelpers))
			{
				Impl->Error = NumJoints == Fitted->GetNumberOfJoints() ? FString(TEXT("The body's joints could not be replaced: those in this file are damaged."))
					: FString::Printf(TEXT("The body's joints could not be replaced: this file has %d, a MetaHuman body has %d."), NumJoints, Fitted->GetNumberOfJoints());
				return false;
			}
		}
	}
	// (the body is the file's own from here on, no fixed one, as ImportFromBodyDna ends: a state with a fixed type gets that type's stock body
	// each time it is loaded, and an Undo, a Redo or an opened file would bring back that one)
	Fitted->SetMetaHumanBodyType(EMetaHumanBodyType::BlendableBody);
	Fitted->SetEvaluatePose(false);
	if (Request.bReplaceJoints)
	{
		// (turning a joint takes its place into its parent's frame and back, which leaves it a rounding off the one the state evaluates to: written and
		// read once, the body is to the bit the one that an Undo, a Redo or an opened file brings back)
		FSharedBuffer Written;
		Fitted->Serialize(Written);
		if (!Fitted->Deserialize(Written))
		{
			Impl->Error = TEXT("The body's joints could not be replaced: the body made of this file cannot be kept.");
			return false;
		}
	}
	UE_LOGF(LogMwhBodyModel, Display, "MWH body %ls: %d vertices, %.0f ms", Request.bReplaceMesh ? TEXT("mesh replaced") : Request.bReplaceJoints ? TEXT("joints replaced") : TEXT("fitted"),
		Vertices.Num(), MsSince(Start));
	Impl->Next = Fitted;
	return true;
}

TSharedPtr<FMwhBodyUpdate> FMwhBodyModel::Evaluate(bool bAllLods, bool bCommit, const FMwhBodyRequest& Request)
{
	const double Start = FPlatformTime::Seconds();
	const double SolveMs = (Start - Impl->ApplyStart) * 1000.0;
	FBodyState& Next = *Impl->Next;
	FMetaHumanRigEvaluatedState Evaluated = Next.GetVerticesAndVertexNormals();
	TSharedRef<FMwhBodyEvaluation> ForFace = MakeShared<FMwhBodyEvaluation>();
	ForFace->ComponentPose = Next.CopyComponentPose();
	ForFace->NumVerticesPerLod = Next.GetNumVerticesPerLOD();
	// (moved, not copied: the render buffers and the commit read them from the face's copy)
	ForFace->Vertices = MoveTemp(Evaluated.Vertices);
	ForFace->Normals = MoveTemp(Evaluated.VertexNormals);
	const TArray<FVector3f>& Vertices = ForFace->Vertices;
	const TArray<FVector3f>& Normals = ForFace->Normals;
	const double MeshEnd = FPlatformTime::Seconds();

	TSharedPtr<FMwhBodyUpdate> Update = MakeShared<FMwhBodyUpdate>();
	Update->Serial = Request.Serial;
	Update->IssuedAt = Request.IssuedAt;
	Update->bAllLods = bAllLods;
	Update->Evaluation = ForFace;
	Update->BodyType = Next.GetMetaHumanBodyType() == EMetaHumanBodyType::BlendableBody ? MwhBodyTypes::Blendable : int32(Next.GetMetaHumanBodyType());
	Update->GlobalDelta = Next.GetGlobalDeltaScale();
	Update->Gizmos = Next.GetRegionGizmos();
	if (!Impl->bGizmoNamesSent)
	{
		Update->GizmoNames = Next.GetRegionGizmoNames();
		Impl->bGizmoNamesSent = true;
	}
	// the constraints: a commit (and the first evaluation) gets their ranges; a live step keeps the committed ranges and
	// takes the pins and targets from the request
	const bool bRanges = bCommit || Impl->CommittedConstraints.IsEmpty();
	if (bRanges)
	{
		Impl->CommittedConstraints = Next.GetBodyConstraints(Request.bScaleRangesWithHeight);
	}
	const TArray<FMwhMetaHumanCharacterBodyConstraint>& Constraints = Impl->CommittedConstraints;
	for (int32 Index = 0; Index < Constraints.Num(); ++Index)
	{
		FMwhBodyConstraint& C = Update->Constraints.AddDefaulted_GetRef();
		C.Name = Constraints[Index].Name;
		const bool bFromRequest = !bRanges && Request.Active.IsValidIndex(Index) && Request.Targets.IsValidIndex(Index);
		C.bActive = bFromRequest ? Request.Active[Index] : Constraints[Index].bIsActive;
		C.Target = bFromRequest ? Request.Targets[Index] : Constraints[Index].TargetMeasurement;
		C.Measured = Next.GetMeasurement(Index);
		C.Min = Constraints[Index].MinMeasurement;
		C.Max = Constraints[Index].MaxMeasurement;
		// (the Creator's Show Measurements draws the pinned ones' contours: UMetaHumanCharacterParametricBodyProperties::ActiveContours)
		if (C.bActive)
		{
			Update->Contours.Add(Next.GetContourVertices(Index));
		}
	}
	const double ControlsEnd = FPlatformTime::Seconds();

	// The rebound skeleton (the Creator's mapping of the DNA's neutral joints onto its body mesh: DNA translations and
	// Euler angles to the mesh's bone space, the DNA's root turned from Y up to Z up); bones not in the DNA keep their
	// cooked component-space transform
	{
		TArray<FTransform> Component = Impl->CookedComponentPose;
		for (int32 Joint = 0; Joint < Impl->JointToBone.Num(); ++Joint)
		{
			const int32 Bone = Impl->JointToBone[Joint];
			if (Bone == INDEX_NONE)
			{
				continue;
			}
			FVector3f T;
			FRotator3f R;
			Next.GetNeutralJointTransform(Joint, T, R);
			const FVector Translation(T.X, -T.Y, T.Z);
			const FRotator Rotation(-R.Yaw, -R.Roll, R.Pitch);
			FTransform Local = FTransform::Identity;
			if (Impl->JointParents[Joint] == Joint)
			{
				Local.SetTranslation(FVector(Translation.X, Translation.Z, -Translation.Y));
				Local.SetRotation(FQuat(FRotator(0.0, 0.0, 90.0)) * FQuat(Rotation));
				Component[Bone] = Local;
			}
			else
			{
				Local.SetTranslation(Translation);
				Local.SetRotation(Rotation.Quaternion());
				const int32 ParentBone = Impl->Skeleton.Parents[Bone];
				Component[Bone] = ParentBone == INDEX_NONE ? Local : Local * Component[ParentBone];
			}
			Component[Bone].NormalizeRotation();
		}
		Update->RefPose.SetNum(Component.Num());
		for (int32 Bone = 0; Bone < Component.Num(); ++Bone)
		{
			const int32 Parent = Impl->Skeleton.Parents[Bone];
			Update->RefPose[Bone] = Parent == INDEX_NONE ? Component[Bone] : Component[Bone].GetRelativeTransform(Component[Parent]);
			Update->RefPose[Bone].NormalizeRotation();
		}
	}
	Update->SolveMs = SolveMs;
	Update->MeshMs = (MeshEnd - Start) * 1000.0;
	Update->ControlsMs = (ControlsEnd - MeshEnd) * 1000.0;
	Update->PoseMs = MsSince(ControlsEnd);
	Update->EvaluateMs = SolveMs + MsSince(Start);

	// The render buffers
	const double BuildStart = FPlatformTime::Seconds();
	Update->Positions.SetNum(Impl->Lods.Num());
	Update->PackedTangents.SetNum(Impl->Lods.Num());
	const int32 LastLod = bAllLods ? Impl->Lods.Num() - 1 : 0;
	for (int32 LodIndex = 0; LodIndex <= LastLod; ++LodIndex)
	{
		FImpl::FLod& Lod = Impl->Lods[LodIndex];
		if (!Lod.bValid)
		{
			continue;
		}
		for (int32 Vertex = 0; Vertex < Lod.Flat.Num(); ++Vertex)
		{
			const int32 Flat = Lod.Flat[Vertex];
			if (Flat == INDEX_NONE)
			{
				continue;
			}
			Lod.Positions[Vertex] = DnaToMesh(Vertices[Flat]);
			const FVector3f Normal = DnaToMesh(Normals[Flat]).GetSafeNormal() * Impl->NormalSign;
			if (!Normal.IsZero())
			{
				MwhMesh::WriteTangentFrame(Lod.PackedTangents.GetData(), Lod.bHighPrecisionTangents, Vertex, Lod.TangentX[Vertex], Lod.BinormalSign[Vertex], Normal);
			}
		}
		Update->Positions[LodIndex] = Lod.Positions;
		Update->PackedTangents[LodIndex] = Lod.PackedTangents;
	}
	Update->BuildMs = MsSince(BuildStart);

	if (bCommit)
	{
		Impl->State = Impl->Next;
		Impl->DragBegin.Reset();
		Impl->BlendStates.Reset();
		// the presets' bodies a blend read (about 6 MB each, up to every preset): read again by the next blend
		Impl->PresetStateCache.Reset();
		CommittedVerticesData = Vertices;
		CommittedJointHash = Fnv1a64(ForFace->ComponentPose.GetData(), ForFace->ComponentPose.Num() * sizeof(FMatrix44f));
	}
	Impl->Next.Reset();
	return Update;
}

TSharedPtr<FMwhBodyUpdate> FMwhBodyModel::CommittedSkinWeights() const
{
	if (!Impl->State)
	{
		return nullptr;
	}
	const double Start = FPlatformTime::Seconds();
	TSharedPtr<FMwhBodyUpdate> Update = MakeShared<FMwhBodyUpdate>();
	BuildSkinWeights(*Update);
	Update->SkinWeightsMs = MsSince(Start);
	return Update;
}

void FMwhBodyModel::BuildSkinWeights(FMwhBodyUpdate& Update) const
{
	// per LOD of the body model: rows are the combined mesh's vertices, columns the joints. A fixed body has its DNA's own
	// weights (the Creator builds its mesh from that DNA); the blendable body has the skin model's
	TArray<TPair<int32, TArray<FFloatTriplet>>> Weights;
	if (!Impl->State->CopyFixedBodyVertexInfluenceWeights(Weights))
	{
		Impl->State->CopyCombinedModelVertexInfluenceWeights(Weights);
	}
	Update.SkinWeights.SetNum(Impl->Lods.Num());
	for (int32 LodIndex = 0; LodIndex < Impl->Lods.Num(); ++LodIndex)
	{
		const FImpl::FLod& Lod = Impl->Lods[LodIndex];
		if (!Lod.bValid || !Weights.IsValidIndex(Lod.DnaLod) || !Impl->LodOffsets.IsValidIndex(Lod.DnaLod))
		{
			continue;
		}
		// the triplets by row
		const int32 Rows = Weights[Lod.DnaLod].Key;
		const TArray<FFloatTriplet>& Triplets = Weights[Lod.DnaLod].Value;
		TArray<int32> Start;
		Start.Init(0, Rows + 1);
		for (const FFloatTriplet& T : Triplets)
		{
			if (T.Row >= 0 && T.Row < Rows)
			{
				++Start[T.Row + 1];
			}
		}
		for (int32 Row = 0; Row < Rows; ++Row)
		{
			Start[Row + 1] += Start[Row];
		}
		TArray<TPair<int32, float>> ByRow;
		ByRow.SetNumUninitialized(Start[Rows]);
		TArray<int32> Fill = Start;
		for (const FFloatTriplet& T : Triplets)
		{
			if (T.Row >= 0 && T.Row < Rows)
			{
				ByRow[Fill[T.Row]++] = { T.Col, T.Value };
			}
		}

		TArray<FSkelMeshSkinWeightInfo>& Out = Update.SkinWeights[LodIndex];
		Out.SetNumZeroed(Lod.Flat.Num());
		const int32 Offset = Impl->LodOffsets[Lod.DnaLod];
		for (int32 Vertex = 0; Vertex < Lod.Flat.Num(); ++Vertex)
		{
			const int32 Row = Lod.Flat[Vertex] - Offset;
			if (Row < 0 || Row >= Rows)
			{
				Out.Reset();
				break;
			}
			// the strongest influences on bones of the mesh, renormalised, in 8 bits that add up to 255
			TArray<TPair<int32, float>, TInlineAllocator<16>> Influences;
			for (int32 Entry = Start[Row]; Entry < Start[Row + 1]; ++Entry)
			{
				const int32 Bone = Impl->JointToBone.IsValidIndex(ByRow[Entry].Key) ? Impl->JointToBone[ByRow[Entry].Key] : INDEX_NONE;
				if (Bone != INDEX_NONE && ByRow[Entry].Value > 0.f)
				{
					Influences.Add({ Bone, ByRow[Entry].Value });
				}
			}
			Out[Vertex] = PackInfluences(Influences);
		}
	}
}

TSharedPtr<FMwhBodyUpdate> FMwhBodyModel::DnaSkinWeights(const IDNAReader& Dna) const
{
	const double Start = FPlatformTime::Seconds();
	TSharedPtr<FMwhBodyUpdate> Update = MakeShared<FMwhBodyUpdate>();
	Update->SkinWeights.SetNum(Impl->Lods.Num());
	for (int32 LodIndex = 0; LodIndex < Impl->Lods.Num(); ++LodIndex)
	{
		const FImpl::FLod& Lod = Impl->Lods[LodIndex];
		if (!Lod.bValid || Lod.DnaLod < 0 || Lod.DnaLod >= int32(Dna.GetMeshCount()))
		{
			continue;
		}
		const uint16 Mesh = uint16(Lod.DnaLod);
		const uint32 NumVertices = Dna.GetSkinWeightsCount(Mesh);
		TArray<FSkelMeshSkinWeightInfo>& Out = Update->SkinWeights[LodIndex];
		Out.SetNumZeroed(Lod.DnaVertex.Num());
		for (int32 Vertex = 0; Vertex < Lod.DnaVertex.Num(); ++Vertex)
		{
			const int32 At = Lod.DnaVertex[Vertex];
			if (At < 0 || uint32(At) >= NumVertices)
			{
				// (the model's stay on this LOD: ApplyBodySkinWeights takes only whole ones)
				Out.Reset();
				break;
			}
			const TArrayView<const float> Values = Dna.GetSkinWeightsValues(Mesh, uint32(At));
			const TArrayView<const uint16> Joints = Dna.GetSkinWeightsJointIndices(Mesh, uint32(At));
			TArray<TPair<int32, float>, TInlineAllocator<16>> Influences;
			for (int32 Entry = 0; Entry < Values.Num() && Entry < Joints.Num(); ++Entry)
			{
				const int32 Bone = Impl->JointToBone.IsValidIndex(Joints[Entry]) ? Impl->JointToBone[Joints[Entry]] : INDEX_NONE;
				if (Bone != INDEX_NONE && FMath::IsFinite(Values[Entry]) && Values[Entry] > 0.f)
				{
					Influences.Add({ Bone, Values[Entry] });
				}
			}
			Out[Vertex] = PackInfluences(Influences);
		}
	}
	Update->SkinWeightsMs = MsSince(Start);
	return Update;
}

TSharedPtr<IDNAReader> FMwhBodyModel::BuildDna(const FString& ArchetypeDnaFile, FString& OutError)
{
	if (!Impl->State)
	{
		OutError = TEXT("no body state");
		return nullptr;
	}
	const EMetaHumanBodyType Type = Impl->State->GetMetaHumanBodyType();
	if (Type != EMetaHumanBodyType::BlendableBody)
	{
		// a fixed body is its own DNA (the Creator keeps that DNA for a fixed body type)
		const FString File = Impl->Paths.LegacyDir / FString(MwhBodyTypes::FixedName(int32(Type))) + TEXT(".dna");
		TSharedPtr<IDNAReader> Fixed = ReadDNAFromFile(File, EDNADataLayer::All);
		if (!Fixed)
		{
			OutError = TEXT("cannot read ") + FPaths::GetCleanFilename(File);
		}
		return Fixed;
	}
	if (!Archetype(ArchetypeDnaFile, OutError))
	{
		return nullptr;
	}
	return Impl->State->StateToDna(Impl->ArchetypeDna->Unwrap());
}

const IDNAReader* FMwhBodyModel::Archetype(const FString& ArchetypeDnaFile, FString& OutError)
{
	if (!Impl->ArchetypeDna)
	{
		Impl->ArchetypeDna = ReadDNAFromFile(ArchetypeDnaFile, EDNADataLayer::All);
		if (!Impl->ArchetypeDna)
		{
			OutError = TEXT("cannot read the archetype body DNA ") + FPaths::GetCleanFilename(ArchetypeDnaFile);
		}
	}
	return Impl->ArchetypeDna.Get();
}

void FMwhBodyModel::CopyCombinedWeights(TArray<TPair<int32, TArray<FFloatTriplet>>>& Out) const
{
	if (Impl->State)
	{
		Impl->State->CopyCombinedModelVertexInfluenceWeights(Out);
	}
}

FMwhFaceModel::FChecksum FMwhBodyModel::Checksum() const
{
	FMwhFaceModel::FChecksum Out = FMwhFaceModel::FChecksum::Of(CommittedVerticesData);
	// the joints count too: a body is the same only with the same skeleton
	Out.Hash = Fnv1a64(&CommittedJointHash, sizeof(CommittedJointHash), Out.Hash);
	return Out;
}

bool FMwhBodyModel::CanDeserialize(const TArray<uint8>& State, bool* bOutOwnShape)
{
	// (looked over first: the core uses the sizes and the counts of a state as they are)
	if (State.IsEmpty() || !Impl->State || !MwhStateCheck::BodyFits(State, SerializeCommitted()) || !EnsureLegacyBody(SerializedBodyType(State)))
	{
		return false;
	}
	// (the core logs "stream does not contain a MHC body state" for garbage and still answers true: a state that loaded writes itself out as it
	//  came in, as the round trip of a saved character shows, a copy that kept the committed state does not. But for rounding: SameBody)
	auto ComesBack = [this](const TArray<uint8>& Bytes)
	{
		const TSharedPtr<FBodyState> Copy = MakeShared<FBodyState>(*Impl->State);
		if (!Copy->Deserialize(ToBuffer(Bytes)))
		{
			return false;
		}
		FSharedBuffer Written;
		Copy->Serialize(Written);
		return Written.GetSize() == uint64(Bytes.Num()) && (FMemory::Memcmp(Written.GetData(), Bytes.GetData(), Bytes.Num()) == 0
			|| MwhStateCheck::SameBody(TConstArrayView<uint8>(static_cast<const uint8*>(Written.GetData()), Bytes.Num()), Bytes));
	};
	if (ComesBack(State))
	{
		return true;
	}
	// A fixed type over a shape of its own (a body from DNA put on over a fixed one, as earlier versions saved it): the core loads the type's stock
	// body in its place. Read as a blendable body it is the one that was saved
	if (!bOutOwnShape || SerializedBodyType(State) == MwhBodyTypes::Blendable)
	{
		return false;
	}
	TArray<uint8> Own = State;
	Own.Last() = uint8(EMetaHumanBodyType::BlendableBody);
	*bOutOwnShape = ComesBack(Own);
	return *bOutOwnShape;
}

TArray<uint8> FMwhBodyModel::SerializeCommitted() const
{
	TArray<uint8> Out;
	if (Impl->State)
	{
		FSharedBuffer Buffer;
		Impl->State->Serialize(Buffer);
		Out.Append(static_cast<const uint8*>(Buffer.GetData()), int32(Buffer.GetSize()));
	}
	return Out;
}
