// Mesh files for the Creator's From Template: a binary glTF (.glb) and a Wavefront OBJ (.obj), read with no more than the engine's JSON reader

#include "MwhMeshFile.h"

#include "Misc/Paths.h"
#include "MwhIOUtil.h"

namespace MwhMeshFileImpl
{
	/** A MetaHuman's meshes have some 100000 vertices in all: what is far beyond that is no template */
	constexpr int64 MostVertices = 4 * 1000 * 1000;
	constexpr int64 MostIndices = 24 * 1000 * 1000;

	bool IsFinite(const FVector3f& V)
	{
		return FMath::IsFinite(V.X) && FMath::IsFinite(V.Y) && FMath::IsFinite(V.Z);
	}

	/** A point farther out than this is a broken number, not a place (the engine's mesh space, cm) */
	bool IsPlace(const FVector3f& V)
	{
		return IsFinite(V) && V.GetAbsMax() < 1.0e7f;
	}

	/** glTF's axes (y up, front along +z), in centimeters, to the engine's mesh space */
	FVector3f FromYUp(const FVector3f& V)
	{
		return FVector3f(V.X, V.Z, V.Y);
	}

	// ---------------------------------------------------------------------------------------------------------------
	// glTF

	/** Whether brackets nest deeper than any real file's do (the reader's values are freed one inside the other: a file of a million
	 *  opening brackets would run the stack out) */
	bool NestsTooDeep(TConstArrayView<uint8> Json)
	{
		int32 Depth = 0;
		bool bText = false;
		for (int32 At = 0; At < Json.Num(); ++At)
		{
			const uint8 C = Json[At];
			if (bText)
			{
				At += C == '\\' ? 1 : 0;
				bText = C != '"';
			}
			else if (C == '"')
			{
				bText = true;
			}
			else if (C == '[' || C == '{')
			{
				if (++Depth > 64)
				{
					return true;
				}
			}
			else if (C == ']' || C == '}')
			{
				--Depth;
			}
		}
		return false;
	}

	/** A whole number that can be an index, a count or an offset; -1 when it is none, Missing when the field is not there */
	int64 WholeNumber(const FJsonObject& Object, const TCHAR* Field, int64 Missing)
	{
		if (!Object.HasField(Field))
		{
			return Missing;
		}
		double Value = -1.0;
		return Object.TryGetNumberField(Field, Value) && Value >= 0.0 && Value <= double(MAX_int32) ? int64(Value) : int64(-1);
	}

	int64 WholeNumber(const TSharedPtr<FJsonValue>& Value)
	{
		double Number = -1.0;
		return Value.IsValid() && Value->TryGetNumber(Number) && Number >= 0.0 && Number <= double(MAX_int32) ? int64(Number) : int64(-1);
	}

	struct FGltf
	{
		TSharedPtr<FJsonObject> Root;
		TConstArrayView<uint8> Bin;
		/** Why something of it could not be read */
		FString Why;

		/** The object at Index of one of the file's lists (nodes, meshes, accessors ...); null when there is none */
		const FJsonObject* Item(const TCHAR* List, int64 Index) const
		{
			const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
			const TSharedPtr<FJsonObject>* Object = nullptr;
			return Root->TryGetArrayField(List, Values) && Values && Index >= 0 && Index < Values->Num() && (*Values)[int32(Index)].IsValid()
				&& (*Values)[int32(Index)]->TryGetObject(Object) && Object ? Object->Get() : nullptr;
		}
		int32 Count(const TCHAR* List) const
		{
			const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
			return Root->TryGetArrayField(List, Values) && Values ? Values->Num() : 0;
		}
	};

	/** The numbers an accessor points at: checked to lie in the file */
	struct FAccessor
	{
		const uint8* Data = nullptr;
		int32 Count = 0;
		int64 Stride = 0;
		int32 Component = 0;
		bool bNormalized = false;

		float AsFloat(int32 Element, int32 Which) const
		{
			const uint8* At = Data + Element * Stride;
			switch (Component)
			{
			case 5126:
			{
				float Value;
				FMemory::Memcpy(&Value, At + Which * 4, sizeof(Value));
				return Value;
			}
			case 5123: return float(MwhIO::Get16(At + Which * 2)) / 65535.f;
			default: return float(At[Which]) / 255.f;
			}
		}
		uint32 AsIndex(int32 Element) const
		{
			const uint8* At = Data + Element * Stride;
			return Component == 5125 ? MwhIO::Get32(At) : Component == 5123 ? MwhIO::Get16(At) : At[0];
		}
	};

