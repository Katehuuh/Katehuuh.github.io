// From Template: a changed MetaHuman mesh back in the MetaHuman's vertex order (MwhTemplateMatch.h)

#include "MwhTemplateMatch.h"

#include "Algo/BinarySearch.h"
#include "Containers/HashTable.h"
#include "DNAReader.h"
#include "MwhBodyModel.h"
#include "MwhFaceModel.h"
#include "MwhUtil.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhTemplate, Log, All);

namespace MwhTemplateImpl
{
	using MwhTemplate::FReference;

	/** How far a texture coordinate may be from the MetaHuman's (the Creator's own threshold) */
	constexpr float UvTolerance = UE_KINDA_SMALL_NUMBER;
	/** Coordinates this close to the nearest one are as near as it (a file with six decimals rounds them) */
	constexpr float UvSlack = 2.0e-6f;

	/** The index of a slot's mesh in a face DNA (the Creator's FaceToDnaMeshIndexMapping) */
	constexpr uint16 FaceMeshes[] = { 0, 3, 4, 1 };

	/** A DNA mesh's texture coordinates and neighbours per vertex; false when the reader has no such geometry */
	bool ReadTopology(const IDNAReader& Dna, uint16 Mesh, FReference& Out)
	{
		if (Mesh >= Dna.GetMeshCount())
		{
			return false;
		}
		Out.NumVertices = int32(Dna.GetVertexPositionCount(Mesh));
		const int32 NumLayouts = int32(Dna.GetVertexLayoutCount(Mesh));
		const int32 NumUvs = int32(Dna.GetVertexTextureCoordinateCount(Mesh));
		if (Out.NumVertices == 0 || NumLayouts == 0 || NumUvs == 0)
		{
			return false;
		}
		TArray<int32> PositionOf;
		PositionOf.SetNumUninitialized(NumLayouts);
		// (pairs of a vertex and what belongs to it, sorted: each once)
		TArray<TPair<int32, int32>> Pairs;
		auto Pack = [&Pairs, &Out](TArray<int32>& Start, TFunctionRef<void(int32)> Add)
		{
			Pairs.Sort([](const TPair<int32, int32>& A, const TPair<int32, int32>& B) { return A.Key != B.Key ? A.Key < B.Key : A.Value < B.Value; });
			Start.Init(0, Out.NumVertices + 1);
			for (int32 Index = 0; Index < Pairs.Num(); ++Index)
			{
				if (Index == 0 || !(Pairs[Index] == Pairs[Index - 1]))
				{
					++Start[Pairs[Index].Key + 1];
					Add(Pairs[Index].Value);
				}
			}
			for (int32 Vertex = 0; Vertex < Out.NumVertices; ++Vertex)
			{
				Start[Vertex + 1] += Start[Vertex];
			}
			Pairs.Reset();
		};
		for (int32 Layout = 0; Layout < NumLayouts; ++Layout)
		{
			const FVertexLayout L = Dna.GetVertexLayout(Mesh, uint32(Layout));
			PositionOf[Layout] = int32(L.Position);
			if (int32(L.Position) < 0 || int32(L.Position) >= Out.NumVertices || int32(L.TextureCoordinate) < 0 || int32(L.TextureCoordinate) >= NumUvs)
			{
				return false;
			}
			Pairs.Emplace(int32(L.Position), int32(L.TextureCoordinate));
		}
		Pack(Out.UvStart, [&](int32 Uv)
			{
				const FTextureCoordinate T = Dna.GetVertexTextureCoordinate(Mesh, uint32(Uv));
				// (a DNA counts v from the bottom, the engine's meshes from the top)
				Out.Uvs.Add(FVector2f(T.U, 1.f - T.V));
			});
		for (uint32 Face = 0; Face < Dna.GetFaceCount(Mesh); ++Face)
		{
			const TArrayView<const uint32> Corners = Dna.GetFaceVertexLayoutIndices(Mesh, Face);
			for (int32 Corner = 0; Corner < Corners.Num(); ++Corner)
			{
				const uint32 This = Corners[Corner], Next = Corners[(Corner + 1) % Corners.Num()];
				if (This >= uint32(NumLayouts) || Next >= uint32(NumLayouts))
				{
					return false;
				}
				Pairs.Emplace(PositionOf[int32(This)], PositionOf[int32(Next)]);
				Pairs.Emplace(PositionOf[int32(Next)], PositionOf[int32(This)]);
			}
		}
		Pack(Out.NeighbourStart, [&Out](int32 Neighbour) { Out.Neighbours.Add(Neighbour); });
		return true;
	}

