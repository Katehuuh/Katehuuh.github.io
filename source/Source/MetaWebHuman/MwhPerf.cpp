#include "MwhPerf.h"

#include "DynamicResolutionState.h"
#include "DynamicRHI.h"
#include "Engine/Engine.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "MwhPage.h"
#include "RenderTimer.h"

FMwhStepCost::FMwhStepCost(const TCHAR* InStep, double InAtLeastMs)
	: Step(InStep)
	, AtLeastMs(InAtLeastMs)
	, Start(FPlatformTime::Seconds())
{
}

FMwhStepCost::~FMwhStepCost()
{
	const double Ms = (FPlatformTime::Seconds() - Start) * 1000.0;
	if (Ms >= AtLeastMs)
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_WEAR_COST step=%s ms=%.1f"), Step, Ms));
	}
}

static TAutoConsoleVariable<int32> CVarWearLaps(TEXT("mwh.Debug.WearLaps"), 0, TEXT("1: the parts of each step of a garment's arrival on the game thread, in ms (UE_RUN MWH_WEAR_LAPS)"));

FMwhLaps::FMwhLaps(const TCHAR* InStep, double InAtLeastMs)
	: Step(InStep)
	, AtLeastMs(InAtLeastMs)
	, Last(FPlatformTime::Seconds())
	, bOn(CVarWearLaps.GetValueOnAnyThread() != 0)
{
}

bool FMwhLaps::IsOn()
{
	return CVarWearLaps.GetValueOnAnyThread() != 0;
}

void FMwhLaps::At(const TCHAR* Part)
{
	if (!bOn)
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	TPair<const TCHAR*, double>* Known = Parts.FindByPredicate([Part](const TPair<const TCHAR*, double>& One) { return FCString::Strcmp(One.Key, Part) == 0; });
	(Known ? *Known : Parts.Emplace_GetRef(Part, 0.0)).Value += (Now - Last) * 1000.0;
	Last = Now;
}

FMwhLaps::~FMwhLaps()
{
	if (!bOn)
	{
		return;
	}
	At(TEXT("rest"));
	double Sum = 0.0;
	FString Line;
	for (const TPair<const TCHAR*, double>& One : Parts)
	{
		Sum += One.Value;
		Line += One.Value >= 0.05 ? FString::Printf(TEXT(" %s=%.2f"), One.Key, One.Value) : FString();
	}
	if (Sum >= AtLeastMs)
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_WEAR_LAPS step=%s ms=%.2f%s"), Step, Sum, *Line));
	}
}

FMwhPerf& FMwhPerf::Get()
{
	static FMwhPerf Instance;
	return Instance;
}

void FMwhPerf::Tick(float DeltaSeconds)
{
	check(IsInGameThread());
	if (Samples.IsEmpty())
	{
		Samples.SetNum(Capacity);
	}
	FSample& S = Samples[Next++ % Capacity];
	S.Time = FPlatformTime::Seconds();
	LastMs = LastTick >= 0.0 ? float((S.Time - LastTick) * 1000.0) : DeltaSeconds * 1000.f;
	LastTick = S.Time;
	S.FrameMs = LastMs;
	S.GameMs = float(FPlatformTime::ToMilliseconds(GGameThreadTime));
	S.WaitMs = float(FPlatformTime::ToMilliseconds(GGameThreadWaitTime));
	if (CVarWearLaps.GetValueOnGameThread() != 0)
	{
		// (the frame before this one, as the engine timed it)
		static int32 Frames = 0;
		static float Sum = 0.f, Most = 0.f;
		Sum += S.GameMs;
		Most = FMath::Max(Most, S.GameMs);
		if (S.GameMs > 8.f)
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_LONG_FRAME game_ms=%.1f frame_ms=%.1f"), S.GameMs, S.FrameMs));
		}
		if (++Frames == 60)
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_FRAMES game_mean_ms=%.2f game_most_ms=%.1f"), Sum / 60.f, Most));
			Frames = 0;
			Sum = Most = 0.f;
		}
	}
	S.RenderMs = float(FPlatformTime::ToMilliseconds(GRenderThreadTime));
	S.GpuMs = float(FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles(0)));
	S.Resolution = 1.f;
	S.bDynamicResolution = false;
	if (GEngine)
	{
		FDynamicResolutionStateInfos Infos;
		GEngine->GetDynamicResolutionCurrentStateInfos(Infos);
		if (Infos.Status == EDynamicResolutionStatus::Enabled)
		{
			S.bDynamicResolution = true;
			S.Resolution = Infos.ResolutionFractionApproximations[GDynamicPrimaryResolutionFraction];
		}
	}
}

FMwhPerfWindow FMwhPerf::Window(double Seconds) const
{
	FMwhPerfWindow Out;
	if (Samples.IsEmpty())
	{
		return Out;
	}
	const double Now = FPlatformTime::Seconds();
	TArray<float, TInlineAllocator<256>> Frames;
	double Game = 0.0, Wait = 0.0, Render = 0.0, Gpu = 0.0, Res = 0.0, Span = 0.0;
	int32 GpuFrames = 0;
	for (int32 Back = 1; Back <= FMath::Min(Capacity, Next); ++Back)
	{
		const FSample& S = Samples[(Next - Back) % Capacity];
		if (Now - S.Time > Seconds)
		{
			break;
		}
		Frames.Add(S.FrameMs);
		Span += S.FrameMs;
		Game += S.GameMs;
		Wait += S.WaitMs;
		Render += S.RenderMs;
		Res += S.Resolution;
		Out.GameMaxMs = FMath::Max(Out.GameMaxMs, S.GameMs);
		Out.RenderMaxMs = FMath::Max(Out.RenderMaxMs, S.RenderMs);
		Out.GpuMaxMs = FMath::Max(Out.GpuMaxMs, S.GpuMs);
		Out.bDynamicResolution |= S.bDynamicResolution;
		if (S.GpuMs > 0.f)
		{
			Gpu += S.GpuMs;
			++GpuFrames;
		}
	}
	Out.Frames = Frames.Num();
	if (Out.Frames == 0 || Span <= 0.0)
	{
		return Out;
	}
	const double N = double(Out.Frames);
	Out.Seconds = float(Span / 1000.0);
	Out.Fps = float(N * 1000.0 / Span);
	Out.FrameMs = float(Span / N);
	Out.GameMs = float(Game / N);
	Out.WaitMs = float(Wait / N);
	Out.RenderMs = float(Render / N);
	Out.GpuMs = GpuFrames > 0 ? float(Gpu / GpuFrames) : 0.f;
	Out.Resolution = float(Res / N);
	Frames.Sort();
	Out.FrameP95Ms = Frames[FMath::Clamp(int32(0.95 * (Frames.Num() - 1) + 0.5), 0, Frames.Num() - 1)];
	Out.FrameMaxMs = Frames.Last();
	return Out;
}
