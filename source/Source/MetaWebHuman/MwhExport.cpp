#include "MwhExport.h"

#include "DNAReader.h"
#include "Dom/JsonObject.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "Modules/ModuleManager.h"
#include "MwhIOUtil.h"
#include "MwhSkinSynthesis.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace MwhExportImpl
{
	/** The pieces of a GLB's binary chunk and the JSON that names them */
	struct FGlb
	{
		TArray<uint8> Bin;
		TArray<TSharedPtr<FJsonValue>> BufferViews;
		TArray<TSharedPtr<FJsonValue>> Accessors;

		int32 AddView(const void* Data, int64 Bytes, int32 Target)
		{
			while (Bin.Num() % 4 != 0)
			{
				Bin.Add(0);
			}
			const int64 Offset = Bin.Num();
			Bin.Append(static_cast<const uint8*>(Data), Bytes);
			TSharedRef<FJsonObject> View = MakeShared<FJsonObject>();
			View->SetNumberField(TEXT("buffer"), 0);
			View->SetNumberField(TEXT("byteOffset"), double(Offset));
			View->SetNumberField(TEXT("byteLength"), double(Bytes));
			if (Target)
			{
				View->SetNumberField(TEXT("target"), Target);
			}
			BufferViews.Add(MakeShared<FJsonValueObject>(View));
			return BufferViews.Num() - 1;
		}

		int32 AddAccessor(int32 View, int32 ComponentType, int32 Count, const TCHAR* Type, const TArray<double>* Min = nullptr, const TArray<double>* Max = nullptr)
		{
			TSharedRef<FJsonObject> A = MakeShared<FJsonObject>();
			A->SetNumberField(TEXT("bufferView"), View);
			A->SetNumberField(TEXT("componentType"), ComponentType);
			A->SetNumberField(TEXT("count"), Count);
			A->SetStringField(TEXT("type"), Type);
			auto Numbers = [](const TArray<double>& V)
			{
				TArray<TSharedPtr<FJsonValue>> Out;
				for (const double X : V)
				{
					Out.Add(MakeShared<FJsonValueNumber>(X));
				}
				return Out;
			};
			if (Min)
			{
				A->SetArrayField(TEXT("min"), Numbers(*Min));
			}
			if (Max)
			{
				A->SetArrayField(TEXT("max"), Numbers(*Max));
			}
			Accessors.Add(MakeShared<FJsonValueObject>(A));
			return Accessors.Num() - 1;
		}
	};

	/** glTF's names for a DNA mesh: "head_lod0_mesh" is "head" */
	FString NodeName(const FString& MeshName)
	{
		FString Name = MeshName;
		Name.RemoveFromEnd(TEXT("_mesh"));
		Name.RemoveFromEnd(TEXT("_lod0"));
		return Name;
	}

	/** glTF's system in the DNA's own terms: +X is the character's left, +Y up, +Z front (a right-handed system) */
	FVector3f DirectionToGltf(EDirection Direction)
	{
		switch (Direction)
		{
		case EDirection::Left: return FVector3f(1.f, 0.f, 0.f);
		case EDirection::Right: return FVector3f(-1.f, 0.f, 0.f);
		case EDirection::Up: return FVector3f(0.f, 1.f, 0.f);
		case EDirection::Down: return FVector3f(0.f, -1.f, 0.f);
		case EDirection::Front: return FVector3f(0.f, 0.f, 1.f);
		default: return FVector3f(0.f, 0.f, -1.f);
		}
	}

	/** The reader's coordinate system as a matrix to glTF's: the vector's x lies along the system's first axis, y along its second, z along its third */
	struct FToGltf
	{
		FVector3f Column[3];
		bool bMirrors = false;
		explicit FToGltf(const FCoordinateSystem& System)
		{
			Column[0] = DirectionToGltf(System.XAxis);
			Column[1] = DirectionToGltf(System.YAxis);
			Column[2] = DirectionToGltf(System.ZAxis);
			bMirrors = FVector3f::DotProduct(FVector3f::CrossProduct(Column[0], Column[1]), Column[2]) < 0.f;
		}
		FVector3f operator()(const FVector& V) const
		{
			return Column[0] * float(V.X) + Column[1] * float(V.Y) + Column[2] * float(V.Z);
		}
	};

	/** One DNA mesh as a glTF primitive: a vertex per vertex layout (position, texture coordinate and normal together), the faces
	 *  triangulated as fans */
	bool AddPrimitive(FGlb& Glb, const IDNAReader& Dna, uint16 Mesh, TArray<TSharedPtr<FJsonValue>>& OutPrimitives, const TArray<int32>* OnlyPositions = nullptr)
	{
		// The readers here come from the models (the face's StateToDna, the body's), which read their archetype DNA as the legacy reader gives
		// it: x to the character's left, y to its front, z up (measured: the head's z runs 118 to 153 cm), whatever the reader's own label says
		// (the engine's "UEMHC legacy case": DNA data that differ from the DNA config)
		const FToGltf Convert(FCoordinateSystem(EDirection::Left, EDirection::Front, EDirection::Up));
		const uint32 NumLayouts = Dna.GetVertexLayoutCount(Mesh);
		const uint32 NumFaces = Dna.GetFaceCount(Mesh);
		if (NumLayouts == 0 || NumFaces == 0)
		{
			return false;
		}
		// (only the positions in OnlyPositions, when given: a face with a corner outside them is left out, and the vertices no face uses are not written)
		TBitArray<> Wanted;
		if (OnlyPositions)
		{
			Wanted.Init(false, int32(Dna.GetVertexPositionCount(Mesh)));
			for (const int32 Position : *OnlyPositions)
			{
				if (Wanted.IsValidIndex(Position))
				{
					Wanted[Position] = true;
				}
			}
		}
		TArray<FVector3f> Positions;
		TArray<FVector3f> Normals;
		TArray<FVector2f> Uvs;
		TArray<int32> Remap;
		Remap.Init(INDEX_NONE, int32(NumLayouts));
		// (the DNA position each written vertex has, to weld the normals recomputed below)
		TArray<int32> PositionOf;
		TArray<double> Min = { 1e30, 1e30, 1e30 }, Max = { -1e30, -1e30, -1e30 };
		// (centimeters to meters)
		constexpr float Scale = 0.01f;
		auto Use = [&](uint32 Layout) -> uint32
		{
			if (Remap[int32(Layout)] != INDEX_NONE)
			{
				return uint32(Remap[int32(Layout)]);
			}
			const FVertexLayout L = Dna.GetVertexLayout(Mesh, Layout);
			const FVector P = Dna.GetVertexPosition(Mesh, uint32(L.Position));
			const FVector N = Dna.GetVertexNormal(Mesh, uint32(L.Normal));
			const FTextureCoordinate T = Dna.GetVertexTextureCoordinate(Mesh, uint32(L.TextureCoordinate));
			const FVector3f Position = Convert(P) * Scale;
			Positions.Add(Position);
			Normals.Add(Convert(N));
			Uvs.Add(FVector2f(T.U, 1.f - T.V));
			PositionOf.Add(int32(L.Position));
			for (int32 C = 0; C < 3; ++C)
			{
				Min[C] = FMath::Min<double>(Min[C], Position[C]);
				Max[C] = FMath::Max<double>(Max[C], Position[C]);
			}
			Remap[int32(Layout)] = Positions.Num() - 1;
			return uint32(Positions.Num() - 1);
		};
		auto IsWanted = [&](uint32 Layout)
		{
			return !OnlyPositions || Wanted[int32(Dna.GetVertexLayout(Mesh, Layout).Position)];
		};
		// (glTF's front faces are counter-clockwise; a mirroring conversion turns the DNA's order round)
		// (measured against the DNA's own normals: with the models' readers, whose order is labelled counter-clockwise, a mirroring conversion
		// keeps the corner order, and a clockwise label would reverse it)
		const bool bClockwise = (Dna.GetFaceWindingOrder() == EFaceWindingOrder::CW) == Convert.bMirrors;
		TArray<uint32> Indices;
		Indices.Reserve(NumFaces * 6);
		for (uint32 Face = 0; Face < NumFaces; ++Face)
		{
			const TArrayView<const uint32> Corners = Dna.GetFaceVertexLayoutIndices(Mesh, Face);
			bool bKeep = true;
			for (const uint32 Layout : Corners)
			{
				bKeep = bKeep && IsWanted(Layout);
			}
			if (!bKeep)
			{
				continue;
			}
			for (int32 Corner = 1; Corner + 1 < Corners.Num(); ++Corner)
			{
				const uint32 A = Use(Corners[0]), B = Use(Corners[Corner]), C = Use(Corners[Corner + 1]);
				if (bClockwise)
				{
					Indices.Add(A); Indices.Add(C); Indices.Add(B);
				}
				else
				{
					Indices.Add(A); Indices.Add(B); Indices.Add(C);
				}
			}
		}
		if (Indices.IsEmpty())
		{
			return false;
		}
		// The DNA's normals are the mesh's own for the head and the parametric body; a fixed body's combined mesh carries its archetype's,
		// which do not follow its faces (measured: 94 % of its faces face away from them, a dark patchy body in Blender, against 100 % for the
		// others). A mesh whose normals disagree with its faces gets normals computed from them, welded by position.
		{
			int32 Agree = 0;
			const int32 NumTriangles = Indices.Num() / 3;
			for (int32 T = 0; T < NumTriangles; ++T)
			{
				const FVector3f& A = Positions[int32(Indices[3 * T])];
				const FVector3f Face = FVector3f::CrossProduct(Positions[int32(Indices[3 * T + 1])] - A, Positions[int32(Indices[3 * T + 2])] - A);
				const FVector3f Sum = Normals[int32(Indices[3 * T])] + Normals[int32(Indices[3 * T + 1])] + Normals[int32(Indices[3 * T + 2])];
				Agree += FVector3f::DotProduct(Face, Sum) > 0.f ? 1 : 0;
			}
			if (NumTriangles > 0 && Agree < NumTriangles * 99 / 100)
			{
				TMap<int32, FVector3f> Welded;
				for (int32 T = 0; T < NumTriangles; ++T)
				{
					const FVector3f& A = Positions[int32(Indices[3 * T])];
					const FVector3f Face = FVector3f::CrossProduct(Positions[int32(Indices[3 * T + 1])] - A, Positions[int32(Indices[3 * T + 2])] - A);
					for (int32 Corner = 0; Corner < 3; ++Corner)
					{
						Welded.FindOrAdd(PositionOf[int32(Indices[3 * T + Corner])], FVector3f::ZeroVector) += Face;
					}
				}
				for (int32 V = 0; V < Normals.Num(); ++V)
				{
					const FVector3f* Sum = Welded.Find(PositionOf[V]);
					// (the sums are tiny, triangle areas in square meters: a tolerance of the default's size would zero them)
					Normals[V] = Sum ? Sum->GetSafeNormal(1.0e-30f) : Normals[V];
				}
			}
		}
		const int32 PositionView = Glb.AddView(Positions.GetData(), Positions.Num() * sizeof(FVector3f), 34962);
		const int32 NormalView = Glb.AddView(Normals.GetData(), Normals.Num() * sizeof(FVector3f), 34962);
		const int32 UvView = Glb.AddView(Uvs.GetData(), Uvs.Num() * sizeof(FVector2f), 34962);
		const int32 IndexView = Glb.AddView(Indices.GetData(), Indices.Num() * sizeof(uint32), 34963);
		TSharedRef<FJsonObject> Attributes = MakeShared<FJsonObject>();
		Attributes->SetNumberField(TEXT("POSITION"), Glb.AddAccessor(PositionView, 5126, Positions.Num(), TEXT("VEC3"), &Min, &Max));
		Attributes->SetNumberField(TEXT("NORMAL"), Glb.AddAccessor(NormalView, 5126, Normals.Num(), TEXT("VEC3")));
		Attributes->SetNumberField(TEXT("TEXCOORD_0"), Glb.AddAccessor(UvView, 5126, Uvs.Num(), TEXT("VEC2")));
		TSharedRef<FJsonObject> Primitive = MakeShared<FJsonObject>();
		Primitive->SetObjectField(TEXT("attributes"), Attributes);
		Primitive->SetNumberField(TEXT("indices"), Glb.AddAccessor(IndexView, 5125, Indices.Num(), TEXT("SCALAR")));
		Primitive->SetNumberField(TEXT("mode"), 4);
		OutPrimitives.Add(MakeShared<FJsonValueObject>(Primitive));
		return true;
	}

	FString WriteJson(const TSharedRef<FJsonObject>& Object)
	{
		FString Text;
		const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
		FJsonSerializer::Serialize(Object, Writer);
		return Text;
	}
}

