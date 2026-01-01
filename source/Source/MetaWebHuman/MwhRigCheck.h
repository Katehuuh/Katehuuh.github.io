#pragma once

#include "CoreMinimal.h"

class IDNAReader;

/**
 * Whether a DNA can be the character's rig as it is (From DNA, Import Whole Rig; a .mwh file that holds one). RigLogic uses the indices of a DNA's tables
 * as they are, so a file that is damaged or made up would read and write past them: every index is looked over before the rig is used.
 */
namespace MwhRigCheck
{
	/** Archetype: the MetaHuman head's or body's own DNA, whose joints and meshes the rig must have (the Creator's FDNAUtilities::CheckCompatibility).
	 *  Part: "head" or "body". OutWhy: a sentence for the visitor */
	METAWEBHUMAN_API bool Fits(const IDNAReader& Dna, const IDNAReader& Archetype, const TCHAR* Part, FString& OutWhy);

	/** A head's rig counts as standing on a body while their head joints are at most this far apart (cm): asked when it is imported and when it is exported */
	constexpr double MostApart = 3.0;

	/** Where a joint lies in the DNA's own space, its neutral transforms chained (cm); false when the DNA has no such joint */
	METAWEBHUMAN_API bool JointPlace(const IDNAReader& Dna, const TCHAR* Joint, FVector& OutPlace);
}
