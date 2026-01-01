#include "MwhSecFleshAssetBuilder.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Dom/JsonObject.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "MwhSecFleshAsset.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

namespace
{
	/** The most handles a vertex takes its displacement from, per region (the reach below gives about ten) */
	constexpr int32 HandlesPerVertex = 12;
	/** Handles nearer than this many spacings are neighbours (the membrane) */
	constexpr float NeighbourReach = 1.7f;
	/** How far a handle's weight reaches over the skin, in spacings (it ends there smoothly) */
	constexpr float WeightReach = 1.8f;
	/** A vertex has at least this many handles in reach (the reach grows where they are sparse) */
	constexpr int32 MinHandlesPerVertex = 3;
	/** A region's handles sit where its envelope is above this */
	constexpr float HandleEnvelope = 0.35f;
	/** The most vertices a collider is fitted to */
	constexpr int32 ColliderSamples = 96;

	float SmoothStep01(float X, float From, float To)
	{
		const float T = FMath::Clamp((X - From) / FMath::Max(To - From, 1.e-6f), 0.f, 1.f);
		return T * T * (3.f - 2.f * T);
	}

	/** The mesh's LOD 0 with the render vertices that are one point (split by a UV seam) welded */
	struct FWeldedMesh
	{
		int32 NumRender = 0;
		TArray<FVector3f> RenderPosition;
		TArray<uint32> Indices;
		/** Render vertex -> welded vertex; welded vertex -> its render vertices (the first is its representative) */
		TArray<int32> WeldOf;
		TArray<TArray<int32, TInlineAllocator<2>>> Copies;
		TArray<FVector3f> Position;
		TArray<FVector3f> Normal;
		TArray<float> Area;
		TArray<TArray<int32, TInlineAllocator<8>>> Neighbours;
		/** Per welded vertex: its skin weights as (bone, weight), the weights summing to 1 */
		TArray<TArray<TPair<int32, float>, TInlineAllocator<12>>> Weights;
		TArray<FName> BoneNames;
		TArray<int32> BoneParent;
		/** The bones' places in the reference pose (component space) */
		TArray<FVector3f> BonePosition;

		int32 Num() const { return Position.Num(); }
		int32 Representative(int32 Welded) const { return Copies[Welded][0]; }

		bool Init(USkeletalMesh* Mesh, FString& OutError)
		{
			const FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
			if (!RenderData || RenderData->LODRenderData.IsEmpty())
			{
				OutError = TEXT("the mesh has no render data");
				return false;
			}
			const FSkeletalMeshLODRenderData& Lod = RenderData->LODRenderData[0];
			const FPositionVertexBuffer& Positions = Lod.StaticVertexBuffers.PositionVertexBuffer;
			const FStaticMeshVertexBuffer& Tangents = Lod.StaticVertexBuffers.StaticMeshVertexBuffer;
			NumRender = int32(Positions.GetNumVertices());
			if (NumRender == 0 || !Positions.GetVertexData() || !Tangents.GetTangentData())
			{
				OutError = TEXT("the mesh's LOD 0 vertex buffers are not readable");
				return false;
			}
			Lod.MultiSizeIndexContainer.GetIndexBuffer(Indices);
			const FReferenceSkeleton& RefSkeleton = Mesh->GetRefSkeleton();
			TArray<FTransform> BoneTransforms;
			for (int32 Bone = 0; Bone < RefSkeleton.GetRawBoneNum(); ++Bone)
			{
				BoneNames.Add(RefSkeleton.GetBoneName(Bone));
				const int32 Parent = RefSkeleton.GetRawParentIndex(Bone);
				BoneParent.Add(Parent);
				BoneTransforms.Add(BoneTransforms.IsValidIndex(Parent) ? RefSkeleton.GetRawRefBonePose()[Bone] * BoneTransforms[Parent] : RefSkeleton.GetRawRefBonePose()[Bone]);
				BonePosition.Add(FVector3f(BoneTransforms.Last().GetLocation()));
			}

			// weld by position (render vertices split by UV seams are the same point to the last bit)
			RenderPosition.SetNumUninitialized(NumRender);
			WeldOf.SetNumUninitialized(NumRender);
			TMap<FVector3f, int32> ByPosition;
			ByPosition.Reserve(NumRender);
			for (int32 Vertex = 0; Vertex < NumRender; ++Vertex)
			{
				RenderPosition[Vertex] = Positions.VertexPosition(Vertex);
				int32& Welded = ByPosition.FindOrAdd(RenderPosition[Vertex], INDEX_NONE);
				if (Welded == INDEX_NONE)
				{
					Welded = Position.Add(RenderPosition[Vertex]);
					Copies.AddDefaulted();
					Normal.Add(FVector3f::ZeroVector);
				}
				WeldOf[Vertex] = Welded;
				Copies[Welded].Add(Vertex);
				Normal[Welded] += FVector3f(Tangents.VertexTangentZ(Vertex));
			}
			for (FVector3f& N : Normal)
			{
				N = N.GetSafeNormal();
			}

			// skin weights of each point (its representative's), by bone
			Weights.SetNum(Num());
			for (int32 Welded = 0; Welded < Num(); ++Welded)
			{
				const int32 Vertex = Representative(Welded);
				int32 SectionIndex = 0, Local = 0;
				Lod.GetSectionFromVertexIndex(Vertex, SectionIndex, Local);
				const TArray<FBoneIndexType>& BoneMap = Lod.RenderSections[SectionIndex].BoneMap;
				const FSkinWeightInfo Info = Lod.SkinWeightVertexBuffer.GetVertexSkinWeights(uint32(Vertex));
				float Sum = 0.f;
				for (int32 Influence = 0; Influence < MAX_TOTAL_INFLUENCES; ++Influence)
				{
					if (Info.InfluenceWeights[Influence] > 0 && BoneMap.IsValidIndex(Info.InfluenceBones[Influence]))
					{
						Weights[Welded].Add({ int32(BoneMap[Info.InfluenceBones[Influence]]), float(Info.InfluenceWeights[Influence]) });
						Sum += float(Info.InfluenceWeights[Influence]);
					}
				}
				for (TPair<int32, float>& Item : Weights[Welded])
				{
					Item.Value /= Sum;
				}
			}

			// neighbours and areas on the welded surface
			Neighbours.SetNum(Num());
			Area.Init(0.f, Num());
			for (int32 Triangle = 0; Triangle + 2 < Indices.Num(); Triangle += 3)
			{
				const int32 Corner[3] = { WeldOf[Indices[Triangle]], WeldOf[Indices[Triangle + 1]], WeldOf[Indices[Triangle + 2]] };
				if (Corner[0] == Corner[1] || Corner[1] == Corner[2] || Corner[0] == Corner[2])
				{
					continue;
				}
				const float TriangleArea = 0.5f * FVector3f::CrossProduct(Position[Corner[1]] - Position[Corner[0]], Position[Corner[2]] - Position[Corner[0]]).Size();
				for (int32 At = 0; At < 3; ++At)
				{
					Area[Corner[At]] += TriangleArea / 3.f;
					Neighbours[Corner[At]].AddUnique(Corner[(At + 1) % 3]);
					Neighbours[Corner[At]].AddUnique(Corner[(At + 2) % 3]);
				}
			}
			return true;
		}

