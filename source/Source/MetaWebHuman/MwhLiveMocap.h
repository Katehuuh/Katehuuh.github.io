#pragma once

#include "CoreMinimal.h"
#include "MwhWebcam.h"

struct FReferenceSkeleton;

/**
 * Full body from the webcam (Docs/MOCAP_ROUND.md): the body tracker's points (MediaPipe's 33 body points and 21 per hand, MwhWebcam::FBodySample)
 * turned into the local rotations of the MetaHuman skeleton's bones, for AMwhLiveFace::PushLiveBodyPose.
 *
 *  - The tracker gives points, not rotations: each bone is turned from its direction in the reference pose (the rebound A pose of the body as
 *    it is) to the direction between its two points, starting from its parent's turn (the shortest turn, so a bone keeps its parent's twist);
 *    the upper arm and the thigh are then twisted about themselves so the elbow and the knee bend in the plane the points show (with a straight
 *    leg, toward the foot); the pelvis, the chest and the head are whole frames (the hips' and shoulders' lines with the trunk's up, the ears'
 *    line with the nose); the spine and the neck share the turn between them; the hand is the palm's frame (wrist, index, middle and pinky
 *    knuckles) and each finger bone points along its finger's points.
 *  - Mirror: the character moves as the visitor's reflection (the person's left hand drives the character's right), or as another person seen
 *    face to face.
 *  - The ground: the lowest foot stands on the floor. A jump is read from the picture: the feet's lowest point rising over the floor line (the
 *    lowest it was over the last two seconds), in metres by the trunk's length in the picture against its length in metres. A foot on the floor
 *    stays where it was put (the leg reaches it with the engine's two-bone IK, AnimationCore::SolveTwoBoneIK) until it lifts or drifts 20 cm.
 *  - Every part is tracked when the camera sees it, and only then (Docs/CYCLE4.md, Tracking): the head, the shoulders, the hips, each arm and
 *    each leg needs its points seen and inside the picture (a point outside it is the tracker's guess, whatever its visibility), several
 *    samples in a row to come on and three to go off. A part that goes off holds its last tracked turn for half a second, then blends to its
 *    rest (arms hanging, legs standing, the trunk upright) in 0.4 s; it never follows the tracker's guesses. Face only in the picture: the head and the neck move;
 *    the upper body: no legs.
 *  - Steadiness: a point that jumps faster than 9 m/s is held (three samples at most); the points are smoothed (One Euro, as the face's
 *    controls are) with a cutoff per joint (the trunk steadier, the hands quicker), lowered for points the tracker is unsure of; an upper arm or
 *    thigh turns from where it was the last sample (never the long way round from the reference pose: no flips), its twist moves at most 20
 *    degrees a sample, and no bone turns faster than 900 degrees a second.
 *  - Depth (the cheap way, measured against a recorded clip): an arm's direction across the picture comes from the picture's points (truer
 *    than the tracker's metric points there), its depth from the bone's length (followed over the session) against the length the picture
 *    shows; the depth's sign stays the tracker's.
 *  - Breathing: a slow breath (chest, shoulders) is added while tracking, so a still person still looks alive; the soft tissue follows it.
 */
class FMwhMocapSolver
{
public:
	/** The parts the camera can show (FResult::Parts: bit per part) */
	enum EPart : int32 { PartHead, PartShoulders, PartHips, PartArmL, PartArmR, PartLegL, PartLegR, PartNum };
	struct FResult
	{
		TArray<FName> Bones;
		TArray<FTransform> Local;
		/** The sample does not follow the last one (the first, or after a gap): shown at once */
		bool bJumped = false;
		/** It does not, but the last pose played is known: this one starts on it and the new one comes in over it (mwh.Mocap.FoundEase), so nothing jumps */
		bool bEased = false;
		/** The jump's height read from the picture, and how far the solved feet were lifted to stand on the floor (cm) */
		float AirCm = 0.f;
		float LiftCm = 0.f;
		/** Feet held where they were put (bit 0 the character's left) */
		int32 Locked = 0;
		/** Limbs seen (bit 0 left arm, 1 right arm, 2 left leg, 3 right leg) and hands with their fingers (bit 0 left, 1 right) */
		int32 Limbs = 0;
		int32 Fingers = 0;
		/** The parts tracked now (bit per EPart; the arms and legs by the character's side) and how much of each is tracked (0: its rest) */
		int32 Parts = 0;
		float Weight[PartNum] = {};
		float Ms = 0.f;

