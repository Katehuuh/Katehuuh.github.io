// Follows Epic's own code or material graph step by step: under Epic's terms (the Unreal Engine EULA), not under this repository's MIT licence (LICENSE).
#include "MwhHairGroupSim.h"

namespace MwhHair
{
	namespace
	{
		constexpr float Pi = 3.14159265f;
		/** The Niagara groom systems' constants: stiffness scale (the asset's GPa value times this), air density and viscosity */
		constexpr float StiffnessUnit = 1e7f;
		constexpr float AirDensity = 1e-3f;
		constexpr float AirViscosity = 1e-6f;
		constexpr float SolverFps = 24.f;
		constexpr float GridPrecision = 1e4f;
		constexpr float MaxDistance = 1e8f;
		/** The nearest body's grid (FGroupSim::FNearestGrid): its cells' size in cm, the largest bounds it spans, the most cells it has (larger cells beyond), the fewest bodies it is
		 *  worth, and the margins of a cell's set of bodies (cm, and a share of the distances: the arithmetic's rounding) */
		constexpr float NearestCellSize = 3.f;
		constexpr float NearestMaxExtent = 1000.f;
		constexpr int32 NearestMaxCells = 8192;
		constexpr int32 NearestMinBodies = 16;
		constexpr float NearestMargin = 1e-3f;
		constexpr float NearestRelativeMargin = 4e-6f;
		/** How far a node moves within a frame before its nearest body is taken again, in cm (FSolverOverrides::bNearestPerStep; the face's spheres have
		 *  a radius of 3 cm at most) */
		constexpr float NearestAgainDistance = 0.5f;
		/** An edge longer than CaughtTimes its rest length and CaughtMore cm is held apart by something (hair at rest stays under it), and how deep in a
		 *  body a pose jump may leave a node for the collisions to push it out (cm; FSolverOverrides::MendAfter) */
		constexpr float CaughtTimes = 2.f;
		constexpr float CaughtMore = 1.f;
		constexpr float CarriedDepth = 1.f;
		/**
		 * The makeup's settled numbers (Docs/CYCLE3.md): a strand that a motion bends less than one MakeupLength long of this bend stiffness
		 * (GPa, the groom asset's unit) is softened to it, and keeps at least MakeupFloor of its own bend stiffness
		 */
		constexpr float MakeupStiffness = 0.1f;
		constexpr float MakeupFloor = 0.05f;
		/**
		 * The style force (FMwhHairStyle::bStyle): g of its pendulum and cantilever terms (cm/s2), the stiffest pull (1/s2: 8 Hz) and the least way
		 * from the scalp its stiffness is taken at (cm). A strand thrown off (bHome) is far when its lower half is HomeFar cm from its groomed
		 * place on the mean and slower than HomeSlow cm/s against it (HomeNear cm once it comes home), counted while the head's up axis is within
		 * HomeMostTilt of the felt gravity's line; after HomeAfter s it comes home over HomeRamp s: the cap of its pull grows by HomeCapGain times,
		 * and it may sink HomeDepth cm into the host's bodies
		 */
		constexpr float StyleGravity = 981.f;
		constexpr float StyleMostK = 2526.6187f;
		constexpr float StyleLeastArc = 0.2f;
		constexpr float HomeFar = 5.f;
		constexpr float HomeNear = 2.f;
		constexpr float HomeSlow = 20.f;
		constexpr float HomeMostTilt = 0.2f;
		constexpr float HomeAfter = 0.5f;
		constexpr float HomeRamp = 0.7f;
		constexpr float HomeCapGain = 3.f;
		constexpr float HomeDepth = 12.f;
		/** The support fades (FMwhHairStyle::bFade) for a node that rested within FadeNear cm (to FadeNear + FadeNearOver) of a body the host's capsules stand
		 *  in for, where the body as it is lies more than FMwhHairStyle::FadeGap cm (to FadeGap + FadeGapOver) farther off than that one */
		constexpr float FadeGapOver = 2.f;
		constexpr float FadeNear = 4.f;
		constexpr float FadeNearOver = 3.f;
		/** The trunk's share of a node's groomed place (FMwhHairStyle::Chest) is whole for a node groomed within ChestNear cm of its skin, none ChestNearOver cm farther */
		constexpr float ChestNear = 1.f;
		constexpr float ChestNearOver = 3.f;

		FORCEINLINE FVector3f Lerp(const FVector3f& A, const FVector3f& B, float Alpha) { return A + (B - A) * Alpha; }

		/** A point of the triangle and the triangle's frame, as the groom solver builds them from a root's barycentrics */
		void ProjectionTriangle(const FVector2f& Uv, const FVector3f& A, const FVector3f& B, const FVector3f& C, FVector3f& OutPosition, FQuat4f& OutRotation)
		{
			OutPosition = A * Uv.X + B * Uv.Y + C * (1.f - Uv.X - Uv.Y);
			FVector3f TangentU = B - A;
			FVector3f TangentV = C - A;
			const FVector3f Normal = FVector3f::CrossProduct(TangentU, TangentV).GetSafeNormal();
			TangentV = TangentV.GetSafeNormal();
			TangentU = FVector3f::CrossProduct(TangentV, Normal).GetSafeNormal();
			OutRotation = QuatFromAxes(TangentU, TangentV, Normal);
		}

		FORCEINLINE FVector3f TriangleLocal(const FVector3f& Position, const FQuat4f& Rotation, const FVector3f& World)
		{
			return UnrotateVectorByQuat(World - Position, Rotation);
		}

		FORCEINLINE FVector3f TriangleWorld(const FVector3f& Position, const FQuat4f& Rotation, const FVector3f& Local)
		{
			return RotateVectorByQuat(Local, Rotation) + Position;
		}

		/** Four affine maps side by side: the images of x, y and z, and of the origin */
		struct FWideAffine
		{
			FWide3 X, Y, Z, T;

			/** From four tables of 12 floats (one per lane; bSame: the four are the same table) */
			FORCEINLINE FWideAffine(const float* A, const float* B, const float* C, const float* D, bool bSame)
			{
				FWide Values[12];
				for (int32 Index = 0; Index < 12; ++Index)
				{
					Values[Index] = bSame ? FWide(A[Index]) : FWide::Make(A[Index], B[Index], C[Index], D[Index]);
				}
				X = FWide3(Values[0], Values[1], Values[2]);
				Y = FWide3(Values[3], Values[4], Values[5]);
				Z = FWide3(Values[6], Values[7], Values[8]);
				T = FWide3(Values[9], Values[10], Values[11]);
			}
			FORCEINLINE FWide3 Point(const FWide3& In) const { return X * In.X + Y * In.Y + Z * In.Z + T; }
			FORCEINLINE FWide3 Direction(const FWide3& In) const { return X * In.X + Y * In.Y + Z * In.Z; }
		};

		/** Splits a packet's time into the sections of a profile (does nothing without one) */
		struct FSectionClock
		{
			uint64* Cycles;
			uint64 Last;

			FORCEINLINE explicit FSectionClock(uint64* InCycles) : Cycles(InCycles), Last(InCycles ? FPlatformTime::Cycles64() : 0) {}
			FORCEINLINE void End(ESection Section)
			{
				if (Cycles)
				{
					const uint64 Now = FPlatformTime::Cycles64();
					Cycles[Section] += Now - Last;
					Last = Now;
				}
			}
		};

		/** sin(x) / x, good to 1e-6 for |x| below 2 (the angle a root turns in one frame) */
		FORCEINLINE FWide SinOverX(FWide X)
		{
			const FWide X2 = X * X;
			return FWide::One() + X2 * (FWide(-1.f / 6.f) + X2 * (FWide(1.f / 120.f) + X2 * (FWide(-1.f / 5040.f) + X2 * FWide(1.f / 362880.f))));
		}

		/** The angle between two unit quaternions as 4-vectors, B on A's side (what the solver's slerp works with) */
		FWide QuatAngle(const FWideQuat& A, FWideQuat& InOutB)
		{
			const FWide Cos = A.X * InOutB.X + A.Y * InOutB.Y + A.Z * InOutB.Z + A.W * InOutB.W;
			const FMask Same = Greater(Cos, FWide::Zero());
			InOutB = Select(Same, InOutB, FWideQuat(-InOutB.X, -InOutB.Y, -InOutB.Z, -InOutB.W));
			float Angles[4];
			for (int32 Lane = 0; Lane < 4; ++Lane)
			{
				const FQuat4f QA = A.Lane(Lane);
				const FQuat4f QB = InOutB.Lane(Lane);
				const float Minus = FMath::Sqrt(FMath::Square(QA.X - QB.X) + FMath::Square(QA.Y - QB.Y) + FMath::Square(QA.Z - QB.Z) + FMath::Square(QA.W - QB.W));
				const float Plus = FMath::Sqrt(FMath::Square(QA.X + QB.X) + FMath::Square(QA.Y + QB.Y) + FMath::Square(QA.Z + QB.Z) + FMath::Square(QA.W + QB.W));
				Angles[Lane] = 2.f * FMath::Atan2(Minus, Plus);
			}
			return FWide::Load(Angles);
		}

		/** The solver's slerp from A to B (already on A's side, Angle between them) */
		FORCEINLINE FWideQuat SlerpAngle(const FWideQuat& A, const FWideQuat& B, FWide Angle, FWide Alpha)
		{
			const FWide Rest = FWide::One() - Alpha;
			const FWide InvSinc = FWide::One() / SinOverX(Angle);
			const FWide ScaleA = SinOverX(Angle * Rest) * InvSinc * Rest;
			const FWide ScaleB = SinOverX(Angle * Alpha) * InvSinc * Alpha;
			const FWideQuat Sum(A.X * ScaleA + B.X * ScaleB, A.Y * ScaleA + B.Y * ScaleB, A.Z * ScaleA + B.Z * ScaleB, A.W * ScaleA + B.W * ScaleB);
			// (a shader's normalize: no guard)
			const FWide Inv = FWide::One() / Sqrt(Sum.X * Sum.X + Sum.Y * Sum.Y + Sum.Z * Sum.Z + Sum.W * Sum.W);
			return FWideQuat(Sum.X * Inv, Sum.Y * Inv, Sum.Z * Inv, Sum.W * Inv);
		}

		FORCEINLINE FWideQuat Slerp(const FWideQuat& A, FWideQuat B, FWide Alpha)
		{
			const FWide Angle = QuatAngle(A, B);
			return SlerpAngle(A, B, Angle, Alpha);
		}

		/** The transported frames of a strand's edges: node e's frame is node e-1's turned by the bend between their edges */
		FORCEINLINE void MaterialFrames(int32 S, const FWide3* P, FWideQuat* Q)
		{
			FWideQuat Frame = Q[0];
			FWide3 TangentNext = SafeNormalize(P[1] - P[0]);
			for (int32 Edge = 1; Edge < S - 1; ++Edge)
			{
				const FWide3 TangentPrev = TangentNext;
				TangentNext = SafeNormalize(P[Edge + 1] - P[Edge]);
				// (the product of two unit quaternions: not normalised again, which keeps this chain along the strand short)
				Frame = MultiplyQuat(FindQuatBetweenNormals(TangentPrev, TangentNext), Frame);
				Q[Edge] = Frame;
			}
		}
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Set-up

	bool FGroupSim::Init(const UMwhHairSimAsset& Asset, int32 InGroupIndex, int32 InNumContexts)
	{
		Group = &Asset.Groups[InGroupIndex];
		bRbfLocalSpace = Asset.bRbfLocalSpace;
		if (!Group->bEnableSimulation || !Group->HasGuides() || !Group->HasBinding())
		{
			return false;
		}
		S = FMath::Clamp(Group->StrandsSize, 4, MaxStrandSize);
		if (Group->BendScale.Num() < S || Group->StretchScale.Num() < S || Group->RadiusScale.Num() < S || Group->ThicknessScale.Num() < S)
		{
			return false;
		}
		NumStrands = Group->NumCurves;
		NumPackets = (NumStrands + WideCount - 1) / WideCount;

		for (int32 Node = 0; Node < S; ++Node)
		{
			Thickness[Node] = Group->StrandsThickness * Group->ThicknessScale[Node];
		}
		BuildRestNodes();

		const int32 NumWide = NumPackets * S;
		Position.Init(FWide3::Zero(), NumWide);
		Velocity.Init(FWide3::Zero(), NumWide);
		Orientation.Init(FWideQuat::Identity(), NumWide);
		AngularVelocity.Init(FWide3::Zero(), NumWide);
		GradientX.Init(FWide3::Zero(), NumWide);
		GradientY.Init(FWide3::Zero(), NumWide);
		GradientZ.Init(FWide3::Zero(), NumWide);
		RestLength.Init(FWide::Zero(), NumWide);
		RestDirection.Init(FWide3::Zero(), NumWide);
		RestRotation.Init(FWideQuat::Identity(), NumWide);
		RestDistanceToBodies.Init(FWide::Zero(), NumWide);
		RestDistanceToHost.Init(FWide(MaxDistance), NumWide);
		RestDistanceToOwn.Init(FWide(MaxDistance), NumWide);
		RestOrientationLocal.Init(FWideQuat::Identity(), NumWide);
		Closest.Init(INDEX_NONE, NumPackets * WideCount * S);
		StrandCaught.Init(0.f, NumStrands);
		GoalLocal.Init(FWide3::Zero(), NumWide);
		GoalArc.Init(FWide::Zero(), NumWide);
		GoalSupport.Init(FWide::One(), NumWide);
		GoalRoot.Init(FVector3f::ZeroVector, NumStrands);
		ChestElement.Init(INDEX_NONE, NumPackets * WideCount * S);
		ChestLocal.Init(FVector3f::ZeroVector, NumPackets * WideCount * S);
		ChestShare.Init(0.f, NumPackets * WideCount * S);
		ChestAny.Init(0, NumPackets);
		StrandFar.Init(0.f, NumStrands);

		// node masses: the strand's length split over the free edges, half an edge at each end
		Mass.Init(FWide::One(), NumWide);
		InertiaRadial.Init(FWide::One(), NumWide);
		InertiaAxial.Init(FWide::One(), NumWide);
		const int32 ReducedSize = S - 1;
		const float CoordScale = 1.f / (float(ReducedSize) - 1.f);
		for (int32 Packet = 0; Packet < NumPackets; ++Packet)
		{
			for (int32 Lane = 0; Lane < WideCount; ++Lane)
			{
				const int32 Strand = FMath::Min(Packet * WideCount + Lane, NumStrands - 1);
				float Length = 0.f;
				for (int32 Point = Group->CurveOffsets[Strand] + 1; Point < Group->CurveOffsets[Strand + 1]; ++Point)
				{
					Length += FVector3f::Dist(Group->RestPositions[Point], Group->RestPositions[Point - 1]);
				}
				const float EdgeLength = Length * CoordScale;
				for (int32 Node = 0; Node < S; ++Node)
				{
					const int32 Local = FMath::Max(0, Node - 1);
					const float EdgeScale = (Local == 0 || Local == ReducedSize - 1) ? 0.5f : 1.f;
					const float Radius = 0.5f * Thickness[Node];
					Mass[Packet * S + Node].SetLane(Lane, Group->StrandsDensity * EdgeLength * EdgeScale * Pi * Radius * Radius);
					// (the rods solver: the inertia of a whole edge as a thin cylinder)
					const float EdgeMass = Group->StrandsDensity * EdgeLength * Pi * Radius * Radius;
					InertiaRadial[Packet * S + Node].SetLane(Lane, EdgeMass * (3.f * Radius * Radius + EdgeLength * EdgeLength) / 12.f);
					InertiaAxial[Packet * S + Node].SetLane(Lane, EdgeMass * Radius * Radius * 0.5f);
				}
			}
		}

		MeasureStrands();
		bMakeupMade = false;
		OutPoints = Group->RestPositions;
		Scratch.SetNum(FMath::Clamp(InNumContexts, 1, 64));
		Grid.Size = FIntVector(FMath::Clamp(Group->GridDimension.X, 0, 50), FMath::Clamp(Group->GridDimension.Y, 0, 50), FMath::Clamp(Group->GridDimension.Z, 0, 50));
		const int32 GridValues = Grid.NumFaces() * 2;
		FaceSamples.Init(0.f, GridValues);
		for (FChunkScratch& Chunk : Scratch)
		{
			Chunk.Grid.Init(0, GridValues);
		}
		ResetCountdown = ResetFrames;
		return true;
	}

	void FGroupSim::BuildRestNodes()
	{
		const int32 ReducedSize = S - 1;
		const float CoordScale = 1.f / (float(ReducedSize) - 1.f);
		const float Beta = FMath::Clamp(1.f - Group->StrandsSmoothing, 0.f, 1.f);
		const float Gamma1 = 2.f * (1.f - Beta);
		const float Gamma2 = -(1.f - Beta) * (1.f - Beta);
		const float Gamma3 = Beta * Beta;

		RestNodes.SetNumUninitialized(NumStrands * S);
		RestNodeLocal.SetNumUninitialized(NumStrands * S);
		RestPointLocal.SetNumUninitialized(Group->NumPoints);
		RestTriangles.SetNumUninitialized(NumStrands);
		PointNode.SetNumUninitialized(Group->NumPoints);
		PointAlpha.SetNumUninitialized(Group->NumPoints);
		PhiStride = Group->HasRbf() ? Align(Group->SampleCount + 4, 4) : 0;
		RootPhi.Init(0.f, NumStrands * 2 * PhiStride);

		FVector3f Raw[MaxStrandSize];
		for (int32 Strand = 0; Strand < NumStrands; ++Strand)
		{
			const FVector3f* Points = &Group->RestPositions[Group->CurveOffsets[Strand]];
			const int32 PointCount = Group->CurveOffsets[Strand + 1] - Group->CurveOffsets[Strand];
			const int32 LastSegment = FMath::Max(PointCount - 1, 1);
			auto PointAt = [Points, PointCount](int32 Index) { return Points[FMath::Clamp(Index, 0, PointCount - 1)]; };
			float StrandLength = 0.f;
			for (int32 Point = 1; Point < PointCount; ++Point)
			{
				StrandLength += FVector3f::Dist(Points[Point], Points[Point - 1]);
			}
			// the nodes: node 0 one edge behind the root along the root's direction, node 1 at the root, the others at
			// even steps of the point index along the guide
			for (int32 Node = 0; Node < S; ++Node)
			{
				const int32 Local = FMath::Max(0, Node - 1);
				const float NodePoint = float(Local) * CoordScale * float(LastSegment);
				const int32 PointPrev = Local == 0 ? 0 : (Local == ReducedSize - 1 ? LastSegment - 1 : FMath::FloorToInt32(NodePoint));
				if (Node == 0)
				{
					const float FirstPoint = CoordScale * float(LastSegment);
					const int32 FirstPrev = FMath::FloorToInt32(FirstPoint);
					const float FirstAlpha = FirstPoint - float(FirstPrev);
					const FVector3f FirstPosition = PointAt(FirstPrev) * (1.f - FirstAlpha) + PointAt(PointPrev + 1) * FirstAlpha;
					const FVector3f Direction = (FirstPosition - Points[0]).GetSafeNormal();
					Raw[Node] = PointAt(PointPrev) - Direction * (StrandLength * CoordScale);
				}
				else
				{
					const float Alpha = NodePoint - float(PointPrev);
					Raw[Node] = PointAt(PointPrev) * (1.f - Alpha) + PointAt(PointPrev + 1) * Alpha;
				}
			}
			// the group's smoothing of the node polyline (a filter on its edges, from the root on)
			FVector3f* Nodes = &RestNodes[Strand * S];
			FVector3f DirM1 = Raw[1] - Raw[0];
			FVector3f DirM2 = DirM1;
			Nodes[0] = Raw[0];
			for (int32 Node = 0; Node < S - 1; ++Node)
			{
				const FVector3f DirM3 = Raw[Node + 1] - Raw[Node];
				const FVector3f Dir = DirM1 * Gamma1 + DirM2 * Gamma2 + DirM3 * Gamma3;
				Nodes[Node + 1] = Nodes[Node] + Dir;
				DirM2 = DirM1;
				DirM1 = Dir;
			}

			// the rest root triangle's frame, and everything of the strand at rest in that frame
			const int32 Triangle = Group->RootTriangle[Strand];
			FStrandFrame& Frame = RestTriangles[Strand];
			ProjectionTriangle(Group->RootBarycentric[Strand], Group->RestTrianglePositions[Triangle * 3], Group->RestTrianglePositions[Triangle * 3 + 1],
				Group->RestTrianglePositions[Triangle * 3 + 2], Frame.TrianglePosition, Frame.TriangleRotation);
			for (int32 Node = 0; Node < S; ++Node)
			{
				RestNodeLocal[Strand * S + Node] = TriangleLocal(Frame.TrianglePosition, Frame.TriangleRotation, Nodes[Node]);
			}
			for (int32 Point = 0; Point < PointCount; ++Point)
			{
				const int32 Global = Group->CurveOffsets[Strand] + Point;
				RestPointLocal[Global] = TriangleLocal(Frame.TrianglePosition, Frame.TriangleRotation, Points[Point]);
				// which two nodes move the point: the root node is 0 here (node 1 of the strand)
				const float Coord = PointCount > 1 ? float(Point) / (float(PointCount) - 1.f) : 0.f;
				const float PointNodeCoord = Coord * (float(ReducedSize) - 1.f);
				const int32 NodePrev = Point == 0 ? 0 : (Point == PointCount - 1 ? ReducedSize - 2 : FMath::FloorToInt32(PointNodeCoord));
				PointNode[Global] = uint8(FMath::Clamp(NodePrev, 0, ReducedSize - 2));
				PointAlpha[Global] = PointNodeCoord - float(NodePrev);
			}
			// the RBF basis of the two kinematic nodes
			for (int32 Node = 0; Node < 2 && PhiStride > 0; ++Node)
			{
				float* Phi = &RootPhi[(Strand * 2 + Node) * PhiStride];
				const FVector3f Rest = Nodes[Node];
				for (int32 Sample = 0; Sample < Group->SampleCount; ++Sample)
				{
					const FVector3f Delta = Rest - Group->RestSamplePositions[Sample];
					Phi[Sample] = FMath::Sqrt(FVector3f::DotProduct(Delta, Delta) + 1.f);
				}
				const FVector3f Offset = bRbfLocalSpace ? Group->RestSamplePositions[0] : FVector3f::ZeroVector;
				Phi[Group->SampleCount] = 1.f;
				Phi[Group->SampleCount + 1] = Rest.X - Offset.X;
				Phi[Group->SampleCount + 2] = Rest.Y - Offset.Y;
				Phi[Group->SampleCount + 3] = Rest.Z - Offset.Z;
			}
		}
	}

