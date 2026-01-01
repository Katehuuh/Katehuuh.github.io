#include "MwhGarmentComponent.h"

#include "BoneContainer.h"
#include "ClothPhysicalMeshData.h"
#include "ClothingAsset.h"
#include "ClothingSimulation.h"
#include "ClothingSimulationInstance.h"
#include "ClothingSimulationInterface.h"
#include "ClothingSystemRuntimeTypes.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/IConsoleManager.h"
#include "Misc/App.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeLock.h"
#include "MwhOutfitFit.h"
#include "Utils/ClothingMeshUtils.h"

namespace
{
	TAutoConsoleVariable<int32> CVarPleatNormals(TEXT("mwh.Cloth.PleatNormals"), 1,
		TEXT("1: pleated cloth is shaded by the normals of the panels one sees (UMwhOutfitSizeData::ClothNormalTriangles). 0: by the engine's, the mean of the folded layers, "
			"which cancel. Read each frame for the drawn normals, and when a garment is fitted for its mapping"));
	TAutoConsoleVariable<int32> CVarPleatIron(TEXT("mwh.Cloth.PleatIron"), 2,
		TEXT("How often the simulated knife edges of pleats are ironed straight from row to row before they are drawn (MwhOutfitFit::IronPleats; read each frame). 0: drawn as simulated: dark slits "
			"where one edge stood out of line"));
	TAutoConsoleVariable<int32> CVarPleatIronRound(TEXT("mwh.Cloth.PleatIronRound"), 3,
		TEXT("... and how often round the ring (read each frame; 1: before, the pleats beside a lifted thigh stood pinched like teeth in the Run)"));
	TAutoConsoleVariable<int32> CVarPleatEven(TEXT("mwh.Cloth.PleatEven"), 12,
		TEXT("How often the knife edges of pleats slide along their ring to stand evenly round it before they are drawn (MwhOutfitFit::HangPleats; read each frame). 0: where the simulation has them: "
			"pushed together over a lifted thigh, wide apart beside it"));
	TAutoConsoleVariable<int32> CVarPleatUnroll(TEXT("mwh.Cloth.PleatUnroll"), 1,
	TEXT("1: knife edges of pleats that the solver has rolled up over a lifted thigh are drawn hanging down again like the ones beside them (MwhOutfitFit::UnrollPleats; read each frame). 0: as "
		"simulated: a knot of pleats beside the thigh once a stride of the Run"));
TAutoConsoleVariable<float> CVarPleatLean(TEXT("mwh.Cloth.PleatLean"), 1.f,
	TEXT("... and how much of what a column of pleats leans out beyond the thighs is taken back (0..1; read each frame): the hem thrown up by a thigh in the Run stood out level, a horn on a heavy body. "
		"0: none"));
TAutoConsoleVariable<float> CVarPleatFlare(TEXT("mwh.Cloth.PleatFlare"), 1.f,
		TEXT("How much of a garment's own flare (UMwhOutfit::Drape: Flare, FlareGive) its pleats lean out below the sewn part (MwhOutfitFit::HangPleats; read each frame). 0: as simulated: a tube at "
			"rest, and the hem turned in under the seat in the Walk and the Run"));
	TAutoConsoleVariable<bool> CVarKeepClothColliders(TEXT("mwh.Cloth.KeepColliders"), true,
		TEXT("A garment's cloth keeps the colliders it was given for the frame when the character moves as a whole (the turntable, the lift onto the floor); 0: the engine clears "
			"them just before the solve, and legs and hands go through a hanging garment for as long as it turns (before)"));
	TAutoConsoleVariable<int32> CVarHoodOn(TEXT("mwh.Cloth.Loose.HoodDraw"), 1,
		TEXT("1: a hood fitted with mwh.Cloth.Loose.HoodCm is drawn by it; 0: as solved, without fitting it again (for comparison; read each frame)"));
	TAutoConsoleVariable<int32> CVarBandOn(TEXT("mwh.Cloth.Loose.BandDraw"), 1,
		TEXT("1: the lower end of a top fitted with mwh.Cloth.Loose.BandCm is drawn by it; 0: as solved, without fitting it again (for comparison; read each frame)"));
	TAutoConsoleVariable<float> CVarStringsGap(TEXT("mwh.Cloth.Strings.GapMm"), 1.2f, TEXT("A garment's strings (mwh.Cloth.Strings 1) lie this far over its cloth as it is drawn (mm; read each frame)"));
	TAutoConsoleVariable<float> CVarStringsAir(TEXT("mwh.Cloth.Strings.Air"), 2.5f, TEXT("... and lose this share of their speed to the air (per second)"));
	TAutoConsoleVariable<float> CVarStringsFriction(TEXT("mwh.Cloth.Strings.Friction"), 0.12f, TEXT("... and this share of their slide along the cloth they lie on (per step of 1/120 s)"));
	TAutoConsoleVariable<float> CVarStringsInertia(TEXT("mwh.Cloth.Strings.Inertia"), 0.35f,
		TEXT("... and feel this much of the chest's own motion, the rest carries them along (1: all of it: they flew up to the chin at every step of the Run)"));
	TAutoConsoleVariable<float> CVarStringsApart(TEXT("mwh.Cloth.Strings.Apart"), 0.6f,
		TEXT("... and stay at least this share of their eyelets' distance apart from side to side (0: before, they only did not go through each other, and lay on each other with the arms out)"));
	TAutoConsoleVariable<float> CVarStringsBend(TEXT("mwh.Cloth.Strings.BendDeg"), 22.f, TEXT("... and bend by this much at most in each centimetre (degrees)"));
	TAutoConsoleVariable<int32> CVarKneeParting(TEXT("mwh.Cloth.Drape.KneeParting"), 1,
		TEXT("1: hanging trousers that ask for it (UMwhOutfit::Drape, KneeParting) are drawn with the thigh's cloth and the calf's parted behind a bent knee and evened out there. 0: as "
			"simulated: the two went through each other. 2: evened out once at most: the calf's cloth began with a box's edge there. 3: twice at most (read each frame)"));
	TAutoConsoleVariable<int32> CVarClothLayersTopPleats(TEXT("mwh.Cloth.Layers.TopPleats"), 1,
		TEXT("When a pleated bottom is put in order with the top over it (mwh.Cloth.Layers.Tops 2; read each frame). 1: after its knife edges are ironed and hung (IronPleats, HangPleats), "
			"which carried them out in front of the hem again; the top is pushed out over the edges as hung. 0: before, as the solver left them"));
}

void UMwhGarmentComponent::OnUpdateTransform(EUpdateTransformFlags UpdateTransformFlags, ETeleportType Teleport)
{
	if (Teleport == ETeleportType::None && CVarKeepClothColliders.GetValueOnGameThread())
	{
		// (past USkeletalMeshComponent's own, which marks the cloth's transform as pending; its other work is for physics bodies, and a garment has none that anything asks)
		USkinnedMeshComponent::OnUpdateTransform(UpdateTransformFlags | EUpdateTransformFlags::SkipPhysicsUpdate, Teleport);
		return;
	}
	Super::OnUpdateTransform(UpdateTransformFlags, Teleport);
}

bool UMwhGarmentComponent::SimulateClothNow(float DeltaSeconds, TFunctionRef<void(FClothingSimulationContextCommon&)> EditContext, TFunction<void(FClothingSimulationInstance&)> EditInstance)
{
	// (follows Epic's own: SkeletalMeshComponent.cpp, UpdateClothSimulationContext and WritebackClothingSimulationData)
	check(IsInGameThread());
	if (GetClothingSimulationInstances().IsEmpty() || !GetSkeletalMeshAsset() || bDisableClothSimulation || IsClothingSimulationSuspended() || DeltaSeconds <= 0.f)
	{
		return false;
	}
	// (the frame's own update, if it still runs on its task: its result is written back first)
	WaitForExistingParallelClothSimulation_GameThread();
	for (FClothingSimulationInstance& Instance : GetClothingSimulationInstances())
	{
		if (!Instance.GetClothingSimulation())
		{
			continue;
		}
		// What USkeletalMeshComponent::UpdateClothSimulationContext does for the frame's own update (it is private): the pose, the teleport that was asked for, the
		// interactor's changes. Not its test of the root bone for a teleport nor a pending move of the component: those stay the frame's own update's
		Instance.FillContextAndPrepareTick(this, DeltaSeconds, /*bIsInitialization*/ false);
		Instance.SyncClothingInteractor();
		if (IClothingSimulationContext* Context = Instance.GetClothingSimulationContext())
		{
			EditContext(*static_cast<FClothingSimulationContextCommon*>(Context));
		}
		if (EditInstance)
		{
			EditInstance(Instance);
		}
		Instance.Simulate();
	}
	ClothTeleportMode = EClothingTeleportMode::None;
	// What USkeletalMeshComponent::WritebackClothingSimulationData does (private there; it runs only for an update that went through the engine's task)
	const USkinnedMeshComponent* Leader = LeaderPoseComponent.Get();
	if (Leader && GetLeaderBoneMap().Num() == 0)
	{
		CurrentSimulationData.Reset();
		return true;
	}
	for (TPair<int32, FClothSimulData>& Piece : CurrentSimulationData)
	{
		Piece.Value.Reset();
	}
	for (const FClothingSimulationInstance& Instance : GetClothingSimulationInstances())
	{
		if (Instance.GetClothingSimulation())
		{
			Instance.AppendSimulationData(CurrentSimulationData, this, Leader);
		}
	}
	for (TMap<int32, FClothSimulData>::TIterator Piece = CurrentSimulationData.CreateIterator(); Piece; ++Piece)
	{
		if (Piece.Value().IsReset())
		{
			Piece.RemoveCurrent();
		}
	}
	MarkRenderDynamicDataDirty();
	return true;
}

