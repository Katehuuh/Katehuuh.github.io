#include "MwhPerf.h"

#include "DynamicResolutionState.h"
#include "DynamicRHI.h"
#include "Engine/Engine.h"
#include "HAL/PlatformTime.h"
#include "RenderTimer.h"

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
	S.FrameMs = DeltaSeconds * 1000.f;
	S.GameMs = float(FPlatformTime::ToMilliseconds(GGameThreadTime));
	S.WaitMs = float(FPlatformTime::ToMilliseconds(GGameThreadWaitTime));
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
