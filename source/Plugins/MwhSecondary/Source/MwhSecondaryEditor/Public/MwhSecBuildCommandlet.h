#pragma once

#include "Commandlets/Commandlet.h"
#include "MwhSecBuildCommandlet.generated.h"

/**
 * Builds a flesh asset for a body mesh:
 *   UnrealEditor-Cmd <project> -run=MwhSecBuild -Mesh=/Game/Body/SKM_Body -Out=/Game/Body/DA_Body_Flesh
 *       [-Description=<region description .json>]      default: the plugin's Config/MetaHumanBody.json
 * The mesh must be the one the game draws (same LOD 0 vertex order); see FMwhSecFleshAssetBuilder.
 */
UCLASS()
class UMwhSecBuildCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	virtual int32 Main(const FString& Params) override;
};
