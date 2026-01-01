#pragma once

#include "CoreMinimal.h"

#include <atomic>

#include "Components/SkeletalMeshComponent.h"
#include "MwhClothLayers.h"
#include "MwhGarmentStrings.h"
#include "MwhOutfitFit.h"
#include "MwhGarmentComponent.generated.h"

/**
 * A garment's component. The engine draws a cloth's render vertices along the normals its simulation gives the particles: the mean of the triangles round each. Cloth that
 * is folded back on itself (a pleat: the panel one sees, the panel under it that faces the other way) has no such normal: the two cancel, and the drawn shading is noise. A
 * garment made so says which of its simulation mesh's triangles count (UMwhOutfitSizeData::ClothNormalTriangles, the panels one sees), and the normals the renderer gets are
 * made from those alone, as the mapping is (MwhOutfitFit::RefitClothMapping).
 *
 * Its cloth is given its colliders each frame before it solves (UMwhSecondaryComponent). The engine takes a move of the component as a reason to fetch them anew: it clears all
 * that were given and puts back only those of its own collision sources, of which a garment has none, just before the solve. So while the character moved as a whole (the
 * turntable, the lift onto the floor) the cloth was solved without a body in it. The cloth reads the component's transform at every solve in any case.
 *
 * Wide trousers have some 30 cm of cloth more behind a bent knee than there is room for, and the solver knows no cloth against cloth: the thigh's went through the calf's, drawn
 * as notches and shards one could look into. What is drawn is parted there (FKneeCloth): the thigh's cloth stays on the thigh's side of the plane that halves the bend, the
 * calf's on the calf's, and the two are evened out round the knee. The simulation itself does not know of it.
 * And where one garment that moves is worn over another, what the renderer gets of the two is put in order here (MwhClothLayers).
 */
