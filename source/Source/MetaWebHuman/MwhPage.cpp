#include "MwhPage.h"

#include "Dom/JsonObject.h"
#include "DynamicRHI.h"
#include "DynamicResolutionProxy.h"
#include "DynamicResolutionState.h"
#include "Engine/Engine.h"
#include "LegacyScreenPercentageDriver.h"
#include "SceneView.h"
#include "MwhImport.h"
#include "MwhWebPrefetch.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegates.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "RHIFeatureLevel.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include <atomic>
#include <cstdio>
#if PLATFORM_WASM
#include <emscripten/em_asm.h>
#include "WebGPUPipelinePrewarm.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogMwhPage, Log, All);

namespace
{
	/** Word Index of a block the page and the game share (4 bytes each, read and written with Atomics on the page's side) */
	std::atomic<int32>& SharedWord(void* Block, int32 Index)
	{
		return static_cast<std::atomic<int32>*>(Block)[Index];
	}

	/** The UTF-8 JSON the page writes into a shared block of Bytes bytes (from byte 16, its length in word 1); null when it does not parse */
	TSharedPtr<FJsonObject> ReadSharedJson(uint8* Block, int32 Bytes)
	{
		const int32 Length = FMath::Clamp(SharedWord(Block, 1).load(), 0, Bytes - 17);
		const FString Json = FString(FUTF8ToTCHAR(reinterpret_cast<const ANSICHAR*>(Block + 16), Length));
		TSharedPtr<FJsonObject> Root;
		return FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Root) && Root.IsValid() ? Root : nullptr;
	}

	/** The page's answer: word 0 its state (0 asked, 1 written), word 1 its length; the UTF-8 JSON from byte 16 on */
	constexpr int32 AnswerBytes = 16 * 1024;
	alignas(16) uint8 GAnswer[AnswerBytes];
	bool GAsked = false;
	bool GRead = false;
	TArray<FString> GUrlScript;
	bool GUrlScriptTaken = false;
	FString GTier;
	FString GWhy;
	FString GShareCode;
	FString GShareProblem;
	bool GShareTaken = false;
	FString GAddress;
	/** Whether this visit keeps what it downloads (Web/mwh-storage.js): 1 yes, 0 no, -1 not known (no such question on the page) */
	int32 GKeepsDownloads = -1;
	/** The character an earlier visit kept on this browser: its name (empty: none), and whether it was unsaved */
	FString GKeptName;
	FString GKeptMine;
	bool GKeptUnsaved = false;
	TAutoConsoleVariable<int32> CVarAutosaveNative(TEXT("mwh.Autosave.Native"), 0,
		TEXT("1: a native run keeps the edited character too, as Saved/MwhIO/last_character.mwh (a test of the browser's autosave). 2: and every write fails, as on a "
			"browser without room. 0 (the default): it does not"),
		ECVF_Default);
	bool GMarked = false;
	// The base container holds what every character shares: the skins', eyes' and teeth's textures, the engine's own content. No item's prefetch
	// knows of it, and the engine reads a texture's bytes from it on the game thread as a package load ends, so on a real connection the first preset
	// or hair stopped the whole page for the time of a 1 MiB block (1.2 to 4.2 s at 50 to 10 Mbit/s)
	TAutoConsoleVariable<int32> CVarSharedAhead(TEXT("mwh.Web.SharedAhead"), 1,
		TEXT("The browser: 1 fetches what the start left of the base container (14 MB) as the first view is up, before any item's own download, so that no load "
			"waits for it on the game thread. 0: read when a load needs it"),
		ECVF_Default);

	/** A character link that comes while the page is open (its address changed, the page did not load again): word 0 counts them, the JSON as in the
	 *  answer above ({"share": "...", "shareProblem": ""}) */
	alignas(16) uint8 GLink[AnswerBytes];
	int32 GLinkSeen = 0;

	/** The page's second, live answer: word 0 counts its updates, word 1 its length; the UTF-8 JSON from byte 16 on
	 *  ({"adapter": "...", "problem": {"path": "...", "status": 503}, "store": "full"}); the page rewrites it as the GPU, a refused file or a character
	 *  that this browser did not keep becomes known */
	constexpr int32 InfoBytes = 4 * 1024;
	alignas(16) uint8 GInfo[InfoBytes];
	int32 GInfoSeen = 0;
	FString GAdapter;
	FString GProblem;
	/** A MwhPage::EStoreState (natively a write's task sets it) */
	std::atomic<int32> GStoreState { 0 };

	/** Reads the live answer again when the page has written it since */
	void ReadInfo()
	{
		const int32 Updates = SharedWord(GInfo, 0).load();
		if (Updates == GInfoSeen)
		{
			return;
		}
		GInfoSeen = Updates;
		const TSharedPtr<FJsonObject> Root = ReadSharedJson(GInfo, InfoBytes);
		if (!Root)
		{
			return;
		}
		GAdapter = Root->GetStringField(TEXT("adapter"));
		const TSharedPtr<FJsonObject>* Problem = nullptr;
		if (Root->TryGetObjectField(TEXT("problem"), Problem) && Problem && Problem->IsValid())
		{
			const int32 Status = int32((*Problem)->GetNumberField(TEXT("status")));
			// (the file's name, not its whole path: the card is for a visitor)
			GProblem = FPaths::GetCleanFilename((*Problem)->GetStringField(TEXT("path")));
			GProblem += Status >= 400 ? FString::Printf(TEXT(" (HTTP %d)"), Status) : FString(TEXT(" (no answer)"));
		}
		FString Store;
		if (Root->TryGetStringField(TEXT("store"), Store) && !Store.IsEmpty())
		{
			GStoreState = int32(Store == TEXT("full") ? MwhPage::EStoreState::Full : MwhPage::EStoreState::Refused);
		}
	}

#if !PLATFORM_WASM
	/** The native store's side of it: a write that failed, or one that is to fail (mwh.Autosave.Native 2) */
	bool NoteWritten(bool bWritten)
	{
		const bool bAsFull = CVarAutosaveNative.GetValueOnAnyThread() == 2;
		if (bAsFull || !bWritten)
		{
			GStoreState = int32(bAsFull ? MwhPage::EStoreState::Full : MwhPage::EStoreState::Refused);
		}
		return bWritten && !bAsFull;
	}
