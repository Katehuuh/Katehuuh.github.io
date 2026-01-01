#include "MwhZip.h"

#include "Misc/Compression.h"
#include "MwhIOUtil.h"

// (a named namespace: the module builds as unity files, where two files' unnamed namespaces would meet)
namespace MwhZipImpl
{
	// zlib's raw deflate: the bit window is negative (no zlib header or trailer), as a ZIP entry has it
	constexpr uintptr_t ZipRawDeflate = static_cast<uintptr_t>(static_cast<intptr_t>(-15));

	constexpr uint32 SigLocal = 0x04034b50u;
	constexpr uint32 SigCentral = 0x02014b50u;
	constexpr uint32 SigEnd = 0x06054b50u;

	/** The MS-DOS time and date every entry carries: the format's first day, 1980-01-01 00:00. The same files always make the same archive,
	 *  and an archive says nothing of when it was made. */
	constexpr uint16 DosTime = 0;
	constexpr uint16 DosDate = (1 << 5) | 1;
}

using namespace MwhZipImpl;

bool MwhZip::LooksLikeZip(TConstArrayView<uint8> Bytes)
{
	// a local file header first, or the end record alone (an empty archive)
	return Bytes.Num() >= 22 && (MwhIO::Get32(Bytes.GetData()) == SigLocal || MwhIO::Get32(Bytes.GetData()) == SigEnd);
}