UCLASS(Transient)
class METAWEBHUMAN_API UMwhGarmentComponent : public USkeletalMeshComponent
{
	GENERATED_BODY()

public:
	/** Per clothing asset of the worn mesh (its index there), the corners of the triangles that make its normals; empty: the engine's own normals */
	void SetClothNormalTriangles(int32 MeshAsset, TConstArrayView<uint32> Corners);
	/** What of one clothing asset's simulation mesh lies under another part of the same cloth and is drawn where that part went (MwhClothLoose::Follow) */
	struct FClothFollowers
	{
		/** A particle, the three particles of the triangle it lay under at the fit, and its place there: A + X (B - A) + Y (C - A) + Z n, n the triangle's unit normal */
		struct FOne
		{
			int32 Particle = 0;
			int32 Corner[3] = { 0, 0, 0 };
			FVector3f Place = FVector3f::ZeroVector;
			/** How much of that place it takes, the rest is where it was solved (1: all; less for one that lay deep under its triangle) */
			float Share = 1.f;
		};
		/** In the order they are placed: one whose triangle has a follower among its corners comes after that one */
		TArray<FOne> Followers;
		/** The cloth's own triangles, which make the normals of what was moved */
		TArray<uint32> Triangles;
		int32 NumParticles = 0;
	};
	/** Per clothing asset of the worn mesh, those of its particles that follow another part of it each frame, after the solve (null: none, as solved) */
	void SetClothFollowers(int32 MeshAsset, TSharedPtr<const FClothFollowers, ESPMode::ThreadSafe> Followers);
	/** A part of one clothing asset that is drawn where its bones take it, moved by the mean swing of the cloth round each place (MwhClothLoose::Hood, Band) */
	struct FMeanSwing
	{
		/** The particles that are asked where the bones take them (their index in the cloth), their places as fitted, and their bones: FirstBone[A] to FirstBone[A + 1] in Bone and BoneWeight */
		TArray<int32> Asked;
		TArray<FVector3f> Rest;
		TArray<int32> FirstBone, Bone;
		TArray<float> BoneWeight;
		/** The garment's bones that are meant by Bone */
		TArray<int32> Bones;
		/** The part's own particles (as indices into Asked), how much of the mean's place each takes, the most it is moved off its bones' place (cm), and whose swing the mean is
		 *  taken from: First[P] to First[P + 1] in Of (indices into Asked) and Weight (one in all) */
		TArray<int32> Particles;
		TArray<float> Share, Limit;
		TArray<int32> First, Of;
		TArray<float> Weight;
		/** The cloth's own triangles, which make the normals of what was moved */
		TArray<uint32> Triangles;
		int32 NumParticles = 0;
	};
	/** Per clothing asset of the worn mesh, its hood (null: none, or drawn as solved) */
	void SetClothHood(int32 MeshAsset, TSharedPtr<const FMeanSwing, ESPMode::ThreadSafe> Hood);
	/** ... and its lower end: before the rules that keep it over trousers and thighs, which have the last word */
	void SetClothBand(int32 MeshAsset, TSharedPtr<const FMeanSwing, ESPMode::ThreadSafe> Band);
	/** The cost of both in the last frame drawn (ms; the line UE_RUN MWH_CLOTH_LAYERS) */
	float GetHoodMs() const { return HoodMs; }
	/** The cloth of one clothing asset that hangs round two legs, as fitted at rest */
	struct FKneeCloth
	{
		/** Its simulation mesh's triangles, and their edges once each */
		TArray<uint32> Corners;
		TArray<FIntPoint> Edges;
		/** Per particle: the leg it hangs round (0 left, 1 right; INDEX_NONE: held, or no leg's) and how far under that knee it is at rest (cm; over it: negative) */
		TArray<int8> Leg;
		TArray<float> Under;
		/** How far round the knee a point goes to the middle of its neighbours, in passes of a half (1.5: three; 4 at most) */
		float Even = 0.5f;
	};
	/** The parting behind bent knees for a clothing asset of the worn mesh (its index there); no particles: none */
	void SetClothKnees(int32 MeshAsset, FKneeCloth&& Cloth);
	/** Per clothing asset of the worn mesh, its pleats, whose folds are put between the simulated knife edges each frame (MwhOutfitFit::FoldPleats); none: as simulated */
	void SetClothPleats(int32 MeshAsset, TSharedPtr<const MwhOutfitFit::FPleats> InPleats);
	bool HasClothPleats() const { return !Pleats.IsEmpty(); }
	/** The arms and hands of this frame in this component's space, which the drawn pleats keep off (MwhOutfitFit::HangPleats): capsules, two ends each (place, radius) */
	void SetClothArms(TArray<FVector4f> InArms);
	/** The angle of the thigh that is lifted furthest, from straight down (degrees), and both as capsules (this component's space; two ends each: place, radius): cloth that lies on them is no
	 *  rolled pleat, and none is drawn into them (MwhOutfitFit::UnrollPleats), nor what is flattened (MwhClothLayers::FlattenFolds) */
	void SetClothThighs(float Degrees, TArray<FVector4f> Ends) { ThighDegrees = Degrees; ThighEnds = MoveTemp(Ends); }
	/** The skin beside the pleats' upper rows as it was found at the fit, and its places and normals in this frame (this component's space; empty: none is asked for) */
	void SetClothPleatSkin(MwhOutfitFit::FPleatSkin&& Skin) { PleatSkin = MoveTemp(Skin); FloorPoints.Reset(); FloorNormals.Reset(); }
	const MwhOutfitFit::FPleatSkin& GetClothPleatSkin() const { return PleatSkin; }
	void SetClothFloor(TArray<FVector3f>&& Points, TArray<FVector3f>&& Normals) { FloorPoints = MoveTemp(Points); FloorNormals = MoveTemp(Normals); }
	float GetFloorMs() const { return FloorMs; }
	int32 GetFloorMoved() const { return FloorMoved; }
	float GetFloorMostCm() const { return FloorMostCm; }
	/** Whether pleated cloth takes the normals of the panels one sees (mwh.Cloth.PleatNormals) */
	static bool UsesPanelNormals();

