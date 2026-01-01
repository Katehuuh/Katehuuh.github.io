#include "MwhSecFleshBinding.h"

#include "Algo/BinarySearch.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/SkinnedAsset.h"
#include "MwhPointCells.h"
#include "MwhSecContact.h"
#include "MwhSecFleshAsset.h"
#include "MwhSecMeshAccess.h"

namespace
{
	/**
	 * A capsule fitted to the vertices a limb segment's bones hold: its axis runs from the bone to the end bone, moved
	 * sideways to the vertices' middle; its radius at each end is a line through the vertices' distances from that axis.
	 */
	FMwhSecRestCapsule FitAlong(const FMwhSecCollider& Collider, const MwhSec::FMeshRead& Mesh, int32 BoneSlot, TArray<FVector3f>& OutFitted)
	{
		FMwhSecRestCapsule Out;
		const int32 Bone = Mesh.FindBone(Collider.Bone), EndBone = Mesh.FindBone(Collider.EndBone);
		if (Bone == INDEX_NONE || EndBone == INDEX_NONE || Collider.SampleVertices.Num() < 4)
		{
			return Out;
		}
		const FVector3f From = Mesh.RefPosition(Bone), To = Mesh.RefPosition(EndBone);
		FVector3f A = FMath::Lerp(From, To, Collider.Start), B = FMath::Lerp(From, To, Collider.End);
		const FVector3f Axis = B - A;
		const float Length2 = Axis.SizeSquared();
		if (Length2 < 1.e-4f)
		{
			return Out;
		}
		// the vertices beside the axis (not past its ends): their middle moves the axis into the limb's centre
		TArray<TPair<float, FVector3f>, TInlineAllocator<128>> Beside;
		FVector3f Middle = FVector3f::ZeroVector;
		for (const int32 Vertex : Collider.SampleVertices)
		{
			if (Vertex < 0 || Vertex >= Mesh.NumVertices())
			{
				continue;
			}
			const FVector3f P = Mesh.Position(Vertex);
			const float T = FVector3f::DotProduct(P - A, Axis) / Length2;
			if (T >= 0.f && T <= 1.f)
			{
				const FVector3f Radial = P - (A + Axis * T);
				Beside.Add({ T, Radial });
				Middle += Radial;
				OutFitted.Add(P);
			}
		}
		if (Beside.Num() < 4)
		{
			return Out;
		}
		Middle /= float(Beside.Num());
		A += Middle;
		B += Middle;
		// least squares line through (t, distance)
		double SumT = 0.0, SumD = 0.0, SumTT = 0.0, SumTD = 0.0;
		for (const TPair<float, FVector3f>& Item : Beside)
		{
			const double D = double((Item.Value - Middle).Size());
			SumT += Item.Key;
			SumD += D;
			SumTT += double(Item.Key) * Item.Key;
			SumTD += double(Item.Key) * D;
		}
		const double N = double(Beside.Num());
		const double Denominator = N * SumTT - SumT * SumT;
		const double Slope = FMath::Abs(Denominator) > 1.e-9 ? (N * SumTD - SumT * SumD) / Denominator : 0.0;
		const double Intercept = (SumD - Slope * SumT) / N;
		Out.BoneSlot = BoneSlot;
		Out.A = A;
		Out.B = B;
		Out.RadiusA = FMath::Max(float(Intercept) * Collider.RadiusScale, 0.2f);
		Out.RadiusB = FMath::Max(float(Intercept + Slope) * Collider.RadiusScale, 0.2f);
		return Out;
	}

