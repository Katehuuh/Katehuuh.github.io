// Secondary motion of the live MetaHuman (AMwhLiveFace), beyond the Creator: the MwhSecondary plugin's soft tissue on the body
// (its size read from the body's shape), its limb fix in the body's animation (MwhAnimInstance.cpp), the body's colliders given
// to the simulated grooms (the MwhHairSim plugin), and the worn garment's Chaos cloth fitted to the body and meeting its tissue.
// Docs/SM_INTEGRATION.md; the plugin's own design and tests: the MwhSecondary lab's Docs/SECONDARY_MOTION.md.

#include "ClothConfig.h"
#include "ClothPhysicalMeshData.h"
#include "ClothingAsset.h"
#include "PointWeightMap.h"
#include "ClothingSimulationInstance.h"
#include "ClothingSimulationInterface.h"
#include "ClothingSystemRuntimeTypes.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Crc.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhAnimInstance.h"
#include "MwhAnimTypes.h"
#include "MwhBodyAppearance.h"
#include "MwhBodyTypes.h"
#include "GroomComponent.h"
#include "MwhHairSimAsset.h"
#include "MwhHairSimComponent.h"
#include "MwhLiveFace.h"
#include "MwhOutfitFit.h"
#include "MwhPage.h"
#include "MwhSecFleshAsset.h"
#include "MwhSecondaryComponent.h"
#include "MwhWardrobeTypes.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhSecondaryLive, Log, All);

namespace
{
	TAutoConsoleVariable<int32> CVarLimbFix(TEXT("mwh.Body.LimbFix"), 1,
		TEXT("1: the body's arms and hands are kept out of its trunk after RigLogic (MwhSecondary's limb fix); 0: the pose as animated."));
	TAutoConsoleVariable<int32> CVarLimbGarment(TEXT("mwh.Body.LimbGarment"), 1,
		TEXT("1: with a garment worn, the limb fix keeps the forearms and the hands out of the garment (its standoff from the trunk's skin and the sleeve's from the arm; the upper arm as bare); 0: out of the skin only (the earlier rule)."));
	TAutoConsoleVariable<int32> CVarHairCapsules(TEXT("mwh.Hair.BodyCapsules"), 1,
		TEXT("1: the simulated grooms meet the body's colliders (arms, trunk, shoulders, breasts), fitted to the body at hand; 0: the face's physics asset only."));
	TAutoConsoleVariable<int32> CVarGarmentGrowth(TEXT("mwh.Hair.GarmentGrowth"), 1,
		TEXT("1: where the worn garment covers a body collider, the hair meets it grown by how far the garment stands off it (the hair lies on the garment)."));
	TAutoConsoleVariable<float> CVarHairRunWind(TEXT("mwh.Hair.RunWind"), 300.f,
		TEXT("While the Run clip plays (it plays in place: its own wind is missing) the simulated hair feels this wind from the front, in cm/s (a jog is about 300; 0: none)"));
	TAutoConsoleVariable<int32> CVarTraceMotion(TEXT("mwh.Trace.Motion"), 0,
		TEXT("A test line (UE_RUN MWH_MOTION_TRACE) every N frames (0: none): the clip's time, the pelvis's height, the soft regions' displacement (the deepest handle: length/up, cm) and what moves the tissue."));
	TAutoConsoleVariable<int32> CVarTraceHair(TEXT("mwh.Trace.Hair"), 0,
		TEXT("A test line (UE_RUN MWH_HAIR_PEN) every N frames (0: none) for each simulated groom: how many of its guide points lie inside the body's skin as drawn, by the body's bone there."));
	TAutoConsoleVariable<float> CVarHopKeyRate(TEXT("mwh.Hop.KeyRate"), 30.f,
		TEXT("The hop (mwh.hop) is keyed at this rate with a straight line between keys, as a clip is (30 as the preview's body clips; 0: the curve itself at every frame)."));
	TAutoConsoleVariable<int32> CVarHopThroughLive(TEXT("mwh.Hop.ThroughLive"), 0,
		TEXT("1: the hop's keys go to the body as a live driver's samples (AMwhLiveFace::PushLiveBodyPose: the pelvis, one sample a key at mwh.Hop.KeyRate), a test of that input"));
	TAutoConsoleVariable<int32> CVarHopKeyHold(TEXT("mwh.Hop.KeyHold"), 0,
		TEXT("1: the hop's keys are held until the next one arrives instead of joined by a line (a test of a live driver: a tracker's poses at its own rate, as they come)"));
	TAutoConsoleVariable<FString> CVarHairExtraColliders(TEXT("mwh.Hair.ExtraColliders"), TEXT(""),
		TEXT("Body colliders the hair meets besides its list (names, wildcards, ';' between them; a test: e.g. hips;thigh_*;glute*)."));
	TAutoConsoleVariable<float> CVarHairCapsuleGrow(TEXT("mwh.Hair.CapsuleGrow"), 0.f,
		TEXT("Added to the radius of every collider the hair meets, in cm (the fitted capsules lie up to 1 to 2 cm inside the skin; a test)."));
	// (1 again for the first release, with mwh.HairSim.SkinKeepsOut 0 and mwh.HairSim.NearestPerStep 0: cycle 4's hair, bit for bit. Cycle 5's 2, 1, 1 cut the hair in
	// the skin of heavy bodies but threw long hair's strands up and out over the shoulders of the others, at idle and in the walk: Docs/CYCLE5.md, Release 1)
	TAutoConsoleVariable<int32> CVarHairSkin(TEXT("mwh.Hair.SkinSpheres"), 1,
		TEXT("Besides its capsules the hair meets the trunk's skin itself, as spheres whose surface is the skin on the back, shoulders and chest (a hair groomed on another body comes out of this one's skin). "
			"2: each sphere follows the skin as the skin is posed, by its skin point's own bones (cycle 5's default). "
			"1: each rides the one bone that moves its skin point most (where the skin blends bones, at the base of the neck or the shoulders, its surface then leaves the skin by up to 0.7 cm). 0: none."));
	TAutoConsoleVariable<float> CVarHairSkinRadius(TEXT("mwh.Hair.SkinRadius"), 8.f, TEXT("The radius of those spheres, in cm (their centres lie this far under the skin; the larger, the smoother the surface they make: at 3.5 cm apart a radius of 8 dips 0.2 cm between two)."));
	TAutoConsoleVariable<float> CVarHairSkinSpacing(TEXT("mwh.Hair.SkinSpacing"), 3.5f, TEXT("How far apart the spheres' skin points are at least, in cm (the flesh asset's proxy has 3.5)."));
	TAutoConsoleVariable<float> CVarHairSkinMargin(TEXT("mwh.Hair.SkinMargin"), 0.6f, TEXT("The spheres' surface stands this far out of the skin, in cm (a strand has a thickness, and the skin as drawn moves by the correctives and the tissue, which the spheres do not follow)."));
	TAutoConsoleVariable<FString> CVarHairSkinBones(TEXT("mwh.Hair.SkinBones"), TEXT("spine_02;spine_03;spine_04;spine_05;clavicle_*"),
		TEXT("The bones whose skin the hair meets as spheres (names, wildcards, ';' between them)."));
	TAutoConsoleVariable<FString> CVarHairSkipColliders(TEXT("mwh.Hair.SkipColliders"), TEXT(""),
		TEXT("Body colliders the hair does not meet (names, wildcards, ';' between them; a test: e.g. shoulderjoint_* for the hair as without the shoulder joints)."));
	TAutoConsoleVariable<int32> CVarHairFace(TEXT("mwh.Hair.FaceSpheres"), 1,
		TEXT("1 (default): the scalp hair meets the face's skin as it animates: spheres on the cheeks, nose, lips, jaw, chin and brows (the skin the face's own joints move, which the physics asset's "
			"head body does not follow), each skinned like its vertex; clear of the hair's roots. No sphere stands out of the skin (a sphere is made smaller where the skin curves away faster), so hair resting on the face stays where it rests; each hair node keeps the rest distance it has, as the binding fits the hair to this head, when the hair starts (Docs/CYCLE3.md, Fix pass). 0: off (the head's physics body only, as Epic's)."));
	TAutoConsoleVariable<FString> CVarHairFaceSkipBones(TEXT("mwh.Hair.FaceSkipBones"), TEXT("head;neck_*;spine_*;clavicle_*;*Neck*;*Hair*"),
		TEXT("No face sphere on skin these bones carry most of (names, wildcards, ';' between them): the skull, the scalp's own joints and the neck, which the physics asset's bodies already are."));
	TAutoConsoleVariable<int32> CVarTraceHairSwing(TEXT("mwh.Trace.HairSwing"), 0,
		TEXT("A test line (UE_RUN MWH_HAIR_SWING) every N frames (0: none): how far the scalp hair's guides are from their kinematic pose and how fast that changes, above and below the ears, and its tips."));
	TAutoConsoleVariable<int32> CVarTraceHairFace(TEXT("mwh.Trace.HairFace"), 0,
		TEXT("A test line (UE_RUN MWH_HAIR_FACE) every N frames (0: none): how many of the scalp hair's guide points lie inside the face's skin as its joints pose it (nearest vertex, along its normal)."));
	TAutoConsoleVariable<int32> CVarTraceSolvers(TEXT("mwh.Trace.Solvers"), 0,
		TEXT("A test of the solvers' output: a line (UE_RUN MWH_SOLVERS) every N frames (0: none) with a checksum of what each solver gave the frame before (every simulated groom's guide points, the soft "
			"tissue's morph weights, the worn garment's cloth), then, after a bar, what each took (ms). While it is on, a recording that starts a clip (mwh.record <name> <seconds> <every> <clip>, the "
			"clip already playing) restarts the solvers from rest (the limb fix without its memory, the hair from its groomed shape and in the clip's own wind, the tissue on the skin, the cloth on "
			"its skinned pose) and counts the frames from there: two runs of one script with a fixed time step give the same lines."));
	TAutoConsoleVariable<FString> CVarTraceSolversFile(TEXT("mwh.Trace.SolversFile"), TEXT(""),
		TEXT("mwh.Trace.Solvers: a file under Saved/MwhP2 the traced frames' numbers themselves are appended to (Tools/sm/solver_diff.py compares two such files; empty: none)."));

