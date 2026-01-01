#include "MwhImport.h"

#include "MwhIOUtil.h"
#include "MwhZip.h"

namespace MwhImportImpl
{
	FString Leaf(const FString& Name)
	{
		return FPaths::GetCleanFilename(Name.Replace(TEXT("\\"), TEXT("/")));
	}

	FString Extension(const FString& Name)
	{
		return FPaths::GetExtension(Leaf(Name)).ToLower();
	}

	FString Folder(const FString& Name)
	{
		return FPaths::GetPath(Name.Replace(TEXT("\\"), TEXT("/"))).ToLower();
	}

	FString TextOf(const TArray<uint8>& Data)
	{
		// (a UTF-8 file, possibly with the byte order mark Windows tools write)
		const int32 Skip = Data.Num() >= 3 && Data[0] == 0xEF && Data[1] == 0xBB && Data[2] == 0xBF ? 3 : 0;
		return MwhIO::FromUtf8(MakeArrayView(Data).RightChop(Skip));
	}

	/** Whether the first part of the bytes holds the text (a DNA file lists its mesh names near its start) */
	bool HasText(const TArray<uint8>& Data, const char* Needle, int64 Limit = 2 * 1024 * 1024)
	{
		const int64 Length = int64(FCStringAnsi::Strlen(Needle));
		const int64 End = FMath::Min<int64>(Data.Num(), Limit) - Length;
		for (int64 At = 0; At <= End; ++At)
		{
			if (Data[At] == uint8(Needle[0]) && FMemory::Memcmp(Data.GetData() + At, Needle, Length) == 0)
			{
				return true;
			}
		}
		return false;
	}

	enum class EDnaKind : uint8 { Unknown, Head, Body };

	EDnaKind DnaKindOf(const TArray<uint8>& Data)
	{
		if (Data.Num() < 64 || Data[0] != 'D' || Data[1] != 'N' || Data[2] != 'A')
		{
			return EDnaKind::Unknown;
		}
		if (HasText(Data, "head_lod0_mesh"))
		{
			return EDnaKind::Head;
		}
		// (a fixed body type's body DNA holds the merged head and body as one mesh: it is the body of a legacy character)
		if (HasText(Data, "body_lod0_mesh") || HasText(Data, "combined_lod0_mesh"))
		{
			return EDnaKind::Body;
		}
		return EDnaKind::Unknown;
	}

	struct FDna
	{
		FString Name;
		TSharedPtr<TArray<uint8>> Data;
		EDnaKind Kind = EDnaKind::Unknown;
	};

}

FString MwhImport::UassetMessage()
{
	return TEXT("These are Unreal Engine assets (.uasset). A MetaHuman Character asset cannot be opened in the browser. Open it in the Unreal Editor and use MetaHuman Creator's Export tab (DCC Export or DNA Export), then bring those files here. A Bridge or Fab download of a MetaHuman from the old Creator also works: bring its .dna file (in its SourceAssets folder) and its MigrationInfo.json.");
}

FString MwhImport::MeshMessage()
{
	return TEXT("This kind of mesh file cannot be read here. Export the mesh from your 3D program as .glb or .obj and bring that: From Template reshapes the character to it. It must be a MetaHuman's own mesh (one exported here, for example), changed in shape but not in its vertices or UVs.");
}

FString MwhImport::UnreadableMessage()
{
	return TEXT("No MetaHuman was found in these files. What can be read: a .mwh character file, a .dna head or body file, a MetaHuman of the old Creator (its .dna with MigrationInfo.json, from a Bridge or Fab download), a MetaHuman Creator DCC export (.zip), or a MetaHuman's own mesh changed in another program (.glb, .obj).");
}

FString MwhImport::StemOf(const FString& Name)
{
	return FPaths::GetBaseFilename(MwhImportImpl::Leaf(Name));
}

FString MwhImport::SizeText(int64 Bytes)
{
	return Bytes >= 1024 * 1024 ? FString::Printf(TEXT("%.1f MB"), double(Bytes) / (1024.0 * 1024.0)) : FString::Printf(TEXT("%.0f KB"), double(Bytes) / 1024.0);
}