	/**
	 * A capsule fitted to a slice of the trunk, the vertices between the bone and the end bone: seen along the line from
	 * one to the other the slice is wider than deep. The capsule lies in its widest direction, as long as the slice is
	 * wide; its radius is the half depth of the slice's middle half (not of its deepest point: a capsule is as deep at
	 * its ends as in its middle, a trunk is not).
	 */
	FMwhSecRestCapsule FitAcross(const FMwhSecCollider& Collider, const MwhSec::FMeshRead& Mesh, int32 BoneSlot, TArray<FVector3f>& OutFitted)
	{
		FMwhSecRestCapsule Out;
		const int32 Bone = Mesh.FindBone(Collider.Bone), EndBone = Mesh.FindBone(Collider.EndBone);
		if (Bone == INDEX_NONE || EndBone == INDEX_NONE)
		{
			return Out;
		}
		const FVector3f From = Mesh.RefPosition(Bone);
		FVector3f Up = Mesh.RefPosition(EndBone) - From;
		const float Length = Up.Size();
		if (Length < 1.e-2f)
		{
			return Out;
		}
		Up /= Length;
		FVector3f AxisX, AxisY;
		Up.FindBestAxisVectors(AxisX, AxisY);
		TArray<FVector2f, TInlineAllocator<256>> Flat;
		TArray<FVector3f, TInlineAllocator<256>> Facing;
		FVector2f Mean = FVector2f::ZeroVector;
		for (const int32 Vertex : Collider.SampleVertices)
		{
			if (Vertex < 0 || Vertex >= Mesh.NumVertices())
			{
				continue;
			}
			const FVector3f P = Mesh.Position(Vertex);
			const float T = FVector3f::DotProduct(P - From, Up) / Length;
			if (T >= Collider.Start && T <= Collider.End)
			{
				Flat.Add(FVector2f(FVector3f::DotProduct(P - From, AxisX), FVector3f::DotProduct(P - From, AxisY)));
				Mean += Flat.Last();
				OutFitted.Add(P);
				Facing.Add(Mesh.Normal(Vertex).GetSafeNormal());
			}
		}
		if (Flat.Num() < 8)
		{
			return Out;
		}
		Mean /= float(Flat.Num());
		// the widest direction: the main axis of the points' spread
		double Sxx = 0.0, Syy = 0.0, Sxy = 0.0;
		for (const FVector2f& P : Flat)
		{
			Sxx += double(P.X - Mean.X) * (P.X - Mean.X);
			Syy += double(P.Y - Mean.Y) * (P.Y - Mean.Y);
			Sxy += double(P.X - Mean.X) * (P.Y - Mean.Y);
		}
		const float Angle = 0.5f * float(FMath::Atan2(2.0 * Sxy, Sxx - Syy));
		FVector3f Wide = AxisX * FMath::Cos(Angle) + AxisY * FMath::Sin(Angle);
		// (one of its two senses, the same for every shape of the body: the capsule does not turn round when a slider moves)
		const float Largest = FMath::Abs(Wide.X) >= FMath::Abs(Wide.Y) && FMath::Abs(Wide.X) >= FMath::Abs(Wide.Z) ? Wide.X : (FMath::Abs(Wide.Y) >= FMath::Abs(Wide.Z) ? Wide.Y : Wide.Z);
		if (Largest < 0.f)
		{
			Wide = -Wide;
		}
		const FVector3f Deep = FVector3f::CrossProduct(Up, Wide);
		float WideLow = MAX_flt, WideHigh = -MAX_flt, DeepLow = MAX_flt, DeepHigh = -MAX_flt;
		for (const FVector3f& P : OutFitted)
		{
			const float W = FVector3f::DotProduct(P - From, Wide), D = FVector3f::DotProduct(P - From, Deep);
			WideLow = FMath::Min(WideLow, W);
			WideHigh = FMath::Max(WideHigh, W);
			DeepLow = FMath::Min(DeepLow, D);
			DeepHigh = FMath::Max(DeepHigh, D);
		}
		const float WideMiddle = 0.5f * (WideLow + WideHigh), HalfWide = 0.5f * (WideHigh - WideLow);
		// The slice's two faces where it is deep on both: in its middle half, the mean place of the surface that faces one
		// way and of the surface that faces the other. The capsule lies between them, so each of its flat sides is the
		// face's mean (what lies on a back lies on that, not on a line between the back's and the chest's farthest points).
		double FaceSum[2] = { 0.0, 0.0 };
		int32 FaceCount[2] = { 0, 0 };
		for (int32 Index = 0; Index < OutFitted.Num(); ++Index)
		{
			const float Faces = FVector3f::DotProduct(Facing[Index], Deep);
			if (FMath::Abs(FVector3f::DotProduct(OutFitted[Index] - From, Wide) - WideMiddle) < 0.5f * HalfWide && FMath::Abs(Faces) > 0.4f)
			{
				FaceSum[Faces > 0.f ? 1 : 0] += FVector3f::DotProduct(OutFitted[Index] - From, Deep);
				++FaceCount[Faces > 0.f ? 1 : 0];
			}
		}
		const bool bFaces = FaceCount[0] > 2 && FaceCount[1] > 2;
		const float DeepMiddle = bFaces ? 0.5f * float(FaceSum[0] / FaceCount[0] + FaceSum[1] / FaceCount[1]) : 0.5f * (DeepLow + DeepHigh);
		const float HalfDeep = bFaces ? 0.5f * FMath::Abs(float(FaceSum[1] / FaceCount[1] - FaceSum[0] / FaceCount[0])) : 0.5f * (DeepHigh - DeepLow);
		const float Radius = FMath::Max(FMath::Min(HalfDeep, HalfWide) * Collider.RadiusScale, 0.2f);
		float Height = Length * 0.5f * (Collider.Start + Collider.End);
		if (Collider.bLimitTop)
		{
			// (the trunk's last slice: its capsule is round where the trunk ends at the shoulders' line, so it is put
			// under the slice's highest vertex)
			float Top = -MAX_flt;
			for (const FVector3f& P : OutFitted)
			{
				Top = FMath::Max(Top, FVector3f::DotProduct(P - From, Up));
			}
			Height = FMath::Min(Height, Top - Radius);
		}
		const FVector3f Middle = From + Up * Height + Wide * WideMiddle + Deep * DeepMiddle;
		const float HalfLength = FMath::Max(HalfWide * Collider.RadiusScale - Radius, 0.f);
		Out.BoneSlot = BoneSlot;
		Out.A = Middle - Wide * HalfLength;
		Out.B = Middle + Wide * HalfLength;
		Out.RadiusA = Out.RadiusB = Radius;
		return Out;
	}

	/**
	 * A sphere fitted to a rounded part: as curved as the vertices are (the sphere nearest to them, by least squares), no
	 * larger than the collider allows, and placed under their foremost point along the way they face. A part that is
	 * nearly flat gets the largest sphere, which lies inside the trunk: every shape between gets one in between.
	 */
	FMwhSecRestCapsule FitBall(const FMwhSecCollider& Collider, const MwhSec::FMeshRead& Mesh, int32 BoneSlot, TArray<FVector3f>& OutFitted)
	{
		FMwhSecRestCapsule Out;
		FVector3f Facing = FVector3f::ZeroVector, Mean = FVector3f::ZeroVector;
		for (const int32 Vertex : Collider.SampleVertices)
		{
			if (Vertex >= 0 && Vertex < Mesh.NumVertices())
			{
				OutFitted.Add(Mesh.Position(Vertex));
				Mean += OutFitted.Last();
				Facing += Mesh.Normal(Vertex);
			}
		}
		if (Mesh.FindBone(Collider.Bone) == INDEX_NONE || OutFitted.Num() < 8 || !Facing.Normalize())
		{
			return Out;
		}
		Mean /= float(OutFitted.Num());
		// the sphere |p - c|^2 = r^2 nearest to the points: linear in c and k = r^2 - |c|^2 (p relative to the mean)
		double M[4][5] = {};
		for (const FVector3f& Point : OutFitted)
		{
			const FVector3d P(Point - Mean);
			const double Row[5] = { 2.0 * P.X, 2.0 * P.Y, 2.0 * P.Z, 1.0, P.SizeSquared() };
			for (int32 I = 0; I < 4; ++I)
			{
				for (int32 J = 0; J < 5; ++J)
				{
					M[I][J] += Row[I] * Row[J];
				}
			}
		}
		float Radius = Collider.MaxRadius;
		bool bSolved = true;
		for (int32 Column = 0; Column < 4 && bSolved; ++Column)
		{
			int32 Pivot = Column;
			for (int32 Row = Column + 1; Row < 4; ++Row)
			{
				Pivot = FMath::Abs(M[Row][Column]) > FMath::Abs(M[Pivot][Column]) ? Row : Pivot;
			}
			if (FMath::Abs(M[Pivot][Column]) < 1.e-9)
			{
				bSolved = false;
				break;
			}
			for (int32 J = 0; J < 5; ++J)
			{
				Swap(M[Column][J], M[Pivot][J]);
			}
			for (int32 Row = 0; Row < 4; ++Row)
			{
				if (Row != Column)
				{
					const double Factor = M[Row][Column] / M[Column][Column];
					for (int32 J = Column; J < 5; ++J)
					{
						M[Row][J] -= Factor * M[Column][J];
					}
				}
			}
		}
		if (bSolved)
		{
			const FVector3d Center(M[0][4] / M[0][0], M[1][4] / M[1][1], M[2][4] / M[2][2]);
			const double Square = M[3][4] / M[3][3] + Center.SizeSquared();
			// (a sphere whose centre lies in front of the points curves the other way: flat at best)
			if (Square > 0.0 && FVector3d::DotProduct(Center, FVector3d(Facing)) < 0.0)
			{
				Radius = FMath::Min(float(FMath::Sqrt(Square)), Collider.MaxRadius);
			}
		}
		Radius = FMath::Max(Radius * Collider.RadiusScale, 0.2f);
		float Foremost = -MAX_flt;
		for (const FVector3f& Point : OutFitted)
		{
			Foremost = FMath::Max(Foremost, FVector3f::DotProduct(Point - Mean, Facing));
		}
		// (under the foremost point, as far under the skin there as the scale puts every collider)
		Out.BoneSlot = BoneSlot;
		Out.A = Out.B = Mean + Facing * (Foremost - Radius / FMath::Max(Collider.RadiusScale, 0.1f));
		Out.RadiusA = Out.RadiusB = Radius;
		Out.Facing = Facing;
		return Out;
	}

