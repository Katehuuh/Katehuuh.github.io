// A fitted garment's cloth that hangs from the shoulders or the waistband (cycle 8; Docs/CYCLE8_CLOTH.md).
//
// Without it the Hoodie hardly moves and the Shirt moves in jerks. Measured: the limits a garment is built with hold most of its cloth, and what is free lies on
// the wall of its cage most of the time: it slides there and stops. Three things change, under one switch (mwh.Cloth.Loose, read when a garment is fitted):
// - the limits: MwhOutfitFit::LooseLimits, from the fitted simulation mesh, the particles' weights and their room over the skin;
// - what is drawn: a vertex is drawn from the cloth as far as the NEW limits free the particles it lies on (the build's number for it was made from the old ones, and
//   left 78 % of the Shirt's vertices skinned whatever its particles do);
// - what holds the cloth: the animation drive as a spring of mwh.Cloth.Loose.Hz with the damping ratio mwh.Cloth.Loose.DampingRatio, at the cloth clock's step, half
//   gravity (the skinned shape already hangs) and the reference bone's whole motion.

#include "MwhClothLoose.h"

#include "ClothConfig.h"
#include "ClothPhysicalMeshData.h"
#include "ClothingAsset.h"
#include "ClothingSimulationInteractor.h"
#include "Containers/BitArray.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "MwhGarmentComponent.h"
#include "MwhMeshBuffers.h"
#include "MwhPage.h"
#include "MwhPointCells.h"
#include "MwhWardrobeTypes.h"
#include "PointWeightMap.h"
#include "ReferenceSkeleton.h"
#include "SkeletalMeshTypes.h"
#include "UObject/UnrealType.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace
{
	TAutoConsoleVariable<int32> CVarLoose(TEXT("mwh.Cloth.Loose"), 1,
		TEXT("1: the cloth of a fitted top or bottom hangs from the shoulders or the waistband: it is held only where it carries the garment, a particle's limit grows with its way "
			"along the cloth from there (MwhOutfitFit::LooseLimits, mwh.Cloth.Loose.*), every vertex is drawn from the cloth as far as these limits free it, and a spring and a "
			"damper hold it to its skinned place. 0: the limits the garment was built with, shaped as before (mwh.Cloth.Shape). Read when a garment is fitted. A garment's own "
			"data can switch it off for that garment (UMwhOutfit::Drape, Loose 0)"));
	// (the Shirt, patch gate, 48 frames of the Run: with the shared 4.5 cm skin shows near its front hem in one moment on Ada (178 pixels at 2560x1440), with 3.4 in none; on the heavy
	// body one place in one frame, 44 pixels, where the cloth as built shows two, 68 and 108. The Hoodie on the heavy body, arms level: 90 pixels with 4.5 cm, none with 3.9, and it
	// swings 0 to 2 % less)
	TAutoConsoleVariable<FString> CVarLooseOwn(TEXT("mwh.Cloth.Loose.Own"), TEXT("Shirt.LooseCap=3.4,Shirt.LooseThroat=17,Hoodie.LooseCap=3.9"),
		TEXT("Numbers of single garments, <garment>.<name>=<value> with commas or semicolons between, for the garments whose own data (UMwhOutfit::Drape) does not say them: Loose (0: this "
			"garment keeps the limits it was built with), LooseCap, LooseSleeveCap, LooseUpperArm, LooseCuff, LooseUnderCoat, LooseNeck, LooseThroat (cm), LooseHood, LooseHz, LooseDampingRatio, LooseGravity, LooseBackstopGapMm. "
			"Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarLooseCap(TEXT("mwh.Cloth.Loose.Cap"), 4.5f, TEXT("The most a top's cloth leaves its skinned place (cm; a garment's own: LooseCap)"));
	TAutoConsoleVariable<float> CVarLooseSleeveCap(TEXT("mwh.Cloth.Loose.SleeveCap"), 2.5f, TEXT("... on a sleeve (cm)"));
	// (both 0, Docs/CYCLE8_CLOTH.md, measured on Ada at 60 fps: with the plan's 0.6 and 0.5 cm the Sweater's cloth crumpled in the armpit with the arms
	// level, the T-Shirt's solve took 2.4 to 2.6 ms where 1.7 do (1732 free particles, 1039 with the arm held), and the worst outfit cost 1.35 times the cloth before this
	// cycle; held, the worst one (Hoodie and Cargo pants) costs 1.15 times (measured as one state; 1.20 and 1.24 added up from an older run). The cloth as built holds both places too. The price: the largest jump of the cloth in a frame of the Run is 1.9 cm on the
	// Hoodie (1.8 with 0.6 and 0.5) and 2.2 cm on the Sweater (1.9))
	TAutoConsoleVariable<float> CVarLooseUpperArm(TEXT("mwh.Cloth.Loose.UpperArm"), 0.f,
		TEXT("... round an upper arm (cm). 0: held there, as the cloth was built; the plan's value was 0.6, which lets the armhole move a little"));
	TAutoConsoleVariable<float> CVarLooseCuff(TEXT("mwh.Cloth.Loose.Cuff"), 0.f, TEXT("... in the last 4 cm of a long sleeve (cm). 0: held there; the plan's value was 0.5"));
	// (measured, Ada, the Run, vertices of the top outside the wool coat in a frame, as built / loose and the coat ignored / 1 cm: Shirt 33 / 95 / 84, Sweater 22 / 62 / 44, T-Shirt
	// 131 / 141 / 124; under the cape, whose own arms show every top's, 401 / 491 / 498, 623 / 691 / 623, 425 / 429 / 456. And 88 to 99 of 100 particles count as covered)
	TAutoConsoleVariable<float> CVarLooseUnderCoat(TEXT("mwh.Cloth.Loose.UnderCoatCm"), -1.f,
		TEXT("What a coat or a cape worn over it changes: the coat's cloth stops at the garment as it was fitted, not as it swings. Under 0: the garment keeps the limits it was built "
			"with as long as one is worn over it (as with mwh.Cloth.Loose 0). Over 0: the most its cloth leaves its place where the coat lies over it (cm; "
			"MwhOutfitFit::LooseLimits). 0: a coat changes nothing"));
	TAutoConsoleVariable<float> CVarLooseSlope(TEXT("mwh.Cloth.Loose.Slope"), 0.35f,
		TEXT("A limit grows by this per cm of cloth from the nearest anchor, and is at most this much per cm above a neighbour's"));
	TAutoConsoleVariable<float> CVarLooseBottomCap(TEXT("mwh.Cloth.Loose.Bottom.Cap"), 3.f, TEXT("The most a bottom's cloth leaves its skinned place (cm; a garment's own: LooseCap)"));
	TAutoConsoleVariable<float> CVarLooseBottomBase(TEXT("mwh.Cloth.Loose.Bottom.Base"), 0.8f, TEXT("... and this (cm) plus mwh.Cloth.Loose.Bottom.PerRoom times the room its leg has there"));
	TAutoConsoleVariable<float> CVarLooseBottomPerRoom(TEXT("mwh.Cloth.Loose.Bottom.PerRoom"), 1.2f, TEXT("See mwh.Cloth.Loose.Bottom.Base"));
	// (off by default: not measured yet, and the garments it was meant for have room or no cloth: the Yoga pants are skinned only, the Jeans' mean limit on Ada is 2.4 cm)
	TAutoConsoleVariable<float> CVarLooseBottomBaseRoom(TEXT("mwh.Cloth.Loose.Bottom.BaseRoom"), 0.f,
		TEXT("0: a bottom's cloth gets the whole of mwh.Cloth.Loose.Bottom.Base whatever room its leg has (the plan's formula). Over 0: the room (cm) from which it gets the "
			"whole base, less in proportion where the leg has less: cloth that lies on the skin has nowhere to hang"));
	TAutoConsoleVariable<float> CVarLooseNeck(TEXT("mwh.Cloth.Loose.NeckCm"), 13.f,
		TEXT("A top's cloth this near the neck's axis (cm), down to 11 cm under the garment's top, is an anchor too: a collar, its band and a knitted band are stiff, and drawn from the "
			"cloth they were crumpled. Not of a top with a hood. 0: only the cloth on the shoulders (a garment's own: LooseNeck). Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarLooseThroat(TEXT("mwh.Cloth.Loose.ThroatCm"), 0.f,
		TEXT("How far under the garment's top the middle of its front (6 cm to either side) is an anchor (cm; a garment's own: LooseThroat, the Shirt's open front 17). 0: no strip"));
	TAutoConsoleVariable<int32> CVarLooseHood(TEXT("mwh.Cloth.Loose.Hood"), -1,
		TEXT("A top with a hood keeps its anchors to the shoulders, so the hood on the back swings. -1: a top has one when 16 or more particles of its upper 22 cm lie 5.5 cm or "
			"more over the skin (a garment's own data says it outright: LooseHood 1 or 0); 0: no top has; 1: every top has"));
	// (measured, Ada, 60 fps, Docs/CYCLE8_CLOTH.md: at the plan's 1.5 Hz and 0.4 a third of the Hoodie's and half of the Slacks' cloth lay on its limit in the Run and an
	// offset jumped up to 3.2 and 4 cm in a frame: a spring slower than the body's own motion leaves the cloth behind. At 2.5 Hz and 0.6 nothing lies on the limit and the
	// Hoodie's largest jump is 1.1 cm in the Walk and 1.8 in the Run (1.3 and 2.0 with the limits it was built with))
	TAutoConsoleVariable<float> CVarLooseHz(TEXT("mwh.Cloth.Loose.Hz"), 2.5f,
		TEXT("The spring that holds a top's cloth to its skinned place, as the frequency it swings with (Hz; a garment's own: LooseHz; the plan's first value was 1.5). Made into the "
			"animation drive's stiffness for the cloth clock's step (mwh.Cloth.Clock.StepHz; 60 with the clock off)"));
	TAutoConsoleVariable<float> CVarLooseRatio(TEXT("mwh.Cloth.Loose.DampingRatio"), 0.6f,
		TEXT("... and its damper, as a damping ratio (1: no swing past the skinned place; a garment's own: LooseDampingRatio; the plan's first value was 0.4). Made into the animation drive's damping"));
	// (a leg goes 12 to 30 cm to and fro in a stride: under about 4 Hz a trouser leg's cloth is carried by its limit, not by the spring. At 4 Hz and 0.8 the Slacks and the
	// Cargo pants swing 2.1 cm in the Walk and 2.7 to 3 in the Run, the plan's numbers, and the largest jump is 0.7 and 1.3 cm; at 1.5 Hz and 0.4 it was 2.7 and 4)
	TAutoConsoleVariable<float> CVarLooseBottomHz(TEXT("mwh.Cloth.Loose.Bottom.Hz"), 4.f, TEXT("mwh.Cloth.Loose.Hz for a bottom (the plan's first value was 1.5)"));
	TAutoConsoleVariable<float> CVarLooseBottomRatio(TEXT("mwh.Cloth.Loose.Bottom.DampingRatio"), 0.8f, TEXT("mwh.Cloth.Loose.DampingRatio for a bottom (the plan's first value was 0.4)"));
	// (0, measured in the game at 120 frames a second against 60, Walk / Run: made once the Hoodie's middle particle swings 4 % less / 5 % more and its widest tenth 2 % less /
	// 9 % more, by step 9 / 16 and 17 / 24 % more; the Shirt's middle 28 / 16 % less made once, 21 / 12 by step, its widest tenth 4 % less / 5 % more, 8 / 13 more. One particle
	// on the spring alone loses up to a third made once: in the garment the cloth's own springs carry most of it)
	TAutoConsoleVariable<int32> CVarLooseDriveByStep(TEXT("mwh.Cloth.Loose.DriveByStep"), 0,
		TEXT("1: the spring and the damper are made for the length of the steps the cloth is solved in, again whenever that has changed by more than a twentieth (above 60 frames a "
			"second a step is a frame); 2: the same with a line for each time (UE_RUN MWH_CLOTH_DRIVE); 0: once, for the clock's step (the spring alone is then 3.6 Hz at 120 frames a second, not 2.5; the garment's swing changes by a tenth)"));
	TAutoConsoleVariable<int32> CVarLooseStrings(TEXT("mwh.Cloth.Loose.Strings"), 1,
		TEXT("1: a string of such a garment (the Hoodie's drawstrings) keeps the weak pull to its skinned place it had before (mwh.Cloth.AnimDrive) and hangs; 0: it is held by the "
			"garment's spring and damper. Read when a garment is fitted"));
	TAutoConsoleVariable<float> CVarLooseDamping(TEXT("mwh.Cloth.Loose.Damping"), 0.03f, TEXT("Such a cloth's damping coefficient (the engine's default 0.01)"));
	TAutoConsoleVariable<float> CVarLooseGravity(TEXT("mwh.Cloth.Loose.Gravity"), 0.5f,
		TEXT("Such a cloth's gravity scale: its skinned shape already hangs, and at full gravity the hem sags 1.7 to 3.3 cm below it (offline), at half 0.8 to 1.9"));
	// (not 1: the solver then turns the colliders by a rotation of rounding errors, about 1e-20, whose products are denormal numbers, and a processor takes them ten to a hundred
	// times slower: the three balls of the tissue cost 1.8 ms of the Hoodie's 3.2 on one thread without vector code. A browser cannot switch such numbers off)
	TAutoConsoleVariable<float> CVarLooseInertia(TEXT("mwh.Cloth.Loose.Inertia"), 0.9999f,
		TEXT("How much of its reference bone's motion such a cloth feels (the config's linear and angular velocity scale; the engine's default 0.75)"));
	TAutoConsoleVariable<float> CVarLooseBending(TEXT("mwh.Cloth.Loose.Bending"), 1.f, TEXT("Such a cloth's bending stiffness"));
	TAutoConsoleVariable<float> CVarLooseBackstopGap(TEXT("mwh.Cloth.Loose.BackstopGapMm"), 13.f,
		TEXT("Such a cloth stops this far over what is under it (mm; mwh.Cloth.BackstopGapMm, 7, for the others): it swings further, and the skin under it moves"));
	TAutoConsoleVariable<int32> CVarLooseTethers(TEXT("mwh.Cloth.Loose.Tethers"), 1,
		TEXT("1: such a cloth whose asset has no tethers gets geodesic ones from its held particles when it is fitted (the line's tether_ms is what that costs the game thread); 0: none"));
	TAutoConsoleVariable<int32> CVarLooseDrawFreed(TEXT("mwh.Cloth.Loose.DrawFreed"), 2,
		TEXT("1: every vertex of such a cloth is drawn from the cloth as far as the new limits free the particles it lies on; 0: as far as the limits it was built with did (the "
			"particles move, most of the garment drawn does not: for comparison only); 2: as 1, and a freed vertex on the inner sheet is drawn from the outer sheet over it, as "
			"mwh.Outfit.OneSheet draws the cloth the build left free (the line's freed_on_outer). The men's T-shirt in the Walk: 80 inner faces outside the outer sheet with 1, 17 with 2"));
	// (off by default, Docs/CYCLE8_CLOTH.md: loose trousers reach the plan's swing (Slacks 0.6 -> 2.1 cm in the Walk, 0.65 -> 2.7 in the Run) and jump less in a frame,
	// but their solve costs 2.2 times as much (0.55 -> 1.2 ms), which no outfit can pay within the bound of 1.2 times the worst outfit's cost before it,
	// and their sharp folds double. The Cargo Pants keep the limits they were built with)
	TAutoConsoleVariable<int32> CVarLooseBottoms(TEXT("mwh.Cloth.Loose.Bottoms"), 0,
		TEXT("1: bottoms (trousers, shorts) hang loose as the tops do; 0: the tops only, a bottom keeps the limits it was built with (mwh.Cloth.Loose 0 for bottoms). Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarLooseAreaSprings(TEXT("mwh.Cloth.Loose.AreaSprings"), 1,
		TEXT("1: such a cloth keeps the springs that hold its triangles' areas, as cooked; 0: none (the edges' springs alone hold its shape: a part of every solver step less). "
			"Read when a garment is fitted"));

	// (cycle 8, second round: the Shirt's two fronts are two open edges of one simulation mesh that lie on each other, and a hem's or a band's folded layer is a sheet of its
	// own that meets the outer one at the rim only. Held, as built, they moved as one. Free, each swings by itself: on the heavy woman in the twist (BodyROM 24.5) the fronts'
	// edge particles were 0.5 cm (median) to 3.8 cm further from the other front than fitted, the T-shirt's inner sheet up to 7.5 cm from the outer one, and the garment is
	// drawn from both)
	TAutoConsoleVariable<int32> CVarLooseSewn(TEXT("mwh.Cloth.Loose.Sewn"), 3,
		TEXT("A loose cloth's particles that lie on another part of the same cloth as it was fitted are sewn to it for the solver (triangles from the particle to the corners of the "
			"triangle under it: their edges are springs). 1: the particles of an open edge (fronts that are buttoned, a cuff's lap, a collar); 2: every such particle (the folded "
			"layers of a hem or a band too); 3: every such particle within eight rings of an open edge, on a part that has one near by, of a garment that is open down its front (the whole lap of buttoned "
			"fronts: in the twist and in the Run the Shirt's button strip came apart in shreds on heavy men; a hoodie's and a sweater's folded bands look the same sewn or not, for a tenth more of the "
			"solver's time); 0: none, each layer swings by itself (as before). Read when a garment is fitted (the line MWH_CLOTH_SEWN)"));
	TAutoConsoleVariable<float> CVarLooseSewnReach(TEXT("mwh.Cloth.Loose.SewnReachMm"), 8.f,
		TEXT("mwh.Cloth.Loose.Sewn: how far from the other part a particle lies at most to be sewn to it (mm)"));
	// (the garment is drawn from both layers of such a stack, one vertex from this one, its neighbour from that: whatever the solver is told, a millimetre between them
	// is a tear. So what is drawn of the layer underneath is not what the solver made of it)
	TAutoConsoleVariable<int32> CVarLooseFollow(TEXT("mwh.Cloth.Loose.Follow"), 3,
		TEXT("A loose cloth's particles that lie under another part of the same cloth as it was fitted are drawn where that part went, as deep under it as they lay (after the solve, "
			"each frame; the solver is left as it is). 1: the inner sheet under the outer one (a hem's or a rib band's folded layer, a facing); 2: what laps under at open edges "
			"(the front under the buttoned one, a cuff's lap); 3: both; 0: each layer is drawn as it was solved (before). Read when a garment is fitted (the line MWH_CLOTH_FOLLOW)"));
	TAutoConsoleVariable<float> CVarLooseFollowReach(TEXT("mwh.Cloth.Loose.FollowReachMm"), 30.f,
		TEXT("mwh.Cloth.Loose.Follow: how far under the outer sheet a particle of the inner one lies at most to follow it (mm; with 15, as far as mwh.Outfit.OneSheet draws a vertex from "
			"the outer sheet, 35 free particles of the heavy woman's T-shirt hem followed nothing: 174 torn edges in the twist against 87). A lap follows from 15 mm at most"));
	TAutoConsoleVariable<float> CVarLooseFollowFull(TEXT("mwh.Cloth.Loose.FollowFullMm"), 40.f,
		TEXT("mwh.Cloth.Loose.Follow: down to this distance from the triangle it follows a particle is drawn wholly at its place under it; deeper, between that place and where it was "
			"solved, and as solved at the reach (mm; at or over mwh.Cloth.Loose.FollowReachMm, the default: wholly at every depth. 10 mm was tried for the heavy woman's Sweater and "
			"gained nothing that held in a second run: torn edges in the Walk 32 against 9, in the Run 97 against 75, in the twist 77 against 96). Read when a garment is fitted (partly in "
			"the line MWH_CLOTH_FOLLOW)"));
	TAutoConsoleVariable<int32> CVarLooseFollowRings(TEXT("mwh.Cloth.Loose.FollowRings"), 1,
		TEXT("mwh.Cloth.Loose.Follow: particles that would follow each other in a ring (two fronts that touch where they were fitted). 1: the one that lies least deep under its "
			"triangle leads and the others follow; 0: none of them follows, each is drawn as solved. Read when a garment is fitted (rings_broken in the line MWH_CLOTH_FOLLOW)"));
	// (cycle 8, the T-shirt's corner at the hem on both hips in the twist: where the side seam meets the hem the rim's ribbon has triangles of a good shape that are tiny,
	// 0.16 cm2 beside a sheet of 2.3 cm2. They led, so their particles were drawn as solved, 2 to 3 cm off the rim that follows the sheet, and a follower rode on one of them
	// half an edge past it while the solver stretched it to nine times its area)
	// (0 until a run of the game has shown it: 0.1 is the value tried offline)
	TAutoConsoleVariable<float> CVarLooseFollowSmall(TEXT("mwh.Cloth.Loose.FollowSmall"), 0.1f,
		TEXT("mwh.Cloth.Loose.Follow: a triangle of the outer sheet smaller than this share of the sheet's median triangle (slivers not counted) leads nothing, as a sliver: its "
			"particles follow the sheet with the rest of a hem's rim, and what followed it looks for a triangle of the sheet. 0: every triangle that is no sliver leads (before: "
			"21 free particles of the T-shirt's hem were drawn as solved, edges of 0.4 cm 2.3 cm long). Read when a garment is fitted (small in the line MWH_CLOTH_FOLLOW)"));

	// (cycle 8, third round: the Hoodie's hood was frayed in the Run and stepped beside the neck while standing. Offline on the dumps of four bodies standing: cloth of the hood that
	// is turned by over 40 degrees against the skinned hood 81 to 142 cm2 before, 6 to 38 with this; the swing is nine tenths of what it was)
	TAutoConsoleVariable<float> CVarLooseHoodCm(TEXT("mwh.Cloth.Loose.HoodCm"), 5.f,
		TEXT("A loose cloth's hood is drawn as it is skinned, moved by the mean swing of its cloth within this distance (cm; all its layers together): it swings and keeps its folds and its "
			"rim. 0: each particle is drawn as it was solved (before). The distance is read when a garment is fitted (the line MWH_CLOTH_MEAN); mwh.Cloth.Loose.HoodDraw 0 switches it off each frame"));
	// (offline on the dumps of the preset Amelia and three bodies, standing and in the Run: edges of the hood sharper than the skinned one's by over 40 degrees 26, 19, 29, 117 -> 0, 10, 12, 43;
	// no vertex moves by more than 0.4 cm)
	TAutoConsoleVariable<float> CVarLooseHoodShareCm(TEXT("mwh.Cloth.Loose.HoodShareCm"), 3.f,
		TEXT("How far a hood's vertices are drawn from its cloth is the mean of what their neighbours within this distance are (cm; all its layers together). It comes from the particles each "
			"lies on, held or free, and jumped from none to all within half a centimetre: small teeth were left at the hood's rim. 0: as it comes (before). Read when a garment is fitted, with "
			"mwh.Cloth.Loose.HoodCm over 0"));
	// (offline on the Hoodie's dumps, cloth of the lowest 16 cm turned by over 40 degrees against the skinned one: 78 cm2 -> 5 standing, 276 and 164 -> 40 and 18 in the Run)
	TAutoConsoleVariable<float> CVarLooseBandCm(TEXT("mwh.Cloth.Loose.BandCm"), 5.f,
		TEXT("The lower end of a loose top (its lowest 11 cm, fading out 5 cm higher) is drawn as it is skinned, moved by the mean swing of its cloth within this distance (cm; a garment's own: "
			"LooseBand): over a rib band the knit folded into a flap and teeth. No more of the trousers comes through it than as solved (offline, 18 strides of the Hoodie over the Cargo Pants: "
			"283 against 302 cm2); what pushes it out after that: mwh.Cloth.Layers.TopLegs. 0: each particle is drawn as it was solved (before). Read when a garment is "
			"fitted (the line MWH_CLOTH_MEAN); mwh.Cloth.Loose.BandDraw 0 switches it off each frame"));
	// (offline on the dumps of eight looks, all of the trunk's cloth turned by over 40 degrees against the skinned one: Hoodie in the Run 305 and 521 cm2 -> 52 and 168, twisted 572 -> 203,
	// Sweater in the squat 203 -> 25, T-shirt twisted 173 -> 39; nine tenths of the swing stay, what goes is what lies closer together than the reach: the row of black dashes along the
	// upper seam of the Hoodie's pocket, the beaks and slits in the crease under a chest)
	TAutoConsoleVariable<float> CVarLooseBandHighCm(TEXT("mwh.Cloth.Loose.BandHighCm"), 60.f,
		TEXT("So far over a loose top's lower end its trunk is drawn by the mean swing of mwh.Cloth.Loose.BandCm (cm, fading out 5 cm higher; a garment's own: LooseBandHigh). 60: all of it; 11: the "
			"lower end alone (before). Read when a garment is fitted"));
	TAutoConsoleVariable<int32> CVarLooseArmsUp(TEXT("mwh.Cloth.Loose.ArmsUp"), 2,
		TEXT("What a garment whose cloth hangs loose does while an upper arm is raised, where the cloth gives way to the skinned garment (mwh.Cloth.SkinnedArmsUp). 1: as the other "
			"garments, the cloth's share follows the arm at once (with centimetres of swing the whole garment jumps); 2: the same, but the share changes by at most "
			"mwh.Cloth.Loose.ArmsUpRate a second; 0: the cloth is drawn whatever the arms do"));
	TAutoConsoleVariable<float> CVarLooseArmsUpRate(TEXT("mwh.Cloth.Loose.ArmsUpRate"), 2.f,
		TEXT("See mwh.Cloth.Loose.ArmsUp 2 (per second; 2: half a second from the cloth to the skinned garment and back)"));
	TAutoConsoleVariable<int32> CVarLooseArmsUpTrace(TEXT("mwh.Cloth.Loose.ArmsUpTrace"), 0,
		TEXT("1: a line (UE_RUN MWH_CLOTH_ARMS_UP) in every frame in which a loose cloth's share is not yet what the arms ask for"));

	/** Under this a particle is held (the engine's threshold for a max distance) */
	constexpr float LooseFreeFrom = 0.1f;
	/** A hood is whole this far from its own far particles, and none this much further */
	constexpr float LooseHoodFullCm = 10.f, LooseHoodFadeCm = 6.f;

	/** A garment's own value for one of the numbers (UMwhOutfit::Drape, by name; else mwh.Cloth.Loose.Own), or the shared one */
	float LooseSetting(const UMwhOutfit* Outfit, const TCHAR* Name, float Shared)
	{
		if (!Outfit)
		{
			return Shared;
		}
		if (const float* Own = Outfit->Drape.Find(Name))
		{
			return *Own;
		}
		FString Garment = Outfit->GetName();
		Garment.RemoveFromStart(TEXT("DA_"));
		const FString Key = Garment + TEXT(".") + Name;
		TArray<FString> Parts;
		// (a script's lines are split at commas)
		CVarLooseOwn.GetValueOnAnyThread().Replace(TEXT(";"), TEXT(",")).ParseIntoArray(Parts, TEXT(","));
		for (const FString& Part : Parts)
		{
			FString Left, Right;
			if (Part.Split(TEXT("="), &Left, &Right) && Left.TrimStartAndEnd().Equals(Key, ESearchCase::IgnoreCase))
			{
				return FCString::Atof(*Right);
			}
		}
		return Shared;
	}

	/** The value a cloth config takes for its animation drive (0..1) so that one step of StepHz a second takes Share of what is left: the engine applies
	 *  1 - (1 - (1000^v - 1) / 999)^(120 / StepHz) per step and iteration (Chaos/PBDStiffness.h) */
	float LooseDriveValue(double Share, double StepHz)
	{
		const double PerStep = FMath::Clamp(Share, 0.0, 0.999);
		const double Fit = 1.0 - FMath::Pow(1.0 - PerStep, StepHz / 120.0);
		return float(FMath::Clamp(FMath::Loge(1.0 + 999.0 * Fit) / FMath::Loge(1000.0), 0.0, 1.0));
	}

	struct FLooseSpring
	{
		float Hz = 0.f, Ratio = 0.f, StepHz = 0.f, Drive = 0.f, Damping = 0.f;
	};

	/** The config values that make in steps of StepHz a second the spring and the damper that Hz and Ratio mean in steps of ClockHz */
	void LooseDriveAt(FLooseSpring& Spring, float ClockHz, float StepHz)
	{
		Spring.StepHz = StepHz;
		// (a spring of f Hz takes (2 pi f dt)^2 of the way in a step of dt, a damper of ratio z takes 4 pi f z dt of the speed against the skinned place)
		constexpr double Most = 0.95;
		const double Turn = 2.0 * UE_DOUBLE_PI * double(Spring.Hz) / double(ClockHz);
		const double Way = FMath::Min(Turn * Turn, Most), Speed = FMath::Min(2.0 * Turn * double(Spring.Ratio), Most);
		// In steps of another length: the same rest offset under a pull, (1 - way) dt^2 / way, and the same decay, (1 - way)(1 - speed) per clock step. The formulas above for the
		// new step swing 15 to 36 % further at 120 steps a second than at 60 (a step this long damps by itself), these 4 to 13 % (one particle, motions of 1 to 2.7 Hz)
		const double Longer = double(ClockHz) / double(StepHz);
		const double Pull = Way / (1.0 - Way) * Longer * Longer;
		const double StepWay = Pull / (1.0 + Pull);
		const double StepSpeed = FMath::Clamp(1.0 - FMath::Pow((1.0 - Way) * (1.0 - Speed), Longer) / (1.0 - StepWay), 0.0, Most);
		Spring.Drive = LooseDriveValue(StepWay, double(StepHz));
		Spring.Damping = LooseDriveValue(StepSpeed, double(StepHz));
	}

	/** The spring and the damper of a garment's cloth, and the config values they make at the cloth's step */
	FLooseSpring LooseSpringOf(const UMwhOutfit* Outfit, bool bBottom)
	{
		FLooseSpring Out;
		Out.Hz = FMath::Clamp(LooseSetting(Outfit, TEXT("LooseHz"), bBottom ? CVarLooseBottomHz.GetValueOnGameThread() : CVarLooseHz.GetValueOnGameThread()), 0.f, 10.f);
		Out.Ratio = FMath::Clamp(LooseSetting(Outfit, TEXT("LooseDampingRatio"), bBottom ? CVarLooseBottomRatio.GetValueOnGameThread() : CVarLooseRatio.GetValueOnGameThread()), 0.f, 2.f);
		const IConsoleVariable* Clock = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Cloth.Clock"));
		const IConsoleVariable* ClockHz = IConsoleManager::Get().FindConsoleVariable(TEXT("mwh.Cloth.Clock.StepHz"));
		const float StepHz = Clock && ClockHz && Clock->GetInt() != 0 ? FMath::Clamp(ClockHz->GetFloat(), 30.f, 480.f) : 60.f;
		LooseDriveAt(Out, StepHz, StepHz);
		return Out;
	}

	// A cloth config's values, found by name: the config class is the Chaos cloth plugin's, set here without linking it (as MwhLiveSecondary.cpp does)
	void LooseSetLow(UObject* Config, const TCHAR* Property, float Value, const TCHAR* End = TEXT("Low"))
	{
		const FStructProperty* Struct = FindFProperty<FStructProperty>(Config->GetClass(), Property);
		const FFloatProperty* Low = Struct ? FindFProperty<FFloatProperty>(Struct->Struct, End) : nullptr;
		if (Low)
		{
			*Low->ContainerPtrToValuePtr<float>(Struct->ContainerPtrToValuePtr<void>(Config)) = Value;
		}
	}

	float LooseGetLow(UObject* Config, const TCHAR* Property, float Default)
	{
		const FStructProperty* Struct = FindFProperty<FStructProperty>(Config->GetClass(), Property);
		const FFloatProperty* Low = Struct ? FindFProperty<FFloatProperty>(Struct->Struct, TEXT("Low")) : nullptr;
		return Low ? *Low->ContainerPtrToValuePtr<float>(Struct->ContainerPtrToValuePtr<void>(Config)) : Default;
	}

	void LooseSetFloat(UObject* Config, const TCHAR* Property, float Value)
	{
		if (const FFloatProperty* Float = FindFProperty<FFloatProperty>(Config->GetClass(), Property))
		{
			*Float->ContainerPtrToValuePtr<float>(Config) = Value;
		}
	}

	float LooseGetFloat(UObject* Config, const TCHAR* Property, float Default)
	{
		const FFloatProperty* Float = FindFProperty<FFloatProperty>(Config->GetClass(), Property);
		return Float ? *Float->ContainerPtrToValuePtr<float>(Config) : Default;
	}

	/** An FVector property's place in the config (none: no such property) */
	FVector* LooseVectorOf(UObject* Config, const TCHAR* Property)
	{
		const FStructProperty* Struct = FindFProperty<FStructProperty>(Config->GetClass(), Property);
		return Struct && Struct->Struct && Struct->Struct->GetFName() == NAME_Vector ? Struct->ContainerPtrToValuePtr<FVector>(Config) : nullptr;
	}

	/** What a cloth config held when it was cooked, of the values AMwhLiveFace::SetClothConfigs does not set itself: kept from before the first change, for mwh.Cloth.Loose 0 */
	struct FLooseCooked
	{
		float Gravity = 1.f, Angular = 0.75f, Bending = 1.f, Area = 1.f;
		FVector Linear = FVector(0.75);
	};
	TMap<TWeakObjectPtr<UObject>, FLooseCooked> LooseCookedConfigs;
	/** The assets that had no tethers and got some here: mwh.Cloth.Loose 0 takes them out again */
	TSet<TWeakObjectPtr<const UObject>> LooseMadeTethers;
	/** The clothing assets whose cloth hangs loose now: the limits of their last fit are on them (MwhClothLoose::Finish) */
	TSet<TWeakObjectPtr<const UObject>> LooseAssets;

	/** What drives a loose cloth: the spring it was fitted with, its strings' own drive (the config's High; Low without strings of their own), and what its simulation was
	 *  given last: the steps a second that was made for, through which interactor (a cloth made anew has a new one, and the config's values again) */
	struct FLooseDriven
	{
		FLooseSpring Spring;
		FVector2D Strings = FVector2D(1.0, 1.0);
		float GivenHz = 0.f;
		TWeakObjectPtr<UClothingInteractor> By;
	};
	TMap<TWeakObjectPtr<const UObject>, FLooseDriven> LooseDrives;

	/** The weight maps that tell a cloth's strings from the rest in its animation drive and in the drive's damper (EChaosWeightMapTarget::AnimDriveStiffness, AnimDriveDamping:
	 *  the common enum has the second as deprecated, the Chaos cloth reads it) */
	constexpr uint32 LooseStringMaps[2] = { uint32(EWeightMapTargetCommon::AnimDriveStiffness), uint32(EWeightMapTargetCommon::AnimDriveStiffness) + 1u };
	/** The assets that got these maps here, and what their first one held before (the engine puts that one on every cloth, empty: FClothPhysicalMeshData::ClearWeightMaps) */
	TMap<TWeakObjectPtr<const UObject>, TArray<float>> LooseMadeStringMaps;

	/** Makes the maps for the particles of the strings (1 there, 0 on the garment), or takes out what an earlier fit made. True: the asset has them now */
	bool LooseTellStrings(const UObject& Asset, FClothPhysicalMeshData& Physical, TConstArrayView<int32> Strings, bool bTell)
	{
		const TWeakObjectPtr<const UObject> Key(&Asset);
		TArray<float> Before;
		if (LooseMadeStringMaps.RemoveAndCopyValue(Key, Before))
		{
			Physical.WeightMaps.FindOrAdd(LooseStringMaps[0]).Values = Before;
			Physical.WeightMaps.Remove(LooseStringMaps[1]);
		}
		if (!bTell || Strings.IsEmpty() || Physical.WeightMaps.Contains(LooseStringMaps[1]))
		{
			return false;
		}
		LooseMadeStringMaps.Add(Key, Physical.WeightMaps.FindOrAdd(LooseStringMaps[0]).Values);
		for (const uint32 Target : LooseStringMaps)
		{
			TArray<float>& Values = Physical.WeightMaps.FindOrAdd(Target).Values;
			Values.Init(0.f, Physical.Vertices.Num());
			for (const int32 Particle : Strings)
			{
				if (Values.IsValidIndex(Particle))
				{
					Values[Particle] = 1.f;
				}
			}
		}
		return true;
	}

	bool LooseHasLimits(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, int32 Particles)
	{
		return Cloth.bLoose && Particles > 0 && Item.LooseLimits.Num() == Particles;
	}

	/** Triangles by the cells of a grid that their boxes reach, a cell's in the order they came: one array (some 100,000 entries of a map of arrays were made while a garment came on) */
	class FLooseCells
	{
	public:
		void Add(int32 Triangle, const FVector3f& A, const FVector3f& B, const FVector3f& C, float Reach)
		{
			const FIntVector Low = CellOf(FVector3f::Min3(A, B, C) - FVector3f(Reach)), High = CellOf(FVector3f::Max3(A, B, C) + FVector3f(Reach));
			// (a triangle of a mesh gone wrong is left out, not laid into thousands of cells)
			if ((High.X - Low.X) * (High.Y - Low.Y) * (High.Z - Low.Z) > 512)
			{
				return;
			}
			From = Boxes.IsEmpty() ? Low : FIntVector(FMath::Min(From.X, Low.X), FMath::Min(From.Y, Low.Y), FMath::Min(From.Z, Low.Z));
			To = Boxes.IsEmpty() ? High : FIntVector(FMath::Max(To.X, High.X), FMath::Max(To.Y, High.Y), FMath::Max(To.Z, High.Z));
			Boxes.Add({ Triangle, Low, High });
		}

		/** After the last one, before the first is asked for */
		void Sort()
		{
			Size = To - From + FIntVector(1, 1, 1);
			// (a piece of such a mesh lies far away: nothing is near anything)
			if (Boxes.IsEmpty() || double(Size.X) * double(Size.Y) * double(Size.Z) > double(1 << 20))
			{
				Size = FIntVector::ZeroValue;
				return;
			}
			First.SetNumZeroed(Size.X * Size.Y * Size.Z + 1);
			ForEachEntry([this](int32 Cell, int32) { ++First[Cell + 1]; });
			for (int32 Cell = 1; Cell < First.Num(); ++Cell)
			{
				First[Cell] += First[Cell - 1];
			}
			TArray<int32> Next = First;
			Triangles.SetNumUninitialized(First.Last());
			ForEachEntry([this, &Next](int32 Cell, int32 Triangle) { Triangles[Next[Cell]++] = Triangle; });
		}

		TConstArrayView<int32> Near(const FVector3f& Point) const
		{
			const FIntVector Cell = CellOf(Point) - From;
			if (Cell.X < 0 || Cell.Y < 0 || Cell.Z < 0 || Cell.X >= Size.X || Cell.Y >= Size.Y || Cell.Z >= Size.Z)
			{
				return {};
			}
			const int32 Index = (Cell.Z * Size.Y + Cell.Y) * Size.X + Cell.X;
			return TConstArrayView<int32>(Triangles.GetData() + First[Index], First[Index + 1] - First[Index]);
		}

	private:
		struct FReached
		{
			int32 Triangle;
			FIntVector Low, High;
		};

		static FIntVector CellOf(const FVector3f& Point)
		{
			constexpr float CellCm = 4.f;
			return FIntVector(FMath::FloorToInt32(Point.X / CellCm), FMath::FloorToInt32(Point.Y / CellCm), FMath::FloorToInt32(Point.Z / CellCm));
		}

		template <typename FunctionType>
		void ForEachEntry(FunctionType Do) const
		{
			for (const FReached& Box : Boxes)
			{
				for (int32 Z = Box.Low.Z - From.Z; Z <= Box.High.Z - From.Z; ++Z)
				{
					for (int32 Y = Box.Low.Y - From.Y; Y <= Box.High.Y - From.Y; ++Y)
					{
						for (int32 X = Box.Low.X - From.X; X <= Box.High.X - From.X; ++X)
						{
							Do((Z * Size.Y + Y) * Size.X + X, Box.Triangle);
						}
					}
				}
			}
		}

		TArray<FReached> Boxes;
		FIntVector From = FIntVector::ZeroValue, To = FIntVector::ZeroValue, Size = FIntVector::ZeroValue;
		TArray<int32> First, Triangles;
	};
	/** How much of each particle is its garment's hood: whole up to FullCm from the hood's own far particles (its rim beside the neck and the seam round it are in that), none from
	 *  FadeCm further; under 0: out of the mean's reach too */
	TArray<float> LooseHoodShares(TConstArrayView<int32> Core, const FClothPhysicalMeshData& Physical, float Reach)
	{
		constexpr float FullCm = LooseHoodFullCm, FadeCm = LooseHoodFadeCm;
		TArray<float> Share;
		Share.Init(-1.f, Physical.Vertices.Num());
		for (int32 P = 0; P < Share.Num(); ++P)
		{
			float Nearest = TNumericLimits<float>::Max();
			for (const int32 Far : Core)
			{
				Nearest = FMath::Min(Nearest, FVector3f::DistSquared(Physical.Vertices[P], Physical.Vertices[Far]));
			}
			Nearest = FMath::Sqrt(Nearest);
			Share[P] = Nearest < FullCm + FadeCm + Reach ? FMath::Clamp((FullCm + FadeCm - Nearest) / FadeCm, 0.f, 1.f) : -1.f;
		}
		return Share;
	}

	/**
	 * The part of a cloth that is drawn by its mean swing (UMwhGarmentComponent::FMeanSwing). Shares: per particle how much it is of the part (1 all, 0 none but the mean may be
	 * taken from it, under 0: neither). A particle is moved by no more than its own limit and HeldCm: what the shoulders hold stays there. The mean is taken from particles no
	 * nearer to each other than ThinCm: a quarter of them, the same picture
	 */
	TSharedRef<const UMwhGarmentComponent::FMeanSwing, ESPMode::ThreadSafe> LooseMeanSwing(const FMwhOutfitClothFit::FAsset& Item, const UClothingAssetCommon& Asset, const FClothPhysicalMeshData& Physical, float Reach,
		TConstArrayView<float> Shares, const TCHAR* What, const UMwhOutfit* Outfit, double Start, FString& OutLine)
	{
		constexpr float HeldCm = 0.3f, ThinCm = 1.8f;
		const int32 NumParticles = Physical.Vertices.Num();
		const TArray<FVector3f>& At = Physical.Vertices;
		TSharedRef<UMwhGarmentComponent::FMeanSwing, ESPMode::ThreadSafe> Made = MakeShared<UMwhGarmentComponent::FMeanSwing, ESPMode::ThreadSafe>();
		TBitArray<> Hangs(false, NumParticles);
		for (const int32 Particle : Item.Hung)
		{
			if (Particle >= 0 && Particle < NumParticles)
			{
				Hangs[Particle] = true;
			}
		}
		// (the thinned particles by cells of the reach's width: what is near a place lies in the 27 cells about its own)
		const FBox3f Box(At.GetData(), NumParticles);
		const float CellCm = FMath::Max(Reach, ThinCm);
		auto CellAt = [&Box, CellCm](const FVector3f& Place)
		{
			const FVector3f In = (Place - Box.Min) / CellCm;
			return FIntVector(FMath::FloorToInt32(In.X), FMath::FloorToInt32(In.Y), FMath::FloorToInt32(In.Z));
		};
		const FIntVector Size = CellAt(Box.Max) + FIntVector(1);
		TArray<TArray<int32, TInlineAllocator<8>>> Thin;
		Thin.SetNum(Size.X * Size.Y * Size.Z);
		auto ForNear = [&Thin, &CellAt, Size](const FVector3f& Place, auto&& Do)
		{
			const FIntVector Cell = CellAt(Place);
			for (int32 Z = FMath::Max(Cell.Z - 1, 0); Z <= FMath::Min(Cell.Z + 1, Size.Z - 1); ++Z)
			{
				for (int32 Y = FMath::Max(Cell.Y - 1, 0); Y <= FMath::Min(Cell.Y + 1, Size.Y - 1); ++Y)
				{
					for (int32 X = FMath::Max(Cell.X - 1, 0); X <= FMath::Min(Cell.X + 1, Size.X - 1); ++X)
					{
						for (const int32 Q : Thin[(Z * Size.Y + Y) * Size.X + X])
						{
							Do(Q);
						}
					}
				}
			}
		};
		TArray<int32> SlotOf;
		SlotOf.Init(INDEX_NONE, NumParticles);
		auto SlotFor = [&Made, &SlotOf](int32 Particle)
		{
			if (SlotOf[Particle] == INDEX_NONE)
			{
				SlotOf[Particle] = Made->Asked.Add(Particle);
			}
			return SlotOf[Particle];
		};
		for (int32 P = 0; P < NumParticles; ++P)
		{
			if (Hangs[P] || Shares[P] < 0.f)
			{
				continue;
			}
			if (Shares[P] > 0.f)
			{
				Made->Particles.Add(SlotFor(P));
				Made->Share.Add(Shares[P] * Shares[P] * (3.f - 2.f * Shares[P]));
				Made->Limit.Add((Item.LooseLimits[P] < LooseFreeFrom ? 0.f : Item.LooseLimits[P]) + HeldCm);
			}
			bool bAlone = true;
			ForNear(At[P], [&](int32 Q) { bAlone = bAlone && FVector3f::DistSquared(At[Q], At[P]) > ThinCm * ThinCm; });
			if (bAlone)
			{
				const FIntVector Cell = CellAt(At[P]);
				Thin[(Cell.Z * Size.Y + Cell.Y) * Size.X + Cell.X].Add(P);
			}
		}
		for (int32 Index = 0; Index < Made->Particles.Num(); ++Index)
		{
			const FVector3f Place = At[Made->Asked[Made->Particles[Index]]];
			const int32 First = Made->Weight.Num();
			Made->First.Add(First);
			float Sum = 0.f;
			ForNear(Place, [&](int32 Q)
			{
				const float Near = 1.f - FVector3f::DistSquared(At[Q], Place) / (Reach * Reach);
				if (Near > 0.f)
				{
					Made->Of.Add(SlotFor(Q));
					Made->Weight.Add(Near * Near);
					Sum += Near * Near;
				}
			});
			for (int32 K = First; K < Made->Weight.Num(); ++K)
			{
				Made->Weight[K] /= FMath::Max(Sum, 1.e-6f);
			}
		}
		Made->First.Add(Made->Weight.Num());
		// where the bones take them: the asked particles' places as fitted and their bones, each bone of the garment's skeleton once
		TMap<int32, int32> BoneSlot;
		for (const int32 P : Made->Asked)
		{
			Made->Rest.Add(At[P]);
			Made->FirstBone.Add(Made->Bone.Num());
			const FClothVertBoneData& Data = Physical.BoneData[P];
			for (int32 K = 0; K < Data.NumInfluences; ++K)
			{
				if (Data.BoneWeights[K] > 0.f && Asset.UsedBoneIndices.IsValidIndex(Data.BoneIndices[K]))
				{
					const int32 Bone = Asset.UsedBoneIndices[Data.BoneIndices[K]];
					const int32* Known = BoneSlot.Find(Bone);
					Made->Bone.Add(Known ? *Known : BoneSlot.Add(Bone, Made->Bones.Add(Bone)));
					Made->BoneWeight.Add(Data.BoneWeights[K]);
				}
			}
		}
		Made->FirstBone.Add(Made->Bone.Num());
		Made->NumParticles = NumParticles;
		Made->Triangles = TArray<uint32>(Item.NormalsFrom(Physical.Indices));
		OutLine = (FString::Printf(TEXT("UE_RUN MWH_CLOTH_MEAN part=%s outfit=%s asset=%d reach_cm=%.1f particles=%d asked=%d pairs=%d bones=%d ms=%.2f"), What, Outfit ? *Outfit->GetName() : TEXT("none"),
			Item.MeshAsset, Reach, Made->Particles.Num(), Made->Asked.Num(), Made->Of.Num(), Made->Bones.Num(), (FPlatformTime::Seconds() - Start) * 1000.0));
		return Made;
	}
}

void MwhClothLoose::FillSettings(const UMwhOutfit* Outfit, const FReferenceSkeleton* BodyBones, TConstArrayView<FVector3f> Over, FMwhOutfitClothFit& Cloth)
{
	Cloth.bLooseKind = false;
	Cloth.bLoose = false;
	if (!Outfit || !BodyBones || Outfit->bDrapes)
	{
		return;
	}
	const bool bBottom = Outfit->LegacySlot == TEXT("Bottom");
	if (!bBottom && Outfit->LegacySlot != TEXT("Top"))
	{
		return;
	}
	Cloth.bLooseKind = true;
	if (CVarLoose.GetValueOnGameThread() == 0 || LooseSetting(Outfit, TEXT("Loose"), 1.f) == 0.f || (bBottom && CVarLooseBottoms.GetValueOnGameThread() == 0))
	{
		return;
	}
	const float UnderCoat = LooseSetting(Outfit, TEXT("LooseUnderCoat"), CVarLooseUnderCoat.GetValueOnGameThread());
	if (UnderCoat < 0.f && !Over.IsEmpty())
	{
		return;
	}
	MwhOutfitFit::FLooseSettings& Settings = Cloth.Loose;
	Settings = MwhOutfitFit::FLooseSettings();
	Settings.bBottom = bBottom;
	Settings.ArmBones.Init(0, BodyBones->GetRawBoneNum());
	for (int32 Bone = 0; Bone < BodyBones->GetRawBoneNum(); ++Bone)
	{
		const FString Name = BodyBones->GetBoneName(Bone).ToString();
		Settings.ArmBones[Bone] = uint8(Name.StartsWith(TEXT("upperarm")) ? 1 : (Name.StartsWith(TEXT("lowerarm")) || Name.StartsWith(TEXT("hand"))) ? 2 : 0);
	}
	const float OwnHood = LooseSetting(Outfit, TEXT("LooseHood"), -1.f);
	Settings.Hood = OwnHood >= 0.f ? (OwnHood > 0.f ? 1 : 0) : FMath::Clamp(CVarLooseHood.GetValueOnGameThread(), -1, 1);
	Settings.NeckCm = FMath::Clamp(LooseSetting(Outfit, TEXT("LooseNeck"), CVarLooseNeck.GetValueOnGameThread()), 0.f, 30.f);
	Settings.ThroatCm = Settings.NeckCm > 0.f ? FMath::Clamp(LooseSetting(Outfit, TEXT("LooseThroat"), CVarLooseThroat.GetValueOnGameThread()), 0.f, 60.f) : 0.f;
	Settings.Slope = FMath::Clamp(CVarLooseSlope.GetValueOnGameThread(), 0.05f, 2.f);
	Settings.CapCm = FMath::Clamp(LooseSetting(Outfit, TEXT("LooseCap"), CVarLooseCap.GetValueOnGameThread()), 0.f, 30.f);
	Settings.SleeveCapCm = FMath::Clamp(LooseSetting(Outfit, TEXT("LooseSleeveCap"), CVarLooseSleeveCap.GetValueOnGameThread()), 0.f, 30.f);
	Settings.UpperArmCm = FMath::Clamp(LooseSetting(Outfit, TEXT("LooseUpperArm"), CVarLooseUpperArm.GetValueOnGameThread()), 0.f, 30.f);
	Settings.CuffCm = FMath::Clamp(LooseSetting(Outfit, TEXT("LooseCuff"), CVarLooseCuff.GetValueOnGameThread()), 0.f, 30.f);
	Settings.BottomCapCm = FMath::Clamp(LooseSetting(Outfit, TEXT("LooseCap"), CVarLooseBottomCap.GetValueOnGameThread()), 0.f, 30.f);
	Settings.BottomBaseCm = FMath::Clamp(CVarLooseBottomBase.GetValueOnGameThread(), 0.f, 30.f);
	Settings.BottomPerRoom = FMath::Clamp(CVarLooseBottomPerRoom.GetValueOnGameThread(), 0.f, 10.f);
	Settings.BottomBaseRoomCm = FMath::Clamp(CVarLooseBottomBaseRoom.GetValueOnGameThread(), 0.f, 30.f);
	Settings.UnderCoatCm = FMath::Clamp(UnderCoat, 0.f, 30.f);
	if (Settings.UnderCoatCm > 0.f)
	{
		Settings.Over.Append(Over.GetData(), Over.Num());
	}
	Cloth.bLoose = true;
}

void MwhClothLoose::MakeLimits(FMwhOutfitClothFit& Cloth)
{
	for (FMwhOutfitClothFit::FAsset& Item : Cloth.Assets)
	{
		Item.LooseLimits.Reset();
		Item.LooseStats = MwhOutfitFit::FLooseStats();
		if (!Cloth.bLoose || !Item.Indices.IsValid() || Item.Positions.IsEmpty() || Item.Weights.Num() != Item.Positions.Num() || Item.Room.Num() != Item.Positions.Num())
		{
			continue;
		}
		const TArray<uint32>& Triangles = Item.HungIndices.IsEmpty() ? *Item.Indices : Item.HungIndices;
		if (!MwhOutfitFit::LooseLimits(Cloth.Loose, Triangles, Item.Positions, Item.Weights, Item.Room, Item.UnderString, Item.Hung, Item.LooseLimits, Item.LooseStats))
		{
			Item.LooseLimits.Reset();
		}
	}
	// (the coat's vertices were for this alone; the settings stay with the garment)
	Cloth.Loose.Over.Empty();
}

void MwhClothLoose::DrawFreedVertices(FMwhOutfitClothFit& Cloth, int32 Lod, const TArray<TArray<TArray<int32>>>& HungByPiece, TConstArrayView<FVector3f> Positions, TConstArrayView<uint8> PackedTangents,
	bool bHighPrecisionTangents, bool bRefit, TArray<int32>& InOutMappedVertices, TArray<FMeshToMeshVertData>& InOutMapping, TArray<int32>& InOutSkinned)
{
	if (!Cloth.bLooseKind || !Cloth.CookedMaps.IsValid() || !Cloth.CookedMaps->IsValidIndex(Lod))
	{
		return;
	}
	const FMwhOutfitClothFit::FCookedMap& Cooked = (*Cloth.CookedMaps)[Lod];
	const int32 NumCooked = FMath::Min3(Cooked.Vertices.Num(), Cooked.Assets.Num(), Cooked.Entries.Num());
	const int32 NumVertices = Positions.Num();
	// (a piece that hangs, a string, is drawn by its own rule)
	TBitArray<> Hangs(false, NumVertices);
	if (HungByPiece.IsValidIndex(Lod))
	{
		for (const TArray<int32>& Piece : HungByPiece[Lod])
		{
			for (const int32 V : Piece)
			{
				if (V >= 0 && V < NumVertices)
				{
					Hangs[V] = true;
				}
			}
		}
	}
	const bool bDraw = CVarLooseDrawFreed.GetValueOnAnyThread() != 0;
	// (2: the fit's rule for a cloth of two sheets, mwh.Outfit.OneSheet, for the vertices freed here too. The fit knows only the vertices the build draws from the cloth;
	// the ones freed here lie beside them, and an inner one among them is drawn from the inner sheet's own triangle while its neighbour goes with the outer sheet)
	const bool bOuter = CVarLooseDrawFreed.GetValueOnAnyThread() == 2;
	// which asset's cloth each vertex is (none: no cloth, or a piece that hangs)
	TArray<int32> AssetOf;
	AssetOf.Init(INDEX_NONE, NumVertices);
	for (int32 Index = 0; Index < NumCooked; ++Index)
	{
		const int32 V = Cooked.Vertices[Index];
		if (V >= 0 && V < NumVertices && !Hangs[V])
		{
			AssetOf[V] = Cooked.Assets[Index];
		}
	}
	// (the fit draws some vertices from the cloth that the build draws skinned: the ring under free cloth near a hem, MwhOutfitFit::RefitClothMapping's Free. Where these
	// limits free nothing for such a vertex, or the garment has none, it keeps the fit's place: said to be skinned here, it was skinned again after the fit had placed it)
	TBitArray<> FitDraws(false, NumVertices);
	for (int32 Listed = 0; Listed < InOutMappedVertices.Num() && Listed < InOutMapping.Num(); ++Listed)
	{
		const int32 V = InOutMappedVertices[Listed];
		if (V >= 0 && V < NumVertices && InOutMapping[Listed].SourceMeshVertIndices[3] != 0xFFFF)
		{
			FitDraws[V] = true;
		}
	}
	for (FMwhOutfitClothFit::FAsset& Item : Cloth.Assets)
	{
		const bool bLimits = bDraw && Item.Indices.IsValid() && LooseHasLimits(Cloth, Item, Item.Positions.Num());
		// (mwh.Cloth.Loose.HoodShareCm: how much each vertex is of the hood; under 0: neither that nor beside it. Those of it that are drawn skinned get their place on the cloth too)
		const float ShareCm = FMath::Min(CVarLooseHoodShareCm.GetValueOnAnyThread(), 8.f);
		TArray<float> InHood;
		if (bLimits && ShareCm >= 0.5f && CVarLooseHoodCm.GetValueOnAnyThread() >= 0.5f && Item.LooseStats.bHood)
		{
			InHood.Init(-1.f, NumVertices);
			for (int32 V = 0; V < NumVertices; ++V)
			{
				if (AssetOf[V] != Item.MeshAsset)
				{
					continue;
				}
				float Nearest = TNumericLimits<float>::Max();
				for (const int32 Far : Item.LooseStats.HoodCore)
				{
					Nearest = Item.Positions.IsValidIndex(Far) ? FMath::Min(Nearest, FVector3f::DistSquared(Positions[V], Item.Positions[Far])) : Nearest;
				}
				Nearest = FMath::Sqrt(Nearest);
				InHood[V] = Nearest < LooseHoodFullCm + LooseHoodFadeCm + ShareCm ? FMath::Clamp((LooseHoodFullCm + LooseHoodFadeCm - Nearest) / LooseHoodFadeCm, 0.f, 1.f) : -1.f;
			}
		}
		// the vertices the build draws skinned: those the new limits free get their place on the cloth, the others are said to be skinned once more
		TArray<int32> Vertices;
		TArray<FMeshToMeshVertData> Entries;
		TArray<FVector3f> At, Normals, Tangents;
		for (int32 Index = 0; Index < NumCooked; ++Index)
		{
			const int32 V = Cooked.Vertices[Index];
			const FMeshToMeshVertData& Entry = Cooked.Entries[Index];
			if (Cooked.Assets[Index] != Item.MeshAsset || V < 0 || V >= NumVertices || Hangs[V] || Entry.SourceMeshVertIndices[3] != 0xFFFF)
			{
				continue;
			}
			bool bFree = InHood.IsValidIndex(V) && InHood[V] > 0.f;
			for (int32 K = 0; K < 3 && bLimits; ++K)
			{
				const int32 Particle = Entry.SourceMeshVertIndices[K];
				bFree |= Item.LooseLimits.IsValidIndex(Particle) && Item.LooseLimits[Particle] >= LooseFreeFrom;
			}
			if (!bFree)
			{
				if (!FitDraws[V])
				{
					InOutSkinned.Add(V);
				}
				continue;
			}
			Vertices.Add(V);
			FMeshToMeshVertData& Drawn = Entries.Add_GetRef(Entry);
			Drawn.SourceMeshVertIndices[3] = 0;
			Drawn.Weight = 1.f;
			At.Add(Positions[V]);
			Normals.Add(MwhMesh::CookedNormal(PackedTangents.GetData(), bHighPrecisionTangents, V));
			Tangents.Add(MwhMesh::CookedTangent(PackedTangents.GetData(), bHighPrecisionTangents, V));
		}
		int32 FreedOnOuter = 0;
		if (!Vertices.IsEmpty())
		{
			TArray<FMeshToMeshVertData> Mapping = Entries;
			if (bRefit)
			{
				float MostOffCm = 0.f;
				MwhOutfitFit::RefitClothMapping(*Item.Indices, Item.Positions, Vertices, Entries, At, Normals, Tangents, Mapping, MostOffCm, Item.NormalsFrom(*Item.Indices),
					bOuter ? TConstArrayView<uint8>(Item.OuterSheet) : TConstArrayView<uint8>(), &FreedOnOuter);
			}
			InOutMappedVertices.Append(Vertices);
			InOutMapping.Append(Mapping);
		}
		if (!bLimits)
		{
			continue;
		}
		// how far each vertex of this cloth is drawn from it: wholly where its three particles are free, skinned where all are held, between by the share that lies on held ones
		// (counted once a vertex, as its last entry says, 1 drawn from the cloth, 2 skinned: with the mapping made again the fit lists the vertices the build draws skinned
		// too, and one freed above is listed a second time. Counted an entry, the Crewneck T-Shirt's line said 19633 vertices, 11666 of them skinned: it has 12027)
		TArray<uint8> LastSays;
		LastSays.Init(0, NumVertices);
		for (int32 Index = 0; Index < InOutMappedVertices.Num() && Index < InOutMapping.Num(); ++Index)
		{
			const int32 V = InOutMappedVertices[Index];
			if (!AssetOf.IsValidIndex(V) || AssetOf[V] != Item.MeshAsset)
			{
				continue;
			}
			FMeshToMeshVertData& Entry = InOutMapping[Index];
			const float Share[3] = { Entry.PositionBaryCoordsAndDist.X, Entry.PositionBaryCoordsAndDist.Y, Entry.PositionBaryCoordsAndDist.Z };
			float Held = 0.f;
			int32 NumHeld = 0;
			for (int32 K = 0; K < 3; ++K)
			{
				const int32 Particle = Entry.SourceMeshVertIndices[K];
				if (!Item.LooseLimits.IsValidIndex(Particle) || Item.LooseLimits[Particle] < LooseFreeFrom)
				{
					Held += Share[K];
					++NumHeld;
				}
			}
			Entry.SourceMeshVertIndices[3] = NumHeld == 3 ? uint16(0xFFFF) : NumHeld == 0 ? uint16(0) : uint16(FMath::Clamp(Held, 0.f, 1.f) * 65535.f);
			LastSays[V] = uint8(Entry.SourceMeshVertIndices[3] == 0xFFFF ? 2 : 1);
		}
		if (!InHood.IsEmpty())
		{
			// (a vertex in no list is drawn skinned; one listed twice as its last entry says)
			TArray<float> FromCloth;
			FromCloth.SetNumZeroed(NumVertices);
			for (int32 Index = 0; Index < InOutMappedVertices.Num() && Index < InOutMapping.Num(); ++Index)
			{
				if (InHood.IsValidIndex(InOutMappedVertices[Index]))
				{
					FromCloth[InOutMappedVertices[Index]] = 1.f - InOutMapping[Index].SourceMeshVertIndices[3] / 65535.f;
				}
			}
			TArray<int32> Beside;
			TArray<FVector3f> Places;
			for (int32 V = 0; V < NumVertices; ++V)
			{
				if (InHood[V] >= 0.f)
				{
					Beside.Add(V);
					Places.Add(Positions[V]);
				}
			}
			const FMwhPointCells Cells(Places, ShareCm);
			TArray<float> Evened = FromCloth;
			for (const int32 V : Beside)
			{
				if (InHood[V] <= 0.f)
				{
					continue;
				}
				float Sum = 0.f, Weights = 0.f;
				Cells.ForEachAbout(FBox3f(Positions[V] - FVector3f(ShareCm), Positions[V] + FVector3f(ShareCm)), [&](int32 Which, const FVector3f& Place)
					{
						const float Near = 1.f - FVector3f::DistSquared(Place, Positions[V]) / (ShareCm * ShareCm);
						if (Near > 0.f)
						{
							Sum += Near * Near * FromCloth[Beside[Which]];
							Weights += Near * Near;
						}
					});
				Evened[V] = Weights > 0.f ? FMath::Lerp(FromCloth[V], Sum / Weights, InHood[V]) : FromCloth[V];
			}
			for (int32 Index = 0; Index < InOutMappedVertices.Num() && Index < InOutMapping.Num(); ++Index)
			{
				const int32 V = InOutMappedVertices[Index];
				if (InHood.IsValidIndex(V) && InHood[V] > 0.f)
				{
					InOutMapping[Index].SourceMeshVertIndices[3] = uint16(FMath::RoundToInt32(FMath::Clamp(1.f - Evened[V], 0.f, 1.f) * 65535.f));
					LastSays[V] = uint8(InOutMapping[Index].SourceMeshVertIndices[3] == 0xFFFF ? 2 : 1);
				}
			}
		}
		if (Lod == 0)
		{
			int32 Counted = 0, Skinned = 0;
			for (const uint8 Says : LastSays)
			{
				Counted += Says != 0 ? 1 : 0;
				Skinned += Says == 2 ? 1 : 0;
			}
			// (the vertices said to be skinned above, in no list, are this cloth's too)
			int32 StillSkinned = 0;
			for (int32 Index = 0; Index < NumCooked; ++Index)
			{
				const int32 V = Cooked.Vertices[Index];
				StillSkinned += Cooked.Assets[Index] == Item.MeshAsset && AssetOf.IsValidIndex(V) && AssetOf[V] == Item.MeshAsset && Cooked.Entries[Index].SourceMeshVertIndices[3] == 0xFFFF
					&& LastSays[V] == 0 ? 1 : 0;
			}
			Item.LooseStats.FreedVertices = Vertices.Num();
			Item.LooseStats.FreedOnOuter = FreedOnOuter;
			Item.LooseStats.ClothVertices = Counted + StillSkinned;
			Item.LooseStats.SkinnedVertices = Skinned + StillSkinned;
		}
	}
}

void MwhClothLoose::TakeLimits(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, FClothPhysicalMeshData& Physical)
{
	FPointWeightMap* Limits = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance);
	if (Limits && LooseHasLimits(Cloth, Item, Physical.Vertices.Num()) && Limits->Values.Num() == Item.LooseLimits.Num())
	{
		// (a string's particles get theirs from AMwhLiveFace::MakeOutfitCloth, right after this)
		Limits->Values = Item.LooseLimits;
	}
}

void MwhClothLoose::Shape(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit, UClothingAssetCommon& Asset, FClothPhysicalMeshData& Physical)
{
	const FPointWeightMap* Limits = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance);
	const bool bApply = Limits && LooseHasLimits(Cloth, Item, Physical.Vertices.Num()) && Limits->Values.Num() == Item.LooseLimits.Num();
	const FLooseSpring Spring = LooseSpringOf(Outfit, Cloth.Loose.bBottom);
	const TWeakObjectPtr<const UObject> AssetKey(&Asset);
	const bool bStrings = LooseTellStrings(Asset, Physical, Item.Hung, bApply && CVarLooseStrings.GetValueOnGameThread() != 0);
	LooseDrives.Remove(AssetKey);
	for (const TPair<FName, TObjectPtr<UClothConfigBase>>& Config : Asset.ClothConfigs)
	{
		UObject* Object = Config.Value.Get();
		if (!Object || Object->GetClass()->GetName() != TEXT("ChaosClothConfig"))
		{
			continue;
		}
		const TWeakObjectPtr<UObject> Key(Object);
		const FLooseCooked* Known = LooseCookedConfigs.Find(Key);
		if (bApply)
		{
			if (!Known)
			{
				FLooseCooked Cooked;
				Cooked.Gravity = LooseGetFloat(Object, TEXT("GravityScale"), Cooked.Gravity);
				Cooked.Angular = LooseGetFloat(Object, TEXT("AngularVelocityScale"), Cooked.Angular);
				Cooked.Bending = LooseGetLow(Object, TEXT("BendingStiffnessWeighted"), Cooked.Bending);
				Cooked.Area = LooseGetLow(Object, TEXT("AreaStiffnessWeighted"), Cooked.Area);
				if (const FVector* Linear = LooseVectorOf(Object, TEXT("LinearVelocityScale")))
				{
					Cooked.Linear = *Linear;
				}
				Known = &LooseCookedConfigs.Add(Key, Cooked);
			}
			const float Inertia = FMath::Clamp(CVarLooseInertia.GetValueOnGameThread(), 0.f, 1.f);
			LooseSetLow(Object, TEXT("AreaStiffnessWeighted"), CVarLooseAreaSprings.GetValueOnGameThread() != 0 ? Known->Area : 0.f);
			FLooseDriven& Driven = LooseDrives.Add(AssetKey);
			Driven.Spring = Spring;
			Driven.GivenHz = Spring.StepHz;
			if (bStrings)
			{
				// (what SetClothConfigs set just before this is the pull the strings had, and keep)
				Driven.Strings = FVector2D(LooseGetLow(Object, TEXT("AnimDriveStiffness"), 0.f), LooseGetLow(Object, TEXT("AnimDriveDamping"), 0.f));
				LooseSetLow(Object, TEXT("AnimDriveStiffness"), float(Driven.Strings.X), TEXT("High"));
				LooseSetLow(Object, TEXT("AnimDriveDamping"), float(Driven.Strings.Y), TEXT("High"));
			}
			LooseSetLow(Object, TEXT("AnimDriveStiffness"), Spring.Drive);
			LooseSetLow(Object, TEXT("AnimDriveDamping"), Spring.Damping);
			LooseSetFloat(Object, TEXT("DampingCoefficient"), FMath::Clamp(CVarLooseDamping.GetValueOnGameThread(), 0.f, 1.f));
			LooseSetFloat(Object, TEXT("GravityScale"), FMath::Clamp(LooseSetting(Outfit, TEXT("LooseGravity"), CVarLooseGravity.GetValueOnGameThread()), 0.f, 10.f));
			LooseSetFloat(Object, TEXT("AngularVelocityScale"), Inertia);
			LooseSetLow(Object, TEXT("BendingStiffnessWeighted"), FMath::Clamp(CVarLooseBending.GetValueOnGameThread(), 0.f, 1.f));
			if (FVector* Linear = LooseVectorOf(Object, TEXT("LinearVelocityScale")))
			{
				*Linear = FVector(double(Inertia));
			}
		}
		else if (Known)
		{
			// (the drive, its damping and the damping coefficient are SetClothConfigs', set just before this)
			LooseSetFloat(Object, TEXT("GravityScale"), Known->Gravity);
			LooseSetFloat(Object, TEXT("AngularVelocityScale"), Known->Angular);
			LooseSetLow(Object, TEXT("BendingStiffnessWeighted"), Known->Bending);
			LooseSetLow(Object, TEXT("AreaStiffnessWeighted"), Known->Area);
			if (FVector* Linear = LooseVectorOf(Object, TEXT("LinearVelocityScale")))
			{
				*Linear = Known->Linear;
			}
		}
	}
}

MwhClothLoose::FFinished MwhClothLoose::Finish(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit, FClothPhysicalMeshData& Physical)
{
	FFinished Out;
	const FPointWeightMap* Limits = Physical.FindWeightMap(EWeightMapTargetCommon::MaxDistance);
	if (!Limits || !LooseHasLimits(Cloth, Item, Physical.Vertices.Num()) || Limits->Values.Num() != Item.LooseLimits.Num())
	{
		return Out;
	}
	Out.bLoose = true;
	if (FPointWeightMap* Backstop = Physical.FindWeightMap(EWeightMapTargetCommon::BackstopDistance); Backstop && Item.Room.Num() == Physical.Vertices.Num() && Backstop->Values.Num() == Item.Room.Num())
	{
		TBitArray<> Hangs(false, Item.Room.Num());
		for (const int32 Particle : Item.Hung)
		{
			if (Particle >= 0 && Particle < Item.Room.Num())
			{
				Hangs[Particle] = true;
			}
		}
		const float Gap = 0.1f * FMath::Max(LooseSetting(Outfit, TEXT("LooseBackstopGapMm"), CVarLooseBackstopGap.GetValueOnAnyThread()), 0.f);
		for (int32 Particle = 0; Particle < Item.Room.Num(); ++Particle)
		{
			if (!Hangs[Particle])
			{
				Backstop->Values[Particle] = FMath::Max(0.f, Item.Room[Particle] - Gap);
			}
		}
	}
	Out.Had = Physical.EuclideanTethers.Tethers.Num() + Physical.GeodesicTethers.Tethers.Num();
	if (Out.Had == 0 && CVarLooseTethers.GetValueOnAnyThread() != 0)
	{
		const double Start = FPlatformTime::Seconds();
		Physical.CalculateTethers(/*bUseEuclideanDistance*/ false, /*bUseGeodesicDistance*/ true);
		Out.TetherMs = (FPlatformTime::Seconds() - Start) * 1000.0;
		Out.bMade = true;
	}
	return Out;
}

void MwhClothLoose::Note(const FFinished& Finished, const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit, const UClothingAssetCommon& Asset, FClothPhysicalMeshData& Physical)
{
	if (!Finished.bLoose)
	{
		LooseAssets.Remove(TWeakObjectPtr<const UObject>(&Asset));
		if (LooseMadeTethers.Remove(TWeakObjectPtr<const UObject>(&Asset)) > 0)
		{
			// (as cooked: none)
			Physical.EuclideanTethers.Tethers.Reset();
			Physical.GeodesicTethers.Tethers.Reset();
		}
		return;
	}
	LooseAssets.Add(TWeakObjectPtr<const UObject>(&Asset));
	if (Finished.bMade)
	{
		LooseMadeTethers.Add(TWeakObjectPtr<const UObject>(&Asset));
	}
	const FLooseSpring Spring = LooseSpringOf(Outfit, Cloth.Loose.bBottom);
	const MwhOutfitFit::FLooseStats& Stats = Item.LooseStats;
	const int32 NumStrings = LooseMadeStringMaps.Contains(TWeakObjectPtr<const UObject>(&Asset)) ? Item.Hung.Num() : 0;
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_CLOTH_LOOSE outfit=%s asset=%d bottom=%d hood=%d hood_far=%d top_z=%.1f particles=%d anchors=%d kinematic=%d at_least=%d free=%d unreached=%d under_coat=%d strings=%d "
		"limit_mean=%.2f limit_most=%.2f vertices=%d drawn_skinned=%d freed=%d hz=%.2f ratio=%.2f step_hz=%.0f drive=%.4f drive_damping=%.4f tethers_before=%d tethers=%d made=%d tether_ms=%.2f freed_on_outer=%d neck=%d"),
		Outfit ? *Outfit->GetName() : TEXT("none"), Item.MeshAsset, Cloth.Loose.bBottom ? 1 : 0, Stats.bHood ? 1 : 0, Stats.HoodFar, Stats.TopZ, Item.LooseLimits.Num(), Stats.Anchors,
		Stats.Kinematic, Stats.AtLeast, Stats.Free, Stats.Unreached, Stats.UnderCoat, NumStrings, Stats.MeanCm, Stats.MostCm, Stats.ClothVertices, Stats.SkinnedVertices, Stats.FreedVertices, Spring.Hz, Spring.Ratio,
		Spring.StepHz, Spring.Drive, Spring.Damping, Finished.Had, Physical.EuclideanTethers.Tethers.Num() + Physical.GeodesicTethers.Tethers.Num(), Finished.bMade ? 1 : 0, Finished.TetherMs, Stats.FreedOnOuter, Stats.Neck));
}

