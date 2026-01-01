// Follows Epic's own code or material graph step by step: under Epic's terms (the Unreal Engine EULA), not under this repository's MIT licence (LICENSE).
#include "MwhHairSimAssetBuilder.h"

#include "AssetCompilingManager.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Engine/SkeletalMesh.h"
#include "GroomAsset.h"
#include "GroomAssetInterpolation.h"
#include "GroomAssetPhysics.h"
#include "GroomBindingAsset.h"
#include "GroomBindingBuilder.h"
#include "HairStrandsDatas.h"
#include "Misc/PackageName.h"
#include "MwhHairSimAsset.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhHairSimBuild, Log, All);

namespace
{
	/** A whole bulk container as an array of T (loading it if it is not in memory); false when it is empty or of another stride */
	template<typename T>
	bool ReadBulk(FHairBulkContainer& Container, TArray<T>& Out)
	{
		FByteBulkData& Bulk = Container.Data;
		const int64 Size = Bulk.GetBulkDataSize();
		if (Size <= 0 || (Size % sizeof(T)) != 0)
		{
			return false;
		}
		const void* Bytes = Bulk.LockReadOnly();
		if (Bytes)
		{
			Out.SetNumUninitialized(int32(Size / sizeof(T)));
			FMemory::Memcpy(Out.GetData(), Bytes, Size);
		}
		Bulk.Unlock();
		return Bytes != nullptr;
	}

	FHairStrandsRootBulkData* FindSimRoots(UGroomBindingAsset* Binding, int32 Group, int32 MeshLOD)
	{
		TArray<UGroomBindingAsset::FHairGroupPlatformData>& Datas = Binding->GetHairGroupsPlatformData();
		if (!Datas.IsValidIndex(Group))
		{
			return nullptr;
		}
		for (FHairStrandsRootBulkData& Root : Datas[Group].SimRootBulkDatas)
		{
			if (Root.Header.LODIndex == MeshLOD && Root.Header.RootCount > 0)
			{
				return &Root;
			}
		}
		return nullptr;
	}

	void SampleCurve(const FRuntimeFloatCurve& Curve, int32 StrandsSize, TArray<float>& Out)
	{
		Out.SetNum(StrandsSize);
		const FRichCurve* Rich = Curve.GetRichCurveConst();
		for (int32 Node = 0; Node < StrandsSize; ++Node)
		{
			// as the Niagara groom interface samples them: node i at i / (size - 1)
			const float Coord = float(Node) / (float(StrandsSize) - 1.f);
			Out[Node] = Rich ? Rich->Eval(Coord) : 1.f;
		}
	}

