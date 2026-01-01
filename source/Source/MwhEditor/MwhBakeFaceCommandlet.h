#pragma once

#include "Commandlets/Commandlet.h"
#include "MwhBakeFaceCommandlet.generated.h"

/**
 * Prepares the live face for the game, headless:
 *  1. copies the MetaHuman archetype face mesh (and its skeleton) into the project, so the game needs no MetaHuman plugin
 *     content: plugin-only references removed (DNA user data, physics asset, LOD settings), materials set per slot from
 *     a JSON file, CPU access on every LOD (the runtime writes the vertex buffers), no LOD streaming;
 *  2. bakes the DNA vertex -> render vertex map of exactly that mesh (FDNAToSkelMeshMap, editor-only) into a data asset;
 *  3. checks that nothing the copies reference lives outside /Game, /Engine or /Script, and writes a JSON report.
 *
 * UnrealEditor-Cmd.exe MetaWebHuman.uproject -run=MwhBakeFace -nullrhi -unattended
 *   [-Source=/MetaHumanCharacter/Face/SKM_Face] [-Dest=/Game/MetaWebHuman/Face/SKM_MwhFace]
 *   [-Skeleton=/Game/MetaWebHuman/Face/SK_MwhFace_Skeleton] [-Map=/Game/MetaWebHuman/Face/DA_MwhFaceMap]
 *   [-Dna=<face DNA file>] [-Materials=<slot -> material JSON>] [-Report=<json>]
 */
UCLASS()
class UMwhBakeFaceCommandlet : public UCommandlet
{
	GENERATED_BODY()

public:
	UMwhBakeFaceCommandlet();
	virtual int32 Main(const FString& Params) override;
};
