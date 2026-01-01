#include "MwhSecClothAssetBuilder.h"

#include "ClothingAsset.h"
#include "DynamicMesh/DynamicMesh3.h"
#include "DynamicMesh/DynamicMeshAABBTree3.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "MeshDescription.h"
#include "PointWeightMap.h"
#include "Rendering/SkeletalMeshModel.h"
#include "SkeletalMeshClothingSystemUtilities.h"
#include "StaticMeshAttributes.h"
#include "UObject/UnrealType.h"

bool FMwhSecClothAssetBuilder::SourceFromStaticMesh(const UStaticMesh* SimulationMesh, FMwhSecClothSource& OutSource)
{
	const FMeshDescription* Description = SimulationMesh ? SimulationMesh->GetMeshDescription(0) : nullptr;
	if (!Description || Description->Triangles().Num() == 0)
	{
		return false;
	}
	const FStaticMeshConstAttributes Attributes(*Description);
	const TVertexAttributesConstRef<FVector3f> Positions = Attributes.GetVertexPositions();
	// points at one place are one particle (a description has a point once already; an importer may still have split a seam)
	TMap<FIntVector, int32> AtPlace;
	TMap<int32, int32> ParticleOf;
	OutSource.Positions.Reset();
	OutSource.Indices.Reset();
	for (const FVertexID Vertex : Description->Vertices().GetElementIDs())
	{
		const FVector3f Position = Positions[Vertex];
		const FIntVector Place(FMath::RoundToInt32(Position.X * 1000.f), FMath::RoundToInt32(Position.Y * 1000.f), FMath::RoundToInt32(Position.Z * 1000.f));
		int32* Found = AtPlace.Find(Place);
		ParticleOf.Add(Vertex.GetValue(), Found ? *Found : AtPlace.Add(Place, OutSource.Positions.Add(Position)));
	}
	for (const FTriangleID Triangle : Description->Triangles().GetElementIDs())
	{
		const TArrayView<const FVertexID> Corners = Description->GetTriangleVertices(Triangle);
		const int32 A = ParticleOf[Corners[0].GetValue()], B = ParticleOf[Corners[1].GetValue()], C = ParticleOf[Corners[2].GetValue()];
		if (A != B && B != C && A != C)
		{
			OutSource.Indices.Append({ uint32(A), uint32(B), uint32(C) });
		}
	}
	return OutSource.Indices.Num() >= 3;
}

bool FMwhSecClothAssetBuilder::SourceFromSkeletalSection(const USkeletalMesh* Mesh, int32 Lod, int32 Section, FMwhSecClothSource& OutSource)
{
	const FSkeletalMeshModel* Model = Mesh ? Mesh->GetImportedModel() : nullptr;
	if (!Model || !Model->LODModels.IsValidIndex(Lod) || !Model->LODModels[Lod].Sections.IsValidIndex(Section))
	{
		return false;
	}
	const FSkeletalMeshLODModel& LodModel = Model->LODModels[Lod];
	const FSkelMeshSection& Source = LodModel.Sections[Section];
	TMap<FIntVector, int32> AtPlace;
	TArray<int32> ParticleOf;
	ParticleOf.Init(INDEX_NONE, Source.SoftVertices.Num());
	OutSource.Positions.Reset();
	OutSource.Indices.Reset();
	for (int32 Vertex = 0; Vertex < Source.SoftVertices.Num(); ++Vertex)
	{
		const FVector3f Position = Source.SoftVertices[Vertex].Position;
		const FIntVector Place(FMath::RoundToInt32(Position.X * 1000.f), FMath::RoundToInt32(Position.Y * 1000.f), FMath::RoundToInt32(Position.Z * 1000.f));
		const int32* Found = AtPlace.Find(Place);
		ParticleOf[Vertex] = Found ? *Found : AtPlace.Add(Place, OutSource.Positions.Add(Position));
	}
	for (uint32 Triangle = 0; Triangle < Source.NumTriangles; ++Triangle)
	{
		int32 Corner[3];
		for (int32 At = 0; At < 3; ++At)
		{
			const int32 Local = int32(LodModel.IndexBuffer[Source.BaseIndex + Triangle * 3 + At]) - int32(Source.BaseVertexIndex);
			Corner[At] = ParticleOf.IsValidIndex(Local) ? ParticleOf[Local] : INDEX_NONE;
		}
		if (Corner[0] != INDEX_NONE && Corner[1] != INDEX_NONE && Corner[2] != INDEX_NONE && Corner[0] != Corner[1] && Corner[1] != Corner[2] && Corner[0] != Corner[2])
		{
			OutSource.Indices.Append({ uint32(Corner[0]), uint32(Corner[1]), uint32(Corner[2]) });
		}
	}
	return OutSource.Indices.Num() >= 3;
}

