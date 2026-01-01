#include "MwhStateCheck.h"

#include "MwhBodyTypes.h"
#include "MwhIOUtil.h"

// (a named namespace: the module builds as unity files, where two files' unnamed namespaces would meet)
namespace MwhStateCheckImpl
{
	/** No side of a block is near this (the largest has 73,823 columns): two sides below it cannot wrap the block's size */
	constexpr uint32 MaxSide = 1u << 24;

	/** A matrix of floats: its size, and where its first float is */
	struct FBlock
	{
		uint32 Rows = 0;
		uint32 Cols = 0;
		int64 First = 0;

		bool Is(uint32 InRows, uint32 InCols) const { return Rows == InRows && Cols == InCols; }
		bool IsAs(const FBlock& Other) const { return Is(Other.Rows, Other.Cols); }
		/** Three rows, and no column or that many */
		bool IsDeltas(uint32 InCols) const { return Rows == 3 && (Cols == 0 || Cols == InCols); }
	};

	/** Reads a state from its start on; once something is past the end, or is no value the field can have, everything after it reads as 0 */
	struct FWalk
	{
		TConstArrayView<uint8> Bytes;
		int64 Place = 0;
		bool bOk = true;

		/** The next Num bytes: where they start (0 when they are not there) */
		int64 Take(int64 Num)
		{
			if (!bOk || Num < 0 || Num > int64(Bytes.Num()) - Place)
			{
				bOk = false;
				return 0;
			}
			const int64 Start = Place;
			Place += Num;
			return Start;
		}
		uint32 U32()
		{
			const int64 Start = Take(4);
			return bOk ? MwhIO::Get32(Bytes.GetData() + Start) : 0u;
		}
		uint8 U8()
		{
			const int64 Start = Take(1);
			return bOk ? Bytes[int32(Start)] : uint8(0);
		}
		/** A bool's byte: 0 or 1 */
		bool Flag()
		{
			const uint8 Value = U8();
			bOk = bOk && Value <= 1;
			return Value == 1;
		}
		static bool IsFinite(uint32 Word) { return (Word & 0x7f800000u) != 0x7f800000u; }
		void Float()
		{
			const uint32 Word = U32();
			bOk = bOk && IsFinite(Word);
		}
		TConstArrayView<uint8> Text()
		{
			const uint32 Num = U32();
			const int64 Start = Take(int64(Num));
			return bOk ? TConstArrayView<uint8>(Bytes.GetData() + Start, int32(Num)) : TConstArrayView<uint8>();
		}
		/** Num 32-bit integers, each from Least to Most (signed) */
		TArray<int32> Integers(uint32 Num, int32 Least, int32 Most)
		{
			TArray<int32> Out;
			const int64 Start = Take(4 * int64(Num));
			if (!bOk)
			{
				return Out;
			}
			Out.Reserve(int32(Num));
			for (int64 Index = 0; Index < int64(Num); ++Index)
			{
				const int32 Value = int32(MwhIO::Get32(Bytes.GetData() + Start + 4 * Index));
				bOk = bOk && Value >= Least && Value <= Most;
				Out.Add(Value);
			}
			return Out;
		}
		FBlock Matrix()
		{
			FBlock Block;
			Block.Rows = U32();
			Block.Cols = U32();
			if (Block.Rows > MaxSide || Block.Cols > MaxSide)
			{
				bOk = false;
				return Block;
			}
			const int64 Floats = int64(Block.Rows) * int64(Block.Cols);
			Block.First = Take(4 * Floats);
			for (int64 Index = 0; bOk && Index < Floats; ++Index)
			{
				bOk = IsFinite(MwhIO::Get32(Bytes.GetData() + Block.First + 4 * Index));
			}
			return Block;
		}
		bool IsAtEnd() const { return bOk && Place == int64(Bytes.Num()); }
	};

	bool SameBytes(TConstArrayView<uint8> A, TConstArrayView<uint8> B)
	{
		return A.Num() == B.Num() && (A.IsEmpty() || FMemory::Memcmp(A.GetData(), B.GetData(), A.Num()) == 0);
	}