	/** Type: glTF's name of the element ("VEC3"), with Width numbers in it; bIndex: an index list */
	bool OpenAccessor(FGltf& File, int64 Index, const TCHAR* Type, int32 Width, bool bIndex, FAccessor& Out)
	{
		const FJsonObject* Accessor = File.Item(TEXT("accessors"), Index);
		FString HasType;
		if (!Accessor || !Accessor->TryGetStringField(TEXT("type"), HasType) || HasType != Type)
		{
			File.Why = TEXT("is damaged: a list of its mesh is missing");
			return false;
		}
		if (Accessor->HasField(TEXT("sparse")) || !Accessor->HasField(TEXT("bufferView")))
		{
			File.Why = TEXT("stores its mesh as changes to another one (sparse data), which cannot be read here: apply the shape keys and export it again");
			return false;
		}
		Out.Component = int32(WholeNumber(*Accessor, TEXT("componentType"), -1));
		Accessor->TryGetBoolField(TEXT("normalized"), Out.bNormalized);
		const int64 Bytes = Out.Component == 5126 || Out.Component == 5125 ? 4 : Out.Component == 5123 ? 2 : Out.Component == 5121 ? 1 : 0;
		// (points and matrices are floats; texture coordinates may be normalised integers; indices are never floats)
		const bool bKind = bIndex ? Bytes > 0 && Out.Component != 5126 : Out.Component == 5126 || (Width == 2 && Out.bNormalized && (Bytes == 1 || Bytes == 2));
		if (!bKind)
		{
			File.Why = TEXT("stores its numbers in a short form (quantized), which cannot be read here: export it again without quantization");
			return false;
		}
		const int64 Num = WholeNumber(*Accessor, TEXT("count"), -1);
		const FJsonObject* View = File.Item(TEXT("bufferViews"), WholeNumber(*Accessor, TEXT("bufferView"), -1));
		if (!View || Num < 1)
		{
			File.Why = TEXT("is damaged: a list of its mesh is empty");
			return false;
		}
		if (Num > (bIndex ? MostIndices : MostVertices))
		{
			File.Why = TEXT("holds far more vertices than a MetaHuman (a mesh of the MetaHuman's own vertices is needed, not a scan or a sculpt)");
			return false;
		}
		const int64 ViewStart = WholeNumber(*View, TEXT("byteOffset"), 0), ViewBytes = WholeNumber(*View, TEXT("byteLength"), -1);
		const int64 Offset = WholeNumber(*Accessor, TEXT("byteOffset"), 0), Element = Bytes * Width;
		const int64 Stride = WholeNumber(*View, TEXT("byteStride"), Element);
		if (WholeNumber(*View, TEXT("buffer"), 0) != 0 || ViewStart < 0 || ViewBytes < 0 || Offset < 0 || Stride < Element || ViewStart + ViewBytes > File.Bin.Num()
			|| Offset + Stride * (Num - 1) + Element > ViewBytes)
		{
			File.Why = TEXT("is damaged or cut short: its mesh points past the end of the file");
			return false;
		}
		Out.Data = File.Bin.GetData() + ViewStart + Offset;
		Out.Count = int32(Num);
		Out.Stride = Stride;
		return true;
	}

	/** A node's own place (row vectors, as the engine's matrices): its matrix, or its translation, rotation and scale */
	FMatrix NodeMatrix(const FJsonObject& Node)
	{
		auto Numbers = [&Node](const TCHAR* Field, int32 Num, double* Out)
		{
			const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
			if (!Node.TryGetArrayField(Field, Values) || !Values || Values->Num() != Num)
			{
				return false;
			}
			for (int32 Index = 0; Index < Num; ++Index)
			{
				double Value = 0.0;
				if (!(*Values)[Index].IsValid() || !(*Values)[Index]->TryGetNumber(Value) || !FMath::IsFinite(Value))
				{
					return false;
				}
				Out[Index] = Value;
			}
			return true;
		};
		FMatrix Matrix = FMatrix::Identity;
		double M[16];
		if (Numbers(TEXT("matrix"), 16, M))
		{
			// (glTF writes column after column of a matrix for column vectors: row after row of the engine's)
			for (int32 Row = 0; Row < 4; ++Row)
			{
				for (int32 Column = 0; Column < 4; ++Column)
				{
					Matrix.M[Row][Column] = M[Row * 4 + Column];
				}
			}
			return Matrix;
		}
		double T[3] = { 0.0, 0.0, 0.0 }, R[4] = { 0.0, 0.0, 0.0, 1.0 }, S[3] = { 1.0, 1.0, 1.0 };
		Numbers(TEXT("translation"), 3, T);
		Numbers(TEXT("rotation"), 4, R);
		Numbers(TEXT("scale"), 3, S);
		FQuat Rotation(R[0], R[1], R[2], R[3]);
		Rotation.Normalize();
		return FTransform(Rotation, FVector(T[0], T[1], T[2]), FVector(S[0], S[1], S[2])).ToMatrixWithScale();
	}