bool FMwhSecClothAssetBuilder::TransferSkin(FMwhSecClothSource& Source, const USkeletalMesh* Garment)
{
	const FSkeletalMeshModel* Model = Garment ? Garment->GetImportedModel() : nullptr;
	if (!Model || Model->LODModels.IsEmpty())
	{
		return false;
	}
	// the garment's LOD 0 vertices in a grid of 4 cm cells
	struct FSkinned
	{
		FVector3f Position, Normal;
		int32 Section, Vertex;
	};
	constexpr float Cell = 4.f;
	TMap<FIntVector, TArray<FSkinned>> Grid;
	const TArray<FSkelMeshSection>& Sections = Model->LODModels[0].Sections;
	auto CellOf = [](const FVector3f& P) { return FIntVector(FMath::FloorToInt32(P.X / Cell), FMath::FloorToInt32(P.Y / Cell), FMath::FloorToInt32(P.Z / Cell)); };
	for (int32 Section = 0; Section < Sections.Num(); ++Section)
	{
		for (int32 Vertex = 0; Vertex < Sections[Section].SoftVertices.Num(); ++Vertex)
		{
			const FVector3f Position = Sections[Section].SoftVertices[Vertex].Position;
			Grid.FindOrAdd(CellOf(Position)).Add({ Position, FVector3f(Sections[Section].SoftVertices[Vertex].TangentZ).GetSafeNormal(), Section, Vertex });
		}
	}
	if (Grid.IsEmpty())
	{
		return false;
	}
	// the particles' own normals (the average of their triangles', outward)
	TArray<FVector3f> Normals;
	Normals.Init(FVector3f::ZeroVector, Source.Positions.Num());
	for (int32 Triangle = 0; Triangle + 2 < Source.Indices.Num(); Triangle += 3)
	{
		const int32 A = int32(Source.Indices[Triangle]), B = int32(Source.Indices[Triangle + 1]), C = int32(Source.Indices[Triangle + 2]);
		const FVector3f Normal = FVector3f::CrossProduct(Source.Positions[C] - Source.Positions[A], Source.Positions[B] - Source.Positions[A]).GetSafeNormal();
		Normals[A] += Normal;
		Normals[B] += Normal;
		Normals[C] += Normal;
	}
	const FReferenceSkeleton& RefSkeleton = Garment->GetRefSkeleton();
	Source.BoneNames.Reset();
	Source.BoneData.SetNum(Source.Positions.Num());
	TMap<int32, int32> NameIndexOf;
	for (int32 Particle = 0; Particle < Source.Positions.Num(); ++Particle)
	{
		const FVector3f P = Source.Positions[Particle];
		const FVector3f Normal = Normals[Particle].GetSafeNormal();
		const FSkinned* Best = nullptr;
		float BestDistance = TNumericLimits<float>::Max();
		// (rings of cells about the particle, until one has given a vertex and the next cannot give a nearer one)
		const FIntVector Centre = CellOf(P);
		for (int32 Ring = 0; Ring < 64 && (!Best || BestDistance > FMath::Square(float(Ring - 1) * Cell)); ++Ring)
		{
			for (int32 X = -Ring; X <= Ring; ++X)
			{
				for (int32 Y = -Ring; Y <= Ring; ++Y)
				{
					for (int32 Z = -Ring; Z <= Ring; ++Z)
					{
						if (FMath::Max3(FMath::Abs(X), FMath::Abs(Y), FMath::Abs(Z)) != Ring)
						{
							continue;
						}
						if (const TArray<FSkinned>* Items = Grid.Find(Centre + FIntVector(X, Y, Z)))
						{
							for (const FSkinned& Item : *Items)
							{
								// (a surface that faces the other way is another part of the garment, however near: the inside of the
								// other leg, the back of a sleeve; it counts as two centimetres further)
								const float Facing = FVector3f::DotProduct(Item.Normal, Normal);
								const float Distance = FVector3f::DistSquared(Item.Position, P) + (Facing < 0.2f ? 4.f : 0.f);
								if (Distance < BestDistance)
								{
									BestDistance = Distance;
									Best = &Item;
								}
							}
						}
					}
				}
			}
		}
		FClothVertBoneData& Bones = Source.BoneData[Particle];
		Bones = FClothVertBoneData();
		if (!Best)
		{
			continue;
		}
		const FSkelMeshSection& Section = Sections[Best->Section];
		const FSoftSkinVertex& Vertex = Section.SoftVertices[Best->Vertex];
		float Sum = 0.f;
		for (int32 Influence = 0; Influence < MAX_TOTAL_INFLUENCES && Bones.NumInfluences < FClothVertBoneData::MaxTotalInfluences; ++Influence)
		{
			const int32 Local = Vertex.InfluenceBones[Influence];
			if (Vertex.InfluenceWeights[Influence] == 0 || !Section.BoneMap.IsValidIndex(Local))
			{
				continue;
			}
			const int32 Bone = Section.BoneMap[Local];
			int32* Found = NameIndexOf.Find(Bone);
			const int32 NameIndex = Found ? *Found : NameIndexOf.Add(Bone, Source.BoneNames.Add(RefSkeleton.GetBoneName(Bone)));
			Bones.BoneIndices[Bones.NumInfluences] = uint16(NameIndex);
			Bones.BoneWeights[Bones.NumInfluences] = float(Vertex.InfluenceWeights[Influence]);
			Sum += Bones.BoneWeights[Bones.NumInfluences];
			++Bones.NumInfluences;
		}
		for (int32 Influence = 0; Influence < Bones.NumInfluences; ++Influence)
		{
			Bones.BoneWeights[Influence] /= FMath::Max(Sum, 1.e-6f);
		}
	}
	return !Source.BoneNames.IsEmpty();
}