		/**
		 * Per bone: whether its name matches one of the patterns (wildcards * and ?). A pattern that begins with '>' also
		 * takes every bone below a bone it matches (">upperarm_l": the whole arm with its twist and helper joints).
		 */
		TBitArray<> MatchBones(const TArray<FString>& Patterns) const
		{
			TBitArray<> Out(false, BoneNames.Num());
			TBitArray<> Below(false, BoneNames.Num());
			for (int32 Bone = 0; Bone < BoneNames.Num(); ++Bone)
			{
				// (parents come before their children: a parent taken with what is below it is already marked)
				if (BoneParent.IsValidIndex(Bone) && Below.IsValidIndex(BoneParent[Bone]) && Below[BoneParent[Bone]])
				{
					Out[Bone] = true;
					Below[Bone] = true;
					continue;
				}
				const FString Name = BoneNames[Bone].ToString();
				for (const FString& Pattern : Patterns)
				{
					const bool bBelow = Pattern.StartsWith(TEXT(">"));
					if (Name.MatchesWildcard(bBelow ? Pattern.Mid(1) : Pattern, ESearchCase::IgnoreCase))
					{
						Out[Bone] = true;
						Below[Bone] = Below[Bone] || bBelow;
					}
				}
			}
			return Out;
		}

		float WeightOn(int32 Welded, const TBitArray<>& Bones) const
		{
			float Sum = 0.f;
			for (const TPair<int32, float>& Item : Weights[Welded])
			{
				Sum += Bones.IsValidIndex(Item.Key) && Bones[Item.Key] ? Item.Value : 0.f;
			}
			return Sum;
		}
	};

	TArray<FString> StringArray(const TSharedPtr<FJsonObject>& Object, const TCHAR* Field)
	{
		TArray<FString> Out;
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (Object->TryGetArrayField(Field, Values))
		{
			for (const TSharedPtr<FJsonValue>& Value : *Values)
			{
				Out.Add(Value->AsString());
			}
		}
		return Out;
	}

	float NumberOr(const TSharedPtr<FJsonObject>& Object, const TCHAR* Field, float Default)
	{
		double Value = 0.0;
		return Object->TryGetNumberField(Field, Value) ? float(Value) : Default;
	}

	/** Farthest point sampling of Candidates down to a spacing, starting from First */
	TArray<int32> SampleBySpacing(const FWeldedMesh& Mesh, const TArray<int32>& Candidates, int32 First, float Spacing)
	{
		TArray<int32> Chosen;
		TArray<float> Distance;
		Distance.Init(BIG_NUMBER, Candidates.Num());
		int32 Next = First;
		while (Next != INDEX_NONE)
		{
			Chosen.Add(Candidates[Next]);
			const FVector3f At = Mesh.Position[Candidates[Next]];
			int32 Farthest = INDEX_NONE;
			float Reach = Spacing;
			for (int32 Index = 0; Index < Candidates.Num(); ++Index)
			{
				Distance[Index] = FMath::Min(Distance[Index], (Mesh.Position[Candidates[Index]] - At).Size());
				if (Distance[Index] > Reach)
				{
					Reach = Distance[Index];
					Farthest = Index;
				}
			}
			Next = Farthest;
		}
		return Chosen;
	}