void UMwhGarmentComponent::SetClothNormalTriangles(int32 MeshAsset, TConstArrayView<uint32> Corners)
{
	if (Corners.IsEmpty())
	{
		NormalTriangles.Remove(MeshAsset);
	}
	else
	{
		NormalTriangles.Add(MeshAsset, TArray<uint32>(Corners));
	}
}

void UMwhGarmentComponent::SetClothFollowers(int32 MeshAsset, TSharedPtr<const FClothFollowers, ESPMode::ThreadSafe> Followers)
{
	if (Followers.IsValid() && !Followers->Followers.IsEmpty())
	{
		ClothFollowers.Add(MeshAsset, MoveTemp(Followers));
	}
	else
	{
		ClothFollowers.Remove(MeshAsset);
	}
}

void UMwhGarmentComponent::SetClothHood(int32 MeshAsset, TSharedPtr<const FMeanSwing, ESPMode::ThreadSafe> Hood)
{
	if (Hood.IsValid() && !Hood->Particles.IsEmpty())
	{
		ClothHoods.Add(MeshAsset, MoveTemp(Hood));
	}
	else
	{
		ClothHoods.Remove(MeshAsset);
	}
}

void UMwhGarmentComponent::SetClothBand(int32 MeshAsset, TSharedPtr<const FMeanSwing, ESPMode::ThreadSafe> Band)
{
	if (Band.IsValid() && !Band->Particles.IsEmpty())
	{
		ClothBands.Add(MeshAsset, MoveTemp(Band));
	}
	else
	{
		ClothBands.Remove(MeshAsset);
	}
}

void UMwhGarmentComponent::MoveByMean(const FMeanSwing& Hood, const FTransform& ToComponent, TArrayView<FVector3f> X) const
{
	const USkeletalMesh* Mesh = GetSkeletalMeshAsset();
	const USkinnedMeshComponent* Leader = LeaderPoseComponent.Get();
	if (!Mesh)
	{
		return;
	}
	// (the matrices the renderer skins the garment with in this frame, on into the space the cloth's particles are in)
	const TArray<FTransform>& Pose = Leader ? Leader->GetComponentSpaceTransforms() : GetComponentSpaceTransforms();
	const TArray<int32>& LeaderBones = GetLeaderBoneMap();
	const TArray<FMatrix44f>& Inverse = GetRefPoseOverride() ? GetRefPoseOverride()->RefBasesInvMatrix : Mesh->GetRefBasesInvMatrix();
	const FMatrix44f ToCloth(ToComponent.ToMatrixWithScale().Inverse());
	TArray<FMatrix44f, TInlineAllocator<64>> Matrices;
	for (const int32 Bone : Hood.Bones)
	{
		const int32 Posed = Leader ? (LeaderBones.IsValidIndex(Bone) ? LeaderBones[Bone] : INDEX_NONE) : Bone;
		if (!Inverse.IsValidIndex(Bone) || !Pose.IsValidIndex(Posed))
		{
			return;
		}
		Matrices.Add(Inverse[Bone] * FMatrix44f(Pose[Posed].ToMatrixWithScale()) * ToCloth);
	}
	const int32 NumAsked = Hood.Asked.Num();
	TArray<FVector3f, TInlineAllocator<768>> Skinned, Swing;
	Skinned.SetNumUninitialized(NumAsked);
	Swing.SetNumUninitialized(NumAsked);
	for (int32 A = 0; A < NumAsked; ++A)
	{
		const FVector3f& Rest = Hood.Rest[A];
		FVector3f Place = FVector3f::ZeroVector;
		for (int32 K = Hood.FirstBone[A]; K < Hood.FirstBone[A + 1]; ++K)
		{
			const FMatrix44f& M = Matrices[Hood.Bone[K]];
			Place += FVector3f(Rest.X * M.M[0][0] + Rest.Y * M.M[1][0] + Rest.Z * M.M[2][0] + M.M[3][0], Rest.X * M.M[0][1] + Rest.Y * M.M[1][1] + Rest.Z * M.M[2][1] + M.M[3][1],
				Rest.X * M.M[0][2] + Rest.Y * M.M[1][2] + Rest.Z * M.M[2][2] + M.M[3][2]) * Hood.BoneWeight[K];
		}
		Skinned[A] = Place;
		Swing[A] = X[Hood.Asked[A]] - Place;
	}
	for (int32 P = 0; P < Hood.Particles.Num(); ++P)
	{
		FVector3f Mean = FVector3f::ZeroVector;
		for (int32 K = Hood.First[P]; K < Hood.First[P + 1]; ++K)
		{
			Mean += Swing[Hood.Of[K]] * Hood.Weight[K];
		}
		const int32 A = Hood.Particles[P];
		FVector3f& Drawn = X[Hood.Asked[A]];
		Drawn += (Skinned[A] + Mean.GetClampedToMaxSize(Hood.Limit[P]) - Drawn) * Hood.Share[P];
	}
}

void UMwhGarmentComponent::SetClothKnees(int32 MeshAsset, FKneeCloth&& Cloth)
{
	if (Cloth.Leg.IsEmpty())
	{
		KneeCloths.Remove(MeshAsset);
	}
	else
	{
		KneeCloths.Add(MeshAsset, MoveTemp(Cloth));
	}
}

bool UMwhGarmentComponent::PartAtKnees(const FKneeCloth& Cloth, FClothSimulData& Data) const
{
	const USkinnedMeshComponent* Leader = LeaderPoseComponent.Get();
	auto& X = Data.Positions;   // (aligned arrays)
	if (!Leader || X.Num() != Cloth.Leg.Num() || X.Num() != Cloth.Under.Num() || X.Num() != Data.Normals.Num())
	{
		return false;
	}
	static const FName Joint[2][3] = { { TEXT("thigh_l"), TEXT("calf_l"), TEXT("foot_l") }, { TEXT("thigh_r"), TEXT("calf_r"), TEXT("foot_r") } };
	const TArray<FTransform>& Pose = Leader->GetComponentSpaceTransforms();
	auto Smooth = [](float T) { T = FMath::Clamp(T, 0.f, 1.f); return T * T * (3.f - 2.f * T); };
	// (the bend from which it begins and at which it is whole; how far behind the knee; how far up and down the leg; the gap at the plane, which opens over some cm of cloth)
	constexpr float FromDegrees = 30.f, ToDegrees = 60.f, BehindCm = 5.f, ReachCm = 32.f, GapCm = 0.3f, GapOverCm = 4.f;
	// (the evening out: whole up to 14 cm of cloth from the knee, none from 24)
	constexpr float EvenTo = 24.f, EvenOver = 10.f;
	const int32 Mode = CVarKneeParting.GetValueOnAnyThread();
	const float Even = Mode > 1 ? FMath::Min(Cloth.Even, 0.5f * float(Mode - 1)) : Cloth.Even;
	bool bParted = false;
	TArray<FVector3f> Mean;
	TArray<int32> Count;
	for (int32 Side = 0; Side < 2; ++Side)
	{
		FVector3f At[3];
		bool bThere = true;
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 Bone = Leader->GetBoneIndex(Joint[Side][K]);
			bThere &= Pose.IsValidIndex(Bone);
			// (the pose is in the component's space, as the renderer takes the cloth there. Data.Transform goes to the world: with it the cloth went astray as soon as the turntable turned the character)
			At[K] = bThere ? FVector3f(Data.ComponentRelativeTransform.InverseTransformPosition(Pose[Bone].GetLocation())) : FVector3f::ZeroVector;
		}
		const FVector3f Thigh = (At[1] - At[0]).GetSafeNormal(), Calf = (At[2] - At[1]).GetSafeNormal();
		const float On = bThere ? Smooth((FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(FVector3f::DotProduct(Thigh, Calf), -1.f, 1.f))) - FromDegrees) / (ToDegrees - FromDegrees)) : 0.f;
		if (On <= 0.f)
		{
			continue;
		}
		bParted = true;
		const FVector3f Down = (Thigh + Calf).GetSafeNormal(), Back = (Calf - Thigh).GetSafeNormal();
		for (int32 P = 0; P < X.Num(); ++P)
		{
			const float Under = Cloth.Under[P];
			if (Cloth.Leg[P] != Side || FMath::Abs(Under) >= ReachCm)
			{
				continue;
			}
			const FVector3f From = X[P] - At[1];
			const float Behind = FMath::Clamp(FVector3f::DotProduct(From, Back) / BehindCm, 0.f, 1.f);
			const float Along = FVector3f::DotProduct(From, Down), Gap = GapCm * FMath::Min(FMath::Abs(Under) / GapOverCm, 1.f);
			X[P] -= Down * (On * Behind * (Under < 0.f ? FMath::Max(Along + Gap, 0.f) : FMath::Min(Along - Gap, 0.f)));
		}
		// (half of the way to the neighbours' middle a pass: more at once would swing over it)
		for (float Left = FMath::Min(Even, 4.f); Left > 0.01f; Left -= 0.5f)
		{
			Mean.Init(FVector3f::ZeroVector, X.Num());
			Count.Init(0, X.Num());
			for (const FIntPoint& Edge : Cloth.Edges)
			{
				Mean[Edge.X] += X[Edge.Y];
				Mean[Edge.Y] += X[Edge.X];
				++Count[Edge.X];
				++Count[Edge.Y];
			}
			for (int32 P = 0; P < X.Num(); ++P)
			{
				if (Cloth.Leg[P] == Side && Count[P] > 0)
				{
					X[P] += (Mean[P] / float(Count[P]) - X[P]) * (FMath::Min(Left, 0.5f) * On * FMath::Clamp((EvenTo - FMath::Abs(Cloth.Under[P])) / EvenOver, 0.f, 1.f));
				}
			}
		}
	}
	return bParted;
}