void FMwhSecClothAssetBuilder::Gaps(TConstArrayView<FVector3f> Points, TConstArrayView<FVector3f> BodyPositions, TConstArrayView<uint32> BodyIndices, TArray<float>& OutGaps)
{
	OutGaps.Init(TNumericLimits<float>::Max(), Points.Num());
	UE::Geometry::FDynamicMesh3 Body;
	for (const FVector3f& Position : BodyPositions)
	{
		Body.AppendVertex(FVector3d(Position));
	}
	for (int32 Triangle = 0; Triangle + 2 < BodyIndices.Num(); Triangle += 3)
	{
		// (a triangle the mesh structure refuses, a seam's duplicate or a degenerate one, is left out: its neighbours are there)
		Body.AppendTriangle(int32(BodyIndices[Triangle]), int32(BodyIndices[Triangle + 1]), int32(BodyIndices[Triangle + 2]));
	}
	if (Body.TriangleCount() == 0)
	{
		return;
	}
	const UE::Geometry::FDynamicMeshAABBTree3 Tree(&Body);
	for (int32 Point = 0; Point < Points.Num(); ++Point)
	{
		double DistanceSquared = 0.0;
		if (Tree.FindNearestTriangle(FVector3d(Points[Point]), DistanceSquared) != INDEX_NONE)
		{
			OutGaps[Point] = float(FMath::Sqrt(DistanceSquared));
		}
	}
}