	// -----------------------------------------------------------------------------------------------------------------
	// The binding's fit of the guides to the target mesh (RBF) and the root triangles

	void FGroupSim::ComputeRbfWeights(TConstArrayView<FVector3f> Tracked, FRbfFit& Out) const
	{
		if (PhiStride == 0)
		{
			return;
		}
		const int32 Count = Group->SampleCount;
		Out.RestOffset = bRbfLocalSpace ? Group->RestSamplePositions[0] : FVector3f::ZeroVector;
		Out.DeformedOffset = bRbfLocalSpace ? Tracked[Group->SampleVertices[0]] : FVector3f::ZeroVector;
		// how far each sample moved from its rest position
		TArray<FVector3f, TInlineAllocator<128>> Moved;
		Moved.SetNumUninitialized(Count);
		for (int32 Sample = 0; Sample < Count; ++Sample)
		{
			Moved[Sample] = (Tracked[Group->SampleVertices[Sample]] - Out.DeformedOffset) - (Group->RestSamplePositions[Sample] - Out.RestOffset);
		}
		// the weights: the binding's inverse matrix (SampleCount + 4 square) times the samples' moves
		const int32 Entries = Count + 4;
		for (TArray<float>& Axis : Out.Weights)
		{
			Axis.Init(0.f, PhiStride);
		}
		for (int32 Entry = 0; Entry < Entries; ++Entry)
		{
			const float* Row = &Group->InterpolationWeights[Entry * Entries];
			FVector3f Sum = FVector3f::ZeroVector;
			for (int32 Sample = 0; Sample < Count; ++Sample)
			{
				Sum += Moved[Sample] * Row[Sample];
			}
			Out.Weights[0][Entry] = Sum.X;
			Out.Weights[1][Entry] = Sum.Y;
			Out.Weights[2][Entry] = Sum.Z;
		}
	}

	FVector3f FGroupSim::EvalRbf(const FRbfFit& Fit, const FVector3f& RestPoint, const float* PhiRow) const
	{
		if (PhiStride == 0)
		{
			return RestPoint;
		}
		// (rows and weights are zero filled to a multiple of four)
		VectorRegister4Float SumX = VectorZeroFloat();
		VectorRegister4Float SumY = VectorZeroFloat();
		VectorRegister4Float SumZ = VectorZeroFloat();
		const float* WeightsX = Fit.Weights[0].GetData();
		const float* WeightsY = Fit.Weights[1].GetData();
		const float* WeightsZ = Fit.Weights[2].GetData();
		for (int32 Entry = 0; Entry < PhiStride; Entry += 4)
		{
			const VectorRegister4Float Phi = VectorLoad(PhiRow + Entry);
			SumX = VectorMultiplyAdd(Phi, VectorLoad(WeightsX + Entry), SumX);
			SumY = VectorMultiplyAdd(Phi, VectorLoad(WeightsY + Entry), SumY);
			SumZ = VectorMultiplyAdd(Phi, VectorLoad(WeightsZ + Entry), SumZ);
		}
		alignas(16) float X[4];
		alignas(16) float Y[4];
		alignas(16) float Z[4];
		VectorStoreAligned(SumX, X);
		VectorStoreAligned(SumY, Y);
		VectorStoreAligned(SumZ, Z);
		return RestPoint - Fit.RestOffset + FVector3f(X[0] + X[1] + X[2] + X[3], Y[0] + Y[1] + Y[2] + Y[3], Z[0] + Z[1] + Z[2] + Z[3]) + Fit.DeformedOffset;
	}

	FVector3f FGroupSim::EvalRbfDirect(const FRbfFit& Fit, const FVector3f& RestPoint) const
	{
		if (PhiStride == 0)
		{
			return RestPoint;
		}
		const int32 Count = Group->SampleCount;
		FVector3f Point = RestPoint - Fit.RestOffset;
		auto Weight = [&Fit](int32 Entry) { return FVector3f(Fit.Weights[0][Entry], Fit.Weights[1][Entry], Fit.Weights[2][Entry]); };
		for (int32 Sample = 0; Sample < Count; ++Sample)
		{
			const FVector3f Delta = RestPoint - Group->RestSamplePositions[Sample];
			Point += Weight(Sample) * FMath::Sqrt(FVector3f::DotProduct(Delta, Delta) + 1.f);
		}
		Point += Weight(Count);
		Point += Weight(Count + 1) * (RestPoint.X - Fit.RestOffset.X);
		Point += Weight(Count + 2) * (RestPoint.Y - Fit.RestOffset.Y);
		Point += Weight(Count + 3) * (RestPoint.Z - Fit.RestOffset.Z);
		return Point + Fit.DeformedOffset;
	}

	FGroupSim::FStrandFrame FGroupSim::DeformedTriangle(int32 Strand, TConstArrayView<FVector3f> Tracked) const
	{
		const FIntVector& Corners = Group->TriangleVertices[Group->RootTriangle[Strand]];
		FStrandFrame Frame;
		ProjectionTriangle(Group->RootBarycentric[Strand], Tracked[Corners.X], Tracked[Corners.Y], Tracked[Corners.Z],
			Frame.TrianglePosition, Frame.TriangleRotation);
		return Frame;
	}

	void FGroupSim::ComputeKinematicPoints(const FFramePose& Pose, TArray<FVector3f>& Out) const
	{
		// (uses the weights of the frame begun: call between BeginFrame and the next one)
		Out.SetNumUninitialized(Group->NumPoints);
		for (int32 Point = 0; Point < Group->NumPoints; ++Point)
		{
			Out[Point] = EvalRbfDirect(PoseFit, Group->RestPositions[Point]);
		}
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Collision bodies

	float FGroupSim::ElementDistance(const FCollisionElement& Element, const FVector3f& Local, FVector3f& OutPosition, FVector3f& OutNormal) const
	{
		if (Element.Type == FCollisionElement::Box)
		{
			const FVector3f Half = Element.Extent * 0.5f;
			const FVector3f Delta = Local.GetAbs() - Half;
			const int32 Axis = (Delta.X > Delta.Y && Delta.X > Delta.Z) ? 0 : (Delta.Y > Delta.Z ? 1 : 2);
			const float Outside = FVector3f(FMath::Max(Delta.X, 0.f), FMath::Max(Delta.Y, 0.f), FMath::Max(Delta.Z, 0.f)).Size();
			const float Distance = Outside + FMath::Min(Delta[Axis], 0.f);
			if (Distance <= 0.f)
			{
				const bool bNegative = Local[Axis] < 0.f;
				OutPosition = Local;
				OutNormal = FVector3f::ZeroVector;
				OutPosition[Axis] = bNegative ? -Half[Axis] : Half[Axis];
				OutNormal[Axis] = bNegative ? -1.f : 1.f;
			}
			else
			{
				OutPosition = FVector3f(FMath::Clamp(Local.X, -Half.X, Half.X), FMath::Clamp(Local.Y, -Half.Y, Half.Y), FMath::Clamp(Local.Z, -Half.Z, Half.Z));
				OutNormal = (Local - OutPosition) / Outside;
			}
			return Distance;
		}
		// a sphere, or a capsule as the sphere around the nearest point of its axis
		FVector3f Center = FVector3f::ZeroVector;
		if (Element.Type == FCollisionElement::Capsule)
		{
			const float HalfLength = 0.5f * Element.Extent.Y;
			Center.Z = FMath::Clamp(Local.Z, -HalfLength, HalfLength);
		}
		const FVector3f Delta = Local - Center;
		const float Length = Delta.Size();
		const float Distance = Length - Element.Extent.X;
		OutNormal = Length > 1e-8f ? Delta / Length : FVector3f::ZeroVector;
		OutPosition = Local - OutNormal * Distance;
		return Distance;
	}

	void FGroupSim::BuildElementTables(const FFramePose& Pose)
	{
		const int32 Count = Pose.Elements.Num();
		const int32 Steps = FMath::Max(NumSteps, 1);
		ElementInverse.SetNumUninitialized(Count * 12);
		ElementRate.SetNumUninitialized(Count * 12);
		ElementStep.SetNumUninitialized(Steps * Count * 24);
		ElementShape.SetNumUninitialized(Count);
		bAnyBox = false;
		bAnySkin = false;
		// (the engine's matrices turn a row vector: their rows are the images of x, y, z and of the origin)
		auto Rows = [](const FMatrix44f& Matrix, float* Out)
		{
			for (int32 Row = 0; Row < 4; ++Row)
			{
				Out[Row * 3] = Matrix.M[Row][0];
				Out[Row * 3 + 1] = Matrix.M[Row][1];
				Out[Row * 3 + 2] = Matrix.M[Row][2];
			}
		};
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const FCollisionElement& Element = Pose.Elements[Index];
			float Forward[2][12];
			float Inverse[2][12];
			Rows(Element.Previous.ToMatrixWithScale(), Forward[0]);
			Rows(Element.Current.ToMatrixWithScale(), Forward[1]);
			Rows(Element.Previous.ToInverseMatrixWithScale(), Inverse[0]);
			Rows(Element.Current.ToInverseMatrixWithScale(), Inverse[1]);
			for (int32 Value = 0; Value < 12; ++Value)
			{
				ElementInverse[Index * 12 + Value] = Inverse[1][Value];
				ElementRate[Index * 12 + Value] = (Forward[1][Value] - Forward[0][Value]) / DeltaTime;
			}
			// where the body is at the end of each sub-step: between its last frame's place and this frame's
			for (int32 Step = 0; Step < Steps; ++Step)
			{
				const float Alpha = (float(Step + 1) * StepTime + TimeOffset) / DeltaTime;
				float* Out = &ElementStep[(Step * Count + Index) * 24];
				for (int32 Value = 0; Value < 12; ++Value)
				{
					Out[Value] = Inverse[0][Value] + (Inverse[1][Value] - Inverse[0][Value]) * Alpha;
					Out[12 + Value] = Forward[0][Value] + (Forward[1][Value] - Forward[0][Value]) * Alpha;
				}
			}
			if (Element.Type == FCollisionElement::Box)
			{
				ElementShape[Index] = FVector4f(Element.Extent.X * 0.5f, Element.Extent.Y * 0.5f, Element.Extent.Z * 0.5f, 1.f);
				bAnyBox = true;
			}
			else
			{
				ElementShape[Index] = FVector4f(Element.Type == FCollisionElement::Capsule ? Element.Extent.Y * 0.5f : 0.f, Element.Extent.X, Element.bSkin && !Element.bOff ? 1.f : 0.f, 0.f);
				bAnySkin |= Element.bSkin && !Element.bOff;
			}
		}
	}

	FORCEINLINE FWide FGroupSim::WideElementDistance(int32 Index, const FWide3& Where) const
	{
		const float* Map = &ElementInverse[Index * 12];
		const FWide3 Local(
			Where.X * Map[0] + Where.Y * Map[3] + Where.Z * Map[6] + FWide(Map[9]),
			Where.X * Map[1] + Where.Y * Map[4] + Where.Z * Map[7] + FWide(Map[10]),
			Where.X * Map[2] + Where.Y * Map[5] + Where.Z * Map[8] + FWide(Map[11]));
		const FVector4f& Shape = ElementShape[Index];
		if (Shape.W != 0.f)
		{
			const FWide3 Delta(Abs(Local.X) - FWide(Shape.X), Abs(Local.Y) - FWide(Shape.Y), Abs(Local.Z) - FWide(Shape.Z));
			const FWide3 Outside(Max(Delta.X, FWide::Zero()), Max(Delta.Y, FWide::Zero()), Max(Delta.Z, FWide::Zero()));
			return Length(Outside) + Min(Max(Delta.X, Max(Delta.Y, Delta.Z)), FWide::Zero());
		}
		// a sphere, or a capsule as the sphere around the nearest point of its axis
		const FWide CenterZ = Min(Max(Local.Z, FWide(-Shape.X)), FWide(Shape.X));
		return Length(FWide3(Local.X, Local.Y, Local.Z - CenterZ)) - FWide(Shape.Y);
	}