	/** The group's physics settings, as the asset holds them */
	void CopyPhysics(const UGroomAsset* Groom, int32 GroupIndex, FMwhHairSimGroup& Out)
	{
		const FHairGroupsPhysics& Physics = Groom->GetHairGroupsPhysics()[GroupIndex];
		Out.bEnableSimulation = Physics.SolverSettings.EnableSimulation;
		Out.Solver = EMwhHairSolver(uint8(Physics.SolverSettings.NiagaraSolver));
		Out.SubSteps = Physics.SolverSettings.SubSteps;
		Out.IterationCount = Physics.SolverSettings.IterationCount;
		Out.GravityPreloading = Physics.SolverSettings.GravityPreloading;

		Out.GravityVector = FVector3f(Physics.ExternalForces.GravityVector);
		Out.AirDrag = Physics.ExternalForces.AirDrag;
		Out.AirVelocity = FVector3f(Physics.ExternalForces.AirVelocity);

		const FHairMaterialConstraints& Material = Physics.MaterialConstraints;
		Out.bSolveBend = Material.BendConstraint.SolveBend;
		Out.bProjectBend = Material.BendConstraint.ProjectBend;
		Out.BendDamping = Material.BendConstraint.BendDamping;
		Out.BendStiffness = Material.BendConstraint.BendStiffness;
		Out.bSolveStretch = Material.StretchConstraint.SolveStretch;
		Out.bProjectStretch = Material.StretchConstraint.ProjectStretch;
		Out.StretchDamping = Material.StretchConstraint.StretchDamping;
		Out.StretchStiffness = Material.StretchConstraint.StretchStiffness;
		Out.bSolveCollision = Material.CollisionConstraint.SolveCollision;
		Out.bProjectCollision = Material.CollisionConstraint.ProjectCollision;
		Out.StaticFriction = Material.CollisionConstraint.StaticFriction;
		Out.KineticFriction = Material.CollisionConstraint.KineticFriction;
		Out.StrandsViscosity = Material.CollisionConstraint.StrandsViscosity;
		Out.GridDimension = Material.CollisionConstraint.GridDimension;
		Out.CollisionRadius = Material.CollisionConstraint.CollisionRadius;

		Out.StrandsSize = FMath::Clamp(int32(Physics.StrandsParameters.StrandsSize), 2, 32);
		Out.StrandsDensity = Physics.StrandsParameters.StrandsDensity;
		Out.StrandsSmoothing = Physics.StrandsParameters.StrandsSmoothing;
		Out.StrandsThickness = Physics.StrandsParameters.StrandsThickness;
		SampleCurve(Material.BendConstraint.BendScale, Out.StrandsSize, Out.BendScale);
		SampleCurve(Material.StretchConstraint.StretchScale, Out.StrandsSize, Out.StretchScale);
		SampleCurve(Material.CollisionConstraint.RadiusScale, Out.StrandsSize, Out.RadiusScale);
		SampleCurve(Physics.StrandsParameters.ThicknessScale, Out.StrandsSize, Out.ThicknessScale);

		// the asset's own rule per LOD (UGroomAsset::IsSimulationEnable without its console variables)
		Out.LODSimulation.Reset();
		if (Groom->GetHairGroupsLOD().IsValidIndex(GroupIndex))
		{
			for (const FHairLODSettings& Lod : Groom->GetHairGroupsLOD()[GroupIndex].LODs)
			{
				Out.LODSimulation.Add(Lod.bVisible && (Lod.Simulation == EGroomOverrideType::Enable
					|| (Lod.Simulation == EGroomOverrideType::Auto && Out.bEnableSimulation)));
			}
		}
	}

	/** The group's guides at rest, quantised as the groom's render data holds them */
	bool CopyGuides(UGroomAsset* Groom, int32 GroupIndex, FMwhHairSimGroup& Out, FString& OutError)
	{
		FHairStrandsDatas Strands;
		FHairStrandsDatas Guides;
		if (!Groom->GetHairStrandsDatas(GroupIndex, Strands, Guides) || !Guides.IsValid())
		{
			OutError = FString::Printf(TEXT("group %d: the groom has no hair description to rebuild its guides from"), GroupIndex);
			return false;
		}
		const int32 NumCurves = int32(Guides.GetNumCurves());
		const int32 NumPoints = int32(Guides.GetNumPoints());
		const FHairStrandsBulkData::FHeader& Header = Groom->GetHairGroupsPlatformData()[GroupIndex].Guides.BulkData.Header;
		if (int32(Header.CurveCount) != NumCurves || int32(Header.PointCount) != NumPoints)
		{
			OutError = FString::Printf(TEXT("group %d: the rebuilt guides (%d curves, %d points) differ from the groom's render data (%u, %u)"),
				GroupIndex, NumCurves, NumPoints, Header.CurveCount, Header.PointCount);
			return false;
		}
		Out.bExtraEndingPoint = (Header.Flags & FHairStrandsBulkData::DataFlags_HasExtraEndingPoint) != 0;
		Out.NumCurves = NumCurves;
		Out.NumPoints = NumPoints;
		Out.CurveOffsets.SetNum(NumCurves + 1);
		for (int32 Curve = 0; Curve < NumCurves; ++Curve)
		{
			Out.CurveOffsets[Curve] = int32(Guides.StrandsCurves.CurvesOffset[Curve]);
			if (Out.CurveOffsets[Curve] + int32(Guides.StrandsCurves.CurvesCount[Curve]) > NumPoints
				|| (Curve > 0 && Out.CurveOffsets[Curve] != Out.CurveOffsets[Curve - 1] + int32(Guides.StrandsCurves.CurvesCount[Curve - 1])))
			{
				OutError = FString::Printf(TEXT("group %d: guide curve %d is not stored after the previous one"), GroupIndex, Curve);
				return false;
			}
		}
		Out.CurveOffsets[NumCurves] = NumPoints;
		// the render data stores each position as three 16-bit floats around the bounds' centre
		const FVector3f Center = Guides.BoundingBox.GetCenter();
		Out.RestPositionOffset = Center;
		Out.RestPositions.SetNumUninitialized(NumPoints);
		for (int32 Point = 0; Point < NumPoints; ++Point)
		{
			const FVector3f Local = Guides.StrandsPoints.PointsPosition[Point] - Center;
			Out.RestPositions[Point] = FVector3f(FFloat16(Local.X).GetFloat(), FFloat16(Local.Y).GetFloat(), FFloat16(Local.Z).GetFloat()) + Center;
		}
		return true;
	}

