#include "MwhFaceModel.h"

#include "Async/TaskGraphInterfaces.h"
#include "CoreGlobals.h"
#include "DNAReader.h"
#include "DNAUtils.h"
#include "HAL/PlatformTLS.h"
#include "HAL/PlatformTime.h"
#include "MetaHumanRigEvaluatedState.h"
#include "Misc/FileHelper.h"
#include "MwhDnaIO.h"
#include "MwhFaceVertexMap.h"
#include "MwhMeshBuffers.h"
#include "MwhMetaHumanCharacterBodyIdentity.h"
#include "MwhMetaHumanCharacterIdentity.h"
#include "MwhStateCheck.h"
#include "MwhTemplateMatch.h"
#include "MwhUtil.h"
#include "Rendering/StaticMeshVertexBuffer.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"

#include <cmath>

DEFINE_LOG_CATEGORY_STATIC(LogMwhFaceModel, Log, All);

namespace
{
	using FIdentityState = FMetaHumanCharacterIdentity::FState;

	using MwhMesh::PackTangents;
	using MwhUtil::DnaToMesh;
	using MwhUtil::MsSince;
	using MwhUtil::ToBuffer;

	TAutoConsoleVariable<FString> CVarNormalsFile(TEXT("mwh.Face.NormalsFile"), TEXT(""),
		TEXT("A check, not a feature: a file of LOD0's static vertex normals (float3 per render vertex, mesh space, the game's vertex order) used in place of the state's."),
		ECVF_Default);

	/** The override's vectors when the file is set and holds one per render vertex; read once per path. */
	const TArray<FVector3f>* NormalsOverride(int32 NumVertices)
	{
		static FCriticalSection Lock;
		static FString LoadedPath;
		static TArray<FVector3f> Loaded;
		FScopeLock Guard(&Lock);
		const FString Path = CVarNormalsFile.GetValueOnAnyThread();
		if (Path.IsEmpty())
		{
			return nullptr;
		}
		if (Path != LoadedPath)
		{
			LoadedPath = Path;
			Loaded.Reset();
			TArray<uint8> Bytes;
			if (FFileHelper::LoadFileToArray(Bytes, *Path) && Bytes.Num() == NumVertices * int32(sizeof(FVector3f)))
			{
				Loaded.SetNumUninitialized(NumVertices);
				FMemory::Memcpy(Loaded.GetData(), Bytes.GetData(), Bytes.Num());
			}
			UE_LOG(LogMwhFaceModel, Display, TEXT("MWH_NORMALS_FILE %s vertices=%d (wanted %d)"), *Path, Loaded.Num(), NumVertices);
		}
		return Loaded.Num() == NumVertices ? &Loaded : nullptr;
	}

	// Inside [Min, Max] the value passes; past the edge the overshoot saturates (tanh), so a handle can be pulled a little
	// beyond its region's box but not far (the behaviour of the Creator's screen-space move tool)
	float SoftClamp(float Value, float Min, float Max, float Softness)
	{
		const float Hard = FMath::Clamp(Value, Min, Max);
		return Hard + float(std::tanh(double(Value - Hard) * Softness));
	}

	void SetAllLods(FIdentityState& State, bool bAllLods)
	{
		FMetaHumanCharacterIdentity::FSettings Settings = State.GetSettings();
		if (Settings.GenerateAssetsAndEvaluateAllLODs() != bAllLods)
		{
			Settings.SetGenerateAssetsAndEvaluateAllLODs(bAllLods);
			State.SetSettings(Settings);
		}
	}

	// Handle bounds as the Creator's move tool asks for them (its region box shrunk by 20 %, grown to hold the current position)
	constexpr float BoundsReduction = 0.2f;
	constexpr float BoundsSoftness = 0.2f;

	// The eyelash variants are stored in the alphabetical order of their names; the types are listed in the UI order
	int32 EyelashesVariantIndex(EMwhEyelashesType Type)
	{
		switch (Type)
		{
		case EMwhEyelashesType::LongCurl: return 0;
		case EMwhEyelashesType::LongSlightCurl: return 1;
		case EMwhEyelashesType::LongThickCurl: return 2;
		case EMwhEyelashesType::ShortFine: return 3;
		case EMwhEyelashesType::ShortSparse: return 4;
		case EMwhEyelashesType::ShortThin: return 5;
		default: return INDEX_NONE;
		}
	}

	// Teeth variant weights: 15 shape options, then the 8 teeth characters the Variation slider walks through
	TArray<float> TeethVariantWeights(const FMwhTeethProperties& T, int32 Count)
	{
		TArray<float> W;
		W.SetNumZeroed(Count);
		if (Count < 23)
		{
			return W;
		}
		auto Pos = [](float V) { return FMath::Clamp(V, 0.f, 1.f); };
		W[0] = Pos(-T.ToothLength);   W[1] = Pos(T.ToothLength);
		W[2] = Pos(-T.ToothSpacing);  W[3] = Pos(T.ToothSpacing);
		W[4] = Pos(-T.UpperShift);    W[5] = Pos(T.UpperShift);
		W[6] = Pos(-T.LowerShift);    W[7] = Pos(T.LowerShift);
		W[8] = Pos(-T.Overbite);      W[9] = Pos(T.Overbite);
		W[10] = T.Overjet;
		W[11] = T.WornDown;
		W[12] = T.Polycanine;
		W[13] = T.RecedingGums;
		W[14] = T.Narrowness;
		// Variation 0..1 over the archetype and 8 characters: between two neighbours (the archetype has no slot)
		constexpr int32 First = 15;
		constexpr int32 Characters = 8;
		const float Position = T.Variation * Characters;
		const float Low = FMath::Floor(Position);
		const float High = Position - Low;
		const int32 LowSlot = int32(Low) + First - 1;
		for (int32 Slot = First; Slot < First + Characters; ++Slot)
		{
			if (Slot == LowSlot && !FMath::IsNearlyZero(1.f - High))
			{
				W[Slot] = 1.f - High;
			}
			else if (Slot == LowSlot + 1 && !FMath::IsNearlyZero(High))
			{
				W[Slot] = High;
			}
		}
		return W;
	}

	void ApplyEdit(const FMwhFaceEdit& Edit, FIdentityState& State)
	{
		if (Edit.State.IsValid())
		{
			State.Deserialize(ToBuffer(*Edit.State));
		}
		if (Edit.bSetEvaluation)
		{
			FMetaHumanCharacterIdentity::FSettings Settings = State.GetSettings();
			Settings.SetGlobalVertexDeltaScale(Edit.Evaluation.GlobalDelta);
			Settings.SetGlobalHighFrequencyScale(Edit.Evaluation.HighFrequencyDelta);
			State.SetSettings(Settings);
		}
		if (Edit.bSetHighFrequencyVariant)
		{
			State.SetHighFrequencyVariant(FMath::Clamp(Edit.HighFrequencyVariant, 0, FMath::Max(0, State.GetNumHighFrequencyVariants() - 1)));
		}
		if (Edit.bSetEvaluation)
		{
			State.SetFaceScale(Edit.Evaluation.HeadScale);
		}
		if (Edit.bSetEyelashes)
		{
			TArray<float> Weights = { 0.f, 0.f, 0.f, 0.f, 0.f, 0.f };
			const int32 Index = EyelashesVariantIndex(Edit.Eyelashes);
			if (Index != INDEX_NONE && State.GetVariantsCount(TEXT("eyelashes")) == Weights.Num())
			{
				Weights[Index] = 1.f;
			}
			State.SetVariant(TEXT("eyelashes"), Weights);
		}
		if (Edit.bSetTeeth)
		{
			const bool bShow = Edit.Teeth.EnableShowTeethExpression;
			TMap<FString, float> Expressions;
			Expressions.Add(TEXT("jaw_open"), bShow ? Edit.Teeth.JawOpen : 0.f);
			Expressions.Add(TEXT("McornerPull_Mstretch_MupperLipRaise_MlowerLipDepress_tgt"), bShow ? 1.f : 0.f);
			State.SetExpressionActivations(Expressions);
			State.SetVariant(TEXT("teeth"), TeethVariantWeights(Edit.Teeth, State.GetVariantsCount(TEXT("teeth"))));
		}
	}

	/** The face follows the body (the Creator's order): the body's joints and its combined mesh, then its normals */
	void ApplyBody(FIdentityState& State, const FMwhBodyEvaluation& Body)
	{
		State.SetBodyJointsAndBodyFaceVertices(Body.ComponentPose, Body.Vertices);
		State.SetBodyVertexNormals(Body.Normals, Body.NumVerticesPerLod);
	}

	/** A copy of Base with a serialized state loaded into it (null when it does not load): the model's own state is not touched */
	TSharedPtr<FIdentityState> LoadedCopy(const FIdentityState& Base, const TArray<uint8>& Bytes)
	{
		const TSharedPtr<FIdentityState> Copy = MakeShared<FIdentityState>(Base);
		return Copy->Deserialize(ToBuffer(Bytes)) ? Copy : nullptr;
	}

