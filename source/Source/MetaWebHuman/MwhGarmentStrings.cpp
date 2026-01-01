#include "MwhGarmentStrings.h"

#include "ClothingSystemRuntimeTypes.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeLock.h"
#include "MwhMeshBuffers.h"
#include "SkeletalMeshTypes.h"

namespace MwhGarmentStrings
{
	/** The chest's grid: a point every GridCm, from GridAbove over the eyelets to GridBelow under the longest string's end, GridBeside past the outer ones */
	constexpr float GridCm = 1.2f, GridAbove = 2.f, GridBelow = 4.f, GridBeside = 8.f;
	/** No cloth there */
	constexpr float NoHeight = -1000.f;
	/** Half the width of the pairs a string is mapped to (cm), and how far apart its levels are */
	constexpr float HalfPair = 0.6f, LevelCm = 1.f;
	constexpr int32 LeastLevels = 6, MostLevels = 28;

	TSharedPtr<const FDef, ESPMode::ThreadSafe> Make(const MwhOutfitFit::FTopology& Topology, TConstArrayView<MwhOutfitFit::FHungPiece> Pieces, const TArray<TArray<TArray<int32>>>& ByPiece,
		const TArray<TArray<FVector3f>>& Before, const TArray<TArray<FVector3f>>& Positions, const TArray<TArray<uint8>>& Tangents, TConstArrayView<uint8> HighPrecision, int32 MeshAsset,
		int32 NumParticles, TArray<TArray<int32>>& InOutMapped, TArray<TArray<FMeshToMeshVertData>>& InOutMapping)
	{
		if (Pieces.IsEmpty() || ByPiece.IsEmpty() || Topology.Lods.IsEmpty() || Positions.IsEmpty() || InOutMapped.Num() < ByPiece.Num() || InOutMapping.Num() < ByPiece.Num())
		{
			return nullptr;
		}
		const TArray<FVector3f>& Lod0 = Positions[0];
		TSharedRef<FDef, ESPMode::ThreadSafe> Def = MakeShared<FDef, ESPMode::ThreadSafe>();
		Def->MeshAsset = MeshAsset;
		Def->NumParticles = NumParticles;

		// the strings' own particles: pairs down each, and the straight one's two pairs
		TArray<uint32> Triangles;
		TArray<MwhOutfitFit::FRibbon> Bent, Straight;
		TArray<int32> PieceOf;
		for (int32 P = 0; P < Pieces.Num(); ++P)
		{
			const MwhOutfitFit::FHungPiece& Piece = Pieces[P];
			if (!ByPiece[0].IsValidIndex(P) || ByPiece[0][P].IsEmpty() || Piece.Under.IsEmpty() || Piece.Length < 3.f || !Lod0.IsValidIndex(Piece.Under[0].Corners[0]))
			{
				return nullptr;   // (all of them or none: what is not a rope here would be drawn from particles nobody moves)
			}
			FDef::FStringDef& One = Def->Strings.AddDefaulted_GetRef();
			One.First = Def->Rest.Num();
			One.Levels = FMath::Clamp(FMath::RoundToInt32(Piece.Length / LevelCm) + 1, LeastLevels, MostLevels);
			One.Length = Piece.Length;
			One.Radius = Piece.Radius;
			One.Vertex = ByPiece[0][P][0];
			One.EyeletBary = Piece.Under[0].Bary;
			One.FromEyelet = Piece.Place(0.f, 0.f, 0.f);
			for (int32 K = 0; K < 3; ++K)
			{
				One.Eyelet[K] = Piece.Under[0].Corners[K];   // (a vertex of the garment; an index into Vertices further down)
				One.FromEyelet -= Lod0[Piece.Under[0].Corners[K]] * Piece.Under[0].Bary[K];
			}
			PieceOf.Add(P);
			auto Lay = [&](TArray<MwhOutfitFit::FRibbon>& Out, int32 Levels)
			{
				MwhOutfitFit::FRibbon& Ribbon = Out.AddDefaulted_GetRef();
				Ribbon.Piece = P;
				Ribbon.Half = HalfPair;
				for (int32 Level = 0; Level < Levels; ++Level)
				{
					const float S = Piece.Length * float(Level) / float(Levels - 1);
					Ribbon.Levels.Add(S);
					Ribbon.Left.Add(Def->Rest.Add(Piece.Place(S, -HalfPair, 0.f)));
					Ribbon.Right.Add(Def->Rest.Add(Piece.Place(S, HalfPair, 0.f)));
					if (Level > 0)
					{
						// (to the front: side x down is out)
						const uint32 A = uint32(Ribbon.Left[Level - 1]), B = uint32(Ribbon.Right[Level - 1]), C = uint32(Ribbon.Left[Level]), D = uint32(Ribbon.Right[Level]);
						Triangles.Append({ A, B, C, B, D, C });
					}
				}
			};
			Lay(Bent, One.Levels);
			Lay(Straight, 2);
		}
		if (NumParticles + Def->Rest.Num() >= 0xFFFF)
		{
			return nullptr;
		}
		MwhOutfitFit::ParticleNormals(Triangles, Def->Rest, Def->RestNormals);

		// the chest under them, as one sees it from the front: a grid of the garment's vertices
		const FVector3f Side0 = Pieces[PieceOf[0]].Side;
		Def->Side = Side0;
		Def->Down = -FVector3f::ZAxisVector;
		Def->Out = FVector3f::CrossProduct(FVector3f::ZAxisVector, Side0).GetSafeNormal();
		Def->Origin = Pieces[PieceOf[0]].Place(0.f, 0.f, 0.f);
		float SideLow = 0.f, SideHigh = 0.f, DownLow = 0.f, DownHigh = 0.f;
		for (int32 Index = 0; Index < PieceOf.Num(); ++Index)
		{
			const FVector3f D = Pieces[PieceOf[Index]].Place(0.f, 0.f, 0.f) - Def->Origin;
			SideLow = FMath::Min(SideLow, D | Def->Side);
			SideHigh = FMath::Max(SideHigh, D | Def->Side);
			DownLow = FMath::Min(DownLow, D | Def->Down);
			DownHigh = FMath::Max(DownHigh, (D | Def->Down) + Def->Strings[Index].Length);
		}
		Def->Low = FVector2f(SideLow - GridBeside, DownLow - GridAbove);
		Def->High = FVector2f(SideHigh + GridBeside, DownHigh + GridBelow);
		Def->Columns = FMath::CeilToInt32((Def->High.X - Def->Low.X) / GridCm) + 1;
		Def->Rows = FMath::CeilToInt32((Def->High.Y - Def->Low.Y) / GridCm) + 1;
		TBitArray<> Hangs(false, Lod0.Num());
		for (const TArray<int32>& Vertices : ByPiece[0])
		{
			for (const int32 V : Vertices)
			{
				Hangs[V] = true;
			}
		}
		TArray<float> Front;
		TArray<int32> Nearest;
		Front.Init(NoHeight, Def->Rows * Def->Columns);
		Nearest.Init(INDEX_NONE, Def->Rows * Def->Columns);
		const TArray<int32>& Corners = Topology.Lods[0].Triangles;
		for (int32 T = 0; T + 2 < Corners.Num(); T += 3)
		{
			const int32 V[3] = { Corners[T], Corners[T + 1], Corners[T + 2] };
			if (!Lod0.IsValidIndex(V[0]) || !Lod0.IsValidIndex(V[1]) || !Lod0.IsValidIndex(V[2]) || Hangs[V[0]] || Hangs[V[1]] || Hangs[V[2]])
			{
				continue;
			}
			FVector3f At[3];
			for (int32 K = 0; K < 3; ++K)
			{
				const FVector3f D = Lod0[V[K]] - Def->Origin;
				At[K] = FVector3f(((D | Def->Side) - Def->Low.X) / GridCm, ((D | Def->Down) - Def->Low.Y) / GridCm, D | Def->Out);
			}
			const int32 C0 = FMath::Max(FMath::CeilToInt32(FMath::Min3(At[0].X, At[1].X, At[2].X)), 0), C1 = FMath::Min(FMath::FloorToInt32(FMath::Max3(At[0].X, At[1].X, At[2].X)), Def->Columns - 1);
			const int32 R0 = FMath::Max(FMath::CeilToInt32(FMath::Min3(At[0].Y, At[1].Y, At[2].Y)), 0), R1 = FMath::Min(FMath::FloorToInt32(FMath::Max3(At[0].Y, At[1].Y, At[2].Y)), Def->Rows - 1);
			const float Area = (At[1].X - At[0].X) * (At[2].Y - At[0].Y) - (At[2].X - At[0].X) * (At[1].Y - At[0].Y);
			if (FMath::Abs(Area) < 1.e-8f)
			{
				continue;
			}
			for (int32 R = R0; R <= R1; ++R)
			{
				for (int32 C = C0; C <= C1; ++C)
				{
					const float B1 = ((C - At[0].X) * (At[2].Y - At[0].Y) - (At[2].X - At[0].X) * (R - At[0].Y)) / Area;
					const float B2 = ((At[1].X - At[0].X) * (R - At[0].Y) - (C - At[0].X) * (At[1].Y - At[0].Y)) / Area;
					const float B0 = 1.f - B1 - B2;
					if (B0 < -1.e-4f || B1 < -1.e-4f || B2 < -1.e-4f)
					{
						continue;
					}
					const float Height = B0 * At[0].Z + B1 * At[1].Z + B2 * At[2].Z;
					const int32 Cell = R * Def->Columns + C;
					if (Height > Front[Cell])
					{
						Front[Cell] = Height;
						Nearest[Cell] = V[B0 >= B1 && B0 >= B2 ? 0 : B1 >= B2 ? 1 : 2];
					}
				}
			}
		}
		TMap<int32, int32> Listed;
		auto List = [&](int32 V)
		{
			if (const int32* Known = Listed.Find(V))
			{
				return *Known;
			}
			const int32 Index = Def->Vertices.Add(V);
			Def->Shape.Add(Lod0[V]);
			Listed.Add(V, Index);
			return Index;
		};
		Def->Grid.Init(INDEX_NONE, Nearest.Num());
		for (int32 Cell = 0; Cell < Nearest.Num(); ++Cell)
		{
			Def->Grid[Cell] = Nearest[Cell] == INDEX_NONE ? INDEX_NONE : List(Nearest[Cell]);
		}
		for (FDef::FStringDef& One : Def->Strings)
		{
			for (int32& Corner : One.Eyelet)
			{
				Corner = List(Corner);
			}
		}

		// how each of those is drawn from the cloth: its entries of the garment's mapping, the last for each triangle (a later step of the fit writes over an earlier one)
		TArray<TArray<FMeshToMeshVertData, TInlineAllocator<5>>> Entries;
		Entries.SetNum(Def->Vertices.Num());
		for (int32 Index = 0; Index < InOutMapped[0].Num() && Index < InOutMapping[0].Num(); ++Index)
		{
			if (const int32* Known = Listed.Find(InOutMapped[0][Index]))
			{
				const FMeshToMeshVertData& Entry = InOutMapping[0][Index];
				const int32 Slot = FMath::Clamp(int32(Entry.Padding) - 1, 0, 15);
				while (Entries[*Known].Num() <= Slot)
				{
					FMeshToMeshVertData& None = Entries[*Known].AddZeroed_GetRef();
					None.SourceMeshVertIndices[3] = 0xFFFF;
				}
				Entries[*Known][Slot] = Entry;
			}
		}
		for (int32 Index = 0; Index < Def->Vertices.Num(); ++Index)
		{
			Def->First.Add(Def->Rides.Num());
			float Share = 0.f, Sum = 0.f;
			for (const FMeshToMeshVertData& Entry : Entries[Index])
			{
				const uint16* C = Entry.SourceMeshVertIndices;
				if (Entries[Index][0].SourceMeshVertIndices[3] == 0xFFFF || C[3] == 0xFFFF || int32(FMath::Max3(C[0], C[1], C[2])) >= NumParticles)
				{
					continue;
				}
				const float Weight = Entries[Index].Num() > 1 ? Entry.Weight : 1.f;
				const FVector4f& Place = Entry.PositionBaryCoordsAndDist;
				Def->Rides.Add({ { C[0], C[1], C[2] }, FVector3f(Place.X, Place.Y, 1.f - Place.X - Place.Y), Place.W, Weight });
				Share += (1.f - C[3] / 65535.f) / float(Entries[Index].Num());
				Sum += Weight;
			}
			for (int32 Ride = Def->First.Last(); Ride < Def->Rides.Num(); ++Ride)
			{
				Def->Rides[Ride].Weight /= FMath::Max(Sum, 1.e-6f);
			}
			Def->Share.Add(Sum > 1.e-4f ? Share : 0.f);
		}
		Def->First.Add(Def->Rides.Num());

		// the strings' own vertices, each LOD's: LOD 0's tube has a ring every centimetre and bends, the others have lost rings and stay straight between the eyelet and the end
		for (int32 Lod = 0; Lod < ByPiece.Num(); ++Lod)
		{
			for (int32 Index = 0; Index < PieceOf.Num(); ++Index)
			{
				if (!ByPiece[Lod].IsValidIndex(PieceOf[Index]) || ByPiece[Lod][PieceOf[Index]].IsEmpty())
				{
					continue;
				}
				const TArray<int32>& Vertices = ByPiece[Lod][PieceOf[Index]];
				TArray<FVector3f> Normals, Along;
				for (const int32 V : Vertices)
				{
					Normals.Add(MwhMesh::CookedNormal(Tangents[Lod].GetData(), HighPrecision[Lod] != 0, V));
					Along.Add(MwhMesh::CookedTangent(Tangents[Lod].GetData(), HighPrecision[Lod] != 0, V));
				}
				TArray<FMeshToMeshVertData> Mapping;
				MwhOutfitFit::MapToRibbon(Pieces[PieceOf[Index]], Lod == 0 ? Bent[Index] : Straight[Index], Triangles, Def->Rest, Vertices, Before[Lod], Positions[Lod], Normals, Along, /*bBends*/ true, Mapping);
				for (FMeshToMeshVertData& Entry : Mapping)
				{
					for (int32 K = 0; K < 3; ++K)
					{
						Entry.SourceMeshVertIndices[K] = uint16(Entry.SourceMeshVertIndices[K] + NumParticles);
					}
					Entry.SourceMeshVertIndices[3] = 0;   // (the end at the eyelet too)
				}
				InOutMapped[Lod].Append(Vertices);
				InOutMapping[Lod].Append(Mapping);
			}
		}
		return Def;
	}