	// ---- the face: MetaHumanCreatorAPI::State::Serialize (version 3), then FMetaHumanCharacterIdentity::FState::Serialize's own fields

	struct FFacePatch
	{
		FBlock Translation, Rotation, Weights, Deltas;
	};

	struct FFace
	{
		uint32 Version = 0;
		TConstArrayView<uint8> Model;
		TArray<FFacePatch> Patches;
		FBlock Vertices;
		TArray<int32> Landmarks;
		/** Where the part about the body begins: the orientation's byte, the body's normals, how many of them each LOD has */
		int64 BodyPart = 0;
		uint32 NumNormals = 0;
		TArray<int32> NormalsPerLod;
	};

	bool ReadFace(TConstArrayView<uint8> State, int32 MostLandmark, FFace& Out)
	{
		FWalk Walk{ State };
		if (Walk.U32() != 0x8c3b5f6eu)
		{
			return false;
		}
		Out.Version = Walk.U32();
		Out.Model = Walk.Text();
		const uint32 NumPatches = Walk.U32();
		if (!Walk.bOk || Out.Version != 3 || NumPatches > 4096)
		{
			return false;
		}
		for (uint32 Patch = 0; Patch < NumPatches && Walk.bOk; ++Patch)
		{
			FFacePatch& Into = Out.Patches.AddDefaulted_GetRef();
			Walk.Float();   // its scale
			Into.Translation = Walk.Matrix();
			Into.Rotation = Walk.Matrix();
			Into.Weights = Walk.Matrix();
			Into.Deltas = Walk.Matrix();
		}
		Out.Vertices = Walk.Matrix();
		const uint32 NumLandmarks = Walk.U32();
		Out.Landmarks = Walk.Integers(NumLandmarks, -1, MostLandmark);
		Walk.Float();   // the global vertex delta scale
		Walk.Flag();    // the sculpt's symmetry
		Walk.Flag();    // whether the body's part is evaluated
		Out.BodyPart = Walk.Place;
		Walk.U8();      // the orientation
		Out.NumNormals = Walk.U32();
		Walk.Take(12 * int64(Out.NumNormals));
		const uint32 NumLods = Walk.U32();
		if (!Walk.bOk || NumLods > 64)
		{
			return false;
		}
		Out.NormalsPerLod = Walk.Integers(NumLods, 0, int32(MaxSide));
		return Walk.IsAtEnd();
	}

	/** How many vertices each region of the face model has (a region's vertex deltas are none or that many), read from states that have them. For the
	 *  model they were read from; another one's are taken from its own state when that has deltas */
	const ANSICHAR* const KnownModel = "xB32EJPg";
	constexpr uint32 KnownPatchVertices[] = { 1817, 1915, 1915, 1200, 1934, 2098, 2098, 3360, 3360, 2123, 2123, 2529, 2529, 4961, 879, 879, 11300, 1315, 1741, 3191, 1225, 1225 };

	// ---- the body: BodyShapeEditor::DumpState (version 15), then the body type's byte

	struct FBody
	{
		uint32 Version = 0;
		TConstArrayView<uint8> Model;
		FBlock Controls;
		uint32 NumTargets = 0;
		FBlock VertexDeltas, JointDeltas, SeamDelta, Vertices, Joints, Linear;
		TArray<int32> Locked;
		bool bFace = false;
		FBlock Face;
		uint8 Type = 0;
	};

