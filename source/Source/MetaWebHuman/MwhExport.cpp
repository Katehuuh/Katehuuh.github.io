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
	/** The most joints a vertex of a GLB follows, the strongest first: what the Creator's own meshes keep (a fixed body's file has up to 26 on a few) */
	constexpr int32 MaxInfluences = 12;
	/** (centimeters to meters) */
	constexpr float ToMeters = 0.01f;

	TArray<TSharedPtr<FJsonValue>> JsonNumbers(TConstArrayView<double> Values)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		Out.Reserve(Values.Num());
		for (const double Value : Values)
		{
			Out.Add(MakeShared<FJsonValueNumber>(Value));
		}
		return Out;
	}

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
			if (Min)
			{
				A->SetArrayField(TEXT("min"), JsonNumbers(*Min));
			}
			if (Max)
			{
				A->SetArrayField(TEXT("max"), JsonNumbers(*Max));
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

	/** The joints of a GLB, each once (the head's DNA and the body's both have the neck's): a parent before its children, the places in glTF's axes
	 *  and meters */
	struct FSkeleton
	{
		TArray<FString> Names;
		TArray<int32> Parents;
		TArray<FTransform> Places;
		TMap<FString, int32> IndexOf;

		/** Adds the joints of a DNA that are not there yet; for each joint of the DNA, the one here (a joint that is there keeps its place: the head's
		 *  DNA is aligned with the body's) */
		TArray<int32> Add(const IDNAReader& Dna)
		{
			const int32 Num = Dna.GetJointCount();
			TArray<FTransform> Own;
			TArray<int32> Here;
			Own.Reserve(Num);
			Here.Reserve(Num);
			for (int32 Joint = 0; Joint < Num; ++Joint)
			{
				// The legacy reader's values (the vertices' too, see AddPrimitive) back to those in the DNA, whose system is glTF's: a translation is
				// (x, -y, z) there, a rotation (-y, -z, x), in degrees about x, then y, then z
				const FVector T = Dna.GetNeutralJointTranslation(uint16(Joint));
				const FVector R = Dna.GetNeutralJointRotation(uint16(Joint));
				const FQuat Rotation = FQuat(FVector::ZAxisVector, FMath::DegreesToRadians(-R.Y)) * FQuat(FVector::YAxisVector, FMath::DegreesToRadians(-R.X))
					* FQuat(FVector::XAxisVector, FMath::DegreesToRadians(R.Z));
				const FTransform Local(Rotation, FVector(T.X, -T.Y, T.Z) * double(ToMeters));
				const int32 Parent = Dna.GetJointParentIndex(uint16(Joint));
				const bool bRoot = Parent >= Joint;
				const FTransform Place = bRoot ? Local : Local * Own[Parent];
				Own.Add(Place);
				const FString Name = Dna.GetJointName(uint16(Joint));
				if (const int32* Known = IndexOf.Find(Name))
				{
					Here.Add(*Known);
					continue;
				}
				const int32 HereParent = bRoot ? INDEX_NONE : Here[Parent];
				Here.Add(Names.Num());
				IndexOf.Add(Name, Names.Num());
				Names.Add(Name);
				Parents.Add(HereParent);
				Places.Add(Place);
			}
			return Here;
		}
	};

	/** The skeleton as the first nodes of the file (node N is joint N) and as its one skin */
	TSharedRef<FJsonObject> AddSkeleton(FGlb& Glb, const FSkeleton& Skeleton, TArray<TSharedPtr<FJsonValue>>& OutNodes, TArray<TSharedPtr<FJsonValue>>& OutSceneNodes)
	{
		const int32 Num = Skeleton.Names.Num();
		TArray<TArray<TSharedPtr<FJsonValue>>> Children;
		Children.SetNum(Num);
		TArray<TSharedPtr<FJsonValue>> Joints;
		TArray<float> InverseBinds;
		InverseBinds.Reserve(Num * 16);
		for (int32 Joint = 0; Joint < Num; ++Joint)
		{
			Joints.Add(MakeShared<FJsonValueNumber>(Joint));
			TArray<TSharedPtr<FJsonValue>>& Above = Skeleton.Parents[Joint] == INDEX_NONE ? OutSceneNodes : Children[Skeleton.Parents[Joint]];
			Above.Add(MakeShared<FJsonValueNumber>(Joint));
			// (column by column, as glTF has its matrices)
			const FTransform Inverse = Skeleton.Places[Joint].Inverse();
			for (const FVector& Axis : { FVector::XAxisVector, FVector::YAxisVector, FVector::ZAxisVector })
			{
				const FVector Column = Inverse.TransformVectorNoScale(Axis);
				InverseBinds.Append({ float(Column.X), float(Column.Y), float(Column.Z), 0.f });
			}
			const FVector Origin = Inverse.GetTranslation();
			InverseBinds.Append({ float(Origin.X), float(Origin.Y), float(Origin.Z), 1.f });
		}
		for (int32 Joint = 0; Joint < Num; ++Joint)
		{
			const int32 Parent = Skeleton.Parents[Joint];
			const FTransform Local = Parent == INDEX_NONE ? Skeleton.Places[Joint] : Skeleton.Places[Joint].GetRelativeTransform(Skeleton.Places[Parent]);
			const FVector T = Local.GetTranslation();
			const FQuat Q = Local.GetRotation().GetNormalized();
			TSharedRef<FJsonObject> Node = MakeShared<FJsonObject>();
			Node->SetStringField(TEXT("name"), Skeleton.Names[Joint]);
			Node->SetArrayField(TEXT("translation"), JsonNumbers({ T.X, T.Y, T.Z }));
			Node->SetArrayField(TEXT("rotation"), JsonNumbers({ Q.X, Q.Y, Q.Z, Q.W }));
			if (!Children[Joint].IsEmpty())
			{
				Node->SetArrayField(TEXT("children"), Children[Joint]);
			}
			OutNodes.Add(MakeShared<FJsonValueObject>(Node));
		}
		TSharedRef<FJsonObject> Skin = MakeShared<FJsonObject>();
		Skin->SetStringField(TEXT("name"), TEXT("skeleton"));
		Skin->SetArrayField(TEXT("joints"), Joints);
		const int32 View = Glb.AddView(InverseBinds.GetData(), InverseBinds.Num() * sizeof(float), 0);
		Skin->SetNumberField(TEXT("inverseBindMatrices"), Glb.AddAccessor(View, 5126, Num, TEXT("MAT4")));
		return Skin;
	}

	/** The skin weights of a primitive's vertices (PositionOf: each one's DNA position; JointOf: each DNA joint's in the file), four to a set, the
	 *  strongest first. Sets: how many sets to write (0: as many as this mesh needs) */
	void AddWeights(FGlb& Glb, const IDNAReader& Dna, uint16 Mesh, const TArray<int32>& PositionOf, const TArray<int32>& JointOf, int32 Sets, FJsonObject& Attributes)
	{
		const int32 NumWeights = int32(Dna.GetSkinWeightsCount(Mesh));
		if (Sets == 0)
		{
			int32 Most = 1;
			for (const int32 Position : PositionOf)
			{
				Most = FMath::Max(Most, Position < NumWeights ? Dna.GetSkinWeightsValues(Mesh, uint32(Position)).Num() : 0);
			}
			Sets = (FMath::Min(Most, MaxInfluences) + 3) / 4;
		}
		TArray<TArray<uint16>> Joints;
		TArray<TArray<float>> Weights;
		Joints.SetNum(Sets);
		Weights.SetNum(Sets);
		for (int32 Set = 0; Set < Sets; ++Set)
		{
			Joints[Set].SetNumZeroed(PositionOf.Num() * 4);
			Weights[Set].SetNumZeroed(PositionOf.Num() * 4);
		}
		TArray<TPair<int32, float>> Influences;
		for (int32 Vertex = 0; Vertex < PositionOf.Num(); ++Vertex)
		{
			Influences.Reset();
			if (PositionOf[Vertex] < NumWeights)
			{
				const TArrayView<const float> W = Dna.GetSkinWeightsValues(Mesh, uint32(PositionOf[Vertex]));
				const TArrayView<const uint16> J = Dna.GetSkinWeightsJointIndices(Mesh, uint32(PositionOf[Vertex]));
				for (int32 Index = 0; Index < FMath::Min(W.Num(), J.Num()); ++Index)
				{
					if (W[Index] > 0.f && JointOf.IsValidIndex(J[Index]))
					{
						Influences.Emplace(JointOf[J[Index]], W[Index]);
					}
				}
			}
			Influences.Sort([](const TPair<int32, float>& A, const TPair<int32, float>& B) { return A.Value > B.Value || (A.Value == B.Value && A.Key < B.Key); });
			Influences.SetNum(FMath::Min(Influences.Num(), Sets * 4));
			float Sum = 0.f;
			for (const TPair<int32, float>& Influence : Influences)
			{
				Sum += Influence.Value;
			}
			if (Influences.IsEmpty())
			{
				// (a vertex without weights goes with the first joint, the root)
				Influences.Emplace(0, 1.f);
				Sum = 1.f;
			}
			for (int32 Index = 0; Index < Influences.Num(); ++Index)
			{
				Joints[Index / 4][Vertex * 4 + Index % 4] = uint16(Influences[Index].Key);
				Weights[Index / 4][Vertex * 4 + Index % 4] = Influences[Index].Value / Sum;
			}
		}
		for (int32 Set = 0; Set < Sets; ++Set)
		{
			const int32 JointView = Glb.AddView(Joints[Set].GetData(), Joints[Set].Num() * sizeof(uint16), 34962);
			const int32 WeightView = Glb.AddView(Weights[Set].GetData(), Weights[Set].Num() * sizeof(float), 34962);
			Attributes.SetNumberField(FString::Printf(TEXT("JOINTS_%d"), Set), Glb.AddAccessor(JointView, 5123, PositionOf.Num(), TEXT("VEC4")));
			Attributes.SetNumberField(FString::Printf(TEXT("WEIGHTS_%d"), Set), Glb.AddAccessor(WeightView, 5126, PositionOf.Num(), TEXT("VEC4")));
		}
	}

	/** One DNA mesh as a glTF primitive: a vertex per vertex layout (position, texture coordinate and normal together), the faces
	 *  triangulated as fans, the skin weights (AddWeights) */
	bool AddPrimitive(FGlb& Glb, const IDNAReader& Dna, uint16 Mesh, const TArray<int32>& JointOf, int32 WeightSets, TArray<TSharedPtr<FJsonValue>>& OutPrimitives,
		const TArray<int32>* OnlyPositions = nullptr)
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
			const FVector3f Position = Convert(P) * ToMeters;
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
		AddWeights(Glb, Dna, Mesh, PositionOf, JointOf, WeightSets, *Attributes);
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
	// (the body's joints first: the root, and the neck's as the body has them; then the head's own)
	const IDNAReader* const WantedBody = Parts.bBody ? Body : nullptr;
	const IDNAReader* const WantedHead = Parts.bHead ? Head : nullptr;
	FSkeleton Skeleton;
	const TArray<int32> BodyJoints = WantedBody ? Skeleton.Add(*WantedBody) : TArray<int32>();
	const TArray<int32> HeadJoints = WantedHead ? Skeleton.Add(*WantedHead) : TArray<int32>();
	const TSharedRef<FJsonObject> Skin = AddSkeleton(Glb, Skeleton, Nodes, SceneNodes);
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
		Node->SetNumberField(TEXT("skin"), 0);
		Nodes.Add(MakeShared<FJsonValueObject>(Node));
		SceneNodes.Add(MakeShared<FJsonValueNumber>(Nodes.Num() - 1));
	};
	auto AddDna = [&](const IDNAReader* Dna, const TArray<int32>& JointOf, bool bMerged)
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
			// (the parts of one mesh have the same attributes: as many sets of weights each)
			if (!AddPrimitive(Glb, *Dna, Mesh, JointOf, bMerged ? MaxInfluences / 4 : 0, Primitives, bCombined && !Parts.BodyToCombined.IsEmpty() ? &Parts.BodyToCombined : nullptr))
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
	AddDna(WantedHead, HeadJoints, Parts.bMerged);
	AddDna(WantedBody, BodyJoints, Parts.bMerged);
	if (Parts.bMerged)
	{
		AddNode(Name.IsEmpty() ? FString(TEXT("FullBody")) : Name, MergedPrimitives);
	}
	if (Meshes.IsEmpty())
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
	Root->SetArrayField(TEXT("skins"), { MakeShared<FJsonValueObject>(Skin) });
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
	for (FColor& C : InOutPixels)
	{
		C.A = 255;
	}
	return EncodePng(InOutPixels, Width, Height, OutBytes);
}

bool MwhExport::EncodePng(const TArray<FColor>& Pixels, int32 Width, int32 Height, TArray<uint8>& OutBytes)
{
	IImageWrapperModule& Module = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
	const TSharedPtr<IImageWrapper> Wrapper = Module.CreateImageWrapper(EImageFormat::PNG);
	if (!Wrapper.IsValid() || Pixels.Num() != Width * Height)
	{
		return false;
	}
	if (!Wrapper->SetRaw(Pixels.GetData(), int64(Width) * Height * sizeof(FColor), Width, Height, ERGBFormat::BGRA, 8))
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
