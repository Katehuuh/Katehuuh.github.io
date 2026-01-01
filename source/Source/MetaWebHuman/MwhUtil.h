#pragma once

#include "CoreMinimal.h"
#include "HAL/PlatformTime.h"
#include "Memory/SharedBuffer.h"
#include "UObject/SoftObjectPath.h"

/** Small helpers the models and the rig share (one definition: the module builds as unity files) */
namespace MwhUtil
{
	/** Milliseconds since an FPlatformTime::Seconds() value */
	inline double MsSince(double Start)
	{
		return (FPlatformTime::Seconds() - Start) * 1000.0;
	}

	/** A serialized state as the cores read it */
	inline FSharedBuffer ToBuffer(const TArray<uint8>& Bytes)
	{
		return FSharedBuffer::Clone(Bytes.GetData(), Bytes.Num());
	}

	/** The cores evaluate a Y-up DNA; the cooked meshes are Z up (the cores' own GetVertex converts the same way) */
	FORCEINLINE FVector3f DnaToMesh(const FVector3f& V)
	{
		return FVector3f(V.X, V.Z, V.Y);
	}

	/** FNV-1a (64 bit) of some bytes, going on from Hash (the models' checksums) */
	inline uint64 Fnv1a64(const void* Data, int64 Size, uint64 Hash = 1469598103934665603ull)
	{
		const uint8* Bytes = static_cast<const uint8*>(Data);
		for (int64 Byte = 0; Byte < Size; ++Byte)
		{
			Hash = (Hash ^ Bytes[Byte]) * 1099511628211ull;
		}
		return Hash;
	}

	/** Each path's object as it is in memory now (null where it is not loaded) into Out; whether every one is */
	inline bool ResolveAll(const TArray<FSoftObjectPath>& Paths, TArray<UObject*>& Out)
	{
		bool bAll = true;
		for (const FSoftObjectPath& Path : Paths)
		{
			UObject* Object = Path.ResolveObject();
			bAll &= Object != nullptr;
			Out.Add(Object);
		}
		return bAll;
	}
}
