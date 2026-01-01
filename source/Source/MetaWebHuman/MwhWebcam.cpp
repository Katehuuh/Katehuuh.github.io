#include "MwhWebcam.h"

#include "HAL/IConsoleManager.h"
#include "Misc/App.h"
#include "MwhAnimTypes.h"
#include "MwhPage.h"
#include "UObject/Package.h"
#include <atomic>

#if PLATFORM_WASM
#include <emscripten/em_asm.h>
#endif

#define LOCTEXT_NAMESPACE "MwhWebcam"

namespace MwhWebcam
{
	namespace
	{
		// The memory the page's module writes (Web/mwh-webcam.mjs, the layout in its header): words of 32 bits, the controls from word 64, the
		// control names from byte 2048; Full body's block from word 4096
		constexpr int32 BoxBytes = 32768;
		constexpr int32 WordState = 0, WordError = 1, WordPercent = 2, WordFrame = 3, WordNamesLen = 4, WordConfidence = 6, WordSolveMs = 7,
			WordLatencyMs = 8, WordFps = 9, WordWrittenAt = 12, WordCalibration = 14, WordValues = 64;
		constexpr int32 NamesAt = 2048;
		constexpr int32 BodyWord = 4096;
		constexpr int32 BodySeq = 0, BodyState = 1, BodyError = 2, BodyPercent = 3, BodyFrames = 4, BodyFps = 5, BodyLatency = 6, BodyPoseMs = 7, BodyHandsMs = 8,
			BodyHands = 9, BodyAspect = 10, BodyFound = 11, BodyCap = 12, BodyWorld = 16, BodyImage = 148, BodyHandWorld = 280, BodyHandImage = 406, BodyTurn = 532, BodyEnd = 536;
		static_assert((BodyWord + BodyEnd) * 4 <= BoxBytes, "the body's block fits the box");
		// the body and hands tracked with the face (on: the webcam tracks everything it sees; off only for a test, mwh.webcam body 0), and the parts
		// the game follows now (FMwhMocapSolver::EPart bits)
		bool GBody = true;
		int32 GBodyParts = 0;
		int32 GBodyTaken = -1;
		alignas(16) uint8 GBox[BoxBytes];
		bool bStarted = false;
		// the brow boost, in thousandths (1000 = Epic's solver output); read from the browser's storage the first time it is asked for
		const TCHAR* BrowBoostKey = TEXT("mwh.webcam.browboost");
		int32 GBrowBoostMilli = -1;
		// Mirror and the self-view, as the visitor last left them (the browser's storage; both on the first time)
		const TCHAR* MirrorKey = TEXT("mwh.webcam.mirror");
		const TCHAR* PreviewKey = TEXT("mwh.webcam.preview");
		int32 GMirror = -1;
		int32 GPreview = -1;
		/** A switch kept in the browser's storage (on unless stored off), read from there the first time it is asked for */
		bool StoredSwitch(int32& Cached, const TCHAR* Key)
		{
			if (Cached < 0)
			{
				Cached = MwhPage::StoredInt(Key, 1) != 0 ? 1 : 0;
			}
			return Cached != 0;
		}
		bool WantsMirror()
		{
			return StoredSwitch(GMirror, MirrorKey);
		}
		bool WantsPreview()
		{
			return StoredSwitch(GPreview, PreviewKey);
		}
		// The downloads' sizes, from the page (measured by the publish; read once)
		int32 FaceMegabytes()
		{
			static const int32 Mb = MwhPage::LinkMegabytes(TEXT("ue-mwh-webcam-face"));
			return Mb;
		}
		int32 BodyMegabytes()
		{
			static const int32 Mb = MwhPage::LinkMegabytes(TEXT("ue-mwh-webcam-body"));
			return Mb;
		}

		/** Word Index of the box (the page writes it with Atomics) */
		std::atomic<int32>& BoxWord(int32 Index)
		{
			return reinterpret_cast<std::atomic<int32>*>(GBox)[Index];
		}
		int32 LoadWord(int32 Index)
		{
			return BoxWord(Index).load(std::memory_order_relaxed);
		}
		float LoadFloat(int32 Index)
		{
			const int32 Bits = LoadWord(Index);
			float Out;
			FMemory::Memcpy(&Out, &Bits, sizeof(float));
			return Out;
		}

		bool IsSolvingState(EState State)
		{
			return State == EState::Calibrating || State == EState::Live || State == EState::NoFace || State == EState::TooFar;
		}