void UMwhGarmentComponent::SetClothPleats(int32 MeshAsset, TSharedPtr<const MwhOutfitFit::FPleats> InPleats)
{
	if (InPleats.IsValid())
	{
		Pleats.Add(MeshAsset, MoveTemp(InPleats));
	}
	else
	{
		Pleats.Remove(MeshAsset);
	}
}

void UMwhGarmentComponent::SetClothArms(TArray<FVector4f> InArms)
{
	ClothArms = MoveTemp(InArms);
}

bool UMwhGarmentComponent::UsesPanelNormals()
{
	return CVarPleatNormals.GetValueOnGameThread() != 0;
}

void UMwhGarmentComponent::SetClothSheet(int32 MeshAsset, TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe> Sheet)
{
	if (Sheet.IsValid())
	{
		ClothSheets.Add(MeshAsset, MoveTemp(Sheet));
	}
	else
	{
		ClothSheets.Remove(MeshAsset);
	}
}

void UMwhGarmentComponent::SetClothSleeves(int32 MeshAsset, TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe> Body, TArray<int32> Sleeve)
{
	if (Body.IsValid() && !Sleeve.IsEmpty())
	{
		WideSleeves.Add(MeshAsset, FWideSleeves{ MoveTemp(Body), MoveTemp(Sleeve) });
	}
	else
	{
		WideSleeves.Remove(MeshAsset);
	}
}

void UMwhGarmentComponent::SetClothOrder(const UMwhGarmentComponent* Over, TConstArrayView<const UMwhGarmentComponent*> Under, const MwhClothLayers::FOrder& Behind, const MwhClothLayers::FOrder& Pushed)
{
	ClothOver = Over;
	ClothUnder.Reset();
	for (const UMwhGarmentComponent* Garment : Under)
	{
		ClothUnder.Add(Garment);
	}
	BehindOrder = Behind;
	PushedOrder = Pushed;
}

void UMwhGarmentComponent::GetClothOrderStats(int32& OutMoved, float& OutMostCm, float& OutMs) const
{
	OutMoved = OrderMoved;
	OutMostCm = OrderMostCm;
	OutMs = OrderMs;
}

TArray<FVector3f> UMwhGarmentComponent::ParticlesIn(const FClothSimulData& Data, const FTransform& Space)
{
	// (each cloth's particles are in the space of the bone it hangs from)
	const FTransform3f To(Data.Transform.GetRelativeTransform(Space));
	TArray<FVector3f> Out;
	Out.SetNumUninitialized(Data.Positions.Num());
	for (int32 P = 0; P < Out.Num(); ++P)
	{
		Out[P] = To.TransformPosition(Data.Positions[P]);
	}
	return Out;
}

void UMwhGarmentComponent::SetClothTopOrder(const UMwhGarmentComponent* Top, const MwhClothLayers::FOrder& Behind, const UMwhGarmentComponent* Bottom, const MwhClothLayers::FOrder& Pushed)
{
	ClothTop = Top;
	ClothBottom = Bottom;
	TopBehindOrder = Behind;
	BottomPushedOrder = Pushed;
}

void UMwhGarmentComponent::SetClothTrunkSheet(int32 MeshAsset, TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe> Sheet)
{
	if (Sheet.IsValid())
	{
		ClothTrunkSheets.Add(MeshAsset, MoveTemp(Sheet));
	}
	else
	{
		ClothTrunkSheets.Remove(MeshAsset);
	}
}

void UMwhGarmentComponent::SetClothLegFronts(TConstArrayView<FVector3f> FrontInBone, TArray<FVector3f> Fronts, float ClearCm)
{
	ClothLegFronts = MoveTemp(Fronts);
	ClothLegFrontsInBone = TArray<FVector3f>(FrontInBone);
	ClothLegsClearCm = ClearCm;
}

int32 UMwhGarmentComponent::RideOverLegs(const MwhClothLayers::FHemRide& Ride, const FClothSimulData& Data, TArrayView<FVector3f> X, float& MostCm) const
{
	if (ClothLegs.IsEmpty() || 2 * ClothLegFronts.Num() != ClothLegs.Num() || X.Num() != Ride.NumParticles)
	{
		return 0;
	}
	TArray<FVector4f, TInlineAllocator<4>> Legs;
	TArray<FVector3f, TInlineAllocator<2>> Fronts;
	for (const FVector4f& End : ClothLegs)
	{
		Legs.Emplace(FVector3f(Data.ComponentRelativeTransform.InverseTransformPosition(FVector(FVector3f(End)))), End.W);
	}
	for (const FVector3f& Front : ClothLegFronts)
	{
		Fronts.Add(FVector3f(Data.ComponentRelativeTransform.InverseTransformVectorNoScale(FVector(Front))));
	}
	return MwhClothLayers::RideOverThighs(Ride, Legs, Fronts, X, MostCm);
}

void UMwhGarmentComponent::SetClothLegs(uint32 Key, TConstArrayView<FName> Bones, TConstArrayView<FVector4f> InBone, TArray<FVector4f> Ends)
{
	ClothLegs = MoveTemp(Ends);
	const USkeletalMesh* Mesh = GetSkeletalMeshAsset();
	if (ClothLegs.IsEmpty() || !Mesh || InBone.Num() != 2 * Bones.Num() || ClothLegs.Num() != InBone.Num())
	{
		ClothLegs.Reset();
		return;
	}
	// (mwh.Cloth.Layers.TopLegs 3: the hem rides over the thighs; else they push each particle)
	const bool bRide = ClothLegFronts.Num() == Bones.Num() && ClothLegFrontsInBone.Num() == Bones.Num();
	Key = HashCombine(Key, bRide ? HashCombine(3u, GetTypeHash(ClothLegsClearCm)) : 0u);
	Key = HashCombine(Key, GetTypeHash(Mesh->GetFName()));
	for (const TPair<int32, TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>>& Trunk : ClothTrunkSheets)
	{
		Key = HashCombine(Key, HashCombine(PointerHash(Trunk.Value.Get()), uint32(Trunk.Value->Piece.Num())));
	}
	if (Key == ClothLegsKey)
	{
		return;
	}
	ClothLegsKey = Key;
	ClothLegsClear.Reset();
	ClothLegRides.Reset();
	// (the capsules where they are in this garment's rest shape: the component's own rest pose when a fit gave it one, as its skinning uses)
	const TArray<FMatrix44f>& FromAsset = Mesh->GetRefBasesInvMatrix();
	const FSkelMeshRefPoseOverride* Override = GetRefPoseOverride().Get();
	const TArray<FMatrix44f>& RestInv = Override && Override->RefBasesInvMatrix.Num() == FromAsset.Num() ? Override->RefBasesInvMatrix : FromAsset;
	TArray<FVector4f, TInlineAllocator<4>> Rest;
	TArray<FVector3f, TInlineAllocator<2>> RestFronts;
	for (int32 C = 0; C < Bones.Num(); ++C)
	{
		const int32 Bone = Mesh->GetRefSkeleton().FindBoneIndex(Bones[C]);
		if (!RestInv.IsValidIndex(Bone))
		{
			UE_LOG(LogTemp, Display, TEXT("UE_RUN MWH_CLOTH_LEGS mesh=%s no bone %s: the thighs do not push it"), *Mesh->GetName(), *Bones[C].ToString());
			return;
		}
		const FMatrix44f ToRest = RestInv[Bone].Inverse();
		Rest.Emplace(FVector3f(ToRest.TransformPosition(FVector3f(InBone[2 * C]))), InBone[2 * C].W);
		Rest.Emplace(FVector3f(ToRest.TransformPosition(FVector3f(InBone[2 * C + 1]))), InBone[2 * C + 1].W);
		if (bRide)
		{
			RestFronts.Add(FVector3f(ToRest.TransformVector(ClothLegFrontsInBone[C])).GetSafeNormal());
		}
	}
	for (const TPair<int32, TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>>& Trunk : ClothTrunkSheets)
	{
		const UClothingAssetCommon* Asset = Mesh->GetMeshClothingAssets().IsValidIndex(Trunk.Key) ? Cast<UClothingAssetCommon>(Mesh->GetMeshClothingAssets()[Trunk.Key]) : nullptr;
		if (!Asset || Asset->LodData.IsEmpty() || Asset->LodData[0].PhysicalMeshData.Vertices.Num() != Trunk.Value->Piece.Num())
		{
			continue;
		}
		const TArray<FVector3f>& Vertices = Asset->LodData[0].PhysicalMeshData.Vertices;
		const int32 Num = Vertices.Num();
		TArray<float>& Clear = ClothLegsClear.Add(Trunk.Key);
		Clear.SetNumUninitialized(Bones.Num() * Num);
		// (cloth that lay further off a thigh at rest than what lies on it there comes as near as that: the belly's in a deep bend. Within LiesWithinCm of the capsule it counts as lying on it)
		constexpr float LiesWithinCm = 3.f;
		double Sum = 0.0;
		int32 Lying = 0, Inside = 0;
		for (int32 C = 0; C < Bones.Num(); ++C)
		{
			for (int32 P = 0; P < Num; ++P)
			{
				FVector3f Way;
				const float Off = MwhClothLayers::OffCapsule(Vertices[P], Rest[2 * C], Rest[2 * C + 1], Way);
				Clear[C * Num + P] = Off;
				if (Trunk.Value->First[P] != Trunk.Value->First[P + 1] && FMath::Abs(Off) < LiesWithinCm)
				{
					Sum += Off;
					++Lying;
				}
				Inside += Off < 0.f ? 1 : 0;
			}
		}
		const float LiesCm = Lying > 0 ? FMath::Clamp(float(Sum / Lying), 0.3f, LiesWithinCm) : 1.f;
		for (float& Off : Clear)
		{
			Off = FMath::Min(Off, LiesCm);
		}
		// (the roof over a thigh lies as far over its capsule as this garment's own cloth does where it lies on the thighs at rest: that is what is worn on them, and what the capsule is too thin)
		MwhClothLayers::FHemRide Ride;
		if (bRide && MwhClothLayers::MakeHemRide(*Trunk.Value, Vertices, Rest, RestFronts, ClothLegsClearCm >= 0.f ? ClothLegsClearCm : LiesCm, Ride))
		{
			ClothLegRides.Add(Trunk.Key, MakeShared<const MwhClothLayers::FHemRide, ESPMode::ThreadSafe>(MoveTemp(Ride)));
		}
		const TSharedPtr<const MwhClothLayers::FHemRide, ESPMode::ThreadSafe>* Made = ClothLegRides.Find(Trunk.Key);
		UE_LOG(LogTemp, Display, TEXT("UE_RUN MWH_CLOTH_LEGS mesh=%s asset=%d capsules=%d particles=%d lying_on_them_at_rest=%d lies_cm=%.2f inside_at_rest=%d radius_cm=%.1f:%.1f ride=%d columns=%d band=%d "
			"followers=%d roof_cm=%.2f"), *Mesh->GetName(), Trunk.Key, Bones.Num(), Num, Lying, LiesCm, Inside, Rest[0].W, Rest[1].W, Made ? 1 : 0, Made ? (*Made)->NumColumns : 0, Made ? (*Made)->NumBand : 0,
			Made ? (*Made)->Followers.Num() : 0, Made ? (*Made)->ClearCm : 0.f);
	}
}

