#include "MwhCharacterFile.h"

#include "MwhIOUtil.h"
#include "MwhZip.h"

// (a named namespace: the module builds as unity files, where two files' unnamed namespaces would meet)
namespace MwhCharacterFileImpl
{
	constexpr const TCHAR* FileJsonName = TEXT("mwh.json");
	constexpr const TCHAR* FileFaceName = TEXT("face.state");
	constexpr const TCHAR* FileBodyName = TEXT("body.state");

	/** The checksum of a state as the file writes it (CRC-32 of its bytes, 8 hex digits) */
	FString StateCrc(const TArray<uint8>& State)
	{
		return FString::Printf(TEXT("%08x"), FCrc::MemCrc32(State.GetData(), State.Num()));
	}
}

using namespace MwhCharacterFileImpl;

FString MwhCharacterFile::LookToJson(const FMwhFaceLook& Look)
{
	return MwhIO::PrettyJson(MwhIO::StructToJson(Look));
}

FString MwhCharacterFile::WardrobeToJson(const FMwhWardrobeSettings& Wardrobe)
{
	return MwhIO::PrettyJson(MwhIO::StructToJson(Wardrobe));
}

bool MwhCharacterFile::Pack(const FMwhCharacterDocument& Document, TArray<uint8>& OutBytes, FString& OutError)
{
	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("format"), TEXT("mwh"));
	Root->SetNumberField(TEXT("version"), Version);
	Root->SetStringField(TEXT("app"), TEXT("MetaWebHuman"));
	Root->SetStringField(TEXT("name"), Document.Name);
	// (no date or time: the same character is always the same file, and a shared file says nothing of when it was made)
	// (a checksum of each state: a state that was cut short or rewritten reads as garbage, and the importer refuses it by name)
	if (!Document.FaceState.IsEmpty())
	{
		Root->SetStringField(TEXT("face"), FileFaceName);
		Root->SetStringField(TEXT("faceCrc"), StateCrc(Document.FaceState));
	}
	if (!Document.BodyState.IsEmpty())
	{
		Root->SetStringField(TEXT("body"), FileBodyName);
		Root->SetStringField(TEXT("bodyCrc"), StateCrc(Document.BodyState));
	}
	if (Document.bHasLightRotation)
	{
		Root->SetNumberField(TEXT("lightRotation"), Document.LightRotation);
	}
	bool bOk = false;
	Root->SetObjectField(TEXT("look"), MwhIO::StructToJson(Document.Look, &bOk));
	if (!bOk)
	{
		OutError = TEXT("the look could not be written");
		return false;
	}
	Root->SetObjectField(TEXT("wardrobe"), MwhIO::StructToJson(Document.Wardrobe, &bOk));
	if (!bOk)
	{
		OutError = TEXT("what the character wears could not be written");
		return false;
	}

	TArray<MwhZip::FEntry> Entries;
	MwhZip::FEntry& Json = Entries.AddDefaulted_GetRef();
	Json.Name = FileJsonName;
	MwhIO::AppendUtf8(Json.Data, MwhIO::PrettyJson(Root));
	if (!Document.FaceState.IsEmpty())
	{
		Entries.Add({ FileFaceName, Document.FaceState });
	}
	if (!Document.BodyState.IsEmpty())
	{
		Entries.Add({ FileBodyName, Document.BodyState });
	}
	if (!MwhZip::Write(Entries, OutBytes, /*bDeflate*/ true))
	{
		OutError = TEXT("the file could not be packed");
		return false;
	}
	return true;
}

bool MwhCharacterFile::Unpack(TConstArrayView<uint8> Bytes, FMwhCharacterDocument& OutDocument, FString& OutError)
{
	OutDocument = FMwhCharacterDocument();
	TArray<MwhZip::FEntry> Entries;
	if (!MwhZip::LooksLikeZip(Bytes))
	{
		OutError = TEXT("this is not a MetaWebHuman character file (.mwh files are ZIP archives)");
		return false;
	}
	if (!MwhZip::Read(Bytes, Entries, OutError))
	{
		return false;
	}
	const MwhZip::FEntry* JsonEntry = MwhZip::Find(Entries, FileJsonName);
	if (!JsonEntry)
	{
		OutError = TEXT("this ZIP archive is not a MetaWebHuman character file (it has no mwh.json)");
		return false;
	}
	const TSharedPtr<FJsonObject> Root = MwhIO::ParseJson(MwhIO::FromUtf8(JsonEntry->Data));
	if (!Root.IsValid())
	{
		OutError = TEXT("the character file's mwh.json cannot be read");
		return false;
	}
	FString Format;
	if (!Root->TryGetStringField(TEXT("format"), Format) || Format != TEXT("mwh"))
	{
		OutError = TEXT("this ZIP archive is not a MetaWebHuman character file (mwh.json is not one of ours)");
		return false;
	}
	int32 FileVersion = 0;
	Root->TryGetNumberField(TEXT("version"), FileVersion);
	if (FileVersion < 1 || FileVersion > Version)
	{
		OutError = FString::Printf(TEXT("this character file is version %d; this build reads up to version %d (open it with a newer build)"), FileVersion, Version);
		return false;
	}
	Root->TryGetStringField(TEXT("name"), OutDocument.Name);
	double Rotation = 0.0;
	if (Root->TryGetNumberField(TEXT("lightRotation"), Rotation))
	{
		OutDocument.bHasLightRotation = true;
		OutDocument.LightRotation = float(Rotation);
	}
	MwhIO::ReadStructField(*Root, TEXT("look"), OutDocument.Look);
	MwhIO::ReadStructField(*Root, TEXT("wardrobe"), OutDocument.Wardrobe);
	// the face's and the body's state: each named in mwh.json must be in the archive, whole (its checksum, for a file that has one)
	for (const bool bFace : { true, false })
	{
		const TCHAR* Field = bFace ? TEXT("face") : TEXT("body");
		const TCHAR* FileName = bFace ? FileFaceName : FileBodyName;
		FString Named;
		if (!Root->TryGetStringField(Field, Named) || Named.IsEmpty())
		{
			// (a document without this state: the character keeps what it has)
			continue;
		}
		MwhZip::FEntry* Entry = MwhZip::Find(Entries, FileName);
		if (!Entry || Entry->Data.IsEmpty())
		{
			OutError = FString::Printf(TEXT("this character file lacks its %s (%s is missing or empty)"), Field, FileName);
			return false;
		}
		FString Crc;
		if (Root->TryGetStringField(bFace ? TEXT("faceCrc") : TEXT("bodyCrc"), Crc) && !Crc.Equals(StateCrc(Entry->Data), ESearchCase::IgnoreCase))
		{
			OutError = FString::Printf(TEXT("%s in this character file is damaged (its checksum does not match: the file was cut short or changed)"), FileName);
			return false;
		}
		// (moved: the archive's entries are this function's own)
		(bFace ? OutDocument.FaceState : OutDocument.BodyState) = MoveTemp(Entry->Data);
	}
	return true;
}