void MwhClothLoose::Sew(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit, FClothPhysicalMeshData& Physical, TArray<uint32>& OutNormalsFrom, FString& OutLine)
{
	const int32 Mode = CVarLooseSewn.GetValueOnAnyThread();
	const int32 NumParticles = Physical.Vertices.Num();
	const int32 Before = Physical.Indices.Num();
	// (the triangles are the cooked ones again in every fit, MwhLiveSecondary.cpp: only then is nothing sewn twice. The component must be ours: it takes the sewing out of the normals)
	if (Mode == 0 || Item.Pleats.IsValid() || !Item.Indices.IsValid() || !LooseHasLimits(Cloth, Item, NumParticles) || Before < 3
		|| Before != (Item.HungIndices.IsEmpty() ? Item.Indices->Num() : Item.HungIndices.Num()))
	{
		return;
	}
	const double Start = FPlatformTime::Seconds();
	const float Reach = 0.1f * FMath::Clamp(CVarLooseSewnReach.GetValueOnAnyThread(), 0.f, 30.f);
	const TArray<FVector3f>& At = Physical.Vertices;
	const int32 NumTriangles = Before / 3;
	for (const uint32 Corner : Physical.Indices)
	{
		if (Corner >= uint32(NumParticles))
		{
			return;
		}
	}
	// each particle's triangles (a list per particle in one array), and the particles of the edges that one triangle alone has
	TArray<int32> First, Of;
	First.Init(0, NumParticles + 1);
	for (int32 I = 0; I < 3 * NumTriangles; ++I)
	{
		++First[Physical.Indices[I] + 1];
	}
	for (int32 P = 0; P < NumParticles; ++P)
	{
		First[P + 1] += First[P];
	}
	Of.SetNumUninitialized(3 * NumTriangles);
	{
		TArray<int32> Fill(First);
		for (int32 I = 0; I < 3 * NumTriangles; ++I)
		{
			Of[Fill[Physical.Indices[I]]++] = I / 3;
		}
	}
	TMap<uint64, int32> EdgeTriangles;
	EdgeTriangles.Reserve(2 * NumTriangles);
	auto EdgeKey = [](uint32 A, uint32 B) { return (uint64(FMath::Min(A, B)) << 32) | uint64(FMath::Max(A, B)); };
	for (int32 T = 0; T < NumTriangles; ++T)
	{
		for (int32 K = 0; K < 3; ++K)
		{
			++EdgeTriangles.FindOrAdd(EdgeKey(Physical.Indices[3 * T + K], Physical.Indices[3 * T + (K + 1) % 3]));
		}
	}
	TBitArray<> Open(false, NumParticles), Hangs(false, NumParticles), Tied(false, NumParticles);
	int32 NumOpen = 0;
	for (const TPair<uint64, int32>& Edge : EdgeTriangles)
	{
		if (Edge.Value == 1)
		{
			Open[int32(Edge.Key >> 32)] = true;
			Open[int32(Edge.Key & 0xFFFFFFFFu)] = true;
		}
	}
	// (Mode 3: a garment with an open edge that runs down it: 23 to 46 cm on the Shirt, on 1.5 m of a woman as on a man; a hood's rim, a neck, a hem and a cuff: 12 at most)
	if (Mode == 3)
	{
		constexpr float FrontCm = 18.f;
		TArray<int32> Chain;
		Chain.SetNumUninitialized(NumParticles);
		for (int32 P = 0; P < NumParticles; ++P)
		{
			Chain[P] = P;
		}
		auto RootOf = [&Chain](int32 P)
			{
				while (Chain[P] != P)
				{
					Chain[P] = Chain[Chain[P]];
					P = Chain[P];
				}
				return P;
			};
		for (const TPair<uint64, int32>& Edge : EdgeTriangles)
		{
			if (Edge.Value == 1)
			{
				Chain[RootOf(int32(Edge.Key >> 32))] = RootOf(int32(Edge.Key & 0xFFFFFFFFu));
			}
		}
		TArray<float> Low, High;
		Low.Init(TNumericLimits<float>::Max(), NumParticles);
		High.Init(TNumericLimits<float>::Lowest(), NumParticles);
		bool bFront = false;
		for (int32 P = 0; P < NumParticles; ++P)
		{
			if (Open[P])
			{
				const int32 Root = RootOf(P);
				Low[Root] = FMath::Min(Low[Root], At[P].Z);
				High[Root] = FMath::Max(High[Root], At[P].Z);
				bFront |= High[Root] - Low[Root] > FrontCm;
			}
		}
		if (!bFront)
		{
			return;
		}
	}
	// (... and of it what lies within eight rings of an open edge)
	TBitArray<> Lap(Open);
	for (int32 Step = 0; Mode == 3 && Step < 8; ++Step)
	{
		const TBitArray<> Was(Lap);
		for (int32 T = 0; T < NumTriangles; ++T)
		{
			const int32 A = int32(Physical.Indices[3 * T]), B = int32(Physical.Indices[3 * T + 1]), C = int32(Physical.Indices[3 * T + 2]);
			if (Was[A] || Was[B] || Was[C])
			{
				Lap[A] = true;
				Lap[B] = true;
				Lap[C] = true;
			}
		}
	}
	// (a string swings on the cloth it lies on)
	for (const int32 Particle : Item.Hung)
	{
		if (Particle >= 0 && Particle < NumParticles)
		{
			Hangs[Particle] = true;
		}
	}
	// the triangles by the cells their boxes reach, a box wider by the reach
	FLooseCells Cells;
	for (int32 T = 0; T < NumTriangles; ++T)
	{
		const FVector3f& A = At[Physical.Indices[3 * T]], & B = At[Physical.Indices[3 * T + 1]], & C = At[Physical.Indices[3 * T + 2]];
		Cells.Add(T, A, B, C, Reach);
	}
	Cells.Sort();
	auto IsFree = [&Item](int32 Particle) { return Item.LooseLimits[Particle] >= LooseFreeFrom; };
	// (what is near along the cloth is no other part: three edges round the particle)
	constexpr int32 Rings = 3;
	TArray<int32> NearStamp, Ring, Next;
	NearStamp.Init(-1, NumParticles);
	TArray<uint32> Sewing;
	int32 Pairs = 0;
	float MostCm = 0.f;
	for (int32 P = 0; P < NumParticles; ++P)
	{
		NumOpen += Open[P] ? 1 : 0;
		if (Hangs[P] || Tied[P] || First[P] == First[P + 1] || (Mode == 1 && !Open[P]) || (Mode == 3 && !Lap[P]))
		{
			continue;
		}
		const TConstArrayView<int32> Cell = Cells.Near(At[P]);
		if (Cell.IsEmpty())
		{
			continue;
		}
		Ring.Reset();
		Ring.Add(P);
		NearStamp[P] = P;
		for (int32 Step = 0; Step < Rings; ++Step)
		{
			Next.Reset();
			for (const int32 Q : Ring)
			{
				for (int32 K = First[Q]; K < First[Q + 1]; ++K)
				{
					for (int32 Corner = 0; Corner < 3; ++Corner)
					{
						const int32 R = int32(Physical.Indices[3 * Of[K] + Corner]);
						if (NearStamp[R] != P)
						{
							NearStamp[R] = P;
							Next.Add(R);
						}
					}
				}
			}
			Swap(Ring, Next);
		}
		int32 Best = INDEX_NONE;
		float BestSquared = Reach * Reach;
		for (const int32 T : Cell)
		{
			const int32 A = int32(Physical.Indices[3 * T]), B = int32(Physical.Indices[3 * T + 1]), C = int32(Physical.Indices[3 * T + 2]);
			if (NearStamp[A] == P || NearStamp[B] == P || NearStamp[C] == P || Hangs[A] || Hangs[B] || Hangs[C] || (Mode == 3 && !Lap[A] && !Lap[B] && !Lap[C]))
			{
				continue;
			}
			const float Squared = FVector3f::DistSquared(FVector3f(FMath::ClosestPointOnTriangleToPoint(FVector(At[P]), FVector(At[A]), FVector(At[B]), FVector(At[C]))), At[P]);
			if (Squared < BestSquared)
			{
				BestSquared = Squared;
				Best = T;
			}
		}
		if (Best == INDEX_NONE)
		{
			continue;
		}
		const int32 Corners[3] = { int32(Physical.Indices[3 * Best]), int32(Physical.Indices[3 * Best + 1]), int32(Physical.Indices[3 * Best + 2]) };
		// (held on both sides: nothing comes apart there)
		if (!IsFree(P) && !IsFree(Corners[0]) && !IsFree(Corners[1]) && !IsFree(Corners[2]))
		{
			continue;
		}
		int32 Made = 0;
		for (int32 K = 0; K < 3; ++K)
		{
			const int32 A = Corners[K], B = Corners[(K + 1) % 3];
			// (a particle over the triangle's edge makes no triangle with it)
			if (FVector3f::CrossProduct(At[B] - At[A], At[P] - At[A]).SizeSquared() > FMath::Square(0.05f))
			{
				Sewing.Append({ uint32(A), uint32(B), uint32(P) });
				++Made;
			}
		}
		if (Made > 0)
		{
			++Pairs;
			MostCm = FMath::Max(MostCm, FMath::Sqrt(BestSquared));
			Tied[P] = true;
			// (one seam for two layers: what it was sewn to is not sewn back)
			Tied[Corners[0]] = true;
			Tied[Corners[1]] = true;
			Tied[Corners[2]] = true;
		}
	}
	if (!Sewing.IsEmpty())
	{
		Physical.Indices.Append(Sewing);
		// the normals drawn are the cloth's own triangles': the fit placed the vertices by those
		OutNormalsFrom = TArray<uint32>(TConstArrayView<uint32>(Physical.Indices).Left(Item.NormalIndices > 0 ? FMath::Min(Item.NormalIndices, Before) : Before));
	}
	OutLine = (FString::Printf(TEXT("UE_RUN MWH_CLOTH_SEWN outfit=%s asset=%d mode=%d reach_cm=%.2f particles=%d open=%d triangles=%d pairs=%d sewing_triangles=%d furthest_cm=%.2f ms=%.2f"),
		Outfit ? *Outfit->GetName() : TEXT("none"), Item.MeshAsset, Mode, Reach, NumParticles, NumOpen, NumTriangles, Pairs, Sewing.Num() / 3, MostCm, (FPlatformTime::Seconds() - Start) * 1000.0));
}

