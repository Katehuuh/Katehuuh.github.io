#include "MwhRigTools.h"

#include "DNAReader.h"
#include "DNAUtils.h"
#include "HAL/FileManager.h"
#include "Misc/Crc.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhDnaIO.h"

namespace
{
	/** An array's CRC, going on from Seed (the CRC of the arrays before it) */
	template<typename T>
	uint32 Crc(TArrayView<const T> View, uint32 Seed = 0)
	{
		return View.Num() ? FCrc::MemCrc32(View.GetData(), View.Num() * sizeof(T), Seed) : Seed;
	}
}

TSharedPtr<IDNAReader> MwhRigTools::ReadAll(const FString& Path)
{
	if (Path.StartsWith(TEXT("legacy:")))
	{
		TArray<uint8> Bytes;
		return FFileHelper::LoadFileToArray(Bytes, *Path.Mid(7)) ? MwhDna::ReadSource(Bytes, /*bGeometryOnly*/ false) : nullptr;
	}
	return ReadDNAFromFile(Path, EDNADataLayer::All);
}

bool MwhRigTools::DumpJointValues(const IDNAReader& Dna, const FString& Path)
{
	TArray<float> All;
	for (uint16 Group = 0; Group < Dna.GetJointGroupCount(); ++Group)
	{
		const TArrayView<const float> V = Dna.GetJointGroupValues(Group);
		All.Append(V.GetData(), V.Num());
	}
	IFileManager::Get().MakeDirectory(*FPaths::GetPath(Path), true);
	return FFileHelper::SaveArrayToFile(TArrayView<const uint8>(reinterpret_cast<const uint8*>(All.GetData()), int64(All.Num()) * sizeof(float)), *Path);
}

TArray<FString> MwhRigTools::DescribeDna(const IDNAReader& Dna)
{
	TArray<FString> Lines;
	Lines.Add(FString::Printf(TEXT("lods=%d joints=%d meshes=%d raw_controls=%d blend_shape_channels=%d animated_maps=%d psds=%d joint_groups=%d ml_controls=%d nets=%d rbf_poses=%d rbf_solvers=%d"),
		Dna.GetLODCount(), Dna.GetJointCount(), Dna.GetMeshCount(), Dna.GetRawControlCount(), Dna.GetBlendShapeChannelCount(), Dna.GetAnimatedMapCount(),
		Dna.GetPSDCount(), Dna.GetJointGroupCount(), Dna.GetMLControlCount(), Dna.GetNeuralNetworkCount(), Dna.GetRBFPoseCount(), Dna.GetRBFSolverCount()));

	// the joint behaviour: the values of every group, and the groups' layout
	uint64 Values = 0;
	uint32 ValuesCrc = 0, LayoutCrc = 0;
	for (uint16 Group = 0; Group < Dna.GetJointGroupCount(); ++Group)
	{
		const TArrayView<const float> V = Dna.GetJointGroupValues(Group);
		Values += V.Num();
		ValuesCrc = Crc(V, ValuesCrc);
		LayoutCrc = Crc(Dna.GetJointGroupInputIndices(Group), LayoutCrc);
		LayoutCrc = Crc(Dna.GetJointGroupOutputIndices(Group), LayoutCrc);
		LayoutCrc = Crc(Dna.GetJointGroupJointIndices(Group), LayoutCrc);
	}
	Lines.Add(FString::Printf(TEXT("joint_group_values=%llu crc=%08x layout_crc=%08x"), Values, ValuesCrc, LayoutCrc));

	// the blend shapes' and the correctives' tables (the same for every face made from one archetype?)
	Lines.Add(FString::Printf(TEXT("bs_tables crc: in=%08x out=%08x lods=%08x | psd rows=%08x cols=%08x vals=%08x | maps in=%08x out=%08x from=%08x to=%08x slope=%08x cut=%08x | gui2raw in=%08x out=%08x from=%08x to=%08x"),
		Crc(Dna.GetBlendShapeChannelInputIndices()), Crc(Dna.GetBlendShapeChannelOutputIndices()), Crc(Dna.GetBlendShapeChannelLODs()),
		Crc(Dna.GetPSDRowIndices()), Crc(Dna.GetPSDColumnIndices()), Crc(Dna.GetPSDValues()),
		Crc(Dna.GetAnimatedMapInputIndices()), Crc(Dna.GetAnimatedMapOutputIndices()), Crc(Dna.GetAnimatedMapFromValues()), Crc(Dna.GetAnimatedMapToValues()),
		Crc(Dna.GetAnimatedMapSlopeValues()), Crc(Dna.GetAnimatedMapCutValues()),
		Crc(Dna.GetGUIToRawInputIndices()), Crc(Dna.GetGUIToRawOutputIndices()), Crc(Dna.GetGUIToRawFromValues()), Crc(Dna.GetGUIToRawToValues())));

	uint32 NeutralCrc = 0;
	for (uint16 Joint = 0; Joint < Dna.GetJointCount(); ++Joint)
	{
		const FVector T = Dna.GetNeutralJointTranslation(Joint), R = Dna.GetNeutralJointRotation(Joint);
		const double Both[6] = { T.X, T.Y, T.Z, R.X, R.Y, R.Z };
		NeutralCrc = FCrc::MemCrc32(Both, sizeof(Both), NeutralCrc);
	}
	uint32 NetCrc = 0;
	for (uint16 Net = 0; Net < Dna.GetNeuralNetworkCount(); ++Net)
	{
		for (uint16 Layer = 0; Layer < Dna.GetNeuralNetworkLayerCount(Net); ++Layer)
		{
			NetCrc = Crc(Dna.GetNeuralNetworkLayerWeights(Net, Layer), NetCrc);
		}
	}
	Lines.Add(FString::Printf(TEXT("neutral_joints_crc=%08x neural_weights_crc=%08x"), NeutralCrc, NetCrc));

	// the geometry: per LOD the meshes, their vertices, the blend shape targets and their deltas
	for (uint16 Lod = 0; Lod < Dna.GetLODCount(); ++Lod)
	{
		uint64 Targets = 0, Deltas = 0;
		FString PerMesh;
		for (const uint16 Mesh : Dna.GetMeshIndicesForLOD(Lod))
		{
			uint64 MeshDeltas = 0;
			const uint16 Count = Dna.GetBlendShapeTargetCount(Mesh);
			for (uint16 Target = 0; Target < Count; ++Target)
			{
				MeshDeltas += Dna.GetBlendShapeTargetDeltaCount(Mesh, Target);
			}
			Targets += Count;
			Deltas += MeshDeltas;
			if (Count > 0 || Lod == 0)
			{
				PerMesh += FString::Printf(TEXT(" %s[v=%u t=%d d=%llu]"), *Dna.GetMeshName(Mesh), Dna.GetVertexPositionCount(Mesh), Count, MeshDeltas);
			}
		}
		Lines.Add(FString::Printf(TEXT("lod%d: meshes=%d blend_shape_targets=%llu deltas=%llu%s"), Lod, Dna.GetMeshIndicesForLOD(Lod).Num(), Targets, Deltas, *PerMesh));
	}
	return Lines;
}
