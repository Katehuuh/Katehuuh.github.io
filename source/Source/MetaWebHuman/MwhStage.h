#pragma once

#include "CoreMinimal.h"
#include "Subsystems/WorldSubsystem.h"
#include "MwhStage.generated.h"

class AActor;
class ULevelStreamingDynamic;
class ULightComponent;
class USpotLightComponent;

/**
 * The Creator's lighting environments around the MetaHuman: one streamed level each (MwhAnimData's environment levels,
 * Tools/editor/make_environments.py), one shown at a time. The lights the Creator hangs on its orbit-camera rig (tagged
 * MwhLightRig) turn with the camera's yaw about the rig's pivot, as the Creator's light rig follows its viewport camera.
 */
UCLASS()
class METAWEBHUMAN_API UMwhStageSubsystem : public UTickableWorldSubsystem
{
	GENERATED_BODY()

public:
	/** The Creator's environments in its own order (EMetaHumanCharacterEnvironment) */
	static const TArray<FString>& EnvironmentNames();
	static int32 FindEnvironment(const FString& Name);

	void SetEnvironment(int32 Index);
	int32 GetEnvironment() const { return Wanted; }
	/** The wanted environment is not on screen yet */
	bool IsLoading() const;
	/** The camera's yaw relative to the front view (degrees): the light rig follows it */
	void SetCameraYaw(float Degrees) { CameraYaw = Degrees; }
	/** The character's light rotation (the Creator's ViewportSettings.LightRotation, degrees): its LightMouseRotator turns the
	 *  lights it holds (tagged MwhLightRotator) on top of the camera's yaw; the other rig lights follow the camera only */
	void SetLightRotation(float Degrees) { LightRotation = Degrees; }
	float GetLightRotation() const { return LightRotation; }
	/** The environment's background colour (the Creator's Background Color, default gray): the shown environment's background actor takes it
	 *  through its SetBackgroundColor function (the Creator's environment background interface), now and in every environment shown after */
	void SetBackgroundColor(const FLinearColor& Color) { BackgroundColor = Color; bBackgroundDirty = true; }
	const FLinearColor& GetBackgroundColor() const { return BackgroundColor; }
	/** Light that passes through thin skin (the ears): off, no light of the shown environment or of one shown later gives any; on, those that did do again */
	void SetTransmission(bool bOn) { bTransmission = bOn; }

	/**
	 * A soft front fill for the Run clip (a clip the Creator does not have): a spot light at From, aimed at Toward, that casts no shadow,
	 * Intensity candelas (0: off, and the light is hidden). The Creator's lights alone throw a breast's and an arm's shadow onto the trunk as
	 * black; the fill lifts what faces the camera, in proportion to its colour (black hair stays black), and the Creator's own clips do not get it.
	 */
	void SetRunFill(float Intensity, const FVector& From, const FVector& Toward);

	virtual void Tick(float DeltaTime) override;
	virtual TStatId GetStatId() const override;
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

private:
	void CollectRig();
	/** mwh.Stage.SwapInOneFrame: the loading level's actors hidden until it is on screen whole, then shown in the frame the old one's go */
	void HoldBack(ULevel* Level);
	TArray<TWeakObjectPtr<AActor>> HeldBack;
	/** Where the platform cannot draw a textured rect light (mwh.Stage.TexturedRectLights 0: the web desktop tier), each one the
	 *  level tags with its texture's mean (MwhRectMean) is drawn untextured and scaled by that mean, before the level shows */
	void SubstituteTexturedRectLights(ULevel* Level);
	/** mwh.Stage.HairDeepShadows: the shown environment's shadow-casting lights cast deep shadow maps for hair, or not (the Creator's) */
	void ApplyHairDeepShadows(ULevel* Level, bool bDeep);
	/** SetTransmission on a level's lights; the lights it took it from are kept to give it back */
	void ApplyTransmission(ULevel* Level);
	bool bTransmission = true;
	TWeakObjectPtr<ULevel> TransmissionOffIn;
	TArray<TWeakObjectPtr<ULightComponent>> TransmissionTakenFrom;
	/** Calls SetBackgroundColor on the level's actors that have it (the background actor of the Creator's environment) */
	void ApplyBackgroundColor(ULevel* Level);
	FLinearColor BackgroundColor = FLinearColor::Gray;
	bool bBackgroundDirty = false;
	TWeakObjectPtr<ULevel> BackgroundDoneFor;
	/** mwh.Stage.BackdropLightBounds: the light over the character that lights the backdrop is drawn with a sphere the camera never leaves */
	void WidenBackdropLights(ULevel* Level);
	TWeakObjectPtr<ULevel> BackdropLightsOf;
	TArray<TWeakObjectPtr<class UPointLightComponent>> BackdropLights;

	UPROPERTY(Transient)
	TObjectPtr<ULevelStreamingDynamic> Shown;

	UPROPERTY(Transient)
	TObjectPtr<ULevelStreamingDynamic> Loading;

	int32 Wanted = INDEX_NONE;
	int32 ShownIndex = INDEX_NONE;
	double LoadStart = 0.0;
	float CameraYaw = 0.f;
	float LightRotation = 0.f;
	float AppliedYaw = TNumericLimits<float>::Max();
	float AppliedLightRotation = TNumericLimits<float>::Max();
	/** The rig's actors and their transforms at yaw 0 */
	TArray<TPair<TWeakObjectPtr<AActor>, FTransform>> Rig;
	/** The loading level whose rect lights were looked at */
	TWeakObjectPtr<ULevel> RectsDoneFor;
	/** The level and the value mwh.Stage.HairDeepShadows was last applied to */
	TWeakObjectPtr<ULevel> DeepShadowsDoneFor;
	int32 AppliedDeepShadows = -1;
	/** The Run's fill light and the actor that holds it (made when first asked for) */
	UPROPERTY(Transient)
	TObjectPtr<AActor> FillActor;
	UPROPERTY(Transient)
	TObjectPtr<USpotLightComponent> FillLight;
};