		/** The assets' folder as a page address (loose staged files under Content/MwhWebcam, read after the visitor chose the webcam) */
		FString AssetsPath()
		{
			return FString(FApp::GetProjectName()) + TEXT("/Content/MwhWebcam/");
		}

		TAutoConsoleVariable<float> CVarWebcamFaceDelay(TEXT("mwh.Webcam.FaceDelay"), 1.25f,
			TEXT("The webcam's face plays this many camera frames behind the newest solved one, blended between the two around that time, as its body does: the "
				"mouth and the eyes move at the game's rate; 0: each solved frame as it comes, held until the next (before)."));

		TArray<FName> GNames;
		/** The face the game plays: two clips taking turns, one written each tick (the face's evaluation reads the other on a worker at that moment:
		 *  it ticks before the actor that calls here, MwhLiveBody.cpp) */
		TObjectPtr<UMwhFaceClip> GClips[2];
		int32 GFlip = 0;
		int32 GSeenFrame = -1;
		const UMwhFaceClip* GCurrent = nullptr;
		bool GFrozen = false;
		float GApplyMs = 0.f;
		/** The last solved frames taken, oldest first (the camera frame's time in seconds of the page's clock, the controls); the game's clock less the
		 *  page's, and the time between the frames, both smoothed (as AMwhLiveFace::PushLiveBodyPose keeps the body's) */
		struct FFaceFrame
		{
			double Time = 0.0;
			TArray<float> Values;
		};
		FFaceFrame GFaceFrames[4];
		int32 GFaceCount = 0;
		double GFaceClock = 0.0;
		double GFaceInterval = 0.0;

		/** The newest solved frame out of the box */
		void TakeFaceFrame()
		{
			constexpr int32 Most = UE_ARRAY_COUNT(GFaceFrames);
			// (the solver's write time is in the page's clock, as MwhPage::EpochMs; the camera frame's, its latency before)
			double WrittenAt;
			FMemory::Memcpy(&WrittenAt, GBox + WordWrittenAt * 4, sizeof(double));
			const double Time = (WrittenAt - double(LoadFloat(WordLatencyMs))) / 1000.0;
			const double Now = FApp::GetCurrentTime();
			// (a frame read while the page wrote the next one had the next one's time: this reading takes its place)
			while (GFaceCount > 0 && Time <= GFaceFrames[GFaceCount - 1].Time)
			{
				--GFaceCount;
			}
			if (GFaceCount == 0)
			{
				GFaceClock = Now - Time;
				GFaceInterval = 0.0;
			}
			else
			{
				FFaceFrame& Last = GFaceFrames[GFaceCount - 1];
				double Interval = Time - Last.Time;
				if (GFaceInterval > 0.0 && Interval > 4.0 * GFaceInterval)
				{
					// (a gap, as while a shape tool holds the neutral face: the last face was held through it. It counts as four frames in the camera's pace:
					// one gap hardly changes that, and a camera that is slower than its first two frames said is followed within a few)
					Interval = 4.0 * GFaceInterval;
					if (GFaceCount > 1)
					{
						Swap(GFaceFrames[0], Last);
					}
					GFaceFrames[0].Time = Time - GFaceInterval;
					GFaceCount = 1;
				}
				GFaceClock += 0.05 * ((Now - Time) - GFaceClock);
				GFaceInterval = GFaceInterval > 0.0 ? GFaceInterval + 0.2 * (Interval - GFaceInterval) : Interval;
			}
			if (GFaceCount == Most)
			{
				// (the oldest goes, its memory is the newest's)
				for (int32 I = 0; I + 1 < Most; ++I)
				{
					Swap(GFaceFrames[I], GFaceFrames[I + 1]);
				}
				--GFaceCount;
			}
			FFaceFrame& Newest = GFaceFrames[GFaceCount++];
			Newest.Time = Time;
			Newest.Values.SetNumUninitialized(GNames.Num());
			for (int32 I = 0; I < GNames.Num(); ++I)
			{
				const float V = LoadFloat(WordValues + I);
				// (a value that is no number is the control's rest: FMath::Clamp would make a NaN the top of the range)
				Newest.Values[I] = FMath::IsFinite(V) ? FMath::Clamp(V, 0.f, 1.f) : 0.f;
			}
			// how long the controls waited in memory for this tick
			if (WrittenAt > 0.0)
			{
				GApplyMs = float(FMath::Max(0.0, MwhPage::EpochMs() - WrittenAt));
			}
		}

