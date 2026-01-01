#pragma once

// What the controller's source files share (MwhSculptPlayerController.cpp and the MwhSculpt*.cpp files of its other concerns): not for other classes

#include "CoreMinimal.h"
#include "HAL/IConsoleManager.h"

DECLARE_LOG_CATEGORY_EXTERN(LogMwhSculpt, Log, All);

namespace MwhSculpt
{
	/** mwh.Camera.EditFov: the editing panels' lens (degrees across the picture beside the panel) */
	extern TAutoConsoleVariable<float> CVarEditFov;

	/** The lens's limits (degrees): all that the Camera menu's boxes offer, which are the Creator's (Focal Length 1 mm, 170.8, to 1000 mm, 1.43; Field of
	 *  View 5 to 170), so a number typed there is the one the camera takes */
	constexpr float MinLensFov = 1.4f;
	constexpr float MaxLensFov = 171.f;

	/** The editing lens, within those limits */
	float EditFov();

	/** The game runs in the browser */
	bool IsWebPlatform();

	/** The script lines that console commands and the command line queued (MwhSculptScript.cpp); the local controller takes them as its
	 *  tick starts */
	TArray<FString>& QueuedScriptLines();

	/** The Creator's wheel never goes closer than 35 cm; the farthest covers the body framing at the Creator's long lens */
	constexpr float MinDistance = 35.f;
	constexpr float MaxDistance = 1600.f;

	/** The right drag goes on to the point the camera turns round, and has no end the other way (the Creator's): these two only keep the numbers sound */
	constexpr float MinDragDistance = 0.1f;
	constexpr float MaxDragDistance = 100000.f;

	/** A handle is picked within its drawn dot plus this margin (pixels of a 1080-line screen); the one nearest the pointer wins, the nearer
	 *  one to the camera when two overlap */
	constexpr float PickMargin = 4.f;
}
