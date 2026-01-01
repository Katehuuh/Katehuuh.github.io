#pragma once

#include "CoreMinimal.h"

/**
 * S0 (Docs/S0_RELEASE.md): what the game needs from the page and the build configuration it runs in.
 *
 * - Run lines. The test tools read UE_RUN marker lines (and the page harness's HARNESS SHOT) from the console. A Shipping build
 *   has no log (UE_LOG compiles out; the installed engine cannot turn bUseLoggingInShipping on: Engine/Platforms/Wasm/Docs/
 *   README.md, "Installed engine"), so the few lines a release check needs go through Line(): UE_LOG where there is a log, the
 *   browser console (stdout) or the debugger output in Shipping.
 * - The URL script. Shipping passes only a safe list of ?args= to the engine (no -ExecCmds) and has no window.ueExec, so a test
 *   run of a Shipping page names its script steps in the page's address instead: ?mwhrun=<mwh verb args>,<mwh verb args>,...
 *   (the same verbs as the console's mwh.* commands, queued at start; MwhSculptPlayerController). Read in every configuration. All verbs
 *   only on a page of this machine (localhost, 127.0.0.1); on a site a link can only show something (ReadAnswer's LinkVerbs).
 * - The page's renderer pick (wasm-compat.js ueCompat.pick(): its tier and why), for the game's notice when the page could not
 *   start the desktop tier.
 * - The start-up mark: the game tells the page's data worker that its first view is complete, which ends the worker's start-up
 *   record (Web/sw_ondemand.js 'mwh-startup-mark', Web/DELIVERY.md 3).
 * Natively and on a page without these, each is a no-op or empty.
 */
struct FMwhFile;

namespace MwhPage
{
	/** A marker line in every build configuration (no category prefix in Shipping) */
	void Line(const FString& Text);

	/** A user timing mark on this thread (performance.mark: it shows in a browser performance trace beside the browser's own events,
	 *  the input latency measure's stages); natively nothing */
	void TraceMark(const ANSICHAR* Name);

	/** The page's clock, the same on every thread and in the page's own scripts: performance.timeOrigin + performance.now() (ms since
	 *  the epoch). Natively the platform's seconds in ms (comparable only with itself) */
	double EpochMs();

	/** Starts reading the page (the URL script, the renderer pick); call once, early. The answers come a few frames later. It also starts
	 *  the frame pacing (the browser's input latency: the game's frame rate held just under the display's, mwh.Web.FrameRateCap of the
	 *  refresh rate the page measures, so no backlog of frames builds up between the input and the screen; natively nothing) */
	void Init();

	/** The frame pacing's cap as it is now (fps, the display's rate, the share), and the frames counted since the last call: how many of the game's frames
	 *  started in the same animation frame as the one before and how many after a skipped one, for a test line */
	FString FramePacingLine();

	/** The display's refresh rate as the page measures it (Hz; 0 until known, and natively), and how many display frames a second showed the picture
	 *  before again because no new one was there (the judder the Show Stats readout reports; 0 natively) */
	float DisplayHz();
	float HeldPicturesPerSecond();

	/** The draws the web RHI has left out so far because their pipeline was still compiling (its running count; 0 natively). A picture drawn once, into a
	 *  render target, can be one of them: draw it again until this count stands still */
	int32 DrawsLeftOut();

	/**
	 * The web RHI's bound on how many frames the GPU may lag behind the CPU (-WebGPUGpuPacingSlack, the engine's 4 on the web): with 4,
	 * six frames can wait in the browser's GPU queue, and an orbit that starts then shows its first picture 100 to 170 ms after the pointer
	 * (round 5, item 1). The game asks for its own value on the command line, unless the page's address or the staged command line named one.
	 * Called by the game module's startup, before the first frame; natively nothing.
	 */
	void ConfigureWebRhi();

	/** The URL script's lines, once read (each "verb args"; empty: none or not read yet). Taken once */
	bool TakeUrlScript(TArray<FString>& OutLines);

