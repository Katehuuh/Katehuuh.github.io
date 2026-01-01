#pragma once

#include "Components/SkinnedMeshComponent.h"
#include "CoreMinimal.h"
#include "MwhRigModel.h"

class FMwhBodyModel;
class FMwhFaceModel;
class FRigLogic;
class IDNAReader;
class UDNA;
class UMwhFaceVertexMap;
class USkeletalMesh;
struct FMwhBodyUpdate;

/** What the rig job needs of the cooked face mesh (read once on the game thread, then only read by the job) */
struct FMwhFaceRigLayout
{
	TArray<FName> BoneNames;
	TArray<int32> Parents;

	struct FSection
	{
		int32 FirstVertex = 0;
		int32 NumVertices = 0;
		/** The section's bones (mesh bone indices) */
		TArray<int32> Bones;
	};
	struct FLod
	{
		/** Per render vertex: its DNA mesh (-1: none) and vertex, from the face's vertex map */
		TArray<int16> DnaMesh;
		TArray<int32> DnaVertex;
		/** Whether the DNA's skin weights apply: the Creator's update (UpdateSkinWeights) changes only vertices whose blue
		 *  vertex colour is set and keeps the mesh's weights elsewhere */
		TBitArray<> FromDna;
		/** The cooked mesh's weights (mesh bones, 8 bits); empty when the cooked buffer has no CPU copy */
		TArray<FSkelMeshSkinWeightInfo> Cooked;
		TArray<FSection> Sections;
		int32 MaxInfluences = 4;
	};
	TArray<FLod> Lods;
	TArray<FString> Notes;

	static bool Read(USkeletalMesh* Mesh, const UMwhFaceVertexMap& Map, FMwhFaceRigLayout& Out, FString& OutError);
};

struct FMwhRigRequest
{
	/** Predict the face's joint behaviour in any case (false: the last prediction is used again when it was made for the face as it is) */
	bool bPredict = true;
	/** Set by the game thread when an edit has come in: the rig stops at its next step and comes back cancelled (none: it runs to its end) */
	TSharedPtr<std::atomic<bool>> Cancelled;
	bool IsCancelled() const { return Cancelled && Cancelled->load(std::memory_order_relaxed); }
	/** The face's reference pose now (its body bones as rebound): the rig's joints are placed from it */
	TArray<FTransform> FaceRefPose;
	/** The DNA holders the rig goes into (created on the game thread and kept alive by the actor; filled by the job) */
	UDNA* FaceDna = nullptr;
	UDNA* BodyDna = nullptr;
	FString ModelDir;
	FString BodyArchetypeDna;
	/** Write the model's inputs and the predicted values (Saved/MwhP6/<tag>_*) for the reference decoder check */
	FString DumpTag;
	/** A reference rig instead of the prediction (a cloud rig's DNA, as the Creator applied it): its joints, skin weights and
	 *  behaviour as they are; its blend shapes are kept for showing a held frame (the face mesh has no morph targets) */
	FString ReferenceDna;
	/** A baked rig's blend shapes (the reference DNA's) as the face mesh's GPU morph targets, driven by RigLogic (Docs/RIG_ROUND.md), not as
	 *  offsets of a held frame */
	bool bMorph = false;
	/** The rigs the character came with (From DNA, Import Whole Rig), as their DNA files' bytes: used as they are instead of the prediction and of the body
	 *  model's own (none: made here). They have passed MwhRigCheck::Fits */
	TSharedPtr<const TArray<uint8>> HeadRigDna;
	TSharedPtr<const TArray<uint8>> BodyRigDna;
};

