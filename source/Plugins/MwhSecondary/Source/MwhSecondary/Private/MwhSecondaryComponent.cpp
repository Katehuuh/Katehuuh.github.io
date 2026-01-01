#include "MwhSecondaryComponent.h"

#include "ClothCollisionData.h"
#include "ClothingAsset.h"
#include "ClothingSimulationInstance.h"
#include "Components/ExternalMorphSet.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "MwhSecFleshAsset.h"
#include "MwhSecFleshBinding.h"
#include "MwhSecMeshAccess.h"
#include "MwhSecFollow.h"
#include "MwhSecMorphBasis.h"
#include "RHI.h"
#include "RHIShaderPlatform.h"

#include <atomic>

DEFINE_LOG_CATEGORY_STATIC(LogMwhSecondary, Log, All);

namespace
{
	TAutoConsoleVariable<int32> CVarEnable(TEXT("mwh.Sec.Enable"), 1, TEXT("0: no secondary motion, the body is its skin."));
	TAutoConsoleVariable<int32> CVarMode(TEXT("mwh.Sec.Mode"), 0, TEXT("0 the solver, 1 no displacement, 2 an analytic wave on the handles (a test of the feed)."));
	TAutoConsoleVariable<float> CVarSoftness(TEXT("mwh.Sec.Softness"), 1.f, TEXT("Scales every region's tissue depth (1: as measured on the body)."));
	// (off by default in MetaWebHuman: a limb lying on a heavy breast dents it into a crater with noisy shading, which the morph basis' normals
	// cannot follow; the limb fix alone keeps the arm out of the trunk and the surface smooth. Docs/SM_INTEGRATION.md)
	TAutoConsoleVariable<int32> CVarLimbContacts(TEXT("mwh.Sec.LimbContacts"), 0, TEXT("1: the arms' and hands' skin presses the trunk's in (a dent); 0 (the default): it does not."));
	TAutoConsoleVariable<int32> CVarHandContacts(TEXT("mwh.Sec.HandContacts"), 1,
		TEXT("The hands' skin presses the soft tissue in (a small dent, mwh.Sec.HandDent deep at most): 1 (the default) while the host says so (a live tracker moves the body, a reach test), 2 always, 0 never."));
	TAutoConsoleVariable<float> CVarHandDent(TEXT("mwh.Sec.HandDent"), 1.5f, TEXT("The deepest a hand presses the soft tissue in (cm; mwh.Sec.HandContacts)."));
	TAutoConsoleVariable<int32> CVarContactsHold(TEXT("mwh.Sec.ContactsHold"), 1,
		TEXT("1 (the default): what a contact moves goes with it and no further (a hand's dent comes no faster than a contact pushes, no handle goes lower than the hand's point "
			"is, and tissue a hand or a collider pushed does not go on by the speed of the push). 0: the earlier rule (the push's speed took the tissue on inward, centimetres "
			"past the dent on a heavy belly, and back out through the hand)."));
	TAutoConsoleVariable<int32> CVarSmallPoseCuts(TEXT("mwh.Sec.SmallPoseCuts"), 1,
		TEXT("1 (the default): within the frames after a pose was set (a clip started or restarted), a cut of the pose of half a centimetre or more is that pose, not a motion the "
			"tissue feels. 0: the earlier rule (only a cut over the jump limits, about 4 cm in a frame: a smaller one twitched the tissue for a frame)."));
	// (2 by default: a capsule that rides one bone is fitted to the garment in the reference pose, and is not where the body is in another: at the Idle it pushed held
	// particles of a Sweater 1.1 to 1.7 cm off their skinned place on the slim bodies, in a run, the range of motion or a reach up to 3.9 cm, and without the capsules no
	// more cloth is in the skin on any of the 21 bodies: the cloth's own limits and backstop hold it. Docs/CYCLE5.md, "Solvers: tissue and cloth")
	TAutoConsoleVariable<int32> CVarClothCollisions(TEXT("mwh.Sec.ClothCollisions"), 2,
		TEXT("What of the body the garments' cloth meets (AddClothWearer). 2 (the default): the balls that go with a soft region's tissue, and the hands while they press. 1: also "
			"the body's capsules that ride one bone (the earlier rule). 0: nothing."));
	TAutoConsoleVariable<int32> CVarClothBalls(TEXT("mwh.Sec.ClothBalls"), 1,
		TEXT("How a cloth collider that goes with a soft region's tissue moves. 1 (the default): along the way the skin at its foremost point faces, by the tissue as its speed has "
			"it at the frame's end. 0: the earlier rule (by the whole displacement of the region's deepest handle as the frame before left it)."));
	TAutoConsoleVariable<int32> CVarAsync(TEXT("mwh.Sec.Async"), 1, TEXT("0: the solve runs on the game thread (tests)."));
	TAutoConsoleVariable<int32> CVarDebug(TEXT("mwh.Sec.Debug"), 0, TEXT("Log the solver's numbers every N frames."));

	/** The share of the tissue's depth a limb may press the skin in before the limb fix holds it back, and the most (cm) */
	constexpr float LimbAllowShare = 0.35f;
	constexpr float LimbMaxAllowance = 2.5f;

	std::atomic<int32> GNextMorphSetId{ 0x4D570000 };

