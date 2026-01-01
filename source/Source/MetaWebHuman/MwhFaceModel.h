#pragma once

#include "CoreMinimal.h"
#include "Containers/BitArray.h"
#include "MwhCreatorTypes.h"
#include "Templates/SharedPointer.h"

class FMetaHumanCharacterIdentity;
class IDNAReader;
class UMwhFaceVertexMap;

/** The cooked data of one face mesh LOD (read from its render data on the game thread before the model starts) */
struct FMwhFaceLodLayout
{
	int32 NumVertices = 0;
	bool bHighPrecisionTangents = false;
	TArray<FVector3f> Positions;
	/** Cooked tangent X per vertex (a new normal keeps the tangent's direction) and the binormal sign (TangentZ.W) */
	TArray<FVector3f> TangentX;
	TArray<float> BinormalSign;
	/** The cooked tangent buffer bytes, in the render buffer's own layout */
	TArray<uint8> PackedTangents;
};

/** A body evaluation as the face needs it for the neck seam: the body's joints and its combined mesh (head and body) */
struct FMwhBodyEvaluation
{
	/** The body state's component pose (CopyComponentPose), DNA space */
	TArray<FMatrix44f> ComponentPose;
	/** Every LOD of the combined body mesh, DNA space (GetVerticesAndVertexNormals) */
	TArray<FVector3f> Vertices;
	TArray<FVector3f> Normals;
	TArray<int32> NumVerticesPerLod;
};

/** The mesh buffers and handle positions one evaluation produced */
struct FMwhFaceUpdate
{
	/** Per render LOD: the new position and tangent buffer contents; empty arrays leave that LOD as it is */
	TArray<TArray<FVector3f>> Positions;
	TArray<TArray<uint8>> PackedTangents;
	/** Gizmo (sculpt handle) positions in mesh space */
	TArray<FVector3f> Gizmos;
	/** The Creator's Head Sculpt landmarks (its markers: the model's own set, which a visitor adds to and removes from), mesh space */
	TArray<FVector3f> Landmarks;
	/** What a landmark, neck or rotation request found, in plain words for the log ("" when nothing to say) */
	FString Note;
	/** The request changed nothing (a landmark click beside the face): only the note is filled in, nothing is shown or committed */
	bool bNothingChanged = false;
	/** A commit whose every vertex is where the committed face had it (a landmark added): what was made for that face still fits it */
	bool bSameShape = false;
	double EvaluateMs = 0.0;
	double BuildMs = 0.0;
	double IssuedAt = 0.0;
};

enum class EMwhFaceOp : uint8
{
	DragBegin,
	DragUpdate,
	DragEnd,
	Randomize,
	Reset,
	Refresh,
	/** Changes to the committed state (FMwhFaceEdit), evaluated at every LOD */
	Edit,
	/** The Creator's blend tool: a region (or the whole face) moves towards up to three presets by weight */
	BlendBegin,
	BlendUpdate,
	BlendEnd,
	/** The body changed: the face follows it (its joints and the neck seam); live at LOD0, committed at every LOD */
	BodyUpdate,
	BodyCommit,
	/** The committed face shown with per-vertex offsets (a reference rig's blend shapes at a held frame); not committed */
	Reference,
	/** Import: the face fitted to a face DNA (the Creator's From DNA, and the legacy import's migration), committed at every LOD */
	FitToDna,
	/** The Creator's Head Sculpt tool: a landmark added where the pointer's ray meets the face (RayOrigin, RayDirection), or removed
	 *  (Gizmo is the landmark's index); committed at every LOD. A landmark dragged is a DragBegin / DragUpdate / DragEnd with bLandmark */
	LandmarkAdd,
	LandmarkRemove,
	/** The Creator's Align Neck to Body: the neck region reverted to the body's, committed at every LOD */
	ResetNeck,
	/** A step of a look control that is still held (a teeth slider): the committed face with the Edit, shown at LOD0 and not committed; the Edit that
	 *  commits it follows on release */
	EditUpdate,
	/** A drag or a blend that came to nothing: what it began with is let go, and with bRestore the committed face is shown again */
	DragCancel
};

