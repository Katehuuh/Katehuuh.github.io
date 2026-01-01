#include "MwhSculptGameMode.h"

#include "Engine/World.h"
#include "EngineUtils.h"
#include "Engine/Light.h"
#include "MwhStage.h"
#include "MwhLiveFace.h"
#include "MwhSculptHUD.h"
#include "MwhSculptPlayerController.h"

AMwhSculptGameMode::AMwhSculptGameMode()
{
	PlayerControllerClass = AMwhSculptPlayerController::StaticClass();
	HUDClass = AMwhSculptHUD::StaticClass();
	DefaultPawnClass = nullptr;
}

void AMwhSculptGameMode::StartPlay()
{
	Super::StartPlay();
	// the MetaHuman lighting presets light a subject standing at the origin and facing +Y (the face mesh's own facing)
	if (!TActorIterator<AMwhLiveFace>(GetWorld()))
	{
		FActorSpawnParameters Params;
		Params.ObjectFlags |= RF_Transient;
		GetWorld()->SpawnActor<AMwhLiveFace>(FVector::ZeroVector, FRotator::ZeroRotator, Params);
	}
	// a map without lights of its own (the Creator stage) streams the Creator's lighting environment: Studio first
	if (!TActorIterator<ALight>(GetWorld()))
	{
		if (UMwhStageSubsystem* Stage = GetWorld()->GetSubsystem<UMwhStageSubsystem>())
		{
			Stage->SetEnvironment(UMwhStageSubsystem::FindEnvironment(TEXT("Studio")));
		}
	}
}
