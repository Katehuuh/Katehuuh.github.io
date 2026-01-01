#include "MwhHairSimQuality.h"

#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "MwhHairSimulation.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhHairSimQuality, Log, All);

namespace
{
	TAutoConsoleVariable<int32> CVarQuality(TEXT("mwh.HairSim.Quality"), -1,
		TEXT("The solver's quality level: -1 the ladder (down while the solver holds the frames back, up when it does not), 0 the grooms' own settings, 1 to 6 cheaper ones"));
	TAutoConsoleVariable<int32> CVarMaxLevel(TEXT("mwh.HairSim.MaxLevel"), 4,
		TEXT("The ladder: the cheapest level it goes to by itself (levels 5 and 6 change the hair's shape by centimetres and show as they come and go)"));
	TAutoConsoleVariable<float> CVarMinFps(TEXT("mwh.HairSim.MinFps"), 58.f,
		TEXT("The ladder: frames are slow under this frame rate. Slow frames alone do not move the ladder: the solver must hold them (mwh.HairSim.HoldShare)"));
	TAutoConsoleVariable<float> CVarHoldShare(TEXT("mwh.HairSim.HoldShare"), 0.25f,
		TEXT("The ladder: the solver holds a frame when the render thread waits for the hair solves for more than this share of the frame"));

	struct FLevel
	{
		float StepScale;
		int32 MaxIterations;
		bool bSweep;
		bool bViscosity;
	};

	const FLevel Levels[FMwhHairSimQuality::NumLevels] =
	{
		{ 1.f, 0, false, true },
		{ 1.f, 7, true, true },
		{ 1.f, 5, true, true },
		{ 4.f / 3.f, 5, true, true },
		{ 4.f / 3.f, 5, true, false },
		{ 2.f, 5, true, false },
		{ 4.f, 5, true, false },
	};

	/** How long a level runs before its numbers count (frames), and the wait before a step up (s) */
	constexpr int32 SettleFrames = 30;
	constexpr double FirstUpWait = 2.0;
	constexpr double LongestUpWait = 300.0;
	/** A descent this soon after a step up was that step's doing (s) */
	constexpr double TakenBackWithin = 10.0;
	/** A descent helped when the frames got this much shorter; one that did not is not tried again for a while (s) */
	constexpr float HelpedRatio = 0.9f;
	constexpr double FirstDownWait = 30.0;
	constexpr double LongestDownWait = 600.0;

	float Median(TConstArrayView<float> Values)
	{
		TArray<float, TInlineAllocator<32>> Sorted(Values);
		Sorted.Sort();
		return Sorted[Sorted.Num() / 2];
	}

	int32 Smaller(int32 A, int32 B)
	{
		return A <= 0 ? B : (B <= 0 ? A : FMath::Min(A, B));
	}
}

FMwhHairSimQuality& FMwhHairSimQuality::Get()
{
	static FMwhHairSimQuality Instance;
	return Instance;
}

void FMwhHairSimQuality::Apply(int32 InLevel, FMwhHairSimSettings& Settings)
{
	const FLevel& L = Levels[FMath::Clamp(InLevel, 0, NumLevels - 1)];
	Settings.StepScale = FMath::Max(Settings.StepScale, L.StepScale);
	Settings.MaxIterations = Smaller(Settings.MaxIterations, L.MaxIterations);
	Settings.bSweep = Settings.bSweep || L.bSweep;
	Settings.bViscosity = Settings.bViscosity && L.bViscosity;
}

int32 FMwhHairSimQuality::Report(float ComponentSolveMs, float ComponentRenderWaitMs)
{
	check(IsInGameThread());
	if (Frame != GFrameCounter)
	{
		Frame = GFrameCounter;
		CloseFrame(FPlatformTime::Seconds());
	}
	OpenSolveMs += ComponentSolveMs;
	OpenWaitMs += ComponentRenderWaitMs;
	return Level;
}

void FMwhHairSimQuality::SetLevel(int32 NewLevel, const TCHAR* Why)
{
	UE_LOGF(LogMwhHairSimQuality, Display, "MWHHAIR quality %d -> %d (%ls)", Level, NewLevel, Why);
	Level = NewLevel;
	Samples = 0;
	FreeSince = 0.0;
}