#endif

	// Input latency (UX round 3, Docs/UX_ROUND.md B3). Run as fast as the browser shows frames, the game keeps a backlog of frames
	// between its input and the screen: an orbit showed 125 ms after the pointer at 60 frames a second, 52 ms with the frame rate held
	// just under the display's (t.MaxFPS 58 on a 60 Hz display), the page's own DOM change 47 ms in the same page. So the game's frame
	// rate is held at a share of the display's (mwh.Web.FrameRateCap of the display frame's rate, which the page measures from its
	// animation frames): a frame now and then is shown twice, and an input reaches the screen within about one frame of a plain page's.
	// Round 5 (item 1): the share is what lets a backlog drain, not what keeps it from coming. Frames queue behind the display's (the page
	// presents one per animation frame, the browser's GPU queue holds several; a hiccup of the page's main thread puts a few of them there),
	// and a backlog goes at the rate the display is faster than the game: 1.8 frames a second at 97 %, so an orbit started in the next
	// seconds showed 100 to 180 ms late (19 starts in 100). At 93 % it goes at 4 a second, and the web RHI's bound on the GPU's lag is 2
	// frames, not its 4 (ConfigureWebRhi): 1 start in 100 over 100 ms, in two runs of 100 (Docs/UX_ROUND.md, R5-1).
	TAutoConsoleVariable<float> CVarFrameRateCap(TEXT("mwh.Web.FrameRateCap"), 0.93f,
		TEXT("The browser: the game's frame rate is held at this share of the display's refresh rate (measured by the page) while the backlog of frames "
			"between the input and the screen drains after a hitch (mwh.Web.FrameRateDrain), so that it drains quickly (t.MaxFPS, set by code: a console's "
			"t.MaxFPS wins). 0: not held"),
		ECVF_Default);
	// Cycle 2 (Docs/CYCLE2.md, Performance): a cap held at 93 % all the time beats against the display: one frame in 14 is shown twice, 4 a second on a 60 Hz
	// display, a judder that a moving body shows (the Run) and a still face does not. Between hitches the game now runs at the display's rate: every
	// animation frame one new picture, 59.8 a second and 0.2 repeated, against 55.8 and 4.1. A hitch (a frame that took 1.6 display frames or more)
	// is what puts frames in the browser's queue; the cap of the share above runs for as long as that backlog takes to drain (4 frames a second)
	TAutoConsoleVariable<float> CVarFrameRateSteady(TEXT("mwh.Web.FrameRateSteady"), 1.0f,
		TEXT("The browser: the share of the display's refresh rate the game's frame rate is held at between hitches (1: one frame for each display frame, "
			"evenly; the cap above while a hitch's backlog drains). 0: as mwh.Web.FrameRateCap, always"),
		ECVF_Default);
	// Cycle 2 (Docs/CYCLE2.md, GPU memory): the hair's visibility buffers (Hair.CompactNodeData, Hair.VisibilityNodeVis, ... and the typed twins the
	// WebGPU RHI makes of them) are sized from the hair's screen rectangle (r.HairStrands.RectLightingOptim 1: the macro groups' projected
	// bounds). Every zoom or orbit step changes the rectangle, the render graph's buffer pool finds no buffer of that exact size, makes a new one
	// of up to 460 MB and keeps each for 30 frames: 25 to 30 GB of dedicated memory in a minute of orbiting at 4K. With the rectangle off the
	// buffers are sized from the view and the pool reuses the same ones (about 1 GB at 4K, 0.25 GB at 1080p)
	TAutoConsoleVariable<int32> CVarStableHairBuffers(TEXT("mwh.Web.StableHairBuffers"), 1,
		TEXT("The browser: 1 sizes the hair strands' visibility buffers from the view instead of the hair's screen rectangle "
			"(r.HairStrands.RectLightingOptim 0), so a zoom or an orbit does not allocate a new large buffer every frame. 0: the engine's default"),
		ECVF_Default);
	int32 GAppliedStableHair = -1;

	void ApplyHairBufferBudget()
	{
		const int32 Want = CVarStableHairBuffers.GetValueOnGameThread() != 0 ? 1 : 0;
		if (Want == GAppliedStableHair)
		{
			return;
		}
		IConsoleVariable* RectOptim =IConsoleManager::Get().FindConsoleVariable(TEXT("r.HairStrands.RectLightingOptim"));
		if (!RectOptim)
		{
			return;
		}
		GAppliedStableHair = Want;
		RectOptim->Set(Want ? 0 : 1, ECVF_SetByCode);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_GPU_BUDGET stable_hair_buffers=%d"), Want));
	}

	// Cycle 3 (Docs/CYCLE3.md, GPU memory): sized from the view, those buffers still follow the dynamic resolution. The engine's heuristic moves
	// the view's size in continuous steps (at most every 8 frames, by 2 % or more), so every step is a size the render graph's pool has not seen:
	// a new set of hair buffers (up to 2 GB at 4K with the RHI's twins) while the pool keeps the old ones 30 frames, a 12.4 GB peak at 4K when a
	// groom switch made the resolution move. The engine's own quantisation of the fraction (FHeuristicSettings::FractionQuantization) has no
	// console variable for the primary resolution in 5.9 and its rounding is not applied (DynamicRenderScaling.cpp). This state is the engine's
	// default one (same heuristic, same GPU timing, same events) whose primary fraction is rounded down to whole steps of the upper bound, so a
	// resolution that hovers moves between two sizes the pool keeps, and the top of the range (the view at 100 %) is never rounded
	TAutoConsoleVariable<float> CVarResolutionStep(TEXT("mwh.Web.ResolutionStep"), 5.f,
		TEXT("The browser: the dynamic resolution moves in steps of this many percent of its upper bound (rounded down; the upper bound itself "
			"is kept), so the renderer's view-sized buffers come in a few sizes its pools reuse. 0: the engine's own dynamic resolution state"),
		ECVF_Default);
	// Cycle 8: with the steps alone the view flipped between two of them for as long as a character cost about the budget (long hair at 4K: 100 % and 95 %,
	// 1.5 GB of hair buffers made anew each time). The engine books a frame under its own fraction, not under the step it was drawn at, so the
	// lower step looks cheap, the fraction climbs, the higher step is over the budget, and round it goes. So the step shown is kept: down at
	// once, up only when the measured GPU time says that the higher step fits, or as a try after this hold. A cost that swings (the walk, a turn of
	// the camera) says so at each of its lows: a step that fell back therefore comes again only with room for the swing, or once it has fitted all through this hold
	TAutoConsoleVariable<float> CVarResolutionHold(TEXT("mwh.Web.ResolutionHold"), 8.f,
		TEXT("The browser: seconds the engine's dynamic resolution must ask for a higher step (mwh.Web.ResolutionStep) without a break before it is tried "
			"where the GPU's time does not say that it fits; a step that falls back within 20 s makes the next wait four times as long, up to 240 s. "
			"A step that fits comes after 0.6 s; one that fell back, with 44 % of room, or after it has fitted for these seconds without a break. "
			"0: every step is taken at once, up and down"),
		ECVF_Default);

	// IDynamicResolutionState's methods are protected (UEngine, a friend, is their only caller), so the wrapper below reaches the engine's
	// default state through pointers to those members, which a class derived from the interface may form (never instantiated)
	struct FDynamicResolutionStateAccess : IDynamicResolutionState
	{
		using IState = IDynamicResolutionState;
		static void CallResetHistory(IState& S) { (S.*&FDynamicResolutionStateAccess::ResetHistory)(); }
		static bool CallIsSupported(const IState& S) { return (S.*&FDynamicResolutionStateAccess::IsSupported)(); }
		static void CallSetupMainViewFamily(IState& S, FSceneViewFamily& Family) { (S.*&FDynamicResolutionStateAccess::SetupMainViewFamily)(Family); }
		static void CallSetTemporalUpscaler(IState& S, const UE::Renderer::Private::ITemporalUpscaler* Upscaler) { (S.*&FDynamicResolutionStateAccess::SetTemporalUpscaler)(Upscaler); }
		static DynamicRenderScaling::TMap<float> Approximation(const IState& S) { return (S.*&FDynamicResolutionStateAccess::GetResolutionFractionsApproximation)(); }
		static DynamicRenderScaling::TMap<float> UpperBound(const IState& S) { return (S.*&FDynamicResolutionStateAccess::GetResolutionFractionsUpperBound)(); }
		static DynamicRenderScaling::TMap<float> UpperBoundBudget(const IState& S) { return (S.*&FDynamicResolutionStateAccess::GetResolutionFractionsUpperBoundBudgetValue)(); }
		static void CallSetEnabled(IState& S, bool bEnable) { (S.*&FDynamicResolutionStateAccess::SetEnabled)(bEnable); }
		static bool CallIsEnabled(const IState& S) { return (S.*&FDynamicResolutionStateAccess::IsEnabled)(); }
		static void CallProcessEvent(IState& S, EDynamicResolutionStateEvent Event) { (S.*&FDynamicResolutionStateAccess::ProcessEvent)(Event); }
	};

	class FSteppedDynamicResolution final : public IDynamicResolutionState
	{
		using A = FDynamicResolutionStateAccess;

	public:
		explicit FSteppedDynamicResolution(TSharedPtr<IDynamicResolutionState> InInner) : Inner(MoveTemp(InInner)) {}

	protected:
		virtual void ResetHistory() override { A::CallResetHistory(*Inner); Shown = 0.f; }
		virtual bool IsSupported() const override { return A::CallIsSupported(*Inner); }
		virtual void SetupMainViewFamily(FSceneViewFamily& ViewFamily) override
		{
			if (!A::CallIsEnabled(*Inner))
			{
				return;
			}
			const float Upper = A::UpperBound(*Inner)[GDynamicPrimaryResolutionFraction];
			const float Wanted = A::Approximation(*Inner)[GDynamicPrimaryResolutionFraction];
			UpdateShown(Wanted, Upper);
			ViewFamily.SetScreenPercentageInterface(new FLegacyScreenPercentageDriver(ViewFamily, Shown, Upper));
		}
		virtual void SetTemporalUpscaler(const UE::Renderer::Private::ITemporalUpscaler* InTemporalUpscaler) override { A::CallSetTemporalUpscaler(*Inner, InTemporalUpscaler); }
		virtual DynamicRenderScaling::TMap<float> GetResolutionFractionsApproximation() const override
		{
			DynamicRenderScaling::TMap<float> Fractions = A::Approximation(*Inner);
			const float Upper = A::UpperBound(*Inner)[GDynamicPrimaryResolutionFraction];
			Fractions[GDynamicPrimaryResolutionFraction] = Shown > 0.f ? FMath::Min(Shown, Upper) : Step(Fractions[GDynamicPrimaryResolutionFraction], Upper);
			return Fractions;
		}
		virtual DynamicRenderScaling::TMap<float> GetResolutionFractionsUpperBound() const override { return A::UpperBound(*Inner); }
		virtual DynamicRenderScaling::TMap<float> GetResolutionFractionsUpperBoundBudgetValue() const override { return A::UpperBoundBudget(*Inner); }
		virtual void SetEnabled(bool bEnable) override { A::CallSetEnabled(*Inner, bEnable); Shown = 0.f; }
		virtual bool IsEnabled() const override { return A::CallIsEnabled(*Inner); }
		virtual void ProcessEvent(EDynamicResolutionStateEvent Event) override { A::CallProcessEvent(*Inner, Event); }

	private:
		static float Step(float Fraction, float Upper)
		{
			const float StepFraction = Upper * FMath::Max(CVarResolutionStep.GetValueOnGameThread(), 0.f) / 100.f;
			if (StepFraction <= 0.f || Fraction >= Upper - 1e-4f)
			{
				return FMath::Min(Fraction, Upper);
			}
			return FMath::Max(FMath::FloorToFloat(Fraction / StepFraction + 1e-4f) * StepFraction, StepFraction);
		}

		static constexpr float ClearSeconds = 0.6f;       // the wait for a step that fits (the graph's pool lets go of a size after 30 frames)
		static constexpr float TryLastsSeconds = 20.f;    // a higher step that falls back sooner has failed
		static constexpr float TryWaitGrows = 4.f;
		static constexpr float TryMaxSeconds = 240.f;
		static constexpr float SureRoom = 1.2f;           // room for a step that failed: this times its fraction would fit (1.44 times the GPU's time)
		static constexpr float HitchTimes = 1.5f;         // a GPU frame of this many times the target is a load, not the step's own cost

		/** Another step on screen: what was measured belongs to the one before */
		void Show(float NewStep, bool bAsTry, bool bUp)
		{
			Shown = NewStep;
			bTried = bAsTry;
			bCameUp = bUp;
			SinceChange = 0.f;
			AskedFor = 0.f;
			FitsFor = 0.f;
			AverageMs = 0.f;
		}

		/** Once a frame: the step to draw at (mwh.Web.ResolutionHold), from the engine's fraction and its upper bound */
		void UpdateShown(float Wanted, float Upper)
		{
			const float Hold = CVarResolutionHold.GetValueOnGameThread();
			const float Size = Upper * FMath::Max(CVarResolutionStep.GetValueOnGameThread(), 0.f) / 100.f;
			const double Now = FPlatformTime::Seconds();
			const float Delta = float(FMath::Clamp(Now - LastSeconds, 0.0, 0.1));
			LastSeconds = Now;
			if (Hold <= 0.f || Size <= 0.f || Shown <= 0.f || Upper != ShownUpper || Size != ShownSize)
			{
				// (the first frame, another quality profile's bound, another setting: from the engine's fraction)
				Show(Step(Wanted, Upper), false, false);
				ShownUpper = Upper;
				ShownSize = Size;
				Scale = 1.f;
				TryWait = Hold;
				FailedStep = 0.f;
				return;
			}
			const DynamicRenderScaling::FHeuristicSettings& Budget = GDynamicPrimaryResolutionFraction.GetSettings();
			const float Near = Size * 0.02f;
			const float NextStep = Shown + Size;
			const float TargetMs = Budget.BudgetMs * (1.f - Budget.TargetedHeadRoom);
			// what the GPU takes at the step shown (the times that come first after a change are of frames before it)
			SinceChange += Delta;
			const float GpuMs = float(FPlatformTime::ToMilliseconds(RHIGetGPUFrameCycles(0)));
			if (SinceChange > 0.2f && GpuMs > 0.f)
			{
				AverageMs = AverageMs > 0.f ? FMath::Lerp(AverageMs, GpuMs, FMath::Min(Delta / 0.25f, 1.f)) : GpuMs;
			}
			// (the dearest frame of the last half second: tells a load's hitch from a step that does not fit)
			PeakMs = FMath::Max(PeakMs * (1.f - FMath::Min(Delta / 0.5f, 1.f)), GpuMs);
			// While a step is held the engine's fraction runs up to its bound, far from the step shown. It moves by factors (from one frame's
			// cost to the target's), so it is scaled to reach the next step at most: a dearer picture then lowers the step as soon as ever
			const float WantedSafe = FMath::Max(Wanted, UE_KINDA_SMALL_NUMBER);
			Scale = FMath::Min(Scale, NextStep / WantedSafe);
			const float Asked = Wanted * Scale;
			const float Down = FMath::Max(Step(Asked, Upper), Step(FMath::Min(Budget.MinResolutionFraction, Upper), Upper));
			if (Down < Shown - Near)
			{
				if (SinceChange < TryLastsSeconds)
				{
					if (bCameUp && PeakMs <= TargetMs * HitchTimes)
					{
						TryWait = FMath::Min(TryWait * TryWaitGrows, TryMaxSeconds);
						FailedStep = Shown;
					}
				}
				else if (bTried)
				{
					TryWait = Hold;
					FailedStep = Shown;
				}
				Scale = FMath::Max(Scale, FMath::Min(Down / WantedSafe, 1.f));
				Show(Down, false, false);
				return;
			}
			if (Shown >= Upper - Near || Asked < NextStep - Near)
			{
				AskedFor = 0.f;
				FitsFor = 0.f;
				return;
			}
			AskedFor += Delta;
			// the highest step that fits the budget by the time measured at this one, were all of it to grow with the pixels (some of it does not:
			// the bound is on the safe side, and what lies above it is a try)
			const float Room = AverageMs > 0.f && TargetMs > 0.f ? Shown * FMath::Sqrt(TargetMs / AverageMs) : 0.f;
			const float Highest = Step(FMath::Min(Room, Wanted), Upper);
			FitsFor = Highest > Shown + Near ? FitsFor + Delta : 0.f;
			// (a step that fell back: only with room for a swing of the cost, or once it has fitted all through a hold; the steps below it as ever)
			const bool bSure = FailedStep <= 0.f || Room >= FailedStep * SureRoom;
			const float Fits = bSure || FitsFor >= Hold ? Highest : FMath::Min(Highest, Step(FailedStep - Size + Near, Upper));
			const bool bFits = Fits > Shown + Near && AskedFor >= ClearSeconds;
			const float Wait = FailedStep > 0.f && NextStep >= FailedStep - Near ? FMath::Max(TryWait, Hold) : Hold;
			if (!bFits && AskedFor < Wait)
			{
				return;
			}
			const float NewStep = bFits ? Fits : Step(NextStep + Near, Upper);
			const bool bAgain = FailedStep > 0.f && NewStep >= FailedStep - Near;
			if (bFits && bSure && bAgain)
			{
				TryWait = Hold;
				FailedStep = 0.f;
			}
			Scale = FMath::Min(1.f, (NewStep + Size) / WantedSafe);
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_RESOLUTION_UP from=%.1f to=%.1f why=%s next_try_s=%.0f gpu_ms=%.2f"),
				Shown * 100.f, NewStep * 100.f, bFits ? TEXT("fits") : TEXT("try"), FMath::Max(TryWait, Hold), AverageMs));
			Show(NewStep, !bFits || (!bSure && bAgain), true);
		}

		TSharedPtr<IDynamicResolutionState> Inner;
		/** The step on screen (0: none yet), and the bound and the step's size it was made for */
		float Shown = 0.f;
		float ShownUpper = 0.f;
		float ShownSize = 0.f;
		/** The engine's fraction times this is what it asks for at the step shown */
		float Scale = 1.f;
		/** Seconds since the step changed, how long a higher one has been asked for without a break, and how long one has fitted without a break */
		float SinceChange = 0.f;
		float AskedFor = 0.f;
		float FitsFor = 0.f;
		/** The GPU's time for a frame at the step shown (0: not known yet) */
		float AverageMs = 0.f;
		float PeakMs = 0.f;
		/** Whether the step shown is a try, whether it came from a lower one, the wait before the next try, and the step that last fell back (0: none) */
		bool bTried = false;
		bool bCameUp = false;
		float TryWait = 0.f;
		float FailedStep = 0.f;
		double LastSeconds = 0.0;
	};
	int32 GAppliedSteppedResolution = -1;

	void ApplySteppedResolution()
	{
		const int32 Want = CVarResolutionStep.GetValueOnGameThread() > 0.f ? 1 : 0;
		if (Want == GAppliedSteppedResolution || !GEngine)
		{
			return;
		}
		TSharedPtr<IDynamicResolutionState> Default = FDynamicResolutionHeuristicProxy::CreateDefaultState();
		GEngine->ChangeDynamicResolutionStateAtNextFrame(Want ? TSharedPtr<IDynamicResolutionState>(MakeShared<FSteppedDynamicResolution>(Default)) : Default);
		GAppliedSteppedResolution = Want;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_GPU_BUDGET resolution_step=%.1f"), Want ? CVarResolutionStep.GetValueOnGameThread() : 0.f));
	}

	// Cycle 3 fix pass (Docs/CYCLE3.md, Fix pass): the engine's heuristic treats two GPU frames over budget in a row as a panic and sizes the
	// resolution from those two alone (DynamicResolution.cpp, r.DynamicRes.MaxConsecutiveOverBudgetGPUFrameCount 2). On the web the GPU is
	// shared with the page's own WebGPU work (the webcam's networks start, compile and run beside the game), so a pair of slow frames drops
	// the view several steps at once and every step back up is another set of view-sized hair buffers, 1.4 to 3.8 GB at a 4K canvas for a
	// few seconds. The engine's own setting, raised: a panic needs this many slow frames in a row; shorter hitches go into the weighted history
	TAutoConsoleVariable<int32> CVarOverBudgetFrames(TEXT("mwh.Web.OverBudgetFrames"), 8,
		TEXT("The browser: r.DynamicRes.MaxConsecutiveOverBudgetGPUFrameCount (GPU frames over budget in a row before the dynamic resolution "
			"drops at once; the engine's default is 2). 0: left as the engine has it"),
		ECVF_Default);
	int32 GAppliedOverBudgetFrames = -1;

	void ApplyOverBudgetFrames()
	{
		const int32 Want = FMath::Max(CVarOverBudgetFrames.GetValueOnGameThread(), 0);
		if (Want == GAppliedOverBudgetFrames)
		{
			return;
		}
		IConsoleVariable* Count = IConsoleManager::Get().FindConsoleVariable(TEXT("r.DynamicRes.MaxConsecutiveOverBudgetGPUFrameCount"));
		if (!Count)
		{
			return;
		}
		if (Want > 0)
		{
			Count->Set(Want, ECVF_SetByCode);
		}
		GAppliedOverBudgetFrames = Want;
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_GPU_BUDGET over_budget_frames=%d"), Count->GetInt()));
	}

	TAutoConsoleVariable<float> CVarFrameRateDrain(TEXT("mwh.Web.FrameRateDrain"), 0.6f,
		TEXT("The browser: seconds the cap holds after a hitch, and for each display frame the hitch lost, a quarter of a second more (at most 2.5 s in all)"),
		ECVF_Default);
	double GDrainUntil = 0.0;
	double GLastFrameSeconds = 0.0;
	bool GLastDraining = false;
	// Cycle 5 (Docs/CYCLE5.md, Performance): the cap is no help while the game's frames are hitches under it. In the first half minute of a visit
	// (Chrome on Windows, measured in a visible window and in an off-screen one alike) one wake-up in ten of a worker's
	// short sleep (Atomics.wait of 1 ms) comes 12 to 15 ms late, on the next 15.6 ms tick, whatever the CPU and the system's timer resolution
	// do, and the engine's frame limiter and the RHI's waits for the display sleep like that. With the cap on, nearly every frame then takes
	// two ticks (31 ms): 41 frames a second instead of 56, and since a 31 ms frame is a hitch it started the drain again, so the cap held for as
	// long as the sleeps were late. Without the cap the same half minute runs at 56.6 with 5 % of its frames long (and in Chrome's visible window
	// the uncapped game keeps those 5 % for good, where the capped one is clean once the sleeps are on time again: the cap is worth having then).
	// So the share of recent frames that are hitches (GHitchLevel) is followed under the cap, and when it passes the limit the cap is lifted for a
	// while and tried again; a try that hitches at once lifts it again for twice as long (up to 30 s), so that a phase of late sleeps costs a few
	// short tries and a clean regime costs nothing
	double GHitchLevel = 0.0;
	double GCapSuppressedUntil = 0.0;
	double GLiftEndedAt = 0.0;
	double GLiftHold = 0.0;
	bool GLastLifted = false;
	// (the level's decay of 0.03 a frame follows the last 33 frames: ten hitches in a row pass 0.25; a frame of 6 display frames or more is a
	// load or a pause, not part of the level. Where the game is slower than the cap (a GPU-bound one) every frame is a hitch and the cap is
	// lifted most of the time (tried again after each hold), which changes nothing: a cap above what the game reaches holds no frame back.
	// While it is lifted the drain is off too: after a burst of ten hitches (a load) the backlog is not drained for the 4 s the lift lasts,
	// which no run measured)
	constexpr double HitchLevelRate = 0.03;
	constexpr double HitchLevelLongFrames = 6.0;
	constexpr double LiftSeconds = 4.0;             // a lift's first hold
	constexpr double LiftMaxSeconds = 30.0;
	constexpr double LiftRepeatWithin = 20.0;       // a lift that starts this soon after the last one ended (the capped game hitched again at once) holds twice as long
	TAutoConsoleVariable<float> CVarFrameRateHitchLimit(TEXT("mwh.Web.FrameRateHitchLimit"), 0.25f,
		TEXT("The browser: the cap (mwh.Web.FrameRateCap, mwh.Web.FrameRateSteady) is lifted once this share of the last frames under it (a decaying "
			"average over about 33 frames) were hitches (1.6 display frames or more): for 4 s, then it is tried again; a lift that follows the last "
			"within 20 s holds twice as long, up to 30 s. 0: never lifted"),
		ECVF_Default);
	/** When a display frame was shown again (the last seconds): the Show Stats readout's held pictures a second */
	TArray<double> GHeldTimes;
	/** The display frame's period in microseconds as the page measures it (the median of its last 120 animation frames), 0 until known;
	 *  word 1 counts the page's animation frames */
	alignas(16) int32 GDisplayPeriodUs[4];
	bool GPacingOn = false;
	float GAppliedCap = -1.f;

	// Frames the game started, how many of them in the same animation frame as the one before (two frames for one display frame: the second
	// waits a whole display frame behind the first) and how many after a skipped one. A line every 900 frames tells how the game's frames sat
	// against the display's (Docs/UX_ROUND.md, round 5, item 1: the frames that wait are the orbit's late starts).
	int64 GCountedFrames = 0, GDoubleFrames = 0, GSkippedFrames = 0;
	int32 GLastStartTick = 0;

	void CountDisplayFrames()
	{
		const int32 Tick = SharedWord(GDisplayPeriodUs, 1).load();
		if (Tick > 0 && GLastStartTick > 0)
		{
			++GCountedFrames;
			GDoubleFrames += Tick == GLastStartTick ? 1 : 0;
			GSkippedFrames += Tick - GLastStartTick > 1 ? 1 : 0;
			// (the display frames this game frame came after with no new picture: each one showed the picture before again)
			if (Tick - GLastStartTick > 1)
			{
				GHeldTimes.Add(FPlatformTime::Seconds());
			}
		}
		GLastStartTick = Tick;
		// a hitch: a frame that took 1.6 display frames or more; the frames it lost to the display wait in the browser's queue, and the cap holds
		// while they drain (a frame over a second is a pause or a load: nothing waits in the queue for it)
		const double Now = FPlatformTime::Seconds();
		const int32 PeriodUs = SharedWord(GDisplayPeriodUs, 0).load();
		if (GLastFrameSeconds > 0.0 && PeriodUs >= 4000 && PeriodUs <= 50000)
		{
			const double Period = double(PeriodUs) * 1.0e-6;
			const double Frame = Now - GLastFrameSeconds;
			const bool bHitch = Frame > 1.6 * Period && Frame < 1.0;
			const float Limit = CVarFrameRateHitchLimit.GetValueOnGameThread();
			if (Limit <= 0.f)
			{
				GCapSuppressedUntil = 0.0;
				GHitchLevel = 0.0;
			}
			else if (Now < GCapSuppressedUntil)
			{
				// lifted: the uncapped frames say nothing about the cap, so the level starts from nothing when it is tried again
				GHitchLevel = 0.0;
				GLiftEndedAt = GCapSuppressedUntil;
			}
			else if (Frame < HitchLevelLongFrames * Period)
			{
				GHitchLevel += ((bHitch ? 1.0 : 0.0) - GHitchLevel) * HitchLevelRate;
				if (GHitchLevel > Limit)
				{
					GLiftHold = GLiftEndedAt > 0.0 && Now - GLiftEndedAt < LiftRepeatWithin ? FMath::Min(GLiftHold * 2.0, LiftMaxSeconds) : LiftSeconds;
					GCapSuppressedUntil = Now + GLiftHold;
					GDrainUntil = 0.0;   // (the drain before the lift is over with)
				}
			}
			if (bHitch && Now >= GCapSuppressedUntil)
			{
				const double Lost = FMath::Min(Frame / Period - 1.0, 6.0);
				GDrainUntil = FMath::Max(GDrainUntil, Now + FMath::Min(double(CVarFrameRateDrain.GetValueOnGameThread()) + 0.25 * Lost, 2.5));
			}
		}
		GLastFrameSeconds = Now;
		if (GCountedFrames >= 900)
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_PACING_AUTO frames=%lld doubled=%lld skipped=%lld"), GCountedFrames, GDoubleFrames, GSkippedFrames));
			GCountedFrames = GDoubleFrames = GSkippedFrames = 0;
		}
	}

	void ApplyFrameRateCap()
	{
		// the steady share between hitches, the cap's while a hitch's backlog drains (and always where the steady share is 0)
		const float Steady = CVarFrameRateSteady.GetValueOnGameThread();
		const bool bDraining = FPlatformTime::Seconds() < GDrainUntil;
		// (lifted while the game's frames are hitches under the cap: GHitchLevel above)
		const bool bLifted = CVarFrameRateHitchLimit.GetValueOnGameThread() > 0.f && FPlatformTime::Seconds() < GCapSuppressedUntil;
		const float Share = bLifted ? 0.f : Steady > 0.f && !bDraining ? Steady : CVarFrameRateCap.GetValueOnGameThread();
		const int32 PeriodUs = SharedWord(GDisplayPeriodUs, 0).load();
		const float Cap = Share > 0.f && PeriodUs >= 4000 && PeriodUs <= 50000 ? Share * 1.0e6f / float(PeriodUs) : 0.f;
		if (FMath::Abs(Cap - GAppliedCap) < 0.25f)
		{
			return;
		}
		const bool bFirst = GAppliedCap < 0.f;
		GAppliedCap = Cap;
		if (IConsoleVariable* MaxFps = IConsoleManager::Get().FindConsoleVariable(TEXT("t.MaxFPS")))
		{
			MaxFps->Set(Cap, ECVF_SetByCode);
		}
		// (a line for the first cap and for a changed display rate, not for each hitch's drain going on and off)
		if (bFirst || bDraining == GLastDraining || bLifted != GLastLifted)
		{
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_FRAME_RATE_CAP fps=%.1f display_hz=%.1f share=%.2f lifted=%d"), Cap, PeriodUs > 0 ? 1.0e6 / PeriodUs : 0.0, Share, bLifted ? 1 : 0));
		}
		GLastDraining = bDraining;
		GLastLifted = bLifted;
	}

	// Cycle 5 (Docs/CYCLE5.md, Performance 2): why those sleeps are late, and the remedy. A worker's Atomics.wait with a timeout is a timed wait of
	// its thread, and Windows ends a timed wait on a timer tick: every 15.6 ms, unless the process has asked for 1 ms. Chrome asks for 1 ms only
	// while a thread of the process other than the page's main one has a timer of under 32 ms pending, and the game's threads have none (they
	// block in the futex), so the game's sleeps were as precise as the rest of the page happened to make them: one in ten late in the first
	// 38 s of a visit. Measured with an idle worker that holds an interval timer: 16 ms, the sleeps' 90th percentile is 3 ms from the page's
	// first second (12 to 16 ms without) and no frame takes two ticks; 40 ms, or a 1 ms timer on the page's main thread, changes nothing.
	// So the page keeps that worker (a timer of 16 ms that does nothing: 62 wake-ups a second) while it is visible and the game runs.
	TAutoConsoleVariable<int32> CVarPreciseSleeps(TEXT("mwh.Web.PreciseSleeps"), 1,
		TEXT("The browser: 1 (the default) keeps an idle worker with a 16 ms timer while the page is visible, which makes Chrome on Windows hold the "
			"process's timer resolution at 1 ms: the engine's short sleeps (the frame limiter, the waits for the display) end on time instead of "
			"on the next 15.6 ms tick. 0: without it"),
		ECVF_Default);
	int32 GAppliedPreciseSleeps = -1;

	void ApplyPreciseSleeps()
	{
#if PLATFORM_WASM
		const int32 Want = CVarPreciseSleeps.GetValueOnGameThread() != 0 ? 1 : 0;
		if (Want == GAppliedPreciseSleeps)
		{
			return;
		}
		GAppliedPreciseSleeps = Want;
		MAIN_THREAD_ASYNC_EM_ASM({
			(function(On) {
				var keeper = window.mwhTimerKeeper;
				if (!keeper) {
					keeper = window.mwhTimerKeeper = { on: false, worker: null, url: null };
					keeper.apply = function() {
						var want = keeper.on && document.visibilityState === "visible";
						if (want && !keeper.worker) {
							try {
								keeper.url = keeper.url || URL.createObjectURL(new Blob(["setInterval(function(){}, 16);"], { type: "text/javascript" }));
								keeper.worker = new Worker(keeper.url);
							} catch (Error) { keeper.worker = null; }
						} else if (!want && keeper.worker) {
							keeper.worker.terminate();
							keeper.worker = null;
						}
					};
					document.addEventListener("visibilitychange", keeper.apply);
				}
				keeper.on = On !== 0;
				keeper.apply();
			})($0);
		}, Want);
#endif
	}

	/** The frame pacing (above): the page measures the display's refresh rate, and each frame applies the cap. Started by Init; natively nothing */
	void InitFramePacing()
	{
#if PLATFORM_WASM
		if (GPacingOn)
		{
			return;
		}
		GPacingOn = true;
		FMemory::Memzero(GDisplayPeriodUs, sizeof(GDisplayPeriodUs));
		// on the page's main thread: the display frame's period, from the animation frames' times (the median of 120)
		MAIN_THREAD_ASYNC_EM_ASM({
			(function(Addr) {
				var last = 0, gaps = [];
				function frame(t) {
					Atomics.add(HEAP32, Addr / 4 + 1, 1);
					if (last > 0) {
						gaps.push(t - last);
						if (gaps.length >= 120) {
							gaps.sort(function(a, b) { return a - b; });
							Atomics.store(HEAP32, Addr / 4, Math.round(gaps[60] * 1000));
							gaps.length = 0;
						}
					}
					last = t;
					requestAnimationFrame(frame);
				}
				requestAnimationFrame(frame);
			})($0);
		}, double(UPTRINT(GDisplayPeriodUs)));
		FCoreDelegates::OnBeginFrame.AddLambda([]() { ApplyPreciseSleeps(); ApplyFrameRateCap(); ApplyHairBufferBudget(); ApplySteppedResolution(); ApplyOverBudgetFrames(); CountDisplayFrames(); });
#endif
	}

	/** Parses the page's answer once it is written: {"run": "<mwhrun>", "local": true, "keep": 0, "tier": "...", "why": "..."} */
	void ReadAnswer()
	{
		if (GRead || !GAsked || SharedWord(GAnswer, 0).load() != 1)
		{
			return;
		}
		GRead = true;
		const TSharedPtr<FJsonObject> Root = ReadSharedJson(GAnswer, AnswerBytes);
		if (!Root)
		{
			return;
		}
		GTier = Root->GetStringField(TEXT("tier"));
		GWhy = Root->GetStringField(TEXT("why"));
		Root->TryGetStringField(TEXT("share"), GShareCode);
		Root->TryGetStringField(TEXT("shareProblem"), GShareProblem);
		Root->TryGetStringField(TEXT("address"), GAddress);
		Root->TryGetNumberField(TEXT("keep"), GKeepsDownloads);
		Root->TryGetStringField(TEXT("lastName"), GKeptName);
		Root->TryGetStringField(TEXT("lastMine"), GKeptMine);
		Root->TryGetBoolField(TEXT("lastUnsaved"), GKeptUnsaved);
		// On the visitor's own machine (a test run) the address may carry any script line. On a site, anybody can hand out such a link: only steps that
		// show something are taken, and only for a moment (the mouse and the keys wait while a script runs). Never the camera, a file, a setting or quit
		bool bOwnMachine = false;
		Root->TryGetBoolField(TEXT("local"), bOwnMachine);
		static const TSet<FString> LinkVerbs = { TEXT("wait"), TEXT("preset"), TEXT("panel"), TEXT("env"), TEXT("framing"), TEXT("frame"), TEXT("orbit"),
			TEXT("preview"), TEXT("previewmaterial"), TEXT("clip"), TEXT("settle"), TEXT("fps"), TEXT("pacing"), TEXT("done") };
		constexpr int32 MostLinkLines = 16;
		constexpr double MostLinkSeconds = 10.0;
		// ?mwhrun=a b,c d: script lines, with or without the console's "mwh." prefix
		TArray<FString> Parts;
		Root->GetStringField(TEXT("run")).ParseIntoArray(Parts, TEXT(","), /*bCullEmpty*/ true);
		for (FString& Part : Parts)
		{
			Part.TrimStartAndEndInline();
			if (Part.StartsWith(TEXT("mwh."), ESearchCase::IgnoreCase))
			{
				Part.RightChopInline(4);
			}
			TArray<FString> Words;
			Part.ParseIntoArrayWS(Words);
			if (Words.IsEmpty())
			{
				continue;
			}
			const FString Verb = Words[0].ToLower();
			if (!bOwnMachine)
			{
				if (!LinkVerbs.Contains(Verb) || GUrlScript.Num() >= MostLinkLines)
				{
					MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_URL_SCRIPT_REFUSED %s"), *Verb.Left(32)));
					continue;
				}
				if (Words.Num() > 1 && (Verb == TEXT("wait") || Verb == TEXT("fps")))
				{
					Words[1] = FString::SanitizeFloat(FMath::Clamp(FCString::Atod(*Words[1]), 0.0, MostLinkSeconds));
					Part = FString::Join(Words, TEXT(" "));
				}
			}
			GUrlScript.Add(Part);
		}
	}
}