		/** The next clip's one frame: the face Delay camera frames behind the newest (0: the newest) */
		void PlayFace(float Delay)
		{
			if (GFaceCount == 0)
			{
				return;
			}
			GFlip ^= 1;
			if (!GClips[GFlip])
			{
				GClips[GFlip] = NewObject<UMwhFaceClip>(GetTransientPackage());
				GClips[GFlip]->AddToRoot();
				GClips[GFlip]->Source = TEXT("webcam");
				GClips[GFlip]->FrameRate = 30.f;
				GClips[GFlip]->NumFrames = 1;
				GClips[GFlip]->Curves = GNames;
				GClips[GFlip]->Values.SetNumZeroed(GNames.Num());
			}
			UMwhFaceClip* Clip = GClips[GFlip];
			int32 First = GFaceCount - 1;
			float Alpha = 0.f;
			if (Delay > 0.f && GFaceCount > 1)
			{
				const double Play = FApp::GetCurrentTime() - GFaceClock - double(Delay) * GFaceInterval;
				First = 0;
				while (First + 2 < GFaceCount && GFaceFrames[First + 1].Time <= Play)
				{
					++First;
				}
				const double From = GFaceFrames[First].Time, To = GFaceFrames[First + 1].Time;
				Alpha = To > From ? float(FMath::Clamp((Play - From) / (To - From), 0.0, 1.0)) : 1.f;
			}
			const TArray<float>& A = GFaceFrames[First].Values;
			const TArray<float>& B = GFaceFrames[FMath::Min(First + 1, GFaceCount - 1)].Values;
			for (int32 I = 0; I < Clip->Values.Num(); ++I)
			{
				Clip->Values[I] = uint16(FMath::Lerp(A[I], B[I], Alpha) * 65535.f + 0.5f);
			}
			GCurrent = Clip;
		}
	}

	bool IsAvailable()
	{
#if PLATFORM_WASM
		return true;
#else
		return false;
#endif
	}

	void Start()
	{
#if PLATFORM_WASM
		const EState Now = EState(LoadWord(WordState));
		if (bStarted && Now != EState::Off && Now != EState::Error)
		{
			return;
		}
		bStarted = true;
		GSeenFrame = -1;
		GFaceCount = 0;
		// (on from the click, not from the page's module being there: the button turns to Stop at once, and a second click is a Stop)
		BoxWord(WordError).store(int32(EError::None));
		BoxWord(WordState).store(int32(EState::Asking));
		// (the page reads the path after this call has returned: it must stay in memory, not in a temporary)
		static ANSICHAR GPathUtf8[256];
		FCStringAnsi::Strncpy(GPathUtf8, TCHAR_TO_UTF8(*AssetsPath()), UE_ARRAY_COUNT(GPathUtf8));
		// window.mwhCamWant is what the visitor wants now (on or off, Mirror and the rest), written by every call here also while the module is still
		// on its way: when it is there, it starts only a webcam that is still wanted, as it is wanted then. The module is asked for and made once; one
		// that did not come is asked for under another address the next time (a browser may keep the failure for the address)
		MAIN_THREAD_ASYNC_EM_ASM({
			(function(box, path, mirror, preview, brow, body) {
				var base = new URL(UTF8ToString(path), document.baseURI).href;
				window.mwhCamWant = { on: true, mirror: mirror !== 0, preview: preview !== 0, brow: brow, body: body !== 0 };
				function go() {
					var want = window.mwhCamWant;
					var cam = window.mwhCam;
					if (!want.on) { return; }
					cam.setMirror(want.mirror); cam.setPreview(want.preview); cam.setBrowBoost(want.brow); cam.setBody(want.body); cam.start();
				}
				if (window.mwhCam) { go(); return; }
				if (window.mwhCamLoad) { return; }
				var tries = window.mwhCamTries || 0;
				window.mwhCamLoad = import(base + 'mwh-webcam.mjs' + (tries > 0 ? '?try=' + tries : "")).then(function(m) {
					window.mwhCam = m.create({ box: box, base: base, mirror: mirror !== 0, preview: preview !== 0, body: body !== 0,
						mem: function() { return { i32: HEAP32, f32: HEAPF32, u8: HEAPU8 }; } });
					go();
				}).then(null, function(e) {
					console.error("mwh webcam: the script did not load", e);
					window.mwhCamLoad = null;
					window.mwhCamTries = tries + 1;
					if (!window.mwhCamWant.on) { return; }
					Atomics.store(HEAP32, box / 4 + 1, 7);
					Atomics.store(HEAP32, box / 4, 7);
				});
			})($0, $1, $2, $3, $4, $5);
		}, double(UPTRINT(GBox)), GPathUtf8, WantsMirror() ? 1 : 0, WantsPreview() ? 1 : 0, double(GetBrowBoost()), GBody ? 1 : 0);
#else
		BoxWord(WordError).store(int32(EError::Unsupported));
		BoxWord(WordState).store(int32(EState::Error));
#endif
	}

