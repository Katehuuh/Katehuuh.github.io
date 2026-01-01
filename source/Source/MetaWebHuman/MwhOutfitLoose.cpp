// The limits of a fitted garment's cloth that hangs from the shoulders or the waistband (cycle 8, mwh.Cloth.Loose; Docs/CYCLE8_CLOTH.md).
//
// Measured on the cycle 7a build (Docs/CYCLE8_CLOTH.md): the limits a garment is built with come from the gap to the body it was cut for, less a hold round every
// double layer, and they nail most of the cloth down (free particles: Hoodie 1039 of 1581, Shirt 193 of 1365, Sweater 65 of 1284, Slacks 220 of 983); what is free lies
// on the wall of its cage 60 to 70 % of the time. Here a cloth is held only where it carries the garment, and a particle may leave its skinned place the further the
// longer its way along the cloth from there is. An offline copy of the design gives the same anchors: T-Shirt 173, Shirt 122,
// Sweater 86, Hoodie 71, Slacks 228, Cargo pants 87 on the reference body.

#include "MwhOutfitFit.h"

#include "Containers/BitArray.h"
#include "CoreMinimal.h"

namespace
{
	// The anchors of a top: cloth that faces up (the outward normal's Z above LooseAnchorUp) within LooseAnchorBandCm under the top's highest trunk particle, nearer the
	// skin than LooseAnchorRoomCm and not a sleeve's. With a hood only what is LooseHoodAsideCm off the middle and nearer than LooseHoodRoomCm: the hood, which lies
	// on the back between the shoulders, stays free. A bottom: its upper LooseWaistBandCm.
	constexpr float LooseAnchorUp = 0.4f, LooseAnchorBandCm = 22.f, LooseAnchorRoomCm = 2.2f, LooseAnchorArm = 0.6f, LooseTrunkArm = 0.3f;
	constexpr float LooseHoodAsideCm = 5.f, LooseHoodRoomCm = 1.6f, LooseWaistBandCm = 6.f;
	// A hood shows as cloth of that band far over the skin: of the four tops measured, the Hoodie has 39 particles 6 cm or more over it and 61 at 5 or more; the Shirt's
	// collar 0 and 1, the T-Shirt and the Sweater none
	constexpr float LooseHoodFarCm = 5.5f;
	constexpr int32 LooseHoodLeast = 16;
	// The neckline: its middle, front to back, is that of the cloth within LooseNeckRingCm under the garment's top; it holds down to LooseNeckDownCm under it (a collar's
	// fold to the tips of its wings, a round neckline from the nape to the front). The strip of an open front is this far to either side of the middle
	constexpr float LooseNeckRingCm = 6.f, LooseNeckDownCm = 11.f, LooseThroatAsideCm = 6.f;
	// A sleeve: the cap goes from the trunk's to the sleeve's between these arm shares; an upper arm's cloth is the armhole's; a long sleeve has forearm particles
	constexpr float LooseSleeveFrom = 0.1f, LooseSleeveOver = 0.4f, LooseUpperArm = 0.15f, LooseUpperArmFore = 0.3f, LooseForearm = 0.5f, LooseCuffBandCm = 4.f;
	// A leg's room round a particle: the mean of its side's particles within LooseRoomRingCm, across counted at LooseRoomAcross, each room at most LooseRoomMostCm
	constexpr float LooseRoomRingCm = 6.f, LooseRoomAcross = 0.4f, LooseRoomMostCm = 8.f;
	// Under LooseHeldUnder a particle is held (the engine's threshold), and nothing is freer than held but less than LooseLeastCm: a collider wins over a limit, and one of
	// a millimetre was passed 8 to 26 times
	constexpr float LooseHeldUnder = 0.1f, LooseHeldCm = 0.05f, LooseLeastCm = 0.5f;
	constexpr float LooseFarCm = 200.f;
	constexpr int32 LooseSlopePasses = 40;
	// A coat lies over a particle when one of its drawn vertices is within a cell or two (LooseOverCell) of the particle's way outward, up to LooseOverCm: a coat's side hangs
	// a hand's width off a shirt's in places and swings in to it, and what lies in the coat's open front has nothing over it
	constexpr float LooseOverCm = 20.f, LooseOverCell = 2.5f;