	struct FTargetMesh
	{
		const FSkeletalMeshLODRenderData* Lod = nullptr;
		const FReferenceSkeleton* RefSkeleton = nullptr;
		TMap<int32, int32> VertexToTracked;
		TMap<FName, int32> BoneToIndex;
		/** The binding's rest positions against the target mesh's own: their offsets (the binding's are in the groom's space) */
		TArray<FVector3f> RestOffsets;

		int32 SectionOf(int32 Vertex) const
		{
			for (int32 Index = 0; Index < Lod->RenderSections.Num(); ++Index)
			{
				const FSkelMeshRenderSection& Section = Lod->RenderSections[Index];
				if (Vertex >= int32(Section.BaseVertexIndex) && Vertex < int32(Section.BaseVertexIndex + Section.NumVertices))
				{
					return Index;
				}
			}
			return INDEX_NONE;
		}

		/** The tracked index of a target vertex (added with its rest position and skin weights when new); INDEX_NONE if invalid */
		int32 Track(int32 Vertex, UMwhHairSimAsset* Out)
		{
			if (const int32* Found = VertexToTracked.Find(Vertex))
			{
				return *Found;
			}
			const int32 SectionIndex = SectionOf(Vertex);
			if (SectionIndex == INDEX_NONE || Vertex >= int32(Lod->StaticVertexBuffers.PositionVertexBuffer.GetNumVertices()))
			{
				return INDEX_NONE;
			}
			const FSkelMeshRenderSection& Section = Lod->RenderSections[SectionIndex];
			const int32 Tracked = Out->TrackedVertices.Add(Vertex);
			Out->TrackedRestPositions.Add(Lod->StaticVertexBuffers.PositionVertexBuffer.VertexPosition(Vertex));
			const FSkinWeightInfo Weights = Lod->SkinWeightVertexBuffer.GetVertexSkinWeights(Vertex);
			double Sum = 0.0;
			for (int32 Influence = 0; Influence < MAX_TOTAL_INFLUENCES; ++Influence)
			{
				Sum += Weights.InfluenceWeights[Influence];
			}
			for (int32 Influence = 0; Influence < MAX_TOTAL_INFLUENCES && Sum > 0.0; ++Influence)
			{
				if (Weights.InfluenceWeights[Influence] == 0 || !Section.BoneMap.IsValidIndex(Weights.InfluenceBones[Influence]))
				{
					continue;
				}
				const FName Bone = RefSkeleton->GetBoneName(Section.BoneMap[Weights.InfluenceBones[Influence]]);
				int32* BoneIndex = BoneToIndex.Find(Bone);
				if (!BoneIndex)
				{
					BoneIndex = &BoneToIndex.Add(Bone, Out->BoneNames.Add(Bone));
				}
				Out->InfluenceBones.Add(uint16(*BoneIndex));
				Out->InfluenceWeights.Add(float(double(Weights.InfluenceWeights[Influence]) / Sum));
			}
			Out->InfluenceOffsets.Add(Out->InfluenceBones.Num());
			VertexToTracked.Add(Vertex, Tracked);
			return Tracked;
		}
	};

