#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"

class AMwhSculptPlayerController;

/**
 * The Creator's animation bar (SMetaHumanCharacterEditorViewportAnimationBar) at the foot of the picture, as the engine's scrub control panel
 * lays it out: the scrub track with the clip's frame numbers first, at the right end play backward, play forward (each pauses while it plays)
 * and stop; between them the frame, the time and the Play Rate its Preview Scene details have. Playing a clip rigs the face first (as everywhere here).
 */
class SMwhAnimBar : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMwhAnimBar) {}
		SLATE_ARGUMENT(TWeakObjectPtr<AMwhSculptPlayerController>, Controller)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	bool IsPointerOver() const { return IsHovered(); }

private:
	TWeakObjectPtr<AMwhSculptPlayerController> Controller;
};
