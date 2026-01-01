#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

class FDNAToSkelMeshMap;
class FSkeletalMeshLODModel;
class UObject;
class UStruct;
struct FMwhFaceLodVertexMap;

/** Small helpers shared by the MwhEditor commandlets */
namespace MwhEditor
{
	/** The Creator plugin's content root, and where MwhCreatorData -Mode=CopyCreator copies it in /Game */
	inline constexpr const TCHAR* CreatorMount = TEXT("/MetaHumanCharacter/");
	inline constexpr const TCHAR* CopyRoot = TEXT("/Game/MetaWebHuman/Creator/");

	FString ParamOr(const FString& Params, const TCHAR* Name, const FString& Default);

	/** /A/B -> /A/B.B (a path that names its object already is kept) */
	FString ObjectPath(const FString& Package);

	/** Where the Creator's copy puts a Creator package (/MetaHumanCharacter/X -> /Game/MetaWebHuman/Creator/X); empty for any other package */
	FString CreatorCopyOf(const FString& Package);

	/** Whether cooked game content may reference Package: /Game, /Engine, /Script, or the content of one of PluginMounts (e.g. TEXT("/ACLPlugin/")) */
	bool IsGameSafe(const FString& Package, TConstArrayView<const TCHAR*> PluginMounts = {});

	/**
	 * The packages that Roots reference, directly or through the packages under FollowRoot they reference, and that cooked game
	 * content may not (IsGameSafe with PluginMounts), as "<package> <- <referencer>". OutChecked: how many packages were walked.
	 */
	TArray<FString> UnsafeReferences(const TArray<FName>& Roots, const FString& FollowRoot, TConstArrayView<const TCHAR*> PluginMounts,
		int32& OutChecked);

	/** Saves the asset's package to its file (creating folders) */
	bool SaveAsset(UObject* Asset);

	/** Creates (or replaces) an asset of the given class at a long package path such as /Game/A/B */
	UObject* CreateAsset(UClass* Class, const FString& PackagePath);

	/**
	 * Puts the assets of Folder and its subfolders in cook chunk Chunk, always cooked (with bApplyRecursively, also the assets
	 * they reference that no higher Priority rule manages): a primary asset label Folder/PAL_<folder name><Suffix>, created
	 * (or replaced) and saved. Returns whether it saved.
	 */
	bool SaveChunkLabel(const FString& Folder, int32 Chunk, int32 Priority, bool bApplyRecursively, const FString& Suffix = FString());

	/** The JSON object in File (null if it cannot be read) */
	TSharedPtr<FJsonObject> ReadJson(const FString& File);

	bool WriteJson(const TSharedRef<FJsonObject>& Json, const FString& File);

	inline TSharedRef<FJsonValue> Str(const FString& S) { return MakeShared<FJsonValueString>(S); }

	TArray<TSharedPtr<FJsonValue>> StrArray(const TArray<FString>& In);

	/**
	 * Copies every property of Dst that Src has under the same name: numbers, bools, strings, structs of the same type
	 * (FLinearColor, FVector3f) and nested structs (recursively). Enums are matched by enumerator name. Names that Dst has
	 * and Src does not are listed in OutMissing (prefixed with Path).
	 */
	void CopyStructByName(const UStruct* SrcType, const void* Src, const UStruct* DstType, void* Dst, TArray<FString>& OutMissing,
		const FString& Path = FString());

	/** Packages (long names) the given packages depend on, recursively, limited to those starting with one of the roots */
	TArray<FName> DependencyClosure(const TArray<FName>& Packages, const TArray<FString>& Roots);

	/**
	 * Fills Out, the render vertex -> DNA (mesh, vertex) map of LOD Lod, from the DNA's map of the mesh: vertices split by UV
	 * seams take their overlapping partner's DNA vertex when they have none (OutFromOverlap counts them). Returns whether
	 * the DNA's map covers the LOD (if not, the LOD stays unmapped).
	 */
	bool BakeLodVertexMap(const FDNAToSkelMeshMap& DnaMap, const FSkeletalMeshLODModel& LodModel, int32 Lod, FMwhFaceLodVertexMap& Out,
		int32& OutFromOverlap);
}