	/** A handle's displacement per axis of bind space is the morph weights of a set built on the handles */
	void WriteSetWeights(USkinnedMeshComponent* Mesh, int32 SetId, TConstArrayView<FVector3f> Displacements)
	{
		if (!Mesh || SetId == INDEX_NONE || !Mesh->IsValidExternalMorphSetLODIndex(0))
		{
			return;
		}
		FExternalMorphSetWeights* Weights = Mesh->GetExternalMorphWeights(0).MorphSets.Find(SetId);
		if (!Weights || Weights->Weights.Num() != Displacements.Num() * 3)
		{
			// (the mesh component rebuilt its weight tables: ask for ours again)
			Mesh->RefreshExternalMorphTargetWeights();
			Weights = Mesh->GetExternalMorphWeights(0).MorphSets.Find(SetId);
			if (!Weights || Weights->Weights.Num() != Displacements.Num() * 3)
			{
				return;
			}
		}
		// morph 3 h + a is handle h's displacement along axis a of bind space
		FMemory::Memcpy(Weights->Weights.GetData(), Displacements.GetData(), Displacements.Num() * sizeof(FVector3f));
		Mesh->MarkRenderDynamicDataDirty();
	}
}

void FMwhSecEndTickFunction::ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent)
{
	if (Target && IsValid(Target) && TickType != LEVELTICK_ViewportsOnly)
	{
		Target->EndFrame();
	}
}

UMwhSecondaryComponent::UMwhSecondaryComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	// after the body's animation of the frame (the body mesh is a prerequisite: SetBody)
	PrimaryComponentTick.TickGroup = TG_PostPhysics;
	EndTick.bCanEverTick = true;
	EndTick.bStartWithTickEnabled = true;
	// late in the frame (the solve has the rest of the frame's ticks to finish beside), before the frame's last group,
	// where code that reads the frame's result can tick
	EndTick.TickGroup = TG_PostUpdateWork;
}

void UMwhSecondaryComponent::RegisterComponentTickFunctions(bool bRegister)
{
	Super::RegisterComponentTickFunctions(bRegister);
	if (bRegister)
	{
		if (SetupActorComponentTickFunction(&EndTick))
		{
			EndTick.Target = this;
			EndTick.AddPrerequisite(this, PrimaryComponentTick);
		}
	}
	else if (EndTick.IsTickFunctionRegistered())
	{
		EndTick.UnRegisterTickFunction();
	}
}

void UMwhSecondaryComponent::SetBody(USkinnedMeshComponent* InBody, UMwhSecFleshAsset* InAsset)
{
	Detach();
	if (USkinnedMeshComponent* Old = Body.Get())
	{
		RemoveTickPrerequisiteComponent(Old);
	}
	Body = InBody;
	FleshAsset = InAsset;
	if (InBody)
	{
		AddTickPrerequisiteComponent(InBody);
	}
}

void UMwhSecondaryComponent::RefreshRestShape()
{
	++RestVersion;
	bRestDirty = true;
}

void UMwhSecondaryComponent::RebuildBasis()
{
	bRestDirty = true;
	bBasisDirty = true;
}

void UMwhSecondaryComponent::ResetSimulation()
{
	WaitForSolve();
	if (Shared)
	{
		Shared->Flesh.Reset();
	}
}

void UMwhSecondaryComponent::SetRegionSoftness(FName Region, float Scale)
{
	WaitForSolve();
	if (Shared)
	{
		Shared->Flesh.SetRegionSoftness(Region, Scale);
	}
}

TArray<FMwhSecRegionState> UMwhSecondaryComponent::GetRegionStates()
{
	WaitForSolve();
	return Shared ? Shared->Flesh.GetRegionStates() : TArray<FMwhSecRegionState>();
}

const FMwhSecFleshSim& UMwhSecondaryComponent::GetFlesh()
{
	WaitForSolve();
	if (!Shared)
	{
		Shared = MakeShared<FShared>();
	}
	return Shared->Flesh;
}

void UMwhSecondaryComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	Detach();
	Super::EndPlay(EndPlayReason);
}

void UMwhSecondaryComponent::WaitForSolve()
{
	if (bTaskLaunched)
	{
		if (Task.IsValid())
		{
			Task.Wait();
		}
		bTaskLaunched = false;
	}
}

bool UMwhSecondaryComponent::BuildRest(FMwhSecFleshRest& Out, FString& OutError)
{
	USkinnedMeshComponent* Mesh = Body.Get();
	FMwhSecFleshBinding Binding;
	if (!Mesh || !FleshAsset || !Binding.Build(*Mesh, *FleshAsset, OutError))
	{
		return false;
	}
	SlotBones = MoveTemp(Binding.SlotBones);
	SlotRefInverse = MoveTemp(Binding.SlotRefInverse);
	BodyCapsules = MoveTemp(Binding.BodyCapsules);
	SkinPoints = MoveTemp(Binding.SkinPoints);
	Out = MoveTemp(Binding.Rest);
	return true;
}

void UMwhSecondaryComponent::GiveRest(FMwhSecFleshRest&& Rest)
{
	const TSharedPtr<const FMwhSecContactRest, ESPMode::ThreadSafe> Contact = Rest.Contact;
	Shared->Flesh.SetRest(MoveTemp(Rest));
	UpdateLimbFixData(Contact);
	++CapsuleVersion;
	bRestDirty = false;
}

