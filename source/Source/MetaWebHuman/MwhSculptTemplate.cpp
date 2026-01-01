// The Creator's From Template: mesh files for the head, its eyes and teeth and the body (Docs/IMPORT_EXPORT.md). The files are read and looked through
// here as soon as they are chosen; Apply makes an import of them (MwhSculptIO.cpp: FImportJob's Match stage and on)

#include "MwhSculptPlayerController.h"

#include "Misc/Paths.h"
#include "MwhFaceRig.h"
#include "MwhImport.h"
#include "MwhLiveFace.h"
#include "MwhMeshFile.h"
#include "MwhPage.h"
#include "MwhTemplateMatch.h"

namespace
{
	constexpr int32 NumTemplateSlots = int32(EMwhTemplateSlot::Num);

	/** "head, left eye, right eye and teeth" */
	FString JoinNames(const TArray<FString>& Names)
	{
		FString Text;
		for (int32 Index = 0; Index < Names.Num(); ++Index)
		{
			Text += (Index == 0 ? TEXT("") : Index == Names.Num() - 1 ? TEXT(" and ") : TEXT(", ")) + Names[Index];
		}
		return Text;
	}
}

void AMwhSculptPlayerController::OpenTemplateTool(bool bOpen)
{
	if (bTemplateTool == bOpen)
	{
		return;
	}
	bTemplateTool = bOpen;
	if (PanelWidget.IsValid() && GetPanel() == EMwhPanel::Import)
	{
		PanelWidget->Refresh();
	}
}

void AMwhSculptPlayerController::PickTemplateFile(EMwhTemplateSlot Slot)
{
	PickImportFiles(/*bFolder*/ false);
	TemplatePick = MwhPage::CanTransferFiles() ? Slot : EMwhTemplateSlot::Num;
}

void AMwhSculptPlayerController::ClearTemplateFile(EMwhTemplateSlot Slot)
{
	const TSharedPtr<const FMwhMeshFile> File = TemplateFiles[Slot];
	TemplateFiles[Slot].Reset();
	if (Slot == EMwhTemplateSlot::Head)
	{
		// (the eyes and teeth that came with the head go with it)
		for (const EMwhTemplateSlot Part : { EMwhTemplateSlot::LeftEye, EMwhTemplateSlot::RightEye, EMwhTemplateSlot::Teeth })
		{
			if (TemplateFiles[Part] == File)
			{
				TemplateFiles[Part].Reset();
			}
		}
	}
}