	/** The state serialized (FState::Serialize); empty when it writes nothing */
	TArray<uint8> SerializeState(const FIdentityState& State)
	{
		FSharedBuffer Buffer;
		State.Serialize(Buffer);
		if (Buffer.GetSize() > uint64(MAX_int32))
		{
			return TArray<uint8>();
		}
		return TArray<uint8>(static_cast<const uint8*>(Buffer.GetData()), int32(Buffer.GetSize()));
	}
}

struct FMwhFaceModel::FImpl
{
	/** Why the last request failed (TakeError) */
	FString Error;
	TSharedPtr<IDNAReader> FaceReader;
	TSharedPtr<FMetaHumanCharacterIdentity> Identity;
	TSharedPtr<FIdentityState> State;
	TSharedPtr<FIdentityState> DragBegin;
	int32 DragGizmo = INDEX_NONE;
	/** Blend: the presets' states (deserialized once per serialized buffer, kept for the next blend while its slots are the same) and the blend's option */
	TArray<TSharedPtr<FIdentityState>> BlendStates;
	TMap<TSharedPtr<const TArray<uint8>>, TSharedPtr<FIdentityState>> PresetStateCache;
	uint8 BlendOption = 2;
	bool bBlendSymmetric = true;
	/** Reads a blend's presets into BlendStates */
	void ReadBlendStates(const TArray<TSharedPtr<const TArray<uint8>>>& Presets)
	{
		BlendStates.Reset();
		// (what an earlier blend read of a preset that is in no slot now goes: a state is about 2 MB, once as it came and once as it was read)
		for (auto It = PresetStateCache.CreateIterator(); It; ++It)
		{
			if (!Presets.Contains(It.Key()))
			{
				It.RemoveCurrent();
			}
		}
		for (const TSharedPtr<const TArray<uint8>>& Serialized : Presets)
		{
			TSharedPtr<FIdentityState> PresetState;
			if (Serialized.IsValid())
			{
				if (TSharedPtr<FIdentityState>* Cached = PresetStateCache.Find(Serialized))
				{
					PresetState = *Cached;
				}
				else
				{
					// preset states are deserialized into copies of the edited state, so they share its identity model
					PresetState = MakeShared<FIdentityState>(*State);
					if (!PresetState->Deserialize(ToBuffer(*Serialized)))
					{
						PresetState.Reset();
					}
					PresetStateCache.Add(Serialized, PresetState);
				}
			}
			BlendStates.Add(PresetState);
		}
	}
	/** Blends a region of Into (INDEX_NONE: every region) towards those presets */
	void BlendTowards(FIdentityState& Into, int32 Region, const TArray<float>& Weights, uint8 Option, bool bSymmetric) const
	{
		TArray<TPair<float, const FIdentityState*>> Pairs;
		for (int32 Index = 0; Index < BlendStates.Num(); ++Index)
		{
			if (BlendStates[Index] && Weights.IsValidIndex(Index))
			{
				Pairs.Add({ Weights[Index], BlendStates[Index].Get() });
			}
		}
		if (!Pairs.IsEmpty())
		{
			Into.BlendPresets(Region, Pairs, Option == 0 ? EMwhBlendOptions::Proportions : Option == 1 ? EMwhBlendOptions::Features : EMwhBlendOptions::Both, bSymmetric);
		}
	}
	FVector3f DragBeginPosition = FVector3f::ZeroVector;
	FVector3f DragMin = FVector3f::ZeroVector;
	FVector3f DragMax = FVector3f::ZeroVector;
	/** The drag's kind: a Head Sculpt landmark, or a region's gizmo in the Move tool's mode (0 position, 1 rotation, 2 scale) */
	bool bDragLandmark = false;
	uint8 DragMode = 0;
	FVector3f DragBeginRotation = FVector3f::ZeroVector;
	FVector3f DragRotationMin = FVector3f::ZeroVector;
	FVector3f DragRotationMax = FVector3f::ZeroVector;
	float DragBeginScale = 1.f;
	float DragScaleMin = 0.f;
	float DragScaleMax = 1.f;
	/** How a turn about a mesh axis is written in the model's Euler angles (measured once, on the first rotation drag: Rotation[axis] goes to
	 *  Euler component Component[axis] times Sign[axis]); the model's angle order and sense are not assumed */
	bool bRotationMapKnown = false;
	/** What the first rotation drag measured, said with the next update (a Shipping build has no log: the page's console takes the note) */
	FString PendingNote;
	int32 RotationComponent[3] = { 0, 1, 2 };
	float RotationSign[3] = { 1.f, 1.f, 1.f };
	/** +1, or -1 when the evaluated normals point into the head (checked against the cooked mesh) */
	float NormalSign = 1.0f;
	/** The body the committed face sits on (none until the body is loaded); a deserialized or reset state gets it again */
	TSharedPtr<const FMwhBodyEvaluation> CommittedBody;
	/** Per DNA mesh: first index in the evaluated array (INDEX_NONE: unmapped) and vertex count */
	TArray<int32> MeshStarts;
	TArray<int32> MeshCounts;

	struct FLod
	{
		bool bValid = false;
		bool bHighPrecisionTangents = false;
		int32 TangentStride = 0;
		/** Per render vertex: index into the evaluated vertex array, or -1 (the vertex keeps its cooked data) */
		TArray<int32> Flat;
		/** LOD0 only: the vertex's DNA mesh is evaluated by the LOD0-only evaluation (the others are zero there) */
		TArray<bool> LiveInLod0Mode;
		TArray<FVector3f> TangentX;
		TArray<float> BinormalSign;
		/** The buffers as they are on the GPU */
		TArray<FVector3f> Positions;
		TArray<uint8> PackedTangents;
	};
	TArray<FLod> Lods;
};

FMwhFaceModel::FMwhFaceModel()
	: Impl(MakeUnique<FImpl>())
{
}

FMwhFaceModel::~FMwhFaceModel() = default;