	/**
	 * A capsule under a ridge of the body (the top of a shoulder): the vertices beside the line from the bone to the end
	 * bone, on the side the collider faces. Seen along the line they are an arc: each half of the line gets the circle
	 * nearest to its arc (least squares), put under the arc's crest; the capsule runs from one circle to the other.
	 */
	FMwhSecRestCapsule FitRidge(const FMwhSecCollider& Collider, const MwhSec::FMeshRead& Mesh, int32 BoneSlot, TArray<FVector3f>& OutFitted)
	{
		FMwhSecRestCapsule Out;
		const int32 Bone = Mesh.FindBone(Collider.Bone), EndBone = Mesh.FindBone(Collider.EndBone);
		if (Bone == INDEX_NONE || EndBone == INDEX_NONE)
		{
			return Out;
		}
		const FVector3f From = Mesh.RefPosition(Bone);
		FVector3f Along = Mesh.RefPosition(EndBone) - From;
		const float Length = Along.Size();
		if (Length < 1.e-2f)
		{
			return Out;
		}
		Along /= Length;
		FVector3f Up = Collider.Facing - Along * FVector3f::DotProduct(Collider.Facing, Along);
		if (!Up.Normalize())
		{
			return Out;
		}
		const FVector3f Side = FVector3f::CrossProduct(Along, Up);
		// the points beside the line: how far along it (t), how high over it (u), how far to its side (v), and how much
		// each is of the crest (its normal along the way the collider faces)
		struct FPoint
		{
			float T, U, V, Crest;
		};
		TArray<FPoint, TInlineAllocator<256>> Points;
		for (const int32 Vertex : Collider.SampleVertices)
		{
			if (Vertex < 0 || Vertex >= Mesh.NumVertices())
			{
				continue;
			}
			const FVector3f P = Mesh.Position(Vertex);
			const FVector3f Rel = P - From;
			const float T = FVector3f::DotProduct(Rel, Along) / Length, U = FVector3f::DotProduct(Rel, Up);
			// (the asset chose them on the mesh it was built from: on the body at hand some have left the range)
			if (T < Collider.Start - 0.15f || T > Collider.End + 0.15f || U <= 0.f)
			{
				continue;
			}
			Points.Add({ T, U, FVector3f::DotProduct(Rel, Side), FMath::Max(FVector3f::DotProduct(Mesh.Normal(Vertex).GetSafeNormal(), Up) - 0.8f, 0.f) + 0.01f });
			OutFitted.Add(P);
		}
		if (Points.Num() < 5)
		{
			return Out;
		}
		// the crest's height along the line: a straight line through the points, each weighed by how much of the crest it is
		double SumW = 0.0, SumT = 0.0, SumU = 0.0, SumTT = 0.0, SumTU = 0.0;
		for (const FPoint& Point : Points)
		{
			SumW += Point.Crest;
			SumT += double(Point.Crest) * Point.T;
			SumU += double(Point.Crest) * Point.U;
			SumTT += double(Point.Crest) * Point.T * Point.T;
			SumTU += double(Point.Crest) * Point.T * Point.U;
		}
		const double Spread = SumW * SumTT - SumT * SumT;
		const double Slope = Spread > 1.e-9 * SumW * SumW ? (SumW * SumTU - SumT * SumU) / Spread : 0.0;
		const double Level = (SumU - Slope * SumT) / SumW;
		// seen along the line, with the crest's height taken off, the points are an arc: the circle nearest to it,
		// (u - a)^2 + (v - b)^2 = r^2, linear in a, b and c = r^2 - a^2 - b^2
		double Sums[3][4] = {};
		float VLow = MAX_flt, VHigh = -MAX_flt;
		double MeanV = 0.0;
		for (const FPoint& Point : Points)
		{
			const double U = Point.U - (Level + Slope * Point.T), V = Point.V;
			const double Row[4] = { 2.0 * U, 2.0 * V, 1.0, U * U + V * V };
			for (int32 I = 0; I < 3; ++I)
			{
				for (int32 J = 0; J < 4; ++J)
				{
					Sums[I][J] += Row[I] * Row[J];
				}
			}
			VLow = FMath::Min(VLow, Point.V);
			VHigh = FMath::Max(VHigh, Point.V);
			MeanV += Point.V / double(Points.Num());
		}
		float Radius = Collider.MaxRadius, CenterV = float(MeanV);
		bool bSolved = true;
		for (int32 Column = 0; Column < 3 && bSolved; ++Column)
		{
			int32 Pivot = Column;
			for (int32 Row = Column + 1; Row < 3; ++Row)
			{
				Pivot = FMath::Abs(Sums[Row][Column]) > FMath::Abs(Sums[Pivot][Column]) ? Row : Pivot;
			}
			if (FMath::Abs(Sums[Pivot][Column]) < 1.e-9)
			{
				bSolved = false;
				break;
			}
			for (int32 J = 0; J < 4; ++J)
			{
				Swap(Sums[Column][J], Sums[Pivot][J]);
			}
			for (int32 Row = 0; Row < 3; ++Row)
			{
				if (Row != Column)
				{
					const double Factor = Sums[Row][Column] / Sums[Column][Column];
					for (int32 J = Column; J < 4; ++J)
					{
						Sums[Row][J] -= Factor * Sums[Column][J];
					}
				}
			}
		}
		if (bSolved)
		{
			const double A = Sums[0][3] / Sums[0][0], B = Sums[1][3] / Sums[1][1];
			const double Square = Sums[2][3] / Sums[2][2] + A * A + B * B;
			// (a circle whose centre lies over the crest curves the other way: flat at best, the largest radius then)
			if (Square > 0.0 && A < 0.0)
			{
				Radius = FMath::Clamp(float(FMath::Sqrt(Square)), FMath::Min(2.f, Collider.MaxRadius), Collider.MaxRadius);
				CenterV = FMath::Clamp(float(B), VLow, VHigh);
			}
		}
		// under the crest at both ends of the range, as far under the skin there as the scale puts every collider
		auto Center = [&](float T)
		{
			return From + Along * (Length * T) + Up * (float(Level + Slope * T) - Radius) + Side * CenterV;
		};
		Out.BoneSlot = BoneSlot;
		Out.A = Center(Collider.Start);
		Out.B = Center(Collider.End);
		Out.RadiusA = Out.RadiusB = FMath::Max(Radius * Collider.RadiusScale, 0.2f);
		return Out;
	}
	/**
	 * A sphere about a joint (the shoulder): its centre the bone's place, its radius the distance from there to the
	 * nearest fifth of the skin about it (the vertices the joint's bones hold, within twice the largest radius), so that
	 * it fills the joint under the skin in every pose the joint turns through. Between the capsules of the two segments
	 * that meet there (a clavicle's ridge and an upper arm that begins a little down the arm) a raised arm's shoulder is
	 * thicker than what covers it; this is what fills it.
	 */
	FMwhSecRestCapsule FitJoint(const FMwhSecCollider& Collider, const MwhSec::FMeshRead& Mesh, int32 BoneSlot, TArray<FVector3f>& OutFitted)
	{
		FMwhSecRestCapsule Out;
		const int32 Bone = Mesh.FindBone(Collider.Bone);
		if (Bone == INDEX_NONE)
		{
			return Out;
		}
		const FVector3f Center = Mesh.RefPosition(Bone);
		TArray<float, TInlineAllocator<256>> Distances;
		for (const int32 Vertex : Collider.SampleVertices)
		{
			if (Vertex < 0 || Vertex >= Mesh.NumVertices())
			{
				continue;
			}
			const FVector3f P = Mesh.Position(Vertex);
			const float Distance = FVector3f::Dist(P, Center);
			if (Distance < 2.f * Collider.MaxRadius)
			{
				Distances.Add(Distance);
				OutFitted.Add(P);
			}
		}
		if (Distances.Num() < 8)
		{
			return Out;
		}
		Distances.Sort();
		const float Nearest = Distances[Distances.Num() / 5];
		Out.BoneSlot = BoneSlot;
		Out.A = Out.B = Center;
		Out.RadiusA = Out.RadiusB = FMath::Clamp(Nearest * Collider.RadiusScale, 0.2f, Collider.MaxRadius);
		return Out;
	}