/** What an Edit changes, in the order the Creator applies it when it loads a preset */
struct FMwhFaceEdit
{
	/** Replaces the face by a serialized state (a preset's) */
	TSharedPtr<const TArray<uint8>> State;
	/** Global delta, texture position offset (the high-frequency variant's weight) and head scale */
	bool bSetEvaluation = false;
	FMwhFaceEvaluationSettings Evaluation;
	/** The face texture index's geometry variant */
	bool bSetHighFrequencyVariant = false;
	int32 HighFrequencyVariant = 0;
	bool bSetEyelashes = false;
	EMwhEyelashesType Eyelashes = EMwhEyelashesType::None;
	/** Teeth variants and the show-teeth expression */
	bool bSetTeeth = false;
	FMwhTeethProperties Teeth;
};

struct FMwhFaceRequest
{
	EMwhFaceOp Op = EMwhFaceOp::Refresh;
	/** Edit: nothing but the Teeth tool's shown expression changes (it comes, goes, or its jaw opens further) */
	bool bExpressionOnly = false;
	int32 Gizmo = INDEX_NONE;
	/** Drag offset of the handle in mesh space, already scaled by the drag speed */
	FVector3f Delta = FVector3f::ZeroVector;
	bool bSymmetric = true;
	/** Drag: the handle is a Head Sculpt landmark (Gizmo is its index), moved by Delta; else a region's gizmo, changed as DragMode says
	 *  (the Creator's Move tool modes: 0 position by Delta, 1 rotation by Rotation, 2 scale by ScaleDelta) */
	bool bLandmark = false;
	uint8 DragMode = 0;
	/** DragUpdate in mode 1: the turn since the drag began, degrees about the mesh space's X, Y and Z, right-handed (the model's own sense of
	 *  its Euler angles is measured once, and the turn follows the pointer whatever it is) */
	FVector3f Rotation = FVector3f::ZeroVector;
	/** DragUpdate in mode 2: the scale gained since the drag began */
	float ScaleDelta = 0.f;
	/** LandmarkAdd: the pointer's ray in mesh space */
	FVector3f RayOrigin = FVector3f::ZeroVector;
	FVector3f RayDirection = FVector3f::ForwardVector;
	float Magnitude = 0.5f;
	double IssuedAt = 0.0;
	/** DragCancel: steps of the drag were shown, the committed face takes their place */
	bool bRestore = false;
	/** Edit: the change; requests with the same non-zero key replace each other while queued (a dragged slider) */
	TSharedPtr<const FMwhFaceEdit> Edit;
	uint32 CoalesceKey = 0;
	/** Blend: the presets' serialized states (null entries are empty slots), their weights, the Creator's blend option
	 *  (0 proportions, 1 features, 2 both); Gizmo is the region, INDEX_NONE for every region. BodyUpdate: a blend of every region shown on that body (none:
	 *  no states) */
	TArray<TSharedPtr<const TArray<uint8>>> BlendStates;
	TArray<float> BlendWeights;
	uint8 BlendOption = 2;
	/** BodyUpdate, BodyCommit: the body the face sits on */
	TSharedPtr<const FMwhBodyEvaluation> Body;
	/** Reference: offsets added to the evaluated vertices (DNA mesh, vertex, offset in DNA space) */
	TSharedPtr<const TArray<TTuple<int32, int32, FVector3f>>> VertexOffsets;
	/** FitToDna: the DNA file's bytes (read on the model's task, in the source coordinate system as Epic's import reads it), how the
	 *  fit aligns the head to the DNA's (0 none, 1 translation, 2 rotation and translation, 3 scaling and translation, 4 all three: the
	 *  Creator's From DNA aligns all three, its legacy migration none), and whether the high-frequency detail the DNA carries is dropped */
	TSharedPtr<const TArray<uint8>> DnaBytes;
	uint8 DnaAlignment = 4;   // (255: automatic. An alignment asked for that leaves the head off its body gives way to the automatic one)
	bool bDnaDropHighFrequency = false;
	/** FitToDna: the neck follows the body, now and when the body changes later; off (the Creator's Isolate Head from Body): the head is the file's down to
	 *  its last vertex and no longer follows. The state keeps it, so do Undo and a saved character */
	bool bAdaptNeck = true;
	/** FitToDna from meshes instead of a DNA (From Template): the DNA mesh's index (0 the head, which must be there; 1 teeth, 3 left eye, 4 right eye) and its
	 *  vertices in the DNA's order, engine mesh space, cm. DnaAlignment is as for a DNA, against the head on screen (MwhTemplate::PlaceHead) */
	TSharedPtr<const TMap<int32, TArray<FVector3f>>> TargetParts;
	/** FitToDna: the high-frequency texture variant the state has while the fit runs (INDEX_NONE: as it is). The fit depends on it: Epic's
	 *  migration fits a new character, which has the default, and sets the character's own index afterwards */
	int32 DnaVariantBeforeFit = INDEX_NONE;
};