	/** (SizeBytes: the number of targets is written as the platform's size_t, 8 bytes, or 4 on a 32-bit one) */
	bool ReadBody(TConstArrayView<uint8> State, int32 SizeBytes, FBody& Out)
	{
		FWalk Walk{ State };
		if (Walk.U32() != 0x8c3b5f5eu)
		{
			return false;
		}
		Out.Version = Walk.U32();
		Out.Model = Walk.Text();
		if (!Walk.bOk || Out.Version != 15)
		{
			return false;
		}
		Out.Controls = Walk.Matrix();
		Out.NumTargets = Walk.U32();
		const uint32 High = SizeBytes == 8 ? Walk.U32() : 0u;
		if (!Walk.bOk || High != 0 || Out.NumTargets > 4096)
		{
			return false;
		}
		for (uint32 Target = 0; Target < Out.NumTargets && Walk.bOk; ++Target)
		{
			Walk.Text();    // a measurement's name
			Walk.Float();   // its target
		}
		for (FBlock* Block : { &Out.VertexDeltas, &Out.JointDeltas, &Out.SeamDelta, &Out.Vertices, &Out.Joints, &Out.Linear })
		{
			*Block = Walk.Matrix();
		}
		Walk.Float();   // the vertex delta scale
		Walk.Flag();    // whether the floor offset is in
		const uint32 NumLocked = Walk.U32();
		Out.Locked = Walk.Integers(NumLocked, 0, int32(Out.Controls.Rows) - 1);
		Walk.Float();   // how much of the face goes in
		Out.bFace = Walk.Flag();
		if (Out.bFace)
		{
			Out.Face = Walk.Matrix();
		}
		Walk.Float();   // the scale
		Walk.Flag();    // whether the pose is evaluated
		Out.Type = Walk.U8();
		return Walk.IsAtEnd();
	}

	/** The body's own copy of the face's regions, one column: how many regions, then of each its scale, rotation and translation (8 floats), how many
	 *  weights, and those. The counts must be the model's (the floats are finite: Matrix) */
	bool SameFaceCounts(TConstArrayView<uint8> State, const FBlock& Given, TConstArrayView<uint8> Own, const FBlock& Mine)
	{
		if (!Given.IsAs(Mine) || Given.Cols != 1)
		{
			return false;
		}
		auto WordAt = [](TConstArrayView<uint8> Bytes, const FBlock& Block, int64 Index) { return MwhIO::Get32(Bytes.GetData() + Block.First + 4 * Index); };
		auto CountAt = [&Own, &Mine, &WordAt](int64 Index)
		{
			const uint32 Word = WordAt(Own, Mine, Index);
			float Count = 0.f;
			FMemory::Memcpy(&Count, &Word, sizeof(Count));
			return int64(Count);
		};
		const int64 Num = int64(Mine.Rows);
		if (Num < 1 || WordAt(State, Given, 0) != WordAt(Own, Mine, 0))
		{
			return false;
		}
		const int64 Regions = CountAt(0);
		int64 Index = 1;
		for (int64 Region = 0; Region < Regions; ++Region)
		{
			Index += 8;
			if (Index >= Num || WordAt(State, Given, Index) != WordAt(Own, Mine, Index))
			{
				return false;
			}
			Index += 1 + FMath::Max<int64>(CountAt(Index), 0);
		}
		return Index == Num;
	}
}

bool MwhStateCheck::FaceFits(TConstArrayView<uint8> State, TConstArrayView<uint8> Own, int32 NumHeadVertices)
{
	using namespace MwhStateCheckImpl;
	FFace Mine, Given;
	if (!ReadFace(Own, MAX_int32, Mine))
	{
		// (this model writes a layout not known here: its own reader decides, as before)
		return true;
	}
	if (!ReadFace(State, NumHeadVertices - 1, Given) || !SameBytes(Given.Model, Mine.Model) || Given.Patches.Num() != Mine.Patches.Num()
		|| !Given.Vertices.IsAs(Mine.Vertices) || Given.Landmarks.Num() > 4096)
	{
		return false;
	}
	const bool bKnown = Mine.Patches.Num() == int32(UE_ARRAY_COUNT(KnownPatchVertices))
		&& SameBytes(Mine.Model, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(KnownModel), FCStringAnsi::Strlen(KnownModel)));
	for (int32 Patch = 0; Patch < Given.Patches.Num(); ++Patch)
	{
		const FFacePatch& A = Given.Patches[Patch];
		const FFacePatch& B = Mine.Patches[Patch];
		// (a model without a table whose own state has no deltas: their number is not known, only that it is not past the whole mesh's)
		const uint32 Vertices = B.Deltas.Cols > 0 ? B.Deltas.Cols : bKnown ? KnownPatchVertices[Patch] : FMath::Min(A.Deltas.Cols, Mine.Vertices.Cols);
		if (!A.Translation.Is(3, 1) || !A.Rotation.Is(4, 1) || !A.Weights.IsAs(B.Weights) || !A.Deltas.IsDeltas(Vertices))
		{
			return false;
		}
	}
	// (the normals each LOD takes from the one list: together the whole list, never past it)
	int64 Sum = 0;
	for (const int32 Num : Given.NormalsPerLod)
	{
		Sum += Num;
	}
	return Sum == int64(Given.NumNormals) && (Given.NormalsPerLod.IsEmpty() || Mine.NormalsPerLod.IsEmpty() || Given.NormalsPerLod == Mine.NormalsPerLod);
}

