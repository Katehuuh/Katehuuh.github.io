// Secondary motion of the live MetaHuman (AMwhLiveFace), beyond the Creator: the MwhSecondary plugin's soft tissue on the body
// (its size read from the body's shape), its limb fix in the body's animation (MwhAnimInstance.cpp), the body's colliders given
// to the simulated grooms (the MwhHairSim plugin), and the worn garment's Chaos cloth fitted to the body and meeting its tissue.
// Docs/SM_INTEGRATION.md; the plugin's own design and tests: the MwhSecondary lab's Docs/SECONDARY_MOTION.md.

#include "ClothConfig.h"
#include "ClothPhysicalMeshData.h"
#include "ClothingAsset.h"
#include "PointWeightMap.h"
#include "ClothingSimulationInstance.h"
#include "ClothingSimulationInteractor.h"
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
#include "MwhClothLoose.h"
#include "GroomComponent.h"
#include "MwhHairSimAsset.h"
#include "MwhHairSimComponent.h"
#include "MwhGarmentComponent.h"
#include "MwhGarmentPose.h"
#include "MwhLiveFace.h"
#include "MwhOutfitFit.h"
#include "MwhPage.h"
#include "MwhPerf.h"
#include "MwhPointCells.h"
#include "MwhSecFleshAsset.h"
#include "MwhSecondaryComponent.h"
#include "MwhWardrobeTypes.h"
#include "PhysicsEngine/PhysicsSettings.h"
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
	TAutoConsoleVariable<int32> CVarHairRunWindFollows(TEXT("mwh.Hair.RunWindFollows"), 1,
		TEXT("1 (default): mwh.Hair.RunWind goes with the run as the body shows it: none while the time bar holds a frame, less by the webcam's share of the body, as strong as the clip is fast "
			"(1.5 times at most; none backwards). 0: at full strength whenever the Run is picked and not paused (the earlier rule)."));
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
	// (2 again since cycle 6, with mwh.HairSim.SkinKeepsOut 1 and mwh.HairSim.NearestPerStep 1. The first release had 1, 0, 0, cycle 4's hair: cycle 5's 2, 1, 1 cut
	// the hair in the skin of heavy bodies but threw long hair's strands up and out over the shoulders of the others. The cause was the spheres' size and the distance
	// a node kept from them, not these rules: mwh.Hair.SkinFit, mwh.HairSim.HostContact; Docs/CYCLE6.md, Tissue and hair)
	TAutoConsoleVariable<int32> CVarHairSkin(TEXT("mwh.Hair.SkinSpheres"), 2,
		TEXT("Besides its capsules the hair meets the trunk's skin itself, as spheres whose surface is the skin on the back, shoulders and chest (a hair groomed on another body comes out of this one's skin). "
			"2 (the default): each sphere follows the skin as the skin is posed, by its skin point's own bones. "
			"1: each rides the one bone that moves its skin point most (where the skin blends bones, at the base of the neck or the shoulders, its surface then leaves the skin by up to 0.7 cm). 0: none."));
	TAutoConsoleVariable<float> CVarHairSkinRadius(TEXT("mwh.Hair.SkinRadius"), 8.f, TEXT("The radius of those spheres at most, in cm (mwh.Hair.SkinFit makes each as large as the body under its point lets it be; their centres lie this far under the skin; the larger, the smoother the surface they make: at 3.5 cm apart a radius of 8 dips 0.2 cm between two)."));
	TAutoConsoleVariable<float> CVarHairSkinSpacing(TEXT("mwh.Hair.SkinSpacing"), 3.5f, TEXT("How far apart the spheres' skin points are at least, in cm (the flesh asset's proxy has 3.5)."));
	TAutoConsoleVariable<float> CVarHairSkinMargin(TEXT("mwh.Hair.SkinMargin"), 0.6f, TEXT("The spheres' surface stands this far out of the skin, in cm (a strand has a thickness, and the skin as drawn moves by the correctives and the tissue, which the spheres do not follow)."));
	TAutoConsoleVariable<FString> CVarHairSkinBones(TEXT("mwh.Hair.SkinBones"), TEXT("spine_02;spine_03;spine_04;spine_05;clavicle_*;upperarm_*"),
		TEXT("The bones whose skin the hair meets as spheres (names, wildcards, ';' between them)."));
	TAutoConsoleVariable<int32> CVarHairSkinFit(TEXT("mwh.Hair.SkinFit"), 1,
		TEXT("1 (the default): each skin sphere is no larger than the body under its point lets it be (FMwhSecSkinPoint::FreeRadius: the surface's own radius on a shoulder's top, "
			"half the thickness of a thin part), mwh.Hair.SkinRadius at most: its surface is on the skin all round. 0: every sphere has mwh.Hair.SkinRadius (the earlier rule: a "
			"sphere of 8 cm under the top of a shoulder that curves at 4 to 5 cm stood 1 to 3 cm over the skin before and behind it, and the hair lay on it in the air)."));
	TAutoConsoleVariable<int32> CVarHairCapsulesInside(TEXT("mwh.Hair.CapsulesInside"), 1,
		TEXT("1 (the default): a capsule of the body the hair meets is smaller by how far it stands out of the skin it was fitted to (FMwhSecBodyCapsule::Outside): no part of "
			"it is over the skin. 0: as fitted (the earlier rule: up to a centimetre over the skin on the shoulders)."));
	TAutoConsoleVariable<int32> CVarHairMeetsCommit(TEXT("mwh.Hair.MeetsCommit"), 1,
		TEXT("1 (the default): the hair that starts again on a committed body meets that body's colliders from its first frame on. 0: a frame later, those of the body before until then "
			"(as before: at a change of the body type thousands of points of long hair were pushed off their strands for one frame, and the colliders were found twice)."));
	TAutoConsoleVariable<int32> CVarHairSkinFollowsTissue(TEXT("mwh.Hair.SkinFollowsTissue"), 1,
		TEXT("1 (the default): the hair's skin spheres and its balls on the breasts go with the body's soft tissue as it is drawn (a sphere is moved as the skin's vertex under it "
			"is, before it is skinned). 0: they follow the bones only (until cycle 7a: the hair lay on a breast's place at rest while the breast swung, up to its whole swing away)."));
	TAutoConsoleVariable<int32> CVarHairCollar(TEXT("mwh.Hair.CollarSpheres"), 3,
		TEXT("1: the hair also meets the worn garment's outer side about the neck, as spheres under it: a collar stands on the neck, where the trunk's skin spheres end and the "
			"physics asset's bodies do not know the garment. 2: a hood's lower part as well, with spheres as large as it stands off the back (a test: long hair still comes through the Hoodie's hood, in locks). "
			"3 (the default): collars as with 1, and the room between a hood and the neck filled by large spheres that reach from its cloth into the neck and the back: long hair goes out over the hood. 0: none (before: long hair went under a shirt's collar at the nape once a step and came out through its back)."));
	TAutoConsoleVariable<FString> CVarHairSkipColliders(TEXT("mwh.Hair.SkipColliders"), TEXT(""),
		TEXT("Body colliders the hair does not meet (names, wildcards, ';' between them; a test: e.g. shoulderjoint_* for the hair as without the shoulder joints)."));
	TAutoConsoleVariable<int32> CVarHairFace(TEXT("mwh.Hair.FaceSpheres"), 1,
		TEXT("1 (default): the scalp hair meets the face's skin as it animates: spheres on the cheeks, nose, lips, jaw, chin and brows (the skin the face's own joints move, which the physics asset's "
			"head body does not follow), each skinned like its vertex; clear of the hair's roots. No sphere stands out of the skin (a sphere is made smaller where the skin curves away faster), so hair resting on the face stays where it rests; each hair node keeps the rest distance it has, as the binding fits the hair to this head, when the hair starts (Docs/CYCLE3.md, Fix pass). 0: off (the head's physics body only, as Epic's)."));
	TAutoConsoleVariable<FString> CVarHairFaceSkipBones(TEXT("mwh.Hair.FaceSkipBones"), TEXT("head;neck_*;spine_*;clavicle_*;*Neck*;*Hair*"),
		TEXT("No face sphere on skin these bones carry most of (names, wildcards, ';' between them): the skull, the scalp's own joints and the neck, which the physics asset's bodies already are."));
	TAutoConsoleVariable<int32> CVarHairFaceHeld(TEXT("mwh.Hair.FaceSpheresHeld"), 1,
		TEXT("1 (default): while the face is being shaped (a handle's drag, a blend) the face spheres the hair meets stay the ones they were and go along with their skin; they are chosen again "
			"once the edit is committed. 0: chosen again on every step of it (the earlier rule: 11 to 17 ms a step, and the hair started again whenever their number changed)."));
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
		TEXT("mwh.Trace.Solvers: a file under Saved/MwhP2 the traced frames' numbers themselves are appended to, to compare two runs (empty: none)."));

	TAutoConsoleVariable<int32> CVarClothShape(TEXT("mwh.Cloth.Shape"), 1,
		TEXT("1: a worn garment's cloth is held closer to its skinned pose than the limits it was built with (the max distances scaled and capped, "
			"smaller still at the hem, an animation drive towards the skinned pose): it folds less in a run. 0: as built. Read when a garment is fitted"));
	// (cycle 6: looser than cycle 5's 0.45, 2, 0.4 and 0.25, so that a walk moves the hem and the sleeves visibly: the free particles leave their skinned place by up to 1.4 cm
	// instead of 0.7 in the Walk, f_med_nrw, the Crewneck T-Shirt; Docs/CYCLE6.md, Wardrobe and cloth)
	TAutoConsoleVariable<float> CVarClothMaxDistanceScale(TEXT("mwh.Cloth.MaxDistanceScale"), 0.8f, TEXT("The built max distances times this (mwh.Cloth.Shape)"));
	TAutoConsoleVariable<float> CVarClothMaxDistanceCap(TEXT("mwh.Cloth.MaxDistanceCap"), 3.f, TEXT("... and at most this, in cm, away from the hem (mwh.Cloth.HemCap at the garment's lowest edge, rising to this over 8 cm)"));
	// (fix round 2: 0.06, was 0.12, with mwh.Cloth.HemSwing 3: the T-shirt's hem leaves its skinned place by 1.6 cm on average in the Walk on Ada instead of 1.2, and stays whole)
	TAutoConsoleVariable<float> CVarClothAnimDrive(TEXT("mwh.Cloth.AnimDrive"), 0.06f, TEXT("The cloth's animation drive stiffness towards the skinned pose (0..1; 0: none)"));
	// (trousers keep cycle 5's shaping: looser, a leg's cloth at the crotch let a speck of the other thigh's skin through in the Walk on the Shipping page)
	TAutoConsoleVariable<float> CVarClothBottomScale(TEXT("mwh.Cloth.Bottom.MaxDistanceScale"), 0.45f, TEXT("mwh.Cloth.MaxDistanceScale for a bottom (trousers, shorts)"));
	TAutoConsoleVariable<float> CVarClothBottomCap(TEXT("mwh.Cloth.Bottom.MaxDistanceCap"), 2.f, TEXT("mwh.Cloth.MaxDistanceCap for a bottom"));
	TAutoConsoleVariable<float> CVarClothBottomHemCap(TEXT("mwh.Cloth.Bottom.HemCap"), 0.4f, TEXT("mwh.Cloth.HemCap for a bottom"));
	TAutoConsoleVariable<float> CVarClothBottomAnimDrive(TEXT("mwh.Cloth.Bottom.AnimDrive"), 0.25f, TEXT("mwh.Cloth.AnimDrive for a bottom"));
	TAutoConsoleVariable<float> CVarClothHemCap(TEXT("mwh.Cloth.HemCap"), 1.2f, TEXT("The most a particle at the garment's lowest edge leaves its skinned place (cm; mwh.Cloth.Shape): the cap rises to mwh.Cloth.MaxDistanceCap over 8 cm above it"));
	TAutoConsoleVariable<float> CVarClothHemSwing(TEXT("mwh.Cloth.HemSwing"), 3.f,
		TEXT("How far a top's free cloth may swing from its skinned place at the hem (cm; less and less over the 18 cm above it). 0: the limits of mwh.Cloth.HemCap alone"));
	TAutoConsoleVariable<int32> CVarClothSkinnedArmsUp(TEXT("mwh.Cloth.SkinnedArmsUp"), 1,
		TEXT("1: the worn garment's cloth blends to its skinned result as the upper arms rise to the side or overhead (the underarm panels break up in the "
			"simulation with the arms raised), and back as they come down. 0: the cloth all the way"));
	TAutoConsoleVariable<float> CVarClothArmsUpFrom(TEXT("mwh.Cloth.ArmsUpFrom"), 105.f, TEXT("The upper arm's angle from straight down (degrees; 90 is horizontal) where the cloth starts to give way to the skinned garment"));
	TAutoConsoleVariable<float> CVarClothArmsUpTo(TEXT("mwh.Cloth.ArmsUpTo"), 130.f, TEXT("... and where the garment is the skinned one"));
	TAutoConsoleVariable<float> CVarClothArmsForwardFrom(TEXT("mwh.Cloth.ArmsForwardFrom"), 0.55f,
		TEXT("The share of an upper arm that points to the front (or the back) of the character from which the cloth is kept for it (the skinned garment opens at the side with an arm raised to the front)"));
	TAutoConsoleVariable<float> CVarClothArmsForwardTo(TEXT("mwh.Cloth.ArmsForwardTo"), 0.85f, TEXT("... and where it is kept whole"));
	TAutoConsoleVariable<float> CVarClothBackstopGap(TEXT("mwh.Cloth.BackstopGapMm"), 7.f,
		TEXT("A garment's cloth goes in no nearer the skin (or the garment under it) than this, in mm, measured on the fitted body at rest (the particles' backstop; read when a "
			"garment is fitted). The skinned garment itself is kept 5.5 mm off the skin (the item's 2.5 and mwh.Outfit.PoseMarginMm 3) and in a pose that margin is used: the body's "
			"correctives move the skin against it by 2 to 5 mm, and a cloth's render mesh between two particles lies 1 to 2 mm under them on a round hip. At 2.5 (cycle 6) a top's "
			"free hem rested 3 mm inside its skinned place and the hip's skin came through it in the Idle (Docs/CYCLE7.md, Tissue and clipping)"));
	TAutoConsoleVariable<float> CVarClothLegBackstop(TEXT("mwh.Cloth.LegBackstop"), 0.f,
		TEXT("0: hanging cloth that goes with a leg's bones has no backstop (a skirt: the leg walks away from it, the legs' colliders hold it off). 1: it keeps the backstop there, as over "
			"the trunk: for a top that ends on the seat, where the trousers came through its hem in the Idle. A garment sets its own with \"LegBackstop\" in UMwhOutfit::Drape (read when a "
			"garment is fitted)"));
	TAutoConsoleVariable<float> CVarClothBareHips(TEXT("mwh.Cloth.BareHipsMm"), 30.f,
		TEXT("A hanging top that ends on the seat (\"LegBackstop\"), worn without a bottom: the hips and thighs its cloth meets are this much thicker than the skin (mm, on a heavy woman; less and more on "
			"others, as their hips are wide), as trousers and more make them. The colliders are fitted to the body at rest; in a squat and a deep bend the hip's side comes out further, and a hand's width "
			"of it came through the Bell Blouse on a short heavy woman (at 20 a patch was left in the bend, at 25 none on five bodies). 0: the bare skin, before. Read when a garment is fitted"));
	// a garment that hangs, a skirt or a dress (UMwhOutfit::bDrapes; Docs/CYCLE7A.md, Wardrobe)
TAutoConsoleVariable<int32> CVarOutfitCoatOpen(TEXT("mwh.Outfit.CoatOpen"), 1,
	TEXT("A coat's part that swings covers nothing under it (1: what is under it is drawn and keeps its shape; 0: the coat covers it as a closed garment does)"));
TAutoConsoleVariable<float> CVarOutfitArmsHold(TEXT("mwh.Outfit.ArmsUpHoldS"), 0.15f,
	TEXT("How long an arm must be up (82 to 92 degrees) before what is not drawn under the clothes with the arms down is drawn again (s; 0: in the same frame, as before)"));
TAutoConsoleVariable<float> CVarDrapeUnderCoat(TEXT("mwh.Cloth.Drape.UnderCoatCm"), 5.f, TEXT("How far a skirt's or a dress's cloth may swing where a coat hangs over it (cm)"));
TAutoConsoleVariable<int32> CVarClothLayers(TEXT("mwh.Cloth.Layers"), 1,
	TEXT("1: under an outer garment that hangs (a coat) the clothes are put in order each frame after their solves (MwhClothLayers): a skirt or a dress stays behind the coat's cloth, trousers "
		"and tops push it out. 0: each cloth as it was solved by itself (before: a dress stood out through the coat with every step)"));
TAutoConsoleVariable<float> CVarClothLayersGap(TEXT("mwh.Cloth.LayersGapMm"), 12.f, TEXT("How far a skirt or a dress stays behind the coat's cloth (mm; mwh.Cloth.Layers)"));
TAutoConsoleVariable<float> CVarClothLayersSlope(TEXT("mwh.Cloth.LayersSlope"), 0.8f,
	TEXT("... and how much further it may come out per cm beside the coat's open edge (mwh.Cloth.Layers): it bulges out between the fronts, not over them"));
TAutoConsoleVariable<float> CVarClothLayersPush(TEXT("mwh.Cloth.LayersPushMm"), 6.f, TEXT("How far a coat's cloth stays off the trousers and the top under it (mm; mwh.Cloth.Layers; below 0: they do not push it)"));
TAutoConsoleVariable<int32> CVarClothLayersTrace(TEXT("mwh.Cloth.LayersTrace"), 0, TEXT("1: a line every 0.5 s with what mwh.Cloth.Layers moved and its cost (UE_RUN MWH_CLOTH_LAYERS)"));
TAutoConsoleVariable<float> CVarClothLayersTopSlope(TEXT("mwh.Cloth.Layers.TopSlope"), 2.5f,
	TEXT("How much further a hanging bottom may come out per cm below the top's hem (mwh.Cloth.Layers.Tops; the coat's: mwh.Cloth.LayersSlope): a skirt flares under a hem"));
TAutoConsoleVariable<int32> CVarClothLayersTopSoft(TEXT("mwh.Cloth.Layers.TopSoft"), 1,
	TEXT("1: how far a hanging bottom goes in behind a top's hem fades out over the border of the top's box; 0: it ends there at once (as before: a pleat could step by 3 cm while the arms go up)"));
TAutoConsoleVariable<int32> CVarClothLayersTopRadial(TEXT("mwh.Cloth.Layers.TopRadial"), 1,
	TEXT("1: every triangle of a top's trunk is wound off the wearer by itself (MwhClothLayers::MakeSheet, bRadial); 0: each piece as a whole, as a coat's (a hem's turned-in layer then faces the "
		"wearer, and what lies behind it counts as in front). Read when a garment is fitted"));
TAutoConsoleVariable<int32> CVarClothLayersDump(TEXT("mwh.Cloth.LayersDump"), 0,
	TEXT("Set to a number N: once, every shown garment's cloth of this frame is written to Saved/MwhDumps/m2cloth<N>_<outfit>_<asset>_*.bin (UMwhGarmentComponent::DumpCloth)"));
TAutoConsoleVariable<int32> CVarClothLayersTops(TEXT("mwh.Cloth.Layers.Tops"), 2,
	TEXT("A top over a bottom is put in order as a coat is (mwh.Cloth.Layers; not while a coat is worn). 1: the top's free cloth is pushed out over the cloth of fitted trousers (before: its band ran "
		"out into them in a deep bend). 2: and a skirt or wide trousers go in behind the top's hem as far as the top is drawn skinned (its arms up: the hem cannot be pushed there; in a squat the "
		"pleats stood in front of the band in a saw-tooth line); nothing while it is drawn from its cloth. 3: in every pose, and the top's free cloth is pushed out over what does not give way "
		"(mwh.Cloth.Layers.TopGiveMm): not good, the band's edge frayed in the Walk and the Run, and with 15 mm a pleated skirt showed skin at the lap in the deep bend. 4: in every pose, and nothing "
		"of it pushes the top. 0: each as solved by itself"));
TAutoConsoleVariable<float> CVarClothLayersTopGap(TEXT("mwh.Cloth.Layers.TopGapMm"), 10.f,
	TEXT("How far a hanging bottom stays behind the top's hem (mm; mwh.Cloth.Layers.Tops 2 and 3). The hem is drawn up to 5 mm off its simulation sheet on one side and 15 mm on the other, and as it "
		"is skinned, not as the sheet is: with 4 mm the teeth stayed in the squat, with 10 mm the band was whole"));
TAutoConsoleVariable<float> CVarClothLayersTopGive(TEXT("mwh.Cloth.Layers.TopGiveMm"), 15.f,
	TEXT("... and how far it gives way at most (mm): past that the top's cloth is pushed out over it, as a hem rides up on a lap. Its legs' colliders keep a skirt about that far off the skin"));
TAutoConsoleVariable<float> CVarClothLayersTopPush(TEXT("mwh.Cloth.Layers.TopPushMm"), -1.f,
	TEXT("How far a top's free cloth stays off the cloth of fitted trousers under its hem (mm; mwh.Cloth.Layers.Tops). Below 0, the default since plans nk10 and nk12: they do not push it. The push "
		"tore a rib band into tags in the Run and in the deep bend (Hoodie and Sweater, five bodies), and a T-shirt's hem over a raised thigh; without it the hems are whole there"));
TAutoConsoleVariable<int32> CVarClothLayersTopFacing(TEXT("mwh.Cloth.Layers.TopFacing"), 2,
	TEXT("2: fitted trousers push a top less and less where their cloth turns away from its (mwh.Cloth.Layers.Tops) and where it stands more than 3 cm out of it, at 6 cm not at all: the hem goes "
		"into the fold between belly and thigh. 1: only where it faces the same way, all of it up to 4 cm and nothing beyond (a stiff tab with a slit beside it at a heavy man's hip). A thigh raised "
		"in front of the belly is no cloth under it. 0: it pushed the belly's "
		"cloth into the lap (offline, the Hoodie over the Cargo pants in the deep bend: 38 particles of the trousers came through it, 26 without the thigh's)"));
TAutoConsoleVariable<int32> CVarClothLayersTopEven(TEXT("mwh.Cloth.Layers.TopEven"), 0,
	TEXT("The push of a bottom's cloth against a top's is evened over the top's cloth, this many passes (MwhClothLayers::FOrder::EvenPasses). 0: point by point, as before (over a raised thigh "
		"it tore the rib band into tags and notches)"));
TAutoConsoleVariable<int32> CVarClothLayersTopLegs(TEXT("mwh.Cloth.Layers.TopLegs"), 3,
	TEXT("(3 is the default; 1 was it before.) 1: the wearer's thighs push the free cloth of a top's trunk out after the solve, as far off them as it lies in the garment's rest shape (MwhClothLayers::PushOutOf; mwh.Cloth.Layers; not "
		"under a coat, not while the top is drawn skinned): the hem rides up on the lap. 1: over a bottom that is no cloth (Yogapants, Jeans); 2: over every bottom; never without one (not "
		"looked at: cloth trousers push the top themselves). 3: over every bottom and over bare thighs, and the hem rides up over a raised thigh as one ring (MwhClothLayers::RideOverThighs) where 1 and 2 push each "
		"particle by what it lacks: in the Run the thigh stood out through the rib band with every step, and the push tore tags out of it. 0: before: the hem ran into the thigh in a deep bend"));
TAutoConsoleVariable<float> CVarClothLayersTopLegsClear(TEXT("mwh.Cloth.Layers.TopLegsClearMm"), -1.f,
	TEXT("mwh.Cloth.Layers.TopLegs 3: how far over a thigh's capsule the roof lies that the hem rides on (mm). Less than nothing: as far as the top's own cloth lies off the thighs where it "
		"lies on them in its rest shape, measured when it is fitted (the line MWH_CLOTH_LEGS says it: roof_cm)"));
TAutoConsoleVariable<int32> CVarClothFloor(TEXT("mwh.Cloth.Floor"), 1,
	TEXT("1: hanging cloth lies on the floor: after the solve every particle under it is put on it and goes outwards (MwhClothLayers::KeepOverFloor): the hem of wide trousers lies round the feet in "
		"a squat. 0: the cloth knows no floor (before: the legs ran straight down through it and ended in a flat cut)"));
TAutoConsoleVariable<float> CVarClothFloorLies(TEXT("mwh.Cloth.Floor.LiesMm"), 3.f, TEXT("How far over the floor such cloth lies (mm; mwh.Cloth.Floor)"));
TAutoConsoleVariable<float> CVarClothFloorSpread(TEXT("mwh.Cloth.Floor.Spread"), 1.f,
	TEXT("How far outwards it goes, times how far it was under the floor (mwh.Cloth.Floor; 1: the cloth keeps its length; 0: it is pressed flat where it stood)"));
TAutoConsoleVariable<int32> CVarClothLayersShins(TEXT("mwh.Cloth.Layers.Shins"), 1,
	TEXT("The wearer's lower legs and feet under cloth that hangs, after the solve (the solver meets them with the cloth's points only, and a shin passes between two of them). 1: cloth that hangs round both legs (a skirt, a dress; not trousers) is laid over a lower leg that is raised out through it, as a hem that rides up on "
		"the calf (MwhClothLayers::LiftOverLegs), and under cloth with legs of its own (wide trousers) each foot pushes its own leg's cloth out of itself, triangle by triangle (MwhClothLayers::PushOffFeet: the raised heel came out through the back of the leg). 2: only the first; 3: only the second. "
		"0: nothing (before: in the Run the foot and the ankle stood out through the back of a skirt like a stump)"));