TSharedPtr<const UMwhGarmentComponent::FClothFollowers, ESPMode::ThreadSafe> MwhClothLoose::Follow(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit,
	const FClothPhysicalMeshData& Physical, FString& OutLine)
{
	const int32 Mode = CVarLooseFollow.GetValueOnAnyThread();
	const int32 NumParticles = Physical.Vertices.Num();
	const int32 NumTriangles = Physical.Indices.Num() / 3;
	bool bFits = Mode != 0 && !Item.Pleats.IsValid() && Item.Indices.IsValid() && LooseHasLimits(Cloth, Item, NumParticles) && NumTriangles > 0
		&& Physical.Indices.Num() == (Item.HungIndices.IsEmpty() ? Item.Indices->Num() : Item.HungIndices.Num());
	for (int32 I = 0; bFits && I < 3 * NumTriangles; ++I)
	{
		bFits = Physical.Indices[I] < uint32(NumParticles);
	}
	if (!bFits)
	{
		return nullptr;
	}
	const double Start = FPlatformTime::Seconds();
	const float Reach = 0.1f * FMath::Clamp(CVarLooseFollowReach.GetValueOnAnyThread(), 0.f, 40.f);
	const TArray<FVector3f>& At = Physical.Vertices;
	const TArray<uint32>& Corner = Physical.Indices;
	// (through the outer sheet by this much at the fit an inner particle still counts as under it; a lap lies this far under at least; a triangle that leads is no sliver:
	// twice its area in cm2; a place this far past its triangle's edges, in edge lengths, is none; a lap's parts face the same way; rings from an open edge that are "near" it)
	// (a sliver: twice its area under SliverShape of its longest edge's square, a tenth as high as long. A hem's rim is a ribbon of them, 664 of the T-shirt's 3524 triangles: its
	// particles are no sheet's, they follow as the inner sheet does. Within CloseCm of the sheet a particle follows it from whatever side; a lap is this near at most)
	constexpr float ThroughCm = 0.3f, LapFromCm = 0.01f, SliverShape = 0.12f, CloseCm = 0.5f, LapReachCm = 1.5f, MostPast = 0.5f, SameFacing = 0.5f;
	// (four rings: the Shirt's lap is wider than two; offline on the heavy woman's dumps 53 particles follow instead of 36, the strip's torn edges in the Walk 88 -> 35 instead of 55)
	constexpr int32 OpenRings = 4, PartRings = 3, MostLevels = 6;
	// each particle's triangles (a list per particle in one array)
	TArray<int32> First, Of;
	First.Init(0, NumParticles + 1);
	for (int32 I = 0; I < 3 * NumTriangles; ++I)
	{
		++First[Corner[I] + 1];
	}
	for (int32 P = 0; P < NumParticles; ++P)
	{
		First[P + 1] += First[P];
	}
	Of.SetNumUninitialized(3 * NumTriangles);
	{
		TArray<int32> Fill(First);
		for (int32 I = 0; I < 3 * NumTriangles; ++I)
		{
			Of[Fill[Corner[I]]++] = I / 3;
		}
	}
	// the triangles' unit normals (into the body on the outer sheet), which of them lead, and the particles' own normals and sheet
	TArray<FVector3f> Facing, Normal;
	Facing.SetNumUninitialized(NumTriangles);
	Normal.Init(FVector3f::ZeroVector, NumParticles);
	TBitArray<> Leads(false, NumTriangles), OnOuter(false, NumParticles), Hangs(false, NumParticles), Open(false, NumParticles);
	int32 NumLeading = 0;
	for (const int32 Particle : Item.Hung)
	{
		if (Particle >= 0 && Particle < NumParticles)
		{
			Hangs[Particle] = true;
		}
	}
	// (the fit's flags are the cooked triangles'. MwhOutfitFit::HangParticles leaves the strings' triangles out of these and puts the ribbons' behind the rest)
	TArray<uint8> Outer;
	if (!Item.OuterSheet.IsEmpty() && 3 * Item.OuterSheet.Num() == Item.Indices->Num())
	{
		Outer.Reserve(FMath::Max(NumTriangles, Item.OuterSheet.Num()));
		for (int32 T = 0; T < Item.OuterSheet.Num(); ++T)
		{
			if (Item.HungIndices.IsEmpty() || !Hangs[int32((*Item.Indices)[3 * T])])
			{
				Outer.Add(Item.OuterSheet[T]);
			}
		}
		Outer.SetNumZeroed(NumTriangles);
	}
	const bool bSheets = Outer.Num() == NumTriangles;
	// (mwh.Cloth.Loose.FollowSmall: twice the area under which a triangle of the outer sheet leads nothing, by the median of those that are no slivers)
	float SmallSize = 0.f;
	int32 NumSmall = 0;
	if (const float SmallShare = FMath::Clamp(CVarLooseFollowSmall.GetValueOnAnyThread(), 0.f, 0.5f); SmallShare > 0.f)
	{
		TArray<float> Sizes;
		Sizes.Reserve(NumTriangles);
		for (int32 T = 0; T < NumTriangles; ++T)
		{
			const FVector3f& A = At[Corner[3 * T]], & B = At[Corner[3 * T + 1]], & C = At[Corner[3 * T + 2]];
			const float Size = FVector3f::CrossProduct(B - A, C - A).Size();
			if ((!bSheets || Outer[T] != 0) && Size > 0.02f && Size > SliverShape * FMath::Max3(FVector3f::DistSquared(A, B), FVector3f::DistSquared(B, C), FVector3f::DistSquared(C, A)))
			{
				Sizes.Add(Size);
			}
		}
		if (!Sizes.IsEmpty())
		{
			Sizes.Sort();
			SmallSize = SmallShare * Sizes[Sizes.Num() / 2];
		}
	}
	TMap<uint64, int32> EdgeTriangles;
	EdgeTriangles.Reserve(2 * NumTriangles);
	auto EdgeKey = [](uint32 From, uint32 To) { return (uint64(FMath::Min(From, To)) << 32) | uint64(FMath::Max(From, To)); };
	for (int32 T = 0; T < NumTriangles; ++T)
	{
		const uint32 I0 = Corner[3 * T], I1 = Corner[3 * T + 1], I2 = Corner[3 * T + 2];
		const FVector3f Cross = FVector3f::CrossProduct(At[I1] - At[I0], At[I2] - At[I0]);
		const float Size = Cross.Size();
		Facing[T] = Size > 1e-6f ? Cross / Size : FVector3f::ZeroVector;
		Normal[I0] += Facing[T];
		Normal[I1] += Facing[T];
		Normal[I2] += Facing[T];
		const bool bOuter = !bSheets || Outer[T] != 0;
		const bool bShaped = Size > 0.02f && Size > SliverShape * FMath::Max3(FVector3f::DistSquared(At[I0], At[I1]), FVector3f::DistSquared(At[I1], At[I2]), FVector3f::DistSquared(At[I2], At[I0]));
		const bool bFat = bShaped && Size >= SmallSize;
		NumSmall += bOuter && bShaped && !bFat ? 1 : 0;
		if (bOuter && bFat)
		{
			OnOuter[I0] = true;
			OnOuter[I1] = true;
			OnOuter[I2] = true;
		}
		Leads[T] = bOuter && bFat;
		NumLeading += Leads[T] ? 1 : 0;
		for (int32 K = 0; K < 3; ++K)
		{
			++EdgeTriangles.FindOrAdd(EdgeKey(Corner[3 * T + K], Corner[3 * T + (K + 1) % 3]));
		}
	}
	for (FVector3f& N : Normal)
	{
		N = N.GetSafeNormal();
	}
	TArray<int32> Ring, Next;
	for (const TPair<uint64, int32>& Edge : EdgeTriangles)
	{
		if (Edge.Value == 1)
		{
			for (const int32 End : { int32(Edge.Key >> 32), int32(Edge.Key & 0xFFFFFFFFu) })
			{
				if (!Open[End])
				{
					Open[End] = true;
					Ring.Add(End);
				}
			}
		}
	}
	TBitArray<> NearOpen(Open);
	for (int32 Step = 0; Step < OpenRings; ++Step)
	{
		Next.Reset();
		for (const int32 Q : Ring)
		{
			for (int32 K = First[Q]; K < First[Q + 1]; ++K)
			{
				for (int32 Which = 0; Which < 3; ++Which)
				{
					const int32 R = int32(Corner[3 * Of[K] + Which]);
					if (!NearOpen[R])
					{
						NearOpen[R] = true;
						Next.Add(R);
					}
				}
			}
		}
		Swap(Ring, Next);
	}
	// the leading triangles by the cells their boxes reach, a box wider by the reach
	FLooseCells Cells;
	for (int32 T = 0; T < NumTriangles; ++T)
	{
		if (!Leads[T])
		{
			continue;
		}
		const FVector3f& A = At[Corner[3 * T]], & B = At[Corner[3 * T + 1]], & C = At[Corner[3 * T + 2]];
		Cells.Add(T, A, B, C, Reach);
	}
	Cells.Sort();
	auto IsFree = [&Item](int32 Particle) { return Item.LooseLimits[Particle] >= LooseFreeFrom; };
	struct FLed
	{
		int32 Particle;
		int32 Triangle;
		FVector3f Place;
		float Dist;
	};
	TArray<FLed> Led;
	TArray<int32> NearStamp, Level;
	NearStamp.Init(-1, NumParticles);
	Level.Init(0, NumParticles);
	int32 NumInner = 0, InnerFollow = 0, Laps = 0;
	float DeepestCm = 0.f;
	for (int32 P = 0; P < NumParticles; ++P)
	{
		if (Hangs[P] || First[P] == First[P + 1])
		{
			continue;
		}
		const bool bInner = !OnOuter[P];
		NumInner += bInner ? 1 : 0;
		if (bInner ? (Mode & 1) == 0 : ((Mode & 2) == 0 || !NearOpen[P]))
		{
			continue;
		}
		const TConstArrayView<int32> Cell = Cells.Near(At[P]);
		if (Cell.IsEmpty())
		{
			continue;
		}
		if (!bInner)
		{
			// (what is near along the cloth is no other part)
			Ring.Reset();
			Ring.Add(P);
			NearStamp[P] = P;
			for (int32 Step = 0; Step < PartRings; ++Step)
			{
				Next.Reset();
				for (const int32 Q : Ring)
				{
					for (int32 K = First[Q]; K < First[Q + 1]; ++K)
					{
						for (int32 Which = 0; Which < 3; ++Which)
						{
							const int32 R = int32(Corner[3 * Of[K] + Which]);
							if (NearStamp[R] != P)
							{
								NearStamp[R] = P;
								Next.Add(R);
							}
						}
					}
				}
				Swap(Ring, Next);
			}
		}
		int32 Best = INDEX_NONE;
		float BestSquared = FMath::Square(bInner ? Reach : FMath::Min(Reach, LapReachCm));
		FVector3f BestPlace = FVector3f::ZeroVector;
		for (const int32 T : Cell)
		{
			const int32 I0 = int32(Corner[3 * T]), I1 = int32(Corner[3 * T + 1]), I2 = int32(Corner[3 * T + 2]);
			if (Hangs[I0] || Hangs[I1] || Hangs[I2] || I0 == P || I1 == P || I2 == P)
			{
				continue;
			}
			if (!bInner && (NearStamp[I0] == P || NearStamp[I1] == P || NearStamp[I2] == P || !(NearOpen[I0] || NearOpen[I1] || NearOpen[I2])
				|| FVector3f::DotProduct(Normal[P], Facing[T]) < SameFacing))
			{
				continue;
			}
			const FVector3f Off = At[P] - FVector3f(FMath::ClosestPointOnTriangleToPoint(FVector(At[P]), FVector(At[I0]), FVector(At[I1]), FVector(At[I2])));
			const float Squared = Off.SizeSquared();
			if (Squared >= BestSquared)
			{
				continue;
			}
			// (under it, not beside it)
			const float Along = FVector3f::DotProduct(Off, Facing[T]), Dist = FMath::Sqrt(Squared);
			if (!(bInner && Dist <= CloseCm) && (Along < (bInner ? -ThroughCm : LapFromCm) || (Dist > 0.05f && FMath::Abs(Along) < 0.5f * Dist)))
			{
				continue;
			}
			// its place by the triangle's two edges and its normal
			const FVector3f AB = At[I1] - At[I0], AC = At[I2] - At[I0], Flat = At[P] - At[I0] - Facing[T] * FVector3f::DotProduct(At[P] - At[I0], Facing[T]);
			const float D00 = AB | AB, D01 = AB | AC, D11 = AC | AC, D20 = Flat | AB, D21 = Flat | AC, Det = D00 * D11 - D01 * D01;
			if (Det < 1e-8f)
			{
				continue;
			}
			const float U = (D11 * D20 - D01 * D21) / Det, V = (D00 * D21 - D01 * D20) / Det;
			if (U < -MostPast || V < -MostPast || U + V > 1.f + MostPast)
			{
				continue;
			}
			BestSquared = Squared;
			Best = T;
			BestPlace = FVector3f(U, V, FVector3f::DotProduct(At[P] - At[I0], Facing[T]));
		}
		if (Best == INDEX_NONE)
		{
			continue;
		}
		// (held on both sides: nothing parts there)
		if (!IsFree(P) && !IsFree(int32(Corner[3 * Best])) && !IsFree(int32(Corner[3 * Best + 1])) && !IsFree(int32(Corner[3 * Best + 2])))
		{
			continue;
		}
		Led.Add({ P, Best, BestPlace, FMath::Sqrt(BestSquared) });
		Level[P] = -1;
	}
	// the order: a follower whose triangle has followers comes after them (four deep at most; what goes round in a ring follows nothing)
	TSharedRef<UMwhGarmentComponent::FClothFollowers, ESPMode::ThreadSafe> Made = MakeShared<UMwhGarmentComponent::FClothFollowers, ESPMode::ThreadSafe>();
	int32 Levels = 0, RingsBroken = 0, Partly = 0;
	// (mwh.Cloth.Loose.FollowFullMm: one that lay deep under its triangle swings wide when the triangle turns, and tears off its neighbours that follow nothing: the deeper, the
	// more of where it was solved)
	const float FullCm = FMath::Clamp(0.1f * CVarLooseFollowFull.GetValueOnAnyThread(), 0.f, Reach);
	const bool bBreakRings = CVarLooseFollowRings.GetValueOnAnyThread() != 0;
	for (;;)
	{
		for (int32 Pass = 1; Pass <= MostLevels && Made->Followers.Num() < Led.Num(); ++Pass)
		{
			for (const FLed& One : Led)
			{
				if (Level[One.Particle] != -1)
				{
					continue;
				}
				const int32 L0 = Level[Corner[3 * One.Triangle]], L1 = Level[Corner[3 * One.Triangle + 1]], L2 = Level[Corner[3 * One.Triangle + 2]];
				if (FMath::Min3(L0, L1, L2) >= 0 && FMath::Max3(L0, L1, L2) < Pass)
				{
					Level[One.Particle] = Pass;
					Levels = FMath::Max(Levels, Pass);
					UMwhGarmentComponent::FClothFollowers::FOne& Out = Made->Followers.AddDefaulted_GetRef();
					Out.Particle = One.Particle;
					Out.Corner[0] = int32(Corner[3 * One.Triangle]);
					Out.Corner[1] = int32(Corner[3 * One.Triangle + 1]);
					Out.Corner[2] = int32(Corner[3 * One.Triangle + 2]);
					Out.Place = One.Place;
					Out.Share = (One.Dist <= FullCm || Reach - FullCm < 1e-3f) ? 1.f : FMath::Clamp((Reach - One.Dist) / (Reach - FullCm), 0.f, 1.f);
					Partly += Out.Share < 1.f ? 1 : 0;
					const bool bInner = !OnOuter[One.Particle];
					InnerFollow += bInner ? 1 : 0;
					Laps += bInner ? 0 : 1;
					DeepestCm = FMath::Max(DeepestCm, FMath::Abs(One.Place.Z));
				}
			}
		}
		// (mwh.Cloth.Loose.FollowRings: two fronts that touch as fitted lie "under" each other by turns, a twentieth of a millimetre deep, and each waits for the other: of those
		// that still wait the one that lies least deep under its triangle leads, then the others are placed. On the heavy woman's Shirt 11 particles at the hem's corner)
		int32 Least = INDEX_NONE;
		for (int32 Index = 0; bBreakRings && Index < Led.Num(); ++Index)
		{
			if (Level[Led[Index].Particle] == -1 && (Least == INDEX_NONE || FMath::Abs(Led[Index].Place.Z) < FMath::Abs(Led[Least].Place.Z)))
			{
				Least = Index;
			}
		}
		if (Least == INDEX_NONE)
		{
			break;
		}
		Level[Led[Least].Particle] = 0;
		++RingsBroken;
	}
	const int32 Dropped = Led.Num() - Made->Followers.Num() - RingsBroken;
	Made->NumParticles = NumParticles;
	Made->Triangles = TArray<uint32>(Item.NormalsFrom(Physical.Indices));
	OutLine = (FString::Printf(TEXT("UE_RUN MWH_CLOTH_FOLLOW outfit=%s asset=%d mode=%d reach_cm=%.2f particles=%d triangles=%d sheets=%d leading=%d inner=%d inner_follow=%d laps=%d in_a_ring=%d levels=%d "
		"deepest_cm=%.2f ms=%.2f rings_broken=%d partly=%d small=%d small_cm2=%.3f"), Outfit ? *Outfit->GetName() : TEXT("none"), Item.MeshAsset, Mode, Reach, NumParticles, NumTriangles, bSheets ? 1 : 0, NumLeading, NumInner, InnerFollow, Laps, Dropped,
		Levels, DeepestCm, (FPlatformTime::Seconds() - Start) * 1000.0, RingsBroken, Partly, NumSmall, 0.5f * SmallSize));
	return Made;
}