	/** The extension a file cannot be read without, in the words its exporter has for it */
	bool HasCompression(const FGltf& File, FString& OutWhy)
	{
		const TArray<TSharedPtr<FJsonValue>>* Needed = nullptr;
		if (File.Root->TryGetArrayField(TEXT("extensionsRequired"), Needed) && Needed)
		{
			for (const TSharedPtr<FJsonValue>& Value : *Needed)
			{
				FString Name;
				if (Value.IsValid() && Value->TryGetString(Name) && (Name.Contains(TEXT("draco")) || Name.Contains(TEXT("meshopt")) || Name.Contains(TEXT("quantization"))))
				{
					OutWhy = TEXT("is compressed, which cannot be read here: export it again with mesh compression off");
					return true;
				}
			}
		}
		return false;
	}

	/** One primitive's triangles, moved by World, as a part. False: File.Why; a primitive that holds no triangles is left out (true) */
	bool ReadPrimitive(FGltf& File, const FJsonObject& Primitive, const FMatrix& World, const FString& Name, int32 Object, TArray<FMwhMeshPart>& Out)
	{
		const TSharedPtr<FJsonObject>* Attributes = nullptr;
		if (WholeNumber(Primitive, TEXT("mode"), 4) != 4 || !Primitive.TryGetObjectField(TEXT("attributes"), Attributes) || !Attributes || !Attributes->IsValid()
			|| !(*Attributes)->HasField(TEXT("POSITION")))
		{
			return true;
		}
		FAccessor Positions, Uvs, Indices;
		if (!OpenAccessor(File, WholeNumber(**Attributes, TEXT("POSITION"), -1), TEXT("VEC3"), 3, false, Positions))
		{
			return false;
		}
		const bool bUvs = (*Attributes)->HasField(TEXT("TEXCOORD_0"));
		if (bUvs && !OpenAccessor(File, WholeNumber(**Attributes, TEXT("TEXCOORD_0"), -1), TEXT("VEC2"), 2, false, Uvs))
		{
			return false;
		}
		const bool bIndexed = Primitive.HasField(TEXT("indices"));
		if (bIndexed && !OpenAccessor(File, WholeNumber(Primitive, TEXT("indices"), -1), TEXT("SCALAR"), 1, true, Indices))
		{
			return false;
		}
		if (bUvs && Uvs.Count != Positions.Count)
		{
			File.Why = TEXT("is damaged: its mesh has not as many texture coordinates as vertices");
			return false;
		}
		FMwhMeshPart Part;
		Part.Name = Name;
		Part.Object = Object;
		Part.bHasUvs = bUvs;
		Part.CornerPoint.Reserve(Positions.Count);
		Part.CornerUv.Reserve(Positions.Count);
		TMap<FVector3f, int32> PointAt;
		PointAt.Reserve(Positions.Count);
		for (int32 Vertex = 0; Vertex < Positions.Count; ++Vertex)
		{
			const FVector P(Positions.AsFloat(Vertex, 0), Positions.AsFloat(Vertex, 1), Positions.AsFloat(Vertex, 2));
			// (meters to centimeters)
			const FVector3f Place = FromYUp(FVector3f(FVector(World.TransformPosition(P))) * 100.f);
			if (!IsPlace(Place))
			{
				File.Why = TEXT("is damaged: some of its vertices are at no real place");
				return false;
			}
			int32& Point = PointAt.FindOrAdd(Place, INDEX_NONE);
			if (Point == INDEX_NONE)
			{
				Point = Part.Points.Add(Place);
			}
			Part.CornerPoint.Add(Point);
			Part.CornerUv.Add(bUvs ? FVector2f(Uvs.AsFloat(Vertex, 0), Uvs.AsFloat(Vertex, 1)) : FVector2f::ZeroVector);
		}
		const int32 NumCorners = bIndexed ? Indices.Count : Positions.Count;
		Part.Triangles.Reserve(NumCorners);
		for (int32 Corner = 0; Corner + 2 < NumCorners; Corner += 3)
		{
			for (int32 Step = 0; Step < 3; ++Step)
			{
				const uint32 Vertex = bIndexed ? Indices.AsIndex(Corner + Step) : uint32(Corner + Step);
				if (Vertex >= uint32(Positions.Count))
				{
					File.Why = TEXT("is damaged: a face uses a vertex that is not there");
					return false;
				}
				Part.Triangles.Add(int32(Vertex));
			}
		}
		if (!Part.Triangles.IsEmpty())
		{
			Out.Add(MoveTemp(Part));
		}
		return true;
	}