	/** The group's guide roots and RBF samples on the target mesh's LOD 0 */
	bool CopyBinding(UGroomBindingAsset* Binding, int32 GroupIndex, FTargetMesh& Target, UMwhHairSimAsset* Asset, FMwhHairSimGroup& Out, FString& OutError)
	{
		FHairStrandsRootBulkData* Roots = FindSimRoots(Binding, GroupIndex, 0);
		if (!Roots)
		{
			FString Found;
			if (Binding->GetHairGroupsPlatformData().IsValidIndex(GroupIndex))
			{
				for (const FHairStrandsRootBulkData& Root : Binding->GetHairGroupsPlatformData()[GroupIndex].SimRootBulkDatas)
				{
					Found += FString::Printf(TEXT(" (lod %d: %u roots)"), Root.Header.LODIndex, Root.Header.RootCount);
				}
			}
			OutError = FString::Printf(TEXT("group %d: the binding has no guide roots for the target mesh's LOD 0 (%d guides; binding has:%s)"),
				GroupIndex, Out.NumCurves, Found.IsEmpty() ? TEXT(" none") : *Found);
			return false;
		}
		if (int32(Roots->Header.RootCount) != Out.NumCurves)
		{
			OutError = FString::Printf(TEXT("group %d: the binding has %u guide roots for %d guides"), GroupIndex, Roots->Header.RootCount, Out.NumCurves);
			return false;
		}
		TArray<uint32> RootToTriangle;
		TArray<uint32> Barycentrics;
		TArray<uint32> TriangleIds;
		TArray<FVector4f> TrianglePositions;
		if (!ReadBulk(Roots->Data.RootToUniqueTriangleIndexBuffer, RootToTriangle) || !ReadBulk(Roots->Data.RootBarycentricBuffer, Barycentrics)
			|| !ReadBulk(Roots->Data.UniqueTriangleIndexBuffer, TriangleIds) || !ReadBulk(Roots->Data.RestUniqueTrianglePositionBuffer, TrianglePositions))
		{
			OutError = FString::Printf(TEXT("group %d: the binding's root data is not in memory (build the binding in this session)"), GroupIndex);
			return false;
		}
		const int32 NumTriangles = int32(Roots->Header.UniqueTriangleCount);
		if (RootToTriangle.Num() < Out.NumCurves || Barycentrics.Num() < Out.NumCurves || TriangleIds.Num() < NumTriangles || TrianglePositions.Num() < NumTriangles * 3)
		{
			OutError = FString::Printf(TEXT("group %d: the binding's root buffers are shorter than their header says"), GroupIndex);
			return false;
		}
		const FRawStaticIndexBuffer16or32Interface* Indices = Target.Lod->MultiSizeIndexContainer.GetIndexBuffer();
		Out.TriangleVertices.SetNum(NumTriangles);
		Out.RestTrianglePositions.SetNum(NumTriangles * 3);
		for (int32 Triangle = 0; Triangle < NumTriangles; ++Triangle)
		{
			// a unique triangle: the target section in the top byte, the triangle within that section below
			const int32 SectionIndex = int32((TriangleIds[Triangle] >> 24) & 0xFF);
			const int32 TriangleInSection = int32(TriangleIds[Triangle] & 0xFFFFFF);
			if (!Target.Lod->RenderSections.IsValidIndex(SectionIndex) || TriangleInSection >= int32(Target.Lod->RenderSections[SectionIndex].NumTriangles))
			{
				OutError = FString::Printf(TEXT("group %d: root triangle %d is outside the target mesh (section %d, triangle %d)"), GroupIndex, Triangle, SectionIndex, TriangleInSection);
				return false;
			}
			const uint32 Base = Target.Lod->RenderSections[SectionIndex].BaseIndex + uint32(TriangleInSection) * 3;
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				const int32 Vertex = int32(Indices->Get(Base + Corner));
				const int32 Tracked = Target.Track(Vertex, Asset);
				if (Tracked == INDEX_NONE)
				{
					OutError = FString::Printf(TEXT("group %d: root triangle %d uses vertex %d, which the target mesh's LOD 0 does not have"), GroupIndex, Triangle, Vertex);
					return false;
				}
				Out.TriangleVertices[Triangle][Corner] = Tracked;
				const FVector3f Rest(TrianglePositions[Triangle * 3 + Corner]);
				Out.RestTrianglePositions[Triangle * 3 + Corner] = Rest;
				Target.RestOffsets.Add(Rest - Asset->TrackedRestPositions[Tracked]);
			}
		}
		Out.RootTriangle.SetNum(Out.NumCurves);
		Out.RootBarycentric.SetNum(Out.NumCurves);
		for (int32 Curve = 0; Curve < Out.NumCurves; ++Curve)
		{
			if (int32(RootToTriangle[Curve]) >= NumTriangles)
			{
				OutError = FString::Printf(TEXT("group %d: guide %d names root triangle %u of %d"), GroupIndex, Curve, RootToTriangle[Curve], NumTriangles);
				return false;
			}
			Out.RootTriangle[Curve] = int32(RootToTriangle[Curve]);
			// two 16-bit floats: the weights of the triangle's first and second vertex
			FFloat16 U, V;
			U.Encoded = uint16(Barycentrics[Curve] & 0xFFFF);
			V.Encoded = uint16((Barycentrics[Curve] >> 16) & 0xFFFF);
			Out.RootBarycentric[Curve] = FVector2f(U.GetFloat(), V.GetFloat());
		}