	/** A part's corners by their texture coordinates */
	class FUvGrid
	{
	public:
		explicit FUvGrid(const FMwhMeshPart& InPart)
			: Part(InPart)
			, Table(FMath::RoundUpToPowerOfTwo(uint32(FMath::Clamp(InPart.CornerUv.Num(), 64, 1 << 20))), uint32(FMath::Max(1, InPart.CornerUv.Num())))
		{
			for (int32 Corner = 0; Corner < Part.CornerUv.Num(); ++Corner)
			{
				const FVector2f& Uv = Part.CornerUv[Corner];
				if (FMath::IsFinite(Uv.X) && FMath::IsFinite(Uv.Y) && Uv.GetAbsMax() < 1.0e4f)
				{
					Table.Add(KeyOf(CellOf(Uv.X), CellOf(Uv.Y)), uint32(Corner));
				}
			}
		}

		/** The corners nearest to a coordinate, within the tolerance; none when there is no such corner */
		void Near(const FVector2f& Uv, TArray<int32>& OutCorners) const
		{
			OutCorners.Reset();
			float Best = UvTolerance;
			int32 Looked = 0;
			for (int32 X = CellOf(Uv.X - UvTolerance); X <= CellOf(Uv.X + UvTolerance); ++X)
			{
				for (int32 Y = CellOf(Uv.Y - UvTolerance); Y <= CellOf(Uv.Y + UvTolerance); ++Y)
				{
					// (a file with every coordinate at one place would be looked through once per vertex: it is no MetaHuman's anyway)
					for (uint32 Corner = Table.First(KeyOf(X, Y)); Table.IsValid(Corner) && ++Looked < 20000; Corner = Table.Next(Corner))
					{
						const FVector2f& At = Part.CornerUv[int32(Corner)];
						const float Distance = FVector2f::Distance(At, Uv);
						// (its own cell only: two cells can share a list)
						if (Distance <= Best + UvSlack && CellOf(At.X) == X && CellOf(At.Y) == Y)
						{
							Best = FMath::Min(Best, Distance);
							OutCorners.Add(int32(Corner));
						}
					}
				}
			}
			OutCorners.RemoveAllSwap([&](int32 Corner) { return FVector2f::Distance(Part.CornerUv[Corner], Uv) > Best + UvSlack; });
		}

	private:
		static int32 CellOf(float V) { return FMath::FloorToInt32(V * 1024.f); }
		static uint32 KeyOf(int32 X, int32 Y) { return (uint32(X) * 73856093u) ^ (uint32(Y) * 19349663u); }

		const FMwhMeshPart& Part;
		FHashTable Table;
	};

	/** Which side an eye is on: 1 the character's left (x grows to it), -1 the right, 0 no eye */
	float SideOf(EMwhTemplateSlot Slot)
	{
		return Slot == EMwhTemplateSlot::LeftEye ? 1.f : Slot == EMwhTemplateSlot::RightEye ? -1.f : 0.f;
	}

	/** How many of the MetaHuman's vertices have no point in the part, looking at every Step-th one */
	int32 CountMissing(const FReference& Reference, const FUvGrid& Grid, int32 Step)
	{
		TArray<int32> Corners;
		int32 Missing = 0;
		for (int32 Vertex = 0; Vertex < Reference.NumVertices; Vertex += Step)
		{
			bool bFound = false;
			for (int32 Uv = Reference.UvStart[Vertex]; Uv < Reference.UvStart[Vertex + 1] && !bFound; ++Uv)
			{
				Grid.Near(Reference.Uvs[Uv], Corners);
				bFound = !Corners.IsEmpty();
			}
			Missing += bFound ? 0 : 1;
		}
		return Missing;
	}