	/** How far a capsule's surface is from the points: at most beyond them (it reaches out of the skin), at most short of them, and in the mean */
	void Cover(const FMwhSecRestCapsule& Capsule, TConstArrayView<FVector3f> Points, float& OutOutside, float& OutInside, float& OutMean)
	{
		OutOutside = OutInside = OutMean = 0.f;
		const FVector3f Axis = Capsule.B - Capsule.A;
		const float Length2 = Axis.SizeSquared();
		for (const FVector3f& P : Points)
		{
			const float T = Length2 > 1.e-6f ? FMath::Clamp(FVector3f::DotProduct(P - Capsule.A, Axis) / Length2, 0.f, 1.f) : 0.f;
			const float Distance = FVector3f::Dist(P, Capsule.A + Axis * T) - FMath::Lerp(Capsule.RadiusA, Capsule.RadiusB, T);
			OutOutside = FMath::Max(OutOutside, -Distance);
			OutInside = FMath::Max(OutInside, Distance);
			OutMean += FMath::Abs(Distance);
		}
		OutMean /= float(FMath::Max(Points.Num(), 1));
	}
}

void FMwhSecFleshBinding::FindFreeRadii(const MwhSec::FMeshRead& Mesh, TArrayView<FMwhSecSkinPoint> Points)
{
	// What a ball under the skin must not hold: every vertex of the body
	TArray<FVector3f> Cloud;
	Cloud.Reserve(Mesh.NumVertices());
	for (int32 Vertex = 0; Vertex < Mesh.NumVertices(); ++Vertex)
	{
		Cloud.Add(Mesh.Position(Vertex));
	}
	const FMwhPointCells Cells(Cloud, 4.f);
	for (FMwhSecSkinPoint& Point : Points)
	{
		// The largest ball under the skin here that holds no other point of the skin: a point at L from this one and a under its tangent plane is on
		// the ball of radius r that touches here when r = L2 / (2 a); FreeSlack of depth is let pass (the points are centimetres apart, and skin that
		// folds a little is no ridge). Only what lies in the largest ball that is asked for can make it smaller: its cells are looked through
		constexpr float FreeSlack = 0.15f, Largest = FMwhSecSkinPoint::LargestFreeRadius;
		float Free = Largest;
		const FVector3f Centre = Point.Position - Point.Normal * Largest;
		Cells.ForEachAbout(FBox3f(Centre - FVector3f(Largest), Centre + FVector3f(Largest)), [&](int32, const FVector3f& Vertex)
		{
			const FVector3f Delta = Vertex - Point.Position;
			const float Under = -FVector3f::DotProduct(Delta, Point.Normal) - FreeSlack;
			const float Length2 = Delta.SizeSquared();
			if (Under > 0.f && Length2 > FreeSlack * FreeSlack)
			{
				Free = FMath::Min(Free, (Length2 - FreeSlack * FreeSlack) / (2.f * Under));
			}
		});
		Point.FreeRadius = Free;
	}
}

