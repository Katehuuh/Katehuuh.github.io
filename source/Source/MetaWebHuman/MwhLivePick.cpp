// What the pointer is over on the character's meshes: a world ray against the face's and the body's LOD0 triangles as they are shown
// (round 6, tools). Orbit Selection centres its orbit on the point this finds; the Head Sculpt landmark click uses the model's own ray test.
#include "BoneContainer.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "MwhBodyTypes.h"
#include "MwhFaceVertexMap.h"
#include "MwhLiveFace.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"

namespace
{
	/** LOD0's triangle indices, if its index buffer keeps a CPU copy (none: Out stays empty) */
	void ReadLod0Indices(const USkeletalMesh* Mesh, TArray<uint32>& Out)
	{
		const FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
		if (RenderData && !RenderData->LODRenderData.IsEmpty() && RenderData->LODRenderData[0].MultiSizeIndexContainer.IsIndexBufferValid())
		{
			RenderData->LODRenderData[0].MultiSizeIndexContainer.GetIndexBuffer(Out);
		}
	}

	/** The nearest hit of a ray (in the mesh's own space) with a triangle list (Moller-Trumbore, front and back faces): its distance along the ray,
	 *  and where the triangle begins in Indices */
	bool NearestHit(const FVector3d& Origin, const FVector3d& Direction, const TArray<FVector3f>& Positions, const TArray<uint32>& Indices, double& InOutBest,
		int32* OutTriangle = nullptr)
	{
		bool bHit = false;
		const int32 NumPositions = Positions.Num();
		for (int32 Tri = 0; Tri + 2 < Indices.Num(); Tri += 3)
		{
			const uint32 A = Indices[Tri], B = Indices[Tri + 1], C = Indices[Tri + 2];
			if (A >= uint32(NumPositions) || B >= uint32(NumPositions) || C >= uint32(NumPositions))
			{
				continue;
			}
			const FVector3d P0(Positions[A]);
			const FVector3d E1 = FVector3d(Positions[B]) - P0;
			const FVector3d E2 = FVector3d(Positions[C]) - P0;
			const FVector3d P = FVector3d::CrossProduct(Direction, E2);
			const double Det = FVector3d::DotProduct(E1, P);
			if (FMath::Abs(Det) < 1.0e-12)
			{
				continue;
			}
			const double InvDet = 1.0 / Det;
			const FVector3d T = Origin - P0;
			const double U = FVector3d::DotProduct(T, P) * InvDet;
			if (U < 0.0 || U > 1.0)
			{
				continue;
			}
			const FVector3d Q = FVector3d::CrossProduct(T, E1);
			const double V = FVector3d::DotProduct(Direction, Q) * InvDet;
			if (V < 0.0 || U + V > 1.0)
			{
				continue;
			}
			const double Along = FVector3d::DotProduct(E2, Q) * InvDet;
			if (Along > 0.0 && Along < InOutBest)
			{
				InOutBest = Along;
				bHit = true;
				if (OutTriangle)
				{
					*OutTriangle = Tri;
				}
			}
		}
		return bHit;
	}

	/** Vertices as the GPU's skinning draws them: each moved by its bones' matrices (from the reference pose to the pose shown) */
	void SkinVertices(const TArray<FVector3f>& Rest, const TArray<FSkelMeshSkinWeightInfo>& Weights, const TArray<FMatrix44f>& Matrices, TArray<FVector3f>& Out)
	{
		Out.SetNumUninitialized(Rest.Num());
		for (int32 Vertex = 0; Vertex < Rest.Num(); ++Vertex)
		{
			const FSkelMeshSkinWeightInfo& W = Weights[Vertex];
			FVector3f Sum = FVector3f::ZeroVector;
			float Total = 0.f;
			for (int32 I = 0; I < MAX_TOTAL_INFLUENCES && W.Weights[I] > 0; ++I)
			{
				if (Matrices.IsValidIndex(int32(W.Bones[I])))
				{
					Sum += FVector3f(Matrices[int32(W.Bones[I])].TransformPosition(Rest[Vertex])) * float(W.Weights[I]);
					Total += float(W.Weights[I]);
				}
			}
			Out[Vertex] = Total > 0.f ? Sum / Total : Rest[Vertex];
		}
	}
}

