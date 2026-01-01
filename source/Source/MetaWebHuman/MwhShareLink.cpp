#include "MwhShareLink.h"

#include "Misc/Compression.h"
#include "MwhIOUtil.h"
#include "MwhWardrobeTypes.h"

// (a named namespace: the module builds as unity files, where two files' unnamed namespaces would meet)
namespace MwhShareLinkImpl
{
	// (2: the wardrobe's several garments, Docs/CYCLE6.md; 3: the base's garments as they are worn. An older link is read against its base as its format wrote it, DocumentText)
	constexpr uint8 NewestFormat = 3;
	constexpr uint8 OldestFormat = 1;
	// zlib's raw deflate (no header or trailer: the code is as short as it can be)
	constexpr uintptr_t RawDeflate = static_cast<uintptr_t>(static_cast<intptr_t>(-15));
	/** The most a code may unpack to (a character's two states and its text are under 4 MB) */
	constexpr int32 MostPayload = 16 * 1024 * 1024;

	// ---- bytes

	struct FWriter
	{
		TArray<uint8> Bytes;
		void U8(uint8 V) { Bytes.Add(V); }
		void U16(uint16 V) { MwhIO::Put16(Bytes, V); }
		void Var(uint64 V)
		{
			do
			{
				const uint8 Low = uint8(V & 0x7F);
				V >>= 7;
				Bytes.Add(V ? uint8(Low | 0x80) : Low);
			} while (V);
		}
		void Raw(const uint8* Data, int32 Num) { Bytes.Append(Data, Num); }
		void Text(const FString& S)
		{
			const FTCHARToUTF8 Utf8(*S);
			Var(uint64(Utf8.Length()));
			Raw(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		}
	};

	struct FReader
	{
		TConstArrayView<uint8> Bytes;
		int32 At = 0;
		bool bBad = false;
		bool Has(int64 N) { if (N < 0 || N > int64(Bytes.Num() - At)) { bBad = true; } return !bBad; }
		uint8 U8() { return Has(1) ? Bytes[At++] : 0; }
		uint16 U16() { const uint8* P = Raw(2); return P ? MwhIO::Get16(P) : 0; }
		uint64 Var()
		{
			uint64 V = 0;
			for (int32 Shift = 0; Shift < 64 && Has(1); Shift += 7)
			{
				const uint8 B = Bytes[At++];
				V |= uint64(B & 0x7F) << Shift;
				if (!(B & 0x80))
				{
					return V;
				}
			}
			bBad = true;
			return 0;
		}
		const uint8* Raw(int64 N) { if (!Has(N)) { return nullptr; } const uint8* P = Bytes.GetData() + At; At += int32(N); return P; }
		FString Text()
		{
			const uint64 N = Var();
			const uint8* P = N <= uint64(MostPayload) ? Raw(int64(N)) : nullptr;
			if (!P)
			{
				bBad = true;
				return FString();
			}
			return MwhIO::FromUtf8(TConstArrayView<uint8>(P, int32(N)));
		}
	};

	uint16 Check16(TConstArrayView<uint8> Bytes)
	{
		return uint16(FCrc::MemCrc32(Bytes.GetData(), Bytes.Num()) & 0xFFFF);
	}

	// ---- base64url, no padding (the characters an address fragment carries as they are)

	const ANSICHAR* const Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

	FString ToBase64Url(TConstArrayView<uint8> Bytes)
	{
		FString Out;
		Out.Reserve((Bytes.Num() * 4 + 2) / 3);
		for (int32 At = 0; At < Bytes.Num(); At += 3)
		{
			const int32 Left = FMath::Min(3, Bytes.Num() - At);
			const uint32 Group = (uint32(Bytes[At]) << 16) | (Left > 1 ? uint32(Bytes[At + 1]) << 8 : 0u) | (Left > 2 ? uint32(Bytes[At + 2]) : 0u);
			for (int32 Char = 0; Char < Left + 1; ++Char)
			{
				Out.AppendChar(TCHAR(Alphabet[(Group >> (18 - 6 * Char)) & 63]));
			}
		}
		return Out;
	}