		// The RBF samples (the binding's global interpolation), when it has them
		Out.SampleCount = 0;
		const int32 SampleCount = int32(Roots->Header.SampleCount);
		if (SampleCount > 0)
		{
			TArray<float> Weights;
			TArray<uint32> SampleIds;
			TArray<FVector4f> SamplePositions;
			const int32 Entries = SampleCount + 4;
			if (!ReadBulk(Roots->Data.MeshInterpolationWeightsBuffer, Weights) || !ReadBulk(Roots->Data.MeshSampleIndicesAndSectionsBuffer, SampleIds)
				|| !ReadBulk(Roots->Data.RestSamplePositionsBuffer, SamplePositions) || Weights.Num() < Entries * Entries || SampleIds.Num() < SampleCount
				|| SamplePositions.Num() < SampleCount)
			{
				OutError = FString::Printf(TEXT("group %d: the binding's RBF data is incomplete (%d samples)"), GroupIndex, SampleCount);
				return false;
			}
			Out.SampleVertices.SetNum(SampleCount);
			Out.RestSamplePositions.SetNum(SampleCount);
			for (int32 Sample = 0; Sample < SampleCount; ++Sample)
			{
				const int32 Vertex = int32(SampleIds[Sample] & 0xFFFFFF);
				const int32 Tracked = Target.Track(Vertex, Asset);
				if (Tracked == INDEX_NONE)
				{
					OutError = FString::Printf(TEXT("group %d: RBF sample %d uses vertex %d, which the target mesh's LOD 0 does not have"), GroupIndex, Sample, Vertex);
					return false;
				}
				Out.SampleVertices[Sample] = Tracked;
				Out.RestSamplePositions[Sample] = FVector3f(SamplePositions[Sample]);
				Target.RestOffsets.Add(Out.RestSamplePositions[Sample] - Asset->TrackedRestPositions[Tracked]);
			}
			Out.InterpolationWeights = TArray<float>(Weights.GetData(), Entries * Entries);
			Out.SampleCount = SampleCount;
		}
		return true;
	}
}