void FMwhSecClothAssetBuilder::LimitsFromGap(FMwhSecClothSource& Source, TConstArrayView<float> Gaps, const FMwhSecClothLimitRule& Rule)
{
	const int32 Num = Source.Positions.Num();
	if (Gaps.Num() != Num)
	{
		return;
	}
	Source.MaxDistance.SetNumUninitialized(Num);
	Source.BackstopDistance.SetNumUninitialized(Num);
	for (int32 Particle = 0; Particle < Num; ++Particle)
	{
		const float Gap = FMath::Min(Gaps[Particle], 100.f);
		Source.MaxDistance[Particle] = FMath::Clamp((Gap - Rule.TightGap) * Rule.Gain, Rule.HeldDistance, FMath::Max(Rule.MostDistance, Rule.HeldDistance));
		Source.BackstopDistance[Particle] = Gap;
	}
	// The max distance smoothed over the mesh, never above what the gap gave (held cloth stays held: the smoothing only
	// takes freedom away next to it)
	TArray<float> Sum, Next;
	TArray<int32> Count;
	for (int32 Round = 0; Round < Rule.Smoothing; ++Round)
	{
		Sum.Init(0.f, Num);
		Count.Init(0, Num);
		for (int32 Triangle = 0; Triangle + 2 < Source.Indices.Num(); Triangle += 3)
		{
			for (int32 At = 0; At < 3; ++At)
			{
				const int32 A = int32(Source.Indices[Triangle + At]), B = int32(Source.Indices[Triangle + (At + 1) % 3]);
				if (A < Num && B < Num)
				{
					Sum[A] += Source.MaxDistance[B];
					Sum[B] += Source.MaxDistance[A];
					++Count[A];
					++Count[B];
				}
			}
		}
		Next = Source.MaxDistance;
		for (int32 Particle = 0; Particle < Num; ++Particle)
		{
			if (Count[Particle] > 0)
			{
				Next[Particle] = FMath::Max(Rule.HeldDistance, FMath::Min(Source.MaxDistance[Particle], 0.5f * (Source.MaxDistance[Particle] + Sum[Particle] / float(Count[Particle]))));
			}
		}
		Source.MaxDistance = Next;
	}
}

