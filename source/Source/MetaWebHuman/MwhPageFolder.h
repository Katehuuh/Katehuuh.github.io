#pragma once

#include "CoreMinimal.h"

/** Files written one by one into a folder of the visitor's (DCC Export without Compress in Zip File), with the browser's own folder dialog. Only Chrome and
 *  Edge on a computer have it; the others get one ZIP file */
namespace MwhPage
{
	/** Whether this page can write into a folder the visitor picks; false natively */
	bool CanSaveToFolder();

	/** Asks the visitor for the folder. It answers only to a click of the visitor's just before (the browser's rule); PollSaveFolder says how it ended */
	void PickSaveFolder();
	enum class EFolderState : uint8 { None, Asking, Ready, Cancelled };
	EFolderState PollSaveFolder();

	/** Starts writing a file into the picked folder; Path may name folders below it ("Ada/Maps/Head_Normal.png"), which are made. The bytes are copied. A
	 *  file of that name is replaced */
	void SaveToFolder(const FString& Path, const uint8* Data, int64 Num);
	/** How many of those files are still being written, and how many could not be (since the folder was picked) */
	int32 FilesBeingSaved(int32& OutFailed);
	/** The folder is let go: a later export asks again */
	void ReleaseSaveFolder();
}