bool FMwhFaceModel::Init(const FMwhFaceModelPaths& Paths, const UMwhFaceVertexMap& Map, TArray<FMwhFaceLodLayout>&& Layouts, FString& OutError)
{
	const double Start = FPlatformTime::Seconds();
	Report.Add(FString::Printf(TEXT("thread game=%d id=%u workers=%d"), IsInGameThread() ? 1 : 0, FPlatformTLS::GetCurrentThreadId(),
		FTaskGraphInterface::IsRunning() ? FTaskGraphInterface::Get().GetNumWorkerThreads() : -1));
	// (the reader keeps nothing of the file: its 11 MB go when they are parsed)
	TArray<uint8> FaceDnaBuffer;
	if (!FFileHelper::LoadFileToArray(FaceDnaBuffer, *Paths.FaceDna))
	{
		OutError = FString::Printf(TEXT("cannot read the face DNA %s"), *Paths.FaceDna);
		return false;
	}
	Impl->FaceReader = ReadDNAFromBuffer(&FaceDnaBuffer, EDNADataLayer::All);
	FaceDnaBuffer.Empty();
	if (!Impl->FaceReader.IsValid())
	{
		OutError = TEXT("the face DNA did not parse");
		return false;
	}
	const int32 MeshCount = Impl->FaceReader->GetMeshCount();
	if (Map.DnaMeshNames.Num() != MeshCount)
	{
		OutError = FString::Printf(TEXT("the vertex map was baked for a DNA with %d meshes, this DNA has %d"), Map.DnaMeshNames.Num(), MeshCount);
		return false;
	}
	for (int32 Mesh = 0; Mesh < MeshCount; ++Mesh)
	{
		if (Map.DnaMeshNames[Mesh] != Impl->FaceReader->GetMeshName(uint16(Mesh)))
		{
			OutError = FString::Printf(TEXT("DNA mesh %d is %s, the vertex map expects %s"), Mesh, *Impl->FaceReader->GetMeshName(uint16(Mesh)), *Map.DnaMeshNames[Mesh]);
			return false;
		}
	}

	const double InitStart = FPlatformTime::Seconds();
	Report.Add(FString::Printf(TEXT("dna_read_s=%.2f"), InitStart - Start));
	Impl->Identity = MakeShared<FMetaHumanCharacterIdentity>();
	if (!Impl->Identity->Init(Paths.TemplateDir, Paths.BodyDna, Impl->FaceReader->Unwrap(), EMetaHumanCharacterOrientation::Y_UP))
	{
		OutError = FString::Printf(TEXT("the face model did not initialise from %s"), *Paths.TemplateDir);
		return false;
	}
	Impl->State = Impl->Identity->CreateState();
	Report.Add(FString::Printf(TEXT("identity_init_s=%.2f gizmos=%d"), FPlatformTime::Seconds() - InitStart, Impl->State->NumGizmos()));

	const FMetaHumanRigEvaluatedState Archetype = Impl->State->Evaluate();
	const int32 NumEvaluated = Archetype.Vertices.Num();

	TArray<int32> MeshCounts;
	MeshCounts.SetNumUninitialized(MeshCount);
	for (int32 Mesh = 0; Mesh < MeshCount; ++Mesh)
	{
		MeshCounts[Mesh] = int32(Impl->FaceReader->GetVertexPositionCount(uint16(Mesh)));
	}
	// Where each DNA mesh starts in the evaluated array (joints come first): ask the core with an array whose entries
	// hold their own index
	TArray<int32> MeshStart;
	MeshStart.Init(INDEX_NONE, MeshCount);
	{
		TArray<FVector3f> Indices;
		Indices.SetNumUninitialized(NumEvaluated);
		for (int32 Index = 0; Index < NumEvaluated; ++Index)
		{
			Indices[Index] = FVector3f(float(Index), 0.0f, 0.0f);
		}
		TBitArray<> Used(false, MeshCount);
		for (const FMwhFaceLodVertexMap& Lod : Map.Lods)
		{
			for (int16 Mesh : Lod.DnaMesh)
			{
				if (Mesh >= 0 && Mesh < MeshCount)
				{
					Used[Mesh] = true;
				}
			}
		}
		for (int32 Mesh = 0; Mesh < MeshCount; ++Mesh)
		{
			if (Used[Mesh])
			{
				const int32 First = FMath::RoundToInt32(Impl->State->GetRawVertex(Indices, Mesh, 0).X);
				const int32 Count = MeshCounts[Mesh];
				if (First < 0 || First + Count > NumEvaluated)
				{
					OutError = FString::Printf(TEXT("DNA mesh %d (%s) does not fit the evaluated array (%d + %d > %d)"), Mesh,
						*Map.DnaMeshNames[Mesh], First, Count, NumEvaluated);
					return false;
				}
				MeshStart[Mesh] = First;
			}
		}
		Impl->MeshStarts = MeshStart;
		Impl->MeshCounts = MeshCounts;
	}

	// Which LOD0 meshes the fast (LOD0-only) evaluation fills: evaluate one non-archetype state both ways and compare.
	// The asset meshes (eyelashes, eye shell, lacrimal fluid, ...) are generated in the full evaluation only.
	TBitArray<> LiveMesh(false, MeshCount);
	{
		TSharedPtr<FIdentityState> Probe = MakeShared<FIdentityState>(*Impl->State);
		Probe->Randomize(0.5f);
		const FMetaHumanRigEvaluatedState Full = Probe->Evaluate();
		SetAllLods(*Probe, false);
		const FMetaHumanRigEvaluatedState Fast = Probe->Evaluate();
		FString Live;
		for (int32 Mesh = 0; Mesh < MeshCount; ++Mesh)
		{
			if (MeshStart[Mesh] == INDEX_NONE)
			{
				continue;
			}
			float MaxError = 0.0f;
			for (int32 Index = MeshStart[Mesh]; Index < MeshStart[Mesh] + MeshCounts[Mesh]; ++Index)
			{
				MaxError = FMath::Max(MaxError, (Full.Vertices[Index] - Fast.Vertices[Index]).GetAbsMax());
			}
			if (MaxError < 1.0e-3f)
			{
				LiveMesh[Mesh] = true;
				Live += Map.DnaMeshNames[Mesh] + TEXT(" ");
			}
		}
		Report.Add(FString::Printf(TEXT("lod0_fast_meshes=%s"), *Live.TrimEnd()));
	}

	// The per-LOD tables, checked against the cooked mesh: the archetype state must reproduce the cooked vertices
	const int32 NumLods = FMath::Min(Layouts.Num(), Map.Lods.Num());
	Impl->Lods.SetNum(Layouts.Num());
	for (int32 LodIndex = 0; LodIndex < NumLods; ++LodIndex)
	{
		const FMwhFaceLodVertexMap& LodMap = Map.Lods[LodIndex];
		FMwhFaceLodLayout& Layout = Layouts[LodIndex];
		FImpl::FLod& Lod = Impl->Lods[LodIndex];
		if (LodMap.NumRenderVertices != Layout.NumVertices || LodMap.DnaMesh.Num() != Layout.NumVertices || LodMap.DnaVertex.Num() != Layout.NumVertices)
		{
			Report.Add(FString::Printf(TEXT("lod%d SKIPPED: the cooked LOD has %d vertices, the map %d"), LodIndex, Layout.NumVertices, LodMap.NumRenderVertices));
			continue;
		}
		Lod.bHighPrecisionTangents = Layout.bHighPrecisionTangents;
		Lod.TangentStride = Layout.bHighPrecisionTangents ? sizeof(TStaticMeshVertexTangentDatum<FPackedRGBA16N>) : sizeof(TStaticMeshVertexTangentDatum<FPackedNormal>);
		if (Layout.PackedTangents.Num() != Layout.NumVertices * Lod.TangentStride)
		{
			Report.Add(FString::Printf(TEXT("lod%d SKIPPED: tangent buffer of %d bytes for %d vertices"), LodIndex, Layout.PackedTangents.Num(), Layout.NumVertices));
			continue;
		}
		Lod.Flat.SetNumUninitialized(Layout.NumVertices);
		Lod.LiveInLod0Mode.Init(false, LodIndex == 0 ? Layout.NumVertices : 0);
		int32 Mapped = 0;
		float MaxError = 0.0f;
		FVector3d OffsetSum = FVector3d::ZeroVector;
		for (int32 Vertex = 0; Vertex < Layout.NumVertices; ++Vertex)
		{
			const int32 Mesh = LodMap.DnaMesh[Vertex];
			const int32 DnaVertex = LodMap.DnaVertex[Vertex];
			if (Mesh < 0 || Mesh >= MeshCount || MeshStart[Mesh] == INDEX_NONE || DnaVertex < 0 || DnaVertex >= MeshCounts[Mesh])
			{
				Lod.Flat[Vertex] = INDEX_NONE;
				continue;
			}
			const int32 Flat = MeshStart[Mesh] + DnaVertex;
			Lod.Flat[Vertex] = Flat;
			if (LodIndex == 0)
			{
				Lod.LiveInLod0Mode[Vertex] = LiveMesh[Mesh];
			}
			++Mapped;
			MaxError = FMath::Max(MaxError, (DnaToMesh(Archetype.Vertices[Flat]) - Layout.Positions[Vertex]).GetAbsMax());
			OffsetSum += FVector3d(Layout.Positions[Vertex] - DnaToMesh(Archetype.Vertices[Flat]));
		}
		// how far the model's starting face is from the cooked one once a common shift is taken out
		const FVector3f MeanOffset = FVector3f(OffsetSum / FMath::Max(1, Mapped));
		float Residual = 0.0f;
		for (int32 Vertex = 0; Vertex < Layout.NumVertices; ++Vertex)
		{
			if (Lod.Flat[Vertex] != INDEX_NONE)
			{
				Residual = FMath::Max(Residual, (DnaToMesh(Archetype.Vertices[Lod.Flat[Vertex]]) + MeanOffset - Layout.Positions[Vertex]).GetAbsMax());
			}
		}
		if (LodIndex == 0)
		{
			Report.Add(FString::Printf(TEXT("lod0 cooked_minus_model_mean=%.3f,%.3f,%.3f residual_max_cm=%.4f"), MeanOffset.X, MeanOffset.Y,
				MeanOffset.Z, Residual));
		}
		Lod.TangentX = MoveTemp(Layout.TangentX);
		Lod.BinormalSign = MoveTemp(Layout.BinormalSign);
		Lod.Positions = MoveTemp(Layout.Positions);
		Lod.PackedTangents = MoveTemp(Layout.PackedTangents);
		Lod.bValid = true;
		Report.Add(FString::Printf(TEXT("lod%d vertices=%d mapped=%d archetype_vs_cooked_max_cm=%.5f"), LodIndex, Lod.Flat.Num(), Mapped, MaxError));
	}

	// The evaluated normals must point the way the cooked ones do (outwards)
	if (Impl->Lods.IsValidIndex(0) && Impl->Lods[0].bValid)
	{
		const FImpl::FLod& Lod = Impl->Lods[0];
		const int32 Stride = Lod.TangentStride;
		double Sum = 0.0;
		for (int32 Vertex = 0; Vertex < Lod.Flat.Num(); ++Vertex)
		{
			if (Lod.Flat[Vertex] == INDEX_NONE)
			{
				continue;
			}
			const uint8* Datum = Lod.PackedTangents.GetData() + Vertex * Stride;
			const FVector3f CookedNormal = Lod.bHighPrecisionTangents
				? FVector3f(reinterpret_cast<const TStaticMeshVertexTangentDatum<FPackedRGBA16N>*>(Datum)->GetTangentZ())
				: FVector3f(reinterpret_cast<const TStaticMeshVertexTangentDatum<FPackedNormal>*>(Datum)->GetTangentZ());
			Sum += FVector3f::DotProduct(CookedNormal, DnaToMesh(Archetype.VertexNormals[Lod.Flat[Vertex]]).GetSafeNormal());
		}
		Impl->NormalSign = Sum < 0.0 ? -1.0f : 1.0f;
		Report.Add(FString::Printf(TEXT("normals_vs_cooked_mean_dot=%.4f sign=%.0f"), Sum / FMath::Max(1, Lod.Flat.Num()), Impl->NormalSign));
	}

	CommittedVerticesData = Archetype.Vertices;
	++CommittedSerial;

	// The face on the default body from the start (the Creator always evaluates it with its body): what the face reads of that body,
	// precomputed (WriteBodyFile), so the face does not change when the body itself comes in later. A preset's state brings its own body.
	if (!Paths.DefaultBodyFile.IsEmpty())
	{
		FString BodyReport;
		const double BodyStart = FPlatformTime::Seconds();
		if (TSharedPtr<FMwhBodyEvaluation> Body = ReadBodyFile(Paths.DefaultBodyFile, BodyReport))
		{
			ApplyBody(*Impl->State, *Body);
			Report.Add(FString::Printf(TEXT("default_body applied %s ms=%.1f"), *BodyReport, MsSince(BodyStart)));
		}
		else
		{
			Report.Add(FString::Printf(TEXT("default_body NOT applied: %s"), *BodyReport));
		}
	}
	Report.Add(FString::Printf(TEXT("model_init_total_s=%.2f evaluated_vertices=%d"), FPlatformTime::Seconds() - Start, NumEvaluated));
	return true;
}