void UMwhSecondaryComponent::UpdateLimbFixData(const TSharedPtr<const FMwhSecContactRest, ESPMode::ThreadSafe>& Contact)
{
	LimbFixData.Reset();
	if (!Contact.IsValid() || !Contact->IsValid() || !Shared)
	{
		return;
	}
	// How far a limb may press the skin in at each point of the trunk: a share of the tissue's depth there (the depths
	// the flesh layer read from this body's shape, by the weights the skin there takes of each handle), nothing where
	// no handle moves the skin
	TSharedRef<FMwhSecLimbFixData, ESPMode::ThreadSafe> Data = MakeShared<FMwhSecLimbFixData, ESPMode::ThreadSafe>();
	Data->Rest = Contact;
	const TConstArrayView<float> Depths = Shared->Flesh.GetDepths();
	Data->Allowance.SetNumZeroed(Contact->ProxyPositions.Num());
	for (int32 Point = 0; Point < Data->Allowance.Num(); ++Point)
	{
		float Depth = 0.f;
		for (int32 At = Contact->ProxyHandleOffsets[Point]; At < Contact->ProxyHandleOffsets[Point + 1]; ++At)
		{
			Depth += Depths.IsValidIndex(Contact->ProxyHandles[At]) ? Contact->ProxyHandleWeights[At] * Depths[Contact->ProxyHandles[At]] : 0.f;
		}
		Data->Allowance[Point] = FMath::Min(LimbAllowShare * Depth, LimbMaxAllowance);
	}
	// a worn garment: where it covers the trunk the forearm and the hand stay off the skin by the garment's standoff (the garment does
	// not yield as the flesh does), and by their sleeve's besides (arrays made for another rest shape are not used)
	if (LimbTrunkStandoff.Num() == Data->Allowance.Num() && LimbSleeveStandoff.Num() == Contact->LimbPositions.Num())
	{
		Data->CoveredAllowance = Data->Allowance;
		for (int32 Point = 0; Point < Data->Allowance.Num(); ++Point)
		{
			Data->CoveredAllowance[Point] = LimbTrunkStandoff[Point] > 0.f ? -LimbTrunkStandoff[Point] : Data->Allowance[Point];
		}
		Data->LimbClearance = LimbSleeveStandoff;
	}
	LimbFixData = Data;
}

void UMwhSecondaryComponent::SetLimbGarment(TArray<float> TrunkStandoff, TArray<float> LimbStandoff)
{
	LimbTrunkStandoff = MoveTemp(TrunkStandoff);
	LimbSleeveStandoff = MoveTemp(LimbStandoff);
	if (LimbFixData.IsValid())
	{
		// (a copy: the data that holds the rest is let go first)
		const TSharedPtr<const FMwhSecContactRest, ESPMode::ThreadSafe> Rest = LimbFixData->Rest;
		UpdateLimbFixData(Rest);
	}
}

bool UMwhSecondaryComponent::Attach()
{
	USkinnedMeshComponent* Mesh = Body.Get();
	if (!Mesh || !FleshAsset || !Mesh->GetSkinnedAsset() || !GetWorld())
	{
		return false;
	}
	FString Error;
	FMwhSecFleshRest Rest;
	if (!BuildRest(Rest, Error))
	{
		if (!bLoggedFailure)
		{
			UE_LOGF(LogMwhSecondary, Warning, "MWHSEC no flesh on %ls: %ls", *Mesh->GetSkinnedAsset()->GetName(), *Error);
			bLoggedFailure = true;
		}
		return false;
	}
	Shared = MakeShared<FShared>();
	Shared->Flesh.Init(*FleshAsset);
	GiveRest(MoveTemp(Rest));

	// the way to the picture: three morph targets per handle on the body's LOD 0
	MwhSec::FMeshRead Read;
	if (Read.Init(*Mesh, Error))
	{
		MorphSet = MwhSec::FMorphBasis::Build(*FleshAsset, Read, GShaderPlatformForFeatureLevel[GetWorld()->GetFeatureLevel()], NumMorphDeltas);
	}
	if (MorphSet && Mesh->IsValidExternalMorphSetLODIndex(0))
	{
		MorphSetId = GNextMorphSetId++;
		Mesh->AddExternalMorphSet(0, MorphSetId, MorphSet);
		Mesh->RefreshExternalMorphTargetWeights();
	}
	else
	{
		// (the solver still runs: its numbers can be read; the picture is the skin's)
		UE_LOGF(LogMwhSecondary, Warning, "MWHSEC %ls: no GPU morph targets here, the flesh layer has no way to the picture", *Mesh->GetSkinnedAsset()->GetName());
		MorphSet.Reset();
	}
	bBasisDirty = false;
	bActive = true;
	bLoggedFailure = false;
	++RestVersion;
	LastDisplacements.Init(FVector3f::ZeroVector, FleshAsset->NumHandles());
	UE_LOGF(LogMwhSecondary, Display, "MWHSEC flesh on %ls: %ls; bones=%d morphs=%d deltas=%d", *Mesh->GetSkinnedAsset()->GetName(), *FleshAsset->Describe(),
		SlotBones.Num(), FleshAsset->NumHandles() * 3, NumMorphDeltas);
	return true;
}

void UMwhSecondaryComponent::Detach()
{
	WaitForSolve();
	if (USkinnedMeshComponent* Mesh = Body.Get())
	{
		if (MorphSetId != INDEX_NONE && Mesh->IsValidExternalMorphSetLODIndex(0))
		{
			Mesh->RemoveExternalMorphSet(0, MorphSetId);
			Mesh->RefreshExternalMorphTargetWeights(false);
			Mesh->MarkRenderDynamicDataDirty();
		}
	}
	// (the garments' cloth keeps nothing of a body that is gone)
	FeedClothWearers(/*bGive*/ false, 0.f);
	LastDisplacements.Reset();
	LimbFixData.Reset();
	MorphSet.Reset();
	MorphSetId = INDEX_NONE;
	Shared.Reset();
	bActive = false;
	bResultPending = false;
	LastStats = FMwhSecStats();
}

void UMwhSecondaryComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	const double Start = FPlatformTime::Seconds();
	FrameGameMs = 0.f;
	USkinnedMeshComponent* Mesh = Body.Get();
	const bool bWanted = CVarEnable.GetValueOnGameThread() != 0 && Mesh && FleshAsset && Mesh->GetSkinnedAsset();
	if (!bWanted)
	{
		if (bActive)
		{
			Detach();
		}
		return;
	}
	WaitForSolve();
	if (!bActive && !Attach())
	{
		return;
	}
	if (DeltaTime <= 0.f)
	{
		return;
	}
	if (bRestDirty)
	{
		FString Error;
		FMwhSecFleshRest Rest;
		if (BuildRest(Rest, Error))
		{
			GiveRest(MoveTemp(Rest));
		}
		bRestDirty = false;
	}
	// the garments' cloth: the body's colliders and the tissue of the frame before, before their simulations start
	FeedClothWearers(/*bGive*/ true, DeltaTime);
	if (bBasisDirty && MorphSetId != INDEX_NONE)
	{
		// the normals' deltas from the committed shape: a new set under the same id (the old one goes when the renderer lets go of it)
		FString Error;
		MwhSec::FMeshRead Read;
		if (Read.Init(*Mesh, Error))
		{
			TSharedPtr<FExternalMorphSet> NewSet = MwhSec::FMorphBasis::Build(*FleshAsset, Read, GShaderPlatformForFeatureLevel[GetWorld()->GetFeatureLevel()], NumMorphDeltas);
			if (NewSet)
			{
				MorphSet = NewSet;
				Mesh->AddExternalMorphSet(0, MorphSetId, MorphSet);
				Mesh->RefreshExternalMorphTargetWeights(false);
			}
		}
		bBasisDirty = false;
	}

	// ---- the frame's pose and settings
	FShared& S = *Shared;
	{
		const TArray<FTransform>& Bones = Mesh->GetComponentSpaceTransforms();
		S.Pose.SkinMatrices.SetNumUninitialized(SlotBones.Num(), EAllowShrinking::No);
		for (int32 Slot = 0; Slot < SlotBones.Num(); ++Slot)
		{
			S.Pose.SkinMatrices[Slot] = Bones.IsValidIndex(SlotBones[Slot])
				? SlotRefInverse[Slot] * FMatrix44f(Bones[SlotBones[Slot]].ToMatrixWithScale()) : FMatrix44f::Identity;
		}
	}
	S.Pose.ComponentToWorld = Mesh->GetComponentTransform();
	S.Pose.DeltaTime = DeltaTime;
	S.Pose.Gravity = FVector3f(0.f, 0.f, GetWorld()->GetGravityZ());
	FMwhSecFleshSettings& Settings = S.Settings;
	Settings = FMwhSecFleshSettings();
	Settings.Softness = CVarSoftness.GetValueOnGameThread();
	Settings.TeleportDistance = TeleportDistance;
	Settings.TimeScale = TimeScale;
	Settings.bPoseSet = PoseSetFrames > 0;
	PoseSetFrames = FMath::Max(PoseSetFrames - 1, 0);
	// (every part of the arms, as deep as they go; else the hands alone, a little, while the host says so)
	const int32 Hands = CVarHandContacts.GetValueOnGameThread();
	Settings.bLimbContacts = CVarLimbContacts.GetValueOnGameThread() != 0;
	Settings.LimbParts = 0x7;
	Settings.LimbMaxDent = 0.f;
	if (!Settings.bLimbContacts && (Hands >= 2 || (Hands == 1 && bHandContacts)))
	{
		Settings.bLimbContacts = true;
		Settings.LimbParts = 0x4;
		Settings.LimbMaxDent = FMath::Max(CVarHandDent.GetValueOnGameThread(), 0.f);
	}
	Settings.bContactsHold = CVarContactsHold.GetValueOnGameThread() != 0;
	Settings.bSmallPoseCuts = CVarSmallPoseCuts.GetValueOnGameThread() != 0;
	Settings.Mode = CVarMode.GetValueOnGameThread();
	Settings.bDebug = bDebug;

	// ---- the solve, beside the rest of the frame
	if (CVarAsync.GetValueOnGameThread() != 0)
	{
		Task = UE::Tasks::Launch(TEXT("MwhSecFrame"), [Keep = Shared]() { Keep->Flesh.Step(Keep->Pose, Keep->Settings); });
	}
	else
	{
		S.Flesh.Step(S.Pose, S.Settings);
		Task = UE::Tasks::FTask();
	}
	bTaskLaunched = true;
	bResultPending = true;
	FrameGameMs = float((FPlatformTime::Seconds() - Start) * 1000.0);
}

