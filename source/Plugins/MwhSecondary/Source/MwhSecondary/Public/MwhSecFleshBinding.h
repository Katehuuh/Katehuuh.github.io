#pragma once

#include "CoreMinimal.h"
#include "MwhSecFleshSim.h"

class UMwhSecFleshAsset;
class USkinnedMeshComponent;
namespace MwhSec { class FMeshRead; }

/**
 * A collider fitted to the body at hand, as a host passes it on to whatever else meets the body (a hair solver, a cloth
 * solver): a capsule on a bone, in the bone's space (centimetres), with a radius at each end of its axis.
 */
struct FMwhSecBodyCapsule
{
	FName Name;
	FName Bone;
	FVector3f A = FVector3f::ZeroVector;
	FVector3f B = FVector3f::ZeroVector;
	float RadiusA = 0.f;
	float RadiusB = 0.f;
	/** A ball's outward way at its foremost point, in its bone's space (zero for the other fits) */
	FVector3f Facing = FVector3f::ZeroVector;
	/**
	 * Over the vertices it was fitted to: how far it reaches out of the skin at most, and how far under the skin its
	 * surface lies at most (cm). What lies on the body is that much off the skin or in it where the capsule fits worst.
	 */
	float Outside = 0.f;
	float Inside = 0.f;
	/** The mean distance of those vertices from its surface (cm) */
	float Mean = 0.f;
};

/**
 * A point of the body's skin, as a host meets it with something that lies on the body (hair): where the skin is at rest and which way it faces, in
 * the component's reference pose, and the same in the space of the bone that holds most of the point.
 */
struct FMwhSecSkinPoint
{
	FName Bone;
	FVector3f Position = FVector3f::ZeroVector;
	FVector3f Normal = FVector3f::ZeroVector;
	FVector3f BonePosition = FVector3f::ZeroVector;
	FVector3f BoneNormal = FVector3f::ZeroVector;
	/** The bones that move its vertex most, up to four (indices into the body's reference skeleton; INDEX_NONE: none), and their weights (their sum is 1) */
	int32 Bones[4] = { INDEX_NONE, INDEX_NONE, INDEX_NONE, INDEX_NONE };
	float Weights[4] = { 0.f, 0.f, 0.f, 0.f };
	/**
	 * The radius of the largest ball that touches the skin here from inside and holds no other point of the skin (cm): the surface's own radius where it
	 * is convex (the top of a shoulder), half the body's thickness where it is thin. A ball larger than this that lies under the skin here stands out of
	 * the skin beside the point or behind it. Measured against every vertex of the body's LOD 0 in its rest shape, LargestFreeRadius at most
	 */
	float FreeRadius = LargestFreeRadius;
	/** No larger ball is looked for (cm) */
	static constexpr float LargestFreeRadius = 8.f;
	/** One of the arms' points (the upper arm and the shoulder's cap), not the trunk's */
	bool bLimb = false;
};

/**
 * A flesh asset bound to a body as the body is now: the rest state the solver needs, read from the component's LOD 0
 * (rest positions and normals, the skin weights and reference pose the GPU skins with, overrides included), the
 * colliders fitted to the body's own mesh, and the list of bones a frame's skin matrices are made for.
 *
 * Game thread. Rebuilt whenever the body's shape, weights or reference pose change; it is a few thousand vertex reads.
 */
struct MWHSECONDARY_API FMwhSecFleshBinding
{
	/** The bones the pose's skin matrices are for, as indices into the mesh's reference skeleton, and their inverse reference matrices */
	TArray<int32> SlotBones;
	TArray<FMatrix44f> SlotRefInverse;
	FMwhSecFleshRest Rest;
	/** Every collider of the asset that could be fitted (those the tissue does not meet too) */
	TArray<FMwhSecBodyCapsule> BodyCapsules;
	/** The trunk's skin as points: the flesh asset's skin proxy (its spacing apart), each on the bone that holds most of it; then the upper arms' (the limb points) */
	TArray<FMwhSecSkinPoint> SkinPoints;

	bool Build(const USkinnedMeshComponent& Component, const UMwhSecFleshAsset& Asset, FString& OutError);
	/** The points' FreeRadius, which Build leaves at the largest: every vertex of the body is asked about every point, and only what lies on the skin as balls (hair) reads it */
	static void FindFreeRadii(const MwhSec::FMeshRead& Mesh, TArrayView<FMwhSecSkinPoint> Points);
};