namespace
{
	constexpr uint32 BodyFileMagic = 0x4248574D;   // "MWHB"
	constexpr uint32 BodyFileVersion = 1;
	/** A body normal that carries its own place: x the vertex, y the LOD, z this mark (an evaluated face normal is a unit vector) */
	constexpr float SeamMark = 1.0e6f;
}

bool FMwhFaceModel::WriteBodyFile(const FString& Path, FString& OutReport) const
{
	const TSharedPtr<const FMwhBodyEvaluation> Body = Impl->CommittedBody;
	if (!Impl->State || !Body.IsValid() || Body->Vertices.IsEmpty() || Body->NumVerticesPerLod.IsEmpty())
	{
		OutReport = TEXT("no body has been committed to the face yet");
		return false;
	}
	// The head's vertices the face fits to: the combined body mesh starts with the head's LOD0 vertices (DNA mesh 0)
	const int32 HeadVertices = Impl->MeshCounts.IsValidIndex(0) ? Impl->MeshCounts[0] : 0;
	if (HeadVertices <= 0 || HeadVertices > Body->Vertices.Num())
	{
		OutReport = FString::Printf(TEXT("the head has %d vertices, the body evaluation %d"), HeadVertices, Body->Vertices.Num());
		return false;
	}
	// Which body normals the face copies (the neck seam, per LOD): evaluate a copy of the face once with normals that name themselves
	TArray<FVector3f> Marked;
	Marked.SetNumUninitialized(Body->Normals.Num());
	{
		int32 Index = 0;
		for (int32 Lod = 0; Lod < Body->NumVerticesPerLod.Num(); ++Lod)
		{
			for (int32 Vertex = 0; Vertex < Body->NumVerticesPerLod[Lod] && Index < Marked.Num(); ++Vertex, ++Index)
			{
				Marked[Index] = FVector3f(float(Vertex), float(Lod), SeamMark);
			}
		}
	}
	FIdentityState Probe(*Impl->State);
	SetAllLods(Probe, true);
	Probe.SetBodyVertexNormals(Marked, Body->NumVerticesPerLod);
	// (the normals alone do not clear the state's cached evaluation: the joints and head vertices, the same again, do)
	Probe.SetBodyJointsAndBodyFaceVertices(Body->ComponentPose, Body->Vertices);
	const FMetaHumanRigEvaluatedState Evaluated = Probe.Evaluate();
	TArray<int32> LodStart;
	{
		int32 Sum = 0;
		for (int32 Count : Body->NumVerticesPerLod)
		{
			LodStart.Add(Sum);
			Sum += Count;
		}
	}
	TSet<int32> Seam;
	for (const FVector3f& N : Evaluated.VertexNormals)
	{
		if (N.Z == SeamMark)
		{
			const int32 Lod = FMath::RoundToInt32(N.Y);
			const int32 Vertex = FMath::RoundToInt32(N.X);
			if (Body->NumVerticesPerLod.IsValidIndex(Lod) && Vertex >= 0 && Vertex < Body->NumVerticesPerLod[Lod])
			{
				Seam.Add(LodStart[Lod] + Vertex);
			}
		}
	}
	TArray<int32> SeamSorted = Seam.Array();
	SeamSorted.Sort();

	TArray<uint8> Bytes;
	FMemoryWriter Ar(Bytes);
	uint32 Magic = BodyFileMagic, Version = BodyFileVersion;
	Ar << Magic << Version;
	int32 NumJoints = Body->ComponentPose.Num();
	Ar << NumJoints;
	Ar.Serialize(const_cast<FMatrix44f*>(Body->ComponentPose.GetData()), int64(NumJoints) * sizeof(FMatrix44f));
	int32 NumHead = HeadVertices;
	Ar << NumHead;
	Ar.Serialize(const_cast<FVector3f*>(Body->Vertices.GetData()), int64(NumHead) * sizeof(FVector3f));
	TArray<int32> PerLod = Body->NumVerticesPerLod;
	Ar << PerLod;
	int32 NumSeam = SeamSorted.Num();
	Ar << NumSeam;
	for (int32 Index : SeamSorted)
	{
		FVector3f N = Body->Normals.IsValidIndex(Index) ? Body->Normals[Index] : FVector3f::ZeroVector;
		Ar << Index << N;
	}
	if (!FFileHelper::SaveArrayToFile(Bytes, *Path))
	{
		OutReport = FString::Printf(TEXT("cannot write %s"), *Path);
		return false;
	}
	OutReport = FString::Printf(TEXT("joints=%d head_vertices=%d lods=%d seam_normals=%d bytes=%d"), NumJoints, NumHead, PerLod.Num(), NumSeam, Bytes.Num());
	return true;
}

TSharedPtr<FMwhBodyEvaluation> FMwhFaceModel::ReadBodyFile(const FString& Path, FString& OutReport)
{
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *Path, FILEREAD_Silent))
	{
		OutReport = FString::Printf(TEXT("no file %s"), *Path);
		return nullptr;
	}
	FMemoryReader Ar(Bytes);
	uint32 Magic = 0, Version = 0;
	int32 NumJoints = 0, NumHead = 0, NumSeam = 0;
	Ar << Magic << Version;
	if (Magic != BodyFileMagic || Version != BodyFileVersion)
	{
		OutReport = TEXT("not a body file of this version");
		return nullptr;
	}
	TSharedPtr<FMwhBodyEvaluation> Body = MakeShared<FMwhBodyEvaluation>();
	Ar << NumJoints;
	if (NumJoints <= 0 || int64(NumJoints) * sizeof(FMatrix44f) > Bytes.Num())
	{
		OutReport = TEXT("bad joint count");
		return nullptr;
	}
	Body->ComponentPose.SetNumUninitialized(NumJoints);
	Ar.Serialize(Body->ComponentPose.GetData(), int64(NumJoints) * sizeof(FMatrix44f));
	Ar << NumHead;
	if (NumHead <= 0 || int64(NumHead) * sizeof(FVector3f) > Bytes.Num())
	{
		OutReport = TEXT("bad head vertex count");
		return nullptr;
	}
	Body->Vertices.SetNumUninitialized(NumHead);
	Ar.Serialize(Body->Vertices.GetData(), int64(NumHead) * sizeof(FVector3f));
	Ar << Body->NumVerticesPerLod;
	int64 Total = 0;
	for (int32 Count : Body->NumVerticesPerLod)
	{
		Total += FMath::Max(Count, 0);
	}
	Ar << NumSeam;
	if (Ar.IsError() || Total <= 0 || Total > 10000000 || NumSeam < 0)
	{
		OutReport = TEXT("bad LOD table");
		return nullptr;
	}
	// (the face reads only the seam's normals; the others stay zero)
	Body->Normals.SetNumZeroed(int32(Total));
	for (int32 Seam = 0; Seam < NumSeam && !Ar.IsError(); ++Seam)
	{
		int32 Index = 0;
		FVector3f N;
		Ar << Index << N;
		if (Body->Normals.IsValidIndex(Index))
		{
			Body->Normals[Index] = N;
		}
	}
	if (Ar.IsError())
	{
		OutReport = TEXT("the file is cut short");
		return nullptr;
	}
	OutReport = FString::Printf(TEXT("joints=%d head_vertices=%d lods=%d seam_normals=%d"), NumJoints, NumHead, Body->NumVerticesPerLod.Num(), NumSeam);
	return Body;
}

