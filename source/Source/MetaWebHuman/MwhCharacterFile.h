#pragma once

#include "CoreMinimal.h"
#include "MwhCreatorTypes.h"

/**
 * One character as a file (import and export, Docs/IMPORT_EXPORT.md): everything a Creator preset holds (the face's and the body's
 * serialized states, the look, what it wears, the light rotation) plus the visitor's own picks (the underwear, the outfit), so a
 * character saved and loaded again is the same character, parameter for parameter and vertex for vertex.
 */
struct METAWEBHUMAN_API FMwhCharacterDocument
{
	FString Name;
	/** FMetaHumanCharacterIdentity::FState::Serialize of the face; empty: the face as it is */
	TArray<uint8> FaceState;
	/** FMetaHumanCharacterBodyIdentity::FState::Serialize of the body; empty: the body as it is */
	TArray<uint8> BodyState;
	FMwhFaceLook Look;
	FMwhWardrobeSettings Wardrobe;
	bool bHasLightRotation = false;
	float LightRotation = 0.f;
};

/**
 * The .mwh file: a ZIP archive (any unzip tool opens it) of
 *   mwh.json    the format, its version, the name, the look and the wardrobe (readable text)
 *   face.state  the face's serialized state (binary)
 *   body.state  the body's serialized state (binary)
 * Floats are written with 17 digits: reading a file gives back the same floats.
 */
namespace MwhCharacterFile
{
	constexpr int32 Version = 1;

	/** Writes the document (false with a reason when it cannot be written) */
	METAWEBHUMAN_API bool Pack(const FMwhCharacterDocument& Document, TArray<uint8>& OutBytes, FString& OutError);

	/** Reads a .mwh file; OutError says in plain words what is wrong with a file that is not one (or is a newer version) */
	METAWEBHUMAN_API bool Unpack(TConstArrayView<uint8> Bytes, FMwhCharacterDocument& OutDocument, FString& OutError);

	/** The look and the wardrobe as the file's JSON holds them (the importer's tests compare these) */
	METAWEBHUMAN_API FString LookToJson(const FMwhFaceLook& Look);
	METAWEBHUMAN_API FString WardrobeToJson(const FMwhWardrobeSettings& Wardrobe);
}