TArray<FVector3f> UMwhGarmentComponent::ParticlesAsDrawn(const UMwhGarmentComponent& Other, int32 MeshAsset, const FClothSimulData& Data, const FTransform& Space)
{
	TArray<FVector3f> Out;
	const TSharedPtr<const FMeanSwing, ESPMode::ThreadSafe>* Band = CVarBandOn.GetValueOnAnyThread() != 0 ? Other.ClothBands.Find(MeshAsset) : nullptr;
	// (mwh.Cloth.Layers.TopLegs 3: and where its hem rides over the thighs: what goes in behind it meets it there)
	const TSharedPtr<const MwhClothLayers::FHemRide, ESPMode::ThreadSafe>* Ride = Other.ClothLegs.IsEmpty() ? nullptr : Other.ClothLegRides.Find(MeshAsset);
	const bool bBand = Band && (*Band)->NumParticles == Data.Positions.Num();
	if (bBand || (Ride && (*Ride)->NumParticles == Data.Positions.Num()))
	{
		// (its lower end as it is drawn: mwh.Cloth.Loose.BandCm)
		Out = TArray<FVector3f>(Data.Positions);
		if (bBand)
		{
			Other.MoveByMean(**Band, Data.ComponentRelativeTransform, Out);
		}
		if (float RideMostCm = 0.f; Ride)
		{
			Other.RideOverLegs(**Ride, Data, Out, RideMostCm);
		}
		const FTransform3f ToSpace(Data.Transform.GetRelativeTransform(Space));
		for (FVector3f& Each : Out)
		{
			Each = ToSpace.TransformPosition(Each);
		}
	}
	else
	{
		Out = ParticlesIn(Data, Space);
	}
	// (a top whose arms are up is drawn as it is skinned, AMwhLiveFace::UpdateClothBlend: a skirt that went in behind its cloth would hide behind a hem nobody sees)
	const float Weight = Other.ClothBlendWeight;
	const USkeletalMesh* Mesh = Weight < 0.999f ? Other.GetSkeletalMeshAsset() : nullptr;
	const UClothingAssetCommon* Asset = Mesh && Mesh->GetMeshClothingAssets().IsValidIndex(MeshAsset) ? Cast<UClothingAssetCommon>(Mesh->GetMeshClothingAssets()[MeshAsset]) : nullptr;
	if (!Asset || Asset->LodData.IsEmpty() || Asset->LodData[0].PhysicalMeshData.Vertices.Num() != Out.Num())
	{
		return Out;
	}
	// (as the renderer's data of that component is made in this same step, from the same bones)
	TArray<FMatrix44f> RefToLocals;
	Other.GetCurrentRefToLocalMatrices(RefToLocals, Other.GetPredictedLODLevel());
	TArray<FVector3f> Skinned, SkinnedNormals;
	ClothingMeshUtils::SkinPhysicsMesh(Asset->UsedBoneIndices, Asset->LodData[0].PhysicalMeshData, FTransform::Identity, RefToLocals.GetData(), RefToLocals.Num(), Skinned, SkinnedNormals);
	const FTransform3f To(Other.GetComponentTransform().GetRelativeTransform(Space));
	for (int32 P = 0; P < Out.Num() && P < Skinned.Num(); ++P)
	{
		Out[P] = FMath::Lerp(To.TransformPosition(Skinned[P]), Out[P], FMath::Max(Weight, 0.f));
	}
	return Out;
}

void UMwhGarmentComponent::DumpCloth(const FString& Prefix) const
{
	for (const TPair<int32, FClothSimulData>& Piece : GetCurrentClothingData_AnyThread())
	{
		const FString Name = FString::Printf(TEXT("%s_%d"), *Prefix, Piece.Key);
		auto Save = [&Name](const TCHAR* What, const void* Data, int64 Bytes)
		{
			FFileHelper::SaveArrayToFile(TArrayView64<const uint8>(static_cast<const uint8*>(Data), Bytes), *(Name + What));
		};
		const TArray<FVector3f> Solved = ParticlesIn(Piece.Value, FTransform::Identity), Drawn = ParticlesAsDrawn(*this, Piece.Key, Piece.Value, FTransform::Identity);
		Save(TEXT("_solved.bin"), Solved.GetData(), int64(Solved.Num()) * sizeof(FVector3f));
		Save(TEXT("_drawn.bin"), Drawn.GetData(), int64(Drawn.Num()) * sizeof(FVector3f));
		if (const TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>* Sheet = ClothSheets.Find(Piece.Key))
		{
			Save(TEXT("_tris.bin"), (*Sheet)->Triangles.GetData(), int64((*Sheet)->Triangles.Num()) * sizeof(FIntVector3));
			Save(TEXT("_free.bin"), (*Sheet)->Free.GetData(), int64((*Sheet)->Free.Num()) * sizeof(float));
		}
		if (const TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>* Sheet = ClothTrunkSheets.Find(Piece.Key))
		{
			Save(TEXT("_trunk.bin"), (*Sheet)->Triangles.GetData(), int64((*Sheet)->Triangles.Num()) * sizeof(FIntVector3));
		}
	}
}