void FMwhHairSimQuality::CloseFrame(double Now)
{
	const float FrameMs = float((Now - FrameStart) * 1000.0);
	const float SolveMs = OpenSolveMs;
	const float WaitMs = OpenWaitMs;
	FrameStart = Now;
	OpenSolveMs = 0.f;
	OpenWaitMs = 0.f;

	const int32 Held = CVarQuality.GetValueOnGameThread();
	if (Held >= 0)
	{
		if (Level != FMath::Min(Held, NumLevels - 1))
		{
			SetLevel(FMath::Min(Held, NumLevels - 1), TEXT("held by mwh.HairSim.Quality"));
		}
		bDescending = false;
		return;
	}
	// (a frame after a pause, a load or a dragged window says nothing about the machine)
	if (FrameMs <= 0.f || FrameMs > 250.f)
	{
		return;
	}
	Solves[Samples % Window] = SolveMs;
	Waits[Samples % Window] = WaitMs;
	Frames[Samples % Window] = FrameMs;
	++Samples;
	if (Samples < SettleFrames)
	{
		return;
	}
	// medians: a frame the browser or the system held back is not the machine falling behind
	const int32 Count = FMath::Min(Samples, Window);
	const float Solve = Median(MakeArrayView(Solves, Count));
	const float Wait = Median(MakeArrayView(Waits, Count));
	const float FrameTime = Median(MakeArrayView(Frames, Count));
	// The solver is what holds the frames back when they are slow and the render thread spends a large part of them waiting
	// for the solves. A low frame rate alone says nothing: the solves run beside the frame, and a longer frame simulates
	// more time (its solve is longer by as much).
	const bool bSlow = FrameTime > 1000.f / FMath::Max(CVarMinFps.GetValueOnGameThread(), 1.f);
	const bool bHolds = bSlow && Wait > FMath::Clamp(CVarHoldShare.GetValueOnGameThread(), 0.01f, 1.f) * FrameTime;
	const int32 MaxLevel = FMath::Clamp(CVarMaxLevel.GetValueOnGameThread(), 0, NumLevels - 1);

	if (bHolds && Level < MaxLevel && Now >= NoDownUntil)
	{
		if (!bDescending)
		{
			bDescending = true;
			DescentLevel = Level;
			DescentFrameMs = FrameTime;
			UpWait = (Now - LastUp < TakenBackWithin) ? FMath::Min(UpWait * 2.0, LongestUpWait) : FirstUpWait;
		}
		SetLevel(Level + 1, *FString::Printf(TEXT("the solver holds the frames: frame %.1f ms, the render thread waits %.2f ms for solves of %.2f ms"), FrameTime, Wait, Solve));
	}
	else if (bDescending)
	{
		// The descent is over (the solver holds the frames no more, or there is no level left): did it help? It did when
		// the frames are slow no more, or got shorter by a tenth (near the display's rate a frame of 17.3 ms that becomes
		// one of 16.7 ms is back on time, though only 4 % shorter).
		bDescending = false;
		if (bSlow && FrameTime > DescentFrameMs * HelpedRatio)
		{
			NoDownUntil = Now + DownWait;
			DownWait = FMath::Min(DownWait * 2.0, LongestDownWait);
			SetLevel(DescentLevel, *FString::Printf(TEXT("the descent did not shorten the frames (%.1f ms, %.1f before): the solver is not what holds them"), FrameTime, DescentFrameMs));
		}
		else
		{
			DownWait = FirstDownWait;
		}
	}
	else if (Level > 0 && !bHolds)
	{
		if (FreeSince == 0.0)
		{
			FreeSince = Now;
		}
		else if (Now - FreeSince >= UpWait)
		{
			LastUp = Now;
			SetLevel(Level - 1, *FString::Printf(TEXT("the solver does not hold the frames: frame %.1f ms, the render thread waits %.2f ms for solves of %.2f ms"), FrameTime, Wait, Solve));
		}
	}
	else
	{
		FreeSince = 0.0;
	}
}