	/** The simulation mesh's normals, turned outward: away from the garment's middle in the mean */
	void LooseNormals(TConstArrayView<uint32> Triangles, TConstArrayView<FVector3f> Particles, TArray<FVector3f>& Out)
	{
		MwhOutfitFit::ParticleNormals(Triangles, Particles, Out);
		FVector3f Centre = FVector3f::ZeroVector;
		for (const FVector3f& Particle : Particles)
		{
			Centre += Particle;
		}
		Centre /= float(FMath::Max(Particles.Num(), 1));
		double Outward = 0.0;
		for (int32 P = 0; P < Particles.Num(); ++P)
		{
			Outward += double(FVector3f::DotProduct(Particles[P] - Centre, Out[P]));
		}
		if (Outward < 0.0)
		{
			for (FVector3f& Normal : Out)
			{
				Normal = -Normal;
			}
		}
	}

	/** Which particles something of Over lies over: a grid of cells round the particles, those of Over's vertices and their neighbours filled, walked outward from each particle */
	void LooseCovered(TConstArrayView<FVector3f> Over, TConstArrayView<FVector3f> Particles, TConstArrayView<FVector3f> Normals, TBitArray<>& Out)
	{
		Out.Init(false, Particles.Num());
		FBox3f Box(ForceInit);
		for (const FVector3f& Particle : Particles)
		{
			Box += Particle;
		}
		const FVector3f Least = Box.Min - FVector3f(LooseOverCm + 2.f * LooseOverCell);
		const FVector3f Extent = Box.Max + FVector3f(LooseOverCm + 2.f * LooseOverCell) - Least;
		const FIntVector Size(FMath::CeilToInt32(Extent.X / LooseOverCell) + 1, FMath::CeilToInt32(Extent.Y / LooseOverCell) + 1, FMath::CeilToInt32(Extent.Z / LooseOverCell) + 1);
		auto CellOf = [&Least](const FVector3f& P)
		{
			return FIntVector(FMath::FloorToInt32((P.X - Least.X) / LooseOverCell), FMath::FloorToInt32((P.Y - Least.Y) / LooseOverCell), FMath::FloorToInt32((P.Z - Least.Z) / LooseOverCell));
		};
		// (the index of a cell, INDEX_NONE outside the grid)
		auto IndexOf = [&Size](const FIntVector& C)
		{
			return C.X >= 0 && C.Y >= 0 && C.Z >= 0 && C.X < Size.X && C.Y < Size.Y && C.Z < Size.Z ? (C.Z * Size.Y + C.Y) * Size.X + C.X : INDEX_NONE;
		};
		TBitArray<> Filled(false, Size.X * Size.Y * Size.Z);
		for (const FVector3f& V : Over)
		{
			const FIntVector C = CellOf(V);
			for (int32 Step = 0; Step < 27; ++Step)
			{
				if (const int32 Index = IndexOf(C + FIntVector(Step % 3 - 1, (Step / 3) % 3 - 1, Step / 9 - 1)); Index != INDEX_NONE)
				{
					Filled[Index] = true;
				}
			}
		}
		for (int32 P = 0; P < Particles.Num(); ++P)
		{
			for (float Way = 0.f; Way <= LooseOverCm && !Out[P]; Way += LooseOverCell)
			{
				const int32 Index = IndexOf(CellOf(Particles[P] + Normals[P] * Way));
				Out[P] = Index != INDEX_NONE && Filled[Index];
			}
		}
	}

	/** No value more than PerCm for each cm of an edge above the value at its other end: lowered, forth and back over the edges, until nothing changes or Passes are made */
	int32 LooseSpread(TConstArrayView<TPair<int32, int32>> Pairs, TConstArrayView<float> Lengths, float PerCm, int32 Passes, TArray<float>& Values)
	{
		int32 Pass = 0;
		for (; Pass < Passes; ++Pass)
		{
			bool bChanged = false;
			for (int32 Step = 0; Step < Pairs.Num(); ++Step)
			{
				const int32 Edge = (Pass & 1) ? Pairs.Num() - 1 - Step : Step;
				const float Rise = PerCm * Lengths[Edge];
				float& A = Values[Pairs[Edge].Key];
				float& B = Values[Pairs[Edge].Value];
				if (A > B + Rise)
				{
					A = B + Rise;
					bChanged = true;
				}
				else if (B > A + Rise)
				{
					B = A + Rise;
					bChanged = true;
				}
			}
			if (!bChanged)
			{
				break;
			}
		}
		return Pass;
	}
}

