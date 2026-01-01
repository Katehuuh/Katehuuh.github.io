#include "MwhHairStyle.h"

#include "HAL/IConsoleManager.h"

namespace
{
	TAutoConsoleVariable<int32> CVarStyle(TEXT("mwh.HairSim.Style"), 1,
		TEXT("1: a springs group's style is held by a force towards its groomed shape as the head carries it (no gravity preloading, the bend damping in the strand's turning frame); 0: the groom solver's own rules, as in cycle 7a."));
	TAutoConsoleVariable<int32> CVarFitStep(TEXT("mwh.HairSim.FitStep"), 1,
		TEXT("1: a frame's sub-steps fill the frame (as many as come nearest, each as long as it takes, at most half as long again as the solver's); 0: whole solver steps, the remainder of the frame carried rigidly (cycle 7a)."));
	TAutoConsoleVariable<float> CVarGridTime(TEXT("mwh.HairSim.GridTime"), 0.05f,
		TEXT("The time (s) in which a strand's velocity goes over to the velocity grid's (strands viscosity): the same pull at every frame rate. 0: the whole viscosity once a frame, whatever the frame rate (cycle 7a)."));
	TAutoConsoleVariable<float> CVarStylePendulum(TEXT("mwh.HairSim.StylePendulum"), 1.3f,
		TEXT("Style: the pull of a pendulum as long as the node's way from the scalp, times this (1.0 to 1.6)."));
	TAutoConsoleVariable<float> CVarStyleLength(TEXT("mwh.HairSim.StyleLength"), 3.5f,
		TEXT("Style: a hair's own bend length (cm), over which it bends under its weight: the pull near the scalp."));
	TAutoConsoleVariable<float> CVarStyleDamping(TEXT("mwh.HairSim.StyleDamping"), 0.2f,
		TEXT("Style: the damping ratio of the pull near the scalp."));
	TAutoConsoleVariable<float> CVarStyleDrag(TEXT("mwh.HairSim.StyleDrag"), 3.f,
		TEXT("Style: the drag of the air about the hair (1/s): what makes it come to rest (2 to 4)."));
	TAutoConsoleVariable<float> CVarStyleBounce(TEXT("mwh.HairSim.StyleBounce"), 0.15f,
		TEXT("Style: how much of a bounce of the head the hair does not feel as weight (0.3 and more lifts long hair in a walk)."));
	TAutoConsoleVariable<float> CVarStyleCap(TEXT("mwh.HairSim.StyleCap"), 1.f,
		TEXT("Style: the largest pull towards the groomed place, in g."));
	TAutoConsoleVariable<float> CVarStyleBend(TEXT("mwh.HairSim.StyleBend"), 0.3f,
		TEXT("Style: the scale on the bend stiffness, after the makeup (0.3 to 0.6); a change restarts the hair."));
	TAutoConsoleVariable<float> CVarStyleWind(TEXT("mwh.HairSim.StyleWind"), 0.25f,
		TEXT("Style: the share of the wind the hair takes."));
	// (off: with the head held turned it takes hair that rightly lies on a shoulder for thrown, and sinks it into the body for as long as the head stays turned)
	TAutoConsoleVariable<int32> CVarStyleHome(TEXT("mwh.HairSim.StyleHome"), 0,
		TEXT("Style, 1: a strand that hangs far off its groomed place for half a second comes home (more pull, no friction, through the host's bodies: also hair that lies on a shoulder while the head is held turned); 0: the pull towards the groomed place alone brings it back."));
	TAutoConsoleVariable<float> CVarKeepScale(TEXT("mwh.HairSim.KeepScale"), 0.2f,
		TEXT("The share of the collision radius that the head's own bodies hold the hair off by. 1: the whole radius (cycle 7a)."));
	TAutoConsoleVariable<float> CVarFrictionOwn(TEXT("mwh.HairSim.FrictionOwn"), 0.25f,
		TEXT("The hair's friction on the head's own bodies and the face. Under 0: the groom asset's (cycle 7a)."));
	TAutoConsoleVariable<float> CVarFrictionHost(TEXT("mwh.HairSim.FrictionHost"), 0.2f,
		TEXT("The hair's friction on the host's bodies (neck, shoulders, trunk, arms). Under 0: the groom asset's (cycle 7a)."));
	// (off: measured on the standard body it takes the support from hair that lies well, and the long group rests 1.6 cm from its groomed place instead of 0.12; the slim bodies it is for were never run)
	TAutoConsoleVariable<int32> CVarStyleFade(TEXT("mwh.HairSim.StyleFade"), 0,
		TEXT("Style, 1: hair that was groomed lying on a wider body hangs under its whole weight onto the body as it is; 0: the style carries every node's weight, whatever is under it. A change restarts the hair."));
	TAutoConsoleVariable<float> CVarStyleFadeGap(TEXT("mwh.HairSim.StyleFadeGap"), 1.f,
		TEXT("StyleFade: how much farther off (cm) the body as it is may lie than the one the hair was groomed on before the support begins to fade (it is gone 2 cm farther). A change restarts the hair."));
	TAutoConsoleVariable<float> CVarStyleChest(TEXT("mwh.HairSim.StyleChest"), 0.4f,
		TEXT("Style: the share of its groomed place that the trunk's skin carries for hair that was groomed lying on it (the head carries the rest). 0: the head carries all of it. A change restarts the hair."));
	TAutoConsoleVariable<int32> CVarStyleCarry(TEXT("mwh.HairSim.StyleCarry"), 1,
		TEXT("Style, 1: the hair goes with the head's own motion along the line of gravity as its roots do (the head's change of velocity over the frame, less StyleBounce of it, at the frame's first sub-step; never more downward than a free fall); 0: the support's size follows the head's acceleration smoothed over 0.03 s (the first form of cycle 8: about 30 ms late)."));
	TAutoConsoleVariable<float> CVarStyleCarryWindow(TEXT("mwh.HairSim.StyleCarryWindow"), 0.04f,
		TEXT("Style: the time (s) over which the limits of StyleCarry's motion hold (never more downward than a free fall, 4 g upward): a little more than one key of a 30 Hz clip, whose velocity changes in jumps at higher frame rates. 0: each frame alone, which cuts those jumps and leaves the hair above a falling head, the more the higher the frame rate."));
	TAutoConsoleVariable<float> CVarStyleAir(TEXT("mwh.HairSim.StyleAir"), 1.f,
		TEXT("Style: the share of the motion that StyleCarry gives the hair that the air about it takes too (1: the drag works only on how the hair moves against what the head carries; 0: still air, a falling head leaves the hair behind)."));
	TAutoConsoleVariable<float> CVarStyleDrop(TEXT("mwh.HairSim.StyleDrop"), 2.f,
		TEXT("Style: the height (cm) over which the style stops carrying the weight of a node that is above its groomed place: lifted hair falls back under its own weight. 0: the weight is carried wherever the node is."));
}

