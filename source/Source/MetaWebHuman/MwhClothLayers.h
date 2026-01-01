#pragma once

#include "CoreMinimal.h"

/**
 * Two garments that both move, one worn over the other (a coat over a dress, over trousers). Each cloth is solved by itself: the engine knows no contact between two components,
 * and what keeps them apart at rest (MwhOutfitFit::LiftOver, TuckUnder) says nothing of a pose. So their simulation meshes are put in order each frame when the renderer asks
 * for them, after every solve (UMwhGarmentComponent): a garment that hangs goes in behind the one over it, one that sits on the body pushes the one over it out.
 */
namespace MwhClothLayers
{
	/** What stays the same of a garment's simulation mesh while it is worn */
	struct FSheet
	{
		/** The triangles of the pieces that swing (a coat's sleeves stay: they are none of it), wound so that (B - A) x (C - A) points off the wearer: a mesh of several pieces has each its
		 *  own winding */
		TArray<FIntVector3> Triangles;
		/** The triangles round each particle: those of particle P are Around[First[P]] to Around[First[P + 1] - 1] */
		TArray<int32> First, Around;
		/** The particles at an open edge */
		TBitArray<> Rim;
		/** How far each may swing (cm; 0: it stays where it is skinned to) */
		TArray<float> Free;
		/** Per particle the piece of the mesh it is of */
		TArray<int32> Piece;
		/** The free particles down an upright open edge (a coat's fronts, its vent; not a hem): the particle, the one over it, the one under it */
		TArray<FIntVector3> Upright;
		/** Two triangles that meet in an edge: its ends, the triangles, and the angle between them at rest (degrees) */
		struct FCrease
		{
			int32 A = 0, B = 0, One = 0, Other = 0;
			float RestDeg = 0.f;
			/** The cosine of the angle from which on it is bent too far */
			float CosFrom = -2.f;
			/** The two triangles' corners off the edge, and how far apart they are when it is bent as far as OpenCreases leaves it (cm) */
			int32 C = 0, D = 0;
			float OpenCm = 0.f;
		};
		TArray<FCrease> Creases;
		/** Each edge once; per particle how many it has, how far its neighbours' middle lies out of it at rest (along the normal, cm), and how much it may be moved (0..1; none at an edge) */
		TArray<FIntPoint> Links;
		TArray<float> NumLinks, RestOut, Give;
		/** How long each edge is at rest (cm) */
		TArray<float> LinkCm;
		/** The free particles along a hem or another open edge that is not upright: the particle, its two neighbours along the edge, and by how much the edge turns there at rest (degrees) */
		struct FCorner
		{
			int32 P = 0, A = 0, B = 0;
			float RestDeg = 0.f;
		};
		TArray<FCorner> Hem;
		/** The free particles that lie at rest close under another part of the same mesh (a vent's underlap, the front that is buttoned under the other), and how deep under it (cm) */
		TArray<TPair<int32, float>> Flaps;
		/** The part of the mesh that covers them (null: it has none) */
		TSharedPtr<const FSheet, ESPMode::ThreadSafe> Laps;
		/** MakeSheet's bRadial: how many triangles were wound against their piece */
		int32 Turned = 0;
	};

	/** Made of the mesh at rest. bFlaps: with what lies under another part of it (FSheet::Flaps); bCreases: with what EaseCreases and OpenCreases need */
	METAWEBHUMAN_API TSharedPtr<const FSheet, ESPMode::ThreadSafe> MakeSheet(TConstArrayView<FVector3f> Rest, TConstArrayView<uint32> Triangles, TConstArrayView<float> Free, bool bFlaps = false,
		bool bCreases = false, TConstArrayView<float> Left = TConstArrayView<float>(), float LeftFrom = 0.4f, bool bRadial = false);
	// (bRadial: each triangle by itself is wound off the piece's upright middle line, FSheet::Turned of them against their piece: a hem's turned-in layer faces the wearer as it is wound)
	// (Left, LeftFrom: a triangle with a corner whose Left is over LeftFrom is none of the sheet: a top's sleeves, which hang beside what is worn under its hem and are no layer over it)