TAutoConsoleVariable<int32> CVarClothLayersShinsDump(TEXT("mwh.Cloth.Layers.ShinsDump"), 0,
	TEXT("For checks: set to a number of frames, every hanging garment's cloth of that many frames with the lower legs, the feet and the solver's rounds goes to "
		"Saved/MwhDumps/<mwh.Cloth.Layers.ShinsDumpName>_<garment>_<asset>.bin (UMwhGarmentComponent::DumpClothStride)"));
TAutoConsoleVariable<FString> CVarClothLayersShinsDumpName(TEXT("mwh.Cloth.Layers.ShinsDumpName"), TEXT("shins"), TEXT("The files' first part (mwh.Cloth.Layers.ShinsDump)"));
TAutoConsoleVariable<float> CVarDrapeCapeShare(TEXT("mwh.Cloth.Drape.CapeArmShare"), 0.f,
	TEXT("An outer garment that hangs over the arms (the Hooded Cape): a particle with this much of its weight on an arm has no backstop. The arm goes down and the cloth, which goes only half "
		"the way with it, falls in after it; the backstop of the rest pose, where the arm is out, holds it out as a tent. 0: the rule of a sleeve, all of its backstop gone at 0.6 (at 0.15 the garment under the cape came through at the chest: its backstop is what keeps the cape off that garment)"));
TAutoConsoleVariable<float> CVarDrapeSwing(TEXT("mwh.Cloth.Drape.Swing"), 1.f, TEXT("The hanging cloth's room to swing times this (read when a garment is fitted, as all of mwh.Cloth.Drape.*)"));
TAutoConsoleVariable<int32> CVarOutfitHideUnderwearTop(TEXT("mwh.Outfit.HideUnderwearTop"), 1,
	TEXT("1: the underwear's top is not drawn under a garment that asks for it (the Swing Dress: it showed in both armholes and beside the straps); 0: it is, as before"));
TAutoConsoleVariable<float> CVarDrapeGravity(TEXT("mwh.Cloth.Drape.Gravity"), 1.f, TEXT("The hanging cloth's gravity times this (a garment's own: \"drape\": { \"Gravity\" }; read when a garment is fitted)"));
TAutoConsoleVariable<float> CVarDrapeBounce(TEXT("mwh.Cloth.Drape.Bounce"), 0.75f,
	TEXT("How much of the body's up and down the hanging cloth feels (0..1; 0.75: as much as of its way to the sides, the engine's default). In the Run the pelvis falls faster than a cloth can "
		"follow: the skirt stays up in the air and is pushed together under the waist"));
TAutoConsoleVariable<float> CVarDrapeDamping(TEXT("mwh.Cloth.Drape.Damping"), 0.02f, TEXT("The hanging cloth's damping (0..1)"));
TAutoConsoleVariable<float> CVarDrapeFriction(TEXT("mwh.Cloth.Drape.Friction"), 0.8f,
	TEXT("The hanging cloth's friction on the body (the engine's default). With the legs on their bones (mwh.Cloth.Drape.OnBones) it takes the cloth along with a leg, as before it held it back"));
TAutoConsoleVariable<int32> CVarDrapeFollowRate(TEXT("mwh.Cloth.Drape.FollowRate"), 1,
	TEXT("1: with a clip played faster than authored, a hanging garment's cloth takes as many more steps a frame (8 at most), and a knee has jumped only when it goes further than the faster clip "
		"takes it. 0: the steps and the limit of the clip as authored (at twice its rate the Run counted as jumps, and the skirt started again some 12 times a second)"));
TAutoConsoleVariable<float> CVarDrapeBending(TEXT("mwh.Cloth.Drape.Bending"), 1.f, TEXT("The hanging cloth's bending stiffness (0..1; at 0.8 it creased sharply three to ten times as much in the Run, a dress folded over itself by the hand)"));
TAutoConsoleVariable<float> CVarDrapeStretch(TEXT("mwh.Cloth.Drape.Stretch"), 1.f,
	TEXT("The hanging cloth's stiffness against stretching (0..1). Below 1 it gives round the body; how long it hangs is kept by the tethers from its held rows. Pleats (their knife edges are "
		"simulated, the folds follow) open and shut by it"));
TAutoConsoleVariable<float> CVarDrapeThickness(TEXT("mwh.Cloth.Drape.Thickness"), 1.f,
	TEXT("How far the hanging cloth keeps off the body's colliders (cm; the engine's default). Pleats need more: their folds lie inside the simulated edges"));
TAutoConsoleVariable<int32> CVarDrapeSnug(TEXT("mwh.Cloth.Drape.Snug"), 0,
	TEXT("1: the trunk's and the thighs' colliders of the hanging cloth are fitted to the skin round about; 0: they are as wide and as deep as its box, and stand out of round hips beside the seat"));
TAutoConsoleVariable<int32> CVarDrapeBendByAngle(TEXT("mwh.Cloth.Drape.BendByAngle"), 0,
	TEXT("1: the hanging cloth's bending is against the angle between its triangles, so that it may stretch (pleats); 0: springs across each pair of them, which hold their distance too"));
TAutoConsoleVariable<float> CVarDrapeDrive(TEXT("mwh.Cloth.Drape.AnimDrive"), 0.f, TEXT("The hanging cloth's pull towards its skinned pose (0..1)"));
TAutoConsoleVariable<int32> CVarDrapeIterations(TEXT("mwh.Cloth.Drape.Iterations"), 2, TEXT("The hanging cloth's solver iterations a step at 60 frames a second"));
TAutoConsoleVariable<int32> CVarDrapeSteps(TEXT("mwh.Cloth.Drape.Steps"), 2, TEXT("... and its steps a frame (the legs move through them: a leg that goes far in a frame does not pass the cloth)"));
TAutoConsoleVariable<float> CVarClothEdgeStiff(TEXT("mwh.Cloth.EdgeStiff"), 1.f,
	TEXT("The upright open edges of a hanging garment that asks for it (UMwhOutfit::Drape, EdgeStiff: a coat's fronts, which a tailor stiffens with canvas) are drawn without the corners the "
		"cloth's particles leave in them: this times what the garment asks for. 0: as solved"));
TAutoConsoleVariable<float> CVarClothEase(TEXT("mwh.Cloth.Ease"), 1.f,
	TEXT("Of a hanging garment that asks for it (UMwhOutfit::Drape, Ease: a wool coat) an edge of the cloth that is bent more than 30 degrees further than at rest is drawn rounder: this times what "
		"the garment asks for. 0: as solved (the engine's bending gives way: folds of 100 degrees and more over one row of particles)"));
TAutoConsoleVariable<float> CVarClothOpen(TEXT("mwh.Cloth.Open"), 1.f,
	TEXT("Of a hanging garment that asks for it (UMwhOutfit::Drape, Open: a wool coat) cloth that the solver leaves folded flat on itself over one row of particles is opened to a bend of some 75 "
		"degrees before it is drawn: this times what the garment asks for. 0: as solved (mwh.Cloth.Ease alone does not open it: the front edge stood folded back in the Run)"));
TAutoConsoleVariable<float> CVarClothSleeveOver(TEXT("mwh.Cloth.SleeveOver"), 1.f,
	TEXT("Of a hanging garment that asks for it (UMwhOutfit::Drape, SleeveOver, cm: the Bell Blouse) the wide sleeves are drawn so far in front of its own body's cloth: this times what the garment asks "
		"for. 0: as solved (a cloth knows no contact with itself: with the arms out the inner half of the bell sank into the belly)"));
TAutoConsoleVariable<int32> CVarClothFlatten(TEXT("mwh.Cloth.Flatten"), 6,
	TEXT("Of a hanging garment that asks for it (UMwhOutfit::Drape, Flatten: the Flared Skirt, the Swing Dress) cloth that the solver leaves folded sharply on itself is drawn without the fold, in so "
		"many passes (MwhClothLayers::FlattenFolds). 0: as solved: a dark crack over the hem in the Run"));
TAutoConsoleVariable<int32> CVarClothOffThighs(TEXT("mwh.Cloth.OffThighs"), 1,
	TEXT("1: what the drawing moves of a skirt's cloth (rolled pleats let down again, mwh.Cloth.PleatUnroll and PleatLean; folds flattened, mwh.Cloth.Flatten) stays as far off the thighs as the "
		"solver had it, 5 cm at most. 0: before (heavy thighs came through the pleats' front in the squat, a spot of skin through the dress at the hip in the deep bend)"));
TAutoConsoleVariable<int32> CVarClothBroad(TEXT("mwh.Cloth.Broad"), 1,
	TEXT("Of a hanging garment that asks for it (UMwhOutfit::Drape, Broad: a wool coat) the waves from one particle of the cloth to the next are taken out before it is drawn, so that it falls in a "
		"few broad folds: this times as many passes as the garment asks for. 0: as solved (the skirt broke into small lumps in the Run)"));
TAutoConsoleVariable<float> CVarClothFlaps(TEXT("mwh.Cloth.Flaps"), 1.f,
	TEXT("Of a hanging garment that asks for it (UMwhOutfit::Drape, Flaps) what laps under another part of the same cloth (a coat's vent, its buttoned front) is drawn behind that part, this "
		"times what the garment asks for as deep as at rest. 0: as solved (before: the underlap came out through the half over it, a pale tab at the top of the vent)"));
TAutoConsoleVariable<float> CVarClothFlapsMost(TEXT("mwh.Cloth.FlapsMostCm"), -1.f,
	TEXT("... and how far such a part is brought back at most (cm). -1: as the garment asks (FlapsMost: the Wool Coat, 8), 3 when it does not. 3: as before (the solver leaves the underlap of a coat's vent up to 5 cm on the wrong side: on a man at rest it stood out through "
		"the back beside the vent)"));
TAutoConsoleVariable<float> CVarClothSteady(TEXT("mwh.Cloth.Steady"), 1.f,
	TEXT("Of a hanging garment that asks for it (UMwhOutfit::Drape, Steady: the Wool Coat, 90 cm a second; flared skirt and dress: their flattened folds) what the settings above change of the solved cloth comes and goes no faster than that for each "
		"of its particles, times this. 0: at once, as before (the underlap of the vent jumped by up to 7 cm from one frame to the next in the Run)"));
TAutoConsoleVariable<int32> CVarDrapeOwn(TEXT("mwh.Cloth.Drape.OwnSettings"), 1,
	TEXT("1: a hanging garment that brings settings of its own (UMwhOutfit::Drape: Swing, Damping, Friction, Bending, BendByAngle, Stretch, Thickness, Snug, AnimDrive, Iterations, Steps) takes them in place of mwh.Cloth.Drape.*. 0: every "
		"hanging garment takes mwh.Cloth.Drape.* (read when a garment is fitted)"));
TAutoConsoleVariable<int32> CVarDrapeSeat(TEXT("mwh.Cloth.Drape.SeatThinner"), 1,
	TEXT("1: the thighs' upper quarter, as hanging trousers meet it, is made up to their own SeatThinner (UMwhOutfit::Drape, cm) thinner where cloth that may hardly move lies inside it. 0: never: a "
		"shelf stood out under the seat (read when a garment is fitted)"));
TAutoConsoleVariable<int32> CVarDrapeCalf(TEXT("mwh.Cloth.Drape.CalfThicker"), 1,
	TEXT("1: hanging trousers are held off the lower legs by their own CalfThicker (UMwhOutfit::Drape, cm) more than the cloth's thickness. 0: never: the shin came through in the valley between two "
		"folds (read when a garment is fitted)"));
TAutoConsoleVariable<float> CVarDrapeThigh(TEXT("mwh.Cloth.Drape.ThighThicker"), 0.f,
	TEXT("How much further than the cloth's thickness a hanging garment is held off the lower half of the thighs (cm; a garment's own: ThighThicker, UMwhOutfit::Drape). A bent leg's thigh stands ")
	TEXT("further out over the knee than the straight one the colliders are fitted to, and came through a dress lying on it in a squat. Read when a garment is fitted"));
TAutoConsoleVariable<int32> CVarDrapeHip(TEXT("mwh.Cloth.Drape.HipRound"), 1,
	TEXT("1: under a garment that asks for it (UMwhOutfit::Drape, HipRound: how many stations of the thigh from the seat down) the thighs' colliders stay inside the skin's outline. 0: never: they "
		"stood 2 to 4 cm out of the hip at an angle, a knob under the cloth (read when a garment is fitted)"));
TAutoConsoleVariable<FString> CVarDrapeTry(TEXT("mwh.Cloth.Drape.Try"), TEXT(""),
	TEXT("Values tried in place of those hanging garments bring (UMwhOutfit::Drape), for the garments that bring any (a name they do not bring too): Name=value, several with a + between (AnimDrive=0.15+Steps=2). Empty: their own "
		"(read when a garment is fitted)"));
/** A hanging garment's own value for a setting, or the shared one's */
float DrapeSetting(const UMwhOutfit* Outfit, const TCHAR* Name, float Shared)
{
	const float* Own = Outfit && CVarDrapeOwn.GetValueOnAnyThread() != 0 ? Outfit->Drape.Find(Name) : nullptr;
	if (const FString Try = Outfit && !Outfit->Drape.IsEmpty() ? CVarDrapeTry.GetValueOnAnyThread() : FString(); !Try.IsEmpty())
	{
		float Value = 0.f;
		return FParse::Value(*Try, *(FString(Name) + TEXT("=")), Value) ? Value : Own ? *Own : Shared;
	}
	return Own ? *Own : Shared;
}
/** The simulation mesh of trousers that hang, as the parting behind bent knees takes it */
	UMwhGarmentComponent::FKneeCloth KneeClothOf(const FClothPhysicalMeshData& Physical, const FVector3f (&KneeAt)[2], float Even)
	{
		UMwhGarmentComponent::FKneeCloth Out;
		const FPointWeightMap* Room = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance);
		Out.Even = Even;
		Out.Corners = Physical.Indices;
		TSet<FIntPoint> Edges;
		for (int32 At = 0; At + 2 < Physical.Indices.Num(); At += 3)
		{
			for (int32 K = 0; K < 3; ++K)
			{
				const int32 A = int32(Physical.Indices[At + K]), B = int32(Physical.Indices[At + (K + 1) % 3]);
				Edges.Add(FIntPoint(FMath::Min(A, B), FMath::Max(A, B)));
			}
		}
		Out.Edges = Edges.Array();
		for (int32 P = 0; P < Physical.Vertices.Num(); ++P)
		{
			const FVector3f& X = Physical.Vertices[P];
			const int32 Side = FMath::Abs(X.X - KneeAt[0].X) <= FMath::Abs(X.X - KneeAt[1].X) ? 0 : 1;
			const bool bFree = Room && Room->Values.IsValidIndex(P) && Room->Values[P] > 0.05f;
			Out.Leg.Add(bFree ? int8(Side) : int8(INDEX_NONE));
			Out.Under.Add(KneeAt[Side].Z - X.Z);
		}
		return Out;
	}
TAutoConsoleVariable<int32> CVarDrapeResetSteps(TEXT("mwh.Cloth.Drape.ResetSteps"), 8, TEXT("... and its steps in a frame in which it starts again (a clip picked, its time dragged)"));
TAutoConsoleVariable<int32> CVarClothRestart(TEXT("mwh.Cloth.RestartOnJump"), 1,
	TEXT("1: every garment's cloth starts again in the frames in which a pose that was set, or that jumps, reaches the bones (a clip picked, its time dragged); 0: the hanging garments' only, as before: "
		"a fitted one started again when the pose was asked for, a frame or two too early, and the clip's first frames showed the cloth where the last pose had left it"));
TAutoConsoleVariable<float> CVarClothHangSwing(TEXT("mwh.Cloth.HangSwing"), 5.f,
		TEXT("How far the cloth of a piece that hangs (mwh.Outfit.HangCloth: the Hoodie's drawstrings) may swing from its hanging place at its lower end (cm; none where it comes out of the "
			"garment, growing down it). Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarClothTrace(TEXT("mwh.Cloth.Trace"), 0, TEXT("1: a line every 0.2 s with the blend's weight and the arms' angles (UE_RUN MWH_CLOTH_BLEND)"));
	TAutoConsoleVariable<float> CVarChestHold(TEXT("mwh.Outfit.ChestHold"), 0.8f,
		TEXT("mwh.Outfit.TissueHold for the breasts under a top: the top goes with them (mwh.Outfit.FollowTissue), so they keep more of their swing; the belly and the glutes keep "
			"mwh.Outfit.TissueHold (a heavy belly's swing at 0.8 brought the skin through a waistband in a run)"));
	TAutoConsoleVariable<float> CVarFollowTissue(TEXT("mwh.Outfit.FollowTissue"), 1.f,
		TEXT("How much of a breast's swing the top over it goes along with (MwhGarmentPose.h; 0: the top stands still over it)"));
	TAutoConsoleVariable<float> CVarUnderwearHold(TEXT("mwh.Outfit.UnderwearHold"), 0.7f,
		TEXT("How much of its tissue depth a breast keeps under the Sports Set's top (a sports bra; 1: as bare). 0.5 takes about 60 % of the swing in a run, "
			"what sports bras are measured to take (Scurr et al.); a bra or a bikini top holds half as much"));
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
	/** The smallest a skin sphere is fitted (mwh.Hair.SkinFit; cm): under it the spheres of points 3.5 cm apart leave more than a centimetre between them */
	constexpr float HairSkinLeastRadius = 2.f;
	/**
	 * The collar's spheres (mwh.Hair.CollarSpheres), in cm. Reach: how far from the neck's base the garment is looked at (HoodReach: a hood). Below (HoodBelow), Above: ... along
	 * the neck's axis. Radius: a sphere's; larger, up to HoodRadius, where the cloth stands further off what is under it (the hair between would be pushed inward). Spacing, Edge
	 * (shares of the radius): how far apart their places are at least, and how far under the collar's upper edge (a sphere bulges beside its place: hair that comes down the
	 * nape above the collar keeps its place). HoodOff: cloth that stands this far off is a hood's. NeckRadius: the neck's. Held: cloth that a skin sphere's surface stands this far over needs none (a skin sphere knows the garment over its point: mwh.Hair.GarmentGrowth).
	 */
	constexpr float HairCollarReach = 14.f;
	constexpr float HairCollarHoodReach = 24.f;
	constexpr float HairCollarBelow = 7.f;
	constexpr float HairCollarHoodBelow = 20.f;
	constexpr float HairCollarAbove = 12.f;
	constexpr float HairCollarRadius = 2.5f;
	constexpr float HairCollarHoodRadius = 7.f;
	constexpr float HairCollarSpacing = 0.8f;
	constexpr float HairCollarEdge = 0.32f;
	constexpr float HairCollarHoodOff = 3.f;
	constexpr float HairCollarNeckRadius = 5.5f;
	constexpr float HairCollarHeld = 0.2f;
	/**
	 * A hood's room filled (mwh.Hair.CollarSpheres 3), in cm. Least: a garment with this many vertices behind the neck that stand HairCollarHoodOff off what is under them has a hood.
	 * Spacing: of the places on its cloth. Behind: how far behind the neck's axis the line lies that the spheres' middles are drawn to; UnderRim: and how far under the hood's edge at
	 * most, so that the hair comes off the nape in a curve down to that edge. Out: how far a sphere may stand out of the garment beside its place
	 */
	constexpr int32 HairHoodLeast = 40;
	constexpr float HairHoodSpacing = 4.5f;
	constexpr float HairHoodBehind = 2.f;
	constexpr float HairHoodUnderRim = 5.f;
	constexpr float HairHoodOut = 1.f;
	constexpr float HairFaceRadius = 3.f;
	constexpr float HairFaceSpacing = 3.f;
	constexpr float HairFaceMargin = 0.4f;
	constexpr float HairFaceRootClearance = 1.5f;
	constexpr float HairFaceRestDepth = 3.f;
	/** The shaped cloth (mwh.Cloth.Shape): the most a particle leaves its skinned place at the garment's lowest edge (cm; the cap rises to
	 *  mwh.Cloth.MaxDistanceCap over ClothHemBand cm above it), the animation drive's damping (0..1) and the cloth's damping coefficient (the engine's default 0.01) */
	constexpr float ClothHemBand = 8.f;
	/** The cloth stops this far over what is under it (cm): mwh.Cloth.BackstopGapMm */
	/** A top's skirt: how high over its hem the swing of mwh.Cloth.HemSwing ends (cm) */
	constexpr float ClothSwingBand = 18.f;
	/** The limit of a particle that stays in its skinned place (cm; under the 0.1 the engine counts as simulated) */
	constexpr float ClothStill = 0.05f;
	/** The cloth right under a drawstring: how far it may leave its fitted place (cm) */
	constexpr float ClothUnderStringLimit = 0.15f;
	/** How fast a particle's limit may grow from its neighbour's (cm per cm) */
	constexpr float ClothLimitSlope = 0.22f;
	constexpr float ClothAnimDamping = 0.15f;
	constexpr float ClothDamping = 0.03f;
	/**
	 * The upper arm's angle from straight down (degrees) from which the top's hidden-face cull is open at the shoulder and the hem, and down to which it stays so: the
	 * skin the map culled under a sleeve or the side of a bodice would otherwise show the page behind it when the armhole opens (Docs/CONTENT_ROUND.md, fix7)
	 */
	constexpr float HiddenArmsFrom = 82.f;
	constexpr float HiddenArmsTo = 76.f;
	/** ... and an arm this much further up opens it in the same frame, whatever mwh.Outfit.ArmsUpHoldS */
	constexpr float HiddenArmsAtOnce = 10.f;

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

	/** Which points of the trunk's skin get one of the hair's skin spheres (mwh.Hair.SkinSpheres): of the bones the hair meets, mwh.Hair.SkinSpacing apart */
	TArray<int32> ChooseHairSkin(TConstArrayView<FMwhSecSkinPoint> Points)
	{
		const float Spacing2 = FMath::Square(FMath::Max(CVarHairSkinSpacing.GetValueOnGameThread(), 0.f));
		FHairSkinBones Bones;
		TArray<int32> Chosen;
		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			if (Bones.Has(Points[Index].Bone)
				&& !Chosen.ContainsByPredicate([&](int32 Other) { return FVector3f::DistSquared(Points[Other].Position, Points[Index].Position) < Spacing2; }))
			{
				Chosen.Add(Index);
			}
		}
		return Chosen;
	}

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

	void SetConfigInt(UObject* Config, const TCHAR* Property, int32 Value)
	{
		if (const FIntProperty* Int = FindFProperty<FIntProperty>(Config->GetClass(), Property))
		{
			*Int->ContainerPtrToValuePtr<int32>(Config) = Value;
		}
	}

	/** ... the velocity scales, in the component's axes (EChaosSoftsSimulationSpace::ComponentSpace) or, as the engine has it, the reference bone's */
	void SetConfigLinearVelocityScale(UObject* Config, const FVector& Scale, bool bComponentSpace)
	{
		const FStructProperty* Vector = FindFProperty<FStructProperty>(Config->GetClass(), TEXT("LinearVelocityScale"));
		const FEnumProperty* Space = FindFProperty<FEnumProperty>(Config->GetClass(), TEXT("VelocityScaleSpace"));
		if (Vector && Vector->Struct == TBaseStructure<FVector>::Get() && Space)
		{
			*Vector->ContainerPtrToValuePtr<FVector>(Config) = Scale;
			const int64 Value = Space->GetEnum()->GetValueByNameString(bComponentSpace ? TEXT("ComponentSpace") : TEXT("ReferenceBoneSpace"));
			Space->GetUnderlyingProperty()->SetIntPropertyValue(Space->ContainerPtrToValuePtr<void>(Config), Value);
		}
	}

	void SetConfigBool(UObject* Config, const TCHAR* Property, bool bValue)
	{
		if (const FBoolProperty* Bool = FindFProperty<FBoolProperty>(Config->GetClass(), Property))
		{
			Bool->SetPropertyValue_InContainer(Config, bValue);
		}
	}

	/** How far a garment as fitted stands off a point of the body along a direction: the median over its vertices within 4 cm, 0 to 3 cm, none where it does not cover the point */
	struct FGarmentStandoff
	{
		explicit FGarmentStandoff(TConstArrayView<FVector3f> Garment)
			: Cells(Garment, Reach)
		{
		}

		float At(const FVector3f& Point, const FVector3f& Normal)
		{
			Off.Reset();
			Cells.ForEachAbout(FBox3f(Point - FVector3f(Reach), Point + FVector3f(Reach)), [&](int32, const FVector3f& Place)
			{
				const FVector3f Delta = Place - Point;
				const float D = FVector3f::DotProduct(Delta, Normal);
				if (Delta.SizeSquared() < Reach * Reach && D > -1.f && D < 4.f)
				{
					Off.Add(D);
				}
			});
			if (Off.Num() < 3)
			{
				return 0.f;
			}
			Off.Sort();
			return FMath::Clamp(Off[Off.Num() / 2], 0.f, 3.f);
		}

		static constexpr float Reach = 4.f;
		FMwhPointCells Cells;

	private:
		TArray<float> Off;
	};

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
	// (the garments' pose after the tissue's tick, which launches the frame's solve: GetGarmentMoves waits for it)
	if (GarmentPose)
	{
		GarmentPose->PrimaryComponentTick.AddPrerequisite(Secondary, Secondary->PrimaryComponentTick);
	}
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
		// (the hair meets the committed body once the colliders are fitted again: their version says so, or MeetCommittedBody)
		bHairCapsulesDirty |= CVarHairMeetsCommit.GetValueOnGameThread() == 0;
	}
}

