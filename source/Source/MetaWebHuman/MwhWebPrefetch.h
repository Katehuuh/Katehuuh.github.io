// The browser's data prefetch: the game asks the page's on-demand data worker (Web/sw_ondemand.js, 'mwh-prefetch') to fetch an
// item's bytes (its packages in the containers, by the groups of the published list, or whole loose files) before the engine
// loads it. In the browser every read of game data is a download; a groom's strand, card and mesh data are read while its
// component takes the groom, on threads that wait for the read (the frame stops: 10-31 s at 50 Mbit/s), and the engine reads an
// item piece after piece (about half of a 50 Mbit/s link). Fetched ahead, side by side and most urgent first, every such read is
// answered from the browser; the game knows the bytes (the sign shows them), a failure of the item's own downloads, and a
// let-go item's downloads are stopped. Natively, or in a page the on-demand worker does not control, nothing is prefetched and
// the engine reads as it always does.
#pragma once

#include "CoreMinimal.h"

namespace MwhWebPrefetch
{
	enum class EState : int32
	{
		/** Sent, no answer yet */
		Sent = 0,
		Running = 1,
		Done = 2,
		Failed = 3,
		/** Nothing to fetch (the list names none of it): the engine reads it */
		Nothing = 4,
	};

	struct FStatus
	{
		EState State = EState::Nothing;
		int64 Loaded = 0;
		int64 Total = 0;
		/** Downloads of the job's files the page heard failed (any reader's) since the job started */
		int32 Failures = 0;
		/** Seconds since the last word from the worker */
		double Quiet = 0.0;
	};

	/** What to fetch: the list's groups (package names) by folder ("<folder>": it and below; "=<folder>": its own packages) or
	 *  by path components in order, without the groups whose names have an Except text (or only those with an Only text); and
	 *  loose files by path prefix in the stage ("Engine/Plugins/..."). */
	struct FSpec
	{
		TArray<FString> Folders;
		TArray<TArray<FString>> Components;
		TArray<FString> Except;
		TArray<FString> Only;
		TArray<FString> Files;
		FString Label;
		/** Lower first */
		int32 Priority = 0;
	};

	/** Once, at start: listens to the worker and asks whether it prefetches */
	void Init();
	/** Whether the page's data worker prefetches (the browser, the on-demand worker in control) */
	bool IsAvailable();
	/** Starts a job; 0 when nothing can be prefetched (natively, the stock worker): load as before */
	int32 Start(const FSpec& Spec);
	FStatus Get(int32 Id);
	/** The item was let go: the worker stops its downloads; the id is no longer valid */
	void Cancel(int32 Id);
	/** Done with the job (its package load is in): the id is no longer valid */
	void Release(int32 Id);
	/** The connection is gone, by the worker's word (sw_ondemand.js, "The line"): nothing that is asked for fails for it, all of it waits and goes on by
	 *  itself once the connection is back. False again when the worker does not repeat its word (natively: mwh.Test.LineDown) */
	bool IsLineDown();
	/** Reads the engine still waits for over a connection that is gone, of files whose path in the stage has this text, end now as failed: what asked for
	 *  them is not wanted any more, and the thread that waits is needed. Nothing happens while the connection is there */
	void LetGoReads(const FString& PathPart);
	/** A content path's folder ("/Game/A/B/C.C" -> "/Game/A/B") */
	FString FolderOf(const FSoftObjectPath& Path);
	/** A content path's package name ("/Game/A/B/C.C" -> "/Game/A/B/C") */
	FString PackageOf(const FSoftObjectPath& Path);
	/** "12 of 62 MB" (empty when the total is not known) */
	FString BytesText(int64 Loaded, int64 Total);
}
