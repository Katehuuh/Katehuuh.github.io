#pragma once

#include "Commandlets/Commandlet.h"
#include "MwhHairSimBuildCommandlet.generated.h"

/**
 * Builds the UMwhHairSimAsset of groom bindings, for projects that make their bindings in the editor and simulate them
 * with UMwhHairSimComponent at run time:
 *
 *   UnrealEditor-Cmd <project> -run=MwhHairSimBuild -Out=/Game/Hair/Sim|-Beside [-Bindings=/Game/A/X_Binding+/Game/A/Y_Binding]
 *       [-BindingsPath=/Game/Hair/Bindings] [-Suffix=_Sim] [-All]
 *
 * -Bindings names bindings by package path ('+' between them); -BindingsPath takes every binding under a folder. Each
 * gives <Out>/<binding name without "_Binding"><Suffix>, or with -Beside the same name in the binding's own folder (a
 * project that delivers each groom's folder as one unit then gets the asset with its groom). A binding whose groom never
 * simulates gives no asset unless -All.
 * Logs one "MWHHAIR build" line per binding; returns 1 when one failed. Needs no GPU device.
 */
UCLASS()
class UMwhHairSimBuildCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	virtual int32 Main(const FString& Params) override;
};
