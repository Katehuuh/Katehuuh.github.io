#include "MwhOutfitFit.h"

#include "Algo/AllOf.h"
#include "Algo/AnyOf.h"
#include "Algo/BinarySearch.h"
#include "Algo/Sort.h"
#include "Algo/Unique.h"
#include "Async/ParallelFor.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "MwhClothLayers.h"
#include "MwhMeshBuffers.h"
#include "MwhWardrobeTypes.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "SkeletalMeshTypes.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include <atomic>

// The fit's own helpers (in the fit's namespace: the module builds as unity files, where a file's anonymous namespace meets the others')
namespace MwhOutfitFit
{
	namespace
	{
		/** Body(Index) for every index under Num, in parallel, Chunk indices in a row on one thread */
		template <typename BodyType>
		void ParallelChunks(int32 Num, int32 Chunk, BodyType&& Body)
		{
			ParallelFor(FMath::DivideAndRoundUp(Num, Chunk), [&](int32 Block)
				{
					const int32 End = FMath::Min(Num, (Block + 1) * Chunk);
					for (int32 Index = Block * Chunk; Index < End; ++Index)
					{
						Body(Index);
					}
				});
		}

		/** An edge's key, the same whichever way round its ends come (non-negative indices) */
		uint64 EdgeKey(int32 A, int32 B)
		{
			return (uint64(uint32(FMath::Min(A, B))) << 32) | uint64(uint32(FMath::Max(A, B)));
		}

		/** The closest point of triangle ABC to P and its barycentric coordinates (the standard region test, e.g. Ericson,
		 *  Real-Time Collision Detection 5.1.5) */
		FVector3f ClosestOnTriangle(const FVector3f& P, const FVector3f& A, const FVector3f& B, const FVector3f& C, FVector3f& Bary)
		{
			const FVector3f AB = B - A, AC = C - A, AP = P - A;
			const float D1 = FVector3f::DotProduct(AB, AP), D2 = FVector3f::DotProduct(AC, AP);
			if (D1 <= 0.f && D2 <= 0.f)
			{
				Bary = FVector3f(1.f, 0.f, 0.f);
				return A;
			}
			const FVector3f BP = P - B;
			const float D3 = FVector3f::DotProduct(AB, BP), D4 = FVector3f::DotProduct(AC, BP);
			if (D3 >= 0.f && D4 <= D3)
			{
				Bary = FVector3f(0.f, 1.f, 0.f);
				return B;
			}
			const float VC = D1 * D4 - D3 * D2;
			if (VC <= 0.f && D1 >= 0.f && D3 <= 0.f)
			{
				const float V = D1 / (D1 - D3);
				Bary = FVector3f(1.f - V, V, 0.f);
				return A + V * AB;
			}
			const FVector3f CP = P - C;
			const float D5 = FVector3f::DotProduct(AB, CP), D6 = FVector3f::DotProduct(AC, CP);
			if (D6 >= 0.f && D5 <= D6)
			{
				Bary = FVector3f(0.f, 0.f, 1.f);
				return C;
			}
			const float VB = D5 * D2 - D1 * D6;
			if (VB <= 0.f && D2 >= 0.f && D6 <= 0.f)
			{
				const float W = D2 / (D2 - D6);
				Bary = FVector3f(1.f - W, 0.f, W);
				return A + W * AC;
			}
			const float VA = D3 * D6 - D5 * D4;
			if (VA <= 0.f && (D4 - D3) >= 0.f && (D5 - D6) >= 0.f)
			{
				const float W = (D4 - D3) / ((D4 - D3) + (D5 - D6));
				Bary = FVector3f(0.f, 1.f - W, W);
				return B + W * (C - B);
			}
			const float Denom = 1.f / (VA + VB + VC);
			const float V = VB * Denom, W = VC * Denom;
			Bary = FVector3f(1.f - V - W, V, W);
			return A + AB * V + AC * W;
		}

		/** Skin weights while they are summed: room for more bones than a vertex keeps (several vertices' bones), off the heap */
		using FWeightSum = TArray<TPair<int32, float>, TInlineAllocator<4 * MAX_TOTAL_INFLUENCES>>;

		/** Out takes In's weights as they are (In: weights summed off the heap) */
		void Assign(FWeights& Out, const FWeightSum& In)
		{
			Out.Reset();
			Out.Append(In.GetData(), In.Num());
		}

		/** Strongest first (ties: the lower bone), the first Max kept, normalized to 1 */
		template <typename WeightsType>
		void Restrict(WeightsType& W, int32 Max)
		{
			W.Sort([](const TPair<int32, float>& A, const TPair<int32, float>& B) { return A.Value > B.Value || (A.Value == B.Value && A.Key < B.Key); });
			while (W.Num() > Max || (!W.IsEmpty() && W.Last().Value <= 0.f))
			{
				W.Pop(EAllowShrinking::No);
			}
			float Total = 0.f;
			for (const TPair<int32, float>& B : W)
			{
				Total += B.Value;
			}
			if (Total > 0.f)
			{
				for (TPair<int32, float>& B : W)
				{
					B.Value /= Total;
				}
			}
		}

		template <typename WeightsType>
		void AddTo(WeightsType& Sum, int32 Bone, float Weight)
		{
			for (TPair<int32, float>& B : Sum)
			{
				if (B.Key == Bone)
				{
					B.Value += Weight;
					return;
				}
			}
			Sum.Add({ Bone, Weight });
		}

		/** A vertex's weight on Bone (0: none) */
		float WeightOf(const FWeights& W, int32 Bone)
		{
			for (const TPair<int32, float>& B : W)
			{
				if (B.Key == Bone)
				{
					return B.Value;
				}
			}
			return 0.f;
		}

		/** The vertices' weights summed, the strongest kept and normalized, given to each of them: they are one point of the cloth (a seam's two sides) */
		void MergeWeights(TConstArrayView<int32> Vertices, TArray<FWeights>& Weights)
		{
			FWeightSum Merged;
			for (const int32 V : Vertices)
			{
				for (const TPair<int32, float>& B : Weights[V])
				{
					AddTo(Merged, B.Key, B.Value);
				}
			}
			Restrict(Merged, MAX_TOTAL_INFLUENCES);
			for (const int32 V : Vertices)
			{
				Assign(Weights[V], Merged);
			}
		}

		/** MergeWeights for every seam of the LOD (its boundary vertices at one position) that has a vertex Changed says yes to */
		template <typename PredicateType>
		void MergeSeamWeights(const FTopology::FLod& Lod, TArray<FWeights>& Weights, PredicateType&& Changed)
		{
			for (int32 G = 0; G < Lod.NumGroups(); ++G)
			{
				const TConstArrayView<int32> Members = Lod.Group(G);
				if (Members.Num() >= 2 && Algo::AnyOf(Members, Changed))
				{
					MergeWeights(Members, Weights);
				}
			}
		}

		/** Each vertex's normal before it is normalized: the sum of its triangles' unnormalized normals (twice a triangle's area long, so the larger triangles
		 *  weigh more), as the render normals are made. Unreal's front faces wind clockwise seen from the front: (C - A) x (B - A) points out */
		void SumTriangleNormals(TConstArrayView<int32> Triangles, TConstArrayView<FVector3f> Positions, TArray<FVector3f>& Out)
		{
			const int32 Num = Positions.Num();
			Out.Init(FVector3f::ZeroVector, Num);
			for (int32 At = 0; At + 2 < Triangles.Num(); At += 3)
			{
				const int32 A = Triangles[At], B = Triangles[At + 1], C = Triangles[At + 2];
				if (A < Num && B < Num && C < Num)
				{
					const FVector3f N = FVector3f::CrossProduct(Positions[C] - Positions[A], Positions[B] - Positions[A]);
					Out[A] += N;
					Out[B] += N;
					Out[C] += N;
				}
			}
		}

		/** Per vertex, the group of boundary vertices at its position (FTopology::FLod::Group), INDEX_NONE for a vertex in none */
		TArray<int32> GroupOfVertex(const FTopology::FLod& Lod)
		{
			TArray<int32> GroupOf;
			GroupOf.Init(INDEX_NONE, Lod.NumVertices);
			for (int32 G = 0; G < Lod.NumGroups(); ++G)
			{
				for (const int32 V : Lod.Group(G))
				{
					GroupOf[V] = G;
				}
			}
			return GroupOf;
		}

		/** The vertices a vertex smooths towards: its neighbours, and across a seam (the cloth's boundary vertices that share a position, a UV seam's two sides) the
		 *  vertices at its position and their neighbours; Around[AroundStart[V] .. AroundStart[V + 1]), ascending, without V itself */
		void AroundLists(const FTopology::FLod& Lod, TArray<int32>& AroundStart, TArray<int32>& Around)
		{
			const int32 Num = Lod.NumVertices;
			const TArray<int32> GroupOf = GroupOfVertex(Lod);
			AroundStart.SetNumUninitialized(Num + 1);
			TArray<int32, TInlineAllocator<48>> Local;
			for (int32 V = 0; V < Num; ++V)
			{
				AroundStart[V] = Around.Num();
				Local.Reset();
				auto AddNeighbors = [&Lod, &Local](int32 U)
				{
					const TConstArrayView<int32> Neighbors = Lod.NeighborsOf(U);
					Local.Append(Neighbors.GetData(), Neighbors.Num());
				};
				AddNeighbors(V);
				if (GroupOf[V] != INDEX_NONE)
				{
					for (const int32 U : Lod.Group(GroupOf[V]))
					{
						Local.Add(U);
						AddNeighbors(U);
					}
				}
				Local.Sort();
				int32 Last = INDEX_NONE;
				for (const int32 U : Local)
				{
					if (U != Last && U != V)
					{
						Around.Add(U);
					}
					Last = U;
				}
			}
			AroundStart[Num] = Around.Num();
		}

		/**
		 * Vertices in a grid of Cell cm cells, for the ones near a point: each cell's vertices in the order they were given, the cells in one flat list (one
		 * allocation per grid, not one per cell)
		 */
		class FVertexGrid
		{
		public:
			FVertexGrid(TConstArrayView<FVector3f> Positions, TConstArrayView<int32> Vertices, float InCell)
				: Cell(InCell)
			{
				// (a counting sort: the cells numbered as they are met, their sizes, then each vertex at its cell's next place)
				TArray<int32> CellOfVertex;
				CellOfVertex.SetNumUninitialized(Vertices.Num());
				TArray<int32> Count;
				for (int32 I = 0; I < Vertices.Num(); ++I)
				{
					const int32 Next = Cells.Num();
					const int32 Index = Cells.FindOrAdd(CellOf(Positions[Vertices[I]]), Next);
					if (Index == Next)
					{
						Count.Add(0);
					}
					++Count[Index];
					CellOfVertex[I] = Index;
				}
				Start.SetNumUninitialized(Count.Num() + 1);
				Start[0] = 0;
				for (int32 C = 0; C < Count.Num(); ++C)
				{
					Start[C + 1] = Start[C] + Count[C];
					Count[C] = Start[C];
				}
				Items.SetNumUninitialized(Vertices.Num());
				for (int32 I = 0; I < Vertices.Num(); ++I)
				{
					Items[Count[CellOfVertex[I]]++] = Vertices[I];
				}
			}

			/** Visit(Vertex) for the vertices in P's cell and the 26 cells round it (z, then y, then x) */
			template <typename VisitType>
			void ForNear(const FVector3f& P, VisitType&& Visit) const
			{
				const FIntVector Centre = CellOf(P);
				for (int32 Dz = -1; Dz <= 1; ++Dz)
				{
					for (int32 Dy = -1; Dy <= 1; ++Dy)
					{
						for (int32 Dx = -1; Dx <= 1; ++Dx)
						{
							if (const int32* Index = Cells.Find(Centre + FIntVector(Dx, Dy, Dz)))
							{
								for (int32 I = Start[*Index]; I < Start[*Index + 1]; ++I)
								{
									Visit(Items[I]);
								}
							}
						}
					}
				}
			}

		private:
			FIntVector CellOf(const FVector3f& P) const
			{
				return FIntVector(FMath::FloorToInt32(P.X / Cell), FMath::FloorToInt32(P.Y / Cell), FMath::FloorToInt32(P.Z / Cell));
			}

			float Cell;
			TMap<FIntVector, int32> Cells;
			TArray<int32> Start;
			TArray<int32> Items;
		};
	}
}

FVector3f MwhOutfitFit::FRbf::Deform(const FVector3f& P) const
{
	// MeshResizing's FRBFInterpolation, per point: the kernel sqrt(|p - s|^2 + 1) of every sample, then the affine rows
	const int32 N = RestSamples.Num();
	FVector3f Out = P;
	for (int32 Sample = 0; Sample < N; ++Sample)
	{
		const FVector3f D = P - RestSamples[Sample];
		const float Kernel = FMath::Sqrt(FVector3f::DotProduct(D, D) + 1.f);
		Out += Kernel * Rows[Sample];
	}
	Out += Rows[N];
	Out += Rows[N + 1] * P.X;
	Out += Rows[N + 2] * P.Y;
	Out += Rows[N + 3] * P.Z;
	return Out;
}

bool MwhOutfitFit::Solve(const UMwhOutfitSizeData& Size, TConstArrayView<FVector3f> Targets, FRbf& Out)
{
	const int32 N = Size.SampleRestPositions.Num();
	const int32 Entries = N + 4;
	if (N == 0 || Targets.Num() != N || Size.Weights.Num() != Entries * Entries)
	{
		return false;
	}
	Out.RestSamples = Size.SampleRestPositions;
	TArray<FVector3f> Delta;
	Delta.SetNumUninitialized(N);
	for (int32 Sample = 0; Sample < N; ++Sample)
	{
		Delta[Sample] = Targets[Sample] - Size.SampleRestPositions[Sample];
	}
	Out.Rows.SetNumUninitialized(Entries);
	// one row each (the sum runs over the samples in order: the same floats on every platform)
	ParallelFor(Entries, [&](int32 Row)
		{
			const float* W = Size.Weights.GetData() + int64(Row) * Entries;
			FVector3f Sum = FVector3f::ZeroVector;
			for (int32 Sample = 0; Sample < N; ++Sample)
			{
				Sum += W[Sample] * Delta[Sample];
			}
			Out.Rows[Row] = Sum;
		});
	return true;
}

bool MwhOutfitFit::Targets(const UMwhOutfitSizeData& Size, TConstArrayView<TArray<FVector3f>> FaceLods, TConstArrayView<FVector3f> BodyLod0,
	TArray<FVector3f>& Out)
{
	Out.SetNumUninitialized(Size.SampleVertices.Num());
	for (int32 Sample = 0; Sample < Size.SampleVertices.Num(); ++Sample)
	{
		// a face sample carries its LOD in bits 26..29 (the Creator's merged mesh takes the face's LOD1 with the body's LOD0)
		const int32 Ref = Size.SampleVertices[Sample];
		const bool bFace = (Ref & UMwhOutfitSizeData::FaceSampleBit) != 0;
		const int32 Lod = bFace ? (Ref >> 26) & 0xF : 0;
		const int32 Vertex = Ref & ((1 << 26) - 1);
		const TConstArrayView<FVector3f> Source = bFace ? (FaceLods.IsValidIndex(Lod) ? TConstArrayView<FVector3f>(FaceLods[Lod]) : TConstArrayView<FVector3f>())
			: BodyLod0;
		if (Ref < 0 || !Source.IsValidIndex(Vertex))
		{
			return false;
		}
		Out[Sample] = Source[Vertex];
	}
	return true;
}

void MwhOutfitFit::DeformMesh(const FRbf& Rbf, const TArray<FMwhFaceLodLayout>& Rest, TArray<TArray<FVector3f>>& OutPositions,
	TArray<TArray<uint8>>& OutTangents)
{
	OutPositions.SetNum(Rest.Num());
	OutTangents.SetNum(Rest.Num());
	for (int32 Lod = 0; Lod < Rest.Num(); ++Lod)
	{
		const FMwhFaceLodLayout& L = Rest[Lod];
		if (L.NumVertices == 0)
		{
			OutPositions[Lod].Reset();
			OutTangents[Lod].Reset();
			continue;
		}
		TArray<FVector3f>& Positions = OutPositions[Lod];
		TArray<uint8>& Tangents = OutTangents[Lod];
		Positions.SetNumUninitialized(L.NumVertices);
		Tangents = L.PackedTangents;
		ParallelChunks(L.NumVertices, 256, [&](int32 Vertex)
			{
				const FVector3f P = L.Positions[Vertex];
				const FVector3f Moved = Rbf.Deform(P);
				Positions[Vertex] = Moved;
				// the normal and the tangent as ApplyResizing moves them: the end of a unit vector, moved, minus the point
				const FVector3f Normal = MwhMesh::CookedNormal(L.PackedTangents.GetData(), L.bHighPrecisionTangents, Vertex);
				FVector3f NewNormal = (Rbf.Deform(P + Normal) - Moved).GetSafeNormal();
				if (NewNormal.IsNearlyZero())
				{
					NewNormal = Normal;
				}
				const FVector3f NewTangent = Rbf.Deform(P + L.TangentX[Vertex]) - Moved;
				MwhMesh::WriteTangentFrame(Tangents.GetData(), L.bHighPrecisionTangents, Vertex, NewTangent, L.BinormalSign[Vertex], NewNormal);
			});
	}
}

void MwhOutfitFit::FBodySurface::AddPart(TConstArrayView<FVector3f> InPositions, TConstArrayView<uint32> Indices, TConstArrayView<FWeights> InWeights)
{
	if (InWeights.Num() != InPositions.Num())
	{
		return;
	}
	const int32 Offset = Positions.Num();
	Positions.Append(InPositions.GetData(), InPositions.Num());
	Weights.Append(InWeights.GetData(), InWeights.Num());
	for (int32 I = 0; I + 2 < Indices.Num(); I += 3)
	{
		if (int32(Indices[I]) < InPositions.Num() && int32(Indices[I + 1]) < InPositions.Num() && int32(Indices[I + 2]) < InPositions.Num())
		{
			Triangles.Add(Offset + int32(Indices[I]));
			Triangles.Add(Offset + int32(Indices[I + 1]));
			Triangles.Add(Offset + int32(Indices[I + 2]));
		}
	}
}

void MwhOutfitFit::FBodySurface::Build(float CellSize)
{
	Cell = FMath::Max(CellSize, 0.1f);
	CellStart.Reset();
	CellItems.Reset();
	VertexNormals.Reset();
	if (Triangles.IsEmpty())
	{
		return;
	}
	// the vertices' normals: the sum of the unnormalized normals of their triangles (area weighted), as the render normals are made
	SumTriangleNormals(Triangles, Positions, VertexNormals);
	for (FVector3f& N : VertexNormals)
	{
		N = N.GetSafeNormal();
	}
	const FBox3f Box(Positions);
	Origin = Box.Min - FVector3f(Cell);
	const FVector3f Size = Box.Max + FVector3f(Cell) - Origin;
	Dims = FIntVector(FMath::CeilToInt32(Size.X / Cell), FMath::CeilToInt32(Size.Y / Cell), FMath::CeilToInt32(Size.Z / Cell));
	auto CellRange = [this](int32 Triangle, FIntVector& Lo, FIntVector& Hi)
	{
		FBox3f T(ForceInit);
		for (int32 K = 0; K < 3; ++K)
		{
			T += Positions[Triangles[3 * Triangle + K]];
		}
		const FVector3f L = (T.Min - Origin) / Cell, H = (T.Max - Origin) / Cell;
		Lo = FIntVector(FMath::Clamp(int32(L.X), 0, Dims.X - 1), FMath::Clamp(int32(L.Y), 0, Dims.Y - 1), FMath::Clamp(int32(L.Z), 0, Dims.Z - 1));
		Hi = FIntVector(FMath::Clamp(int32(H.X), 0, Dims.X - 1), FMath::Clamp(int32(H.Y), 0, Dims.Y - 1), FMath::Clamp(int32(H.Z), 0, Dims.Z - 1));
	};
	// each triangle in every cell its box touches, cells' triangles in triangle order (a counting sort)
	const int32 NumCells = Dims.X * Dims.Y * Dims.Z;
	CellStart.Init(0, NumCells + 1);
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		TArray<int32> Fill;
		if (Pass == 1)
		{
			for (int32 C = 0; C < NumCells; ++C)
			{
				CellStart[C + 1] += CellStart[C];
			}
			CellItems.SetNumUninitialized(CellStart[NumCells]);
			Fill = TArray<int32>(CellStart.GetData(), NumCells);
		}
		for (int32 Triangle = 0; Triangle < NumTriangles(); ++Triangle)
		{
			FIntVector Lo, Hi;
			CellRange(Triangle, Lo, Hi);
			for (int32 Z = Lo.Z; Z <= Hi.Z; ++Z)
			{
				for (int32 Y = Lo.Y; Y <= Hi.Y; ++Y)
				{
					for (int32 X = Lo.X; X <= Hi.X; ++X)
					{
						const int32 C = (Z * Dims.Y + Y) * Dims.X + X;
						Pass == 0 ? void(++CellStart[C + 1]) : void(CellItems[Fill[C]++] = Triangle);
					}
				}
			}
		}
	}
}

bool MwhOutfitFit::FBodySurface::ClosestPoint(const FVector3f& P, int32& OutTriangle, FVector3f& OutBary) const
{
	OutTriangle = INDEX_NONE;
	if (!IsValid())
	{
		return false;
	}
	const FVector3f L = (P - Origin) / Cell;
	const FIntVector Center(FMath::Clamp(FMath::FloorToInt32(L.X), 0, Dims.X - 1), FMath::Clamp(FMath::FloorToInt32(L.Y), 0, Dims.Y - 1),
		FMath::Clamp(FMath::FloorToInt32(L.Z), 0, Dims.Z - 1));
	float Best = TNumericLimits<float>::Max();
	const int32 MaxRing = FMath::Max3(Dims.X, Dims.Y, Dims.Z);
	for (int32 Ring = 0; Ring <= MaxRing; ++Ring)
	{
		const FIntVector Lo = Center - FIntVector(Ring), Hi = Center + FIntVector(Ring);
		for (int32 Z = FMath::Max(Lo.Z, 0); Z <= FMath::Min(Hi.Z, Dims.Z - 1); ++Z)
		{
			for (int32 Y = FMath::Max(Lo.Y, 0); Y <= FMath::Min(Hi.Y, Dims.Y - 1); ++Y)
			{
				for (int32 X = FMath::Max(Lo.X, 0); X <= FMath::Min(Hi.X, Dims.X - 1); ++X)
				{
					// (only the ring's shell: the inside was searched before)
					if (Ring > 0 && X != Lo.X && X != Hi.X && Y != Lo.Y && Y != Hi.Y && Z != Lo.Z && Z != Hi.Z)
					{
						continue;
					}
					const int32 C = (Z * Dims.Y + Y) * Dims.X + X;
					for (int32 Item = CellStart[C]; Item < CellStart[C + 1]; ++Item)
					{
						const int32 T = CellItems[Item];
						FVector3f Bary;
						const FVector3f Q = ClosestOnTriangle(P, Positions[Triangles[3 * T]], Positions[Triangles[3 * T + 1]], Positions[Triangles[3 * T + 2]], Bary);
						const float D2 = FVector3f::DistSquared(P, Q);
						if (D2 < Best || (D2 == Best && T < OutTriangle))
						{
							Best = D2;
							OutTriangle = T;
							OutBary = Bary;
						}
					}
				}
			}
		}
		// every triangle not met yet lies outside the searched cube of cells: done once the best is nearer than that cube's
		// faces (a face with no cells beyond it does not count)
		float Free = TNumericLimits<float>::Max();
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			if (Lo[Axis] > 0)
			{
				Free = FMath::Min(Free, FMath::Max(0.f, P[Axis] - (Origin[Axis] + Lo[Axis] * Cell)));
			}
			if (Hi[Axis] < Dims[Axis] - 1)
			{
				Free = FMath::Min(Free, FMath::Max(0.f, Origin[Axis] + (Hi[Axis] + 1) * Cell - P[Axis]));
			}
		}
		if (OutTriangle != INDEX_NONE && Best <= Free * Free)
		{
			break;
		}
	}
	return OutTriangle != INDEX_NONE;
}

FVector3f MwhOutfitFit::FBodySurface::PointAt(int32 Triangle, const FVector3f& Bary) const
{
	return Bary.X * Positions[Triangles[3 * Triangle]] + Bary.Y * Positions[Triangles[3 * Triangle + 1]] + Bary.Z * Positions[Triangles[3 * Triangle + 2]];
}

FVector3f MwhOutfitFit::FBodySurface::TriangleNormal(int32 Triangle) const
{
	const FVector3f& A = Positions[Triangles[3 * Triangle]];
	// (Unreal's front faces wind clockwise seen from the front: (C - A) x (B - A) points out)
	return FVector3f::CrossProduct(Positions[Triangles[3 * Triangle + 2]] - A, Positions[Triangles[3 * Triangle + 1]] - A).GetSafeNormal();
}

FVector3f MwhOutfitFit::FBodySurface::NormalAt(int32 Triangle, const FVector3f& Bary) const
{
	if (VertexNormals.Num() != Positions.Num())
	{
		return TriangleNormal(Triangle);
	}
	const FVector3f N = (Bary.X * VertexNormals[Triangles[3 * Triangle]] + Bary.Y * VertexNormals[Triangles[3 * Triangle + 1]] + Bary.Z * VertexNormals[Triangles[3 * Triangle + 2]])
		.GetSafeNormal();
	return N.IsNearlyZero() ? TriangleNormal(Triangle) : N;
}

void MwhOutfitFit::FBodySurface::WeightsAt(int32 Triangle, const FVector3f& Bary, int32 MaxInfluences, FWeights& Out) const
{
	// (FBoneWeights::Blend: a bone a vertex lacks counts as 0 there; the three vertices' bones summed and cut off the heap)
	FWeightSum Sum;
	for (int32 K = 0; K < 3; ++K)
	{
		for (const TPair<int32, float>& B : Weights[Triangles[3 * Triangle + K]])
		{
			AddTo(Sum, B.Key, Bary[K] * B.Value);
		}
	}
	Restrict(Sum, MaxInfluences);
	Assign(Out, Sum);
}

namespace MwhOutfitFit
{
	namespace
	{
		/** A garment vertex against the skin: the body's normal under it, how far along it the vertex is (nothing for a vertex the body has no surface for) and the distance it keeps */
		struct FPush
		{
			FVector3f Normal = FVector3f::ZeroVector;
			float Along = TNumericLimits<float>::Max();
			float Keep = 0.f;
		};

		/** What PushOutOfBody measures before it moves anything, for PushSmooth: each vertex's FPush, how far it has to go out (the layers of cloth counted in), the surface the
		 *  layer rule read and whether its cooked pairs go out together */
		struct FPushMeasured
		{
			TArray<FPush> Push;
			TArray<float> Shift;
			const FTopology::FLod* Surface = nullptr;
			bool bPairs = false;
		};
	}

	/**
	 * PushOutOfBody. With Measured it stops before it moves anything and gives what it found.
	 * bRound: the skin's interpolated normal and the true distance to it, a field without the facets of the skin's triangles (not the closest triangle's own normal and the
	 * distance along it). FixedKeep: per vertex the distance it keeps, as found before (not from the skin under it again: a vertex that has moved has another skin under it).
	 * Only: the vertices to measure when not all (the others count as far off the skin: no need, no part in the layers).
	 * CrossNormal (bRound only; under -1: off): a vertex inside the skin whose sheet crosses the skin (the cloth's normal against the skin's normal under CrossNormal) has no
	 * need: the sheets that close a garment's neck, hem and cuffs lie in the body as their maker put them. From CrossNormal to CrossWhole its need grows to the whole
	 */
	static void PushOrMeasure(const FBodySurface& Body, float Clearance, float MaxDepth, TArray<FVector3f>& Positions, const TMap<int32, float>* MobileBones, float MobileExtra,
		const FLayerRule* Layers, const FMixedClearance* Mixed, TConstArrayView<float> Share, bool bRound, TConstArrayView<float> FixedKeep, TConstArrayView<int32> Only,
		float CrossNormal, float CrossWhole, FPushMeasured* Measured);
}

void MwhOutfitFit::PushOutOfBody(const FBodySurface& Body, float Clearance, float MaxDepth, TArray<FVector3f>& Positions, const TMap<int32, float>* MobileBones, float MobileExtra,
	const FLayerRule* Layers, const FMixedClearance* Mixed, TConstArrayView<float> Share)
{
	PushOrMeasure(Body, Clearance, MaxDepth, Positions, MobileBones, MobileExtra, Layers, Mixed, Share, /*bRound*/ false, {}, {}, /*CrossNormal*/ -2.f, /*CrossWhole*/ -2.f, nullptr);
}

void MwhOutfitFit::PushOrMeasure(const FBodySurface& Body, float Clearance, float MaxDepth, TArray<FVector3f>& Positions, const TMap<int32, float>* MobileBones, float MobileExtra,
	const FLayerRule* Layers, const FMixedClearance* Mixed, TConstArrayView<float> Share, bool bRound, TConstArrayView<float> FixedKeep, TConstArrayView<int32> Only,
	float CrossNormal, float CrossWhole, FPushMeasured* Measured)
{
	const int32 Num = Positions.Num();
	// per vertex its FPush, and (Shift) how far it has to go out
	TArray<FPush> Push;
	Push.SetNum(Num);
	TArray<float> Shift;
	Shift.Init(0.f, Num);
	constexpr int32 Chunk = 256;
	const bool bSome = !Only.IsEmpty();
	const FTopology::FLod* Surface = Layers && Layers->Topology && Layers->Topology->Lods.IsValidIndex(Layers->Lod) && Layers->Topology->Lods[Layers->Lod].NumVertices == Num
		? &Layers->Topology->Lods[Layers->Lod] : nullptr;
	// (the cloth's own normals, not normalised: which of its sheets cross the skin)
	TArray<FVector3f> Cloth;
	const bool bCross = bRound && CrossNormal > -1.f && Surface && !Surface->Triangles.IsEmpty();
	if (bCross)
	{
		SumTriangleNormals(Surface->Triangles, Positions, Cloth);
	}
	ParallelChunks(bSome ? Only.Num() : Num, Chunk, [&](int32 Index)
		{
			const int32 Vertex = bSome ? Only[Index] : Index;
			int32 Triangle;
			FVector3f Bary;
			if (!Body.ClosestPoint(Positions[Vertex], Triangle, Bary))
			{
				return;
			}
			float Keep = Clearance * (Share.IsValidIndex(Vertex) ? Share[Vertex] : 1.f);
			const FVector3f TriangleNormal = Body.TriangleNormal(Triangle);
			if (FixedKeep.IsValidIndex(Vertex))
			{
				Keep = FixedKeep[Vertex];
			}
			else if ((MobileBones && MobileExtra > 0.f) || (Mixed && Mixed->ExtraCm > 0.f))
			{
				FWeights W;
				Body.WeightsAt(Triangle, Bary, MAX_TOTAL_INFLUENCES, W);
				float Mobile = 0.f, Arm = 0.f, Torso = 0.f;
				for (const TPair<int32, float>& B : W)
				{
					Mobile += MobileBones ? B.Value * MobileBones->FindRef(B.Key) : 0.f;
					Arm += Mixed && Mixed->ArmBones.Contains(B.Key) ? B.Value : 0.f;
					Torso += Mixed && Mixed->TorsoBones.Contains(B.Key) ? B.Value : 0.f;
				}
				// (none on the top of the shoulder, where the body's normal points up: Mixed->MobileUpFrom)
				const float UpFade = Mixed && Mixed->MobileUpFrom <= 1.f
					? 1.f - FMath::SmoothStep(Mixed->MobileUpFrom, FMath::Max(Mixed->MobileUpTo, Mixed->MobileUpFrom + 0.01f), TriangleNormal.Z) : 1.f;
				Keep += MobileExtra * Mobile * UpFade;
				// (the armpit and the chest's side, where the skin is shared by the arm and the torso)
				// (full where both shares are 0.3 or more, none under 0.1: the collar's and the chest front's skin has a little of the arm's weights, the elbow's none of the torso's)
				auto Gate = [](float Share) { const float X = FMath::Clamp((Share - 0.1f) / 0.2f, 0.f, 1.f); return X * X * (3.f - 2.f * X); };
				Keep += Mixed ? Mixed->ExtraCm * Gate(Arm) * Gate(Torso) : 0.f;
			}
			FPush& P = Push[Vertex];
			if (bRound)
			{
				// (inside the skin: behind its normal)
				const FVector3f Off = Positions[Vertex] - Body.PointAt(Triangle, Bary);
				P.Normal = Body.NormalAt(Triangle, Bary);
				P.Along = FVector3f::DotProduct(Off, P.Normal) < 0.f ? -Off.Size() : Off.Size();
			}
			else
			{
				P.Normal = TriangleNormal;
				P.Along = FVector3f::DotProduct(Positions[Vertex] - Body.PointAt(Triangle, Bary), P.Normal);
			}
			P.Keep = Keep;
			Shift[Vertex] = P.Along < Keep && P.Along > -MaxDepth ? Keep - P.Along : 0.f;
			// (a vertex inside the skin on a sheet that crosses it: one of the garment's inner caps, which close its neck, hem and cuffs. Pushed out to the skin
			// they took the cloth round them along: a Hoodie's hem stood in waves, 1.8 mm over 6 cm where the RBF had left 0.9)
			// (and no step at CrossNormal: eight vertices of a cuff's fold, 0.7 cm in the arm and just over it, took the whole cuff 1.4 cm out)
			if (bCross && P.Along < 0.f)
			{
				const float Facing = FVector3f::DotProduct(Cloth[Vertex].GetSafeNormal(), P.Normal);
				Shift[Vertex] *= Facing < CrossNormal ? 0.f : CrossWhole > CrossNormal ? FMath::SmoothStep(CrossNormal, CrossWhole, Facing) : 1.f;
			}
		});
	if (Surface && Layers->bFound && !Surface->Triangles.IsEmpty())
	{
		// Layers: a vertex goes out at least as far as the vertices under it in its column. The vertices that can matter are those a push
		// reaches or stands on (nearer to the body than the clearance and the reach above it); the pass is repeated for a stack of layers
		// (each takes what the one under it took). Another layer is told from the cloth round a vertex by where it lies: along the cloth's
		// own normal (the vector to a vertex of the next layer stands on the surface, the vector to a neighbour in the same sheet lies in it),
		// so a layer that folds back over the one under it, where the two meet, is found too
		TArray<FVector3f> Normals;
		SumTriangleNormals(Surface->Triangles, Positions, Normals);
		TArray<int32> Active;
		for (int32 Vertex = 0; Vertex < Num; ++Vertex)
		{
			Normals[Vertex] = Normals[Vertex].GetSafeNormal();
			if (Push[Vertex].Along < Push[Vertex].Keep + 2.f * Layers->ReachCm)
			{
				Active.Add(Vertex);
			}
		}
		const FVertexGrid Grid(Positions, Active, FMath::Sqrt(FMath::Square(Layers->ColumnCm) + FMath::Square(Layers->ReachCm)) + 0.05f);
		// (one copy for the passes: a pass writes every active vertex's push, and the others' never change)
		TArray<float> Next = Shift;
		for (int32 Pass = 0; Pass < 4; ++Pass)
		{
			ParallelChunks(Active.Num(), Chunk, [&](int32 At)
				{
					const int32 V = Active[At];
					float Most = Shift[V];
					Grid.ForNear(Positions[V], [&](int32 U)
						{
							const float Gap = Push[V].Along - Push[U].Along;
							if (U == V || Gap < Layers->MinGapCm || Gap > Layers->ReachCm)
							{
								return;
							}
							const FVector3f D = Positions[V] - Positions[U];
							const float Length = D.Size();
							// (the other layer: across the cloth, and not far sideways of it)
							if (Length < UE_SMALL_NUMBER || FMath::Abs(FVector3f::DotProduct(D, Normals[V])) < Layers->Perpendicular * Length
								|| D.SizeSquared() - FMath::Square(FVector3f::DotProduct(D, Push[V].Normal)) > FMath::Square(Layers->ColumnCm))
							{
								return;
							}
							Most = FMath::Max(Most, Shift[U]);
						});
					Next[V] = Most;
				});
			Swap(Shift, Next);
		}
	}
	// The layers of the cooked shape (found once per size, FTopology::FLod::LayerPartner): a pair goes out together, by the larger of the two pushes, along the outer vertex's direction, so
	// the order of the two and the gap between them are the cooked ones (a pair pushed on its own, or by the closest points on two sides of a crease, ended in another order:
	// the grey strip of the Shirt's placket)
	const bool bPairs = Surface && Layers->bPairs && Surface->LayerPartner.Num() == Num;
	auto EqualizePairs = [&](auto&& Copy)
	{
		for (int32 Pass = 0; Pass < 3; ++Pass)
		{
			for (int32 Vertex = 0; Vertex < Num; ++Vertex)
			{
				const int32 Inner = Surface->LayerPartner[Vertex];
				if (Inner != INDEX_NONE && !Push[Vertex].Normal.IsNearlyZero() && !Push[Inner].Normal.IsNearlyZero())
				{
					Copy(Vertex, Inner);
				}
			}
		}
	};
	if (bPairs)
	{
		EqualizePairs([&](int32 Outer, int32 Inner)
			{
				const float Larger = FMath::Max(Shift[Outer], Shift[Inner]);
				Shift[Outer] = Shift[Inner] = Larger;
				Push[Inner].Normal = Push[Outer].Normal;
			});
	}
	if (Measured)
	{
		Measured->Push = MoveTemp(Push);
		Measured->Shift = MoveTemp(Shift);
		Measured->Surface = Surface;
		Measured->bPairs = bPairs;
		return;
	}
	TArray<FVector3f> Delta;
	Delta.Init(FVector3f::ZeroVector, Num);
	for (int32 Vertex = 0; Vertex < Num; ++Vertex)
	{
		if (Shift[Vertex] > 0.f)
		{
			Delta[Vertex] = Push[Vertex].Normal * Shift[Vertex];
		}
	}
	if (Surface && Layers->SmoothPasses > 0 && Surface->NeighborStart.Num() == Num + 1)
	{
		// Smoothing: each vertex's displacement towards the average of its neighbours' (the cloth that stands off the body is not pushed, its neighbours' pushes reach it: a ramp, not a step),
		// a seam's two sides one point, and never less than the push the vertex needs along its own direction
		const float Factor = FMath::Clamp(Layers->SmoothFactor, 0.f, 1.f);
		TArray<FVector3f> Next;
		Next.SetNumUninitialized(Num);
		for (int32 Pass = 0; Pass < Layers->SmoothPasses; ++Pass)
		{
			ParallelChunks(Num, Chunk, [&](int32 Vertex)
				{
					const TConstArrayView<int32> Neighbors = Surface->NeighborsOf(Vertex);
					FVector3f Sum = FVector3f::ZeroVector;
					for (const int32 U : Neighbors)
					{
						Sum += Delta[U];
					}
					Next[Vertex] = Neighbors.IsEmpty() ? Delta[Vertex] : FMath::Lerp(Delta[Vertex], Sum / float(Neighbors.Num()), Factor);
				});
			for (int32 G = 0; G < Surface->NumGroups(); ++G)
			{
				const TConstArrayView<int32> Members = Surface->Group(G);
				FVector3f Sum = FVector3f::ZeroVector;
				for (const int32 V : Members)
				{
					Sum += Next[V];
				}
				for (const int32 V : Members)
				{
					Next[V] = Sum / float(Members.Num());
				}
			}
			for (int32 Vertex = 0; Vertex < Num; ++Vertex)
			{
				if (Shift[Vertex] > 0.f)
				{
					const float Along = FVector3f::DotProduct(Next[Vertex], Push[Vertex].Normal);
					if (Along < Shift[Vertex])
					{
						Next[Vertex] += Push[Vertex].Normal * (Shift[Vertex] - Along);
					}
				}
			}
			Swap(Delta, Next);
			if (bPairs)
			{
				EqualizePairs([&](int32 Outer, int32 Inner) { Delta[Inner] = Delta[Outer]; });
			}
		}
	}
	for (int32 Vertex = 0; Vertex < Num; ++Vertex)
	{
		Positions[Vertex] += Delta[Vertex];
	}
}

MwhOutfitFit::FSmoothLiftStats MwhOutfitFit::PushSmooth(const FBodySurface& Body, float Clearance, float MaxDepth, TArray<FVector3f>& Positions, const FSmoothLift& Settings,
	const TMap<int32, float>* MobileBones, float MobileExtra, const FLayerRule* Layers, const FMixedClearance* Mixed, TConstArrayView<float> Share)
{
	FSmoothLiftStats Stats;
	const int32 Num = Positions.Num();
	if (Num == 0)
	{
		return Stats;
	}
	constexpr int32 Chunk = 256;
	// (each vertex's links in a row of this many, the nearest when it has more: on a T-shirt's LOD 0 a vertex has 20 on average and 53 at the 95th percentile)
	constexpr int32 MaxLinks = 48;
	// (a later round measures the vertices that needed a lift or were carried further than this, cm: the others stand where they were measured, or went a little further
	// off the skin under them)
	constexpr float MovedCm = 0.2f;
	const float LinkCm = FMath::Max(Settings.LinkCm, 0.1f);
	const float Relax = FMath::Clamp(Settings.Relax, 1.f, 1.9f);
	const float DoneCm = FMath::Max(Settings.DoneCm, 0.f);
	double Mark = FPlatformTime::Seconds();
	auto Lap = [&Mark](float& Ms)
	{
		const double Now = FPlatformTime::Seconds();
		Ms += float((Now - Mark) * 1000.0);
		Mark = Now;
	};
	// ---- the first round measures every vertex, the layers of cloth counted in
	FPushMeasured First;
	PushOrMeasure(Body, Clearance, MaxDepth, Positions, MobileBones, MobileExtra, Layers, Mixed, Share, /*bRound*/ true, {}, {}, Settings.CrossNormal, Settings.CrossWhole, &First);
	Lap(Stats.MeasureMs);
	TArray<float> Need = MoveTemp(First.Shift);
	for (int32 V = 0; V < Num; ++V)
	{
		Stats.Needing += Need[V] > 0.f ? 1 : 0;
		Stats.MostNeedCm = FMath::Max(Stats.MostNeedCm, Need[V]);
		// (inside the skin, within the depth that is pushed, and without a need: a vertex of a sheet that crosses the skin)
		Stats.Crossing += First.Push[V].Along < 0.f && First.Push[V].Along > -MaxDepth && Need[V] <= 0.f ? 1 : 0;
	}
	if (Stats.MostNeedCm < 0.005f)
	{
		return Stats;
	}
	// the distance each vertex keeps and the skin's normal under it, as the first round found them: a later round measures only some of the vertices, and a vertex that
	// has moved has another skin under it, with another share of the arm's bones
	TArray<float> Keep;
	TArray<FVector3f> Skin;
	Keep.SetNumUninitialized(Num);
	Skin.SetNumUninitialized(Num);
	for (int32 V = 0; V < Num; ++V)
	{
		Keep[V] = First.Push[V].Keep;
		Skin[V] = First.Push[V].Normal;
	}
	// ---- the vertices each vertex goes out with, found once on the shape before the push: the ones within reach of it and its mesh neighbours beyond, where the skin
	// under them looks the way the skin under it does (not the trunk's across the armpit from a sleeve's). A row of MaxLinks per vertex: LinkTo, and LinkShare, each
	// link's share of the row's weights (a Gaussian of half the reach; a mesh neighbour further off than that still counts a little). Take: how much of its linked
	// vertices' mean lift a vertex takes
	TArray<int32> LinkTo, LinkCount;
	TArray<float> LinkShare, Take;
	LinkTo.SetNumUninitialized(Num * MaxLinks);
	LinkShare.SetNumUninitialized(Num * MaxLinks);
	LinkCount.Init(0, Num);
	Take.Init(1.f, Num);
	{
		TArray<int32> All;
		All.SetNumUninitialized(Num);
		for (int32 V = 0; V < Num; ++V)
		{
			All[V] = V;
		}
		const FVertexGrid Near(Positions, All, LinkCm);
		const FTopology::FLod* Mesh = First.Surface && First.Surface->NeighborStart.Num() == Num + 1 ? First.Surface : nullptr;
		const float Reach2 = LinkCm * LinkCm;
		const float Narrow = 1.f / (2.f * FMath::Square(0.5f * LinkCm));
		const float Fall2 = FMath::Square(FMath::Max(Settings.FallCm, 0.1f));
		ParallelChunks(Num, Chunk, [&](int32 V)
			{
				const FVector3f Out = Skin[V];
				if (Out.IsNearlyZero())
				{
					return;
				}
				const FVector3f P = Positions[V];
				int32* const To = &LinkTo[V * MaxLinks];
				float Far2[MaxLinks];
				int32 Count = 0;
				auto Add = [&](int32 U, float D2)
				{
					if (FVector3f::DotProduct(Skin[U], Out) <= 0.2f)
					{
						return;
					}
					int32 At = Count;
					if (Count < MaxLinks)
					{
						++Count;
					}
					else
					{
						// (the row is full: in the place of its farthest, when this one is nearer)
						At = 0;
						for (int32 I = 1; I < MaxLinks; ++I)
						{
							At = Far2[I] > Far2[At] ? I : At;
						}
						if (D2 >= Far2[At])
						{
							return;
						}
					}
					To[At] = U;
					Far2[At] = D2;
				};
				Near.ForNear(P, [&](int32 U)
					{
						const float D2 = FVector3f::DistSquared(Positions[U], P);
						if (U != V && D2 < Reach2)
						{
							Add(U, D2);
						}
					});
				if (Mesh)
				{
					for (const int32 U : Mesh->NeighborsOf(V))
					{
						const float D2 = FVector3f::DistSquared(Positions[U], P);
						if (D2 >= Reach2)
						{
							Add(U, D2);
						}
					}
				}
				float* const Part = &LinkShare[V * MaxLinks];
				float Sum = 0.f, Spread = 0.f;
				for (int32 I = 0; I < Count; ++I)
				{
					Part[I] = FMath::Max(FMath::Exp(-Far2[I] * Narrow), 0.02f);
					Sum += Part[I];
					Spread += Part[I] * Far2[I];
				}
				for (int32 I = 0; I < Count; ++I)
				{
					Part[I] /= Sum;
				}
				LinkCount[V] = Count;
				// (the linked vertices' mean is one step of a diffusion over their mean square distance: with this share of it the lift falls to 1/e over FallCm)
				Take[V] = Count > 0 ? 1.f / (1.f + Spread / Sum / (4.f * Fall2)) : 1.f;
			});
	}
	Lap(Stats.LinkMs);
	// (a cooked pair of layers goes out as one: Copy(outer, inner) for each pair, three times over for a stack of them)
	auto ForPairs = [&First, &Skin, Num](auto&& Copy)
	{
		for (int32 Pass = 0; First.bPairs && Pass < 3; ++Pass)
		{
			for (int32 Vertex = 0; Vertex < Num; ++Vertex)
			{
				const int32 Inner = First.Surface->LayerPartner[Vertex];
				if (Inner != INDEX_NONE && !Skin[Vertex].IsNearlyZero() && !Skin[Inner].IsNearlyZero())
				{
					Copy(Vertex, Inner);
				}
			}
		}
	};
	// (Total: each vertex's lift of all rounds; Check: the vertices a later round measures)
	TArray<float> Lift, Total;
	Total.Init(0.f, Num);
	TArray<int32> Awake;
	TArray<uint8> IsAwake, HasSpread, Check;
	Check.Init(0, Num);
	TArray<FVector3f> Way, NextWay;
	const int32 Rounds = FMath::Max(Settings.Rounds, 1);
	for (int32 Round = 0; Round < Rounds; ++Round)
	{
		if (Round > 0)
		{
			// ---- what the rounds before left under the clearance, each vertex by SecondCapCm at most
			TArray<int32> Moved;
			for (int32 V = 0; V < Num; ++V)
			{
				if (Check[V] != 0)
				{
					Moved.Add(V);
				}
			}
			if (Moved.IsEmpty())
			{
				break;
			}
			FPushMeasured Again;
			PushOrMeasure(Body, Clearance, MaxDepth, Positions, nullptr, 0.f, Layers, nullptr, Share, /*bRound*/ true, Keep, Moved, Settings.CrossNormal, Settings.CrossWhole, &Again);
			const float Cap = FMath::Max(Settings.SecondCapCm, 0.f);
			int32 Lacking = 0;
			float Most = 0.f;
			for (int32 V = 0; V < Num; ++V)
			{
				Lacking += Again.Shift[V] > 0.05f ? 1 : 0;
				Most = FMath::Max(Most, Again.Shift[V]);
				Need[V] = FMath::Min(Again.Shift[V], Cap);
			}
			for (const int32 V : Moved)
			{
				if (!Again.Push[V].Normal.IsNearlyZero())
				{
					Skin[V] = Again.Push[V].Normal;
				}
			}
			Lap(Stats.MeasureMs);
			if (Round == 1)
			{
				Stats.LeftAfterFirst = Lacking;
				Stats.LeftMostCm = Most;
				Stats.SecondMeasured = Moved.Num();
			}
			if (FMath::Min(Most, Cap) < 0.005f)
			{
				break;
			}
		}
		// ---- the lift: nowhere less than the need, elsewhere what the linked vertices hold up, laid out only as far as it reaches: the vertices with a need are awake,
		// and the linked vertices of one whose lift is over DoneCm wake up. One vertex after the other, each over the mark by Relax
		Lift = Need;
		Awake.Reset();
		IsAwake.Init(0, Num);
		HasSpread.Init(0, Num);
		for (int32 V = 0; V < Num; ++V)
		{
			if (Need[V] > 0.f && LinkCount[V] > 0)
			{
				IsAwake[V] = 1;
				Awake.Add(V);
			}
		}
		int32 Used = 0;
		for (int32 Sweep = 0; Sweep < Settings.Sweeps; ++Sweep)
		{
			const int32 Before = Awake.Num();
			for (int32 At = 0; At < Before; ++At)
			{
				const int32 V = Awake[At];
				if (HasSpread[V] == 0 && Lift[V] > DoneCm)
				{
					HasSpread[V] = 1;
					for (int32 I = 0; I < LinkCount[V]; ++I)
					{
						const int32 U = LinkTo[V * MaxLinks + I];
						if (IsAwake[U] == 0 && LinkCount[U] > 0)
						{
							IsAwake[U] = 1;
							Awake.Add(U);
						}
					}
				}
			}
			// (there and back: no end of the garment comes first every time)
			const bool bBack = (Sweep & 1) != 0;
			const int32 Count = Awake.Num();
			float Changed = 0.f;
			for (int32 Index = 0; Index < Count; ++Index)
			{
				const int32 V = Awake[bBack ? Count - 1 - Index : Index];
				const int32* const To = &LinkTo[V * MaxLinks];
				const float* const Part = &LinkShare[V * MaxLinks];
				float Mean = 0.f;
				for (int32 I = 0; I < LinkCount[V]; ++I)
				{
					Mean += Part[I] * Lift[To[I]];
				}
				const float Wanted = FMath::Max(Lift[V] + Relax * (Take[V] * Mean - Lift[V]), Need[V]);
				Changed = FMath::Max(Changed, FMath::Abs(Wanted - Lift[V]));
				Lift[V] = Wanted;
			}
			Used = Sweep + 1;
			// (a sweep that woke no vertex and changed no lift by more than DoneCm is the last)
			if (Changed < DoneCm && Count == Before)
			{
				break;
			}
		}
		if (Round == 0)
		{
			Stats.Sweeps = Used;
			Stats.Awake = Awake.Num();
		}
		else if (Round == 1)
		{
			Stats.SecondAwake = Awake.Num();
		}
		// (a cooked pair of layers: by the larger of the two, as their needs are)
		ForPairs([&Lift](int32 Outer, int32 Inner) { Lift[Outer] = Lift[Inner] = FMath::Max(Lift[Outer], Lift[Inner]); });
		Lap(Stats.SolveMs);
		// ---- which way: the skin's normals under the linked vertices, each by how far its vertex goes, blended
		Way.Init(FVector3f::ZeroVector, Num);
		NextWay.Init(FVector3f::ZeroVector, Num);
		for (const int32 V : Awake)
		{
			Way[V] = Skin[V] * Lift[V];
		}
		for (int32 Pass = 0; Pass < Settings.WayPasses; ++Pass)
		{
			ParallelChunks(Awake.Num(), Chunk, [&](int32 At)
				{
					const int32 V = Awake[At];
					const int32* const To = &LinkTo[V * MaxLinks];
					const float* const Part = &LinkShare[V * MaxLinks];
					FVector3f Sum = FVector3f::ZeroVector;
					for (int32 I = 0; I < LinkCount[V]; ++I)
					{
						Sum += Way[To[I]] * Part[I];
					}
					NextWay[V] = 0.5f * (Way[V] + Sum);
				});
			Swap(Way, NextWay);
		}
		// (a vertex the lift's layout did not reach, a pair's other layer or one without links, goes along the normal of the skin under it)
		TArray<FVector3f>& Delta = NextWay;
		for (int32 V = 0; V < Num; ++V)
		{
			FVector3f Direction = Way[V].GetSafeNormal();
			if (Direction.IsNearlyZero())
			{
				Direction = Skin[V];
			}
			Delta[V] = Direction * Lift[V];
		}
		ForPairs([&Delta](int32 Outer, int32 Inner) { Delta[Inner] = Delta[Outer]; });
		// (the vertices at one place of the cooked shape, a seam's two sides: one move)
		if (First.Surface)
		{
			auto Level = [&Delta](TConstArrayView<int32> Members)
			{
				FVector3f Sum = FVector3f::ZeroVector;
				for (const int32 V : Members)
				{
					Sum += Delta[V];
				}
				for (const int32 V : Members)
				{
					Delta[V] = Sum / float(Members.Num());
				}
			};
			if (First.Surface->NumPlaces() > 0)
			{
				for (int32 Index = 0; Index < First.Surface->NumPlaces(); ++Index)
				{
					Level(First.Surface->Place(Index));
				}
			}
			else
			{
				for (int32 Index = 0; Index < First.Surface->NumGroups(); ++Index)
				{
					Level(First.Surface->Group(Index));
				}
			}
		}
		for (int32 V = 0; V < Num; ++V)
		{
			Positions[V] += Delta[V];
			Total[V] += Lift[V];
			if (Need[V] > 0.f || Total[V] > MovedCm)
			{
				Check[V] = 1;
			}
		}
		Lap(Stats.WayMs);
	}
	for (int32 V = 0; V < Num; ++V)
	{
		Stats.MostLiftCm = FMath::Max(Stats.MostLiftCm, Total[V]);
	}
	return Stats;
}

int32 MwhOutfitFit::LockLayerWeights(const FTopology::FLod& Lod, TArray<FWeights>& Weights, bool bAcross)
{
	const int32 Num = Lod.NumVertices;
	const TArray<int32>& Over = bAcross ? Lod.LockOuter : Lod.LayerOuter;
	if (Num == 0 || Weights.Num() != Num || Over.Num() != Num)
	{
		return 0;
	}
	// (the outermost layer first: the vertices over one that has another over it are done before it, in passes: a stack is three layers at most)
	int32 Locked = 0;
	for (int32 Pass = 0; Pass < 3; ++Pass)
	{
		for (int32 Vertex = 0; Vertex < Num; ++Vertex)
		{
			const int32 Outer = Over[Vertex];
			if (Outer != INDEX_NONE && !Weights[Outer].IsEmpty())
			{
				Locked += Pass == 0 ? 1 : 0;
				Weights[Vertex] = Weights[Outer];
			}
		}
	}
	return Locked;
}

void MwhOutfitFit::OutwardNormals(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, float LeastAway, TArray<FVector3f>& Out)
{
	const int32 Num = Positions.Num();
	Out.Init(FVector3f::ZeroVector, Num);
	if (Num == 0 || Lod.NumVertices != Num)
	{
		return;
	}
	for (int32 T = 0; T + 2 < Lod.Triangles.Num(); T += 3)
	{
		// (a triangle goes round clockwise as seen from outside)
		const int32 A = Lod.Triangles[T];
		const int32 B = Lod.Triangles[T + 1];
		const int32 C = Lod.Triangles[T + 2];
		const FVector3f N = FVector3f::CrossProduct(Positions[C] - Positions[A], Positions[B] - Positions[A]);
		Out[A] += N;
		Out[B] += N;
		Out[C] += N;
	}
	FVector3f Middle = FVector3f::ZeroVector;
	for (const FVector3f& P : Positions)
	{
		Middle += P / float(Num);
	}
	for (int32 V = 0; V < Num; ++V)
	{
		const FVector3f Away = FVector3f(Positions[V].X - Middle.X, Positions[V].Y - Middle.Y, 0.f).GetSafeNormal();
		if (!Out[V].Normalize() || FVector3f::DotProduct(Out[V], Away) <= LeastAway)
		{
			Out[V] = FVector3f::ZeroVector;
		}
	}
}

int32 MwhOutfitFit::StackTops(const FTopology::FLod& Lod, const FBodySurface& Body, TConstArrayView<FVector3f> Positions, TArray<int32>& OutTop)
{
	const int32 Num = Lod.NumVertices;
	OutTop.SetNumUninitialized(FMath::Max(Num, 0));
	for (int32 V = 0; V < Num; ++V)
	{
		OutTop[V] = V;
	}
	if (Num == 0 || Positions.Num() != Num || Lod.LayerPartner.Num() != Num || Lod.LayerOuter.Num() != Num || Lod.LayerFolded.Num() != Num || Lod.NeighborStart.Num() != Num + 1)
	{
		return 0;
	}
	// the other sheet of a fold, per vertex: the vertex behind it that faces the other way, or the one that has it behind itself so
	TArray<int32> Mate;
	Mate.Init(INDEX_NONE, Num);
	for (int32 V = 0; V < Num; ++V)
	{
		if (Lod.LayerPartner[V] != INDEX_NONE && Lod.LayerFolded[V])
		{
			Mate[V] = Lod.LayerPartner[V];
		}
	}
	for (int32 V = 0; V < Num; ++V)
	{
		const int32 Over = Lod.LayerOuter[V];
		if (Mate[V] == INDEX_NONE && Over != INDEX_NONE && Lod.LayerFolded[Over])
		{
			Mate[V] = Over;
		}
	}
	// how far over the skin each of them lies (under it: negative)
	TArray<float> Height;
	Height.Init(0.f, Num);
	ParallelChunks(Num, 256, [&](int32 V)
		{
			int32 Triangle;
			FVector3f Bary;
			if (Mate[V] != INDEX_NONE && Body.ClosestPoint(Positions[V], Triangle, Bary))
			{
				const FVector3f Offset = Positions[V] - Body.PointAt(Triangle, Bary);
				Height[V] = FVector3f::DotProduct(Offset, Body.TriangleNormal(Triangle)) < 0.f ? -Offset.Size() : Offset.Size();
			}
		});
	// each connected piece of a folded sheet is the outer or the inner one as a whole: in an armpit a sleeve's outer sheet is nearer the trunk than its inner sheet is to the arm,
	// and vertex by vertex the leading sheet would change there
	TArray<int32> Piece, Stack;
	Piece.Init(INDEX_NONE, Num);
	TArray<float> Sum;
	for (int32 Seed = 0; Seed < Num; ++Seed)
	{
		if (Mate[Seed] == INDEX_NONE || Piece[Seed] != INDEX_NONE)
		{
			continue;
		}
		const int32 Index = Sum.Add(0.f);
		Piece[Seed] = Index;
		Stack.Reset();
		Stack.Add(Seed);
		while (!Stack.IsEmpty())
		{
			const int32 V = Stack.Pop(EAllowShrinking::No);
			const float Gap = FVector3f::Dist(Positions[V], Positions[Mate[V]]);
			Sum[Index] += FMath::Clamp(Height[V] - Height[Mate[V]], -Gap, Gap);
			for (int32 A = Lod.NeighborStart[V]; A < Lod.NeighborStart[V + 1]; ++A)
			{
				const int32 U = Lod.Neighbors[A];
				if (Mate[U] != INDEX_NONE && Piece[U] == INDEX_NONE)
				{
					Piece[U] = Index;
					Stack.Add(U);
				}
			}
		}
	}
	// the vertex over each: a layer that faces the same way and has it behind it, or the outer sheet of its fold
	TArray<int32> Over;
	Over.Init(INDEX_NONE, Num);
	for (int32 V = 0; V < Num; ++V)
	{
		const int32 Outer = Lod.LayerOuter[V];
		if (Outer != INDEX_NONE && !Lod.LayerFolded[Outer])
		{
			Over[V] = Outer;
		}
		else if (Mate[V] != INDEX_NONE && Sum[Piece[V]] < 0.f)
		{
			Over[V] = Mate[V];
		}
	}
	int32 Stacked = 0;
	for (int32 V = 0; V < Num; ++V)
	{
		// (up a stack of four at most; two sheets that each take the other for the outer one: the lower index leads)
		int32 Top = V;
		for (int32 Hop = 0; Hop < 3 && Over[Top] != INDEX_NONE; ++Hop)
		{
			const int32 Next = Over[Top];
			if (Over[Next] == Top && Top < Next)
			{
				break;
			}
			Top = Next;
		}
		OutTop[V] = Top;
	}
	// (every vertex names a vertex that names itself, whatever the order they are read in)
	for (int32 Round = 0; Round < 3; ++Round)
	{
		for (int32 V = 0; V < Num; ++V)
		{
			OutTop[V] = OutTop[OutTop[V]];
		}
	}
	for (int32 V = 0; V < Num; ++V)
	{
		Stacked += OutTop[V] != V ? 1 : 0;
	}
	return Stacked;
}

int32 MwhOutfitFit::LockStackWeights(TConstArrayView<int32> Top, TArray<FWeights>& Weights)
{
	int32 Locked = 0;
	for (int32 V = 0; V < Top.Num() && Top.Num() == Weights.Num(); ++V)
	{
		if (Top[V] != V && Weights.IsValidIndex(Top[V]) && !Weights[Top[V]].IsEmpty())
		{
			Weights[V] = Weights[Top[V]];
			++Locked;
		}
	}
	return Locked;
}

void MwhOutfitFit::TransferWeights(const FBodySurface& Body, TConstArrayView<FVector3f> Positions, int32 MaxInfluences, TArray<FWeights>& Out)
{
	Out.SetNum(Positions.Num());
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			int32 Triangle;
			FVector3f Bary;
			Out[Vertex].Reset();
			if (Body.ClosestPoint(Positions[Vertex], Triangle, Bary))
			{
				Body.WeightsAt(Triangle, Bary, MaxInfluences, Out[Vertex]);
			}
		});
}

MwhOutfitFit::FInpaintStats MwhOutfitFit::TransferWeightsInpaint(const FBodySurface& Body, const FTopology& Topology, int32 LodIndex, TConstArrayView<FVector3f> Positions,
	int32 MaxInfluences, const FInpaintSettings& Settings, TArray<FWeights>& Out)
{
	FInpaintStats Stats;
	const int32 N = Positions.Num();
	Stats.Vertices = N;
	Out.SetNum(N);
	// per vertex: the weights at its closest point on the body, how far that is and the body's normal there
	TArray<float> Distance;
	Distance.Init(0.f, N);
	TArray<FVector3f> BodyNormal;
	BodyNormal.Init(FVector3f::ZeroVector, N);
	ParallelChunks(N, 256, [&](int32 Vertex)
		{
			int32 Triangle;
			FVector3f Bary;
			Out[Vertex].Reset();
			if (Body.ClosestPoint(Positions[Vertex], Triangle, Bary))
			{
				Body.WeightsAt(Triangle, Bary, MaxInfluences, Out[Vertex]);
				Distance[Vertex] = FVector3f::Distance(Positions[Vertex], Body.PointAt(Triangle, Bary));
				BodyNormal[Vertex] = Body.NormalAt(Triangle, Bary);
			}
		});
	const FTopology::FLod* Surface = Topology.Lods.IsValidIndex(LodIndex) && Topology.Lods[LodIndex].NumVertices == N && !Topology.Lods[LodIndex].Triangles.IsEmpty()
		? &Topology.Lods[LodIndex] : nullptr;
	if (!Surface || N == 0)
	{
		Stats.Matched = N;
		return Stats;
	}
	// the garment's own normals (area weighted) and the radius a match may lie within
	TArray<FVector3f> Normals;
	SumTriangleNormals(Surface->Triangles, Positions, Normals);
	const FBox3f Box(Positions.GetData(), N);
	const float Radius = Settings.RadiusFraction * Box.GetSize().Size();
	const float CosLimit = FMath::Cos(FMath::DegreesToRadians(Settings.NormalDeg));
	TArray<uint8> Matched;
	Matched.Init(0, N);
	for (int32 V = 0; V < N; ++V)
	{
		if (Out[V].IsEmpty() || Distance[V] > Radius)
		{
			continue;
		}
		const float Facing = FVector3f::DotProduct(Normals[V].GetSafeNormal(), BodyNormal[V]);
		Matched[V] = Facing >= CosLimit || (Settings.bLayered && -Facing >= CosLimit) ? 1 : 0;
	}
	// the nodes: a vertex, or the boundary vertices that share its position (a seam's two sides) as one
	TArray<int32> NodeOf;
	NodeOf.SetNumUninitialized(N);
	for (int32 V = 0; V < N; ++V)
	{
		NodeOf[V] = V;
	}
	for (int32 G = 0; G < Surface->NumGroups(); ++G)
	{
		int32 Rep = MAX_int32;
		for (const int32 V : Surface->Group(G))
		{
			Rep = FMath::Min(Rep, V);
		}
		for (const int32 V : Surface->Group(G))
		{
			NodeOf[V] = Rep;
		}
	}
	// the cotangent weights of the garment's edges between nodes in its fitted shape (a negative one, an obtuse corner, held at a small positive: the interpolation then stays a mix of
	// the matched weights)
	TMap<uint64, float> EdgeWeight;
	auto Cotangent = [](const FVector3f& U, const FVector3f& V)
	{
		const float Area2 = FVector3f::CrossProduct(U, V).Size();
		return Area2 > UE_SMALL_NUMBER ? FVector3f::DotProduct(U, V) / Area2 : 0.f;
	};
	for (int32 At = 0; At + 2 < Surface->Triangles.Num(); At += 3)
	{
		const int32 A = Surface->Triangles[At], B = Surface->Triangles[At + 1], C = Surface->Triangles[At + 2];
		if (A >= N || B >= N || C >= N)
		{
			continue;
		}
		const int32 Na = NodeOf[A], Nb = NodeOf[B], Nc = NodeOf[C];
		if (Na == Nb || Nb == Nc || Na == Nc)
		{
			continue;
		}
		const FVector3f &Pa = Positions[A], &Pb = Positions[B], &Pc = Positions[C];
		EdgeWeight.FindOrAdd(EdgeKey(Nb, Nc)) += 0.5f * Cotangent(Pb - Pa, Pc - Pa);
		EdgeWeight.FindOrAdd(EdgeKey(Na, Nc)) += 0.5f * Cotangent(Pa - Pb, Pc - Pb);
		EdgeWeight.FindOrAdd(EdgeKey(Na, Nb)) += 0.5f * Cotangent(Pa - Pc, Pb - Pc);
	}
	TArray<int32> AdjStart;
	AdjStart.Init(0, N + 1);
	for (const TPair<uint64, float>& Edge : EdgeWeight)
	{
		++AdjStart[int32(Edge.Key >> 32) + 1];
		++AdjStart[int32(Edge.Key & 0xffffffffu) + 1];
	}
	for (int32 V = 0; V < N; ++V)
	{
		AdjStart[V + 1] += AdjStart[V];
	}
	TArray<TPair<int32, float>> Adjacent;
	Adjacent.SetNumUninitialized(AdjStart[N]);
	{
		TArray<int32> Fill(AdjStart.GetData(), N);
		for (const TPair<uint64, float>& Edge : EdgeWeight)
		{
			const int32 A = int32(Edge.Key >> 32), B = int32(Edge.Key & 0xffffffffu);
			const float W = FMath::Max(Edge.Value, 0.01f);
			Adjacent[Fill[A]++] = { B, W };
			Adjacent[Fill[B]++] = { A, W };
		}
		for (int32 V = 0; V < N; ++V)
		{
			Algo::Sort(MakeArrayView(Adjacent.GetData() + AdjStart[V], AdjStart[V + 1] - AdjStart[V]),
				[](const TPair<int32, float>& X, const TPair<int32, float>& Y) { return X.Key < Y.Key; });
		}
	}
	// a node is fixed when any of its vertices matched (they lie at one point): it takes that vertex's weights, and the weights of its other vertices
	TArray<int32> FixedFrom;
	FixedFrom.Init(INDEX_NONE, N);
	for (int32 V = 0; V < N; ++V)
	{
		if (Matched[V] && FixedFrom[NodeOf[V]] == INDEX_NONE)
		{
			FixedFrom[NodeOf[V]] = V;
		}
	}
	for (int32 V = 0; V < N; ++V)
	{
		if (FixedFrom[NodeOf[V]] != INDEX_NONE && !Matched[V])
		{
			Out[V] = Out[FixedFrom[NodeOf[V]]];
			Matched[V] = 1;
		}
		Stats.Matched += Matched[V];
	}
	// the connected pieces of the free nodes (not fixed), each solved with the fixed nodes it touches
	TArray<int32> Component;
	Component.Init(INDEX_NONE, N);
	TArray<int32> Local;
	Local.Init(INDEX_NONE, N);
	TArray<FWeights> Solved;
	Solved.SetNum(N);
	TArray<uint8> IsSolved;
	IsSolved.Init(0, N);
	for (int32 Start = 0; Start < N; ++Start)
	{
		if (NodeOf[Start] != Start || FixedFrom[Start] != INDEX_NONE || Component[Start] != INDEX_NONE || AdjStart[Start] == AdjStart[Start + 1])
		{
			continue;
		}
		TArray<int32> Nodes;
		Nodes.Add(Start);
		Component[Start] = Start;
		TArray<int32> Anchors;
		for (int32 Head = 0; Head < Nodes.Num(); ++Head)
		{
			const int32 V = Nodes[Head];
			for (int32 A = AdjStart[V]; A < AdjStart[V + 1]; ++A)
			{
				const int32 U = Adjacent[A].Key;
				if (FixedFrom[U] != INDEX_NONE)
				{
					Anchors.AddUnique(U);
				}
				else if (Component[U] == INDEX_NONE)
				{
					Component[U] = Start;
					Nodes.Add(U);
				}
			}
		}
		if (Anchors.IsEmpty())
		{
			// (a piece no matched vertex touches: it keeps what the closest points gave)
			Stats.Unanchored += Nodes.Num();
			continue;
		}
		// the bones of the weights it is made of
		TArray<int32> Bones;
		for (const int32 U : Anchors)
		{
			for (const TPair<int32, float>& B : Out[FixedFrom[U]])
			{
				Bones.AddUnique(B.Key);
			}
		}
		Bones.Sort();
		const int32 Num = Nodes.Num(), NumBones = Bones.Num();
		for (int32 I = 0; I < Num; ++I)
		{
			Local[Nodes[I]] = I;
		}
		// the system: diagonal, off-diagonals among the free nodes, and per bone the right-hand side from the fixed neighbours
		TArray<float> Diagonal;
		Diagonal.Init(0.f, Num);
		TArray<int32> RowStart;
		RowStart.SetNumUninitialized(Num + 1);
		TArray<int32> Column;
		TArray<float> Value;
		TArray<float> Rhs;
		Rhs.Init(0.f, Num * NumBones);
		for (int32 I = 0; I < Num; ++I)
		{
			RowStart[I] = Column.Num();
			const int32 V = Nodes[I];
			for (int32 A = AdjStart[V]; A < AdjStart[V + 1]; ++A)
			{
				const int32 U = Adjacent[A].Key;
				const float W = Adjacent[A].Value;
				Diagonal[I] += W;
				if (FixedFrom[U] == INDEX_NONE)
				{
					Column.Add(Local[U]);
					Value.Add(W);
				}
				else
				{
					for (int32 Channel = 0; Channel < NumBones; ++Channel)
					{
						Rhs[Channel * Num + I] += W * WeightOf(Out[FixedFrom[U]], Bones[Channel]);
					}
				}
			}
		}
		RowStart[Num] = Column.Num();
		// where each bone's weight starts: the nearest anchor's (breadth first from the free nodes that touch a fixed one)
		TArray<float> Field;
		Field.Init(0.f, Num * NumBones);
		{
			TArray<int32> Order;
			TArray<uint8> Seen;
			Seen.Init(0, Num);
			for (int32 I = 0; I < Num; ++I)
			{
				float Total = 0.f;
				for (int32 Channel = 0; Channel < NumBones; ++Channel)
				{
					Total += Rhs[Channel * Num + I];
				}
				if (Total > 0.f)
				{
					for (int32 Channel = 0; Channel < NumBones; ++Channel)
					{
						Field[Channel * Num + I] = Rhs[Channel * Num + I] / Total;
					}
					Seen[I] = 1;
					Order.Add(I);
				}
			}
			for (int32 Head = 0; Head < Order.Num(); ++Head)
			{
				const int32 I = Order[Head];
				for (int32 K = RowStart[I]; K < RowStart[I + 1]; ++K)
				{
					const int32 J = Column[K];
					if (!Seen[J])
					{
						Seen[J] = 1;
						Order.Add(J);
						for (int32 Channel = 0; Channel < NumBones; ++Channel)
						{
							Field[Channel * Num + J] = Field[Channel * Num + I];
						}
					}
				}
			}
		}
		// conjugate gradients per bone (the matrix is symmetric, positive definite: the Dirichlet energy with the fixed nodes' values held), Jacobi preconditioned, from that start
		TArray<int32> Iterations;
		Iterations.Init(0, NumBones);
		ParallelFor(NumBones, [&](int32 Channel)
			{
				float* X = Field.GetData() + Channel * Num;
				const float* B = Rhs.GetData() + Channel * Num;
				TArray<float> R, P, Ap, Z;
				R.SetNumUninitialized(Num);
				P.SetNumUninitialized(Num);
				Ap.SetNumUninitialized(Num);
				Z.SetNumUninitialized(Num);
				auto Multiply = [&](const float* In, float* Result)
				{
					for (int32 I = 0; I < Num; ++I)
					{
						float Sum = Diagonal[I] * In[I];
						for (int32 K = RowStart[I]; K < RowStart[I + 1]; ++K)
						{
							Sum -= Value[K] * In[Column[K]];
						}
						Result[I] = Sum;
					}
				};
				Multiply(X, Ap.GetData());
				double RZ = 0.0;
				float Worst = 0.f;
				for (int32 I = 0; I < Num; ++I)
				{
					R[I] = B[I] - Ap[I];
					Z[I] = R[I] / Diagonal[I];
					P[I] = Z[I];
					RZ += double(R[I]) * Z[I];
					Worst = FMath::Max(Worst, FMath::Abs(Z[I]));
				}
				int32 Iteration = 0;
				while (Worst > Settings.Tolerance && Iteration < Settings.MaxIterations && RZ > 0.0)
				{
					Multiply(P.GetData(), Ap.GetData());
					double PAp = 0.0;
					for (int32 I = 0; I < Num; ++I)
					{
						PAp += double(P[I]) * Ap[I];
					}
					if (PAp <= 0.0)
					{
						break;
					}
					const float Alpha = float(RZ / PAp);
					double RZNext = 0.0;
					Worst = 0.f;
					for (int32 I = 0; I < Num; ++I)
					{
						X[I] += Alpha * P[I];
						R[I] -= Alpha * Ap[I];
						Z[I] = R[I] / Diagonal[I];
						RZNext += double(R[I]) * Z[I];
						Worst = FMath::Max(Worst, FMath::Abs(Z[I]));
					}
					const float Beta = float(RZNext / RZ);
					RZ = RZNext;
					for (int32 I = 0; I < Num; ++I)
					{
						P[I] = Z[I] + Beta * P[I];
					}
					++Iteration;
				}
				Iterations[Channel] = Iteration;
			});
		for (int32 Channel = 0; Channel < NumBones; ++Channel)
		{
			Stats.Iterations = FMath::Max(Stats.Iterations, Iterations[Channel]);
		}
		// the interpolated weights (a bone's value under 1/512 dropped, the strongest kept, normalized)
		for (int32 I = 0; I < Num; ++I)
		{
			FWeightSum W;
			for (int32 Channel = 0; Channel < NumBones; ++Channel)
			{
				const float Weight = Field[Channel * Num + I];
				if (Weight > 1.f / 512.f)
				{
					W.Add({ Bones[Channel], Weight });
				}
			}
			Restrict(W, MaxInfluences);
			Assign(Solved[Nodes[I]], W);
			IsSolved[Nodes[I]] = 1;
			Local[Nodes[I]] = INDEX_NONE;
		}
	}
	for (int32 V = 0; V < N; ++V)
	{
		if (IsSolved[NodeOf[V]] && !Solved[NodeOf[V]].IsEmpty())
		{
			Out[V] = Solved[NodeOf[V]];
			++Stats.Free;
		}
	}
	return Stats;
}

void MwhOutfitFit::BlendWeights(const FBodySurface& Body, TConstArrayView<FVector3f> Positions, float Near, float Far, TConstArrayView<FWeights> Own,
	TArray<FWeights>& InOutTransferred)
{
	if (Own.Num() != Positions.Num() || InOutTransferred.Num() != Positions.Num() || Far <= Near)
	{
		return;
	}
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			int32 Triangle;
			FVector3f Bary;
			if (Own[Vertex].IsEmpty() || !Body.ClosestPoint(Positions[Vertex], Triangle, Bary))
			{
				return;
			}
			// (1 where the cloth lies on the body, 0 where it hangs away from it, a smooth step between)
			const float Away = FVector3f::Distance(Positions[Vertex], Body.PointAt(Triangle, Bary));
			const float X = FMath::Clamp((Away - Near) / (Far - Near), 0.f, 1.f);
			const float Transferred = 1.f - X * X * (3.f - 2.f * X);
			if (Transferred >= 1.f)
			{
				return;
			}
			FWeightSum Mixed;
			for (const TPair<int32, float>& B : InOutTransferred[Vertex])
			{
				AddTo(Mixed, B.Key, B.Value * Transferred);
			}
			for (const TPair<int32, float>& B : Own[Vertex])
			{
				AddTo(Mixed, B.Key, B.Value * (1.f - Transferred));
			}
			Restrict(Mixed, MAX_TOTAL_INFLUENCES);
			Assign(InOutTransferred[Vertex], Mixed);
		});
}

namespace
{
	/** The vertices within two rings of V, on its own side of the seam it lies on, without those of its place */
	void TwoRings(const MwhOutfitFit::FTopology::FLod& Lod, TConstArrayView<int32> Place, int32 V, TArray<int32>& Out)
	{
		Out.Reset();
		for (const int32 U : Lod.NeighborsOf(V))
		{
			Out.AddUnique(U);
			for (const int32 Next : Lod.NeighborsOf(U))
			{
				Out.AddUnique(Next);
			}
		}
		Out.RemoveAllSwap([&Place](int32 U) { return Place.Contains(U); }, EAllowShrinking::No);
	}
}

void MwhOutfitFit::WeldPlaces(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Cooked, TArray<FVector3f>& Positions)
{
	if (Positions.Num() != Lod.NumVertices || Cooked.Num() != Lod.NumVertices)
	{
		return;
	}
	TArray<TPair<int32, FVector3f>> Welded;
	TArray<int32> Ring;
	TArray<float> Moves;
	for (int32 P = 0; P < Lod.NumPlaces(); ++P)
	{
		const TConstArrayView<int32> Place = Lod.Place(P);
		FVector3f Sum = FVector3f::ZeroVector;
		float Apart = 0.f;
		for (const int32 V : Place)
		{
			Sum += Positions[V];
			Apart = FMath::Max(Apart, FVector3f::Dist(Positions[V], Positions[Place[0]]));
		}
		if (Apart == 0.f)
		{
			continue;
		}
		float Total = float(Place.Num());
		if (Apart > 0.002f)
		{
			// (how the cloth round the place moved: the median of each side's two rings, and the mean of the sides)
			FVector3f Centre = FVector3f::ZeroVector;
			int32 Sides = 0;
			for (const int32 V : Place)
			{
				TwoRings(Lod, Place, V, Ring);
				for (int32 Axis = 0; Axis < 3 && !Ring.IsEmpty(); ++Axis)
				{
					Moves.Reset();
					for (const int32 U : Ring)
					{
						Moves.Add(Positions[U][Axis] - Cooked[U][Axis]);
					}
					Moves.Sort();
					Centre[Axis] += Moves[Moves.Num() / 2];
				}
				Sides += Ring.IsEmpty() ? 0 : 1;
			}
			if (Sides > 0)
			{
				Centre /= float(Sides);
				Sum = FVector3f::ZeroVector;
				Total = 0.f;
				for (const int32 V : Place)
				{
					const float Share = 1.f / (FVector3f::DistSquared(Positions[V] - Cooked[V], Centre) + FMath::Square(0.05f));
					Sum += Positions[V] * Share;
					Total += Share;
				}
			}
		}
		Welded.Emplace(P, Sum / Total);
	}
	for (const TPair<int32, FVector3f>& Weld : Welded)
	{
		for (const int32 V : Lod.Place(Weld.Key))
		{
			Positions[V] = Weld.Value;
		}
	}
}

int32 MwhOutfitFit::WeldPlaces(const FTopology::FLod& Lod, int32 MaxInfluences, TArray<FWeights>& Weights)
{
	if (Weights.Num() != Lod.NumVertices)
	{
		return 0;
	}
	TArray<TPair<int32, FWeights>> Welded;
	TArray<int32> Ring;
	for (int32 P = 0; P < Lod.NumPlaces(); ++P)
	{
		const TConstArrayView<int32> Place = Lod.Place(P);
		if (!Algo::AnyOf(Place, [&](int32 V) { return Weights[V] != Weights[Place[0]]; }))
		{
			continue;
		}
		// (the weights round the place: the mean of each side's two rings, and the mean of the sides)
		FWeightSum Centre;
		int32 Sides = 0;
		for (const int32 V : Place)
		{
			TwoRings(Lod, Place, V, Ring);
			for (const int32 U : Ring)
			{
				for (const TPair<int32, float>& W : Weights[U])
				{
					AddTo(Centre, W.Key, W.Value / Ring.Num());
				}
			}
			Sides += Ring.IsEmpty() ? 0 : 1;
		}
		FWeightSum Mixed;
		for (const int32 V : Place)
		{
			float Share = 1.f;
			if (Sides > 0)
			{
				// (half the sum of the differences: the part of the weight that sits on other bones)
				float Off = 0.f;
				for (const TPair<int32, float>& W : Centre)
				{
					Off += FMath::Abs(W.Value / Sides - WeightOf(Weights[V], W.Key));
				}
				for (const TPair<int32, float>& W : Weights[V])
				{
					Off += Centre.ContainsByPredicate([&W](const TPair<int32, float>& B) { return B.Key == W.Key; }) ? 0.f : W.Value;
				}
				Share = 1.f / (FMath::Square(0.5f * Off) + FMath::Square(0.05f));
			}
			for (const TPair<int32, float>& W : Weights[V])
			{
				AddTo(Mixed, W.Key, W.Value * Share);
			}
		}
		Restrict(Mixed, FMath::Clamp(MaxInfluences, 1, int32(MAX_TOTAL_INFLUENCES)));
		if (!Mixed.IsEmpty())
		{
			Assign(Welded.Emplace_GetRef(P, FWeights()).Value, Mixed);
		}
	}
	for (const TPair<int32, FWeights>& Weld : Welded)
	{
		for (const int32 V : Lod.Place(Weld.Key))
		{
			Weights[V] = Weld.Value;
		}
	}
	return Welded.Num();
}

void MwhOutfitFit::WeldPlaces(const FTopology& Topology, FPoseCorrectives& Correctives)
{
	for (int32 LodIndex = 0; LodIndex < Correctives.Lods.Num() && LodIndex < Topology.Lods.Num(); ++LodIndex)
	{
		const FTopology::FLod& Lod = Topology.Lods[LodIndex];
		TArray<int32> At;
		for (TArray<FPoseCorrectives::FKey>& Limb : Correctives.Lods[LodIndex].Keys)
		{
			for (FPoseCorrectives::FKey& Key : Limb)
			{
				if (Key.Vertices.IsEmpty())
				{
					continue;
				}
				At.Init(INDEX_NONE, Lod.NumVertices);
				for (int32 Index = 0; Index < Key.Vertices.Num(); ++Index)
				{
					At[Key.Vertices[Index]] = Index;
				}
				for (int32 P = 0; P < Lod.NumPlaces(); ++P)
				{
					FVector3f Mean = FVector3f::ZeroVector;
					int32 Moved = 0;
					for (const int32 V : Lod.Place(P))
					{
						if (At[V] != INDEX_NONE)
						{
							Mean += Key.Moves[At[V]];
							++Moved;
						}
					}
					for (int32 K = 0; Moved > 0 && K < Lod.Place(P).Num(); ++K)
					{
						const int32 V = Lod.Place(P)[K];
						if (At[V] == INDEX_NONE)
						{
							At[V] = Key.Vertices.Add(V);
							Key.Moves.AddUninitialized();
						}
						Key.Moves[At[V]] = Mean / float(Moved);
					}
				}
			}
		}
	}
}

void MwhOutfitFit::BuildTopology(const FSkeletalMeshRenderData& RenderData, const TArray<FMwhFaceLodLayout>& Rest, FTopology& Out)
{
	Out.Lods.Reset();
	Out.Lods.SetNum(FMath::Min(RenderData.LODRenderData.Num(), Rest.Num()));
	for (int32 LodIndex = 0; LodIndex < Out.Lods.Num(); ++LodIndex)
	{
		const FSkeletalMeshLODRenderData& LodData = RenderData.LODRenderData[LodIndex];
		const FMwhFaceLodLayout& Layout = Rest[LodIndex];
		const FRawStaticIndexBuffer16or32Interface* Indices = LodData.MultiSizeIndexContainer.IsIndexBufferValid()
			? LodData.MultiSizeIndexContainer.GetIndexBuffer() : nullptr;
		const int32 NumVertices = Layout.NumVertices;
		if (!Indices || Indices->Num() == 0 || NumVertices == 0 || int32(LodData.GetNumVertices()) != NumVertices)
		{
			continue; // (no CPU copy of the indices: this LOD is not relaxed)
		}
		FTopology::FLod& Lod = Out.Lods[LodIndex];
		Lod.NumVertices = NumVertices;
		// the triangles and the first UV channel (the normals' recalculation after each fit)
		Lod.Triangles.SetNumUninitialized(Indices->Num() / 3 * 3);
		for (int32 I = 0; I < Lod.Triangles.Num(); ++I)
		{
			Lod.Triangles[I] = int32(Indices->Get(I));
		}
		const FStaticMeshVertexBuffer& Vertices = LodData.StaticVertexBuffers.StaticMeshVertexBuffer;
		Lod.UV0.Reset();
		if (Vertices.GetTexCoordData() && int32(Vertices.GetNumVertices()) == NumVertices && Vertices.GetNumTexCoords() > 0)
		{
			Lod.UV0.SetNumUninitialized(NumVertices);
			for (int32 V = 0; V < NumVertices; ++V)
			{
				Lod.UV0[V] = Vertices.GetVertexUV(V, 0);
			}
		}
		// each vertex's material (a cloth render pattern is one material; a material split into sections stays one surface)
		TArray<int32> Materials;
		TArray<int32> MaterialOf;
		MaterialOf.Init(INDEX_NONE, NumVertices);
		for (const FSkelMeshRenderSection& Section : LodData.RenderSections)
		{
			const int32 M = Materials.AddUnique(Section.MaterialIndex);
			for (uint32 V = Section.BaseVertexIndex; V < Section.BaseVertexIndex + Section.NumVertices && int32(V) < NumVertices; ++V)
			{
				MaterialOf[V] = M;
			}
		}
		// edges (a triangle's edge seen once is on the boundary), neighbours, both directions, ascending
		TArray<TArray<int32>> Lists;
		Lists.SetNum(NumVertices);
		TMap<uint64, int32> EdgeUses;
		const int32 NumIndices = Indices->Num();
		for (int32 I = 0; I + 2 < NumIndices; I += 3)
		{
			const int32 T[3] = { int32(Indices->Get(I)), int32(Indices->Get(I + 1)), int32(Indices->Get(I + 2)) };
			for (int32 E = 0; E < 3; ++E)
			{
				const int32 A = T[E], B = T[(E + 1) % 3];
				if (A != B && A < NumVertices && B < NumVertices)
				{
					Lists[A].AddUnique(B);
					Lists[B].AddUnique(A);
					++EdgeUses.FindOrAdd(EdgeKey(A, B));
				}
			}
		}
		Lod.bBoundary.Init(false, NumVertices);
		for (const TPair<uint64, int32>& Edge : EdgeUses)
		{
			if (Edge.Value == 1)
			{
				Lod.bBoundary[int32(Edge.Key >> 32)] = true;
				Lod.bBoundary[int32(Edge.Key & 0xffffffffu)] = true;
			}
		}
		Lod.NeighborStart.SetNumUninitialized(NumVertices + 1);
		Lod.Neighbors.Reset();
		for (int32 V = 0; V < NumVertices; ++V)
		{
			Lod.NeighborStart[V] = Lod.Neighbors.Num();
			Lists[V].Sort();
			Lod.Neighbors.Append(Lists[V]);
		}
		Lod.NeighborStart[NumVertices] = Lod.Neighbors.Num();
		// the vertices that share a place
		Lod.PlaceStart.Reset();
		Lod.PlaceVertices.Reset();
		if (Layout.Positions.Num() == NumVertices)
		{
			// (within 10 um: on some garments the cooked positions of the two sides differ by a rounding)
			constexpr float SamePlaceCm = 0.001f;
			const TArray<FVector3f>& P = Layout.Positions;
			TArray<int32> ByPlace, First;
			ByPlace.SetNumUninitialized(NumVertices);
			for (int32 V = 0; V < NumVertices; ++V)
			{
				ByPlace[V] = V;
			}
			First = ByPlace;
			auto FirstOf = [&First](int32 V)
			{
				while (First[V] != V)
				{
					V = First[V] = First[First[V]];
				}
				return V;
			};
			ByPlace.Sort([&P](int32 A, int32 B) { return P[A].X != P[B].X ? P[A].X < P[B].X : A < B; });
			for (int32 I = 0; I < NumVertices; ++I)
			{
				for (int32 J = I + 1; J < NumVertices && P[ByPlace[J]].X - P[ByPlace[I]].X <= SamePlaceCm; ++J)
				{
					if (FVector3f::DistSquared(P[ByPlace[I]], P[ByPlace[J]]) <= FMath::Square(SamePlaceCm))
					{
						const int32 A = FirstOf(ByPlace[I]), B = FirstOf(ByPlace[J]);
						First[FMath::Max(A, B)] = FMath::Min(A, B);
					}
				}
			}
			for (int32 V = 0; V < NumVertices; ++V)
			{
				First[V] = FirstOf(V);
			}
			ByPlace.Sort([&First](int32 A, int32 B) { return First[A] != First[B] ? First[A] < First[B] : A < B; });
			for (int32 From = 0, To = 0; From < NumVertices; From = To)
			{
				for (To = From + 1; To < NumVertices && First[ByPlace[To]] == First[ByPlace[From]]; ++To)
				{
				}
				if (To - From > 1)
				{
					Lod.PlaceStart.Add(Lod.PlaceVertices.Num());
					Lod.PlaceVertices.Append(ByPlace.GetData() + From, To - From);
				}
			}
			Lod.PlaceStart.Add(Lod.PlaceVertices.Num());
		}
		// the layers of cloth a few mm apart in the cooked shape (the cooked normals: a placket, a collar, a hem folded over): per vertex the nearest vertex under it, along its normal
		// (0.12 to 2 cm, the vector to it making up 0.85 of its length along the normal) that does not lie in its own sheet (within two rings of it) and faces the same way or the opposite
		Lod.LayerPartner.Init(INDEX_NONE, NumVertices);
		Lod.LayerOuter.Init(INDEX_NONE, NumVertices);
		Lod.LayerFolded.Init(false, NumVertices);
		Lod.LockOuter.Init(INDEX_NONE, NumVertices);
		if (Layout.Positions.Num() == NumVertices && Layout.PackedTangents.Num() >= NumVertices * MwhMesh::TangentStride(Layout.bHighPrecisionTangents))
		{
			// (Across: a pair whose weights are locked lies across from each other for the lower vertex as well, its own normal within 45 degrees of the way between the two)
			constexpr float Reach = 2.f, MinGap = 0.12f, Perpendicular = 0.85f, Parallel = 0.5f, Across = 0.7f;
			const TArray<FVector3f>& RestP = Layout.Positions;
			TArray<int32> All;
			All.Reserve(NumVertices);
			for (int32 V = 0; V < NumVertices; ++V)
			{
				All.Add(V);
			}
			const FVertexGrid Grid(RestP, All, Reach);
			TArray<float> OuterDistance, LockDistance;
			OuterDistance.Init(TNumericLimits<float>::Max(), NumVertices);
			LockDistance.Init(TNumericLimits<float>::Max(), NumVertices);
			for (int32 V = 0; V < NumVertices; ++V)
			{
				const FVector3f N = MwhMesh::CookedNormal(Layout.PackedTangents.GetData(), Layout.bHighPrecisionTangents, V);
				TArray<int32, TInlineAllocator<64>> Own;
				Own.Add(V);
				for (int32 A = Lod.NeighborStart[V]; A < Lod.NeighborStart[V + 1]; ++A)
				{
					const int32 U = Lod.Neighbors[A];
					Own.Add(U);
					for (int32 B = Lod.NeighborStart[U]; B < Lod.NeighborStart[U + 1]; ++B)
					{
						Own.Add(Lod.Neighbors[B]);
					}
				}
				float Best = TNumericLimits<float>::Max(), BestAcross = TNumericLimits<float>::Max();
				int32 BestU = INDEX_NONE, BestAcrossU = INDEX_NONE;
				bool bBestFolded = false;
				Grid.ForNear(RestP[V], [&](int32 U)
					{
						const FVector3f D = RestP[V] - RestP[U];
						const float Length = D.Size();
						if (Length < UE_SMALL_NUMBER || Length > Reach || Length >= BestAcross || Own.Contains(U))
						{
							return;
						}
						const float Along = FVector3f::DotProduct(D, N);
						if (Along < MinGap || Along < Perpendicular * Length)
						{
							return;
						}
						const FVector3f NormalU = MwhMesh::CookedNormal(Layout.PackedTangents.GetData(), Layout.bHighPrecisionTangents, U);
						const float Facing = FVector3f::DotProduct(N, NormalU);
						if (FMath::Abs(Facing) < Parallel)
						{
							return;
						}
						if (Length < Best)
						{
							Best = Length;
							BestU = U;
							bBestFolded = Facing < 0.f;
						}
						if (FMath::Abs(FVector3f::DotProduct(D, NormalU)) >= Across * Length)
						{
							BestAcross = Length;
							BestAcrossU = U;
						}
					});
				if (BestAcrossU != INDEX_NONE && BestAcross < LockDistance[BestAcrossU])
				{
					LockDistance[BestAcrossU] = BestAcross;
					Lod.LockOuter[BestAcrossU] = V;
				}
				if (BestU != INDEX_NONE)
				{
					Lod.LayerPartner[V] = BestU;
					Lod.LayerFolded[V] = bBestFolded;
					if (Best < OuterDistance[BestU])
					{
						OuterDistance[BestU] = Best;
						Lod.LayerOuter[BestU] = V;
					}
				}
			}
			// (a vertex whose way over another sheet ends in its own again, some vertices further on, keeps its own weights: what that sheet shows there)
			const TArray<int32> Over = Lod.LockOuter;
			for (int32 V = 0; V < NumVertices; ++V)
			{
				const int32 Back = Over[V] != INDEX_NONE ? Over[Over[V]] : INDEX_NONE;
				if (Back == INDEX_NONE || Back == V || FVector3f::DistSquared(RestP[V], RestP[Back]) > Reach * Reach)
				{
					continue;
				}
				const FVector3f N = MwhMesh::CookedNormal(Layout.PackedTangents.GetData(), Layout.bHighPrecisionTangents, V);
				const FVector3f D = RestP[Back] - RestP[V];
				if (FVector3f::DotProduct(N, MwhMesh::CookedNormal(Layout.PackedTangents.GetData(), Layout.bHighPrecisionTangents, Back)) > Parallel
					&& FMath::Abs(FVector3f::DotProduct(D, N)) < Across * D.Size())
				{
					Lod.LockOuter[V] = INDEX_NONE;
				}
			}
		}
		// per material: its vertices, and its boundary vertices sorted by position, those within 1e-4 cm of the one before
		// grouped (the Creator's collocated vertices)
		Lod.MaterialStart.Reset();
		Lod.MaterialVertices.Reset();
		Lod.MaterialGroupStart.Reset();
		Lod.GroupStart.Reset();
		Lod.GroupVertices.Reset();
		for (int32 M = 0; M < Materials.Num(); ++M)
		{
			Lod.MaterialStart.Add(Lod.MaterialVertices.Num());
			Lod.MaterialGroupStart.Add(Lod.GroupStart.Num());
			TArray<int32> Border;
			for (int32 V = 0; V < NumVertices; ++V)
			{
				if (MaterialOf[V] == M)
				{
					Lod.MaterialVertices.Add(V);
					if (Lod.bBoundary[V])
					{
						Border.Add(V);
					}
				}
			}
			const TArray<FVector3f>& P = Layout.Positions;
			Algo::Sort(Border, [&P](int32 A, int32 B)
				{
					return P[A].X != P[B].X ? P[A].X < P[B].X : P[A].Y != P[B].Y ? P[A].Y < P[B].Y : P[A].Z != P[B].Z ? P[A].Z < P[B].Z : A < B;
				});
			for (int32 I = 0; I < Border.Num(); ++I)
			{
				if (I == 0 || FVector3f::DistSquared(P[Border[I]], P[Border[I - 1]]) >= UE_SMALL_NUMBER)
				{
					Lod.GroupStart.Add(Lod.GroupVertices.Num());
				}
				Lod.GroupVertices.Add(Border[I]);
			}
		}
		Lod.MaterialStart.Add(Lod.MaterialVertices.Num());
		Lod.MaterialGroupStart.Add(Lod.GroupStart.Num());
		Lod.GroupStart.Add(Lod.GroupVertices.Num());
	}
}

void MwhOutfitFit::RecalculateNormals(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, TConstArrayView<float> BinormalSign,
	bool bHighPrecisionTangents, TArray<uint8>& InOutTangents)
{
	const int32 N = Lod.NumVertices;
	if (N == 0 || Positions.Num() != N || BinormalSign.Num() != N || Lod.Triangles.IsEmpty()
		|| InOutTangents.Num() != N * MwhMesh::TangentStride(bHighPrecisionTangents))
	{
		return;
	}
	const bool bUVs = Lod.UV0.Num() == N;
	TArray<FVector3f> Normals, Tangents;
	Normals.SetNumZeroed(N);
	Tangents.SetNumZeroed(N);
	// in triangle order (the sums do not depend on threads)
	for (int32 T = 0; T + 2 < Lod.Triangles.Num(); T += 3)
	{
		const int32 A = Lod.Triangles[T], B = Lod.Triangles[T + 1], C = Lod.Triangles[T + 2];
		if (A >= N || B >= N || C >= N)
		{
			continue;
		}
		const FVector3f E1 = Positions[B] - Positions[A];
		const FVector3f E2 = Positions[C] - Positions[A];
		// (Unreal's winding: (C - A) x (B - A) points out; its length is twice the area, so larger triangles weigh more)
		const FVector3f FaceNormal = FVector3f::CrossProduct(E2, E1);
		FVector3f FaceTangent = (Positions[B] + Positions[C]) * 0.5f - Positions[A];
		if (bUVs)
		{
			// the direction in which U grows over the triangle (0 for a triangle without UV area)
			const FVector2f D1 = Lod.UV0[B] - Lod.UV0[A];
			const FVector2f D2 = Lod.UV0[C] - Lod.UV0[A];
			const float Det = D1.X * D2.Y - D1.Y * D2.X;
			FaceTangent = FMath::Abs(Det) < UE_SMALL_NUMBER ? FVector3f::ZeroVector : (E1 * D2.Y - E2 * D1.Y) / Det;
		}
		for (const int32 V : { A, B, C })
		{
			Normals[V] += FaceNormal;
			Tangents[V] += FaceTangent;
		}
	}
	uint8* Packed = InOutTangents.GetData();
	ParallelChunks(N, 1024, [&](int32 V)
		{
			const FVector3f Normal = Normals[V].GetSafeNormal();
			if (Normal.IsNearlyZero())
			{
				return; // (no triangle: the frame stays)
			}
			// (WriteTangentFrame makes the tangent orthogonal to the normal and builds the bitangent with the vertex's sign)
			MwhMesh::WriteTangentFrame(Packed, bHighPrecisionTangents, V, Tangents[V].GetSafeNormal(), BinormalSign[V], Normal);
		});
}

void MwhOutfitFit::RelaxWeights(const FTopology::FLod& Lod, TConstArrayView<uint8> Selection, int32 Iterations, float Factor, TArray<FWeights>& Weights,
	bool bSelectionAsFactor)
{
	if (Iterations <= 0 || Lod.NumVertices == 0 || Weights.Num() != Lod.NumVertices || Selection.Num() != Lod.NumVertices)
	{
		return;
	}
	// the relaxed items: per material, its position groups with a selected vertex, then its selected vertices not on the
	// boundary; each with the vertices it averages over (its own and their neighbours, ascending)
	TArray<int32> ItemStart, ItemVertices, AverageStart, AverageVertices;
	TArray<int32, TInlineAllocator<64>> Around;
	auto AddItem = [&](TConstArrayView<int32> Members)
	{
		ItemStart.Add(ItemVertices.Num());
		ItemVertices.Append(Members.GetData(), Members.Num());
		AverageStart.Add(AverageVertices.Num());
		Around.Reset();
		for (const int32 V : Members)
		{
			Around.AddUnique(V);
			for (const int32 U : Lod.NeighborsOf(V))
			{
				Around.AddUnique(U);
			}
		}
		Around.Sort();
		AverageVertices.Append(Around.GetData(), Around.Num());
	};
	for (int32 M = 0; M + 1 < Lod.MaterialStart.Num(); ++M)
	{
		for (int32 G = Lod.MaterialGroupStart[M]; G < Lod.MaterialGroupStart[M + 1]; ++G)
		{
			const TConstArrayView<int32> Members = Lod.Group(G);
			if (Algo::AnyOf(Members, [&Selection](int32 V) { return Selection[V] > 0; }))
			{
				AddItem(Members);
			}
		}
		for (int32 I = Lod.MaterialStart[M]; I < Lod.MaterialStart[M + 1]; ++I)
		{
			const int32 V = Lod.MaterialVertices[I];
			if (Selection[V] > 0 && !Lod.bBoundary[V])
			{
				AddItem(MakeArrayView(&V, 1));
			}
		}
	}
	const int32 NumItems = ItemStart.Num();
	ItemStart.Add(ItemVertices.Num());
	AverageStart.Add(AverageVertices.Num());
	if (NumItems == 0)
	{
		return;
	}
	const float Step = Factor * 0.95f;
	TArray<TPair<int32, float>, TInlineAllocator<64>> Sum;
	TArray<int32, TInlineAllocator<64>> Count;
	for (int32 Pass = 0; Pass < Iterations; ++Pass)
	{
		for (int32 Item = 0; Item < NumItems; ++Item)
		{
			// each bone's mean weight over the vertices that have it, normalized over the bones
			Sum.Reset();
			Count.Reset();
			for (int32 A = AverageStart[Item]; A < AverageStart[Item + 1]; ++A)
			{
				for (const TPair<int32, float>& B : Weights[AverageVertices[A]])
				{
					if (B.Value > 0.f && B.Value <= 1.f)
					{
						const int32 At = Sum.IndexOfByPredicate([&B](const TPair<int32, float>& S) { return S.Key == B.Key; });
						if (At == INDEX_NONE)
						{
							Sum.Add(B);
							Count.Add(1);
						}
						else
						{
							Sum[At].Value += B.Value;
							++Count[At];
						}
					}
				}
			}
			float Total = 0.f;
			for (int32 I = 0; I < Sum.Num(); ++I)
			{
				Sum[I].Value /= float(Count[I]);
				Total += Sum[I].Value;
			}
			if (FMath::IsNearlyZero(Total))
			{
				continue;
			}
			for (TPair<int32, float>& B : Sum)
			{
				B.Value /= Total;
			}
			// each of the item's vertices moves towards it
			for (int32 I = ItemStart[Item]; I < ItemStart[Item + 1]; ++I)
			{
				FWeights& W = Weights[ItemVertices[I]];
				FWeightSum Next;
				float NextTotal = 0.f;
				// (the engine's FDataflowCorrectSkinWeightsNode, bUseSelectionAsPerVertexFactor: the selection map's value, 0-1, scales
				// the step of each vertex, so the relax fades out towards the edge of the selected region)
				const float VertexFactor = bSelectionAsFactor ? float(Selection[ItemVertices[I]]) / 255.f : 1.f;
				for (const TPair<int32, float>& B : Sum)
				{
					const TPair<int32, float>* Own = W.FindByPredicate([&B](const TPair<int32, float>& X) { return X.Key == B.Key; });
					Next.Add({ B.Key, FMath::Lerp(Own ? Own->Value : 0.f, B.Value, Step * VertexFactor) });
					NextTotal += Next.Last().Value;
				}
				if (!FMath::IsNearlyZero(NextTotal))
				{
					for (TPair<int32, float>& B : Next)
					{
						B.Value /= NextTotal;
					}
					Assign(W, Next);
				}
			}
		}
	}
	for (int32 I = 0; I < ItemVertices.Num(); ++I)
	{
		Restrict(Weights[ItemVertices[I]], MAX_TOTAL_INFLUENCES);
	}
	// a position group's vertices take their summed weights, normalized
	for (int32 Item = 0; Item < NumItems; ++Item)
	{
		if (ItemStart[Item + 1] - ItemStart[Item] >= 2)
		{
			MergeWeights(MakeArrayView(ItemVertices.GetData() + ItemStart[Item], ItemStart[Item + 1] - ItemStart[Item]), Weights);
		}
	}
}

int32 MwhOutfitFit::SmoothWeightJumps(const FTopology::FLod& Lod, float JumpThreshold, int32 Rings, int32 Iterations, float Factor, TArray<FWeights>& Weights,
	const TSet<int32>* JumpBones)
{
	const int32 Num = Lod.NumVertices;
	if (Iterations <= 0 || Num == 0 || Weights.Num() != Num || Lod.NeighborStart.Num() != Num + 1)
	{
		return 0;
	}
	// The vertices a vertex smooths towards (see AroundLists)
	TArray<int32> AroundStart, Around;
	AroundLists(Lod, AroundStart, Around);
	// how far apart two vertices' weights are: the weight that has to move from one's bones to the other's (half the L1 distance: 0 the same, 1 no bone in common);
	// with JumpBones, the L1 distance over those bones alone (the weight that moves between them and the rest, the arm's and the torso's)
	auto Apart = [&Weights, JumpBones](int32 A, int32 B)
	{
		float Sum = 0.f;
		for (const TPair<int32, float>& X : Weights[A])
		{
			if (!JumpBones || JumpBones->Contains(X.Key))
			{
				const TPair<int32, float>* Y = Weights[B].FindByPredicate([&X](const TPair<int32, float>& P) { return P.Key == X.Key; });
				Sum += FMath::Abs(X.Value - (Y ? Y->Value : 0.f));
			}
		}
		for (const TPair<int32, float>& Y : Weights[B])
		{
			if ((!JumpBones || JumpBones->Contains(Y.Key)) && !Weights[A].ContainsByPredicate([&Y](const TPair<int32, float>& P) { return P.Key == Y.Key; }))
			{
				Sum += Y.Value;
			}
		}
		return JumpBones ? Sum : 0.5f * Sum;
	};
	// the vertices that mark a jump, then the band of Rings rings round them (a breadth-first walk)
	TArray<int32> Distance;
	Distance.Init(INDEX_NONE, Num);
	TArray<int32> Queue;
	for (int32 V = 0; V < Num; ++V)
	{
		for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
		{
			if (Apart(V, Around[A]) > JumpThreshold)
			{
				Distance[V] = 0;
				Queue.Add(V);
				break;
			}
		}
	}
	const int32 Jumps = Queue.Num();
	if (Jumps == 0)
	{
		return 0;
	}
	for (int32 Head = 0; Head < Queue.Num(); ++Head)
	{
		const int32 V = Queue[Head];
		if (Distance[V] >= Rings)
		{
			continue;
		}
		for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
		{
			if (Distance[Around[A]] == INDEX_NONE)
			{
				Distance[Around[A]] = Distance[V] + 1;
				Queue.Add(Around[A]);
			}
		}
	}
	// the band's vertices, relaxed towards the average of themselves and their neighbours, all of a pass from the weights of the one before (the vertices outside the
	// band keep theirs: the ramp starts where the jump was)
	Queue.Sort();
	const float Step = FMath::Clamp(Factor, 0.f, 1.f);
	TArray<FWeights> Next;
	Next.SetNum(Queue.Num());
	for (int32 Pass = 0; Pass < Iterations; ++Pass)
	{
		ParallelChunks(Queue.Num(), 128, [&](int32 K)
			{
				const int32 V = Queue[K];
				const float Share = Step / float(AroundStart[V + 1] - AroundStart[V] + 1);
				FWeightSum Mixed;
				for (const TPair<int32, float>& B : Weights[V])
				{
					AddTo(Mixed, B.Key, B.Value * (1.f - Step + Share));
				}
				for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
				{
					for (const TPair<int32, float>& B : Weights[Around[A]])
					{
						AddTo(Mixed, B.Key, B.Value * Share);
					}
				}
				Restrict(Mixed, MAX_TOTAL_INFLUENCES);
				Assign(Next[K], Mixed);
			});
		for (int32 K = 0; K < Queue.Num(); ++K)
		{
			Weights[Queue[K]] = Next[K];
		}
	}
	// a seam's two sides take their summed weights, normalized (they are one point of the cloth)
	MergeSeamWeights(Lod, Weights, [&Distance](int32 V) { return Distance[V] != INDEX_NONE; });
	return Jumps;
}

void MwhOutfitFit::ShareBesideSeam(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, TConstArrayView<uint8> OwnShare, float ReachCm, TArray<float>& Out)
{
	const int32 Num = Lod.NumVertices;
	Out.Init(0.f, Num);
	if (ReachCm <= 0.f || Num == 0 || Positions.Num() != Num || OwnShare.Num() != Num || Lod.NeighborStart.Num() != Num + 1)
	{
		return;
	}
	TArray<int32> AroundStart, Around;
	AroundLists(Lod, AroundStart, Around);
	TArray<float> Far;
	Far.Init(UE_BIG_NUMBER, Num);
	TArray<int32> Queue;
	for (int32 V = 0; V < Num; ++V)
	{
		for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
		{
			if ((OwnShare[V] == 0) != (OwnShare[Around[A]] == 0))
			{
				Far[V] = 0.f;
				Queue.Add(V);
				break;
			}
		}
	}
	// (outwards from the seam, a vertex again whenever a shorter way to it is found: a few cm of cloth)
	TBitArray<> bWaits(true, Num);
	for (int32 Head = 0; Head < Queue.Num(); ++Head)
	{
		const int32 V = Queue[Head];
		bWaits[V] = false;
		for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
		{
			const int32 U = Around[A];
			const float Way = Far[V] + FVector3f::Dist(Positions[V], Positions[U]);
			if (Way < ReachCm && Way < Far[U] - 1.e-3f)
			{
				const bool bQueued = Far[U] < UE_BIG_NUMBER && bWaits[U];
				Far[U] = Way;
				if (!bQueued)
				{
					bWaits[U] = true;
					Queue.Add(U);
				}
			}
		}
	}
	for (int32 V = 0; V < Num; ++V)
	{
		Out[V] = FMath::Clamp((ReachCm - Far[V]) / (0.5f * ReachCm), 0.f, 1.f);
	}
}

bool MwhOutfitFit::ShareOfLimbEnds(TConstArrayView<FVector3f> Positions, TConstArrayView<FWeights> Weights, TConstArrayView<uint8> LimbOf, float FullCm, float FadeCm, TArray<float>& Out)
{
	// (the cloth about the joint, where the limb's lower half takes over; a sleeve or leg that ends sooner after it than ShortestCm has no end of this kind; the end's middle is
	// the mean of what lies within EndCm of the farthest vertex)
	constexpr float ShortestCm = 12.f, EndCm = 3.f;
	const int32 Num = Positions.Num();
	Out.Init(0.f, Num);
	if (Weights.Num() != Num)
	{
		return false;
	}
	int32 Limbs = 0;
	for (const uint8 Limb : LimbOf)
	{
		Limbs = FMath::Max(Limbs, int32(Limb));
	}
	bool bAny = false;
	TArray<int32> On;
	for (int32 Limb = 1; Limb <= Limbs; ++Limb)
	{
		On.Reset();
		FVector3f Joint = FVector3f::ZeroVector, End = FVector3f::ZeroVector;
		int32 AtJoint = 0, AtEnd = 0;
		for (int32 V = 0; V < Num; ++V)
		{
			float Share = 0.f;
			for (const TPair<int32, float>& B : Weights[V])
			{
				Share += LimbOf.IsValidIndex(B.Key) && LimbOf[B.Key] == Limb ? B.Value : 0.f;
			}
			if (Share > 0.3f && Share < 0.7f)
			{
				Joint += Positions[V];
				++AtJoint;
			}
			if (Share > 0.5f)
			{
				On.Add(V);
			}
		}
		if (AtJoint == 0 || On.IsEmpty())
		{
			continue;
		}
		Joint /= float(AtJoint);
		float Farthest = 0.f;
		for (const int32 V : On)
		{
			Farthest = FMath::Max(Farthest, FVector3f::Dist(Positions[V], Joint));
		}
		if (Farthest < ShortestCm)
		{
			continue;
		}
		for (const int32 V : On)
		{
			if (FVector3f::Dist(Positions[V], Joint) > Farthest - EndCm)
			{
				End += Positions[V];
				++AtEnd;
			}
		}
		const FVector3f Along = (End / float(FMath::Max(AtEnd, 1)) - Joint).GetSafeNormal();
		float Last = -TNumericLimits<float>::Max();
		for (const int32 V : On)
		{
			Last = FMath::Max(Last, FVector3f::DotProduct(Positions[V] - Joint, Along));
		}
		for (const int32 V : On)
		{
			Out[V] = FMath::Clamp((FullCm + FadeCm - Last + FVector3f::DotProduct(Positions[V] - Joint, Along)) / FMath::Max(FadeCm, 0.1f), 0.f, 1.f);
			bAny |= Out[V] > 0.f;
		}
	}
	return bAny;
}

int32 MwhOutfitFit::EvenWeights(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, float Limit, int32 Rounds, TArray<FWeights>& Weights, TConstArrayView<float> Given)
{
	const int32 Num = Lod.NumVertices;
	if (Rounds <= 0 || Limit <= 0.f || Num == 0 || Weights.Num() != Num || Positions.Num() != Num || Lod.NeighborStart.Num() != Num + 1)
	{
		return 0;
	}
	TArray<int32> AroundStart, Around;
	AroundLists(Lod, AroundStart, Around);
	// how far each goes: from the weights as they come, the same in every round
	TArray<float> Share;
	Share.SetNumZeroed(Num);
	ParallelChunks(Given.Num() == Num ? 0 : Num, 256, [&](int32 V)
		{
			float Most = 0.f;
			for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
			{
				const int32 U = Around[A];
				float Sum = 0.f;
				for (const TPair<int32, float>& B : Weights[V])
				{
					Sum += FMath::Abs(B.Value - WeightOf(Weights[U], B.Key));
				}
				for (const TPair<int32, float>& B : Weights[U])
				{
					Sum += WeightOf(Weights[V], B.Key) > 0.f ? 0.f : B.Value;
				}
				Most = FMath::Max(Most, Sum / FMath::Max(FVector3f::Dist(Positions[V], Positions[U]), 0.3f));
			}
			Share[V] = FMath::Clamp((Most - Limit) / Limit, 0.f, 1.f);
		});
	if (Given.Num() == Num)
	{
		Share = TArray<float>(Given);
	}
	TArray<int32> Moved;
	for (int32 V = 0; V < Num; ++V)
	{
		if (Share[V] > 0.f && AroundStart[V + 1] > AroundStart[V])
		{
			Moved.Add(V);
		}
	}
	TArray<FWeights> Next;
	Next.SetNum(Moved.Num());
	for (int32 Round = 0; Round < Rounds && !Moved.IsEmpty(); ++Round)
	{
		ParallelChunks(Moved.Num(), 128, [&](int32 K)
			{
				const int32 V = Moved[K];
				const float Half = 0.5f * Share[V], Each = Half / float(AroundStart[V + 1] - AroundStart[V]);
				FWeightSum Mixed;
				for (const TPair<int32, float>& B : Weights[V])
				{
					AddTo(Mixed, B.Key, B.Value * (1.f - Half));
				}
				for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
				{
					for (const TPair<int32, float>& B : Weights[Around[A]])
					{
						AddTo(Mixed, B.Key, B.Value * Each);
					}
				}
				Restrict(Mixed, MAX_TOTAL_INFLUENCES);
				Assign(Next[K], Mixed);
			});
		for (int32 K = 0; K < Moved.Num(); ++K)
		{
			Weights[Moved[K]] = Next[K];
		}
	}
	// (a seam's two sides are one point of the cloth)
	MergeSeamWeights(Lod, Weights, [&Share](int32 V) { return Share[V] > 0.f; });
	return Moved.Num();
}

void MwhOutfitFit::SimulationTopology(TConstArrayView<uint32> Triangles, int32 Particles, FTopology::FLod& Out)
{
	Out = FTopology::FLod();
	Out.NumVertices = Particles;
	TArray<TArray<int32, TInlineAllocator<8>>> Near;
	Near.SetNum(Particles);
	for (int32 At = 0; At + 2 < Triangles.Num(); At += 3)
	{
		for (int32 E = 0; E < 3; ++E)
		{
			const int32 A = int32(Triangles[At + E]), B = int32(Triangles[At + (E + 1) % 3]);
			if (Near.IsValidIndex(A) && Near.IsValidIndex(B) && A != B)
			{
				Near[A].AddUnique(B);
				Near[B].AddUnique(A);
			}
		}
	}
	Out.bBoundary.Init(false, Particles);
	for (int32 P = 0; P < Particles; ++P)
	{
		Near[P].Sort();
		Out.NeighborStart.Add(Out.Neighbors.Num());
		Out.Neighbors.Append(Near[P]);
	}
	Out.NeighborStart.Add(Out.Neighbors.Num());
}

int32 MwhOutfitFit::BridgeWeights(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, int32 Left, int32 Right, float WidthCm, TArray<FWeights>& Weights)
{
	const int32 Num = Lod.NumVertices;
	if (Num == 0 || Weights.Num() != Num || Positions.Num() != Num || Lod.NeighborStart.Num() != Num + 1 || Left == INDEX_NONE || Right == INDEX_NONE || WidthCm <= 0.f)
	{
		return 0;
	}
	// per vertex the two bones' weights
	TArray<FVector2f> Had;
	Had.Init(FVector2f::ZeroVector, Num);
	bool bLeft = false, bRight = false;
	for (int32 V = 0; V < Num; ++V)
	{
		for (const TPair<int32, float>& W : Weights[V])
		{
			(W.Key == Left ? Had[V].X : Had[V].Y) += W.Key == Left || W.Key == Right ? W.Value : 0.f;
		}
		bLeft |= Had[V].X > 0.f;
		bRight |= Had[V].Y > 0.f;
	}
	if (!bLeft || !bRight)
	{
		return 0;
	}
	TArray<int32> AroundStart, Around;
	AroundLists(Lod, AroundStart, Around);
	double Length = 0.0;
	int32 Edges = 0;
	for (int32 V = 0; V < Num; ++V)
	{
		if (Had[V].X + Had[V].Y > 0.f)
		{
			for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
			{
				const float Edge = FVector3f::Dist(Positions[V], Positions[Around[A]]);
				Length += Edge;
				Edges += Edge > 0.01f ? 1 : 0;
			}
		}
	}
	// (a pass of averaging with the neighbours spreads a weight by about 0.8 of an edge's length; passes add up as their squares)
	const float Mean = Edges > 0 ? FMath::Max(float(Length / Edges), 0.1f) : 1.f;
	const int32 Passes = FMath::Clamp(FMath::RoundToInt32(FMath::Square(WidthCm / (0.8f * Mean))), 1, 80);
	TArray<FVector2f> Now = Had, Next;
	Next.SetNumUninitialized(Num);
	for (int32 Pass = 0; Pass < Passes; ++Pass)
	{
		ParallelChunks(Num, 512, [&](int32 V)
			{
				FVector2f Sum = Now[V];
				for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
				{
					Sum += Now[Around[A]];
				}
				Next[V] = Sum / float(AroundStart[V + 1] - AroundStart[V] + 1);
			});
		Swap(Now, Next);
	}
	int32 Changed = 0;
	for (int32 V = 0; V < Num; ++V)
	{
		// how much both reach the vertex: 1 where they are equal, 0 where only one is
		const float Sum = Now[V].X + Now[V].Y;
		const float Both = Sum > 1.e-3f ? 4.f * Now[V].X * Now[V].Y / FMath::Square(Sum) : 0.f;
		if (Both < 0.02f)
		{
			continue;
		}
		const FVector2f To = FMath::Lerp(Had[V], Now[V], Both);
		const float Rest = 1.f - Had[V].X - Had[V].Y, Scale = Rest > 1.e-3f ? FMath::Max(1.f - To.X - To.Y, 0.f) / Rest : 0.f;
		FWeights Mixed;
		for (const TPair<int32, float>& W : Weights[V])
		{
			if (W.Key != Left && W.Key != Right)
			{
				Mixed.Add({ W.Key, W.Value * Scale });
			}
		}
		Mixed.Add({ Left, To.X });
		Mixed.Add({ Right, To.Y });
		Restrict(Mixed, MAX_TOTAL_INFLUENCES);
		Weights[V] = MoveTemp(Mixed);
		++Changed;
	}
	MergeSeamWeights(Lod, Weights, [&Now](int32 V) { return Now[V].X > 0.f && Now[V].Y > 0.f; });
	return Changed;
}

MwhOutfitFit::FStretchBoundStats MwhOutfitFit::BoundWeightGradient(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, const FStretchBound& Bound, TArray<FWeights>& Weights,
	TConstArrayView<int32> Tied)
{
	FStretchBoundStats Stats;
	const int32 Num = Lod.NumVertices;
	constexpr int32 MaxGroups = 8;
	const int32 NumGroups = FMath::Min(Bound.GroupReachCm.Num(), MaxGroups);
	if (Bound.MaxGrowth <= 1.f || NumGroups < 2 || Num == 0 || Weights.Num() != Num || Positions.Num() != Num || Lod.NeighborStart.Num() != Num + 1)
	{
		return Stats;
	}
	TArray<int32> AroundStart, Around;
	AroundLists(Lod, AroundStart, Around);
	// (mwh.Outfit.BoundLocked) the layers' locks: a stack is one point, its top, with the edges of all its members (each as long as it is at the member); a member has none
	const bool bTied = Tied.Num() == Num;
	TArray<int32> TiedTop;
	TArray<float> AroundCm;
	if (bTied)
	{
		TiedTop.SetNumUninitialized(Num);
		TArray<int32> MemberStart, Members;
		MemberStart.Init(0, Num + 2);
		for (int32 V = 0; V < Num; ++V)
		{
			// (a stack is three layers at most: the top of a top. The two sheets of a fold name each other: the higher index is the top, whose weights LockLayerWeights leaves standing)
			int32 Top = V;
			for (int32 Hop = 0; Hop < 4 && Tied.IsValidIndex(Tied[Top]) && Tied[Top] != Top && !(Tied[Tied[Top]] == Top && Top > Tied[Top]) && !Weights[Tied[Top]].IsEmpty(); ++Hop)
			{
				Top = Tied[Top];
			}
			TiedTop[V] = Top;
			++MemberStart[Top + 2];
		}
		for (int32 V = 0; V < Num; ++V)
		{
			MemberStart[V + 2] += MemberStart[V + 1];
		}
		Members.SetNumUninitialized(Num);
		for (int32 V = 0; V < Num; ++V)
		{
			Members[MemberStart[TiedTop[V] + 1]++] = V;
		}
		TArray<int32> TiedStart, TiedAround;
		TiedStart.SetNumUninitialized(Num + 1);
		TiedAround.Reserve(Around.Num());
		AroundCm.Reserve(Around.Num());
		TArray<TPair<int32, float>, TInlineAllocator<64>> Local;
		for (int32 V = 0; V < Num; ++V)
		{
			TiedStart[V] = TiedAround.Num();
			if (TiedTop[V] != V)
			{
				continue;
			}
			Local.Reset();
			for (int32 M = MemberStart[V]; M < MemberStart[V + 1]; ++M)
			{
				const int32 Member = Members[M];
				for (int32 A = AroundStart[Member]; A < AroundStart[Member + 1]; ++A)
				{
					const int32 Other = TiedTop[Around[A]];
					if (Other == V)
					{
						continue;
					}
					const float Cm = FVector3f::Distance(Positions[Member], Positions[Around[A]]);
					TPair<int32, float>* const Known = Local.FindByPredicate([Other](const TPair<int32, float>& One) { return One.Key == Other; });
					if (Known)
					{
						Known->Value = FMath::Min(Known->Value, Cm);
					}
					else
					{
						Local.Add(TPair<int32, float>(Other, Cm));
					}
				}
			}
			Local.Sort([](const TPair<int32, float>& First, const TPair<int32, float>& Second) { return First.Key < Second.Key; });
			for (const TPair<int32, float>& One : Local)
			{
				TiedAround.Add(One.Key);
				AroundCm.Add(One.Value);
			}
		}
		TiedStart[Num] = TiedAround.Num();
		AroundStart = MoveTemp(TiedStart);
		Around = MoveTemp(TiedAround);
	}
	// each vertex's share of its weight in each group of bones: the left side's, then the right side's
	constexpr int32 Stride = 2 * MaxGroups;
	TArray<float> Share;
	Share.SetNumZeroed(Num * Stride);
	auto Regroup = [&](int32 V)
	{
		float* S = Share.GetData() + V * Stride;
		for (int32 G = 0; G < Stride; ++G)
		{
			S[G] = 0.f;
		}
		for (const TPair<int32, float>& B : Weights[V])
		{
			const int32 G = Bound.BoneGroup.IsValidIndex(B.Key) ? Bound.BoneGroup[B.Key] : 0;
			const int32 Right = Bound.BoneSide.IsValidIndex(B.Key) && Bound.BoneSide[B.Key] != 0 ? MaxGroups : 0;
			S[(G < NumGroups ? G : 0) + Right] += B.Value;
		}
	};
	for (int32 V = 0; V < Num; ++V)
	{
		Regroup(V);
	}
	// the relative motion an edge carries (the sum over the groups of their Reach times the change in their share, and of their SideReach times what goes from one side to the other)
	// against what its length allows
	auto Violates = [&](int32 A, int32 At)
	{
		const int32 B = Around[At];
		const float* SA = Share.GetData() + A * Stride;
		const float* SB = Share.GetData() + B * Stride;
		float Motion = 0.f;
		for (int32 G = 1; G < NumGroups; ++G)
		{
			const float Left = SA[G] - SB[G], Right = SA[G + MaxGroups] - SB[G + MaxGroups];
			Motion += Bound.GroupReachCm[G] * FMath::Abs(Left + Right);
			if (Left * Right < 0.f && Bound.SideReachCm.IsValidIndex(G))
			{
				Motion += Bound.SideReachCm[G] * FMath::Min(FMath::Abs(Left), FMath::Abs(Right));
			}
		}
		return Motion > (Bound.MaxGrowth - 1.f) * FMath::Max(bTied ? AroundCm[At] : FVector3f::Distance(Positions[A], Positions[B]), Bound.MinEdgeCm);
	};
	TArray<uint8> Active, NextActive, Touched;
	Active.Init(0, Num);
	NextActive.Init(0, Num);
	Touched.Init(0, Num);
	int32 NumActive = 0;
	for (int32 V = 0; V < Num; ++V)
	{
		for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
		{
			if (Violates(V, A))
			{
				Stats.ViolatingEdges += Around[A] > V ? 1 : 0;
				if (!Active[V])
				{
					Active[V] = 1;
					++NumActive;
				}
			}
		}
	}
	const float Step = FMath::Clamp(Bound.Step, 0.05f, 1.f);
	TArray<int32, TInlineAllocator<48>> Violating;
	while (NumActive > 0 && Stats.Passes < Bound.MaxPasses)
	{
		++Stats.Passes;
		for (int32 V = 0; V < Num; ++V)
		{
			if (!Active[V])
			{
				continue;
			}
			Active[V] = 0;
			Violating.Reset();
			for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
			{
				if (Violates(V, A))
				{
					Violating.Add(Around[A]);
				}
			}
			if (Violating.IsEmpty())
			{
				continue;
			}
			// (in place: a vertex later in the pass sees the new weights; index order keeps it deterministic)
			const float Each = 1.f / float(Violating.Num() + 1);
			FWeightSum Target;
			for (const TPair<int32, float>& B : Weights[V])
			{
				AddTo(Target, B.Key, B.Value * Each);
			}
			for (const int32 U : Violating)
			{
				for (const TPair<int32, float>& B : Weights[U])
				{
					AddTo(Target, B.Key, B.Value * Each);
				}
			}
			FWeightSum Mixed;
			for (const TPair<int32, float>& B : Weights[V])
			{
				AddTo(Mixed, B.Key, B.Value * (1.f - Step));
			}
			for (const TPair<int32, float>& B : Target)
			{
				AddTo(Mixed, B.Key, B.Value * Step);
			}
			Restrict(Mixed, MAX_TOTAL_INFLUENCES);
			Assign(Weights[V], Mixed);
			Regroup(V);
			if (!Touched[V])
			{
				Touched[V] = 1;
				++Stats.Relaxed;
			}
			// (this vertex and everything that shares an edge with it is looked at again in the next pass: later in this one, if it comes after V)
			auto Wake = [&](int32 U)
			{
				if (U > V)
				{
					if (!Active[U])
					{
						Active[U] = 1;
						++NumActive;
					}
				}
				else
				{
					NextActive[U] = 1;
				}
			};
			Wake(V);
			for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
			{
				Wake(Around[A]);
			}
		}
		// (the vertices woken for the next pass: the flags set behind the sweep)
		NumActive = 0;
		for (int32 V = 0; V < Num; ++V)
		{
			if (NextActive[V])
			{
				Active[V] = 1;
				NextActive[V] = 0;
			}
			NumActive += Active[V];
		}
	}
	for (int32 V = 0; V < Num; ++V)
	{
		for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
		{
			Stats.LeftViolating += Around[A] > V && Violates(V, A) ? 1 : 0;
		}
	}
	// (the members of a stack leave with their top's weights)
	for (int32 V = 0; bTied && V < Num; ++V)
	{
		if (TiedTop[V] != V && Touched[TiedTop[V]])
		{
			Weights[V] = Weights[TiedTop[V]];
			Touched[V] = 1;
		}
	}
	// a seam's two sides take their summed weights, normalized (they are one point of the cloth)
	MergeSeamWeights(Lod, Weights, [&Touched](int32 V) { return Touched[V] != 0; });
	return Stats;
}

namespace
{
	/** A rigid motion as a unit dual quaternion (Kavan et al. 2008): Real the rotation, Dual half the translation times the rotation */
	struct FDualQuat
	{
		FQuat4d Real = FQuat4d::Identity;
		FQuat4d Dual = FQuat4d(0.0, 0.0, 0.0, 0.0);
	};

	FDualQuat DualQuatOf(const FMatrix44f& Skin)
	{
		// (the matrix's rotation with any scale taken out, and its translation)
		const FTransform3d Rigid{ FMatrix44d(Skin) };
		FDualQuat Out;
		Out.Real = Rigid.GetRotation().GetNormalized();
		const FVector3d T = Rigid.GetTranslation();
		Out.Dual = FQuat4d(T.X, T.Y, T.Z, 0.0) * Out.Real * 0.5;
		return Out;
	}

	/** The turn of To against From as a rotation vector (axis times angle, the short way round) */
	FVector3d TurnBetween(const FQuat4d& From, const FQuat4d& To)
	{
		FQuat4d Q = From.Inverse() * To;
		if (Q.W < 0.0)
		{
			Q = Q * -1.0;
		}
		return Q.GetNormalized().ToRotationVector();
	}

	constexpr int32 PoseFitMaxUnknowns = 40;

	/** Non-negative least squares on the normal equations (Lawson and Hanson's active set method): the X >= 0 that minimizes X' G X - 2 H' X for a symmetric positive definite
	 *  G (N x N, row major), N <= PoseFitMaxUnknowns */
	void SolveNonNegative(int32 N, const double* G, const double* H, double* X)
	{
		bool Passive[PoseFitMaxUnknowns] = {};
		double Largest = 0.0;
		for (int32 I = 0; I < N; ++I)
		{
			X[I] = 0.0;
			Largest = FMath::Max(Largest, FMath::Abs(H[I]));
		}
		const double Tolerance = 1e-10 * FMath::Max(Largest, 1.0);
		double M[PoseFitMaxUnknowns * PoseFitMaxUnknowns];
		double S[PoseFitMaxUnknowns];
		int32 Index[PoseFitMaxUnknowns];
		for (int32 Outer = 0; Outer < 3 * N; ++Outer)
		{
			// the unknown held at zero whose release lowers the error most
			int32 Best = INDEX_NONE;
			double BestGain = Tolerance;
			for (int32 J = 0; J < N; ++J)
			{
				if (!Passive[J])
				{
					double Gain = H[J];
					for (int32 I = 0; I < N; ++I)
					{
						Gain -= G[J * N + I] * X[I];
					}
					if (Gain > BestGain)
					{
						BestGain = Gain;
						Best = J;
					}
				}
			}
			if (Best == INDEX_NONE)
			{
				break;
			}
			Passive[Best] = true;
			for (int32 Inner = 0; Inner < 2 * N; ++Inner)
			{
				// the free unknowns' unconstrained solution (Cholesky)
				int32 Free = 0;
				for (int32 I = 0; I < N; ++I)
				{
					if (Passive[I])
					{
						Index[Free++] = I;
					}
				}
				if (Free == 0)
				{
					break;
				}
				for (int32 R = 0; R < Free; ++R)
				{
					for (int32 C = 0; C <= R; ++C)
					{
						double Sum = G[Index[R] * N + Index[C]];
						for (int32 K = 0; K < C; ++K)
						{
							Sum -= M[R * Free + K] * M[C * Free + K];
						}
						M[R * Free + C] = R == C ? FMath::Sqrt(FMath::Max(Sum, 1e-12)) : Sum / M[C * Free + C];
					}
				}
				for (int32 R = 0; R < Free; ++R)
				{
					double Sum = H[Index[R]];
					for (int32 K = 0; K < R; ++K)
					{
						Sum -= M[R * Free + K] * S[K];
					}
					S[R] = Sum / M[R * Free + R];
				}
				for (int32 R = Free - 1; R >= 0; --R)
				{
					double Sum = S[R];
					for (int32 K = R + 1; K < Free; ++K)
					{
						Sum -= M[K * Free + R] * S[K];
					}
					S[R] = Sum / M[R * Free + R];
				}
				// all positive: taken; else as far towards it as keeps every unknown at or above zero, and the ones that reach zero are held again
				double Step = 1.0;
				bool bAllPositive = true;
				for (int32 R = 0; R < Free; ++R)
				{
					if (S[R] <= 0.0)
					{
						bAllPositive = false;
						const double Xi = X[Index[R]];
						Step = FMath::Min(Step, Xi / FMath::Max(Xi - S[R], 1e-300));
					}
				}
				if (bAllPositive)
				{
					for (int32 R = 0; R < Free; ++R)
					{
						X[Index[R]] = S[R];
					}
					break;
				}
				for (int32 R = 0; R < Free; ++R)
				{
					double& Xi = X[Index[R]];
					Xi += Step * (S[R] - Xi);
					if (Xi <= 1e-12)
					{
						Xi = 0.0;
						Passive[Index[R]] = false;
					}
				}
			}
		}
	}
}

bool MwhOutfitFit::FBakedPoses::Save(const FString& File) const
{
	TArray<uint8> Bytes;
	FMemoryWriter Ar(Bytes);
	FString Magic = TEXT("MWHPOSE1");
	FBakedPoses& Self = const_cast<FBakedPoses&>(*this);
	Ar << Magic << Self.Bones << Self.Reference << Self.Names << Self.Poses;
	return FFileHelper::SaveArrayToFile(Bytes, *File);
}

bool MwhOutfitFit::FBakedPoses::Load(const FString& File)
{
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *File, FILEREAD_Silent))
	{
		return false;
	}
	FMemoryReader Ar(Bytes);
	FString Magic;
	Ar << Magic;
	if (Magic != TEXT("MWHPOSE1"))
	{
		return false;
	}
	Ar << Bones << Reference << Names << Poses;
	if (Ar.IsError() || Reference.Num() != Bones.Num() || Poses.IsEmpty() || Algo::AnyOf(Poses, [this](const TArray<FTransform3f>& P) { return P.Num() != Bones.Num(); }))
	{
		*this = FBakedPoses();
		return false;
	}
	return true;
}

void MwhOutfitFit::FBakedPoses::ForBody(TConstArrayView<FName> BoneNames, TConstArrayView<int32> Parents, TConstArrayView<FTransform> ReferenceLocal, FPoseSet& Out) const
{
	const int32 NumBones = Parents.Num();
	Out = FPoseSet();
	if (NumBones == 0 || BoneNames.Num() != NumBones || ReferenceLocal.Num() != NumBones || Poses.IsEmpty())
	{
		return;
	}
	TMap<FName, int32> BakedOf;
	for (int32 B = 0; B < Bones.Num(); ++B)
	{
		BakedOf.Add(FName(*Bones[B]), B);
	}
	Out.Parents = Parents;
	Out.bRigid.Init(true, NumBones);
	Out.Skin.SetNum(Poses.Num());
	TArray<FTransform> ReferenceCS, PoseCS;
	ReferenceCS.SetNum(NumBones);
	PoseCS.SetNum(NumBones);
	TArray<FMatrix> ReferenceInverse;
	ReferenceInverse.SetNum(NumBones);
	for (int32 B = 0; B < NumBones; ++B)
	{
		ReferenceCS[B] = Parents[B] == INDEX_NONE ? ReferenceLocal[B] : ReferenceLocal[B] * ReferenceCS[Parents[B]];
		ReferenceInverse[B] = ReferenceCS[B].Inverse().ToMatrixWithScale();
	}
	Out.RefPosition.SetNumUninitialized(NumBones);
	for (int32 B = 0; B < NumBones; ++B)
	{
		Out.RefPosition[B] = FVector3f(ReferenceCS[B].GetTranslation());
	}
	for (int32 P = 0; P < Poses.Num(); ++P)
	{
		Out.Skin[P].SetNumUninitialized(NumBones);
		for (int32 B = 0; B < NumBones; ++B)
		{
			FTransform Local = ReferenceLocal[B];
			if (const int32* Baked = BakedOf.Find(BoneNames[B]))
			{
				// The pose on this body as a clip plays on it: each bone's own rotation as baked, its place this body's own and what the pose adds to it, its scale the
				// reference's times what the pose scales it by. (Not the pose as a change against the baked body's reference put on this body's: the bodies' reference
				// rotations differ by up to 5 degrees at the clavicles, the upper arms and the forearms' twist joints, and that leaves the arms of another body up to
				// 1.8 cm from where the rig has them; this way the body's skin is the live rig's to the hundredth of a centimetre on a thin, a heavy and the baked body.)
				const FTransform Posed(Poses[P][*Baked]), BakedReference(Reference[*Baked]);
				const FVector Added = Posed.GetTranslation() - BakedReference.GetTranslation();
				const FVector From = BakedReference.GetScale3D();
				const FVector Scaled(FMath::IsNearlyZero(From.X) ? 1.0 : Posed.GetScale3D().X / From.X, FMath::IsNearlyZero(From.Y) ? 1.0 : Posed.GetScale3D().Y / From.Y,
					FMath::IsNearlyZero(From.Z) ? 1.0 : Posed.GetScale3D().Z / From.Z);
				Local = FTransform(Posed.GetRotation(), ReferenceLocal[B].GetTranslation() + Added, ReferenceLocal[B].GetScale3D() * Scaled);
				// (a bone the rig moves or scales against its parent is a muscle helper; the root and its children are moved by the clip itself)
				const bool bMoved = Added.Size() > 0.3 || !(Scaled - FVector::OneVector).IsNearlyZero(0.02);
				if (bMoved && Parents[B] != INDEX_NONE && Parents[Parents[B]] != INDEX_NONE)
				{
					Out.bRigid[B] = false;
				}
			}
			PoseCS[B] = Parents[B] == INDEX_NONE ? Local : Local * PoseCS[Parents[B]];
			// (as the engine makes a bone's skinning matrix: the inverse reference matrix times the pose's)
			Out.Skin[P][B] = FMatrix44f(ReferenceInverse[B] * PoseCS[B].ToMatrixWithScale());
		}
	}
}

MwhOutfitFit::FPoseFitStats MwhOutfitFit::FitWeightsToPoses(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, const FPoseSet& Poses, const FPoseFitSettings& Settings,
	TConstArrayView<int32> SectionOfVertex, TConstArrayView<TBitArray<>> SectionBones, TConstArrayView<uint8> OwnWeights, TArray<FWeights>& Weights)
{
	FPoseFitStats Stats;
	constexpr int32 MaxLimbs = 4;
	// (a bone that makes less than this of the limb's turn belongs to the trunk, more than that to the limb; between them it is a stage: a helper that turns part of the way)
	constexpr float TrunkShare = 0.35f;
	constexpr float LimbShareOfBone = 0.65f;
	const int32 Num = Lod.NumVertices;
	const int32 NumBones = Poses.Parents.Num();
	const int32 NumPoses = Poses.Skin.Num();
	const int32 NumLimbs = Poses.Limbs.Num();
	if (!Poses.IsValid() || Num == 0 || Weights.Num() != Num || Positions.Num() != Num || Lod.NeighborStart.Num() != Num + 1 || NumLimbs > MaxLimbs)
	{
		return Stats;
	}
	// --- the bones: each one's rigid motion in each pose, the limb it belongs to, its share of the limb's turn, and the rigid bone it counts as
	TArray<FDualQuat> Motion;
	Motion.SetNum(NumPoses * NumBones);
	for (int32 P = 0; P < NumPoses; ++P)
	{
		for (int32 B = 0; B < NumBones; ++B)
		{
			Motion[P * NumBones + B] = DualQuatOf(Poses.Skin[P][B]);
		}
	}
	auto IsUnder = [&Poses](int32 Bone, int32 Ancestor)
	{
		for (int32 B = Bone; B != INDEX_NONE; B = Poses.Parents[B])
		{
			if (B == Ancestor)
			{
				return true;
			}
		}
		return false;
	};
	TArray<int8> LimbOf;
	LimbOf.Init(-1, NumBones);
	TArray<float> Share;
	Share.Init(0.f, NumBones);
	TArray<uint8> bRootJoint, bPastRoot;
	bRootJoint.Init(0, NumBones);
	bPastRoot.Init(0, NumBones);
	for (int32 L = 0; L < NumLimbs; ++L)
	{
		const FPoseSet::FLimb& Limb = Poses.Limbs[L];
		if (!Poses.Parents.IsValidIndex(Limb.Girdle) || !Poses.Parents.IsValidIndex(Limb.Bone) || !Poses.Parents.IsValidIndex(Poses.Parents[Limb.Girdle]))
		{
			continue;
		}
		const int32 Trunk = Poses.Parents[Limb.Girdle];
		TArray<FVector3d, TInlineAllocator<32>> Turn;
		double Total = 0.0;
		for (int32 P = 0; P < NumPoses; ++P)
		{
			Turn.Add(TurnBetween(Motion[P * NumBones + Trunk].Real, Motion[P * NumBones + Limb.Bone].Real));
			Total += Turn.Last().SizeSquared();
		}
		if (Total < 1e-6)
		{
			continue;
		}
		for (int32 B = 0; B < NumBones; ++B)
		{
			if (!IsUnder(B, Limb.Girdle))
			{
				continue;
			}
			LimbOf[B] = int8(L);
			if (Limb.Next != INDEX_NONE && IsUnder(B, Limb.Next))
			{
				Share[B] = 1.f;
				bPastRoot[B] = 1;
				continue;
			}
			// (the joints round the limb's root: the stages a vertex's weights may go through)
			bRootJoint[B] = 1;
			double Sum = 0.0;
			for (int32 P = 0; P < NumPoses; ++P)
			{
				Sum += TurnBetween(Motion[P * NumBones + Trunk].Real, Motion[P * NumBones + B].Real) | Turn[P];
			}
			Share[B] = float(FMath::Clamp(Sum / Total, 0.0, 1.0));
		}
	}
	TArray<int32> CountsAs;
	CountsAs.SetNumUninitialized(NumBones);
	for (int32 B = 0; B < NumBones; ++B)
	{
		int32 Rigid = B;
		while (!Poses.bRigid[Rigid] && Poses.Parents[Rigid] != INDEX_NONE)
		{
			Rigid = Poses.Parents[Rigid];
		}
		CountsAs[B] = Rigid;
	}
	// --- the cloth: the vertices at one place are one point (a sleeve and a bodice are pieces of their own that meet in a seam): each vertex's first of its place, the places'
	// vertices in a list
	TArray<int32> First, PlaceNext;
	First.SetNumUninitialized(Num);
	PlaceNext.Init(INDEX_NONE, Num);
	{
		TMap<FIntVector, int32> Places;
		Places.Reserve(Num);
		TArray<int32> Last;
		Last.SetNumUninitialized(Num);
		for (int32 V = 0; V < Num; ++V)
		{
			const FIntVector Key(FMath::RoundToInt32(Positions[V].X * 1000.f), FMath::RoundToInt32(Positions[V].Y * 1000.f), FMath::RoundToInt32(Positions[V].Z * 1000.f));
			if (const int32* Known = Places.Find(Key))
			{
				First[V] = *Known;
				PlaceNext[Last[*Known]] = V;
				Last[*Known] = V;
			}
			else
			{
				Places.Add(Key, V);
				First[V] = V;
				Last[V] = V;
			}
		}
	}
	// --- per limb: each place's share of the limb's motion now, and the share it may have. The cloth between the limb's and the trunk's goes a share of the way with the limb;
	// along an edge whose ends differ in share by D, the limb's motion against the trunk (M, along the edge) changes the edge's length by D x M in that pose. Where that
	// shortens the edge by more than its length over RampSlack the cloth folds over itself (over the shoulder of a raised arm), where it lengthens it by more than its length
	// over RampStretch it is torn into slivers (under the arm): the shares are relaxed until no edge does either in any pose, which makes the ramp as wide as the poses need
	// at each place and no wider, and leaves the cloth's own design (where its maker, or the body's skin under it, put the ramp) where it already holds
	TArray<float> NewShare;
	NewShare.SetNumZeroed(Num * NumLimbs);
	TArray<float> OldShare;
	OldShare.SetNumZeroed(Num * NumLimbs);
	int32 RampBone[MaxLimbs];
	for (int32 L = 0; L < NumLimbs; ++L)
	{
		const FPoseSet::FLimb& Limb = Poses.Limbs[L];
		const int32 Trunk = Poses.Parents.IsValidIndex(Limb.Girdle) ? Poses.Parents[Limb.Girdle] : INDEX_NONE;
		RampBone[L] = Poses.Parents.IsValidIndex(Limb.Bone) ? CountsAs[Limb.Bone] : 0;
		if (Trunk == INDEX_NONE || !Poses.Parents.IsValidIndex(Limb.Bone))
		{
			continue;
		}
		TArray<float> At;
		At.SetNumZeroed(Num);
		TMap<int32, float> LimbBones;
		for (int32 V = 0; V < Num; ++V)
		{
			float Now = 0.f;
			for (const TPair<int32, float>& B : Weights[V])
			{
				// (a trunk bone's own small turn, the clavicle's, stays with the trunk's part of the weights)
				if (B.Key < NumBones && LimbOf[B.Key] == L && Share[B.Key] >= TrunkShare)
				{
					Now += B.Value * Share[B.Key];
					// (the limb bones of the cloth between the two: the strongest is the limb bone of a vertex that has none of its own)
					if (Share[B.Key] > LimbShareOfBone && !bPastRoot[B.Key])
					{
						LimbBones.FindOrAdd(CountsAs[B.Key]) += B.Value;
					}
				}
			}
			OldShare[V * NumLimbs + L] = Now;
			At[V] = OldShare[First[V] * NumLimbs + L];
		}
		// the cloth this is about: within RampRings edges of where the share is neither none nor all (the ramp as it is; it may widen that far)
		TArray<uint8> bNear;
		bNear.Init(0, Num);
		{
			TArray<int32> Front, Next;
			for (int32 V = 0; V < Num; ++V)
			{
				if (At[V] > 0.02f && At[V] < 0.98f)
				{
					bNear[V] = 1;
					Front.Add(V);
				}
			}
			for (int32 Ring = 0; Ring < Settings.RampRings && !Front.IsEmpty(); ++Ring)
			{
				Next.Reset();
				auto Reach = [&](int32 U)
				{
					if (!bNear[U])
					{
						bNear[U] = 1;
						Next.Add(U);
					}
				};
				for (const int32 V : Front)
				{
					for (int32 N = Lod.NeighborStart[V]; N < Lod.NeighborStart[V + 1]; ++N)
					{
						Reach(Lod.Neighbors[N]);
					}
					for (int32 U = First[V]; U != INDEX_NONE; U = PlaceNext[U])
					{
						Reach(U);
					}
				}
				Swap(Front, Next);
			}
		}
		float Strongest = 0.f;
		for (const TPair<int32, float>& B : LimbBones)
		{
			if (B.Value > Strongest || (B.Value == Strongest && B.Key < RampBone[L]))
			{
				Strongest = B.Value;
				RampBone[L] = B.Key;
			}
		}
		// each edge between two places: by how much B's share may be over A's (Up) and under it (Down), from how far the limb's motion against the trunk moves along the
		// edge, the least and the most over the poses (in the trunk's frame)
		struct FEdge
		{
			int32 A;
			int32 B;
			float Up;
			float Down;
		};
		const float Shorten = 1.f / FMath::Max(Settings.RampSlack, 1.01f);
		const float Lengthen = 1.f / FMath::Max(Settings.RampStretch, 0.01f);
		TArray<FEdge> Edges;
		for (int32 V = 0; V < Num; ++V)
		{
			for (int32 N = Lod.NeighborStart[V]; N < Lod.NeighborStart[V + 1]; ++N)
			{
				const int32 U = Lod.Neighbors[N];
				if (U <= V || First[U] == First[V] || !bNear[V] || !bNear[U])
				{
					continue;
				}
				const FVector3f Along = Positions[U] - Positions[V];
				const float Length = Along.Size();
				if (Length < 1e-3f)
				{
					continue;
				}
				const FVector3f Middle = (Positions[U] + Positions[V]) * 0.5f;
				const FVector3d Unit(Along / Length);
				float Least = 0.f, Most = 0.f;
				for (int32 P = 0; P < NumPoses; ++P)
				{
					const FVector3d Apart(Poses.Skin[P][Limb.Bone].TransformPosition(Middle) - Poses.Skin[P][Trunk].TransformPosition(Middle));
					const float Moves = float(Motion[P * NumBones + Trunk].Real.UnrotateVector(Apart) | Unit);
					Least = FMath::Min(Least, Moves);
					Most = FMath::Max(Most, Moves);
				}
				FEdge Edge{ First[V], First[U], 1.f, 1.f };
				if (Least < 0.f)
				{
					Edge.Up = FMath::Min(Edge.Up, Length * Shorten / -Least);
					Edge.Down = FMath::Min(Edge.Down, Length * Lengthen / -Least);
				}
				if (Most > 0.f)
				{
					Edge.Up = FMath::Min(Edge.Up, Length * Lengthen / Most);
					Edge.Down = FMath::Min(Edge.Down, Length * Shorten / Most);
				}
				// (shares lie between 0 and 1: an edge that allows a whole step either way bounds nothing)
				if (Edge.Up < 1.f || Edge.Down < 1.f)
				{
					Edges.Add(Edge);
				}
			}
		}
		// (an edge whose ends differ by more than it may: both ends move half the excess towards each other, so the ramp widens about where it was)
		for (int32 Pass = 0; Pass < Settings.RampPasses; ++Pass)
		{
			float Worst = 0.f;
			for (const FEdge& Edge : Edges)
			{
				const float Differ = At[Edge.B] - At[Edge.A];
				const float Over = Differ > Edge.Up ? Differ - Edge.Up : Differ < -Edge.Down ? Differ + Edge.Down : 0.f;
				if (Over != 0.f)
				{
					At[Edge.A] += Over * 0.5f;
					At[Edge.B] -= Over * 0.5f;
					Worst = FMath::Max(Worst, FMath::Abs(Over));
				}
			}
			if (Worst < 1e-3f)
			{
				break;
			}
		}
		for (int32 V = 0; V < Num; ++V)
		{
			NewShare[V * NumLimbs + L] = FMath::Clamp(At[First[V]], 0.f, 1.f);
			Stats.Widened += FMath::Abs(NewShare[V * NumLimbs + L] - OldShare[V * NumLimbs + L]) > 0.02f ? 1 : 0;
		}
	}
	// --- per place of the cloth (its first vertex; the others take its weights): where it should be in each pose, and the weights that put it nearest
	TArray<FWeights> Fitted;
	Fitted.SetNum(Num);
	TArray<float> OffBefore, OffAfter;
	OffBefore.Init(-1.f, Num);
	OffAfter.Init(0.f, Num);
	const bool bSections = !SectionBones.IsEmpty() && SectionOfVertex.Num() == Num;
	ParallelFor(Num, [&](int32 V)
	{
		if (First[V] != V)
		{
			return;
		}
		// (the cloth past the limb's next joint, the elbow and the forearm, is not the root's: it keeps its weights)
		for (const TPair<int32, float>& B : Weights[V])
		{
			if (B.Key < NumBones && bPastRoot[B.Key] && B.Value > 0.01f)
			{
				return;
			}
		}
		bool bTouched = false;
		for (int32 L = 0; L < NumLimbs; ++L)
		{
			bTouched |= NewShare[V * NumLimbs + L] > 1e-3f || OldShare[V * NumLimbs + L] > 1e-3f;
		}
		if (!bTouched)
		{
			return;
		}
		// the weights it should move by: its own, a bone that is not rigid as the joint it hangs from; what such a bone adds to that joint's motion is carried along as it is
		// (the body's corrective under the cloth: a chest muscle, a biceps, the shoulder's tuck). Not carried: a helper that turns part of the way with the limb where the
		// weights are the garment's own and not the skin's under it: they were made on another body's rig, and on this one that helper is not where their maker saw it
		struct FCarried
		{
			int32 Bone;
			int32 Rigid;
			float Weight;
		};
		TArray<FCarried, TInlineAllocator<MAX_TOTAL_INFLUENCES>> Carried;
		auto Allowed = [&](int32 Bone)
		{
			if (!bSections)
			{
				return true;
			}
			for (int32 U = V; U != INDEX_NONE; U = PlaceNext[U])
			{
				const int32 Section = SectionOfVertex[U];
				if (!SectionBones.IsValidIndex(Section) || !SectionBones[Section].IsValidIndex(Bone) || !SectionBones[Section][Bone])
				{
					return false;
				}
			}
			return true;
		};
		const bool bCarry = !OwnWeights.IsValidIndex(V) || OwnWeights[V] == 0;
		FWeights Kinematic;
		for (const TPair<int32, float>& B : Weights[V])
		{
			if (B.Key < NumBones && B.Value > 0.f)
			{
				AddTo(Kinematic, CountsAs[B.Key], B.Value);
				const bool bStage = LimbOf[B.Key] >= 0 && Share[B.Key] >= TrunkShare && Share[B.Key] <= LimbShareOfBone;
				if ((bCarry || !bStage) && CountsAs[B.Key] != B.Key)
				{
					Carried.Add({ B.Key, CountsAs[B.Key], B.Value });
				}
			}
		}
		// where its share of a limb's motion changed: that much of the way to the limb's bones (its own limb bones, or the ramp's), or to the trunk's
		float Limbs[MaxLimbs];
		for (int32 L = 0; L < NumLimbs; ++L)
		{
			const float Old = OldShare[V * NumLimbs + L];
			const float New = NewShare[V * NumLimbs + L];
			Limbs[L] = FMath::Max(Old, New);
			if (FMath::Abs(New - Old) < 1e-3f)
			{
				continue;
			}
			const bool bMore = New > Old;
			const float Mix = FMath::Clamp(bMore ? (New - Old) / FMath::Max(1.f - Old, 1e-3f) : (Old - New) / FMath::Max(Old, 1e-3f), 0.f, 1.f);
			FWeights Part;
			float PartTotal = 0.f;
			for (const TPair<int32, float>& B : Weights[V])
			{
				const bool bLimbBone = B.Key < NumBones && LimbOf[B.Key] == L && Share[B.Key] > LimbShareOfBone;
				const bool bTrunkBone = B.Key < NumBones && (LimbOf[B.Key] < 0 || Share[B.Key] < TrunkShare);
				if (bMore ? bLimbBone : bTrunkBone)
				{
					AddTo(Part, CountsAs[B.Key], B.Value);
					PartTotal += B.Value;
				}
			}
			if (PartTotal <= 1e-6f)
			{
				Part.Reset();
				Part.Add({ bMore ? RampBone[L] : CountsAs[Poses.Parents[Poses.Limbs[L].Girdle]], 1.f });
				PartTotal = 1.f;
			}
			for (TPair<int32, float>& B : Kinematic)
			{
				B.Value *= 1.f - Mix;
			}
			for (const TPair<int32, float>& B : Part)
			{
				AddTo(Kinematic, B.Key, B.Value / PartTotal * Mix);
			}
			for (FCarried& C : Carried)
			{
				C.Weight *= 1.f - Mix;
			}
		}
		Restrict(Kinematic, MAX_TOTAL_INFLUENCES);
		if (Kinematic.IsEmpty())
		{
			return;
		}
		// where it is now and where it should be, in each pose
		const FVector3d Rest(Positions[V]);
		TArray<FVector3d, TInlineAllocator<32>> Target;
		Target.SetNumUninitialized(NumPoses);
		double Worst = 0.0, MeanBefore = 0.0;
		for (int32 P = 0; P < NumPoses; ++P)
		{
			const FDualQuat* PoseMotion = Motion.GetData() + P * NumBones;
			const FQuat4d Pivot = PoseMotion[Kinematic[0].Key].Real;
			FQuat4d Real(0.0, 0.0, 0.0, 0.0), Dual(0.0, 0.0, 0.0, 0.0);
			for (const TPair<int32, float>& B : Kinematic)
			{
				const FDualQuat& Q = PoseMotion[B.Key];
				const double Signed = (Q.Real | Pivot) < 0.0 ? -double(B.Value) : double(B.Value);
				Real = Real + Q.Real * Signed;
				Dual = Dual + Q.Dual * Signed;
			}
			const double Length = FMath::Max(Real.Size(), 1e-12);
			Real = Real * (1.0 / Length);
			Dual = Dual * (1.0 / Length);
			const FQuat4d Moved = Dual * Real.Inverse() * 2.0;
			Target[P] = Real.RotateVector(Rest) + FVector3d(Moved.X, Moved.Y, Moved.Z);
			for (const FCarried& C : Carried)
			{
				Target[P] += FVector3d(Poses.Skin[P][C.Bone].TransformPosition(Positions[V]) - Poses.Skin[P][C.Rigid].TransformPosition(Positions[V])) * double(C.Weight);
			}
			FVector3d Now = FVector3d::ZeroVector;
			for (const TPair<int32, float>& B : Weights[V])
			{
				Now += FVector3d(Poses.Skin[P][B.Key].TransformPosition(Positions[V])) * double(B.Value);
			}
			const double Off = FVector3d::Distance(Now, Target[P]);
			Worst = FMath::Max(Worst, Off);
			MeanBefore += Off / NumPoses;
		}
		if (Worst <= Settings.KeepWithinCm)
		{
			return;
		}
		// the bones it may skin with, of those every section with a vertex at this place has: the rigid ones among its own, the ones it should move by, and the rigid joints
		// round the roots of its limbs (the stages). A bone that is not rigid is never solved for: its motion on this body is not the baked one's, and the least squares would
		// lean on it. The carried ones keep the weight they are carried with.
		TArray<int32, TInlineAllocator<PoseFitMaxUnknowns>> Bones;
		TArray<double, TInlineAllocator<PoseFitMaxUnknowns>> Had;
		auto Offer = [&](int32 Bone, float Weight)
		{
			const int32 At = Bones.Find(Bone);
			if (At != INDEX_NONE)
			{
				Had[At] += Weight;
			}
			else if (Poses.bRigid[Bone] && Bones.Num() < PoseFitMaxUnknowns && Allowed(Bone))
			{
				Bones.Add(Bone);
				Had.Add(Weight);
			}
		};
		for (const TPair<int32, float>& B : Weights[V])
		{
			Offer(B.Key, B.Value);
		}
		for (const TPair<int32, float>& B : Kinematic)
		{
			Offer(B.Key, 0.f);
		}
		for (int32 B = 0; B < NumBones; ++B)
		{
			if (bRootJoint[B] && Limbs[LimbOf[B]] > 0.f)
			{
				Offer(B, 0.f);
			}
		}
		FWeights Kept;
		float KeptTotal = 0.f;
		for (const FCarried& C : Carried)
		{
			if (Allowed(C.Bone))
			{
				AddTo(Kept, C.Bone, C.Weight);
				KeptTotal += C.Weight;
			}
		}
		const int32 N = Bones.Num();
		const double Free = 1.0 - double(KeptTotal);
		if (N == 0 || Free <= 1e-3)
		{
			return;
		}
		// least squares over the rigid bones' weights w: sum over the poses of |sum_b w_b (M_b x - target) + kept|^2 + Stay |w - had|^2, the weights summing to what the kept
		// ones leave (a heavy row), none negative
		double G[PoseFitMaxUnknowns * PoseFitMaxUnknowns] = {};
		double H[PoseFitMaxUnknowns] = {};
		double X[PoseFitMaxUnknowns];
		TArray<FVector3d, TInlineAllocator<PoseFitMaxUnknowns>> Away;
		Away.SetNumUninitialized(N);
		constexpr double SumToOne = 1e4;
		const double Stay = double(Settings.Stay);
		for (int32 P = 0; P < NumPoses; ++P)
		{
			FVector3d Fixed = FVector3d::ZeroVector;
			for (const TPair<int32, float>& B : Kept)
			{
				Fixed += (FVector3d(Poses.Skin[P][B.Key].TransformPosition(Positions[V])) - Target[P]) * double(B.Value);
			}
			for (int32 I = 0; I < N; ++I)
			{
				Away[I] = FVector3d(Poses.Skin[P][Bones[I]].TransformPosition(Positions[V])) - Target[P];
				H[I] -= Away[I] | Fixed;
			}
			for (int32 I = 0; I < N; ++I)
			{
				for (int32 J = 0; J <= I; ++J)
				{
					G[I * N + J] += Away[I] | Away[J];
				}
			}
		}
		for (int32 I = 0; I < N; ++I)
		{
			for (int32 J = 0; J <= I; ++J)
			{
				G[I * N + J] += SumToOne;
				G[J * N + I] = G[I * N + J];
			}
			G[I * N + I] += Stay + 1e-9;
			H[I] += SumToOne * Free + Stay * Had[I];
		}
		SolveNonNegative(N, G, H, X);
		// the strongest rigid bones that leave room for the kept ones, scaled to what those leave
		FWeights Solved;
		for (int32 I = 0; I < N; ++I)
		{
			if (X[I] > 1e-4)
			{
				Solved.Add({ Bones[I], float(X[I]) });
			}
		}
		Restrict(Solved, FMath::Clamp(Settings.MaxBones - Kept.Num(), 1, int32(MAX_TOTAL_INFLUENCES)));
		if (Solved.IsEmpty())
		{
			return;
		}
		FWeights New = Kept;
		for (const TPair<int32, float>& B : Solved)
		{
			AddTo(New, B.Key, B.Value * float(Free));
		}
		Restrict(New, MAX_TOTAL_INFLUENCES);
		double MeanAfter = 0.0;
		for (int32 P = 0; P < NumPoses; ++P)
		{
			FVector3d Now = FVector3d::ZeroVector;
			for (const TPair<int32, float>& B : New)
			{
				Now += FVector3d(Poses.Skin[P][B.Key].TransformPosition(Positions[V])) * double(B.Value);
			}
			MeanAfter += FVector3d::Distance(Now, Target[P]) / NumPoses;
		}
		// (every vertex of the region takes its solved weights: one that kept its own beside neighbours that did not would be a step in the cloth)
		Fitted[V] = MoveTemp(New);
		OffBefore[V] = float(MeanBefore);
		OffAfter[V] = float(MeanAfter);
	});
	double SumBefore = 0.0, SumAfter = 0.0;
	for (int32 V = 0; V < Num; ++V)
	{
		const int32 Place = First[V];
		if (Fitted[Place].IsEmpty())
		{
			continue;
		}
		Weights[V] = Fitted[Place];
		++Stats.Refit;
		SumBefore += OffBefore[Place];
		SumAfter += OffAfter[Place];
	}
	if (Stats.Refit > 0)
	{
		Stats.OffBeforeCm = float(SumBefore / Stats.Refit);
		Stats.OffAfterCm = float(SumAfter / Stats.Refit);
	}
	return Stats;
}

int32 MwhOutfitFit::MarkUvIslands(const FTopology::FLod& Lod, TConstArrayView<TPair<FVector4f, uint8>> Rects, TArray<uint8>& Sides)
{
	if (Lod.UV0.Num() != Lod.NumVertices)
	{
		return 0;
	}
	// the islands: the vertices joined by the triangles (a union find), and each island's UV box
	TArray<int32> Parent;
	Parent.SetNumUninitialized(Lod.NumVertices);
	for (int32 V = 0; V < Parent.Num(); ++V)
	{
		Parent[V] = V;
	}
	auto Find = [&Parent](int32 V)
	{
		while (Parent[V] != V)
		{
			Parent[V] = Parent[Parent[V]];
			V = Parent[V];
		}
		return V;
	};
	for (int32 I = 0; I + 2 < Lod.Triangles.Num(); I += 3)
	{
		Parent[Find(Lod.Triangles[I])] = Find(Lod.Triangles[I + 1]);
		Parent[Find(Lod.Triangles[I + 1])] = Find(Lod.Triangles[I + 2]);
	}
	TArray<FVector2f> Low, High;
	Low.Init(FVector2f(FLT_MAX, FLT_MAX), Parent.Num());
	High.Init(FVector2f(-FLT_MAX, -FLT_MAX), Parent.Num());
	for (const int32 V : Lod.Triangles)
	{
		const int32 Root = Find(V);
		Low[Root] = FVector2f::Min(Low[Root], Lod.UV0[V]);
		High[Root] = FVector2f::Max(High[Root], Lod.UV0[V]);
	}
	int32 Marked = 0;
	const int32 NumTriangles = FMath::Min(Sides.Num(), Lod.Triangles.Num() / 3);
	for (int32 T = 0; T < NumTriangles; ++T)
	{
		const int32 Root = Find(Lod.Triangles[T * 3]);
		const FVector2f Centre = (Low[Root] + High[Root]) * 0.5f;
		for (const TPair<FVector4f, uint8>& Entry : Rects)
		{
			const FVector4f& Rect = Entry.Key;
			if (Centre.X >= Rect.X && Centre.Y >= Rect.Y && Centre.X <= Rect.Z && Centre.Y <= Rect.W)
			{
				Sides[T] |= Entry.Value;
				++Marked;
				break;
			}
		}
	}
	return Marked;
}

int32 MwhOutfitFit::EaseCreases(const FTopology::FLod& Lod, TConstArrayView<FVector4f> Rects, float FromDegrees, float ReachCm, int32 Rounds, TArray<FVector3f>& InOutPositions)
{
	const int32 Num = Lod.NumVertices;
	if (Lod.UV0.Num() != Num || InOutPositions.Num() != Num || Rects.IsEmpty() || Rounds <= 0 || ReachCm <= 0.f)
	{
		return 0;
	}
	// the pieces (vertices joined by triangles) and the creases in the rectangles
	TArray<int32> Parent;
	Parent.SetNumUninitialized(Num);
	TBitArray<> InRect(false, Num);
	for (int32 V = 0; V < Num; ++V)
	{
		Parent[V] = V;
		const FVector2f UV(Lod.UV0[V]);
		InRect[V] = Rects.ContainsByPredicate([&UV](const FVector4f& Rect) { return UV.X >= Rect.X && UV.Y >= Rect.Y && UV.X <= Rect.Z && UV.Y <= Rect.W; });
	}
	auto Find = [&Parent](int32 V)
	{
		while (Parent[V] != V)
		{
			Parent[V] = Parent[Parent[V]];
			V = Parent[V];
		}
		return V;
	};
	TMap<uint64, FVector3f> Sides;
	TArray<FVector3f> Creases;
	TSet<int32> Pieces;
	const float FlatDot = FMath::Cos(FMath::DegreesToRadians(FromDegrees));
	for (int32 I = 0; I + 2 < Lod.Triangles.Num(); I += 3)
	{
		const int32 C[3] = { int32(Lod.Triangles[I]), int32(Lod.Triangles[I + 1]), int32(Lod.Triangles[I + 2]) };
		Parent[Find(C[0])] = Find(C[1]);
		Parent[Find(C[1])] = Find(C[2]);
		if (!InRect[C[0]] || !InRect[C[1]] || !InRect[C[2]])
		{
			continue;
		}
		const FVector3f Normal = FVector3f::CrossProduct(InOutPositions[C[1]] - InOutPositions[C[0]], InOutPositions[C[2]] - InOutPositions[C[0]]).GetSafeNormal();
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 A = C[K], B = C[(K + 1) % 3];
			const uint64 Key = EdgeKey(A, B);
			if (const FVector3f* Other = Sides.Find(Key))
			{
				if (FVector3f::DotProduct(*Other, Normal) < FlatDot && !Normal.IsZero() && !Other->IsZero())
				{
					Creases.Add((InOutPositions[A] + InOutPositions[B]) * 0.5f);
					Pieces.Add(A);
				}
			}
			else
			{
				Sides.Add(Key, Normal);
			}
		}
	}
	if (Creases.IsEmpty())
	{
		return 0;
	}
	TSet<int32> Roots;
	for (const int32 V : Pieces)
	{
		Roots.Add(Find(V));
	}
	// (whole within two fifths of the reach)
	TArray<int32> Own, Beside;
	TArray<float> Share;
	Share.SetNumZeroed(Num);
	const FBox3f Zone = FBox3f(Creases.GetData(), Creases.Num()).ExpandBy(ReachCm);
	for (int32 V = 0; V < Num; ++V)
	{
		if (!Zone.IsInside(InOutPositions[V]))
		{
			continue;
		}
		float Nearest = ReachCm * ReachCm;
		for (const FVector3f& Crease : Creases)
		{
			Nearest = FMath::Min(Nearest, FVector3f::DistSquared(Crease, InOutPositions[V]));
		}
		Share[V] = FMath::Clamp((ReachCm - FMath::Sqrt(Nearest)) / (0.6f * ReachCm), 0.f, 1.f);
		if (Share[V] > 0.f)
		{
			(Roots.Contains(Find(V)) ? Own : Beside).Add(V);
		}
	}
	TArray<int32> AroundStart, Around;
	AroundLists(Lod, AroundStart, Around);
	const TArray<FVector3f> Before = InOutPositions;
	TArray<FVector3f> Next;
	Next.SetNumUninitialized(Own.Num());
	for (int32 Round = 0; Round < Rounds; ++Round)
	{
		for (int32 K = 0; K < Own.Num(); ++K)
		{
			const int32 V = Own[K], Count = AroundStart[V + 1] - AroundStart[V];
			FVector3f Mean = FVector3f::ZeroVector;
			for (int32 A = AroundStart[V]; A < AroundStart[V + 1]; ++A)
			{
				Mean += InOutPositions[Around[A]];
			}
			Next[K] = Count > 0 ? FMath::Lerp(InOutPositions[V], Mean / float(Count), 0.5f * Share[V]) : InOutPositions[V];
		}
		for (int32 K = 0; K < Own.Num(); ++K)
		{
			InOutPositions[Own[K]] = Next[K];
		}
	}
	// (the pieces beside them: by the mean way of the eased cloth within BesideCm)
	constexpr float BesideCm = 1.5f;
	int32 Moved = Own.Num();
	for (const int32 V : Beside)
	{
		FVector3f Way = FVector3f::ZeroVector;
		float Sum = 0.f;
		for (const int32 O : Own)
		{
			const float Squared = FVector3f::DistSquared(Before[O], Before[V]);
			if (Squared < BesideCm * BesideCm)
			{
				const float Weight = 1.f / (Squared + 0.0004f);
				Way += (InOutPositions[O] - Before[O]) * Weight;
				Sum += Weight;
			}
		}
		if (Sum > 0.f)
		{
			InOutPositions[V] += Way / Sum;
			++Moved;
		}
	}
	return Moved;
}

int32 MwhOutfitFit::TuckSewnEdge(const FTopology::FLod& Lod, TConstArrayView<FVector4f> Rects, float Cm, TArray<FVector3f>& InOutPositions)
{
	const int32 NumVertices = Lod.NumVertices;
	if (Lod.UV0.Num() != NumVertices || InOutPositions.Num() != NumVertices || Rects.IsEmpty() || Cm <= 0.f)
	{
		return 0;
	}
	// the islands, as MarkUvIslands has them
	TArray<int32> Parent;
	Parent.SetNumUninitialized(NumVertices);
	for (int32 V = 0; V < NumVertices; ++V)
	{
		Parent[V] = V;
	}
	auto Find = [&Parent](int32 V)
	{
		while (Parent[V] != V)
		{
			Parent[V] = Parent[Parent[V]];
			V = Parent[V];
		}
		return V;
	};
	TBitArray<> Used(false, NumVertices);
	for (int32 I = 0; I + 2 < Lod.Triangles.Num(); I += 3)
	{
		Parent[Find(Lod.Triangles[I])] = Find(Lod.Triangles[I + 1]);
		Parent[Find(Lod.Triangles[I + 1])] = Find(Lod.Triangles[I + 2]);
		Used[Lod.Triangles[I]] = true;
		Used[Lod.Triangles[I + 1]] = true;
		Used[Lod.Triangles[I + 2]] = true;
	}
	TArray<FVector2f> Low, High;
	Low.Init(FVector2f(FLT_MAX, FLT_MAX), NumVertices);
	High.Init(FVector2f(-FLT_MAX, -FLT_MAX), NumVertices);
	for (int32 V = 0; V < NumVertices; ++V)
	{
		if (Used[V])
		{
			const int32 Root = Find(V);
			Low[Root] = FVector2f::Min(Low[Root], Lod.UV0[V]);
			High[Root] = FVector2f::Max(High[Root], Lod.UV0[V]);
		}
	}
	auto IsHidden = [&](int32 V)
	{
		const int32 Root = Find(V);
		const FVector2f Centre = (Low[Root] + High[Root]) * 0.5f;
		return Rects.ContainsByPredicate([&Centre](const FVector4f& Rect) { return Centre.X >= Rect.X && Centre.Y >= Rect.Y && Centre.X <= Rect.Z && Centre.Y <= Rect.W; });
	};
	// (sewn: at the same place to a third of a millimetre, the button band lies half a one over the piece; the hidden piece's direction is that of its vertices within NearCm; a third
	// piece's vertex on the seam itself holds the edge for TaperCm)
	constexpr float SewnCm = 0.03f, OnSeamCm = 0.05f, NearCm = 0.7f, TaperCm = 2.f;
	TMap<FIntVector, TArray<int32>> Cells;
	auto CellOf = [](const FVector3f& P) { return FIntVector(FMath::FloorToInt32(P.X / NearCm), FMath::FloorToInt32(P.Y / NearCm), FMath::FloorToInt32(P.Z / NearCm)); };
	TBitArray<> Hidden(false, NumVertices);
	FBox3f Box(ForceInit);
	for (int32 V = 0; V < NumVertices; ++V)
	{
		if (Used[V] && IsHidden(V))
		{
			Hidden[V] = true;
			Cells.FindOrAdd(CellOf(InOutPositions[V])).Add(V);
			Box += InOutPositions[V];
		}
	}
	if (Cells.IsEmpty())
	{
		return 0;
	}
	Box = Box.ExpandBy(SewnCm);
	struct FSewn
	{
		int32 Vertex, Island;
		FVector3f Way;
	};
	TArray<FSewn> Sewn;
	TMap<int32, int32> Seams;
	for (int32 V = 0; V < NumVertices; ++V)
	{
		const FVector3f& At = InOutPositions[V];
		if (!Used[V] || Hidden[V] || !Box.IsInside(At))
		{
			continue;
		}
		float Nearest = SewnCm * SewnCm;
		bool bSewn = false;
		FVector3f Sum = FVector3f::ZeroVector;
		int32 Count = 0;
		const FIntVector Cell = CellOf(At);
		for (int32 Step = 0; Step < 27; ++Step)
		{
			if (const TArray<int32>* There = Cells.Find(Cell + FIntVector(Step % 3 - 1, (Step / 3) % 3 - 1, Step / 9 - 1)))
			{
				for (const int32 H : *There)
				{
					const float Squared = FVector3f::DistSquared(InOutPositions[H], At);
					bSewn |= Squared < Nearest;
					if (Squared < NearCm * NearCm)
					{
						Sum += InOutPositions[H];
						++Count;
					}
				}
			}
		}
		if (bSewn)
		{
			Sewn.Add({ V, Find(V), Sum / float(Count) - At });
			++Seams.FindOrAdd(Find(V));
		}
	}
	int32 Longest = INDEX_NONE, Most = 0;
	for (const TPair<int32, int32>& Seam : Seams)
	{
		if (Seam.Value > Most || (Seam.Value == Most && Seam.Key < Longest))
		{
			Longest = Seam.Key;
			Most = Seam.Value;
		}
	}
	TArray<int32> Thirds;
	for (const FSewn& Other : Sewn)
	{
		if (Other.Island != Longest && Sewn.ContainsByPredicate([&](const FSewn& One) { return One.Island == Longest
			&& FVector3f::DistSquared(InOutPositions[One.Vertex], InOutPositions[Other.Vertex]) < OnSeamCm * OnSeamCm; }))
		{
			Thirds.Add(Other.Vertex);
		}
	}
	TArray<TPair<int32, FVector3f>> Moves;
	for (const FSewn& One : Sewn)
	{
		const float Size = One.Way.Size();
		if (One.Island != Longest || Size < 0.05f)
		{
			continue;
		}
		float Third = TNumericLimits<float>::Max();
		for (const int32 Other : Thirds)
		{
			Third = FMath::Min(Third, FVector3f::Dist(InOutPositions[Other], InOutPositions[One.Vertex]));
		}
		const float Share = FMath::Clamp(Third / TaperCm - 0.25f, 0.f, 1.f);
		if (Share > 0.f)
		{
			Moves.Emplace(One.Vertex, One.Way * (Cm * Share / Size));
		}
	}
	for (const TPair<int32, FVector3f>& Move : Moves)
	{
		InOutPositions[Move.Key] += Move.Value;
	}
	return Moves.Num();
}

FVector3f MwhOutfitFit::FHungPiece::Place(float Distance, float Across, float Front) const
{
	if (Stations.Num() < 2)
	{
		return Root;
	}
	// (behind the eyelet: brought to it, flat on its surface)
	const float S = FMath::Clamp(Distance, 0.f, Stations.Last());
	int32 At = 0;
	while (At + 2 < Stations.Num() && S > Stations[At + 1])
	{
		++At;
	}
	const float T = FMath::Clamp((S - Stations[At]) / FMath::Max(Stations[At + 1] - Stations[At], 1e-4f), 0.f, 1.f);
	const FVector3f Facing = FMath::Lerp(Fronts[At], Fronts[At + 1], T).GetSafeNormal();
	return FMath::Lerp(Places[At], Places[At + 1], T) + Side * Across + Facing * Front;
}

float MwhOutfitFit::FHungPiece::DistanceTo(const FVector3f& P) const
{
	float BestSq = FLT_MAX;
	for (int32 K = 0; K + 1 < Places.Num(); ++K)
	{
		BestSq = FMath::Min(BestSq, float(FMath::PointDistToSegmentSquared(FVector(P), FVector(Places[K]), FVector(Places[K + 1]))));
	}
	return FMath::Sqrt(BestSq);
}

int32 MwhOutfitFit::HangUvIslands(const FTopology::FLod& Lod, TConstArrayView<FVector4f> Rects, float ClearanceCm, TArray<FHungPiece>& Pieces,
	TArray<FVector3f>& Positions, TArray<TArray<int32>>& OutVertices)
{
	OutVertices.Reset();
	OutVertices.SetNum(Pieces.Num());
	const int32 Num = Lod.NumVertices;
	if (Lod.UV0.Num() != Num || Positions.Num() != Num || Rects.IsEmpty())
	{
		return 0;
	}
	// the islands, as MarkUvIslands finds them
	TArray<int32> Parent;
	Parent.SetNumUninitialized(Num);
	for (int32 V = 0; V < Num; ++V)
	{
		Parent[V] = V;
	}
	auto Find = [&Parent](int32 V)
	{
		while (Parent[V] != V)
		{
			Parent[V] = Parent[Parent[V]];
			V = Parent[V];
		}
		return V;
	};
	TArray<uint8> Used;
	Used.Init(0, Num);
	for (int32 I = 0; I + 2 < Lod.Triangles.Num(); I += 3)
	{
		Parent[Find(Lod.Triangles[I])] = Find(Lod.Triangles[I + 1]);
		Parent[Find(Lod.Triangles[I + 1])] = Find(Lod.Triangles[I + 2]);
		Used[Lod.Triangles[I]] = Used[Lod.Triangles[I + 1]] = Used[Lod.Triangles[I + 2]] = 1;
	}
	TArray<FVector2f> Low, High;
	Low.Init(FVector2f(FLT_MAX, FLT_MAX), Num);
	High.Init(FVector2f(-FLT_MAX, -FLT_MAX), Num);
	for (int32 V = 0; V < Num; ++V)
	{
		if (Used[V])
		{
			const int32 Root = Find(V);
			Low[Root] = FVector2f::Min(Low[Root], Lod.UV0[V]);
			High[Root] = FVector2f::Max(High[Root], Lod.UV0[V]);
		}
	}
	TMap<int32, TArray<int32>> Islands;
	TArray<uint8> InIsland;
	InIsland.Init(0, Num);
	for (int32 V = 0; V < Num; ++V)
	{
		if (!Used[V])
		{
			continue;
		}
		const int32 Root = Find(V);
		const FVector2f Centre = (Low[Root] + High[Root]) * 0.5f;
		for (const FVector4f& Rect : Rects)
		{
			if (Centre.X >= Rect.X && Centre.Y >= Rect.Y && Centre.X <= Rect.Z && Centre.Y <= Rect.W)
			{
				Islands.FindOrAdd(Root).Add(V);
				InIsland[V] = 1;
				break;
			}
		}
	}
	const bool bMake = Pieces.IsEmpty();
	const FVector3f Down(0.f, 0.f, -1.f);
	int32 Moved = 0;
	for (const TPair<int32, TArray<int32>>& Island : Islands)
	{
		const TArray<int32>& Vertices = Island.Value;
		if (Vertices.Num() < 3)
		{
			continue;
		}
		FVector3f Middle = FVector3f::ZeroVector;
		for (const int32 V : Vertices)
		{
			Middle += Positions[V];
		}
		Middle /= float(Vertices.Num());
		if (!bMake)
		{
			// (another LOD of the pieces made from LOD 0: the one whose line is nearest)
			int32 Best = INDEX_NONE;
			float BestSq = 4.f;
			for (int32 P = 0; P < Pieces.Num(); ++P)
			{
				const FVector3f Local = Middle - Pieces[P].Root;
				const float Sq = (Local - Pieces[P].Axis * FVector3f::DotProduct(Local, Pieces[P].Axis)).SizeSquared();
				if (Sq < BestSq)
				{
					BestSq = Sq;
					Best = P;
				}
			}
			if (Best != INDEX_NONE)
			{
				for (const int32 V : Vertices)
				{
					Positions[V] = Pieces[Best].Place(Positions[V]);
				}
				OutVertices[Best].Append(Vertices);
				Moved += Vertices.Num();
			}
			continue;
		}
		// its two ends: the points farthest from its middle, and from those; each end's middle is that of the points within 3 mm of it along the piece
		auto Farthest = [&](const FVector3f& From)
		{
			int32 Best = Vertices[0];
			for (const int32 V : Vertices)
			{
				Best = FVector3f::DistSquared(Positions[V], From) > FVector3f::DistSquared(Positions[Best], From) ? V : Best;
			}
			return Positions[Best];
		};
		FVector3f EndA = Farthest(Middle);
		FVector3f EndB = Farthest(EndA);
		// (the end it hangs from: the one nearer the rest of the garment, the collar's eyelet)
		auto Nearest = [&](const FVector3f& P)
		{
			float Best = FLT_MAX;
			for (int32 V = 0; V < Num; ++V)
			{
				if (Used[V] && !InIsland[V])
				{
					Best = FMath::Min(Best, FVector3f::DistSquared(Positions[V], P));
				}
			}
			return Best;
		};
		if (Nearest(EndB) < Nearest(EndA))
		{
			Swap(EndA, EndB);
		}
		const FVector3f Rough = (EndB - EndA).GetSafeNormal();
		if (Rough.IsNearlyZero() || FVector3f::DotProduct(Rough, Down) > 0.866f)
		{
			continue;
		}
		auto EndMiddle = [&](const FVector3f& End, const FVector3f& Inward)
		{
			FVector3f Sum = FVector3f::ZeroVector;
			int32 Count = 0;
			for (const int32 V : Vertices)
			{
				if (FVector3f::DotProduct(Positions[V] - End, Inward) < 0.3f)
				{
					Sum += Positions[V];
					++Count;
				}
			}
			return Count > 0 ? Sum / float(Count) : End;
		};
		FHungPiece Piece;
		Piece.Root = EndMiddle(EndA, Rough);
		Piece.Axis = (EndMiddle(EndB, -Rough) - Piece.Root).GetSafeNormal();
		// the plane it hangs in: the way it stands and down; across it, Side; Up: from the piece as cut, what faces the front once it hangs
		FVector3f Out(Piece.Axis.X, Piece.Axis.Y, 0.f);
		Out = Out.IsNearlyZero() ? FVector3f(0.f, 1.f, 0.f) : Out.GetSafeNormal();
		Piece.Side = FVector3f::CrossProduct(Out, FVector3f::ZAxisVector).GetSafeNormal();
		auto FacingOf = [&](const FVector3f& Along)
		{
			// (the front of a stretch that runs along Along: out for one that hangs, up for one that stands out)
			return (Out * FVector3f::DotProduct(Along, Down) - Down * FVector3f::DotProduct(Along, Out)).GetSafeNormal();
		};
		Piece.Up = FacingOf(Piece.Axis);
		float Farthest01 = 0.f;
		for (const int32 V : Vertices)
		{
			const FVector3f Local = Positions[V] - Piece.Root;
			const float S = FVector3f::DotProduct(Local, Piece.Axis);
			Farthest01 = FMath::Max(Farthest01, S);
			Piece.Radius = FMath::Max(Piece.Radius, FMath::Abs(FVector3f::DotProduct(Local, Piece.Up)));
		}
		Piece.Radius = FMath::Clamp(Piece.Radius, 0.05f, 1.f);
		// the garment's surface on a line: a ray from well outside back towards it (Moller-Trumbore, either side), against the other triangles in reach
		constexpr float From = 60.f;
		const float Beside = Piece.Radius + 0.05f;
		const float Reach = Farthest01 + 2.f;
		TArray<int32> Candidates;
		for (int32 I = 0; I + 2 < Lod.Triangles.Num(); I += 3)
		{
			float SideLow = FLT_MAX, SideHigh = -FLT_MAX, DownLow = FLT_MAX, DownHigh = -FLT_MAX;
			bool bOther = true;
			for (int32 K = 0; K < 3; ++K)
			{
				const int32 V = Lod.Triangles[I + K];
				bOther &= InIsland[V] == 0;
				const FVector3f Local = Positions[V] - Piece.Root;
				const float X = FVector3f::DotProduct(Local, Piece.Side), D = FVector3f::DotProduct(Local, Down);
				SideLow = FMath::Min(SideLow, X);
				SideHigh = FMath::Max(SideHigh, X);
				DownLow = FMath::Min(DownLow, D);
				DownHigh = FMath::Max(DownHigh, D);
			}
			if (bOther && SideHigh >= -Beside && SideLow <= Beside && DownHigh >= -2.f && DownLow <= Reach)
			{
				Candidates.Add(I);
			}
		}
		auto Hit = [&](const FVector3f& Origin, const FVector3f& Direction, int32& OutTriangle, FVector3f& OutBary)
		{
			float First = FLT_MAX;
			for (const int32 I : Candidates)
			{
				const FVector3f& A = Positions[Lod.Triangles[I]];
				const FVector3f E1 = Positions[Lod.Triangles[I + 1]] - A, E2 = Positions[Lod.Triangles[I + 2]] - A;
				const FVector3f Pv = FVector3f::CrossProduct(Direction, E2);
				const float Det = FVector3f::DotProduct(E1, Pv);
				if (FMath::Abs(Det) < 1e-8f)
				{
					continue;
				}
				const FVector3f Tv = Origin - A;
				const float U = FVector3f::DotProduct(Tv, Pv) / Det;
				const FVector3f Qv = FVector3f::CrossProduct(Tv, E1);
				const float V = FVector3f::DotProduct(Direction, Qv) / Det;
				const float T = FVector3f::DotProduct(E2, Qv) / Det;
				if (U >= 0.f && V >= 0.f && U + V <= 1.f && T > 0.f && T < First)
				{
					First = T;
					OutTriangle = I;
					OutBary = FVector3f(1.f - U - V, U, V);
				}
			}
			return First;
		};
		// the eyelet: where the piece comes out of the garment, on its own line (looked for from the piece's middle back: what stands in front of the piece is no eyelet)
		int32 Triangle = INDEX_NONE;
		FVector3f Bary;
		FVector3f Normal = Piece.Axis;
		const float FromMiddle = 0.6f * Farthest01;
		const float Back = Hit(Piece.Root + Piece.Axis * FromMiddle, -Piece.Axis, Triangle, Bary);
		if (Back < FromMiddle + 1.5f && Triangle != INDEX_NONE)
		{
			Piece.Start = FromMiddle - Back;
			const FVector3f& A = Positions[Lod.Triangles[Triangle]];
			Normal = FVector3f::CrossProduct(Positions[Lod.Triangles[Triangle + 2]] - A, Positions[Lod.Triangles[Triangle + 1]] - A).GetSafeNormal();
			Normal *= FVector3f::DotProduct(Normal, Piece.Axis) < 0.f ? -1.f : 1.f;
		}
		// (in the plane the piece hangs in; the end lies flat on the eyelet)
		Normal = (Normal - Piece.Side * FVector3f::DotProduct(Normal, Piece.Side)).GetSafeNormal();
		if (Normal.IsNearlyZero() || FVector3f::DotProduct(Normal, Out) < 0.3f)
		{
			Normal = Out;
		}
		const FVector3f Eyelet = Piece.Root + Piece.Axis * Piece.Start;
		Piece.Length = Farthest01 - Piece.Start;
		if (Piece.Length < 1.f)
		{
			continue;
		}
		// how far out the cloth stands under the eyelet, each quarter of a centimetre down (the most over the string's width)
		constexpr float Bin = 0.25f;
		TArray<float> Cloth;
		Cloth.Init(-FLT_MAX, FMath::CeilToInt32((Piece.Length + 1.f) / Bin) + 1);
		for (int32 B = 0; B < Cloth.Num(); ++B)
		{
			for (int32 X = -1; X <= 1; ++X)
			{
				int32 Ignored = INDEX_NONE;
				FVector3f IgnoredBary;
				const float T = Hit(Eyelet + Piece.Side * (Piece.Radius * X) + Down * (B * Bin) + Out * From, -Out, Ignored, IgnoredBary);
				Cloth[B] = T < FLT_MAX ? FMath::Max(Cloth[B], From - T) : Cloth[B];
			}
		}
		// one straight stretch from the eyelet to the tip: the cut tube has a ring of vertices half way for one side only, so its other side is drawn straight whatever the
		// path, and a path that bends there took that side into the cloth
		Piece.Stations = { 0.f, Piece.Length };
		// straight down, or leaning out as far as the cloth needs (the middle line keeps the tube's half thickness and the clearance in front of it, growing to that from the
		// eyelet)
		Piece.Places.Add(Eyelet + Normal * 0.04f);
		TArray<FVector3f> Ways;
		for (int32 K = 0; K + 1 < Piece.Stations.Num(); ++K)
		{
			const FVector3f Top = Piece.Places.Last() - Eyelet;
			const float TopDown = FVector3f::DotProduct(Top, Down), TopOut = FVector3f::DotProduct(Top, Out);
			const float Stretch = Piece.Stations[K + 1] - Piece.Stations[K];
			float Slope = 0.f;
			for (int32 Pass = 0; Pass < 3; ++Pass)
			{
				const float Cos = 1.f / FMath::Sqrt(1.f + Slope * Slope);
				float Wanted = 0.f;
				for (int32 B = 0; B < Cloth.Num(); ++B)
				{
					const float Depth = B * Bin - TopDown;
					if (Depth < 0.4f || Depth > Stretch * Cos + 0.5f * Bin || Cloth[B] == -FLT_MAX)
					{
						continue;
					}
					const float Room = (ClearanceCm + Piece.Radius) / Cos * (K == 0 ? FMath::Min(1.f, Depth / FMath::Max(Stretch * Cos, 0.1f)) : 1.f);
					Wanted = FMath::Max(Wanted, (Cloth[B] + Room - TopOut) / Depth);
				}
				Slope = FMath::Min(Wanted, 3.f);
			}
			const FVector3f Way = (Down + Out * Slope).GetSafeNormal();
			Ways.Add(Way);
			Piece.Places.Add(Piece.Places.Last() + Way * Stretch);
		}
		for (int32 K = 0; K < Piece.Stations.Num(); ++K)
		{
			const FVector3f Way = K == 0 ? Normal : K < Ways.Num() ? Ways[K - 1] + Ways[K] : Ways.Last();
			Piece.Fronts.Add(FacingOf(Way.GetSafeNormal()));
		}
		for (int32 Step = 0; Step * FHungPiece::UnderStep < Piece.Length + FHungPiece::UnderStep; ++Step)
		{
			int32 Below = INDEX_NONE;
			FVector3f BelowBary;
			if (Hit(Piece.Place(Step * FHungPiece::UnderStep, 0.f, 0.f) + Out * 2.f, -Out, Below, BelowBary) == FLT_MAX)
			{
				if (Triangle == INDEX_NONE)
				{
					break;
				}
				// (no cloth behind it there: as at the eyelet, or the place above)
				Piece.Under.Add(Piece.Under.IsEmpty() ? FHungPiece::FUnder{ { Lod.Triangles[Triangle], Lod.Triangles[Triangle + 1], Lod.Triangles[Triangle + 2] }, Bary } : FHungPiece::FUnder(Piece.Under.Last()));
				continue;
			}
			Piece.Under.Add({ { Lod.Triangles[Below], Lod.Triangles[Below + 1], Lod.Triangles[Below + 2] }, BelowBary });
		}
		for (const int32 V : Vertices)
		{
			Positions[V] = Piece.Place(Positions[V]);
		}
		Moved += Vertices.Num();
		Pieces.Add(MoveTemp(Piece));
		OutVertices.Add(Vertices);
	}
	return Moved;
}

void MwhOutfitFit::HangParticles(TConstArrayView<FVector3f> Lod0Before, TConstArrayView<FHungPiece> Pieces, TConstArrayView<TArray<int32>> PieceVertices,
	TConstArrayView<uint32> Triangles, TArray<FVector3f>& Particles, TArray<FRibbon>& OutRibbons, TArray<uint32>& OutTriangles, TArray<int32>& OutMoved, TArray<float>& OutReach)
{
	OutRibbons.Reset();
	OutTriangles.Reset();
	OutMoved.Reset();
	OutReach.Reset();
	if (Pieces.IsEmpty() || Pieces.Num() != PieceVertices.Num() || Triangles.Num() < 3)
	{
		return;
	}
	// the simulation mesh's pieces: particles joined by its triangles
	TArray<int32> Parent;
	Parent.SetNumUninitialized(Particles.Num());
	for (int32 P = 0; P < Particles.Num(); ++P)
	{
		Parent[P] = P;
	}
	auto Find = [&Parent](int32 A)
	{
		while (Parent[A] != A)
		{
			Parent[A] = Parent[Parent[A]];
			A = Parent[A];
		}
		return A;
	};
	TBitArray<> InMesh(false, Particles.Num());
	for (int32 T = 0; T + 2 < Triangles.Num(); T += 3)
	{
		const int32 A = int32(Triangles[T]), B = int32(Triangles[T + 1]), C = int32(Triangles[T + 2]);
		if (Parent.IsValidIndex(A) && Parent.IsValidIndex(B) && Parent.IsValidIndex(C))
		{
			Parent[Find(B)] = Find(A);
			Parent[Find(C)] = Find(A);
			InMesh[A] = true;
			InMesh[B] = true;
			InMesh[C] = true;
		}
	}
	TMap<int32, TArray<int32>> SimPieces;
	for (int32 P = 0; P < Particles.Num(); ++P)
	{
		if (InMesh[P])
		{
			SimPieces.FindOrAdd(Find(P)).Add(P);
		}
	}
	TArray<int32> Roots;
	SimPieces.GetKeys(Roots);
	Roots.Sort();
	// a hung piece's simulation piece: the one most of whose particles lie within a centimetre of the piece's vertices as cut (the most of them)
	TSet<int32> Taken;
	for (int32 Index = 0; Index < Pieces.Num(); ++Index)
	{
		const FHungPiece& Piece = Pieces[Index];
		int32 Root = INDEX_NONE, Most = 0;
		for (const int32 Candidate : Roots)
		{
			const TArray<int32>& Members = SimPieces[Candidate];
			int32 Near = 0;
			for (const int32 P : Members)
			{
				for (const int32 V : PieceVertices[Index])
				{
					if (FVector3f::DistSquared(Lod0Before[V], Particles[P]) < 1.f)
					{
						++Near;
						break;
					}
				}
			}
			if (Near * 2 >= Members.Num() && Near > Most && !Taken.Contains(Candidate))
			{
				Most = Near;
				Root = Candidate;
			}
		}
		if (Root == INDEX_NONE || SimPieces[Root].Num() < 5)
		{
			continue;
		}
		Taken.Add(Root);
		const TArray<int32>& Members = SimPieces[Root];
		FRibbon& Ribbon = OutRibbons.AddDefaulted_GetRef();
		Ribbon.Piece = Index;
		const int32 NumLevels = Members.Num() / 2;
		constexpr float HalfWidth = 1.2f;
		Ribbon.Half = HalfWidth;
		for (int32 Level = 0; Level < NumLevels; ++Level)
		{
			const float S = Piece.Length * float(Level) / float(NumLevels - 1);
			const int32 A = Members[2 * Level], B = Members[2 * Level + 1];
			Particles[A] = Piece.Place(S, -HalfWidth, 0.f);
			Particles[B] = Piece.Place(S, HalfWidth, 0.f);
			OutMoved.Append({ A, B });
			OutReach.Append({ S, S });
			Ribbon.Levels.Add(S);
			Ribbon.Left.Add(A);
			Ribbon.Right.Add(B);
		}
		if (Members.Num() % 2 == 1)
		{
			Ribbon.Odd = Members.Last();
			Particles[Ribbon.Odd] = Piece.Place(0.f, 0.f, 0.f);
			OutMoved.Add(Ribbon.Odd);
			OutReach.Add(0.f);
		}
	}
	if (OutRibbons.IsEmpty())
	{
		return;
	}
	for (int32 T = 0; T + 2 < Triangles.Num(); T += 3)
	{
		if (!Parent.IsValidIndex(int32(Triangles[T])) || !Taken.Contains(Find(int32(Triangles[T]))))
		{
			OutTriangles.Append({ Triangles[T], Triangles[T + 1], Triangles[T + 2] });
		}
	}
	for (const FRibbon& Ribbon : OutRibbons)
	{
		// (faced as the engine reads a triangle, (C - A) x (B - A): the front of the string)
		auto AddTriangle = [&](int32 A, int32 B, int32 C, float S)
		{
			const FHungPiece& Piece = Pieces[Ribbon.Piece];
			const FVector3f Front = Piece.Place(FMath::Max(S, 0.5f * Piece.Stations[1]), 0.f, 1.f) - Piece.Place(FMath::Max(S, 0.5f * Piece.Stations[1]), 0.f, 0.f);
			const FVector3f Normal = FVector3f::CrossProduct(Particles[C] - Particles[A], Particles[B] - Particles[A]);
			const bool bFlip = FVector3f::DotProduct(Normal, Front) < 0.f;
			OutTriangles.Append({ uint32(A), uint32(bFlip ? C : B), uint32(bFlip ? B : C) });
		};
		for (int32 Level = 0; Level + 1 < Ribbon.Levels.Num(); ++Level)
		{
			const float S = 0.5f * (Ribbon.Levels[Level] + Ribbon.Levels[Level + 1]);
			const int32 A = Ribbon.Left[Level], B = Ribbon.Right[Level], C = Ribbon.Left[Level + 1], D = Ribbon.Right[Level + 1];
			if (Level == 0 && Ribbon.Odd != INDEX_NONE)
			{
				AddTriangle(A, Ribbon.Odd, C, S);
				AddTriangle(Ribbon.Odd, D, C, S);
				AddTriangle(Ribbon.Odd, B, D, S);
				continue;
			}
			AddTriangle(A, B, C, S);
			AddTriangle(B, D, C, S);
		}
	}
}

namespace
{
	/** Where a point is on a simulation triangle as the cloth's shader places it, X = the sum of bary * (corner + the corner's normal * distance): (bary, distance), by Newton's
	 *  steps; OutError: how far from X the found place is (cm) */
	FVector4f PlaceOnTriangle(const FVector3f& A, const FVector3f& B, const FVector3f& C, const FVector3f& NA, const FVector3f& NB, const FVector3f& NC, const FVector3f& X, float* OutError = nullptr)
	{
		float U = 0.f, W = 0.f, D = 0.f, ErrorSq = FLT_MAX;
		for (int32 Step = 0; Step < 12; ++Step)
		{
			const FVector3f N = NA + (NB - NA) * U + (NC - NA) * W;
			const FVector3f F = A + (B - A) * U + (C - A) * W + N * D - X;
			ErrorSq = F.SizeSquared();
			if (ErrorSq < 1e-10f)
			{
				break;
			}
			const FVector3f Ju = (B - A) + (NB - NA) * D, Jw = (C - A) + (NC - NA) * D;
			const FVector3f Cross = FVector3f::CrossProduct(Jw, N);
			const float Det = FVector3f::DotProduct(Ju, Cross);
			if (FMath::Abs(Det) < 1e-10f)
			{
				ErrorSq = FLT_MAX;
				break;
			}
			U -= FVector3f::DotProduct(F, Cross) / Det;
			W -= FVector3f::DotProduct(Ju, FVector3f::CrossProduct(F, N)) / Det;
			D -= FVector3f::DotProduct(Ju, FVector3f::CrossProduct(Jw, F)) / Det;
		}
		if (OutError)
		{
			*OutError = ErrorSq < FLT_MAX ? FMath::Sqrt(ErrorSq) : FLT_MAX;
		}
		return FVector4f(1.f - U - W, U, W, D);
	}

	/** The entry of a direction at a place (the shader takes the way from the vertex's place to this one, and makes it a unit long): a small step that way, by the place's own
	 *  derivatives */
	FVector4f PlaceBeside(const FVector3f& A, const FVector3f& B, const FVector3f& C, const FVector3f& NA, const FVector3f& NB, const FVector3f& NC, const FVector4f& Place, const FVector3f& Direction)
	{
		constexpr float Step = 0.1f;
		const float D = Place.W;
		const FVector3f N = NA * Place.X + NB * Place.Y + NC * Place.Z;
		const FVector3f Ju = (B - A) + (NB - NA) * D, Jw = (C - A) + (NC - NA) * D;
		const FVector3f Cross = FVector3f::CrossProduct(Jw, N);
		const float Det = FVector3f::DotProduct(Ju, Cross);
		if (FMath::Abs(Det) < 1e-8f)
		{
			return Place + FVector4f(0.f, 0.f, 0.f, Step);
		}
		const FVector3f F = Direction * Step;
		const float U = FVector3f::DotProduct(F, Cross) / Det;
		const float W = FVector3f::DotProduct(Ju, FVector3f::CrossProduct(F, N)) / Det;
		return Place + FVector4f(-U - W, U, W, FVector3f::DotProduct(Ju, FVector3f::CrossProduct(Jw, F)) / Det);
	}
}

void MwhOutfitFit::ParticleNormals(TConstArrayView<uint32> Triangles, TConstArrayView<FVector3f> Particles, TArray<FVector3f>& Out)
{
	Out.SetNumUninitialized(Particles.Num());
	ParticleNormalsInto(Triangles, Particles, Out);
}

void MwhOutfitFit::ParticleNormalsInto(TConstArrayView<uint32> Triangles, TConstArrayView<FVector3f> Particles, TArrayView<FVector3f> Out)
{
	check(Out.Num() == Particles.Num());
	for (FVector3f& N : Out)
	{
		N = FVector3f::ZeroVector;
	}
	for (int32 T = 0; T + 2 < Triangles.Num(); T += 3)
	{
		const int32 A = int32(Triangles[T]), B = int32(Triangles[T + 1]), C = int32(Triangles[T + 2]);
		if (Particles.IsValidIndex(A) && Particles.IsValidIndex(B) && Particles.IsValidIndex(C))
		{
			const FVector3f N = FVector3f::CrossProduct(Particles[B] - Particles[A], Particles[C] - Particles[A]).GetSafeNormal();
			Out[A] += N;
			Out[B] += N;
			Out[C] += N;
		}
	}
	for (FVector3f& N : Out)
	{
		N = N.GetSafeNormal();
	}
}


TSharedPtr<MwhOutfitFit::FPleats> MwhOutfitFit::MakePleats(TConstArrayView<uint16> Folds, const FVector3f& Rule, TConstArrayView<uint16> Ring, int32 NumParticles)
{
	const int32 Num = Folds.Num() / 5;
	int32 PerRow = 0;
	while (PerRow < Num && Folds[5 * PerRow + 1] != Folds[0])
	{
		++PerRow;
	}
	++PerRow;
	auto Named = [NumParticles](uint16 Particle) { return int32(Particle) < NumParticles; };
	if (Num == 0 || PerRow < 3 || Num % PerRow != 0 || Num / PerRow < 2 || Ring.IsEmpty() || Ring.Num() % 3 != 0 || Rule.X <= 1.f || !Algo::AllOf(Folds, Named) || !Algo::AllOf(Ring, Named))
	{
		return nullptr;
	}
	TSharedRef<FPleats> Out = MakeShared<FPleats>();
	Out->FaceOverUnder = Rule.X;
	Out->ShutCm = Rule.Y;
	Out->OpenCm = FMath::Max(Rule.Z, Rule.Y);
	Out->PerRow = PerRow;
	Out->NumParticles = NumParticles;
	Out->Folds = TArray<uint16>(Folds.GetData(), Folds.Num());
	Out->Ring.Reserve(Ring.Num());
	for (const uint16 Particle : Ring)
	{
		Out->Ring.Add(Particle);
	}
	return Out;
}

void MwhOutfitFit::MeasurePleats(FPleats& Pleats, TConstArrayView<FVector3f> Particles)
{
	float Sum = 0.f;
	for (int32 K = 0; K < Pleats.PerRow; ++K)
	{
		Sum += FVector3f::Dist(Particles[Pleats.Folds[5 * K]], Particles[Pleats.Folds[5 * K + 1]]);
	}
	Pleats.UnderCm = 0.5f * Sum / FMath::Max(Pleats.PerRow, 1);
}

int32 MwhOutfitFit::UnrollPleats(const FPleats& Pleats, const FVector3f& Up, float ThighDegrees, float Lean, TConstArrayView<FVector4f> Thighs, TArrayView<FVector3f> Particles)
{
	const int32 Per = Pleats.PerRow, Num = Pleats.Folds.Num() / 5, Rows = Per > 0 ? Num / Per : 0;
	// (the parts down to this row hang from rows that may hardly move: they step out over the hip, they never roll)
	constexpr int32 HeldRows = 3;
	if (Rows < HeldRows + 2)
	{
		return 0;
	}
	auto Edge = [&](int32 Row, int32 K) -> FVector3f& { return Particles[Pleats.Folds[5 * (Row * Per + (K + Per) % Per)]]; };
	auto Rise = [](float Value, float From, float To)
	{
		const float T = FMath::Clamp((Value - From) / (To - From), 0.f, 1.f);
		return T * T * (3.f - 2.f * T);
	};
	FVector3f Middle = FVector3f::ZeroVector, Area = FVector3f::ZeroVector;
	for (int32 K = 0; K < Per; ++K)
	{
		Middle += Edge(0, K) / float(Per);
	}
	for (int32 K = 0; K < Per; ++K)
	{
		Area += FVector3f::CrossProduct(Edge(0, K) - Middle, Edge(0, K + 1) - Middle);
	}
	// (bent forward the cloth behind lies level on the seat: only while the hips are upright, as in HangPleats)
	const float Upright = Rise(FVector3f::DotProduct(Area.GetSafeNormal(), Up), 0.5f, 0.85f);
	if (Upright <= 0.f)
	{
		return 0;
	}
	// Each part of a column (from the row over it) as its direction: out from the hips, down, along the ring; and how far that is to be believed
	struct FPart
	{
		FVector3f Own, Turned;
		float Length, Trust;
	};
	// (wide bands, so that nothing jumps from one frame to the next as a hem goes over)
	const float OutFrom = FMath::Max(80.f, ThighDegrees + 45.f), OutOver = 60.f;
	const float LeanFrom = FMath::Max(45.f, ThighDegrees + 12.f), LeanMore = 18.f;
	Lean = Upright * FMath::Clamp(Lean, 0.f, 1.f);
	TArray<FPart, TInlineAllocator<512>> Parts;
	TArray<FVector3f, TInlineAllocator<64>> Outward;
	Parts.SetNumUninitialized((Rows - 1) * Per);
	Outward.SetNumUninitialized(Per);
	bool bAllGood = true;
	for (int32 K = 0; K < Per; ++K)
	{
		const FVector3f Out = FVector3f::CrossProduct(Edge(1, K + 2) - Edge(1, K - 2), Up).GetSafeNormal(), Along = FVector3f::CrossProduct(Up, Out);
		Outward[K] = Out;
		float Over = 1.f;
		for (int32 Row = 1; Row < Rows; ++Row)
		{
			const FVector3f Step = Edge(Row, K) - Edge(Row - 1, K);
			FPart& Part = Parts[(Row - 1) * Per + K];
			Part.Length = FMath::Max(Step.Size(), 1e-4f);
			Part.Own = FVector3f(FVector3f::DotProduct(Step, Out), -FVector3f::DotProduct(Step, Up), FVector3f::DotProduct(Step, Along)) / Part.Length;
			float Trust = 1.f;
			if (Row > HeldRows)
			{
				const float Angle = FMath::RadiansToDegrees(FMath::Atan2(Part.Own.X, Part.Own.Y));
				Trust = (1.f - (Angle > 0.f ? Rise(Angle, OutFrom, OutFrom + OutOver) : Rise(-Angle, 40.f, 90.f))) * (1.f - Rise(FMath::Abs(Part.Own.Z), 0.6f, 0.98f));
				// (what hangs from a rolled part points anywhere: the trust comes back over two rows)
				Trust = FMath::Min(Trust, Over + 0.5f);
				if (Angle > LeanFrom && Lean > 0.f)
				{
					const float Less = Lean * (Angle - LeanFrom - LeanMore * (1.f - FMath::Exp((LeanFrom - Angle) / LeanMore)));
					const float Wide = FMath::Sqrt(FMath::Square(Part.Own.X) + FMath::Square(Part.Own.Y));
					FMath::SinCos(&Part.Own.X, &Part.Own.Y, FMath::DegreesToRadians(Angle - Less));
					Part.Own.X *= Wide;
					Part.Own.Y *= Wide;
					bAllGood = false;
				}
			}
			Over = Trust;
			Part.Trust = 1.f - Upright * (1.f - Trust);
			bAllGood &= Part.Trust >= 1.f;
		}
	}
	if (bAllGood)
	{
		return 0;
	}
	TArray<float, TInlineAllocator<64>> Round;
	Round.SetNumUninitialized(Per);
	TArray<FVector3f, TInlineAllocator<512>> Before;
	Before.SetNumUninitialized(Parts.Num());
	int32 Rolled = 0;
	for (int32 Row = 0; Row < Rows - 1; ++Row)
	{
		// (its neighbours round the ring lose some of theirs: no step between two pleats)
		FPart* Here = &Parts[Row * Per];
		for (int32 K = 0; K < Per; ++K)
		{
			Round[K] = FMath::Min(Here[K].Trust, 0.5f * Here[K].Trust + 0.25f * (Here[(K + 1) % Per].Trust + Here[(K + Per - 1) % Per].Trust));
		}
		float Lengths = 0.f, Sum = 0.f;
		for (int32 K = 0; K < Per; ++K)
		{
			Here[K].Trust = Round[K];
			Here[K].Turned = Here[K].Own * Round[K] + FVector3f(0.3f, 0.95f, 0.f) * (1.f - Round[K]);
			Rolled += Round[K] < 0.5f ? 1 : 0;
			Lengths += Here[K].Length * (Round[K] + 0.01f);
			Sum += Round[K] + 0.01f;
		}
		const float Usual = Lengths / Sum;
		for (int32 K = 0; K < Per; ++K)
		{
			Here[K].Length = FMath::Lerp(FMath::Clamp(Here[K].Length, 0.85f * Usual, 1.15f * Usual), Here[K].Length, Round[K]);
		}
	}
	constexpr int32 Sweeps = 16;
	for (int32 Sweep = 0; Sweep < Sweeps; ++Sweep)
	{
		for (int32 At = 0; At < Parts.Num(); ++At)
		{
			Before[At] = Parts[At].Turned;
		}
		for (int32 At = 0; At < Parts.Num(); ++At)
		{
			FPart& Part = Parts[At];
			if (Part.Trust >= 1.f)
			{
				continue;
			}
			const int32 Row = At / Per, K = At % Per;
			FVector3f Near = Before[Row * Per + (K + 1) % Per] + Before[Row * Per + (K + Per - 1) % Per];
			Near += Row > 0 ? Before[At - Per] : FVector3f::ZeroVector;
			Near += Row + 2 < Rows ? 0.5f * Before[At + Per] : FVector3f::ZeroVector;
			Near.Z *= 0.5f;
			Part.Turned = (Part.Own * Part.Trust + Near.GetSafeNormal() * (1.f - Part.Trust)).GetSafeNormal();
		}
	}
	for (int32 K = 0; K < Per; ++K)
	{
		const FVector3f Along = FVector3f::CrossProduct(Up, Outward[K]);
		FVector3f Moved = FVector3f::ZeroVector, Was = Edge(0, K);
		for (int32 Row = 1; Row < Rows; ++Row)
		{
			const FPart& Part = Parts[(Row - 1) * Per + K];
			FVector3f& Place = Edge(Row, K);
			const FVector3f Step = Place - Was;
			Was = Place;
			// (a part that keeps its own direction comes out as it went in)
			Moved += (Outward[K] * Part.Turned.X - Up * Part.Turned.Y + Along * Part.Turned.Z) * Part.Length - Step;
			if (Row > HeldRows && Moved.SizeSquared() > 1.e-6f)
			{
				// (what hangs from a part that lies on a thigh goes out with it)
				constexpr float RoomCm = 5.f;
				for (int32 Thigh = 0; Thigh + 1 < Thighs.Num(); Thigh += 2)
				{
					FVector3f Way;
					const float Solved = MwhClothLayers::OffCapsule(Was, Thighs[Thigh], Thighs[Thigh + 1], Way);
					const float Now = MwhClothLayers::OffCapsule(Was + Moved, Thighs[Thigh], Thighs[Thigh + 1], Way);
					Moved += Way * FMath::Max(FMath::Min(Solved, RoomCm) - Now, 0.f);
				}
			}
			Place += Moved;
		}
	}
	return Rolled;
}

void MwhOutfitFit::IronPleats(const FPleats& Pleats, int32 Turns, int32 Rounds, TArrayView<FVector3f> Particles)
{
	const int32 Per = Pleats.PerRow, Num = Pleats.Folds.Num() / 5, Rows = Per > 0 ? Num / Per : 0;
	if (Turns <= 0 || Rows < 3)
	{
		return;
	}
	TArray<FVector3f, TInlineAllocator<1024>> Now, Was;
	Now.SetNumUninitialized(Num);
	for (int32 At = 0; At < Num; ++At)
	{
		Now[At] = Particles[Pleats.Folds[5 * At]];
	}
	// (Taubin's pair of steps: in to the neighbours' middle, and out again by a little more, which leaves the broad shape its size)
	constexpr float Steps[2] = { 0.5f, -0.53f };
	for (int32 Turn = 0; Turn < Turns; ++Turn)
	{
		for (const float Step : Steps)
		{
			Was = Now;
			for (int32 At = Per; At < Num - Per; ++At)
			{
				Now[At] = Was[At] + (0.5f * (Was[At - Per] + Was[At + Per]) - Was[At]) * Step;
			}
		}
	}
	for (int32 Round = 0; Round < Rounds; ++Round)
	{
		for (const float Step : Steps)
		{
			Was = Now;
			for (int32 At = Per; At < Num; ++At)
			{
				const int32 Row = At / Per, K = At % Per;
				const FVector3f Middle = 0.5f * (Was[Row * Per + (K + 1) % Per] + Was[Row * Per + (K + Per - 1) % Per]);
				Now[At] = Was[At] + (Middle - Was[At]) * (Row == 1 ? 0.5f * Step : Step);
			}
		}
	}
	for (int32 At = 0; At < Num; ++At)
	{
		Particles[Pleats.Folds[5 * At]] = Now[At];
	}
}

void MwhOutfitFit::HangPleats(const FPleats& Pleats, const FVector3f& Up, int32 EvenTurns, float Share, TConstArrayView<FVector4f> Arms, TArrayView<FVector3f> Particles)
{
	const int32 Per = Pleats.PerRow, Num = Pleats.Folds.Num() / 5, Rows = Per > 0 ? Num / Per : 0;
	const float Flare = Pleats.Flare * FMath::Max(Share, 0.f);
	if (Rows < 3 || (EvenTurns <= 0 && Flare <= 0.f))
	{
		return;
	}
	TArray<FVector3f, TInlineAllocator<1024>> Now, Was;
	Now.SetNumUninitialized(Num);
	for (int32 At = 0; At < Num; ++At)
	{
		Now[At] = Particles[Pleats.Folds[5 * At]];
	}
	for (int32 Turn = 0; Turn < EvenTurns; ++Turn)
	{
		Was = Now;
		for (int32 At = Per; At < Num; ++At)
		{
			const int32 Row = At / Per, K = At % Per;
			const FVector3f After = Was[Row * Per + (K + 1) % Per] - Was[At], Before = Was[Row * Per + (K + Per - 1) % Per] - Was[At];
			const float ToAfter = After.Size(), ToBefore = Before.Size();
			// (along the ring's own line, toward the neighbour that is further off)
			const float Slide = 0.25f * FMath::Min(Row / 3.f, 1.f) * (ToAfter - ToBefore);
			Now[At] = Was[At] + (Slide > 0.f ? After * (Slide / FMath::Max(ToAfter, 1e-6f)) : Before * (-Slide / FMath::Max(ToBefore, 1e-6f)));
		}
	}
	if (Flare > 0.f)
	{
		FVector3f Middle = FVector3f::ZeroVector, Area = FVector3f::ZeroVector;
		for (int32 K = 0; K < Per; ++K)
		{
			Middle += Now[K] / float(Per);
		}
		for (int32 K = 0; K < Per; ++K)
		{
			Area += FVector3f::CrossProduct(Now[K] - Middle, Now[(K + 1) % Per] - Middle);
		}
		const float Tilt = FMath::Clamp((FVector3f::DotProduct(Area.GetSafeNormal(), Up) - 0.5f) / 0.35f, 0.f, 1.f);
		const float Upright = Tilt * Tilt * (3.f - 2.f * Tilt);
		TArray<FVector3f, TInlineAllocator<1024>> Go;
		Go.SetNumZeroed(Num);
		for (int32 K = 0; K < Per && Upright > 0.f; ++K)
		{
			// (one way out for a whole column, by the second row, which stays with the hips)
			const FVector3f Out = FVector3f::CrossProduct(Now[Per + (K + 2) % Per] - Now[Per + (K + Per - 2) % Per], Up).GetSafeNormal();
			const float Give = Upright * (1.f - FMath::Clamp(Pleats.FlareGive, 0.f, 1.f)) * (Pleats.Room.IsValidIndex(K) ? Pleats.Room[K] : 1.f);
			FVector3f Moved = FVector3f::ZeroVector;
			for (int32 Row = 1; Row < Rows; ++Row)
			{
				const int32 At = Row * Per + K;
				const FVector3f Part = Now[At] - Now[At - Per];
				const float Length = FMath::Max(Part.Size(), 1e-6f);
				const float Lacks = Flare * FMath::Min(Row / 2.f, 1.f) - FVector3f::DotProduct(Part, Out) / Length;
				if (Lacks > 0.f)
				{
					constexpr float Soft = 0.03f;
					const FVector3f Turned = Part + Out * (Give * Length * Lacks * Lacks / (Lacks + Soft));
					Moved += Turned * (Length / FMath::Max(Turned.Size(), 1e-6f)) - Part;
				}
				Go[At] = Moved;
			}
		}
		for (int32 Turn = 0; Turn < 2; ++Turn)
		{
			Was = Go;
			for (int32 At = Per; At < Num; ++At)
			{
				const int32 Row = At / Per, K = At % Per;
				Go[At] = 0.5f * Was[At] + 0.25f * (Was[Row * Per + (K + 1) % Per] + Was[Row * Per + (K + Per - 1) % Per]);
			}
		}
		// (as far as the arms leave room: a hand that hangs beside the hem lies against it, not in it)
		TArray<float, TInlineAllocator<64>> Free, Mixed;
		Free.Init(1.f, Per);
		constexpr float OffArmCm = 0.6f;
		for (int32 At = Per; At < Num; ++At)
		{
			const float Far = Go[At].Size();
			for (int32 Arm = 0; Far > 0.05f && Arm + 1 < Arms.Num(); Arm += 2)
			{
				const FVector3f A(Arms[Arm]), Along = FVector3f(Arms[Arm + 1]) - A;
				const float Along2 = FMath::Max(Along.SizeSquared(), 1e-6f);
				auto Off = [&](const FVector3f& P)
				{
					const float T = FMath::Clamp(FVector3f::DotProduct(P - A, Along) / Along2, 0.f, 1.f);
					return FVector3f::Dist(P, A + Along * T) - FMath::Lerp(Arms[Arm].W, Arms[Arm + 1].W, T) - OffArmCm;
				};
				float Last = Off(Now[At]);
				if (Last > Far)
				{
					continue;
				}
				constexpr int32 Steps = 4;
				float Fits = Last > 0.f ? 1.f : 0.f;
				for (int32 Step = 1; Step <= Steps && Fits == 1.f && Last > 0.f; ++Step)
				{
					const float Next = Off(Now[At] + Go[At] * (float(Step) / Steps));
					if (Next <= 0.f)
					{
						Fits = (Step - 1 + Last / (Last - Next)) / Steps;
						break;
					}
					Last = Next;
				}
				Free[At % Per] = FMath::Min(Free[At % Per], Fits);
			}
		}
		for (int32 Turn = 0; Turn < 3; ++Turn)
		{
			Mixed = Free;
			for (int32 K = 0; K < Per; ++K)
			{
				const float Before = Mixed[(K + Per - 1) % Per], After = Mixed[(K + 1) % Per];
				Free[K] = Turn == 0 ? FMath::Min3(Before, Mixed[K], After) : 0.5f * Mixed[K] + 0.25f * (Before + After);
			}
		}
		for (int32 At = Per; At < Num; ++At)
		{
			Now[At] += Go[At] * Free[At % Per];
		}
	}
	for (int32 At = Per; At < Num; ++At)
	{
		Particles[Pleats.Folds[5 * At]] = Now[At];
	}
}

void MwhOutfitFit::MakePleatSkin(const FPleats& Pleats, TConstArrayView<FVector3f> Particles, float DownCm, float BeyondCm, TConstArrayView<FVector3f> Body, TConstArrayView<uint32> Triangles,
	FPleatSkin& Out)
{
	Out = FPleatSkin();
	const int32 Per = Pleats.PerRow, Num = Pleats.Folds.Num() / 5, Rows = Per > 0 ? Num / Per : 0;
	if (Rows < 3 || Body.IsEmpty() || Particles.Num() != Pleats.NumParticles)
	{
		return;
	}
	auto HeightOf = [&](int32 Row)
	{
		float Sum = 0.f;
		for (int32 K = 0; K < Per; ++K)
		{
			Sum += Particles[Pleats.Folds[5 * (Row * Per + K)]].Z / float(Per);
		}
		return Sum;
	};
	const float Top = HeightOf(0);
	int32 Used = 1;
	while (Used < Rows && HeightOf(Used) > Top - DownCm)
	{
		++Used;
	}
	// (rows below the hem, as far apart as the last two)
	const float Step = FMath::Max(HeightOf(Rows - 2) - HeightOf(Rows - 1), 0.5f);
	const int32 More = Used == Rows ? FMath::Clamp(FMath::CeilToInt32(BeyondCm / Step), 0, 12) : 0;
	// (the skin's vertices at that height, with their normals)
	const float Low = HeightOf(Used - 1) - float(More) * Step - 5.f, High = Top + 5.f;
	TArray<FVector3f> Normal;
	Normal.Init(FVector3f::ZeroVector, Body.Num());
	TBitArray<> Drawn(false, Body.Num());
	for (int32 At = 0; At + 2 < Triangles.Num(); At += 3)
	{
		const int32 A = int32(Triangles[At]), B = int32(Triangles[At + 1]), C = int32(Triangles[At + 2]);
		if (Body.IsValidIndex(A) && Body.IsValidIndex(B) && Body.IsValidIndex(C) && Body[A].Z > Low && Body[A].Z < High)
		{
			const FVector3f N = FVector3f::CrossProduct(Body[C] - Body[A], Body[B] - Body[A]);
			for (const int32 V : { A, B, C })
			{
				Normal[V] += N;
				Drawn[V] = true;
			}
		}
	}
	TArray<int32> Near;
	for (TConstSetBitIterator<> V(Drawn); V; ++V)
	{
		Near.Add(V.GetIndex());
	}
	if (Near.IsEmpty())
	{
		return;
	}
	// (by height: the search goes up and down from the edge's own until the height alone is further than the best)
	Near.Sort([&Body](int32 A, int32 B) { return Body[A].Z < Body[B].Z || (Body[A].Z == Body[B].Z && A < B); });
	Out.Rows = Used + More;
	for (int32 At = 0; At < Out.Rows * Per; ++At)
	{
		const int32 Row = At / Per, Last = FMath::Min(Row, Used - 1);
		const FVector3f P = Particles[Pleats.Folds[5 * (Last * Per + At % Per)]] - FVector3f(0.f, 0.f, float(Row - Last) * Step);
		int32 Nearest = Near[0];
		float Best = TNumericLimits<float>::Max();
		const int32 From = Algo::LowerBoundBy(Near, P.Z, [&Body](int32 V) { return Body[V].Z; });
		for (const int32 Way : { 1, -1 })
		{
			for (int32 I = Way > 0 ? From : From - 1; Near.IsValidIndex(I) && FMath::Square(Body[Near[I]].Z - P.Z) < Best; I += Way)
			{
				const float Far = FVector3f::DistSquared(P, Body[Near[I]]);
				if (Far < Best)
				{
					Best = Far;
					Nearest = Near[I];
				}
			}
		}
		Out.Vertices.Add(Nearest);
		Out.Points.Add(Body[Nearest]);
		Out.Normals.Add(Normal[Nearest].GetSafeNormal());
		// (a face begins deeper than its knife edge, and a thigh that carries the cloth swells: more room the further down. Not at the hip, where a top's hem lies over it)
		const float Most = BeyondCm > 0.f ? FMath::Lerp(0.6f, 1.6f, FMath::SmoothStep(8.f, 20.f, Top - P.Z)) : 0.6f;
		Out.Gap.Add(FMath::Min(FVector3f::DotProduct(P - Body[Nearest], Out.Normals.Last()), Most));
	}
}

int32 MwhOutfitFit::PleatsOverSkin(const FPleats& Pleats, const FPleatSkin& Skin, TConstArrayView<FVector3f> Points, TConstArrayView<FVector3f> Normals, TArrayView<FVector3f> Particles, float& OutMostCm)
{
	OutMostCm = 0.f;
	const int32 Per = Pleats.PerRow, Num = Pleats.Folds.Num() / 5, Rows = Per > 0 ? Num / Per : 0;
	if (Skin.Rows < 2 || Rows < 2 || Points.Num() != Skin.Rows * Per || Normals.Num() != Points.Num() || Skin.Gap.Num() != Points.Num())
	{
		return 0;
	}
	const int32 Asked = FMath::Min(Skin.Rows, Rows);
	// (the rows under the last one that is asked go along too)
	const int32 Moving = FMath::Min(Asked + 3, Rows);
	// (a thigh that is raised draws its skin up under the skirt: further down in the list than up)
	const int32 RowsDown = Skin.Rows > Rows ? 5 : 3;
	TArray<FVector3f, TInlineAllocator<512>> Own, Go, Was;
	Own.SetNumZeroed(Moving * Per);
	int32 Inside = 0;
	constexpr float MostCm = 8.f, BesideCm = 4.f;
	for (int32 Row = 1; Row < Asked; ++Row)
	{
		for (int32 K = 0; K < Per; ++K)
		{
			const FVector3f& P = Particles[Pleats.Folds[5 * (Row * Per + K)]];
			int32 Nearest = INDEX_NONE;
			float Best = TNumericLimits<float>::Max();
			for (int32 R = FMath::Max(Row - 2, 0); R <= FMath::Min(Row + RowsDown, Skin.Rows - 1); ++R)
			{
				for (int32 Side = -3; Side <= 3; ++Side)
				{
					const int32 At = R * Per + (K + Side + Per) % Per;
					const float Far = FVector3f::DistSquared(P, Points[At]);
					if (Far < Best)
					{
						Best = Far;
						Nearest = At;
					}
				}
			}
			const FVector3f Off = P - Points[Nearest];
			const float Out = FVector3f::DotProduct(Off, Normals[Nearest]), Lacks = Skin.Gap[Nearest] - Out;
			if (Lacks > 0.05f && Off.SizeSquared() - Out * Out < BesideCm * BesideCm)
			{
				Own[Row * Per + K] = Normals[Nearest] * FMath::Min(Lacks, MostCm);
				OutMostCm = FMath::Max(OutMostCm, FMath::Min(Lacks, MostCm));
				++Inside;
			}
		}
	}
	if (Inside == 0)
	{
		return 0;
	}
	Go = Own;
	for (int32 Turn = 0; Turn < 3; ++Turn)
	{
		Was = Go;
		for (int32 At = Per; At < Go.Num(); ++At)
		{
			const int32 Row = At / Per, K = At % Per;
			const FVector3f& Under = Was[Row + 1 < Moving ? At + Per : At];
			const FVector3f Mean = 0.25f * (Was[Row * Per + (K + 1) % Per] + Was[Row * Per + (K + Per - 1) % Per] + Was[At - Per] + (Row + 1 < Moving ? Under : FVector3f::ZeroVector));
			const FVector3f Mixed = 0.5f * (Was[At] + Mean);
			// (never less out than its own place asks for)
			const float Asks = Own[At].Size();
			const FVector3f Way = Asks > 0.f ? Own[At] / Asks : FVector3f::ZeroVector;
			Go[At] = Mixed + Way * FMath::Max(Asks - FVector3f::DotProduct(Mixed, Way), 0.f);
		}
	}
	for (int32 At = Per; At < Go.Num(); ++At)
	{
		Particles[Pleats.Folds[5 * At]] += Go[At];
	}
	return Inside;
}

void MwhOutfitFit::MeasurePleatRoom(FPleats& Pleats, TConstArrayView<FVector3f> Particles, TConstArrayView<FVector3f> Over)
{
	const int32 Per = Pleats.PerRow, Num = Pleats.Folds.Num() / 5, Rows = Per > 0 ? Num / Per : 0;
	Pleats.Room.Reset();
	// (what is over the free cloth, from a third of the way down: a top that ends at the sewn part leaves it all its room)
	const int32 First = Rows / 3;
	if (Rows < 3 || Over.IsEmpty())
	{
		return;
	}
	float High = -TNumericLimits<float>::Max();
	for (int32 K = 0; K < Per; ++K)
	{
		High = FMath::Max(High, Particles[Pleats.Folds[5 * (First * Per + K)]].Z);
	}
	TArray<FVector3f> Low;
	for (const FVector3f& P : Over)
	{
		if (P.Z < High + 2.f)
		{
			Low.Add(P);
		}
	}
	if (Low.IsEmpty())
	{
		return;
	}
	Pleats.Room.Init(1.f, Per);
	for (int32 At = First * Per; At < Num; ++At)
	{
		const FVector3f P = Particles[Pleats.Folds[5 * At]];
		float Near2 = FMath::Square(8.f);
		for (const FVector3f& V : Low)
		{
			Near2 = FMath::Min(Near2, FVector3f::DistSquared(P, V));
		}
		Pleats.Room[At % Per] = FMath::Min(Pleats.Room[At % Per], FMath::Clamp((FMath::Sqrt(Near2) - 1.5f) / 6.f, 0.f, 1.f));
	}
	const TArray<float> Was = Pleats.Room;
	for (int32 K = 0; K < Per; ++K)
	{
		Pleats.Room[K] = FMath::Min3(Was[(K + Per - 1) % Per], Was[K], Was[(K + 1) % Per]);
	}
}

void MwhOutfitFit::FoldPleats(const FPleats& Pleats, TArrayView<FVector3f> Particles)
{
	const int32 Per = Pleats.PerRow, Rows = Per > 0 ? Pleats.Folds.Num() / (5 * Per) : 0;
	const float Under = Pleats.UnderCm, Ratio = Pleats.FaceOverUnder;
	TArray<FVector3f, TInlineAllocator<64>> After, Out;
	TArray<float, TInlineAllocator<64>> Wide, Turn;
	After.SetNumUninitialized(Per);
	Out.SetNumUninitialized(Per);
	Wide.SetNumUninitialized(Per);
	Turn.SetNumUninitialized(Per);
	auto Edge = [&](int32 Row, int32 K) -> const FVector3f& { return Particles[Pleats.Folds[5 * (Row * Per + K)]]; };
	for (int32 Row = 0; Row < Rows; ++Row)
	{
		// (the folds of a row: pressed flatter where they come out from under the sewn part, deeper to the hem)
		const float Way = float(Row) / FMath::Max(Rows - 1, 1), Let = FMath::Clamp(Way / 0.3f, 0.f, 1.f);
		const float Shut = Pleats.ShutCm * FMath::Lerp(Pleats.ShutTop, 1.f, Let * Let * (3.f - 2.f * Let));
		const float Open = FMath::Max(Shut, Pleats.OpenHemCm > 0.f ? FMath::Lerp(Pleats.OpenCm, Pleats.OpenHemCm, Way) : Pleats.OpenCm);
		for (int32 K = 0; K < Per; ++K)
		{
			const FVector3f Along = Edge(Row, (K + 1) % Per) - Edge(Row, K);
			Wide[K] = FMath::Max(Along.Size(), 1e-6f);
			After[K] = Along / Wide[K];
		}
		for (int32 K = 0; K < Per; ++K)
		{
			// (out of the skirt: down along the edge x round the ring)
			Out[K] = FVector3f::CrossProduct(Edge(FMath::Min(Row + 1, Rows - 1), K) - Edge(FMath::Max(Row - 1, 0), K), Edge(Row, (K + 1) % Per) - Edge(Row, (K + Per - 1) % Per)).GetSafeNormal();
			Turn[K] = FMath::Max(-2.f * FVector3f::DotProduct(After[K], Out[K]), 0.f);
		}
		for (int32 K = 0; K < Per; ++K)
		{
			const float W = Wide[K];
			const int32 Before = (K + Per - 1) % Per;
			// (back by the panel's width at most, and where the pleats are pushed together by most of the pleat before)
			const float X = FMath::Clamp((W * W - (Ratio * Ratio - 1.f) * Under * Under) / (2.f * W), FMath::Max(-Under, -0.7f * Wide[Before]), W / (1.f + Ratio));
			float In = FMath::Clamp(FMath::Sqrt(FMath::Max(Under * Under - X * X, 0.f)), Shut, Open);
			FVector3f Back = After[K];
			if (X < 0.f)
			{
				// (under the pleat before: along it, or on along its own where the ring turns inward, whichever lies deeper; and deeper than that pleat's own face, which leans in
				// where the ring turns)
				Back = FVector3f::DotProduct(After[Before], Out[K]) > FVector3f::DotProduct(After[K], Out[K]) ? After[Before] : After[K];
				In = FMath::Max(In, 0.7f * Shut - 0.5f * X * Turn[Before]);
			}
			const uint16* Fold = &Pleats.Folds[5 * (Row * Per + K)];
			const FVector3f Inner = Particles[Fold[0]] + Back * X - Out[K] * In;
			Particles[Fold[2]] = Inner;
			Particles[Fold[3]] = Particles[Fold[0]];
			Particles[Fold[4]] = Inner;
		}
	}
}

void MwhOutfitFit::SettleParticles(TConstArrayView<uint32> SimTriangles, TConstArrayView<FMeshToMeshVertData> Cooked, TConstArrayView<FVector3f> Positions, TArray<FVector3f>& Particles,
	TConstArrayView<uint32> NormalTriangles)
{
	const int32 Num = Particles.Num();
	NormalTriangles = NormalTriangles.IsEmpty() ? SimTriangles : NormalTriangles;
	// the simulation mesh's edges, each once
	TArray<uint64> Edges;
	for (int32 T = 0; T + 2 < SimTriangles.Num(); T += 3)
	{
		for (int32 E = 0; E < 3; ++E)
		{
			const uint32 A = SimTriangles[T + E], B = SimTriangles[T + (E + 1) % 3];
			Edges.Add((uint64(FMath::Min(A, B)) << 32) | FMath::Max(A, B));
		}
	}
	Edges.Sort();
	Edges.SetNum(Algo::Unique(Edges));
	auto PlaceOf = [&](const FMeshToMeshVertData& Entry, const TArray<FVector3f>& Normals)
	{
		const FVector4f& P = Entry.PositionBaryCoordsAndDist;
		const uint16* C = Entry.SourceMeshVertIndices;
		return (Particles[C[0]] + Normals[C[0]] * P.W) * P.X + (Particles[C[1]] + Normals[C[1]] * P.W) * P.Y + (Particles[C[2]] + Normals[C[2]] * P.W) * P.Z;
	};
	TArray<FVector3f> Normals, Move, Around;
	ParticleNormals(NormalTriangles, Particles, Normals);
	TArray<int32> Drawn;
	TArray<float> Share;
	Share.Init(0.f, Num);
	for (int32 Index = 0; Index < Cooked.Num(); ++Index)
	{
		const uint16* C = Cooked[Index].SourceMeshVertIndices;
		const FVector4f& At = Cooked[Index].PositionBaryCoordsAndDist;
		// (an entry far off its triangle or far past its edges turns a small turn of the triangle into a large move: the rounds would run away from it)
		const bool bNear = FMath::Abs(At.W) < 2.f && FMath::Min3(At.X, At.Y, At.Z) > -0.5f && FMath::Max3(At.X, At.Y, At.Z) < 1.5f;
		if (bNear && C[0] < Num && C[1] < Num && C[2] < Num && FVector3f::DistSquared(PlaceOf(Cooked[Index], Normals), Positions[Index]) < 36.f)
		{
			Drawn.Add(Index);
			for (int32 K = 0; K < 3; ++K)
			{
				Share[C[K]] += FMath::Clamp(Cooked[Index].PositionBaryCoordsAndDist[K], 0.f, 1.f);
			}
		}
	}
	TArray<uint8> Known, KnownNow;
	TArray<int32> Count;
	// (the mean of the neighbours that know their move)
	auto MeanAround = [&]()
	{
		Around.Init(FVector3f::ZeroVector, Num);
		Count.Init(0, Num);
		for (const uint64 Edge : Edges)
		{
			const int32 A = int32(Edge >> 32), B = int32(Edge & 0xFFFFFFFFu);
			if (Known[B])
			{
				Around[A] += Move[B];
				++Count[A];
			}
			if (Known[A])
			{
				Around[B] += Move[A];
				++Count[B];
			}
		}
		for (int32 P = 0; P < Num; ++P)
		{
			Around[P] /= float(FMath::Max(Count[P], 1));
		}
	};
	auto OffSquared = [&]()
	{
		double Sum = 0.0;
		for (const int32 Index : Drawn)
		{
			Sum += FVector3f::DistSquared(PlaceOf(Cooked[Index], Normals), Positions[Index]);
		}
		return Sum;
	};
	const TArray<FVector3f> Before = Particles;
	const double OffBefore = OffSquared();
	constexpr float MostCm = 4.f;
	constexpr int32 Rounds = 14, CoarseRounds = 8;
	for (int32 Round = 0; Round < Rounds; ++Round)
	{
		if (Round > 0)
		{
			ParticleNormals(NormalTriangles, Particles, Normals);
		}
		Move.Init(FVector3f::ZeroVector, Num);
		for (const int32 Index : Drawn)
		{
			const FVector3f Lacks = Positions[Index] - PlaceOf(Cooked[Index], Normals);
			for (int32 K = 0; K < 3; ++K)
			{
				Move[Cooked[Index].SourceMeshVertIndices[K]] += Lacks * FMath::Clamp(Cooked[Index].PositionBaryCoordsAndDist[K], 0.f, 1.f);
			}
		}
		Known.Init(0, Num);
		for (int32 P = 0; P < Num; ++P)
		{
			Known[P] = Share[P] > 0.2f ? 1 : 0;
			Move[P] = Known[P] ? Move[P] / Share[P] : FVector3f::ZeroVector;
		}
		// (a particle nothing is drawn from goes with its neighbours)
		for (int32 Pass = 0; Pass < 4; ++Pass)
		{
			MeanAround();
			KnownNow = Known;
			for (int32 P = 0; P < Num; ++P)
			{
				if (!Known[P] && Count[P] > 0)
				{
					Move[P] = Around[P];
					KnownNow[P] = 1;
				}
			}
			Swap(Known, KnownNow);
		}
		for (int32 Pass = 0; Pass < (Round < CoarseRounds ? 3 : 1); ++Pass)
		{
			MeanAround();
			for (int32 P = 0; P < Num; ++P)
			{
				Move[P] = Count[P] > 0 ? (Move[P] + Around[P]) * 0.5f : Move[P];
			}
		}
		for (int32 P = 0; P < Num; ++P)
		{
			Particles[P] = Before[P] + (Particles[P] + Move[P] - Before[P]).GetClampedToMaxSize(MostCm);
		}
	}
	// (never worse than it was)
	ParticleNormals(NormalTriangles, Particles, Normals);
	if (!(OffSquared() < OffBefore))
	{
		Particles = Before;
	}
}

void MwhOutfitFit::OuterSheet(const FBodySurface& Body, TConstArrayView<uint32> SimTriangles, TConstArrayView<FVector3f> Particles, TArray<uint8>& OutOuter)
{
	const int32 NumTriangles = SimTriangles.Num() / 3;
	OutOuter.Init(0, NumTriangles);
	TArray<uint8> Inner;
	Inner.Init(0, NumTriangles);
	ParallelChunks(NumTriangles, 256, [&](int32 T)
		{
			const FVector3f A = Particles[SimTriangles[3 * T]], B = Particles[SimTriangles[3 * T + 1]], C = Particles[SimTriangles[3 * T + 2]];
			int32 Triangle;
			FVector3f Bary;
			if (Body.ClosestPoint((A + B + C) / 3.f, Triangle, Bary))
			{
				// (this way round a triangle's normal runs into the body on the outer sheet: ParticleNormals)
				const float Inwards = -FVector3f::DotProduct(FVector3f::CrossProduct(B - A, C - A).GetSafeNormal(), Body.NormalAt(Triangle, Bary));
				OutOuter[T] = Inwards > 0.3f ? 1 : 0;
				Inner[T] = Inwards < -0.3f ? 1 : 0;
			}
		});
	int32 NumInner = 0;
	for (const uint8 I : Inner)
	{
		NumInner += I;
	}
	if (NumInner * 20 < NumTriangles)
	{
		OutOuter.Reset();
	}
}

int32 MwhOutfitFit::RefitClothMapping(TConstArrayView<uint32> SimTriangles, TConstArrayView<FVector3f> Particles, TConstArrayView<int32> Vertices, TConstArrayView<FMeshToMeshVertData> Cooked,
	TConstArrayView<FVector3f> Positions, TConstArrayView<FVector3f> Normals, TConstArrayView<FVector3f> Tangents, TArray<FMeshToMeshVertData>& Out, float& OutMostOffCm,
	TConstArrayView<uint32> NormalTriangles, TConstArrayView<uint8> Sheet, int32* OutOnSheet, TConstArrayView<float> Free, int32* OutRing)
{
	OutMostOffCm = 0.f;
	Out = TArray<FMeshToMeshVertData>(Cooked.GetData(), Cooked.Num());
	TArray<FVector3f> SimNormals;
	ParticleNormals(NormalTriangles.IsEmpty() ? SimTriangles : NormalTriangles, Particles, SimNormals);
	// each particle's triangles (a list per particle in one array)
	TArray<int32> First, Of;
	First.Init(0, Particles.Num() + 1);
	const int32 NumTriangles = SimTriangles.Num() / 3;
	for (int32 I = 0; I < 3 * NumTriangles; ++I)
	{
		++First[SimTriangles[I] + 1];
	}
	for (int32 P = 0; P < Particles.Num(); ++P)
	{
		First[P + 1] += First[P];
	}
	Of.SetNumUninitialized(3 * NumTriangles);
	TArray<int32> Fill(First);
	for (int32 I = 0; I < 3 * NumTriangles; ++I)
	{
		Of[Fill[SimTriangles[I]]++] = I / 3;
	}
	// (the outer sheet's triangles by their middles: a vertex under one lies within half an edge, 3 cm at most, and the sheets' distance of it)
	// (the ring: a triangle whose particles all may move, at most RingBandCm over the lowest particle, a vertex over RingDeepCm under it. HeldCm: what the build holds, as in
	// ApplyOutfitCloth, which lets every other particle near the hem swing by mwh.Cloth.HemSwing whatever it was built with)
	constexpr float SheetReachCm = 3.5f, SheetsApartCm = 1.5f, SheetMostCost = 0.75f, HeldCm = 0.12f, RingBandCm = 15.f, RingDeepCm = 0.05f;
	const bool bSheet = Sheet.Num() == NumTriangles && NumTriangles > 0;
	TArray<FVector3f> Middle;
	TArray<int32> OuterTriangles, FreeTriangles;
	const bool bRing = bSheet && Free.Num() == Particles.Num();
	float Lowest = FLT_MAX;
	for (const FVector3f& P : Particles)
	{
		Lowest = FMath::Min(Lowest, P.Z);
	}
	if (bSheet)
	{
		Middle.SetNumUninitialized(NumTriangles);
		for (int32 T = 0; T < NumTriangles; ++T)
		{
			Middle[T] = (Particles[SimTriangles[3 * T]] + Particles[SimTriangles[3 * T + 1]] + Particles[SimTriangles[3 * T + 2]]) / 3.f;
			if (Sheet[T])
			{
				OuterTriangles.Add(T);
				if (bRing && Middle[T].Z < Lowest + RingBandCm && FMath::Min3(Free[SimTriangles[3 * T]], Free[SimTriangles[3 * T + 1]], Free[SimTriangles[3 * T + 2]]) > HeldCm)
				{
					FreeTriangles.Add(T);
				}
			}
		}
	}
	const FVertexGrid OuterNear(Middle, OuterTriangles, SheetReachCm), FreeNear(Middle, FreeTriangles, SheetReachCm);
	// the outer sheet's triangle over X, among Near's, X over DeepCm under it: its corners and the place on it; what it costs, as in the loop below (SheetMostCost: there is none)
	auto OnOuter = [&](const FVertexGrid& Near, const FVector3f& X, float DeepCm, int32 (&Corners)[3], FVector4f& OutPlace)
	{
		float Least = SheetMostCost;
		Near.ForNear(X, [&](int32 T)
			{
				if (FVector3f::DistSquared(Middle[T], X) > SheetReachCm * SheetReachCm)
				{
					return;
				}
				const int32 A = int32(SimTriangles[3 * T]), B = int32(SimTriangles[3 * T + 1]), C = int32(SimTriangles[3 * T + 2]);
				float Off = 0.f;
				const FVector4f P = PlaceOnTriangle(Particles[A], Particles[B], Particles[C], SimNormals[A], SimNormals[B], SimNormals[C], X, &Off);
				const float Past = FMath::Max3(-FMath::Min3(P.X, P.Y, P.Z), FMath::Max3(P.X, P.Y, P.Z) - 1.f, 0.f);
				if (Off < 0.01f && P.W > DeepCm && P.W < SheetsApartCm && Past + 0.3f * FMath::Abs(P.W) < Least - 1e-6f)
				{
					Least = Past + 0.3f * FMath::Abs(P.W);
					OutPlace = P;
					Corners[0] = A;
					Corners[1] = B;
					Corners[2] = C;
				}
			});
		return Least;
	};
	std::atomic<int32> OnSheet = 0, OnRing = 0;
	std::atomic<int32> Made = 0;
	ParallelChunks(Vertices.Num(), 256, [&](int32 Index)
		{
			const FVector3f& X = Positions[Index];
			auto At = [&](const int32 (&Corner)[3], const FVector3f& P, float* Error)
			{
				return PlaceOnTriangle(Particles[Corner[0]], Particles[Corner[1]], Particles[Corner[2]], SimNormals[Corner[0]], SimNormals[Corner[1]], SimNormals[Corner[2]], P, Error);
			};
			// how good a place is: how far past the triangle's edges it lies (in edge lengths), and how far off it (3 cm as one edge length)
			auto Cost = [](const FVector4f& P, float Error)
			{
				const float Past = FMath::Max3(-FMath::Min3(P.X, P.Y, P.Z), FMath::Max3(P.X, P.Y, P.Z) - 1.f, 0.f);
				return Error < 0.01f ? Past + 0.3f * FMath::Abs(P.W) : FLT_MAX;
			};
			int32 Best[3] = { Cooked[Index].SourceMeshVertIndices[0], Cooked[Index].SourceMeshVertIndices[1], Cooked[Index].SourceMeshVertIndices[2] };
			// (one drawn skinned stays as cooked here: the ring, below)
			if (Cooked[Index].SourceMeshVertIndices[3] == 0xFFFF || !Particles.IsValidIndex(Best[0]) || !Particles.IsValidIndex(Best[1]) || !Particles.IsValidIndex(Best[2]))
			{
				return;
			}
			float Error = 0.f;
			FVector4f Place = At(Best, X, &Error);
			float BestCost = Cost(Place, Error);
			// (of several triangles a vertex is drawn from, weighted, the further ones are taken for their width, not for lying near: each is kept, or counts for nothing)
			const uint32 Number = Cooked[Index].Padding;
			const float Enough = Number == 0 ? 0.3f : 1.f;
			for (int32 Ring = 0; Ring < 2 && Number <= 1 && BestCost > Enough; ++Ring)
			{
				// (past the edge, or far off: the triangles round the one it is on, twice at most)
				const int32 Round[3] = { Best[0], Best[1], Best[2] };
				for (const int32 Particle : Round)
				{
					for (int32 K = First[Particle]; K < First[Particle + 1]; ++K)
					{
						const int32 Corner[3] = { int32(SimTriangles[3 * Of[K]]), int32(SimTriangles[3 * Of[K] + 1]), int32(SimTriangles[3 * Of[K] + 2]) };
						const FVector4f Candidate = At(Corner, X, &Error);
						const float CandidateCost = Cost(Candidate, Error);
						if (CandidateCost < BestCost - 1e-6f)
						{
							BestCost = CandidateCost;
							Place = Candidate;
							Best[0] = Corner[0];
							Best[1] = Corner[1];
							Best[2] = Corner[2];
						}
					}
				}
			}
			if (bSheet)
			{
				bool bOnOuter = false;
				for (int32 K = First[Best[0]]; K < First[Best[0] + 1] && !bOnOuter; ++K)
				{
					const uint32* Corners = &SimTriangles[3 * Of[K]];
					auto Has = [Corners](int32 Particle) { return int32(Corners[0]) == Particle || int32(Corners[1]) == Particle || int32(Corners[2]) == Particle; };
					bOnOuter = Sheet[Of[K]] != 0 && Has(Best[1]) && Has(Best[2]);
				}
				if (!bOnOuter)
				{
					// (on the inner sheet, or a hem's fold: the outer sheet's triangle over it)
					const float SheetCost = OnOuter(OuterNear, X, -0.05f, Best, Place);
					if (SheetCost < SheetMostCost)
					{
						BestCost = SheetCost;
						++OnSheet;
					}
				}
			}
			if (BestCost > 2.f)
			{
				if (Number > 1)
				{
					Out[Index].Weight = 0.f;
				}
				return;
			}
			auto Beside = [&](const FVector3f& Direction)
			{
				return PlaceBeside(Particles[Best[0]], Particles[Best[1]], Particles[Best[2]], SimNormals[Best[0]], SimNormals[Best[1]], SimNormals[Best[2]], Place, Direction);
			};
			FMeshToMeshVertData& Data = Out[Index];
			Data.PositionBaryCoordsAndDist = Place;
			Data.NormalBaryCoordsAndDist = Beside(Normals[Index]);
			Data.TangentBaryCoordsAndDist = Beside(Tangents[Index]);
			for (int32 K = 0; K < 3; ++K)
			{
				Data.SourceMeshVertIndices[K] = uint16(Best[K]);
			}
			++Made;
		});
	if (bRing && !FreeTriangles.IsEmpty())
	{
		// the ring: of the vertices drawn skinned the ones under a triangle that may move, drawn from it
		ParallelChunks(Vertices.Num(), 256, [&](int32 Index)
			{
				int32 C[3] = { 0, 0, 0 };
				FVector4f Place(0.f, 0.f, 0.f, 0.f);
				if (Cooked[Index].SourceMeshVertIndices[3] != 0xFFFF || OnOuter(FreeNear, Positions[Index], RingDeepCm, C, Place) >= SheetMostCost)
				{
					return;
				}
				FMeshToMeshVertData& Data = Out[Index];
				Data.PositionBaryCoordsAndDist = Place;
				Data.NormalBaryCoordsAndDist = PlaceBeside(Particles[C[0]], Particles[C[1]], Particles[C[2]], SimNormals[C[0]], SimNormals[C[1]], SimNormals[C[2]], Place, Normals[Index]);
				Data.TangentBaryCoordsAndDist = PlaceBeside(Particles[C[0]], Particles[C[1]], Particles[C[2]], SimNormals[C[0]], SimNormals[C[1]], SimNormals[C[2]], Place, Tangents[Index]);
				for (int32 K = 0; K < 3; ++K)
				{
					Data.SourceMeshVertIndices[K] = uint16(C[K]);
				}
				Data.SourceMeshVertIndices[3] = 0;
				++Made;
				++OnRing;
			});
	}
	if (OutOnSheet)
	{
		*OutOnSheet = OnSheet;
	}
	if (OutRing)
	{
		*OutRing = OnRing;
	}
	// (what is left: how far the farthest vertex is drawn from its fitted place)
	for (int32 Index = 0; Index < Out.Num(); ++Index)
	{
		if (Out[Index].SourceMeshVertIndices[3] == 0xFFFF)
		{
			continue;
		}
		const FVector4f& At = Out[Index].PositionBaryCoordsAndDist;
		const uint16* C = Out[Index].SourceMeshVertIndices;
		if (Out[Index].Padding > 1 && Out[Index].Weight <= 0.f)
		{
			continue;
		}
		if (C[0] < Particles.Num() && C[1] < Particles.Num() && C[2] < Particles.Num())
		{
			const FVector3f Drawn = (Particles[C[0]] + SimNormals[C[0]] * At.W) * At.X + (Particles[C[1]] + SimNormals[C[1]] * At.W) * At.Y + (Particles[C[2]] + SimNormals[C[2]] * At.W) * At.Z;
			OutMostOffCm = FMath::Max(OutMostOffCm, FVector3f::Dist(Drawn, Positions[Index]));
		}
	}
	return Made;
}

void MwhOutfitFit::MapToRibbon(const FHungPiece& Piece, const FRibbon& Ribbon, TConstArrayView<uint32> SimTriangles, TConstArrayView<FVector3f> Particles, TConstArrayView<int32> Vertices,
	TConstArrayView<FVector3f> Before, TConstArrayView<FVector3f> Positions, TConstArrayView<FVector3f> Normals, TConstArrayView<FVector3f> Tangents, bool bBends,
	TArray<FMeshToMeshVertData>& Out)
{
	Out.SetNumZeroed(Vertices.Num());
	TArray<FVector3f> SimNormals;
	ParticleNormals(SimTriangles, Particles, SimNormals);
	for (int32 Index = 0; Index < Vertices.Num(); ++Index)
	{
		const int32 V = Vertices[Index];
		const float S = Piece.Along(Before[V]);
		const float Across = FVector3f::DotProduct(Before[V] - Piece.Root, Piece.Side);
		// the triangle, of the two between the ribbon's levels round the vertex, that it is on. A LOD whose tube has not every ring is drawn straight from the eyelet to the
		// swinging end: between the ribbon's first and last levels (the mapping names any three particles)
		int32 Low = 0, High = Ribbon.Levels.Num() - 1;
		while (bBends && High - Low > 1)
		{
			const int32 Mid = (Low + High) / 2;
			(S < Ribbon.Levels[Mid] ? High : Low) = Mid;
		}
		const float DownIt = (S - Ribbon.Levels[Low]) / FMath::Max(Ribbon.Levels[High] - Ribbon.Levels[Low], 1e-4f);
		const float AcrossIt = 0.5f + Across / (2.f * Ribbon.Half);
		const bool bUpper = DownIt + AcrossIt <= 1.f;
		const int32 Corner[3] = { bUpper ? Ribbon.Left[Low] : Ribbon.Right[Low], bUpper ? Ribbon.Right[Low] : Ribbon.Right[High], Ribbon.Left[High] };
		const FVector3f A = Particles[Corner[0]], B = Particles[Corner[1]], C = Particles[Corner[2]];
		const FVector3f NA = SimNormals[Corner[0]], NB = SimNormals[Corner[1]], NC = SimNormals[Corner[2]];
		FMeshToMeshVertData& Data = Out[Index];
		Data.PositionBaryCoordsAndDist = PlaceOnTriangle(A, B, C, NA, NB, NC, Positions[V]);
		Data.NormalBaryCoordsAndDist = PlaceBeside(A, B, C, NA, NB, NC, Data.PositionBaryCoordsAndDist, Normals[Index]);
		Data.TangentBaryCoordsAndDist = PlaceBeside(A, B, C, NA, NB, NC, Data.PositionBaryCoordsAndDist, Tangents[Index]);
		for (int32 K = 0; K < 3; ++K)
		{
			Data.SourceMeshVertIndices[K] = uint16(Corner[K]);
		}
		// (the end at the eyelet: 0xFFFF, drawn with the garment's skin)
		Data.SourceMeshVertIndices[3] = S < 0.5f ? 0xFFFF : 0;
		Data.Weight = 1.f;
	}
}

int32 MwhOutfitFit::WeightsFromDrawn(TConstArrayView<int32> Vertices, TConstArrayView<FMeshToMeshVertData> Mapping, TConstArrayView<FWeights> VertexWeights, int32 MaxInfluences,
	TConstArrayView<int32> Skip, TArray<FWeights>& InOutParticleWeights)
{
	constexpr float NearCm = 2.f, LeastShares = 0.05f;
	const int32 Num = InOutParticleWeights.Num();
	TArray<TMap<int32, float>> Gathered;
	Gathered.SetNum(Num);
	TArray<float> Shares;
	Shares.Init(0.f, Num);
	for (int32 Index = 0; Index < Vertices.Num() && Index < Mapping.Num(); ++Index)
	{
		const FMeshToMeshVertData& Entry = Mapping[Index];
		const FVector4f& Place = Entry.PositionBaryCoordsAndDist;
		if (!VertexWeights.IsValidIndex(Vertices[Index]) || !FMath::IsFinite(Place.X + Place.Y + Place.Z + Place.W) || FMath::Abs(Place.W) > NearCm)
		{
			continue;
		}
		const float Corner[3] = { FMath::Max(Place.X, 0.f), FMath::Max(Place.Y, 0.f), FMath::Max(Place.Z, 0.f) };
		const float Sum = Corner[0] + Corner[1] + Corner[2];
		if (Sum < 1e-4f)
		{
			continue;
		}
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 Particle = Entry.SourceMeshVertIndices[K];
			const float Share = FMath::Square(Corner[K] / Sum);
			if (Particle < Num && Share > 0.f)
			{
				Shares[Particle] += Share;
				for (const TPair<int32, float>& W : VertexWeights[Vertices[Index]])
				{
					Gathered[Particle].FindOrAdd(W.Key) += Share * W.Value;
				}
			}
		}
	}
	for (const int32 Particle : Skip)
	{
		if (Shares.IsValidIndex(Particle))
		{
			Shares[Particle] = 0.f;
		}
	}
	int32 Taken = 0;
	for (int32 Particle = 0; Particle < Num; ++Particle)
	{
		if (Shares[Particle] < LeastShares || Gathered[Particle].IsEmpty())
		{
			continue;
		}
		// (the strongest first, the lower bone first among equals: the same every time)
		TArray<TPair<int32, float>> Sorted = Gathered[Particle].Array();
		Sorted.Sort([](const TPair<int32, float>& A, const TPair<int32, float>& B) { return A.Value != B.Value ? A.Value > B.Value : A.Key < B.Key; });
		Sorted.SetNum(FMath::Min(Sorted.Num(), FMath::Clamp(MaxInfluences, 1, MAX_TOTAL_INFLUENCES)));
		float Total = 0.f;
		for (const TPair<int32, float>& W : Sorted)
		{
			Total += W.Value;
		}
		if (Total <= 1e-6f)
		{
			continue;
		}
		FWeights& Out = InOutParticleWeights[Particle];
		Out.Reset();
		for (const TPair<int32, float>& W : Sorted)
		{
			Out.Emplace(W.Key, W.Value / Total);
		}
		++Taken;
	}
	return Taken;
}

MwhOutfitFit::FWeights MwhOutfitFit::MixWeights(const FWeights& A, const FWeights& B, float Share, int32 MaxInfluences)
{
	FWeights Out;
	auto Add = [&Out](const FWeights& From, float Scale)
	{
		for (const TPair<int32, float>& W : From)
		{
			TPair<int32, float>* Same = Out.FindByPredicate([&W](const TPair<int32, float>& O) { return O.Key == W.Key; });
			Same ? void(Same->Value += W.Value * Scale) : void(Out.Add({ W.Key, W.Value * Scale }));
		}
	};
	Add(A, 1.f - Share);
	Add(B, Share);
	Restrict(Out, MaxInfluences);
	return Out;
}

void MwhOutfitFit::Quantize(TConstArrayView<FWeights> Weights, TArray<FSkelMeshSkinWeightInfo>& Out)
{
	Out.SetNumZeroed(Weights.Num());
	for (int32 Vertex = 0; Vertex < Weights.Num(); ++Vertex)
	{
		FWeights W = Weights[Vertex];
		Restrict(W, MAX_TOTAL_INFLUENCES);
		FSkelMeshSkinWeightInfo& Q = Out[Vertex];
		if (W.IsEmpty())
		{
			Q.Weights[0] = 255; // (bone 0: the root)
			continue;
		}
		int32 Sum = 0;
		for (int32 I = 0; I < W.Num(); ++I)
		{
			const int32 Quantized = FMath::RoundToInt32(W[I].Value * 255.f);
			if (Quantized <= 0)
			{
				break; // (strongest first: the rest round to 0 too)
			}
			Q.Bones[I] = W[I].Key;
			Q.Weights[I] = uint8(Quantized);
			Sum += Quantized;
		}
		Q.Weights[0] = uint8(FMath::Clamp(int32(Q.Weights[0]) + 255 - Sum, 0, 255));
	}
}

namespace
{
	/** ChaosOutfitAsset's body match: shape class, protrusion, proportion and hip of one set of measurements */
	struct FBodyMatch
	{
		enum EShape : uint8 { Invalid, Rectangle, Circle, Hourglass, Triangle, InvertedTriangle };
		EShape Shape = Invalid;
		bool bProtruding = false;
		float Hip = 0.f;
		float Proportion = 0.f;

		explicit FBodyMatch(const TMap<FString, float>& M)
		{
			// (0 is the outfit asset's "no measurement")
			auto Get = [&M](const TCHAR* Name) { const float* V = M.Find(Name); return V ? *V : 0.f; };
			Hip = Get(TEXT("Hip"));
			const float Bust = Get(TEXT("Bust")) != 0.f ? Get(TEXT("Bust")) : Get(TEXT("Chest"));
			const float Underbust = Get(TEXT("Underbust"));
			const float Waist = Get(TEXT("Waist"));
			const float NeckToWaist = Get(TEXT("Neck to Waist"));
			const float Rise = Get(TEXT("Rise"));
			const float Inseam = Get(TEXT("Inseam"));
			if (Hip == 0.f || Bust == 0.f || Underbust == 0.f || Waist == 0.f || NeckToWaist == 0.f || Rise == 0.f || Inseam == 0.f)
			{
				return;
			}
			bProtruding = Underbust / Bust <= 0.88f;
			const float HipBust = Hip / Bust;
			const float WaistRatio = ((Bust + Hip) / 2.f) / Waist;
			Shape = HipBust > 1.1f ? Triangle : HipBust < 0.9f ? InvertedTriangle
				: WaistRatio > 1.3f ? Circle : WaistRatio < 0.92f ? Hourglass : Rectangle;
			const float Width = FMath::Max3(Hip, Waist, Bust) / 2.f;
			Proportion = (NeckToWaist + Rise / 2.f + Inseam) / Width;
		}

		static int32 Score(const FBodyMatch& Garment, const FBodyMatch& Body)
		{
			if (Garment.Shape == Invalid || Body.Shape == Invalid)
			{
				return 0;
			}
			// [garment shape][body shape]: each garment shape's ranking of body shapes (500 for its own shape)
			static const int32 ShapeScore[6][6] = {
				{ 0, 0, 0, 0, 0, 0 },
				{ 0, 500, 100, 400, 200, 300 },
				{ 0, 400, 500, 100, 300, 200 },
				{ 0, 300, 100, 500, 400, 200 },
				{ 0, 200, 300, 400, 500, 100 },
				{ 0, 400, 300, 200, 100, 500 } };
			int32 Score = Garment.bProtruding == Body.bProtruding ? 1000 : 0;
			Score += ShapeScore[Garment.Shape][Body.Shape];
			const float ProportionDelta = FMath::Abs(Garment.Proportion - Body.Proportion);
			Score += ProportionDelta <= 0.1f ? 50 : ProportionDelta <= 0.5f ? int32(5.f / ProportionDelta) : 0;
			Score -= int32(5.f * FMath::Abs(Garment.Hip - Body.Hip));
			return Score;
		}
	};
}

int32 MwhOutfitFit::ClosestSize(TConstArrayView<const TMap<FString, float>*> SizeMeasurements, const TMap<FString, float>& Body)
{
	if (SizeMeasurements.Num() <= 1)
	{
		return SizeMeasurements.IsEmpty() ? INDEX_NONE : 0;
	}
	const FBodyMatch BodyMatch(Body);
	int32 Best = INDEX_NONE;
	int32 BestScore = TNumericLimits<int32>::Min();
	for (int32 Size = 0; Size < SizeMeasurements.Num(); ++Size)
	{
		const int32 Score = FBodyMatch::Score(FBodyMatch(*SizeMeasurements[Size]), BodyMatch);
		if (Score > BestScore)
		{
			Best = Size;
			BestScore = Score;
		}
	}
	return Best;
}

// ---------------------------------------------------------------------------------------------------------------------
// Pose correctives

void MwhOutfitFit::FBodySurface::MakePosed(TConstArrayView<FMatrix44f> Skin, const FBox3f& Box, FBodySurface& Out) const
{
	Out = FBodySurface();
	const int32 Num = Positions.Num();
	if (Num == 0 || Weights.Num() != Num || !Box.IsValid)
	{
		return;
	}
	TArray<FVector3f> Posed;
	Posed.SetNumUninitialized(Num);
	ParallelChunks(Num, 1024, [&](int32 V)
		{
			FVector3f Sum = FVector3f::ZeroVector;
			float Total = 0.f;
			for (const TPair<int32, float>& W : Weights[V])
			{
				if (Skin.IsValidIndex(W.Key))
				{
					Sum += FVector3f(Skin[W.Key].TransformPosition(Positions[V])) * W.Value;
					Total += W.Value;
				}
			}
			Posed[V] = Total > UE_SMALL_NUMBER ? Sum / Total : Positions[V];
		});
	CopyTrianglesIn(Box, Posed, /*bWeights*/ false, Out);
	Out.Build(Cell);
}

void MwhOutfitFit::FBodySurface::MakePart(const FBox3f& Box, FBodySurface& Out) const
{
	Out = FBodySurface();
	Out.Cell = Cell;
	if (Positions.IsEmpty() || Weights.Num() != Positions.Num() || !Box.IsValid)
	{
		return;
	}
	CopyTrianglesIn(Box, Positions, /*bWeights*/ true, Out);
}

void MwhOutfitFit::FBodySurface::CopyTrianglesIn(const FBox3f& Box, TConstArrayView<FVector3f> At, bool bWeights, FBodySurface& Out) const
{
	// the triangles with a corner in the box (the vertices at At), their vertices numbered again in the order they are met
	TArray<int32> NewIndex;
	NewIndex.Init(INDEX_NONE, At.Num());
	for (int32 T = 0; T < NumTriangles(); ++T)
	{
		const int32 A = Triangles[3 * T], B = Triangles[3 * T + 1], C = Triangles[3 * T + 2];
		if (!Box.IsInsideOrOn(At[A]) && !Box.IsInsideOrOn(At[B]) && !Box.IsInsideOrOn(At[C]))
		{
			continue;
		}
		for (const int32 V : { A, B, C })
		{
			if (NewIndex[V] == INDEX_NONE)
			{
				NewIndex[V] = Out.Positions.Add(At[V]);
				if (bWeights)
				{
					Out.Weights.Add(Weights[V]);
				}
			}
			Out.Triangles.Add(NewIndex[V]);
		}
	}
}

FVector3f MwhOutfitFit::LimbDirection(const FMatrix44f& TrunkSkin, const FVector3f& Root, const FVector3f& Next)
{
	// (the trunk's skinning matrix takes the rest pose to the pose: its inverse takes the limb's line back to where the trunk stands in the rest pose)
	return FVector3f(TrunkSkin.InverseTransformVector((Next - Root).GetSafeNormal())).GetSafeNormal();
}

float MwhOutfitFit::LimbElevation(const FVector3f& Direction)
{
	// (the trunk's frame is the rest pose's: down is -Z there, however the trunk leans in the pose)
	return FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(-Direction.Z, -1.f, 1.f)));
}

void MwhOutfitFit::PoseCorrectiveWeights(TConstArrayView<FVector3f> KeyDirections, const FVector3f& Direction, TArray<float>& OutWeights, float SoftDeg, float FarFromDeg, float FarToDeg)
{
	OutWeights.SetNumZeroed(KeyDirections.Num());
	const double Soft = FMath::Square(double(FMath::DegreesToRadians(SoftDeg)));
	double Sum = 0.0;
	TArray<double, TInlineAllocator<64>> Raw;
	Raw.SetNumUninitialized(KeyDirections.Num());
	for (int32 K = 0; K < KeyDirections.Num(); ++K)
	{
		const double Angle = FMath::Acos(FMath::Clamp(double(FVector3f::DotProduct(KeyDirections[K], Direction)), -1.0, 1.0));
		Raw[K] = 1.0 / FMath::Square(Angle * Angle + Soft);
		Sum += Raw[K];
	}
	for (int32 K = 0; K < KeyDirections.Num() && Sum > 0.0; ++K)
	{
		// (a key far from where the limb points gives nothing, however few keys there are near it: a correction is only right near the pose it was made in)
		const float Angle = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(FVector3f::DotProduct(KeyDirections[K], Direction), -1.f, 1.f)));
		const float W = float(Raw[K] / Sum) * (1.f - FMath::SmoothStep(FarFromDeg, FarToDeg, Angle));
		OutWeights[K] = W < 0.01f ? 0.f : W;
	}
}

void MwhOutfitFit::MakePoseCorrectives(const FTopology& Topology, TConstArrayView<TArray<FVector3f>> Positions, TConstArrayView<TArray<FSkelMeshSkinWeightInfo>> Weights,
	const FPoseSet& Poses, const FBodySurface& Body, const FPoseCorrectiveSettings& Settings, FPoseCorrectives& Out, const std::atomic<bool>* Cancel)
{
	Out = FPoseCorrectives();
	const int32 NumLimbs = Poses.Limbs.Num(), NumPoses = Poses.Skin.Num(), NumBones = Poses.Parents.Num();
	const int32 NumLods = FMath::Min3(Positions.Num(), Weights.Num(), Topology.Lods.Num());
	if (!Poses.IsValid() || Poses.RefPosition.Num() != NumBones || NumLimbs == 0 || NumLimbs > 8 || NumLods == 0)
	{
		return;
	}
	// each bone's limb: the limb's first bone and what hangs from it (parents come before their children)
	TArray<int8> LimbOfBone;
	LimbOfBone.Init(INDEX_NONE, NumBones);
	// ... and whether it is the limb's next joint or hangs from that (a forearm, a hand: what the limb's own direction does not place)
	TArray<bool> bPastNext;
	bPastNext.Init(false, NumBones);
	for (int32 B = 0; B < NumBones; ++B)
	{
		const int32 Parent = Poses.Parents[B];
		LimbOfBone[B] = Poses.Parents.IsValidIndex(Parent) ? LimbOfBone[Parent] : int8(INDEX_NONE);
		bPastNext[B] = Poses.Parents.IsValidIndex(Parent) && bPastNext[Parent];
		for (int32 L = 0; L < NumLimbs; ++L)
		{
			if (Poses.Limbs[L].Bone == B)
			{
				LimbOfBone[B] = int8(L);
			}
			if (Poses.Limbs[L].Next == B)
			{
				bPastNext[B] = true;
			}
		}
	}
	// where each limb points in each pose, and whether it is raised there
	TArray<TArray<bool>> bRaised;
	bRaised.SetNum(NumLimbs);
	Out.Directions.SetNum(NumLimbs);
	TArray<bool> bPoseUsed;
	bPoseUsed.Init(false, NumPoses);
	for (int32 L = 0; L < NumLimbs; ++L)
	{
		const FPoseSet::FLimb& Limb = Poses.Limbs[L];
		bRaised[L].Init(false, NumPoses);
		Out.Directions[L].Init(FVector3f(0.f, 0.f, -1.f), NumPoses);
		if (!Poses.Parents.IsValidIndex(Limb.Bone) || !Poses.Parents.IsValidIndex(Limb.Next) || !Poses.Parents.IsValidIndex(Limb.Girdle))
		{
			continue;
		}
		const int32 Trunk = Poses.Parents.IsValidIndex(Poses.Parents[Limb.Girdle]) ? Poses.Parents[Limb.Girdle] : Limb.Girdle;
		for (int32 P = 0; P < NumPoses; ++P)
		{
			const FVector3f Root = FVector3f(Poses.Skin[P][Limb.Bone].TransformPosition(Poses.RefPosition[Limb.Bone]));
			const FVector3f Next = FVector3f(Poses.Skin[P][Limb.Next].TransformPosition(Poses.RefPosition[Limb.Next]));
			Out.Directions[L][P] = LimbDirection(Poses.Skin[P][Trunk], Root, Next);
			bRaised[L][P] = LimbElevation(Out.Directions[L][P]) >= Settings.ElevationFrom;
			bPoseUsed[P] = bPoseUsed[P] || bRaised[L][P];
		}
	}
	// (left from right: along the line between the first two limbs' root joints, whatever the mesh's axes are)
	FVector3f Lateral = FVector3f::ZeroVector, Center = FVector3f::ZeroVector;
	if (NumLimbs >= 2 && Poses.RefPosition.IsValidIndex(Poses.Limbs[0].Bone) && Poses.RefPosition.IsValidIndex(Poses.Limbs[1].Bone))
	{
		Lateral = (Poses.RefPosition[Poses.Limbs[0].Bone] - Poses.RefPosition[Poses.Limbs[1].Bone]).GetSafeNormal();
		Center = (Poses.RefPosition[Poses.Limbs[0].Bone] + Poses.RefPosition[Poses.Limbs[1].Bone]) * 0.5f;
	}
	// per LOD, what does not depend on the pose
	struct FLodWork
	{
		const FTopology::FLod* Lod = nullptr;
		int32 Num = 0;
		TArray<int32> AroundStart, Around;
		/** The cloth's own rims (a cuff, a collar, a hem: not a seam) */
		TArray<bool> bRim;
		/** Per limb and vertex: the share of the vertex's weight on the limb's bones */
		TArray<TArray<float>> Share;
		/** Per vertex: the share of its weight on the bones from a limb's next joint on (a sleeve's forearm). The keys are the limb's directions: they say nothing of
		 *  how the next joint is bent or the forearm twisted, and a move made for one twist is wrong for another, so this cloth takes less of a move, and none past half */
		TArray<float> Past;
		/** Per vertex: the limb whose side it is on and within whose reach it lies (none: INDEX_NONE) */
		TArray<int8> Side;
		TArray<bool> bNear;
		// per pose
		TArray<FVector3f> Posed, Shape, Next, Push, PushNormal;
		/** Per vertex: the distance from the skin under which it is pushed out (the limb's own cloth: its clearance; cloth off the limb: 0, only from under the skin) */
		TArray<float> Mask, Need, From, Extra;
		/** Per triangle: what the middle of the triangle or of one of its long edges lacks of the clearance */
		TArray<float> Lack;
		TArray<bool> bCandidate;
		/** A candidate with no skin within MaxDepthCm of it in the pose; a vertex of a long sleeve that is all the limb's own cloth */
		TArray<bool> bFar, bOwn;
		TArray<bool> bMovedEver;
		/** FPoseCorrectiveSettings::bStack: the vertices that lie under another layer of the cloth, and for each its stack's top (StackTops) */
		TArray<int32> Under, Top;
	};
	TArray<FLodWork> Work;
	Work.SetNum(NumLods);
	for (int32 LodIndex = 0; LodIndex < NumLods; ++LodIndex)
	{
		FLodWork& W = Work[LodIndex];
		const FTopology::FLod& Lod = Topology.Lods[LodIndex];
		const int32 Num = Positions[LodIndex].Num();
		if (Num == 0 || Lod.NumVertices != Num || Weights[LodIndex].Num() != Num || Lod.NeighborStart.Num() != Num + 1 || Lod.bBoundary.Num() != Num)
		{
			continue;
		}
		W.Lod = &Lod;
		W.Num = Num;
		AroundLists(Lod, W.AroundStart, W.Around);
		// the cloth's own rims: the edges that one triangle alone has and no other such edge lies along (a seam's two sides lie along each other: their ends share their places)
		{
			const TArray<int32> GroupOf = GroupOfVertex(Lod);
			TMap<uint64, int32> EdgeUses;
			for (int32 T = 0; T + 2 < Lod.Triangles.Num(); T += 3)
			{
				for (int32 K = 0; K < 3; ++K)
				{
					++EdgeUses.FindOrAdd(EdgeKey(Lod.Triangles[T + K], Lod.Triangles[T + (K + 1) % 3]));
				}
			}
			TMap<uint64, int32> PlaceUses;
			TArray<TPair<int32, int32>> Open;
			for (const TPair<uint64, int32>& Edge : EdgeUses)
			{
				const int32 A = int32(Edge.Key >> 32), B = int32(Edge.Key & 0xffffffffu);
				if (Edge.Value == 1 && GroupOf.IsValidIndex(A) && GroupOf.IsValidIndex(B) && GroupOf[A] != INDEX_NONE && GroupOf[B] != INDEX_NONE)
				{
					++PlaceUses.FindOrAdd(EdgeKey(GroupOf[A], GroupOf[B]));
					Open.Emplace(A, B);
				}
			}
			W.bRim.Init(false, Num);
			for (const TPair<int32, int32>& Edge : Open)
			{
				if (PlaceUses[EdgeKey(GroupOf[Edge.Key], GroupOf[Edge.Value])] == 1)
				{
					// (every vertex at a rim vertex's place is on the rim: where a seam ends at a cuff)
					for (const int32 V : { Edge.Key, Edge.Value })
					{
						for (const int32 U : Lod.Group(GroupOf[V]))
						{
							W.bRim[U] = true;
						}
					}
				}
			}
			if (Settings.bFoldRims)
			{
				// (... and the lines along which the cloth is folded back under itself: an edge, or the two sides of a seam, whose two triangles face opposite ways. A garment
				// made of an outer and an inner sheet has no open edge at all, and its hems were smoothed as the middle of a sheet is: drawn back up the sleeve, each sheet by
				// its own amount)
				constexpr float FoldedUnder = -0.3f;
				auto PlaceOf = [&GroupOf, Num](int32 V) { return GroupOf[V] != INDEX_NONE ? Num + GroupOf[V] : V; };
				TMap<uint64, TPair<FVector3f, int32>> Faces;
				TArray<uint64> Folds;
				const TArray<FVector3f>& At = Positions[LodIndex];
				for (int32 T = 0; T + 2 < Lod.Triangles.Num(); T += 3)
				{
					const int32 A = Lod.Triangles[T], B = Lod.Triangles[T + 1], C = Lod.Triangles[T + 2];
					const FVector3f Normal = FVector3f::CrossProduct(At[C] - At[A], At[B] - At[A]).GetSafeNormal();
					for (int32 K = 0; K < 3; ++K)
					{
						const uint64 Key = EdgeKey(PlaceOf(Lod.Triangles[T + K]), PlaceOf(Lod.Triangles[T + (K + 1) % 3]));
						if (TPair<FVector3f, int32>* Other = Faces.Find(Key))
						{
							if (++Other->Value == 2 && FVector3f::DotProduct(Other->Key, Normal) < FoldedUnder)
							{
								Folds.Add(Key);
							}
						}
						else
						{
							Faces.Add(Key, TPair<FVector3f, int32>(Normal, 1));
						}
					}
				}
				for (const uint64 Key : Folds)
				{
					// (an edge three sheets meet at is a seam, not a fold)
					if (Faces[Key].Value != 2)
					{
						continue;
					}
					for (const int32 Place : { int32(Key >> 32), int32(Key & 0xffffffffu) })
					{
						if (Place < Num)
						{
							W.bRim[Place] = true;
							continue;
						}
						for (const int32 U : Lod.Group(Place - Num))
						{
							W.bRim[U] = true;
						}
					}
				}
			}
		}
		if (Settings.bStack && StackTops(Lod, Body, Positions[LodIndex], W.Top) > 0)
		{
			for (int32 V = 0; V < Num; ++V)
			{
				if (W.Top[V] != V)
				{
					W.Under.Add(V);
				}
			}
		}
		W.Share.SetNum(NumLimbs);
		for (TArray<float>& S : W.Share)
		{
			S.Init(0.f, Num);
		}
		W.Side.Init(INDEX_NONE, Num);
		W.bNear.Init(false, Num);
		W.Past.Init(0.f, Num);
		for (int32 V = 0; V < Num; ++V)
		{
			const FSkelMeshSkinWeightInfo& Info = Weights[LodIndex][V];
			for (int32 I = 0; I < MAX_TOTAL_INFLUENCES && Info.Weights[I] > 0; ++I)
			{
				if (LimbOfBone.IsValidIndex(Info.Bones[I]) && LimbOfBone[Info.Bones[I]] != INDEX_NONE)
				{
					W.Share[LimbOfBone[Info.Bones[I]]][V] += Info.Weights[I] / 255.f;
					W.Past[V] += bPastNext[Info.Bones[I]] ? Info.Weights[I] / 255.f : 0.f;
				}
			}
			const float Across = FVector3f::DotProduct(Positions[LodIndex][V] - Center, Lateral);
			for (int32 L = 0; L < NumLimbs; ++L)
			{
				const FPoseSet::FLimb& Limb = Poses.Limbs[L];
				if (!Poses.RefPosition.IsValidIndex(Limb.Bone) || !Poses.RefPosition.IsValidIndex(Limb.Next))
				{
					continue;
				}
				const FVector3f Root = Poses.RefPosition[Limb.Bone];
				const bool bSide = Lateral.IsZero() || Across * FVector3f::DotProduct(Root - Center, Lateral) > 0.f;
				if (bSide)
				{
					W.Side[V] = int8(L);
					W.bNear[V] = FVector3f::Dist(Positions[LodIndex][V], Root) < Settings.Reach * FVector3f::Dist(Poses.RefPosition[Limb.Next], Root);
				}
			}
		}
		W.bMovedEver.Init(false, Num);
		Out.Lods.SetNum(NumLods);
		Out.Lods[LodIndex].Keys.SetNum(NumLimbs);
		for (TArray<FPoseCorrectives::FKey>& Keys : Out.Lods[LodIndex].Keys)
		{
			Keys.SetNum(NumPoses);
		}
	}
	// (a garment with no cloth on a limb, trousers for the arms, has nothing to correct)
	bool bLimbCloth = false;
	for (const FLodWork& W : Work)
	{
		for (int32 V = 0; V < W.Num && !bLimbCloth; ++V)
		{
			bLimbCloth = W.Side[V] != INDEX_NONE && W.Share[W.Side[V]][V] > Settings.LimbShare;
		}
	}
	if (Out.Lods.IsEmpty() || !bLimbCloth)
	{
		Out.Lods.Reset();
		return;
	}
	// A sleeve that ends before the limb's next joint (a T-shirt's) hangs free round the limb: it is kept just out of the skin. One that goes past the joint is drawn
	// onto the limb by a raise and stands off it by the whole clearance (the flesh of a heavy arm comes through it otherwise).
	TArray<bool> bShort;
	bShort.Init(false, NumLimbs);
	for (int32 L = 0; L < NumLimbs && Work[0].Lod; ++L)
	{
		const FPoseSet::FLimb& Limb = Poses.Limbs[L];
		if (!Poses.RefPosition.IsValidIndex(Limb.Bone) || !Poses.RefPosition.IsValidIndex(Limb.Next))
		{
			continue;
		}
		const FVector3f Root = Poses.RefPosition[Limb.Bone], Along = Poses.RefPosition[Limb.Next] - Root;
		float Reach = 0.f;
		for (int32 V = 0; V < Work[0].Num; ++V)
		{
			if (Work[0].Side[V] == L && Work[0].Share[L][V] > 0.5f)
			{
				Reach = FMath::Max(Reach, FVector3f::DotProduct(Positions[0][V] - Root, Along) / FMath::Max(Along.SizeSquared(), UE_SMALL_NUMBER));
			}
		}
		bShort[L] = Reach < Settings.ShortLimb;
	}
	// the body under the limbs' cloth: only its triangles near that cloth in the rest pose are posed (the skin under a sleeve stays near it)
	FBodySurface BodyPart;
	if (Settings.bPush)
	{
		FBox3f ClothBox(ForceInit);
		for (int32 LodIndex = 0; LodIndex < NumLods; ++LodIndex)
		{
			const FLodWork& W = Work[LodIndex];
			for (int32 V = 0; V < W.Num; ++V)
			{
				const int32 L = W.Side[V];
				if (L != INDEX_NONE && (W.bNear[V] || W.Share[L][V] > Settings.LimbShare))
				{
					ClothBox += Positions[LodIndex][V];
				}
			}
		}
		if (ClothBox.IsValid)
		{
			Body.MakePart(ClothBox.ExpandBy(12.f), BodyPart);
		}
	}
	constexpr int32 Chunk = 512;
	for (int32 P = 0; P < NumPoses; ++P)
	{
		if (Cancel && Cancel->load(std::memory_order_relaxed))
		{
			// (nobody waits for them any more: a newer fit's are wanted)
			Out = FPoseCorrectives();
			return;
		}
		if (!bPoseUsed[P])
		{
			continue;
		}
		const TArray<FMatrix44f>& Skin = Poses.Skin[P];
		FBox3f CandidateBox(ForceInit);
		for (int32 LodIndex = 0; LodIndex < NumLods; ++LodIndex)
		{
			FLodWork& W = Work[LodIndex];
			if (!W.Lod)
			{
				continue;
			}
			const int32 Num = W.Num;
			const TArray<FVector3f>& Rest = Positions[LodIndex];
			const TArray<FSkelMeshSkinWeightInfo>& LodWeights = Weights[LodIndex];
			W.Posed.SetNumUninitialized(Num);
			ParallelChunks(Num, Chunk, [&](int32 V)
				{
					const FSkelMeshSkinWeightInfo& Info = LodWeights[V];
					FVector3f Sum = FVector3f::ZeroVector;
					for (int32 I = 0; I < MAX_TOTAL_INFLUENCES && Info.Weights[I] > 0; ++I)
					{
						if (Skin.IsValidIndex(Info.Bones[I]))
						{
							Sum += FVector3f(Skin[Info.Bones[I]].TransformPosition(Rest[V])) * (Info.Weights[I] / 255.f);
						}
					}
					W.Posed[V] = Sum;
				});
			W.Shape = W.Posed;
			W.Mask.Init(0.f, Num);
			if (Settings.bSmooth)
			{
				// the strained edges of a raised limb's cloth
				for (int32 V = 0; V < Num; ++V)
				{
					const int32 L = W.Side[V];
					if (L == INDEX_NONE || !bRaised[L][P] || !W.bNear[V])
					{
						continue;
					}
					for (int32 A = W.Lod->NeighborStart[V]; A < W.Lod->NeighborStart[V + 1]; ++A)
					{
						const int32 U = W.Lod->Neighbors[A];
						if (U <= V || W.Side[U] != L || !W.bNear[U] || (W.Share[L][V] <= Settings.LimbShare && W.Share[L][U] <= Settings.LimbShare))
						{
							continue;
						}
						const float RestLength = FVector3f::Dist(Rest[V], Rest[U]);
						if (RestLength < Settings.MinEdgeCm)
						{
							continue;
						}
						const float Ratio = FVector3f::Dist(W.Posed[V], W.Posed[U]) / RestLength;
						if (Ratio > Settings.StretchMax || Ratio < Settings.ShrinkMin)
						{
							W.Mask[V] = 1.f;
							W.Mask[U] = 1.f;
						}
					}
				}
				// rings round them (the last ring half as much), across the seams
				TArray<int32> Grown;
				for (int32 Ring = 0; Ring < Settings.Rings; ++Ring)
				{
					Grown.Reset();
					for (int32 V = 0; V < Num; ++V)
					{
						if (W.Mask[V] > 0.f)
						{
							continue;
						}
						for (int32 A = W.AroundStart[V]; A < W.AroundStart[V + 1]; ++A)
						{
							if (W.Mask[W.Around[A]] > 0.f)
							{
								Grown.Add(V);
								break;
							}
						}
					}
					for (const int32 V : Grown)
					{
						W.Mask[V] = Ring + 1 < Settings.Rings ? 1.f : 0.5f;
					}
				}
				// the cloth's own rims and the ring next to one move half as much; a rim that is not the limb's own cloth (a collar next to the shoulder) stays
				int32 Smoothed = 0;
				for (int32 V = 0; V < Num; ++V)
				{
					if (W.Mask[V] > 0.f && W.bRim[V] && (W.Side[V] == INDEX_NONE || W.Share[W.Side[V]][V] <= Settings.LimbShare))
					{
						W.Mask[V] = 0.f;
					}
					if (W.Mask[V] <= 0.f)
					{
						continue;
					}
					++Smoothed;
					bool bAtRim = W.bRim[V];
					for (int32 A = W.AroundStart[V]; !bAtRim && A < W.AroundStart[V + 1]; ++A)
					{
						bAtRim = W.bRim[W.Around[A]];
					}
					W.Mask[V] *= bAtRim ? 0.5f : 1.f;
				}
				Out.Smoothed += LodIndex == 0 ? Smoothed : 0;
				W.Next.SetNumUninitialized(Num);
				for (int32 Pass = 0; Pass < Settings.SmoothPasses && Smoothed > 0; ++Pass)
				{
					ParallelChunks(Num, Chunk, [&](int32 V)
						{
							W.Next[V] = W.Shape[V];
							if (W.Mask[V] <= 0.f)
							{
								return;
							}
							// (a rim's vertex moves along its rim only, to its rim neighbours' average: the whole average would pull the rim in and the opening would shrink)
							FVector3f Sum = FVector3f::ZeroVector;
							int32 Count = 0;
							for (int32 A = W.AroundStart[V]; A < W.AroundStart[V + 1]; ++A)
							{
								if (!W.bRim[V] || W.bRim[W.Around[A]])
								{
									Sum += W.Shape[W.Around[A]];
									++Count;
								}
							}
							if (Count > 0)
							{
								W.Next[V] += (Sum / float(Count) - W.Shape[V]) * (0.5f * W.Mask[V]);
							}
						});
					// (a layer under another moves as the one over it: smoothed each for itself, the sheets of a hem's fold went by different amounts and through each other)
					for (const int32 V : W.Under)
					{
						W.Next[V] = W.Posed[V] + (W.Next[W.Top[V]] - W.Posed[W.Top[V]]);
					}
					Swap(W.Shape, W.Next);
				}
			}
			// the vertices that may be pushed out of the posed body: a raised limb's cloth, and what was smoothed
			W.bCandidate.Init(false, Num);
			for (int32 V = 0; V < Num; ++V)
			{
				const int32 L = W.Side[V];
				if (W.Past[V] < Settings.PastTo && (W.Mask[V] > 0.f || (L != INDEX_NONE && bRaised[L][P] && W.Share[L][V] > Settings.LimbShare)))
				{
					W.bCandidate[V] = true;
					CandidateBox += W.Shape[V];
				}
			}
		}
		FBodySurface PosedBody;
		if (Settings.bPush && CandidateBox.IsValid)
		{
			BodyPart.MakePosed(Skin, CandidateBox.ExpandBy(Settings.MaxDepthCm + 2.f), PosedBody);
		}
		for (int32 LodIndex = 0; LodIndex < NumLods; ++LodIndex)
		{
			FLodWork& W = Work[LodIndex];
			if (!W.Lod)
			{
				continue;
			}
			const int32 Num = W.Num;
			if (PosedBody.IsValid())
			{
				W.Need.Init(0.f, Num);
				W.From.Init(0.f, Num);
				W.bFar.Init(false, Num);
				W.bOwn.Init(false, Num);
				W.PushNormal.Init(FVector3f::ZeroVector, Num);
				ParallelChunks(Num, Chunk, [&](int32 V)
					{
						int32 Triangle;
						FVector3f Bary;
						if (!W.bCandidate[V] || !PosedBody.ClosestPoint(W.Shape[V], Triangle, Bary))
						{
							return;
						}
						// (cloth with no skin near it is left alone: the plane of a triangle that lies a hand's breadth away says nothing about it)
						const FVector3f Offset = W.Shape[V] - PosedBody.PointAt(Triangle, Bary);
						if (Offset.SizeSquared() > FMath::Square(Settings.MaxDepthCm))
						{
							W.bFar[V] = true;
							return;
						}
						W.PushNormal[V] = PosedBody.TriangleNormal(Triangle);
						const float Along = FVector3f::DotProduct(Offset, W.PushNormal[V]);
						// (the limb's own cloth keeps the whole clearance. Cloth with a little of its weight on the limb moves only where it is under the skin, and then to
						// SkinClearanceCm outside it: a bodice lies within millimetres of the skin all over, and one that is lifted off it wherever it is near comes
						// through the collar that lies on it. Cloth with none of its weight on the limb, a bodice's chest, the hem under a collar's rib, is not pushed
						// for where it lies at all: in a shrug that hem lies under the skin, and brought out it stands in front of the rib, whose rim does not move.
						// It only gets back what the smoothing took from it, below. The push comes in over the first twentieth of the limb's weight)
						const int32 L = W.Side[V];
						const float Limb = L != INDEX_NONE && bRaised[L][P] ? FMath::Clamp((W.Share[L][V] - Settings.LimbShare) / 0.1f, 0.f, 1.f) : 0.f;
						const float Whole = L != INDEX_NONE && bShort[L] ? FMath::Min(Settings.ShortClearanceCm, Settings.ClearanceCm) : Settings.ClearanceCm;
						const float Clearance = FMath::Lerp(FMath::Min(Settings.SkinClearanceCm, Whole), Whole, Limb);
						W.From[V] = Clearance * Limb;
						W.bOwn[V] = Limb >= 1.f && !bShort[L];
						W.Need[V] = Along < W.From[V] && Along > -Settings.MaxDepthCm ? (Clearance - Along) * FMath::Min(Limb * 2.f, 1.f) : 0.f;
						if (W.Need[V] > 0.f && PosedBody.ClosestPoint(W.Shape[V] + W.PushNormal[V] * W.Need[V], Triangle, Bary))
						{
							// (between skins, in an armpit, the cloth cannot stand the whole clearance off every one: pushed off the one it comes too near the next, its
							// neighbour is pushed back, and the cloth between a thin arm and the trunk tore into folds. It goes only as far as that brings it further from
							// the skin nearest to it: all the way in the open, not at all in the hollow, where the smoothed shape is the better one)
							const FVector3f Pushed = W.Shape[V] + W.PushNormal[V] * W.Need[V];
							const float There = FVector3f::DotProduct(Pushed - PosedBody.PointAt(Triangle, Bary), PosedBody.TriangleNormal(Triangle));
							W.Need[V] = FMath::Clamp(There - Along, 0.f, W.Need[V]);
						}
						if (Limb < 1.f && W.Mask[V] > 0.f && PosedBody.ClosestPoint(W.Posed[V], Triangle, Bary))
						{
							// (... and the smoothing does not bring it nearer the skin than the pose had it: the flesh a raise moves, a breast, a chest's muscle, stands
							// further out than the baked pose's skin, and showed through a bodice the smoothing had drawn 2 cm in)
							const float Before = FVector3f::DotProduct(W.Posed[V] - PosedBody.PointAt(Triangle, Bary), PosedBody.TriangleNormal(Triangle));
							W.Need[V] = FMath::Max(W.Need[V], (FMath::Min(Before, Settings.ClearanceCm) - Along) * (1.f - Limb));
						}
					});
				for (int32 V = 0; LodIndex == 0 && V < Num; ++V)
				{
					Out.Far += W.bFar[V] ? 1 : 0;
				}
				// (a long triangle's face lies nearer a round arm than its corners do, and under the skin where they are clear of it: the skin of a heavy arm shows as a
				// spot in the middle of a sleeve's triangle. Where the middle of a long edge of the limb's own cloth, or of a triangle with one, lies under the skin, its
				// corners go out by what brings it out. Only there: with the whole clearance asked of every middle the cloth is pushed twice and folds)
				const TArray<int32>& Triangles = W.Lod->Triangles;
				const int32 NumTriangles = Settings.SampleEdgeCm > 0.f ? Triangles.Num() / 3 : 0;
				W.Lack.Init(0.f, NumTriangles);
				ParallelChunks(NumTriangles, Chunk, [&](int32 T)
					{
						const int32 Corner[3] = { Triangles[T * 3], Triangles[T * 3 + 1], Triangles[T * 3 + 2] };
						if (!W.bOwn[Corner[0]] || !W.bOwn[Corner[1]] || !W.bOwn[Corner[2]])
						{
							return;
						}
						const FVector3f At[3] = { W.Shape[Corner[0]] + W.PushNormal[Corner[0]] * W.Need[Corner[0]], W.Shape[Corner[1]] + W.PushNormal[Corner[1]] * W.Need[Corner[1]],
							W.Shape[Corner[2]] + W.PushNormal[Corner[2]] * W.Need[Corner[2]] };
						auto Sample = [&W, &PosedBody, &Settings, T](const FVector3f& P)
						{
							int32 Triangle;
							FVector3f Bary;
							if (PosedBody.ClosestPoint(P, Triangle, Bary))
							{
								const FVector3f Offset = P - PosedBody.PointAt(Triangle, Bary);
								const float Along = FVector3f::DotProduct(Offset, PosedBody.TriangleNormal(Triangle));
								if (Along < 0.f && Offset.SizeSquared() <= FMath::Square(Settings.MaxDepthCm))
								{
									W.Lack[T] = FMath::Max(W.Lack[T], Settings.SkinClearanceCm - Along);
								}
							}
						};
						bool bLong = false;
						for (int32 K = 0; K < 3; ++K)
						{
							if (FVector3f::Dist(At[K], At[(K + 1) % 3]) > Settings.SampleEdgeCm)
							{
								bLong = true;
								Sample((At[K] + At[(K + 1) % 3]) * 0.5f);
							}
						}
						if (bLong)
						{
							Sample((At[0] + At[1] + At[2]) / 3.f);
						}
					});
				W.Extra.Init(0.f, Num);
				for (int32 T = 0; T < NumTriangles; ++T)
				{
					for (int32 K = 0; W.Lack[T] > 0.f && K < 3; ++K)
					{
						W.Extra[Triangles[T * 3 + K]] = FMath::Max(W.Extra[Triangles[T * 3 + K]], W.Lack[T]);
					}
				}
				for (int32 V = 0; V < Num; ++V)
				{
					W.Need[V] += W.Extra[V];
				}
				// (where the pushes of neighbours point against each other, the cloth is between two skins: it is pushed less, there)
				if (Settings.PushCoherenceTo > Settings.PushCoherenceFrom)
				{
					TArray<float> Scale;
					for (int32 Round = 0; Round < 2; ++Round)
					{
						Scale.Init(1.f, Num);
						ParallelChunks(Num, Chunk, [&](int32 V)
							{
								if (W.Need[V] <= 0.f)
								{
									return;
								}
								float Lowest = 1.f;
								for (int32 A = W.AroundStart[V]; A < W.AroundStart[V + 1]; ++A)
								{
									const int32 U = W.Around[A];
									if (W.Need[U] > 0.f)
									{
										Lowest = FMath::Min(Lowest, FVector3f::DotProduct(W.PushNormal[V], W.PushNormal[U]));
									}
								}
								Scale[V] = FMath::SmoothStep(Settings.PushCoherenceFrom, Settings.PushCoherenceTo, Lowest);
							});
						for (int32 V = 0; V < Num; ++V)
						{
							W.Need[V] *= Scale[V];
						}
					}
				}
				// (a layer of cloth over another goes out at least as far as the one under it: twice, for a stack of three)
				for (int32 Pass = 0; Pass < 2 && W.Lod->LayerPartner.Num() == Num; ++Pass)
				{
					for (int32 V = 0; V < Num; ++V)
					{
						const int32 Under = W.Lod->LayerPartner[V];
						if (W.bCandidate[V] && Under != INDEX_NONE && W.Need[Under] > W.Need[V])
						{
							W.PushNormal[V] = W.Need[V] > 0.f ? W.PushNormal[V] : W.PushNormal[Under];
							W.Need[V] = W.Need[Under];
						}
					}
				}
				int32 Pushed = 0;
				W.Push.SetNumUninitialized(Num);
				for (int32 V = 0; V < Num; ++V)
				{
					W.Push[V] = W.PushNormal[V] * W.Need[V];
					Pushed += W.Need[V] > 0.f ? 1 : 0;
				}
				Out.Pushed += LodIndex == 0 ? Pushed : 0;
				W.Next.SetNumUninitialized(Num);
				for (int32 Pass = 0; Pass < Settings.PushPasses && Pushed > 0; ++Pass)
				{
					ParallelChunks(Num, Chunk, [&](int32 V)
						{
							W.Next[V] = W.Push[V];
							const int32 Count = W.AroundStart[V + 1] - W.AroundStart[V];
							if (!W.bCandidate[V] || Count == 0)
							{
								return;
							}
							FVector3f Sum = FVector3f::ZeroVector;
							for (int32 A = W.AroundStart[V]; A < W.AroundStart[V + 1]; ++A)
							{
								Sum += W.Push[W.Around[A]];
							}
							FVector3f Smooth = W.Push[V] + (Sum / float(Count) - W.Push[V]) * 0.5f;
							// (never under what the vertex needs along its own direction)
							Smooth += W.PushNormal[V] * FMath::Max(W.Need[V] - FVector3f::DotProduct(Smooth, W.PushNormal[V]), 0.f);
							W.Next[V] = Smooth;
						});
					Swap(W.Push, W.Next);
				}
				for (int32 V = 0; V < Num && Pushed > 0; ++V)
				{
					W.Shape[V] += W.Push[V];
				}
			}
			// (the whole move of a layer under another, the push off the skin too, is its top's)
			for (const int32 V : W.Under)
			{
				W.Shape[V] = W.Posed[V] + (W.Shape[W.Top[V]] - W.Posed[W.Top[V]]);
			}
			// the moves, in the rest pose: through the inverse of each vertex's blended bone matrix
			const TArray<FSkelMeshSkinWeightInfo>& LodWeights = Weights[LodIndex];
			for (int32 V = 0; V < Num; ++V)
			{
				// (a layer under another: as much of the move as its top keeps)
				const int32 Leads = W.Under.IsEmpty() ? V : W.Top[V];
				const int32 L = W.Side[Leads];
				// (less of the move, and past PastTo none, for cloth that hangs from the limb's next joint: see FLodWork::Past)
				const FVector3f Move = (W.Shape[V] - W.Posed[V]) * (1.f - FMath::SmoothStep(Settings.PastFrom, Settings.PastTo, W.Past[Leads]));
				const float Length = Move.Size();
				if (L == INDEX_NONE || !bRaised[L][P] || Length < Settings.MinMoveCm)
				{
					continue;
				}
				FMatrix44f Blend(ForceInitToZero);
				const FSkelMeshSkinWeightInfo& Info = LodWeights[V];
				for (int32 I = 0; I < MAX_TOTAL_INFLUENCES && Info.Weights[I] > 0; ++I)
				{
					if (Skin.IsValidIndex(Info.Bones[I]))
					{
						Blend += Skin[Info.Bones[I]] * (Info.Weights[I] / 255.f);
					}
				}
				if (FMath::Abs(Blend.RotDeterminant()) < 1.e-4f)
				{
					continue;
				}
				FVector3f RestMove = FVector3f(Blend.Inverse().TransformVector(Move));
				const float RestLength = RestMove.Size();
				if (RestLength > Settings.MaxRestGain * Length)
				{
					RestMove *= Settings.MaxRestGain * Length / RestLength;
				}
				FPoseCorrectives::FKey& Key = Out.Lods[LodIndex].Keys[L][P];
				Key.Vertices.Add(V);
				Key.Moves.Add(RestMove);
				if (LodIndex == 0)
				{
					W.bMovedEver[V] = true;
					Out.MaxMoveCm = FMath::Max(Out.MaxMoveCm, Length);
					Out.MaxRestMoveCm = FMath::Max(Out.MaxRestMoveCm, RestMove.Size());
				}
			}
		}
		++Out.Poses;
	}
	for (const bool bMoved : Work[0].bMovedEver)
	{
		Out.Moved += bMoved ? 1 : 0;
	}
}

int32 MwhOutfitFit::TuckUnder(const FBodySurface& Body, TConstArrayView<FVector3f> Outer, float MarginCm, float FloorCm, float SlopePerCm, TArray<FVector3f>& Positions, float* OutMostCm,
	float ReachCm)
{
	// Per vertex: the body's closest point and normal, how far out along it the vertex lies, and how far the outer garment lies in the same column (its
	// vertices within ColumnCm of the line along the normal, the innermost of them): where the outer garment covers the vertex, the vertex is kept MarginCm
	// inside it, never nearer the skin than FloorCm (where the outer garment itself lies nearer than that, the vertex stays where it is)
	constexpr float ColumnCm = 1.2f;
	if (Outer.IsEmpty() || Positions.IsEmpty())
	{
		return 0;
	}
	TArray<int32> All;
	All.SetNumUninitialized(Outer.Num());
	for (int32 Index = 0; Index < Outer.Num(); ++Index)
	{
		All[Index] = Index;
	}
	const FVertexGrid Grid(Outer, All, 2.5f);
	// (the column is looked through in steps of 2 x HalfStepCm along the normal: the grid's cells round a step's middle hold all of the step, ColumnCm wide)
	constexpr float HalfStepCm = 2.f;
	// (first each vertex's need and its room, then the need spread to the vertices round it, fading over SpreadCm, or as far as SlopePerCm takes a larger move: a vertex next to a
	// moved one goes in a little with it, so the edge of what moved does not stand through the outer garment as specks, a boot's collar under a cuff, and a skirt has no ledge there)
	constexpr float SpreadCm = 2.f;
	const bool bSlope = SlopePerCm > 0.f;
	TArray<float> Moved, Room;
	TArray<FVector3f> Normal;
	Moved.Init(0.f, Positions.Num());
	Room.Init(0.f, Positions.Num());
	Normal.Init(FVector3f::ZeroVector, Positions.Num());
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			int32 Triangle;
			FVector3f Bary;
			const FVector3f P = Positions[Vertex];
			if (!Body.ClosestPoint(P, Triangle, Bary))
			{
				return;
			}
			const FVector3f N = Body.TriangleNormal(Triangle);
			const FVector3f B = Body.PointAt(Triangle, Bary);
			const float Along = FVector3f::DotProduct(P - B, N);
			if ((Along > ReachCm && !bSlope) || Along < -2.f)
			{
				return;
			}
			Normal[Vertex] = N;
			Room[Vertex] = FMath::Max(0.f, Along - FloorCm);
			if (Along > ReachCm)
			{
				return;   // (cloth that far off the skin has no need of its own: it goes with the cloth round it)
			}
			// (from the skin out: the first step that meets the outer garment has its innermost vertex; one more than MarginCm outside this vertex asks nothing of it)
			const float To = Along + MarginCm;
			float Innermost = TNumericLimits<float>::Max();
			for (float Middle = FloorCm + HalfStepCm; Middle - HalfStepCm < To && Innermost > Middle - HalfStepCm; Middle += 2.f * HalfStepCm)
			{
				Grid.ForNear(B + N * Middle, [&](int32 U)
					{
						const FVector3f V = Outer[U] - B;
						const float OuterAlong = FVector3f::DotProduct(V, N);
						if (OuterAlong < FloorCm || OuterAlong > To)
						{
							return;
						}
						if ((V - N * OuterAlong).SizeSquared() < ColumnCm * ColumnCm)
						{
							Innermost = FMath::Min(Innermost, OuterAlong);
						}
					});
			}
			if (Innermost == TNumericLimits<float>::Max())
			{
				return;
			}
			const float Want = FMath::Max(FloorCm, Innermost - MarginCm);
			if (Along > Want)
			{
				Moved[Vertex] = Along - Want;
			}
		});
	TArray<int32> Needing;
	for (int32 Vertex = 0; Vertex < Moved.Num(); ++Vertex)
	{
		if (Moved[Vertex] > 0.f)
		{
			Needing.Add(Vertex);
		}
	}
	if (!Needing.IsEmpty())
	{
		auto FadeOf = [&](int32 U) { return bSlope ? FMath::Max(SpreadCm, Moved[U] / SlopePerCm) : SpreadCm; };
		float Widest = SpreadCm;
		for (const int32 U : Needing)
		{
			Widest = FMath::Max(Widest, FadeOf(U));
		}
		const FVertexGrid Near(Positions, Needing, Widest);
		TArray<float> Spread = Moved;
		TArray<FVector3f> Way = Normal;
		ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
			{
				if (Normal[Vertex].IsNearlyZero())
				{
					return;
				}
				float Best = Moved[Vertex];
				FVector3f Ways = FVector3f::ZeroVector;
				Near.ForNear(Positions[Vertex], [&](int32 U)
					{
						const float D = FVector3f::Dist(Positions[U], Positions[Vertex]);
						const float Fade = FadeOf(U);
						if (D < Fade)
						{
							const float Along = Moved[U] * (1.f - D / Fade);
							Best = FMath::Max(Best, Along);
							Ways += Normal[U] * Along;
						}
					});
				Spread[Vertex] = FMath::Min(Best, FMath::Max(Room[Vertex], Moved[Vertex]));
				if (bSlope && Best > Moved[Vertex])
				{
					// (a vertex that goes along goes the way of the ones it follows: its own closest skin may be the other leg's)
					const float Own = Moved[Vertex] / Best;
					Way[Vertex] = (Ways.GetSafeNormal() * (1.f - Own) + Normal[Vertex] * Own).GetSafeNormal();
				}
			});
		Moved = MoveTemp(Spread);
		for (int32 Vertex = 0; Vertex < Moved.Num(); ++Vertex)
		{
			Positions[Vertex] -= Way[Vertex] * Moved[Vertex];
		}
	}
	int32 Count = 0;
	float Most = 0.f;
	for (const float M : Moved)
	{
		Count += M > 0.f ? 1 : 0;
		Most = FMath::Max(Most, M);
	}
	if (OutMostCm)
	{
		*OutMostCm = Most;
	}
	return Count;
}

namespace MwhOutfitFit
{
namespace
{
	/** A vertex over the body: the point of the skin under it, the normal there, and how far out along it the vertex lies */
	struct FOverBody
	{
		FVector3f Skin = FVector3f::ZeroVector;
		FVector3f Normal = FVector3f::ZeroVector;
		float Along = 0.f;
		bool bThere = false;
	};

	FOverBody OverBody(const FBodySurface& Body, const FVector3f& P)
	{
		FOverBody Out;
		int32 Triangle;
		FVector3f Bary;
		if (Body.ClosestPoint(P, Triangle, Bary))
		{
			Out.Skin = Body.PointAt(Triangle, Bary);
			Out.Normal = Body.TriangleNormal(Triangle);
			Out.Along = FVector3f::DotProduct(P - Out.Skin, Out.Normal);
			Out.bThere = Out.Along > -2.f && Out.Along < 8.f;
		}
		return Out;
	}

	TArray<int32> EveryIndex(int32 Num)
	{
		TArray<int32> All;
		All.SetNumUninitialized(Num);
		for (int32 Index = 0; Index < Num; ++Index)
		{
			All[Index] = Index;
		}
		return All;
	}

	/** The outermost (or innermost) of Others in the vertex's column, within SideCm of the line along the normal and From..To out along it; false: none */
	bool InColumn(const FVertexGrid& Grid, TConstArrayView<FVector3f> Others, const FOverBody& At, const FVector3f& P, float SideCm, float From, float To, bool bOutermost, float& Out)
	{
		bool bFound = false;
		Grid.ForNear(P, [&](int32 U)
			{
				const FVector3f V = Others[U] - At.Skin;
				const float Along = FVector3f::DotProduct(V, At.Normal);
				if (Along < From || Along > To || (V - At.Normal * Along).SizeSquared() > SideCm * SideCm)
				{
					return;
				}
				if (!bFound || (bOutermost ? Along > Out : Along < Out))
				{
					Out = Along;
					bFound = true;
				}
			});
		return bFound;
	}

	/** The way out of the garment under P by that garment's own surface: the mean of its normals round P (zero ones left out), and how far along it the outermost of it lies from P within
	 *  SideCm of that line (over 0: it stands out over P); false: none within 3 cm, or faces that look all ways (the rim of a pocket) */
	bool OffCloth(const FVertexGrid& Grid, TConstArrayView<FVector3f> Others, TConstArrayView<FVector3f> Normals, const FVector3f& P, float SideCm, FVector3f& OutWay, float& OutOver)
	{
		constexpr float RoundCm = 3.f;
		FVector3f Sum = FVector3f::ZeroVector;
		float Weights = 0.f;
		Grid.ForNear(P, [&](int32 U)
			{
				const float W = 1.f - FVector3f::DistSquared(Others[U], P) / (RoundCm * RoundCm);
				if (W > 0.f && !Normals[U].IsZero())
				{
					Sum += Normals[U] * W;
					Weights += W;
				}
			});
		if (Weights <= 0.f || Sum.Size() < 0.5f * Weights)
		{
			return false;
		}
		OutWay = Sum.GetSafeNormal();
		bool bFound = false;
		Grid.ForNear(P, [&](int32 U)
			{
				const FVector3f V = Others[U] - P;
				const float Along = FVector3f::DotProduct(V, OutWay);
				if (Normals[U].IsZero() || FMath::Abs(Along) > RoundCm || (V - OutWay * Along).SizeSquared() > SideCm * SideCm || (bFound && Along <= OutOver))
				{
					return;
				}
				OutOver = Along;
				bFound = true;
			});
		return bFound;
	}
}
}

int32 MwhOutfitFit::LiftOver(const FBodySurface& Body, TConstArrayView<FVector3f> Inner, float GapCm, float MostCm, TArray<FVector3f>& Positions, float* OutMostCm, float SpreadCm,
	float MeanCm, float TogetherCm, TConstArrayView<int32> StackTop, TConstArrayView<FVector3f> InnerNormals, int32 Rounds, TConstArrayView<int32> Outermost, float RoundsMostCm)
{
	constexpr float SideCm = 1.5f, OverCm = 2.5f;
	// (the grid's cells are as wide as the reach: under 1 cm they would be many and the cloth round a lifted vertex would stand as a step)
	SpreadCm = FMath::Max(SpreadCm, 1.f);
	const bool bMean = MeanCm > 0.f;
	MeanCm = bMean ? FMath::Max(MeanCm, 1.f) : 0.f;
	// (the lift is held for HoldCm round a vertex that needs it, then falls over FallCm)
	const float HoldCm = 0.5f * MeanCm;
	const float FallCm = bMean ? 2.f * MeanCm : SpreadCm;
	const float ReachCm = HoldCm + FallCm;
	if (Inner.IsEmpty() || Positions.IsEmpty())
	{
		return 0;
	}
	const FVertexGrid Grid(Inner, EveryIndex(Inner.Num()), 3.f);
	// (by the garment's own surface it goes further: under a belly 2 to 3 cm of it stood in front of the hem)
	const bool bOffCloth = InnerNormals.Num() == Inner.Num();
	constexpr float ClothMostCm = 3.5f, ClothNearCm = 1.5f, ClothFarCm = 3.f;
	TArray<FOverBody> At;
	TArray<float> Need;
	At.SetNum(Positions.Num());
	Need.Init(0.f, Positions.Num());
	// (the grid's cells are 3 cm and a look goes one cell on: a vertex 6 cm outside the inner garment's box meets none of it, a hood and the shoulders of every top)
	const FBox3f CanMeet = FBox3f(Inner.GetData(), Inner.Num()).ExpandBy(6.f);
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			if (!CanMeet.IsInside(Positions[Vertex]))
			{
				return;
			}
			At[Vertex] = OverBody(Body, Positions[Vertex]);
			float Top = 0.f;
			// (a later round goes by the cloth's own surface alone: MostCm 0)
			if (MostCm > 0.f && At[Vertex].bThere && InColumn(Grid, Inner, At[Vertex], Positions[Vertex], SideCm, 0.f, At[Vertex].Along + OverCm, true, Top))
			{
				Need[Vertex] = FMath::Clamp(Top + GapCm - At[Vertex].Along, 0.f, MostCm);
			}
			FVector3f Way;
			float Over = 0.f;
			if (bOffCloth && At[Vertex].bThere && OffCloth(Grid, Inner, InnerNormals, Positions[Vertex], SideCm, Way, Over))
			{
				if (Outermost.Num() != Positions.Num() || Outermost[Vertex] == Vertex)
				{
					Need[Vertex] = FMath::Max(Need[Vertex], FMath::Clamp(Over + GapCm, 0.f, ClothMostCm));
				}
				// (every vertex that near goes its way, whether it needs to or not: the ways of neighbours stay alike)
				At[Vertex].Normal = FMath::Lerp(At[Vertex].Normal, Way, 1.f - FMath::SmoothStep(ClothNearCm, ClothFarCm, -Over)).GetSafeNormal();
			}
		});
	// (a later round, by the cloth's own surface alone, ends where less than a millimetre is left)
	const float LeastCm = MostCm > 0.f ? 0.f : 0.1f;
	TArray<int32> Needing;
	for (int32 Vertex = 0; Vertex < Need.Num(); ++Vertex)
	{
		if (Need[Vertex] > LeastCm)
		{
			Needing.Add(Vertex);
		}
	}
	if (Needing.IsEmpty())
	{
		return 0;
	}
	// (as far as a lift reaches: the vertices outside stay, without a look round them)
	FBox3f Reached(ForceInit);
	for (const int32 Vertex : Needing)
	{
		Reached += Positions[Vertex];
	}
	Reached = Reached.ExpandBy(ReachCm + MeanCm);
	// (what goes along, or is in a mean of what does, needs its place over the body too)
	const FBox3f GoesAlong = Reached.ExpandBy(MeanCm);
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			if (!CanMeet.IsInside(Positions[Vertex]) && GoesAlong.IsInside(Positions[Vertex]))
			{
				At[Vertex] = OverBody(Body, Positions[Vertex]);
			}
		});
	const FVertexGrid Near(Positions, Needing, ReachCm);
	TArray<FVector3f> Moved = Positions;
	TArray<float> Move;
	Move.Init(0.f, Positions.Num());
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			if (!At[Vertex].bThere || !Reached.IsInside(Positions[Vertex]))
			{
				return;
			}
			float Best = Need[Vertex];
			Near.ForNear(Positions[Vertex], [&](int32 U)
				{
					const float D = FVector3f::Dist(Positions[U], Positions[Vertex]);
					if (D < ReachCm && FVector3f::DotProduct(At[U].Normal, At[Vertex].Normal) > 0.5f)
					{
						const float S = FMath::Min(1.f - (D - HoldCm) / FallCm, 1.f);
						Best = FMath::Max(Best, Need[U] * S * (2.f - S));
					}
				});
			Move[Vertex] = Best;
			Moved[Vertex] += At[Vertex].Normal * Best;
		});
	if (bMean)
	{
		TArray<int32> There;
		for (int32 Vertex = 0; Vertex < Positions.Num(); ++Vertex)
		{
			if (At[Vertex].bThere)
			{
				There.Add(Vertex);
			}
		}
		const FVertexGrid Round(Positions, There, MeanCm);
		TArray<float> Mean;
		Mean.Init(0.f, Positions.Num());
		ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
			{
				if (!At[Vertex].bThere || !Reached.IsInside(Positions[Vertex]))
				{
					return;
				}
				// (the vertex itself is among them, at the full weight: the sums are over 0)
				float Weights = 0.f;
				float Lift = 0.f;
				FVector3f Way = FVector3f::ZeroVector;
				Round.ForNear(Positions[Vertex], [&](int32 U)
					{
						const float W = 1.f - FVector3f::DistSquared(Positions[U], Positions[Vertex]) / (MeanCm * MeanCm);
						if (W > 0.f && FVector3f::DotProduct(At[U].Normal, At[Vertex].Normal) > 0.5f)
						{
							Weights += W;
							Lift += W * Move[U];
							Way += At[U].Normal * W;
						}
					});
				if (Lift > 0.f && Weights > 0.f)
				{
					Mean[Vertex] = Lift / Weights;
					Moved[Vertex] = Positions[Vertex] + Way.GetSafeNormal() * Mean[Vertex];
				}
			});
		Move = MoveTemp(Mean);
	}
	// (cycle 8, round 2 of the Hooded Cape: a garment's own layers where they lie on each other go together. Each by its own need and along the normal of the skin nearest to
	// it, the hood's lining came up through its cloth all round the neckline: 286 of 5975 pairs of a vertex and a face of the other layer stood through after the fit, 5
	// without the lift. At a neckline the nearest skin is the neck's for one layer and the shoulder's for the layer 2 mm over it, and a vertex with no skin near stayed)
	if (TogetherCm > 0.f)
	{
		TArray<int32> Lifted;
		for (int32 Vertex = 0; Vertex < Move.Num(); ++Vertex)
		{
			if (Move[Vertex] > 0.f)
			{
				Lifted.Add(Vertex);
			}
		}
		const FVertexGrid Stack(Positions, Lifted, TogetherCm);
		TArray<float> Together;
		Together.Init(0.f, Positions.Num());
		ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
			{
				float Furthest = 0.f;
				FVector3f Heading = FVector3f::ZeroVector;
				Stack.ForNear(Positions[Vertex], [&](int32 U)
					{
						const float Apart = FVector3f::Dist(Positions[U], Positions[Vertex]);
						if (Apart < TogetherCm)
						{
							// (all of it within half the reach, less and less out to the reach; the way: that of those which go furthest)
							const float Share = Move[U] * (1.f - FMath::SmoothStep(0.5f * TogetherCm, TogetherCm, Apart));
							Furthest = FMath::Max(Furthest, Share);
							Heading += At[U].Normal * FMath::Square(Share);
						}
					});
				Together[Vertex] = Furthest;
				Moved[Vertex] = Positions[Vertex] + Heading.GetSafeNormal(1.e-20f) * Furthest;
			});
		Move = MoveTemp(Together);
	}
	if (StackTop.Num() == Positions.Num())
	{
		// (the layers of the cloth as one stack: by the move of the one of its vertices that goes furthest)
		TArray<int32> Furthest;
		Furthest.SetNumUninitialized(Positions.Num());
		for (int32 Vertex = 0; Vertex < Positions.Num(); ++Vertex)
		{
			Furthest[Vertex] = Vertex;
		}
		for (int32 Vertex = 0; Vertex < Positions.Num(); ++Vertex)
		{
			const int32 Top = StackTop[Vertex];
			if (Top != Vertex && Move[Vertex] > Move[Furthest[Top]])
			{
				Furthest[Top] = Vertex;
			}
		}
		for (int32 Vertex = 0; Vertex < Positions.Num(); ++Vertex)
		{
			const int32 From = Furthest[StackTop[Vertex]];
			if (From != Vertex)
			{
				Moved[Vertex] = Positions[Vertex] + (Moved[From] - Positions[From]);
				Move[Vertex] = Move[From];
			}
		}
	}
	const bool bMoreRounds = bOffCloth && Rounds > 1;
	const TArray<FVector3f> Start = bMoreRounds ? Positions : TArray<FVector3f>();
	Positions = MoveTemp(Moved);
	int32 Count = 0;
	float Most = 0.f;
	for (const float M : Move)
	{
		Count += M > 0.f ? 1 : 0;
		Most = FMath::Max(Most, M);
	}
	if (bMoreRounds)
	{
		// (one lift is a mean over the cloth round a vertex: as narrow a strip as a hem under a belly got 1.7 of the 2.4 cm it needed)
		LiftOver(Body, Inner, GapCm, 0.f, Positions, nullptr, SpreadCm, MeanCm, TogetherCm, StackTop, InnerNormals, Rounds - 1, Outermost);
		// (RoundsMostCm: how far all of them take a vertex at most)
		Most = 0.f;
		for (int32 Vertex = 0; Vertex < Positions.Num(); ++Vertex)
		{
			const FVector3f Way = Positions[Vertex] - Start[Vertex];
			float Far = Way.Size();
			if (RoundsMostCm > 0.f && Far > RoundsMostCm)
			{
				Positions[Vertex] = Start[Vertex] + Way * (RoundsMostCm / Far);
				Far = RoundsMostCm;
			}
			Most = FMath::Max(Most, Far);
		}
	}
	if (OutMostCm)
	{
		*OutMostCm = Most;
	}
	return Count;
}

int32 MwhOutfitFit::EvenLift(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Before, int32 Passes, TArray<FVector3f>& Positions, TConstArrayView<int32> Top)
{
	const int32 Num = Positions.Num();
	if (Passes <= 0 || Num == 0 || Before.Num() != Num || Lod.NeighborStart.Num() != Num + 1)
	{
		return 0;
	}
	// (First: the lift's own moves, Far: their lengths, which each vertex keeps)
	TArray<FVector3f> First, Go, Next;
	TArray<float> Far;
	First.SetNumUninitialized(Num);
	Far.SetNumUninitialized(Num);
	bool bLifted = false;
	for (int32 V = 0; V < Num; ++V)
	{
		First[V] = Positions[V] - Before[V];
		Far[V] = First[V].Size();
		bLifted |= Far[V] > 1.e-4f;
	}
	if (!bLifted)
	{
		return 0;
	}
	Go = First;
	Next.SetNumUninitialized(Num);
	const bool bStacks = Top.Num() == Num;
	const int32 NumPlaces = Lod.NumPlaces();
	for (int32 Pass = 0; Pass < Passes; ++Pass)
	{
		ParallelChunks(Num, 256, [&](int32 V)
			{
				const TConstArrayView<int32> Round = Lod.NeighborsOf(V);
				FVector3f Sum = FVector3f::ZeroVector;
				for (const int32 U : Round)
				{
					Sum += Go[U];
				}
				Next[V] = Round.IsEmpty() ? Go[V] : (Go[V] + Sum / float(Round.Num())) * 0.5f;
			});
		// (a seam's two sides share a place and go as one)
		for (int32 P = 0; P < NumPlaces; ++P)
		{
			const TConstArrayView<int32> Same = Lod.Place(P);
			FVector3f Sum = FVector3f::ZeroVector;
			for (const int32 U : Same)
			{
				Sum += Next[U];
			}
			Sum /= float(FMath::Max(Same.Num(), 1));
			for (const int32 U : Same)
			{
				Next[U] = Sum;
			}
		}
		// (as far as the lift took it: the mean of ways that differ is shorter than they are, and the garment under it would come through)
		ParallelChunks(Num, 256, [&](int32 V)
			{
				const float Length = Next[V].Size();
				if (Far[V] > Length)
				{
					Next[V] = Length > 1.e-5f ? Next[V] * (Far[V] / Length) : First[V];
				}
			});
		for (int32 V = 0; bStacks && V < Num; ++V)
		{
			if (Top[V] != V && Top[V] >= 0 && Top[V] < Num)
			{
				Next[V] = Next[Top[V]];
			}
		}
		Swap(Go, Next);
	}
	int32 Changed = 0;
	for (int32 V = 0; V < Num; ++V)
	{
		Changed += FVector3f::DistSquared(Go[V], First[V]) > 1.e-4f ? 1 : 0;
		Positions[V] = Before[V] + Go[V];
	}
	return Changed;
}

void MwhOutfitFit::EvenMove(TConstArrayView<FVector3f> Cooked, float ReachCm, TArray<FVector3f>& Positions)
{
	if (Cooked.Num() != Positions.Num() || Positions.IsEmpty() || ReachCm <= 0.f)
	{
		return;
	}
	const FVertexGrid Near(Cooked, EveryIndex(Cooked.Num()), ReachCm);
	TArray<FVector3f> Even;
	Even.SetNumUninitialized(Positions.Num());
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			FVector3f Way = Positions[Vertex] - Cooked[Vertex];
			float Total = 1.f;
			Near.ForNear(Cooked[Vertex], [&](int32 U)
				{
					const float Share = 1.f - FVector3f::DistSquared(Cooked[U], Cooked[Vertex]) / FMath::Square(ReachCm);
					if (Share > 0.f && U != Vertex)
					{
						Way += (Positions[U] - Cooked[U]) * (Share * Share);
						Total += Share * Share;
					}
				});
			Even[Vertex] = Cooked[Vertex] + Way / Total;
		});
	Positions = MoveTemp(Even);
}

int32 MwhOutfitFit::Untwist(TConstArrayView<uint32> Triangles, TConstArrayView<FVector3f> Cooked, TArray<FVector3f>& Positions, int32* OutLeft, int32 Rounds)
{
	if (OutLeft)
	{
		*OutLeft = 0;
	}
	if (Cooked.Num() != Positions.Num() || Triangles.Num() < 3)
	{
		return 0;
	}
	// (a face stood on its edge is shaded as badly as one turned over: from about 80 degrees off)
	constexpr float Least = 0.17f, Smallest = 1.e-3f, Factor = 0.8f;
	constexpr int32 Passes = 8;
	TArray<int32> Turned;
	auto FindTurned = [&]()
	{
		Turned.Reset();
		for (int32 At = 0; At + 2 < Triangles.Num(); At += 3)
		{
			const int32 A = int32(Triangles[At]), B = int32(Triangles[At + 1]), C = int32(Triangles[At + 2]);
			if (!Cooked.IsValidIndex(A) || !Cooked.IsValidIndex(B) || !Cooked.IsValidIndex(C))
			{
				continue;
			}
			const FVector3f Was = FVector3f::CrossProduct(Cooked[B] - Cooked[A], Cooked[C] - Cooked[A]), Is = FVector3f::CrossProduct(Positions[B] - Positions[A], Positions[C] - Positions[A]);
			const float WasSize = Was.Size(), IsSize = Is.Size();
			if (WasSize > Smallest && IsSize > Smallest && (Was | Is) < Least * WasSize * IsSize)
			{
				Turned.Add(At);
			}
		}
	};
	FindTurned();
	const int32 Found = Turned.Num();
	if (Found == 0)
	{
		return 0;
	}
	// the vertices of one place move as one (the two sides of a seam)
	TMap<FIntVector, int32> Known;
	Known.Reserve(Cooked.Num());
	TArray<int32> NodeOf;
	NodeOf.SetNumUninitialized(Cooked.Num());
	TArray<FVector3f> Way;
	TArray<int32> Count;
	for (int32 V = 0; V < Cooked.Num(); ++V)
	{
		const FVector3f& P = Cooked[V];
		const int32 Node = Known.FindOrAdd(FIntVector(FMath::RoundToInt32(P.X * 200.f), FMath::RoundToInt32(P.Y * 200.f), FMath::RoundToInt32(P.Z * 200.f)), Known.Num());
		if (Node == Way.Num())
		{
			Way.Add(FVector3f::ZeroVector);
			Count.Add(0);
		}
		NodeOf[V] = Node;
		Way[Node] += Positions[V] - P;
		++Count[Node];
	}
	for (int32 Node = 0; Node < Way.Num(); ++Node)
	{
		Way[Node] /= float(Count[Node]);
	}
	TArray<TArray<int32, TInlineAllocator<8>>> Near;
	Near.SetNum(Way.Num());
	for (int32 At = 0; At + 2 < Triangles.Num(); At += 3)
	{
		for (int32 E = 0; E < 3; ++E)
		{
			const int32 A = int32(Triangles[At + E]), B = int32(Triangles[At + (E + 1) % 3]);
			if (NodeOf.IsValidIndex(A) && NodeOf.IsValidIndex(B) && NodeOf[A] != NodeOf[B])
			{
				Near[NodeOf[A]].AddUnique(NodeOf[B]);
				Near[NodeOf[B]].AddUnique(NodeOf[A]);
			}
		}
	}
	TArray<int32> Region;
	TBitArray<> In(false, Way.Num());
	auto Take = [&In](int32 Node, TArray<int32>& To)
	{
		if (!In[Node])
		{
			In[Node] = true;
			To.Add(Node);
		}
	};
	auto Grow = [&]()
	{
		const int32 Had = Region.Num();
		for (int32 I = 0; I < Had; ++I)
		{
			for (const int32 U : Near[Region[I]])
			{
				Take(U, Region);
			}
		}
	};
	TArray<FVector3f> New;
	for (int32 Round = 0; Round < Rounds && !Turned.IsEmpty(); ++Round)
	{
		// (what is still turned and a ring more with each round: a wider way round the place)
		for (const int32 At : Turned)
		{
			for (int32 E = 0; E < 3; ++E)
			{
				Take(NodeOf[Triangles[At + E]], Region);
			}
		}
		Grow();
		for (int32 Pass = 0; Pass < Passes; ++Pass)
		{
			New.SetNumUninitialized(Region.Num());
			for (int32 I = 0; I < Region.Num(); ++I)
			{
				const int32 Node = Region[I];
				FVector3f Sum = FVector3f::ZeroVector;
				for (const int32 U : Near[Node])
				{
					Sum += Way[U];
				}
				New[I] = Near[Node].IsEmpty() ? Way[Node] : FMath::Lerp(Way[Node], Sum / float(Near[Node].Num()), Factor);
			}
			for (int32 I = 0; I < Region.Num(); ++I)
			{
				Way[Region[I]] = New[I];
			}
		}
		for (int32 V = 0; V < Cooked.Num(); ++V)
		{
			if (In[NodeOf[V]])
			{
				Positions[V] = Cooked[V] + Way[NodeOf[V]];
			}
		}
		FindTurned();
	}
	if (OutLeft)
	{
		*OutLeft = Turned.Num();
	}
	return Found;
}

float MwhOutfitFit::FBodySurface::LowestOn(const TSet<int32>& Bones, float Share) const
{
	float Lowest = TNumericLimits<float>::Max();
	for (int32 V = 0; V < Positions.Num() && V < Weights.Num(); ++V)
	{
		if (Positions[V].Z >= Lowest)
		{
			continue;
		}
		float Sum = 0.f;
		for (const TPair<int32, float>& B : Weights[V])
		{
			Sum += Bones.Contains(B.Key) ? B.Value : 0.f;
		}
		Lowest = Sum > Share ? Positions[V].Z : Lowest;
	}
	return Lowest;
}

int32 MwhOutfitFit::RideOnNeck(const FBodySurface& Body, const TSet<int32>& NeckBones, TConstArrayView<FVector3f> Positions, float Most, float NearCm, float FarCm, int32 MaxInfluences,
	TArray<FWeights>& Weights)
{
	if (Most <= 0.f || NeckBones.IsEmpty() || Weights.Num() != Positions.Num())
	{
		return 0;
	}
	const auto OnNeck = [&NeckBones](const FWeights& Of)
	{
		float Sum = 0.f;
		for (const TPair<int32, float>& B : Of)
		{
			Sum += NeckBones.Contains(B.Key) ? B.Value : 0.f;
		}
		return Sum;
	};
	// (only cloth as high as the neck's skin is looked at)
	const float Lowest = Body.LowestOn(NeckBones, 0.1f);
	std::atomic<int32> Taken = 0;
	ParallelChunks(Positions.Num(), 256, [&](int32 V)
		{
			int32 Triangle;
			FVector3f Bary;
			if (Positions[V].Z < Lowest - FarCm || !Body.ClosestPoint(Positions[V], Triangle, Bary))
			{
				return;
			}
			const float Distance = FVector3f::Dist(Positions[V], Body.PointAt(Triangle, Bary));
			if (Distance >= FarCm)
			{
				return;
			}
			FWeights Skin;
			Body.WeightsAt(Triangle, Bary, MaxInfluences, Skin);
			const float Neck = OnNeck(Skin), Lacks = Neck - OnNeck(Weights[V]);
			if (Lacks <= 0.f)
			{
				return;
			}
			// (from nothing where the cloth has the skin's share already: beside that line the other bones' weights would step)
			const float Share = Most * FMath::SmoothStep(0.1f, 0.5f, Neck) * FMath::SmoothStep(0.f, 0.1f, Lacks) * (1.f - FMath::SmoothStep(NearCm, FarCm, Distance));
			if (Share > 0.001f)
			{
				Weights[V] = MixWeights(Weights[V], Skin, Share, MaxInfluences);
				++Taken;
			}
		});
	return Taken;
}

void MwhOutfitFit::OpenSkin(TConstArrayView<FVector3f> Skin, TConstArrayView<uint32> Triangles, TConstArrayView<int32> Of, TConstArrayView<FVector3f> Cloth, TArray<uint8>& OutOpen,
	float OutCm)
{
	OutOpen.Init(1, Of.Num());
	if (Cloth.IsEmpty() || Of.IsEmpty())
	{
		return;
	}
	TArray<int32> Slot;
	Slot.Init(INDEX_NONE, Skin.Num());
	for (int32 I = 0; I < Of.Num(); ++I)
	{
		Slot[Of[I]] = I;
	}
	TArray<FVector3f> Normals;
	Normals.Init(FVector3f::ZeroVector, Of.Num());
	for (int32 T = 0; T + 2 < Triangles.Num(); T += 3)
	{
		const uint32 I[3] = { Triangles[T], Triangles[T + 1], Triangles[T + 2] };
		if (Slot[I[0]] == INDEX_NONE && Slot[I[1]] == INDEX_NONE && Slot[I[2]] == INDEX_NONE)
		{
			continue;
		}
		const FVector3f Normal = FVector3f::CrossProduct(Skin[I[2]] - Skin[I[0]], Skin[I[1]] - Skin[I[0]]);
		for (const uint32 V : I)
		{
			if (Slot[V] != INDEX_NONE)
			{
				Normals[Slot[V]] += Normal;
			}
		}
	}
	const FVertexGrid Grid(Cloth, EveryIndex(Cloth.Num()), 4.f);
	ParallelChunks(Of.Num(), 256, [&](int32 I)
		{
			FOverBody At;
			At.Skin = Skin[Of[I]];
			At.Normal = Normals[I].GetSafeNormal();
			float Over = 0.f;
			OutOpen[I] = InColumn(Grid, Cloth, At, At.Skin, 2.2f, -0.3f, OutCm, true, Over) ? 0 : 1;
		});
}

void MwhOutfitFit::CoveredDeep(const FBodySurface& Body, TConstArrayView<FVector3f> Outer, TConstArrayView<FVector3f> Positions, float MarginCm, TArray<uint8>& OutDeep,
	TConstArrayView<int32> Triangles)
{
	OutDeep.Init(0, Positions.Num());
	if (Outer.IsEmpty() || Positions.IsEmpty())
	{
		return;
	}
	const FVertexGrid Grid(Outer, EveryIndex(Outer.Num()), 4.f);
	constexpr float ReachCm = 2.2f;
	auto IsCovered = [&](const FVector3f& P)
	{
		const FOverBody At = OverBody(Body, P);
		float Over = 0.f;
		return At.bThere && InColumn(Grid, Outer, At, P, ReachCm, At.Along - 0.3f, At.Along + 8.f, true, Over);
	};
	TArray<uint8> Covered;
	Covered.Init(0, Positions.Num());
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex) { Covered[Vertex] = IsCovered(Positions[Vertex]) ? 1 : 0; });
	TArray<FVector3f> Open;
	for (int32 Vertex = 0; Vertex < Covered.Num(); ++Vertex)
	{
		if (!Covered[Vertex])
		{
			Open.Add(Positions[Vertex]);
		}
	}
	if (!Triangles.IsEmpty())
	{
		// (where the cover ends on the garment's own edges, and the reach of the test past the outer garment's edge)
		TSet<uint64> Seen;
		TArray<FIntPoint> Across;
		for (int32 Corner = 0; Corner < Triangles.Num(); ++Corner)
		{
			const int32 A = Triangles[Corner], B = Triangles[Corner % 3 == 2 ? Corner - 2 : Corner + 1];
			if (Covered.IsValidIndex(A) && Covered.IsValidIndex(B) && Covered[A] != Covered[B])
			{
				bool bWas = false;
				Seen.Add(uint64(uint32(FMath::Min(A, B))) << 32 | uint32(FMath::Max(A, B)), &bWas);
				if (!bWas)
				{
					Across.Add(Covered[A] ? FIntPoint(A, B) : FIntPoint(B, A));
				}
			}
		}
		const int32 First = Open.AddUninitialized(Across.Num());
		ParallelChunks(Across.Num(), 64, [&](int32 Index)
			{
				FVector3f In = Positions[Across[Index].X], Out = Positions[Across[Index].Y];
				for (int32 Step = 0; Step < 4; ++Step)
				{
					const FVector3f Middle = 0.5f * (In + Out);
					(IsCovered(Middle) ? In : Out) = Middle;
				}
				Open[First + Index] = Out;
			});
		MarginCm += ReachCm;
	}
	const FVertexGrid OpenNear(Open, EveryIndex(Open.Num()), FMath::Max(MarginCm, 1.f));
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			if (!Covered[Vertex])
			{
				return;
			}
			bool bEdge = false;
			OpenNear.ForNear(Positions[Vertex], [&](int32 U) { bEdge = bEdge || FVector3f::DistSquared(Open[U], Positions[Vertex]) < MarginCm * MarginCm; });
			OutDeep[Vertex] = bEdge ? 0 : 1;
		});
}

void MwhOutfitFit::UnderShell(TConstArrayView<FVector3f> Shell, TConstArrayView<uint8> DepthMm, TConstArrayView<FVector3f> Positions, float NearCm, float MarginMm, TArray<uint8>& OutDeep)
{
	OutDeep.Init(0, Positions.Num());
	if (Shell.IsEmpty() || DepthMm.Num() != Shell.Num() || Positions.IsEmpty())
	{
		return;
	}
	// (most vertices have the shell within a few cm: the wide search is for the rest)
	const float CloseCm = FMath::Min(3.f, NearCm);
	const FVertexGrid Close(Shell, EveryIndex(Shell.Num()), CloseCm), Wide(Shell, EveryIndex(Shell.Num()), NearCm);
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			int32 Next = INDEX_NONE;
			float Best = CloseCm * CloseCm;
			auto Look = [&](int32 U)
			{
				const float D = FVector3f::DistSquared(Shell[U], Positions[Vertex]);
				if (D < Best || (D == Best && Next != INDEX_NONE && DepthMm[U] < DepthMm[Next]))
				{
					Best = D;
					Next = U;
				}
			};
			Close.ForNear(Positions[Vertex], Look);
			if (Next == INDEX_NONE)
			{
				Best = NearCm * NearCm;
				Wide.ForNear(Positions[Vertex], Look);
			}
			OutDeep[Vertex] = Next != INDEX_NONE && float(DepthMm[Next]) > MarginMm ? 1 : 0;
		});
}

int32 MwhOutfitFit::PressUnder(const FBodySurface& Body, TConstArrayView<FVector3f> Outer, const FPressUnder& Settings, TArray<FVector3f>& Positions, float* OutMostCm)
{
	if (OutMostCm)
	{
		*OutMostCm = 0.f;
	}
	if (Outer.IsEmpty() || Positions.IsEmpty() || Settings.PressCm <= 0.f)
	{
		return 0;
	}
	// per vertex the skin under it, and whether Outer lies over it: a vertex of Outer within SideCm of the line out along the skin's normal, as far out as a wide skirt hangs
	constexpr float SideCm = 2.2f, StepCm = 1.5f, OutCm = 12.f;
	const FVertexGrid Over(Outer, EveryIndex(Outer.Num()), SideCm);
	TArray<FVector3f> Normal;
	TArray<float> Along;
	TArray<uint8> Covered;
	Normal.SetNumUninitialized(Positions.Num());
	Along.SetNumUninitialized(Positions.Num());
	Covered.Init(0, Positions.Num());
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			const FVector3f P = Positions[Vertex];
			int32 Triangle;
			FVector3f Bary;
			if (!Body.ClosestPoint(P, Triangle, Bary))
			{
				return;
			}
			Normal[Vertex] = Body.NormalAt(Triangle, Bary);
			Along[Vertex] = FVector3f::DotProduct(P - Body.PointAt(Triangle, Bary), Normal[Vertex]);
			bool bOver = false;
			for (float Out = 0.f; Out <= OutCm && !bOver; Out += StepCm)
			{
				const FVector3f At = P + Normal[Vertex] * Out;
				Over.ForNear(At, [&](int32 U) { bOver = bOver || FVector3f::DistSquared(Outer[U], At) < SideCm * SideCm; });
			}
			Covered[Vertex] = bOver ? 1 : 0;
		});
	// what is open, a vertex a cell, and the garment's lowest edge
	TArray<FVector3f> Open;
	TSet<FIntVector> Taken;
	float Low = TNumericLimits<float>::Max();
	for (int32 Vertex = 0; Vertex < Positions.Num(); ++Vertex)
	{
		const FVector3f P = Positions[Vertex];
		Low = FMath::Min(Low, P.Z);
		if (!Covered[Vertex])
		{
			constexpr float ThinCm = 1.5f;
			bool bTaken = false;
			Taken.Add(FIntVector(FMath::FloorToInt32(P.X / ThinCm), FMath::FloorToInt32(P.Y / ThinCm), FMath::FloorToInt32(P.Z / ThinCm)), &bTaken);
			if (!bTaken)
			{
				Open.Add(P);
			}
		}
	}
	const float Deep = FMath::Max(Settings.FromCm + Settings.OverCm, 1.f);
	const FVertexGrid OpenNear(Open, EveryIndex(Open.Num()), Deep);
	TArray<float> Moved;
	Moved.Init(0.f, Positions.Num());
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			if (!Covered[Vertex])
			{
				return;
			}
			const FVector3f P = Positions[Vertex];
			float Near2 = Deep * Deep;
			OpenNear.ForNear(P, [&](int32 U) { Near2 = FMath::Min(Near2, FVector3f::DistSquared(Open[U], P)); });
			// (by the hem of shorts the skin is drawn, and no deeper in than this under a dress: the hem stays out of it)
			constexpr float HemFromCm = 3.f, HemToCm = 8.f;
			const float Floor = FMath::Lerp(Settings.HemFloorCm, Settings.FloorCm, FMath::SmoothStep(HemFromCm, HemToCm, P.Z - Low));
			Moved[Vertex] = FMath::SmoothStep(Settings.FromCm, Deep, FMath::Sqrt(Near2)) * FMath::Clamp(Along[Vertex] - Floor, 0.f, Settings.PressCm);
			Positions[Vertex] = P - Normal[Vertex] * Moved[Vertex];
		});
	int32 Count = 0;
	float Most = 0.f;
	for (const float M : Moved)
	{
		Count += M > 0.f ? 1 : 0;
		Most = FMath::Max(Most, M);
	}
	if (OutMostCm)
	{
		*OutMostCm = Most;
	}
	return Count;
}

int32 MwhOutfitFit::TuckUnderHanging(TConstArrayView<FVector3f> Points, TConstArrayView<FVector3f> Normals, float MarginCm, TArray<FVector3f>& Positions, float* OutMostCm)
{
	if (Points.IsEmpty() || Normals.Num() != Points.Num() || Positions.IsEmpty())
	{
		return 0;
	}
	constexpr float NearCm = 14.f, BesideCm = 5.f, FadeCm = 6.f;
	const FVertexGrid Grid(Points, EveryIndex(Points.Num()), NearCm);
	TArray<float> Move;
	Move.Init(0.f, Positions.Num());
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			const FVector3f P = Positions[Vertex];
			float Least = NearCm * NearCm;
			Grid.ForNear(P, [&](int32 U) { Least = FMath::Min(Least, FVector3f::DistSquared(Points[U], P)); });
			if (Least >= NearCm * NearCm)
			{
				return;
			}
			// the outer cloth's plane here: its points about as near as the nearest, the nearer the more
			const float Reach = FMath::Sqrt(Least) + 4.f;
			FVector3f Place = FVector3f::ZeroVector, Normal = FVector3f::ZeroVector;
			float Sum = 0.f;
			Grid.ForNear(P, [&](int32 U)
				{
					const float W = FMath::Square(FMath::Max(0.f, 1.f - FVector3f::Dist(Points[U], P) / Reach));
					Place += Points[U] * W;
					Normal += Normals[U] * W;
					Sum += W;
				});
			if (Sum <= 0.f || !Normal.Normalize())
			{
				return;
			}
			const FVector3f Off = P - Place / Sum;
			const float Along = FVector3f::DotProduct(Off, Normal);
			// (in the coat's opening nothing lies over it)
			const float Fade = 1.f - FMath::SmoothStep(BesideCm, BesideCm + FadeCm, (Off - Normal * Along).Size());
			Move[Vertex] = FMath::Max(0.f, Along + MarginCm) * Fade;
			Positions[Vertex] = P - Normal * Move[Vertex];
		});
	int32 Count = 0;
	float Most = 0.f;
	for (const float M : Move)
	{
		Count += M > 0.f ? 1 : 0;
		Most = FMath::Max(Most, M);
	}
	if (OutMostCm)
	{
		*OutMostCm = Most;
	}
	return Count;
}

void MwhOutfitFit::RoomUnder(const FBodySurface& Body, TConstArrayView<FVector3f> Inner, TConstArrayView<FVector3f> Positions, TArray<float>& OutRoom, float SideCm,
	TConstArrayView<FVector3f> InnerNormals)
{
	OutRoom.Init(0.f, Positions.Num());
	const FVertexGrid Grid(Inner, EveryIndex(Inner.Num()), FMath::Max(3.f, SideCm));
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			const FOverBody At = OverBody(Body, Positions[Vertex]);
			if (At.bThere)
			{
				float Top = 0.f;
				const bool bInner = !Inner.IsEmpty() && InColumn(Grid, Inner, At, Positions[Vertex], SideCm, 0.f, At.Along, true, Top);
				OutRoom[Vertex] = FMath::Max(0.f, At.Along - (bInner ? Top : 0.f));
			}
			else if (At.Along >= 8.f)
			{
				OutRoom[Vertex] = At.Along;
			}
			FVector3f Way;
			float Over = 0.f;
			if (InnerNormals.Num() == Inner.Num() && !Inner.IsEmpty() && OffCloth(Grid, Inner, InnerNormals, Positions[Vertex], SideCm, Way, Over))
			{
				OutRoom[Vertex] = FMath::Min(OutRoom[Vertex], FMath::Max(0.f, -Over));
			}
		});
}

int32 MwhOutfitFit::FollowInner(const FBodySurface& Body, TConstArrayView<FVector3f> Inner, TConstArrayView<FWeights> InnerWeights, TConstArrayView<FVector3f> Positions,
	float NearCm, float FarCm, float FadeCm, int32 MaxInfluences, TArray<FWeights>& Weights, TConstArrayView<float> Most)
{
	if (Inner.IsEmpty() || InnerWeights.Num() != Inner.Num() || Weights.Num() != Positions.Num() || FarCm <= NearCm)
	{
		return 0;
	}
	// per vertex how much it lies on the inner garment: the gap between the two in its column
	const FVertexGrid Grid(Inner, EveryIndex(Inner.Num()), FMath::Max(FadeCm, 3.f));
	TArray<float> Share, Faded;
	Share.Init(0.f, Positions.Num());
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			const FOverBody At = OverBody(Body, Positions[Vertex]);
			float Top = 0.f;
			if (At.bThere && InColumn(Grid, Inner, At, Positions[Vertex], 1.5f, 0.f, At.Along + 1.f, true, Top))
			{
				Share[Vertex] = 1.f - FMath::SmoothStep(NearCm, FarCm, At.Along - Top);
			}
		});
	TArray<int32> On;
	for (int32 Vertex = 0; Vertex < Share.Num(); ++Vertex)
	{
		if (Share[Vertex] > 0.f)
		{
			On.Add(Vertex);
		}
	}
	if (On.IsEmpty())
	{
		return 0;
	}
	Faded = Share;
	const FVertexGrid OnGrid(Positions, On, FadeCm);
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			OnGrid.ForNear(Positions[Vertex], [&](int32 U)
				{
					const float D = FVector3f::Dist(Positions[U], Positions[Vertex]);
					if (D < FadeCm)
					{
						Faded[Vertex] = FMath::Max(Faded[Vertex], Share[U] * (1.f - FMath::SmoothStep(0.f, FadeCm, D)));
					}
				});
		});
	std::atomic<int32> Changed{ 0 };
	ParallelChunks(Positions.Num(), 256, [&](int32 Vertex)
		{
			const float S = Faded[Vertex] * (Most.IsValidIndex(Vertex) ? Most[Vertex] : 1.f);
			if (S <= 0.01f)
			{
				return;
			}
			// the inner garment's weights round the nearest of its vertices (Gaussian over 1.5 cm beyond the nearest)
			float Nearest = TNumericLimits<float>::Max();
			Grid.ForNear(Positions[Vertex], [&](int32 U) { Nearest = FMath::Min(Nearest, FVector3f::Dist(Inner[U], Positions[Vertex])); });
			if (Nearest == TNumericLimits<float>::Max())
			{
				return;
			}
			FWeightSum Sum;
			float Total = 0.f;
			Grid.ForNear(Positions[Vertex], [&](int32 U)
				{
					const float D = (FVector3f::Dist(Inner[U], Positions[Vertex]) - Nearest) / 1.5f;
					if (D < 2.f)
					{
						const float G = FMath::Exp(-2.f * D * D);
						Total += G;
						for (const TPair<int32, float>& B : InnerWeights[U])
						{
							AddTo(Sum, B.Key, B.Value * G);
						}
					}
				});
			if (Total <= 0.f)
			{
				return;
			}
			FWeightSum Mixed;
			for (const TPair<int32, float>& B : Sum)
			{
				AddTo(Mixed, B.Key, B.Value * S / Total);
			}
			for (const TPair<int32, float>& B : Weights[Vertex])
			{
				AddTo(Mixed, B.Key, B.Value * (1.f - S));
			}
			Restrict(Mixed, FMath::Min(MaxInfluences, int32(MAX_TOTAL_INFLUENCES)));
			Weights[Vertex].Reset();
			for (const TPair<int32, float>& B : Mixed)
			{
				Weights[Vertex].Add(B);
			}
			++Changed;
		});
	return Changed.load();
}

namespace MwhOutfitFit
{
	namespace
	{
		/** The largest sheet of a garment (its triangles joined by the places their vertices share): per vertex the node it is, INDEX_NONE off the sheet; the nodes' edges and
		 *  which of them lie on its border */
		struct FSheet
		{
			TArray<int32> NodeOf;
			TArray<int32> Nodes;
			TArray<TPair<int32, int32>> Edges;
			TArray<bool> bBorder;

			FSheet(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions)
			{
				const int32 Num = Lod.NumVertices;
				TArray<int32> Place = GroupOfVertex(Lod);
				for (int32 V = 0; V < Num; ++V)
				{
					Place[V] = Place[V] == INDEX_NONE ? V : Lod.Group(Place[V])[0];
				}
				TArray<int32> Parent;
				Parent.SetNumUninitialized(Num);
				for (int32 V = 0; V < Num; ++V)
				{
					Parent[V] = V;
				}
				auto Root = [&Parent](int32 V)
				{
					while (Parent[V] != V)
					{
						Parent[V] = Parent[Parent[V]];
						V = Parent[V];
					}
					return V;
				};
				for (int32 At = 0; At + 2 < Lod.Triangles.Num(); At += 3)
				{
					const int32 A = Root(Place[Lod.Triangles[At]]);
					Parent[Root(Place[Lod.Triangles[At + 1]])] = A;
					Parent[Root(Place[Lod.Triangles[At + 2]])] = A;
				}
				TMap<int32, float> Area;
				for (int32 At = 0; At + 2 < Lod.Triangles.Num(); At += 3)
				{
					const FVector3f& A = Positions[Lod.Triangles[At]];
					Area.FindOrAdd(Root(Place[Lod.Triangles[At]])) += FVector3f::CrossProduct(Positions[Lod.Triangles[At + 1]] - A, Positions[Lod.Triangles[At + 2]] - A).Size();
				}
				int32 Largest = INDEX_NONE;
				float Most = 0.f;
				for (const TPair<int32, float>& Sheet : Area)
				{
					if (Sheet.Value > Most)
					{
						Most = Sheet.Value;
						Largest = Sheet.Key;
					}
				}
				NodeOf.Init(INDEX_NONE, Num);
				bBorder.Init(false, Num);
				for (int32 V = 0; V < Num; ++V)
				{
					if (Root(Place[V]) == Largest)
					{
						NodeOf[V] = Place[V];
						if (Place[V] == V)
						{
							Nodes.Add(V);
						}
					}
				}
				// (an edge of one triangle is the border)
				TMap<uint64, int32> Count;
				Count.Reserve(Lod.Triangles.Num() / 2);
				for (int32 At = 0; At + 2 < Lod.Triangles.Num(); At += 3)
				{
					for (int32 K = 0; K < 3; ++K)
					{
						const int32 A = NodeOf[Lod.Triangles[At + K]], B = NodeOf[Lod.Triangles[At + (K + 1) % 3]];
						if (A != INDEX_NONE && B != INDEX_NONE && A != B)
						{
							++Count.FindOrAdd(uint64(FMath::Min(A, B)) << 32 | uint64(FMath::Max(A, B)));
						}
					}
				}
				Edges.Reserve(Count.Num());
				for (const TPair<uint64, int32>& Edge : Count)
				{
					const int32 A = int32(Edge.Key >> 32), B = int32(Edge.Key & 0xffffffffu);
					Edges.Emplace(A, B);
					if (Edge.Value == 1)
					{
						bBorder[A] = bBorder[B] = true;
					}
				}
			}
		};

		/** How much of a vertex's shape is the fitted part's: 1 where it has little of its own weights */
		float FittedShare(uint8 OwnShare)
		{
			return 1.f - FMath::SmoothStep(0.10f, 0.40f, OwnShare / 255.f);
		}
	}
}

void MwhOutfitFit::EdgeDistance(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, TConstArrayView<uint8> OwnShare, float ReachCm, TArray<float>& Out)
{
	Out.Init(ReachCm, Positions.Num());
	if (Lod.NumVertices != Positions.Num() || OwnShare.Num() != Positions.Num() || Lod.Triangles.IsEmpty())
	{
		return;
	}
	const FSheet Sheet(Lod, Positions);
	TArray<int32> Border;
	for (const int32 V : Sheet.Nodes)
	{
		if (Sheet.bBorder[V] && FittedShare(OwnShare[V]) > 0.5f)
		{
			Border.Add(V);
		}
	}
	if (Border.IsEmpty())
	{
		return;
	}
	const FVertexGrid Near(Positions, Border, ReachCm);
	ParallelChunks(Positions.Num(), 256, [&](int32 V)
		{
			float Least = ReachCm * ReachCm;
			Near.ForNear(Positions[V], [&](int32 U) { Least = FMath::Min(Least, FVector3f::DistSquared(Positions[U], Positions[V])); });
			Out[V] = FMath::Sqrt(Least);
		});
}

void MwhOutfitFit::LieOnBody(const FBodySurface& Body, const FTopology::FLod& Lod, TConstArrayView<uint8> OwnShare, TConstArrayView<float> EdgeCm, const FLieSettings& Settings,
	TArray<FVector3f>& Positions, FLieMove* OutMove)
{
	const int32 Num = Positions.Num();
	if (!Settings.IsOn() || Lod.NumVertices != Num || OwnShare.Num() != Num || EdgeCm.Num() != Num || Lod.Triangles.IsEmpty())
	{
		return;
	}
	const FSheet Sheet(Lod, Positions);
	const TArray<FVector3f> Before = Positions;
	// ---- per node how far off the skin it is, and how far it may be
	TArray<float> Height, Most;
	TArray<FVector3f> Off;
	Height.Init(0.f, Num);
	Most.Init(TNumericLimits<float>::Max(), Num);
	Off.Init(FVector3f::ZeroVector, Num);
	constexpr float EdgeReachCm = 5.f;
	ParallelChunks(Sheet.Nodes.Num(), 128, [&](int32 At)
		{
			const int32 V = Sheet.Nodes[At];
			int32 Triangle;
			FVector3f Bary;
			if (FittedShare(OwnShare[V]) <= 0.f || !Body.ClosestPoint(Positions[V], Triangle, Bary))
			{
				return;
			}
			Off[V] = Body.NormalAt(Triangle, Bary);
			Height[V] = FVector3f::DotProduct(Positions[V] - Body.PointAt(Triangle, Bary), Off[V]);
			if (Settings.EdgeGapCm > 0.f && EdgeCm[V] < EdgeReachCm)
			{
				Most[V] = Settings.EdgeGapCm + Settings.EdgeSlope * EdgeCm[V] + Settings.EdgeCurve * FMath::Square(EdgeCm[V]);
				// (in to the skin near an edge; the rule goes out softly where it ends)
				const float In = FMath::Clamp(Height[V] - Most[V], 0.f, 3.f) * (1.f - FMath::SmoothStep(0.6f * EdgeReachCm, EdgeReachCm, EdgeCm[V])) * FittedShare(OwnShare[V]);
				Positions[V] -= Off[V] * In;
				Height[V] -= In;
			}
		});
	// ---- taut: a node goes to the middle of its neighbours, but never farther in than it was (Lift: how far out it is by now). In place, node after node, over the mark each time
	if (Settings.TautTurns > 0)
	{
		TArray<int32> Start, Fill, Next;
		TArray<float> Hold;
		Start.Init(0, Num + 1);
		for (const TPair<int32, int32>& Edge : Sheet.Edges)
		{
			++Start[Edge.Key + 1];
			++Start[Edge.Value + 1];
		}
		for (int32 V = 0; V < Num; ++V)
		{
			Start[V + 1] += Start[V];
		}
		Fill = Start;
		Next.SetNumUninitialized(Start[Num]);
		Hold.SetNumUninitialized(Start[Num]);
		for (const TPair<int32, int32>& Edge : Sheet.Edges)
		{
			const FVector3f D = Positions[Edge.Value] - Positions[Edge.Key];
			const float Length2 = FMath::Max(D.SizeSquared(), 0.01f);
			const float Weight = (1.f - Settings.Across + (2.f * Settings.Across - 1.f) * (1.f - D.Z * D.Z / Length2)) / Length2;
			for (const TPair<int32, int32>& End : { Edge, TPair<int32, int32>(Edge.Value, Edge.Key) })
			{
				Next[Fill[End.Key]] = End.Value;
				Hold[Fill[End.Key]++] = Weight;
			}
		}
		TArray<int32> Free;
		for (const int32 V : Sheet.Nodes)
		{
			if (!Sheet.bBorder[V] && !Off[V].IsZero() && FittedShare(OwnShare[V]) > 0.5f)
			{
				Free.Add(V);
			}
		}
		TArray<int32> NodeTriangles;
		NodeTriangles.Reserve(Lod.Triangles.Num());
		for (int32 At = 0; At + 2 < Lod.Triangles.Num(); At += 3)
		{
			const int32 A = Sheet.NodeOf[Lod.Triangles[At]], B = Sheet.NodeOf[Lod.Triangles[At + 1]], C = Sheet.NodeOf[Lod.Triangles[At + 2]];
			if (A != INDEX_NONE && B != INDEX_NONE && C != INDEX_NONE)
			{
				NodeTriangles.Append({ A, B, C });
			}
		}
		TArray<FVector3f> Normals;
		TArray<float> Lift;
		Lift.Init(0.f, Num);
		for (int32 Turn = 0; Turn < Settings.TautTurns; ++Turn)
		{
			if (Turn % 20 == 0)
			{
				SumTriangleNormals(NodeTriangles, Positions, Normals);
				for (const int32 V : Free)
				{
					Normals[V] = Normals[V].GetSafeNormal();
				}
			}
			for (const int32 V : Free)
			{
				FVector3f Sum = FVector3f::ZeroVector;
				float Weight = 0.f;
				for (int32 I = Start[V]; I < Start[V + 1]; ++I)
				{
					Sum += Positions[Next[I]] * Hold[I];
					Weight += Hold[I];
				}
				const float Want = Weight > 0.f ? 1.5f * FVector3f::DotProduct(Sum / Weight - Positions[V], Normals[V]) : 0.f;
				const float Out = FMath::Max(FMath::Min(Want, FMath::Max(Most[V] - Height[V], 0.f)), -Lift[V]);
				Positions[V] += Normals[V] * Out;
				Lift[V] += Out;
				Height[V] += Out * FMath::Max(FVector3f::DotProduct(Normals[V], Off[V]), 0.f);
			}
		}
	}
	// ---- the sheet's other vertices at a node's place, then what lies on the sheet
	FLieMove Move;
	Move.At.Reserve(Sheet.Nodes.Num());
	Move.Move.Reserve(Sheet.Nodes.Num());
	for (const int32 V : Sheet.Nodes)
	{
		if (!Off[V].IsZero())
		{
			Move.At.Add(Before[V]);
			Move.Move.Add(Positions[V] - Before[V]);
		}
	}
	TArray<int32> Others;
	TArray<FVector3f> OtherPositions;
	for (int32 V = 0; V < Num; ++V)
	{
		if (Sheet.NodeOf[V] == INDEX_NONE)
		{
			Others.Add(V);
			OtherPositions.Add(Before[V]);
		}
		else if (Sheet.NodeOf[V] != V)
		{
			Positions[V] = Before[V] + (Positions[Sheet.NodeOf[V]] - Before[Sheet.NodeOf[V]]);
		}
	}
	MoveWith(Move, OtherPositions);
	for (int32 I = 0; I < Others.Num(); ++I)
	{
		Positions[Others[I]] = OtherPositions[I];
	}
	if (OutMove)
	{
		*OutMove = MoveTemp(Move);
	}
}

void MwhOutfitFit::RideOnSheet(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Before, float LiftCm, TArray<FVector3f>& Positions)
{
	const int32 Num = Positions.Num();
	if (Lod.NumVertices != Num || Before.Num() != Num || Lod.Triangles.IsEmpty())
	{
		return;
	}
	const FSheet Sheet(Lod, Before);
	TArray<uint32> Indices;
	Indices.Reserve(Lod.Triangles.Num());
	for (int32 At = 0; At + 2 < Lod.Triangles.Num(); At += 3)
	{
		if (Sheet.NodeOf[Lod.Triangles[At]] != INDEX_NONE)
		{
			Indices.Append({ uint32(Lod.Triangles[At]), uint32(Lod.Triangles[At + 1]), uint32(Lod.Triangles[At + 2]) });
		}
	}
	TArray<int32> Riders;
	for (int32 V = 0; V < Num; ++V)
	{
		if (Sheet.NodeOf[V] == INDEX_NONE)
		{
			Riders.Add(V);
		}
	}
	if (Riders.IsEmpty() || Indices.IsEmpty())
	{
		return;
	}
	TArray<FWeights> NoWeights;
	NoWeights.SetNum(Num);
	FBodySurface Cloth;
	Cloth.AddPart(Before, Indices, NoWeights);
	Cloth.Build();
	constexpr float ReachCm = 1.f;
	ParallelChunks(Riders.Num(), 128, [&](int32 At)
		{
			const int32 V = Riders[At];
			int32 Triangle;
			FVector3f Bary;
			if (!Cloth.ClosestPoint(Before[V], Triangle, Bary))
			{
				return;
			}
			const FVector3f Off = Before[V] - Cloth.PointAt(Triangle, Bary);
			if (Off.SizeSquared() > ReachCm * ReachCm)
			{
				return;
			}
			const uint32 A = Indices[3 * Triangle], B = Indices[3 * Triangle + 1], C = Indices[3 * Triangle + 2];
			auto NormalOf = [A, B, C](TConstArrayView<FVector3f> P) { return FVector3f::CrossProduct(P[C] - P[A], P[B] - P[A]).GetSafeNormal(); };
			const FVector3f Was = NormalOf(Before), Is = NormalOf(Positions);
			// (its way along the cloth stays, its way off it turns with the cloth)
			const float Out = FVector3f::DotProduct(Off, Was);
			Positions[V] = Positions[A] * Bary.X + Positions[B] * Bary.Y + Positions[C] * Bary.Z + (Off - Was * Out) + Is * (Out + LiftCm * FMath::SmoothStep(0.01f, 0.04f, Out));
		});
}

namespace MwhOutfitFit
{
	namespace
	{
		/** A vertex that lies on a garment's sheet without being joined to it, and its place there */
		struct FRider
		{
			int32 Vertex = INDEX_NONE;
			int32 Corners[3] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
			FVector3f Bary = FVector3f::ZeroVector;
		};

		/** Every such vertex within 1 cm of the sheet (RideOnSheet's rule) */
		TArray<FRider> RidersOf(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions)
		{
			const int32 Num = Positions.Num();
			TArray<FRider> Out;
			if (Lod.NumVertices != Num || Lod.Triangles.IsEmpty())
			{
				return Out;
			}
			const FSheet Sheet(Lod, Positions);
			TArray<uint32> Indices;
			Indices.Reserve(Lod.Triangles.Num());
			for (int32 At = 0; At + 2 < Lod.Triangles.Num(); At += 3)
			{
				if (Sheet.NodeOf[Lod.Triangles[At]] != INDEX_NONE)
				{
					Indices.Append({ uint32(Lod.Triangles[At]), uint32(Lod.Triangles[At + 1]), uint32(Lod.Triangles[At + 2]) });
				}
			}
			for (int32 V = 0; V < Num; ++V)
			{
				if (Sheet.NodeOf[V] == INDEX_NONE)
				{
					Out.AddDefaulted_GetRef().Vertex = V;
				}
			}
			if (Out.IsEmpty() || Indices.IsEmpty())
			{
				return {};
			}
			TArray<FWeights> NoWeights;
			NoWeights.SetNum(Num);
			FBodySurface Cloth;
			Cloth.AddPart(Positions, Indices, NoWeights);
			Cloth.Build();
			constexpr float ReachCm = 1.f;
			ParallelChunks(Out.Num(), 128, [&](int32 At)
				{
					FRider& Rider = Out[At];
					int32 Triangle;
					FVector3f Bary;
					if (Cloth.ClosestPoint(Positions[Rider.Vertex], Triangle, Bary) && FVector3f::DistSquared(Positions[Rider.Vertex], Cloth.PointAt(Triangle, Bary)) <= ReachCm * ReachCm)
					{
						Rider.Bary = Bary;
						for (int32 K = 0; K < 3; ++K)
						{
							Rider.Corners[K] = int32(Indices[3 * Triangle + K]);
						}
					}
				});
			Out.RemoveAll([](const FRider& Rider) { return Rider.Corners[0] == INDEX_NONE; });
			return Out;
		}
	}
}

int32 MwhOutfitFit::RideWeights(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, int32 MaxInfluences, TArray<FWeights>& Weights)
{
	if (Weights.Num() != Positions.Num())
	{
		return 0;
	}
	int32 Set = 0;
	for (const FRider& Rider : RidersOf(Lod, Positions))
	{
		const FWeights Mine = MixWeights(MixWeights(Weights[Rider.Corners[0]], Weights[Rider.Corners[1]], Rider.Bary.Y / FMath::Max(Rider.Bary.X + Rider.Bary.Y, 1e-4f), MaxInfluences),
			Weights[Rider.Corners[2]], Rider.Bary.Z, MaxInfluences);
		if (!Mine.IsEmpty())
		{
			Weights[Rider.Vertex] = Mine;
			++Set;
		}
	}
	return Set;
}

void MwhOutfitFit::RideCorrectives(const FTopology& Topology, TConstArrayView<TArray<FVector3f>> Positions, FPoseCorrectives& Correctives)
{
	for (int32 LodIndex = 0; LodIndex < Correctives.Lods.Num() && Topology.Lods.IsValidIndex(LodIndex) && Positions.IsValidIndex(LodIndex); ++LodIndex)
	{
		const TArray<FRider> Riders = RidersOf(Topology.Lods[LodIndex], Positions[LodIndex]);
		if (Riders.IsEmpty())
		{
			continue;
		}
		TBitArray<> Rides(false, Positions[LodIndex].Num());
		for (const FRider& Rider : Riders)
		{
			Rides[Rider.Vertex] = true;
		}
		TArray<FVector3f> Moves;
		for (TArray<FPoseCorrectives::FKey>& Poses : Correctives.Lods[LodIndex].Keys)
		{
			for (FPoseCorrectives::FKey& Key : Poses)
			{
				if (Key.Vertices.IsEmpty())
				{
					continue;
				}
				Moves.Init(FVector3f::ZeroVector, Positions[LodIndex].Num());
				FPoseCorrectives::FKey Now;
				for (int32 At = 0; At < Key.Vertices.Num(); ++At)
				{
					Moves[Key.Vertices[At]] = Key.Moves[At];
				}
				for (const FRider& Rider : Riders)
				{
					Moves[Rider.Vertex] = Moves[Rider.Corners[0]] * Rider.Bary.X + Moves[Rider.Corners[1]] * Rider.Bary.Y + Moves[Rider.Corners[2]] * Rider.Bary.Z;
				}
				for (int32 V = 0; V < Moves.Num(); ++V)
				{
					if (Moves[V].SizeSquared() > (Rides[V] ? 1e-6f : 0.f))
					{
						Now.Vertices.Add(V);
						Now.Moves.Add(Moves[V]);
					}
				}
				Key = MoveTemp(Now);
			}
		}
	}
}

void MwhOutfitFit::StiffPartsOf(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, float LongestCm, TArray<FStiffPart>& Out)
{
	constexpr float TouchCm = 0.06f, CarrierCm = 1.5f;
	Out.Reset();
	const int32 Num = Lod.NumVertices;
	if (LongestCm <= 0.f || Positions.Num() != Num || Lod.Triangles.IsEmpty())
	{
		return;
	}
	const TArray<int32> GroupOf = GroupOfVertex(Lod);
	TArray<int32> Parent;
	Parent.SetNumUninitialized(Num);
	for (int32 V = 0; V < Num; ++V)
	{
		Parent[V] = GroupOf[V] == INDEX_NONE ? V : Lod.Group(GroupOf[V])[0];
	}
	auto Root = [&Parent](int32 V)
	{
		while (Parent[V] != V)
		{
			Parent[V] = Parent[Parent[V]];
			V = Parent[V];
		}
		return V;
	};
	TBitArray<> Drawn(false, Num);
	for (int32 At = 0; At + 2 < Lod.Triangles.Num(); At += 3)
	{
		const int32 A = Root(Lod.Triangles[At]);
		Parent[Root(Lod.Triangles[At + 1])] = A;
		Parent[Root(Lod.Triangles[At + 2])] = A;
		for (int32 K = 0; K < 3; ++K)
		{
			Drawn[Lod.Triangles[At + K]] = true;
		}
	}
	struct FPiece
	{
		int32 Root = INDEX_NONE;
		FBox3f Box = FBox3f(ForceInit);
	};
	TArray<FPiece> Pieces;
	TMap<int32, int32> PieceOf;
	for (int32 V = 0; V < Num; ++V)
	{
		if (Drawn[V])
		{
			const int32 R = Root(V);
			int32& Piece = PieceOf.FindOrAdd(R, int32(INDEX_NONE));
			if (Piece == INDEX_NONE)
			{
				Piece = Pieces.Num();
				Pieces.AddDefaulted_GetRef().Root = R;
			}
			Pieces[Piece].Box += Positions[V];
		}
	}
	Pieces.RemoveAll([LongestCm](const FPiece& Piece) { return Piece.Box.GetSize().GetMax() > LongestCm; });
	if (Pieces.IsEmpty())
	{
		return;
	}
	// (what touches is one part, as long as it stays as small as one)
	Pieces.Sort([](const FPiece& A, const FPiece& B) { return A.Box.Min.X != B.Box.Min.X ? A.Box.Min.X < B.Box.Min.X : A.Root < B.Root; });
	TArray<int32> Joined;
	Joined.SetNumUninitialized(Pieces.Num());
	for (int32 I = 0; I < Pieces.Num(); ++I)
	{
		Joined[I] = I;
		for (int32 J = I - 1; J >= 0 && Pieces[J].Box.Min.X > Pieces[I].Box.Min.X - LongestCm - TouchCm; --J)
		{
			const int32 To = Joined[J];
			if (To != Joined[I] && Pieces[J].Box.ExpandBy(TouchCm).Intersect(Pieces[I].Box))
			{
				FBox3f Both(ForceInit);
				for (int32 K = 0; K <= I; ++K)
				{
					Both += Joined[K] == To || Joined[K] == Joined[I] ? Pieces[K].Box : FBox3f(ForceInit);
				}
				if (Both.GetSize().GetMax() <= LongestCm)
				{
					const int32 From = Joined[I];
					for (int32 K = 0; K <= I; ++K)
					{
						Joined[K] = Joined[K] == From ? To : Joined[K];
					}
				}
			}
		}
	}
	TMap<int32, int32> PartOfRoot;
	TArray<int32> PartOfPiece;
	PartOfPiece.Init(INDEX_NONE, Pieces.Num());
	for (int32 I = 0; I < Pieces.Num(); ++I)
	{
		int32& Part = PartOfPiece[Joined[I]];
		if (Part == INDEX_NONE)
		{
			Part = Out.AddDefaulted();
		}
		PartOfRoot.Add(Pieces[I].Root, Part);
	}
	TArray<int32> Cloth;
	Cloth.Reserve(Num);
	for (int32 V = 0; V < Num; ++V)
	{
		if (!Drawn[V])
		{
			continue;
		}
		if (const int32* Part = PartOfRoot.Find(Root(V)))
		{
			Out[*Part].Vertices.Add(V);
		}
		else
		{
			Cloth.Add(V);
		}
	}
	const FVertexGrid Near(Positions, Cloth, CarrierCm);
	for (FStiffPart& Part : Out)
	{
		FVector3f Middle = FVector3f::ZeroVector;
		for (const int32 V : Part.Vertices)
		{
			Middle += Positions[V];
		}
		Middle /= float(Part.Vertices.Num());
		float Least = CarrierCm * CarrierCm;
		Near.ForNear(Middle, [&](int32 V)
			{
				if (const float D2 = FVector3f::DistSquared(Positions[V], Middle); D2 < Least)
				{
					Least = D2;
					Part.Carrier = V;
				}
			});
	}
	Out.RemoveAll([](const FStiffPart& Part) { return Part.Carrier == INDEX_NONE; });
}

int32 MwhOutfitFit::StiffWeights(TConstArrayView<FStiffPart> Parts, TArray<FWeights>& Weights)
{
	int32 Set = 0;
	for (const FStiffPart& Part : Parts)
	{
		if (!Weights.IsValidIndex(Part.Carrier) || Weights[Part.Carrier].IsEmpty())
		{
			continue;
		}
		const FWeights Of = Weights[Part.Carrier];
		for (const int32 V : Part.Vertices)
		{
			Weights[V] = Of;
			++Set;
		}
	}
	return Set;
}

bool MwhOutfitFit::StiffMapping(const FMeshToMeshVertData& Carrier, TConstArrayView<FVector3f> Particles, TConstArrayView<FVector3f> ParticleNormals, TConstArrayView<FVector3f> Positions,
	TConstArrayView<FVector3f> Normals, TConstArrayView<FVector3f> Tangents, TArray<FMeshToMeshVertData>& Out)
{
	constexpr float MostErrorCm = 0.05f;
	Out.Reset();
	const uint16* Of = Carrier.SourceMeshVertIndices;
	if (!Particles.IsValidIndex(Of[0]) || !Particles.IsValidIndex(Of[1]) || !Particles.IsValidIndex(Of[2]) || ParticleNormals.Num() != Particles.Num() || Normals.Num() != Positions.Num()
		|| Tangents.Num() != Positions.Num())
	{
		return false;
	}
	const FVector3f A = Particles[Of[0]], B = Particles[Of[1]], C = Particles[Of[2]], NA = ParticleNormals[Of[0]], NB = ParticleNormals[Of[1]], NC = ParticleNormals[Of[2]];
	for (int32 I = 0; I < Positions.Num(); ++I)
	{
		float Error = 0.f;
		FMeshToMeshVertData Data = Carrier;
		Data.PositionBaryCoordsAndDist = PlaceOnTriangle(A, B, C, NA, NB, NC, Positions[I], &Error);
		if (Error > MostErrorCm)
		{
			Out.Reset();
			return false;
		}
		Data.NormalBaryCoordsAndDist = PlaceBeside(A, B, C, NA, NB, NC, Data.PositionBaryCoordsAndDist, Normals[I]);
		Data.TangentBaryCoordsAndDist = PlaceBeside(A, B, C, NA, NB, NC, Data.PositionBaryCoordsAndDist, Tangents[I]);
		Out.Add(Data);
	}
	return true;
}

void MwhOutfitFit::StiffCorrectives(TConstArrayView<TArray<FStiffPart>> Parts, FPoseCorrectives& Correctives)
{
	for (int32 LodIndex = 0; LodIndex < Correctives.Lods.Num() && LodIndex < Parts.Num(); ++LodIndex)
	{
		if (Parts[LodIndex].IsEmpty())
		{
			continue;
		}
		TSet<int32> Stiff;
		for (const FStiffPart& Part : Parts[LodIndex])
		{
			Stiff.Append(Part.Vertices);
		}
		for (TArray<FPoseCorrectives::FKey>& Poses : Correctives.Lods[LodIndex].Keys)
		{
			for (FPoseCorrectives::FKey& Key : Poses)
			{
				if (Key.Vertices.IsEmpty())
				{
					continue;
				}
				// (ascending, as they were made)
				TMap<int32, FVector3f> Carried;
				for (const FStiffPart& Part : Parts[LodIndex])
				{
					Carried.Add(Part.Carrier, FVector3f::ZeroVector);
				}
				TArray<TPair<int32, FVector3f>> Now;
				Now.Reserve(Key.Vertices.Num() + Stiff.Num());
				for (int32 At = 0; At < Key.Vertices.Num(); ++At)
				{
					if (FVector3f* Move = Carried.Find(Key.Vertices[At]))
					{
						*Move = Key.Moves[At];
					}
					if (!Stiff.Contains(Key.Vertices[At]))
					{
						Now.Emplace(Key.Vertices[At], Key.Moves[At]);
					}
				}
				for (const FStiffPart& Part : Parts[LodIndex])
				{
					const FVector3f Move = Carried[Part.Carrier];
					for (int32 I = 0; I < Part.Vertices.Num() && Move.SizeSquared() > 1e-6f; ++I)
					{
						Now.Emplace(Part.Vertices[I], Move);
					}
				}
				Now.Sort([](const TPair<int32, FVector3f>& One, const TPair<int32, FVector3f>& Other) { return One.Key < Other.Key; });
				Key.Vertices.Reset(Now.Num());
				Key.Moves.Reset(Now.Num());
				for (const TPair<int32, FVector3f>& One : Now)
				{
					Key.Vertices.Add(One.Key);
					Key.Moves.Add(One.Value);
				}
			}
		}
	}
}

void MwhOutfitFit::MoveWith(const FLieMove& Sheet, TArray<FVector3f>& Positions)
{
	if (Sheet.At.IsEmpty() || Sheet.At.Num() != Sheet.Move.Num())
	{
		return;
	}
	TArray<int32> All;
	All.SetNumUninitialized(Sheet.At.Num());
	for (int32 I = 0; I < All.Num(); ++I)
	{
		All[I] = I;
	}
	constexpr float ReachCm = 2.f;
	const FVertexGrid Near(Sheet.At, All, ReachCm);
	ParallelChunks(Positions.Num(), 128, [&](int32 V)
		{
			FVector3f Sum = FVector3f::ZeroVector;
			float Weight = 0.f;
			Near.ForNear(Positions[V], [&](int32 I)
				{
					const float D2 = FVector3f::DistSquared(Sheet.At[I], Positions[V]);
					if (D2 < ReachCm * ReachCm)
					{
						const float W = FMath::Square(1.f - D2 / (ReachCm * ReachCm)) / (D2 + 0.02f);
						Sum += Sheet.Move[I] * W;
						Weight += W;
					}
				});
			if (Weight > 0.f)
			{
				Positions[V] += Sum / Weight;
			}
		});
}
void MwhOutfitFit::SmoothPush(TConstArrayView<FVector3f> Before, TArray<FVector3f>& Positions, float SlopePerCm, float WidthCm)
{
	if (Before.Num() != Positions.Num() || SlopePerCm <= 0.f)
	{
		return;
	}
	TArray<FVector3f> Way;
	TArray<float> Length;
	Way.SetNumUninitialized(Positions.Num());
	Length.SetNumUninitialized(Positions.Num());
	TArray<int32> Pushed;
	float Most = 0.f;
	for (int32 Vertex = 0; Vertex < Positions.Num(); ++Vertex)
	{
		const FVector3f Move = Positions[Vertex] - Before[Vertex];
		Length[Vertex] = Move.Size();
		Way[Vertex] = Length[Vertex] > 1.e-4f ? Move / Length[Vertex] : FVector3f::ZeroVector;
		if (Length[Vertex] > 0.01f)
		{
			Pushed.Add(Vertex);
			Most = FMath::Max(Most, Length[Vertex]);
		}
	}
	if (Pushed.IsEmpty())
	{
		return;
	}
	const float Reach = FMath::Clamp(Most / SlopePerCm, 2.f * WidthCm, 6.f);
	const FVertexGrid Near(Before, Pushed, Reach);
	ParallelChunks(Positions.Num(), 128, [&](int32 Vertex)
		{
			const FVector3f P = Before[Vertex];
			// which way: its own, else the nearest moved vertex's
			FVector3f Own = Way[Vertex];
			if (Own.IsZero())
			{
				float Nearest = Reach * Reach;
				Near.ForNear(P, [&](int32 U)
					{
						const float D2 = FVector3f::DistSquared(Before[U], P);
						if (D2 < Nearest)
						{
							Nearest = D2;
							Own = Way[U];
						}
					});
				if (Own.IsZero())
				{
					return;
				}
			}
			float Far = Length[Vertex];
			FVector3f Sum = FVector3f::ZeroVector;
			Near.ForNear(P, [&](int32 U)
				{
					if (FVector3f::DotProduct(Way[U], Own) < 0.2f)
					{
						return;
					}
					const float D = FVector3f::Dist(Before[U], P);
					// (as far as it within a garment's own thickness: its outer and inner shell keep the gap between them)
					Far = FMath::Max(Far, Length[U] - SlopePerCm * FMath::Max(D - 1.f, 0.f));
					if (D < 3.f * WidthCm)
					{
						Sum += Way[U] * (Length[U] * FMath::Exp(-0.5f * D * D / (WidthCm * WidthCm)));
					}
				});
			if (Far > 0.f && !Sum.IsNearlyZero())
			{
				Positions[Vertex] = P + Sum.GetSafeNormal() * Far;
			}
		});
}
