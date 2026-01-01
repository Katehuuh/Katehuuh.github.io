#pragma once

#include "CoreMinimal.h"
#include "MwhMeshFile.h"

class FMwhBodyModel;
class FMwhFaceModel;
class IDNAReader;

/** The meshes From Template takes, as the Creator's panel names them */
enum class EMwhTemplateSlot : uint8 { Head, LeftEye, RightEye, Teeth, Body, Num };

/** The points of the slots' meshes in the MetaHuman's own order (empty: the slot has none), engine mesh space, cm */
struct FMwhTemplateVertices
{
	TArray<FVector3f> Slots[int32(EMwhTemplateSlot::Num)];
	/** The body is the one on screen, point for point: there is nothing to fit */
	bool bBodyAsShown = false;
	TArray<FVector3f>& operator[](EMwhTemplateSlot Slot) { return Slots[int32(Slot)]; }
	const TArray<FVector3f>& operator[](EMwhTemplateSlot Slot) const { return Slots[int32(Slot)]; }
};

/** The files chosen for the slots (one file can hold several) */
struct FMwhTemplateFiles
{
	TSharedPtr<const FMwhMeshFile> Slots[int32(EMwhTemplateSlot::Num)];
	TSharedPtr<const FMwhMeshFile>& operator[](EMwhTemplateSlot Slot) { return Slots[int32(Slot)]; }
	const TSharedPtr<const FMwhMeshFile>& operator[](EMwhTemplateSlot Slot) const { return Slots[int32(Slot)]; }
	bool HasAny() const;
};

/**
 * From Template (Docs/IMPORT_EXPORT.md): a mesh that was made from a MetaHuman's, changed in another program and saved there, back in the
 * MetaHuman's vertex order. A program splits, joins and renumbers vertices as it likes; the texture coordinates stay, so each of the
 * MetaHuman's vertices is the file's point with the same coordinates (Match Vertices by UVs), or its order is taken as it is.
 * Everything here runs on the models' task.
 */
namespace MwhTemplate
{
	/** One of the MetaHuman's meshes: how its DNA makes it, and how the character on screen has it */
	struct FReference
	{
		int32 NumVertices = 0;
		/** Per vertex its texture coordinates (v down): Uvs[UvStart[V]] to Uvs[UvStart[V + 1] - 1]; its neighbours along the faces' edges the same way */
		TArray<int32> UvStart;
		TArray<FVector2f> Uvs;
		TArray<int32> NeighbourStart;
		TArray<int32> Neighbours;
		/** The character's own, engine mesh space, cm */
		TArray<FVector3f> Shown;
	};

	/** The slots' references of the character on screen (the body's too when Body is given and BodyArchetypeDna can be read) */
	struct FReferences
	{
		FReference Slots[int32(EMwhTemplateSlot::Num)];
		METAWEBHUMAN_API bool Read(const FMwhFaceModel& Face, FMwhBodyModel* Body, const FString& BodyArchetypeDna, bool bWantBody, FString& OutWhy);
		const FReference& operator[](EMwhTemplateSlot Slot) const { return Slots[int32(Slot)]; }
	};

	/** "head", "left eye" ... */
	METAWEBHUMAN_API const TCHAR* SlotName(EMwhTemplateSlot Slot);

	/** Whether the file holds the slot's mesh (by its texture coordinates, or by its number of vertices). An eye counts only on its own side, or by its name */
	METAWEBHUMAN_API bool Holds(const FMwhMeshFile& File, EMwhTemplateSlot Slot, const FReference& Reference);

	/** Of a file that does not hold a mesh: how many of its vertices are missing, when at least a tenth of them are there (parts were cut off); 0 when it is
	 *  not in the file at all */
	METAWEBHUMAN_API int32 MissingIn(const FMwhMeshFile& File, const FReference& Reference);

	/** The files' meshes in the MetaHuman's order, in centimeters, upright, a body put where the character stands; false with OutWhy when one of them is
	 *  no mesh of a MetaHuman */
	METAWEBHUMAN_API bool Match(const FMwhTemplateFiles& Files, const FReferences& References, bool bByUvs, FMwhTemplateVertices& Out, FString& OutWhy);

	/**
	 * Moves a head and its parts onto the character's head. Alignment as FMwhFaceRequest::DnaAlignment has it: 0 not at all (all three when it is nowhere
	 * near the body), 1 moved, 2 turned and moved, 3 scaled and moved, 4 all three, 255 all three unless it stands in the head's place already (then a
	 * size changed on purpose stays).
	 * The first of Parts is the head, in the order of Shown. Returns what was done, for the log.
	 */
	METAWEBHUMAN_API FString PlaceHead(TArray<TArray<FVector3f>*>& Parts, const TArray<FVector3f>& Shown, uint8 Alignment);
}