void UMwhGarmentComponent::SetClothShins(TConstArrayView<FName> Bones, TConstArrayView<FVector4f> InBone, TArray<FVector4f> Ends, int32 Calves, int32 Mode)
{
	ClothShins = MoveTemp(Ends);
	ClothShinsMode = Mode;
	if (ClothShins.IsEmpty() || InBone.Num() != 2 * Bones.Num() || ClothShins.Num() != InBone.Num())
	{
		ClothShins.Reset();
		return;
	}
	ClothShinCalves = FMath::Clamp(Calves, 0, Bones.Num());
	ClothShinBones = TArray<FName>(Bones);
	ClothShinsInBone = TArray<FVector4f>(InBone);
	// (once per fit: which of its cloths have legs of their own)
	const USkeletalMesh* Mesh = GetSkeletalMeshAsset();
	uint32 Key = HashCombine(Mesh ? GetTypeHash(Mesh->GetFName()) : 0u, uint32(ClothShinCalves) + 64u * uint32(ClothShinBones.Num()));
	for (const TPair<int32, TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>>& Sheet : ClothSheets)
	{
		Key = HashCombine(Key, HashCombine(PointerHash(Sheet.Value.Get()), uint32(Sheet.Key)));
	}
	if (Key == ClothShinsKey || !Mesh)
	{
		return;
	}
	ClothShinsKey = Key;
	ClothShinLegs.Reset();
	ClothShinSide.Reset();
	ClothShinLegOf.Reset();
	if (ClothShinCalves < 2)
	{
		return;
	}
	// (a foot's capsules are of the lower leg on its side: foot_l of calf_l)
	for (int32 C = 0; C < ClothShinBones.Num(); ++C)
	{
		int32 Leg = C < 2 ? C : INDEX_NONE;
		for (int32 Calf = 0; Calf < 2 && C >= ClothShinCalves; ++Calf)
		{
			Leg = ClothShinBones[C].ToString().Right(2) == ClothShinBones[Calf].ToString().Right(2) ? Calf : Leg;
		}
		ClothShinLegOf.Add(Leg);
	}
	const TArray<FMatrix44f>& FromAsset = Mesh->GetRefBasesInvMatrix();
	const FSkelMeshRefPoseOverride* Override = GetRefPoseOverride().Get();
	const TArray<FMatrix44f>& RestInv = Override && Override->RefBasesInvMatrix.Num() == FromAsset.Num() ? Override->RefBasesInvMatrix : FromAsset;
	TArray<FVector4f, TInlineAllocator<4>> RestLegs;
	for (int32 C = 0; C < 2; ++C)
	{
		const int32 Bone = Mesh->GetRefSkeleton().FindBoneIndex(ClothShinBones[C]);
		if (!RestInv.IsValidIndex(Bone))
		{
			return;
		}
		const FMatrix44f ToRest = RestInv[Bone].Inverse();
		RestLegs.Emplace(FVector3f(ToRest.TransformPosition(FVector3f(ClothShinsInBone[2 * C]))), ClothShinsInBone[2 * C].W);
		RestLegs.Emplace(FVector3f(ToRest.TransformPosition(FVector3f(ClothShinsInBone[2 * C + 1]))), ClothShinsInBone[2 * C + 1].W);
	}
	for (const TPair<int32, TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>>& Sheet : ClothSheets)
	{
		const UClothingAssetCommon* Asset = Mesh->GetMeshClothingAssets().IsValidIndex(Sheet.Key) ? Cast<UClothingAssetCommon>(Mesh->GetMeshClothingAssets()[Sheet.Key]) : nullptr;
		const bool bLegs = Asset && !Asset->LodData.IsEmpty() && MwhClothLayers::HasLegs(*Sheet.Value, Asset->LodData[0].PhysicalMeshData.Vertices, RestLegs);
		if (bLegs)
		{
			ClothShinLegs.Add(Sheet.Key);
			// (each particle is of the leg whose lower leg's axis is nearer in the rest shape: a foot pushes only its own leg's cloth. The cloth over the knee is of neither, 2: a heel drawn up to the thigh or
			// the seat comes against it from outside, and it was pulled over the heel)
			const TArray<FVector3f>& Rest = Asset->LodData[0].PhysicalMeshData.Vertices;
			const FVector3f Knees[2] = { FVector3f(RestLegs[0]), FVector3f(RestLegs[2]) };
			const FVector3f Axes[2] = { (FVector3f(RestLegs[1]) - Knees[0]).GetSafeNormal(), (FVector3f(RestLegs[3]) - Knees[1]).GetSafeNormal() };
			TArray<uint8>& Side = ClothShinSide.Add(Sheet.Key);
			Side.SetNumUninitialized(Rest.Num());
			for (int32 P = 0; P < Rest.Num(); ++P)
			{
				const FVector3f One = Rest[P] - Knees[0], Other = Rest[P] - Knees[1];
				const float OneDown = One | Axes[0], OtherDown = Other | Axes[1];
				const bool bOne = (One - Axes[0] * OneDown).SizeSquared() <= (Other - Axes[1] * OtherDown).SizeSquared();
				Side[P] = (bOne ? OneDown : OtherDown) < 0.f ? uint8(2) : bOne ? uint8(0) : uint8(1);
			}
		}
		UE_LOG(LogTemp, Display, TEXT("UE_RUN MWH_CLOTH_SHINS mesh=%s asset=%d legs_of_its_own=%d (1: no cloth of it is laid over a lower leg)"), *Mesh->GetName(), Sheet.Key, bLegs ? 1 : 0);
	}
}

void UMwhGarmentComponent::DumpClothStride(const FString& Prefix, int32 Frames)
{
	const USkeletalMesh* Mesh = GetSkeletalMeshAsset();
	if (!Mesh || Frames <= 0 || StrideLeft.load() > 0)
	{
		return;
	}
	auto Save = [](const FString& Name, const void* Data, int64 Bytes)
	{
		FFileHelper::SaveArrayToFile(TArrayView64<const uint8>(static_cast<const uint8*>(Data), Bytes), *Name);
	};
	// (the capsules where they are in this garment's rest shape, as SetClothLegs has the thighs)
	const TArray<FMatrix44f>& FromAsset = Mesh->GetRefBasesInvMatrix();
	const FSkelMeshRefPoseOverride* Override = GetRefPoseOverride().Get();
	const TArray<FMatrix44f>& RestInv = Override && Override->RefBasesInvMatrix.Num() == FromAsset.Num() ? Override->RefBasesInvMatrix : FromAsset;
	TArray<FVector4f> RestLegs;
	for (int32 C = 0; C < ClothShinBones.Num() && 2 * C + 1 < ClothShinsInBone.Num(); ++C)
	{
		const int32 Bone = Mesh->GetRefSkeleton().FindBoneIndex(ClothShinBones[C]);
		const FMatrix44f ToRest = RestInv.IsValidIndex(Bone) ? RestInv[Bone].Inverse() : FMatrix44f::Identity;
		RestLegs.Emplace(FVector3f(ToRest.TransformPosition(FVector3f(ClothShinsInBone[2 * C]))), RestInv.IsValidIndex(Bone) ? ClothShinsInBone[2 * C].W : -1.f);
		RestLegs.Emplace(FVector3f(ToRest.TransformPosition(FVector3f(ClothShinsInBone[2 * C + 1]))), ClothShinsInBone[2 * C + 1].W);
	}
	for (const TPair<int32, TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>>& Sheet : ClothSheets)
	{
		const FString Name = FString::Printf(TEXT("%s_%d"), *Prefix, Sheet.Key);
		Save(Name + TEXT("_tris.bin"), Sheet.Value->Triangles.GetData(), int64(Sheet.Value->Triangles.Num()) * sizeof(FIntVector3));
		Save(Name + TEXT("_free.bin"), Sheet.Value->Free.GetData(), int64(Sheet.Value->Free.Num()) * sizeof(float));
		TArray<uint8> Rim;
		for (int32 P = 0; P < Sheet.Value->Rim.Num(); ++P)
		{
			Rim.Add(Sheet.Value->Rim[P] ? 1 : 0);
		}
		Save(Name + TEXT("_rim.bin"), Rim.GetData(), Rim.Num());
		const UClothingAssetCommon* Asset = Mesh->GetMeshClothingAssets().IsValidIndex(Sheet.Key) ? Cast<UClothingAssetCommon>(Mesh->GetMeshClothingAssets()[Sheet.Key]) : nullptr;
		if (Asset && !Asset->LodData.IsEmpty())
		{
			const TArray<FVector3f>& Rest = Asset->LodData[0].PhysicalMeshData.Vertices;
			Save(Name + TEXT("_rest.bin"), Rest.GetData(), int64(Rest.Num()) * sizeof(FVector3f));
		}
		Save(Name + TEXT("_restlegs.bin"), RestLegs.GetData(), int64(RestLegs.Num()) * sizeof(FVector4f));
	}
	StridePrefix = Prefix;
	StrideBytes.Reset();
	StrideFrame = 0;
	StrideLeft = Frames;
}

void UMwhGarmentComponent::ForgetClothSteady()
{
	FScopeLock Lock(&ClothWentLock);
	for (TPair<int32, FWent>& Each : ClothWent)
	{
		Each.Value.Frame = 0;
	}
}

int32 UMwhGarmentComponent::HoldSteady(int32 MeshAsset, TConstArrayView<FVector3f> Solved, TConstArrayView<FVector4f> Thighs, TArrayView<FVector3f> Own) const
{
	FScopeLock Lock(&ClothWentLock);
	FWent& Went = ClothWent.FindOrAdd(MeshAsset);
	const uint64 Frame = GFrameCounter;
	if (Went.Frame != Frame)
	{
		// (nothing to go by after a pause: the garment was put on, or was not drawn)
		if (Went.Now.Num() == Own.Num() && Went.Frame + 3 >= Frame)
		{
			Swap(Went.Before, Went.Now);
		}
		else
		{
			Went.Before.Reset();
		}
		Went.Frame = Frame;
	}
	const bool bHold = Went.Before.Num() == Own.Num();
	const float MostCm = SteadySpeed * FMath::Clamp(float(FApp::GetDeltaTime()), 1.f / 240.f, 1.f / 10.f);
	Went.Now.SetNumUninitialized(Own.Num());
	int32 Off = 0;
	for (int32 P = 0; P < Own.Num(); ++P)
	{
		FVector3f To = Own[P] - Solved[P];
		if (bHold)
		{
			const FVector3f Change = To - Went.Before[P];
			if (const float Size = Change.Size(); Size > MostCm)
			{
				Own[P] = Solved[P] + Went.Before[P] + Change * (MostCm / Size);
				MwhClothLayers::KeepOffThighs(Solved[P], Thighs, Own[P]);
				To = Own[P] - Solved[P];
			}
		}
		Went.Now[P] = To;
		Off += To.SizeSquared() > 1.e-4f ? 1 : 0;
	}
	return Off;
}