	void FGroupSim::PrepareNearestGrid(const FFramePose& Pose)
	{
		NearestGrid.bValid = false;
		const int32 Count = Pose.Elements.Num();
		// (the nodes' bounds are those the last frame left: while the solver resets, when the nodes are set to their targets, some may be out of them
		// and are tested against every body)
		if (!Overrides.bNearestGrid || Count < NearestMinBodies || !BoundsPrev.IsValid || (bFrameReset && !Overrides.bResetOnce))
		{
			return;
		}
		const FVector3f Extent = BoundsPrev.Max - BoundsPrev.Min;
		// (bounds no hair has: a node that left for good)
		if (!FMath::IsFinite(Extent.X + Extent.Y + Extent.Z) || Extent.GetMax() > NearestMaxExtent)
		{
			return;
		}
		// cubic cells, a cell of margin all round; larger cells when the bounds would take more than the most the grid has
		float Cell = NearestCellSize;
		FIntVector Size;
		for (;;)
		{
			Size = FIntVector(FMath::CeilToInt32(Extent.X / Cell) + 2, FMath::CeilToInt32(Extent.Y / Cell) + 2, FMath::CeilToInt32(Extent.Z / Cell) + 2);
			// (four cells in a row along X are filled at once)
			Size.X = Align(Size.X, WideCount);
			if (int64(Size.X) * Size.Y * Size.Z <= NearestMaxCells)
			{
				break;
			}
			Cell *= 1.25f;
		}
		NearestGrid.Cell = Cell;
		NearestGrid.InvCell = 1.f / Cell;
		NearestGrid.Origin = BoundsPrev.Min - FVector3f(Cell);
		NearestGrid.Size = Size;
		NearestGrid.Words = (Count + 63) / 64;
		const int32 NumCells = Size.X * Size.Y * Size.Z;
		NearestState.SetNumUninitialized(NumCells / WideCount, EAllowShrinking::No);
		FMemory::Memzero(NearestState.GetData(), NearestState.Num());
		// (a row's bits are written before its state says so: nothing of the last frame's is read)
		NearestBits.SetNumUninitialized(NumCells * NearestGrid.Words, EAllowShrinking::No);
		// how much a body's distance changes at most per cm a point moves: 1 over the smallest scale of its map (1 without a scale)
		ElementStretch.SetNumUninitialized(Count, EAllowShrinking::No);
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const float* Map = &ElementInverse[Index * 12];
			float Largest = 0.f;
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				Largest = FMath::Max(Largest, FMath::Square(Map[Axis]) + FMath::Square(Map[3 + Axis]) + FMath::Square(Map[6 + Axis]));
			}
			ElementStretch[Index] = FMath::Sqrt(Largest);
		}
		for (FChunkScratch& Context : Scratch)
		{
			Context.BodyDistances.SetNumUninitialized(Count * WideCount, EAllowShrinking::No);
		}
		NearestGrid.bValid = true;
	}

	void FGroupSim::FillNearestCells(int32 Row, FChunkScratch& Chunk) const
	{
		// The four cells' centres against every body. A body can be the nearest one of a point p of a cell (centre c, half diagonal r) only if
		// its distance at c less r times its stretch is no more than the least, over the bodies, of the distance at c plus r times the stretch:
		// a body's distance at p is within r times its stretch of its distance at c. A margin covers the arithmetic's rounding.
		const FNearestGrid& G = NearestGrid;
		const int32 FirstCell = Row * WideCount;
		const int32 X = FirstCell % G.Size.X;
		const int32 Y = (FirstCell / G.Size.X) % G.Size.Y;
		const int32 Z = FirstCell / (G.Size.X * G.Size.Y);
		const FWide3 Centre(FWide::Make(float(X) + 0.5f, float(X) + 1.5f, float(X) + 2.5f, float(X) + 3.5f) * G.Cell + FWide(G.Origin.X),
			FWide(G.Origin.Y + (float(Y) + 0.5f) * G.Cell), FWide(G.Origin.Z + (float(Z) + 0.5f) * G.Cell));
		const float Reach = 0.5f * UE_SQRT_3 * G.Cell;
		const int32 Count = ElementStretch.Num();
		float* Distances = Chunk.BodyDistances.GetData();
		// (with the skin's spheres first, FSolverOverrides::bSkinKeepsOut: the same among the skin's spheres alone, where a point of the cell can be
		// inside one of them)
		const bool bSkinFirst = Overrides.bSkinKeepsOut && bAnySkin;
		FWide Least(MaxDistance), LeastSkin(MaxDistance), LowestSkin(MaxDistance);
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const FWide Distance = WideElementDistance(Index, Centre);
			Distance.Store(Distances + Index * WideCount);
			const FWide Slack(Reach * ElementStretch[Index]);
			Least = Min(Least, Distance + Slack);
			if (bSkinFirst && IsSkinElement(Index))
			{
				LeastSkin = Min(LeastSkin, Distance + Slack);
				LowestSkin = Min(LowestSkin, Distance - Slack);
			}
		}
		alignas(16) float Limit[WideCount];
		alignas(16) float LimitSkin[WideCount];
		alignas(16) float InsideSkin[WideCount];
		VectorStoreAligned(Least.V, Limit);
		VectorStoreAligned(LeastSkin.V, LimitSkin);
		VectorStoreAligned(LowestSkin.V, InsideSkin);
		uint64* Bits = &NearestBits[FirstCell * G.Words];
		FMemory::Memzero(Bits, WideCount * G.Words * sizeof(uint64));
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const float Slack = Reach * ElementStretch[Index];
			for (int32 Lane = 0; Lane < WideCount; ++Lane)
			{
				const float Distance = Distances[Index * WideCount + Lane];
				const bool bNearest = Distance - Slack <= Limit[Lane] + NearestMargin + NearestRelativeMargin * (FMath::Abs(Distance) + FMath::Abs(Limit[Lane]));
				const bool bNearestSkin = bSkinFirst && IsSkinElement(Index) && InsideSkin[Lane] <= NearestMargin
					&& Distance - Slack <= LimitSkin[Lane] + NearestMargin + NearestRelativeMargin * (FMath::Abs(Distance) + FMath::Abs(LimitSkin[Lane]));
				if (bNearest || bNearestSkin)
				{
					Bits[Lane * G.Words + (Index >> 6)] |= uint64(1) << (Index & 63);
				}
			}
		}
	}

	void FGroupSim::ClosestElements(const FWide3& Where, const FFramePose& Pose, FChunkScratch& Chunk, int32* OutLanes) const
	{
		// spheres, then capsules, then boxes: the first of equally near bodies wins
		FWide MinDistance(MaxDistance);
		FWide Best(-1.f);
		// (and the nearest of the skin's spheres apart: a node inside one of them has that one as its body, FSolverOverrides::bSkinKeepsOut)
		const bool bSkinFirst = Overrides.bSkinKeepsOut && bAnySkin;
		FWide MinSkin(MaxDistance);
		FWide BestSkin(-1.f);
		auto Test = [&](int32 Index)
		{
			const FWide Distance = WideElementDistance(Index, Where);
			const FMask Nearer = Less(Distance, MinDistance);
			MinDistance = Select(Nearer, Distance, MinDistance);
			Best = Select(Nearer, FWide(float(Index)), Best);
			if (bSkinFirst && IsSkinElement(Index))
			{
				const FMask NearerSkin = Less(Distance, MinSkin);
				MinSkin = Select(NearerSkin, Distance, MinSkin);
				BestSkin = Select(NearerSkin, FWide(float(Index)), BestSkin);
			}
		};
		// The bodies to test: with the grid, those of the four nodes' cells (a body that is not of a node's cell is farther from the node than its
		// nearest one, so testing it for the others' sake changes nothing: the same body wins as when every body is tested)
		static constexpr int32 MaxWords = 16;
		uint64 Bodies[MaxWords];
		bool bEvery = !NearestGrid.bValid || NearestGrid.Words > MaxWords;
		if (!bEvery)
		{
			const FNearestGrid& G = NearestGrid;
			alignas(16) float Cells[3][WideCount];
			VectorStoreAligned(((Where.X - FWide(G.Origin.X)) * G.InvCell).V, Cells[0]);
			VectorStoreAligned(((Where.Y - FWide(G.Origin.Y)) * G.InvCell).V, Cells[1]);
			VectorStoreAligned(((Where.Z - FWide(G.Origin.Z)) * G.InvCell).V, Cells[2]);
			FMemory::Memzero(Bodies, G.Words * sizeof(uint64));
			for (int32 Lane = 0; Lane < WideCount && !bEvery; ++Lane)
			{
				// (a node off the grid, or not a number: every body, as without the grid)
				const float X = Cells[0][Lane], Y = Cells[1][Lane], Z = Cells[2][Lane];
				if (!(X >= 0.f && Y >= 0.f && Z >= 0.f && X < float(G.Size.X) && Y < float(G.Size.Y) && Z < float(G.Size.Z)))
				{
					bEvery = true;
					break;
				}
				const int32 Cell = (int32(Z) * G.Size.Y + int32(Y)) * G.Size.X + int32(X);
				const int32 Row = Cell / WideCount;
				volatile int8* State = &NearestState[Row];
				if (FPlatformAtomics::AtomicRead(State) != NearestFilled)
				{
					// the first node here this frame fills the row; one that finds another task at it tests every body
					if (FPlatformAtomics::InterlockedCompareExchange(State, NearestFilling, NearestEmpty) != NearestEmpty)
					{
						bEvery = true;
						break;
					}
					FillNearestCells(Row, Chunk);
					FPlatformAtomics::AtomicStore(State, NearestFilled);
				}
				const uint64* Bits = &NearestBits[Cell * G.Words];
				for (int32 Word = 0; Word < G.Words; ++Word)
				{
					Bodies[Word] |= Bits[Word];
				}
			}
		}
		auto Visit = [&](int32 Begin, int32 End)
		{
			if (bEvery)
			{
				for (int32 Index = Begin; Index < End; ++Index)
				{
					Test(Index);
				}
				return;
			}
			for (int32 Word = Begin >> 6; Word <= (End - 1) >> 6 && Begin < End; ++Word)
			{
				uint64 Left = Bodies[Word];
				// (the bits of this kind's bodies only)
				if (Word == Begin >> 6)
				{
					Left &= ~uint64(0) << (Begin & 63);
				}
				if (Word == (End - 1) >> 6 && (End & 63) != 0)
				{
					Left &= ~uint64(0) >> (64 - (End & 63));
				}
				while (Left != 0)
				{
					Test(Word * 64 + int32(FMath::CountTrailingZeros64(Left)));
					Left &= Left - 1;
				}
			}
		};
		Visit(Pose.NumBoxes, Pose.NumBoxes + Pose.NumSpheres);
		Visit(Pose.NumBoxes + Pose.NumSpheres, Pose.Elements.Num());
		Visit(0, Pose.NumBoxes);
		if (bSkinFirst)
		{
			// A node inside the skin has the skin as its body, whatever body it is deeper in: a capsule under the skin, in which the node keeps
			// a depth, would hold it there
			Best = Select(Less(MinSkin, FWide::Zero()), BestSkin, Best);
		}
		alignas(16) float Lanes[4];
		VectorStoreAligned(Best.V, Lanes);
		for (int32 Lane = 0; Lane < WideCount; ++Lane)
		{
			OutLanes[Lane] = int32(Lanes[Lane]);
		}
	}

	float FGroupSim::RestDistance(const FVector3f& RestPosition, const FFramePose& Pose, bool bHost) const
	{
		float MinDistance = MaxDistance;
		bool bInSkin = false;
		FVector3f ClosestPosition, ClosestNormal;
		for (const FCollisionElement& Element : Pose.Elements)
		{
			if (Element.bHost != bHost || Element.bOff || Element.bOwnRest)
			{
				continue;
			}
			const float Distance = ElementDistance(Element, Element.Rest.InverseTransformPosition(RestPosition), ClosestPosition, ClosestNormal);
			MinDistance = FMath::Min(MinDistance, FMath::Max(Distance, -Element.MaxRestDepth));
			bInSkin |= Element.bSkin && Distance < 0.f;
		}
		return Pose.Elements.IsEmpty() ? 0.f : (bInSkin ? 0.f : MinDistance);
	}

	float FGroupSim::RestDistanceToReplaced(const FVector3f& RestPosition, const FFramePose& Pose) const
	{
		float MinDistance = MaxDistance;
		FVector3f ClosestPosition, ClosestNormal;
		for (int32 Index = 0; Index < Pose.Elements.Num() - Pose.NumHost; ++Index)
		{
			const FCollisionElement& Element = Pose.Elements[Index];
			if (Element.bOff)
			{
				MinDistance = FMath::Min(MinDistance, ElementDistance(Element, Element.Rest.InverseTransformPosition(RestPosition), ClosestPosition, ClosestNormal));
			}
		}
		return MinDistance;
	}

	// -----------------------------------------------------------------------------------------------------------------
	// The velocity grid: a staggered grid over the hair volume. Each frame the strands write their mass and momentum into
	// it; the next frame every free node takes the grid's velocity at its place, weighted by the group's strands viscosity.

	bool FGroupSim::GridPlace(const FVector3f& GridPosition, float InvLength, FGridPlace& Out) const
	{
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			const float Coordinate = GridPosition[Axis] * InvLength;
			if (!(Coordinate > -1.0e6f && Coordinate < 1.0e6f))
			{
				return false;
			}
			for (int32 Variant = 0; Variant < 2; ++Variant)
			{
				// (the floor, from a conversion to an integer: one instruction on every platform)
				const float Value = Coordinate - 0.5f * float(Variant);
				int32 Base = int32(Value);
				Base -= float(Base) > Value ? 1 : 0;
				Out.Base[Axis][Variant] = Base;
				Out.Fraction[Axis][Variant] = Value - float(Base);
			}
		}
		return true;
	}

	void FGroupSim::SplatGrid(FChunkScratch& Chunk, const FVector3f& ParticlePosition, float ParticleMass, const FVector3f& ParticleVelocity, const FVector3f Gradient[3]) const
	{
		if (!FMath::IsFinite(ParticlePosition.X + ParticlePosition.Y + ParticlePosition.Z + ParticleVelocity.X + ParticleVelocity.Y + ParticleVelocity.Z))
		{
			return;
		}
		FGridPlace Place;
		if (!GridPlace(ParticlePosition - BuildOrigin, 1.f / BuildLength, Place))
		{
			return;
		}
		int32* GridData = Chunk.Grid.GetData();
		const int32 StrideY = Grid.Size.Z + 1;
		const int32 StrideX = (Grid.Size.Y + 1) * StrideY;
		const float MassFixed = ParticleMass * GridPrecision;
		for (int32 Component = 0; Component < 3; ++Component)
		{
			// a component lives on the faces across its own axis (and half a cell in along the two others): one more of
			// them along that axis
			const int32 OnX = Component == 0 ? 0 : 1, OnY = Component == 1 ? 0 : 1, OnZ = Component == 2 ? 0 : 1;
			const int32 BaseX = Place.Base[0][OnX], BaseY = Place.Base[1][OnY], BaseZ = Place.Base[2][OnZ];
			const float FractionX = Place.Fraction[0][OnX], FractionY = Place.Fraction[1][OnY], FractionZ = Place.Fraction[2][OnZ];
			const int32 LimitX = Grid.Size.X + 1 - OnX, LimitY = Grid.Size.Y + 1 - OnY, LimitZ = Grid.Size.Z + 1 - OnZ;
			const float WeightX[2] = { 1.f - FractionX, FractionX };
			const float WeightY[2] = { 1.f - FractionY, FractionY };
			const float WeightZ[2] = { 1.f - FractionZ, FractionZ };
			// (per cell: a face's momentum is the particle's carried to the face along the velocity gradient)
			const float Momentum = ParticleVelocity[Component] * ParticleMass;
			const FVector3f MomentumGradient = Gradient[Component] * (ParticleMass * BuildLength);
			const float AtBase = Momentum - (MomentumGradient.X * FractionX + MomentumGradient.Y * FractionY + MomentumGradient.Z * FractionZ);
			if (BaseX >= 0 && BaseX + 1 < LimitX && BaseY >= 0 && BaseY + 1 < LimitY && BaseZ >= 0 && BaseZ + 1 < LimitZ)
			{
				// all eight faces exist: the two along z lie side by side (mass, momentum, mass, momentum)
				int32* Corner = GridData + 2 * Grid.Face(BaseX, BaseY, BaseZ, Component);
				Chunk.Written.Add(Component, FIntVector(BaseX, BaseY, BaseZ), FIntVector(BaseX + 1, BaseY + 1, BaseZ + 1));
				for (int32 I = 0; I < 2; ++I)
				{
					for (int32 J = 0; J < 2; ++J)
					{
						const float FaceMomentum = (AtBase + (I ? MomentumGradient.X : 0.f) + (J ? MomentumGradient.Y : 0.f)) * GridPrecision;
						const float Weight = WeightX[I] * WeightY[J];
						const float Weight0 = Weight * WeightZ[0];
						const float Weight1 = Weight * WeightZ[1];
						int32* Pair = Corner + 2 * (I * StrideX + J * StrideY);
						Pair[0] += int32(MassFixed * Weight0);
						Pair[1] += int32(FaceMomentum * Weight0);
						Pair[2] += int32(MassFixed * Weight1);
						Pair[3] += int32((FaceMomentum + MomentumGradient.Z * GridPrecision) * Weight1);
					}
				}
				continue;
			}
			// at the grid's border: the faces that exist only
			for (int32 I = 0; I < 2; ++I)
			{
				const int32 X = BaseX + I;
				if (X < 0 || X >= LimitX)
				{
					continue;
				}
				for (int32 J = 0; J < 2; ++J)
				{
					const int32 Y = BaseY + J;
					if (Y < 0 || Y >= LimitY)
					{
						continue;
					}
					for (int32 K = 0; K < 2; ++K)
					{
						const int32 Z = BaseZ + K;
						if (Z < 0 || Z >= LimitZ)
						{
							continue;
						}
						const float Weight = WeightX[I] * WeightY[J] * WeightZ[K];
						const float FaceMomentum = AtBase + (I ? MomentumGradient.X : 0.f) + (J ? MomentumGradient.Y : 0.f) + (K ? MomentumGradient.Z : 0.f);
						int32* Face = GridData + 2 * Grid.Face(X, Y, Z, Component);
						Face[0] += int32(MassFixed * Weight);
						Face[1] += int32(FaceMomentum * GridPrecision * Weight);
						Chunk.Written.Add(Component, FIntVector(X, Y, Z), FIntVector(X, Y, Z));
					}
				}
			}
		}
	}

	void FGroupSim::SampleGrid(const FVector3f& ParticlePosition, float& OutMass, FVector3f& OutVelocity, FVector3f OutGradient[3]) const
	{
		OutMass = 0.f;
		OutVelocity = FVector3f::ZeroVector;
		OutGradient[0] = OutGradient[1] = OutGradient[2] = FVector3f::ZeroVector;
		const float InvLength = 1.f / SampleLength;
		FGridPlace Place;
		if (!GridPlace(ParticlePosition - SampleOrigin, InvLength, Place))
		{
			return;
		}
		const float* Faces = FaceSamples.GetData();
		const int32 StrideY = Grid.Size.Z + 1;
		const int32 StrideX = (Grid.Size.Y + 1) * StrideY;
		float MassSum = 0.f;
		for (int32 Component = 0; Component < 3; ++Component)
		{
			const int32 OnX = Component == 0 ? 0 : 1, OnY = Component == 1 ? 0 : 1, OnZ = Component == 2 ? 0 : 1;
			const int32 BaseX = Place.Base[0][OnX], BaseY = Place.Base[1][OnY], BaseZ = Place.Base[2][OnZ];
			const int32 LimitX = Grid.Size.X + 1 - OnX, LimitY = Grid.Size.Y + 1 - OnY, LimitZ = Grid.Size.Z + 1 - OnZ;
			const float WeightX[2] = { 1.f - Place.Fraction[0][OnX], Place.Fraction[0][OnX] };
			const float WeightY[2] = { 1.f - Place.Fraction[1][OnY], Place.Fraction[1][OnY] };
			const float WeightZ[2] = { 1.f - Place.Fraction[2][OnZ], Place.Fraction[2][OnZ] };
			float Sampled = 0.f;
			float MassAt = 0.f;
			FVector3f VelocityGradient = FVector3f::ZeroVector;
			if (BaseX >= 0 && BaseX + 1 < LimitX && BaseY >= 0 && BaseY + 1 < LimitY && BaseZ >= 0 && BaseZ + 1 < LimitZ)
			{
				// all eight faces exist: the two along z lie side by side (mass, velocity, mass, velocity)
				const float* Corner = Faces + 2 * Grid.Face(BaseX, BaseY, BaseZ, Component);
				for (int32 I = 0; I < 2; ++I)
				{
					for (int32 J = 0; J < 2; ++J)
					{
						const float* Pair = Corner + 2 * (I * StrideX + J * StrideY);
						const float Along = Pair[1] * WeightZ[0] + Pair[3] * WeightZ[1];
						const float WeightXY = WeightX[I] * WeightY[J];
						MassAt += (Pair[0] * WeightZ[0] + Pair[2] * WeightZ[1]) * WeightXY;
						Sampled += Along * WeightXY;
						VelocityGradient.X += (I ? Along : -Along) * WeightY[J];
						VelocityGradient.Y += (J ? Along : -Along) * WeightX[I];
						VelocityGradient.Z += (Pair[3] - Pair[1]) * WeightXY;
					}
				}
			}
			else
			{
				// at the grid's border: the faces that exist only
				for (int32 I = 0; I < 2; ++I)
				{
					const int32 X = BaseX + I;
					if (X < 0 || X >= LimitX)
					{
						continue;
					}
					for (int32 J = 0; J < 2; ++J)
					{
						const int32 Y = BaseY + J;
						if (Y < 0 || Y >= LimitY)
						{
							continue;
						}
						for (int32 K = 0; K < 2; ++K)
						{
							const int32 Z = BaseZ + K;
							if (Z < 0 || Z >= LimitZ)
							{
								continue;
							}
							const float* Face = Faces + 2 * Grid.Face(X, Y, Z, Component);
							MassAt += Face[0] * (WeightX[I] * WeightY[J] * WeightZ[K]);
							Sampled += Face[1] * (WeightX[I] * WeightY[J] * WeightZ[K]);
							VelocityGradient += FVector3f((I ? 1.f : -1.f) * WeightY[J] * WeightZ[K], WeightX[I] * (J ? 1.f : -1.f) * WeightZ[K], WeightX[I] * WeightY[J] * (K ? 1.f : -1.f)) * Face[1];
						}
					}
				}
			}
			OutVelocity[Component] = Sampled;
			OutGradient[Component] = VelocityGradient * InvLength;
			MassSum += MassAt;
		}
		OutMass = MassSum / 3.f;
	}

	// -----------------------------------------------------------------------------------------------------------------
	// A frame

	void FGroupSim::MeasureStrands()
	{
		// A strand's length, and how many guides pass within DensityRadius of its middle: the mass of a bob or a clump against a
		// sparse fringe or the strays at the sides (counted on a hash of cells as large as that radius)
		constexpr float DensityRadius = 2.f;
		RestStrandLength.SetNumZeroed(NumStrands);
		RestStrandDensity.Init(1.f, NumStrands);
		TArray<FVector3f> Middle;
		Middle.SetNumUninitialized(NumStrands);
		for (int32 Strand = 0; Strand < NumStrands; ++Strand)
		{
			const int32 First = Group->CurveOffsets[Strand], End = Group->CurveOffsets[Strand + 1];
			float Length = 0.f;
			for (int32 Point = First + 1; Point < End; ++Point)
			{
				Length += FVector3f::Dist(Group->RestPositions[Point], Group->RestPositions[Point - 1]);
			}
			RestStrandLength[Strand] = Length;
			Middle[Strand] = Group->RestPositions[FMath::Clamp((First + End - 1) / 2, First, FMath::Max(End - 1, First))];
		}
		auto CellOf = [&](const FVector3f& P)
		{
			return FIntVector(FMath::FloorToInt32(P.X / DensityRadius), FMath::FloorToInt32(P.Y / DensityRadius), FMath::FloorToInt32(P.Z / DensityRadius));
		};
		TMap<FIntVector, TArray<int32>> Cells;
		for (int32 Strand = 0; Strand < NumStrands; ++Strand)
		{
			Cells.FindOrAdd(CellOf(Middle[Strand])).Add(Strand);
		}
		TArray<float> Counts;
		Counts.SetNumZeroed(NumStrands);
		for (int32 Strand = 0; Strand < NumStrands; ++Strand)
		{
			const FIntVector Cell = CellOf(Middle[Strand]);
			int32 Count = 0;
			for (int32 X = -1; X <= 1; ++X)
			{
				for (int32 Y = -1; Y <= 1; ++Y)
				{
					for (int32 Z = -1; Z <= 1; ++Z)
					{
						if (const TArray<int32>* In = Cells.Find(Cell + FIntVector(X, Y, Z)))
						{
							for (const int32 Other : *In)
							{
								Count += Other != Strand && FVector3f::DistSquared(Middle[Other], Middle[Strand]) < DensityRadius * DensityRadius ? 1 : 0;
							}
						}
					}
				}
			}
			Counts[Strand] = float(Count);
		}
		TArray<float> Sorted = Counts;
		Sorted.Sort();
		const float Median = Sorted.IsEmpty() ? 1.f : FMath::Max(Sorted[Sorted.Num() / 2], 1.f);
		for (int32 Strand = 0; Strand < NumStrands; ++Strand)
		{
			RestStrandDensity[Strand] = Counts[Strand] / Median;
		}
	}

	void FGroupSim::UpdateMakeup()
	{
		const float Key[12] = { Overrides.Makeup, Overrides.MakeupLength, Overrides.MakeupRodsFloor, Overrides.ViscosityScale, Overrides.BendStiffnessScale,
			Overrides.bRodsAsSprings ? 1.f : 0.f, Overrides.Style.bStyle ? 1.f : 0.f, Overrides.Style.Bend, Overrides.Style.bGoalFromRoot ? 1.f : 0.f, Overrides.Style.bFade ? 1.f : 0.f, Overrides.Style.Chest, Overrides.Style.FadeGap };
		if (bMakeupMade && FMemory::Memcmp(Key, MakeupKey, sizeof(Key)) == 0)
		{
			return;
		}
		// (the rest directions hold the gravity preloading: a change restarts the hair from its groomed shape)
		const bool bRestart = bMakeupMade;
		FMemory::Memcpy(MakeupKey, Key, sizeof(Key));
		bMakeupMade = true;
		const float Amount = FMath::Clamp(Overrides.Makeup, 0.f, 1.f);
		const float Stiffness = FMath::Max(Group->BendStiffness * Overrides.BendStiffnessScale, 1.e-6f);
		const float Wanted = FMath::Cube(FMath::Max(Overrides.MakeupLength, 0.f)) / MakeupStiffness;
		// (the rods solver bends between the nodes' orientations, with no gravity preloading to hold a softer strand's groomed shape)
		const bool bRods = IsRods();
		const float Floor = FMath::Clamp(bRods ? FMath::Max(MakeupFloor, Overrides.MakeupRodsFloor) : MakeupFloor, 1.e-3f, 1.f);
		// (FMwhHairStyle::bStyle: the style force holds the groomed shape, an exact equilibrium: no gravity preloading, and the bend stiffness times Bend)
		const bool bStyled = Overrides.Style.bStyle && !bRods;
		const float Preload = bStyled ? 0.f : FMath::Clamp(Group->GravityPreloading, 0.f, 1.f);
		// (stiffer than the asset only as far as less preloading takes it back: a strand already without preloading would sag less than groomed)
		const float Ceiling = bRods ? 1.f : (Preload < 1.f ? 1.f / (1.f - Preload) : 4.f);
		const float Viscosity = FMath::Max(Group->StrandsViscosity * Overrides.ViscosityScale, 0.f);
		StrandBendScale.Init(FWide::One(), NumPackets);
		StrandPreloading.Init(FWide(Preload), NumPackets);
		StrandPull.Init(FMath::Min(Viscosity, 1.f), NumStrands);
		bAnyPreload = Preload != 0.f;
		for (int32 Strand = 0; Strand < NumStrands; ++Strand)
		{
			// How far a motion bends a strand goes with its length cubed over its bend stiffness (a cantilever's tip angle, q L^3 / 6 EI; its
			// thickness is in both its weight and its stiffness): a strand that bends less than one MakeupLength long of MakeupStiffness is
			// softened to it, down to Floor of its own stiffness.
			const float Response = FMath::Cube(RestStrandLength[Strand]) / Stiffness;
			const float ByLength = Wanted > 0.f && Response < Wanted ? FMath::Max(Response / Wanted, Floor) : 1.f;
			const float Density = FMath::Clamp(RestStrandDensity[Strand], 0.25f, 4.f);
			const float Scale = FMath::Clamp(FMath::Lerp(1.f, ByLength, Amount), FMath::Min(Floor, 1.f), Ceiling);
			// The sag gravity leaves after a preloading p goes with (1 - p) over the stiffness: a strand made softer takes more preloading, so that
			// it rests where the asset's strand rests and only its motion changes
			const float Load = bRods || bStyled ? Preload : FMath::Clamp(1.f - Scale * (1.f - Preload), 0.f, 1.f);
			// The velocity grid pulls a strand to the motion of the hair about it: where the hair is sparser than the group's median, by that
			// density (sparse strays move on their own, the mass swings together)
			const float Pull = FMath::Lerp(1.f, FMath::Min(Density, 1.f), Amount);
			const int32 Packet = Strand / WideCount, Lane = Strand % WideCount;
			StrandBendScale[Packet].SetLane(Lane, bStyled ? Scale * Overrides.Style.Bend : Scale);
			StrandPreloading[Packet].SetLane(Lane, Load);
			StrandPull[Strand] = FMath::Clamp(Viscosity * Pull, 0.f, 1.f);
			bAnyPreload |= Load != 0.f;
		}
		if (bRestart)
		{
			RequestReset();
		}
	}

	FString FGroupSim::DescribeMakeup() const
	{
		auto Spread = [](TArray<float> Values)
		{
			Values.Sort();
			const int32 N = Values.Num();
			return N == 0 ? FString(TEXT("-")) : FString::Printf(TEXT("%.3g/%.3g/%.3g"), Values[N / 10], Values[N / 2], Values[FMath::Min(N - 1, N * 9 / 10)]);
		};
		TArray<float> Bend, Load;
		for (int32 Strand = 0; Strand < NumStrands; ++Strand)
		{
			const int32 Packet = Strand / WideCount, Lane = Strand % WideCount;
			Bend.Add(StrandBendScale.IsValidIndex(Packet) ? StrandBendScale[Packet].Lane(Lane) : 1.f);
			Load.Add(StrandPreloading.IsValidIndex(Packet) ? StrandPreloading[Packet].Lane(Lane) : Group->GravityPreloading);
		}
		return FString::Printf(TEXT("group=%d solver=%s strands=%d nodes=%d substeps=%d iterations=%d bend=%.4g bend_damping=%.4g preload=%.2f viscosity=%.2f drag=%.2f radius=%.2f thickness=%.4f ")
			TEXT("length_cm=%s density=%s bend_scale=%s preload_used=%s viscosity_used=%s (p10/p50/p90)"), Group->GroupIndex,
			IsRods() ? TEXT("rods") : Group->Solver == EMwhHairSolver::CosseratRods ? TEXT("springs(rods)") : TEXT("springs"), NumStrands, S, Group->SubSteps, Group->IterationCount, Group->BendStiffness,
			Group->BendDamping, Group->GravityPreloading, Group->StrandsViscosity, Group->AirDrag, Group->CollisionRadius, Group->StrandsThickness,
			*Spread(RestStrandLength), *Spread(RestStrandDensity), *Spread(Bend), *Spread(Load), *Spread(StrandPull));
	}

	void FGroupSim::BeginFrame(const FFramePose& Pose, const FSolverOverrides& InOverrides)
	{
		Overrides = InOverrides;
		UpdateMakeup();
		DeltaTime = Pose.DeltaTime;
		// The solver's clock: sub-steps of 1 / (24 SubSteps) s; a frame runs as many whole ones as fit, at least one and at
		// most SubSteps (1/24 s). What is left of the frame (or was run too much) is TimeOffset.
		const int32 SubSteps = FMath::Max(Overrides.SubSteps > 0 ? Overrides.SubSteps : Group->SubSteps, 1);
		StepTime = (1.f / float(SubSteps * int32(SolverFps))) * Pose.TimeDilation;
		float Steps = FMath::Min(FMath::Max(FMath::FloorToFloat(DeltaTime / StepTime), 1.f), float(SubSteps));
		if (Overrides.Style.bFitStep)
		{
			// The steps fill the frame (FMwhHairStyle::bFitStep): as many as come nearest to its time, each as long as it takes, at most half as long
			// again as the solver's. Between 16 fps and any higher rate nothing is left over, so no part of a frame is carried rigidly (at 144 fps the
			// whole steps ran 6.9 ms of hair in 8.3 ms steps; the compliances below follow the step, so the material stays what it is)
			Steps = FMath::Clamp(FMath::RoundToFloat(DeltaTime / StepTime), 1.f, float(SubSteps));
			StepTime = FMath::Min(DeltaTime / Steps, 1.5f * StepTime);
		}
		NumSteps = int32(Steps);
		TimeOffset = DeltaTime - StepTime * Steps;
		if (Overrides.Style.bFitStep && FMath::Abs(TimeOffset) < 1.e-6f)
		{
			TimeOffset = 0.f;
		}
		// the share of its viscosity a strand takes from the velocity grid this frame: by the time simulated, so the same pull at every frame rate
		GridShare = Overrides.Style.GridTime > 0.f ? 1.f - FMath::Exp(-StepTime * Steps / Overrides.Style.GridTime) : 1.f;
		// the time the clock simulates this frame (for the cost of a simulated second)
		Stats.SimulatedTime = StepTime * Steps;
		if (Overrides.StepScale > 1.f && NumSteps > 1)
		{
			// The cheaper clock: the same simulated time in fewer, longer sub-steps, by the same ratio at every frame rate (a
			// cap on the count would cut a 30 fps frame's eight sub-steps harder than a 60 fps frame's four). The constraints'
			// compliance follows the step (XPBD), so the material keeps its stiffness; longer steps converge less.
			const int32 Fewer = FMath::Max(FMath::CeilToInt32(Steps / Overrides.StepScale - 1.e-3f), 1);
			StepTime = StepTime * Steps / float(Fewer);
			NumSteps = Fewer;
		}
		Iterations = FMath::Max(Overrides.Iterations > 0 ? Overrides.Iterations : Group->IterationCount, 0);
		if (Overrides.MaxIterations > 0)
		{
			Iterations = FMath::Min(Iterations, Overrides.MaxIterations);
		}
		bFrameReset = ResetCountdown > 0;
		// a binding fitted from another head mesh: the rest shape is the fitted one, taken while the solver resets
		bFrameRestUpdate = bFrameReset && Group->bSkinningTransfer;
		// The rest state is the same on every frame of a reset, unless something it is made of changes meanwhile (a face drag moves the face's skin on
		// every frame, and starts resets on many): taken on the first frame, and on the last if it is not that any more; at once when the face's
		// spheres come in, which a node without its rest distance to them is pushed off. (Taken in the pose of the reset it is each frame's own)
		bRestStale |= Pose.bHostChanged || Pose.RestVersion != TakenRestVersion || !Overrides.bResetOnce || !Overrides.bRestUpright;
		bHostRestStale |= Pose.bHostBodyChanged || (!Overrides.bResetOnce && (bFrameReset || Pose.bHostChanged));
		bool bOwnBodies = false;
		for (int32 Index = Pose.Elements.Num() - Pose.NumHost; Index < Pose.Elements.Num() && bFrameReset && !bOwnBodies; ++Index)
		{
			bOwnBodies = Pose.Elements[Index].bOwnRest;
		}
		bFrameRestState = bFrameReset && bRestStale
			&& (!Overrides.bResetOnce || !Overrides.bRestUpright || !bRestTaken || ResetCountdown == 1 || (bOwnBodies && !bRestTakenWithOwn));
		bFrameHostRest = bHostRestStale;
		if (Overrides.Mode == 0)
		{
			// (this frame's packets take them)
			bRestStale = bRestStale && !bFrameRestState;
			bRestTaken |= bFrameRestState;
			bRestTakenWithOwn = bFrameRestState ? bOwnBodies : bRestTakenWithOwn;
			bHostRestStale = false;
			TakenRestVersion = Pose.RestVersion;
		}
		if (ResetCountdown > 0)
		{
			--ResetCountdown;
		}
		Gravity = RotateVectorByQuat(Group->GravityVector, Pose.WorldToSimRotation);
		AirVelocity = RotateVectorByQuat(Group->AirVelocity + Overrides.ExternalWind, Pose.WorldToSimRotation);
		// (FMwhHairStyle::bStyle) The support of a groomed strand's weight, along the head's own up axis: as large as the gravity felt at the head, so
		// that at rest it cancels gravity and a bounce of the head changes its size only (a hanging lock does not lift), less Bounce of that change
		{
			const FVector3f Felt = Gravity - Pose.HeadAcceleration - Pose.BoneLinearAcceleration;
			const float GravitySize = Gravity.Size();
			const float FeltSize = Felt.Size();
			const FVector3f UpAtRest = GravitySize > 1.f ? -Group->GravityVector.GetSafeNormal() : FVector3f(0.f, 0.f, 1.f);
			SupportSize = GravitySize > 1.f ? FeltSize + Overrides.Style.Bounce * (GravitySize - FeltSize) : 0.f;
			SupportUp0 = RotateVectorByQuat(UpAtRest, Pose.HeadTurnPrev);
			SupportUp1 = RotateVectorByQuat(UpAtRest, Pose.HeadTurn);
			HomeTilt = FeltSize > 1.f ? (Felt / FeltSize + SupportUp1).Size() : 2.f;
			// (FMwhHairStyle::bCarry) The hair goes with the head's own motion along the line of gravity as a hanging strand goes with its root: every free
			// node takes the head's change of velocity along that line at the frame's first sub-step (the roots have it from then on), less Bounce of it,
			// never more downward than a free fall would give and never more than MostCarried g. The support then keeps the size of gravity. The reference
			// bone's own motion is felt at every sub-step, so its share is given at every sub-step too. The air about the hair takes Air of that motion
			CarryVelocity = FVector3f::ZeroVector;
			CarryAcceleration = FVector3f::ZeroVector;
			AirCarried = FVector3f::ZeroVector;
			if (Overrides.Style.bCarry && GravitySize > 1.f)
			{
				constexpr float MostCarried = 4.f;
				const FVector3f Up = Gravity * (-1.f / GravitySize);
				const float Share = 1.f - Overrides.Style.Bounce;
				SupportSize = GravitySize;
				// (the limits hold over CarryWindow, not for each frame alone: a clip's 30 Hz keys change the head's velocity in one jump every second frame at 60 fps.
				// What is left of them fills up again at the limits' own rate; a window of 0 is each frame alone)
				const float Window = FMath::Max(Overrides.Style.CarryWindow, Pose.DeltaTime);
				CarryRoomDown = FMath::Min(CarryRoomDown + GravitySize * Pose.DeltaTime, GravitySize * Window);
				CarryRoomUp = FMath::Min(CarryRoomUp + MostCarried * GravitySize * Pose.DeltaTime, MostCarried * GravitySize * Window);
				const float Carried = FMath::Clamp(Share * FVector3f::DotProduct(Pose.HeadVelocityChange, Up), -CarryRoomDown, CarryRoomUp);
				CarryRoomDown += FMath::Min(Carried, 0.f);
				CarryRoomUp -= FMath::Max(Carried, 0.f);
				CarryVelocity = Up * Carried;
				CarryAcceleration = Up * FMath::Clamp(Share * FVector3f::DotProduct(Pose.BoneLinearAcceleration, Up), -GravitySize, MostCarried * GravitySize);
				AirCarried = Up * (Overrides.Style.Air * Share * FVector3f::DotProduct(Pose.HeadVelocity, Up));
			}
		}
		ComputeRbfWeights(Pose.TrackedPositions, PoseFit);
		if (bFrameRestState && Overrides.bRestUpright)
		{
			ComputeRbfWeights(Pose.TrackedRest, RestFit);
		}

		// The grid sampled this frame was built last frame over the bounds of the frame before; the grid built this frame
		// spans last frame's bounds
		auto GridOf = [this](const FBox3f& Bounds, FVector3f& OutOrigin, float& OutLength)
		{
			if (!Bounds.IsValid || Grid.Size.X < 3 || Grid.Size.Y < 3 || Grid.Size.Z < 3)
			{
				return false;
			}
			const FVector3f Extent = Bounds.Max - Bounds.Min;
			const FVector3f Lengths(2.f * Extent.X / float(Grid.Size.X - 2), 2.f * Extent.Y / float(Grid.Size.Y - 2), 2.f * Extent.Z / float(Grid.Size.Z - 2));
			OutLength = Lengths.GetMax();
			OutOrigin = (Bounds.Min + Bounds.Max) * 0.5f - FVector3f(float(Grid.Size.X), float(Grid.Size.Y), float(Grid.Size.Z)) * (0.5f * OutLength);
			return OutLength > 1e-6f && FMath::IsFinite(OutLength);
		};
		const bool bViscosity = Overrides.bViscosity && Group->StrandsViscosity * Overrides.ViscosityScale != 0.f && Overrides.Mode == 0;
		// (after a pose jump the grid's velocities are those of before it: not taken)
		bSampleGrid = bViscosity && bCurrentGridValid && !Pose.bPoseJump && GridOf(BoundsPrev2, SampleOrigin, SampleLength);
		bBuildGrid = bViscosity && GridOf(BoundsPrev, BuildOrigin, BuildLength);
		if (Overrides.bCollision && !Pose.Elements.IsEmpty())
		{
			BuildElementTables(Pose);
			PrepareNearestGrid(Pose);
		}
		else
		{
			NearestGrid.bValid = false;
		}
		for (FChunkScratch& Context : Scratch)
		{
			Context.Bounds = FBox3f(ForceInit);
			Context.PointBounds = FBox3f(ForceInit);
			Context.Collisions = 0;
			Context.Caught = 0;
			Context.Laid = 0;
			Context.Home = 0;
			FMemory::Memzero(Context.Cycles);
			// (its grid still holds what it wrote the last time: cleared when it first works this frame)
			Context.bGridFresh = false;
			if (Overrides.bDebug)
			{
				Context.BodyHits.Init(0, Pose.Elements.Num());
			}
		}
		if (Overrides.bDebug)
		{
			DebugNodeHits.Init(0, NumPackets * WideCount * S);
			DebugNodeDepth.Init(0.f, NumPackets * WideCount * S);
		}
		Stats.NumSteps = NumSteps;
		Stats.Iterations = Iterations;
	}

	void FGroupSim::RunPackets(int32 Context, int32 First, int32 Last, const FFramePose& Pose)
	{
		FChunkScratch& Mine = Scratch[Context];
		if (bBuildGrid && !Mine.bGridFresh)
		{
			// the cells this context wrote the last time, back to zero (the rest of its grid never left it)
			for (int32 Component = 0; Component < 3; ++Component)
			{
				if (Mine.Written.IsEmpty(Component))
				{
					continue;
				}
				const FIntVector Low = Mine.Written.Min[Component];
				const FIntVector High = Mine.Written.Max[Component];
				for (int32 X = Low.X; X <= High.X; ++X)
				{
					for (int32 Y = Low.Y; Y <= High.Y; ++Y)
					{
						FMemory::Memzero(Mine.Grid.GetData() + 2 * Grid.Face(X, Y, Low.Z, Component), 2 * (High.Z - Low.Z + 1) * sizeof(int32));
					}
				}
			}
			Mine.Written.Reset();
			Mine.bGridFresh = true;
		}
		for (int32 Packet = First; Packet < FMath::Min(Last, NumPackets); ++Packet)
		{
			StepPacket(Packet, Pose, Mine);
		}
	}

	void FGroupSim::MergeGrid()
	{
		// The cells to merge: what any context wrote this frame, and what the last merge left (those go back to zero). The
		// contexts' values are whole numbers, so their sum does not depend on which context took which strands.
		FGridRange Now;
		for (const FChunkScratch& Context : Scratch)
		{
			if (Context.bGridFresh)
			{
				Now.Add(Context.Written);
			}
		}
		FGridRange Range = Now;
		Range.Add(MergedRange);
		MergedRange = Now;
		// what a node reads next frame: per face, the mass and the velocity (momentum over mass)
		float* Out = FaceSamples.GetData();
		int32 Sum[2 * 64];
		for (int32 Component = 0; Component < 3; ++Component)
		{
			if (Range.IsEmpty(Component))
			{
				continue;
			}
			const FIntVector Low = Range.Min[Component];
			const FIntVector High = Range.Max[Component];
			const int32 Count = FMath::Min(High.Z - Low.Z + 1, 64);
			for (int32 X = Low.X; X <= High.X; ++X)
			{
				for (int32 Y = Low.Y; Y <= High.Y; ++Y)
				{
					const int32 First = 2 * Grid.Face(X, Y, Low.Z, Component);
					FMemory::Memzero(Sum, 2 * Count * sizeof(int32));
					for (const FChunkScratch& Context : Scratch)
					{
						const FGridRange& Wrote = Context.Written;
						if (!Context.bGridFresh || Wrote.IsEmpty(Component) || X < Wrote.Min[Component].X || X > Wrote.Max[Component].X || Y < Wrote.Min[Component].Y || Y > Wrote.Max[Component].Y)
						{
							continue;
						}
						const int32* Values = Context.Grid.GetData() + First;
						for (int32 Index = 0; Index < 2 * Count; ++Index)
						{
							Sum[Index] += Values[Index];
						}
					}
					for (int32 Index = 0; Index < Count; ++Index)
					{
						const float MassAt = float(Sum[2 * Index]) / GridPrecision;
						Out[First + 2 * Index] = MassAt;
						Out[First + 2 * Index + 1] = MassAt != 0.f ? (float(Sum[2 * Index + 1]) / GridPrecision) / MassAt : 0.f;
					}
				}
			}
		}
	}

	void FGroupSim::EndFrame()
	{
		if (bBuildGrid)
		{
			MergeGrid();
		}
		FBox3f Bounds(ForceInit);
		OutBounds = FBox3f(ForceInit);
		Stats.Collisions = 0;
		Stats.Caught = 0;
		Stats.Laid = 0;
		Stats.Home = 0;
		uint64 Cycles[Section_Count] = {};
		for (const FChunkScratch& Chunk : Scratch)
		{
			Bounds += Chunk.Bounds;
			OutBounds += Chunk.PointBounds;
			Stats.Collisions += Chunk.Collisions;
			Stats.Caught += Chunk.Caught;
			Stats.Laid += Chunk.Laid;
			Stats.Home += Chunk.Home;
			for (int32 Section = 0; Section < Section_Count; ++Section)
			{
				Cycles[Section] += Chunk.Cycles[Section];
			}
		}
		for (int32 Section = 0; Section < Section_Count; ++Section)
		{
			Stats.SectionMs[Section] = float(double(Cycles[Section]) * FPlatformTime::GetSecondsPerCycle64() * 1000.0);
		}
		bCurrentGridValid = bBuildGrid;
		BoundsPrev2 = BoundsPrev;
		BoundsPrev = Bounds;
		DebugBodyHits.Reset();
		if (Overrides.bDebug)
		{
			DebugBodyHits.Init(0, Scratch[0].BodyHits.Num());
			for (const FChunkScratch& Chunk : Scratch)
			{
				for (int32 Body = 0; Body < DebugBodyHits.Num() && Body < Chunk.BodyHits.Num(); ++Body)
				{
					DebugBodyHits[Body] += Chunk.BodyHits[Body];
				}
			}
		}
	}

	void FGroupSim::GetDebugNodes(const FFramePose& Pose, TArray<FVector3f>& OutNodes, TArray<int32>& OutBodies, TArrayView<int32> InOutNearest) const
	{
		OutNodes.SetNumUninitialized(NumStrands * S);
		OutBodies.SetNumUninitialized(NumStrands * S);
		for (int32 Strand = 0; Strand < NumStrands; ++Strand)
		{
			const int32 Packet = Strand / WideCount, Lane = Strand % WideCount;
			for (int32 Node = 0; Node < S; ++Node)
			{
				OutNodes[Strand * S + Node] = Pose.SimToGroom.TransformPosition(Position[Packet * S + Node].Lane(Lane));
				const int32 Body = Closest[(Packet * S + Node) * WideCount + Lane];
				OutBodies[Strand * S + Node] = Body;
				if (InOutNearest.IsValidIndex(Body))
				{
					++InOutNearest[Body];
				}
			}
		}
	}

	void FGroupSim::WritePoints(int32 Strand, const FStrandFrame& Frame, const FVector3f* GroomNodes, FBox3f& InOutBounds)
	{
		// A point moves by its two nodes' displacements from rest, taken in the frame of the strand's root triangle (rest
		// against deformed). Written here in the groom's space: the node against where the triangle alone carries it, and
		// the point where the triangle carries it plus that.
		const FVector3f AxisX = RotateVectorByQuat(FVector3f(1.f, 0.f, 0.f), Frame.TriangleRotation);
		const FVector3f AxisY = RotateVectorByQuat(FVector3f(0.f, 1.f, 0.f), Frame.TriangleRotation);
		const FVector3f AxisZ = RotateVectorByQuat(FVector3f(0.f, 0.f, 1.f), Frame.TriangleRotation);
		auto Carried = [&](const FVector3f& Local) { return Frame.TrianglePosition + AxisX * Local.X + AxisY * Local.Y + AxisZ * Local.Z; };
		FVector3f Displace[MaxStrandSize];
		for (int32 Node = 1; Node < S; ++Node)
		{
			Displace[Node] = GroomNodes[Node] - Carried(RestNodeLocal[Strand * S + Node]);
		}
		const int32 Begin = Group->CurveOffsets[Strand];
		const int32 End = Group->CurveOffsets[Strand + 1];
		FVector3f Low(MAX_flt, MAX_flt, MAX_flt);
		FVector3f High(-MAX_flt, -MAX_flt, -MAX_flt);
		for (int32 Point = Begin; Point < End; ++Point)
		{
			const int32 Node = int32(PointNode[Point]) + 1;
			const FVector3f Out = Carried(RestPointLocal[Point]) + Lerp(Displace[Node], Displace[Node + 1], PointAlpha[Point]);
			OutPoints[Point] = Out;
			Low = Low.ComponentMin(Out);
			High = High.ComponentMax(Out);
		}
		if (End > Begin && FMath::IsFinite(Low.X + Low.Y + Low.Z + High.X + High.Y + High.Z))
		{
			InOutBounds += Low;
			InOutBounds += High;
		}
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Four strands, one frame. The springs solver (groom springs) keeps node positions only: an edge's frame is transported
	// from the root's each time it is needed. The rods solver (groom rods) also keeps an orientation per node: its bend
	// constraint works between the orientations of neighbours, and a second constraint keeps each edge along its node's axis.

	void FGroupSim::StepPacket(int32 Packet, const FFramePose& Pose, FChunkScratch& ChunkScratch)
	{
		FSectionClock Clock(Overrides.bProfile ? ChunkScratch.Cycles : nullptr);
		const bool bRods = IsRods();
		// (each strand's scale on its bend stiffness: the makeup)
		const FWide KScale = StrandBendScale[Packet];
		FWide3* P = &Position[Packet * S];
		FWide3* V = &Velocity[Packet * S];
		FWideQuat* QState = &Orientation[Packet * S];
		FWide3* Spin = &AngularVelocity[Packet * S];
		const FWide* M = &Mass[Packet * S];
		FWide* RestL = &RestLength[Packet * S];
		FWide3* RestDir = &RestDirection[Packet * S];
		FWideQuat* RestRot = &RestRotation[Packet * S];
		FWide* RestDist = &RestDistanceToBodies[Packet * S];
		FWide* RestHost = &RestDistanceToHost[Packet * S];
		FWide* RestOwn = &RestDistanceToOwn[Packet * S];
		int32* ClosestOf = &Closest[Packet * WideCount * S];

		// ---- per strand: where the head puts the strand this frame
		FStrandFrame Frames[WideCount];
		FWide3 Target[MaxStrandSize];
		FWideQuat TargetQ0;
		FWideQuat TargetQLast = FWideQuat::Identity();
		const bool bAllTargets = bFrameReset || Overrides.Mode == 1;
		// (strands to put right: caught on a body for too long, and those with a node that is no number)
		const bool bMends = Overrides.MendAfter > 0.f && Overrides.Mode == 0 && !bFrameReset;
		bool bCaught[WideCount] = {};
		bool bLost[WideCount] = {};
		for (int32 Lane = 0; Lane < WideCount; ++Lane)
		{
			const int32 Strand = FMath::Min(Packet * WideCount + Lane, NumStrands - 1);
			Frames[Lane] = DeformedTriangle(Strand, Pose.TrackedPositions);
			const FVector3f* Rest = &RestNodes[Strand * S];
			// the two kinematic nodes (every node while the solver resets): the binding's fit of their rest position
			const FVector3f Fit0 = EvalRbf(PoseFit, Rest[0], PhiStride ? &RootPhi[(Strand * 2) * PhiStride] : nullptr);
			const FVector3f Fit1 = EvalRbf(PoseFit, Rest[1], PhiStride ? &RootPhi[(Strand * 2 + 1) * PhiStride] : nullptr);
			Target[0].SetLane(Lane, Pose.GroomToSim.TransformPosition(Fit0));
			Target[1].SetLane(Lane, Pose.GroomToSim.TransformPosition(Fit1));
			bCaught[Lane] = bMends && StrandCaught[Strand] >= Overrides.MendAfter;
			bLost[Lane] = bMends && StrandCaught[Strand] < 0.f;
			if (bAllTargets || bCaught[Lane] || bLost[Lane])
			{
				for (int32 Node = 2; Node < S; ++Node)
				{
					Target[Node].SetLane(Lane, Pose.GroomToSim.TransformPosition(EvalRbfDirect(PoseFit, Rest[Node])));
				}
			}
			if (bFrameReset)
			{
				const FQuat4f SimRotation = Pose.GroomToSim.GetRotation();
				if (bFrameRestState)
				{
					// the root's rest orientation: its direction from the solver's up axis, as seen in simulation space, kept in
					// the frame of the rest root triangle. (Together with the rest directions, which are kept in it: taken again on a later frame of
					// the reset, when the simulation's bone has turned, it would turn them about the root)
					const FVector3f RootDirection = RotateVectorByQuat((Rest[1] - Rest[0]).GetSafeNormal(), SimRotation);
					const FQuat4f RestOrientation = NormalizeQuat(MultiplyQuat(InverseQuat(SimRotation), FindQuatBetweenNormals(FVector3f(0.f, 0.f, 1.f), RootDirection)));
					RestOrientationLocal[Packet * S].SetLane(Lane, NormalizeQuat(MultiplyQuat(InverseQuat(RestTriangles[Strand].TriangleRotation), RestOrientation)));
					// (the last node has no edge of its own: its rest orientation is the simulation space's axes)
					RestOrientationLocal[Packet * S + S - 1].SetLane(Lane, NormalizeQuat(MultiplyQuat(InverseQuat(RestTriangles[Strand].TriangleRotation), InverseQuat(SimRotation))));
				}
				TargetQLast.SetLane(Lane, NormalizeQuat(MultiplyQuat(SimRotation,
					NormalizeQuat(MultiplyQuat(Frames[Lane].TriangleRotation, RestOrientationLocal[Packet * S + S - 1].Lane(Lane))))));
			}
			// the root's orientation now: carried by the root triangle, then turned onto the fitted root direction
			const FQuat4f Attached = NormalizeQuat(MultiplyQuat(Frames[Lane].TriangleRotation, RestOrientationLocal[Packet * S].Lane(Lane)));
			const FVector3f Axis = RotateVectorByQuat(FVector3f(0.f, 0.f, 1.f), Attached);
			const FQuat4f Aligned = NormalizeQuat(MultiplyQuat(FindQuatBetweenNormals(Axis, (Fit1 - Fit0).GetSafeNormal()), Attached));
			TargetQ0.SetLane(Lane, NormalizeQuat(MultiplyQuat(Pose.GroomToSim.GetRotation(), Aligned)));
		}

		Clock.End(Section_Targets);
		const FWide Dt(StepTime);
		const FWide InvDt(1.f / StepTime);

		if (Overrides.Mode == 1)
		{
			// no dynamics: the kinematic pose
			for (int32 Node = 0; Node < S; ++Node)
			{
				P[Node] = Target[Node];
				V[Node] = FWide3::Zero();
			}
			QState[0] = TargetQ0;
		}
		else
		{
			// ---- a strand with a node that is no number would never have one again: it starts over where the head puts it
			for (int32 Lane = 0; Lane < WideCount; ++Lane)
			{
				if (!bLost[Lane])
				{
					continue;
				}
				for (int32 Node = 0; Node < S; ++Node)
				{
					P[Node].SetLane(Lane, Target[Node].Lane(Lane));
					V[Node].SetLane(Lane, FVector3f::ZeroVector);
					QState[Node].SetLane(Lane, TargetQ0.Lane(Lane));
					Spin[Node].SetLane(Lane, FVector3f::ZeroVector);
					GradientX[Packet * S + Node].SetLane(Lane, FVector3f::ZeroVector);
					GradientY[Packet * S + Node].SetLane(Lane, FVector3f::ZeroVector);
					GradientZ[Packet * S + Node].SetLane(Lane, FVector3f::ZeroVector);
				}
			}

			// ---- the grid's velocity (strands viscosity) for the free nodes, and its gradient for this frame's splat
			if (bSampleGrid)
			{
				for (int32 Node = 0; Node < S; ++Node)
				{
					// (the four strands' values pass through plain arrays: one store and one load per register)
					alignas(16) float Where[3][4];
					alignas(16) float Speed[3][4];
					alignas(16) float Slope[9][4];
					VectorStoreAligned(P[Node].X.V, Where[0]);
					VectorStoreAligned(P[Node].Y.V, Where[1]);
					VectorStoreAligned(P[Node].Z.V, Where[2]);
					VectorStoreAligned(V[Node].X.V, Speed[0]);
					VectorStoreAligned(V[Node].Y.V, Speed[1]);
					VectorStoreAligned(V[Node].Z.V, Speed[2]);
					for (int32 Lane = 0; Lane < WideCount; ++Lane)
					{
						float GridMass;
						FVector3f GridVelocity, Gradient[3];
						SampleGrid(FVector3f(Where[0][Lane], Where[1][Lane], Where[2][Lane]), GridMass, GridVelocity, Gradient);
						if (Node > 1 && GridMass > 0.f)
						{
							const float Viscosity = StrandPull[FMath::Min(Packet * WideCount + Lane, NumStrands - 1)] * GridShare;
							Speed[0][Lane] += (GridVelocity.X - Speed[0][Lane]) * Viscosity;
							Speed[1][Lane] += (GridVelocity.Y - Speed[1][Lane]) * Viscosity;
							Speed[2][Lane] += (GridVelocity.Z - Speed[2][Lane]) * Viscosity;
						}
						for (int32 Row = 0; Row < 3; ++Row)
						{
							Slope[Row * 3][Lane] = Gradient[Row].X;
							Slope[Row * 3 + 1][Lane] = Gradient[Row].Y;
							Slope[Row * 3 + 2][Lane] = Gradient[Row].Z;
						}
					}
					V[Node] = FWide3(FWide(VectorLoadAligned(Speed[0])), FWide(VectorLoadAligned(Speed[1])), FWide(VectorLoadAligned(Speed[2])));
					GradientX[Packet * S + Node] = FWide3(FWide(VectorLoadAligned(Slope[0])), FWide(VectorLoadAligned(Slope[1])), FWide(VectorLoadAligned(Slope[2])));
					GradientY[Packet * S + Node] = FWide3(FWide(VectorLoadAligned(Slope[3])), FWide(VectorLoadAligned(Slope[4])), FWide(VectorLoadAligned(Slope[5])));
					GradientZ[Packet * S + Node] = FWide3(FWide(VectorLoadAligned(Slope[6])), FWide(VectorLoadAligned(Slope[7])), FWide(VectorLoadAligned(Slope[8])));
				}
			}

			Clock.End(Section_GridSample);

			// ---- the time the sub-steps do not cover: the strand goes that share of the way rigidly with its root. After a
			// pose jump it goes all the way: nothing moved the head there, so nothing pulls the hair
			const bool bCarry = Pose.bPoseJump && !bFrameReset;
			if ((TimeOffset != 0.f || bCarry) && !bFrameReset)
			{
				const FWide Share(bCarry ? 1.f : TimeOffset / DeltaTime);
				const FWide3 Root = P[0];
				const FWideQuat RootQ = QState[0];
				const FWideQuat RootInverse(-RootQ.X, -RootQ.Y, -RootQ.Z, RootQ.W);
				for (int32 Node = 0; Node < S; ++Node)
				{
					const FWide3 Carried = Target[0] + RotateVectorByQuat(UnrotateVectorByQuat(P[Node] - Root, RootQ), TargetQ0);
					P[Node] = P[Node] + (Carried - P[Node]) * Share;
					if (bRods && Node > 0)
					{
						const FWideQuat CarriedQ = NormalizeQuat(MultiplyQuat(TargetQ0, NormalizeQuat(MultiplyQuat(RootInverse, QState[Node]))));
						QState[Node] = Slerp(QState[Node], CarriedQ, Share);
					}
				}
				QState[0] = Slerp(RootQ, TargetQ0, Share);
			}
			if (bCarry)
			{
				// the strand starts from rest in its new place (and gives the velocity grid no slope of the old motion)
				for (int32 Node = 0; Node < S; ++Node)
				{
					V[Node] = FWide3::Zero();
					Spin[Node] = FWide3::Zero();
					GradientX[Packet * S + Node] = FWide3::Zero();
					GradientY[Packet * S + Node] = FWide3::Zero();
					GradientZ[Packet * S + Node] = FWide3::Zero();
				}
			}

			// ---- kinematic nodes keep no velocity; the nearest collision body of each node for this frame
			V[0] = FWide3::Zero();
			V[1] = FWide3::Zero();
			const bool bCollide = Overrides.bCollision && !Pose.Elements.IsEmpty();
			if (bFrameReset && Overrides.bResetOnce)
			{
				// (a strand that is reset looks for its nearest bodies from its new place)
				for (int32 Node = 0; Node < S; ++Node)
				{
					P[Node] = Target[Node];
				}
			}
			// (where each node was when its nearest body was last taken: FSolverOverrides::bNearestPerStep)
			FWide3 Picked[MaxStrandSize];
			for (int32 Node = 0; Node < S; ++Node)
			{
				Picked[Node] = P[Node];
				// (the two kinematic nodes never collide)
				if (bCollide && Node > 1)
				{
					ClosestElements(P[Node], Pose, ChunkScratch, &ClosestOf[Node * WideCount]);
				}
				else
				{
					for (int32 Lane = 0; Lane < WideCount; ++Lane)
					{
						ClosestOf[Node * WideCount + Lane] = INDEX_NONE;
					}
				}
			}

			// ---- Where the binding puts the strands on this head for the rest state: in its reference pose, set where the simulation's bone is now.
			// Whatever pose the hair is reset in, it then rests as it does on a head held upright (the gravity preloading and the distances to the
			// bodies taken with a bent head stayed wrong until the next reset)
			const bool bUpright = bFrameRestState && Overrides.bRestUpright;
			FWide3 Shape[MaxStrandSize];
			FWideQuat ShapeQ0 = TargetQ0;
			FWideQuat ShapeQLast = TargetQLast;
			FVector3f ShapeNodes[WideCount][MaxStrandSize];
			for (int32 Node = 0; Node < S && bFrameRestState; ++Node)
			{
				Shape[Node] = Target[Node];
			}
			for (int32 Lane = 0; Lane < WideCount && bUpright; ++Lane)
			{
				const int32 Strand = FMath::Min(Packet * WideCount + Lane, NumStrands - 1);
				for (int32 Node = 0; Node < S; ++Node)
				{
					ShapeNodes[Lane][Node] = EvalRbfDirect(RestFit, RestNodes[Strand * S + Node]);
					Shape[Node].SetLane(Lane, Pose.GroomToSim.TransformPosition(ShapeNodes[Lane][Node]));
				}
				const FQuat4f Triangle = DeformedTriangle(Strand, Pose.TrackedRest).TriangleRotation;
				const FQuat4f Attached = NormalizeQuat(MultiplyQuat(Triangle, RestOrientationLocal[Packet * S].Lane(Lane)));
				const FVector3f Axis = RotateVectorByQuat(FVector3f(0.f, 0.f, 1.f), Attached);
				const FQuat4f Aligned = NormalizeQuat(MultiplyQuat(FindQuatBetweenNormals(Axis, (ShapeNodes[Lane][1] - ShapeNodes[Lane][0]).GetSafeNormal()), Attached));
				ShapeQ0.SetLane(Lane, NormalizeQuat(MultiplyQuat(Pose.GroomToSim.GetRotation(), Aligned)));
				ShapeQLast.SetLane(Lane, NormalizeQuat(MultiplyQuat(Pose.GroomToSim.GetRotation(),
					NormalizeQuat(MultiplyQuat(Triangle, RestOrientationLocal[Packet * S + S - 1].Lane(Lane))))));
			}

			if (bFrameReset)
			{
				for (int32 Node = 0; Node < S; ++Node)
				{
					P[Node] = Target[Node];
					V[Node] = FWide3::Zero();
				}
				QState[0] = TargetQ0;
				if (bRods)
				{
					// the rods' own state: every node's orientation
					FWideQuat TargetQ[MaxStrandSize];
					TargetQ[0] = TargetQ0;
					MaterialFrames(S, Target, TargetQ);
					TargetQ[S - 1] = TargetQLast;
					for (int32 Node = 0; Node < S; ++Node)
					{
						QState[Node] = TargetQ[Node];
						Spin[Node] = FWide3::Zero();
					}
				}
			}
			if (bFrameRestState)
			{
				// the rest state of the constraints, from where the binding puts the strand on this head: in the head's reference pose, or in
				// the pose the strand is reset to
				FWideQuat TargetQ[MaxStrandSize];
				TargetQ[0] = ShapeQ0;
				MaterialFrames(S, Shape, TargetQ);
				TargetQ[S - 1] = ShapeQLast;
				if (bRods)
				{
					// the rest bend between neighbours (q0^-1 q1, w >= 0)
					RestRot[0] = FWideQuat::Identity();
					for (int32 Node = 0; Node < S; ++Node)
					{
						if (Node > 0)
						{
							const FWideQuat& Q0 = TargetQ[Node - 1];
							const FWideQuat& Q1 = TargetQ[Node];
							const FWideQuat Bend(Q1.Xyz() * Q0.W - Q0.Xyz() * Q1.W - Cross(Q0.Xyz(), Q1.Xyz()), Q0.W * Q1.W + Dot(Q0.Xyz(), Q1.Xyz()));
							RestRot[Node] = Select(Less(Bend.W, FWide::Zero()), FWideQuat(-Bend.X, -Bend.Y, -Bend.Z, -Bend.W), Bend);
						}
					}
				}
				RestL[0] = FWide::Zero();
				for (int32 Node = 1; Node < S; ++Node)
				{
					RestL[Node] = Length(Shape[Node] - Shape[Node - 1]);
				}
				FWide3 Edge[MaxStrandSize];
				Edge[0] = FWide3::Zero();
				Edge[1] = FWide3::Zero();
				for (int32 Node = 2; Node < S; ++Node)
				{
					Edge[Node] = Shape[Node] - Shape[Node - 1];
				}
				if (bAnyPreload)
				{
					// The rest directions bent against gravity, so that the hair settles near its groomed shape: a relaxation
					// of the edge directions X with each edge's bending stiffness against the weight of its node
					FWide Stiff[MaxStrandSize + 1];
					for (int32 Node = 0; Node < S; ++Node)
					{
						const FWide BendK = FWide(Group->BendScale[Node] * (Group->BendStiffness * Overrides.BendStiffnessScale) * StiffnessUnit * Pi * Thickness[Node] * Thickness[Node] * 0.25f) * KScale;
						Stiff[Node] = Select(Greater(Abs(RestL[Node]), FWide(1e-8f)), BendK / RestL[Node], FWide::Zero());
					}
					Stiff[S] = FWide::Zero();
					FWide3 X[MaxStrandSize + 1];
					for (int32 Node = 0; Node < S; ++Node)
					{
						X[Node] = Edge[Node];
					}
					const FWide3 G(Gravity);
					for (int32 Pass = 0; Pass < 100; ++Pass)
					{
						for (int32 Colour = 1; Colour >= 0; --Colour)
						{
							for (int32 Node = Colour == 1 ? 3 : 2; Node < S; Node += 2)
							{
								const bool bLast = Node == S - 1;
								const FWide Next = bLast ? FWide::Zero() : Stiff[Node + 1];
								const FWide Prev = Stiff[Node];
								const FWide Schur = Next * Next + Prev * Prev;
								FWide3 Delta = (Edge[Node] - X[Node]) * Prev - G * M[Node];
								if (!bLast)
								{
									Delta -= (Edge[Node + 1] - X[Node + 1]) * Next;
								}
								const FMask Valid = Greater(Abs(Schur), FWide(1e-8f));
								const FWide InvSchur = Select(Valid, FWide::One() / Schur, FWide::Zero());
								X[Node] += Delta * (Prev * InvSchur);
								if (!bLast)
								{
									X[Node + 1] -= Delta * (Next * InvSchur);
								}
							}
						}
					}
					const FWide Preload = StrandPreloading[Packet];
					for (int32 Node = 2; Node < S; ++Node)
					{
						Edge[Node] = X[Node] * Preload + Edge[Node] * (FWide::One() - Preload);
					}
				}
				for (int32 Node = 2; Node < S; ++Node)
				{
					RestDir[Node] = UnrotateVectorByQuat(Edge[Node], TargetQ[Node - 2]);
				}
				// (FMwhHairStyle::bStyle) the style's goal: each node's place in the groomed shape from the strand's root node on, in the head's frame (in the
				// root's own for a groom whose roots carry it), and its way along the strand from the scalp
				{
					const FQuat4f HeadAtRest = bUpright ? Pose.GroomToSim.GetRotation() : Pose.HeadTurn;
					const FWideQuat HeadFrame(FWide(HeadAtRest.X), FWide(HeadAtRest.Y), FWide(HeadAtRest.Z), FWide(HeadAtRest.W));
					const FWideQuat GoalFrame = Overrides.Style.bGoalFromRoot ? ShapeQ0 : HeadFrame;
					FWide3* GoalOf = &GoalLocal[Packet * S];
					FWide* ArcOf = &GoalArc[Packet * S];
					for (int32 Lane = 0; Lane < WideCount && Packet * WideCount + Lane < NumStrands; ++Lane)
					{
						GoalRoot[Packet * WideCount + Lane] = bUpright ? ShapeNodes[Lane][1] : Pose.SimToGroom.TransformPosition(Shape[1].Lane(Lane));
					}
					FWide Arc = FWide::Zero();
					for (int32 Node = 0; Node < S; ++Node)
					{
						GoalOf[Node] = UnrotateVectorByQuat(Shape[Node] - Shape[1], GoalFrame);
						Arc = Node > 1 ? Arc + RestL[Node] : Arc;
						ArcOf[Node] = Arc;
					}
				}
				// how near each node is to the bodies at rest: a node resting inside the collision radius keeps that distance
				for (int32 Node = 0; Node < S; ++Node)
				{
					for (int32 Lane = 0; Lane < WideCount; ++Lane)
					{
						float Distance = 0.f;
						if (bFrameRestUpdate && bUpright)
						{
							// (the nearest of the physics asset's bodies in the same pose: a neck that bends brings the hair at its back nearer to it, and
							// the distance taken then let the hair lie in the neck ever after)
							float Nearest = MaxDistance;
							bool bCounts = false;
							for (int32 Index = 0; Index < Pose.Elements.Num() - Pose.NumHost && bCollide && Node > 1; ++Index)
							{
								const FCollisionElement& Body = Pose.Elements[Index];
								FVector3f At, Normal;
								const float BodyDistance = Body.bOff ? MaxDistance : ElementDistance(Body, Body.RestHere.InverseTransformPosition(ShapeNodes[Lane][Node]), At, Normal);
								if (BodyDistance < Nearest)
								{
									Nearest = BodyDistance;
									bCounts = Body.bPhysics;
								}
							}
							Distance = bCounts ? Nearest : 0.f;
						}
						else if (bFrameRestUpdate)
						{
							int32 Element = ClosestOf[Node * WideCount + Lane];
							FVector3f At, Normal;
							if (Element != INDEX_NONE && Pose.Elements[Element].bHost)
							{
								// (the nearest body is one of the host's capsules: those have a rest distance of their own, below;
								// this one is to the nearest of the physics asset's bodies)
								Element = INDEX_NONE;
								float Nearest = MaxDistance;
								for (int32 Index = 0; Index < Pose.Elements.Num() - Pose.NumHost; ++Index)
								{
									const FCollisionElement& Body = Pose.Elements[Index];
									const float BodyDistance = Body.bOff ? MaxDistance : ElementDistance(Body, Body.Current.InverseTransformPosition(Target[Node].Lane(Lane)), At, Normal);
									if (BodyDistance < Nearest)
									{
										Nearest = BodyDistance;
										Element = Index;
									}
								}
							}
							if (Element != INDEX_NONE && Pose.Elements[Element].bPhysics)
							{
								Distance = ElementDistance(Pose.Elements[Element], Pose.Elements[Element].Current.InverseTransformPosition(Target[Node].Lane(Lane)), At, Normal);
							}
						}
						else if (bCollide)
						{
							const int32 Strand = FMath::Min(Packet * WideCount + Lane, NumStrands - 1);
							Distance = RestDistance(RestNodes[Strand * S + Node], Pose, /*bHost*/ false);
						}
						RestDist[Node].SetLane(Lane, Distance);
					}
				}
			}
			if (bFrameReset && Overrides.bRestUpright)
			{
				// (the binding's fit gives a bent neck slightly other edges than an upright one: the strand starts with its own lengths)
				for (int32 Node = 2; Node < S; ++Node)
				{
					P[Node] = P[Node - 1] + SafeNormalize(Target[Node] - Target[Node - 1]) * RestL[Node];
				}
			}
			// The same to the host's capsules, in the rest pose whatever pose the hair is reset in (a capsule on an arm is
			// no part of the shape the hair was groomed on), and again whenever the capsules are not last frame's (a body
			// slider): the hair is not reset for that, and a reset alone does not change them
			if (bFrameHostRest)
			{
				for (int32 Node = 0; Node < S; ++Node)
				{
					for (int32 Lane = 0; Lane < WideCount; ++Lane)
					{
						const int32 Strand = FMath::Min(Packet * WideCount + Lane, NumStrands - 1);
						RestHost[Node].SetLane(Lane, bCollide && Pose.NumHost > 0 ? RestDistance(RestNodes[Strand * S + Node], Pose, /*bHost*/ true) : MaxDistance);
					}
				}
			}
			// (FMwhHairStyle::bFade) How much of its weight the style carries for a node: all of it, but none where the body the hair was groomed on is gone under
			// it: a node that rested near one of the bodies the host's capsules stand in for (a shoulder), on a body that now lies well below that. Such hair
			// hangs under its whole weight onto the body as it is, instead of standing in the air over a slim shoulder
			if (bFrameRestState || bFrameHostRest)
			{
				FWide* SupportTo = &GoalSupport[Packet * S];
				for (int32 Node = 0; Node < S; ++Node)
				{
					for (int32 Lane = 0; Lane < WideCount; ++Lane)
					{
						float Support = 1.f;
						if (Overrides.Style.bFade && bCollide && Pose.NumHost > 0 && Node > 1)
						{
							const int32 Strand = FMath::Min(Packet * WideCount + Lane, NumStrands - 1);
							const float Replaced = RestDistanceToReplaced(RestNodes[Strand * S + Node], Pose);
							const float Gap = RestHost[Node].Lane(Lane) - Replaced;
							Support = 1.f - FMath::SmoothStep(0.f, 1.f, (Gap - Overrides.Style.FadeGap) / FadeGapOver) * (1.f - FMath::SmoothStep(0.f, 1.f, (Replaced - FadeNear) / FadeNearOver));
						}
						SupportTo[Node].SetLane(Lane, Support);
					}
				}
			}
			// (FMwhHairStyle::Chest) Hair that was groomed lying on the trunk has a share of its groomed place carried by the skin there, not by the head alone: by
			// the nearest of the host's skin spheres on the trunk, as far as the node's groomed place is within ChestNear cm of it
			if (bFrameRestState || bFrameHostRest)
			{
				const bool bChest = Overrides.Style.bStyle && Overrides.Style.Chest > 0.f && !Overrides.Style.bGoalFromRoot && bCollide && !bRods;
				FBox3f ChestZone(ForceInit);
				float ChestReach = 0.f;
				for (int32 Index = Pose.Elements.Num() - Pose.NumHost; Index < Pose.Elements.Num() && bChest; ++Index)
				{
					if (Pose.Elements[Index].bCarries && !Pose.Elements[Index].bOff)
					{
						ChestZone += Pose.Elements[Index].Rest.GetLocation();
						ChestReach = FMath::Max(ChestReach, Pose.Elements[Index].Extent.X + 0.5f * Pose.Elements[Index].Extent.Y);
					}
				}
				// (a node farther than this from every such sphere's centre has no share)
				ChestZone = ChestZone.IsValid ? ChestZone.ExpandBy(ChestReach + ChestNear + ChestNearOver) : ChestZone;
				bool bAnyShare = false;
				for (int32 Lane = 0; Lane < WideCount; ++Lane)
				{
					const int32 Strand = Packet * WideCount + Lane;
					for (int32 Node = 0; Node < S; ++Node)
					{
						const int32 Slot = Packet * WideCount * S + Node * WideCount + Lane;
						ChestElement[Slot] = INDEX_NONE;
						ChestShare[Slot] = 0.f;
						if (!ChestZone.IsValid || Node < 2 || Strand >= NumStrands)
						{
							continue;
						}
						const FVector3f Groomed = GoalRoot[Strand] + GoalLocal[Packet * S + Node].Lane(Lane);
						if (!ChestZone.IsInside(Groomed))
						{
							continue;
						}
						float NearestSkin = MaxDistance;
						for (int32 Index = Pose.Elements.Num() - Pose.NumHost; Index < Pose.Elements.Num(); ++Index)
						{
							const FCollisionElement& Element = Pose.Elements[Index];
							if (Element.bCarries && !Element.bOff)
							{
								FVector3f OnSkin, Outward;
								const float SkinDistance = ElementDistance(Element, Element.Rest.InverseTransformPosition(Groomed), OnSkin, Outward);
								if (SkinDistance < NearestSkin)
								{
									NearestSkin = SkinDistance;
									ChestElement[Slot] = Index;
								}
							}
						}
						if (ChestElement[Slot] != INDEX_NONE)
						{
							ChestShare[Slot] = Overrides.Style.Chest * (1.f - FMath::SmoothStep(0.f, 1.f, (NearestSkin - ChestNear) / ChestNearOver));
							ChestLocal[Slot] = Pose.Elements[ChestElement[Slot]].Rest.InverseTransformPosition(Groomed);
							bAnyShare = bAnyShare || ChestShare[Slot] > 0.f;
						}
					}
				}
				ChestAny[Packet] = bAnyShare ? 1 : 0;
			}
			// The host's bodies that keep each node's own rest distance (the face's spheres): that distance from where the binding puts the
			// strand on this head (in its reference pose, or every node's target while the solver resets) to where those bodies are then. The
			// groom's own rest shape was groomed on another head, so its distances to this face's skin do not hold (they pushed resting hair off the jaw)
			if (bFrameRestState && bCollide && Pose.NumHost > 0)
			{
				FBox3f OwnZone(ForceInit);
				for (const FCollisionElement& Element : Pose.Elements)
				{
					if (Element.bOwnRest && !Element.bOff)
					{
						OwnZone += (bUpright ? Element.Rest : Element.Current).GetLocation();
					}
				}
				// (a node farther than this from every such body's centre is out of their reach: radius, collision radius and rest depth)
				OwnZone = OwnZone.IsValid ? OwnZone.ExpandBy(12.f) : OwnZone;
				for (int32 Node = 0; Node < S; ++Node)
				{
					for (int32 Lane = 0; Lane < WideCount; ++Lane)
					{
						float Own = MaxDistance;
						const FVector3f At = bUpright ? ShapeNodes[Lane][Node] : Target[Node].Lane(Lane);
						if (OwnZone.IsValid && OwnZone.IsInside(At))
						{
							for (const FCollisionElement& Element : Pose.Elements)
							{
								if (Element.bOwnRest && !Element.bOff)
								{
									FVector3f Nearest, Normal;
									Own = FMath::Min(Own, FMath::Max(ElementDistance(Element, (bUpright ? Element.Rest : Element.Current).InverseTransformPosition(At), Nearest, Normal), -Element.MaxRestDepth));
								}
							}
						}
						RestOwn[Node].SetLane(Lane, Own);
					}
				}
			}

			Clock.End(Section_Nearest);

			// ---- the sub-steps
			const FWide3 Source0 = P[0];
			const FWide3 Source1 = P[1];
			const FWideQuat SourceQ0 = QState[0];
			FWideQuat TargetQ0Near = TargetQ0;
			const FWide RootAngle = QuatAngle(SourceQ0, TargetQ0Near);

			// ---- (FMwhHairStyle::bStyle) The style of the strands: where the head carries each node's groomed place over this frame, how hard the node is
			// pulled there, and which strands have hung far off it for long enough to come home
			const bool bStyle = Overrides.Style.bStyle && !bRods;
			FWide3 Goal0[MaxStrandSize], GoalWay[MaxStrandSize], GoalPush[MaxStrandSize];
			FWide GoalK[MaxStrandSize], GoalDen[MaxStrandSize];
			float HomeOf[WideCount] = {};
			const FWide* SupportOf = &GoalSupport[Packet * S];
			if (bStyle)
			{
				const FWide3* GoalOf = &GoalLocal[Packet * S];
				const FWide* ArcOf = &GoalArc[Packet * S];
				const FWideQuat Head0(FWide(Pose.HeadTurnPrev.X), FWide(Pose.HeadTurnPrev.Y), FWide(Pose.HeadTurnPrev.Z), FWide(Pose.HeadTurnPrev.W));
				const FWideQuat Head1(FWide(Pose.HeadTurn.X), FWide(Pose.HeadTurn.Y), FWide(Pose.HeadTurn.Z), FWide(Pose.HeadTurn.W));
				const FWideQuat Frame0 = Overrides.Style.bGoalFromRoot ? SourceQ0 : Head0;
				const FWideQuat Frame1 = Overrides.Style.bGoalFromRoot ? TargetQ0 : Head1;
				const float FrameTime = StepTime * float(FMath::Max(NumSteps, 1));
				const FWide InvFrameTime(1.f / FrameTime);
				const FWide PendulumK(Overrides.Style.Pendulum * StyleGravity);
				const FWide CantileverK(8.f * StyleGravity * FMath::Cube(Overrides.Style.Length));
				const FWide MostK(StyleMostK);
				const FWide StyleDrag(Overrides.Style.Drag);
				FWide GoalRate[MaxStrandSize];
				for (int32 Node = 2; Node < S; ++Node)
				{
					Goal0[Node] = Source1 + RotateVectorByQuat(GoalOf[Node], Frame0);
					GoalWay[Node] = Target[1] + RotateVectorByQuat(GoalOf[Node], Frame1) - Goal0[Node];
					// K(s) = p g / (s + 1 cm) + Kc(s), Kc = 8 g l^3 / s^4: a pendulum as long as the node's way from the scalp, and a hair's own cantilever
					// of bend length l; D = 2 z sqrt(Kc), implicit together with the air's drag
					const FWide Arc = Max(ArcOf[Node], FWide(StyleLeastArc));
					const FWide Arc2 = Arc * Arc;
					const FWide Kc = Min(CantileverK / (Arc2 * Arc2), MostK);
					GoalK[Node] = Min(PendulumK / (Arc + FWide::One()) + Kc, MostK);
					const FWide GoalD = Sqrt(Kc) * (2.f * Overrides.Style.Damping);
					GoalRate[Node] = InvFrameTime * GoalD;
					GoalDen[Node] = FWide::One() / (FWide::One() + Dt * (GoalD + StyleDrag));
				}
				// (FMwhHairStyle::Chest) hair that lies on the trunk: a share of its groomed place goes where the skin sphere under it carries it
				if (ChestAny[Packet] != 0 && Overrides.Style.Chest > 0.f)
				{
					for (int32 Node = 2; Node < S; ++Node)
					{
						for (int32 Lane = 0; Lane < WideCount; ++Lane)
						{
							const int32 Slot = Packet * WideCount * S + Node * WideCount + Lane;
							const int32 Index = ChestElement[Slot];
							if (ChestShare[Slot] > 0.f && Pose.Elements.IsValidIndex(Index) && Pose.Elements[Index].bCarries)
							{
								const FVector3f HeadFrom = Goal0[Node].Lane(Lane);
								const FVector3f HeadTo = HeadFrom + GoalWay[Node].Lane(Lane);
								const FVector3f From = Lerp(HeadFrom, Pose.Elements[Index].Previous.TransformPosition(ChestLocal[Slot]), ChestShare[Slot]);
								const FVector3f To = Lerp(HeadTo, Pose.Elements[Index].Current.TransformPosition(ChestLocal[Slot]), ChestShare[Slot]);
								Goal0[Node].SetLane(Lane, From);
								GoalWay[Node].SetLane(Lane, To - From);
							}
						}
					}
				}
				for (int32 Node = 2; Node < S; ++Node)
				{
					GoalPush[Node] = GoalWay[Node] * GoalRate[Node];
				}
				// A strand that was thrown far off its groomed place and stays there (over a shoulder to the other side, where the pull only presses it into
				// the body) comes home: after HomeAfter its pull's cap grows, its friction goes and it sinks through the host's bodies (KeepDistance)
				if (Overrides.Style.bHome && !bFrameReset && S > 2)
				{
					const int32 LowerFrom = FMath::Max(S / 2, 2);
					FWide Off = FWide::Zero();
					FWide Rel = FWide::Zero();
					for (int32 Node = LowerFrom; Node < S; ++Node)
					{
						Off += Length(P[Node] - Goal0[Node]);
						Rel += Length(V[Node] - GoalWay[Node] * InvFrameTime);
					}
					const float InvCount = 1.f / float(S - LowerFrom);
					for (int32 Lane = 0; Lane < WideCount && Packet * WideCount + Lane < NumStrands; ++Lane)
					{
						float& Timer = StrandFar[Packet * WideCount + Lane];
						const float OffMean = Off.Lane(Lane) * InvCount;
						const float RelMean = Rel.Lane(Lane) * InvCount;
						const bool bFar = HomeTilt < HomeMostTilt && (Timer > HomeAfter ? OffMean > HomeNear : (OffMean > HomeFar && RelMean < HomeSlow));
						Timer = FMath::Clamp(Timer + (bFar ? FrameTime : -2.f * FrameTime), 0.f, HomeAfter + HomeRamp);
						HomeOf[Lane] = FMath::Clamp((Timer - HomeAfter) / HomeRamp, 0.f, 1.f);
						ChunkScratch.Home += HomeOf[Lane] > 0.f ? 1 : 0;
					}
				}
				else
				{
					for (int32 Lane = 0; Lane < WideCount && Packet * WideCount + Lane < NumStrands; ++Lane)
					{
						StrandFar[Packet * WideCount + Lane] = 0.f;
					}
				}
			}

			FWide InvMass[MaxStrandSize];
			FWide InvL[MaxStrandSize];
			FMask ValidEdge[MaxStrandSize];
			InvMass[0] = FWide::Zero();
			InvMass[1] = FWide::Zero();
			for (int32 Node = 0; Node < S; ++Node)
			{
				if (Node > 1)
				{
					InvMass[Node] = FWide::One() / M[Node];
				}
				ValidEdge[Node] = Greater(RestL[Node], FWide(1e-8f));
				InvL[Node] = Select(ValidEdge[Node], FWide::One() / RestL[Node], FWide::Zero());
			}
			// the constraints' compliance (from their stiffness and the step) and weights, constant over the frame
			FWide StretchC[MaxStrandSize], StretchW[MaxStrandSize], BendC[MaxStrandSize], BendW[MaxStrandSize];
			FWide ProjectStretchC[MaxStrandSize], ProjectStretchW[MaxStrandSize], ProjectBendC[MaxStrandSize], ProjectBendW[MaxStrandSize];
			FWide Depth[MaxStrandSize];
			// (the friction of each node's body: FMwhHairStyle::FrictionOwn, FrictionHost)
			FWide StaticOf[MaxStrandSize], KineticOf[MaxStrandSize];
			// the distance a node keeps from the body it has as its nearest: its rest distance, the collision radius at most
			auto KeepDistance = [&](int32 Node)
			{
				// (FMwhHairStyle::KeepScale: the head's own bodies hold the hair off by that share of the collision radius only, the style holds its volume;
				// the host's bodies as ever)
				const FWide Full = Min(Min(RestDist[Node], RestHost[Node]), FWide(Group->CollisionRadius * Group->RadiusScale[Node]));
				Depth[Node] = Overrides.Style.KeepScale < 1.f ? Min(Full, FWide(Group->CollisionRadius * Group->RadiusScale[Node] * Overrides.Style.KeepScale)) : Full;
				// (a node whose nearest body keeps its own rest distances: the node's rest distance to those, as fitted to this head)
				for (int32 Lane = 0; Lane < WideCount && bCollide && Pose.NumHost > 0; ++Lane)
				{
					const int32 Index = ClosestOf[Node * WideCount + Lane];
					if (Index != INDEX_NONE && Pose.Elements[Index].bOwnRest)
					{
						Depth[Node].SetLane(Lane, FMath::Min(RestOwn[Node].Lane(Lane), Group->CollisionRadius * Group->RadiusScale[Node]));
					}
					else if (Index != INDEX_NONE && Pose.Elements[Index].bHost)
					{
						// (the body under the head, as it is now: the hair lies on it, however far off it the groomed shape hangs. FSolverOverrides::HostContact)
						float Keep = Full.Lane(Lane);
						if (Overrides.HostContact >= 0.f)
						{
							Keep = FMath::Min(Keep, Overrides.HostContact);
						}
						if (Overrides.bSkinKeepsOut && Pose.Elements[Index].bSkin)
						{
							// (the skin itself: a depth the node keeps in a collider that is only near the skin is no depth in the skin)
							Keep = FMath::Max(Keep, 0.f);
						}
						Depth[Node].SetLane(Lane, Keep);
					}
				}
				// (FMwhHairStyle) the friction of the node's body: the head's own (the face's spheres with it) or the host's. A strand that comes home has none,
				// and it passes through the host's bodies, never through the head's
				float Static[WideCount], Kinetic[WideCount];
				for (int32 Lane = 0; Lane < WideCount; ++Lane)
				{
					const int32 Index = ClosestOf[Node * WideCount + Lane];
					const bool bHostBody = Index != INDEX_NONE && Pose.Elements[Index].bHost && !Pose.Elements[Index].bOwnRest;
					const float Chosen = bHostBody ? Overrides.Style.FrictionHost : Overrides.Style.FrictionOwn;
					const float Slip = 1.f - HomeOf[Lane];
					Static[Lane] = (Chosen >= 0.f ? Chosen : Group->StaticFriction) * Slip;
					Kinetic[Lane] = (Chosen >= 0.f ? Chosen : Group->KineticFriction) * Slip;
					if (bHostBody && HomeOf[Lane] > 0.5f)
					{
						Depth[Node].SetLane(Lane, -HomeDepth * (2.f * HomeOf[Lane] - 1.f));
					}
				}
				StaticOf[Node] = FWide::Load(Static);
				KineticOf[Node] = FWide::Load(Kinetic);
				if (Overrides.bDebug)
				{
					for (int32 Lane = 0; Lane < WideCount; ++Lane)
					{
						DebugNodeDepth[(Packet * WideCount + Lane) * S + Node] = Depth[Node].Lane(Lane);
					}
				}
			};
			const float Dt2 = StepTime * StepTime;
			for (int32 Node = 2; Node < S; ++Node)
			{
				const float Area = Pi * Thickness[Node] * Thickness[Node] * Dt2 * 0.25f;
				const FWide StretchY(Group->StretchStiffness * StiffnessUnit * Group->StretchScale[Node] * Area);
				const FWide BendY = FWide((Group->BendStiffness * Overrides.BendStiffnessScale) * StiffnessUnit * Group->BendScale[Node] * Area) * KScale;
				const FWide PairMass = (InvMass[Node] + InvMass[Node - 1]) * InvL[Node] * InvL[Node];
				const FWide OwnMass = InvMass[Node] * InvL[Node] * InvL[Node];
				auto Weight = [&](FWide Compliance, FWide SumInverseMass, float Damping)
				{
					const FWide Schur = SumInverseMass * FWide(1.f + Damping / StepTime) + Compliance;
					return Select(And(ValidEdge[Node], Greater(Abs(Schur), FWide::Zero())), FWide::One() / Schur, FWide::Zero());
				};
				StretchC[Node] = Select(ValidEdge[Node], FWide::One() / (StretchY * RestL[Node]), FWide::Zero());
				BendC[Node] = Select(ValidEdge[Node], FWide::One() / (BendY * RestL[Node]), FWide::Zero());
				StretchW[Node] = Weight(StretchC[Node], PairMass, Group->StretchDamping);
				BendW[Node] = Weight(BendC[Node], PairMass, (Group->BendDamping * Overrides.BendDampingScale));
				ProjectStretchC[Node] = StretchC[Node];
				ProjectBendC[Node] = BendC[Node];
				ProjectStretchW[Node] = Weight(StretchC[Node], OwnMass, 0.f);
				ProjectBendW[Node] = Weight(BendC[Node], OwnMass, 0.f);
				KeepDistance(Node);
			}

			// ---- A strand on two sides of a body stays there: the collisions push each node out by the nearest way, and no edge pulls the two parts
			// back through. One that has been caught like that for MendAfter is laid anew from its first long edge on, along the groomed shape; and a
			// strand that a pose jump carried into a body, from the first node inside it on, as it was carried, before the collisions part it.
			// Node after node, each at its rest length from the one before and slid along the body it would enter: so on that node's side of it.
			int32 LayFrom[WideCount];
			bool bLay = false;
			for (int32 Lane = 0; Lane < WideCount; ++Lane)
			{
				LayFrom[Lane] = S;
				for (int32 Node = 2; Node < S && LayFrom[Lane] == S && (bCaught[Lane] || (bMends && bCarry && bCollide)); ++Node)
				{
					const FVector3f Here = P[Node].Lane(Lane);
					bool bFrom = false;
					if (bCaught[Lane])
					{
						bFrom = FVector3f::Dist(Here, P[Node - 1].Lane(Lane)) > CaughtTimes * RestL[Node].Lane(Lane) + CaughtMore;
					}
					else if (const int32 Index = ClosestOf[Node * WideCount + Lane]; Index != INDEX_NONE)
					{
						const FCollisionElement& Body = Pose.Elements[Index];
						FVector3f Surface, Normal;
						bFrom = ElementDistance(Body, Body.Current.InverseTransformPosition(Here), Surface, Normal) < FMath::Min(Depth[Node].Lane(Lane), 0.f) - CarriedDepth;
					}
					LayFrom[Lane] = bFrom ? Node : S;
				}
				bLay |= LayFrom[Lane] < S;
				const int32 Strand = Packet * WideCount + Lane;
				if (LayFrom[Lane] < S && Strand < NumStrands)
				{
					StrandCaught[Strand] = 0.f;
					++ChunkScratch.Laid;
				}
			}
			if (bLay)
			{
				FWide3 Way[MaxStrandSize];
				for (int32 Node = 2; Node < S; ++Node)
				{
					Way[Node] = P[Node] - P[Node - 1];
					for (int32 Lane = 0; Lane < WideCount; ++Lane)
					{
						if (bCaught[Lane])
						{
							Way[Node].SetLane(Lane, Target[Node].Lane(Lane) - Target[Node - 1].Lane(Lane));
						}
					}
				}
				for (int32 Node = 2; Node < S; ++Node)
				{
					FWide3 At = P[Node];
					bool bHere = false;
					for (int32 Lane = 0; Lane < WideCount; ++Lane)
					{
						if (Node >= LayFrom[Lane])
						{
							At.SetLane(Lane, P[Node - 1].Lane(Lane) + Way[Node].Lane(Lane).GetSafeNormal() * RestL[Node].Lane(Lane));
							bHere = true;
						}
					}
					if (!bHere)
					{
						continue;
					}
					bool bMoved = bCollide;
					for (int32 Pass = 0; Pass < 4 && bMoved; ++Pass)
					{
						// (the other strands of the four are where they were: they get the body they have)
						bMoved = false;
						ClosestElements(At, Pose, ChunkScratch, &ClosestOf[Node * WideCount]);
						KeepDistance(Node);
						for (int32 Lane = 0; Lane < WideCount; ++Lane)
						{
							const int32 Index = ClosestOf[Node * WideCount + Lane];
							if (Node < LayFrom[Lane] || Index == INDEX_NONE)
							{
								continue;
							}
							const FCollisionElement& Body = Pose.Elements[Index];
							const FVector3f Here = At.Lane(Lane);
							FVector3f Surface, Normal;
							// (out of the body only, or as deep as the node may be in it: the distance it keeps from it is the sub-steps' work)
							const float Short = FMath::Min(Depth[Node].Lane(Lane), 0.f) - ElementDistance(Body, Body.Current.InverseTransformPosition(Here), Surface, Normal);
							if (Short < 0.01f)
							{
								continue;
							}
							const FVector3f Out = Body.Current.TransformVector(Normal).GetSafeNormal();
							const FVector3f Before = P[Node - 1].Lane(Lane);
							const float RestEdge = RestL[Node].Lane(Lane);
							FVector3f Along = Here + Out * Short - Before;
							if (Along.SizeSquared() < 0.0625f * RestEdge * RestEdge)
							{
								// (the way led straight into the body: down its side instead, on top of it to any side)
								FVector3f Other;
								Along = Gravity - Out * FVector3f::DotProduct(Gravity, Out);
								if (Along.SizeSquared() < 0.01f * Gravity.SizeSquared())
								{
									Out.FindBestAxisVectors(Along, Other);
								}
							}
							At.SetLane(Lane, Before + Along.GetSafeNormal() * RestEdge);
							bMoved = true;
						}
					}
					for (int32 Lane = 0; Lane < WideCount; ++Lane)
					{
						if (Node >= LayFrom[Lane])
						{
							const FVector3f Here = At.Lane(Lane);
							P[Node].SetLane(Lane, Here);
							Picked[Node].SetLane(Lane, Here);
							V[Node].SetLane(Lane, FVector3f::ZeroVector);
							Spin[Node].SetLane(Lane, FVector3f::ZeroVector);
							GradientX[Packet * S + Node].SetLane(Lane, FVector3f::ZeroVector);
							GradientY[Packet * S + Node].SetLane(Lane, FVector3f::ZeroVector);
							GradientZ[Packet * S + Node].SetLane(Lane, FVector3f::ZeroVector);
						}
					}
				}
			}

			const float StretchDamping = Group->StretchDamping;
			const float BendDamping = (Group->BendDamping * Overrides.BendDampingScale);
			const FWide3 G(Gravity);
			const FWide3 Wind(AirVelocity);
			const FWide Drag(Group->AirDrag * Overrides.AirDragScale);
			const FWide3 BoneLinAcc(Pose.BoneLinearAcceleration);
			const FWide3 BoneAngVel(Pose.BoneAngularVelocity);
			const FWide3 BoneAngAcc(Pose.BoneAngularAcceleration);
			const bool bFictitious = !Pose.BoneLinearAcceleration.IsZero() || !Pose.BoneAngularVelocity.IsZero() || !Pose.BoneAngularAcceleration.IsZero();

			FWide3 Prev[MaxStrandSize];
			FWideQuat Q[MaxStrandSize];
			FWide3 ColPosition[MaxStrandSize], ColNormal[MaxStrandSize], ColVelocity[MaxStrandSize];
			FMask ColValid[MaxStrandSize];
			for (int32 Node = 0; Node < S; ++Node)
			{
				ColValid[Node] = VectorZeroFloat();
			}

			// the collision data of the free nodes: the nearest point of the node's body, where the body is at this time
			const int32 NumElements = Pose.Elements.Num();
			auto GatherCollisions = [&](int32 Step, float TimeFraction)
			{
				const float* StepTable = bCollide ? &ElementStep[Step * NumElements * 24] : nullptr;
				for (int32 Node = 2; Node < S && bCollide; ++Node)
				{
					const int32* Lanes = &ClosestOf[Node * WideCount];
					const int32 Use[4] = { FMath::Max(Lanes[0], 0), FMath::Max(Lanes[1], 0), FMath::Max(Lanes[2], 0), FMath::Max(Lanes[3], 0) };
					const bool bBoxes = bAnyBox && (ElementShape[Use[0]].W + ElementShape[Use[1]].W + ElementShape[Use[2]].W + ElementShape[Use[3]].W) != 0.f;
					if (!bBoxes)
					{
						// spheres and capsules, four at once: the nearest point of each node's body, where the body is now
						const bool bSame = Use[0] == Use[1] && Use[0] == Use[2] && Use[0] == Use[3];
						const float* Maps[4] = { StepTable + Use[0] * 24, StepTable + Use[1] * 24, StepTable + Use[2] * 24, StepTable + Use[3] * 24 };
						const FWideAffine ToLocal(Maps[0], Maps[1], Maps[2], Maps[3], bSame);
						const FWideAffine ToWorld(Maps[0] + 12, Maps[1] + 12, Maps[2] + 12, Maps[3] + 12, bSame);
						const FWideAffine Rate(&ElementRate[Use[0] * 12], &ElementRate[Use[1] * 12], &ElementRate[Use[2] * 12], &ElementRate[Use[3] * 12], bSame);
						const FWide HalfLength = FWide::Make(ElementShape[Use[0]].X, ElementShape[Use[1]].X, ElementShape[Use[2]].X, ElementShape[Use[3]].X);
						const FWide Radius = FWide::Make(ElementShape[Use[0]].Y, ElementShape[Use[1]].Y, ElementShape[Use[2]].Y, ElementShape[Use[3]].Y);
						const FWide3 Local = ToLocal.Point(P[Node]);
						const FWide CenterZ = Min(Max(Local.Z, -HalfLength), HalfLength);
						const FWide3 Delta(Local.X, Local.Y, Local.Z - CenterZ);
						const FWide Distance = Length(Delta);
						const FWide3 Normal = Select(Greater(Distance, FWide(1e-8f)), Delta * (FWide::One() / Distance), FWide3::Zero());
						const FWide3 At = Local - Normal * (Distance - Radius);
						ColPosition[Node] = ToWorld.Point(At);
						ColVelocity[Node] = Rate.Point(At);
						const FWide3 WorldNormal = ToWorld.Direction(Normal);
						const FWide NormalSize = Dot(WorldNormal, WorldNormal);
						ColNormal[Node] = Select(Greater(NormalSize, FWide(1e-8f)), WorldNormal * (FWide::One() / Sqrt(NormalSize)), FWide3::Zero());
						ColValid[Node] = Greater(FWide::Make(float(Lanes[0]), float(Lanes[1]), float(Lanes[2]), float(Lanes[3])), FWide(-0.5f));
						continue;
					}
					float Valid[4] = { 0.f, 0.f, 0.f, 0.f };
					for (int32 Lane = 0; Lane < WideCount; ++Lane)
					{
						const int32 Index = ClosestOf[Node * WideCount + Lane];
						if (Index == INDEX_NONE)
						{
							continue;
						}
						const FCollisionElement& Element = Pose.Elements[Index];
						const FVector3f Where = P[Node].Lane(Lane);
						const FVector3f Local = Lerp(Element.Previous.InverseTransformPosition(Where), Element.Current.InverseTransformPosition(Where), TimeFraction);
						FVector3f At, Normal;
						ElementDistance(Element, Local, At, Normal);
						const FVector3f PrevAt = Element.Previous.TransformPosition(At);
						const FVector3f CurrAt = Element.Current.TransformPosition(At);
						ColPosition[Node].SetLane(Lane, Lerp(PrevAt, CurrAt, TimeFraction));
						ColNormal[Node].SetLane(Lane, Lerp(Element.Previous.TransformVector(Normal), Element.Current.TransformVector(Normal), TimeFraction).GetSafeNormal());
						ColVelocity[Node].SetLane(Lane, (CurrAt - PrevAt) / DeltaTime);
						Valid[Lane] = 1.f;
					}
					ColValid[Node] = Greater(FWide::Load(Valid), FWide(0.5f));
				}
			};

			// a node against its body: out to the collision distance along the normal, friction along the surface
			auto Collide = [&](int32 Node, bool bProjection)
			{
				const FWide3 N = ColNormal[Node];
				const FWide DeltaPN = Dot(P[Node] - ColPosition[Node], N) - Depth[Node];
				const FMask Hit = And(Less(DeltaPN, FWide::Zero()), ColValid[Node]);
				if (!Any(Hit))
				{
					return;
				}
				// (the node's move over the sub-step against its body's)
				const FWide3 DeltaV = (P[Node] - Prev[Node]) - ColVelocity[Node] * Dt;
				const FWide DeltaVN = Dot(DeltaV, N);
				const FWide DeltaF = bProjection ? DeltaPN : DeltaVN;
				const FWide NormF = Abs(DeltaF);
				const FWide3 Tangent = DeltaV - N * DeltaVN;
				const FWide TangentLength = Length(Tangent);
				// (without a sliding direction: any axis off the normal)
				const FWide3 AxisX(FWide::One(), FWide::Zero(), FWide::Zero());
				const FWide3 AxisY(FWide::Zero(), FWide::One(), FWide::Zero());
				const FWide3 AxisZ(FWide::Zero(), FWide::Zero(), FWide::One());
				const FWide3 Fallback = Select(Greater(Abs(N.X - FWide::One()), FWide::Zero()), AxisX, Select(Greater(Abs(N.Y - FWide::One()), FWide::Zero()), AxisY, AxisZ));
				FWide3 TangentA = Select(Greater(TangentLength, FWide::Zero()), Tangent * (FWide::One() / TangentLength), Fallback);
				FWide3 TangentB = Cross(N, TangentA);
				TangentA = SafeNormalize(Cross(TangentB, N));
				TangentB = SafeNormalize(TangentB);
				const FWide DeltaVA = Dot(DeltaV, TangentA);
				const FWide DeltaVB = Dot(DeltaV, TangentB);
				auto Friction = [&](FWide DeltaVT)
				{
					const FWide NormVT = Abs(DeltaVT);
					const FWide Kinetic = Select(Greater(KineticOf[Node], FWide::Zero()), Min(KineticOf[Node] * NormF / NormVT, FWide::One()), FWide::Zero());
					return Select(Less(NormVT, StaticOf[Node] * NormF), FWide::One(), Kinetic);
				};
				const FWide3 Correction = N * DeltaF + TangentA * (Friction(DeltaVA) * DeltaVA) + TangentB * (Friction(DeltaVB) * DeltaVB);
				P[Node] -= Select(Hit, Correction, FWide3::Zero());
				ChunkScratch.Collisions += FMath::CountBits(uint32(VectorMaskBits(Hit)));
				if (Overrides.bDebug)
				{
					// (a debug view's: which body pushed, and which node)
					const int32 Pushed = VectorMaskBits(Hit);
					for (int32 Lane = 0; Lane < WideCount; ++Lane)
					{
						if (Pushed & (1 << Lane))
						{
							++ChunkScratch.BodyHits[ClosestOf[Node * WideCount + Lane]];
							DebugNodeHits[(Packet * WideCount + Lane) * S + Node] = 1;
						}
					}
				}
			};

			// the edge's length (XPBD, relative to its rest length)
			auto Stretch = [&](int32 Node, FWide& Lambda, const FWide* Compliance, const FWide* Weight, float Damping, bool bProjection)
			{
				const FWide3 Edge = P[Node] - P[Node - 1];
				const FWide Len = Length(Edge);
				const FWide3 Direction = Select(Greater(Len, FWide(1e-12f)), Edge * (FWide::One() / Len), FWide3::Zero());
				FWide Error = (Len - RestL[Node]) * InvL[Node] + Lambda * Compliance[Node];
				if (Damping != 0.f)
				{
					const FWide3 EdgeVelocity = (Edge - (Prev[Node] - Prev[Node - 1])) * InvDt;
					Error += Dot(Direction, EdgeVelocity) * InvL[Node] * Damping;
				}
				const FWide DeltaLambda = -Error * Weight[Node];
				Lambda += DeltaLambda;
				const FWide3 Move = Direction * (DeltaLambda * InvL[Node]);
				P[Node] += Move * InvMass[Node];
				if (!bProjection)
				{
					P[Node - 1] -= Move * InvMass[Node - 1];
				}
			};

			// the edge's direction, held at its rest direction in the frame two nodes back
			// (FMwhHairStyle::bStyle: the damping works on how the edge moves against its rest direction in the strand's turning frame, WantedPrev being
			// that direction at the sub-step's start: an edge that only turns with the strand about its root is not braked)
			const bool bFrameDamping = Overrides.Style.bStyle && !bRods && BendDamping != 0.f;
			FWide3 WantedPrev[MaxStrandSize];
			auto Bend = [&](int32 Node, FWide3& Lambda, const FWide* Compliance, const FWide* Weight, float Damping, bool bProjection)
			{
				const FWide3 Edge = P[Node] - P[Node - 1];
				const FWide3 Wanted = RotateVectorByQuat(RestDir[Node], Q[Node - 2]);
				FWide3 Error = (Edge - Wanted) * InvL[Node] + Lambda * Compliance[Node];
				if (Damping != 0.f)
				{
					const FWide3 EdgeVelocity = bFrameDamping ? ((Edge - Wanted) - (Prev[Node] - Prev[Node - 1] - WantedPrev[Node])) * InvDt : (Edge - (Prev[Node] - Prev[Node - 1])) * InvDt;
					Error += EdgeVelocity * (InvL[Node] * Damping);
				}
				const FWide3 DeltaLambda = -Error * Weight[Node];
				Lambda += DeltaLambda;
				const FWide3 Move = DeltaLambda * InvL[Node];
				P[Node] += Move * InvMass[Node];
				if (!bProjection)
				{
					P[Node - 1] -= Move * InvMass[Node - 1];
				}
			};

			// ---- the rods solver's own constraints
			FWideQuat PrevQ[MaxStrandSize];
			FWide InvInertia[MaxStrandSize];
			FWide RodBendC[MaxStrandSize], RodBendW[MaxStrandSize], ProjectRodBendW[MaxStrandSize];
			FWide RodStretchW[MaxStrandSize], ProjectRodStretchW[MaxStrandSize];
			if (bRods)
			{
				const FWide* InertiaR = &InertiaRadial[Packet * S];
				InvInertia[0] = FWide::Zero();
				for (int32 Node = 1; Node < S; ++Node)
				{
					InvInertia[Node] = FWide::One() / InertiaR[Node];
				}
				RodBendC[0] = RodBendW[0] = ProjectRodBendW[0] = FWide::Zero();
				for (int32 Node = 1; Node < S; ++Node)
				{
					// bend: between the orientations of the edge's two nodes, with the nodes' inertia across the edge
					const FWide BendY = FWide((Group->BendStiffness * Overrides.BendStiffnessScale) * StiffnessUnit * Group->BendScale[Node] * Dt2) * KScale;
					RodBendC[Node] = InvInertia[Node] / BendY;
					const FWide Four(4.f);
					const FWide Pair = (InvInertia[Node] + InvInertia[Node - 1]) * Four * InvL[Node] * InvL[Node];
					const FWide Own = InvInertia[Node] * Four * InvL[Node] * InvL[Node];
					const FWide SchurPair = Pair * FWide(1.f + (Group->BendDamping * Overrides.BendDampingScale) / StepTime) + RodBendC[Node];
					const FWide SchurOwn = Own + RodBendC[Node];
					RodBendW[Node] = Select(And(ValidEdge[Node], Greater(Abs(SchurPair), FWide::Zero())), FWide::One() / SchurPair, FWide::Zero());
					ProjectRodBendW[Node] = Select(And(ValidEdge[Node], Greater(Abs(SchurOwn), FWide::Zero())), FWide::One() / SchurOwn, FWide::Zero());
				}
				for (int32 Node = 2; Node < S; ++Node)
				{
					// the edge along its node's axis: the stretch stiffness while solving, the bend stiffness when projecting
					const FWide Pair = (InvMass[Node] + InvMass[Node - 1]) * InvL[Node] * InvL[Node];
					const FWide Own = InvMass[Node] * InvL[Node] * InvL[Node];
					const FWide SchurPair = Pair + StretchC[Node];
					const FWide SchurOwn = Own + BendC[Node];
					RodStretchW[Node] = Select(And(ValidEdge[Node], Greater(Abs(SchurPair), FWide::Zero())), FWide::One() / SchurPair, FWide::Zero());
					ProjectRodStretchW[Node] = Select(And(ValidEdge[Node], Greater(Abs(SchurOwn), FWide::Zero())), FWide::One() / SchurOwn, FWide::Zero());
				}
			}
			for (int32 Node = 0; Node < S; ++Node)
			{
				Q[Node] = QState[Node];
			}

			// each node's axis (its frame's z) turned onto its outgoing edge
			auto RodFrames = [&]()
			{
				const FWide3 AxisZ(FWide::Zero(), FWide::Zero(), FWide::One());
				for (int32 Node = 1; Node < S - 1; ++Node)
				{
					const FWide3 Axis = RotateVectorByQuat(AxisZ, Q[Node]);
					Q[Node] = NormalizeQuat(MultiplyQuat(FindQuatBetweenNormals(Axis, SafeNormalize(P[Node + 1] - P[Node])), Q[Node]));
				}
			};

			// the bend between two neighbours' orientations (q0^-1 q1), held at its rest value
			auto RodBend = [&](int32 Node, FWide3& Lambda, const FWide* Weight, FWide Damping, bool bProjection)
			{
				const FWideQuat Q0 = Q[Node - 1];
				const FWideQuat Q1 = Q[Node];
				const FWide3 V0 = Q0.Xyz();
				const FWide3 V1 = Q1.Xyz();
				const FWideQuat Current(V1 * Q0.W - V0 * Q1.W - Cross(V0, V1), Q0.W * Q1.W + Dot(V0, V1));
				const FWideQuat& Rest = RestRot[Node];
				const FWide InvRestLength = InvL[Node] * FWide(2.f);
				const FWide3 Plus = (Current.Xyz() + Rest.Xyz()) * InvRestLength;
				const FWide3 Minus = (Current.Xyz() - Rest.Xyz()) * InvRestLength;
				const FWide PlusW = (Current.W + Rest.W) * InvRestLength;
				const FWide MinusW = (Current.W - Rest.W) * InvRestLength;
				// (a quaternion and its negative are the same rotation: the nearer of the two differences)
				FWide3 Delta = Select(Greater(Dot(Plus, Plus) + PlusW * PlusW, Dot(Minus, Minus) + MinusW * MinusW), Minus, Plus);
				const FWide3 Rate0 = (V0 - PrevQ[Node - 1].Xyz()) * InvDt;
				const FWide3 Rate1 = (V1 - PrevQ[Node].Xyz()) * InvDt;
				const FWide Rate0W = (Q0.W - PrevQ[Node - 1].W) * InvDt;
				const FWide Rate1W = (Q1.W - PrevQ[Node].W) * InvDt;
				const FWide3 QuatDamping = Rate1 * Q0.W - V0 * Rate1W - Cross(V0, Rate1) + V1 * Rate0W - Rate0 * Q1.W + Cross(V1, Rate0);
				Delta = (Delta + Lambda * RodBendC[Node] + QuatDamping * (Damping * InvRestLength)) * (-Weight[Node]);
				Lambda += Delta;
				const FWide Scale1 = InvInertia[Node] * InvRestLength;
				const FWide3 Turn1 = Delta * Q0.W + Cross(V0, Delta);
				Q[Node] = NormalizeQuat(FWideQuat(Q1.X + Turn1.X * Scale1, Q1.Y + Turn1.Y * Scale1, Q1.Z + Turn1.Z * Scale1, Q1.W - Dot(V0, Delta) * Scale1));
				if (!bProjection)
				{
					const FWide Scale0 = InvInertia[Node - 1] * InvRestLength;
					const FWide3 Turn0 = Delta * Q1.W + Cross(V1, Delta);
					Q[Node - 1] = NormalizeQuat(FWideQuat(Q0.X - Turn0.X * Scale0, Q0.Y - Turn0.Y * Scale0, Q0.Z - Turn0.Z * Scale0, Q0.W + Dot(V1, Delta) * Scale0));
				}
			};

			// the edge held along the axis of the node it starts from
			auto RodStretch = [&](int32 Node, FWide3& Lambda, const FWide* Compliance, const FWide* Weight, bool bProjection)
			{
				const FWideQuat& Q0 = Q[Node - 1];
				const FWide Two(2.f);
				const FWide3 Axis(Two * (Q0.X * Q0.Z + Q0.W * Q0.Y), Two * (Q0.Y * Q0.Z - Q0.W * Q0.X), Q0.W * Q0.W - Q0.X * Q0.X - Q0.Y * Q0.Y + Q0.Z * Q0.Z);
				const FWide3 Edge = P[Node] - P[Node - 1];
				const FWide3 DeltaLambda = -(Edge * InvL[Node] - Axis + Lambda * Compliance[Node]) * Weight[Node];
				Lambda += DeltaLambda;
				const FWide3 Move = DeltaLambda * InvL[Node];
				P[Node] += Move * InvMass[Node];
				if (!bProjection)
				{
					P[Node - 1] -= Move * InvMass[Node - 1];
				}
			};

			const bool bSolveCollision = Group->bSolveCollision && bCollide;
			const bool bProjectCollision = Group->bProjectCollision && bCollide;
			for (int32 Step = 0; Step < NumSteps; ++Step)
			{
				if (bFrameDamping)
				{
					// each edge's rest direction in the strand's frame as the sub-step finds it (before the roots move)
					MaterialFrames(S, P, Q);
					for (int32 Node = 2; Node < S; ++Node)
					{
						WantedPrev[Node] = RotateVectorByQuat(RestDir[Node], Q[Node - 2]);
					}
				}
				for (int32 Node = 0; Node < S; ++Node)
				{
					Prev[Node] = P[Node];
					PrevQ[Node] = Q[Node];
				}
				// the roots: this step's share of the way to where the head puts them
				const FWide Share(float(Step + 1) / float(NumSteps));
				P[0] = Source0 + (Target[0] - Source0) * Share;
				P[1] = Source1 + (Target[1] - Source1) * Share;
				Q[0] = SlerpAngle(SourceQ0, TargetQ0Near, RootAngle, Share);
				const float TimeFraction = (float(Step + 1) * StepTime + TimeOffset) / DeltaTime;
				if (Overrides.bNearestPerStep && bCollide && Step > 0)
				{
					// A node that has moved far since its nearest body was taken takes it again from where it is now: one that a hard move
					// slides along the head leaves a small body's side within the frame, and would meet the next body a frame late, from inside
					Clock.End(Section_Constraints);
					const FWide Far(NearestAgainDistance * NearestAgainDistance);
					for (int32 Node = 2; Node < S; ++Node)
					{
						const FWide3 Moved = P[Node] - Picked[Node];
						if (Any(Greater(Dot(Moved, Moved), Far)))
						{
							ClosestElements(P[Node], Pose, ChunkScratch, &ClosestOf[Node * WideCount]);
							KeepDistance(Node);
							Picked[Node] = P[Node];
						}
					}
					Clock.End(Section_Nearest);
				}

				if (bStyle)
				{
					// (FMwhHairStyle::bStyle) gravity, the support of the groomed strand's weight along the head's up axis, the pull to where the head carries the
					// node's groomed place (capped), that place's own motion and the air: implicit in the two dampings; then the move
					const FVector3f UpNow = (SupportUp0 + (SupportUp1 - SupportUp0) * (float(Step + 1) / float(NumSteps))).GetSafeNormal() * SupportSize;
					const FWide3 Lift(UpNow);
					// (FMwhHairStyle::bCarry, Air) what the head's own motion along the line of gravity gives every node whose weight the style carries: at the
					// frame's first sub-step the change of velocity its roots have had, at every sub-step the reference bone's; and the air that goes along
					const FWide3 CarriedVelocity(Step == 0 ? CarryVelocity : FVector3f::ZeroVector);
					const FWide3 CarriedAcceleration(CarryAcceleration);
					const FWide3 Still = G + Wind * FWide(Overrides.Style.Wind * Overrides.Style.Drag) + FWide3(AirCarried * Overrides.Style.Drag);
					// (FMwhHairStyle::Drop) a node above its groomed place has less of its weight carried, none of it Drop cm above
					const FWide3 DropUp(-Gravity.GetSafeNormal());
					const FWide InvDrop(Overrides.Style.Drop > 0.f ? 1.f / Overrides.Style.Drop : 0.f);
					const FWide Cap = FWide(Overrides.Style.Cap * StyleGravity) * (FWide::One() + FWide::Load(HomeOf) * HomeCapGain);
					for (int32 Node = S - 1; Node > 1; --Node)
					{
						const FWide3 ToGoal = Goal0[Node] + GoalWay[Node] * Share - P[Node];
						const FWide3 Pull = ToGoal * GoalK[Node];
						const FWide PullSize = Sqrt(Max(Dot(Pull, Pull), FWide(1e-12f)));
						const FWide Carries = SupportOf[Node] * (FWide::One() - Min(Max(-Dot(ToGoal, DropUp) * InvDrop, FWide::Zero()), FWide::One()));
						FWide3 NewV = (V[Node] + CarriedVelocity * SupportOf[Node]
							+ (Still + Lift * Carries + CarriedAcceleration * SupportOf[Node] + Pull * Min(FWide::One(), Cap / PullSize) + GoalPush[Node]) * Dt) * GoalDen[Node];
						if (bFictitious)
						{
							// the reference bone's own motion, felt in its space
							NewV -= (BoneLinAcc + Cross(BoneAngAcc, P[Node]) + Cross(BoneAngVel, V[Node]) * FWide(2.f) + Cross(BoneAngVel, Cross(BoneAngVel, P[Node]))) * Dt;
						}
						V[Node] = NewV;
						P[Node] += NewV * Dt;
					}
				}
				// gravity and air drag (implicit in the drag), then the move; from the tip down: a node's drag reads the
				// edge behind it as it was
				for (int32 Node = bStyle ? 1 : S - 1; Node > 1; --Node)
				{
					const FWide3 DeltaV = V[Node] - Wind;
					const FWide Speed = Length(DeltaV);
					const FMask Moving = Greater(Speed, FWide(1e-6f));
					const FWide3 Tangent = P[Node] - P[Node - 1];
					const FWide TangentLength = Length(Tangent);
					const FWide Aligned = Select(Moving, Abs(Dot(Tangent, DeltaV) / Max(TangentLength * Speed, FWide(1e-12f))), FWide::Zero());
					const FWide Thick(Thickness[Node]);
					const FWide Diameter = Thick * (FWide::One() - Aligned) + Select(Moving, TangentLength, FWide::Zero()) * Aligned;
					const FWide Linear = Diameter * (3.f * Pi * AirViscosity) * Drag;
					const FWide Quadratic = Diameter * Thick * (0.5f * AirDensity) * Drag;
					const FWide Coefficient = Linear + Quadratic * Speed;
					const FWide3 Force = G * M[Node] - DeltaV * Coefficient;
					const FWide3 Extra = Select(Moving, (DeltaV * DeltaV) * (Quadratic / Speed), FWide3::Zero());
					const FWide MassRate = M[Node] * InvDt;
					const FWide3 Implicit(MassRate + Coefficient + Extra.X, MassRate + Coefficient + Extra.Y, MassRate + Coefficient + Extra.Z);
					FWide3 NewV = V[Node] + FWide3(Force.X / Implicit.X, Force.Y / Implicit.Y, Force.Z / Implicit.Z);
					if (bFictitious)
					{
						// the reference bone's own motion, felt in its space
						NewV -= (BoneLinAcc + Cross(BoneAngAcc, P[Node]) + Cross(BoneAngVel, V[Node]) * FWide(2.f) + Cross(BoneAngVel, Cross(BoneAngVel, P[Node]))) * Dt;
					}
					V[Node] = NewV;
					P[Node] += NewV * Dt;
				}
				if (bRods)
				{
					// the free orientations turn on with their angular velocity (no torque but the gyroscopic one)
					const FWide* InertiaR = &InertiaRadial[Packet * S];
					const FWide* InertiaA = &InertiaAxial[Packet * S];
					const FWide HalfDt(0.5f * StepTime);
					for (int32 Node = 1; Node < S; ++Node)
					{
						const FWide3 Inertia(InertiaR[Node], InertiaR[Node], InertiaA[Node]);
						const FWide3 Gyro = Cross(Spin[Node], Inertia * Spin[Node]);
						Spin[Node] -= FWide3(Gyro.X / Inertia.X, Gyro.Y / Inertia.Y, Gyro.Z / Inertia.Z) * Dt;
						const FWide3 W = Spin[Node];
						const FWide3 Qv = Q[Node].Xyz();
						const FWide3 Turn = W * Q[Node].W + Cross(W, Qv);
						Q[Node] = NormalizeQuat(FWideQuat(Q[Node].X + Turn.X * HalfDt, Q[Node].Y + Turn.Y * HalfDt, Q[Node].Z + Turn.Z * HalfDt, Q[Node].W - Dot(W, Qv) * HalfDt));
					}
				}

				// the constraint iterations
				Clock.End(Section_Constraints);
				GatherCollisions(Step, TimeFraction);
				Clock.End(Section_Gather);
				FWide StretchLambda[MaxStrandSize];
				FWide3 BendLambda[MaxStrandSize];
				FWide3 AxisLambda[MaxStrandSize];
				for (int32 Node = 0; Node < S; ++Node)
				{
					StretchLambda[Node] = FWide::Zero();
					BendLambda[Node] = FWide3::Zero();
					AxisLambda[Node] = FWide3::Zero();
				}
				for (int32 Iteration = 0; Iteration < Iterations; ++Iteration)
				{
					if (Group->bSolveStretch && Overrides.bSweep)
					{
						for (int32 Node = 2; Node < S; ++Node)
						{
							Stretch(Node, StretchLambda[Node], StretchC, StretchW, StretchDamping, false);
						}
					}
					else if (Group->bSolveStretch)
					{
						for (int32 Node = 2; Node < S; Node += 2)
						{
							Stretch(Node, StretchLambda[Node], StretchC, StretchW, StretchDamping, false);
						}
						for (int32 Node = 3; Node < S; Node += 2)
						{
							Stretch(Node, StretchLambda[Node], StretchC, StretchW, StretchDamping, false);
						}
					}
					if (bRods)
					{
						RodFrames();
						if (Group->bSolveBend)
						{
							for (int32 Node = 2; Node < S; Node += 2)
							{
								RodBend(Node, BendLambda[Node], RodBendW, FWide(BendDamping), false);
							}
							for (int32 Node = 1; Node < S; Node += 2)
							{
								RodBend(Node, BendLambda[Node], RodBendW, FWide(BendDamping), false);
							}
							for (int32 Node = 2; Node < S; Node += 2)
							{
								RodStretch(Node, AxisLambda[Node], StretchC, RodStretchW, false);
							}
							for (int32 Node = 3; Node < S; Node += 2)
							{
								RodStretch(Node, AxisLambda[Node], StretchC, RodStretchW, false);
							}
						}
					}
					else if (Overrides.bSweep)
					{
						// The edges in order from the root: each one is held against the frame of the edge before it as this
						// pass has just left it, so one pass carries the root's direction to the tip. (In the groom solver's
						// order every edge reads the frames of the pass before, and a correction travels two nodes a pass.)
						FWideQuat Frame = Q[0];
						FWide3 Tangent = SafeNormalize(P[1] - P[0]);
						for (int32 Node = 2; Node < S; ++Node)
						{
							if (Node > 2)
							{
								const FWide3 Next = SafeNormalize(P[Node - 1] - P[Node - 2]);
								Frame = MultiplyQuat(FindQuatBetweenNormals(Tangent, Next), Frame);
								Tangent = Next;
								Q[Node - 2] = Frame;
							}
							if (Group->bSolveBend)
							{
								Bend(Node, BendLambda[Node], BendC, BendW, BendDamping, false);
							}
						}
						Q[S - 2] = MultiplyQuat(FindQuatBetweenNormals(Tangent, SafeNormalize(P[S - 1] - P[S - 2])), Frame);
					}
					else
					{
						MaterialFrames(S, P, Q);
						if (Group->bSolveBend)
						{
							for (int32 Node = 3; Node < S; Node += 2)
							{
								Bend(Node, BendLambda[Node], BendC, BendW, BendDamping, false);
							}
							for (int32 Node = 2; Node < S; Node += 2)
							{
								Bend(Node, BendLambda[Node], BendC, BendW, BendDamping, false);
							}
						}
					}
					if (bSolveCollision)
					{
						for (int32 Node = 2; Node < S; ++Node)
						{
							Collide(Node, false);
						}
					}
				}
				for (int32 Node = 0; Node < S; ++Node)
				{
					V[Node] = (P[Node] - Prev[Node]) * InvDt;
				}
				if (bRods)
				{
					// the angular velocities, from how each orientation turned over the step
					for (int32 Node = 0; Node < S; ++Node)
					{
						const FWideQuat Before(-PrevQ[Node].X, -PrevQ[Node].Y, -PrevQ[Node].Z, PrevQ[Node].W);
						const FWideQuat Turned = MultiplyQuat(Q[Node], Before);
						for (int32 Lane = 0; Lane < WideCount; ++Lane)
						{
							const FQuat4f Delta = Turned.Lane(Lane);
							const FVector3f Axis(Delta.X, Delta.Y, Delta.Z);
							const float AxisLength = Axis.Size();
							Spin[Node].SetLane(Lane, AxisLength < 1e-8f ? Axis * (2.f / StepTime) : Axis * (2.f * FMath::Atan2(AxisLength, Delta.W) / (AxisLength * StepTime)));
						}
					}
				}

				// the projection passes: from the root to the tip, each node onto its constraint
				if (Group->bProjectStretch)
				{
					for (int32 Node = 2; Node < S; ++Node)
					{
						FWide Lambda = FWide::Zero();
						Stretch(Node, Lambda, ProjectStretchC, ProjectStretchW, 0.f, true);
					}
				}
				if (bRods)
				{
					RodFrames();
					if (Group->bProjectBend)
					{
						for (int32 Node = 1; Node < S; ++Node)
						{
							FWide3 Lambda = FWide3::Zero();
							RodBend(Node, Lambda, ProjectRodBendW, FWide::Zero(), true);
						}
						for (int32 Node = 2; Node < S; ++Node)
						{
							FWide3 Lambda = FWide3::Zero();
							RodStretch(Node, Lambda, BendC, ProjectRodStretchW, true);
						}
					}
				}
				else
				{
					MaterialFrames(S, P, Q);
					if (Group->bProjectBend)
					{
						for (int32 Node = 2; Node < S; ++Node)
						{
							FWide3 Lambda = FWide3::Zero();
							Bend(Node, Lambda, ProjectBendC, ProjectBendW, 0.f, true);
						}
					}
				}
				if (bProjectCollision)
				{
					Clock.End(Section_Constraints);
					GatherCollisions(Step, TimeFraction);
					Clock.End(Section_Gather);
					for (int32 Node = 2; Node < S; ++Node)
					{
						Collide(Node, true);
					}
				}
			}
			// (the springs solver keeps the root's orientation only: the others are transported from it when needed)
			for (int32 Node = 0; Node < (bRods ? S : 1) && NumSteps > 0; ++Node)
			{
				QState[Node] = Q[Node];
			}
			// (which strands hang over two sides of a body, and which have a node that is no number: for the next frames)
			if (Overrides.MendAfter > 0.f)
			{
				FWide Sound = FWide::One();
				FWide3 Sum = P[0];
				for (int32 Node = 1; Node < S; ++Node)
				{
					const FWide3 Edge = P[Node] - P[Node - 1];
					const FWide Longest = RestL[Node] * CaughtTimes + FWide(CaughtMore);
					Sound = Select(GreaterEqual(Longest * Longest, Dot(Edge, Edge)), Sound, FWide::Zero());
					Sum += P[Node];
				}
				for (int32 Lane = 0; Lane < WideCount && Packet * WideCount + Lane < NumStrands; ++Lane)
				{
					float& Caught = StrandCaught[Packet * WideCount + Lane];
					if (Sound.Lane(Lane) > 0.f)
					{
						Caught = 0.f;
						continue;
					}
					const FVector3f Total = Sum.Lane(Lane);
					Caught = FMath::IsFinite(Total.X) && FMath::IsFinite(Total.Y) && FMath::IsFinite(Total.Z) ? FMath::Max(Caught, 0.f) + DeltaTime : -1.f;
					++ChunkScratch.Caught;
				}
			}
		}

		Clock.End(Section_Constraints);

		// ---- the strands' mass and momentum into the velocity grid, the nodes' bounds, the guides' points
		const float GridCell = BuildLength;
		// (the packet's values pass through plain arrays once, then each strand reads its own)
		alignas(16) float Where[MaxStrandSize][3][4];
		alignas(16) float Speed[MaxStrandSize][3][4];
		alignas(16) float Slope[MaxStrandSize][9][4];
		for (int32 Node = 0; Node < S; ++Node)
		{
			VectorStoreAligned(P[Node].X.V, Where[Node][0]);
			VectorStoreAligned(P[Node].Y.V, Where[Node][1]);
			VectorStoreAligned(P[Node].Z.V, Where[Node][2]);
			if (bBuildGrid)
			{
				VectorStoreAligned(V[Node].X.V, Speed[Node][0]);
				VectorStoreAligned(V[Node].Y.V, Speed[Node][1]);
				VectorStoreAligned(V[Node].Z.V, Speed[Node][2]);
				const FWide3* Rows[3] = { &GradientX[Packet * S + Node], &GradientY[Packet * S + Node], &GradientZ[Packet * S + Node] };
				for (int32 Row = 0; Row < 3; ++Row)
				{
					VectorStoreAligned(Rows[Row]->X.V, Slope[Node][Row * 3]);
					VectorStoreAligned(Rows[Row]->Y.V, Slope[Node][Row * 3 + 1]);
					VectorStoreAligned(Rows[Row]->Z.V, Slope[Node][Row * 3 + 2]);
				}
			}
		}
		for (int32 Lane = 0; Lane < WideCount; ++Lane)
		{
			const int32 Strand = Packet * WideCount + Lane;
			if (Strand >= NumStrands)
			{
				break;
			}
			FVector3f Nodes[MaxStrandSize];
			FVector3f GroomNodes[MaxStrandSize];
			for (int32 Node = 0; Node < S; ++Node)
			{
				Nodes[Node] = FVector3f(Where[Node][0][Lane], Where[Node][1][Lane], Where[Node][2][Lane]);
				GroomNodes[Node] = Pose.SimToGroom.TransformPosition(Nodes[Node]);
				if (FMath::IsFinite(Nodes[Node].X + Nodes[Node].Y + Nodes[Node].Z))
				{
					ChunkScratch.Bounds += Nodes[Node];
				}
			}
			if (bBuildGrid)
			{
				for (int32 Node = 1; Node < S; ++Node)
				{
					const FVector3f DeltaP = Nodes[Node] - Nodes[Node - 1];
					const FVector3f NodeV(Speed[Node][0][Lane], Speed[Node][1][Lane], Speed[Node][2][Lane]);
					const FVector3f DeltaV = NodeV - FVector3f(Speed[Node - 1][0][Lane], Speed[Node - 1][1][Lane], Speed[Node - 1][2][Lane]);
					// (every node weighs one here; the segment's samples lie from the node on, along the segment)
					const float SegmentMass = Node == 1 ? 1.5f : (Node == S - 1 ? 1.5f : 1.f);
					const float SegmentLength = DeltaP.Size();
					const int32 NumSamples = FMath::IsFinite(SegmentLength) ? FMath::Min(FMath::CeilToInt32(SegmentLength / GridCell), 32) : 1;
					const FVector3f Gradient[3] = {
						FVector3f(Slope[Node][0][Lane], Slope[Node][1][Lane], Slope[Node][2][Lane]),
						FVector3f(Slope[Node][3][Lane], Slope[Node][4][Lane], Slope[Node][5][Lane]),
						FVector3f(Slope[Node][6][Lane], Slope[Node][7][Lane], Slope[Node][8][Lane]) };
					for (int32 Sample = 0; Sample < NumSamples; ++Sample)
					{
						const float Coord = (0.5f + float(Sample)) / float(NumSamples);
						SplatGrid(ChunkScratch, Nodes[Node] + DeltaP * Coord, SegmentMass / float(NumSamples), NodeV + DeltaV * Coord, Gradient);
					}
				}
			}
			Clock.End(Section_GridSplat);
			WritePoints(Strand, Frames[Lane], GroomNodes, ChunkScratch.PointBounds);
			Clock.End(Section_Points);
		}
	}

}
