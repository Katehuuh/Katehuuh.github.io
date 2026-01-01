#include "MwhClothLayers.h"

namespace
{
	/** A particle that may swing no further than this (cm) stays where it is skinned to */
	constexpr float StaysBelowCm = 0.5f;

	/** The points of a cloth by cells, made anew each frame */
	class FClothCells
	{
	public:
		FClothCells(TConstArrayView<FVector3f> InPoints, TConstArrayView<int32> First) : Points(InPoints)
		{
			FBox3f Box(ForceInit);
			for (int32 P = 0; P < Points.Num(); ++P)
			{
				// (cycle 8: of the sheet's own points alone: a top's sleeves, which are none of its trunk, hang down beside the skirt)
				if (First[P] != First[P + 1])
				{
					Box += Points[P];
				}
			}
			constexpr int32 MostCells = 48;
			const FVector3f Extent = Box.GetSize();
			Cell = FMath::Max(4.f, Extent.GetMax() / float(MostCells - 1));
			Low = Box.Min;
			High = Box.Max;
			Size = FIntVector(int32(Extent.X / Cell) + 1, int32(Extent.Y / Cell) + 1, int32(Extent.Z / Cell) + 1);
			Start.Init(0, Size.X * Size.Y * Size.Z + 1);
			TArray<int32> In;
			In.SetNumUninitialized(Points.Num());
			for (int32 P = 0; P < Points.Num(); ++P)
			{
				// (a point of no triangle is of a piece that stays: MakeSheet)
				In[P] = First[P] == First[P + 1] ? INDEX_NONE : Index(CellOf(Points[P]));
				if (In[P] != INDEX_NONE)
				{
					++Start[In[P] + 1];
				}
			}
			for (int32 C = 1; C < Start.Num(); ++C)
			{
				Start[C] += Start[C - 1];
			}
			TArray<int32> At(Start);
			Items.SetNumUninitialized(Points.Num());
			for (int32 P = 0; P < Points.Num(); ++P)
			{
				if (In[P] != INDEX_NONE)
				{
					Items[At[In[P]]++] = P;
				}
			}
		}

		/** The point nearest to P, none further than Reach */
		int32 Nearest(const FVector3f& P, float Reach) const
		{
			// (cycle 8: what lies further than Reach from all of it has no cells to look through: most of a skirt under a top's hem, of trousers under it)
			if (P.X < Low.X - Reach || P.Y < Low.Y - Reach || P.Z < Low.Z - Reach || P.X > High.X + Reach || P.Y > High.Y + Reach || P.Z > High.Z + Reach)
			{
				return INDEX_NONE;
			}
			const FIntVector C(FMath::FloorToInt32((P.X - Low.X) / Cell), FMath::FloorToInt32((P.Y - Low.Y) / Cell), FMath::FloorToInt32((P.Z - Low.Z) / Cell));
			const int32 Rings = FMath::CeilToInt32(Reach / Cell);
			int32 Best = INDEX_NONE;
			float Least = Reach * Reach;
			for (int32 Ring = 0; Ring <= Rings; ++Ring)
			{
				// (what the rings before hold is all that lies within Ring - 1 cells of P)
				if (Best != INDEX_NONE && Least <= FMath::Square(float(Ring - 1) * Cell))
				{
					break;
				}
				for (int32 Z = FMath::Max(C.Z - Ring, 0); Z <= FMath::Min(C.Z + Ring, Size.Z - 1); ++Z)
				{
					for (int32 Y = FMath::Max(C.Y - Ring, 0); Y <= FMath::Min(C.Y + Ring, Size.Y - 1); ++Y)
					{
						const bool bWhole = FMath::Abs(Z - C.Z) == Ring || FMath::Abs(Y - C.Y) == Ring;
						for (int32 X = C.X - Ring; X <= C.X + Ring; X += bWhole || Ring == 0 ? 1 : 2 * Ring)
						{
							if (X < 0 || X >= Size.X)
							{
								continue;
							}
							const int32 At = Index(FIntVector(X, Y, Z));
							for (int32 I = Start[At]; I < Start[At + 1]; ++I)
							{
								const float D = FVector3f::DistSquared(Points[Items[I]], P);
								if (D < Least)
								{
									Least = D;
									Best = Items[I];
								}
							}
						}
					}
				}
			}
			return Best;
		}

	private:
		FIntVector CellOf(const FVector3f& P) const
		{
			return FIntVector(FMath::Clamp(int32((P.X - Low.X) / Cell), 0, Size.X - 1), FMath::Clamp(int32((P.Y - Low.Y) / Cell), 0, Size.Y - 1), FMath::Clamp(int32((P.Z - Low.Z) / Cell), 0, Size.Z - 1));
		}
		int32 Index(const FIntVector& C) const { return (C.Z * Size.Y + C.Y) * Size.X + C.X; }

		TConstArrayView<FVector3f> Points;
		FVector3f Low = FVector3f::ZeroVector, High = FVector3f::ZeroVector;
		FIntVector Size = FIntVector(1);
		float Cell = 4.f;
		TArray<int32> Start, Items;
	};

	/** The shares of a triangle's corners in its point nearest to P */
	FVector3f NearestShares(const FVector3f& P, const FVector3f& A, const FVector3f& B, const FVector3f& C)
	{
		const FVector3f AB = B - A, AC = C - A, AP = P - A;
		const float D1 = AB | AP, D2 = AC | AP;
		if (D1 <= 0.f && D2 <= 0.f)
		{
			return FVector3f(1.f, 0.f, 0.f);
		}
		const FVector3f BP = P - B;
		const float D3 = AB | BP, D4 = AC | BP;
		if (D3 >= 0.f && D4 <= D3)
		{
			return FVector3f(0.f, 1.f, 0.f);
		}
		const float VC = D1 * D4 - D3 * D2;
		if (VC <= 0.f && D1 >= 0.f && D3 <= 0.f)
		{
			const float V = D1 / FMath::Max(D1 - D3, UE_SMALL_NUMBER);
			return FVector3f(1.f - V, V, 0.f);
		}
		const FVector3f CP = P - C;
		const float D5 = AB | CP, D6 = AC | CP;
		if (D6 >= 0.f && D5 <= D6)
		{
			return FVector3f(0.f, 0.f, 1.f);
		}
		const float VB = D5 * D2 - D1 * D6;
		if (VB <= 0.f && D2 >= 0.f && D6 <= 0.f)
		{
			const float W = D2 / FMath::Max(D2 - D6, UE_SMALL_NUMBER);
			return FVector3f(1.f - W, 0.f, W);
		}
		const float VA = D3 * D6 - D5 * D4;
		if (VA <= 0.f && D4 - D3 >= 0.f && D5 - D6 >= 0.f)
		{
			const float W = (D4 - D3) / FMath::Max((D4 - D3) + (D5 - D6), UE_SMALL_NUMBER);
			return FVector3f(0.f, 1.f - W, W);
		}
		const float Sum = 1.f / FMath::Max(VA + VB + VC, UE_SMALL_NUMBER);
		return FVector3f(1.f - (VB + VC) * Sum, VB * Sum, VC * Sum);
	}

	/** A cloth as it is this frame, asked where a point lies to it */
	class FClothSurface
	{
	public:
		FClothSurface(const MwhClothLayers::FSheet& InSheet, TConstArrayView<FVector3f> InAt) : Sheet(InSheet), At(InAt), Cells(InAt, InSheet.First)
		{
			Normals.Init(FVector3f::ZeroVector, At.Num());
			for (const FIntVector3& T : Sheet.Triangles)
			{
				const FVector3f N = FVector3f::CrossProduct(At[T.Y] - At[T.X], At[T.Z] - At[T.X]).GetSafeNormal();
				Normals[T.X] += N;
				Normals[T.Y] += N;
				Normals[T.Z] += N;
			}
		}

		struct FPlace
		{
			FIntVector3 Corners = FIntVector3(0);
			FVector3f Shares = FVector3f::ZeroVector;
			/** The cloth's normal there, off the wearer */
			FVector3f Normal = FVector3f::ZeroVector;
			/** How far the point stands out of the cloth, along the normal, and beside it, where it is nearest to an open edge */
			float Out = 0.f, Beside = 0.f;
		};

		bool Find(const FVector3f& P, float Reach, FPlace& Place) const
		{
			const int32 Near = Cells.Nearest(P, Reach);
			if (Near == INDEX_NONE)
			{
				return false;
			}
			float Least = TNumericLimits<float>::Max();
			FVector3f On = FVector3f::ZeroVector;
			for (int32 I = Sheet.First[Near]; I < Sheet.First[Near + 1]; ++I)
			{
				const FIntVector3& T = Sheet.Triangles[Sheet.Around[I]];
				const FVector3f S = NearestShares(P, At[T.X], At[T.Y], At[T.Z]);
				const FVector3f Q = At[T.X] * S.X + At[T.Y] * S.Y + At[T.Z] * S.Z;
				const float D = FVector3f::DistSquared(P, Q);
				if (D < Least)
				{
					Least = D;
					On = Q;
					Place.Corners = T;
					Place.Shares = S;
				}
			}
			Place.Normal = Normals[Place.Corners.X] * Place.Shares.X + Normals[Place.Corners.Y] * Place.Shares.Y + Normals[Place.Corners.Z] * Place.Shares.Z;
			if (!Place.Normal.Normalize())
			{
				return false;
			}
			const FVector3f Off = P - On;
			Place.Out = Off | Place.Normal;
			constexpr float None = 0.001f;
			const bool bRim = (Place.Shares.X < None || Sheet.Rim[Place.Corners.X]) && (Place.Shares.Y < None || Sheet.Rim[Place.Corners.Y]) && (Place.Shares.Z < None || Sheet.Rim[Place.Corners.Z])
				&& FMath::Min3(Place.Shares.X, Place.Shares.Y, Place.Shares.Z) < None;
			Place.Beside = bRim ? (Off - Place.Normal * Place.Out).Size() : 0.f;
			return true;
		}

	private:
		const MwhClothLayers::FSheet& Sheet;
		TConstArrayView<FVector3f> At;
		FClothCells Cells;
		TArray<FVector3f> Normals;
	};

	/** An edge is bent too far from this much over its angle at rest on, and wholly so from that much */
	constexpr float CreaseFromDeg = 30.f, CreaseFullDeg = 70.f;
	/** The bend OpenCreases leaves (degrees) */
	constexpr float OpenToDeg = 75.f;