void AMwhLiveFace::NoteBodyPoseSet(bool bCloth)
{
	if (Secondary)
	{
		Secondary->NotePoseSet();
	}
	for (UMwhHairSimComponent* Sim : HairSimComponents)
	{
		if (Sim)
		{
			Sim->NotePoseSet();
		}
	}
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		// (cycle 8, mwh.Cloth.Restart: the cloth starts again in the frame in which the pose reaches the bones, in GetGarmentMoves, and not here as well: what it had
		// settled since would be thrown away)
		if (bCloth && L.OutfitComponent && L.OutfitComponent->GetSkeletalMeshAsset() && !(ClothRestartSettles() && CVarClothRestart.GetValueOnGameThread() != 0))
		{
			L.OutfitComponent->ForceClothNextUpdateTeleportAndReset();
		}
	}
	DrapeResetFrames = bCloth ? 3 : DrapeResetFrames;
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
	// a turn of the head alone (mwh.headturn) and the hair's wave trace (MwhLiveHairDyn.cpp)
	UpdateHairDynTests(Playback);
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
	// (the time bar holds the body as a pause does; the webcam poses it in the clip's place; and a slower run makes less wind)
	const bool bFollows = CVarHairRunWindFollows.GetValueOnGameThread() != 0;
	// (a clip plays on while its rig is made again after an edit, and until the next one has loaded)
	const bool bRunning = AnimLibrary && AnimLibrary->Clips.IsValidIndex(PreviewClip) && PlayingAnimation && !bAnimPaused && !bEditPoseHeld
		&& !(bFollows && AnimationHoldTime >= 0.f) && AnimLibrary->Clips[PreviewClip].Name == TEXT("Run");
	const float Running = !bRunning ? 0.f : bFollows ? 1.f - FMath::Clamp(LiveWeight, 0.f, 1.f) : 1.f;
	constexpr float MostRate = 1.5f;
	HairWindAmount = FMath::FInterpConstantTo(HairWindAmount, Running, DeltaSeconds, 1.f / HairRunWindRamp);
	HairWindRate = FMath::FInterpConstantTo(HairWindRate, bFollows ? FMath::Clamp(AnimRate, 0.f, MostRate) : 1.f, DeltaSeconds, 1.f / HairRunWindRamp);
	const FVector Back = -GetActorTransform().TransformVectorNoScale(FVector(0.0, 1.0, 0.0));
	const FVector Wind = Back * (CVarHairRunWind.GetValueOnGameThread() * HairWindAmount * HairWindRate);
	for (UMwhHairSimComponent* Sim : HairSimComponents)
	{
		if (Sim)
		{
			Sim->SetExternalAir(Wind, 1.f);
		}
	}
}

float AMwhLiveFace::GetBodyRate() const
{
	return PlayingAnimation ? FMath::Lerp(FMath::Abs(AnimRate), 1.f, FMath::Clamp(LiveWeight, 0.f, 1.f)) : 1.f;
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

void AMwhLiveFace::UpdatePleatArms()
{
	UMwhGarmentComponent* Garment = Cast<UMwhGarmentComponent>(OL->OutfitComponent);
	if (Garment && (Garment->HasClothPleats() || Garment->FlattensFolds()) && Secondary)
	{
		if (Garment->HasClothPleats())
		{
			TArray<FVector4f> Arms;
			Secondary->GetClothArms(Garment, Arms);
			Garment->SetClothArms(MoveTemp(Arms));
		}
		static const FName Hips[2] = { TEXT("thigh_l"), TEXT("thigh_r") }, Knees[2] = { TEXT("calf_l"), TEXT("calf_r") };
		float Lifted = 0.f;
		for (int32 Leg = 0; Leg < 2 && BodyComponent; ++Leg)
		{
			if (BodyComponent->GetBoneIndex(Hips[Leg]) != INDEX_NONE && BodyComponent->GetBoneIndex(Knees[Leg]) != INDEX_NONE)
			{
				const FVector Down = (BodyComponent->GetBoneLocation(Knees[Leg]) - BodyComponent->GetBoneLocation(Hips[Leg])).GetSafeNormal();
				Lifted = FMath::Max(Lifted, float(FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(-Down.Z, -1.0, 1.0)))));
			}
		}
		TArray<FVector4f> Thighs;
		if (BodyComponent && CVarClothOffThighs.GetValueOnGameThread() != 0)
		{
			const FTransform BodyToGarment = BodyComponent->GetComponentTransform().GetRelativeTransform(Garment->GetComponentTransform());
			const TArray<FTransform>& BodyBones = BodyComponent->GetComponentSpaceTransforms();
			for (const FMwhSecBodyCapsule& Capsule : Secondary->GetBodyCapsules())
			{
				const int32 Bone = Capsule.Name == TEXT("thigh_l") || Capsule.Name == TEXT("thigh_r") ? BodyComponent->GetBoneIndex(Capsule.Bone) : INDEX_NONE;
				if (BodyBones.IsValidIndex(Bone))
				{
					Thighs.Emplace(FVector3f(BodyToGarment.TransformPosition(BodyBones[Bone].TransformPosition(FVector(Capsule.A)))), Capsule.RadiusA);
					Thighs.Emplace(FVector3f(BodyToGarment.TransformPosition(BodyBones[Bone].TransformPosition(FVector(Capsule.B)))), Capsule.RadiusB);
				}
			}
		}
		Garment->SetClothThighs(Lifted, MoveTemp(Thighs));
		if (Garment->HasClothPleats())
		{
			UpdatePleatFloor(*Garment);
		}
	}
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
	if (!OL->OutfitComponent)
	{
		return;
	}
	float Weight = 1.f;
	// (a skirt has nothing to do with the arms, and the dress has no sleeves)
	const bool bDrapes = OL->ShownOutfit && OL->ShownOutfit->bDrapes;
	if (!bDrapes && CVarClothSkinnedArmsUp.GetValueOnGameThread() != 0 && BodyComponent && BodyComponent->IsVisible() && OL->OutfitComponent->GetSkeletalMeshAsset())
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
	// (cycle 8, mwh.Cloth.Loose.ArmsUp: a cloth that hangs loose swings centimetres, so it does not give way to the skinned garment in one step)
	Weight = MwhClothLoose::ArmsUpWeight(OL->OutfitComponent->GetSkeletalMeshAsset(), Weight, OL->OutfitComponent->ClothBlendWeight, GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f,
		ClothRestarts[OL->Index].FramesSince >= 0 && ClothRestarts[OL->Index].FramesSince <= 3);
	if (const UMwhGarmentComponent* Hung = Cast<UMwhGarmentComponent>(OL->OutfitComponent); Hung && Hung->HasStrings())
	{
		// (at 0 the engine neither solves the cloth nor hands it to the renderer, and the strings go with it)
		Weight = FMath::Max(Weight, MwhGarmentStrings::LeastShare);
	}
	OL->OutfitComponent->ClothBlendWeight = Weight;
	if (const UMwhGarmentComponent* Garment = Cast<UMwhGarmentComponent>(OL->OutfitComponent); Garment && Garment->HasStrings())
	{
		static const IConsoleVariable* Wanted = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Cloth.Strings"));
		static double LastLine = 0.0;
		const double Now = FPlatformTime::Seconds();
		if (Wanted && Wanted->GetInt() > 1 && (Wanted->GetInt() > 2 || Now - LastLine > 0.25))
		{
			LastLine = Now;
			const MwhGarmentStrings::FStats S = Garment->GetStringStats();
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_CLOTH_STRINGS ms=%.3f gap_least_mm=%.1f out_most_cm=%.1f bend_most_deg=%.0f share=%.2f restarts=%d"), S.Ms, S.LeastGapCm * 10.f, S.MostOutCm, S.MostBendDeg, Weight,
				S.Restarts));
		}
	}
}

void AMwhLiveFace::UpdateCoveredUnderwear()
{
	bool bCovered = false;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		bCovered |= IsLayerShown(L) && L.ShownOutfit->bHidesTopUnderwear && CVarOutfitHideUnderwearTop.GetValueOnGameThread() != 0;
	}
	if (bCovered != bTopUnderwearCovered)
	{
		bTopUnderwearCovered = bCovered;
		RefreshUnderwear();
	}
}

void AMwhLiveFace::UpdateClothOrder()
{
	// (what the renderer is given at the end of this frame: UMwhGarmentComponent::GetUpdateClothSimulationData_AnyThread)
	const FMwhOutfitLayer& Outer = OutfitLayers[MwhWardrobe::LayerOuter];
	const bool bOrder = CVarClothLayers.GetValueOnGameThread() != 0 && IsLayerShown(Outer) && Outer.ShownOutfit && Outer.ShownOutfit->bDrapes;
	const UMwhGarmentComponent* Over = bOrder ? Cast<UMwhGarmentComponent>(Outer.OutfitComponent) : nullptr;
	MwhClothLayers::FOrder Behind, Pushed;
	Behind.GapCm = 0.1f * CVarClothLayersGap.GetValueOnGameThread();
	Behind.Slope = FMath::Max(CVarClothLayersSlope.GetValueOnGameThread(), 0.f);
	Pushed.GapCm = 0.1f * CVarClothLayersPush.GetValueOnGameThread();
	// (what lies deeper in the clothes under it than this is held off by its colliders, and a short look keeps the cost down: thousands of points of trousers and top ask for it)
	Pushed.ReachCm = 3.f;
	TArray<const UMwhGarmentComponent*, TInlineAllocator<MwhWardrobe::NumOutfitLayers>> Under;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		UMwhGarmentComponent* Garment = Cast<UMwhGarmentComponent>(L.OutfitComponent);
		if (Garment)
		{
			Garment->SetClothEdges(L.ShownOutfit && L.ShownOutfit->bDrapes ? CVarClothEdgeStiff.GetValueOnGameThread() * DrapeSetting(L.ShownOutfit, TEXT("EdgeStiff"), 0.f) : 0.f);
			Garment->SetClothEase(L.ShownOutfit && L.ShownOutfit->bDrapes ? CVarClothEase.GetValueOnGameThread() * DrapeSetting(L.ShownOutfit, TEXT("Ease"), 0.f) : 0.f);
			Garment->SetClothSteady(L.ShownOutfit && L.ShownOutfit->bDrapes ? CVarClothSteady.GetValueOnGameThread() * DrapeSetting(L.ShownOutfit, TEXT("Steady"), 0.f) : 0.f);
			Garment->SetClothSleeveOver(L.ShownOutfit && L.ShownOutfit->bDrapes ? CVarClothSleeveOver.GetValueOnGameThread() * DrapeSetting(L.ShownOutfit, TEXT("SleeveOver"), 0.f) : 0.f);
			Garment->SetClothOpen(L.ShownOutfit && L.ShownOutfit->bDrapes ? CVarClothOpen.GetValueOnGameThread() * DrapeSetting(L.ShownOutfit, TEXT("Open"), 0.f) : 0.f);
			Garment->SetClothFlatten(L.ShownOutfit && L.ShownOutfit->bDrapes && DrapeSetting(L.ShownOutfit, TEXT("Flatten"), 0.f) > 0.5f ? FMath::Clamp(CVarClothFlatten.GetValueOnGameThread(), 0, 16) : 0);
			Garment->SetClothBroad(L.ShownOutfit && L.ShownOutfit->bDrapes ? CVarClothBroad.GetValueOnGameThread() * FMath::RoundToInt32(DrapeSetting(L.ShownOutfit, TEXT("Broad"), 0.f)) : 0);
			Garment->SetClothFlaps(L.ShownOutfit && L.ShownOutfit->bDrapes ? CVarClothFlaps.GetValueOnGameThread() * DrapeSetting(L.ShownOutfit, TEXT("Flaps"), 0.f) : 0.f,
				CVarClothFlapsMost.GetValueOnGameThread() >= 0.f ? CVarClothFlapsMost.GetValueOnGameThread() : DrapeSetting(L.ShownOutfit, TEXT("FlapsMost"), 3.f));
		}
		if (!Garment || &L == &Outer)
		{
			continue;
		}
		const bool bShown = Over && IsLayerShown(L) && L.ShownOutfit;
		const bool bHangs = bShown && L.ShownOutfit->bDrapes;
		Garment->SetClothOrder(bHangs ? Over : nullptr, {}, Behind, Pushed);
		// (a top whose arms are up is drawn as it is skinned, not where its cloth is)
		if (bShown && !bHangs && Pushed.GapCm >= 0.f && L.OutfitComponent->ClothBlendWeight > 0.99f)
		{
			Under.Add(Garment);
		}
	}
	if (UMwhGarmentComponent* Garment = Cast<UMwhGarmentComponent>(Outer.OutfitComponent))
	{
		Garment->SetClothOrder(nullptr, Under, Behind, Pushed);
	}
	// (cycle 8, mwh.Cloth.Layers.Tops) a top over a bottom. With a coat on the order is the coat's, as before
	UMwhGarmentComponent* TopGarment = Cast<UMwhGarmentComponent>(OutfitLayers[MwhWardrobe::LayerTop].OutfitComponent);
	UMwhGarmentComponent* BottomGarment = Cast<UMwhGarmentComponent>(OutfitLayers[MwhWardrobe::LayerBottom].OutfitComponent);
	// (1: over fitted trousers only, whose cloth pushes the top out; 2: a hanging bottom is put behind the hem too: that pushed a skirt into the thigh in the deep bend)
	const int32 TopsMode = CVarClothLayersTops.GetValueOnGameThread();
	const bool bTops = !Over && CVarClothLayers.GetValueOnGameThread() != 0 && TopsMode != 0 && TopGarment && BottomGarment
		&& IsLayerShown(OutfitLayers[MwhWardrobe::LayerTop]) && IsLayerShown(OutfitLayers[MwhWardrobe::LayerBottom]) && OutfitLayers[MwhWardrobe::LayerTop].ShownOutfit
		&& OutfitLayers[MwhWardrobe::LayerBottom].ShownOutfit && (TopsMode >= 2 || !OutfitLayers[MwhWardrobe::LayerBottom].ShownOutfit->bDrapes);
	const bool bBottomHangs = bTops && OutfitLayers[MwhWardrobe::LayerBottom].ShownOutfit->bDrapes;
	// (fitted trousers push the top with a bent hip only: nothing up to 35 degrees between thigh and trunk, all of it from 55 on. Standing and walking the push cost half a
	// millisecond a frame, native, and was not seen)
	float Bent = 0.f;
	if (bTops && !bBottomHangs && BodyComponent)
	{
		static const FName Hips[2] = { TEXT("thigh_l"), TEXT("thigh_r") }, Knees[2] = { TEXT("calf_l"), TEXT("calf_r") };
		static const FName PelvisBone(TEXT("pelvis")), ChestBone(TEXT("spine_03"));
		const FVector Trunk = (BodyComponent->GetBoneLocation(PelvisBone) - BodyComponent->GetBoneLocation(ChestBone)).GetSafeNormal();
		float Bend = 0.f;
		for (int32 Leg = 0; Leg < 2; ++Leg)
		{
			const FVector Thigh = (BodyComponent->GetBoneLocation(Knees[Leg]) - BodyComponent->GetBoneLocation(Hips[Leg])).GetSafeNormal();
			Bend = FMath::Max(Bend, float(FMath::RadiansToDegrees(FMath::Acos(FMath::Clamp(Thigh | Trunk, -1.0, 1.0)))));
		}
		Bent = FMath::SmoothStep(35.f, 55.f, Bend);
	}
	MwhClothLayers::FOrder TopBehind, TopPushed;
	const float TopGive = 0.1f * FMath::Max(CVarClothLayersTopGive.GetValueOnGameThread(), 0.f);
	TopBehind.GapCm = 0.1f * CVarClothLayersTopGap.GetValueOnGameThread();
	TopBehind.Slope = FMath::Max(CVarClothLayersTopSlope.GetValueOnGameThread(), 0.f);
	TopBehind.ReachCm = 8.f;
	TopBehind.bSheetOnly = true;
	TopBehind.bSoftBorder = CVarClothLayersTopSoft.GetValueOnGameThread() != 0;
	// (a top that is drawn skinned, its arms up, cannot be pushed out: there the bottom gives way for all of it, 4 cm more at most)
	const float TopSkinned = TopGarment ? 1.f - FMath::Clamp(TopGarment->ClothBlendWeight, 0.f, 1.f) : 0.f;
	// (2: only as far as the top is drawn skinned; while it is drawn from its cloth each stays as solved. 3: in every pose, and the top is pushed out for the rest: that frayed the band's edge
	// in the Walk and the Run, where the merged version has it whole. 4: in every pose, and the top stays where it is)
	TopBehind.MostCm = TopsMode >= 3 ? TopBehind.GapCm + TopGive + 4.f * TopSkinned : (TopBehind.GapCm + 4.f) * TopSkinned;
	if (const int32 Dump = CVarClothLayersDump.GetValueOnGameThread(); Dump != 0)
	{
		CVarClothLayersDump.AsVariable()->Set(0, ECVF_SetByConsole);
		for (const FMwhOutfitLayer& L : OutfitLayers)
		{
			if (const UMwhGarmentComponent* Garment = Cast<UMwhGarmentComponent>(L.OutfitComponent); Garment && IsLayerShown(L) && L.ShownOutfit)
			{
				Garment->DumpCloth(FPaths::ProjectSavedDir() / TEXT("MwhDumps") / FString::Printf(TEXT("m2cloth%d_%s"), Dump, *L.ShownOutfit->GetName()));
			}
		}
	}
	// (a skirt gives way by TopGive and the top goes out for what is left of it; fitted trousers give no way)
	// (mwh.Cloth.Layers.TopFacing 2: the push fades out where the trousers stand more than 3 cm out, over 3 more, and where they turn away from the top's cloth; 1: all or nothing, up to 4 cm)
	const int32 TopFacing = CVarClothLayersTopFacing.GetValueOnGameThread();
	TopPushed.ReachCm = TopFacing >= 2 ? 6.f : 4.f;
	TopPushed.FadeFromCm = TopFacing >= 2 ? 3.f : 0.f;
	TopPushed.LeastFacing = TopFacing >= 2 ? -0.4f : TopFacing == 1 ? -0.3f : -2.f;
	TopPushed.FullFacing = TopFacing >= 2 ? 0.3f : -2.f;
	const float TopPushCm = 0.1f * CVarClothLayersTopPush.GetValueOnGameThread();
	TopPushed.GapCm = bBottomHangs ? -TopGive : TopFacing >= 2 ? TopPushCm : FMath::Lerp(-TopPushed.ReachCm, TopPushCm, Bent);
	TopPushed.Share = bBottomHangs || TopFacing < 2 ? 1.f : Bent;
	TopPushed.bSheetOnly = true;
	TopPushed.EvenPasses = FMath::Clamp(CVarClothLayersTopEven.GetValueOnGameThread(), 0, 12);
	if (TopGarment)
	{
		// (a top that is drawn as it is skinned, its arms up: nobody sees where its cloth was pushed to, so nothing is worked out)
		TopGarment->SetClothTopOrder(nullptr, TopBehind, bTops && (bBottomHangs ? TopsMode == 3 : TopPushCm >= 0.f && Bent > 0.f) && TopGarment->IsDrawnFromCloth() ? BottomGarment : nullptr, TopPushed);
	}
	if (BottomGarment)
	{
		// (nothing to go behind while the top is all cloth, mode 2: the order is not worked out then)
		BottomGarment->SetClothTopOrder(bBottomHangs && TopBehind.MostCm > 0.05f ? TopGarment : nullptr, TopBehind, nullptr, TopPushed);
	}
	// (cycle 8, mwh.Cloth.Layers.TopLegs) the thighs under a top's hem push its trunk out, whatever is worn on them, cloth or not, or nothing
	if (TopGarment)
	{
		TArray<FName, TInlineAllocator<2>> LegBones;
		TArray<FVector4f, TInlineAllocator<4>> LegsInBone;
		TArray<FVector4f> LegEnds;
		// (1: only over a bottom that is no cloth: seen on three bodies. Cloth trousers push the top themselves, and over a skirt it was not looked at in the deep bend. 2: every bottom)
		const int32 TopLegsMode = CVarClothLayersTopLegs.GetValueOnGameThread();
		const USkeletalMesh* LegsBottomMesh = BottomGarment && IsLayerShown(OutfitLayers[MwhWardrobe::LayerBottom]) ? BottomGarment->GetSkeletalMeshAsset() : nullptr;
		// (3: and without a bottom, where the thighs are bare: in the deep bend they came through the hem. Never under a garment of one piece, as the default outfit: its own legs are in its trunk sheet)
		const UMwhOutfit* LegsTop = OutfitLayers[MwhWardrobe::LayerTop].ShownOutfit;
		const bool bThighsBare = !LegsBottomMesh && LegsTop && (LegsTop->bDrapes || LegsTop->LegacySlot == TEXT("Top"));
		const bool bThighsPush = bThighsBare ? TopLegsMode >= 3 : LegsBottomMesh && (TopLegsMode >= 2 || (TopLegsMode == 1 && LegsBottomMesh->GetMeshClothingAssets().Num() == 0));
		// (3: the hem rides over them; for that each thigh's front: the way the body looks at rest, +Y of its component, square to the thigh and carried by its bone)
		const bool bHemRides = TopLegsMode >= 3;
		TArray<FVector3f, TInlineAllocator<2>> LegFrontsInBone;
		TArray<FVector3f> LegFronts;
		if (!Over && CVarClothLayers.GetValueOnGameThread() != 0 && bThighsPush && IsLayerShown(OutfitLayers[MwhWardrobe::LayerTop]) && Secondary && BodyComponent
			&& TopGarment->IsDrawnFromCloth())
		{
			const FTransform BodyToTop = BodyComponent->GetComponentTransform().GetRelativeTransform(TopGarment->GetComponentTransform());
			const TArray<FTransform>& BodyBones = BodyComponent->GetComponentSpaceTransforms();
			const USkeletalMesh* BodyMesh = BodyComponent->GetSkeletalMeshAsset();
			const FSkelMeshRefPoseOverride* BodyRest = BodyComponent->GetRefPoseOverride().Get();
			for (const FMwhSecBodyCapsule& Capsule : Secondary->GetBodyCapsules())
			{
				const int32 Bone = Capsule.Name == TEXT("thigh_l") || Capsule.Name == TEXT("thigh_r") ? BodyComponent->GetBoneIndex(Capsule.Bone) : INDEX_NONE;
				if (BodyBones.IsValidIndex(Bone))
				{
					LegBones.Add(Capsule.Bone);
					LegsInBone.Emplace(Capsule.A, Capsule.RadiusA);
					LegsInBone.Emplace(Capsule.B, Capsule.RadiusB);
					LegEnds.Emplace(FVector3f(BodyToTop.TransformPosition(BodyBones[Bone].TransformPosition(FVector(Capsule.A)))), Capsule.RadiusA);
					LegEnds.Emplace(FVector3f(BodyToTop.TransformPosition(BodyBones[Bone].TransformPosition(FVector(Capsule.B)))), Capsule.RadiusB);
					const FMatrix44f* ToBone = BodyRest && BodyRest->RefBasesInvMatrix.IsValidIndex(Bone) ? &BodyRest->RefBasesInvMatrix[Bone]
						: BodyMesh && BodyMesh->GetRefBasesInvMatrix().IsValidIndex(Bone) ? &BodyMesh->GetRefBasesInvMatrix()[Bone] : nullptr;
					if (bHemRides && ToBone)
					{
						const FVector3f Axis = (Capsule.B - Capsule.A).GetSafeNormal();
						FVector3f Front = FVector3f(ToBone->TransformVector(FVector3f(0.f, 1.f, 0.f)));
						Front = (Front - Axis * (Front | Axis)).GetSafeNormal();
						LegFrontsInBone.Add(Front);
						LegFronts.Add(FVector3f(BodyToTop.TransformVectorNoScale(BodyBones[Bone].TransformVectorNoScale(FVector(Front)))));
					}
				}
			}
		}
		// (a front for every capsule, or none: then the thighs push as in 1 and 2)
		if (2 * LegFronts.Num() != LegEnds.Num())
		{
			LegFrontsInBone.Reset();
			LegFronts.Reset();
		}
		TopGarment->SetClothLegFronts(LegFrontsInBone, MoveTemp(LegFronts), 0.1f * CVarClothLayersTopLegsClear.GetValueOnGameThread());
		TopGarment->SetClothLegs(Secondary ? Secondary->GetCapsuleVersion() : 0u, LegBones, LegsInBone, MoveTemp(LegEnds));
	}
	// (cycle 8, mwh.Cloth.Floor) the floor under what hangs: where the soles stand (UpdateFloorLift)
	const bool bFloor = CVarClothFloor.GetValueOnGameThread() != 0 && BodyComponent && !BodyLod0.IsEmpty();
	const float FloorZ = bFloor ? float(BodyComponent->GetComponentTransform().TransformPosition(FVector(0.0, 0.0, double(BodyLod0MinZ))).Z) - FloorLiftCm : 0.f;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (UMwhGarmentComponent* Garment = Cast<UMwhGarmentComponent>(L.OutfitComponent))
		{
			Garment->SetClothFloor(bFloor && IsLayerShown(L) && L.ShownOutfit && L.ShownOutfit->bDrapes, FloorZ, 0.1f * FMath::Max(CVarClothFloorLies.GetValueOnGameThread(), 0.f),
				FMath::Clamp(CVarClothFloorSpread.GetValueOnGameThread(), 0.f, 2.f));
		}
	}
	// (cycle 8, mwh.Cloth.Layers.Shins) the lower legs and the feet under what hangs, where the body's bones have them now
	{
		const int32 ShinsMode = CVarClothLayers.GetValueOnGameThread() != 0 ? CVarClothLayersShins.GetValueOnGameThread() : 0;
		const int32 StrideFrames = CVarClothLayersShinsDump.GetValueOnGameThread();
		if (StrideFrames != 0)
		{
			CVarClothLayersShinsDump.AsVariable()->Set(0, ECVF_SetByConsole);
		}
		for (const FMwhOutfitLayer& L : OutfitLayers)
		{
			UMwhGarmentComponent* Garment = Cast<UMwhGarmentComponent>(L.OutfitComponent);
			if (!Garment)
			{
				continue;
			}
			TArray<FName> ShinBones;
			TArray<FVector4f> ShinsInBone, ShinEnds;
			int32 Calves = 0;
			const bool bHangs = Secondary && BodyComponent && IsLayerShown(L) && L.ShownOutfit && L.ShownOutfit->bDrapes;
			if (bHangs && (ShinsMode != 0 || StrideFrames > 0 || Garment->IsDumpingStride()))
			{
				Secondary->GetClothLowerLegs(Garment, ShinBones, ShinsInBone, Calves);
				const FTransform BodyToGarment = BodyComponent->GetComponentTransform().GetRelativeTransform(Garment->GetComponentTransform());
				const TArray<FTransform>& BodyBones = BodyComponent->GetComponentSpaceTransforms();
				for (int32 C = 0; C < ShinBones.Num(); ++C)
				{
					const int32 Bone = BodyComponent->GetBoneIndex(ShinBones[C]);
					if (!BodyBones.IsValidIndex(Bone))
					{
						ShinEnds.Reset();
						break;
					}
					ShinEnds.Emplace(FVector3f(BodyToGarment.TransformPosition(BodyBones[Bone].TransformPosition(FVector(FVector3f(ShinsInBone[2 * C]))))), ShinsInBone[2 * C].W);
					ShinEnds.Emplace(FVector3f(BodyToGarment.TransformPosition(BodyBones[Bone].TransformPosition(FVector(FVector3f(ShinsInBone[2 * C + 1]))))), ShinsInBone[2 * C + 1].W);
				}
			}
			const bool bAnyShins = !ShinEnds.IsEmpty();
			Garment->SetClothShins(ShinBones, ShinsInBone, MoveTemp(ShinEnds), Calves, ShinsMode);
			if (StrideFrames > 0 && bAnyShins)
			{
				Garment->DumpClothStride(FPaths::ProjectSavedDir() / TEXT("MwhDumps") / FString::Printf(TEXT("%s_%s"), *CVarClothLayersShinsDumpName.GetValueOnGameThread(), *L.ShownOutfit->GetName()),
					StrideFrames);
			}
			if (Secondary && Garment->IsDumpingStride())
			{
				TArray<FVector4f> Rounds;
				TArray<FIntPoint> RoundLinks;
				Secondary->GetClothRounds(Garment, Rounds, RoundLinks);
				Garment->SetClothRounds(MoveTemp(Rounds), MoveTemp(RoundLinks));
			}
		}
	}
	if ((Over || bTops || bFloor) && CVarClothLayersTrace.GetValueOnGameThread() != 0)
	{
		static double LastLine = 0.0;
		const double Now = FPlatformTime::Seconds();
		if (Now - LastLine > 0.5)
		{
			LastLine = Now;
			FString Line;
			for (const FMwhOutfitLayer& L : OutfitLayers)
			{
				if (const UMwhGarmentComponent* Garment = Cast<UMwhGarmentComponent>(L.OutfitComponent); Garment && IsLayerShown(L))
				{
					int32 Moved = 0;
					float MostCm = 0.f, Ms = 0.f;
					Garment->GetClothOrderStats(Moved, MostCm, Ms);
					Line += FString::Printf(TEXT(" %s=%d/%.1fcm/%.3fms"), L.ShownOutfit ? *L.ShownOutfit->GetName() : TEXT("none"), Moved, MostCm, Ms);
					Line += Garment->GetHoodMs() > 0.f ? FString::Printf(TEXT("(hood %.3fms)"), Garment->GetHoodMs()) : FString();
				}
			}
			if (!Over)
			{
				Line += FString::Printf(TEXT(" tops=%d bottom_hangs=%d bent=%.2f top_blend=%.2f floor_z=%.1f"), bTops ? 1 : 0, bBottomHangs ? 1 : 0, Bent, TopGarment ? TopGarment->ClothBlendWeight : -1.f, bFloor ? FloorZ : -999.f);
			}
			MwhPage::Line(TEXT("UE_RUN MWH_CLOTH_LAYERS (particles moved in the last frame / furthest / cost)") + Line);
		}
	}
}