void UMwhSecondaryComponent::EndFrame()
{
	if (!bResultPending || !Shared)
	{
		return;
	}
	const double Start = FPlatformTime::Seconds();
	WaitForSolve();
	bResultPending = false;
	const double Waited = FPlatformTime::Seconds();
	// the way to the picture: a handle's displacement per axis of bind space is the body's morph weights
	WriteSetWeights(Body.Get(), MorphSetId, Shared->Flesh.GetBindDisplacements());
	LastDisplacements = Shared->Flesh.GetDisplacements();
	LastStats.Flesh = Shared->Flesh.GetStats();
	LastStats.EndWaitMs = float((Waited - Start) * 1000.0);
	LastStats.GameThreadMs = FrameGameMs + float((FPlatformTime::Seconds() - Waited) * 1000.0);
	LastStats.Morphs = MorphSet ? Shared->Flesh.GetNumHandles() * 3 : 0;
	LastStats.MorphDeltas = NumMorphDeltas;

	const int32 Every = CVarDebug.GetValueOnGameThread();
	if (Every > 0 && (++DebugFrame % uint64(Every)) == 0)
	{
		const FMwhSecFleshStats& F = LastStats.Flesh;
		UE_LOGF(LogMwhSecondary, Display, "MWHSEC flesh handles=%d steps=%d iterations=%d max_cm=%.3f mean_cm=%.3f speed=%.1f contacts=%d jumps=%d motion=%.0f cm/s %.0f cm/s2 (handle %d) solve_ms=%.3f wait_ms=%.3f game_ms=%.3f",
			F.Handles, F.SubSteps, F.Iterations, F.MaxDisplacement, F.MeanDisplacement, F.MaxSpeed, F.Contacts, F.PoseJumps, F.MotionSpeed, F.MotionAcceleration,
			F.MotionHandle, F.SolveMs, LastStats.EndWaitMs, LastStats.GameThreadMs);
	}
}

void UMwhSecondaryComponent::AddClothWearer(USkeletalMeshComponent* Garment)
{
	if (!Garment || Garment == Body.Get() || ClothWearers.ContainsByPredicate([Garment](const FClothWearer& Item) { return Item.Mesh.Get() == Garment; }))
	{
		return;
	}
	FClothWearer& Wearer = ClothWearers.AddDefaulted_GetRef();
	Wearer.Mesh = Garment;
	// (its cloth simulation starts once this frame's collisions are set)
	Garment->ClothTickFunction.AddPrerequisite(this, PrimaryComponentTick);
}

const FClothCollisionData* UMwhSecondaryComponent::GetClothCollisions(const USkeletalMeshComponent* Garment) const
{
	const FClothWearer* Wearer = ClothWearers.FindByPredicate([Garment](const FClothWearer& Item) { return Item.Mesh.Get() == Garment; });
	return Wearer ? &Wearer->Given : nullptr;
}

void UMwhSecondaryComponent::RemoveClothWearer(USkeletalMeshComponent* Garment)
{
	for (int32 Index = ClothWearers.Num() - 1; Index >= 0; --Index)
	{
		USkeletalMeshComponent* Mesh = ClothWearers[Index].Mesh.Get();
		if (Mesh == Garment || !Mesh)
		{
			if (Mesh)
			{
				Mesh->ClothTickFunction.RemovePrerequisite(this, PrimaryComponentTick);
				for (FClothingSimulationInstance& Instance : Mesh->GetClothingSimulationInstances())
				{
					if (Instance.GetClothingSimulation())
					{
						Instance.ClearExternalCollisions();
					}
				}
			}
			ClothWearers.RemoveAtSwap(Index);
		}
	}
}

void UMwhSecondaryComponent::RefreshClothWearer(USkeletalMeshComponent* Garment)
{
	for (FClothWearer& Wearer : ClothWearers)
	{
		Wearer.bDirty |= Wearer.Mesh.Get() == Garment;
	}
}

bool UMwhSecondaryComponent::IsClothCollider(FName Name) const
{
	const FString Text = Name.ToString();
	auto Matches = [&Text](const FString& Pattern) { return Text.MatchesWildcard(Pattern.TrimStartAndEnd(), ESearchCase::IgnoreCase); };
	return ClothColliders.ContainsByPredicate(Matches) || ClothHandColliders.ContainsByPredicate(Matches);
}

bool UMwhSecondaryComponent::IsClothHandCollider(FName Name) const
{
	const FString Text = Name.ToString();
	return ClothHandColliders.ContainsByPredicate([&Text](const FString& Pattern) { return Text.MatchesWildcard(Pattern.TrimStartAndEnd(), ESearchCase::IgnoreCase); });
}

