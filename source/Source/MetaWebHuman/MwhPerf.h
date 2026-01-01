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
	/** The game's frame (the delta time of each tick): mean, 95th percentile, longest (ms) */
	float FrameMs = 0.f;
	float FrameP95Ms = 0.f;
	float FrameMaxMs = 0.f;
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
};

class FMwhPerf
{
public:
	static FMwhPerf& Get();

	/** Takes one frame's numbers; the game thread, once a frame (the controller's tick) */
	void Tick(float DeltaSeconds);

	/** The frames of the last `Seconds` seconds, summarised */
	FMwhPerfWindow Window(double Seconds) const;

private:
	struct FSample
	{
		double Time = 0.0;
		float FrameMs = 0.f, GameMs = 0.f, WaitMs = 0.f, RenderMs = 0.f, GpuMs = 0.f, Resolution = 1.f;
		bool bDynamicResolution = false;
	};
	static constexpr int32 Capacity = 1024;
	TArray<FSample> Samples;
	int32 Next = 0;
};