	void Stop()
	{
#if PLATFORM_WASM
		if (!bStarted)
		{
			return;
		}
		BoxWord(WordState).store(int32(EState::Off));
		MAIN_THREAD_ASYNC_EM_ASM({ if (window.mwhCamWant) { window.mwhCamWant.on = false; } if (window.mwhCam) { window.mwhCam.stop(); } });
#endif
		bStarted = false;
		GCurrent = nullptr;
		GFrozen = false;
	}

	void CaptureNeutral()
	{
#if PLATFORM_WASM
		MAIN_THREAD_ASYNC_EM_ASM({ if (window.mwhCam) { window.mwhCam.captureNeutral(); } });
#endif
	}

	void SetMirror(bool bMirror)
	{
		GMirror = bMirror ? 1 : 0;
		MwhPage::StoreInt(MirrorKey, GMirror);
#if PLATFORM_WASM
		MAIN_THREAD_ASYNC_EM_ASM({ if (window.mwhCamWant) { window.mwhCamWant.mirror = $0 !== 0; } if (window.mwhCam) { window.mwhCam.setMirror($0 !== 0); } }, bMirror ? 1 : 0);
#endif
	}

	bool GetMirror()
	{
		return WantsMirror();
	}

	void SetBrowBoost(float Boost)
	{
		GBrowBoostMilli = FMath::Clamp(FMath::RoundToInt(Boost * 1000.f), 1000, 2000);
		MwhPage::StoreInt(BrowBoostKey, GBrowBoostMilli);
#if PLATFORM_WASM
		MAIN_THREAD_ASYNC_EM_ASM({ if (window.mwhCamWant) { window.mwhCamWant.brow = $0; } if (window.mwhCam) { window.mwhCam.setBrowBoost($0); } }, double(GBrowBoostMilli) / 1000.0);
#endif
	}

	float GetBrowBoost()
	{
		if (GBrowBoostMilli < 0)
		{
			GBrowBoostMilli = FMath::Clamp(MwhPage::StoredInt(BrowBoostKey, 1000), 1000, 2000);
		}
		return float(GBrowBoostMilli) / 1000.f;
	}

	void SetPreview(bool bPreview)
	{
		GPreview = bPreview ? 1 : 0;
		MwhPage::StoreInt(PreviewKey, GPreview);
#if PLATFORM_WASM
		MAIN_THREAD_ASYNC_EM_ASM({ if (window.mwhCamWant) { window.mwhCamWant.preview = $0 !== 0; } if (window.mwhCam) { window.mwhCam.setPreview($0 !== 0); } }, bPreview ? 1 : 0);
#endif
	}

	bool GetPreview()
	{
		return WantsPreview();
	}

	FStatus GetStatus()
	{
		FStatus S;
		S.State = EState(LoadWord(WordState));
		S.Error = EError(LoadWord(WordError));
		if (!bStarted && S.State != EState::Error)
		{
			// the visitor turned it off (or never turned it on): a frame the page was still solving as it stopped does not make it live
			S.State = EState::Off;
			S.Error = EError::None;
		}
		S.Percent = LoadWord(WordPercent);
		S.CalibrationPercent = LoadWord(WordCalibration);
		S.Frames = LoadWord(WordFrame);
		S.Confidence = LoadFloat(WordConfidence);
		S.SolveMs = LoadFloat(WordSolveMs);
		S.LatencyMs = LoadFloat(WordLatencyMs);
		S.Fps = LoadFloat(WordFps);
		S.ApplyMs = GApplyMs;
		return S;
	}

	bool IsOn()
	{
		const EState State = EState(LoadWord(WordState));
		return bStarted && State != EState::Off && State != EState::Error;
	}