	TAutoConsoleVariable<int32> CVarClothShape(TEXT("mwh.Cloth.Shape"), 1,
		TEXT("1: a worn garment's cloth is held closer to its skinned pose than the limits it was built with (the max distances scaled and capped, "
			"smaller still at the hem, an animation drive towards the skinned pose): it folds less in a run. 0: as built. Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarClothMaxDistanceScale(TEXT("mwh.Cloth.MaxDistanceScale"), 0.45f, TEXT("The built max distances times this (mwh.Cloth.Shape)"));
	TAutoConsoleVariable<float> CVarClothMaxDistanceCap(TEXT("mwh.Cloth.MaxDistanceCap"), 2.f, TEXT("... and at most this, in cm, away from the hem (0.4 at the garment's lowest edge, rising to this over 8 cm)"));
	TAutoConsoleVariable<float> CVarClothAnimDrive(TEXT("mwh.Cloth.AnimDrive"), 0.25f, TEXT("The cloth's animation drive stiffness towards the skinned pose (0..1; 0: none)"));
	TAutoConsoleVariable<int32> CVarClothSkinnedArmsUp(TEXT("mwh.Cloth.SkinnedArmsUp"), 1,
		TEXT("1: the worn garment's cloth blends to its skinned result as the upper arms rise to the side or overhead (the underarm panels break up in the "
			"simulation with the arms raised), and back as they come down. 0: the cloth all the way"));
	TAutoConsoleVariable<float> CVarClothArmsUpFrom(TEXT("mwh.Cloth.ArmsUpFrom"), 105.f, TEXT("The upper arm's angle from straight down (degrees; 90 is horizontal) where the cloth starts to give way to the skinned garment"));
	TAutoConsoleVariable<float> CVarClothArmsUpTo(TEXT("mwh.Cloth.ArmsUpTo"), 130.f, TEXT("... and where the garment is the skinned one"));
	TAutoConsoleVariable<float> CVarClothArmsForwardFrom(TEXT("mwh.Cloth.ArmsForwardFrom"), 0.55f,
		TEXT("The share of an upper arm that points to the front (or the back) of the character from which the cloth is kept for it (the skinned garment opens at the side with an arm raised to the front)"));
	TAutoConsoleVariable<float> CVarClothArmsForwardTo(TEXT("mwh.Cloth.ArmsForwardTo"), 0.85f, TEXT("... and where it is kept whole"));
	TAutoConsoleVariable<int32> CVarClothTrace(TEXT("mwh.Cloth.Trace"), 0, TEXT("1: a line every 0.2 s with the blend's weight and the arms' angles (UE_RUN MWH_CLOTH_BLEND)"));
	TAutoConsoleVariable<float> CVarTissueHold(TEXT("mwh.Outfit.TissueHold"), 0.5f,
		TEXT("A worn legacy garment holds the flesh under it: the soft regions it covers (a top: the breasts and the belly; a bottom: the belly and the glutes; a set: all) move this much of "
			"their own softness (1: as bare). The tissue's morph moves the body's skin only, and with a heavy body in a run the belly stood out of the cloth by centimetres, at the "
			"waistband of the Jeans, as skin between the band and the trousers (Docs/CONTENT_ROUND.md, garments round 2). 0.5 and under hold it in; a larger pose margin did not"));

	/** The body's colliders the hair meets (MwhSecondary's Config/MetaHumanBody.json names; the lab's list, and the shoulder joints) */
	const TCHAR* const HairColliders[] = { TEXT("upperarm_*"), TEXT("forearm_*"), TEXT("palm_*"), TEXT("waist"), TEXT("ribs"), TEXT("chest"),
		TEXT("chest_top"), TEXT("shoulders"), TEXT("shoulder_*"), TEXT("shoulderjoint_*"), TEXT("breast_*") };

	/** The face's physics asset bodies the fitted colliders stand in for: the archetype's shoulders and upper chest */
	const TCHAR* const HairReplacedBones[] = { TEXT("clavicle_l"), TEXT("clavicle_r"), TEXT("spine_04"), TEXT("spine_05") };

	/** The palm's middle stops this far from the skin, less the reach's press (cm; the lab's palm capsule) */
	constexpr float ReachPalmRadius = 2.f;

	// ---- Settled numbers (each was a console variable while it was tuned: Docs/SM_INTEGRATION.md, Docs/UX_ROUND.md, Docs/CONTENT_ROUND.md, Docs/CYCLE3.md)

	/** Seconds the run's wind takes to come on and to go (mwh.Hair.RunWind) */
	constexpr float HairRunWindRamp = 0.6f;
	/**
	 * The face spheres (mwh.Hair.FaceSpheres), in cm. Radius: their centres lie this far under the skin, less the margin. Spacing: how far apart their skin
	 * points are at least (at a radius of 3, 3 cm apart dips 0.4 cm between two). Margin: their surface stands this far out of the skin (the dips between
	 * spheres, a strand's thickness, the face's correctives). RootClearance: none on skin this near one of the scalp hair's roots (the hairline, the
	 * sideburns: the hair keeps its groomed place there). RestDepth: how deep inside one a hair node may rest: each node keeps its own rest distance to
	 * the face sphere nearest to it (not to the head's other bodies), so the groom's shape at rest is kept and only a face that moves into the hair pushes it.
	 */
	constexpr float HairFaceRadius = 3.f;
	constexpr float HairFaceSpacing = 3.f;
	constexpr float HairFaceMargin = 0.4f;
	constexpr float HairFaceRootClearance = 1.5f;
	constexpr float HairFaceRestDepth = 3.f;
	/** The shaped cloth (mwh.Cloth.Shape): the most a particle leaves its skinned place at the garment's lowest edge (cm; the cap rises to
	 *  mwh.Cloth.MaxDistanceCap over ClothHemBand cm above it), the animation drive's damping (0..1) and the cloth's damping coefficient (the engine's default 0.01) */
	constexpr float ClothHemCap = 0.4f;
	constexpr float ClothHemBand = 8.f;
	constexpr float ClothAnimDamping = 0.15f;
	constexpr float ClothDamping = 0.03f;
	/**
	 * The upper arm's angle from straight down (degrees) where the worn garment's hidden-face cull starts to open, and where the body's skin is not
	 * culled at all: the skin the map culled under a sleeve or the side of a bodice would otherwise show the page behind it when the armhole opens
	 * (Docs/CONTENT_ROUND.md, fix7)
	 */
	constexpr float HiddenArmsFrom = 60.f;
	constexpr float HiddenArmsTo = 100.f;

	/** Counts the changes of the console variables the hair's colliders are made from (most are texts: they are read when one changed, not every frame) */
	uint32 GHairColliderCVarSerial = 1;

	/** A console variable's list of names (wildcards, ';' between them), read once for the many names tested against it */
	struct FNameList
	{
		TArray<FString> Patterns;

		explicit FNameList(const FString& List)
		{
			List.ParseIntoArray(Patterns, TEXT(";"));
			for (FString& Pattern : Patterns)
			{
				Pattern.TrimStartAndEndInline();
			}
		}
		bool Has(const FString& Text) const
		{
			return Patterns.ContainsByPredicate([&Text](const FString& Pattern) { return Text.MatchesWildcard(Pattern, ESearchCase::IgnoreCase); });
		}
	};

	/** Which of the body's colliders the hair meets: its list, less mwh.Hair.SkipColliders, with mwh.Hair.ExtraColliders */
	struct FHairColliderNames
	{
		FNameList Skipped{ CVarHairSkipColliders.GetValueOnGameThread() };
		FNameList Extra{ CVarHairExtraColliders.GetValueOnGameThread() };

		bool Has(FName Name) const
		{
			const FString Text = Name.ToString();
			if (Skipped.Has(Text))
			{
				return false;
			}
			for (const TCHAR* Pattern : HairColliders)
			{
				if (Text.MatchesWildcard(Pattern, ESearchCase::IgnoreCase))
				{
					return true;
				}
			}
			return Extra.Has(Text);
		}
	};

	/** Whether the skin of a bone is one the hair meets as spheres (mwh.Hair.SkinBones): each bone asked once */
	struct FHairSkinBones
	{
		FNameList List{ CVarHairSkinBones.GetValueOnGameThread() };
		TMap<FName, bool> Known;

		bool Has(FName Bone)
		{
			if (const bool* Found = Known.Find(Bone))
			{
				return *Found;
			}
			return Known.Add(Bone, List.Has(Bone.ToString()));
		}
	};

	float Smooth(float X)
	{
		X = FMath::Clamp(X, 0.f, 1.f);
		return X * X * (3.f - 2.f * X);
	}

	/** The Low value of a weighted-value property of a cloth config (FChaosClothWeightedValue), found by name: the config class is the
	 *  engine's Chaos cloth plugin's, set here without linking it */
	void SetConfigLow(UObject* Config, const TCHAR* Property, float Value)
	{
		const FStructProperty* Struct = FindFProperty<FStructProperty>(Config->GetClass(), Property);
		const FFloatProperty* Low = Struct ? FindFProperty<FFloatProperty>(Struct->Struct, TEXT("Low")) : nullptr;
		if (Low)
		{
			*Low->ContainerPtrToValuePtr<float>(Struct->ContainerPtrToValuePtr<void>(Config)) = Value;
		}
	}


	void SetConfigFloat(UObject* Config, const TCHAR* Property, float Value)
	{
		if (const FFloatProperty* Float = FindFProperty<FFloatProperty>(Config->GetClass(), Property))
		{
			*Float->ContainerPtrToValuePtr<float>(Config) = Value;
		}
	}

	/** A bone's place in the reference pose the component skins with (its override where it has one) */
	FMatrix44f RefMatrix(const USkinnedMeshComponent& Component, int32 Bone)
	{
		const FSkelMeshRefPoseOverride* Override = Component.GetRefPoseOverride().Get();
		const TArray<FMatrix44f>& Asset = Component.GetSkinnedAsset()->GetRefBasesInvMatrix();
		const FMatrix44f& Inverse = Override && Override->RefBasesInvMatrix.IsValidIndex(Bone) ? Override->RefBasesInvMatrix[Bone] : Asset[Bone];
		return Inverse.Inverse();
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// The body

void AMwhLiveFace::AttachSecondary()
{
	if (!Secondary || !BodyComponent)
	{
		return;
	}
	if (!FleshAsset)
	{
		UE_LOGF(LogMwhSecondaryLive, Warning, "MWH secondary motion off: no flesh asset at %ls (MwhSecBuild)", *FleshAssetPath.ToString());
		return;
	}
	Secondary->SetBody(BodyComponent, FleshAsset);
	// The tissue's component ticks after this actor, whose tick waits for the body's evaluation and may so end as late as the component's own
	// group: without an order the two ran either way round from frame to frame, and what this actor sets for a frame's solve (the clip's rate,
	// the hands' contacts) reached that solve or the next
	Secondary->AddTickPrerequisiteActor(this);
	bHairCapsulesDirty = true;
	UE_LOGF(LogMwhSecondaryLive, Display, "UE_RUN MWH_SEC_BODY %ls", *FleshAsset->Describe());
}

void AMwhLiveFace::OnBodyRestChanged(bool bCommitted)
{
	if (!Secondary)
	{
		return;
	}
	// (cheap and never felt as motion: on every step of a drag; the morph basis' normals on a commit)
	Secondary->RefreshRestShape();
	if (bCommitted)
	{
		Secondary->RebuildBasis();
		// the hair meets the committed body (given once the colliders are fitted again, on the component's next tick)
		bHairCapsulesDirty = true;
	}
}

void AMwhLiveFace::NoteBodyPoseSet(bool bCloth)
{
	if (Secondary)
	{
		Secondary->NotePoseSet();
	}
	if (bCloth && OutfitComponent && OutfitComponent->GetSkeletalMeshAsset())
	{
		OutfitComponent->ForceClothNextUpdateTeleportAndReset();
	}
}

void AMwhLiveFace::PushLiveBodyPose(const TArray<FName>& Bones, const TArray<FTransform>& Local, double SampleTime, bool bPoseJumped)
{
	if (Bones.IsEmpty() || Bones.Num() != Local.Num())
	{
		LivePose.Reset();
		LiveSamples.Reset();
		LiveBones.Reset();
		return;
	}
	const double Now = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	// (a pose that jumped, the first sample, or another set of bones: shown at once; a jump the driver names, the tissue takes at rest (a start the
	// driver blends in from the clip is no jump))
	const bool bContinues = !bPoseJumped && LiveBones == Bones && !LiveSamples.IsEmpty() && SampleTime > LiveSamples.Last().Time;
	if (!bContinues)
	{
		LiveSamples.Reset();
		LiveBones = Bones;
		LiveClockOffset = Now - SampleTime;
		LiveInterval = 0.0;
		if (bPoseJumped)
		{
			NoteBodyPoseSet(/*bCloth*/ true);
		}
	}
	else
	{
		// (the two clocks are followed slowly: a sample that arrives a frame late is still played at its own time)
		LiveClockOffset += 0.05 * ((Now - SampleTime) - LiveClockOffset);
		const double Interval = SampleTime - LiveSamples.Last().Time;
		LiveInterval = LiveInterval > 0.0 ? LiveInterval + 0.2 * (Interval - LiveInterval) : Interval;
	}
	LiveSamples.Add({ SampleTime, Local });
	if (LiveSamples.Num() > 4)
	{
		LiveSamples.RemoveAt(0);
	}
	LiveBracket = INDEX_NONE;
}
void AMwhLiveFace::FillSecondaryPlayback(FMwhPlayback& Playback)
{
	if (bSolverTraceLimbReset)
	{
		// (mwh.Trace.Solvers: this playback starts the clip: the limb fix forgets with it, and the other solvers restart once the body shows it)
		bSolverTraceLimbReset = false;
		Playback.bResetLimbFix = true;
		SolverTraceCountdown = 2;
	}
	// a hop (a test of vertical body motion), whether or not the secondary motion runs
	HopLiftNow = 0.f;
	if (HopStart >= 0.0 && GetWorld())
	{
		const double Elapsed = GetWorld()->GetTimeSeconds() - HopStart;
		const double Rate = CVarHopKeyRate.GetValueOnGameThread();
		if (Rate > 0.0)
		{
			// (the keys of a clip: straight lines between them, so the velocity is a staircase and the acceleration has the clip's spikes)
			const double Key = FMath::FloorToDouble(Elapsed * Rate);
			HopLiftNow = CVarHopKeyHold.GetValueOnGameThread() != 0 ? EvaluateHop(Key / Rate)
				: FMath::Lerp(EvaluateHop(Key / Rate), EvaluateHop((Key + 1.0) / Rate), float(Elapsed * Rate - Key));
		}
		else
		{
			HopLiftNow = EvaluateHop(Elapsed);
		}
	}
	Playback.Lift = HopLiftNow;
	Playback.LiftBone = HopBone;
	// the hop as a live driver's samples (a test of PushLiveBodyPose): one sample a key, as a tracker sends them, held by nothing here
	if (CVarHopThroughLive.GetValueOnGameThread() != 0 && HopStart >= 0.0 && GetWorld() && BodyComponent)
	{
		const double Rate = FMath::Max(double(CVarHopKeyRate.GetValueOnGameThread()), 1.0);
		const double Elapsed = GetWorld()->GetTimeSeconds() - HopStart;
		const int64 Key = FMath::FloorToInt64(Elapsed * Rate);
		const FName BoneName = HopBone == 0 ? FName(TEXT("root")) : FName(TEXT("pelvis"));
		const int32 Bone = BodyComponent->GetBoneIndex(BoneName);
		Playback.Lift = 0.f;
		if (Elapsed > 3.0)
		{
			if (HopLiveKey >= 0)
			{
				PushLiveBodyPose({}, {}, 0.0, false);
				HopLiveKey = -1;
			}
		}
		else if (Key != HopLiveKey && BodyRefPose.IsValidIndex(Bone))
		{
			FTransform Local = BodyRefPose[Bone];
			Local.AddToTranslation(FVector(0.0, 0.0, EvaluateHop(Key / Rate)));
			PushLiveBodyPose({ BoneName }, { Local }, Key / Rate, HopLiveKey < 0);
			HopLiveKey = Key;
		}
	}
	// a live driver's pose: on its own clock a sample and a quarter behind, between the two samples around that time
	if (!LiveSamples.IsEmpty() && GetWorld())
	{
		const double Play = GetWorld()->GetTimeSeconds() - LiveClockOffset - 1.25 * LiveInterval;
		int32 First = 0;
		while (First + 2 < LiveSamples.Num() && LiveSamples[First + 1].Time <= Play)
		{
			++First;
		}
		const FLiveSample& A = LiveSamples[First];
		const FLiveSample& B = LiveSamples[FMath::Min(First + 1, LiveSamples.Num() - 1)];
		if (First != LiveBracket || !LivePose)
		{
			TSharedPtr<FMwhLivePose, ESPMode::ThreadSafe> Pair = MakeShared<FMwhLivePose, ESPMode::ThreadSafe>();
			Pair->Bones = LiveBones;
			Pair->From = A.Local;
			Pair->To = B.Local;
			LivePose = Pair;
			LiveBracket = First;
		}
		Playback.LivePose = LivePose;
		Playback.LivePoseAlpha = B.Time > A.Time ? float(FMath::Clamp((Play - A.Time) / (B.Time - A.Time), 0.0, 1.0)) : 1.f;
		// (the webcam's pose over the clip by how far it has come in or gone; any other driver has the bones whole)
		Playback.LivePoseWeight = bMocapDriving || LiveWeight > 0.f ? LiveWeight : 1.f;
	}
	if (!Secondary || !Secondary->IsActive())
	{
		return;
	}
	if (CVarLimbFix.GetValueOnGameThread() != 0)
	{
		UpdateLimbGarment();
		Playback.LimbFix = Secondary->GetLimbFixData();
	}
	// a reaching hand: its palm goes to the skinned place of a handle (not to where the tissue is: the hand does not chase it)
	if (!Reaches[0].bActive && !Reaches[1].bActive)
	{
		// (no frame without a reach asks for the solver: that waits for a solve under way)
		return;
	}
	const FMwhSecFleshSim& Flesh = Secondary->GetFlesh();
	for (int32 Side = 0; Side < 2; ++Side)
	{
		const FMwhReach& Reach = Reaches[Side];
		if (!Reach.bActive || !Flesh.GetTargets().IsValidIndex(Reach.Handle) || !Flesh.GetNormals().IsValidIndex(Reach.Handle))
		{
			continue;
		}
		const float End = Reach.In + Reach.Hold + Reach.Out;
		const float Alpha = Reach.Time < Reach.In ? Smooth(Reach.Time / Reach.In) : Reach.Time < Reach.In + Reach.Hold ? 1.f : Smooth((End - Reach.Time) / Reach.Out);
		const FVector Target(Flesh.GetTargets()[Reach.Handle]);
		const FVector Normal(Flesh.GetNormals()[Reach.Handle]);
		Playback.ReachGoal[Side] = Target + Normal * (ReachPalmRadius - Reach.Press * Alpha * Alpha);
		Playback.ReachAlpha[Side] = Alpha;
		Playback.ReachNormal[Side] = Normal;
	}
}

void AMwhLiveFace::StartReach(int32 Side, FName Region, float Press, float In, float Hold, float Out)
{
	if (Side < 0 || Side > 1)
	{
		return;
	}
	FMwhReach& Reach = Reaches[Side];
	Reach = FMwhReach();
	if (!Secondary || !Secondary->IsActive() || !FleshAsset)
	{
		MwhPage::Line(TEXT("UE_RUN MWH_SEC_REACH none (no secondary motion on the body)"));
		return;
	}
	// The region's deepest handle on this body: where its tissue is softest (the lab's choice: on a heavy body the line from
	// the shoulder to a belly's apex lies inside the chest)
	const FMwhSecFleshSim& Flesh = Secondary->GetFlesh();
	const TConstArrayView<float> Depths = Flesh.GetDepths();
	const TConstArrayView<FVector3f> Places = Flesh.GetTargets();
	float Deepest = -1.f;
	for (const FMwhSecFleshRegion& R : FleshAsset->Regions)
	{
		if (R.Name != Region)
		{
			continue;
		}
		for (int32 Handle = R.FirstHandle; Handle < R.FirstHandle + R.NumHandles && Handle < Depths.Num(); ++Handle)
		{
			// (the character faces +Y)
			const float Score = Depths[Handle] + 0.001f * (Places.IsValidIndex(Handle) ? Places[Handle].Y : 0.f);
			if (Reach.Handle == INDEX_NONE || Score > Deepest)
			{
				Deepest = Score;
				Reach.Handle = Handle;
			}
		}
	}
	Reach.Press = Press;
	Reach.In = FMath::Max(In, 0.01f);
	Reach.Hold = FMath::Max(Hold, 0.f);
	Reach.Out = FMath::Max(Out, 0.01f);
	Reach.bActive = Reach.Handle != INDEX_NONE;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEC_REACH side=%d region=%s handle=%d press=%.1f in=%.2f hold=%.2f out=%.2f"), Side, *Region.ToString(),
		Reach.Handle, Reach.Press, Reach.In, Reach.Hold, Reach.Out));
}

void AMwhLiveFace::UpdateHairWind(float DeltaSeconds)
{
	// A run that plays in place moves the head and the body but not through the air: the hair feels none of the wind a run makes, which
	// blows it back off the face and the shoulders. The Creator's own clips (its Walk, its Idle) are left as its solver has them. The
	// wind is the run's speed against the character's back, in and out over a moment so a start and a stop do not pop the hair.
	const bool bRunning = AnimLibrary && AnimLibrary->Clips.IsValidIndex(PreviewClip) && !bAnimPaused && !IsPreviewLoading()
		&& AnimLibrary->Clips[PreviewClip].Name == TEXT("Run");
	HairWindAmount = FMath::FInterpConstantTo(HairWindAmount, bRunning ? 1.f : 0.f, DeltaSeconds, 1.f / HairRunWindRamp);
	const FVector Back = -GetActorTransform().TransformVectorNoScale(FVector(0.0, 1.0, 0.0));
	const FVector Wind = Back * (CVarHairRunWind.GetValueOnGameThread() * HairWindAmount);
	for (UMwhHairSimComponent* Sim : HairSimComponents)
	{
		if (Sim)
		{
			Sim->SetExternalAir(Wind, 1.f);
		}
	}
}

bool AMwhLiveFace::GetUpperArm(int32 Side, FVector& OutDirection)
{
	if (UpperArmFrame != GFrameCounter || UpperArmBody != BodyComponent.Get())
	{
		UpperArmFrame = GFrameCounter;
		UpperArmBody = BodyComponent.Get();
		static const FName Shoulders[2] = { TEXT("upperarm_l"), TEXT("upperarm_r") };
		static const FName Elbows[2] = { TEXT("lowerarm_l"), TEXT("lowerarm_r") };
		for (int32 Arm = 0; Arm < 2; ++Arm)
		{
			bUpperArmFound[Arm] = BodyComponent && BodyComponent->GetBoneIndex(Shoulders[Arm]) != INDEX_NONE && BodyComponent->GetBoneIndex(Elbows[Arm]) != INDEX_NONE;
			if (bUpperArmFound[Arm])
			{
				UpperArmNow[Arm] = (BodyComponent->GetBoneLocation(Elbows[Arm]) - BodyComponent->GetBoneLocation(Shoulders[Arm])).GetSafeNormal();
			}
		}
	}
	OutDirection = UpperArmNow[Side];
	return bUpperArmFound[Side];
}

void AMwhLiveFace::UpdateClothBlend()
{
	// With the arms over the head the garment's underarm panels break up when the simulation drives the render mesh (dark slots along the
	// armhole, a black wedge under the arm), whatever the cloth's limits are: with every particle held to its skinned place the slots stay
	// (Docs/UX_ROUND.md, round 5, item 4). The skinned garment has none there, so the cloth blends to the skinned result as an upper arm
	// comes up past the horizontal (mwh.Cloth.ArmsUpFrom to ArmsUpTo degrees from straight down), and back as it comes down. Lower than
	// that the skinned garment is no better: on a slim body its side seam opens and its sleeve spikes with the arms out to the side or to
	// the front, where the simulation is whole. So the blend stays off for an arm that points mostly forward too (mwh.Cloth.ArmsForwardFrom
	// to ArmsForwardTo).
	if (!OutfitComponent)
	{
		return;
	}
	float Weight = 1.f;
	if (CVarClothSkinnedArmsUp.GetValueOnGameThread() != 0 && BodyComponent && BodyComponent->IsVisible() && OutfitComponent->GetSkeletalMeshAsset())
	{
		const float From = CVarClothArmsUpFrom.GetValueOnGameThread(), To = FMath::Max(CVarClothArmsUpTo.GetValueOnGameThread(), From + 1.f);
		const float ForwardFrom = CVarClothArmsForwardFrom.GetValueOnGameThread(), ForwardTo = FMath::Max(CVarClothArmsForwardTo.GetValueOnGameThread(), ForwardFrom + 0.01f);
		float Skinned = 0.f;
		float Elevations[2] = { 0.f, 0.f }, Forwards[2] = { 0.f, 0.f };
		int32 Arms = 0;
		for (int32 Side = 0; Side < 2; ++Side)
		{
			FVector Arm;
			if (GetUpperArm(Side, Arm))
			{
				// (the angle of the upper arm from straight down: 0 hanging, 90 horizontal, 180 straight up; and how much of it points to the front
				// or the back of the character, 0 to 1)
				const float Elevation = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(float(-Arm.Z), -1.f, 1.f)));
				const float Forward = FMath::Abs(float(GetActorTransform().InverseTransformVectorNoScale(Arm).Y));
				Skinned = FMath::Max(Skinned, Smooth((Elevation - From) / (To - From)) * (1.f - Smooth((Forward - ForwardFrom) / (ForwardTo - ForwardFrom))));
				Elevations[Arms & 1] = Elevation;
				Forwards[Arms & 1] = Forward;
				++Arms;
			}
		}
		Weight = 1.f - Skinned;
		if (CVarClothTrace.GetValueOnGameThread() != 0)
		{
			static double LastLine = 0.0;
			const double Now = FPlatformTime::Seconds();
			if (Now - LastLine > 0.2)
			{
				LastLine = Now;
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_CLOTH_BLEND weight=%.2f arm_l=%.0f/%.2f arm_r=%.0f/%.2f (degrees from down / share forward)"), Weight, Elevations[0], Forwards[0],
					Elevations[1], Forwards[1]));
			}
		}
	}
	OutfitComponent->ClothBlendWeight = Weight;
}