int32 FMwhSecClothAssetBuilder::Bind(USkeletalMesh* Mesh, const FMwhSecClothSource& Source, TArray<FString>& OutReport, FString& OutError, const FMwhSecClothBindOptions& Options)
{
	const int32 Num = Source.Positions.Num();
	const FSkeletalMeshModel* Model = Mesh ? Mesh->GetImportedModel() : nullptr;
	if (!Model || Model->LODModels.IsEmpty() || Num < 3 || Source.Indices.Num() < 3 || Source.Indices.Num() % 3 != 0 || Source.BoneData.Num() != Num)
	{
		OutError = TEXT("no mesh, or a simulation mesh without triangles or skin weights");
		return 0;
	}
	for (const FName& Bone : Source.BoneNames)
	{
		if (Mesh->GetRefSkeleton().FindBoneIndex(Bone) == INDEX_NONE)
		{
			OutError = FString::Printf(TEXT("the simulation mesh is skinned to %s, which the garment's mesh does not have"), *Bone.ToString());
			return 0;
		}
	}

	// the connected pieces of the simulation mesh
	TArray<int32> Parent;
	Parent.SetNumUninitialized(Num);
	for (int32 Particle = 0; Particle < Num; ++Particle)
	{
		Parent[Particle] = Particle;
	}
	auto Find = [&Parent](int32 Particle)
	{
		while (Parent[Particle] != Particle)
		{
			Parent[Particle] = Parent[Parent[Particle]];
			Particle = Parent[Particle];
		}
		return Particle;
	};
	for (int32 Triangle = 0; Triangle + 2 < Source.Indices.Num(); Triangle += 3)
	{
		const int32 A = Find(int32(Source.Indices[Triangle]));
		Parent[Find(int32(Source.Indices[Triangle + 1]))] = A;
		Parent[Find(int32(Source.Indices[Triangle + 2]))] = A;
	}
	TMap<int32, TArray<int32>> Pieces;
	for (int32 Particle = 0; Particle < Num; ++Particle)
	{
		Pieces.FindOrAdd(Find(Particle)).Add(Particle);
	}

	// each piece's section: the one of LOD 0 it lies on (a sample of its particles against a sample of each section's vertices)
	const TArray<FSkelMeshSection>& Sections = Model->LODModels[0].Sections;
	TMap<int32, TArray<int32>> SectionParticles;
	for (const TPair<int32, TArray<int32>>& Piece : Pieces)
	{
		// (a piece of tight cloth, which the simulation could only hold where it is: left to the skinning)
		if (Options.MinFreeShare > 0.f && Source.MaxDistance.Num() == Num)
		{
			int32 Free = 0;
			for (const int32 Particle : Piece.Value)
			{
				Free += Source.MaxDistance[Particle] >= Options.FreeCm ? 1 : 0;
			}
			if (float(Free) < Options.MinFreeShare * float(Piece.Value.Num()))
			{
				OutReport.Add(FString::Printf(TEXT("cloth %s: a piece of %d particles is tight (%d of them may move %.1f cm or more), left skinned"), *Source.Name, Piece.Value.Num(), Free, Options.FreeCm));
				continue;
			}
		}
		int32 Best = INDEX_NONE;
		double BestDistance = TNumericLimits<double>::Max();
		if (Options.ForcedSection != INDEX_NONE)
		{
			if (Sections.IsValidIndex(Options.ForcedSection) && !Sections[Options.ForcedSection].HasClothingData())
			{
				Best = Options.ForcedSection;
				BestDistance = 0.0;
			}
		}
		for (int32 Section = 0; Options.ForcedSection == INDEX_NONE && Section < Sections.Num(); ++Section)
		{
			const TArray<FSoftSkinVertex>& Vertices = Sections[Section].SoftVertices;
			if (Vertices.IsEmpty() || Sections[Section].HasClothingData())
			{
				continue;
			}
			double Sum = 0.0;
			int32 Count = 0;
			for (int32 At = 0; At < Piece.Value.Num(); At += FMath::Max(Piece.Value.Num() / 48, 1))
			{
				float Nearest = TNumericLimits<float>::Max();
				for (int32 Vertex = 0; Vertex < Vertices.Num(); Vertex += FMath::Max(Vertices.Num() / 4096, 1))
				{
					Nearest = FMath::Min(Nearest, FVector3f::DistSquared(Vertices[Vertex].Position, Source.Positions[Piece.Value[At]]));
				}
				Sum += FMath::Sqrt(Nearest);
				++Count;
			}
			if (Count > 0 && Sum / Count < BestDistance)
			{
				BestDistance = Sum / Count;
				Best = Section;
			}
		}
		// (a piece that lies on no section, a lining or a collision shape, is not cloth of this mesh)
		if (Best == INDEX_NONE || BestDistance > 5.0 || Piece.Value.Num() < 3)
		{
			OutReport.Add(FString::Printf(TEXT("cloth %s: a piece of %d particles lies on no section (%.1f cm from the nearest), left out"), *Source.Name, Piece.Value.Num(),
				Best == INDEX_NONE ? -1.0 : BestDistance));
			continue;
		}
		SectionParticles.FindOrAdd(Best).Append(Piece.Value);
	}

	int32 Bound = 0;
	for (TPair<int32, TArray<int32>>& Item : SectionParticles)
	{
		// the pieces of this section as a simulation mesh of their own
		Item.Value.Sort();
		TArray<int32> NewIndex;
		NewIndex.Init(INDEX_NONE, Num);
		FMwhSecClothSource Part;
		Part.Name = FString::Printf(TEXT("%s_%d"), *Source.Name, Item.Key);
		Part.BoneNames = Source.BoneNames;
		for (const int32 Particle : Item.Value)
		{
			NewIndex[Particle] = Part.Positions.Add(Source.Positions[Particle]);
			Part.BoneData.Add(Source.BoneData[Particle]);
			Part.MaxDistance.Add(Source.MaxDistance.IsValidIndex(Particle) ? Source.MaxDistance[Particle] : 0.f);
			if (Source.BackstopDistance.Num() == Num)
			{
				Part.BackstopDistance.Add(Source.BackstopDistance[Particle]);
			}
		}
		for (int32 Triangle = 0; Triangle + 2 < Source.Indices.Num(); Triangle += 3)
		{
			const int32 A = NewIndex[Source.Indices[Triangle]], B = NewIndex[Source.Indices[Triangle + 1]], C = NewIndex[Source.Indices[Triangle + 2]];
			if (A != INDEX_NONE && B != INDEX_NONE && C != INDEX_NONE && A != B && B != C && A != C)
			{
				Part.Indices.Append({ uint32(A), uint32(B), uint32(C) });
			}
		}
		FString Error;
		const UClothingAssetCommon* Asset = BindToSection(Mesh, Part, Item.Key, Error);
		if (!Asset)
		{
			OutReport.Add(FString::Printf(TEXT("cloth %s: binding to section %d failed: %s"), *Part.Name, Item.Key, *Error));
			continue;
		}
		int32 Free = 0;
		float Loosest = 0.f;
		for (const float Distance : Part.MaxDistance)
		{
			Free += Distance >= 0.1f ? 1 : 0;
			Loosest = FMath::Max(Loosest, Distance);
		}
		OutReport.Add(FString::Printf(TEXT("cloth %s: %d particles (%d free, max distance up to %.1f cm), %d triangles, bound to LOD 0 section %d"), *Asset->GetName(),
			Part.Positions.Num(), Free, Loosest, Part.Indices.Num() / 3, Item.Key));
		++Bound;
	}
	if (Bound == 0 && OutError.IsEmpty())
	{
		OutError = TEXT("no piece of the simulation mesh lies on a section without cloth");
	}
	return Bound;
}

