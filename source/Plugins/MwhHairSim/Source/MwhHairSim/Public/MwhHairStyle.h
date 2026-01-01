#pragma once

#include "CoreMinimal.h"

/**
 * How the hair moves beyond the groom solver's own rules (cycle 8; the plugin's Docs/README.md, "Hair that moves like hair"). The defaults are the
 * solver as it runs; each one has its console variable, mwh.HairSim.<name>, and Before() gives the solver of cycle 7a bit for bit.
 */
struct FMwhHairStyle
{
	/**
	 * The style of a springs group is held by a force towards its groomed shape as the head carries it, not by contact and gravity preloading
	 * (mwh.HairSim.Style; the rods solver keeps its own rules). Per unit of mass, on every free node, once a sub-step:
	 *   A = g + W S u + min(1, Cap / |T|) T + D (Vgoal - V) + c (q Wind - V),  T = K (X - P)
	 * X is the node's groomed place as the head carries it and Vgoal its velocity; u the head's own up axis; S the size of the gravity felt at the
	 * head, |e| + Bounce (|g| - |e|) with e = g less the head's acceleration; K(s) = Pendulum g / (s + 1 cm) + Kc(s), Kc = 8 g Length^3 / s^4 for
	 * the node's way s from the scalp, both at most (2 pi 8 Hz)^2; D = 2 Damping sqrt(Kc). At rest g + S u = 0: the groomed shape is an exact
	 * equilibrium whatever the bend stiffness, so there is no gravity preloading, and the bend constraint (times Bend) only keeps waves and curls.
	 * Its damping works on how an edge moves against its rest direction in the strand's turning frame, so a strand swinging about its root is not
	 * braked by it.
	 */
	bool bStyle = true;
	/**
	 * A frame's sub-steps fill the frame (mwh.HairSim.FitStep): as many as come nearest to the frame's time, at most the group's Sub Steps, each as
	 * long as it takes (half as long again as the solver's own at most), so that no time is left over that the hair would be carried through rigidly.
	 * False: whole solver steps of 1 / (24 Sub Steps) s, the remainder carried.
	 */
	bool bFitStep = true;
	/**
	 * The time (s) in which a strand's velocity goes over to the velocity grid's (the group's strands viscosity; mwh.HairSim.GridTime): the share it
	 * takes each frame is 1 - exp(-simulated time / GridTime) of its viscosity, the same pull at every frame rate. 0: the whole viscosity each frame.
	 */
	float GridTime = 0.05f;
	/** The pull of a pendulum as long as the node's way from the scalp, times this (mwh.HairSim.StylePendulum) */
	float Pendulum = 1.3f;
	/** A hair's own bend length (cm): over that length it bends under its weight (mwh.HairSim.StyleLength) */
	float Length = 3.5f;
	/** The damping ratio of the pull near the scalp (mwh.HairSim.StyleDamping) */
	float Damping = 0.2f;
	/** The drag of the air about the hair (1/s): what makes it come to rest (mwh.HairSim.StyleDrag) */
	float Drag = 3.f;
	/** How much of a bounce of the head the hair does not feel as weight (mwh.HairSim.StyleBounce; 0.3 and more lifts long hair in a walk) */
	float Bounce = 0.15f;
	/** The largest pull, in g (mwh.HairSim.StyleCap) */
	float Cap = 1.f;
	/** The scale on the bend stiffness, after the makeup (mwh.HairSim.StyleBend) */
	float Bend = 0.3f;
	/** The share of the wind the hair takes (mwh.HairSim.StyleWind) */
	float Wind = 0.25f;
	/**
	 * A strand thrown far off its groomed place that stays there comes home (mwh.HairSim.StyleHome): after half a second its pull grows, its friction
	 * goes and it passes through the host's bodies (a shoulder), never through the head's or the face's. False (the default): while the head is held
	 * turned, the groomed place of the hair at the front and the side lies inside the shoulder, and the rule takes the hair that rightly lies on the
	 * shoulder for thrown and lets it sink in; and without the rule no strand stayed where a turn, a nod or a tilt had thrown it
	 */
	bool bHome = false;
	/** The share of the collision radius that the head's own bodies hold the hair off by (mwh.HairSim.KeepScale; 1: the whole radius, cycle 7a) */
	float KeepScale = 0.2f;
	/** The friction on the head's own bodies and on the host's (mwh.HairSim.FrictionOwn, FrictionHost; under 0: the asset's, cycle 7a) */
	float FrictionOwn = 0.25f;
	float FrictionHost = 0.2f;
	/**
	 * The style carries none of a node's weight where the body the hair was groomed on is gone under it (mwh.HairSim.StyleFade): a node that rested
	 * near one of the bodies the host's capsules stand in for (a shoulder), on a body that now lies well below that, hangs under its whole weight
	 * onto the body as it is. False (the default: the rule also took the support from resting hair on the standard body): the style carries every
	 * node's weight, and such hair stands in the air over a slim shoulder
	 */
	bool bFade = false;
	/** How much farther off (cm) the body as it is may lie than the one the hair was groomed on before the support begins to fade (mwh.HairSim.StyleFadeGap) */
	float FadeGap = 1.f;
	/**
	 * The share of its groomed place that the trunk's skin carries for hair that was groomed lying on it, the head carrying the rest
	 * (mwh.HairSim.StyleChest; 0: the head carries all of it, and the skin's spheres do not turn with their bones)
	 */
	float Chest = 0.4f;
	/**
	 * The hair goes with the head's own motion along the line of gravity as its roots do (mwh.HairSim.StyleCarry): the head's change of velocity over
	 * the frame along that line, less Bounce of it, is given to every free node at the frame's first sub-step, never more downward than a free fall,
	 * and the support keeps the size of gravity. False: the support's size follows the gravity felt at the head, |e| + Bounce (|g| - |e|), from the
	 * head's acceleration smoothed over 0.03 s: about 30 ms behind the head, which a strand whose weight is carried has no tension to correct (in
	 * a walk that bounces the head 10 cm twice a second the tips then go up and down 6 cm against it)
	 */
	bool bCarry = true;
	/**
	 * The time (s) over which the limits of that carried motion hold (a free fall downward, 4 g upward; mwh.HairSim.StyleCarryWindow). Body clips and the
	 * hop are keyed at 30 Hz with straight lines between the keys: above 30 fps the head's velocity changes in one jump a key, every second frame at 60
	 * fps and every fourth at 120. A limit for each frame alone (0) cut a free fall's jump to a half and to a quarter, so the hair stayed above the
	 * falling head, the more the faster the picture was drawn. Over this time a jump passes whole, and a longer fall faster than a free one does not
	 */
	float CarryWindow = 0.04f;
	/**
	 * The share of that carried motion that the air about the hair takes (mwh.HairSim.StyleAir): with 1 the drag works only on how the hair moves
	 * against what the head carries; with 0 the air stands still, and a head that falls 290 cm/s at the end of a hop leaves the hair behind with
	 * 0.9 g (the tips of long hair then rise 13 cm)
	 */
	float Air = 1.f;
	/**
	 * The height (cm) over which the style stops carrying the weight of a node that is above its groomed place, along the line of gravity
	 * (mwh.HairSim.StyleDrop): what holds a lock up holds it from below, so hair that was lifted falls back under its own weight and not on the
	 * style's soft pull alone. At and below its groomed place a node's weight is carried as ever: the groomed shape stays an exact equilibrium.
	 * 0: the weight is carried wherever the node is
	 */
	float Drop = 2.f;
	/** The groomed place is carried by each strand's root, not by the head bone (a beard, brows: UMwhHairSimComponent::SetGoalFromRoot; no console variable) */
	bool bGoalFromRoot = false;

	/** The solver of cycle 7a */
	static FMwhHairStyle Before()
	{
		FMwhHairStyle Style;
		Style.bStyle = false;
		Style.bFitStep = false;
		Style.GridTime = 0.f;
		Style.KeepScale = 1.f;
		Style.FrictionOwn = -1.f;
		Style.FrictionHost = -1.f;
		return Style;
	}
	/** As the console variables have it (game thread; MwhHairStyle.cpp) */
	MWHHAIRSIM_API static FMwhHairStyle FromConsole();
};