	/** By how much an edge turns at P, from A to B (degrees) */
	float TurnAt(const FVector3f& A, const FVector3f& P, const FVector3f& B)
	{
		return FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp((P - A).GetSafeNormal() | (B - P).GetSafeNormal(), -1.f, 1.f)));
	}

	void FacesOf(const MwhClothLayers::FSheet& Sheet, TConstArrayView<FVector3f> At, TArray<FVector3f>& Out)
	{
		Out.SetNumUninitialized(Sheet.Triangles.Num());
		for (int32 T = 0; T < Out.Num(); ++T)
		{
			const FIntVector3& C = Sheet.Triangles[T];
			Out[T] = FVector3f::CrossProduct(At[C.Y] - At[C.X], At[C.Z] - At[C.X]).GetSafeNormal();
		}
	}

	/** What EaseCreases needs of the mesh at rest */
	void FindCreases(TConstArrayView<FVector3f> Rest, MwhClothLayers::FSheet& Sheet)
	{
		const int32 Num = Rest.Num();
		TArray<FVector3f> Faces, Normals, Middles;
		FacesOf(Sheet, Rest, Faces);
		Normals.Init(FVector3f::ZeroVector, Num);
		Middles.Init(FVector3f::ZeroVector, Num);
		TMap<uint64, FIntPoint> Meet;
		Meet.Reserve(Sheet.Triangles.Num() * 2);
		for (int32 T = 0; T < Sheet.Triangles.Num(); ++T)
		{
			for (int32 E = 0; E < 3; ++E)
			{
				const int32 A = Sheet.Triangles[T][E], B = Sheet.Triangles[T][(E + 1) % 3];
				FIntPoint& Pair = Meet.FindOrAdd((uint64(uint32(FMath::Min(A, B))) << 32) | uint32(FMath::Max(A, B)), FIntPoint(INDEX_NONE, INDEX_NONE));
				(Pair.X == INDEX_NONE ? Pair.X : Pair.Y) = T;
				Normals[A] += Faces[T];
			}
		}
		Sheet.NumLinks.Init(0.f, Num);
		TArray<FIntPoint> Along;
		Along.Init(FIntPoint(INDEX_NONE, INDEX_NONE), Num);
		TArray<int32> NumAlong;
		NumAlong.Init(0, Num);
		for (const TPair<uint64, FIntPoint>& Edge : Meet)
		{
			const int32 A = int32(Edge.Key >> 32), B = int32(Edge.Key & 0xffffffffu);
			if (Edge.Value.Y == INDEX_NONE)
			{
				(Along[A].X == INDEX_NONE ? Along[A].X : Along[A].Y) = B;
				(Along[B].X == INDEX_NONE ? Along[B].X : Along[B].Y) = A;
				++NumAlong[A];
				++NumAlong[B];
			}
			Sheet.Links.Emplace(A, B);
			Sheet.LinkCm.Add(FVector3f::Dist(Rest[A], Rest[B]));
			Sheet.NumLinks[A] += 1.f;
			Sheet.NumLinks[B] += 1.f;
			Middles[A] += Rest[B];
			Middles[B] += Rest[A];
			if (Edge.Value.Y != INDEX_NONE)
			{
				MwhClothLayers::FSheet::FCrease& C = Sheet.Creases.AddDefaulted_GetRef();
				C.A = A;
				C.B = B;
				C.One = Edge.Value.X;
				C.Other = Edge.Value.Y;
				C.RestDeg = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Faces[C.One] | Faces[C.Other], -1.f, 1.f)));
				C.CosFrom = C.RestDeg + CreaseFromDeg < 180.f ? FMath::Cos(FMath::DegreesToRadians(C.RestDeg + CreaseFromDeg)) : -2.f;
				// (the corners off the edge: their feet on it and their heights over it say how far apart they are at a bend)
				auto OffEdge = [&](int32 T) { const FIntVector3& K = Sheet.Triangles[T]; return K.X != A && K.X != B ? K.X : K.Y != A && K.Y != B ? K.Y : K.Z; };
				C.C = OffEdge(C.One);
				C.D = OffEdge(C.Other);
				const FVector3f Along2 = (Rest[B] - Rest[A]).GetSafeNormal(), ToC = Rest[C.C] - Rest[A], ToD = Rest[C.D] - Rest[A];
				const float FootC = ToC | Along2, FootD = ToD | Along2, HighC = (ToC - Along2 * FootC).Size(), HighD = (ToD - Along2 * FootD).Size();
				const float Bend = FMath::DegreesToRadians(FMath::Max(OpenToDeg, C.RestDeg));
				C.OpenCm = 0.999f * FMath::Sqrt(FMath::Max(FMath::Square(FootC - FootD) + FMath::Square(HighC) + FMath::Square(HighD) + 2.f * HighC * HighD * FMath::Cos(Bend), 0.f));
			}
		}
		Sheet.RestOut.Init(0.f, Num);
		Sheet.Give.Init(0.f, Num);
		for (int32 P = 0; P < Num; ++P)
		{
			if (NumAlong[P] == 2 && Sheet.Free[P] > StaysBelowCm)
			{
				// (the upright edges are evened at all times: EvenEdges)
				const FVector3f& A = Rest[Along[P].X];
				const FVector3f& B = Rest[Along[P].Y];
				if (FMath::Abs((Rest[P] - A).GetSafeNormal().Z) <= 0.7f || FMath::Abs((B - Rest[P]).GetSafeNormal().Z) <= 0.7f)
				{
					Sheet.Hem.Add({ P, Along[P].X, Along[P].Y, TurnAt(A, Rest[P], B) });
				}
			}
			if (Sheet.NumLinks[P] > 0.f && !Sheet.Rim[P] && Normals[P].Normalize())
			{
				Sheet.RestOut[P] = (Middles[P] / Sheet.NumLinks[P] - Rest[P]) | Normals[P];
				Sheet.Give[P] = FMath::Clamp((Sheet.Free[P] - StaysBelowCm) / 2.5f, 0.f, 1.f);
			}
		}
	}

	/** The particles of Sheet that lie at rest close under a triangle that none of their neighbours touches (FSheet::Flaps), and the part of the sheet that covers them */
	void FindFlaps(TConstArrayView<FVector3f> Rest, MwhClothLayers::FSheet& Sheet)
	{
		constexpr float LeastCm = 0.3f, MostCm = 1.6f, BesideCm = 0.7f, ReachCm = 3.f;
		const int32 Num = Rest.Num();
		TArray<FVector3f> Normals, Middles;
		Normals.Init(FVector3f::ZeroVector, Num);
		TArray<float> Sizes;
		for (const FIntVector3& T : Sheet.Triangles)
		{
			const FVector3f N = FVector3f::CrossProduct(Rest[T.Y] - Rest[T.X], Rest[T.Z] - Rest[T.X]).GetSafeNormal();
			const FVector3f Middle = (Rest[T.X] + Rest[T.Y] + Rest[T.Z]) / 3.f;
			Middles.Add(Middle);
			Sizes.Add(FMath::Sqrt(FMath::Max3(FVector3f::DistSquared(Middle, Rest[T.X]), FVector3f::DistSquared(Middle, Rest[T.Y]), FVector3f::DistSquared(Middle, Rest[T.Z]))));
			Normals[T.X] += N;
			Normals[T.Y] += N;
			Normals[T.Z] += N;
		}
		// (the triangles round a particle, and what of the mesh lies nearest to it at rest beside them; bFree: only where no flap is)
		TBitArray<> IsFlap(false, Num);
		TSet<int32> Ring;
		auto Covering = [&](int32 P, bool bFree, FVector3f& OutShares, FVector3f& OutAt)
		{
			Ring.Reset();
			for (int32 I = Sheet.First[P]; I < Sheet.First[P + 1]; ++I)
			{
				const FIntVector3& T = Sheet.Triangles[Sheet.Around[I]];
				Ring.Add(T.X);
				Ring.Add(T.Y);
				Ring.Add(T.Z);
			}
			float Least = FMath::Square(ReachCm);
			int32 On = INDEX_NONE;
			for (int32 I = 0; I < Sheet.Triangles.Num(); ++I)
			{
				const FIntVector3& T = Sheet.Triangles[I];
				if (FVector3f::DistSquared(Rest[P], Middles[I]) > FMath::Square(Sizes[I] + ReachCm) || Ring.Contains(T.X) || Ring.Contains(T.Y) || Ring.Contains(T.Z)
					|| (bFree && (IsFlap[T.X] || IsFlap[T.Y] || IsFlap[T.Z])))
				{
					continue;
				}
				const FVector3f S = NearestShares(Rest[P], Rest[T.X], Rest[T.Y], Rest[T.Z]);
				const FVector3f Q = Rest[T.X] * S.X + Rest[T.Y] * S.Y + Rest[T.Z] * S.Z;
				if (const float D = FVector3f::DistSquared(Rest[P], Q); D < Least)
				{
					Least = D;
					On = I;
					OutShares = S;
					OutAt = Q;
				}
			}
			return On;
		};
		TArray<int32> Found;
		for (int32 P = 0; P < Num; ++P)
		{
			FVector3f Shares = FVector3f::ZeroVector, At = FVector3f::ZeroVector;
			const int32 On = Sheet.First[P] == Sheet.First[P + 1] || Sheet.Free[P] <= StaysBelowCm ? INDEX_NONE : Covering(P, false, Shares, At);
			if (On == INDEX_NONE)
			{
				continue;
			}
			const FIntVector3& T = Sheet.Triangles[On];
			FVector3f Normal = Normals[T.X] * Shares.X + Normals[T.Y] * Shares.Y + Normals[T.Z] * Shares.Z;
			if (!Normal.Normalize())
			{
				continue;
			}
			const FVector3f Off = Rest[P] - At;
			const float Deep = -(Off | Normal);
			if (Deep > LeastCm && Deep < MostCm && (Off + Normal * Deep).Size() < BesideCm)
			{
				Sheet.Flaps.Emplace(P, Deep);
				Found.Add(P);
			}
		}
		if (Found.IsEmpty())
		{
			return;
		}
		for (const int32 P : Found)
		{
			IsFlap[P] = true;
		}
		// the part that covers them: near the triangles over them, and none of the cloth the flaps are the edge of (asked for the nearest cloth, a flap in a fold found its own side and
		// went behind that)
		constexpr int32 CoverRings = 3, OwnRings = 2;
		TSet<int32> Over;
		TBitArray<> Near(false, Num), Mine(false, Num);
		for (const int32 P : Found)
		{
			FVector3f Shares, At;
			Mine[P] = true;
			if (const int32 On = Covering(P, true, Shares, At); On != INDEX_NONE)
			{
				Over.Add(On);
				for (int32 E = 0; E < 3; ++E)
				{
					Near[Sheet.Triangles[On][E]] = true;
				}
			}
		}
		auto Grow = [&Sheet](TBitArray<>& Of, int32 Rings)
		{
			for (int32 Round = 0; Round < Rings; ++Round)
			{
				const TBitArray<> Before(Of);
				for (const FIntVector3& T : Sheet.Triangles)
				{
					if (Before[T.X] || Before[T.Y] || Before[T.Z])
					{
						Of[T.X] = true;
						Of[T.Y] = true;
						Of[T.Z] = true;
					}
				}
			}
		};
		Grow(Near, CoverRings);
		Grow(Mine, OwnRings);
		TSharedPtr<MwhClothLayers::FSheet, ESPMode::ThreadSafe> Laps = MakeShared<MwhClothLayers::FSheet, ESPMode::ThreadSafe>();
		Laps->Piece = Sheet.Piece;
		Laps->Free = Sheet.Free;
		Laps->Rim = Sheet.Rim;
		TArray<int32> Has;
		Has.Init(0, Num + 1);
		for (int32 I = 0; I < Sheet.Triangles.Num(); ++I)
		{
			const FIntVector3& T = Sheet.Triangles[I];
			if (Over.Contains(I) || (Near[T.X] && Near[T.Y] && Near[T.Z] && !Mine[T.X] && !Mine[T.Y] && !Mine[T.Z]))
			{
				Laps->Triangles.Add(T);
				++Has[T.X + 1];
				++Has[T.Y + 1];
				++Has[T.Z + 1];
			}
		}
		if (Laps->Triangles.IsEmpty())
		{
			Sheet.Flaps.Reset();
			return;
		}
		for (int32 P = 0; P < Num; ++P)
		{
			Has[P + 1] += Has[P];
		}
		Laps->First = Has;
		Laps->Around.SetNumUninitialized(Laps->Triangles.Num() * 3);
		for (int32 T = 0; T < Laps->Triangles.Num(); ++T)
		{
			for (int32 E = 0; E < 3; ++E)
			{
				Laps->Around[Has[Laps->Triangles[T][E]]++] = T;
			}
		}
		Sheet.Laps = Laps;
	}
}

TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe> MwhClothLayers::MakeSheet(TConstArrayView<FVector3f> Rest, TConstArrayView<uint32> Triangles, TConstArrayView<float> Free, bool bFlaps, bool bCreases,
	TConstArrayView<float> Left, float LeftFrom, bool bRadial)
{
	const int32 Num = Rest.Num();
	auto IsLeft = [&Left, LeftFrom](int32 P) { return Left.IsValidIndex(P) && Left[P] > LeftFrom; };
	TSharedPtr<FSheet, ESPMode::ThreadSafe> Out = MakeShared<FSheet, ESPMode::ThreadSafe>();
	// the pieces
	TArray<int32> Parent;
	Parent.SetNumUninitialized(Num);
	for (int32 P = 0; P < Num; ++P)
	{
		Parent[P] = P;
	}
	auto Root = [&Parent](int32 P)
	{
		while (Parent[P] != P)
		{
			P = Parent[P] = Parent[Parent[P]];
		}
		return P;
	};
	for (int32 At = 0; At + 2 < Triangles.Num(); At += 3)
	{
		const FIntVector3 T{int32(Triangles[At]), int32(Triangles[At + 1]), int32(Triangles[At + 2])};
		if (Rest.IsValidIndex(T.X) && Rest.IsValidIndex(T.Y) && Rest.IsValidIndex(T.Z) && T.X != T.Y && T.Y != T.Z && T.X != T.Z && !IsLeft(T.X) && !IsLeft(T.Y) && !IsLeft(T.Z))
		{
			Out->Triangles.Add(T);
			Parent[Root(T.Y)] = Root(T.X);
			Parent[Root(T.Z)] = Root(T.X);
		}
	}
	Out->Piece.SetNumUninitialized(Num);
	TArray<FVector3f> Middle;
	Middle.Init(FVector3f::ZeroVector, Num);
	TArray<int32> Count;
	Count.Init(0, Num);
	for (int32 P = 0; P < Num; ++P)
	{
		const int32 R = Out->Piece[P] = Root(P);
		Middle[R] += Rest[P];
		++Count[R];
	}
	// (a piece that stays where it is skinned to is no layer to be ordered with: a coat's sleeve hangs beside the skirt, and a point of the dress nearer to it than to the coat's side
	// was put on the sleeve's far side, away from the wearer)
	TBitArray<> Swings(false, Num);
	for (int32 P = 0; P < Num && P < Free.Num(); ++P)
	{
		if (Free[P] > 0.5f)
		{
			Swings[Out->Piece[P]] = true;
		}
	}
	Out->Triangles.RemoveAll([&Swings, &Out](const FIntVector3& T) { return !Swings[Out->Piece[T.X]]; });
	// a piece goes round a part of the wearer: seen from its middle its outside is the far side
	TArray<float> Outwards;
	Outwards.Init(0.f, Num);
	for (const FIntVector3& T : Out->Triangles)
	{
		const int32 R = Out->Piece[T.X];
		const FVector3f N = FVector3f::CrossProduct(Rest[T.Y] - Rest[T.X], Rest[T.Z] - Rest[T.X]);
		Outwards[R] += N | ((Rest[T.X] + Rest[T.Y] + Rest[T.Z]) / 3.f - Middle[R] / float(FMath::Max(Count[R], 1)));
	}
	TArray<int32> Has;
	Has.Init(0, Num + 1);
	TMap<uint64, int32> Edges;
	Edges.Reserve(Out->Triangles.Num() * 2);
	for (FIntVector3& T : Out->Triangles)
	{
		if (Outwards[Out->Piece[T.X]] < 0.f)
		{
			Swap(T.Y, T.Z);
		}
		if (bRadial)
		{
			// (level, from the piece's middle line: a trunk stands upright at rest)
			FVector3f Way = (Rest[T.X] + Rest[T.Y] + Rest[T.Z]) / 3.f - Middle[Out->Piece[T.X]] / float(FMath::Max(Count[Out->Piece[T.X]], 1));
			Way.Z = 0.f;
			if (Way.Normalize() && (FVector3f::CrossProduct(Rest[T.Y] - Rest[T.X], Rest[T.Z] - Rest[T.X]).GetSafeNormal() | Way) < -0.3f)
			{
				Swap(T.Y, T.Z);
				++Out->Turned;
			}
		}
		for (int32 E = 0; E < 3; ++E)
		{
			const int32 A = T[E], B = T[(E + 1) % 3];
			++Has[A + 1];
			++Edges.FindOrAdd((uint64(uint32(FMath::Min(A, B))) << 32) | uint32(FMath::Max(A, B)));
		}
	}
	for (int32 P = 0; P < Num; ++P)
	{
		Has[P + 1] += Has[P];
	}
	Out->First = Has;
	Out->Around.SetNumUninitialized(Out->Triangles.Num() * 3);
	for (int32 T = 0; T < Out->Triangles.Num(); ++T)
	{
		for (int32 E = 0; E < 3; ++E)
		{
			Out->Around[Has[Out->Triangles[T][E]]++] = T;
		}
	}
	Out->Rim.Init(false, Num);
	for (const TPair<uint64, int32>& Edge : Edges)
	{
		if (Edge.Value == 1)
		{
			Out->Rim[int32(Edge.Key >> 32)] = true;
			Out->Rim[int32(Edge.Key & 0xffffffffu)] = true;
		}
	}
	Out->Free.Init(0.f, Num);
	for (int32 P = 0; P < Num && P < Free.Num(); ++P)
	{
		Out->Free[P] = Free[P];
	}
	// the upright edges: a particle with two neighbours along the rim, one over and one under it, in a line that hardly turns
	TArray<FIntVector2> Beside;
	Beside.Init(FIntVector2(INDEX_NONE, INDEX_NONE), Num);
	TArray<uint8> Neighbours;
	Neighbours.Init(0, Num);
	for (const TPair<uint64, int32>& Edge : Edges)
	{
		if (Edge.Value == 1)
		{
			const int32 A = int32(Edge.Key >> 32), B = int32(Edge.Key & 0xffffffffu);
			const int32 Upper = Rest[A].Z >= Rest[B].Z ? A : B, Lower = Upper == A ? B : A;
			Beside[Upper].Y = Lower;
			Beside[Lower].X = Upper;
			++Neighbours[A];
			++Neighbours[B];
		}
	}
	for (int32 P = 0; P < Num; ++P)
	{
		if (Neighbours[P] != 2 || Beside[P].X == INDEX_NONE || Beside[P].Y == INDEX_NONE || Out->Free[P] <= StaysBelowCm)
		{
			continue;
		}
		const FVector3f Down = (Rest[P] - Rest[Beside[P].X]).GetSafeNormal(), On = (Rest[Beside[P].Y] - Rest[P]).GetSafeNormal();
		if (Down.Z < -0.7f && On.Z < -0.7f && (Down | On) > 0.85f)
		{
			Out->Upright.Add(FIntVector3(P, Beside[P].X, Beside[P].Y));
		}
	}
	if (bFlaps)
	{
		FindFlaps(Rest, *Out);
	}
	if (bCreases)
	{
		FindCreases(Rest, *Out);
	}
	return Out;
}

void MwhClothLayers::Broaden(const FSheet& Sheet, int32 Passes, TArrayView<FVector3f> At)
{
	const int32 Num = At.Num();
	if (Passes <= 0 || Sheet.Links.IsEmpty() || Num != Sheet.Piece.Num() || Num != Sheet.RestOut.Num() || Num != Sheet.NumLinks.Num())
	{
		return;
	}
	// (what swings by 6 cm and more takes all of it: at the still cloth's edge none)
	constexpr float Towards = 0.55f, Back = -0.58f, FullBelowCm = 6.f;
	TArray<FVector3f> Faces, Normals, Middles, Move;
	auto Step = [&](float Go)
	{
		Middles.Init(FVector3f::ZeroVector, Num);
		for (const FIntPoint& Link : Sheet.Links)
		{
			Middles[Link.X] += At[Link.Y];
			Middles[Link.Y] += At[Link.X];
		}
		FacesOf(Sheet, At, Faces);
		Normals.Init(FVector3f::ZeroVector, Num);
		for (int32 T = 0; T < Faces.Num(); ++T)
		{
			Normals[Sheet.Triangles[T].X] += Faces[T];
			Normals[Sheet.Triangles[T].Y] += Faces[T];
			Normals[Sheet.Triangles[T].Z] += Faces[T];
		}
		auto Share = [&](int32 P) { return Go * FMath::Clamp(Sheet.Free[P] / FullBelowCm, 0.f, 1.f); };
		Move.Init(FVector3f::ZeroVector, Num);
		for (int32 P = 0; P < Num; ++P)
		{
			// (out of the cloth and into it only, and no further than its shape at rest: to the middle itself, the rows slid together where they lie closer above than below, and the
			// cloth between them was drawn half as long again in a ring round the skirt)
			if (!Sheet.Rim[P] && Sheet.NumLinks[P] > 0.f && Normals[P].Normalize())
			{
				Move[P] = Normals[P] * (Share(P) * (((Middles[P] / Sheet.NumLinks[P] - At[P]) | Normals[P]) - Sheet.RestOut[P]));
			}
		}
		// (a point of an open edge: across the line between its neighbours on it, not along it)
		auto Across = [&](int32 P, int32 A, int32 B)
		{
			const FVector3f Line = (At[B] - At[A]).GetSafeNormal(1.e-12f), To = 0.5f * (At[A] + At[B]) - At[P];
			Move[P] = (To - Line * (To | Line)) * Share(P);
		};
		for (const FSheet::FCorner& C : Sheet.Hem)
		{
			Across(C.P, C.A, C.B);
		}
		for (const FIntVector3& U : Sheet.Upright)
		{
			Across(U.X, U.Y, U.Z);
		}
		for (int32 P = 0; P < Num; ++P)
		{
			At[P] += Move[P];
		}
	};
	for (int32 Pass = 0; Pass < Passes; ++Pass)
	{
		Step(Towards);
		Step(Back);
	}
}

