#pragma once

#include "CoreMinimal.h"
#include "Engine/LocalPlayer.h"

#include "MwhLocalPlayer.generated.h"

/**
 * The game's local player: its view clears to the MetaHuman Creator viewport's background, not to black. The Creator renders
 * in a preview scene whose clear colour is a dark grey (FPreviewScene::GetBackgroundColor, linear 0.05); it shows wherever
 * nothing is drawn, as below the backdrop's front edge in the Body and Far framings. CVar mwh.View.Background (negative:
 * the engine's black).
 */
/**
 * S0: the scalability the game starts at, whatever the platform, the page or saved settings would give: the MetaHuman Creator
 * captures' (Cinematic, sg.* = 4; CVar mwh.Scalability, -1 leaves the engine's). On the web the page passes its own start preset
 * (-WebQualityPreset, applied at engine init: Epic's desktop tier pick gives Medium), and a harness run none; the validations
 * set Cinematic by script. Set before the first frame after the start level loads, so the page does not take it for the
 * player's choice (Engine/Platforms/Wasm/Docs/PageContract.md, "Start settings from the page"). Logs UE_RUN MWH_SCALABILITY.
 */
void MwhApplyStartScalability();

/**
 * UX round: the picture's centre, moved sideways by this much (normalised device units, -1 .. 1 across the window), so the
 * character sits in the middle of the part of the window beside the Creator's panel, as in the Creator's viewport. The controller
 * sets it every frame (0 without the panel).
 */
void MwhSetViewCentreShift(float NdcX);

UCLASS()
class UMwhLocalPlayer : public ULocalPlayer
{
	GENERATED_BODY()

public:
	virtual bool CalcSceneViewInitOptions(struct FSceneViewInitOptions& OutInitOptions, FViewport* Viewport,
		class FViewElementDrawer* ViewDrawer = nullptr, int32 StereoViewIndex = INDEX_NONE) override;
	virtual bool GetProjectionData(FViewport* Viewport, struct FSceneViewProjectionData& ProjectionData, int32 StereoViewIndex = INDEX_NONE) const override;
};