	/** Every mesh of the file's scene where its node puts it */
	bool ReadGlb(const TArray<uint8>& Bytes, TArray<FMwhMeshPart>& Out, FString& OutWhy)
	{
		constexpr uint32 Magic = 0x46546C67, JsonChunk = 0x4E4F534A, BinChunk = 0x004E4942;
		if (Bytes.Num() < 20 || MwhIO::Get32(Bytes.GetData()) != Magic || MwhIO::Get32(Bytes.GetData() + 4) != 2)
		{
			OutWhy = TEXT("is not a .glb file (binary glTF 2.0)");
			return false;
		}
		FGltf File;
		for (int64 At = 12; At + 8 <= Bytes.Num();)
		{
			const int64 Length = MwhIO::Get32(Bytes.GetData() + At);
			const uint32 Kind = MwhIO::Get32(Bytes.GetData() + At + 4);
			if (At + 8 + Length > Bytes.Num())
			{
				OutWhy = TEXT("is cut short: it is not all there");
				return false;
			}
			const TConstArrayView<uint8> Chunk = MakeArrayView(Bytes.GetData() + At + 8, int32(Length));
			if (Kind == JsonChunk && !File.Root.IsValid())
			{
				if (Chunk.Num() > 32 * 1024 * 1024 || NestsTooDeep(Chunk))
				{
					OutWhy = TEXT("is damaged: its description is no real scene");
					return false;
				}
				File.Root = MwhIO::ParseJson(MwhIO::FromUtf8(Chunk));
			}
			else if (Kind == BinChunk && File.Bin.IsEmpty())
			{
				File.Bin = Chunk;
			}
			// (chunks are filled up to four bytes)
			At += 8 + Align(Length, int64(4));
		}
		if (!File.Root.IsValid())
		{
			OutWhy = TEXT("is damaged: its description cannot be read");
			return false;
		}
		if (HasCompression(File, OutWhy))
		{
			return false;
		}

		// the nodes of the scene, each once, with their places
		const int32 NumNodes = File.Count(TEXT("nodes"));
		if (NumNodes > 200000)
		{
			OutWhy = TEXT("holds a whole scene: export the character's meshes alone");
			return false;
		}
		TArray<FMatrix> World;
		World.Init(FMatrix::Identity, NumNodes);
		TBitArray<> Seen(false, NumNodes);
		TArray<int32> Order;
		TArray<TPair<int32, int32>> Open;   // (a node and its parent)
		auto OpenAll = [&Open, NumNodes](const FJsonObject* Holder, const TCHAR* Field, int32 Parent)
		{
			const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
			if (Holder && Holder->TryGetArrayField(Field, List) && List)
			{
				for (int32 Index = List->Num() - 1; Index >= 0; --Index)
				{
					const int64 Node = WholeNumber((*List)[Index]);
					if (Node >= 0 && Node < NumNodes)
					{
						Open.Emplace(int32(Node), Parent);
					}
				}
			}
		};
		const FJsonObject* Scene = File.Item(TEXT("scenes"), WholeNumber(*File.Root, TEXT("scene"), 0));
		OpenAll(Scene, TEXT("nodes"), INDEX_NONE);
		if (Open.IsEmpty())
		{
			for (int32 Node = NumNodes - 1; Node >= 0; --Node)
			{
				Open.Emplace(Node, INDEX_NONE);
			}
		}
		while (!Open.IsEmpty())
		{
			const TPair<int32, int32> Next = Open.Pop(EAllowShrinking::No);
			const FJsonObject* Node = File.Item(TEXT("nodes"), Next.Key);
			if (!Node || Seen[Next.Key])
			{
				continue;
			}
			Seen[Next.Key] = true;
			World[Next.Key] = Next.Value == INDEX_NONE ? NodeMatrix(*Node) : NodeMatrix(*Node) * World[Next.Value];
			Order.Add(Next.Key);
			OpenAll(Node, TEXT("children"), Next.Key);
		}

		int64 NumRead = 0;
		for (const int32 NodeIndex : Order)
		{
			const FJsonObject* Node = File.Item(TEXT("nodes"), NodeIndex);
			const FJsonObject* Mesh = Node->HasField(TEXT("mesh")) ? File.Item(TEXT("meshes"), WholeNumber(*Node, TEXT("mesh"), -1)) : nullptr;
			const TArray<TSharedPtr<FJsonValue>>* Primitives = nullptr;
			if (!Mesh || !Mesh->TryGetArrayField(TEXT("primitives"), Primitives) || !Primitives)
			{
				continue;
			}
			FMatrix Place = World[NodeIndex];
			// (a mesh on a skeleton is where its joints hold it, not where its node is: at rest every joint holds it at the same place)
			if (const FJsonObject* Skin = Node->HasField(TEXT("skin")) ? File.Item(TEXT("skins"), WholeNumber(*Node, TEXT("skin"), -1)) : nullptr)
			{
				const TArray<TSharedPtr<FJsonValue>>* Joints = nullptr;
				const int64 Joint = Skin->TryGetArrayField(TEXT("joints"), Joints) && Joints && !Joints->IsEmpty() ? WholeNumber((*Joints)[0]) : int64(-1);
				if (Joint >= 0 && Joint < NumNodes)
				{
					FMatrix Bind = FMatrix::Identity;
					FAccessor Inverse;
					if (Skin->HasField(TEXT("inverseBindMatrices")))
					{
						if (!OpenAccessor(File, WholeNumber(*Skin, TEXT("inverseBindMatrices"), -1), TEXT("MAT4"), 16, false, Inverse))
						{
							OutWhy = File.Why;
							return false;
						}
						for (int32 Number = 0; Number < 16; ++Number)
						{
							Bind.M[Number / 4][Number % 4] = Inverse.AsFloat(0, Number);
						}
					}
					Place = Bind * World[int32(Joint)];
				}
			}
			FString Name;
			if (!Node->TryGetStringField(TEXT("name"), Name) || Name.IsEmpty())
			{
				Mesh->TryGetStringField(TEXT("name"), Name);
			}
			for (const TSharedPtr<FJsonValue>& Value : *Primitives)
			{
				const TSharedPtr<FJsonObject>* Primitive = nullptr;
				if (!Value.IsValid() || !Value->TryGetObject(Primitive) || !Primitive || !Primitive->IsValid())
				{
					continue;
				}
				const int32 Before = Out.Num();
				if (!ReadPrimitive(File, **Primitive, Place, Name.Left(120), NodeIndex, Out))
				{
					OutWhy = File.Why;
					return false;
				}
				// (one small list named by thousands of nodes is a large scene all the same)
				NumRead += Out.Num() > Before ? Out.Last().CornerPoint.Num() + Out.Last().Triangles.Num() / 3 : 0;
				if (NumRead > MostVertices * 3)
				{
					OutWhy = TEXT("holds far more vertices than a MetaHuman: export the character's meshes alone");
					return false;
				}
			}
		}
		return true;
	}