	FText Describe(const FStatus& S)
	{
		switch (S.State)
		{
		case EState::Off:
			return S.Error == EError::Hidden ? LOCTEXT("Hidden", "The camera was turned off because this tab was hidden. Start it again to continue.") : FText::GetEmpty();
		case EState::Asking:
			return LOCTEXT("Asking", "Waiting for the camera. Allow it in the browser's prompt.");
		case EState::Loading:
			return FaceMegabytes() > 0
				? FText::Format(LOCTEXT("LoadingSize", "Loading the face solver ({1} MB, again next visit unless you keep downloaded data)... {0}%"), FText::AsNumber(S.Percent), FText::AsNumber(FaceMegabytes()))
				: FText::Format(LOCTEXT("Loading", "Loading the face solver (again next visit unless you keep downloaded data)... {0}%"), FText::AsNumber(S.Percent));
		case EState::Calibrating:
			return FText::Format(LOCTEXT("Calibrating", "Relax your face and look at the camera: taking the neutral face... {0}%"), FText::AsNumber(S.CalibrationPercent));
		case EState::Live:
			return LOCTEXT("Live", "OK");
		case EState::NoFace:
			return LOCTEXT("NoFace", "No face found. Face the camera, with light on your face.");
		case EState::TooFar:
			// (with the body tracked the visitor may stand back on purpose: the body line below says what it follows, this one only what the face does)
			return IsBodyTracking() ? LOCTEXT("TooFarBody", "Face: too small at this distance for expressions; the head follows the body.")
				: LOCTEXT("TooFar", "Too far from the camera. Move closer.");
		case EState::Error:
			switch (S.Error)
			{
			case EError::NoCamera:
				return LOCTEXT("NoCamera", "No camera was found. Plug one in and try again.");
			case EError::Denied:
				return LOCTEXT("Denied", "The camera is blocked. Allow it in the browser's address bar, then try again.");
			case EError::Busy:
				return LOCTEXT("Busy", "The camera could not be opened. Another program may be using it.");
			case EError::NoWebGpu:
				return LOCTEXT("NoWebGpu", "The webcam needs WebGPU, which this browser does not offer.");
			case EError::NoShaderF16:
				return LOCTEXT("NoShaderF16", "This graphics card's WebGPU has no 16-bit shader support (shader-f16), which the face solver needs.");
			case EError::Insecure:
				return LOCTEXT("Insecure", "The camera needs a secure page (https).");
			case EError::Assets:
				return LOCTEXT("Assets", "The face solver could not be loaded. Check the connection and try again.");
			case EError::Unsupported:
				return LOCTEXT("Unsupported", "The webcam works in the browser only.");
			case EError::Lost:
				return LOCTEXT("Lost", "The camera stopped sending pictures (it was unplugged, or another program took it). Start it again.");
			default:
				return LOCTEXT("RunFailed", "The face solver stopped. Try again.");
			}
		default:
			return FText::GetEmpty();
		}
	}

	FString StatusLine()
	{
		const FStatus S = GetStatus();
		const FBodyStatus B = GetBodyStatus();
		return FString::Printf(TEXT("UE_RUN MWH_WEBCAM state=%d error=%d percent=%d frames=%d confidence=%.2f solve_ms=%.1f latency_ms=%.1f solver_fps=%.1f apply_ms=%.1f raw_state=%d ")
			TEXT("body=%d body_state=%d body_error=%d body_percent=%d body_frames=%d body_fps=%.1f body_latency_ms=%.1f pose_ms=%.1f hands_ms=%.1f hands=%d"),
			int32(S.State), int32(S.Error), S.Percent, S.Frames, S.Confidence, S.SolveMs, S.LatencyMs, S.Fps, S.ApplyMs, LoadWord(WordState),
			GBody ? 1 : 0, int32(B.State), int32(B.Error), B.Percent, B.Frames, B.Fps, B.LatencyMs, B.PoseMs, B.HandsMs, B.Hands);
	}

	int32 Freeze()
	{
		GFrozen = GCurrent != nullptr;
		if (GFrozen)
		{
			PlayFace(0.f);
		}
		return GSeenFrame;
	}

	void Unfreeze()
	{
		GFrozen = false;
	}

