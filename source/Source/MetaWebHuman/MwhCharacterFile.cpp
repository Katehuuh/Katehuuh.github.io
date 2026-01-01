#include "MwhCharacterFile.h"

#include "MwhIOUtil.h"
#include "MwhSkinMaps.h"
#include "MwhZip.h"

// (a named namespace: the module builds as unity files, where two files' unnamed namespaces would meet)
namespace MwhCharacterFileImpl
{
	constexpr const TCHAR* FileJsonName = TEXT("mwh.json");
	constexpr const TCHAR* FileFaceName = TEXT("face.state");
	constexpr const TCHAR* FileBodyName = TEXT("body.state");
	constexpr const TCHAR* FileHeadRigName = TEXT("head_rig.dna");
	constexpr const TCHAR* FileBodyRigName = TEXT("body_rig.dna");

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
	if (Document.HeadRig.IsValid())
	{
		Root->SetStringField(TEXT("headRig"), FileHeadRigName);
		Root->SetStringField(TEXT("headRigCrc"), StateCrc(*Document.HeadRig));
	}
	if (Document.BodyRig.IsValid())
	{
		Root->SetStringField(TEXT("bodyRig"), FileBodyRigName);
		Root->SetStringField(TEXT("bodyRigCrc"), StateCrc(*Document.BodyRig));
	}
	if (Document.bRigsLeftOut)
	{
		Root->SetBoolField(TEXT("rigsLeftOut"), true);
	}
	if (Document.bHasLightRotation)
	{
		Root->SetNumberField(TEXT("lightRotation"), Document.LightRotation);
	}
	if (Document.View.bValid)
	{
		// (a build that does not know these leaves them out: the format's version is the same)
		const FMwhViewSettings& From = Document.View;
		const TSharedRef<FJsonObject> View = MakeShared<FJsonObject>();
		View->SetStringField(TEXT("environment"), From.Environment);
		TArray<TSharedPtr<FJsonValue>> Background;
		for (const float Channel : { From.Background.R, From.Background.G, From.Background.B, From.Background.A })
		{
			Background.Add(MakeShared<FJsonValueNumber>(double(Channel)));
		}
		View->SetArrayField(TEXT("background"), Background);
		View->SetStringField(TEXT("previewMaterial"), From.PreviewMaterial);
		View->SetStringField(TEXT("camera"), From.Camera);
		View->SetStringField(TEXT("quality"), From.Quality);
		View->SetBoolField(TEXT("overlay"), From.bOverlay);
		View->SetBoolField(TEXT("faceBones"), From.bFaceBones);
		View->SetBoolField(TEXT("bodyBones"), From.bBodyBones);
		View->SetNumberField(TEXT("faceBoneSize"), double(From.FaceBoneSize));
		View->SetNumberField(TEXT("bodyBoneSize"), double(From.BodyBoneSize));
		Root->SetObjectField(TEXT("view"), View);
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
	for (const TPair<FString, TSharedPtr<const TArray<uint8>>>& Map : MwhSkinMaps::Entries(Document.Look.SkinSettings.TextureMaterialOverrides))
	{
		Entries.Add({ Map.Key, *Map.Value, /*bStore*/ true });
	}
	// (stored: deflating tens of MB would hold the page for seconds)
	if (Document.HeadRig.IsValid())
	{
		Entries.Add({ FileHeadRigName, *Document.HeadRig, /*bStore*/ true });
	}
	if (Document.BodyRig.IsValid())
	{
		Entries.Add({ FileBodyRigName, *Document.BodyRig, /*bStore*/ true });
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
	// (its own files and the visitor's skin maps: whatever else is in the archive is not unpacked)
	auto IsOwnFile = [](const FString& Name)
	{
		return Name.Equals(FileJsonName, ESearchCase::IgnoreCase) || Name.Equals(FileFaceName, ESearchCase::IgnoreCase) || Name.Equals(FileBodyName, ESearchCase::IgnoreCase)
			|| Name.Equals(FileHeadRigName, ESearchCase::IgnoreCase) || Name.Equals(FileBodyRigName, ESearchCase::IgnoreCase)
			|| MwhSkinMaps::IsEntry(Name);
	};
	if (!MwhZip::Read(Bytes, Entries, OutError, IsOwnFile))
	{
		return false;
	}
	const MwhZip::FEntry* JsonEntry = MwhZip::Find(Entries, FileJsonName);
	if (!JsonEntry)
	{
		OutError = TEXT("this ZIP archive is not a MetaWebHuman character file (it has no mwh.json)");
		return false;
	}
	// (a look and a wardrobe are some 100 KB of text)
	const TSharedPtr<FJsonObject> Root = JsonEntry->Data.Num() <= 16 * 1024 * 1024 ? MwhIO::ParseJson(MwhIO::FromUtf8(JsonEntry->Data)) : nullptr;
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
	const TSharedPtr<FJsonObject>* View = nullptr;
	if (Root->TryGetObjectField(TEXT("view"), View) && View && View->IsValid())
	{
		FMwhViewSettings& Into = OutDocument.View;
		Into.bValid = true;
		(*View)->TryGetStringField(TEXT("environment"), Into.Environment);
		const TArray<TSharedPtr<FJsonValue>>* Background = nullptr;
		if ((*View)->TryGetArrayField(TEXT("background"), Background) && Background && Background->Num() == 4)
		{
			float Channels[4] = { Into.Background.R, Into.Background.G, Into.Background.B, Into.Background.A };
			for (int32 Index = 0; Index < 4; ++Index)
			{
				double Value = 0.0;
				if ((*Background)[Index].IsValid() && (*Background)[Index]->TryGetNumber(Value) && FMath::IsFinite(Value))
				{
					Channels[Index] = float(FMath::Clamp(Value, 0.0, 1.0));
				}
			}
			Into.Background = FLinearColor(Channels[0], Channels[1], Channels[2], Channels[3]);
		}
		(*View)->TryGetStringField(TEXT("previewMaterial"), Into.PreviewMaterial);
		(*View)->TryGetStringField(TEXT("camera"), Into.Camera);
		(*View)->TryGetStringField(TEXT("quality"), Into.Quality);
		(*View)->TryGetBoolField(TEXT("overlay"), Into.bOverlay);
		(*View)->TryGetBoolField(TEXT("faceBones"), Into.bFaceBones);
		(*View)->TryGetBoolField(TEXT("bodyBones"), Into.bBodyBones);
		auto ReadBoneSize = [View](const TCHAR* Field, float& Size)
		{
			double Value = 0.0;
			if ((*View)->TryGetNumberField(Field, Value) && FMath::IsFinite(Value))
			{
				Size = float(FMath::Clamp(Value, 0.0, 1.0));
			}
		};
		ReadBoneSize(TEXT("faceBoneSize"), Into.FaceBoneSize);
		ReadBoneSize(TEXT("bodyBoneSize"), Into.BodyBoneSize);
	}
	MwhIO::ReadStructField(*Root, TEXT("look"), OutDocument.Look);
	// (a map's key is made from its bytes: what the look names and the archive does not have, or not as it was, is left out)
	for (MwhZip::FEntry& Entry : Entries)
	{
		if (MwhSkinMaps::IsEntry(Entry.Name) && Entry.Data.Num() <= MwhSkinMaps::MostBytes)
		{
			MwhSkinMaps::Keep(MoveTemp(Entry.Data));
		}
	}
	MwhSkinMaps::Tidy(OutDocument.Look.SkinSettings.TextureMaterialOverrides, &OutDocument.MapsLost);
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
	// the rigs it came with, in the same way
	Root->TryGetBoolField(TEXT("rigsLeftOut"), OutDocument.bRigsLeftOut);
	for (const bool bHead : { true, false })
	{
		const TCHAR* FileName = bHead ? FileHeadRigName : FileBodyRigName;
		FString Named, Crc;
		if (!Root->TryGetStringField(bHead ? TEXT("headRig") : TEXT("bodyRig"), Named) || Named.IsEmpty())
		{
			continue;
		}
		MwhZip::FEntry* Entry = MwhZip::Find(Entries, FileName);
		if (!Entry || Entry->Data.IsEmpty() || (Root->TryGetStringField(bHead ? TEXT("headRigCrc") : TEXT("bodyRigCrc"), Crc) && !Crc.Equals(StateCrc(Entry->Data), ESearchCase::IgnoreCase)))
		{
			OutError = FString::Printf(TEXT("%s in this character file is missing or damaged"), FileName);
			return false;
		}
		(bHead ? OutDocument.HeadRig : OutDocument.BodyRig) = MakeShared<const TArray<uint8>>(MoveTemp(Entry->Data));
	}
	return true;
}