bool MwhOutfitFit::LooseLimits(const FLooseSettings& Settings, TConstArrayView<uint32> Triangles, TConstArrayView<FVector3f> Particles, TConstArrayView<FWeights> Weights,
	TConstArrayView<float> Room, TConstArrayView<uint8> UnderString, TConstArrayView<int32> Hung, TArray<float>& OutLimits, FLooseStats& OutStats)
{
	OutStats = FLooseStats();
	OutLimits.Reset();
	const int32 Num = Particles.Num();
	if (Num == 0 || Weights.Num() != Num || Room.Num() != Num || Triangles.Num() < 3)
	{
		return false;
	}
	// how much of each particle is an upper arm's, and a forearm's or a hand's
	TArray<float> Up, Fore;
	Up.Init(0.f, Num);
	Fore.Init(0.f, Num);
	for (int32 P = 0; P < Num; ++P)
	{
		for (const TPair<int32, float>& W : Weights[P])
		{
			const uint8 Kind = Settings.ArmBones.IsValidIndex(W.Key) ? Settings.ArmBones[W.Key] : uint8(0);
			Up[P] += Kind == 1 ? W.Value : 0.f;
			Fore[P] += Kind == 2 ? W.Value : 0.f;
		}
	}
	// (a piece that hangs, a string, is no part of this: its own rule gives its limits)
	TBitArray<> Hangs(false, Num);
	for (const int32 P : Hung)
	{
		if (P >= 0 && P < Num)
		{
			Hangs[P] = true;
		}
	}
	// the edges, each once, without the hanging pieces'
	TArray<uint64> Keys;
	Keys.Reserve(Triangles.Num());
	for (int32 At = 0; At + 2 < Triangles.Num(); At += 3)
	{
		for (int32 E = 0; E < 3; ++E)
		{
			const uint32 A = Triangles[At + E], B = Triangles[At + (E + 1) % 3];
			if (A != B && A < uint32(Num) && B < uint32(Num) && !Hangs[int32(A)] && !Hangs[int32(B)])
			{
				Keys.Add((uint64(FMath::Min(A, B)) << 32) | uint64(FMath::Max(A, B)));
			}
		}
	}
	Keys.Sort();
	TArray<TPair<int32, int32>> Pairs;
	TArray<float> Lengths;
	Pairs.Reserve(Keys.Num() / 2 + 1);
	Lengths.Reserve(Keys.Num() / 2 + 1);
	for (int32 Index = 0; Index < Keys.Num(); ++Index)
	{
		if (Index == 0 || Keys[Index] != Keys[Index - 1])
		{
			const int32 A = int32(Keys[Index] >> 32), B = int32(Keys[Index] & 0xFFFFFFFFu);
			Pairs.Emplace(A, B);
			Lengths.Add(FVector3f::Dist(Particles[A], Particles[B]));
		}
	}
	// the garment's top: a top's highest particle of the trunk, a bottom's highest
	float Top = -TNumericLimits<float>::Max();
	for (int32 P = 0; P < Num; ++P)
	{
		if (!Hangs[P] && (Settings.bBottom || Up[P] + Fore[P] < LooseTrunkArm))
		{
			Top = FMath::Max(Top, Particles[P].Z);
		}
	}
	if (Top == -TNumericLimits<float>::Max())
	{
		return false;
	}
	OutStats.TopZ = Top;
	TBitArray<> Anchor(false, Num);
	if (Settings.bBottom)
	{
		for (int32 P = 0; P < Num; ++P)
		{
			Anchor[P] = !Hangs[P] && Particles[P].Z > Top - LooseWaistBandCm;
		}
	}
	else
	{
		TArray<FVector3f> Normals;
		LooseNormals(Triangles, Particles, Normals);
		for (int32 P = 0; P < Num; ++P)
		{
			if (!Hangs[P] && Up[P] + Fore[P] < LooseTrunkArm && Particles[P].Z > Top - LooseAnchorBandCm && Room[P] >= LooseHoodFarCm)
			{
				++OutStats.HoodFar;
				OutStats.HoodCore.Add(P);
			}
		}
		OutStats.bHood = Settings.Hood >= 0 ? Settings.Hood != 0 : OutStats.HoodFar >= LooseHoodLeast;
		const float NearCm = OutStats.bHood ? LooseHoodRoomCm : LooseAnchorRoomCm;
		for (int32 P = 0; P < Num; ++P)
		{
			Anchor[P] = !Hangs[P] && Normals[P].Z > LooseAnchorUp && Particles[P].Z > Top - LooseAnchorBandCm && Room[P] < NearCm && Up[P] + Fore[P] < LooseAnchorArm
				&& (!OutStats.bHood || FMath::Abs(Particles[P].X) > LooseHoodAsideCm);
		}
		if (!OutStats.bHood && (Settings.NeckCm > 0.f || Settings.ThroatCm > 0.f))
		{
			// (cloth of several layers with folds and edges as fine as a finger: drawn from a net with two centimetres between its particles it crumples, and a real one is lined)
			const float Reach = FMath::Max(Settings.NeckCm, 1.f);
			float Back = TNumericLimits<float>::Max(), Front = -TNumericLimits<float>::Max();
			for (int32 P = 0; P < Num; ++P)
			{
				if (!Hangs[P] && Up[P] + Fore[P] < LooseTrunkArm && Particles[P].Z > Top - LooseNeckRingCm && FMath::Abs(Particles[P].X) < Reach)
				{
					Back = FMath::Min(Back, Particles[P].Y);
					Front = FMath::Max(Front, Particles[P].Y);
				}
			}
			const float Middle = 0.5f * (Back + Front);
			for (int32 P = 0; P < Num; ++P)
			{
				const FVector3f& At = Particles[P];
				const bool bNeck = Settings.NeckCm > 0.f && At.Z > Top - LooseNeckDownCm && FMath::Square(At.X) + FMath::Square(At.Y - Middle) < FMath::Square(Settings.NeckCm);
				const bool bThroat = At.Z > Top - Settings.ThroatCm && FMath::Abs(At.X) < LooseThroatAsideCm && At.Y > Middle;
				if (!Hangs[P] && !Anchor[P] && Front >= Back && (bNeck || bThroat))
				{
					Anchor[P] = true;
					++OutStats.Neck;
				}
			}
		}
	}
	for (int32 P = 0; P < Num && P < UnderString.Num(); ++P)
	{
		// (the cloth a string lies on: free, it draped over the string)
		if (UnderString[P] && !Hangs[P])
		{
			Anchor[P] = true;
		}
	}
	for (int32 P = 0; P < Num; ++P)
	{
		OutStats.Anchors += Anchor[P] ? 1 : 0;
	}
	if (OutStats.Anchors == 0)
	{
		return false;
	}
	// each particle's way along the cloth to the nearest anchor
	TArray<float> Way;
	Way.Init(LooseFarCm, Num);
	for (int32 P = 0; P < Num; ++P)
	{
		if (Anchor[P])
		{
			Way[P] = 0.f;
		}
	}
	LooseSpread(Pairs, Lengths, 1.f, 4 * Num + 8, Way);
	OutLimits.Init(0.f, Num);
	const float Slope = FMath::Max(Settings.Slope, 0.01f);
	if (Settings.bBottom)
	{
		// a leg's room round each particle (the left leg's particles and the right one's apart: X is across the body)
		const float Ring2 = FMath::Square(LooseRoomRingCm);
		for (int32 P = 0; P < Num; ++P)
		{
			if (Hangs[P])
			{
				continue;
			}
			float Sum = 0.f;
			int32 Count = 0;
			for (int32 Q = 0; Q < Num; ++Q)
			{
				if (Hangs[Q] || (Particles[Q].X > 0.f) != (Particles[P].X > 0.f))
				{
					continue;
				}
				const FVector3f D = Particles[Q] - Particles[P];
				if (FMath::Square(LooseRoomAcross * D.X) + FMath::Square(LooseRoomAcross * D.Y) + FMath::Square(D.Z) <= Ring2)
				{
					Sum += FMath::Clamp(Room[Q], 0.f, LooseRoomMostCm);
					++Count;
				}
			}
			const float Ring = Count > 0 ? Sum / float(Count) : 0.f;
			const float Base = Settings.BottomBaseRoomCm > 0.f ? Settings.BottomBaseCm * FMath::Min(Ring / Settings.BottomBaseRoomCm, 1.f) : Settings.BottomBaseCm;
			OutLimits[P] = FMath::Min3(Slope * Way[P], Base + Settings.BottomPerRoom * Ring, Settings.BottomCapCm);
		}
	}
	else
	{
		// where a long sleeve ends (the arms lie along X)
		float SleeveEnd = 0.f;
		for (int32 P = 0; P < Num; ++P)
		{
			if (!Hangs[P] && Fore[P] > LooseForearm)
			{
				SleeveEnd = FMath::Max(SleeveEnd, FMath::Abs(Particles[P].X));
			}
		}
		for (int32 P = 0; P < Num; ++P)
		{
			if (Hangs[P])
			{
				continue;
			}
			float Limit = FMath::Min(Slope * Way[P], Settings.CapCm);
			const float Sleeve = FMath::Clamp((Up[P] + Fore[P] - LooseSleeveFrom) / LooseSleeveOver, 0.f, 1.f);
			Limit = FMath::Lerp(Limit, FMath::Min(Limit, Settings.SleeveCapCm), Sleeve);
			if (Up[P] > LooseUpperArm && Fore[P] < LooseUpperArmFore)
			{
				Limit = FMath::Min(Limit, Settings.UpperArmCm);
			}
			if (Fore[P] > LooseForearm && FMath::Abs(Particles[P].X) > SleeveEnd - LooseCuffBandCm)
			{
				Limit = FMath::Min(Limit, Settings.CuffCm);
			}
			OutLimits[P] = Limit;
		}
	}
	if (Settings.UnderCoatCm > 0.f && !Settings.Over.IsEmpty())
	{
		// (under a coat the cloth is kept short: the coat's own cloth stops at the garment as it was fitted, and what swung further came through it)
		TArray<FVector3f> Normals;
		LooseNormals(Triangles, Particles, Normals);
		TBitArray<> Covered;
		LooseCovered(Settings.Over, Particles, Normals, Covered);
		for (int32 P = 0; P < Num; ++P)
		{
			if (Covered[P] && !Hangs[P])
			{
				OutLimits[P] = FMath::Min(OutLimits[P], Settings.UnderCoatCm);
				++OutStats.UnderCoat;
			}
		}
	}
	for (int32 P = 0; P < Num; ++P)
	{
		if (Anchor[P] || Hangs[P])
		{
			OutLimits[P] = 0.f;
		}
		else
		{
			OutLimits[P] = FMath::Max(OutLimits[P], 0.f);
			OutStats.Unreached += Way[P] >= LooseFarCm ? 1 : 0;
		}
	}
	// (no limit more than Slope per cm above a neighbour's: a free particle beside a held one tears the render mesh drawn from them)
	LooseSpread(Pairs, Lengths, Slope, LooseSlopePasses, OutLimits);
	double Sum = 0.0;
	for (int32 P = 0; P < Num; ++P)
	{
		float& Limit = OutLimits[P];
		if (Hangs[P])
		{
			Limit = 0.f;
			continue;
		}
		if (Limit < LooseHeldUnder)
		{
			Limit = LooseHeldCm;
			++OutStats.Kinematic;
			continue;
		}
		if (Limit < LooseLeastCm)
		{
			Limit = LooseLeastCm;
			++OutStats.AtLeast;
		}
		++OutStats.Free;
		Sum += double(Limit);
		OutStats.MostCm = FMath::Max(OutStats.MostCm, Limit);
	}
	OutStats.MeanCm = OutStats.Free > 0 ? float(Sum / double(OutStats.Free)) : 0.f;
	return true;
}