float MwhExport::DetailRatio(const TArray<FColor>& Pixels, int32 Size)
{
	if (Size < 64 || Pixels.Num() < Size * Size)
	{
		return -1.f;
	}
	double Near = 0.0, Far = 0.0;
	int32 Count = 0;
	const int32 Margin = Size / 8;
	const int32 Step = FMath::Max(1, Size / 128);
	for (int32 Y = Margin; Y < Size - Margin - 8; Y += Step)
	{
		for (int32 X = Margin; X < Size - Margin - 8; X += Step)
		{
			const int32 G = Pixels[Y * Size + X].G;
			Near += FMath::Abs(G - int32(Pixels[Y * Size + X + 1].G));
			Far += FMath::Abs(G - int32(Pixels[Y * Size + X + 8].G));
			++Count;
		}
	}
	return Count > 0 && Far > 0.0 ? float(Near / Far) : 0.f;
}

bool MwhExport::BuildGlb(const IDNAReader* Head, const IDNAReader* Body, const FGlbParts& Parts, const FString& Name, TArray<uint8>& OutBytes, FString& OutError)
{
	using namespace MwhExportImpl;
	OutBytes.Reset();
	FGlb Glb;
	TArray<TSharedPtr<FJsonValue>> Meshes;
	TArray<TSharedPtr<FJsonValue>> Nodes;
	TArray<TSharedPtr<FJsonValue>> SceneNodes;
	TArray<TSharedPtr<FJsonValue>> MergedPrimitives;
	auto AddNode = [&](const FString& NodeLabel, TArray<TSharedPtr<FJsonValue>>& Primitives)
	{
		if (Primitives.IsEmpty())
		{
			return;
		}
		TSharedRef<FJsonObject> Mesh = MakeShared<FJsonObject>();
		Mesh->SetStringField(TEXT("name"), NodeLabel);
		Mesh->SetArrayField(TEXT("primitives"), Primitives);
		Meshes.Add(MakeShared<FJsonValueObject>(Mesh));
		TSharedRef<FJsonObject> Node = MakeShared<FJsonObject>();
		Node->SetStringField(TEXT("name"), NodeLabel);
		Node->SetNumberField(TEXT("mesh"), Meshes.Num() - 1);
		Nodes.Add(MakeShared<FJsonValueObject>(Node));
		SceneNodes.Add(MakeShared<FJsonValueNumber>(Nodes.Num() - 1));
	};
	auto AddDna = [&](const IDNAReader* Dna, bool bMerged)
	{
		if (!Dna)
		{
			return;
		}
		for (const uint16 Mesh : Dna->GetMeshIndicesForLOD(0))
		{
			TArray<TSharedPtr<FJsonValue>> Primitives;
			// (a fixed body's one combined mesh: its body part only, the head being the head DNA's)
			const bool bCombined = Dna->GetMeshName(Mesh).Contains(TEXT("combined"));
			if (!AddPrimitive(Glb, *Dna, Mesh, Primitives, bCombined && !Parts.BodyToCombined.IsEmpty() ? &Parts.BodyToCombined : nullptr))
			{
				continue;
			}
			if (bMerged)
			{
				MergedPrimitives.Append(Primitives);
			}
			else
			{
				AddNode(bCombined && !Parts.BodyToCombined.IsEmpty() ? FString(TEXT("body")) : NodeName(Dna->GetMeshName(Mesh)), Primitives);
			}
		}
	};
	AddDna(Parts.bHead ? Head : nullptr, Parts.bMerged);
	AddDna(Parts.bBody ? Body : nullptr, Parts.bMerged);
	if (Parts.bMerged)
	{
		AddNode(Name.IsEmpty() ? FString(TEXT("FullBody")) : Name, MergedPrimitives);
	}
	if (Nodes.IsEmpty())
	{
		OutError = TEXT("There is no geometry to write (the head or the body DNA is missing).");
		return false;
	}

	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	TSharedRef<FJsonObject> Asset = MakeShared<FJsonObject>();
	Asset->SetStringField(TEXT("version"), TEXT("2.0"));
	Asset->SetStringField(TEXT("generator"), TEXT("MetaWebHuman"));
	Root->SetObjectField(TEXT("asset"), Asset);
	Root->SetNumberField(TEXT("scene"), 0);
	TSharedRef<FJsonObject> Scene = MakeShared<FJsonObject>();
	Scene->SetStringField(TEXT("name"), Name);
	Scene->SetArrayField(TEXT("nodes"), SceneNodes);
	Root->SetArrayField(TEXT("scenes"), { MakeShared<FJsonValueObject>(Scene) });
	Root->SetArrayField(TEXT("nodes"), Nodes);
	Root->SetArrayField(TEXT("meshes"), Meshes);
	Root->SetArrayField(TEXT("bufferViews"), Glb.BufferViews);
	Root->SetArrayField(TEXT("accessors"), Glb.Accessors);
	TSharedRef<FJsonObject> Buffer = MakeShared<FJsonObject>();
	while (Glb.Bin.Num() % 4 != 0)
	{
		Glb.Bin.Add(0);
	}
	Buffer->SetNumberField(TEXT("byteLength"), Glb.Bin.Num());
	Root->SetArrayField(TEXT("buffers"), { MakeShared<FJsonValueObject>(Buffer) });

	TArray<uint8> JsonChunk;
	MwhIO::AppendUtf8(JsonChunk, WriteJson(Root));
	while (JsonChunk.Num() % 4 != 0)
	{
		JsonChunk.Add(' ');
	}
	const uint32 Total = 12 + 8 + JsonChunk.Num() + 8 + Glb.Bin.Num();
	OutBytes.Reserve(Total);
	MwhIO::Put32(OutBytes, 0x46546C67);   // "glTF"
	MwhIO::Put32(OutBytes, 2);
	MwhIO::Put32(OutBytes, Total);
	MwhIO::Put32(OutBytes, JsonChunk.Num());
	MwhIO::Put32(OutBytes, 0x4E4F534A);   // "JSON"
	OutBytes.Append(JsonChunk);
	MwhIO::Put32(OutBytes, Glb.Bin.Num());
	MwhIO::Put32(OutBytes, 0x004E4942);   // "BIN\0"
	OutBytes.Append(Glb.Bin);
	return true;
}

