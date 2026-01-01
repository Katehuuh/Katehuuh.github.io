#include "MwhWebPrefetch.h"

#include "Dom/JsonObject.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/PackageName.h"
#include "MwhPage.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include <atomic>
#if PLATFORM_WASM
#include <emscripten/em_asm.h>
#endif

namespace
{
	/** Jobs at a time (a slot is used again once the page has dropped its last id) */
	constexpr int32 NumSlots = 64;

	/** The words the page's main thread writes as the worker answers (Atomics on the shared heap), read on the game thread */
	enum EWord : int32 { WState = 0, WLoadedKiB = 1, WTotalKiB = 2, WFailures = 3, WAnswers = 4, WReleased = 7, NumWords = 8 };

	struct FSlot
	{
		alignas(16) std::atomic<int32> Words[NumWords];
		int32 Id = 0;
		bool bUsed = false;
		/** The spec's JSON, kept until the page has read it (the start is queued to the page's main thread) */
		TArray<ANSICHAR> SpecUtf8;
		int32 SeenAnswers = -1;
		double LastAnswerAt = 0.0;
	};

	FSlot GSlots[NumSlots];
	/** The worker's answer to the hello: 1 it prefetches, -1 it does not, 0 no answer (the stock worker never answers) */
	std::atomic<int32> GAvailable{0};
	int32 GGeneration = 0;
	int32 GCursor = 0;
	bool GInitDone = false;

	TAutoConsoleVariable<int32> CVarTestLineDown(TEXT("mwh.Test.LineDown"), 0, TEXT("Checks: 1: the connection counts as gone, as the page's data worker would say it"));
	/** The worker's word on the connection: 0 it is there, else gone, another number each time it says so (with every try, 15 s apart at most) */
	std::atomic<int32> GConnectionWord{0};
	int32 GConnectionSeen = 0;
	double GConnectionSeenAt = 0.0;
	bool GConnectionGone = false;
	constexpr double ConnectionWordSeconds = 30.0;

	FSlot* Find(int32 Id)
	{
		if (Id <= 0)
		{
			return nullptr;
		}
		FSlot& S = GSlots[Id % NumSlots];
		return S.bUsed && S.Id == Id ? &S : nullptr;
	}

	TSharedRef<FJsonValue> Strings(const TArray<FString>& In)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		for (const FString& S : In)
		{
			Out.Add(MakeShared<FJsonValueString>(S));
		}
		return MakeShared<FJsonValueArray>(Out);
	}

	FString SpecJson(const MwhWebPrefetch::FSpec& Spec)
	{
		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		TArray<TSharedPtr<FJsonValue>> Groups;
		for (const FString& Folder : Spec.Folders)
		{
			Groups.Add(MakeShared<FJsonValueString>(Folder));
		}
		for (const TArray<FString>& Parts : Spec.Components)
		{
			Groups.Add(Strings(Parts));
		}
		Root->SetArrayField(TEXT("groups"), Groups);
		Root->SetField(TEXT("except"), Strings(Spec.Except));
		Root->SetField(TEXT("only"), Strings(Spec.Only));
		Root->SetField(TEXT("files"), Strings(Spec.Files));
		Root->SetStringField(TEXT("label"), Spec.Label);
		FString Text;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
		FJsonSerializer::Serialize(Root, Writer);
		return Text;
	}

	/** The page drops the id (and with Stop the worker stops its downloads); the slot is free once the page has done so */
	void Drop(FSlot& S, bool bStop)
	{
		S.bUsed = false;
#if PLATFORM_WASM
		// (addresses travel as doubles and index the heap views by division: right at any address, a Memory64 heap above 4 GB
		// included; Engine/Platforms/Wasm/Docs/GettingStarted.md)
		MAIN_THREAD_ASYNC_EM_ASM({
			(function(Id, Addr, Stop) {
				var G = globalThis.__mwhPrefetch;
				if (G) { G.jobs.delete(Id); }
				var c = navigator.serviceWorker && navigator.serviceWorker.controller;
				if (Stop && c) { c.postMessage({ type: "mwh-prefetch-cancel", id: Id }); }
				Atomics.store(HEAP32, Addr / 4 + 7, 1);
			})($0, $1, $2);
		}, S.Id, double(UPTRINT(&S.Words[0])), bStop ? 1 : 0);
#else
		S.Words[WReleased].store(1);
#endif
	}
}