FVector3f FMwhFaceModel::DragTarget(const FVector3f& Delta) const
{
	const FVector3f Wanted = Impl->DragBeginPosition + Delta;
	return FVector3f(SoftClamp(Wanted.X, Impl->DragMin.X, Impl->DragMax.X, BoundsSoftness),
		SoftClamp(Wanted.Y, Impl->DragMin.Y, Impl->DragMax.Y, BoundsSoftness),
		SoftClamp(Wanted.Z, Impl->DragMin.Z, Impl->DragMax.Z, BoundsSoftness));
}

void FMwhFaceModel::MeasureRotationMap(int32 Gizmo)
{
	// The model's rotation of a region is three Euler angles; which mesh axis each one turns about, and in which sense, is the model's own
	// convention (and is not the engine's FRotator's). It is measured, once, on the region the first rotation drag takes: each angle is
	// raised by 10 degrees, and the displacement it makes of the evaluated vertices is compared with a right-handed turn about each of the
	// mesh's three axes through the region's centre (the vertices a region moves are the ones near it: the sum is over all of them)
	FIdentityState& Base = *Impl->DragBegin;
	TSharedRef<FIdentityState> Fast = MakeShared<FIdentityState>(Base);
	SetAllLods(*Fast, false);
	const FMetaHumanRigEvaluatedState Before = Fast->Evaluate();
	const TArray<FVector3f> Centres = Fast->EvaluateGizmos(Before.Vertices);
	if (!Centres.IsValidIndex(Gizmo))
	{
		return;
	}
	const FVector3f Centre = Centres[Gizmo];
	double Correlation[3][3] = {};   // [angle][axis]
	for (int32 Angle = 0; Angle < 3; ++Angle)
	{
		TSharedRef<FIdentityState> Test = MakeShared<FIdentityState>(*Fast);
		FVector3f Rotation = Impl->DragBeginRotation;
		Rotation[Angle] += 10.f;
		Test->SetGizmoRotation(Gizmo, Rotation, /*bInSymmetric*/ false, /*bInEnforceBounds*/ false);
		const FMetaHumanRigEvaluatedState After = Test->Evaluate();
		const int32 Count = FMath::Min(Before.Vertices.Num(), After.Vertices.Num());
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const FVector3f From = DnaToMesh(Before.Vertices[Index]);
			const FVector3f Move = DnaToMesh(After.Vertices[Index]) - From;
			if (Move.IsNearlyZero(1.0e-6f))
			{
				continue;
			}
			const FVector3f Arm = From - Centre;
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				FVector3f Direction = FVector3f::ZeroVector;
				Direction[Axis] = 1.f;
				Correlation[Angle][Axis] += double(FVector3f::DotProduct(Move, FVector3f::CrossProduct(Direction, Arm)));
			}
		}
	}
	// each mesh axis takes the angle that correlates with it most (a permutation: the strongest pairs first)
	bool AngleTaken[3] = {}, AxisTaken[3] = {};
	for (int32 Round = 0; Round < 3; ++Round)
	{
		int32 BestAngle = 0, BestAxis = 0;
		double Best = -1.0;
		for (int32 Angle = 0; Angle < 3; ++Angle)
		{
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				if (!AngleTaken[Angle] && !AxisTaken[Axis] && FMath::Abs(Correlation[Angle][Axis]) > Best)
				{
					Best = FMath::Abs(Correlation[Angle][Axis]);
					BestAngle = Angle;
					BestAxis = Axis;
				}
			}
		}
		AngleTaken[BestAngle] = AxisTaken[BestAxis] = true;
		Impl->RotationComponent[BestAxis] = BestAngle;
		Impl->RotationSign[BestAxis] = Correlation[BestAngle][BestAxis] < 0.0 ? -1.f : 1.f;
	}
	Impl->bRotationMapKnown = true;
	Impl->PendingNote = FString::Printf(TEXT("rotation map from region %d: mesh x -> angle %d (%+.0f), y -> angle %d (%+.0f), z -> angle %d (%+.0f); correlations %.3g %.3g %.3g / %.3g %.3g %.3g / %.3g %.3g %.3g"),
		Gizmo, Impl->RotationComponent[0], Impl->RotationSign[0], Impl->RotationComponent[1], Impl->RotationSign[1], Impl->RotationComponent[2], Impl->RotationSign[2],
		Correlation[0][0], Correlation[0][1], Correlation[0][2], Correlation[1][0], Correlation[1][1], Correlation[1][2], Correlation[2][0], Correlation[2][1], Correlation[2][2]);
	Report.Add(FString::Printf(TEXT("rotation map: x -> angle %d (%+.0f), y -> angle %d (%+.0f), z -> angle %d (%+.0f)"), Impl->RotationComponent[0], Impl->RotationSign[0],
		Impl->RotationComponent[1], Impl->RotationSign[1], Impl->RotationComponent[2], Impl->RotationSign[2]));
	UE_LOGF(LogMwhFaceModel, Display, "MWH %ls (correlations %.3g %.3g %.3g / %.3g %.3g %.3g / %.3g %.3g %.3g)", *Report.Last(), Correlation[0][0], Correlation[0][1],
		Correlation[0][2], Correlation[1][0], Correlation[1][1], Correlation[1][2], Correlation[2][0], Correlation[2][1], Correlation[2][2]);
}

