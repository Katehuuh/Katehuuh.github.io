#pragma once

#include "Components/SkinnedMeshComponent.h"
#include "CoreMinimal.h"
#include "MwhFaceModel.h"
#include "Templates/SharedPointer.h"

class FMetaHumanCharacterIdentity;
class IDNAReader;
class UMwhBodyMap;

/** One parametric body constraint (the Creator's measurement sliders): its target when active, the measured value, its range */
struct FMwhBodyConstraint
{
	FName Name;
	bool bActive = false;
	float Target = 0.f;
	float Measured = 0.f;
	float Min = 0.f;
	float Max = 0.f;
};

/** The render data and controls one body evaluation produced */
struct FMwhBodyUpdate
{
	int32 Serial = 0;
	bool bAllLods = false;
	/** Per render LOD: the new position and tangent buffer contents; empty arrays leave that LOD as it is */
	TArray<TArray<FVector3f>> Positions;
	TArray<TArray<uint8>> PackedTangents;
	/** The rebound skeleton: local reference pose of every bone of the cooked mesh */
	TArray<FTransform> RefPose;
	/** Region (blend) handles, mesh space */
	TArray<FVector3f> Gizmos;
	/** The model's region name of each handle ("spine_04", "gluteus", "bicep_l", ...), filled by the first evaluation */
	TArray<FString> GizmoNames;
	/** The parametric body's constraints after this evaluation (ranges scaled by height when the panel asks for it) */
	TArray<FMwhBodyConstraint> Constraints;
	/** Show Measurements: the contour (a polyline round the body, mesh space) of each pinned constraint, in the constraints' order */
	TArray<TArray<FVector>> Contours;
	/** Fixed body type index (MwhBodyTypes), INDEX_NONE for the blendable body */
	int32 BodyType = INDEX_NONE;
	float GlobalDelta = 1.f;
	/** The body's skin weights per render LOD (the Creator's skin model predicts them per body; a fixed body has its DNA's),
	 *  a separate update after a commit (CommittedSkinWeights); SkinWeightsMs: getting and mapping them */
	TArray<TArray<FSkelMeshSkinWeightInfo>> SkinWeights;
	double SkinWeightsMs = 0.0;
	/** What the face needs for the neck seam */
	TSharedPtr<const FMwhBodyEvaluation> Evaluation;
	/** EvaluateMs = SolveMs (the request's own work: the constraint solve, the blend, ...) + MeshMs (vertices, normals, joints
	 *  for the face) + ControlsMs (measurements, ranges, handles) + PoseMs (the reference pose) */
	double EvaluateMs = 0.0;
	double SolveMs = 0.0;
	double MeshMs = 0.0;
	double ControlsMs = 0.0;
	double PoseMs = 0.0;
	double BuildMs = 0.0;
	double IssuedAt = 0.0;
};

enum class EMwhBodyOp : uint8
{
	Refresh,
	/** The parametric body: constraint targets (a slider step evaluates LOD0 from the state the drag began with) */
	ConstraintsBegin,
	ConstraintsUpdate,
	ConstraintsEnd,
	/** The blend tool: a body region (or every region) towards up to three presets by weight */
	BlendBegin,
	BlendUpdate,
	BlendEnd,
	/** A fixed body type (MwhBodyTypes index) or the blendable body; ParametricFit: the blendable body fitted to the fixed one */
	SetType,
	ParametricFit,
	Reset,
	/** Replaces the body by a serialized state (a preset's) */
	SetState,
	SetGlobalDelta,
	/** Import: the body fitted to a body DNA (its mesh conformed to the body model), committed at every LOD */
	FitToDna
};

struct FMwhBodyRequest
{
	EMwhBodyOp Op = EMwhBodyOp::Refresh;
	/** Constraints: per constraint (in the model's order) whether it is pinned and its target */
	TArray<bool> Active;
	TArray<float> Targets;
	/** Blend: the region (INDEX_NONE: every region), the presets' serialized body states, weights, option (0 skeleton, 1 shape, 2 both) */
	int32 Region = INDEX_NONE;
	TArray<TSharedPtr<const TArray<uint8>>> BlendStates;
	TArray<float> BlendWeights;
	uint8 BlendOption = 2;
	int32 BodyType = INDEX_NONE;
	TSharedPtr<const TArray<uint8>> State;
	float GlobalDelta = 1.f;
	/** Constraint ranges as the panel shows them */
	bool bScaleRangesWithHeight = true;
	/** Commits: the body model's skin weights follow (an update of their own, after the commit is shown) */
	bool bSkinWeights = true;
	/** FitToDna: the DNA file's bytes (read on the model's task in the source coordinate system) */
	TSharedPtr<const TArray<uint8>> DnaBytes;
	double IssuedAt = 0.0;
	int32 Serial = 0;
};

