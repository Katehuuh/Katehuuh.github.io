#pragma once

#include "CoreMinimal.h"

/**
 * Points sorted by the cells of a flat grid over their box, each cell's side by side. For the frame in which a body, a garment or a hairstyle arrives:
 * "which points lie about this place" is asked thousands of times in it, of up to 50000 points.
 */
class FMwhPointCells
{
public:
	FMwhPointCells(TConstArrayView<FVector3f> Points, float InCellSize)
		: CellSize(InCellSize)
	{
		if (Points.IsEmpty())
		{
			return;
		}
		const FBox3f Box(Points.GetData(), Points.Num());
		Low = Box.Min;
		const FVector3f Extent = Box.GetSize();
		// (a box out of all proportion gets larger cells, which find the same)
		while (double(Extent.X / CellSize + 1.f) * double(Extent.Y / CellSize + 1.f) * double(Extent.Z / CellSize + 1.f) > double(1 << 18))
		{
			CellSize *= 2.f;
		}
		Size = CellOf(Box.Max) + FIntVector(1, 1, 1);
		Starts.SetNumZeroed(Size.X * Size.Y * Size.Z + 1);
		TArray<int32> Homes;
		Homes.SetNumUninitialized(Points.Num());
		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			const FIntVector Cell = CellOf(Points[Index]);
			Homes[Index] = IndexOf(FMath::Clamp(Cell.X, 0, Size.X - 1), FMath::Clamp(Cell.Y, 0, Size.Y - 1), FMath::Clamp(Cell.Z, 0, Size.Z - 1));
			++Starts[Homes[Index] + 1];
		}
		for (int32 Cell = 1; Cell < Starts.Num(); ++Cell)
		{
			Starts[Cell] += Starts[Cell - 1];
		}
		TArray<int32> Next = Starts;
		Order.SetNumUninitialized(Points.Num());
		Places.SetNumUninitialized(Points.Num());
		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			const int32 At = Next[Homes[Index]]++;
			Order[At] = Index;
			Places[At] = Points[Index];
		}
	}

	/** Do(index, point) for the points in the cells a box touches: all that lie in it, and some beside it */
	template <typename FunctionType>
	void ForEachAbout(const FBox3f& Box, FunctionType Do) const
	{
		if (Places.IsEmpty())
		{
			return;
		}
		const FIntVector From = CellOf(Box.Min), To = CellOf(Box.Max);
		for (int32 Z = FMath::Max(From.Z, 0); Z <= FMath::Min(To.Z, Size.Z - 1); ++Z)
		{
			for (int32 Y = FMath::Max(From.Y, 0); Y <= FMath::Min(To.Y, Size.Y - 1); ++Y)
			{
				// (the cells of a row lie side by side, and so do their points)
				const int32 First = FMath::Max(From.X, 0), Last = FMath::Min(To.X, Size.X - 1);
				for (int32 At = First <= Last ? Starts[IndexOf(First, Y, Z)] : 0; First <= Last && At < Starts[IndexOf(Last, Y, Z) + 1]; ++At)
				{
					Do(Order[At], Places[At]);
				}
			}
		}
	}

	/** Whether a place lies within Distance of one of the points */
	bool IsNear(const FVector3f& Place, float Distance) const
	{
		if (Places.IsEmpty())
		{
			return false;
		}
		// (a hair's breadth more for the cells, so that rounding leaves no point out)
		const float Far = Distance + 0.001f;
		const FIntVector From = CellOf(Place - FVector3f(Far)), To = CellOf(Place + FVector3f(Far));
		const FVector3f Off = Place - Low;
		const auto Beside = [this](float Along, int32 Cell)
		{
			return FMath::Square(FMath::Max3(float(Cell) * CellSize - Along, Along - float(Cell + 1) * CellSize, 0.f));
		};
		for (int32 Z = FMath::Max(From.Z, 0); Z <= FMath::Min(To.Z, Size.Z - 1); ++Z)
		{
			const float OffZ = Beside(Off.Z, Z);
			for (int32 Y = FMath::Max(From.Y, 0); Y <= FMath::Min(To.Y, Size.Y - 1); ++Y)
			{
				const float OffYZ = OffZ + Beside(Off.Y, Y);
				for (int32 X = FMath::Max(From.X, 0); X <= FMath::Min(To.X, Size.X - 1); ++X)
				{
					const int32 Cell = IndexOf(X, Y, Z), End = Starts[Cell + 1];
					if (Starts[Cell] == End || OffYZ + Beside(Off.X, X) > Far * Far)
					{
						continue;
					}
					for (int32 At = Starts[Cell]; At < End; ++At)
					{
						if (FVector3f::DistSquared(Places[At], Place) < Distance * Distance)
						{
							return true;
						}
					}
				}
			}
		}
		return false;
	}

private:
	FIntVector CellOf(const FVector3f& Point) const
	{
		const FVector3f At = (Point - Low) / CellSize;
		return FIntVector(FMath::FloorToInt32(At.X), FMath::FloorToInt32(At.Y), FMath::FloorToInt32(At.Z));
	}
	int32 IndexOf(int32 X, int32 Y, int32 Z) const { return (Z * Size.Y + Y) * Size.X + X; }

	FVector3f Low = FVector3f::ZeroVector;
	float CellSize = 1.f;
	FIntVector Size = FIntVector::ZeroValue;
	/** per cell its first point in Places (one more at the end) */
	TArray<int32> Starts;
	/** the points by cell, and which one each is */
	TArray<FVector3f> Places;
	TArray<int32> Order;
};