TSharedPtr<FMwhFaceUpdate> FMwhFaceModel::Apply(const FMwhFaceRequest& Request)
{
	if (!Impl->State)
	{
		return nullptr;
	}
	const double Start = FPlatformTime::Seconds();
	TSharedPtr<FIdentityState> Next;
	bool bAllLods = true;
	FString Note;
	// a reset, a preset's state or a fitted face stays on the body the face sits on
	auto KeepBody = [this](FIdentityState& State)
	{
		if (Impl->CommittedBody)
		{
			ApplyBody(State, *Impl->CommittedBody);
		}
	};
	const auto NothingChanged = [&Request](const FString& Why)
	{
		const TSharedPtr<FMwhFaceUpdate> Nothing = MakeShared<FMwhFaceUpdate>();
		Nothing->bNothingChanged = true;
		Nothing->Note = Why;
		Nothing->IssuedAt = Request.IssuedAt;
		return Nothing;
	};
	switch (Request.Op)
	{
	case EMwhFaceOp::DragBegin:
		if (Request.Gizmo < 0 || Request.Gizmo >= (Request.bLandmark ? Impl->State->NumLandmarks() : Impl->State->NumGizmos()))
		{
			return nullptr;
		}
		Impl->DragBegin = MakeShared<FIdentityState>(*Impl->State);
		Impl->DragGizmo = Request.Gizmo;
		Impl->bDragLandmark = Request.bLandmark;
		Impl->DragMode = Request.bLandmark ? 0 : Request.DragMode;
		if (!Request.bLandmark)
		{
			Impl->DragBegin->GetGizmoPosition(Request.Gizmo, Impl->DragBeginPosition);
			Impl->DragBegin->GetGizmoPositionBounds(Request.Gizmo, Impl->DragMin, Impl->DragMax, BoundsReduction, /*bExpandToCurrent*/ true);
			// (the Move tool's other two modes: the region's angles and its scale, with the bounds the Creator asks for)
			Impl->DragBegin->GetGizmoRotation(Request.Gizmo, Impl->DragBeginRotation);
			Impl->DragBegin->GetGizmoRotationBounds(Request.Gizmo, Impl->DragRotationMin, Impl->DragRotationMax, /*bExpandToCurrent*/ true);
			Impl->DragBegin->GetGizmoScale(Request.Gizmo, Impl->DragBeginScale);
			Impl->DragBegin->GetGizmoScaleBounds(Request.Gizmo, Impl->DragScaleMin, Impl->DragScaleMax, /*bExpandToCurrent*/ true);
			if (Impl->DragMode == 1 && !Impl->bRotationMapKnown)
			{
				MeasureRotationMap(Request.Gizmo);
			}
		}
		return nullptr;

	case EMwhFaceOp::DragUpdate:
	case EMwhFaceOp::DragEnd:
		if (!Impl->DragBegin)
		{
			return nullptr;
		}
		// A press released where it was changes nothing (it leaves no Undo step either): with Symmetric on, the calls below copy the region to its
		// mirror whatever the movement, which an asymmetric face shows
		if (Request.Op == EMwhFaceOp::DragEnd && Request.Delta.IsNearlyZero(1.0e-5f) && Request.Rotation.IsNearlyZero(1.0e-4f) && FMath::IsNearlyZero(Request.ScaleDelta, 1.0e-5f))
		{
			Next = Impl->State;
			break;
		}
		// Every step starts again from the state the drag began with, so the result depends on the handle's position only
		Next = MakeShared<FIdentityState>(*Impl->DragBegin);
		bAllLods = Request.Op == EMwhFaceOp::DragEnd;
		SetAllLods(*Next, bAllLods);
		if (Impl->bDragLandmark)
		{
			// the Head Sculpt landmark follows the pointer (the Creator's TranslateFaceLandmark on the state the drag began with)
			Next->TranslateLandmark(Impl->DragGizmo, Request.Delta, Request.bSymmetric);
		}
		else if (Impl->DragMode == 1)
		{
			// the Creator's Rotate gizmo: the region's angles from where they were, soft-bounded as its delta function does
			FVector3f Euler = Impl->DragBeginRotation;
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				Euler[Impl->RotationComponent[Axis]] += Impl->RotationSign[Axis] * Request.Rotation[Axis];
			}
			for (int32 K = 0; K < 3; ++K)
			{
				Euler[K] = SoftClamp(Euler[K], Impl->DragRotationMin[K], Impl->DragRotationMax[K], BoundsSoftness);
			}
			Next->SetGizmoRotation(Impl->DragGizmo, Euler, Request.bSymmetric, /*bInEnforceBounds*/ false);
		}
		else if (Impl->DragMode == 2)
		{
			// the uniform Scale gizmo: the scale it had plus what the pointer gained, held in the region's range
			const float Scale = FMath::Clamp(Impl->DragBeginScale + Request.ScaleDelta, Impl->DragScaleMin, Impl->DragScaleMax);
			Next->SetGizmoScale(Impl->DragGizmo, Scale, Request.bSymmetric, /*bInEnforceBounds*/ false);
		}
		else
		{
			Next->SetGizmoPosition(Impl->DragGizmo, DragTarget(Request.Delta), Request.bSymmetric, /*bInEnforceBounds*/ false);
		}
		break;

	case EMwhFaceOp::LandmarkAdd:
	{
		// Head Sculpt, Ctrl + click on the face: the vertex the pointer's ray meets becomes a landmark (the Creator's SelectFaceVertex and
		// AddLandmark); a ray that misses the face or meets a vertex that already is one changes nothing
		Next = MakeShared<FIdentityState>(*Impl->State);
		FVector3f HitPosition, HitNormal;
		const int32 Hit = Next->SelectFaceVertex(Request.RayOrigin, Request.RayDirection, HitPosition, HitNormal);
		if (Hit == INDEX_NONE)
		{
			return NothingChanged(TEXT("landmark: the pointer is not over the face"));
		}
		if (Next->HasLandmark(Hit))
		{
			return NothingChanged(FString::Printf(TEXT("landmark: vertex %d already is one"), Hit));
		}
		Next->AddLandmark(Hit);
		Note = FString::Printf(TEXT("landmark added at vertex %d (now %d)"), Hit, Next->NumLandmarks());
		break;
	}

	case EMwhFaceOp::LandmarkRemove:
		if (Request.Gizmo < 0 || Request.Gizmo >= Impl->State->NumLandmarks())
		{
			return NothingChanged(FString::Printf(TEXT("landmark: there is no landmark %d"), Request.Gizmo));
		}
		Next = MakeShared<FIdentityState>(*Impl->State);
		// (a mirrored landmark goes with it when the model keeps them in pairs)
		Next->RemoveLandmark(Request.Gizmo);
		Note = FString::Printf(TEXT("landmark %d removed (now %d)"), Request.Gizmo, Next->NumLandmarks());
		break;

	case EMwhFaceOp::DragCancel:
		Impl->DragBegin.Reset();
		Impl->DragGizmo = INDEX_NONE;
		Impl->BlendStates.Reset();
		if (!Request.bRestore)
		{
			return nullptr;
		}
		Next = Impl->State;
		break;

	case EMwhFaceOp::ResetNeck:
		// the Creator's Align Neck to Body (its ResetFaceNeck): the neck region back to the body's, the rest of the face as it is
		Next = MakeShared<FIdentityState>(*Impl->State);
		Next->ResetNeckRegion();
		break;

	case EMwhFaceOp::Randomize:
		Next = MakeShared<FIdentityState>(*Impl->State);
		Next->Randomize(Request.Magnitude);
		break;

	case EMwhFaceOp::Reset:
		Next = MakeShared<FIdentityState>(*Impl->State);
		Next->Reset();
		KeepBody(*Next);
		break;

	case EMwhFaceOp::BodyUpdate:
	case EMwhFaceOp::BodyCommit:
		if (!Request.Body.IsValid())
		{
			return nullptr;
		}
		Next = MakeShared<FIdentityState>(*Impl->State);
		bAllLods = Request.Op == EMwhFaceOp::BodyCommit;
		SetAllLods(*Next, bAllLods);
		ApplyBody(*Next, *Request.Body);
		if (bAllLods)
		{
			Impl->CommittedBody = Request.Body;
		}
		else if (!Request.BlendStates.IsEmpty())
		{
			// (the head and the body blended together: the head as its own blend will leave it on this body. Shown, not committed)
			Impl->ReadBlendStates(Request.BlendStates);
			Impl->BlendTowards(*Next, INDEX_NONE, Request.BlendWeights, Request.BlendOption, Request.bSymmetric);
		}
		break;

	case EMwhFaceOp::Refresh:
	case EMwhFaceOp::Reference:
		Next = Impl->State;
		break;

	case EMwhFaceOp::Edit:
		if (!Request.Edit.IsValid())
		{
			return nullptr;
		}
		Next = MakeShared<FIdentityState>(*Impl->State);
		ApplyEdit(*Request.Edit, *Next);
		// a deserialized state brings its own body (the preset's): the face stays on the current one
		if (Request.Edit->State.IsValid())
		{
			KeepBody(*Next);
		}
		// a deserialized state brings its own settings: evaluate every LOD again
		SetAllLods(*Next, true);
		break;

	case EMwhFaceOp::EditUpdate:
		if (!Request.Edit.IsValid())
		{
			return nullptr;
		}
		// (every step holds all that changed since the last commit: each starts again from the committed face, as a drag's steps do)
		Next = MakeShared<FIdentityState>(*Impl->State);
		ApplyEdit(*Request.Edit, *Next);
		bAllLods = false;
		SetAllLods(*Next, false);
		break;

	case EMwhFaceOp::FitToDna:
	{
		Impl->Error.Reset();
		if (Request.TargetParts.IsValid())
		{
			// From Template: the head's mesh, and the eyes' and the teeth's where the file has them, already in the model's order. They are put on the head on
			// screen here and fitted as they then stand: the solver's own alignment moves the head to the model's place, not to the body's (see below)
			TMap<int32, TArray<FVector3f>> Target = *Request.TargetParts;
			TArray<TArray<FVector3f>*> InOrder;
			if (TArray<FVector3f>* Head = Target.Find(0))
			{
				InOrder.Add(Head);
			}
			for (TPair<int32, TArray<FVector3f>>& Part : Target)
			{
				if (Part.Key != 0)
				{
					InOrder.Add(&Part.Value);
				}
				if (Part.Value.Num() != MeshVertexCount(Part.Key))
				{
					InOrder.Reset();
					break;
				}
			}
			const int32 HeadStart = MeshStart(0), NumHead = MeshVertexCount(0);
			if (InOrder.IsEmpty() || InOrder[0]->Num() != NumHead || HeadStart < 0 || HeadStart + NumHead > CommittedVerticesData.Num())
			{
				Impl->Error = TEXT("The head mesh does not have the MetaHuman head's vertices.");
				return nullptr;
			}
			TArray<FVector3f> Shown;
			Shown.Reserve(NumHead);
			for (int32 Vertex = 0; Vertex < NumHead; ++Vertex)
			{
				Shown.Add(DnaToMesh(CommittedVerticesData[HeadStart + Vertex]));
			}
			const FString Placed = MwhTemplate::PlaceHead(InOrder, Shown, Request.DnaAlignment);
			UE_LOGF(LogMwhFaceModel, Display, "MWH face fit to a mesh: %d parts, %ls", Target.Num(), *Placed);
			Next = MakeShared<FIdentityState>(*Impl->State);
			FMwhFitToTargetOptions Options;
			Options.AlignmentOptions = EMwhAlignmentOptions::None;
			Options.bDisableHighFrequencyDelta = Request.bDnaDropHighFrequency;
			Options.bAdaptNeck = Request.bAdaptNeck;
			if (!Next->FitToTarget(Target, Options))
			{
				Impl->Error = TEXT("The head mesh could not be fitted to the MetaHuman face model.");
				return nullptr;
			}
			KeepBody(*Next);
			SetAllLods(*Next, true);
			break;
		}
		if (!Request.DnaBytes.IsValid())
		{
			return nullptr;
		}
		// every layer, as Epic's import reads them: the fit's rig geometry reads the behaviour layer's blend shape tables too
		FString Why;
		const TSharedPtr<IDNAReader> Dna = MwhDna::ReadSource(*Request.DnaBytes, /*bGeometryOnly*/ false, &Why);
		if (!Dna.IsValid())
		{
			Impl->Error = Why;
			return nullptr;
		}
		if (!MwhDna::IsHead(*Dna))
		{
			Impl->Error = FString::Printf(TEXT("This DNA file is not a MetaHuman head (%s)."), *MwhDna::Describe(*Dna));
			return nullptr;
		}
		const auto AutoAlignment = [&Dna]() -> uint8
		{
			// Auto: a head that already sits where a MetaHuman's does (the farthest point of its head mesh from the origin, on any axis, between
			// 1.4 and 1.75 m: the top of the head of a character standing on the floor, what a DNA export of this port or the Creator holds) is
			// fitted as it is, with no alignment: a translation would carry it to the face state's own origin, a metre and a half below the
			// body. Any other head is aligned (the Creator's From DNA default). (Any axis: the reader's own system need not be the file's)
			for (uint16 Mesh = 0; Mesh < Dna->GetMeshCount(); ++Mesh)
			{
				if (Dna->GetMeshName(Mesh) == TEXT("head_lod0_mesh"))
				{
					float Reach = 0.f;
					for (const TArrayView<const float> Axis : { Dna->GetVertexPositionXs(Mesh), Dna->GetVertexPositionYs(Mesh), Dna->GetVertexPositionZs(Mesh) })
					{
						for (const float Value : Axis)
						{
							Reach = FMath::Max(Reach, FMath::Abs(Value));
						}
					}
					return uint8(Reach > 140.f && Reach < 175.f ? 0 : 4);
				}
			}
			return 4;
		};
		const auto Fit = [this, &Dna, &Request, &KeepBody](uint8 How) -> TSharedPtr<FIdentityState>
		{
			const TSharedPtr<FIdentityState> State = MakeShared<FIdentityState>(*Impl->State);
			if (Request.DnaVariantBeforeFit != INDEX_NONE)
			{
				State->SetHighFrequencyVariant(FMath::Clamp(Request.DnaVariantBeforeFit, 0, FMath::Max(0, State->GetNumHighFrequencyVariants() - 1)));
			}
			FMwhFitToTargetOptions Options;
			Options.AlignmentOptions = static_cast<EMwhAlignmentOptions>(FMath::Clamp<int32>(How, 0, 4));
			Options.bDisableHighFrequencyDelta = Request.bDnaDropHighFrequency;
			Options.bAdaptNeck = Request.bAdaptNeck;
			if (!State->FitToFaceDna(Dna.ToSharedRef(), Options))
			{
				return nullptr;
			}
			// the face stays on the body it sits on
			KeepBody(*State);
			return State;
		};
		// (the middle of the head's own mesh, the first of the model's: some 24000 vertices)
		const auto HeadMiddle = [](const FIdentityState& State) -> FVector3f
		{
			const FMetaHumanRigEvaluatedState Evaluated = State.Evaluate();
			const int32 Num = FMath::Min(Evaluated.Vertices.Num(), 24000);
			FVector3d Sum = FVector3d::ZeroVector;
			for (int32 Vertex = 0; Vertex < Num; ++Vertex)
			{
				Sum += FVector3d(Evaluated.Vertices[Vertex]);
			}
			return FVector3f(Sum / double(FMath::Max(1, Num)));
		};
		const bool bAuto = Request.DnaAlignment == 255;
		uint8 Alignment = bAuto ? AutoAlignment() : Request.DnaAlignment;
		TSharedPtr<FIdentityState> Fitted = Fit(Alignment);
		if (!bAuto && Alignment != 0)
		{
			// An aligned head belongs on its body. Moved without being turned or scaled, a head that stood in place already came out 134 cm too low
			// (Docs/IMPORT_EXPORT.md): one that ends more than a hand's breadth from where the head is now is fitted the automatic way instead
			const float Away = Fitted ? FVector3f::Dist(HeadMiddle(*Fitted), HeadMiddle(*Impl->State)) : -1.f;
			const uint8 Instead = AutoAlignment();
			UE_LOGF(LogMwhFaceModel, Display, "MWH face fit to DNA: alignment %d ends %.1f cm from the head on screen", int32(Alignment), Away);
			if ((!Fitted || Away > 20.f) && Instead != Alignment)
			{
				Alignment = Instead;
				Fitted = Fit(Alignment);
			}
		}
		UE_LOGF(LogMwhFaceModel, Display, "MWH face fit to DNA: requested alignment %d, used %d (%ls)", int32(Request.DnaAlignment), int32(Alignment), *MwhDna::Describe(*Dna));
		if (!Fitted)
		{
			Impl->Error = FString::Printf(TEXT("The head in this DNA file could not be fitted to the MetaHuman face model (%s)."), *MwhDna::Describe(*Dna));
			return nullptr;
		}
		Next = Fitted;
		// (every LOD is evaluated, as for a preset)
		SetAllLods(*Next, true);
		break;
	}

	case EMwhFaceOp::BlendBegin:
	{
		Impl->DragBegin = MakeShared<FIdentityState>(*Impl->State);
		Impl->DragGizmo = Request.Gizmo;
		Impl->BlendOption = Request.BlendOption;
		Impl->bBlendSymmetric = Request.bSymmetric;
		Impl->ReadBlendStates(Request.BlendStates);
		return nullptr;
	}

	case EMwhFaceOp::BlendUpdate:
	case EMwhFaceOp::BlendEnd:
	{
		if (!Impl->DragBegin)
		{
			return nullptr;
		}
		if (Request.Op == EMwhFaceOp::BlendEnd && !Request.BlendWeights.ContainsByPredicate([](float W) { return W > 0.f; }))
		{
			// (released in the middle: nothing blended, as a drag released where it was)
			Next = Impl->State;
			break;
		}
		Next = MakeShared<FIdentityState>(*Impl->DragBegin);
		bAllLods = Request.Op == EMwhFaceOp::BlendEnd;
		SetAllLods(*Next, bAllLods);
		Impl->BlendTowards(*Next, Impl->DragGizmo, Request.BlendWeights, Impl->BlendOption, Impl->bBlendSymmetric);
		break;
	}
	}

	FMetaHumanRigEvaluatedState Evaluated = Next->Evaluate();
	TArray<FVector3f> Gizmos = Next->EvaluateGizmos(Evaluated.Vertices);
	TArray<FVector3f> Landmarks = Next->EvaluateLandmarks(Evaluated.Vertices);
	if (Request.Op == EMwhFaceOp::ResetNeck && Impl->Identity.IsValid())
	{
		// what the neck region did: the vertices of the neck's falloff mask (the head mesh's, LOD0) before and after, in millimetres
		const int32 First = MeshStart(0);
		double Sum = 0.0, Max = 0.0;
		int32 Count = 0, Moved = 0;
		for (const TPair<int32, float>& Entry : Impl->Identity->GetNeckFalloffMask())
		{
			const int32 Flat = First == INDEX_NONE ? INDEX_NONE : First + Entry.Key;
			if (Flat != INDEX_NONE && CommittedVerticesData.IsValidIndex(Flat) && Evaluated.Vertices.IsValidIndex(Flat))
			{
				const double D = double(FVector3f::Dist(CommittedVerticesData[Flat], Evaluated.Vertices[Flat])) * 10.0;
				Sum += D;
				Max = FMath::Max(Max, D);
				Moved += D > 0.001 ? 1 : 0;
				++Count;
			}
		}
		Note = FString::Printf(TEXT("neck aligned: %d neck vertices, %d moved, mean %.3f mm, largest %.3f mm"), Count, Moved, Count ? Sum / Count : 0.0, Max);
	}
	const double EvaluateMs = MsSince(Start);
	bool bSameShape = false;
	if (Request.Op == EMwhFaceOp::Reference)
	{
		// shown, never committed
		if (Request.VertexOffsets)
		{
			for (const TTuple<int32, int32, FVector3f>& Offset : *Request.VertexOffsets)
			{
				const int32 First = MeshStart(Offset.Get<0>());
				if (First != INDEX_NONE && Offset.Get<1>() < MeshVertexCount(Offset.Get<0>()) && Evaluated.Vertices.IsValidIndex(First + Offset.Get<1>()))
				{
					Evaluated.Vertices[First + Offset.Get<1>()] += Offset.Get<2>();
				}
			}
		}
	}
	else if (bAllLods)
	{
		if (Request.Op == EMwhFaceOp::DragEnd || Request.Op == EMwhFaceOp::BlendEnd)
		{
			// (the release evaluated every LOD: the state keeps that setting)
			Impl->DragBegin.Reset();
			Impl->DragGizmo = INDEX_NONE;
			Impl->BlendStates.Reset();
		}
		Impl->State = Next;
		bSameShape = CommittedVerticesData.Num() == Evaluated.Vertices.Num();
		for (int32 Vertex = 0; Vertex < Evaluated.Vertices.Num() && bSameShape; ++Vertex)
		{
			bSameShape = Evaluated.Vertices[Vertex].Equals(CommittedVerticesData[Vertex], 1.0e-4f);
		}
		CommittedVerticesData = Evaluated.Vertices;
		++CommittedSerial;
	}

	const double BuildStart = FPlatformTime::Seconds();
	TSharedPtr<FMwhFaceUpdate> Update = Build(Evaluated.Vertices, Evaluated.VertexNormals, bAllLods);
	Update->bSameShape = bSameShape;
	Update->Gizmos = MoveTemp(Gizmos);
	Update->Landmarks = MoveTemp(Landmarks);
	if (!Impl->PendingNote.IsEmpty())
	{
		Note = Note.IsEmpty() ? Impl->PendingNote : Note + TEXT("; ") + Impl->PendingNote;
		Impl->PendingNote.Reset();
	}
	Update->Note = MoveTemp(Note);
	Update->IssuedAt = Request.IssuedAt;
	Update->EvaluateMs = EvaluateMs;
	Update->BuildMs = MsSince(BuildStart);
	return Update;
}

