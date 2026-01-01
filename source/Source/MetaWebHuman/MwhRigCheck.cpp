#include "MwhRigCheck.h"

#include "DNAReader.h"

// (a named namespace: the module builds as unity files, where two files' unnamed namespaces would meet)
namespace MwhRigCheckImpl
{
	bool AllBelow(TArrayView<const uint16> Indices, int32 Limit)
	{
		for (const uint16 Index : Indices)
		{
			if (int32(Index) >= Limit)
			{
				return false;
			}
		}
		return true;
	}

	bool AllFinite(TArrayView<const float> Values)
	{
		for (const float Value : Values)
		{
			if (!FMath::IsFinite(Value))
			{
				return false;
			}
		}
		return true;
	}

	/** A table's rows in use per LOD: one number for each LOD, none past the table */
	bool LodsFit(TArrayView<const uint16> PerLod, int32 NumLods, int32 NumRows)
	{
		return NumRows == 0 || (PerLod.Num() == NumLods && AllBelow(PerLod, NumRows + 1));
	}

	/** The behaviour's tables; returns the name of the first that does not hold together, empty when all do */
	FString BadTable(const IDNAReader& Dna)
	{
		const int32 NumLods = Dna.GetLODCount();
		const int32 NumJoints = Dna.GetJointCount();
		const int32 NumRaw = Dna.GetRawControlCount();
		// (RigLogic keeps the controls in one row: the raw ones, the correctives, the networks' and the pose solvers')
		const int32 NumControls = NumRaw + Dna.GetPSDCount() + Dna.GetMLControlCount() + Dna.GetRBFPoseControlCount();
		const int32 NumAttributes = NumJoints * 9;
		const int32 NumChannels = Dna.GetBlendShapeChannelCount();
		const int32 NumMaps = Dna.GetAnimatedMapCount();

		for (int32 Joint = 0; Joint < NumJoints; ++Joint)
		{
			if (Dna.GetNeutralJointTranslation(uint16(Joint)).ContainsNaN() || Dna.GetNeutralJointRotation(uint16(Joint)).ContainsNaN())
			{
				return TEXT("joints");
			}
		}

		const int32 NumGui = Dna.GetGUIToRawInputIndices().Num();
		if (!AllBelow(Dna.GetGUIToRawInputIndices(), Dna.GetGUIControlCount()) || !AllBelow(Dna.GetGUIToRawOutputIndices(), NumRaw)
			|| Dna.GetGUIToRawOutputIndices().Num() != NumGui || Dna.GetGUIToRawFromValues().Num() != NumGui || Dna.GetGUIToRawToValues().Num() != NumGui
			|| Dna.GetGUIToRawSlopeValues().Num() != NumGui || Dna.GetGUIToRawCutValues().Num() != NumGui)
		{
			return TEXT("controls");
		}
		const int32 NumPsd = Dna.GetPSDValues().Num();
		// (a row is a corrective's place among the controls, right after the raw ones)
		bool bPsdOk = Dna.GetPSDRowIndices().Num() == NumPsd && Dna.GetPSDColumnIndices().Num() == NumPsd && AllBelow(Dna.GetPSDColumnIndices(), NumControls);
		for (const uint16 Row : Dna.GetPSDRowIndices())
		{
			bPsdOk &= int32(Row) >= NumRaw && int32(Row) < NumRaw + int32(Dna.GetPSDCount());
		}
		if (!bPsdOk)
		{
			return TEXT("correctives");
		}

		for (int32 Group = 0; Group < Dna.GetJointGroupCount(); ++Group)
		{
			const TArrayView<const uint16> Inputs = Dna.GetJointGroupInputIndices(uint16(Group));
			const TArrayView<const uint16> Outputs = Dna.GetJointGroupOutputIndices(uint16(Group));
			const TArrayView<const float> Values = Dna.GetJointGroupValues(uint16(Group));
			if (int64(Values.Num()) != int64(Inputs.Num()) * int64(Outputs.Num()) || !AllBelow(Inputs, NumControls) || !AllBelow(Outputs, NumAttributes)
				|| !AllBelow(Dna.GetJointGroupJointIndices(uint16(Group)), NumJoints) || !LodsFit(Dna.GetJointGroupLODs(uint16(Group)), NumLods, Outputs.Num())
				|| !AllFinite(Values))
			{
				return TEXT("joint groups");
			}
		}
		for (int32 Lod = 0; Lod < NumLods; ++Lod)
		{
			if (!AllBelow(Dna.GetJointVariableAttributeIndices(uint16(Lod)), NumAttributes))
			{
				return TEXT("joint groups");
			}
		}

		const int32 NumShapeRows = Dna.GetBlendShapeChannelOutputIndices().Num();
		if (Dna.GetBlendShapeChannelInputIndices().Num() != NumShapeRows || !AllBelow(Dna.GetBlendShapeChannelInputIndices(), NumControls)
			|| !AllBelow(Dna.GetBlendShapeChannelOutputIndices(), NumChannels) || !LodsFit(Dna.GetBlendShapeChannelLODs(), NumLods, NumShapeRows))
		{
			return TEXT("blend shapes");
		}
		for (int32 Mesh = 0; Mesh < Dna.GetMeshCount(); ++Mesh)
		{
			for (int32 Target = 0; Target < Dna.GetBlendShapeTargetCount(uint16(Mesh)); ++Target)
			{
				if (int32(Dna.GetBlendShapeChannelIndex(uint16(Mesh), uint16(Target))) >= NumChannels)
				{
					return TEXT("blend shapes");
				}
			}
		}
		for (int32 Index = 0; Index < Dna.GetMeshBlendShapeChannelMappingCount(); ++Index)
		{
			const FMeshBlendShapeChannelMapping Mapping = Dna.GetMeshBlendShapeChannelMapping(uint16(Index));
			if (int32(Mapping.MeshIndex) >= int32(Dna.GetMeshCount()) || int32(Mapping.BlendShapeChannelIndex) >= NumChannels)
			{
				return TEXT("blend shapes");
			}
		}

		const int32 NumMapRows = Dna.GetAnimatedMapOutputIndices().Num();
		if (Dna.GetAnimatedMapInputIndices().Num() != NumMapRows || Dna.GetAnimatedMapFromValues().Num() != NumMapRows || Dna.GetAnimatedMapToValues().Num() != NumMapRows
			|| Dna.GetAnimatedMapSlopeValues().Num() != NumMapRows || Dna.GetAnimatedMapCutValues().Num() != NumMapRows
			|| !AllBelow(Dna.GetAnimatedMapInputIndices(), NumControls) || !AllBelow(Dna.GetAnimatedMapOutputIndices(), NumMaps)
			|| !LodsFit(Dna.GetAnimatedMapLODs(), NumLods, NumMapRows))
		{
			return TEXT("wrinkle maps");
		}

		for (int32 Net = 0; Net < Dna.GetNeuralNetworkCount(); ++Net)
		{
			const TArrayView<const uint16> Outputs = Dna.GetNeuralNetworkOutputIndices(uint16(Net));
			int64 Width = Dna.GetNeuralNetworkInputIndices(uint16(Net)).Num();
			bool bOk = AllBelow(Dna.GetNeuralNetworkInputIndices(uint16(Net)), NumControls) && AllBelow(Outputs, NumControls);
			for (int32 Layer = 0; Layer < Dna.GetNeuralNetworkLayerCount(uint16(Net)) && bOk; ++Layer)
			{
				const int64 Next = Dna.GetNeuralNetworkLayerBiases(uint16(Net), uint16(Layer)).Num();
				bOk = int64(Dna.GetNeuralNetworkLayerWeights(uint16(Net), uint16(Layer)).Num()) == Width * Next;
				Width = Next;
			}
			if (!bOk || Width != int64(Outputs.Num()))
			{
				return TEXT("networks");
			}
		}

		const int32 NumPoses = Dna.GetRBFPoseCount();
		for (int32 Solver = 0; Solver < Dna.GetRBFSolverCount(); ++Solver)
		{
			const TArrayView<const uint16> Inputs = Dna.GetRBFSolverRawControlIndices(uint16(Solver));
			const TArrayView<const uint16> Poses = Dna.GetRBFSolverPoseIndices(uint16(Solver));
			if (!AllBelow(Inputs, NumControls) || !AllBelow(Poses, NumPoses)
				|| int64(Dna.GetRBFSolverRawControlValues(uint16(Solver)).Num()) != int64(Inputs.Num()) * int64(Poses.Num()))
			{
				return TEXT("pose solvers");
			}
		}
		for (int32 Pose = 0; Pose < NumPoses; ++Pose)
		{
			if (!AllBelow(Dna.GetRBFPoseJointOutputIndices(uint16(Pose)), NumAttributes) || !AllBelow(Dna.GetRBFPoseInputControlIndices(uint16(Pose)), NumControls)
				|| !AllBelow(Dna.GetRBFPoseOutputControlIndices(uint16(Pose)), NumControls)
				|| Dna.GetRBFPoseOutputControlWeights(uint16(Pose)).Num() != Dna.GetRBFPoseOutputControlIndices(uint16(Pose)).Num())
			{
				return TEXT("pose solvers");
			}
		}
		for (int32 Lod = 0; Lod < NumLods; ++Lod)
		{
			if (!AllBelow(Dna.GetRBFSolverIndicesForLOD(uint16(Lod)), Dna.GetRBFSolverCount()) || !AllBelow(Dna.GetNeuralNetworkIndicesForLOD(uint16(Lod)), Dna.GetNeuralNetworkCount()))
			{
				return TEXT("pose solvers");
			}
		}

		for (int32 Twist = 0; Twist < Dna.GetTwistCount(); ++Twist)
		{
			if (!AllBelow(Dna.GetTwistInputControlIndices(uint16(Twist)), NumControls) || !AllBelow(Dna.GetTwistOutputJointIndices(uint16(Twist)), NumJoints)
				|| Dna.GetTwistBlendWeights(uint16(Twist)).Num() != Dna.GetTwistOutputJointIndices(uint16(Twist)).Num())
			{
				return TEXT("twist joints");
			}
		}
		for (int32 Swing = 0; Swing < Dna.GetSwingCount(); ++Swing)
		{
			if (!AllBelow(Dna.GetSwingInputControlIndices(uint16(Swing)), NumControls) || !AllBelow(Dna.GetSwingOutputJointIndices(uint16(Swing)), NumJoints)
				|| Dna.GetSwingBlendWeights(uint16(Swing)).Num() != Dna.GetSwingOutputJointIndices(uint16(Swing)).Num())
			{
				return TEXT("twist joints");
			}
		}
		return FString();
	}

