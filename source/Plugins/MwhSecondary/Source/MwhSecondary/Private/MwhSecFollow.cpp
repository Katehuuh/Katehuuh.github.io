#include "MwhSecFollow.h"

#include "MwhSecFleshAsset.h"
#include "MwhSecMeshAccess.h"

namespace MwhSec
{
	void FFollowBinding::Build(TConstArrayView<FVector3f> Points, const UMwhSecFleshAsset& Asset, const FMeshRead& Body, float FullGap, float NoGap)
	{
		Offsets.Reset(Points.Num() + 1);
		Handles.Reset();
		Weights.Reset();
		NormalShares.Reset();
		Normals.Reset(Points.Num());
		NumFollowing = 0;
		// (the field the handles are drawn with now: mwh.Sec.Field)
		const FMwhSecFleshFieldView Field = Asset.GetField();
		NoGap = FMath::Max(NoGap, 0.1f);
		FullGap = FMath::Clamp(FullGap, 0.f, NoGap - 0.01f);

		// the body's moved vertices in a grid of cells as wide as the reach
		const int32 NumMoved = Field.InfluenceOffsets.Num() == Field.Vertices.Num() + 1 ? Field.Vertices.Num() : 0;
		const float Cell = NoGap;
		auto CellOf = [Cell](const FVector3f& P) { return FIntVector(FMath::FloorToInt32(P.X / Cell), FMath::FloorToInt32(P.Y / Cell), FMath::FloorToInt32(P.Z / Cell)); };
		TMap<FIntVector, TArray<int32, TInlineAllocator<16>>> Grid;
		TArray<FVector3f> MovedPositions;
		MovedPositions.SetNumUninitialized(NumMoved);
		for (int32 Moved = 0; Moved < NumMoved; ++Moved)
		{
			const int32 Vertex = Field.Vertices[Moved];
			if (Vertex >= 0 && Vertex < Body.NumVertices())
			{
				MovedPositions[Moved] = Body.Position(Vertex);
				Grid.FindOrAdd(CellOf(MovedPositions[Moved])).Add(Moved);
			}
		}
		for (const FVector3f& Point : Points)
		{
			Offsets.Add(Handles.Num());
			Normals.Add(FVector3f::ZeroVector);
			int32 Best = INDEX_NONE;
			float BestDistance = NoGap * NoGap;
			const FIntVector Centre = CellOf(Point);
			for (int32 X = -1; X <= 1; ++X)
			{
				for (int32 Y = -1; Y <= 1; ++Y)
				{
					for (int32 Z = -1; Z <= 1; ++Z)
					{
						if (const TArray<int32, TInlineAllocator<16>>* Items = Grid.Find(Centre + FIntVector(X, Y, Z)))
						{
							for (const int32 Moved : *Items)
							{
								const float Distance = FVector3f::DistSquared(MovedPositions[Moved], Point);
								if (Distance < BestDistance)
								{
									BestDistance = Distance;
									Best = Moved;
								}
							}
						}
					}
				}
			}
			if (Best == INDEX_NONE)
			{
				continue;
			}
			const float T = FMath::Clamp((FMath::Sqrt(BestDistance) - FullGap) / (NoGap - FullGap), 0.f, 1.f);
			const float Fade = 1.f - T * T * (3.f - 2.f * T);
			bool bAny = false;
			Normals.Last() = Body.Normal(Field.Vertices[Field.VertexWeld.IsValidIndex(Best) ? Field.VertexWeld[Best] : Best]);
			for (int32 Influence = Field.InfluenceOffsets[Best]; Influence < Field.InfluenceOffsets[Best + 1]; ++Influence)
			{
				const float Weight = Field.InfluenceWeights[Influence] * Fade;
				if (Weight > 1.e-3f)
				{
					Handles.Add(Field.InfluenceHandles[Influence]);
					Weights.Add(Weight);
					NormalShares.Add(Field.NormalShare(Influence));
					bAny = true;
				}
			}
			NumFollowing += bAny ? 1 : 0;
		}
		Offsets.Add(Handles.Num());
	}

	void FFollowBinding::Evaluate(TConstArrayView<FVector3f> HandleDisplacements, TArray<FVector3f>& OutOffsets) const
	{
		const int32 Num = NumPoints();
		OutOffsets.SetNumUninitialized(Num, EAllowShrinking::No);
		for (int32 Point = 0; Point < Num; ++Point)
		{
			FVector3f Sum = FVector3f::ZeroVector;
			for (int32 Influence = Offsets[Point]; Influence < Offsets[Point + 1]; ++Influence)
			{
				if (HandleDisplacements.IsValidIndex(Handles[Influence]))
				{
					// (the split field: the part along the body vertex's rest normal by the normal share only)
					const FVector3f Displacement = HandleDisplacements[Handles[Influence]];
					const float Left = NormalShares.IsValidIndex(Influence) && Normals.IsValidIndex(Point) ? 1.f - NormalShares[Influence] : 0.f;
					Sum += (Left > 0.f ? Displacement - Normals[Point] * (Left * FVector3f::DotProduct(Normals[Point], Displacement)) : Displacement) * Weights[Influence];
				}
			}
			OutOffsets[Point] = Sum;
		}
	}
}