bool FMwhHairSimAssetBuilder::Build(UGroomBindingAsset* Binding, UMwhHairSimAsset* Out, FString& OutError)
{
	if (!Binding || !Out)
	{
		OutError = TEXT("no binding or no asset to fill");
		return false;
	}
	FAssetCompilingManager::Get().FinishCompilationForObjects({ Binding });
	UGroomAsset* Groom = Binding->GetGroom();
	USkeletalMesh* Mesh = Binding->GetTargetSkeletalMesh();
	if (!Groom || !Mesh || !Binding->IsValid())
	{
		OutError = FString::Printf(TEXT("%s: needs a valid skeletal-mesh binding with its groom and target mesh"), *Binding->GetPathName());
		return false;
	}
	// (a binding made in this session builds its root data on tasks: the roots are read once it has them)
	FAssetCompilingManager::Get().FinishCompilationForObjects({ Groom, Mesh, Binding });
	const FSkeletalMeshRenderData* RenderData = Mesh->GetResourceForRendering();
	if (!RenderData || RenderData->LODRenderData.Num() == 0)
	{
		OutError = FString::Printf(TEXT("%s has no render data"), *Mesh->GetPathName());
		return false;
	}
	const int32 NumGroups = Groom->GetNumHairGroups();
	if (NumGroups <= 0 || Groom->GetHairGroupsPhysics().Num() != NumGroups || Groom->GetHairGroupsPlatformData().Num() != NumGroups)
	{
		OutError = FString::Printf(TEXT("%s has no hair groups"), *Groom->GetPathName());
		return false;
	}

	Out->Modify();
	Out->BuildVersion = 0;
	Out->Groom = Groom;
	Out->Binding = Binding;
	Out->bRbfLocalSpace = UE::Groom::IsRBFLocalSpaceEnabled();
	Out->Groups.Reset();
	Out->TrackedVertices.Reset();
	Out->TrackedRestPositions.Reset();
	Out->InfluenceOffsets.Reset();
	Out->InfluenceOffsets.Add(0);
	Out->InfluenceBones.Reset();
	Out->InfluenceWeights.Reset();
	Out->BoneNames.Reset();

	FTargetMesh Target;
	Target.Lod = &RenderData->LODRenderData[0];
	Target.RefSkeleton = &Mesh->GetRefSkeleton();
	const bool bSkinningTransfer = Binding->GetSourceSkeletalMesh() && Binding->GetSourceSkeletalMesh() != Mesh;
	for (int32 GroupIndex = 0; GroupIndex < NumGroups; ++GroupIndex)
	{
		FMwhHairSimGroup& Group = Out->Groups.AddDefaulted_GetRef();
		Group.GroupIndex = GroupIndex;
		Group.bSkinningTransfer = bSkinningTransfer;
		CopyPhysics(Groom, GroupIndex, Group);
		// groups that never simulate keep their settings only: the solver skips them
		const bool bSimulates = Group.bEnableSimulation && Group.LODSimulation.Contains(true);
		if (!bSimulates)
		{
			continue;
		}
		if (!CopyGuides(Groom, GroupIndex, Group, OutError) || !CopyBinding(Binding, GroupIndex, Target, Out, Group, OutError))
		{
			OutError = Binding->GetPathName() + TEXT(": ") + OutError;
			return false;
		}
	}
	Out->BuildVersion = UMwhHairSimAsset::CurrentBuildVersion;
	Out->MarkPackageDirty();
	// A check of the vertex mapping: the binding's rest positions are the target's vertices seen in the groom's space (where
	// its own head mesh is), so they differ from the target mesh's by a smooth offset, not by scattered ones
	FVector3f MeanOffset = FVector3f::ZeroVector;
	for (const FVector3f& Offset : Target.RestOffsets)
	{
		MeanOffset += Offset / float(FMath::Max(Target.RestOffsets.Num(), 1));
	}
	float MaxOffset = 0.f, MaxResidual = 0.f;
	for (const FVector3f& Offset : Target.RestOffsets)
	{
		MaxOffset = FMath::Max(MaxOffset, Offset.Size());
		MaxResidual = FMath::Max(MaxResidual, (Offset - MeanOffset).Size());
	}
	UE_LOGF(LogMwhHairSimBuild, Display, "MWHHAIR built %ls: tracked=%d bones=%d rest_offset_cm mean=(%.3f,%.3f,%.3f) max=%.3f residual_max=%.3f\n%ls",
		*Out->GetPathName(), Out->TrackedVertices.Num(), Out->BoneNames.Num(), MeanOffset.X, MeanOffset.Y, MeanOffset.Z, MaxOffset, MaxResidual, *Describe(Out));
	return true;
}