	/**
	 * The part's points in the MetaHuman's order by their texture coordinates. Where several points have a vertex's coordinates (the halves of a
	 * mirrored piece, two meshes joined into one), the one connected to the points its neighbours have is taken. False when a vertex has no point.
	 */
	bool MatchByUvs(const FMwhMeshPart& Part, const FReference& Reference, const FUvGrid& Grid, float Side, TArray<FVector3f>& Out)
	{
		using FChoices = TArray<int32, TInlineAllocator<4>>;
		TArray<int32> Chosen;
		Chosen.Init(INDEX_NONE, Reference.NumVertices);
		TMap<int32, FChoices> Undecided;
		TArray<int32> Corners;
		for (int32 Vertex = 0; Vertex < Reference.NumVertices; ++Vertex)
		{
			// the points found, and at how many of the vertex's coordinates (a vertex on a seam has several)
			TArray<TPair<int32, int32>, TInlineAllocator<8>> Found;
			int32 Most = 0;
			for (int32 Uv = Reference.UvStart[Vertex]; Uv < Reference.UvStart[Vertex + 1]; ++Uv)
			{
				Grid.Near(Reference.Uvs[Uv], Corners);
				TArray<int32, TInlineAllocator<8>> Here;
				for (const int32 Corner : Corners)
				{
					if (Here.Num() < 64)
					{
						Here.AddUnique(Part.CornerPoint[Corner]);
					}
				}
				for (const int32 Point : Here)
				{
					TPair<int32, int32>* Known = Found.FindByPredicate([Point](const TPair<int32, int32>& F) { return F.Key == Point; });
					if (!Known)
					{
						Known = &Found.Emplace_GetRef(Point, 0);
					}
					Most = FMath::Max(Most, ++Known->Value);
				}
			}
			if (Found.IsEmpty())
			{
				return false;
			}
			FChoices Choices;
			for (const TPair<int32, int32>& F : Found)
			{
				if (F.Value == Most && (Choices.IsEmpty() || Part.Points[F.Key] != Part.Points[Choices[0]]))
				{
					Choices.Add(F.Key);
				}
			}
			if (Choices.Num() == 1)
			{
				Chosen[Vertex] = Choices[0];
			}
			else
			{
				Undecided.Add(Vertex, MoveTemp(Choices));
			}
		}
		if (!Undecided.IsEmpty())
		{
			// the connections of the points in question, both ways, sorted
			TBitArray<> Asked(false, Part.Points.Num());
			for (const TPair<int32, FChoices>& Pair : Undecided)
			{
				for (const int32 Point : Pair.Value)
				{
					Asked[Point] = true;
				}
			}
			TArray<uint64> Edges;
			auto Edge = [](int32 From, int32 To) { return (uint64(uint32(From)) << 32) | uint32(To); };
			for (int32 Corner = 0; Corner + 2 < Part.Triangles.Num(); Corner += 3)
			{
				for (int32 Step = 0; Step < 3; ++Step)
				{
					const int32 A = Part.CornerPoint[Part.Triangles[Corner + Step]], B = Part.CornerPoint[Part.Triangles[Corner + (Step + 1) % 3]];
					if (Asked[A])
					{
						Edges.Add(Edge(A, B));
					}
					if (Asked[B])
					{
						Edges.Add(Edge(B, A));
					}
				}
			}
			Edges.Sort();
			TArray<int32> Open, Ripe;
			Undecided.GetKeys(Open);
			Open.Sort();
			// Takes a vertex's best connected point; when several are equally good only if it must
			auto Decide = [&](int32 Vertex, bool bMust)
			{
				const FChoices* Choices = Undecided.Find(Vertex);
				if (!Choices || Chosen[Vertex] != INDEX_NONE)
				{
					return;
				}
				int32 Best = INDEX_NONE, BestScore = -1;
				bool bOnly = true;
				for (const int32 Point : *Choices)
				{
					int32 Score = 0;
					for (int32 N = Reference.NeighbourStart[Vertex]; N < Reference.NeighbourStart[Vertex + 1]; ++N)
					{
						const int32 Neighbour = Chosen[Reference.Neighbours[N]];
						Score += Neighbour != INDEX_NONE && Algo::BinarySearch(Edges, Edge(Point, Neighbour)) != INDEX_NONE ? 1 : 0;
					}
					// (two eyes in one mesh: the one on the eye's own side)
					const bool bNearer = Best != INDEX_NONE && Score == BestScore && Side * (Part.Points[Point].X - Part.Points[Best].X) > 0.f;
					if (Score > BestScore || bNearer)
					{
						bOnly = Score > BestScore;
						Best = Point;
						BestScore = Score;
					}
					else if (Score == BestScore)
					{
						bOnly = false;
					}
				}
				if (bMust || (bOnly && BestScore > 0))
				{
					Chosen[Vertex] = Best;
					for (int32 N = Reference.NeighbourStart[Vertex]; N < Reference.NeighbourStart[Vertex + 1]; ++N)
					{
						Ripe.Add(Reference.Neighbours[N]);
					}
				}
			};
			auto Spread = [&]()
			{
				while (!Ripe.IsEmpty())
				{
					Decide(Ripe.Pop(EAllowShrinking::No), false);
				}
			};
			for (const int32 Vertex : Open)
			{
				Decide(Vertex, false);
				Spread();
			}
			// (what no neighbour decides, a piece that is there twice as a whole, starts at one point and goes on along its own connections)
			for (const int32 Vertex : Open)
			{
				Decide(Vertex, true);
				Spread();
			}
			UE_LOGF(LogMwhTemplate, Display, "MWH template: %d of %d vertices had more than one point at their coordinates", Open.Num(), Reference.NumVertices);
		}
		Out.SetNumUninitialized(Reference.NumVertices);
		for (int32 Vertex = 0; Vertex < Reference.NumVertices; ++Vertex)
		{
			Out[Vertex] = Part.Points[Chosen[Vertex]];
		}
		return true;
	}

	FVector3f MiddleOf(TConstArrayView<FVector3f> Points)
	{
		FVector3d Sum = FVector3d::ZeroVector;
		for (const FVector3f& Point : Points)
		{
			Sum += FVector3d(Point);
		}
		return FVector3f(Sum / double(FMath::Max(1, Points.Num())));
	}

	/** The mean distance of points from their middle (root of the squares): their size, however they are turned */
	float SizeOf(TConstArrayView<FVector3f> Points)
	{
		const FVector3f Middle = MiddleOf(Points);
		double Sum = 0.0;
		for (const FVector3f& Point : Points)
		{
			Sum += double((Point - Middle).SizeSquared());
		}
		return float(FMath::Sqrt(Sum / double(FMath::Max(1, Points.Num()))));
	}

