#pragma once

#include "CoreMinimal.h"

struct FMwhHairSimSettings;

/**
 * The quality ladder: every groom's own solver settings unless the solver is what holds the frames back, cheaper ones then.
 *
 * Level 0 is the groom's settings, untouched. Each level above it costs less and is a little further from level 0's motion;
 * they are in the order of that distance as measured, the smallest first (Docs/HAIR_SIM.md has the numbers):
 *
 *   1  root-to-tip order, at most 7 iterations
 *   2  root-to-tip order, at most 5 iterations
 *   3  ... and sub-steps 4/3 as long (3 for the groom solver's 4 at 60 fps, 6 for its 8 at 30 fps)
 *   4  ... and no velocity grid
 *   5  ... and sub-steps twice as long
 *   6  ... and sub-steps four times as long
 *
 * A level changes how the solver works from the next frame on and nothing else: the hair keeps its state and moves to its
 * new balance over the following frames. Between levels 0 to 4 that is a few millimetres; levels 5 and 6 hang centimetres
 * lower, which shows as they come and go, so the ladder stops at mwh.HairSim.MaxLevel (4) by itself.
 *
 * The solves run on workers beside the frame, and the render thread waits for them before the frame's hair update. So the
 * solver holds a frame back only where that wait is a large part of it. The ladder goes down while the frames are slow
 * (under mwh.HairSim.MinFps) AND the render thread waits for the solves for more than mwh.HairSim.HoldShare of the frame; a
 * low or uneven frame rate alone never moves it (the solver's cost follows the frame's length: a 30 fps frame runs twice
 * the sub-steps of a 60 fps one). Once a descent ends it is judged by its effect: if the frames are still slow and did
 * not get a tenth shorter, the solver was not what held them, the ladder goes back to where it started and leaves the
 * levels alone for a while (longer each time). It goes back up one level at a time once the solver has not held the frames for a while; a step up that had
 * to be taken back makes the next one wait longer. mwh.HairSim.Quality holds one level instead.
 *
 * One ladder for all grooms, game thread only.
 */
class FMwhHairSimQuality
{
public:
	static constexpr int32 NumLevels = 7;

	static FMwhHairSimQuality& Get();

	/**
	 * Called by every simulating component in its tick, with its last solve's numbers: its wall time and how long the render
	 * thread waited for it (ms). The first call of a frame closes the frame before it and decides.
	 * Returns the level to solve this frame at.
	 */
	int32 Report(float ComponentSolveMs, float ComponentRenderWaitMs);

	/** Limits Settings to what Level allows; a level never asks for more than the groom or a console variable does */
	static void Apply(int32 Level, FMwhHairSimSettings& Settings);

private:
	void CloseFrame(double Now);
	void SetLevel(int32 NewLevel, const TCHAR* Why);

	static constexpr int32 Window = 32;

	uint64 Frame = 0;
	double FrameStart = 0.0;
	/** The open frame's reports: the solves and the render thread's waits, summed (grooms share the workers) */
	float OpenSolveMs = 0.f;
	float OpenWaitMs = 0.f;
	/** The last frames' numbers since the level changed */
	float Solves[Window] = {};
	float Waits[Window] = {};
	float Frames[Window] = {};
	int32 Samples = 0;
	int32 Level = 0;

	/** A descent under way: where it started and how long the frames were then */
	bool bDescending = false;
	int32 DescentLevel = 0;
	float DescentFrameMs = 0.f;
	/** No descent before this time (the last one did not shorten the frames), and how long the next such wait is */
	double NoDownUntil = 0.0;
	double DownWait = 30.0;

	/** Since when the solver has not held the frames (0: it does) */
	double FreeSince = 0.0;
	double LastUp = 0.0;
	double UpWait = 2.0;
};
