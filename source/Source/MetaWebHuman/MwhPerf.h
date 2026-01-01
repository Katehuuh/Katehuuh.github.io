#pragma once

#include "CoreMinimal.h"

/**
 * The frame's numbers behind the viewport's Show FPS and Show Stats (the Creator's viewport menu has both: Ctrl+Shift+H and Shift+L
 * in the engine's editor viewports) and behind the test line the `mwh.fps` script step prints in every configuration (UE_RUN MWH_PERF).
 *
 * The engine keeps these in every configuration, Shipping too (RenderTimer.h, the RHI's GPU frame time): the game thread's time with its
 * waits taken out, its waits, the render thread's time and the GPU's. On the web the GPU's comes from the WebGPU queue's timestamps when
 * the adapter has them (where it has not, GpuMs stays 0 and the readout says so), and the dynamic resolution's share is the engine's own.
 */
struct FMwhPerfWindow
{
	int32 Frames = 0;
	/** Frames over the window's seconds */
	float Fps = 0.f;
	/** The game's frame (from one tick to the next, on the clock): mean, 95th percentile, longest (ms) */
	float FrameMs = 0.f;
	float FrameP95Ms = 0.f;
	float FrameMaxMs = 0.f;
	/** The longest of the game thread's, the render thread's and the GPU's frames (ms): which of them the longest frame was */
	float GameMaxMs = 0.f;
	float RenderMaxMs = 0.f;
	float GpuMaxMs = 0.f;
	/** The game thread's work (waits taken out), and its waits for the render thread or the GPU (ms, means) */
	float GameMs = 0.f;
	float WaitMs = 0.f;
	/** The render thread's frame (ms, mean) */
	float RenderMs = 0.f;
	/** The GPU's frame (ms, mean); 0 when no frame was timed */
	float GpuMs = 0.f;
	/** The dynamic resolution's share of the canvas on each axis (1: the whole canvas), mean */
	float Resolution = 1.f;
	/** Whether the engine's dynamic resolution is on (a GPU with timestamps; the page's own setting) */
	bool bDynamicResolution = false;
	/** The seconds these frames cover (less than asked for: more frames went by than are kept) */
	float Seconds = 0.f;
};

/** What a step of the game thread takes while something is put on or changed: a page line (UE_RUN MWH_WEAR_COST) when it is `AtLeastMs` or more, as such a step drops a frame */
struct FMwhStepCost
{
	explicit FMwhStepCost(const TCHAR* InStep, double InAtLeastMs = 2.0);
	~FMwhStepCost();

private:
	const TCHAR* Step;
	double AtLeastMs;
	double Start;
};

/** The parts of such a step in one page line (UE_RUN MWH_WEAR_LAPS) with mwh.Debug.WearLaps 1, when they take `AtLeastMs` or more together */
struct FMwhLaps
{
	explicit FMwhLaps(const TCHAR* InStep, double InAtLeastMs = 1.0);
	~FMwhLaps();
	/** The time since the last call (or the start) is this part's; added to what the part has */
	void At(const TCHAR* Part);
	/** mwh.Debug.WearLaps */
	static bool IsOn();

private:
	const TCHAR* Step;
	double AtLeastMs;
	double Last;
	bool bOn;
	TArray<TPair<const TCHAR*, double>, TInlineAllocator<32>> Parts;
};

class FMwhPerf
{
public:
	static FMwhPerf& Get();

	/** Takes one frame's numbers; the game thread, once a frame (the controller's tick) */
	void Tick(float DeltaSeconds);

	/** The frames of the last `Seconds` seconds, summarised */
	FMwhPerfWindow Window(double Seconds) const;

	/** The last frame's time (ms) on the clock, from one tick to the next: a tick's own delta is the fixed step in a run with one (always 1/60 s,
	 *  whatever the frame took), and the engine cuts it at 0.4 s */
	float LastFrameMs() const { return LastMs; }

private:
	struct FSample
	{
		double Time = 0.0;
		float FrameMs = 0.f, GameMs = 0.f, WaitMs = 0.f, RenderMs = 0.f, GpuMs = 0.f, Resolution = 1.f;
		bool bDynamicResolution = false;
	};
	/** (two minutes at 60 frames a second, 20 s at 400: a webcam cost run's windows are 20 to 30 s) */
	static constexpr int32 Capacity = 8192;
	TArray<FSample> Samples;
	int32 Next = 0;
	double LastTick = -1.0;
	float LastMs = 0.f;
};
