// The hair and the wardrobe of the live MetaHuman (AMwhLiveFace). Grooms: the Creator's grooms on the face, one groom
// component per slot, bound to the face mesh with the Creator's own binding (built against this mesh in the editor: the
// transfer from the groom's head mesh depends on the face's topology and UVs, not on its shape; the one part that depends on
// the face, its vertex normals at the roots, is written from the committed face by MwhGroomBinding as the Creator's binding
// built again after an edit holds it), so they follow every face and body edit and every rig through the face's skinning.
// Outfits: a size of the outfit (the one the Creator picks for the
// body), fitted to the body after every commit as the Creator's resize graph fits it (MwhOutfitFit: the outfit's RBF, the
// body's skin weights from the closest point on its surface, relaxed where the cloth's relax map says), a leader-pose follower
// of the body; the skin under it is culled with the outfit's hidden-face map. Everything is fetched when it is first worn,
// one fetch per slot at a time; an item that cannot be loaded is retried once, then what was worn before is put back.
// Simulation (H1): the grooms the Creator simulates are simulated by Epic's Niagara solver natively and by the MwhHairSim
// plugin's CPU solver where that one cannot run (the browser): a UMwhHairSimComponent per slot, fed the face as it is now.

#include "Algo/AnyOf.h"
#include "Algo/Count.h"
#include "ClothingAsset.h"
#include "Containers/BitArray.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StreamableManager.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "GroomAsset.h"
#include "GroomBindingAsset.h"
#include "GroomComponent.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhBodyAppearance.h"
#include "MwhBodyTypes.h"
#include "MwhFaceAppearance.h"
#include "MwhGroomBinding.h"
#include "MwhHairSimAsset.h"
#include "MwhHairSimComponent.h"
#include "MwhLiveFace.h"
#include "MwhLiveFaceMailbox.h"
#include "MwhMeshBuffers.h"
#include "MwhPage.h"
#include "MwhSecondaryComponent.h"
#include "MwhTextureStreaming.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "RenderingThread.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Rendering/SkinWeightVertexBuffer.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhWardrobe, Log, All);

using MwhLive::MaxOf;
using MwhLive::Median;
using MwhLive::MemoryLine;

namespace
{
	FStreamableManager& WardrobeStreamable()
	{
		static FStreamableManager Manager;
		return Manager;
	}

	TAutoConsoleVariable<bool> CVarRebindOnCommit(TEXT("mwh.Hair.RebindOnCommit"), false,
		TEXT("Set the grooms' bindings again after a committed face or body edit and after a rig, as the Creator's preview binds them "
			"again on release. Off by default: the one part of the binding data that changes with the face's shape, the roots' "
			"vertex normals, is written from the committed face (mwh.Hair.BindNormals, MwhGroomBinding), the hair follows the face "
			"through its skinning either way (Saved/P5/validate/rebind_web.jpg), and setting it again remakes every groom's GPU resources"));

	// The outfit fit's switches that stay console variables: the ones a committed script sets (Tools/garments/before_after.py: OwnSlots, HiddenFaces,
	// KeepLayers; Tools/p5_validate.ps1: HiddenFaces), the ones the docs' Remake sections set (Docs/CONTENT_ROUND.md: StretchBound, PoseFit, HideUv;
	// Docs/CYCLE1.md: the before-and-after switches of the armholes passes and their trace) and the checks' switches. The settled numbers are OutfitTuning,
	// below; the rounds' notes that tried other values name them by their names as console variables then.
	TAutoConsoleVariable<int32> CVarOutfitRelaxWeights(TEXT("mwh.Outfit.RelaxWeights"), -1,
		TEXT("Passes relaxing the transferred skin weights on the cloth's relax selection: -1 (default) the outfit's own, the Creator's "
			"resize graph's SmoothingIterations; 0 off; N passes"));

	TAutoConsoleVariable<bool> CVarOutfitTransferWeights(TEXT("mwh.Outfit.TransferWeights"), true,
		TEXT("The fitted outfit skins with the body's skin weights (from the closest point on the body), as the Creator's resize graph "
			"transfers them onto the outfit of a rigged MetaHuman; 0: the outfit's own weights"));

	TAutoConsoleVariable<int32> CVarOutfitCheckDump(TEXT("mwh.Outfit.CheckDump"), 0,
		TEXT("Checks: mwh.outfitcheck also writes the garment vertices more than 5 mm inside the posed body to Saved/MwhDumps/<tag>_inside.csv"));

	TAutoConsoleVariable<int32> CVarOutfitKeepLayers(TEXT("mwh.Outfit.KeepLayers"), 1,
		TEXT("The push of a garment off the body keeps the gap between layers of cloth that lie a few mm apart (a placket, a collar): a vertex goes out at "
			"least as far as the vertices under it in its column. Pushed one by one to the clearance the layers ended at one distance and the inner one "
			"showed through the outer (grey flecks along the Shirt's placket). 0: each vertex to the clearance on its own"));
	TAutoConsoleVariable<int32> CVarOutfitOwnSlots(TEXT("mwh.Outfit.OwnSlots"), 1,
		TEXT("The material slots an outfit names (UMwhOutfit::OwnWeightSlots: a legacy top) skin with the garment's own weights alone; 0: with the transferred "
			"and hybrid weights like the rest"));

	TAutoConsoleVariable<float> CVarOutfitStretchBound(TEXT("mwh.Outfit.StretchBound"), 3.f,
		TEXT("A legacy garment's weights may not tear the cloth in a pose (MwhOutfitFit::BoundWeightGradient): an edge may grow to this many times its length, counting the relative motion of "
			"the arm's, the leg's and the clavicle's bones (OutfitTuning::StretchArmCm, StretchLegCm, StretchClavCm) against the torso's; weights are smoothed only where an edge breaks that. 0: off"));

	TAutoConsoleVariable<int32> CVarOutfitPoseFit(TEXT("mwh.Outfit.PoseFit"), 0,
		TEXT("An experiment, off (Docs/CONTENT_ROUND.md, sleeves round: on no garment was it better in every pose). 1: a legacy garment's weights round the shoulders are made for the "
			"body's poses (MwhOutfitFit::FitWeightsToPoses, the poses of Content/MwhRig/OutfitPoses.bin): the ramp from the sleeve to the bodice as wide as the poses need, and the "
			"weights through the rig's rigid half-way joints, so the cloth turns round the shoulder and not through it"));
	TAutoConsoleVariable<int32> CVarOutfitPosedTangents(TEXT("mwh.Outfit.PosedTangents"), 1,
		TEXT("1: a legacy garment's normals and tangents are made from its posed triangles every frame (the skin cache's recompute pass, MwhMesh::SetPosedTangents). The skinned normals "
			"are the rest normals turned by each vertex's blended bone matrix; round an armhole with the arm overhead they point up to 180 degrees from the cloth's surface, and the lit "
			"cloth is drawn black there (the black shards of Docs/CONTENT_ROUND.md, sections 7 to 13; Docs/CYCLE1.md, \"Armholes and gates\"). 0: the skinned ones. Read when a garment is shown"));
	TAutoConsoleVariable<int32> CVarOutfitPoseCorrectives(TEXT("mwh.Outfit.PoseCorrectives"), 1,
		TEXT("1: a legacy garment's shape is corrected per pose while an arm is raised (MwhOutfitFit::MakePoseCorrectives; Docs/CYCLE1.md, \"Armholes and gates\"): in each baked pose of "
			"Content/MwhRig/OutfitPoses.bin with an arm up, the skinned cloth is smoothed where the pose crumples or tears it and pushed out of the posed body, the difference is kept as "
			"a move in the rest pose, and the moves are blended by where each upper arm points and written into the garment's position buffer. Made on a task after each fit. "
			"0: the skinned shape alone"));
	TAutoConsoleVariable<int32> CVarOutfitPoseCorrectiveSmooth(TEXT("mwh.Outfit.PoseCorrectiveSmooth"), 10,
		TEXT("Pose correctives: the smoothing's passes (0: the strained cloth is not smoothed)"));
	TAutoConsoleVariable<float> CVarOutfitPoseCorrectiveClearanceMm(TEXT("mwh.Outfit.PoseCorrectiveClearanceMm"), 14.f,
		TEXT("Pose correctives: how far outside the posed skin a raised arm's long sleeve is kept (mm; under 0: it is not pushed out of the body). The skin is the baked pose's: "
			"the live skin stands further out where the flesh moves, and a cloth triangle's middle lies nearer a round arm than its corners: with 4 and 8 mm skin showed "
			"through the sleeves of heavy bodies with the arms overhead, with 14 none"));
	TAutoConsoleVariable<float> CVarOutfitPoseCorrectiveCoherence(TEXT("mwh.Outfit.PoseCorrectiveCoherence"), 0.75f,
		TEXT("Pose correctives: where the pushes of neighbouring vertices point against each other (an armpit's hollow, between a thin arm's skin and the trunk's) the cloth is pushed "
			"less: the lowest dot product of a vertex's push direction with a pushed neighbour's, from this minus 0.5 (none of the push) to this (all of it). Taken for a thin body only "
			"(AMwhLiveFace::OutfitBodyThinness: the body's weight class), because in a heavy body the pushes there keep its flesh from showing through the cloth. 0: off"));
	TAutoConsoleVariable<int32> CVarOutfitPoseCorrectiveTrace(TEXT("mwh.Outfit.PoseCorrectiveTrace"), 0,
		TEXT("1: a line every second while a garment with pose correctives is worn (UE_RUN MWH_OUTFIT_CORRECTIVE_WRITES): the writes in that second, the game thread's time for "
			"one, and the highest angle of an upper arm from straight down in the trunk's frame"));
	TAutoConsoleVariable<FString> CVarOutfitHideUv(TEXT("mwh.Outfit.HideUv"), TEXT("Shirt/f_:0.890,0.600,0.920,0.780;Hoodie:0.190,0.200,0.230,0.230@up 0.970,0.120,1.000,0.170@up"),
		TEXT("Pieces of a garment that are never drawn: per garment (its name in the wardrobe, and the start of the size names it is for) rectangles (umin,vmin,umax,vmax) of the first UV channel; a UV island "
			"whose box has its centre in one is not drawn (a layer of the garment's cooked shape that lies in front of another one: Docs/CONTENT_ROUND.md, sections 12 and 13). Entries are separated by ';', rectangles of one garment by ' ': Name/SizePrefix:u0,v0,u1,v1 u0,v0,u1,v1; a rectangle ending in @up counts only while an arm is raised (the Hoodie's drawstrings, which stand above the collar then: every size of it has them at one place of the layout). Without /SizePrefix an entry is for every size"));

	TAutoConsoleVariable<int32> CVarOutfitMaxInfluences(TEXT("mwh.Outfit.MaxInfluences"), 0,
		TEXT("The fitted outfit's influences per vertex, the strongest kept: 0 (default): every one the fit gives (up to 12, the relaxed "
			"weights the Creator's cloth keeps; the skin-weight override holds them all: MwhMesh::SetWideSkinWeightOverride); N: only the N strongest. It was 8 while the sleeves' "
			"poke-through had another cause (the relax's selection map, OutfitTuning::bRelaxSelectionAsFactor); with that fixed, 12 gives the "
			"same frames as 8 (Docs/REVIEW1_FIXES.md)"));

	TAutoConsoleVariable<bool> CVarOutfitRecalculateNormals(TEXT("mwh.Outfit.RecalculateNormals"), true,
		TEXT("After the resize, the fitted outfit's normals and tangents are recalculated from its triangles, as the Creator's resize graph "
			"does (RecalculateNormals); 0 (checks): the cooked normals moved with the RBF"));

	TAutoConsoleVariable<bool> CVarOutfitHiddenFaces(TEXT("mwh.Outfit.HiddenFaces"), true,
		TEXT("The worn outfit's hidden-face maps cull the skin under it, as in the Creator's preview; 0 (checks): the skin stays"));

	/**
	 * The outfit fit's settled numbers and choices. Each was the console variable mwh.Outfit.<its name> while it was tuned: Docs/CONTENT_ROUND.md, Docs/CYCLE1.md
	 * and Docs/REVIEW1_FIXES.md name them so and say how each was found. A legacy garment is one that keeps a clearance (UMwhOutfit::ClearanceCm): cut for
	 * another body, resized by the RBF alone, skinned and not simulated. The lengths are in mm, as they were tuned, and made cm where they are used (x 0.1).
	 */
	namespace OutfitTuning
	{
		/** The relax's selection map as each vertex's factor (the engine's CorrectSkinWeights input bUseSelectionAsPerVertexFactor, which the Creator's frames
		 *  show it uses): the relax fades out towards the edge of the selected region. At full strength everywhere it pulled the cuff and the upper sleeve in
		 *  and let skin through (Docs/REVIEW1_FIXES.md) */
		constexpr bool bRelaxSelectionAsFactor = true;

		/** Hybrid weights (MwhOutfitFit::BlendWeights): a legacy garment skins with the body's weights, transferred from the closest point, up to
		 *  HybridNearMm from the body's surface, and with its own authored ones from HybridFarMm on (where it hangs away from it); a smooth step between */
		constexpr float HybridNearMm = 15.f;
		constexpr float HybridFarMm = 40.f;

		/** How far inside the body's surface (mm) a garment vertex still is pushed out to the clearance; deeper ones are left (the space between a sleeve and
		 *  the ribs). 40: the Shirt's tucked tail, which lay up to 4 cm in the body, comes out (15 left its hem in holes) */
		constexpr float ClearanceDepthMm = 40.f;
		/** Added to a legacy garment's clearance (mm): the body's skin moves out of its neutral shape in a pose (the rig's corrective joints, the soft tissue)
		 *  where the cloth, skinned with the same weights, does not. At 2.5 mm the breasts, the belly and the thighs showed through the cloth in a plain idle
		 *  pose, at 6 a heavy body's belly in a run; 12 and more made the inner layer of the Shirt's placket show as a grey strip (Docs/CONTENT_ROUND.md, fix7) */
		constexpr float PoseMarginMm = 8.f;
		/** More clearance (mm) where the body's skin is skinned to the shoulder and the arm (the armpit, the chest's side, the upper arm), times its share of
		 *  those bones' weights: with the arms raised the skin there moves out of its neutral shape the most, and a top showed it through as holes */
		constexpr float MobileExtraMm = 10.f;
		/** More clearance (mm) where the arm's and the torso's bones share the body's skin (the armpit, the chest's side: MwhOutfitFit::FMixedClearance). With
		 *  the arms raised the skin there bulges out through a garment cut and weighted for another body, a patch of the printed underwear or of skin the size of
		 *  a palm (Docs/CONTENT_ROUND.md, fix7); a share of the mobile bones' own on the whole upper arm gave puffed sleeves, and the clavicle's shoulder pads */
		constexpr float MixedExtraMm = 25.f;

		/** Layer keeping (MwhOutfitFit::FLayerRule; the switch is mwh.Outfit.KeepLayers): how far sideways a vertex under another may lie, the largest gap
		 *  between two layers and the smallest that makes two vertices two layers (mm), and how much of the vector between two vertices must lie along the
		 *  cloth's normal (0..1) for them to be two layers and not neighbours in a sheet */
		constexpr float LayerColumnMm = 7.f;
		constexpr float LayerReachMm = 20.f;
		constexpr float LayerMinGapMm = 1.2f;
		constexpr float LayerPerpendicular = 0.85f;
		/** The push of a legacy garment off the body, smoothed: the passes in which each vertex's displacement moves PushSmoothFactor of the way to the average
		 *  of its neighbours' (never less than the push it needs along its own direction). Where the body's closest points jump between its parts (the neck and
		 *  the shoulder, the toe) each vertex went out along another direction and the cloth crumpled (the Sweater's collar on a slim body, the Flats' toe cap) */
		constexpr int32 PushSmoothPasses = 8;
		constexpr float PushSmoothFactor = 0.5f;

		/** A legacy garment's own weights where they jump between neighbouring vertices (MwhOutfitFit::SmoothWeightJumps: the cloth bridges the armpit, the
		 *  waist or the crotch; with the arms raised the jump tore the sleeve and the bodice apart into slivers, Docs/CONTENT_ROUND.md, fix7): the passes that
		 *  make the jump a ramp, how much two neighbours' weights differ to make a jump (half their L1 distance, 0..1), the rings of vertices smoothed round
		 *  one, and how far a pass moves a vertex's weights to its neighbours' average (0..1). Only for the slots whose weights are the garment's own: the
		 *  inpainted weights are ramps already */
		constexpr int32 SmoothJumps = 20;
		constexpr float SmoothJumpThreshold = 0.35f;
		constexpr int32 SmoothJumpRings = 8;
		constexpr float SmoothJumpFactor = 0.8f;

		/** The bound on a legacy garment's weights (MwhOutfitFit::BoundWeightGradient; its switch and growth is mwh.Outfit.StretchBound): how far (cm) the
		 *  arm's skin moves relative to the torso's at the armpit and the shoulder when the arm goes overhead, the thigh's relative to the pelvis' at the
		 *  crotch and the hip when the leg is lifted, and the clavicle's relative to the torso's; and the most passes of the relaxation */
		constexpr float StretchArmCm = 30.f;
		constexpr float StretchLegCm = 25.f;
		constexpr float StretchClavCm = 10.f;
		constexpr int32 StretchPasses = 400;

		/** Inpainting a legacy garment's weights as Epic's Transfer Skin Weights node's default method, InpaintWeights, makes them (Abdrashitov et al., SIGGRAPH
		 *  Asia 2023; MwhOutfitFit::TransferWeightsInpaint), with the node's defaults: a vertex takes its closest point's weights when that point is within
		 *  InpaintRadiusPct of the garment's bounding box diagonal (percent) and the garment's normal there within InpaintNormalDeg of the body's, or of its
		 *  opposite (the node's LayeredMeshSupport: the inner layer of a placket or a hood); the others (the cloth that bridges the armpit, the crotch, hangs
		 *  away from the body) take weights interpolated smoothly across the cloth between them */
		constexpr float InpaintRadiusPct = 5.f;
		constexpr float InpaintNormalDeg = 30.f;
		constexpr bool bInpaintLayered = true;

		/** The pose-fitted weights of the mwh.Outfit.PoseFit experiment (MwhOutfitFit::FPoseFitSettings): the arm's motion may shorten an edge of the cloth to
		 *  1 - 1 / RampSlack of its length in a pose (1.5: to a third) and lengthen it by 1 / RampStretch of its length (0.5: to three times); how strongly a
		 *  vertex's weights stay near the ones it had */
		constexpr float PoseFitRampSlack = 1.5f;
		constexpr float PoseFitRampStretch = 0.5f;
		constexpr float PoseFitStay = 0.02f;

		/** Pose correctives (MwhOutfitFit::FPoseCorrectiveSettings): the upper arm's angle from straight down in the trunk's frame (degrees) from which a baked pose
		 *  gets a corrective; the poses under it are keys without one, an arm under it takes none, and the blend comes in over the next 10 degrees of its angle */
		constexpr float PoseCorrectiveFrom = 60.f;
		/** ... an edge the pose makes longer than this many times its length, or shorter than 1 over it, marks cloth to smooth */
		constexpr float PoseCorrectiveStrain = 1.6f;
		/** ... how far outside the posed skin a short sleeve is kept, one that ends before the elbow (mm): it hangs free round the arm, and held 14 mm off the
		 *  skin a T-shirt's sleeve folds between the arm and the trunk */
		constexpr float PoseCorrectiveShortMm = 4.f;
		/** ... on a long sleeve an edge of the arm's own cloth longer than this in the pose (mm) is also tested against the posed skin at its middle, and its
		 *  triangle at its own: a long triangle cuts under a round arm between corners that are clear of it (a spot of skin on the sleeve of a heavy body) */
		constexpr float PoseCorrectiveSampleMm = 20.f;

		/** The upper arm's angle from straight down (degrees) from which an arm counts as raised for the pieces of mwh.Outfit.HideUv that end in @up */
		constexpr float HideUvArmsFrom = 105.f;
	}

	TAutoConsoleVariable<FString> CVarTestFailLoad(TEXT("mwh.Test.FailLoad"), TEXT(""),
		TEXT("Checks: a groom or outfit whose name contains this text (or 'body') loads as if its download had failed; none: off"));

	/** The resize graph's TransferSkinWeights keeps this many influences (its MaxNumInfluences, Eight) */
	constexpr int32 TransferInfluences = 8;
	/** The bits of a garment triangle in FMwhOutfitFitResult::HiddenSides: never drawn, and not drawn while the left (bit 0) or the right (bit 1) arm is raised */
	constexpr uint8 HiddenAlways = 0x80;
	constexpr uint8 HiddenWhileAnArmIsUp = 0x03;
	/** The longest an outfit waits for its textures before it shows anyway (a texture pool too small for all of them) */
	constexpr double TextureWaitSeconds = 20.0;
	/** How long the panels and the viewport show that an item could not be loaded */
	constexpr double ErrorShownSeconds = 15.0;
	/** How long a fetched item's package load may stay unfinished once a download of the item's own files has failed meanwhile,
	 *  before it is given up as failed. In the browser a range the host refuses after its prefetch (a read past the prefetched
	 *  bytes) is not a failed package load: the engine's file reader tries each 256 KiB block ten times (about 6 s each, with the
	 *  IO worker's own retries) and goes on to the next, so the load would end only much later and its sign count on meanwhile.
	 *  Only failures of the files the item's prefetch read count (the data worker names the file of each failed download) */
	constexpr double StalledFetchSeconds = 8.0;
	/** A prefetch the data worker has not said a word about for this long is given up (the worker answers at least every 3 s,
	 *  queued or not, and stops a download that gets no byte for 20 s itself) */
	constexpr double PrefetchQuietSeconds = 30.0;

	/** Most urgent first: what the face shows at once (brows and lashes), the peach fuzz, the body and the outfit with facial hair,
	 *  then the hair. The body comes before the hair (S0): an outfit's size is picked by the body's shape, so a preset's body, then
	 *  its outfit size, is the longest chain of fetches and work, and a preset shows only once all its pieces are on (the hold).
	 *  The outfit itself is one small file; its size is fetched once the body is in, at the outfit's priority */
	int32 PrefetchPriority(int32 Slot)
	{
		switch (EMwhGroomSlot(Slot))
		{
		case EMwhGroomSlot::Eyebrows: return 0;
		case EMwhGroomSlot::Eyelashes: return 0;
		case EMwhGroomSlot::Peachfuzz: return 1;
		case EMwhGroomSlot::Mustache: return 2;
		case EMwhGroomSlot::Beard: return 2;
		default: return 3;
		}
	}
	constexpr int32 OutfitPrefetchPriority = 2;
	/** (MwhLiveBody.cpp's LoadBody fetches the body at this priority) */
	constexpr int32 BodyPrefetchPriority = 2;

	/** The engine's card generator names a groom's card atlases <groom>_CardsAtlas_<kind> */
	const TCHAR* CardAtlasName = TEXT("_CardsAtlas_");

	bool ShouldFail(const FString& Item)
	{
		const FString Fail = CVarTestFailLoad.GetValueOnGameThread();
		return !Fail.IsEmpty() && Fail != TEXT("none") && Item.Contains(Fail);
	}

	void SetMaterialValue(UMaterialInstanceDynamic* Mid, FName MaterialParam, EMwhMaterialParamType Type, const FMwhParamValue& Value)
	{
		switch (Type)
		{
		case EMwhMaterialParamType::Toggle:
			Mid->SetScalarParameterValue(MaterialParam, Value.Scalar > 0.5f ? 1.f : 0.f);
			break;
		case EMwhMaterialParamType::Scalar:
			Mid->SetScalarParameterValue(MaterialParam, Value.Scalar);
			break;
		case EMwhMaterialParamType::Vector:
			Mid->SetVectorParameterValue(MaterialParam, Value.Color);
			break;
		case EMwhMaterialParamType::Texture:
			if (UTexture* Texture = Cast<UTexture>(Value.Texture.ResolveObject()))
			{
				Mid->SetTextureParameterValue(MaterialParam, Texture);
			}
			break;
		}
	}

	/** Whether a parameter applies to a material slot (by its name or its index; neither listed: every slot) */
	bool AppliesTo(const FMwhMaterialParam& Param, int32 Index, FName SlotName)
	{
		if (Param.Slots.IsEmpty() && Param.SlotIndices.IsEmpty())
		{
			return true;
		}
		return Param.Slots.Contains(SlotName) || Param.SlotIndices.Contains(Index);
	}

	/** The materials of a mesh or groom as instances (made once; their parents are the asset's own materials) */
	UMaterialInstanceDynamic* InstanceOn(UObject* Outer, UMaterialInterface* Current, UMaterialInterface* AssetMaterial)
	{
		if (UMaterialInstanceDynamic* Mid = Cast<UMaterialInstanceDynamic>(Current))
		{
			if (Mid->Parent == AssetMaterial)
			{
				return Mid;
			}
		}
		return AssetMaterial ? UMaterialInstanceDynamic::Create(AssetMaterial, Outer) : nullptr;
	}

	/** Asks for every mip of the given textures (the streamer then streams them whatever the view needs); how many are not in.
	 *  A texture just loaded counts as not in until its resource is made and its first streaming state is known (before that
	 *  the engine's IsFullyStreamedIn says yes: an outfit showed flat and blurry on its first wear) */
	int32 RequestTextures(TConstArrayView<UTexture*> Textures, FString* FirstPending = nullptr)
	{
		int32 Pending = 0;
		for (UTexture* Texture : Textures)
		{
			UTexture2D* T = Cast<UTexture2D>(Texture);
			if (!T)
			{
				continue;
			}
			if (!T->GetResource())
			{
				if (FirstPending && Pending == 0)
				{
					*FirstPending = T->GetName() + TEXT(" (no resource yet)");
				}
				++Pending;
				continue;
			}
			if (T->IsStreamable())
			{
				T->SetForceMipLevelsToBeResident(30.f);
				// (every mip the resource can have, its optional ones too: the engine's IsFullyStreamedIn ensures when optional mips
				// are not in yet, which is just what is waited for here)
				const FStreamableRenderResourceState& S = T->GetStreamableResourceState();
				const bool bIn = !S.IsValid() || !S.bSupportsStreaming || int32(S.NumResidentLODs) >= int32(S.MaxNumLODs) - T->NumCinematicMipLevels;
				const bool bPendingHere = T->HasPendingInitOrStreaming() || !bIn;
				if (bPendingHere && FirstPending && Pending == 0)
				{
					// (which texture a wait waited for, and how far it is: the log's line when the wait ends)
					*FirstPending = FString::Printf(TEXT("%s %dx%d mips %d of %d%s"), *T->GetName(), T->GetSizeX(), T->GetSizeY(), int32(S.NumResidentLODs),
						int32(S.MaxNumLODs), T->HasPendingInitOrStreaming() ? TEXT(", streaming") : TEXT(""));
				}
				Pending += bPendingHere ? 1 : 0;
			}
		}
		return Pending;
	}

	/** A wardrobe item's set among the fetched or the failed ones (AMwhLiveFace::FetchedItems, FailedItems): per groom slot, then the outfits' (Slot INDEX_NONE);
	 *  null for no slot. Their FString keys match whatever the case, as the items' names do */
	template <typename SetType>
	SetType* ItemSet(SetType* Sets, int32 Slot)
	{
		return Slot == INDEX_NONE ? &Sets[MwhWardrobe::NumGroomSlots] : Slot >= 0 && Slot < MwhWardrobe::NumGroomSlots ? &Sets[Slot] : nullptr;
	}

	void MarkItem(TSet<FString>* Sets, int32 Slot, const FString& Item, bool bIn)
	{
		if (TSet<FString>* Set = ItemSet(Sets, Slot))
		{
			bIn ? void(Set->Add(Item)) : void(Set->Remove(Item));
		}
	}