struct FMwhFaceModelPaths
{
	FString TemplateDir;
	FString FaceDna;
	FString BodyDna;
	/** What the face reads of the default body (WriteBodyFile): applied before the first evaluation, so the first face is the one the
	 *  default body gives it (the Creator always evaluates the face with its body). Empty or missing: the face starts without a body */
	FString DefaultBodyFile;
};

/**
 * The MetaHuman Creator face core behind the live face: the identity model, the committed state, the state a drag
 * started from, and the mapping from the evaluated DNA vertices to the cooked mesh's render vertices.
 * Not thread safe: one call at a time (the live face actor runs every call on one task at a time).
 */
class METAWEBHUMAN_API FMwhFaceModel
{
public:
	FMwhFaceModel();
	~FMwhFaceModel();

	/** Reads the DNA, initialises the identity (seconds), builds the vertex tables and checks them against the cooked mesh */
	bool Init(const FMwhFaceModelPaths& Paths, const UMwhFaceVertexMap& Map, TArray<FMwhFaceLodLayout>&& Layouts, FString& OutError);

	/** Runs one request; returns the mesh update it produced (none for DragBegin) */
	TSharedPtr<FMwhFaceUpdate> Apply(const FMwhFaceRequest& Request);

	struct FChecksum
	{
		int32 Count = 0;
		double Sum = 0.0;     // sum of x + 2y + 3z (as the spike logs it)
		double AbsSum = 0.0;
		uint64 Hash = 0;      // FNV-1a over the float bits

		/** Of some vertices (the body model's adds its joints to the hash) */
		static FChecksum Of(const TArray<FVector3f>& Vertices);
	};
	/** Of the committed state's last full evaluation (all DNA vertices of every LOD, DNA space) */
	FChecksum Checksum() const;
	const TArray<FVector3f>& CommittedVertices() const { return CommittedVerticesData; }
	/** Counts the writes of CommittedVertices: what is computed from them stays good while this is the same */
	int32 CommittedVerticesSerial() const { return CommittedSerial; }

	/** Init report: timings, map check per LOD, the meshes the LOD0-only evaluation keeps live */
	const TArray<FString>& InitReport() const { return Report; }

	/** The committed state, serialized (FState::Serialize) */
	TArray<uint8> SerializeCommitted() const;

	/** Whether a serialized state loads (FState::Deserialize on a copy of the committed one: the model's state is not touched); on the model's thread */
	bool CanDeserialize(const TArray<uint8>& State) const;
	/** Whether a serialized state is laid out as this model's (MwhStateCheck): asked before a state from outside is loaded */
	bool Fits(const TArray<uint8>& State) const;
	/** A serialized state as the model writes it (loaded on a copy and written again: the blocks the model derives, such as its vertices, made anew
	 *  from the rest); false, State untouched, when it does not load. On the model's thread */
	bool RewriteState(TArray<uint8>& State) const;