struct FMwhRigResult
{
	bool bOk = false;
	/** Stopped by the request's Cancelled: nothing of it is to be shown */
	bool bCancelled = false;
	/** The step it was in last (a cancelled rig's: what had to end first) */
	const TCHAR* Step = TEXT("start");
	FString Error;
	/** The face's reference pose with the rig's neutral joints (the Creator's joint update of a JointsOnly rig) */
	TArray<FTransform> FaceRefPose;
	/** Per face LOD: every render vertex's weights (the DNA's where the Creator applies them, the cooked mesh's elsewhere) */
	TArray<TArray<FSkelMeshSkinWeightInfo>> FaceSkinWeights;
	/** The skin weights of the body's own rig (BodyRigDna; null: the body model's stay) */
	TSharedPtr<FMwhBodyUpdate> BodySkinWeights;
	/** The face DNA's raw controls as curve names (CTRL_expressions_*) */
	TArray<FName> ControlCurves;
	bool bBodyDna = false;
	bool bPredicted = false;
	/** How far the face's model inputs are from those the kept prediction was made for: the largest coefficient's difference, and the scale's (-1: none kept) */
	float CoefficientChange = -1.f;
	float ScaleChange = -1.f;
	/** A reference rig's DNA and its RigLogic with blend shapes (for its held-frame blend shapes) */
	TSharedPtr<IDNAReader> Reference;
	TSharedPtr<class FRigLogic> ReferenceRigLogic;
	/** The baked rig's blend shapes as morph targets, to apply on the game thread before the DNA is set on the mesh */
	TSharedPtr<struct FMwhFaceMorphBuild> Morph;
	FString MorphError;
	FMwhRigModel::FStats Predict;
	double StateToDnaMs = 0.0;
	double BehaviourMs = 0.0;
	double BodyDnaMs = 0.0;
	/** The alignment with the body: its joints into the face's DNA, then the neck's skin weights and the normals */
	double JointsMs = 0.0;
	double NeckMs = 0.0;
	double BuildMs = 0.0;
	double FaceDnaInitMs = 0.0;
	double BodyDnaInitMs = 0.0;
	double TotalMs = 0.0;
	TArray<FString> Report;
	/** A baked rig's joints against the face's own (mwh.Rig.BakedCheck), for the page's line */
	FString Check;
};

/**
 * The face rig, made locally as the Creator makes it from a cloud rig: the face state's DNA (StateToDna on the archetype),
 * the predicted joint behaviour written into it (the cloud rig's joint-group layout), aligned with the body
 * (AlignFaceDNAWithBody: the body's joints, then the face's neck skin weights from the body and its vertex normals), then
 * applied as ApplyFaceDNA applies a JointsOnly rig (joints, skin weights, the DNA for RigLogic). The body's DNA
 * (StateToDna of the body state, or a fixed body's own) also drives the body's correctives.
 * Runs on the models' task (it reads both models' committed states).
 */
class METAWEBHUMAN_API FMwhFaceRig
{
public:
	FMwhRigResult Run(const FMwhRigRequest& Request, FMwhFaceModel& Face, FMwhBodyModel* Body, const FMwhFaceRigLayout& Layout);

	/** Export (Docs/IMPORT_EXPORT.md): the face's DNA as the rig makes it (the state's DNA with the predicted joint behaviour, aligned with
	 *  the body) and the body's DNA, without putting them on the meshes. Request names the model's folder and the body archetype DNA. The rigs a character
	 *  came with are given as they are, the head's while its body has not moved it */
	bool BuildDnas(const FMwhRigRequest& Request, FMwhFaceModel& Face, FMwhBodyModel* Body, TSharedPtr<IDNAReader>& OutFaceDna,
		TSharedPtr<IDNAReader>& OutBodyDna, FString& OutError);
	/** The same for a geometry export: no joint behaviour is predicted (the face's DNA has none of this face's own), the rest as above and quick */
	static bool BuildShapeDnas(const FMwhRigRequest& Request, FMwhFaceModel& Face, FMwhBodyModel* Body, TSharedPtr<IDNAReader>& OutFaceDna,
		TSharedPtr<IDNAReader>& OutBodyDna, FString& OutError);
	/** What the rig keeps between rigs: the model's small files and the last prediction */
	int64 ResidentBytes() const { return Model.ResidentBytes() + Values.GetAllocatedSize(); }

	/** The predicted joint behaviour written into a DNA whose every other layer is the base's */
	static TSharedPtr<IDNAReader> WriteJointBehaviour(const IDNAReader& Base, const FMwhRigModel& Model, const TArray<float>& Values, FString& OutError);

	/** A reference rig's blend shapes for control values (raw control curve values by name): each LOD0 mesh vertex's offset
	 *  (DNA mesh, vertex, offset in DNA space), for showing that rig's held frame on a face mesh without morph targets */
	static void ReferenceBlendShapeOffsets(const IDNAReader& Dna, FRigLogic& RigLogic, const TMap<FName, float>& Controls,
		TArray<TTuple<int32, int32, FVector3f>>& OutOffsets);

private:
	/** The prediction in the face state's DNA, aligned with the body (null and OutError on failure) */
	TSharedPtr<IDNAReader> PredictAndAlign(const FMwhRigRequest& Request, FMwhFaceModel& Face, FMwhBodyModel* Body, FMwhRigResult& Result,
		TSharedPtr<IDNAReader>& OutBodyDna, FString& OutError);

	FMwhRigModel Model;
	/** The last prediction (for a face of scale 1), the face it was made for (its model coefficients and high-frequency variant), and the last rig's scale */
	TArray<float> Values;
	TArray<float> ValuesCoefficients;
	int32 ValuesHighFrequency = -1;
	float ValuesScale = 0.f;
};