namespace MwhPage
{
	void Line(const FString& Text)
	{
#if NO_LOGGING
#if PLATFORM_WASM
		// (stdout reaches the page's console, where the test tools read it)
		printf("%s\n", TCHAR_TO_UTF8(*Text));
		fflush(stdout);
#else
		FPlatformMisc::LowLevelOutputDebugString(*(Text + TEXT("\n")));
#endif
#else
		UE_LOGF(LogMwhPage, Display, "%ls", *Text);
#endif
	}

	void TraceMark(const ANSICHAR* Name)
	{
#if PLATFORM_WASM
		EM_ASM({ if (typeof performance !== "undefined" && performance.mark) performance.mark(UTF8ToString($0)); }, Name);
#endif
	}

	double EpochMs()
	{
#if PLATFORM_WASM
		return EM_ASM_DOUBLE({ return performance.timeOrigin + performance.now(); });
#else
		return FPlatformTime::Seconds() * 1000.0;
#endif
	}

	FString FramePacingLine()
	{
		const int32 PeriodUs = SharedWord(GDisplayPeriodUs, 0).load();
		const FString Text = FString::Printf(TEXT("cap_fps=%.1f display_hz=%.2f share=%.2f frames=%lld doubled=%lld skipped=%lld"), GAppliedCap,
			PeriodUs > 0 ? 1.0e6 / PeriodUs : 0.0, CVarFrameRateCap.GetValueOnGameThread(), GCountedFrames, GDoubleFrames, GSkippedFrames);
		// (since the last line)
		GCountedFrames = GDoubleFrames = GSkippedFrames = 0;
		return Text;
	}