void AMwhLiveFace::UpdateHiddenFaceCull()
{
	const UMwhOutfit* Worn = HiddenFacesOutfit.Get();
	if (!bHiddenFacesApplied || !Worn || !HiddenFacesBodyMap.IsValid() || !BodyAppearance || !BodyComponent || !BodyComponent->IsVisible())
	{
		return;
	}
	float Elevation = 0.f;
	for (int32 Side = 0; Side < 2; ++Side)
	{
		FVector Arm;
		if (GetUpperArm(Side, Arm))
		{
			Elevation = FMath::Max(Elevation, FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(float(-Arm.Z), -1.f, 1.f))));
		}
	}
	// (in 1/32 steps: the skin's material is set again only when the value moves)
	const float Open = FMath::RoundToFloat(Smooth((Elevation - HiddenArmsFrom) / (HiddenArmsTo - HiddenArmsFrom)) * 32.f) / 32.f;
	const float Cull = FMath::Lerp(Worn->HiddenFaceSettings.X, FMath::Min(Worn->HiddenFaceSettings.X, -0.01f), Open);
	if (!FMath::IsNearlyEqual(Cull, HiddenFaceCullShown, 1.e-4f))
	{
		HiddenFaceCullShown = Cull;
		BodyAppearance->SetHiddenFaceCull(Cull);
	}
}

void AMwhLiveFace::UpdateGarmentTissue()
{
	// The soft regions the worn garment covers go by its slot (the flesh asset's regions: breast_l, breast_r, belly, glute_l, glute_r). Applied when the garment, the setting or
	// the secondary motion's body changes (a change waits for the solve: not every frame)
	if (!Secondary || !Secondary->IsActive() || !FleshAsset)
	{
		bGarmentTissueSet = false;
		return;
	}
	const bool bWorn = ShownOutfit && OutfitComponent && OutfitComponent->IsVisible() && ShownOutfit->ClearanceCm > 0.f && ShownOutfit->LegacySlot != TEXT("Shoes");
	static const FString None;
	const FString& Slot = bWorn ? ShownOutfit->LegacySlot : None;
	const float Hold = bWorn ? FMath::Clamp(CVarTissueHold.GetValueOnGameThread(), 0.f, 1.f) : 1.f;
	// (the hold in thousandths, as the key's text had it)
	const int32 HoldKey = FMath::RoundToInt32(Hold * 1000.f);
	if (bGarmentTissueSet && GarmentTissueSlot == Slot && GarmentTissueHold == HoldKey && GarmentTissueVersion == Secondary->GetCapsuleVersion())
	{
		return;
	}
	bGarmentTissueSet = true;
	GarmentTissueSlot = Slot;
	GarmentTissueHold = HoldKey;
	GarmentTissueVersion = Secondary->GetCapsuleVersion();
	FString Held;
	for (const FMwhSecFleshRegion& Region : FleshAsset->Regions)
	{
		const FString Name = Region.Name.ToString();
		const bool bChest = Name.StartsWith(TEXT("breast"));
		const bool bBelly = Name == TEXT("belly");
		const bool bGlutes = Name.StartsWith(TEXT("glute"));
		const bool bCovered = Slot == TEXT("Set") ? (bChest || bBelly || bGlutes) : Slot == TEXT("Top") ? (bChest || bBelly) : Slot == TEXT("Bottom") ? (bBelly || bGlutes) : false;
		Secondary->SetRegionSoftness(Region.Name, bCovered ? Hold : 1.f);
		Held += bCovered ? FString::Printf(TEXT(" %s"), *Name) : FString();
	}
	// (a body drag makes a new body every update: the regions are set again for it, the line is written once)
	const FString Line = FString::Printf(TEXT("UE_RUN MWH_SEC_TISSUE_HOLD outfit=%s slot=%s hold=%.2f regions:%s"), ShownOutfit ? *ShownOutfit->Name : TEXT("none"), *Slot, Hold, Held.IsEmpty() ? TEXT(" none") : *Held);
	if (Line != GarmentTissueLogged)
	{
		GarmentTissueLogged = Line;
		MwhPage::Line(Line);
	}
}

void AMwhLiveFace::TickSecondary(float DeltaSeconds)
{
	// (what this takes of the game thread, the test lines' own work left out: mwh.Trace.Solvers reports it)
	struct FTimer
	{
		float& Out;
		double Start = FPlatformTime::Seconds();
		double Skipped = 0.0;
		~FTimer() { Out = float((FPlatformTime::Seconds() - Start - Skipped) * 1000.0); }
	} Timer{ SecondaryTickMs };
	if (CVarTraceSolvers.GetValueOnGameThread() > 0 && !SolverTraceHandle.IsValid())
	{
		SolverTraceHandle = FWorldDelegates::OnWorldPreActorTick.AddUObject(this, &AMwhLiveFace::TraceSolversBeforeTick);
		// (a script's steps run in the player controller's tick: before this actor's while the trace is on, so a clip a step starts and what a
		// later step does fall on the same frames after it in every run)
		if (APlayerController* Controller = GetWorld() ? GetWorld()->GetFirstPlayerController() : nullptr)
		{
			AddTickPrerequisiteActor(Controller);
		}
	}
	if (!SolverDebugHandle.IsValid() && WantsSolverDebug())
	{
		SolverDebugHandle = FWorldDelegates::OnWorldPostActorTick.AddUObject(this, &AMwhLiveFace::DrawSolverDebug);
	}
	UpdateHairWind(DeltaSeconds);
	// (a body clip played faster than authored: its accelerations are no pose that was set; the tissue's jump limits go with its rate. Anything
	// else that poses the body, a face-only row, the hop, a live tracker, runs in real time)
	if (Secondary)
	{
		Secondary->SetTimeScale(PlayingAnimation ? FMath::Abs(AnimRate) : 1.f);
		// the hands press the tissue in a little while the webcam's tracker moves them, or a reach test does (mwh.Sec.HandContacts)
		Secondary->SetHandContacts((bMocapDriving && LiveWeight > 0.f) || Reaches[0].bActive || Reaches[1].bActive);
	}
	{
		const double TraceStart = FPlatformTime::Seconds();
		TraceMotion();
		Timer.Skipped += FPlatformTime::Seconds() - TraceStart;
	}
	UpdateClothBlend();
	UpdateHiddenFaceCull();
	UpdateOutfitTrim();
	UpdateOutfitCorrectives();
	UpdateGarmentTissue();
	for (FMwhReach& Reach : Reaches)
	{
		if (Reach.bActive)
		{
			Reach.Time += DeltaSeconds;
			Reach.bActive = Reach.Time < Reach.In + Reach.Hold + Reach.Out;
		}
	}
	// The hair meets the committed body: once its colliders are fitted again (not on every step of a drag: each new set costs
	// the long grooms a few milliseconds of worker time once), and after the worn garment's fit
	if (!Secondary || !UsesHairSimPlugin() || IsBodyEditing())
	{
		return;
	}
	const bool bWanted = Secondary->IsActive() && CVarHairCapsules.GetValueOnGameThread() != 0;
	// (the switches as one text, made again when one of them or the face's skin changed: a frame without a change makes no text)
	static bool bWatched = false;
	if (!bWatched)
	{
		bWatched = true;
		for (IConsoleVariable* Variable : { CVarGarmentGrowth.AsVariable(), CVarHairSkipColliders.AsVariable(), CVarHairExtraColliders.AsVariable(), CVarHairCapsuleGrow.AsVariable(),
			CVarHairSkin.AsVariable(), CVarHairSkinRadius.AsVariable(), CVarHairSkinSpacing.AsVariable(), CVarHairSkinMargin.AsVariable(), CVarHairSkinBones.AsVariable(),
			CVarHairFace.AsVariable(), CVarHairFaceSkipBones.AsVariable() })
		{
			Variable->OnChangedDelegate().AddLambda([](IConsoleVariable*) { ++GHairColliderCVarSerial; });
		}
	}
	if (HairCapsuleCVarSerial != GHairColliderCVarSerial || HairCapsuleFaceSerial != FaceSkinSerial)
	{
		HairCapsuleCVarSerial = GHairColliderCVarSerial;
		HairCapsuleFaceSerial = FaceSkinSerial;
		HairCapsuleSettingsNow = FString::Printf(TEXT("%d %s %s %.2f %d %.2f %.2f %.2f %s face %d %u"), CVarGarmentGrowth.GetValueOnGameThread(), *CVarHairSkipColliders.GetValueOnGameThread(),
			*CVarHairExtraColliders.GetValueOnGameThread(), CVarHairCapsuleGrow.GetValueOnGameThread(), CVarHairSkin.GetValueOnGameThread(), CVarHairSkinRadius.GetValueOnGameThread(),
			CVarHairSkinSpacing.GetValueOnGameThread(), CVarHairSkinMargin.GetValueOnGameThread(), *CVarHairSkinBones.GetValueOnGameThread(), CVarHairFace.GetValueOnGameThread(),
			FaceSkinSerial) + CVarHairFaceSkipBones.GetValueOnGameThread();
	}
	if (bHairCapsulesDirty || bWanted != bHairCapsulesGiven || HairCapsuleSettingsNow != HairCapsuleSettings
		|| (bWanted && Secondary->GetCapsuleVersion() != HairCapsuleVersion))
	{
		HairCapsuleSettings = HairCapsuleSettingsNow;
		UpdateHairCapsules();
	}
}