struct FMwhBodyModelPaths
{
	FString TemplateDir;
	/** Folder of the fixed body DNAs (<type>.dna), loaded one at a time when a type is first picked */
	FString LegacyDir;
};

/**
 * The MetaHuman Creator body core behind the live body: the body identity model (initialised with the face model's
 * identity, for the neck seam), the committed body state, the state a drag began with, and the maps from the evaluated
 * combined mesh to the cooked body mesh's render vertices and from the DNA joints to its bones.
 * Not thread safe: one call at a time (the live face actor runs it on the same task chain as the face model).
 */
class METAWEBHUMAN_API FMwhBodyModel
{
public:
	FMwhBodyModel();
	~FMwhBodyModel();

	/** The cooked mesh's skeleton the rebound reference pose is built on (raw bone poses and parents) */
	struct FSkeletonLayout
	{
		TArray<FTransform> RefPose;
		TArray<int32> Parents;
	};

	/** Reads the model files (seconds; on the web they are fetched now), builds the vertex and joint tables */
	bool Init(const FMwhBodyModelPaths& Paths, const TSharedPtr<FMetaHumanCharacterIdentity>& FaceIdentity, const UMwhBodyMap& Map,
		TArray<FMwhFaceLodLayout>&& Layouts, FSkeletonLayout&& Skeleton, FString& OutError);

	/** Runs one request; returns the update it produced (none for the Begin ops) */
	TSharedPtr<FMwhBodyUpdate> Apply(const FMwhBodyRequest& Request);

	/** Why the last request that returned no update failed (FitToDna: the DNA is not a MetaHuman body), in plain words; taken once */
	FString TakeError();

	/** The committed body's skin weights for every render LOD (an update with SkinWeights only; ~0.2 s: after a commit) */
	TSharedPtr<FMwhBodyUpdate> CommittedSkinWeights() const;

	/** Of the committed state's last evaluation (every LOD of the combined mesh, DNA space) and its joints */
	FMwhFaceModel::FChecksum Checksum() const;
	const TArray<FVector3f>& CommittedVertices() const { return CommittedVerticesData; }
	TArray<uint8> SerializeCommitted() const;
	/** Whether a serialized state loads (FState::Deserialize on a copy of the committed one; a fixed body type's data is loaded as for the state); on the model's thread */
	bool CanDeserialize(const TArray<uint8>& State);
	/** Body DNA vertex (LOD0) -> combined mesh vertex; the combined mesh starts with the head's vertices, so a body vertex that
	 *  maps below the head's vertex count is on the neck seam */
	const TArray<int32>& BodyToCombinedLod0() const { return BodyToCombined; }

	const TArray<FString>& InitReport() const { return Report; }

	/** The committed body's DNA as the Creator makes it: StateToDna of the body state on the archetype body DNA (the
	 *  Creator's body mesh's DNA, read once from ArchetypeDnaFile), or a fixed body's own DNA */
	TSharedPtr<IDNAReader> BuildDna(const FString& ArchetypeDnaFile, FString& OutError);
	/** The committed body's combined (head and body) model skin weights per LOD, as the face's alignment reads them */
	void CopyCombinedWeights(TArray<TPair<int32, TArray<struct FFloatTriplet>>>& Out) const;

private:
	/** Evaluates the state Apply prepared (FImpl::Next): render buffers, reference pose, handles, constraints */
	TSharedPtr<FMwhBodyUpdate> Evaluate(bool bAllLods, bool bCommit, const FMwhBodyRequest& Request);
	/** Loads a fixed body's DNA into the model the first time that type is picked */
	bool EnsureLegacyBody(int32 BodyType);
	/** The committed state's skin weights per render LOD, mapped to the cooked mesh's bones (at most 12 per vertex, 8 bit) */
	void BuildSkinWeights(FMwhBodyUpdate& Update) const;

	struct FImpl;
	TUniquePtr<FImpl> Impl;
	TArray<FVector3f> CommittedVerticesData;
	TArray<int32> BodyToCombined;
	uint64 CommittedJointHash = 0;
	TArray<FString> Report;
};
