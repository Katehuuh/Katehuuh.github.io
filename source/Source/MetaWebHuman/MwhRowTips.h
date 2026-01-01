#pragma once

#include "CoreMinimal.h"

enum class EMwhPanel : uint8;

/** One row's tooltip: where the row is (a tool's rows, or a section whose rows are named with it), its label as the panel shows it, the text */
struct FMwhRowTip
{
	const TCHAR* Where;
	const TCHAR* Label;
	const TCHAR* Tip;
};

/**
 * The tooltips of the panel's rows, in one table (MwhRowTips.cpp). A row gets its text by its label: the panel's row helpers ask for it, so a new row
 * needs a line in the table and nothing else. A text says in at most two short sentences what changes when the value goes up.
 */
namespace MwhRowTips
{
	/** The table's line for a label (any casing) in one place; null when there is none */
	const FMwhRowTip* Find(const TCHAR* Where, const FString& Label);
	/** A body measurement's line. Its Label is the name as the Creator writes it: an FName keeps the casing it was first made with in the process, and
	 *  "Waist" and "Neck" are also bone names ("waist", "neck") */
	const FMwhRowTip* FindMeasurement(FName Name);
	/** The text of a row of a tool: the section's line first (Section: the name the history puts before a label that the tool has twice, "Freckles"
	 *  Saturation; empty: none), then the tool's. Empty when the table has none */
	FText Of(EMwhPanel Tool, const FString& Label, const FString& Section = FString());
}
