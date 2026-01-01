#pragma once

#include "CoreMinimal.h"

/**
 * A small ZIP reader and writer (import and export, Docs/IMPORT_EXPORT.md): the character files of this port (.mwh) are ZIPs, the
 * Creator's DCC export is one, and a downloaded bundle is one. Entries are stored or deflated (zlib's raw deflate, as every
 * ZIP tool writes them); no encryption, no ZIP64 (a file over 4 GB or a ZIP with over 65535 entries is refused).
 */
namespace MwhZip
{
	struct FEntry
	{
		/** The path inside the archive, forward slashes */
		FString Name;
		TArray<uint8> Data;
	};

	/** Whether the bytes start as a ZIP file does */
	METAWEBHUMAN_API bool LooksLikeZip(TConstArrayView<uint8> Bytes);

	/** Reads every file of the archive (folders are skipped); false with a plain-words reason when the archive is damaged or uses
	 *  something this reader does not support */
	METAWEBHUMAN_API bool Read(TConstArrayView<uint8> Bytes, TArray<FEntry>& OutEntries, FString& OutError);

	/** Writes the entries as one archive; bDeflate off stores them (already compressed data: PNG, a deflated state) */
	METAWEBHUMAN_API bool Write(const TArray<FEntry>& Entries, TArray<uint8>& OutBytes, bool bDeflate = true);

	/** The entry of that name (case-insensitive); null when there is none */
	inline FEntry* Find(TArrayView<FEntry> Entries, const TCHAR* Name)
	{
		return Entries.FindByPredicate([Name](const FEntry& Entry) { return Entry.Name.Equals(Name, ESearchCase::IgnoreCase); });
	}
}
