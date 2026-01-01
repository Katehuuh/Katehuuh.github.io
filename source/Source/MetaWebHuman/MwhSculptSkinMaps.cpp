// The controller's part of Materials > Texture & Material Overrides: the visitor picks a file for one of the skin's maps, it is checked and unpacked, and then
// it goes into the look as one step of the history (UMwhFaceAppearance::TickOwnMaps puts it on the skin in the same frame's tick). The tool's Show Teeth too

#include "Misc/Paths.h"
#include "MwhImport.h"
#include "MwhLiveFace.h"
#include "MwhPage.h"
#include "MwhSculptPlayerController.h"
#include "MwhSkinMaps.h"
#include "SMwhCreatorPanel.h"

namespace MwhSculptSkinMaps
{
	/** What the history calls the step of a map */
	static FString StepName(int32 Map)
	{
		return FString::Printf(TEXT("%s Override"), MwhSkinMaps::Get(Map).Label);
	}

	static bool IsPicture(const FString& Name)
	{
		const FString Extension = FPaths::GetExtension(Name).ToLower();
		return Extension == TEXT("png") || Extension == TEXT("jpg") || Extension == TEXT("jpeg");
	}
}

void AMwhSculptPlayerController::PickSkinMap(int32 Map)
{
	SkinMapMessage.Reset();
	if (!MwhPage::CanTransferFiles())
	{
		SkinMapMessage = TEXT("Choosing files needs the web page. A native run takes paths (mwh.ownmap <map> <path>).");
		return;
	}
	if (IsImporting())
	{
		// (the files on their way would be taken for this row's)
		SkinMapMessage = TEXT("A file is still being read. Try again in a moment.");
		return;
	}
	SkinMapPick = Map;
	MwhPage::PickMapFile();
}

bool AMwhSculptPlayerController::IsSkinMapUnderWay(int32 Map) const
{
	return (bFilesReading && SkinMapPick == Map) || SkinMapsUnderWay.ContainsByPredicate([Map](const FSkinMapUnderWay& File) { return File.Map == Map; });
}

void AMwhSculptPlayerController::DropSkinMapsUnderWay(int32 Map)
{
	if (SkinMapsUnderWay.RemoveAll([Map](const FSkinMapUnderWay& File) { return Map == INDEX_NONE || File.Map == Map; }) > 0)
	{
		// (their pixels go; one that is still wanted is unpacked anew)
		MwhSkinMaps::DropPixels();
	}
}

bool AMwhSculptPlayerController::TakeSkinMapFile(TArray<FMwhFile>& Files, const FString& Skipped)
{
	// (the page does not say that a picker was closed without a choice: what comes next may be a character's files, dropped on the page. Pictures come from
	// this tool's picker alone, one at a time)
	const int32 Map = SkinMapPick;
	const bool bPicture = Files.Num() == 1 && MwhSculptSkinMaps::IsPicture(Files[0].Name);
	const bool bTooBig = Files.IsEmpty() && Skipped.StartsWith(TEXT("toobig: ")) && (Skipped.Contains(TEXT(".png (")) || Skipped.Contains(TEXT(".jpg (")) || Skipped.Contains(TEXT(".jpeg (")));
	SkinMapPick = INDEX_NONE;
	if (Map == INDEX_NONE || (!bPicture && !bTooBig))
	{
		return false;
	}
	if (bTooBig)
	{
		SkinMapMessage = FString::Printf(TEXT("The picture is over %d MB."), int32(MwhSkinMaps::MostBytes >> 20));
		return true;
	}
	SetSkinMap(Map, MoveTemp(Files[0]));
	return true;
}