void AMwhLiveFace::UpdateHiddenFaceCull()
{
	// (a bottom's and the shoes' skin has nothing to do with the arms. A cape goes up with them: what is cut under it is drawn then, over a top or not, UpdateOutfitTrim)
	const bool bTopShown = IsLayerShown(OutfitLayers[MwhWardrobe::LayerTop]);
	if (!bHiddenFacesApplied || !BodyComponent || !BodyComponent->IsVisible() || (!bTopShown && !IsLayerShown(OutfitLayers[MwhWardrobe::LayerOuter])))
	{
		HiddenFacesOpen = 0.f;
		HiddenFacesRaise = 0.f;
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
	// (open or not, with a few degrees between: the merged map is drawn again only then; TickWardrobe gives it to the skin. Until cycle 6 the cull value went from the
	// map's to none over 60 to 100 degrees, and what the map culls whole came back at 92)
	// (and not for an arm that only swings past the angle, as in the Run: five frames open in every 150, each change writing the garments' index buffers and the skin's map)
	const bool bArmsUp = Elevation > (HiddenFacesOpen > 0.f ? HiddenArmsTo : HiddenArmsFrom);
	HiddenArmsUpS = bArmsUp ? HiddenArmsUpS + FMath::Max(GetWorld() ? GetWorld()->GetDeltaSeconds() : 0.f, 0.f) : 0.f;
	HiddenFacesOpen = bArmsUp && (HiddenFacesOpen > 0.f || HiddenArmsUpS > CVarOutfitArmsHold.GetValueOnGameThread() || Elevation > HiddenArmsFrom + HiddenArmsAtOnce) ? 1.f : 0.f;
	// (in tenths: the skin's materials are written when it changes)
	HiddenFacesRaise = bTopShown ? FMath::RoundToFloat(FMath::SmoothStep(110.f, 150.f, Elevation) * 10.f) / 10.f : 0.f;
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
	// (every legacy garment on screen but shoes: a top and a bottom worn together hold what each covers)
	FString Slot, Names;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (IsLayerShown(L) && L.ShownOutfit->ClearanceCm > 0.f && L.ShownOutfit->LegacySlot != TEXT("Shoes"))
		{
			Slot += (Slot.IsEmpty() ? TEXT("") : TEXT("+")) + L.ShownOutfit->LegacySlot;
			Names += (Names.IsEmpty() ? TEXT("") : TEXT("+")) + L.ShownOutfit->Name;
		}
	}
	const bool bWorn = !Slot.IsEmpty();
	const bool bSet = Slot.Contains(TEXT("Set")), bTop = Slot.Contains(TEXT("Top")), bBottom = Slot.Contains(TEXT("Bottom"));
	const float Hold = bWorn ? FMath::Clamp(CVarTissueHold.GetValueOnGameThread(), 0.f, 1.f) : 1.f;
	// The underwear printed on the skin holds what it covers too (the Sports Set a character wears by default, or Body Skin's style): a sports bra takes
	// more than half of a breast's swing (mwh.Outfit.UnderwearHold; Docs/CYCLE6.md, Tissue and hair), a bra or a bikini top half of that; shorts and
	// briefs hold the glutes a little. Bare (Outfits > None, no style) nothing is held
	const bool bSportsSet = Wardrobe.HasSportsSet() && Look.SkinSettings.Skin.UnderwearStyle == EMwhUnderwearStyle::None;
	const EMwhUnderwearStyle Style = bSportsSet ? EMwhUnderwearStyle::SportsSet : Look.SkinSettings.Skin.UnderwearStyle;
	const bool bUnderTop = (bSportsSet || Look.SkinSettings.Skin.bShowTopUnderwear)
		&& (Style == EMwhUnderwearStyle::SportsSet || Style == EMwhUnderwearStyle::BraThong || Style == EMwhUnderwearStyle::Bikini);
	const float SportsHold = FMath::Clamp(CVarUnderwearHold.GetValueOnGameThread(), 0.05f, 1.f);
	const float UnderChest = !bUnderTop ? 1.f : Style == EMwhUnderwearStyle::SportsSet ? SportsHold : 0.5f * (1.f + SportsHold);
	const float UnderGlutes = Style == EMwhUnderwearStyle::SportsSet || Style == EMwhUnderwearStyle::Briefs ? 0.8f : 1.f;
	const FString Under = FString::Printf(TEXT("%d/%d/%d"), int32(Style), bUnderTop ? 1 : 0, FMath::RoundToInt32(SportsHold * 1000.f));
	Slot += TEXT("|") + Under;
	// (the hold in thousandths, as the key's text had it)
	const int32 HoldKey = FMath::RoundToInt32(Hold * 1000.f) + 1000 * FMath::RoundToInt32(CVarChestHold.GetValueOnGameThread() * 1000.f);
	if (bGarmentTissueSet && GarmentTissueSlot == Slot && GarmentTissueHold == HoldKey && GarmentTissueVersion == Secondary->GetCapsuleVersion())
	{
		return;
	}
	if (bGarmentTissueSet && GarmentTissueVersion == Secondary->GetCapsuleVersion() && !TakeWearTurn())
	{
		return;
	}
	bGarmentTissueSet = true;
	GarmentTissueSlot = Slot;
	GarmentTissueHold = HoldKey;
	GarmentTissueVersion = Secondary->GetCapsuleVersion();
	FString Held;
	TArray<FMwhSecRegionHold, TInlineAllocator<8>> Softness;
	for (const FMwhSecFleshRegion& Region : FleshAsset->Regions)
	{
		const FString Name = Region.Name.ToString();
		const bool bChest = Name.StartsWith(TEXT("breast"));
		const bool bBelly = Name == TEXT("belly");
		const bool bGlutes = Name.StartsWith(TEXT("glute"));
		const bool bCovered = bSet ? (bChest || bBelly || bGlutes) : ((bTop && (bChest || bBelly)) || (bBottom && (bBelly || bGlutes)));
		const float CoverHold = bChest && CVarFollowTissue.GetValueOnGameThread() > 0.f ? FMath::Clamp(CVarChestHold.GetValueOnGameThread(), 0.f, 1.f) : Hold;
		const float RegionHold = FMath::Min(bCovered ? CoverHold : 1.f, bChest ? UnderChest : bGlutes ? UnderGlutes : 1.f);
		Softness.Add({ Region.Name, RegionHold, bCovered });
		Held += RegionHold < 1.f ? FString::Printf(TEXT(" %s=%.2f"), *Name, RegionHold) : FString();
	}
	Secondary->SetRegionSoftnesses(Softness);
	// (a body drag makes a new body every update: the regions are set again for it, the line is written once)
	const FString Line = FString::Printf(TEXT("UE_RUN MWH_SEC_TISSUE_HOLD outfit=%s slot=%s hold=%.2f underwear=%s regions:%s"), Names.IsEmpty() ? TEXT("none") : *Names, *Slot, Hold, *Under,
		Held.IsEmpty() ? TEXT(" none") : *Held);
	if (Line != GarmentTissueLogged)
	{
		GarmentTissueLogged = Line;
		MwhPage::Line(Line);
	}
}

namespace
{
	TAutoConsoleVariable<int32> CVarClothClock(TEXT("mwh.Cloth.Clock"), 1,
		TEXT("1: every cloth is solved in steps of the same length, mwh.Cloth.Clock.StepHz of them a second, whenever a frame is long enough for more than one: a fitted garment's "
			"as many steps a frame as that takes (at 60 steps a second: 1 at 60 frames a second and above, 2 at 30), a hanging garment's its settings' steps for each sixtieth of "
			"a second (2 x 2 at 60 as before, 4 x 2 at 30), and the iterations of a step are the settings' at any rate. 0: as before: a fitted garment one step a frame and a "
			"hanging one its settings' steps a frame, however long the frame, and the engine makes more iterations in a longer frame. Read every frame"));
	// (120 steps a second, two a frame at 60, were measured too, Docs/CYCLE8_CLOTH.md: the middle particle swings the same within a tenth, more cloth lies on its limit,
	// the largest jump in a frame is a quarter to two thirds larger, and the solve costs 1.4 to 1.7 times as much. At 60 the clock costs nothing at 60 frames a second and
	// steps twice at 30; above 60 frames a second a step is a frame, as before)
	TAutoConsoleVariable<float> CVarClothClockHz(TEXT("mwh.Cloth.Clock.StepHz"), 60.f,
		TEXT("The cloth's steps a second (mwh.Cloth.Clock 1). 120: two steps a frame at 60 frames a second and one at 120, for 1.4 to 1.7 times the solve"));
}

void AMwhLiveFace::UpdateClothClock(float DeltaSeconds, bool bReset, double Rate)
{
	const bool bOn = CVarClothClock.GetValueOnGameThread() != 0;
	const bool bChanged = bOn != bClothClockOn;
	if (bChanged)
	{
		bClothClockOn = bOn;
		// (the engine's iterations by the frame's length, 60 a second counted as the settings': with steps of one length the settings' own are right at any rate)
		if (IConsoleVariable* Independent = IConsoleManager::Get().FindConsoleVariable(TEXT("p.ChaosCloth.Solver.DisableTimeDependentNumIterations")))
		{
			Independent->Set(bOn ? 1 : 0, ECVF_SetByCode);
		}
	}
	// The cloth's own time step: the frame's, capped and smoothed as the engine does it (ClothingSimulation.cpp FillDeltaSeconds, ChaosClothingSimulation.cpp Simulate_AnyThread).
	// The count of steps changes only when the frame time has moved well past the middle between two counts: a frame rate that wavers does not flip it every frame
	const float Hz = FMath::Clamp(CVarClothClockHz.GetValueOnGameThread(), 30.f, 480.f);
	ClothClockDt += 0.1f * (FMath::Min(DeltaSeconds, UPhysicsSettings::Get()->MaxPhysicsDeltaTime) - ClothClockDt);
	const float Want = Hz * ClothClockDt;
	if (ClothClockSteps < 1 || FMath::Abs(Want - float(ClothClockSteps)) > 0.6f)
	{
		ClothClockSteps = FMath::Clamp(FMath::RoundToInt32(Want), 1, 8);
	}
	if (!bOn && !bChanged)
	{
		return;
	}
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		UClothingSimulationInteractor* Interactor = IsLayerShown(L) ? L.OutfitComponent->GetClothingSimulationInteractor() : nullptr;
		if (!Interactor)
		{
			continue;
		}
		// (every frame: the steps of a cloth made anew are its settings', and the frames that start a cloth again set their own above)
		Interactor->SetNumSubsteps(ClothStepsOf(L, bOn && bReset, Rate));
		// (the spring of a loose cloth for steps of this length; with the clock off, for the sixtieth it is made for)
		MwhClothLoose::DriveForStep(*Interactor, *L.OutfitComponent->GetSkeletalMeshAsset(), bOn ? ClothClockDt / float(ClothClockSteps) : 0.f);
	}
}

int32 AMwhLiveFace::ClothStepsOf(const FMwhOutfitLayer& L, bool bReset, double Rate) const
{
	// (a hanging garment's settings are the steps of a sixtieth of a second: as many for the same time at any frame rate, more for a clip played faster)
	const bool bDrapes = L.ShownOutfit && L.ShownOutfit->bDrapes;
	const float Settings = bDrapes ? DrapeSetting(L.ShownOutfit, TEXT("Steps"), float(CVarDrapeSteps.GetValueOnGameThread())) : 1.f;
	int32 Steps = FMath::RoundToInt32(Settings);
	if (bClothClockOn)
	{
		const double Sixtieths = double(ClothClockSteps) * 60.0 / double(FMath::Clamp(CVarClothClockHz.GetValueOnGameThread(), 30.f, 480.f));
		Steps = bDrapes ? FMath::CeilToInt32(double(Settings) * Sixtieths * Rate - 0.01) : ClothClockSteps;
	}
	// (a cloth that starts again: more steps in that frame, a fitted garment's as a hanging one's)
	Steps = bReset ? FMath::Max(Steps, CVarDrapeResetSteps.GetValueOnGameThread()) : Steps;
	return FMath::Clamp(Steps, 1, 12);
}

void AMwhLiveFace::GetGarmentMoves(float DeltaSeconds, TArray<FMwhGarmentBoneMove>& Out)
{
	// What is worn goes with the tissue of this frame's solve, the one the skin is drawn with: the garments' pose ticks after the tissue's component and waits for its solve
	// here (the cloth's colliders are given again by it). Until cycle 7 it was the solve of the frame before taken on by its speed (Docs/CYCLE7.md, Tissue and clipping)
	bool bWorn = false;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		bWorn |= IsLayerShown(L);
	}
	const bool bSolved = bWorn && Secondary && Secondary->FinishSolveForGarments();
	// (a pose that was set reaches the bones a frame or two after it was asked for: started again only on the first of them, a skirt met a leg that had jumped through it. And
	// a pose may jump unasked: a clip's time dragged, a tracker's pop. A knee that goes further in a frame than one and a half times a run's fastest, and further than a leg is thick, has jumped)
	// (a clip played faster takes the knees further in a frame: no jump either. The cloth gets as many more steps, so that a leg goes no further in one of them)
	// (a clip whose clock stands takes them nowhere, whatever its rate: with the time bar dragged at ten times the rate a knee would have to go over a metre to have jumped)
	const bool bClipRuns = !bAnimPaused && AnimationHoldTime < 0.f && !bEditPoseHeld;
	const double Rate = CVarDrapeFollowRate.GetValueOnGameThread() != 0 && bClipRuns ? FMath::Max(double(GetBodyRate()), 1.0) : 1.0;
	bDrapeResetSteps |= Rate != DrapeRate;
	DrapeRate = Rate;
	if (BodyComponent)
	{
		const double Jump = FMath::Max(12.0, 700.0 * Rate * DeltaSeconds);
		static const FName Knees[2] = { TEXT("calf_l"), TEXT("calf_r") };
		for (int32 Side = 0; Side < 2; ++Side)
		{
			const int32 Bone = BodyComponent->GetBoneIndex(Knees[Side]);
			const FVector Now = BodyComponent->GetComponentSpaceTransforms().IsValidIndex(Bone) ? BodyComponent->GetComponentSpaceTransforms()[Bone].GetLocation() : FVector::ZeroVector;
			DrapeResetFrames = FVector::DistSquared(Now, DrapeKnees[Side]) > Jump * Jump ? FMath::Max(DrapeResetFrames, 1) : DrapeResetFrames;
			DrapeKnees[Side] = Now;
		}
	}
	// (cycle 8, mwh.Cloth.Restart: in which of these frames the pose did jump, MwhLiveClothRestart.cpp. Once a frame; always true with mwh.Cloth.Restart 0)
	const bool bPoseJumped = PlanClothRestart(FMath::Max(12.0, 700.0 * Rate * DeltaSeconds));
	const bool bClothStartsAgain = DrapeResetFrames > 0 && bPoseJumped;
	if (DrapeResetFrames > 0 || bDrapeResetSteps)
	{
		// (a cloth that starts again starts where it is skinned to, a leg through it in places: more steps in those frames, and it is off the leg before it is drawn)
		const bool bFrameAfterSet = DrapeResetFrames > 0;
		const bool bReset = bClothStartsAgain;
		DrapeResetCount += bReset ? 1 : 0;
		DrapeResetFrames = FMath::Max(DrapeResetFrames - 1, 0);
		bDrapeResetSteps = bFrameAfterSet;
		for (const FMwhOutfitLayer& L : OutfitLayers)
		{
			if (IsLayerShown(L) && (L.ShownOutfit->bDrapes || CVarClothRestart.GetValueOnGameThread() != 0))
			{
				if (bFrameAfterSet)
				{
					RestartLayerCloth(L, bReset);
				}
				if (UClothingSimulationInteractor* Interactor = L.ShownOutfit->bDrapes ? L.OutfitComponent->GetClothingSimulationInteractor() : nullptr)
				{
					Interactor->SetNumSubsteps(FMath::Clamp(bReset ? CVarDrapeResetSteps.GetValueOnGameThread()
					: FMath::RoundToInt32(DrapeSetting(L.ShownOutfit, TEXT("Steps"), float(CVarDrapeSteps.GetValueOnGameThread()))), 1, 12));
				}
			}
		}
	}
	if (Rate > 1.0 && !bDrapeResetSteps)
	{
		// (asked for every frame: a garment put on meanwhile begins with the steps of its settings)
		for (const FMwhOutfitLayer& L : OutfitLayers)
		{
			if (UClothingSimulationInteractor* Interactor = IsLayerShown(L) && L.ShownOutfit->bDrapes ? L.OutfitComponent->GetClothingSimulationInteractor() : nullptr)
			{
				const double Steps = double(DrapeSetting(L.ShownOutfit, TEXT("Steps"), float(CVarDrapeSteps.GetValueOnGameThread())));
				Interactor->SetNumSubsteps(FMath::Clamp(FMath::CeilToInt32(Steps * Rate), 1, 8));
			}
		}
	}
	// (cycle 8, mwh.Cloth.Clock: the steps of every garment's cloth by the frame's length; it has the last word on them in a frame)
	UpdateClothClock(DeltaSeconds, bClothStartsAgain, Rate);
	// (the garment over the chest: the top, or a coat worn without one)
	const FMwhOutfitLayer& Top = OutfitLayers[IsLayerShown(OutfitLayers[MwhWardrobe::LayerTop]) ? MwhWardrobe::LayerTop : MwhWardrobe::LayerOuter];
	const float Gain = CVarFollowTissue.GetValueOnGameThread();
	if (Gain <= 0.f || !Secondary || !BodyComponent || !IsLayerShown(Top))
	{
		return;
	}
	static const FName Regions[2] = { TEXT("breast_l"), TEXT("breast_r") };
	static const FName Bones[2] = { TEXT("clavicle_pec_l"), TEXT("clavicle_pec_r") };
	for (int32 Side = 0; Side < 2; ++Side)
	{
		FVector Move;
		const int32 Bone = BodyComponent->GetBoneIndex(Bones[Side]);
		if (Top.OutfitChestWeight[Side] > 0.05f && Bone != INDEX_NONE && Secondary->GetRegionMove(Regions[Side], bSolved ? 0.f : DeltaSeconds, Move))
		{
			// (the cloth takes the bone's share of its move: the bone goes as much further)
			Out.Add({ Bone, Move * (Gain / FMath::Max(Top.OutfitChestWeight[Side], 0.1f)) });
		}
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
	const FMwhStepCost TickCost(TEXT("tick_secondary"), 8.0);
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
	// (the hair's pose jumps are judged by the clip's play rate too, as the tissue's are below. A clip that is held does not play: the pose a scrub
	// of the timeline sets is a jump at any rate)
	const float HairTimeScale = AnimationHoldTime < 0.f ? GetBodyRate() : 1.f;
	for (UMwhHairSimComponent* Sim : HairSimComponents)
	{
		if (Sim)
		{
			Sim->SetTimeScale(HairTimeScale);
		}
	}
	UpdateHairWind(DeltaSeconds);
	// (a body clip played faster than authored: its accelerations are no pose that was set; the tissue's jump limits go with its rate. Anything
	// else that poses the body, a face-only row, the hop, a live tracker, runs in real time)
	if (Secondary)
	{
		Secondary->SetTimeScale(GetBodyRate());
		// the hands press the tissue in a little while the webcam's tracker moves them, or a reach test does (mwh.Sec.HandContacts)
		Secondary->SetHandContacts((bMocapDriving && LiveWeight > 0.f) || Reaches[0].bActive || Reaches[1].bActive);
	}
	{
		const double TraceStart = FPlatformTime::Seconds();
		TraceMotion();
		Timer.Skipped += FPlatformTime::Seconds() - TraceStart;
	}
	// (each garment's cloth blend, trim and correctives)
	ForEachOutfitLayer([this](int32)
		{
			UpdateClothBlend();
			UpdatePleatArms();
			UpdateOutfitTrim();
			UpdateOutfitCorrectives();
		});
	UpdateClothOrder();
	{
		const FMwhStepCost Cost(TEXT("hidden_faces"));
		UpdateHiddenFaceCull();
		UpdateCoveredUnderwear();
	}
	{
		const FMwhStepCost Cost(TEXT("garment_tissue"));
		UpdateGarmentTissue();
	}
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
	if (!Secondary || !UsesHairSimPlugin())
	{
		return;
	}
	if (IsBodyEditing() || (BodyCommitsInFlight > 0 && CVarHairMeetsCommit.GetValueOnGameThread() != 0))
	{
		// (the clip plays on under a drag: the hair's bodies go on with the tissue under them, as they were made. A commit whose vertices are still on
		// their way brings its colliders with it: MeetCommittedBody)
		GiveHairTissueOffsets(DeltaSeconds);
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
			CVarHairFace.AsVariable(), CVarHairFaceSkipBones.AsVariable(), CVarHairSkinFit.AsVariable(), CVarHairCapsulesInside.AsVariable(), CVarHairCollar.AsVariable() })
		{
			Variable->OnChangedDelegate().AddLambda([](IConsoleVariable*) { ++GHairColliderCVarSerial; });
		}
	}
	if (HairCapsuleCVarSerial != GHairColliderCVarSerial)
	{
		HairCapsuleCVarSerial = GHairColliderCVarSerial;
		HairCapsuleSettingsNow = FString::Printf(TEXT("%d %s %s %.2f %d %.2f %.2f %.2f %s face %d "), CVarGarmentGrowth.GetValueOnGameThread(), *CVarHairSkipColliders.GetValueOnGameThread(),
			*CVarHairExtraColliders.GetValueOnGameThread(), CVarHairCapsuleGrow.GetValueOnGameThread(), CVarHairSkin.GetValueOnGameThread(), CVarHairSkinRadius.GetValueOnGameThread(),
			CVarHairSkinSpacing.GetValueOnGameThread(), CVarHairSkinMargin.GetValueOnGameThread(), *CVarHairSkinBones.GetValueOnGameThread(), CVarHairFace.GetValueOnGameThread())
			+ CVarHairFaceSkipBones.GetValueOnGameThread() + FString::Printf(TEXT(" fit %d inside %d collar %d"), CVarHairSkinFit.GetValueOnGameThread(), CVarHairCapsulesInside.GetValueOnGameThread(),
				CVarHairCollar.GetValueOnGameThread());
	}
	// (the face's skin moved, or has other weights: only the scalp hair meets it. Its spheres are chosen again, but not while the face is being shaped: they go along then)
	const int32 ScalpSlot = int32(EMwhGroomSlot::Hair);
	UMwhHairSimComponent* Scalp = HairSimComponents.IsValidIndex(ScalpSlot) ? HairSimComponents[ScalpSlot].Get() : nullptr;
	const bool bOnFace = Scalp && Scalp->GetGroom();
	const bool bHeld = IsHairFaceHeld();
	if ((bHairCapsulesDirty || bWanted != bHairCapsulesGiven || HairCapsuleSettingsNow != HairCapsuleSettings || (bOnFace && !bHeld && HairFaceSerial != FaceSkinSerial)
		|| (bWanted && Secondary->GetCapsuleVersion() != HairCapsuleVersion)) && TakeWearTurn())
	{
		HairCapsuleSettings = HairCapsuleSettingsNow;
		UpdateHairCapsules();
	}
	else if (bOnFace && bHeld && HairCapsuleFaceSerial != FaceSkinSerial)
	{
		HairCapsuleFaceSerial = FaceSkinSerial;
		TArray<FVector3f> Centres;
		Centres.Reserve(HairFaceSpheres.Num());
		for (const FHairFaceSphere& Sphere : HairFaceSpheres)
		{
			Centres.Add(HairFaceCentre(Sphere));
		}
		Scalp->MoveTargetSpheres(Centres);
	}
	// (cycle 8: ... and each frame they go with the soft tissue under them)
	GiveHairTissueOffsets(DeltaSeconds);
}