	struct FOrder
	{
		/** The inner garment stays this far behind the outer one (cm) */
		float GapCm = 1.2f;
		/** Beside an open edge of the outer garment it may come out by this much per cm away from it */
		float Slope = 0.8f;
		/** What lies further from the outer garment than this has nothing to do with it (cm) */
		float ReachCm = 12.f;
		/** KeepUnder: a particle goes in by this at most (cm): under a top's hem a skirt gives way so far, and the top is pushed out for the rest (PushOver with a gap of less than nothing) */
		float MostCm = 1.e6f;
		/** KeepUnder: only the inner sheet's own particles are looked at (cycle 8: three of four particles of a pleated skirt are its folds, of no triangle, and are put anew after the order) */
		bool bSheetOnly = false;
		/** ... and of them only those about the outer sheet's box, as far round it as Slope takes a move. true: the move fades out over that border; false: it ends there at once */
		bool bSoftBorder = true;
		/** PushOver: a particle whose own cloth faces the outer garment's (the cosine between the two outsides is under this) lies in front of that cloth, not under it: a thigh raised
		 *  before the belly (-2: not asked). It pushes in full from FullFacing on, in between by less */
		float LeastFacing = -2.f, FullFacing = -2.f;
		/** PushOver: a particle that stands further out than this pushes by less and less, at ReachCm not at all: where a hem goes into the fold between belly and thigh the trousers stand
		 *  ever further out, and a push that ended at once left a stiff tab with a slit beside it (0: all of it up to ReachCm) */
		float FadeFromCm = 0.f;
		/** PushOver: this much of the push is made (0..1) */
		float Share = 1.f;
		/** PushOver: the pushes are evened over the outer cloth, this many passes, none less than its own place asks for (0: only what is far under its neighbours goes along): point by
		 *  point they tore a rib band into tags and notches over a raised thigh */
		int32 EvenPasses = 0;
	};

	/** Of a hanging garment (Inner) every particle that stands out of the outer garment's cloth goes in behind it. Returns how many moved; OutMostCm: the furthest */
	METAWEBHUMAN_API int32 KeepUnder(const FSheet& Outer, TConstArrayView<FVector3f> OuterAt, const FSheet& Inner, const FOrder& Order, TArrayView<FVector3f> InnerAt, float& OutMostCm);

	/** The upright open edges bend as cloth with a canvas and a facing in it does, not in a corner from one particle to the next: twice, each goes Share of the way to the line between
	 *  its neighbours */
	METAWEBHUMAN_API void EvenEdges(const FSheet& Sheet, float Share, TArrayView<FVector3f> At);

	/** Heavy cloth does not break: the particles beside an edge that is bent far more than at rest go towards their neighbours' middle, out by Share of the way, in by less;
	 *  a hem that turns a corner goes towards the line between the corner's neighbours. Returns how many moved */
	METAWEBHUMAN_API int32 EaseCreases(const FSheet& Sheet, float Share, TArrayView<FVector3f> At);

	/** Cloth folded flat on itself between two rows of the simulation's particles is opened to a bend of some 75 degrees: the corners across the fold are held apart, the lengths round it
	 *  kept, a few rounds over the fold and what lies beside it. EaseCreases cannot do that (it goes along the cloth's normal, and a folded cloth has none) and rounds what is left.
	 *  Share: how much of it is done. Returns how many moved */
	METAWEBHUMAN_API int32 OpenCreases(const FSheet& Sheet, float Share, TArrayView<FVector3f> At);
	/** Cloth folded sharply on itself is drawn without the fold: the particles at it (from 60 degrees on a little, from 100 all) and, less, those up to three edges off go half way to the
	 *  middle of their neighbours, Passes times (one at an open edge to the middle of the two beside it there). For thin cloth that hangs round the legs, where the solver pinches a flared
	 *  skirt into a crease with its sides through each other: a dark crack over the hem in the Run. Held cloth stays. Thighs: capsules (two ends each: place, radius; the particles' space) that what is
	 *  moved stays off as far as it was, 5 cm at most: smoothed, the round of a hip was cut, and its skin came out through the cloth. Returns how many moved */
	METAWEBHUMAN_API int32 FlattenFolds(const FSheet& Sheet, int32 Passes, TConstArrayView<FVector4f> Thighs, TArrayView<FVector3f> At);

	/** Thick wool falls in a few broad folds, not in many small lumps: waves from one particle to the next are taken out of the free cloth, those of four and more stay (Taubin's filter:
	 *  a step towards the neighbours' middle, a slightly longer one back, Passes times), along the cloth's normal only and against its shape at rest. An open edge goes by its own neighbours alone */
	METAWEBHUMAN_API void Broaden(const FSheet& Sheet, int32 Passes, TArrayView<FVector3f> At);

	/** What laps under another part of the same cloth goes back behind it, as deep as at rest (times Share): the solver knows no contact of a cloth with itself, and an underlap drifts out
	 *  through the half that covers it. By MostCm at the furthest. Returns how many particles moved */
	METAWEBHUMAN_API int32 KeepFlaps(const FSheet& Sheet, float Share, float MostCm, TArrayView<FVector3f> At, float& OutMostCm);