	/** The meshes' own tables: the LODs' lists, the skin weights' joints, the blend shapes' vertices (the body's reader fills a matrix with them as they are);
	 *  returns what does not hold together, empty when all does */
	FString BadMesh(const IDNAReader& Dna, const IDNAReader& Archetype)
	{
		const int32 NumMeshes = Dna.GetMeshCount();
		const int32 NumJoints = Dna.GetJointCount();
		for (int32 Lod = 0; Lod < int32(Dna.GetLODCount()); ++Lod)
		{
			const TArrayView<const uint16> InLod = Dna.GetMeshIndicesForLOD(uint16(Lod));
			if (!AllBelow(InLod, NumMeshes) || (InLod.IsEmpty() && !Archetype.GetMeshIndicesForLOD(uint16(Lod)).IsEmpty()))
			{
				return TEXT("LODs");
			}
		}
		for (int32 Mesh = 0; Mesh < NumMeshes; ++Mesh)
		{
			const uint32 NumVertices = Dna.GetVertexPositionCount(uint16(Mesh));
			const uint32 NumWeighted = Dna.GetSkinWeightsCount(uint16(Mesh));
			for (uint32 Vertex = 0; Vertex < NumWeighted; ++Vertex)
			{
				const TArrayView<const uint16> Joints = Dna.GetSkinWeightsJointIndices(uint16(Mesh), Vertex);
				if (Joints.Num() < Dna.GetSkinWeightsValues(uint16(Mesh), Vertex).Num() || !AllBelow(Joints, NumJoints))
				{
					return TEXT("skin weights");
				}
			}
			for (int32 Target = 0; Target < int32(Dna.GetBlendShapeTargetCount(uint16(Mesh))); ++Target)
			{
				for (const uint32 Vertex : Dna.GetBlendShapeTargetVertexIndices(uint16(Mesh), uint16(Target)))
				{
					if (Vertex >= NumVertices)
					{
						return TEXT("blend shapes");
					}
				}
			}
		}
		return FString();
	}