void AMwhLiveFace::UpdateHairCapsules()
{
	bHairCapsulesDirty = false;
	const bool bWanted = Secondary && Secondary->IsActive() && CVarHairCapsules.GetValueOnGameThread() != 0;
	UpdateGarmentGrowth();
	TArray<FMwhHairSimBoneCapsule> Capsules;
	FString Grown;
	int32 Palms = 0;
	if (bWanted)
	{
		const FHairColliderNames Colliders{};
		for (const FMwhSecBodyCapsule& Capsule : Secondary->GetBodyCapsules())
		{
			if (!Colliders.Has(Capsule.Name))
			{
				continue;
			}
			Palms += Capsule.Name.ToString().StartsWith(TEXT("palm_")) ? 1 : 0;
			const float Growth = GarmentGrowth.FindRef(Capsule.Name);
			if (Growth > 0.f)
			{
				Grown += FString::Printf(TEXT(" %s+%.1f"), *Capsule.Name.ToString(), Growth);
			}
			// (the hair solver's capsules have one radius: a capsule that narrows goes as its two halves)
			const int32 Parts = FMath::Abs(Capsule.RadiusA - Capsule.RadiusB) > 0.5f ? 2 : 1;
			for (int32 Part = 0; Part < Parts; ++Part)
			{
				FMwhHairSimBoneCapsule& Out = Capsules.AddDefaulted_GetRef();
				Out.Bone = Capsule.Bone;
				Out.Name = Capsule.Name;
				Out.A = FMath::Lerp(Capsule.A, Capsule.B, float(Part) / float(Parts));
				Out.B = FMath::Lerp(Capsule.A, Capsule.B, float(Part + 1) / float(Parts));
				Out.Radius = FMath::Lerp(Capsule.RadiusA, Capsule.RadiusB, (float(Part) + 0.5f) / float(Parts)) + Growth + CVarHairCapsuleGrow.GetValueOnGameThread();
			}
		}
	}
	// The trunk's skin itself, as spheres whose surface is the skin (a collider on a bone stands inside the skin by centimetres on a full body, and the hair a groom
	// was shaped on another body with lies in it): spread over the points of the bones the hair meets, a worn garment's thickness added
	int32 Skin = 0;
	if (bWanted && CVarHairSkin.GetValueOnGameThread() != 0)
	{
		const float Radius = FMath::Max(CVarHairSkinRadius.GetValueOnGameThread(), 0.5f);
		const float Spacing2 = FMath::Square(FMath::Max(CVarHairSkinSpacing.GetValueOnGameThread(), 0.f));
		const float Margin = CVarHairSkinMargin.GetValueOnGameThread();
		const TConstArrayView<FMwhSecSkinPoint> Points = Secondary->GetSkinPoints();
		FHairSkinBones SkinBones;
		TArray<FVector3f> Kept;
		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			const FMwhSecSkinPoint& Point = Points[Index];
			if (!SkinBones.Has(Point.Bone))
			{
				continue;
			}
			bool bNear = false;
			for (const FVector3f& Other : Kept)
			{
				bNear = bNear || FVector3f::DistSquared(Other, Point.Position) < Spacing2;
			}
			if (bNear)
			{
				continue;
			}
			Kept.Add(Point.Position);
			FMwhHairSimBoneCapsule& Out = Capsules.AddDefaulted_GetRef();
			Out.Bone = Point.Bone;
			const float Under = Radius - Margin - (HairSkinGrowth.IsValidIndex(Index) ? HairSkinGrowth[Index] : 0.f);
			if (CVarHairSkin.GetValueOnGameThread() >= 2 && Point.Bones[0] != INDEX_NONE)
			{
				// (2: the sphere follows the skin as the skin is posed, by its vertex's own bones)
				Out.bSkinned = true;
				Out.A = Point.Position;
				Out.B = Point.Position - Point.Normal * Under;
				for (int32 Influence = 0; Influence < int32(UE_ARRAY_COUNT(Out.TargetBones)); ++Influence)
				{
					Out.TargetBones[Influence] = Point.Bones[Influence];
					Out.TargetWeights[Influence] = Point.Weights[Influence];
				}
			}
			else
			{
				Out.A = Out.B = Point.BonePosition - Point.BoneNormal * Under;
			}
			Out.Radius = Radius;
			Out.bSkin = true;
			++Skin;
		}
	}
	TArray<FName> Replaced;
	for (const TCHAR* Bone : HairReplacedBones)
	{
		Replaced.Add(FName(Bone));
	}
	int32 Grooms = 0, Face = 0;
	for (int32 Slot = 0; Slot < HairSimComponents.Num(); ++Slot)
	{
		UMwhHairSimComponent* Sim = HairSimComponents[Slot];
		if (Sim && Sim->GetGroom())
		{
			// the scalp hair also meets the face's skin (a beard or brows grow on it: they do not)
			TArray<FMwhHairSimBoneCapsule> Given = Capsules;
			if (Slot == int32(EMwhGroomSlot::Hair))
			{
				const int32 Before = Given.Num();
				BuildHairFaceSpheres(Sim->GetSimAsset(), Given);
				Face = Given.Num() - Before;
			}
			// (the physics asset's bodies on the shoulders stand aside only for the body's own colliders)
			Sim->SetBodyCapsules(BodyComponent, Given, Capsules.IsEmpty() ? TArray<FName>() : Replaced);
			++Grooms;
		}
	}
	bHairCapsulesGiven = bWanted;
	HairCapsuleVersion = Secondary ? Secondary->GetCapsuleVersion() : MAX_uint32;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEC_HAIR capsules=%d palms=%d skin=%d face=%d grooms=%d grown:%s"), Capsules.Num(), Palms, Skin, Face, Grooms, Grown.IsEmpty() ? TEXT(" none") : *Grown));
}

void AMwhLiveFace::UpdateLimbGarment()
{
	// The forearms and hands kept out of the worn garment (Docs/CYCLE5.md, Webcam face and arm collision): the limb fix knows the trunk's skin; a garment
	// stands off it, and a sleeve off the arm, so an arm the fix kept out of the skin could still lie in the garment (a heavy body's
	// forearm and cuff inside the chest). Measured once per body and fitted garment, as the hair's garment growth is: at each point of the
	// trunk's proxy the median of the garment's vertices within 4 cm along the skin's normal, at each limb point the same away from its
	// bone's axis (cm, 0 to 3; a point the garment does not cover has none)
	const TSharedPtr<const FMwhSecContactRest, ESPMode::ThreadSafe> Rest = Secondary ? Secondary->GetLimbContactRest() : nullptr;
	const bool bWorn = Rest && ShownOutfit && OutfitComponent && OutfitComponent->IsVisible() && !OutfitLod0.IsEmpty() && BodyComponent->GetSkinnedAsset()
		&& CVarLimbGarment.GetValueOnGameThread() != 0;
	const FLimbGarmentKey Key{ Rest.Get(), bWorn, bWorn ? OutfitLod0Serial : 0 };
	if (Key == LimbGarmentKey)
	{
		return;
	}
	const bool bWasWorn = LimbGarmentKey.bWorn;
	LimbGarmentKey = Key;
	if (!bWorn)
	{
		if (Rest && bWasWorn)
		{
			Secondary->SetLimbGarment({}, {});
		}
		return;
	}
	const double Start = FPlatformTime::Seconds();
	// the garment's vertices in cells of 4 cm
	constexpr float Cell = 4.f;
	TMap<FIntVector, TArray<int32>> Grid;
	auto CellOf = [](const FVector3f& P) { return FIntVector(FMath::FloorToInt(P.X / Cell), FMath::FloorToInt(P.Y / Cell), FMath::FloorToInt(P.Z / Cell)); };
	for (int32 Index = 0; Index < OutfitLod0.Num(); ++Index)
	{
		Grid.FindOrAdd(CellOf(OutfitLod0[Index])).Add(Index);
	}
	TArray<float> Off;
	auto Standoff = [&](const FVector3f& X, const FVector3f& Normal)
	{
		Off.Reset();
		const FIntVector C = CellOf(X);
		for (int32 Dz = -1; Dz <= 1; ++Dz)
		for (int32 Dy = -1; Dy <= 1; ++Dy)
		for (int32 Dx = -1; Dx <= 1; ++Dx)
		{
			if (const TArray<int32>* In = Grid.Find(C + FIntVector(Dx, Dy, Dz)))
			{
				for (int32 Index : *In)
				{
					const FVector3f Delta = OutfitLod0[Index] - X;
					const float D = FVector3f::DotProduct(Delta, Normal);
					if (Delta.SizeSquared() < Cell * Cell && D > -1.f && D < 4.f)
					{
						Off.Add(D);
					}
				}
			}
		}
		if (Off.Num() < 3)
		{
			return 0.f;
		}
		Off.Sort();
		return FMath::Clamp(Off[Off.Num() / 2], 0.f, 3.f);
	};
	TArray<float> Trunk, Limb;
	Trunk.SetNumZeroed(Rest->ProxyPositions.Num());
	Limb.SetNumZeroed(Rest->LimbPositions.Num());
	int32 TrunkCovered = 0, LimbCovered = 0;
	for (int32 Point = 0; Point < Trunk.Num(); ++Point)
	{
		Trunk[Point] = Standoff(Rest->ProxyPositions[Point], Rest->ProxyNormals[Point]);
		TrunkCovered += Trunk[Point] > 0.f ? 1 : 0;
	}
	for (const FMwhSecContactRest::FArm& Arm : Rest->Arms)
	{
		if (Arm.Bones[0] == INDEX_NONE || Arm.Bones[1] == INDEX_NONE || Arm.Bones[2] == INDEX_NONE)
		{
			continue;
		}
		const FVector3f Joints[3] = { RefMatrix(*BodyComponent, Arm.Bones[0]).GetOrigin(), RefMatrix(*BodyComponent, Arm.Bones[1]).GetOrigin(), RefMatrix(*BodyComponent, Arm.Bones[2]).GetOrigin() };
		for (int32 Part = 0; Part < 3; ++Part)
		{
			// (a part's axis: the upper arm from the shoulder to the elbow, the forearm to the wrist, the hand on along the forearm's line)
			const FVector3f A = Joints[FMath::Min(Part, 2)];
			const FVector3f B = Part < 2 ? Joints[Part + 1] : Joints[2] + (Joints[2] - Joints[1]).GetSafeNormal() * 10.f;
			const FVector3f Axis = B - A;
			const float Length2 = FMath::Max(Axis.SizeSquared(), 1.e-4f);
			for (int32 Point = Arm.First[Part]; Point < Arm.First[Part + 1] && Point < Limb.Num(); ++Point)
			{
				const FVector3f X = Rest->LimbPositions[Point];
				const FVector3f OnAxis = A + Axis * FMath::Clamp(FVector3f::DotProduct(X - A, Axis) / Length2, 0.f, 1.f);
				const FVector3f Out = (X - OnAxis).GetSafeNormal();
				Limb[Point] = Out.IsNearlyZero() ? 0.f : Standoff(X, Out);
				LimbCovered += Limb[Point] > 0.f ? 1 : 0;
			}
		}
	}
	TArray<float> Sorted = Trunk.FilterByPredicate([](float V) { return V > 0.f; });
	Sorted.Sort();
	const float TrunkMedian = Sorted.IsEmpty() ? 0.f : Sorted[Sorted.Num() / 2];
	Sorted = Limb.FilterByPredicate([](float V) { return V > 0.f; });
	Sorted.Sort();
	const float LimbMedian = Sorted.IsEmpty() ? 0.f : Sorted[Sorted.Num() / 2];
	Secondary->SetLimbGarment(MoveTemp(Trunk), MoveTemp(Limb));
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_LIMB_GARMENT trunk=%d/%d median_cm=%.2f limb=%d/%d median_cm=%.2f ms=%.1f"), TrunkCovered, Rest->ProxyPositions.Num(), TrunkMedian,
		LimbCovered, Rest->LimbPositions.Num(), LimbMedian, (FPlatformTime::Seconds() - Start) * 1000.0));
}