	bool FromBase64Url(const FString& Text, TArray<uint8>& Out)
	{
		Out.Reset();
		uint32 Group = 0;
		int32 Bits = 0;
		for (const TCHAR C : Text)
		{
			int32 V = -1;
			if (C >= 'A' && C <= 'Z') { V = C - 'A'; }
			else if (C >= 'a' && C <= 'z') { V = C - 'a' + 26; }
			else if (C >= '0' && C <= '9') { V = C - '0' + 52; }
			else if (C == '-' || C == '+') { V = 62; }
			else if (C == '_' || C == '/') { V = 63; }
			else if (C == '=') { break; }
			else { return false; }
			Group = (Group << 6) | uint32(V);
			Bits += 6;
			if (Bits >= 8)
			{
				Bits -= 8;
				Out.Add(uint8(Group >> Bits));
			}
		}
		return true;
	}

	// ---- the face state's layout (MetaHumanCreatorAPI::State::Serialize, binary archive): the block left out of a link

	/** The byte range of the face state's model vertices (derived from the rest, dropped on load); false when the state is not laid out so */
	bool FaceModelVertices(TConstArrayView<uint8> S, int32& OutStart, int32& OutEnd)
	{
		auto U32 = [&S](int64 At, uint32& V) { if (At < 0 || At + 4 > S.Num()) { return false; } V = MwhIO::Get32(S.GetData() + At); return true; };
		uint32 Magic = 0, Length = 0, Patches = 0;
		if (!U32(0, Magic) || Magic != 0x8c3b5f6eu || !U32(8, Length))
		{
			return false;
		}
		int64 At = 12 + int64(Length);
		if (!U32(At, Patches) || Patches > 4096)
		{
			return false;
		}
		At += 4;
		auto Matrix = [&](int64& Where) { uint32 Rows = 0, Cols = 0; if (!U32(Where, Rows) || !U32(Where + 4, Cols) || Rows > uint32(MostPayload) || Cols > uint32(MostPayload)) { return false; } Where += 8 + 4 * int64(Rows) * int64(Cols); return Where <= S.Num(); };
		for (uint32 Patch = 0; Patch < Patches; ++Patch)
		{
			At += 4;   // its scale
			for (int32 Block = 0; Block < 4; ++Block)   // translation, rotation, PCA weights, vertex deltas
			{
				if (!Matrix(At))
				{
					return false;
				}
			}
		}
		const int64 Start = At;
		if (!Matrix(At))
		{
			return false;
		}
		// (only the floats: the block's own size stays in the link)
		OutStart = int32(Start + 8);
		OutEnd = int32(At);
		return OutEnd > OutStart;
	}

	// ---- a state against the preset's

	void WriteState(FWriter& W, TConstArrayView<uint8> Base, TConstArrayView<uint8> State, bool bFace)
	{
		// the words both states have: the ones that differ, as XORs; then what the state has past them, as it is
		W.Var(uint64(State.Num()));
		const int32 Words = FMath::Min(Base.Num(), State.Num()) / 4;
		int32 SkipStart = 0, SkipEnd = 0, NewStart = 0, NewEnd = 0;
		if (!bFace || !FaceModelVertices(Base, SkipStart, SkipEnd) || !FaceModelVertices(State, NewStart, NewEnd) || NewStart != SkipStart || NewEnd != SkipEnd)
		{
			SkipStart = SkipEnd = 0;
		}
		auto Word = [](TConstArrayView<uint8> S, int32 I) { return MwhIO::Get32(S.GetData() + 4 * I); };
		auto Differs = [&](int32 I) { return (4 * I < SkipStart || 4 * I >= SkipEnd) && Word(State, I) != Word(Base, I); };
		TArray<TPair<int32, int32>> Runs;
		for (int32 I = 0; I < Words; ++I)
		{
			if (!Differs(I))
			{
				continue;
			}
			int32 End = I + 1;
			while (End < Words && Differs(End))
			{
				++End;
			}
			Runs.Emplace(I, End - I);
			I = End;
		}
		W.Var(uint64(Runs.Num()));
		int32 Last = 0;
		for (const TPair<int32, int32>& Run : Runs)
		{
			W.Var(uint64(Run.Key - Last));
			W.Var(uint64(Run.Value));
			Last = Run.Key + Run.Value;
		}
		// the XORs in byte planes, the high bytes first
		for (int32 Plane = 3; Plane >= 0; --Plane)
		{
			for (const TPair<int32, int32>& Run : Runs)
			{
				for (int32 I = Run.Key; I < Run.Key + Run.Value; ++I)
				{
					W.U8(uint8((Word(State, I) ^ Word(Base, I)) >> (8 * Plane)));
				}
			}
		}
		W.Raw(State.GetData() + 4 * Words, State.Num() - 4 * Words);
	}