	/** Per clothing asset of the worn mesh, what stays the same of its simulation mesh, for the garments worn over and under it (null: it takes no part) */
	void SetClothSheet(int32 MeshAsset, TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe> Sheet);
	/** The garments this one's cloth is put in order with: it stays behind Over's cloth (null: nothing hangs over it), and is pushed out by what of Under gives no way */
	void SetClothOrder(const UMwhGarmentComponent* Over, TConstArrayView<const UMwhGarmentComponent*> Under, const MwhClothLayers::FOrder& Behind, const MwhClothLayers::FOrder& Pushed);
	/** How far the upright open edges of this one's cloth are evened out (MwhClothLayers::EvenEdges; 0: they are drawn as solved) */
	void SetClothEdges(float Share) { EdgeShare = Share; }
	/** How far its cloth's sharp creases are eased (MwhClothLayers::EaseCreases; 0: as solved) */
	void SetClothEase(float Share) { EaseShare = Share; }
	/** How far cloth folded flat on itself is opened (MwhClothLayers::OpenCreases; 0: as solved) */
	void SetClothOpen(float Share) { OpenShare = Share; }
	/** In how many passes cloth that is folded sharply on itself is flattened (MwhClothLayers::FlattenFolds; 0: as solved) */
	void SetClothFlatten(int32 Passes) { FlattenPasses = Passes; }
	bool FlattensFolds() const { return FlattenPasses > 0; }
	/** The garment's wide sleeves keep this far in front of its own body's cloth (cm; 0: as solved, one goes into the other; MwhClothLayers::KeepOver) */
	void SetClothSleeveOver(float GapCm) { SleeveOverCm = GapCm; }
	/** ... the body's triangles and the sleeves' free particles of a simulation mesh (null: it has no wide sleeves) */
	void SetClothSleeves(int32 MeshAsset, TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe> Body, TArray<int32> Sleeve);
	/** How many times the small waves are taken out of its cloth (MwhClothLayers::Broaden; 0: as solved) */
	void SetClothBroad(int32 Passes) { BroadPasses = Passes; }
	/** How deep what laps under another part of this one's own cloth is kept under it, times its depth at rest, and how far it is brought back at most (cm) (MwhClothLayers::KeepFlaps; 0: as solved) */
	void SetClothFlaps(float Share, float MostCm) { FlapShare = Share; FlapMostCm = MostCm; }
	/** How fast (cm a second) what the drawing changes of this one's solved cloth (the calls above, the order of the layers) may come and go for each particle: a flap that is brought back under
	 *  the cloth over it, or a crease that opens, would else jump from one frame to the next (0: it may) */
	void SetClothSteady(float CmPerSecond) { SteadySpeed = CmPerSecond; }
	/** The cloth starts again (another pose, another fit): what was changed of it in the frame before holds nothing back in the next */
	void ForgetClothSteady();
	/** (cycle 8, mwh.Cloth.Layers.Tops) A top over a bottom, without a coat. Top: for a bottom whose cloth hangs, the top whose hem it stays behind (as that is drawn: skinned while the arms
	 *  are up), by Behind.MostCm at most. Bottom: for a top, the bottom whose cloth pushes its free cloth out (null: none) */
	void SetClothTopOrder(const UMwhGarmentComponent* Top, const MwhClothLayers::FOrder& Behind, const UMwhGarmentComponent* Bottom, const MwhClothLayers::FOrder& Pushed);
	/** Per clothing asset of a top, its cloth without the sleeves: the layer that lies over a bottom (null: it takes no part) */
	void SetClothTrunkSheet(int32 MeshAsset, TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe> Sheet);
	/** (cycle 8, mwh.Cloth.Layers.TopLegs) The wearer's thighs under a top: capsules on bones of this garment's own skeleton (Bones; InBone: two ends each in the bone's space, place and radius) and
	 *  the same capsules of this frame in this component's space (Ends; none: nothing is done). After the solve the top's trunk is pushed out of them until each particle is as far off each as in
	 *  the garment's rest shape, or as far as the cloth that lies on the thighs at rest does in the mean (MwhClothLayers::PushOutOf): the hem rides up on the lap whatever is worn on the legs.
	 *  Key: what the capsules were made for; the rest distances are made anew when it, the mesh or a trunk sheet changes. Game thread */
	void SetClothLegs(uint32 Key, TConstArrayView<FName> Bones, TConstArrayView<FVector4f> InBone, TArray<FVector4f> Ends);
	/** ... and (mwh.Cloth.Layers.TopLegs 3) the hem rides up over them as one ring instead (MwhClothLayers::RideOverThighs). FrontInBone, Fronts: per capsule the thigh's front, the way the
	 *  body looks at rest, in the bone's space and in this component's space now; none: the push as before. ClearCm: how far over the capsules the roof lies (less than nothing: as far as this
	 *  garment's own cloth lies off them at rest, measured). Call it before SetClothLegs. Game thread */
	void SetClothLegFronts(TConstArrayView<FVector3f> FrontInBone, TArray<FVector3f> Fronts, float ClearCm);
	/** The floor its hanging cloth lies on (MwhClothLayers::KeepOverFloor): its height in the world (cm), how far over it the cloth lies, how far outwards what was under it goes */
	void SetClothFloor(bool bOn, float WorldZ = 0.f, float LiesCm = 0.f, float Spread = 0.f) { bClothFloor = bOn; FloorWorldZ = WorldZ; FloorLiesCm = LiesCm; FloorSpread = Spread; }
	/** (cycle 8, mwh.Cloth.Layers.Shins) The wearer's lower legs and feet under cloth that hangs: capsules on bones of this garment's own skeleton (Bones; InBone: two ends each in the bone's space,
	 *  place and radius; the first Calves of them are lower legs, the others parts of a foot) and the same capsules of this frame in this component's space (Ends; none: nothing is done).
	 *  Mode: mwh.Cloth.Layers.Shins. Game thread */
	void SetClothShins(TConstArrayView<FName> Bones, TConstArrayView<FVector4f> InBone, TArray<FVector4f> Ends, int32 Calves, int32 Mode);
	/** For checks (mwh.Cloth.Layers.ShinsDump): the cloth of the next Frames frames with the legs under it, one file per clothing asset, <Prefix>_<asset>.bin (per frame: 6 int32 (frame, particles,
	 *  capsule ends, lower legs, rounds, links), 4 float32 (the floor's height, the cloth's share in what is drawn, the frame's seconds, whether the floor is on), then float32: the particles as they
	 *  are drawn (x 3; after the legs' step when mwh.Cloth.Layers.Shins is on, so dump with 0 to try a rule offline and with 1 to check this one), as solved (x 3), the capsule ends (x 4), the rounds the solver was given (x 4), int32: their pairs; all in this component's space), and now <Prefix>_<asset>_tris.bin,
	 *  _free.bin, _rim.bin (uint8), _rest.bin (the particles at rest) and _restlegs.bin (the capsule ends at rest). Game thread */
	void DumpClothStride(const FString& Prefix, int32 Frames);
	bool IsDumpingStride() const { return StrideLeft.load() > 0; }
	/** ... what the solver is given this frame (UMwhSecondaryComponent::GetClothRounds), while a stride is written */
	void SetClothRounds(TArray<FVector4f> Spheres, TArray<FIntPoint> Links) { StrideRounds = MoveTemp(Spheres); StrideLinks = MoveTemp(Links); }
	/** For checks (mwh.Cloth.LayersDump): the last solve's cloth in the world, as solved and as drawn, with its sheets' triangles and its limits: <Prefix>_<asset>_solved.bin, _drawn.bin (float32 x 3),
	 *  _tris.bin, _trunk.bin (int32 x 3), _free.bin (float32). Game thread */
	void DumpCloth(const FString& Prefix) const;
	/** What that did in the last frame: particles moved, the furthest move (cm), its cost (ms) */
	void GetClothOrderStats(int32& OutMoved, float& OutMostCm, float& OutMs) const;