	float DisplayHz()
	{
		const int32 PeriodUs = SharedWord(GDisplayPeriodUs, 0).load();
		return PeriodUs >= 4000 && PeriodUs <= 50000 ? 1.0e6f / float(PeriodUs) : 0.f;
	}

	int32 DrawsLeftOut()
	{
#if PLATFORM_WASM
		return WebGPUDrawsSkippedPending();
#else
		return 0;
#endif
	}

	float HeldPicturesPerSecond()
	{
		const double Now = FPlatformTime::Seconds();
		GHeldTimes.RemoveAll([Now](double Time) { return Now - Time > 3.0; });
		return float(GHeldTimes.Num()) / 3.f;
	}

	void ConfigureWebRhi()
	{
#if PLATFORM_WASM
		// (the engine reads the switch at its first present; an own value on the command line, or the pacing off, is the page's choice)
		constexpr int32 GpuPacingSlack = 2;
		int32 Named = 0;
		if (!FParse::Value(FCommandLine::Get(), TEXT("WebGPUGpuPacingSlack="), Named) && !FParse::Param(FCommandLine::Get(), TEXT("WebGPUNoGpuPacing")))
		{
			FCommandLine::Append(*FString::Printf(TEXT(" -WebGPUGpuPacingSlack=%d"), GpuPacingSlack));
		}
#endif
	}