	/** A groom slot as the messages name it ("hair", "peach fuzz") */
	FString SlotWord(int32 Slot)
	{
		return FName::NameToDisplayString(MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), false).ToLower();
	}

	/** An item as its tile names it (its own name where the tile has none) */
	const FString& TileName(const UMwhGroomLibrary* Library, const FString& Item)
	{
		const FMwhGroomItem* Def = Library ? Library->Find(Item) : nullptr;
		return Def && !Def->DisplayName.IsEmpty() ? Def->DisplayName : Item;
	}

	const FString& TileName(const UMwhOutfitLibrary* Library, const FString& Item)
	{
		const int32 Index = Library ? Library->IndexOf(Item) : INDEX_NONE;
		return Index != INDEX_NONE && !Library->Items[Index].DisplayName.IsEmpty() ? Library->Items[Index].DisplayName : Item;
	}

	/** A package load let go: the engine finishes reading the package, its delegate is not called */
	void CancelLoad(TSharedPtr<FStreamableHandle>& Load)
	{
		if (Load.IsValid())
		{
			Load->CancelHandle();
			Load.Reset();
		}
	}

	/** A cache by object without the entries whose object is gone */
	template <typename ObjectType, typename ValueType>
	void DropStale(TMap<TWeakObjectPtr<ObjectType>, ValueType>& Cache)
	{
		for (auto It = Cache.CreateIterator(); It; ++It)
		{
			if (!It.Key().IsValid())
			{
				It.RemoveCurrent();
			}
		}
	}

	/** Per bone of From, the bone of the same name in To (INDEX_NONE where To has none) */
	TArray<int32> BonesByName(const FReferenceSkeleton& From, const FReferenceSkeleton& To)
	{
		TArray<int32> Out;
		Out.SetNumUninitialized(From.GetRawBoneNum());
		for (int32 Bone = 0; Bone < From.GetRawBoneNum(); ++Bone)
		{
			Out[Bone] = To.FindRawBoneIndex(From.GetBoneName(Bone));
		}
		return Out;
	}

	/** Per bone of From, the bone of To of its name, or of its nearest ancestor's that To has (0, To's root, when none has) */
	TArray<int32> NearestBonesByName(const FReferenceSkeleton& From, const FReferenceSkeleton& To)
	{
		TArray<int32> Out;
		Out.SetNumUninitialized(From.GetRawBoneNum());
		for (int32 Bone = 0; Bone < From.GetRawBoneNum(); ++Bone)
		{
			int32 Walk = Bone, Found = INDEX_NONE;
			while (Walk != INDEX_NONE && Found == INDEX_NONE)
			{
				Found = To.FindRawBoneIndex(From.GetBoneName(Walk));
				Walk = From.GetRawParentIndex(Walk);
			}
			Out[Bone] = FMath::Max(Found, 0);
		}
		return Out;
	}

	/** Weight added to a vertex's weights on Bone (a bone it has: added to it) */
	void AddWeight(MwhOutfitFit::FWeights& W, int32 Bone, float Weight)
	{
		TPair<int32, float>* Same = W.FindByPredicate([Bone](const TPair<int32, float>& B) { return B.Key == Bone; });
		Same ? void(Same->Value += Weight) : void(W.Add({ Bone, Weight }));
	}

	/** A LOD's cooked skin weights per render vertex, each section's bones as BoneOf names them (0 for one it does not), summed per bone; bSorted: each
	 *  vertex's strongest first (ties: the lower bone) */
	void ReadSkinWeights(const FSkeletalMeshLODRenderData& Lod, const FSkinWeightVertexBuffer& Skin, TConstArrayView<int32> BoneOf, bool bSorted,
		TArray<MwhOutfitFit::FWeights>& Out)
	{
		Out.SetNum(Lod.GetNumVertices());
		for (const FSkelMeshRenderSection& Section : Lod.RenderSections)
		{
			for (uint32 V = Section.BaseVertexIndex; V < Section.BaseVertexIndex + Section.NumVertices && V < Lod.GetNumVertices(); ++V)
			{
				MwhOutfitFit::FWeights& W = Out[V];
				for (int32 I = 0; I < int32(Skin.GetMaxBoneInfluences()); ++I)
				{
					const uint16 Weight = Skin.GetBoneWeight(V, I);
					const int32 Local = Skin.GetBoneIndex(V, I);
					if (Weight > 0 && Section.BoneMap.IsValidIndex(Local))
					{
						AddWeight(W, BoneOf.IsValidIndex(Section.BoneMap[Local]) ? BoneOf[Section.BoneMap[Local]] : 0, Weight / 65535.f);
					}
				}
				if (bSorted)
				{
					W.Sort([](const TPair<int32, float>& A, const TPair<int32, float>& B) { return A.Value > B.Value || (A.Value == B.Value && A.Key < B.Key); });
				}
			}
		}
	}

	/** The weights' bones named again by Map (a bone Map does not have: 0) */
	void RemapBones(TArray<FSkelMeshSkinWeightInfo>& Weights, TConstArrayView<int32> Map)
	{
		for (FSkelMeshSkinWeightInfo& W : Weights)
		{
			for (int32 I = 0; I < MAX_TOTAL_INFLUENCES && W.Weights[I] > 0; ++I)
			{
				W.Bones[I] = Map.IsValidIndex(W.Bones[I]) ? Map[W.Bones[I]] : 0;
			}
		}
	}

	/** A test line (UE_RUN MWH_OUTFIT_WEIGHTS) of the outfit's LOD0 weights, the outfit mesh's bones (Ref): how much of the weight falls on bones the LOD's
	 *  sections do not skin with (they go to the bone the section has that is nearest in the skeleton: a helper or corrective joint's motion is then not
	 *  followed), how many vertices it gives more than 8 influences, and how much of their weight lies past the 8th and past what the LOD's vertex buffer
	 *  holds */
	void LogOutfitWeights(TConstArrayView<FSkelMeshSkinWeightInfo> Weights, const FSkeletalMeshLODRenderData& Lod, const FReferenceSkeleton& Ref, int32 MaxInfluencesSetting)
	{
		TSet<int32> Skinned;
		for (const FSkelMeshRenderSection& Section : Lod.RenderSections)
		{
			for (const FBoneIndexType Bone : Section.BoneMap)
			{
				Skinned.Add(Bone);
			}
		}
		double Total = 0.0, Moved = 0.0;
		TMap<int32, double> MovedByBone;
		for (const FSkelMeshSkinWeightInfo& W : Weights)
		{
			for (int32 I = 0; I < MAX_TOTAL_INFLUENCES && W.Weights[I] > 0; ++I)
			{
				Total += W.Weights[I];
				if (!Skinned.Contains(W.Bones[I]))
				{
					Moved += W.Weights[I];
					MovedByBone.FindOrAdd(W.Bones[I]) += W.Weights[I];
				}
			}
		}
		MovedByBone.ValueSort([](double A, double B) { return A > B; });
		FString Top;
		for (const TPair<int32, double>& B : MovedByBone)
		{
			if (Top.Len() < 300)
			{
				Top += FString::Printf(TEXT("%s:%.2f%% "), *Ref.GetBoneName(B.Key).ToString(), 100.0 * B.Value / FMath::Max(Total, 1.0));
			}
		}
		const int32 Held = int32(Lod.GetVertexBufferMaxBoneInfluences());
		int32 Over8 = 0, Most = 0;
		double Past8 = 0.0, PastHeld = 0.0;
		for (const FSkelMeshSkinWeightInfo& W : Weights)
		{
			int32 N = 0;
			for (int32 I = 0; I < MAX_TOTAL_INFLUENCES && W.Weights[I] > 0; ++I)
			{
				Past8 += I >= 8 ? W.Weights[I] : 0;
				PastHeld += I >= Held ? W.Weights[I] : 0;
				++N;
			}
			Over8 += N > 8 ? 1 : 0;
			Most = FMath::Max(Most, N);
		}
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_WEIGHTS lod0_section_bones=%d weight_on_unskinned_bones_pct=%.2f bones=%d lod0_buffer_influences=%d most_influences=%d vertices_over_8=%d weight_past_8_pct=%.3f weight_past_buffer_pct=%.3f max_influences_cvar=%d top=%ls",
			Skinned.Num(), 100.0 * Moved / FMath::Max(Total, 1.0), MovedByBone.Num(), Held, Most, Over8, 100.0 * Past8 / FMath::Max(Total, 1.0),
			100.0 * PastHeld / FMath::Max(Total, 1.0), MaxInfluencesSetting, *Top);
	}

	int32 RequestGroomTextures(UGroomComponent* Component)
	{
		TArray<UTexture*> Textures;
		TArray<UMaterialInterface*> Materials;
		Component->GetUsedMaterials(Materials);
		for (const UMaterialInterface* Material : Materials)
		{
			if (Material)
			{
				Material->GetUsedTextures(Textures);
			}
		}
		if (Component->bUseCards && Component->GroomAsset)
		{
			MwhStreaming::CardAtlases(Component->GroomAsset, Textures);
		}
		return RequestTextures(Textures);
	}

	int32 RequestMeshTextures(const USkeletalMesh* Mesh, FString* FirstPending = nullptr)
	{
		TArray<UTexture*> Textures;
		for (const FSkeletalMaterial& Slot : Mesh->GetMaterials())
		{
			if (Slot.MaterialInterface)
			{
				Slot.MaterialInterface->GetUsedTextures(Textures);
			}
		}
		return RequestTextures(Textures, FirstPending);
	}

	/** A LOD's triangles, if its index buffer keeps a CPU copy */
	bool ReadIndices(const USkeletalMesh* Mesh, int32 Lod, TArray<uint32>& Out)
	{
		const FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
		const FRawStaticIndexBuffer16or32Interface* Indices = RenderData && RenderData->LODRenderData.IsValidIndex(Lod)
			&& RenderData->LODRenderData[Lod].MultiSizeIndexContainer.IsIndexBufferValid() ? RenderData->LODRenderData[Lod].MultiSizeIndexContainer.GetIndexBuffer() : nullptr;
		Out.Reset();
		if (!Indices || Indices->Num() == 0)
		{
			return false;
		}
		Out.SetNumUninitialized(Indices->Num());
		for (int32 I = 0; I < Indices->Num(); ++I)
		{
			Out[I] = Indices->Get(I);
		}
		return true;
	}
}

/** One fit of the worn outfit size onto the body (its task's result) */
struct FMwhOutfitFitResult
{
	int32 Serial = 0;
	int32 Size = INDEX_NONE;
	TWeakObjectPtr<USkeletalMesh> Mesh;
	bool bOk = false;
	FString Error;
	TArray<TArray<FVector3f>> Positions;
	TArray<TArray<uint8>> Tangents;
	double SolveMs = 0.0;
	double DeformMs = 0.0;
	/** The skin weight transfer and its relaxation */
	double BodyMs = 0.0;
	float MaxMoveCm = 0.f;
	float MaxResidualCm = 0.f;
	int32 Relaxed = 0;
	/** LOD 0's vertices that mark a jump in the skin weights (MwhOutfitFit::SmoothWeightJumps) */
	int32 Smoothed = 0;
	/** The bound on the weights' gradient (MwhOutfitFit::BoundWeightGradient), LOD 0's */
	MwhOutfitFit::FStretchBoundStats Bounded;
	/** The weight inpainting (MwhOutfitFit::TransferWeightsInpaint): LOD 0's vertices, the ones that matched the body and the ones inpainted, the most
	 *  iterations a bone's solve took, and the time all LODs' took (ms) */
	MwhOutfitFit::FInpaintStats Inpaint;
	double InpaintMs = 0.0;
	/** The weights fitted to the poses (MwhOutfitFit::FitWeightsToPoses): LOD 0's counts, and the time all LODs' took (ms) */
	MwhOutfitFit::FPoseFitStats PoseFit;
	double PoseFitMs = 0.0;
	/** LOD 0's vertices that took their outer layer's weights (MwhOutfitFit::LockLayerWeights) */
	int32 LockedLayers = 0;
	/** Per LOD, per triangle: the bits of the triangles that are not drawn (mwh.Outfit.HideUv: bit 7, always; bits 0 and 1, while the left or the right arm is raised), and LOD 0's count */
	TArray<TArray<uint8>> HiddenSides;
	int32 HiddenTriangles = 0;
	int32 HideRectCount = 0;
	bool bHideUv = false;
	/** Per LOD, the body's skin weights at each vertex (body mesh bones; empty: not transferred) */
	TArray<TArray<FSkelMeshSkinWeightInfo>> Weights;
	/** The size's cloth (its clothing assets' simulation meshes) fitted with it (none: the size has no cloth) */
	TSharedPtr<FMwhOutfitClothFit> Cloth;
	/** What the pose correctives are made from after the fit (none: no correctives for this garment): the body's surface as the fit built it, the poses on this body, the
	 *  garment's surface, and the settings */
	TSharedPtr<const MwhOutfitFit::FBodySurface> Body;
	TSharedPtr<const MwhOutfitFit::FPoseSet> PoseSet;
	TSharedPtr<const MwhOutfitFit::FTopology> Topology;
	MwhOutfitFit::FPoseCorrectiveSettings CorrectiveSettings;
};

/** A fit's pose correctives, made on a task after it (AMwhLiveFace::LaunchOutfitCorrectives) */
struct FMwhOutfitCorrectiveResult
{
	int32 Serial = 0;
	TWeakObjectPtr<USkeletalMesh> Mesh;
	/** The fit's shape they are added to (per LOD), and the limbs they follow */
	TArray<TArray<FVector3f>> Positions;
	TArray<MwhOutfitFit::FPoseSet::FLimb> Limbs;
	MwhOutfitFit::FPoseCorrectives Correctives;
	double Ms = 0.0;
};

void AMwhLiveFace::InitWardrobe()
{
	GroomLibrary = Cast<UMwhGroomLibrary>(GroomLibraryPath.TryLoad());
	OutfitLibrary = Cast<UMwhOutfitLibrary>(OutfitLibraryPath.TryLoad());
	GroomSlots.SetNum(MwhWardrobe::NumGroomSlots);
	HairSimComponents.SetNum(MwhWardrobe::NumGroomSlots);
	Wardrobe.Grooms.SetNum(MwhWardrobe::NumGroomSlots);
	// a new character wears the Sports Set (no garment: its print on the skin, shown once the appearance is made: BeginPlay); None in
	// the Outfits takes it off
	Wardrobe.Outfit.Item = MwhUnderwear::SportsSetItem();
	for (UGroomComponent* Groom : GroomComponents)
	{
		Groom->SetVisibility(false);
	}
	// (in the browser: whether the page's data worker prefetches)
	MwhWebPrefetch::Init();
	UE_LOGF(LogMwhWardrobe, Display, "MWH wardrobe grooms=%d outfits=%d", GroomLibrary ? GroomLibrary->Items.Num() : -1,
		OutfitLibrary ? OutfitLibrary->Items.Num() : -1);
}

void AMwhLiveFace::SetWardrobeError(const FString& Text, TFunction<void()> Retry)
{
	WardrobeError = Text;
	WardrobeErrorAt = FPlatformTime::Seconds();
	WardrobeRetry = MoveTemp(Retry);
	++WardrobeRevision;
}

FString AMwhLiveFace::GetWardrobeError() const
{
	// (one with a Retry stays until it is retried or the visitor picks something else: SetGroom, SetOutfit)
	return !WardrobeError.IsEmpty() && (WardrobeRetry || FPlatformTime::Seconds() - WardrobeErrorAt < ErrorShownSeconds) ? WardrobeError : FString();
}

void AMwhLiveFace::ClearWardrobeFailure()
{
	if (WardrobeRetry)
	{
		WardrobeRetry = nullptr;
		WardrobeError.Reset();
		++WardrobeRevision;
	}
}

void AMwhLiveFace::RetryWardrobe()
{
	TFunction<void()> Retry = MoveTemp(WardrobeRetry);
	WardrobeRetry = nullptr;
	WardrobeError.Reset();
	++WardrobeRevision;
	if (Retry)
	{
		Retry();
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Grooms

void AMwhLiveFace::SetWardrobe(const FMwhWardrobeSettings& Settings)
{
	// (a preset's eyelash groom stays as it is, whatever its eyelash type: the Creator's collection keeps both)
	TGuardValue<bool> NoSync(bSyncingEyelashes, true);
	Wardrobe.bAlwaysUseHairCards = Settings.bAlwaysUseHairCards;
	Wardrobe.OutfitSize = Settings.OutfitSize;
	for (int32 Slot = 0; Slot < MwhWardrobe::NumGroomSlots; ++Slot)
	{
		const FMwhWornItem& Worn = Settings.Groom(EMwhGroomSlot(Slot));
		// A preset applies as one character: an item it changes goes at once (the new face wearing the previous preset's hair is
		// a wrong character); the new one shows when it is in, and if it cannot load the one before comes back
		const FMwhGroomItem* NewDef = GroomLibrary && GroomSlots.IsValidIndex(Slot) ? GroomLibrary->Find(Worn.Item) : nullptr;
		if (NewDef && !GroomSlots[Slot].Shown.IsEmpty() && GroomSlots[Slot].Shown != Worn.Item && !NewDef->Binding.Get())
		{
			GroomSlots[Slot].bHiddenForPreset = true;
		}
		SetGroom(EMwhGroomSlot(Slot), Worn.Item);
		Wardrobe.Groom(EMwhGroomSlot(Slot)).Values = Worn.Values;
		if (GroomSlots.IsValidIndex(Slot) && !GroomSlots[Slot].Shown.IsEmpty() && GroomSlots[Slot].Shown == Worn.Item)
		{
			ApplyGroomValues(Slot);
		}
	}
	SetOutfit(Settings.Outfit.Item);
	Wardrobe.Outfit.Values = Settings.Outfit.Values;
	ApplyOutfitValues();
	Wardrobe.bValid = true;
	if (Settings.bAlwaysUseHairCards != bCardsShown || (CardsWaitSince >= 0.0 && !Settings.bAlwaysUseHairCards))
	{
		SetAlwaysUseHairCards(Settings.bAlwaysUseHairCards);
	}
	UpdateEyelashCards();
}

void AMwhLiveFace::SetGroom(EMwhGroomSlot InSlot, const FString& Item)
{
	const int32 Slot = int32(InSlot);
	if (!GroomSlots.IsValidIndex(Slot))
	{
		return;
	}
	ClearWardrobeFailure();   // (a new pick: an earlier failure's message and Retry go)
	FGroomSlotState& State = GroomSlots[Slot];
	FMwhWornItem& Worn = Wardrobe.Groom(InSlot);
	Wardrobe.bValid = true;
	if (Worn.Item != Item)
	{
		// what is on screen (with its values) is put back if the new item cannot be loaded
		if (Worn.Item == State.Shown)
		{
			State.Before = Worn;
		}
		// a new item starts from its own values (the Creator keeps instance values per item)
		Worn.Item = Item;
		Worn.Values.Reset();
	}
	State.Retries = 0;
	// The Creator links the eyelash groom and the eyelash type: a groom picked in the wardrobe sets the type (the card
	// eyelashes' mask and the face's eyelash variant follow) and turns groom eyelashes on
	if (InSlot == EMwhGroomSlot::Eyelashes && !Item.IsEmpty() && GroomLibrary && !bSyncingEyelashes)
	{
		for (const TPair<uint8, FString>& Pair : GroomLibrary->EyelashTypeToItem)
		{
			FMwhEyelashesProperties& E = Look.HeadModelSettings.Eyelashes;
			if (Pair.Value.Equals(Item, ESearchCase::IgnoreCase) && (uint8(E.Type) != Pair.Key || !E.bEnableGrooms))
			{
				FMwhFaceLook NewLook = Look;
				NewLook.HeadModelSettings.Eyelashes.Type = EMwhEyelashesType(Pair.Key);
				NewLook.HeadModelSettings.Eyelashes.bEnableGrooms = true;
				TGuardValue<bool> NoSync(bSyncingEyelashes, true);
				SetLook(NewLook);
				break;
			}
		}
	}
	LoadGroom(Slot);
}

void AMwhLiveFace::LoadGroom(int32 Slot)
{
	FGroomSlotState& State = GroomSlots[Slot];
	const FString Item = Wardrobe.Groom(EMwhGroomSlot(Slot)).Item;
	const FMwhGroomItem* Def = GroomLibrary ? GroomLibrary->Find(Item) : nullptr;
	UGroomComponent* Component = GroomComponents[Slot];
	State.Loading.Reset();
	if (!Def)
	{
		if (!Item.IsEmpty())
		{
			UE_LOGF(LogMwhWardrobe, Warning, "MWH groom %ls is not in this build", *Item);
		}
		// (taken off at once, whatever is being fetched for the slot: that fetch is let go)
		StopGroomFetch(Slot);
		State.bHiddenForPreset = false;
		State.Shown.Reset();
		State.TexturesSince = -1.0;
		Component->SetGroomAsset(nullptr, nullptr);
		UpdateHairSim(Slot);
		KeepCardTexturesResident(Slot);
		Component->SetVisibility(false);
		UpdateEyelashCards();
		ApplyBakedGrooms();
		++WardrobeRevision;
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_GROOM slot=%ls item=none", MwhWardrobe::SlotName(EMwhGroomSlot(Slot)));
		return;
	}
	if (State.Shown == Item)
	{
		StopGroomFetch(Slot);
		if (State.bHiddenForPreset)
		{
			State.bHiddenForPreset = false;
			UpdateEyelashCards();
		}
		ApplyGroomValues(Slot);
		return;
	}
	if (State.InFlight == Item)
	{
		State.Loading = Item;
		return; // (already on its way)
	}
	State.Loading = Item;
	State.RequestedAt = FPlatformTime::Seconds();
	if (!State.InFlight.IsEmpty())
	{
		// a quick pick replaces the one being fetched: that one is let go (its prefetch's downloads stop; a package load the engine
		// has started cannot be stopped, but it is never shown and its groom data is never asked for) and this one is fetched now
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_GROOM_REPLACED slot=%ls item=%ls replaced=%ls", MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *Item, *State.InFlight);
		CancelLoad(State.Load);
		DropGroomPrefetch(Slot, true);
	}
	State.InFlight = Item;
	State.StalledSince = -1.0;
	if (StartGroomPrefetch(Slot, *Def))
	{
		State.bFetching = true;
		return;
	}
	StartGroomLoad(Slot);
}

int32 AMwhLiveFace::LetGoWardrobeFetches()
{
	int32 Count = 0;
	for (int32 Slot = 0; Slot < GroomSlots.Num(); ++Slot)
	{
		FGroomSlotState& State = GroomSlots[Slot];
		if (State.InFlight.IsEmpty())
		{
			continue;
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_GROOM_LET_GO slot=%s item=%s"), MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *State.InFlight));
		// (as a quick pick in the slot lets the one being fetched go: a package load the engine has started finishes, it is never shown)
		StopGroomFetch(Slot);
		State.Loading.Reset();
		++Count;
	}
	// the outfit's prefetch (its asset or a size); an asset load already started cannot be stopped and is looked at again when it is in
	if (bOutfitPrefetching)
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_LET_GO %s (picked over)"), *OutfitLoading));
		DropOutfitPrefetch(true);
		OutfitLoading.Reset();
		OutfitSizeLoading = INDEX_NONE;
		bOutfitFetching = false;
		++Count;
	}
	return Count;
}
bool AMwhLiveFace::StartGroomPrefetch(int32 Slot, const FMwhGroomItem& Def)
{
	FGroomSlotState& State = GroomSlots[Slot];
	if (!MwhWebPrefetch::IsAvailable() || Def.Binding.Get())
	{
		return false;   // natively, the stock data worker, or in memory already
	}
	// the groom's folder (binding, groom, cards and helmet meshes, its textures) and the textures its pipeline sets (the highlights
	// mask): what its package load and its first draw read. Its card atlases only in card mode, its baked face texture only when the
	// face shows it (each is streamed in when it is used; card mode fetches the atlases of every worn groom when it is turned on)
	MwhWebPrefetch::FSpec Spec;
	Spec.Folders.Add(MwhWebPrefetch::FolderOf(Def.Binding.ToSoftObjectPath()));
	for (const FMwhParamValue& Value : Def.InitialValues)
	{
		if (Value.Texture.IsValid())
		{
			Spec.Folders.AddUnique(MwhWebPrefetch::PackageOf(Value.Texture));
		}
	}
	if (!Wardrobe.bAlwaysUseHairCards)
	{
		Spec.Except.Add(CardAtlasName);
	}
	const int32 BakedFirstLod = Wardrobe.bAlwaysUseHairCards && Def.bTextureWithCards ? 0 : Def.TextureMinLod;
	if (!Def.BakedTexture.IsNull() && (BakedFirstLod > 0 || bGroomsHidden))
	{
		Spec.Except.Add(MwhWebPrefetch::PackageOf(Def.BakedTexture.ToSoftObjectPath()));
	}
	Spec.Label = FString::Printf(TEXT("%s %s"), MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *Def.Name);
	Spec.Priority = PrefetchPriority(Slot);
	State.Prefetch = MwhWebPrefetch::Start(Spec);
	if (!State.Prefetch)
	{
		return false;
	}
	State.bPrefetching = true;
	State.PrefetchLoaded = 0;
	State.PrefetchTotal = 0;
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_GROOM_PREFETCH slot=%ls item=%ls priority=%d %ls", MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *Def.Name,
		Spec.Priority, *MemoryLine());
	return true;
}

void AMwhLiveFace::DropGroomPrefetch(int32 Slot, bool bCancel)
{
	FGroomSlotState& State = GroomSlots[Slot];
	if (State.Prefetch)
	{
		bCancel ? MwhWebPrefetch::Cancel(State.Prefetch) : MwhWebPrefetch::Release(State.Prefetch);
	}
	State.Prefetch = 0;
	State.bPrefetching = false;
}

void AMwhLiveFace::StopGroomFetch(int32 Slot)
{
	FGroomSlotState& State = GroomSlots[Slot];
	CancelLoad(State.Load);
	DropGroomPrefetch(Slot, true);
	State.InFlight.Reset();
	State.bFetching = false;
}

void AMwhLiveFace::StartGroomLoad(int32 Slot)
{
	FGroomSlotState& State = GroomSlots[Slot];
	const FString Item = State.InFlight;
	const FMwhGroomItem* Def = GroomLibrary ? GroomLibrary->Find(Item) : nullptr;
	if (!Def)
	{
		return;
	}
	// the binding loads its groom (and the groom its materials, cards and helmet meshes); a texture the item's pipeline sets
	// (the highlights mask) loads with it
	TArray<FSoftObjectPath> Paths = { Def->Binding.ToSoftObjectPath() };
	for (const FMwhParamValue& Value : Def->InitialValues)
	{
		if (Value.Texture.IsValid())
		{
			Paths.AddUnique(Value.Texture);
		}
	}
	// where the CPU solver simulates the groom: its sim asset (in the groom's folder: the browser's prefetch has it already)
	if (UsesHairSimPlugin() && !Def->SimAsset.IsNull())
	{
		Paths.AddUnique(Def->SimAsset.ToSoftObjectPath());
	}
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_GROOM_LOAD slot=%ls item=%ls prefetched_ms=%.0f %ls", MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *Item,
		State.Prefetch ? (FPlatformTime::Seconds() - State.RequestedAt) * 1000.0 : -1.0, *MemoryLine());
	TWeakObjectPtr<AMwhLiveFace> Weak(this);
	State.Load = WardrobeStreamable().RequestAsyncLoad(Paths, FStreamableDelegate::CreateLambda([Weak, Slot, Item]()
		{
			AMwhLiveFace* Self = Weak.Get();
			if (Self && Self->GroomSlots.IsValidIndex(Slot) && Self->GroomSlots[Slot].InFlight == Item)
			{
				Self->ApplyGroom(Slot);
			}
		}), FStreamableManager::AsyncLoadHighPriority);
	const bool bLoading = State.Load.IsValid() && State.Load->IsLoadingInProgress();
	// (a prefetched item was a fetch: its sign's clock goes on)
	State.bFetching = bLoading || State.Prefetch != 0;
	State.FailuresAtLoad = State.Prefetch ? MwhWebPrefetch::Get(State.Prefetch).Failures : 0;
	State.StalledSince = -1.0;
	if (!bLoading)
	{
		// already in memory (the delegate may have run already: ApplyGroom does nothing then)
		ApplyGroom(Slot);
	}
}

void AMwhLiveFace::ApplyGroom(int32 Slot)
{
	FGroomSlotState& State = GroomSlots[Slot];
	if (State.InFlight.IsEmpty())
	{
		return;
	}
	const FString Item = State.InFlight;
	State.InFlight.Reset();
	State.Load.Reset();
	DropGroomPrefetch(Slot, false);
	// (the sign's clock: a fetch's textures continue its clock, an item in memory starts one for its textures)
	State.SignSince = State.bFetching ? State.RequestedAt : FPlatformTime::Seconds();
	State.bFetching = false;
	if (State.Loading != Item)
	{
		// another pick came while this one was fetched: that one now (none, or the item on screen: nothing to fetch)
		if (!State.Loading.IsEmpty())
		{
			LoadGroom(Slot);
		}
		return;
	}
	const FMwhGroomItem* Def = GroomLibrary ? GroomLibrary->Find(Item) : nullptr;
	UGroomBindingAsset* Binding = Def ? Def->Binding.Get() : nullptr;
	UGroomAsset* Groom = Binding && !ShouldFail(Item) ? Binding->GetGroom() : nullptr;
	if (!Groom)
	{
		OnGroomFailed(Slot, Item, Def ? TEXT("its download failed") : TEXT("it is not in this build"));
		return;
	}
	MarkItem(FetchedItems, Slot, Item, true);
	MarkItem(FailedItems, Slot, Item, false);
	State.Loading.Reset();
	State.Retries = 0;
	State.LoadMs = (FPlatformTime::Seconds() - State.RequestedAt) * 1000.0;
	UGroomComponent* Component = GroomComponents[Slot];
	Component->SetGroomAsset(Groom, Binding);
	if (Component->bUseCards != bCardsShown)
	{
		Component->SetUseCards(bCardsShown);
	}
	// the Creator's viewport at LOD0: the groom's level 0 (strands where the groom has them), its curve count still
	// following the screen size (the groom's auto LOD, as in the Creator)
	Component->SetForcedLOD(0);
	// one instance per material slot of the groom (the Creator's per-character instances)
	const TArray<FHairGroupsMaterial>& Materials = Groom->GetHairGroupsMaterials();
	for (int32 Index = 0; Index < Materials.Num(); ++Index)
	{
		if (UMaterialInstanceDynamic* Mid = InstanceOn(this, Component->GetMaterial(Index), Materials[Index].Material))
		{
			Component->SetMaterial(Index, Mid);
		}
	}
	State.Shown = Item;
	KeepCardTexturesResident(Slot);
	State.AppliedWorldTime = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	State.FirstFrameMs = -1.0;
	// its textures (the cards' atlases, the highlights mask) at full resolution: the sign stays up until they are in
	State.TexturesSince = FPlatformTime::Seconds();
	State.bHiddenForPreset = false;
	ApplyGroomValues(Slot);
	UpdateEyelashCards();
	ApplyBakedGrooms();
	// (after its visibility is set: a hidden groom is not simulated)
	UpdateHairSim(Slot);
	++WardrobeRevision;
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_GROOM slot=%ls item=%ls load_ms=%.0f curves=%d points=%d materials=%d cards=%d %ls",
		MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *Item, State.LoadMs, Def->Curves, Def->Points, Materials.Num(), bCardsShown ? 1 : 0,
		*MemoryLine());
}

void AMwhLiveFace::OnGroomFailed(int32 Slot, const FString& Item, const FString& Why)
{
	FGroomSlotState& State = GroomSlots[Slot];
	UE_LOGF(LogMwhWardrobe, Error, "UE_RUN MWH_GROOM_FAILED slot=%ls item=%ls retry=%d (%ls)", MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *Item,
		State.Retries, *Why);
	MarkItem(FailedItems, Slot, Item, true);
	++WardrobeRevision;
	if (State.Retries < 1)
	{
		// once more (a dropped connection)
		++State.Retries;
		State.Loading.Reset();
		LoadGroom(Slot);
		return;
	}
	// what the slot wore before comes back, and the panels say what happened
	State.Loading.Reset();
	State.Retries = 0;
	if (State.bHiddenForPreset)
	{
		State.bHiddenForPreset = false;
		UpdateEyelashCards();
	}
	FMwhWornItem& Worn = Wardrobe.Groom(EMwhGroomSlot(Slot));
	if (State.Before.Item == State.Shown)
	{
		Worn = State.Before;
	}
	else
	{
		Worn = FMwhWornItem();
		Worn.Item = State.Shown;
	}
	// (in plain words; the technical reason, Why, is in the log line above)
	SetWardrobeError(FString::Printf(TEXT("The %s \"%s\" could not be loaded: the download did not finish. What you had before is back. Check your connection, then press Retry."),
		*SlotWord(Slot), *TileName(GroomLibrary, Item)), [this, Slot, Item]() { SetGroom(EMwhGroomSlot(Slot), Item); });
}

