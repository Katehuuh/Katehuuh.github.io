#pragma once

#include "CoreMinimal.h"
#include "MwhCreatorTypes.h"

/**
 * How the character is looked at: what the Creator's asset keeps beside it (FMetaHumanCharacterViewportSettings, and its preview material), by the names
 * the menus show. The light rotation is the document's own (a preset has one too); Always Use Hair Cards is in the wardrobe.
 */
struct METAWEBHUMAN_API FMwhViewSettings
{
	/** False: a file from before there were any (the view then stays as it is), a link, a preset */
	bool bValid = false;
	FString Environment;
	FLinearColor Background = FLinearColor::Gray;
	/** Topology, Skin or Clay */
	FString PreviewMaterial;
	/** The Camera menu's framing (Face, Body, Far ...); a camera moved by hand is not kept, as in the Creator */
	FString Camera;
	/** Epic, High or Medium */
	FString Quality;
	bool bOverlay = true;
	bool bFaceBones = false;
	bool bBodyBones = false;
	/** How large the bones' joints are drawn (0 .. 1) */
	float FaceBoneSize = 1.f;
	float BodyBoneSize = 1.f;
};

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
	/** The rigs the head and the body came with (From DNA, Import Whole Rig), as their DNA files' bytes; null: the character's rig is made here */
	TSharedPtr<const TArray<uint8>> HeadRig;
	TSharedPtr<const TArray<uint8>> BodyRig;
	/** The character has such a rig, but the file goes without it (tens of MB: the copy a browser keeps between visits) */
	bool bRigsLeftOut = false;
	/** Read from a file: the visitor's own skin maps that the look named and the archive did not have, or not as they were (their files' names) */
	TArray<FString> MapsLost;
	FMwhFaceLook Look;
	FMwhWardrobeSettings Wardrobe;
	bool bHasLightRotation = false;
	float LightRotation = 0.f;
	FMwhViewSettings View;
};

/**
 * The .mwh file: a ZIP archive (any unzip tool opens it) of
 *   mwh.json    the format, its version, the name, the look and the wardrobe (readable text)
 *   face.state  the face's serialized state (binary)
 *   body.state  the body's serialized state (binary)
 *   maps/       the visitor's own skin maps the look names, as they came (PNG or JPEG)
 *   head_rig.dna, body_rig.dna  the rigs it came with, if it did (From DNA, Import Whole Rig), stored as they were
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