int32 MwhClothLayers::OpenCreases(const FSheet& Sheet, float Share, TArrayView<FVector3f> At)
{
	const int32 Num = At.Num();
	if (Share <= 0.f || Sheet.Creases.IsEmpty() || Num != Sheet.Piece.Num() || Num != Sheet.Free.Num() || Sheet.LinkCm.Num() != Sheet.Links.Num())
	{
		return 0;
	}
	// (from FromDeg on a little, from FullDeg on all of it: nothing jumps when a crease becomes sharp)
	constexpr float FromDeg = 60.f, FullDeg = 100.f, Beside = 0.75f, Shortest = 0.85f, Longest = 1.1f, MostCm = 4.f;
	constexpr int32 Rounds = 8, Rings = 2;
	TArray<FVector3f> Faces;
	FacesOf(Sheet, At, Faces);
	TArray<float> Weight;
	Weight.Init(0.f, Num);
	bool bAny = false;
	for (const FSheet::FCrease& C : Sheet.Creases)
	{
		const float Dot = Faces[C.One] | Faces[C.Other];
		if (Dot < 0.5f)
		{
			if (const float S = FMath::SmoothStep(FromDeg, FullDeg, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Dot, -1.f, 1.f))) - 0.5f * C.RestDeg); S > 0.f)
			{
				for (const int32 P : { C.A, C.B, C.C, C.D })
				{
					Weight[P] = FMath::Max(Weight[P], S);
				}
				bAny = true;
			}
		}
	}
	if (!bAny)
	{
		return 0;
	}
	for (int32 Ring = 0; Ring < Rings; ++Ring)
	{
		const TArray<float> Before = Weight;
		for (const FIntPoint& L : Sheet.Links)
		{
			Weight[L.X] = FMath::Max(Weight[L.X], Beside * Before[L.Y]);
			Weight[L.Y] = FMath::Max(Weight[L.Y], Beside * Before[L.X]);
		}
	}
	for (int32 P = 0; P < Num; ++P)
	{
		Weight[P] *= FMath::Clamp((Sheet.Free[P] - StaysBelowCm) / 2.5f, 0.f, 1.f);
	}
	const TArray<FVector3f> Solved(At);
	// (two particles are brought Cm apart, each by its part of the weight)
	auto Hold = [&](int32 A, int32 B, float Least, float Most)
	{
		const float Sum = Weight[A] + Weight[B];
		if (Sum <= 0.f)
		{
			return;
		}
		const FVector3f Way = At[A] - At[B];
		const float Long = Way.Size(), To = FMath::Clamp(Long, Least, Most);
		if (To != Long && Long > 1.e-4f)
		{
			const FVector3f Move = Way * ((To - Long) / (Long * Sum));
			At[A] += Move * Weight[A];
			At[B] -= Move * Weight[B];
		}
	};
	for (int32 Round = 0; Round < Rounds; ++Round)
	{
		for (const FSheet::FCrease& C : Sheet.Creases)
		{
			Hold(C.C, C.D, C.OpenCm, UE_BIG_NUMBER);
		}
		for (int32 L = 0; L < Sheet.Links.Num(); ++L)
		{
			Hold(Sheet.Links[L].X, Sheet.Links[L].Y, Shortest * Sheet.LinkCm[L], Longest * Sheet.LinkCm[L]);
		}
	}
	int32 Moved = 0;
	for (int32 P = 0; P < Num; ++P)
	{
		const FVector3f Went = At[P] - Solved[P];
		const float Size = Went.Size();
		if (Size > 0.f)
		{
			At[P] = Solved[P] + Went * (FMath::Min(Share, 1.f) * Weight[P] * FMath::Min(1.f, MostCm / Size));
			Moved += Size > 0.01f ? 1 : 0;
		}
	}
	return Moved;
}

int32 MwhClothLayers::FlattenFolds(const FSheet& Sheet, int32 Passes, TConstArrayView<FVector4f> Thighs, TArrayView<FVector3f> At)
{
	const int32 Num = At.Num();
	if (Passes <= 0 || Sheet.Creases.IsEmpty() || Num != Sheet.Piece.Num() || Num != Sheet.Free.Num() || Num != Sheet.NumLinks.Num() || Num != Sheet.Rim.Num())
	{
		return 0;
	}
	constexpr float FromDeg = 60.f, FullDeg = 100.f, Beside = 0.8f, StaysUnderCm = 3.f;
	constexpr int32 Rings = 3;
	TArray<FVector3f> Faces;
	FacesOf(Sheet, At, Faces);
	TArray<float> Weight;
	Weight.Init(0.f, Num);
	bool bAny = false;
	for (const FSheet::FCrease& C : Sheet.Creases)
	{
		const float Dot = Faces[C.One] | Faces[C.Other];
		if (Dot < 0.5f)
		{
			if (const float S = FMath::SmoothStep(FromDeg, FullDeg, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Dot, -1.f, 1.f))) - 0.5f * C.RestDeg); S > 0.f)
			{
				for (const int32 P : { C.A, C.B, C.C, C.D })
				{
					Weight[P] = FMath::Max(Weight[P], S);
				}
				bAny = true;
			}
		}
	}
	if (!bAny)
	{
		return 0;
	}
	TArray<float> Before;
	for (int32 Ring = 0; Ring < Rings; ++Ring)
	{
		Before = Weight;
		for (const FIntPoint& L : Sheet.Links)
		{
			Weight[L.X] = FMath::Max(Weight[L.X], Beside * Before[L.Y]);
			Weight[L.Y] = FMath::Max(Weight[L.Y], Beside * Before[L.X]);
		}
	}
	int32 Moved = 0;
	for (int32 P = 0; P < Num; ++P)
	{
		Weight[P] *= FMath::Clamp((Sheet.Free[P] - StaysUnderCm) / 2.5f, 0.f, 1.f);
		Moved += Weight[P] > 0.f ? 1 : 0;
	}
	if (Moved == 0)
	{
		return 0;
	}
	const TArray<FVector3f> Folded = Thighs.IsEmpty() ? TArray<FVector3f>() : TArray<FVector3f>(At);
	TArray<FVector3f> Middles;
	for (int32 Pass = 0; Pass < Passes; ++Pass)
	{
		Middles.Init(FVector3f::ZeroVector, Num);
		for (const FIntPoint& L : Sheet.Links)
		{
			Middles[L.X] += At[L.Y];
			Middles[L.Y] += At[L.X];
		}
		for (int32 P = 0; P < Num; ++P)
		{
			// (a point of an open edge has no cloth on its other side: see below; one that is on no list of them stays)
			Middles[P] = Sheet.Rim[P] || Sheet.NumLinks[P] <= 0.f ? At[P] : Middles[P] / Sheet.NumLinks[P];
		}
		for (const FSheet::FCorner& C : Sheet.Hem)
		{
			Middles[C.P] = 0.5f * (At[C.A] + At[C.B]);
		}
		for (const FIntVector3& U : Sheet.Upright)
		{
			Middles[U.X] = 0.5f * (At[U.Y] + At[U.Z]);
		}
		for (int32 P = 0; P < Num; ++P)
		{
			At[P] += (Middles[P] - At[P]) * (0.5f * Weight[P]);
		}
	}
	for (int32 P = 0; P < Folded.Num(); ++P)
	{
		if (Weight[P] > 0.f)
		{
			KeepOffThighs(Folded[P], Thighs, At[P]);
		}
	}
	return Moved;
}

void MwhClothLayers::KeepOffThighs(const FVector3f& Solved, TConstArrayView<FVector4f> Thighs, FVector3f& At)
{
	// (from capsules that lie up to some 3 cm under a heavy thigh's skin)
	constexpr float RoomCm = 5.f;
	for (int32 Thigh = 0; Thigh + 1 < Thighs.Num(); Thigh += 2)
	{
		FVector3f Way;
		const float Was = OffCapsule(Solved, Thighs[Thigh], Thighs[Thigh + 1], Way);
		const float Now = OffCapsule(At, Thighs[Thigh], Thighs[Thigh + 1], Way);
		At += Way * FMath::Max(FMath::Min(Was, RoomCm) - Now, 0.f);
	}
}

int32 MwhClothLayers::EaseCreases(const FSheet& Sheet, float Share, TArrayView<FVector3f> At)
{
	const int32 Num = At.Num();
	if (Share <= 0.f || Sheet.Creases.IsEmpty() || Num != Sheet.Piece.Num())
	{
		return 0;
	}
	// (in, towards the body, it goes less far; a particle's neighbours come along)
	constexpr float InShare = 0.4f, Beside = 0.6f, MostCm = 2.5f, HemShare = 0.85f;
	constexpr int32 Passes = 3;
	const TArray<FVector3f> Solved(At);
	TArray<FVector3f> Faces, Normals, Middles;
	TArray<float> Sharp, Wide;
	for (int32 Pass = 0; Pass < Passes; ++Pass)
	{
		FacesOf(Sheet, At, Faces);
		Sharp.Init(0.f, Num);
		bool bAny = false;
		for (const FSheet::FCrease& C : Sheet.Creases)
		{
			const float Dot = Faces[C.One] | Faces[C.Other];
			if (Dot < C.CosFrom)
			{
				const float S = FMath::SmoothStep(CreaseFromDeg, CreaseFullDeg, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Dot, -1.f, 1.f))) - C.RestDeg);
				Sharp[C.A] = FMath::Max(Sharp[C.A], S);
				Sharp[C.B] = FMath::Max(Sharp[C.B], S);
				bAny = true;
			}
		}
		for (const FSheet::FCorner& C : Sheet.Hem)
		{
			const FVector3f& A = At[C.A];
			const FVector3f Line = At[C.B] - A;
			const float S = FMath::SmoothStep(CreaseFromDeg, CreaseFullDeg, TurnAt(A, At[C.P], At[C.B]) - C.RestDeg);
			if (const float Long = Line.SizeSquared(); S > 0.f && Long > 1e-6f)
			{
				At[C.P] += Share * HemShare * S * (A + Line * FMath::Clamp(((At[C.P] - A) | Line) / Long, 0.f, 1.f) - At[C.P]);
			}
		}
		if (!bAny)
		{
			continue;
		}
		Wide = Sharp;
		Middles.Init(FVector3f::ZeroVector, Num);
		for (const FIntPoint& L : Sheet.Links)
		{
			Wide[L.X] = FMath::Max(Wide[L.X], Beside * Sharp[L.Y]);
			Wide[L.Y] = FMath::Max(Wide[L.Y], Beside * Sharp[L.X]);
			Middles[L.X] += At[L.Y];
			Middles[L.Y] += At[L.X];
		}
		Normals.Init(FVector3f::ZeroVector, Num);
		for (int32 T = 0; T < Faces.Num(); ++T)
		{
			Normals[Sheet.Triangles[T].X] += Faces[T];
			Normals[Sheet.Triangles[T].Y] += Faces[T];
			Normals[Sheet.Triangles[T].Z] += Faces[T];
		}
		for (int32 P = 0; P < Num; ++P)
		{
			const float Go = Share * Wide[P] * Sheet.Give[P];
			if (Go > 0.f && Normals[P].Normalize())
			{
				const float Out = ((Middles[P] / Sheet.NumLinks[P] - At[P]) | Normals[P]) - Sheet.RestOut[P];
				At[P] += Normals[P] * (Go * (Out > 0.f ? Out : InShare * Out));
			}
		}
	}
	int32 Moved = 0;
	for (int32 P = 0; P < Num; ++P)
	{
		const FVector3f Went = At[P] - Solved[P];
		if (const float Size = Went.Size(); Size > 0.01f)
		{
			At[P] = Solved[P] + Went * (FMath::Min(Size, MostCm) / Size);
			++Moved;
		}
	}
	return Moved;
}