float UMwhGarmentComponent::DrawStrings(FClothSimulData& Own, const FMatrix& ToWorld, float Share) const
{
	const USkeletalMesh* Mesh = GetSkeletalMeshAsset();
	const USkinnedMeshComponent* Leader = LeaderPoseComponent.Get();
	if (!Mesh)
	{
		return Share;
	}
	// (the matrices the renderer skins the garment with in this frame, for the few bones that are asked for)
	const TArray<FTransform>& Pose = Leader ? Leader->GetComponentSpaceTransforms() : GetComponentSpaceTransforms();
	const TArray<int32>& LeaderBones = GetLeaderBoneMap();
	const TArray<FMatrix44f>& Inverse = GetRefPoseOverride() ? GetRefPoseOverride()->RefBasesInvMatrix : Mesh->GetRefBasesInvMatrix();
	TArray<FMatrix44f, TInlineAllocator<64>> Matrices;
	for (const int32 Bone : Ropes.GetBones())
	{
		const int32 Posed = Leader ? (LeaderBones.IsValidIndex(Bone) ? LeaderBones[Bone] : INDEX_NONE) : Bone;
		Matrices.Add(Inverse.IsValidIndex(Bone) && Pose.IsValidIndex(Posed) ? Inverse[Bone] * FMatrix44f(Pose[Posed].ToMatrixWithScale()) : FMatrix44f::Identity);
	}
	MwhGarmentStrings::FSettings Settings;
	Settings.GapCm = FMath::Clamp(0.1f * CVarStringsGap.GetValueOnAnyThread(), 0.f, 2.f);
	Settings.Air = FMath::Max(CVarStringsAir.GetValueOnAnyThread(), 0.f);
	Settings.Friction = FMath::Clamp(CVarStringsFriction.GetValueOnAnyThread(), 0.f, 1.f);
	Settings.Inertia = FMath::Clamp(CVarStringsInertia.GetValueOnAnyThread(), 0.f, 1.f);
	Settings.BendDeg = FMath::Clamp(CVarStringsBend.GetValueOnAnyThread(), 1.f, 170.f);
	Settings.Apart = FMath::Clamp(CVarStringsApart.GetValueOnAnyThread(), 0.f, 0.9f);
	return Ropes.Draw(GFrameCounter, float(FApp::GetDeltaTime()), Matrices, ToWorld, Share, Settings, Own);
}

void UMwhGarmentComponent::HangOwnPleats(const MwhOutfitFit::FPleats& Folded, const FTransform& Space, TArrayView<FVector3f> InOut) const
{
	const FVector3f Up(Space.InverseTransformVectorNoScale(FVector::UpVector));
	if (CVarPleatUnroll.GetValueOnAnyThread() != 0)
	{
		TArray<FVector4f, TInlineAllocator<4>> Thighs;
		for (const FVector4f& End : ThighEnds)
		{
			Thighs.Emplace(FVector3f(Space.InverseTransformPosition(FVector(FVector3f(End)))), End.W);
		}
		MwhOutfitFit::UnrollPleats(Folded, Up, ThighDegrees, CVarPleatLean.GetValueOnAnyThread(), Thighs, InOut);
	}
	MwhOutfitFit::IronPleats(Folded, FMath::Min(CVarPleatIron.GetValueOnAnyThread(), 8), FMath::Clamp(CVarPleatIronRound.GetValueOnAnyThread(), 0, 8), InOut);
	TArray<FVector4f, TInlineAllocator<24>> Arms;
	for (const FVector4f& End : ClothArms)
	{
		Arms.Emplace(FVector3f(Space.InverseTransformPosition(FVector(FVector3f(End)))), End.W);
	}
	MwhOutfitFit::HangPleats(Folded, Up, FMath::Clamp(CVarPleatEven.GetValueOnAnyThread(), 0, 16), CVarPleatFlare.GetValueOnAnyThread(), Arms, InOut);
}

TArray<FVector4f, TInlineAllocator<4>> UMwhGarmentComponent::ThighsAt(const FClothSimulData& Cloth, const FTransform& Into) const
{
	TArray<FVector4f, TInlineAllocator<4>> Out;
	const FTransform ToOther = Cloth.Transform.GetRelativeTransform(Into);
	for (int32 At = 0; At < ThighEnds.Num() && FlattenPasses > 0; ++At)
	{
		const FVector4f& End = ThighEnds[At];
		Out.Emplace(FVector3f(ToOther.TransformPosition(Cloth.ComponentRelativeTransform.InverseTransformPosition(FVector(FVector3f(End))))), End.W);
	}
	return Out;
}

int32 UMwhGarmentComponent::PutPleatsOverSkin(const MwhOutfitFit::FPleats& Folded, const FTransform& Space, TArrayView<FVector3f> InOut, float& OutMostCm) const
{
	if (FloorPoints.IsEmpty() || FloorPoints.Num() != PleatSkin.Vertices.Num())
	{
		return 0;
	}
	TArray<FVector3f> At, Out;
	At.SetNumUninitialized(FloorPoints.Num());
	Out.SetNumUninitialized(FloorPoints.Num());
	for (int32 P = 0; P < At.Num(); ++P)
	{
		At[P] = FVector3f(Space.InverseTransformPosition(FVector(FloorPoints[P])));
		Out[P] = FVector3f(Space.InverseTransformVectorNoScale(FVector(FloorNormals[P])));
	}
	return MwhOutfitFit::PleatsOverSkin(Folded, PleatSkin, At, Out, InOut, OutMostCm);
}