	/** The garment's strings, ropes that hang from it as it is drawn (null: it has none); Weights: LOD 0's, as the GPU skins with them */
	void SetStrings(TSharedPtr<const MwhGarmentStrings::FDef, ESPMode::ThreadSafe> Strings, TConstArrayView<FSkelMeshSkinWeightInfo> Weights) { Ropes.Set(MoveTemp(Strings), Weights); }
	bool HasStrings() const { return Ropes.Get() != nullptr; }
	/** Whether one sees the garment's cloth: with the arms up it is drawn as it is skinned (one with strings keeps MwhGarmentStrings::LeastShare for them, which moves its cloth by nothing one sees) */
	bool IsDrawnFromCloth() const { return ClothBlendWeight > 1.5f * MwhGarmentStrings::LeastShare; }
	/** LOD 0's shape as it is skinned now (the pose corrections in): what the strings lie on */
	void SetStringShape(TConstArrayView<FVector3f> Lod0) { Ropes.SetShape(Lod0); }
	MwhGarmentStrings::FStats GetStringStats() const { return Ropes.GetStats(); }

	virtual void OnUpdateTransform(EUpdateTransformFlags UpdateTransformFlags, ETeleportType Teleport = ETeleportType::None) override;
	virtual void GetUpdateClothSimulationData_AnyThread(TMap<int32, FClothSimulData>& OutClothSimulData, FMatrix& OutLocalToWorld, float& OutClothBlendWeight) const override;