UClothingAssetCommon* FMwhSecClothAssetBuilder::BindToSection(USkeletalMesh* Mesh, const FMwhSecClothSource& Source, int32 Section, FString& OutError)
{
	const int32 Num = Source.Positions.Num();
	UClothingAssetCommon* Asset = NewObject<UClothingAssetCommon>(Mesh, MakeUniqueObjectName(Mesh, UClothingAssetCommon::StaticClass(), FName(*Source.Name)), RF_Transactional);
	// (the asset's identity is what a section refers to; the engine's own factory sets it the same way, as a friend)
	if (const FStructProperty* Guid = FindFProperty<FStructProperty>(UClothingAssetBase::StaticClass(), TEXT("AssetGuid")))
	{
		*Guid->ContainerPtrToValuePtr<FGuid>(Asset) = FGuid::NewGuid();
	}
	if (!Asset->GetAssetGuid().IsValid())
	{
		OutError = TEXT("the clothing asset could not be given an identity");
		return nullptr;
	}
	FClothLODDataCommon& Lod = Asset->LodData.AddDefaulted_GetRef();
	FClothPhysicalMeshData& Physical = Lod.PhysicalMeshData;
	Physical.Reset(Num, Source.Indices.Num());
	Physical.Vertices = Source.Positions;
	Physical.Indices = Source.Indices;
	// the mesh's own normals (outward: the average of the triangles' unit normals)
	Physical.Normals.Init(FVector3f::ZeroVector, Num);
	for (int32 Triangle = 0; Triangle + 2 < Source.Indices.Num(); Triangle += 3)
	{
		const int32 A = int32(Source.Indices[Triangle]), B = int32(Source.Indices[Triangle + 1]), C = int32(Source.Indices[Triangle + 2]);
		if (A < Num && B < Num && C < Num)
		{
			FVector3f Normal = FVector3f::CrossProduct(Source.Positions[C] - Source.Positions[A], Source.Positions[B] - Source.Positions[A]);
			if (Normal.Normalize())
			{
				Physical.Normals[A] += Normal;
				Physical.Normals[B] += Normal;
				Physical.Normals[C] += Normal;
			}
		}
	}
	for (FVector3f& Normal : Physical.Normals)
	{
		Normal = Normal.GetSafeNormal(1.e-12f, FVector3f::UpVector);
	}
	Physical.BoneData = Source.BoneData;
	Physical.MaxBoneWeights = 1;
	for (const FClothVertBoneData& Bones : Source.BoneData)
	{
		Physical.MaxBoneWeights = FMath::Max(Physical.MaxBoneWeights, Bones.NumInfluences);
	}
	FPointWeightMap& MaxDistance = Physical.FindOrAddWeightMap(EWeightMapTargetCommon::MaxDistance);
	MaxDistance.Values = Source.MaxDistance;
	MaxDistance.Values.SetNumZeroed(Num);
	if (Source.BackstopDistance.Num() == Num)
	{
		Physical.FindOrAddWeightMap(EWeightMapTargetCommon::BackstopDistance).Values = Source.BackstopDistance;
		// (the backstop is a sphere behind the particle: a wide one is the body's surface under it. MwhSecondary's solver
		// takes a radius above zero as "there is a backstop" and uses the plane.)
		Physical.FindOrAddWeightMap(EWeightMapTargetCommon::BackstopRadius).Values.Init(25.f, Num);
	}
	Physical.CalculateInverseMasses();
	Asset->UsedBoneNames = Source.BoneNames;
	Asset->RefreshBoneMapping(Mesh);
	// (the configs of whatever clothing simulations the editor knows, at their defaults, and what those want cached with
	// the asset, such as tethers: the asset is theirs to run as well)
	Asset->PostUpdateAllAssets();

	Mesh->AddClothingAsset(Asset);
	if (!FSkeletalMeshClothingSystemUtilities::AssignClothingToSection(Mesh, Asset, 0, Section, 0, &OutError))
	{
		return nullptr;
	}
	return Asset;
}