	// ---------------------------------------------------------------------------------------------------------------
	// OBJ

	/** The words of a line, one after the other */
	struct FWords
	{
		const uint8* At = nullptr;
		const uint8* End = nullptr;

		static bool IsBlank(uint8 C) { return C == ' ' || C == '\t' || C == '\r'; }
		TConstArrayView<uint8> Next()
		{
			while (At < End && IsBlank(*At))
			{
				++At;
			}
			const uint8* Start = At;
			while (At < End && !IsBlank(*At))
			{
				++At;
			}
			return MakeArrayView(Start, int32(At - Start));
		}
		FString Rest()
		{
			while (At < End && IsBlank(*At))
			{
				++At;
			}
			return MwhIO::FromUtf8(MakeArrayView(At, FMath::Min(int32(End - At), 120))).TrimEnd();
		}
	};

	/** A number as an OBJ writes it, whatever the machine's own decimal sign is; NaN when the word is none */
	float ReadFloat(TConstArrayView<uint8> Word)
	{
		ANSICHAR Text[48];
		if (Word.IsEmpty() || Word.Num() >= int32(UE_ARRAY_COUNT(Text)))
		{
			return NAN;
		}
		for (int32 Index = 0; Index < Word.Num(); ++Index)
		{
			const uint8 C = Word[Index];
			if (!((C >= '0' && C <= '9') || C == '-' || C == '+' || C == '.' || C == 'e' || C == 'E'))
			{
				return NAN;
			}
			Text[Index] = ANSICHAR(C);
		}
		Text[Word.Num()] = '\0';
		return float(FCStringAnsi::Atod(Text));
	}

