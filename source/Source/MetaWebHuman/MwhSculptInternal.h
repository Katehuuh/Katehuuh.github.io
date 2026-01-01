#pragma once

// What the controller's source files share (MwhSculptPlayerController.cpp and the MwhSculpt*.cpp files of its other concerns): not for other classes

#include "CoreMinimal.h"
#include "HAL/IConsoleManager.h"

DECLARE_LOG_CATEGORY_EXTERN(LogMwhSculpt, Log, All);

namespace MwhSculpt
{
	/** mwh.Camera.EditFov: the editing panels' lens (degrees across the picture beside the panel) */
	extern TAutoConsoleVariable<float> CVarEditFov;

	/** The editing lens, within 5 to 120 degrees */
	float EditFov();

	/** The game runs in the browser */
	bool IsWebPlatform();

	/** The script lines that console commands and the command line queued (MwhSculptScript.cpp); the local controller takes them as its
	 *  tick starts */
	TArray<FString>& QueuedScriptLines();

	/** The Creator's wheel never goes closer than 35 cm; the farthest covers the body framing at the Creator's long lens */
	constexpr float MinDistance = 35.f;
	constexpr float MaxDistance = 1600.f;

	/** A handle is picked within its drawn dot plus this margin (pixels of a 1080-line screen); the one nearest the pointer wins, the nearer
	 *  one to the camera when two overlap */
	constexpr float PickMargin = 4.f;
}