bool AMwhLiveFace::RaycastMeshes(const FVector& Origin, const FVector& Direction, FVector& OutHit, bool* bOutBody) const
{
	double Best = TNumericLimits<double>::Max();
	bool bBody = false;
	const FVector Dir = Direction.GetSafeNormal();
	// the ray in a mesh's own space against its triangles (its length there is its length in the world, the transform being rigid)
	auto HitMesh = [&Origin, &Dir, &Best](const FTransform& ToWorld, const TArray<FVector3f>& Positions, const TArray<uint32>& Indices)
	{
		return NearestHit(ToWorld.InverseTransformPosition(Origin), ToWorld.InverseTransformVector(Dir).GetSafeNormal(), Positions, Indices, Best);
	};
	// the face: LOD0 as it was last written to the render buffers, in the pose shown (a clip, the webcam: the head moves with the body)
	if (FaceComponent && FaceMesh && FaceLods.IsValidIndex(0) && !FaceLods[0].IsEmpty())
	{
		if (PickFaceIndices.IsEmpty())
		{
			ReadLod0Indices(FaceMesh, PickFaceIndices);
		}
		TArray<FVector3f> Posed;
		const TArray<FMatrix44f>& FromAsset = FaceMesh->GetRefBasesInvMatrix();
		const FSkelMeshRefPoseOverride* Override = FaceComponent->GetRefPoseOverride().Get();
		const TArray<FMatrix44f>& RefInv = Override && Override->RefBasesInvMatrix.Num() == FromAsset.Num() ? Override->RefBasesInvMatrix : FromAsset;
		const TArray<FTransform>& Pose = FaceComponent->GetComponentSpaceTransforms();
		if (Pose.Num() >= RefInv.Num())
		{
			TArray<FMatrix44f> Matrices;
			Matrices.SetNumUninitialized(RefInv.Num());
			for (int32 Bone = 0; Bone < RefInv.Num(); ++Bone)
			{
				Matrices[Bone] = RefInv[Bone] * FMatrix44f(Pose[Bone].ToMatrixWithScale());
			}
			const int32 Head = FaceMesh->GetRefSkeleton().FindRawBoneIndex(TEXT("head"));
			if (FaceWeightsLod0.Num() == FaceLods[0].Num())
			{
				SkinVertices(FaceLods[0], FaceWeightsLod0, Matrices, Posed);
			}
			else if (Matrices.IsValidIndex(Head))
			{
				// (no rig yet, so no weights here: all of it with the head)
				Posed.Reserve(FaceLods[0].Num());
				for (const FVector3f& P : FaceLods[0])
				{
					Posed.Add(FVector3f(Matrices[Head].TransformPosition(P)));
				}
			}
		}
		HitMesh(FaceComponent->GetComponentTransform(), Posed.IsEmpty() ? FaceLods[0] : Posed, PickFaceIndices);
	}
	// the body (nearer than the face's hit, if any): LOD0 in the pose shown, whatever drives it (a clip, the webcam); without its skin weights at rest
	if (BodyComponent && BodyKit && BodyKit->Mesh && BodyStatus == EBodyStatus::Ready && !BodyLod0.IsEmpty())
	{
		if (PickBodyIndices.IsEmpty())
		{
			ReadLod0Indices(BodyKit->Mesh, PickBodyIndices);
		}
		TArray<FVector3f> Posed;
		TArray<FMatrix44f> Reference, Matrices;
		if (BodyWeightsLod0.Num() == BodyLod0.Num() && BodySkinMatrices(Reference, Matrices))
		{
			SkinVertices(BodyLod0, BodyWeightsLod0, Matrices, Posed);
		}
		bBody = HitMesh(BodyComponent->GetComponentTransform(), Posed.IsEmpty() ? BodyLod0 : Posed, PickBodyIndices);
	}
	if (Best == TNumericLimits<double>::Max())
	{
		return false;
	}
	OutHit = Origin + Dir * Best;
	if (bOutBody)
	{
		*bOutBody = bBody;
	}
	return true;
}