void AMwhLiveFace::GiveHairTissueOffsets(float DeltaSeconds)
{
	// The hair lies on the skin as the soft tissue draws it (cycle 8). Its skin spheres were skinned by the bones alone and its balls on the breasts rode the
	// clavicle_pec bones: a breast that swung left the hair on the place it has at rest, up to its whole swing away. Each frame the spheres' places on the skin get
	// what the tissue does to the skin there, in the reference pose (UMwhSecondaryComponent::GetSkinPlaceOffsets), and the breasts' balls their region's move.
	// The hair ticks before this frame's solve is taken (TG_PostPhysics; the tissue's result comes in TG_PostUpdateWork): the last solve's numbers are taken
	// on by their speed for the frame's time. The offsets: the two breasts' first, then one per skin sphere (UpdateHairCapsules gives the places and the indices)
	if (!HairSimComponents.ContainsByPredicate([](const TObjectPtr<UMwhHairSimComponent>& Sim) { return Sim && Sim->GetGroom(); }))
	{
		// (no hair is simulated: nothing to follow the skin for)
		return;
	}
	TArray<FVector3f>& Offsets = HairTissueOffsets;
	Offsets.Reset();
	if (bHairCapsulesGiven && Secondary && Secondary->IsActive() && CVarHairSkinFollowsTissue.GetValueOnGameThread() != 0)
	{
		static const FName Regions[2] = { TEXT("breast_l"), TEXT("breast_r") };
		// (the places as the spheres were made on them: after a new fit the spheres wait for their turn, and go on with the tissue as they are)
		Secondary->GetSkinPlaceOffsets(DeltaSeconds, Offsets);
		FVector3f Moves[2];
		for (int32 Side = 0; Side < 2; ++Side)
		{
			FVector Move;
			Moves[Side] = Secondary->GetRegionMove(Regions[Side], DeltaSeconds, Move) ? FVector3f(Move) : FVector3f::ZeroVector;
		}
		Offsets.Insert(Moves, 2, 0);
	}
	for (UMwhHairSimComponent* Sim : HairSimComponents)
	{
		if (Sim && Sim->GetGroom())
		{
			Sim->SetCapsuleOffsets(Offsets);
		}
	}
}

void AMwhLiveFace::MeetCommittedBody()
{
	// (the soft tissue fits its colliders on its own tick, after this actor's: the hair would start on those of the body before)
	if (CVarHairMeetsCommit.GetValueOnGameThread() != 0 && Secondary && UsesHairSimPlugin() && !IsBodyEditing() && BodyCommitsInFlight == 0
		&& HairSimComponents.ContainsByPredicate([](const TObjectPtr<UMwhHairSimComponent>& Sim) { return Sim && Sim->GetGroom(); })
		&& Secondary->FitRestNow())
	{
		UpdateHairCapsules();
	}
}

void AMwhLiveFace::UpdateHairCapsules()
{
	const FMwhStepCost Cost(TEXT("hair_capsules"));
	bHairCapsulesDirty = false;
	const bool bWanted = Secondary && Secondary->IsActive() && CVarHairCapsules.GetValueOnGameThread() != 0;
	if (!HairSimComponents.ContainsByPredicate([](const TObjectPtr<UMwhHairSimComponent>& Sim) { return Sim && Sim->GetGroom(); }))
	{
		// (no hair is simulated: nothing meets them. One that is put on asks for them: UpdateHairSim)
		HairCollar.Reset();
		bHairCapsulesGiven = bWanted;
		HairCapsuleVersion = Secondary ? Secondary->GetCapsuleVersion() : MAX_uint32;
		return;
	}
	const TConstArrayView<FMwhSecSkinPoint> SkinPoints = bWanted && CVarHairSkin.GetValueOnGameThread() != 0 ? Secondary->GetSkinPoints() : TConstArrayView<FMwhSecSkinPoint>();
	const TArray<int32> SkinChosen = ChooseHairSkin(SkinPoints);
	const TArray<float> SkinGrowth = UpdateGarmentGrowth(SkinPoints, SkinChosen);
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
				const float Fitted = FMath::Lerp(Capsule.RadiusA, Capsule.RadiusB, (float(Part) + 0.5f) / float(Parts));
				// (no part of it over the skin: by the most it stands out of the skin it was fitted to, half its radius at most)
				const float Inside = CVarHairCapsulesInside.GetValueOnGameThread() != 0 ? FMath::Min(FMath::Max(Capsule.Outside, 0.f), 0.5f * Fitted) : 0.f;
				Out.Radius = Fitted - Inside + Growth + CVarHairCapsuleGrow.GetValueOnGameThread();
				// (cycle 8: a breast's ball goes with its tissue, the first two of the offsets GiveHairTissueOffsets gives)
				Out.Offset = Capsule.Name == TEXT("breast_l") ? 0 : Capsule.Name == TEXT("breast_r") ? 1 : INDEX_NONE;
			}
		}
	}
	// The trunk's skin itself, as spheres whose surface is the skin (a collider on a bone stands inside the skin by centimetres on a full body, and the hair a groom
	// was shaped on another body with lies in it): spread over the points of the bones the hair meets, a worn garment's thickness added
	int32 Skin = 0;
	TArray<float> SkinRadii;
	TArray<FVector3f> SkinPlaces;
	if (!SkinChosen.IsEmpty())
	{
		const float Radius = FMath::Max(CVarHairSkinRadius.GetValueOnGameThread(), 0.5f);
		const float Margin = CVarHairSkinMargin.GetValueOnGameThread();
		for (int32 Index = 0; Index < SkinChosen.Num(); ++Index)
		{
			const FMwhSecSkinPoint& Point = SkinPoints[SkinChosen[Index]];
			FMwhHairSimBoneCapsule& Out = Capsules.AddDefaulted_GetRef();
			Out.Bone = Point.Bone;
			// (the sphere as large as the body under the point lets it be: its surface is the skin's all round, not only at the point)
			const float Fit = CVarHairSkinFit.GetValueOnGameThread() != 0 ? FMath::Clamp(Point.FreeRadius + Margin, FMath::Min(HairSkinLeastRadius, Radius), Radius) : Radius;
			const float Under = Fit - Margin - (SkinGrowth.IsValidIndex(Index) ? SkinGrowth[Index] : 0.f);
			if (CVarHairSkin.GetValueOnGameThread() >= 2 && Point.Bones[0] != INDEX_NONE)
			{
				// (2: the sphere follows the skin as the skin is posed, by its vertex's own bones)
				Out.bSkinned = true;
				// (cycle 8: ... and as the soft tissue moves it there: its place's offset follows the two breasts' in GiveHairTissueOffsets)
				Out.Offset = 2 + SkinPlaces.Add(Point.Position);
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
			Out.Radius = Fit;
			SkinRadii.Add(Fit);
			Out.bSkin = true;
			// (hair that lies on the trunk has a share of its groomed place carried by the skin there: not on the neck, which the head turns on, nor on an arm)
			const FString SkinBoneName = Point.Bone.ToString();
			Out.bCarries = SkinBoneName.StartsWith(TEXT("spine_")) || SkinBoneName.StartsWith(TEXT("clavicle_"));
			++Skin;
		}
	}
	// (the places are found with the switch off too: the test line counts the hair under them)
	ChooseHairCollar(Capsules);
	int32 Collar = 0, Hood = 0;
	const int32 CollarMode = CVarHairCollar.GetValueOnGameThread();
	for (const FHairCollarPlace& Place : HairCollar)
	{
		if (bWanted && (CollarMode == 3 ? Place.Mode == 3 || (Place.Mode == 1 && !Place.bFilled) : Place.Mode <= CollarMode))
		{
			Hood += Place.Mode == 3 ? 1 : 0;
			FMwhHairSimBoneCapsule& Out = Capsules.AddDefaulted_GetRef();
			Out.Name = TEXT("collar");
			Out.bSkinned = true;
			Out.bSkin = true;
			Out.A = Place.At;
			Out.B = Place.At - Place.Normal * (Place.Radius - CVarHairSkinMargin.GetValueOnGameThread());
			for (int32 Influence = 0; Influence < int32(UE_ARRAY_COUNT(Out.TargetBones)); ++Influence)
			{
				Out.TargetBones[Influence] = Place.Bones[Influence];
				Out.TargetWeights[Influence] = Place.Weights[Influence];
			}
			Out.Radius = Place.Radius;
			++Collar;
		}
	}
	if (Secondary)
	{
		Secondary->FollowSkinPlaces(SkinPlaces);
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
	HairCapsuleFaceSerial = FaceSkinSerial;
	SkinRadii.Sort();
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEC_HAIR capsules=%d palms=%d skin=%d face=%d collar=%d/%d hood=%d grooms=%d skin_radius_cm=%.1f/%.1f/%.1f grown:%s"), Capsules.Num(), Palms, Skin, Face, Collar,
		HairCollar.Num(), Hood, Grooms,
		SkinRadii.IsEmpty() ? 0.f : SkinRadii[0], SkinRadii.IsEmpty() ? 0.f : SkinRadii[SkinRadii.Num() / 2], SkinRadii.IsEmpty() ? 0.f : SkinRadii.Last(), Grown.IsEmpty() ? TEXT(" none") : *Grown));
}

void AMwhLiveFace::UpdateLimbGarment()
{
	// The forearms and hands kept out of the worn garment (Docs/CYCLE5.md, Webcam face and arm collision): the limb fix knows the trunk's skin; a garment
	// stands off it, and a sleeve off the arm, so an arm the fix kept out of the skin could still lie in the garment (a heavy body's
	// forearm and cuff inside the chest). Measured once per body and fitted garment, as the hair's garment growth is: at each point of the
	// trunk's proxy the median of the garment's vertices within 4 cm along the skin's normal, at each limb point the same away from its
	// bone's axis (cm, 0 to 3; a point the garment does not cover has none)
	const TSharedPtr<const FMwhSecContactRest, ESPMode::ThreadSafe> Rest = Secondary ? Secondary->GetLimbContactRest() : nullptr;
	// (every garment on screen: their fits' serials as the key, their vertices gathered only when it changed)
	int32 Serial = 0;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (IsLayerShown(L) && !L.OutfitLod0.IsEmpty())
		{
			Serial = Serial * 131 + L.OutfitLod0Serial * 4 + L.Index + 1;
		}
	}
	const bool bWorn = Rest && Serial != 0 && BodyComponent->GetSkinnedAsset() && CVarLimbGarment.GetValueOnGameThread() != 0;
	const FLimbGarmentKey Key{ Rest.Get(), bWorn, bWorn ? Serial : 0 };
	if (Key == LimbGarmentKey || (Key.Rest == LimbGarmentKey.Rest && !TakeWearTurn()))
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
	const FMwhStepCost Cost(TEXT("limb_garment"));
	const double Start = FPlatformTime::Seconds();
	TArray<FVector3f> Garment;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (IsLayerShown(L))
		{
			Garment.Append(L.OutfitLod0);
		}
	}
	FGarmentStandoff Standoff(Garment);
	TArray<float> Trunk, Limb;
	Trunk.SetNumZeroed(Rest->ProxyPositions.Num());
	Limb.SetNumZeroed(Rest->LimbPositions.Num());
	int32 TrunkCovered = 0, LimbCovered = 0;
	for (int32 Point = 0; Point < Trunk.Num(); ++Point)
	{
		Trunk[Point] = Standoff.At(Rest->ProxyPositions[Point], Rest->ProxyNormals[Point]);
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
				Limb[Point] = Out.IsNearlyZero() ? 0.f : Standoff.At(X, Out);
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

TArray<float> AMwhLiveFace::UpdateGarmentGrowth(TConstArrayView<FMwhSecSkinPoint> SkinPoints, TConstArrayView<int32> Chosen)
{
	// Until hair meets simulated cloth (the lab's 6.6): where the worn garment covers a collider the hair meets, the collider
	// is grown by how far the garment, as fitted, stands off it, so the hair lies on a skinned collar and shoulders instead
	// of the skin under them. A collider is covered when the garment's vertices lie about it, beside its axis.
	GarmentGrowth.Reset();
	TArray<float> SkinGrowth;
	TArray<FVector3f> Garment;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (IsLayerUnderHair(L))
		{
			Garment.Append(L.OutfitLod0);
		}
	}
	const bool bWorn = !Garment.IsEmpty();
	if (!bWorn || !Secondary || !Secondary->IsActive() || !BodyComponent->GetSkinnedAsset() || CVarGarmentGrowth.GetValueOnGameThread() == 0)
	{
		return SkinGrowth;
	}
	const FHairColliderNames Colliders{};
	FGarmentStandoff Standoff(Garment);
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
		constexpr float Farthest = 4.f;
		TArray<float> Off;
		Standoff.Cells.ForEachAbout(FBox3f(FVector3f::Min(A, B), FVector3f::Max(A, B)).ExpandBy(FMath::Max(Capsule.RadiusA, Capsule.RadiusB) + Farthest), [&](int32, const FVector3f& P)
		{
			const float T = Length2 > 1.e-6f ? FVector3f::DotProduct(P - A, Axis) / Length2 : 0.f;
			const float D = FVector3f::Dist(P, A + Axis * T) - FMath::Lerp(Capsule.RadiusA, Capsule.RadiusB, T);
			if (T >= 0.f && T <= 1.f && D > -1.f && D < Farthest)
			{
				Off.Add(D);
			}
		});
		// (a garment that covers a collider has hundreds of vertices about it; a hem that passes it, a few)
		if (Off.Num() >= 40)
		{
			Off.Sort();
			GarmentGrowth.Add(Capsule.Name, FMath::Clamp(Off[Off.Num() / 2], 0.f, 3.f));
		}
	}
	// the same for the skin's points the hair meets as spheres: how far the garment stands off the skin about each (the median over its vertices within 4 cm, along the
	// skin's normal; a point it does not cover has none)
	SkinGrowth.Reserve(Chosen.Num());
	for (const int32 Index : Chosen)
	{
		SkinGrowth.Add(Standoff.At(SkinPoints[Index].Position, SkinPoints[Index].Normal));
	}
	return SkinGrowth;
}

void AMwhLiveFace::ChooseHairCollar(TConstArrayView<FMwhHairSimBoneCapsule> Capsules)
{
	// (the hood of a garment that a body slider hides until its fit to the new body is in: its large spheres stay as they were, moved with the neck. The old fit's shape round the new neck: the
	// shoulders of a shirt fitted to a taller body stood round the nape like a hood, and the hair went out over them)
	TArray<FHairCollarPlace> Held = HairCollar.FilterByPredicate([this](const FHairCollarPlace& Place)
		{
			return Place.Mode == 3 && Place.Layer != INDEX_NONE && OutfitLayers[Place.Layer].bOutfitHeldForDrag && OutfitLayers[Place.Layer].ShownOutfit && !bOutfitHidden
				&& !IsLayerUnderHair(OutfitLayers[Place.Layer]);
		});
	HairCollar.Reset();
	const int32 Neck = BodyComponent->GetSkinnedAsset() ? BodyComponent->GetBoneIndex(TEXT("neck_01")) : INDEX_NONE;
	const int32 Upper = Neck != INDEX_NONE ? BodyComponent->GetBoneIndex(TEXT("neck_02")) : INDEX_NONE;
	if (Upper == INDEX_NONE || CVarGarmentGrowth.GetValueOnGameThread() == 0)
	{
		return;
	}
	const FVector3f Base = RefMatrix(*BodyComponent, Neck).GetOrigin();
	for (FHairCollarPlace& Place : Held)
	{
		Place.At += Base - HairCollarBase;
	}
	HairCollarBase = Base;
	const FVector3f Axis = (RefMatrix(*BodyComponent, Upper).GetOrigin() - Base).GetSafeNormal();
	const FVector3f Side = FVector3f::CrossProduct(Axis, FMath::Abs(Axis.X) < 0.9f ? FVector3f::XAxisVector : FVector3f::YAxisVector).GetSafeNormal();
	const FVector3f Fore = FVector3f::CrossProduct(Axis, Side);
	// (the character faces +Y)
	const FVector3f Back = (Axis * Axis.Y - FVector3f::YAxisVector).GetSafeNormal();
	// every shown garment's vertices about the neck whose side faces outward or up: their height along the neck's axis, their distance from it and their direction about it
	struct FOuter
	{
		FVector3f At, Normal;
		float Height, Out;
		int32 Way, Layer, Vertex;
	};
	constexpr int32 NumWays = 36, NumHeights = int32(HairCollarHoodBelow + HairCollarAbove) + 1;
	TArray<FOuter> Outer;
	float Farthest[NumWays][NumHeights] = {};
	float Top[NumWays];
	for (float& T : Top)
	{
		T = -BIG_NUMBER;
	}
	for (int32 LayerIndex = 0; LayerIndex < int32(UE_ARRAY_COUNT(OutfitLayers)); ++LayerIndex)
	{
		const FMwhOutfitLayer& L = OutfitLayers[LayerIndex];
		const int32 Num = L.OutfitLod0.Num();
		// (of the garment on screen, as OutfitLod0 is: OutfitMesh and OutfitTopology are the next one's already while that waits for its fit or its textures)
		TSharedPtr<const MwhOutfitFit::FTopology> Topology;
		if (IsLayerUnderHair(L))
		{
			Topology = OutfitTopologyCache.FindRef(L.OutfitComponent->GetSkeletalMeshAsset());
		}
		if (!Topology.IsValid() || L.OutfitWeightsLod0.Num() != Num || Topology->Lods.IsEmpty() || Topology->Lods[0].NumVertices != Num)
		{
			continue;
		}
		TArray<FVector3f> Normals;
		Normals.SetNumZeroed(Num);
		TArray<uint8> Near;
		Near.SetNumZeroed(Num);
		for (int32 Vertex = 0; Vertex < Num; ++Vertex)
		{
			Near[Vertex] = FVector3f::DistSquared(L.OutfitLod0[Vertex], Base) < FMath::Square(HairCollarHoodReach) ? 1 : 0;
		}
		const TArray<int32>& Triangles = Topology->Lods[0].Triangles;
		for (int32 Corner = 0; Corner + 2 < Triangles.Num(); Corner += 3)
		{
			const int32 A = Triangles[Corner], B = Triangles[Corner + 1], C = Triangles[Corner + 2];
			if (A < Num && B < Num && C < Num && (Near[A] | Near[B] | Near[C]) != 0)
			{
				// (Unreal's front faces wind clockwise seen from the front)
				const FVector3f N = FVector3f::CrossProduct(L.OutfitLod0[C] - L.OutfitLod0[A], L.OutfitLod0[B] - L.OutfitLod0[A]);
				Normals[A] += N;
				Normals[B] += N;
				Normals[C] += N;
			}
		}
		for (int32 Vertex = 0; Vertex < Num; ++Vertex)
		{
			const FVector3f From = L.OutfitLod0[Vertex] - Base;
			const float Height = FVector3f::DotProduct(From, Axis);
			if (Near[Vertex] == 0 || Height < -HairCollarHoodBelow || Height > HairCollarAbove)
			{
				continue;
			}
			const FVector3f Across = From - Axis * Height, Normal = Normals[Vertex].GetSafeNormal(), Radial = Across.GetSafeNormal();
			if (FVector3f::DotProduct(Normal, Radial) < 0.2f && FVector3f::DotProduct(Normal, Axis) < 0.5f)
			{
				continue;
			}
			const float Turn = FMath::Atan2(FVector3f::DotProduct(Across, Side), FVector3f::DotProduct(Across, Fore));
			const int32 Way = FMath::Clamp(int32((Turn / UE_TWO_PI + 0.5f) * NumWays), 0, NumWays - 1);
			const FOuter& Item = Outer.Add_GetRef({ L.OutfitLod0[Vertex], Normal, Height, Across.Size(), Way, LayerIndex, Vertex });
			float& Most = Farthest[Way][FMath::Clamp(int32(Height + HairCollarHoodBelow), 0, NumHeights - 1)];
			Most = FMath::Max(Most, Item.Out);
			Top[Way] = FMath::Max(Top[Way], Height);
		}
	}
	const FReferenceSkeleton& Skeleton = BodyComponent->GetSkinnedAsset()->GetRefSkeleton();
	const float Margin = CVarHairSkinMargin.GetValueOnGameThread();
	int32 PlacesOf[UE_ARRAY_COUNT(OutfitLayers)] = {}, HoodOf[UE_ARRAY_COUNT(OutfitLayers)] = {};
	TArray<int32> LayerOf;
	// a place on a garment goes with its vertex: by the vertex's strongest bones that the body has too
	auto GoesWith = [this, &Skeleton](const FOuter& Item, FHairCollarPlace& Place)
	{
		const FMwhOutfitLayer& L = OutfitLayers[Item.Layer];
		const FSkelMeshSkinWeightInfo& Weights = L.OutfitWeightsLod0[Item.Vertex];
		const FReferenceSkeleton& OutfitSkeleton = L.OutfitComponent->GetSkeletalMeshAsset()->GetRefSkeleton();
		int32 Kept = 0;
		float Sum = 0.f;
		bool bUsed[MAX_TOTAL_INFLUENCES] = {};
		for (; Kept < int32(UE_ARRAY_COUNT(Place.Bones)); ++Kept)
		{
			int32 Best = INDEX_NONE;
			for (int32 Influence = 0; Influence < MAX_TOTAL_INFLUENCES; ++Influence)
			{
				if (!bUsed[Influence] && Weights.Weights[Influence] > 0 && (Best == INDEX_NONE || Weights.Weights[Influence] > Weights.Weights[Best])
					&& OutfitSkeleton.IsValidIndex(Weights.Bones[Influence]) && Skeleton.FindBoneIndex(OutfitSkeleton.GetBoneName(Weights.Bones[Influence])) != INDEX_NONE)
				{
					Best = Influence;
				}
			}
			if (Best == INDEX_NONE)
			{
				break;
			}
			bUsed[Best] = true;
			Place.Bones[Kept] = Skeleton.FindBoneIndex(OutfitSkeleton.GetBoneName(Weights.Bones[Best]));
			Place.Weights[Kept] = float(Weights.Weights[Best]);
			Sum += Place.Weights[Kept];
		}
		for (float& Weight : Place.Weights)
		{
			Weight /= FMath::Max(Sum, 1.f);
		}
		return Kept > 0;
	};
	TArray<const FOuter*> Outermost, Hood;
	for (const FOuter& Item : Outer)
	{
		// (the outermost layer only)
		if (Item.Out < Farthest[Item.Way][FMath::Clamp(int32(Item.Height + HairCollarHoodBelow), 0, NumHeights - 1)] - 0.6f)
		{
			continue;
		}
		// how far the cloth stands off what holds the hair under it: the trunk's skin spheres (whose surface is Margin out of the cloth where they know it) or the neck
		float Off = Item.Height > -2.f ? FMath::Max(Item.Out - HairCollarNeckRadius, 0.f) : BIG_NUMBER;
		bool bTaken = false;
		for (const FMwhHairSimBoneCapsule& Capsule : Capsules)
		{
			if (Capsule.bSkinned)
			{
				const float Over = FVector3f::Dist(Capsule.B, Item.At) - Capsule.Radius;
				Off = FMath::Min(Off, FMath::Max(Over, 0.f));
				bTaken = bTaken || -Over > FMath::Min(HairCollarHeld, Margin);
			}
		}
		Outermost.Add(&Item);
		if (Off >= HairCollarHoodOff && Off < BIG_NUMBER && FVector3f::DotProduct(Item.At - Base, Back) > 0.f)
		{
			Hood.Add(&Item);
		}
		const float Radius = Off < 2.f ? HairCollarRadius : FMath::Min(Off + 2.f, HairCollarHoodRadius);
		bTaken = bTaken || Item.Height > Top[Item.Way] - HairCollarEdge * Radius;
		// (a place that has a sphere at 2 only takes no room from one that has it at 1)
		const int32 Mode = Item.Height < -HairCollarBelow || FVector3f::DistSquared(Item.At, Base) > FMath::Square(HairCollarReach) ? 2 : 1;
		for (int32 Index = 0; Index < HairCollar.Num() && !bTaken; ++Index)
		{
			bTaken = HairCollar[Index].Mode <= Mode && FVector3f::DistSquared(HairCollar[Index].At, Item.At) < FMath::Square(HairCollarSpacing * Radius);
		}
		if (bTaken)
		{
			continue;
		}
		FHairCollarPlace Place;
		Place.At = Item.At;
		Place.Normal = Item.Normal;
		Place.Radius = Radius;
		Place.Mode = Mode;
		if (GoesWith(Item, Place))
		{
			HairCollar.Add(Place);
			LayerOf.Add(Item.Layer);
			PlacesOf[Item.Layer] += Place.Mode == 1 ? 1 : 0;
			HoodOf[Item.Layer] += Place.Mode == 1 && Off >= HairCollarHoodOff ? 1 : 0;
		}
	}
	// (a garment with over a fifth of these places on cloth 3 cm and more off what is under it has none at 1. The Hoodie is not one of them: 58 of its 160 places have a sphere at 1)
	for (int32 Index = 0; Index < HairCollar.Num(); ++Index)
	{
		HairCollar[Index].Mode = HoodOf[LayerOf[Index]] * 5 > PlacesOf[LayerOf[Index]] ? 2 : HairCollar[Index].Mode;
	}
	// A hood's room filled (mode 3). Small spheres under a hood's cloth leave the hair that falls into the hood between them and the neck, or push it aside: it came out through the
	// cloth in locks. These touch the cloth at their place and reach into the neck and the back, so that every way out of them is the way out over the hood
	const int32 Small = HairCollar.Num();
	for (int32 At = 0; Hood.Num() >= HairHoodLeast && At < Hood.Num(); ++At)
	{
		const FOuter& Item = *Hood[At];
		bool bNear = false;
		for (int32 Index = Small; Index < HairCollar.Num() && !bNear; ++Index)
		{
			bNear = FVector3f::DistSquared(HairCollar[Index].At, Item.At) < FMath::Square(HairHoodSpacing);
		}
		if (bNear)
		{
			continue;
		}
		const FVector3f Deep = Base + Axis * FMath::Min(Item.Height, Top[Item.Way] - HairHoodUnderRim) + Back * HairHoodBehind;
		FVector3f Middle = Deep;
		float Radius = 0.f;
		for (int32 Step = 0; Step < 6; ++Step)
		{
			// (as deep as it may lie without standing out of the garment beside its place)
			Middle = FMath::Lerp(Deep, Item.At, 0.1f * float(Step));
			Radius = FVector3f::Dist(Item.At, Middle);
			const float Clear = FMath::Square(FMath::Max(Radius - HairHoodOut, 0.f));
			if (!Outermost.ContainsByPredicate([&Middle, Clear](const FOuter* Other) { return FVector3f::DistSquared(Other->At, Middle) < Clear; }))
			{
				break;
			}
		}
		FHairCollarPlace Place;
		Place.At = Item.At;
		Place.Normal = (Item.At - Middle).GetSafeNormal();
		Place.Radius = Radius + Margin;
		Place.Mode = 3;
		Place.Layer = Item.Layer;
		if (Radius > HairCollarRadius && GoesWith(Item, Place))
		{
			HairCollar.Add(Place);
		}
	}
	HairCollar.Append(Held);
	for (int32 Index = 0; Index < Small; ++Index)
	{
		// (a small one at cloth that these hold the hair off would only push it aside)
		for (int32 Large = Small; Large < HairCollar.Num() && !HairCollar[Index].bFilled; ++Large)
		{
			const FHairCollarPlace& By = HairCollar[Large];
			HairCollar[Index].bFilled = FVector3f::DistSquared(HairCollar[Index].At, By.At - By.Normal * (By.Radius - Margin)) < FMath::Square(By.Radius + 0.5f);
		}
	}
}