	void LeaveOut(const TArray<TArray<int32>>& Vertices, MwhOutfitFit::FPoseCorrectives& InOut)
	{
		for (int32 Lod = 0; Lod < Vertices.Num() && Lod < InOut.Lods.Num(); ++Lod)
		{
			const TSet<int32> Out(Vertices[Lod]);
			for (auto& Limb : InOut.Lods[Lod].Keys)
			{
				for (MwhOutfitFit::FPoseCorrectives::FKey& Key : Limb)
				{
					int32 Kept = 0;
					for (int32 I = 0; I < Key.Vertices.Num(); ++I)
					{
						if (!Out.Contains(Key.Vertices[I]))
						{
							Key.Vertices[Kept] = Key.Vertices[I];
							Key.Moves[Kept++] = Key.Moves[I];
						}
					}
					Key.Vertices.SetNum(Kept);
					Key.Moves.SetNum(Kept);
				}
			}
		}
	}

	void FRopes::Set(TSharedPtr<const FDef, ESPMode::ThreadSafe> InDef, TConstArrayView<FSkelMeshSkinWeightInfo> Weights)
	{
		FScopeLock Guard(&Lock);
		Bones.Reset();
		Skins.Reset();
		// (fitted anew, as while a slider is dragged: the ropes go on from where they are when they have as many points)
		bool bSame = bRunning && Def.IsValid() && InDef.IsValid() && Def->Strings.Num() == InDef->Strings.Num();
		for (int32 S = 0; bSame && S < InDef->Strings.Num(); ++S)
		{
			bSame = Def->Strings[S].Levels == InDef->Strings[S].Levels;
		}
		bRunning = bSame;
		Def = InDef;
		Shape = Def.IsValid() ? Def->Shape : TArray<FVector3f>();
		if (!Def.IsValid())
		{
			Ropes.Reset();
			return;
		}
		auto Read = [&](int32 V)
		{
			FSkin& Skin = Skins.AddDefaulted_GetRef();
			for (int32 I = 0; Weights.IsValidIndex(V) && I < MAX_TOTAL_INFLUENCES; ++I)
			{
				if (Weights[V].Weights[I] > 0)
				{
					const int32 Bone = Bones.AddUnique(int32(Weights[V].Bones[I]));
					Skin.Bone[Skin.Num] = uint8(FMath::Min(Bone, 255));
					Skin.Weight[Skin.Num++] = float(Weights[V].Weights[I]);
				}
			}
			// (eight bits or sixteen: their sum is the whole)
			float Sum = 0.f;
			for (int32 I = 0; I < Skin.Num; ++I)
			{
				Sum += Skin.Weight[I];
			}
			for (int32 I = 0; I < Skin.Num; ++I)
			{
				Skin.Weight[I] /= FMath::Max(Sum, 1.e-6f);
			}
		};
		for (const int32 V : Def->Vertices)
		{
			Read(V);
		}
		for (const FDef::FStringDef& One : Def->Strings)
		{
			Read(One.Vertex);
		}
		if (Bones.IsEmpty() || Bones.Num() > 255)
		{
			Def.Reset();
		}
	}

