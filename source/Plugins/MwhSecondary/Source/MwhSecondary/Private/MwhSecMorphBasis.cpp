#include "MwhSecMorphBasis.h"

#include "Animation/MorphTarget.h"
#include "Components/ExternalMorphSet.h"
#include "MwhSecFleshAsset.h"
#include "MwhSecMeshAccess.h"
#include "RenderingThread.h"
#include "Rendering/SkeletalMeshLODRenderData.h"

namespace MwhSec
{
	namespace
	{
		/** The compression's target error for a delta of weight 1, in micrometres (the engine's unit): 0.5 um is 1e-4 cm of
		 *  quantization step, far under what a weight of several centimetres makes visible */
		constexpr float PositionTolerance = 0.5f;

		/** The set is released on the render thread, where its buffers live */
		struct FSetDeleter
		{
			void operator()(FExternalMorphSet* Set) const
			{
				ENQUEUE_RENDER_COMMAND(MwhSecDeleteMorphSet)([Set](FRHICommandListImmediate&)
					{
						Set->MorphBuffers.ReleaseResource();
						delete Set;
					});
			}
		};
	}

	FMorphSource FMorphBasis::SourceOf(const UMwhSecFleshAsset& InAsset)
	{
		// (the field the handles are drawn with now: mwh.Sec.Field)
		const FMwhSecFleshFieldView Field = InAsset.GetField();
		FMorphSource Source;
		Source.NumHandles = InAsset.NumHandles();
		Source.Vertices = Field.Vertices;
		Source.InfluenceOffsets = Field.InfluenceOffsets;
		Source.InfluenceHandles = Field.InfluenceHandles;
		Source.InfluenceWeights = Field.InfluenceWeights;
		Source.InfluenceNormalShares = Field.InfluenceNormalShares;
		Source.VertexWeld = Field.VertexWeld;
		Source.Triangles = Field.Triangles;
		return Source;
	}

	TSharedPtr<FExternalMorphSet> FMorphBasis::Build(const UMwhSecFleshAsset& InAsset, const FMeshRead& Mesh, EShaderPlatform ShaderPlatform, int32& OutNumDeltas)
	{
		return Build(SourceOf(InAsset), Mesh, ShaderPlatform, OutNumDeltas);
	}

	TSharedPtr<FExternalMorphSet> FMorphBasis::Build(const FMorphSource& Asset, const FMeshRead& Mesh, EShaderPlatform ShaderPlatform, int32& OutNumDeltas)
	{
		TSharedPtr<FExternalMorphSet> Set = Make(Asset, Mesh, ShaderPlatform, OutNumDeltas);
		if (Set)
		{
			Start(*Set);
		}
		return Set;
	}

	void FMorphBasis::Start(FExternalMorphSet& Set)
	{
		BeginInitResource(&Set.MorphBuffers);
	}