void UMwhSecondaryComponent::FitClothWearer(FClothWearer& Wearer)
{
	Wearer.bDirty = false;
	Wearer.FittedFor = CapsuleVersion;
	Wearer.Colliders.Init(FClothCollider(), BodyCapsules.Num());
	USkeletalMeshComponent* Garment = Wearer.Mesh.Get();
	const USkeletalMesh* GarmentMesh = Garment ? Garment->GetSkeletalMeshAsset() : nullptr;
	USkinnedMeshComponent* Mesh = Body.Get();
	MwhSec::FMeshRead Read;
	FString Error;
	if (!GarmentMesh || !Mesh || !Read.Init(*Mesh, Error))
	{
		return;
	}
	// The garment's cloth at rest: every clothing asset's simulation mesh (its first LOD), in the garment's reference pose,
	// which is the body's
	TArray<FVector3f> Particles;
	for (const UClothingAssetBase* Base : GarmentMesh->GetMeshClothingAssets())
	{
		const UClothingAssetCommon* Asset = Cast<UClothingAssetCommon>(Base);
		if (Asset && !Asset->LodData.IsEmpty())
		{
			Particles.Append(Asset->LodData[0].PhysicalMeshData.Vertices);
		}
	}
	if (Particles.IsEmpty())
	{
		return;
	}
	// No particle at rest is to lie within the cloth's thickness and the clearance of a collider (at rest nothing pushes the
	// fitted garment). A collider that only follows its bones is made as much thinner as that needs; one left thinner than a
	// centimetre is not given. A ball that goes with a soft region's tissue is made one that touches the same foremost point
	// from under it, as little under it and as large as that allows: smaller balls reach nearer to the cloth where the body
	// curves away from a large one, and a ball only pushes the cloth once the tissue swings out further than that depth.
	const float Keep = FMath::Max(ClothThickness, 0.f) + FMath::Max(ClothClearance, 0.f);
	auto ClearOf = [&Particles, Keep](const FVector3f& Center, float Radius)
	{
		const float Least = FMath::Square(Radius + Keep);
		for (const FVector3f& P : Particles)
		{
			if (FVector3f::DistSquared(P, Center) < Least)
			{
				return false;
			}
		}
		return true;
	};
	FString Given;
	for (int32 Index = 0; Index < BodyCapsules.Num(); ++Index)
	{
		const FMwhSecBodyCapsule& Capsule = BodyCapsules[Index];
		const int32 Bone = IsClothCollider(Capsule.Name) ? Read.FindBone(Capsule.Bone) : INDEX_NONE;
		if (Bone == INDEX_NONE)
		{
			continue;
		}
		const FMatrix44f ToRest = Read.RefInverse(Bone).Inverse();
		const FVector3f A = ToRest.TransformPosition(Capsule.A), B = ToRest.TransformPosition(Capsule.B);
		FClothCollider& Out = Wearer.Colliders[Index];
		// (what every frame's feed asks of it, found once: its bone in the body, the soft region of its name, whether it is a hand's)
		Out.Bone = Mesh->GetBoneIndex(Capsule.Bone);
		Out.Region = Shared ? Shared->Flesh.FindRegion(Capsule.Name) : INDEX_NONE;
		Out.bHand = IsClothHandCollider(Capsule.Name);
		if (Out.Region != INDEX_NONE && A.Equals(B, 0.01f) && !Capsule.Facing.IsNearlyZero())
		{
			const FVector3f Facing = ToRest.TransformVector(Capsule.Facing).GetSafeNormal();
			const float Full = Capsule.RadiusA;
			const FVector3f Foremost = A + Facing * Full;
			// (a ball deeper than this under the skin meets the cloth in no swing of the tissue)
			constexpr float MostDepth = 5.f;
			float BestDepth = MAX_flt, BestRadius = 0.f;
			for (const float Share : { 1.f, 0.8f, 0.6f, 0.45f, 0.3f })
			{
				const float Radius = Full * Share;
				auto Clear = [&](float Depth) { return ClearOf(Foremost - Facing * (Radius + Depth), Radius); };
				if (Radius < 1.f || !Clear(MostDepth))
				{
					continue;
				}
				float Low = 0.f, High = MostDepth;
				if (Clear(0.f))
				{
					High = 0.f;
				}
				for (int32 Step = 0; Step < 14 && High > 0.f; ++Step)
				{
					const float Mid = 0.5f * (Low + High);
					(Clear(Mid) ? High : Low) = Mid;
				}
				// (the largest ball that is within 3 mm of the least depth)
				if (High < BestDepth - 0.3f || BestRadius == 0.f)
				{
					BestDepth = High;
					BestRadius = Radius;
				}
			}
			if (BestRadius >= 1.f)
			{
				Out.bGiven = true;
				Out.RadiusA = Out.RadiusB = BestRadius;
				// (the new centre, from the old one, in the bone's space)
				Out.Shift = Read.RefInverse(Bone).TransformVector(Facing * (Full - BestRadius - BestDepth));
				Given += FString::Printf(TEXT(" %s(r %.1f, %.1f under)"), *Capsule.Name.ToString(), BestRadius, BestDepth);
			}
			continue;
		}
		const FVector3f Axis = B - A;
		const float Length2 = Axis.SizeSquared();
		float Shrink = 0.f;
		for (const FVector3f& P : Particles)
		{
			const float T = Length2 > 1.e-6f ? FMath::Clamp(FVector3f::DotProduct(P - A, Axis) / Length2, 0.f, 1.f) : 0.f;
			Shrink = FMath::Max(Shrink, FMath::Lerp(Capsule.RadiusA, Capsule.RadiusB, T) + Keep - FVector3f::Dist(P, A + Axis * T));
		}
		if (FMath::Min(Capsule.RadiusA, Capsule.RadiusB) - Shrink >= 1.f)
		{
			Out.bGiven = true;
			Out.RadiusA = Capsule.RadiusA - Shrink;
			Out.RadiusB = Capsule.RadiusB - Shrink;
			Given += FString::Printf(TEXT(" %s(-%.1f)"), *Capsule.Name.ToString(), Shrink);
		}
	}
	LastClothColliders = Given.IsEmpty() ? FString(TEXT(" none")) : Given;
	UE_LOGF(LogMwhSecondary, Display, "MWHSEC cloth of %ls meets the body: %d particles; colliders (cm smaller):%ls", *Garment->GetName(), Particles.Num(), *LastClothColliders);
}