void AMwhSculptPlayerController::ReadTemplateFiles(TArray<FMwhFile>&& Files, EMwhTemplateSlot Slot, const FString& Skipped)
{
	AMwhLiveFace* Face = GetFace();
	if (!Face || Files.IsEmpty())
	{
		return;
	}
	if (bTemplateReading)
	{
		SetIOMessage(TEXT("Another file is still being read. Try again in a moment."), true, true);
		ShowToast(TEXT("Another file is still being read. Try again in a moment."), 3.0);
		return;
	}
	const bool bAll = Slot == EMwhTemplateSlot::Num;
	const bool bBody = bAll || Slot == EMwhTemplateSlot::Body;
	if (bBody && !Face->IsBodyReady())
	{
		// (a file dropped may hold a body: looked at without the body's model it would be told that it holds no head)
		Face->LoadBody();
		const FString Why = Face->GetBodyStatus() == AMwhLiveFace::EBodyStatus::Failed ? TEXT("The body could not be loaded, and a mesh is put on with it. Reload the page and try again.")
			: TEXT("The body is still loading. Try the file again in a moment.");
		SetIOMessage(Why, true, true);
		ShowToast(Why, 4.0);
		++ImportsFinished;
		return;
	}
	struct FReading
	{
		TArray<FMwhFile> Files;
		FMwhTemplateFiles Found;
		/** Why the first file that would not do was not taken */
		FString Error;
		/** What the page left out beside these files */
		FString LeftOut;
	};
	const TSharedRef<FReading> Reading = MakeShared<FReading>();
	Reading->Files = MoveTemp(Files);
	if (Skipped.Contains(TEXT("fbx")) || Skipped.Contains(TEXT("gltf")))
	{
		Reading->LeftOut = TEXT("The .fbx and .gltf files were left out: of meshes, only .glb and .obj can be read here.");
	}
	else if (Skipped.Contains(TEXT("toobig")) || Skipped.Contains(TEXT("toomuch")))
	{
		Reading->LeftOut = TEXT("A file was left out: it is too large.");
	}
	const FString FirstName = FPaths::GetCleanFilename(Reading->Files[0].Name);
	FMwhRigRequest Paths;
	Face->FillRigPaths(Paths);
	OpenTemplateTool(true);
	bTemplateReading = true;
	SetIOMessage(FString::Printf(TEXT("Reading %s..."), *FirstName), false, true);
	TWeakObjectPtr<AMwhSculptPlayerController> Weak(this);
	Face->RunModelJob([Reading, Slot, bAll, bBody, bByUvs = TemplateOptions.bMatchByUvs, Archetype = Paths.BodyArchetypeDna](FMwhFaceModel& FaceModel, FMwhBodyModel* BodyModel, FMwhFaceRig&)
		{
			MwhTemplate::FReferences References;
			if (!References.Read(FaceModel, BodyModel, Archetype, bBody && BodyModel, Reading->Error))
			{
				return;
			}
			auto Refuse = [&Reading](const FString& Why)
			{
				Reading->Error = Reading->Error.IsEmpty() ? Why : Reading->Error;
			};
			for (FMwhFile& Given : Reading->Files)
			{
				FString Why;
				const TSharedRef<FMwhMeshFile> File = MakeShared<FMwhMeshFile>();
				const bool bRead = FMwhMeshFile::Read(Given.Data, Given.Name, *File, Why);
				Given.Data.Empty();
				if (!bRead)
				{
					Refuse(Why);
					continue;
				}
				bool bUsed = false;
				for (int32 Index = 0; Index < NumTemplateSlots; ++Index)
				{
					const EMwhTemplateSlot Part = EMwhTemplateSlot(Index);
					const bool bAsked = bAll || Part == Slot || (Slot == EMwhTemplateSlot::Head && Part != EMwhTemplateSlot::Body);
					if (bAsked && !Reading->Found[Part].IsValid() && References[Part].NumVertices > 0 && MwhTemplate::Holds(*File, Part, References[Part]))
					{
						Reading->Found[Part] = File;
						bUsed = true;
					}
				}
				for (const EMwhTemplateSlot Part : { EMwhTemplateSlot::Head, EMwhTemplateSlot::Body })
				{
					// (a body with its legs cut off, beside a good head: it is not left out without a word)
					const int32 Missing = bAll && !Reading->Found[Part].IsValid() && References[Part].NumVertices > 0 ? MwhTemplate::MissingIn(*File, References[Part]) : 0;
					if (Missing > 0)
					{
						Refuse(FString::Printf(TEXT("%s: %d of the %d vertices of a MetaHuman's %s are missing, so its %s was not taken. No vertex may be removed, and the UVs must stay as they were."),
							*File->Name, Missing, References[Part].NumVertices, MwhTemplate::SlotName(Part), MwhTemplate::SlotName(Part)));
					}
				}
				const EMwhTemplateSlot Wanted = bAll ? EMwhTemplateSlot::Head : Slot;
				if (bAll ? !bUsed : !Reading->Found[Slot].IsValid())
				{
					// (what is wrong with it is what a match says. One that works after all is an eye from the other side, chosen for this one)
					FMwhTemplateFiles One;
					One[Wanted] = File;
					FMwhTemplateVertices Unused;
					if (!MwhTemplate::Match(One, References, bByUvs, Unused, Why))
					{
						Refuse(Why);
					}
					else
					{
						Reading->Found[Wanted] = File;
					}
				}
			}
		},
		[Weak, Reading, Slot, bAll, FirstName]()
		{
			AMwhSculptPlayerController* Self = Weak.Get();
			if (!Self)
			{
				return;
			}
			Self->bTemplateReading = false;
			const FString Note = Reading->Error + (Reading->Error.IsEmpty() || Reading->LeftOut.IsEmpty() ? TEXT("") : TEXT("\n")) + Reading->LeftOut;
			TArray<FString> Names;
			FString FileName;
			for (int32 Index = 0; Index < NumTemplateSlots; ++Index)
			{
				if (Reading->Found.Slots[Index].IsValid())
				{
					FileName = FileName.IsEmpty() ? Reading->Found.Slots[Index]->Name : FileName;
					Names.Add(MwhTemplate::SlotName(EMwhTemplateSlot(Index)));
				}
			}
			if (Names.IsEmpty() || (!bAll && !Reading->Found[Slot].IsValid()))
			{
				Self->SetIOMessage(Reading->Error.IsEmpty() ? FString::Printf(TEXT("%s could not be looked through now. Try again in a moment."), *FirstName) : Note, true, true);
				Self->ShowToast(TEXT("Nothing was imported: see the Import panel"), 4.0);
				++Self->ImportsFinished;
				return;
			}
			if (bAll)
			{
				// (a drop is an import of its own: what other files waited for is not mixed in)
				Self->TemplateFiles = Reading->Found;
			}
			else
			{
				Self->ClearTemplateFile(Slot);
				for (int32 Index = 0; Index < NumTemplateSlots; ++Index)
				{
					if (Reading->Found.Slots[Index].IsValid())
					{
						Self->TemplateFiles.Slots[Index] = Reading->Found.Slots[Index];
					}
				}
			}
			if (bAll && !Self->ImportJob.IsValid() && !Self->ExportJob.IsValid() && !Self->IsHolding())
			{
				Self->TemplateOptions.bReplace = false;
				if (Self->PanelWidget.IsValid() && Self->GetPanel() == EMwhPanel::Import)
				{
					Self->PanelWidget->Refresh();
				}
				Self->ApplyTemplate(Note);
				return;
			}
			Self->SetIOMessage(FString::Printf(TEXT("%s: %s found. Press Apply to reshape the character.%s%s"), *FileName, *JoinNames(Names), Note.IsEmpty() ? TEXT("") : TEXT("\n"),
				*Note), false, true);
			++Self->ImportsFinished;
		});
}