void AMwhSculptPlayerController::SetSkinMap(int32 Map, FMwhFile&& File)
{
	SkinMapMessage.Reset();
	const FString Name = FPaths::GetCleanFilename(File.Name);
	int32 Side = 0;
	if (!MwhSkinMaps::Check(File.Data, Name, Side, SkinMapMessage))
	{
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OWN_MAP_REFUSED %s %s"), MwhSkinMaps::Get(Map).Name, *SkinMapMessage));
		return;
	}
	DropSkinMapsUnderWay(Map);
	FSkinMapUnderWay Next;
	Next.Map = Map;
	Next.File = Name;
	Next.Key = MwhSkinMaps::Keep(MoveTemp(File.Data));
	const FMwhSkinMapOverride* Now = MwhSkinMaps::Of(GetLook().SkinSettings.TextureMaterialOverrides, Map);
	if (Now && Now->Key == Next.Key)
	{
		// (the file that map has already: no step, and nothing to unpack)
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OWN_MAP_SAME %s %s"), MwhSkinMaps::Get(Map).Name, *Name));
		return;
	}
	SkinMapsUnderWay.Add(MoveTemp(Next));
}

void AMwhSculptPlayerController::TickSkinMaps()
{
	if (SkinMapsUnderWay.IsEmpty())
	{
		return;
	}
	// (unpacked first: a damaged file never becomes a step of the history, and the map shows in the frame its step is made. They are unpacked one after the
	// other, in the order they were picked in; one step a frame)
	const FSkinMapUnderWay File = SkinMapsUnderWay[0];
	const int32 Map = File.Map;
	FString Why;
	const MwhSkinMaps::EState State = MwhSkinMaps::Request(File.Key, Map, &Why);
	if (State == MwhSkinMaps::EState::Failed)
	{
		SkinMapMessage = FString::Printf(TEXT("%s %s."), *File.File, *Why);
		MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_OWN_MAP_REFUSED %s %s"), MwhSkinMaps::Get(Map).Name, *SkinMapMessage));
		SkinMapsUnderWay.RemoveAt(0);
		return;
	}
	if (State == MwhSkinMaps::EState::Working || IsHolding() || IsHistoryBusy() || IsImporting() || !GetFace())
	{
		return;
	}
	SkinMapsUnderWay.RemoveAt(0);
	FMwhFaceLook Edited = GetLook();
	TArray<FMwhSkinMapOverride>& Maps = Edited.SkinSettings.TextureMaterialOverrides.Maps;
	const TCHAR* Name = MwhSkinMaps::Get(Map).Name;
	FMwhSkinMapOverride* Own = Maps.FindByPredicate([Name](const FMwhSkinMapOverride& M) { return M.Map == Name; });
	if (!Own)
	{
		Own = &Maps.AddDefaulted_GetRef();
		Own->Map = Name;
	}
	Own->Key = File.Key;
	Own->File = File.File;
	BeginEdit(MwhSculptSkinMaps::StepName(Map));
	ChangeLook(Edited);
	if (!Edited.SkinSettings.TextureMaterialOverrides.bEnableTextureOverrides)
	{
		// (switched off meanwhile: nobody takes the pixels now)
		MwhSkinMaps::DropPixels();
	}
	// (the grey topology head has no skin to show it on)
	if (PreviewMaterial == EPreviewMaterial::Topology)
	{
		ShowSkinMaterial();
	}
}

void AMwhSculptPlayerController::ClearSkinMap(int32 Map)
{
	SkinMapMessage.Reset();
	DropSkinMapsUnderWay(Map);
	FMwhFaceLook Edited = GetLook();
	const TCHAR* Name = MwhSkinMaps::Get(Map).Name;
	if (Edited.SkinSettings.TextureMaterialOverrides.Maps.RemoveAll([Name](const FMwhSkinMapOverride& M) { return M.Map == Name; }) > 0)
	{
		BeginEdit(MwhSculptSkinMaps::StepName(Map));
		ChangeLook(Edited);
	}
}

void AMwhSculptPlayerController::SetOverrideTeeth(bool bOn)
{
	const bool bWasTeeth = IsTeethSubToolShown();
	bOverrideTeeth = bOn;
	SyncTeethExpression(bWasTeeth);
}