	/** Why the last request that returned no update failed (FitToDna: the DNA is not a MetaHuman head), in plain words; taken once */
	FString TakeError();

	/** The face identity model (the body model is initialised with it, for the neck seam); null before Init */
	TSharedPtr<FMetaHumanCharacterIdentity> GetIdentity() const;

	/** The archetype face DNA (its meshes' texture coordinates and faces); null before Init */
	const IDNAReader* ArchetypeDna() const;

	/** Where a DNA mesh's vertices start in CommittedVertices (INDEX_NONE if not mapped) and how many it has */
	int32 MeshStart(int32 DnaMesh) const;
	int32 MeshVertexCount(int32 DnaMesh) const;

	/** What the Creator sends its auto-rig for the committed face (InitFaceAutoRigParams): the model coefficients, the
	 *  high-frequency variant (-1 when the global high-frequency scale is off) and the face's global scale */
	struct FRigInputs
	{
		TArray<float> Coefficients;
		int32 HighFrequency = -1;
		float Scale = 1.f;
		FString ModelId;
	};
	bool GetRigInputs(FRigInputs& Out) const;
	/** The committed face's DNA on the archetype face DNA (FState::StateToDna: neutral joints and every LOD's mesh) */
	TSharedPtr<IDNAReader> StateToDna() const;
	/** AlignFaceDNAWithBody in its two steps, so that a rig nobody waits for any more can stop between them (null: it could not be done).
	 *  The first: the body's joints into the face DNA. bFollowBody (Epic's bUpdateDescendentFaceJoints): the face's own joints keep their
	 *  place against the body's joints they hang from (a DNA made on another body); otherwise they keep their place in the world (a DNA
	 *  made from the face as it sits on this body) */
	TSharedPtr<IDNAReader> CopyBodyJointsToFace(const TSharedPtr<IDNAReader>& FaceDna, const IDNAReader& BodyDna, bool bFollowBody = false) const;
	/** The second: the face's skin weights at the neck from the body's (the combined model's weights), and the committed face's vertex
	 *  normals. It neither reads nor changes where the joints are */
	TSharedPtr<IDNAReader> UpdateSkinFromBody(const TSharedPtr<IDNAReader>& FaceDna,
		const TArray<TPair<int32, TArray<struct FFloatTriplet>>>& BodyWeights) const;

	/**
	 * Writes what the face model reads of the body it sits on (the last committed body: its joints, its head vertices and the body
	 * normals the neck seam copies) to a small file that Init can apply before the body is there (FMwhFaceModelPaths::DefaultBodyFile).
	 * The seam's normals are found by evaluating the face once with body normals that carry their own index. Not thread safe (the
	 * model must be idle). False with a reason when no body was committed.
	 */
	bool WriteBodyFile(const FString& Path, FString& OutReport) const;
	/** Reads a file WriteBodyFile wrote into a body evaluation the face takes (null on a bad file) */
	static TSharedPtr<FMwhBodyEvaluation> ReadBodyFile(const FString& Path, FString& OutReport);

private:
	TSharedPtr<FMwhFaceUpdate> Build(const TArray<FVector3f>& Vertices, const TArray<FVector3f>& Normals, bool bAllLods);
	FVector3f DragTarget(const FVector3f& Delta) const;
	/** The first rotation drag: how a turn about a mesh axis is written in the model's Euler angles (see FImpl::RotationComponent) */
	void MeasureRotationMap(int32 Gizmo);

	struct FImpl;
	TUniquePtr<FImpl> Impl;
	TArray<FVector3f> CommittedVerticesData;
	int32 CommittedSerial = 0;
	TArray<FString> Report;
};