void AMwhLiveFace::ApplyGroomValues(int32 Slot)
{
	UGroomComponent* Component = GroomComponents[Slot];
	const FMwhGroomItem* Def = GroomLibrary ? GroomLibrary->Find(GroomSlots[Slot].Shown) : nullptr;
	if (!Def || !Component->GroomAsset)
	{
		return;
	}
	const FMwhParamTable* Table = GroomLibrary->TableOf(*Def);
	const FMwhWornItem& Worn = Wardrobe.Groom(EMwhGroomSlot(Slot));
	const TArray<FName> SlotNames = Component->GetMaterialSlotNames();
	for (int32 Index = 0; Index < Component->GetNumMaterials(); ++Index)
	{
		UMaterialInstanceDynamic* Mid = Cast<UMaterialInstanceDynamic>(Component->GetMaterial(Index));
		if (!Mid)
		{
			continue;
		}
		// from the item's own values: what its pipeline sets first, then the instance's values on the slots they name
		Mid->ClearParameterValues();
		for (const FMwhParamValue& Value : Def->InitialValues)
		{
			SetMaterialValue(Mid, Value.Name, Value.Texture.IsValid() ? EMwhMaterialParamType::Texture : EMwhMaterialParamType::Scalar, Value);
		}
		if (!Table || Worn.Item != GroomSlots[Slot].Shown)
		{
			continue;
		}
		const FName SlotName = SlotNames.IsValidIndex(Index) ? SlotNames[Index] : NAME_None;
		for (const FMwhMaterialParam& Param : Table->Params)
		{
			const FMwhParamValue* Value = Worn.Find(Param.Name);
			if (Value && AppliesTo(Param, Index, SlotName))
			{
				SetMaterialValue(Mid, Param.MaterialParam, Param.Type, *Value);
			}
		}
	}
	// (its colours reach the face material too, where it is baked onto the face)
	if (Wardrobe.bValid)
	{
		ApplyBakedGrooms();
	}
}

void AMwhLiveFace::SetAlwaysUseHairCards(bool bCards)
{
	Wardrobe.bAlwaysUseHairCards = bCards;
	Wardrobe.bValid = true;
	if (CardsPrefetch)
	{
		MwhWebPrefetch::Cancel(CardsPrefetch);
		CardsPrefetch = 0;
	}
	if (!bCards)
	{
		CardsWaitSince = -1.0;
		SwitchCards(false);
		return;
	}
	// The cards wait for their atlases: fetched (in the browser, every worn groom's at once), then streamed in at full resolution,
	// while the strands stay; then every slot switches in one frame (TickCardMode). Cards on half-streamed atlases are blurry,
	// see-through quads
	CardsWaitSince = FPlatformTime::Seconds();
	MwhWebPrefetch::FSpec Spec;
	for (int32 Slot = 0; Slot < GroomComponents.Num() && GroomSlots.IsValidIndex(Slot); ++Slot)
	{
		const FMwhGroomItem* Def = GroomLibrary ? GroomLibrary->Find(GroomSlots[Slot].Shown) : nullptr;
		if (Def && GroomComponents[Slot]->GroomAsset)
		{
			Spec.Folders.Add(MwhWebPrefetch::FolderOf(Def->Binding.ToSoftObjectPath()));
			if (Def->bTextureWithCards && !Def->BakedTexture.IsNull())
			{
				Spec.Only.AddUnique(MwhWebPrefetch::PackageOf(Def->BakedTexture.ToSoftObjectPath()));
			}
			KeepCardTexturesResident(Slot, true);
		}
	}
	if (!Spec.Folders.IsEmpty())
	{
		Spec.Only.Add(CardAtlasName);
		Spec.Label = TEXT("card atlases");
		Spec.Priority = 0;
		CardsPrefetch = MwhWebPrefetch::Start(Spec);
	}
	++WardrobeRevision;
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_HAIR_CARDS_WAIT grooms=%d prefetch=%d", Spec.Folders.Num(), CardsPrefetch ? 1 : 0);
	TickCardMode();
}

void AMwhLiveFace::TickCardMode()
{
	if (CardsWaitSince < 0.0)
	{
		return;
	}
	const double Waited = FPlatformTime::Seconds() - CardsWaitSince;
	if (CardsPrefetch)
	{
		const MwhWebPrefetch::FStatus S = MwhWebPrefetch::Get(CardsPrefetch);
		if ((S.State == MwhWebPrefetch::EState::Sent || S.State == MwhWebPrefetch::EState::Running) && S.Quiet < PrefetchQuietSeconds && Waited < TextureWaitSeconds)
		{
			return;
		}
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_HAIR_CARDS_PREFETCHED state=%d bytes=%lld ms=%.0f", int32(S.State), S.Total, Waited * 1000.0);
		MwhWebPrefetch::Release(CardsPrefetch);
		CardsPrefetch = 0;
	}
	int32 Waiting = 0;
	for (int32 Slot = 0; Slot < GroomComponents.Num(); ++Slot)
	{
		if (const UGroomAsset* Groom = GroomComponents[Slot]->GroomAsset)
		{
			TArray<UTexture*> Textures;
			MwhStreaming::CardAtlases(Groom, Textures);
			Waiting += RequestTextures(Textures);
		}
	}
	if (Waiting > 0 && Waited < TextureWaitSeconds)
	{
		return;
	}
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_HAIR_CARDS_READY waited_ms=%.0f not_in=%d", Waited * 1000.0, Waiting);
	CardsWaitSince = -1.0;
	SwitchCards(true);
}

void AMwhLiveFace::SwitchCards(bool bCards)
{
	bCardsShown = bCards;
	for (int32 Slot = 0; Slot < GroomComponents.Num(); ++Slot)
	{
		UGroomComponent* Component = GroomComponents[Slot];
		if (Component->GroomAsset)
		{
			Component->SetUseCards(bCards);
			// (the cards' textures were waited for; any left to stream keep the sign up until they are in)
			if (GroomSlots.IsValidIndex(Slot))
			{
				KeepCardTexturesResident(Slot);
				GroomSlots[Slot].TexturesSince = FPlatformTime::Seconds();
				GroomSlots[Slot].SignSince = GroomSlots[Slot].TexturesSince;
			}
		}
		else if (GroomSlots.IsValidIndex(Slot))
		{
			KeepCardTexturesResident(Slot);
		}
	}
	UpdateEyelashCards();
	ApplyBakedGrooms();
	++WardrobeRevision;
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_HAIR_CARDS %d", bCards ? 1 : 0);
}

void AMwhLiveFace::KeepCardTexturesResident(int32 Slot, bool bForCardsComing)
{
	// A groom's cards draw with atlases the groom binds itself, which the texture streamer never sees on screen: while the
	// cards are drawn (or about to be) they are kept at full resolution (else they stay at their lowest mips: blurry,
	// see-through quads)
	FGroomSlotState& State = GroomSlots[Slot];
	for (const TWeakObjectPtr<UTexture2D>& Texture : State.ForcedTextures)
	{
		if (Texture.IsValid())
		{
			Texture->bForceMiplevelsToBeResident = false;
		}
	}
	State.ForcedTextures.Reset();
	UGroomComponent* Component = GroomComponents[Slot];
	if (Component->GroomAsset && (Component->bUseCards || bForCardsComing))
	{
		TArray<UTexture*> Textures;
		MwhStreaming::CardAtlases(Component->GroomAsset, Textures);
		for (UTexture* Texture : Textures)
		{
			if (UTexture2D* T = Cast<UTexture2D>(Texture))
			{
				T->bForceMiplevelsToBeResident = true;
				State.ForcedTextures.Add(T);
			}
		}
	}
}

void AMwhLiveFace::UpdateEyelashCards()
{
	// The Creator: the card eyelashes' lower LODs at opacity 0 while groom eyelashes are on, 1 with "Always Use Hair Cards",
	// which also takes the eyelash groom off. The card eyelashes' mask is the eyelash type's (the Creator's
	// GetEyelashesMask: a preset whose type is None, as Ada's, shows no card eyelashes in the Creator either)
	const bool bCards = bCardsShown;
	if (Appearance)
	{
		Appearance->SetEyelashCardOpacity(Look.HeadModelSettings.Eyelashes.bEnableGrooms && !bCards ? 0.f : 1.f);
	}
	for (int32 Slot = 0; Slot < GroomComponents.Num() && GroomSlots.IsValidIndex(Slot); ++Slot)
	{
		const bool bWorn = !GroomSlots[Slot].Shown.IsEmpty();
		const bool bHiddenByCards = Slot == int32(EMwhGroomSlot::Eyelashes) && bCards;
		const bool bHiddenByOption = Slot == int32(EMwhGroomSlot::Eyelashes) && !Look.HeadModelSettings.Eyelashes.bEnableGrooms;
		GroomComponents[Slot]->SetVisibility(bWorn && !bHiddenByCards && !bHiddenByOption && !bGroomsHidden && !GroomSlots[Slot].bHiddenForPreset);
	}
}

void AMwhLiveFace::SetGroomsHidden(bool bHide)
{
	if (bGroomsHidden == bHide)
	{
		return;
	}
	bGroomsHidden = bHide;
	UpdateEyelashCards();
	ApplyBakedGrooms();
	++WardrobeRevision;
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_GROOMS_HIDDEN %d", bHide ? 1 : 0);
}

void AMwhLiveFace::SetOutfitHidden(bool bHide)
{
	if (bOutfitHidden == bHide)
	{
		return;
	}
	bOutfitHidden = bHide;
	UpdateOutfitVisibility();
	// (the hair meets the garment while it shows)
	bHairCapsulesDirty = true;
	++WardrobeRevision;
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_HIDDEN %d", bHide ? 1 : 0);
}

void AMwhLiveFace::ApplyBakedGrooms()
{
	if (!Appearance || !GroomLibrary)
	{
		return;
	}
	// The Creator's groom pipeline on its preview face (SetFaceMaterialParameters, SetFaceMaterialParametersForLOD): a groom's
	// baked texture goes onto the face LODs from its GroomTextureMinLOD on, or from LOD 0 when hair cards are forced and its LOD
	// transition ends in a texture; with the grooms hidden, the default texture. The slot's colours (melanin, redness, whiteness,
	// dye; for hair also the regions, ombre and highlights) go on with it.
	for (int32 Slot = 0; Slot < GroomSlots.Num(); ++Slot)
	{
		FGroomSlotState& State = GroomSlots[Slot];
		const FString SlotName = MwhWardrobe::SlotName(EMwhGroomSlot(Slot));
		const FMwhGroomItem* Def = GroomLibrary->Find(State.Shown);
		UMwhFaceAppearance::FBakedGroom Baked;
		if (Def && !bGroomsHidden && !Def->BakedTexture.IsNull())
		{
			Baked.FirstLod = bCardsShown && Def->bTextureWithCards ? 0 : Def->TextureMinLod;
			// (fetched only when the face draws it: the viewport's face is at LOD 0)
			if (Baked.FirstLod <= 0)
			{
				Baked.Texture = Def->BakedTexture.Get();
				if (!Baked.Texture && State.BakedLoading != Def->Name)
				{
					State.BakedLoading = Def->Name;
					TWeakObjectPtr<AMwhLiveFace> Weak(this);
					State.BakedLoad = WardrobeStreamable().RequestAsyncLoad(Def->BakedTexture.ToSoftObjectPath(), FStreamableDelegate::CreateLambda([Weak]()
						{
							if (AMwhLiveFace* Self = Weak.Get())
							{
								Self->ApplyBakedGrooms();
							}
						}), FStreamableManager::AsyncLoadHighPriority);
				}
				if (Baked.Texture)
				{
					State.BakedLoading.Reset();
				}
			}
		}
		// The baked texture at full resolution while the face shows it (the texture streamer does not see that the face material
		// draws a texture set on it at run time), and on the face only once it is in: until then the face keeps what it showed
		UTexture2D* BakedNow = Cast<UTexture2D>(Baked.Texture);
		if (State.BakedForced.Get() != BakedNow)
		{
			if (State.BakedForced.IsValid())
			{
				State.BakedForced->bForceMiplevelsToBeResident = false;
			}
			State.BakedForced = BakedNow;
			State.BakedWaitSince = BakedNow ? FPlatformTime::Seconds() : -1.0;
			if (BakedNow)
			{
				BakedNow->bForceMiplevelsToBeResident = true;
			}
		}
		if (BakedNow && State.BakedWaitSince >= 0.0)
		{
			UTexture* One[] = { BakedNow };
			if (RequestTextures(One) > 0 && FPlatformTime::Seconds() - State.BakedWaitSince < TextureWaitSeconds)
			{
				continue;   // (TickWardrobe applies it once it is in)
			}
			UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_BAKED_GROOM_TEXTURE slot=%ls texture=%ls waited_ms=%.0f resident_mips=%d/%d", *SlotName, *BakedNow->GetName(),
				(FPlatformTime::Seconds() - State.BakedWaitSince) * 1000.0, BakedNow->GetNumResidentMips(), BakedNow->GetNumMips());
			State.BakedWaitSince = -1.0;
		}
		if (Def)
		{
			// (the values the groom shows: its instance values, else its own material's, so the face's baked texture takes the
			// strands' colour; a parameter the groom does not have leaves the face material's own value)
			auto Scalar = [this, Slot, &Baked](FName Param, FName Material)
			{
				FMwhParamValue V;
				GetWornParam(Slot, Param, V) ? void(Baked.Scalars.Add({ Material, V.Scalar })) : void(Baked.ScalarDefaults.Add(Material));
			};
			auto Vector = [this, Slot, &Baked](FName Param, FName Material)
			{
				FMwhParamValue V;
				GetWornParam(Slot, Param, V) ? void(Baked.Vectors.Add({ Material, V.Color })) : void(Baked.VectorDefaults.Add(Material));
			};
			Scalar(TEXT("Melanin"), *(SlotName + TEXT("Melanin")));
			Scalar(TEXT("Redness"), *(SlotName + TEXT("Redness")));
			Scalar(TEXT("Whiteness"), *(SlotName + TEXT("WhiteAmount")));
			Vector(TEXT("DyeColor"), *(SlotName + TEXT("DyeColor")));
			if (Slot == int32(EMwhGroomSlot::Hair))
			{
				Scalar(TEXT("bUseRegions"), TEXT("Region"));
				Vector(TEXT("RegionsColor"), TEXT("RegionhairDye"));
				Scalar(TEXT("RegionsU"), TEXT("RegionMelanin"));
				Scalar(TEXT("RegionsV"), TEXT("RegionRedness"));
				Scalar(TEXT("bUseOmbre"), TEXT("Ombre"));
				Vector(TEXT("OmbreColor"), TEXT("OmbrehairDye"));
				Scalar(TEXT("OmbreU"), TEXT("OmbreMelanin"));
				Scalar(TEXT("OmbreV"), TEXT("OmbreRedness"));
				Scalar(TEXT("OmbreShift"), TEXT("OmbreShift"));
				Scalar(TEXT("OmbreContrast"), TEXT("OmbreContrast"));
				Scalar(TEXT("OmbreIntensity"), TEXT("OmbreIntensity"));
				Scalar(TEXT("bUseHighlights"), TEXT("Highlights"));
				Vector(TEXT("HighlightsColor"), TEXT("HighlightshairDye"));
				Scalar(TEXT("HighlightsU"), TEXT("HighlightsMelanin"));
				Scalar(TEXT("HighlightsV"), TEXT("HighlightsRedness"));
				Scalar(TEXT("HighlightsBlending"), TEXT("HighlightsBlending"));
				Scalar(TEXT("HighlightsIntensity"), TEXT("HighlightsIntensity"));
				Scalar(TEXT("HighlightsVariation"), TEXT("HighlightsVariationNumber"));
				UTexture* Mask = nullptr;
				for (const FMwhParamValue& V : Def->InitialValues)
				{
					if (V.Name == TEXT("HighlightsRootDistance"))
					{
						Baked.Scalars.Add({ TEXT("HighlightsRootDistance"), V.Scalar });
					}
					else if (V.Name == TEXT("HighlightsMask"))
					{
						Mask = Cast<UTexture>(V.Texture.ResolveObject());
					}
				}
				Baked.Textures.Add({ TEXT("HighlightsMask"), Mask });
			}
			Baked.Scalars.Add({ TEXT("ShowBakedGroomTextures"), 1.f });
		}
		const bool bSet = Appearance->SetBakedGroom(SlotName, Baked);
		const FString Shown = Baked.Texture ? Def->Name : FString();
		if (bSet && Shown != State.BakedShown)
		{
			State.BakedShown = Shown;
			UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_BAKED_GROOM slot=%ls item=%ls texture=%ls first_lod=%d", *SlotName, State.Shown.IsEmpty() ? TEXT("none") : *State.Shown,
				Baked.Texture ? *Baked.Texture->GetName() : TEXT("default"), Baked.FirstLod);
		}
	}
}

void AMwhLiveFace::SetClayForDrag(bool bClay)
{
	if (bClayForDrag == bClay)
	{
		return;
	}
	bClayForDrag = bClay;
	if (Appearance)
	{
		Appearance->SetClay(bClay);
	}
	if (BodyAppearance)
	{
		BodyAppearance->SetClay(bClay);
	}
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_CLAY %d", bClay ? 1 : 0);
}

void AMwhLiveFace::SetClayPreview(bool bOn)
{
	bClayPreview = bOn;
	SetClayForDrag((bOutfitHeldForDrag && WornOutfit != nullptr) || bClayPreview);
}

void AMwhLiveFace::SetTopologyPreview(bool bOn)
{
	bTopologyPreview = bOn;
	if (Appearance)
	{
		Appearance->SetTopology(bOn);
	}
	if (BodyAppearance)
	{
		BodyAppearance->SetTopology(bOn);
	}
}

void AMwhLiveFace::GetBoneSegments(TArray<TPair<FVector, FVector>>& Out, bool bBody, bool bFace) const
{
	for (const USkeletalMeshComponent* Component : { BodyComponent.Get(), FaceComponent.Get() })
	{
		const USkeletalMesh* Mesh = Component ? Component->GetSkeletalMeshAsset() : nullptr;
		if (!Mesh || !Component->IsVisible() || (Component == BodyComponent.Get() ? !bBody : !bFace))
		{
			continue;
		}
		const FReferenceSkeleton& Skeleton = Mesh->GetRefSkeleton();
		const TArray<FTransform>& Pose = Component->GetComponentSpaceTransforms();
		const FTransform& ToWorld = Component->GetComponentTransform();
		// The face skeleton carries the body's chain from the root and the pelvis up to the head (the face mesh follows the body's pose): its
		// bones are the facial rig's, which hang from the head bone. Only those are the face's; drawing the chain draws a line from the head
		// down to the root at the feet through the whole body (round 5's finding)
		const bool bFaceOnly = Component != BodyComponent.Get();
		TBitArray<> UnderHead(false, Skeleton.GetNum());
		if (bFaceOnly)
		{
			const int32 Head = Skeleton.FindBoneIndex(TEXT("head"));
			for (int32 Bone = 0; Bone < Skeleton.GetNum(); ++Bone)
			{
				const int32 Parent = Skeleton.GetParentIndex(Bone);
				UnderHead[Bone] = Head != INDEX_NONE && Parent != INDEX_NONE && (Parent == Head || UnderHead[Parent]);
			}
		}
		// A facial bone that the pose leaves unevaluated sits at the component's origin (the feet): its place is then the head's pose carrying
		// the bone's rest place relative to the head, which is where the unposed face has it
		const int32 HeadBone = bFaceOnly ? Skeleton.FindBoneIndex(TEXT("head")) : INDEX_NONE;
		TArray<FTransform> Rest;
		if (HeadBone != INDEX_NONE && HeadBone < Pose.Num())
		{
			const TArray<FTransform>& RefPose = Skeleton.GetRefBonePose();
			Rest.SetNum(Skeleton.GetNum());
			for (int32 Bone = 0; Bone < Skeleton.GetNum(); ++Bone)
			{
				const int32 Parent = Skeleton.GetParentIndex(Bone);
				Rest[Bone] = Parent == INDEX_NONE ? RefPose[Bone] : RefPose[Bone] * Rest[Parent];
			}
		}
		auto PlaceOf = [&](int32 Bone) -> FVector
		{
			const FVector Evaluated = Pose[Bone].GetLocation();
			if (!Rest.IsEmpty() && FVector::DistSquared(Evaluated, Pose[HeadBone].GetLocation()) > 60.0 * 60.0)
			{
				return (Rest[Bone] * Rest[HeadBone].Inverse() * Pose[HeadBone]).GetLocation();
			}
			return Evaluated;
		};
		for (int32 Bone = 1; Bone < Skeleton.GetNum() && Bone < Pose.Num(); ++Bone)
		{
			if (bFaceOnly && !UnderHead[Bone])
			{
				continue;
			}
			const int32 Parent = Skeleton.GetParentIndex(Bone);
			if (Parent >= 0 && Parent < Pose.Num())
			{
				Out.Add({ ToWorld.TransformPosition(PlaceOf(Parent)), ToWorld.TransformPosition(PlaceOf(Bone)) });
			}
		}
	}
}

AMwhLiveFace::EItemState AMwhLiveFace::GetItemState(int32 Slot, const FString& Item) const
{
	if (Item.IsEmpty())
	{
		return EItemState::None;
	}
	if (Slot == INDEX_NONE)
	{
		if (MwhUnderwear::IsSportsSetItem(Item))
		{
			return Wardrobe.Outfit.Item.Equals(Item, ESearchCase::IgnoreCase) ? EItemState::Worn : EItemState::None;
		}
		if (ShownOutfit && ShownOutfit->Name.Equals(Item, ESearchCase::IgnoreCase) && Wardrobe.Outfit.Item.Equals(Item, ESearchCase::IgnoreCase))
		{
			return EItemState::Worn;
		}
		if (Wardrobe.Outfit.Item.Equals(Item, ESearchCase::IgnoreCase) && IsWardrobeLoading())
		{
			return EItemState::Loading;
		}
	}
	else if (GroomSlots.IsValidIndex(Slot))
	{
		const FGroomSlotState& State = GroomSlots[Slot];
		if (State.Shown == Item && Wardrobe.Groom(EMwhGroomSlot(Slot)).Item == Item)
		{
			return EItemState::Worn;
		}
		if (State.InFlight == Item || State.Loading == Item)
		{
			return EItemState::Loading;
		}
	}
	const TSet<FString>* Failed = ItemSet(FailedItems, Slot);
	const TSet<FString>* Fetched = ItemSet(FetchedItems, Slot);
	return Failed && Failed->Contains(Item) ? EItemState::Failed : Fetched && Fetched->Contains(Item) ? EItemState::Fetched : EItemState::None;
}

FString AMwhLiveFace::GetCardModeNote() const
{
	if (!Wardrobe.bAlwaysUseHairCards || !GroomLibrary)
	{
		return FString();
	}
	// what the Creator shows for a worn groom without cards when cards are forced: its baked texture on the face (a groom whose
	// LOD transition ends in a texture), the card eyelashes for the eyelash groom, else nothing
	TArray<FString> OnFace, Gone;
	for (int32 Slot = 0; Slot < GroomSlots.Num(); ++Slot)
	{
		const FMwhGroomItem* Def = GroomLibrary->Find(GroomSlots[Slot].Shown);
		if (!Def || Def->bHasCards || Slot == int32(EMwhGroomSlot::Eyelashes))
		{
			continue;
		}
		const FString Name = Def->DisplayName.IsEmpty() ? Def->Name : Def->DisplayName;
		(!Def->BakedTexture.IsNull() && Def->bTextureWithCards ? OnFace : Gone).Add(Name);
	}
	FString Note;
	if (!OnFace.IsEmpty())
	{
		Note += FString::Printf(TEXT("%s %s no hair cards: drawn as a texture on the skin, as in the Creator. "), *FString::Join(OnFace, TEXT(", ")),
			OnFace.Num() == 1 ? TEXT("has") : TEXT("have"));
	}
	if (!Gone.IsEmpty())
	{
		Note += FString::Printf(TEXT("%s %s no hair cards: not drawn with cards on, as in the Creator."), *FString::Join(Gone, TEXT(", ")),
			Gone.Num() == 1 ? TEXT("has") : TEXT("have"));
	}
	return Note.TrimEnd();
}

void AMwhLiveFace::RebindGrooms()
{
	if (!CVarRebindOnCommit.GetValueOnGameThread())
	{
		return;
	}
	// The Creator builds a new binding against its preview face after an edit. The binding's data depends on the groom's
	// head mesh and the face's topology and UVs only, so here the same binding is set again: the groom's resources are made
	// afresh on the face as it is now
	const double Start = FPlatformTime::Seconds();
	int32 Bound = 0;
	for (int32 Slot = 0; Slot < GroomComponents.Num(); ++Slot)
	{
		UGroomComponent* Component = GroomComponents[Slot];
		if (Component->GroomAsset && Component->BindingAsset)
		{
			Component->SetBindingAsset(Component->BindingAsset);
			++Bound;
		}
	}
	if (Bound > 0)
	{
		RebindMs.Add((FPlatformTime::Seconds() - Start) * 1000.0);
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_REBIND grooms=%d ms=%.2f", Bound, RebindMs.Last());
	}
}

void AMwhLiveFace::SetWornParam(int32 Slot, const FMwhParamValue& Value)
{
	Wardrobe.bValid = true;
	if (Slot == INDEX_NONE)
	{
		Wardrobe.Outfit.Set(Value);
		ApplyOutfitValues();
		return;
	}
	if (!GroomSlots.IsValidIndex(Slot))
	{
		return;
	}
	Wardrobe.Groom(EMwhGroomSlot(Slot)).Set(Value);
	ApplyGroomValues(Slot);
}

const FMwhParamTable* AMwhLiveFace::GetWornParamTable(int32 Slot) const
{
	if (Slot == INDEX_NONE)
	{
		// (the outfit on screen, once it is the one worn: another one being fetched shows its parameters when it is on)
		return ShownOutfit && ShownOutfit == WornOutfit && OutfitComponent->GetSkeletalMeshAsset() ? &ShownOutfit->Params : nullptr;
	}
	const FMwhGroomItem* Def = GroomLibrary && GroomSlots.IsValidIndex(Slot) ? GroomLibrary->Find(GroomSlots[Slot].Shown) : nullptr;
	return Def && Wardrobe.Groom(EMwhGroomSlot(Slot)).Item == GroomSlots[Slot].Shown ? GroomLibrary->TableOf(*Def) : nullptr;
}