TSharedPtr<FMwhFaceUpdate> FMwhFaceModel::Build(const TArray<FVector3f>& Vertices, const TArray<FVector3f>& Normals, bool bAllLods)
{
	TSharedPtr<FMwhFaceUpdate> Update = MakeShared<FMwhFaceUpdate>();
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
		const bool bPartial = !bAllLods && LodIndex == 0;
		uint8* Tangents = Lod.PackedTangents.GetData();
		// (rig round, a check: LOD0's static normals from a file, one mesh-space vector per render vertex in the game's order, to see
		// whether the Creator's normals move the grooms' roots; mwh.Face.NormalsFile)
		const TArray<FVector3f>* Override = LodIndex == 0 ? NormalsOverride(Lod.Flat.Num()) : nullptr;
		for (int32 Vertex = 0; Vertex < Lod.Flat.Num(); ++Vertex)
		{
			const int32 Flat = Lod.Flat[Vertex];
			if (Flat == INDEX_NONE || (bPartial && !Lod.LiveInLod0Mode[Vertex]))
			{
				continue;
			}
			Lod.Positions[Vertex] = DnaToMesh(Vertices[Flat]);
			const FVector3f Normal = Override ? (*Override)[Vertex].GetSafeNormal() : DnaToMesh(Normals[Flat]).GetSafeNormal() * Impl->NormalSign;
			if (Normal.IsZero())
			{
				continue; // a vertex outside every triangle keeps its cooked frame
			}
			// The cooked tangent, made perpendicular to the new normal (Gram-Schmidt); the binormal keeps its handedness
			FVector3f TangentX = Lod.TangentX[Vertex] - Normal * FVector3f::DotProduct(Normal, Lod.TangentX[Vertex]);
			if (!TangentX.Normalize())
			{
				TangentX = FVector3f::CrossProduct(Normal, FMath::Abs(Normal.Z) < 0.9f ? FVector3f::UpVector : FVector3f::ForwardVector).GetSafeNormal();
			}
			const FVector3f TangentY = FVector3f::CrossProduct(Normal, TangentX) * Lod.BinormalSign[Vertex];
			if (Lod.bHighPrecisionTangents)
			{
				PackTangents<FPackedRGBA16N>(Tangents, Vertex, TangentX, TangentY, Normal);
			}
			else
			{
				PackTangents<FPackedNormal>(Tangents, Vertex, TangentX, TangentY, Normal);
			}
		}
		Update->Positions[LodIndex] = Lod.Positions;
		Update->PackedTangents[LodIndex] = Lod.PackedTangents;
	}
	return Update;
}

