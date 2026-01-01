#include "MwhDnaIO.h"

#include "DNACommon.h"
#include "DNAReader.h"
#include "DNAUtils.h"
#include "dna/BinaryStreamReader.h"
#include "dna/BinaryStreamWriter.h"
#include "riglogic/RigLogic.h"

namespace MwhDnaImpl
{
	/** A read-only stream over a buffer for the DNA reader (the engine's own is private to its module) */
	class FMwhDnaMemoryStream : public rl4::BoundedIOStream
	{
	public:
		explicit FMwhDnaMemoryStream(TArray<uint8>* InBuffer) : Buffer(InBuffer) {}

		void seek(std::uint64_t Position) override { At = static_cast<size_t>(Position); }
		std::uint64_t tell() override { return At; }
		void open() override { At = 0; }
		void close() override {}
		size_t read(char* To, size_t Size) override
		{
			const size_t Wanted = Size;
			Size = FMath::Min<size_t>(Size, Remaining());
			FMemory::Memcpy(To, Buffer->GetData() + At, Size);
			// (a read past the end: the file is cut short; what the reader asked for beyond it is zeros, never what the buffer held before)
			if (Size < Wanted)
			{
				FMemory::Memzero(To + Size, Wanted - Size);
				bReadPastEnd = true;
			}
			At += Size;
			return Size;
		}
		size_t read(Writable* To, size_t Size) override
		{
			bReadPastEnd |= Size > Remaining();
			Size = FMath::Min<size_t>(Size, Remaining());
			To->write(reinterpret_cast<char*>(Buffer->GetData() + At), Size);
			At += Size;
			return Size;
		}
		/** Whether the reader asked for bytes beyond the end of the buffer */
		bool ReadPastEnd() const { return bReadPastEnd; }
		size_t write(const char* From, size_t Size) override
		{
			Grow(At + Size);
			FMemory::Memcpy(Buffer->GetData() + At, From, Size);
			At += Size;
			return Size;
		}
		size_t write(Readable* From, size_t Size) override
		{
			Grow(At + Size);
			From->read(reinterpret_cast<char*>(Buffer->GetData() + At), Size);
			At += Size;
			return Size;
		}
		std::uint64_t size() override { return static_cast<std::uint64_t>(Buffer->Num()); }

	private:
		/** The bytes after the read position */
		size_t Remaining() const
		{
			return size_t(Buffer->Num()) - FMath::Min<size_t>(At, size_t(Buffer->Num()));
		}
		void Grow(size_t NewSize)
		{
			if (NewSize > size_t(Buffer->Num()))
			{
				Buffer->AddUninitialized(int32(NewSize - size_t(Buffer->Num())));
			}
		}

		TArray<uint8>* Buffer;
		size_t At = 0;
		bool bReadPastEnd = false;
	};

	bool HasMesh(const IDNAReader& Reader, const TCHAR* Name)
	{
		for (uint16 Mesh = 0; Mesh < Reader.GetMeshCount(); ++Mesh)
		{
			if (Reader.GetMeshName(Mesh) == Name)
			{
				return true;
			}
		}
		return false;
	}
}

TSharedPtr<IDNAReader> MwhDna::ReadSource(const TArray<uint8>& Bytes, bool bGeometryOnly, FString* OutWhy)
{
	if (Bytes.Num() < 16 || Bytes[0] != 'D' || Bytes[1] != 'N' || Bytes[2] != 'A')
	{
		if (OutWhy)
		{
			*OutWhy = TEXT("it is not a DNA file (a DNA file starts with the letters DNA)");
		}
		return nullptr;
	}
	FDNAConfig Config = FDNAConfig::Source(ECoordinateSystemTransformPolicy::Transform);
	if (bGeometryOnly)
	{
		Config.Layers = static_cast<int32>(EDNADataLayer::GeometryWithoutBlendShapes);
	}
	TArray<uint8>& Buffer = const_cast<TArray<uint8>&>(Bytes);
	MwhDnaImpl::FMwhDnaMemoryStream Stream(&Buffer);
	TSharedPtr<IDNAReader> Reader = ReadDNAFromStream(&Stream, Config);
	if (Stream.ReadPastEnd())
	{
		// (a download cut short reads as far as it goes: the reader's arrays are partly empty and a fit to them would be garbage)
		if (OutWhy)
		{
			*OutWhy = TEXT("the DNA file is cut short (a download that did not finish, or a damaged file): download it again");
		}
		return nullptr;
	}
	if (!Reader.IsValid() && OutWhy)
	{
		*OutWhy = TEXT("the DNA file cannot be read (it is damaged, or of a version this build does not read)");
	}
	return Reader;
}