	TSharedPtr<FExternalMorphSet> FMorphBasis::Make(const FMorphSource& Asset, const FMeshRead& Mesh, EShaderPlatform ShaderPlatform, int32& OutNumDeltas)
	{
		OutNumDeltas = 0;
		const int32 NumHandles = Asset.NumHandles;
		const int32 NumMoved = Asset.Vertices.Num();
		if (NumHandles == 0 || NumMoved == 0 || Asset.InfluenceOffsets.Num() != NumMoved + 1 || !FMorphTargetVertexInfoBuffers::IsPlatformShaderSupported(ShaderPlatform))
		{
			return nullptr;
		}

		// ---- the slope of each handle's weight on the surface, at each vertex it holds (for the normals)
		// Summed over the triangles around a point; render vertices that are one point (a UV seam) share the sum.
		const int32 NumInfluences = Asset.InfluenceHandles.Num();
		TArray<FVector3f> Slope;
		Slope.Init(FVector3f::ZeroVector, NumInfluences);
		TArray<float> AreaSum;
		AreaSum.Init(0.f, NumMoved);
		// The split field (FMwhSecFleshField): an influence's normal share k; the vertex moves by weight * (d - (1 - k) n (n . d)). No shares: k = 1, the
		// arithmetic below is then the one it was. NormalSlope: per influence and axis, the slope of what the shares take out (see the triangles' loop)
		const bool bShares = Asset.InfluenceNormalShares.Num() == NumInfluences && NumInfluences > 0;
		TArray<FVector3f> NormalSlope;
		if (bShares)
		{
			NormalSlope.Init(FVector3f::ZeroVector, NumInfluences * 3);
		}
		auto WeldOf = [&Asset](int32 Moved) { return Asset.VertexWeld.IsValidIndex(Moved) ? Asset.VertexWeld[Moved] : Moved; };
		auto WeightOf = [&Asset](int32 Moved, int32 Handle)
		{
			for (int32 Influence = Asset.InfluenceOffsets[Moved]; Influence < Asset.InfluenceOffsets[Moved + 1]; ++Influence)
			{
				if (Asset.InfluenceHandles[Influence] == Handle)
				{
					return Asset.InfluenceWeights[Influence];
				}
			}
			return 0.f;
		};
		for (int32 Triangle = 0; Triangle + 2 < Asset.Triangles.Num(); Triangle += 3)
		{
			const int32 Corner[3] = { Asset.Triangles[Triangle], Asset.Triangles[Triangle + 1], Asset.Triangles[Triangle + 2] };
			if (Corner[0] < 0 || Corner[1] < 0 || Corner[2] < 0 || Corner[0] >= NumMoved || Corner[1] >= NumMoved || Corner[2] >= NumMoved)
			{
				continue;
			}
			const FVector3f P0 = Mesh.Position(Asset.Vertices[Corner[0]]), P1 = Mesh.Position(Asset.Vertices[Corner[1]]), P2 = Mesh.Position(Asset.Vertices[Corner[2]]);
			const FVector3f N = FVector3f::CrossProduct(P1 - P0, P2 - P0);
			const float N2 = N.SizeSquared();
			if (N2 < 1.e-12f)
			{
				continue;
			}
			const float Area = 0.5f * FMath::Sqrt(N2);
			// the gradient of a function linear on the triangle: sum of its corner values times N x (opposite edge) / |N|^2
			const FVector3f Edge[3] = { FVector3f::CrossProduct(N, P2 - P1) / N2, FVector3f::CrossProduct(N, P0 - P2) / N2, FVector3f::CrossProduct(N, P1 - P0) / N2 };
			for (int32 At = 0; At < 3; ++At)
			{
				const int32 Weld = WeldOf(Corner[At]);
				AreaSum[Weld] += Area;
				for (int32 Influence = Asset.InfluenceOffsets[Weld]; Influence < Asset.InfluenceOffsets[Weld + 1]; ++Influence)
				{
					const int32 Handle = Asset.InfluenceHandles[Influence];
					const FVector3f Gradient = Edge[0] * WeightOf(Corner[0], Handle) + Edge[1] * WeightOf(Corner[1], Handle) + Edge[2] * WeightOf(Corner[2], Handle);
					Slope[Influence] += Gradient * Area;
					if (bShares)
					{
						// (the split field: what the normal shares take out of the displacement, as it shows along this point's normal N: per axis a the
						// slope of w (1 - k) (n . N) n_a, n the corner's own normal)
						const FVector3f PointNormal = Mesh.Normal(Asset.Vertices[Weld]);
						for (int32 Other = 0; Other < 3; ++Other)
						{
							for (int32 At2 = Asset.InfluenceOffsets[Corner[Other]]; At2 < Asset.InfluenceOffsets[Corner[Other] + 1]; ++At2)
							{
								if (Asset.InfluenceHandles[At2] != Handle)
								{
									continue;
								}
								const float Left = Asset.InfluenceWeights[At2] * (1.f - Asset.InfluenceNormalShares[At2]);
								if (Left > 0.f)
								{
									const FVector3f CornerNormal = Mesh.Normal(Asset.Vertices[Corner[Other]]);
									const float Scale = Left * FVector3f::DotProduct(CornerNormal, PointNormal) * Area;
									for (int32 Axis = 0; Axis < 3; ++Axis)
									{
										NormalSlope[Influence * 3 + Axis] += Edge[Other] * (Scale * CornerNormal[Axis]);
									}
								}
								break;
							}
						}
					}
				}
			}
		}

		// ---- the morph targets: per handle, the vertices it holds
		TArray<TArray<FMorphTargetDelta>> PerHandle[3];
		for (TArray<TArray<FMorphTargetDelta>>& Axis : PerHandle)
		{
			Axis.SetNum(NumHandles);
		}
		const int32 NumMeshVertices = Mesh.NumVertices();
		for (int32 Moved = 0; Moved < NumMoved; ++Moved)
		{
			const int32 Vertex = Asset.Vertices[Moved];
			if (Vertex < 0 || Vertex >= NumMeshVertices)
			{
				continue;
			}
			const FVector3f Normal = Mesh.Normal(Vertex);
			const int32 Weld = WeldOf(Moved);
			const float InvArea = AreaSum[Weld] > 0.f ? 1.f / AreaSum[Weld] : 0.f;
			const int32 First = Asset.InfluenceOffsets[Moved];
			for (int32 Influence = First; Influence < Asset.InfluenceOffsets[Moved + 1]; ++Influence)
			{
				const int32 Handle = Asset.InfluenceHandles[Influence];
				const float Weight = Asset.InfluenceWeights[Influence];
				if (Handle < 0 || Handle >= NumHandles || Weight <= 1.e-4f)
				{
					continue;
				}
				// (the welded point's slope, in its own influence order: the same order on every copy of the point)
				const int32 WeldInfluence = Asset.InfluenceOffsets[Weld] + (Influence - First);
				FVector3f Gradient = Slope.IsValidIndex(WeldInfluence) && Asset.InfluenceHandles[WeldInfluence] == Handle ? Slope[WeldInfluence] * InvArea : FVector3f::ZeroVector;
				// along the surface only
				Gradient -= Normal * FVector3f::DotProduct(Gradient, Normal);
				for (int32 Axis = 0; Axis < 3; ++Axis)
				{
					FMorphTargetDelta Delta;
					Delta.SourceIdx = uint32(Vertex);
					Delta.PositionDelta = FVector3f::ZeroVector;
					Delta.PositionDelta[Axis] = Weight;
					// a displacement u e_a with weight phi turns the normal by - (n . e_a) grad(phi) u, to first order
					Delta.TangentZDelta = Gradient * -Normal[Axis];
					if (bShares)
					{
						// (the split field: the displacement's part along the normal is taken by the share only; the normal turns by minus the slope of
						// what the displacement shows along it, which is the line above less the slope of what the shares take out)
						// (by the normal of the point's first render vertex: the copies of a point, split by a UV seam, move as one)
						const FVector3f PointNormal = Mesh.Normal(Asset.Vertices[Weld]);
						Delta.PositionDelta -= PointNormal * (Weight * (1.f - Asset.InfluenceNormalShares[Influence]) * PointNormal[Axis]);
						if (NormalSlope.IsValidIndex(WeldInfluence * 3 + Axis) && Asset.InfluenceHandles[WeldInfluence] == Handle)
						{
							FVector3f Out = NormalSlope[WeldInfluence * 3 + Axis] * InvArea;
							Out -= Normal * FVector3f::DotProduct(Out, Normal);
							Delta.TangentZDelta += Out;
						}
					}
					PerHandle[Axis][Handle].Add(Delta);
				}
			}
		}

		const TArray<FSkelMeshRenderSection>& Sections = Mesh.Lod().RenderSections;
		TArray<FMorphTargetLODModel> Models;
		Models.SetNum(NumHandles * 3);
		TArray<const FMorphTargetLODModel*> ModelPointers;
		for (int32 Handle = 0; Handle < NumHandles; ++Handle)
		{
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				FMorphTargetLODModel& Model = Models[Handle * 3 + Axis];
				Model.Vertices = MoveTemp(PerHandle[Axis][Handle]);
				// (the compression takes the deltas in vertex order)
				Model.Vertices.Sort([](const FMorphTargetDelta& A, const FMorphTargetDelta& B) { return A.SourceIdx < B.SourceIdx; });
				Model.NumVertices = Model.Vertices.Num();
				Model.NumBaseMeshVerts = NumMeshVertices;
				for (int32 Section = 0; Section < Sections.Num(); ++Section)
				{
					const uint32 Begin = Sections[Section].BaseVertexIndex, End = Begin + Sections[Section].NumVertices;
					if (Model.Vertices.ContainsByPredicate([Begin, End](const FMorphTargetDelta& Delta) { return Delta.SourceIdx >= Begin && Delta.SourceIdx < End; }))
					{
						Model.SectionIndices.Add(Section);
					}
				}
				OutNumDeltas += Model.NumVertices;
				ModelPointers.Add(&Model);
			}
		}

		TSharedPtr<FExternalMorphSet> Set(new FExternalMorphSet(), FSetDeleter());
		Set->Name = TEXT("MwhSecFlesh");
		Set->MorphBuffers.InitMorphResourcesStreaming(ShaderPlatform, Sections, ModelPointers, NumMeshVertices, PositionTolerance);
		if (!Set->MorphBuffers.IsMorphCPUDataValid() || Set->MorphBuffers.GetNumMorphs() == 0)
		{
			return nullptr;
		}
		return Set;
	}
}