bool MwhZip::Read(TConstArrayView<uint8> Bytes, TArray<FEntry>& OutEntries, FString& OutError, TFunction<bool(const FString&)> Wanted, int64 MostBytes)
{
	using namespace MwhIO;
	OutEntries.Reset();
	const int64 Size = Bytes.Num();
	if (Size < 22)
	{
		OutError = TEXT("the file is too short to be a ZIP archive");
		return false;
	}
	const uint8* Base = Bytes.GetData();
	// the end record: the last 22 bytes, or before a comment of up to 64 KB
	int64 End = INDEX_NONE;
	for (int64 At = Size - 22; At >= FMath::Max<int64>(0, Size - 22 - 65535); --At)
	{
		if (Get32(Base + At) == SigEnd)
		{
			End = At;
			break;
		}
	}
	if (End == INDEX_NONE)
	{
		OutError = TEXT("the ZIP archive has no directory (the file is cut short or is not a ZIP file)");
		return false;
	}
	const int32 Count = Get16(Base + End + 10);
	const uint32 DirSize = Get32(Base + End + 12);
	const uint32 DirOffset = Get32(Base + End + 16);
	if (Count == 0xffff || DirSize == 0xffffffffu || DirOffset == 0xffffffffu)
	{
		OutError = TEXT("the ZIP archive is a ZIP64 one (over 4 GB), which is not supported");
		return false;
	}
	const TCHAR* const DirectoryDamaged = TEXT("the ZIP archive's directory is damaged");
	if (int64(DirOffset) + int64(DirSize) > End)
	{
		OutError = DirectoryDamaged;
		return false;
	}
	// What an entry may unpack to, checked before any memory is taken for it: at most 256 MB an entry and 768 MB in all (the page's heap is 4 GB,
	// 2.5 of it in use at its peak; a MetaHuman's largest file, a DNA, is about 75 MB), and at most what deflate can make of its packed bytes
	// (1032 to 1). An entry past these is damaged or hostile, and refused as damaged
	constexpr int64 MaxEntryBytes = int64(256) << 20;
	constexpr int64 MaxArchiveBytes = int64(768) << 20;
	const int64 MaxTotalBytes = MostBytes > 0 ? FMath::Min(MostBytes, MaxArchiveBytes) : MaxArchiveBytes;
	constexpr int64 MaxDeflateRatio = 1032;
	int64 Total = 0;
	int64 At = DirOffset;
	for (int32 Index = 0; Index < Count; ++Index)
	{
		if (At + 46 > Size || Get32(Base + At) != SigCentral)
		{
			OutError = DirectoryDamaged;
			return false;
		}
		const uint16 Flags = Get16(Base + At + 8);
		const uint16 Method = Get16(Base + At + 10);
		const uint32 Crc = Get32(Base + At + 16);
		const uint32 CompressedSize = Get32(Base + At + 20);
		const uint32 UncompressedSize = Get32(Base + At + 24);
		const uint16 NameLength = Get16(Base + At + 28);
		const uint16 ExtraLength = Get16(Base + At + 30);
		const uint16 CommentLength = Get16(Base + At + 32);
		const uint32 LocalOffset = Get32(Base + At + 42);
		if (At + 46 + NameLength > Size)
		{
			OutError = DirectoryDamaged;
			return false;
		}
		FString Path = FromUtf8(TConstArrayView<uint8>(Base + At + 46, NameLength));
		Path.ReplaceInline(TEXT("\\"), TEXT("/"));
		At += 46 + NameLength + ExtraLength + CommentLength;
		if (Path.EndsWith(TEXT("/")))
		{
			continue;
		}
		if (Wanted && !Wanted(Path))
		{
			OutEntries.AddDefaulted_GetRef().Name = Path;
			continue;
		}
		if (Flags & 1)
		{
			OutError = FString::Printf(TEXT("%s is encrypted, which is not supported"), *Path);
			return false;
		}
		if (CompressedSize == 0xffffffffu || UncompressedSize == 0xffffffffu)
		{
			OutError = FString::Printf(TEXT("%s is over 4 GB, which is not supported"), *Path);
			return false;
		}
		if (int64(LocalOffset) + 30 > Size || Get32(Base + LocalOffset) != SigLocal)
		{
			OutError = FString::Printf(TEXT("%s is damaged (its header is not where the directory says)"), *Path);
			return false;
		}
		const int64 DataAt = int64(LocalOffset) + 30 + Get16(Base + LocalOffset + 26) + Get16(Base + LocalOffset + 28);
		if (DataAt + CompressedSize > Size)
		{
			OutError = FString::Printf(TEXT("%s is cut short"), *Path);
			return false;
		}
		Total += int64(UncompressedSize);
		if (int64(UncompressedSize) <= MaxEntryBytes && Total > MaxTotalBytes)
		{
			OutError = FString::Printf(TEXT("its files take more than %.0f MB together, more than one import can hold (import fewer files at a time)"), double(MaxTotalBytes) / (1024.0 * 1024.0));
			return false;
		}
		if (int64(UncompressedSize) > MaxEntryBytes)
		{
			OutError = FString::Printf(TEXT("%s is damaged (it says it unpacks to %.0f MB, more than a MetaHuman's files hold)"), *Path, double(UncompressedSize) / (1024.0 * 1024.0));
			return false;
		}
		if (Method == 8 && int64(UncompressedSize) > (int64(CompressedSize) + 1) * MaxDeflateRatio)
		{
			OutError = FString::Printf(TEXT("%s is damaged (it does not unpack)"), *Path);
			return false;
		}
		FEntry& Entry = OutEntries.AddDefaulted_GetRef();
		Entry.Name = Path;
		Entry.Data.SetNumUninitialized(UncompressedSize);
		if (Method == 0)
		{
			if (CompressedSize != UncompressedSize)
			{
				OutError = FString::Printf(TEXT("%s is damaged (its sizes disagree)"), *Path);
				return false;
			}
			FMemory::Memcpy(Entry.Data.GetData(), Base + DataAt, UncompressedSize);
		}
		else if (Method == 8)
		{
			if (UncompressedSize > 0 && !FCompression::UncompressMemory(NAME_Zlib, Entry.Data.GetData(), UncompressedSize, Base + DataAt, CompressedSize, COMPRESS_NoFlags, ZipRawDeflate))
			{
				OutError = FString::Printf(TEXT("%s is damaged (it does not unpack)"), *Path);
				return false;
			}
		}
		else
		{
			OutError = FString::Printf(TEXT("%s is packed with a method (%d) this reader does not support"), *Path, int32(Method));
			return false;
		}
		if (FCrc::MemCrc32(Entry.Data.GetData(), Entry.Data.Num()) != Crc)
		{
			OutError = FString::Printf(TEXT("%s is damaged (its checksum is wrong)"), *Path);
			return false;
		}
	}
	return true;
}

