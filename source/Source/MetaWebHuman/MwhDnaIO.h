#pragma once

#include "CoreMinimal.h"

class IDNAReader;

/**
 * DNA files in and out of memory (import and export, Docs/IMPORT_EXPORT.md). The Creator's own files (a Bridge or Fab download's
 * <Name>.dna, the DCC export's head.dna and body.dna) are in the source (Maya) coordinate system; the engine's cores work in theirs.
 * Reading transforms to the engine's, writing transforms back, as Epic's import (MetaHumanCharacterMigrationEditorModule.cpp) and
 * export (MetaHumanCharacterExportBlueprintLibrary.cpp, NormalizeReaderForLegacyUEMHCExport) do.
 */
namespace MwhDna
{
	/** Reads a DNA file from memory in the source coordinate system, transformed to the engine's; null when it is not a readable DNA file
	 *  (bGeometryOnly: the descriptor, definition and geometry layers only: no behaviour, no blend shapes, a good deal less memory) */
	METAWEBHUMAN_API TSharedPtr<IDNAReader> ReadSource(const TArray<uint8>& Bytes, bool bGeometryOnly, FString* OutWhy = nullptr);

	/** Writes the DNA as a file in the source coordinate system (all its layers) */
	METAWEBHUMAN_API bool WriteSource(const IDNAReader& Reader, TArray<uint8>& OutBytes);

	/** A DNA file as it is stored, without the blend shape targets' deltas of any mesh (a rig pack's DNA: the deltas are its morph targets);
	 *  nothing else changes, coordinate system included */
	METAWEBHUMAN_API bool StripBlendShapeDeltas(const TArray<uint8>& Bytes, TArray<uint8>& OutBytes, FString* OutWhy = nullptr);

	/** A short description of a DNA ("head, 24 meshes, 1056 joints, 7 LODs"; "body, ...") for the importer's summary and its errors */
	METAWEBHUMAN_API FString Describe(const IDNAReader& Reader);

	/** Whether the DNA is a MetaHuman head (the face's meshes: head, teeth, eyes, eyelashes; no body mesh) as opposed to a body, by its name tables */
	METAWEBHUMAN_API bool IsHead(const IDNAReader& Reader);
	/** A body DNA: the body mesh alone, or (a fixed body type's: every legacy character's) the combined mesh of the merged head and body */
	METAWEBHUMAN_API bool IsBody(const IDNAReader& Reader);
	METAWEBHUMAN_API bool IsCombinedBody(const IDNAReader& Reader);
}