	/** The mean length of the MetaHuman's edges on some points, against their size: in another order the edges cross the whole mesh */
	float EdgeShare(const FReference& Reference, const TArray<FVector3f>& Points)
	{
		double Sum = 0.0;
		for (int32 Vertex = 0; Vertex < Reference.NumVertices; ++Vertex)
		{
			for (int32 N = Reference.NeighbourStart[Vertex]; N < Reference.NeighbourStart[Vertex + 1]; ++N)
			{
				Sum += double(FVector3f::Distance(Points[Vertex], Points[Reference.Neighbours[N]]));
			}
		}
		return float(Sum / double(FMath::Max(1, Reference.Neighbours.Num()))) / FMath::Max(SizeOf(Points), UE_SMALL_NUMBER);
	}

	/** How well a part's name and place speak for a slot: 2 its name says so, 1 nothing against it, 0 it is the other eye */
	int32 RankOf(const FMwhMeshPart& Part, EMwhTemplateSlot Slot)
	{
		const FString Name = Part.Name.ToLower();
		const float Side = SideOf(Slot);
		if (Side == 0.f)
		{
			return Name.Contains(MwhTemplate::SlotName(Slot)) ? 2 : 1;
		}
		// ("eyeLeft_lod0_mesh", "eye_l", "LeftEye")
		const bool bLeft = Name.Contains(TEXT("left")) || Name.Contains(TEXT("eye_l")) || Name.Contains(TEXT("l_eye"));
		const bool bRight = Name.Contains(TEXT("right")) || Name.Contains(TEXT("eye_r")) || Name.Contains(TEXT("r_eye"));
		if (bLeft != bRight)
		{
			return bLeft == (Side > 0.f) ? 2 : 0;
		}
		// (a mesh across the middle holds both)
		const float X = MiddleOf(Part.Points).X;
		return Side * X >= 0.f || FMath::Abs(X) < 0.1f * SizeOf(Part.Points) ? 1 : 0;
	}

	/** The points of a part in its own order when it has as many as the MetaHuman's mesh: its vertices as the file lists them, or its places */
	bool TakeByOrder(const FMwhMeshPart& Part, int32 Num, TArray<FVector3f>& Out)
	{
		if (Part.CornerPoint.Num() == Num && Part.Points.Num() != Num)
		{
			Out.Reset(Num);
			for (const int32 Point : Part.CornerPoint)
			{
				Out.Add(Part.Points[Point]);
			}
			return true;
		}
		if (Part.Points.Num() == Num)
		{
			Out = Part.Points;
			return true;
		}
		return false;
	}

	/** The parts of a file, its objects that are split by material, and all of it, one after the other */
	void ForEachCandidate(const FMwhMeshFile& File, TFunctionRef<void(const FMwhMeshPart&, bool)> Look)
	{
		TMap<int32, TArray<int32>> Objects;
		TArray<int32> All;
		for (int32 Index = 0; Index < File.Parts.Num(); ++Index)
		{
			Look(File.Parts[Index], /*bWhole*/ false);
			Objects.FindOrAdd(File.Parts[Index].Object).Add(Index);
			All.Add(Index);
		}
		for (const TPair<int32, TArray<int32>>& Object : Objects)
		{
			if (Object.Value.Num() > 1 && Object.Value.Num() < All.Num())
			{
				Look(File.Join(Object.Value), /*bWhole*/ false);
			}
		}
		if (All.Num() > 1)
		{
			Look(File.Join(All), /*bWhole*/ true);
		}
	}