void AMwhLiveFace::ProbeHairCollar(TConstArrayView<FVector3f> Points, TArray<float>& OutDepth) const
{
	OutDepth.Init(0.f, Points.Num());
	if (HairCollar.IsEmpty())
	{
		return;
	}
	const TArray<FTransform>& Pose = BodyComponent->GetComponentSpaceTransforms();
	TArray<FVector3f> At, Normal;
	for (const FHairCollarPlace& Place : HairCollar)
	{
		if (Place.Mode == 3)
		{
			// (its way out is not the cloth's: the small places are there with every switch)
			continue;
		}
		FVector3f P = FVector3f::ZeroVector, N = FVector3f::ZeroVector;
		for (int32 Influence = 0; Influence < int32(UE_ARRAY_COUNT(Place.Bones)); ++Influence)
		{
			if (Pose.IsValidIndex(Place.Bones[Influence]))
			{
				const FMatrix44f Skin = RefMatrix(*BodyComponent, Place.Bones[Influence]).Inverse() * FMatrix44f(Pose[Place.Bones[Influence]].ToMatrixWithScale());
				P += FVector3f(Skin.TransformPosition(Place.At)) * Place.Weights[Influence];
				N += FVector3f(Skin.TransformVector(Place.Normal)) * Place.Weights[Influence];
			}
		}
		At.Add(P);
		Normal.Add(N.GetSafeNormal());
	}
	if (At.IsEmpty())
	{
		return;
	}
	const FBox3f Box = FBox3f(At).ExpandBy(3.f);
	for (int32 Index = 0; Index < Points.Num(); ++Index)
	{
		if (!Box.IsInside(Points[Index]))
		{
			continue;
		}
		int32 Nearest = 0;
		for (int32 Place = 1; Place < At.Num(); ++Place)
		{
			Nearest = FVector3f::DistSquared(At[Place], Points[Index]) < FVector3f::DistSquared(At[Nearest], Points[Index]) ? Place : Nearest;
		}
		// (over the place, not beside the garment's edge)
		const FVector3f From = Points[Index] - At[Nearest];
		const float Over = FVector3f::DotProduct(From, Normal[Nearest]);
		if (Over < 0.f && From.SizeSquared() - Over * Over < FMath::Square(1.5f))
		{
			OutDepth[Index] = -Over;
		}
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// The garment's cloth

void AMwhLiveFace::ShapeClothLimits(const UMwhOutfit* Outfit, TConstArrayView<float> Built, FClothPhysicalMeshData& Physical, TConstArrayView<float> ArmShare, TConstArrayView<uint8> UnderString)
{
	// The limits a garment's cloth is built with come from the gap to the body it was made for (2 to 6 cm of freedom on the trunk):
	// every particle is free within them and nothing brings it back, so in a run the cloth gathers into folds under the breasts and at
	// the hem. Held closer to its skinned pose (smaller limits, smallest at the garment's lowest edge, and a drive towards the
	// pose) it follows the body and still moves. The built limits are kept, so a garment fitted again is shaped from them, not
	// from the last shape.
	const bool bShape = CVarClothShape.GetValueOnAnyThread() != 0;
	// (a legacy bottom keeps cycle 5's shaping)
	const bool bBottom = Outfit && Outfit->LegacySlot == TEXT("Bottom");
	if (FPointWeightMap* Limits = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance))
	{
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
			const float Scale = bBottom ? CVarClothBottomScale.GetValueOnAnyThread() : CVarClothMaxDistanceScale.GetValueOnAnyThread();
			const float Cap = bBottom ? CVarClothBottomCap.GetValueOnAnyThread() : CVarClothMaxDistanceCap.GetValueOnAnyThread();
			const float HemSwing = CVarClothHemSwing.GetValueOnAnyThread();
			const float HemCap = FMath::Min(bBottom ? CVarClothBottomHemCap.GetValueOnAnyThread() : CVarClothHemCap.GetValueOnAnyThread(), Cap);
			// (a particle the build holds, with a millimetre of freedom, stays held: the engine draws a render vertex from particles with 0.1 cm or more)
			constexpr float Held = 0.12f;
			for (int32 Particle = 0; Particle < Built.Num() && Physical.Vertices.IsValidIndex(Particle); ++Particle)
			{
				const float Above = Physical.Vertices[Particle].Z - Lowest;
				const float Free = Smooth(Above / ClothHemBand);
				float Limit = Built[Particle] <= Held ? Built[Particle] : FMath::Max(Held, FMath::Min(Built[Particle] * Scale, FMath::Lerp(HemCap, Cap, Free)));
				if (!bBottom && Built[Particle] > Held)
				{
					// (a top's skirt: what hangs free there swings as far as mwh.Cloth.HemSwing at the hem, whatever the gap it was cut with: outward nothing is in its way, and
					// inward the backstop is the skin's or the waistband's own place)
					Limit = FMath::Max(Limit, HemSwing * (1.f - Smooth(Above / ClothSwingBand)));
					// (a sleeve's upper part stays skinned: its render vertices, drawn from the coarser simulation mesh, opened as small holes round the armpit)
					if (ArmShare.IsValidIndex(Particle) && ArmShare[Particle] > 0.15f)
					{
						Limit = ClothStill;
					}
				}
				if (UnderString.IsValidIndex(Particle) && UnderString[Particle])
				{
					// (the cloth a drawstring lies on: free, it drapes from the bust to the collar over the string)
					Limit = FMath::Min(Limit, FMath::Max(Held, ClothUnderStringLimit));
				}
				Limits->Values[Particle] = Limit;
			}
			// (no limit more than ClothLimitSlope per cm above a neighbour's: a free particle next to a held one tore the render mesh drawn from them, the hem in shreds)
			for (int32 Pass = 0; Pass < 12; ++Pass)
			{
				bool bChanged = false;
				for (int32 At = 0; At + 2 < Physical.Indices.Num(); At += 3)
				{
					for (int32 E = 0; E < 3; ++E)
					{
						const int32 A = Physical.Indices[At + E], B = Physical.Indices[At + (E + 1) % 3];
						if (!Limits->Values.IsValidIndex(A) || !Limits->Values.IsValidIndex(B))
						{
							continue;
						}
						const float Step = ClothLimitSlope * FVector3f::Dist(Physical.Vertices[A], Physical.Vertices[B]);
						float& LA = Limits->Values[A];
						float& LB = Limits->Values[B];
						if (LA > LB + Step) { LA = LB + Step; bChanged = true; }
						if (LB > LA + Step) { LB = LA + Step; bChanged = true; }
					}
				}
				if (!bChanged)
				{
					break;
				}
			}
		}
	}
}

void AMwhLiveFace::SetClothConfigs(const UMwhOutfit* Outfit, UClothingAssetCommon& Asset)
{
	const bool bShape = CVarClothShape.GetValueOnGameThread() != 0;
	const bool bBottom = Outfit && Outfit->LegacySlot == TEXT("Bottom");
	for (const TPair<FName, TObjectPtr<UClothConfigBase>>& Config : Asset.ClothConfigs)
	{
		if (Config.Value && Config.Value->GetClass()->GetName() == TEXT("ChaosClothConfig"))
		{
			SetConfigLow(Config.Value, TEXT("AnimDriveStiffness"), bShape ? (bBottom ? CVarClothBottomAnimDrive.GetValueOnGameThread() : CVarClothAnimDrive.GetValueOnGameThread()) : 0.f);
			SetConfigLow(Config.Value, TEXT("AnimDriveDamping"), bShape ? ClothAnimDamping : 0.f);
			SetConfigFloat(Config.Value, TEXT("DampingCoefficient"), bShape ? ClothDamping : 0.01f);
		}
	}
}

TArray<FVector3f> AMwhLiveFace::OtherLayersVertices(bool bOver, bool bSwinging) const
{
	TArray<FVector3f> Out;
	bool bOverBottom = false;
	for (int32 Layer = 0; Layer < MwhWardrobe::NumOutfitLayers; ++Layer)
	{
		const FMwhOutfitLayer& L = OutfitLayers[Layer];
		if ((bOver ? MwhWardrobe::LiesOver(Layer, OL->Index) : MwhWardrobe::LiesOver(OL->Index, Layer)) && L.WornOutfit && MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, Layer))
		{
			if (bOver)
			{
				AppendLayerVertices(L, bSwinging, Out);
			}
			else
			{
				// (trousers under a dress as they are fitted on their own: pressed in under it, MwhOutfitFit::PressUnder, they would let its cloth lie that much closer)
				Out.Append(L.OutfitPressedCm > 0.f && Layer == MwhWardrobe::LayerBottom && OL->Index == MwhWardrobe::LayerTop && L.OutfitOwnLod0.Num() == L.OutfitLod0.Num() ? L.OutfitOwnLod0 : L.OutfitLod0);
				bOverBottom |= Layer == MwhWardrobe::LayerBottom && !L.OutfitLod0.IsEmpty();
			}
		}
	}
	// (nothing under a top that ends on the seat: the bare hips, thicker by what trousers would add: mwh.Cloth.BareHipsMm. Trousers that are picked and not there yet are nothing: they may never come,
	// clicked off again or not to be had, and then nobody would make this cloth anew; when they come it is)
	const float BareCm = 0.1f * CVarClothBareHips.GetValueOnGameThread();
	if (!bOver && BareCm > 0.f && OL->Index == MwhWardrobe::LayerTop && BodyComponent && DrapeSetting(OL->WornOutfit, TEXT("LegBackstop"), 0.f) > 0.f && !bOverBottom)
	{
		for (const TCHAR* Name : { TEXT("thigh_l"), TEXT("thigh_r") })
		{
			const int32 Bone = BodyComponent->GetBoneIndex(FName(Name));
			const FVector3f Hip = Bone != INDEX_NONE ? RefMatrix(*BodyComponent, Bone).GetOrigin() : FVector3f::ZeroVector;
			// (this side's, from a hand's length under the joint to the hip bone, where it fades out; the hands are far out in the pose the body is built in)
			constexpr float Under = 26.f, Above = 10.f, Fade = 6.f, Reach = 30.f, HeavyCm = 11.5f;
			const int32 First = Out.Num();
			float Wide = 0.f;
			for (const FVector3f& P : BodyLod0)
			{
				const FVector2f Off(P.X - Hip.X, P.Y - Hip.Y);
				if (P.X * Hip.X > 0.f && P.Z > Hip.Z - Under && P.Z < Hip.Z + Above && Off.SizeSquared() < FMath::Square(Reach))
				{
					Out.Add(P);
					Wide = FMath::Abs(P.Z - Hip.Z) < 3.f ? FMath::Max(Wide, FMath::Abs(P.X) - FMath::Abs(Hip.X)) : Wide;
				}
			}
			// (the wider the hip, the further its side comes out of what was fitted at rest)
			const float RoomCm = BareCm * FMath::Clamp(Wide / HeavyCm, 0.5f, 1.4f);
			for (int32 Index = First; Index < Out.Num(); ++Index)
			{
				FVector3f& P = Out[Index];
				const FVector2f Way = FVector2f(P.X - Hip.X, P.Y - Hip.Y).GetSafeNormal() * (RoomCm * FMath::Min((Hip.Z + Above - P.Z) / Fade, 1.f));
				P += FVector3f(Way.X, Way.Y, 0.f);
			}
			UE_LOGF(LogMwhSecondaryLive, Verbose, "UE_RUN MWH_BARE_HIPS %ls wide_cm=%.1f room_cm=%.2f vertices=%d", Name, Wide, RoomCm, Out.Num() - First);
		}
	}
	return Out;
}

void AMwhLiveFace::AppendLayerVertices(const FMwhOutfitLayer& L, bool bSwinging, TArray<FVector3f>& Out) const
{
	// (only a garment of the outer layer is taken apart: a dress over trousers covers them as it did)
	// (OutfitLod0 is the garment on screen: its cloth, not that of the coat or the size that replaces it, which is in OutfitMesh already and not fitted yet)
	USkeletalMesh* Shown = L.OutfitComponent ? L.OutfitComponent->GetSkeletalMeshAsset() : nullptr;
	const bool bApart = L.Index == MwhWardrobe::LayerOuter && L.ShownOutfit && L.ShownOutfit->bDrapes && Shown && CVarOutfitCoatOpen.GetValueOnGameThread() != 0;
	if (!bApart)
	{
		if (!bSwinging)
		{
			Out.Append(ShapeOver(L));
		}
		return;
	}
	if (L.OutfitSwingsSerial != L.OutfitLod0Serial || L.OutfitSwings.Num() != L.OutfitLod0.Num())
	{
		// a vertex swings with the simulation's point next to it, if that one may
		L.OutfitSwingsSerial = L.OutfitLod0Serial;
		L.OutfitSwings.Init(0, L.OutfitLod0.Num());
		constexpr float Cell = 5.f, FreeCm = 1.f;
		auto CellOf = [](const FVector3f& P) { return FIntVector(FMath::FloorToInt32(P.X / Cell), FMath::FloorToInt32(P.Y / Cell), FMath::FloorToInt32(P.Z / Cell)); };
		TArray<FVector3f> Points;
		TArray<float> Free;
		for (const TObjectPtr<UClothingAssetBase>& Base : Shown->GetMeshClothingAssets())
		{
			const UClothingAssetCommon* Asset = Cast<UClothingAssetCommon>(Base.Get());
			if (!Asset || Asset->LodData.IsEmpty())
			{
				continue;
			}
			const FClothPhysicalMeshData& Physical = Asset->LodData[0].PhysicalMeshData;
			const TArray<float>* Built = ClothMaxDistanceCache.Find(const_cast<UClothingAssetCommon*>(Asset));
			const FPointWeightMap* Limits = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance);
			const TArray<float>* Values = Built && Built->Num() == Physical.Vertices.Num() ? Built : Limits ? &Limits->Values : nullptr;
			if (Values && Values->Num() == Physical.Vertices.Num())
			{
				Points.Append(Physical.Vertices);
				Free.Append(*Values);
			}
		}
		TMap<FIntVector, TArray<int32>> Grid;
		for (int32 P = 0; P < Points.Num(); ++P)
		{
			Grid.FindOrAdd(CellOf(Points[P])).Add(P);
		}
		for (int32 V = 0; V < L.OutfitLod0.Num(); ++V)
		{
			const FIntVector C = CellOf(L.OutfitLod0[V]);
			float Best = FMath::Square(2.f * Cell);
			int32 Near = INDEX_NONE;
			for (int32 Step = 0; Step < 27; ++Step)
			{
				if (const TArray<int32>* In = Grid.Find(C + FIntVector(Step % 3 - 1, (Step / 3) % 3 - 1, Step / 9 - 1)))
				{
					for (const int32 P : *In)
					{
						const float D = FVector3f::DistSquared(Points[P], L.OutfitLod0[V]);
						if (D < Best)
						{
							Best = D;
							Near = P;
						}
					}
				}
			}
			L.OutfitSwings[V] = Near != INDEX_NONE && Free[Near] > FreeCm ? 1 : 0;
		}
	}
	for (int32 V = 0; V < L.OutfitLod0.Num(); ++V)
	{
		if ((L.OutfitSwings[V] != 0) == bSwinging)
		{
			Out.Add(L.OutfitLod0[V]);
		}
	}
}

void AMwhLiveFace::ShapeDrapedLimits(const UMwhOutfit* Outfit, TConstArrayView<float> Built, TConstArrayView<FVector3f> Over, int32 NumHeld, FClothPhysicalMeshData& Physical)
{
	FPointWeightMap* Limits = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance);
	if (!Limits)
	{
		return;
	}
	// Under a top the cloth is held: free, a skirt swung out through a T-shirt's hem. From that hem down it is let go, as the skirt is from its hips.
	// Under a coat that swings itself it is not held but kept short: free, it came through the coat; held, it did not move with the legs
	constexpr float Cell = 5.f;
	TMap<FIntPoint, TArray<int32>> Grid;
	auto CellOf = [](const FVector3f& P) { return FIntPoint(FMath::FloorToInt32(P.X / Cell), FMath::FloorToInt32(P.Y / Cell)); };
	for (int32 V = 0; V < Over.Num(); ++V)
	{
		Grid.FindOrAdd(CellOf(Over[V])).Add(V);
	}
	// (a garment's own settings, cut for its cloth: a pleated strip is not a flared one)
	auto Setting = [Outfit](const TCHAR* Name, float Shared) { return DrapeSetting(Outfit, Name, Shared); };
	const float Swing = FMath::Max(Setting(TEXT("Swing"), CVarDrapeSwing.GetValueOnAnyThread()), 0.f);
	// (from how far under that hem it is let go, cm, and how much further it may move with each cm down: in the Run a T-shirt's hem comes down over what is let go right under it)
	const float BelowHemCm = Setting(TEXT("HoldBelow"), 1.5f), PerCm = FMath::Max(Setting(TEXT("HoldSlope"), 0.9f), 0.f);
	// (how far this garment's cloth may leave its place under a coat or a cape: its own "UnderCoatCm", else the shared variable. A wide top is held closer than a skirt)
	const float UnderCoatCm = FMath::Max(Setting(TEXT("UnderCoatCm"), CVarDrapeUnderCoat.GetValueOnAnyThread()), 0.f);
	for (int32 Particle = 0; Particle < Built.Num() && Physical.Vertices.IsValidIndex(Particle); ++Particle)
	{
		const FVector3f P = Physical.Vertices[Particle];
		float HemZ = TNumericLimits<float>::Max();
		bool bUnderCoat = false;
		const FIntPoint C = CellOf(P);
		for (int32 Dy = -1; Dy <= 1; ++Dy)
		{
			for (int32 Dx = -1; Dx <= 1; ++Dx)
			{
				if (const TArray<int32>* In = Grid.Find(C + FIntPoint(Dx, Dy)))
				{
					for (const int32 V : *In)
					{
						if (FVector2f(Over[V] - P).SizeSquared() < Cell * Cell)
						{
							bUnderCoat |= V >= NumHeld;
							HemZ = V < NumHeld ? FMath::Min(HemZ, Over[V].Z) : HemZ;
						}
					}
				}
			}
		}
		float Limit = Built[Particle] * Swing;
		if (HemZ < TNumericLimits<float>::Max())
		{
			Limit = FMath::Min(Limit, FMath::Max(0.f, (HemZ - BelowHemCm - P.Z) * PerCm));
		}
		Limits->Values[Particle] = bUnderCoat ? FMath::Min(Limit, UnderCoatCm) : Limit;
	}
}

void AMwhLiveFace::SetDrapedConfigs(const UMwhOutfit* Outfit, UClothingAssetCommon& Asset)
{
	auto Setting = [Outfit](const TCHAR* Name, float Shared) { return DrapeSetting(Outfit, Name, Shared); };
	for (const TPair<FName, TObjectPtr<UClothConfigBase>>& Config : Asset.ClothConfigs)
	{
		const FString Class = Config.Value ? Config.Value->GetClass()->GetName() : FString();
		if (Class == TEXT("ChaosClothConfig"))
		{
			SetConfigLow(Config.Value, TEXT("AnimDriveStiffness"), Setting(TEXT("AnimDrive"), CVarDrapeDrive.GetValueOnGameThread()));
			SetConfigLow(Config.Value, TEXT("AnimDriveDamping"), 0.f);
			SetConfigLow(Config.Value, TEXT("BendingStiffnessWeighted"), Setting(TEXT("Bending"), CVarDrapeBending.GetValueOnGameThread()));
			SetConfigFloat(Config.Value, TEXT("DampingCoefficient"), Setting(TEXT("Damping"), CVarDrapeDamping.GetValueOnGameThread()));
			SetConfigFloat(Config.Value, TEXT("GravityScale"), FMath::Clamp(Setting(TEXT("Gravity"), CVarDrapeGravity.GetValueOnGameThread()), 0.f, 4.f));
			const float Bounce = FMath::Clamp(Setting(TEXT("Bounce"), CVarDrapeBounce.GetValueOnGameThread()), 0.f, 1.f);
			SetConfigLinearVelocityScale(Config.Value, FVector(0.75, 0.75, Bounce), /*bComponentSpace*/ Bounce != 0.75f);
			SetConfigLow(Config.Value, TEXT("EdgeStiffnessWeighted"), Setting(TEXT("Stretch"), CVarDrapeStretch.GetValueOnGameThread()));
			SetConfigFloat(Config.Value, TEXT("CollisionThickness"), FMath::Max(Setting(TEXT("Thickness"), CVarDrapeThickness.GetValueOnGameThread()), 0.f));
			SetConfigBool(Config.Value, TEXT("bUseBendingElements"), Setting(TEXT("BendByAngle"), CVarDrapeBendByAngle.GetValueOnGameThread() != 0 ? 1.f : 0.f) > 0.5f);
		}
		else if (Class == TEXT("ChaosClothSharedSimConfig"))
		{
			SetConfigInt(Config.Value, TEXT("IterationCount"), FMath::Clamp(FMath::RoundToInt32(Setting(TEXT("Iterations"), float(CVarDrapeIterations.GetValueOnGameThread()))), 1, 10));
			SetConfigInt(Config.Value, TEXT("SubdivisionCount"), FMath::Clamp(FMath::RoundToInt32(Setting(TEXT("Steps"), float(CVarDrapeSteps.GetValueOnGameThread()))), 1, 4));
		}
	}
}

