#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "JsonObjectConverter.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

/**
 * What the importer and the exporter share (Docs/IMPORT_EXPORT.md): little-endian integers (the ZIP, the GLB, the share link's code),
 * UTF-8 text, and JSON as this port's files write it.
 */
namespace MwhIO
{
	inline uint16 Get16(const uint8* P) { return uint16(P[0] | (P[1] << 8)); }
	inline uint32 Get32(const uint8* P) { return uint32(P[0]) | (uint32(P[1]) << 8) | (uint32(P[2]) << 16) | (uint32(P[3]) << 24); }
	inline void Put16(TArray<uint8>& Out, uint32 V) { Out.Add(uint8(V)); Out.Add(uint8(V >> 8)); }
	inline void Put32(TArray<uint8>& Out, uint32 V) { Put16(Out, V & 0xffff); Put16(Out, V >> 16); }

	/** UTF-8 bytes as text */
	inline FString FromUtf8(TConstArrayView<uint8> Bytes)
	{
		const FUTF8ToTCHAR Text(reinterpret_cast<const ANSICHAR*>(Bytes.GetData()), Bytes.Num());
		return FString(Text.Length(), Text.Get());
	}

	/** The text appended as UTF-8 bytes (no terminator) */
	inline void AppendUtf8(TArray<uint8>& Out, const FString& Text)
	{
		const FTCHARToUTF8 Utf8(*Text);
		Out.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
	}

	/** JSON as this port's files write it: pretty, its lines ended with "\n" (the writer ends them with the platform's own terminator: a
	 *  file written on Windows and in the browser is the same file) */
	inline FString PrettyJson(const TSharedRef<FJsonObject>& Object)
	{
		FString Text;
		FJsonSerializer::Serialize(Object, TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&Text));
		Text.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
		return Text;
	}

	/** The JSON object a text holds; null when it is not one */
	inline TSharedPtr<FJsonObject> ParseJson(const FString& Text)
	{
		TSharedPtr<FJsonObject> Root;
		return FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Root) ? Root : nullptr;
	}

	/** A struct (the look, the wardrobe) as a JSON object, as the files hold it (bOutOk: false when a field could not be written) */
	template <typename StructType>
	TSharedRef<FJsonObject> StructToJson(const StructType& Value, bool* bOutOk = nullptr)
	{
		const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		const bool bOk = FJsonObjectConverter::UStructToJsonObject(StructType::StaticStruct(), &Value, Object, 0, 0);
		if (bOutOk)
		{
			*bOutOk = bOk;
		}
		return Object;
	}

	/** Reads the object field Name of Root into a struct (the look, the wardrobe); false when Root has no such object */
	template <typename StructType>
	bool ReadStructField(const FJsonObject& Root, const TCHAR* Name, StructType& Out)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (!Root.TryGetObjectField(Name, Object) || !Object || !Object->IsValid())
		{
			return false;
		}
		FJsonObjectConverter::JsonObjectToUStruct(Object->ToSharedRef(), StructType::StaticStruct(), &Out, 0, 0);
		return true;
	}
}