void UMwhGarmentComponent::GetUpdateClothSimulationData_AnyThread(TMap<int32, FClothSimulData>& OutClothSimulData, FMatrix& OutLocalToWorld, float& OutClothBlendWeight) const
{
	Super::GetUpdateClothSimulationData_AnyThread(OutClothSimulData, OutLocalToWorld, OutClothBlendWeight);
	if (!KneeCloths.IsEmpty() && CVarKneeParting.GetValueOnAnyThread() != 0)
	{
		for (TPair<int32, FClothSimulData>& Piece : OutClothSimulData)
		{
			const FKneeCloth* Knees = KneeCloths.Find(Piece.Key);
			if (Knees && PartAtKnees(*Knees, Piece.Value))
			{
				MwhOutfitFit::ParticleNormalsInto(Knees->Corners, Piece.Value.Positions, Piece.Value.Normals);
			}
		}
	}
	// (mwh.Cloth.Loose.BandCm: the lower end of a loose top by its mean swing, before what is under it pushes it out)
	double MeanMs = 0.0;
	const bool bBands = CVarBandOn.GetValueOnAnyThread() != 0;
	for (TPair<int32, FClothSimulData>& Piece : OutClothSimulData)
	{
		const TSharedPtr<const FMeanSwing, ESPMode::ThreadSafe>* Band = bBands ? ClothBands.Find(Piece.Key) : nullptr;
		if (Band && (*Band)->NumParticles == Piece.Value.Positions.Num())
		{
			const double BandStart = FPlatformTime::Seconds();
			MoveByMean(**Band, Piece.Value.ComponentRelativeTransform, Piece.Value.Positions);
			MeanMs += 1000.0 * (FPlatformTime::Seconds() - BandStart);
		}
	}
	// (the other garments' cloth as it was solved this frame: every solve is done by the time the renderer asks, and this one is asked for on another thread than theirs, so
	// theirs is read as it is and never as it was put in order)
	const UMwhGarmentComponent* Over = ClothOver.Get();
	const UMwhGarmentComponent* OverTop = ClothTop.Get();
	const UMwhGarmentComponent* UnderBottom = ClothBottom.Get();
	const bool bPleatsLate = CVarClothLayersTopPleats.GetValueOnAnyThread() != 0;
	int32 Moved = 0;
	float MostCm = 0.f;
	const double Start = FPlatformTime::Seconds();
	// (mwh.Cloth.Layers.ShinsDump: each frame once, however often its data is asked for)
	const bool bStride = StrideLeft.load() > 0 && StrideFrame != GFrameCounter;
	const bool bShins = !ClothShins.IsEmpty() && (ClothShinsMode != 0 || bStride);
	for (TPair<int32, FClothSimulData>& Piece : OutClothSimulData)
	{
		FClothSimulData& Own = Piece.Value;
		const TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>* Sheet = ClothSheets.Find(Piece.Key);
		if (!Sheet || (*Sheet)->Piece.Num() != Own.Positions.Num())
		{
			continue;
		}
		const TArray<FVector3f> StrideSolved = bStride ? TArray<FVector3f>(Own.Positions) : TArray<FVector3f>();
		const TArray<FVector3f> Solved = SteadySpeed > 0.f ? TArray<FVector3f>(Own.Positions) : TArray<FVector3f>();
		MwhClothLayers::Broaden(**Sheet, BroadPasses, Own.Positions);
		MwhClothLayers::EvenEdges(**Sheet, EdgeShare, Own.Positions);
		const FWideSleeves* Wide = SleeveOverCm > 0.f ? WideSleeves.Find(Piece.Key) : nullptr;
		// (cycle 8: a top over a bottom, and the floor; bPlain: nothing but those, the cloth else as before them)
		const bool bPlain = !Over && ClothUnder.IsEmpty() && FlapShare <= 0.f && EaseShare <= 0.f && OpenShare <= 0.f && !Wide;
		const bool bLegs = !ClothLegs.IsEmpty() && IsDrawnFromCloth();
		int32 Flattened = MwhClothLayers::FlattenFolds(**Sheet, FlattenPasses, ThighsAt(Own, Own.Transform), Own.Positions);
		// (a fold comes and goes from one frame to the next, and with it all that is moved for it: that no faster than the garment asks for. What follows, its place behind a hem, at once)
		const bool bSteadyFolds = SteadySpeed > 0.f && FlattenPasses > 0;
		Flattened = bSteadyFolds ? HoldSteady(Piece.Key, Solved, ThighsAt(Own, Own.Transform), Own.Positions) : Flattened;
		if (bPlain && !OverTop && !UnderBottom && !bClothFloor && !bLegs && !bShins && Flattened == 0)
		{
			continue;
		}
		int32 MovedHere = Flattened + (bPlain ? 0 : MwhClothLayers::OpenCreases(**Sheet, OpenShare, Own.Positions));
		MovedHere += bPlain ? 0 : MwhClothLayers::EaseCreases(**Sheet, EaseShare, Own.Positions);
		constexpr float SleeveMostCm = 8.f;
		auto PutSleevesOver = [&]() { return Wide ? MwhClothLayers::KeepOver(*Wide->Body, Wide->Sleeve, SleeveOverCm, SleeveMostCm, Own.Positions, MostCm) : 0; };
		// (under a coat now, the coat's order has the last word on them; without one after the trousers under it have pushed the body's cloth out, further down)
		MovedHere += Over ? PutSleevesOver() : 0;
		auto ForEachSheet = [&Own](const UMwhGarmentComponent& Other, auto&& Do)
		{
			for (const TPair<int32, FClothSimulData>& Theirs : Other.GetCurrentClothingData_AnyThread())
			{
				const TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>* Known = Other.ClothSheets.Find(Theirs.Key);
				if (Known && (*Known)->Piece.Num() == Theirs.Value.Positions.Num())
				{
					// (its edges and creases as it draws them itself; what else it does to its cloth takes that further from this one)
					TArray<FVector3f> At = ParticlesIn(Theirs.Value, Own.Transform);
					MwhClothLayers::Broaden(**Known, Other.BroadPasses, At);
					MwhClothLayers::EvenEdges(**Known, Other.EdgeShare, At);
					MwhClothLayers::FlattenFolds(**Known, Other.FlattenPasses, Other.ThighsAt(Theirs.Value, Own.Transform), At);
					MwhClothLayers::OpenCreases(**Known, Other.OpenShare, At);
					MwhClothLayers::EaseCreases(**Known, Other.EaseShare, At);
					Do(**Known, At);
				}
			}
		};
		if (Over)
		{
			ForEachSheet(*Over, [&](const MwhClothLayers::FSheet& Theirs, const TArray<FVector3f>& At)
				{ MovedHere += MwhClothLayers::KeepUnder(Theirs, At, **Sheet, BehindOrder, Own.Positions, MostCm); });
		}
		for (const TWeakObjectPtr<const UMwhGarmentComponent>& Under : ClothUnder)
		{
			if (const UMwhGarmentComponent* Garment = Under.Get())
			{
				ForEachSheet(*Garment, [&](const MwhClothLayers::FSheet& Theirs, const TArray<FVector3f>& At)
					{ MovedHere += MwhClothLayers::PushOver(Theirs, At, **Sheet, PushedOrder, Own.Positions, MostCm); });
			}
		}
		// (cycle 8, mwh.Cloth.Layers.Tops: the other garment where it is drawn, its trunk without the sleeves)
		auto ForEachDrawn = [&Own, bPleatsLate](const UMwhGarmentComponent& Other, bool bTrunk, auto&& Do)
		{
			for (const TPair<int32, FClothSimulData>& Theirs : Other.GetCurrentClothingData_AnyThread())
			{
				const TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>* Known = (bTrunk ? Other.ClothTrunkSheets : Other.ClothSheets).Find(Theirs.Key);
				if (Known && (*Known)->Piece.Num() == Theirs.Value.Positions.Num())
				{
					// (mwh.Cloth.Layers.TopPleats: a pleated bottom's knife edges where it draws them, ironed and hung, not where the solver left them)
					const TSharedPtr<const MwhOutfitFit::FPleats>* Hung = bTrunk || !bPleatsLate ? nullptr : Other.Pleats.Find(Theirs.Key);
					if (Hung && (*Hung)->NumParticles == Theirs.Value.Positions.Num())
					{
						TArray<FVector3f> At = TArray<FVector3f>(Theirs.Value.Positions);
						float SkinMostCm = 0.f;
						Other.HangOwnPleats(**Hung, Theirs.Value.ComponentRelativeTransform, At);
						Other.PutPleatsOverSkin(**Hung, Theirs.Value.ComponentRelativeTransform, At, SkinMostCm);
						const FTransform3f ToOwn(Theirs.Value.Transform.GetRelativeTransform(Own.Transform));
						for (FVector3f& Each : At)
						{
							Each = ToOwn.TransformPosition(Each);
						}
						Do(**Known, At);
						continue;
					}
					Do(**Known, ParticlesAsDrawn(Other, Theirs.Key, Theirs.Value, Own.Transform));
				}
			}
		};
		// (its own knife edges go in behind the top after they are ironed and hung, further down)
		if (OverTop && !(bPleatsLate && Pleats.Contains(Piece.Key)))
		{
			ForEachDrawn(*OverTop, true, [&](const MwhClothLayers::FSheet& Theirs, const TArray<FVector3f>& At)
				{ MovedHere += MwhClothLayers::KeepUnder(Theirs, At, **Sheet, TopBehindOrder, Own.Positions, MostCm); });
		}
		if (const TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>* Trunk = UnderBottom ? ClothTrunkSheets.Find(Piece.Key) : nullptr; Trunk && (*Trunk)->Piece.Num() == Own.Positions.Num())
		{
			ForEachDrawn(*UnderBottom, false, [&](const MwhClothLayers::FSheet& Theirs, const TArray<FVector3f>& At)
				{ MovedHere += MwhClothLayers::PushOver(Theirs, At, **Trunk, BottomPushedOrder, Own.Positions, MostCm); });
		}
		// (cycle 8, mwh.Cloth.Layers.TopLegs: the thighs push a top's trunk out, whatever is worn on them)
		if (bLegs)
		{
			const TArray<float>* Clear = ClothLegsClear.Find(Piece.Key);
			const TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>* Pushed = ClothTrunkSheets.Find(Piece.Key);
			// (3: the hem rides up over them as one ring, MwhClothLayers::RideOverThighs; 1, 2: each particle is pushed by what it lacks)
			if (const TSharedPtr<const MwhClothLayers::FHemRide, ESPMode::ThreadSafe>* Ride = ClothLegRides.Find(Piece.Key))
			{
				MovedHere += RideOverLegs(**Ride, Own, Own.Positions, MostCm);
			}
			else if (Clear && Pushed && (*Pushed)->Piece.Num() == Own.Positions.Num())
			{
				TArray<FVector4f, TInlineAllocator<4>> Legs;
				for (const FVector4f& End : ClothLegs)
				{
					Legs.Emplace(FVector3f(Own.ComponentRelativeTransform.InverseTransformPosition(FVector(FVector3f(End)))), End.W);
				}
				constexpr float LegsMostCm = 8.f;
				MovedHere += MwhClothLayers::PushOutOf(**Pushed, Legs, *Clear, LegsMostCm, Own.Positions, MostCm);
			}
		}
		MovedHere += Over ? 0 : PutSleevesOver();
		// (last: the part that covers it is where it will be drawn)
		MovedHere += bPlain ? 0 : MwhClothLayers::KeepFlaps(**Sheet, FlapShare, FlapMostCm, Own.Positions, MostCm);
		if (SteadySpeed > 0.f && !bSteadyFolds && !(bPlain && !OverTop && !UnderBottom && !bLegs))
		{
			HoldSteady(Piece.Key, Solved, TConstArrayView<FVector4f>(), Own.Positions);
		}
		// (cycle 8, mwh.Cloth.Layers.Shins: the lower legs and the feet under cloth that hangs, where they are in this frame: nothing of it may come late either)
		if (bShins)
		{
			TArray<FVector4f, TInlineAllocator<16>> Shins;
			for (const FVector4f& End : ClothShins)
			{
				Shins.Emplace(FVector3f(Own.ComponentRelativeTransform.InverseTransformPosition(FVector(FVector3f(End)))), End.W);
			}
			// (1: what hangs round both legs is laid over a lower leg that is raised out through it; a stride dump written with it shows the cloth after it)
			if ((ClothShinsMode == 1 || ClothShinsMode == 2) && ClothShinCalves > 0 && !ClothShinLegs.Contains(Piece.Key) && Own.Transform.GetScale3D().Equals(FVector::OneVector, 1.e-3))
			{
				const FVector3f Up(Own.Transform.InverseTransformVectorNoScale(FVector::UpVector));
				MovedHere += MwhClothLayers::LiftOverLegs(**Sheet, TConstArrayView<FVector4f>(Shins.GetData(), 2 * ClothShinCalves), Up, MwhClothLayers::FLegLift(), Own.Positions, MostCm);
			}
			// (1, 3: under cloth with legs of its own each foot pushes its own leg's cloth out of itself, triangle by triangle: the heel that came out through the back of a wide leg)
			const TArray<uint8>* Side = ClothShinsMode == 1 || ClothShinsMode == 3 ? ClothShinSide.Find(Piece.Key) : nullptr;
			if (const int32 Feet = ClothShinLegOf.Num() - ClothShinCalves; Side && Feet > 0 && 2 * ClothShinLegOf.Num() == Shins.Num() && Own.Transform.GetScale3D().Equals(FVector::OneVector, 1.e-3))
			{
				MovedHere += MwhClothLayers::PushOffFeet(**Sheet, TConstArrayView<FVector4f>(Shins.GetData() + 2 * ClothShinCalves, 2 * Feet), TConstArrayView<int32>(ClothShinLegOf.GetData() + ClothShinCalves, Feet),
					*Side, Own.Positions, MostCm);
			}
			if (bStride)
			{
				TArray<uint8>& Bytes = StrideBytes.FindOrAdd(Piece.Key);
				auto Put = [&Bytes](const void* Data, int64 Size) { Bytes.Append(static_cast<const uint8*>(Data), Size); };
				const int32 Head[6] = { int32(GFrameCounter & 0x7fffffff), Own.Positions.Num(), ClothShins.Num(), ClothShinCalves, StrideRounds.Num(), StrideLinks.Num() };
				const float Facts[4] = { FloorWorldZ - float(GetComponentTransform().GetLocation().Z), ClothBlendWeight, float(FApp::GetDeltaTime()), bClothFloor ? 1.f : 0.f };
				Put(Head, sizeof(Head));
				Put(Facts, sizeof(Facts));
				auto PutParticles = [&Put, &Own](TConstArrayView<FVector3f> Each)
				{
					for (const FVector3f& P : Each)
					{
						const FVector3f InComponent(Own.ComponentRelativeTransform.TransformPosition(FVector(P)));
						Put(&InComponent, sizeof(InComponent));
					}
				};
				PutParticles(Own.Positions);
				PutParticles(StrideSolved);
				Put(ClothShins.GetData(), int64(ClothShins.Num()) * sizeof(FVector4f));
				Put(StrideRounds.GetData(), int64(StrideRounds.Num()) * sizeof(FVector4f));
				Put(StrideLinks.GetData(), int64(StrideLinks.Num()) * sizeof(FIntPoint));
			}
		}
		// (the floor after that: nothing of it may come late)
		if (bClothFloor && Own.Transform.GetScale3D().Equals(FVector::OneVector, 1.e-3))
		{
			const FVector3f Up(Own.Transform.InverseTransformVectorNoScale(FVector::UpVector));
			MovedHere += MwhClothLayers::KeepOverFloor(**Sheet, Up, FloorWorldZ - float(Own.Transform.GetLocation().Z), FloorLiesCm, FloorSpread, Own.Positions, MostCm);
		}
		if (MovedHere > 0 && Own.Normals.Num() == Own.Positions.Num())
		{
			// the normals of the cloth where it is now, pointing to the side the solver's do
			TArray<FVector3f> Normals;
			Normals.Init(FVector3f::ZeroVector, Own.Positions.Num());
			for (const FIntVector3& T : (*Sheet)->Triangles)
			{
				// (each face counts the same, as in the solver's normals and in those the drawn vertices were mapped along: MwhOutfitFit::ParticleNormalsInto)
				const FVector3f N = FVector3f::CrossProduct(Own.Positions[T.Y] - Own.Positions[T.X], Own.Positions[T.Z] - Own.Positions[T.X]).GetSafeNormal();
				Normals[T.X] += N;
				Normals[T.Y] += N;
				Normals[T.Z] += N;
			}
			TArray<float> Same;
			Same.Init(0.f, Normals.Num());
			for (int32 P = 0; P < Normals.Num(); ++P)
			{
				Same[(*Sheet)->Piece[P]] += Normals[P] | Own.Normals[P];
			}
			for (int32 P = 0; P < Normals.Num(); ++P)
			{
				if (Normals[P].Normalize())
				{
					Own.Normals[P] = Same[(*Sheet)->Piece[P]] < 0.f ? -Normals[P] : Normals[P];
				}
			}
		}
		Moved += MovedHere;
	}
	if (bStride)
	{
		StrideFrame = GFrameCounter;
		if (--StrideLeft <= 0)
		{
			for (const TPair<int32, TArray<uint8>>& Gathered : StrideBytes)
			{
				FFileHelper::SaveArrayToFile(Gathered.Value, *FString::Printf(TEXT("%s_%d.bin"), *StridePrefix, Gathered.Key));
			}
			StrideBytes.Reset();
		}
	}
	OrderMoved = Moved;
	OrderMostCm = MostCm;
	OrderMs = Over || OverTop || UnderBottom || bClothFloor || bShins || !ClothLegs.IsEmpty() || !ClothUnder.IsEmpty() || FlapShare > 0.f || EaseShare > 0.f || OpenShare > 0.f || SleeveOverCm > 0.f ? float(1000.0 * (FPlatformTime::Seconds() - Start)) : 0.f;
	// (the folds of pleats last: they go where the ring's particles are now)
	for (TPair<int32, FClothSimulData>& Piece : OutClothSimulData)
	{
		const TSharedPtr<const MwhOutfitFit::FPleats>* Folded = Pleats.Find(Piece.Key);
		if (Folded && (*Folded)->NumParticles == Piece.Value.Positions.Num())
		{
			// (the particles come in the space of the cloth's reference bone)
			const FTransform& Space = Piece.Value.ComponentRelativeTransform;
			HangOwnPleats(**Folded, Space, Piece.Value.Positions);
			// (cycle 8, mwh.Cloth.Layers.TopPleats: the knife edges go in behind the top's hem from where they are drawn; before the ironing, that drew them out in front of it again)
			const TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>* Edges = OverTop && bPleatsLate ? ClothSheets.Find(Piece.Key) : nullptr;
			if (Edges && (*Edges)->Piece.Num() == Piece.Value.Positions.Num())
			{
				const double LateStart = FPlatformTime::Seconds();
				int32 MovedLate = 0;
				float LateMostCm = 0.f;
				for (const TPair<int32, FClothSimulData>& Theirs : OverTop->GetCurrentClothingData_AnyThread())
				{
					const TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>* Known = OverTop->ClothTrunkSheets.Find(Theirs.Key);
					if (Known && (*Known)->Piece.Num() == Theirs.Value.Positions.Num())
					{
						MovedLate += MwhClothLayers::KeepUnder(**Known, ParticlesAsDrawn(*OverTop, Theirs.Key, Theirs.Value, Piece.Value.Transform), **Edges, TopBehindOrder, Piece.Value.Positions, LateMostCm);
					}
				}
				OrderMoved = OrderMoved.load() + MovedLate;
				OrderMostCm = FMath::Max(OrderMostCm.load(), LateMostCm);
				OrderMs = OrderMs.load() + float(1000.0 * (FPlatformTime::Seconds() - LateStart));
			}
			// (and outside the hip's skin after that: a top's hem that lies a little deeper is seen less than skin)
			const double FloorStart = FPlatformTime::Seconds();
			float Most = 0.f;
			FloorMoved = PutPleatsOverSkin(**Folded, Space, Piece.Value.Positions, Most);
			FloorMostCm = Most;
			FloorMs = FloorPoints.IsEmpty() ? 0.f : float(1000.0 * (FPlatformTime::Seconds() - FloorStart));
			MwhOutfitFit::FoldPleats(**Folded, Piece.Value.Positions);
		}
	}
	// (mwh.Cloth.Loose.Follow: what lay under another part of its own cloth at the fit goes where that part is now, as deep under it as it lay. Last of what moves particles:
	// the leaders are where they are drawn)
	for (TPair<int32, FClothSimulData>& Piece : OutClothSimulData)
	{
		const TSharedPtr<const FClothFollowers, ESPMode::ThreadSafe>* Known = ClothFollowers.Find(Piece.Key);
		const TSharedPtr<const FMeanSwing, ESPMode::ThreadSafe>* Hood = CVarHoodOn.GetValueOnAnyThread() != 0 ? ClothHoods.Find(Piece.Key) : nullptr;
		auto& X = Piece.Value.Positions;   // (aligned arrays)
		Known = Known && (*Known)->NumParticles == X.Num() ? Known : nullptr;
		Hood = Hood && (*Hood)->NumParticles == X.Num() ? Hood : nullptr;
		const TSharedPtr<const FMeanSwing, ESPMode::ThreadSafe>* Band = bBands ? ClothBands.Find(Piece.Key) : nullptr;
		Band = Band && (*Band)->NumParticles == X.Num() ? Band : nullptr;
		if (!Known && !Hood && !Band)
		{
			continue;
		}
		if (Known)
		{
			for (const FClothFollowers::FOne& One : (*Known)->Followers)
			{
				const FVector3f A = X[One.Corner[0]], AB = X[One.Corner[1]] - A, AC = X[One.Corner[2]] - A;
				const FVector3f Placed = A + AB * One.Place.X + AC * One.Place.Y + FVector3f::CrossProduct(AB, AC).GetSafeNormal() * One.Place.Z;
				X[One.Particle] += (Placed - X[One.Particle]) * One.Share;
			}
		}
		// (mwh.Cloth.Loose.HoodCm: a hood after that, whatever layer its particles are of)
		if (Hood)
		{
			const double HoodStart = FPlatformTime::Seconds();
			MoveByMean(**Hood, Piece.Value.ComponentRelativeTransform, X);
			MeanMs += 1000.0 * (FPlatformTime::Seconds() - HoodStart);
		}
		// (the normals of the cloth where it is now; the pass below makes them for a cloth that names its triangles)
		if (Piece.Value.Normals.Num() == X.Num() && !(CVarPleatNormals.GetValueOnAnyThread() != 0 && NormalTriangles.Contains(Piece.Key)))
		{
			MwhOutfitFit::ParticleNormalsInto(Known ? (*Known)->Triangles : Hood ? (*Hood)->Triangles : (*Band)->Triangles, X, Piece.Value.Normals);
		}
	}
	HoodMs = float(MeanMs);
	if (!NormalTriangles.IsEmpty() && CVarPleatNormals.GetValueOnAnyThread() != 0)
	{
		for (TPair<int32, FClothSimulData>& Piece : OutClothSimulData)
		{
			const TArray<uint32>* Corners = NormalTriangles.Find(Piece.Key);
			if (Corners && Piece.Value.Normals.Num() == Piece.Value.Positions.Num())
			{
				MwhOutfitFit::ParticleNormalsInto(*Corners, Piece.Value.Positions, Piece.Value.Normals);
			}
		}
	}
	// (the strings last: they lie on the cloth by its normals as it is drawn, and have particles of their own behind the cloth's, which the pass above would leave without a normal)
	if (const MwhGarmentStrings::FDef* Strings = Ropes.Get())
	{
		if (FClothSimulData* Own = OutClothSimulData.Find(Strings->MeshAsset))
		{
			OutClothBlendWeight = DrawStrings(*Own, OutLocalToWorld, OutClothBlendWeight);
		}
	}
}