bool AMwhLiveFace::GetWornParam(int32 Slot, FName Name, FMwhParamValue& Out) const
{
	const FMwhParamTable* Table = GetWornParamTable(Slot);
	const FMwhMaterialParam* Param = Table ? Table->Params.FindByPredicate([Name](const FMwhMaterialParam& P) { return P.Name == Name; }) : nullptr;
	if (!Param)
	{
		return false;
	}
	const FMwhWornItem& Worn = Slot == INDEX_NONE ? Wardrobe.Outfit : Wardrobe.Groom(EMwhGroomSlot(Slot));
	if (const FMwhParamValue* Value = Worn.Find(Name))
	{
		Out = *Value;
		return true;
	}
	// the item's own value: its material's (on the first slot the parameter applies to)
	Out = FMwhParamValue();
	Out.Name = Name;
	UMeshComponent* Component = Slot == INDEX_NONE ? static_cast<UMeshComponent*>(OutfitComponent) : static_cast<UMeshComponent*>(GroomComponents[Slot]);
	const TArray<FName> SlotNames = Component->GetMaterialSlotNames();
	for (int32 Index = 0; Index < Component->GetNumMaterials(); ++Index)
	{
		UMaterialInterface* Material = Component->GetMaterial(Index);
		if (!Material || !AppliesTo(*Param, Index, SlotNames.IsValidIndex(Index) ? SlotNames[Index] : NAME_None))
		{
			continue;
		}
		if (Param->Type == EMwhMaterialParamType::Vector)
		{
			return Material->GetVectorParameterValue(Param->MaterialParam, Out.Color);
		}
		if (Param->Type == EMwhMaterialParamType::Texture)
		{
			UTexture* Texture = nullptr;
			const bool bFound = Material->GetTextureParameterValue(Param->MaterialParam, Texture);
			Out.Texture = FSoftObjectPath(Texture);
			return bFound;
		}
		return Material->GetScalarParameterValue(Param->MaterialParam, Out.Scalar);
	}
	return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// Outfits

void AMwhLiveFace::SetOutfit(const FString& Item)
{
	ClearWardrobeFailure();
	Wardrobe.bValid = true;
	if (Wardrobe.Outfit.Item != Item)
	{
		// what is on screen (with its values) is put back if the new outfit cannot be loaded
		// (the Sports Set has no garment to show: it is what is on screen while it is the pick)
		if (ShownOutfit ? Wardrobe.Outfit.Item.Equals(ShownOutfit->Name, ESearchCase::IgnoreCase)
			: Wardrobe.Outfit.Item.IsEmpty() || MwhUnderwear::IsSportsSetItem(Wardrobe.Outfit.Item))
		{
			OutfitBefore = Wardrobe.Outfit;
		}
		Wardrobe.Outfit.Item = Item;
		Wardrobe.Outfit.Values.Reset();
	}
	OutfitRetries = 0;
	LoadOutfit();
}

void AMwhLiveFace::SetOutfitSize(const FString& Size)
{
	Wardrobe.OutfitSize = Size;
	Wardrobe.bValid = true;
	if (WornOutfit)
	{
		PickOutfitSize();
	}
}

void AMwhLiveFace::LoadOutfit()
{
	const FString& Item = Wardrobe.Outfit.Item;
	// (the Sports Set's print is on the skin while that item is the one worn, and off as soon as anything else is picked)
	RefreshUnderwear();
	if (bOutfitPrefetching)
	{
		// a prefetch is let go at once (its downloads stop): the new pick starts now
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_LET_GO %ls (prefetch)", *OutfitLoading);
		DropOutfitPrefetch(true);
	}
	if (OutfitLoad.IsValid() && OutfitLoad->IsLoadingInProgress())
	{
		if (!Item.IsEmpty())
		{
			// one fetch at a time (a package load cannot be stopped): the pick is looked at again once this one is in
			bOutfitPickQueued = true;
			return;
		}
		// taking the outfit off does not wait: the fetch is let go (the engine finishes reading the package; it is not shown)
		OutfitLoad->CancelHandle();
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_LET_GO %ls", *OutfitLoading);
	}
	OutfitLoad.Reset();
	OutfitLoading.Reset();
	OutfitSizeLoading = INDEX_NONE;
	DropOutfitPrefetch(true);
	bOutfitFetching = false;
	bOutfitPickQueued = false;
	bOutfitPickWanted = false;
	const int32 Index = OutfitLibrary && !Item.IsEmpty() ? OutfitLibrary->IndexOf(Item) : INDEX_NONE;
	// (the Sports Set is no garment: nothing is fitted, the skin shows its print)
	const bool bSportsSet = MwhUnderwear::IsSportsSetItem(Item);
	if (Index == INDEX_NONE)
	{
		if (!Item.IsEmpty() && !bSportsSet)
		{
			UE_LOGF(LogMwhWardrobe, Warning, "MWH outfit %ls is not in this build", *Item);
		}
		OutfitComponent->SetVisibility(false);
		if (Secondary)
		{
			Secondary->RemoveClothWearer(OutfitComponent);
		}
		OutfitComponent->SetSkeletalMeshAsset(nullptr);
		WornOutfit = nullptr;
		ShownOutfit = nullptr;
		OutfitMesh = nullptr;
		WornSizeData = nullptr;
		PendingOutfitCloth.Reset();
		// (the hair meets the body's colliders as they are, not grown by a garment)
		bHairCapsulesDirty = true;
		OutfitRest.Reset();
		OutfitTopology.Reset();
		OutfitLod0.Reset();
		OutfitSize = INDEX_NONE;
		OutfitTexturesSince = -1.0;
		PendingOutfitWeights.Reset();
		bOutfitFitReady = false;
		bOutfitFitShown = false;
		bOutfitHeldForDrag = false;
		ApplyHiddenFaces();
		++WardrobeRevision;
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT item=%ls", bSportsSet ? *Item : TEXT("none"));
		return;
	}
	// the outfit is worn on the body: it needs the body (fetched now if this is its first use, again if it failed)
	if (BodyStatus == EBodyStatus::None)
	{
		LoadBody();
	}
	else if (BodyStatus == EBodyStatus::Failed)
	{
		RetryBody();
	}
	if (WornOutfit && WornOutfit->Name.Equals(Item, ESearchCase::IgnoreCase))
	{
		PickOutfitSize();
		return;
	}
	OutfitRequestedAt = FPlatformTime::Seconds();
	OutfitFirstFrameMs = -1.0;
	OutfitLoading = Item;
	OutfitStalledSince = -1.0;
	if (!OutfitLibrary->Items[Index].Outfit.Get())
	{
		// (the outfit asset's own folder: the asset and what it names, not its sizes' subfolders)
		MwhWebPrefetch::FSpec Spec;
		Spec.Folders.Add(TEXT("=") + MwhWebPrefetch::FolderOf(OutfitLibrary->Items[Index].Outfit.ToSoftObjectPath()));
		Spec.Label = TEXT("outfit ") + Item;
		if (StartOutfitPrefetch(Spec))
		{
			return;
		}
	}
	StartOutfitAssetLoad();
}

bool AMwhLiveFace::StartOutfitPrefetch(const MwhWebPrefetch::FSpec& InSpec)
{
	if (!MwhWebPrefetch::IsAvailable())
	{
		return false;
	}
	MwhWebPrefetch::FSpec Spec = InSpec;
	Spec.Priority = OutfitPrefetchPriority;
	OutfitPrefetch = MwhWebPrefetch::Start(Spec);
	if (!OutfitPrefetch)
	{
		return false;
	}
	bOutfitPrefetching = true;
	bOutfitFetching = true;
	OutfitPrefetchLoaded = 0;
	OutfitPrefetchTotal = 0;
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_PREFETCH %ls %ls", *Spec.Label, *MemoryLine());
	return true;
}

void AMwhLiveFace::DropOutfitPrefetch(bool bCancel)
{
	if (OutfitPrefetch)
	{
		bCancel ? MwhWebPrefetch::Cancel(OutfitPrefetch) : MwhWebPrefetch::Release(OutfitPrefetch);
	}
	OutfitPrefetch = 0;
	bOutfitPrefetching = false;
}

void AMwhLiveFace::StartOutfitAssetLoad()
{
	const FString Item = OutfitLoading;
	const int32 Index = OutfitLibrary ? OutfitLibrary->IndexOf(Item) : INDEX_NONE;
	if (Index == INDEX_NONE)
	{
		return;
	}
	const FSoftObjectPath Path = OutfitLibrary->Items[Index].Outfit.ToSoftObjectPath();
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_LOAD item=%ls %ls", *Item, *MemoryLine());
	TWeakObjectPtr<AMwhLiveFace> Weak(this);
	OutfitLoad = WardrobeStreamable().RequestAsyncLoad(Path, FStreamableDelegate::CreateLambda([Weak, Item]()
		{
			AMwhLiveFace* Self = Weak.Get();
			if (Self && Self->OutfitLoading == Item)
			{
				Self->OnOutfitAssetLoaded();
			}
		}), FStreamableManager::AsyncLoadHighPriority);
	const bool bLoading = OutfitLoad.IsValid() && OutfitLoad->IsLoadingInProgress();
	bOutfitFetching = bLoading || OutfitPrefetch != 0;
	OutfitFailuresAtLoad = OutfitPrefetch ? MwhWebPrefetch::Get(OutfitPrefetch).Failures : 0;
	OutfitStalledSince = -1.0;
	if (!bLoading)
	{
		OnOutfitAssetLoaded();
	}
}

void AMwhLiveFace::OnOutfitAssetLoaded()
{
	if (OutfitLoading.IsEmpty())
	{
		return;
	}
	const FString Item = OutfitLoading;
	OutfitLoad.Reset();
	OutfitLoading.Reset();
	DropOutfitPrefetch(false);
	if (bOutfitPickQueued)
	{
		// the pick changed while this was fetched
		LoadOutfit();
		return;
	}
	const int32 Index = OutfitLibrary->IndexOf(Item);
	UMwhOutfit* Outfit = Index != INDEX_NONE && !ShouldFail(Item) ? OutfitLibrary->Items[Index].Outfit.Get() : nullptr;
	if (!Outfit || Outfit->Sizes.IsEmpty())
	{
		OnOutfitFailed(Index == INDEX_NONE ? TEXT("it is not in this build") : TEXT("its download failed"));
		return;
	}
	MarkItem(FetchedItems, INDEX_NONE, Item, true);
	MarkItem(FailedItems, INDEX_NONE, Item, false);
	WornOutfit = Outfit;
	OutfitMesh = nullptr;
	WornSizeData = nullptr;
	OutfitSize = INDEX_NONE;
	PickOutfitSize();
}

void AMwhLiveFace::OnOutfitFailed(const FString& Why)
{
	const FString Item = Wardrobe.Outfit.Item;
	UE_LOGF(LogMwhWardrobe, Error, "UE_RUN MWH_OUTFIT_FAILED item=%ls retry=%d (%ls)", *Item, OutfitRetries, *Why);
	MarkItem(FailedItems, INDEX_NONE, Item, true);
	++WardrobeRevision;
	bOutfitFetching = false;
	OutfitLoad.Reset();
	OutfitLoading.Reset();
	DropOutfitPrefetch(true);
	bOutfitPickWanted = false;
	if (OutfitRetries < 1)
	{
		// once more (a dropped connection): from the start, the outfit asset is fetched again if it was the one that failed
		++OutfitRetries;
		LoadOutfit();
		return;
	}
	OutfitRetries = 0;
	SetWardrobeError(FString::Printf(TEXT("The outfit \"%s\" could not be loaded: the download did not finish. Check your connection, then press Retry."),
		*TileName(OutfitLibrary, Item)), [this, Item]() { SetOutfit(Item); });
	// what was worn before (it is in memory: it comes back at once); nothing if that is the outfit that failed
	Wardrobe.Outfit = OutfitBefore.Item.Equals(Item, ESearchCase::IgnoreCase) ? FMwhWornItem() : OutfitBefore;
	LoadOutfit();
}

float AMwhLiveFace::OutfitBodyThinness() const
{
	if (GetBodyType() != MwhBodyTypes::Blendable)
	{
		return FString(MwhBodyTypes::FixedName(GetBodyType())).EndsWith(TEXT("_unw")) ? 1.f : 0.f;
	}
	for (const FMwhBodyConstraint& C : GetBodyConstraints())
	{
		if (C.Name == FName(TEXT("Fat")))
		{
			return 1.f - FMath::SmoothStep(-1.8f, -0.6f, C.bActive ? C.Target : C.Measured);
		}
	}
	return 0.f;
}

TMap<FString, float> AMwhLiveFace::BodyMeasurements() const
{
	TMap<FString, float> Out;
	for (const FMwhBodyConstraint& C : BodyConstraints)
	{
		Out.Add(C.Name.ToString(), C.Measured);
	}
	return Out;
}

bool AMwhLiveFace::CanPickOutfitSize() const
{
	// the size is picked for the body as it is: once the body is there, and not while a change of it is on its way (a preset's
	// body: the size for the body before it would be fetched for nothing)
	return BodyStatus == EBodyStatus::Ready && !BodyConstraints.IsEmpty() && !BodyLod0.IsEmpty() && !bTaskRunning && Pending.IsEmpty()
		&& BodyCommitsInFlight == 0;
}

void AMwhLiveFace::PickOutfitSize()
{
	if (!WornOutfit)
	{
		return;
	}
	if (!CanPickOutfitSize())
	{
		bOutfitPickWanted = true;
		return;
	}
	bOutfitPickWanted = false;
	int32 Size = Wardrobe.OutfitSize.IsEmpty() ? INDEX_NONE
		: WornOutfit->Sizes.IndexOfByPredicate([this](const FMwhOutfitSize& S) { return S.Name.Equals(Wardrobe.OutfitSize, ESearchCase::IgnoreCase); });
	if (Size == INDEX_NONE && !WornOutfit->DescriptorVertices.IsEmpty() && !BodyLod0.IsEmpty())
	{
		// a legacy garment: the size made for the body type nearest to this body, the sum of the squared distances at the outfit's descriptor
		// vertices (the source bodies' positions there are in the sizes)
		double Best = TNumericLimits<double>::Max();
		for (int32 Index = 0; Index < WornOutfit->Sizes.Num(); ++Index)
		{
			const FMwhOutfitSize& S = WornOutfit->Sizes[Index];
			if (S.Descriptor.Num() != WornOutfit->DescriptorVertices.Num())
			{
				continue;
			}
			double Sum = 0.0;
			for (int32 D = 0; D < S.Descriptor.Num(); ++D)
			{
				const int32 Vertex = WornOutfit->DescriptorVertices[D];
				Sum += BodyLod0.IsValidIndex(Vertex) ? double(FVector3f::DistSquared(BodyLod0[Vertex], S.Descriptor[D])) : 0.0;
			}
			if (Sum < Best)
			{
				Best = Sum;
				Size = Index;
			}
		}
	}
	if (Size == INDEX_NONE)
	{
		TArray<const TMap<FString, float>*> Measurements;
		for (const FMwhOutfitSize& S : WornOutfit->Sizes)
		{
			Measurements.Add(&S.Measurements);
		}
		Size = FMath::Max(0, MwhOutfitFit::ClosestSize(Measurements, BodyMeasurements()));
	}
	if (Size == OutfitSize && OutfitMesh)
	{
		if (bOutfitPrefetching)
		{
			DropOutfitPrefetch(true);   // (another size was being fetched: this one is in memory)
			OutfitLoading.Reset();
			OutfitSizeLoading = INDEX_NONE;
			bOutfitFetching = false;
		}
		LaunchOutfitFit();
		return;
	}
	if (bOutfitPrefetching)
	{
		if (OutfitSizeLoading == Size)
		{
			return;   // (on its way)
		}
		DropOutfitPrefetch(true);   // (another size's prefetch is let go: this one starts now)
	}
	if (OutfitLoad.IsValid() && OutfitLoad->IsLoadingInProgress())
	{
		// (a fetch is on its way: the size is picked again once it is in)
		bOutfitPickQueued = true;
		return;
	}
	OutfitRequestedAt = FPlatformTime::Seconds();
	OutfitFirstFrameMs = -1.0;
	OutfitSizeLoading = Size;
	OutfitLoading = WornOutfit->Name + TEXT(" ") + WornOutfit->Sizes[Size].Name;
	OutfitStalledSince = -1.0;
	if (!WornOutfit->Sizes[Size].Data.Get())
	{
		// the size's folder (its fit data and the mesh's own asset), the cloth's folders of that size wherever the outfit keeps them
		// (mesh, materials, textures: "<outfit>/.../<size>"), and the hidden-face maps
		MwhWebPrefetch::FSpec Spec;
		const FString SizeFolder = MwhWebPrefetch::FolderOf(WornOutfit->Sizes[Size].Data.ToSoftObjectPath());
		Spec.Folders.Add(SizeFolder);
		const FString OutfitFolder = FPaths::GetCleanFilename(MwhWebPrefetch::FolderOf(FSoftObjectPath(WornOutfit)));
		Spec.Components.Add({ OutfitFolder, WornOutfit->Sizes[Size].Name });
		// (a legacy garment's materials and textures are shared by its sizes, and a set's are its garments': their folders)
		Spec.Folders.Append(WornOutfit->PrefetchFolders);
		for (const TSoftObjectPtr<UTexture2D>& Map : { WornOutfit->BodyHiddenFaces, WornOutfit->HeadHiddenFaces })
		{
			if (!Map.IsNull())
			{
				Spec.Folders.Add(MwhWebPrefetch::PackageOf(Map.ToSoftObjectPath()));
			}
		}
		Spec.Label = OutfitLoading;
		if (StartOutfitPrefetch(Spec))
		{
			return;
		}
	}
	StartOutfitSizeLoad(Size);
}

void AMwhLiveFace::StartOutfitSizeLoad(int32 Size)
{
	if (!WornOutfit || !WornOutfit->Sizes.IsValidIndex(Size))
	{
		return;
	}
	// the size's data brings its mesh (and the mesh its materials and textures)
	TArray<FSoftObjectPath> Paths = { WornOutfit->Sizes[Size].Data.ToSoftObjectPath() };
	for (const TSoftObjectPtr<UTexture2D>& Map : { WornOutfit->BodyHiddenFaces, WornOutfit->HeadHiddenFaces })
	{
		if (!Map.IsNull())
		{
			Paths.Add(Map.ToSoftObjectPath());
		}
	}
	const FString Loading = OutfitLoading;
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_SIZE_LOAD item=%ls size=%ls %ls", *WornOutfit->Name, *WornOutfit->Sizes[Size].Name, *MemoryLine());
	TWeakObjectPtr<AMwhLiveFace> Weak(this);
	OutfitLoad = WardrobeStreamable().RequestAsyncLoad(Paths, FStreamableDelegate::CreateLambda([Weak, Size, Loading]()
		{
			AMwhLiveFace* Self = Weak.Get();
			if (Self && Self->OutfitLoading == Loading && Self->OutfitSizeLoading == Size)
			{
				Self->OnOutfitSizeLoaded(Size);
			}
		}), FStreamableManager::AsyncLoadHighPriority);
	// (a size in memory, worn before in this visit, is no fetch: it is fitted and shown without the loading sign)
	const bool bLoading = OutfitLoad.IsValid() && OutfitLoad->IsLoadingInProgress();
	bOutfitFetching = bLoading || OutfitPrefetch != 0;
	OutfitFailuresAtLoad = OutfitPrefetch ? MwhWebPrefetch::Get(OutfitPrefetch).Failures : 0;
	OutfitStalledSince = -1.0;
	if (!bLoading)
	{
		OnOutfitSizeLoaded(Size);
	}
}

void AMwhLiveFace::OnOutfitSizeLoaded(int32 Size)
{
	if (OutfitSizeLoading != Size || !WornOutfit || !WornOutfit->Sizes.IsValidIndex(Size))
	{
		return;
	}
	OutfitSizeLoading = INDEX_NONE;
	OutfitLoad.Reset();
	OutfitLoading.Reset();
	DropOutfitPrefetch(false);
	if (bOutfitPickQueued)
	{
		LoadOutfit();
		return;
	}
	UMwhOutfitSizeData* Data = WornOutfit->Sizes[Size].Data.Get();
	USkeletalMesh* Mesh = Data && !ShouldFail(WornOutfit->Name) ? Data->Mesh.Get() : nullptr;
	// the size's rest shape: as cooked, read once while the mesh lives (its buffers hold the last fit once it has been worn;
	// a mesh unloaded and loaded again reads as cooked)
	DropStale(OutfitRestCache);
	DropStale(OutfitTopologyCache);
	TSharedPtr<const TArray<FMwhFaceLodLayout>> Rest = Mesh ? OutfitRestCache.FindRef(Mesh) : nullptr;
	if (!Rest.IsValid())
	{
		TArray<FMwhFaceLodLayout> Read;
		FString Error;
		if (!Mesh || !MwhMesh::ReadLayouts(Mesh, Read, Error))
		{
			OnOutfitFailed(Mesh ? Error : FString(TEXT("its download failed")));
			return;
		}
		Rest = MakeShared<const TArray<FMwhFaceLodLayout>>(MoveTemp(Read));
		OutfitRestCache.Add(Mesh, Rest);
	}
	TSharedPtr<const MwhOutfitFit::FTopology> Topology = OutfitTopologyCache.FindRef(Mesh);
	if (!Topology.IsValid() && Mesh->GetResourceForRendering())
	{
		TSharedPtr<MwhOutfitFit::FTopology> Built = MakeShared<MwhOutfitFit::FTopology>();
		MwhOutfitFit::BuildTopology(*Mesh->GetResourceForRendering(), *Rest, *Built);
		Topology = Built;
		OutfitTopologyCache.Add(Mesh, Topology);
	}
	OutfitTopology = Topology;
	OutfitLoadMs = (FPlatformTime::Seconds() - OutfitRequestedAt) * 1000.0;
	OutfitRest = Rest;
	OutfitMesh = Mesh;
	WornSizeData = Data;
	OutfitSize = Size;
	OutfitRetries = 0;
	// The outfit on screen (another size or outfit, if any) stays, with its hidden-face map, until this size is fitted to the
	// body and its textures are in; then the component swaps in one frame (UpdateOutfitVisibility)
	OutfitTexturesSince = FPlatformTime::Seconds();
	RequestMeshTextures(Mesh);
	++WardrobeRevision;
	if (Data->RelaxSelection.IsValidIndex(0) && Data->RelaxSelection[0].Values.Num() == (*Rest)[0].NumVertices)
	{
		// (where the cloth's relax selection is: its box in the size's own rest shape)
		FBox3f Box(ForceInit);
		for (int32 V = 0; V < (*Rest)[0].NumVertices; ++V)
		{
			if (Data->RelaxSelection[0].Values[V] > 0)
			{
				Box += (*Rest)[0].Positions[V];
			}
		}
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_RELAX_SELECTION size=%ls lod0_box=%ls", *WornOutfit->Sizes[Size].Name, *Box.ToString());
	}
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT item=%ls size=%ls load_ms=%.0f lods=%d lod0_vertices=%d samples=%d relax_lods=%d %ls", *WornOutfit->Name,
		*WornOutfit->Sizes[Size].Name, OutfitLoadMs, OutfitRest->Num(), (*OutfitRest)[0].NumVertices, Data->SampleVertices.Num(), Data->RelaxSelection.Num(),
		*MemoryLine());
	LaunchOutfitFit();
}

void AMwhLiveFace::UpdateOutfitRefPose()
{
	USkeletalMesh* Shown = OutfitComponent->GetSkeletalMeshAsset();
	if (!Shown || BodyRefPose.IsEmpty() || !BodyKit || !BodyKit->Mesh)
	{
		return;
	}
	// The outfit skins on the body's rebound skeleton: its reference pose takes the body's local poses by bone name, so in
	// the A pose the follower's skinning is the identity and the fitted rest positions show as they are
	const FReferenceSkeleton& Ref = Shown->GetRefSkeleton();
	const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
	TArray<FTransform> Pose = Ref.GetRawRefBonePose();
	for (int32 Bone = 0; Bone < Ref.GetRawBoneNum(); ++Bone)
	{
		const int32 BodyBone = BodyRef.FindRawBoneIndex(Ref.GetBoneName(Bone));
		if (BodyRefPose.IsValidIndex(BodyBone))
		{
			Pose[Bone] = BodyRefPose[BodyBone];
		}
	}
	OutfitComponent->SetRefPoseOverride(Pose);
}

void AMwhLiveFace::ApplyOutfitValues()
{
	if (!ShownOutfit || ShownOutfit != WornOutfit || !OutfitComponent->GetSkeletalMeshAsset())
	{
		return;
	}
	const TArray<FName> SlotNames = OutfitComponent->GetMaterialSlotNames();
	for (int32 Index = 0; Index < OutfitComponent->GetNumMaterials(); ++Index)
	{
		UMaterialInstanceDynamic* Mid = Cast<UMaterialInstanceDynamic>(OutfitComponent->GetMaterial(Index));
		if (!Mid)
		{
			continue;
		}
		Mid->ClearParameterValues();
		const FName SlotName = SlotNames.IsValidIndex(Index) ? SlotNames[Index] : NAME_None;
		for (const FMwhMaterialParam& Param : ShownOutfit->Params.Params)
		{
			if (!AppliesTo(Param, Index, SlotName))
			{
				continue;
			}
			const FMwhParamValue* Value = Wardrobe.Outfit.Find(Param.Name);
			const FMwhParamValue* Initial = ShownOutfit->InitialValues.FindByPredicate([&Param](const FMwhParamValue& V) { return V.Name == Param.Name; });
			if (Value || Initial)
			{
				SetMaterialValue(Mid, Param.MaterialParam, Param.Type, Value ? *Value : *Initial);
			}
		}
	}
}

UTexture2D* AMwhLiveFace::BodyHiddenMapOf(const UMwhOutfit* Outfit, const UMwhOutfitSizeData* Size)
{
	if (Size && Size->BodyHiddenFaces)
	{
		return Size->BodyHiddenFaces;
	}
	return Outfit ? Outfit->BodyHiddenFaces.Get() : nullptr;
}

void AMwhLiveFace::ApplyHiddenFaces()
{
	// The Creator's preview culls the skin an outfit covers (its hidden-face maps on the head's and the body's skin): the outfit
	// on screen only (a hidden outfit's map would leave a hole in the skin)
	const bool bWorn = ShownOutfit && OutfitComponent->GetSkeletalMeshAsset() && OutfitComponent->IsVisible() && CVarOutfitHiddenFaces.GetValueOnGameThread();
	const UMwhOutfit* Masking = bWorn ? ShownOutfit.Get() : nullptr;
	// the worn outfits' maps are held while worn: while the outfit is hidden for a body drag the skin lets go of its map, which was
	// then collected (the size's load had ended) and came back with the next size as a new texture the skin was never given (the
	// browser showed the body's skin at the armpits of large bodies at rest)
	HeldHiddenFaceMaps.Reset();
	for (const UMwhOutfit* Outfit : { WornOutfit.Get(), ShownOutfit.Get() })
	{
		for (const TSoftObjectPtr<UTexture2D>& Map : { Outfit ? Outfit->BodyHiddenFaces : TSoftObjectPtr<UTexture2D>(), Outfit ? Outfit->HeadHiddenFaces : TSoftObjectPtr<UTexture2D>() })
		{
			if (UTexture2D* T = Map.Get())
			{
				HeldHiddenFaceMaps.AddUnique(T);
			}
		}
	}
	// (the sizes' own maps: the one on screen and the one being fitted)
	for (UTexture2D* T : { ShownBodyHiddenFaces.Get(), BodyHiddenMapOf(WornOutfit, WornSizeData) })
	{
		if (T)
		{
			HeldHiddenFaceMaps.AddUnique(T);
		}
	}
	UTexture* BodyMap = bWorn ? ShownBodyHiddenFaces.Get() : nullptr;
	UTexture* HeadMap = bWorn ? ShownOutfit->HeadHiddenFaces.Get() : nullptr;
	// (set again when the outfit changes, or when its maps are other objects than the ones the skin has, or came in since)
	if (bHiddenFacesApplied && Masking == HiddenFacesOutfit.Get() && BodyMap == HiddenFacesBodyMap.Get() && HeadMap == HiddenFacesHeadMap.Get())
	{
		return;
	}
	bHiddenFacesApplied = true;
	HiddenFacesOutfit = const_cast<UMwhOutfit*>(Masking);
	HiddenFacesBodyMap = BodyMap;
	HiddenFacesHeadMap = HeadMap;
	// the maps are read where the skin's vertices are culled, which the texture streamer does not measure on screen: kept at
	// full resolution (at its lowest mips the browser left the map's edge blurred, and the body's skin came out at the armpits)
	for (UTexture* Map : { BodyMap, HeadMap })
	{
		if (UTexture2D* T = Cast<UTexture2D>(Map))
		{
			T->bForceMiplevelsToBeResident = true;
		}
	}
	const FVector3f Settings = bWorn ? ShownOutfit->HiddenFaceSettings : FVector3f(0.1f, 0.9f, 0.f);
	// (the cull an arm held up opens, UpdateHiddenFaceCull: the outfit's own value again until the next tick)
	HiddenFaceCullShown = Settings.X;
	if (BodyAppearance)
	{
		BodyAppearance->SetClothing(BodyMap, Settings);
	}
	if (Appearance)
	{
		Appearance->SetClothing(HeadMap, Settings);
	}
}

TSharedPtr<MwhOutfitFit::FBodySurface> AMwhLiveFace::MakeBodySurface()
{
	if (!BodyKit || !BodyKit->Mesh || BodyLod0.IsEmpty() || BodyModelWeightsLod0.Num() != BodyLod0.Num())
	{
		return nullptr;
	}
	if (BodyIndicesLod0.IsEmpty() && !ReadIndices(BodyKit->Mesh, 0, BodyIndicesLod0))
	{
		return nullptr;
	}
	// the face's LOD the Creator merges with the body's LOD0 (its merged head and body mesh): its triangles and its cooked skin
	// weights, its bones as the body's by name; a facial bone the body skeleton lacks gives its weight to its nearest ancestor the
	// body has, summed per bone, as the Creator's head-and-body merge does (MetaHumanCharacterBuild.cpp, MergeHeadAndBody)
	const int32 FaceLod = WornOutfit ? WornOutfit->MergedFaceLod : INDEX_NONE;
	if (FaceLod != FaceMergedLod && FaceMesh && BodyKit->Mesh)
	{
		FaceMergedLod = FaceLod;
		FaceIndicesMerged.Reset();
		FaceWeightsMerged.Reset();
		const FSkeletalMeshRenderData* RenderData = FaceMesh->GetResourceForRendering();
		const FSkeletalMeshLODRenderData* Lod = RenderData && RenderData->LODRenderData.IsValidIndex(FaceLod) ? &RenderData->LODRenderData[FaceLod] : nullptr;
		const FSkinWeightVertexBuffer* Skin = Lod ? Lod->GetSkinWeightVertexBuffer() : nullptr;
		if (Lod && Skin && Skin->GetNeedsCPUAccess() && ReadIndices(FaceMesh, FaceLod, FaceIndicesMerged))
		{
			ReadSkinWeights(*Lod, *Skin, NearestBonesByName(FaceMesh->GetRefSkeleton(), BodyKit->Mesh->GetRefSkeleton()), /*bSorted*/ false, FaceWeightsMerged);
		}
		UE_LOGF(LogMwhWardrobe, Display, "MWH outfit surface: face LOD%d triangles=%d weights=%d", FaceLod, FaceIndicesMerged.Num() / 3, FaceWeightsMerged.Num());
	}
	// (the skin model's weights, not the ones fitted to this platform's LOD0: the same outfit natively and in the browser)
	TArray<MwhOutfitFit::FWeights> BodyWeights;
	BodyWeights.SetNum(BodyModelWeightsLod0.Num());
	for (int32 V = 0; V < BodyModelWeightsLod0.Num(); ++V)
	{
		const FSkelMeshSkinWeightInfo& S = BodyModelWeightsLod0[V];
		for (int32 I = 0; I < MAX_TOTAL_INFLUENCES && S.Weights[I] > 0; ++I)
		{
			BodyWeights[V].Add({ S.Bones[I], S.Weights[I] / 255.f });
		}
	}
	TSharedPtr<MwhOutfitFit::FBodySurface> Surface = MakeShared<MwhOutfitFit::FBodySurface>();
	Surface->AddPart(BodyLod0, BodyIndicesLod0, BodyWeights);
	if (FaceLods.IsValidIndex(FaceMergedLod) && FaceLods[FaceMergedLod].Num() == FaceWeightsMerged.Num() && !FaceIndicesMerged.IsEmpty())
	{
		Surface->AddPart(FaceLods[FaceMergedLod], FaceIndicesMerged, FaceWeightsMerged);
	}
	return Surface;
}

TSharedPtr<const TArray<TArray<MwhOutfitFit::FWeights>>> AMwhLiveFace::GetOutfitOwnWeights()
{
	USkeletalMesh* Mesh = OutfitMesh.Get();
	if (!Mesh || !BodyKit || !BodyKit->Mesh)
	{
		return nullptr;
	}
	DropStale(OutfitOwnWeightsCache);
	if (const TSharedPtr<const TArray<TArray<MwhOutfitFit::FWeights>>>* Known = OutfitOwnWeightsCache.Find(Mesh))
	{
		return *Known;
	}
	// the mesh's own skin weights as cooked (a fit sets the component's override, never the mesh's buffer), the bones of each section's
	// map as the body mesh's by name (a bone the body lacks gives its weight to its nearest ancestor the body has)
	TSharedPtr<TArray<TArray<MwhOutfitFit::FWeights>>> Lods;
	if (const FSkeletalMeshRenderData* RenderData = Mesh->GetResourceForRendering())
	{
		const TArray<int32> BodyBoneOf = NearestBonesByName(Mesh->GetRefSkeleton(), BodyKit->Mesh->GetRefSkeleton());
		int32 Readable = 0;
		TArray<TArray<MwhOutfitFit::FWeights>> Read;
		Read.SetNum(RenderData->LODRenderData.Num());
		for (int32 Lod = 0; Lod < Read.Num(); ++Lod)
		{
			const FSkeletalMeshLODRenderData& LodData = RenderData->LODRenderData[Lod];
			const FSkinWeightVertexBuffer* Skin = LodData.GetSkinWeightVertexBuffer();
			if (!Skin || !Skin->GetNeedsCPUAccess() || Skin->GetNumVertices() != LodData.GetNumVertices() || Skin->GetNumVertices() == 0)
			{
				continue;
			}
			ReadSkinWeights(LodData, *Skin, BodyBoneOf, /*bSorted*/ true, Read[Lod]);
			++Readable;
		}
		if (Readable > 0)
		{
			Lods = MakeShared<TArray<TArray<MwhOutfitFit::FWeights>>>(MoveTemp(Read));
		}
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_OWN_WEIGHTS item=%ls lods_read=%d of %d", WornOutfit ? *WornOutfit->Name : TEXT("-"), Readable, RenderData->LODRenderData.Num());
	}
	OutfitOwnWeightsCache.Add(Mesh, Lods);
	return Lods;
}