TSharedPtr<FMetaHumanCharacterIdentity> FMwhFaceModel::GetIdentity() const
{
	return Impl->Identity;
}

int32 FMwhFaceModel::MeshStart(int32 DnaMesh) const
{
	return Impl->MeshStarts.IsValidIndex(DnaMesh) ? Impl->MeshStarts[DnaMesh] : INDEX_NONE;
}

int32 FMwhFaceModel::MeshVertexCount(int32 DnaMesh) const
{
	return Impl->MeshCounts.IsValidIndex(DnaMesh) ? Impl->MeshCounts[DnaMesh] : 0;
}

bool FMwhFaceModel::GetRigInputs(FRigInputs& Out) const
{
	if (!Impl->State)
	{
		return false;
	}
	// as FMetaHumanCharacterEditorCloudRequests::InitFaceAutoRigParams builds them
	Impl->State->GetFaceModelCoefficients(Out.Coefficients);
	Impl->State->GetModelIdentifier(Out.ModelId);
	Out.Scale = 1.f;
	Impl->State->GetGlobalScale(Out.Scale);
	Out.HighFrequency = Impl->State->GetHighFrequencyVariant();
	if (Impl->State->GetSettings().GlobalHighFrequencyScale() <= 0)
	{
		Out.HighFrequency = -1;
	}
	return true;
}

const IDNAReader* FMwhFaceModel::ArchetypeDna() const
{
	return Impl->FaceReader.Get();
}

TSharedPtr<IDNAReader> FMwhFaceModel::StateToDna() const
{
	if (!Impl->State || !Impl->FaceReader)
	{
		return nullptr;
	}
	return Impl->State->StateToDna(Impl->FaceReader->Unwrap());
}

TSharedPtr<IDNAReader> FMwhFaceModel::CopyBodyJointsToFace(const TSharedPtr<IDNAReader>& FaceDna, const IDNAReader& BodyDna, bool bFollowBody) const
{
	return Impl->Identity && FaceDna ? Impl->Identity->CopyBodyJointsToFace(BodyDna.Unwrap(), FaceDna->Unwrap(), bFollowBody) : nullptr;
}

TSharedPtr<IDNAReader> FMwhFaceModel::UpdateSkinFromBody(const TSharedPtr<IDNAReader>& FaceDna,
	const TArray<TPair<int32, TArray<FFloatTriplet>>>& BodyWeights) const
{
	return Impl->Identity && Impl->State && FaceDna
		? Impl->Identity->UpdateFaceSkinWeightsFromBodyAndVertexNormals(BodyWeights, FaceDna->Unwrap(), *Impl->State) : nullptr;
}

FString FMwhFaceModel::TakeError()
{
	FString Out = MoveTemp(Impl->Error);
	Impl->Error.Reset();
	return Out;
}

bool FMwhFaceModel::Fits(const TArray<uint8>& State) const
{
	const TArray<uint8> Own = State.IsEmpty() ? TArray<uint8>() : SerializeCommitted();
	return !Own.IsEmpty() && MwhStateCheck::FaceFits(State, Own, MeshVertexCount(0));
}

bool FMwhFaceModel::CanDeserialize(const TArray<uint8>& State) const
{
	// (looked over first: the core uses the sizes and the vertex numbers of a state as they are)
	const TSharedPtr<FIdentityState> Copy = Fits(State) ? LoadedCopy(*Impl->State, State) : nullptr;
	// (a state that loaded writes itself out as it came in; a copy that kept the committed state, because the core answered true to a state it could not
	//  read, does not)
	return Copy && SerializeState(*Copy) == State;
}

bool FMwhFaceModel::RewriteState(TArray<uint8>& State) const
{
	const TSharedPtr<FIdentityState> Copy = Fits(State) ? LoadedCopy(*Impl->State, State) : nullptr;
	TArray<uint8> Written = Copy ? SerializeState(*Copy) : TArray<uint8>();
	if (Written.IsEmpty())
	{
		return false;
	}
	State = MoveTemp(Written);
	return true;
}

TArray<uint8> FMwhFaceModel::SerializeCommitted() const
{
	return Impl->State ? SerializeState(*Impl->State) : TArray<uint8>();
}

FMwhFaceModel::FChecksum FMwhFaceModel::FChecksum::Of(const TArray<FVector3f>& Vertices)
{
	FChecksum Out;
	Out.Count = Vertices.Num();
	for (const FVector3f& V : Vertices)
	{
		Out.Sum += double(V.X) + 2.0 * double(V.Y) + 3.0 * double(V.Z);
		Out.AbsSum += FMath::Abs(double(V.X)) + FMath::Abs(double(V.Y)) + FMath::Abs(double(V.Z));
	}
	Out.Hash = MwhUtil::Fnv1a64(Vertices.GetData(), Vertices.Num() * sizeof(FVector3f));
	return Out;
}

FMwhFaceModel::FChecksum FMwhFaceModel::Checksum() const
{
	return FChecksum::Of(CommittedVerticesData);
}