TSharedPtr<const UMwhGarmentComponent::FMeanSwing, ESPMode::ThreadSafe> MwhClothLoose::Hood(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit,
	const UClothingAssetCommon& Asset, const FClothPhysicalMeshData& Physical, FString& OutLine)
{
	const int32 NumParticles = Physical.Vertices.Num();
	const float Reach = FMath::Min(CVarLooseHoodCm.GetValueOnAnyThread(), 12.f);
	const TArray<int32>& Core = Item.LooseStats.HoodCore;
	if (Reach < 0.5f || !Item.LooseStats.bHood || Core.IsEmpty() || !LooseHasLimits(Cloth, Item, NumParticles) || Physical.BoneData.Num() != NumParticles || Item.Pleats.IsValid())
	{
		return nullptr;
	}
	const double Start = FPlatformTime::Seconds();
	const TArray<float> Share = LooseHoodShares(Core, Physical, Reach);
	return LooseMeanSwing(Item, Asset, Physical, Reach, Share, TEXT("hood"), Outfit, Start, OutLine);
}

TSharedPtr<const UMwhGarmentComponent::FMeanSwing, ESPMode::ThreadSafe> MwhClothLoose::Band(const FMwhOutfitClothFit& Cloth, const FMwhOutfitClothFit::FAsset& Item, const UMwhOutfit* Outfit,
	const UClothingAssetCommon& Asset, const FClothPhysicalMeshData& Physical, FString& OutLine)
{
	const int32 NumParticles = Physical.Vertices.Num();
	const float Reach = FMath::Min(LooseSetting(Outfit, TEXT("LooseBand"), CVarLooseBandCm.GetValueOnAnyThread()), 12.f);
	if (Reach < 0.5f || Cloth.Loose.bBottom || !LooseHasLimits(Cloth, Item, NumParticles) || Physical.BoneData.Num() != NumParticles || Item.Weights.Num() != NumParticles || Item.Pleats.IsValid())
	{
		return nullptr;
	}
	const double Start = FPlatformTime::Seconds();
	// (whole up to FullCm over the lowest of the trunk's cloth, none from FadeCm higher; a sleeve beside the hip is no part of it, nor of the mean)
	const float FullCm = LooseSetting(Outfit, TEXT("LooseBandHigh"), CVarLooseBandHighCm.GetValueOnAnyThread());
	constexpr float FadeCm = 5.f, TrunkArm = 0.2f;
	TArray<float> Share;
	Share.Init(-1.f, NumParticles);
	TBitArray<> Trunk(true, NumParticles);
	for (const int32 Particle : Item.Hung)
	{
		if (Particle >= 0 && Particle < NumParticles)
		{
			Trunk[Particle] = false;
		}
	}
	float Low = TNumericLimits<float>::Max();
	for (int32 P = 0; P < NumParticles; ++P)
	{
		float Arm = 0.f;
		for (const TPair<int32, float>& W : Item.Weights[P])
		{
			Arm += Cloth.Loose.ArmBones.IsValidIndex(W.Key) && Cloth.Loose.ArmBones[W.Key] != 0 ? W.Value : 0.f;
		}
		Trunk[P] = Trunk[P] && Arm < TrunkArm;
		Low = Trunk[P] ? FMath::Min(Low, Physical.Vertices[P].Z) : Low;
	}
	const float HoodReach = CVarLooseHoodCm.GetValueOnAnyThread();
	const TArray<float> HoodShare = Item.LooseStats.bHood && HoodReach >= 0.5f ? LooseHoodShares(Item.LooseStats.HoodCore, Physical, HoodReach) : TArray<float>();
	for (int32 P = 0; P < NumParticles; ++P)
	{
		// (what is the hood's is drawn by its own mean, after this)
		const float Over = Physical.Vertices[P].Z - Low, Own = HoodShare.IsEmpty() ? 1.f : 1.f - FMath::Max(HoodShare[P], 0.f);
		Share[P] = Trunk[P] && Over < FullCm + FadeCm + Reach ? FMath::Clamp((FullCm + FadeCm - Over) / FadeCm, 0.f, 1.f) * Own : -1.f;
	}
	return LooseMeanSwing(Item, Asset, Physical, Reach, Share, TEXT("band"), Outfit, Start, OutLine);
}