bool AMwhLiveFace::ReadSolidIndices() const
{
	if (!FaceComponent || !FaceMesh || !FaceLods.IsValidIndex(0) || FaceLods[0].IsEmpty() || !VertexMap || !VertexMap->Lods.IsValidIndex(0))
	{
		return false;
	}
	const TArray<int16>& DnaMesh = VertexMap->Lods[0].DnaMesh;
	if (PickSolidIndices.IsEmpty())
	{
		// (the lash cards, the eye's clear shell and its wet edge lie before the lids: a press there is on the skin behind them)
		TArray<bool> Solid;
		for (const FString& Name : VertexMap->DnaMeshNames)
		{
			Solid.Add(Name.StartsWith(TEXT("head_")) || Name.StartsWith(TEXT("eyeLeft_")) || Name.StartsWith(TEXT("eyeRight_")) || Name.StartsWith(TEXT("teeth_")));
		}
		TArray<uint32> All;
		ReadLod0Indices(FaceMesh, All);
		for (int32 Tri = 0; Tri + 2 < All.Num(); Tri += 3)
		{
			const int32 Mesh = DnaMesh.IsValidIndex(int32(All[Tri])) ? int32(DnaMesh[int32(All[Tri])]) : int32(INDEX_NONE);
			if (Solid.IsValidIndex(Mesh) && Solid[Mesh])
			{
				PickSolidIndices.Append(&All[Tri], 3);
			}
		}
	}
	// (an index buffer without a CPU copy: nothing to test with)
	return !PickSolidIndices.IsEmpty();
}

bool AMwhLiveFace::PickFaceVertex(const FVector& Origin, const FVector& Direction, FVector& OutVertex, FVector& OutNormal) const
{
	if (!ReadSolidIndices())
	{
		return false;
	}
	const TArray<int16>& DnaMesh = VertexMap->Lods[0].DnaMesh;
	const FTransform& ToWorld = FaceComponent->GetComponentTransform();
	const TArray<FVector3f>& Positions = FaceLods[0];
	const FVector LocalOrigin = ToWorld.InverseTransformPosition(Origin);
	const FVector LocalDirection = ToWorld.InverseTransformVector(Direction).GetSafeNormal();
	double Along = TNumericLimits<double>::Max();
	int32 Triangle = INDEX_NONE;
	if (!NearestHit(LocalOrigin, LocalDirection, Positions, PickSolidIndices, Along, &Triangle) || Triangle == INDEX_NONE)
	{
		return false;
	}
	// (the body before it, as the chest seen from below: the skin behind it is the inside of the neck, which nobody sees)
	if (BodyComponent && BodyKit && BodyKit->Mesh && BodyStatus == EBodyStatus::Ready && !BodyLod0.IsEmpty())
	{
		if (PickBodyIndices.IsEmpty())
		{
			ReadLod0Indices(BodyKit->Mesh, PickBodyIndices);
		}
		const FTransform& BodyToWorld = BodyComponent->GetComponentTransform();
		double Before = Along;
		if (NearestHit(BodyToWorld.InverseTransformPosition(Origin), BodyToWorld.InverseTransformVector(Direction).GetSafeNormal(), BodyLod0, PickBodyIndices, Before))
		{
			return false;
		}
	}
	const FVector Hit = LocalOrigin + LocalDirection * Along;
	int32 Nearest = INDEX_NONE;
	double NearestSquared = TNumericLimits<double>::Max();
	for (int32 Corner = 0; Corner < 3; ++Corner)
	{
		const int32 Vertex = int32(PickSolidIndices[Triangle + Corner]);
		const double Squared = FVector::DistSquared(FVector(Positions[Vertex]), Hit);
		if (Squared < NearestSquared)
		{
			NearestSquared = Squared;
			Nearest = Vertex;
		}
	}
	// (mesh 0 of the face's DNA is the head's skin: the model takes landmarks on that alone)
	if (!DnaMesh.IsValidIndex(Nearest) || DnaMesh[Nearest] != 0)
	{
		return false;
	}
	// the normal of all the triangles round the vertex, by their areas (a texture seam keeps the vertex twice, at one place), on the side the ray came from
	const FVector3f At = Positions[Nearest];
	const uint32 NumPositions = uint32(Positions.Num());
	auto Across = [&Positions](uint32 A, uint32 B, uint32 C)
	{
		return FVector::CrossProduct(FVector(Positions[B] - Positions[A]), FVector(Positions[C] - Positions[A]));
	};
	FVector Sum = FVector::ZeroVector;
	for (int32 Tri = 0; Tri + 2 < PickSolidIndices.Num(); Tri += 3)
	{
		const uint32 A = PickSolidIndices[Tri], B = PickSolidIndices[Tri + 1], C = PickSolidIndices[Tri + 2];
		if (A < NumPositions && B < NumPositions && C < NumPositions && (Positions[A] == At || Positions[B] == At || Positions[C] == At))
		{
			Sum += Across(A, B, C);
		}
	}
	const FVector Met = Across(PickSolidIndices[Triangle], PickSolidIndices[Triangle + 1], PickSolidIndices[Triangle + 2]);
	const double Side = FVector::DotProduct(Met, LocalDirection) > 0.0 ? -1.0 : 1.0;
	OutVertex = ToWorld.TransformPosition(FVector(At));
	OutNormal = ToWorld.TransformVectorNoScale(Sum.GetSafeNormal() * Side);
	return true;
}