int32 MwhClothLayers::KeepFlaps(const FSheet& Sheet, float Share, float MostCm, TArrayView<FVector3f> At, float& OutMostCm)
{
	if (Share <= 0.f || MostCm <= 0.f || !Sheet.Laps.IsValid() || At.Num() != Sheet.Piece.Num())
	{
		return 0;
	}
	// (beside the edge of the part that covers it a flap may show: a vent that opens. The further, the more)
	constexpr float Slope = 0.25f, ReachCm = 8.f;
	constexpr int32 Passes = 2;
	const FClothSurface Surface(*Sheet.Laps, At);
	int32 Moved = 0;
	for (const TPair<int32, float>& Flap : Sheet.Flaps)
	{
		FVector3f& P = At[Flap.Key];
		const FVector3f From = P;
		for (int32 Pass = 0; Pass < Passes; ++Pass)
		{
			FClothSurface::FPlace Place;
			if (!Surface.Find(P, ReachCm, Place))
			{
				break;
			}
			const float Move = Place.Out + Share * Flap.Value - Slope * Place.Beside;
			if (Move <= 0.f)
			{
				break;
			}
			P -= Place.Normal * Move;
		}
		float Went = FVector3f::Dist(From, P);
		if (Went > 0.f)
		{
			// (at 3 cm at most the flap stood up to 2 cm out through the half over it while a man stood still: the solver leaves it up to 5 cm on the wrong side)
			P = Went > MostCm ? From + (P - From) * (MostCm / Went) : P;
			Went = FMath::Min(Went, MostCm);
			OutMostCm = FMath::Max(OutMostCm, Went);
			++Moved;
		}
	}
	return Moved;
}

int32 MwhClothLayers::KeepOver(const FSheet& Body, TConstArrayView<int32> Sleeve, float GapCm, float MostCm, TArrayView<FVector3f> At, float& OutMostCm)
{
	if (Sleeve.IsEmpty() || Body.Triangles.IsEmpty() || At.Num() != Body.Piece.Num())
	{
		return 0;
	}
	// (most of the time the sleeves are nowhere near)
	FBox3f Box(ForceInit);
	for (const FIntVector3& T : Body.Triangles)
	{
		Box += At[T.X];
	}
	Box = Box.ExpandBy(GapCm);
	if (!Sleeve.ContainsByPredicate([&](int32 P) { return Box.IsInsideOrOn(At[P]); }))
	{
		return 0;
	}
	const FClothSurface Surface(Body, At);
	int32 Moved = 0;
	for (const int32 P : Sleeve)
	{
		FClothSurface::FPlace Place;
		if (!Box.IsInsideOrOn(At[P]) || !Surface.Find(At[P], MostCm, Place) || Place.Beside > GapCm)
		{
			continue;
		}
		const float Move = GapCm - Place.Out;
		if (Move > 0.f)
		{
			At[P] += Place.Normal * FMath::Min(Move, MostCm);
			OutMostCm = FMath::Max(OutMostCm, FMath::Min(Move, MostCm));
			++Moved;
		}
	}
	return Moved;
}

void MwhClothLayers::EvenEdges(const FSheet& Sheet, float Share, TArrayView<FVector3f> At)
{
	if (Share <= 0.f || At.Num() != Sheet.Piece.Num())
	{
		return;
	}
	TArray<FVector3f, TInlineAllocator<128>> To;
	To.SetNumUninitialized(Sheet.Upright.Num());
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		for (int32 I = 0; I < To.Num(); ++I)
		{
			const FVector3f& P = At[Sheet.Upright[I].X];
			const FVector3f& A = At[Sheet.Upright[I].Y];
			const FVector3f Line = At[Sheet.Upright[I].Z] - A;
			const float Long = Line.SizeSquared();
			To[I] = P + FMath::Min(Share, 1.f) * (A + Line * (Long > 1e-6f ? FMath::Clamp(((P - A) | Line) / Long, 0.f, 1.f) : 0.5f) - P);
		}
		for (int32 I = 0; I < To.Num(); ++I)
		{
			At[Sheet.Upright[I].X] = To[I];
		}
	}
}

int32 MwhClothLayers::KeepUnder(const FSheet& Outer, TConstArrayView<FVector3f> OuterAt, const FSheet& Inner, const FOrder& Order, TArrayView<FVector3f> InnerAt, float& OutMostCm)
{
	if (OuterAt.Num() != Outer.Piece.Num() || InnerAt.Num() != Inner.Piece.Num() || OuterAt.IsEmpty())
	{
		return 0;
	}
	const FClothSurface Surface(Outer, OuterAt);
	// (under a top: most of a skirt hangs far below the hem or stands out over the hips beside it. Only what lies about the top's own box goes in, as far round it as the slope takes a move, and it
	// fades out over that border: nothing steps there while the arms go up and the border grows. A border as wide as the reach drew a ledge into a skirt under a T-shirt's hem)
	FBox3f Box(ForceInit);
	const float BorderCm = FMath::Min(Order.ReachCm, (Order.MostCm + Order.GapCm) / FMath::Max(Order.Slope, 0.1f));
	const float WholeCm = 0.75f * BorderCm, NoneCm = (Order.bSoftBorder ? 1.25f : 1.f) * BorderCm;
	if (Order.bSheetOnly)
	{
		for (const FIntVector3& T : Outer.Triangles)
		{
			Box += OuterAt[T.X];
			Box += OuterAt[T.Y];
			Box += OuterAt[T.Z];
		}
	}
	int32 Moved = 0;
	for (int32 Index = 0; Index < InnerAt.Num(); ++Index)
	{
		FVector3f& P = InnerAt[Index];
		FClothSurface::FPlace Place;
		const float Outside = Order.bSheetOnly ? FMath::Sqrt(Box.ComputeSquaredDistanceToPoint(P)) : 0.f;
		if ((Order.bSheetOnly && (Outside > NoneCm || Inner.First[Index] == Inner.First[Index + 1])) || !Surface.Find(P, Order.ReachCm, Place))
		{
			continue;
		}
		// (under a top the move fades out before the reach ends: a lap in front of the belly is no cloth under the hem, and nothing steps where the reach ends)
		float Near = 1.f;
		if (Order.bSheetOnly)
		{
			const FVector3f On = OuterAt[Place.Corners.X] * Place.Shares.X + OuterAt[Place.Corners.Y] * Place.Shares.Y + OuterAt[Place.Corners.Z] * Place.Shares.Z;
			Near = (1.f - FMath::SmoothStep(0.45f * Order.ReachCm, 0.85f * Order.ReachCm, FVector3f::Dist(P, On))) * (Order.bSoftBorder ? 1.f - FMath::SmoothStep(WholeCm, NoneCm, Outside) : 1.f);
		}
		const float Move = Near * FMath::Min(Place.Out + Order.GapCm - Order.Slope * Place.Beside, Order.MostCm);
		if (Move > 0.f)
		{
			P -= Place.Normal * Move;
			OutMostCm = FMath::Max(OutMostCm, Move);
			++Moved;
		}
	}
	return Moved;
}

int32 MwhClothLayers::PushOver(const FSheet& Inner, TConstArrayView<FVector3f> InnerAt, const FSheet& Outer, const FOrder& Order, TArrayView<FVector3f> OuterAt, float& OutMostCm)
{
	if (OuterAt.Num() != Outer.Piece.Num() || InnerAt.Num() != Inner.Piece.Num() || OuterAt.IsEmpty())
	{
		return 0;
	}
	const FClothSurface Surface(Outer, OuterAt);
	TArray<FVector3f> Push;
	Push.Init(FVector3f::ZeroVector, OuterAt.Num());
	constexpr float BesideCm = 0.5f;
	bool bAny = false;
	for (int32 Index = 0; Index < InnerAt.Num(); ++Index)
	{
		const FVector3f& P = InnerAt[Index];
		FClothSurface::FPlace Place;
		// (bSheetOnly: a pleated skirt's folds are of no triangle and lie where the solver was given them, not where they are drawn)
		if ((Order.bSheetOnly && Inner.First[Index] == Inner.First[Index + 1]) || !Surface.Find(P, Order.ReachCm, Place) || Place.Beside > BesideCm)
		{
			continue;
		}
		float Move = Place.Out + Order.GapCm;
		if (Move <= 0.f || Move > Order.ReachCm)
		{
			continue;
		}
		Move *= Order.Share * (Order.FadeFromCm > 0.f ? 1.f - FMath::SmoothStep(Order.FadeFromCm, Order.ReachCm, Move) : 1.f);
		if (Order.LeastFacing > -1.f)
		{
			FVector3f Facing = FVector3f::ZeroVector;
			for (int32 I = Inner.First[Index]; I < Inner.First[Index + 1]; ++I)
			{
				const FIntVector3& T = Inner.Triangles[Inner.Around[I]];
				Facing += FVector3f::CrossProduct(InnerAt[T.Y] - InnerAt[T.X], InnerAt[T.Z] - InnerAt[T.X]).GetSafeNormal();
			}
			const float Same = Facing.GetSafeNormal() | Place.Normal;
			if (Same < Order.LeastFacing)
			{
				continue;
			}
			Move *= Order.FullFacing > Order.LeastFacing ? FMath::SmoothStep(Order.LeastFacing, Order.FullFacing, Same) : 1.f;
		}
		if (Move <= 0.f)
		{
			continue;
		}
		// (the point of the outer cloth over P goes out by Move: each corner of its triangle by its share in it)
		const float Shared = Move / FMath::Max(Place.Shares.SizeSquared(), 0.2f);
		for (int32 E = 0; E < 3; ++E)
		{
			const int32 C = Place.Corners[E];
			const FVector3f Own = Place.Normal * (Shared * Place.Shares[E]);
			if (Outer.Free[C] > StaysBelowCm && Own.SizeSquared() > Push[C].SizeSquared())
			{
				Push[C] = Own;
				bAny = true;
			}
		}
	}
	if (!bAny)
	{
		return 0;
	}
	if (Order.EvenPasses > 0)
	{
		// (every push goes half way to those of the cloth round it, and out again by what its own place lacks then)
		const TArray<FVector3f> Asked(Push);
		TArray<FVector3f> Was;
		for (int32 Pass = 0; Pass < Order.EvenPasses; ++Pass)
		{
			Was = Push;
			for (int32 C = 0; C < Push.Num(); ++C)
			{
				if (Outer.Free[C] <= StaysBelowCm || Outer.First[C] == Outer.First[C + 1])
				{
					continue;
				}
				FVector3f Sum = FVector3f::ZeroVector;
				for (int32 I = Outer.First[C]; I < Outer.First[C + 1]; ++I)
				{
					const FIntVector3& T = Outer.Triangles[Outer.Around[I]];
					Sum += Was[T.X] + Was[T.Y] + Was[T.Z] - Was[C];
				}
				const FVector3f Mixed = 0.5f * Was[C] + Sum * (0.25f / float(Outer.First[C + 1] - Outer.First[C]));
				const float Asks = Asked[C].Size();
				const FVector3f Way = Asks > 0.f ? Asked[C] / Asks : FVector3f::ZeroVector;
				Push[C] = Mixed + Way * FMath::Max(Asks - (Mixed | Way), 0.f);
			}
		}
	}
	// (no step round what was pushed)
	for (int32 Pass = 0; Pass < 2 && Order.EvenPasses <= 0; ++Pass)
	{
		const TArray<FVector3f> Before(Push);
		for (int32 C = 0; C < Push.Num(); ++C)
		{
			if (Outer.Free[C] <= StaysBelowCm || Outer.First[C] == Outer.First[C + 1])
			{
				continue;
			}
			FVector3f Sum = FVector3f::ZeroVector;
			for (int32 I = Outer.First[C]; I < Outer.First[C + 1]; ++I)
			{
				const FIntVector3& T = Outer.Triangles[Outer.Around[I]];
				Sum += Before[T.X] + Before[T.Y] + Before[T.Z] - Before[C];
			}
			Sum *= 0.5f / float(Outer.First[C + 1] - Outer.First[C]);
			if (Sum.SizeSquared() > FMath::Square(1.4f) * Before[C].SizeSquared())
			{
				Push[C] = Sum * 0.7f;
			}
		}
	}
	int32 Moved = 0;
	for (int32 C = 0; C < Push.Num(); ++C)
	{
		const float Size = Push[C].Size();
		if (Size > 0.f)
		{
			OuterAt[C] += Push[C] * (FMath::Min(Size, Order.ReachCm) / Size);
			OutMostCm = FMath::Max(OutMostCm, Size);
			++Moved;
		}
	}
	return Moved;
}