	void Init()
	{
		if (GAsked)
		{
			return;
		}
		GAsked = true;
		InitFramePacing();
		FMemory::Memzero(GAnswer, sizeof(GAnswer));
#if PLATFORM_WASM
		// on the page's main thread: its address and its renderer pick, written into GAnswer (the game thread polls word 0)
		MAIN_THREAD_ASYNC_EM_ASM({
			(function(Addr, Size) {
				var text = "{}";
				try {
					var q = new URLSearchParams(location.search);
					var c = typeof window !== "undefined" && window.ueCompat && typeof window.ueCompat.pick === "function" ? window.ueCompat.pick() : null;
					// (a character link's code, #c=...: the answer has room for 16 KB; the links the app offers are far shorter. One longer, or
					//  with characters a code never has, is named as such rather than passed on)
					var h = (location.hash || "").match(/[#&]c=([^&]*)/);
					var good = !!h && /^[A-Za-z0-9_-]{1,12000}$/.test(h[1]);
					var host = location.hostname;
					var kept = window.mwhStorage;
					var last = kept && kept.last ? kept.last : null;
					text = JSON.stringify({ run: q.get("mwhrun") || "", local: host === "localhost" || host === "127.0.0.1" || host === "[::1]",
							keep: kept ? (kept.keep ? 1 : 0) : -1, tier: c && c.tier ? String(c.tier) : "", why: c && c.why ? String(c.why) : "",
							lastName: last ? last.name : "", lastUnsaved: !!(last && last.unsaved), lastMine: last && last.mine ? last.mine : "",
							share: good ? h[1] : "",
							shareProblem: !h || good ? "" : (h[1].length > 12000 ? "long" : "bad"),
							// (the address a link starts with: the page with its renderer pick kept, ?tier=..., and nothing of a visit's own)
							address: location.origin + location.pathname + (q.get("tier") ? "?tier=" + encodeURIComponent(q.get("tier")) : "") });
				} catch (e) { text = "{}"; }
				var bytes = new TextEncoder().encode(text);
				var n = Math.min(bytes.length, Size - 17);
				var at = Addr + 16;
				HEAPU8.set(bytes.subarray(0, n), at);
				HEAPU8[at + n] = 0;
				Atomics.store(HEAP32, Addr / 4 + 1, n);
				Atomics.store(HEAP32, Addr / 4, 1);
			})($0, $1);
		}, double(UPTRINT(GAnswer)), AnswerBytes);
		// a character link pasted into the address bar of the open page changes the fragment alone: the browser tells the page and loads nothing
		FMemory::Memzero(GLink, sizeof(GLink));
		MAIN_THREAD_ASYNC_EM_ASM({
			(function(Addr, Size) {
				window.addEventListener("hashchange", function() {
					var h = (location.hash || "").match(/[#&]c=([^&]*)/);
					if (!h) { return; }
					var good = /^[A-Za-z0-9_-]{1,12000}$/.test(h[1]);
					var bytes = new TextEncoder().encode(JSON.stringify({ share: good ? h[1] : "",
						shareProblem: good ? "" : (h[1].length > 12000 ? "long" : "bad") }));
					if (bytes.length > Size - 17) { return; }
					HEAPU8.set(bytes, Addr + 16);
					HEAPU8[Addr + 16 + bytes.length] = 0;
					Atomics.store(HEAP32, Addr / 4 + 1, bytes.length);
					Atomics.add(HEAP32, Addr / 4, 1);
				});
			})($0, $1);
		}, double(UPTRINT(GLink)), AnswerBytes);
		// the browser's own Ctrl+S (its Save page dialog) and Ctrl+Y (its history) would open over the game's Save and Redo, and Firefox has Ctrl+Shift+H
		// (its history) and F9 (its reader)
		MAIN_THREAD_ASYNC_EM_ASM({
			window.addEventListener("keydown", function(e) {
				var key = String(e.key).toLowerCase();
				var ctrl = (e.ctrlKey || e.metaKey) && !e.altKey;
				if (ctrl && !e.shiftKey && (key === "s" || key === "y")) { e.preventDefault(); }
				if ((e.ctrlKey && ctrl && e.shiftKey && key === "h") || key === "f9") { e.preventDefault(); }
			});
		});
		// A mouse button let go in another tab or window (Ctrl+Tab, Alt+Tab in the middle of a drag) sends this page no mouseup, and the engine's blur lets go
		// of the keys only: back on the page, the face or the view followed a mouse with no button down. So the page sends the missing mouseup,
		// where the pointer was last: as the window loses the focus, or with the first move that comes with no button down
		MAIN_THREAD_ASYNC_EM_ASM({
			(function() {
				var canvas = document.getElementById("canvas");
				if (!canvas) { return; }
				var held = [];
				var x = 0;
				var y = 0;
				var locked = false;
				function letGo() {
					held.splice(0).forEach(function(button) {
						canvas.dispatchEvent(new MouseEvent("mouseup", { bubbles: true, cancelable: true, view: window, button: button, buttons: 0, clientX: x, clientY: y }));
					});
				}
				canvas.addEventListener("mousedown", function(e) {
					x = e.clientX;
					y = e.clientY;
					if (held.indexOf(e.button) < 0) { held.push(e.button); }
				}, true);
				window.addEventListener("mouseup", function(e) { held = held.filter(function(button) { return button !== e.button; }); }, true);
				// (on the window, so before the canvas hands the move to the engine. Not while the pointer is locked, a number field's drag: Chrome on
				// Windows gives its raw moves no buttons, and each drag ended at its first step)
				window.addEventListener("mousemove", function(e) {
					if (held.length > 0 && e.buttons === 0 && !document.pointerLockElement) { letGo(); }
					x = e.clientX;
					y = e.clientY;
				}, true);
				// (a locked pointer, a number field's drag: the engine ends that with the Escape it sends for a lost lock, which comes after the blur)
				document.addEventListener("pointerlockchange", function() { locked = !!document.pointerLockElement; });
				window.addEventListener("blur", function(e) {
					if (e.target === window && !locked) { letGo(); }
				});
			})();
		});
		// the live answer: the GPU's name, the first file of the game the data worker reports as refused for good, and that this browser keeps nothing more
		FMemory::Memzero(GInfo, sizeof(GInfo));
		MAIN_THREAD_ASYNC_EM_ASM({
			(function(Addr, Size) {
				var state = { adapter: "", problem: null, store: "" };
				function publish() {
					var bytes = new TextEncoder().encode(JSON.stringify(state));
					var n = Math.min(bytes.length, Size - 17);
					HEAPU8.set(bytes.subarray(0, n), Addr + 16);
					HEAPU8[Addr + 16 + n] = 0;
					Atomics.store(HEAP32, Addr / 4 + 1, n);
					Atomics.add(HEAP32, Addr / 4, 1);
				}
				var kept = window.mwhStorage;
				if (kept) {
					kept.onRefused = function(why) { state.store = why; publish(); };
					if (kept.refused) { kept.onRefused(kept.refused); }
				}
				try {
					if (navigator.serviceWorker) {
						navigator.serviceWorker.addEventListener("message", function(event) {
							var d = event.data;
							if (d && d.type === "file-problem" && typeof d.path === "string" && !state.problem) {
								state.problem = { path: d.path, status: Number(d.status) || 0 };
								publish();
							}
						});
					}
				} catch (e) {}
				try {
					if (navigator.gpu) {
						navigator.gpu.requestAdapter().then(function(adapter) {
							var info = adapter && adapter.info ? adapter.info : {};
							state.adapter = [info.vendor, info.architecture].filter(Boolean).join(" ") || String(info.description || "");
							publish();
						}).catch(function() {});
					}
				} catch (e) {}
			})($0, $1);
		}, double(UPTRINT(GInfo)), InfoBytes);
#else
		GRead = true;
#endif
	}

	bool TakeUrlScript(TArray<FString>& OutLines)
	{
		ReadAnswer();
		if (!GRead || GUrlScriptTaken)
		{
			return false;
		}
		GUrlScriptTaken = true;
		OutLines = MoveTemp(GUrlScript);
		return OutLines.Num() > 0;
	}

	FString PickedTier()
	{
		ReadAnswer();
		return GTier;
	}

	bool TakeShareCode(FString& OutCode, FString& OutProblem)
	{
		ReadAnswer();
		if (!GRead)
		{
			return false;
		}
		if (!GShareTaken)
		{
			GShareTaken = true;
			OutCode = MoveTemp(GShareCode);
			OutProblem = MoveTemp(GShareProblem);
			return !OutCode.IsEmpty();
		}
		const int32 Links = SharedWord(GLink, 0).load();
		if (Links == GLinkSeen)
		{
			return false;
		}
		GLinkSeen = Links;
		if (const TSharedPtr<FJsonObject> Root = ReadSharedJson(GLink, AnswerBytes))
		{
			Root->TryGetStringField(TEXT("share"), OutCode);
			Root->TryGetStringField(TEXT("shareProblem"), OutProblem);
		}
		return !OutCode.IsEmpty();
	}

	bool IsAnswered()
	{
#if PLATFORM_WASM
		ReadAnswer();
		return GRead;
#else
		return true;
#endif
	}

	bool HasShareCode()
	{
		ReadAnswer();
		return GRead && !GShareTaken && (!GShareCode.IsEmpty() || !GShareProblem.IsEmpty());
	}

	int32 KeepsDownloads()
	{
		ReadAnswer();
		return GKeepsDownloads;
	}

	FString PageAddress()
	{
		ReadAnswer();
		return GAddress;
	}

	namespace
	{
		/** How the last copy went, shared with the page (word 0): 0 idle, 1 copying, 2 copied, 3 refused */
		alignas(16) int32 GCopy[4];
	}

	void CopyText(const FString& Text)
	{
		Line(FString::Printf(TEXT("UE_RUN MWH_COPY chars=%d"), Text.Len()));
#if PLATFORM_WASM
		// (on the page's main thread, within the click's user activation. The clipboard API answers later, and refuses a page that is not focused or sits
		//  in another site's frame without the permission: then the older copy command, which needs only the click)
		reinterpret_cast<std::atomic<int32>*>(GCopy)->store(1);
		const FTCHARToUTF8 Utf8(*Text);
		MAIN_THREAD_EM_ASM({
			(function(Addr, Copied) {
				var Say = function(State) { Atomics.store(HEAP32, Addr / 4, State); };
				var ByCommand = function() {
					var Ok = false;
					try {
						var Was = document.activeElement;
						var Box = document.createElement("textarea");
						Box.value = Copied;
						Box.style.position = "fixed";
						Box.style.opacity = "0";
						document.body.appendChild(Box);
						Box.select();
						Ok = document.execCommand("copy");
						document.body.removeChild(Box);
						if (Was && Was.focus) { Was.focus(); }
					} catch (e) {}
					Say(Ok ? 2 : 3);
				};
				window.__mwhCopied = Copied;
				try {
					if (navigator.clipboard && navigator.clipboard.writeText) { navigator.clipboard.writeText(Copied).then(function() { Say(2); }).catch(ByCommand); }
					else { ByCommand(); }
				} catch (e) { ByCommand(); }
			})($1, UTF8ToString($0));
		}, Utf8.Get(), double(UPTRINT(GCopy)));
#else
		GCopy[0] = 2;
#endif
	}

	ECopyState PollCopy()
	{
		std::atomic<int32>* const Word = reinterpret_cast<std::atomic<int32>*>(GCopy);
		const int32 State = Word->load();
		if (State < 2)
		{
			return State == 1 ? ECopyState::Copying : ECopyState::Idle;
		}
		Word->store(0);
		Line(FString::Printf(TEXT("UE_RUN MWH_COPY done ok=%d"), State == 2 ? 1 : 0));
		return State == 2 ? ECopyState::Copied : ECopyState::Refused;
	}

	void ShowCharacter(const FString& Name, bool bUnsaved, bool bAsk)
	{
#if PLATFORM_WASM
		// (its own buffer: the page reads it a moment later, and the game thread does not wait for that)
		static ANSICHAR Shown[1024];
		const FTCHARToUTF8 Utf8(*Name.Left(200));
		const int32 Num = FMath::Min(Utf8.Length(), int32(sizeof(Shown)) - 1);
		FMemory::Memcpy(Shown, Utf8.Get(), Num);
		Shown[Num] = 0;
		MAIN_THREAD_ASYNC_EM_ASM({
			(function(name, unsaved, ask) {
				var c = window.mwhCharacter;
				if (!c) {
					var q = new URLSearchParams(location.search);
					c = window.mwhCharacter = { title: document.title, ask: false, asks: q.get("harness") !== "1" || q.get("leave") === "ask" };
					c.leave = function(e) {
						// (a game that has stopped has nothing left to keep: its card's Reload is not asked about)
						var card = document.getElementById("error");
						if (card && card.style.display === "block") { return; }
						e.preventDefault();
						e.returnValue = "unsaved";
					};
				}
				if (c.asks && ask !== c.ask) {
					if (ask) { window.addEventListener("beforeunload", c.leave); } else { window.removeEventListener("beforeunload", c.leave); }
				}
				c.ask = ask;
				document.title = name + (unsaved ? "*" : "") + (c.title ? " - " + c.title : "");
			})(UTF8ToString($0), $1 !== 0, $2 !== 0);
		}, Shown, bUnsaved ? 1 : 0, bAsk ? 1 : 0);
#endif
	}

	bool KeepsCharacters()
	{
#if PLATFORM_WASM
		return KeepsDownloads() == 1;
#else
		return CVarAutosaveNative.GetValueOnGameThread() != 0;
#endif
	}

	bool KeepCharacter(const FString& Name, bool bUnsaved, const TArray<uint8>& File, const FString& Mine)
	{
#if PLATFORM_WASM
		const FTCHARToUTF8 Utf8(*Name);
		const FTCHARToUTF8 MineUtf8(*Mine);
		const int32 Taken = MAIN_THREAD_EM_ASM_INT({
			var s = window.mwhStorage;
			if (!s || !s.keep || !s.keepCharacter) { return 0; }
			s.keepCharacter(UTF8ToString($0), $1 !== 0, HEAPU8.slice($2, $2 + $3), UTF8ToString($4));
			return 1;
		}, Utf8.Get(), bUnsaved ? 1 : 0, double(UPTRINT(File.GetData())), double(File.Num()), MineUtf8.Get());
		return Taken != 0;
#else
		const FString Directory = FPaths::ProjectSavedDir() / TEXT("MwhIO");
		IFileManager::Get().MakeDirectory(*Directory, true);
		return NoteWritten(FFileHelper::SaveArrayToFile(File, *(Directory / TEXT("last_character.mwh"))));
#endif
	}

	bool KeptCharacter(FString& OutName, bool& bOutUnsaved, FString& OutMine)
	{
		ReadAnswer();
		if (GKeptName.IsEmpty())
		{
			return false;
		}
		OutName = GKeptName;
		bOutUnsaved = GKeptUnsaved;
		OutMine = GKeptMine;
		return true;
	}

	void OpenKeptCharacter()
	{
#if PLATFORM_WASM
		MAIN_THREAD_ASYNC_EM_ASM({
			var s = window.mwhStorage;
			if (s && s.last && window.mwhIO) { window.mwhIO.offer([{ name: "character.mwh", file: new File([s.last.blob], "character.mwh") }], {}); }
		});
#endif
	}

	namespace
	{
#if PLATFORM_WASM
		// (Web/mwh-storage.js: library, one array of bytes; keepEntry, dropEntry, readEntry; reads, what readEntry found by its key)
		int32 KeptLibrarySize()
		{
			return MAIN_THREAD_EM_ASM_INT({
				var s = window.mwhStorage;
				return s && s.library ? s.library.length : 0;
			});
		}

		void CopyKeptLibrary(uint8* To)
		{
			MAIN_THREAD_EM_ASM({
				HEAPU8.set(window.mwhStorage.library, $0);
				window.mwhStorage.library = null;
			}, double(UPTRINT(To)));
		}

		/** An entry asked for: its size, -1 while it is being read, -2 when it is not there */
		int32 AskedEntrySize(const ANSICHAR* Key)
		{
			return MAIN_THREAD_EM_ASM_INT({
				var s = window.mwhStorage;
				var found = s && s.reads ? s.reads[UTF8ToString($0)] : null;
				return found ? found.length : found === undefined ? -1 : -2;
			}, Key);
		}

		void CopyAskedEntry(const ANSICHAR* Key, uint8* To)
		{
			MAIN_THREAD_EM_ASM({
				var reads = window.mwhStorage.reads;
				HEAPU8.set(reads[UTF8ToString($0)], $1);
				delete reads[UTF8ToString($0)];
			}, Key, double(UPTRINT(To)));
		}
#else
		FString LibraryFolder()
		{
			return FPaths::ProjectSavedDir() / TEXT("MwhIO/library");
		}
#endif
	}

	bool TakeKeptLibrary(TArray<TArray<uint8>>& OutParts)
	{
		OutParts.Reset();
#if PLATFORM_WASM
		TArray<uint8> Packed;
		Packed.SetNumZeroed(FMath::Max(KeptLibrarySize(), 0));
		if (Packed.IsEmpty())
		{
			return false;
		}
		CopyKeptLibrary(Packed.GetData());
		for (int32 At = 0; At + 4 <= Packed.Num();)
		{
			const uint8* const P = Packed.GetData() + At;
			const int64 Num = int64(P[0]) | (int64(P[1]) << 8) | (int64(P[2]) << 16) | (int64(P[3]) << 24);
			if (Num > Packed.Num() - At - 4)
			{
				break;
			}
			OutParts.Emplace(P + 4, int32(Num));
			At += 4 + int32(Num);
		}
#else
		if (!KeepsCharacters())
		{
			return false;
		}
		TArray<FString> Lines;
		IFileManager::Get().FindFiles(Lines, *(LibraryFolder() / TEXT("*.json")), /*Files*/ true, /*Directories*/ false);
		for (const FString& Name : Lines)
		{
			TArray<uint8> Line;
			FString Text, File;
			TSharedPtr<FJsonObject> Root;
			if (!FFileHelper::LoadFileToArray(Line, *(LibraryFolder() / Name)) || !FFileHelper::LoadFileToString(Text, *(LibraryFolder() / Name))
				|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) || !Root.IsValid() || !Root->TryGetStringField(TEXT("file"), File)
				|| !IFileManager::Get().FileExists(*(LibraryFolder() / (File + TEXT(".mwh")))))
			{
				continue;
			}
			OutParts.Add(MoveTemp(Line));
			for (const TCHAR* Picture : { TEXT(".face.png"), TEXT(".body.png") })
			{
				FFileHelper::LoadFileToArray(OutParts.AddDefaulted_GetRef(), *(LibraryFolder() / (File + Picture)), FILEREAD_Silent);
			}
		}
#endif
		return !OutParts.IsEmpty();
	}

	bool KeepLibraryEntry(const FString& Key, const TArray<uint8>& Bytes)
	{
#if PLATFORM_WASM
		const FTCHARToUTF8 Utf8(*Key);
		const int32 Taken = MAIN_THREAD_EM_ASM_INT({
			var s = window.mwhStorage;
			if (!s || !s.keep || !s.keepEntry) { return 0; }
			s.keepEntry(UTF8ToString($0), HEAPU8.slice($1, $1 + $2));
			return 1;
		}, Utf8.Get(), double(UPTRINT(Bytes.GetData())), double(Bytes.Num()));
		return Taken != 0;
#else
		IFileManager::Get().MakeDirectory(*LibraryFolder(), true);
		return NoteWritten(CVarAutosaveNative.GetValueOnAnyThread() != 2 && FFileHelper::SaveArrayToFile(Bytes, *(LibraryFolder() / Key)));
#endif
	}

	EStoreState StoreState()
	{
		ReadInfo();
		return EStoreState(GStoreState.load());
	}

	void DropLibraryEntry(const FString& Key)
	{
#if PLATFORM_WASM
		const FTCHARToUTF8 Utf8(*Key);
		MAIN_THREAD_EM_ASM({
			var s = window.mwhStorage;
			if (s && s.dropEntry) { s.dropEntry(UTF8ToString($0)); }
		}, Utf8.Get());
#else
		IFileManager::Get().Delete(*(LibraryFolder() / Key), /*RequireExists*/ false, /*EvenReadOnly*/ false, /*Quiet*/ true);
#endif
	}

	void AskLibraryEntry(const FString& Key)
	{
#if PLATFORM_WASM
		const FTCHARToUTF8 Utf8(*Key);
		MAIN_THREAD_EM_ASM({
			var s = window.mwhStorage;
			if (s && s.readEntry) { s.readEntry(UTF8ToString($0)); }
		}, Utf8.Get());
#endif
	}

	EEntryState PollLibraryEntry(const FString& Key, TArray<uint8>& OutBytes)
	{
#if PLATFORM_WASM
		const FTCHARToUTF8 Utf8(*Key);
		const int32 Size = AskedEntrySize(Utf8.Get());
		if (Size == -1)
		{
			return EEntryState::Reading;
		}
		if (Size <= 0)
		{
			return EEntryState::Missing;
		}
		OutBytes.SetNumUninitialized(Size);
		CopyAskedEntry(Utf8.Get(), OutBytes.GetData());
		return EEntryState::Ready;
#else
		return FFileHelper::LoadFileToArray(OutBytes, *(LibraryFolder() / Key), FILEREAD_Silent) && !OutBytes.IsEmpty() ? EEntryState::Ready : EEntryState::Missing;
#endif
	}

	FString PickedWhy()
	{
		ReadAnswer();
		return GWhy;
	}

	void MarkPictureDone()
	{
#if PLATFORM_WASM
		MAIN_THREAD_ASYNC_EM_ASM({
			var c = typeof navigator !== "undefined" && navigator.serviceWorker && navigator.serviceWorker.controller;
			if (c) { c.postMessage({ type: "mwh-picture-mark" }); }
			// (the cover lifts now, in a Development build too: MarkStartupDone, which says it again)
			if (typeof window !== "undefined" && window.ue && typeof window.ue.gameReady === "function") { window.ue.gameReady(); }
		});
#endif
	}

	void MarkStartupDone()
	{
		if (GMarked)
		{
			return;
		}
		GMarked = true;
#if PLATFORM_WASM
		MAIN_THREAD_ASYNC_EM_ASM({
			var c = typeof navigator !== "undefined" && navigator.serviceWorker && navigator.serviceWorker.controller;
			if (c) { c.postMessage({ type: "mwh-startup-mark" }); }
			// the page's cover lifts now, as on the UE_RUN GAME_READY line. The line alone does so in a Shipping build only: with logging it is written on the
			// game thread to the worker's own console, past the page's print, and the cover stood over the finished page for up to 120 s. Said twice, it counts once
			if (typeof window !== "undefined" && window.ue && typeof window.ue.gameReady === "function") { window.ue.gameReady(); }
		});
		if (CVarSharedAhead.GetValueOnGameThread() != 0)
		{
			MwhWebPrefetch::FSpec Spec;
			Spec.Files.Add(FString(FApp::GetProjectName()) + TEXT("/Content/Paks/pakchunk0-") + FString(FPlatformProperties::IniPlatformName()) + TEXT(".ucas"));
			Spec.Label = TEXT("shared data");
			Spec.Priority = 0;
			// (nobody waits for it: the worker goes on with it by itself, and what fails the engine reads as before)
			MwhWebPrefetch::Release(MwhWebPrefetch::Start(Spec));
		}
#endif
	}

	bool IsFullRenderer()
	{
		return GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM5;
	}

	FString StartFileProblem()
	{
		ReadInfo();
		return GProblem;
	}

	FString AdapterName()
	{
		ReadInfo();
		return GAdapter;
	}

	void Reload(bool bFullView)
	{
		Line(FString::Printf(TEXT("UE_RUN MWH_RELOAD full_view=%d"), bFullView ? 1 : 0));
#if PLATFORM_WASM
		MAIN_THREAD_ASYNC_EM_ASM({
			if ($0) {
				// (the page keeps the tab on the simplified view after a lost GPU, whatever the address asks for: the visitor's wish ends that)
				try {
					Object.keys(sessionStorage).forEach(function(key) {
						if (key.indexOf("ue.") === 0 && key.slice(-12) === ".gpuFallback") { sessionStorage.removeItem(key); }
					});
				} catch (e) {}
				try {
					var u = new URL(location.href);
					u.searchParams.set("tier", "desktop");
					history.replaceState(history.state, "", u.toString());
				} catch (e) {}
			}
			// (not location.href = the address: with a character link's fragment in it the browser would stay on the page)
			location.reload();
		}, bFullView ? 1 : 0);
#endif
	}

	void LiftCoverForFailure()
	{
#if PLATFORM_WASM
		// (the signal the page waits for, without the UE_RUN GAME_READY line, which only a first view prints; Web/mwh-cover.js measures no start by it)
		MAIN_THREAD_ASYNC_EM_ASM({
			window.mwhStartFailed = true;
			if (window.ue && typeof window.ue.gameReady === "function") { window.ue.gameReady(); }
		});
#endif
	}

	FString Disclaimer()
	{
		return TEXT("An unofficial browser port of the MetaHuman Creator, not affiliated with Epic Games.");
	}

	int32 StoredInt(const FString& Key, int32 Default)
	{
#if PLATFORM_WASM
		const FTCHARToUTF8 Utf8(*Key);
		return MAIN_THREAD_EM_ASM_INT({
			try {
				var v = window.localStorage.getItem(UTF8ToString($0));
				return v === null ? $1 : (parseInt(v, 10) | 0);
			} catch (e) {
				return $1;
			}
		}, Utf8.Get(), Default);
#else
		return Default;
#endif
	}

	void StoreInt(const FString& Key, int32 Value)
	{
#if PLATFORM_WASM
		const FTCHARToUTF8 Utf8(*Key);
		MAIN_THREAD_EM_ASM({
			try { window.localStorage.setItem(UTF8ToString($0), String($1)); } catch (e) {}
		}, Utf8.Get(), Value);
#endif
	}

	int32 LinkMegabytes(const FString& Setting)
	{
#if PLATFORM_WASM
		const FTCHARToUTF8 Utf8(*Setting);
		return MAIN_THREAD_EM_ASM_INT({
			var m = document.getElementsByName(UTF8ToString($0))[0];
			var n = m ? Number(m.content) : 0;
			return n > 0 ? Math.max(1, Math.round(n / 1e6)) : 0;
		}, Utf8.Get());
#else
		return 0;
#endif
	}

	// -----------------------------------------------------------------------------------------------------------------------------
	// Files in and out (import and export, Docs/IMPORT_EXPORT.md)

	bool CanTransferFiles()
	{
#if PLATFORM_WASM
		return true;
#else
		return false;
#endif
	}

#if PLATFORM_WASM
	namespace
	{
		/** The page's announcement of the files it holds (the file picker's, a drop's): word 0 counts announcements, word 1 is the length of
		 *  the UTF-8 JSON that follows from byte 16 ({"batch": 3, "files": [{"name": "Name/Name.dna", "size": 75759791}], "skipped": {"uasset": 12}}),
		 *  word 2 is 1 while a drag of files is over the page */
		constexpr int32 FilesInfoBytes = 64 * 1024;
		alignas(16) uint8 GFilesInfo[FilesInfoBytes];
		bool GFilesInstalled = false;
		int32 GFilesSeen = 0;

		struct FBatch
		{
			TArray<FString> Names;
			TArray<TArray<uint8>> Data;
			TArray<uint32> Addresses;
			FString Skipped;
			double Start = 0.0;
			int64 Bytes = 0;
		};
		TUniquePtr<FBatch> GBatch;
		/** The page's reading into memory: word 0 is 0 while it reads, 1 when done, -1 when it failed; word 1 counts the files copied */
		alignas(16) int32 GReadState[4];

		/** The page lets go of the batch it announced (and announces its next one, if any) */
		void ReleaseFiles()
		{
			MAIN_THREAD_ASYNC_EM_ASM({ if (window.mwhIO) { window.mwhIO.release(); } });
		}

		void InstallFilesPage()
		{
			if (GFilesInstalled)
			{
				return;
			}
			GFilesInstalled = true;
			FMemory::Memzero(GFilesInfo, sizeof(GFilesInfo));
			MAIN_THREAD_ASYNC_EM_ASM({
				(function(Addr, Size) {
					if (window.mwhIO) { return; }
					var io = window.mwhIO = { queue: [], busy: false, seq: 0 };
					var wantedExts = ["mwh", "dna", "json", "zip", "glb", "obj"];
					var limit = 600 * 1024 * 1024;
					// (all the files of one pick or drop are read into the game's memory together: at most this much, the rest is left out by name)
					var batchLimit = 1024 * 1024 * 1024;
					function capBatch(out) {
						// (meshes beside a MetaHuman's own files are left out by the game, AMwhSculptPlayerController::ImportFiles: they are not read, and take
						//  none of those files' room; counted, so that the game can say so)
						if (out.files.some(function(f) { return ["mwh", "dna", "zip"].indexOf(extOf(f.name)) >= 0; })) {
							out.files = out.files.filter(function(f) {
								var ext = extOf(f.name);
								if (ext !== "glb" && ext !== "obj") { return true; }
								out.skipped[ext] = (out.skipped[ext] || 0) + 1;
								return false;
							});
						}
						var total = 0, kept = [];
						out.files.forEach(function(f) {
							if (total + f.file.size > batchLimit) { out.skipped["toomuch: " + f.name + " (" + Math.round(f.file.size / 1048576) + " MB)"] = 1; }
							else { total += f.file.size; kept.push(f); }
						});
						out.files = kept;
						fitList(out);
						return out;
					}
					// (the list the game reads has a fixed room, about 800 names: past it, as with a whole project folder, the character's own files
					//  come first, .mwh, .dna, the .json beside a .dna, .zip, then the other .json, and what does not fit is counted as "toomany")
					function lengthOf(value) { return new TextEncoder().encode(JSON.stringify(value)).length; }
					function folderOf(path) { return path.substring(0, path.lastIndexOf("/") + 1); }
					function fitList(out) {
						var told = ["uasset", "uexp", "fbx", "obj", "glb", "gltf", "unreadable"];
						var skipped = {};
						var named = 0;
						var left = 0;
						Object.keys(out.skipped).forEach(function(key) {
							if (told.indexOf(key) >= 0 || (named < 24 && key.length < 400)) { skipped[key] = out.skipped[key]; ++named; }
							else if (key.indexOf("toobig: ") === 0 || key.indexOf("toomuch: ") === 0) { ++left; }
							else { skipped.other = (skipped.other || 0) + out.skipped[key]; }
						});
						var room = Size - 17 - 100 - lengthOf(skipped);
						var needs = function(f) { return lengthOf({ name: f.name, size: f.file.size }) + 1; };
						var used = 0;
						out.files.forEach(function(f) { used += needs(f); });
						if (used > room) {
							var withDna = {};
							out.files.forEach(function(f) { if (extOf(f.name) === "dna") { withDna[folderOf(f.name)] = true; } });
							var rank = function(f) {
								var ext = extOf(f.name);
								return ext === "mwh" ? 0 : ext === "dna" ? 1 : ext === "zip" ? 3 : withDna[folderOf(f.name)] ? 2 : 4;
							};
							used = 0;
							out.files = out.files.slice().sort(function(a, b) { return rank(a) - rank(b); }).filter(function(f) {
								var n = needs(f);
								if (used + n > room) { ++left; return false; }
								used += n;
								return true;
							});
						}
						if (left > 0) { skipped.toomany = left; }
						out.skipped = skipped;
					}
					function extOf(path) {
						var dot = path.lastIndexOf(".");
						var slash = Math.max(path.lastIndexOf("/"), path.lastIndexOf(String.fromCharCode(92)));
						return dot > slash && dot >= 0 ? path.substring(dot + 1).toLowerCase() : "";
					}
					function publish(text) {
						var bytes = new TextEncoder().encode(text);
						var n = Math.min(bytes.length, Size - 17);
						HEAPU8.set(bytes.subarray(0, n), Addr + 16);
						HEAPU8[Addr + 16 + n] = 0;
						Atomics.store(HEAP32, Addr / 4 + 1, n);
						Atomics.add(HEAP32, Addr / 4, 1);
					}
					function pump() {
						if (io.busy || io.queue.length === 0) { return; }
						io.busy = true;
						var batch = io.queue[0];
						publish(JSON.stringify({ batch: batch.id, skipped: batch.skipped,
							files: batch.files.map(function(f) { return { name: f.name, size: f.file.size }; }) }));
					}
					io.offer = function(files, skipped) {
						io.queue.push({ id: ++io.seq, files: files, skipped: skipped });
						pump();
					};
					io.release = function() { io.queue.shift(); io.busy = false; pump(); };
					io.fill = function(addrsAt, count, stateAt) {
						var batch = io.queue[0];
						var addrs = Array.prototype.slice.call(HEAPU32.subarray(addrsAt / 4, addrsAt / 4 + count));
						(async function() {
							try {
								for (var i = 0; i < batch.files.length; ++i) {
									var file = batch.files[i].file;
									var buffer = await file.arrayBuffer();
									// (the game made room for the size the list gave: a file that reads shorter or longer changed meanwhile)
									if (buffer.byteLength !== file.size) { throw new Error(batch.files[i].name + " changed while it was read"); }
									HEAPU8.set(new Uint8Array(buffer), addrs[i]);
									Atomics.add(HEAP32, stateAt / 4 + 1, 1);
								}
								Atomics.store(HEAP32, stateAt / 4, 1);
							} catch (e) {
								console.error("mwh import: a file could not be read", e);
								Atomics.store(HEAP32, stateAt / 4, -1);
							}
						})();
					};
					function sort(out, file, path) {
						var ext = extOf(path);
						if (wantedExts.indexOf(ext) >= 0) {
							if (file.size > limit) { out.skipped["toobig: " + path + " (" + Math.round(file.size / 1048576) + " MB)"] = 1; }
							else { out.files.push({ name: path, file: file }); }
						} else {
							var key = ext === "" ? "other" : ext;
							out.skipped[key] = (out.skipped[key] || 0) + 1;
						}
					}
					function walk(out, entry, base) {
						return new Promise(function(resolve) {
							if (entry.isFile) {
								entry.file(function(f) { sort(out, f, base + entry.name); resolve(); }, function() { resolve(); });
							} else if (entry.isDirectory) {
								var reader = entry.createReader();
								var all = [];
								var next = function() {
									reader.readEntries(function(list) {
										if (list.length === 0) {
											Promise.all(all.map(function(child) { return walk(out, child, base + entry.name + "/"); })).then(resolve);
										} else {
											all = all.concat(Array.prototype.slice.call(list));
											next();
										}
									}, function() { resolve(); });
								};
								next();
							} else { resolve(); }
						});
					}
					function collect(dt) {
						var out = { files: [], skipped: {} };
						var items = dt.items ? Array.prototype.slice.call(dt.items) : [];
						var entries = items.map(function(it) { return it.kind === "file" && it.webkitGetAsEntry ? it.webkitGetAsEntry() : null; });
						if (entries.length > 0 && entries.every(function(en) { return en; })) {
							return Promise.all(entries.map(function(en) { return walk(out, en, ""); })).then(function() { return out; });
						}
						Array.prototype.forEach.call(dt.files, function(f) { sort(out, f, f.webkitRelativePath || f.name); });
						return Promise.resolve(out);
					}
					function hasFiles(e) {
						var types = e.dataTransfer && e.dataTransfer.types;
						return !!types && Array.prototype.indexOf.call(types, "Files") >= 0;
					}
					var depth = 0;
					function setDrag(on) { Atomics.store(HEAP32, Addr / 4 + 2, on ? 1 : 0); }
					window.addEventListener("dragenter", function(e) { if (hasFiles(e)) { ++depth; setDrag(true); e.preventDefault(); } });
					window.addEventListener("dragover", function(e) { if (hasFiles(e)) { e.preventDefault(); e.dataTransfer.dropEffect = "copy"; } });
					window.addEventListener("dragleave", function(e) { if (hasFiles(e)) { depth = Math.max(0, depth - 1); if (depth === 0) { setDrag(false); } } });
					window.addEventListener("drop", function(e) {
						if (!hasFiles(e)) { return; }
						e.preventDefault();
						depth = 0;
						setDrag(false);
						collect(e.dataTransfer).then(function(out) { capBatch(out); io.offer(out.files, out.skipped); }, function(err) {
							// (a folder the browser could not list: the panel says nothing it reads was there, rather than nothing at all)
							console.error("mwh import: the dropped files could not be listed", err);
							io.offer([], { unreadable: 1 });
						});
					});
					io.pick = function(folder) {
						var input = document.createElement("input");
						input.type = "file";
						input.multiple = true;
						if (folder) { input.webkitdirectory = true; } else { input.accept = ".mwh,.dna,.json,.zip,.glb,.obj"; }
						input.style.display = "none";
						input.addEventListener("change", function() {
							var out = { files: [], skipped: {} };
							Array.prototype.forEach.call(input.files, function(f) { sort(out, f, f.webkitRelativePath || f.name); });
							input.remove();
							capBatch(out);
							if (out.files.length > 0 || Object.keys(out.skipped).length > 0) { io.offer(out.files, out.skipped); }
						});
						// (the dialog closed without a choice: the hidden input goes too)
						input.addEventListener("cancel", function() { input.remove(); });
						document.body.appendChild(input);
						input.click();
					};
					// (one picture for a skin map: the import takes none, so it goes past its sorting)
					io.pickMap = function() {
						var input = document.createElement("input");
						input.type = "file";
						input.accept = ".png,.jpg,.jpeg";
						input.style.display = "none";
						input.addEventListener("change", function() {
							var file = input.files[0];
							input.remove();
							if (!file) { return; }
							if (file.size <= 67108864) { io.offer([{ name: file.name, file: file }], {}); return; }
							var skipped = {};
							skipped["toobig: " + file.name + " (" + Math.round(file.size / 1048576) + " MB)"] = 1;
							io.offer([], skipped);
						});
						input.addEventListener("cancel", function() { input.remove(); });
						document.body.appendChild(input);
						input.click();
					};
				})($0, $1);
			}, double(UPTRINT(GFilesInfo)), FilesInfoBytes);
		}
	}
#endif

	void PickFiles(bool bFolder)
	{
#if PLATFORM_WASM
		InstallFilesPage();
		MAIN_THREAD_ASYNC_EM_ASM({ if (window.mwhIO) { window.mwhIO.pick($0 !== 0); } }, bFolder ? 1 : 0);
#endif
	}

	void PickMapFile()
	{
#if PLATFORM_WASM
		InstallFilesPage();
		MAIN_THREAD_ASYNC_EM_ASM({ if (window.mwhIO) { window.mwhIO.pickMap(); } });
#endif
	}

	bool IsFileDragOver()
	{
#if PLATFORM_WASM
		InstallFilesPage();
		return SharedWord(GFilesInfo, 2).load() != 0;
#else
		return false;
#endif
	}

	EFilesState PollFiles(TArray<FMwhFile>& OutFiles, FString& OutSkipped, FString& OutProgress)
	{
#if PLATFORM_WASM
		InstallFilesPage();
		if (!GBatch)
		{
			const int32 Announced = SharedWord(GFilesInfo, 0).load();
			if (Announced == GFilesSeen)
			{
				return EFilesState::Idle;
			}
			GFilesSeen = Announced;
			const TSharedPtr<FJsonObject> Root = ReadSharedJson(GFilesInfo, FilesInfoBytes);
			if (!Root)
			{
				OutProgress = TEXT("The page's list of files could not be read.");
				ReleaseFiles();
				return EFilesState::Failed;
			}
			GBatch = MakeUnique<FBatch>();
			GBatch->Start = FPlatformTime::Seconds();
			const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
			if (Root->TryGetArrayField(TEXT("files"), Files) && Files)
			{
				for (const TSharedPtr<FJsonValue>& Value : *Files)
				{
					const TSharedPtr<FJsonObject> File = Value->AsObject();
					if (!File.IsValid())
					{
						continue;
					}
					const int64 Size = int64(File->GetNumberField(TEXT("size")));
					// (the page keeps a batch to 1 GB and a file to 600 MB: a list past that is not one of its own, and is not read)
					if (Size < 0 || Size > (int64(600) << 20) || GBatch->Bytes + Size > (int64(1024) << 20))
					{
						GBatch.Reset();
						OutProgress = TEXT("The page's list of files is larger than an import reads.");
						ReleaseFiles();
						return EFilesState::Failed;
					}
					GBatch->Names.Add(File->GetStringField(TEXT("name")));
					TArray<uint8>& Data = GBatch->Data.AddDefaulted_GetRef();
					Data.SetNumUninitialized(int32(FMath::Clamp<int64>(Size, 0, 0x7ffffff0)));
					GBatch->Addresses.Add(uint32(UPTRINT(Data.GetData())));
					GBatch->Bytes += Size;
				}
			}
			const TSharedPtr<FJsonObject>* Skipped = nullptr;
			if (Root->TryGetObjectField(TEXT("skipped"), Skipped) && Skipped)
			{
				TArray<FString> Parts;
				for (const auto& Pair : (*Skipped)->Values)
				{
					Parts.Add(FString::Printf(TEXT("%s x %d"), *Pair.Key, int32(Pair.Value->AsNumber())));
				}
				GBatch->Skipped = FString::Join(Parts, TEXT(", "));
			}
			FMemory::Memzero(GReadState, sizeof(GReadState));
			MAIN_THREAD_ASYNC_EM_ASM({ if (window.mwhIO) { window.mwhIO.fill($0, $1, $2); } },
				double(UPTRINT(GBatch->Addresses.GetData())), GBatch->Addresses.Num(), double(UPTRINT(GReadState)));
		}
		const int32 State = SharedWord(GReadState, 0).load();
		const int32 Copied = SharedWord(GReadState, 1).load();
		OutSkipped = GBatch->Skipped;
		if (State == 0)
		{
			OutProgress = FString::Printf(TEXT("Reading the files: %d of %d (%.0f MB)"), Copied, GBatch->Names.Num(), double(GBatch->Bytes) / (1024.0 * 1024.0));
			return EFilesState::Reading;
		}
		TUniquePtr<FBatch> Done = MoveTemp(GBatch);
		ReleaseFiles();
		if (State < 0)
		{
			OutProgress = TEXT("A file could not be read from your computer.");
			return EFilesState::Failed;
		}
		OutFiles.Reset();
		for (int32 Index = 0; Index < Done->Names.Num(); ++Index)
		{
			FMwhFile& File = OutFiles.AddDefaulted_GetRef();
			File.Name = Done->Names[Index];
			File.Data = MoveTemp(Done->Data[Index]);
		}
		OutProgress = FString::Printf(TEXT("Read %d files in %.1f s"), OutFiles.Num(), FPlatformTime::Seconds() - Done->Start);
		return EFilesState::Ready;
#else
		return EFilesState::Idle;
#endif
	}

	bool Download(const FString& FileName, const FString& MimeType, const uint8* Data, int64 Num)
	{
#if PLATFORM_WASM
		const FTCHARToUTF8 Name(*FileName);
		const FTCHARToUTF8 Mime(*MimeType);
		const int32 Ok = MAIN_THREAD_EM_ASM_INT({
			try {
				var bytes = HEAPU8.slice($2, $2 + $3);
				var url = URL.createObjectURL(new Blob([bytes], { type: UTF8ToString($1) }));
				var link = document.createElement("a");
				link.href = url;
				link.download = UTF8ToString($0);
				link.style.display = "none";
				document.body.appendChild(link);
				link.click();
				setTimeout(function() { URL.revokeObjectURL(url); link.remove(); }, 120000);
				return 1;
			} catch (e) {
				console.error("mwh download failed", e);
				return 0;
			}
		}, Name.Get(), Mime.Get(), double(UPTRINT(Data)), double(Num));
		Line(FString::Printf(TEXT("UE_RUN MWH_DOWNLOAD %s bytes=%lld ok=%d"), *FileName, Num, Ok));
		return Ok != 0;
#else
		return false;
#endif
	}
}

// The colour picker's eyedropper (the browser's EyeDropper; MwhColorPicker's button)
namespace MwhPage
{
#if PLATFORM_WASM
	namespace
	{
		/** The eyedropper's answer, shared with the page: word 0 is 0 idle, 1 picking, 2 picked, 3 cancelled; word 1 the colour, 0xRRGGBB; word 2 the
		 *  number of the request it is for (an answer to an earlier one leaves the words alone) */
		alignas(16) int32 GScreenColor[4];
	}
#endif

	bool CanPickScreenColor()
	{
#if PLATFORM_WASM
		// (asked of the page once: a blocking call to its main thread, and the button asks every frame)
		static const bool bAvailable = MAIN_THREAD_EM_ASM_INT({ return typeof window.EyeDropper === "function" ? 1 : 0; }) != 0;
		return bAvailable;
#else
		return false;
#endif
	}

	int32 PickScreenColor()
	{
#if PLATFORM_WASM
		static int32 LastRequest = 0;
		const int32 Request = ++LastRequest;
		FMemory::Memzero(GScreenColor, sizeof(GScreenColor));
		reinterpret_cast<std::atomic<int32>*>(GScreenColor + 2)->store(Request);
		reinterpret_cast<std::atomic<int32>*>(GScreenColor)->store(1);
		// (the browser's own picker: a magnifier follows the pointer anywhere on the screen, a click takes the colour, Esc cancels)
		MAIN_THREAD_ASYNC_EM_ASM({
			(function(Addr, Request) {
				var Mine = function() { return Atomics.load(HEAP32, Addr / 4 + 2) === Request; };
				if (typeof window.EyeDropper !== "function") { if (Mine()) { Atomics.store(HEAP32, Addr / 4, 3); } return; }
				new window.EyeDropper().open().then(function(Result) {
					if (!Mine()) { return; }
					Atomics.store(HEAP32, Addr / 4 + 1, parseInt(Result.sRGBHex.substring(1), 16));
					Atomics.store(HEAP32, Addr / 4, 2);
				}).catch(function() { if (Mine()) { Atomics.store(HEAP32, Addr / 4, 3); } });
			})($0, $1);
		}, double(UPTRINT(GScreenColor)), Request);
		return Request;
#else
		return 0;
#endif
	}

	EScreenColorState PollScreenColor(int32 Request, FColor& OutColor)
	{
#if PLATFORM_WASM
		if (Request == 0 || reinterpret_cast<std::atomic<int32>*>(GScreenColor + 2)->load() != Request)
		{
			return EScreenColorState::Idle;
		}
		const int32 State = reinterpret_cast<std::atomic<int32>*>(GScreenColor)->load();
		if (State == 2)
		{
			const int32 Rgb = reinterpret_cast<std::atomic<int32>*>(GScreenColor + 1)->load();
			OutColor = FColor(uint8((Rgb >> 16) & 255), uint8((Rgb >> 8) & 255), uint8(Rgb & 255), 255);
			reinterpret_cast<std::atomic<int32>*>(GScreenColor)->store(0);
			return EScreenColorState::Picked;
		}
		if (State == 3)
		{
			reinterpret_cast<std::atomic<int32>*>(GScreenColor)->store(0);
			return EScreenColorState::Cancelled;
		}
		return State == 1 ? EScreenColorState::Picking : EScreenColorState::Idle;
#else
		return EScreenColorState::Idle;
#endif
	}
}