	/** One of a corner's numbers ("12/7/3"): from 1, or from the end of the list so far when it is negative; -1: none, or a bad one */
	int32 ReadIndex(TConstArrayView<uint8>& Word, int32 Num)
	{
		int64 Value = 0;
		int32 At = 0;
		const bool bNegative = !Word.IsEmpty() && Word[0] == '-';
		for (At = bNegative ? 1 : 0; At < Word.Num() && Word[At] >= '0' && Word[At] <= '9'; ++At)
		{
			Value = FMath::Min<int64>(Value * 10 + (Word[At] - '0'), MAX_int32);
		}
		Word = Word.RightChop(FMath::Min(At + 1, Word.Num()));
		const int64 Index = bNegative ? Num - Value : Value - 1;
		return Value > 0 && Index >= 0 && Index < Num ? int32(Index) : INDEX_NONE;
	}

	bool ReadObj(const TArray<uint8>& Bytes, TArray<FMwhMeshPart>& Out, FString& OutWhy)
	{
		TArray<FVector3f> Points;
		TArray<FVector2f> Uvs;
		/** The part being read: its corners name the file's points until it is closed */
		FMwhMeshPart Part;
		TMap<uint64, int32> CornerOf;
		int32 NumObjects = 0;
		int64 NumCorners = 0;
		TArray<int32> LocalPoint;   // (per point of the file: its index in the part being closed)
		TArray<int32> Used;
		auto Close = [&]()
		{
			if (!Part.Triangles.IsEmpty())
			{
				// the part's points: those its faces use, in the file's order
				LocalPoint.SetNumUninitialized(Points.Num(), EAllowShrinking::No);
				Used = Part.CornerPoint;
				Used.Sort();
				int32 Last = INDEX_NONE;
				for (const int32 Point : Used)
				{
					if (Point != Last)
					{
						LocalPoint[Point] = Part.Points.Add(Points[Point]);
						Last = Point;
					}
				}
				for (int32& Point : Part.CornerPoint)
				{
					Point = LocalPoint[Point];
				}
				NumCorners += Part.CornerPoint.Num();
				Part.Object = NumObjects++;
				Out.Add(MoveTemp(Part));
			}
			Part = FMwhMeshPart();
			Part.bHasUvs = true;
			CornerOf.Reset();
		};
		Close();
		const uint8* At = Bytes.GetData();
		const uint8* const End = At + Bytes.Num();
		int64 NumTriangles = 0;
		while (At < End)
		{
			const uint8* LineEnd = static_cast<const uint8*>(memchr(At, '\n', size_t(End - At)));
			LineEnd = LineEnd ? LineEnd : End;
			FWords Words{ At, LineEnd };
			At = LineEnd + 1;
			const TConstArrayView<uint8> Kind = Words.Next();
			if (Kind.Num() == 1 && Kind[0] == 'v')
			{
				const float X = ReadFloat(Words.Next()), Y = ReadFloat(Words.Next()), Z = ReadFloat(Words.Next());
				const FVector3f Place = FromYUp(FVector3f(X, Y, Z));
				if (!IsPlace(Place))
				{
					OutWhy = TEXT("is damaged: some of its vertices are at no real place");
					return false;
				}
				Points.Add(Place);
			}
			else if (Kind.Num() == 2 && Kind[0] == 'v' && Kind[1] == 't')
			{
				const float U = ReadFloat(Words.Next()), V = ReadFloat(Words.Next());
				// (an OBJ counts v from the bottom)
				Uvs.Add(FVector2f(U, 1.f - V));
			}
			else if (Kind.Num() == 1 && Kind[0] == 'f')
			{
				int32 First = INDEX_NONE, Before = INDEX_NONE;
				for (TConstArrayView<uint8> Word = Words.Next(); !Word.IsEmpty(); Word = Words.Next())
				{
					const bool bUv = Word.Contains(uint8('/'));
					const int32 Point = ReadIndex(Word, Points.Num());
					const int32 Uv = bUv && !Word.IsEmpty() && Word[0] != '/' ? ReadIndex(Word, Uvs.Num()) : INDEX_NONE;
					if (Point == INDEX_NONE)
					{
						OutWhy = TEXT("is damaged: a face uses a vertex that is not there");
						return false;
					}
					int32& Corner = CornerOf.FindOrAdd((uint64(uint32(Point)) << 32) | uint32(Uv), INDEX_NONE);
					if (Corner == INDEX_NONE)
					{
						Corner = Part.CornerPoint.Add(Point);
						Part.CornerUv.Add(Uv == INDEX_NONE ? FVector2f::ZeroVector : Uvs[Uv]);
						Part.bHasUvs &= Uv != INDEX_NONE;
					}
					if (First == INDEX_NONE)
					{
						First = Corner;
					}
					else
					{
						if (Before != INDEX_NONE)
						{
							Part.Triangles.Append({ First, Before, Corner });
							++NumTriangles;
						}
						Before = Corner;
					}
				}
			}
			else if (Kind.Num() == 1 && (Kind[0] == 'o' || Kind[0] == 'g'))
			{
				Close();
				Part.Name = Words.Rest();
			}
			if (Points.Num() > MostVertices || Uvs.Num() > MostVertices || NumTriangles > MostIndices / 3 || NumCorners > MostIndices)
			{
				OutWhy = TEXT("holds far more vertices than a MetaHuman (a mesh of the MetaHuman's own vertices is needed, not a scan or a sculpt)");
				return false;
			}
		}
		Close();
		return true;
	}
}