void AMwhLiveFace::UpdateGarmentGrowth()
{
	// Until hair meets simulated cloth (the lab's 6.6): where the worn garment covers a collider the hair meets, the collider
	// is grown by how far the garment, as fitted, stands off it, so the hair lies on a skinned collar and shoulders instead
	// of the skin under them. A collider is covered when the garment's vertices lie about it, beside its axis.
	GarmentGrowth.Reset();
	HairSkinGrowth.Reset();
	const bool bWorn = ShownOutfit && OutfitComponent && OutfitComponent->IsVisible() && OutfitComponent->GetSkeletalMeshAsset() && !OutfitLod0.IsEmpty();
	if (!bWorn || !Secondary || !Secondary->IsActive() || !BodyComponent->GetSkinnedAsset() || CVarGarmentGrowth.GetValueOnGameThread() == 0)
	{
		return;
	}
	const FHairColliderNames Colliders{};
	for (const FMwhSecBodyCapsule& Capsule : Secondary->GetBodyCapsules())
	{
		const int32 Bone = Colliders.Has(Capsule.Name) ? BodyComponent->GetBoneIndex(Capsule.Bone) : INDEX_NONE;
		if (Bone == INDEX_NONE)
		{
			continue;
		}
		// (the fitted outfit's LOD0 is in the body's reference pose: the outfit skins on the body's rebound skeleton)
		const FMatrix44f ToRest = RefMatrix(*BodyComponent, Bone);
		const FVector3f A = ToRest.TransformPosition(Capsule.A), B = ToRest.TransformPosition(Capsule.B);
		const FVector3f Axis = B - A;
		const float Length2 = Axis.SizeSquared();
		TArray<float> Off;
		for (const FVector3f& P : OutfitLod0)
		{
			const float T = Length2 > 1.e-6f ? FVector3f::DotProduct(P - A, Axis) / Length2 : 0.f;
			if (T < 0.f || T > 1.f)
			{
				continue;
			}
			const float D = FVector3f::Dist(P, A + Axis * T) - FMath::Lerp(Capsule.RadiusA, Capsule.RadiusB, T);
			if (D > -1.f && D < 4.f)
			{
				Off.Add(D);
			}
		}
		// (a garment that covers a collider has hundreds of vertices about it; a hem that passes it, a few)
		if (Off.Num() >= 40)
		{
			Off.Sort();
			GarmentGrowth.Add(Capsule.Name, FMath::Clamp(Off[Off.Num() / 2], 0.f, 3.f));
		}
	}
	// the same for the skin's points the hair meets as spheres: how far the garment stands off the skin about each (the median over its vertices within 4 cm, along the
	// skin's normal; a point it does not cover has none)
	if (CVarHairSkin.GetValueOnGameThread() == 0)
	{
		return;
	}
	const TConstArrayView<FMwhSecSkinPoint> Points = Secondary->GetSkinPoints();
	HairSkinGrowth.Init(0.f, Points.Num());
	FHairSkinBones SkinBones;
	TArray<float> Off;
	for (int32 Index = 0; Index < Points.Num(); ++Index)
	{
		if (!SkinBones.Has(Points[Index].Bone))
		{
			continue;
		}
		Off.Reset();
		for (const FVector3f& P : OutfitLod0)
		{
			const FVector3f Delta = P - Points[Index].Position;
			if (Delta.SizeSquared() < 16.f)
			{
				const float D = FVector3f::DotProduct(Delta, Points[Index].Normal);
				if (D > -1.f && D < 4.f)
				{
					Off.Add(D);
				}
			}
		}
		if (Off.Num() >= 3)
		{
			Off.Sort();
			HairSkinGrowth[Index] = FMath::Clamp(Off[Off.Num() / 2], 0.f, 3.f);
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// The garment's cloth

void AMwhLiveFace::ShapeClothAsset(UClothingAssetCommon& Asset, FClothPhysicalMeshData& Physical)
{
	// The limits a garment's cloth is built with come from the gap to the body it was made for (2 to 6 cm of freedom on the trunk):
	// every particle is free within them and nothing brings it back, so in a run the cloth gathers into folds under the breasts and at
	// the hem. Held closer to its skinned pose (smaller limits, smallest at the garment's lowest edge, and a drive towards the
	// pose) it follows the body and still moves. The built limits are kept, so a garment fitted again is shaped from them, not
	// from the last shape.
	const bool bShape = CVarClothShape.GetValueOnGameThread() != 0;
	if (FPointWeightMap* Limits = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance))
	{
		TArray<float>& Built = ClothMaxDistanceCache.FindOrAdd(&Asset);
		if (Built.Num() != Limits->Values.Num())
		{
			Built = Limits->Values;
		}
		if (!bShape)
		{
			Limits->Values = Built;
		}
		else
		{
			float Lowest = TNumericLimits<float>::Max();
			for (const FVector3f& Vertex : Physical.Vertices)
			{
				Lowest = FMath::Min(Lowest, Vertex.Z);
			}
			const float Scale = CVarClothMaxDistanceScale.GetValueOnGameThread(), Cap = CVarClothMaxDistanceCap.GetValueOnGameThread();
			const float HemCap = FMath::Min(ClothHemCap, Cap);
			// (a particle the build holds, with a millimetre of freedom, stays held: the engine draws a render vertex from particles with 0.1 cm or more)
			constexpr float Held = 0.12f;
			for (int32 Particle = 0; Particle < Built.Num() && Physical.Vertices.IsValidIndex(Particle); ++Particle)
			{
				const float Free = Smooth((Physical.Vertices[Particle].Z - Lowest) / ClothHemBand);
				Limits->Values[Particle] = Built[Particle] <= Held ? Built[Particle] : FMath::Max(Held, FMath::Min(Built[Particle] * Scale, FMath::Lerp(HemCap, Cap, Free)));
			}
		}
	}
	for (const TPair<FName, TObjectPtr<UClothConfigBase>>& Config : Asset.ClothConfigs)
	{
		if (Config.Value && Config.Value->GetClass()->GetName() == TEXT("ChaosClothConfig"))
		{
			SetConfigLow(Config.Value, TEXT("AnimDriveStiffness"), bShape ? CVarClothAnimDrive.GetValueOnGameThread() : 0.f);
			SetConfigLow(Config.Value, TEXT("AnimDriveDamping"), bShape ? ClothAnimDamping : 0.f);
			SetConfigFloat(Config.Value, TEXT("DampingCoefficient"), bShape ? ClothDamping : 0.01f);
		}
	}
}

void AMwhLiveFace::ApplyOutfitCloth()
{
	TSharedPtr<FMwhOutfitClothFit> Fit = MoveTemp(PendingOutfitCloth);
	USkeletalMesh* Shown = OutfitComponent->GetSkeletalMeshAsset();
	if (!Shown || !Secondary)
	{
		return;
	}
	int32 Assets = 0, Particles = 0, Weighted = 0;
	if (Fit && Fit->Mesh.Get() == Shown && BodyKit && BodyKit->Mesh)
	{
		// the body's bones -> the outfit mesh's (by name; a bone the outfit lacks: its nearest ancestor the outfit has)
		const FReferenceSkeleton& OutfitRef = Shown->GetRefSkeleton();
		const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
		TArray<int32> OutfitBoneOf;
		OutfitBoneOf.SetNumUninitialized(BodyRef.GetRawBoneNum());
		for (int32 Bone = 0; Bone < BodyRef.GetRawBoneNum(); ++Bone)
		{
			int32 Walk = Bone, Found = INDEX_NONE;
			while (Walk != INDEX_NONE && Found == INDEX_NONE)
			{
				Found = OutfitRef.FindRawBoneIndex(BodyRef.GetBoneName(Walk));
				Walk = BodyRef.GetRawParentIndex(Walk);
			}
			OutfitBoneOf[Bone] = FMath::Max(Found, 0);
		}
		for (FMwhOutfitClothFit::FAsset& Item : Fit->Assets)
		{
			UClothingAssetCommon* Asset = Item.Asset.Get();
			if (!Asset || Asset->LodData.IsEmpty() || Asset->LodData[0].PhysicalMeshData.Vertices.Num() != Item.Positions.Num())
			{
				continue;
			}
			FClothPhysicalMeshData& Physical = Asset->LodData[0].PhysicalMeshData;
			Physical.Vertices = Item.Positions;
			// the normals of the fitted simulation mesh (area weighted)
			Physical.Normals.Init(FVector3f::ZeroVector, Physical.Vertices.Num());
			for (int32 At = 0; At + 2 < Physical.Indices.Num(); At += 3)
			{
				const uint32 I0 = Physical.Indices[At], I1 = Physical.Indices[At + 1], I2 = Physical.Indices[At + 2];
				if (Physical.Vertices.IsValidIndex(I0) && Physical.Vertices.IsValidIndex(I1) && Physical.Vertices.IsValidIndex(I2))
				{
					const FVector3f N = FVector3f::CrossProduct(Physical.Vertices[I2] - Physical.Vertices[I0], Physical.Vertices[I1] - Physical.Vertices[I0]);
					Physical.Normals[I0] += N;
					Physical.Normals[I1] += N;
					Physical.Normals[I2] += N;
				}
			}
			for (FVector3f& N : Physical.Normals)
			{
				N = N.GetSafeNormal();
			}
			// The particles skinned with the body's weights where they lie, as the render vertices are. The asset's bones are
			// every bone of the outfit mesh, in its order (MwhWardrobeData -Mode=Cloth), so a particle names the mesh's bones
			if (Item.Weights.Num() == Item.Positions.Num() && Asset->UsedBoneNames.Num() == OutfitRef.GetRawBoneNum())
			{
				int32 Most = 0;
				for (int32 Particle = 0; Particle < Item.Positions.Num(); ++Particle)
				{
					FClothVertBoneData& Data = Physical.BoneData[Particle];
					Data = FClothVertBoneData();
					for (const TPair<int32, float>& W : Item.Weights[Particle])
					{
						if (Data.NumInfluences < MAX_TOTAL_INFLUENCES && OutfitBoneOf.IsValidIndex(W.Key) && W.Value > 0.f)
						{
							Data.BoneIndices[Data.NumInfluences] = uint16(OutfitBoneOf[W.Key]);
							Data.BoneWeights[Data.NumInfluences] = W.Value;
							++Data.NumInfluences;
						}
					}
					Most = FMath::Max(Most, Data.NumInfluences);
				}
				Physical.MaxBoneWeights = Most;
				++Weighted;
			}
			ShapeClothAsset(*Asset, Physical);
			Physical.CalculateInverseMasses();
			if (Physical.EuclideanTethers.Tethers.Num() > 0 || Physical.GeodesicTethers.Tethers.Num() > 0)
			{
				// (the tethers' lengths are the rest mesh's)
				Physical.CalculateTethers(Physical.EuclideanTethers.Tethers.Num() > 0, Physical.GeodesicTethers.Tethers.Num() > 0);
			}
			++Assets;
			Particles += Item.Positions.Num();
		}
		if (Assets > 0)
		{
			// the cloth simulation starts again on the fitted simulation meshes
			OutfitComponent->RecreateClothingActors();
		}
	}
	Secondary->AddClothWearer(OutfitComponent);
	Secondary->RefreshClothWearer(OutfitComponent);
	bHairCapsulesDirty = true;
	UE_LOGF(LogMwhSecondaryLive, Display, "UE_RUN MWH_SEC_CLOTH outfit=%ls cloths=%d fitted=%d particles=%d weighted=%d instances=%d", *Shown->GetName(),
		Shown->GetMeshClothingAssets().Num(), Assets, Particles, Weighted, OutfitComponent->GetClothingSimulationInstances().Num());
}

// ---------------------------------------------------------------------------------------------------------------------
// Cost and test lines

FMwhSecondaryFrame AMwhLiveFace::GetSecondaryFrame() const
{
	FMwhSecondaryFrame Out;
	if (Secondary && Secondary->IsActive())
	{
		const FMwhSecStats Stats = Secondary->GetStats();
		Out.bActive = true;
		Out.FleshMs = Stats.Flesh.SolveMs;
		Out.GameMs = Stats.GameThreadMs;
		Out.WaitMs = Stats.EndWaitMs;
		Out.MaxDisplacementCm = Stats.Flesh.MaxDisplacement;
	}
	if (const UMwhAnimInstance* Body = BodyAnim())
	{
		Out.LimbFixMs = Body->GetLimbFixStats().Ms;
	}
	if (OutfitComponent && OutfitComponent->GetSkeletalMeshAsset())
	{
		for (const FClothingSimulationInstance& Instance : OutfitComponent->GetClothingSimulationInstances())
		{
			if (const IClothingSimulationInterface* Simulation = Instance.GetClothingSimulation())
			{
				Out.ClothMs += Simulation->GetSimulationTime();
				Out.ClothParticles += Simulation->GetNumDynamicParticles();
			}
		}
	}
	return Out;
}

void AMwhLiveFace::LogSecondary(const FString& Tag)
{
	if (!Secondary || !Secondary->IsActive())
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEC tag=%s active=0"), *Tag));
		return;
	}
	const FMwhSecStats Stats = Secondary->GetStats();
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEC tag=%s active=1 body_type=%d handles=%d morphs=%d deltas=%d capsules=%d hair_capsules_given=%d max_cm=%.3f solve_ms=%.3f game_ms=%.3f"),
		*Tag, BodyType, Stats.Flesh.Handles, Stats.Morphs, Stats.MorphDeltas, Secondary->GetBodyCapsules().Num(), bHairCapsulesGiven ? 1 : 0,
		Stats.Flesh.MaxDisplacement, Stats.Flesh.SolveMs, Stats.GameThreadMs));
	for (const FMwhSecRegionState& Region : Secondary->GetRegionStates())
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEC_REGION tag=%s name=%s size_cm=%.2f bulge=%.3f depth_cm=%.2f frequency_hz=%.2f mass_g=%.0f max_cm=%.3f"),
			*Tag, *Region.Name.ToString(), Region.Size, Region.Bulge, Region.MaxDepth, Region.Frequency, Region.Mass, Region.MaxDisplacement));
	}
	const FHairColliderNames Colliders{};
	for (const FMwhSecBodyCapsule& Capsule : Secondary->GetBodyCapsules())
	{
		if (Colliders.Has(Capsule.Name) || Capsule.Name == TEXT("belly") || Capsule.Name == TEXT("hips"))
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEC_CAPSULE tag=%s name=%s bone=%s radius_cm=%.2f:%.2f length_cm=%.2f outside_cm=%.2f mean_cm=%.2f garment_cm=%.2f"),
				*Tag, *Capsule.Name.ToString(), *Capsule.Bone.ToString(), Capsule.RadiusA, Capsule.RadiusB, FVector3f::Dist(Capsule.A, Capsule.B), Capsule.Outside,
				Capsule.Mean, GarmentGrowth.FindRef(Capsule.Name)));
		}
	}
	if (const UMwhAnimInstance* Body = BodyAnim())
	{
		const FMwhLimbFixStats& Limb = Body->GetLimbFixStats();
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEC_LIMB tag=%s changed=%d deepest_cm=%.2f:%.2f residual_cm=%.2f:%.2f wrist_cm=%.2f:%.2f ms=%.3f"), *Tag,
			Limb.Changed.load(), Limb.Deepest[0].load(), Limb.Deepest[1].load(), Limb.Residual[0].load(), Limb.Residual[1].load(), Limb.WristMove[0].load(),
			Limb.WristMove[1].load(), Limb.Ms.load()));
	}
	const FMwhSecondaryFrame Frame = GetSecondaryFrame();
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEC_CLOTH_STATE tag=%s cloth_ms=%.3f particles=%d colliders=%s"), *Tag, Frame.ClothMs, Frame.ClothParticles,
		*Secondary->GetLastClothColliders().TrimStart().Replace(TEXT(" "), TEXT(""))));
	// the limbs' presses on the tissue in the last solve (the hands' while tracked or reaching: mwh.Sec.HandContacts)
	const FMwhSecFleshStats Flesh = Secondary->GetStats().Flesh;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEC_PRESS tag=%s limb_contacts=%d limb_depth_cm=%.2f max_cm=%.3f solve_ms=%.3f"), *Tag, Flesh.LimbContacts, Flesh.LimbDepth,
		Flesh.MaxDisplacement, Flesh.SolveMs));
	if (SolverDebugHandle.IsValid())
	{
		// (with the hair's debug view on: what its bodies did since the last of these lines)
		LogSolverDebugBodies();
		SolverDebugBodies.Reset();
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Tests of the motion: a hop (vertical body motion, which the preview's clips carry little of), and per-frame lines

void AMwhLiveFace::StartHop(float HeightCm, float AirSeconds, int32 Bone, float CrouchCm)
{
	HopHeight = FMath::Max(HeightCm, 0.f);
	HopAir = FMath::Max(AirSeconds, 0.05f);
	HopBone = Bone == 0 ? 0 : 1;
	HopCrouch = FMath::Max(CrouchCm, 0.f);
	HopStart = GetWorld() ? GetWorld()->GetTimeSeconds() : -1.0;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HOP height=%.1f air=%.3f bone=%s crouch=%.1f takeoff_speed=%.0f"), HopHeight, HopAir, HopBone == 0 ? TEXT("root") : TEXT("pelvis"),
		HopCrouch, 4.f * HopHeight / HopAir));
}

