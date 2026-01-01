# MwhHairSim

The guide solver of the grooms, on the CPU (`UMwhHairSimComponent` feeds a `UGroomComponent`'s guides). Its sub-step is Epic's Niagara groom solver
operation by operation (stretch, an angular spring per edge, collision with friction, a velocity grid). Since cycle 8 it does NOT hold the style the way
Epic's solver does, and that is on purpose: side by side with the Creator the hair rests nearer to the groomed shape and moves differently.
The public source set has stand-ins for the solver itself (`MwhHairGroupSim`) and for the builder of its asset, which simulate nothing; this note describes the published build.

## Where the solver leaves Epic's way, and why (measured, cycle 8)

- The style was held by contact, not by bend: a node could not come nearer to the head than its groomed distance and stuck there with friction 1.0.
  Without bodies long hair sagged 7 cm; with them it stayed where a motion left it (5 cm at the tips one second after a turn and back).
  (The bend is soft: mass is in grams and one unit of stiffness is 1e7, so the long grooms' 0.005 bends over 7 cm.)
- The gravity preload is a constant force stored in the strand's own turning frame: when the head bounces it no longer balances, and the hair lifts.
- The motion depended on the frame rate: the time a frame left over after floor(dt / StepTime) sub-steps was dropped, and the velocity grid replaced
  every node's velocity once per frame whatever the frame's length.

## The model (mwh.HairSim.Style 1, `MwhHairStyle.h`, the prediction of `FGroupSim::StepPacket`)

Per free node and unit of mass, once a sub-step, in place of Epic's gravity and air drag:

    A = g + W S u + min(1, Cap / |T|) T + D (Vgoal - V) + c (q Wind + Vair - V),   T = K (X - P)

- `X` is the node's groomed place as the head carries it (the head bone's turn against its reference pose; a beard's or brows' by the root triangle),
  `Vgoal` its velocity over the frame. Hair groomed lying on the trunk has a share of `X` carried by the skin sphere under it (StyleChest).
- `u` is the head's up axis, `S` the size of gravity: at rest `g + S u = 0`, so the groomed shape is an exact equilibrium for any bend stiffness and
  nothing is solved or preloaded. `W` falls from 1 to 0 over StyleDrop cm for a node above its groomed place: lifted hair comes down under its own
  weight. (With StyleFade 1 it is also 0 where the groomed body is gone under the hair; that rule is off, see the table.)
- `K(s) = p g / (s + 1 cm) + min(8 g l^3 / s^4, (2 pi 8 Hz)^2)`, `s` the arc length from the scalp: a pendulum of that length plus a hair's own
  cantilever of bend length `l`; the sum is capped at (2 pi 8 Hz)^2. `D(s) = 2 z sqrt(Kc)`. The pull is capped at StyleCap g.
- The head's own motion along the line of gravity (a walk's bounce, a hop) is given to every free node as its roots have it, less StyleBounce of it and
  never more downward than a free fall (StyleCarry); the air about the hair goes along (StyleAir). Those limits hold over StyleCarryWindow seconds, not for
  each frame alone: clips and the hop are keyed at 30 Hz with straight lines between the keys, so above 30 fps the head's velocity changes in jumps, and
  a limit a frame cut them (hair stood above a falling head, the more the higher the frame rate). An earlier form instead changed the size of the
  support with the head's smoothed acceleration; in the game's Walk (the head goes 10 cm up and down twice a second) that came 30 ms late and long hair
  went up and down 6 cm against the head.
- The angular spring stays (it keeps waves and curls), at StyleBend of its stiffness, with no preload and its damping taken in the strand's turning frame.
- StyleHome (OFF): a strand that hangs over 5 cm off its groomed place for half a second comes home: its pull's cap rises, its friction falls, and it may
  pass through the host's bodies (never the head's or the face's) until it is within 2 cm. While the head is held turned, the groomed place of the front
  and side hair lies inside the shoulder: the rule then takes hair that rightly lies on the shoulder for thrown and sinks it in for as long as the head
  stays turned. A better rule would have to ask whether the groomed place is outside the bodies, and end after a second or so. Without it nothing stayed
  thrown in the game's runs.
- Rods grooms that are not solved as springs (mwh.HairSim.RodsAsSprings 0) keep Epic's order.

## Console variables (mwh.HairSim.*); the second column brings back cycle 7a

| variable | default | old | meaning |
|---|---|---|---|
| Style | 1 | 0 | the model above; 0: Epic's gravity, preload and drag |
| FitStep | 1 | 0 | round(dt / StepTime) sub-steps fill the frame, none longer than 1.5 StepTime; 0: floor, the rest carried rigidly |
| GridTime | 0.05 | 0 | the velocity grid pulls by 1 - exp(-simulated time / GridTime); 0: the full pull once a frame |
| KeepScale | 0.2 | 1 | times the collision radius: how near the head's own bodies a node may come at most; the face's spheres keep their rule |
| FrictionOwn, FrictionHost | 0.25, 0.2 | -1, -1 | friction against the head's own bodies and the host's; under 0: the asset's (1.0) |
| StylePendulum p | 1.3 | | the pendulum share of the pull |
| StyleLength l | 3.5 | | bend length of a hair, cm |
| StyleDamping z | 0.2 | | damping of the cantilever part |
| StyleDrag c | 3 | | 1/s against the air: the settling control |
| StyleBounce | 0.15 | | share of the head's up and down that the hair does not take |
| StyleCap | 1 | | largest pull, in g |
| StyleBend | 0.3 | | times the bend stiffness |
| StyleWind q | 0.25 | | share of the wind that reaches the hair |
| StyleChest | 0.4 | | share of the groomed place the trunk's skin carries for hair lying on it |
| StyleFade | 0 | | 1: no support where the groomed body is gone. Off: on the standard body it took the support from hair that lies well (long hair rested 1.6 cm from its groomed place, 0.12 without it); the slim bodies it is for were never run |
| StyleFadeGap | 1 | | StyleFade: how much farther off (cm) the body may lie before the support begins to fade |
| StyleHome | 0 | 0 | 1: strands that hang far off for half a second come home, through the body if need be; see above why it is off |
| StyleCarry, StyleAir, StyleDrop | 1, 1, 2 | | see above; 0, 0, 0 is the earlier form |
| StyleCarryWindow | 0.04 | | seconds over which StyleCarry's limits hold; 0: each frame alone |

A change of Style, StyleBend, StyleFade, StyleFadeGap or StyleChest restarts the hair. All of the second column together is the solver of cycle 7a.

## Measuring

`mwh.Trace.HairWave N` prints `MWH_HAIR_WAVE` per item and group every N frames (offsets from the kinematic place at a third, two thirds and the tip of
the longer guides, in the head's frame); `mwh.headturn <yaw> <nod> <tilt> <s> [hold] [back]` turns the head alone; `mwh.hairrestart` restarts the hair
after a change of variables; `mwh.Trace.HairGap N` adds `MWH_HAIR_GAP` (guides inside the body's skin, the hair's gap to the trunk it was groomed on; half a second a line: every 23rd frame or so) and, with `mwh.Debug.Hair 1`, `MWH_HAIR_DEEP` (which body the solver had as
the nearest of each node over 1 cm inside the skin).