void MwhExport::BuildAlbedo(const FMwhSkinTone& Tone, const TArray<FColor>& HighFrequency, int32 Size, TArray<FColor>& Out)
{
	TArray<uint8> Rgb;
	Rgb.SetNumUninitialized(int64(Size) * Size * 3);
	for (int64 Pixel = 0; Pixel < int64(Size) * Size; ++Pixel)
	{
		Rgb[Pixel * 3 + 0] = HighFrequency[Pixel].R;
		Rgb[Pixel * 3 + 1] = HighFrequency[Pixel].G;
		Rgb[Pixel * 3 + 2] = HighFrequency[Pixel].B;
	}
	MwhSkinSynthesis::EvaluateFull(Tone, Rgb, Size, Out);
}

void MwhExport::RebuildNormal(TArray<FColor>& InOutPixels)
{
	for (FColor& Pixel : InOutPixels)
	{
		const float X = float(Pixel.R) / 255.f * 2.f - 1.f;
		const float Y = float(Pixel.G) / 255.f * 2.f - 1.f;
		const float Z = FMath::Sqrt(FMath::Max(0.f, 1.f - X * X - Y * Y));
		Pixel.B = uint8(FMath::Clamp(FMath::RoundToInt((Z * 0.5f + 0.5f) * 255.f), 0, 255));
		Pixel.A = 255;
	}
}

