// What the pointer is over on the character's meshes: a world ray against the face's and the body's LOD0 triangles as they are shown
// (round 6, tools). Orbit Selection centres its orbit on the point this finds; the Head Sculpt landmark click uses the model's own ray test.
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "MwhBodyTypes.h"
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

	/** The nearest hit of a ray (in the mesh's own space) with a triangle list (Moller-Trumbore, front and back faces): its distance along the ray */
	bool NearestHit(const FVector3d& Origin, const FVector3d& Direction, const TArray<FVector3f>& Positions, const TArray<uint32>& Indices, double& InOutBest)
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
			}
		}
		return bHit;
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
	// the face: LOD0 as it was last written to the render buffers
	if (FaceComponent && FaceMesh && FaceLods.IsValidIndex(0) && !FaceLods[0].IsEmpty())
	{
		if (PickFaceIndices.IsEmpty())
		{
			ReadLod0Indices(FaceMesh, PickFaceIndices);
		}
		HitMesh(FaceComponent->GetComponentTransform(), FaceLods[0], PickFaceIndices);
	}
	// the body (nearer than the face's hit, if any): LOD0 rest positions, or the pose an animation shows (the CPU skin the outfit's fit uses)
	if (BodyComponent && BodyKit && BodyKit->Mesh && BodyStatus == EBodyStatus::Ready && !BodyLod0.IsEmpty())
	{
		if (PickBodyIndices.IsEmpty())
		{
			ReadLod0Indices(BodyKit->Mesh, PickBodyIndices);
		}
		TArray<FVector3f> Outfit, Posed;
		const bool bPosed = AnimationIndex != INDEX_NONE && SkinOutfitAndBodyLod0(Outfit, Posed) && Posed.Num() == BodyLod0.Num();
		bBody = HitMesh(BodyComponent->GetComponentTransform(), bPosed ? Posed : BodyLod0, PickBodyIndices);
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