/**
 * A fitted garment's cloth on its way to its clothing assets (cycle 8, mwh.Outfit.Quick): ordered on the game thread with all it reads that may change meanwhile, made by a task (MakeOutfitCloth: the
 * assets' simulation meshes as they are to be, and what the garment component is to be told), put on the garment in the frame that shows the fit (ApplyOutfitCloth). The mesh, the outfit and the body stay
 * while it is made (FMwhOutfitLayer::ClothMesh and ClothOutfit, AMwhLiveFace::WaitForOutfitCloth)
 */
struct FMwhClothOrder
{
	TSharedPtr<FMwhOutfitClothFit> Fit;
	USkeletalMesh* Mesh = nullptr;
	const UMwhOutfit* Outfit = nullptr;
	const UMwhSecondaryComponent* Secondary = nullptr;
	int32 Layer = 0;
	/** The layers beside it and the body it was ordered for (AMwhLiveFace::OutfitClothKey) */
	uint32 Key = 0;
	int32 OutfitBones = 0;
	TArray<int32> OutfitBoneOf;
	TArray<bool> ArmBone, LegBone, ForeBone;
	float KneeEven = 0.f;
	FVector3f KneeAt[2] = { FVector3f::ZeroVector, FVector3f::ZeroVector };
	bool bGarment = false;
	bool bSleeves = false;
	/** Per item of Fit: the limits its cloth was built with */
	TArray<TArray<float>> Built;
	/** What is worn over a hanging garment (the first NumHeld: what does not swing) */
	TArray<FVector3f> Over;
	int32 NumHeld = 0;
	/** The body for a pleated skirt's floor (MakePleatFloor), and what a hanging garment meets it with */
	TArray<FVector3f> Body;
	TArray<uint32> BodyIndices;
	TArray<FSkelMeshSkinWeightInfo> BodyWeights;
	TArray<FMatrix44f> Reference;
	TSharedPtr<UMwhSecondaryComponent::FWearerOrder> Wearer;

	/** Made: per item its simulation mesh (none: the item is not this asset's), what is still to be done on the game thread, in this order, and the numbers of the garment's line */
	TArray<TUniquePtr<FClothPhysicalMeshData>> Made;
	TArray<TUniqueFunction<void(UMwhGarmentComponent*)>> Then;
	TSharedPtr<const MwhGarmentStrings::FDef, ESPMode::ThreadSafe> Strings;
	int32 Assets = 0, Particles = 0, Weighted = 0;
};

TAutoConsoleVariable<int32> CVarOutfitQuick(TEXT("mwh.Outfit.Quick"), 1,
	TEXT("1: what a garment's arrival needs beside its fit (its cloth's limits, tethers, sheets, followers and colliders, its weights' buffers, the body's surface) is made by tasks, and the frame that "
		"shows it only puts it on; the garment before it stays until then. 0: all of it in that frame, as before (25 ms, up to 59, natively). The garment is the same"));

bool AMwhLiveFace::IsOutfitQuick()
{
	return CVarOutfitQuick.GetValueOnGameThread() != 0;
}

uint32 AMwhLiveFace::OutfitClothKey() const
{
	if (!OL->WornOutfit || !OL->WornOutfit->bDrapes)
	{
		return 1;   // (made from its fit alone. Only cloth that hangs is made for the body and for what is worn over and under it: OrderOutfitCloth)
	}
	uint32 Key = HashCombine(GetTypeHash(BodySurfaceSerial), Secondary ? Secondary->GetCapsuleVersion() : 0u);
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (L.Index != OL->Index)
		{
			Key = HashCombine(Key, HashCombine(GetTypeHash(L.OutfitLod0Serial), GetTypeHash(L.WornOutfit.Get())));
			// (... and as it will be: a top whose fit is in and waits for this one, ShapeOver)
			Key = HashCombine(Key, HashCombine(GetTypeHash(L.ShownOutfit.Get()), PointerHash(ShapeOver(L).GetData())));
			Key = HashCombine(Key, MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, L.Index) ? 1u : 0u);
		}
	}
	return Key;
}

bool AMwhLiveFace::IsOutfitClothReady(const TSharedPtr<FMwhOutfitClothFit>& Fit)
{
	if (OL->ClothTask.IsValid() && !OL->ClothTask.IsCompleted())
	{
		return !IsOutfitQuick() || !Fit;   // (of this fit or of one before it: one at a time)
	}
	USkeletalMesh* Mesh = Fit ? Fit->Mesh.Get() : nullptr;
	if (!Mesh || !IsOutfitQuick() || !Secondary)
	{
		return true;
	}
	const bool bThis = OL->ClothOrder.IsValid() && OL->ClothOrder->Fit == Fit;
	// (another garment beside it or another body since: made again, but not for ever)
	constexpr int32 MostOrders = 3;
	if (bThis && (OL->ClothOrder->Key == OutfitClothKey() || OL->ClothOrders >= MostOrders))
	{
		return true;
	}
	OL->ClothOrders = bThis ? OL->ClothOrders + 1 : 1;
	OL->ClothOrder = OrderOutfitCloth(Fit, Mesh);
	OL->ClothTask = {};
	if (!OL->ClothOrder.IsValid())
	{
		return true;
	}
	OL->ClothMesh = Mesh;
	OL->ClothOutfit = OL->WornOutfit;
	OL->ClothTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Order = OL->ClothOrder]() { MakeOutfitCloth(*Order); });
	return false;
}

void AMwhLiveFace::DropOutfitCloth()
{
	if (OL->ClothOrder.IsValid() && (!OL->ClothTask.IsValid() || OL->ClothTask.IsCompleted()))
	{
		OL->ClothOrder.Reset();
		OL->ClothTask = {};
		OL->ClothMesh = nullptr;
		OL->ClothOutfit = nullptr;
	}
}

void AMwhLiveFace::WaitForOutfitCloth(bool bAll)
{
	for (FMwhOutfitLayer& L : OutfitLayers)
	{
		if (L.ClothTask.IsValid() && (bAll || (L.ClothOrder.IsValid() && L.ClothOrder->Wearer.IsValid())))
		{
			L.ClothTask.Wait();
		}
	}
}

TSharedPtr<FMwhClothOrder> AMwhLiveFace::OrderOutfitCloth(const TSharedPtr<FMwhOutfitClothFit>& Fit, USkeletalMesh* Shown)
{
	if (!Fit || Fit->Mesh.Get() != Shown || !BodyKit || !BodyKit->Mesh || !Secondary)
	{
		return nullptr;
	}
	TSharedPtr<FMwhClothOrder> Order = MakeShared<FMwhClothOrder>();
	Order->Fit = Fit;
	Order->Mesh = Shown;
	Order->Outfit = OL->WornOutfit;
	Order->Secondary = Secondary;
	Order->Layer = OL->Index;
	Order->Key = OutfitClothKey();
	Order->bGarment = Cast<UMwhGarmentComponent>(OL->OutfitComponent) != nullptr;
	Order->bSleeves = UMwhSecondaryComponent::ClothHasSleeves();
	const bool bDrapes = OL->WornOutfit && OL->WornOutfit->bDrapes;
	{
		// the body's bones -> the outfit mesh's (by name; a bone the outfit lacks: its nearest ancestor the outfit has)
		const FReferenceSkeleton& OutfitRef = Shown->GetRefSkeleton();
		const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
		Order->OutfitBones = OutfitRef.GetRawBoneNum();
		TArray<int32>& OutfitBoneOf = Order->OutfitBoneOf;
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
		TArray<bool>& ArmBone = Order->ArmBone;
		TArray<bool>& LegBone = Order->LegBone;
		TArray<bool>& ForeBone = Order->ForeBone;
		ArmBone.SetNumUninitialized(BodyRef.GetRawBoneNum());
		ForeBone.SetNumUninitialized(BodyRef.GetRawBoneNum());
		LegBone.SetNumUninitialized(BodyRef.GetRawBoneNum());
		for (int32 Bone = 0; Bone < BodyRef.GetRawBoneNum(); ++Bone)
		{
			const FString Name = BodyRef.GetBoneName(Bone).ToString();
			ArmBone[Bone] = Name.StartsWith(TEXT("upperarm"));
			ForeBone[Bone] = Name.StartsWith(TEXT("lowerarm"));
			LegBone[Bone] = Name.StartsWith(TEXT("thigh")) || Name.StartsWith(TEXT("calf"));
		}
		// (hanging trousers: where the knees are at rest, for the parting of what is drawn behind them)
		float& KneeEven = Order->KneeEven;
		KneeEven = bDrapes ? DrapeSetting(OL->WornOutfit, TEXT("KneeParting"), 0.f) : 0.f;
		if (TArray<FMatrix44f> Reference, Skinning; KneeEven > 0.f)
		{
			const int32 Knee[2] = { BodyRef.FindRawBoneIndex(TEXT("calf_l")), BodyRef.FindRawBoneIndex(TEXT("calf_r")) };
			const bool bThere = BodySkinMatrices(Reference, Skinning) && Reference.IsValidIndex(Knee[0]) && Reference.IsValidIndex(Knee[1]);
			KneeEven = bThere ? KneeEven : 0.f;
			for (int32 Side = 0; bThere && Side < 2; ++Side)
			{
				Order->KneeAt[Side] = Reference[Knee[Side]].GetOrigin();
			}
		}
	}
	bool bPleats = false;
	for (const FMwhOutfitClothFit::FAsset& Item : Fit->Assets)
	{
		// (the limits as built are kept, so a garment fitted again is shaped from them, not from the last shape)
		TArray<float>& Built = Order->Built.AddDefaulted_GetRef();
		UClothingAssetCommon* Asset = Item.Asset.Get();
		if (const FPointWeightMap* Limits = Asset && !Asset->LodData.IsEmpty() ? Asset->LodData[0].PhysicalMeshData.FindWeightMap(EWeightMapTargetCommon::MaxDistance) : nullptr)
		{
			TArray<float>& Known = ClothMaxDistanceCache.FindOrAdd(Asset);
			if (Known.Num() != Limits->Values.Num())
			{
				Known = Limits->Values;
			}
			Built = Known;
		}
		bPleats |= Item.Pleats.IsValid();
	}
	if (TArray<FMatrix44f> Skinning; bPleats && BodyWeightsLod0.Num() == BodyLod0.Num() && !BodyIndicesLod0.IsEmpty() && BodySkinMatrices(Order->Reference, Skinning))
	{
		Order->Body = BodyLod0;
		Order->BodyIndices = BodyIndicesLod0;
		Order->BodyWeights = BodyWeightsLod0;
	}
	if (bDrapes)
	{
		Order->Over = OtherLayersVertices(/*bOver*/ true);
		Order->NumHeld = Order->Over.Num();
		Order->Over.Append(OtherLayersVertices(/*bOver*/ true, /*bSwinging*/ true));
		const FClothWearing Wearing = OutfitClothWearing();
		Order->Wearer = Secondary->OrderWearer(Shown, OtherLayersVertices(/*bOver*/ false), Wearing.SeatThinnerCm, Wearing.CalfThickerCm, Wearing.HipRound, Wearing.ThighThickerCm, Wearing.bSnug);
	}
	return Order;
}

AMwhLiveFace::FClothWearing AMwhLiveFace::OutfitClothWearing() const
{
	FClothWearing Out;
	Out.SeatThinnerCm = CVarDrapeSeat.GetValueOnGameThread() != 0 ? FMath::Clamp(DrapeSetting(OL->WornOutfit, TEXT("SeatThinner"), 0.f), 0.f, 5.f) : 0.f;
	Out.CalfThickerCm = CVarDrapeCalf.GetValueOnGameThread() != 0 ? FMath::Clamp(DrapeSetting(OL->WornOutfit, TEXT("CalfThicker"), 0.f), 0.f, 3.f) : 0.f;
	Out.HipRound = CVarDrapeHip.GetValueOnGameThread() != 0 ? FMath::Clamp(FMath::RoundToInt32(DrapeSetting(OL->WornOutfit, TEXT("HipRound"), 0.f)), 0, 6) : 0;
	Out.ThighThickerCm = FMath::Clamp(DrapeSetting(OL->WornOutfit, TEXT("ThighThicker"), CVarDrapeThigh.GetValueOnGameThread()), 0.f, 4.f);
	Out.bSnug = DrapeSetting(OL->WornOutfit.Get(), TEXT("Snug"), float(CVarDrapeSnug.GetValueOnGameThread())) > 0.5f;
	return Out;
}

void AMwhLiveFace::MakeOutfitCloth(FMwhClothOrder& Order)
{
	const UMwhOutfit* const Outfit = Order.Outfit;
	const USkeletalMesh* const Shown = Order.Mesh;
	const TArray<int32>& OutfitBoneOf = Order.OutfitBoneOf;
	const TArray<bool>& ArmBone = Order.ArmBone;
	const TArray<bool>& LegBone = Order.LegBone;
	const TArray<bool>& ForeBone = Order.ForeBone;
	const float KneeEven = Order.KneeEven;
	const TSharedPtr<FMwhOutfitClothFit>& Fit = Order.Fit;
	auto Then = [&Order](TUniqueFunction<void(UMwhGarmentComponent*)>&& Do) { Order.Then.Add(MoveTemp(Do)); };
	FMwhLaps Laps(TEXT("cloth_made"));
	Order.Made.SetNum(Fit->Assets.Num());
	{
		for (int32 ItemIndex = 0; ItemIndex < Fit->Assets.Num(); ++ItemIndex)
		{
			const FMwhOutfitClothFit::FAsset& Item = Fit->Assets[ItemIndex];
			UClothingAssetCommon* Asset = Item.Asset.Get();
			if (!Asset || Asset->LodData.IsEmpty() || Asset->LodData[0].PhysicalMeshData.Vertices.Num() != Item.Positions.Num())
			{
				continue;
			}
			// (the asset's own is simulated with until the garment is shown)
			Order.Made[ItemIndex] = MakeUnique<FClothPhysicalMeshData>(Asset->LodData[0].PhysicalMeshData);
			FClothPhysicalMeshData& Physical = *Order.Made[ItemIndex];
			Physical.Vertices = Item.Positions;
			if (Item.Indices.IsValid())
			{
				Physical.Indices = Item.HungIndices.IsEmpty() ? *Item.Indices : Item.HungIndices;   // (a hanging piece's particles are laid out anew)
			}
			if (Item.Pleats.IsValid())
			{
				Physical.Indices = Item.Pleats->Ring;   // (of pleats the knife edges alone are simulated)
			}
			// the normals of the fitted simulation mesh (area weighted)
			Physical.Normals.Init(FVector3f::ZeroVector, Physical.Vertices.Num());
			const TConstArrayView<uint32> NormalsFrom = Item.Pleats.IsValid() ? TConstArrayView<uint32>(Physical.Indices) : Item.NormalsFrom(Physical.Indices);
			Laps.At(TEXT("copy"));
			if (Order.bGarment)
			{
				// (the drawn normals as the mapping's: pleated cloth, by the panels one sees)
				TArray<uint32> Drawn(Item.NormalIndices <= 0 ? TConstArrayView<uint32>() : Item.Pleats.IsValid() && Item.Indices.IsValid() ? Item.NormalsFrom(*Item.Indices) : NormalsFrom);
				MwhOutfitFit::FPleatSkin Skin;
				MakePleatFloor(Order.Body, Order.BodyIndices, Order.BodyWeights, Order.Reference, Item.Pleats.Get(), Physical.Vertices, Skin);
				Then([MeshAsset = Item.MeshAsset, Pleats = Item.Pleats, Drawn = MoveTemp(Drawn), Skin = MoveTemp(Skin),
					Knees = KneeEven > 0.f ? KneeClothOf(Physical, Order.KneeAt, KneeEven) : UMwhGarmentComponent::FKneeCloth()](UMwhGarmentComponent* Garment) mutable
					{
						Garment->SetClothNormalTriangles(MeshAsset, Drawn);
						Garment->SetClothPleats(MeshAsset, Pleats);
						if (Pleats.IsValid() || !Garment->HasClothPleats())
						{
							Garment->SetClothPleatSkin(MoveTemp(Skin));
						}
						Garment->SetClothKnees(MeshAsset, MoveTemp(Knees));
					});
			}
			Laps.At(TEXT("garment_sets"));
			for (int32 At = 0; At + 2 < NormalsFrom.Num(); At += 3)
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
			Laps.At(TEXT("normals"));
			// The particles skinned with the body's weights where they lie, as the render vertices are. The asset's bones are
			// every bone of the outfit mesh, in its order (MwhWardrobeData -Mode=Cloth), so a particle names the mesh's bones
			if (Item.Weights.Num() == Item.Positions.Num() && Asset->UsedBoneNames.Num() == Order.OutfitBones)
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
				++Order.Weighted;
			}
			// (how much of each particle is the upper arm's)
			// (... and the legs')
			TArray<float> ArmShare, LegShare, SleeveShare;
			ArmShare.Init(0.f, Item.Weights.Num());
			SleeveShare.Init(0.f, Item.Weights.Num());
			LegShare.Init(0.f, Item.Weights.Num());
			for (int32 Particle = 0; Particle < Item.Weights.Num(); ++Particle)
			{
				for (const TPair<int32, float>& W : Item.Weights[Particle])
				{
					ArmShare[Particle] += ArmBone.IsValidIndex(W.Key) && ArmBone[W.Key] ? W.Value : 0.f;
					LegShare[Particle] += LegBone.IsValidIndex(W.Key) && LegBone[W.Key] ? W.Value : 0.f;
					SleeveShare[Particle] += ForeBone.IsValidIndex(W.Key) && ForeBone[W.Key] ? W.Value : 0.f;
				}
				SleeveShare[Particle] += ArmShare[Particle];
			}
			Laps.At(TEXT("bone_data"));
			const bool bDrapes = Outfit && Outfit->bDrapes;
			if (bDrapes)
			{
				ShapeDrapedLimits(Outfit, Order.Built[ItemIndex], Order.Over, Order.NumHeld, Physical);
				if (FPointWeightMap* Limits = Item.Pleats.IsValid() ? Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance) : nullptr)
				{
					// (the folds are put where they belong after the solve: UMwhGarmentComponent)
					TBitArray<> Solved(false, Limits->Values.Num());
					for (const uint32 Particle : Item.Pleats->Ring)
					{
						Solved[int32(Particle)] = true;
					}
					for (int32 Particle = 0; Particle < Limits->Values.Num(); ++Particle)
					{
						Limits->Values[Particle] = Solved[Particle] ? Limits->Values[Particle] : 0.f;
					}
				}
				Then([Outfit, Asset](UMwhGarmentComponent*)
					{
						SetDrapedConfigs(Outfit, *Asset);
						for (const TPair<FName, TObjectPtr<UClothConfigBase>>& Config : Asset->ClothConfigs)
						{
							if (Config.Value)
							{
								// (a garment's own friction: the Bell Blouse's bells slide back down the forearm that threw them up)
								SetConfigFloat(Config.Value, TEXT("FrictionCoefficient"), FMath::Clamp(DrapeSetting(Outfit, TEXT("Friction"), CVarDrapeFriction.GetValueOnAnyThread()), 0.f, 10.f));
							}
						}
					});
			}
			else
			{
				ShapeClothLimits(Outfit, Order.Built[ItemIndex], Physical, ArmShare, Item.UnderString);
				// (cycle 8, mwh.Cloth.Loose: the limits and the spring of a cloth that hangs from the shoulders or the waistband, over what the line above made)
				MwhClothLoose::TakeLimits(*Fit, Item, Physical);
				Then([Outfit, Asset, Fit, ItemIndex](UMwhGarmentComponent*)
					{
						SetClothConfigs(Outfit, *Asset);
						MwhClothLoose::Shape(*Fit, Fit->Assets[ItemIndex], Outfit, *Asset, Asset->LodData[0].PhysicalMeshData);
					});
			}
			Laps.At(TEXT("shape"));
			// (a piece that hangs, the Hoodie's drawstrings: free to swing, more the further down it is; held where it comes out of the garment)
			if (FPointWeightMap* MaxDistance = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance); MaxDistance && Item.Hung.Num() == Item.HangReach.Num())
			{
				float Longest = 0.f;
				for (const float Reach : Item.HangReach)
				{
					Longest = FMath::Max(Longest, Reach);
				}
				// (strings that are ropes of their own: the ribbons are held, nothing is drawn from them)
			const float Swing = Item.Strings.IsValid() ? 0.f : FMath::Max(CVarClothHangSwing.GetValueOnAnyThread(), 0.f);
				if (!Item.Hung.IsEmpty())
				{
					UE_LOGF(LogMwhSecondaryLive, Display, "UE_RUN MWH_SEC_CLOTH_HANG outfit=%ls hung=%d longest_cm=%.1f swing_cm=%.1f", *Shown->GetName(), Item.Hung.Num(), Longest, Swing);
				}
				for (int32 H = 0; H < Item.Hung.Num(); ++H)
				{
					if (MaxDistance->Values.IsValidIndex(Item.Hung[H]))
					{
						MaxDistance->Values[Item.Hung[H]] = Swing * FMath::Clamp(Longest > 0.f ? Item.HangReach[H] / Longest : 0.f, 0.f, 1.f);
					}
				}
			}
			// (the cloth goes in as far as the skin or the garment under it, as fitted on this body: the built backstop is the gap to the body the garment was cut for)
			if (FPointWeightMap* Backstop = Physical.FindWeightMap(EWeightMapTargetCommon::BackstopDistance))
			{
				if (Item.Room.Num() == Physical.Vertices.Num() && Backstop->Values.Num() == Item.Room.Num())
				{
					// (a garment's own "BackstopGapMm" and "LegBackstop", UMwhOutfit::Drape, else the shared variables)
					const float BackstopGap = 0.1f * FMath::Max(DrapeSetting(Outfit, TEXT("BackstopGapMm"), CVarClothBackstopGap.GetValueOnAnyThread()), 0.f);
					const float LegBackstop = FMath::Clamp(DrapeSetting(Outfit, TEXT("LegBackstop"), CVarClothLegBackstop.GetValueOnAnyThread()), 0.f, 1.f);
					for (int32 Particle = 0; Particle < Item.Room.Num(); ++Particle)
					{
						Backstop->Values[Particle] = FMath::Max(0.f, Item.Room[Particle] - BackstopGap);
					}
					if (const FPointWeightMap* Free = bDrapes ? Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance) : nullptr)
					{
						// (over the trunk the skin is behind the cloth's skinned place in every pose. Lower down that is a leg, which walks away: the legs' own colliders hold
						// the cloth off them)
						// (nor for a sleeve that hangs from an arm: the arm goes up, and what hung under it hangs on its other side)
						const bool bSleeves = Order.bSleeves;
						constexpr float NoBackstop = 100.f;
						// (nor for a cape, which lies over the arms and goes only part of the way with them)
						const float CapeShare = CVarDrapeCapeShare.GetValueOnAnyThread();
						int32 OverArms = 0;
						for (int32 Particle = 0; Order.Layer == MwhWardrobe::LayerOuter && Particle < SleeveShare.Num() && Particle < Free->Values.Num(); ++Particle)
						{
							OverArms += SleeveShare[Particle] > 0.4f && Free->Values[Particle] >= 5.f ? 1 : 0;
						}
						const bool bCape = CapeShare > 0.f && OverArms > 24;
						const float SleeveFrom = bCape ? 0.02f : 0.25f, SleeveOver = bCape ? FMath::Max(CapeShare - 0.02f, 0.01f) : 0.35f;
						for (int32 Particle = 0; Particle < Item.Room.Num(); ++Particle)
						{
							const float Leg = LegShare.IsValidIndex(Particle) && Free->Values[Particle] > 1.f ? (1.f - LegBackstop) * Smooth((LegShare[Particle] - 0.25f) / 0.35f) : 0.f;
							const float Sleeve = bSleeves && SleeveShare.IsValidIndex(Particle) ? Smooth((SleeveShare[Particle] - SleeveFrom) / SleeveOver) * Smooth((Free->Values[Particle] - 1.f) / 2.f) : 0.f;
							Backstop->Values[Particle] = FMath::Lerp(Backstop->Values[Particle], NoBackstop, FMath::Max(Leg, Sleeve));
						}
					}
					// (a string lies on the garment, not on the skin: it goes back as far as that cloth)
					for (const int32 Particle : Item.Hung)
					{
						Backstop->Values[Particle] = Item.HangRoom;
					}
				}
			}
			Laps.At(TEXT("backstop"));
			if (Order.bGarment)
			{
				const FPointWeightMap* Free = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance);
				TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe> Sheet = MwhClothLayers::MakeSheet(Physical.Vertices, Physical.Indices, Free ? TConstArrayView<float>(Free->Values) : TConstArrayView<float>(),
					Outfit && Outfit->Drape.Contains(TEXT("Flaps")), DrapeSetting(Outfit, TEXT("Ease"), 0.f) > 0.f || DrapeSetting(Outfit, TEXT("Open"), 0.f) > 0.f || DrapeSetting(Outfit, TEXT("Flatten"), 0.f) > 0.f);
				Laps.At(TEXT("sheet"));
				TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe> BodyCloth;
				TArray<int32> Sleeve;
				if (Free && bDrapes && Outfit->Drape.Contains(TEXT("SleeveOver")) && SleeveShare.Num() == Physical.Vertices.Num())
				{
					// (the body's cloth is what has little of an arm's weight, the sleeves' what is an arm's alone)
					TArray<uint32> OfBody;
					for (int32 At = 0; At + 2 < Physical.Indices.Num(); At += 3)
					{
						const uint32 A = Physical.Indices[At], B = Physical.Indices[At + 1], C = Physical.Indices[At + 2];
						if (FMath::Max3(SleeveShare[A], SleeveShare[B], SleeveShare[C]) < 0.5f)
						{
							OfBody.Append({ A, B, C });
						}
					}
					for (int32 Particle = 0; Particle < SleeveShare.Num(); ++Particle)
					{
						if (SleeveShare[Particle] > 0.95f && Free->Values.IsValidIndex(Particle) && Free->Values[Particle] > 0.1f)
						{
							Sleeve.Add(Particle);
						}
					}
					BodyCloth = MwhClothLayers::MakeSheet(Physical.Vertices, OfBody, Free->Values);
				}
				Laps.At(TEXT("sleeves"));
				// (cycle 8, mwh.Cloth.Layers.Tops: a top's cloth without its sleeves is the layer over a bottom; a hand hangs beside the hip, and its sleeve is no hem)
				const TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe> Trunk = Order.Layer == MwhWardrobe::LayerTop
					? MwhClothLayers::MakeSheet(Physical.Vertices, Physical.Indices, Free ? TConstArrayView<float>(Free->Values) : TConstArrayView<float>(), false, false, SleeveShare, 0.4f,
						CVarClothLayersTopRadial.GetValueOnAnyThread() != 0)
					: TSharedPtr<const MwhClothLayers::FSheet, ESPMode::ThreadSafe>();
				if (Trunk.IsValid())
				{
					int32 Rim = 0;
					for (int32 P = 0; P < Trunk->Rim.Num(); ++P)
					{
						Rim += Trunk->Rim[P] ? 1 : 0;
					}
					UE_LOGF(LogMwhSecondaryLive, Display, "UE_RUN MWH_CLOTH_TRUNK outfit=%ls asset=%d particles=%d triangles=%d of %d turned=%d rim=%d", *Shown->GetName(), Item.MeshAsset,
						Physical.Vertices.Num(), Trunk->Triangles.Num(), Physical.Indices.Num() / 3, Trunk->Turned, Rim);
				}
				Then([MeshAsset = Item.MeshAsset, Sheet = MoveTemp(Sheet), BodyCloth = MoveTemp(BodyCloth), Sleeve = MoveTemp(Sleeve), Trunk](UMwhGarmentComponent* Garment) mutable
					{
						Garment->SetClothSheet(MeshAsset, MoveTemp(Sheet));
						Garment->SetClothSleeves(MeshAsset, MoveTemp(BodyCloth), MoveTemp(Sleeve));
						Garment->SetClothTrunkSheet(MeshAsset, Trunk);
					});
			}
			Laps.At(TEXT("trunk"));
			Physical.CalculateInverseMasses();
			Laps.At(TEXT("masses"));
			if (Physical.EuclideanTethers.Tethers.Num() > 0 || Physical.GeodesicTethers.Tethers.Num() > 0)
			{
				// (the tethers' lengths are the rest mesh's)
				Physical.CalculateTethers(Physical.EuclideanTethers.Tethers.Num() > 0, Physical.GeodesicTethers.Tethers.Num() > 0);
			}
			Laps.At(TEXT("tethers"));
			// (cycle 8, mwh.Cloth.Loose: such a cloth's backstop gap and tethers, and its line)
			const MwhClothLoose::FFinished Finished = MwhClothLoose::Finish(*Fit, Item, Outfit, Physical);
			Laps.At(TEXT("loose_finish"));
			Order.Strings = Item.Strings.IsValid() ? Item.Strings : Order.Strings;
			// (cycle 8, second round, mwh.Cloth.Loose.Sewn: last, so the masses, the tethers and the sheet above are the cloth's own triangles')
			// (mwh.Cloth.Loose.Follow, before the sewing: by the cloth's own triangles)
			TSharedPtr<const UMwhGarmentComponent::FClothFollowers, ESPMode::ThreadSafe> Followers;
			TSharedPtr<const UMwhGarmentComponent::FMeanSwing, ESPMode::ThreadSafe> Hood, Band;
			TArray<uint32> Unsewn;
			TArray<FString> Lines;
			Lines.SetNum(4);
			if (Order.bGarment)
			{
				Followers = MwhClothLoose::Follow(*Fit, Item, Outfit, Physical, Lines[0]);
				Laps.At(TEXT("follow"));
				Hood = MwhClothLoose::Hood(*Fit, Item, Outfit, *Asset, Physical, Lines[1]);
				Band = MwhClothLoose::Band(*Fit, Item, Outfit, *Asset, Physical, Lines[2]);
				Laps.At(TEXT("mean_swing"));
				MwhClothLoose::Sew(*Fit, Item, Outfit, Physical, Unsewn, Lines[3]);
			}
			Then([Outfit, Asset, Fit, ItemIndex, Finished, Followers = MoveTemp(Followers), Hood = MoveTemp(Hood), Band = MoveTemp(Band), Unsewn = MoveTemp(Unsewn), Lines = MoveTemp(Lines)](UMwhGarmentComponent* Garment)
				{
					for (const FString& Line : Lines)
					{
						if (!Line.IsEmpty())
						{
							MwhPage::Line(Line);
						}
					}
					const FMwhOutfitClothFit::FAsset& Of = Fit->Assets[ItemIndex];
					MwhClothLoose::Note(Finished, *Fit, Of, Outfit, *Asset, Asset->LodData[0].PhysicalMeshData);
					if (Garment)
					{
						Garment->SetClothFollowers(Of.MeshAsset, Followers);
						Garment->SetClothHood(Of.MeshAsset, Hood);
						Garment->SetClothBand(Of.MeshAsset, Band);
						if (!Unsewn.IsEmpty())
						{
							Garment->SetClothNormalTriangles(Of.MeshAsset, Unsewn);
						}
					}
				});
			Laps.At(TEXT("sew"));
			++Order.Assets;
			Order.Particles += Item.Positions.Num();
		}
	}
	if (Order.Wearer.IsValid() && Order.Assets > 0)
	{
		// (the body's capsules for hanging cloth, by the simulation meshes as they are to be)
		TArray<const FClothPhysicalMeshData*> Cloths;
		Cloths.Init(nullptr, Shown->GetMeshClothingAssets().Num());
		for (int32 ItemIndex = 0; ItemIndex < Fit->Assets.Num(); ++ItemIndex)
		{
			if (Cloths.IsValidIndex(Fit->Assets[ItemIndex].MeshAsset))
			{
				Cloths[Fit->Assets[ItemIndex].MeshAsset] = Order.Made[ItemIndex].Get();
			}
		}
		Order.Secondary->MakeWearer(*Order.Wearer, Cloths);
		Laps.At(TEXT("colliders"));
	}
}