namespace
{
	/**
	 * FMwhSecFleshRest::VolumeGradient: per handle, how much the body's volume grows per centimetre of the handle's way as the field in use draws it on this
	 * body. A vertex moves by the sum over its influences of weight * (d - (1 - share) n (n . d)) (FMwhSecFleshField), and a triangle's corner that moves by D
	 * changes the volume by D . A / 3, A the triangle's outward area vector: so a handle's gradient is the sum over the field's triangles and their corners of
	 * weight * (A - (1 - share) n (n . A)) / 3. n is the normal of the point's first render vertex, as the morph targets take it (MwhSecMorphBasis.cpp).
	 * The triangles' winding is read from the vertex normals. About 9000 triangles of 6 influences a corner: a third of a millisecond
	 */
	void BuildVolumeGradient(const UMwhSecFleshAsset& Asset, const MwhSec::FMeshRead& Mesh, TArray<FVector3f>& Out)
	{
		Out.Reset();
		const FMwhSecFleshFieldView Field = Asset.GetField();
		const int32 NumHandles = Asset.NumHandles();
		const int32 NumMoved = Field.Vertices.Num();
		const int32 NumMeshVertices = Mesh.NumVertices();
		if (NumHandles <= 0 || NumMoved <= 0 || Field.InfluenceOffsets.Num() != NumMoved + 1)
		{
			return;
		}
		const bool bShares = Field.InfluenceNormalShares.Num() == Field.InfluenceHandles.Num();
		TArray<FVector3d> Sum;
		Sum.Init(FVector3d::ZeroVector, NumHandles);
		double Facing = 0.0;
		for (int32 Triangle = 0; Triangle + 2 < Field.Triangles.Num(); Triangle += 3)
		{
			const int32 Corner[3] = { Field.Triangles[Triangle], Field.Triangles[Triangle + 1], Field.Triangles[Triangle + 2] };
			if (Corner[0] < 0 || Corner[1] < 0 || Corner[2] < 0 || Corner[0] >= NumMoved || Corner[1] >= NumMoved || Corner[2] >= NumMoved)
			{
				continue;
			}
			const int32 Vertex[3] = { Field.Vertices[Corner[0]], Field.Vertices[Corner[1]], Field.Vertices[Corner[2]] };
			if (Vertex[0] < 0 || Vertex[1] < 0 || Vertex[2] < 0 || Vertex[0] >= NumMeshVertices || Vertex[1] >= NumMeshVertices || Vertex[2] >= NumMeshVertices)
			{
				continue;
			}
			const FVector3f P0 = Mesh.Position(Vertex[0]);
			// (a third of the triangle's area vector to each corner)
			const FVector3d Third = FVector3d(FVector3f::CrossProduct(Mesh.Position(Vertex[1]) - P0, Mesh.Position(Vertex[2]) - P0)) / 6.0;
			Facing += FVector3d::DotProduct(Third, FVector3d(Mesh.Normal(Vertex[0]) + Mesh.Normal(Vertex[1]) + Mesh.Normal(Vertex[2])));
			for (int32 At = 0; At < 3; ++At)
			{
				const int32 Moved = Corner[At];
				FVector3d Normal = FVector3d::ZeroVector;
				double Along = 0.0;
				if (bShares)
				{
					const int32 Weld = Field.VertexWeld.IsValidIndex(Moved) && Field.Vertices.IsValidIndex(Field.VertexWeld[Moved]) ? Field.VertexWeld[Moved] : Moved;
					const int32 WeldVertex = Field.Vertices[Weld];
					Normal = FVector3d(Mesh.Normal(WeldVertex >= 0 && WeldVertex < NumMeshVertices ? WeldVertex : Vertex[At]));
					Along = FVector3d::DotProduct(Normal, Third);
				}
				for (int32 Influence = Field.InfluenceOffsets[Moved]; Influence < Field.InfluenceOffsets[Moved + 1]; ++Influence)
				{
					const int32 Handle = Field.InfluenceHandles[Influence];
					const float Weight = Field.InfluenceWeights[Influence];
					// (the morph targets leave out what is under this weight too)
					if (Handle < 0 || Handle >= NumHandles || Weight <= 1.e-4f)
					{
						continue;
					}
					Sum[Handle] += Third * double(Weight);
					if (bShares)
					{
						Sum[Handle] -= Normal * (double(Weight) * double(1.f - Field.InfluenceNormalShares[Influence]) * Along);
					}
				}
			}
		}
		Out.SetNumUninitialized(NumHandles);
		const double Sign = Facing < 0.0 ? -1.0 : 1.0;
		for (int32 Handle = 0; Handle < NumHandles; ++Handle)
		{
			Out[Handle] = FVector3f(Sum[Handle] * Sign);
		}
	}