FMwhHairStyle FMwhHairStyle::FromConsole()
{
	FMwhHairStyle Style;
	Style.bStyle = CVarStyle.GetValueOnGameThread() != 0;
	Style.bFitStep = CVarFitStep.GetValueOnGameThread() != 0;
	Style.GridTime = FMath::Max(CVarGridTime.GetValueOnGameThread(), 0.f);
	Style.Pendulum = FMath::Clamp(CVarStylePendulum.GetValueOnGameThread(), 0.f, 10.f);
	Style.Length = FMath::Clamp(CVarStyleLength.GetValueOnGameThread(), 0.f, 30.f);
	Style.Damping = FMath::Clamp(CVarStyleDamping.GetValueOnGameThread(), 0.f, 2.f);
	Style.Drag = FMath::Clamp(CVarStyleDrag.GetValueOnGameThread(), 0.f, 60.f);
	Style.Bounce = FMath::Clamp(CVarStyleBounce.GetValueOnGameThread(), 0.f, 1.f);
	Style.Cap = FMath::Clamp(CVarStyleCap.GetValueOnGameThread(), 0.f, 100.f);
	Style.Bend = FMath::Clamp(CVarStyleBend.GetValueOnGameThread(), 0.01f, 4.f);
	Style.Wind = FMath::Clamp(CVarStyleWind.GetValueOnGameThread(), 0.f, 1.f);
	Style.bHome = CVarStyleHome.GetValueOnGameThread() != 0;
	Style.KeepScale = FMath::Clamp(CVarKeepScale.GetValueOnGameThread(), 0.f, 1.f);
	Style.FrictionOwn = FMath::Min(CVarFrictionOwn.GetValueOnGameThread(), 4.f);
	Style.FrictionHost = FMath::Min(CVarFrictionHost.GetValueOnGameThread(), 4.f);
	Style.bFade = CVarStyleFade.GetValueOnGameThread() != 0;
	Style.FadeGap = FMath::Clamp(CVarStyleFadeGap.GetValueOnGameThread(), 0.f, 100.f);
	Style.Chest = FMath::Clamp(CVarStyleChest.GetValueOnGameThread(), 0.f, 1.f);
	Style.bCarry = CVarStyleCarry.GetValueOnGameThread() != 0;
	Style.CarryWindow = FMath::Clamp(CVarStyleCarryWindow.GetValueOnGameThread(), 0.f, 0.5f);
	Style.Air = FMath::Clamp(CVarStyleAir.GetValueOnGameThread(), 0.f, 1.f);
	Style.Drop = FMath::Clamp(CVarStyleDrop.GetValueOnGameThread(), 0.f, 100.f);
	return Style;
}