void UMwhSecondaryComponent::PlaceClothColliders(const FClothWearer& Wearer, float Ahead, FClothCollisionData& Out, TArray<bool>* OutSoft) const
{
	const USkinnedMeshComponent* Mesh = Body.Get();
	const USkeletalMeshComponent* Garment = Wearer.Mesh.Get();
	// (the external collisions are in the garment component's space; they map to no bone of its own)
	const FTransform BodyToGarment = Mesh->GetComponentTransform().GetRelativeTransform(Garment->GetComponentTransform());
	const TArray<FTransform>& Bones = Mesh->GetComponentSpaceTransforms();
	const int32 Hands = CVarHandContacts.GetValueOnGameThread();
	const bool bHands = Hands >= 2 || (Hands == 1 && bHandContacts);
	const bool bSoftOnly = CVarClothCollisions.GetValueOnGameThread() == 2;
	for (int32 Capsule = 0; Capsule < BodyCapsules.Num() && Capsule < Wearer.Colliders.Num(); ++Capsule)
	{
		const FMwhSecBodyCapsule& C = BodyCapsules[Capsule];
		const FClothCollider& Given = Wearer.Colliders[Capsule];
		const int32 Bone = Given.bGiven && (bHands || !Given.bHand) && (!bSoftOnly || Given.bHand || Given.Region != INDEX_NONE) ? Given.Bone : INDEX_NONE;
		if (!Bones.IsValidIndex(Bone))
		{
			continue;
		}
		// A collider named as a soft region goes with that region's tissue (component space). The ball stands for the skin at its foremost point, so it goes along the
		// way that skin faces, by what the tissue's deepest handle moves that way: a belly that bounces up and down slides along its skin and moves none of it outward
		// at the ball's flank (the ball taken along whole pushed a Sweater's hem a centimetre past its limit each stride). The solve of this frame is not known yet:
		// the tissue is taken where the last one's speed has it at this frame's end (it was the last frame's, up to 1.8 cm behind on a heavy body's hop).
		FVector Moved(Shared->Flesh.GetApexDisplacement(Given.Region));
		if (Given.Region != INDEX_NONE && CVarClothBalls.GetValueOnGameThread() != 0)
		{
			const FVector Facing = Bones[Bone].TransformVectorNoScale(FVector(C.Facing)).GetSafeNormal();
			Moved = Facing * FVector::DotProduct(Moved + FVector(Shared->Flesh.GetApexVelocity(Given.Region)) * Ahead, Facing);
		}
		const FVector A = BodyToGarment.TransformPosition(Bones[Bone].TransformPosition(FVector(C.A + Given.Shift)) + Moved);
		const FVector B = BodyToGarment.TransformPosition(Bones[Bone].TransformPosition(FVector(C.B + Given.Shift)) + Moved);
		const int32 First = Out.Spheres.Emplace(Given.RadiusA, A, INDEX_NONE);
		if (OutSoft)
		{
			OutSoft->Add(Given.Region != INDEX_NONE);
		}
		if (!A.Equals(B, 0.01))
		{
			const int32 Second = Out.Spheres.Emplace(Given.RadiusB, B, INDEX_NONE);
			Out.SphereConnections.Emplace(First, Second);
			if (OutSoft)
			{
				OutSoft->Add(Given.Region != INDEX_NONE);
			}
		}
	}
}

void UMwhSecondaryComponent::GetClothLag(const USkeletalMeshComponent* Garment, float& OutBones, float& OutTissue)
{
	OutBones = OutTissue = 0.f;
	const FClothWearer* Wearer = ClothWearers.FindByPredicate([Garment](const FClothWearer& Item) { return Item.Mesh.Get() == Garment; });
	if (!Wearer || Wearer->Given.Spheres.IsEmpty() || !bActive || !Body.Get() || !Shared)
	{
		return;
	}
	WaitForSolve();
	FClothCollisionData Now;
	TArray<bool> Soft;
	PlaceClothColliders(*Wearer, 0.f, Now, &Soft);
	for (int32 Index = 0; Index < Now.Spheres.Num() && Index < Wearer->Given.Spheres.Num(); ++Index)
	{
		float& Out = Soft[Index] ? OutTissue : OutBones;
		Out = FMath::Max(Out, float(FVector::Dist(Now.Spheres[Index].LocalPosition, Wearer->Given.Spheres[Index].LocalPosition)));
	}
}

void UMwhSecondaryComponent::FeedClothWearers(bool bGive, float DeltaTime)
{
	USkinnedMeshComponent* Mesh = Body.Get();
	bGive = bGive && bActive && Mesh && Shared && CVarClothCollisions.GetValueOnGameThread() != 0;
	for (int32 Index = ClothWearers.Num() - 1; Index >= 0; --Index)
	{
		FClothWearer& Wearer = ClothWearers[Index];
		USkeletalMeshComponent* Garment = Wearer.Mesh.Get();
		if (!Garment)
		{
			ClothWearers.RemoveAtSwap(Index);
			continue;
		}
		FClothCollisionData& Data = Wearer.Given;
		Data.Reset();
		if (bGive && !Garment->GetClothingSimulationInstances().IsEmpty())
		{
			if (Wearer.bDirty || Wearer.FittedFor != CapsuleVersion)
			{
				FitClothWearer(Wearer);
			}
			PlaceClothColliders(Wearer, DeltaTime, Data, nullptr);
		}
		for (FClothingSimulationInstance& Instance : Garment->GetClothingSimulationInstances())
		{
			if (Instance.GetClothingSimulation())
			{
				Instance.ClearExternalCollisions();
				if (!Data.IsEmpty())
				{
					Instance.AddExternalCollisions(Data);
				}
			}
		}
	}
}