bool MwhExport::EncodeOpaquePng(TArray<FColor>& InOutPixels, int32 Width, int32 Height, TArray<uint8>& OutBytes)
{
	IImageWrapperModule& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
	const TSharedPtr<IImageWrapper> Wrapper = Module.CreateImageWrapper(EImageFormat::PNG);
	if (!Wrapper.IsValid() || InOutPixels.Num() != Width * Height)
	{
		return false;
	}
	for (FColor& C : InOutPixels)
	{
		C.A = 255;
	}
	if (!Wrapper->SetRaw(InOutPixels.GetData(), int64(Width) * Height * sizeof(FColor), Width, Height, ERGBFormat::BGRA, 8))
	{
		return false;
	}
	const TArray64<uint8>& Compressed = Wrapper->GetCompressed(0);
	OutBytes.Reset();
	OutBytes.Append(Compressed.GetData(), int32(Compressed.Num()));
	return OutBytes.Num() > 0;
}

FString MwhExport::SafeFileName(const FString& Name)
{
	FString Out;
	for (const TCHAR Char : Name)
	{
		Out.AppendChar(FChar::IsAlnum(Char) || Char == TEXT('-') || Char == TEXT('_') ? Char : TEXT('_'));
	}
	Out.TrimStartAndEndInline();
	return Out.IsEmpty() || Out.Replace(TEXT("_"), TEXT("")).IsEmpty() ? FString(TEXT("MetaHuman")) : Out;
}