void AMwhLiveFace::LaunchOutfitFit()
{
	if (!WornOutfit || !OutfitMesh || !WornSizeData || !OutfitRest.IsValid())
	{
		return;
	}
	if (bOutfitFitRunning || FaceLods.IsEmpty() || BodyLod0.IsEmpty())
	{
		bOutfitFitWanted = true;
		return;
	}
	TArray<FVector3f> Targets;
	if (!MwhOutfitFit::Targets(*WornSizeData, FaceLods, BodyLod0, Targets))
	{
		UE_LOGF(LogMwhWardrobe, Error, "UE_RUN MWH_OUTFIT_FAILED item=%ls: its samples are not on this face and body (%d face LODs, %d body vertices)",
			*WornOutfit->Name, FaceLods.Num(), BodyLod0.Num());
		return;
	}
	bOutfitFitRunning = true;
	bOutfitFitWanted = false;
	OutfitFitStartedAt = FPlatformTime::Seconds();
	const int32 Serial = ++OutfitFitSerial;
	const int32 Size = OutfitSize;
	// (the size's data stays referenced until its fit is taken back on the game thread)
	FittingSizeData = WornSizeData;
	const UMwhOutfitSizeData* Data = WornSizeData.Get();
	// A legacy garment keeps a clearance off the body, its item's and the pose margin (the Creator's own garments are resized by its graph and keep the transferred
	// weights). Footwear keeps none: the foot lies inside the shoe, and the push of every vertex within a centimetre of the foot's skin, the shoe's lining among them,
	// out along the foot's normals crumpled the upper into a toe cap of shards on the slim and short feet (Docs/CONTENT_ROUND.md, garments round 2)
	const bool bLegacy = WornOutfit->ClearanceCm > 0.f;
	const bool bFootwear = WornOutfit->LegacySlot == TEXT("Shoes");
	const float ClearanceCm = bFootwear ? 0.f : bLegacy ? WornOutfit->ClearanceCm + OutfitTuning::PoseMarginMm * 0.1f : WornOutfit->ClearanceCm;
	const float ClearanceDepthCm = OutfitTuning::ClearanceDepthMm * 0.1f;
	const float MobileExtraCm = OutfitTuning::MobileExtraMm * 0.1f;
	// a legacy garment whose own weights can be read skins with the blend of its own and the transferred ones (MwhOutfitFit::BlendWeights), and the material slots it
	// names (UMwhOutfit::OwnWeightSlots) with its own alone; a garment that keeps none on the CPU skins as its item says
	const bool bSlotsOwn = bLegacy && !WornOutfit->OwnWeightSlots.IsEmpty() && CVarOutfitOwnSlots.GetValueOnGameThread() != 0;
	const TSharedPtr<const TArray<TArray<MwhOutfitFit::FWeights>>> Own = bLegacy ? GetOutfitOwnWeights() : nullptr;
	TSharedPtr<TArray<TArray<uint8>>> OwnMask;
	TArray<int32> OwnSlots;
	if (bSlotsOwn && Own.IsValid())
	{
		OwnSlots = WornOutfit->OwnWeightSlots;
		if (const FSkeletalMeshRenderData* RenderData = OutfitMesh->GetResourceForRendering())
		{
			OwnMask = MakeShared<TArray<TArray<uint8>>>();
			OwnMask->SetNum(RenderData->LODRenderData.Num());
			for (int32 Lod = 0; Lod < RenderData->LODRenderData.Num(); ++Lod)
			{
				const FSkeletalMeshLODRenderData& LodData = RenderData->LODRenderData[Lod];
				(*OwnMask)[Lod].Init(0, LodData.GetNumVertices());
				for (const FSkelMeshRenderSection& Section : LodData.RenderSections)
				{
					if (OwnSlots.Contains(int32(Section.MaterialIndex)))
					{
						for (uint32 V = Section.BaseVertexIndex; V < Section.BaseVertexIndex + Section.NumVertices && V < LodData.GetNumVertices(); ++V)
						{
							(*OwnMask)[Lod][V] = 1;
						}
					}
				}
			}
		}
	}
	// the body as it is now, for its skin weights (once the body's own have come for this shape)
	const bool bTransferWeights = CVarOutfitTransferWeights.GetValueOnGameThread() && (!WornOutfit->bOwnSkinWeights || Own.IsValid());
	// A legacy garment's fit reads the body's bones by what their skin does in a pose
	TSharedPtr<TSet<int32>> MobileBones;
	TSharedPtr<MwhOutfitFit::FMixedClearance> Mixed;
	TSharedPtr<TSet<int32>> JumpBones;
	TSharedPtr<MwhOutfitFit::FStretchBound> StretchBound;
	if (bLegacy && BodyKit && BodyKit->Mesh)
	{
		const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
		MobileBones = MakeShared<TSet<int32>>();
		JumpBones = MakeShared<TSet<int32>>();
		Mixed = MakeShared<MwhOutfitFit::FMixedClearance>();
		Mixed->ExtraCm = OutfitTuning::MixedExtraMm * 0.1f;
		if (CVarOutfitStretchBound.GetValueOnGameThread() > 1.f)
		{
			StretchBound = MakeShared<MwhOutfitFit::FStretchBound>();
			StretchBound->MaxGrowth = CVarOutfitStretchBound.GetValueOnGameThread();
			StretchBound->MaxPasses = OutfitTuning::StretchPasses;
			StretchBound->GroupReachCm = { 0.f, OutfitTuning::StretchArmCm, OutfitTuning::StretchLegCm, OutfitTuning::StretchClavCm };
			StretchBound->BoneGroup.Init(0, BodyRef.GetRawBoneNum());
		}
		for (int32 Bone = 0; Bone < BodyRef.GetRawBoneNum(); ++Bone)
		{
			const FString Name = BodyRef.GetBoneName(Bone).ToString();
			const bool bUpperArm = Name.StartsWith(TEXT("upperarm"));
			const bool bClavicle = Name.StartsWith(TEXT("clavicle"));
			const bool bThigh = Name.StartsWith(TEXT("thigh"));
			const bool bLatissimus = Name.Contains(TEXT("latissimus"));
			// the bones whose skin moves most in a pose (the shoulder and the arm): the clearance is larger where the skin is skinned to them
			const bool bMobile = bClavicle || bUpperArm || bLatissimus || Name.StartsWith(TEXT("shoulder"));
			if (bMobile)
			{
				MobileBones->Add(Bone);
			}
			// the bones whose weights jumping between neighbouring vertices tears the cloth in a pose: the shoulder's and the arm's, and the thigh's
			if (bMobile || bThigh)
			{
				JumpBones->Add(Bone);
			}
			// (the skin the arm and the torso share at the armpit and the chest's side: the upper arm's bones, and the spine's and the latissimus'; not the clavicle's,
			// which the shoulder's top shares with the arm: a clearance there is a shoulder pad)
			if (bUpperArm)
			{
				Mixed->ArmBones.Add(Bone);
			}
			else if (Name.StartsWith(TEXT("spine")) || bLatissimus)
			{
				Mixed->TorsoBones.Add(Bone);
			}
			// the bound on the weights' gradient: the bones by what their skin does against the torso's in a pose (group 1: the arm's, 2: the leg's, 3: the clavicle's;
			// 0: the rest)
			if (StretchBound.IsValid())
			{
				const bool bArm = bUpperArm || Name.StartsWith(TEXT("lowerarm")) || Name.StartsWith(TEXT("hand")) || Name.StartsWith(TEXT("index_"))
					|| Name.StartsWith(TEXT("middle_")) || Name.StartsWith(TEXT("ring_")) || Name.StartsWith(TEXT("pinky_")) || Name.StartsWith(TEXT("thumb_"));
				const bool bLeg = bThigh || Name.StartsWith(TEXT("calf")) || Name.StartsWith(TEXT("foot")) || Name.StartsWith(TEXT("ball"));
				StretchBound->BoneGroup[Bone] = bArm ? 1 : bLeg ? 2 : bClavicle ? 3 : 0;
			}
		}
	}
	// (the body's surface: for the transferred weights, and for keeping a garment off the skin)
	TSharedPtr<MwhOutfitFit::FBodySurface> Body = bTransferWeights || ClearanceCm > 0.f ? MakeBodySurface() : nullptr;
	const int32 RelaxSetting = CVarOutfitRelaxWeights.GetValueOnGameThread();
	const int32 RelaxIterations = RelaxSetting >= 0 ? RelaxSetting : WornOutfit->RelaxIterations;
	const float RelaxFactor = WornOutfit->RelaxFactor;
	const bool bRecalculateNormals = CVarOutfitRecalculateNormals.GetValueOnGameThread();
	TWeakObjectPtr<USkeletalMesh> Mesh = OutfitMesh.Get();
	// The size's cloth: each clothing asset's simulation mesh as cooked (read once while the asset lives: the fit writes the
	// asset's own), fitted on the task as the render mesh is (Docs/SM_INTEGRATION.md)
	TSharedPtr<FMwhOutfitClothFit> Cloth;
	// (the outfit mesh's bones as the body mesh's: the cloth's own weights)
	TArray<int32> BodyBoneOf;
	for (UClothingAssetBase* Base : OutfitMesh->GetMeshClothingAssets())
	{
		UClothingAssetCommon* Asset = Cast<UClothingAssetCommon>(Base);
		if (!Asset || Asset->LodData.IsEmpty())
		{
			continue;
		}
		TSharedPtr<const TArray<FVector3f>>& Cooked = ClothRestCache.FindOrAdd(Asset);
		if (!Cooked.IsValid())
		{
			Cooked = MakeShared<const TArray<FVector3f>>(Asset->LodData[0].PhysicalMeshData.Vertices);
		}
		TSharedPtr<const TArray<MwhOutfitFit::FWeights>>& CookedOwn = ClothOwnCache.FindOrAdd(Asset);
		if (!CookedOwn.IsValid() && BodyKit && BodyKit->Mesh)
		{
			if (BodyBoneOf.IsEmpty())
			{
				BodyBoneOf = NearestBonesByName(OutfitMesh->GetRefSkeleton(), BodyKit->Mesh->GetRefSkeleton());
			}
			const FClothPhysicalMeshData& Physical = Asset->LodData[0].PhysicalMeshData;
			TArray<MwhOutfitFit::FWeights> Weights;
			Weights.SetNum(Physical.BoneData.Num());
			for (int32 Particle = 0; Particle < Physical.BoneData.Num(); ++Particle)
			{
				const FClothVertBoneData& Bones = Physical.BoneData[Particle];
				for (int32 Influence = 0; Influence < Bones.NumInfluences && Influence < FClothVertBoneData::MaxTotalInfluences; ++Influence)
				{
					const int32 MeshBone = Bones.BoneIndices[Influence];
					if (Bones.BoneWeights[Influence] > 0.f && BodyBoneOf.IsValidIndex(MeshBone))
					{
						AddWeight(Weights[Particle], BodyBoneOf[MeshBone], Bones.BoneWeights[Influence]);
					}
				}
			}
			CookedOwn = MakeShared<const TArray<MwhOutfitFit::FWeights>>(MoveTemp(Weights));
		}
		if (!Cloth)
		{
			Cloth = MakeShared<FMwhOutfitClothFit>();
			Cloth->Mesh = OutfitMesh.Get();
		}
		FMwhOutfitClothFit::FAsset& Item = Cloth->Assets.AddDefaulted_GetRef();
		Item.Asset = Asset;
		Item.Rest = Cooked;
		Item.Own = CookedOwn;
		if (OwnMask.IsValid())
		{
			// (the asset's section of LOD 0: its material slot decides)
			if (const FSkeletalMeshRenderData* RenderData = OutfitMesh->GetResourceForRendering(); RenderData && !RenderData->LODRenderData.IsEmpty())
			{
				for (const FSkelMeshRenderSection& Section : RenderData->LODRenderData[0].RenderSections)
				{
					if (Section.ClothingData.AssetGuid == Asset->GetAssetGuid())
					{
						Item.bOwnWeightsOnly = OwnSlots.Contains(int32(Section.MaterialIndex));
					}
				}
			}
		}
	}
	DropStale(ClothRestCache);
	DropStale(ClothOwnCache);
	// (a legacy garment is pushed off the body with its layers of cloth a few mm apart kept together, the cooked shape's pairs and mwh.Outfit.KeepLayers'
	// columns, and the push smoothed)
	MwhOutfitFit::FLayerRule LayerRule;
	LayerRule.Topology = OutfitTopology.Get();
	LayerRule.ColumnCm = OutfitTuning::LayerColumnMm * 0.1f;
	LayerRule.ReachCm = OutfitTuning::LayerReachMm * 0.1f;
	LayerRule.MinGapCm = OutfitTuning::LayerMinGapMm * 0.1f;
	LayerRule.Perpendicular = OutfitTuning::LayerPerpendicular;
	LayerRule.bFound = CVarOutfitKeepLayers.GetValueOnGameThread() != 0;
	LayerRule.bPairs = true;
	LayerRule.SmoothPasses = OutfitTuning::PushSmoothPasses;
	LayerRule.SmoothFactor = OutfitTuning::PushSmoothFactor;
	// (a legacy garment's weights as Epic's Transfer Skin Weights node makes them: the vertices on the body from the closest point, the rest inpainted)
	MwhOutfitFit::FInpaintSettings InpaintSettings;
	InpaintSettings.RadiusFraction = OutfitTuning::InpaintRadiusPct * 0.01f;
	InpaintSettings.NormalDeg = OutfitTuning::InpaintNormalDeg;
	InpaintSettings.bLayered = OutfitTuning::bInpaintLayered;
	// (a legacy garment's weights round the shoulders, made for the poses, the mwh.Outfit.PoseFit experiment, and its shape corrected per pose after the fit, with which
	// the cloth round a raised arm is whole: the poses on this body, and per LOD the bones each vertex's section skins with)
	const bool bPoseFit = bLegacy && bTransferWeights && CVarOutfitPoseFit.GetValueOnGameThread() != 0;
	const bool bWantCorrectives = bLegacy && bTransferWeights && CVarOutfitPoseCorrectives.GetValueOnGameThread() != 0;
	const TSharedPtr<const MwhOutfitFit::FPoseSet> PoseSet = bPoseFit || bWantCorrectives ? MakeOutfitPoseSet() : nullptr;
	const bool bCorrectives = bWantCorrectives && PoseSet.IsValid() && OutfitTopology.IsValid();
	MwhOutfitFit::FPoseCorrectiveSettings CorrectiveSettings;
	CorrectiveSettings.ElevationFrom = OutfitTuning::PoseCorrectiveFrom;
	CorrectiveSettings.StretchMax = OutfitTuning::PoseCorrectiveStrain;
	CorrectiveSettings.ShrinkMin = 1.f / CorrectiveSettings.StretchMax;
	CorrectiveSettings.SmoothPasses = CVarOutfitPoseCorrectiveSmooth.GetValueOnGameThread();
	CorrectiveSettings.bSmooth = CorrectiveSettings.SmoothPasses > 0;
	CorrectiveSettings.ClearanceCm = CVarOutfitPoseCorrectiveClearanceMm.GetValueOnGameThread() * 0.1f;
	CorrectiveSettings.bPush = CorrectiveSettings.ClearanceCm >= 0.f;
	CorrectiveSettings.SampleEdgeCm = OutfitTuning::PoseCorrectiveSampleMm * 0.1f;
	CorrectiveSettings.ShortClearanceCm = OutfitTuning::PoseCorrectiveShortMm * 0.1f;
	// (the coherence rule: for a thin body only, see MwhOutfitFit::FPoseCorrectiveSettings::PushCoherenceTo and OutfitBodyThinness)
	CorrectiveSettings.PushCoherenceTo = CVarOutfitPoseCorrectiveCoherence.GetValueOnGameThread() * OutfitBodyThinness();
	CorrectiveSettings.PushCoherenceFrom = CorrectiveSettings.PushCoherenceTo > 0.f ? CorrectiveSettings.PushCoherenceTo - 0.5f : 0.f;
	const TSharedPtr<const TArray<FMwhOutfitSectionBones>> PoseSections = PoseSet.IsValid() && bPoseFit ? MakeOutfitSectionBones() : nullptr;
	MwhOutfitFit::FPoseFitSettings PoseFitSettings;
	PoseFitSettings.RampSlack = OutfitTuning::PoseFitRampSlack;
	PoseFitSettings.RampStretch = OutfitTuning::PoseFitRampStretch;
	PoseFitSettings.Stay = OutfitTuning::PoseFitStay;
	// (the garment's UV rectangles that are never drawn, mwh.Outfit.HideUv: Name[/SizePrefix]:u0,v0,u1,v1 ...; ...)
	TArray<TPair<FVector4f, uint8>> HideRects;
	{
		TArray<FString> Entries;
		const FString HideUvSetting = CVarOutfitHideUv.GetValueOnGameThread();
		HideUvSetting.ParseIntoArray(Entries, TEXT(";"));
		for (const FString& Entry : Entries)
		{
			FString Key, Rects;
			if (!Entry.Split(TEXT(":"), &Key, &Rects))
			{
				continue;
			}
			FString Name = Key.TrimStartAndEnd(), Prefix;
			Key.Split(TEXT("/"), &Name, &Prefix);
			Prefix.TrimStartAndEndInline();
			// (an entry without a size prefix is for every size of the garment)
			if (Name.TrimStartAndEnd() != WornOutfit->Name || (!Prefix.IsEmpty() && !GetOutfitSizeName().StartsWith(Prefix)))
			{
				continue;
			}
			TArray<FString> Parts;
			Rects.ParseIntoArrayWS(Parts);
			for (FString Part : Parts)
			{
				// (a rectangle with @up: only while an arm is raised)
				const bool bWhileUp = Part.RemoveFromEnd(TEXT("@up"));
				// (the numbers are joined by , or _: a console line breaks at a comma)
				Part.ReplaceCharInline(TEXT('_'), TEXT(','));
				TArray<FString> Values;
				Part.ParseIntoArray(Values, TEXT(","));
				if (Values.Num() == 4)
				{
					HideRects.Emplace(FVector4f(FCString::Atof(*Values[0]), FCString::Atof(*Values[1]), FCString::Atof(*Values[2]), FCString::Atof(*Values[3])),
						bWhileUp ? HiddenWhileAnArmIsUp : HiddenAlways);
				}
			}
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_HIDEUV setting_chars=%d entries=%d rects=%d outfit=%s size=%s"), HideUvSetting.Len(), Entries.Num(), HideRects.Num(), *WornOutfit->Name, *GetOutfitSizeName()));
	}
	OutfitFitTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Data, Size, Serial, Mesh, Rest = OutfitRest, Topology = OutfitTopology, Targets = MoveTemp(Targets), Body, PoseSet, PoseSections,
		PoseFitSettings, HideRects, bCorrectives, CorrectiveSettings, RelaxIterations, RelaxFactor, bRecalculateNormals, Cloth, bTransferWeights, bLegacy, ClearanceCm, ClearanceDepthCm,
		MobileExtraCm, Own, MobileBones, Mixed, LayerRule, OwnMask, bSlotsOwn, JumpBones, InpaintSettings, StretchBound]()
		{
			TSharedPtr<FMwhOutfitFitResult> Result = MakeShared<FMwhOutfitFitResult>();
			Result->Serial = Serial;
			Result->Size = Size;
			Result->Mesh = Mesh;
			const double Start = FPlatformTime::Seconds();
			MwhOutfitFit::FRbf Rbf;
			if (!MwhOutfitFit::Solve(*Data, Targets, Rbf))
			{
				Result->Error = TEXT("the size's RBF does not match its samples");
				return Result;
			}
			const double Solved = FPlatformTime::Seconds();
			// (how far the samples move, and how close the fitted samples land on their targets: an interpolating RBF puts
			// them on them)
			for (int32 Sample = 0; Sample < Targets.Num(); Sample += 7)
			{
				const FVector3f SampleRest = Data->SampleRestPositions[Sample];
				Result->MaxMoveCm = FMath::Max(Result->MaxMoveCm, FVector3f::Distance(Targets[Sample], SampleRest));
				Result->MaxResidualCm = FMath::Max(Result->MaxResidualCm, FVector3f::Distance(Rbf.Deform(SampleRest), Targets[Sample]));
			}
			MwhOutfitFit::DeformMesh(Rbf, *Rest, Result->Positions, Result->Tangents);
			if (Body.IsValid())
			{
				Body->Build();
				if (ClearanceCm > 0.f)
				{
					// (a garment the RBF left in the skin: out to the clearance, before the normals are made and the weights transferred; layers of
					// cloth that lie a few mm apart go out together, so the gap between them stays)
					MwhOutfitFit::FLayerRule Layers = LayerRule;
					for (int32 LodIndex = 0; LodIndex < Result->Positions.Num(); ++LodIndex)
					{
						Layers.Lod = LodIndex;
						MwhOutfitFit::PushOutOfBody(*Body, ClearanceCm, ClearanceDepthCm, Result->Positions[LodIndex], MobileBones.Get(), MobileExtraCm,
							Topology.IsValid() ? &Layers : nullptr, Mixed.Get());
					}
				}
			}
			if (bRecalculateNormals && Topology.IsValid())
			{
				// the resize graph recalculates the render normals of the resized cloth (its RecalculateRenderNormals variable)
				for (int32 Lod = 0; Lod < Result->Positions.Num() && Lod < Topology->Lods.Num(); ++Lod)
				{
					MwhOutfitFit::RecalculateNormals(Topology->Lods[Lod], Result->Positions[Lod], (*Rest)[Lod].BinormalSign, (*Rest)[Lod].bHighPrecisionTangents,
						Result->Tangents[Lod]);
				}
			}
			const double Deformed = FPlatformTime::Seconds();
			if (Body.IsValid() && bTransferWeights)
			{
				// the body's skin weights onto every LOD from the closest point on the body (the Creator's resize graph takes the
				// body's LOD of the same index; here its LOD0 for every LOD), relaxed on the cloth's relax selection
				Result->Weights.SetNum(Result->Positions.Num());
				Result->HiddenSides.SetNum(Result->Positions.Num());
				for (int32 Lod = 0; Lod < Result->Positions.Num(); ++Lod)
				{
					if (Result->Positions[Lod].IsEmpty())
					{
						continue;
					}
					const bool bTopology = Topology.IsValid() && Topology->Lods.IsValidIndex(Lod);
					TArray<MwhOutfitFit::FWeights> Weights;
					if (bLegacy && Topology.IsValid())
					{
						const double InpaintStart = FPlatformTime::Seconds();
						const MwhOutfitFit::FInpaintStats Stats = MwhOutfitFit::TransferWeightsInpaint(*Body, *Topology, Lod, Result->Positions[Lod], TransferInfluences,
							InpaintSettings, Weights);
						Result->InpaintMs += (FPlatformTime::Seconds() - InpaintStart) * 1000.0;
						if (Lod == 0)
						{
							Result->Inpaint = Stats;
						}
					}
					else
					{
						MwhOutfitFit::TransferWeights(*Body, Result->Positions[Lod], TransferInfluences, Weights);
					}
					if (bTopology && Data->RelaxSelection.IsValidIndex(Lod))
					{
						const TArray<uint8>& Selection = Data->RelaxSelection[Lod].Values;
						MwhOutfitFit::RelaxWeights(Topology->Lods[Lod], Selection, RelaxIterations, RelaxFactor, Weights, OutfitTuning::bRelaxSelectionAsFactor);
						Result->Relaxed += Lod == 0 ? Algo::CountIf(Selection, [](uint8 S) { return S > 0; }) : 0;
					}
					if (Own.IsValid() && Own->IsValidIndex(Lod) && !(*Own)[Lod].IsEmpty())
					{
						// (where the cloth hangs away from the body it skins as its maker rigged it)
						MwhOutfitFit::BlendWeights(*Body, Result->Positions[Lod], OutfitTuning::HybridNearMm * 0.1f, OutfitTuning::HybridFarMm * 0.1f, (*Own)[Lod], Weights);
					}
					if (OwnMask.IsValid() && OwnMask->IsValidIndex(Lod) && Own.IsValid() && Own->IsValidIndex(Lod) && (*Own)[Lod].Num() == Weights.Num())
					{
						// (the slots that skin with the garment's own weights alone)
						for (int32 V = 0; V < Weights.Num(); ++V)
						{
							if ((*OwnMask)[Lod].IsValidIndex(V) && (*OwnMask)[Lod][V] && !(*Own)[Lod][V].IsEmpty())
							{
								Weights[V] = (*Own)[Lod][V];
							}
						}
					}
					if (bSlotsOwn && bTopology)
					{
						// (the jumps in the weights between neighbours, as a ramp: the last step, after the garment's own weights are in. Only where the weights are
						// the garment's own, which no inpainting reaches: the inpainted ones are ramps already)
						const int32 Jumps = MwhOutfitFit::SmoothWeightJumps(Topology->Lods[Lod], OutfitTuning::SmoothJumpThreshold, OutfitTuning::SmoothJumpRings,
							OutfitTuning::SmoothJumps, OutfitTuning::SmoothJumpFactor, Weights, JumpBones.Get());
						Result->Smoothed += Lod == 0 ? Jumps : 0;
					}
					if (StretchBound.IsValid() && bTopology)
					{
						// (the weights as smooth as the cloth's stretch in a pose needs: after every step that makes weights, before the layers are locked together)
						const MwhOutfitFit::FStretchBoundStats Bounded = MwhOutfitFit::BoundWeightGradient(Topology->Lods[Lod], Result->Positions[Lod], *StretchBound, Weights);
						if (Lod == 0)
						{
							Result->Bounded = Bounded;
						}
					}
					if (PoseSet.IsValid() && PoseSections.IsValid() && PoseSections->IsValidIndex(Lod) && bTopology)
					{
						// (the weights round the shoulders, made for the poses: after the steps that make the neutral pose's weights)
						const double PoseFitStart = FPlatformTime::Seconds();
						const MwhOutfitFit::FPoseFitStats Fitted = MwhOutfitFit::FitWeightsToPoses(Topology->Lods[Lod], Result->Positions[Lod], *PoseSet, PoseFitSettings,
							(*PoseSections)[Lod].SectionOfVertex, (*PoseSections)[Lod].Bones, OwnMask.IsValid() && OwnMask->IsValidIndex(Lod) ? MakeArrayView((*OwnMask)[Lod]) : TConstArrayView<uint8>(), Weights);
						Result->PoseFitMs += (FPlatformTime::Seconds() - PoseFitStart) * 1000.0;
						if (Lod == 0)
						{
							Result->PoseFit = Fitted;
						}
					}
					if (bLegacy && bTopology)
					{
						// (the layers of the cooked shape skin together: the last step, after every step that moves one of a pair's weights on its own)
						const int32 Locked = MwhOutfitFit::LockLayerWeights(Topology->Lods[Lod], Weights);
						Result->LockedLayers += Lod == 0 ? Locked : 0;
					}
					if (bTopology && !HideRects.IsEmpty())
					{
						// (the triangles that are not drawn: the pieces of the garment mwh.Outfit.HideUv names, islands of its UV layout)
						const MwhOutfitFit::FTopology::FLod& TopologyLod = Topology->Lods[Lod];
						TArray<uint8>& Sides = Result->HiddenSides[Lod];
						if (Sides.IsEmpty())
						{
							Sides.Init(0, TopologyLod.Triangles.Num() / 3);
						}
						const int32 Hidden = MwhOutfitFit::MarkUvIslands(TopologyLod, HideRects, Sides);
						Result->HideRectCount = HideRects.Num();
						Result->bHideUv |= Lod == 0 && TopologyLod.UV0.Num() == TopologyLod.NumVertices;
						Result->HiddenTriangles += Lod == 0 ? Hidden : 0;
					}
					MwhOutfitFit::Quantize(Weights, Result->Weights[Lod]);
				}
			}
			if (Cloth.IsValid())
			{
				// the cloth's simulation meshes moved by the same RBF, each particle skinned with the body's weights where it lies
				Result->Cloth = Cloth;
				for (FMwhOutfitClothFit::FAsset& Item : Cloth->Assets)
				{
					Item.Positions.SetNumUninitialized(Item.Rest->Num());
					for (int32 Particle = 0; Particle < Item.Rest->Num(); ++Particle)
					{
						Item.Positions[Particle] = Rbf.Deform((*Item.Rest)[Particle]);
					}
					if (Body.IsValid() && ClearanceCm > 0.f)
					{
						// (a garment that keeps off the skin: its particles too, the render vertices of the cloth follow them)
						MwhOutfitFit::PushOutOfBody(*Body, ClearanceCm, ClearanceDepthCm, Item.Positions, MobileBones.Get(), MobileExtraCm, nullptr, Mixed.Get());
					}
					if (Body.IsValid() && !Item.bOwnWeightsOnly)
					{
						MwhOutfitFit::TransferWeights(*Body, Item.Positions, TransferInfluences, Item.Weights);
						if (Own.IsValid() && Item.Own.IsValid() && Item.Own->Num() == Item.Positions.Num())
						{
							// (as the render vertices: the cloth's own weights where it hangs away from the body)
							MwhOutfitFit::BlendWeights(*Body, Item.Positions, OutfitTuning::HybridNearMm * 0.1f, OutfitTuning::HybridFarMm * 0.1f, *Item.Own, Item.Weights);
						}
					}
				}
			}
			if (bCorrectives && Body.IsValid() && !Result->Weights.IsEmpty())
			{
				// (what the pose correctives are made from, once this fit is on its way to the screen)
				Result->Body = Body;
				Result->PoseSet = PoseSet;
				Result->Topology = Topology;
				Result->CorrectiveSettings = CorrectiveSettings;
			}
			Result->SolveMs = (Solved - Start) * 1000.0;
			Result->DeformMs = (Deformed - Solved) * 1000.0;
			Result->BodyMs = (FPlatformTime::Seconds() - Deformed) * 1000.0;
			Result->bOk = true;
			return Result;
		});
}