int32 MwhClothLayers::KeepOverFloor(const FSheet& Sheet, const FVector3f& Up, float FloorAt, float LiesCm, float Spread, TArrayView<FVector3f> At, float& OutMostCm)
{
	if (At.Num() != Sheet.Piece.Num())
	{
		return 0;
	}
	const float Least = FloorAt + LiesCm;
	bool bAny = false;
	for (const FVector3f& P : At)
	{
		if ((P | Up) < Least)
		{
			bAny = true;
			break;
		}
	}
	if (!bAny)
	{
		return 0;
	}
	// (the cloth's outside where it was solved, round the leg it hangs from)
	TArray<FVector3f> Outside;
	Outside.Init(FVector3f::ZeroVector, At.Num());
	for (const FIntVector3& T : Sheet.Triangles)
	{
		const FVector3f N = FVector3f::CrossProduct(At[T.Y] - At[T.X], At[T.Z] - At[T.X]);
		Outside[T.X] += N;
		Outside[T.Y] += N;
		Outside[T.Z] += N;
	}
	int32 Moved = 0;
	for (int32 P = 0; P < At.Num(); ++P)
	{
		const float Under = Least - (At[P] | Up);
		if (Under <= 0.f)
		{
			continue;
		}
		const FVector3f Level = Outside[P] - Up * (Outside[P] | Up);
		At[P] += Up * Under + Level.GetSafeNormal() * (Under * Spread);
		OutMostCm = FMath::Max(OutMostCm, Under);
		++Moved;
	}
	return Moved;
}

float MwhClothLayers::OffCapsule(const FVector3f& P, const FVector4f& EndA, const FVector4f& EndB, FVector3f& OutWay)
{
	const FVector3f A(EndA);
	const FVector3f Axis = FVector3f(EndB) - A;
	const float Along = FMath::Clamp(((P - A) | Axis) / FMath::Max(Axis.SizeSquared(), 1.e-4f), 0.f, 1.f);
	OutWay = P - (A + Axis * Along);
	const float Size = OutWay.Size();
	OutWay = Size > 1.e-3f ? OutWay / Size : FVector3f::ZeroVector;
	return Size - FMath::Lerp(EndA.W, EndB.W, Along);
}

int32 MwhClothLayers::PushOutOf(const FSheet& Sheet, TConstArrayView<FVector4f> Ends, TConstArrayView<float> Clear, float MostCm, TArrayView<FVector3f> At, float& OutMostCm)
{
	const int32 Num = At.Num(), Capsules = Ends.Num() / 2;
	if (Num != Sheet.Piece.Num() || Num != Sheet.Free.Num() || Capsules == 0 || Clear.Num() != Capsules * Num || MostCm <= 0.f)
	{
		return 0;
	}
	int32 Moved = 0;
	for (int32 P = 0; P < Num; ++P)
	{
		// (what is held to its skinned place stays, and what is of no triangle of this sheet: a top's sleeves)
		if (Sheet.Free[P] <= StaysBelowCm || Sheet.First[P] == Sheet.First[P + 1])
		{
			continue;
		}
		FVector3f Push = FVector3f::ZeroVector;
		for (int32 C = 0; C < Capsules; ++C)
		{
			FVector3f Way;
			const float Move = Clear[C * Num + P] - OffCapsule(At[P] + Push, Ends[2 * C], Ends[2 * C + 1], Way);
			if (Move > 0.f)
			{
				Push += Way * Move;
			}
		}
		const float Size = Push.Size();
		if (Size > 1.e-3f)
		{
			At[P] += Push * (FMath::Min(Size, MostCm) / Size);
			OutMostCm = FMath::Max(OutMostCm, FMath::Min(Size, MostCm));
			++Moved;
		}
	}
	return Moved;
}

namespace MwhHemRide
{
	// (the lift sets in SoftCm over the roof already and is whole SoftCm under it; a thigh counts from the hip's plane on, whole BeyondCm beyond it, and where a particle is before the thigh's
	// axis, whole from FrontShare of its radius on; beside the thigh the roof falls by Slope; MostCm: the most a column is lifted)
	constexpr float SoftCm = 4.f, BeyondCm = 6.f, FrontShare = 0.5f, Slope = 1.f, MostCm = 30.f;

	static float Smooth(float From, float To, float X)
	{
		const float T = FMath::Clamp((X - From) / FMath::Max(To - From, 1.e-6f), 0.f, 1.f);
		return T * T * (3.f - 2.f * T);
	}

	/** A thigh in one pose: hip, the way to the knee, its front (square to that), its side */
	struct FLeg
	{
		FVector3f Hip = FVector3f::ZeroVector, Along = FVector3f::ZeroVector, Over = FVector3f::ZeroVector, Side = FVector3f::ZeroVector;
		float Length = 0.f, RadiusHip = 0.f, RadiusKnee = 0.f;
	};

	static bool MakeLeg(const FVector4f& EndA, const FVector4f& EndB, const FVector3f& Front, FLeg& Out)
	{
		Out.Hip = FVector3f(EndA);
		Out.Along = FVector3f(EndB) - Out.Hip;
		Out.Length = Out.Along.Size();
		if (Out.Length < 1.f)
		{
			return false;
		}
		Out.Along /= Out.Length;
		Out.Over = Front - Out.Along * (Front | Out.Along);
		const float Size = Out.Over.Size();
		if (Size < 1.e-3f)
		{
			return false;
		}
		Out.Over /= Size;
		Out.Side = FVector3f::CrossProduct(Out.Along, Out.Over);
		Out.RadiusHip = EndA.W;
		Out.RadiusKnee = EndB.W;
		return true;
	}

	/** What a point lacks to the roof over the thigh (cm, rounded over SoftCm), and how much of it counts there (0..1) */
	static float Lack(const FLeg& Leg, const FVector3f& P, float ClearCm, float& OutCounts)
	{
		const FVector3f Rel = P - Leg.Hip;
		const float AlongCm = Rel | Leg.Along, Height = Rel | Leg.Over;
		const float Radius = FMath::Max(FMath::Lerp(Leg.RadiusHip, Leg.RadiusKnee, FMath::Clamp(AlongCm / Leg.Length, 0.f, 1.f)), 0.1f);
		OutCounts = Smooth(0.f, BeyondCm, AlongCm) * Smooth(0.f, FrontShare, Height / Radius) * (1.f - Smooth(0.f, 1.f, (AlongCm - Leg.Length) / (2.f * Radius)));
		const float R = Radius + ClearCm, Beside = FMath::Abs(Rel | Leg.Side);
		const float Roof = FMath::Sqrt(1.f + Slope * Slope);
		const float Tent = Beside * Roof <= R * Slope ? FMath::Sqrt(FMath::Max(R * R - Beside * Beside, 0.f)) : R * Roof - Beside * Slope;
		const float X = Height - Tent;
		return X >= SoftCm ? 0.f : (X <= -SoftCm ? -X : FMath::Square(SoftCm - X) / (4.f * SoftCm));
	}
}