namespace MwhWebPrefetch
{
	void Init()
	{
		if (GInitDone)
		{
			return;
		}
		GInitDone = true;
		for (FSlot& S : GSlots)
		{
			for (std::atomic<int32>& W : S.Words)
			{
				W.store(0);
			}
			S.Words[WReleased].store(1);
		}
#if PLATFORM_WASM
		// On the page's main thread: one listener for the worker's answers (written into each job's words by its id) and for its
		// failed downloads (counted against each job that reads that file); the hello again whenever a worker takes the page over
		MAIN_THREAD_ASYNC_EM_ASM({
			(function(Avail, Line) {
				if (typeof navigator === "undefined" || !navigator.serviceWorker || globalThis.__mwhPrefetch) { return; }
				var G = { jobs: new Map(), said: 0 };
				globalThis.__mwhPrefetch = G;
				var put = function(Addr, Word, Value) { Atomics.store(HEAP32, Addr / 4 + Word, Value | 0); };
				navigator.serviceWorker.addEventListener("message", function(E) {
					var d = E.data;
					if (!d) { return; }
					if (d.type === "mwh-hello") { Atomics.store(HEAP32, Avail / 4, d.prefetch ? 1 : -1); return; }
					if (d.type === "mwh-prefetch") {
						var j = G.jobs.get(d.id);
						if (!j) { return; }
						if (d.paths) { j.paths = d.paths; }
						put(j.addr, 1, Math.floor((d.loaded || 0) / 1024));
						put(j.addr, 2, Math.floor((d.total || 0) / 1024));
						Atomics.add(HEAP32, j.addr / 4 + 4, 1);
						put(j.addr, 0, d.state === "done" ? 2 : (d.state === "failed" || d.state === "cancelled") ? 3 : d.state === "none" ? 4 : 1);
						return;
					}
					if (d.type === "mwh-line") {
						G.said = (G.said % 1000000) + 1;
						Atomics.store(HEAP32, Line / 4, d.down ? G.said : 0);
						return;
					}
					if (d.type === "mwh-data-failed") {
						G.jobs.forEach(function(j) { if (j.paths && j.paths.indexOf(d.path) >= 0) { Atomics.add(HEAP32, j.addr / 4 + 3, 1); } });
					}
				});
				var hello = function() { var c = navigator.serviceWorker.controller; if (c) { c.postMessage({ type: "mwh-hello" }); } };
				navigator.serviceWorker.addEventListener("controllerchange", hello);
				hello();
			})($0, $1);
		}, double(UPTRINT(&GAvailable)), double(UPTRINT(&GConnectionWord)));
#endif
	}

	bool IsAvailable()
	{
		return GAvailable.load() > 0;
	}

	int32 Start(const FSpec& Spec)
	{
		if (!IsAvailable())
		{
			return 0;
		}
		FSlot* Free = nullptr;
		int32 Index = 0;
		for (int32 K = 0; K < NumSlots && !Free; ++K)
		{
			Index = (GCursor + K) % NumSlots;
			if (!GSlots[Index].bUsed && GSlots[Index].Words[WReleased].load() == 1)
			{
				Free = &GSlots[Index];
			}
		}
		if (!Free)
		{
			return 0;   // (every slot busy: the engine reads this one itself)
		}
		GCursor = (Index + 1) % NumSlots;
		FSlot& S = *Free;
		S.Id = (++GGeneration) * NumSlots + Index;
		S.bUsed = true;
		S.SeenAnswers = -1;
		S.LastAnswerAt = FPlatformTime::Seconds();
		for (std::atomic<int32>& W : S.Words)
		{
			W.store(0);
		}
		const FTCHARToUTF8 Utf8(*SpecJson(Spec));
		S.SpecUtf8.SetNumUninitialized(Utf8.Length() + 1);
		FMemory::Memcpy(S.SpecUtf8.GetData(), Utf8.Get(), Utf8.Length());
		S.SpecUtf8[Utf8.Length()] = 0;
#if PLATFORM_WASM
		MAIN_THREAD_ASYNC_EM_ASM({
			(function(Id, Addr, Spec, Prio) {
				var G = globalThis.__mwhPrefetch;
				var c = navigator.serviceWorker && navigator.serviceWorker.controller;
				var s = null;
				try { s = JSON.parse(UTF8ToString(Spec)); } catch (e) { s = null; }
				if (!G || !c || !s) { Atomics.store(HEAP32, Addr / 4, 4); return; }
				G.jobs.set(Id, { addr: Addr, paths: null });
				c.postMessage({ type: "mwh-prefetch", id: Id, spec: s, priority: Prio, label: s.label || "" });
			})($0, $1, $2, $3);
		}, S.Id, double(UPTRINT(&S.Words[0])), S.SpecUtf8.GetData(), Spec.Priority);
#else
		S.Words[WState].store(int32(EState::Nothing));
#endif
		return S.Id;
	}