	bool ReadState(FReader& R, TConstArrayView<uint8> Base, TArray<uint8>& Out)
	{
		const uint64 Num = R.Var();
		if (R.bBad || Num > uint64(MostPayload))
		{
			return false;
		}
		const int32 Words = FMath::Min(Base.Num(), int32(Num)) / 4;
		Out.SetNumUninitialized(int32(Num));
		FMemory::Memcpy(Out.GetData(), Base.GetData(), 4 * Words);
		const uint64 NumRuns = R.Var();
		if (R.bBad || NumRuns > uint64(Words))
		{
			return false;
		}
		TArray<TPair<int32, int32>> Runs;
		int64 Last = 0, Total = 0;
		for (uint64 Run = 0; Run < NumRuns; ++Run)
		{
			// (a link is anyone's: the two numbers are compared as they came, unsigned, before either is used as a place in the state)
			const uint64 Gap = R.Var();
			const uint64 Length = R.Var();
			if (R.bBad || Gap > uint64(Words - Last) || Length == 0 || Length > uint64(Words - Last) - Gap)
			{
				return false;
			}
			const int64 Start = Last + int64(Gap);
			Runs.Emplace(int32(Start), int32(Length));
			Last = Start + int64(Length);
			Total += int64(Length);
		}
		const uint8* Planes = R.Raw(4 * Total);
		if (!Planes)
		{
			return false;
		}
		int64 At = 0;
		for (int32 Plane = 3; Plane >= 0; --Plane)
		{
			for (const TPair<int32, int32>& Run : Runs)
			{
				for (int32 I = Run.Key; I < Run.Key + Run.Value; ++I)
				{
					Out[4 * I + Plane] ^= Planes[At++];
				}
			}
		}
		const int64 RestNum = int64(Num) - 4 * Words;
		const uint8* Rest = R.Raw(RestNum);
		if (!Rest)
		{
			return false;
		}
		FMemory::Memcpy(Out.GetData() + 4 * Words, Rest, RestNum);
		return !R.bBad;
	}
	// ---- the rest as text

	/** The document without its states (the name, the light, the look, the wardrobe) as pretty JSON */
	FString DocumentText(const FMwhCharacterDocument& D, uint8 AsFormat = NewestFormat)
	{
		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetStringField(TEXT("name"), D.Name);
		if (D.bHasLightRotation)
		{
			Root->SetNumberField(TEXT("light"), D.LightRotation);
		}
		const TSharedRef<FJsonObject> Look = MwhIO::StructToJson(D.Look);
		// (nor are the visitor's own skin maps: they are megabytes, and the base's text stays as the links from before have it)
		const TSharedPtr<FJsonObject>* Skin = nullptr;
		if (Look->TryGetObjectField(TEXT("skinSettings"), Skin) && Skin)
		{
			(*Skin)->RemoveField(TEXT("textureMaterialOverrides"));
		}
		Root->SetObjectField(TEXT("look"), Look);
		FMwhWardrobeSettings Worn = D.Wardrobe;
		if (AsFormat >= 3 && !Worn.Outfit.Item.IsEmpty())
		{
			// (a preset's data names its clothes in the one outfit from before cycle 6, a character wears them as garments: every link of a preset in its own
			// clothes carried them whole, with their colours: most of the 479 characters of Bruce with one slider moved. No library: a preset's clothes need none, and the text must not
			// change with what the library has)
			MwhWardrobe::Normalize(Worn, nullptr);
		}
		const TSharedRef<FJsonObject> Wardrobe = MwhIO::StructToJson(Worn);
		// (what was worn before is not in a link, nor in the base every format's links are read against)
		Wardrobe->RemoveField(TEXT("kept"));
		if (AsFormat < 2)
		{
			// (format 1's wardrobe: one outfit, no sizes per item; the keys cycle 6 added are the structs' last, so without them the text is format 1's line for line)
			Wardrobe->RemoveField(TEXT("outfits"));
			auto NoSize = [](const TSharedPtr<FJsonValue>& Value)
			{
				if (Value.IsValid() && Value->Type == EJson::Object)
				{
					Value->AsObject()->RemoveField(TEXT("size"));
				}
			};
			NoSize(Wardrobe->TryGetField(TEXT("outfit")));
			if (const TSharedPtr<FJsonValue> Grooms = Wardrobe->TryGetField(TEXT("grooms")); Grooms.IsValid() && Grooms->Type == EJson::Array)
			{
				for (const TSharedPtr<FJsonValue>& Groom : Grooms->AsArray())
				{
					NoSize(Groom);
				}
			}
		}
		Root->SetObjectField(TEXT("wardrobe"), Wardrobe);
		return MwhIO::PrettyJson(Root);
	}