bool MwhClothLayers::MakeHemRide(const FSheet& Trunk, TConstArrayView<FVector3f> Rest, TConstArrayView<FVector4f> RestEnds, TConstArrayView<FVector3f> RestFronts, float ClearCm, FHemRide& Out)
{
	Out = FHemRide();
	const int32 Num = Rest.Num(), Capsules = RestEnds.Num() / 2;
	if (Num == 0 || Num != Trunk.Piece.Num() || Num != Trunk.Free.Num() || Trunk.First.Num() != Num + 1 || Capsules == 0 || RestFronts.Num() != Capsules)
	{
		return false;
	}
	// (the hem's band: what lies up to BandCm over the lowest particle of its column, a rib band and the row over it; the cloth above follows less and less, up to ReachCm over the band: a
	// ride of 6 cm slopes by less than 0.3 there. A column is about ColumnCm wide and the lacks are evened over three of them to either side: a thigh's width, which is what makes the hem one
	// line and not a tag over the thigh. The trunk's axis: the middle of what lies within LowCm of its lowest particle. A particle that may swing less than FreeCm takes less)
	constexpr float BandCm = 10.f, ReachCm = 22.f, ColumnCm = 5.f, LowCm = 10.f, FreeCm = 1.f;
	constexpr int32 FewestColumns = 12, MostColumns = 48;
	auto OfTrunk = [&Trunk](int32 P) { return Trunk.First[P] != Trunk.First[P + 1]; };
	float Low = MAX_flt;
	for (int32 P = 0; P < Num; ++P)
	{
		Low = OfTrunk(P) ? FMath::Min(Low, Rest[P].Z) : Low;
	}
	FVector2f Middle = FVector2f::ZeroVector;
	int32 Lowest = 0;
	for (int32 P = 0; P < Num; ++P)
	{
		if (OfTrunk(P) && Rest[P].Z < Low + LowCm)
		{
			Middle += FVector2f(Rest[P].X, Rest[P].Y);
			++Lowest;
		}
	}
	if (Lowest < FewestColumns)
	{
		return false;
	}
	Middle /= float(Lowest);
	float Round = 0.f;
	for (int32 P = 0; P < Num; ++P)
	{
		Round += OfTrunk(P) && Rest[P].Z < Low + LowCm ? (FVector2f(Rest[P].X, Rest[P].Y) - Middle).Size() : 0.f;
	}
	const int32 Columns = FMath::Clamp(FMath::RoundToInt32(2.f * UE_PI * Round / (float(Lowest) * ColumnCm)), FewestColumns, MostColumns);
	TArray<float> Hem;
	Hem.Init(MAX_flt, Columns);
	TArray<FHemRide::FFollower> All;
	All.Reserve(Num);
	for (int32 P = 0; P < Num; ++P)
	{
		if (!OfTrunk(P))
		{
			continue;
		}
		const float Turn = (FMath::Atan2(Rest[P].Y - Middle.Y, Rest[P].X - Middle.X) + UE_PI) / (2.f * UE_PI) * float(Columns);
		const int32 Whole = FMath::FloorToInt32(Turn);
		FHemRide::FFollower& Each = All.AddDefaulted_GetRef();
		Each.Particle = P;
		Each.Column = ((Whole % Columns) + Columns) % Columns;
		Each.Next = (Each.Column + 1) % Columns;
		Each.ShareNext = FMath::Clamp(Turn - float(Whole), 0.f, 1.f);
		Hem[Each.Column] = FMath::Min(Hem[Each.Column], Rest[P].Z);
		Hem[Each.Next] = FMath::Min(Hem[Each.Next], Rest[P].Z);
	}
	// (a column without a particle, an open front: as its neighbours)
	for (int32 Pass = 0; Pass < Columns; ++Pass)
	{
		const TArray<float> Was = Hem;
		bool bEmpty = false;
		for (int32 C = 0; C < Columns; ++C)
		{
			if (Was[C] == MAX_flt)
			{
				Hem[C] = FMath::Min(Was[(C + Columns - 1) % Columns], Was[(C + 1) % Columns]);
				bEmpty |= Hem[C] == MAX_flt;
			}
		}
		if (!bEmpty)
		{
			break;
		}
	}
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		for (const FHemRide::FFollower& Each : All)
		{
			const float OverHem = Rest[Each.Particle].Z - FMath::Lerp(Hem[Each.Column], Hem[Each.Next], Each.ShareNext);
			if ((OverHem < BandCm) != (Pass == 0))
			{
				continue;
			}
			const float Takes = (1.f - MwhHemRide::Smooth(BandCm, BandCm + ReachCm, OverHem)) * FMath::Clamp(Trunk.Free[Each.Particle] / FreeCm, 0.f, 1.f);
			if (Pass == 0 || Takes > 1.e-3f)
			{
				Out.Followers.Add(Each);
				Out.Followers.Last().Takes = Takes;
			}
		}
		Out.NumBand = Pass == 0 ? Out.Followers.Num() : Out.NumBand;
	}
	if (Out.NumBand == 0)
	{
		Out = FHemRide();
		return false;
	}
	Out.NumColumns = Columns;
	Out.NumParticles = Num;
	Out.ClearCm = ClearCm;
	Out.RestLack.SetNumZeroed(Capsules * Out.NumBand);
	for (int32 C = 0; C < Capsules; ++C)
	{
		MwhHemRide::FLeg Leg;
		if (!MwhHemRide::MakeLeg(RestEnds[2 * C], RestEnds[2 * C + 1], RestFronts[C], Leg))
		{
			continue;
		}
		for (int32 Index = 0; Index < Out.NumBand; ++Index)
		{
			float Counts = 0.f;
			Out.RestLack[C * Out.NumBand + Index] = MwhHemRide::Lack(Leg, Rest[Out.Followers[Index].Particle], ClearCm, Counts);
		}
	}
	return true;
}

int32 MwhClothLayers::RideOverThighs(const FHemRide& Ride, TConstArrayView<FVector4f> Ends, TConstArrayView<FVector3f> Fronts, TArrayView<FVector3f> At, float& OutMostCm)
{
	const int32 Capsules = Ends.Num() / 2, Columns = Ride.NumColumns, Band = Ride.NumBand;
	if (At.Num() != Ride.NumParticles || Capsules == 0 || Fronts.Num() != Capsules || Columns < 3 || Band == 0 || Ride.RestLack.Num() != Capsules * Band)
	{
		return 0;
	}
	constexpr int32 EvenPasses = 3;
	TArray<FVector3f, TInlineAllocator<48>> Lift;
	TArray<float, TInlineAllocator<48>> Need, Evened;
	for (int32 C = 0; C < Capsules; ++C)
	{
		MwhHemRide::FLeg Leg;
		if (!MwhHemRide::MakeLeg(Ends[2 * C], Ends[2 * C + 1], Fronts[C], Leg))
		{
			continue;
		}
		Need.Init(0.f, Columns);
		bool bLacks = false;
		for (int32 Index = 0; Index < Band; ++Index)
		{
			const FHemRide::FFollower& Each = Ride.Followers[Index];
			float Counts = 0.f;
			const float Now = MwhHemRide::Lack(Leg, At[Each.Particle], Ride.ClearCm, Counts);
			const float Lacks = FMath::Min(Now - Ride.RestLack[C * Band + Index], MwhHemRide::MostCm) * Counts;
			if (Lacks > 0.f)
			{
				Need[Each.Column] = FMath::Max(Need[Each.Column], Lacks);
				Need[Each.Next] = FMath::Max(Need[Each.Next], Lacks);
				bLacks = true;
			}
		}
		if (!bLacks)
		{
			continue;
		}
		// (evened along the ring: a column that lacks takes its neighbours' mean at least, whole from 1 cm of its own lack on and less under it, so that nothing steps where a column begins to lack;
		// then all of them the mean with their neighbours, EvenPasses times)
		Evened = Need;
		for (int32 K = 0; K < Columns; ++K)
		{
			if (Need[K] > 0.f)
			{
				Evened[K] = FMath::Max(Need[K], FMath::Min(Need[K], 1.f) * 0.5f * (Need[(K + Columns - 1) % Columns] + Need[(K + 1) % Columns]));
			}
		}
		for (int32 Pass = 0; Pass < EvenPasses; ++Pass)
		{
			Need = Evened;
			for (int32 K = 0; K < Columns; ++K)
			{
				Evened[K] = 0.25f * Need[(K + Columns - 1) % Columns] + 0.5f * Need[K] + 0.25f * Need[(K + 1) % Columns];
			}
		}
		if (Lift.IsEmpty())
		{
			Lift.Init(FVector3f::ZeroVector, Columns);
		}
		for (int32 K = 0; K < Columns; ++K)
		{
			Lift[K] += Leg.Over * Evened[K];
		}
	}
	if (Lift.IsEmpty())
	{
		return 0;
	}
	int32 Moved = 0;
	for (const FHemRide::FFollower& Each : Ride.Followers)
	{
		const FVector3f Move = FMath::Lerp(Lift[Each.Column], Lift[Each.Next], Each.ShareNext) * Each.Takes;
		const float Size = Move.Size();
		if (Size > 1.e-3f)
		{
			At[Each.Particle] += Move;
			OutMostCm = FMath::Max(OutMostCm, Size);
			++Moved;
		}
	}
	return Moved;
}

bool MwhClothLayers::HasLegs(const FSheet& Sheet, TConstArrayView<FVector3f> Rest, TConstArrayView<FVector4f> Legs)
{
	if (Legs.Num() < 4 || Rest.Num() != Sheet.Piece.Num())
	{
		return false;
	}
	for (int32 Step = -3; Step <= 3; ++Step)
	{
		const float Along = 0.25f * float(Step);
		const FVector From(FMath::Lerp(FVector3f(Legs[0]), FVector3f(Legs[1]), Along)), To(FMath::Lerp(FVector3f(Legs[2]), FVector3f(Legs[3]), Along));
		for (const FIntVector3& T : Sheet.Triangles)
		{
			FVector Where, Normal;
			if (FMath::SegmentTriangleIntersection(From, To, FVector(Rest[T.X]), FVector(Rest[T.Y]), FVector(Rest[T.Z]), Where, Normal))
			{
				return true;
			}
		}
	}
	return false;
}

int32 MwhClothLayers::LiftOverLegs(const FSheet& Sheet, TConstArrayView<FVector4f> Ends, const FVector3f& Up, const FLegLift& How, TArrayView<FVector3f> At, float& OutMostCm)
{
	const int32 Num = At.Num();
	if (Num != Sheet.Piece.Num() || Num != Sheet.Free.Num() || How.SoftCm <= 0.f)
	{
		return 0;
	}
	// (a leg that hangs has no upper side: from 12 degrees off the upright on, whole from 27; a particle counts from the knee on, whole 6 cm beyond it; its cloth's limit: whole from 5 cm on)
	constexpr float RaisedFrom = 0.2f, RaisedTo = 0.45f, BeyondCm = 6.f, FreeCm = 5.f;
	auto Smooth = [](float From, float To, float X)
	{
		const float T = FMath::Clamp((X - From) / FMath::Max(To - From, 1.e-6f), 0.f, 1.f);
		return T * T * (3.f - 2.f * T);
	};
	const float Roof = FMath::Sqrt(1.f + How.Slope * How.Slope);
	int32 Moved = 0;
	for (int32 C = 0; 2 * C + 1 < Ends.Num(); ++C)
	{
		const FVector3f Knee(Ends[2 * C]);
		FVector3f Along = FVector3f(Ends[2 * C + 1]) - Knee;
		const float Length = Along.Size();
		if (Length < 1.f)
		{
			continue;
		}
		Along /= Length;
		FVector3f Over = Up - Along * (Up | Along);
		const float Level = Over.Size();
		const float Raised = Smooth(RaisedFrom, RaisedTo, Level);
		if (Raised <= 0.f)
		{
			continue;
		}
		Over /= Level;
		const FVector3f Side = FVector3f::CrossProduct(Along, Over);
		const FVector3f Flat = (Along - Up * (Along | Up)).GetSafeNormal();
		const FVector3f Way = Over + Along * How.Along;
		for (int32 P = 0; P < Num; ++P)
		{
			if (Sheet.Free[P] <= StaysBelowCm || Sheet.First[P] == Sheet.First[P + 1])
			{
				continue;
			}
			const FVector3f Rel = At[P] - Knee;
			const float Beyond = Rel | Flat;
			if (Beyond <= 0.f)
			{
				continue;
			}
			const float A = Rel | Along;
			const float R = FMath::Lerp(Ends[2 * C].W, Ends[2 * C + 1].W, FMath::Clamp(A / Length, 0.f, 1.f)) + How.ClearCm;
			if (A >= Length + 2.f * R)
			{
				continue;
			}
			const float L = FMath::Abs(Rel | Side);
			const float Tent = L * Roof <= R * How.Slope ? FMath::Sqrt(FMath::Max(R * R - L * L, 0.f)) : R * Roof - L * How.Slope;
			// (how far over the tent it is: the largest of nothing and what it lacks, rounded over SoftCm to either side)
			const float X = (Rel | Over) - Tent;
			if (X >= How.SoftCm)
			{
				continue;
			}
			const float Lacks = X <= -How.SoftCm ? -X : FMath::Square(How.SoftCm - X) / (4.f * How.SoftCm);
			const float Lift = FMath::Min(Lacks, How.MostCm) * Raised * Smooth(0.f, BeyondCm, Beyond) * (1.f - Smooth(Length, Length + 2.f * R, A)) * FMath::Min(Sheet.Free[P] / FreeCm, 1.f);
			if (Lift > 1.e-3f)
			{
				At[P] += Way * Lift;
				OutMostCm = FMath::Max(OutMostCm, Lift);
				++Moved;
			}
		}
	}
	return Moved;
}

