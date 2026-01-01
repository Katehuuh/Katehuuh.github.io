#pragma once

#include "CoreMinimal.h"
#include "MwhCreatorTypes.h"

/**
 * Legacy import (Docs/IMPORT_EXPORT.md): a MetaHuman made in the old web Creator and downloaded through Quixel Bridge or Fab (4.x
 * format) comes with a DNA file and a MigrationInfo.json. This reads the MigrationInfo.json the way Epic's Migration Action does
 * (Plugins/MetaHuman/MetaHumanCharacter, MetaHumanCharacterMigrationEditorModule.cpp) into this port's look and wardrobe settings:
 * skin (freckles, accents), makeup, eyes, the grooms (hair, eyebrows, eyelashes, beard, mustache, peach fuzz) with their colours,
 * and the body type. The face itself comes from the DNA (FMwhFaceModel, FitToFaceDna).
 */
namespace MwhMigration
{
	struct FResult
	{
		/** The look as the migration sets it (the skin tone and the face texture index wait for ProjectTone) */
		FMwhFaceLook Look;
		FMwhWardrobeSettings Wardrobe;
		/** The fixed body type's name ("f_srt_unw") and its index (MwhBodyTypes), INDEX_NONE when the file names none this build has */
		FString BodyTypeName;
		int32 BodyType = INDEX_NONE;
		/** The legacy skin tone as the file has it (a linear colour), and the legacy high-frequency value */
		FLinearColor SkinToneLinear = FLinearColor::White;
		float HighFrequency = 0.f;
		/** The face texture index the legacy high-frequency value maps to (the Creator's table of 56) */
		int32 FaceTextureIndex = 0;
		/** Things the file asks for that this build does not have (an unknown hair option), in plain words */
		TArray<FString> Warnings;
	};

	/** Whether the text is a MigrationInfo.json (a cheap check on its sections, for telling the files of a download apart) */
	METAWEBHUMAN_API bool LooksLikeMigrationInfo(const FString& JsonText);

	/** Reads it; false with a reason in plain words when it is not a MigrationInfo.json or lacks what the import needs */
	METAWEBHUMAN_API bool Parse(const FString& JsonText, FResult& OutResult, FString& OutError);

	/** The wardrobe item (groom library name) the old Creator's option of a slot became in Epic's migration; empty for an unknown one */
	METAWEBHUMAN_API FString GroomItem(EMwhGroomSlot Slot, const FString& Option);

	/** The face texture index of the old Creator's high-frequency value (0..1) */
	METAWEBHUMAN_API int32 MapFaceTexture(float HighFrequency, int32 NumTextures);
}