FMwhImportPlan MwhImport::Plan(TArray<FMwhFile>&& Files)
{
	using namespace MwhImportImpl;
	FMwhImportPlan Plan;
	if (Files.IsEmpty())
	{
		Plan.Error = TEXT("No files were given.");
		return Plan;
	}

	// 1. Open the ZIP archives (one level); a ZIP that is a character file stays one
	TArray<FMwhFile> All;
	bool bSawZip = false;
	// (the page's heap is 4 GB, and the character on screen with its body and clothes takes up to 2.5 of it: the files as they came and what their
	//  archives unpack to share what one import may take. Only the kinds an import reads are unpacked: a download is nearly all Unreal assets)
	constexpr int64 MostBytes = int64(1280) << 20;
	int64 Held = 0;
	for (const FMwhFile& File : Files)
	{
		Held += File.Data.Num();
	}
	auto IsRead = [](const FString& Path)
	{
		const FString Kind = Extension(Path);
		return Kind == TEXT("mwh") || Kind == TEXT("dna") || Kind == TEXT("json");
	};
	for (FMwhFile& File : Files)
	{
		if (File.Data.IsEmpty())
		{
			Plan.Error = FString::Printf(TEXT("%s is empty."), *Leaf(File.Name));
			return Plan;
		}
		const FString Ext = Extension(File.Name);
		const bool bZip = MwhZip::LooksLikeZip(File.Data);
		if (Ext == TEXT("mwh"))
		{
			All.Add(MoveTemp(File));
			continue;
		}
		if ((bZip || Ext == TEXT("zip")) && Ext != TEXT("dna"))
		{
			bSawZip = true;
			TArray<MwhZip::FEntry> Entries;
			FString Why;
			if (!bZip || !MwhZip::Read(File.Data, Entries, Why, IsRead, FMath::Max<int64>(MostBytes - Held, 1)))
			{
				Plan.Error = FString::Printf(TEXT("%s cannot be opened as a ZIP archive%s."), *Leaf(File.Name), Why.IsEmpty() ? TEXT("") : *(TEXT(": ") + Why));
				return Plan;
			}
			// (a ZIP of this port's own character file, renamed: it holds mwh.json at its root)
			if (MwhZip::Find(Entries, TEXT("mwh.json")))
			{
				File.Name = FPaths::GetBaseFilename(Leaf(File.Name)) + TEXT(".mwh");
				All.Add(MoveTemp(File));
				continue;
			}
			Plan.Notes.Add(FString::Printf(TEXT("Opened %s (%d files)."), *Leaf(File.Name), Entries.Num()));
			// (the archive's own bytes go before the next one is opened)
			Held -= File.Data.Num();
			File.Data.Empty();
			for (MwhZip::FEntry& Entry : Entries)
			{
				Held += Entry.Data.Num();
				FMwhFile Inner;
				Inner.Name = Entry.Name;
				Inner.Data = MoveTemp(Entry.Data);
				All.Add(MoveTemp(Inner));
			}
			continue;
		}
		All.Add(MoveTemp(File));
	}

	// 2. What is in there
	const FMwhFile* CharacterFile = nullptr;
	const FMwhFile* MigrationFile = nullptr;
	TArray<const FMwhFile*> OtherMigrations;
	const FMwhFile* ManifestFile = nullptr;
	TArray<FDna> Dnas;
	TArray<FString> Ignored;
	// (files given that no part of an import reads, named in the plan's notes once something was imported)
	auto NoteIgnored = [&Plan, &Ignored]()
	{
		for (const FString& Name : Ignored)
		{
			// (only JSON files: a DCC export or a download holds pictures and text files that are meant to be left out)
			if (!Name.EndsWith(TEXT(".json"), ESearchCase::IgnoreCase))
			{
				continue;
			}
			Plan.Notes.Add(Name.Contains(TEXT("migration"), ESearchCase::IgnoreCase)
				? FString::Printf(TEXT("%s was left out: it cannot be read as a MigrationInfo.json (it may be cut short or damaged)."), *Name)
				: FString::Printf(TEXT("%s was left out: that kind of file cannot be read here."), *Name));
		}
	};
	bool bUAsset = false;
	bool bMesh = false, bOwnMesh = false;
	bool bOtherJson = false;
	for (FMwhFile& File : All)
	{
		const FString Ext = Extension(File.Name);
		const FString Name = Leaf(File.Name);
		if (Ext == TEXT("mwh"))
		{
			if (!CharacterFile)
			{
				CharacterFile = &File;
			}
			else
			{
				Plan.Notes.Add(FString::Printf(TEXT("%s was left out: one character file is imported at a time."), *Name));
			}
		}
		else if (Ext == TEXT("dna"))
		{
			FDna Dna;
			Dna.Name = File.Name;
			Dna.Kind = DnaKindOf(File.Data);
			// (moved, not copied: a DNA file is 75 MB, and the page's heap holds it once)
			Dna.Data = MakeShared<TArray<uint8>>(MoveTemp(File.Data));
			Dnas.Add(MoveTemp(Dna));
		}
		else if (Ext == TEXT("json"))
		{
			if (File.Data.Num() > 32 * 1024 * 1024)
			{
				// (a MigrationInfo.json is some KB: this much text would take gigabytes to read)
				Ignored.Add(Name);
			}
			else if (Name.Equals(TEXT("exportmanifest.json"), ESearchCase::IgnoreCase))
			{
				ManifestFile = &File;
			}
			else if (Name.Equals(TEXT("migrationinfo.json"), ESearchCase::IgnoreCase) || MwhMigration::LooksLikeMigrationInfo(TextOf(File.Data)))
			{
				if (!MigrationFile)
				{
					MigrationFile = &File;
				}
				else
				{
					OtherMigrations.Add(&File);
				}
			}
			else
			{
				bOtherJson = true;
				Ignored.Add(Name);
			}
		}
		else if (Ext == TEXT("uasset") || Ext == TEXT("uexp") || Ext == TEXT("ubulk") || Ext == TEXT("umap"))
		{
			bUAsset = true;
		}
		else if (Ext == TEXT("fbx") || Ext == TEXT("obj") || Ext == TEXT("glb") || Ext == TEXT("gltf") || Ext == TEXT("ply") || Ext == TEXT("usd") || Ext == TEXT("usdz")
			|| Ext == TEXT("abc") || Ext == TEXT("stl"))
		{
			bMesh = true;
			// (from an archive: files of these two kinds that came by themselves were read as meshes, AMwhSculptPlayerController::ImportFiles)
			bOwnMesh = bOwnMesh || Ext == TEXT("glb") || Ext == TEXT("obj");
		}
		else
		{
			Ignored.Add(Name);
		}
	}

	// 3. A character file of this port: everything exactly as saved
	if (CharacterFile)
	{
		FString Why;
		if (!MwhCharacterFile::Unpack(CharacterFile->Data, Plan.Document, Why))
		{
			Plan.Error = FString::Printf(TEXT("%s cannot be imported: %s."), *Leaf(CharacterFile->Name), *Why);
			return Plan;
		}
		Plan.Kind = EMwhImportKind::Character;
		Plan.Name = Plan.Document.Name.IsEmpty() ? StemOf(CharacterFile->Name) : Plan.Document.Name;
		Plan.Document.Name = Plan.Name;
		Plan.Summary = FString::Printf(TEXT("a MetaWebHuman character file (%s)"), *SizeText(CharacterFile->Data.Num()));
		if (!Dnas.IsEmpty() || MigrationFile)
		{
			Plan.Notes.Add(TEXT("The DNA files beside the character file were left out: it holds the whole character."));
		}
		return Plan;
	}

	// 4. A MetaHuman of the old Creator (a Bridge or Fab download): its head DNA and MigrationInfo.json
	if (MigrationFile)
	{
		// the head that goes with the MigrationInfo.json: the one in its folder (the download's SourceAssets), else the first head given
		const FDna* Head = nullptr;
		bool bSameFolder = false;
		for (const FDna& Dna : Dnas)
		{
			if (Dna.Kind != EDnaKind::Head)
			{
				continue;
			}
			if (Folder(Dna.Name) == Folder(MigrationFile->Name))
			{
				if (!bSameFolder)
				{
					Head = &Dna;
					bSameFolder = true;
				}
			}
			else if (!Head)
			{
				Head = &Dna;
			}
		}
		if (!Head)
		{
			Plan.Error = Dnas.IsEmpty()
				? TEXT("MigrationInfo.json needs the MetaHuman's .dna file with it. In a Bridge or Fab download it is next to it, in the SourceAssets folder (for example MyCharacter.dna beside MigrationInfo.json). Bring both files, or the whole folder.")
				: TEXT("MigrationInfo.json needs the MetaHuman's head .dna file with it, and the .dna files given are not a MetaHuman head.");
			return Plan;
		}
		FString Why;
		if (!MwhMigration::Parse(TextOf(MigrationFile->Data), Plan.Migration, Why))
		{
			Plan.Error = Why + TEXT(".");
			return Plan;
		}
		Plan.Kind = EMwhImportKind::Legacy;
		Plan.Name = StemOf(Head->Name);
		Plan.HeadDna = Head->Data;
		Plan.HeadName = Leaf(Head->Name);
		Plan.Summary = FString::Printf(TEXT("a MetaHuman from the old Creator (a Bridge or Fab download): %s (%s) and MigrationInfo.json"), *Leaf(Head->Name),
			*SizeText(Head->Data->Num()));
		for (const FString& Warning : Plan.Migration.Warnings)
		{
			Plan.Notes.Add(Warning);
		}
		// what was given besides the one character that is imported: said, never dropped without a word
		TArray<FString> LeftOut;
		bool bBodyDna = false;
		for (const FDna& Dna : Dnas)
		{
			if (&Dna == Head)
			{
				continue;
			}
			if (Dna.Kind == EDnaKind::Body)
			{
				bBodyDna = true;
			}
			else if (Dna.Kind == EDnaKind::Unknown)
			{
				Plan.Notes.Add(FString::Printf(TEXT("%s was left out: it is not a MetaHuman head or body DNA."), *Leaf(Dna.Name)));
			}
			else
			{
				LeftOut.Add(Dna.Name);
			}
		}
		for (const FMwhFile* Other : OtherMigrations)
		{
			LeftOut.Add(Other->Name);
		}
		if (!LeftOut.IsEmpty())
		{
			Plan.Notes.Add(FString::Printf(TEXT("%s imported; %s left out: one character is imported at a time (give one character's files, or one download folder)."),
				*Plan.Name, *FString::Join(LeftOut, TEXT(", "))));
		}
		if (bBodyDna)
		{
			Plan.Notes.Add(TEXT("Only the head DNA is used: a MetaHuman of the old Creator has one of the 18 fixed bodies, which MigrationInfo.json names."));
		}
		// (MigrationInfo.json carries no name: the two files belong together when they are in one folder, and when they were given as bare
		//  files that is the visitor's word)
		if (!bSameFolder && !Folder(Head->Name).IsEmpty() && !Folder(MigrationFile->Name).IsEmpty())
		{
			Plan.Notes.Add(FString::Printf(TEXT("%s and %s are in different folders: check that they are the same character's (a download's SourceAssets folder holds both)."),
				*Leaf(Head->Name), *Leaf(MigrationFile->Name)));
		}
		else if (Folder(Head->Name).IsEmpty() && Folder(MigrationFile->Name).IsEmpty())
		{
			Plan.Notes.Add(FString::Printf(TEXT("MigrationInfo.json carries no name: it was taken as %s's because they were given together; both must come from the same download."),
				*Plan.Name));
		}
		NoteIgnored();
		return Plan;
	}

	// 5. The Creator's DCC export: its manifest names the head and the body DNA
	if (ManifestFile || (bSawZip && Dnas.ContainsByPredicate([](const FDna& D) { return Leaf(D.Name).Equals(TEXT("head.dna"), ESearchCase::IgnoreCase); })))
	{
		FString HeadName = TEXT("head.dna"), BodyName = TEXT("body.dna"), CharacterName;
		if (ManifestFile)
		{
			if (const TSharedPtr<FJsonObject> Root = MwhIO::ParseJson(TextOf(ManifestFile->Data)))
			{
				// (the Creator writes its keys with a small first letter; this port's packages before cycle 8 had a capital one)
				if (!Root->TryGetStringField(TEXT("metaHumanName"), CharacterName))
				{
					Root->TryGetStringField(TEXT("MetaHumanName"), CharacterName);
				}
				const TSharedPtr<FJsonObject>* DnaObject = nullptr;
				if ((Root->TryGetObjectField(TEXT("dna"), DnaObject) || Root->TryGetObjectField(TEXT("Dna"), DnaObject)) && DnaObject)
				{
					FString Value;
					if (((*DnaObject)->TryGetStringField(TEXT("head"), Value) || (*DnaObject)->TryGetStringField(TEXT("Head"), Value)) && !Value.IsEmpty())
					{
						HeadName = Value;
					}
					if (((*DnaObject)->TryGetStringField(TEXT("body"), Value) || (*DnaObject)->TryGetStringField(TEXT("Body"), Value)) && !Value.IsEmpty())
					{
						BodyName = Value;
					}
				}
			}
		}
		const FDna* Head = Dnas.FindByPredicate([&](const FDna& D) { return Leaf(D.Name).Equals(Leaf(HeadName), ESearchCase::IgnoreCase) || D.Kind == EDnaKind::Head; });
		const FDna* Body = Dnas.FindByPredicate([&](const FDna& D) { return Leaf(D.Name).Equals(Leaf(BodyName), ESearchCase::IgnoreCase) || D.Kind == EDnaKind::Body; });
		if (!Head || Head->Kind != EDnaKind::Head)
		{
			Plan.Error = TEXT("This looks like a MetaHuman Creator DCC export, but its head DNA (head.dna) is missing or is not a MetaHuman head.");
			return Plan;
		}
		if (Body && Body->Kind != EDnaKind::Body)
		{
			// (a body DNA that is there and cannot be read: the import stops, since the head would be fitted to the body that is on screen,
			//  which is another character's; a package without a body DNA is a different case, below)
			Plan.Error = FString::Printf(TEXT("%s is in this export but cannot be read as a MetaHuman body DNA (a body DNA holds the body mesh, or the combined head and body mesh of a fixed body type). Nothing was imported, so the head is not fitted to a body that is not this character's. Bring the head DNA alone to keep the body on screen."),
				*Leaf(Body->Name));
			return Plan;
		}
		Plan.Kind = EMwhImportKind::DccPackage;
		Plan.Name = CharacterName.IsEmpty() ? StemOf(All.Num() ? All[0].Name : FString(TEXT("MetaHuman"))) : CharacterName;
		Plan.HeadDna = Head->Data;
		Plan.HeadName = Leaf(Head->Name);
		if (Body)
		{
			Plan.BodyDna = Body->Data;
			Plan.BodyName = Leaf(Body->Name);
		}
		else
		{
			Plan.Notes.Add(TEXT("The export has no body DNA file (body.dna): the head is fitted to the body on screen."));
		}
		Plan.Summary = FString::Printf(TEXT("a MetaHuman Creator DCC export: head DNA (%s)%s"), *SizeText(Head->Data->Num()),
			Plan.BodyDna.IsValid() ? *FString::Printf(TEXT(" and body DNA (%s)"), *SizeText(Plan.BodyDna->Num())) : TEXT(""));
		Plan.Notes.Add(TEXT("The export's texture maps are left out: the skin is made here (the look is set in Materials)."));
		return Plan;
	}

	// 6. Plain DNA files
	if (!Dnas.IsEmpty())
	{
		const FDna* Head = nullptr;
		const FDna* Body = nullptr;
		for (const FDna& Dna : Dnas)
		{
			if (Dna.Kind == EDnaKind::Head && !Head)
			{
				Head = &Dna;
			}
			else if (Dna.Kind == EDnaKind::Body && !Body)
			{
				Body = &Dna;
			}
			else if (Dna.Kind == EDnaKind::Unknown)
			{
				Plan.Notes.Add(FString::Printf(TEXT("%s was left out: it is not a MetaHuman head or body DNA."), *Leaf(Dna.Name)));
			}
			else
			{
				Plan.Notes.Add(FString::Printf(TEXT("%s was left out: one %s DNA is imported at a time."), *Leaf(Dna.Name), Dna.Kind == EDnaKind::Head ? TEXT("head") : TEXT("body")));
			}
		}
		if (!Head && !Body)
		{
			Plan.Error = TEXT("These DNA files are not a MetaHuman head or body (a MetaHuman head DNA holds the meshes head, teeth and eyes; a body DNA holds the body mesh).");
			return Plan;
		}
		Plan.Kind = EMwhImportKind::Dna;
		// ("<Name>_head.dna" and "<Name>_body.dna" are the DNA export's names)
		Plan.Name = StemOf((Head ? Head : Body)->Name);
		for (const TCHAR* Suffix : { TEXT("_head"), TEXT("_Head"), TEXT("_body"), TEXT("_Body") })
		{
			if (Plan.Name.Len() > FCString::Strlen(Suffix) && Plan.Name.EndsWith(Suffix))
			{
				Plan.Name.LeftChopInline(FCString::Strlen(Suffix));
				break;
			}
		}
		if (Head)
		{
			Plan.HeadDna = Head->Data;
			Plan.HeadName = Leaf(Head->Name);
		}
		if (Body)
		{
			Plan.BodyDna = Body->Data;
			Plan.BodyName = Leaf(Body->Name);
		}
		NoteIgnored();
		Plan.Summary = FString::Printf(TEXT("%s%s%s"), Head ? *FString::Printf(TEXT("head DNA %s (%s)"), *Leaf(Head->Name), *SizeText(Head->Data->Num())) : TEXT(""),
			Head && Body ? TEXT(" and ") : TEXT(""), Body ? *FString::Printf(TEXT("body DNA %s (%s)"), *Leaf(Body->Name), *SizeText(Body->Data->Num())) : TEXT(""));
		return Plan;
	}

	// 7. Nothing this port reads
	if (bUAsset)
	{
		Plan.Error = UassetMessage();
	}
	else if (bMesh)
	{
		Plan.Error = bOwnMesh ? FString(TEXT("This ZIP holds mesh files (.glb, .obj). Unpack it and bring the mesh file itself.")) : MeshMessage();
	}
	else if (bOtherJson)
	{
		Plan.Error = TEXT("This JSON file is not a MetaHuman MigrationInfo.json (it has no face, skin and groom sections), and there is no .dna file with it.");
	}
	else
	{
		Plan.Error = UnreadableMessage();
	}
	return Plan;
}