bool MwhDna::WriteSource(const IDNAReader& Reader, TArray<uint8>& OutBytes)
{
	const FDNAConfig Target = FDNAConfig::Source(ECoordinateSystemTransformPolicy::Transform);
	const bool bSame = Reader.GetCoordinateSystem() == Target.CoordinateSystem && Reader.GetRotationSequence() == Target.RotationSequence
		&& Reader.GetRotationSign() == Target.RotationSign && Reader.GetFaceWindingOrder() == Target.FaceWindingOrder;
	OutBytes.Reset();
	if (bSame)
	{
		SaveDNAToBuffer(&Reader, EDNADataLayer::All, OutBytes);
		return OutBytes.Num() > 0;
	}
	// through a buffer in the source system (the Creator's export does the same for the DNA it holds in the engine's)
	TArray<uint8> Engine;
	SaveDNAToBuffer(&Reader, EDNADataLayer::All, Engine);
	const TSharedPtr<IDNAReader> Converted = LoadDNAFromBuffer(&Engine, Target);
	if (!Converted.IsValid())
	{
		return false;
	}
	SaveDNAToBuffer(Converted.Get(), EDNADataLayer::All, OutBytes);
	return OutBytes.Num() > 0;
}

bool MwhDna::StripBlendShapeDeltas(const TArray<uint8>& Bytes, TArray<uint8>& OutBytes, FString* OutWhy)
{
	// the file read and written as it is stored (no coordinate change): every layer, but no mesh keeps blend shape targets
	pma::ScopedPtr<dna::MemoryStream> In = pma::makeScoped<dna::MemoryStream>();
	In->write(reinterpret_cast<const char*>(Bytes.GetData()), size_t(Bytes.Num()));
	In->seek(0);
	pma::ScopedPtr<dna::BinaryStreamReader> Reader = pma::makeScoped<dna::BinaryStreamReader>(In.get());
	Reader->read();
	if (!dna::Status::isOk())
	{
		if (OutWhy)
		{
			*OutWhy = TEXT("the DNA file cannot be read");
		}
		return false;
	}
	pma::ScopedPtr<dna::MemoryStream> Out = pma::makeScoped<dna::MemoryStream>();
	pma::ScopedPtr<dna::BinaryStreamWriter> Writer = pma::makeScoped<dna::BinaryStreamWriter>(Out.get());
	Writer->setFrom(Reader.get(), dna::DataLayer::All, dna::UnknownLayerPolicy::Preserve);
	for (uint16 Mesh = 0; Mesh < Reader->getMeshCount(); ++Mesh)
	{
		Writer->clearBlendShapeTargets(Mesh);
	}
	Writer->write();
	const size_t Size = size_t(Out->size());
	Out->seek(0);
	OutBytes.SetNumUninitialized(int32(Size));
	Out->read(reinterpret_cast<char*>(OutBytes.GetData()), Size);
	return Size > 0;
}

bool MwhDna::IsHead(const IDNAReader& Reader)
{
	return MwhDnaImpl::HasMesh(Reader, TEXT("head_lod0_mesh"));
}

bool MwhDna::IsBody(const IDNAReader& Reader)
{
	return MwhDnaImpl::HasMesh(Reader, TEXT("body_lod0_mesh")) || MwhDnaImpl::HasMesh(Reader, TEXT("combined_lod0_mesh"));
}

bool MwhDna::IsCombinedBody(const IDNAReader& Reader)
{
	return !MwhDnaImpl::HasMesh(Reader, TEXT("body_lod0_mesh")) && MwhDnaImpl::HasMesh(Reader, TEXT("combined_lod0_mesh"));
}

FString MwhDna::Describe(const IDNAReader& Reader)
{
	const bool bHead = IsHead(Reader);
	const bool bBody = IsBody(Reader);
	const TCHAR* Kind = bHead && bBody ? TEXT("head and body") : bHead ? TEXT("head") : IsCombinedBody(Reader) ? TEXT("body of a fixed body type")
		: bBody ? TEXT("body") : TEXT("unknown kind");
	return FString::Printf(TEXT("%s, %d meshes, %d joints, %d LODs"), Kind, int32(Reader.GetMeshCount()), int32(Reader.GetJointCount()), int32(Reader.GetLODCount()));
}