void MwhClothLoose::DriveForStep(UClothingSimulationInteractor& Interactor, const USkeletalMesh& Garment, float StepSeconds)
{
	if (LooseDrives.IsEmpty())
	{
		return;
	}
	const int32 Mode = CVarLooseDriveByStep.GetValueOnGameThread();
	for (const UClothingAssetBase* Base : Garment.GetMeshClothingAssets())
	{
		FLooseDriven* Driven = Base ? LooseDrives.Find(TWeakObjectPtr<const UObject>(Base)) : nullptr;
		UClothingInteractor* Cloth = Driven ? Interactor.GetClothingInteractor(Base->GetFName()) : nullptr;
		if (!Cloth)
		{
			continue;
		}
		if (Driven->By.Get() != Cloth)
		{
			Driven->By = Cloth;
			Driven->GivenHz = Driven->Spring.StepHz;
		}
		const float WantedHz = Mode != 0 && StepSeconds > 0.f ? FMath::Clamp(1.f / StepSeconds, 15.f, 480.f) : Driven->Spring.StepHz;
		if (FMath::Abs(WantedHz / FMath::Max(Driven->GivenHz, 1.f) - 1.f) <= 0.05f)
		{
			continue;
		}
		FLooseSpring Now = Driven->Spring;
		LooseDriveAt(Now, Driven->Spring.StepHz, WantedHz);
		// (UChaosClothingInteractor::SetAnimDrive, by name: the class is the Chaos cloth plugin's. Its values go to the simulation with the frame's update)
		struct FSetAnimDrive
		{
			FVector2D Stiffness, Damping;
		};
		FSetAnimDrive Values{ FVector2D(Now.Drive, Driven->Strings.X), FVector2D(Now.Damping, Driven->Strings.Y) };
		if (UFunction* Set = Cloth->FindFunction(FName(TEXT("SetAnimDrive"))); Set && int32(Set->ParmsSize) == int32(sizeof(FSetAnimDrive)))
		{
			Cloth->ProcessEvent(Set, &Values);
		}
		Driven->GivenHz = WantedHz;
		if (Mode == 2)
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_CLOTH_DRIVE asset=%s step_hz=%.1f drive=%.4f drive_damping=%.4f"), *Base->GetName(), WantedHz, Now.Drive, Now.Damping));
		}
	}
}