	/** The slot's mesh in a file, in the MetaHuman's order but in the file's own size and place; false with why */
	bool Find(const FMwhMeshFile& File, EMwhTemplateSlot Slot, const FReference& Reference, bool bByUvs, TArray<FVector3f>& Out, FString& OutWhy)
	{
		int32 BestRank = -1, FewestMissing = MAX_int32, Largest = 0;
		bool bSameNumber = false, bAnyUvs = false;
		ForEachCandidate(File, [&](const FMwhMeshPart& Part, bool bWhole)
			{
				Largest = bWhole ? Largest : FMath::Max(Largest, Part.Points.Num());
				bSameNumber |= Part.Points.Num() == Reference.NumVertices || Part.CornerPoint.Num() == Reference.NumVertices;
				bAnyUvs |= Part.bHasUvs;
				// (all of the file together only when no mesh of it will do)
				const int32 Rank = bWhole ? 0 : RankOf(Part, Slot);
				if (Rank <= BestRank)
				{
					return;
				}
				TArray<FVector3f> Found;
				if (!bByUvs)
				{
					if (TakeByOrder(Part, Reference.NumVertices, Found))
					{
						Out = MoveTemp(Found);
						BestRank = Rank;
					}
					return;
				}
				// (one with vertices removed is looked at too, to say how many are missing)
				if (Part.CornerUv.Num() < Reference.NumVertices / 2)
				{
					return;
				}
				const FUvGrid Grid(Part);
				// (a few vertices tell another mesh; one that has them nearly all is a MetaHuman's with something missing: how much is said)
				const int32 Step = FMath::Max(1, Reference.NumVertices / 97);
				const int32 Looked = (Reference.NumVertices + Step - 1) / Step;
				if (CountMissing(Reference, Grid, Step) * 2 > Looked)
				{
					return;
				}
				if (MatchByUvs(Part, Reference, Grid, SideOf(Slot), Found))
				{
					Out = MoveTemp(Found);
					BestRank = Rank;
				}
				else
				{
					FewestMissing = FMath::Min(FewestMissing, CountMissing(Reference, Grid, 1));
				}
			});
		if (BestRank >= 0)
		{
			return true;
		}
		const TCHAR* Name = MwhTemplate::SlotName(Slot);
		if (!bByUvs)
		{
			OutWhy = FString::Printf(TEXT("%s has no mesh with the %d vertices of a MetaHuman's %s (its largest has %d). If the mesh still has its UVs, turn on Match Vertices by UVs."),
				*File.Name, Reference.NumVertices, Name, Largest);
		}
		else if (FewestMissing != MAX_int32)
		{
			OutWhy = FString::Printf(TEXT("%s: %d of the %d vertices of a MetaHuman's %s are missing. Vertices were removed, or the UVs were changed; both must stay as they were."),
				*File.Name, FewestMissing, Reference.NumVertices, Name);
		}
		else
		{
			OutWhy = FString::Printf(TEXT("%s holds no MetaHuman %s: %s.%s"), *File.Name, Name,
				bAnyUvs ? TEXT("its UVs are not those of the MetaHuman's mesh") : TEXT("its mesh has no UVs, by which the vertices are found"),
				bSameNumber ? TEXT(" If its vertices are still in the MetaHuman's own order, turn off Match Vertices by UVs.") : TEXT(""));
		}
		return false;
	}

	/** What a file's numbers mean: centimeters each, and which axis is up */
	struct FUnits
	{
		float Scale = 1.f;
		bool bZUp = false;
		FVector3f operator()(const FVector3f& V) const
		{
			// (read as Y up, front along +Z; a file with Z up has its front along -Y)
			return (bZUp ? FVector3f(V.X, -V.Z, V.Y) : V) * Scale;
		}
	};

	/** The units under which the points are the character's mesh: a power of ten; false when their size is no person's in any */
	bool ReadUnits(const TArray<FVector3f>& Points, const TArray<FVector3f>& Shown, bool bLoose, FUnits& Out)
	{
		const float Size = SizeOf(Points), Wanted = SizeOf(Shown);
		if (Size < 1.0e-6f || Wanted < 1.0e-6f)
		{
			return false;
		}
		const int32 Power = FMath::RoundToInt32(FMath::LogX(10.f, Wanted / Size));
		if (FMath::Abs(Power) > 4)
		{
			return false;
		}
		Out.Scale = FMath::Pow(10.f, float(Power));
		if (bLoose)
		{
			// (the way up under which the points lie closer to the character's)
			FUnits Upright = Out;
			Upright.bZUp = true;
			const FVector3f Middle = MiddleOf(Points), ShownMiddle = MiddleOf(Shown);
			double AsRead = 0.0, Turned = 0.0;
			for (int32 Index = 0; Index < Points.Num(); ++Index)
			{
				const FVector3f To = Shown[Index] - ShownMiddle;
				AsRead += double((Out(Points[Index] - Middle) - To).SizeSquared());
				Turned += double((Upright(Points[Index] - Middle) - To).SizeSquared());
			}
			Out.bZUp = Turned < AsRead;
		}
		return true;
	}

	/** A turn, a scale and a move */
	struct FSimilarity
	{
		FQuat Rotation = FQuat::Identity;
		double Scale = 1.0;
		FVector From = FVector::ZeroVector;
		FVector To = FVector::ZeroVector;
		FVector3f operator()(const FVector3f& V) const
		{
			return FVector3f(Rotation.RotateVector(FVector(V) - From) * Scale + To);
		}
	};