UMwhHairSimAsset* FMwhHairSimAssetBuilder::BuildAndSave(UGroomBindingAsset* Binding, const FString& PackagePath, FString& OutError)
{
	UPackage* Package = CreatePackage(*PackagePath);
	Package->FullyLoad();
	const FString Name = FPackageName::GetShortName(PackagePath);
	UMwhHairSimAsset* Asset = FindObject<UMwhHairSimAsset>(Package, *Name);
	const bool bNew = Asset == nullptr;
	if (bNew)
	{
		Asset = NewObject<UMwhHairSimAsset>(Package, *Name, RF_Public | RF_Standalone);
	}
	if (!Build(Binding, Asset, OutError))
	{
		return nullptr;
	}
	if (bNew)
	{
		FAssetRegistryModule::AssetCreated(Asset);
	}
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	Args.SaveFlags = SAVE_NoError;
	const FString File = FPackageName::LongPackageNameToFilename(PackagePath, FPackageName::GetAssetPackageExtension());
	if (!UPackage::SavePackage(Package, Asset, *File, Args))
	{
		OutError = TEXT("cannot save ") + File;
		return nullptr;
	}
	return Asset;
}

bool FMwhHairSimAssetBuilder::GroomSimulates(const UGroomAsset* Groom)
{
	if (!Groom)
	{
		return false;
	}
	// the asset's own rule per group and LOD (UGroomAsset::IsSimulationEnable without its console variables)
	for (int32 Group = 0; Group < Groom->GetNumHairGroups(); ++Group)
	{
		if (!Groom->GetHairGroupsPhysics().IsValidIndex(Group) || !Groom->GetHairGroupsLOD().IsValidIndex(Group))
		{
			continue;
		}
		const bool bEnabled = Groom->GetHairGroupsPhysics()[Group].SolverSettings.EnableSimulation;
		for (const FHairLODSettings& Lod : Groom->GetHairGroupsLOD()[Group].LODs)
		{
			if (Lod.bVisible && (Lod.Simulation == EGroomOverrideType::Enable || (Lod.Simulation == EGroomOverrideType::Auto && bEnabled)))
			{
				return true;
			}
		}
	}
	return false;
}

FString FMwhHairSimAssetBuilder::Describe(const UMwhHairSimAsset* Asset)
{
	FString Text;
	for (const FMwhHairSimGroup& G : Asset->Groups)
	{
		FString Lods;
		for (bool bSim : G.LODSimulation)
		{
			Lods += bSim ? TEXT("1") : TEXT("0");
		}
		Text += FString::Printf(TEXT("  group %d sim=%d solver=%d lods=%s size=%d substeps=%d iterations=%d preload=%.3f gravity=(%.0f,%.0f,%.0f) drag=%.3f ")
			TEXT("bend(solve=%d project=%d damping=%.4f k=%.4f) stretch(solve=%d project=%d damping=%.4f k=%.4f) ")
			TEXT("collision(solve=%d project=%d static=%.3f kinetic=%.3f viscosity=%.3f grid=%d,%d,%d radius=%.3f) ")
			TEXT("strands(density=%.3f smoothing=%.3f thickness=%.4f) guides=%d points=%d triangles=%d samples=%d transfer=%d extra_end=%d\n"),
			G.GroupIndex, G.bEnableSimulation ? 1 : 0, int32(G.Solver), *Lods, G.StrandsSize, G.SubSteps, G.IterationCount, G.GravityPreloading,
			G.GravityVector.X, G.GravityVector.Y, G.GravityVector.Z, G.AirDrag,
			G.bSolveBend ? 1 : 0, G.bProjectBend ? 1 : 0, G.BendDamping, G.BendStiffness,
			G.bSolveStretch ? 1 : 0, G.bProjectStretch ? 1 : 0, G.StretchDamping, G.StretchStiffness,
			G.bSolveCollision ? 1 : 0, G.bProjectCollision ? 1 : 0, G.StaticFriction, G.KineticFriction, G.StrandsViscosity,
			G.GridDimension.X, G.GridDimension.Y, G.GridDimension.Z, G.CollisionRadius,
			G.StrandsDensity, G.StrandsSmoothing, G.StrandsThickness, G.NumCurves, G.NumPoints, G.TriangleVertices.Num(), G.SampleCount,
			G.bSkinningTransfer ? 1 : 0, G.bExtraEndingPoint ? 1 : 0);
	}
	return Text;
}