	/**
	 * One more update of the cloth in this frame, with the frame's pose and colliders, done here and now on the game thread: the cloth gets DeltaSeconds of its own time
	 * while the body stands (a cloth that starts again hangs before it is drawn: mwh.Cloth.Restart, MwhLiveClothRestart.cpp). The engine gives a cloth one update a frame and
	 * no way to make that one longer: its time is capped (MaxPhysicsDeltaTime) and smoothed over frames. Call it once the frame's own update is under way or done (after the ticks).
	 * EditContext: what the update is told, after it was filled from the component (null: nothing changed). False: no cloth to update.
	 */
	bool SimulateClothNow(float DeltaSeconds, TFunctionRef<void(class FClothingSimulationContextCommon&)> EditContext, TFunction<void(struct FClothingSimulationInstance&)> EditInstance = {});

private:
	/** This frame's particles of a garment's cloth, in another cloth's space */
	static TArray<FVector3f> ParticlesIn(const FClothSimulData& Data, const FTransform& Space);
	/** ... where the garment is drawn: between its skinned place (the cloth asset's own weights, the component's bones) and its solved one by the component's ClothBlendWeight */
	static TArray<FVector3f> ParticlesAsDrawn(const UMwhGarmentComponent& Other, int32 MeshAsset, const FClothSimulData& Data, const FTransform& Space);
	TMap<int32, TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>> ClothTrunkSheets;
	TWeakObjectPtr<const UMwhGarmentComponent> ClothTop, ClothBottom;
	MwhClothLayers::FOrder TopBehindOrder, BottomPushedOrder;
	bool bClothFloor = false;
	float FloorWorldZ = 0.f, FloorLiesCm = 0.f, FloorSpread = 0.f;
	/** SetClothLegs: this frame's capsule ends, and per clothing asset how far off each capsule each particle stays (capsule by capsule) */
	TArray<FVector4f> ClothLegs;
	TMap<int32, TArray<float>> ClothLegsClear;
	uint32 ClothLegsKey = 0;
	/** SetClothLegFronts: the thighs' fronts of this frame and in their bones' space, the roof's height, and per clothing asset the ride made of them (none: the thighs push) */
	TArray<FVector3f> ClothLegFronts, ClothLegFrontsInBone;
	float ClothLegsClearCm = -1.f;
	TMap<int32, TSharedPtr<const MwhClothLayers::FHemRide, ESPMode::ThreadSafe>> ClothLegRides;
	/** This frame's ride of a trunk's hem over the thighs, on particles in the cloth's own space; returns how many moved */
	int32 RideOverLegs(const MwhClothLayers::FHemRide& Ride, const FClothSimulData& Data, TArrayView<FVector3f> X, float& MostCm) const;
	/** SetClothShins: this frame's capsule ends, their bones and ends in the bones' space, how many are lower legs, the mode */
	TArray<FVector4f> ClothShins, ClothShinsInBone;
	TArray<FName> ClothShinBones;
	int32 ClothShinCalves = 0, ClothShinsMode = 0;
	/** SetClothShins: the clothing assets whose cloth has legs of its own (MwhClothLayers::HasLegs: none of it is laid over a lower leg), and what that was found for */
	TSet<int32> ClothShinLegs;
	uint32 ClothShinsKey = 0;
	/** SetClothShins, for cloth with legs of its own (MwhClothLayers::PushOffFeet): per clothing asset each particle's leg (the lower leg whose axis is nearer at rest: 0 or 1), and per
	 *  capsule the leg it is of (a foot's by its bone's side; INDEX_NONE: none) */
	TMap<int32, TArray<uint8>> ClothShinSide;
	TArray<int32> ClothShinLegOf;
	/** DumpClothStride: how many frames are still to be written, the last one written, the files' prefix, per clothing asset what was gathered, and what the solver was given */
	mutable std::atomic<int32> StrideLeft{ 0 };
	mutable uint64 StrideFrame = 0;
	mutable TMap<int32, TArray<uint8>> StrideBytes;
	FString StridePrefix;
	TArray<FVector4f> StrideRounds;
	TArray<FIntPoint> StrideLinks;