bool MwhZip::Write(const TArray<FEntry>& Entries, TArray<uint8>& OutBytes, bool bDeflate)
{
	using namespace MwhIO;
	OutBytes.Reset();
	if (Entries.Num() > 65534)
	{
		return false;
	}
	// (the central directory is written beside the entries, then appended after them)
	TArray<uint8> Directory;
	TArray<uint8> Packed;
	for (const FEntry& Entry : Entries)
	{
		if (Entry.Data.Num() >= 0x7fffffff || int64(OutBytes.Num()) + Entry.Data.Num() >= 0xfffffff0ll)
		{
			return false;
		}
		const FTCHARToUTF8 Name(*Entry.Name);
		const uint32 Crc = FCrc::MemCrc32(Entry.Data.GetData(), Entry.Data.Num());
		const uint32 Offset = uint32(OutBytes.Num());
		TConstArrayView<uint8> Payload = Entry.Data;
		uint16 Method = 0;
		if (bDeflate && !Entry.bStore && Entry.Data.Num() > 64)
		{
			int64 Bound = 0;
			if (FCompression::CompressMemoryBound(NAME_Zlib, Bound, Entry.Data.Num(), ZipRawDeflate))
			{
				Packed.SetNumUninitialized(Bound, EAllowShrinking::No);
				int64 PackedSize = Bound;
				if (FCompression::CompressMemory(NAME_Zlib, Packed.GetData(), PackedSize, Entry.Data.GetData(), Entry.Data.Num(), COMPRESS_BiasSpeed, ZipRawDeflate)
					&& PackedSize < Entry.Data.Num())
				{
					Payload = TConstArrayView<uint8>(Packed.GetData(), int32(PackedSize));
					Method = 8;
				}
			}
		}
		// what the local header and the directory's entry both say: version 2.0, UTF-8 names, the method, the time, the checksum, the sizes,
		// the name's length and no extra field
		auto PutFields = [&](TArray<uint8>& Out)
		{
			Put16(Out, 20);
			Put16(Out, 0x0800);
			Put16(Out, Method);
			Put16(Out, DosTime);
			Put16(Out, DosDate);
			Put32(Out, Crc);
			Put32(Out, uint32(Payload.Num()));
			Put32(Out, uint32(Entry.Data.Num()));
			Put16(Out, uint32(Name.Length()));
			Put16(Out, 0);
		};
		Put32(OutBytes, SigLocal);
		PutFields(OutBytes);
		OutBytes.Append(reinterpret_cast<const uint8*>(Name.Get()), Name.Length());
		OutBytes.Append(Payload.GetData(), Payload.Num());
		// (made by version 2.0; then no comment, disk 0, no attributes, and where the local header is)
		Put32(Directory, SigCentral);
		Put16(Directory, 20);
		PutFields(Directory);
		Put16(Directory, 0);
		Put16(Directory, 0);
		Put16(Directory, 0);
		Put32(Directory, 0);
		Put32(Directory, Offset);
		Directory.Append(reinterpret_cast<const uint8*>(Name.Get()), Name.Length());
	}
	const uint32 DirOffset = uint32(OutBytes.Num());
	OutBytes.Append(Directory);
	Put32(OutBytes, SigEnd);
	Put16(OutBytes, 0);
	Put16(OutBytes, 0);
	Put16(OutBytes, Entries.Num());
	Put16(OutBytes, Entries.Num());
	Put32(OutBytes, Directory.Num());
	Put32(OutBytes, DirOffset);
	Put16(OutBytes, 0);
	return true;
}