float AMwhLiveFace::EvaluateHop(double Seconds) const
{
	// crouch, push off (a cubic that ends at the take-off speed), the flight (a parabola: 4 H s (1 - s)), the landing (a cubic from the landing speed
	// down into the crouch), and standing up again
	constexpr float Crouching = 0.3f, Pushing = 0.15f, Landing = 0.15f, Rising = 0.3f;
	const float Speed = 4.f * HopHeight / HopAir;
	float T = float(Seconds);
	if (T < 0.f)
	{
		return 0.f;
	}
	if (T < Crouching)
	{
		return -HopCrouch * Smooth(T / Crouching);
	}
	T -= Crouching;
	if (T < Pushing)
	{
		const float S = T / Pushing;
		return -HopCrouch * (2.f * S * S * S - 3.f * S * S + 1.f) + Pushing * Speed * (S * S * S - S * S);
	}
	T -= Pushing;
	if (T < HopAir)
	{
		const float S = T / HopAir;
		return 4.f * HopHeight * S * (1.f - S);
	}
	T -= HopAir;
	if (T < Landing)
	{
		const float S = T / Landing;
		return -Landing * Speed * (S * S * S - 2.f * S * S + S) - HopCrouch * (-2.f * S * S * S + 3.f * S * S);
	}
	T -= Landing;
	if (T < Rising)
	{
		return -HopCrouch * (1.f - Smooth(T / Rising));
	}
	return 0.f;
}

void AMwhLiveFace::TraceMotion()
{
	const int32 Motion = CVarTraceMotion.GetValueOnGameThread(), Hair = CVarTraceHair.GetValueOnGameThread();
	const int32 Swing = CVarTraceHairSwing.GetValueOnGameThread(), Face = CVarTraceHairFace.GetValueOnGameThread();
	if ((Motion <= 0 && Hair <= 0 && Swing <= 0 && Face <= 0) || !Secondary || !Secondary->IsActive() || !BodyComponent || !GetWorld())
	{
		return;
	}
	++TraceFrame;
	const FString Clip = AnimLibrary && AnimLibrary->Clips.IsValidIndex(PreviewClip) ? AnimLibrary->Clips[PreviewClip].Name : FString(TEXT("-"));
	if ((Hair > 0 || Swing > 0 || Face > 0) && !HairTraceHandle.IsValid())
	{
		// (the hair's lines: once the frame's ticks have run)
		HairTraceHandle = FWorldDelegates::OnWorldPostActorTick.AddUObject(this, &AMwhLiveFace::TraceHairAfterTick);
	}
	if (Motion > 0 && TraceFrame % Motion == 0)
	{
		// each soft region's deepest handle, as of the last finished frame (this waits for the frame's solve: a test)
		FString Regions;
		for (const FMwhSecRegionState& Region : Secondary->GetRegionStates())
		{
			Regions += FString::Printf(TEXT(" %s=%.3f/%.3f"), *Region.Name.ToString(), Region.ApexDisplacement.Size(), Region.ApexDisplacement.Z);
		}
		const FMwhSecStats Stats = Secondary->GetStats();
		const int32 Pelvis = BodyComponent->GetBoneIndex(TEXT("pelvis"));
		const TArray<FTransform>& Bones = BodyComponent->GetComponentSpaceTransforms();
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_MOTION_TRACE t=%.3f clip=%s ct=%.3f lift=%.2f pelvis_z=%.2f%s speed=%.1f accel=%.0f jumps=%d max_cm=%.3f dt=%.4f limb_contacts=%d limb_depth_cm=%.2f"),
			GetWorld()->GetTimeSeconds(), *Clip, AnimTime, HopLiftNow, Bones.IsValidIndex(Pelvis) ? Bones[Pelvis].GetTranslation().Z : 0.0, *Regions,
			Stats.Flesh.MotionSpeed, Stats.Flesh.MotionAcceleration, Stats.Flesh.PoseJumps, Stats.Flesh.MaxDisplacement, GetWorld()->GetDeltaSeconds(), Stats.Flesh.LimbContacts, Stats.Flesh.LimbDepth));
	}
}

void AMwhLiveFace::TraceHairAfterTick(UWorld* World, ELevelTick TickType, float DeltaSeconds)
{
	if (World != GetWorld())
	{
		return;
	}
	const int32 Hair = CVarTraceHair.GetValueOnGameThread(), Swing = CVarTraceHairSwing.GetValueOnGameThread(), Face = CVarTraceHairFace.GetValueOnGameThread();
	if (Hair <= 0 && Swing <= 0 && Face <= 0)
	{
		FWorldDelegates::OnWorldPostActorTick.Remove(HairTraceHandle);
		HairTraceHandle.Reset();
		return;
	}
	if (!Secondary || !Secondary->IsActive() || !BodyComponent)
	{
		return;
	}
	// (TraceFrame counts the actor's ticks while a trace is on: this frame's)
	const FString Clip = AnimLibrary && AnimLibrary->Clips.IsValidIndex(PreviewClip) ? AnimLibrary->Clips[PreviewClip].Name : FString(TEXT("-"));
	if (Swing > 0 && TraceFrame % Swing == 0)
	{
		TraceHairSwing(Clip);
	}
	if (Face > 0 && TraceFrame % Face == 0)
	{
		TraceHairFace(Clip);
	}
	if (Hair > 0 && TraceFrame % Hair == 0)
	{
		TraceHair(Clip);
	}
}

void AMwhLiveFace::StartSolverTrace()
{
	bSolverTraceLimbReset = CVarTraceSolvers.GetValueOnGameThread() > 0;
}

void AMwhLiveFace::TraceSolversBeforeTick(UWorld* World, ELevelTick TickType, float DeltaSeconds)
{
	if (World != GetWorld())
	{
		return;
	}
	if (CVarTraceSolvers.GetValueOnGameThread() <= 0)
	{
		FWorldDelegates::OnWorldPreActorTick.Remove(SolverTraceHandle);
		SolverTraceHandle.Reset();
		if (APlayerController* Controller = World->GetFirstPlayerController())
		{
			RemoveTickPrerequisiteActor(Controller);
		}
		bSolverTraceLimbReset = false;
		SolverTraceCountdown = 0;
		return;
	}
	TraceSolvers();
}

void AMwhLiveFace::TraceSolvers()
{
	const int32 Every = CVarTraceSolvers.GetValueOnGameThread();
	const FString Clip = AnimLibrary && AnimLibrary->Clips.IsValidIndex(PreviewClip) ? AnimLibrary->Clips[PreviewClip].Name : FString(TEXT("-"));
	// The file: chunks of a kind (4 characters), a number, a name (its length, then UTF-8) and, for a stream, that number of floats.
	// "REST": the solvers restarted (the name: the clip); "FRAM": a traced frame (the number: frames since the restart); "STRM": one solver's numbers of it
	const FString File = CVarTraceSolversFile.GetValueOnGameThread();
	TArray<uint8> Record;
	auto Chunk = [&Record, &File](const ANSICHAR* Kind, int32 Number, const FString& Name, const void* Floats = nullptr)
	{
		if (!File.IsEmpty())
		{
			const FTCHARToUTF8 Utf8(*Name);
			const int32 Length = Utf8.Length();
			Record.Append(reinterpret_cast<const uint8*>(Kind), 4);
			Record.Append(reinterpret_cast<const uint8*>(&Number), sizeof(int32));
			Record.Append(reinterpret_cast<const uint8*>(&Length), sizeof(int32));
			Record.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Length);
			if (Floats)
			{
				Record.Append(static_cast<const uint8*>(Floats), Number * sizeof(float));
			}
		}
	};
	auto Flush = [&Record, &File]()
	{
		if (!Record.IsEmpty())
		{
			FFileHelper::SaveArrayToFile(Record, *(FPaths::ProjectSavedDir() / TEXT("MwhP2") / File), &IFileManager::Get(), FILEWRITE_Append);
		}
	};
	// what a solver gave: its checksum (carried on from Crc), and its numbers to the file
	auto Stream = [&Chunk](const FString& Name, TConstArrayView<FVector3f> Values, uint32 Crc)
	{
		Chunk("STRM", Values.Num() * 3, Name, Values.GetData());
		return FCrc::MemCrc32(Values.GetData(), Values.Num() * sizeof(FVector3f), Crc);
	};
	if (SolverTraceCountdown > 0 && --SolverTraceCountdown == 0)
	{
		// The body shows the clip that started, the limb fix has forgotten the poses before it: every solver from rest on this pose. A groom's
		// solver is made anew (a reset alone keeps its velocity grid), the tissue lies on the skin, the cloth on its skinned pose
		for (UMwhHairSimComponent* Sim : HairSimComponents)
		{
			if (Sim && Sim->GetGroom())
			{
				UGroomComponent* Groom = Sim->GetGroom();
				UMwhHairSimAsset* Asset = Sim->GetSimAsset();
				Sim->SetGroom(nullptr, nullptr);
				Sim->SetGroom(Groom, Asset);
			}
		}
		if (Secondary)
		{
			Secondary->ResetSimulation();
		}
		if (OutfitComponent && OutfitComponent->GetSkeletalMeshAsset())
		{
			OutfitComponent->ForceClothNextUpdateTeleportAndReset();
		}
		SolverTraceFrame = 0;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SOLVERS_START clip=%s ct=%.4f"), *Clip, AnimTime));
		Chunk("REST", 0, Clip);
		Flush();
		// (what the solvers gave the frame before is not this clip's)
		return;
	}
	const int32 Frame = ++SolverTraceFrame;
	if (Frame % Every != 0)
	{
		return;
	}
	Chunk("FRAM", Frame, Clip);
	// the grooms: the guide points each simulated group gave its groom (the frame before: this waits for that solve)
	FString Hair;
	float HairSolveMs = 0.f, HairGameMs = 0.f, HairWaitMs = 0.f;
	TArray<FVector3f> Fed;
	for (int32 Slot = 0; Slot < HairSimComponents.Num() && Slot < GroomComponents.Num(); ++Slot)
	{
		UMwhHairSimComponent* Sim = HairSimComponents[Slot];
		const UMwhHairSimAsset* Asset = Sim ? Sim->GetSimAsset() : nullptr;
		if (!Asset || !GroomComponents[Slot] || !GroomComponents[Slot]->IsVisible())
		{
			continue;
		}
		const TCHAR* SlotName = MwhWardrobe::SlotName(EMwhGroomSlot(Slot));
		uint32 Crc = 0;
		int32 Points = 0;
		for (int32 Group = 0; Group < Asset->Groups.Num(); ++Group)
		{
			if (Sim->GetFedPoints(Group, Fed))
			{
				Crc = Stream(FString::Printf(TEXT("hair_%s_%d"), SlotName, Group), Fed, Crc);
				Points += Fed.Num();
			}
		}
		// (the counts are those of the solve before the points': the component takes a solve's numbers on its next tick)
		const FMwhHairSimStats Stats = Sim->GetStats();
		Hair += FString::Printf(TEXT("%s%s:%08x:%d:c%d:j%d"), Hair.IsEmpty() ? TEXT("") : TEXT(","), SlotName, Crc, Points, Stats.Collisions, Stats.PoseJumps);
		HairSolveMs += Stats.SolveMs;
		HairGameMs += Stats.GameThreadMs;
		HairWaitMs += Stats.RenderWaitMs;
	}
	// the tissue: the handles' displacements in bind space, which are the body's morph weights
	FString Tissue = TEXT("none");
	float TissueSolveMs = 0.f, TissueGameMs = 0.f;
	if (Secondary && Secondary->IsActive())
	{
		const TConstArrayView<FVector3f> Bind = Secondary->GetFlesh().GetBindDisplacements();
		const FMwhSecStats Stats = Secondary->GetStats();
		Tissue = FString::Printf(TEXT("%08x:%d:max%.4f:s%d:c%d:l%d"), Stream(TEXT("tissue"), Bind, 0), Bind.Num(), Stats.Flesh.MaxDisplacement, Stats.Flesh.SubSteps, Stats.Flesh.Contacts,
			Stats.Flesh.LimbContacts);
		TissueSolveMs = Stats.Flesh.SolveMs;
		TissueGameMs = Stats.GameThreadMs;
	}
	// the worn garment's cloth: its particles as simulated
	FString Cloth = TEXT("none");
	float ClothMs = 0.f;
	if (OutfitComponent && OutfitComponent->GetSkeletalMeshAsset())
	{
		const TMap<int32, FClothSimulData>& Data = OutfitComponent->GetCurrentClothingData_AnyThread();
		TArray<int32> Keys;
		Data.GetKeys(Keys);
		Keys.Sort();
		uint32 Crc = 0;
		int32 Particles = 0;
		for (const int32 Key : Keys)
		{
			Crc = Stream(FString::Printf(TEXT("cloth_%d"), Key), Data[Key].Positions, Crc);
			Particles += Data[Key].Positions.Num();
		}
		for (const FClothingSimulationInstance& Instance : OutfitComponent->GetClothingSimulationInstances())
		{
			if (const IClothingSimulationInterface* Simulation = Instance.GetClothingSimulation())
			{
				ClothMs += Simulation->GetSimulationTime();
			}
		}
		if (Particles > 0)
		{
			Cloth = FString::Printf(TEXT("%08x:%d:w%.3f"), Crc, Particles, OutfitComponent->ClothBlendWeight);
		}
	}
	// the poses the solvers followed: the body's bones and the face's, as the frame before left them (component space)
	auto Pose = [&Stream](const TCHAR* Name, const USkeletalMeshComponent* Mesh, TArray<FVector3f>& Scratch)
	{
		Scratch.Reset();
		if (Mesh)
		{
			// (the bones the drawn LOD needs: the others keep whatever was last made of them)
			const TArray<FTransform>& Bones = Mesh->GetComponentSpaceTransforms();
			for (const FBoneIndexType Index : Mesh->RequiredBones)
			{
				if (Bones.IsValidIndex(Index))
				{
					const FQuat Q = Bones[Index].GetRotation();
					Scratch.Add(FVector3f(Bones[Index].GetTranslation()));
					Scratch.Add(FVector3f(float(Q.X), float(Q.Y), float(Q.Z)));
					Scratch.Add(FVector3f(float(Q.W), float(Bones[Index].GetScale3D().X), float(Bones[Index].GetScale3D().Z)));
				}
			}
		}
		return Stream(Name, Scratch, 0);
	};
	const uint32 BodyCrc = Pose(TEXT("pose_body"), BodyComponent, Fed);
	const uint32 FaceCrc = Pose(TEXT("pose_face"), FaceComponent, Fed);
	const UMwhAnimInstance* Body = BodyAnim();
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SOLVERS frame=%d clip=%s ct=%.4f pose=%08x/%08x hair=%s tissue=%s cloth=%s limb=%d | ms hair=%.3f/%.3f/%.3f tissue=%.3f/%.3f cloth=%.3f limb=%.3f host=%.4f ")
		TEXT("(pose: body/face; hair: solve/game/render wait; tissue: solve/game; host: the actor's own secondary tick)"), Frame, *Clip, AnimTime, BodyCrc, FaceCrc, Hair.IsEmpty() ? TEXT("none") : *Hair,
		*Tissue, *Cloth, Body ? Body->GetLimbFixStats().Changed.load() : 0, HairSolveMs, HairGameMs, HairWaitMs, TissueSolveMs, TissueGameMs, ClothMs, Body ? Body->GetLimbFixStats().Ms.load() : 0.f,
		SecondaryTickMs));
	Flush();
}