	/** Wide sleeves and the body of one garment: their cloth knows no contact with itself, and with a forearm before the belly the inner half of the sleeve sank into the garment's front.
	 *  Sheet: the body's triangles alone (MakeSheet of them); Sleeve: the sleeves' free particles, each goes out until it lies GapCm in front of the body's cloth, by MostCm at the
	 *  furthest. Returns how many moved */
	METAWEBHUMAN_API int32 KeepOver(const FSheet& Body, TConstArrayView<int32> Sleeve, float GapCm, float MostCm, TArrayView<FVector3f> At, float& OutMostCm);

	/** The outer garment's free cloth is pushed out until what is worn under it, and gives no way, lies behind it. Returns how many particles moved */
	METAWEBHUMAN_API int32 PushOver(const FSheet& Inner, TConstArrayView<FVector3f> InnerAt, const FSheet& Outer, const FOrder& Order, TArrayView<FVector3f> OuterAt, float& OutMostCm);

	/** The solver knows no floor: what hangs lower than it (Up | P under FloorAt + LiesCm) lies on it, LiesCm over it, and goes outwards, off the wearer, by Spread times as far as it was
	 *  under it: a hem that is too long for a squat lies round the feet and is seen, not cut off by the floor. Returns how many particles moved; OutMostCm: the deepest */
	METAWEBHUMAN_API int32 KeepOverFloor(const FSheet& Sheet, const FVector3f& Up, float FloorAt, float LiesCm, float Spread, TArrayView<FVector3f> At, float& OutMostCm);

	/** How far a point is off a capsule that may narrow (its ends: place, radius), in cm; less than nothing: in it. OutWay: the way out of it from there (zero on its axis) */
	METAWEBHUMAN_API float OffCapsule(const FVector3f& P, const FVector4f& EndA, const FVector4f& EndB, FVector3f& OutWay);

	/** A particle that is drawn elsewhere than it was solved (At, Solved) stays as far off each of the Thighs (FlattenFolds) as the solver had it, or 5 cm: it goes out to that, never in */
	METAWEBHUMAN_API void KeepOffThighs(const FVector3f& Solved, TConstArrayView<FVector4f> Thighs, FVector3f& At);

	/** The wearer's limbs push a garment's free cloth out, whatever is worn on them (cycle 8, a top's hem over the thighs: trousers that are no cloth cannot push it). Ends: capsules of this frame
	 *  in At's space, two ends each (place, radius). Clear: per capsule and particle (Clear[Capsule * At.Num() + Particle]) how far off its surface the particle stays at least (cm; what it was
	 *  in the garment's rest shape). By MostCm at the furthest. Returns how many particles moved */
	METAWEBHUMAN_API int32 PushOutOf(const FSheet& Sheet, TConstArrayView<FVector4f> Ends, TConstArrayView<float> Clear, float MostCm, TArrayView<FVector3f> At, float& OutMostCm);

	/** A top's trunk as RideOverThighs moves it, made of the garment's rest shape (MakeHemRide): columns round the trunk, by the angle about its upright axis */
	struct FHemRide
	{
		/** A particle of the trunk: its two columns, the share of the second, and how much of their ride it takes (all of it in the hem's band, none far over it or where it is held) */
		struct FFollower
		{
			int32 Particle = 0, Column = 0, Next = 0;
			float ShareNext = 0.f, Takes = 0.f;
		};
		/** The band's particles first (NumBand of them: those are asked what they lack), then the cloth over it */
		TArray<FFollower> Followers;
		int32 NumBand = 0, NumColumns = 0, NumParticles = 0;
		/** Per capsule and band particle (RestLack[Capsule * NumBand + Index]) what it lacks to the roof in the rest shape (cm): that much it may lack in any pose */
		TArray<float> RestLack;
		/** How far over a thigh's capsule the roof lies (cm): what is worn on the thigh, and what the capsule is thinner than it */
		float ClearCm = 0.f;
	};

	/** RestEnds, RestFronts: the thighs' capsules (two ends each: place, radius) and their fronts (the way the body looks, one per capsule) where they are in Rest's space. False: the trunk
	 *  has no particles, or nothing to go by */
	METAWEBHUMAN_API bool MakeHemRide(const FSheet& Trunk, TConstArrayView<FVector3f> Rest, TConstArrayView<FVector4f> RestEnds, TConstArrayView<FVector3f> RestFronts, float ClearCm, FHemRide& Out);

