#include "MwhPageFolder.h"

#include "MwhPage.h"

#include <atomic>
#if PLATFORM_WASM
#include <emscripten/em_asm.h>
#endif

namespace MwhPage
{
#if PLATFORM_WASM
	namespace
	{
		/** Shared with the page: word 0 the folder (0 none, 1 asked for, 2 there, 3 not given), 1 the files being written, 2 those that failed, 3 the number of the
		 *  request it is about (an answer to an earlier one leaves the words alone) */
		alignas(16) int32 GSaveFolder[4];

		std::atomic<int32>& FolderWord(int32 Index)
		{
			return *reinterpret_cast<std::atomic<int32>*>(GSaveFolder + Index);
		}
	}
#endif

	bool CanSaveToFolder()
	{
#if PLATFORM_WASM
		// (asked of the page once: a blocking call to its main thread, and the panel asks every frame)
		static const bool bAvailable = MAIN_THREAD_EM_ASM_INT({ return typeof window.showDirectoryPicker === "function" ? 1 : 0; }) != 0;
		return bAvailable;
#else
		return false;
#endif
	}

	void PickSaveFolder()
	{
#if PLATFORM_WASM
		static int32 LastRequest = 0;
		const int32 Request = ++LastRequest;
		FolderWord(3).store(Request);
		FolderWord(1).store(0);
		FolderWord(2).store(0);
		FolderWord(0).store(1);
		MAIN_THREAD_ASYNC_EM_ASM({
			(function(Addr, Request) {
				var Mine = function() { return Atomics.load(HEAP32, Addr / 4 + 3) === Request; };
				window.mwhSaveFolder = null;
				var Asked = null;
				try { Asked = window.showDirectoryPicker({ id: "mwh-export", mode: "readwrite" }); } catch (e) { Asked = Promise.reject(e); }
				Asked.then(function(Folder) {
					if (!Mine()) { return; }
					window.mwhSaveFolder = Folder;
					Atomics.store(HEAP32, Addr / 4, 2);
				}).catch(function(e) {
					if (e && e.name !== "AbortError") { console.warn("mwh: no folder to write to", e); }
					if (Mine()) { Atomics.store(HEAP32, Addr / 4, 3); }
				});
			})($0, $1);
		}, double(UPTRINT(GSaveFolder)), Request);
#endif
	}

	EFolderState PollSaveFolder()
	{
#if PLATFORM_WASM
		const int32 State = FolderWord(0).load();
		return State == 1 ? EFolderState::Asking : State == 2 ? EFolderState::Ready : State == 3 ? EFolderState::Cancelled : EFolderState::None;
#else
		return EFolderState::None;
#endif
	}

	void SaveToFolder(const FString& Path, const uint8* Data, int64 Num)
	{
#if PLATFORM_WASM
		FolderWord(1).fetch_add(1);
		const FTCHARToUTF8 Utf8Path(*Path);
		// (waits for the page's main thread: the bytes are its own copy when this returns)
		MAIN_THREAD_EM_ASM({
			(function(Addr, Path, At, Size, Request) {
				var Done = function(bOk) {
					if (Atomics.load(HEAP32, Addr / 4 + 3) !== Request) { return; }
					if (!bOk) { Atomics.add(HEAP32, Addr / 4 + 2, 1); }
					Atomics.sub(HEAP32, Addr / 4 + 1, 1);
				};
				try {
					var Bytes = HEAPU8.slice(At, At + Size);
					var Parts = Path.split("/");
					var Name = Parts.pop();
					var Step = window.mwhSaveFolder ? Promise.resolve(window.mwhSaveFolder) : Promise.reject(new Error("no folder"));
					Parts.forEach(function(Part) {
						Step = Step.then(function(Folder) { return Folder.getDirectoryHandle(Part, { create: true }); });
					});
					Step.then(function(Folder) { return Folder.getFileHandle(Name, { create: true }); })
						.then(function(File) { return File.createWritable(); })
						.then(function(Out) { return Out.write(Bytes).then(function() { return Out.close(); }); })
						.then(function() { Done(true); }, function(e) { console.error("mwh: a file could not be written", Path, e); Done(false); });
				} catch (e) {
					console.error("mwh: a file could not be written", e);
					Done(false);
				}
			})($0, UTF8ToString($1), $2, $3, $4);
		}, double(UPTRINT(GSaveFolder)), Utf8Path.Get(), double(UPTRINT(Data)), double(Num), FolderWord(3).load());
		Line(FString::Printf(TEXT("UE_RUN MWH_SAVE_FILE %s bytes=%lld"), *Path, Num));
#endif
	}

	int32 FilesBeingSaved(int32& OutFailed)
	{
#if PLATFORM_WASM
		const int32 Open = FolderWord(1).load();
		OutFailed = FolderWord(2).load();
		return Open;
#else
		OutFailed = 0;
		return 0;
#endif
	}

	void ReleaseSaveFolder()
	{
#if PLATFORM_WASM
		FolderWord(0).store(0);
		MAIN_THREAD_ASYNC_EM_ASM({ window.mwhSaveFolder = null; });
#endif
	}
}