	/** The similarity that brings Points closest to Target, vertex to vertex (Horn 1987: the turn is the quaternion that is the largest
	 *  eigenvector of a 4 by 4 matrix, found by Jacobi's rotations) */
	FSimilarity Closest(const TArray<FVector3f>& Points, const TArray<FVector3f>& Target)
	{
		FSimilarity Out;
		Out.From = FVector(MiddleOf(Points));
		Out.To = FVector(MiddleOf(Target));
		Out.Scale = double(SizeOf(Target)) / FMath::Max(double(SizeOf(Points)), 1.0e-9);
		double S[3][3] = {};
		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			const FVector A = FVector(Points[Index]) - Out.From, B = FVector(Target[Index]) - Out.To;
			for (int32 Row = 0; Row < 3; ++Row)
			{
				for (int32 Column = 0; Column < 3; ++Column)
				{
					S[Row][Column] += A[Row] * B[Column];
				}
			}
		}
		double N[4][4] = {
			{ S[0][0] + S[1][1] + S[2][2], S[1][2] - S[2][1], S[2][0] - S[0][2], S[0][1] - S[1][0] },
			{ S[1][2] - S[2][1], S[0][0] - S[1][1] - S[2][2], S[0][1] + S[1][0], S[2][0] + S[0][2] },
			{ S[2][0] - S[0][2], S[0][1] + S[1][0], S[1][1] - S[0][0] - S[2][2], S[1][2] + S[2][1] },
			{ S[0][1] - S[1][0], S[2][0] + S[0][2], S[1][2] + S[2][1], S[2][2] - S[0][0] - S[1][1] } };
		double V[4][4] = { { 1.0, 0.0, 0.0, 0.0 }, { 0.0, 1.0, 0.0, 0.0 }, { 0.0, 0.0, 1.0, 0.0 }, { 0.0, 0.0, 0.0, 1.0 } };
		for (int32 Sweep = 0; Sweep < 40; ++Sweep)
		{
			for (int32 P = 0; P < 3; ++P)
			{
				for (int32 Q = P + 1; Q < 4; ++Q)
				{
					if (FMath::Abs(N[P][Q]) <= 1.0e-12 * (FMath::Abs(N[P][P]) + FMath::Abs(N[Q][Q])))
					{
						continue;
					}
					const double Theta = (N[Q][Q] - N[P][P]) / (2.0 * N[P][Q]);
					const double T = (Theta >= 0.0 ? 1.0 : -1.0) / (FMath::Abs(Theta) + FMath::Sqrt(Theta * Theta + 1.0));
					const double C = 1.0 / FMath::Sqrt(T * T + 1.0), D = T * C;
					for (int32 K = 0; K < 4; ++K)
					{
						const double KP = N[K][P], KQ = N[K][Q];
						N[K][P] = C * KP - D * KQ;
						N[K][Q] = D * KP + C * KQ;
					}
					for (int32 K = 0; K < 4; ++K)
					{
						const double PK = N[P][K], QK = N[Q][K];
						N[P][K] = C * PK - D * QK;
						N[Q][K] = D * PK + C * QK;
					}
					for (int32 K = 0; K < 4; ++K)
					{
						const double KP = V[K][P], KQ = V[K][Q];
						V[K][P] = C * KP - D * KQ;
						V[K][Q] = D * KP + C * KQ;
					}
				}
			}
		}
		int32 Best = 0;
		for (int32 K = 1; K < 4; ++K)
		{
			Best = N[K][K] > N[Best][Best] ? K : Best;
		}
		Out.Rotation = FQuat(V[1][Best], V[2][Best], V[3][Best], V[0][Best]);
		Out.Rotation.Normalize();
		return Out;
	}
}

bool FMwhTemplateFiles::HasAny() const
{
	for (const TSharedPtr<const FMwhMeshFile>& File : Slots)
	{
		if (File.IsValid())
		{
			return true;
		}
	}
	return false;
}

const TCHAR* MwhTemplate::SlotName(EMwhTemplateSlot Slot)
{
	switch (Slot)
	{
	case EMwhTemplateSlot::Head: return TEXT("head");
	case EMwhTemplateSlot::LeftEye: return TEXT("left eye");
	case EMwhTemplateSlot::RightEye: return TEXT("right eye");
	case EMwhTemplateSlot::Teeth: return TEXT("teeth");
	default: return TEXT("body");
	}
}