void AMwhLiveFace::ApplyOutfitCloth()
{
	const TSharedPtr<FMwhOutfitClothFit> Fit = MoveTemp(OL->PendingOutfitCloth);
	USkeletalMesh* Shown = OL->OutfitComponent->GetSkeletalMeshAsset();
	if (!Shown || !Secondary)
	{
		return;
	}
	FMwhLaps Laps(TEXT("cloth"));
	// (made by a task, for the garments beside this one and the body as they are; else here and now)
	TSharedPtr<FMwhClothOrder> Order;
	if (OL->ClothOrder.IsValid() && OL->ClothOrder->Fit == Fit && OL->ClothOrder->Mesh == Shown && OL->ClothTask.IsValid() && OL->ClothTask.IsCompleted() && OL->ClothOrder->Key == OutfitClothKey())
	{
		Order = OL->ClothOrder;
	}
	const bool bTask = Order.IsValid();
	if (!Order.IsValid())
	{
		Order = OrderOutfitCloth(Fit, Shown);
		if (Order.IsValid())
		{
			MakeOutfitCloth(*Order);
		}
	}
	DropOutfitCloth();
	Laps.At(TEXT("made"));
	const int32 Assets = Order.IsValid() ? Order->Assets : 0;
	UMwhGarmentComponent* const Garment = Cast<UMwhGarmentComponent>(OL->OutfitComponent);
	if (Assets > 0)
	{
		// (a cloth that runs reads its asset's arrays: it ends first)
		OL->OutfitComponent->ReleaseAllClothingResources();
		Laps.At(TEXT("release"));
		for (int32 ItemIndex = 0; ItemIndex < Fit->Assets.Num(); ++ItemIndex)
		{
			UClothingAssetCommon* Asset = Fit->Assets[ItemIndex].Asset.Get();
			if (Asset && Order->Made[ItemIndex].IsValid())
			{
				Asset->LodData[0].PhysicalMeshData = MoveTemp(*Order->Made[ItemIndex]);
			}
		}
		for (TUniqueFunction<void(UMwhGarmentComponent*)>& Do : Order->Then)
		{
			Do(Garment);
		}
	}
	Laps.At(TEXT("given"));
	if (Garment)
	{
		Garment->SetStrings(Order.IsValid() ? Order->Strings : nullptr, OL->OutfitWeightsLod0);
	}
	Laps.At(TEXT("strings"));
	const FClothWearing Wearing = OutfitClothWearing();
	Secondary->AddClothWearer(OL->OutfitComponent);
	Secondary->SetClothWearerDrapes(OL->OutfitComponent, OL->WornOutfit && OL->WornOutfit->bDrapes, OtherLayersVertices(/*bOver*/ false), Wearing.SeatThinnerCm, Wearing.CalfThickerCm, Wearing.HipRound,
		Wearing.ThighThickerCm);
	Secondary->SetClothWearerSnug(OL->OutfitComponent, Wearing.bSnug);
	Secondary->RefreshClothWearer(OL->OutfitComponent);
	Laps.At(TEXT("wearer"));
	if (Assets > 0)
	{
		// the cloth simulation starts again on the fitted simulation meshes (hanging cloth with the body's capsules, which it reads as it is made)
		{
			const FMwhStepCost ColliderCost(TEXT("cloth_colliders"));
			if (!Order->Wearer.IsValid() || !Secondary->TakeWearer(OL->OutfitComponent, *Order->Wearer))
			{
				Secondary->FitDrapedWearer(OL->OutfitComponent);
			}
		}
		Laps.At(TEXT("colliders"));
		{
			const FMwhStepCost StartCost(TEXT("cloth_start"));
			OL->OutfitComponent->RecreateClothingActors();
			OL->bClothStartOwed = false;
		}
		Laps.At(TEXT("start"));
		// (cycle 8: a cloth made anew is owed its time to settle, as one that started again)
		NoteClothMade(*OL);
	}
	bHairCapsulesDirty = true;
	UE_LOGF(LogMwhSecondaryLive, Display, "UE_RUN MWH_SEC_CLOTH outfit=%ls cloths=%d fitted=%d particles=%d weighted=%d instances=%d by_task=%d", *Shown->GetName(), Shown->GetMeshClothingAssets().Num(),
		Assets, Order.IsValid() ? Order->Particles : 0, Order.IsValid() ? Order->Weighted : 0, OL->OutfitComponent->GetClothingSimulationInstances().Num(), bTask ? 1 : 0);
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
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (L.OutfitComponent && L.OutfitComponent->GetSkeletalMeshAsset())
		{
			for (const FClothingSimulationInstance& Instance : L.OutfitComponent->GetClothingSimulationInstances())
			{
				if (const IClothingSimulationInterface* Simulation = Instance.GetClothingSimulation())
				{
					Out.ClothMs += Simulation->GetSimulationTime();
					Out.ClothParticles += Simulation->GetNumDynamicParticles();
				}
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
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEC_REGION tag=%s name=%s size_cm=%.2f bulge=%.3f depth_cm=%.2f frequency_hz=%.2f mass_g=%.0f max_cm=%.3f volume_ml=%.0f limit_cm=%.2f sway_hz=%.2f lift_want=%.0f"),
			*Tag, *Region.Name.ToString(), Region.Size, Region.Bulge, Region.MaxDepth, Region.Frequency, Region.Mass, Region.MaxDisplacement, Region.Volume, Region.MaxLimit,
			Region.SwayFrequency, Region.LiftWant));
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
	// (counts since the start: a hanging garment's cloth started again, the hair's face spheres chosen; and the wind the hair feels now)
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SEC_FOLLOW tag=%s drape_resets=%d face_chosen=%d face_spheres=%d body_rate=%.2f hair_wind_cms=%.0f"), *Tag, DrapeResetCount, HairFaceChosenCount,
		HairFaceSpheres.Num(), GetBodyRate(), CVarHairRunWind.GetValueOnGameThread() * HairWindAmount * HairWindRate));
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
		for (const FMwhOutfitLayer& L : OutfitLayers)
		{
			if (L.OutfitComponent && L.OutfitComponent->GetSkeletalMeshAsset())
			{
				L.OutfitComponent->ForceClothNextUpdateTeleportAndReset();
			}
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
		// (what the body is drawn with: the same with the flanks of the regions that keep their volume; to the file only, the line's checksum is the solver's)
		Stream(TEXT("tissue_drawn"), Secondary->GetFlesh().GetDrawnBindDisplacements(), 0);
		TissueSolveMs = Stats.Flesh.SolveMs;
		TissueGameMs = Stats.GameThreadMs;
	}
	// the worn garment's cloth: its particles as simulated (the top's layer: OL outside a layer's scope)
	FString Cloth = TEXT("none");
	float ClothMs = 0.f;
	if (OL->OutfitComponent && OL->OutfitComponent->GetSkeletalMeshAsset())
	{
		const TMap<int32, FClothSimulData>& Data = OL->OutfitComponent->GetCurrentClothingData_AnyThread();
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
		for (const FClothingSimulationInstance& Instance : OL->OutfitComponent->GetClothingSimulationInstances())
		{
			if (const IClothingSimulationInterface* Simulation = Instance.GetClothingSimulation())
			{
				ClothMs += Simulation->GetSimulationTime();
			}
		}
		if (Particles > 0)
		{
			Cloth = FString::Printf(TEXT("%08x:%d:w%.3f"), Crc, Particles, OL->OutfitComponent->ClothBlendWeight);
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
	TArray<FVector3f> RootPoints;
	if (HairAsset)
	{
		for (const FMwhHairSimGroup& Group : HairAsset->Groups)
		{
			for (int32 Curve = 0; Curve < Group.NumCurves && Group.CurveOffsets.IsValidIndex(Curve); ++Curve)
			{
				if (Group.RestPositions.IsValidIndex(Group.CurveOffsets[Curve]))
				{
					RootPoints.Add(FVector3f(GroomToFace.TransformPosition(FVector(Group.RestPositions[Group.CurveOffsets[Curve]]))));
				}
			}
		}
	}
	const FMwhPointCells Roots(RootPoints, RootCell);
	// the skin the physics asset's bodies already are (the skull, the neck) is left to them
	TArray<FString> Skipped;
	CVarHairFaceSkipBones.GetValueOnGameThread().ParseIntoArray(Skipped, TEXT(";"));
	const FReferenceSkeleton& Skeleton = FaceMesh->GetRefSkeleton();
	TArray<int8> SkippedBones;   // (a bone's answer; -1: not asked yet)
	SkippedBones.Init(-1, Skeleton.GetNum());
	for (int32 Vertex = First; Vertex < First + Count; ++Vertex)
	{
		const FSkelMeshSkinWeightInfo& Weights = FaceWeightsLod0[Vertex];
		int32 Strongest = 0;
		for (int32 Influence = 1; Influence < MAX_TOTAL_INFLUENCES; ++Influence)
		{
			Strongest = Weights.Weights[Influence] > Weights.Weights[Strongest] ? Influence : Strongest;
		}
		const int32 Bone = Weights.Bones[Strongest];
		if (!SkippedBones.IsValidIndex(Bone))
		{
			continue;
		}
		if (SkippedBones[Bone] < 0)
		{
			const FString Name = Skeleton.GetBoneName(Bone).ToString();
			bool bSkip = Name.IsEmpty();
			for (const FString& Pattern : Skipped)
			{
				bSkip = bSkip || Name.MatchesWildcard(Pattern.TrimStartAndEnd(), ESearchCase::IgnoreCase);
			}
			SkippedBones[Bone] = bSkip ? 1 : 0;
		}
		const FVector3f Normal = Normals[Vertex - First].GetSafeNormal() * Sign;
		if (SkippedBones[Bone] > 0 || Normal.IsNearlyZero() || (Clearance > 0.f && Roots.IsNear(Rest[Vertex], Clearance)))
		{
			continue;
		}
		OutVertices.Add(Vertex);
		OutNormals.Add(Normal);
	}
	return true;
}

bool AMwhLiveFace::IsHairFaceHeld() const
{
	// (from an edit's start until it is on screen, the updates still on their way after the release too; a held slider of the look as well)
	return CVarHairFaceHeld.GetValueOnGameThread() != 0 && (IsDragging() || bTimingEdit || IsLookStepOpen() || BodyCommitsInFlight > 0);
}

FVector3f AMwhLiveFace::HairFaceCentre(const FHairFaceSphere& Sphere) const
{
	const FVector3f Skin = FaceLods.IsValidIndex(0) && FaceLods[0].IsValidIndex(Sphere.Vertex) ? FaceLods[0][Sphere.Vertex] : FVector3f::ZeroVector;
	return Skin - Sphere.Normal * (Sphere.Radius - HairFaceMargin);
}

void AMwhLiveFace::BuildHairFaceSpheres(const UMwhHairSimAsset* HairAsset, TArray<FMwhHairSimBoneCapsule>& Out)
{
	if (CVarHairFace.GetValueOnGameThread() == 0)
	{
		HairFaceSpheres.Reset();
		HairFaceKey.Reset();
		HairFaceSerial = FaceSkinSerial;
		return;
	}
	const FString Key = GetPathNameSafe(HairAsset) + TEXT(" ") + CVarHairFaceSkipBones.GetValueOnGameThread();
	if (Key != HairFaceKey || (HairFaceSerial != FaceSkinSerial && !IsHairFaceHeld()))
	{
		HairFaceKey = Key;
		HairFaceSerial = FaceSkinSerial;
		ChooseHairFaceSpheres(HairAsset);
	}
	for (const FHairFaceSphere& Kept : HairFaceSpheres)
	{
		FMwhHairSimBoneCapsule& Sphere = Out.AddDefaulted_GetRef();
		Sphere.bOnTarget = true;
		Sphere.A = Sphere.B = HairFaceCentre(Kept);
		Sphere.Radius = Kept.Radius;
		Sphere.RestDepth = HairFaceRestDepth;
		Sphere.Bone = Kept.Bone;
		for (int32 Influence = 0; Influence < int32(UE_ARRAY_COUNT(Sphere.TargetBones)); ++Influence)
		{
			Sphere.TargetBones[Influence] = Kept.Bones[Influence];
			Sphere.TargetWeights[Influence] = Kept.Weights[Influence];
		}
	}
}

void AMwhLiveFace::ChooseHairFaceSpheres(const UMwhHairSimAsset* HairAsset)
{
	const FMwhStepCost Cost(TEXT("hair_face"));
	++HairFaceChosenCount;
	HairFaceSpheres.Reset();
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
	TArray<FVector3f> Places;
	Places.Reserve(Vertices.Num());
	for (const int32 Vertex : Vertices)
	{
		Places.Add(FaceLods[0][Vertex]);
	}
	// (small cells: a sphere that fits is asked against the skin about its surface, not against all skin within its size)
	const FMwhPointCells Skin(Places, 1.f);
	auto FitRadius = [&](const FVector3f& Point, const FVector3f& Normal)
	{
		for (float Try = Radius; ; Try = FMath::Max(Try * 0.7f, Smallest))
		{
			const FVector3f Centre = Point - Normal * (Try - Margin);
			const float Inner = Try - Margin - Tolerance;
			if (Try <= Smallest || Inner <= 0.f || !Skin.IsNear(Centre, Inner))
			{
				return Try;
			}
		}
	};
	TArray<int32> Kept;
	TArray<float> KeptRadii;
	// (a sphere that is kept marks the points as near to it as another of its size may be: what a point asks first, whatever its own size)
	TBitArray<> Covered(false, Vertices.Num());
	TMap<FName, int32> ByBone;
	int32 Made = 0, Smaller = 0;
	for (int32 Index = 0; Index < Vertices.Num(); ++Index)
	{
		if (Covered[Index])
		{
			continue;
		}
		const FVector3f& Point = Places[Index];
		const float Fitted = FitRadius(Point, Normals[Index]);
		bool bNear = false;
		for (int32 Other = 0; Other < Kept.Num() && !bNear; ++Other)
		{
			bNear = FVector3f::DistSquared(Places[Kept[Other]], Point) < FMath::Square(Spacing * FMath::Max(Fitted, KeptRadii[Other]) / Radius);
		}
		if (bNear)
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
		Kept.Add(Index);
		KeptRadii.Add(Fitted);
		const float Covers = Spacing * Fitted / Radius;
		Skin.ForEachAbout(FBox3f(Point - FVector3f(Covers), Point + FVector3f(Covers)), [&](int32 Other, const FVector3f& At)
		{
			Covered[Other] = Covered[Other] || FVector3f::DistSquared(At, Point) < FMath::Square(Covers);
		});
		Smaller += Fitted < Radius ? 1 : 0;
		Influences.Sort([](const TPair<int32, int32>& A, const TPair<int32, int32>& B) { return A.Value > B.Value; });
		FHairFaceSphere& Sphere = HairFaceSpheres.AddDefaulted_GetRef();
		Sphere.Vertex = Vertices[Index];
		Sphere.Normal = Normals[Index];
		Sphere.Radius = Fitted;
		for (int32 Influence = 0; Influence < Influences.Num() && Influence < int32(UE_ARRAY_COUNT(Sphere.Bones)); ++Influence)
		{
			Sphere.Bones[Influence] = Influences[Influence].Key;
			Sphere.Weights[Influence] = float(Influences[Influence].Value);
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
	// (below the ears: how far each point stands over its kinematic place and out from the head's axis, cm: hair that a body it meets lifts into the air)
	TArray<float> Rise, Outward;
	int32 Lifted = 0;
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
		FVector2f Axis = FVector2f::ZeroVector;
		int32 AxisCount = 0;
		for (int32 Point = 0; Point < Kinematic.Num(); ++Point)
		{
			if (SwingBand[Group][Point] & 1)
			{
				Axis += FVector2f(Kinematic[Point].X, Kinematic[Point].Y);
				++AxisCount;
			}
		}
		Axis /= float(FMath::Max(AxisCount, 1));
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
				Rise.Add(Offsets[Point].Z);
				Outward.Add((FVector2f(Fed[Point].X, Fed[Point].Y) - Axis).Size() - (FVector2f(Kinematic[Point].X, Kinematic[Point].Y) - Axis).Size());
				Lifted += Offsets[Point].Z > 3.f ? 1 : 0;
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
	// (sorted by P90: the last is the most)
	const float RiseP90 = P90(Rise), OutwardP90 = P90(Outward);
	const float RiseMost = Rise.IsEmpty() ? 0.f : Rise.Last(), OutwardMost = Outward.IsEmpty() ? 0.f : Outward.Last();
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HAIR_SWING t=%.3f clip=%s ct=%.3f item=%s dt=%.4f top_n=%d top_cm=%.3f top_p90=%.3f top_speed=%.2f low_n=%d low_cm=%.3f low_p90=%.3f ")
		TEXT("low_speed=%.2f tip_n=%d tip_cm=%.3f tip_p90=%.3f tip_speed=%.2f moving=%.3f solve_ms=%.2f low_up=%.2f/%.2f low_out=%.2f/%.2f lifted=%d"), Now, *Clip, AnimTime, *Asset->GetName(), Dt, Top.Num(), TopMean, TopP90,
		PerPoint(TopSpeed, Top.Num()), Low.Num(), LowMean, LowP90, PerPoint(LowSpeed, Low.Num()), Tip.Num(), TipMean, TipP90, PerPoint(TipSpeed, Tip.Num()),
		PerPoint(Moving, Tip.Num()), Sim->GetStats().SolveMs, RiseP90, RiseMost, OutwardP90, OutwardMost, Lifted));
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
