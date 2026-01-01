#include "MwhSecondaryComponent.h"

#include "ClothCollisionData.h"
#include "ClothingAsset.h"
#include "ClothingSimulationInstance.h"
#include "ClothingSimulationInteractor.h"
#include "ClothingSystemRuntimeTypes.h"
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
#include "PhysicsEngine/PhysicsAsset.h"
#include "PhysicsEngine/SkeletalBodySetup.h"
#include "RHI.h"
#include "RHIShaderPlatform.h"

#include <atomic>

DEFINE_LOG_CATEGORY_STATIC(LogMwhSecondary, Log, All);

namespace
{
	TAutoConsoleVariable<int32> CVarEnable(TEXT("mwh.Sec.Enable"), 1, TEXT("0: no secondary motion, the body is its skin."));
	TAutoConsoleVariable<int32> CVarMode(TEXT("mwh.Sec.Mode"), 0, TEXT("0 the solver, 1 no displacement, 2 an analytic wave on the handles (a test of the feed), 3/4/5 every handle 3 cm along the body's X/Y/Z (what the mesh shows of it)."));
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
	TAutoConsoleVariable<int32> CVarDrawVolume(TEXT("mwh.Sec.DrawVolume"), 1,
		TEXT("1 (the default): a region that keeps its volume (a breast; the flesh asset's \"neck\") is drawn with its flank in or out by what takes the drawn volume's change "
			"back: forward it gets slimmer, pressed back wider. 0: drawn as solved (until cycle 7a: a breast drawn forward swelled by a third). The solver's motion is the same either way."));
	TAutoConsoleVariable<int32> CVarSmallPoseCuts(TEXT("mwh.Sec.SmallPoseCuts"), 1,
		TEXT("1 (the default): within the frames after a pose was set (a clip started or restarted), a cut of the pose of half a centimetre or more is that pose, not a motion the "
			"tissue feels. 0: the earlier rule (only a cut over the jump limits, about 4 cm in a frame: a smaller one twitched the tissue for a frame)."));
	// (2 by default: a capsule that rides one bone is fitted to the garment in the reference pose, and is not where the body is in another: at the Idle it pushed held
	// particles of a Sweater 1.1 to 1.7 cm off their skinned place on the slim bodies, in a run, the range of motion or a reach up to 3.9 cm, and without the capsules no
	// more cloth is in the skin on any of the 21 bodies: the cloth's own limits and backstop hold it. Docs/CYCLE5.md, "Solvers: tissue and cloth")
	TAutoConsoleVariable<int32> CVarClothCollisions(TEXT("mwh.Sec.ClothCollisions"), 2,
		TEXT("What of the body the garments' cloth meets (AddClothWearer). 2 (the default): the balls that go with a soft region's tissue, and the hands while they press. 1: also "
			"the body's capsules that ride one bone (the earlier rule). 0: nothing."));
	TAutoConsoleVariable<int32> CVarDrapeSleeves(TEXT("mwh.Cloth.Drape.Sleeves"), 2,
		TEXT("Sleeves that hang (the Bell Blouse). 2 (the default): they fall over the arms, and from the elbow down, where the arm's skin is drawn inside the sleeve, an arm's collider is as thick as "
			"the skin is wide and is not made thinner for the cloth at rest. 1: every collider of the arm has the skin's mean width less up to a centimetre (the first round: the cloth lay inside "
			"the skin wherever it lay on the arm, at rest too). 0, as before cycle 8: the arms are left out where they are inside the garment, and the sleeves keep the side of the arm they "
			"were cut on (read when a garment is fitted)"));
	TAutoConsoleVariable<float> CVarDrapeSleeveOver(TEXT("mwh.Cloth.Drape.SleeveOverCm"), 0.f,
		TEXT("With mwh.Cloth.Drape.Sleeves 2: how much thicker than the skin's widest an arm's collider is from the elbow down (cm, -1.5 to 3; the cloth keeps its own centimetre off it "
			"besides, so at -1 the cloth lies on the skin's widest place. At 0 the cloth stops 4.4 to 4.6 cm from the forearm's line: in the Run the Bell Blouse's side lay "
			"folded over on it, edges folded by up to 170 degrees at 4.6 to 5.1 cm from that line)"));
	TAutoConsoleVariable<int32> CVarClothBalls(TEXT("mwh.Sec.ClothBalls"), 1,
		TEXT("How a cloth collider that goes with a soft region's tissue moves. 1 (the default): along the way the skin at its foremost point faces, by the tissue as its speed has "
			"it at the frame's end. 0: the earlier rule (by the whole displacement of the region's deepest handle as the frame before left it)."));
	TAutoConsoleVariable<int32> CVarDrapeOnBones(TEXT("mwh.Cloth.Drape.OnBones"), 1,
		TEXT("1: the trunk's and the legs' capsules a hanging garment's cloth meets ride their bones through the solver's steps, with the speed they have; those between two bones, the hands and "
			"the tissue's balls are given anew every frame. 0: all of them are (the earlier rule: a leg jumped from frame to frame). Read when a garment is fitted; with 1, "
			"mwh.Sec.ClothCollisions 0 leaves the capsules on the bones as they are."));
	TAutoConsoleVariable<int32> CVarDrapeTrunkUnder(TEXT("mwh.Cloth.Drape.TrunkUnder"), 1,
		TEXT("How the trunk that a hanging garment's cloth meets (a coat's) takes in what is worn under it. 1: what stands no further than 4 cm off the skin; 0: as before, where the 4 cm counted from "
			"the last piece of cloth taken in: along a wide sleeve they walked out to the wrist, the trunk was up to 48 cm wide on each side, and pushed a hole into the coat's side"));
	TAutoConsoleVariable<float> CVarDrapeHand(TEXT("mwh.Cloth.Drape.HandCm"), 0.f,
		TEXT("Cloth that hangs from the arms meets the hands too: a round from the wrist to the knuckles, this thick (cm, its radius; a palm is 1.5 to 2 cm deep on each side). 0: the arm ends at "
			"the wrist, and in the Run a wide top's panel came through the back of the hand. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarDrapeFeet(TEXT("mwh.Cloth.Drape.Feet"), 1,
		TEXT("1: cloth that hangs down to the feet meets them: three rounds on each foot's bone (the ankle to the heel, the ankle to the ball, the ball to the toes), as thick as the skin and the shoe "
			"on it. 0: the legs' colliders end at the ankle (before: heel, ankle and toes cut through the hem of wide trousers). Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarDrapeFootShape(TEXT("mwh.Cloth.Drape.FootShape"), 1,
		TEXT("What pushes the drawn cloth of wide trousers off the feet (mwh.Cloth.Layers.Shins 1, 3). 1: rounds that hold the whole shoe, or the bare foot: heel low and high, the ankle, the middle, two beside "
			"each other at the ball and at the tip. 0: the solver's three (mwh.Cloth.Drape.Feet: a shoe stood 1.5 to 4.7 cm out of them, and a sneaker's heel and a toe cap showed through the cloth). "
			"Read each frame"));
	TAutoConsoleVariable<float> CVarDrapeArmApart(TEXT("mwh.Cloth.Drape.ArmApartCm"), 3.f,
	TEXT("A hand (or a finger) that came inside a skirt's or a dress' cloth is not given to it again before it is out of it by this much (cm between its skin and the nearest particle; read each "
		"frame), or has been out of it for a third of a second: one that hangs beside a hem touches it all the time. 0: as soon as one end of it is out: in the Run the hem was hooked on the fingers and dragged out into a horn"));
TAutoConsoleVariable<float> CVarDrapeThinnestArm(TEXT("mwh.Cloth.Drape.ThinnestArmCm"), 0.4f,
		TEXT("The thinnest collider of an arm a hanging garment's cloth is given (cm, its radius as fitted; the cloth keeps its own centimetre off it besides). At 1, the limit of the other "
			"colliders and the earlier rule, no finger was ever given: it stood through the skirt, and one that got in took the whole arm's colliders away. Read when a garment is fitted."));
	TAutoConsoleVariable<FString> CVarTune(TEXT("mwh.Sec.Tune"), TEXT(""),
		TEXT("Tissue numbers set over the flesh asset's, for tuning and for old against new on one page: <region name's start>.<parameter>=<value>;... (breast.shear_modulus=1300;"
			"glute.knee=0.45; parameters: FMwhSecFleshSim::TuneRegions). Empty: the asset's. A parameter once set stays until it is set again or the body is attached anew."));
	TAutoConsoleVariable<int32> CVarPoseStep(TEXT("mwh.Sec.PoseStep"), 1,
		TEXT("1 (the default): the pose the tissue reads in a frame is the one the frame before's time step made (the host sets its clip's time after the body's evaluation, which "
			"so shows it a frame later), and the solver gets that time step with it. 0: this frame's (the earlier rule: after a long frame the next, short one showed the long "
			"frame's way: the skin's speed read several times too high for a frame and kicked the tissue; a page whose frames are uneven twitched)."));
	TAutoConsoleVariable<int32> CVarBasisTask(TEXT("mwh.Sec.BasisTask"), 1,
		TEXT("1: the tissue's morph targets for a committed body are made by a task and come a few frames after it, as those of the body before go through a slider's drag; 0: in the commit's own frame, as "
			"before (three frames of 30 ms at a slider's release, natively)"));
	TAutoConsoleVariable<int32> CVarAsync(TEXT("mwh.Sec.Async"), 1, TEXT("0: the solve runs on the game thread (tests)."));
	TAutoConsoleVariable<int32> CVarGarmentSync(TEXT("mwh.Sec.GarmentSync"), 1,
		TEXT("1 (the default): what is worn follows the tissue of the frame's own solve, the one the skin is drawn with (FinishSolveForGarments: the game thread waits for the solve "
			"before the garments' pose and cloth, not at the frame's end). 0: the earlier rule, the solve of the frame before taken on by its speed."));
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

bool UMwhSecondaryComponent::FitRestNow()
{
	if (!bRestDirty || !bActive || !Shared)
	{
		return false;
	}
	WaitForSolve();
	FString Error;
	FMwhSecFleshRest Rest;
	const bool bBuilt = BuildRest(Rest, Error);
	if (bBuilt)
	{
		GiveRest(MoveTemp(Rest));
	}
	bRestDirty = false;
	return bBuilt;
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
	const FMwhSecRegionHold One{ Region, Scale, false };
	SetRegionSoftnesses(MakeArrayView(&One, 1));
}

void UMwhSecondaryComponent::SetRegionSoftnesses(TConstArrayView<FMwhSecRegionHold> Holds)
{
	// (the next solve takes them on, on its worker, before its first step: the frame of a click on a garment neither waits for the solve that runs, beside the garment's fit (up to
	// 10 ms), nor makes the regions' body anew itself (up to 4))
	SoftnessToSet.Append(Holds.GetData(), Holds.Num());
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
	bFreeRadiiFound = false;
	Out = MoveTemp(Binding.Rest);
	return true;
}

TConstArrayView<FMwhSecSkinPoint> UMwhSecondaryComponent::GetSkinPoints()
{
	const USkinnedMeshComponent* Mesh = Body.Get();
	if (!bFreeRadiiFound && Mesh && !SkinPoints.IsEmpty())
	{
		bFreeRadiiFound = true;
		MwhSec::FMeshRead Read;
		FString Error;
		if (Read.Init(*Mesh, Error))
		{
			FMwhSecFleshBinding::FindFreeRadii(Read, SkinPoints);
		}
	}
	return SkinPoints;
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
	// (the solver has the asset's numbers again: mwh.Sec.Tune is applied anew on the next tick)
	AppliedTune.Reset();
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

void UMwhSecondaryComponent::TakeBasis()
{
	if (!BasisTask.IsValid() || !BasisTask.IsCompleted())
	{
		return;
	}
	const FBasisMade Made = BasisTask.GetResult();
	BasisTask = {};
	USkinnedMeshComponent* Mesh = Body.Get();
	NumMorphDeltas = Made.Deltas;
	if (Made.Set && Mesh && MorphSetId != INDEX_NONE && Mesh->IsValidExternalMorphSetLODIndex(0))
	{
		MwhSec::FMorphBasis::Start(*Made.Set);
		MorphSet = Made.Set;
		Mesh->AddExternalMorphSet(0, MorphSetId, MorphSet);
		Mesh->RefreshExternalMorphTargetWeights(false);
	}
}

void UMwhSecondaryComponent::Detach()
{
	WaitForSolve();
	if (BasisTask.IsValid())
	{
		BasisTask.Wait();
		BasisTask = {};
	}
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
	LastBindDisplacements.Reset();
	SkinPlaceBinding.Reset();
	LimbFixData.Reset();
	MorphSet.Reset();
	MorphSetId = INDEX_NONE;
	Shared.Reset();
	SoftnessToSet.Reset();
	bActive = false;
	bResultPending = false;
	LastStats = FMwhSecStats();
}

void UMwhSecondaryComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);
	const double Start = FPlatformTime::Seconds();
	FrameGameMs = 0.f;
	FrameWaitMs = 0.f;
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
	{
		// (mwh.Sec.Tune: read when its text changed, the solve of the frame before is over)
		const FString Tune = CVarTune.GetValueOnGameThread();
		if (Tune != AppliedTune && Shared)
		{
			AppliedTune = Tune;
			TArray<FString> Items;
			Tune.ParseIntoArray(Items, TEXT(";"));
			for (const FString& Item : Items)
			{
				FString Left, Value, Name, Parameter;
				if (Item.Split(TEXT("="), &Left, &Value) && Left.TrimStartAndEnd().Split(TEXT("."), &Name, &Parameter))
				{
					const bool bOk = Shared->Flesh.TuneRegions(Name, Parameter, FCString::Atof(*Value));
					UE_LOGF(LogMwhSecondary, Display, "MWHSEC tune %ls.%ls=%ls %ls", *Name, *Parameter, *Value.TrimStartAndEnd(), bOk ? TEXT("set") : TEXT("NOT FOUND"));
				}
			}
		}
	}
	{
		// (mwh.Sec.Field: the field the handles are drawn with changed: the morph basis and what the rest state has of the field are made anew)
		const int32 FieldSetting = UMwhSecFleshAsset::GetFieldSetting();
		if (FieldSetting != AppliedField)
		{
			if (AppliedField != MIN_int32)
			{
				++RestVersion;
				bRestDirty = true;
				bBasisDirty = true;
			}
			AppliedField = FieldSetting;
		}
	}
	FitRestNow();
	// the garments' cloth: the body's colliders and the tissue of the frame before, before their simulations start
	FeedClothWearers(/*bGive*/ true, DeltaTime);
	TakeBasis();
	if (bBasisDirty && MorphSetId != INDEX_NONE && !BasisTask.IsValid())
	{
		// the normals' deltas from the committed shape: a new set under the same id (the old one goes when the renderer lets go of it)
		FString Error;
		MwhSec::FMeshRead Read;
		if (CVarBasisTask.GetValueOnGameThread() != 0)
		{
			// (it reads the mesh's own LOD alone, which stays; a shape committed meanwhile makes the set again)
			if (Read.Init(*Mesh, Error))
			{
				BasisTask = UE::Tasks::Launch(TEXT("MwhSecBasis"), [Source = MwhSec::FMorphBasis::SourceOf(*FleshAsset), Read, Platform = GShaderPlatformForFeatureLevel[GetWorld()->GetFeatureLevel()]]()
					{
						FBasisMade Made;
						Made.Set = MwhSec::FMorphBasis::Make(Source, Read, Platform, Made.Deltas);
						return Made;
					});
			}
		}
		else if (Read.Init(*Mesh, Error))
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
	// (the pose's own time step: mwh.Sec.PoseStep)
	S.Pose.DeltaTime = CVarPoseStep.GetValueOnGameThread() != 0 && LastTickDeltaTime > 0.f ? LastTickDeltaTime : DeltaTime;
	LastTickDeltaTime = DeltaTime;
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
	S.Softness = MoveTemp(SoftnessToSet);
	SoftnessToSet.Reset();
	if (CVarAsync.GetValueOnGameThread() != 0)
	{
		Task = UE::Tasks::Launch(TEXT("MwhSecFrame"), [Keep = Shared]() { Keep->Solve(); });
	}
	else
	{
		S.Solve();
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
	// (what is drawn: the solver's displacements with the flanks of the regions that keep their volume in or out, FMwhSecFleshSim::DrawVolume;
	// mwh.Sec.DrawVolume 0: as solved)
	const TConstArrayView<FVector3f> Drawn = CVarDrawVolume.GetValueOnGameThread() != 0 ? Shared->Flesh.GetDrawnBindDisplacements() : Shared->Flesh.GetBindDisplacements();
	WriteSetWeights(Body.Get(), MorphSetId, Drawn);
	LastDisplacements = Shared->Flesh.GetDisplacements();
	// (what the body is drawn with, in bind space: ProbeSkin)
	LastBindDisplacements = Drawn;
	LastBindVelocities = Shared->Flesh.GetBindVelocities();
	LastRegionMoves.Reset();
	for (int32 Region = 0; FleshAsset && Region < FleshAsset->Regions.Num(); ++Region)
	{
		const int32 Found = Shared->Flesh.FindRegion(FleshAsset->Regions[Region].Name);
		LastRegionMoves.Emplace(Shared->Flesh.GetApexDisplacement(Found), Shared->Flesh.GetApexVelocity(Found));
	}
	LastStats.Flesh = Shared->Flesh.GetStats();
	LastStats.EndWaitMs = FrameWaitMs + float((Waited - Start) * 1000.0);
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

bool UMwhSecondaryComponent::FinishSolveForGarments()
{
	if (CVarGarmentSync.GetValueOnGameThread() == 0 || !bActive || !Shared || !bResultPending)
	{
		return false;
	}
	const double Start = FPlatformTime::Seconds();
	WaitForSolve();
	const double Waited = FPlatformTime::Seconds();
	LastRegionMoves.Reset();
	for (int32 Region = 0; FleshAsset && Region < FleshAsset->Regions.Num(); ++Region)
	{
		const int32 Found = Shared->Flesh.FindRegion(FleshAsset->Regions[Region].Name);
		LastRegionMoves.Emplace(Shared->Flesh.GetApexDisplacement(Found), Shared->Flesh.GetApexVelocity(Found));
	}
	// (the cloth's colliders once more, where this solve left the tissue: the tick gave them where the solve before and its speed had it)
	FeedClothWearers(/*bGive*/ true, 0.f);
	FrameWaitMs += float((Waited - Start) * 1000.0);
	FrameGameMs += float((FPlatformTime::Seconds() - Waited) * 1000.0);
	return true;
}

bool UMwhSecondaryComponent::GetRegionMove(FName Region, float Ahead, FVector& OutMove) const
{
	OutMove = FVector::ZeroVector;
	if (!bActive || !FleshAsset || CVarEnable.GetValueOnGameThread() == 0)
	{
		return false;
	}
	const int32 Index = FleshAsset->Regions.IndexOfByPredicate([Region](const FMwhSecFleshRegion& R) { return R.Name == Region; });
	if (!LastRegionMoves.IsValidIndex(Index))
	{
		return false;
	}
	// (the speed's part no larger than the displacement's own order: a kick of one frame does not throw the cloth)
	const FVector Extra = FVector(LastRegionMoves[Index].Value) * double(Ahead);
	OutMove = FVector(LastRegionMoves[Index].Key) + Extra.GetClampedToMaxSize(1.5);
	return true;
}

void UMwhSecondaryComponent::FollowSkinPlaces(TConstArrayView<FVector3f> Places)
{
	SkinPlaceBinding.Reset();
	const USkinnedMeshComponent* Mesh = Body.Get();
	MwhSec::FMeshRead Read;
	FString Error;
	if (!bActive || !FleshAsset || !Mesh || Places.IsEmpty() || !Read.Init(*Mesh, Error))
	{
		return;
	}
	// (the places lie on the skin: each takes the handle weights of the body's moved vertex it stands on, as a garment's vertex does: FFollowBinding)
	SkinPlaceBinding = MakeShared<MwhSec::FFollowBinding>();
	SkinPlaceBinding->Build(Places, *FleshAsset, Read, 0.3f, 1.f);
}

bool UMwhSecondaryComponent::GetSkinPlaceOffsets(float Ahead, TArray<FVector3f>& Out) const
{
	Out.Reset();
	if (!bActive || !FleshAsset || !SkinPlaceBinding.IsValid() || CVarEnable.GetValueOnGameThread() == 0 || LastBindDisplacements.Num() != FleshAsset->NumHandles())
	{
		return false;
	}
	if (Ahead > 0.f && LastBindVelocities.Num() == LastBindDisplacements.Num())
	{
		// (the speed's part no larger than the displacement's own order, as GetRegionMove has it)
		TArray<FVector3f, TInlineAllocator<256>> Taken;
		Taken.SetNumUninitialized(LastBindDisplacements.Num());
		for (int32 Handle = 0; Handle < Taken.Num(); ++Handle)
		{
			Taken[Handle] = LastBindDisplacements[Handle] + (LastBindVelocities[Handle] * Ahead).GetClampedToMaxSize(1.5f);
		}
		SkinPlaceBinding->Evaluate(Taken, Out);
	}
	else
	{
		SkinPlaceBinding->Evaluate(LastBindDisplacements, Out);
	}
	return true;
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

const FClothCollisionData* UMwhSecondaryComponent::GetClothOuterCollisions(const USkeletalMeshComponent* Garment) const
{
	const FClothWearer* Wearer = ClothWearers.FindByPredicate([Garment](const FClothWearer& Item) { return Item.Mesh.Get() == Garment; });
	return Wearer && Wearer->bOnBones ? &Wearer->Outer : nullptr;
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

void UMwhSecondaryComponent::FitDrapedWearer(USkeletalMeshComponent* Garment)
{
	const USkeletalMesh* GarmentMesh = Garment ? Garment->GetSkeletalMeshAsset() : nullptr;
	FClothWearer* Wearer = ClothWearers.FindByPredicate([Garment](const FClothWearer& Item) { return Item.Mesh.Get() == Garment; });
	if (!GarmentMesh || !Wearer || !Wearer->bDrapes || !bActive || !Body.Get() || !Shared)
	{
		return;
	}
	MakeClothBodies(*GarmentMesh);
	FitClothWearer(*Wearer);
}

void UMwhSecondaryComponent::MakeClothBodies(const USkeletalMesh& GarmentMesh)
{
	const bool bOnBones = CVarDrapeOnBones.GetValueOnGameThread() != 0;
	for (UClothingAssetBase* Base : GarmentMesh.GetMeshClothingAssets())
	{
		// (ours are the transient ones: an asset that was cooked with bodies of its own keeps them. One of ours stays the same object: a simulation holds on to it)
		UClothingAssetCommon* Asset = Cast<UClothingAssetCommon>(Base);
		if (Asset && !Asset->PhysicsAsset && bOnBones)
		{
			Asset->PhysicsAsset = NewObject<UPhysicsAsset>(GetTransientPackage(), NAME_None, RF_Transient);
		}
		else if (Asset && Asset->PhysicsAsset && !bOnBones && Asset->PhysicsAsset->HasAnyFlags(RF_Transient))
		{
			Asset->PhysicsAsset = nullptr;
		}
	}
}

/** What a hanging garment meets the body with, on its way: the wearer as it is to be, and what the search reads that the game thread may change meanwhile */
struct UMwhSecondaryComponent::FWearerOrder
{
	FClothWearer Wearer;
	const USkeletalMesh* GarmentMesh = nullptr;
	TArray<FMwhSecBodyCapsule> Capsules;
	TSharedPtr<FShared> Flesh;
	uint32 Version = 0;
	bool bMade = false;
	FClothSearch Found;
};

TSharedPtr<UMwhSecondaryComponent::FWearerOrder> UMwhSecondaryComponent::OrderWearer(const USkeletalMesh* GarmentMesh, TArray<FVector3f> Under, float SeatThinnerCm, float CalfThickerCm, int32 HipRound,
	float ThighThickerCm, bool bSnug) const
{
	if (!GarmentMesh || !bActive || !Body.Get() || !Shared)
	{
		return nullptr;
	}
	TSharedPtr<FWearerOrder> Order = MakeShared<FWearerOrder>();
	Order->GarmentMesh = GarmentMesh;
	Order->Capsules = BodyCapsules;
	Order->Flesh = Shared;
	Order->Version = CapsuleVersion;
	Order->Wearer.bDrapes = true;
	Order->Wearer.SeatThinnerCm = SeatThinnerCm;
	Order->Wearer.CalfThickerCm = CalfThickerCm;
	Order->Wearer.HipRound = HipRound;
	Order->Wearer.ThighThickerCm = ThighThickerCm;
	Order->Wearer.Under = MoveTemp(Under);
	Order->Wearer.bSnug = bSnug;
	return Order;
}

void UMwhSecondaryComponent::MakeWearer(FWearerOrder& Order, TConstArrayView<const FClothPhysicalMeshData*> Cloths) const
{
	Order.bMade = FindClothColliders(Order.Wearer, Order.GarmentMesh, Cloths, Order.Capsules, Order.Flesh.Get(), Order.Found);
}

bool UMwhSecondaryComponent::TakeWearer(USkeletalMeshComponent* Garment, FWearerOrder& Order)
{
	const USkeletalMesh* GarmentMesh = Garment ? Garment->GetSkeletalMeshAsset() : nullptr;
	FClothWearer* Wearer = ClothWearers.FindByPredicate([Garment](const FClothWearer& Item) { return Item.Mesh.Get() == Garment; });
	if (!Order.bMade || Order.Version != CapsuleVersion || !GarmentMesh || GarmentMesh != Order.GarmentMesh || !Wearer || !Wearer->bDrapes || !bActive || !Body.Get() || !Shared)
	{
		return false;
	}
	MakeClothBodies(*GarmentMesh);
	Order.bMade = false;
	Wearer->Colliders = MoveTemp(Order.Wearer.Colliders);
	Wearer->Spheres = MoveTemp(Order.Wearer.Spheres);
	Wearer->Links = MoveTemp(Order.Wearer.Links);
	Wearer->FootRounds = MoveTemp(Order.Wearer.FootRounds);
	Wearer->bSleeves = Order.Wearer.bSleeves;
	Wearer->bFingerInside[0] = Wearer->bFingerInside[1] = false;
	Wearer->bOnBones = false;
	Wearer->OuterSpheres.Reset();
	Wearer->OuterLinks.Reset();
	Wearer->bDirty = false;
	Wearer->FittedFor = CapsuleVersion;
	TakeClothSearch(*Wearer, Order.Found);
	return true;
}

void UMwhSecondaryComponent::GiveClothBodies(FClothWearer& Wearer) const
{
	const USkinnedMeshComponent* Mesh = Body.Get();
	const USkeletalMeshComponent* Garment = Wearer.Mesh.Get();
	const USkeletalMesh* GarmentMesh = Garment->GetSkeletalMeshAsset();
	TArray<UPhysicsAsset*> Physics;
	bool bAll = true;
	for (const UClothingAssetBase* Base : GarmentMesh->GetMeshClothingAssets())
	{
		const UClothingAssetCommon* Asset = Cast<UClothingAssetCommon>(Base);
		UPhysicsAsset* Item = Asset ? Asset->PhysicsAsset.Get() : nullptr;
		if (Item && Item->HasAnyFlags(RF_Transient))
		{
			Item->SkeletalBodySetups.Reset();
			Physics.Add(Item);
		}
		else
		{
			bAll = false;
		}
	}
	if (Physics.IsEmpty())
	{
		return;
	}
	if (bAll)
	{
		const FReferenceSkeleton& Skeleton = GarmentMesh->GetRefSkeleton();
		TArray<int32> OuterOf;
		OuterOf.Init(INDEX_NONE, Wearer.Spheres.Num());
		TArray<bool> Linked;
		Linked.Init(false, Wearer.Spheres.Num());
		for (const FIntPoint& Link : Wearer.Links)
		{
			const FBodySphere& A = Wearer.Spheres[Link.X];
			const FBodySphere& B = Wearer.Spheres[Link.Y];
			Linked[Link.X] = Linked[Link.Y] = true;
			// (a bone the garment's own skeleton lacks has no place there: such a capsule is given as before)
			const FName Bone = A.Bone == B.Bone ? Mesh->GetBoneName(A.Bone) : FName();
			if (Bone.IsNone() || Skeleton.FindBoneIndex(Bone) == INDEX_NONE)
			{
				for (const int32 End : { Link.X, Link.Y })
				{
					OuterOf[End] = OuterOf[End] == INDEX_NONE ? Wearer.OuterSpheres.Add(End) : OuterOf[End];
				}
				Wearer.OuterLinks.Add(FIntPoint(OuterOf[Link.X], OuterOf[Link.Y]));
				continue;
			}
			// (the first radius is at the end the capsule's Z axis points to)
			const FVector Axis(A.Place - B.Place);
			FKTaperedCapsuleElem Capsule(A.Radius, B.Radius, float(Axis.Size()));
			Capsule.Center = FVector(A.Place + B.Place) * 0.5;
			Capsule.Rotation = Axis.IsNearlyZero() ? FRotator::ZeroRotator : FRotationMatrix::MakeFromZ(Axis).Rotator();
			for (UPhysicsAsset* Item : Physics)
			{
				const int32 Known = Item->SkeletalBodySetups.IndexOfByPredicate([Bone](const TObjectPtr<USkeletalBodySetup>& Other) { return Other && Other->BoneName == Bone; });
				USkeletalBodySetup* Setup = Known != INDEX_NONE ? Item->SkeletalBodySetups[Known].Get() : NewObject<USkeletalBodySetup>(Item, NAME_None, RF_Transient);
				if (Known == INDEX_NONE)
				{
					Setup->BoneName = Bone;
					Item->SkeletalBodySetups.Add(Setup);
				}
				Setup->AggGeom.TaperedCapsuleElems.Add(Capsule);
			}
		}
		for (int32 Sphere = 0; Sphere < Wearer.Spheres.Num(); ++Sphere)
		{
			if (!Linked[Sphere])
			{
				Wearer.OuterSpheres.Add(Sphere);
			}
		}
		Wearer.bOnBones = true;
	}
	int32 Riding = 0;
	for (const USkeletalBodySetup* Setup : Physics[0]->SkeletalBodySetups)
	{
		Riding += Setup->AggGeom.TaperedCapsuleElems.Num();
	}
	UE_LOGF(LogMwhSecondary, Display, "MWHSEC cloth of %ls: %d of the body's capsules ride their bones, %d are given every frame", *Garment->GetName(), Riding,
		Wearer.bOnBones ? Wearer.OuterLinks.Num() : Wearer.Links.Num());
	// (a simulation that runs reads its assets' bodies again before its next step, and starts again from where it is skinned to)
	for (const FClothingSimulationInstance& Instance : Garment->GetClothingSimulationInstances())
	{
		if (UClothingSimulationInteractor* Interactor = Instance.GetClothingSimulationInteractor())
		{
			Interactor->PhysicsAssetUpdated();
		}
	}
}

void UMwhSecondaryComponent::SetClothWearerDrapes(USkeletalMeshComponent* Garment, bool bDrapes, TArray<FVector3f> Under, float SeatThinnerCm, float CalfThickerCm, int32 HipRound, float ThighThickerCm)
{
	for (FClothWearer& Wearer : ClothWearers)
	{
		if (Wearer.Mesh.Get() == Garment)
		{
			Wearer.bDrapes = bDrapes;
			Wearer.SeatThinnerCm = SeatThinnerCm;
			Wearer.CalfThickerCm = CalfThickerCm;
			Wearer.HipRound = HipRound;
			Wearer.ThighThickerCm = ThighThickerCm;
			Wearer.Under = bDrapes ? MoveTemp(Under) : TArray<FVector3f>();
			Wearer.bDirty = true;
		}
	}
}

void UMwhSecondaryComponent::SetClothWearerSnug(USkeletalMeshComponent* Garment, bool bSnug)
{
	for (FClothWearer& Wearer : ClothWearers)
	{
		if (Wearer.Mesh.Get() == Garment && Wearer.bSnug != bSnug)
		{
			Wearer.bSnug = bSnug;
			Wearer.bDirty = true;
		}
	}
}

void UMwhSecondaryComponent::GetClothArms(const USkeletalMeshComponent* Garment, TArray<FVector4f>& Out) const
{
	Out.Reset();
	const FClothWearer* Wearer = ClothWearers.FindByPredicate([Garment](const FClothWearer& Item) { return Item.Mesh.Get() == Garment; });
	const USkinnedMeshComponent* Mesh = Body.Get();
	if (!Wearer || !Wearer->bDrapes || !Mesh || !Garment)
	{
		return;
	}
	const FTransform BodyToGarment = Mesh->GetComponentTransform().GetRelativeTransform(Garment->GetComponentTransform());
	const TArray<FTransform>& Bones = Mesh->GetComponentSpaceTransforms();
	for (int32 Capsule = 0; Capsule < BodyCapsules.Num() && Capsule < Wearer->Colliders.Num(); ++Capsule)
	{
		// (at their full width: the cloth's own colliders are thinner where they lay against it at rest)
		const FMwhSecBodyCapsule& C = BodyCapsules[Capsule];
		const FClothCollider& Given = Wearer->Colliders[Capsule];
		if (Given.Arm == INDEX_NONE || Wearer->bArmInside[Given.Arm] || !Bones.IsValidIndex(Given.Bone))
		{
			continue;
		}
		Out.Emplace(FVector3f(BodyToGarment.TransformPosition(Bones[Given.Bone].TransformPosition(FVector(C.A)))), C.RadiusA);
		Out.Emplace(FVector3f(BodyToGarment.TransformPosition(Bones[Given.Bone].TransformPosition(FVector(C.B)))), C.RadiusB);
	}
}

void UMwhSecondaryComponent::GetClothLowerLegs(const USkeletalMeshComponent* Garment, TArray<FName>& OutBones, TArray<FVector4f>& OutInBone, int32& OutCalves) const
{
	OutBones.Reset();
	OutInBone.Reset();
	OutCalves = 0;
	const FClothWearer* Wearer = ClothWearers.FindByPredicate([Garment](const FClothWearer& Item) { return Item.Mesh.Get() == Garment; });
	const USkinnedMeshComponent* Mesh = Body.Get();
	if (!Wearer || !Wearer->bDrapes || !Mesh || !Garment)
	{
		return;
	}
	static const FName CalfNames[2] = { TEXT("calf_l"), TEXT("calf_r") };
	for (const FMwhSecBodyCapsule& C : BodyCapsules)
	{
		if ((C.Name == CalfNames[0] || C.Name == CalfNames[1]) && Mesh->GetBoneIndex(C.Bone) != INDEX_NONE)
		{
			// (as wide as the skin where that stands out of the capsule most: the capsule is a straight cone at 0.9 of the skin's mean width, and the calf's back lies 2 to 3 cm over it, in the
			// middle of the lower leg. A hem laid over the capsule alone had the skin through it, up to 2 cm in 3 or 4 of a stride's 48 frames on heavy bodies)
			constexpr float MostSkinCm = 2.5f;
			const float SkinCm = FMath::Clamp(C.Inside, 0.f, MostSkinCm);
			OutBones.Add(C.Bone);
			OutInBone.Emplace(C.A, C.RadiusA + SkinCm);
			OutInBone.Emplace(C.B, C.RadiusB + SkinCm);
			++OutCalves;
		}
	}
	if (CVarDrapeFootShape.GetValueOnGameThread() != 0 && !Wearer->FootRounds.IsEmpty())
	{
		for (int32 End = 0; End + 1 < Wearer->FootRounds.Num(); End += 2)
		{
			const FBodySphere& A = Wearer->FootRounds[End];
			const FBodySphere& B = Wearer->FootRounds[End + 1];
			OutBones.Add(Mesh->GetBoneName(A.Bone));
			OutInBone.Emplace(A.Place, A.Radius);
			OutInBone.Emplace(B.Place, B.Radius);
		}
		return;
	}
	for (const FIntPoint& Link : Wearer->Links)
	{
		if (!Wearer->Spheres.IsValidIndex(Link.X) || !Wearer->Spheres.IsValidIndex(Link.Y) || Wearer->Spheres[Link.X].Bone != Wearer->Spheres[Link.Y].Bone)
		{
			continue;
		}
		const FName Bone = Mesh->GetBoneName(Wearer->Spheres[Link.X].Bone);
		if (Bone.ToString().StartsWith(TEXT("foot_")))
		{
			OutBones.Add(Bone);
			OutInBone.Emplace(Wearer->Spheres[Link.X].Place, Wearer->Spheres[Link.X].Radius);
			OutInBone.Emplace(Wearer->Spheres[Link.Y].Place, Wearer->Spheres[Link.Y].Radius);
		}
	}
}

void UMwhSecondaryComponent::GetClothRounds(const USkeletalMeshComponent* Garment, TArray<FVector4f>& OutSpheres, TArray<FIntPoint>& OutLinks) const
{
	OutSpheres.Reset();
	OutLinks.Reset();
	const FClothWearer* Wearer = ClothWearers.FindByPredicate([Garment](const FClothWearer& Item) { return Item.Mesh.Get() == Garment; });
	const USkinnedMeshComponent* Mesh = Body.Get();
	if (!Wearer || !Wearer->bDrapes || !Mesh || !Garment)
	{
		return;
	}
	const FTransform BodyToGarment = Mesh->GetComponentTransform().GetRelativeTransform(Garment->GetComponentTransform());
	const TArray<FTransform>& Bones = Mesh->GetComponentSpaceTransforms();
	for (const FBodySphere& Sphere : Wearer->Spheres)
	{
		const FTransform Bone = Bones.IsValidIndex(Sphere.Bone) ? Bones[Sphere.Bone] : FTransform::Identity;
		OutSpheres.Emplace(FVector3f(BodyToGarment.TransformPosition(Bone.TransformPosition(FVector(Sphere.Place)))), Sphere.Radius);
	}
	OutLinks = Wearer->Links;
}

bool UMwhSecondaryComponent::ClothHangsFromArms(const USkeletalMeshComponent* Garment) const
{
	const FClothWearer* Wearer = ClothWearers.FindByPredicate([Garment](const FClothWearer& Item) { return Item.Mesh.Get() == Garment; });
	return Wearer && Wearer->bSleeves;
}

bool UMwhSecondaryComponent::ClothHasSleeves()
{
	return CVarDrapeSleeves.GetValueOnAnyThread() != 0;
}

void UMwhSecondaryComponent::FindArmsInside(FClothWearer& Wearer) const
{
	const bool bWasInside[2] = { Wearer.bArmInside[0], Wearer.bArmInside[1] }, bFingerWas[2] = { Wearer.bFingerInside[0], Wearer.bFingerInside[1] };
	Wearer.bArmInside[0] = Wearer.bArmInside[1] = false;
	if (Wearer.bSleeves)
	{
		return;   // (they are, and the sleeves lie on them)
	}
	const float ApartCm = FMath::Min(CVarDrapeArmApart.GetValueOnGameThread(), 10.f);
	bool bTouches[2] = { false, false }, bFingerTouches[2] = { false, false };
	const USkinnedMeshComponent* Mesh = Body.Get();
	const USkeletalMeshComponent* Garment = Wearer.Mesh.Get();
	const FTransform BodyToGarment = Mesh->GetComponentTransform().GetRelativeTransform(Garment->GetComponentTransform());
	const TArray<FTransform>& Bones = Mesh->GetComponentSpaceTransforms();
	bool bInside[2] = { false, false }, bFingerIn[2] = { false, false };
	for (int32 Capsule = 0; Capsule < BodyCapsules.Num() && Capsule < Wearer.Colliders.Num(); ++Capsule)
	{
		const FClothCollider& Given = Wearer.Colliders[Capsule];
		if (Given.Arm == INDEX_NONE || !Given.bGiven || (Given.bFinger ? bFingerIn : bInside)[Given.Arm] || !Bones.IsValidIndex(Given.Bone))
		{
			continue;
		}
		// the capsule's two ends and the particle nearest to each: nearer the trunk or the leg than that particle, the arm is inside
		for (const FVector3f& Local : { BodyCapsules[Capsule].A, BodyCapsules[Capsule].B })
		{
			const FVector End = BodyToGarment.TransformPosition(Bones[Given.Bone].TransformPosition(FVector(Local)));
			constexpr float Near = 15.f;
			float Best = FMath::Square(Near);
			FVector Cloth = FVector::ZeroVector;
			// (the last frame's simulation is over. Asked for as the game thread's own, the engine would make every later frame's cloth tick wait for its simulation)
			for (const TPair<int32, FClothSimulData>& Piece : Garment->GetCurrentClothingData_AnyThread())
			{
				// (its particles in the garment component's space, as End is: Transform takes them to the world, where a turned or lifted character is elsewhere)
				const FVector3f At(Piece.Value.ComponentRelativeTransform.InverseTransformPosition(End));
				for (const FVector3f& Particle : Piece.Value.Positions)
				{
					if (FVector3f::DistSquared(At, Particle) < Best)
					{
						Best = FVector3f::DistSquared(At, Particle);
						Cloth = Piece.Value.ComponentRelativeTransform.TransformPosition(FVector(Particle));
					}
				}
			}
			if (Best < FMath::Square(Near))
			{
				auto OffBody = [&](const FVector& P)
				{
					double Least = TNumericLimits<double>::Max();
					for (const FBodySphere& Sphere : Wearer.Spheres)
					{
						if (Bones.IsValidIndex(Sphere.Bone))
						{
							Least = FMath::Min(Least, FVector::Dist(P, BodyToGarment.TransformPosition(Bones[Sphere.Bone].TransformPosition(FVector(Sphere.Place)))) - Sphere.Radius);
						}
					}
					return Least;
				};
				(Given.bFinger ? bFingerIn : bInside)[Given.Arm] |= OffBody(End) < OffBody(Cloth);
				const float Skin = FMath::Max(BodyCapsules[Capsule].RadiusA, BodyCapsules[Capsule].RadiusB);
				(Given.bFinger ? bFingerTouches : bTouches)[Given.Arm] |= ApartCm > 0.f && Best < FMath::Square(Skin + ApartCm);
			}
		}
	}
	// (one that was inside stays so for a moment while the cloth still touches it: given back at once it would pick up from within what has not slid off it yet. No longer:
	// a hand that hangs beside a hem touches it for as long as it stands there)
	constexpr double HoldS = 0.35;
	const double Now = GetWorld()->GetTimeSeconds();
	for (int32 Arm = 0; Arm < 2; ++Arm)
	{
		Wearer.ArmInsideAt[Arm] = bInside[Arm] ? Now : Wearer.ArmInsideAt[Arm];
		Wearer.FingerInsideAt[Arm] = bFingerIn[Arm] ? Now : Wearer.FingerInsideAt[Arm];
		Wearer.bArmInside[Arm] = bInside[Arm] || (bWasInside[Arm] && bTouches[Arm] && Now - Wearer.ArmInsideAt[Arm] < HoldS);
		Wearer.bFingerInside[Arm] = bFingerIn[Arm] || (bFingerWas[Arm] && bFingerTouches[Arm] && Now - Wearer.FingerInsideAt[Arm] < HoldS);
	}
}

/** What sorting the body's skin by bone took in the last FitClothBody, ms (for the line of FitClothWearer) */
static thread_local double ClothSkinSortMs = 0.0;

void UMwhSecondaryComponent::FitClothBody(FClothWearer& Wearer, const MwhSec::FMeshRead& Read, TConstArrayView<FVector3f> Barely, TConstArrayView<FVector3f> Swinging) const
{
	const double SortStart = FPlatformTime::Seconds();
	Wearer.Spheres.Reset();
	Wearer.Links.Reset();
	const USkinnedMeshComponent* Mesh = Body.Get();
	const FReferenceSkeleton& Skeleton = Mesh->GetSkinnedAsset()->GetRefSkeleton();
	// the bones the body's skin is sorted by: the trunk's (0 to 4, the pelvis up), then per side the thigh and the lower leg; every other bone goes with the one it hangs from,
	// and the arms, the chest's sides and the neck with none
	const TCHAR* const Names[] = { TEXT("pelvis"), TEXT("spine_01"), TEXT("spine_02"), TEXT("spine_03"), TEXT("spine_04"), TEXT("thigh_l"), TEXT("calf_l"), TEXT("thigh_r"), TEXT("calf_r"),
		TEXT("clavicle_l"), TEXT("clavicle_r"), TEXT("neck_01") };
	constexpr int32 Trunk = 5, Sorted = 9;
	int32 BoneOf[UE_ARRAY_COUNT(Names)];
	for (int32 Name = 0; Name < UE_ARRAY_COUNT(Names); ++Name)
	{
		BoneOf[Name] = Read.FindBone(Names[Name]);
		if (BoneOf[Name] == INDEX_NONE)
		{
			return;
		}
	}
	const int32 Feet[2] = { Read.FindBone(TEXT("foot_l")), Read.FindBone(TEXT("foot_r")) };
	TArray<int32> SortOf;
	SortOf.Init(INDEX_NONE, Read.NumBones());
	for (int32 Bone = 0; Bone < Read.NumBones(); ++Bone)
	{
		for (int32 Walk = Bone; Walk != INDEX_NONE && SortOf[Bone] == INDEX_NONE; Walk = Skeleton.GetParentIndex(Walk))
		{
			SortOf[Bone] = MakeArrayView(BoneOf).Find(Walk);
		}
	}
	TArray<FVector3f> Skin[Sorted];
	TArray<TPair<int32, float>, TInlineAllocator<16>> Weights;
	for (int32 Vertex = 0; Vertex < Read.NumVertices(); ++Vertex)
	{
		// (in the reference pose the hands hang beside the hips; one of the fixed bodies has skin of its hands weighted to the pelvis: what an arm's bone has any part in is
		// no hip, however little, nor is what lies further out than any)
		constexpr float MostWide = 30.f;
		const FVector3f Place = Read.Position(Vertex);
		if (FMath::Abs(Place.X) > MostWide)
		{
			continue;
		}
		Read.Weights(Vertex, Weights);
		float Share[Sorted] = {};
		bool bArm = false;
		for (const TPair<int32, float>& W : Weights)
		{
			const int32 Sort = SortOf.IsValidIndex(W.Key) ? SortOf[W.Key] : INDEX_NONE;
			if (Sort != INDEX_NONE && Sort < Sorted)
			{
				Share[Sort] += W.Value;
			}
			bArm |= (Sort == Sorted || Sort == Sorted + 1) && Place.Z < Read.RefPosition(BoneOf[4]).Z - 10.f && W.Value > 0.f;
		}
		if (bArm)
		{
			continue;
		}
		int32 Most = 0;
		for (int32 Sort = 1; Sort < Sorted; ++Sort)
		{
			Most = Share[Sort] > Share[Most] ? Sort : Most;
		}
		if (Share[Most] > 0.25f)
		{
			Skin[Most].Add(Place);
		}
	}
	ClothSkinSortMs = (FPlatformTime::Seconds() - SortStart) * 1000.0;
	auto AddSphere = [&](int32 Sort, const FVector3f& Place, float Radius)
	{
		FBodySphere& Out = Wearer.Spheres.AddDefaulted_GetRef();
		Out.Bone = Mesh->GetBoneIndex(Names[Sort]);
		Out.Place = Read.RefInverse(BoneOf[Sort]).TransformPosition(Place);
		Out.Radius = Radius;
		return Wearer.Spheres.Num() - 1;
	};
	// the least and the most of a set of numbers, their outermost fortieth left out
	auto Extent = [](TArray<float>& Of, float& OutLeast, float& OutMost)
	{
		if (Of.Num() < 8)
		{
			return false;
		}
		Of.Sort();
		const int32 Skip = Of.Num() / 40;
		OutLeast = Of[Skip];
		OutMost = Of.Last(Skip);
		return true;
	};
	constexpr float MostUnder = 4.f;   // (what is worn under the garment stands no further off the skin than this, cm)

	// ---- the trunk: at each level three circles beside each other, as deep as the skin is there: the middle one the belly and the small of the back, the outer two the flanks
	{
		constexpr int32 Levels = 7;
		const bool bFromSkin = CVarDrapeTrunkUnder.GetValueOnAnyThread() != 0;
		const float Low = Read.RefPosition(BoneOf[Trunk]).Z - 6.f, High = Read.RefPosition(BoneOf[4]).Z;
		const float Step = (High - Low) / float(Levels - 1);
		int32 Before[3] = { INDEX_NONE, INDEX_NONE, INDEX_NONE };
		for (int32 Level = 0; Level < Levels; ++Level)
		{
			const float Z = Low + Step * Level;
			TArray<FVector3f> Slab;
			int32 Sort = 0, Count = 0;
			// (from the hip joints up, the hips and the seat are the trunk's too, though the thighs hold their skin)
			for (const int32 T : { 0, 1, 2, 3, 4, Trunk, Trunk + 2 })
			{
				const int32 Had = Slab.Num();
				for (const FVector3f& P : Skin[T])
				{
					if (FMath::Abs(P.Z - Z) < 0.5f * Step)
					{
						Slab.Add(P);
					}
				}
				if (T < Trunk && Slab.Num() - Had > Count)
				{
					Count = Slab.Num() - Had;
					Sort = T;
				}
			}
			TArray<float> Wide;
			for (const FVector3f& P : Slab)
			{
				Wide.Add(P.X);
			}
			float Left, Right;
			if (!Extent(Wide, Left, Right))
			{
				continue;
			}
			// (off the skin, not off the cloth taken in before: that went out along a wide sleeve to the wrist)
			const float SkinLeft = Left, SkinRight = Right;
			for (const FVector3f& P : Wearer.Under)
			{
				if (FMath::Abs(P.Z - Z) < 0.5f * Step && P.X > (bFromSkin ? SkinLeft : Left) - MostUnder && P.X < (bFromSkin ? SkinRight : Right) + MostUnder)
				{
					Slab.Add(P);
					Left = FMath::Min(Left, P.X);
					Right = FMath::Max(Right, P.X);
				}
			}
			const float Middle = 0.5f * (Left + Right), Half = 0.5f * (Right - Left);
			for (int32 Column = 0; Column < 3; ++Column)
			{
				const float Side = float(Column - 1);
				TArray<float> Deep;
				for (const FVector3f& P : Slab)
				{
					const float X = (P.X - Middle) / Half;
					if (Column == 1 ? FMath::Abs(X) < 0.2f : X * Side > 0.2f && X * Side < 0.7f)
					{
						Deep.Add(P.Y);
					}
				}
				float Back, Front;
				int32 Now = INDEX_NONE;
				if (Extent(Deep, Back, Front))
				{
					const float Radius = FMath::Clamp(0.5f * (Front - Back), 1.f, Column == 1 ? 30.f : 0.8f * Half);
					Now = AddSphere(Sort, FVector3f(Column == 1 ? Middle : Middle + Side * (Half - Radius), 0.5f * (Back + Front), Z), Radius);
				}
				if (Now != INDEX_NONE && Before[Column] != INDEX_NONE)
				{
					Wearer.Links.Add(FIntPoint(Before[Column], Now));
				}
				Before[Column] = Now;
			}
		}
	}

	const int32 TrunkSpheres = Wearer.Spheres.Num();
	// (how much thinner a sphere may be made for the cloth that lies in it, below)
	constexpr float MostThinner = 2.f;
	TArray<float> MayThin;
	MayThin.Init(MostThinner, TrunkSpheres);

	// A leg's circle (middle C, in the plane across the bone) moved in until it stands out of the outline of the skin and of what is worn under the garment in no direction of its
	// outer half (Outward: that half's side). In the corners of the box round the skin two small circles stood 2 to 4 cm out of the hip at an angle, and the cloth over them had a
	// knob there, a peg under it in the Walk (UMwhOutfit::Drape, HipRound: how many stations, from the seat down). Tools/garments/patterns/cloth_body.py, inside_skin: the same
	auto InsideOutline = [](TConstArrayView<FVector2f> Outline, FVector2f C, float Radius, float Outward)
	{
		constexpr int32 Ways = 13;
		FVector2f Way[Ways];
		float Reach[Ways];
		TArray<float> Along;
		for (int32 K = 0; K < Ways; ++K)
		{
			const float Angle = FMath::DegreesToRadians(-90.f + 15.f * K);
			Way[K] = FVector2f(Outward * FMath::Cos(Angle), FMath::Sin(Angle));
			Along.Reset();
			for (const FVector2f& P : Outline)
			{
				Along.Add(FVector2f::DotProduct(P, Way[K]));
			}
			Along.Sort();
			Reach[K] = Along.IsEmpty() ? UE_MAX_FLT : Along[Along.Num() - 1 - Along.Num() / 40];
		}
		for (int32 Turn = 0; Turn < 4; ++Turn)
		{
			int32 Worst = 0;
			float Over = -UE_MAX_FLT;
			for (int32 K = 0; K < Ways; ++K)
			{
				const float Out = FVector2f::DotProduct(Way[K], C) + Radius - Reach[K];
				Worst = Out > Over ? K : Worst;
				Over = FMath::Max(Over, Out);
			}
			if (Over <= 0.02f)
			{
				break;
			}
			C -= Way[Worst] * Over;
		}
		return C;
	};

	// ---- the legs: stations along each bone (the thigh's from above its joint: the seat); at each the skin beside it is as wide and as deep as two circles one before the
	// other are (one circle as large as a thigh's depth stood the cloth 4 cm off the hip's side)
	for (int32 Side = 0; Side < 2; ++Side)
	{
		for (int32 Segment = 0; Segment < 2; ++Segment)
		{
			const int32 Sort = Trunk + 2 * Side + Segment;
			const int32 End = Segment == 0 ? BoneOf[Sort + 1] : Feet[Side];
			if (End == INDEX_NONE)
			{
				continue;
			}
			const FVector3f From = Read.RefPosition(BoneOf[Sort]), Axis = Read.RefPosition(End) - From;
			const float Length2 = Axis.SizeSquared();
			if (Length2 < 1.f)
			{
				continue;
			}
			const FVector3f Across = FVector3f::CrossProduct(Axis, FVector3f::YAxisVector).GetSafeNormal();
			const FVector3f Ahead = FVector3f::CrossProduct(Across, Axis).GetSafeNormal();
			int32 Before[2] = { INDEX_NONE, INDEX_NONE };
			for (int32 Station = Segment == 0 ? -1 : 0; Station < 5; ++Station)
			{
				const float At = 0.25f * Station * (Station < 0 ? 0.7f : 1.f);
				constexpr float HalfWindow = 0.125f;
				TArray<float> Wide, Deep;
				TArray<FVector2f> Outline;
				const bool bRound = Segment == 0 && Station + 1 < Wearer.HipRound;
				auto Gather = [&](TConstArrayView<FVector3f> Points, bool bUnder)
				{
					for (const FVector3f& P : Points)
					{
						const FVector3f D = P - From;
						if (FMath::Abs(FVector3f::DotProduct(D, Axis) / Length2 - At) < HalfWindow && (!bUnder || (P.X * From.X > 0.f && (D - Axis * At).SizeSquared() < FMath::Square(18.f))))
						{
							Wide.Add(FVector3f::DotProduct(D, Across));
							Deep.Add(FVector3f::DotProduct(D, Ahead));
							if (bRound)
							{
								Outline.Add(FVector2f(Wide.Last(), Deep.Last()));
							}
						}
					}
				};
				FVector2f Least, Most;
				Gather(Skin[Sort], false);
				if (!Extent(Wide, Least.X, Most.X) || !Extent(Deep, Least.Y, Most.Y))
				{
					Before[0] = Before[1] = INDEX_NONE;
					continue;
				}
				// (trousers under the dress: this leg's)
				Wide.Reset();
				Deep.Reset();
				Gather(Wearer.Under, true);
				FVector2f UnderLeast, UnderMost;
				if (Extent(Wide, UnderLeast.X, UnderMost.X) && Extent(Deep, UnderLeast.Y, UnderMost.Y))
				{
					Least = FVector2f::Max(FVector2f::Min(Least, UnderLeast), Least - FVector2f(MostUnder));
					Most = FVector2f::Min(FVector2f::Max(Most, UnderMost), Most + FVector2f(MostUnder));
				}
				const FVector2f Middle = 0.5f * (Least + Most), Half = 0.5f * (Most - Least);
				// (a bent knee stands out further than a straight one, which is what is measured here)
				const float Radius = FMath::Max(FMath::Min(Half.X, Half.Y), 1.f) * (Segment == 0 && Station == 4 ? 1.18f : 1.f);
				const FVector2f Apart = FVector2f::Max(Half - FVector2f(Radius), FVector2f::ZeroVector);
				// (one where the two all but meet: the lower leg, the knee)
				const bool bOne = Apart.Size() < 0.5f;
				int32 Now[2];
				for (int32 Circle = 0; Circle < 2; ++Circle)
				{
					FVector2f C = Middle + (bOne ? FVector2f::ZeroVector : Circle == 0 ? Apart : -Apart);
					if (bRound)
					{
						C = InsideOutline(Outline, C, Radius, From.X * Across.X < 0.f ? -1.f : 1.f);
					}
					// (the thigh's: half of it at its middle, all of it from there to the knee)
					const float Thicker = Segment == 1 ? Wearer.CalfThickerCm : Wearer.ThighThickerCm * FMath::Clamp(0.5f * (Station - 1), 0.f, 1.f);
					Now[Circle] = bOne && Circle == 1 ? Now[0] : AddSphere(Sort, From + Axis * At + Across * C.X + Ahead * C.Y, Radius + Thicker);
					MayThin.SetNumZeroed(Wearer.Spheres.Num());
					MayThin[Now[Circle]] = Segment == 0 && Station <= 1 ? Wearer.SeatThinnerCm : 0.f;
					if (Before[Circle] != INDEX_NONE)
					{
						Wearer.Links.AddUnique(FIntPoint(Before[Circle], Now[Circle]));
					}
				}
				Before[0] = Now[0];
				Before[1] = Now[1];
			}
		}
	}
	// ---- as round as the skin (Wearer.bSnug): the circles above are as deep as the skin's box, and beside the seat they stood out of it: cloth that lies 1 to 2 cm off the hips
	// lay up to 3.4 cm inside them, and its first free rows were pushed out into a bulge. Each level's circles moved and sized to the skin nearest to them (least squares)
	if (Wearer.bSnug)
	{
		TArray<FVector3f> Middles;
		for (const FBodySphere& Sphere : Wearer.Spheres)
		{
			Middles.Add(Read.RefInverse(Read.FindBone(Mesh->GetBoneName(Sphere.Bone))).Inverse().TransformPosition(Sphere.Place));
		}
		const float TrunkWindow = (Read.RefPosition(BoneOf[4]).Z - Read.RefPosition(BoneOf[Trunk]).Z + 6.f) / 24.f;   // (a quarter of its levels' step)
		int32 Num = 1;
		for (int32 First = 0; First < Middles.Num(); First += Num)
		{
			const bool bTrunk = First < TrunkSpheres;
			int32 Sort = 0;
			while (!bTrunk && Sort < Sorted - 1 && Mesh->GetBoneIndex(Names[Sort]) != Wearer.Spheres[First].Bone)
			{
				++Sort;
			}
			const bool bThigh = Sort == Trunk || Sort == Trunk + 2;
			const FVector3f From = bTrunk ? FVector3f::ZeroVector : Read.RefPosition(BoneOf[Sort]);
			const FVector3f Way = bTrunk ? FVector3f::ZAxisVector : bThigh ? Read.RefPosition(BoneOf[Sort + 1]) - From : FVector3f::ZAxisVector;
			const float Length = FMath::Max(Way.Size(), 1.f), Window = bTrunk ? TrunkWindow : 0.06f * Length;
			const FVector3f Axis = Way / Length;
			const FVector3f U = bTrunk ? FVector3f::XAxisVector : FVector3f::CrossProduct(Axis, FVector3f::YAxisVector).GetSafeNormal();
			const FVector3f V = bTrunk ? FVector3f::YAxisVector : FVector3f::CrossProduct(U, Axis).GetSafeNormal();
			const FVector3f Origin = Middles[First];
			// (the circles of one level: one after another, at one place along the axis)
			Num = 1;
			while (Num < 3 && First + Num < Middles.Num() && (First + Num < TrunkSpheres) == bTrunk && (bTrunk || Wearer.Spheres[First + Num].Bone == Wearer.Spheres[First].Bone)
				&& FMath::Abs(FVector3f::DotProduct(Middles[First + Num] - Origin, Axis)) < 0.01f)
			{
				++Num;
			}
			// (the lower leg and the knee as they are)
			if (!bTrunk && (!bThigh || FVector3f::DotProduct(Origin - From, Axis) > 0.9f * Length))
			{
				continue;
			}
			TArray<FVector2f> Beside;
			for (int32 T = 0; T < Sorted; ++T)
			{
				if (bTrunk ? T <= Trunk || T == Trunk + 2 : T == Sort)
				{
					for (const FVector3f& P : Skin[T])
					{
						if (FMath::Abs(FVector3f::DotProduct(P - Origin, Axis)) < Window)
						{
							Beside.Emplace(FVector3f::DotProduct(P - Origin, U), FVector3f::DotProduct(P - Origin, V));
						}
					}
				}
			}
			if (Beside.Num() < 8)
			{
				continue;
			}
			FVector2f Centre[3];
			float Radius[3];
			for (int32 K = 0; K < Num; ++K)
			{
				const FVector3f D = Middles[First + K] - Origin;
				Centre[K] = FVector2f(FVector3f::DotProduct(D, U), FVector3f::DotProduct(D, V));
				Radius[K] = Wearer.Spheres[First + K].Radius;
			}
			auto Nearest = [&](const FVector2f& P, float& OutOff)
			{
				int32 Best = 0;
				OutOff = TNumericLimits<float>::Max();
				for (int32 K = 0; K < Num; ++K)
				{
					const float Off = FVector2f::Distance(P, Centre[K]) - Radius[K];
					Best = Off < OutOff ? K : Best;
					OutOff = FMath::Min(OutOff, Off);
				}
				return Best;
			};
			constexpr int32 Rounds = 6;
			constexpr float Keep = 0.06f, MostOff = 3.f, MostStep = 1.5f;   // (Keep: how much a circle wants to stay as it is)
			for (int32 Round = 0; Round < Rounds; ++Round)
			{
				FVector3d Row[3][3], Want[3];
				int32 Count[3] = { 0, 0, 0 };
				for (int32 K = 0; K < 3; ++K)
				{
					Row[K][0] = Row[K][1] = Row[K][2] = Want[K] = FVector3d::ZeroVector;
				}
				for (const FVector2f& P : Beside)
				{
					float Off = 0.f;
					const int32 K = Nearest(P, Off);
					const FVector2f Out = (P - Centre[K]).GetSafeNormal();
					const FVector3d A(Out.X, Out.Y, 1.0);
					Row[K][0] += A * A.X;
					Row[K][1] += A * A.Y;
					Row[K][2] += A;
					Want[K] += A * double(FMath::Clamp(Off, -MostOff, MostOff));
					++Count[K];
				}
				for (int32 K = 0; K < Num; ++K)
				{
					if (Count[K] < 4)
					{
						continue;
					}
					const double Each = 1.0 / Count[K];
					const FVector3d A = Row[K][0] * Each + FVector3d(Keep, 0.0, 0.0), B = Row[K][1] * Each + FVector3d(0.0, Keep, 0.0), C = Row[K][2] * Each + FVector3d(0.0, 0.0, Keep);
					const FVector3d W = Want[K] * Each;
					const double Whole = A | (B ^ C);
					if (FMath::Abs(Whole) > 1.e-9)
					{
						const FVector3f Step(FVector3d(W | (B ^ C), A | (W ^ C), A | (B ^ W)) / Whole);
						Centre[K] += FVector2f(FMath::Clamp(Step.X, -MostStep, MostStep), FMath::Clamp(Step.Y, -MostStep, MostStep));
						Radius[K] = FMath::Max(Radius[K] + FMath::Clamp(Step.Z, -MostStep, MostStep), 1.f);
					}
				}
			}
			// (what is worn under it stands off the skin)
			TArray<float> Stands[3];
			for (const FVector3f& P : Wearer.Under)
			{
				const FVector3f D = P - Origin;
				if (FMath::Abs(FVector3f::DotProduct(D, Axis)) < Window && (bTrunk || P.X * From.X > 0.f))
				{
					float Off = 0.f;
					const int32 K = Nearest(FVector2f(FVector3f::DotProduct(D, U), FVector3f::DotProduct(D, V)), Off);
					if (Off < MostUnder)
					{
						Stands[K].Add(Off);
					}
				}
			}
			for (int32 K = 0; K < Num; ++K)
			{
				float Least = 0.f, Most = 0.f;
				if (Extent(Stands[K], Least, Most))
				{
					Radius[K] += FMath::Clamp(Most, 0.f, MostUnder);
				}
				FBodySphere& Sphere = Wearer.Spheres[First + K];
				Sphere.Place = Read.RefInverse(Read.FindBone(Mesh->GetBoneName(Sphere.Bone))).TransformPosition(Origin + U * Centre[K].X + V * Centre[K].Y);
				Sphere.Radius = Radius[K];
			}
		}
	}

	// ---- the trunk thinner where the cloth that may hardly move lies nearer than its thickness (it is held off the skin by its backstop). Not the legs: a skirt's upper rows
	// lie on the hips, and a thigh made thinner there came through the cloth further down. Trousers ask for it (SeatThinnerCm): the circle round the thigh's upper quarter stands
	// out of the skin beside the seat, and pushed their first free rows out into a shelf
	TArray<float> Thinner;
	Thinner.Init(0.f, Wearer.Spheres.Num());
	TArray<FVector3f> Places;
	for (const FBodySphere& Sphere : Wearer.Spheres)
	{
		Places.Add(Read.RefInverse(Read.FindBone(Mesh->GetBoneName(Sphere.Bone))).Inverse().TransformPosition(Sphere.Place));
	}
	for (const FIntPoint& Link : Wearer.Links)
	{
		if (MayThin[Link.X] <= 0.f && MayThin[Link.Y] <= 0.f)
		{
			continue;
		}
		const FVector3f A = Places[Link.X], AB = Places[Link.Y] - A;
		const float Length2 = FMath::Max(AB.SizeSquared(), 1.e-4f), RadiusA = Wearer.Spheres[Link.X].Radius, RadiusB = Wearer.Spheres[Link.Y].Radius;
		for (const FVector3f& P : Barely)
		{
			const float T = FMath::Clamp(FVector3f::DotProduct(P - A, AB) / Length2, 0.f, 1.f);
			const float In = FMath::Lerp(RadiusA, RadiusB, T) + ClothThickness + 0.1f - FVector3f::Dist(P, A + AB * T);
			Thinner[Link.X] = T < 1.f ? FMath::Max(Thinner[Link.X], FMath::Min(In, MayThin[Link.X])) : Thinner[Link.X];
			Thinner[Link.Y] = T > 0.f ? FMath::Max(Thinner[Link.Y], FMath::Min(In, MayThin[Link.Y])) : Thinner[Link.Y];
		}
	}
	for (int32 Sphere = 0; Sphere < Wearer.Spheres.Num(); ++Sphere)
	{
		Wearer.Spheres[Sphere].Radius = FMath::Max(Wearer.Spheres[Sphere].Radius - Thinner[Sphere], 1.f);
	}

	// ---- what the swinging cloth can never reach left out: every capsule costs a test for every particle, eight times a frame
	constexpr float Far = 14.f;
	Wearer.Links.RemoveAll([&](const FIntPoint& Link)
		{
			const FVector3f A = Places[Link.X], AB = Places[Link.Y] - A;
			const float Length2 = FMath::Max(AB.SizeSquared(), 1.e-4f), RadiusA = Wearer.Spheres[Link.X].Radius, RadiusB = Wearer.Spheres[Link.Y].Radius;
			for (const FVector3f& P : Swinging)
			{
				const float T = FMath::Clamp(FVector3f::DotProduct(P - A, AB) / Length2, 0.f, 1.f);
				if (FVector3f::DistSquared(P, A + AB * T) < FMath::Square(FMath::Lerp(RadiusA, RadiusB, T) + Far))
				{
					return false;
				}
			}
			return true;
		});
	// (a sphere no capsule has is a collider of its own to the solver)
	TArray<int32> Kept;
	Kept.Init(INDEX_NONE, Wearer.Spheres.Num());
	TArray<FBodySphere> Spheres;
	for (FIntPoint& Link : Wearer.Links)
	{
		for (int32* End : { &Link.X, &Link.Y })
		{
			int32& New = Kept[*End];
			New = New == INDEX_NONE ? Spheres.Add(Wearer.Spheres[*End]) : New;
			*End = New;
		}
	}
	Wearer.Spheres = MoveTemp(Spheres);
}

void UMwhSecondaryComponent::FitClothArms(FClothWearer& Wearer, const MwhSec::FMeshRead& Read, TConstArrayView<FVector3f> Free) const
{
	const USkinnedMeshComponent* Mesh = Body.Get();
	const FReferenceSkeleton& Skeleton = Mesh->GetSkinnedAsset()->GetRefSkeleton();
	const int32 FirstLink = Wearer.Links.Num(), FirstSphere = Wearer.Spheres.Num();
	TArray<FVector3f> Places;
	// (from the elbow down the skin is drawn inside the sleeve: a station there is a circle round the skin's widest, kept as it is. The mean width, made thinner for the cloth at
	// rest, was up to 1.5 cm inside the skin at the elbow and the forearm, which are far from round: the arm came through the sleeve wherever the cloth lay on it)
	const bool bSkinThick = CVarDrapeSleeves.GetValueOnAnyThread() >= 2;
	const float SkinOver = FMath::Clamp(CVarDrapeSleeveOver.GetValueOnAnyThread(), -1.5f, 3.f);
	TArray<bool> Kept;
	for (const TCHAR* const Side : { TEXT("_l"), TEXT("_r") })
	{
		const int32 Joints[3] = { Read.FindBone(FName(FString(TEXT("upperarm")) + Side)), Read.FindBone(FName(FString(TEXT("lowerarm")) + Side)), Read.FindBone(FName(FString(TEXT("hand")) + Side)) };
		if (Joints[0] == INDEX_NONE || Joints[1] == INDEX_NONE || Joints[2] == INDEX_NONE)
		{
			continue;
		}
		// the skin of the upper arm and of the forearm (every helper joint goes with the one it hangs from)
		TArray<int32> SortOf;
		SortOf.Init(INDEX_NONE, Read.NumBones());
		for (int32 Bone = 0; Bone < Read.NumBones(); ++Bone)
		{
			for (int32 Walk = Bone; Walk != INDEX_NONE && SortOf[Bone] == INDEX_NONE; Walk = Skeleton.GetParentIndex(Walk))
			{
				SortOf[Bone] = MakeArrayView(Joints).Find(Walk);
			}
		}
		TArray<FVector3f> Skin;
		TArray<TPair<int32, float>, TInlineAllocator<16>> Weights;
		for (int32 Vertex = 0; Vertex < Read.NumVertices(); ++Vertex)
		{
			Read.Weights(Vertex, Weights);
			float Arm = 0.f;
			for (const TPair<int32, float>& W : Weights)
			{
				Arm += SortOf.IsValidIndex(W.Key) && SortOf[W.Key] != INDEX_NONE ? W.Value : 0.f;
			}
			if (Arm > 0.6f)
			{
				Skin.Add(Read.Position(Vertex));
			}
		}
		int32 Before = INDEX_NONE;
		for (int32 Station = 0; Station < 6; ++Station)
		{
			// (three on each: a third down the upper arm, two thirds, the elbow; the same down to the wrist)
			const int32 Segment = Station / 3;
			const FVector3f From = Read.RefPosition(Joints[Segment]), Axis = Read.RefPosition(Joints[Segment + 1]) - From;
			const float At = Station % 3 == 0 ? 0.32f : Station % 3 == 1 ? 0.66f : 1.f, Length2 = Axis.SizeSquared();
			if (Length2 < 1.f)
			{
				break;
			}
			const FVector3f Across = FVector3f::CrossProduct(Axis, FVector3f::YAxisVector).GetSafeNormal(), Ahead = FVector3f::CrossProduct(Across, Axis).GetSafeNormal();
			TArray<float> Wide, Deep;
			for (const FVector3f& P : Skin)
			{
				const FVector3f D = P - From;
				if (FMath::Abs(FVector3f::DotProduct(D, Axis) / Length2 - At) < 0.08f)
				{
					Wide.Add(FVector3f::DotProduct(D, Across));
					Deep.Add(FVector3f::DotProduct(D, Ahead));
				}
			}
			if (Wide.Num() < 8)
			{
				Before = INDEX_NONE;
				continue;
			}
			Wide.Sort();
			Deep.Sort();
			const int32 Skip = Wide.Num() / 40;
			const float X0 = Wide[Skip], X1 = Wide.Last(Skip), Y0 = Deep[Skip], Y1 = Deep.Last(Skip);
			const FVector3f Place = From + Axis * At + Across * (0.5f * (X0 + X1)) + Ahead * (0.5f * (Y0 + Y1));
			FBodySphere& Out = Wearer.Spheres.AddDefaulted_GetRef();
			Out.Bone = Mesh->GetBoneIndex(Skeleton.GetBoneName(Joints[Segment]));
			Out.Place = Read.RefInverse(Joints[Segment]).TransformPosition(Place);
			const bool bKept = bSkinThick && Station >= 2;
			Out.Radius = FMath::Max(bKept ? 0.5f * FMath::Max(X1 - X0, Y1 - Y0) + SkinOver : 0.25f * (X1 - X0 + Y1 - Y0), 1.f);
			Places.SetNum(Wearer.Spheres.Num());
			Places.Last() = Place;
			Kept.SetNumZeroed(Wearer.Spheres.Num());
			Kept.Last() = bKept;
			if (Before != INDEX_NONE)
			{
				Wearer.Links.Add(FIntPoint(Before, Wearer.Spheres.Num() - 1));
			}
			Before = Wearer.Spheres.Num() - 1;
		}
		// (the hand, wrist to knuckles)
		const float HandCm = FMath::Clamp(CVarDrapeHand.GetValueOnAnyThread(), 0.f, 5.f);
		const int32 Knuckle = Read.FindBone(FName(FString(TEXT("middle_01")) + Side));
		if (HandCm > 0.f && Knuckle != INDEX_NONE && Before != INDEX_NONE)
		{
			const FVector3f Place = Read.RefPosition(Knuckle);
			FBodySphere& Out = Wearer.Spheres.AddDefaulted_GetRef();
			Out.Bone = Mesh->GetBoneIndex(Skeleton.GetBoneName(Joints[2]));
			Out.Place = Read.RefInverse(Joints[2]).TransformPosition(Place);
			Out.Radius = HandCm;
			Places.SetNum(Wearer.Spheres.Num());
			Places.Last() = Place;
			Kept.SetNumZeroed(Wearer.Spheres.Num());
			Kept.Last() = true;
			Wearer.Links.Add(FIntPoint(Before, Wearer.Spheres.Num() - 1));
		}
	}
	// (at rest nothing pushes the sleeve: it was laid on the skin itself, which is flatter in places than a circle)
	constexpr float MostThinner = 1.f;
	TArray<float> Thinner;
	Thinner.Init(0.f, Wearer.Spheres.Num());
	for (int32 Link = FirstLink; Link < Wearer.Links.Num(); ++Link)
	{
		const FIntPoint& Ends = Wearer.Links[Link];
		const FVector3f A = Places[Ends.X], AB = Places[Ends.Y] - A;
		const float Length2 = FMath::Max(AB.SizeSquared(), 1.e-4f), RadiusA = Wearer.Spheres[Ends.X].Radius, RadiusB = Wearer.Spheres[Ends.Y].Radius;
		for (const FVector3f& P : Free)
		{
			const float T = FVector3f::DotProduct(P - A, AB) / Length2;
			if (T >= 0.f && T <= 1.f)
			{
				const float In = FMath::Min(FMath::Lerp(RadiusA, RadiusB, T) + ClothThickness + 0.1f - FVector3f::Dist(P, A + AB * T), MostThinner);
				Thinner[Ends.X] = FMath::Max(Thinner[Ends.X], In);
				Thinner[Ends.Y] = FMath::Max(Thinner[Ends.Y], In);
			}
		}
	}
	for (int32 Sphere = 0; Sphere < Wearer.Spheres.Num(); ++Sphere)
	{
		Wearer.Spheres[Sphere].Radius = FMath::Max(Wearer.Spheres[Sphere].Radius - (Kept.IsValidIndex(Sphere) && Kept[Sphere] ? 0.f : Thinner[Sphere]), 1.f);
	}
	FString Radii;
	for (int32 Sphere = FirstSphere; Sphere < Wearer.Spheres.Num(); ++Sphere)
	{
		Radii += FString::Printf(TEXT(" %.2f%s"), Wearer.Spheres[Sphere].Radius, Kept.IsValidIndex(Sphere) && Kept[Sphere] ? TEXT("*") : *FString::Printf(TEXT("(-%.2f)"), Thinner[Sphere]));
	}
	UE_LOGF(LogMwhSecondary, Display, "MWHSEC sleeves: the arms' stations, radius cm (*: as thick as the skin is wide; in brackets: made thinner for the cloth at rest):%ls", *Radii);
}

void UMwhSecondaryComponent::FitClothFeet(FClothWearer& Wearer, const MwhSec::FMeshRead& Read, TConstArrayView<FVector3f> Swinging) const
{
	const USkinnedMeshComponent* Mesh = Body.Get();
	const FReferenceSkeleton& Skeleton = Mesh->GetSkinnedAsset()->GetRefSkeleton();
	FString Line;
	for (const TCHAR* const Side : { TEXT("_l"), TEXT("_r") })
	{
		const int32 Foot = Read.FindBone(FName(FString(TEXT("foot")) + Side)), Ball = Read.FindBone(FName(FString(TEXT("ball")) + Side));
		if (Foot == INDEX_NONE || Ball == INDEX_NONE)
		{
			continue;
		}
		const FVector3f Ankle = Read.RefPosition(Foot);
		// (cloth that ends well over the ankle, a blouse's or a short skirt's, reaches no round below: the body's vertices are not read for it)
		if (!Swinging.ContainsByPredicate([&Ankle](const FVector3f& P) { return P.Z < Ankle.Z + 25.f; }))
		{
			continue;
		}
		FVector3f Ahead = Read.RefPosition(Ball) - Ankle;
		Ahead.Z = 0.f;
		if (!Ahead.Normalize())
		{
			continue;
		}
		const FVector3f Across = FVector3f::CrossProduct(FVector3f::ZAxisVector, Ahead);
		// the foot's skin: what its bone and those that hang from it hold
		TArray<bool> OfFoot;
		OfFoot.Init(false, Read.NumBones());
		for (int32 Bone = 0; Bone < Read.NumBones(); ++Bone)
		{
			for (int32 Walk = Bone; Walk != INDEX_NONE && !OfFoot[Bone]; Walk = Skeleton.GetParentIndex(Walk))
			{
				OfFoot[Bone] = Walk == Foot;
			}
		}
		TArray<FVector3f> Skin;
		TArray<TPair<int32, float>, TInlineAllocator<16>> Weights;
		FBox3f Box(ForceInit);
		for (int32 Vertex = 0; Vertex < Read.NumVertices(); ++Vertex)
		{
			Read.Weights(Vertex, Weights);
			float Share = 0.f;
			for (const TPair<int32, float>& W : Weights)
			{
				Share += OfFoot.IsValidIndex(W.Key) && OfFoot[W.Key] ? W.Value : 0.f;
			}
			if (Share > 0.5f)
			{
				const FVector3f D = Read.Position(Vertex) - Ankle;
				Skin.Add(FVector3f(D | Ahead, D | Across, D.Z));
				Box += Skin.Last();
			}
		}
		if (Skin.Num() < 24 || Box.GetSize().X < 8.f)
		{
			continue;
		}
		// (a shoe on it: what is worn under the garment there, no further out than the legs' rule)
		const int32 NumSkin = Skin.Num();
		constexpr float MostUnder = 4.f;
		const FBox3f Near = Box.ExpandBy(MostUnder);
		for (const FVector3f& P : Wearer.Under)
		{
			const FVector3f D = P - Ankle;
			if (const FVector3f Q(D | Ahead, D | Across, D.Z); Near.IsInside(Q) && Q.Z < Box.Max.Z - 2.f)
			{
				Skin.Add(Q);
			}
		}
		// a round in a part of the foot's length (0 the heel's end, 1 the toes'): as wide as the foot there or as high, whichever is more of a round; its top at the foot's top
		// (bTop: the ball, the toes; they are flat, and the cloth comes from above) or its middle at the skin's (the ankle), its back at the heel's (bBack)
		struct FRound
		{
			FVector3f Place = FVector3f::ZeroVector;
			float Radius = 0.f;
		};
		auto Round = [&](float From, float To, float LowZ, float HighZ, bool bTop, bool bBack, FRound& Out)
		{
			FBox3f In(ForceInit);
			for (const FVector3f& Q : Skin)
			{
				if (const float At = (Q.X - Box.Min.X) / Box.GetSize().X; At >= From && At <= To && Q.Z >= LowZ && Q.Z <= HighZ)
				{
					In += Q;
				}
			}
			if (!In.IsValid)
			{
				return false;
			}
			const FVector3f Half = In.GetExtent();
			Out.Radius = FMath::Clamp(bTop ? FMath::Max(Half.Z, 0.7f * Half.Y) : bBack ? FMath::Min(Half.Y, Half.X) : Half.Y, 1.f, 6.f);
			const FVector3f Middle = In.GetCenter();
			const FVector3f At(bBack ? In.Min.X + Out.Radius : bTop && To >= 1.f ? In.Max.X - Out.Radius : Middle.X, Middle.Y, bTop ? In.Max.Z - Out.Radius : bBack ? In.Min.Z + Out.Radius : Middle.Z);
			Out.Place = Ankle + Ahead * At.X + Across * At.Y + FVector3f::ZAxisVector * At.Z;
			return true;
		};
		// the ankle, the heel, the ball, the toes
		FRound Rounds[4];
		const float High = Box.Max.Z + 10.f, Low = Box.Min.Z - 10.f;
		if (!Round(0.f, 1.f, -3.f, 1.5f, false, false, Rounds[0]) ||!Round(0.f, 0.22f, Low, -2.f, false, true, Rounds[1]) || !Round(0.6f, 0.78f, Low, High, true, false, Rounds[2])
			|| !Round(0.88f, 1.f, Low, High, true, false, Rounds[3]))
		{
			continue;
		}
		// (what the swinging cloth can never reach is left out, as of the legs: FitClothBody)
		constexpr float Far = 14.f;
		static const int32 Ends[3][2] = { { 0, 1 }, { 0, 2 }, { 2, 3 } };
		bool bReached = false;
		for (int32 Link = 0; Link < 3 && !bReached; ++Link)
		{
			const FVector3f A = Rounds[Ends[Link][0]].Place, AB = Rounds[Ends[Link][1]].Place - A;
			const float Length2 = FMath::Max(AB.SizeSquared(), 1.e-4f);
			for (const FVector3f& P : Swinging)
			{
				const float T = FMath::Clamp(FVector3f::DotProduct(P - A, AB) / Length2, 0.f, 1.f);
				if (FVector3f::DistSquared(P, A + AB * T) < FMath::Square(FMath::Lerp(Rounds[Ends[Link][0]].Radius, Rounds[Ends[Link][1]].Radius, T) + Far))
				{
					bReached = true;
					break;
				}
			}
		}
		if (!bReached)
		{
			continue;
		}
		// (at rest nothing pushes the hem: a round is as much thinner as the cloth at rest lies inside it, by a centimetre at most)
		constexpr float MostThinner = 1.f;
		for (FRound& R : Rounds)
		{
			float In = 0.f;
			for (const FVector3f& P : Swinging)
			{
				In = FMath::Max(In, R.Radius + ClothThickness + 0.1f - FVector3f::Dist(P, R.Place));
			}
			R.Radius = FMath::Max(R.Radius - FMath::Min(In, MostThinner), 1.f);
		}
		const int32 First = Wearer.Spheres.Num();
		for (const FRound& R : Rounds)
		{
			FBodySphere& Out = Wearer.Spheres.AddDefaulted_GetRef();
			Out.Bone = Mesh->GetBoneIndex(Skeleton.GetBoneName(Foot));
			Out.Place = Read.RefInverse(Foot).TransformPosition(R.Place);
			Out.Radius = R.Radius;
			Line += FString::Printf(TEXT(" %.2f"), R.Radius);
		}
		for (int32 Link = 0; Link < 3; ++Link)
		{
			Wearer.Links.Add(FIntPoint(First + Ends[Link][0], First + Ends[Link][1]));
		}
		// (for the drawn cloth: all of the foot and of the shoe on it, by parts of the length of both)
		FBox3f Whole(ForceInit);
		float ShoeTop = 1.f;   // (a bare foot: up to a little over the ankle's bone)
		for (int32 Q = 0; Q < Skin.Num(); ++Q)
		{
			Whole += Skin[Q];
			ShoeTop = Q == NumSkin ? Skin[Q].Z : Q > NumSkin ? FMath::Max(ShoeTop, Skin[Q].Z) : ShoeTop;
		}
		// (the hundredth lowest and highest of a part: no single vertex makes a round)
		auto Part = [&Skin, &Whole](float From, float To, float HighZ, FVector3f& OutLow, FVector3f& OutHigh)
		{
			TArray<float> Along[3];
			for (const FVector3f& Q : Skin)
			{
				if (const float At = (Q.X - Whole.Min.X) / Whole.GetSize().X; At >= From && At <= To && Q.Z <= HighZ)
				{
					Along[0].Add(Q.X);
					Along[1].Add(Q.Y);
					Along[2].Add(Q.Z);
				}
			}
			if (Along[0].Num() < 8)
			{
				return false;
			}
			for (int32 Axis = 0; Axis < 3; ++Axis)
			{
				Along[Axis].Sort();
				const int32 Out = Along[Axis].Num() / 100;
				OutLow[Axis] = Along[Axis][Out];
				OutHigh[Axis] = Along[Axis][Along[Axis].Num() - 1 - Out];
			}
			return true;
		};
		constexpr float LeastCm = 1.5f, MostCm = 6.f, OverCm = 0.6f, All = TNumericLimits<float>::Max();   // (OverCm: the cloth between two particles sags into a round)
		FVector3f HeelLow, HeelHigh, MidLow, MidHigh, BallLow, BallHigh, TipLow, TipHigh;
		if (!Part(0.f, 0.2f, ShoeTop, HeelLow, HeelHigh) || !Part(0.3f, 0.5f, ShoeTop, MidLow, MidHigh) || !Part(0.62f, 0.76f, All, BallLow, BallHigh) || !Part(0.9f, 1.f, All, TipLow, TipHigh))
		{
			continue;
		}
		const float HeelR = FMath::Clamp(0.5f * (HeelHigh.Y - HeelLow.Y), LeastCm, MostCm), HeelY = 0.5f * (HeelLow.Y + HeelHigh.Y);
		const float MidR = FMath::Clamp(FMath::Min(0.5f * (MidHigh.Y - MidLow.Y), 0.5f * (MidHigh.Z - MidLow.Z) + 0.3f), LeastCm, MostCm);
		auto Flat = [](const FVector3f& Lowest, const FVector3f& Highest)
		{
			const float Half = FMath::Max(0.5f * (Highest.Y - Lowest.Y), 1.2f);
			return FMath::Clamp(FMath::Max(0.5f * (Highest.Z - Lowest.Z), 0.45f * Half), 1.2f, Half);
		};
		const float BallR = Flat(BallLow, BallHigh), TipR = Flat(TipLow, TipHigh), BallX = 0.5f * (BallLow.X + BallHigh.X);
		// (and the ankle's of the solver's own four: over a low shoe's edge the instep and the ankle are bare)
		const FVector3f AnkleAt = Rounds[0].Place - Ankle;
		const FVector4f Held[8] = { FVector4f(HeelLow.X + HeelR, HeelY, HeelLow.Z + HeelR, HeelR), FVector4f(HeelLow.X + HeelR, HeelY, FMath::Max(HeelHigh.Z - 0.5f * HeelR, HeelLow.Z + HeelR), HeelR),
			FVector4f(0.5f * (MidLow.X + MidHigh.X), 0.5f * (MidLow.Y + MidHigh.Y), MidHigh.Z - MidR, MidR),
			FVector4f(BallX, BallLow.Y + BallR, BallHigh.Z - BallR, BallR), FVector4f(BallX, BallHigh.Y - BallR, BallHigh.Z - BallR, BallR),
			FVector4f(TipHigh.X - TipR, TipLow.Y + TipR, TipHigh.Z - TipR, TipR), FVector4f(TipHigh.X - TipR, TipHigh.Y - TipR, TipHigh.Z - TipR, TipR),
			FVector4f(AnkleAt | Ahead, AnkleAt | Across, AnkleAt.Z, Rounds[0].Radius) };
		// (from the ball on they ride the toes' bone)
		static const int32 HeldEnds[10][3] = { { 0, 1, 0 }, { 1, 2, 0 }, { 0, 2, 0 }, { 7, 2, 0 }, { 2, 3, 0 }, { 2, 4, 0 }, { 3, 5, 1 }, { 4, 6, 1 }, { 5, 6, 1 }, { 3, 4, 1 } };
		for (const auto& Of : HeldEnds)
		{
			const int32 Bone = Of[2] != 0 ? Ball : Foot;
			for (int32 End = 0; End < 2; ++End)
			{
				const FVector4f& H = Held[Of[End]];
				FBodySphere& Out = Wearer.FootRounds.AddDefaulted_GetRef();
				Out.Bone = Mesh->GetBoneIndex(Skeleton.GetBoneName(Bone));
				Out.Place = Read.RefInverse(Bone).TransformPosition(Ankle + Ahead * H.X + Across * H.Y + FVector3f::ZAxisVector * H.Z);
				Out.Radius = H.W + OverCm;
			}
		}
	}
	if (!Line.IsEmpty())
	{
		UE_LOGF(LogMwhSecondary, Display, "MWHSEC feet: per foot the ankle's, the heel's, the ball's and the toes' round, radius cm:%ls", *Line);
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
	const USkeletalMeshComponent* Garment = Wearer.Mesh.Get();
	Wearer.bDirty = false;
	Wearer.FittedFor = CapsuleVersion;
	FClothSearch Found;
	if (FindClothColliders(Wearer, Garment ? Garment->GetSkeletalMeshAsset() : nullptr, {}, BodyCapsules, Shared.Get(), Found))
	{
		TakeClothSearch(Wearer, Found);
	}
}

void UMwhSecondaryComponent::TakeClothSearch(FClothWearer& Wearer, const FClothSearch& Found)
{
	const double Start = FPlatformTime::Seconds();
	if (Wearer.bDrapes)
	{
		GiveClothBodies(Wearer);
	}
	LastClothColliders = Found.Given.IsEmpty() ? FString(TEXT(" none")) : Found.Given;
	const double GivenMs = (FPlatformTime::Seconds() - Start) * 1000.0;
	UE_LOGF(LogMwhSecondary, Display, "MWHSEC cloth of %ls meets the body: %d particles; %d capsules of the trunk and limbs, sleeves %d; %.2f ms (read %.2f, body %.2f with its skin sorted %.2f, feet %.2f, arms %.2f, named %.2f, given %.2f); colliders (cm smaller):%ls",
		*Wearer.Mesh->GetName(), Found.Particles, Wearer.Links.Num(), Wearer.bSleeves ? 1 : 0, Found.ReadMs + Found.BodyMs + Found.FeetMs + Found.ArmsMs + Found.NamedMs + GivenMs, Found.ReadMs, Found.BodyMs,
		Found.SkinMs, Found.FeetMs, Found.ArmsMs, Found.NamedMs, GivenMs, *LastClothColliders);
}

bool UMwhSecondaryComponent::FindClothColliders(FClothWearer& Wearer, const USkeletalMesh* GarmentMesh, TConstArrayView<const FClothPhysicalMeshData*> Cloths,
	TConstArrayView<FMwhSecBodyCapsule> Capsules, const FShared* Flesh, FClothSearch& Found) const
{
	const double Start = FPlatformTime::Seconds();
	Wearer.Colliders.Init(FClothCollider(), Capsules.Num());
	Wearer.Spheres.Reset();
	Wearer.Links.Reset();
	Wearer.FootRounds.Reset();
	Wearer.bFingerInside[0] = Wearer.bFingerInside[1] = false;
	Wearer.bOnBones = false;
	Wearer.OuterSpheres.Reset();
	Wearer.OuterLinks.Reset();
	USkinnedMeshComponent* Mesh = Body.Get();
	MwhSec::FMeshRead Read;
	FString Error;
	if (!GarmentMesh || !Mesh || !Read.Init(*Mesh, Error))
	{
		return false;
	}
	// The garment's cloth at rest: every clothing asset's simulation mesh (its first LOD), in the garment's reference pose,
	// which is the body's
	TArray<FVector3f> Particles, Barely, Swinging;
	int32 OnArms = 0;
	Wearer.bSleeves = false;
	const TArray<UClothingAssetBase*>& ClothAssets = GarmentMesh->GetMeshClothingAssets();
	for (int32 AssetIndex = 0; AssetIndex < ClothAssets.Num(); ++AssetIndex)
	{
		const UClothingAssetCommon* Asset = Cast<UClothingAssetCommon>(ClothAssets[AssetIndex]);
		if (Asset && !Asset->LodData.IsEmpty())
		{
			// (one on its way: as it is to be)
			const FClothPhysicalMeshData& Physical = Cloths.IsValidIndex(AssetIndex) && Cloths[AssetIndex] ? *Cloths[AssetIndex] : Asset->LodData[0].PhysicalMeshData;
			Particles.Append(Physical.Vertices);
			if (const FPointWeightMap* Limits = Wearer.bDrapes ? Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance) : nullptr)
			{
				constexpr float Barest = 0.05f, Most = 5.f;
				TArray<bool> ArmBone;
				for (const FName& Name : Asset->UsedBoneNames)
				{
					const FString Text = Name.ToString();
					ArmBone.Add(Text.StartsWith(TEXT("upperarm")) || Text.StartsWith(TEXT("lowerarm")));
				}
				for (int32 Particle = 0; Particle < Physical.Vertices.Num() && Particle < Limits->Values.Num(); ++Particle)
				{
					if (Limits->Values[Particle] > Barest)
					{
						(Limits->Values[Particle] < Most ? Barely : Swinging).Add(Physical.Vertices[Particle]);
						if (Limits->Values[Particle] >= Most && Physical.BoneData.IsValidIndex(Particle))
						{
							const FClothVertBoneData& Bones = Physical.BoneData[Particle];
							float Arm = 0.f;
							for (int32 K = 0; K < Bones.NumInfluences; ++K)
							{
								Arm += ArmBone.IsValidIndex(Bones.BoneIndices[K]) && ArmBone[Bones.BoneIndices[K]] ? Bones.BoneWeights[K] : 0.f;
							}
							OnArms += Arm > 0.5f ? 1 : 0;
						}
					}
				}
			}
		}
	}
	if (Particles.IsEmpty())
	{
		return false;
	}
	double Marks[4] = { FPlatformTime::Seconds() };
	Marks[1] = Marks[2] = Marks[3] = Marks[0];
	if (Wearer.bDrapes)
	{
		FitClothBody(Wearer, Read, Barely, Swinging);
		Marks[1] = FPlatformTime::Seconds();
		// (cycle 8: the legs' colliders end at the ankle)
		if (CVarDrapeFeet.GetValueOnAnyThread() != 0)
		{
			FitClothFeet(Wearer, Read, Swinging);
		}
		Marks[2] = FPlatformTime::Seconds();
		// (a skirt has none; a sleeve has a hundred)
		Wearer.bSleeves = OnArms > 24 && ClothHasSleeves();
		if (Wearer.bSleeves)
		{
			Barely.Append(Swinging);
			FitClothArms(Wearer, Read, Barely);
		}
		Marks[3] = FPlatformTime::Seconds();
	}
	// (the arms and hands that swing past a skirt push it, whatever moves them)
	auto IsArm = [&Wearer](FName Name)
	{
		const FString Text = Name.ToString();
		return Wearer.bDrapes && ((Text.StartsWith(TEXT("forearm_")) && !Wearer.bSleeves) || Text.StartsWith(TEXT("palm_")) || Text.StartsWith(TEXT("middle_")));
	};
	// No particle at rest is to lie within the cloth's thickness and the clearance of a collider (at rest nothing pushes the
	// fitted garment). A collider that only follows its bones is made as much thinner as that needs; one left thinner than a
	// centimetre is not given. A ball that goes with a soft region's tissue is made one that touches the same foremost point
	// from under it, as little under it and as large as that allows: smaller balls reach nearer to the cloth where the body
	// curves away from a large one, and a ball only pushes the cloth once the tissue swings out further than that depth.
	// (hanging cloth begins under the bust, where a heavy breast rests a little lower than it was measured: 8 mm more)
	const float Keep = FMath::Max(ClothThickness, 0.f) + FMath::Max(ClothClearance, 0.f) + (Wearer.bDrapes ? 0.8f : 0.f);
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
	FString& Given = Found.Given;
	for (int32 Index = 0; Index < Capsules.Num(); ++Index)
	{
		const FMwhSecBodyCapsule& Capsule = Capsules[Index];
		// (hanging cloth has the trunk from FitClothBody: of the named colliders it takes the arms, the hands and the balls of the soft regions)
		const bool bArm = IsArm(Capsule.Name);
		const bool bTaken = Wearer.bDrapes ? bArm || IsClothHandCollider(Capsule.Name) || (Flesh && Flesh->Flesh.FindRegion(Capsule.Name) != INDEX_NONE) : IsClothCollider(Capsule.Name);
		const int32 Bone = bTaken ? Read.FindBone(Capsule.Bone) : INDEX_NONE;
		if (Bone == INDEX_NONE)
		{
			continue;
		}
		const FMatrix44f ToRest = Read.RefInverse(Bone).Inverse();
		const FVector3f A = ToRest.TransformPosition(Capsule.A), B = ToRest.TransformPosition(Capsule.B);
		FClothCollider& Out = Wearer.Colliders[Index];
		// (what every frame's feed asks of it, found once: its bone in the body, the soft region of its name, whether it is a hand's)
		Out.Bone = Mesh->GetBoneIndex(Capsule.Bone);
		Out.Region = Flesh ? Flesh->Flesh.FindRegion(Capsule.Name) : INDEX_NONE;
		Out.bHand = IsClothHandCollider(Capsule.Name) && !bArm;
		Out.Arm = !bArm ? INDEX_NONE : Capsule.Name.ToString().EndsWith(TEXT("_l")) ? 0 : 1;
		Out.bFinger = bArm && Capsule.Name.ToString().StartsWith(TEXT("middle_"));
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
		// (a finger is under a centimetre thick to begin with)
		if (FMath::Min(Capsule.RadiusA, Capsule.RadiusB) - Shrink >= (bArm ? FMath::Clamp(CVarDrapeThinnestArm.GetValueOnAnyThread(), 0.1f, 1.f) : 1.f))
		{
			Out.bGiven = true;
			Out.RadiusA = Capsule.RadiusA - Shrink;
			Out.RadiusB = Capsule.RadiusB - Shrink;
			Given += FString::Printf(TEXT(" %s(-%.1f)"), *Capsule.Name.ToString(), Shrink);
		}
	}
	Found.Particles = Particles.Num();
	Found.ReadMs = (Marks[0] - Start) * 1000.0;
	Found.BodyMs = (Marks[1] - Marks[0]) * 1000.0;
	Found.SkinMs = Wearer.bDrapes ? ClothSkinSortMs : 0.0;
	Found.FeetMs = (Marks[2] - Marks[1]) * 1000.0;
	Found.ArmsMs = (Marks[3] - Marks[2]) * 1000.0;
	Found.NamedMs = (FPlatformTime::Seconds() - Marks[3]) * 1000.0;
	return true;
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
		const int32 Bone = Given.bGiven && (bHands || !Given.bHand) && (!bSoftOnly || Wearer.bDrapes || Given.bHand || Given.Region != INDEX_NONE) ? Given.Bone : INDEX_NONE;
		if (!Bones.IsValidIndex(Bone) || (Given.Arm != INDEX_NONE && (Wearer.bArmInside[Given.Arm] || (Given.bFinger && Wearer.bFingerInside[Given.Arm]))))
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
	const int32 First = Out.Spheres.Num();
	for (const FBodySphere& Sphere : Wearer.Spheres)
	{
		const FTransform Bone = Bones.IsValidIndex(Sphere.Bone) ? Bones[Sphere.Bone] : FTransform::Identity;
		Out.Spheres.Emplace(Sphere.Radius, BodyToGarment.TransformPosition(Bone.TransformPosition(FVector(Sphere.Place))), INDEX_NONE);
		if (OutSoft)
		{
			OutSoft->Add(false);
		}
	}
	for (const FIntPoint& Link : Wearer.Links)
	{
		Out.SphereConnections.Emplace(First + Link.X, First + Link.Y);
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
		Wearer.Outer.Reset();
		if (bGive && !Garment->GetClothingSimulationInstances().IsEmpty())
		{
			// (not while it is hidden: a drag of the body makes new colliders at every step, and what is worn is put away until the body is committed)
			if ((Wearer.bDirty || Wearer.FittedFor != CapsuleVersion) && Garment->IsVisible())
			{
				FitClothWearer(Wearer);
			}
			if (Wearer.bDrapes)
			{
				FindArmsInside(Wearer);
			}
			PlaceClothColliders(Wearer, DeltaTime, Data, nullptr);
			if (Wearer.bOnBones)
			{
				// (the named colliders come first, then Wearer.Spheres and Links: of these what is not on a bone of its own: GiveClothBodies)
				const int32 FirstSphere = Data.Spheres.Num() - Wearer.Spheres.Num(), FirstLink = Data.SphereConnections.Num() - Wearer.Links.Num();
				Wearer.Outer.Spheres.Append(Data.Spheres.GetData(), FirstSphere);
				Wearer.Outer.SphereConnections.Append(Data.SphereConnections.GetData(), FirstLink);
				for (const int32 Sphere : Wearer.OuterSpheres)
				{
					Wearer.Outer.Spheres.Add(Data.Spheres[FirstSphere + Sphere]);
				}
				for (const FIntPoint& Link : Wearer.OuterLinks)
				{
					Wearer.Outer.SphereConnections.Emplace(FirstSphere + Link.X, FirstSphere + Link.Y);
				}
			}
		}
		const FClothCollisionData& ToGive = Wearer.bOnBones ? Wearer.Outer : Data;
		for (FClothingSimulationInstance& Instance : Garment->GetClothingSimulationInstances())
		{
			if (Instance.GetClothingSimulation())
			{
				Instance.ClearExternalCollisions();
				if (!ToGive.IsEmpty())
				{
					Instance.AddExternalCollisions(ToGive);
				}
			}
		}
	}
}

void UMwhSecondaryComponent::ProbeSkin(TConstArrayView<FVector3f> Points, float MaxRange, TArray<float>& OutSigned, TArray<FName>& OutBones, TArray<float>* OutAside)
{
	if (OutAside)
	{
		OutAside->Init(0.f, Points.Num());
	}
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
	// (in bind space, where the morph targets act: the split field's vertex takes a displacement by its own rest normal; then skinned with its vertex)
	ProbeBinding->Evaluate(LastBindDisplacements, Offsets);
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
		const FVector3f R = Read.Position(Vertex) + (Offsets.IsValidIndex(Vertex) ? Offsets[Vertex] : FVector3f::ZeroVector), N = Read.Normal(Vertex);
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
		Place[Vertex] = P;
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
			if (OutAside)
			{
				(*OutAside)[Index] = FMath::Sqrt(FMath::Max(FVector3f::DistSquared(Points[Index], Place[Nearest]) - FMath::Square(OutSigned[Index]), 0.f));
			}
		}
	}
}