bool MwhTemplate::FReferences::Read(const FMwhFaceModel& Face, FMwhBodyModel* Body, const FString& BodyArchetypeDna, bool bWantBody, FString& OutWhy)
{
	using namespace MwhTemplateImpl;
	const IDNAReader* FaceDna = Face.ArchetypeDna();
	const TArray<FVector3f>& FaceVertices = Face.CommittedVertices();
	for (int32 Slot = 0; Slot < int32(EMwhTemplateSlot::Body); ++Slot)
	{
		FReference& Reference = Slots[Slot];
		Reference = FReference();
		const int32 Start = Face.MeshStart(FaceMeshes[Slot]);
		if (!FaceDna || Start < 0 || !ReadTopology(*FaceDna, FaceMeshes[Slot], Reference) || Start + Reference.NumVertices > FaceVertices.Num())
		{
			OutWhy = TEXT("The face model is not ready for a mesh import. Try again in a moment.");
			return false;
		}
		Reference.Shown.Reserve(Reference.NumVertices);
		for (int32 Vertex = 0; Vertex < Reference.NumVertices; ++Vertex)
		{
			Reference.Shown.Add(MwhUtil::DnaToMesh(FaceVertices[Start + Vertex]));
		}
	}
	FReference& BodyReference = Slots[int32(EMwhTemplateSlot::Body)];
	BodyReference = FReference();
	if (!bWantBody)
	{
		return true;
	}
	const IDNAReader* BodyDna = Body ? Body->Archetype(BodyArchetypeDna, OutWhy) : nullptr;
	if (!BodyDna)
	{
		OutWhy = TEXT("The body model could not be loaded for a mesh import. Try again.");
		return false;
	}
	const TArray<int32>& ToCombined = Body->BodyToCombinedLod0();
	const TArray<FVector3f>& BodyVertices = Body->CommittedVertices();
	if (!ReadTopology(*BodyDna, 0, BodyReference) || ToCombined.Num() != BodyReference.NumVertices)
	{
		OutWhy = TEXT("The body model is not ready for a mesh import. Try again in a moment.");
		return false;
	}
	BodyReference.Shown.Reserve(BodyReference.NumVertices);
	for (const int32 Vertex : ToCombined)
	{
		if (!BodyVertices.IsValidIndex(Vertex))
		{
			OutWhy = TEXT("The body model is not ready for a mesh import. Try again in a moment.");
			return false;
		}
		BodyReference.Shown.Add(MwhUtil::DnaToMesh(BodyVertices[Vertex]));
	}
	return true;
}

bool MwhTemplate::Holds(const FMwhMeshFile& File, EMwhTemplateSlot Slot, const FReference& Reference)
{
	using namespace MwhTemplateImpl;
	bool bHolds = false;
	ForEachCandidate(File, [&](const FMwhMeshPart& Part, bool bWhole)
		{
			if (bHolds || (!bWhole && RankOf(Part, Slot) == 0))
			{
				return;
			}
			TArray<FVector3f> Unused;
			if (!bWhole && TakeByOrder(Part, Reference.NumVertices, Unused))
			{
				bHolds = true;
			}
			else if (Part.CornerUv.Num() >= Reference.NumVertices / 2)
			{
				// (nearly all of its vertices: a mesh with a hole in it belongs to the slot, and Apply says what is wrong with it. All of a file that
				// holds one eye would do for the other eye as well)
				const int32 Step = FMath::Max(1, Reference.NumVertices / 97);
				const int32 Looked = (Reference.NumVertices + Step - 1) / Step;
				bHolds = (SideOf(Slot) == 0.f || !bWhole) && CountMissing(Reference, FUvGrid(Part), Step) * 10 <= Looked;
			}
		});
	return bHolds;
}

int32 MwhTemplate::MissingIn(const FMwhMeshFile& File, const FReference& Reference)
{
	using namespace MwhTemplateImpl;
	int32 Fewest = Reference.NumVertices;
	ForEachCandidate(File, [&](const FMwhMeshPart& Part, bool)
		{
			if (Part.CornerUv.Num() < Reference.NumVertices / 10)
			{
				return;
			}
			const FUvGrid Grid(Part);
			// (another mesh of the character has next to none of these texture coordinates, 2 in 100 at most: the eyes' cartilage of the head's)
			const int32 Step = FMath::Max(1, Reference.NumVertices / 97);
			const int32 Looked = (Reference.NumVertices + Step - 1) / Step;
			if ((Looked - CountMissing(Reference, Grid, Step)) * 10 >= Looked)
			{
				Fewest = FMath::Min(Fewest, CountMissing(Reference, Grid, 1));
			}
		});
	return Fewest < Reference.NumVertices ? Fewest : 0;
}

