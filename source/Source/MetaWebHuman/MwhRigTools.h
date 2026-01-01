#pragma once

#include "CoreMinimal.h"

class IDNAReader;

/**
 * Checks of the face rig (Docs/RIG_ROUND.md): what a rig DNA holds, and where the clip controls peak. Used by the test script's verbs
 * (mwh.dnastats, mwh.clipscan); they read, they change nothing.
 */
namespace MwhRigTools
{
	/** One DNA's layers as lines of text (counts, the blend shapes per LOD 0 mesh, and checksums of the arrays that a rig is made of,
	 *  to see which of them differ from one face to the next) */
	METAWEBHUMAN_API TArray<FString> DescribeDna(const IDNAReader& Dna);

	/** A DNA file read with every layer; null when it cannot be read ("legacy:<file>": a Bridge download's, in the source coordinate system) */
	METAWEBHUMAN_API TSharedPtr<IDNAReader> ReadAll(const FString& Path);

	/** The joint behaviour's values (every joint group's, in order) as float32 to a file: what the rig model predicts, in its layout */
	METAWEBHUMAN_API bool DumpJointValues(const IDNAReader& Dna, const FString& Path);
}