void AMwhLiveFace::TraceHair(const FString& Clip)
{
	const FTransform BodyWorld = BodyComponent->GetComponentTransform();
	for (int32 Slot = 0; Slot < HairSimComponents.Num() && Slot < GroomComponents.Num(); ++Slot)
	{
		UMwhHairSimComponent* Sim = HairSimComponents[Slot];
		UGroomComponent* Groom = GroomComponents[Slot];
		if (!Sim || !Groom || !Groom->IsVisible() || !Sim->GetSimAsset())
		{
			continue;
		}
		// the guide points of every simulated group, in the body's component space
		const FTransform ToBody = Groom->GetComponentTransform() * BodyWorld.Inverse();
		TArray<FVector3f> Points;
		for (int32 Group = 0; Group < Sim->GetSimAsset()->Groups.Num(); ++Group)
		{
			TArray<FVector3f> Fed;
			if (Sim->GetFedPoints(Group, Fed))
			{
				for (const FVector3f& Point : Fed)
				{
					Points.Add(FVector3f(ToBody.TransformPosition(FVector(Point))));
				}
			}
		}
		TArray<float> Signed;
		TArray<FName> Bones;
		Secondary->ProbeSkin(Points, 3.f, Signed, Bones);
		int32 Near = 0, Inside = 0, Deep = 0;
		float Worst = 0.f;
		FName WorstBone;
		TMap<FName, int32> InsideBones;
		for (int32 Index = 0; Index < Signed.Num(); ++Index)
		{
			if (Signed[Index] >= BIG_NUMBER * 0.5f)
			{
				continue;
			}
			++Near;
			if (Signed[Index] < -0.3f)
			{
				++Inside;
				Deep += Signed[Index] < -1.f ? 1 : 0;
				InsideBones.FindOrAdd(Bones[Index])++;
				if (Signed[Index] < Worst)
				{
					Worst = Signed[Index];
					WorstBone = Bones[Index];
				}
			}
		}
		InsideBones.ValueSort([](int32 A, int32 B) { return A > B; });
		FString Histogram;
		int32 Shown = 0;
		for (const TPair<FName, int32>& Pair : InsideBones)
		{
			Histogram += FString::Printf(TEXT(" %s:%d"), *Pair.Key.ToString(), Pair.Value);
			if (++Shown >= 6)
			{
				break;
			}
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HAIR_PEN t=%.3f clip=%s ct=%.3f lift=%.2f slot=%s points=%d near=%d inside=%d deep=%d worst_cm=%.2f worst_bone=%s jumps=%d motion=%.1f/%.0f collisions=%d solve_ms=%.2f bones=%s"),
			GetWorld()->GetTimeSeconds(), *Clip, AnimTime, HopLiftNow, MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), Points.Num(), Near, Inside, Deep, Worst, *WorstBone.ToString(),
			Sim->GetStats().PoseJumps, Sim->GetStats().MotionSpeed, Sim->GetStats().MotionAcceleration, Sim->GetStats().Collisions, Sim->GetStats().SolveMs, *Histogram));
	}
}

namespace
{
	/** The matrices that take the face's reference pose to its bones' pose (a reference pose override set on the component counts, as the GPU skins with it) */
	TConstArrayView<FMatrix44f> FaceRefBasesInv(const USkinnedMeshComponent& Mesh)
	{
		const TArray<FMatrix44f>& FromAsset = Mesh.GetSkinnedAsset()->GetRefBasesInvMatrix();
		const FSkelMeshRefPoseOverride* Override = Mesh.GetRefPoseOverride().Get();
		return Override && Override->RefBasesInvMatrix.Num() == FromAsset.Num() ? MakeArrayView(Override->RefBasesInvMatrix) : MakeArrayView(FromAsset);
	}

	FIntVector CellOf(const FVector3f& Point, float Size)
	{
		return FIntVector(FMath::FloorToInt32(Point.X / Size), FMath::FloorToInt32(Point.Y / Size), FMath::FloorToInt32(Point.Z / Size));
	}

	/** Whether a point lies within Distance of one of the points hashed in cells of at least that size */
	bool IsNearHashed(const TMap<FIntVector, TArray<FVector3f>>& Hashed, float CellSize, const FVector3f& Point, float Distance)
	{
		const FIntVector Cell = CellOf(Point, CellSize);
		for (int32 X = -1; X <= 1; ++X)
		{
			for (int32 Y = -1; Y <= 1; ++Y)
			{
				for (int32 Z = -1; Z <= 1; ++Z)
				{
					if (const TArray<FVector3f>* In = Hashed.Find(Cell + FIntVector(X, Y, Z)))
					{
						for (const FVector3f& Other : *In)
						{
							if (FVector3f::DistSquared(Other, Point) < Distance * Distance)
							{
								return true;
							}
						}
					}
				}
			}
		}
		return false;
	}
}

bool AMwhLiveFace::GetFaceZone(const UMwhHairSimAsset* HairAsset, float RootClearance, TArray<int32>& OutVertices, TArray<FVector3f>& OutNormals) const
{
	OutVertices.Reset();
	OutNormals.Reset();
	const FSkeletalMeshRenderData* RenderData = FaceMesh ? FaceMesh->GetResourceForRendering() : nullptr;
	if (!FaceComponent || !RenderData || RenderData->LODRenderData.IsEmpty() || !FaceLods.IsValidIndex(0) || FaceWeightsLod0.Num() != FaceLods[0].Num())
	{
		return false;
	}
	const TArray<FVector3f>& Rest = FaceLods[0];
	const FSkeletalMeshLODRenderData& Lod = RenderData->LODRenderData[0];
	// the head's skin: the LOD's largest section (the others are the eyes, the teeth, the lashes and the like)
	const FSkelMeshRenderSection* Head = nullptr;
	for (const FSkelMeshRenderSection& Section : Lod.RenderSections)
	{
		Head = !Head || Section.NumVertices > Head->NumVertices ? &Section : Head;
	}
	const FRawStaticIndexBuffer16or32Interface* Indices = Lod.MultiSizeIndexContainer.IsIndexBufferValid() ? Lod.MultiSizeIndexContainer.GetIndexBuffer() : nullptr;
	if (!Head || !Indices || Indices->Num() == 0 || int32(Head->BaseVertexIndex + Head->NumVertices) > Rest.Num())
	{
		return false;
	}
	const int32 First = int32(Head->BaseVertexIndex), Count = int32(Head->NumVertices);
	// its normals at rest from its triangles (area weighted), turned out of the head as a whole
	TArray<FVector3f> Normals;
	Normals.Init(FVector3f::ZeroVector, Count);
	for (uint32 Triangle = 0; Triangle < Head->NumTriangles; ++Triangle)
	{
		const int32 Base = int32(Head->BaseIndex + Triangle * 3);
		if (Base + 2 >= Indices->Num())
		{
			break;
		}
		const int32 A = int32(Indices->Get(Base)) - First, B = int32(Indices->Get(Base + 1)) - First, C = int32(Indices->Get(Base + 2)) - First;
		if (A < 0 || B < 0 || C < 0 || A >= Count || B >= Count || C >= Count)
		{
			continue;
		}
		const FVector3f Normal = FVector3f::CrossProduct(Rest[First + B] - Rest[First + A], Rest[First + C] - Rest[First + A]);
		Normals[A] += Normal;
		Normals[B] += Normal;
		Normals[C] += Normal;
	}
	FVector3f Centre = FVector3f::ZeroVector;
	for (int32 Vertex = 0; Vertex < Count; ++Vertex)
	{
		Centre += Rest[First + Vertex] / float(Count);
	}
	double Outward = 0.0;
	for (int32 Vertex = 0; Vertex < Count; ++Vertex)
	{
		Outward += FVector3f::DotProduct(Normals[Vertex], Rest[First + Vertex] - Centre);
	}
	const float Sign = Outward < 0.0 ? -1.f : 1.f;
	// the hair's roots, in the face's space (every group's: one that is not simulated grows there too)
	const int32 HairSlot = int32(EMwhGroomSlot::Hair);
	const UGroomComponent* Groom = GroomComponents.IsValidIndex(HairSlot) ? GroomComponents[HairSlot].Get() : nullptr;
	const FTransform GroomToFace = Groom ? Groom->GetComponentTransform().GetRelativeTransform(FaceComponent->GetComponentTransform()) : FTransform::Identity;
	const float Clearance = FMath::Max(RootClearance, 0.f), RootCell = FMath::Max(Clearance, 0.5f);
	TMap<FIntVector, TArray<FVector3f>> Roots;
	if (HairAsset)
	{
		for (const FMwhHairSimGroup& Group : HairAsset->Groups)
		{
			for (int32 Curve = 0; Curve < Group.NumCurves && Group.CurveOffsets.IsValidIndex(Curve); ++Curve)
			{
				if (Group.RestPositions.IsValidIndex(Group.CurveOffsets[Curve]))
				{
					const FVector3f Root(GroomToFace.TransformPosition(FVector(Group.RestPositions[Group.CurveOffsets[Curve]])));
					Roots.FindOrAdd(CellOf(Root, RootCell)).Add(Root);
				}
			}
		}
	}
	// the skin the physics asset's bodies already are (the skull, the neck) is left to them
	TArray<FString> Skipped;
	CVarHairFaceSkipBones.GetValueOnGameThread().ParseIntoArray(Skipped, TEXT(";"));
	const FReferenceSkeleton& Skeleton = FaceMesh->GetRefSkeleton();
	TMap<int32, bool> SkippedBones;
	for (int32 Vertex = First; Vertex < First + Count; ++Vertex)
	{
		const FSkelMeshSkinWeightInfo& Weights = FaceWeightsLod0[Vertex];
		int32 Strongest = 0;
		for (int32 Influence = 1; Influence < MAX_TOTAL_INFLUENCES; ++Influence)
		{
			Strongest = Weights.Weights[Influence] > Weights.Weights[Strongest] ? Influence : Strongest;
		}
		const int32 Bone = Weights.Bones[Strongest];
		bool* Known = SkippedBones.Find(Bone);
		if (!Known)
		{
			const FString Name = Skeleton.IsValidIndex(Bone) ? Skeleton.GetBoneName(Bone).ToString() : FString();
			bool bSkip = Name.IsEmpty();
			for (const FString& Pattern : Skipped)
			{
				bSkip = bSkip || Name.MatchesWildcard(Pattern.TrimStartAndEnd(), ESearchCase::IgnoreCase);
			}
			Known = &SkippedBones.Add(Bone, bSkip);
		}
		const FVector3f Normal = Normals[Vertex - First].GetSafeNormal() * Sign;
		if (*Known || Normal.IsNearlyZero() || (Clearance > 0.f && IsNearHashed(Roots, RootCell, Rest[Vertex], Clearance)))
		{
			continue;
		}
		OutVertices.Add(Vertex);
		OutNormals.Add(Normal);
	}
	return true;
}

void AMwhLiveFace::BuildHairFaceSpheres(const UMwhHairSimAsset* HairAsset, TArray<FMwhHairSimBoneCapsule>& Out)
{
	if (CVarHairFace.GetValueOnGameThread() == 0)
	{
		return;
	}
	TArray<int32> Vertices;
	TArray<FVector3f> Normals;
	if (!GetFaceZone(HairAsset, HairFaceRootClearance, Vertices, Normals))
	{
		MwhPage::Line(TEXT("UE_RUN MWH_SEC_HAIR_FACE spheres=0 (the face has no rig's skin weights yet)"));
		return;
	}
	constexpr float Radius = HairFaceRadius, Spacing = HairFaceSpacing, Margin = HairFaceMargin, RestDepth = HairFaceRestDepth;
	const FReferenceSkeleton& Skeleton = FaceMesh->GetRefSkeleton();
	// Each sphere's surface is the skin at its point (plus the margin). Where the skin curves away faster than the sphere (the nose, the
	// lips, the chin's and the jaw's edges, the ears) a sphere that large would stand out of the skin beside its point and push hair
	// that rests there: it is made smaller until no skin about it lies deeper than the margin inside it. Points are kept Spacing apart,
	// less for smaller spheres (Spacing times radius over Radius), and each sphere is skinned as its vertex by its four strongest bones.
	constexpr float Tolerance = 0.2f;
	const float Smallest = FMath::Min(Radius, 0.8f);
	TMap<FIntVector, TArray<FVector3f>> Skin;
	for (const int32 Vertex : Vertices)
	{
		Skin.FindOrAdd(CellOf(FaceLods[0][Vertex], Radius)).Add(FaceLods[0][Vertex]);
	}
	auto FitRadius = [&](const FVector3f& Point, const FVector3f& Normal)
	{
		for (float Try = Radius; ; Try = FMath::Max(Try * 0.7f, Smallest))
		{
			const FVector3f Centre = Point - Normal * (Try - Margin);
			const float Inner = Try - Margin - Tolerance;
			if (Try <= Smallest || Inner <= 0.f || !IsNearHashed(Skin, Radius, Centre, Inner))
			{
				return Try;
			}
		}
	};
	TMap<FIntVector, TArray<FVector4f>> Kept;
	TMap<FName, int32> ByBone;
	int32 Made = 0, Smaller = 0;
	for (int32 Index = 0; Index < Vertices.Num(); ++Index)
	{
		const FVector3f& Point = FaceLods[0][Vertices[Index]];
		auto IsCovered = [&](float Own)
		{
			const FIntVector Cell = CellOf(Point, Spacing);
			for (int32 X = -1; X <= 1; ++X)
			{
				for (int32 Y = -1; Y <= 1; ++Y)
				{
					for (int32 Z = -1; Z <= 1; ++Z)
					{
						if (const TArray<FVector4f>* In = Kept.Find(Cell + FIntVector(X, Y, Z)))
						{
							for (const FVector4f& Other : *In)
							{
								const float Apart = Spacing * FMath::Max(Own, Other.W) / Radius;
								if (FVector3f::DistSquared(FVector3f(Other), Point) < Apart * Apart)
								{
									return true;
								}
							}
						}
					}
				}
			}
			return false;
		};
		if (IsCovered(Smallest))
		{
			continue;
		}
		const float Fitted = FitRadius(Point, Normals[Index]);
		if (IsCovered(Fitted))
		{
			continue;
		}
		const FSkelMeshSkinWeightInfo& Weights = FaceWeightsLod0[Vertices[Index]];
		TArray<TPair<int32, int32>, TInlineAllocator<MAX_TOTAL_INFLUENCES>> Influences;
		for (int32 Influence = 0; Influence < MAX_TOTAL_INFLUENCES; ++Influence)
		{
			if (Weights.Weights[Influence] > 0 && Skeleton.IsValidIndex(Weights.Bones[Influence]))
			{
				Influences.Add({ int32(Weights.Bones[Influence]), int32(Weights.Weights[Influence]) });
			}
		}
		if (Influences.IsEmpty())
		{
			continue;
		}
		Kept.FindOrAdd(CellOf(Point, Spacing)).Add(FVector4f(Point, Fitted));
		Smaller += Fitted < Radius ? 1 : 0;
		Influences.Sort([](const TPair<int32, int32>& A, const TPair<int32, int32>& B) { return A.Value > B.Value; });
		FMwhHairSimBoneCapsule& Sphere = Out.AddDefaulted_GetRef();
		Sphere.bOnTarget = true;
		Sphere.A = Sphere.B = Point - Normals[Index] * (Fitted - Margin);
		Sphere.Radius = Fitted;
		Sphere.RestDepth = RestDepth;
		for (int32 Influence = 0; Influence < Influences.Num() && Influence < int32(UE_ARRAY_COUNT(Sphere.TargetBones)); ++Influence)
		{
			Sphere.TargetBones[Influence] = Influences[Influence].Key;
			Sphere.TargetWeights[Influence] = float(Influences[Influence].Value);
		}
		Sphere.Bone = Skeleton.GetBoneName(Influences[0].Key);
		ByBone.FindOrAdd(Sphere.Bone)++;
		++Made;
	}
	ByBone.ValueSort([](int32 A, int32 B) { return A > B; });
	FString Bones;
	int32 Shown = 0;
	for (const TPair<FName, int32>& Pair : ByBone)
	{
		Bones += FString::Printf(TEXT(" %s:%d"), *Pair.Key.ToString(), Pair.Value);
		if (++Shown >= 10)
		{
			break;
		}
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEC_HAIR_FACE spheres=%d smaller=%d zone=%d radius=%.1f spacing=%.1f margin=%.2f rest_depth=%.1f bones:%s"), Made, Smaller, Vertices.Num(), Radius, Spacing, Margin,
		RestDepth, *Bones));
}

