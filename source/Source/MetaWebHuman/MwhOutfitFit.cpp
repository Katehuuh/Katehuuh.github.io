#include "MwhOutfitFit.h"

#include "Algo/AnyOf.h"
#include "Algo/Sort.h"
#include "Async/ParallelFor.h"
#include "Misc/FileHelper.h"
#include "MwhMeshBuffers.h"
#include "MwhWardrobeTypes.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"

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

void MwhOutfitFit::PushOutOfBody(const FBodySurface& Body, float Clearance, float MaxDepth, TArray<FVector3f>& Positions, const TSet<int32>* MobileBones, float MobileExtra,
	const FLayerRule* Layers, const FMixedClearance* Mixed)
{
	const int32 Num = Positions.Num();
	// per vertex: the body's normal under it, how far along it the vertex is (nothing for a vertex the body has no surface for) and the distance it keeps,
	// and (Shift) how far it has to go out
	struct FPush
	{
		FVector3f Normal = FVector3f::ZeroVector;
		float Along = TNumericLimits<float>::Max();
		float Keep = 0.f;
	};
	TArray<FPush> Push;
	Push.SetNum(Num);
	TArray<float> Shift;
	Shift.Init(0.f, Num);
	constexpr int32 Chunk = 256;
	ParallelChunks(Num, Chunk, [&](int32 Vertex)
		{
			int32 Triangle;
			FVector3f Bary;
			if (!Body.ClosestPoint(Positions[Vertex], Triangle, Bary))
			{
				return;
			}
			float Keep = Clearance;
			if ((MobileBones && MobileExtra > 0.f) || (Mixed && Mixed->ExtraCm > 0.f))
			{
				FWeights W;
				Body.WeightsAt(Triangle, Bary, MAX_TOTAL_INFLUENCES, W);
				float Mobile = 0.f, Arm = 0.f, Torso = 0.f;
				for (const TPair<int32, float>& B : W)
				{
					Mobile += MobileBones && MobileBones->Contains(B.Key) ? B.Value : 0.f;
					Arm += Mixed && Mixed->ArmBones.Contains(B.Key) ? B.Value : 0.f;
					Torso += Mixed && Mixed->TorsoBones.Contains(B.Key) ? B.Value : 0.f;
				}
				Keep += MobileExtra * Mobile;
				// (the armpit and the chest's side, where the skin is shared by the arm and the torso)
				// (full where both shares are 0.3 or more, none under 0.1: the collar's and the chest front's skin has a little of the arm's weights, the elbow's none of the torso's)
				auto Gate = [](float Share) { const float X = FMath::Clamp((Share - 0.1f) / 0.2f, 0.f, 1.f); return X * X * (3.f - 2.f * X); };
				Keep += Mixed ? Mixed->ExtraCm * Gate(Arm) * Gate(Torso) : 0.f;
			}
			FPush& P = Push[Vertex];
			P.Normal = Body.TriangleNormal(Triangle);
			P.Along = FVector3f::DotProduct(Positions[Vertex] - Body.PointAt(Triangle, Bary), P.Normal);
			P.Keep = Keep;
			Shift[Vertex] = P.Along < Keep && P.Along > -MaxDepth ? Keep - P.Along : 0.f;
		});
	const FTopology::FLod* Surface = Layers && Layers->Topology && Layers->Topology->Lods.IsValidIndex(Layers->Lod) && Layers->Topology->Lods[Layers->Lod].NumVertices == Num
		? &Layers->Topology->Lods[Layers->Lod] : nullptr;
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

int32 MwhOutfitFit::LockLayerWeights(const FTopology::FLod& Lod, TArray<FWeights>& Weights)
{
	const int32 Num = Lod.NumVertices;
	if (Num == 0 || Weights.Num() != Num || Lod.LayerOuter.Num() != Num)
	{
		return 0;
	}
	// (the outermost layer first: the vertices over one that has another over it are done before it, in passes: a stack is three layers at most)
	int32 Locked = 0;
	for (int32 Pass = 0; Pass < 3; ++Pass)
	{
		for (int32 Vertex = 0; Vertex < Num; ++Vertex)
		{
			const int32 Outer = Lod.LayerOuter[Vertex];
			if (Outer != INDEX_NONE && !Weights[Outer].IsEmpty())
			{
				Locked += Pass == 0 ? 1 : 0;
				Weights[Vertex] = Weights[Outer];
			}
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
		// the layers of cloth a few mm apart in the cooked shape (the cooked normals: a placket, a collar, a hem folded over): per vertex the nearest vertex under it, along its normal
		// (0.12 to 2 cm, the vector to it making up 0.85 of its length along the normal) that does not lie in its own sheet (within two rings of it) and faces the same way or the opposite
		Lod.LayerPartner.Init(INDEX_NONE, NumVertices);
		Lod.LayerOuter.Init(INDEX_NONE, NumVertices);
		if (Layout.Positions.Num() == NumVertices && Layout.PackedTangents.Num() >= NumVertices * MwhMesh::TangentStride(Layout.bHighPrecisionTangents))
		{
			constexpr float Reach = 2.f, MinGap = 0.12f, Perpendicular = 0.85f, Parallel = 0.5f;
			const TArray<FVector3f>& RestP = Layout.Positions;
			TArray<int32> All;
			All.Reserve(NumVertices);
			for (int32 V = 0; V < NumVertices; ++V)
			{
				All.Add(V);
			}
			const FVertexGrid Grid(RestP, All, Reach);
			TArray<float> OuterDistance;
			OuterDistance.Init(TNumericLimits<float>::Max(), NumVertices);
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
				float Best = TNumericLimits<float>::Max();
				int32 BestU = INDEX_NONE;
				Grid.ForNear(RestP[V], [&](int32 U)
					{
						const FVector3f D = RestP[V] - RestP[U];
						const float Length = D.Size();
						if (Length < UE_SMALL_NUMBER || Length > Reach || Length >= Best || Own.Contains(U))
						{
							return;
						}
						const float Along = FVector3f::DotProduct(D, N);
						if (Along < MinGap || Along < Perpendicular * Length)
						{
							return;
						}
						if (FMath::Abs(FVector3f::DotProduct(N, MwhMesh::CookedNormal(Layout.PackedTangents.GetData(), Layout.bHighPrecisionTangents, U))) < Parallel)
						{
							return;
						}
						Best = Length;
						BestU = U;
					});
				if (BestU != INDEX_NONE)
				{
					Lod.LayerPartner[V] = BestU;
					if (Best < OuterDistance[BestU])
					{
						OuterDistance[BestU] = Best;
						Lod.LayerOuter[BestU] = V;
					}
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
MwhOutfitFit::FStretchBoundStats MwhOutfitFit::BoundWeightGradient(const FTopology::FLod& Lod, TConstArrayView<FVector3f> Positions, const FStretchBound& Bound, TArray<FWeights>& Weights)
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
	// each vertex's share of its weight in each group of bones
	TArray<float> Share;
	Share.SetNumZeroed(Num * MaxGroups);
	auto Regroup = [&](int32 V)
	{
		float* S = Share.GetData() + V * MaxGroups;
		for (int32 G = 0; G < MaxGroups; ++G)
		{
			S[G] = 0.f;
		}
		for (const TPair<int32, float>& B : Weights[V])
		{
			const int32 G = Bound.BoneGroup.IsValidIndex(B.Key) ? Bound.BoneGroup[B.Key] : 0;
			S[G < NumGroups ? G : 0] += B.Value;
		}
	};
	for (int32 V = 0; V < Num; ++V)
	{
		Regroup(V);
	}
	// the relative motion an edge carries (the sum over the groups of their Reach times the change in their share) against what its length allows
	auto Violates = [&](int32 A, int32 B)
	{
		const float* SA = Share.GetData() + A * MaxGroups;
		const float* SB = Share.GetData() + B * MaxGroups;
		float Motion = 0.f;
		for (int32 G = 1; G < NumGroups; ++G)
		{
			Motion += Bound.GroupReachCm[G] * FMath::Abs(SA[G] - SB[G]);
		}
		return Motion > (Bound.MaxGrowth - 1.f) * FMath::Max(FVector3f::Distance(Positions[A], Positions[B]), Bound.MinEdgeCm);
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
			if (Violates(V, Around[A]))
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
				if (Violates(V, Around[A]))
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
			Stats.LeftViolating += Around[A] > V && Violates(V, Around[A]) ? 1 : 0;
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
	const FPoseSet& Poses, const FBodySurface& Body, const FPoseCorrectiveSettings& Settings, FPoseCorrectives& Out)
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
			// the moves, in the rest pose: through the inverse of each vertex's blended bone matrix
			const TArray<FSkelMeshSkinWeightInfo>& LodWeights = Weights[LodIndex];
			for (int32 V = 0; V < Num; ++V)
			{
				const int32 L = W.Side[V];
				// (less of the move, and past PastTo none, for cloth that hangs from the limb's next joint: see FLodWork::Past)
				const FVector3f Move = (W.Shape[V] - W.Posed[V]) * (1.f - FMath::SmoothStep(Settings.PastFrom, Settings.PastTo, W.Past[V]));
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