void UMwhSecondaryComponent::ProbeSkin(TConstArrayView<FVector3f> Points, float MaxRange, TArray<float>& OutSigned, TArray<FName>& OutBones)
{
	OutSigned.Init(BIG_NUMBER, Points.Num());
	OutBones.Init(NAME_None, Points.Num());
	USkinnedMeshComponent* Mesh = Body.Get();
	FString Error;
	MwhSec::FMeshRead Read;
	if (!bActive || !Mesh || !FleshAsset || !Mesh->GetSkinnedAsset() || !Read.Init(*Mesh, Error))
	{
		return;
	}
	// the body as the GPU draws it: the pose's skin matrices on the rest positions, and the tissue's displacement of the frame before
	const TArray<FTransform>& Bones = Mesh->GetComponentSpaceTransforms();
	TArray<FMatrix44f> Skin;
	Skin.SetNumUninitialized(Read.NumBones());
	for (int32 Bone = 0; Bone < Skin.Num(); ++Bone)
	{
		Skin[Bone] = Bones.IsValidIndex(Bone) ? Read.RefInverse(Bone) * FMatrix44f(Bones[Bone].ToMatrixWithScale()) : FMatrix44f::Identity;
	}
	const int32 Num = Read.NumVertices();
	TArray<FVector3f> Rest, Offsets;
	if (!ProbeBinding.IsValid() || ProbeVersion != RestVersion || ProbeBinding->NumPoints() != Num)
	{
		Rest.SetNumUninitialized(Num);
		for (int32 Vertex = 0; Vertex < Num; ++Vertex)
		{
			Rest[Vertex] = Read.Position(Vertex);
		}
		ProbeBinding = MakeShared<MwhSec::FFollowBinding>();
		ProbeBinding->Build(Rest, *FleshAsset, Read);
		ProbeVersion = RestVersion;
	}
	ProbeBinding->Evaluate(LastDisplacements, Offsets);
	TArray<FVector3f> Place, Normal;
	TArray<int32> Heaviest;
	Place.SetNumUninitialized(Num);
	Normal.SetNumUninitialized(Num);
	Heaviest.SetNumUninitialized(Num);
	TArray<TPair<int32, float>, TInlineAllocator<16>> Weights;
	const float Cell = FMath::Max(MaxRange, 0.5f);
	TMap<FIntVector, TArray<int32, TInlineAllocator<8>>> Grid;
	Grid.Reserve(Num);
	auto CellOf = [Cell](const FVector3f& P) { return FIntVector(FMath::FloorToInt32(P.X / Cell), FMath::FloorToInt32(P.Y / Cell), FMath::FloorToInt32(P.Z / Cell)); };
	for (int32 Vertex = 0; Vertex < Num; ++Vertex)
	{
		Read.Weights(Vertex, Weights);
		const FVector3f R = Read.Position(Vertex), N = Read.Normal(Vertex);
		FVector3f P = FVector3f::ZeroVector, Turned = FVector3f::ZeroVector;
		float Best = -1.f;
		int32 BestBone = INDEX_NONE;
		for (const TPair<int32, float>& Weight : Weights)
		{
			if (!Skin.IsValidIndex(Weight.Key))
			{
				continue;
			}
			P += Weight.Value * FVector3f(Skin[Weight.Key].TransformPosition(R));
			Turned += Weight.Value * FVector3f(Skin[Weight.Key].TransformVector(N));
			if (Weight.Value > Best)
			{
				Best = Weight.Value;
				BestBone = Weight.Key;
			}
		}
		Place[Vertex] = P + (Offsets.IsValidIndex(Vertex) ? Offsets[Vertex] : FVector3f::ZeroVector);
		Normal[Vertex] = Turned.GetSafeNormal();
		Heaviest[Vertex] = BestBone;
		Grid.FindOrAdd(CellOf(Place[Vertex])).Add(Vertex);
	}
	const FReferenceSkeleton& Skeleton = Mesh->GetSkinnedAsset()->GetRefSkeleton();
	for (int32 Index = 0; Index < Points.Num(); ++Index)
	{
		const FIntVector Centre = CellOf(Points[Index]);
		float BestDistance = MaxRange * MaxRange;
		int32 Nearest = INDEX_NONE;
		for (int32 X = -1; X <= 1; ++X)
		{
			for (int32 Y = -1; Y <= 1; ++Y)
			{
				for (int32 Z = -1; Z <= 1; ++Z)
				{
					if (const TArray<int32, TInlineAllocator<8>>* Items = Grid.Find(Centre + FIntVector(X, Y, Z)))
					{
						for (const int32 Vertex : *Items)
						{
							const float Distance = FVector3f::DistSquared(Place[Vertex], Points[Index]);
							if (Distance < BestDistance)
							{
								BestDistance = Distance;
								Nearest = Vertex;
							}
						}
					}
				}
			}
		}
		if (Nearest != INDEX_NONE)
		{
			OutSigned[Index] = FVector3f::DotProduct(Points[Index] - Place[Nearest], Normal[Nearest]);
			OutBones[Index] = Heaviest[Nearest] != INDEX_NONE ? Skeleton.GetBoneName(Heaviest[Nearest]) : NAME_None;
		}
	}
}