	const UMwhFaceClip* UpdateLiveClip()
	{
		const FStatus S = GetStatus();
		if (!bStarted || !IsSolvingState(S.State) || S.Frames <= 0)
		{
			GCurrent = nullptr;
			return nullptr;
		}
		if (GNames.IsEmpty())
		{
			const int32 Len = LoadWord(WordNamesLen);
			if (Len <= 0 || Len >= BoxBytes - NamesAt)
			{
				return GCurrent;
			}
			TArray<FString> Lines;
			FString(FUTF8ToTCHAR(reinterpret_cast<const ANSICHAR*>(GBox + NamesAt), Len).Get()).ParseIntoArrayLines(Lines);
			for (const FString& Line : Lines)
			{
				GNames.Add(FName(*Line));
			}
		}
		if (GFrozen)
		{
			return GCurrent;
		}
		if (S.Frames != GSeenFrame)
		{
			GSeenFrame = S.Frames;
			TakeFaceFrame();
		}
		PlayFace(CVarWebcamFaceDelay.GetValueOnGameThread());
		return GCurrent;
	}

	void SetBodyParts(int32 Parts)
	{
		GBodyParts = Parts;
	}

	void SetBody(bool bFullBody)
	{
		GBody = bFullBody;
		GBodyTaken = -1;
#if PLATFORM_WASM
		MAIN_THREAD_ASYNC_EM_ASM({ if (window.mwhCamWant) { window.mwhCamWant.body = $0 !== 0; } if (window.mwhCam) { window.mwhCam.setBody($0 !== 0); } }, bFullBody ? 1 : 0);
#endif
	}

	bool GetBody()
	{
		return GBody;
	}

	FBodyStatus GetBodyStatus()
	{
		FBodyStatus B;
		if (!bStarted || !GBody)
		{
			return B;
		}
		B.State = EBodyState(LoadWord(BodyWord + BodyState));
		B.Error = EError(LoadWord(BodyWord + BodyError));
		B.Percent = LoadWord(BodyWord + BodyPercent);
		B.Frames = LoadWord(BodyWord + BodyFrames);
		B.Fps = LoadFloat(BodyWord + BodyFps);
		B.LatencyMs = LoadFloat(BodyWord + BodyLatency);
		B.PoseMs = LoadFloat(BodyWord + BodyPoseMs);
		B.HandsMs = LoadFloat(BodyWord + BodyHandsMs);
		B.Hands = LoadWord(BodyWord + BodyHands);
		return B;
	}

	bool IsBodyTracking()
	{
		const EBodyState State = GetBodyStatus().State;
		return State == EBodyState::Loading || State == EBodyState::Live || State == EBodyState::NoBody;
	}

	int32 DownloadMegabytes()
	{
		return FaceMegabytes() > 0 ? FaceMegabytes() + BodyMegabytes() : 0;
	}

	FText DescribeBody(const FBodyStatus& B)
	{
		switch (B.State)
		{
		case EBodyState::Loading:
			return BodyMegabytes() > 0
				? FText::Format(LOCTEXT("BodyLoadingSize", "Body: loading the body and hand trackers ({1} MB)... {0}%"), FText::AsNumber(B.Percent), FText::AsNumber(BodyMegabytes()))
				: FText::Format(LOCTEXT("BodyLoading", "Body: loading the body and hand trackers... {0}%"), FText::AsNumber(B.Percent));
		case EBodyState::Live:
		{
			// (the parts the game follows: FMwhMocapSolver::EPart bits; the rest stands at ease. The panel asks for the line each frame: it is
			// made again only when what it says changes)
			const int32 P = GBodyParts;
			const int32 RoundFps = FMath::RoundToInt(B.Fps);
			const int64 Key = int64(P) | (int64(B.Hands) << 16) | (int64(RoundFps) << 32);
			static FText LiveLine;
			static int64 LiveKey = -1;
			if (Key == LiveKey)
			{
				return LiveLine;
			}
			LiveKey = Key;
			TArray<FText> Seen;
			const auto Count = [P](int32 Bits) { return ((P & Bits) ? 1 : 0) + ((P & (Bits << 1)) ? 1 : 0); };
			if (P & 1) Seen.Add(LOCTEXT("BodyPartHead", "head"));
			if (P & 2) Seen.Add(LOCTEXT("BodyPartShoulders", "shoulders"));
			if (const int32 N = Count(8)) Seen.Add(N == 2 ? LOCTEXT("BodyPartArms", "both arms") : LOCTEXT("BodyPartArm", "one arm"));
			if (B.Hands != 0 && Count(8) > 0) Seen.Add(B.Hands == 3 ? LOCTEXT("BodyPartHands", "both hands") : LOCTEXT("BodyPartHand", "one hand"));
			if (P & 4) Seen.Add(LOCTEXT("BodyPartHips", "hips"));
			if (const int32 N = Count(32)) Seen.Add(N == 2 ? LOCTEXT("BodyPartLegs", "both legs") : LOCTEXT("BodyPartLeg", "one leg"));
			LiveLine = FText::Format(LOCTEXT("BodyLive", "Body: OK   {0} fps, follows: {1}"), FText::AsNumber(RoundFps),
				Seen.IsEmpty() ? LOCTEXT("BodyPartNone", "nothing yet") : FText::Join(FText::FromString(TEXT(", ")), Seen));
			return LiveLine;
		}
		case EBodyState::NoBody:
			return LOCTEXT("BodyNone", "Body: not found (the body plays its animation). Show your head and shoulders to the camera; step back to show your arms and legs.");
		case EBodyState::Error:
			return B.Error == EError::Assets ? LOCTEXT("BodyAssets", "Body: the trackers could not be loaded (the face still works). Check the connection and start the webcam again.")
				: LOCTEXT("BodyFailed", "Body: the tracker stopped (the face still works). Start the webcam again.");
		default:
			return FText::GetEmpty();
		}
	}