void AMwhLiveFace::ApplyOutfitWeights(const TArray<TArray<FSkelMeshSkinWeightInfo>>& Weights)
{
	bOutfitWeightsTransferred = false;
	USkeletalMesh* Shown = OutfitComponent->GetSkeletalMeshAsset();
	FSkeletalMeshRenderData* RenderData = Shown ? Shown->GetResourceForRendering() : nullptr;
	if (Weights.IsEmpty() || !RenderData || !BodyKit || !BodyKit->Mesh)
	{
		return;
	}
	// the body's bones -> the outfit mesh's (by name; a bone the outfit lacks: its nearest ancestor the outfit has)
	const FReferenceSkeleton& OutfitRef = Shown->GetRefSkeleton();
	const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
	const TArray<int32> OutfitBoneOfBodyBone = NearestBonesByName(BodyRef, OutfitRef);
	// (the pose correctives are made from the weights as the GPU has them: each section's bones only, named as the body's bones again)
	TSharedPtr<TArray<TArray<FSkelMeshSkinWeightInfo>>> GpuWeights;
	TArray<int32> BodyBoneOfOutfitBone;
	if (OutfitCorrectiveFit.IsValid() && OutfitCorrectiveFit->Mesh.Get() == Shown)
	{
		GpuWeights = MakeShared<TArray<TArray<FSkelMeshSkinWeightInfo>>>();
		GpuWeights->SetNum(Weights.Num());
		BodyBoneOfOutfitBone = BonesByName(OutfitRef, BodyRef);
		for (int32& Bone : BodyBoneOfOutfitBone)
		{
			Bone = FMath::Max(Bone, 0);
		}
	}
	int32 Applied = 0;
	for (int32 Lod = 0; Lod < Weights.Num() && Lod < RenderData->LODRenderData.Num(); ++Lod)
	{
		const FSkeletalMeshLODRenderData& LodData = RenderData->LODRenderData[Lod];
		if (Weights[Lod].Num() != int32(LodData.GetNumVertices()))
		{
			continue;
		}
		TArray<FSkelMeshSkinWeightInfo> OnOutfit = Weights[Lod];
		RemapBones(OnOutfit, OutfitBoneOfBodyBone);
		if (Lod == 0)
		{
			LogOutfitWeights(OnOutfit, LodData, OutfitRef, CVarOutfitMaxInfluences.GetValueOnGameThread());
		}
		if (const int32 Cap = CVarOutfitMaxInfluences.GetValueOnGameThread(); Cap > 0 && Cap < MAX_TOTAL_INFLUENCES)
		{
			// (the strongest first: the rest dropped and the kept ones scaled back to 255)
			MwhMesh::KeepStrongest(OnOutfit, Cap);
		}
		// The override as wide as the fit's weights are (MwhMesh::SetWideSkinWeightOverride; it was the switch mwh.Outfit.WideInfluences): a legacy garment's LOD
		// buffer holds 4 influences per vertex, and with the engine's override, sized by it, neighbouring vertices at the armpit and the shoulder kept different
		// sets of the dozen bones there and the smooth weights of the fit became a jump again (Docs/CONTENT_ROUND.md, fix8 round). The engine's override where the
		// wide one cannot be made
		MwhMesh::FitWeightsToLod(OnOutfit, LodData, OutfitRef, MAX_TOTAL_INFLUENCES);
		if (!MwhMesh::SetWideSkinWeightOverride(OutfitComponent, Lod, OnOutfit, MAX_TOTAL_INFLUENCES))
		{
			OutfitComponent->SetSkinWeightOverride(Lod, OnOutfit);
		}
		if (Lod == 0 && OutfitComponent->LODInfo.IsValidIndex(0) && OutfitComponent->LODInfo[0].OverrideSkinWeights)
		{
			// (a page line: what the override really holds, in the browser's console too)
			const FSkinWeightVertexBuffer& Buffer = *OutfitComponent->LODInfo[0].OverrideSkinWeights;
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_OVERRIDE wide=1 lod_buffer_influences=%d override_influences=%u unlimited=%d vertices=%u"),
				int32(LodData.GetVertexBufferMaxBoneInfluences()), Buffer.GetMaxBoneInfluences(), Buffer.GetVariableBonesPerVertex() ? 1 : 0, Buffer.GetNumVertices()));
		}
		if (Lod == 0)
		{
			OutfitWeightsLod0 = OnOutfit;
		}
		if (GpuWeights.IsValid())
		{
			TArray<FSkelMeshSkinWeightInfo>& OnBody = (*GpuWeights)[Lod];
			OnBody = OnOutfit;
			RemapBones(OnBody, BodyBoneOfOutfitBone);
		}
		++Applied;
	}
	bOutfitWeightsTransferred = Applied > 0;
	if (GpuWeights.IsValid())
	{
		LaunchOutfitCorrectives(OutfitCorrectiveFit, GpuWeights);
		OutfitCorrectiveFit.Reset();
	}
}

void AMwhLiveFace::OnOutfitFitted(TSharedPtr<FMwhOutfitFitResult> Result)
{
	bOutfitFitRunning = false;
	FittingSizeData = nullptr;
	if (!Result || Result->Serial != OutfitFitSerial || Result->Size != OutfitSize || !OutfitMesh || Result->Mesh.Get() != OutfitMesh)
	{
		// a newer fit or another size is wanted: it runs now
		if (bOutfitFitWanted)
		{
			LaunchOutfitFit();
		}
		return;
	}
	if (!Result->bOk)
	{
		UE_LOGF(LogMwhWardrobe, Error, "UE_RUN MWH_OUTFIT_FAILED item=%ls: %ls", *WornOutfit->Name, *Result->Error);
		bOutfitHeldForDrag = false;
		UpdateOutfitVisibility();
		return;
	}
	OutfitFitMs.Add(Result->SolveMs + Result->DeformMs + Result->BodyMs);
	OutfitLod0 = Result->Positions.IsEmpty() ? TArray<FVector3f>() : Result->Positions[0];
	++OutfitLod0Serial;
	OutfitRelaxed = Result->Relaxed;
	// (the triangles not to draw, per LOD: UpdateOutfitTrim writes them into the size mesh's index buffers when they are wanted)
	OutfitHiddenSides = MoveTemp(Result->HiddenSides);
	if (!Algo::AnyOf(OutfitHiddenSides, [](const TArray<uint8>& Sides) { return Algo::AnyOf(Sides, [](uint8 Side) { return Side != 0; }); }))
	{
		OutfitHiddenSides.Reset();
	}
	bOutfitTrimDirty = true;
	// the fitted positions into the size's mesh (shown or not yet: its buffers are its own)
	if (FSkeletalMeshRenderData* RenderData = OutfitMesh->GetResourceForRendering())
	{
		TSharedPtr<FMwhOutfitFitResult> Upload = Result;
		ENQUEUE_RENDER_COMMAND(MwhOutfitUpload)([RenderData, Upload](FRHICommandListImmediate& RHICmdList)
			{
				MwhMesh::Upload(RHICmdList, RenderData, Upload->Positions, Upload->Tangents);
			});
	}
	// (the size mesh's buffers hold this fit's shape now: the correctives of the fit before are gone, this fit's are made on a task)
	OutfitCorrectives.Reset();
	OutfitCorrectiveWeights.Reset();
	OutfitCorrectedLods.Reset();
	// (they are made from the weights as the GPU skins with them: once ApplyOutfitWeights has put this fit's on the mesh)
	OutfitCorrectiveFit = Result->Body.IsValid() ? Result : nullptr;
	OutfitCorrectiveWanted.Reset();
	OutfitCorrectiveWantedWeights.Reset();
	PendingOutfitWeights = MoveTemp(Result->Weights);
	PendingOutfitCloth = Result->Cloth;
	bOutfitFitReady = true;
	UpdateOutfitVisibility();
	// (a page line: the browser's console shows it in the Shipping build too, where the log is compiled out)
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_FIT item=%s size=%s samples=%d solve_ms=%.1f deform_ms=%.1f body_ms=%.1f sample_move_max_cm=%.2f sample_residual_max_cm=%.4f relaxed=%d smoothed_jumps=%d inpaint_ms=%.1f inpaint_vertices=%d inpaint_matched=%d inpaint_free=%d inpaint_unanchored=%d inpaint_iterations=%d locked_layers=%d weights=%d bound_edges=%d bound_relaxed=%d bound_passes=%d bound_left=%d posefit_ms=%.1f posefit_widened=%d posefit_refit=%d posefit_off_cm=%.2f posefit_off_after_cm=%.2f hidden_uv=%d hide_rects=%d uv0=%d %s"),
		*WornOutfit->Name, *GetOutfitSizeName(), WornSizeData ? WornSizeData->SampleVertices.Num() : 0, Result->SolveMs, Result->DeformMs, Result->BodyMs,
		Result->MaxMoveCm, Result->MaxResidualCm, Result->Relaxed, Result->Smoothed, Result->InpaintMs, Result->Inpaint.Vertices, Result->Inpaint.Matched, Result->Inpaint.Free,
		Result->Inpaint.Unanchored, Result->Inpaint.Iterations, Result->LockedLayers, bOutfitWeightsTransferred ? 1 : 0, Result->Bounded.ViolatingEdges, Result->Bounded.Relaxed,
		Result->Bounded.Passes, Result->Bounded.LeftViolating, Result->PoseFitMs, Result->PoseFit.Widened, Result->PoseFit.Refit, Result->PoseFit.OffBeforeCm,
		Result->PoseFit.OffAfterCm, Result->HiddenTriangles, Result->HideRectCount, Result->bHideUv ? 1 : 0, *MemoryLine()));
	if (bOutfitFitWanted)
	{
		LaunchOutfitFit();
	}
}

void AMwhLiveFace::ApplyOutfitTrim(USkeletalMesh* Mesh, const TArray<TArray<uint8>>* Sides, uint8 Mask)
{
	// The size mesh's index buffers with the wanted triangles made degenerate (all three indices the first's): the same number of indices, so the sections and the draw calls stay as
	// they are; written in place on the render thread, as the fitted positions are. The CPU copy of the indices is never changed: Mask 0 writes the whole mesh back.
	FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
	if (!RenderData)
	{
		return;
	}
	struct FTrim
	{
		TArray<TArray<uint32>> Indices;
	};
	TSharedPtr<FTrim> Trim = MakeShared<FTrim>();
	Trim->Indices.SetNum(RenderData->LODRenderData.Num());
	int32 Hidden = 0;
	for (int32 Lod = 0; Lod < Trim->Indices.Num(); ++Lod)
	{
		TArray<uint32>& Indices = Trim->Indices[Lod];
		if (!ReadIndices(Mesh, Lod, Indices) || !Sides || Mask == 0 || !Sides->IsValidIndex(Lod))
		{
			continue;
		}
		const TArray<uint8>& LodSides = (*Sides)[Lod];
		for (int32 T = 0; T < LodSides.Num() && T * 3 + 2 < Indices.Num(); ++T)
		{
			if (LodSides[T] & Mask)
			{
				Indices[T * 3 + 1] = Indices[T * 3];
				Indices[T * 3 + 2] = Indices[T * 3];
				Hidden += Lod == 0 ? 1 : 0;
			}
		}
	}
	ENQUEUE_RENDER_COMMAND(MwhOutfitTrim)([RenderData, Trim](FRHICommandListImmediate& RHICmdList)
		{
			for (int32 Lod = 0; Lod < RenderData->LODRenderData.Num() && Lod < Trim->Indices.Num(); ++Lod)
			{
				const TArray<uint32>& Indices = Trim->Indices[Lod];
				FSkeletalMeshLODRenderData& LodData = RenderData->LODRenderData[Lod];
				FRawStaticIndexBuffer16or32Interface* Buffer = LodData.MultiSizeIndexContainer.IsIndexBufferValid() ? LodData.MultiSizeIndexContainer.GetIndexBuffer() : nullptr;
				if (Indices.IsEmpty() || !Buffer || !Buffer->IndexBufferRHI.IsValid())
				{
					continue;
				}
				const uint32 Stride = Buffer->IndexBufferRHI->GetStride();
				const uint32 Bytes = uint32(Indices.Num()) * Stride;
				if ((Stride != 2 && Stride != 4) || Buffer->IndexBufferRHI->GetSize() < Bytes)
				{
					continue;
				}
				void* Gpu = RHICmdList.LockBuffer(Buffer->IndexBufferRHI, 0, Bytes, RLM_WriteOnly);
				if (Stride == 2)
				{
					uint16* Out = static_cast<uint16*>(Gpu);
					for (int32 I = 0; I < Indices.Num(); ++I)
					{
						Out[I] = uint16(Indices[I]);
					}
				}
				else
				{
					FMemory::Memcpy(Gpu, Indices.GetData(), Bytes);
				}
				RHICmdList.UnlockBuffer(Buffer->IndexBufferRHI);
			}
		});
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_TRIM mesh=%s mask=0x%02x lod0_hidden=%d"), Mesh ? *Mesh->GetName() : TEXT("-"), int32(Mask), Hidden));
}

void AMwhLiveFace::UpdateOutfitTrim()
{
	USkeletalMesh* Mesh = OutfitMesh;
	// (the mesh the buffers were last written for is not the wanted one: its buffers go back to the whole mesh, a size or a garment later)
	if (OutfitTrimMesh.Get() != Mesh)
	{
		if (OutfitTrimShown != 0 && OutfitTrimMesh.IsValid())
		{
			ApplyOutfitTrim(OutfitTrimMesh.Get(), nullptr, 0);
		}
		OutfitTrimShown = 0;
		OutfitTrimMesh = Mesh;
		bOutfitTrimDirty = true;
	}
	uint8 Wanted = 0;
	const bool bShown = Mesh && !OutfitHiddenSides.IsEmpty() && OutfitComponent && OutfitComponent->GetSkeletalMeshAsset() == Mesh && OutfitComponent->IsVisible() && ShownOutfit && BodyComponent;
	if (bShown)
	{
		Wanted = HiddenAlways;
		// (the arms as UpdateHiddenFaceCull measures them: the upper arm's angle from straight down; a few degrees of hysteresis, so an arm held at the edge does not flicker)
		constexpr float From = OutfitTuning::HideUvArmsFrom;
		int32 Limb = 0;
		for (int32 Side = 0; Side < 2; ++Side)
		{
			FVector Arm;
			if (GetUpperArm(Side, Arm))
			{
				const float Elevation = FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(float(-Arm.Z), -1.f, 1.f)));
				const uint8 Bit = uint8(1 << Limb);
				const bool bUp = (OutfitArmsUp & Bit) ? Elevation >= From - 6.f : Elevation >= From;
				OutfitArmsUp = bUp ? (OutfitArmsUp | Bit) : (OutfitArmsUp & ~Bit);
				++Limb;
			}
		}
		Wanted |= OutfitArmsUp;
	}
	if (Wanted != OutfitTrimShown || (bOutfitTrimDirty && Wanted != 0))
	{
		ApplyOutfitTrim(Mesh, &OutfitHiddenSides, Wanted);
		OutfitTrimShown = Wanted;
	}
	bOutfitTrimDirty = false;
}

void AMwhLiveFace::LaunchOutfitCorrectives(TSharedPtr<const FMwhOutfitFitResult> Fit, TSharedPtr<const TArray<TArray<FSkelMeshSkinWeightInfo>>> Weights)
{
	if (bOutfitCorrectiveRunning)
	{
		// (one at a time: the newest fit's are made when the running ones are done)
		OutfitCorrectiveWanted = Fit;
		OutfitCorrectiveWantedWeights = Weights;
		return;
	}
	OutfitCorrectiveWanted.Reset();
	OutfitCorrectiveWantedWeights.Reset();
	if (!Fit.IsValid() || !Weights.IsValid() || !Fit->Body.IsValid() || !Fit->PoseSet.IsValid() || !Fit->Topology.IsValid())
	{
		return;
	}
	bOutfitCorrectiveRunning = true;
	OutfitCorrectiveTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Fit, Weights]()
		{
			TSharedPtr<FMwhOutfitCorrectiveResult> Result = MakeShared<FMwhOutfitCorrectiveResult>();
			Result->Serial = Fit->Serial;
			Result->Mesh = Fit->Mesh;
			Result->Positions = Fit->Positions;
			Result->Limbs = Fit->PoseSet->Limbs;
			const double Start = FPlatformTime::Seconds();
			MwhOutfitFit::MakePoseCorrectives(*Fit->Topology, Fit->Positions, *Weights, *Fit->PoseSet, *Fit->Body, Fit->CorrectiveSettings, Result->Correctives);
			Result->Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
			return Result;
		});
}

void AMwhLiveFace::OnOutfitCorrectives(TSharedPtr<FMwhOutfitCorrectiveResult> Result)
{
	bOutfitCorrectiveRunning = false;
	if (OutfitCorrectiveWanted.IsValid())
	{
		// (a newer fit came meanwhile: these are for a shape that is no longer in the buffers)
		LaunchOutfitCorrectives(OutfitCorrectiveWanted, OutfitCorrectiveWantedWeights);
		return;
	}
	if (!Result || Result->Serial != OutfitFitSerial || !OutfitMesh || Result->Mesh.Get() != OutfitMesh || !BodyKit || !BodyKit->Mesh)
	{
		return;
	}
	// the joints the correctives follow, on the body's skeleton: per limb the trunk it hangs from (its skinning matrix needs its reference pose), its root and its next joint
	const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
	OutfitLimbJoints.Reset();
	for (const MwhOutfitFit::FPoseSet::FLimb& Limb : Result->Limbs)
	{
		FOutfitLimbJoints& Joints = OutfitLimbJoints.AddDefaulted_GetRef();
		const int32 Above = BodyRef.IsValidRawIndex(Limb.Girdle) ? BodyRef.GetRawParentIndex(Limb.Girdle) : INDEX_NONE;
		Joints.Trunk = Above != INDEX_NONE ? Above : Limb.Girdle;
		Joints.Root = Limb.Bone;
		Joints.Next = Limb.Next;
		FTransform Reference = FTransform::Identity;
		for (int32 Bone = Joints.Trunk; BodyRef.IsValidRawIndex(Bone); Bone = BodyRef.GetRawParentIndex(Bone))
		{
			Reference = Reference * (BodyRefPose.IsValidIndex(Bone) ? BodyRefPose[Bone] : BodyRef.GetRawRefBonePose()[Bone]);
		}
		Joints.TrunkReferenceInverse = Reference.Inverse().ToMatrixWithScale();
	}
	OutfitCorrectives = Result;
	OutfitCorrectiveWeights.Reset();
	const MwhOutfitFit::FPoseCorrectives& C = Result->Correctives;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_CORRECTIVES item=%s size=%s ms=%.1f poses=%d moved=%d smoothed=%d pushed=%d far=%d move_max_cm=%.2f rest_move_max_cm=%.2f lods=%d"),
		WornOutfit ? *WornOutfit->Name : TEXT("-"), *GetOutfitSizeName(), Result->Ms, C.Poses, C.Moved, C.Smoothed, C.Pushed, C.Far, C.MaxMoveCm, C.MaxRestMoveCm, C.Lods.Num()));
}

void AMwhLiveFace::UpdateOutfitCorrectives()
{
	USkeletalMesh* Mesh = OutfitMesh;
	FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
	const FMwhOutfitCorrectiveResult* Made = OutfitCorrectives.Get();
	if (!Made || !RenderData || Made->Mesh.Get() != Mesh || Made->Serial != OutfitFitSerial || !OutfitComponent || OutfitComponent->GetSkeletalMeshAsset() != Mesh || !BodyComponent)
	{
		return;
	}
	const MwhOutfitFit::FPoseCorrectives& C = Made->Correctives;
	const TArray<FTransform>& Pose = BodyComponent->GetComponentSpaceTransforms();
	const bool bOn = CVarOutfitPoseCorrectives.GetValueOnGameThread() != 0 && OutfitComponent->IsVisible() && !C.IsEmpty() && C.Directions.Num() == OutfitLimbJoints.Num();
	// how much of each key pose each limb takes where it points now (made in the arrays of the frame before: no allocation per frame)
	constexpr float From = OutfitTuning::PoseCorrectiveFrom;
	TArray<TArray<float>>& Wanted = OutfitCorrectiveScratch;
	Wanted.SetNum(C.Directions.Num());
	for (TArray<float>& Limb : Wanted)
	{
		Limb.Reset();
	}
	bool bAny = false;
	float Highest = 0.f;
	for (int32 L = 0; bOn && L < C.Directions.Num(); ++L)
	{
		const FOutfitLimbJoints& Joints = OutfitLimbJoints[L];
		if (!Pose.IsValidIndex(Joints.Trunk) || !Pose.IsValidIndex(Joints.Root) || !Pose.IsValidIndex(Joints.Next))
		{
			continue;
		}
		const FMatrix44f TrunkSkin(Joints.TrunkReferenceInverse * Pose[Joints.Trunk].ToMatrixWithScale());
		const FVector3f Direction = MwhOutfitFit::LimbDirection(TrunkSkin, FVector3f(Pose[Joints.Root].GetLocation()), FVector3f(Pose[Joints.Next].GetLocation()));
		MwhOutfitFit::PoseCorrectiveWeights(C.Directions[L], Direction, Wanted[L]);
		// (nothing while the arm itself is under the angle the keys start at, whatever keys lie near where it points: a walk's or a run's arm swing blends nothing in and
		// writes nothing, on a heavy body too, whose arms the limb fix holds further out than the clip has them; the blend comes in over the next 10 degrees)
		const float Elevation = MwhOutfitFit::LimbElevation(Direction);
		Highest = FMath::Max(Highest, Elevation);
		const float Raised = FMath::SmoothStep(From, From + 10.f, Elevation);
		for (int32 P = 0; P < Wanted[L].Num(); ++P)
		{
			// (only the keys that move something count; in steps of 1/128, so a still arm writes nothing)
			const bool bMoves = C.Lods[0].Keys.IsValidIndex(L) && C.Lods[0].Keys[L].IsValidIndex(P) && !C.Lods[0].Keys[L][P].Vertices.IsEmpty();
			Wanted[L][P] = bMoves ? FMath::RoundToFloat(Wanted[L][P] * Raised * 128.f) / 128.f : 0.f;
			bAny |= Wanted[L][P] > 0.f;
		}
	}
	const int32 NumLods = Made->Positions.Num();
	if (OutfitCorrectedLods.Num() != NumLods)
	{
		OutfitCorrectedLods.Init(LodHoldsFit, NumLods);
	}
	if (Wanted != OutfitCorrectiveWeights)
	{
		Swap(OutfitCorrectiveWeights, Wanted);
		for (uint8& State : OutfitCorrectedLods)
		{
			State = State == LodHoldsBlend ? LodHoldsOldBlend : State;
		}
	}
	// What is written: with a blend, the LOD on screen when it does not hold it yet (the others take it when they come on screen: a write per frame while an arm moves is one
	// buffer, not every LOD's); without one, every LOD that still holds a blend goes back to the fitted shape. The normals are made from the posed triangles on the GPU
	// (mwh.Outfit.PosedTangents): only positions are written, as the fit writes them.
	const double Start = FPlatformTime::Seconds();
	const int32 OnScreen = FMath::Clamp(OutfitComponent->GetPredictedLODLevel(), 0, FMath::Max(NumLods - 1, 0));
	TSharedPtr<TArray<TArray<FVector3f>>> Shape;
	int32 Written = 0;
	for (int32 Lod = 0; Lod < NumLods; ++Lod)
	{
		const bool bWrite = bAny ? Lod == OnScreen && OutfitCorrectedLods[Lod] != LodHoldsBlend : OutfitCorrectedLods[Lod] != LodHoldsFit;
		if (!bWrite || Made->Positions[Lod].IsEmpty())
		{
			continue;
		}
		if (!Shape.IsValid())
		{
			Shape = MakeShared<TArray<TArray<FVector3f>>>();
			Shape->SetNum(NumLods);
		}
		CorrectedOutfitLod(Lod, (*Shape)[Lod]);
		OutfitCorrectedLods[Lod] = bAny ? LodHoldsBlend : LodHoldsFit;
		Written += (*Shape)[Lod].Num();
	}
	if (CVarOutfitPoseCorrectiveTrace.GetValueOnGameThread() != 0)
	{
		// (a line a second: the writes in it, the game thread's time for one, and how far up an arm came)
		static double LastLine = 0.0, SumMs = 0.0;
		static int32 Writes = 0, Vertices = 0;
		static float HighestInLine = 0.f;
		const double Now = FPlatformTime::Seconds();
		HighestInLine = FMath::Max(HighestInLine, Highest);
		if (Shape.IsValid())
		{
			SumMs += (Now - Start) * 1000.0;
			++Writes;
			Vertices += Written;
		}
		if (Now - LastLine > 1.0)
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_CORRECTIVE_WRITES per_s=%d game_ms_each=%.3f vertices_each=%d lod_on_screen=%d arm_deg_max=%.0f"), Writes,
				Writes > 0 ? SumMs / Writes : 0.0, Writes > 0 ? Vertices / Writes : 0, OnScreen, HighestInLine));
			LastLine = Now;
			SumMs = 0.0;
			Writes = 0;
			Vertices = 0;
			HighestInLine = 0.f;
		}
	}
	if (!Shape.IsValid())
	{
		return;
	}
	ENQUEUE_RENDER_COMMAND(MwhOutfitCorrectives)([RenderData, Shape](FRHICommandListImmediate& RHICmdList)
		{
			MwhMesh::Upload(RHICmdList, RenderData, *Shape, TArray<TArray<uint8>>());
		});
	OutfitComponent->MarkRenderDynamicDataDirty();
}

void AMwhLiveFace::CorrectedOutfitLod(int32 Lod, TArray<FVector3f>& Out) const
{
	Out.Reset();
	const FMwhOutfitCorrectiveResult* Made = OutfitCorrectives.Get();
	if (!Made || !Made->Positions.IsValidIndex(Lod))
	{
		return;
	}
	// the fitted shape and each key's moves by the key's weight
	Out = Made->Positions[Lod];
	const MwhOutfitFit::FPoseCorrectives& C = Made->Correctives;
	for (int32 L = 0; C.Lods.IsValidIndex(Lod) && L < OutfitCorrectiveWeights.Num() && L < C.Lods[Lod].Keys.Num(); ++L)
	{
		for (int32 P = 0; P < OutfitCorrectiveWeights[L].Num() && P < C.Lods[Lod].Keys[L].Num(); ++P)
		{
			const float Weight = OutfitCorrectiveWeights[L][P];
			const MwhOutfitFit::FPoseCorrectives::FKey& Key = C.Lods[Lod].Keys[L][P];
			for (int32 I = 0; Weight > 0.f && I < Key.Vertices.Num(); ++I)
			{
				if (Out.IsValidIndex(Key.Vertices[I]))
				{
					Out[Key.Vertices[I]] += Key.Moves[I] * Weight;
				}
			}
		}
	}
}

void AMwhLiveFace::ShowFittedOutfitMesh()
{
	// the fitted size on the component, with its reference pose, materials, values and transferred weights, in one frame
	for (int32 Lod = 0; Lod < OutfitComponent->GetNumLODs(); ++Lod)
	{
		OutfitComponent->ClearSkinWeightOverride(Lod);
	}
	bOutfitWeightsTransferred = false;
	MwhMesh::MakeTangentMaskViews(OutfitMesh);
	if (WornOutfit && WornOutfit->ClearanceCm > 0.f)
	{
		// (a legacy garment: its weights are transferred and smoothed here, and its skinned normals do not follow the cloth round a raised arm)
		const bool bPosed = CVarOutfitPosedTangents.GetValueOnGameThread() != 0;
		const int32 Sections = MwhMesh::SetPosedTangents(OutfitMesh, bPosed);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_TANGENTS item=%s posed=%d sections=%d"), *WornOutfit->Name, bPosed ? 1 : 0, Sections));
	}
	OutfitComponent->SetSkeletalMeshAsset(OutfitMesh);
	OutfitComponent->SetLeaderPoseComponent(BodyComponent);
	OutfitComponent->bUseBoundsFromLeaderPoseComponent = true;
	ShownOutfit = WornOutfit;
	ShownBodyHiddenFaces = BodyHiddenMapOf(WornOutfit, WornSizeData);
	UpdateOutfitRefPose();
	const TArray<FSkeletalMaterial>& Materials = OutfitMesh->GetMaterials();
	for (int32 Index = 0; Index < Materials.Num(); ++Index)
	{
		if (UMaterialInstanceDynamic* Mid = InstanceOn(this, OutfitComponent->GetMaterial(Index), Materials[Index].MaterialInterface))
		{
			OutfitComponent->SetMaterial(Index, Mid);
		}
	}
	ApplyOutfitValues();
	OutfitShownWorldTime = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	++WardrobeRevision;
}

void AMwhLiveFace::UpdateOutfitVisibility()
{
	if (OutfitTexturesSince >= 0.0 && OutfitMesh)
	{
		// the size's textures at full resolution before it shows (a flat, blurry garment otherwise), and the outfit's hidden-face
		// maps (a blurred map leaves skin through the garment's edges)
		FString NotInYet;
		int32 Waiting = RequestMeshTextures(OutfitMesh, &NotInYet);
		if (WornOutfit)
		{
			const TArray<UTexture*> Maps = { BodyHiddenMapOf(WornOutfit, WornSizeData), WornOutfit->HeadHiddenFaces.Get() };
			Waiting += RequestTextures(Maps, NotInYet.IsEmpty() ? &NotInYet : nullptr);
		}
		if (Waiting > 0)
		{
			OutfitTextureLastPending = NotInYet;
		}
		if (Waiting == 0 || FPlatformTime::Seconds() - OutfitTexturesSince > TextureWaitSeconds)
		{
			UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_TEXTURES item=%ls waited_ms=%.0f not_in=%d fetched=%d last=%ls", WornOutfit ? *WornOutfit->Name : TEXT("-"),
				(FPlatformTime::Seconds() - OutfitTexturesSince) * 1000.0, Waiting, bOutfitFetching ? 1 : 0,
				OutfitTextureLastPending.IsEmpty() ? TEXT("-") : *OutfitTextureLastPending);
			OutfitTexturesSince = -1.0;
			OutfitTextureLastPending.Reset();
			bOutfitFetching = false;
		}
	}
	if (bOutfitFitReady && OutfitTexturesSince < 0.0 && OutfitMesh)
	{
		if (OutfitComponent->GetSkeletalMeshAsset() != OutfitMesh)
		{
			ShowFittedOutfitMesh();
		}
		if (!PendingOutfitWeights.IsEmpty())
		{
			ApplyOutfitWeights(PendingOutfitWeights);
			PendingOutfitWeights.Reset();
		}
		// the fitted size's cloth, and the body's colliders and tissue given to it (MwhLiveSecondary.cpp)
		ApplyOutfitCloth();
		OutfitComponent->MarkRenderDynamicDataDirty();
		bOutfitFitReady = false;
		bOutfitFitShown = true;
		// (a body drag's hold ends with the commit's fit on screen)
		bOutfitHeldForDrag = false;
	}
	const bool bShow = ShownOutfit && OutfitComponent->GetSkeletalMeshAsset() && bOutfitFitShown && !bOutfitHeldForDrag && !bOutfitHidden;
	if (bShow != OutfitComponent->IsVisible())
	{
		OutfitComponent->SetVisibility(bShow);
	}
	ApplyHiddenFaces();
}