		/** As a new result, the arrays' memory kept (every field above set back) */
		void Reset()
		{
			Bones.Reset();
			Local.Reset();
			bJumped = bEased = false;
			AirCm = LiftCm = 0.f;
			Locked = Limbs = Fingers = Parts = 0;
			FMemory::Memzero(Weight);
			Ms = 0.f;
		}
	};
	/** The result Solve fills each sample (AMwhLiveFace::TickMocap's: its arrays are used again) */
	FResult Result;

	FMwhMocapSolver() { Reset(); }
	/** One sample against the body's skeleton (names and parents) and its reference pose (local transforms); false when the sample has no body or the
	 *  skeleton is not a MetaHuman body's */
	bool Solve(const MwhWebcam::FBodySample& Sample, bool bMirror, const FReferenceSkeleton& Skeleton, const TArray<FTransform>& RefLocal, FResult& Out);
	/** Forget the past samples (the next one is a new start); bKeepPose: after a gap, the parts and their held turns stay */
	void Reset(bool bKeepPose = false);

private:
	struct FFilter
	{
		FVector Value = FVector::ZeroVector;
		FVector Speed = FVector::ZeroVector;
		bool bSet = false;
		/** Samples in a row held as a jump (an outlier) */
		int32 Held = 0;
	};
	/** One Euro, the cutoff at rest scaled by CutoffScale */
	FVector Smooth(FFilter& F, const FVector& Raw, double Dt, float CutoffScale = 1.f) const;
	/** A part's state: samples seen well or badly in a row, whether it is on, and how much of it is tracked */
	struct FPartState
	{
		int32 Good = 0;
		int32 Bad = 0;
		bool bOn = false;
		float Weight = 0.f;
		/** How long it has been off, or on (s) */
		float OffFor = 0.f;
		float OnFor = 0.f;
	};

	TArray<FFilter> BodyFilters;
	TArray<FFilter> HandFilters;
	/** The head from the face's network (mwh.Mocap.HeadFromFace): its look and its ears' line, smoothed; which of the two trackers turned it last, since when (s), and the turn */
	FFilter HeadFilters[2];
	bool bHeadFromFace = false;
	float HeadSince = 0.f;
	FQuat HeadSolved = FQuat::Identity;
	FPartState Parts[PartNum];
	/** Per bone: the last tracked turn under its parent (held while its part is unseen), the last tracked turn in component space (the next
	 *  swing starts there), and the last turn played under its parent (the speed limit); empty until the first sample */
	TArray<FQuat> HeldRel;
	TArray<FQuat> LastTracked;
	TArray<FQuat> LastRel;
	/** After a gap in the samples or a Mirror click: the turns last played (as LastRel) and their lift (cm), over which the new ones come in, and how far they have (0 to 1) */
	TArray<FQuat> EaseFrom;
	float EaseLift = 0.f;
	float EaseIn = 1.f;
	float LastLift = 0.f;
	/** The arms' bone lengths (cm; [person's side][upper arm, forearm]), followed as a quantile of what the tracker gives; and the picture's scale
	 *  (cm per picture height) */
	float BoneLen[2][2] = { { 0.f, 0.f }, { 0.f, 0.f } };
	float CmPerImage = 0.f;
	/** The breath's phase (0 to 1) and its period (s, drifts) */
	double BreathPhase = 0.0;
	double BreathPeriod = 4.2;
	/** The ankles' last places (component space; for the planted feet's speed) */
	FVector LastAnkle[2] = { FVector::ZeroVector, FVector::ZeroVector };
	double LastCaptureMs = -1.0;
	bool bLastMirror = false;
	/** The feet's lowest point in the picture over the last seconds (time in ms; y 0 to 1 down, and the trunk's length in the picture then), and
	 *  since when the body has been off the floor */
	TArray<TPair<double, FVector2f>> FootHistory;
	double AirSince = -1.0;
	float AirCm = 0.f;
	/** A held foot: where (component space) and how much of it is still held after it was let go */
	bool bLocked[2] = { false, false };
	FVector LockAt[2] = { FVector::ZeroVector, FVector::ZeroVector };
	float Release[2] = { 0.f, 0.f };
	FVector ReleaseAt[2] = { FVector::ZeroVector, FVector::ZeroVector };
	/** When each hand was last seen (the sample's time, ms) and its fingers' last bends (each bone's turn under its parent's) */
	double HandSeenMs[2] = { -1.0, -1.0 };
	FQuat FingerRel[2][5][3];
	/** A sample's work arrays, made again by each Solve (kept here so their memory is used again): the reference pose in component space,
	 *  each bone's turn from it, whether the sample drives the bone, and the driven bones in the order they were set */
	TArray<FTransform> RefCS;
	TArray<FQuat> Delta;
	TArray<bool> Driven;
	TArray<int32> Order;
};