void AMwhLiveFace::TraceHairSwing(const FString& Clip)
{
	const int32 Slot = int32(EMwhGroomSlot::Hair);
	UMwhHairSimComponent* Sim = HairSimComponents.IsValidIndex(Slot) ? HairSimComponents[Slot].Get() : nullptr;
	const UMwhHairSimAsset* Asset = Sim ? Sim->GetSimAsset() : nullptr;
	if (!Asset || !GroomComponents.IsValidIndex(Slot) || !GroomComponents[Slot] || !GroomComponents[Slot]->IsVisible())
	{
		return;
	}
	const double Now = GetWorld()->GetTimeSeconds();
	const bool bNew = SwingAsset.Get() != Asset;
	if (bNew)
	{
		SwingAsset = Asset;
		SwingLast.Reset();
		SwingLast.SetNum(Asset->Groups.Num());
		SwingBand.Reset();
		SwingBand.SetNum(Asset->Groups.Num());
		// Above the ears: higher at rest than the lowest root by 35 % of the roots' height (between the nape's hairline and the crown, the ears' top lies about there)
		float Lowest = TNumericLimits<float>::Max(), Highest = -TNumericLimits<float>::Max();
		for (const FMwhHairSimGroup& Group : Asset->Groups)
		{
			for (int32 Curve = 0; Curve < Group.NumCurves && Group.CurveOffsets.IsValidIndex(Curve) && Group.RestPositions.IsValidIndex(Group.CurveOffsets[Curve]); ++Curve)
			{
				Lowest = FMath::Min(Lowest, Group.RestPositions[Group.CurveOffsets[Curve]].Z);
				Highest = FMath::Max(Highest, Group.RestPositions[Group.CurveOffsets[Curve]].Z);
			}
		}
		const float Ears = Lowest + 0.35f * (Highest - Lowest);
		for (int32 Group = 0; Group < Asset->Groups.Num(); ++Group)
		{
			const FMwhHairSimGroup& G = Asset->Groups[Group];
			TArray<uint8>& Band = SwingBand[Group];
			Band.SetNumZeroed(G.RestPositions.Num());
			for (int32 Point = 0; Point < G.RestPositions.Num(); ++Point)
			{
				Band[Point] = G.RestPositions[Point].Z >= Ears ? 1 : 0;
			}
			for (int32 Curve = 0; Curve < G.NumCurves && G.CurveOffsets.IsValidIndex(Curve + 1); ++Curve)
			{
				if (Band.IsValidIndex(G.CurveOffsets[Curve + 1] - 1))
				{
					Band[G.CurveOffsets[Curve + 1] - 1] |= 2;
				}
			}
			const FString Makeup = Sim->DescribeMakeup(Group);
			if (!Makeup.IsEmpty())
			{
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HAIR_MAKEUP item=%s %s"), *Asset->GetName(), *Makeup));
			}
		}
	}
	const float Dt = bNew || SwingTime <= 0.0 ? 0.f : float(Now - SwingTime);
	SwingTime = Now;
	TArray<float> Top, Low, Tip;
	double TopSpeed = 0.0, LowSpeed = 0.0, TipSpeed = 0.0;
	int32 Moving = 0;
	for (int32 Group = 0; Group < Asset->Groups.Num(); ++Group)
	{
		TArray<FVector3f> Fed, Kinematic;
		if (!Sim->GetFedPoints(Group, Fed) || !Sim->GetKinematicPoints(Group, Kinematic) || Fed.Num() != Kinematic.Num() || SwingBand[Group].Num() != Fed.Num())
		{
			continue;
		}
		TArray<FVector3f>& Last = SwingLast[Group];
		const bool bSpeed = Last.Num() == Fed.Num() && Dt > 0.f;
		TArray<FVector3f> Offsets;
		Offsets.SetNumUninitialized(Fed.Num());
		for (int32 Point = 0; Point < Fed.Num(); ++Point)
		{
			// the point's offset from where the head alone would carry it, and how fast that offset changes (the hair's own motion)
			Offsets[Point] = Fed[Point] - Kinematic[Point];
			const float Length = Offsets[Point].Size();
			const float Speed = bSpeed ? (Offsets[Point] - Last[Point]).Size() / Dt : 0.f;
			const uint8 Band = SwingBand[Group][Point];
			if (Band & 1)
			{
				Top.Add(Length);
				TopSpeed += Speed;
			}
			else
			{
				Low.Add(Length);
				LowSpeed += Speed;
			}
			if (Band & 2)
			{
				Tip.Add(Length);
				TipSpeed += Speed;
				Moving += Speed > 2.f ? 1 : 0;
			}
		}
		Last = MoveTemp(Offsets);
	}
	auto Mean = [](const TArray<float>& Values)
	{
		double Sum = 0.0;
		for (const float Value : Values)
		{
			Sum += Value;
		}
		return Values.IsEmpty() ? 0.0 : Sum / Values.Num();
	};
	auto P90 = [](TArray<float>& Values)
	{
		Values.Sort();
		return Values.IsEmpty() ? 0.f : Values[FMath::Min(Values.Num() - 1, Values.Num() * 9 / 10)];
	};
	auto PerPoint = [](double Sum, int32 Count) { return Count == 0 ? 0.0 : Sum / Count; };
	const double TopMean = Mean(Top), LowMean = Mean(Low), TipMean = Mean(Tip);
	const float TopP90 = P90(Top), LowP90 = P90(Low), TipP90 = P90(Tip);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HAIR_SWING t=%.3f clip=%s ct=%.3f item=%s dt=%.4f top_n=%d top_cm=%.3f top_p90=%.3f top_speed=%.2f low_n=%d low_cm=%.3f low_p90=%.3f ")
		TEXT("low_speed=%.2f tip_n=%d tip_cm=%.3f tip_p90=%.3f tip_speed=%.2f moving=%.3f solve_ms=%.2f"), Now, *Clip, AnimTime, *Asset->GetName(), Dt, Top.Num(), TopMean, TopP90,
		PerPoint(TopSpeed, Top.Num()), Low.Num(), LowMean, LowP90, PerPoint(LowSpeed, Low.Num()), Tip.Num(), TipMean, TipP90, PerPoint(TipSpeed, Tip.Num()),
		PerPoint(Moving, Tip.Num()), Sim->GetStats().SolveMs));
}

void AMwhLiveFace::TraceHairFace(const FString& Clip)
{
	const int32 Slot = int32(EMwhGroomSlot::Hair);
	UMwhHairSimComponent* Sim = HairSimComponents.IsValidIndex(Slot) ? HairSimComponents[Slot].Get() : nullptr;
	const UMwhHairSimAsset* Asset = Sim ? Sim->GetSimAsset() : nullptr;
	const UGroomComponent* Groom = GroomComponents.IsValidIndex(Slot) ? GroomComponents[Slot].Get() : nullptr;
	if (!Asset || !Groom || !Groom->IsVisible() || !FaceComponent || !FaceMesh)
	{
		return;
	}
	// the face's skin where the face spheres may lie (made again for another face, rig or hair)
	const FString Key = FString::Printf(TEXT("%s %u %s"), *Asset->GetPathName(), FaceSkinSerial, *CVarHairFaceSkipBones.GetValueOnGameThread());
	if (Key != FaceProbeKey)
	{
		FaceProbeKey = Key;
		GetFaceZone(Asset, HairFaceRootClearance, FaceProbeVertices, FaceProbeNormals);
	}
	if (FaceProbeVertices.IsEmpty())
	{
		return;
	}
	// that skin as the face's joints pose it now (linear blend skinning, as the GPU skins it; the correctives' morphs are not in it)
	const TConstArrayView<FMatrix44f> RefInverse = FaceRefBasesInv(*FaceComponent);
	const TArray<FTransform>& Bones = FaceComponent->GetComponentSpaceTransforms();
	constexpr float Cell = 1.f;
	TArray<FVector3f> Posed, PosedNormals;
	Posed.SetNumUninitialized(FaceProbeVertices.Num());
	PosedNormals.SetNumUninitialized(FaceProbeVertices.Num());
	TMap<FIntVector, TArray<int32>> Cells;
	FBox3f Zone(ForceInit);
	for (int32 Index = 0; Index < FaceProbeVertices.Num(); ++Index)
	{
		const FSkelMeshSkinWeightInfo& Weights = FaceWeightsLod0[FaceProbeVertices[Index]];
		const FVector3f& Rest = FaceLods[0][FaceProbeVertices[Index]];
		FVector3f Position = FVector3f::ZeroVector, Normal = FVector3f::ZeroVector;
		float Sum = 0.f;
		for (int32 Influence = 0; Influence < MAX_TOTAL_INFLUENCES; ++Influence)
		{
			const int32 Bone = Weights.Bones[Influence];
			if (Weights.Weights[Influence] > 0 && RefInverse.IsValidIndex(Bone) && Bones.IsValidIndex(Bone))
			{
				const FMatrix44f Skin = RefInverse[Bone] * FMatrix44f(Bones[Bone].ToMatrixWithScale());
				const float Weight = float(Weights.Weights[Influence]);
				Position += FVector3f(Skin.TransformPosition(Rest)) * Weight;
				Normal += FVector3f(Skin.TransformVector(FaceProbeNormals[Index])) * Weight;
				Sum += Weight;
			}
		}
		Posed[Index] = Sum > 0.f ? Position / Sum : Rest;
		PosedNormals[Index] = Normal.GetSafeNormal();
		Cells.FindOrAdd(CellOf(Posed[Index], Cell)).Add(Index);
		Zone += Posed[Index];
	}
	Zone = Zone.ExpandBy(1.5f);
	const FTransform GroomToFace = Groom->GetComponentTransform().GetRelativeTransform(FaceComponent->GetComponentTransform());
	int32 Points = 0, Near = 0, Inside = 0, Deep = 0;
	float Worst = 0.f;
	TMap<int32, int32> DeepByBone;
	for (int32 Group = 0; Group < Asset->Groups.Num(); ++Group)
	{
		TArray<FVector3f> Fed;
		if (!Sim->GetFedPoints(Group, Fed))
		{
			continue;
		}
		Points += Fed.Num();
		for (const FVector3f& GroomPoint : Fed)
		{
			const FVector3f Point(GroomToFace.TransformPosition(FVector(GroomPoint)));
			if (!Zone.IsInside(Point))
			{
				continue;
			}
			// the nearest skin vertex within 1.5 cm, and which side of the skin the point is on there
			const FIntVector Home = CellOf(Point, Cell);
			int32 Best = INDEX_NONE;
			float BestDistance = 1.5f * 1.5f;
			for (int32 X = -1; X <= 1; ++X)
			{
				for (int32 Y = -1; Y <= 1; ++Y)
				{
					for (int32 Z = -1; Z <= 1; ++Z)
					{
						if (const TArray<int32>* In = Cells.Find(Home + FIntVector(X, Y, Z)))
						{
							for (const int32 Index : *In)
							{
								const float Distance = FVector3f::DistSquared(Posed[Index], Point);
								if (Distance < BestDistance)
								{
									BestDistance = Distance;
									Best = Index;
								}
							}
						}
					}
				}
			}
			if (Best == INDEX_NONE)
			{
				continue;
			}
			++Near;
			const float Signed = FVector3f::DotProduct(Point - Posed[Best], PosedNormals[Best]);
			Inside += Signed < -0.2f ? 1 : 0;
			Deep += Signed < -0.5f ? 1 : 0;
			Worst = FMath::Min(Worst, Signed);
			if (Signed < -0.5f)
			{
				// where on the face: the joint that moves the nearest skin vertex most
				const FSkelMeshSkinWeightInfo& Weights = FaceWeightsLod0[FaceProbeVertices[Best]];
				int32 Main = 0;
				for (int32 Influence = 1; Influence < MAX_TOTAL_INFLUENCES; ++Influence)
				{
					Main = Weights.Weights[Influence] > Weights.Weights[Main] ? Influence : Main;
				}
				++DeepByBone.FindOrAdd(Weights.Bones[Main]);
			}
		}
	}
	DeepByBone.ValueSort(TGreater<int32>());
	FString Where;
	for (const TPair<int32, int32>& Pair : DeepByBone)
	{
		Where += FString::Printf(TEXT("%s%s:%d"), Where.IsEmpty() ? TEXT("") : TEXT(","), *FaceComponent->GetBoneName(Pair.Key).ToString(), Pair.Value);
		if (Where.Len() > 160)
		{
			break;
		}
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HAIR_FACE t=%.3f clip=%s ct=%.3f item=%s points=%d zone=%d near=%d inside=%d deep=%d worst_cm=%.2f solve_ms=%.2f deep_at=%s"),
		GetWorld()->GetTimeSeconds(), *Clip, AnimTime, *Asset->GetName(), Points, FaceProbeVertices.Num(), Near, Inside, Deep, Worst, Sim->GetStats().SolveMs,
		Where.IsEmpty() ? TEXT("-") : *Where));
}