	/**
	 * FMwhSecFleshRest::FilmOffsets, FilmSlots, FilmPoints: the film's point under a handle in any pose, for the regions with a PoseVolume (cycle 8). A rim
	 * point in a pose is its rest point through its bones' matrices by its skin weights, and the film's point is the rim's points by the handle's row of film
	 * weights: summed per bone here, a handle's film point costs a frame one weighted point per bone of its region's rim, not the whole rim (the belly: 235
	 * rim points). SlotOf: a bone's slot in the pose's skin matrices (a new slot where no handle uses the bone)
	 */
	void BuildPoseFilm(const UMwhSecFleshAsset& Asset, const MwhSec::FMeshRead& Mesh, TFunctionRef<int32(int32)> SlotOf, FMwhSecFleshRest& Rest)
	{
		Rest.FilmOffsets.Reset();
		Rest.FilmSlots.Reset();
		Rest.FilmPoints.Reset();
		const int32 NumHandles = Asset.NumHandles();
		bool bAsked = false;
		for (const FMwhSecFleshRegion& Region : Asset.Regions)
		{
			bAsked |= Region.PoseVolume > 0.f;
		}
		if (!bAsked || NumHandles <= 0)
		{
			return;
		}
		TArray<TArray<TPair<int32, FVector4f>>> Entries;
		Entries.SetNum(NumHandles);
		TArray<TPair<int32, float>, TInlineAllocator<16>> Weights;
		// (the region's rim: the slots its vertices' bones have, a column each; per rim vertex the first of its influences, then per influence a column and a weight)
		TArray<int32> Slots, RimOffsets, RimColumns;
		TArray<float> RimWeights;
		TArray<FVector4f> Row;
		for (const FMwhSecFleshRegion& Region : Asset.Regions)
		{
			const int32 RimNum = Region.RimVertices.Num();
			if (Region.PoseVolume <= 0.f || RimNum <= 0 || Region.NumHandles <= 0 || Region.FilmWeights.Num() != Region.NumHandles * RimNum
				|| Region.FirstHandle < 0 || Region.FirstHandle + Region.NumHandles > NumHandles)
			{
				continue;
			}
			Slots.Reset();
			RimOffsets.Reset();
			RimColumns.Reset();
			RimWeights.Reset();
			for (const int32 Vertex : Region.RimVertices)
			{
				RimOffsets.Add(RimColumns.Num());
				if (Vertex < 0 || Vertex >= Mesh.NumVertices())
				{
					continue;
				}
				Mesh.Weights(Vertex, Weights);
				for (const TPair<int32, float>& Item : Weights)
				{
					if (Item.Key >= 0 && Item.Key < Mesh.NumBones())
					{
						RimColumns.Add(Slots.AddUnique(SlotOf(Item.Key)));
						RimWeights.Add(Item.Value);
					}
				}
			}
			RimOffsets.Add(RimColumns.Num());
			for (int32 Local = 0; Local < Region.NumHandles; ++Local)
			{
				Row.Init(FVector4f(0.f, 0.f, 0.f, 0.f), Slots.Num());
				const float* Film = &Region.FilmWeights[Local * RimNum];
				for (int32 Rim = 0; Rim < RimNum; ++Rim)
				{
					if (RimOffsets[Rim + 1] <= RimOffsets[Rim])
					{
						continue;
					}
					const FVector3f Point = Mesh.Position(Region.RimVertices[Rim]);
					for (int32 At = RimOffsets[Rim]; At < RimOffsets[Rim + 1]; ++At)
					{
						const float Weight = Film[Rim] * RimWeights[At];
						Row[RimColumns[At]] += FVector4f(Point.X * Weight, Point.Y * Weight, Point.Z * Weight, Weight);
					}
				}
				TArray<TPair<int32, FVector4f>>& Entry = Entries[Region.FirstHandle + Local];
				for (int32 Column = 0; Column < Slots.Num(); ++Column)
				{
					if (Row[Column].W != 0.f)
					{
						Entry.Emplace(Slots[Column], Row[Column]);
					}
				}
			}
		}
		Rest.FilmOffsets.Reserve(NumHandles + 1);
		for (int32 Handle = 0; Handle < NumHandles; ++Handle)
		{
			Rest.FilmOffsets.Add(Rest.FilmSlots.Num());
			for (const TPair<int32, FVector4f>& Item : Entries[Handle])
			{
				Rest.FilmSlots.Add(uint16(Item.Key));
				Rest.FilmPoints.Add(Item.Value);
			}
		}
		Rest.FilmOffsets.Add(Rest.FilmSlots.Num());
	}
}