	/** A character link's code: first the one the page was opened with (the address's #c=..., MwhShareLink), later each one pasted into the open
	 *  page's address bar. Each is taken once; false when there is none (OutProblem: "long" or "bad" for a #c= that is longer than a link can be
	 *  here, or has characters a code never has) */
	bool TakeShareCode(FString& OutCode, FString& OutProblem);
	/** The page's answer is in (its URL script, its link, its renderer: natively always) */
	bool IsAnswered();
	/** The page was opened with a character link that is not taken yet (TakeShareCode) */
	bool HasShareCode();
	/** Whether a reload finds what this visit has downloaded: 1 it is kept, 0 not (the page's default: nothing is stored), -1 not known */
	int32 KeepsDownloads();
	/** The page's address without its fragment or a visit's own query, its renderer pick (?tier=) kept: what a character link starts with
	 *  (empty natively) */
	FString PageAddress();
	/** Puts text on the clipboard (the browser's, from a click of the visitor's just before; PollCopy tells how it went); natively only a test line */
	void CopyText(const FString& Text);
	enum class ECopyState : uint8 { Idle, Copying, Copied, Refused };
	/** Copying (the browser has not answered yet), Copied or Refused (each told once), or Idle */
	ECopyState PollCopy();

	/**
	 * The character on the page: the tab's title carries its name, with a star while it has edits no file holds, and with bAsk the browser asks before
	 * the tab is closed or loaded again. A test run of the page's harness (?harness=1) is not asked, unless its address says ?leave=ask; nor is a
	 * page whose game has stopped, where nothing is left to keep. Natively nothing
	 */
	void ShowCharacter(const FString& Name, bool bUnsaved, bool bAsk);

	/**
	 * The character worked on last, kept on this browser: only by a visit that keeps its data (KeepsDownloads 1: the box on the cover), in a store of the
	 * page's own that Delete on the cover empties too (Web/mwh-storage.js). A native run keeps one only with mwh.Autosave.Native 1 (a test), as
	 * Saved/MwhIO/last_character.mwh.
	 */
	bool KeepsCharacters();
	/** Writes the character's file (.mwh) over the one kept before. Any thread but the game's: it waits for the page to take the bytes */
	bool KeepCharacter(const FString& Name, bool bUnsaved, const TArray<uint8>& File, const FString& Mine);
	/** The one an earlier visit left here: its name, and whether it had edits no file holds. False: none (names stay as they are) */
	/** (Mine: the key of the saved character it is, FMwhSavedCharacter::Key; empty: none) */
	bool KeptCharacter(FString& OutName, bool& bOutUnsaved, FString& OutMine);
	/** Hands its file to the game, as one the visitor picked (PollFiles) */
	void OpenKeptCharacter();

	/**
	 * The characters the visitor saved (My Characters: MwhCharacterLibrary.h), kept as the one above is, under the same conditions (KeepsCharacters), as entries
	 * with a key each: "<key>.json" a character's line, "<file>.mwh" its file, "<file>.face.png" and "<file>.body.png" its pictures. A native run has them
	 * as the files of Saved/MwhIO/library.
	 */
	/** What earlier visits left: for each character its line, its face picture and its body picture (empty: none), one after the other. Handed over once; false: nothing */
	bool TakeKeptLibrary(TArray<TArray<uint8>>& OutParts);
	/** Writes one entry over the one of that key. It waits for the page to take the bytes: a file's from a task, a line's from anywhere */
	bool KeepLibraryEntry(const FString& Key, const TArray<uint8>& Bytes);
	void DropLibraryEntry(const FString& Key);
	/** Whether this browser has refused to keep a character in this visit: Full: it has no room left; Refused: for another reason */
	enum class EStoreState : uint8 { Good, Full, Refused };
	EStoreState StoreState();
	/** Has one entry read; PollLibraryEntry gives its bytes, once, as soon as they are there */
	void AskLibraryEntry(const FString& Key);
	enum class EEntryState : uint8 { Reading, Ready, Missing };
	EEntryState PollLibraryEntry(const FString& Key, TArray<uint8>& OutBytes);

	/** The page's renderer pick: "desktop", "deferred" or "forward" (empty: not known yet, or no page); and its reason */
	FString PickedTier();
	FString PickedWhy();

	/** Tells the data worker that the first picture stands: the start's character, before her models (its start-up record notes what was read for it) */
	void MarkPictureDone();