	void FRopes::SetShape(TConstArrayView<FVector3f> Lod0)
	{
		FScopeLock Guard(&Lock);
		for (int32 Index = 0; Def.IsValid() && Index < Shape.Num(); ++Index)
		{
			const int32 V = Def->Vertices[Index];
			Shape[Index] = Lod0.IsValidIndex(V) ? Lod0[V] : Def->Shape[Index];
		}
	}

	FMatrix44f FRopes::MatrixOf(const FSkin& Skin, TConstArrayView<FMatrix44f> Matrices) const
	{
		FMatrix44f Out(ForceInitToZero);
		for (int32 I = 0; I < Skin.Num; ++I)
		{
			const FMatrix44f& One = Matrices[Skin.Bone[I]];
			for (int32 R = 0; R < 4; ++R)
			{
				for (int32 C = 0; C < 3; ++C)
				{
					Out.M[R][C] += One.M[R][C] * Skin.Weight[I];
				}
			}
		}
		Out.M[3][3] = 1.f;
		return Out;
	}

	void FRopes::ReadChest(TConstArrayView<FVector3f> Points, TConstArrayView<FVector3f> Eyelets, const FAxes& Axes)
	{
		// (a little past the grid at rest: the chest widens and lengthens with the pose)
		constexpr float Past = 2.f;
		CellsWide = FMath::CeilToInt32((Def->High.X - Def->Low.X + 2.f * Past) / CellCm) + 1;
		CellsLong = FMath::CeilToInt32((Def->High.Y - Def->Low.Y + 2.f * Past) / CellCm) + 1;
		Heights.Init(NoHeight, CellsWide * CellsLong);
		TArray<FVector3f, TInlineAllocator<512>> At;
		At.SetNumUninitialized(Points.Num());
		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			const FVector3f L = Axes.To(Points[Index]);
			At[Index] = FVector3f((L.X - Def->Low.X + Past) / CellCm, (L.Y - Def->Low.Y + Past) / CellCm, L.Z);
		}
		auto Fill = [this, &At](int32 I0, int32 I1, int32 I2)
		{
			if (I0 < 0 || I1 < 0 || I2 < 0)
			{
				return;
			}
			const FVector3f &A = At[I0], &B = At[I1], &C = At[I2];
			const float Area = (B.X - A.X) * (C.Y - A.Y) - (C.X - A.X) * (B.Y - A.Y);
			if (FMath::Abs(Area) < 1.e-6f)
			{
				return;
			}
			const int32 X0 = FMath::Max(FMath::CeilToInt32(FMath::Min3(A.X, B.X, C.X)), 0), X1 = FMath::Min(FMath::FloorToInt32(FMath::Max3(A.X, B.X, C.X)), CellsWide - 1);
			const int32 Y0 = FMath::Max(FMath::CeilToInt32(FMath::Min3(A.Y, B.Y, C.Y)), 0), Y1 = FMath::Min(FMath::FloorToInt32(FMath::Max3(A.Y, B.Y, C.Y)), CellsLong - 1);
			for (int32 Y = Y0; Y <= Y1; ++Y)
			{
				for (int32 X = X0; X <= X1; ++X)
				{
					const float B1 = ((X - A.X) * (C.Y - A.Y) - (C.X - A.X) * (Y - A.Y)) / Area;
					const float B2 = ((B.X - A.X) * (Y - A.Y) - (X - A.X) * (B.Y - A.Y)) / Area;
					if (B1 >= -1.e-3f && B2 >= -1.e-3f && B1 + B2 <= 1.001f)
					{
						float& Cell = Heights[Y * CellsWide + X];
						Cell = FMath::Max(Cell, A.Z + (B.Z - A.Z) * B1 + (C.Z - A.Z) * B2);
					}
				}
			}
		};
		for (int32 R = 0; R + 1 < Def->Rows; ++R)
		{
			for (int32 C = 0; C + 1 < Def->Columns; ++C)
			{
				const int32* G = &Def->Grid[R * Def->Columns + C];
				Fill(G[0], G[1], G[Def->Columns]);
				Fill(G[1], G[Def->Columns + 1], G[Def->Columns]);
			}
		}
		// over the eyelets is the opening for the neck: a wall that leans forward from them keeps the strings out of it (once in, one lay curled up behind the collar for good).
		// Leaning, so that they still hang free of a trunk that is bent over
		float EyeletsLow = TNumericLimits<float>::Max(), EyeletsOut = NoHeight;
		for (const FVector3f& Eyelet : Eyelets)
		{
			const FVector3f L = Axes.To(Eyelet);
			EyeletsLow = FMath::Min(EyeletsLow, L.Y);
			EyeletsOut = FMath::Max(EyeletsOut, L.Z);
		}
		for (int32 Y = 0; Y < CellsLong; ++Y)
		{
			const float Over = EyeletsLow - (Def->Low.Y - Past + Y * CellCm);
			for (int32 X = 0; Over > 0.f && X < CellsWide; ++X)
			{
				float& Cell = Heights[Y * CellsWide + X];
				Cell = FMath::Max(Cell, EyeletsOut + Over);
			}
		}
	}

	bool FRopes::HeightAt(float X, float Y, float& OutHeight, FVector2f& OutSlope) const
	{
		constexpr float Past = 2.f;
		const float Fx = (X - Def->Low.X + Past) / CellCm, Fy = (Y - Def->Low.Y + Past) / CellCm;
		const int32 Ix = FMath::FloorToInt32(Fx), Iy = FMath::FloorToInt32(Fy);
		if (Ix < 0 || Iy < 0 || Ix + 1 >= CellsWide || Iy + 1 >= CellsLong)
		{
			return false;
		}
		const float* Row = &Heights[Iy * CellsWide + Ix];
		const float H00 = Row[0], H10 = Row[1], H01 = Row[CellsWide], H11 = Row[CellsWide + 1];
		if (FMath::Min(FMath::Min(H00, H10), FMath::Min(H01, H11)) <= NoHeight)
		{
			return false;
		}
		const float Tx = Fx - Ix, Ty = Fy - Iy;
		OutHeight = FMath::Lerp(FMath::Lerp(H00, H10, Tx), FMath::Lerp(H01, H11, Tx), Ty);
		OutSlope = FVector2f(FMath::Lerp(H10 - H00, H11 - H01, Ty), FMath::Lerp(H01 - H00, H11 - H10, Tx)) / CellCm;
		return true;
	}

	FRopes::FAxes FRopes::Between(const FAxes& A, const FAxes& B, float Alpha)
	{
		FAxes Out;
		Out.At = FMath::Lerp(A.At, B.At, Alpha);
		Out.Side = FMath::Lerp(A.Side, B.Side, Alpha).GetSafeNormal();
		Out.Down = FMath::Lerp(A.Down, B.Down, Alpha);
		Out.Down = (Out.Down - Out.Side * (Out.Down | Out.Side)).GetSafeNormal();
		Out.Out = FVector3f::CrossProduct(Out.Side, Out.Down);
		return Out;
	}

	void FRopes::Step(const FAxes& Last, const FAxes& Axes, TConstArrayView<FVector3f> Eyelets, float Seconds, const FSettings& Settings)
	{
		constexpr int32 Rounds = 8;
		constexpr float Gravity = 981.f;
		// (the metal tip: it gives way to its neighbour a third as much as a point of the cord)
		constexpr float TipGives = 0.35f;
		// (the first centimetre comes out of the eyelet, over its rim)
		constexpr float FreeCm = 0.8f;
		// (what a point keeps is the way of the step before: as much of it as this step is long against that one. A frame of 16.8 ms has three steps, one of 16.7 ms two)
		const float Keeps = FMath::Exp(-Settings.Air * Seconds) * FMath::Clamp(Seconds / LastStep, 0.5f, 2.f);
		LastStep = Seconds;
		const float Slides = 1.f - FMath::Clamp(Settings.Friction, 0.f, 1.f);
		for (int32 S = 0; S < Ropes.Num(); ++S)
		{
			FRope& Rope = Ropes[S];
			for (int32 K = 1; K < Rope.Now.Num(); ++K)
			{
				const FVector3f Carried = (Axes.From(Last.To(Rope.Now[K])) - Rope.Now[K]) * (1.f - Settings.Inertia);
				Rope.Now[K] += Carried;
				Rope.Before[K] += Carried;
				const FVector3f Went = (Rope.Now[K] - Rope.Before[K]) * Keeps;
				Rope.Before[K] = Rope.Now[K];
				Rope.Now[K] += Went - FVector3f(0.f, 0.f, Gravity * Seconds * Seconds);
			}
			Rope.Before[0] = Rope.Now[0];
			Rope.Now[0] = Eyelets[S];
		}
		TArray<uint8, TInlineAllocator<64>> Touches;
		Touches.SetNumZeroed(Ropes.Num() * MostLevels);
		for (int32 Round = 0; Round < Rounds; ++Round)
		{
			for (int32 S = 0; S < Ropes.Num(); ++S)
			{
				TArray<FVector3f>& P = Ropes[S].Now;
				const FDef::FStringDef& One = Def->Strings[S];
				const float Link = One.Length / float(One.Levels - 1);
				const int32 Last0 = P.Num() - 1;
				// its bend: two links over a point are at least this far apart from end to end
				const float Least = 2.f * Link * FMath::Cos(FMath::DegreesToRadians(0.5f * Settings.BendDeg));
				for (int32 K = 0; K + 2 <= Last0; ++K)
				{
					const FVector3f D = P[K + 2] - P[K];
					const float Size = D.Size();
					if (Size < Least && Size > 1.e-4f)
					{
						const FVector3f Move = D * ((Least - Size) / Size);
						P[K + 2] += Move * (K == 0 ? 1.f : 0.5f);
						P[K] -= Move * (K == 0 ? 0.f : 0.5f);
					}
				}
				for (int32 K = 1; K <= Last0; ++K)
				{
					const FVector3f D = P[K] - P[K - 1];
					const float Size = FMath::Max(D.Size(), 1.e-4f);
					const FVector3f Move = D * ((Size - Link) / Size);
					const float Gives = K == Last0 ? TipGives : 1.f, Above = K == 1 ? 0.f : 1.f;
					P[K] -= Move * (Gives / (Gives + Above));
					P[K - 1] += Move * (Above / (Gives + Above));
				}
			}
			// (the two keep their order from side to side: they are as long as each other and swing alike, and neither goes through the other)
			for (int32 S = 0; S + 1 < Ropes.Num(); ++S)
			{
				TArray<FVector3f>&A = Ropes[S].Now, &B = Ropes[S + 1].Now;
				const float Order = ((Def->Rest[Def->Strings[S + 1].First] - Def->Rest[Def->Strings[S].First]) | Def->Side) < 0.f ? -1.f : 1.f;
				// (mwh.Cloth.Strings.Apart: ... and they hang side by side from two eyelets. With the arms out the chest's cloth falls to its middle, and both lay on each other there as one strand)
				const float Eyes = ((B[0] - A[0]) | Axes.Side) * Order;
				const float Room = FMath::Max(Def->Strings[S].Radius + Def->Strings[S + 1].Radius + 0.1f, Settings.Apart * Eyes);
				for (int32 K = 1; K < FMath::Min(A.Num(), B.Num()); ++K)
				{
					const float Beside = ((B[K] - A[K]) | Axes.Side) * Order;
					if (Beside < Room)
					{
						const FVector3f Move = Axes.Side * (0.5f * Order * FMath::Min(Room - Beside, 0.5f));
						A[K] -= Move;
						B[K] += Move;
					}
				}
			}
			for (int32 S = 0; S < Ropes.Num(); ++S)
			{
				TArray<FVector3f>& P = Ropes[S].Now;
				const FDef::FStringDef& One = Def->Strings[S];
				const float Link = One.Length / float(One.Levels - 1);
				for (int32 K = 1; K < P.Num(); ++K)
				{
					float Height = 0.f;
					FVector2f Slope;
					FVector3f L = Axes.To(P[K]);
					if (K * Link < FreeCm || !HeightAt(L.X, L.Y, Height, Slope))
					{
						continue;
					}
					// (along the cloth's normal: on the side of a bust straight out would be far)
					const float Steep = 1.f / FMath::Sqrt(1.f + Slope.SizeSquared());
					const float Deep = (Height - L.Z) * Steep + One.Radius + Settings.GapCm;
					if (Deep > 0.f)
					{
						const FVector3f N(-Slope.X * Steep, -Slope.Y * Steep, Steep);
						P[K] = Axes.From(L + N * Deep);
						Touches[S * MostLevels + K] = 1;
					}
				}
			}
		}
		for (int32 S = 0; S < Ropes.Num(); ++S)
		{
			FRope& Rope = Ropes[S];
			for (int32 K = 1; K < Rope.Now.Num(); ++K)
			{
				if (Touches[S * MostLevels + K])
				{
					// (what lies on the cloth goes with it: no bounce off it, and only a part of its slide along it)
					const FVector3f Is = Axes.To(Rope.Now[K]);
					FVector3f Went = Is - Last.To(Rope.Before[K]);
					Went = FVector3f(Went.X * Slides, Went.Y * Slides, FMath::Min(Went.Z, 0.f));
					Rope.Before[K] = Last.From(Is - Went);
				}
			}
		}
	}

	float FRopes::Draw(uint64 Frame, float Seconds, TConstArrayView<FMatrix44f> Matrices, const FMatrix& ToWorld, float Share, const FSettings& Settings, FClothSimulData& InOut)
	{
		FScopeLock Guard(&Lock);
		if (!Def.IsValid() || InOut.Positions.Num() != Def->NumParticles || InOut.Normals.Num() != Def->NumParticles || Matrices.Num() != Bones.Num())
		{
			return Share;
		}
		const double Start = FPlatformTime::Seconds();
		const float Drawn = FMath::Max(Share, LeastShare);
		const FMatrix44f FromCloth(InOut.ComponentRelativeTransform.ToMatrixWithScale());
		const int32 NumStrings = Def->Strings.Num(), NumPoints = Def->Vertices.Num();
		TArray<FMatrix44f, TInlineAllocator<4>> Skinned;
		for (int32 S = 0; S < NumStrings; ++S)
		{
			Skinned.Add(MatrixOf(Skins[NumPoints + S], Matrices));
		}
		if (Frame != LastFrame || !bRunning || DrawnPlaces.Num() != Def->Rest.Num())
		{
			// the garment's chest as this frame draws it, in the world
			const FMatrix44f World(ToWorld);
			TArray<FVector3f, TInlineAllocator<512>> Points;
			Points.SetNumUninitialized(NumPoints);
			for (int32 Index = 0; Index < NumPoints; ++Index)
			{
				FVector3f P = FVector3f::ZeroVector;
				const FSkin& Skin = Skins[Index];
				const FVector3f& At = Shape[Index];
				for (int32 I = 0; I < Skin.Num; ++I)
				{
					P += FVector3f(Matrices[Skin.Bone[I]].TransformPosition(At)) * Skin.Weight[I];
				}
				const float Of = Def->Share[Index] * Drawn;
				if (Of > 0.f)
				{
					FVector3f Sim = FVector3f::ZeroVector;
					for (int32 Ride = Def->First[Index]; Ride < Def->First[Index + 1]; ++Ride)
					{
						const FDef::FRide& R = Def->Rides[Ride];
						for (int32 K = 0; K < 3; ++K)
						{
							Sim += (InOut.Positions[R.Particle[K]] + InOut.Normals[R.Particle[K]] * R.Off) * (R.Bary[K] * R.Weight);
						}
					}
					P = FMath::Lerp(P, FVector3f(FromCloth.TransformPosition(Sim)), Of);
				}
				Points[Index] = FVector3f(World.TransformPosition(P));
			}
			FAxes Axes;
			FMatrix44f Mean = Skinned[0];
			for (int32 S = 1; S < NumStrings; ++S)
			{
				Mean += Skinned[S];
			}
			Mean = Mean * (1.f / float(NumStrings));
			Axes.At = FVector3f(World.TransformPosition(FVector3f(Mean.TransformPosition(Def->Origin))));
			Axes.Side = FVector3f(World.TransformVector(FVector3f(Mean.TransformVector(Def->Side)))).GetSafeNormal();
			Axes.Down = FVector3f(World.TransformVector(FVector3f(Mean.TransformVector(Def->Down))));
			Axes.Down = (Axes.Down - Axes.Side * (Axes.Down | Axes.Side)).GetSafeNormal();
			Axes.Out = FVector3f::CrossProduct(Axes.Side, Axes.Down);
			TArray<FVector3f, TInlineAllocator<4>> Eyelets;
			float Jump = 0.f;
			for (int32 S = 0; S < NumStrings; ++S)
			{
				const FDef::FStringDef& One = Def->Strings[S];
				FVector3f At = FVector3f(World.TransformVector(FVector3f(Skinned[S].TransformVector(One.FromEyelet))));
				for (int32 K = 0; K < 3; ++K)
				{
					At += Points[One.Eyelet[K]] * One.EyeletBary[K];
				}
				Eyelets.Add(At);
				Jump = Ropes.IsValidIndex(S) ? FMath::Max(Jump, FVector3f::Dist(At, Ropes[S].Eyelet)) : 0.f;
			}
			ReadChest(Points, Eyelets, Axes);
			// a frame's steps; from rest when the garment has just come on, was not drawn, or was put elsewhere: then they hang before one sees them
			constexpr float StepS = 1.f / 120.f, JumpCm = 25.f;
			// (a pose or a turn that was set in one frame is no motion: when the chest goes faster than one does, the ropes are carried along whole and at rest, as the cloth is)
			constexpr float SetCm = 4.f, SetCmPerS = 300.f;
			if (bRunning && Ropes.Num() == NumStrings && Jump <= JumpCm && Jump > FMath::Max(SetCm, SetCmPerS * Seconds))
			{
				for (int32 S = 0; S < NumStrings; ++S)
				{
					for (FVector3f& P : Ropes[S].Now)
					{
						P = Axes.From(Chest.To(P));
					}
					Ropes[S].Before = Ropes[S].Now;
					Ropes[S].Eyelet = Eyelets[S];
				}
				Chest = Axes;
			}
			const bool bStart = !bRunning || Ropes.Num() != NumStrings || Frame > LastFrame + 3 || Jump > JumpCm;
			if (bStart)
			{
				Ropes.SetNum(NumStrings);
				for (int32 S = 0; S < NumStrings; ++S)
				{
					const FDef::FStringDef& One = Def->Strings[S];
					FRope& Rope = Ropes[S];
					Rope.Now.SetNum(One.Levels);
					for (int32 K = 0; K < One.Levels; ++K)
					{
						const FVector3f Middle = 0.5f * (Def->Rest[One.First + 2 * K] + Def->Rest[One.First + 2 * K + 1]);
						Rope.Now[K] = FVector3f(World.TransformPosition(FVector3f(Skinned[S].TransformPosition(Middle))));
					}
					Rope.Before = Rope.Now;
					Rope.Eyelet = Eyelets[S];
				}
				Chest = Axes;
				FSettings Still = Settings;
				Still.Air = FMath::Max(Settings.Air, 12.f);
				for (int32 Turn = 0; Turn < 90; ++Turn)
				{
					Step(Axes, Axes, Eyelets, StepS, Still);
				}
				++Stats.Restarts;
			}
			else
			{
				const int32 Steps = FMath::Clamp(FMath::CeilToInt32(Seconds / StepS - 0.01f), 1, 12);
				const float Each = FMath::Min(Seconds, 12.f * StepS) / float(Steps);
				FAxes From = Chest;
				for (int32 Turn = 1; Turn <= Steps && Each > 1.e-5f; ++Turn)
				{
					const float Alpha = float(Turn) / float(Steps);
					const FAxes To = Between(Chest, Axes, Alpha);
					TArray<FVector3f, TInlineAllocator<4>> Now;
					for (int32 S = 0; S < NumStrings; ++S)
					{
						Now.Add(FMath::Lerp(Ropes[S].Eyelet, Eyelets[S], Alpha));
					}
					Step(From, To, Now, Each, Settings);
					From = To;
				}
				for (int32 S = 0; S < NumStrings; ++S)
				{
					Ropes[S].Eyelet = Eyelets[S];
				}
				Chest = Axes;
			}
			bRunning = true;
			LastFrame = Frame;

			// where that puts their particles, in the component's space
			const FMatrix44f FromWorld(ToWorld.Inverse());
			DrawnPlaces.SetNumUninitialized(Def->Rest.Num());
			DrawnNormals.SetNumUninitialized(Def->Rest.Num());
			Stats.LeastGapCm = 100.f;
			Stats.MostBendDeg = 0.f;
			Stats.MostOutCm = 0.f;
			for (int32 S = 0; S < NumStrings; ++S)
			{
				const FDef::FStringDef& One = Def->Strings[S];
				const TArray<FVector3f>& Now = Ropes[S].Now;
				const int32 End = Now.Num() - 1;
				const float Link = One.Length / float(End);
				TArray<FVector3f, TInlineAllocator<MostLevels>> C;
				for (int32 K = 0; K <= End; ++K)
				{
					C.Add(K == 0 || K == End ? Now[K] : 0.25f * Now[K - 1] + 0.5f * Now[K] + 0.25f * Now[K + 1]);
					float Height = 0.f;
					FVector2f Slope;
					FVector3f L = Axes.To(C[K]);
					if (K * Link >= 0.8f && HeightAt(L.X, L.Y, Height, Slope))
					{
						const float Steep = 1.f / FMath::Sqrt(1.f + Slope.SizeSquared());
						const float Deep = (Height - L.Z) * Steep + One.Radius + Settings.GapCm;
						if (Deep > 0.f)
						{
							L += FVector3f(-Slope.X * Steep, -Slope.Y * Steep, Steep) * Deep;
							C[K] = Axes.From(L);
						}
						Stats.LeastGapCm = FMath::Min(Stats.LeastGapCm, FMath::Max(-Deep, 0.f) + Settings.GapCm);
						Stats.MostOutCm = FMath::Max(Stats.MostOutCm, L.Z - Height);
					}
				}
				auto Put = [&](int32 Pair, const FVector3f& Middle, const FVector3f& Across, const FVector3f& Front)
				{
					for (int32 K = 0; K < 2; ++K)
					{
						const int32 At = One.First + 2 * Pair + K;
						DrawnPlaces[At] = FVector3f(FromWorld.TransformPosition(Middle + Across * (K == 0 ? -HalfPair : HalfPair)));
						DrawnNormals[At] = FVector3f(FromWorld.TransformVector(Front));
					}
				};
				FVector3f Across = Axes.Side, Before = FVector3f::ZeroVector;
				for (int32 K = 0; K <= End; ++K)
				{
					const FVector3f Along = (C[FMath::Min(K + 1, End)] - C[FMath::Max(K - 1, 0)]).GetSafeNormal();
					const FVector3f Next = Across - Along * (Across | Along);
					// (carried from the eyelet down: the cord does not turn about its own line)
					Across = Next.SizeSquared() > 1.e-4f ? Next.GetSafeNormal() : Across;
					Put(K, C[K], Across, FVector3f::CrossProduct(Across, Along).GetSafeNormal());
					if (K > 0)
					{
						const FVector3f Way = (C[K] - C[K - 1]).GetSafeNormal();
						Stats.MostBendDeg = K > 1 ? FMath::Max(Stats.MostBendDeg, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Way | Before, -1.f, 1.f)))) : Stats.MostBendDeg;
						Before = Way;
					}
				}
				// (the straight one, of the lower LODs: from the eyelet to the end, leaning out as far as the bent one needs to be behind it)
				float Lean = 0.f;
				for (int32 K = 1; K <= End; ++K)
				{
					const float T = float(K) / float(End);
					Lean = FMath::Max(Lean, ((C[K] - FMath::Lerp(C[0], C[End], T)) | Axes.Out) / T);
				}
				const FVector3f Tip = C[End] + Axes.Out * Lean;
				const FVector3f Along = (Tip - C[0]).GetSafeNormal();
				const FVector3f Beside = (Axes.Side - Along * (Axes.Side | Along)).GetSafeNormal();
				const FVector3f Front = FVector3f::CrossProduct(Beside, Along);
				Put(One.Levels, C[0], Beside, Front);
				Put(One.Levels + 1, Tip, Beside, Front);
			}
		}
		// behind the solver's: what, with the skinned part the renderer adds, comes out as the string
		const FMatrix44f IntoCloth(InOut.ComponentRelativeTransform.ToMatrixWithScale().Inverse());
		const float Rest = (1.f - Drawn) / Drawn;
		InOut.Positions.Reserve(Def->NumParticles + Def->Rest.Num());
		InOut.Normals.Reserve(Def->NumParticles + Def->Rest.Num());
		for (int32 S = 0; S < NumStrings; ++S)
		{
			const int32 From = Def->Strings[S].First, To = S + 1 < NumStrings ? Def->Strings[S + 1].First : Def->Rest.Num();
			for (int32 At = From; At < To; ++At)
			{
				const FVector3f P = DrawnPlaces[At] / Drawn - FVector3f(Skinned[S].TransformPosition(Def->Rest[At])) * Rest;
				const FVector3f N = DrawnNormals[At] / Drawn - FVector3f(Skinned[S].TransformVector(Def->RestNormals[At])) * Rest;
				InOut.Positions.Add(FVector3f(IntoCloth.TransformPosition(P)));
				InOut.Normals.Add(FVector3f(IntoCloth.TransformVector(N)));
			}
		}
		Stats.Ms = float(1000.0 * (FPlatformTime::Seconds() - Start));
		return Drawn;
	}
}