	int32 FindJoint(const IDNAReader& Dna, const TCHAR* Name)
	{
		for (int32 Joint = 0; Joint < Dna.GetJointCount(); ++Joint)
		{
			if (Dna.GetJointName(uint16(Joint)) == Name)
			{
				return Joint;
			}
		}
		return INDEX_NONE;
	}
}

bool MwhRigCheck::Fits(const IDNAReader& Dna, const IDNAReader& Archetype, const TCHAR* Part, FString& OutWhy)
{
	const TCHAR* Advice = TEXT("Turn Import Whole Rig off to take its shape alone.");
	const int32 NumJoints = Dna.GetJointCount();
	if (NumJoints != int32(Archetype.GetJointCount()))
	{
		OutWhy = FString::Printf(TEXT("The %s's rig has %d joints, a MetaHuman's has %d. %s"), Part, NumJoints, int32(Archetype.GetJointCount()), Advice);
		return false;
	}
	for (int32 Joint = 0; Joint < NumJoints; ++Joint)
	{
		if (Dna.GetJointName(uint16(Joint)) != Archetype.GetJointName(uint16(Joint)) || Dna.GetJointParentIndex(uint16(Joint)) != Archetype.GetJointParentIndex(uint16(Joint)))
		{
			OutWhy = FString::Printf(TEXT("The %s's joints are not a MetaHuman's: %s is missing or stands elsewhere. %s"), Part, *Archetype.GetJointName(uint16(Joint)), Advice);
			return false;
		}
	}
	const int32 NumMeshes = Dna.GetMeshCount();
	if (NumMeshes != int32(Archetype.GetMeshCount()) || Dna.GetLODCount() != Archetype.GetLODCount())
	{
		OutWhy = FString::Printf(TEXT("The %s has %d meshes in %d LODs, a MetaHuman's has %d in %d. %s"), Part, NumMeshes, int32(Dna.GetLODCount()), int32(Archetype.GetMeshCount()),
			int32(Archetype.GetLODCount()), Advice);
		return false;
	}
	for (int32 Mesh = 0; Mesh < NumMeshes; ++Mesh)
	{
		if (Dna.GetVertexPositionCount(uint16(Mesh)) != Archetype.GetVertexPositionCount(uint16(Mesh)))
		{
			OutWhy = FString::Printf(TEXT("The %s's mesh %s has %d vertices, a MetaHuman's has %d. %s"), Part, *Archetype.GetMeshName(uint16(Mesh)), int32(Dna.GetVertexPositionCount(uint16(Mesh))),
				int32(Archetype.GetVertexPositionCount(uint16(Mesh))), Advice);
			return false;
		}
	}
	FString Bad = MwhRigCheckImpl::BadTable(Dna);
	if (Bad.IsEmpty())
	{
		Bad = MwhRigCheckImpl::BadMesh(Dna, Archetype);
	}
	if (!Bad.IsEmpty())
	{
		OutWhy = FString::Printf(TEXT("The %s's rig is damaged (its %s do not hold together). %s"), Part, *Bad, Advice);
		return false;
	}
	return true;
}

bool MwhRigCheck::JointPlace(const IDNAReader& Dna, const TCHAR* Joint, FVector& OutPlace)
{
	int32 At = MwhRigCheckImpl::FindJoint(Dna, Joint);
	if (At == INDEX_NONE)
	{
		return false;
	}
	FVector Place = Dna.GetNeutralJointTranslation(uint16(At));
	// (as many steps as there are joints at most: the parents of a damaged file may go round in a circle)
	for (int32 Step = 0; Step < Dna.GetJointCount(); ++Step)
	{
		const int32 Parent = Dna.GetJointParentIndex(uint16(At));
		if (Parent == At || Parent >= int32(Dna.GetJointCount()))
		{
			break;
		}
		const FVector R = Dna.GetNeutralJointRotation(uint16(Parent));
		Place = FTransform(FRotator(R.X, R.Y, R.Z), Dna.GetNeutralJointTranslation(uint16(Parent))).TransformPosition(Place);
		At = Parent;
	}
	OutPlace = Place;
	return !Place.ContainsNaN();
}