	FStatus Get(int32 Id)
	{
		FStatus Out;
		FSlot* S = Find(Id);
		if (!S)
		{
			return Out;
		}
		const double Now = FPlatformTime::Seconds();
		const int32 Answers = S->Words[WAnswers].load();
		// (a job that waits for the connection is not a silent one: the worker goes on with it)
		if (Answers != S->SeenAnswers || IsLineDown())
		{
			S->SeenAnswers = Answers;
			S->LastAnswerAt = Now;
		}
		Out.State = EState(S->Words[WState].load());
		Out.Loaded = int64(S->Words[WLoadedKiB].load()) * 1024;
		Out.Total = int64(S->Words[WTotalKiB].load()) * 1024;
		Out.Failures = S->Words[WFailures].load();
		Out.Quiet = Now - S->LastAnswerAt;
		return Out;
	}

	void Cancel(int32 Id)
	{
		if (FSlot* S = Find(Id))
		{
			Drop(*S, true);
		}
	}

	void Release(int32 Id)
	{
		if (FSlot* S = Find(Id))
		{
			Drop(*S, false);
		}
	}

	bool IsLineDown()
	{
		const int32 Word = GConnectionWord.load();
		const double Now = FPlatformTime::Seconds();
		if (Word != GConnectionSeen)
		{
			GConnectionSeen = Word;
			GConnectionSeenAt = Now;
		}
		const bool bGone = (Word != 0 && Now - GConnectionSeenAt < ConnectionWordSeconds) || CVarTestLineDown.GetValueOnGameThread() != 0;
		if (bGone != GConnectionGone)
		{
			GConnectionGone = bGone;
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_CONNECTION %s"), bGone ? TEXT("gone") : TEXT("back")));
		}
		return bGone;
	}

	void LetGoReads(const FString& PathPart)
	{
#if PLATFORM_WASM
		// (the page reads the text a moment later: the last few are kept)
		constexpr int32 NumKept = 4;
		static TArray<ANSICHAR> Kept[NumKept];
		static int32 Next = 0;
		TArray<ANSICHAR>& Text = Kept[Next];
		Next = (Next + 1) % NumKept;
		const FTCHARToUTF8 Utf8(*PathPart);
		Text.SetNumUninitialized(Utf8.Length() + 1);
		FMemory::Memcpy(Text.GetData(), Utf8.Get(), Utf8.Length());
		Text[Utf8.Length()] = 0;
		MAIN_THREAD_ASYNC_EM_ASM({
			(function(Path) {
				var c = navigator.serviceWorker && navigator.serviceWorker.controller;
				if (c) { c.postMessage({ type: "mwh-let-go-reads", path: UTF8ToString(Path) }); }
			})($0);
		}, Text.GetData());
#endif
	}

	FString FolderOf(const FSoftObjectPath& Path)
	{
		return FPackageName::GetLongPackagePath(Path.GetLongPackageName());
	}

	FString PackageOf(const FSoftObjectPath& Path)
	{
		return Path.GetLongPackageName();
	}

	FString BytesText(int64 Loaded, int64 Total)
	{
		if (Total <= 0)
		{
			return FString();
		}
		const double Mb = 1024.0 * 1024.0;
		const double T = double(Total) / Mb;
		return T < 10.0 ? FString::Printf(TEXT("%.1f of %.1f MB"), double(Loaded) / Mb, T)
			: FString::Printf(TEXT("%.0f of %.0f MB"), double(Loaded) / Mb, T);
	}
}
