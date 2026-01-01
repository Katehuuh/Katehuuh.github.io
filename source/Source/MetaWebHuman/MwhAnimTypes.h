#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "MwhAnimTypes.generated.h"

class UAnimSequence;

/**
 * A face animation as RigLogic reads it: the rig's control curves (CTRL_expressions_*) sampled at the clip's frame rate.
 * The Creator plays its template face animations on its body skeleton, so only their curves reach the face (its post-process
 * feeds them to RigLogic); this is exactly that part of a template face clip, without its baked facial bone tracks.
 * Values are quantized to 16 bits over [0, 1], the range RigLogic clamps its raw controls to.
 */
UCLASS()
class METAWEBHUMAN_API UMwhFaceClip : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, Category = "Face clip")
	FString Source;

	UPROPERTY(VisibleAnywhere, Category = "Face clip")
	float FrameRate = 30.f;

	UPROPERTY(VisibleAnywhere, Category = "Face clip")
	int32 NumFrames = 0;

	UPROPERTY(VisibleAnywhere, Category = "Face clip")
	TArray<FName> Curves;

	/** Frame-major: Values[Frame * Curves.Num() + Curve] = value * 65535 */
	UPROPERTY()
	TArray<uint16> Values;

	float GetLength() const { return NumFrames > 1 ? float(NumFrames - 1) / FrameRate : 0.f; }

	/** Every curve's value at a time (linear between frames; looping wraps, otherwise holds the ends) */
	void Evaluate(double Time, bool bLoop, TArray<float>& OutValues) const;

	/** The time of the clip's strongest frame (the largest sum of its control values): an expression at its height */
	float GetPeakTime() const;

private:
	/** A value for every curve at every frame */
	bool HasValues() const { return NumFrames > 0 && !Curves.IsEmpty() && Values.Num() == NumFrames * Curves.Num(); }
};

/** One entry of the animation preview: a Creator template animation (a face clip, a body clip, or both, played together) */
USTRUCT()
struct FMwhAnimClip
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Animation")
	FString Name;

	/** The Creator's template table row (Idle, AngerA, AngerPose, ...) */
	UPROPERTY(VisibleAnywhere, Category = "Animation")
	FString Row;

	/** Expressions, Poses, Technical, Locomotion */
	UPROPERTY(VisibleAnywhere, Category = "Animation")
	FString Group;

	UPROPERTY(VisibleAnywhere, Category = "Animation")
	TSoftObjectPtr<UMwhFaceClip> Face;

	UPROPERTY(VisibleAnywhere, Category = "Animation")
	TSoftObjectPtr<UAnimSequence> Body;

	UPROPERTY(VisibleAnywhere, Category = "Animation")
	float Seconds = 0.f;

	/** The group of the clips a tool plays itself (the Skin tool's Show Hands pose): no clip list shows them */
	static const TCHAR* ToolsGroup() { return TEXT("Tools"); }
	bool IsListed() const { return Group != ToolsGroup(); }
};

/** The animation preview's clips (MwhAnimData -Mode=Copy writes it); loaded when the preview is first opened */
UCLASS()
class METAWEBHUMAN_API UMwhAnimLibrary : public UDataAsset
{
	GENERATED_BODY()

public:
	UPROPERTY(VisibleAnywhere, Category = "Animation")
	TArray<FMwhAnimClip> Clips;

	/** The clip the preview starts with (the Creator's default template animation) */
	UPROPERTY(VisibleAnywhere, Category = "Animation")
	int32 DefaultClip = 0;

	int32 Find(const FString& NameOrRow) const;
};
