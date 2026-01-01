// PUBLIC STUB. The hair solver of the published build (it follows the engine's own groom solver, so its source is not published) is not in this source set. This header keeps
// the interface the rest of the plugin uses, so the plugin builds; the group cannot be simulated (Init says so), and the groom is drawn in its animated pose.
#pragma once

#include "CoreMinimal.h"
#include "MwhHairSimAsset.h"
#include "MwhHairStyle.h"

namespace MwhHair
{
	/** A collision body of the physics asset, in simulation space */
	struct FCollisionElement
	{
		enum EType : uint8 { Box, Sphere, Capsule };

		EType Type = Sphere;
		bool bPhysics = true;
		FVector3f Extent = FVector3f::ZeroVector;
		FTransform3f Current = FTransform3f::Identity;
		FTransform3f Previous = FTransform3f::Identity;
		FTransform3f Rest = FTransform3f::Identity;
		FTransform3f RestHere = FTransform3f::Identity;
		float MaxRestDepth = TNumericLimits<float>::Max();
		bool bHost = false;
		bool bSkin = false;
		bool bOff = false;
		bool bOwnRest = false;
		bool bCarries = false;
	};

	/** What every group of a groom shares for one frame */
	struct FFramePose
	{
		TArray<FVector3f> TrackedPositions;
		TConstArrayView<FVector3f> TrackedRest;
		uint32 RestVersion = 0;
		FTransform3f GroomToSim = FTransform3f::Identity;
		FTransform3f SimToGroom = FTransform3f::Identity;
		TArray<FCollisionElement> Elements;
		int32 NumBoxes = 0;
		int32 NumSpheres = 0;
		int32 NumCapsules = 0;
		int32 NumHost = 0;
		bool bHostChanged = false;
		bool bHostBodyChanged = false;
		FQuat4f WorldToSimRotation = FQuat4f::Identity;
		FVector3f BoneLinearAcceleration = FVector3f::ZeroVector;
		FVector3f BoneAngularVelocity = FVector3f::ZeroVector;
		FVector3f BoneAngularAcceleration = FVector3f::ZeroVector;
		float DeltaTime = 0.f;
		float TimeDilation = 1.f;
		bool bPoseJump = false;
		FQuat4f HeadTurn = FQuat4f::Identity;
		FQuat4f HeadTurnPrev = FQuat4f::Identity;
		FVector3f HeadAcceleration = FVector3f::ZeroVector;
		FVector3f HeadVelocity = FVector3f::ZeroVector;
		FVector3f HeadVelocityChange = FVector3f::ZeroVector;
	};

	/** Developer overrides of a group's settings (0 or less: the asset's value) */
	struct FSolverOverrides
	{
		int32 SubSteps = 0;
		int32 Iterations = 0;
		int32 MaxIterations = 0;
		float StepScale = 1.f;
		bool bSweep = false;
		int32 Mode = 0;
		bool bViscosity = true;
		bool bCollision = true;
		FVector3f ExternalWind = FVector3f::ZeroVector;
		float AirDragScale = 1.f;
		float BendStiffnessScale = 1.f;
		float BendDampingScale = 1.f;
		float ViscosityScale = 1.f;
		float Makeup = 0.f;
		float MakeupLength = 0.f;
		float MakeupRodsFloor = 1.f;
		bool bRodsAsSprings = true;
		bool bProfile = false;
		bool bDebug = false;
		bool bNearestGrid = true;
		bool bSkinKeepsOut = true;
		float HostContact = -1.f;
		bool bNearestPerStep = true;
		bool bRestUpright = true;
		bool bResetOnce = true;
		float MendAfter = 0.f;
		FMwhHairStyle Style;
	};

	enum ESection : int32
	{
		Section_Targets,
		Section_GridSample,
		Section_Nearest,
		Section_Constraints,
		Section_Gather,
		Section_GridSplat,
		Section_Points,
		Section_Count
	};

	struct FGroupStats
	{
		int32 NumSteps = 0;
		int32 Iterations = 0;
		float SimulatedTime = 0.f;
		int32 Collisions = 0;
		int32 Caught = 0;
		int32 Laid = 0;
		int32 Home = 0;
		float SectionMs[Section_Count] = {};
	};

	/** The guide solver of one hair group. This stub simulates nothing: Init returns false, so no group is ever simulated. */
	class FGroupSim
	{
	public:
		bool Init(const UMwhHairSimAsset& Asset, int32 InGroupIndex, int32 InNumContexts);
		void RequestReset() {}
		int32 GetNumPackets() const { return 0; }
		int32 GetNumStrands() const { return 0; }
		int32 GetNumNodes() const { return 0; }
		int32 GetStrandSize() const { return 0; }
		const FMwhHairSimGroup& GetGroup() const { return Group; }
		void BeginFrame(const FFramePose& Pose, const FSolverOverrides& Overrides) {}
		void RunPackets(int32 Context, int32 First, int32 Last, const FFramePose& Pose) {}
		void EndFrame() {}
		const TArray<FVector3f>& GetPoints() const { return OutPoints; }
		const FBox3f& GetPointBounds() const { return OutBounds; }
		const FGroupStats& GetStats() const { return Stats; }
		void ComputeKinematicPoints(const FFramePose& Pose, TArray<FVector3f>& Out) const { Out.Reset(); }
		FString DescribeMakeup() const { return FString(); }
		void GetDebugNodes(const FFramePose& Pose, TArray<FVector3f>& OutNodes, TArray<int32>& OutBodies, TArrayView<int32> InOutNearest) const { OutNodes.Reset(); OutBodies.Reset(); }
		TConstArrayView<int32> GetDebugBodyHits() const { return {}; }
		TConstArrayView<uint8> GetDebugNodeHits() const { return {}; }
		TConstArrayView<float> GetDebugNodeDepths() const { return {}; }

	private:
		FMwhHairSimGroup Group;
		TArray<FVector3f> OutPoints;
		FBox3f OutBounds = FBox3f(ForceInit);
		FGroupStats Stats;
	};
}