bool MwhStateCheck::BodyFits(TConstArrayView<uint8> State, TConstArrayView<uint8> Own)
{
	using namespace MwhStateCheckImpl;
	for (const int32 SizeBytes : { 8, 4 })
	{
		FBody Mine, Given;
		if (!ReadBody(Own, SizeBytes, Mine))
		{
			continue;
		}
		const uint32 Vertices = Mine.Vertices.Cols;
		const uint32 Joints = Mine.Joints.Cols;
		return ReadBody(State, SizeBytes, Given) && SameBytes(Given.Model, Mine.Model) && Given.Controls.IsAs(Mine.Controls) && Given.Vertices.IsAs(Mine.Vertices)
			&& Given.Joints.IsAs(Mine.Joints) && Given.Linear.IsAs(Mine.Linear) && Given.VertexDeltas.IsDeltas(Vertices) && Given.JointDeltas.IsDeltas(Joints)
			&& Given.SeamDelta.IsDeltas(Vertices) && Given.Locked.Num() <= int32(Given.Controls.Rows) && Given.bFace == Mine.bFace
			&& (!Given.bFace || SameFaceCounts(State, Given.Face, Own, Mine.Face)) && int32(Given.Type) <= MwhBodyTypes::NumFixed;
	}
	// (a layout not known here: the model's own reader decides, as before)
	return true;
}

bool MwhStateCheck::SameBody(TConstArrayView<uint8> A, TConstArrayView<uint8> B)
{
	using namespace MwhStateCheckImpl;
	constexpr float Rounding = 1e-3f;   // cm
	if (A.Num() != B.Num())
	{
		return false;
	}
	for (const int32 SizeBytes : { 8, 4 })
	{
		FBody First, Second;
		if (!ReadBody(A, SizeBytes, First) || !ReadBody(B, SizeBytes, Second))
		{
			continue;
		}
		if (!First.Vertices.IsAs(Second.Vertices) || First.Vertices.First != Second.Vertices.First || !First.Joints.IsAs(Second.Joints)
			|| First.Joints.First != Second.Joints.First)
		{
			return false;
		}
		// (in the order they stand in the state, with what is before, between and after them)
		int64 Place = 0;
		for (const FBlock* Block : { &First.Vertices, &First.Joints })
		{
			const int64 End = Block->First + 4 * int64(Block->Rows) * int64(Block->Cols);
			if (!SameBytes(A.Slice(int32(Place), int32(Block->First - Place)), B.Slice(int32(Place), int32(Block->First - Place))))
			{
				return false;
			}
			for (Place = Block->First; Place < End; Place += 4)
			{
				float One = 0.f, Other = 0.f;
				FMemory::Memcpy(&One, A.GetData() + Place, sizeof(One));
				FMemory::Memcpy(&Other, B.GetData() + Place, sizeof(Other));
				if (FMath::Abs(One - Other) > Rounding)
				{
					return false;
				}
			}
		}
		return SameBytes(A.RightChop(int32(Place)), B.RightChop(int32(Place)));
	}
	return false;
}

bool MwhStateCheck::TakeBodyNormals(TArray<uint8>& State, TConstArrayView<uint8> From)
{
	using namespace MwhStateCheckImpl;
	FFace Into, Source;
	if (!ReadFace(State, MAX_int32, Into) || !ReadFace(From, MAX_int32, Source))
	{
		return false;
	}
	State.SetNum(int32(Into.BodyPart), EAllowShrinking::No);
	State.Append(From.GetData() + Source.BodyPart, int32(int64(From.Num()) - Source.BodyPart));
	return true;
}