	bool TextToDocument(const FString& Text, FMwhCharacterDocument& Out)
	{
		const TSharedPtr<FJsonObject> Root = MwhIO::ParseJson(Text);
		if (!Root.IsValid())
		{
			return false;
		}
		Root->TryGetStringField(TEXT("name"), Out.Name);
		double Light = 0.0;
		Out.bHasLightRotation = Root->TryGetNumberField(TEXT("light"), Light);
		Out.LightRotation = float(Light);
		// (both must be there before either is read)
		if (!Root->HasTypedField<EJson::Object>(TEXT("look")) || !Root->HasTypedField<EJson::Object>(TEXT("wardrobe")))
		{
			return false;
		}
		MwhIO::ReadStructField(*Root, TEXT("look"), Out.Look);
		MwhIO::ReadStructField(*Root, TEXT("wardrobe"), Out.Wardrobe);
		Out.Wardrobe.bValid = true;
		return true;
	}

	/** A pretty JSON line's key with its indent ("\t\t\"u\": "); empty for a line without one */
	FString KeyOf(const FString& Line)
	{
		const int32 Colon = Line.Find(TEXT("\": "));
		return Line.TrimStart().StartsWith(TEXT("\"")) && Colon != INDEX_NONE ? Line.Left(Colon + 3) : FString();
	}

	/** A value with its numbers at 6 significant digits (a value that is a number; strings and the rest as they are) */
	FString Quantise(const FString& Value)
	{
		FString Body = Value;
		const bool bComma = Body.EndsWith(TEXT(","));
		if (bComma)
		{
			Body.LeftChopInline(1);
		}
		FString Trimmed = Body.TrimStartAndEnd();
		bool bNumber = !Trimmed.IsEmpty();
		for (const TCHAR C : Trimmed)
		{
			bNumber = bNumber && (FChar::IsDigit(C) || C == '-' || C == '+' || C == '.' || C == 'e' || C == 'E');
		}
		if (!bNumber)
		{
			return Value;
		}
		FString Short = FString::Printf(TEXT("%.6g"), FCString::Atod(*Trimmed));
		const int32 Lead = Body.Len() - Body.TrimStart().Len();
		return Body.Left(Lead) + Short + (bComma ? TEXT(",") : TEXT(""));
	}

	/** The line diff: (kept, removed, added) runs; LCS on what lies between the common head and tail */
	void Diff(const TArray<FString>& A, const TArray<FString>& B, TArray<FIntVector>& OutRuns)
	{
		int32 Head = 0;
		while (Head < A.Num() && Head < B.Num() && A[Head] == B[Head])
		{
			++Head;
		}
		int32 Tail = 0;
		while (Tail < A.Num() - Head && Tail < B.Num() - Head && A[A.Num() - 1 - Tail] == B[B.Num() - 1 - Tail])
		{
			++Tail;
		}
		const int32 N = A.Num() - Head - Tail, M = B.Num() - Head - Tail;
		// (LCS lengths from the end: Table[i][j] for A[Head + i..], B[Head + j..])
		TArray<uint16> Table;
		Table.SetNumZeroed((N + 1) * (M + 1));
		auto T = [&](int32 I, int32 J) -> uint16& { return Table[I * (M + 1) + J]; };
		for (int32 I = N - 1; I >= 0; --I)
		{
			for (int32 J = M - 1; J >= 0; --J)
			{
				T(I, J) = A[Head + I] == B[Head + J] ? uint16(T(I + 1, J + 1) + 1) : FMath::Max(T(I + 1, J), T(I, J + 1));
			}
		}
		FIntVector Run(Head, 0, 0);
		int32 I = 0, J = 0;
		while (I < N || J < M)
		{
			if (I < N && J < M && A[Head + I] == B[Head + J])
			{
				if (Run.Y || Run.Z)
				{
					OutRuns.Add(Run);
					Run = FIntVector(0, 0, 0);
				}
				++Run.X; ++I; ++J;
			}
			else if (J < M && (I == N || T(I, J + 1) >= T(I + 1, J)))
			{
				++Run.Z; ++J;
			}
			else
			{
				++Run.Y; ++I;
			}
		}
		if (Run.Y || Run.Z)
		{
			OutRuns.Add(Run);
		}
		// (the common tail is kept by the reader: what the runs do not cover)
	}