bool MwhTemplate::Match(const FMwhTemplateFiles& Files, const FReferences& References, bool bByUvs, FMwhTemplateVertices& Out, FString& OutWhy)
{
	using namespace MwhTemplateImpl;
	Out = FMwhTemplateVertices();
	constexpr int32 NumSlots = int32(EMwhTemplateSlot::Num);
	const double Start = FPlatformTime::Seconds();
	for (int32 Slot = 0; Slot < NumSlots; ++Slot)
	{
		const TSharedPtr<const FMwhMeshFile>& File = Files.Slots[Slot];
		if (!File.IsValid())
		{
			continue;
		}
		const FReference& Reference = References.Slots[Slot];
		if (!Find(*File, EMwhTemplateSlot(Slot), Reference, bByUvs, Out.Slots[Slot], OutWhy))
		{
			return false;
		}
		// (points so far apart along the MetaHuman's edges are in another order than its own)
		if (!bByUvs && EdgeShare(Reference, Out.Slots[Slot]) > 4.f * EdgeShare(Reference, Reference.Shown))
		{
			OutWhy = FString::Printf(TEXT("The vertices of the %s in %s are in another order than the MetaHuman's. Turn on Match Vertices by UVs."), SlotName(EMwhTemplateSlot(Slot)), *File->Name);
			return false;
		}
	}
	// The units: those of a file's largest mesh count for all it holds (body, head, then teeth and eyes), and so does the move that puts its body on the
	// character's floor
	constexpr EMwhTemplateSlot BySize[] = { EMwhTemplateSlot::Body, EMwhTemplateSlot::Head, EMwhTemplateSlot::Teeth, EMwhTemplateSlot::LeftEye, EMwhTemplateSlot::RightEye };
	TMap<const FMwhMeshFile*, TPair<FUnits, FVector3f>> Known;
	for (const EMwhTemplateSlot Slot : BySize)
	{
		TArray<FVector3f>& Points = Out[Slot];
		if (Points.IsEmpty())
		{
			continue;
		}
		const FMwhMeshFile& File = *Files[Slot];
		const TArray<FVector3f>& Shown = References[Slot].Shown;
		TPair<FUnits, FVector3f>* How = Known.Find(&File);
		if (!How)
		{
			FUnits Units;
			if (!ReadUnits(Points, Shown, File.bLoose, Units))
			{
				OutWhy = FString::Printf(TEXT("The %s in %s is far too large or too small for a person."), SlotName(Slot), *File.Name);
				return false;
			}
			FVector3f Move = FVector3f::ZeroVector;
			if (Slot == EMwhTemplateSlot::Body)
			{
				float Floor = UE_BIG_NUMBER, ShownFloor = UE_BIG_NUMBER;
				for (int32 Vertex = 0; Vertex < Points.Num(); ++Vertex)
				{
					Floor = FMath::Min(Floor, Units(Points[Vertex]).Z);
					ShownFloor = FMath::Min(ShownFloor, Shown[Vertex].Z);
				}
				const FVector3f Away = MiddleOf(Shown) - Units(MiddleOf(Points));
				// (a body that stands where the character does keeps its place to the hair: only one that was moved away is brought back)
				if (FVector2f(Away.X, Away.Y).Size() > 10.f || FMath::Abs(ShownFloor - Floor) > 10.f)
				{
					Move = FVector3f(Away.X, Away.Y, ShownFloor - Floor);
				}
			}
			How = &Known.Emplace(&File, TPair<FUnits, FVector3f>(Units, Move));
			UE_LOGF(LogMwhTemplate, Display, "MWH template: %ls read at %.4f of its unit, %ls up, moved by (%.1f, %.1f, %.1f) cm", *File.Name, Units.Scale, Units.bZUp ? TEXT("Z") : TEXT("Y"),
				Move.X, Move.Y, Move.Z);
		}
		float Farthest = 0.f;
		for (int32 Vertex = 0; Vertex < Points.Num(); ++Vertex)
		{
			Points[Vertex] = How->Key(Points[Vertex]) + How->Value;
			Farthest = FMath::Max(Farthest, FVector3f::Distance(Points[Vertex], Shown[Vertex]));
		}
		Out.bBodyAsShown |= Slot == EMwhTemplateSlot::Body && Farthest < 0.01f;
		UE_LOGF(LogMwhTemplate, Display, "MWH template: %ls from %ls, %d vertices, at most %.3f cm from the character's", SlotName(Slot), *File.Name, Points.Num(), Farthest);
	}
	UE_LOGF(LogMwhTemplate, Display, "MWH template: matched in %.0f ms", MwhUtil::MsSince(Start));
	return true;
}

FString MwhTemplate::PlaceHead(TArray<TArray<FVector3f>*>& Parts, const TArray<FVector3f>& Shown, uint8 Alignment)
{
	using namespace MwhTemplateImpl;
	if (Parts.IsEmpty() || Parts[0]->Num() != Shown.Num())
	{
		return TEXT("as it is");
	}
	FSimilarity How = Closest(*Parts[0], Shown);
	const double Away = FVector::Distance(How.From, How.To), Turn = FMath::RadiansToDegrees(How.Rotation.AngularDistance(FQuat::Identity));
	const FString Measured = FString::Printf(TEXT("%.1f cm away, turned %.1f degrees, size %.3f"), Away, Turn, 1.0 / FMath::Max(How.Scale, 1.0e-9));
	// (not aligned, but nowhere near the body: a head must sit on it, so it is aligned after all)
	Alignment = Alignment == 0 && Away > 20.0 ? uint8(4) : Alignment;
	if (Alignment == 0 || (Alignment == 255 && Away < 12.0 && Turn < 20.0 && How.Scale > 0.75 && How.Scale < 1.33))
	{
		return Measured + TEXT(": as it is");
	}
	const bool bScale = Alignment == 3 || Alignment >= 4, bRotation = Alignment == 2 || Alignment >= 4;
	How.Scale = bScale ? How.Scale : 1.0;
	How.Rotation = bRotation ? How.Rotation : FQuat::Identity;
	for (TArray<FVector3f>* Part : Parts)
	{
		for (FVector3f& Point : *Part)
		{
			Point = How(Point);
		}
	}
	return Measured + FString::Printf(TEXT(": moved%s%s"), bRotation ? TEXT(", turned") : TEXT(""), bScale ? TEXT(", scaled") : TEXT(""));
}
