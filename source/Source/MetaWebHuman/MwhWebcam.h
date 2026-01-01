#pragma once

#include "CoreMinimal.h"

class UMwhFaceClip;

/**
 * The Rig & Animate panel's Webcam (Docs/WEBCAM_ROUND.md): the visitor's camera drives the character's face like a mirror. Epic's MetaHuman
 * Animator realtime face solver runs in the page (Web/mwh-webcam.mjs: onnxruntime-web on WebGPU), loaded only when the webcam is turned on,
 * and writes the 251 raw rig controls (CTRL_expressions_*) to memory shared with the game; the game reads them each frame as a one-frame face
 * clip, the same controls a face clip of the library drives. The body and the hands are tracked beside it (below). The camera's pictures stay in the page.
 * Natively there is no page and nothing to read: IsAvailable is false.
 */
namespace MwhWebcam
{
	enum class EState : int32 { Off, Asking, Loading, Calibrating, Live, NoFace, TooFar, Error };
	/** (Hidden: the camera was turned off because the tab stayed hidden; the state is Off then) */
	enum class EError : int32 { None, NoCamera, Denied, Busy, NoWebGpu, NoShaderF16, Insecure, Assets, Run, Unsupported, Hidden, Lost };

	struct FStatus
	{
		EState State = EState::Off;
		EError Error = EError::None;
		/** Loading the solver, 0 to 100; the neutral face being taken, 0 to 100 */
		int32 Percent = 0;
		int32 CalibrationPercent = 0;
		/** Frames solved since the webcam was turned on */
		int32 Frames = 0;
		/** The solver's confidence that a face is tracked (0 to 1), the time from a camera frame's arrival to its controls in memory (ms),
		 *  from the frame's decode to them (ms), and how many frames per second the solver gives */
		float Confidence = 0.f;
		float SolveMs = 0.f;
		float LatencyMs = 0.f;
		float Fps = 0.f;
		/** The time from the solver writing a frame's controls to the game taking them (ms, the last frame taken) */
		float ApplyMs = 0.f;
	};

	/** Whether this is a browser page that can run the webcam (the module is a page script) */
	bool IsAvailable();
	/** Turns the camera and the solver on (the browser asks the visitor for the camera); a no-op when it is already on */
	void Start();
	/** Turns them off: the camera is released, the face goes back to its clip or the neutral pose */
	void Stop();
	/** The face as it is now becomes the neutral face (Epic's Capture Neutral Head Pose) */
	void CaptureNeutral();
	/** The picture mirrored (the default: the character moves as the visitor's reflection) or not (as Epic's Live Link) */
	void SetMirror(bool bMirror);
	bool GetMirror();
	/** Brow boost, 1 to 2 (default 1: the solver's output as Epic's, for parity): scales the four brow-raise controls (CTRL_expressions_browRaiseIn/OuterL/R)
	 *  after the calibration and the smoothing, clamped to 1. Kept in the browser's storage like the skin detail choice. */
	void SetBrowBoost(float Boost);
	float GetBrowBoost();
	/** The self-view (a small picture of the camera on the page, shown only to the visitor; on by default) */
	void SetPreview(bool bPreview);
	bool GetPreview();
	bool IsOn();
	FStatus GetStatus();
	/** The panel's line for a status (empty when off) */
	FText Describe(const FStatus& Status);
	/** Holds the face at the camera's latest frame (a test takes its picture then): the frame's number in the solver's count; Unfreeze lets the camera drive again */
	int32 Freeze();
	void Unfreeze();
	/** A test line (UE_RUN MWH_WEBCAM ...) with the status */
	FString StatusLine();

	/**
	 * The camera's controls as a one-frame face clip (the control names of Epic's solver, values 0 to 1): between the last solved frames, a camera frame and
	 * a quarter behind the newest (mwh.Webcam.FaceDelay), written by every call into one of two clips in turn; null when no controls are being solved (the webcam
	 * is off, loading or failed). Game thread, once per tick.
	 */
	const UMwhFaceClip* UpdateLiveClip();

	/**
	 * The body (Docs/MOCAP_ROUND.md, Docs/CYCLE4.md Tracking): beside the face's solver, the page tracks the body and the hands (Google's MediaPipe
	 * Pose Landmarker and Hand Landmarker, on the CPU in two workers), fetched once a visit when the camera starts. Always with the face (one mode:
	 * the game follows each part the camera sees, MwhLiveMocap.h); SetBody(false) is a test switch (mwh.webcam body 0).
	 */
	enum class EBodyState : int32 { Off, Loading, Live, NoBody, Error };
	struct FBodyStatus
	{
		EBodyState State = EBodyState::Off;
		EError Error = EError::None;
		int32 Percent = 0;
		/** Samples written since the body's tracker started */
		int32 Frames = 0;
		/** Samples per second, the time from a camera frame's arrival to its body in memory (ms), the pose and hand trackers' time (ms) */
		float Fps = 0.f;
		float LatencyMs = 0.f;
		float PoseMs = 0.f;
		float HandsMs = 0.f;
		/** The hands found in the last sample (bit 0 the person's left, bit 1 the right) */
		int32 Hands = 0;
	};
	/** One sample of the body tracker, as the page wrote it */
	struct FBodySample
	{
		int32 Frame = 0;
		bool bFound = false;
		/** The camera frame's arrival (ms since the epoch: the page's clock, as MwhPage::EpochMs) */
		double CaptureMs = 0.0;
		/** The picture's width over its height */
		float Aspect = 16.f / 9.f;
		/** The body's 33 points in MediaPipe's order: metres about the hips' middle, x to the picture's right, y down, z away from the camera; W the visibility (0 to 1) */
		FVector4f World[33];
		/** The same points in the picture: x and y from 0 to 1 (y down), z, W the visibility */
		FVector4f Image[33];
		/** Each hand's 21 points (the person's left hand first): metres about the hand's middle, the camera's axes; and in the picture (x, y 0 to 1) */
		FVector3f HandWorld[2][21];
		FVector3f HandImage[2][21];
		bool bHand[2] = { false, false };
		/** The head's turn as the face's network sees it (seen: bHeadTurn), over the relaxed face's: degrees in the picture, yaw to its right, pitch down, roll with its right side down */
		bool bHeadTurn = false;
		FVector3f HeadTurn = FVector3f::ZeroVector;
	};
	void SetBody(bool bFullBody);
	bool GetBody();
	/** The parts the game follows now (FMwhMocapSolver::EPart bits), for the body's line */
	void SetBodyParts(int32 Parts);
	FBodyStatus GetBodyStatus();
	/** The body's tracker is loading or running: a face too small to solve is then expected (the visitor may stand back for the body), not a fault */
	bool IsBodyTracking();
	/** The panel's line for the body (empty when it is off) */
	FText DescribeBody(const FBodyStatus& Status);
	/** What the start downloads (the face's networks and the body's, as this build's publish stores them): MB, 0 where the page does not say */
	int32 DownloadMegabytes();
	/** The tracker's newest sample, when it is newer than the last one taken (a whole copy: the page writes under a sequence count). Game thread */
	bool TakeBodySample(FBodySample& Out);
}