// ---------------------------------------------------------------------------------------------------------------------
// Commits and ticks

void AMwhLiveFace::OnWardrobeCommit(bool bBody)
{
	// the grooms' bindings take the committed face's normals (TickWardrobe)
	++GroomBindShape;
	RebindGrooms();
	// the simulated grooms on the committed face and body: its shape and reference pose (followed during the edit already), and a
	// restart from the kinematic pose, as a groom bound again starts its simulation again
	RefreshHairSims(/*bShape*/ true, /*bPose*/ true, /*bReset*/ true);
	if (!WornOutfit)
	{
		return;
	}
	// a body edit can change the size the Creator picks; any commit moves the samples
	if (bBody || bOutfitPickWanted)
	{
		UpdateOutfitRefPose();
		PickOutfitSize();
	}
	else
	{
		LaunchOutfitFit();
	}
}

void AMwhLiveFace::TickWardrobe()
{
	if (bOutfitFitRunning && OutfitFitTask.IsValid() && OutfitFitTask.IsCompleted())
	{
		TSharedPtr<FMwhOutfitFitResult> Result = OutfitFitTask.GetResult();
		OutfitFitTask = {};
		OnOutfitFitted(Result);
	}
	if (bOutfitCorrectiveRunning && OutfitCorrectiveTask.IsValid() && OutfitCorrectiveTask.IsCompleted())
	{
		TSharedPtr<FMwhOutfitCorrectiveResult> Result = OutfitCorrectiveTask.GetResult();
		OutfitCorrectiveTask = {};
		OnOutfitCorrectives(Result);
	}
	TickWebPrefetch();
	TickCardMode();
	TickBodyPrefetch();
	// (the textures drawn now marked as drawn for the texture streamer, where the RHI does not do it)
	MwhStreaming::MarkDrawnTextures(GetWorld());
	// every worn groom's binding holds the committed face's vertex normals at its roots, as the Creator's bindings, built again on
	// its preview face after an edit, do (a binding built on the archetype's face turns each strand by the difference of the two
	// faces' normals: Walter's upper lashes hung across the iris); new or streamed root data is written when it arrives
	{
		TArray<UGroomComponent*, TInlineAllocator<8>> Grooms;
		for (UGroomComponent* Groom : GroomComponents)
		{
			Grooms.Add(Groom);
		}
		MwhGroomBinding::Update(Grooms, FaceComponent, GroomBindShape);
	}
	for (const FGroomSlotState& State : GroomSlots)
	{
		if (State.BakedWaitSince >= 0.0)
		{
			ApplyBakedGrooms();   // (a baked texture waits to be in before the face shows it)
			break;
		}
	}
	// a simulated groom's solver starting (natively in an editor build: Epic's solver compiling, the hair not following meanwhile)
	for (int32 Slot = 0; Slot < GroomSlots.Num(); ++Slot)
	{
		FGroomSlotState& State = GroomSlots[Slot];
		if (State.SimWaitSince < 0.0)
		{
			continue;
		}
		const double Waited = FPlatformTime::Seconds() - State.SimWaitSince;
		if (IsGroomSimulationRunning(Slot))
		{
			UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_HAIRSIM_STARTED slot=%ls item=%ls solver=%ls waited_ms=%.0f", MwhWardrobe::SlotName(EMwhGroomSlot(Slot)),
				*State.Shown, UsesHairSimPlugin() ? TEXT("mwhhairsim") : TEXT("niagara"), Waited * 1000.0);
			State.SimWaitSince = -1.0;
		}
		else if (Waited > SimStartTimeoutSeconds)
		{
			UE_LOGF(LogMwhWardrobe, Warning, "UE_RUN MWH_HAIRSIM_NOT_STARTED slot=%ls item=%ls solver=%ls after_s=%.0f: shown without its simulation",
				MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *State.Shown, UsesHairSimPlugin() ? TEXT("mwhhairsim") : TEXT("niagara"), Waited);
			State.SimWaitSince = -1.0;
		}
	}
	if (bOutfitPickWanted && CanPickOutfitSize())
	{
		PickOutfitSize();
	}
	else if (bOutfitPickWanted && BodyStatus == EBodyStatus::Failed)
	{
		// the outfit needs the body, which could not load: the pick is dropped (picking the outfit again tries the body again)
		bOutfitPickWanted = false;
		UE_LOGF(LogMwhWardrobe, Error, "UE_RUN MWH_OUTFIT_FAILED item=%ls (the body could not load: %ls)", *Wardrobe.Outfit.Item, *BodyStatusText);
		const FString Outfit = Wardrobe.Outfit.Item;
		SetWardrobeError(TEXT("The outfit could not be fitted because the body did not load. Check your connection, then press Retry."),
			[this, Outfit]() { SetOutfit(Outfit); });
		Wardrobe.Outfit = OutfitBefore;
		LoadOutfit();
	}
	// the Creator hides the outfit while the body is dragged and shows the skin in its Clay material meanwhile
	// (FMetaHumanCharacterClothVisibilityBase::UpdateClothVisibility); both come back with the commit's fit
	if (IsBodyEditing() && !bOutfitHeldForDrag && OutfitComponent->IsVisible())
	{
		bOutfitHeldForDrag = true;
		UpdateOutfitVisibility();
	}
	else if (bOutfitHeldForDrag && !IsBodyEditing() && !HasWorkInFlight() && BodyCommitsInFlight == 0 && !IsOutfitFitting() && !bOutfitPickWanted
		&& OutfitLoading.IsEmpty() && !bOutfitFitReady && OutfitTexturesSince < 0.0)
	{
		// (a drag that changed nothing the outfit follows: no body work queued or running, no fit to wait for; a drag's commit
		// is queued when the drag ends, so until it has run the outfit would show its fit to the body before the drag)
		bOutfitHeldForDrag = false;
		UpdateOutfitVisibility();
	}
	SetClayForDrag((bOutfitHeldForDrag && WornOutfit != nullptr) || bClayPreview);
	if (OutfitTexturesSince >= 0.0)
	{
		UpdateOutfitVisibility();
	}
	// (the maps follow what is on screen; set again only on a change)
	ApplyHiddenFaces();
	// the grooms' textures at full resolution (the cards' atlases above all): the sign stays up until they are in
	for (int32 Slot = 0; Slot < GroomSlots.Num(); ++Slot)
	{
		FGroomSlotState& State = GroomSlots[Slot];
		if (State.TexturesSince >= 0.0)
		{
			const int32 Waiting = GroomComponents[Slot]->GroomAsset ? RequestGroomTextures(GroomComponents[Slot]) : 0;
			if (Waiting == 0 || FPlatformTime::Seconds() - State.TexturesSince > TextureWaitSeconds)
			{
				UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_GROOM_TEXTURES slot=%ls item=%ls waited_ms=%.0f not_in=%d", MwhWardrobe::SlotName(EMwhGroomSlot(Slot)),
					*State.Shown, (FPlatformTime::Seconds() - State.TexturesSince) * 1000.0, Waiting);
				State.TexturesSince = -1.0;
			}
		}
	}
	// the first frame each new item is on screen: from the pick (fetch, load, bind or fit) to that frame
	const double WorldTime = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	for (int32 Slot = 0; Slot < GroomSlots.Num(); ++Slot)
	{
		FGroomSlotState& State = GroomSlots[Slot];
		UGroomComponent* Component = GroomComponents[Slot];
		if (State.FirstFrameMs < 0.0 && State.AppliedWorldTime >= 0.0 && !State.Shown.IsEmpty() && Component->IsVisible() && State.TexturesSince < 0.0
			&& Component->GetLastRenderTimeOnScreen() > State.AppliedWorldTime)
		{
			State.FirstFrameMs = (FPlatformTime::Seconds() - State.RequestedAt) * 1000.0;
			UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_GROOM_SHOWN slot=%ls item=%ls load_ms=%.0f first_frame_ms=%.0f %ls",
				MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *State.Shown, State.LoadMs, State.FirstFrameMs, *MemoryLine());
		}
	}
	if (OutfitShownWorldTime >= 0.0 && OutfitFirstFrameMs < 0.0 && OutfitComponent->IsVisible()
		&& OutfitComponent->GetLastRenderTimeOnScreen() > OutfitShownWorldTime)
	{
		OutfitFirstFrameMs = (FPlatformTime::Seconds() - OutfitRequestedAt) * 1000.0;
		OutfitShownWorldTime = -1.0;
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_SHOWN item=%ls size=%ls load_ms=%.0f first_frame_ms=%.0f %ls", ShownOutfit ? *ShownOutfit->Name : TEXT("-"),
			*GetOutfitSizeName(), OutfitLoadMs, OutfitFirstFrameMs, *MemoryLine());
	}
}

void AMwhLiveFace::TickWebPrefetch()
{
	using MwhWebPrefetch::EState;
	const double Now = FPlatformTime::Seconds();
	for (int32 Slot = 0; Slot < GroomSlots.Num(); ++Slot)
	{
		FGroomSlotState& State = GroomSlots[Slot];
		if (!State.Prefetch)
		{
			continue;
		}
		const MwhWebPrefetch::FStatus S = MwhWebPrefetch::Get(State.Prefetch);
		State.PrefetchLoaded = S.Loaded;
		State.PrefetchTotal = S.Total;
		const TCHAR* SlotName = MwhWardrobe::SlotName(EMwhGroomSlot(Slot));
		if (State.bPrefetching)
		{
			if (S.State == EState::Done || S.State == EState::Nothing)
			{
				State.bPrefetching = false;
				UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_GROOM_PREFETCHED slot=%ls item=%ls bytes=%lld ms=%.0f%ls", SlotName, *State.InFlight, S.Total,
					(Now - State.RequestedAt) * 1000.0, S.State == EState::Nothing ? TEXT(" (nothing listed)") : TEXT(""));
				StartGroomLoad(Slot);
			}
			else if (S.State == EState::Failed || S.Quiet > PrefetchQuietSeconds)
			{
				// its own download failed (the worker retried it once): one more try from the start (only the bytes still missing are
				// fetched), then what was worn before comes back
				const FString Item = State.InFlight;
				UE_LOGF(LogMwhWardrobe, Warning, "UE_RUN MWH_GROOM_PREFETCH_FAILED slot=%ls item=%ls loaded=%lld total=%lld quiet_s=%.0f", SlotName, *Item, S.Loaded,
					S.Total, S.Quiet);
				DropGroomPrefetch(Slot, true);
				State.InFlight.Reset();
				State.bFetching = false;
				OnGroomFailed(Slot, Item, S.State == EState::Failed ? TEXT("its download failed") : TEXT("its download stopped"));
			}
			continue;
		}
		// The package load after the prefetch: a download of the item's own files that fails meanwhile (a read past the prefetched
		// bytes) gives it up after StalledFetchSeconds: let go, and failed without the second try, which would join the same load
		if (State.bFetching && !State.InFlight.IsEmpty() && S.Failures > State.FailuresAtLoad)
		{
			if (State.StalledSince < 0.0)
			{
				State.StalledSince = Now;
			}
			else if (Now - State.StalledSince > StalledFetchSeconds)
			{
				const FString Item = State.InFlight;
				UE_LOGF(LogMwhWardrobe, Warning, "UE_RUN MWH_GROOM_STALLED slot=%ls item=%ls fetch_s=%.1f failed_downloads=%d", SlotName, *Item, Now - State.RequestedAt,
					S.Failures - State.FailuresAtLoad);
				StopGroomFetch(Slot);
				State.StalledSince = -1.0;
				State.Retries = 1;
				OnGroomFailed(Slot, Item, TEXT("its download failed"));
			}
		}
	}
	if (!OutfitPrefetch)
	{
		return;
	}
	const MwhWebPrefetch::FStatus S = MwhWebPrefetch::Get(OutfitPrefetch);
	OutfitPrefetchLoaded = S.Loaded;
	OutfitPrefetchTotal = S.Total;
	if (bOutfitPrefetching)
	{
		if (S.State == EState::Done || S.State == EState::Nothing)
		{
			bOutfitPrefetching = false;
			UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_PREFETCHED item=%ls bytes=%lld ms=%.0f", *OutfitLoading, S.Total, (Now - OutfitRequestedAt) * 1000.0);
			OutfitSizeLoading != INDEX_NONE ? StartOutfitSizeLoad(OutfitSizeLoading) : StartOutfitAssetLoad();
		}
		else if (S.State == EState::Failed || S.Quiet > PrefetchQuietSeconds)
		{
			UE_LOGF(LogMwhWardrobe, Warning, "UE_RUN MWH_OUTFIT_PREFETCH_FAILED item=%ls loaded=%lld total=%lld quiet_s=%.0f", *OutfitLoading, S.Loaded, S.Total, S.Quiet);
			DropOutfitPrefetch(true);
			OutfitSizeLoading = INDEX_NONE;
			bOutfitPickQueued = false;
			OnOutfitFailed(S.State == EState::Failed ? TEXT("its download failed") : TEXT("its download stopped"));
		}
		return;
	}
	if (bOutfitFetching && !OutfitLoading.IsEmpty() && S.Failures > OutfitFailuresAtLoad)
	{
		if (OutfitStalledSince < 0.0)
		{
			OutfitStalledSince = Now;
		}
		else if (Now - OutfitStalledSince > StalledFetchSeconds)
		{
			UE_LOGF(LogMwhWardrobe, Warning, "UE_RUN MWH_OUTFIT_STALLED item=%ls fetch_s=%.1f failed_downloads=%d", *OutfitLoading, Now - OutfitRequestedAt,
				S.Failures - OutfitFailuresAtLoad);
			CancelLoad(OutfitLoad);
			OutfitStalledSince = -1.0;
			OutfitSizeLoading = INDEX_NONE;
			bOutfitPickQueued = false;
			OutfitRetries = 1;
			OnOutfitFailed(TEXT("its download failed"));
		}
	}
}

bool AMwhLiveFace::IsWardrobeLoading() const
{
	// only fetches (an item, or a size, not in memory yet, and then its textures; a card mode's atlases; the body an outfit
	// needs): a refit after an edit, or a size worn before in this visit, is no fetch and shows no sign
	return WardrobeLoadingLine(nullptr, false);
}

void AMwhLiveFace::GetWardrobeBytes(int64& OutLoaded, int64& OutTotal) const
{
	OutLoaded = 0;
	OutTotal = 0;
	for (const FGroomSlotState& State : GroomSlots)
	{
		if (!State.InFlight.IsEmpty() && State.bFetching)
		{
			OutLoaded += State.PrefetchLoaded;
			OutTotal += State.PrefetchTotal;
		}
	}
	if (!OutfitLoading.IsEmpty() && bOutfitFetching)
	{
		OutLoaded += OutfitPrefetchLoaded;
		OutTotal += OutfitPrefetchTotal;
	}
	if (BodyStatus == EBodyStatus::Loading)
	{
		OutLoaded += BodyPrefetchLoaded;
		OutTotal += BodyPrefetchTotal;
	}
}

FString AMwhLiveFace::GetWardrobeLoadingText(bool bWithBytes) const
{
	FString Line;
	WardrobeLoadingLine(&Line, bWithBytes);
	return Line;
}

bool AMwhLiveFace::WardrobeLoadingLine(FString* OutLine, bool bWithBytes) const
{
	// Every fetch on its way in one line, the most urgent first (the order they are fetched in: brows and lashes, facial hair, the
	// hair, the outfit, the body), the first by name, the others counted, and the bytes of their downloads (in the browser); else
	// the textures or the simulation start a shown item waits for. Without OutLine: only whether there is one (asked several times
	// a frame: no text is made)
	TArray<TPair<int32, FString>> Names;
	for (int32 Slot = 0; Slot < GroomSlots.Num(); ++Slot)
	{
		const FGroomSlotState& State = GroomSlots[Slot];
		if (!State.InFlight.IsEmpty() && State.bFetching)
		{
			if (!OutLine)
			{
				return true;
			}
			Names.Add({ PrefetchPriority(Slot), FString::Printf(TEXT("the %s %s"), *SlotWord(Slot), *TileName(GroomLibrary, State.InFlight)) });
		}
	}
	if (!OutfitLoading.IsEmpty() && bOutfitFetching)
	{
		if (!OutLine)
		{
			return true;
		}
		// (the outfit, or the outfit and a size of it: "<item> <size>")
		FString Item = OutfitLoading, Size;
		OutfitLoading.Split(TEXT(" "), &Item, &Size);
		const FString& Name = TileName(OutfitLibrary, Item);
		Names.Add({ OutfitPrefetchPriority, Size.IsEmpty() ? FString::Printf(TEXT("the outfit %s"), *Name) : FString::Printf(TEXT("the outfit %s, size %s"), *Name, *Size) });
	}
	if (BodyStatus == EBodyStatus::Loading)
	{
		if (!OutLine)
		{
			return true;
		}
		Names.Add({ BodyPrefetchPriority, bOutfitPickWanted ? FString(TEXT("the body for the outfit")) : FString(TEXT("the MetaHuman body (first use only)")) });
	}
	if (!Names.IsEmpty())
	{
		Names.StableSort([](const TPair<int32, FString>& A, const TPair<int32, FString>& B) { return A.Key < B.Key; });
		FString& Line = *OutLine;
		Line = TEXT("Loading ") + Names[0].Value;
		if (Names.Num() == 2)
		{
			Line += TEXT(" and ") + Names[1].Value;
		}
		else if (Names.Num() > 2)
		{
			Line += FString::Printf(TEXT(" and %d more"), Names.Num() - 1);
		}
		if (bWithBytes)
		{
			int64 Loaded = 0, Total = 0;
			GetWardrobeBytes(Loaded, Total);
			const FString Bytes = MwhWebPrefetch::BytesText(Loaded, Total);
			Line += Bytes.IsEmpty() ? FString() : TEXT(": ") + Bytes;
		}
		return true;
	}
	if (OutfitTexturesSince >= 0.0 && bOutfitFetching)
	{
		if (OutLine)
		{
			*OutLine = TEXT("Loading the outfit's textures");
		}
		return true;
	}
	for (int32 Slot = 0; Slot < GroomSlots.Num(); ++Slot)
	{
		const FGroomSlotState& State = GroomSlots[Slot];
		if (State.TexturesSince >= 0.0 && !State.Shown.IsEmpty())
		{
			if (OutLine)
			{
				*OutLine = FString::Printf(TEXT("Loading the textures of the %s %s"), *SlotWord(Slot), *TileName(GroomLibrary, State.Shown));
			}
			return true;
		}
	}
	for (int32 Slot = 0; Slot < GroomSlots.Num(); ++Slot)
	{
		const FGroomSlotState& State = GroomSlots[Slot];
		if (State.SimWaitSince >= 0.0 && !State.Shown.IsEmpty())
		{
			if (OutLine)
			{
				*OutLine = FString::Printf(TEXT("Starting the simulation of the %s %s"), *SlotWord(Slot), *TileName(GroomLibrary, State.Shown));
			}
			return true;
		}
	}
	return false;
}

int64 AMwhLiveFace::GetWardrobeLoadedBytes() const
{
	int64 Loaded = 0, Total = 0;
	GetWardrobeBytes(Loaded, Total);
	return Loaded;
}

double AMwhLiveFace::GetWardrobeLoadingSeconds() const
{
	// since the start of the earliest fetch the sign counts (each fetch its own clock: an item and then its textures are one fetch)
	double Since = -1.0;
	auto Take = [&Since](double At) { Since = Since < 0.0 ? At : FMath::Min(Since, At); };
	for (const FGroomSlotState& State : GroomSlots)
	{
		if (!State.InFlight.IsEmpty() && State.bFetching)
		{
			Take(State.RequestedAt);
		}
	}
	if (!OutfitLoading.IsEmpty() && bOutfitFetching)
	{
		Take(OutfitRequestedAt);
	}
	if (BodyStatus == EBodyStatus::Loading)
	{
		Take(BodyLoadStart);
	}
	if (Since >= 0.0)
	{
		return FPlatformTime::Seconds() - Since;
	}
	if (bOutfitFetching && OutfitTexturesSince >= 0.0)
	{
		return FPlatformTime::Seconds() - OutfitRequestedAt;
	}
	for (const FGroomSlotState& State : GroomSlots)
	{
		if (State.TexturesSince >= 0.0 && !State.Shown.IsEmpty())
		{
			return FPlatformTime::Seconds() - State.SignSince;
		}
	}
	for (const FGroomSlotState& State : GroomSlots)
	{
		if (State.SimWaitSince >= 0.0 && !State.Shown.IsEmpty())
		{
			return FPlatformTime::Seconds() - State.SimWaitSince;
		}
	}
	return 0.0;
}

// ---------------------------------------------------------------------------------------------------------------------
// Hair simulation

bool AMwhLiveFace::UsesHairSimPlugin()
{
	// (the project's configuration: Config/DefaultEngine.ini has Epic's solver on, Config/Wasm/WasmEngine.ini off)
	static const IConsoleVariable* Simulation = IConsoleManager::Get().FindConsoleVariable(TEXT("r.HairStrands.Simulation"));
	return Simulation && Simulation->GetInt() == 0;
}

void AMwhLiveFace::UpdateHairSim(int32 Slot)
{
	FGroomSlotState& State = GroomSlots[Slot];
	UGroomComponent* Groom = GroomComponents[Slot];
	const FMwhGroomItem* Def = GroomLibrary && !State.Shown.IsEmpty() ? GroomLibrary->Find(State.Shown) : nullptr;
	const bool bSimulates = Def && Def->bSimulation && Groom->GroomAsset;
	// (the sign waits for the solver: natively Epic's, compiled on demand in an editor build; here the CPU one, a frame or two)
	State.SimWaitSince = bSimulates ? FPlatformTime::Seconds() : -1.0;
	if (!UsesHairSimPlugin())
	{
		return;   // natively Epic's solver runs on the groom component itself
	}
	UMwhHairSimAsset* Asset = bSimulates ? Def->SimAsset.Get() : nullptr;
	TObjectPtr<UMwhHairSimComponent>& Sim = HairSimComponents[Slot];
	if (!Asset)
	{
		if (Sim)
		{
			Sim->SetGroom(nullptr, nullptr);
		}
		if (bSimulates)
		{
			UE_LOGF(LogMwhWardrobe, Warning, "UE_RUN MWH_HAIRSIM_NONE slot=%ls item=%ls: the groom simulates in the Creator but has no sim asset in this build",
				MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *State.Shown);
			State.SimWaitSince = -1.0;
		}
		return;
	}
	if (!Sim)
	{
		Sim = NewObject<UMwhHairSimComponent>(this, FName(*FString::Printf(TEXT("HairSim_%s"), MwhWardrobe::SlotName(EMwhGroomSlot(Slot)))));
		Sim->RegisterComponent();
		// (after this actor's tick, which sets the wind the frame's solve feels: AttachSecondary has the same for the tissue's component)
		Sim->AddTickPrerequisiteActor(this);
	}
	Sim->SetGroom(Groom, Asset);
	// the face as it is now (its shape; its reference pose override is read when the simulation starts), from its rest pose
	if (FaceLods.IsValidIndex(0) && !FaceLods[0].IsEmpty())
	{
		Sim->SetTargetRestPositions(FaceLods[0]);
	}
	Sim->ResetSimulation();
	// the body under the head as the hair meets it (MwhLiveSecondary.cpp)
	bHairCapsulesDirty = true;
}

void AMwhLiveFace::RefreshHairSims(bool bShape, bool bPose, bool bReset)
{
	for (UMwhHairSimComponent* Sim : HairSimComponents)
	{
		if (!Sim || !Sim->GetGroom())
		{
			continue;
		}
		if (bShape && FaceLods.IsValidIndex(0) && !FaceLods[0].IsEmpty())
		{
			Sim->SetTargetRestPositions(FaceLods[0]);
			// (the face's skin the hair meets moved with it)
			++FaceSkinSerial;
		}
		if (bPose)
		{
			Sim->RefreshTargetReferencePose();
		}
		if (bReset)
		{
			Sim->ResetSimulation();
		}
	}
	if (bReset && !UsesHairSimPlugin())
	{
		// Epic's solver (natively): a committed edit restarts it from the rest guides too, as the Creator does (it rebuilds the
		// grooms' bindings on every commit and their solvers start again); left running, it flung the long hair about for half a
		// second after a body commit moved the head (H1 review round 1, Saved/H1/fix_r1/commit_snap_sheet.jpg)
		for (UGroomComponent* Groom : GroomComponents)
		{
			if (Groom && Groom->GroomAsset && Groom->NiagaraComponents.Num() > 0)
			{
				Groom->ResetSimulation();
			}
		}
	}
}

bool AMwhLiveFace::IsGroomSimulationRunning(int32 Slot) const
{
	const UGroomComponent* Groom = GroomComponents.IsValidIndex(Slot) ? GroomComponents[Slot].Get() : nullptr;
	const FMwhGroomItem* Def = GroomLibrary && GroomSlots.IsValidIndex(Slot) ? GroomLibrary->Find(GroomSlots[Slot].Shown) : nullptr;
	if (!Groom || !Groom->GroomAsset || !Groom->IsVisible() || !Def || !Def->bSimulation)
	{
		return true;   // nothing to simulate
	}
	if (UsesHairSimPlugin())
	{
		// (the CPU solver switched off: the grooms show their rest guides, nothing to wait for)
		static const IConsoleVariable* Enable = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.HairSim.Enable"));
		const UMwhHairSimComponent* Sim = HairSimComponents.IsValidIndex(Slot) ? HairSimComponents[Slot].Get() : nullptr;
		return !Sim || !Sim->GetSimAsset() || (Enable && Enable->GetInt() == 0) || Sim->GetStats().Frames > 0;
	}
	// Epic's solver: every group's Niagara component active (a group that does not simulate at the groom's LOD has none)
	for (const UNiagaraComponent* Niagara : Groom->NiagaraComponents)
	{
		if (Niagara && Niagara->GetAsset() && !Niagara->IsActive())
		{
			return false;
		}
	}
	return true;
}

void AMwhLiveFace::LogHairSim(const FString& Tag, bool bWaitForCompile)
{
	for (int32 Slot = 0; Slot < GroomComponents.Num() && GroomSlots.IsValidIndex(Slot); ++Slot)
	{
		UGroomComponent* Groom = GroomComponents[Slot];
		const FGroomSlotState& State = GroomSlots[Slot];
		const FMwhGroomItem* Def = GroomLibrary ? GroomLibrary->Find(State.Shown) : nullptr;
		if (!Groom->GroomAsset || !Def)
		{
			continue;
		}
		if (UsesHairSimPlugin())
		{
			const UMwhHairSimComponent* Sim = HairSimComponents.IsValidIndex(Slot) ? HairSimComponents[Slot].Get() : nullptr;
			const FMwhHairSimStats Stats = Sim ? Sim->GetStats() : FMwhHairSimStats();
			UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_HAIRSIM tag=%ls slot=%ls item=%ls simulates=%d solver=mwhhairsim asset=%ls feeding=%d groups=%d strands=%d points=%d quality=%d solve_ms=%.2f game_ms=%.3f frames=%lld visible=%d",
				*Tag, MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *State.Shown, Def->bSimulation ? 1 : 0, Sim && Sim->GetSimAsset() ? *Sim->GetSimAsset()->GetName() : TEXT("none"),
				Stats.bFeeding ? 1 : 0, Stats.Groups, Stats.Strands, Stats.Points, Stats.Quality, Stats.SolveMs, Stats.GameThreadMs, Stats.Frames, Groom->IsVisible() ? 1 : 0);
			continue;
		}
		if (Groom->NiagaraComponents.IsEmpty())
		{
			UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_HAIRSIM tag=%ls slot=%ls item=%ls simulates=%d solver=none visible=%d", *Tag, MwhWardrobe::SlotName(EMwhGroomSlot(Slot)),
				*State.Shown, Def->bSimulation ? 1 : 0, Groom->IsVisible() ? 1 : 0);
		}
		for (int32 Group = 0; Group < Groom->NiagaraComponents.Num(); ++Group)
		{
			UNiagaraComponent* Niagara = Groom->NiagaraComponents[Group];
			UNiagaraSystem* System = Niagara ? Niagara->GetAsset() : nullptr;
			double WaitedS = 0.0;
#if WITH_EDITORONLY_DATA
			// an editor build compiles the solver's scripts and shaders on demand; until then it does nothing and the guides stay at
			// rest. A capture of simulated hair waits for it (dev and test runs only: a cooked game has them compiled)
			if (System && bWaitForCompile)
			{
				const double Start = FPlatformTime::Seconds();
				System->WaitForCompilationComplete(/*bIncludingGPUShaders*/ true, /*bShowProgress*/ false);
				WaitedS = FPlatformTime::Seconds() - Start;
			}
#endif
			UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_HAIRSIM tag=%ls slot=%ls item=%ls simulates=%d solver=niagara group=%d system=%ls active=%d ready=%d compile_wait_s=%.1f visible=%d",
				*Tag, MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *State.Shown, Def->bSimulation ? 1 : 0, Group, System ? *System->GetName() : TEXT("none"),
				Niagara && Niagara->IsActive() ? 1 : 0, System && System->IsReadyToRun() ? 1 : 0, WaitedS, Groom->IsVisible() ? 1 : 0);
		}
	}
}

void AMwhLiveFace::GetHairSimFrame(float& OutSolveMaxMs, float& OutSolveSumMs, float& OutGameMs, int32& OutQuality, int32& OutFeeding,
	float* OutRenderWaitMs) const
{
	OutSolveMaxMs = 0.f;
	OutSolveSumMs = 0.f;
	OutGameMs = 0.f;
	OutQuality = 0;
	OutFeeding = 0;
	if (OutRenderWaitMs)
	{
		*OutRenderWaitMs = 0.f;
	}
	for (const UMwhHairSimComponent* Sim : HairSimComponents)
	{
		if (Sim && Sim->GetStats().bFeeding)
		{
			const FMwhHairSimStats Stats = Sim->GetStats();
			// (each groom's solve is wall time on the workers; the grooms' solves are launched one after another in the frame and
			// overlap: the largest and the sum bound the frame's)
			OutSolveMaxMs = FMath::Max(OutSolveMaxMs, Stats.SolveMs);
			OutSolveSumMs += Stats.SolveMs;
			OutGameMs += Stats.GameThreadMs;
			OutQuality = FMath::Max(OutQuality, Stats.Quality);
			++OutFeeding;
			if (OutRenderWaitMs)
			{
				// (the grooms' feed commands run one after another on the render thread: their waits add up)
				*OutRenderWaitMs += Stats.RenderWaitMs;
			}
		}
	}
}

