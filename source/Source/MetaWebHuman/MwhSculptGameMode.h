#pragma once

#include "GameFramework/GameModeBase.h"
#include "MwhSculptGameMode.generated.h"

/** The sculpt screen: no pawn (the controller's orbit camera is the view), one live face at the origin facing +Y */
UCLASS()
class METAWEBHUMAN_API AMwhSculptGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	AMwhSculptGameMode();
	virtual void StartPlay() override;
	virtual void RestartPlayer(AController* NewPlayer) override {}
};