	TArray<FString> Lines(const FString& Text)
	{
		TArray<FString> Out;
		Text.ParseIntoArray(Out, TEXT("\n"), /*bCullEmpty*/ false);
		return Out;
	}
}

using namespace MwhShareLinkImpl;

bool MwhShareLink::Encode(const FMwhCharacterDocument& Character, const FString& PresetName, const FMwhCharacterDocument& PresetDocument, FString& OutCode, FString& OutError)
{
	FWriter W;
	W.U8(NewestFormat);
	W.Text(PresetName);
	W.U16(Check16(PresetDocument.FaceState));
	W.U16(Check16(PresetDocument.BodyState));
	WriteState(W, PresetDocument.FaceState, Character.FaceState, /*bFace*/ true);
	WriteState(W, PresetDocument.BodyState, Character.BodyState, /*bFace*/ false);
	// the rest: runs of kept / removed / added lines
	const TArray<FString> A = Lines(DocumentText(PresetDocument));
	const TArray<FString> B = Lines(DocumentText(Character));
	TArray<FIntVector> Runs;
	Diff(A, B, Runs);
	W.Var(uint64(Runs.Num()));
	int32 AtA = 0, AtB = 0;
	for (const FIntVector& Run : Runs)
	{
		W.Var(uint64(Run.X));
		W.Var(uint64(Run.Y));
		W.Var(uint64(Run.Z));
		AtA += Run.X;
		AtB += Run.X;
		// (the same keys, line for line: the values alone)
		bool bValues = Run.Y == Run.Z;
		for (int32 K = 0; bValues && K < Run.Z; ++K)
		{
			const FString Key = KeyOf(A[AtA + K]);
			bValues = !Key.IsEmpty() && Key == KeyOf(B[AtB + K]);
		}
		W.U8(bValues ? 1 : 0);
		for (int32 K = 0; K < Run.Z; ++K)
		{
			const FString& Line = B[AtB + K];
			const FString Key = KeyOf(Line);
			W.Text(bValues ? Quantise(Line.RightChop(Key.Len())) : Key + Quantise(Line.RightChop(Key.Len())));
		}
		AtA += Run.Y;
		AtB += Run.Z;
	}
	W.U16(Check16(W.Bytes));

	// the code: the payload's size, then the payload deflated right after it
	FWriter Code;
	Code.Var(uint64(W.Bytes.Num()));
	const int32 Head = Code.Bytes.Num();
	int64 PackedSize = 0;
	bool bPacked = FCompression::CompressMemoryBound(NAME_Zlib, PackedSize, W.Bytes.Num(), RawDeflate);
	if (bPacked)
	{
		Code.Bytes.SetNumUninitialized(int32(Head + PackedSize));
		bPacked = FCompression::CompressMemory(NAME_Zlib, Code.Bytes.GetData() + Head, PackedSize, W.Bytes.GetData(), W.Bytes.Num(), COMPRESS_BiasSize, RawDeflate);
	}
	if (!bPacked)
	{
		OutError = TEXT("the link could not be packed");
		return false;
	}
	Code.Bytes.SetNum(int32(Head + PackedSize));
	OutCode = ToBase64Url(Code.Bytes);
	return true;
}

namespace MwhShareLinkImpl
{
	bool Unpack(const FString& Code, TArray<uint8>& OutPayload, FString& OutError)
	{
		TArray<uint8> Bytes;
		if (Code.IsEmpty() || !FromBase64Url(Code, Bytes))
		{
			OutError = TEXT("the link is not a character link (its code has characters a link never has)");
			return false;
		}
		FReader R{ Bytes };
		const uint64 Size = R.Var();
		if (R.bBad || Size == 0 || Size > uint64(MostPayload))
		{
			OutError = TEXT("the link is cut short or changed");
			return false;
		}
		OutPayload.SetNumUninitialized(int32(Size));
		if (!FCompression::UncompressMemory(NAME_Zlib, OutPayload.GetData(), int32(Size), Bytes.GetData() + R.At, Bytes.Num() - R.At, COMPRESS_NoFlags, RawDeflate))
		{
			OutError = TEXT("the link is cut short or changed");
			return false;
		}
		if (OutPayload.Num() < 3 || Check16(TConstArrayView<uint8>(OutPayload.GetData(), OutPayload.Num() - 2)) != MwhIO::Get16(OutPayload.GetData() + OutPayload.Num() - 2))
		{
			OutError = TEXT("the link is cut short or changed (its checksum does not match)");
			return false;
		}
		if (OutPayload[0] < OldestFormat || OutPayload[0] > NewestFormat)
		{
			OutError = FString::Printf(TEXT("the link is of format %d; this build reads format %d (open it with a newer build)"), OutPayload[0], NewestFormat);
			return false;
		}
		return true;
	}
}

bool MwhShareLink::PeekPreset(const FString& Code, FString& OutPresetName, FString& OutError)
{
	TArray<uint8> Payload;
	if (!Unpack(Code, Payload, OutError))
	{
		return false;
	}
	FReader R{ Payload };
	R.U8();
	OutPresetName = R.Text();
	if (R.bBad)
	{
		OutError = TEXT("the link is cut short or changed");
	}
	// (an empty name: the link is made against the character the app starts with)
	return !R.bBad;
}

bool MwhShareLink::Decode(const FString& Code, const FMwhCharacterDocument& PresetDocument, FMwhCharacterDocument& OutCharacter, FString& OutError)
{
	TArray<uint8> Payload;
	if (!Unpack(Code, Payload, OutError))
	{
		return false;
	}
	FReader R{ TConstArrayView<uint8>(Payload.GetData(), Payload.Num() - 2) };
	const uint8 LinkFormat = R.U8();
	const FString PresetName = R.Text();
	const uint16 FaceCheck = R.U16(), BodyCheck = R.U16();
	if (R.bBad || FaceCheck != Check16(PresetDocument.FaceState) || BodyCheck != Check16(PresetDocument.BodyState))
	{
		OutError = FString::Printf(TEXT("the link was made with another version of the preset %s than this build has"), *PresetName);
		return false;
	}
	OutCharacter = FMwhCharacterDocument();
	if (!ReadState(R, PresetDocument.FaceState, OutCharacter.FaceState) || !ReadState(R, PresetDocument.BodyState, OutCharacter.BodyState))
	{
		OutError = TEXT("the link's face or body cannot be read (the link is cut short or changed)");
		return false;
	}
	const TArray<FString> A = Lines(DocumentText(PresetDocument, LinkFormat));
	TArray<FString> B;
	const uint64 NumRuns = R.Var();
	int32 AtA = 0;
	for (uint64 Run = 0; Run < NumRuns && !R.bBad; ++Run)
	{
		// (compared as they came, unsigned, one after the other: a sum of them could wrap; an added line takes a byte of the link at least)
		const uint64 Keep = R.Var(), Remove = R.Var(), Add = R.Var();
		const bool bValues = R.U8() != 0;
		const uint64 Left = uint64(A.Num() - AtA);
		if (R.bBad || Keep > Left || Remove > Left - Keep || Add > uint64(R.Bytes.Num() - R.At) || (bValues && Remove != Add))
		{
			R.bBad = true;
			break;
		}
		for (uint64 K = 0; K < Keep; ++K)
		{
			B.Add(A[AtA++]);
		}
		for (int32 K = 0; K < int32(Add) && !R.bBad; ++K)
		{
			const FString Line = R.Text();
			B.Add(bValues ? KeyOf(A[AtA + K]) + Line : Line);
		}
		AtA += int32(Remove);
	}
	while (AtA < A.Num())
	{
		B.Add(A[AtA++]);
	}
	if (R.bBad || !TextToDocument(FString::Join(B, TEXT("\n")), OutCharacter))
	{
		OutError = TEXT("the link's look cannot be read (the link is cut short or changed)");
		return false;
	}
	return true;
}
