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
		/** Write: stored as it is, for data that is packed already (a PNG, a .mwh): deflating it again takes a second and saves nothing */
		bool bStore = false;
	};

	/** Whether the bytes start as a ZIP file does */
	METAWEBHUMAN_API bool LooksLikeZip(TConstArrayView<uint8> Bytes);

	/** Reads every file of the archive (folders are skipped); false with a plain-words reason when the archive is damaged or uses
	 *  something this reader does not support. Wanted (a path inside the archive): the files to unpack; the others come as names, without
	 *  their data, whatever they hold. MostBytes: what the files unpacked may take together (0: the reader's own limit) */
	METAWEBHUMAN_API bool Read(TConstArrayView<uint8> Bytes, TArray<FEntry>& OutEntries, FString& OutError, TFunction<bool(const FString&)> Wanted = nullptr,
		int64 MostBytes = 0);

	/** Writes the entries as one archive; bDeflate off stores them (already compressed data: PNG, a deflated state) */
	METAWEBHUMAN_API bool Write(const TArray<FEntry>& Entries, TArray<uint8>& OutBytes, bool bDeflate = true);

	/** The entry of that name (case-insensitive); null when there is none */
	inline FEntry* Find(TArrayView<FEntry> Entries, const TCHAR* Name)
	{
		return Entries.FindByPredicate([Name](const FEntry& Entry) { return Entry.Name.Equals(Name, ESearchCase::IgnoreCase); });
	}
}
