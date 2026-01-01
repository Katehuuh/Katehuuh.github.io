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

#include "Algo/AllOf.h"
#include "Algo/AnyOf.h"
#include "Algo/Count.h"
#include "ClothCollisionData.h"
#include "ClothingAsset.h"
#include "PointWeightMap.h"
#include "Containers/BitArray.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/StreamableManager.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "Kismet/KismetRenderingLibrary.h"
#include "GroomAsset.h"
#include "GroomBindingAsset.h"
#include "GroomComponent.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProperties.h"
#include "HAL/PlatformTime.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Misc/Crc.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhAnimInstance.h"
#include "MwhBodyAppearance.h"
#include "MwhBodyTypes.h"
#include "MwhClothLoose.h"
#include "MwhFaceAppearance.h"
#include "MwhGroomBinding.h"
#include "MwhHairBuffers.h"
#include "MwhHairSimAsset.h"
#include "MwhHairSimComponent.h"
#include "MwhGarmentComponent.h"
#include "MwhGarmentPose.h"
#include "MwhLiveFace.h"
#include "UObject/UObjectIterator.h"
#include "MwhLiveFaceMailbox.h"
#include "MwhMeshBuffers.h"
#include "MwhPage.h"
#include "MwhPerf.h"
#include "MwhSecondaryComponent.h"
#include "MwhTextureStreaming.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "RenderingThread.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Rendering/SkinWeightVertexBuffer.h"
#include "Serialization/BulkData.h"
#include "TimerManager.h"
#include "UObject/StrongObjectPtr.h"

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

	TAutoConsoleVariable<bool> CVarFollowMovesOnly(TEXT("mwh.Wardrobe.FollowMovesOnly"), true,
		TEXT("A committed face edit that left the head's skin where it was (teeth, eyelashes, a landmark) leaves the hair and the garments alone, and the simulated "
			"hair starts again only when one of its roots moved further than mwh.Hair.RestartCm; 0: every commit fits and restarts all of it (before)"));

	TAutoConsoleVariable<float> CVarRestartCm(TEXT("mwh.Hair.RestartCm"), 0.2f,
		TEXT("Simulated hair falls anew after a committed face or body edit only when one of its roots moved further than this. The smile the Teeth tool shows moves a root of long hair by "
			"0.064 cm, and the hair fell when the tool was opened and again when it was left. 0.05: before"));

	TAutoConsoleVariable<int32> CVarGuidesAhead(TEXT("mwh.Hair.GuidesAhead"), 1,
		TEXT("The browser: a simulated hairstyle's guides are read before it comes on, beside the frames; 0: the engine reads them on the render thread, one buffer after the other, "
			"in the frame it comes on (before: six hairstyles, each read both ways in a visit of its own, had 59 ms as the longest frame of their arrival on average, 38 with 1)"));

	TAutoConsoleVariable<int32> CVarReadPrepared(TEXT("mwh.Wardrobe.ReadPrepared"), 1,
		TEXT("Prepare on a garment: 1: its mesh is read on a task as soon as it is in, so a wear begins with the fit; 0: the wear reads it"));

	TAutoConsoleVariable<int32> CVarCollectAfter(TEXT("mwh.Wardrobe.CollectAfter"), 5,
		TEXT("So many garments and scalp hairstyles replaced or taken off ask for a collection, 3 s after the last (each held up to 120 MB of textures until the engine's own, "
			"every 61 s, and quick picks piled up). Fewer, a preset's four too, stay in memory until that one, so what was worn before comes back without a load. 0: the engine's alone (before)"));

	TAutoConsoleVariable<bool> CVarRebindOnCommit(TEXT("mwh.Hair.RebindOnCommit"), false,
		TEXT("Set the grooms' bindings again after a committed face or body edit and after a rig, as the Creator's preview binds them "
			"again on release. Off by default: the one part of the binding data that changes with the face's shape, the roots' "
			"vertex normals, is written from the committed face (mwh.Hair.BindNormals, MwhGroomBinding), the hair follows the face "
			"through its skinning either way (Saved/P5/validate/rebind_web.jpg), and setting it again remakes every groom's GPU resources"));

	// The outfit fit's switches that stay console variables: the ones a test script sets (OwnSlots, HiddenFaces,
	// KeepLayers), the ones the docs' Remake sections set (Docs/CONTENT_ROUND.md: StretchBound, PoseFit, HideUv;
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

	/** The garments' materials take mwh.Outfit.FabricDetail (a parameter of M_MwhLegacyFabric and M_MwhLegacyJeans; 1 is the materials' own value) */
	void SetFabricDetail(const AActor& Actor);
	TAutoConsoleVariable<float> CVarOutfitFabricDetail(TEXT("mwh.Outfit.FabricDetail"), 1.f,
		TEXT("The garments' fabric. 1: as Epic's own garment materials draw it (every garment's weave, the wrinkles, the pilling, the stitch texture, the painted wear, a colour that "
			"bends with the variation, a specular that follows the weave; the Jeans' own weave and colours). 0: the look of cycle 7"),
		FConsoleVariableDelegate::CreateLambda([](IConsoleVariable*) {
			for (TObjectIterator<AMwhLiveFace> It; It; ++It)
			{
				if (!It->IsTemplate())
				{
					SetFabricDetail(**It);
				}
			}
		}));
#if !UE_BUILD_SHIPPING
	/** Checks: one number of the worn garments' materials, and of Epic's own garment beside them (mwh.legacyref; its parameters have Epic's names), to find what a difference comes from */
	FAutoConsoleCommand FabricValueCommand(TEXT("mwh.Outfit.FabricValue"),
		TEXT("Checks: <parameter> <value|reset>: a number of the materials of the worn garments and of mwh.legacyref's; list: logs their numbers and textures"),
		FConsoleCommandWithArgsDelegate::CreateLambda([](const TArray<FString>& Args) {
			TArray<UMaterialInstanceDynamic*> Mids;
			for (TObjectIterator<AMwhLiveFace> It; It; ++It)
			{
				if (!It->IsTemplate())
				{
					It->ForEachComponent<USkeletalMeshComponent>(false, [&Mids](USkeletalMeshComponent* Component) {
						for (int32 Index = 0; Index < Component->GetNumMaterials(); ++Index)
						{
							UMaterialInstanceDynamic* Mid = Cast<UMaterialInstanceDynamic>(Component->GetMaterial(Index));
							const FString Root = Mid && Mid->GetMaterial() ? Mid->GetMaterial()->GetName() : FString();
							if (Root.StartsWith(TEXT("M_MwhLegacy")) || Root.StartsWith(TEXT("M_fabric")) || Root.StartsWith(TEXT("M_jeans")))
							{
								Mids.AddUnique(Mid);
							}
						}
					});
				}
			}
			for (UMaterialInstanceDynamic* Mid : Mids)
			{
				const FString Of = GetNameSafe(Mid->Parent);
				if (Args.Num() == 2)
				{
					const FHashedMaterialParameterInfo Info{ FName(*Args[0]) };
					float Own = 0.f;
					if (Mid->Parent && Mid->Parent->GetScalarParameterValue(Info, Own))
					{
						const float Value = Args[1] == TEXT("reset") ? Own : FCString::Atof(*Args[1]);
						Mid->SetScalarParameterValue(FName(*Args[0]), Value);
						UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_FABRIC_VALUE %ls %ls=%g own=%g", *Of, *Args[0], Value, Own);
					}
				}
				else
				{
					TArray<FMaterialParameterInfo> Infos;
					TArray<FGuid> Ids;
					FString Line;
					Mid->GetAllScalarParameterInfo(Infos, Ids);
					for (const FMaterialParameterInfo& Info : Infos)
					{
						float Value = 0.f;
						Mid->GetScalarParameterValue(Info, Value);
						Line += FString::Printf(TEXT("%s=%g;"), *Info.Name.ToString(), Value);
					}
					UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_FABRIC_NUMBERS %ls %ls", *Of, *Line);
					Mid->GetAllVectorParameterInfo(Infos, Ids);
					Line.Reset();
					for (const FMaterialParameterInfo& Info : Infos)
					{
						FLinearColor Value;
						Mid->GetVectorParameterValue(Info, Value);
						Line += FString::Printf(TEXT("%s=%g,%g,%g;"), *Info.Name.ToString(), Value.R, Value.G, Value.B);
					}
					UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_FABRIC_COLORS %ls %ls", *Of, *Line);
					Mid->GetAllTextureParameterInfo(Infos, Ids);
					for (const FMaterialParameterInfo& Info : Infos)
					{
						UTexture* Texture = nullptr;
						Mid->GetTextureParameterValue(Info, Texture);
						if (const UTexture2D* T = Cast<UTexture2D>(Texture))
						{
							UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_FABRIC_TEXTURE %ls %ls %ls %dx%d mips=%d resident=%d srgb=%d group=%d filter=%d bias=%d format=%ls vt=%d never_stream=%d", *Of, *Info.Name.ToString(), *T->GetName(),
								T->GetSizeX(), T->GetSizeY(), T->GetNumMips(), T->GetNumResidentMips(), T->SRGB ? 1 : 0, int32(T->LODGroup), int32(T->Filter), T->LODBias, GetPixelFormatString(T->GetPixelFormat()), T->IsCurrentlyVirtualTextured() ? 1 : 0, T->NeverStream ? 1 : 0);
						}
					}
				}
			}
		}));
#endif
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
	TAutoConsoleVariable<float> CVarOutfitStretchSides(TEXT("mwh.Outfit.StretchSidesCm"), 20.f,
		TEXT("How far the left and the right leg part at the crotch, for mwh.Outfit.StretchBound (cm): the cloth between them passes from the one to the other over as much of it as that needs. "
			"0: not counted (the crotch seam's neighbours skin one to the left, one to the right leg: a web of cloth between the thighs in a run). Read when a garment is fitted"));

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
	TAutoConsoleVariable<int32> CVarOutfitSeamEven(TEXT("mwh.Outfit.SeamEven"), 1,
		TEXT("1: a hanging garment that asks for it (its drape setting SeamEven, a number of rounds: the Bell Blouse, 20) has its skin weights evened within 5 cm below the seam where its own weights "
			"begin, the yoke's: with the arms up the gathers beside it were crumpled where the arm's weight goes from half to all in 3 cm. 0: as before. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitOwnLast(TEXT("mwh.Outfit.OwnWeightsLast"), 1,
		TEXT("1: a hanging garment that asks for it (UMwhOutfit::Drape, OwnLast: the Bell Blouse) has its own skin weights again where it brings its own, after the steps that smooth a fitted garment's "
			"weights and lock its layers together. 0: as those steps left them (folds of the gathers that touch count as layers: the sleeve took the trunk's weights at the elbow, and in the Run a corner of "
			"it stood out at the bend). Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitPoseCorrectiveOwn(TEXT("mwh.Outfit.PoseCorrectiveOwn"), 1,
		TEXT("1: a hanging garment that brings numbers of its own for the pose correctives (UMwhOutfit::Drape: PosePushMm in place of mwh.Outfit.PoseCorrectiveClearanceMm, under 0: not pushed out of the "
			"body; PoseSmooth in place of mwh.Outfit.PoseCorrectiveSmooth) takes them. 0: as before (the gathers at the Bell Blouse's shoulders, which stand off the arm, were pushed out fold by fold with "
			"the arms up and torn to rags; the arm under its sleeves is not drawn). Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitPoseCorrectiveCoherence(TEXT("mwh.Outfit.PoseCorrectiveCoherence"), 0.75f,
		TEXT("Pose correctives: where the pushes of neighbouring vertices point against each other (an armpit's hollow, between a thin arm's skin and the trunk's) the cloth is pushed "
			"less: the lowest dot product of a vertex's push direction with a pushed neighbour's, from this minus 0.5 (none of the push) to this (all of it). Taken for a thin body only "
			"(AMwhLiveFace::OutfitBodyThinness: the body's weight class), because in a heavy body the pushes there keep its flesh from showing through the cloth. 0: off"));
	TAutoConsoleVariable<int32> CVarOutfitKeepCorrectives(TEXT("mwh.Outfit.KeepCorrectives"), 1, TEXT("A garment fitted again keeps its pose correctives until the new fit's are made (0.6 to 2.4 s "
		"later); 0: it is plain skinned until then, and a raised arm's shoulder and sleeve pop (as before cycle 8)"));
	TAutoConsoleVariable<float> CVarOutfitCorrectiveFadeMs(TEXT("mwh.Outfit.CorrectiveFadeMs"), 250.f, TEXT("A garment's first pose correctives come in over this time (ms; 0: in one frame)"));
	// (default 2: the bit a run has proven. With 15, heavy woman, pairs of layers the pose correctives part by over 2 mm: T-shirt, squat with the arms up 809 to 50; T-shirt, arms
	// overhead 795 to 84; Hoodie, squat 84 to 11. Bits 1 and 8 gain in some poses and lose in others, bit 4 changes nothing measured)
	TAutoConsoleVariable<int32> CVarOutfitStack(TEXT("mwh.Outfit.Stack"), 2,
		TEXT("The layers of a garment's cloth (an outer and an inner sheet, a folded hem, a collar's band) move as one stack, led by its outermost layer (MwhOutfitFit::StackTops). Bits: ")
		TEXT("1 the skin weights (the sheet farther from the skin leads everywhere; before, the lower vertex index did and the leading sheet changed from stack to stack), ")
		TEXT("2 the pose correctives (before, each layer was smoothed for itself), 4 the line of a fold is one of the cloth's rims for the pose correctives (before, a hem ")
		TEXT("between two sheets was drawn back up the sleeve), 8 the lift over the garment worn under it (before, the sheet under went further than the sheet over it, by the ")
		TEXT("gap between them). 0: as before. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitTuckCloth(TEXT("mwh.Outfit.TuckCloth"), 1,
		TEXT("A garment that goes in behind the hem of one over it: its cloth's particles go in with the garment round them (MwhOutfitFit::MoveWith). 0: as before, each by a need of its own ")
		TEXT("(they are 2 to 4 cm apart and find less of the hem than the garment's vertices do: a pleated skirt's stopped up to 1.6 cm short of it, and what is drawn from them stood in ")
		TEXT("front of a hoodie's band). Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitLockAcross(TEXT("mwh.Outfit.LockAcross"), 1,
		TEXT("A garment's layers take one another's skin weights only where they lie across from each other for both of them (MwhOutfitFit::LockLayerWeights). 0: as before (along a folded ")
		TEXT("band the outer sheet took those of its own cloth 1.6 cm further down, by way of the inner sheet: the Hoodie's band turned over beside its seam in the squat, a dark slit). ")
		TEXT("Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitBoundLocked(TEXT("mwh.Outfit.BoundLocked"), 1,
		TEXT("The bound on the skin weights' change along the cloth (mwh.Outfit.StretchBound) holds for the layers as they are locked together: a stack of layers is one point of it ")
		TEXT("(MwhOutfitFit::BoundWeightGradient, Tied). 1: fitted garments; 2: those that hang too. 0: as before, the layers were locked after the bound (a sleeve's rim gave the ")
		TEXT("trunk's seam allowance under it its weights, all on the arm, beside trunk cloth with half of that: a strip of the trunk's cloth came through the T-shirt's sleeve with ")
		TEXT("the arm overhead). Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitLiftEven(TEXT("mwh.Outfit.LiftEven"), 12,
		TEXT("Garments worn together: the moves of the lift over the garment under it are evened over the cloth, this many passes (MwhOutfitFit::EvenLift): every vertex goes as far ")
		TEXT("as the lift takes it, but the way of the cloth round it. Each along the normal of the skin under it, the ways ran into each other in a hollow of the body and the cloth ")
		TEXT("folded: black slits in a top's waist crease over a skirt. Over 0: garments whose lift is one smooth field (mwh.Outfit.LiftMeanMm: tops, trousers); under 0: coats, capes ")
		TEXT("and garments that hang as well, that many passes. 0: not, as before. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitPushEven(TEXT("mwh.Outfit.PushEven"), 0,
		TEXT("mwh.Outfit.SmoothFit 1: the moves of the push out of the body are evened over the cloth, this many passes (MwhOutfitFit::EvenLift, as mwh.Outfit.LiftEven does for the ")
		TEXT("lift over a garment). 0: not, as before. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitFollow(TEXT("mwh.Outfit.Follow"), 2,
	TEXT("Where a garment lies on the one under it, it moves as that one does (MwhOutfitFit::FollowInner). 2: and its weights are bounded and its layers of cloth locked together once more ")
	TEXT("afterwards; 1: without that (a hoodie over a skirt had black slits in the crease of the waist); 0: it does not follow. Read when a garment is fitted"));
TAutoConsoleVariable<float> CVarOutfitPoseCorrectiveCoherenceAll(TEXT("mwh.Outfit.PoseCorrectiveCoherenceAll"), 0.5f,
	TEXT("Pose correctives: how much of mwh.Outfit.PoseCorrectiveCoherence every body gets (0..1; a thin one gets all of it whatever stands here). 0: before, a heavy body's jumper and hoodie ")
	TEXT("crumpled in the armpit with the arms overhead. Read when a garment is fitted"));
TAutoConsoleVariable<int32> CVarOutfitPoseCorrectiveTrace(TEXT("mwh.Outfit.PoseCorrectiveTrace"), 0,
		TEXT("1: a line every second while a garment with pose correctives is worn (UE_RUN MWH_OUTFIT_CORRECTIVE_WRITES): the writes in that second, the game thread's time for "
			"one, and the highest angle of an upper arm from straight down in the trunk's frame"));
	TAutoConsoleVariable<FString> CVarOutfitHideUv(TEXT("mwh.Outfit.HideUv"), TEXT("Shirt/f_:0.890,0.600,0.920,0.780;Hoodie:0.190,0.200,0.230,0.230@up 0.970,0.120,1.000,0.170@up"),
		TEXT("Pieces of a garment that are never drawn: per garment (its name in the wardrobe, and the start of the size names it is for) rectangles (umin,vmin,umax,vmax) of the first UV channel; a UV island "
			"whose box has its centre in one is not drawn (a layer of the garment's cooked shape that lies in front of another one: Docs/CONTENT_ROUND.md, sections 12 and 13). Entries are separated by ';', rectangles of one garment by ' ': Name/SizePrefix:u0,v0,u1,v1 u0,v0,u1,v1; a rectangle ending in @up counts only while an arm is raised (the Hoodie's drawstrings, which stand above the collar then: every size of it has them at one place of the layout). Without /SizePrefix an entry is for every size"));

	// (offline, scripts\groove.py: 45 and 35 edges folded by 45 to 85 degrees across the front of f_med_nrw and f_tal_unw, and a ledge of 1.1 cm; none after 30 rounds within 6 cm, no new ones, the cloth 1.2 cm from the skin at least)
	TAutoConsoleVariable<FString> CVarOutfitEaseUv(TEXT("mwh.Outfit.EaseUv"), TEXT("Shirt/f_:0.770,0.000,0.860,0.450 0.725,0.500,0.755,0.730"),
		TEXT("Creases of a garment's cooked shape that are made round (MwhOutfitFit::EaseCreases), written as mwh.Outfit.HideUv: Name[/SizePrefix]:u0,v0,u1,v1 ...; ... in its UV layout. The women's "
			"Shirt has a sharp groove straight across the belly, 8 cm over its hem. Empty: none (before). Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitTuckSewn(TEXT("mwh.Outfit.TuckSewnMm"), 5.f,
		TEXT("Where mwh.Outfit.HideUv leaves a piece of a garment out, the edge of the cloth that was sewn along it goes on by this much where the piece lay, under what covers it (mm): the women's "
			"Shirt, its strip beside the buttons gone, stood open by a black slit of 1 mm down the front. 0: the edge ends at the seam (before). Read when a garment is fitted"));
	TAutoConsoleVariable<FString> CVarOutfitHangUv(TEXT("mwh.Outfit.HangUv"), TEXT("Hoodie:0.190,0.200,0.230,0.230 0.970,0.120,1.000,0.170"),
		TEXT("Pieces of a garment that hang (MwhOutfitFit::HangUvIslands): per garment, rectangles (umin,vmin,umax,vmax) of the first UV channel, as mwh.Outfit.HideUv names them; a UV island "
			"whose box has its centre in one is turned to point straight down from its end at the rest of the garment and laid on the cloth in front. Default: the Hoodie's two drawstrings, cut standing "
			"straight out of the collar (the old Blueprint hung them with a physics asset of their own). Empty: none. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitCoatOutward(TEXT("mwh.Outfit.CoatOutward"), 1,
		TEXT("1: which way is out of a coat, for a skirt or a dress that is kept inside its cloth (mwh.Outfit.UnderCoatGapMm), is what points away from its middle. 0: its simulation mesh's normals as "
			"they come (before): the Wool Coat's are wound the other way round, and a skirt under it was drawn 5 cm out through its back and its sewn-in shorts in front of it. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitUnderPiece(TEXT("mwh.Outfit.UnderPiece"), 1,
		TEXT("1: a piece sewn in under a hanging garment (the Pleated Skirt's shorts) keeps the garment's own UnderPieceCm off the skin at least (UMwhOutfit::Drape, cm; minus: in it, where the skin "
			"is not drawn). 0: the garment's whole clearance, as before: it came through the skirt over the thighs. Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitHangClearanceMm(TEXT("mwh.Outfit.HangClearanceMm"), 3.f, TEXT("How far in front of the cloth a hanging piece of mwh.Outfit.HangUv lies (mm)"));
	TAutoConsoleVariable<float> CVarOutfitChestBridgeMm(TEXT("mwh.Outfit.ChestBridgeMm"), 50.f,
	TEXT("How wide the cloth between the breasts goes with both of them (mm; MwhOutfitFit::BridgeWeights; 0: as the skin under it, each side with its own). Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitWeldSeams(TEXT("mwh.Outfit.WeldSeams"), 1,
		TEXT("1: the vertices that share a place in a garment's cooked shape (the two sides of a texture seam or of a hard edge) get one position, one set of skin weights and one pose "
			"corrective (MwhOutfitFit::WeldPlaces), so a hem or a waistband shows no hairline slit in a pose; 0: each vertex by itself, as before (to compare). The legacy garments and our "
			"own two; the Creator's garment stays as its graph makes it. Read when a garment is fitted: wear it again after a change"));
TAutoConsoleVariable<int32> CVarOutfitRefitClothMap(TEXT("mwh.Outfit.RefitClothMap"), 1,
		TEXT("1: where each render vertex of a garment's cloth lies on its simulation mesh is worked out for the fitted shapes (MwhOutfitFit::RefitClothMapping), so the garment at rest is drawn as "
			"fitted; 0: as cooked (tests)"));
	TAutoConsoleVariable<int32> CVarOutfitSmoothMapping(TEXT("mwh.Cloth.SmoothMapping"), 1,
		TEXT("1: a garment whose vertices are mapped to several triangles of its cloth each is drawn from all of them, weighted: a smooth surface over a coarse simulation. 0: each vertex from its own "
			"triangle alone, as before: folds in flat facets with saw teeth (read when a garment is fitted)"));
	TAutoConsoleVariable<int32> CVarOutfitOwnTriangles(TEXT("mwh.Cloth.OwnTriangles"), 1,
		TEXT("1: cloth that lies over itself (pleats, a coat's vent) is drawn from the simulation triangles its bake names, each vertex from its own layer's (UMwhOutfitSizeData::ClothTriangles). 0: from the "
			"nearest one, as the engine binds it (read when a garment is fitted)"));
	TAutoConsoleVariable<int32> CVarOutfitHangCloth(TEXT("mwh.Outfit.HangCloth"), 1,
		TEXT("1: the garment's cloth particles of a hanging piece (mwh.Outfit.HangUv: the Hoodie's drawstrings, which its simulation mesh has) hang with it, and the piece is drawn from "
			"the cloth, free to swing (mwh.Cloth.HangSwing); 0: the piece is drawn skinned, still (cycle 7's quick fixes). Read when a garment is fitted"));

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

	TAutoConsoleVariable<float> CVarOutfitSkinShrinkMm(TEXT("mwh.Outfit.SkinShrinkMm"), -1.f,
		TEXT("How far the skin a legacy garment's hidden-face map neither keeps whole nor culls is drawn in under the cloth, at most (mm; the skin material's HideMaskMaxShrinkDistance: "
			"the ring of skin under a hem or a cuff, and the underarm's kept skin). Under 0 (the default): the distance the garment's data has, 8, and 16 under a T-shirt"));

	TAutoConsoleVariable<float> CVarOutfitBareWaistMm(TEXT("mwh.Outfit.BareWaistMm"), 30.f,
		TEXT("Trousers that hang (the Palazzo Trousers), worn without a top: the skin under them is drawn in this far (mm) instead of 8. In a squat the belly folds over the seam of the waistband, and a "
			"centimetre of it came out under the button on an average woman and man (at 20 a dot was left, at 30 none). With a top on, the hem covers the place, and the skin in its sleeves would be drawn "
			"in as well; with bare toes under a strap those turn inside out. 0: as before"));
	TAutoConsoleVariable<float> CVarOutfitSkinInOwn(TEXT("mwh.Outfit.SkinInOwn"), 1.f,
		TEXT("A hanging garment that asks for it (UMwhOutfit::Drape, SkinIn, cm: the Swing Dress) has the skin that its hidden-face map neither keeps whole nor culls drawn in that far instead of 0.8 cm: "
			"this times what it asks for. 0: before (in the deep bend the cloth lies up to a centimetre in the thigh's knob, and a spot of its skin stood out of the dress). Read when a garment is shown"));

	/** A hanging garment's own value of a setting, or the one tried in its place (mwh.Cloth.Drape.Try, whose variable lives with the simulation's settings), or 0 */
	float DrapeOrTried(const UMwhOutfit* Outfit, const TCHAR* Name)
	{
		if (!Outfit || !Outfit->bDrapes)
		{
			return 0.f;
		}
		static const IConsoleVariable* const Try = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Cloth.Drape.Try"));
		float Value = 0.f;
		if (Try && FParse::Value(*Try->GetString(), *(FString(Name) + TEXT("=")), Value))
		{
			return Value;
		}
		const float* Own = Outfit->Drape.Find(Name);
		return Own ? *Own : 0.f;
	}

	TAutoConsoleVariable<int32> CVarOutfitTuck(TEXT("mwh.Outfit.Tuck"), 1,
		TEXT("Garments worn together: a garment is kept inside the ones worn over it (a bottom under a top, shoes under a bottom: MwhOutfitFit::TuckUnder); 0: each "
			"is fitted on its own (a waistband stands out through a top's hem). Read when a garment is fitted"));
	// (10 and 1. Cycle 6 had 12 and -10, the inner garment up to a centimetre in the body: the Slacks' waistband sank into the skin that stays at the Shirt's hem, and a band of bare
	// skin with a torn edge showed there. What is well under the outer garment is not drawn now, the outer one is lifted over the rest, and its cloth stops at it. Fix round 1 had 6:
	// a corner of the Cargo Pants' pocket came through the T-shirt's hem at the hip in the A pose, on Ada)
	TAutoConsoleVariable<int32> CVarOutfitHoldTogether(TEXT("mwh.Outfit.HoldTogether"), 1, TEXT("After a body slider the garments come back in one frame, all fitted; 0: each as soon as its own "
		"fit is in (the trousers first, then the top, as before cycle 8)"));
	TAutoConsoleVariable<int32> CVarOutfitCoverSwinging(TEXT("mwh.Outfit.CoverSwinging"), 0, TEXT("1: what lies under the free part of a skirt or a dress is not drawn either, and is missing when "
		"the hem swings up (as before cycle 8). Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitRefitSame(TEXT("mwh.Outfit.RefitSame"), 0, TEXT("1: a change of the face or the body fits every garment again even where nothing it is fitted to "
		"has changed, and starts its cloth again (as before cycle 8)"));
	TAutoConsoleVariable<float> CVarOutfitTuckOwn(TEXT("mwh.Outfit.TuckOwn"), 1.f,
	TEXT("A garment's own addition to mwh.Outfit.TuckMarginMm (UMwhOutfit::Drape, TuckMore, mm) times this; 0: none (the waistband of the Palazzo Trousers came through the back of a man's T-shirt)"));
TAutoConsoleVariable<float> CVarOutfitTuckMarginMm(TEXT("mwh.Outfit.TuckMarginMm"), 10.f, TEXT("How far inside the garment over it a garment is kept (mm)"));
	TAutoConsoleVariable<float> CVarOutfitTuckSlope(TEXT("mwh.Outfit.TuckSlope"), 0.45f, TEXT("A garment kept inside the one over it: how much less the cloth goes in per centimetre away from "
		"where it has to (cm; over 2 cm at least). 0: over 2 cm whatever the move (a skirt had a ledge of up to 5.8 cm at a top's hem). Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitTuckReachMm(TEXT("mwh.Outfit.TuckReachMm"), 140.f, TEXT("A skirt, a dress or wide trousers under a top: cloth up to this far off the skin goes in behind "
		"the top's cloth, cloth further out only goes along with it (mm). Under a heavy man's belly a skirt hangs 7 to 12 cm off his thighs. 60: as before. Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitTuckFloorMm(TEXT("mwh.Outfit.TuckFloorMm"), 1.f, TEXT("... never nearer the skin than this (mm; negative: into the body)"));
	TAutoConsoleVariable<float> CVarOutfitPressUnderMm(TEXT("mwh.Outfit.PressUnderMm"), 25.f, TEXT("Trousers under a dress (a garment that has the skin drawn in, UMwhOutfit::Drape, SkinIn) are pressed in this far at most where it covers them "
		"(mm; MwhOutfitFit::PressUnder; none within 3 cm of what it leaves open, all of it from 10 cm on). 0: not (before: jeans, yoga pants and shorts stood through the Swing Dress on the hips, up "
		"to 280 cm2 in a deep bend). Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitPressUnderTopMm(TEXT("mwh.Outfit.PressUnderTopMm"), 10.f, TEXT("... and under another top that hangs, a blouse, this far (mm): it ends on the hips and goes up with "
		"the arms, so the step must not be seen. 0: not (jeans and slacks stood through the Bell Blouse's hem in a deep bend, 25 to 29 cm2, 6 mm). Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitPushSlope(TEXT("mwh.Outfit.PushSlope"), 0.45f,
		TEXT("How fast the push of a garment off the skin falls off to the cloth round it (cm per cm; MwhOutfitFit::SmoothPush); 0: each vertex by its own need (dents and slits)"));
	TAutoConsoleVariable<int32> CVarOutfitSmoothFit(TEXT("mwh.Outfit.SmoothFit"), 1,
		TEXT("1: a garment is lifted off the skin by one smooth field that is nowhere less than a vertex needs (MwhOutfitFit::PushSmooth); 0: each vertex by its own need and "
			"SmoothPush's cone round it, as before cycle 8 (pads on a T-shirt's shoulders, waves down its sides). Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitLiftFallMm(TEXT("mwh.Outfit.LiftFallMm"), 30.f,
		TEXT("mwh.Outfit.SmoothFit: how far from where it is needed the lift falls to about a third (mm). Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitLiftRounds(TEXT("mwh.Outfit.LiftRounds"), 2,
		TEXT("mwh.Outfit.SmoothFit: how often a garment is measured and lifted; the second time the vertices that needed a lift or were carried far get what they still "
			"lack, each by LiftSecondCapMm at most. 1: once. Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitLiftSecondCapMm(TEXT("mwh.Outfit.LiftSecondCapMm"), 3.f,
		TEXT("mwh.Outfit.SmoothFit: the most the second round lifts a vertex (mm). 1000: no limit, as the first build of it was (a sleeve's vertex in the armpit went "
			"6.7 cm, off the arm and off the trunk again). Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitLiftSweeps(TEXT("mwh.Outfit.LiftSweeps"), 12,
		TEXT("mwh.Outfit.SmoothFit: the most sweeps of the lift's solve over the vertices it reaches (24 in the first build of it: the same waves and clearance to "
			"0.03 mm on a T-shirt and a sweater, twice the time). Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitCapNormal(TEXT("mwh.Outfit.CapNormal"), 0.3f,
		TEXT("mwh.Outfit.SmoothFit: a vertex inside the skin whose sheet crosses the skin (the cloth's normal against the skin's normal under this) is not lifted: the "
			"sheets that close a garment's neck, hem and cuffs stay in the body as their maker put them, and the hem round them is not carried out with them. "
			"-2: every vertex is lifted, as before. Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitCapWhole(TEXT("mwh.Outfit.CapWhole"), 0.7f,
		TEXT("mwh.Outfit.CapNormal: a vertex inside the skin that faces between the two is lifted by a part of its need, from this on by all of it. 0.3 (not over CapNormal): a step "
			"there; a few vertices of a cuff's fold just over it took the heavy woman's whole cuff 1.4 cm off the arm. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitSizeByShape(TEXT("mwh.Outfit.SizeByShape"), 1,
		TEXT("A legacy garment's size for a body. 1: the size whose body has this body's shape, whatever its height (what one scale and one move of the size's body leave of "
			"the distances at the outfit's descriptor vertices): the resizing does a scale exactly, and a girth or a bust it has to make up is where the cloth goes wrong. "
			"0: the plain distances, as before: the nearest in height first, a tall slim woman in the tall heavy man's sweater, 4.4 cm of girth taken in and the sleeve "
			"1.1 cm off the arm's middle. On a fixed body type the pick by shape stays with the type's sex: where the nearest shape is the other sex's size (another cut: "
			"a thin man in the women's slacks, waves of 1.25 mm where the men's leave 0.76), the nearest shape of its own sex is taken, unless that is over mwh.Outfit.SizeOwnSex times as far "
			"off (a heavy woman keeps the short heavy man's shirt). 2: the nearest shape whatever its sex. Read when a size is picked (a garment put on, the body changed)"));
	TAutoConsoleVariable<float> CVarOutfitSizeOwnSex(TEXT("mwh.Outfit.SizeOwnSex"), 1.3f,
		TEXT("mwh.Outfit.SizeByShape 1 on a fixed body type: a size of the other sex is taken only where the nearest one of its own is over this many times as far off in shape. "
			"Read when a size is picked"));
	TAutoConsoleVariable<int32> CVarOutfitKeepStages(TEXT("mwh.Outfit.KeepStages"), 0,
		TEXT("1: a fit keeps LOD 0 as the RBF left it and as each of the two pushes makes it from there (mwh.Outfit.SmoothFit 1 and 0), and mwh.outfitdump writes them as "
			"<name>_st_rbf.bin, _st_pushnew.bin and _st_pushold.bin: the fit's steps can be compared from one fit. With SmoothFit 1 the old push "
			"is the one of before cycle 8, with its extra clearances of 10 and 25 mm whatever they are set to. Read when a garment is fitted"));
	/** mwh.Outfit.KeepStages: the shapes the last fit of each layer kept (the layer's index, then each stage's name and LOD 0), for mwh.outfitdump. Game thread only */
	TMap<int32, TArray<TPair<FString, TArray<FVector3f>>>> OutfitStagesByLayer;
	TAutoConsoleVariable<int32> CVarOutfitTaut(TEXT("mwh.Outfit.Taut"), 60,
		TEXT("Turns that draw the fitted part of a hanging garment out of its hollows, taut from one support to the next (MwhOutfitFit::LieOnBody; garments that ask for it: UMwhOutfit::bTaut); 0: it follows the body as it was pushed off it"));
	TAutoConsoleVariable<float> CVarOutfitStiffParts(TEXT("mwh.Outfit.StiffPartsCm"), 2.2f,
		TEXT("A fitted garment's parts no longer than this (cm: buttons, studs, eyelets) move in one piece, as the vertex of the cloth they sit on (MwhOutfitFit::StiffPartsOf): its weights, its "
			"triangle of the simulated cloth, its pose corrections. 0: each vertex by itself, as before: a shirt's button stood in two halves. Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitRideLiftMm(TEXT("mwh.Outfit.RideLiftMm"), 0.8f,
		TEXT("What lies on a hanging garment's cloth (mwh.Outfit.RideOnSheet: the bindings) lies this much further outside it than it was cut (mm; its inner side stays): cut half a millimetre off, the "
			"cloth of a bent armhole came through a tenth of the binding, a frayed edge. 0: as cut. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitRideOnSheet(TEXT("mwh.Outfit.RideOnSheet"), 2,
		TEXT("1: what lies on a hanging garment's cloth (its bindings) is fitted with the cloth right under it (MwhOutfitFit::RideOnSheet; garments that ask for UMwhOutfit::bTaut or EdgeGapCm); 0: on its own, as before. "
			"2: and skins as that cloth does (MwhOutfitFit::RideWeights): with the arms up the armholes' bindings of the Swing Dress stood up to 4.6 cm off its edge"));
	TAutoConsoleVariable<float> CVarOutfitEdgeLie(TEXT("mwh.Outfit.EdgeLie"), 1.f,
		TEXT("The open edges of a hanging garment lie this many times UMwhOutfit::EdgeGapCm off the skin; 0: they keep the garment's whole clearance"));
	TAutoConsoleVariable<float> CVarOutfitLiftMm(TEXT("mwh.Outfit.LiftMm"), 8.f,
		TEXT("Garments worn together: a garment is lifted this far over the ones under it where it lies nearer (mm; 16 at most in all; MwhOutfitFit::LiftOver); 0: not"));
	TAutoConsoleVariable<int32> CVarOutfitLiftOffCloth(TEXT("mwh.Outfit.LiftOffCloth"), 3,
		TEXT("Over 0: a top is lifted over the garment under it by that garment's own surface too, not only along the skin's normal: under a heavy man's belly the skin faces down, and the front of a "
			"skirt or of wide trousers stood 1 to 3 cm in front of the lowest 2 cm of a sweater's band, standing as in motion. Its cloth stops at that surface as well. This many lifts, each from "
			"where the last one left the cloth (one alone left half of it). 0: by the skin alone, as before. Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitLiftRoundsMm(TEXT("mwh.Outfit.LiftRoundsMm"), 35.f,
		TEXT("How far all the lifts of mwh.Outfit.LiftOffCloth together take a vertex of a top at most (mm; each by itself 35 at most); for the rest the garment under it goes in (TuckReachMm). "
			"0: no limit, as before (a hoodie's hem went out by up to 96 over a skirt and stood under a heavy belly like a shelf). Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitTopWaits(TEXT("mwh.Outfit.TopWaits"), 1,
		TEXT("1: a new top whose lift over a skirt or wide trousers was stopped (LiftRoundsMm) comes on together with their next fit, behind its hem: until that was in they stood up to 9 cm in front "
			"of it. After a body slider the clothes come back with that fit too. 0: at once"));
	TAutoConsoleVariable<float> CVarOutfitLiftHangMm(TEXT("mwh.Outfit.LiftHangMm"), 5.f,
		TEXT("A top is lifted this much further (mm) over a bottom that hangs from its own cloth: near the top's hem the pleats of a skirt are drawn 5 to 15 mm outside of their fitted shape. "
			"Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitLiftSpreadMm(TEXT("mwh.Outfit.LiftSpreadMm"), 40.f,
		TEXT("Garments worn together: how far round a vertex that is lifted over the garments under it the cloth goes out with it (mm; MwhOutfitFit::LiftOver): a coat or a "
			"cape and a garment that hangs, and every garment when mwh.Outfit.LiftMeanMm is 0. Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitLiftMeanMm(TEXT("mwh.Outfit.LiftMeanMm"), 60.f,
		TEXT("A top over trousers, trousers over shoes: the lift over the garment under it is one smooth field, averaged over this (mm; MwhOutfitFit::LiftOver): held for half of "
			"it round where it is needed, then falling over twice of it. Garments that hang (a wide sleeve is as near the hip as the waist is), a coat and a cape keep "
			"the cone of mwh.Outfit.LiftSpreadMm. 0: the cone of mwh.Outfit.LiftSpreadMm, as before cycle 8: a ledge 4 cm over the waistband, the T-shirt's "
			"waist in waves of 1.6 mm where this leaves 0.5. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitOneSheet(TEXT("mwh.Outfit.OneSheet"), 1,
		TEXT("1: the inner sheet of a top's or trousers' cloth is drawn from the simulation's outer sheet, as deep under it as it was fitted (MwhOutfitFit::OuterSheet). The two sheets "
			"do not know each other in the simulation. 0: each from its own, as before cycle 8: the T-shirt's inner one stood out through the outer one at the hips and the belly, "
			"up to 0.8 cm, with a level edge 8 cm over the hem. The skinned ring of the sheet that closes the T-shirt off there goes with the cloth too. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitLiftOwn(TEXT("mwh.Outfit.LiftOwn"), 1,
		TEXT("1: a garment that asks for another lift over the ones under it than mwh.Outfit.LiftMm has it (LiftMm among its drape settings: the Wool Coat, whose sleeve stood out like padding "
			"as far as the T-shirt's sleeve went under it and stepped in there; what lies deep in a coat's sleeve is not drawn). 0: as before"));
	TAutoConsoleVariable<float> CVarOutfitLiftSleeves(TEXT("mwh.Outfit.LiftSleeves"), -1.f,
		TEXT("Garments worn together: how much of the lift over the garments under it a garment's sleeves take (0 to 1); what is under them is pressed to the arm instead (TuckMarginMm). "
			"-1: only for a garment that asks for it, as much as it asks (LiftSleeves among its drape settings: the Wool Coat, whose upper sleeve was blown up by up to 1.4 cm over a T-shirt's "
			"loose sleeve and stepped in where that ends); 1: all of it, for every garment (as before)"));
	TAutoConsoleVariable<float> CVarOutfitEvenFit(TEXT("mwh.Outfit.EvenFitCm"), -1.f,
		TEXT("How far round each vertex of a fitted garment (cm) the way the fit moved it is evened out: over a T-shirt each vertex is lifted by its own need, which left dents and lumps beside a coat's "
			"armhole. -1: only for a garment that asks for it, as far as it asks (EvenFit among its drape settings: the Wool Coat, 3). 0: not (read when a garment is fitted)"));
	TAutoConsoleVariable<float> CVarOutfitLiftTogether(TEXT("mwh.Outfit.LiftTogetherCm"), -1.f,
		TEXT("Garments worn together: a garment's own layers that lie within this of each other (its cloth, a lining, a facing; cm) are lifted over the garment under it together, as far and the "
			"same way as the one of them that goes furthest. -1: only for a garment that asks for it, by as much as it asks (LiftTogether among its drape settings: the Hooded Cape, whose "
			"lining came up through the cloth all round the neckline); 0: for none, every vertex by its own need (as before); over 0: for every garment"));
	TAutoConsoleVariable<float> CVarOutfitRoomSideMm(TEXT("mwh.Outfit.RoomSideMm"), 45.f,
		TEXT("Garments worn together: a cloth particle of the outer garment stops at the outermost point of the one under it within this of its line along the body's normal (mm; "
			"MwhOutfitFit::RoomUnder; 15 before: a pocket's edge between the T-shirt's particles came through its hem)"));
	TAutoConsoleVariable<int32> CVarOutfitFitWhileFetching(TEXT("mwh.Outfit.FitWhileFetching"), 1,
		TEXT("1: after a change of the body that needs another size of a garment, the garment is fitted to the body in the size it has while the other size is downloaded; "
			"0: it stays hidden after a drag (the skin in Clay), or in its old shape, until the other size is in"));
	TAutoConsoleVariable<float> CVarOutfitCoverMm(TEXT("mwh.Outfit.CoverMm"), 45.f,
		TEXT("Garments worn together: what of a garment lies further than this inside the edge of the one over it is not drawn while the arms are down (mm; MwhOutfitFit::CoveredDeep); 0: all of it is"));
	TAutoConsoleVariable<float> CVarOutfitCollarRide(TEXT("mwh.Outfit.CollarRide"), 0.6f,
		TEXT("How much of the skin's weights a top's cloth takes where it lies on the neck (MwhOutfitFit::RideOnNeck): a T-shirt's band had a quarter of the throat's share of the neck's bones and "
			"the throat came through it in the Walk. 0: none, as before. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitEvenWeights(TEXT("mwh.Outfit.EvenWeights"), 3,
		TEXT("Trousers and skirts without pleats: where the weights a fitted garment has from the skin change by more than 0.15 a centimetre, so many half steps to the neighbours' mean "
			"(MwhOutfitFit::EvenWeights): the Palazzo Trousers had a sharp pucker on the thigh in the twist. 0: as they come. Read when a garment is fitted"));
	// (offline on dumps, new folds over 60 degrees within 9 cm of the ends: Sweater with the arms up 24 -> 0, Hoodie 49 -> 5, arms out 41 -> 2, Jeans in the squat 6 -> 0; the wrist's skin
	// comes through as often as before, no deeper)
	TAutoConsoleVariable<int32> CVarOutfitEvenEnds(TEXT("mwh.Outfit.EvenEnds"), 12,
		TEXT("The last 6 cm of a long sleeve or trouser leg (fading out 4 cm higher): so many half steps of its weights to the neighbours' mean (MwhOutfitFit::ShareOfLimbEnds, EvenWeights). A cuff is "
			"a stiff ring, and wrist, hand and forearm twists shared it out all round: it cracked into dark marks with the arms up. 0: as they come (before). Read when a garment is fitted"));
	// (offline on dumps of the Run and of the arms up, folds over 60 degrees in the Shirt's cuffs: 98 -> 41, 48 -> 13, 89 -> 42; Hoodie and Sweater stay at 0 to 2)
	TAutoConsoleVariable<int32> CVarOutfitEvenEndsAgain(TEXT("mwh.Outfit.EvenEndsAgain"), 3,
		TEXT("mwh.Outfit.EvenEnds: so many more half steps after the cloth's layers were locked together again. The lock gives each place of the inner sheet the weights of the outer one over it, "
			"and at the lapped slit of a buttoned cuff neighbours found partners on two different flaps: the slit crumpled into nicks in the Run. 0: before. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitCoverFromHem(TEXT("mwh.Outfit.CoverFromHem"), 1,
		TEXT("1: mwh.Outfit.CoverMm is measured from the edge of the garment over it; 0: from the inner garment's own next vertex outside, up to 5 cm further out, which left nothing of a "
			"waistband under a shirt whose hem reaches just over it: a hole when the hem rose in the Walk. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarOutfitUntwist(TEXT("mwh.Outfit.Untwist"), 1,
	TEXT("1: triangles of a hanging garment (a coat, a dress, a skirt) that its fit to the body turned over, at the armpits and behind, are turned back by smoothing its moves round them "
		"(MwhOutfitFit::Untwist). 0: they stay, dark specks in the cloth"));
TAutoConsoleVariable<float> CVarOutfitSleeveGrowth(TEXT("mwh.Outfit.SleeveGrowth"), -1.f,
		TEXT("A coat's sleeves and the cloth under the arms keep the coat's own weights however near the garment under it lies (over the shoulder it follows that one), and the weights are smoothed there until no edge grows "
			"more than this many times in a pose. -1: as the garment asks (UMwhOutfit::SleeveGrowth); 0: they follow the garment under it, a sleeve's underside its trunk, and fold with "
			"the arms up. Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitCoatCoverMm(TEXT("mwh.Outfit.CoatCoverMm"), 30.f,
		TEXT("Garments worn under a coat: what lies further than this in from the coat's open edges, less how far they swing open, is never drawn (mm; MwhOutfitFit::UnderShell); 0: as "
			 "under a closed garment only"));
	TAutoConsoleVariable<int32> CVarOutfitUnderCoatForearm(TEXT("mwh.Outfit.UnderCoatForearm"), -1,
		TEXT("Under a coat with sleeves a garment's own sleeves are not drawn from the elbow on, though the coat's cuff ends beside them: a wide sleeve's hem stood round the wrist as a hoop with "
			"nothing above it. -1: as the garment asks (UMwhOutfit::Drape, UnderCoatForearm: the Bell Blouse); 0: drawn where the coat's edge is near, as before; 1: of every hanging garment not drawn. "
			"Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarOutfitUnderCoatGapMm(TEXT("mwh.Outfit.UnderCoatGapMm"), 12.f,
		TEXT("A skirt or a dress worn under a coat is kept this far inside the coat's cloth at rest (mm; MwhOutfitFit::TuckUnderHanging); 0: it hangs as it does without the coat"));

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
		// (8 until cycle 6, set before the hidden-face maps cull the skin under a garment: 3 with the maps, and the shoulder's top without the mobile extra,
		// take the garment's shoulder from 2.0 to 0.7 cm off the skin (median) and its tight parts from 1.0 to 0.6 cm with no skin through it idle, in a run
		// or with the arms raised on the bodies of the check; Docs/CYCLE6.md, Wardrobe and cloth)
		TAutoConsoleVariable<float> CVarPoseMarginMm(TEXT("mwh.Outfit.PoseMarginMm"), 3.f,
			TEXT("Added to a legacy garment's clearance (mm; Docs/CYCLE6.md, Wardrobe and cloth)"));
		// (10 until cycle 8, and MixedExtraMm 25: with SmoothPush's cone round them they stood a T-shirt's shoulder 2.4 cm off the skin where the RBF had left it at 0.9, the pads
		// and lumps of its shoulders. The skin under a garment is culled since cycle 6 and a raised arm's sleeve has its correctives since cycle 7: on Ada the patch gate counts
		// no skin with both at 0, in the Idle, the Run and the Body ROM)
		TAutoConsoleVariable<float> CVarMobileExtraMm(TEXT("mwh.Outfit.MobileExtraMm"), 0.f,
			TEXT("More clearance (mm) where the body's skin is skinned to the shoulder and the arm, times its share of those bones' weights (10 before cycle 8: padded shoulders)"));
		TAutoConsoleVariable<float> CVarMobileChest(TEXT("mwh.Outfit.MobileChest"), 0.f,
			TEXT("How much of mwh.Outfit.MobileExtraMm the skin of the breasts' and the shoulder blades' bones takes too (0..1). They are named clavicle_ like the shoulder's and took all of it "
				"until cycle 8: a top stood up to 6 mm further off the chest than meant. Read when a garment is fitted"));
		TAutoConsoleVariable<float> CVarMobileUpFrom(TEXT("mwh.Outfit.MobileUpFrom"), 0.4f,
			TEXT("The mobile bones' extra clearance fades out where the body's normal points up, from this Z of the normal (0.3 above it: none); above 1: everywhere"));
		TAutoConsoleVariable<float> CVarMixedExtraMm(TEXT("mwh.Outfit.MixedExtraMm"), 0.f,
			TEXT("More clearance (mm) where the arm's and the torso's bones share the body's skin (the armpit, the chest's side; 25 before cycle 8: padded shoulders and sleeves)"));
		/** (cycle 5's constants, console variables again for cycle 6's tuning: Docs/CYCLE6.md) */
		inline float PoseMarginMmNow() { return CVarPoseMarginMm.GetValueOnGameThread(); }
		/** More clearance (mm) where the body's skin is skinned to the shoulder and the arm (the armpit, the chest's side, the upper arm), times its share of
		 *  those bones' weights: with the arms raised the skin there moves out of its neutral shape the most, and a top showed it through as holes */
		inline float MobileExtraMmNow() { return CVarMobileExtraMm.GetValueOnGameThread(); }
		/** More clearance (mm) where the arm's and the torso's bones share the body's skin (the armpit, the chest's side: MwhOutfitFit::FMixedClearance). With
		 *  the arms raised the skin there bulges out through a garment cut and weighted for another body, a patch of the printed underwear or of skin the size of
		 *  a palm (Docs/CONTENT_ROUND.md, fix7); a share of the mobile bones' own on the whole upper arm gave puffed sleeves, and the clavicle's shoulder pads */
		inline float MixedExtraMmNow() { return CVarMixedExtraMm.GetValueOnGameThread(); }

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
		/** ... and how far the left and the right arm's, and clavicle's, part (the legs': mwh.Outfit.StretchSidesCm) */
		constexpr float StretchArmSidesCm = 60.f;
		constexpr float StretchClavSidesCm = 20.f;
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

	TAutoConsoleVariable<int32> CVarOutfitBackAfterAllFits(TEXT("mwh.Outfit.BackAfterAllFits"), 0,
		TEXT("The garments a body slider hid come back: 0: when each has been fitted to the new body once; 1: when no garment is to be fitted again (later by the fits of the garments under a changed one)"));
	TAutoConsoleVariable<int32> CVarCardsWaitForAtlas(TEXT("mwh.Hair.CardsWaitForAtlas"), 1,
		TEXT("Hair cards on: 1: a new style takes the place of the one worn once its card textures are in at full resolution; 0: at once (ragged for some frames)"));
	TAutoConsoleVariable<int32> CVarPickKeepsFailures(TEXT("mwh.Wardrobe.PickKeepsFailures"), 1,
		TEXT("A new pick beside a piece that could not be loaded: 1: the message and the Retry go only for what the pick takes the place of (another hair leaves the missing shoes' message); 0: any pick clears them all"));
	TAutoConsoleVariable<FString> CVarTestFailLoad(TEXT("mwh.Test.FailLoad"), TEXT(""),
		TEXT("Checks: a groom or outfit whose name contains this text (or 'body', or 'preset': a preset's own asset) loads as if its download had failed; none: off"));
	TAutoConsoleVariable<int32> CVarTestTexturesMs(TEXT("mwh.Test.TexturesMs"), 0,
		TEXT("Checks: a garment's textures count as in no sooner than this after its size is (ms), as with a slow download; 0: off"));

	/** The resize graph's TransferSkinWeights keeps this many influences (its MaxNumInfluences, Eight) */
	constexpr int32 TransferInfluences = 8;
	/** The bits of a garment triangle in FMwhOutfitFitResult::HiddenSides: never drawn, and not drawn while the left (bit 0) or the right (bit 1) arm is raised */
	constexpr uint8 HiddenAlways = 0x80;
	constexpr uint8 HiddenWhileAnArmIsUp = 0x03;
	/** Not drawn while no arm is raised past the angle the skin's cull opens at: under another garment, whose hem rises with the arms */
	constexpr uint8 HiddenWhileArmsAreDown = 0x40;
	/** Not drawn in any pose while the garments over it that it was cut for are on screen: deep under a coat */
	constexpr uint8 HiddenUnderCoat = 0x20;
	/** The most a garment is lifted over the ones under it (cm) */
	constexpr float LiftMostCm = 1.6f;
	/** A garment skins as the one under it where the two lie nearer than FollowNearCm, as itself from FollowFarCm on, over FollowFadeCm round the inner one's edge */
	constexpr float FollowNearCm = 2.f;
	constexpr float FollowFarCm = 5.f;
	constexpr float FollowFadeCm = 7.f;
	/** The most passes of the bound round a coat's armholes (UMwhOutfit::SleeveGrowth) */
	constexpr int32 SleevePasses = 100;
	/** How far from a garment (its box, cm) another garment, and the face, can still change its fit: the farthest any step of the fit looks for the other garments' vertices is 8 cm,
	 *  under a coat 14 cm (MwhOutfitFit::TuckUnderHanging) */
	constexpr float GarmentsReachCm = 16.f;
	constexpr float FaceReachCm = 4.f;
	/** What the samples and the face may move by and the fit stays (cm) */
	constexpr float SamplesStayCm = 0.005f;
	constexpr float FaceStayCm = 0.02f;

	/** Garments' vertices near Box as one number, added to Hash (FNV-1a over the bits; HashOfNoGarment: none) */
	constexpr uint32 HashOfNoGarment = 2166136261u;
	uint32 HashGarmentNear(uint32 Hash, TConstArrayView<FVector3f> Vertices, const FBox3f& Box)
	{
		const FBox3f Reach = Box.ExpandBy(GarmentsReachCm);
		for (const FVector3f& V : Vertices)
		{
			if (Reach.IsInsideOrOn(V))
			{
				Hash = (Hash ^ FMath::AsUInt(V.X)) * 16777619u;
				Hash = (Hash ^ FMath::AsUInt(V.Y)) * 16777619u;
				Hash = (Hash ^ FMath::AsUInt(V.Z)) * 16777619u;
			}
		}
		return Hash;
	}

	bool AllStay(TConstArrayView<FVector3f> Before, TConstArrayView<FVector3f> Now, float Cm)
	{
		bool bStay = Before.Num() == Now.Num();
		for (int32 Index = 0; bStay && Index < Before.Num(); ++Index)
		{
			bStay = FVector3f::DistSquared(Before[Index], Now[Index]) <= Cm * Cm;
		}
		return bStay;
	}

	/** The values of the garments' and the cloth's console variables as one number (they are read when a garment is fitted: a changed one makes a new fit) */
	uint32 HashOutfitVariables()
	{
		static TArray<const IConsoleVariable*> Variables;
		if (Variables.IsEmpty())
		{
			for (const TCHAR* Prefix : { TEXT("mwh.Outfit."), TEXT("mwh.Cloth.") })
			{
				IConsoleManager::Get().ForEachConsoleObjectThatStartsWith(FConsoleObjectVisitor::CreateLambda([](const TCHAR*, IConsoleObject* Object)
					{
						if (const IConsoleVariable* Variable = Object->AsVariable())
						{
							Variables.Add(Variable);
						}
					}), Prefix);
			}
		}
		uint32 Hash = 0;
		for (const IConsoleVariable* Variable : Variables)
		{
			Hash = HashCombine(Hash, GetTypeHash(Variable->GetString()));
		}
		return Hash;
	}

	/** The longest an outfit waits for its textures before it shows anyway (a texture pool too small for all of them) */
	constexpr double TextureWaitSeconds = 20.0;
	/** ... and a new top for the fit of the bottom under it (AMwhLiveFace::WaitsForBottom) */
	constexpr double BottomWaitSeconds = 3.0;
	/** Trousers pressed in by this much (cm) more than what lies over them asks for are not shown so (AMwhLiveFace::IsBottomPressedTooFar) */
	constexpr float PressedSeenCm = 0.3f;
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
	/** Prepare: after all that is worn, before the body fetched ahead (WarmBody: 20) */
	constexpr int32 PreparePrefetchPriority = 10;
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

	/** What a material has for a parameter */
	bool ReadMaterialValue(const UMaterialInterface& Material, const FMwhMaterialParam& Param, FMwhParamValue& Out)
	{
		if (Param.Type == EMwhMaterialParamType::Vector)
		{
			return Material.GetVectorParameterValue(Param.MaterialParam, Out.Color);
		}
		if (Param.Type == EMwhMaterialParamType::Texture)
		{
			UTexture* Texture = nullptr;
			const bool bFound = Material.GetTextureParameterValue(Param.MaterialParam, Texture);
			Out.Texture = FSoftObjectPath(Texture);
			return bFound;
		}
		return Material.GetScalarParameterValue(Param.MaterialParam, Out.Scalar);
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

	void SetFabricDetail(const AActor& Actor)
	{
		const float Wanted = CVarOutfitFabricDetail.GetValueOnGameThread();
		Actor.ForEachComponent<USkeletalMeshComponent>(false, [Wanted](USkeletalMeshComponent* Component) {
			for (int32 Index = 0; Index < Component->GetNumMaterials(); ++Index)
			{
				UMaterialInstanceDynamic* Mid = Cast<UMaterialInstanceDynamic>(Component->GetMaterial(Index));
				float Now = 1.f;
				if (Mid && Mid->GetScalarParameterValue(FHashedMaterialParameterInfo(TEXT("FabricDetail")), Now) && Now != Wanted)
				{
					Mid->SetScalarParameterValue(TEXT("FabricDetail"), Wanted);
				}
			}
		});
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

	/** An item in AMwhLiveFace::PreparedItems (Slot: INDEX_NONE for the outfits) */
	FString PreparedKey(int32 Slot, const FString& Item)
	{
		return FString::Printf(TEXT("%d|%s"), Slot, *Item);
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

	/** What a garment's size needs: its bytes for the prefetch, and its assets for the load (a pick's and Prepare's) */
	MwhWebPrefetch::FSpec OutfitSizeSpec(const UMwhOutfit& Outfit, int32 Size)
	{
		// the size's folder (its fit data and the mesh's own asset), the cloth's folders of that size wherever the outfit keeps them
		// (mesh, materials, textures: "<outfit>/.../<size>"), and the hidden-face maps
		MwhWebPrefetch::FSpec Spec;
		const FString SizeFolder = MwhWebPrefetch::FolderOf(Outfit.Sizes[Size].Data.ToSoftObjectPath());
		Spec.Folders.Add(SizeFolder);
		const FString OutfitFolder = FPaths::GetCleanFilename(MwhWebPrefetch::FolderOf(FSoftObjectPath(&Outfit)));
		Spec.Components.Add({ OutfitFolder, Outfit.Sizes[Size].Name });
		// (a legacy garment's materials and textures are shared by its sizes, and a set's are its garments': their folders)
		Spec.Folders.Append(Outfit.PrefetchFolders);
		for (const TSoftObjectPtr<UTexture2D>& Map : { Outfit.BodyHiddenFaces, Outfit.HeadHiddenFaces })
		{
			if (!Map.IsNull())
			{
				Spec.Folders.Add(MwhWebPrefetch::PackageOf(Map.ToSoftObjectPath()));
			}
		}
		return Spec;
	}

	TArray<FSoftObjectPath> OutfitSizePaths(const UMwhOutfit& Outfit, int32 Size)
	{
		// the size's data brings its mesh (and the mesh its materials and textures)
		TArray<FSoftObjectPath> Paths = { Outfit.Sizes[Size].Data.ToSoftObjectPath() };
		for (const TSoftObjectPtr<UTexture2D>& Map : { Outfit.BodyHiddenFaces, Outfit.HeadHiddenFaces })
		{
			if (!Map.IsNull())
			{
				Paths.Add(Map.ToSoftObjectPath());
			}
		}
		return Paths;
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
	/** The cloth mapping of a mesh's LODs as cooked: the render vertices of its cloth sections (the ones it leaves skinned too: 0xFFFF in their entry), and their clothing asset */
	void ReadClothMapping(FSkeletalMeshRenderData* RenderData, TArray<FMwhOutfitClothFit::FCookedMap>& Out)
	{
		Out.SetNum(RenderData ? RenderData->LODRenderData.Num() : 0);
		for (int32 Lod = 0; Lod < Out.Num(); ++Lod)
		{
			FSkeletalMeshLODRenderData& Data = RenderData->LODRenderData[Lod];
			FSkeletalMeshVertexClothBuffer& Cloth = Data.ClothVertexBuffer;
			const TArray<FClothBufferIndexMapping>& Mapping = Cloth.GetClothIndexMapping();
			const uint32 NumEntries = Cloth.GetNumVertices();
			if (NumEntries == 0 || Cloth.GetVertexDataSize() != NumEntries * sizeof(FMeshToMeshVertData))
			{
				continue;
			}
			for (int32 S = 0; S < Data.RenderSections.Num() && S < Mapping.Num(); ++S)
			{
				const FSkelMeshRenderSection& Section = Data.RenderSections[S];
				if (Mapping[S].LODBiasStride == 0 || Section.NumVertices == 0 || Mapping[S].LODBiasStride % Section.NumVertices != 0)
				{
					continue;
				}
				const uint32 Influences = Mapping[S].LODBiasStride / Section.NumVertices;
				for (uint32 E = 0; E < Mapping[S].LODBiasStride && Mapping[S].MappingOffset + E < NumEntries; ++E)
				{
					Out[Lod].Vertices.Add(int32(Section.BaseVertexIndex + E / Influences));
					Out[Lod].Assets.Add(int32(Section.CorrespondClothAssetIndex));
					Out[Lod].Entries.Add_GetRef(Cloth.MappingData(Mapping[S].MappingOffset + E)).Padding = Influences > 1 ? E % Influences + 1 : 0;
				}
			}
		}
	}

	/** LOD 0's cooked entries on the triangles the size names (UMwhOutfitSizeData::ClothTriangles), their places worked out as the garment was cut. The engine binds a vertex to the
	 *  nearest triangle, which between layers folded a few mm apart is now and then the other layer's, and measures its distance along the mean of the layers' normals */
	TSharedPtr<const TArray<FMwhOutfitClothFit::FCookedMap>> OnOwnTriangles(const FMwhOutfitClothFit& Cloth, TConstArrayView<uint16> Triangles, const FMwhFaceLodLayout& Rest)
	{
		TArray<FMwhOutfitClothFit::FCookedMap> Maps = *Cloth.CookedMaps;
		FMwhOutfitClothFit::FCookedMap& Map = Maps[0];
		for (const FMwhOutfitClothFit::FAsset& Item : Cloth.Assets)
		{
			if (!Item.Indices.IsValid() || !Item.Rest.IsValid())
			{
				continue;
			}
			TArray<int32> Slots, Vertices;
			TArray<FMeshToMeshVertData> Entries, Placed;
			TArray<FVector3f> At, Normals, Tangents;
			for (int32 Index = 0; Index < Map.Vertices.Num(); ++Index)
			{
				const int32 V = Map.Vertices[Index];
				const int32 First = Triangles.IsValidIndex(V) && Triangles[V] != 0xFFFF ? 3 * int32(Triangles[V]) : INDEX_NONE;
				if (Map.Assets[Index] != Item.MeshAsset || Map.Entries[Index].Padding != 0 || First == INDEX_NONE || First + 2 >= Item.Indices->Num() || !Rest.Positions.IsValidIndex(V))
				{
					continue;
				}
				FMeshToMeshVertData& Entry = Entries.Add_GetRef(Map.Entries[Index]);
				for (int32 K = 0; K < 3; ++K)
				{
					Entry.SourceMeshVertIndices[K] = uint16((*Item.Indices)[First + K]);
				}
				Slots.Add(Index);
				Vertices.Add(V);
				At.Add(Rest.Positions[V]);
				Normals.Add(MwhMesh::CookedNormal(Rest.PackedTangents.GetData(), Rest.bHighPrecisionTangents, V));
				Tangents.Add(MwhMesh::CookedTangent(Rest.PackedTangents.GetData(), Rest.bHighPrecisionTangents, V));
			}
			float MostOffCm = 0.f;
			MwhOutfitFit::RefitClothMapping(*Item.Indices, *Item.Rest, Vertices, Entries, At, Normals, Tangents, Placed, MostOffCm, Item.NormalsFrom(*Item.Indices));
			for (int32 Index = 0; Index < Slots.Num(); ++Index)
			{
				Map.Entries[Slots[Index]] = Placed[Index];
			}
		}
		return MakeShared<const TArray<FMwhOutfitClothFit::FCookedMap>>(MoveTemp(Maps));
	}

	/** LOD 0's entries on the several triangles the size names for each vertex (UMwhOutfitSizeData::ClothRide), the first's place worked out as the garment was cut (the simulation
	 *  mesh is settled from it); the others' are when they are fitted. OutNamed: the vertices with a free triangle named for them; OutRide: those of them that lie on it, or by it */
	TSharedPtr<const TArray<FMwhOutfitClothFit::FCookedMap>> OnSeveralTriangles(const FMwhOutfitClothFit& Cloth, TConstArrayView<uint16> Ride, TConstArrayView<uint8> Weights, const FMwhFaceLodLayout& Rest,
		int32& OutNamed, int32& OutRide)
	{
		constexpr int32 Rides = UMwhOutfitSizeData::ClothRides;
		const FVector4f Unmade(9.f, 9.f, 9.f, 9.f);
		TArray<FMwhOutfitClothFit::FCookedMap> Maps = *Cloth.CookedMaps;
		FMwhOutfitClothFit::FCookedMap& Map = Maps[0];
		for (const FMwhOutfitClothFit::FAsset& Item : Cloth.Assets)
		{
			if (!Item.Indices.IsValid() || !Item.Rest.IsValid())
			{
				continue;
			}
			TArray<int32> Slots, Vertices;
			TArray<FMeshToMeshVertData> Entries, Placed;
			TArray<FVector3f> At, Normals, Tangents;
			for (int32 Index = 0; Index < Map.Vertices.Num(); ++Index)
			{
				FMeshToMeshVertData& Entry = Map.Entries[Index];
				const int32 V = Map.Vertices[Index], K = int32(Entry.Padding) - 1;
				if (Map.Assets[Index] != Item.MeshAsset || K < 0 || K >= Rides || !Rest.Positions.IsValidIndex(V))
				{
					continue;
				}
				const uint16* Corner = &Ride[(V * Rides + K) * 3];
				const bool bSwings = Corner[0] < Item.Rest->Num() && Corner[1] < Item.Rest->Num() && Corner[2] < Item.Rest->Num();
				Entry.Weight = Weights[V * Rides + K] / 255.f;
				Entry.SourceMeshVertIndices[3] = uint16(bSwings ? 0 : 0xFFFF);
				if (!bSwings)
				{
					continue;
				}
				FMeshToMeshVertData Mine = Entry;
				for (int32 C = 0; C < 3; ++C)
				{
					Mine.SourceMeshVertIndices[C] = Corner[C];
				}
				if (K > 0)
				{
					Entry = Mine;
				}
				else
				{
					// (no place on its own triangle or round it: it stays on the engine's)
					Mine.PositionBaryCoordsAndDist = Unmade;
					Entries.Add(Mine);
					Slots.Add(Index);
					Vertices.Add(V);
					At.Add(Rest.Positions[V]);
					Normals.Add(MwhMesh::CookedNormal(Rest.PackedTangents.GetData(), Rest.bHighPrecisionTangents, V));
					Tangents.Add(MwhMesh::CookedTangent(Rest.PackedTangents.GetData(), Rest.bHighPrecisionTangents, V));
				}
			}
			OutNamed += Slots.Num();
			float MostOffCm = 0.f;
			MwhOutfitFit::RefitClothMapping(*Item.Indices, *Item.Rest, Vertices, Entries, At, Normals, Tangents, Placed, MostOffCm, Item.NormalsFrom(*Item.Indices));
			for (int32 Index = 0; Index < Slots.Num(); ++Index)
			{
				if (Placed[Index].PositionBaryCoordsAndDist != Unmade)
				{
					Map.Entries[Slots[Index]] = Placed[Index];
					++OutRide;
				}
			}
		}
		return MakeShared<const TArray<FMwhOutfitClothFit::FCookedMap>>(MoveTemp(Maps));
	}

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

	/** The sex in the name of a legacy body type or of a size made for one (f_med_nrw, m_tal_ovw): 'f', 'm', or 0 for any other name */
	TCHAR SexOf(const FString& Name)
	{
		return Name.Len() > 1 && (Name[0] == TEXT('f') || Name[0] == TEXT('m')) && Name[1] == TEXT('_') ? Name[0] : TCHAR(0);
	}

	/**
	 * A legacy garment's size for a body: the size made for the body type nearest to it at the outfit's descriptor vertices (the source bodies' positions there are in the
	 * sizes); none when the outfit has no descriptors. bShape: nearest in shape, whatever the height: the squared distances that one scale and one move of the size's body
	 * leave, plus a hundredth of what they took away (it only tells two sizes of one shape apart: the nearer height). Else the plain squared distances, where a height's
	 * difference outweighs a shape's: a body 13 cm taller than the medium woman's got a man's size before a woman's. Sex: only the sizes of it (SexOf; 0: all).
	 * OutOff: what is left for the picked size (cm2, over all descriptors)
	 */
	int32 LegacySizeFor(const UMwhOutfit& Outfit, TConstArrayView<FVector3f> Body, bool bShape, TCHAR Sex = 0, double* OutOff = nullptr)
	{
		int32 Size = INDEX_NONE;
		const int32 NumDescriptors = Outfit.DescriptorVertices.Num();
		if (NumDescriptors == 0 || Body.IsEmpty())
		{
			return Size;
		}
		double Best = TNumericLimits<double>::Max();
		for (int32 Index = 0; Index < Outfit.Sizes.Num(); ++Index)
		{
			const FMwhOutfitSize& S = Outfit.Sizes[Index];
			if (S.Descriptor.Num() != NumDescriptors || (Sex != 0 && SexOf(S.Name) != Sex))
			{
				continue;
			}
			double Plain = 0.0;
			FVector3d MeanSize = FVector3d::ZeroVector;
			FVector3d MeanBody = FVector3d::ZeroVector;
			int32 Count = 0;
			for (int32 D = 0; D < NumDescriptors; ++D)
			{
				const int32 Vertex = Outfit.DescriptorVertices[D];
				if (Body.IsValidIndex(Vertex))
				{
					Plain += double(FVector3f::DistSquared(Body[Vertex], S.Descriptor[D]));
					MeanSize += FVector3d(S.Descriptor[D]);
					MeanBody += FVector3d(Body[Vertex]);
					++Count;
				}
			}
			double Sum = Plain;
			if (bShape && Count > 0 && Outfit.bSizeByShape)
			{
				// (a garment whose maker chose the vertices that tell its sizes apart, UMwhOutfit::bSizeByShape, the dress and the skirt: the plain distances after
				// the best shift up or down, the height left out, as its maker tested it. The two means are still sums here)
				const double Up = MeanBody.Z - MeanSize.Z;
				Sum -= Up * Up / double(Count);
			}
			else if (bShape && Count > 0)
			{
				MeanSize /= double(Count);
				MeanBody /= double(Count);
				double SizeSize = 0.0;
				double SizeBody = 0.0;
				double BodyBody = 0.0;
				for (int32 D = 0; D < NumDescriptors; ++D)
				{
					const int32 Vertex = Outfit.DescriptorVertices[D];
					if (Body.IsValidIndex(Vertex))
					{
						const FVector3d FromSize = FVector3d(S.Descriptor[D]) - MeanSize;
						const FVector3d FromBody = FVector3d(Body[Vertex]) - MeanBody;
						SizeSize += FVector3d::DotProduct(FromSize, FromSize);
						SizeBody += FVector3d::DotProduct(FromSize, FromBody);
						BodyBody += FVector3d::DotProduct(FromBody, FromBody);
					}
				}
				// (the least sum of |scale x size + move - body|^2 over the scale and the move)
				const double Left = SizeSize > 1.e-9 ? FMath::Max(BodyBody - SizeBody * SizeBody / SizeSize, 0.0) : BodyBody;
				Sum = Left + 0.01 * FMath::Max(Plain - Left, 0.0);
			}
			if (Sum < Best)
			{
				Best = Sum;
				Size = Index;
			}
		}
		if (OutOff)
		{
			*OutOff = Best;
		}
		return Size;
	}
}

/** What a fit was made from: a new one is made only when something of it has changed (AMwhLiveFace::OutfitRefitNeed) */
struct FMwhOutfitFitInputs
{
	uint32 Settings = 0;
	int32 BodySerial = 0;
	/** The samples' places on the face and the body */
	TArray<FVector3f> Targets;
	/** The face's LOD it was fitted to, its vertices' number, and those of them near the garment (all of them until the fit is done) */
	int32 FaceLod = INDEX_NONE;
	int32 FaceCount = 0;
	TArray<int32> FaceVertices;
	TArray<FVector3f> Face;
	/** The fitted garment's box, and the garments under it and over it near that box, each as one number (HashGarmentNear) */
	FBox3f Box = FBox3f(ForceInit);
	uint32 Inner = HashOfNoGarment;
	uint32 Outer = HashOfNoGarment;
	/** A legacy garment fitted without the baked poses, whose file could not be read yet (AMwhLiveFace::ReadOutfitPoses) */
	bool bPosesMissing = false;
	/** Trousers: how far they were to be pressed in (cm, AMwhLiveFace::BottomPressCm) */
	float PressCm = 0.f;

	/** The fit is done: the garment lies in InBox */
	void Finish(const FBox3f& InBox, TConstArrayView<FVector3f> Under, TConstArrayView<FVector3f> Over)
	{
		Box = InBox;
		Inner = HashGarmentNear(HashOfNoGarment, Under, Box);
		Outer = HashGarmentNear(HashOfNoGarment, Over, Box);
		const FBox3f Reach = Box.ExpandBy(FaceReachCm);
		TArray<FVector3f> Near;
		for (int32 Vertex = 0; Vertex < Face.Num(); ++Vertex)
		{
			if (Reach.IsInsideOrOn(Face[Vertex]))
			{
				FaceVertices.Add(Vertex);
				Near.Add(Face[Vertex]);
			}
		}
		Face = MoveTemp(Near);
	}
};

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
	/** LOD 0's vertices between the breasts that go with both (MwhOutfitFit::BridgeWeights) */
	int32 Bridged = 0;
	/** The seams are welded (mwh.Outfit.WeldSeams, a legacy garment or one of ours): the pose correctives made from this fit are welded too. LOD 0's places whose vertices had
	 *  different weights (MwhOutfitFit::WeldPlaces) */
	bool bWeldSeams = false;
	/** What lies on its sheet is skinned and corrected as the cloth under it (mwh.Outfit.RideOnSheet 2) */
	bool bRideWeights = false;
	int32 Welded = 0;
	/** Per LOD, per triangle: the bits of the triangles that are not drawn (mwh.Outfit.HideUv: bit 7, always; bits 0 and 1, while the left or the right arm is raised), and LOD 0's count */
	TArray<TArray<uint8>> HiddenSides;
	/** Under a coat: LOD 0's triangles never drawn, and the most a hanging garment was moved in under it (cm) */
	int32 UnderCoatTriangles = 0;
	float UnderCoatMostCm = 0.f;
	int32 HiddenTriangles = 0;
	/** LOD 0's vertices of the pieces that hang (mwh.Outfit.HangUv) turned down; per LOD, those drawn skinned (not from the cloth: mwh.Outfit.HangCloth 0) */
	int32 HungVertices = 0;
	TArray<TArray<int32>> HungSkinned;
	/** Per LOD, the vertices of the strings that are ropes of their own (mwh.Cloth.Strings) */
	TArray<TArray<int32>> StringVertices;
	/** Per LOD, the garment's buttons, studs and eyelets, each in one piece (mwh.Outfit.StiffPartsCm); LOD 0's drawn from the cloth, and those left as they were */
	TArray<TArray<MwhOutfitFit::FStiffPart>> StiffParts;
	/** Per LOD, the vertices drawn from the cloth and where each lies on the fitted simulation mesh (MwhOutfitFit::RefitClothMapping, and the hanging pieces' MapToRibbon);
	 *  LOD 0's vertices of the first */
	TArray<TArray<int32>> MappedVertices;
	TArray<TArray<FMeshToMeshVertData>> Mapping;
	int32 Remapped = 0;
	/** ... and how far LOD 0's farthest vertex is drawn from its fitted place after it (cm; -1: not refitted) */
	float MapOffMostCm = -1.f;
	/** A garment whose size names the triangles its vertices are drawn from (UMwhOutfitSizeData::ClothRide): the vertices it names them for, the mesh's (LOD 0; the two are one number, or the
	 *  names are of another mesh and none is taken), those with a free one, and those drawn from it */
	int32 RideListed = 0;
	int32 RideVertices = 0;
	int32 RideNamed = 0;
	int32 Ride = 0;
	bool bRideWanted = false;
	int32 HideRectCount = 0;
	bool bHideUv = false;
	/** The garment kept inside the garments worn over it (MwhOutfitFit::TuckUnder): LOD 0's vertices moved, the most one moved (cm), and the outer vertices */
	int32 Tucked = 0;
	float TuckedMostCm = 0.f;
	int32 OuterVertices = 0;
	/** ... pressed in under one that hangs (MwhOutfitFit::PressUnder) */
	int32 Pressed = 0;
	float PressedMostCm = 0.f;
	/** ... its LOD 0 before that, what the garments over it are lifted over; its triangles that are not drawn for them (LOD 0's count) */
	TArray<FVector3f> OwnLod0;
	int32 CoveredTriangles = 0;
	/** The garment lifted over the ones under it (MwhOutfitFit::LiftOver): LOD 0's vertices moved, the most one moved (cm), and those garments' checksum */
	int32 Lifted = 0;
	float LiftedMostCm = 0.f;
	/** ... its time, all render LODs */
	double OverMs = 0.0;
	/** LOD 0's vertices of the cloth's inner sheet that are drawn from the outer one (mwh.Outfit.OneSheet) */
	int32 OnSheet = 0;
	/** Triangles of LOD 0 the fit had turned over, and how many are left (MwhOutfitFit::Untwist) */
	int32 Turned = 0, TurnedLeft = 0;
	/** ... and of the vertices drawn skinned the ones that are drawn from it now (the ring of a T-shirt's cap: RefitClothMapping's Free) */
	int32 OnRing = 0;
	/** The fitted part of a hanging garment laid on the body (MwhOutfitFit::LieOnBody, LOD 0): its time, and the farthest a vertex moved by it (cm) */
	double LieMs = 0.0;
	float LieMostCm = 0.f;
	/** The garment kept off the skin: the time of it over all LODs and the cloth's particles (PushSmooth, or PushOutOfBody and SmoothPush), and what PushSmooth found on LOD 0 */
	double PushMs = 0.0;
	bool bSmoothFit = false;
	MwhOutfitFit::FSmoothLiftStats Push;
	/** mwh.Outfit.KeepStages: LOD 0 after the RBF ("rbf") and after each push from there ("pushnew", "pushold") */
	TArray<TPair<FString, TArray<FVector3f>>> Stages;
	/** The meshes of the garments over it that HiddenSides was made for (HiddenWhileArmsAreDown, HiddenUnderCoat) */
	TArray<TWeakObjectPtr<USkeletalMesh>> CutFor;
	/** What it was made from */
	TSharedPtr<FMwhOutfitFitInputs> Inputs;
	/** The share of the breasts' bones in the garment's skin over them (FMwhOutfitLayer::OutfitChestWeight) */
	float ChestWeight[2] = { 0.f, 0.f };
	/** ... its vertices that skin as the garment under them (MwhOutfitFit::FollowInner), and LOD 0's weights (body bones): what the garments over it follow */
	int32 Followed = 0;
	TArray<MwhOutfitFit::FWeights> OwnWeights;
	/** Per LOD, the body's skin weights at each vertex (body mesh bones; empty: not transferred) */
	TArray<TArray<FSkelMeshSkinWeightInfo>> Weights;
	/** ... as the component takes them (none: made in ApplyOutfitWeights) */
	TSharedPtr<struct FMwhReadyWeights> Ready;
	/** The size's cloth (its clothing assets' simulation meshes) fitted with it (none: the size has no cloth) */
	TSharedPtr<FMwhOutfitClothFit> Cloth;
	/** What the pose correctives are made from after the fit (none: no correctives for this garment): the body's surface as the fit built it, the poses on this body, the
	 *  garment's surface, and the settings */
	TSharedPtr<const MwhOutfitFit::FBodySurface> Body;
	TSharedPtr<const MwhOutfitFit::FPoseSet> PoseSet;
	TSharedPtr<const MwhOutfitFit::FTopology> Topology;
	MwhOutfitFit::FPoseCorrectiveSettings CorrectiveSettings;
};

/** A fit's skin weights as the garment's component takes them (AMwhLiveFace::ApplyOutfitWeights), made by the fit's task: per LOD the override's buffer (none: not transferred), LOD 0's in the garment's
 *  bones, and, for the pose correctives, every LOD's in the body's bones */
struct FMwhReadyWeights
{
	TArray<TUniquePtr<FSkinWeightVertexBuffer>> Buffers;
	TArray<FSkelMeshSkinWeightInfo> Lod0;
	TSharedPtr<TArray<TArray<FSkelMeshSkinWeightInfo>>> OnBody;
	int32 LodInfluences = 0;
};

/** The body's surface for the garments' fits, from copies of the arrays it is made from (the game thread's part was 5 ms a fit): made once, by the first task that asks, for all fits of that body */
struct FMwhBodySurfaceOrder
{
	int32 BodySerial = 0;
	int32 FaceLod = INDEX_NONE;
	/** (kept: the face has no serial of its own that says what a garment is fitted to) */
	TArray<FVector3f> Face;

	TSharedPtr<MwhOutfitFit::FBodySurface> Get()
	{
		FScopeLock Hold(&Lock);
		if (!Made.IsValid())
		{
			// (the skin model's weights, not the ones fitted to this platform's LOD0: the same outfit natively and in the browser)
			TArray<MwhOutfitFit::FWeights> Weights;
			Weights.SetNum(BodyWeights.Num());
			for (int32 V = 0; V < BodyWeights.Num(); ++V)
			{
				const FSkelMeshSkinWeightInfo& S = BodyWeights[V];
				for (int32 I = 0; I < MAX_TOTAL_INFLUENCES && S.Weights[I] > 0; ++I)
				{
					Weights[V].Add({ S.Bones[I], S.Weights[I] / 255.f });
				}
			}
			Made = MakeShared<MwhOutfitFit::FBodySurface>();
			Made->AddPart(Body, BodyIndices, Weights);
			if (!Face.IsEmpty())
			{
				Made->AddPart(Face, FaceIndices, FaceWeights);
			}
			Made->Build();
			Body.Empty();
			BodyIndices.Empty();
			BodyWeights.Empty();
			FaceIndices.Empty();
			FaceWeights.Empty();
		}
		return Made;
	}

	TArray<FVector3f> Body;
	TArray<uint32> BodyIndices;
	TArray<FSkelMeshSkinWeightInfo> BodyWeights;
	TArray<uint32> FaceIndices;
	TArray<MwhOutfitFit::FWeights> FaceWeights;

private:
	FCriticalSection Lock;
	TSharedPtr<MwhOutfitFit::FBodySurface> Made;
};

/** A fit's pose correctives, made on a task after it (AMwhLiveFace::LaunchOutfitCorrectives) */
struct FMwhOutfitCorrectiveResult
{
	int32 Serial = 0;
	TWeakObjectPtr<USkeletalMesh> Mesh;
	/** The task was stopped (a newer fit's were wanted): there are none */
	bool bCancelled = false;
	/** The limbs they follow */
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
	Wardrobe.Outfits.Reset();
	Wardrobe.Outfits.AddDefaulted_GetRef().Item = MwhUnderwear::SportsSetItem();
	for (int32 Layer = 0; Layer < MwhWardrobe::NumOutfitLayers; ++Layer)
	{
		OutfitLayers[Layer].Index = Layer;
		OutfitLayers[Layer].OutfitComponent = OutfitComponents.IsValidIndex(Layer) ? OutfitComponents[Layer].Get() : nullptr;
	}
	for (UGroomComponent* Groom : GroomComponents)
	{
		Groom->SetVisibility(false);
	}
	// (in the browser: whether the page's data worker prefetches)
	MwhWebPrefetch::Init();
	UE_LOGF(LogMwhWardrobe, Display, "MWH wardrobe grooms=%d outfits=%d", GroomLibrary ? GroomLibrary->Items.Num() : -1,
		OutfitLibrary ? OutfitLibrary->Items.Num() : -1);
}

void AMwhLiveFace::AddWardrobeFailure(FWardrobeFailure&& Failure, const FString& Text)
{
	// (a preset's garments fail together when the connection drops: the Retry brings all of them, not the one that failed last)
	WardrobeFailures.RemoveAll([&Failure](const FWardrobeFailure& F) { return F.Slot == Failure.Slot; });
	Failure.Text = Text;
	WardrobeFailures.Add(MoveTemp(Failure));
	WriteWardrobeError();
	WardrobeErrorAt = FPlatformTime::Seconds();
	++WardrobeRevision;
}

void AMwhLiveFace::WriteWardrobeError()
{
	WardrobeError = WardrobeFailures.IsEmpty() ? FString() : WardrobeFailures[0].Text;
	if (WardrobeFailures.Num() > 1)
	{
		FString Names;
		for (int32 Index = 0; Index < WardrobeFailures.Num(); ++Index)
		{
			Names += (Index == 0 ? TEXT("") : Index + 1 < WardrobeFailures.Num() ? TEXT(", ") : TEXT(" and ")) + WardrobeFailures[Index].Label;
		}
		Names[0] = FChar::ToUpper(Names[0]);
		WardrobeError = FString::Printf(TEXT("%s could not be loaded. Check your connection, then press Retry."), *Names);
	}
}

void AMwhLiveFace::DropSizeFailure(const UMwhOutfit& Outfit, int32 Size)
{
	// (a size picked by hand that failed stays listed while the garment has the size before: Wanted names the picked one)
	const int32 Slot = MwhLiveOutfitSlot(OL->Index);
	const int32 Dropped = WardrobeFailures.RemoveAll([this, &Outfit, Size, Slot](const FWardrobeFailure& F)
		{
			return F.Slot == Slot && F.bSize && F.Wanted.Item.Equals(Outfit.Name, ESearchCase::IgnoreCase) && OutfitSizeFor(Outfit, F.Wanted.Size) == Size;
		});
	if (Dropped > 0)
	{
		WriteWardrobeError();
		++WardrobeRevision;
	}
}

FString AMwhLiveFace::GetWardrobeError() const
{
	// (one with a Retry stays until it is retried or the visitor picks something else: SetGroom, SetOutfit)
	return !WardrobeError.IsEmpty() && (!WardrobeFailures.IsEmpty() || FPlatformTime::Seconds() - WardrobeErrorAt < ErrorShownSeconds) ? WardrobeError : FString();
}

void AMwhLiveFace::ClearWardrobeFailure()
{
	if (!WardrobeFailures.IsEmpty() && !bKeepWardrobeFailures)
	{
		WardrobeFailures.Reset();
		WardrobeError.Reset();
		++WardrobeRevision;
	}
}

void AMwhLiveFace::ClearGroomFailure(int32 Slot)
{
	ClearFailuresIf([Slot](const FWardrobeFailure& F) { return F.Slot == Slot; });
}

void AMwhLiveFace::ClearOutfitFailures(const FString& Item)
{
	// (None takes every garment off, and nothing that failed is wanted then)
	const uint8 Taken = Item.IsEmpty() ? uint8(0xff) : MwhWardrobe::LayersOfKind(MwhWardrobe::KindOf(OutfitLibrary, Item));
	ClearFailuresIf([this, &Item, Taken](const FWardrobeFailure& F)
		{
			return !GroomSlots.IsValidIndex(F.Slot)
				&& ((Taken & MwhWardrobe::LayersOfKind(MwhWardrobe::KindOf(OutfitLibrary, F.Wanted.Item))) != 0 || (!Item.IsEmpty() && MwhWardrobe::Excludes(Item, F.Wanted.Item)));
		});
}

void AMwhLiveFace::ClearFailuresIf(TFunctionRef<bool(const FWardrobeFailure&)> TakenPlaceOf)
{
	if (CVarPickKeepsFailures.GetValueOnGameThread() == 0)
	{
		ClearWardrobeFailure();
		return;
	}
	if (!bKeepWardrobeFailures && WardrobeFailures.RemoveAll(TakenPlaceOf) > 0)
	{
		WriteWardrobeError();
		++WardrobeRevision;
	}
}

void AMwhLiveFace::RetryWardrobe()
{
	const TArray<FWardrobeFailure> Failures = MoveTemp(WardrobeFailures);
	WardrobeFailures.Reset();
	WardrobeError.Reset();
	++WardrobeRevision;
	bWardrobeLetGo = false;
	// (one that fails again at once stays listed while the others are asked for)
	TGuardValue<bool> Keep(bKeepWardrobeFailures, true);
	TArray<FMwhWornItem> Garments;
	for (const FWardrobeFailure& F : Failures)
	{
		if (GroomSlots.IsValidIndex(F.Slot))
		{
			SetGroom(EMwhGroomSlot(F.Slot), F.Wanted.Item);
			FMwhWornItem& Worn = Wardrobe.Groom(EMwhGroomSlot(F.Slot));
			if (Worn.Item == F.Wanted.Item)
			{
				Worn.Values = F.Wanted.Values;
				if (GroomSlots[F.Slot].Shown == Worn.Item)
				{
					ApplyGroomValues(F.Slot);
				}
			}
		}
		else if (F.bSize)
		{
			SetOutfitSize(F.Wanted.Size, F.Wanted.Item);
		}
		else
		{
			Garments.Add(F.Wanted);
		}
	}
	if (!Garments.IsEmpty())
	{
		const FMwhWardrobeSettings Before = Wardrobe;
		Wardrobe.bValid = true;
		MwhWardrobe::WearParts(Wardrobe, OutfitLibrary, Garments);
		LoadOutfitLayers(Before);
		ForEachOutfitLayer([this](int32) { ApplyOutfitValues(); });
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Grooms

void AMwhLiveFace::SetWardrobe(const FMwhWardrobeSettings& Settings, bool bWholeCharacter)
{
	// (a preset's eyelash groom stays as it is, whatever its eyelash type: the Creator's collection keeps both)
	TGuardValue<bool> NoSync(bSyncingEyelashes, true);
	ClearWardrobeFailure();
	TGuardValue<bool> Keep(bKeepWardrobeFailures, true);
	bWardrobeLetGo = false;
	Wardrobe.bAlwaysUseHairCards = Settings.bAlwaysUseHairCards;
	for (int32 Slot = 0; Slot < MwhWardrobe::NumGroomSlots; ++Slot)
	{
		const FMwhWornItem& Worn = Settings.Groom(EMwhGroomSlot(Slot));
		// A preset applies as one character: an item it changes goes at once (the new face wearing the previous preset's hair is
		// a wrong character); the new one shows when it is in, and if it cannot load the one before comes back
		const FMwhGroomItem* NewDef = GroomLibrary && GroomSlots.IsValidIndex(Slot) ? GroomLibrary->Find(Worn.Item) : nullptr;
		if (bWholeCharacter && NewDef && !GroomSlots[Slot].Shown.IsEmpty() && GroomSlots[Slot].Shown != Worn.Item
			&& (MwhWebPrefetch::IsAvailable() || !NewDef->Binding.Get()))   // (in the browser one in memory comes a few frames later too: StartGroomPrefetch)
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
	// the garments and the Sports Set (data from before cycle 6 wears its one outfit), each with its values and size
	{
		FMwhWardrobeSettings Read = Settings;
		MwhWardrobe::Normalize(Read, OutfitLibrary);
		const FMwhWardrobeSettings Before = Wardrobe;
		Wardrobe.Outfits = Read.Outfits;
		Wardrobe.Kept = Read.Kept;   // (this character's: not what the one before wore)
		LoadOutfitLayers(Before);
		ForEachOutfitLayer([this](int32) { ApplyOutfitValues(); });
	}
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
	ClearGroomFailure(Slot);   // (a new pick: the message and Retry of an earlier failure in this slot go; a garment's stay)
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
		// a new item starts from its own values, one worn before from the ones it had (the Creator keeps instance values per item)
		Wardrobe.Keep(Worn);
		Worn.Item = Item;
		Worn.Values.Reset();
		Wardrobe.Recall(Worn);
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
	// ... and one taken off there sets the type to none (its tile stayed marked, and a click on it did nothing)
	else if (InSlot == EMwhGroomSlot::Eyelashes && Item.IsEmpty() && !bSyncingEyelashes && Look.HeadModelSettings.Eyelashes.Type != EMwhEyelashesType::None)
	{
		FMwhFaceLook NewLook = Look;
		NewLook.HeadModelSettings.Eyelashes.Type = EMwhEyelashesType::None;
		TGuardValue<bool> NoSync(bSyncingEyelashes, true);
		SetLook(NewLook);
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
		if (Slot == int32(EMwhGroomSlot::Hair) && Component->GroomAsset)
		{
			CollectReplacedLater();
		}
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
	State.AtlasesSince = -1.0;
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
	bWardrobeLetGo = true;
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
	// each garment's prefetch (its asset or a size); an asset load already started cannot be stopped and is looked at again when it is in
	ForEachOutfitLayer([this, &Count](int32)
		{
			if (OL->bOutfitPrefetching)
			{
				MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_LET_GO %s (picked over)"), *OL->OutfitLoading));
				DropOutfitPrefetch(true);
				OL->OutfitLoading.Reset();
				OL->OutfitSizeLoading = INDEX_NONE;
				OL->bOutfitFetching = false;
				// (a size let go is picked again for the body as it is then)
				OL->bOutfitPickWanted |= IsLayerItemWorn();
				++Count;
			}
		});
	return Count;
}

bool AMwhLiveFace::StartGroomPrefetch(int32 Slot, const FMwhGroomItem& Def)
{
	FGroomSlotState& State = GroomSlots[Slot];
	if (!MwhWebPrefetch::IsAvailable())
	{
		return false;   // natively, or the stock data worker
	}
	// (a groom in memory too, prepared or worn before: its strands are read only when a component takes it, and the frame waited 1.4 s for the ones the data worker did not
	// have. Where it has them all, the job ends at once)
	MwhWebPrefetch::FSpec Spec = GroomPrefetchSpec(Def);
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

MwhWebPrefetch::FSpec AMwhLiveFace::GroomPrefetchSpec(const FMwhGroomItem& Def) const
{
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
	return Spec;
}

TArray<FSoftObjectPath> AMwhLiveFace::GroomLoadPaths(const FMwhGroomItem& Def)
{
	// the binding loads its groom (and the groom its materials, cards and helmet meshes); a texture the item's pipeline sets
	// (the highlights mask) loads with it
	TArray<FSoftObjectPath> Paths = { Def.Binding.ToSoftObjectPath() };
	for (const FMwhParamValue& Value : Def.InitialValues)
	{
		if (Value.Texture.IsValid())
		{
			Paths.AddUnique(Value.Texture);
		}
	}
	// where the CPU solver simulates the groom: its sim asset (in the groom's folder: the browser's prefetch has it already)
	if (UsesHairSimPlugin() && !Def.SimAsset.IsNull())
	{
		Paths.AddUnique(Def.SimAsset.ToSoftObjectPath());
	}
	return Paths;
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
	State.AtlasesSince = -1.0;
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
	const TArray<FSoftObjectPath> Paths = GroomLoadPaths(*Def);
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

void AMwhLiveFace::CollectReplacedLater()
{
	const int32 After = CVarCollectAfter.GetValueOnGameThread();
	UWorld* World = GetWorld();
	LastReplacedAt = FPlatformTime::Seconds();
	if (After <= 0 || !World || ++ReplacedToCollect < After)
	{
		return;
	}
	// (picked on and on, one follows the other in less than 3 s: that does not put it off for ever)
	if (ReplacedToCollect > 2 * After && World->GetTimerManager().IsTimerActive(CollectReplacedTimer))
	{
		return;
	}
	World->GetTimerManager().SetTimer(CollectReplacedTimer, FTimerDelegate::CreateWeakLambda(this, [this]() { CollectReplaced(); }), 3.f, false);
}

void AMwhLiveFace::CollectReplaced()
{
	// (not amid quick picks: a hairstyle replaced a moment ago still streams its strands in, and collecting it breaks its reads off. Four times the number, 20, is the most that waits)
	if (FPlatformTime::Seconds() - LastReplacedAt < 2.0 && ReplacedToCollect < 4 * CVarCollectAfter.GetValueOnGameThread())
	{
		GetWorld()->GetTimerManager().SetTimer(CollectReplacedTimer, FTimerDelegate::CreateWeakLambda(this, [this]() { CollectReplaced(); }), 1.f, false);
		return;
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_COLLECT replaced=%d"), ReplacedToCollect));
	ReplacedToCollect = 0;
	GEngine->ForceGarbageCollection(/*bForcePurge*/ false);   // (freed over several frames, as the face's replaced textures: mwh.Skin.CollectInSlices)
}

bool AMwhLiveFace::WaitsForCardAtlases(int32 Slot)
{
	FGroomSlotState& State = GroomSlots[Slot];
	const FMwhGroomItem* Def = GroomLibrary ? GroomLibrary->Find(State.InFlight) : nullptr;
	const UGroomBindingAsset* Binding = Def ? Def->Binding.Get() : nullptr;
	const UGroomAsset* Groom = Binding ? Binding->GetGroom() : nullptr;
	if (CVarCardsWaitForAtlas.GetValueOnGameThread() != 0 && bCardsShown && Groom && State.Loading == State.InFlight)
	{
		const double Now = FPlatformTime::Seconds();
		State.AtlasesSince = State.AtlasesSince < 0.0 ? Now : State.AtlasesSince;
		TArray<UTexture*> Textures;
		MwhStreaming::CardAtlases(Groom, Textures);
		if (RequestTextures(Textures) > 0 && Now - State.AtlasesSince < TextureWaitSeconds)
		{
			// (its package is in: a download that fails now is a texture's, no reason to give the groom up; the sign stays while it waits)
			DropGroomPrefetch(Slot, false);
			State.bFetching = true;
			return true;
		}
	}
	State.AtlasesSince = -1.0;
	return false;
}

/**
 * The guides of a simulated hairstyle, read into the groom's own data before it comes on (AMwhLiveFace::WaitsForGuides). Both assets are held until the request has ended: it is the
 * last member, so it goes first, and what is still running of it is cancelled and waited for then
 */
struct FMwhGuidesRead
{
	FString Item;
	double Since = 0.0;
	int32 Buffers = 0;
	TStrongObjectPtr<UGroomAsset> Groom;
	TStrongObjectPtr<UGroomBindingAsset> Binding;
	FBulkDataBatchRequest Request;
};

bool AMwhLiveFace::WaitsForGuides(int32 Slot)
{
	// The solver's feed makes the engine want the guides (UMwhHairSimComponent; GroomManager.cpp, SelectValidLOD), and it reads each of their buffers, up to 15, with a wait on the render
	// thread where it is not in memory yet (r.HairStrands.Strands.BulkData.AsyncLoading is off, and must be: on, a groom that is simulated later than it is shown runs its guide passes
	// on buffers that are not made). In memory they cost nothing there
	FGroomSlotState& State = GroomSlots[Slot];
	if (State.GuidesRead.IsValid() && State.GuidesRead->Item != State.InFlight)
	{
		State.GuidesOver.Add(MoveTemp(State.GuidesRead));   // (a pick before this one: it ends by itself, TickWardrobe)
	}
	if (!State.GuidesRead.IsValid())
	{
		// (picked, picked over and picked again within its read: that one goes on, as a second one would fill the same buffers beside it)
		const int32 Again = State.GuidesOver.IndexOfByPredicate([&State](const TSharedPtr<FMwhGuidesRead>& Read) { return Read->Item == State.InFlight; });
		if (Again != INDEX_NONE)
		{
			State.GuidesRead = MoveTemp(State.GuidesOver[Again]);
			State.GuidesOver.RemoveAt(Again);
		}
	}
	if (!State.GuidesRead.IsValid())
	{
		const FMwhGroomItem* Def = GroomLibrary ? GroomLibrary->Find(State.InFlight) : nullptr;
		UGroomBindingAsset* Binding = Def && Def->bSimulation ? Def->Binding.Get() : nullptr;
		UGroomAsset* Groom = Binding ? Binding->GetGroom() : nullptr;
		if (CVarGuidesAhead.GetValueOnGameThread() == 0 || !Groom || State.Loading != State.InFlight || !UsesHairSimPlugin() || !FPlatformProperties::RequiresCookedData())
		{
			return false;
		}
		TArray<FByteBulkData*> Wanted;
		auto Want = [&Wanted](std::initializer_list<FHairBulkContainer*> Buffers)
		{
			for (FHairBulkContainer* Buffer : Buffers)
			{
				if (!Buffer->IsBulkDataEmptyOrLoaded())
				{
					Wanted.Add(&Buffer->Data);
				}
			}
		};
		for (auto& Group : Groom->GetHairGroupsPlatformData())
		{
			auto& D = Group.Guides.BulkData.Data;
			Want({ &D.Positions, &D.TranscodedPositions, &D.CurveAttributes, &D.PointAttributes, &D.PointToCurve, &D.Curves, &D.CurveMapping, &D.PointMapping });
		}
		for (auto& Group : Binding->GetHairGroupsPlatformData())
		{
			// (the face stays at its LOD0)
			if (Group.SimRootBulkDatas.IsValidIndex(0))
			{
				auto& D = Group.SimRootBulkDatas[0].Data;
				Want({ &D.RootToUniqueTriangleIndexBuffer, &D.RootBarycentricBuffer, &D.UniqueTriangleIndexBuffer, &D.RestUniqueTrianglePositionBuffer, &D.MeshInterpolationWeightsBuffer,
					&D.MeshSampleIndicesAndSectionsBuffer, &D.RestSamplePositionsBuffer });
			}
		}
		if (Wanted.IsEmpty())
		{
			return false;   // (worn before in this visit)
		}
		State.GuidesRead = MakeShared<FMwhGuidesRead>();
		State.GuidesRead->Item = State.InFlight;
		State.GuidesRead->Since = FPlatformTime::Seconds();
		State.GuidesRead->Buffers = Wanted.Num();
		State.GuidesRead->Groom.Reset(Groom);
		State.GuidesRead->Binding.Reset(Binding);
		FBulkDataBatchRequest::FBatchBuilder Batch = FBulkDataBatchRequest::NewBatch(Wanted.Num());
		for (FByteBulkData* Buffer : Wanted)
		{
			Batch.Read(*Buffer, AIOP_High);
		}
		Batch.Issue(State.GuidesRead->Request);
	}
	if (!State.GuidesRead->Request.IsCompleted())
	{
		// (as for the card atlases: what is worn stays, and the sign, until they are in)
		DropGroomPrefetch(Slot, false);
		State.bFetching = true;
		return true;
	}
	// (a read that failed changes nothing: the engine reads that buffer itself then, as before)
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_GROOM_GUIDES slot=%s item=%s buffers=%d ok=%d ms=%.0f"), MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *State.InFlight,
		State.GuidesRead->Buffers, State.GuidesRead->Request.IsOk() ? 1 : 0, (FPlatformTime::Seconds() - State.GuidesRead->Since) * 1000.0));
	State.GuidesRead.Reset();
	return false;
}

void AMwhLiveFace::ApplyGroom(int32 Slot)
{
	FGroomSlotState& State = GroomSlots[Slot];
	if (State.InFlight.IsEmpty())
	{
		return;
	}
	// (cards on half-streamed atlases are blurry, see-through quads: what is worn stays until they are in, as when the cards are turned on)
	if (WaitsForCardAtlases(Slot) || WaitsForGuides(Slot))
	{
		return;   // (TickWardrobe comes back)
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
	if (Slot == int32(EMwhGroomSlot::Hair) && Component->GroomAsset && Component->GroomAsset != Groom)
	{
		CollectReplacedLater();
	}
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
	FWardrobeFailure Failure;
	Failure.Slot = Slot;
	Failure.Wanted = Worn.Item == Item ? Worn : FMwhWornItem();   // (with its colours: a preset's, a file's)
	Failure.Wanted.Item = Item;
	Failure.Label = FString::Printf(TEXT("the %s \"%s\""), *SlotWord(Slot), *TileName(GroomLibrary, Item));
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
	AddWardrobeFailure(MoveTemp(Failure), FString::Printf(
		TEXT("The %s \"%s\" could not be loaded: the download did not finish. What you had before is back. Check your connection, then press Retry."),
		*SlotWord(Slot), *TileName(GroomLibrary, Item)));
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
	for (FGroomSlotState& State : GroomSlots)
	{
		// (a face texture whose download failed is asked for again: ApplyBakedGrooms)
		State.BakedLoading.Reset();
		State.BakedFailures = 0;
	}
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
	ForEachOutfitLayer([this](int32) { UpdateOutfitVisibility(); });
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
					State.BakedFailures = State.BakedLoading.IsEmpty() ? State.BakedFailures : 0;   // (another groom's before: this one's tries start anew)
					State.BakedLoading = Def->Name;
					TWeakObjectPtr<AMwhLiveFace> Weak(this);
					const TSoftObjectPtr<UTexture2D> Wanted = Def->BakedTexture;
					State.BakedLoad = WardrobeStreamable().RequestAsyncLoad(Wanted.ToSoftObjectPath(), FStreamableDelegate::CreateLambda([Weak, Wanted, Slot, Name = Def->Name]()
						{
							AMwhLiveFace* Self = Weak.Get();
							if (!Self)
							{
								return;
							}
							// (it did not come, a dropped connection: asked for once more)
							if (FGroomSlotState& Now = Self->GroomSlots[Slot]; !Wanted.Get() && Now.BakedLoading == Name && ++Now.BakedFailures < 2)
							{
								Now.BakedLoading.Reset();
							}
							Self->ApplyBakedGrooms();
						}), FStreamableManager::AsyncLoadHighPriority);
				}
				if (Baked.Texture)
				{
					State.BakedLoading.Reset();
					State.BakedFailures = 0;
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
	SetClayForDrag(Algo::AnyOf(OutfitLayers, [](const FMwhOutfitLayer& L) { return L.bOutfitHeldForDrag && L.WornOutfit != nullptr; }) || bClayPreview);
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

void AMwhLiveFace::GetDebugBones(TArray<FDebugBone>& Out, bool bBody) const
{
	Out.Reset();
	const USkeletalMeshComponent* Component = bBody ? BodyComponent.Get() : FaceComponent.Get();
	const USkeletalMesh* Mesh = Component ? Component->GetSkeletalMeshAsset() : nullptr;
	if (!Mesh || !Component->IsVisible())
	{
		return;
	}
	const FReferenceSkeleton& Skeleton = Mesh->GetRefSkeleton();
	const TArray<FTransform>& Pose = Component->GetComponentSpaceTransforms();
	const FTransform& ToWorld = Component->GetComponentTransform();
	// The face skeleton carries the body's chain from the root and the pelvis up to the head (the face mesh follows the body's pose): its
	// bones are the facial rig's, which hang from the head bone. Only those are the face's, and the head they hang from; drawing the chain draws a line from the
	// head down to the root at the feet through the whole body
	const int32 HeadBone = bBody ? INDEX_NONE : Skeleton.FindBoneIndex(TEXT("head"));
	// A facial bone that the pose leaves unevaluated sits at the component's origin (the feet): its place is then the head's pose carrying
	// the bone's rest place relative to the head, which is where the unposed face has it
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
	// (a bone comes after the one it hangs from)
	TArray<int32> Listed;
	Listed.Init(INDEX_NONE, Skeleton.GetNum());
	for (int32 Bone = 0; Bone < Skeleton.GetNum() && Bone < Pose.Num(); ++Bone)
	{
		const int32 Parent = Skeleton.GetParentIndex(Bone);
		const int32 Above = Parent != INDEX_NONE ? Listed[Parent] : INDEX_NONE;
		if (bBody || Bone == HeadBone || Above != INDEX_NONE)
		{
			FDebugBone& Entry = Out.AddDefaulted_GetRef();
			Entry.At = ToWorld.TransformPosition(PlaceOf(Bone));
			Entry.Parent = Above;
			Entry.Bone = Bone;
			Listed[Bone] = Out.Num() - 1;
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
			return Wardrobe.FindOutfit(Item) ? EItemState::Worn : EItemState::None;
		}
		// (the layer the item is worn on: worn once it is on screen there, loading while its fetch or fit runs)
		const int32 Layer = Wardrobe.FindOutfit(Item) ? MwhWardrobe::LayerOfKind(MwhWardrobe::KindOf(OutfitLibrary, Item)) : INDEX_NONE;
		if (Layer >= 0 && Layer < MwhWardrobe::NumOutfitLayers)
		{
			const FMwhOutfitLayer& L = OutfitLayers[Layer];
			if (L.ShownOutfit && L.ShownOutfit->Name.Equals(Item, ESearchCase::IgnoreCase))
			{
				return EItemState::Worn;
			}
			if (!L.OutfitLoading.IsEmpty() || L.bOutfitFetching || L.bOutfitPickWanted || L.bOutfitFitRunning || L.bOutfitFitWanted || L.bOutfitFitReady || L.OutfitTexturesSince >= 0.0
				|| IsWardrobeLoading())
			{
				return EItemState::Loading;
			}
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
	// (a prepared garment whose size waits for a body that nobody has asked for is fetched as far as it can be)
	if (const FPreparedItem* P = PreparedItems.Find(PreparedKey(Slot, Item)); P && !P->bIn && !(P->bSizeWanted && (BodyStatus == EBodyStatus::None || BodyStatus == EBodyStatus::Failed)))
	{
		return EItemState::Loading;
	}
	const TSet<FString>* Failed = ItemSet(FailedItems, Slot);
	const TSet<FString>* Fetched = ItemSet(FetchedItems, Slot);
	return Failed && Failed->Contains(Item) ? EItemState::Failed : Fetched && Fetched->Contains(Item) ? EItemState::Fetched : EItemState::None;
}

void AMwhLiveFace::PrepareItem(int32 Slot, const FString& Item)
{
	if (Item.IsEmpty() || MwhUnderwear::IsSportsSetItem(Item))
	{
		return;
	}
	const FString Key = PreparedKey(Slot, Item);
	if (PreparedItems.Contains(Key))
	{
		// (one whose download failed is asked for again)
		const TSet<FString>* Failed = ItemSet(FailedItems, Slot);
		if (!Failed || !Failed->Contains(Item))
		{
			return;
		}
		PreparedItems.Remove(Key);
	}
	MwhWebPrefetch::FSpec Spec;
	TArray<FSoftObjectPath> Paths;
	if (Slot == INDEX_NONE)
	{
		if (const int32 Index = OutfitLibrary ? OutfitLibrary->IndexOf(Item) : INDEX_NONE; Index != INDEX_NONE)
		{
			// (the outfit asset's own folder, as a pick's: LoadOutfit; the size for the body comes after it)
			Paths.Add(OutfitLibrary->Items[Index].Outfit.ToSoftObjectPath());
			Spec.Folders.Add(TEXT("=") + MwhWebPrefetch::FolderOf(Paths[0]));
		}
	}
	else if (const FMwhGroomItem* Def = GroomLibrary ? GroomLibrary->Find(Item) : nullptr)
	{
		// (its strands' bytes too: they are read only when it is worn, and held up the frame then)
		Paths = GroomLoadPaths(*Def);
		Spec = GroomPrefetchSpec(*Def);
	}
	if (Paths.IsEmpty() || Paths[0].IsNull())
	{
		return;
	}
	FPreparedItem& P = PreparedItems.Add(Key);
	P.Slot = Slot;
	P.Item = Item;
	MarkItem(FailedItems, Slot, Item, false);
	FetchPrepared(Key, MoveTemp(Spec), MoveTemp(Paths));
}

void AMwhLiveFace::FetchPrepared(const FString& Key, MwhWebPrefetch::FSpec&& Spec, TArray<FSoftObjectPath>&& Paths)
{
	FPreparedItem& P = PreparedItems.FindChecked(Key);
	P.Paths = MoveTemp(Paths);
	Spec.Label = TEXT("prepare ") + P.Item;
	Spec.Priority = PreparePrefetchPriority;
	P.Prefetch = MwhWebPrefetch::Start(Spec);
	if (!P.Prefetch)
	{
		LoadPrepared(Key);   // (natively, or the stock data worker; else once the bytes are in: TickPrepared)
	}
}

void AMwhLiveFace::LoadPrepared(const FString& Key)
{
	TWeakObjectPtr<AMwhLiveFace> Weak(this);
	const TSharedPtr<FStreamableHandle> Load = WardrobeStreamable().RequestAsyncLoad(PreparedItems.FindChecked(Key).Paths, FStreamableDelegate::CreateLambda([Weak, Key]()
		{
			if (AMwhLiveFace* Self = Weak.Get())
			{
				Self->OnPreparedLoaded(Key);
			}
		}), FStreamableManager::DefaultAsyncLoadPriority);
	// (the delegate may have run already, and have let the item go)
	if (FPreparedItem* P = PreparedItems.Find(Key))
	{
		P->Loads.Add(Load);
	}
}

void AMwhLiveFace::OnPreparedLoaded(const FString& Key)
{
	FPreparedItem* P = PreparedItems.Find(Key);
	if (!P)
	{
		return;
	}
	if (!P->Paths[0].ResolveObject() || ShouldFail(P->Item))
	{
		OnPrepareFailed(Key, TEXT("its download failed"));
		return;
	}
	MarkItem(FetchedItems, P->Slot, P->Item, true);
	MarkItem(FailedItems, P->Slot, P->Item, false);
	if (P->Slot == INDEX_NONE && P->Size == INDEX_NONE)
	{
		P->bSizeWanted = true;   // (a garment's asset is a small file; its size is what a wear waits for: TickPrepared)
		return;
	}
	P->bIn = true;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PREPARED item=%s ok=1 size=%d"), *P->Item, P->Size));
	if (P->Slot == INDEX_NONE && CVarReadPrepared.GetValueOnGameThread() != 0)
	{
		ReadPreparedSize(P->Item, P->Size);
	}
}

void AMwhLiveFace::OnPrepareFailed(const FString& Key, const TCHAR* Why)
{
	FPreparedItem P;
	if (!PreparedItems.RemoveAndCopyValue(Key, P))
	{
		return;
	}
	// (nothing is held: Prepare can be pressed again)
	MarkItem(FetchedItems, P.Slot, P.Item, false);
	MarkItem(FailedItems, P.Slot, P.Item, true);
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PREPARED item=%s ok=0 size=%d (%s)"), *P.Item, P.Size, Why));
}

void AMwhLiveFace::TickPrepared()
{
	using MwhWebPrefetch::EState;
	TakePreparedReads();
	TArray<FString, TInlineAllocator<4>> Keys;
	for (const TPair<FString, FPreparedItem>& Pair : PreparedItems)
	{
		if (Pair.Value.Prefetch || Pair.Value.bSizeWanted)
		{
			Keys.Add(Pair.Key);
		}
	}
	for (const FString& Key : Keys)
	{
		FPreparedItem& P = PreparedItems.FindChecked(Key);   // (a key's step changes its own entry only)
		if (P.Prefetch && !(P.bSizeWanted && CanPickOutfitSize()))
		{
			const MwhWebPrefetch::FStatus S = MwhWebPrefetch::Get(P.Prefetch);
			if (S.State == EState::Done || S.State == EState::Nothing)
			{
				MwhWebPrefetch::Release(P.Prefetch);
				P.Prefetch = 0;
				LoadPrepared(Key);
			}
			else if (S.State == EState::Failed || S.Quiet > PrefetchQuietSeconds)
			{
				MwhWebPrefetch::Cancel(P.Prefetch);
				P.Prefetch = 0;
				OnPrepareFailed(Key, S.State == EState::Failed ? TEXT("its download failed") : TEXT("its download stopped"));
			}
			continue;
		}
		if (!CanPickOutfitSize())
		{
			continue;   // (no body yet, or a change of it is on its way)
		}
		P.bSizeWanted = false;
		const int32 Index = OutfitLibrary ? OutfitLibrary->IndexOf(P.Item) : INDEX_NONE;
		const UMwhOutfit* Outfit = Index != INDEX_NONE ? OutfitLibrary->Items[Index].Outfit.Get() : nullptr;
		if (!Outfit || Outfit->Sizes.IsEmpty())
		{
			OnPrepareFailed(Key, TEXT("it has no sizes"));
			continue;
		}
		// (the size a wear takes now: the one it has or had, else the body's)
		const FMwhWornItem* Worn = Wardrobe.FindOutfit(P.Item);
		FMwhWornItem Again;
		Again.Item = P.Item;
		Wardrobe.Recall(Again);
		const int32 Size = OutfitSizeFor(*Outfit, Worn ? Worn->Size : Again.Size);
		if (Size == P.Size)
		{
			continue;   // (another body, OnWardrobeCommit, and the size fetched is still the one for it)
		}
		// (the size for the body before is let go, in or on its way: a load of it that ended later would be taken for this one's. The first load is the garment's asset)
		if (P.Prefetch)
		{
			MwhWebPrefetch::Cancel(P.Prefetch);
			P.Prefetch = 0;
		}
		while (P.Loads.Num() > 1)
		{
			CancelLoad(P.Loads.Last());
			P.Loads.Pop();
		}
		P.bIn = false;
		P.Size = Size;
		FetchPrepared(Key, OutfitSizeSpec(*Outfit, P.Size), OutfitSizePaths(*Outfit, P.Size));
	}
}

void AMwhLiveFace::UnprepareItem(int32 Slot, const FString& Item)
{
	if (FPreparedItem P; PreparedItems.RemoveAndCopyValue(PreparedKey(Slot, Item), P))
	{
		if (P.Prefetch)
		{
			MwhWebPrefetch::Cancel(P.Prefetch);
		}
		for (TSharedPtr<FStreamableHandle>& Load : P.Loads)
		{
			CancelLoad(Load);
		}
	}
	// (what is worn stays in memory: it is on screen)
	const bool bWorn = Slot == INDEX_NONE ? Wardrobe.FindOutfit(Item) != nullptr : (Slot >= 0 && Slot < MwhWardrobe::NumGroomSlots && Wardrobe.Groom(EMwhGroomSlot(Slot)).Item == Item);
	if (!bWorn)
	{
		MarkItem(FetchedItems, Slot, Item, false);
		MarkItem(FailedItems, Slot, Item, false);
	}
}

bool AMwhLiveFace::IsItemPrepared(int32 Slot, const FString& Item) const
{
	return PreparedItems.Contains(PreparedKey(Slot, Item));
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
	if (const int32 Layer = LayerOfWornSlot(Slot); Layer != INDEX_NONE)
	{
		FScopedOutfitLayer Scope(*this, Layer);
		if (FMwhWornItem* Worn = LayerWorn())
		{
			Worn->Set(Value);
			ApplyOutfitValues();
		}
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
	if (const int32 Layer = LayerOfWornSlot(Slot); Layer != INDEX_NONE)
	{
		// (the layer's garment on screen, once it is the one worn: another one being fetched shows its parameters when it is on)
		const FMwhOutfitLayer& L = OutfitLayers[Layer];
		return L.ShownOutfit && L.ShownOutfit == L.WornOutfit && L.ShownOutfit->Name.Equals(GetLayerItem(Layer), ESearchCase::IgnoreCase) && L.OutfitComponent->GetSkeletalMeshAsset()
			? &L.ShownOutfit->Params : nullptr;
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
	const int32 Layer = LayerOfWornSlot(Slot);
	static const FMwhWornItem NoneWorn;
	const FMwhWornItem* LayerItemWorn = Layer != INDEX_NONE ? MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, Layer) : nullptr;
	const FMwhWornItem& Worn = Layer != INDEX_NONE ? (LayerItemWorn ? *LayerItemWorn : NoneWorn) : Wardrobe.Groom(EMwhGroomSlot(Slot));
	if (const FMwhParamValue* Value = Worn.Find(Name))
	{
		Out = *Value;
		return true;
	}
	// the item's own value: its material's (on the first slot the parameter applies to)
	Out = FMwhParamValue();
	Out.Name = Name;
	UMeshComponent* Component = Layer != INDEX_NONE ? static_cast<UMeshComponent*>(OutfitLayers[Layer].OutfitComponent) : static_cast<UMeshComponent*>(GroomComponents[Slot]);
	const TArray<FName> SlotNames = Component->GetMaterialSlotNames();
	for (int32 Index = 0; Index < Component->GetNumMaterials(); ++Index)
	{
		UMaterialInterface* Material = Component->GetMaterial(Index);
		if (!Material || !AppliesTo(*Param, Index, SlotNames.IsValidIndex(Index) ? SlotNames[Index] : NAME_None))
		{
			continue;
		}
		return ReadMaterialValue(*Material, *Param, Out);
	}
	return false;
}

bool AMwhLiveFace::GetWornDefault(int32 Slot, FName Name, FMwhParamValue& Out) const
{
	const FMwhParamTable* Table = GetWornParamTable(Slot);
	const FMwhMaterialParam* Param = Table ? Table->Params.FindByPredicate([Name](const FMwhMaterialParam& P) { return P.Name == Name; }) : nullptr;
	if (!Param)
	{
		return false;
	}
	// what its pipeline sets on its materials before the values of what is worn (ApplyOutfitValues, ApplyGroomValues) ...
	const int32 Layer = LayerOfWornSlot(Slot);
	const FMwhParamValue* Initial = nullptr;
	if (Layer != INDEX_NONE)
	{
		Initial = OutfitLayers[Layer].ShownOutfit->InitialValues.FindByPredicate([Name](const FMwhParamValue& V) { return V.Name == Name; });
	}
	else if (const FMwhGroomItem* Def = GroomLibrary->Find(GroomSlots[Slot].Shown); Def && Param->Type != EMwhMaterialParamType::Vector)
	{
		const int32 At = Def->InitialValues.FindLastByPredicate([Param](const FMwhParamValue& V) { return V.Name == Param->MaterialParam; });
		Initial = At != INDEX_NONE ? &Def->InitialValues[At] : nullptr;
	}
	Out = Initial ? *Initial : FMwhParamValue();
	Out.Name = Name;
	if (Initial)
	{
		return true;
	}
	// ... else the item's material's own: the parent of the instance the values are set on
	UMeshComponent* Component = Layer != INDEX_NONE ? static_cast<UMeshComponent*>(OutfitLayers[Layer].OutfitComponent) : static_cast<UMeshComponent*>(GroomComponents[Slot]);
	const TArray<FName> SlotNames = Component->GetMaterialSlotNames();
	for (int32 Index = 0; Index < Component->GetNumMaterials(); ++Index)
	{
		const UMaterialInterface* Material = Component->GetMaterial(Index);
		if (Material && AppliesTo(*Param, Index, SlotNames.IsValidIndex(Index) ? SlotNames[Index] : NAME_None))
		{
			const UMaterialInstanceDynamic* Mid = Cast<UMaterialInstanceDynamic>(Material);
			return ReadMaterialValue(Mid && Mid->Parent ? *Mid->Parent : *Material, *Param, Out);
		}
	}
	return false;
}

void AMwhLiveFace::ResetWornParams(int32 Slot, TConstArrayView<FName> Names)
{
	auto Drop = [Names](FMwhWornItem& Worn) { return Worn.Values.RemoveAll([Names](const FMwhParamValue& V) { return Names.Contains(V.Name); }) > 0; };
	if (const int32 Layer = LayerOfWornSlot(Slot); Layer != INDEX_NONE)
	{
		FScopedOutfitLayer Scope(*this, Layer);
		if (FMwhWornItem* Worn = LayerWorn(); Worn && Drop(*Worn))
		{
			ApplyOutfitValues();
		}
	}
	else if (GroomSlots.IsValidIndex(Slot) && Drop(Wardrobe.Groom(EMwhGroomSlot(Slot))))
	{
		ApplyGroomValues(Slot);
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Outfits: each garment on its layer (FMwhOutfitLayer), the code below working on OL

void AMwhLiveFace::SetOutfit(const FString& Item, bool bToggle)
{
	ClearOutfitFailures(Item);
	bWardrobeLetGo = false;
	Wardrobe.bValid = true;
	const FMwhWardrobeSettings Before = Wardrobe;
	// (a garment put on the bare skin, after None: the Sports Set comes back under it, as the Creator's underwear is under its outfit; it comes off on its own tile)
	if (!Item.IsEmpty() && !MwhUnderwear::IsSportsSetItem(Item) && Wardrobe.Outfits.IsEmpty() && Look.SkinSettings.Skin.UnderwearStyle == EMwhUnderwearStyle::None)
	{
		MwhWardrobe::Wear(Wardrobe, OutfitLibrary, MwhUnderwear::SportsSetItem(), false);
	}
	// (the wardrobe's rules: the item's layers are taken from what wore them, the others stay; the same item twice is no second entry)
	MwhWardrobe::Wear(Wardrobe, OutfitLibrary, Item, bToggle);
	LoadOutfitLayers(Before);
}

void AMwhLiveFace::TakeOffOutfit(const FString& Item)
{
	const FMwhWardrobeSettings Before = Wardrobe;
	if (MwhWardrobe::TakeOff(Wardrobe, Item))
	{
		ClearOutfitFailures(Item);
		bWardrobeLetGo = false;
		Wardrobe.bValid = true;
		LoadOutfitLayers(Before);
	}
}

void AMwhLiveFace::WearOutfitParts(TConstArrayView<FMwhWornItem> Parts, bool bTakeOff)
{
	ClearOutfitFailures(FString());   // (the outfit as its tile shows it: no other garment is wanted)
	bWardrobeLetGo = false;
	Wardrobe.bValid = true;
	const FMwhWardrobeSettings Before = Wardrobe;
	if (bTakeOff)
	{
		for (const FMwhWornItem& Part : Parts)
		{
			MwhWardrobe::TakeOff(Wardrobe, Part.Item);
		}
	}
	else
	{
		// (on the bare skin the Sports Set comes back under the clothes, as under a garment picked alone: SetOutfit)
		if (Wardrobe.Outfits.IsEmpty() && Look.SkinSettings.Skin.UnderwearStyle == EMwhUnderwearStyle::None)
		{
			MwhWardrobe::Wear(Wardrobe, OutfitLibrary, MwhUnderwear::SportsSetItem(), false);
		}
		// (the outfit as its tile shows it: trousers worn before do not stay under an outfit without trousers, or two tiles would name what is worn)
		Wardrobe.Outfits.RemoveAll([this, Parts](const FMwhWornItem& W)
			{
				const bool bOff = MwhWardrobe::KindOf(OutfitLibrary, W.Item) != MwhWardrobe::KindUnderwear
					&& !Parts.ContainsByPredicate([&W](const FMwhWornItem& Part) { return Part.Item.Equals(W.Item, ESearchCase::IgnoreCase); });
				if (bOff)
				{
					Wardrobe.Keep(W);
				}
				return bOff;
			});
		MwhWardrobe::WearParts(Wardrobe, OutfitLibrary, Parts);
	}
	LoadOutfitLayers(Before);
	// (a garment worn already in other colours keeps its layer and takes the outfit's values)
	ForEachOutfitLayer([this](int32) { ApplyOutfitValues(); });
}

void AMwhLiveFace::LoadOutfitLayers(const FMwhWardrobeSettings& Before)
{
	// (the Sports Set's print is on the skin while it is worn)
	RefreshUnderwear();
	// what is on screen (with its values) is put back if the new garment cannot be loaded. All layers first: a dress whose load fails at once brings back
	// the skirt of a layer that the loop below has not come to
	ForEachOutfitLayer([this, &Before](int32 Layer)
		{
			const FMwhWornItem* Old = MwhWardrobe::WornOnLayer(Before, OutfitLibrary, Layer);
			const FString OldItem = Old ? Old->Item : FString();
			if (!OldItem.Equals(LayerItem(), ESearchCase::IgnoreCase) && (OL->ShownOutfit ? OldItem.Equals(OL->ShownOutfit->Name, ESearchCase::IgnoreCase) : OldItem.IsEmpty()))
			{
				OL->OutfitBefore = Old ? *Old : FMwhWornItem();
			}
		});
	ForEachOutfitLayer([this, &Before](int32 Layer)
		{
			const FMwhWornItem* Old = MwhWardrobe::WornOnLayer(Before, OutfitLibrary, Layer);
			const FString OldItem = Old ? Old->Item : FString();
			const FString NewItem = LayerItem();
			if (OldItem.Equals(NewItem, ESearchCase::IgnoreCase) && (NewItem.IsEmpty() || IsLayerItemWorn() || IsLayerItemComing()))
			{
				// (this layer wears what it wore, or is on its way to it. WornOutfit alone does not say so: it is the garment before while the item's is fetched,
				// and a preset that names the item of a fetch let go was skipped here for good)
				// (the same garment in another size, an undone "Outfit Size": the tick picks it; an asset still on its way takes the wardrobe's size when it is in)
				const FMwhWornItem* Now = LayerWorn();
				if (Old && Now && IsLayerItemWorn() && !Old->Size.Equals(Now->Size, ESearchCase::IgnoreCase))
				{
					OL->OutfitRetries = 0;
					OL->bOutfitPickWanted = true;
				}
				return;
			}
			OL->OutfitRetries = 0;
			LoadOutfit();
		});
	++WardrobeRevision;
	// (what is worn now, in the order worn: a page line, so the browser's console has it in the Shipping build too)
	FString Worn;
	for (const FMwhWornItem& W : Wardrobe.Outfits)
	{
		Worn += (Worn.IsEmpty() ? TEXT("") : TEXT("+")) + W.Item;
	}
	// (and the preset outfits whose tile shows selected: one at most)
	FString Tiles;
	for (const FMwhPresetOutfit& Outfit : OutfitLibrary ? OutfitLibrary->PresetOutfits : TArray<FMwhPresetOutfit>())
	{
		if (MwhWardrobe::IsPresetOutfitWorn(Wardrobe, OutfitLibrary, Outfit))
		{
			Tiles += (Tiles.IsEmpty() ? TEXT("") : TEXT("+")) + Outfit.Name.Replace(TEXT(" "), TEXT("_"));
		}
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFITS worn=%s preset_outfit=%s"), Worn.IsEmpty() ? TEXT("none") : *Worn, Tiles.IsEmpty() ? TEXT("none") : *Tiles));
}

bool AMwhLiveFace::IsLayerItemComing() const
{
	// (a load's handle lives until its OnOutfit...Loaded or OnOutfitFailed: once in, its delegate comes a frame later)
	if (!OL->bOutfitPrefetching && !OL->OutfitLoad.IsValid())
	{
		return false;
	}
	if (OL->bOutfitPickQueued)
	{
		return true;
	}
	const FString Item = LayerItem();
	return !Item.IsEmpty() && (OL->OutfitSizeLoading == INDEX_NONE ? OL->OutfitLoading.Equals(Item, ESearchCase::IgnoreCase) : IsLayerItemWorn());
}

bool AMwhLiveFace::IsReplacementComing() const
{
	if (!OL->ShownOutfit || !LayerItem().IsEmpty())
	{
		return false;
	}
	const uint8 Had = MwhWardrobe::LayersOfKind(MwhWardrobe::KindOf(OutfitLibrary, OL->ShownOutfit->Name));
	for (const FMwhOutfitLayer& Other : OutfitLayers)
	{
		const FMwhWornItem* Worn = Other.Index != OL->Index ? MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, Other.Index) : nullptr;
		// (a dress takes a skirt's place too, on another layer: MwhWardrobe::Excludes)
		if (Worn && ((MwhWardrobe::LayersOfKind(MwhWardrobe::KindOf(OutfitLibrary, Worn->Item)) & Had) != 0 || MwhWardrobe::Excludes(Worn->Item, OL->ShownOutfit->Name))
			&& OutfitLibrary && OutfitLibrary->IndexOf(Worn->Item) != INDEX_NONE
			&& !(Other.ShownOutfit && Other.ShownOutfit->Name.Equals(Worn->Item, ESearchCase::IgnoreCase)))
		{
			return true;
		}
	}
	return false;
}

void AMwhLiveFace::TickOutfitWanted()
{
	// The wardrobe says what is worn (the tiles show it); a fetch is only the way there. Whatever lets a fetch go (a pick over it, another size, a preset picked
	// over the one it was for) does not have to know whether it is still wanted: it is asked for again here. Until cycle 7a a fetch taken for another one's was
	// gone for good (Dhruv, then Walter: Walter in Dhruv's T-shirt and nothing below, the Default Garment's tile selected)
	if (bWardrobeLetGo)
	{
		return;
	}
	const FString Item = LayerItem();
	if (Item.IsEmpty())
	{
		// (nothing worn here: what is still on screen goes, once what takes its place is on)
		if ((OL->PickedOutfit() || OL->ShownOutfit) && !IsReplacementComing() && !GoesWithBottom())
		{
			LoadOutfit();
		}
		return;
	}
	if (!OutfitLibrary || OutfitLibrary->IndexOf(Item) == INDEX_NONE || OL->bOutfitPickWanted || IsLayerItemComing() || (IsLayerItemWorn() && !OL->NextOutfit && OL->OutfitMesh))
	{
		return;
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_ASKED_AGAIN item=%s layer=%d on_screen=%s"), *Item, OL->Index, OL->ShownOutfit ? *OL->ShownOutfit->Name : TEXT("none")));
	LoadOutfit();
}

void AMwhLiveFace::TickGroomsWanted()
{
	for (int32 Slot = 0; Slot < GroomSlots.Num() && !bWardrobeLetGo; ++Slot)
	{
		const FString Item = Wardrobe.Groom(EMwhGroomSlot(Slot)).Item;
		const FGroomSlotState& State = GroomSlots[Slot];
		if (!Item.IsEmpty() && State.Shown != Item && State.InFlight.IsEmpty() && GroomLibrary && GroomLibrary->Find(Item))
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_GROOM_ASKED_AGAIN slot=%s item=%s"), MwhWardrobe::SlotName(EMwhGroomSlot(Slot)), *Item));
			LoadGroom(Slot);
		}
	}
}

void AMwhLiveFace::LogOnScreen(bool bAlways)
{
	uint32 Hash = 1;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		const FMwhWornItem* Worn = MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, L.Index);
		Hash = HashCombine(Hash, HashCombine(Worn ? GetTypeHash(Worn->Item) : 0u, IsLayerShown(L) ? GetTypeHash(L.ShownOutfit.Get()) : 0u));
	}
	for (int32 Slot = 0; Slot < GroomSlots.Num(); ++Slot)
	{
		Hash = HashCombine(Hash, HashCombine(GetTypeHash(Wardrobe.Groom(EMwhGroomSlot(Slot)).Item), GetTypeHash(GroomSlots[Slot].Shown)));
	}
	if (Hash == OnScreenHash && !bAlways)
	{
		return;
	}
	OnScreenHash = Hash;
	FString Garments, Grooms;
	bool bSame = true;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		const FMwhWornItem* Worn = MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, L.Index);
		const FString Wanted = Worn ? Worn->Item : FString();
		const FString Shown = IsLayerShown(L) && L.ShownOutfit ? L.ShownOutfit->Name : FString();
		bSame &= Wanted.Equals(Shown, ESearchCase::IgnoreCase);
		Garments += (Shown.IsEmpty() ? TEXT("") : Garments.IsEmpty() ? TEXT("") : TEXT("+")) + Shown;
	}
	for (int32 Slot = 0; Slot < GroomSlots.Num(); ++Slot)
	{
		bSame &= Wardrobe.Groom(EMwhGroomSlot(Slot)).Item.Equals(GroomSlots[Slot].Shown, ESearchCase::IgnoreCase);
		Grooms += (Grooms.IsEmpty() ? TEXT("") : TEXT("+")) + (GroomSlots[Slot].Shown.IsEmpty() ? FString(TEXT("-")) : GroomSlots[Slot].Shown);
	}
	// (the Default Garment and the legacy garments by layer; a tile shows selected by the wardrobe, which "worn" names)
	FString Worn;
	for (const FMwhWornItem& W : Wardrobe.Outfits)
	{
		Worn += (Worn.IsEmpty() ? TEXT("") : TEXT("+")) + W.Item;
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN %s same=%d garments=%s worn=%s grooms=%s"), bAlways ? TEXT("MWH_SETTLED") : TEXT("MWH_ON_SCREEN"), bSame ? 1 : 0,
		Garments.IsEmpty() ? TEXT("none") : *Garments, Worn.IsEmpty() ? TEXT("none") : *Worn, *Grooms));
}

void AMwhLiveFace::RefitInnerLayers()
{
	if (CVarOutfitTuck.GetValueOnGameThread() == 0)
	{
		return;
	}
	const int32 Over = OL->Index;
	for (int32 Layer = 0; Layer < MwhWardrobe::NumOutfitLayers; ++Layer)
	{
		FScopedOutfitLayer Scope(*this, Layer);
		if (MwhWardrobe::LiesOver(Over, Layer))
		{
			WantOutfitRefit(/*bOver*/ true);
		}
	}
}

void AMwhLiveFace::WantOutfitRefit(bool bOver)
{
	if (!OL->WornOutfit || !OL->OutfitMesh)
	{
		return;
	}
	bool bOwn = !bOver;
	if (!OL->bOutfitFitRunning)
	{
		const EMwhOutfitRefit Need = OutfitRefitNeed();
		if (Need == EMwhOutfitRefit::None)
		{
			return;
		}
		bOwn = Need == EMwhOutfitRefit::Own;
	}
	// (TickOutfitLayer launches it in a frame of its own; while one runs, once that is in, if it is still needed then)
	OL->bOutfitFitWanted = true;
	OL->bOutfitOwnWanted |= bOwn;
}

uint32 AMwhLiveFace::OutfitFitSettings() const
{
	return HashCombine(HashOutfitVariables(), GetTypeHash(OutfitBodyThinness()));
}

EMwhOutfitRefit AMwhLiveFace::OutfitRefitNeed() const
{
	const FMwhOutfitFitInputs* Made = OL->OutfitFitInputs.Get();
	TArray<FVector3f> Targets;
	if (!Made || !OL->WornOutfit || !OL->WornSizeData || Made->BodySerial != BodySurfaceSerial || Made->Settings != OutfitFitSettings() || (Made->bPosesMissing && OutfitPoses.IsValid())
		|| !MwhOutfitFit::Targets(*OL->WornSizeData, FaceLods, BodyLod0, Targets) || !AllStay(Made->Targets, Targets, SamplesStayCm))
	{
		return EMwhOutfitRefit::Own;
	}
	// (the face counts where the garment reaches it: a nose or an eye changes nothing on a T-shirt)
	const TConstArrayView<FVector3f> Face = FaceLods.IsValidIndex(Made->FaceLod) ? MakeArrayView(FaceLods[Made->FaceLod]) : TConstArrayView<FVector3f>();
	bool bFaceStays = Face.Num() == Made->FaceCount;
	for (int32 Index = 0; bFaceStays && Index < Made->FaceVertices.Num(); ++Index)
	{
		bFaceStays = FVector3f::DistSquared(Face[Made->FaceVertices[Index]], Made->Face[Index]) <= FaceStayCm * FaceStayCm;
	}
	if (!bFaceStays || Made->Inner != OtherGarmentsNear(Made->Box, /*bOver*/ false))
	{
		return EMwhOutfitRefit::Own;
	}
	// (or pressed in for a top that is gone by now and whose shape is still the one over it: BottomPressCm)
	if (OL->Index == MwhWardrobe::LayerBottom && !OL->WornOutfit->bDrapes && Made->PressCm != BottomPressCm())
	{
		return EMwhOutfitRefit::Under;
	}
	// (or fitted under what lies over it now but its cloth shaped under something else: bOutfitClothOther, that of the fit on screen, which says nothing of one that waits for its textures)
	return (OL->bOutfitClothOther && !OL->bOutfitFitReady) || Made->Outer != OtherGarmentsNear(Made->Box, /*bOver*/ true) ? EMwhOutfitRefit::Under : EMwhOutfitRefit::None;
}

bool AMwhLiveFace::IsOutfitFitHeld(bool bOwn) const
{
	if (IsBodyChanging())
	{
		return true;
	}
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (L.Index == OL->Index || !L.WornOutfit || !L.OutfitMesh)
		{
			continue;
		}
		// (no two layers wait for each other: a garment whose own shape changes waits for ones under it alone, the others for those and for the ones over them)
		const bool bWait = MwhWardrobe::LiesOver(OL->Index, L.Index)
			? (L.bOutfitFitWanted && L.bOutfitOwnWanted) || (L.bOutfitFitRunning && L.bOutfitFittingOwn) || (L.bOutfitPickWanted && CanPickOutfitSize())
			: !bOwn && (L.bOutfitFitWanted || L.bOutfitFitRunning);
		if (bWait)
		{
			return true;
		}
	}
	return false;
}

namespace
{
	/** Whether a fit's lift over the garments under it was stopped somewhere (mwh.Outfit.LiftRoundsMm): there they stand in front of it until they are fitted behind it */
	bool IsLiftCut(const FMwhOutfitFitResult& Fit)
	{
		const float MostCm = 0.1f * CVarOutfitLiftRoundsMm.GetValueOnGameThread();
		return MostCm > 0.f && Fit.LiftedMostCm > MostCm - 0.01f;
	}

	/** The fit of a top that is in but not on screen yet (AMwhLiveFace::WaitsForBottom): what the garments under it are fitted to then. None: OutfitLod0 is */
	const FMwhOutfitFitResult* WaitingTop(const FMwhOutfitLayer& L)
	{
		const FMwhOutfitFitResult* Next = L.OutfitToPublish.Get();
		return L.Index == MwhWardrobe::LayerTop && L.bOutfitFitReady && L.OutfitTexturesSince < 0.0 && Next && L.OutfitMesh && Next->Mesh.Get() == L.OutfitMesh.Get() && !Next->Positions.IsEmpty() ? Next : nullptr;
	}
}

const TArray<FVector3f>& AMwhLiveFace::ShapeOver(const FMwhOutfitLayer& L) const
{
	const FMwhOutfitFitResult* Next = WaitingTop(L);
	return Next ? Next->Positions[0] : L.OutfitLod0;
}

uint32 AMwhLiveFace::OtherGarmentsNear(const FBox3f& Box, bool bOver) const
{
	uint32 Hash = HashOfNoGarment;
	if (CVarOutfitTuck.GetValueOnGameThread() == 0 || (!bOver && CVarOutfitLiftMm.GetValueOnGameThread() <= 0.f))
	{
		return Hash;
	}
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		const TArray<FVector3f>& Vertices = bOver ? ShapeOver(L) : L.OutfitOwnLod0;
		if ((bOver ? MwhWardrobe::LiesOver(L.Index, OL->Index) : MwhWardrobe::LiesOver(OL->Index, L.Index)) && L.WornOutfit && !Vertices.IsEmpty() && MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, L.Index))
		{
			Hash = HashGarmentNear(Hash, Vertices, Box);
		}
	}
	return Hash;
}

void AMwhLiveFace::GatherInnerLayers(int32 Layer, TArray<FVector3f>& Out, TArray<MwhOutfitFit::FWeights>& OutWeights, TArray<FVector3f>* OutNormals) const
{
	for (int32 Under = 0; Under < MwhWardrobe::NumOutfitLayers; ++Under)
	{
		if (!MwhWardrobe::LiesOver(Layer, Under))
		{
			continue;
		}
		const FMwhOutfitLayer& L = OutfitLayers[Under];
		// (not a garment that only stays on screen until the one that replaces it is fitted: IsReplacementComing)
		if (L.WornOutfit && !L.OutfitOwnLod0.IsEmpty() && MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, Under))
		{
			Out.Append(L.OutfitOwnLod0);
			OutWeights.Append(L.OutfitOwnWeights);
			if (OutNormals)
			{
				TArray<FVector3f> Normals;
				Normals.Init(FVector3f::ZeroVector, L.OutfitOwnLod0.Num());
				if (const MwhOutfitFit::FTopology* Known = L.OutfitTopology.Get(); Known && Known->Lods.IsValidIndex(0))
				{
					MwhOutfitFit::OutwardNormals(Known->Lods[0], L.OutfitOwnLod0, 0.f, Normals);
				}
				OutNormals->Append(Normals);
			}
		}
	}
}

void AMwhLiveFace::GatherOuterLayers(int32 Layer, TArray<FVector3f>& OutAll, TArray<FVector3f>& Out, TArray<FVector3f>& OutStill, TArray<TWeakObjectPtr<USkeletalMesh>>& OutMeshes) const
{
	for (int32 Over = 0; Over < MwhWardrobe::NumOutfitLayers; ++Over)
	{
		const FMwhOutfitLayer& L = OutfitLayers[Over];
		const FMwhOutfitFitResult* Next = WaitingTop(L);
		const TArray<FVector3f>& Shape = ShapeOver(L);
		const UMwhOutfit* Drawn = Next ? L.WornOutfit.Get() : L.ShownOutfit.Get();
		if (!MwhWardrobe::LiesOver(Over, Layer) || !L.WornOutfit || Shape.IsEmpty() || !MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, Over))
		{
			continue;
		}
		OutAll.Append(Shape);
		OutMeshes.Emplace(Next ? L.OutfitMesh.Get() : L.OutfitComponent ? L.OutfitComponent->GetSkeletalMeshAsset() : nullptr);
		if (Over == MwhWardrobe::LayerOuter)
		{
			// (a coat's part that swings open covers nothing: what is under it is drawn and keeps its shape. What lies deep in from its edges: MwhOutfitFit::UnderShell)
			const int32 First = Out.Num();
			AppendLayerVertices(L, /*bSwinging*/ false, Out);
			OutStill.Append(Out.GetData() + First, Out.Num() - First);
			continue;
		}
		Out.Append(Shape);
		if (!Drawn || !Drawn->bDrapes || CVarOutfitCoverSwinging.GetValueOnGameThread() != 0)
		{
			OutStill.Append(Shape);
			continue;
		}
		// (what of it is fitted and skins as the body does: UMwhOutfitSizeData::OwnShare. Without that, while its next size is on its way: none of it)
		const TArray<uint8>* Hangs = L.WornOutfit.Get() == Drawn && L.WornSizeData && L.WornSizeData->OwnShare.IsValidIndex(0) ? &L.WornSizeData->OwnShare[0].Values : nullptr;
		if (Hangs && Hangs->Num() == Shape.Num())
		{
			constexpr uint8 HoldsStill = 25;
			for (int32 V = 0; V < Hangs->Num(); ++V)
			{
				if ((*Hangs)[V] <= HoldsStill)
				{
					OutStill.Add(Shape[V]);
				}
			}
		}
	}
}

bool AMwhLiveFace::IsOutfitCutCovered() const
{
	return Algo::AllOf(OL->OutfitCutFor, [this](const TWeakObjectPtr<USkeletalMesh>& Mesh)
		{
			return Mesh.IsValid() && Algo::AnyOf(OutfitLayers, [this, &Mesh](const FMwhOutfitLayer& L)
				{
					return MwhWardrobe::LiesOver(L.Index, OL->Index) && IsLayerShown(L) && L.OutfitComponent->GetSkeletalMeshAsset() == Mesh.Get();
				});
		});
}

void AMwhLiveFace::RefitOuterLayers()
{
	if (CVarOutfitTuck.GetValueOnGameThread() == 0 || CVarOutfitLiftMm.GetValueOnGameThread() <= 0.f)
	{
		return;
	}
	const int32 Under = OL->Index;
	for (int32 Layer = 0; Layer < MwhWardrobe::NumOutfitLayers; ++Layer)
	{
		FScopedOutfitLayer Scope(*this, Layer);
		if (MwhWardrobe::LiesOver(Layer, Under))
		{
			WantOutfitRefit(/*bOver*/ false);
		}
	}
}

void AMwhLiveFace::SetOutfitSize(const FString& Size, const FString& Item)
{
	const int32 Layer = Item.IsEmpty() ? MwhWardrobe::LayerTop : MwhWardrobe::LayerOfKind(MwhWardrobe::KindOf(OutfitLibrary, Item));
	if (Layer < 0 || Layer >= MwhWardrobe::NumOutfitLayers)
	{
		return;
	}
	FScopedOutfitLayer Scope(*this, Layer);
	FMwhWornItem* Worn = LayerWorn();
	if (!Worn)
	{
		return;
	}
	ClearOutfitFailures(Worn->Item);   // (a new pick)
	OL->OutfitRetries = 0;
	Worn->Size = Size;
	Wardrobe.bValid = true;
	// (a garment whose asset is still on its way takes the size when it is in)
	if (IsLayerItemWorn())
	{
		PickOutfitSize();
	}
}

void AMwhLiveFace::LoadOutfit()
{
	// (OL's garment; the Sports Set is on no layer: its print on the skin is set by LoadOutfitLayers)
	const FString Item = LayerItem();
	if (OL->OutfitWaitsSince >= 0.0 && OL->bOutfitWaitsToGo != Item.IsEmpty())
	{
		// (a top that waits to come on is taken off, or one that waits to go is picked again or another in its place)
		EndBottomWait();
	}
	if (OL->bOutfitPrefetching)
	{
		// a prefetch is let go at once (its downloads stop): the new pick starts now
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_LET_GO %ls (prefetch)", *OL->OutfitLoading);
		DropOutfitPrefetch(true);
	}
	if (OL->OutfitLoad.IsValid() && OL->OutfitLoad->IsLoadingInProgress())
	{
		if (!Item.IsEmpty())
		{
			// one fetch at a time (a package load cannot be stopped): the pick is looked at again once this one is in
			OL->bOutfitPickQueued = true;
			return;
		}
		// taking the outfit off does not wait: the fetch is let go (the engine finishes reading the package; it is not shown)
		OL->OutfitLoad->CancelHandle();
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_LET_GO %ls", *OL->OutfitLoading);
	}
	OL->OutfitLoad.Reset();
	OL->OutfitLoading.Reset();
	OL->OutfitSizeLoading = INDEX_NONE;
	DropOutfitPrefetch(true);
	OL->bOutfitFetching = false;
	OL->bOutfitPickQueued = false;
	OL->bOutfitPickWanted = false;
	if (OL->NextOutfit && !OL->NextOutfit->Name.Equals(Item, ESearchCase::IgnoreCase))
	{
		OL->NextOutfit = nullptr;   // (picked over before a size of it was in)
	}
	if (Item.IsEmpty() && (IsReplacementComing() || GoesWithBottom()))
	{
		// (what replaces it is fetched first: it stays on screen until then, as a garment does on its own layer; TickOutfitWanted takes it off)
		return;
	}
	const int32 Index = OutfitLibrary && !Item.IsEmpty() ? OutfitLibrary->IndexOf(Item) : INDEX_NONE;
	// (the Sports Set is no garment: nothing is fitted, the skin shows its print)
	const bool bSportsSet = MwhUnderwear::IsSportsSetItem(Item);
	if (Index == INDEX_NONE)
	{
		if (!Item.IsEmpty() && !bSportsSet)
		{
			UE_LOGF(LogMwhWardrobe, Warning, "MWH outfit %ls is not in this build", *Item);
		}
		OL->OutfitComponent->SetVisibility(false);
		if (Secondary)
		{
			Secondary->RemoveClothWearer(OL->OutfitComponent);
		}
		if (OL->ShownOutfit)
		{
			CollectReplacedLater();
		}
		OL->OutfitComponent->SetSkeletalMeshAsset(nullptr);
		// (the material instances hold the garment's textures, and the layer its hidden-face map, kept at full size: about 120 MB stayed on the GPU until another garment came here)
		OL->OutfitComponent->EmptyOverrideMaterials();
		OL->ShownBodyHiddenFaces = nullptr;
		OL->WornOutfit = nullptr;
		OL->ShownOutfit = nullptr;
		UpdateCoveredUnderwear();
		OL->OutfitMesh = nullptr;
		OL->WornSizeData = nullptr;
		DropReadyFit();
		// (the hair meets the body's colliders as they are, not grown by a garment)
		bHairCapsulesDirty = true;
		OL->OutfitRest.Reset();
		OL->OutfitTopology.Reset();
		OL->OutfitLod0.Reset();
		OL->OutfitOwnLod0.Reset();
		OL->OutfitSize = INDEX_NONE;
		OL->OutfitTexturesSince = -1.0;
		OL->bOutfitFitShown = false;
		OL->bOutfitHeldForDrag = false;
		OL->bOutfitFitWanted = false;
		OL->bOutfitOwnWanted = false;
		OL->OutfitWaitsSince = -1.0;
		ApplyHiddenFaces();
		// (the garments that were under this one, and the ones lifted over it, are fitted again without it)
		RefitOuterLayers();
		RefitInnerLayers();
		++WardrobeRevision;
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT item=%ls layer=%d", bSportsSet ? *Item : TEXT("none"), OL->Index);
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
	if (IsLayerItemWorn())
	{
		// (picked again while its textures are still on their way: their sign comes back, until UpdateOutfitVisibility has them)
		OL->bOutfitFetching = OL->OutfitTexturesSince >= 0.0 && !OL->NextOutfit;
		PickOutfitSize();
		RefitInnerLayers();   // (picked again before it was gone, GoesWithBottom: what is under it is on its way out from behind it)
		return;
	}
	OL->OutfitRequestedAt = FPlatformTime::Seconds();
	OL->OutfitFirstFrameMs = -1.0;
	OL->OutfitLoading = Item;
	OL->OutfitStalledSince = -1.0;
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
	OL->OutfitPrefetch = MwhWebPrefetch::Start(Spec);
	if (!OL->OutfitPrefetch)
	{
		return false;
	}
	OL->bOutfitPrefetching = true;
	OL->bOutfitFetching = true;
	OL->OutfitPrefetchLoaded = 0;
	OL->OutfitPrefetchTotal = 0;
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_PREFETCH %ls %ls", *Spec.Label, *MemoryLine());
	return true;
}

void AMwhLiveFace::DropOutfitPrefetch(bool bCancel)
{
	if (OL->OutfitPrefetch)
	{
		bCancel ? MwhWebPrefetch::Cancel(OL->OutfitPrefetch) : MwhWebPrefetch::Release(OL->OutfitPrefetch);
	}
	OL->OutfitPrefetch = 0;
	OL->bOutfitPrefetching = false;
}

void AMwhLiveFace::StartOutfitAssetLoad()
{
	const FString Item = OL->OutfitLoading;
	const int32 Index = OutfitLibrary ? OutfitLibrary->IndexOf(Item) : INDEX_NONE;
	if (Index == INDEX_NONE)
	{
		return;
	}
	const FSoftObjectPath Path = OutfitLibrary->Items[Index].Outfit.ToSoftObjectPath();
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_LOAD item=%ls %ls", *Item, *MemoryLine());
	TWeakObjectPtr<AMwhLiveFace> Weak(this);
	const int32 Layer = OL->Index;
	OL->OutfitLoad = WardrobeStreamable().RequestAsyncLoad(Path, FStreamableDelegate::CreateLambda([Weak, Item, Layer]()
		{
			AMwhLiveFace* Self = Weak.Get();
			if (Self && Self->OutfitLayers[Layer].OutfitLoading == Item)
			{
				FScopedOutfitLayer Scope(*Self, Layer);
				Self->OnOutfitAssetLoaded();
			}
		}), FStreamableManager::AsyncLoadHighPriority);
	const bool bLoading = OL->OutfitLoad.IsValid() && OL->OutfitLoad->IsLoadingInProgress();
	OL->bOutfitFetching = bLoading || OL->OutfitPrefetch != 0;
	OL->OutfitFailuresAtLoad = OL->OutfitPrefetch ? MwhWebPrefetch::Get(OL->OutfitPrefetch).Failures : 0;
	OL->OutfitStalledSince = -1.0;
	if (!bLoading)
	{
		OnOutfitAssetLoaded();
	}
}

void AMwhLiveFace::OnOutfitAssetLoaded()
{
	if (OL->OutfitLoading.IsEmpty())
	{
		return;
	}
	const FString Item = OL->OutfitLoading;
	OL->OutfitLoad.Reset();
	OL->OutfitLoading.Reset();
	DropOutfitPrefetch(false);
	if (OL->bOutfitPickQueued)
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
	// (the garment on screen stays the worn one until a size of this one is in, seconds in the browser: it lost its trim, its correctives and its fits to the body here)
	OL->NextOutfit = Outfit != OL->WornOutfit ? Outfit : nullptr;
	PickOutfitSize();
}

void AMwhLiveFace::OnOutfitFailed(const FString& Why)
{
	const FString Item = LayerItem();
	UE_LOGF(LogMwhWardrobe, Error, "UE_RUN MWH_OUTFIT_FAILED item=%ls retry=%d (%ls)", *Item, OL->OutfitRetries, *Why);
	MarkItem(FailedItems, INDEX_NONE, Item, true);
	++WardrobeRevision;
	OL->bOutfitFetching = false;
	OL->OutfitLoad.Reset();
	OL->OutfitLoading.Reset();
	DropOutfitPrefetch(true);
	OL->bOutfitPickWanted = false;
	if (OL->OutfitRetries < 1)
	{
		// once more (a dropped connection): from the start, the outfit asset is fetched again if it was the one that failed
		++OL->OutfitRetries;
		LoadOutfit();
		return;
	}
	OL->OutfitRetries = 0;
	const FString Label = MwhWardrobe::OutfitLabel(OutfitLibrary, Item);
	FMwhWornItem* Worn = LayerWorn();
	FWardrobeFailure Failure;
	Failure.Slot = MwhLiveOutfitSlot(OL->Index);
	Failure.Wanted = Worn ? *Worn : FMwhWornItem();   // (with its colours and its size)
	Failure.Label = FString::Printf(TEXT("the outfit \"%s\""), *Label);
	if (Worn && IsLayerItemWorn() && !OL->NextOutfit && OL->OutfitMesh)
	{
		// only another size of the garment that is worn: it stays on in the size it has, fitted to the body as it is now
		Failure.bSize = true;
		Worn->Size = OL->OutfitSizeAsked;
		MarkItem(FailedItems, INDEX_NONE, Item, false);
		AddWardrobeFailure(MoveTemp(Failure), FString::Printf(
			TEXT("Another size of the outfit \"%s\" could not be loaded: the download did not finish. It stays in the size it has. Check your connection, then press Retry."), *Label));
		LaunchOutfitFit();
		return;
	}
	AddWardrobeFailure(MoveTemp(Failure), FString::Printf(
		TEXT("The outfit \"%s\" could not be loaded: the download did not finish. Check your connection, then press Retry."), *Label));
	// what the layer wore before (it is in memory: it comes back at once); nothing if that is the garment that failed
	RestoreLayerBefore(Item);
}

void AMwhLiveFace::RestoreLayerBefore(const FString& Failed)
{
	const FMwhWardrobeSettings Before = Wardrobe;
	const FMwhWornItem Back = OL->OutfitBefore;
	// (the garments of other layers it took the place of, still on screen: they come back too. A full outfit over a top and trousers)
	TArray<FMwhWornItem> Replaced;
	for (int32 Other = 0; Other < MwhWardrobe::NumOutfitLayers; ++Other)
	{
		FScopedOutfitLayer Scope(*this, Other);
		if (IsReplacementComing() && OL->OutfitBefore.Item.Equals(OL->ShownOutfit->Name, ESearchCase::IgnoreCase))
		{
			Replaced.Add(OL->OutfitBefore);
		}
	}
	MwhWardrobe::TakeOff(Wardrobe, Failed);
	if (!Back.Item.IsEmpty() && !Back.Item.Equals(Failed, ESearchCase::IgnoreCase) && MwhWardrobe::Wear(Wardrobe, OutfitLibrary, Back.Item, /*bToggle*/ false))
	{
		if (FMwhWornItem* Worn = Wardrobe.FindOutfit(Back.Item))
		{
			*Worn = Back;
		}
	}
	for (const FMwhWornItem& Item : Replaced)
	{
		if (!Wardrobe.FindOutfit(Item.Item) && MwhWardrobe::Wear(Wardrobe, OutfitLibrary, Item.Item, /*bToggle*/ false))
		{
			if (FMwhWornItem* Worn = Wardrobe.FindOutfit(Item.Item))
			{
				*Worn = Item;
			}
		}
	}
	// (what failed is let go; the garment on screen is still the worn one, with its size and its fit: LoadOutfitLayers goes on with it)
	OL->NextOutfit = nullptr;
	LoadOutfitLayers(Before);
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
	// (nor while the fetches are let go for a preset on its way: it sets its own)
	return BodyStatus == EBodyStatus::Ready && !BodyConstraints.IsEmpty() && !BodyLod0.IsEmpty() && !bTaskRunning && HeldResults == 0 && Pending.IsEmpty()
		&& BodyCommitsInFlight == 0 && !bWardrobeLetGo;
}

int32 AMwhLiveFace::OutfitSizeFor(const UMwhOutfit& Outfit, const FString& Wanted) const
{
	int32 Size = Wanted.IsEmpty() ? INDEX_NONE
		: Outfit.Sizes.IndexOfByPredicate([&Wanted](const FMwhOutfitSize& S) { return S.Name.Equals(Wanted, ESearchCase::IgnoreCase); });
	if (Size == INDEX_NONE)
	{
		// a legacy garment: the size made for the body type nearest to this body at the outfit's descriptor vertices, in shape (mwh.Outfit.SizeByShape) or as it stands
		const int32 ByShape = CVarOutfitSizeByShape.GetValueOnGameThread();
		double Off = 0.0;
		Size = LegacySizeFor(Outfit, BodyLod0, ByShape != 0, 0, &Off);
		// (a fixed body type has a sex, and the sizes are named after the types: f_med_nrw, m_tal_ovw. The other sex's size is another cut, and on the tall thin man
		// the women's slacks and yoga pants, his nearest shapes, came out worse than the men's, which are 1.05 and 1.14 times as far off: the nearest shape of the own
		// sex is taken up to 1.3 times. The heavy women's own shirts are 1.4 times as far off as the short heavy man's, and came out worse. The blendable body has no
		// sex to read here: its nearest shape decides)
		if (ByShape == 1 && Outfit.Sizes.IsValidIndex(Size) && GetBodyType() != MwhBodyTypes::Blendable)
		{
			const double OwnSexTimes = FMath::Max(double(CVarOutfitSizeOwnSex.GetValueOnGameThread()), 1.0);
			const TCHAR Sex = SexOf(MwhBodyTypes::FixedName(GetBodyType()));
			const TCHAR SizeSex = SexOf(Outfit.Sizes[Size].Name);
			if (Sex != 0 && SizeSex != 0 && SizeSex != Sex)
			{
				double OwnOff = 0.0;
				const int32 Own = LegacySizeFor(Outfit, BodyLod0, true, Sex, &OwnOff);
				if (Own != INDEX_NONE && OwnOff <= OwnSexTimes * OwnSexTimes * Off)
				{
					Size = Own;
				}
			}
		}
	}
	if (Size == INDEX_NONE)
	{
		TArray<const TMap<FString, float>*> Measurements;
		for (const FMwhOutfitSize& S : Outfit.Sizes)
		{
			Measurements.Add(&S.Measurements);
		}
		Size = FMath::Max(0, MwhOutfitFit::ClosestSize(Measurements, BodyMeasurements()));
	}
	return Size;
}

void AMwhLiveFace::PickOutfitSize()
{
	const UMwhOutfit* Outfit = OL->PickedOutfit();
	if (!Outfit)
	{
		return;
	}
	if (!CanPickOutfitSize())
	{
		OL->bOutfitPickWanted = true;
		return;
	}
	OL->bOutfitPickWanted = false;
	if (!IsLayerItemWorn())
	{
		// The garment on screen is not the layer's any more: the one that takes its place is on its way (or asked for again, TickOutfitWanted). It follows the
		// body in the size it has until then; no size is fetched for it. (It was, and the new garment's prefetch, taken for another size's, was let go)
		LaunchOutfitFit();
		return;
	}
	const FMwhWornItem* Worn = LayerWorn();
	const FString Wanted = Worn ? Worn->Size : FString();
	const int32 Size = OutfitSizeFor(*Outfit, Wanted);
	if (Size == OL->OutfitSize && OL->OutfitMesh && !OL->NextOutfit)
	{
		OL->OutfitSizeAsked = Wanted;
		if (OL->bOutfitPrefetching)
		{
			DropOutfitPrefetch(true);   // (another size was being fetched: this one is in memory)
			OL->OutfitLoading.Reset();
			OL->OutfitSizeLoading = INDEX_NONE;
			OL->bOutfitFetching = false;
		}
		else if (OL->OutfitLoad.IsValid() && OL->OutfitSizeLoading != INDEX_NONE)
		{
			OL->bOutfitPickQueued = true;   // (another size's package load cannot be stopped: the size is picked again when it is in, or it would be put on)
		}
		DropSizeFailure(*Outfit, Size);
		LaunchOutfitFit();
		return;
	}
	if (OL->bOutfitPrefetching)
	{
		if (OL->OutfitSizeLoading == Size)
		{
			return;   // (on its way)
		}
		DropOutfitPrefetch(true);   // (another size's prefetch is let go: this one starts now)
	}
	if (OL->OutfitLoad.IsValid() && OL->OutfitLoad->IsLoadingInProgress())
	{
		// (a fetch is on its way: the size is picked again once it is in)
		OL->bOutfitPickQueued = true;
		return;
	}
	// (another size whose package is in and whose mesh is being read is let go too: left here, its end went on with this size while that was still being fetched, called it
	// failed and used up its one retry; TakeOutfitRead)
	OL->OutfitLoad.Reset();
	DropOutfitPrefetch(false);
	OL->OutfitRequestedAt = FPlatformTime::Seconds();
	OL->OutfitFirstFrameMs = -1.0;
	OL->OutfitSizeLoading = Size;
	OL->OutfitLoading = Outfit->Name + TEXT(" ") + Outfit->Sizes[Size].Name;
	OL->OutfitStalledSince = -1.0;
	if (!Outfit->Sizes[Size].Data.Get())
	{
		MwhWebPrefetch::FSpec Spec = OutfitSizeSpec(*Outfit, Size);
		Spec.Label = OL->OutfitLoading;
		if (StartOutfitPrefetch(Spec))
		{
			return;
		}
	}
	StartOutfitSizeLoad(Size);
}

void AMwhLiveFace::PickOutfitSizeForBody()
{
	const int32 Serial = OL->OutfitFitSerial;
	PickOutfitSize();
	// (a size in memory is on in a moment, and the size worn is fitted by the pick itself; one that has to be fetched takes seconds in the browser, and until then the clothes
	// stayed gone after a body drag. Its fit takes this one's place as it did)
	if (CVarOutfitFitWhileFetching.GetValueOnGameThread() != 0 && OL->OutfitFitSerial == Serial && !OL->bOutfitFitWanted && !OL->bOutfitPickWanted && OL->bOutfitFetching
		&& !OL->OutfitLoading.IsEmpty() && OL->OutfitMesh && OL->OutfitComponent->GetSkeletalMeshAsset() == OL->OutfitMesh)
	{
		LaunchOutfitFit();
	}
}

void AMwhLiveFace::StartOutfitSizeLoad(int32 Size)
{
	const UMwhOutfit* Outfit = OL->PickedOutfit();
	if (!Outfit || !Outfit->Sizes.IsValidIndex(Size))
	{
		return;
	}
	const TArray<FSoftObjectPath> Paths = OutfitSizePaths(*Outfit, Size);
	if (Outfit->ClearanceCm > 0.f)
	{
		ReadOutfitPoses();   // (a legacy garment's fit needs them)
	}
	const FString Loading = OL->OutfitLoading;
	// (by_shape, by_distance: what each rule of mwh.Outfit.SizeByShape picks for this body, whichever is on and whatever size was asked for by name; "-": a garment
	// without descriptors)
	const int32 ByShape = LegacySizeFor(*Outfit, BodyLod0, true);
	const int32 ByDistance = LegacySizeFor(*Outfit, BodyLod0, false);
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_SIZE_LOAD item=%ls size=%ls %ls by_shape=%ls by_distance=%ls", *Outfit->Name, *Outfit->Sizes[Size].Name, *MemoryLine(),
		Outfit->Sizes.IsValidIndex(ByShape) ? *Outfit->Sizes[ByShape].Name : TEXT("-"), Outfit->Sizes.IsValidIndex(ByDistance) ? *Outfit->Sizes[ByDistance].Name : TEXT("-"));
	TWeakObjectPtr<AMwhLiveFace> Weak(this);
	const int32 Layer = OL->Index;
	OL->OutfitLoad = WardrobeStreamable().RequestAsyncLoad(Paths, FStreamableDelegate::CreateLambda([Weak, Size, Loading, Layer]()
		{
			AMwhLiveFace* Self = Weak.Get();
			if (Self && Self->OutfitLayers[Layer].OutfitLoading == Loading && Self->OutfitLayers[Layer].OutfitSizeLoading == Size)
			{
				FScopedOutfitLayer Scope(*Self, Layer);
				Self->ReadOutfitSize(Size);
			}
		}), FStreamableManager::AsyncLoadHighPriority);
	// (a size in memory, worn before in this visit, is no fetch: it is fitted and shown without the loading sign)
	const bool bLoading = OL->OutfitLoad.IsValid() && OL->OutfitLoad->IsLoadingInProgress();
	OL->bOutfitFetching = bLoading || OL->OutfitPrefetch != 0;
	OL->OutfitFailuresAtLoad = OL->OutfitPrefetch ? MwhWebPrefetch::Get(OL->OutfitPrefetch).Failures : 0;
	OL->OutfitStalledSince = -1.0;
	if (!bLoading)
	{
		ReadOutfitSize(Size);
	}
}

/** A size's mesh as it was cooked: its LODs' shapes, and their surface as the fit walks it */
struct FMwhOutfitRead
{
	TWeakObjectPtr<USkeletalMesh> Mesh;
	TSharedPtr<const TArray<FMwhFaceLodLayout>> Rest;
	TSharedPtr<const MwhOutfitFit::FTopology> Topology;
	/** (a garment with posed tangents: its seams, MwhMesh::GiveSeams) */
	TSharedPtr<const MwhMesh::FSeams> Seams;
};

/** Reads a size's mesh for the fit, on any thread (whoever asks keeps the mesh until it is done) */
static TSharedPtr<FMwhOutfitRead> ReadOutfitMeshAsCooked(USkeletalMesh* Mesh, const TWeakObjectPtr<USkeletalMesh>& Weak, bool bSeams)
{
	TSharedPtr<FMwhOutfitRead> Read = MakeShared<FMwhOutfitRead>();
	Read->Mesh = Weak;
	TArray<FMwhFaceLodLayout> Rest;
	FString Error;
	if (MwhMesh::ReadLayouts(Mesh, Rest, Error))
	{
		Read->Rest = MakeShared<const TArray<FMwhFaceLodLayout>>(MoveTemp(Rest));
		TSharedPtr<MwhOutfitFit::FTopology> Topology = MakeShared<MwhOutfitFit::FTopology>();
		MwhOutfitFit::BuildTopology(*Mesh->GetResourceForRendering(), *Read->Rest, *Topology);
		Read->Topology = Topology;
		if (bSeams)
		{
			TSharedPtr<MwhMesh::FSeams> Seams = MakeShared<MwhMesh::FSeams>();
			MwhMesh::FindSeams(*Mesh->GetResourceForRendering(), *Read->Rest, *Seams);
			Read->Seams = Seams;
		}
	}
	return Read;
}

bool AMwhLiveFace::TakeWearTurn()
{
	if (WearTurnFrame == GFrameCounter)
	{
		return false;
	}
	WearTurnFrame = GFrameCounter;
	return true;
}

void AMwhLiveFace::ReadOutfitSize(int32 Size)
{
	if (OL->OutfitReadTask.IsValid())
	{
		return;   // (TakeOutfitRead goes on with the size that is wanted then)
	}
	const UMwhOutfit* Outfit = OL->PickedOutfit();
	const UMwhOutfitSizeData* Data = Outfit && Outfit->Sizes.IsValidIndex(Size) ? Outfit->Sizes[Size].Data.Get() : nullptr;
	USkeletalMesh* Mesh = Data ? Data->Mesh.Get() : nullptr;
	const bool bRead = Mesh && OutfitRestCache.FindRef(Mesh).IsValid() && OutfitTopologyCache.FindRef(Mesh).IsValid();
	if (bRead && Outfit->ClearanceCm > 0.f && !bOutfitPosesRead && OutfitPosesTask.IsValid() && !OutfitPosesTask.IsCompleted())
	{
		// (read ahead by Prepare, and the baked poses are still on their way: it waits for them as a read does, TickOutfitLayer. The fit would hold the frame for their file)
		TSharedPtr<FMwhOutfitRead> Known = MakeShared<FMwhOutfitRead>();
		Known->Mesh = Mesh;
		Known->Rest = OutfitRestCache.FindRef(Mesh);
		Known->Topology = OutfitTopologyCache.FindRef(Mesh);
		OL->ReadingMesh = Mesh;
		OL->OutfitReadTask = UE::Tasks::MakeCompletedTask<TSharedPtr<FMwhOutfitRead>>(Known);
		return;
	}
	if (!Mesh || !Mesh->GetResourceForRendering() || bRead)
	{
		OnOutfitSizeLoaded(Size);
		return;
	}
	if (const int32 Ahead = PreparedReads.IndexOfByPredicate([Mesh](const FPreparedRead& One) { return One.Mesh == Mesh; }); Ahead != INDEX_NONE)
	{
		// (Prepare is reading it now: the wear takes that read over)
		OL->ReadingMesh = Mesh;
		OL->OutfitReadTask = PreparedReads[Ahead].Task;
		PreparedReads.RemoveAt(Ahead);
		return;
	}
	OL->ReadingMesh = Mesh;
	OL->OutfitReadTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Mesh, Weak = TWeakObjectPtr<USkeletalMesh>(Mesh), bSeams = Outfit->ClearanceCm > 0.f]()
		{
			return ReadOutfitMeshAsCooked(Mesh, Weak, bSeams);
		});
}

void AMwhLiveFace::ReadPreparedSize(const FString& Item, int32 Size)
{
	const int32 Index = OutfitLibrary ? OutfitLibrary->IndexOf(Item) : INDEX_NONE;
	const UMwhOutfit* Outfit = Index != INDEX_NONE ? OutfitLibrary->Items[Index].Outfit.Get() : nullptr;
	const UMwhOutfitSizeData* Data = Outfit && Outfit->Sizes.IsValidIndex(Size) ? Outfit->Sizes[Size].Data.Get() : nullptr;
	USkeletalMesh* Mesh = Data ? Data->Mesh.Get() : nullptr;
	if (Mesh && Outfit->ClearanceCm > 0.f)
	{
		ReadOutfitPoses();   // (its first fit needs them, as in StartOutfitSizeLoad)
	}
	// (or a wear is reading it now)
	if (!Mesh || !Mesh->GetResourceForRendering() || (OutfitRestCache.FindRef(Mesh).IsValid() && OutfitTopologyCache.FindRef(Mesh).IsValid())
		|| PreparedReads.ContainsByPredicate([Mesh](const FPreparedRead& Read) { return Read.Mesh == Mesh; })
		|| Algo::AnyOf(OutfitLayers, [Mesh](const FMwhOutfitLayer& L) { return L.ReadingMesh == Mesh; }))
	{
		return;
	}
	FPreparedRead& Read = PreparedReads.AddDefaulted_GetRef();
	Read.Mesh = Mesh;
	Read.Task = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Mesh, Weak = TWeakObjectPtr<USkeletalMesh>(Mesh), bSeams = Outfit->ClearanceCm > 0.f]()
		{
			return ReadOutfitMeshAsCooked(Mesh, Weak, bSeams);
		});
}

void AMwhLiveFace::TakePreparedReads()
{
	for (int32 Index = PreparedReads.Num() - 1; Index >= 0; --Index)
	{
		if (!PreparedReads[Index].Task.IsCompleted())
		{
			continue;
		}
		const TSharedPtr<FMwhOutfitRead> Read = PreparedReads[Index].Task.GetResult();
		USkeletalMesh* const Mesh = PreparedReads[Index].Mesh;
		// (put on in the meantime: the wear has read it by itself, and its buffers may hold a fit)
		const bool bTaken = Mesh && Read.IsValid() && Read->Rest.IsValid() && !OutfitRestCache.FindRef(Mesh).IsValid();
		if (bTaken)
		{
			OutfitRestCache.Add(Mesh, Read->Rest);
			OutfitTopologyCache.Add(Mesh, Read->Topology);
			MwhMesh::GiveSeams(Mesh, Read->Seams);
		}
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PREPARED_READ mesh=%s kept=%d"), Mesh ? *Mesh->GetName() : TEXT("none"), bTaken ? 1 : 0));
		PreparedReads.RemoveAt(Index);
	}
}

void AMwhLiveFace::TakeOutfitRead()
{
	const TSharedPtr<FMwhOutfitRead> Read = OL->OutfitReadTask.GetResult();
	OL->OutfitReadTask = {};
	OL->ReadingMesh = nullptr;
	USkeletalMesh* Mesh = Read.IsValid() ? Read->Mesh.Get() : nullptr;
	if (Mesh && Read->Rest.IsValid())
	{
		OutfitRestCache.Add(Mesh, Read->Rest);
		OutfitTopologyCache.Add(Mesh, Read->Topology);
		MwhMesh::GiveSeams(Mesh, Read->Seams);
	}
	if (OL->OutfitSizeLoading == INDEX_NONE || !OL->OutfitLoad.IsValid() || OL->OutfitLoad->IsLoadingInProgress())
	{
		return;   // (let go meanwhile, or another size is still on its way: it reads itself)
	}
	const UMwhOutfit* Outfit = OL->PickedOutfit();
	const UMwhOutfitSizeData* Wanted = Outfit && Outfit->Sizes.IsValidIndex(OL->OutfitSizeLoading) ? Outfit->Sizes[OL->OutfitSizeLoading].Data.Get() : nullptr;
	// (a mesh that cannot be read goes on as it did: OnOutfitSizeLoaded says so)
	Wanted && Wanted->Mesh == Mesh ? OnOutfitSizeLoaded(OL->OutfitSizeLoading) : ReadOutfitSize(OL->OutfitSizeLoading);
}

void AMwhLiveFace::OnOutfitSizeLoaded(int32 Size)
{
	const FMwhStepCost Cost(TEXT("size_loaded"));
	UMwhOutfit* Outfit = OL->PickedOutfit();
	if (OL->OutfitSizeLoading != Size || !Outfit || !Outfit->Sizes.IsValidIndex(Size))
	{
		return;
	}
	OL->OutfitSizeLoading = INDEX_NONE;
	OL->OutfitLoad.Reset();
	OL->OutfitLoading.Reset();
	DropOutfitPrefetch(false);
	if (OL->bOutfitPickQueued)
	{
		LoadOutfit();
		return;
	}
	UMwhOutfitSizeData* Data = Outfit->Sizes[Size].Data.Get();
	USkeletalMesh* Mesh = Data && !ShouldFail(Outfit->Name) ? Data->Mesh.Get() : nullptr;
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
	OL->OutfitTopology = Topology;
	OL->OutfitLoadMs = (FPlatformTime::Seconds() - OL->OutfitRequestedAt) * 1000.0;
	OL->OutfitRest = Rest;
	OL->WornOutfit = Outfit;
	OL->NextOutfit = nullptr;
	OL->OutfitMesh = Mesh;
	EndBottomWait();   // (a top that waited to come on when this one was picked)
	// (no fit of this body in its buffers yet. One that waited for its textures was the garment's or the size's before: shown for it, this one came on screen in its cooked shape until its own was in)
	DropReadyFit();
	OL->WornSizeData = Data;
	OL->OutfitSize = Size;
	OL->OutfitSizeAsked = LayerWorn() ? LayerWorn()->Size : FString();
	OL->OutfitRetries = 0;
	MarkItem(FailedItems, INDEX_NONE, Outfit->Name, false);   // (a first try that failed: OnOutfitAssetLoaded does not run again for a size)
	DropSizeFailure(*Outfit, Size);
	// (OutfitHiddenSides stays: it is the garment's on screen until PublishOutfitShape, in the frame this one takes its place. Emptied here, boots stood with whole shafts in the trouser legs
	// while the shoes after them had their first fit)
	// The outfit on screen (another size or outfit, if any) stays, with its hidden-face map, until this size is fitted to the
	// body and its textures are in; then the component swaps in one frame (UpdateOutfitVisibility)
	OL->OutfitTexturesSince = FPlatformTime::Seconds();
	RequestMeshTextures(Mesh);
	// (the garment on screen itself, picked again while another was on its way: its mesh stays, so ShowFittedOutfitMesh does not run, and the colours it was picked with come here)
	ApplyOutfitValues();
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
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_RELAX_SELECTION size=%ls lod0_box=%ls", *OL->WornOutfit->Sizes[Size].Name, *Box.ToString());
	}
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT item=%ls size=%ls load_ms=%.0f lods=%d lod0_vertices=%d samples=%d relax_lods=%d %ls", *OL->WornOutfit->Name,
		*OL->WornOutfit->Sizes[Size].Name, OL->OutfitLoadMs, OL->OutfitRest->Num(), (*OL->OutfitRest)[0].NumVertices, Data->SampleVertices.Num(), Data->RelaxSelection.Num(),
		*MemoryLine());
	LaunchOutfitFit();
}

void AMwhLiveFace::UpdateOutfitRefPose()
{
	USkeletalMesh* Shown = OL->OutfitComponent->GetSkeletalMeshAsset();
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
	OL->OutfitComponent->SetRefPoseOverride(Pose);
}

void AMwhLiveFace::ApplyOutfitValues()
{
	// (while another garment is fetched for the layer, the one on screen keeps its own values: the new one's are not its colours)
	if (!OL->ShownOutfit || OL->ShownOutfit != OL->WornOutfit || !OL->ShownOutfit->Name.Equals(LayerItem(), ESearchCase::IgnoreCase) || !OL->OutfitComponent->GetSkeletalMeshAsset())
	{
		return;
	}
	const TArray<FName> SlotNames = OL->OutfitComponent->GetMaterialSlotNames();
	for (int32 Index = 0; Index < OL->OutfitComponent->GetNumMaterials(); ++Index)
	{
		UMaterialInstanceDynamic* Mid = Cast<UMaterialInstanceDynamic>(OL->OutfitComponent->GetMaterial(Index));
		if (!Mid)
		{
			continue;
		}
		Mid->ClearParameterValues();
		const FName SlotName = SlotNames.IsValidIndex(Index) ? SlotNames[Index] : NAME_None;
		for (const FMwhMaterialParam& Param : OL->ShownOutfit->Params.Params)
		{
			if (!AppliesTo(Param, Index, SlotName))
			{
				continue;
			}
			const FMwhWornItem* Worn = LayerWorn();
			const FMwhParamValue* Value = Worn ? Worn->Find(Param.Name) : nullptr;
			const FMwhParamValue* Initial = OL->ShownOutfit->InitialValues.FindByPredicate([&Param](const FMwhParamValue& V) { return V.Name == Param.Name; });
			if (Value || Initial)
			{
				SetMaterialValue(Mid, Param.MaterialParam, Param.Type, Value ? *Value : *Initial);
			}
		}
	}
	SetFabricDetail(*this);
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
	// The Creator's preview culls the skin an outfit covers (its hidden-face maps on the head's and the body's skin): the garments
	// on screen only (a hidden garment's map would leave a hole in the skin); several garments' maps in one, as the Creator merges them
	// (UMetaHumanCharacterEditorSubsystem: TryCombineHiddenFaceMaps)
	const bool bCull = CVarOutfitHiddenFaces.GetValueOnGameThread() != 0;
	const UMwhOutfit* Masking = nullptr;
	FVector3f Settings(0.1f, 0.9f, 0.f);
	TArray<UTexture*> BodyMaps, HeadMaps;
	// the worn outfits' maps are held while worn: while the outfit is hidden for a body drag the skin lets go of its map, which was
	// then collected (the size's load had ended) and came back with the next size as a new texture the skin was never given (the
	// browser showed the body's skin at the armpits of large bodies at rest)
	HeldHiddenFaceMaps.Reset();
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		for (const UMwhOutfit* Outfit : { L.WornOutfit.Get(), L.ShownOutfit.Get() })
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
		for (UTexture2D* T : { L.ShownBodyHiddenFaces.Get(), BodyHiddenMapOf(L.WornOutfit, L.WornSizeData) })
		{
			if (T)
			{
				HeldHiddenFaceMaps.AddUnique(T);
			}
		}
		if (!bCull || !IsLayerShown(L))
		{
			continue;
		}
		if (!Masking)
		{
			// (the settings of the first garment shown: the legacy garments all share them)
			Masking = L.ShownOutfit.Get();
			Settings = L.ShownOutfit->HiddenFaceSettings;
		}
		if (L.ShownBodyHiddenFaces)
		{
			BodyMaps.Add(L.ShownBodyHiddenFaces.Get());
		}
		if (UTexture2D* Head = L.ShownOutfit->HeadHiddenFaces.Get())
		{
			HeadMaps.Add(Head);
		}
	}
	const bool bWorn = Masking != nullptr;
	const bool bShrinkTried = CVarOutfitSkinShrinkMm.GetValueOnGameThread() >= 0.f;
	if (Masking && Masking->ClearanceCm > 0.f && bShrinkTried)
	{
		Settings.Z = CVarOutfitSkinShrinkMm.GetValueOnGameThread() * 0.1f;
	}
	const FMwhOutfitLayer& Shoes = OutfitLayers[MwhWardrobe::LayerShoes];
	const bool bBareToes = IsLayerShown(Shoes) && Shoes.ShownOutfit->GetName().Contains(TEXT("Flipflops"));
	if (Masking && Masking->ClearanceCm > 0.f && !bBareToes)
	{
		// (a T-shirt's sleeve is short and wide: in the Run the arm that swings back leans on its cloth from inside, and drawn in 8 mm it stood through it, 2 to 3 cm seen from behind, in a fifth of the
		// frames on a heavy man; 12 mm left a smaller patch, 16 a speck in 2 of 78 frames on one of two bodies. Standing, bending and at the neckline no pixel is different)
		constexpr float TeeShrinkCm = 1.6f;
		if (const FMwhOutfitLayer& Tee = OutfitLayers[MwhWardrobe::LayerTop]; !bShrinkTried && IsLayerShown(Tee) && Tee.ShownOutfit->GetName().Contains(TEXT("Crewneckt")))
		{
			// (a very large chest: the breast's side stands in the armpit, the shirt's side panel lies up to 4 cm in the skin there, and a spot of it showed beside the sleeve on fuller bodies from
			// 133 cm on. At 32 mm it stayed on one of nine bodies, at 40 on none; the sleeves look the same in the Idle and the Walk. Up to 115 cm nothing is different. In steps of a millimetre:
			// a drag does not set the materials each frame)
			constexpr float VeryLargeChestShrinkCm = 4.5f;
			float ChestCm = 0.f;
			if (GetBodyType() == MwhBodyTypes::Blendable)
			{
				for (const FMwhBodyConstraint& C : GetBodyConstraints())
				{
					ChestCm = C.Name == FName(TEXT("Chest")) ? C.Measured : ChestCm;
				}
			}
			const float ShirtCm = FMath::GetMappedRangeValueClamped(FVector2f(115.f, 132.f), FVector2f(TeeShrinkCm, VeryLargeChestShrinkCm), ChestCm);
			Settings.Z = FMath::Max(Settings.Z, FMath::RoundToFloat(ShirtCm * 10.f) * 0.1f);
		}
		// (with an arm overhead the body's own correctives lift the top of the shoulder further than the garment's poses know: the covered skin is drawn in 22 mm, not 8.
		// 16 left a 3 mm speck on the heavy body under the Sweater; 20 and 25 none, and nothing else changed. Not with bare toes under a strap: thinner than that, they turned inside out
		// while an arm was up, dark red patches like wounds)
		constexpr float RaisedShrinkCm = 2.2f;
		Settings.Z = FMath::Lerp(Settings.Z, FMath::Max(Settings.Z, RaisedShrinkCm), HiddenFacesRaise);
	}
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		Settings.Z = Masking && IsLayerShown(L) ? FMath::Max(Settings.Z, DrapeOrTried(L.ShownOutfit.Get(), TEXT("SkinIn")) * CVarOutfitSkinInOwn.GetValueOnGameThread()) : Settings.Z;
	}
	if (const FMwhOutfitLayer& Trousers = OutfitLayers[MwhWardrobe::LayerBottom]; Masking && !bBareToes && IsLayerShown(Trousers) && !IsLayerShown(OutfitLayers[MwhWardrobe::LayerTop])
		&& DrapeOrTried(Trousers.ShownOutfit.Get(), TEXT("KneeParting")) > 0.f)
	{
		Settings.Z = FMath::Max(Settings.Z, 0.1f * CVarOutfitBareWaistMm.GetValueOnGameThread());
	}
	UTexture* BodyMap = CombineHiddenFaceMaps(BodyMaps, 0);
	// (a top without a map for the head's mesh: with an arm overhead one made from its fit. Not always: in a deep bend and a twist one sees far into a shirt's open collar, and the hidden skin
	// was a hole there. Alone it needs no merge, nor the merge's 16 MB)
	// (always under a top of the game's own, whose map hides the body's skin from 3 cm inside the neckline on: the head's mesh reaches 5 cm under the blouse's yoke on a heavy body and came through it once a stride in the Run)
	const FMwhOutfitLayer& TopLayer = OutfitLayers[MwhWardrobe::LayerTop];
	// (never under straps, a hanging top without sleeves, SleeveOver: the bare shoulder between strap and arm is the head's mesh as well, and as the skin it goes on with is the body's, it would count as
	// covered and far from open skin: on a thin man a wedge of 3 by 4 cm was gone beside the Swing Dress' strap)
	const bool bStraps = IsLayerShown(TopLayer) && TopLayer.ShownOutfit->bDrapes && DrapeOrTried(TopLayer.ShownOutfit.Get(), TEXT("SleeveOver")) <= 0.f;
	const bool bUnderTop = bCull && IsLayerShown(TopLayer) && !bStraps && ((HiddenFacesOpen > 0.f && HiddenFacesRaise > 0.f) || TopLayer.ShownOutfit->bDrapes);
	UTexture* const UnderTop = bUnderTop && !TopLayer.ShownOutfit->HeadHiddenFaces.Get() ? HeadUnderTopMap() : nullptr;
	if (UnderTop && !HeadMaps.IsEmpty())
	{
		HeadMaps.Add(UnderTop);
	}
	UTexture* HeadMap = UnderTop && HeadMaps.IsEmpty() ? UnderTop : CombineHiddenFaceMaps(HeadMaps, 1);
	// (set again when the outfit changes, or when its maps are other objects than the ones the skin has, or came in since)
	if (bHiddenFacesApplied && Masking == HiddenFacesOutfit.Get() && BodyMap == HiddenFacesBodyMap.Get() && HeadMap == HiddenFacesHeadMap.Get() && HiddenFacesShrink == Settings.Z)
	{
		return;
	}
	bHiddenFacesApplied = true;
	HiddenFacesShrink = Settings.Z;
	HiddenFacesOutfit = const_cast<UMwhOutfit*>(Masking);
	HiddenFacesBodyMap = BodyMap;
	HiddenFacesHeadMap = HeadMap;
	// the maps are read where the skin's vertices are culled, which the texture streamer does not measure on screen: kept at
	// full resolution (at its lowest mips the browser left the map's edge blurred, and the body's skin came out at the armpits)
	for (const TArray<UTexture*>& Maps : { BodyMaps, HeadMaps })
	{
		for (UTexture* Map : Maps)
		{
			if (UTexture2D* T = Cast<UTexture2D>(Map))
			{
				T->bForceMiplevelsToBeResident = true;
			}
		}
	}

	if (BodyAppearance)
	{
		BodyAppearance->SetClothing(BodyMap, Settings);
	}
	if (Appearance)
	{
		Appearance->SetClothing(HeadMap, Settings);
	}
	(void)bWorn;
}

bool AMwhLiveFace::IsLayerShown(const FMwhOutfitLayer& Layer) const
{
	return Layer.ShownOutfit && Layer.OutfitComponent && Layer.OutfitComponent->GetSkeletalMeshAsset() && Layer.OutfitComponent->IsVisible();
}

bool AMwhLiveFace::IsLayerUnderHair(const FMwhOutfitLayer& Layer) const
{
	// (hidden, and its last fit is to the body as it is now. To the body before: only its hood counts, ChooseHairCollar)
	return IsLayerShown(Layer)
		|| (Layer.bOutfitHeldForDrag && Layer.OutfitLod0Body == BodySurfaceSerial && !bOutfitHidden && Layer.ShownOutfit && Layer.OutfitComponent && Layer.OutfitComponent->GetSkeletalMeshAsset());
}

UTexture* AMwhLiveFace::CombineHiddenFaceMaps(const TArray<UTexture*>& Maps, int32 Which)
{
	if (Maps.IsEmpty())
	{
		return nullptr;
	}
	// what it is made of: the maps and how many of their mips are in (a map that streams in after the draw is drawn again)
	FCombinedHiddenFaces& Now = CombinedHiddenFacesNow[Which];
	TArray<TWeakObjectPtr<UTexture>> Of;
	int32 Mips = 0;
	for (UTexture* Map : Maps)
	{
		Of.Add(Map);
		const UTexture2D* T = Cast<UTexture2D>(Map);
		Mips = Mips * 31 + (T ? T->GetNumResidentMips() : 0);
	}
	CombinedHiddenFaces.SetNum(2);
	UTextureRenderTarget2D* Target = CombinedHiddenFaces[Which];
	// (one garment: its own map, of its own size. The merge is drawn for it too, so that its pipelines are there when a second garment comes)
	UTexture* const Answer = Maps.Num() == 1 ? Maps[0] : nullptr;
	const double Time = FPlatformTime::Seconds();
	const bool bChanged = !Target || Now.Of != Of || Now.Mips != Mips;
	if (!bChanged && (Now.bSettled || Time - Now.DrawnAt < 0.1))
	{
		return Answer ? Answer : Target;
	}
	if (!Target)
	{
		// (2k: the legacy maps are 4k with one mip, a millimetre of the body's skin at 2k; 16 MB, made once)
		Target = NewObject<UTextureRenderTarget2D>(this);
		Target->RenderTargetFormat = RTF_RGBA8;
		Target->ClearColor = FLinearColor::White;
		Target->bAutoGenerateMips = false;
		Target->bForceLinearGamma = true;
		Target->InitAutoFormat(2048, 2048);
		Target->UpdateResourceImmediate(true);
		CombinedHiddenFaces[Which] = Target;
	}
	// 1 keeps the skin, 0 culls it: the maps multiplied (Modulate) on white keep only what every garment keeps
	UKismetRenderingLibrary::ClearRenderTarget2D(this, Target, FLinearColor::White);
	UCanvas* Canvas = nullptr;
	FVector2D Size;
	FDrawToRenderTargetContext Context;
	UKismetRenderingLibrary::BeginDrawCanvasToRenderTarget(this, Target, Canvas, Size, Context);
	if (Canvas)
	{
		for (UTexture* Map : Maps)
		{
			Canvas->K2_DrawTexture(Map, FVector2D::ZeroVector, Size, FVector2D::ZeroVector, FVector2D::UnitVector, FLinearColor::White, BLEND_Modulate, 0.f, FVector2D::ZeroVector);
		}
	}
	UKismetRenderingLibrary::EndDrawCanvasToRenderTarget(this, Context);
	// is the draw in? The count of the draws left out must stand still over four more draws a tenth of a second apart (the render thread is a frame behind)
	const int32 LeftOut = MwhPage::DrawsLeftOut();
	if (bChanged)
	{
		Now.Of = Of;
		Now.Mips = Mips;
		Now.ChangedAt = Time;
		Now.Still = 0;
		Now.bSettled = false;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HIDDEN_FACES which=%s maps=%d"), Which == 0 ? TEXT("body") : TEXT("head"), Maps.Num()));
	}
	else
	{
		Now.Still = LeftOut == Now.LeftOut ? Now.Still + 1 : 0;
		Now.bSettled = Now.Still >= 4;
		if (Now.bSettled && Time - Now.ChangedAt > 1.0)
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HIDDEN_FACES_IN which=%s after_s=%.1f"), Which == 0 ? TEXT("body") : TEXT("head"), Time - Now.ChangedAt));
		}
	}
	Now.LeftOut = LeftOut;
	Now.DrawnAt = Time;
	return Answer ? Answer : Target;
}

static TAutoConsoleVariable<int32> CVarOutfitHeadUnderTop(TEXT("mwh.Outfit.HeadUnderTop"), 1,
	TEXT("1: with an arm overhead the head mesh's skin that lies more than 5 cm inside a top's edge is hidden (AMwhLiveFace::HeadUnderTopMap), as the garments' own maps hide the body's: with the arms "
		"overhead it stood through a T-shirt on the shoulder, beside the collar. 0: it is drawn. Read when a garment is fitted"));

UTexture2D* AMwhLiveFace::HeadUnderTopMap()
{
	const FMwhOutfitLayer& Top = OutfitLayers[MwhWardrobe::LayerTop];
	if (Top.OutfitLod0.IsEmpty() || !FaceMesh || !FaceLods.IsValidIndex(FaceMergedLod) || FaceIndicesMerged.IsEmpty())
	{
		return nullptr;
	}
	if (HeadUnderTopSerial == Top.OutfitLod0Serial)
	{
		return bHeadUnderTop ? HeadUnderTopTexture.Get() : nullptr;
	}
	const double Start = FPlatformTime::Seconds();
	HeadUnderTopSerial = Top.OutfitLod0Serial;
	bHeadUnderTop = false;
	const TArray<FVector3f>& Skin = FaceLods[FaceMergedLod];
	const FSkeletalMeshRenderData* RenderData = FaceMesh->GetResourceForRendering();
	if (CVarOutfitHeadUnderTop.GetValueOnGameThread() == 0 || !RenderData || !RenderData->LODRenderData.IsValidIndex(FaceMergedLod))
	{
		return nullptr;
	}
	const FStaticMeshVertexBuffer& Uvs = RenderData->LODRenderData[FaceMergedLod].StaticVertexBuffers.StaticMeshVertexBuffer;
	if (!Uvs.GetTexCoordData() || int32(Uvs.GetNumVertices()) != Skin.Num() || Uvs.GetNumTexCoords() == 0)
	{
		return nullptr;
	}
	// The skin as high as the cloth goes, and what of it is open: no cloth within 2.5 cm over it (a hood stands off the neck, which is seen in it)
	// (KeptCm: from open skin, that is some 1.5 cm in from the neckline of the blouse; with 6, 2.5 cm, skin still came through its yoke in the Run)
	constexpr float CoverCm = 2.5f, KeptCm = 5.f, HiddenCm = 6.f;
	float Highest = -TNumericLimits<float>::Max();
	for (const FVector3f& P : Top.OutfitLod0)
	{
		Highest = FMath::Max(Highest, P.Z);
	}
	TBitArray<> bUsed(false, Skin.Num());
	for (const uint32 V : FaceIndicesMerged)
	{
		bUsed[V] = true;
	}
	TArray<int32> Of;
	for (int32 V = 0; V < Skin.Num(); ++V)
	{
		if (bUsed[V] && Skin[V].Z < Highest + HiddenCm)
		{
			Of.Add(V);
		}
	}
	TArray<uint8> Open;
	MwhOutfitFit::OpenSkin(Skin, FaceIndicesMerged, Of, Top.OutfitLod0, Open, CoverCm);
	// (measured on a T-shirt, a sweater and a shirt, with the arms overhead, walking and standing: of the covered skin only what lies within 3.2 cm of open skin comes bare, 4.4 in a shirt.
	// What stood through the cloth on the shoulder lies 7 to 11 cm from it)
	const auto CellOf = [](const FVector3f& P) { return FIntVector(FMath::FloorToInt32(P.X / HiddenCm), FMath::FloorToInt32(P.Y / HiddenCm), FMath::FloorToInt32(P.Z / HiddenCm)); };
	TMap<FIntVector, TArray<FVector3f>> OpenAt;
	for (int32 I = 0; I < Of.Num(); ++I)
	{
		if (Open[I])
		{
			OpenAt.FindOrAdd(CellOf(Skin[Of[I]])).Add(Skin[Of[I]]);
		}
	}
	TArray<float> Hide;
	Hide.SetNumZeroed(Skin.Num());
	int32 Hidden = 0, Covered = 0;
	for (int32 I = 0; I < Of.Num(); ++I)
	{
		if (Open[I])
		{
			continue;
		}
		++Covered;
		float ToOpen = HiddenCm * HiddenCm;
		const FIntVector Cell = CellOf(Skin[Of[I]]);
		for (int32 Around = 0; Around < 27 && ToOpen > KeptCm * KeptCm; ++Around)
		{
			if (const TArray<FVector3f>* There = OpenAt.Find(Cell + FIntVector(Around % 3 - 1, Around / 3 % 3 - 1, Around / 9 - 1)))
			{
				for (const FVector3f& Q : *There)
				{
					ToOpen = FMath::Min(ToOpen, FVector3f::DistSquared(Skin[Of[I]], Q));
				}
			}
		}
		Hide[Of[I]] = FMath::Clamp((FMath::Sqrt(ToOpen) - KeptCm) / (HiddenCm - KeptCm), 0.f, 1.f);
		Hidden += Hide[Of[I]] >= 1.f ? 1 : 0;
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HEAD_UNDER_TOP covered=%d hidden=%d ms=%.1f"), Covered, Hidden, (FPlatformTime::Seconds() - Start) * 1000.0));
	if (Hidden == 0)
	{
		return nullptr;
	}
	constexpr int32 Res = 512;
	TArray<FColor> Pixels;
	Pixels.Init(FColor::White, Res * Res);
	for (int32 At = 0; At + 2 < FaceIndicesMerged.Num(); At += 3)
	{
		const uint32 I[3] = { FaceIndicesMerged[At], FaceIndicesMerged[At + 1], FaceIndicesMerged[At + 2] };
		// (only a triangle that is hidden at every corner: at the edge a pixel keeps what one of the two sides keeps)
		if (Hide[I[0]] <= 0.f || Hide[I[1]] <= 0.f || Hide[I[2]] <= 0.f)
		{
			continue;
		}
		FVector2f T[3];
		for (int32 C = 0; C < 3; ++C)
		{
			T[C] = Uvs.GetVertexUV(I[C], 0) * float(Res) - FVector2f(0.5f, 0.5f);
		}
		const float Area = (T[1].X - T[0].X) * (T[2].Y - T[0].Y) - (T[2].X - T[0].X) * (T[1].Y - T[0].Y);
		if (FMath::Abs(Area) < 1.e-8f)
		{
			continue;
		}
		const int32 X0 = FMath::Clamp(FMath::FloorToInt32(FMath::Min3(T[0].X, T[1].X, T[2].X)) - 1, 0, Res - 1), X1 = FMath::Clamp(FMath::CeilToInt32(FMath::Max3(T[0].X, T[1].X, T[2].X)) + 1, 0, Res - 1);
		const int32 Y0 = FMath::Clamp(FMath::FloorToInt32(FMath::Min3(T[0].Y, T[1].Y, T[2].Y)) - 1, 0, Res - 1), Y1 = FMath::Clamp(FMath::CeilToInt32(FMath::Max3(T[0].Y, T[1].Y, T[2].Y)) + 1, 0, Res - 1);
		for (int32 Y = Y0; Y <= Y1; ++Y)
		{
			for (int32 X = X0; X <= X1; ++X)
			{
				const FVector2f P(X, Y);
				float B1 = ((P.X - T[0].X) * (T[2].Y - T[0].Y) - (T[2].X - T[0].X) * (P.Y - T[0].Y)) / Area;
				float B2 = ((T[1].X - T[0].X) * (P.Y - T[0].Y) - (P.X - T[0].X) * (T[1].Y - T[0].Y)) / Area;
				B1 = FMath::Clamp(B1, 0.f, 1.f);
				B2 = FMath::Clamp(B2, 0.f, 1.f - B1);
				// (a pixel past the triangle's edges too, so the corners, where the cull reads the map, are in)
				if (FVector2f::DistSquared(P, T[0] + (T[1] - T[0]) * B1 + (T[2] - T[0]) * B2) > 1.5f * 1.5f)
				{
					continue;
				}
				const uint8 Kept = uint8(FMath::RoundToInt32(255.f * (1.f - FMath::Clamp(Hide[I[0]] * (1.f - B1 - B2) + Hide[I[1]] * B1 + Hide[I[2]] * B2, 0.f, 1.f))));
				FColor& Pixel = Pixels[Y * Res + X];
				Pixel = Kept < Pixel.R ? FColor(Kept, Kept, Kept, 255) : Pixel;
			}
		}
	}
	if (!HeadUnderTopTexture)
	{
		HeadUnderTopTexture = UTexture2D::CreateTransient(Res, Res, PF_B8G8R8A8, TEXT("MwhHeadUnderTop"));
		HeadUnderTopTexture->SRGB = false;
		HeadUnderTopTexture->Filter = TF_Bilinear;
		HeadUnderTopTexture->NeverStream = true;
	}
	if (FTexturePlatformData* Data = HeadUnderTopTexture->GetPlatformData())
	{
		void* Out = Data->Mips[0].BulkData.Lock(LOCK_READ_WRITE);
		FMemory::Memcpy(Out, Pixels.GetData(), Pixels.Num() * sizeof(FColor));
		Data->Mips[0].BulkData.Unlock();
		HeadUnderTopTexture->UpdateResource();
	}
	bHeadUnderTop = true;
	return HeadUnderTopTexture;
}

TSharedPtr<MwhOutfitFit::FBodySurface> AMwhLiveFace::MakeBodySurface()
{
	const TSharedPtr<FMwhBodySurfaceOrder> Order = OrderBodySurface();
	BodySurfaceOrder.Reset();
	return Order.IsValid() ? Order->Get() : nullptr;
}

TSharedPtr<FMwhBodySurfaceOrder> AMwhLiveFace::OrderBodySurface()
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
	const int32 FaceLod = OL->WornOutfit ? OL->WornOutfit->MergedFaceLod : INDEX_NONE;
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
	const bool bFace = FaceLods.IsValidIndex(FaceMergedLod) && FaceLods[FaceMergedLod].Num() == FaceWeightsMerged.Num() && !FaceIndicesMerged.IsEmpty();
	const TConstArrayView<FVector3f> Face = bFace ? TConstArrayView<FVector3f>(FaceLods[FaceMergedLod]) : TConstArrayView<FVector3f>();
	if (BodySurfaceOrder.IsValid() && BodySurfaceOrder->BodySerial == BodySurfaceSerial && BodySurfaceOrder->FaceLod == FaceMergedLod && BodySurfaceOrder->Face.Num() == Face.Num()
		&& FMemory::Memcmp(BodySurfaceOrder->Face.GetData(), Face.GetData(), Face.Num() * sizeof(FVector3f)) == 0)
	{
		return BodySurfaceOrder;
	}
	TSharedPtr<FMwhBodySurfaceOrder> Order = MakeShared<FMwhBodySurfaceOrder>();
	Order->BodySerial = BodySurfaceSerial;
	Order->FaceLod = FaceMergedLod;
	Order->Body = BodyLod0;
	Order->BodyIndices = BodyIndicesLod0;
	Order->BodyWeights = BodyModelWeightsLod0;
	if (bFace)
	{
		Order->Face = FaceLods[FaceMergedLod];
		Order->FaceIndices = FaceIndicesMerged;
		Order->FaceWeights = FaceWeightsMerged;
	}
	BodySurfaceOrder = Order;
	return Order;
}

namespace
{
	/** A garment's own skin weights as cooked, per LOD that keeps them on the CPU, its bones as the body's by name (a bone the body lacks gives its weight to its nearest ancestor the body has) */
	void ReadOutfitOwnWeights(const USkeletalMesh& Mesh, const USkeletalMesh& BodyMesh, TArray<TArray<MwhOutfitFit::FWeights>>& Out)
	{
		const FSkeletalMeshRenderData* RenderData = Mesh.GetResourceForRendering();
		const TArray<int32> BodyBoneOf = NearestBonesByName(Mesh.GetRefSkeleton(), BodyMesh.GetRefSkeleton());
		for (int32 Lod = 0; Lod < Out.Num(); ++Lod)
		{
			const FSkeletalMeshLODRenderData& LodData = RenderData->LODRenderData[Lod];
			const FSkinWeightVertexBuffer* Skin = LodData.GetSkinWeightVertexBuffer();
			if (Skin && Skin->GetNeedsCPUAccess() && Skin->GetNumVertices() == LodData.GetNumVertices() && Skin->GetNumVertices() > 0)
			{
				ReadSkinWeights(LodData, *Skin, BodyBoneOf, /*bSorted*/ true, Out[Lod]);
			}
		}
	}

	/** A fit's weights as the garment's component takes them (any thread). Of the fit's own only LOD 0's stay: nothing reads the others then */
	TSharedPtr<FMwhReadyWeights> MakeReadyWeights(const USkeletalMesh& Mesh, const USkeletalMesh& BodyMesh, int32 Cap, bool bOnBody, TArray<TArray<FSkelMeshSkinWeightInfo>>& Weights)
	{
		const FSkeletalMeshRenderData* RenderData = Mesh.GetResourceForRendering();
		if (!RenderData || Weights.IsEmpty())
		{
			return nullptr;
		}
		const FReferenceSkeleton& OutfitRef = Mesh.GetRefSkeleton();
		const FReferenceSkeleton& BodyRef = BodyMesh.GetRefSkeleton();
		const TArray<int32> OutfitBoneOfBodyBone = NearestBonesByName(BodyRef, OutfitRef);
		TArray<int32> BodyBoneOfOutfitBone;
		TSharedPtr<FMwhReadyWeights> Out = MakeShared<FMwhReadyWeights>();
		Out->Buffers.SetNum(Weights.Num());
		if (bOnBody)
		{
			Out->OnBody = MakeShared<TArray<TArray<FSkelMeshSkinWeightInfo>>>();
			Out->OnBody->SetNum(Weights.Num());
			BodyBoneOfOutfitBone = BonesByName(OutfitRef, BodyRef);
			for (int32& Bone : BodyBoneOfOutfitBone)
			{
				Bone = FMath::Max(Bone, 0);
			}
		}
		for (int32 Lod = 0; Lod < Weights.Num() && Lod < RenderData->LODRenderData.Num(); ++Lod)
		{
			const FSkeletalMeshLODRenderData& LodData = RenderData->LODRenderData[Lod];
			if (Weights[Lod].Num() != int32(LodData.GetNumVertices()))
			{
				continue;
			}
			TArray<FSkelMeshSkinWeightInfo> OnOutfit = Lod == 0 ? Weights[Lod] : MoveTemp(Weights[Lod]);
			RemapBones(OnOutfit, OutfitBoneOfBodyBone);
			if (Lod == 0)
			{
				LogOutfitWeights(OnOutfit, LodData, OutfitRef, Cap);
				Out->LodInfluences = int32(LodData.GetVertexBufferMaxBoneInfluences());
			}
			if (Cap > 0 && Cap < MAX_TOTAL_INFLUENCES)
			{
				MwhMesh::KeepStrongest(OnOutfit, Cap);
			}
			MwhMesh::FitWeightsToLod(OnOutfit, LodData, OutfitRef, MAX_TOTAL_INFLUENCES);
			Out->Buffers[Lod] = MwhMesh::MakeWideSkinWeights(LodData, OnOutfit, MAX_TOTAL_INFLUENCES);
			if (Lod == 0)
			{
				Out->Lod0 = OnOutfit;
			}
			if (bOnBody)
			{
				(*Out->OnBody)[Lod] = MoveTemp(OnOutfit);
				RemapBones((*Out->OnBody)[Lod], BodyBoneOfOutfitBone);
			}
		}
		return Out;
	}
}

TSharedPtr<const TArray<TArray<MwhOutfitFit::FWeights>>> AMwhLiveFace::GetOutfitOwnWeights(TSharedPtr<TArray<TArray<MwhOutfitFit::FWeights>>>* OutToRead)
{
	USkeletalMesh* Mesh = OL->OutfitMesh.Get();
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
			++Readable;
		}
		if (Readable > 0)
		{
			Lods = MakeShared<TArray<TArray<MwhOutfitFit::FWeights>>>(MoveTemp(Read));
			if (OutToRead)
			{
				// (by the fit's task, before it does anything else: nothing but this garment's fits reads them, one after another)
				*OutToRead = Lods;
			}
			else
			{
				ReadOutfitOwnWeights(*Mesh, *BodyKit->Mesh, *Lods);
			}
		}
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_OWN_WEIGHTS item=%ls lods_read=%d of %d", OL->WornOutfit ? *OL->WornOutfit->Name : TEXT("-"), Readable, RenderData->LODRenderData.Num());
	}
	OutfitOwnWeightsCache.Add(Mesh, Lods);
	return Lods;
}

namespace
{
	/** How much of a garment follows the one under it, per vertex: 1 where the arms move none of it and over the shoulder, which on a coat bunches between neck and raised arm unless it lies
	 *  as the garment under it does; 0 on the sleeves and under the arm, where that garment's trunk is as near as its sleeve */
	TArray<float> FollowsUnder(const MwhOutfitFit::FStretchBound& Groups, TConstArrayView<MwhOutfitFit::FWeights> Weights, TConstArrayView<FVector3f> Positions)
	{
		TArray<float> Arms, Heights;
		Arms.Reserve(Weights.Num());
		for (int32 V = 0; V < Weights.Num(); ++V)
		{
			float Arm = 0.f;
			for (const TPair<int32, float>& B : Weights[V])
			{
				Arm += Groups.BoneGroup.IsValidIndex(B.Key) && Groups.BoneGroup[B.Key] == 1 ? B.Value : 0.f;
			}
			Arms.Add(Arm);
			// (where sleeve and trunk meet: its heights are the armhole's)
			if (Arm > 0.3f && Arm < 0.7f)
			{
				Heights.Add(Positions[V].Z);
			}
		}
		Heights.Sort();
		const float Floor = Heights.IsEmpty() ? 0.f : Heights[Heights.Num() / 50], Top = Heights.IsEmpty() ? 0.f : Heights[Heights.Num() - 1 - Heights.Num() / 50];
		TArray<float> Out;
		Out.Reserve(Weights.Num());
		for (int32 V = 0; V < Weights.Num(); ++V)
		{
			const float Over = Top > Floor + 1.f ? FMath::SmoothStep(0.25f, 0.8f, (Positions[V].Z - Floor) / (Top - Floor)) : 0.f;
			Out.Add(FMath::Max(1.f - FMath::SmoothStep(0.02f, 0.2f, Arms[V]), Over));
		}
		return Out;
	}

	/** Of the way a garment's vertices went over the garments under it (Before to Positions) its sleeves keep Share: Own are its own weights, Groups says which bones are the arm's. The
	 *  trunk keeps all of it, and over the armhole the one goes over into the other */
	void EaseSleeveLift(const MwhOutfitFit::FStretchBound& Groups, TConstArrayView<MwhOutfitFit::FWeights> Own, float Share, TConstArrayView<FVector3f> Before, TArray<FVector3f>& Positions)
	{
		if (Own.Num() != Positions.Num() || Before.Num() != Positions.Num())
		{
			return;
		}
		for (int32 V = 0; V < Positions.Num(); ++V)
		{
			float Arm = 0.f;
			for (const TPair<int32, float>& B : Own[V])
			{
				Arm += Groups.BoneGroup.IsValidIndex(B.Key) && Groups.BoneGroup[B.Key] == 1 ? B.Value : 0.f;
			}
			Positions[V] = FMath::Lerp(Before[V], Positions[V], FMath::Lerp(1.f, Share, FMath::SmoothStep(0.35f, 0.85f, Arm)));
		}
	}

	/** Weights goes to Own by each vertex's share (0 to 255) */
	void TakeOwnWeights(TConstArrayView<MwhOutfitFit::FWeights> Own, TConstArrayView<uint8> Share, TArray<MwhOutfitFit::FWeights>& Weights)
	{
		if (Own.Num() != Weights.Num() || Share.Num() != Weights.Num())
		{
			return;
		}
		for (int32 V = 0; V < Weights.Num(); ++V)
		{
			if (Share[V] > 0 && !Own[V].IsEmpty())
			{
				Weights[V] = Share[V] == 255 ? Own[V] : MwhOutfitFit::MixWeights(Weights[V], Own[V], float(Share[V]) / 255.f, TransferInfluences);
			}
		}
	}
}

namespace
{
	/** A garment's small stiff parts drawn as the vertex of the cloth each sits on: all of a part from that one's triangle, as far as that is, or skinned as it is. OutLeft: parts that are left
	 *  as they were (not all of the same cloth, or with no place on the triangle). Returns those drawn from the cloth */
	int32 DrawStiffParts(const FMwhOutfitClothFit& Cloth, int32 Lod, TConstArrayView<MwhOutfitFit::FStiffPart> Parts, TConstArrayView<FVector3f> Positions, const uint8* PackedTangents, bool bHigh,
		TArray<int32>& InOutVertices, TArray<FMeshToMeshVertData>& InOutMapping, TArray<int32>& InOutSkinned, int32& OutLeft)
	{
		const FMwhOutfitClothFit::FCookedMap& Cooked = (*Cloth.CookedMaps)[Lod];
		TArray<int32> AssetOf, Last;
		AssetOf.Init(INDEX_NONE, Positions.Num());
		Last.Init(INDEX_NONE, Positions.Num());
		for (int32 Index = 0; Index < Cooked.Vertices.Num() && Index < Cooked.Assets.Num(); ++Index)
		{
			if (AssetOf.IsValidIndex(Cooked.Vertices[Index]))
			{
				AssetOf[Cooked.Vertices[Index]] = Cooked.Assets[Index];
			}
		}
		// (a vertex listed twice is drawn as its last entry says)
		for (int32 Index = 0; Index < InOutVertices.Num() && Index < InOutMapping.Num(); ++Index)
		{
			if (Last.IsValidIndex(InOutVertices[Index]))
			{
				Last[InOutVertices[Index]] = Index;
			}
		}
		TBitArray<> Skinned(false, Positions.Num());
		for (const int32 V : InOutSkinned)
		{
			if (Skinned.IsValidIndex(V))
			{
				Skinned[V] = true;
			}
		}
		TMap<int32, TArray<FVector3f>> NormalsOf;
		TSet<int32> NowDrawn;
		int32 Drawn = 0;
		OutLeft = 0;
		for (const MwhOutfitFit::FStiffPart& Part : Parts)
		{
			const int32 On = Part.Carrier;
			if (AssetOf[On] == INDEX_NONE || Skinned[On] || Last[On] == INDEX_NONE || InOutMapping[Last[On]].SourceMeshVertIndices[3] == 0xFFFF)
			{
				for (const int32 V : Part.Vertices)
				{
					if (AssetOf[V] != INDEX_NONE && !Skinned[V])
					{
						Skinned[V] = true;
						InOutSkinned.Add(V);
					}
				}
				continue;
			}
			const FMwhOutfitClothFit::FAsset* Item = Cloth.Assets.FindByPredicate([&](const FMwhOutfitClothFit::FAsset& One) { return One.MeshAsset == AssetOf[On]; });
			bool bAll = Item && Item->Indices.IsValid() && InOutMapping[Last[On]].Padding <= 1;
			TArray<FVector3f> At, Normals, Tangents;
			for (const int32 V : Part.Vertices)
			{
				bAll &= AssetOf[V] == AssetOf[On];
				At.Add(Positions[V]);
				Normals.Add(MwhMesh::CookedNormal(PackedTangents, bHigh, V));
				Tangents.Add(MwhMesh::CookedTangent(PackedTangents, bHigh, V));
			}
			TArray<FMeshToMeshVertData> Entries;
			if (bAll)
			{
				TArray<FVector3f>& ParticleNormals = NormalsOf.FindOrAdd(Item->MeshAsset);
				if (ParticleNormals.IsEmpty())
				{
					MwhOutfitFit::ParticleNormals(Item->NormalsFrom(*Item->Indices), Item->Positions, ParticleNormals);
				}
				bAll = MwhOutfitFit::StiffMapping(InOutMapping[Last[On]], Item->Positions, ParticleNormals, At, Normals, Tangents, Entries);
			}
			if (!bAll)
			{
				++OutLeft;
				continue;
			}
			InOutVertices.Append(Part.Vertices);
			InOutMapping.Append(Entries);
			NowDrawn.Append(Part.Vertices);
			++Drawn;
		}
		InOutSkinned.RemoveAll([&NowDrawn](int32 V) { return NowDrawn.Contains(V); });
		return Drawn;
	}

	/** A hanging garment's particles are vertices of its render mesh as cooked (own_garments.py): each skins as that vertex does, so that the held cloth of the simulation is
	 *  drawn where the skinned cloth beside it is. Weights of a particle with no such vertex stay */
	void WeightsOfVertices(TConstArrayView<FVector3f> Vertices, TConstArrayView<MwhOutfitFit::FWeights> VertexWeights, TConstArrayView<FVector3f> Particles, TArray<MwhOutfitFit::FWeights>& Weights)
	{
		if (Vertices.Num() != VertexWeights.Num() || Particles.Num() != Weights.Num())
		{
			return;
		}
		auto Place = [](const FVector3f& P) { return FIntVector(FMath::RoundToInt32(P.X * 50.f), FMath::RoundToInt32(P.Y * 50.f), FMath::RoundToInt32(P.Z * 50.f)); };
		TMap<FIntVector, int32> At;
		for (int32 V = Vertices.Num() - 1; V >= 0; --V)
		{
			At.Add(Place(Vertices[V]), V);
		}
		for (int32 Particle = 0; Particle < Particles.Num(); ++Particle)
		{
			if (const int32* V = At.Find(Place(Particles[Particle])))
			{
				Weights[Particle] = VertexWeights[*V];
			}
		}
	}

	TAutoConsoleVariable<float> CVarClothHeldFade(TEXT("mwh.Cloth.HeldFadeCm"), 1.1f,
		TEXT("A fitted garment whose cloth keeps the limits it was built with (trousers, shorts): a vertex is drawn from the cloth whole where its particles were built to leave their places by this "
			"much (cm), less below it, and as it is skinned under 0.25 cm. 0: from the cloth wherever that is not quite held (before). Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarClothHeldFadeOwn(TEXT("mwh.Cloth.HeldFadeOwn"), 1.f,
		TEXT("The same for a hanging garment that asks for it (its drape setting HeldFade, in cm, times this): under a yoke the drawn cloth goes from the skinned rows to the free ones over that much "
			"room instead of from one row to the next, where a gather's tip stood out as a dark dot. 0: as before. Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarClothRideInside(TEXT("mwh.Cloth.RideInside"), 1.f,
		TEXT("A garment drawn from several triangles a vertex that asks for it (its drape setting RideInside, times this): a wide triangle that the vertex lies outside of by that share of it counts "
			"for nothing, less so from a quarter of that on, and the vertex's own triangle takes over: on a pleat such a triangle put it 2 to 4 cm from where the others did, a notch in the fold's "
			"edge. 0: all of them count, as before. Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarClothStrings(TEXT("mwh.Cloth.Strings"), 1,
		TEXT("1: a garment's strings (the Hoodie's drawstrings) are ropes of their own that hang from their eyelets and lie on the cloth as it is drawn (MwhGarmentStrings.h); 2: the same with a line "
			"(UE_RUN MWH_CLOTH_STRINGS) four times a second, 3: with one every frame. 0: ribbons of the garment's cloth, which sank into the chest in some poses, went with the skinned cloth when the arms were up, and bent "
			"like wire (mwh.Outfit.HangCloth, mwh.Cloth.HangSwing, mwh.Cloth.Loose.Strings). Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarClothDrawnWeights(TEXT("mwh.Cloth.DrawnWeights"), 1,
		TEXT("1: a fitted garment's cloth particles skin as its drawn vertices do (MwhOutfitFit::WeightsFromDrawn): the held cloth of the simulation stands where the garment is drawn. "
			"0: with the body's weights where they lie, as before (held particles 5 to 9 cm from the drawn cloth at the armpits and the crotch in a run). Read when a garment is fitted; "
			"not for a hanging garment, whose particles take their vertices' weights already"));
}

void AMwhLiveFace::LaunchOutfitFit()
{
	if (!OL->WornOutfit || !OL->OutfitMesh || !OL->WornSizeData || !OL->OutfitRest.IsValid())
	{
		// (nothing to fit on this layer, or not yet: no fit is owed either; a garment fetched later is fitted when its size is in. A fit left wanted on a
		// layer whose garment was taken off kept IsOutfitFitting true, and a preset picked over a top and trousers held its hold for minutes)
		OL->bOutfitFitWanted = false;
		OL->bOutfitOwnWanted = false;
		return;
	}
	if (bCharacterHeld && !OL->WornOutfit->Name.Equals(LayerItem(), ESearchCase::IgnoreCase))
	{
		// (a garment that is going, under a preset's frozen picture: nobody sees it, and its fits, up to a second of work, ran beside those of the clothes that come)
		OL->bOutfitFitWanted = false;
		OL->bOutfitOwnWanted = false;
		OL->bOutfitFitAfterHold = true;
		return;
	}
	if (OL->bOutfitFitRunning || FaceLods.IsEmpty() || BodyLod0.IsEmpty())
	{
		// (what has changed by then is looked at when the running one is in)
		OL->bOutfitFitWanted = true;
		OL->bOutfitOwnWanted = true;
		return;
	}
	FMwhLaps Laps(TEXT("launch_fit"));
	const EMwhOutfitRefit Need = OutfitRefitNeed();
	Laps.At(TEXT("need"));
	if (Need == EMwhOutfitRefit::None)
	{
		OL->bOutfitFitWanted = false;
		OL->bOutfitOwnWanted = false;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_FIT_SAME item=%s layer=%d"), *OL->WornOutfit->Name, OL->Index));
		return;
	}
	if (IsOutfitFitHeld(Need == EMwhOutfitRefit::Own))
	{
		OL->bOutfitFitWanted = true;   // (TickOutfitLayer launches it when the others are in)
		OL->bOutfitOwnWanted = Need == EMwhOutfitRefit::Own;
		return;
	}
	TArray<FVector3f> Targets;
	if (!MwhOutfitFit::Targets(*OL->WornSizeData, FaceLods, BodyLod0, Targets))
	{
		OL->bOutfitFitWanted = false;
		OL->bOutfitOwnWanted = false;
		UE_LOGF(LogMwhWardrobe, Error, "UE_RUN MWH_OUTFIT_FAILED item=%ls: its samples are not on this face and body (%d face LODs, %d body vertices)",
			*OL->WornOutfit->Name, FaceLods.Num(), BodyLod0.Num());
		return;
	}
	const FMwhStepCost Cost(TEXT("launch_fit"));
	OL->bOutfitFitRunning = true;
	OL->bOutfitFitWanted = false;
	OL->bOutfitOwnWanted = false;
	OL->bOutfitFittingOwn = Need == EMwhOutfitRefit::Own;
	TSharedPtr<FMwhOutfitFitInputs> Inputs = MakeShared<FMwhOutfitFitInputs>();
	Inputs->Settings = OutfitFitSettings();
	Inputs->BodySerial = BodySurfaceSerial;
	Inputs->Targets = Targets;
	Inputs->FaceLod = OL->WornOutfit->MergedFaceLod;
	if (FaceLods.IsValidIndex(Inputs->FaceLod))
	{
		Inputs->Face = FaceLods[Inputs->FaceLod];
		Inputs->FaceCount = Inputs->Face.Num();
	}
	OL->OutfitFitStartedAt = FPlatformTime::Seconds();
	const int32 Serial = ++OL->OutfitFitSerial;
	const int32 Size = OL->OutfitSize;
	// (the size's data stays referenced until its fit is taken back on the game thread)
	OL->FittingSizeData = OL->WornSizeData;
	OL->FittingMesh = OL->OutfitMesh;
	const bool bQuick = IsOutfitQuick() && BodyKit && BodyKit->Mesh;
	const UMwhOutfitSizeData* Data = OL->WornSizeData.Get();
	Laps.At(TEXT("inputs"));
	// A legacy garment keeps a clearance off the body, its item's and the pose margin (the Creator's own garments are resized by its graph and keep the transferred
	// weights). Footwear keeps none: the foot lies inside the shoe, and the push of every vertex within a centimetre of the foot's skin, the shoe's lining among them,
	// out along the foot's normals crumpled the upper into a toe cap of shards on the slim and short feet (Docs/CONTENT_ROUND.md, garments round 2)
	const bool bLegacy = OL->WornOutfit->ClearanceCm > 0.f;
	const bool bFootwear = OL->WornOutfit->LegacySlot == TEXT("Shoes");
	const float ClearanceCm = bFootwear ? 0.f : bLegacy ? OL->WornOutfit->ClearanceCm + OutfitTuning::PoseMarginMmNow() * 0.1f : OL->WornOutfit->ClearanceCm;
	const float ClearanceDepthCm = OutfitTuning::ClearanceDepthMm * 0.1f;
	// (a garment that hangs has no sleeve: the extra clearance about the shoulder would stand its armhole off the chest)
	const bool bDrapes = OL->WornOutfit->bDrapes;
	const float MobileExtraCm = bDrapes ? 0.f : OutfitTuning::MobileExtraMmNow() * 0.1f;
	MwhOutfitFit::FLieSettings Lie;
	Lie.TautTurns = bDrapes && OL->WornOutfit->bTaut ? CVarOutfitTaut.GetValueOnGameThread() : 0;
	Lie.EdgeGapCm = bDrapes ? OL->WornOutfit->EdgeGapCm * CVarOutfitEdgeLie.GetValueOnGameThread() : 0.f;
	const bool bRideOnSheet = CVarOutfitRideOnSheet.GetValueOnGameThread() != 0;
	const float RideLiftCm = 0.1f * FMath::Clamp(CVarOutfitRideLiftMm.GetValueOnGameThread(), 0.f, 5.f);
	const bool bRideWeights = bLegacy && Lie.IsOn() && CVarOutfitRideOnSheet.GetValueOnGameThread() > 1;
	// a legacy garment whose own weights can be read skins with the blend of its own and the transferred ones (MwhOutfitFit::BlendWeights), and the material slots it
	// names (UMwhOutfit::OwnWeightSlots) with its own alone; a garment that keeps none on the CPU skins as its item says
	const bool bSlotsOwn = bLegacy && !OL->WornOutfit->OwnWeightSlots.IsEmpty() && CVarOutfitOwnSlots.GetValueOnGameThread() != 0;
	TSharedPtr<TArray<TArray<MwhOutfitFit::FWeights>>> OwnToRead;
	const TSharedPtr<const TArray<TArray<MwhOutfitFit::FWeights>>> Own = bLegacy ? GetOutfitOwnWeights(bQuick ? &OwnToRead : nullptr) : nullptr;
	Laps.At(TEXT("own_weights"));
	TSharedPtr<TArray<TArray<uint8>>> OwnMask;
	TArray<int32> OwnSlots;
	if (bSlotsOwn && Own.IsValid())
	{
		OwnSlots = OL->WornOutfit->OwnWeightSlots;
		if (const FSkeletalMeshRenderData* RenderData = OL->OutfitMesh->GetResourceForRendering())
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
	Laps.At(TEXT("own_mask"));
	// the body as it is now, for its skin weights (once the body's own have come for this shape)
	const bool bTransferWeights = CVarOutfitTransferWeights.GetValueOnGameThread() && (!OL->WornOutfit->bOwnSkinWeights || Own.IsValid());
	// A legacy garment's fit reads the body's bones by what their skin does in a pose
	TSharedPtr<TMap<int32, float>> MobileBones;
	TSharedPtr<MwhOutfitFit::FMixedClearance> Mixed;
	TSharedPtr<TSet<int32>> JumpBones;
	TSharedPtr<MwhOutfitFit::FStretchBound> StretchBound;
	if (bLegacy && BodyKit && BodyKit->Mesh)
	{
		const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
		MobileBones = MakeShared<TMap<int32, float>>();
		const float MobileChest = FMath::Clamp(OutfitTuning::CVarMobileChest.GetValueOnGameThread(), 0.f, 1.f);
		JumpBones = MakeShared<TSet<int32>>();
		Mixed = MakeShared<MwhOutfitFit::FMixedClearance>();
		Mixed->ExtraCm = bDrapes ? 0.f : OutfitTuning::MixedExtraMmNow() * 0.1f;
		Mixed->MobileUpFrom = OutfitTuning::CVarMobileUpFrom.GetValueOnGameThread();
		Mixed->MobileUpTo = Mixed->MobileUpFrom + 0.3f;
		if (CVarOutfitStretchBound.GetValueOnGameThread() > 1.f)
		{
			StretchBound = MakeShared<MwhOutfitFit::FStretchBound>();
			StretchBound->MaxGrowth = CVarOutfitStretchBound.GetValueOnGameThread();
			StretchBound->MaxPasses = OutfitTuning::StretchPasses;
			StretchBound->GroupReachCm = { 0.f, OutfitTuning::StretchArmCm, OutfitTuning::StretchLegCm, OutfitTuning::StretchClavCm };
			StretchBound->BoneGroup.Init(0, BodyRef.GetRawBoneNum());
			if (const float LegSidesCm = CVarOutfitStretchSides.GetValueOnGameThread(); LegSidesCm > 0.f)
			{
				StretchBound->SideReachCm = { 0.f, OutfitTuning::StretchArmSidesCm, LegSidesCm, OutfitTuning::StretchClavSidesCm };
				StretchBound->BoneSide.Init(0, BodyRef.GetRawBoneNum());
			}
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
			// (not the breasts' and the shoulder blades', which are only named as the clavicle's)
			const float MobileShare = !bMobile ? 0.f : Name.StartsWith(TEXT("clavicle_pec")) || Name.StartsWith(TEXT("clavicle_scap")) ? MobileChest : 1.f;
			if (MobileShare > 0.f)
			{
				MobileBones->Add(Bone, MobileShare);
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
				if (!StretchBound->BoneSide.IsEmpty() && StretchBound->BoneGroup[Bone] != 0)
				{
					StretchBound->BoneSide[Bone] = Name.EndsWith(TEXT("_r")) || Name.Contains(TEXT("_r_")) ? 1 : 0;
				}
			}
		}
	}
	Laps.At(TEXT("bones"));
	// the garments worn over this one, as last fitted (the layers before it: a top over a bottom, a bottom over shoes): it is kept inside them
	// (MwhOutfitFit::TuckUnder; Docs/CYCLE6.md, Wardrobe and cloth)
	TSharedPtr<TArray<FVector3f>> OuterAll, Outer, OuterStill;
	TArray<TWeakObjectPtr<USkeletalMesh>> OuterMeshes;
	if (CVarOutfitTuck.GetValueOnGameThread() != 0)
	{
		OuterAll = MakeShared<TArray<FVector3f>>();
		Outer = MakeShared<TArray<FVector3f>>();
		OuterStill = MakeShared<TArray<FVector3f>>();
		GatherOuterLayers(OL->Index, *OuterAll, *Outer, *OuterStill, OuterMeshes);
		if (OuterAll->IsEmpty())
		{
			OuterAll.Reset();
			Outer.Reset();
			OuterStill.Reset();
		}
	}
	// (a coat: what of this garment lies deep in from its open edges, and, for a garment that hangs, the coat's own cloth as it is fitted)
	TSharedPtr<TArray<FVector3f>> Shell, CoatPoints, CoatNormals;
	TSharedPtr<TArray<uint8>> ShellDepth;
	uint8 UnderShellIs = HiddenUnderCoat;
	const float CoatCoverMm = CVarOutfitCoatCoverMm.GetValueOnGameThread(), CoatGapCm = 0.1f * CVarOutfitUnderCoatGapMm.GetValueOnGameThread();
	for (int32 Layer = 0; Outer.IsValid() && Layer < MwhWardrobe::NumOutfitLayers; ++Layer)
	{
		const FMwhOutfitLayer& L = OutfitLayers[Layer];
		if (Layer != MwhWardrobe::LayerOuter || !MwhWardrobe::LiesOver(Layer, OL->Index) || !L.WornOutfit || !L.WornOutfit->bDrapes || L.OutfitLod0.IsEmpty()
			|| !MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, Layer))
		{
			continue;
		}
		if (CoatCoverMm > 0.f && L.WornSizeData && L.WornSizeData->CoverDepth.Num() == L.OutfitLod0.Num())
		{
			Shell = MakeShared<TArray<FVector3f>>(L.OutfitLod0);
			ShellDepth = MakeShared<TArray<uint8>>(L.WornSizeData->CoverDepth);
			UnderShellIs = L.WornOutfit->bCoversWhileArmsAreDown ? HiddenWhileArmsAreDown : HiddenUnderCoat;
		}
		// (the coat on screen, as OutfitLod0 is: the mesh of the one that replaces it, or of its next size, is in OutfitMesh before it is fitted)
		USkeletalMesh* CoatShown = L.OutfitComponent ? L.OutfitComponent->GetSkeletalMeshAsset() : nullptr;
		if (CoatGapCm > 0.f && OL->WornOutfit->bDrapes && CoatShown)
		{
			CoatPoints = MakeShared<TArray<FVector3f>>();
			CoatNormals = MakeShared<TArray<FVector3f>>();
			for (const TObjectPtr<UClothingAssetBase>& Base : CoatShown->GetMeshClothingAssets())
			{
				const UClothingAssetCommon* Asset = Cast<UClothingAssetCommon>(Base.Get());
				if (Asset && !Asset->LodData.IsEmpty() && Asset->LodData[0].PhysicalMeshData.Normals.Num() == Asset->LodData[0].PhysicalMeshData.Vertices.Num())
				{
					const TArray<FVector3f>& Points = Asset->LodData[0].PhysicalMeshData.Vertices;
					const TArray<FVector3f>& Normals = Asset->LodData[0].PhysicalMeshData.Normals;
					FVector3f Middle = FVector3f::ZeroVector;
					for (const FVector3f& P : Points)
					{
						Middle += P / float(FMath::Max(Points.Num(), 1));
					}
					int32 Outward = 0;
					for (int32 Point = 0; Point < Points.Num(); ++Point)
					{
						Outward += (Points[Point].X - Middle.X) * Normals[Point].X + (Points[Point].Y - Middle.Y) * Normals[Point].Y > 0.f ? 1 : -1;
					}
					const float Way = Outward < 0 && CVarOutfitCoatOutward.GetValueOnGameThread() != 0 ? -1.f : 1.f;
					CoatPoints->Append(Points);
					for (const FVector3f& Normal : Normals)
					{
						CoatNormals->Add(Normal * Way);
					}
				}
			}
		}
	}
	Laps.At(TEXT("outer"));
	// (under a coat's sleeves this garment's own are not drawn from the elbow on: which bones those are. A cape has no sleeves)
	TBitArray<> ForearmBones;
	{
		const float* Asked = OL->WornOutfit->bDrapes ? OL->WornOutfit->Drape.Find(TEXT("UnderCoatForearm")) : nullptr;
		const int32 Forearms = CVarOutfitUnderCoatForearm.GetValueOnGameThread();
		if (Shell.IsValid() && UnderShellIs == HiddenUnderCoat && OL->WornOutfit->bDrapes && BodyKit && BodyKit->Mesh && (Forearms < 0 ? Asked && *Asked > 0.f : Forearms > 0))
		{
			const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
			ForearmBones.Init(false, BodyRef.GetRawBoneNum());
			for (int32 Bone = 0; Bone < BodyRef.GetRawBoneNum(); ++Bone)
			{
				const int32 Parent = BodyRef.GetRawParentIndex(Bone);
				ForearmBones[Bone] = BodyRef.GetBoneName(Bone).ToString().StartsWith(TEXT("lowerarm_")) || (Parent != INDEX_NONE && ForearmBones[Parent]);
			}
		}
	}
	// (a garment may ask for more: UMwhOutfit::Drape, TuckMore, mm)
	const float* TuckMore = OL->WornOutfit->Drape.Find(TEXT("TuckMore"));
	const float TuckMarginCm = (CVarOutfitTuckMarginMm.GetValueOnGameThread() + (TuckMore ? *TuckMore * CVarOutfitTuckOwn.GetValueOnGameThread() : 0.f)) * 0.1f;
	const float TuckFloorCm = CVarOutfitTuckFloorMm.GetValueOnGameThread() * 0.1f;
	const float TuckSlope = CVarOutfitTuckSlope.GetValueOnGameThread();
	const float TuckReachCm = OL->WornOutfit->bDrapes ? FMath::Clamp(CVarOutfitTuckReachMm.GetValueOnGameThread(), 10.f, 300.f) * 0.1f : 6.f;
	// (trousers under a dress, the garment whose shape GatherOuterLayers took. A skirt goes in behind the top's cloth as cloth)
	MwhOutfitFit::FPressUnder PressUnder;
	if (OL->Index == MwhWardrobe::LayerBottom && !OL->WornOutfit->bDrapes)
	{
		// (as steep whatever the depth: 25 mm set in 3 cm in from what a dress leaves open and are whole after 7 more)
		PressUnder.PressCm = BottomPressCm();
		PressUnder.FromCm = 1.2f * PressUnder.PressCm;
		PressUnder.OverCm = 2.8f * PressUnder.PressCm;
	}
	Inputs->PressCm = PressUnder.PressCm;
	// the garments under this one, each as it is fitted on its own: this one is lifted over them (MwhOutfitFit::LiftOver), and its cloth stops at them
	const float* LiftOwn = CVarOutfitLiftOwn.GetValueOnGameThread() != 0 && OL->WornOutfit->bDrapes ? OL->WornOutfit->Drape.Find(TEXT("LiftMm")) : nullptr;
	const FMwhOutfitLayer& Bottom = OutfitLayers[MwhWardrobe::LayerBottom];
	const bool bOverHanging = OL->Index == MwhWardrobe::LayerTop && CVarOutfitLiftMm.GetValueOnGameThread() > 0.f && Bottom.WornOutfit && Bottom.WornOutfit->bDrapes
		&& MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, MwhWardrobe::LayerBottom);
	const float LiftCm = ((LiftOwn && CVarOutfitLiftMm.GetValueOnGameThread() > 0.f ? FMath::Max(*LiftOwn, 0.f) : CVarOutfitLiftMm.GetValueOnGameThread())
		+ (bOverHanging ? FMath::Clamp(CVarOutfitLiftHangMm.GetValueOnGameThread(), 0.f, 20.f) : 0.f)) * 0.1f;
	const int32 ClothRounds = FMath::Clamp(CVarOutfitLiftOffCloth.GetValueOnGameThread(), 1, 6);
	const float ClothRoundsCm = FMath::Max(CVarOutfitLiftRoundsMm.GetValueOnGameThread(), 0.f) * 0.1f;
	// (... its layers together: mwh.Outfit.LiftTogetherCm, or what the garment asks for itself)
	const float LiftTogetherAsked = CVarOutfitLiftTogether.GetValueOnGameThread();
	const float* LiftTogetherOwn = OL->WornOutfit->Drape.Find(TEXT("LiftTogether"));
	const float LiftTogetherCm = LiftTogetherAsked >= 0.f ? LiftTogetherAsked : LiftTogetherOwn ? FMath::Max(*LiftTogetherOwn, 0.f) : 0.f;
	// (... how far the way it was moved is evened out)
	const float EvenFitAsked = CVarOutfitEvenFit.GetValueOnGameThread();
	const float* EvenFitOwn = OL->WornOutfit->bDrapes ? OL->WornOutfit->Drape.Find(TEXT("EvenFit")) : nullptr;
	const float EvenFitCm = FMath::Clamp(EvenFitAsked >= 0.f ? EvenFitAsked : EvenFitOwn ? *EvenFitOwn : 0.f, 0.f, 6.f);
	// (... and how much of the lift its sleeves take)
	const float LiftSleevesAsked = CVarOutfitLiftSleeves.GetValueOnGameThread();
	const float* LiftSleevesOwn = OL->WornOutfit->bDrapes ? OL->WornOutfit->Drape.Find(TEXT("LiftSleeves")) : nullptr;
	const float LiftSleeves = FMath::Clamp(LiftSleevesAsked >= 0.f ? LiftSleevesAsked : LiftSleevesOwn ? *LiftSleevesOwn : 1.f, 0.f, 1.f);
	const float CoverCm = CVarOutfitCoverMm.GetValueOnGameThread() * 0.1f;
	const bool bCoverFromHem = CVarOutfitCoverFromHem.GetValueOnGameThread() != 0;
	const float CollarRide = OL->Index == MwhWardrobe::LayerTop ? FMath::Clamp(CVarOutfitCollarRide.GetValueOnGameThread(), 0.f, 1.f) : 0.f;
	TSet<int32> NeckBones;
	for (const TCHAR* NeckName : { TEXT("neck_01"), TEXT("neck_02"), TEXT("head") })
	{
		const int32 NeckBone = CollarRide > 0.f && BodyKit && BodyKit->Mesh ? BodyKit->Mesh->GetRefSkeleton().FindBoneIndex(FName(NeckName)) : INDEX_NONE;
		if (NeckBone != INDEX_NONE)
		{
			NeckBones.Add(NeckBone);
		}
	}
	const int32 EvenRounds = OL->Index == MwhWardrobe::LayerBottom && Data->ClothFolds.IsEmpty() ? FMath::Clamp(CVarOutfitEvenWeights.GetValueOnGameThread(), 0, 20) : 0;
	const float StiffCm = bDrapes ? 0.f : FMath::Clamp(CVarOutfitStiffParts.GetValueOnGameThread(), 0.f, 10.f);
	const float RoomSideCm = CVarOutfitRoomSideMm.GetValueOnGameThread() * 0.1f;
	Laps.At(TEXT("forearm"));
	TSharedPtr<TArray<FVector3f>> Inner;
	TSharedPtr<TArray<MwhOutfitFit::FWeights>> InnerWeights;
	// (a top's: the surfaces of what is under it)
	TArray<FVector3f> InnerNormals;
	if (CVarOutfitTuck.GetValueOnGameThread() != 0 && LiftCm > 0.f)
	{
		Inner = MakeShared<TArray<FVector3f>>();
		InnerWeights = MakeShared<TArray<MwhOutfitFit::FWeights>>();
		GatherInnerLayers(OL->Index, *Inner, *InnerWeights, OL->Index == MwhWardrobe::LayerTop && CVarOutfitLiftOffCloth.GetValueOnGameThread() != 0 ? &InnerNormals : nullptr);
		if (Inner->IsEmpty())
		{
			Inner.Reset();
		}
	}
	Laps.At(TEXT("inner"));
	// (the body's surface: for the transferred weights, for keeping a garment off the skin, and inside another)
	const bool bOnBody = bTransferWeights || ClearanceCm > 0.f || Outer.IsValid() || Inner.IsValid();
	const TSharedPtr<FMwhBodySurfaceOrder> BodyOrder = bOnBody && bQuick ? OrderBodySurface() : nullptr;
	const TSharedPtr<MwhOutfitFit::FBodySurface> BodyMade = bOnBody && !bQuick ? MakeBodySurface() : nullptr;
	Laps.At(TEXT("body_surface"));
	const int32 RelaxSetting = CVarOutfitRelaxWeights.GetValueOnGameThread();
	const int32 RelaxIterations = RelaxSetting >= 0 ? RelaxSetting : OL->WornOutfit->RelaxIterations;
	const float RelaxFactor = OL->WornOutfit->RelaxFactor;
	const bool bRecalculateNormals = CVarOutfitRecalculateNormals.GetValueOnGameThread();
	TWeakObjectPtr<USkeletalMesh> Mesh = OL->OutfitMesh.Get();
	// The size's cloth: each clothing asset's simulation mesh as cooked (read once while the asset lives: the fit writes the
	// asset's own), fitted on the task as the render mesh is (Docs/SM_INTEGRATION.md)
	TSharedPtr<FMwhOutfitClothFit> Cloth;
	// (the outfit mesh's bones as the body mesh's: the cloth's own weights)
	TArray<int32> BodyBoneOf;
	for (UClothingAssetBase* Base : OL->OutfitMesh->GetMeshClothingAssets())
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
				BodyBoneOf = NearestBonesByName(OL->OutfitMesh->GetRefSkeleton(), BodyKit->Mesh->GetRefSkeleton());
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
			Cloth->Mesh = OL->OutfitMesh.Get();
		}
		FMwhOutfitClothFit::FAsset& Item = Cloth->Assets.AddDefaulted_GetRef();
		Item.Asset = Asset;
		Item.MeshAsset = OL->OutfitMesh->GetMeshClothingAssets().IndexOfByKey(Base);
		Item.Rest = Cooked;
		Item.Own = CookedOwn;
		TSharedPtr<const TArray<uint32>>& CookedIndices = ClothIndexCache.FindOrAdd(Asset);
		if (!CookedIndices.IsValid())
		{
			CookedIndices = MakeShared<const TArray<uint32>>(Asset->LodData[0].PhysicalMeshData.Indices);
		}
		Item.Indices = CookedIndices;
		// (as cooked: the asset's own were shaped for the body before, ApplyOutfitCloth)
		if (const TArray<float>* Built = ClothMaxDistanceCache.Find(Asset); Built && !Built->IsEmpty())
		{
			Item.Free = *Built;
		}
		else if (const FPointWeightMap* Limits = Asset->LodData[0].PhysicalMeshData.FindWeightMap(EWeightMapTargetCommon::MaxDistance))
		{
			Item.Free = Limits->Values;
		}
		Item.NormalIndices = UMwhGarmentComponent::UsesPanelNormals() ? 3 * Data->ClothNormalTriangles : 0;
		if (const TSharedPtr<MwhOutfitFit::FPleats> Pleats = MwhOutfitFit::MakePleats(Data->ClothFolds, Data->ClothFoldRule, Data->ClothRing, Cooked->Num()))
		{
			// (how they hang: the garment's own settings, as those of its cloth)
			auto PleatSetting = [this](const TCHAR* Name, float Else)
			{
				const float* Value = OL->WornOutfit ? OL->WornOutfit->Drape.Find(Name) : nullptr;
				return Value ? *Value : Else;
			};
			Pleats->Flare = FMath::Clamp(PleatSetting(TEXT("Flare"), 0.f), 0.f, 0.5f);
			Pleats->FlareGive = PleatSetting(TEXT("FlareGive"), Pleats->FlareGive);
			Pleats->OpenHemCm = PleatSetting(TEXT("OpenHemCm"), 0.f);
			Pleats->ShutTop = FMath::Clamp(PleatSetting(TEXT("ShutTop"), 1.f), 0.f, 1.f);
			Item.Pleats = Pleats;
		}
		if (OwnMask.IsValid())
		{
			// (the asset's section of LOD 0: its material slot decides)
			if (const FSkeletalMeshRenderData* RenderData = OL->OutfitMesh->GetResourceForRendering(); RenderData && !RenderData->LODRenderData.IsEmpty())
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
	Laps.At(TEXT("cloth_items"));
	if (Cloth.IsValid())
	{
		// (the mapping as cooked, read before the first fit writes it)
		TSharedPtr<const TArray<FMwhOutfitClothFit::FCookedMap>>& CookedMap = ClothMapCache.FindOrAdd(OL->OutfitMesh.Get());
		if (!CookedMap.IsValid())
		{
			TArray<FMwhOutfitClothFit::FCookedMap> Read;
			ReadClothMapping(OL->OutfitMesh->GetResourceForRendering(), Read);
			CookedMap = MakeShared<const TArray<FMwhOutfitClothFit::FCookedMap>>(MoveTemp(Read));
		}
		Cloth->CookedMaps = CookedMap;
	}
	Laps.At(TEXT("cooked_map"));
	// (a legacy garment's: our push off the skin and its layers' steps part its two meshes. The Creator's own garment has neither, and its cooked mapping is 0.02 cm off)
	const bool bRefitMapping = CVarOutfitRefitClothMap.GetValueOnGameThread() != 0 && OL->WornOutfit->ClearanceCm > 0.f;
	const bool bSmoothMapping = CVarOutfitSmoothMapping.GetValueOnGameThread() != 0;
	const bool bOwnTriangles = bRefitMapping && CVarOutfitOwnTriangles.GetValueOnGameThread() != 0;
	DropStale(ClothRestCache);
	DropStale(ClothOwnCache);
	DropStale(ClothIndexCache);
	DropStale(ClothMapCache);
	// (a legacy garment is pushed off the body with its layers of cloth a few mm apart kept together, the cooked shape's pairs and mwh.Outfit.KeepLayers'
	// columns, and the push smoothed)
	MwhOutfitFit::FLayerRule LayerRule;
	LayerRule.Topology = OL->OutfitTopology.Get();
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
	Laps.At(TEXT("rules"));
	const TSharedPtr<const MwhOutfitFit::FPoseSet> PoseSet = bPoseFit || bWantCorrectives ? MakeOutfitPoseSet() : nullptr;
	Laps.At(TEXT("pose_set"));
	const bool bCorrectives = bWantCorrectives && PoseSet.IsValid() && OL->OutfitTopology.IsValid();
	Inputs->bPosesMissing = (bPoseFit || bWantCorrectives) && !OutfitPoses.IsValid();
	MwhOutfitFit::FPoseCorrectiveSettings CorrectiveSettings;
	CorrectiveSettings.ElevationFrom = OutfitTuning::PoseCorrectiveFrom;
	CorrectiveSettings.StretchMax = OutfitTuning::PoseCorrectiveStrain;
	CorrectiveSettings.ShrinkMin = 1.f / CorrectiveSettings.StretchMax;
	CorrectiveSettings.SmoothPasses = CVarOutfitPoseCorrectiveSmooth.GetValueOnGameThread();
	CorrectiveSettings.bSmooth = CorrectiveSettings.SmoothPasses > 0;
	CorrectiveSettings.ClearanceCm = CVarOutfitPoseCorrectiveClearanceMm.GetValueOnGameThread() * 0.1f;
	if (CVarOutfitPoseCorrectiveOwn.GetValueOnGameThread() != 0 && OL->WornOutfit->bDrapes)
	{
		const float* PushOwn = OL->WornOutfit->Drape.Find(TEXT("PosePushMm"));
		const float* SmoothOwn = OL->WornOutfit->Drape.Find(TEXT("PoseSmooth"));
		CorrectiveSettings.ClearanceCm = PushOwn ? *PushOwn * 0.1f : CorrectiveSettings.ClearanceCm;
		CorrectiveSettings.SmoothPasses = SmoothOwn ? FMath::Clamp(FMath::RoundToInt32(*SmoothOwn), 0, 60) : CorrectiveSettings.SmoothPasses;
		CorrectiveSettings.bSmooth = CorrectiveSettings.SmoothPasses > 0;
	}
	CorrectiveSettings.bPush = CorrectiveSettings.ClearanceCm >= 0.f;
	CorrectiveSettings.bStack = (CVarOutfitStack.GetValueOnGameThread() & 2) != 0;
	CorrectiveSettings.bFoldRims = (CVarOutfitStack.GetValueOnGameThread() & 4) != 0;
	CorrectiveSettings.SampleEdgeCm = OutfitTuning::PoseCorrectiveSampleMm * 0.1f;
	CorrectiveSettings.ShortClearanceCm = OutfitTuning::PoseCorrectiveShortMm * 0.1f;
	// (the coherence rule: whole for a thin body, half for the others, see MwhOutfitFit::FPoseCorrectiveSettings::PushCoherenceTo and OutfitBodyThinness)
	CorrectiveSettings.PushCoherenceTo = CVarOutfitPoseCorrectiveCoherence.GetValueOnGameThread() * FMath::Max(OutfitBodyThinness(), CVarOutfitPoseCorrectiveCoherenceAll.GetValueOnGameThread());
	CorrectiveSettings.PushCoherenceFrom = CorrectiveSettings.PushCoherenceTo > 0.f ? CorrectiveSettings.PushCoherenceTo - 0.5f : 0.f;
	const TSharedPtr<const TArray<FMwhOutfitSectionBones>> PoseSections = PoseSet.IsValid() && bPoseFit ? MakeOutfitSectionBones() : nullptr;
	MwhOutfitFit::FPoseFitSettings PoseFitSettings;
	PoseFitSettings.RampSlack = OutfitTuning::PoseFitRampSlack;
	PoseFitSettings.RampStretch = OutfitTuning::PoseFitRampStretch;
	PoseFitSettings.Stay = OutfitTuning::PoseFitStay;
	Laps.At(TEXT("sections"));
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
			if (Name.TrimStartAndEnd() != OL->WornOutfit->Name || (!Prefix.IsEmpty() && !FittedSizeName().StartsWith(Prefix)))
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
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_HIDEUV setting_chars=%d entries=%d rects=%d outfit=%s size=%s"), HideUvSetting.Len(), Entries.Num(), HideRects.Num(), *OL->WornOutfit->Name, *FittedSizeName()));
	}
	// (its creases that are made round, mwh.Outfit.EaseUv: written the same way)
	TArray<FVector4f> EaseRects;
	{
		TArray<FString> Entries;
		CVarOutfitEaseUv.GetValueOnGameThread().ParseIntoArray(Entries, TEXT(";"));
		for (const FString& Entry : Entries)
		{
			FString Key, Rects, Name, Prefix;
			if (!Entry.Split(TEXT(":"), &Key, &Rects))
			{
				continue;
			}
			if (!Key.Split(TEXT("/"), &Name, &Prefix))
			{
				Name = Key;
			}
			if (Name.TrimStartAndEnd() != OL->WornOutfit->Name || (!Prefix.TrimStartAndEnd().IsEmpty() && !FittedSizeName().StartsWith(Prefix.TrimStartAndEnd())))
			{
				continue;
			}
			TArray<FString> Parts;
			Rects.ParseIntoArrayWS(Parts);
			for (FString Part : Parts)
			{
				Part.ReplaceCharInline(TEXT('_'), TEXT(','));
				TArray<FString> Values;
				Part.ParseIntoArray(Values, TEXT(","));
				if (Values.Num() == 4)
				{
					EaseRects.Emplace(FCString::Atof(*Values[0]), FCString::Atof(*Values[1]), FCString::Atof(*Values[2]), FCString::Atof(*Values[3]));
				}
			}
		}
	}
	// (the garment's pieces that hang, mwh.Outfit.HangUv: Name[/SizePrefix]:u0,v0,u1,v1 ...; ...)
	TArray<FVector4f> HangRects;
	{
		TArray<FString> Entries;
		CVarOutfitHangUv.GetValueOnGameThread().ParseIntoArray(Entries, TEXT(";"));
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
			if (Name.TrimStartAndEnd() != OL->WornOutfit->Name || (!Prefix.IsEmpty() && !FittedSizeName().StartsWith(Prefix)))
			{
				continue;
			}
			TArray<FString> Parts;
			Rects.ParseIntoArrayWS(Parts);
			for (FString Part : Parts)
			{
				Part.ReplaceCharInline(TEXT('_'), TEXT(','));
				TArray<FString> Values;
				Part.ParseIntoArray(Values, TEXT(","));
				if (Values.Num() == 4)
				{
					HangRects.Emplace(FCString::Atof(*Values[0]), FCString::Atof(*Values[1]), FCString::Atof(*Values[2]), FCString::Atof(*Values[3]));
				}
			}
		}
	}
	Laps.At(TEXT("rects"));
	const float ChestBridgeCm = CVarOutfitChestBridgeMm.GetValueOnGameThread() * 0.1f;
	// (the Creator's own garment stays as its graph makes it)
	const bool bWeldSeams = (bLegacy || bDrapes) && CVarOutfitWeldSeams.GetValueOnGameThread() != 0;
	const FReferenceSkeleton* BodyBones = BodyKit && BodyKit->Mesh ? &BodyKit->Mesh->GetRefSkeleton() : nullptr;
	const TStaticArray<int32, 2> ChestBones{ BodyBones ? BodyBones->FindRawBoneIndex(TEXT("clavicle_pec_l")) : INDEX_NONE, BodyBones ? BodyBones->FindRawBoneIndex(TEXT("clavicle_pec_r")) : INDEX_NONE };
	const float* OwnLast = bDrapes ? OL->WornOutfit->Drape.Find(TEXT("OwnLast")) : nullptr;
	const bool bOwnLast = OwnLast && *OwnLast > 0.f && CVarOutfitOwnLast.GetValueOnGameThread() != 0;
	// (mwh.Outfit.EvenEnds: which bones are a forearm or a calf and what follows it, by limb)
	const int32 EndRounds = (OL->Index == MwhWardrobe::LayerTop || OL->Index == MwhWardrobe::LayerBottom) && !bOwnLast && Data->ClothFolds.IsEmpty() ? FMath::Clamp(CVarOutfitEvenEnds.GetValueOnGameThread(), 0, 60) : 0;
	const int32 EndRoundsAgain = EndRounds > 0 ? FMath::Clamp(CVarOutfitEvenEndsAgain.GetValueOnGameThread(), 0, 60) : 0;
	TArray<uint8> LimbOf;
	if (EndRounds > 0 && BodyBones)
	{
		const FName Limbs[] = { TEXT("lowerarm_l"), TEXT("lowerarm_r"), TEXT("calf_l"), TEXT("calf_r") };
		LimbOf.SetNumZeroed(BodyBones->GetRawBoneNum());
		for (int32 Bone = 0; Bone < LimbOf.Num(); ++Bone)
		{
			const int32 Parent = BodyBones->GetRawParentIndex(Bone);
			const int32 Limb = MakeArrayView(Limbs).Find(BodyBones->GetBoneName(Bone));
			LimbOf[Bone] = Limb != INDEX_NONE ? uint8(Limb + 1) : Parent != INDEX_NONE ? LimbOf[Parent] : uint8(0);
		}
	}
	const float* const SeamEven = bOwnLast ? OL->WornOutfit->Drape.Find(TEXT("SeamEven")) : nullptr;
	const int32 SeamRounds = SeamEven && CVarOutfitSeamEven.GetValueOnGameThread() != 0 ? FMath::Clamp(FMath::RoundToInt32(*SeamEven), 0, 100) : 0;
	const float* const RideInside = bDrapes ? OL->WornOutfit->Drape.Find(TEXT("RideInside")) : nullptr;
	const float HeldFadeOwnCm = bDrapes ? DrapeOrTried(OL->WornOutfit.Get(), TEXT("HeldFade")) * CVarClothHeldFadeOwn.GetValueOnGameThread() : 0.f;
	const float RideInsideShare = RideInside ? *RideInside * CVarClothRideInside.GetValueOnGameThread() : 0.f;
	// (not on the forearm: under a band the bell of a wide sleeve falls from one row to the next, and mixed with its skinned place it stood out in a ring)
	TBitArray<> FadeNotBones;
	if (HeldFadeOwnCm > 0.f && BodyKit && BodyKit->Mesh)
	{
		const FReferenceSkeleton& FadeRef = BodyKit->Mesh->GetRefSkeleton();
		FadeNotBones.Init(false, FadeRef.GetRawBoneNum());
		for (int32 Bone = 0; Bone < FadeRef.GetRawBoneNum(); ++Bone)
		{
			const int32 Parent = FadeRef.GetRawParentIndex(Bone);
			FadeNotBones[Bone] = FadeRef.GetBoneName(Bone).ToString().StartsWith(TEXT("lowerarm_")) || (Parent != INDEX_NONE && FadeNotBones[Parent]);
		}
	}
	const int32 Follow = CVarOutfitFollow.GetValueOnGameThread();
	const float SleeveGrowth = !bDrapes || !StretchBound.IsValid() || OL->WornOutfit->SleeveGrowth <= 1.f ? 0.f
		: CVarOutfitSleeveGrowth.GetValueOnGameThread() < 0.f ? OL->WornOutfit->SleeveGrowth : CVarOutfitSleeveGrowth.GetValueOnGameThread();
	const float HangClearanceCm = CVarOutfitHangClearanceMm.GetValueOnGameThread() * 0.1f;
	if (Cloth.IsValid())
	{
		// (cycle 8, mwh.Cloth.Loose: whether this garment's cloth hangs from the shoulders or the waistband, and the numbers its limits are made with; the coat over it, if one
		// is worn and fitted already: when it comes later, this garment is fitted once more under it)
		const FMwhOutfitLayer& Coat = OutfitLayers[MwhWardrobe::LayerOuter];
		const bool bUnderCoat = MwhWardrobe::LiesOver(Coat.Index, OL->Index) && Coat.WornOutfit && MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, Coat.Index);
		MwhClothLoose::FillSettings(OL->WornOutfit, BodyBones, bUnderCoat ? TConstArrayView<FVector3f>(Coat.OutfitLod0) : TConstArrayView<FVector3f>(), *Cloth);
	}
	Laps.At(TEXT("loose"));
	const bool bHangCloth = CVarOutfitHangCloth.GetValueOnGameThread() != 0;
	MwhOutfitFit::FSmoothLift SmoothLift;
	SmoothLift.FallCm = FMath::Max(CVarOutfitLiftFallMm.GetValueOnGameThread() * 0.1f, 0.1f);
	SmoothLift.Rounds = FMath::Clamp(CVarOutfitLiftRounds.GetValueOnGameThread(), 1, 4);
	SmoothLift.SecondCapCm = FMath::Max(CVarOutfitLiftSecondCapMm.GetValueOnGameThread() * 0.1f, 0.f);
	SmoothLift.Sweeps = FMath::Clamp(CVarOutfitLiftSweeps.GetValueOnGameThread(), 1, 200);
	SmoothLift.CrossNormal = CVarOutfitCapNormal.GetValueOnGameThread();
	SmoothLift.CrossWhole = CVarOutfitCapWhole.GetValueOnGameThread();
	SmoothLift.OverSpreadCm = FMath::Clamp(CVarOutfitLiftSpreadMm.GetValueOnGameThread() * 0.1f, 1.f, 20.f);
	SmoothLift.bOneSheet = !bDrapes && CVarOutfitOneSheet.GetValueOnGameThread() != 0;
	SmoothLift.OverMeanCm = bDrapes || OL->Index == MwhWardrobe::LayerOuter ? 0.f : FMath::Clamp(CVarOutfitLiftMeanMm.GetValueOnGameThread() * 0.1f, 0.f, 10.f);
	const float* const UnderPiece = CVarOutfitUnderPiece.GetValueOnGameThread() != 0 && OL->WornOutfit ? OL->WornOutfit->Drape.Find(TEXT("UnderPieceCm")) : nullptr;
	const float UnderPieceCm = UnderPiece ? *UnderPiece : TNumericLimits<float>::Max();
	Laps.At(TEXT("lift"));
	OL->OutfitFitTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Data, Size, Serial, Mesh, Rest = OL->OutfitRest, Topology = OL->OutfitTopology, Targets = MoveTemp(Targets), BodyMade, BodyOrder, OwnToRead, FitMesh = bQuick ? OL->OutfitMesh.Get() : nullptr, BodyMesh = bQuick ? BodyKit->Mesh.Get() : nullptr,
		MaxInfluences = CVarOutfitMaxInfluences.GetValueOnGameThread(), PoseSet, PoseSections, SmoothLift, bSmoothFit = CVarOutfitSmoothFit.GetValueOnGameThread() != 0, bKeepStages = CVarOutfitKeepStages.GetValueOnGameThread() != 0,
		PoseFitSettings, HideRects, Shell, ShellDepth, UnderShellIs, ForearmBones, CoatCoverMm, CoatPoints, CoatNormals, CoatGapCm, HangRects, EaseRects, TuckSewnCm = 0.1f * FMath::Clamp(CVarOutfitTuckSewn.GetValueOnGameThread(), 0.f, 10.f), HangClearanceCm, bHangCloth, bRefitMapping, bOwnTriangles, bSmoothMapping, bDrapes, Lie, bRideOnSheet, RideLiftCm, bRideWeights, ChestBones, ChestBridgeCm, bWeldSeams, bCorrectives, CorrectiveSettings, RelaxIterations, RelaxFactor, bRecalculateNormals, Cloth, bTransferWeights, bLegacy, ClearanceCm, ClearanceDepthCm,
		MobileExtraCm, Own, MobileBones, Mixed, LayerRule, OwnMask, bSlotsOwn, JumpBones, InpaintSettings, StretchBound, SleeveGrowth, CollarRide, NeckBones, EvenRounds, EndRounds, EndRoundsAgain, LimbOf, StiffCm, Follow, Outer, OuterAll, OuterStill, OuterMeshes, TuckMarginCm, TuckFloorCm, TuckSlope, TuckReachCm, PressUnder, bTuckCloth = CVarOutfitTuckCloth.GetValueOnGameThread() != 0, Inner, InnerWeights, InnerNormals = MoveTemp(InnerNormals), ClothRounds, ClothRoundsCm, Inputs, LiftCm, EvenFitCm, LiftTogetherCm, LiftSleeves, CoverCm, bCoverFromHem, RoomSideCm, bUntwist = bDrapes && CVarOutfitUntwist.GetValueOnGameThread() != 0, bOwnLast, PushSlope = CVarOutfitPushSlope.GetValueOnGameThread(),
		UnderPieceCm, SeamRounds, HeldFadeOwnCm, FadeNotBones, RideInsideShare, StackBits = CVarOutfitStack.GetValueOnGameThread(), bLockAcross = CVarOutfitLockAcross.GetValueOnGameThread() != 0, BoundLocked = CVarOutfitBoundLocked.GetValueOnGameThread(), LiftEven = FMath::Clamp(CVarOutfitLiftEven.GetValueOnGameThread(), -64, 64),
		PushEven = FMath::Clamp(CVarOutfitPushEven.GetValueOnGameThread(), 0, 64)]()
		{
			TSharedPtr<FMwhOutfitFitResult> Result = MakeShared<FMwhOutfitFitResult>();
			Result->Serial = Serial;
			Result->Size = Size;
			Result->Mesh = Mesh;
			const double Start = FPlatformTime::Seconds();
			if (OwnToRead.IsValid())
			{
				ReadOutfitOwnWeights(*FitMesh, *BodyMesh, *OwnToRead);
			}
			const TSharedPtr<const MwhOutfitFit::FBodySurface> Body = BodyOrder.IsValid() ? TSharedPtr<const MwhOutfitFit::FBodySurface>(BodyOrder->Get()) : BodyMade;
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
			MwhOutfitFit::FLieMove LieMove, PushMove, LiftMove, TuckMove;
			Result->bSmoothFit = bSmoothFit;
			if (bKeepStages && !Result->Positions.IsEmpty())
			{
				Result->Stages.Add(TPair<FString, TArray<FVector3f>>(FString(TEXT("rbf")), Result->Positions[0]));
			}
			if (Body.IsValid())
			{
				if (ClearanceCm > 0.f)
				{
					// (a garment the RBF left in the skin: out to the clearance, before the normals are made and the weights transferred; layers of
					// cloth that lie a few mm apart go out together, so the gap between them stays)
					MwhOutfitFit::FLayerRule Layers = LayerRule;
					for (int32 LodIndex = 0; LodIndex < Result->Positions.Num(); ++LodIndex)
					{
						Layers.Lod = LodIndex;
						const TArray<FVector3f> Before = Result->Positions[LodIndex];
						const bool bLies = Lie.IsOn() && Topology.IsValid() && Topology->Lods.IsValidIndex(LodIndex) && Data->OwnShare.IsValidIndex(LodIndex);
						TArray<float> EdgeCm, KeepShare;
						if (bLies)
						{
							MwhOutfitFit::EdgeDistance(Topology->Lods[LodIndex], Before, Data->OwnShare[LodIndex].Values, 6.f, EdgeCm);
							if (Lie.EdgeGapCm > 0.f)
							{
								// (an edge that lies on the skin keeps less of the clearance, all of it from 2.5 cm in)
								const float AtEdge = FMath::Min(Lie.EdgeGapCm / ClearanceCm, 1.f);
								KeepShare.SetNumUninitialized(EdgeCm.Num());
								for (int32 V = 0; V < EdgeCm.Num(); ++V)
								{
									KeepShare[V] = FMath::Lerp(AtEdge, 1.f, FMath::SmoothStep(0.f, 2.5f, EdgeCm[V]));
								}
							}
						}
						// (a piece sewn in under it lies on the skin, or in it where that is not drawn)
						if (bDrapes && UnderPieceCm < ClearanceCm && Data->OwnShare.IsValidIndex(LodIndex) && Data->OwnShare[LodIndex].Values.Num() == Before.Num())
						{
							const TArray<uint8>& Marks = Data->OwnShare[LodIndex].Values;
							for (int32 V = 0; V < Marks.Num(); ++V)
							{
								if (Marks[V] == MwhOutfitFit::UnderPieceMark)
								{
									if (KeepShare.IsEmpty())
									{
										KeepShare.Init(1.f, Marks.Num());
									}
									KeepShare[V] = UnderPieceCm / ClearanceCm;
								}
							}
						}
						const double PushStart = FPlatformTime::Seconds();
						if (bSmoothFit)
						{
							const MwhOutfitFit::FSmoothLiftStats Lifted = MwhOutfitFit::PushSmooth(*Body, ClearanceCm, ClearanceDepthCm, Result->Positions[LodIndex], SmoothLift,
								MobileBones.Get(), MobileExtraCm, Topology.IsValid() ? &Layers : nullptr, Mixed.Get(), KeepShare);
							if (PushEven > 0 && Topology.IsValid() && Topology->Lods.IsValidIndex(LodIndex))
							{
								// (mwh.Outfit.PushEven: the push's ways as one field over the cloth, each vertex as far as the push took it)
								MwhOutfitFit::EvenLift(Topology->Lods[LodIndex], Before, PushEven, Result->Positions[LodIndex]);
							}
							if (LodIndex == 0)
							{
								// (the cloth's particles go where the cloth drawn over them went)
								Result->Push = Lifted;
								PushMove.At = Before;
								PushMove.Move.SetNumUninitialized(Before.Num());
								for (int32 V = 0; V < Before.Num(); ++V)
								{
									PushMove.Move[V] = Result->Positions[LodIndex][V] - Before[V];
								}
							}
							else
							{
								// (the parts' times are all LODs'; the counts are LOD 0's)
								Result->Push.MeasureMs += Lifted.MeasureMs;
								Result->Push.LinkMs += Lifted.LinkMs;
								Result->Push.SolveMs += Lifted.SolveMs;
								Result->Push.WayMs += Lifted.WayMs;
							}
						}
						else
						{
							MwhOutfitFit::PushOutOfBody(*Body, ClearanceCm, ClearanceDepthCm, Result->Positions[LodIndex], MobileBones.Get(), MobileExtraCm,
								Topology.IsValid() ? &Layers : nullptr, Mixed.Get(), KeepShare);
							MwhOutfitFit::SmoothPush(Before, Result->Positions[LodIndex], PushSlope);
						}
						Result->PushMs += (FPlatformTime::Seconds() - PushStart) * 1000.0;
						if (bKeepStages && LodIndex == 0)
						{
							// (the other push from the same start: the two compared from one fit)
							TArray<FVector3f> Other = Before;
							if (bSmoothFit)
							{
								// (the push as it was before cycle 8, with its two extra clearances of 10 and 25 mm whatever they are set to now: before and after from one fit)
								MwhOutfitFit::FMixedClearance Shipped;
								if (Mixed.IsValid())
								{
									Shipped = *Mixed;
								}
								Shipped.ExtraCm = bDrapes ? 0.f : 2.5f;
								MwhOutfitFit::PushOutOfBody(*Body, ClearanceCm, ClearanceDepthCm, Other, MobileBones.Get(), bDrapes ? 0.f : 1.f, Topology.IsValid() ? &Layers : nullptr,
									Mixed.IsValid() ? &Shipped : nullptr, KeepShare);
								MwhOutfitFit::SmoothPush(Before, Other, PushSlope);
							}
							else
							{
								MwhOutfitFit::PushSmooth(*Body, ClearanceCm, ClearanceDepthCm, Other, SmoothLift, MobileBones.Get(), MobileExtraCm, Topology.IsValid() ? &Layers : nullptr, Mixed.Get(), KeepShare);
							}
							Result->Stages.Add(TPair<FString, TArray<FVector3f>>(FString(bSmoothFit ? TEXT("pushold") : TEXT("pushnew")), MoveTemp(Other)));
							Result->Stages.Add(TPair<FString, TArray<FVector3f>>(FString(bSmoothFit ? TEXT("pushnew") : TEXT("pushold")), Result->Positions[LodIndex]));
						}
						if (bLies)
						{
							const double LieStart = FPlatformTime::Seconds();
							MwhOutfitFit::LieOnBody(*Body, Topology->Lods[LodIndex], Data->OwnShare[LodIndex].Values, EdgeCm, Lie, Result->Positions[LodIndex], LodIndex == 0 ? &LieMove : nullptr);
							if (LodIndex == 0)
							{
								Result->LieMs = (FPlatformTime::Seconds() - LieStart) * 1000.0;
								for (const FVector3f& Move : LieMove.Move)
								{
									Result->LieMostCm = FMath::Max(Result->LieMostCm, Move.Size());
								}
							}
							if (bRideOnSheet)
							{
								MwhOutfitFit::RideOnSheet(Topology->Lods[LodIndex], Before, RideLiftCm, Result->Positions[LodIndex]);
							}
						}
					}
				}
				if (Inner.IsValid())
				{
					// (over the garments worn under it: a shirt's hem round a waistband)
					const double OverStart = FPlatformTime::Seconds();
					for (int32 LodIndex = 0; LodIndex < Result->Positions.Num(); ++LodIndex)
					{
						float Most = 0.f;
						const bool bEaseSleeves = LiftSleeves < 1.f && StretchBound.IsValid() && Own.IsValid() && Own->IsValidIndex(LodIndex);
						// (mwh.Outfit.LiftEven: the lift's ways as one field over the cloth)
						const bool bEvenLift = (LiftEven < 0 || (LiftEven > 0 && SmoothLift.OverMeanCm > 0.f)) && Topology.IsValid() && Topology->Lods.IsValidIndex(LodIndex);
						const bool bOffCloth = !InnerNormals.IsEmpty() && InnerNormals.Num() == Inner->Num();
						const TArray<FVector3f> Unlifted = bEaseSleeves || bEvenLift || bOffCloth ? Result->Positions[LodIndex] : TArray<FVector3f>();
						TArray<int32> Outermost;
						if (bOffCloth && Topology.IsValid() && Topology->Lods.IsValidIndex(LodIndex))
						{
							MwhOutfitFit::StackTops(Topology->Lods[LodIndex], *Body, Result->Positions[LodIndex], Outermost);
							// (nor does cloth ask that faces down or in: the facing that closes a hoodie's band reached 6 cm behind the trousers, and the whole belly went out with it)
							TArray<FVector3f> Facing;
							MwhOutfitFit::OutwardNormals(Topology->Lods[LodIndex], Result->Positions[LodIndex], 0.3f, Facing);
							for (int32 V = 0; V < Outermost.Num() && V < Facing.Num(); ++V)
							{
								if (Facing[V].IsZero())
								{
									Outermost[V] = INDEX_NONE;
								}
							}
						}
						// (mwh.Outfit.Stack bit 8: the layers of its cloth go over the garment below as one stack)
						TArray<int32> LiftTops;
						if ((StackBits & 8) != 0 && bLegacy && Topology.IsValid() && Topology->Lods.IsValidIndex(LodIndex))
						{
							MwhOutfitFit::StackTops(Topology->Lods[LodIndex], *Body, Result->Positions[LodIndex], LiftTops);
						}
						const int32 Moved = MwhOutfitFit::LiftOver(*Body, *Inner, LiftCm, LiftMostCm, Result->Positions[LodIndex], &Most, SmoothLift.OverSpreadCm, SmoothLift.OverMeanCm, LiftTogetherCm, LiftTops, InnerNormals,
							ClothRounds, Outermost, ClothRoundsCm);
						if (bEvenLift)
						{
							MwhOutfitFit::EvenLift(Topology->Lods[LodIndex], Unlifted, FMath::Abs(LiftEven), Result->Positions[LodIndex], LiftTops);
						}
						if (bEaseSleeves)
						{
							EaseSleeveLift(*StretchBound, (*Own)[LodIndex], LiftSleeves, Unlifted, Result->Positions[LodIndex]);
						}
						if (bOffCloth && LodIndex == 0)
						{
							// (for the cloth's particles: they go as the cloth that is drawn, not each by a need of its own)
							LiftMove.At = Unlifted;
							LiftMove.Move.SetNumUninitialized(Unlifted.Num());
							for (int32 V = 0; V < Unlifted.Num(); ++V)
							{
								LiftMove.Move[V] = Result->Positions[LodIndex][V] - Unlifted[V];
							}
						}
						if (bKeepStages && LodIndex == 0)
						{
							Result->Stages.Add(TPair<FString, TArray<FVector3f>>(FString(TEXT("over")), Result->Positions[LodIndex]));
							// (for mwh.outfitdump, <name>_st_overleft.bin, one entry: how many vertices a second lift would still move, how far at most (cm), how many the lift moved:
							// what of the garment under it the evened lift leaves nearer than the gap)
							TArray<FVector3f> Again = Result->Positions[LodIndex];
							float AgainMost = 0.f;
							const int32 AgainMoved = MwhOutfitFit::LiftOver(*Body, *Inner, LiftCm, LiftMostCm, Again, &AgainMost, SmoothLift.OverSpreadCm, SmoothLift.OverMeanCm, LiftTogetherCm, {}, InnerNormals);
							TArray<FVector3f> LiftLeft;
							LiftLeft.Add(FVector3f(float(AgainMoved), AgainMost, float(Moved)));
							Result->Stages.Add(TPair<FString, TArray<FVector3f>>(FString(TEXT("overleft")), MoveTemp(LiftLeft)));
						}
						if (LodIndex == 0)
						{
							Result->Lifted = Moved;
							Result->LiftedMostCm = Most;
						}
					}
					Result->OverMs = (FPlatformTime::Seconds() - OverStart) * 1000.0;
				}
				for (int32 LodIndex = 0; EvenFitCm > 0.f && LodIndex < Result->Positions.Num() && Rest->IsValidIndex(LodIndex); ++LodIndex)
				{
					MwhOutfitFit::EvenMove((*Rest)[LodIndex].Positions, EvenFitCm, Result->Positions[LodIndex]);
				}
				if (bUntwist && Topology.IsValid())
				{
					for (int32 LodIndex = 0; LodIndex < Result->Positions.Num() && Topology->Lods.IsValidIndex(LodIndex) && Rest->IsValidIndex(LodIndex); ++LodIndex)
					{
						const TArray<int32>& Corners = Topology->Lods[LodIndex].Triangles;
						int32 Left = 0;
						const int32 Found = MwhOutfitFit::Untwist(MakeArrayView(reinterpret_cast<const uint32*>(Corners.GetData()), Corners.Num()), (*Rest)[LodIndex].Positions, Result->Positions[LodIndex], &Left);
						if (LodIndex == 0)
						{
							Result->Turned = Found;
							Result->TurnedLeft = Left;
						}
					}
				}
				Result->OwnLod0 = Result->Positions.IsEmpty() ? TArray<FVector3f>() : Result->Positions[0];
				if (Outer.IsValid())
				{
					// (inside the garments worn over it: a waistband under a top's hem; what is well under them is not drawn at all)
					Result->OuterVertices = Outer->Num();
					Result->CutFor = OuterMeshes;
					Result->HiddenSides.SetNum(Result->Positions.Num());
					for (int32 LodIndex = 0; LodIndex < Result->Positions.Num(); ++LodIndex)
					{
						if (CoverCm > 0.f && Topology.IsValid() && Topology->Lods.IsValidIndex(LodIndex))
						{
							TArray<uint8> Deep;
							const TArray<int32>& Triangles = Topology->Lods[LodIndex].Triangles;
							MwhOutfitFit::CoveredDeep(*Body, *OuterStill, Result->Positions[LodIndex], CoverCm, Deep, bCoverFromHem ? TConstArrayView<int32>(Triangles) : TConstArrayView<int32>());
							TArray<uint8>& Sides = Result->HiddenSides[LodIndex];
							Sides.Init(0, Triangles.Num() / 3);
							for (int32 T = 0; T < Sides.Num(); ++T)
							{
								const int32 A = Triangles[T * 3], B = Triangles[T * 3 + 1], C = Triangles[T * 3 + 2];
								if (Deep.IsValidIndex(A) && Deep.IsValidIndex(B) && Deep.IsValidIndex(C) && Deep[A] && Deep[B] && Deep[C])
								{
									Sides[T] |= HiddenWhileArmsAreDown;
									Result->CoveredTriangles += LodIndex == 0 ? 1 : 0;
								}
							}
						}
						if (Shell.IsValid() && Topology.IsValid() && Topology->Lods.IsValidIndex(LodIndex))
						{
							// (under a coat in every pose: a raised arm drew a T-shirt's sleeve through the coat's; under a cape while the arms hang)
							TArray<uint8> Deep;
							constexpr float NearCm = 12.f;
							MwhOutfitFit::UnderShell(*Shell, *ShellDepth, Result->Positions[LodIndex], NearCm, CoatCoverMm, Deep);
							if (!ForearmBones.IsEmpty() && Own.IsValid() && Own->IsValidIndex(LodIndex) && (*Own)[LodIndex].Num() == Deep.Num())
							{
								for (int32 V = 0; V < Deep.Num(); ++V)
								{
									float Forearm = 0.f;
									for (const TPair<int32, float>& B : (*Own)[LodIndex][V])
									{
										Forearm += ForearmBones.IsValidIndex(B.Key) && ForearmBones[B.Key] ? B.Value : 0.f;
									}
									Deep[V] = Deep[V] || Forearm > 0.4f ? 1 : 0;
								}
							}
							const TArray<int32>& Triangles = Topology->Lods[LodIndex].Triangles;
							TArray<uint8>& Sides = Result->HiddenSides[LodIndex];
							if (Sides.Num() != Triangles.Num() / 3)
							{
								Sides.Init(0, Triangles.Num() / 3);
							}
							for (int32 T = 0; T < Sides.Num(); ++T)
							{
								const int32 A = Triangles[T * 3], B = Triangles[T * 3 + 1], C = Triangles[T * 3 + 2];
								if (Deep.IsValidIndex(A) && Deep.IsValidIndex(B) && Deep.IsValidIndex(C) && Deep[A] && Deep[B] && Deep[C])
								{
									Sides[T] |= UnderShellIs;
									Result->UnderCoatTriangles += LodIndex == 0 ? 1 : 0;
								}
							}
						}
						if (CoatPoints.IsValid())
						{
							MwhOutfitFit::TuckUnderHanging(*CoatPoints, *CoatNormals, CoatGapCm, Result->Positions[LodIndex], LodIndex == 0 ? &Result->UnderCoatMostCm : nullptr);
						}
						float Most = 0.f;
						const int32 Moved = MwhOutfitFit::TuckUnder(*Body, *Outer, TuckMarginCm, TuckFloorCm, TuckSlope, Result->Positions[LodIndex], &Most, TuckReachCm);
						if (LodIndex == 0)
						{
							Result->Tucked = Moved;
							Result->TuckedMostCm = Most;
						}
						if (PressUnder.PressCm > 0.f)
						{
							const int32 Pressed = MwhOutfitFit::PressUnder(*Body, *Outer, PressUnder, Result->Positions[LodIndex], LodIndex == 0 ? &Result->PressedMostCm : nullptr);
							Result->Pressed = LodIndex == 0 ? Pressed : Result->Pressed;
						}
						if (LodIndex == 0 && bTuckCloth && Result->OwnLod0.Num() == Result->Positions[0].Num())
						{
							// (for the cloth's particles, as LiftMove)
							TuckMove.At = Result->OwnLod0;
							TuckMove.Move.SetNumUninitialized(TuckMove.At.Num());
							for (int32 V = 0; V < TuckMove.At.Num(); ++V)
							{
								TuckMove.Move[V] = Result->Positions[0][V] - TuckMove.At[V];
							}
						}
					}
				}
			}
			// (the pieces that hang, the Hoodie's drawstrings: out of their eyelets and down the cloth; before the normals and the weights are made from the shape. Per LOD the
			// shape before it, and per piece that LOD's vertices)
			TArray<MwhOutfitFit::FHungPiece> HungPieces;
			TArray<TArray<FVector3f>> PreHang;
			TArray<TArray<TArray<int32>>> HungByPiece;
			TArray<TArray<MwhOutfitFit::FWeights>> UnderWeights;
			if (!HangRects.IsEmpty() && Topology.IsValid())
			{
				PreHang.SetNum(Result->Positions.Num());
				HungByPiece.SetNum(Result->Positions.Num());
				for (int32 Lod = 0; Lod < Result->Positions.Num() && Lod < Topology->Lods.Num() && (Lod == 0 || !HungPieces.IsEmpty()); ++Lod)
				{
					PreHang[Lod] = Result->Positions[Lod];
					const int32 Hung = MwhOutfitFit::HangUvIslands(Topology->Lods[Lod], HangRects, HangClearanceCm, HungPieces, Result->Positions[Lod], HungByPiece[Lod]);
					Result->HungVertices += Lod == 0 ? Hung : 0;
				}
				UnderWeights.SetNum(HungPieces.Num());
			}
			// (a string skins as the cloth it lies on, all round: weights of its own from the body under it moved it into the cloth where a large bust carries that)
			// (one that is a rope of its own: as the cloth at its eyelet, all of it, so that what the renderer adds of the skinned garment is one motion: MwhGarmentStrings.h)
			const bool bRopes = CVarClothStrings.GetValueOnAnyThread() != 0 && bHangCloth && !bDrapes && Cloth.IsValid() && Cloth->CookedMaps.IsValid() && !Cloth->CookedMaps->IsEmpty();
			auto HungWeights = [&](int32 Piece, float Reach) -> MwhOutfitFit::FWeights
			{
				Reach = bRopes ? 0.f : Reach;
				const TArray<MwhOutfitFit::FWeights>& Under = UnderWeights[Piece];
				const float At = FMath::Clamp(Reach / MwhOutfitFit::FHungPiece::UnderStep, 0.f, float(FMath::Max(Under.Num() - 1, 0)));
				const int32 Step = FMath::Min(int32(At), FMath::Max(Under.Num() - 2, 0));
				return Under.IsEmpty() ? MwhOutfitFit::FWeights() : Under.Num() == 1 ? Under[0] : MwhOutfitFit::MixWeights(Under[Step], Under[Step + 1], At - Step, TransferInfluences);
			};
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
					// (the layers of the cloth skin together: by their stacks' tops, mwh.Outfit.Stack bit 1, or as before by the vertex over each)
					TArray<int32> StackTop;
					auto LockLayers = [&StackTop, &Weights, &Topology, &Body, &Result, Lod, StackBits, bLockAcross, bKeepStages]()
					{
						if ((StackBits & 1) == 0 || !Body.IsValid())
						{
							return MwhOutfitFit::LockLayerWeights(Topology->Lods[Lod], Weights, bLockAcross);
						}
						if (StackTop.IsEmpty())
						{
							MwhOutfitFit::StackTops(Topology->Lods[Lod], *Body, Result->Positions[Lod], StackTop);
							if (Lod == 0 && bKeepStages)
							{
								// (for mwh.outfitdump: <name>_st_stack.bin, per vertex its top's index, the vertex under it and the vertex over it as the cooked shape pairs them)
								TArray<FVector3f> Named;
								Named.Reserve(StackTop.Num());
								for (int32 V = 0; V < StackTop.Num(); ++V)
								{
									Named.Add(FVector3f(float(StackTop[V]), float(Topology->Lods[Lod].LayerPartner[V]), float(Topology->Lods[Lod].LayerOuter[V])));
								}
								Result->Stages.Add(TPair<FString, TArray<FVector3f>>(FString(TEXT("stack")), MoveTemp(Named)));
							}
						}
						return MwhOutfitFit::LockStackWeights(StackTop, Weights);
					};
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
					if (bDrapes && Own.IsValid() && Own->IsValidIndex(Lod) && Data->OwnShare.IsValidIndex(Lod))
					{
						// (a garment that hangs: its own weights below its fitted part)
						TakeOwnWeights((*Own)[Lod], Data->OwnShare[Lod].Values, Weights);
					}
					else if (Own.IsValid() && Own->IsValidIndex(Lod) && !(*Own)[Lod].IsEmpty())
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
					if (bLegacy && bTopology && ChestBridgeCm > 0.f)
					{
						// (the cloth between the breasts goes with both)
						const int32 Bridged = MwhOutfitFit::BridgeWeights(Topology->Lods[Lod], Result->Positions[Lod], ChestBones[0], ChestBones[1], ChestBridgeCm, Weights);
						Result->Bridged += Lod == 0 ? Bridged : 0;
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
						const int32 Locked = LockLayers();
						Result->LockedLayers += Lod == 0 ? Locked : 0;
					}
					if (bOwnLast && Own.IsValid() && Own->IsValidIndex(Lod) && Data->OwnShare.IsValidIndex(Lod))
					{
						TakeOwnWeights((*Own)[Lod], Data->OwnShare[Lod].Values, Weights);
					}
					if (EvenRounds > 0 && bTopology)
					{
						const double EvenStart = FPlatformTime::Seconds();
						const int32 Evened = MwhOutfitFit::EvenWeights(Topology->Lods[Lod], Result->Positions[Lod], 0.15f, EvenRounds, Weights);
						if (Evened > 0 && bLegacy && !bOwnLast)
						{
							// (the layers of the cloth together again)
							LockLayers();
						}
						if (Lod == 0)
						{
							UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_EVEN vertices=%d of=%d ms=%.1f", Evened, Weights.Num(), (FPlatformTime::Seconds() - EvenStart) * 1000.0);
						}
					}
					TArray<float> Ends;
					if (EndRounds > 0 && bTopology && MwhOutfitFit::ShareOfLimbEnds(Result->Positions[Lod], Weights, LimbOf, 6.f, 4.f, Ends))
					{
						const double EndStart = FPlatformTime::Seconds();
						const int32 Evened = MwhOutfitFit::EvenWeights(Topology->Lods[Lod], Result->Positions[Lod], 1.f, EndRounds, Weights, Ends);
						if (Evened > 0 && bLegacy)
						{
							LockLayers();
						}
						if (Lod == 0)
						{
							UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_ENDS vertices=%d of=%d rounds=%d ms=%.1f", Evened, Weights.Num(), EndRounds, (FPlatformTime::Seconds() - EndStart) * 1000.0);
						}
					}
					if (SeamRounds > 0 && bTopology && Data->OwnShare.IsValidIndex(Lod))
					{
						constexpr float SeamReachCm = 5.f;
						const double SeamStart = FPlatformTime::Seconds();
						TArray<float> Beside;
						MwhOutfitFit::ShareBesideSeam(Topology->Lods[Lod], Result->Positions[Lod], Data->OwnShare[Lod].Values, SeamReachCm, Beside);
						// (on their own side of it: with the yoke's edge evened too, that sank into the raised shoulder and skin showed beside the seam)
						for (int32 V = 0; V < Beside.Num(); ++V)
						{
							Beside[V] = Data->OwnShare[Lod].Values.IsValidIndex(V) && Data->OwnShare[Lod].Values[V] > 0 ? Beside[V] : 0.f;
						}
						const int32 Even = MwhOutfitFit::EvenWeights(Topology->Lods[Lod], Result->Positions[Lod], 1.f, SeamRounds, Weights, Beside);
						if (Lod == 0)
						{
							UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_SEAM vertices=%d of=%d rounds=%d ms=%.1f", Even, Weights.Num(), SeamRounds, (FPlatformTime::Seconds() - SeamStart) * 1000.0);
						}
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
						// (mwh.Outfit.HideUv takes the Hoodie's strings away while an arm is up, for as cloth they stood above the collar then: ropes of their own hang)
						TArray<TPair<FVector4f, uint8>> Hide = HideRects;
						Hide.RemoveAll([&](const TPair<FVector4f, uint8>& One) { return bRopes && HangRects.Contains(One.Key); });
						const int32 Hidden = MwhOutfitFit::MarkUvIslands(TopologyLod, Hide, Sides);
						Result->HideRectCount = HideRects.Num();
						Result->bHideUv |= Lod == 0 && TopologyLod.UV0.Num() == TopologyLod.NumVertices;
						Result->HiddenTriangles += Lod == 0 ? Hidden : 0;
					}
					if (Inner.IsValid())
					{
						// (the last step: where it lies on the garment under it, it moves as that one does)
						// (never a sleeve: a heavy body's arm hangs within FollowFadeCm of the waist, and the jumper's sleeve took the skirt's waistband's weights at the elbow
						// and tore with the arm up)
						const TArray<float> Most = StretchBound.IsValid() ? FollowsUnder(*StretchBound, Weights, Result->Positions[Lod]) : TArray<float>();
						const int32 Followed = Follow > 0 ? MwhOutfitFit::FollowInner(*Body, *Inner, *InnerWeights, Result->Positions[Lod], FollowNearCm, FollowFarCm, FollowFadeCm, TransferInfluences, Weights, Most) : 0;
						Result->Followed += Lod == 0 ? Followed : 0;
						if (Follow > 1 && Followed > 0 && bLegacy && !bDrapes && bTopology)
						{
							// (each vertex followed by its own share, the two sheets of a hoodie's cloth by different ones: the inner one came out through the outer in the waist's crease.
							// As smooth again as the cloth's stretch allows, and the layers together again, as before the step)
							if (StretchBound.IsValid())
							{
								MwhOutfitFit::BoundWeightGradient(Topology->Lods[Lod], Result->Positions[Lod], *StretchBound, Weights);
							}
							LockLayers();
						}
					}
					if (SleeveGrowth > 1.f && bTopology)
					{
						// (a coat's armholes: smooth again after its trunk followed the garment under it, and the layers of the cloth together again)
						const double SleevesStart = FPlatformTime::Seconds();
						MwhOutfitFit::FStretchBound Sleeves = *StretchBound;
						Sleeves.MaxGrowth = SleeveGrowth;
						Sleeves.MaxPasses = SleevePasses;
						const MwhOutfitFit::FStretchBoundStats Bounded = MwhOutfitFit::BoundWeightGradient(Topology->Lods[Lod], Result->Positions[Lod], Sleeves, Weights);
						const int32 Locked = LockLayers();
						UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_SLEEVES lod=%d growth=%.2f violating=%d left=%d relaxed=%d passes=%d locked=%d ms=%.1f", Lod, SleeveGrowth, Bounded.ViolatingEdges,
							Bounded.LeftViolating, Bounded.Relaxed, Bounded.Passes, Locked, (FPlatformTime::Seconds() - SleevesStart) * 1000.0);
					}
					if (CollarRide > 0.f && Body.IsValid())
					{
						const double RideStart = FPlatformTime::Seconds();
						const int32 OnNeck = MwhOutfitFit::RideOnNeck(*Body, NeckBones, Result->Positions[Lod], CollarRide, 1.2f, 3.f, TransferInfluences, Weights);
						if (OnNeck > 0 && bLegacy && !bDrapes && bTopology)
						{
							// (each layer took its own share, by its own distance from the skin: the layers of the cloth together again, as after FollowInner)
							LockLayers();
						}
						if (Lod == 0)
						{
							UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_COLLAR vertices=%d ms=%.1f", OnNeck, (FPlatformTime::Seconds() - RideStart) * 1000.0);
						}
					}
					if (BoundLocked > 0 && (BoundLocked > 1 || !bDrapes) && !bOwnLast && StretchBound.IsValid() && bLegacy && bTopology)
					{
						// (cycle 8, mwh.Outfit.BoundLocked: every lock above came after its bound and gave a stack's lower layers weights their own neighbours in the cloth do not
						// have. The bound once more with each stack as one point)
						const double BoundStart = FPlatformTime::Seconds();
						const MwhOutfitFit::FTopology::FLod& TopologyLod = Topology->Lods[Lod];
						TArray<int32> Tied = StackTop;
						if (Tied.IsEmpty())
						{
							const TArray<int32>& Over = bLockAcross ? TopologyLod.LockOuter : TopologyLod.LayerOuter;
							Tied.SetNumUninitialized(Over.Num());
							for (int32 V = 0; V < Over.Num(); ++V)
							{
								Tied[V] = Over[V] != INDEX_NONE ? Over[V] : V;
							}
						}
						if (Tied.Num() == Weights.Num())
						{
							const MwhOutfitFit::FStretchBoundStats Tight = MwhOutfitFit::BoundWeightGradient(TopologyLod, Result->Positions[Lod], *StretchBound, Weights, Tied);
							const int32 Relocked = Tight.Relaxed > 0 ? LockLayers() : 0;
							if (Lod == 0)
							{
								UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_BOUND_LOCKED violating=%d left=%d relaxed=%d passes=%d locked=%d of=%d ms=%.1f", Tight.ViolatingEdges, Tight.LeftViolating,
									Tight.Relaxed, Tight.Passes, Relocked, Weights.Num(), (FPlatformTime::Seconds() - BoundStart) * 1000.0);
							}
						}
					}
					if (EndRoundsAgain > 0 && bLegacy && bTopology && Ends.Num() == Weights.Num())
					{
						// (after the last step that locks the layers together, which undoes it: the garment under it, the collar and the bound each do that once more)
						MwhOutfitFit::EvenWeights(Topology->Lods[Lod], Result->Positions[Lod], 1.f, EndRoundsAgain, Weights, Ends);
					}
					for (int32 Piece = 0; HungByPiece.IsValidIndex(Lod) && Piece < HungByPiece[Lod].Num(); ++Piece)
					{
						const MwhOutfitFit::FHungPiece& Hung = HungPieces[Piece];
						if (Lod == 0)
						{
							for (const MwhOutfitFit::FHungPiece::FUnder& Under : Hung.Under)
							{
								const FVector3f& B = Under.Bary;
								UnderWeights[Piece].Add(MwhOutfitFit::MixWeights(MwhOutfitFit::MixWeights(Weights[Under.Corners[0]], Weights[Under.Corners[1]], B.Y / FMath::Max(B.X + B.Y, 1e-4f), TransferInfluences),
									Weights[Under.Corners[2]], B.Z, TransferInfluences));
							}
						}
						for (const int32 V : HungByPiece[Lod][Piece])
						{
							const MwhOutfitFit::FWeights Mine = HungWeights(Piece, Hung.Along(PreHang[Lod][V]));
							Weights[V] = Mine.IsEmpty() ? Weights[V] : Mine;
						}
					}
					if (bTopology && bRideWeights)
					{
						const int32 Ridden = MwhOutfitFit::RideWeights(Topology->Lods[Lod], Result->Positions[Lod], TransferInfluences, Weights);
						if (Lod == 0)
						{
							UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_RIDE_WEIGHTS vertices=%d (skin as the cloth under them)", Ridden);
						}
					}
					if (bTopology && StiffCm > 0.f && Rest->IsValidIndex(Lod))
					{
						// (a button, an eyelet in one piece, as the cloth it sits on: found on the cooked shape, where nothing has come apart yet)
						const double StiffStart = FPlatformTime::Seconds();
						Result->StiffParts.SetNum(Result->Positions.Num());
						MwhOutfitFit::StiffPartsOf(Topology->Lods[Lod], (*Rest)[Lod].Positions, StiffCm, Result->StiffParts[Lod]);
						const int32 Stiff = MwhOutfitFit::StiffWeights(Result->StiffParts[Lod], Weights);
						if (Lod == 0)
						{
							UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_STIFF parts=%d vertices=%d ms=%.1f", Result->StiffParts[Lod].Num(), Stiff, (FPlatformTime::Seconds() - StiffStart) * 1000.0);
						}
					}
					if (bTopology && bWeldSeams)
					{
						// (the two sides of a seam move as one: after every step that makes weights)
						const int32 Welded = MwhOutfitFit::WeldPlaces(Topology->Lods[Lod], TransferInfluences, Weights);
						Result->Welded += Lod == 0 ? Welded : 0;
					}
					if (Lod == 0)
					{
						Result->OwnWeights = Weights;
					}
					MwhOutfitFit::Quantize(Weights, Result->Weights[Lod]);
				}
			}
			Result->bWeldSeams = bWeldSeams;
			Result->bRideWeights = bRideWeights;
			for (int32 Lod = 0; bWeldSeams && Topology.IsValid() && Lod < Result->Positions.Num() && Lod < Topology->Lods.Num(); ++Lod)
			{
				// (the two sides of a seam lie in one place: after every step that moves vertices, and after the weights: made from the welded places they came out
				// different round a seam that had stood open, up to 8 cm away in a pose)
				MwhOutfitFit::WeldPlaces(Topology->Lods[Lod], (*Rest)[Lod].Positions, Result->Positions[Lod]);
			}
			if (!EaseRects.IsEmpty() && Topology.IsValid())
			{
				// (a ledge of 1.1 cm: within 3.5 cm its edge went and the ledge stayed; 60 rounds take a centimetre of the room under the cloth)
				constexpr float EaseFromDegrees = 35.f, EaseReachCm = 6.f;
				constexpr int32 EaseRounds = 30;
				for (int32 Lod = 0; Lod < Result->Positions.Num() && Lod < Topology->Lods.Num(); ++Lod)
				{
					const double EaseStart = FPlatformTime::Seconds();
					const int32 Eased = MwhOutfitFit::EaseCreases(Topology->Lods[Lod], EaseRects, EaseFromDegrees, EaseReachCm, EaseRounds, Result->Positions[Lod]);
					if (Lod == 0)
					{
						UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_EASED vertices=%d ms=%.1f", Eased, (FPlatformTime::Seconds() - EaseStart) * 1000.0);
					}
				}
			}
			// (mwh.Outfit.TuckSewnMm: the edge that was sewn to a piece that is not drawn goes on under what lay over that piece. After the seams' two sides
			// were put to one place and after the creases were eased: each of the two took it back to the seam)
			if (TuckSewnCm > 0.f && Topology.IsValid())
			{
				TArray<FVector4f> Gone;
				for (const TPair<FVector4f, uint8>& One : HideRects)
				{
					// (not what is hidden only while an arm is up: a string)
					if (!HangRects.Contains(One.Key))
					{
						Gone.Add(One.Key);
					}
				}
				for (int32 Lod = 0; !Gone.IsEmpty() && Lod < Result->Positions.Num() && Lod < Topology->Lods.Num(); ++Lod)
				{
					const int32 Tucked = MwhOutfitFit::TuckSewnEdge(Topology->Lods[Lod], Gone, TuckSewnCm, Result->Positions[Lod]);
					if (Lod == 0)
					{
						UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_TUCKSEWN cm=%.2f vertices=%d", TuckSewnCm, Tucked);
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
			TBitArray<> Swung(false, HungPieces.Num());
			if (Cloth.IsValid())
			{
				// the cloth's simulation meshes moved by the same RBF, each particle skinned with the body's weights where it lies
				Result->Cloth = Cloth;
				if (bOwnTriangles && Cloth->CookedMaps.IsValid() && !Cloth->CookedMaps->IsEmpty() && Data->ClothTriangles.Num() == (*Rest)[0].Positions.Num())
				{
					Cloth->CookedMaps = OnOwnTriangles(*Cloth, Data->ClothTriangles, (*Rest)[0]);
				}
				const int32 NumRest = (*Rest)[0].Positions.Num();
				Result->RideListed = Data->ClothRide.Num() / (UMwhOutfitSizeData::ClothRides * 3);
				Result->RideVertices = NumRest;
				if (bRefitMapping && Cloth->CookedMaps.IsValid() && !Cloth->CookedMaps->IsEmpty() && !Data->ClothRide.IsEmpty() && Data->ClothRide.Num() == NumRest * UMwhOutfitSizeData::ClothRides * 3
					&& Data->ClothRideWeight.Num() == NumRest * UMwhOutfitSizeData::ClothRides)
				{
					Cloth->CookedMaps = OnSeveralTriangles(*Cloth, Data->ClothRide, Data->ClothRideWeight, (*Rest)[0], Result->RideNamed, Result->Ride);
				}
				// (one triangle a vertex: mwh.Cloth.SmoothMapping 0)
				Result->bRideWanted = bSmoothMapping;
				Result->Ride = bSmoothMapping ? Result->Ride : 0;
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
						const double PushStart = FPlatformTime::Seconds();
						if (bSmoothFit)
						{
							MwhOutfitFit::MoveWith(PushMove, Item.Positions);
						}
						else
						{
							const TArray<FVector3f> Before = Item.Positions;
							MwhOutfitFit::PushOutOfBody(*Body, ClearanceCm, ClearanceDepthCm, Item.Positions, MobileBones.Get(), MobileExtraCm, nullptr, Mixed.Get());
							MwhOutfitFit::SmoothPush(Before, Item.Positions, PushSlope);
						}
						Result->PushMs += (FPlatformTime::Seconds() - PushStart) * 1000.0;
						// (and as the cloth over them moved where it was laid on the body)
						MwhOutfitFit::MoveWith(LieMove, Item.Positions);
					}
					if (!LiftMove.At.IsEmpty())
					{
						MwhOutfitFit::MoveWith(LiftMove, Item.Positions);
					}
					else if (Body.IsValid() && Inner.IsValid())
					{
						MwhOutfitFit::LiftOver(*Body, *Inner, LiftCm, LiftMostCm, Item.Positions, nullptr, SmoothLift.OverSpreadCm, SmoothLift.OverMeanCm, LiftTogetherCm, {}, InnerNormals);
					}
					if (bUntwist && Item.Indices.IsValid())
					{
						MwhOutfitFit::Untwist(*Item.Indices, *Item.Rest, Item.Positions);
					}
					if (!TuckMove.At.IsEmpty())
					{
						MwhOutfitFit::MoveWith(TuckMove, Item.Positions);
					}
					else if (Body.IsValid() && Outer.IsValid())
					{
						if (CoatPoints.IsValid())
						{
							MwhOutfitFit::TuckUnderHanging(*CoatPoints, *CoatNormals, CoatGapCm, Item.Positions);
						}
						MwhOutfitFit::TuckUnder(*Body, *Outer, TuckMarginCm, TuckFloorCm, TuckSlope, Item.Positions, nullptr, TuckReachCm);
						MwhOutfitFit::PressUnder(*Body, *Outer, PressUnder, Item.Positions);
					}
					if (Item.Pleats.IsValid())
					{
						// (pleats: the knife edges as fitted, the folds between them by their rule. The render vertices keep the places on their panels they were cut with: the
						// push off the skin moves a pleat's three layers as one, each its own way)
						TSharedRef<MwhOutfitFit::FPleats> Fitted = MakeShared<MwhOutfitFit::FPleats>(*Item.Pleats);
						MwhOutfitFit::MeasurePleats(*Fitted, Item.Positions);
						MwhOutfitFit::FoldPleats(*Fitted, Item.Positions);
						if (OuterAll.IsValid())
						{
							MwhOutfitFit::MeasurePleatRoom(*Fitted, Item.Positions, *OuterAll);
						}
						Item.Pleats = Fitted;
					}
					else if (bRefitMapping && Cloth->CookedMaps.IsValid() && !Cloth->CookedMaps->IsEmpty() && Item.Indices.IsValid())
					{
						// (the simulation mesh where the garment is drawn: LOD 0's vertices as fitted, the hanging pieces' apart)
						const FMwhOutfitClothFit::FCookedMap& Cooked0 = (*Cloth->CookedMaps)[0];
						TBitArray<> Hangs(false, Result->Positions[0].Num());
						for (int32 Piece = 0; HungByPiece.IsValidIndex(0) && Piece < HungByPiece[0].Num(); ++Piece)
						{
							for (const int32 V : HungByPiece[0][Piece])
							{
								Hangs[V] = true;
							}
						}
						TArray<FMeshToMeshVertData> Entries;
						TArray<FVector3f> At;
						for (int32 Index = 0; Index < Cooked0.Vertices.Num(); ++Index)
						{
							const int32 V = Cooked0.Vertices[Index];
							// (each vertex once: on its own triangle, the first)
							if (Cooked0.Assets[Index] == Item.MeshAsset && Hangs.IsValidIndex(V) && !Hangs[V] && Cooked0.Entries[Index].Padding <= 1)
							{
								Entries.Add(Cooked0.Entries[Index]);
								At.Add(Result->Positions[0][V]);
							}
						}
						MwhOutfitFit::SettleParticles(*Item.Indices, Entries, At, Item.Positions, Item.NormalsFrom(*Item.Indices));
					}
					if (bHangCloth && !HungPieces.IsEmpty() && Item.Indices.IsValid())
					{
						// the cloth's particles of the pieces that hang (the Hoodie's drawstrings are in its simulation mesh too): laid out as a ribbon down each string, which
						// swings, more the further down (HangReach); the string's render vertices follow the ribbon, each LOD's (the cooked mapping named an uneven crumple of
						// 13 particles, and the collar's for a part of a string's end: the torn strings of cycle 7)
						MwhOutfitFit::HangParticles(PreHang[0], HungPieces, HungByPiece[0], *Item.Indices, Item.Positions, Item.Ribbons, Item.HungIndices, Item.Hung, Item.HangReach);
						Item.HangRoom = 0.5f * HangClearanceCm;
						if (!Item.Hung.IsEmpty())
						{
							constexpr float ClothUnderStringCm = 2.5f;
							Item.UnderString.Init(0, Item.Positions.Num());
							for (int32 Particle = 0; Particle < Item.Positions.Num(); ++Particle)
							{
								for (const MwhOutfitFit::FHungPiece& Piece : HungPieces)
								{
									Item.UnderString[Particle] |= Piece.DistanceTo(Item.Positions[Particle]) < ClothUnderStringCm ? 1 : 0;
								}
							}
						}
						Result->MappedVertices.SetNum(Result->Positions.Num());
						Result->Mapping.SetNum(Result->Positions.Num());
						for (const MwhOutfitFit::FRibbon& Ribbon : Item.Ribbons)
						{
							Swung[Ribbon.Piece] = true;
							for (int32 Lod = 0; !bRopes && Lod < HungByPiece.Num(); ++Lod)
							{
								if (!HungByPiece[Lod].IsValidIndex(Ribbon.Piece) || HungByPiece[Lod][Ribbon.Piece].IsEmpty())
								{
									continue;
								}
								const TArray<int32>& Vertices = HungByPiece[Lod][Ribbon.Piece];
								const bool bHigh = (*Rest)[Lod].bHighPrecisionTangents;
								TArray<FVector3f> Normals, Tangents;
								for (const int32 V : Vertices)
								{
									Normals.Add(MwhMesh::CookedNormal(Result->Tangents[Lod].GetData(), bHigh, V));
									Tangents.Add(MwhMesh::CookedTangent(Result->Tangents[Lod].GetData(), bHigh, V));
								}
								TArray<FMeshToMeshVertData> Mapping;
								MwhOutfitFit::MapToRibbon(HungPieces[Ribbon.Piece], Ribbon, Item.HungIndices, Item.Positions, Vertices, PreHang[Lod], Result->Positions[Lod], Normals, Tangents, /*bBends*/ Lod == 0, Mapping);
								Result->MappedVertices[Lod].Append(Vertices);
								Result->Mapping[Lod].Append(Mapping);
							}
						}
					}
					if (Body.IsValid())
					{
						MwhOutfitFit::RoomUnder(*Body, Inner.IsValid() ? MakeArrayView(*Inner) : TConstArrayView<FVector3f>(), Item.Positions, Item.Room, RoomSideCm, InnerNormals);
					}
					if (Body.IsValid() && Item.bOwnWeightsOnly && Item.Own.IsValid() && Item.Own->Num() == Item.Positions.Num())
					{
						// (its maker's weights, as its render vertices have them)
						Item.Weights = *Item.Own;
					}
					else if (Body.IsValid() && !Item.bOwnWeightsOnly)
					{
						MwhOutfitFit::TransferWeights(*Body, Item.Positions, TransferInfluences, Item.Weights);
						if (bDrapes && Item.Own.IsValid())
						{
							TakeOwnWeights(*Item.Own, Data->ParticleOwnShare, Item.Weights);
							WeightsOfVertices((*Rest)[0].Positions, Result->OwnWeights, *Item.Rest, Item.Weights);
						}
						else if (Own.IsValid() && Item.Own.IsValid() && Item.Own->Num() == Item.Positions.Num())
						{
							// (as the render vertices: the cloth's own weights where it hangs away from the body)
							MwhOutfitFit::BlendWeights(*Body, Item.Positions, OutfitTuning::HybridNearMm * 0.1f, OutfitTuning::HybridFarMm * 0.1f, *Item.Own, Item.Weights);
						}
					}
					if (bLegacy && !bDrapes && ChestBridgeCm > 0.f && Item.Indices.IsValid() && Item.Weights.Num() == Item.Positions.Num())
					{
						MwhOutfitFit::FTopology::FLod Simulation;
						MwhOutfitFit::SimulationTopology(*Item.Indices, Item.Positions.Num(), Simulation);
						MwhOutfitFit::BridgeWeights(Simulation, Item.Positions, ChestBones[0], ChestBones[1], ChestBridgeCm, Item.Weights);
					}
					if (Follow > 0 && Body.IsValid() && Inner.IsValid() && Item.Weights.Num() == Item.Positions.Num() && !(SleeveGrowth > 1.f && Item.Own.IsValid()))
					{
						// (not a coat's: they have the weights of its vertices, which follow already)
						const TArray<float> Most = StretchBound.IsValid() ? FollowsUnder(*StretchBound, Item.Weights, Item.Positions) : TArray<float>();
						MwhOutfitFit::FollowInner(*Body, *Inner, *InnerWeights, Item.Positions, FollowNearCm, FollowFarCm, FollowFadeCm, TransferInfluences, Item.Weights, Most);
					}
					for (const MwhOutfitFit::FRibbon& Ribbon : Item.Ribbons)
					{
						// (a string's particles skin as its render vertices do)
						for (int32 Level = 0; Level < Ribbon.Levels.Num() && Item.Weights.Num() == Item.Positions.Num(); ++Level)
						{
							const MwhOutfitFit::FWeights Mine = HungWeights(Ribbon.Piece, Ribbon.Levels[Level]);
							if (!Mine.IsEmpty())
							{
								Item.Weights[Ribbon.Left[Level]] = Mine;
								Item.Weights[Ribbon.Right[Level]] = Mine;
								if (Level == 0 && Ribbon.Odd != INDEX_NONE)
								{
									Item.Weights[Ribbon.Odd] = Mine;
								}
							}
						}
					}
				}
			}
			if (Cloth.IsValid() && Cloth->CookedMaps.IsValid())
			{
				// where each vertex of the cloth lies on the simulation mesh, as both are fitted now (the cooked mapping has it as both were cut)
				const TArray<FMwhOutfitClothFit::FCookedMap>& Cooked = *Cloth->CookedMaps;
				Result->MappedVertices.SetNum(Result->Positions.Num());
				Result->Mapping.SetNum(Result->Positions.Num());
				// (which triangles of each simulation mesh are its outer sheet: the inner sheet is drawn from them too)
				TArray<TArray<uint8>> Sheets;
				Sheets.SetNum(Cloth->Assets.Num());
				for (int32 AssetIndex = 0; bRefitMapping && SmoothLift.bOneSheet && Body.IsValid() && AssetIndex < Sheets.Num(); ++AssetIndex)
				{
					if (Cloth->Assets[AssetIndex].Indices.IsValid())
					{
						MwhOutfitFit::OuterSheet(*Body, *Cloth->Assets[AssetIndex].Indices, Cloth->Assets[AssetIndex].Positions, Sheets[AssetIndex]);
						// (left with the cloth: the vertices that mwh.Cloth.Loose frees are placed further down, MwhClothLoose::DrawFreedVertices)
						Cloth->Assets[AssetIndex].OuterSheet = Sheets[AssetIndex];
					}
				}
				for (int32 Lod = 0; Lod < Result->Positions.Num() && Lod < Cooked.Num(); ++Lod)
				{
					TBitArray<> Hangs(false, Result->Positions[Lod].Num());
					for (int32 Piece = 0; HungByPiece.IsValidIndex(Lod) && Piece < HungByPiece[Lod].Num(); ++Piece)
					{
						for (const int32 V : HungByPiece[Lod][Piece])
						{
							Hangs[V] = true;
						}
					}
					const bool bHigh = (*Rest)[Lod].bHighPrecisionTangents;
					for (int32 AssetIndex = 0; AssetIndex < Cloth->Assets.Num(); ++AssetIndex)
					{
						const FMwhOutfitClothFit::FAsset& Item = Cloth->Assets[AssetIndex];
						TArray<int32> Vertices;
						TArray<FMeshToMeshVertData> Entries, Mapping;
						TArray<FVector3f> At, Normals, Tangents;
						for (int32 Index = 0; Index < Cooked[Lod].Vertices.Num(); ++Index)
						{
							const int32 V = Cooked[Lod].Vertices[Index];
							const FMeshToMeshVertData& Entry = Cooked[Lod].Entries[Index];
							const bool bMine = Cooked[Lod].Assets[Index] == Item.MeshAsset && Hangs.IsValidIndex(V) && !Hangs[V];
							if (bMine && Entry.Padding != 0 && (Entry.SourceMeshVertIndices[3] == 0xFFFF || (Entry.Padding > 1 && Entry.Weight <= 0.f)))
							{
								// (one of several that has no place to work out: skinned, or a triangle that counts for nothing. Written all the same, over what the engine had there)
								Result->MappedVertices[Lod].Add(V);
								Result->Mapping[Lod].Add(Entry);
							}
							else if (bMine && Entry.SourceMeshVertIndices[3] != 0xFFFF)
							{
								Vertices.Add(V);
								FMeshToMeshVertData& Mine = Entries.Add_GetRef(Entry);
								if (!bSmoothMapping && Entry.Padding != 0)
								{
									Mine.Weight = Entry.Padding == 1 ? 1.f : 0.f;
								}
								At.Add(Result->Positions[Lod][V]);
								Normals.Add(MwhMesh::CookedNormal(Result->Tangents[Lod].GetData(), bHigh, V));
								Tangents.Add(MwhMesh::CookedTangent(Result->Tangents[Lod].GetData(), bHigh, V));
							}
						}
						// (and the ones drawn skinned: the ring is drawn from the cloth, and a later fit puts back what it does not take)
						for (int32 Index = 0; bRefitMapping && Index < Cooked[Lod].Vertices.Num(); ++Index)
						{
							const int32 V = Cooked[Lod].Vertices[Index];
							const FMeshToMeshVertData& Skinned = Cooked[Lod].Entries[Index];
							if (Skinned.SourceMeshVertIndices[3] == 0xFFFF && Skinned.Padding == 0 && Cooked[Lod].Assets[Index] == Item.MeshAsset && Hangs.IsValidIndex(V) && !Hangs[V])
							{
								Vertices.Add(V);
								Entries.Add(Skinned);
								At.Add(Result->Positions[Lod][V]);
								Normals.Add(MwhMesh::CookedNormal(Result->Tangents[Lod].GetData(), bHigh, V));
								Tangents.Add(MwhMesh::CookedTangent(Result->Tangents[Lod].GetData(), bHigh, V));
							}
						}
						if (Vertices.IsEmpty() || !Item.Indices.IsValid())
						{
							continue;
						}
						Mapping = Entries;
						if (bRefitMapping && !Item.Pleats.IsValid())
						{
							float MostOffCm = 0.f;
							int32 OnSheet = 0, OnRing = 0;
							const int32 Made = MwhOutfitFit::RefitClothMapping(*Item.Indices, Item.Positions, Vertices, Entries, At, Normals, Tangents, Mapping, MostOffCm, Item.NormalsFrom(*Item.Indices),
								Sheets[AssetIndex], &OnSheet, Item.Free, &OnRing);
							Result->Remapped += Lod == 0 ? Made : 0;
							Result->OnSheet += Lod == 0 ? OnSheet : 0;
							Result->OnRing += Lod == 0 ? OnRing : 0;
							Result->MapOffMostCm = Lod == 0 ? FMath::Max(Result->MapOffMostCm, MostOffCm) : Result->MapOffMostCm;
						}
						Result->MappedVertices[Lod].Append(Vertices);
						Result->Mapping[Lod].Append(Mapping);
						if (Lod == 0 && !bDrapes && Item.Weights.Num() == Item.Positions.Num() && CVarClothDrawnWeights.GetValueOnAnyThread() != 0)
						{
							// (cycle 8: the particles skin as the garment drawn round them does. The vertices drawn skinned, which the mapping above leaves out, count too:
							// they lie on the held particles, the ones the free cloth hangs from; their places on the simulation mesh are the cooked ones)
							TArray<int32> From = Vertices;
							TArray<FMeshToMeshVertData> Places = Mapping;
							// (with the mapping made again the lists hold them already, for the ring: added once more, each counted twice against the vertices drawn from the cloth)
							int32 NumSkinned = 0;
							for (int32 Index = 0; Index < Cooked[Lod].Vertices.Num(); ++Index)
							{
								const int32 V = Cooked[Lod].Vertices[Index];
								if (Cooked[Lod].Assets[Index] == Item.MeshAsset && Hangs.IsValidIndex(V) && !Hangs[V] && Cooked[Lod].Entries[Index].SourceMeshVertIndices[3] == 0xFFFF)
								{
									++NumSkinned;
									if (!bRefitMapping || Cooked[Lod].Entries[Index].Padding != 0)
									{
										From.Add(V);
										Places.Add(Cooked[Lod].Entries[Index]);
									}
								}
							}
							// (this pass reads the assets only; the weights are the one thing of them it sets)
							TArray<MwhOutfitFit::FWeights>& ParticleWeights = const_cast<FMwhOutfitClothFit::FAsset&>(Item).Weights;
							const int32 Taken = MwhOutfitFit::WeightsFromDrawn(From, Places, Result->OwnWeights, TransferInfluences, Item.Hung, ParticleWeights);
							UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_CLOTH_DRAWN_WEIGHTS asset=%d particles=%d taken=%d vertices=%d of_them_skinned=%d", Item.MeshAsset, ParticleWeights.Num(), Taken,
								From.Num(), NumSkinned);
						}
					}
				}
			}
			// (a piece that hangs without particles of its own is drawn skinned: the cooked mapping would put it back where it was cut)
			Result->HungSkinned.SetNum(HungByPiece.Num());
			for (int32 Lod = 0; Lod < HungByPiece.Num(); ++Lod)
			{
				for (int32 Piece = 0; Piece < HungByPiece[Lod].Num(); ++Piece)
				{
					if (!Swung[Piece])
					{
						Result->HungSkinned[Lod].Append(HungByPiece[Lod][Piece]);
					}
				}
			}
			if (Cloth.IsValid() && Cloth->CookedMaps.IsValid() && !bDrapes)
			{
				// (cycle 8, mwh.Cloth.Loose: the limits of a cloth that hangs from the shoulders or the waistband, from the particles as they are skinned now; and each vertex of
				// it drawn from the cloth as far as these limits free the particles it lies on, not as far as the limits the garment was built with did)
				MwhClothLoose::MakeLimits(*Cloth);
				Result->HungSkinned.SetNum(FMath::Max(Result->HungSkinned.Num(), Result->Positions.Num()));
				for (int32 Lod = 0; Lod < Result->Positions.Num() && Lod < Cloth->CookedMaps->Num() && Lod < Rest->Num() && Lod < Result->Tangents.Num() && Lod < Result->Mapping.Num(); ++Lod)
				{
					MwhClothLoose::DrawFreedVertices(*Cloth, Lod, HungByPiece, Result->Positions[Lod], Result->Tangents[Lod], (*Rest)[Lod].bHighPrecisionTangents, bRefitMapping,
						Result->MappedVertices[Lod], Result->Mapping[Lod], Result->HungSkinned[Lod]);
				}
			}
			if (const float FadeCm = CVarClothHeldFade.GetValueOnAnyThread(); FadeCm > 0.f && Cloth.IsValid() && Cloth->CookedMaps.IsValid() && !bDrapes && !Cloth->bLoose)
			{
				// (cloth that is built to stay within a millimetre or two of its skinned place is drawn there: from the coarse cloth it gains nothing, and where that folds, at a hip in a
				// deep bend, vertices a few millimetres off it stood over a centimetre apart: two black nicks and a spike at the Cargo Pants' pocket)
				constexpr float NoneCm = 0.25f;
				for (int32 Lod = 0; Lod < Result->Mapping.Num() && Lod < Cloth->CookedMaps->Num(); ++Lod)
				{
					TArray<int32> AssetOf;
					AssetOf.Init(INDEX_NONE, Result->Positions[Lod].Num());
					const FMwhOutfitClothFit::FCookedMap& Map = (*Cloth->CookedMaps)[Lod];
					for (int32 Index = 0; Index < Map.Vertices.Num(); ++Index)
					{
						if (AssetOf.IsValidIndex(Map.Vertices[Index]))
						{
							AssetOf[Map.Vertices[Index]] = Map.Assets[Index];
						}
					}
					for (int32 Index = 0; Index < Result->Mapping[Lod].Num() && Index < Result->MappedVertices[Lod].Num(); ++Index)
					{
						FMeshToMeshVertData& Entry = Result->Mapping[Lod][Index];
						const int32 V = Result->MappedVertices[Lod][Index];
						const FMwhOutfitClothFit::FAsset* Item = AssetOf.IsValidIndex(V) ? Cloth->Assets.FindByPredicate([&](const FMwhOutfitClothFit::FAsset& One) { return One.MeshAsset == AssetOf[V]; }) : nullptr;
						if (!Item || Entry.SourceMeshVertIndices[3] == 0xFFFF || Item->Free.IsEmpty())
						{
							continue;
						}
						float Limit = 0.f;
						for (int32 K = 0; K < 3; ++K)
						{
							const int32 Particle = Entry.SourceMeshVertIndices[K];
							Limit += FMath::Clamp(Entry.PositionBaryCoordsAndDist[K], 0.f, 1.f) * (Item->Free.IsValidIndex(Particle) ? FMath::Min(Item->Free[Particle], FadeCm) : 0.f);
						}
						const float Skinned = 1.f - FMath::SmoothStep(FMath::Min(NoneCm, 0.5f * FadeCm), FadeCm, Limit);
						Entry.SourceMeshVertIndices[3] = FMath::Max(Entry.SourceMeshVertIndices[3], uint16(FMath::RoundToInt32(FMath::Clamp(Skinned, 0.f, 1.f) * 65534.f)));
					}
				}
			}
			for (int32 Lod = 0; (HeldFadeOwnCm > 0.f || RideInsideShare > 0.f) && Cloth.IsValid() && Lod < Result->Mapping.Num() && Lod < Result->MappedVertices.Num(); ++Lod)
			{
				// (a hanging garment's own: mwh.Cloth.HeldFadeOwn, mwh.Cloth.RideInside. Its vertex's own triangle, the first of the several, says how free it is, for all of them)
				TArray<FMeshToMeshVertData>& Mapping = Result->Mapping[Lod];
				const TArray<int32>& Of = Result->MappedVertices[Lod];
				TArray<int32> First;
				First.Init(INDEX_NONE, Result->Positions[Lod].Num());
				for (int32 Index = 0; Index < Mapping.Num() && Index < Of.Num(); ++Index)
				{
					if (Mapping[Index].Padding <= 1 && Mapping[Index].SourceMeshVertIndices[3] != 0xFFFF && First.IsValidIndex(Of[Index]))
					{
						First[Of[Index]] = Index;
					}
				}
				TArray<float> Free;
				Free.Init(-1.f, First.Num());
				// (one simulated cloth a hanging garment: with two, which limits would be an entry's is not known here)
				const TConstArrayView<float> Limits = Cloth->Assets.Num() == 1 ? TConstArrayView<float>(Cloth->Assets[0].Free) : TConstArrayView<float>();
				for (int32 V = 0; HeldFadeOwnCm > 0.f && V < First.Num(); ++V)
				{
					if (First[V] == INDEX_NONE)
					{
						continue;
					}
					const FMeshToMeshVertData& Entry = Mapping[First[V]];
					float Limit = 0.f, Sum = 0.f;
					for (int32 K = 0; K < 3 && Limits.IsValidIndex(Entry.SourceMeshVertIndices[K]); ++K)
					{
						const float Share = FMath::Clamp(Entry.PositionBaryCoordsAndDist[K], 0.f, 1.f);
						Limit += Share * Limits[Entry.SourceMeshVertIndices[K]];
						Sum += Share;
					}
					float Forearm = 0.f;
					if (Own.IsValid() && Own->IsValidIndex(Lod) && (*Own)[Lod].IsValidIndex(V))
					{
						for (const TPair<int32, float>& B : (*Own)[Lod][V])
						{
							Forearm += FadeNotBones.IsValidIndex(B.Key) && FadeNotBones[B.Key] ? B.Value : 0.f;
						}
					}
					Free[V] = Sum > 0.f ? FMath::Max(FMath::SmoothStep(0.f, HeldFadeOwnCm, Limit / Sum), FMath::SmoothStep(0.15f, 0.5f, Forearm)) : -1.f;
				}
				for (int32 Index = 0; Index < Mapping.Num() && Index < Of.Num(); ++Index)
				{
					FMeshToMeshVertData& Entry = Mapping[Index];
					const int32 V = Of[Index];
					if (Entry.SourceMeshVertIndices[3] == 0xFFFF || !First.IsValidIndex(V) || First[V] == INDEX_NONE)
					{
						continue;
					}
					if (Free[V] >= 0.f)
					{
						Entry.SourceMeshVertIndices[3] = FMath::Max(Entry.SourceMeshVertIndices[3], uint16(FMath::RoundToInt32((1.f - Free[V]) * 65534.f)));
					}
					if (RideInsideShare > 0.f && Entry.Padding > 1 && Entry.Weight > 0.f)
					{
						const FVector4f& At = Entry.PositionBaryCoordsAndDist;
						const float Outside = -FMath::Min3(At.X, At.Y, 1.f - At.X - At.Y);
						const float Lost = Entry.Weight * FMath::SmoothStep(0.25f * RideInsideShare, RideInsideShare, Outside);
						Entry.Weight -= Lost;
						Mapping[First[V]].Weight += Lost;
					}
				}
			}
			for (int32 Lod = 0; Cloth.IsValid() && Cloth->CookedMaps.IsValid() && Lod < Result->StiffParts.Num() && Lod < Result->Mapping.Num() && Lod < Result->MappedVertices.Num()
				&& Lod < Cloth->CookedMaps->Num() && Lod < Rest->Num() && Lod < Result->Tangents.Num(); ++Lod)
			{
				// (and drawn from the cloth in one piece: after everything that says how the cloth under it is drawn)
				if (Result->StiffParts[Lod].IsEmpty())
				{
					continue;
				}
				Result->HungSkinned.SetNum(FMath::Max(Result->HungSkinned.Num(), Result->Positions.Num()));
				int32 Left = 0;
				const int32 Drawn = DrawStiffParts(*Cloth, Lod, Result->StiffParts[Lod], Result->Positions[Lod], Result->Tangents[Lod].GetData(), (*Rest)[Lod].bHighPrecisionTangents,
					Result->MappedVertices[Lod], Result->Mapping[Lod], Result->HungSkinned[Lod], Left);
				if (Lod == 0)
				{
					UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_STIFF_DRAWN parts=%d from_cloth=%d left=%d", Result->StiffParts[Lod].Num(), Drawn, Left);
				}
			}
			for (int32 AssetIndex = 0; bRopes && AssetIndex < Cloth->Assets.Num(); ++AssetIndex)
			{
				// (the strings, ropes of their own: after everything that says how the garment under them is drawn)
				FMwhOutfitClothFit::FAsset& Item = Cloth->Assets[AssetIndex];
				if (Item.Ribbons.IsEmpty())
				{
					continue;
				}
				TArray<uint8> HighPrecision;
				for (const FMwhFaceLodLayout& RestLod : *Rest)
				{
					HighPrecision.Add(RestLod.bHighPrecisionTangents ? 1 : 0);
				}
				Item.Strings = MwhGarmentStrings::Make(*Topology, HungPieces, HungByPiece, PreHang, Result->Positions, Result->Tangents, HighPrecision, Item.MeshAsset, Item.Positions.Num(),
					Result->MappedVertices, Result->Mapping);
				TArray<TArray<int32>>& Of = Item.Strings.IsValid() ? Result->StringVertices : Result->HungSkinned;
				Of.SetNum(FMath::Max(Of.Num(), HungByPiece.Num()));
				for (int32 Lod = 0; Lod < HungByPiece.Num(); ++Lod)
				{
					for (const TArray<int32>& Vertices : HungByPiece[Lod])
					{
						Of[Lod].Append(Vertices);
					}
				}
				break;
			}
			if (bCorrectives && Body.IsValid() && !Result->Weights.IsEmpty())
			{
				// (what the pose correctives are made from, once this fit is on its way to the screen)
				Result->Body = Body;
				Result->PoseSet = PoseSet;
				Result->Topology = Topology;
				Result->CorrectiveSettings = CorrectiveSettings;
			}
			// (what a new fit is compared with: OutfitRefitNeed)
			FBox3f Box(ForceInit);
			auto Grow = [&Box](TConstArrayView<FVector3f> Vertices)
			{
				for (const FVector3f& P : Vertices)
				{
					Box += P;
				}
			};
			Grow(Result->OwnLod0);
			Grow(Result->Positions.IsEmpty() ? TConstArrayView<FVector3f>() : MakeArrayView(Result->Positions[0]));
			if (Cloth.IsValid())
			{
				for (const FMwhOutfitClothFit::FAsset& Item : Cloth->Assets)
				{
					Grow(Item.Positions);
				}
			}
			Inputs->Finish(Box, Inner.IsValid() ? MakeArrayView(*Inner) : TConstArrayView<FVector3f>(), OuterAll.IsValid() ? MakeArrayView(*OuterAll) : TConstArrayView<FVector3f>());
			Result->Inputs = Inputs;
			Result->SolveMs = (Solved - Start) * 1000.0;
			Result->DeformMs = (Deformed - Solved) * 1000.0;
			Result->BodyMs = (FPlatformTime::Seconds() - Deformed) * 1000.0;
			if (FitMesh)
			{
				Result->Ready = MakeReadyWeights(*FitMesh, *BodyMesh, MaxInfluences, Result->Body.IsValid(), Result->Weights);
			}
			Result->bOk = true;
			return Result;
		});
	Laps.At(TEXT("launch"));
}

void AMwhLiveFace::ApplyOutfitWeights(const TArray<TArray<FSkelMeshSkinWeightInfo>>& Weights)
{
	OL->bOutfitWeightsTransferred = false;
	USkeletalMesh* Shown = OL->OutfitComponent->GetSkeletalMeshAsset();
	FSkeletalMeshRenderData* RenderData = Shown ? Shown->GetResourceForRendering() : nullptr;
	if (Weights.IsEmpty() || !RenderData || !BodyKit || !BodyKit->Mesh)
	{
		return;
	}
	FMwhLaps Laps(TEXT("weights"));
	if (const TSharedPtr<FMwhReadyWeights> Ready = MoveTemp(OL->ReadyOutfitWeights))
	{
		int32 Given = 0;
		for (int32 Lod = 0; Lod < Ready->Buffers.Num(); ++Lod)
		{
			const FSkinWeightVertexBuffer* Buffer = Ready->Buffers[Lod].Get();
			if (Buffer && MwhMesh::GiveSkinWeights(OL->OutfitComponent, Lod, MoveTemp(Ready->Buffers[Lod])))
			{
				if (Lod == 0)
				{
					MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_OVERRIDE wide=1 lod_buffer_influences=%d override_influences=%u unlimited=%d vertices=%u"), Ready->LodInfluences,
						Buffer->GetMaxBoneInfluences(), Buffer->GetVariableBonesPerVertex() ? 1 : 0, Buffer->GetNumVertices()));
				}
				++Given;
			}
		}
		Laps.At(TEXT("give"));
		OL->OutfitWeightsLod0 = MoveTemp(Ready->Lod0);
		OL->bOutfitWeightsTransferred = Given > 0;
		if (Ready->OnBody.IsValid() && OL->OutfitCorrectiveFit.IsValid() && OL->OutfitCorrectiveFit->Mesh.Get() == Shown)
		{
			LaunchOutfitCorrectives(OL->OutfitCorrectiveFit, Ready->OnBody);
			OL->OutfitCorrectiveFit.Reset();
		}
		Laps.At(TEXT("correctives"));
		return;
	}
	// the body's bones -> the outfit mesh's (by name; a bone the outfit lacks: its nearest ancestor the outfit has)
	const FReferenceSkeleton& OutfitRef = Shown->GetRefSkeleton();
	const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
	const TArray<int32> OutfitBoneOfBodyBone = NearestBonesByName(BodyRef, OutfitRef);
	// (the pose correctives are made from the weights as the GPU has them: each section's bones only, named as the body's bones again)
	TSharedPtr<TArray<TArray<FSkelMeshSkinWeightInfo>>> GpuWeights;
	TArray<int32> BodyBoneOfOutfitBone;
	if (OL->OutfitCorrectiveFit.IsValid() && OL->OutfitCorrectiveFit->Mesh.Get() == Shown)
	{
		GpuWeights = MakeShared<TArray<TArray<FSkelMeshSkinWeightInfo>>>();
		GpuWeights->SetNum(Weights.Num());
		BodyBoneOfOutfitBone = BonesByName(OutfitRef, BodyRef);
		for (int32& Bone : BodyBoneOfOutfitBone)
		{
			Bone = FMath::Max(Bone, 0);
		}
	}
	Laps.At(TEXT("bones"));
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
		Laps.At(TEXT("remap"));
		if (Lod == 0)
		{
			LogOutfitWeights(OnOutfit, LodData, OutfitRef, CVarOutfitMaxInfluences.GetValueOnGameThread());
		}
		Laps.At(TEXT("log"));
		if (const int32 Cap = CVarOutfitMaxInfluences.GetValueOnGameThread(); Cap > 0 && Cap < MAX_TOTAL_INFLUENCES)
		{
			// (the strongest first: the rest dropped and the kept ones scaled back to 255)
			MwhMesh::KeepStrongest(OnOutfit, Cap);
		}
		// The override as wide as the fit's weights are (MwhMesh::SetWideSkinWeightOverride; it was the switch mwh.Outfit.WideInfluences): a legacy garment's LOD
		// buffer holds 4 influences per vertex, and with the engine's override, sized by it, neighbouring vertices at the armpit and the shoulder kept different
		// sets of the dozen bones there and the smooth weights of the fit became a jump again (Docs/CONTENT_ROUND.md, fix8 round). The engine's override where the
		// wide one cannot be made
		Laps.At(TEXT("cap"));
		MwhMesh::FitWeightsToLod(OnOutfit, LodData, OutfitRef, MAX_TOTAL_INFLUENCES);
		Laps.At(TEXT("to_lod"));
		if (!MwhMesh::SetWideSkinWeightOverride(OL->OutfitComponent, Lod, OnOutfit, MAX_TOTAL_INFLUENCES))
		{
			OL->OutfitComponent->SetSkinWeightOverride(Lod, OnOutfit);
		}
		Laps.At(TEXT("override"));
		if (Lod == 0 && OL->OutfitComponent->LODInfo.IsValidIndex(0) && OL->OutfitComponent->LODInfo[0].OverrideSkinWeights)
		{
			// (a page line: what the override really holds, in the browser's console too)
			const FSkinWeightVertexBuffer& Buffer = *OL->OutfitComponent->LODInfo[0].OverrideSkinWeights;
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_OVERRIDE wide=1 lod_buffer_influences=%d override_influences=%u unlimited=%d vertices=%u"),
				int32(LodData.GetVertexBufferMaxBoneInfluences()), Buffer.GetMaxBoneInfluences(), Buffer.GetVariableBonesPerVertex() ? 1 : 0, Buffer.GetNumVertices()));
		}
		if (Lod == 0)
		{
			OL->OutfitWeightsLod0 = OnOutfit;
		}
		if (GpuWeights.IsValid())
		{
			TArray<FSkelMeshSkinWeightInfo>& OnBody = (*GpuWeights)[Lod];
			OnBody = OnOutfit;
			RemapBones(OnBody, BodyBoneOfOutfitBone);
		}
		Laps.At(TEXT("on_body"));
		++Applied;
	}
	OL->bOutfitWeightsTransferred = Applied > 0;
	if (GpuWeights.IsValid())
	{
		LaunchOutfitCorrectives(OL->OutfitCorrectiveFit, GpuWeights);
		OL->OutfitCorrectiveFit.Reset();
	}
}

void AMwhLiveFace::OnOutfitFitted(TSharedPtr<FMwhOutfitFitResult> Result)
{
	const FMwhStepCost Cost(TEXT("fitted"));
	FMwhLaps Laps(TEXT("fitted"));
	OL->bOutfitFitRunning = false;
	OL->bOutfitFittingOwn = false;
	OL->FittingSizeData = nullptr;
	OL->FittingMesh = nullptr;
	if (!Result || Result->Serial != OL->OutfitFitSerial || Result->Size != OL->OutfitSize || !OL->WornOutfit || !OL->OutfitMesh || Result->Mesh.Get() != OL->OutfitMesh)
	{
		// a newer fit or another size is wanted: it runs now
		if (OL->bOutfitFitWanted)
		{
			LaunchOutfitFit();
		}
		return;
	}
	if (!Result->bOk)
	{
		UE_LOGF(LogMwhWardrobe, Error, "UE_RUN MWH_OUTFIT_FAILED item=%ls: %ls", *OL->WornOutfit->Name, *Result->Error);
		OL->bOutfitHeldForDrag = false;
		UpdateOutfitVisibility();
		return;
	}
	OL->OutfitFitMs.Add(Result->SolveMs + Result->DeformMs + Result->BodyMs);
	OL->OutfitRelaxed = Result->Relaxed;
	// the fitted positions into the size's mesh (shown or not yet: its buffers are its own)
	if (FSkeletalMeshRenderData* RenderData = OL->OutfitMesh->GetResourceForRendering())
	{
		TSharedPtr<FMwhOutfitFitResult> Upload = Result;
		ENQUEUE_RENDER_COMMAND(MwhOutfitUpload)([RenderData, Upload](FRHICommandListImmediate& RHICmdList)
			{
				MwhMesh::Upload(RHICmdList, RenderData, Upload->Positions, Upload->Tangents);
				// (where the vertices drawn from the cloth lie on it, as fitted; the pieces that hang: on their ribbons of particles, or skinned where the cloth has none of them)
				MwhMesh::SetClothMapping(RHICmdList, RenderData, Upload->MappedVertices, Upload->Mapping);
				MwhMesh::SetClothSkinned(RHICmdList, RenderData, Upload->HungSkinned);
			});
	}
	Laps.At(TEXT("upload"));
	// (the breasts' bones in the garment's skin: near the most any vertex has, as the skin over a breast's foremost point has 0.35 of the body's 0.4)
	if (BodyComponent && !Result->Weights.IsEmpty())
	{
		static const FName Bones[2] = { TEXT("clavicle_pec_l"), TEXT("clavicle_pec_r") };
		for (int32 Side = 0; Side < 2; ++Side)
		{
			const int32 Bone = BodyComponent->GetBoneIndex(Bones[Side]);
			TArray<float> Shares;
			for (const FSkelMeshSkinWeightInfo& Info : Result->Weights[0])
			{
				for (int32 I = 0; I < MAX_TOTAL_INFLUENCES && Info.Weights[I] > 0; ++I)
				{
					if (int32(Info.Bones[I]) == Bone && Info.Weights[I] > 8)
					{
						Shares.Add(Info.Weights[I] / 255.f);
					}
				}
			}
			if (Shares.Num() >= 20)
			{
				Shares.Sort();
				Result->ChestWeight[Side] = 0.9f * Shares[Shares.Num() * 95 / 100];
			}
		}
	}
	Laps.At(TEXT("chest"));
	OL->PendingOutfitWeights = MoveTemp(Result->Weights);
	OL->ReadyOutfitWeights = MoveTemp(Result->Ready);
	OL->PendingOutfitCloth = Result->Cloth;
	OL->OutfitFitInputs = Result->Inputs;
	OL->OutfitToPublish = Result;
	OL->bOutfitFitReady = true;
	OL->OutfitWaitsSince = -1.0;
	UpdateOutfitVisibility();
	Laps.At(TEXT("shown"));
	// (a page line: the browser's console shows it in the Shipping build too, where the log is compiled out)
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_FIT item=%s size=%s samples=%d solve_ms=%.1f deform_ms=%.1f body_ms=%.1f sample_move_max_cm=%.2f sample_residual_max_cm=%.4f relaxed=%d smoothed_jumps=%d inpaint_ms=%.1f inpaint_vertices=%d inpaint_matched=%d inpaint_free=%d inpaint_unanchored=%d inpaint_iterations=%d locked_layers=%d weights=%d bound_edges=%d bound_relaxed=%d bound_passes=%d bound_left=%d posefit_ms=%.1f posefit_widened=%d posefit_refit=%d posefit_off_cm=%.2f posefit_off_after_cm=%.2f hidden_uv=%d hide_rects=%d uv0=%d tucked=%d tucked_most_cm=%.2f outer_vertices=%d covered_triangles=%d lifted=%d lifted_most_cm=%.2f followed=%d chest_weight=%.2f/%.2f layer=%d hung=%d remapped=%d map_off_most_cm=%.2f bridged=%d under_coat=%d under_coat_most_cm=%.2f %s welded=%d pressed=%d pressed_most_cm=%.2f"),
		*OL->WornOutfit->Name, *FittedSizeName(), OL->WornSizeData ? OL->WornSizeData->SampleVertices.Num() : 0, Result->SolveMs, Result->DeformMs, Result->BodyMs,
		Result->MaxMoveCm, Result->MaxResidualCm, Result->Relaxed, Result->Smoothed, Result->InpaintMs, Result->Inpaint.Vertices, Result->Inpaint.Matched, Result->Inpaint.Free,
		Result->Inpaint.Unanchored, Result->Inpaint.Iterations, Result->LockedLayers, OL->bOutfitWeightsTransferred ? 1 : 0, Result->Bounded.ViolatingEdges, Result->Bounded.Relaxed,
		Result->Bounded.Passes, Result->Bounded.LeftViolating, Result->PoseFitMs, Result->PoseFit.Widened, Result->PoseFit.Refit, Result->PoseFit.OffBeforeCm,
		Result->PoseFit.OffAfterCm, Result->HiddenTriangles, Result->HideRectCount, Result->bHideUv ? 1 : 0, Result->Tucked, Result->TuckedMostCm, Result->OuterVertices, Result->CoveredTriangles, Result->Lifted, Result->LiftedMostCm, Result->Followed, Result->ChestWeight[0], Result->ChestWeight[1], OL->Index, Result->HungVertices, Result->Remapped, Result->MapOffMostCm, Result->Bridged, Result->UnderCoatTriangles, Result->UnderCoatMostCm, *MemoryLine(), Result->Welded, Result->Pressed, Result->PressedMostCm));
	if (Result->RideListed > 0)
	{
		// (lost: the mesh is not the one the triangles were named for, and the engine's nearest five are drawn, or it is another by its order)
		const bool bLost = Result->RideListed != Result->RideVertices || (Result->bRideWanted && Result->Ride < Result->RideNamed * 9 / 10);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_RIDE item=%s size=%s ride=%d named=%d listed=%d vertices=%d %s"), *OL->WornOutfit->Name, *FittedSizeName(), Result->Ride, Result->RideNamed,
			Result->RideListed, Result->RideVertices, bLost ? TEXT("WARNING_LOST") : TEXT("ok")));
	}
	if (Result->Turned > 0)
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_UNTWIST item=%s turned=%d left=%d"), *OL->WornOutfit->Name, Result->Turned, Result->TurnedLeft));
	}
	if (Result->LieMs > 0.0)
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_LIE item=%s ms=%.1f most_cm=%.2f"), *OL->WornOutfit->Name, Result->LieMs, Result->LieMostCm));
	}
	if (Result->PushMs > 0.0)
	{
		// (ms: all LODs and the cloth's particles; measure, link, solve and way: PushSmooth's parts over all LODs; the counts are LOD 0's; over_ms: the lift over the garments
		// under it, LiftOver, which is not in ms)
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_PUSH item=%s smooth=%d ms=%.1f needing=%d need_most_cm=%.2f lift_most_cm=%.2f left=%d left_most_cm=%.2f"
			" sweeps=%d awake=%d second=%d second_awake=%d measure_ms=%.1f link_ms=%.1f solve_ms=%.1f way_ms=%.1f caps=%d over_ms=%.1f on_sheet=%d on_ring=%d"), *OL->WornOutfit->Name,
			Result->bSmoothFit ? 1 : 0, Result->PushMs, Result->Push.Needing, Result->Push.MostNeedCm, Result->Push.MostLiftCm, Result->Push.LeftAfterFirst, Result->Push.LeftMostCm,
			Result->Push.Sweeps, Result->Push.Awake, Result->Push.SecondMeasured, Result->Push.SecondAwake, Result->Push.MeasureMs, Result->Push.LinkMs, Result->Push.SolveMs,
			Result->Push.WayMs, Result->Push.Crossing, Result->OverMs, Result->OnSheet, Result->OnRing));
	}
	Laps.At(TEXT("lines"));
	if (OL->bOutfitFitWanted)
	{
		LaunchOutfitFit();
	}
}

void AMwhLiveFace::PublishOutfitShape()
{
	const TSharedPtr<FMwhOutfitFitResult> Result = MoveTemp(OL->OutfitToPublish);
	OL->OutfitToPublish.Reset();
	if (!Result.IsValid())
	{
		return;
	}
	FMwhLaps Laps(TEXT("publish"));
	// (copied: the render command that writes the positions may still read them)
	OL->OutfitLod0 = Result->Positions.IsEmpty() ? TArray<FVector3f>() : Result->Positions[0];
	++OL->OutfitLod0Serial;
	OL->OutfitLod0Body = Result->Inputs.IsValid() ? Result->Inputs->BodySerial : INDEX_NONE;
	OL->bOutfitLiftCut = IsLiftCut(*Result);
	OL->OutfitPressedCm = Result->PressedMostCm;
	// (mwh.Outfit.KeepStages: this fit's, or none any more)
	if (!Result->Stages.IsEmpty() || OutfitStagesByLayer.Contains(OL->Index))
	{
		OutfitStagesByLayer.FindOrAdd(OL->Index) = MoveTemp(Result->Stages);
	}
	OL->OutfitOwnLod0 = MoveTemp(Result->OwnLod0);
	OL->OutfitOwnWeights = MoveTemp(Result->OwnWeights);
	if (OL->OutfitOwnLod0.IsEmpty())
	{
		OL->OutfitOwnLod0 = OL->OutfitLod0;
	}
	OL->OutfitChestWeight[0] = Result->ChestWeight[0];
	OL->OutfitChestWeight[1] = Result->ChestWeight[1];
	// (the triangles not to draw, per LOD: UpdateOutfitTrim writes them into the size mesh's index buffers when they are wanted)
	OL->OutfitHiddenSides = MoveTemp(Result->HiddenSides);
	if (!Algo::AnyOf(OL->OutfitHiddenSides, [](const TArray<uint8>& Sides) { return Algo::AnyOf(Sides, [](uint8 Side) { return Side != 0; }); }))
	{
		OL->OutfitHiddenSides.Reset();
	}
	OL->OutfitCutFor = MoveTemp(Result->CutFor);
	OL->bOutfitTrimDirty = true;
	// The size mesh's buffers hold this fit's plain shape. Its pose correctives are made on a task, from the weights as the GPU skins with them (ApplyOutfitWeights launches it); until they are
	// in, those of the fit before it go on, on the new shape (UpdateOutfitCorrectives writes the blend in this frame), when it was the same mesh's
	const bool bWanted = Result->Body.IsValid();
	if (!bWanted || CVarOutfitKeepCorrectives.GetValueOnGameThread() == 0 || !OL->OutfitCorrectives.IsValid() || OL->OutfitCorrectives->Mesh.Get() != OL->OutfitMesh)
	{
		OL->OutfitCorrectives.Reset();
	}
	else
	{
		MakeOutfitLimbJoints(OL->OutfitCorrectives->Limbs);
	}
	OL->OutfitCorrectiveWeights.Reset();
	OL->OutfitCorrectedLods.Reset();
	OL->OutfitShownShape = bWanted ? Result->Positions : TArray<TArray<FVector3f>>();
	OL->OutfitShownSerial = Result->Serial;
	OL->OutfitCorrectiveFit = bWanted ? Result : nullptr;
	OL->OutfitCorrectiveWanted.Reset();
	OL->OutfitCorrectiveWantedWeights.Reset();
	Laps.At(TEXT("shape"));
	// (the garments worn over this one are lifted over its own shape, and the ones under it are kept inside its new one)
	RefitOuterLayers();
	RefitInnerLayers();
	Laps.At(TEXT("refit_others"));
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
	// (the garment on screen, also while the one that replaces it is fetched and fitted)
	USkeletalMesh* Mesh = OL->OutfitComponent ? OL->OutfitComponent->GetSkeletalMeshAsset() : nullptr;
	// (the mesh the buffers were last written for is not on screen any more: its buffers go back to the whole mesh)
	if (OL->OutfitTrimMesh.Get() != Mesh)
	{
		if (OL->OutfitTrimShown != 0 && OL->OutfitTrimMesh.IsValid())
		{
			ApplyOutfitTrim(OL->OutfitTrimMesh.Get(), nullptr, 0);
		}
		OL->OutfitTrimShown = 0;
		OL->OutfitTrimMesh = Mesh;
		OL->bOutfitTrimDirty = true;
	}
	uint8 Wanted = 0;
	const bool bShown = Mesh && !OL->OutfitHiddenSides.IsEmpty() && OL->OutfitComponent->IsVisible() && OL->ShownOutfit && BodyComponent;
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
				const bool bUp = (OL->OutfitArmsUp & Bit) ? Elevation >= From - 6.f : Elevation >= From;
				OL->OutfitArmsUp = bUp ? (OL->OutfitArmsUp | Bit) : (OL->OutfitArmsUp & ~Bit);
				++Limb;
			}
		}
		Wanted |= OL->OutfitArmsUp;
		// (what is cut for the top is drawn again in the frame the top goes, or another takes its place: the fit without it comes some frames later, and the skin there is not drawn)
		if (IsOutfitCutCovered())
		{
			Wanted |= HiddenUnderCoat | (HiddenFacesOpen <= 0.f ? HiddenWhileArmsAreDown : 0);
		}
	}
	if (Wanted != OL->OutfitTrimShown || (OL->bOutfitTrimDirty && Wanted != 0))
	{
		ApplyOutfitTrim(Mesh, &OL->OutfitHiddenSides, Wanted);
		OL->OutfitTrimShown = Wanted;
	}
	OL->bOutfitTrimDirty = false;
}

void AMwhLiveFace::LaunchOutfitCorrectives(TSharedPtr<const FMwhOutfitFitResult> Fit, TSharedPtr<const TArray<TArray<FSkelMeshSkinWeightInfo>>> Weights)
{
	if (OL->bOutfitCorrectiveRunning)
	{
		// (one at a time: the newest fit's are made when the running ones are done, which stop now unless the garment has none at all yet)
		OL->OutfitCorrectiveWanted = Fit;
		OL->OutfitCorrectiveWantedWeights = Weights;
		if (OL->OutfitCorrectiveCancel.IsValid() && (OL->OutfitCorrectives.IsValid() || CVarOutfitKeepCorrectives.GetValueOnGameThread() == 0 || OL->OutfitCorrectiveMesh != Fit->Mesh))
		{
			OL->OutfitCorrectiveCancel->store(true);
		}
		return;
	}
	OL->OutfitCorrectiveWanted.Reset();
	OL->OutfitCorrectiveWantedWeights.Reset();
	if (!Fit.IsValid() || !Weights.IsValid() || !Fit->Body.IsValid() || !Fit->PoseSet.IsValid() || !Fit->Topology.IsValid())
	{
		return;
	}
	OL->bOutfitCorrectiveRunning = true;
	OL->OutfitCorrectiveMesh = Fit->Mesh;
	OL->OutfitCorrectiveCancel = MakeShared<std::atomic<bool>>(false);
	OL->OutfitCorrectiveTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [Fit, Weights, Cancel = OL->OutfitCorrectiveCancel]()
		{
			TSharedPtr<FMwhOutfitCorrectiveResult> Result = MakeShared<FMwhOutfitCorrectiveResult>();
			Result->Serial = Fit->Serial;
			Result->Mesh = Fit->Mesh;
			Result->Limbs = Fit->PoseSet->Limbs;
			const double Start = FPlatformTime::Seconds();
			MwhOutfitFit::MakePoseCorrectives(*Fit->Topology, Fit->Positions, *Weights, *Fit->PoseSet, *Fit->Body, Fit->CorrectiveSettings, Result->Correctives, Cancel.Get());
			Result->bCancelled = Cancel->load();
			MwhGarmentStrings::LeaveOut(Fit->StringVertices, Result->Correctives);
			if (Fit->bRideWeights && !Result->bCancelled)
			{
				MwhOutfitFit::RideCorrectives(*Fit->Topology, Fit->Positions, Result->Correctives);
			}
			if (!Result->bCancelled)
			{
				MwhOutfitFit::StiffCorrectives(Fit->StiffParts, Result->Correctives);
			}
			if (Fit->bWeldSeams && !Result->bCancelled)
			{
				MwhOutfitFit::WeldPlaces(*Fit->Topology, Result->Correctives);
			}
			Result->Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
			return Result;
		});
}

void AMwhLiveFace::OnOutfitCorrectives(TSharedPtr<FMwhOutfitCorrectiveResult> Result)
{
	const FMwhStepCost Cost(TEXT("correctives"));
	OL->bOutfitCorrectiveRunning = false;
	if (OL->OutfitCorrectiveWanted.IsValid())
	{
		// (a newer fit came meanwhile: its own are made now)
		LaunchOutfitCorrectives(OL->OutfitCorrectiveWanted, OL->OutfitCorrectiveWantedWeights);
	}
	// (for the garment on screen: another may be on its way already)
	const USkeletalMesh* Shown = OL->OutfitComponent ? OL->OutfitComponent->GetSkeletalMeshAsset() : nullptr;
	if (!Result || Result->bCancelled || !Shown || Result->Mesh.Get() != Shown || !BodyKit || !BodyKit->Mesh || OL->OutfitShownShape.IsEmpty())
	{
		return;
	}
	const bool bHasSome = OL->OutfitCorrectives.IsValid() && OL->OutfitCorrectives->Mesh.Get() == Shown;
	if (Result->Serial != OL->OutfitShownSerial && (bHasSome || CVarOutfitKeepCorrectives.GetValueOnGameThread() == 0))
	{
		return;   // (made for the shape before: better than none, no better than those it has)
	}
	MakeOutfitLimbJoints(Result->Limbs);
	if (!bHasSome)
	{
		OL->OutfitCorrectivesSince = FPlatformTime::Seconds();
	}
	OL->OutfitCorrectives = Result;
	OL->OutfitCorrectiveWeights.Reset();
	const MwhOutfitFit::FPoseCorrectives& C = Result->Correctives;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_CORRECTIVES item=%s size=%s ms=%.1f poses=%d moved=%d smoothed=%d pushed=%d far=%d move_max_cm=%.2f rest_move_max_cm=%.2f lods=%d"),
		OL->ShownOutfit ? *OL->ShownOutfit->Name : TEXT("-"), *FittedSizeName(), Result->Ms, C.Poses, C.Moved, C.Smoothed, C.Pushed, C.Far, C.MaxMoveCm, C.MaxRestMoveCm, C.Lods.Num()));
}

void AMwhLiveFace::MakeOutfitLimbJoints(TConstArrayView<MwhOutfitFit::FPoseSet::FLimb> Limbs)
{
	// the joints the correctives follow, on the body's skeleton: per limb the trunk it hangs from (its skinning matrix needs its reference pose), its root and its next joint
	OL->OutfitLimbJoints.Reset();
	if (!BodyKit || !BodyKit->Mesh)
	{
		return;
	}
	const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
	for (const MwhOutfitFit::FPoseSet::FLimb& Limb : Limbs)
	{
		FOutfitLimbJoints& Joints = OL->OutfitLimbJoints.AddDefaulted_GetRef();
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
}

void AMwhLiveFace::UpdateOutfitCorrectives()
{
	// (the garment on screen, also while the one that replaces it is fetched and fitted)
	USkeletalMesh* Mesh = OL->OutfitComponent ? OL->OutfitComponent->GetSkeletalMeshAsset() : nullptr;
	FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
	const FMwhOutfitCorrectiveResult* Made = OL->OutfitCorrectives.Get();
	if (!Made || !RenderData || Made->Mesh.Get() != Mesh || OL->OutfitShownShape.IsEmpty() || !BodyComponent)
	{
		return;
	}
	const MwhOutfitFit::FPoseCorrectives& C = Made->Correctives;
	const TArray<FTransform>& Pose = BodyComponent->GetComponentSpaceTransforms();
	const bool bOn = CVarOutfitPoseCorrectives.GetValueOnGameThread() != 0 && OL->OutfitComponent->IsVisible() && !C.IsEmpty() && C.Directions.Num() == OL->OutfitLimbJoints.Num();
	// how much of each key pose each limb takes where it points now (made in the arrays of the frame before: no allocation per frame)
	constexpr float From = OutfitTuning::PoseCorrectiveFrom;
	const float FadeS = CVarOutfitCorrectiveFadeMs.GetValueOnGameThread() * 0.001f;
	const float FadeIn = FadeS > 0.f ? FMath::SmoothStep(0.f, FadeS, float(FPlatformTime::Seconds() - OL->OutfitCorrectivesSince)) : 1.f;
	TArray<TArray<float>>& Wanted = OL->OutfitCorrectiveScratch;
	Wanted.SetNum(C.Directions.Num());
	for (TArray<float>& Limb : Wanted)
	{
		Limb.Reset();
	}
	bool bAny = false;
	float Highest = 0.f;
	for (int32 L = 0; bOn && L < C.Directions.Num(); ++L)
	{
		const FOutfitLimbJoints& Joints = OL->OutfitLimbJoints[L];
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
		const float Raised = FadeIn * FMath::SmoothStep(From, From + 10.f, Elevation);
		for (int32 P = 0; P < Wanted[L].Num(); ++P)
		{
			// (only the keys that move something count; in steps of 1/128, so a still arm writes nothing)
			const bool bMoves = C.Lods[0].Keys.IsValidIndex(L) && C.Lods[0].Keys[L].IsValidIndex(P) && !C.Lods[0].Keys[L][P].Vertices.IsEmpty();
			Wanted[L][P] = bMoves ? FMath::RoundToFloat(Wanted[L][P] * Raised * 128.f) / 128.f : 0.f;
			bAny |= Wanted[L][P] > 0.f;
		}
	}
	const int32 NumLods = OL->OutfitShownShape.Num();
	if (OL->OutfitCorrectedLods.Num() != NumLods)
	{
		OL->OutfitCorrectedLods.Init(LodHoldsFit, NumLods);
	}
	if (Wanted != OL->OutfitCorrectiveWeights)
	{
		Swap(OL->OutfitCorrectiveWeights, Wanted);
		for (uint8& State : OL->OutfitCorrectedLods)
		{
			State = State == LodHoldsBlend ? LodHoldsOldBlend : State;
		}
	}
	// What is written: with a blend, the LOD on screen when it does not hold it yet (the others take it when they come on screen: a write per frame while an arm moves is one
	// buffer, not every LOD's); without one, every LOD that still holds a blend goes back to the fitted shape. The normals are made from the posed triangles on the GPU
	// (mwh.Outfit.PosedTangents): only positions are written, as the fit writes them.
	const double Start = FPlatformTime::Seconds();
	const int32 OnScreen = FMath::Clamp(OL->OutfitComponent->GetPredictedLODLevel(), 0, FMath::Max(NumLods - 1, 0));
	TSharedPtr<TArray<TArray<FVector3f>>> Shape;
	int32 Written = 0;
	for (int32 Lod = 0; Lod < NumLods; ++Lod)
	{
		const bool bWrite = bAny ? Lod == OnScreen && OL->OutfitCorrectedLods[Lod] != LodHoldsBlend : OL->OutfitCorrectedLods[Lod] != LodHoldsFit;
		if (!bWrite || OL->OutfitShownShape[Lod].IsEmpty())
		{
			continue;
		}
		if (!Shape.IsValid())
		{
			Shape = MakeShared<TArray<TArray<FVector3f>>>();
			Shape->SetNum(NumLods);
		}
		CorrectedOutfitLod(Lod, (*Shape)[Lod]);
		OL->OutfitCorrectedLods[Lod] = bAny ? LodHoldsBlend : LodHoldsFit;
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
	if (UMwhGarmentComponent* Garment = Cast<UMwhGarmentComponent>(OL->OutfitComponent); Garment && Garment->HasStrings())
	{
		// (the strings lie on LOD 0's cloth, whichever LOD is on screen)
		TArray<FVector3f> Lod0;
		if ((*Shape)[0].IsEmpty())
		{
			CorrectedOutfitLod(0, Lod0);
		}
		Garment->SetStringShape((*Shape)[0].IsEmpty() ? Lod0 : (*Shape)[0]);
	}
	ENQUEUE_RENDER_COMMAND(MwhOutfitCorrectives)([RenderData, Shape](FRHICommandListImmediate& RHICmdList)
		{
			MwhMesh::Upload(RHICmdList, RenderData, *Shape, TArray<TArray<uint8>>());
		});
	OL->OutfitComponent->MarkRenderDynamicDataDirty();
}

void AMwhLiveFace::CorrectedOutfitLod(int32 Lod, TArray<FVector3f>& Out) const
{
	Out.Reset();
	const FMwhOutfitCorrectiveResult* Made = OL->OutfitCorrectives.Get();
	if (!Made || !OL->OutfitShownShape.IsValidIndex(Lod))
	{
		return;
	}
	// the fitted shape and each key's moves by the key's weight
	Out = OL->OutfitShownShape[Lod];
	const MwhOutfitFit::FPoseCorrectives& C = Made->Correctives;
	for (int32 L = 0; C.Lods.IsValidIndex(Lod) && L < OL->OutfitCorrectiveWeights.Num() && L < C.Lods[Lod].Keys.Num(); ++L)
	{
		for (int32 P = 0; P < OL->OutfitCorrectiveWeights[L].Num() && P < C.Lods[Lod].Keys[L].Num(); ++P)
		{
			const float Weight = OL->OutfitCorrectiveWeights[L][P];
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
	FMwhLaps Laps(TEXT("show_mesh"));
	const bool bQuick = IsOutfitQuick();
	for (int32 Lod = 0; Lod < OL->OutfitComponent->GetNumLODs(); ++Lod)
	{
		if (bQuick)
		{
			MwhMesh::RetireSkinWeights(OL->OutfitComponent, Lod);
			continue;
		}
		OL->OutfitComponent->ClearSkinWeightOverride(Lod);
	}
	OL->bOutfitWeightsTransferred = false;
	Laps.At(TEXT("clear"));
	MwhMesh::MakeTangentMaskViews(OL->OutfitMesh);
	Laps.At(TEXT("views"));
	if (OL->WornOutfit && OL->WornOutfit->ClearanceCm > 0.f)
	{
		// (a legacy garment: its weights are transferred and smoothed here, and its skinned normals do not follow the cloth round a raised arm)
		const bool bPosed = CVarOutfitPosedTangents.GetValueOnGameThread() != 0;
		const int32 Sections = MwhMesh::SetPosedTangents(OL->OutfitMesh, bPosed);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_TANGENTS item=%s posed=%d sections=%d"), *OL->WornOutfit->Name, bPosed ? 1 : 0, Sections));
	}
	Laps.At(TEXT("tangents"));
	// (the engine starts the mesh's cloth as it is set, from what its assets hold now, and ApplyOutfitCloth starts it again in this frame on the fitted ones: once is enough)
	OL->bClothStartOwed = bQuick && Secondary && OL->OutfitComponent->GetAllowClothActors();
	if (OL->bClothStartOwed)
	{
		OL->OutfitComponent->SetAllowClothActors(false);
	}
	OL->OutfitComponent->SetSkeletalMeshAsset(OL->OutfitMesh);
	if (OL->bClothStartOwed)
	{
		OL->OutfitComponent->SetAllowClothActors(true);
	}
	Laps.At(TEXT("set_mesh"));
	// (the body's pose, with the breasts' bones moved as the tissue moves the skin under the garment: MwhGarmentPose.h)
	OL->OutfitComponent->SetLeaderPoseComponent(GarmentPose ? static_cast<USkinnedMeshComponent*>(GarmentPose) : BodyComponent.Get());
	OL->OutfitComponent->bUseBoundsFromLeaderPoseComponent = true;
	if (OL->ShownOutfit && OL->ShownOutfit != OL->WornOutfit)
	{
		CollectReplacedLater();
	}
	OL->ShownOutfit = OL->WornOutfit;
	OL->ShownBodyHiddenFaces = BodyHiddenMapOf(OL->WornOutfit, OL->WornSizeData);
	Laps.At(TEXT("leader"));
	UpdateOutfitRefPose();
	Laps.At(TEXT("ref_pose"));
	const TArray<FSkeletalMaterial>& Materials = OL->OutfitMesh->GetMaterials();
	for (int32 Index = 0; Index < Materials.Num(); ++Index)
	{
		if (UMaterialInstanceDynamic* Mid = InstanceOn(this, OL->OutfitComponent->GetMaterial(Index), Materials[Index].MaterialInterface))
		{
			OL->OutfitComponent->SetMaterial(Index, Mid);
		}
	}
	for (int32 Index = Materials.Num(); Index < OL->OutfitComponent->GetNumOverrideMaterials(); ++Index)
	{
		OL->OutfitComponent->SetMaterial(Index, nullptr);   // (the garment before had more: they held its textures)
	}
	Laps.At(TEXT("materials"));
	ApplyOutfitValues();
	OL->OutfitShownWorldTime = GetWorld() ? GetWorld()->GetTimeSeconds() : 0.0;
	++WardrobeRevision;
}

bool AMwhLiveFace::IsBottomComing()
{
	const FMwhOutfitLayer& Bottom = OutfitLayers[MwhWardrobe::LayerBottom];
	// (under a frozen picture nothing is seen of it; and not one that is on its way out itself: another is worn there, or none)
	const FMwhWornItem* Worn = MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, MwhWardrobe::LayerBottom);
	bool bComes = CVarOutfitTopWaits.GetValueOnGameThread() != 0 && OL->Index == MwhWardrobe::LayerTop && !bCharacterHeld && IsLayerShown(Bottom) && Bottom.WornOutfit && Worn;
	// (trousers that are pressed in are seen while they are on screen, also when others are worn already)
	const bool bTooFar = IsBottomPressedTooFar();
	bComes = bComes && (bTooFar || (Bottom.WornOutfit->bDrapes && Bottom.ShownOutfit == Bottom.WornOutfit && Worn->Item.Equals(Bottom.ShownOutfit->Name, ESearchCase::IgnoreCase)));
	if (bComes && !Bottom.bOutfitFitWanted && !Bottom.bOutfitFitRunning)
	{
		RefitInnerLayers();   // (wants one only when the bottom's last fit was made under something else: ShapeOver)
		bComes = Bottom.bOutfitFitWanted || Bottom.bOutfitFitRunning || (bTooFar && Bottom.bOutfitFitReady);
	}
	const double Now = FPlatformTime::Seconds();
	if (!bComes)
	{
		OL->OutfitWaitsSince = -1.0;
	}
	else if (OL->OutfitWaitsSince < 0.0)
	{
		OL->OutfitWaitsSince = Now;
		OL->bOutfitWaitsToGo = LayerItem().IsEmpty();
	}
	return bComes && Now - OL->OutfitWaitsSince < BottomWaitSeconds;
}

void AMwhLiveFace::EndBottomWait()
{
	if (OL->OutfitWaitsSince < 0.0)
	{
		return;
	}
	OL->OutfitWaitsSince = -1.0;
	FMwhOutfitLayer& Bottom = OutfitLayers[MwhWardrobe::LayerBottom];
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_WAIT_ENDED layer=%d picked=%ls came=%d bottom_fit_dropped=%d", OL->Index, LayerItem().IsEmpty() ? TEXT("none") : *LayerItem(), OL->bOutfitWaitsToGo ? 1 : 0, Bottom.bOutfitFitRunning ? 1 : 0);
	if (Bottom.bOutfitFitRunning)
	{
		// (shown, a skirt went in behind a hem that never came on, or out in front of one that stayed. OnOutfitFitted drops it and makes the one that is needed then: mostly none)
		++Bottom.OutfitFitSerial;
		Bottom.bOutfitFitWanted = true;
		Bottom.bOutfitOwnWanted |= Bottom.bOutfitFittingOwn;
	}
	if (!IsLayerItemWorn())
	{
		// (taken off, or another picked in its place, which may be seconds away: neither its fit nor one still being made comes on. Picked again, it is fitted again. One that is picked again before it was
		// gone keeps its fit: it still waits for its textures)
		OL->OutfitFitSerial += OL->bOutfitFitRunning ? 1 : 0;   // (OnOutfitFitted drops it)
		DropReadyFit();
	}
}

bool AMwhLiveFace::IsTakenOffUnseen() const
{
	// (after a body change the one on screen cannot be fitted any more, but OL's garment is: it comes on in that fit. Held back, a body drag kept both hidden, the figure in Clay, until the next one was fetched)
	const bool bOnlyThisFits = OL->OutfitLod0Body != BodySurfaceSerial && OL->OutfitFitInputs.IsValid() && OL->OutfitFitInputs->BodySerial == BodySurfaceSerial;
	return LayerItem().IsEmpty() && OL->ShownOutfit && OL->OutfitComponent->GetSkeletalMeshAsset() != OL->OutfitMesh && !bOnlyThisFits;
}

bool AMwhLiveFace::IsPastFitUnseen(const FMwhOutfitFitInputs* Made) const
{
	return Made && Made->BodySerial != BodySurfaceSerial && (!OL->bOutfitFitShown || OL->bOutfitHeldForDrag || IsBodyEditing());
}

float AMwhLiveFace::BottomPressCm() const
{
	const FMwhOutfitLayer& Top = OutfitLayers[MwhWardrobe::LayerTop];
	const bool bWaiting = WaitingTop(Top) != nullptr;
	const UMwhOutfit* const Over = bWaiting ? Top.WornOutfit.Get() : Top.ShownOutfit.Get();
	const bool bGone = Top.bOutfitHeldForDrag && !bWaiting && Top.ShownOutfit != Top.WornOutfit;
	if (bGone || !Over || !Over->bDrapes || !MwhWardrobe::WornOnLayer(Wardrobe, OutfitLibrary, MwhWardrobe::LayerTop))
	{
		return 0.f;
	}
	const float Mm = DrapeOrTried(Over, TEXT("SkinIn")) > 0.f ? CVarOutfitPressUnderMm.GetValueOnGameThread() : CVarOutfitPressUnderTopMm.GetValueOnGameThread();
	return 0.1f * FMath::Clamp(Mm, 0.f, 60.f);
}

bool AMwhLiveFace::IsBottomPressedTooFar() const
{
	return OutfitLayers[MwhWardrobe::LayerBottom].OutfitPressedCm > BottomPressCm() + PressedSeenCm;
}

bool AMwhLiveFace::IsPressedForAnother(const FMwhOutfitFitResult* Made) const
{
	return Made && Made->PressedMostCm > PressedSeenCm && Made->PressedMostCm > BottomPressCm() + PressedSeenCm;
}

void AMwhLiveFace::DropReadyFit()
{
	OL->bOutfitFitReady = false;
	OL->OutfitToPublish.Reset();
	OL->PendingOutfitWeights.Reset();
	OL->ReadyOutfitWeights.Reset();
	OL->PendingOutfitCloth.Reset();
	OL->OutfitFitInputs.Reset();
}

bool AMwhLiveFace::WaitsForBottom()
{
	// (trousers that are pressed in under a dress stand in the open beneath any other top that takes its place)
	const bool bBares = IsBottomPressedTooFar();
	// (a mesh that is on screen already has the fit in its buffers)
	if (!(IsLiftCut(*OL->OutfitToPublish) || bBares) || OL->OutfitComponent->GetSkeletalMeshAsset() == OL->OutfitMesh)
	{
		OL->OutfitWaitsSince = -1.0;
		return false;
	}
	return IsBottomComing();
}

bool AMwhLiveFace::GoesWithBottom()
{
	return (OL->bOutfitLiftCut || IsBottomPressedTooFar()) && IsLayerShown(*OL) && IsBottomComing();
}

void AMwhLiveFace::UpdateOutfitVisibility()
{
	if (OL->OutfitTexturesSince >= 0.0 && OL->OutfitMesh)
	{
		// the size's textures at full resolution before it shows (a flat, blurry garment otherwise), and the outfit's hidden-face
		// maps (a blurred map leaves skin through the garment's edges)
		FString NotInYet;
		int32 Waiting = RequestMeshTextures(OL->OutfitMesh, &NotInYet);
		if (OL->WornOutfit)
		{
			const TArray<UTexture*> Maps = { BodyHiddenMapOf(OL->WornOutfit, OL->WornSizeData), OL->WornOutfit->HeadHiddenFaces.Get() };
			Waiting += RequestTextures(Maps, NotInYet.IsEmpty() ? &NotInYet : nullptr);
		}
		if (Waiting > 0)
		{
			OL->OutfitTextureLastPending = NotInYet;
		}
		const double WaitedSeconds = FPlatformTime::Seconds() - OL->OutfitTexturesSince;
		if ((Waiting == 0 && WaitedSeconds * 1000.0 >= double(CVarTestTexturesMs.GetValueOnGameThread())) || WaitedSeconds > TextureWaitSeconds)
		{
			UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_TEXTURES item=%ls waited_ms=%.0f not_in=%d fetched=%d last=%ls", OL->WornOutfit ? *OL->WornOutfit->Name : TEXT("-"),
				WaitedSeconds * 1000.0, Waiting, OL->bOutfitFetching ? 1 : 0,
				OL->OutfitTextureLastPending.IsEmpty() ? TEXT("-") : *OL->OutfitTextureLastPending);
			OL->OutfitTexturesSince = -1.0;
			OL->OutfitTextureLastPending.Reset();
			// (the next garment or size, picked meanwhile, is still being fetched: its sign stays, and its failed downloads are still looked for)
			OL->bOutfitFetching = OL->bOutfitFetching && !OL->OutfitLoading.IsEmpty();
		}
	}
	FMwhLaps Laps(TEXT("show"));
	if (OL->bOutfitFitReady && OL->OutfitTexturesSince < 0.0 && OL->OutfitMesh && OL->OutfitToPublish.IsValid() && OL->OutfitToPublish->Mesh.Get() == OL->OutfitMesh
		&& !IsTakenOffUnseen() && IsOutfitClothReady(OL->PendingOutfitCloth) && !WaitsForBottom())
	{
		if (OL->OutfitComponent->GetSkeletalMeshAsset() != OL->OutfitMesh)
		{
			const FMwhStepCost Cost(TEXT("show_mesh"));
			ShowFittedOutfitMesh();
		}
		Laps.At(TEXT("mesh"));
		PublishOutfitShape();
		Laps.At(TEXT("publish"));
		if (!OL->PendingOutfitWeights.IsEmpty())
		{
			const FMwhStepCost Cost(TEXT("weights"));
			ApplyOutfitWeights(OL->PendingOutfitWeights);
			OL->PendingOutfitWeights.Reset();
			OL->ReadyOutfitWeights.Reset();
		}
		Laps.At(TEXT("weights"));
		// the fitted size's cloth, and the body's colliders and tissue given to it (MwhLiveSecondary.cpp)
		{
			const FMwhStepCost Cost(TEXT("cloth"));
			ApplyOutfitCloth();
			OL->bOutfitClothOther = OL->WornOutfit && OL->WornOutfit->bDrapes && OL->OutfitFitInputs.IsValid() && OL->OutfitFitInputs->Outer != OtherGarmentsNear(OL->OutfitFitInputs->Box, /*bOver*/ true);
			if (OL->bOutfitClothOther)
			{
				UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_CLOTH_OTHER item=%ls (its cloth is shaped under other garments than it was fitted under)", *OL->WornOutfit->Name);
			}
			if (OL->bClothStartOwed)
			{
				// (a garment whose cloth has no fit: as its assets are)
				OL->bClothStartOwed = false;
				OL->OutfitComponent->RecreateClothingActors();
			}
		}
		Laps.At(TEXT("cloth"));
		OL->OutfitComponent->MarkRenderDynamicDataDirty();
		OL->bOutfitFitReady = false;
		if (!LayerItem().IsEmpty())
		{
			// (also a wait that ran out: left standing, the garment went at once when it was taken off later. One that is taken off meanwhile keeps its time and goes in this tick)
			OL->OutfitWaitsSince = -1.0;
		}
		if (!OL->bOutfitFitShown && Algo::AnyOf(OutfitLayers, [](const FMwhOutfitLayer& L) { return L.bOutfitHeldForDrag; }))
		{
			// (the first garment on its layer, picked just before a body drag: it was not on screen to be hidden with the others, and with its fit to the new body in it stood there alone until theirs were)
			OL->bOutfitHeldForDrag = true;
		}
		OL->bOutfitFitShown = true;
		// (a body drag's hold ends with the commit's fits: EndOutfitDragHold, for all garments at once)
		if (CVarOutfitHoldTogether.GetValueOnGameThread() == 0)
		{
			OL->bOutfitHeldForDrag = false;
		}
	}
	const bool bShow = OL->ShownOutfit && OL->OutfitComponent->GetSkeletalMeshAsset() && OL->bOutfitFitShown && !OL->bOutfitHeldForDrag && !bOutfitHidden;
	if (bShow != OL->OutfitComponent->IsVisible())
	{
		OL->OutfitComponent->SetVisibility(bShow);
	}
	Laps.At(TEXT("visible"));
	UpdateCoveredUnderwear();
	Laps.At(TEXT("underwear"));
	ApplyHiddenFaces();
	Laps.At(TEXT("hidden_faces"));
}

// ---------------------------------------------------------------------------------------------------------------------
// Commits and ticks

bool AMwhLiveFace::IsSameHeadSkin(const TArray<FVector3f>& A, const TArray<FVector3f>& B) const
{
	const FSkeletalMeshRenderData* RenderData = FaceMesh ? FaceMesh->GetResourceForRendering() : nullptr;
	if (A.IsEmpty() || A.Num() != B.Num() || !RenderData || RenderData->LODRenderData.IsEmpty())
	{
		return false;
	}
	const FSkelMeshRenderSection* Head = nullptr;
	for (const FSkelMeshRenderSection& Section : RenderData->LODRenderData[0].RenderSections)
	{
		Head = !Head || Section.NumVertices > Head->NumVertices ? &Section : Head;
	}
	if (!Head || int32(Head->BaseVertexIndex + Head->NumVertices) > A.Num())
	{
		return false;
	}
	for (int32 Vertex = int32(Head->BaseVertexIndex); Vertex < int32(Head->BaseVertexIndex + Head->NumVertices); ++Vertex)
	{
		if (!A[Vertex].Equals(B[Vertex], 1.0e-4f))
		{
			return false;
		}
	}
	return true;
}

float AMwhLiveFace::RootsMovedCm(const UMwhHairSimAsset& Asset) const
{
	if (WardrobeFace.IsEmpty() || !FaceLods.IsValidIndex(0) || FaceLods[0].Num() != WardrobeFace.Num())
	{
		return TNumericLimits<float>::Max();
	}
	float Largest = 0.f;
	for (const FMwhHairSimGroup& Group : Asset.Groups)
	{
		for (const FIntVector& Triangle : Group.TriangleVertices)
		{
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				const int32 Vertex = Asset.TrackedVertices.IsValidIndex(Triangle[Corner]) ? Asset.TrackedVertices[Triangle[Corner]] : INDEX_NONE;
				if (WardrobeFace.IsValidIndex(Vertex))
				{
					Largest = FMath::Max(Largest, FVector3f::DistSquared(WardrobeFace[Vertex], FaceLods[0][Vertex]));
				}
			}
		}
	}
	return FMath::Sqrt(Largest);
}

void AMwhLiveFace::OnWardrobeCommit(bool bBody)
{
	if (bEarlyShapeStays)
	{
		// (EndEarly: the same vertices as on screen: the hair is bound to them and at rest, a restart of its simulation would show)
		bEarlyShapeStays = false;
		WardrobeFace = FaceLods.IsValidIndex(0) ? FaceLods[0] : WardrobeFace;
		OutfitFaceRevision = HasWorkInFlight() ? OutfitFaceRevision : OwnFaceRevision;
		return;
	}
	if (bBody || !CVarFollowMovesOnly.GetValueOnGameThread())
	{
		WardrobeFace.Reset();   // (everything follows: a body edit moves the head and what is worn under it)
	}
	if (bBody)
	{
		// (a garment prepared for the body before: a wear picks the size for this one, TickPrepared)
		for (TPair<FString, FPreparedItem>& Pair : PreparedItems)
		{
			Pair.Value.bSizeWanted |= Pair.Value.Size != INDEX_NONE;
		}
	}
	// a face edit that left the head's skin where the last commit had it: the grooms, their simulation and the garments' samples have nothing to follow
	const bool bHeadMoved = !FaceLods.IsValidIndex(0) || !IsSameHeadSkin(WardrobeFace, FaceLods[0]);
	if (bHeadMoved)
	{
		// the grooms' bindings take the committed face's normals (TickWardrobe)
		++GroomBindShape;
		RebindGrooms();
		// the simulated grooms on the committed face and body: its shape and reference pose (followed during the edit already), and a
		// restart from the kinematic pose, as a groom bound again starts its simulation again (where its roots moved: a nose or a lip leaves the scalp as it is)
		RefreshHairSims(/*bShape*/ true, /*bPose*/ true, /*bReset*/ true);
	}
	if (FaceLods.IsValidIndex(0))
	{
		WardrobeFace = FaceLods[0];
	}
	// (the Teeth panel's smile is no other face: it moves the skin under the chin, and the clothes were fitted anew when the panel opened and once more when it closed. An Undo, a Redo or a slider's
	// commit that lands while the panel is open is one: its number is another. The number is counted when an edit is queued, so it is kept only once nothing more is on its way)
	const bool bSmileAlone = Look.HeadModelSettings.Teeth.EnableShowTeethExpression && (!bHeadMoved || OwnFaceRevision == OutfitFaceRevision);
	OutfitFaceRevision = HasWorkInFlight() ? OutfitFaceRevision : OwnFaceRevision;
	// (from the skin out: a garment over another is fitted once that one is, IsOutfitFitHeld)
	for (const int32 Layer : MwhWardrobe::LayersFromSkinOut)
	{
		FScopedOutfitLayer Scope(*this, Layer);
		if (!OL->PickedOutfit())
		{
			continue;
		}
		const bool bRefitSame = CVarOutfitRefitSame.GetValueOnGameThread() != 0;
		if (bRefitSame)
		{
			OL->OutfitFitInputs.Reset();
		}
		// a body edit can change the size the Creator picks; any commit can move the samples (a fit that would come out the same is not made: OutfitRefitNeed)
		if (bBody || OL->bOutfitPickWanted)
		{
			UpdateOutfitRefPose();
			PickOutfitSizeForBody();
		}
		// (a head that is where the last commit left it: a fit that started during a drag that came to nothing was still made for the face of that drag)
		else if (!bSmileAlone && (bHeadMoved || bRefitSame || OutfitRefitNeed() != EMwhOutfitRefit::None))
		{
			LaunchOutfitFit();
		}
	}
}

void AMwhLiveFace::TickWardrobe()
{
	const FMwhStepCost Cost(TEXT("tick_wardrobe"), 8.0);
	if (bOutfitPosesRead && OutfitPosesTask.IsValid() && OutfitPosesTask.IsCompleted())
	{
		TakeOutfitPoses();   // (read again after a failure: no fit waits for that)
	}
	// each garment's fetch, fit, textures and drag hold (TickOutfitLayer), then the grooms
	ForEachOutfitLayer([this](int32) { TickOutfitLayer(); });
	if (BodySurfaceOrder.IsValid() && !Algo::AnyOf(OutfitLayers, [](const FMwhOutfitLayer& L) { return L.bOutfitFitRunning || L.bOutfitFitWanted; }))
	{
		BodySurfaceOrder.Reset();
	}
	MwhMesh::TickRetiredSkinWeights();
	{
		// (a top that waited for the bottom under it: in the frame that one's fit came in)
		FScopedOutfitLayer Scope(*this, MwhWardrobe::LayerTop);
		if (OL->OutfitWaitsSince >= 0.0 && OL->bOutfitFitReady && OL->OutfitTexturesSince < 0.0 && OL->OutfitToPublish.IsValid() && !IsTakenOffUnseen() && !WaitsForBottom())
		{
			OL->ClothOrders = MAX_int32;   // (a top that hangs: its cloth for the bottom as it is now is made here, not some frames after the bottom is on, IsOutfitClothReady)
			UpdateOutfitVisibility();
		}
	}
	EndOutfitDragHold();
	TickWebPrefetch();
	TickPrepared();
	ForEachOutfitLayer([this](int32) { TickOutfitWanted(); });
	TickGroomsWanted();
	LogOnScreen();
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
		MwhHairBuffers::Tick(GetWorld(), Grooms, FaceComponent);
	}
	for (int32 Slot = 0; Slot < GroomSlots.Num(); ++Slot)
	{
		FGroomSlotState& State = GroomSlots[Slot];
		if (State.AtlasesSince >= 0.0 || (State.GuidesRead.IsValid() && State.GuidesRead->Item == State.InFlight))
		{
			ApplyGroom(Slot);   // (a style that comes on as cards, once its atlases are in; a simulated one, once its guides are)
		}
		else if (State.GuidesRead.IsValid() && State.GuidesRead->Request.IsCompleted())
		{
			State.GuidesRead.Reset();   // (picked over: its groom is let go)
		}
		State.GuidesOver.RemoveAll([](const TSharedPtr<FMwhGuidesRead>& Read) { return Read->Request.IsCompleted(); });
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
	// the Creator shows the skin in its Clay material while the body is dragged with an outfit on (the outfit hidden meanwhile)
	bool bAnyHeld = false;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		bAnyHeld |= L.bOutfitHeldForDrag && L.WornOutfit != nullptr;
	}
	SetClayForDrag(bAnyHeld || bClayPreview);
	if (BodyAppearance)
	{
		BodyAppearance->ApplyDebug();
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
	(void)WorldTime;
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
}

void AMwhLiveFace::EndOutfitDragHold()
{
	// (a drag's commit is queued when the drag ends: until it is in, a fit is one to the body before it)
	if (IsBodyChanging() || BodyCommitsInFlight > 0)
	{
		return;
	}
	// They come back with the first fit each has to the new body. The fits after it, of the garments under one that has moved, only settle them to each
	// other: with three garments they took another 0.75 s, and the figure stood undressed for 3 s after each slider
	const bool bAllFits = CVarOutfitBackAfterAllFits.GetValueOnGameThread() != 0;
	// (but a hanging bottom under a top whose lift over it was stopped: once it is fitted behind that one's hem, WaitsForBottom)
	const FMwhOutfitLayer& Top = OutfitLayers[MwhWardrobe::LayerTop];
	const bool bBehindTop = CVarOutfitTopWaits.GetValueOnGameThread() != 0 && Top.WornOutfit && Top.bOutfitLiftCut;
	// (and trousers that are pressed in under a dress that was taken off meanwhile, or that another top took the place of: once they are fitted without it. That fit is asked for here when none is
	// owed: the new top's size came in after theirs was made, and its textures are still on their way)
	const bool bBares = CVarOutfitTopWaits.GetValueOnGameThread() != 0 && IsBottomPressedTooFar();
	if (FMwhOutfitLayer& Bottom = OutfitLayers[MwhWardrobe::LayerBottom]; bBares && Bottom.bOutfitHeldForDrag && Bottom.WornOutfit && !Bottom.bOutfitFitRunning && !Bottom.bOutfitFitReady)
	{
		Bottom.bOutfitFitWanted = true;
	}
	if (Algo::AnyOf(OutfitLayers, [this, bAllFits, bBehindTop, bBares](const FMwhOutfitLayer& L)
		{
			const bool bFitted = L.OutfitFitInputs.IsValid() && L.OutfitFitInputs->BodySerial == BodySurfaceSerial
				&& !(L.Index == MwhWardrobe::LayerBottom && ((bBehindTop && L.WornOutfit && L.WornOutfit->bDrapes) || bBares));
			return L.WornOutfit && (L.bOutfitFitRunning || L.bOutfitFitWanted) && (bAllFits || !bFitted);
		}))
	{
		return;
	}
	ForEachOutfitLayer([this](int32)
		{
			// (a fit from before the commit says nothing: BodySurfaceSerial. A garment whose new size is still fetched comes when it is in)
			if (OL->bOutfitHeldForDrag && OL->OutfitFitInputs.IsValid() && OL->OutfitFitInputs->BodySerial == BodySurfaceSerial && !OL->bOutfitFitReady && OL->OutfitTexturesSince < 0.0)
			{
				OL->bOutfitHeldForDrag = false;
				UpdateOutfitVisibility();
			}
		});
}

void AMwhLiveFace::TickOutfitLayer()
{
	// A fit to the body before a change, of a garment nobody sees: the next one is made at once, or when the body holds still. Taken, it had its cloth made for it, up to four times in the first frames of
	// a body drag; and a first garment picked just before the drag came on in it afterwards, in the shape for the body before
	// (nor trousers pressed in under a dress that was taken off, or that another top took the place of, while they were fitted)
	if (const bool bPast = OL->bOutfitFitReady && IsPastFitUnseen(OL->OutfitFitInputs.Get()); bPast || (OL->bOutfitFitReady && IsPressedForAnother(OL->OutfitToPublish.Get())))
	{
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_FIT_PAST item=%ls ready=1 (made for %ls)", OL->WornOutfit ? *OL->WornOutfit->Name : TEXT("-"), bPast ? TEXT("the body before a change") : TEXT("another top"));
		DropReadyFit();
		OL->OutfitWaitsSince = OL->bOutfitWaitsToGo ? OL->OutfitWaitsSince : -1.0;
		OL->bOutfitFitWanted = true;
		OL->bOutfitOwnWanted |= bPast || !OL->bOutfitFitShown;
	}
	if (OL->bOutfitFitRunning && OL->OutfitFitTask.IsValid() && OL->OutfitFitTask.IsCompleted())
	{
		const TSharedPtr<FMwhOutfitFitResult>& Made = OL->OutfitFitTask.GetResult();
		const bool bTaken = Made.IsValid() && Made->Serial == OL->OutfitFitSerial;
		if (const bool bPast = bTaken && IsPastFitUnseen(Made->Inputs.Get()); bPast || (bTaken && IsPressedForAnother(Made.Get())))
		{
			UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_FIT_PAST item=%ls ready=0 (made for %ls)", OL->WornOutfit ? *OL->WornOutfit->Name : TEXT("-"), bPast ? TEXT("the body before a change") : TEXT("another top"));
			++OL->OutfitFitSerial;   // (OnOutfitFitted drops it)
			OL->bOutfitFitWanted = true;
			OL->bOutfitOwnWanted |= bPast || OL->bOutfitFittingOwn;
		}
	}
	if (OL->OutfitReadTask.IsValid() && OL->OutfitReadTask.IsCompleted() && (!OutfitPosesTask.IsValid() || OutfitPosesTask.IsCompleted()) && TakeWearTurn())
	{
		TakeOutfitRead();
	}
	if (OL->bOutfitFitAfterHold && !bCharacterHeld)
	{
		// (the picture lives again: a garment whose successor is still not on follows the body now)
		OL->bOutfitFitAfterHold = false;
		if (OL->WornOutfit && !OL->WornOutfit->Name.Equals(LayerItem(), ESearchCase::IgnoreCase))
		{
			LaunchOutfitFit();
		}
	}
	if (OL->bOutfitFitWanted && !OL->bOutfitFitRunning && !IsOutfitFitHeld(OL->bOutfitOwnWanted) && TakeWearTurn())
	{
		// (asked for by another layer's new fit, RefitOuterLayers, RefitInnerLayers, or held back for one)
		LaunchOutfitFit();
	}
	// (a fit that will be shown waits until its cloth is made too: its shape goes into the mesh's buffers as it is taken, and the mesh may be on screen)
	auto IsFitWhole = [this]()
	{
		const TSharedPtr<FMwhOutfitFitResult>& Fit = OL->OutfitFitTask.GetResult();
		const bool bTaken = Fit.IsValid() && Fit->bOk && Fit->Serial == OL->OutfitFitSerial && Fit->Size == OL->OutfitSize && OL->WornOutfit && OL->OutfitMesh && Fit->Mesh.Get() == OL->OutfitMesh;
		return !bTaken || IsOutfitClothReady(Fit->Cloth);
	};
	if (OL->bOutfitFitRunning && OL->OutfitFitTask.IsValid() && OL->OutfitFitTask.IsCompleted() && IsFitWhole() && TakeWearTurn())
	{
		TSharedPtr<FMwhOutfitFitResult> Result = OL->OutfitFitTask.GetResult();
		OL->OutfitFitTask = {};
		OnOutfitFitted(Result);
	}
	if (OL->bOutfitCorrectiveRunning && OL->OutfitCorrectiveTask.IsValid() && OL->OutfitCorrectiveTask.IsCompleted())
	{
		TSharedPtr<FMwhOutfitCorrectiveResult> Result = OL->OutfitCorrectiveTask.GetResult();
		OL->OutfitCorrectiveTask = {};
		OnOutfitCorrectives(Result);
	}
	if (OL->bOutfitPickWanted && CanPickOutfitSize())
	{
		PickOutfitSizeForBody();
	}
	else if (OL->bOutfitPickWanted && BodyStatus == EBodyStatus::Failed)
	{
		// the outfit needs the body, which could not load: the pick is dropped (picking the outfit again tries the body again)
		OL->bOutfitPickWanted = false;
		const FString Outfit = LayerItem();
		UE_LOGF(LogMwhWardrobe, Error, "UE_RUN MWH_OUTFIT_FAILED item=%ls (the body could not load: %ls)", *Outfit, *BodyStatusText);
		const FMwhWornItem* Worn = LayerWorn();
		FWardrobeFailure Failure;
		Failure.Slot = MwhLiveOutfitSlot(OL->Index);
		Failure.Wanted = Worn ? *Worn : FMwhWornItem();
		Failure.Label = FString::Printf(TEXT("the outfit \"%s\""), *MwhWardrobe::OutfitLabel(OutfitLibrary, Outfit));
		AddWardrobeFailure(MoveTemp(Failure), TEXT("The outfit could not be fitted because the body did not load. Check your connection, then press Retry."));
		RestoreLayerBefore(Outfit);
	}
	// (all that shows a garment comes before the drag's hold: a first one whose textures came in during a body drag stood over the clay for a frame)
	if (OL->OutfitTexturesSince >= 0.0)
	{
		UpdateOutfitVisibility();
	}
	// (a top that waits for the bottom under it takes no turn: TickWardrobe shows it)
	else if (OL->bOutfitFitReady && OL->OutfitWaitsSince < 0.0 && !IsTakenOffUnseen() && IsOutfitClothReady(OL->PendingOutfitCloth) && TakeWearTurn())
	{
		UpdateOutfitVisibility();   // (its textures came first and its cloth had to be made again, or it was taken off before it came on and picked again: one without cloth too)
	}
	else if (!OL->bOutfitFitReady && !OL->bOutfitFitRunning)
	{
		DropOutfitCloth();   // (of a garment that was taken off, or that another replaced)
	}
	// the Creator hides the outfit while the body is dragged and shows the skin in its Clay material meanwhile
	// (FMetaHumanCharacterClothVisibilityBase::UpdateClothVisibility); both come back with the commit's fit
	// (and a top that waits for the bottom: that one is hidden in this tick, which ends the wait, and the top stood alone over the clay for a frame)
	if (IsBodyEditing() && !OL->bOutfitHeldForDrag && (OL->OutfitComponent->IsVisible() || (OL->OutfitWaitsSince >= 0.0 && OL->bOutfitFitReady)))
	{
		OL->bOutfitHeldForDrag = true;
		UpdateOutfitVisibility();
	}
	else if (OL->bOutfitHeldForDrag && !IsBodyEditing() && !HasWorkInFlight() && BodyCommitsInFlight == 0 && !IsOutfitFitting() && !OL->bOutfitPickWanted
		&& OL->OutfitLoading.IsEmpty() && !OL->bOutfitFitReady && OL->OutfitTexturesSince < 0.0 && !(OL->Index == MwhWardrobe::LayerBottom && CVarOutfitTopWaits.GetValueOnGameThread() != 0 && IsBottomPressedTooFar()))
	{
		// (not trousers that are pressed in for a dress that is gone: EndOutfitDragHold asks for their fit without it)
		// (a drag that changed nothing the outfit follows: no body work queued or running, no fit to wait for; a drag's commit
		// is queued when the drag ends, so until it has run the outfit would show its fit to the body before the drag)
		OL->bOutfitHeldForDrag = false;
		UpdateOutfitVisibility();
	}
	if (OL->OutfitShownWorldTime >= 0.0 && OL->OutfitFirstFrameMs < 0.0 && OL->OutfitComponent->IsVisible()
		&& OL->OutfitComponent->GetLastRenderTimeOnScreen() > OL->OutfitShownWorldTime)
	{
		OL->OutfitFirstFrameMs = (FPlatformTime::Seconds() - OL->OutfitRequestedAt) * 1000.0;
		OL->OutfitShownWorldTime = -1.0;
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_SHOWN item=%ls size=%ls load_ms=%.0f first_frame_ms=%.0f %ls", OL->ShownOutfit ? *OL->ShownOutfit->Name : TEXT("-"),
			*GetOutfitSizeName(OL->Index), OL->OutfitLoadMs, OL->OutfitFirstFrameMs, *MemoryLine());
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
	ForEachOutfitLayer([this, Now](int32) { TickOutfitPrefetch(Now); });
}

void AMwhLiveFace::TickOutfitPrefetch(double Now)
{
	using MwhWebPrefetch::EState;
	if (!OL->OutfitPrefetch)
	{
		return;
	}
	const MwhWebPrefetch::FStatus S = MwhWebPrefetch::Get(OL->OutfitPrefetch);
	OL->OutfitPrefetchLoaded = S.Loaded;
	OL->OutfitPrefetchTotal = S.Total;
	if (OL->bOutfitPrefetching)
	{
		if (S.State == EState::Done || S.State == EState::Nothing)
		{
			OL->bOutfitPrefetching = false;
			UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_OUTFIT_PREFETCHED item=%ls bytes=%lld ms=%.0f", *OL->OutfitLoading, S.Total, (Now - OL->OutfitRequestedAt) * 1000.0);
			OL->OutfitSizeLoading != INDEX_NONE ? StartOutfitSizeLoad(OL->OutfitSizeLoading) : StartOutfitAssetLoad();
		}
		else if (S.State == EState::Failed || S.Quiet > PrefetchQuietSeconds)
		{
			UE_LOGF(LogMwhWardrobe, Warning, "UE_RUN MWH_OUTFIT_PREFETCH_FAILED item=%ls loaded=%lld total=%lld quiet_s=%.0f", *OL->OutfitLoading, S.Loaded, S.Total, S.Quiet);
			DropOutfitPrefetch(true);
			OL->OutfitSizeLoading = INDEX_NONE;
			OL->bOutfitPickQueued = false;
			OnOutfitFailed(S.State == EState::Failed ? TEXT("its download failed") : TEXT("its download stopped"));
		}
		return;
	}
	if (OL->bOutfitFetching && !OL->OutfitLoading.IsEmpty() && S.Failures > OL->OutfitFailuresAtLoad)
	{
		if (OL->OutfitStalledSince < 0.0)
		{
			OL->OutfitStalledSince = Now;
		}
		else if (Now - OL->OutfitStalledSince > StalledFetchSeconds)
		{
			UE_LOGF(LogMwhWardrobe, Warning, "UE_RUN MWH_OUTFIT_STALLED item=%ls fetch_s=%.1f failed_downloads=%d", *OL->OutfitLoading, Now - OL->OutfitRequestedAt,
				S.Failures - OL->OutfitFailuresAtLoad);
			CancelLoad(OL->OutfitLoad);
			OL->OutfitStalledSince = -1.0;
			OL->OutfitSizeLoading = INDEX_NONE;
			if (OL->bOutfitPickQueued)
			{
				LoadOutfit();   // (what stalled is not wanted any more: the pick that waited for it starts now, it did not fail)
				return;
			}
			OL->OutfitRetries = 1;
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
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (!L.OutfitLoading.IsEmpty() && L.bOutfitFetching)
		{
			OutLoaded += L.OutfitPrefetchLoaded;
			OutTotal += L.OutfitPrefetchTotal;
		}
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
	bool bOutfitWaitsForBody = false;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		bOutfitWaitsForBody |= L.bOutfitPickWanted;
		if (!L.OutfitLoading.IsEmpty() && L.bOutfitFetching)
		{
			if (!OutLine)
			{
				return true;
			}
			// (the garment, or the garment and a size of it: "<item> <size>")
			FString Item = L.OutfitLoading, Size;
			L.OutfitLoading.Split(TEXT(" "), &Item, &Size);
			const FString Name = MwhWardrobe::OutfitLabel(OutfitLibrary, Item);
			Names.Add({ OutfitPrefetchPriority, Size.IsEmpty() ? FString::Printf(TEXT("the %s"), *Name) : FString::Printf(TEXT("the %s, size %s"), *Name, *Size) });
		}
	}
	if (BodyStatus == EBodyStatus::Loading)
	{
		if (!OutLine)
		{
			return true;
		}
		Names.Add({ BodyPrefetchPriority, bOutfitWaitsForBody ? FString(TEXT("the body for the outfit")) : FString(TEXT("the MetaHuman body (first use only)")) });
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
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (L.OutfitTexturesSince >= 0.0 && L.bOutfitFetching)
		{
			if (OutLine)
			{
				*OutLine = L.WornOutfit ? FString::Printf(TEXT("Loading the textures of the %s"), *MwhWardrobe::OutfitLabel(OutfitLibrary, L.WornOutfit->Name))
					: FString(TEXT("Loading the outfit's textures"));
			}
			return true;
		}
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
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (!L.OutfitLoading.IsEmpty() && L.bOutfitFetching)
		{
			Take(L.OutfitRequestedAt);
		}
	}
	if (BodyStatus == EBodyStatus::Loading)
	{
		Take(BodyLoadStart);
	}
	if (Since >= 0.0)
	{
		return FPlatformTime::Seconds() - Since;
	}
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (L.bOutfitFetching && L.OutfitTexturesSince >= 0.0)
		{
			return FPlatformTime::Seconds() - L.OutfitRequestedAt;
		}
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
		// (the scalp hair's groomed shape is carried by the head bone; a beard's and the brows' by their own roots on the face's moving skin)
		Sim->SetGoalFromRoot(Slot != int32(EMwhGroomSlot::Hair));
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
	const bool bFace = bShape && FaceLods.IsValidIndex(0) && !FaceLods[0].IsEmpty();
	// (the face's skin the hair meets moved with it: counted without such a groom too, or one worn again would keep the spheres of the face as it was: HairFaceSpheres)
	// (a commit's call, bReset, brings no new points: ApplyUpdate counted them when it wrote them, and the hair's spheres would be chosen twice for one face)
	if (bFace && !bReset)
	{
		++FaceSkinSerial;
	}
	int32 Restarted = 0, Kept = 0;
	float MovedCm = 0.f;
	for (UMwhHairSimComponent* Sim : HairSimComponents)
	{
		if (!Sim || !Sim->GetGroom())
		{
			continue;
		}
		if (bFace)
		{
			Sim->SetTargetRestPositions(FaceLods[0]);
		}
		if (bPose)
		{
			Sim->RefreshTargetReferencePose();
		}
		// (mwh.Hair.RestartCm, or without a last commit to compare with: hair whose roots stay follows the new shape as it does during a drag. Opening the Teeth tool
		// opens the mouth, which moves the roots by 0.13 to 0.64 mm: long hair fell anew each time)
		const float RootsCm = bReset && Sim->GetSimAsset() ? RootsMovedCm(*Sim->GetSimAsset()) : 0.f;
		MovedCm = FMath::Max(MovedCm, RootsCm);
		if (bReset && (!Sim->GetSimAsset() || RootsCm > CVarRestartCm.GetValueOnGameThread()))
		{
			Sim->ResetSimulation();
			++Restarted;
		}
		else if (bReset)
		{
			++Kept;
		}
	}
	if (Restarted + Kept > 0)
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_HAIR_RESTART restarted=%d kept=%d roots_moved_cm=%.3f"), Restarted, Kept, FMath::Min(MovedCm, 999.f)));
	}
	if (bReset && !UsesHairSimPlugin())
	{
		// Epic's solver (natively): a committed edit restarts it from the rest guides too, as the Creator does (it rebuilds the
		// grooms' bindings on every commit and their solvers start again); left running, it flung the long hair about for half a
		// second after a body commit moved the head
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
	double Seconds = 0.0;
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		Seconds = FMath::Max(Seconds, L.bOutfitFitRunning ? FPlatformTime::Seconds() - L.OutfitFitStartedAt : 0.0);
	}
	return Seconds;
}

bool AMwhLiveFace::IsOutfitFitting() const
{
	// (a layer with no garment owes no fit: a task of a garment taken off ends by itself and is dropped. A size that is in and being read is fitted next: a character's hold
	// ended on a coat that took longer to read than the hold waits after the last fit)
	return Algo::AnyOf(OutfitLayers, [](const FMwhOutfitLayer& L)
		{
			return (L.WornOutfit && (L.bOutfitFitRunning || L.bOutfitFitWanted)) || (L.OutfitReadTask.IsValid() && L.OutfitSizeLoading != INDEX_NONE);
		});
}

bool AMwhLiveFace::IsOutfitPending() const
{
	return IsOutfitFitting() || Algo::AnyOf(OutfitLayers, [this](const FMwhOutfitLayer& L)
		{
			return !L.OutfitLoading.IsEmpty() || (L.bOutfitPickWanted && CanPickOutfitSize()) || L.bOutfitFitReady || (L.WornOutfit && L.OutfitTexturesSince >= 0.0);
		});
}

FString AMwhLiveFace::GetOutfitSizeName(int32 Layer) const
{
	const FMwhOutfitLayer* L = Layer >= 0 && Layer < MwhWardrobe::NumOutfitLayers ? &OutfitLayers[Layer] : nullptr;
	return L && !L->NextOutfit && L->WornOutfit && L->WornOutfit->Sizes.IsValidIndex(L->OutfitSize) ? L->WornOutfit->Sizes[L->OutfitSize].Name : FString();
}

FString AMwhLiveFace::FittedSizeName() const
{
	return OL->WornOutfit && OL->WornOutfit->Sizes.IsValidIndex(OL->OutfitSize) ? OL->WornOutfit->Sizes[OL->OutfitSize].Name : FString();
}

TArray<FString> AMwhLiveFace::GetOutfitSizeNames(int32 Layer) const
{
	TArray<FString> Names;
	const FMwhOutfitLayer* L = Layer >= 0 && Layer < MwhWardrobe::NumOutfitLayers ? &OutfitLayers[Layer] : nullptr;
	if (const UMwhOutfit* Outfit = L ? L->PickedOutfit() : nullptr)
	{
		for (const FMwhOutfitSize& S : Outfit->Sizes)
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
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (L.ShownOutfit)
		{
			for (const UTexture2D* T : { L.ShownBodyHiddenFaces.Get(), L.ShownOutfit->HeadHiddenFaces.Get() })
			{
				if (T)
				{
					UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_HIDDEN_FACES tag=%ls layer=%d texture=%ls size=%dx%d mips=%d resident_mips=%d forced=%d", *Tag, L.Index, *T->GetName(),
						T->GetSizeX(), T->GetSizeY(), T->GetNumMips(), T->GetNumResidentMips(), T->bForceMiplevelsToBeResident ? 1 : 0);
				}
			}
		}
	}
	// (what is worn, in the order worn: the garments and the Sports Set)
	FString Worn;
	for (const FMwhWornItem& W : Wardrobe.Outfits)
	{
		Worn += (Worn.IsEmpty() ? TEXT("") : TEXT("+")) + W.Item;
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_WARDROBE tag=%s outfits=%s"), *Tag, Worn.IsEmpty() ? TEXT("none") : *Worn));
	// per layer (the top's first, as the line before cycle 6 had the one outfit)
	for (const FMwhOutfitLayer& L : OutfitLayers)
	{
		if (L.Index > 0 && !L.ShownOutfit && !L.PickedOutfit())
		{
			continue;
		}
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_WARDROBE tag=%ls outfit=%ls size=%ls visible=%d lod0_vertices=%d fits=%d fit_med_ms=%.1f fit_max_ms=%.1f load_ms=%.0f first_frame_ms=%.0f relaxed=%d weights=%d rebinds=%d rebind_med_ms=%.2f rebind_max_ms=%.2f eyelash_cards=%.0f layer=%d %ls",
			*Tag, L.ShownOutfit ? *L.ShownOutfit->Name : TEXT("none"), *GetOutfitSizeName(L.Index), L.OutfitComponent->IsVisible() ? 1 : 0, L.OutfitLod0.Num(), L.OutfitFitMs.Num(),
			Median(L.OutfitFitMs), MaxOf(L.OutfitFitMs), L.OutfitLoadMs, L.OutfitFirstFrameMs, L.OutfitRelaxed, L.bOutfitWeightsTransferred ? 1 : 0,
			RebindMs.Num(), Median(RebindMs), MaxOf(RebindMs), Appearance ? Appearance->GetEyelashCardOpacity() : -1.f, L.Index, *MemoryLine());
	}
}

namespace
{
	TAutoConsoleVariable<int32> CVarOutfitFloorLift(TEXT("mwh.Outfit.FloorLift"), 1,
		TEXT("1: the character stands raised by as far as what it wears goes under its soles (a legacy shoe's sole: 1.4 to 2.6 cm), so the shoes stand on the floor "
			"(AMwhLiveFace::UpdateFloorLift); 0: the bare feet's floor, the soles in it"));
}

void AMwhLiveFace::UpdateFloorLift()
{
	// the lowest point of the garments on screen (each found once per fit), against the body's own
	float Lowest = FLT_MAX;
	if (CVarOutfitFloorLift.GetValueOnGameThread() != 0 && !IsOutfitHidden() && !BodyLod0.IsEmpty())
	{
		for (FMwhOutfitLayer& L : OutfitLayers)
		{
			// (shown, and fitted to this body: the fit's rest shape, the body's space; a garment hidden for a body drag keeps its place in this)
			if (!L.ShownOutfit || !L.OutfitComponent || !L.OutfitComponent->GetSkeletalMeshAsset() || L.OutfitLod0.IsEmpty())
			{
				continue;
			}
			if (L.OutfitLod0MinZSerial != L.OutfitLod0Serial)
			{
				L.OutfitLod0MinZSerial = L.OutfitLod0Serial;
				L.OutfitLod0MinZ = FLT_MAX;
				for (const FVector3f& P : L.OutfitLod0)
				{
					L.OutfitLod0MinZ = FMath::Min(L.OutfitLod0MinZ, P.Z);
				}
			}
			Lowest = FMath::Min(Lowest, L.OutfitLod0MinZ);
		}
	}
	// (no more than 8 cm: a sole, not a fault of a fit)
	const float Wanted = Lowest < FLT_MAX ? FMath::Clamp(BodyLod0MinZ - Lowest, 0.f, 8.f) : 0.f;
	if (FMath::Abs(Wanted - FloorLiftCm) < 0.01f)
	{
		return;
	}
	const float Step = Wanted - FloorLiftCm;
	FloorLiftCm = Wanted;
	SetActorLocation(BaseActorLocation + FVector(0.0, 0.0, double(Wanted)));
	// (the body moved as a whole: the tissue and the cloth take the new place at rest)
	if (FMath::Abs(Step) > 0.2f)
	{
		NoteBodyPoseSet(/*bCloth*/ true);
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_FLOOR_LIFT cm=%.2f body_min_cm=%.2f worn_min_cm=%.2f"), Wanted, BodyLod0MinZ, Lowest < FLT_MAX ? Lowest : 0.f));
}

static TAutoConsoleVariable<int32> CVarAnimSoles(TEXT("mwh.Anim.Soles"), 1,
	TEXT("1: the feet stay out of the floor in every clip: the body is raised by what both feet (or the one that carries it) are under it, a leg bends for the rest, and the toes bend up at the ball "
		"(FMwhAnimInstanceProxy::StandOnFloor); 0: the feet as the clip has them, toes and ball in the floor at the push-off of a step"));

TSharedPtr<const FMwhSoles, ESPMode::ThreadSafe> AMwhLiveFace::GetSoles()
{
	if (CVarAnimSoles.GetValueOnGameThread() == 0 || !BodyComponent || !BodyComponent->GetSkeletalMeshAsset() || BodyLod0.IsEmpty())
	{
		return nullptr;
	}
	const TArray<FMatrix44f>& Inverse = BodyComponent->GetSkeletalMeshAsset()->GetRefBasesInvMatrix();
	const FSkelMeshRefPoseOverride* Override = BodyComponent->GetRefPoseOverride().Get();
	FMatrix44f Now[4];
	int32 At = 0;
	for (const TCHAR* Name : { TEXT("foot_l"), TEXT("ball_l"), TEXT("foot_r"), TEXT("ball_r") })
	{
		const int32 Bone = BodyComponent->GetBoneIndex(FName(Name));
		if (Bone == INDEX_NONE || !Inverse.IsValidIndex(Bone))
		{
			return nullptr;
		}
		Now[At++] = Override && Override->RefBasesInvMatrix.IsValidIndex(Bone) ? Override->RefBasesInvMatrix[Bone] : Inverse[Bone];
	}
	bool bSame = Soles.IsValid() && SolesSerial == BodySurfaceSerial && SolesLiftCm == FloorLiftCm;
	for (int32 Index = 0; Index < 4 && bSame; ++Index)
	{
		bSame = SolesInverse[Index] == Now[Index];
	}
	if (bSame)
	{
		return Soles;
	}
	TSharedPtr<FMwhSoles, ESPMode::ThreadSafe> New = MakeShared<FMwhSoles, ESPMode::ThreadSafe>();
	// (what it wears on its feet reaches this far under the bare soles, and the character stands raised by it: UpdateFloorLift)
	New->FloorZ = BodyLod0MinZ - FloorLiftCm;
	for (int32 Side = 0; Side < 2; ++Side)
	{
		const FVector3f Ankle = Now[Side * 2].Inverse().GetOrigin(), Ball = Now[Side * 2 + 1].Inverse().GetOrigin();
		const FVector3f Along = (Ball - Ankle).GetSafeNormal2D();
		const FVector3f Across = FVector3f::CrossProduct(FVector3f::UpVector, Along);
		New->ToeAxis[Side] = FVector(Now[Side * 2 + 1].TransformVector(-Across)).GetSafeNormal();
		// (the lowest vertex in every 2 cm from heel to toe, on the inner and the outer half)
		constexpr int32 Steps = 24;
		constexpr float StepCm = 2.f, BackCm = 24.f, ToesFromCm = 1.5f;
		int32 Lowest[Steps * 2];
		for (int32& L : Lowest)
		{
			L = INDEX_NONE;
		}
		for (int32 V = 0; V < BodyLod0.Num(); ++V)
		{
			const FVector3f& P = BodyLod0[V];
			if (P.Z > BodyLod0MinZ + 2.5f || P.X * Ankle.X <= 0.f)
			{
				continue;
			}
			const int32 Step = FMath::FloorToInt32((FVector3f::DotProduct(P - Ball, Along) - ToesFromCm + BackCm) / StepCm);
			if (Step >= 0 && Step < Steps)
			{
				int32& L = Lowest[Step * 2 + (FVector3f::DotProduct(P - Ball, Across) > 0.f ? 1 : 0)];
				L = L == INDEX_NONE || P.Z < BodyLod0[L].Z ? V : L;
			}
		}
		for (int32 Index = 0; Index < Steps * 2; ++Index)
		{
			if (Lowest[Index] != INDEX_NONE)
			{
				const bool bToes = (Index / 2) * StepCm >= BackCm;
				const FVector3f P = BodyLod0[Lowest[Index]] - FVector3f(0.f, 0.f, FloorLiftCm);
				(bToes ? New->Toes : New->Foot)[Side].Add(FVector(Now[Side * 2 + (bToes ? 1 : 0)].TransformPosition(P)));
			}
		}
	}
	for (int32 Index = 0; Index < 4; ++Index)
	{
		SolesInverse[Index] = Now[Index];
	}
	SolesSerial = BodySurfaceSerial;
	SolesLiftCm = FloorLiftCm;
	Soles = New;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_SOLES_FOUND foot=%d/%d toes=%d/%d floor_cm=%.2f lift_cm=%.2f"), New->Foot[0].Num(), New->Foot[1].Num(), New->Toes[0].Num(), New->Toes[1].Num(),
		New->FloorZ, FloorLiftCm));
	return Soles;
}

void AMwhLiveFace::ShowLegacyReference(const FString& MeshPath)
{
	if (LegacyReference)
	{
		LegacyReference->DestroyComponent();
		LegacyReference = nullptr;
		// (the worn garment it stood for is drawn again)
		ForEachComponent<USkeletalMeshComponent>(false, [](USkeletalMeshComponent* Worn) {
			if (Worn->ComponentHasTag(TEXT("MwhReferenceShown")))
			{
				Worn->ComponentTags.Remove(TEXT("MwhReferenceShown"));
				Worn->SetRenderInMainPass(true);
				Worn->SetRenderInDepthPass(true);
				Worn->SetCastShadow(true);
			}
		});
	}
	if (MeshPath.IsEmpty() || MeshPath.Equals(TEXT("off"), ESearchCase::IgnoreCase) || !BodyComponent)
	{
		return;
	}
	USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr, *MeshPath);
	if (!Mesh)
	{
		UE_LOGF(LogMwhWardrobe, Warning, "UE_RUN MWH_LEGACY_REFERENCE none path=%ls", *MeshPath);
		return;
	}
	USkeletalMeshComponent* Component = NewObject<USkeletalMeshComponent>(this, TEXT("LegacyReference"));
	Component->SetupAttachment(BodyComponent);
	Component->SetSkeletalMeshAsset(Mesh);
	Component->SetLeaderPoseComponent(BodyComponent);
	// the worn garment of the same materials (MI_<garment>_<Epic's material>) gives it its colours and is not drawn meanwhile (the rest of the clothes stay)
	const TPair<const TCHAR*, const TCHAR*> Colors[] = { { TEXT("Color1"), TEXT("diffuse_color_1") }, { TEXT("Color2"), TEXT("diffuse_color_2") }, { TEXT("ColorB"), TEXT("B_diffuse_color_1") }, { TEXT("ColorC"), TEXT("C_color") } };
	int32 Matched = 0;
	for (int32 Slot = 0; Slot < Mesh->GetMaterials().Num(); ++Slot)
	{
		UMaterialInterface* Epic = Mesh->GetMaterials()[Slot].MaterialInterface;
		ForEachComponent<USkeletalMeshComponent>(false, [&](USkeletalMeshComponent* Worn) {
			for (int32 Index = 0; Epic && Index < Worn->GetNumMaterials(); ++Index)
			{
				UMaterialInstanceDynamic* Mid = Cast<UMaterialInstanceDynamic>(Worn->GetMaterial(Index));
				if (!Mid || !Mid->Parent || !Mid->Parent->GetName().EndsWith(TEXT("_") + Epic->GetName()))
				{
					continue;
				}
				UMaterialInstanceDynamic* Same = UMaterialInstanceDynamic::Create(Epic, Component);
				for (const TPair<const TCHAR*, const TCHAR*>& Color : Colors)
				{
					FLinearColor Value;
					if (Mid->GetVectorParameterValue(FHashedMaterialParameterInfo(Color.Key), Value))
					{
						Same->SetVectorParameterValue(Color.Value, Value);
					}
				}
				Component->SetMaterial(Slot, Same);
				Worn->ComponentTags.AddUnique(TEXT("MwhReferenceShown"));
				Worn->SetRenderInMainPass(false);
				Worn->SetRenderInDepthPass(false);
				Worn->SetCastShadow(false);
				++Matched;
				break;
			}
		});
	}
	Component->RegisterComponent();
	LegacyReference = Component;
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_LEGACY_REFERENCE path=%ls materials=%d matched=%d", *MeshPath, Mesh->GetMaterials().Num(), Matched);
}

void AMwhLiveFace::DumpOutfit(const FString& Name, int32 Layer, bool bPosedOnly) const
{
	// (the garment of that layer: 0 the top, 1 the bottom, 2 the shoes)
	FScopedOutfitLayer LayerScope(const_cast<AMwhLiveFace&>(*this), FMath::Clamp(Layer, 0, MwhWardrobe::NumOutfitLayers - 1));
	const FString Folder = FPaths::ProjectSavedDir() / TEXT("MwhDumps");
	auto Save = [&Folder](const FString& File, const void* Data, int64 Bytes)
	{
		return FFileHelper::SaveArrayToFile(TArrayView<const uint8>(static_cast<const uint8*>(Data), Bytes), *(Folder / File));
	};
	if (bPosedOnly)
	{
		// (one more pose of a garment that was dumped whole: only what the pose changes, a sweep over many poses stays small)
		TArray<FVector3f> PosedOutfit, PosedSkin;
		const bool bPosed = SkinOutfitAndBodyLod0(PosedOutfit, PosedSkin) && Save(Name + TEXT("_posed.bin"), PosedOutfit.GetData(), PosedOutfit.Num() * sizeof(FVector3f));
		UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_DUMP name=%ls ok=%d floats=%d posed_only=1 item=%ls", *Name, bPosed ? 1 : 0, PosedOutfit.Num() * 3,
			OL->WornOutfit ? *OL->WornOutfit->Name : TEXT("-"));
		return;
	}
	const bool bOk = !OL->OutfitLod0.IsEmpty() && Save(Name + TEXT(".bin"), OL->OutfitLod0.GetData(), OL->OutfitLod0.Num() * sizeof(FVector3f));
	UE_LOGF(LogMwhWardrobe, Display, "UE_RUN MWH_DUMP name=%ls ok=%d floats=%d path=%ls", *Name, bOk ? 1 : 0, OL->OutfitLod0.Num() * 3,
		*FPaths::ConvertRelativePathToFull(Folder / (Name + TEXT(".bin"))));
	// the body it was fitted to, in the same space (the body's LOD0 render positions)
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
	SaveWeights(Name + TEXT("_weights.bin"), OL->OutfitWeightsLod0);
	SaveWeights(Name + TEXT("_bodyweights.bin"), BodyModelWeightsLod0);
	// (mwh.Outfit.KeepStages: LOD 0 after single steps of the fit that made this shape)
	if (const TArray<TPair<FString, TArray<FVector3f>>>* Stages = OutfitStagesByLayer.Find(OL->Index))
	{
		for (const TPair<FString, TArray<FVector3f>>& Stage : *Stages)
		{
			Save(Name + TEXT("_st_") + Stage.Key + TEXT(".bin"), Stage.Value.GetData(), Stage.Value.Num() * sizeof(FVector3f));
		}
	}
	// the garment's own cooked rest shape (on the body it was made for), its triangles, its first UV channel and the body's triangles: what the
	// fit started from (Tools/garments/analyze_dump.py reads them)
	if (OL->OutfitRest.IsValid() && OL->OutfitRest->Num() > 0)
	{
		const FMwhFaceLodLayout& Rest0 = (*OL->OutfitRest)[0];
		Save(Name + TEXT("_rest.bin"), Rest0.Positions.GetData(), Rest0.Positions.Num() * sizeof(FVector3f));
	}
	// the source body's positions at the size's RBF samples (the body the garment was cut for, in the rest shape's space)
	if (OL->WornSizeData && !OL->WornSizeData->SampleRestPositions.IsEmpty())
	{
		Save(Name + TEXT("_samples.bin"), OL->WornSizeData->SampleRestPositions.GetData(), OL->WornSizeData->SampleRestPositions.Num() * sizeof(FVector3f));
	}
	// per LOD0 render vertex: its render section (bits 0-7), its material slot (bits 8-15) and 1 << 16 when the section is simulated cloth
	if (const FSkeletalMeshRenderData* RenderData = OL->OutfitMesh ? OL->OutfitMesh->GetResourceForRendering() : nullptr; RenderData && !RenderData->LODRenderData.IsEmpty())
	{
		const FSkeletalMeshLODRenderData& Lod0 = RenderData->LODRenderData[0];
		TArray<int32> SectionOf;
		SectionOf.Init(-1, int32(Lod0.GetNumVertices()));
		for (int32 S = 0; S < Lod0.RenderSections.Num(); ++S)
		{
			const FSkelMeshRenderSection& Section = Lod0.RenderSections[S];
			for (uint32 V = Section.BaseVertexIndex; V < Section.BaseVertexIndex + Section.NumVertices && int32(V) < SectionOf.Num(); ++V)
			{
				SectionOf[V] = S | (int32(Section.MaterialIndex) << 8) | (Section.HasClothingData() ? 1 << 16 : 0);
			}
		}
		Save(Name + TEXT("_sections.bin"), SectionOf.GetData(), SectionOf.Num() * sizeof(int32));
	}
	if (OL->OutfitTopology.IsValid() && OL->OutfitTopology->Lods.Num() > 0)
	{
		const MwhOutfitFit::FTopology::FLod& Lod = OL->OutfitTopology->Lods[0];
		Save(Name + TEXT("_tris.bin"), Lod.Triangles.GetData(), Lod.Triangles.Num() * sizeof(int32));
		// (the layers of the cooked shape: per vertex the vertex under it, then per vertex the vertex over it; -1: none)
		TArray<int32> PairedWith = Lod.LayerPartner;
		PairedWith.Append(Lod.LayerOuter);
		Save(Name + TEXT("_layers.bin"), PairedWith.GetData(), PairedWith.Num() * sizeof(int32));
		Save(Name + TEXT("_uv.bin"), Lod.UV0.GetData(), Lod.UV0.Num() * sizeof(FVector2f));
	}
	Save(Name + TEXT("_body_tris.bin"), BodyIndicesLod0.GetData(), BodyIndicesLod0.Num() * sizeof(uint32));
	// the head's part of the surface the fit reads (MakeBodySurface: the merged face LOD), which the body's LOD0 ends under: positions, triangles, and the
	// weights in the body's bones, laid out as the body's (a collar's distance to the skin cannot be measured without it)
	if (FaceLods.IsValidIndex(FaceMergedLod) && FaceLods[FaceMergedLod].Num() == FaceWeightsMerged.Num() && !FaceIndicesMerged.IsEmpty())
	{
		const TArray<FVector3f>& HeadPoints = FaceLods[FaceMergedLod];
		Save(Name + TEXT("_face.bin"), HeadPoints.GetData(), HeadPoints.Num() * sizeof(FVector3f));
		Save(Name + TEXT("_face_tris.bin"), FaceIndicesMerged.GetData(), FaceIndicesMerged.Num() * sizeof(uint32));
		TArray<uint8> HeadBytes;
		HeadBytes.Reserve(FaceWeightsMerged.Num() * MAX_TOTAL_INFLUENCES * 5);
		for (const MwhOutfitFit::FWeights& W : FaceWeightsMerged)
		{
			int32 HeadBones[MAX_TOTAL_INFLUENCES] = {};
			uint8 HeadShares[MAX_TOTAL_INFLUENCES] = {};
			for (int32 I = 0; I < W.Num() && I < MAX_TOTAL_INFLUENCES; ++I)
			{
				HeadBones[I] = W[I].Key;
				HeadShares[I] = uint8(FMath::Clamp(FMath::RoundToInt32(W[I].Value * 255.f), 0, 255));
			}
			HeadBytes.Append(reinterpret_cast<const uint8*>(HeadBones), sizeof(HeadBones));
			HeadBytes.Append(HeadShares, sizeof(HeadShares));
		}
		Save(Name + TEXT("_faceweights.bin"), HeadBytes.GetData(), HeadBytes.Num());
	}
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
	if (const USkeletalMesh* Shown = OL->OutfitComponent->GetSkeletalMeshAsset())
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
	// the garment's cloth: per clothing asset its simulation mesh as fitted (positions, triangles, how far each particle may go), and LOD 0's mapping of the
	// render vertices to it (FMeshToMeshVertData as the GPU reads it; per section: first vertex, vertices, first entry, entries per LOD bias, cloth asset)
	if (USkeletalMesh* Fitted = OL->OutfitMesh)
	{
		int32 Index = 0;
		for (const UClothingAssetBase* Base : Fitted->GetMeshClothingAssets())
		{
			const UClothingAssetCommon* Asset = Cast<UClothingAssetCommon>(Base);
			if (Asset && !Asset->LodData.IsEmpty())
			{
				const FClothPhysicalMeshData& Physical = Asset->LodData[0].PhysicalMeshData;
				Save(Name + FString::Printf(TEXT("_sim%d.bin"), Index), Physical.Vertices.GetData(), Physical.Vertices.Num() * sizeof(FVector3f));
				Save(Name + FString::Printf(TEXT("_simtris%d.bin"), Index), Physical.Indices.GetData(), Physical.Indices.Num() * sizeof(uint32));
				if (const FPointWeightMap* Limits = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance))
				{
					Save(Name + FString::Printf(TEXT("_simmax%d.bin"), Index), Limits->Values.GetData(), Limits->Values.Num() * sizeof(float));
				}
				// (the rest of it as checksums: two runs' simulation meshes are the same when these are)
				auto SumOf = [](const auto& Of) { return FCrc::MemCrc32(Of.GetData(), int32(Of.Num() * Of.GetTypeSize())); };
				FString Sums = FString::Printf(TEXT("normals=%08x masses=%08x bones=%d"), SumOf(Physical.Normals), SumOf(Physical.InverseMasses), Physical.MaxBoneWeights);
				uint32 Bones = 0;
				for (const FClothVertBoneData& Data : Physical.BoneData)
				{
					Bones = FCrc::MemCrc32(Data.BoneIndices, Data.NumInfluences * sizeof(Data.BoneIndices[0]), Bones);
					Bones = FCrc::MemCrc32(Data.BoneWeights, Data.NumInfluences * sizeof(Data.BoneWeights[0]), Bones);
				}
				Sums += FString::Printf(TEXT(" bone_data=%08x"), Bones);
				TArray<uint32> Targets;
				Physical.WeightMaps.GetKeys(Targets);
				Targets.Sort();
				for (const uint32 Target : Targets)
				{
					Sums += FString::Printf(TEXT(" map%u=%d/%08x"), Target, Physical.WeightMaps[Target].Values.Num(), SumOf(Physical.WeightMaps[Target].Values));
				}
				for (const FClothTetherData* Tethers : { &Physical.EuclideanTethers, &Physical.GeodesicTethers })
				{
					uint32 Sum = 0;
					int32 Count = 0;
					for (const TArray<TTuple<int32, int32, float>>& Batch : Tethers->Tethers)
					{
						for (const TTuple<int32, int32, float>& One : Batch)
						{
							const int32 Ends[2] = { One.Get<0>(), One.Get<1>() };
							const float Length = One.Get<2>();
							Sum = FCrc::MemCrc32(&Length, sizeof(Length), FCrc::MemCrc32(Ends, sizeof(Ends), Sum));
							++Count;
						}
					}
					Sums += FString::Printf(TEXT(" tethers=%d/%08x"), Count, Sum);
				}
				FFileHelper::SaveStringToFile(Sums, *(Folder / (Name + FString::Printf(TEXT("_simsum%d.txt"), Index))));
			}
			++Index;
		}
		// (and where the simulation has the particles in this frame, in the component's space)
		// (not as the game thread's own: the first such call gives nothing and makes every later cloth tick wait. The arms' test had made it before this one, and no longer does)
		// (as it is drawn: UMwhGarmentComponent parts it behind the knees)
		TMap<int32, FClothSimulData> DrawnCloth;
		FMatrix DrawnTo;
		float DrawnWeight = 0.f;
		OL->OutfitComponent->GetUpdateClothSimulationData_AnyThread(DrawnCloth, DrawnTo, DrawnWeight);
		for (const TPair<int32, FClothSimulData>& Now : DrawnCloth)
		{
			TArray<FVector3f> At;
			// (its own transform goes to the world: turned with the character, and higher by the shoes' soles)
			for (const FVector3f& P : Now.Value.Positions)
			{
				At.Add(FVector3f(Now.Value.ComponentRelativeTransform.TransformPosition(FVector(P))));
			}
			Save(Name + FString::Printf(TEXT("_simnow%d.bin"), Now.Key), At.GetData(), At.Num() * sizeof(FVector3f));
		}
		// (and before the knees are parted, with where the character stands: to check the parting against the same sum made elsewhere)
		for (const TPair<int32, FClothSimulData>& Now : OL->OutfitComponent->GetCurrentClothingData_AnyThread())
		{
			TArray<FVector3f> At;
			for (const FVector3f& P : Now.Value.Positions)
			{
				At.Add(FVector3f(Now.Value.ComponentRelativeTransform.TransformPosition(FVector(P))));
			}
			Save(Name + FString::Printf(TEXT("_simraw%d.bin"), Now.Key), At.GetData(), At.Num() * sizeof(FVector3f));
		}
		const FTransform Stands = OL->OutfitComponent->GetComponentTransform();
		FFileHelper::SaveStringToFile(FString::Printf(TEXT("%.3f\t%.3f\t%.3f\t%.2f\n"), Stands.GetLocation().X, Stands.GetLocation().Y, Stands.GetLocation().Z, Stands.Rotator().Yaw),
			*(Folder / (Name + TEXT("_stands.txt"))));
		// (the colliders the cloth was given in this frame, in the component's space: the spheres' places and radii, then the pairs that are joined to one body)
		if (const FClothCollisionData* Met = Secondary ? Secondary->GetClothCollisions(OL->OutfitComponent) : nullptr)
		{
			FString Lines;
			for (const FClothCollisionPrim_Sphere& Ball : Met->Spheres)
			{
				Lines += FString::Printf(TEXT("s\t%.3f\t%.3f\t%.3f\t%.3f\n"), Ball.LocalPosition.X, Ball.LocalPosition.Y, Ball.LocalPosition.Z, Ball.Radius);
			}
			for (const FClothCollisionPrim_SphereConnection& Pair : Met->SphereConnections)
			{
				Lines += FString::Printf(TEXT("c\t%d\t%d\n"), Pair.SphereIndices[0], Pair.SphereIndices[1]);
			}
			FFileHelper::SaveStringToFile(Lines, *(Folder / (Name + TEXT("_colliders.txt"))));
		}
		if (FSkeletalMeshRenderData* RenderData = Fitted->GetResourceForRendering(); RenderData && !RenderData->LODRenderData.IsEmpty())
		{
			FSkeletalMeshLODRenderData& Lod0 = RenderData->LODRenderData[0];
			// (the positions the GPU skins now: the fit and the pose correctives blended in)
			if (const void* Written = Lod0.StaticVertexBuffers.PositionVertexBuffer.GetVertexData())
			{
				Save(Name + TEXT("_buffer.bin"), Written, Lod0.StaticVertexBuffers.PositionVertexBuffer.GetNumVertices() * sizeof(FVector3f));
			}
			FSkeletalMeshVertexClothBuffer& Cloth = Lod0.ClothVertexBuffer;
			const TArray<FClothBufferIndexMapping>& Mapping = Cloth.GetClothIndexMapping();
			if (Cloth.GetNumVertices() > 0 && Cloth.GetVertexDataSize() == Cloth.GetNumVertices() * sizeof(FMeshToMeshVertData))
			{
				Save(Name + TEXT("_map.bin"), &Cloth.MappingData(0), Cloth.GetVertexDataSize());
				FString Text;
				for (int32 S = 0; S < Lod0.RenderSections.Num() && S < Mapping.Num(); ++S)
				{
					const FSkelMeshRenderSection& Section = Lod0.RenderSections[S];
					Text += FString::Printf(TEXT("%u\t%u\t%u\t%u\t%d\n"), Section.BaseVertexIndex, Section.NumVertices, Mapping[S].MappingOffset, Mapping[S].LODBiasStride, int32(Section.CorrespondClothAssetIndex));
				}
				FFileHelper::SaveStringToFile(Text, *(Folder / (Name + TEXT("_map.txt"))));
			}
		}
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
	OL->OutfitComponent->GetCurrentRefToLocalMatrices(OutfitSkin, 0);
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
	OutfitPosesTask = {};
	bOutfitPosesRead = false;
	return bOk;
}

FString AMwhLiveFace::OutfitPosesFile()
{
	return FPaths::ConvertRelativePathToFull(FPaths::ProjectContentDir() / TEXT("MwhRig/OutfitPoses.bin"));
}

void AMwhLiveFace::ReadOutfitPoses()
{
	if (OutfitPosesTask.IsValid() && OutfitPosesTask.IsCompleted() && !OutfitPosesTask.GetResult().IsValid())
	{
		OutfitPosesTask = {};   // (failed before a fit asked for them, as its garment did: a dropped connection)
	}
	if (OutfitPosesTask.IsValid() || OutfitPoses.IsValid())
	{
		return;
	}
	OutfitPosesTask = UE::Tasks::Launch(UE_SOURCE_LOCATION, [File = OutfitPosesFile()]() -> TSharedPtr<const MwhOutfitFit::FBakedPoses>
		{
			TSharedPtr<MwhOutfitFit::FBakedPoses> Read = MakeShared<MwhOutfitFit::FBakedPoses>();
			return Read->Load(File) ? Read : nullptr;
		});
}

void AMwhLiveFace::TakeOutfitPoses()
{
	const bool bAgain = bOutfitPosesRead;
	OutfitPoses = OutfitPosesTask.GetResult();
	OutfitPosesTask = {};
	bOutfitPosesRead = true;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_POSES read=%d poses=%d bones=%d"), OutfitPoses.IsValid() ? 1 : 0, OutfitPoses.IsValid() ? OutfitPoses->Poses.Num() : 0,
		OutfitPoses.IsValid() ? OutfitPoses->Bones.Num() : 0));
	if (bAgain && OutfitPoses.IsValid())
	{
		// (what was fitted without them since the read that failed is fitted again: TickOutfitLayer)
		for (FMwhOutfitLayer& L : OutfitLayers)
		{
			if (L.bOutfitFitRunning || (L.OutfitFitInputs.IsValid() && L.OutfitFitInputs->bPosesMissing))
			{
				L.bOutfitFitWanted = true;
				L.bOutfitOwnWanted = true;
			}
		}
	}
}

TSharedPtr<const MwhOutfitFit::FPoseSet> AMwhLiveFace::MakeOutfitPoseSet()
{
	if (!bOutfitPosesRead)
	{
		if (!OutfitPosesTask.IsValid())
		{
			ReadOutfitPoses();
		}
		TakeOutfitPoses();
	}
	if (!OutfitPoses.IsValid())
	{
		ReadOutfitPoses();   // (once more, beside this fit, which does without them: TickWardrobe takes them. One dropped request left every garment of the visit without)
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
	const FSkeletalMeshRenderData* RenderData = OL->OutfitMesh ? OL->OutfitMesh->GetResourceForRendering() : nullptr;
	if (!RenderData || !BodyKit || !BodyKit->Mesh)
	{
		return nullptr;
	}
	// the outfit mesh's bones as the body's, by name
	const FReferenceSkeleton& BodyRef = BodyKit->Mesh->GetRefSkeleton();
	const TArray<int32> BodyBone = BonesByName(OL->OutfitMesh->GetRefSkeleton(), BodyRef);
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
	const USkeletalMesh* Shown = OL->OutfitComponent->GetSkeletalMeshAsset();
	const TArray<FTransform>& Pose = BodyComponent->GetComponentSpaceTransforms();
	if (!Shown || !BodyKit || !BodyKit->Mesh || OL->OutfitWeightsLod0.Num() != OL->OutfitLod0.Num() || Pose.IsEmpty() || BodyWeightsLod0.Num() != BodyLod0.Num())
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
	if (OL->OutfitCorrectives.IsValid() && OL->OutfitCorrectives->Mesh.Get() == Shown)
	{
		CorrectedOutfitLod(0, Corrected);
	}
	Skin(Corrected.Num() == OL->OutfitLod0.Num() ? Corrected : OL->OutfitLod0, OL->OutfitWeightsLod0, BonesByName(Shown->GetRefSkeleton(), BodyRef), BodySkin, OutOutfit);
	return true;
}

void AMwhLiveFace::CheckOutfit(const FString& Tag, int32 Layer) const
{
	FScopedOutfitLayer LayerScope(const_cast<AMwhLiveFace&>(*this), FMath::Clamp(Layer, 0, MwhWardrobe::NumOutfitLayers - 1));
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
	const FSkeletalMeshRenderData* ShownRenderData = CVarOutfitCheckDump.GetValueOnGameThread() != 0 && OL->OutfitMesh ? OL->OutfitMesh->GetResourceForRendering() : nullptr;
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
	if (OL->OutfitTopology.IsValid() && OL->OutfitTopology->Lods.IsValidIndex(0) && OL->OutfitTopology->Lods[0].NumVertices == Outfit.Num())
	{
		const MwhOutfitFit::FTopology::FLod& Lod = OL->OutfitTopology->Lods[0];
		for (int32 A = 0; A < Lod.NumVertices; ++A)
		{
			for (int32 N = Lod.NeighborStart[A]; N < Lod.NeighborStart[A + 1]; ++N)
			{
				const int32 B = Lod.Neighbors[N];
				const float Rest = FVector3f::Distance(OL->OutfitLod0[A], OL->OutfitLod0[B]);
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
			FitNormal[T] = bValid ? FVector3f::CrossProduct(OL->OutfitLod0[C] - OL->OutfitLod0[A], OL->OutfitLod0[B] - OL->OutfitLod0[A]).GetSafeNormal() : FVector3f::ZeroVector;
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
	const TArray<uint8>* Selection = OL->WornSizeData && OL->WornSizeData->RelaxSelection.IsValidIndex(0) ? &OL->WornSizeData->RelaxSelection[0].Values : nullptr;
	const FVector3f At = WorstEdge[0] != INDEX_NONE ? (OL->OutfitLod0[WorstEdge[0]] + OL->OutfitLod0[WorstEdge[1]]) * 0.5f : FVector3f::ZeroVector;
	const int32 SelectedEnds = WorstEdge[0] == INDEX_NONE || !Selection || Selection->Num() != Outfit.Num() ? -1
		: ((*Selection)[WorstEdge[0]] > 0 ? 1 : 0) + ((*Selection)[WorstEdge[1]] > 0 ? 1 : 0);
	// (a page line: the browser's console shows it in the Shipping build too, so the page's pose can be checked as the game's)
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OUTFIT_CHECK tag=%s outfit=%s size=%s clip=%d time=%.2f length=%.2f vertices=%d inside_05cm=%d inside_1cm=%d inside_2cm=%d deepest_cm=%.2f stretched_15=%d stretched_2=%d stretched_3_2cm=%d folded_edges=%d most_stretched=%.2f most_growth_cm=%.1f worst_edge_at=%.1f,%.1f,%.1f worst_edge_selected_ends=%d"),
		*Tag, OL->ShownOutfit ? *OL->ShownOutfit->Name : TEXT("none"), *GetOutfitSizeName(OL->Index), GetPreviewClip(), GetAnimationTime(), GetAnimationLength(), Outfit.Num(),
		Inside[0], Inside[1], Inside[2], Deepest, Stretched[0], Stretched[1], Stretched[2], Flipped, MostStretched, MostGrowth, At.X, At.Y, At.Z, SelectedEnds));
}