bool AMwhLiveFace::FindHiddenByHead(const FVector& Eye, TConstArrayView<FVector> Points, float Nearer, float Reach, TArray<bool>& OutHidden) const
{
	OutHidden.Reset();
	if (Points.IsEmpty() || !ReadSolidIndices())
	{
		return false;
	}
	const FTransform& ToWorld = FaceComponent->GetComponentTransform();
	const TArray<FVector3f>& Positions = FaceLods[0];
	const FVector3f From(ToWorld.InverseTransformPosition(Eye));
	TArray<FVector3f> Local;
	Local.Reserve(Points.Num());
	FVector3f Middle = FVector3f::ZeroVector;
	int32 Known = 0;
	for (const FVector& Point : Points)
	{
		const FVector3f& At = Local.Add_GetRef(FVector3f(ToWorld.InverseTransformPosition(Point)));
		if (!Point.IsZero())
		{
			Middle += At;
			++Known;
		}
	}
	const FVector3f Forward = Known > 0 ? (Middle / float(Known) - From).GetSafeNormal() : FVector3f::ZeroVector;
	if (Forward.IsZero())
	{
		return false;
	}
	FVector3f Side, Up;
	Forward.FindBestAxisVectors(Side, Up);
	// as the eye sees it: sideways and up as shares of the distance ahead, and that distance (cm; negative: not before the eye)
	auto Seen = [&From, &Forward, &Side, &Up](const FVector3f& At)
	{
		const FVector3f Way = At - From;
		const float Ahead = FVector3f::DotProduct(Way, Forward);
		return Ahead > 0.1f ? FVector3f(FVector3f::DotProduct(Way, Side) / Ahead, FVector3f::DotProduct(Way, Up) / Ahead, Ahead) : FVector3f(0.f, 0.f, -1.f);
	};
	FBox2f Around(ForceInit);
	for (int32 Index = 0; Index < Local.Num(); ++Index)
	{
		Local[Index] = Points[Index].IsZero() ? FVector3f(0.f, 0.f, -1.f) : Seen(Local[Index]);
		if (Local[Index].Z > 0.f)
		{
			Around += FVector2f(Local[Index].X, Local[Index].Y);
		}
	}
	if (!Around.bIsValid)
	{
		return false;
	}
	// a small depth picture of the head over the points' part of the view: about 3 mm a cell
	constexpr int32 Cells = 64;
	const float PerCell = FMath::Max(FMath::Max(Around.GetSize().X, Around.GetSize().Y), 1.0e-3f) / float(Cells - 2);
	const FVector2f Corner = Around.Min - FVector2f(PerCell, PerCell);
	auto InCells = [&Corner, PerCell](const FVector3f& At) { return FVector3f((At.X - Corner.X) / PerCell, (At.Y - Corner.Y) / PerCell, At.Z); };
	TArray<FVector3f> Skin;
	Skin.SetNumUninitialized(Positions.Num());
	for (int32 Vertex = 0; Vertex < Positions.Num(); ++Vertex)
	{
		Skin[Vertex] = InCells(Seen(Positions[Vertex]));
	}
	TArray<float> Nearest;
	Nearest.Init(TNumericLimits<float>::Max(), Cells * Cells);
	const uint32 NumPositions = uint32(Positions.Num());
	for (int32 Tri = 0; Tri + 2 < PickSolidIndices.Num(); Tri += 3)
	{
		const uint32 IndexA = PickSolidIndices[Tri], IndexB = PickSolidIndices[Tri + 1], IndexC = PickSolidIndices[Tri + 2];
		if (IndexA >= NumPositions || IndexB >= NumPositions || IndexC >= NumPositions)
		{
			continue;
		}
		const FVector3f& A = Skin[IndexA];
		const FVector3f& B = Skin[IndexB];
		const FVector3f& C = Skin[IndexC];
		// (clamped before they are made whole numbers: a point beside the view may be far out)
		const int32 MinX = FMath::CeilToInt32(FMath::Clamp(FMath::Min3(A.X, B.X, C.X) - 0.5f, 0.f, float(Cells)));
		const int32 MaxX = FMath::FloorToInt32(FMath::Clamp(FMath::Max3(A.X, B.X, C.X) - 0.5f, -1.f, float(Cells - 1)));
		const int32 MinY = FMath::CeilToInt32(FMath::Clamp(FMath::Min3(A.Y, B.Y, C.Y) - 0.5f, 0.f, float(Cells)));
		const int32 MaxY = FMath::FloorToInt32(FMath::Clamp(FMath::Max3(A.Y, B.Y, C.Y) - 0.5f, -1.f, float(Cells - 1)));
		const float Area = (B.X - A.X) * (C.Y - A.Y) - (C.X - A.X) * (B.Y - A.Y);
		if (MinX > MaxX || MinY > MaxY || FMath::Abs(Area) < 1.0e-8f || A.Z <= 0.f || B.Z <= 0.f || C.Z <= 0.f)
		{
			continue;
		}
		for (int32 Y = MinY; Y <= MaxY; ++Y)
		{
			for (int32 X = MinX; X <= MaxX; ++X)
			{
				const FVector2f At(float(X) + 0.5f, float(Y) + 0.5f);
				const float ShareB = ((At.X - A.X) * (C.Y - A.Y) - (C.X - A.X) * (At.Y - A.Y)) / Area;
				const float ShareC = ((B.X - A.X) * (At.Y - A.Y) - (At.X - A.X) * (B.Y - A.Y)) / Area;
				if (ShareB >= 0.f && ShareC >= 0.f && ShareB + ShareC <= 1.f)
				{
					float& Cell = Nearest[Y * Cells + X];
					Cell = FMath::Min(Cell, A.Z + ShareB * (B.Z - A.Z) + ShareC * (C.Z - A.Z));
				}
			}
		}
	}
	OutHidden.Reserve(Local.Num());
	for (const FVector3f& Point : Local)
	{
		bool bNoPartShows = true;
		if (Point.Z > 0.f)
		{
			// (and half a cell, the picture's own error: where the skin turns away from the eye, at the jaw, half a millimetre decides about the point itself)
			const FVector3f At = InCells(Point);
			const float Round = Reach / Point.Z / PerCell + 0.5f;
			auto CellAt = [](float Value) { return FMath::Clamp(FMath::FloorToInt32(Value), 0, Cells - 1); };
			for (int32 Y = CellAt(At.Y - Round); bNoPartShows && Y <= CellAt(At.Y + Round); ++Y)
			{
				for (int32 X = CellAt(At.X - Round); bNoPartShows && X <= CellAt(At.X + Round); ++X)
				{
					bNoPartShows = Point.Z - Nearer > Nearest[Y * Cells + X];
				}
			}
		}
		OutHidden.Add(bNoPartShows);
	}
	return true;
}