	/**
	 * The film weights of one handle: the harmonic interpolation of the rim on the mesh graph, read at the handle.
	 * With L the graph Laplacian, i the region's inside and b its rim: the film is x_i = -L_ii^-1 L_ib x_b, so the handle's
	 * row is -(L_ii^-1 e_h)^T L_ib: one solve of the symmetric positive definite L_ii (conjugate gradients).
	 */
	void SolveFilmRow(const TArray<TArray<int32, TInlineAllocator<8>>>& InsideNeighbours, const TArray<TArray<int32, TInlineAllocator<4>>>& RimNeighbours,
		const TArray<float>& Degree, int32 Handle, int32 NumRim, TArray<float>& OutRow)
	{
		const int32 N = Degree.Num();
		TArray<double> X, R, Z, P, Ap;
		X.Init(0.0, N);
		R.Init(0.0, N);
		R[Handle] = 1.0;
		Z.SetNumUninitialized(N);
		P.SetNumUninitialized(N);
		Ap.SetNumUninitialized(N);
		double Rz = 0.0;
		for (int32 I = 0; I < N; ++I)
		{
			Z[I] = R[I] / Degree[I];
			P[I] = Z[I];
			Rz += R[I] * Z[I];
		}
		const double Stop = 1.e-18;
		for (int32 Iteration = 0; Iteration < 8 * N && Rz > Stop; ++Iteration)
		{
			double PAp = 0.0;
			for (int32 I = 0; I < N; ++I)
			{
				double Sum = double(Degree[I]) * P[I];
				for (const int32 J : InsideNeighbours[I])
				{
					Sum -= P[J];
				}
				Ap[I] = Sum;
				PAp += P[I] * Sum;
			}
			if (PAp <= 0.0)
			{
				break;
			}
			const double Alpha = Rz / PAp;
			double NewRz = 0.0;
			for (int32 I = 0; I < N; ++I)
			{
				X[I] += Alpha * P[I];
				R[I] -= Alpha * Ap[I];
				Z[I] = R[I] / Degree[I];
				NewRz += R[I] * Z[I];
			}
			const double Beta = NewRz / Rz;
			Rz = NewRz;
			for (int32 I = 0; I < N; ++I)
			{
				P[I] = Z[I] + Beta * P[I];
			}
		}
		OutRow.Init(0.f, NumRim);
		double Sum = 0.0;
		for (int32 I = 0; I < N; ++I)
		{
			for (const int32 Rim : RimNeighbours[I])
			{
				OutRow[Rim] += float(X[I]);
				Sum += X[I];
			}
		}
		// (the rows of a harmonic interpolation sum to one; what the solve left of it is taken out)
		if (Sum > 1.e-9)
		{
			for (float& Value : OutRow)
			{
				Value = float(double(Value) / Sum);
			}
		}
	}
}

FString FMwhSecFleshAssetBuilder::DefaultDescriptionFile()
{
	const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("MwhSecondary"));
	return Plugin ? FPaths::ConvertRelativePathToFull(Plugin->GetBaseDir() / TEXT("Config/MetaHumanBody.json")) : FString();
}