float MwhClothLoose::ArmsUpWeight(const USkeletalMesh* Garment, float Wanted, float Shown, float DeltaSeconds, bool bStartsAgain)
{
	const int32 Mode = CVarLooseArmsUp.GetValueOnGameThread();
	if (Mode == 1 || !Garment || LooseAssets.IsEmpty())
	{
		return Wanted;
	}
	bool bLoose = false;
	for (const UClothingAssetBase* Base : Garment->GetMeshClothingAssets())
	{
		bLoose |= Base && LooseAssets.Contains(TWeakObjectPtr<const UObject>(Base));
	}
	if (!bLoose)
	{
		return Wanted;
	}
	if (Mode == 0)
	{
		return 1.f;
	}
	if (bStartsAgain)
	{
		// (a cloth that starts again stands in its skinned shape: nothing of it can jump)
		return Wanted;
	}
	const float Most = FMath::Max(CVarLooseArmsUpRate.GetValueOnGameThread(), 0.1f) * FMath::Clamp(DeltaSeconds, 0.f, 0.1f);
	const float Given = FMath::Clamp(Wanted, Shown - Most, Shown + Most);
	if (Given != Wanted && CVarLooseArmsUpTrace.GetValueOnGameThread() != 0)
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_CLOTH_ARMS_UP wanted=%.3f given=%.3f"), Wanted, Given));
	}
	return Given;
}
