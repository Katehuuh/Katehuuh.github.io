#pragma once

// Private to the live face actor (MwhLiveFace.cpp, MwhLiveBody.cpp): what tasks and render commands hand back to the actor
// (they never touch the actor itself), and the timing summaries the test lines print.

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "HAL/PlatformMemory.h"
#include "MwhBodyModel.h"
#include "MwhFaceModel.h"

struct FMwhLiveFaceMailbox
{
	struct FResult
	{
		EMwhFaceOp Op = EMwhFaceOp::Refresh;
		TSharedPtr<FMwhFaceUpdate> Update;
		bool bInit = false;
		bool bInitOk = false;
		FString Error;
		TArray<FString> Report;
		/** A body request's result (the face's update, if any, is the face following it) */
		bool bBody = false;
		EMwhBodyOp BodyOp = EMwhBodyOp::Refresh;
		TSharedPtr<FMwhBodyUpdate> BodyUpdate;
		double FaceMs = 0.0;
		/** The body model's init */
		bool bBodyInit = false;
		/** The task sends another result after this one (a commit's skin weights): it is still running */
		bool bMore = false;
		/** A result that only carries the committed body's skin weights */
		bool bSkinWeights = false;
		/** A rig's result */
		TSharedPtr<struct FMwhRigResult> Rig;
		/** A job's end (export): its Done runs on the game thread */
		TSharedPtr<struct FMwhModelJob> Job;
		/** A body request made nothing because its file did not load: why, in plain words */
		FString BodyError;
		/** An import's DNA fit (face or body): done, and why it failed ("" when it did not) */
		bool bImportOp = false;
		FString ImportError;
		/** The task behind it is counted as done already (AMwhLiveFace::ApplyResults) */
		bool bTaskEnded = false;
	};
	struct FUpload
	{
		EMwhFaceOp Op = EMwhFaceOp::Refresh;
		bool bBody = false;
		bool bBodyCommit = false;
		double UploadMs = 0.0;
		double LatencyMs = 0.0;
	};

	void Push(FResult&& Result)
	{
		FScopeLock Lock(&Mutex);
		Results.Add(MoveTemp(Result));
	}
	void Push(const FUpload& Upload)
	{
		FScopeLock Lock(&Mutex);
		Uploads.Add(Upload);
	}
	void Take(TArray<FResult>& OutResults, TArray<FUpload>& OutUploads)
	{
		FScopeLock Lock(&Mutex);
		OutResults = MoveTemp(Results);
		OutUploads = MoveTemp(Uploads);
		Results.Reset();
		Uploads.Reset();
	}

	/** Taken and not applied yet, in the order they came (the game thread's: AMwhLiveFace::ApplyResults) */
	TArray<FResult> Arrived;
	TArray<FUpload> ArrivedUploads;

private:
	FCriticalSection Mutex;
	TArray<FResult> Results;
	TArray<FUpload> Uploads;
};

struct FMwhEditTimings;

namespace MwhLive
{
	/** updates, evaluate / build / upload / latency medians, frame rate (MwhLiveFace.cpp) */
	FString TimingLine(const FMwhEditTimings& T);

	/** Writes a model's committed vertices (float xyz) to Saved/MwhP2/<name>.bin; returns the UE_RUN MWH_DUMP line that says so (MwhLiveFace.cpp) */
	FString WriteVertexDump(const FString& Name, const TArray<FVector3f>& Vertices);

	inline double Median(TArray<double> Values)
	{
		if (Values.IsEmpty())
		{
			return 0.0;
		}
		Values.Sort();
		return Values[Values.Num() / 2];
	}

	inline double Percentile(TArray<double> Values, double P)
	{
		if (Values.IsEmpty())
		{
			return 0.0;
		}
		Values.Sort();
		return Values[FMath::Clamp(int32(P * (Values.Num() - 1) + 0.5), 0, Values.Num() - 1)];
	}

	inline double MaxOf(const TArray<double>& Values)
	{
		double Out = 0.0;
		for (double V : Values)
		{
			Out = FMath::Max(Out, V);
		}
		return Out;
	}

	inline FString MemoryLine()
	{
		const FPlatformMemoryStats Stats = FPlatformMemory::GetStats();
		return FString::Printf(TEXT("mem_used_mb=%.0f mem_peak_mb=%.0f"), double(Stats.UsedPhysical) / (1024.0 * 1024.0),
			double(Stats.PeakUsedPhysical) / (1024.0 * 1024.0));
	}
}