bool FMwhSecFleshAssetBuilder::Build(USkeletalMesh* SkeletalMesh, const FString& DescriptionFile, UMwhSecFleshAsset* Asset, TArray<FString>& Report, FString& OutError)
{
	FString Text;
	TSharedPtr<FJsonObject> Description;
	if (!FFileHelper::LoadFileToString(Text, *DescriptionFile) || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Description) || !Description)
	{
		OutError = TEXT("cannot read the region description ") + DescriptionFile;
		return false;
	}
	FWeldedMesh Mesh;
	if (!Asset || !Mesh.Init(SkeletalMesh, OutError))
	{
		return false;
	}
	Asset->SourceMesh = FSoftObjectPath(SkeletalMesh);
	Asset->NumMeshVertices = Mesh.NumRender;
	Asset->Regions.Reset();
	Asset->Colliders.Reset();
	Asset->HandleVertices.Reset();
	Asset->HandleAreas.Reset();
	Asset->ReferenceSizes.Reset();
	Asset->Edges.Reset();
	Report.Add(FString::Printf(TEXT("mesh %s: %d render vertices, %d points, %d triangles"), *SkeletalMesh->GetName(), Mesh.NumRender, Mesh.Num(), Mesh.Indices.Num() / 3));

	// per welded vertex: the handles that move it and by how much (all regions)
	TArray<TArray<TPair<int32, float>, TInlineAllocator<HandlesPerVertex>>> Moved;
	Moved.SetNum(Mesh.Num());

	// The mesh's own border (an edge only one triangle has: where another mesh meets this one, a head on a body) never moves:
	// the tissue fades out towards it over border_falloff centimetres, or the two meshes would part along it
	TArray<float> BorderDistance;
	BorderDistance.Init(MAX_flt, Mesh.Num());
	const float BorderFalloff = NumberOr(Description, TEXT("border_falloff"), 6.f);
	{
		TMap<TPair<int32, int32>, int32> EdgeUse;
		for (int32 Triangle = 0; Triangle + 2 < Mesh.Indices.Num(); Triangle += 3)
		{
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				const int32 A = Mesh.WeldOf[Mesh.Indices[Triangle + Corner]], B = Mesh.WeldOf[Mesh.Indices[Triangle + (Corner + 1) % 3]];
				if (A != B)
				{
					++EdgeUse.FindOrAdd(TPair<int32, int32>(FMath::Min(A, B), FMath::Max(A, B)));
				}
			}
		}
		TSet<int32> Border;
		for (const TPair<TPair<int32, int32>, int32>& Edge : EdgeUse)
		{
			if (Edge.Value == 1)
			{
				Border.Add(Edge.Key.Key);
				Border.Add(Edge.Key.Value);
			}
		}
		for (int32 Vertex = 0; Vertex < Mesh.Num() && BorderFalloff > 0.f; ++Vertex)
		{
			for (const int32 Edge : Border)
			{
				BorderDistance[Vertex] = FMath::Min(BorderDistance[Vertex], FVector3f::Dist(Mesh.Position[Vertex], Mesh.Position[Edge]));
			}
		}
		Report.Add(FString::Printf(TEXT("border: %d points (the tissue fades out over %.1f cm towards it)"), Border.Num(), BorderFalloff));
	}

	const TArray<TSharedPtr<FJsonValue>>* RegionValues = nullptr;
	Description->TryGetArrayField(TEXT("regions"), RegionValues);
	for (int32 RegionIndex = 0; RegionValues && RegionIndex < RegionValues->Num(); ++RegionIndex)
	{
		const TSharedPtr<FJsonObject> Spec = (*RegionValues)[RegionIndex]->AsObject();
		if (!Spec)
		{
			continue;
		}
		const FString Name = Spec->GetStringField(TEXT("name"));
		const TBitArray<> Bones = Mesh.MatchBones(StringArray(Spec, TEXT("bones")));
		const float MinWeight = NumberOr(Spec, TEXT("min_weight"), 0.05f), FullWeight = NumberOr(Spec, TEXT("full_weight"), 0.3f);
		const float Spacing = FMath::Max(NumberOr(Spec, TEXT("spacing"), 3.5f), 0.5f);
		FVector3f Facing = FVector3f::ZeroVector;
		const TArray<TSharedPtr<FJsonValue>>* FacingValues = nullptr;
		if (Spec->TryGetArrayField(TEXT("facing"), FacingValues) && FacingValues->Num() == 3)
		{
			Facing = FVector3f(float((*FacingValues)[0]->AsNumber()), float((*FacingValues)[1]->AsNumber()), float((*FacingValues)[2]->AsNumber())).GetSafeNormal();
		}
		const float FacingFrom = NumberOr(Spec, TEXT("facing_from"), -0.35f), FacingTo = NumberOr(Spec, TEXT("facing_to"), 0.25f);

		// the region on the welded surface: weight, inside, envelope
		TArray<float> Weight;
		Weight.SetNumUninitialized(Mesh.Num());
		TArray<int32> LocalOf;
		LocalOf.Init(INDEX_NONE, Mesh.Num());
		TArray<int32> Inside;
		for (int32 Vertex = 0; Vertex < Mesh.Num(); ++Vertex)
		{
			float Value = Mesh.WeightOn(Vertex, Bones);
			if (!Facing.IsZero())
			{
				Value *= SmoothStep01(FVector3f::DotProduct(Mesh.Normal[Vertex], Facing), FacingFrom, FacingTo);
			}
			Weight[Vertex] = Value;
			if (Value > MinWeight)
			{
				LocalOf[Vertex] = Inside.Add(Vertex);
			}
		}
		if (Inside.Num() < 8)
		{
			Report.Add(FString::Printf(TEXT("region %s: no vertices (bones not on this mesh?), left out"), *Name));
			continue;
		}
		auto Envelope = [&](int32 Vertex)
		{
			const float Border = BorderFalloff > 0.f ? SmoothStep01(BorderDistance[Vertex], 0.f, BorderFalloff) : 1.f;
			return SmoothStep01(Weight[Vertex], MinWeight, FullWeight) * Border;
		};

		// the rim: the vertices just outside
		TArray<int32> Rim;
		TMap<int32, int32> RimLocal;
		TArray<TArray<int32, TInlineAllocator<8>>> InsideNeighbours;
		TArray<TArray<int32, TInlineAllocator<4>>> RimNeighbours;
		TArray<float> Degree;
		InsideNeighbours.SetNum(Inside.Num());
		RimNeighbours.SetNum(Inside.Num());
		Degree.SetNumUninitialized(Inside.Num());
		for (int32 Local = 0; Local < Inside.Num(); ++Local)
		{
			const TArray<int32, TInlineAllocator<8>>& Around = Mesh.Neighbours[Inside[Local]];
			Degree[Local] = float(FMath::Max(Around.Num(), 1));
			for (const int32 Other : Around)
			{
				if (LocalOf[Other] != INDEX_NONE)
				{
					InsideNeighbours[Local].Add(LocalOf[Other]);
				}
				else
				{
					int32* Found = RimLocal.Find(Other);
					RimNeighbours[Local].Add(Found ? *Found : RimLocal.Add(Other, Rim.Add(Other)));
				}
			}
		}
		if (Rim.Num() < 3)
		{
			Report.Add(FString::Printf(TEXT("region %s: it has no rim (it covers a closed surface), left out"), *Name));
			continue;
		}

		// the handles
		TArray<int32> Core;
		int32 First = 0;
		float Best = -1.f;
		for (const int32 Vertex : Inside)
		{
			if (Envelope(Vertex) > HandleEnvelope)
			{
				if (Weight[Vertex] > Best)
				{
					Best = Weight[Vertex];
					First = Core.Num();
				}
				Core.Add(Vertex);
			}
		}
		if (Core.IsEmpty())
		{
			Report.Add(FString::Printf(TEXT("region %s: its weights never reach the handle threshold, left out"), *Name));
			continue;
		}
		const TArray<int32> Handles = SampleBySpacing(Mesh, Core, First, Spacing);

		FMwhSecFleshRegion& Region = Asset->Regions.AddDefaulted_GetRef();
		Region.Name = FName(*Name);
		Region.ShearModulus = NumberOr(Spec, TEXT("shear_modulus"), 2500.f);
		Region.DampingRatio = NumberOr(Spec, TEXT("damping"), 0.4f);
		Region.StrainLimit = NumberOr(Spec, TEXT("strain_limit"), 0.6f);
		Region.SkinLimit = NumberOr(Spec, TEXT("skin_limit"), 0.33f);
		Region.Knee = NumberOr(Spec, TEXT("knee"), 0.45f);
		Region.KneeGain = NumberOr(Spec, TEXT("knee_gain"), 12.f);
		Region.VolumeStiffness = NumberOr(Spec, TEXT("volume"), 3.f);
		Region.BaseDepth = NumberOr(Spec, TEXT("base_depth"), 1.f);
		Region.LeanBulge = NumberOr(Spec, TEXT("lean_bulge"), 0.3f);
		Region.DepthGain = NumberOr(Spec, TEXT("depth_gain"), 1.f);
		for (const FString& Ignored : StringArray(Spec, TEXT("ignore_colliders")))
		{
			Region.IgnoredColliders.Add(FName(*Ignored));
		}
		Region.FirstHandle = Asset->HandleVertices.Num();
		Region.NumHandles = Handles.Num();
		for (const int32 Vertex : Rim)
		{
			Region.RimVertices.Add(Mesh.Representative(Vertex));
		}

		// the film weights, and the region's numbers on this (the reference) body
		Region.FilmWeights.SetNumUninitialized(Handles.Num() * Rim.Num());
		TArray<float> Row;
		float LargestProtrusion = 0.f;
		for (int32 Handle = 0; Handle < Handles.Num(); ++Handle)
		{
			SolveFilmRow(InsideNeighbours, RimNeighbours, Degree, LocalOf[Handles[Handle]], Rim.Num(), Row);
			FMemory::Memcpy(&Region.FilmWeights[Handle * Rim.Num()], Row.GetData(), Rim.Num() * sizeof(float));
			FVector3f Film = FVector3f::ZeroVector;
			for (int32 R = 0; R < Rim.Num(); ++R)
			{
				Film += Mesh.Position[Rim[R]] * Row[R];
			}
			LargestProtrusion = FMath::Max(LargestProtrusion, FVector3f::DotProduct(Mesh.Position[Handles[Handle]] - Film, Mesh.Normal[Handles[Handle]]));
		}
		FVector3f Centre = FVector3f::ZeroVector;
		for (const int32 Vertex : Rim)
		{
			Centre += Mesh.Position[Vertex];
		}
		Centre /= float(Rim.Num());
		float Radius2 = 0.f;
		for (const int32 Vertex : Rim)
		{
			Radius2 += (Mesh.Position[Vertex] - Centre).SizeSquared();
		}
		const float Size = FMath::Sqrt(Radius2 / float(Rim.Num()));
		Asset->ReferenceSizes.Add(Size);

		// each inside vertex takes its displacement from its nearest handles; each handle stands for the skin nearest to it
		TArray<float> HandleArea;
		HandleArea.Init(0.f, Handles.Num());
		for (const int32 Vertex : Inside)
		{
			TArray<TPair<float, int32>, TInlineAllocator<128>> ByDistance;
			for (int32 Handle = 0; Handle < Handles.Num(); ++Handle)
			{
				ByDistance.Add({ (Mesh.Position[Handles[Handle]] - Mesh.Position[Vertex]).Size(), Handle });
			}
			ByDistance.Sort([](const TPair<float, int32>& A, const TPair<float, int32>& B) { return A.Key < B.Key || (A.Key == B.Key && A.Value < B.Value); });
			const float Share = Envelope(Vertex);
			HandleArea[ByDistance[0].Value] += Mesh.Area[Vertex] * Share;
			if (Share <= 0.f)
			{
				continue;
			}
			// Wendland's C2 kernel over the distance, normalised: the displacement field is smooth everywhere (no nearest-handle
			// switch), and a handle's own displacement is spread over its neighbourhood
			const int32 Count = FMath::Min(HandlesPerVertex, ByDistance.Num());
			const float Reach = FMath::Max(WeightReach * Spacing, 1.25f * ByDistance[FMath::Min(MinHandlesPerVertex, Count) - 1].Key);
			float Sum = 0.f;
			float Raw[HandlesPerVertex];
			for (int32 Index = 0; Index < Count; ++Index)
			{
				const float R = FMath::Min(ByDistance[Index].Key / Reach, 1.f);
				Raw[Index] = FMath::Square(FMath::Square(1.f - R)) * (4.f * R + 1.f);
				Sum += Raw[Index];
			}
			for (int32 Index = 0; Index < Count; ++Index)
			{
				if (Raw[Index] > 1.e-5f * Sum)
				{
					Moved[Vertex].Add({ Region.FirstHandle + ByDistance[Index].Value, Share * Raw[Index] / Sum });
				}
			}
		}
		int32 NumEdges = 0;
		for (int32 A = 0; A < Handles.Num(); ++A)
		{
			Asset->HandleVertices.Add(Mesh.Representative(Handles[A]));
			Asset->HandleAreas.Add(FMath::Max(HandleArea[A], 0.01f));
			for (int32 B = A + 1; B < Handles.Num(); ++B)
			{
				if ((Mesh.Position[Handles[A]] - Mesh.Position[Handles[B]]).Size() < NeighbourReach * Spacing)
				{
					Asset->Edges.Add(FIntPoint(Region.FirstHandle + A, Region.FirstHandle + B));
					++NumEdges;
				}
			}
		}
		Report.Add(FString::Printf(TEXT("region %s: %d points, %d handles, rim %d, %d edges; on this body: size %.1f cm, largest protrusion %.1f cm, bulge %.3f"),
			*Name, Inside.Num(), Handles.Num(), Rim.Num(), NumEdges, Size, LargestProtrusion, Size > 0.f ? LargestProtrusion / Size : 0.f));
	}
	if (Asset->HandleVertices.IsEmpty())
	{
		OutError = TEXT("the description gave no region on this mesh");
		return false;
	}

	// the moved render vertices, in render order, each copy of a point with the point's influences in the same order
	Asset->Vertices.Reset();
	Asset->InfluenceOffsets.Reset();
	Asset->InfluenceHandles.Reset();
	Asset->InfluenceWeights.Reset();
	Asset->VertexWeld.Reset();
	Asset->Triangles.Reset();
	TArray<int32> MovedIndexOf;
	MovedIndexOf.Init(INDEX_NONE, Mesh.NumRender);
	for (int32 Vertex = 0; Vertex < Mesh.NumRender; ++Vertex)
	{
		const TArray<TPair<int32, float>, TInlineAllocator<HandlesPerVertex>>& Influences = Moved[Mesh.WeldOf[Vertex]];
		if (Influences.IsEmpty())
		{
			continue;
		}
		MovedIndexOf[Vertex] = Asset->Vertices.Add(Vertex);
		Asset->InfluenceOffsets.Add(Asset->InfluenceHandles.Num());
		for (const TPair<int32, float>& Item : Influences)
		{
			Asset->InfluenceHandles.Add(Item.Key);
			Asset->InfluenceWeights.Add(Item.Value);
		}
	}
	Asset->InfluenceOffsets.Add(Asset->InfluenceHandles.Num());
	for (const int32 Vertex : Asset->Vertices)
	{
		// (the first render vertex of the point: render order, so it is in the list before its copies)
		Asset->VertexWeld.Add(MovedIndexOf[Mesh.Representative(Mesh.WeldOf[Vertex])]);
	}
	for (int32 Triangle = 0; Triangle + 2 < Mesh.Indices.Num(); Triangle += 3)
	{
		const int32 A = MovedIndexOf[Mesh.Indices[Triangle]], B = MovedIndexOf[Mesh.Indices[Triangle + 1]], C = MovedIndexOf[Mesh.Indices[Triangle + 2]];
		if (A != INDEX_NONE && B != INDEX_NONE && C != INDEX_NONE)
		{
			Asset->Triangles.Append({ A, B, C });
		}
	}

	// the colliders: a sample of the vertices each segment's bones hold
	const TArray<TSharedPtr<FJsonValue>>* ColliderValues = nullptr;
	Description->TryGetArrayField(TEXT("colliders"), ColliderValues);
	for (int32 Index = 0; ColliderValues && Index < ColliderValues->Num(); ++Index)
	{
		const TSharedPtr<FJsonObject> Spec = (*ColliderValues)[Index]->AsObject();
		if (!Spec)
		{
			continue;
		}
		FMwhSecCollider Collider;
		Collider.Name = FName(*Spec->GetStringField(TEXT("name")));
		Collider.Bone = FName(*Spec->GetStringField(TEXT("bone")));
		Collider.EndBone = FName(*Spec->GetStringField(TEXT("end_bone")));
		Collider.RadiusScale = NumberOr(Spec, TEXT("radius_scale"), 0.9f);
		Collider.Start = NumberOr(Spec, TEXT("start"), 0.f);
		Collider.End = NumberOr(Spec, TEXT("end"), 1.f);
		Collider.bMeetsTissue = NumberOr(Spec, TEXT("tissue"), 1.f) != 0.f;
		Collider.MaxRadius = NumberOr(Spec, TEXT("max_radius"), 10.f);
		Collider.bLimitTop = NumberOr(Spec, TEXT("limit_top"), 0.f) != 0.f;
		const FString Fit = Spec->HasField(TEXT("fit")) ? Spec->GetStringField(TEXT("fit")) : FString(TEXT("along"));
		Collider.Fit = Fit == TEXT("across") ? EMwhSecColliderFit::Across : Fit == TEXT("ball") ? EMwhSecColliderFit::Ball
			: Fit == TEXT("ridge") ? EMwhSecColliderFit::Ridge : Fit == TEXT("joint") ? EMwhSecColliderFit::Joint : EMwhSecColliderFit::Along;
		if (Collider.Fit == EMwhSecColliderFit::Ball || Collider.Fit == EMwhSecColliderFit::Joint)
		{
			Collider.EndBone = Collider.Bone;
		}
		const TArray<TSharedPtr<FJsonValue>>* FacingValues = nullptr;
		if (Spec->TryGetArrayField(TEXT("facing"), FacingValues) && FacingValues->Num() == 3)
		{
			Collider.Facing = FVector3f(float((*FacingValues)[0]->AsNumber()), float((*FacingValues)[1]->AsNumber()), float((*FacingValues)[2]->AsNumber())).GetSafeNormal();
		}
		if (!Mesh.BoneNames.Contains(Collider.Bone) || !Mesh.BoneNames.Contains(Collider.EndBone))
		{
			Report.Add(FString::Printf(TEXT("collider %s: bone %s or %s is not on this mesh, left out"), *Collider.Name.ToString(), *Collider.Bone.ToString(), *Collider.EndBone.ToString()));
			continue;
		}
		const TBitArray<> Bones = Mesh.MatchBones(StringArray(Spec, TEXT("skin_bones")));
		const TBitArray<> Except = Mesh.MatchBones(StringArray(Spec, TEXT("except_bones")));
		// (a slice of the trunk: the vertices between its two bones, whichever bones hold them, but for the excepted ones)
		const FVector3f From = Mesh.BonePosition[Mesh.BoneNames.IndexOfByKey(Collider.Bone)];
		const FVector3f Line = Mesh.BonePosition[Mesh.BoneNames.IndexOfByKey(Collider.EndBone)] - From;
		TArray<int32> Held;
		for (int32 Vertex = 0; Vertex < Mesh.Num(); ++Vertex)
		{
			if (Collider.Fit == EMwhSecColliderFit::Across)
			{
				const float T = FVector3f::DotProduct(Mesh.Position[Vertex] - From, Line) / FMath::Max(Line.SizeSquared(), 1.e-4f);
				if (T >= Collider.Start && T <= Collider.End && Mesh.WeightOn(Vertex, Except) < 0.5f)
				{
					Held.Add(Mesh.Representative(Vertex));
				}
			}
			else if (Collider.Fit == EMwhSecColliderFit::Ridge)
			{
				// (a ridge: the surface beside the line that faces the collider's way, whichever bones hold it, a little
				// beyond the range: on another body the range's ends lie elsewhere)
				const FVector3f Rel = Mesh.Position[Vertex] - From;
				const float T = FVector3f::DotProduct(Rel, Line) / FMath::Max(Line.SizeSquared(), 1.e-4f);
				const FVector3f Beside = Rel - Line * T;
				if (T >= Collider.Start - 0.15f && T <= Collider.End + 0.15f && FVector3f::DotProduct(Mesh.Normal[Vertex], Collider.Facing) > 0.5f
					&& FVector3f::DotProduct(Beside, Collider.Facing) > 0.f && Beside.Size() < 2.f * Collider.MaxRadius && Mesh.WeightOn(Vertex, Except) < 0.5f)
				{
					Held.Add(Mesh.Representative(Vertex));
				}
			}
			else if (Mesh.WeightOn(Vertex, Bones) > 0.5f
				&& (Collider.Facing.IsNearlyZero() || FVector3f::DotProduct(Mesh.Normal[Vertex], Collider.Facing) > 0.5f))
			{
				// (a ball with a facing: only the surface that faces that way, the front of a belly)
				Held.Add(Mesh.Representative(Vertex));
			}
		}
		const int32 Stride = FMath::Max(Held.Num() / (Collider.Fit == EMwhSecColliderFit::Along ? ColliderSamples : 2 * ColliderSamples), 1);
		for (int32 At = 0; At < Held.Num(); At += Stride)
		{
			Collider.SampleVertices.Add(Held[At]);
		}
		Report.Add(FString::Printf(TEXT("collider %s: %s (%.1f, %.1f, %.1f) -> %s, %.1f cm; fitted to %d of %d vertices"), *Collider.Name.ToString(), *Collider.Bone.ToString(), From.X, From.Y, From.Z,
			*Collider.EndBone.ToString(), Line.Size(), Collider.SampleVertices.Num(), Held.Num()));
		Asset->Colliders.Add(MoveTemp(Collider));
	}
	// ---- the body as its own limbs meet it: points of the trunk's skin (the proxy) and of the arms' (the limb points)
	Asset->ProxyVertices.Reset();
	Asset->ProxyRim.Reset();
	Asset->ProxyNeighbourOffsets.Reset();
	Asset->ProxyNeighbours.Reset();
	Asset->LimbVertices.Reset();
	Asset->LimbBones.Reset();
	Asset->LimbFirst.Reset();
	Asset->LimbNearOffsets.Reset();
	Asset->LimbNear.Reset();
	const TSharedPtr<FJsonObject>* ProxySpec = nullptr;
	TArray<int32> ProxyWelded, LimbWelded;
	if (Description->TryGetObjectField(TEXT("proxy"), ProxySpec) && ProxySpec && ProxySpec->IsValid())
	{
		Asset->ProxySpacing = FMath::Max(NumberOr(*ProxySpec, TEXT("spacing"), 3.5f), 1.f);
		const TBitArray<> Except = Mesh.MatchBones(StringArray(*ProxySpec, TEXT("except_bones")));
		const TBitArray<> RimBones = Mesh.MatchBones(StringArray(*ProxySpec, TEXT("rim_bones")));
		TArray<int32> Candidates, LeftOut;
		for (int32 Vertex = 0; Vertex < Mesh.Num(); ++Vertex)
		{
			(Mesh.WeightOn(Vertex, Except) < 0.5f ? Candidates : LeftOut).Add(Vertex);
		}
		if (!Candidates.IsEmpty())
		{
			ProxyWelded = SampleBySpacing(Mesh, Candidates, 0, Asset->ProxySpacing);
		}
		int32 NumRim = 0;
		for (int32 Point = 0; Point < ProxyWelded.Num(); ++Point)
		{
			Asset->ProxyVertices.Add(Mesh.Representative(ProxyWelded[Point]));
			// (at the proxy's edge: beside a vertex it leaves out, or on a bone named as its rim)
			bool bRim = Mesh.WeightOn(ProxyWelded[Point], RimBones) >= 0.5f;
			for (int32 Other = 0; Other < LeftOut.Num() && !bRim; ++Other)
			{
				bRim = FVector3f::DistSquared(Mesh.Position[LeftOut[Other]], Mesh.Position[ProxyWelded[Point]]) < FMath::Square(1.2f * Asset->ProxySpacing);
			}
			Asset->ProxyRim.Add(bRim ? 1 : 0);
			NumRim += bRim ? 1 : 0;
			// (the points about it, on the same side of the body: the surface's curvature is read from them)
			Asset->ProxyNeighbourOffsets.Add(Asset->ProxyNeighbours.Num());
			for (int32 Other = 0; Other < ProxyWelded.Num(); ++Other)
			{
				if (Other != Point && FVector3f::Dist(Mesh.Position[ProxyWelded[Other]], Mesh.Position[ProxyWelded[Point]]) < 1.7f * Asset->ProxySpacing
					&& FVector3f::DotProduct(Mesh.Normal[ProxyWelded[Other]], Mesh.Normal[ProxyWelded[Point]]) > 0.3f)
				{
					Asset->ProxyNeighbours.Add(Other);
				}
			}
		}
		Asset->ProxyNeighbourOffsets.Add(Asset->ProxyNeighbours.Num());
		Report.Add(FString::Printf(TEXT("proxy: %d points of %d, %.1f cm apart, %.1f neighbours each, %d at its edge"), ProxyWelded.Num(), Candidates.Num(), Asset->ProxySpacing,
			float(Asset->ProxyNeighbours.Num()) / float(FMath::Max(ProxyWelded.Num(), 1)), NumRim));
	}
	const TArray<TSharedPtr<FJsonValue>>* LimbValues = nullptr;
	Description->TryGetArrayField(TEXT("limbs"), LimbValues);
	for (int32 Index = 0; LimbValues && Index < LimbValues->Num() && !ProxyWelded.IsEmpty(); ++Index)
	{
		const TSharedPtr<FJsonObject> Spec = (*LimbValues)[Index]->AsObject();
		const TArray<FString> Bones = Spec ? StringArray(Spec, TEXT("bones")) : TArray<FString>();
		if (Bones.Num() != 3 || !Mesh.BoneNames.Contains(FName(*Bones[0])) || !Mesh.BoneNames.Contains(FName(*Bones[1])) || !Mesh.BoneNames.Contains(FName(*Bones[2])))
		{
			Report.Add(FString::Printf(TEXT("limb %d: needs three bones of this mesh (upper arm, forearm, hand), left out"), Index));
			continue;
		}
		const TArray<TSharedPtr<FJsonValue>>* SpacingValues = nullptr;
		Spec->TryGetArrayField(TEXT("spacing"), SpacingValues);
		// a part's vertices: those the part's bone and what is below it hold, less what the next part's holds
		const TBitArray<> Below[3] = { Mesh.MatchBones({ TEXT(">") + Bones[0] }), Mesh.MatchBones({ TEXT(">") + Bones[1] }), Mesh.MatchBones({ TEXT(">") + Bones[2] }) };
		FString Counts;
		for (int32 Part = 0; Part < 3; ++Part)
		{
			Asset->LimbBones.Add(FName(*Bones[Part]));
			Asset->LimbFirst.Add(Asset->LimbVertices.Num());
			const float Spacing = SpacingValues && SpacingValues->IsValidIndex(Part) ? FMath::Max(float((*SpacingValues)[Part]->AsNumber()), 0.5f) : 3.f;
			TArray<int32> Candidates;
			for (int32 Vertex = 0; Vertex < Mesh.Num(); ++Vertex)
			{
				if (Mesh.WeightOn(Vertex, Below[Part]) - (Part < 2 ? Mesh.WeightOn(Vertex, Below[Part + 1]) : 0.f) > 0.5f)
				{
					Candidates.Add(Vertex);
				}
			}
			const TArray<int32> Chosen = Candidates.IsEmpty() ? TArray<int32>() : SampleBySpacing(Mesh, Candidates, 0, Spacing);
			for (const int32 Welded : Chosen)
			{
				Asset->LimbVertices.Add(Mesh.Representative(Welded));
				LimbWelded.Add(Welded);
			}
			Counts += FString::Printf(TEXT(" %s %d"), *Bones[Part], Chosen.Num());
		}
		Asset->LimbFirst.Add(Asset->LimbVertices.Num());
		Report.Add(FString::Printf(TEXT("limb %d: points%s"), Index, *Counts));
	}
	// the proxy points near each limb point at rest: where an arm's skin lies against the trunk's (the armpit)
	int32 NearPoints = 0;
	for (int32 Point = 0; Point < LimbWelded.Num(); ++Point)
	{
		Asset->LimbNearOffsets.Add(Asset->LimbNear.Num());
		for (int32 Proxy = 0; Proxy < ProxyWelded.Num(); ++Proxy)
		{
			if (FVector3f::Dist(Mesh.Position[LimbWelded[Point]], Mesh.Position[ProxyWelded[Proxy]]) < 2.f * Asset->ProxySpacing + 3.f)
			{
				Asset->LimbNear.Add(Proxy);
			}
		}
		NearPoints += Asset->LimbNear.Num() > Asset->LimbNearOffsets.Last() ? 1 : 0;
	}
	Asset->LimbNearOffsets.Add(Asset->LimbNear.Num());
	if (!LimbWelded.IsEmpty())
	{
		Report.Add(FString::Printf(TEXT("limbs: %d points, %d of them near the trunk's skin at rest"), LimbWelded.Num(), NearPoints));
	}
	Report.Add(FString::Printf(TEXT("asset: %s; %d influences, %d triangles"), *Asset->Describe(), Asset->InfluenceHandles.Num(), Asset->Triangles.Num() / 3));
	return true;
}

UMwhSecFleshAsset* FMwhSecFleshAssetBuilder::BuildAndSave(USkeletalMesh* Mesh, const FString& DescriptionFile, const FString& PackagePath, TArray<FString>& Report, FString& OutError)
{
	const FString File = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
	UPackage* Package = CreatePackage(*PackagePath);
	Package->FullyLoad();
	const FString Name = FPackageName::GetShortName(PackagePath);
	UMwhSecFleshAsset* Asset = FindObject<UMwhSecFleshAsset>(Package, *Name);
	const bool bNew = Asset == nullptr;
	if (bNew)
	{
		Asset = NewObject<UMwhSecFleshAsset>(Package, *Name, RF_Public | RF_Standalone);
	}
	if (!Build(Mesh, DescriptionFile, Asset, Report, OutError))
	{
		return nullptr;
	}
	if (bNew)
	{
		FAssetRegistryModule::AssetCreated(Asset);
	}
	Package->MarkPackageDirty();
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	if (!UPackage::SavePackage(Package, Asset, *File, Args))
	{
		OutError = TEXT("cannot save ") + PackagePath;
		return nullptr;
	}
	return Asset;
}