	bool TakeBodySample(FBodySample& Out)
	{
		if (!bStarted || !GBody)
		{
			return false;
		}
		// (a copy between two equal even counts: the page's main thread writes while the game reads)
		alignas(16) float Copy[BodyEnd];
		bool bWhole = false;
		for (int32 Try = 0; Try < 4 && !bWhole; ++Try)
		{
			const int32 Before = BoxWord(BodyWord + BodySeq).load(std::memory_order_acquire);
			if (Before & 1)
			{
				continue;
			}
			FMemory::Memcpy(Copy, GBox + BodyWord * 4, sizeof(Copy));
			std::atomic_thread_fence(std::memory_order_acquire);
			bWhole = BoxWord(BodyWord + BodySeq).load(std::memory_order_relaxed) == Before;
		}
		if (!bWhole)
		{
			return false;
		}
		const auto Word = [&Copy](int32 Index) { int32 V; FMemory::Memcpy(&V, Copy + Index, 4); return V; };
		const int32 Frame = Word(BodyFrames);
		if (Frame == GBodyTaken || Frame <= 0)
		{
			return false;
		}
		GBodyTaken = Frame;
		Out.Frame = Frame;
		Out.bFound = Word(BodyFound) != 0;
		FMemory::Memcpy(&Out.CaptureMs, Copy + BodyCap, sizeof(double));
		Out.Aspect = Copy[BodyAspect] > 0.f ? Copy[BodyAspect] : 16.f / 9.f;
		for (int32 P = 0; P < 33; ++P)
		{
			Out.World[P] = FVector4f(Copy[BodyWorld + P * 4], Copy[BodyWorld + P * 4 + 1], Copy[BodyWorld + P * 4 + 2], Copy[BodyWorld + P * 4 + 3]);
			Out.Image[P] = FVector4f(Copy[BodyImage + P * 4], Copy[BodyImage + P * 4 + 1], Copy[BodyImage + P * 4 + 2], Copy[BodyImage + P * 4 + 3]);
		}
		Out.bHeadTurn = Copy[BodyTurn] > 0.5f;
		Out.HeadTurn = FVector3f(Copy[BodyTurn + 1], Copy[BodyTurn + 2], Copy[BodyTurn + 3]);
		const int32 Hands = Word(BodyHands);
		for (int32 Side = 0; Side < 2; ++Side)
		{
			Out.bHand[Side] = ((Hands >> Side) & 1) != 0;
			for (int32 P = 0; P < 21; ++P)
			{
				const int32 At = (Side * 21 + P) * 3;
				Out.HandWorld[Side][P] = FVector3f(Copy[BodyHandWorld + At], Copy[BodyHandWorld + At + 1], Copy[BodyHandWorld + At + 2]);
				Out.HandImage[Side][P] = FVector3f(Copy[BodyHandImage + At], Copy[BodyHandImage + At + 1], Copy[BodyHandImage + At + 2]);
			}
		}
		return true;
	}
}

#undef LOCTEXT_NAMESPACE
