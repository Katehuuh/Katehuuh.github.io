#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"

class UTexture2D;

/** One picture of a saved character: a square PNG file, and its texture once a tile has shown it */
struct FMwhCharacterPicture
{
	TArray<uint8> Png;
	TStrongObjectPtr<UTexture2D> Texture;
	/** The PNG could not be read: not tried again */
	bool bFailed = false;
};

/** A character the visitor saved: its .mwh file, its name and its pictures (the Creator has an asset and its thumbnails) */
struct FMwhSavedCharacter
{
	/** Its number in this visit */
	int32 Id = 0;
	/** The number its face and body have as a preset (FMwhCharacterLibrary::FirstIndex and up, beside the shipped library's own): a new one each time it is
	 *  saved over, so nothing that was read under the old number (a blend slot's states) is taken for the new file's */
	int32 Index = 0;
	/** Its line's and its file's keys in the store (MwhPage::KeepLibraryEntry); a copy has the file of the one it was made of */
	FString Key;
	FString FileKey;
	FString Name;
	/** False: deleted. It stays in memory while a step of the history can bring it back */
	bool bListed = true;
	/** It is among My Presets (the Presets and the Blend tool's library) */
	bool bPreset = false;
	/** When it was made (Unix time, ms): the newest is first */
	int64 At = 0;
	/** The .mwh file; null: the page has it, and it was not needed yet */
	TSharedPtr<const TArray<uint8>> File;
	TSharedPtr<FMwhCharacterPicture> Face;
	TSharedPtr<FMwhCharacterPicture> Body;
};

/** What a step of the history does to a saved character: what it was called, whether it was there and whether it was a preset, on the step's other side */
struct FMwhLibraryStep
{
	/** 0: the step is of something else */
	int32 Id = 0;
	FString Name;
	bool bListed = true;
	bool bPreset = false;
};

/** A saved character whose tile waits for its picture: it can be taken while the character on screen is in this state */
struct FMwhPictureWish
{
	int32 Id = 0;
	int32 State = 0;
	/** The frames that were read back for it and showed nothing of use */
	int32 Tries = 0;
};

/**
 * My Characters: the characters a visitor saved (Save, New Preset), newest first. They live in memory for the visit; in one that keeps its data (the box on the
 * cover) the page keeps them too (MwhSculptLibrary.cpp writes them). The Creator's counterpart is the Content Browser, and its presets panel's Individual
 * Assets for those that are presets.
 */
class FMwhCharacterLibrary
{
public:
	/** The saved characters' preset numbers start here; the shipped library's end long before */
	static constexpr int32 FirstIndex = 1000000;
	static constexpr int32 MaxNameLength = 64;

	/** All of them, the deleted ones a step still names as well (bListed) */
	const TArray<TSharedRef<FMwhSavedCharacter>>& All() const { return Characters; }
	TSharedPtr<FMwhSavedCharacter> Find(int32 Id) const;
	TSharedPtr<FMwhSavedCharacter> FindIndex(int32 Index) const;
	TSharedPtr<FMwhSavedCharacter> FindKey(const FString& Key) const;
	/** The one a script means: by its name (underscores for spaces), among those that are listed */
	TSharedPtr<FMwhSavedCharacter> FindName(const FString& Name) const;
	bool HasPreset(const FString& Search) const;

	/** Puts a new one before the others, with a name no other has */
	TSharedRef<FMwhSavedCharacter> Add(const FString& Name, const TSharedPtr<const TArray<uint8>>& File);
	/** Its file is another one now: a new preset number and a new file key */
	void SetFile(FMwhSavedCharacter& Character, const TSharedPtr<const TArray<uint8>>& File);
	/** The name as given, or with the first number that makes it one no other has ("Ada 2"). Except: the one it is for (0: none); Beside: a name that counts
	 *  as taken too */
	FString UniqueName(const FString& Name, int32 Except = 0, const FString& Beside = FString()) const;
	/** Puts the character on the step's side; returns the step that takes it back */
	FMwhLibraryStep Take(const FMwhLibraryStep& Step);
	/** Lets those that are deleted go, but the ones Keep wants */
	void DropDeleted(TFunctionRef<bool(const FMwhSavedCharacter&)> Keep);
	/** Another file names this file key too (a copy) */
	bool IsFileShared(const FMwhSavedCharacter& Character) const;

	/** Grows with every change a list of them shows */
	int32 GetRevision() const { return Revision; }
	void Changed() { ++Revision; }

	/** A character's line in the store, and one read back with its pictures (false: not one of ours) */
	static TArray<uint8> LineOf(const FMwhSavedCharacter& Character);
	bool AddKept(const TArray<uint8>& Line, TArray<uint8>&& FacePng, TArray<uint8>&& BodyPng);
	/** After the last AddKept: the newest first */
	void SortKept();

	/** Cuts a square out of a frame (its middle and its side in pixels; where it goes past the frame, the edge goes on) at Size pixels a side at most */
	static TArray<FColor> CutSquare(const TArray<FColor>& Frame, int32 Width, int32 Height, const FVector2D& Middle, double Side, int32 Size, int32& OutSize);
	/** A picture's texture, read when a tile first shows it (one a frame); null until then */
	static UTexture2D* TextureOf(const TSharedPtr<FMwhCharacterPicture>& Picture);

private:
	static FString NewKey();

	TArray<TSharedRef<FMwhSavedCharacter>> Characters;
	int32 NextId = 1;
	int32 NextIndex = FirstIndex;
	int32 Revision = 0;
};