bool FMwhMeshFile::IsMeshName(const FString& FileName)
{
	const FString Ext = FPaths::GetExtension(FileName).ToLower();
	return Ext == TEXT("glb") || Ext == TEXT("obj");
}

bool FMwhMeshFile::Read(const TArray<uint8>& Bytes, const FString& FileName, FMwhMeshFile& Out, FString& OutWhy)
{
	using namespace MwhMeshFileImpl;
	Out = FMwhMeshFile();
	Out.Name = FPaths::GetCleanFilename(FileName);
	Out.bLoose = FPaths::GetExtension(FileName).ToLower() == TEXT("obj");
	FString Why;
	bool bOk = Out.bLoose ? ReadObj(Bytes, Out.Parts, Why) : ReadGlb(Bytes, Out.Parts, Why);
	if (bOk && Out.Parts.IsEmpty())
	{
		bOk = false;
		Why = TEXT("holds no mesh with faces");
	}
	if (!bOk)
	{
		OutWhy = FString::Printf(TEXT("%s %s."), *Out.Name, *Why);
		Out.Parts.Empty();
	}
	return bOk;
}

FMwhMeshPart FMwhMeshFile::Join(TConstArrayView<int32> Which) const
{
	FMwhMeshPart All;
	All.bHasUvs = true;
	for (const int32 Index : Which)
	{
		const FMwhMeshPart& Part = Parts[Index];
		const int32 FirstPoint = All.Points.Num(), FirstCorner = All.CornerPoint.Num();
		All.Name = All.Name.IsEmpty() ? Part.Name : All.Name;
		All.Object = Part.Object;
		All.bHasUvs &= Part.bHasUvs;
		All.Points.Append(Part.Points);
		All.CornerUv.Append(Part.CornerUv);
		All.CornerPoint.Reserve(FirstCorner + Part.CornerPoint.Num());
		for (const int32 Point : Part.CornerPoint)
		{
			All.CornerPoint.Add(FirstPoint + Point);
		}
		All.Triangles.Reserve(All.Triangles.Num() + Part.Triangles.Num());
		for (const int32 Corner : Part.Triangles)
		{
			All.Triangles.Add(FirstCorner + Corner);
		}
	}
	return All;
}