bool AMwhSculptPlayerController::CanApplyTemplate() const
{
	// (Replace is the body's: its mesh; the head's gives only the neck)
	return TemplateOptions.bReplace ? TemplateFiles[EMwhTemplateSlot::Body].IsValid() && TemplateOptions.bReplaceMesh
		: TemplateFiles[EMwhTemplateSlot::Head].IsValid() || (TemplateFiles[EMwhTemplateSlot::Body].IsValid() && !TemplateOptions.bIsolateHead);
}

void AMwhSculptPlayerController::ApplyTemplate(const FString& Note)
{
	if (!CanApplyTemplate())
	{
		if (TemplateFiles.HasAny())
		{
			// (a drop: Note says what is wrong with a head that was not taken, and comes first)
			const FString Why = TemplateFiles[EMwhTemplateSlot::Body].IsValid() && !TemplateOptions.bReplace
				? TEXT("Isolate Head from Body is on, so a body mesh is not used: turn it off, or choose a Head Mesh too.")
				: TEXT("Eyes and teeth go on with their head: choose a Head Mesh too.");
			SetIOMessage(Note.IsEmpty() ? Why : Note + TEXT("\n") + Why, true, true);
			ShowToast(TEXT("Nothing was imported: see the Import panel"), 4.0);
			++ImportsFinished;
		}
		return;
	}
	if (RefuseImport())
	{
		return;
	}
	const TSharedPtr<const FMwhMeshFile>& Head = TemplateFiles[EMwhTemplateSlot::Head];
	const TSharedPtr<const FMwhMeshFile>& Body = TemplateFiles[EMwhTemplateSlot::Body];
	const FString First = Head.IsValid() && !TemplateOptions.bReplace ? Head->Name : Body.IsValid() ? Body->Name : FString();
	FMwhImportPlan Plan;
	Plan.Kind = EMwhImportKind::Template;
	Plan.Name = MwhImport::StemOf(First);
	Plan.Summary = FString::Printf(TEXT("a mesh file (%s)"), *First);
	if (!Note.IsEmpty())
	{
		Plan.Notes.Add(Note);
	}
	StartImport(MoveTemp(Plan), EImportFrom::Files);
}