double AMwhLiveFace::GetOutfitFitSeconds() const
{
	return bOutfitFitRunning ? FPlatformTime::Seconds() - OutfitFitStartedAt : 0.0;
}

FString AMwhLiveFace::GetOutfitSizeName() const
{
	return WornOutfit && WornOutfit->Sizes.IsValidIndex(OutfitSize) ? WornOutfit->Sizes[OutfitSize].Name : FString();
}

TArray<FString> AMwhLiveFace::GetOutfitSizeNames() const
{
	TArray<FString> Names;
	if (WornOutfit)
	{
		for (const FMwhOutfitSize& S : WornOutfit->Sizes)
		{
			Names.Add(S.Name);
		}
	}
	return Names;
}

void AMwhLiveFace::LogWardrobe(const FString& Tag) const
{
	for (int32 Slot = 0; Slot < GroomComponents.Num() && GroomSlots.IsValidIndex(Slot); ++Slot)
	{
		const UGroomComponent* Component = GroomComponents[Slot];
		const FGroomSlotState& State = GroomSlots[Slot];
		const FMwhGroomItem* Def = GroomLibrary ? GroomLibrary->Find(State.Shown) : nullptr;
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_WARDROBE tag=%ls slot=%ls item=%ls visible=%d cards=%d forced_lod=%d lods=%d binding=%ls curves=%d points=%d load_ms=%.0f first_frame_ms=%.0f",
			*Tag, MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), State.Shown.IsEmpty() ? TEXT("none") : *State.Shown, Component->IsVisible() ? 1 : 0,
			Component->bUseCards ? 1 : 0, Component->GetForcedLOD(), Component->GetNumLODs(),
			Component->BindingAsset ? *Component->BindingAsset->GetName() : TEXT("none"), Def ? Def->Curves : 0, Def ? Def->Points : 0, State.LoadMs, State.FirstFrameMs);
		if (Component->bUseCards && Component->GroomAsset)
		{
			// the cards' atlases: size, the mips in memory against the mips it can have, streaming state
			TArray<UTexture*> Textures;
			MwhStreaming::CardAtlases(Component->GroomAsset, Textures);
			for (UTexture* Texture : Textures)
			{
				if (UTexture2D* T = Cast<UTexture2D>(Texture))
				{
					UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_CARD_TEXTURE tag=%ls slot=%ls texture=%ls size=%dx%d mips=%d resident_mips=%d streamable=%d forced=%d fully_in=%d lod_group=%d",
						*Tag, MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *T->GetName(), T->GetSizeX(), T->GetSizeY(), T->GetNumMips(), T->GetNumResidentMips(),
						T->IsStreamable() ? 1 : 0, T->bForceMiplevelsToBeResident ? 1 : 0, T->IsFullyStreamedIn() ? 1 : 0, int32(T->LODGroup));
				}
			}
		}
	}
	// the hidden-face maps: their mips in memory against the mips they have (a blurred map leaves skin through the garment)
	if (ShownOutfit)
	{
		for (const UTexture2D* T : { ShownBodyHiddenFaces.Get(), ShownOutfit->HeadHiddenFaces.Get() })
		{
			if (T)
			{
				UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_HIDDEN_FACES tag=%ls texture=%ls size=%dx%d mips=%d resident_mips=%d forced=%d", *Tag, *T->GetName(),
					T->GetSizeX(), T->GetSizeY(), T->GetNumMips(), T->GetNumResidentMips(), T->bForceMiplevelsToBeResident ? 1 : 0);
			}
		}
	}
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_WARDROBE tag=%ls outfit=%ls size=%ls visible=%d lod0_vertices=%d fits=%d fit_med_ms=%.1f fit_max_ms=%.1f load_ms=%.0f first_frame_ms=%.0f relaxed=%d weights=%d rebinds=%d rebind_med_ms=%.2f rebind_max_ms=%.2f eyelash_cards=%.0f %ls",
		*Tag, ShownOutfit ? *ShownOutfit->Name : TEXT("none"), *GetOutfitSizeName(), OutfitComponent->IsVisible() ? 1 : 0, OutfitLod0.Num(), OutfitFitMs.Num(),
		Median(OutfitFitMs), MaxOf(OutfitFitMs), OutfitLoadMs, OutfitFirstFrameMs, OutfitRelaxed, bOutfitWeightsTransferred ? 1 : 0,
		RebindMs.Num(), Median(RebindMs), MaxOf(RebindMs), Appearance ? Appearance->GetEyelashCardOpacity() : -1.f, *MemoryLine());
}

void AMwhLiveFace::DumpOutfit(const FString& Name) const
{
	const FString Folder = FPaths::ProjectSavedDir() / TEXT("MwhDumps");
	auto Save = [&Folder](const FString& File, const void* Data, int64 Bytes)
	{
		return FFileHelper::SaveArrayToFile(TArrayView<const uint8>(static_cast<const uint8*>(Data), Bytes), *(Folder / File));
	};
	const bool bOk = !OutfitLod0.IsEmpty() && Save(Name + TEXT(".bin"), OutfitLod0.GetData(), OutfitLod0.Num() * sizeof(FVector3f));
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_DUMP name=%ls ok=%d floats=%d path=%ls", *Name, bOk ? 1 : 0, OutfitLod0.Num() * 3,
		*FPaths::ConvertRelativePathToFull(Folder / (Name + TEXT(".bin"))));
	// the body it was fitted to, in the same space (the body's LOD0 render positions): Tools/p5_outfit_gap.py
	Save(Name + TEXT("_body.bin"), BodyLod0.GetData(), BodyLod0.Num() * sizeof(FVector3f));
	// the skin weights the GPU skins it with (section-fitted, the outfit mesh's bones): int32 bones then uint8 weights per influence;
	// and the body's LOD0 weights the transfer read, in the same layout
	auto SaveWeights = [&Save](const FString& File, TConstArrayView<FSkelMeshSkinWeightInfo> In)
	{
		TArray<uint8> Bytes;
		for (const FSkelMeshSkinWeightInfo& W : In)
		{
			Bytes.Append(reinterpret_cast<const uint8*>(W.Bones), sizeof(W.Bones));
			Bytes.Append(W.Weights, sizeof(W.Weights));
		}
		Save(File, Bytes.GetData(), Bytes.Num());
	};
	SaveWeights(Name + TEXT("_weights.bin"), OutfitWeightsLod0);
	SaveWeights(Name + TEXT("_bodyweights.bin"), BodyModelWeightsLod0);
	// the garment's own cooked rest shape (on the body it was made for), its triangles, its first UV channel and the body's triangles: what the
	// fit started from (Tools/garments/analyze_dump.py reads them)
	if (OutfitRest.IsValid() && OutfitRest->Num() > 0)
	{
		const FMwhFaceLodLayout& Rest0 = (*OutfitRest)[0];
		Save(Name + TEXT("_rest.bin"), Rest0.Positions.GetData(), Rest0.Positions.Num() * sizeof(FVector3f));
	}
	if (OutfitTopology.IsValid() && OutfitTopology->Lods.Num() > 0)
	{
		const MwhOutfitFit::FTopology::FLod& Lod = OutfitTopology->Lods[0];
		Save(Name + TEXT("_tris.bin"), Lod.Triangles.GetData(), Lod.Triangles.Num() * sizeof(int32));
		Save(Name + TEXT("_uv.bin"), Lod.UV0.GetData(), Lod.UV0.Num() * sizeof(FVector2f));
	}
	Save(Name + TEXT("_body_tris.bin"), BodyIndicesLod0.GetData(), BodyIndicesLod0.Num() * sizeof(uint32));
	// the outfit as the GPU skins it in the body's current pose, on the CPU
	TArray<FVector3f> Posed, PosedBody;
	if (SkinOutfitAndBodyLod0(Posed, PosedBody))
	{
		Save(Name + TEXT("_posed.bin"), Posed.GetData(), Posed.Num() * sizeof(FVector3f));
		Save(Name + TEXT("_body_posed.bin"), PosedBody.GetData(), PosedBody.Num() * sizeof(FVector3f));
	}
	// a skeleton's bones: index, name and parent per line
	auto SaveBones = [&Folder](const FString& File, const FReferenceSkeleton& Ref)
	{
		FString Text;
		for (int32 Bone = 0; Bone < Ref.GetRawBoneNum(); ++Bone)
		{
			Text += FString::Printf(TEXT("%d\t%ls\t%d\n"), Bone, *Ref.GetBoneName(Bone).ToString(), Ref.GetRawParentIndex(Bone));
		}
		FFileHelper::SaveStringToFile(Text, *(Folder / File));
	};
	// the outfit skeleton's bones (the weights file's bone indices are its)
	if (const USkeletalMesh* Shown = OutfitComponent->GetSkeletalMeshAsset())
	{
		SaveBones(Name + TEXT("_bones.txt"), Shown->GetRefSkeleton());
		// each LOD0 section's vertices and the bones it skins with (a vertex's weights can only name these)
		FString Sections;
		if (const FSkeletalMeshRenderData* RenderData = Shown->GetResourceForRendering(); RenderData && RenderData->LODRenderData.Num() > 0)
		{
			for (const FSkelMeshRenderSection& Section : RenderData->LODRenderData[0].RenderSections)
			{
				Sections += FString::Printf(TEXT("%u\t%u\t%d"), Section.BaseVertexIndex, Section.NumVertices, int32(Section.MaterialIndex));
				for (const FBoneIndexType Bone : Section.BoneMap)
				{
					Sections += FString::Printf(TEXT("\t%d"), int32(Bone));
				}
				Sections += TEXT("\n");
			}
		}
		FFileHelper::SaveStringToFile(Sections, *(Folder / (Name + TEXT("_sections.txt"))));
	}
	// the body skeleton's bones, their reference pose (component space) and their skinning matrices in the pose shown (row vectors, as FMatrix44f)
	TArray<FMatrix44f> BodyRef, BodySkin;
	if (BodySkinMatrices(BodyRef, BodySkin))
	{
		SaveBones(Name + TEXT("_bodybones.txt"), BodyKit->Mesh->GetRefSkeleton());
		Save(Name + TEXT("_bodyref.bin"), BodyRef.GetData(), BodyRef.Num() * sizeof(FMatrix44f));
		Save(Name + TEXT("_bodymats.bin"), BodySkin.GetData(), BodySkin.Num() * sizeof(FMatrix44f));
	}
	// ... and the outfit component's own skinning matrices, per bone of the outfit's skeleton, as the renderer takes them (the follower's inverse reference
	// matrices times the leader's pose): a garment that is whole skinned with the body's matrices and torn on screen differs here
	TArray<FMatrix44f> OutfitSkin;
	OutfitComponent->GetCurrentRefToLocalMatrices(OutfitSkin, 0);
	Save(Name + TEXT("_outfitmats.bin"), OutfitSkin.GetData(), OutfitSkin.Num() * sizeof(FMatrix44f));
}

bool AMwhLiveFace::BodySkinMatrices(TArray<FMatrix44f>& OutRef, TArray<FMatrix44f>& OutSkin) const
{
	OutRef.Reset();
	OutSkin.Reset();
	const TArray<FTransform>& Pose = BodyComponent->GetComponentSpaceTransforms();
	if (!BodyKit || !BodyKit->Mesh || Pose.IsEmpty())
	{
		return false;
	}
	// each body bone's skinning: from the rebound reference pose (component space) to the pose shown now
	const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
	TArray<FTransform> RefCS;
	RefCS.SetNum(BodyRef.GetRawBoneNum());
	OutRef.SetNum(BodyRef.GetRawBoneNum());
	OutSkin.SetNum(BodyRef.GetRawBoneNum());
	for (int32 Bone = 0; Bone < BodyRef.GetRawBoneNum(); ++Bone)
	{
		const FTransform Local = BodyRefPose.IsValidIndex(Bone) ? BodyRefPose[Bone] : BodyRef.GetRawRefBonePose()[Bone];
		const int32 Parent = BodyRef.GetRawParentIndex(Bone);
		RefCS[Bone] = Parent == INDEX_NONE ? Local : Local * RefCS[Parent];
		OutRef[Bone] = FMatrix44f(RefCS[Bone].ToMatrixWithScale());
		// (as the engine makes it: the inverse reference matrix times the pose's; a helper joint the rig scales is not a rigid motion)
		OutSkin[Bone] = FMatrix44f(RefCS[Bone].Inverse().ToMatrixWithScale() * (Pose.IsValidIndex(Bone) ? Pose[Bone] : RefCS[Bone]).ToMatrixWithScale());
	}
	return true;
}

void AMwhLiveFace::AddOutfitPose(const FString& Name)
{
	const TArray<FTransform>& Pose = BodyComponent->GetComponentSpaceTransforms();
	if (!BodyKit || !BodyKit->Mesh || Pose.IsEmpty())
	{
		return;
	}
	const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
	const int32 NumBones = BodyRef.GetRawBoneNum();
	if (OutfitPoseBake.Bones.Num() != NumBones)
	{
		// (the first pose of a bake: the bones, and the reference pose the body shown is bound in)
		OutfitPoseBake = MwhOutfitFit::FBakedPoses();
		for (int32 Bone = 0; Bone < NumBones; ++Bone)
		{
			OutfitPoseBake.Bones.Add(BodyRef.GetBoneName(Bone).ToString());
			OutfitPoseBake.Reference.Add(FTransform3f(BodyRefPose.IsValidIndex(Bone) ? BodyRefPose[Bone] : BodyRef.GetRawRefBonePose()[Bone]));
		}
	}
	TArray<FTransform3f>& Local = OutfitPoseBake.Poses.AddDefaulted_GetRef();
	for (int32 Bone = 0; Bone < NumBones; ++Bone)
	{
		const int32 Parent = BodyRef.GetRawParentIndex(Bone);
		const FTransform At = Pose.IsValidIndex(Bone) ? Pose[Bone] : FTransform::Identity;
		Local.Add(FTransform3f(Parent != INDEX_NONE && Pose.IsValidIndex(Parent) ? At.GetRelativeTransform(Pose[Parent]) : At));
	}
	OutfitPoseBake.Names.Add(Name);
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_POSES added=%ls poses=%d bones=%d", *Name, OutfitPoseBake.Poses.Num(), NumBones);
}

bool AMwhLiveFace::SaveOutfitPoses()
{
	const FString File = OutfitPosesFile();
	const bool bOk = !OutfitPoseBake.Poses.IsEmpty() && OutfitPoseBake.Save(File);
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_POSES saved=%d poses=%d file=%ls", bOk ? 1 : 0, OutfitPoseBake.Poses.Num(), *File);
	OutfitPoseBake = MwhOutfitFit::FBakedPoses();
	// (the next fit reads the new file)
	OutfitPoses.Reset();
	bOutfitPosesRead = false;
	return bOk;
}

FString AMwhLiveFace::OutfitPosesFile()
{
	return FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir() / TEXT("MwhRig/OutfitPoses.bin"));
}

TSharedPtr<const MwhOutfitFit::FPoseSet> AMwhLiveFace::MakeOutfitPoseSet()
{
	if (!bOutfitPosesRead)
	{
		bOutfitPosesRead = true;
		TSharedPtr<MwhOutfitFit::FBakedPoses> Read = MakeShared<MwhOutfitFit::FBakedPoses>();
		const bool bOk = Read->Load(OutfitPosesFile());
		OutfitPoses = bOk ? Read : nullptr;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_POSES read=%d poses=%d bones=%d"), bOk ? 1 : 0, Read->Poses.Num(), Read->Bones.Num()));
	}
	if (!OutfitPoses.IsValid() || !BodyKit || !BodyKit->Mesh)
	{
		return nullptr;
	}
	const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
	const int32 NumBones = BodyRef.GetRawBoneNum();
	TArray<FName> Names;
	TArray<int32> Parents;
	TArray<FTransform> Reference;
	for (int32 Bone = 0; Bone < NumBones; ++Bone)
	{
		Names.Add(BodyRef.GetBoneName(Bone));
		Parents.Add(BodyRef.GetRawParentIndex(Bone));
		Reference.Add(BodyRefPose.IsValidIndex(Bone) ? BodyRefPose[Bone] : BodyRef.GetRawRefBonePose()[Bone]);
	}
	TSharedPtr<MwhOutfitFit::FPoseSet> Set = MakeShared<MwhOutfitFit::FPoseSet>();
	OutfitPoses->ForBody(Names, Parents, Reference, *Set);
	// the arms: the clavicle ends the trunk, the upper arm turns, the forearm and the hand go with it
	for (const TCHAR* Side : { TEXT("_l"), TEXT("_r") })
	{
		MwhOutfitFit::FPoseSet::FLimb Arm;
		Arm.Girdle = BodyRef.FindRawBoneIndex(FName(*(FString(TEXT("clavicle")) + Side)));
		Arm.Bone = BodyRef.FindRawBoneIndex(FName(*(FString(TEXT("upperarm")) + Side)));
		Arm.Next = BodyRef.FindRawBoneIndex(FName(*(FString(TEXT("lowerarm")) + Side)));
		if (Arm.Girdle != INDEX_NONE && Arm.Bone != INDEX_NONE)
		{
			Set->Limbs.Add(Arm);
		}
	}
	return Set->IsValid() ? Set : nullptr;
}

TSharedPtr<const TArray<FMwhOutfitSectionBones>> AMwhLiveFace::MakeOutfitSectionBones() const
{
	const FSkeletalMeshRenderData* RenderData = OutfitMesh ? OutfitMesh->GetResourceForRendering() : nullptr;
	if (!RenderData || !BodyKit || !BodyKit->Mesh)
	{
		return nullptr;
	}
	// the outfit mesh's bones as the body's, by name
	const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
	const TArray<int32> BodyBone = BonesByName(OutfitMesh->GetRefSkeleton(), BodyRef);
	TSharedPtr<TArray<FMwhOutfitSectionBones>> Out = MakeShared<TArray<FMwhOutfitSectionBones>>();
	Out->SetNum(RenderData->LODRenderData.Num());
	for (int32 Lod = 0; Lod < RenderData->LODRenderData.Num(); ++Lod)
	{
		const FSkeletalMeshLODRenderData& LodData = RenderData->LODRenderData[Lod];
		FMwhOutfitSectionBones& Sections = (*Out)[Lod];
		Sections.SectionOfVertex.Init(0, LodData.GetNumVertices());
		for (int32 Index = 0; Index < LodData.RenderSections.Num(); ++Index)
		{
			const FSkelMeshRenderSection& Section = LodData.RenderSections[Index];
			TBitArray<>& Bones = Sections.Bones.Emplace_GetRef(false, BodyRef.GetRawBoneNum());
			for (const FBoneIndexType Bone : Section.BoneMap)
			{
				if (BodyBone.IsValidIndex(Bone) && BodyBone[Bone] != INDEX_NONE)
				{
					Bones[BodyBone[Bone]] = true;
				}
			}
			for (uint32 V = Section.BaseVertexIndex; V < Section.BaseVertexIndex + Section.NumVertices && V < LodData.GetNumVertices(); ++V)
			{
				Sections.SectionOfVertex[V] = Index;
			}
		}
	}
	return Out;
}

bool AMwhLiveFace::SkinOutfitAndBodyLod0(TArray<FVector3f>& OutOutfit, TArray<FVector3f>& OutBody) const
{
	OutOutfit.Reset();
	OutBody.Reset();
	const USkeletalMesh* Shown = OutfitComponent->GetSkeletalMeshAsset();
	const TArray<FTransform>& Pose = BodyComponent->GetComponentSpaceTransforms();
	if (!Shown || !BodyKit || !BodyKit->Mesh || OutfitWeightsLod0.Num() != OutfitLod0.Num() || Pose.IsEmpty() || BodyWeightsLod0.Num() != BodyLod0.Num())
	{
		return false;
	}
	const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
	TArray<FMatrix44f> BodyRefMatrices, BodySkin;
	BodySkinMatrices(BodyRefMatrices, BodySkin);
	auto Skin = [](TConstArrayView<FVector3f> Rest, TConstArrayView<FSkelMeshSkinWeightInfo> Weights, TConstArrayView<int32> BoneToSkin,
		TConstArrayView<FMatrix44f> Matrices, TArray<FVector3f>& Out)
	{
		Out.SetNumZeroed(Rest.Num());
		for (int32 V = 0; V < Rest.Num(); ++V)
		{
			const FSkelMeshSkinWeightInfo& W = Weights[V];
			for (int32 I = 0; I < MAX_TOTAL_INFLUENCES && W.Weights[I] > 0; ++I)
			{
				const int32 M = BoneToSkin.IsValidIndex(W.Bones[I]) ? BoneToSkin[W.Bones[I]] : INDEX_NONE;
				if (Matrices.IsValidIndex(M))
				{
					Out[V] += Matrices[M].TransformPosition(Rest[V]) * (W.Weights[I] / 255.f);
				}
			}
		}
	};
	TArray<int32> Identity;
	for (int32 Bone = 0; Bone < BodyRef.GetRawBoneNum(); ++Bone)
	{
		Identity.Add(Bone);
	}
	Skin(BodyLod0, BodyWeightsLod0, Identity, BodySkin, OutBody);
	// the outfit's bones are the body's by name (its reference pose is the body's rebound one); with a pose corrective blended in: the shape the
	// GPU skins, whichever LOD holds it on screen
	TArray<FVector3f> Corrected;
	CorrectedOutfitLod(0, Corrected);
	Skin(Corrected.Num() == OutfitLod0.Num() ? Corrected : OutfitLod0, OutfitWeightsLod0, BonesByName(Shown->GetRefSkeleton(), BodyRef), BodySkin, OutOutfit);
	return true;
}

void AMwhLiveFace::CheckOutfit(const FString& Tag) const
{
	TArray<FVector3f> Outfit, Body;
	if (!SkinOutfitAndBodyLod0(Outfit, Body) || BodyIndicesLod0.IsEmpty())
	{
		UE_LOGF(LogMwhWardrobe, Warning, "UE_RUN MWH_OUTFIT_CHECK tag=%ls none (no fitted outfit or body)", *Tag);
		return;
	}
	// how deep each outfit vertex is inside the posed body (along the closest triangle's normal)
	MwhOutfitFit::FBodySurface Surface;
	TArray<MwhOutfitFit::FWeights> NoWeights;
	NoWeights.SetNum(Body.Num());
	Surface.AddPart(Body, BodyIndicesLod0, NoWeights);
	Surface.Build();
	int32 Inside[3] = { 0, 0, 0 };
	float Deepest = 0.f;
	// (the vertices more than 5 mm inside, one line each, for a closer look at where they are: mwh.Outfit.CheckDump 1)
	FString DumpText;
	const FSkeletalMeshRenderData* ShownRenderData = CVarOutfitCheckDump.GetValueOnGameThread() != 0 && OutfitMesh ? OutfitMesh->GetResourceForRendering() : nullptr;
	const FStaticMeshVertexBuffer* ShownVertices = ShownRenderData && ShownRenderData->LODRenderData.Num() > 0
		? &ShownRenderData->LODRenderData[0].StaticVertexBuffers.StaticMeshVertexBuffer : nullptr;
	for (int32 Vertex = 0; Vertex < Outfit.Num(); ++Vertex)
	{
		const FVector3f& P = Outfit[Vertex];
		int32 Triangle;
		FVector3f Bary;
		if (!Surface.ClosestPoint(P, Triangle, Bary))
		{
			continue;
		}
		const FVector3f BodyNormal = Surface.TriangleNormal(Triangle);
		const float Depth = -FVector3f::DotProduct(P - Surface.PointAt(Triangle, Bary), BodyNormal);
		Inside[0] += Depth > 0.5f ? 1 : 0;
		Inside[1] += Depth > 1.f ? 1 : 0;
		Inside[2] += Depth > 2.f ? 1 : 0;
		Deepest = FMath::Max(Deepest, Depth);
		if (ShownVertices && Depth > 0.5f && Vertex < int32(ShownVertices->GetNumVertices()))
		{
			const FVector3f Normal = FVector3f(ShownVertices->VertexTangentZ(Vertex));
			DumpText += FString::Printf(TEXT("%d,%.2f,%.2f,%.2f,%.2f,%.2f\n"), Vertex, P.X, P.Y, P.Z, Depth, FVector3f::DotProduct(Normal, BodyNormal));
		}
	}
	if (!DumpText.IsEmpty())
	{
		FFileHelper::SaveStringToFile(DumpText, *(FPaths::ProjectSavedDir() / TEXT("MwhDumps") / (Tag + TEXT("_inside.csv"))));
	}
	// how far its edges stretch against the fitted A pose (a tear or a sheet of cloth pulled across a gap stretches)
	float MostStretched = 0.f;
	int32 Stretched[3] = { 0, 0, 0 };
	float MostGrowth = 0.f;
	int32 Flipped = 0;
	int32 WorstEdge[2] = { INDEX_NONE, INDEX_NONE };
	if (OutfitTopology.IsValid() && OutfitTopology->Lods.IsValidIndex(0) && OutfitTopology->Lods[0].NumVertices == Outfit.Num())
	{
		const MwhOutfitFit::FTopology::FLod& Lod = OutfitTopology->Lods[0];
		for (int32 A = 0; A < Lod.NumVertices; ++A)
		{
			for (int32 N = Lod.NeighborStart[A]; N < Lod.NeighborStart[A + 1]; ++N)
			{
				const int32 B = Lod.Neighbors[N];
				const float Rest = FVector3f::Distance(OutfitLod0[A], OutfitLod0[B]);
				if (B <= A || Rest < 0.05f)
				{
					continue;
				}
				const float Posed = FVector3f::Distance(Outfit[A], Outfit[B]);
				const float Ratio = Posed / Rest;
				// (an edge that grew by more than 2 cm to more than three times its fitted length: the sliver of a jump in the weights)
				Stretched[2] += Ratio > 3.f && Posed - Rest > 2.f ? 1 : 0;
				MostGrowth = FMath::Max(MostGrowth, Posed - Rest);
				if (Ratio > MostStretched)
				{
					MostStretched = Ratio;
					WorstEdge[0] = A;
					WorstEdge[1] = B;
				}
				Stretched[0] += Ratio > 1.5f ? 1 : 0;
				Stretched[1] += Ratio > 2.f ? 1 : 0;
			}
		}
		// (the edges the pose folded back: two triangles that lay flat against each other in the fitted pose (their normals within 60 degrees) and face away from each other now (more than 90
		// degrees apart): the shards of a jump in the weights, black or see-through. A rotation of the arm turns both triangles together and counts for nothing)
		const int32 NumTriangles = Lod.Triangles.Num() / 3;
		TArray<FVector3f> FitNormal, NowNormal;
		FitNormal.SetNumUninitialized(NumTriangles);
		NowNormal.SetNumUninitialized(NumTriangles);
		for (int32 T = 0; T < NumTriangles; ++T)
		{
			const int32 A = Lod.Triangles[3 * T], B = Lod.Triangles[3 * T + 1], C = Lod.Triangles[3 * T + 2];
			const bool bValid = A < Lod.NumVertices && B < Lod.NumVertices && C < Lod.NumVertices;
			FitNormal[T] = bValid ? FVector3f::CrossProduct(OutfitLod0[C] - OutfitLod0[A], OutfitLod0[B] - OutfitLod0[A]).GetSafeNormal() : FVector3f::ZeroVector;
			NowNormal[T] = bValid ? FVector3f::CrossProduct(Outfit[C] - Outfit[A], Outfit[B] - Outfit[A]).GetSafeNormal() : FVector3f::ZeroVector;
		}
		TMap<uint64, int32> EdgeTriangle;
		for (int32 T = 0; T < NumTriangles; ++T)
		{
			for (int32 E = 0; E < 3; ++E)
			{
				const int32 A = Lod.Triangles[3 * T + E], B = Lod.Triangles[3 * T + (E + 1) % 3];
				const uint64 Key = (uint64(FMath::Min(A, B)) << 32) | uint64(FMath::Max(A, B));
				if (const int32* Other = EdgeTriangle.Find(Key))
				{
					Flipped += FVector3f::DotProduct(FitNormal[*Other], FitNormal[T]) > 0.5f && FVector3f::DotProduct(NowNormal[*Other], NowNormal[T]) < 0.f ? 1 : 0;
				}
				else
				{
					EdgeTriangle.Add(Key, T);
				}
			}
		}
	}
	// (where the most stretched edge is in the fitted A pose, and whether the cloth's relax selection covers its ends)
	const TArray<uint8>* Selection = WornSizeData && WornSizeData->RelaxSelection.IsValidIndex(0) ? &WornSizeData->RelaxSelection[0].Values : nullptr;
	const FVector3f At = WorstEdge[0] != INDEX_NONE ? (OutfitLod0[WorstEdge[0]] + OutfitLod0[WorstEdge[1]]) * 0.5f : FVector3f::ZeroVector;
	const int32 SelectedEnds = WorstEdge[0] == INDEX_NONE || !Selection || Selection->Num() != Outfit.Num() ? -1
		: ((*Selection)[WorstEdge[0]] > 0 ? 1 : 0) + ((*Selection)[WorstEdge[1]] > 0 ? 1 : 0);
	// (a page line: the browser's console shows it in the Shipping build too, so the page's pose can be checked as the game's)
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_CHECK tag=%s outfit=%s size=%s clip=%d time=%.2f length=%.2f vertices=%d inside_05cm=%d inside_1cm=%d inside_2cm=%d deepest_cm=%.2f stretched_15=%d stretched_2=%d stretched_3_2cm=%d folded_edges=%d most_stretched=%.2f most_growth_cm=%.1f worst_edge_at=%.1f,%.1f,%.1f worst_edge_selected_ends=%d"),
		*Tag, ShownOutfit ? *ShownOutfit->Name : TEXT("none"), *GetOutfitSizeName(), GetPreviewClip(), GetAnimationTime(), GetAnimationLength(), Outfit.Num(),
		Inside[0], Inside[1], Inside[2], Deepest, Stretched[0], Stretched[1], Stretched[2], Flipped, MostStretched, MostGrowth, At.X, At.Y, At.Z, SelectedEnds));
}