bool FMwhSecFleshBinding::Build(const USkinnedMeshComponent& Component, const UMwhSecFleshAsset& Asset, FString& OutError)
{
	MwhSec::FMeshRead Mesh;
	if (!Mesh.Init(Component, OutError))
	{
		return false;
	}
	if (Asset.NumMeshVertices != Mesh.NumVertices())
	{
		OutError = FString::Printf(TEXT("the flesh asset was built for a mesh of %d vertices, this mesh has %d"), Asset.NumMeshVertices, Mesh.NumVertices());
		return false;
	}
	const int32 NumHandles = Asset.NumHandles();
	SlotBones.Reset();
	SlotRefInverse.Reset();
	TMap<int32, int32> SlotOfBone;
	auto SlotOf = [this, &SlotOfBone, &Mesh](int32 Bone)
	{
		if (const int32* Found = SlotOfBone.Find(Bone))
		{
			return *Found;
		}
		const int32 Slot = SlotBones.Add(Bone);
		SlotRefInverse.Add(Mesh.RefInverse(Bone));
		SlotOfBone.Add(Bone, Slot);
		return Slot;
	};

	Rest = FMwhSecFleshRest();
	BodyCapsules.Reset();
	Rest.HandlePositions.SetNumUninitialized(NumHandles);
	Rest.HandleNormals.SetNumUninitialized(NumHandles);
	Rest.InfluenceOffsets.Reserve(NumHandles + 1);
	TArray<TPair<int32, float>, TInlineAllocator<16>> Weights;
	for (int32 Handle = 0; Handle < NumHandles; ++Handle)
	{
		const int32 Vertex = Asset.HandleVertices[Handle];
		Rest.HandlePositions[Handle] = Mesh.Position(Vertex);
		Rest.HandleNormals[Handle] = Mesh.Normal(Vertex).GetSafeNormal();
		Rest.InfluenceOffsets.Add(Rest.InfluenceSlots.Num());
		Mesh.Weights(Vertex, Weights);
		for (const TPair<int32, float>& Item : Weights)
		{
			if (Item.Key >= 0 && Item.Key < Mesh.NumBones())
			{
				Rest.InfluenceSlots.Add(uint16(SlotOf(Item.Key)));
				Rest.InfluenceWeights.Add(Item.Value);
			}
		}
	}
	Rest.InfluenceOffsets.Add(Rest.InfluenceSlots.Num());
	for (const FMwhSecFleshRegion& Region : Asset.Regions)
	{
		for (const int32 Vertex : Region.RimVertices)
		{
			Rest.RimPositions.Add(Mesh.Position(Vertex));
		}
	}
	// (the volume step: what a handle's way does to the drawn volume on this body, with the field in use)
	BuildVolumeGradient(Asset, Mesh, Rest.VolumeGradient);
	// (the fold of the trunk: the film under the handles of the regions that ask for it, as a pose has it)
	BuildPoseFilm(Asset, Mesh, SlotOf, Rest);
	TArray<FVector3f> Fitted;
	for (const FMwhSecCollider& Collider : Asset.Colliders)
	{
		const int32 Bone = Mesh.FindBone(Collider.Bone);
		const int32 Slot = Bone != INDEX_NONE ? SlotOf(Bone) : INDEX_NONE;
		Fitted.Reset();
		FMwhSecRestCapsule Capsule = Collider.Fit == EMwhSecColliderFit::Across ? FitAcross(Collider, Mesh, Slot, Fitted)
			: Collider.Fit == EMwhSecColliderFit::Ball ? FitBall(Collider, Mesh, Slot, Fitted)
			: Collider.Fit == EMwhSecColliderFit::Ridge ? FitRidge(Collider, Mesh, Slot, Fitted)
			: Collider.Fit == EMwhSecColliderFit::Joint ? FitJoint(Collider, Mesh, Slot, Fitted) : FitAlong(Collider, Mesh, Slot, Fitted);
		if (Capsule.BoneSlot != INDEX_NONE)
		{
			// (in its bone's space: where the bone is, the capsule is)
			FMwhSecBodyCapsule& Out = BodyCapsules.AddDefaulted_GetRef();
			Out.Name = Collider.Name;
			Out.Bone = Collider.Bone;
			Out.A = FVector3f(Mesh.RefInverse(Bone).TransformPosition(Capsule.A));
			Out.B = FVector3f(Mesh.RefInverse(Bone).TransformPosition(Capsule.B));
			Out.RadiusA = Capsule.RadiusA;
			Out.RadiusB = Capsule.RadiusB;
			Out.Facing = Mesh.RefInverse(Bone).TransformVector(Capsule.Facing).GetSafeNormal();
			Cover(Capsule, Fitted, Out.Outside, Out.Inside, Out.Mean);
		}
		if (!Collider.bMeetsTissue)
		{
			Capsule.BoneSlot = INDEX_NONE;
		}
		Rest.Capsules.Add(Capsule);
	}

	// ---- the trunk's skin as points for what lies on the body (a hair that rests on the back follows the skin, which a capsule on a bone does not)
	SkinPoints.Reset();
	const FReferenceSkeleton& Skeleton = Component.GetSkinnedAsset()->GetRefSkeleton();
	// (the trunk's proxy, then each arm's upper part: the shoulder's cap and the upper arm are no part of the proxy, and what lies on them met a capsule
	// centimetres under a heavy body's skin there)
	TArray<int32> SkinVertices = Asset.ProxyVertices;
	const int32 NumTrunkPoints = SkinVertices.Num();
	for (int32 Arm = 0; Arm * 4 + 1 < Asset.LimbFirst.Num(); ++Arm)
	{
		for (int32 Limb = Asset.LimbFirst[Arm * 4]; Limb < Asset.LimbFirst[Arm * 4 + 1] && Asset.LimbVertices.IsValidIndex(Limb); ++Limb)
		{
			SkinVertices.Add(Asset.LimbVertices[Limb]);
		}
	}
	for (int32 SkinIndex = 0; SkinIndex < SkinVertices.Num(); ++SkinIndex)
	{
		const int32 Vertex = FMath::Clamp(SkinVertices[SkinIndex], 0, Mesh.NumVertices() - 1);
		Mesh.Weights(Vertex, Weights);
		int32 Heaviest = INDEX_NONE;
		float Most = 0.f;
		for (const TPair<int32, float>& Item : Weights)
		{
			if (Item.Key >= 0 && Item.Key < Mesh.NumBones() && Skeleton.IsValidIndex(Item.Key) && Item.Value > Most)
			{
				Heaviest = Item.Key;
				Most = Item.Value;
			}
		}
		if (Heaviest != INDEX_NONE)
		{
			FMwhSecSkinPoint& Point = SkinPoints.AddDefaulted_GetRef();
			Point.Bone = Skeleton.GetBoneName(Heaviest);
			Point.Position = Mesh.Position(Vertex);
			Point.Normal = Mesh.Normal(Vertex).GetSafeNormal();
			Point.BonePosition = FVector3f(Mesh.RefInverse(Heaviest).TransformPosition(Point.Position));
			Point.BoneNormal = FVector3f(Mesh.RefInverse(Heaviest).TransformVector(Point.Normal)).GetSafeNormal();
			// (its vertex's heaviest bones, for what follows the skin as the skin itself is posed)
			Weights.Sort([](const TPair<int32, float>& A, const TPair<int32, float>& B) { return A.Value > B.Value; });
			float Sum = 0.f;
			int32 Count = 0;
			for (const TPair<int32, float>& Item : Weights)
			{
				if (Count < int32(UE_ARRAY_COUNT(Point.Bones)) && Item.Key >= 0 && Item.Key < Mesh.NumBones() && Skeleton.IsValidIndex(Item.Key) && Item.Value > 0.f)
				{
					Point.Bones[Count] = Item.Key;
					Point.Weights[Count++] = Item.Value;
					Sum += Item.Value;
				}
			}
			for (int32 Index = 0; Index < Count; ++Index)
			{
				Point.Weights[Index] /= Sum;
			}
			Point.bLimb = SkinIndex >= NumTrunkPoints;
		}
	}

	// ---- the body as its own limbs meet it: the trunk's skin and the arms' as points
	const int32 NumArms = Asset.LimbBones.Num() / 3;
	if (!Asset.ProxyVertices.IsEmpty() && !Asset.LimbVertices.IsEmpty() && NumArms > 0 && Asset.LimbFirst.Num() == NumArms * 4
		&& Asset.ProxyNeighbourOffsets.Num() == Asset.ProxyVertices.Num() + 1 && Asset.LimbNearOffsets.Num() == Asset.LimbVertices.Num() + 1)
	{
		TSharedRef<FMwhSecContactRest, ESPMode::ThreadSafe> Contact = MakeShared<FMwhSecContactRest, ESPMode::ThreadSafe>();
		Contact->Spacing = Asset.ProxySpacing;
		Contact->ProxyRim = Asset.ProxyRim;
		auto AddSkin = [&](int32 Vertex, FMwhSecContactRest::FSkin& Skin)
		{
			Skin.Offsets.Add(Skin.Slots.Num());
			Mesh.Weights(Vertex, Weights);
			for (const TPair<int32, float>& Item : Weights)
			{
				if (Item.Key >= 0 && Item.Key < Mesh.NumBones())
				{
					Skin.Slots.Add(uint16(SlotOf(Item.Key)));
					Skin.Weights.Add(Item.Value);
				}
			}
		};
		const int32 NumProxy = Asset.ProxyVertices.Num();
		// (per proxy point the slot that holds most of it: the spheres about the proxy's points go by bone)
		TMap<int32, TArray<int32>> PointsOfSlot;
		for (int32 Point = 0; Point < NumProxy; ++Point)
		{
			const int32 Vertex = FMath::Clamp(Asset.ProxyVertices[Point], 0, Mesh.NumVertices() - 1);
			Contact->ProxyPositions.Add(Mesh.Position(Vertex));
			Contact->ProxyNormals.Add(Mesh.Normal(Vertex).GetSafeNormal());
			AddSkin(Vertex, Contact->ProxySkin);
			int32 Most = INDEX_NONE;
			for (int32 At = Contact->ProxySkin.Offsets[Point]; At < Contact->ProxySkin.Slots.Num(); ++At)
			{
				Most = Most == INDEX_NONE || Contact->ProxySkin.Weights[At] > Contact->ProxySkin.Weights[Most] ? At : Most;
			}
			if (Most != INDEX_NONE)
			{
				PointsOfSlot.FindOrAdd(Contact->ProxySkin.Slots[Most]).Add(Point);
			}
			// the handles that move the skin there: the morph basis' own weights of that vertex
			Contact->ProxyHandleOffsets.Add(Contact->ProxyHandles.Num());
			// (of the field the handles are drawn with now, mwh.Sec.Field. A limb presses the skin in along the skin's normal, and the split field's
			// vertex takes that part by its normal share only: the skin round a breast, which slides with it, is not dented by its handles)
			const FMwhSecFleshFieldView Field = Asset.GetField();
			const int32 Moved = Algo::BinarySearch(Field.Vertices, Vertex);
			if (Moved != INDEX_NONE && Field.InfluenceOffsets.IsValidIndex(Moved + 1))
			{
				for (int32 At = Field.InfluenceOffsets[Moved]; At < Field.InfluenceOffsets[Moved + 1]; ++At)
				{
					const float Weight = Field.InfluenceWeights[At] * Field.NormalShare(At);
					if (Weight > 1.e-4f || Field.InfluenceNormalShares.IsEmpty())
					{
						Contact->ProxyHandles.Add(Field.InfluenceHandles[At]);
						Contact->ProxyHandleWeights.Add(Weight);
					}
				}
			}
		}
		Contact->ProxySkin.Offsets.Add(Contact->ProxySkin.Slots.Num());
		Contact->ProxyHandleOffsets.Add(Contact->ProxyHandles.Num());
		// the surface's curvature at each point, from the points about it: they lie on the bowl h = -k t^2 / 2 (h along the
		// point's normal, t across it), k by least squares
		Contact->ProxyCurvature.SetNumZeroed(NumProxy);
		for (int32 Point = 0; Point < NumProxy; ++Point)
		{
			double Numerator = 0.0, Denominator = 0.0;
			for (int32 At = Asset.ProxyNeighbourOffsets[Point]; At < Asset.ProxyNeighbourOffsets[Point + 1]; ++At)
			{
				if (Contact->ProxyPositions.IsValidIndex(Asset.ProxyNeighbours[At]))
				{
					const FVector3f Delta = Contact->ProxyPositions[Asset.ProxyNeighbours[At]] - Contact->ProxyPositions[Point];
					const double Height = FVector3f::DotProduct(Delta, Contact->ProxyNormals[Point]);
					const double Across2 = FMath::Max(double(Delta.SizeSquared()) - Height * Height, 0.0);
					Numerator += Height * Across2;
					Denominator += Across2 * Across2;
				}
			}
			Contact->ProxyCurvature[Point] = Denominator > 1.e-6 ? float(FMath::Clamp(-2.0 * Numerator / Denominator, -0.3, 0.3)) : 0.f;
		}
		for (const TPair<int32, TArray<int32>>& Group : PointsOfSlot)
		{
			FMwhSecContactRest::FBoneSphere& Sphere = Contact->ProxySpheres.AddDefaulted_GetRef();
			Sphere.Slot = Group.Key;
			for (const int32 Point : Group.Value)
			{
				Sphere.Center += Contact->ProxyPositions[Point];
			}
			Sphere.Center /= float(Group.Value.Num());
			for (const int32 Point : Group.Value)
			{
				Sphere.Radius = FMath::Max(Sphere.Radius, FVector3f::Dist(Sphere.Center, Contact->ProxyPositions[Point]));
			}
		}

		for (const int32 Vertex : Asset.LimbVertices)
		{
			const int32 Valid = FMath::Clamp(Vertex, 0, Mesh.NumVertices() - 1);
			Contact->LimbPositions.Add(Mesh.Position(Valid));
			AddSkin(Valid, Contact->LimbSkin);
		}
		Contact->LimbSkin.Offsets.Add(Contact->LimbSkin.Slots.Num());
		for (int32 ArmIndex = 0; ArmIndex < NumArms; ++ArmIndex)
		{
			FMwhSecContactRest::FArm Arm;
			bool bValid = true;
			for (int32 Part = 0; Part < 3; ++Part)
			{
				Arm.Bones[Part] = Mesh.FindBone(Asset.LimbBones[ArmIndex * 3 + Part]);
				bValid = bValid && Arm.Bones[Part] != INDEX_NONE;
				Arm.Slots[Part] = Arm.Bones[Part] != INDEX_NONE ? SlotOf(Arm.Bones[Part]) : INDEX_NONE;
			}
			for (int32 Part = 0; Part < 4; ++Part)
			{
				Arm.First[Part] = FMath::Clamp(Asset.LimbFirst[ArmIndex * 4 + Part], 0, Contact->LimbPositions.Num());
			}
			for (int32 Part = 0; Part < 3 && bValid; ++Part)
			{
				const int32 Num = Arm.First[Part + 1] - Arm.First[Part];
				for (int32 Point = Arm.First[Part]; Point < Arm.First[Part + 1]; ++Point)
				{
					Arm.Center[Part] += Contact->LimbPositions[Point] / float(Num);
				}
				for (int32 Point = Arm.First[Part]; Point < Arm.First[Part + 1]; ++Point)
				{
					Arm.Radius[Part] = FMath::Max(Arm.Radius[Part], FVector3f::Dist(Arm.Center[Part], Contact->LimbPositions[Point]));
				}
			}
			if (bValid)
			{
				Contact->Arms.Add(Arm);
			}
		}
		Contact->SlotBones = SlotBones;
		Contact->SlotRefInverse = SlotRefInverse;
		// how near each limb point lies to the trunk's skin at rest: the field in the rest pose, read at the points the
		// asset found near skin
		Contact->LimbRestDistance.Init(BIG_NUMBER, Contact->LimbPositions.Num());
		{
			TArray<FMatrix44f> Still;
			Still.Init(FMatrix44f::Identity, SlotBones.Num());
			FMwhSecSkinField Field;
			Field.Update(*Contact, Still);
			for (int32 Point = 0; Point < Contact->LimbPositions.Num(); ++Point)
			{
				const int32 First = Asset.LimbNearOffsets[Point], Num = Asset.LimbNearOffsets[Point + 1] - First;
				FMwhSecSkinField::FSample Sample;
				if (Num > 0 && Field.Sample(*Contact, Contact->LimbPositions[Point], MakeArrayView(&Asset.LimbNear[First], Num), 2.f * Contact->Spacing, Sample))
				{
					Contact->LimbRestDistance[Point] = Sample.Distance;
				}
			}
		}
		Rest.Contact = Contact;
	}
	return true;
}