	/** Tells the page (its cover lifts, where no picture lifted it before) and the data worker that the first view is complete (once per visit) */
	void MarkStartupDone();

	/** Whether this run draws with the desktop renderer (SM5 feature level); false on the web's mobile tiers */
	bool IsFullRenderer();

	/**
	 * The first file of the game the host refused for good (an engine read the data worker gave up on after its retries: HTTP
	 * 4xx or 5xx), as the worker reported it to the page; empty when none, or not on the web. A start that has it will never
	 * finish (the engine's loader thread stops on the failed read), so the game shows its card with Reload.
	 */
	FString StartFileProblem();

	/** The GPU the browser gave the page ("vendor architecture", as WebGPU's adapter info names them; empty until known, and natively) */
	FString AdapterName();

	/** Reloads the page (the data the worker has cached stays); with bFullView the address gets ?tier=desktop, which asks the page for the desktop renderer,
	 *  and the page's record of a lost GPU, which would refuse it, is dropped */
	void Reload(bool bFullView = false);

	/** The start failed and the game shows its card for it: the page's cover, which waits for a first view that will not come, lifts now */
	void LiftCoverForFailure();

	/** The line that says this is an unofficial port: shown on the page's cards and in the app's footer */
	FString Disclaimer();

	/** A whole-number setting the visitor made, kept in the browser (localStorage, read on the page's main thread); Default when
	 *  there is none, the storage is blocked, or natively (the content round's skin detail choice) */
	int32 StoredInt(const FString& Key, int32 Default);
	void StoreInt(const FString& Key, int32 Value);
	/** A size the publish wrote in the page (Tools/web_publish.py --link-size: the bytes a download of those files carries), in whole MB (a million
	 *  bytes, as the browser counts them); 0 where the page has none, and natively */
	int32 LinkMegabytes(const FString& Setting);

	// Files in and out (import and export, Docs/IMPORT_EXPORT.md). The page takes the files a visitor picks (a file picker, or a folder
	// picker) or drops anywhere on it, and gives a download to the visitor; natively there is no page, and a script names paths instead.

	/** Whether this run is a web page that can take files and give downloads */
	bool CanTransferFiles();

	/** Opens the browser's file picker (bFolder: its folder picker). It answers only to a click of the visitor's just before (the browser's
	 *  rule); the chosen files come through PollFiles */
	void PickFiles(bool bFolder);
	/** Opens the browser's file picker for one picture (a skin map of the visitor's own); it comes through PollFiles as well */
	void PickMapFile();

	/** Where the files the page offered have got to: nothing offered, being read into memory (OutProgress says how far), all there (OutFiles
	 *  holds them, taken once), or a read that failed (OutProgress says why). OutSkipped lists what the page left out, by extension and count
	 *  ("uasset x 12, png x 3"): files that cannot be a MetaHuman, and files too big to read */
	enum class EFilesState : uint8 { Idle, Reading, Ready, Failed };
	EFilesState PollFiles(TArray<FMwhFile>& OutFiles, FString& OutSkipped, FString& OutProgress);

	/** A drag of files is over the page now (the game shows its "drop to import" line) */
	bool IsFileDragOver();

	/** Offers bytes to the visitor as a download (the browser's save: Chrome may ask the first time); false natively or when it fails */
	bool Download(const FString& FileName, const FString& MimeType, const uint8* Data, int64 Num);

	// The colour picker's eyedropper (SColorPicker's SEyeDropperButton): the browser's EyeDropper takes a colour from anywhere on the screen
	/** Whether this page can pick a colour from the screen (a Chrome or Edge on a desktop, in a secure page) */
	bool CanPickScreenColor();
	/** Starts the browser's eyedropper (it answers only to a click of the visitor's just before); the request's number, with which PollScreenColor
	 *  tells whoever asked how it ended (0: no eyedropper here) */
	int32 PickScreenColor();
	enum class EScreenColorState : uint8 { Idle, Picking, Picked, Cancelled };
	/** Picking (the browser's magnifier is up), Picked (OutColor holds the colour, sRGB, taken once), Cancelled (Esc, or no eyedropper), or Idle (also
	 *  for a request that a later one replaced) */
	EScreenColorState PollScreenColor(int32 Request, FColor& OutColor);
}