int32 MwhClothLayers::PushOffFeet(const FSheet& Sheet, TConstArrayView<FVector4f> Ends, TConstArrayView<int32> LegOf, TConstArrayView<uint8> Side, TArrayView<FVector3f> At, float& OutMostCm)
{
	const int32 Num = At.Num();
	if (Num != Sheet.Piece.Num() || Num != Sheet.Free.Num() || Num != Sheet.Rim.Num() || Num != Side.Num() || 2 * LegOf.Num() != Ends.Num())
	{
		return 0;
	}
	// (the cloth lies ClearCm over a round; a round whose middle is WrongCm outside the cloth is left, the push fades out from half of that; a particle goes MostCm at the most and takes no more
	// than MostShare of its triangle's way; twice: what the first pass tilted into a neighbouring round)
	constexpr float ClearCm = 0.6f, WrongCm = 5.f, MostCm = 8.f, MostShare = 1.5f;
	constexpr int32 Passes = 2;
	// (how far off a round's middle a triangle is moved at all: beside it by less than its radius, before it by less than that or behind it by less than WrongCm)
	auto ReachOf = [=](float Radius) { return FMath::Sqrt(Radius * Radius + FMath::Square(FMath::Max(Radius, WrongCm))); };
	struct FNear
	{
		int32 Triangle = 0;
		FVector3f Middle = FVector3f::ZeroVector, Outwards = FVector3f::ZeroVector;
		float Radius = 0.f;
	};
	TArray<FNear, TInlineAllocator<256>> Close;
	auto Smooth = [](float From, float To, float X)
	{
		const float T = FMath::Clamp((X - From) / FMath::Max(To - From, 1.e-6f), 0.f, 1.f);
		return T * T * (3.f - 2.f * T);
	};
	// (the point of a triangle nearest to S as its corners' shares; true: within the face. Ericson, Real-Time Collision Detection 5.1.5)
	auto Nearest = [](const FVector3f& S, const FVector3f& A, const FVector3f& B, const FVector3f& C, FVector3f& W)
	{
		const FVector3f AB = B - A, AC = C - A, AP = S - A;
		const float D1 = AB | AP, D2 = AC | AP;
		if (D1 <= 0.f && D2 <= 0.f)
		{
			W = FVector3f(1.f, 0.f, 0.f);
			return false;
		}
		const FVector3f BP = S - B;
		const float D3 = AB | BP, D4 = AC | BP;
		if (D3 >= 0.f && D4 <= D3)
		{
			W = FVector3f(0.f, 1.f, 0.f);
			return false;
		}
		const float VC = D1 * D4 - D3 * D2;
		if (VC <= 0.f && D1 >= 0.f && D3 <= 0.f)
		{
			const float V = D1 / FMath::Max(D1 - D3, 1.e-12f);
			W = FVector3f(1.f - V, V, 0.f);
			return false;
		}
		const FVector3f CP = S - C;
		const float D5 = AB | CP, D6 = AC | CP;
		if (D6 >= 0.f && D5 <= D6)
		{
			W = FVector3f(0.f, 0.f, 1.f);
			return false;
		}
		const float VB = D5 * D2 - D1 * D6;
		if (VB <= 0.f && D2 >= 0.f && D6 <= 0.f)
		{
			const float V = D2 / FMath::Max(D2 - D6, 1.e-12f);
			W = FVector3f(1.f - V, 0.f, V);
			return false;
		}
		const float VA = D3 * D6 - D5 * D4;
		if (VA <= 0.f && D4 - D3 >= 0.f && D5 - D6 >= 0.f)
		{
			const float V = (D4 - D3) / FMath::Max((D4 - D3) + (D5 - D6), 1.e-12f);
			W = FVector3f(0.f, 1.f - V, V);
			return false;
		}
		const float Sum = VA + VB + VC;
		if (FMath::Abs(Sum) < 1.e-12f)
		{
			W = FVector3f(1.f, 0.f, 0.f);
			return false;
		}
		W = FVector3f(VA / Sum, VB / Sum, VC / Sum);
		return true;
	};
	TArray<FVector3f> Need;
	TArray<float> Size;
	TBitArray<> Went(false, Num);
	for (int32 Pass = 0; Pass < Passes; ++Pass)
	{
		Need.Init(FVector3f::ZeroVector, Num);
		Size.Init(0.f, Num);
		bool bAny = false;
		int32 CloseTo = INDEX_NONE;
		for (int32 C = 0; C < LegOf.Num(); ++C)
		{
			if (LegOf[C] == INDEX_NONE)
			{
				continue;
			}
			if (LegOf[C] != CloseTo)
			{
				// (a leg's capsules follow one another: the triangles of its cloth that any of them can reach, once for all of them)
				CloseTo = LegOf[C];
				Close.Reset();
				FBox3f Feet(ForceInit);
				for (int32 Other = C; Other < LegOf.Num() && LegOf[Other] == CloseTo; ++Other)
				{
					for (int32 End = 2 * Other; End < 2 * Other + 2; ++End)
					{
						Feet += FBox3f::BuildAABB(FVector3f(Ends[End]), FVector3f(ReachOf(Ends[End].W + ClearCm)));
					}
				}
				for (int32 Triangle = 0; Triangle < Sheet.Triangles.Num(); ++Triangle)
				{
					const FIntVector3& T = Sheet.Triangles[Triangle];
					if (Side[T.X] != CloseTo || Side[T.Y] != CloseTo || Side[T.Z] != CloseTo || !(Sheet.Free[T.X] > StaysBelowCm || Sheet.Free[T.Y] > StaysBelowCm || Sheet.Free[T.Z] > StaysBelowCm))
					{
						continue;
					}
					const FVector3f P0 = At[T.X], P1 = At[T.Y], P2 = At[T.Z];
					const FVector3f Low = P0.ComponentMin(P1).ComponentMin(P2), High = P0.ComponentMax(P1).ComponentMax(P2);
					if (High.X < Feet.Min.X || High.Y < Feet.Min.Y || High.Z < Feet.Min.Z || Low.X > Feet.Max.X || Low.Y > Feet.Max.Y || Low.Z > Feet.Max.Z)
					{
						continue;
					}
					FNear One;
					One.Triangle = Triangle;
					One.Outwards = FVector3f::CrossProduct(P1 - P0, P2 - P0);
					if (!One.Outwards.Normalize())
					{
						continue;
					}
					One.Middle = (P0 + P1 + P2) / 3.f;
					One.Radius = FMath::Sqrt(FMath::Max3(FVector3f::DistSquared(P0, One.Middle), FVector3f::DistSquared(P1, One.Middle), FVector3f::DistSquared(P2, One.Middle)));
					Close.Add(One);
				}
			}
			const FVector3f From(Ends[2 * C]), To(Ends[2 * C + 1]);
			const float FromR = Ends[2 * C].W, ToR = Ends[2 * C + 1].W, Length = FVector3f::Dist(From, To);
			const int32 Steps = FMath::Max(1, FMath::CeilToInt32(Length / FMath::Max(0.75f * FMath::Min(FromR, ToR), 1.f)));
			for (const FNear& One : Close)
			{
				const FIntVector3& T = Sheet.Triangles[One.Triangle];
				const FVector3f P0 = At[T.X], P1 = At[T.Y], P2 = At[T.Z], Outwards = One.Outwards;
				const bool bFree[3] = { Sheet.Free[T.X] > StaysBelowCm, Sheet.Free[T.Y] > StaysBelowCm, Sheet.Free[T.Z] > StaysBelowCm };
				const bool bRim = (Sheet.Rim[T.X] ? 1 : 0) + (Sheet.Rim[T.Y] ? 1 : 0) + (Sheet.Rim[T.Z] ? 1 : 0) >= 2;
				for (int32 Step = 0; Step <= Steps; ++Step)
				{
					const float Share = float(Step) / float(Steps);
					const FVector3f S = FMath::Lerp(From, To, Share);
					const float R = FMath::Lerp(FromR, ToR, Share) + ClearCm;
					if (FVector3f::DistSquared(One.Middle, S) >= FMath::Square(One.Radius + ReachOf(R)))
					{
						continue;
					}
					FVector3f W;
					const bool bInside = Nearest(S, P0, P1, P2, W);
					const FVector3f Off = P0 * W.X + P1 * W.Y + P2 * W.Z - S;
					const float Dist = Off.Size(), Out = Off | Outwards;
					FVector3f Move;
					if (bRim && !bInside)
					{
						// (beyond an open edge the cloth has no outer side: away from the round)
						if (Dist >= R || Dist <= 1.e-3f)
						{
							continue;
						}
						Move = Off * ((R - Dist) / Dist);
					}
					else
					{
						const float Beside2 = FMath::Max(Dist * Dist - Out * Out, 0.f);
						if (Beside2 >= R * R || Out <= -WrongCm)
						{
							continue;
						}
						const float Lacks = (FMath::Sqrt(R * R - Beside2) - Out) * (1.f - Smooth(0.5f * WrongCm, WrongCm, -Out));
						if (Lacks <= 0.f)
						{
							continue;
						}
						Move = Outwards * Lacks;
					}
					const float Squares = FMath::Max(W.X * W.X + W.Y * W.Y + W.Z * W.Z, 1.e-6f);
					const int32 Corner[3] = { T.X, T.Y, T.Z };
					const float Shares[3] = { W.X, W.Y, W.Z };
					for (int32 Q = 0; Q < 3; ++Q)
					{
						const int32 P = Corner[Q];
						const FVector3f Mine = Move * FMath::Min(Shares[Q] / Squares, MostShare);
						const float Far = Mine.Size();
						if (bFree[Q] && Far > Size[P])
						{
							Size[P] = Far;
							Need[P] = Mine;
							bAny = true;
						}
					}
				}
			}
		}
		if (!bAny)
		{
			break;
		}
		for (int32 P = 0; P < Num; ++P)
		{
			if (Size[P] > 1.e-3f)
			{
				const float Far = FMath::Min(Size[P], MostCm);
				At[P] += Need[P] * (Far / Size[P]);
				OutMostCm = FMath::Max(OutMostCm, Far);
				Went[P] = true;
			}
		}
	}
	return Went.CountSetBits();
}