	TMap<int32, TArray<uint32>> NormalTriangles;
	TMap<int32, TSharedPtr<const FClothFollowers, ESPMode::ThreadSafe>> ClothFollowers;
	TMap<int32, TSharedPtr<const FMeanSwing, ESPMode::ThreadSafe>> ClothHoods, ClothBands;
	/** Moves a part's particles, which are in the space ToComponent comes from */
	void MoveByMean(const FMeanSwing& Part, const FTransform& ToComponent, TArrayView<FVector3f> X) const;
	mutable std::atomic<float> HoodMs = 0.f;
	TMap<int32, FKneeCloth> KneeCloths;
	/** Parts the points behind bent knees; whether it moved any */
	bool PartAtKnees(const FKneeCloth& Cloth, FClothSimulData& Data) const;
	TMap<int32, TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>> ClothSheets;
	TWeakObjectPtr<const UMwhGarmentComponent> ClothOver;
	TArray<TWeakObjectPtr<const UMwhGarmentComponent>> ClothUnder;
	MwhClothLayers::FOrder BehindOrder, PushedOrder;
	float EdgeShare = 0.f, OpenShare = 0.f, EaseShare = 0.f, FlapShare = 0.f, FlapMostCm = 0.f, SteadySpeed = 0.f;
	int32 BroadPasses = 0, FlattenPasses = 0;
	struct FWideSleeves
	{
		TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe> Body;
		TArray<int32> Sleeve;
	};
	TMap<int32, FWideSleeves> WideSleeves;
	float SleeveOverCm = 0.f;
	/** Went holds back what this frame's changes (Own against Solved) do beyond SteadySpeed; what is held back stays as far off the Thighs (ThighsAt) as MwhClothLayers::FlattenFolds leaves it.
	 *  Returns how many particles are off where they were solved */
	int32 HoldSteady(int32 MeshAsset, TConstArrayView<FVector3f> Solved, TConstArrayView<FVector4f> Thighs, TArrayView<FVector3f> Own) const;
	/** Per clothing asset how far each particle was drawn from where it was solved, in the frame before and in this one (the frame's data can be asked for more than once) */
	struct FWent
	{
		uint64 Frame = 0;
		TArray<FVector3f> Before, Now;
	};
	mutable TMap<int32, FWent> ClothWent;
	mutable FCriticalSection ClothWentLock;
	/** (written where the renderer's data is made, on any thread, once a frame) */
	mutable std::atomic<int32> OrderMoved = 0;
	mutable std::atomic<float> OrderMostCm = 0.f, OrderMs = 0.f;
	TMap<int32, TSharedPtr<const MwhOutfitFit::FPleats>> Pleats;
	TArray<FVector4f> ClothArms;
	/** (moved on where the renderer's data is made, once a frame) */
	mutable MwhGarmentStrings::FRopes Ropes;
	/** This frame's strings put behind the solver's particles; the share of the cloth to draw with */
	float DrawStrings(FClothSimulData& Own, const FMatrix& ToWorld, float Share) const;
	float ThighDegrees = 0.f;
	TArray<FVector4f> ThighEnds;
	/** Those capsules in the particles' space of one of this garment's cloths, or (Into) of another's */
	TArray<FVector4f, TInlineAllocator<4>> ThighsAt(const FClothSimulData& Cloth, const FTransform& Into) const;
	MwhOutfitFit::FPleatSkin PleatSkin;
	TArray<FVector3f> FloorPoints, FloorNormals;
	mutable std::atomic<float> FloorMs = 0.f, FloorMostCm = 0.f;
	mutable std::atomic<int32> FloorMoved = 0;
	/** Pleats as they are drawn, before they are folded (particles in the space Space comes from): unrolled, ironed, hung. A top worn over them asks for them so too */
	void HangOwnPleats(const MwhOutfitFit::FPleats& Folded, const FTransform& Space, TArrayView<FVector3f> InOut) const;
	/** Pleats outside the hip's skin (mwh.Cloth.PleatFloor); how many particles moved */
	int32 PutPleatsOverSkin(const MwhOutfitFit::FPleats& Folded, const FTransform& Space, TArrayView<FVector3f> InOut, float& OutMostCm) const;
};
