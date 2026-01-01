#pragma once

#include "CoreMinimal.h"
#include "MwhCharacterFile.h"
#include "MwhMigration.h"

/**
 * Import (Docs/IMPORT_EXPORT.md): the files a visitor gives (a file picker, a drop; each as a name and its bytes) and what they are.
 * Four kinds are accepted:
 *   Character   a .mwh file (this port's own save, the default export): everything exactly as it was saved
 *   Legacy      a MetaHuman of the old web Creator, downloaded through Quixel Bridge or Fab (4.x format): <Name>.dna and MigrationInfo.json
 *   DccPackage  the Creator's DCC export (a ZIP: ExportManifest.json, head.dna, body.dna, maps): the head and the body fitted
 *   Dna         a head DNA and/or a body DNA file, as the Creator's From DNA tool takes them
 *   Template    mesh files (.glb, .obj) of the MetaHuman's own meshes, for the Creator's From Template (MwhTemplateMatch.h; no plan is made of them)
 * Folders are given as their files with their paths; a ZIP is opened and its files taken as given.
 */
struct FMwhFile
{
	/** The name as given: a bare file name, or a path when the file came from a folder or a ZIP archive */
	FString Name;
	TArray<uint8> Data;
};

enum class EMwhImportKind : uint8 { None, Character, Legacy, DccPackage, Dna, Template };

struct FMwhImportPlan
{
	EMwhImportKind Kind = EMwhImportKind::None;
	/** The character's name for the title, the history and the exported file names */
	FString Name;
	/** Why nothing can be imported, in plain words ("" when the files can be) */
	FString Error;
	/** What was found and what was left out, in plain words (shown after the import) */
	TArray<FString> Notes;
	/** One line of what the files are ("a MetaHuman from the old Creator (Bridge or Fab download): head DNA and MigrationInfo.json") */
	FString Summary;

	/** Character: the document */
	FMwhCharacterDocument Document;
	/** Legacy, DccPackage, Dna: the DNA files (the head's; the body's when there is one) */
	TSharedPtr<const TArray<uint8>> HeadDna;
	TSharedPtr<const TArray<uint8>> BodyDna;
	/** The files they came from (their names, for an error that says which file) */
	FString HeadName;
	FString BodyName;
	/** Legacy: MigrationInfo.json read */
	MwhMigration::FResult Migration;

	bool IsOk() const { return Kind != EMwhImportKind::None && Error.IsEmpty(); }
};

namespace MwhImport
{
	/** Decides what the files are (and reads what can be read without the models: the character file, MigrationInfo.json); never fails
	 *  half way: a plan with Error set says what was missing or unsupported */
	METAWEBHUMAN_API FMwhImportPlan Plan(TArray<FMwhFile>&& Files);

	/** What to tell a visitor who gave Unreal Engine assets (.uasset) or meshes of a kind this port cannot read (.fbx, .gltf ...) */
	METAWEBHUMAN_API FString UassetMessage();
	METAWEBHUMAN_API FString MeshMessage();
	/** What to say when the files given are none this port reads (the last case of Plan, and files the page or a folder scan left out) */
	METAWEBHUMAN_API FString UnreadableMessage();

	/** The file's name without its folders and its extension */
	METAWEBHUMAN_API FString StemOf(const FString& Name);

	/** Bytes of a size as "72 MB" */
	METAWEBHUMAN_API FString SizeText(int64 Bytes);
}
