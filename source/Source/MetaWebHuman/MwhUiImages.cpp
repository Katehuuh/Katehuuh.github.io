#include "MwhUiImages.h"

#include "Async/Async.h"
#include "Engine/Texture2D.h"
#include "HAL/PlatformTime.h"
#include "ImageUtils.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace
{
	struct FEntry
	{
		TFuture<TArray<uint8>> Bytes;
		bool bRequested = false;
		bool bFailed = false;
		/** After a failure: when it is read again, 15 s later, then after twice as long each time, up to 4 minutes (a short network loss while the
		 *  panel filled must not leave a tile blank for the visit; a file that is not there is not asked for all the time) */
		double RetryAt = 0.0;
		double RetryIn = 15.0;
		TWeakObjectPtr<UTexture2D> Texture;
	};

	TMap<FString, FEntry>& Entries()
	{
		static TMap<FString, FEntry> Map;
		return Map;
	}

	/** The entry of a path, looked up by the view (the map's keys are case-insensitive, as the view's hash is) */
	FEntry* Find(FStringView RelPath)
	{
		return Entries().FindByHash(GetTypeHash(RelPath), RelPath);
	}

	/** One decode a frame: a panel of twelve tiles does not stall a frame */
	uint64 GDecodedFrame = 0;

	/** It failed and its next read is not due yet */
	bool IsWaiting(const FEntry& Entry)
	{
		return Entry.bFailed && !Entry.bRequested && FPlatformTime::Seconds() < Entry.RetryAt;
	}
}

namespace MwhUiImages
{
	UTexture2D* Get(FStringView RelPath)
	{
		FEntry* Found = Find(RelPath);
		FEntry& Entry = Found ? *Found : Entries().Add(FString(RelPath));
		if (Entry.Texture.IsValid())
		{
			return Entry.Texture.Get();
		}
		if (IsWaiting(Entry))
		{
			return nullptr;
		}
		if (!Entry.bRequested)
		{
			Entry.bRequested = true;
			const FString Path = FPaths::ProjectContentDir() / TEXT("MwhUi") / (FString(RelPath) + TEXT(".png"));
			Entry.Bytes = Async(EAsyncExecution::ThreadPool, [Path]()
				{
					TArray<uint8> Bytes;
					FFileHelper::LoadFileToArray(Bytes, *Path, FILEREAD_Silent);
					return Bytes;
				});
			return nullptr;
		}
		if (!Entry.Bytes.IsReady() || GDecodedFrame == GFrameCounter)
		{
			return nullptr;
		}
		GDecodedFrame = GFrameCounter;
		const TArray<uint8> Bytes = Entry.Bytes.Get();
		UTexture2D* Texture = Bytes.Num() > 0 ? FImageUtils::ImportBufferAsTexture2D(Bytes) : nullptr;
		if (!Texture)
		{
			Entry.bFailed = true;
			Entry.RetryAt = FPlatformTime::Seconds() + Entry.RetryIn;
			Entry.RetryIn = FMath::Min(Entry.RetryIn * 2.0, 240.0);
			Entry.bRequested = false;
			return nullptr;
		}
		Entry.bFailed = false;
		Texture->AddToRoot();
		Texture->Filter = TF_Bilinear;
		Texture->NeverStream = true;
		Entry.Texture = Texture;
		return Texture;
	}

	bool Failed(FStringView RelPath)
	{
		const FEntry* Entry = Find(RelPath);
		// (once its next read is due it is no failure, so that who shows something else for it asks for it again)
		return Entry && IsWaiting(*Entry);
	}
}