	/** A top's hem over a raised thigh (the Run: the thigh stood out through the rib band from the hip to the crotch, with every step). The hem's particles lie up to 5 cm inside the thigh
	 *  then, and a push of each particle by what it lacks (PushOutOf, PushOver, a tent as LiftOverLegs has it) crumples the band: it hangs steeply into the thigh, so its rows all land on one
	 *  line. Here THE RING RIDES UP: over each thigh lies a roof (its capsule and ClearCm, sides that fall beside it); per column round the trunk the band's largest lack to it counts, less what
	 *  it lacks in the rest shape; the lacks are evened along the ring, and the whole trunk follows its columns to the thigh's front, all of it within the band and less and less above. The band
	 *  moves as one piece and the hem stays one line. Nothing is remembered: a smooth function of the pose, none while no thigh is raised into the band. Ends, Fronts: the capsules of this
	 *  frame and their fronts in At's space. Returns how many particles moved */
	METAWEBHUMAN_API int32 RideOverThighs(const FHemRide& Ride, TConstArrayView<FVector4f> Ends, TConstArrayView<FVector3f> Fronts, TArrayView<FVector3f> At, float& OutMostCm);

	/** How LiftOverLegs lays cloth over a lower leg */
	struct FLegLift
	{
		/** How far over the leg's skin the cloth lies (cm) */
		float ClearCm = 1.2f;
		/** How steeply the cloth falls beside the leg (cm down per cm to the side) */
		float Slope = 1.f;
		/** The lift sets in this far over the leg already and is whole this far under it (cm): no particle jumps as the leg rises to it */
		float SoftCm = 4.f;
		/** How far a particle goes along the leg, towards the ankle, per cm it is lifted: what hung under the leg lies along it and keeps its length */
		float Along = 0.7f;
		/** The most a particle is lifted (cm) */
		float MostCm = 30.f;
	};

	/** Whether a garment's cloth is a tube round each leg (trousers, shorts) and not one round both (a skirt, a dress, a coat): in its rest shape there is cloth between the two legs. Legs: the two
	 *  lower legs at rest (knee and ankle of the one, then of the other), in Rest's space; looked for from the ankles to as far over the knees as the lower legs are long */
	METAWEBHUMAN_API bool HasLegs(const FSheet& Sheet, TConstArrayView<FVector3f> Rest, TConstArrayView<FVector4f> Legs);

	/** A lower leg that is raised out through cloth which hangs round both legs (a skirt's back in the Run). The solver collides particles only, the hem's are 4 to 6 cm apart and a shin moves up to
	 *  12 cm a frame: it slips between them and stands out through the cloth like a stump. Here the cloth is laid over the leg, as a hem that rides up on a calf: under a tent over each lower leg
	 *  (its round top, sides that fall by Slope) no free particle stays that lies, seen from above, on the side of the knee the leg points to; it goes up, square to the leg, to over the tent and
	 *  along the leg by a share of that. No crossing is looked for and nothing is remembered: the lift is a smooth function of the leg's pose and the particle's place, it grows from nothing as the
	 *  leg rises through the hem and is none for a leg that hangs. Ends: knee and ankle of each lower leg (place, radius) in At's space. Not for cloth with legs of its own (HasLegs). Returns how
	 *  many particles moved */
	METAWEBHUMAN_API int32 LiftOverLegs(const FSheet& Sheet, TConstArrayView<FVector4f> Ends, const FVector3f& Up, const FLegLift& How, TArrayView<FVector3f> At, float& OutMostCm);

	/** A foot under cloth that is a tube round each leg (wide trousers in the Run: the raised heel comes out through the back of the leg above the hem). The hem's triangles are 6 to 8 cm wide and
	 *  lie across a heel of 4 cm radius with every corner outside it, so only a step that knows triangles sees it. Each foot capsule (Ends: two ends each, place and radius, in At's space; LegOf:
	 *  the leg each is of, INDEX_NONE: left out) is walked in rounds; every triangle of that leg's own cloth (Side: per particle its leg) that a round reaches goes out along its own outward
	 *  normal until it is clear of the round on its outer side, its corners by their share; a triangle at an open edge that the round meets beyond its edge goes away from the round. A round
	 *  whose middle is far outside the cloth is left (the push fades out before). Nothing is remembered: the push is a function of this frame's cloth and feet. Returns how many particles moved */
	METAWEBHUMAN_API int32 PushOffFeet(const FSheet& Sheet, TConstArrayView<FVector4f> Ends, TConstArrayView<int32> LegOf, TConstArrayView<uint8> Side, TArrayView<FVector3f> At, float& OutMostCm);
}