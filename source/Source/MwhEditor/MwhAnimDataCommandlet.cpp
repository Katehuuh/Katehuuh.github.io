#include "MwhAnimDataCommandlet.h"

#include "AnimGraphNode_Base.h"
#include "AnimationUtils.h"
#include "EditorAssetLibrary.h"
#include "MwhAnimTypes.h"
#include "UObject/SoftObjectPtr.h"
#include "Animation/AnimBlueprint.h"
#include "Animation/AnimData/IAnimationDataModel.h"
#include "Animation/AnimSequence.h"
#include "Animation/Skeleton.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Components/LightComponent.h"
#include "Components/RectLightComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DNAReader.h"
#include "DNAUtils.h"
#include "Dom/JsonObject.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "Engine/DataTable.h"
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureCube.h"
#include "ImageCore.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "Materials/MaterialInterface.h"
#include "MetaHumanCharacterEditorSubsystem.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "MwhEditorUtils.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Rendering/SkeletalMeshModel.h"
#include "SkelMeshDNAUtils.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhAnimData, Log, All);

namespace
{
	using MwhEditor::ObjectPath;
	using MwhEditor::ParamOr;
	using MwhEditor::Str;

	FString Clip(const FString& S, int32 Max)
	{
		return S.Len() <= Max ? S : S.Left(Max) + FString::Printf(TEXT("...(%d chars)"), S.Len());
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Animation blueprints: every graph, every node, its links and its runtime node's settings
	// -----------------------------------------------------------------------------------------------------------------

	TSharedRef<FJsonObject> InspectAnimBlueprint(const FString& Path)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		UAnimBlueprint* Blueprint = LoadObject<UAnimBlueprint>(nullptr, *ObjectPath(Path));
		if (!Blueprint)
		{
			Out->SetStringField(TEXT("error"), TEXT("cannot load"));
			return Out;
		}
		Out->SetStringField(TEXT("skeleton"), Blueprint->TargetSkeleton ? Blueprint->TargetSkeleton->GetPathName() : TEXT(""));
		Out->SetStringField(TEXT("parent"), Blueprint->ParentClass ? Blueprint->ParentClass->GetPathName() : TEXT(""));
		TArray<UEdGraph*> Graphs;
		Blueprint->GetAllGraphs(Graphs);
		TArray<TSharedPtr<FJsonValue>> GraphJson;
		for (UEdGraph* Graph : Graphs)
		{
			TSharedRef<FJsonObject> G = MakeShared<FJsonObject>();
			G->SetStringField(TEXT("name"), Graph->GetName());
			TArray<TSharedPtr<FJsonValue>> Nodes;
			for (UEdGraphNode* Node : Graph->Nodes)
			{
				if (!Node)
				{
					continue;
				}
				TSharedRef<FJsonObject> N = MakeShared<FJsonObject>();
				N->SetStringField(TEXT("id"), Node->GetName());
				N->SetStringField(TEXT("class"), Node->GetClass()->GetName());
				N->SetStringField(TEXT("title"), Node->GetNodeTitle(ENodeTitleType::FullTitle).ToString().Replace(TEXT("\n"), TEXT(" | ")));
				if (!Node->NodeComment.IsEmpty())
				{
					N->SetStringField(TEXT("comment"), Node->NodeComment);
				}
				TArray<TSharedPtr<FJsonValue>> Pins;
				for (const UEdGraphPin* Pin : Node->Pins)
				{
					if (!Pin || Pin->bHidden)
					{
						continue;
					}
					FString Line = FString::Printf(TEXT("%s %s"), Pin->Direction == EGPD_Input ? TEXT("in") : TEXT("out"), *Pin->PinName.ToString());
					if (!Pin->DefaultValue.IsEmpty())
					{
						Line += TEXT(" = ") + Clip(Pin->DefaultValue, 200);
					}
					if (Pin->DefaultObject)
					{
						Line += TEXT(" = ") + Pin->DefaultObject->GetPathName();
					}
					for (const UEdGraphPin* Linked : Pin->LinkedTo)
					{
						if (Linked && Linked->GetOwningNode())
						{
							Line += FString::Printf(TEXT(" -> %s.%s"), *Linked->GetOwningNode()->GetName(), *Linked->PinName.ToString());
						}
					}
					if (!Pin->LinkedTo.IsEmpty() || !Pin->DefaultValue.IsEmpty() || Pin->DefaultObject)
					{
						Pins.Add(Str(Line));
					}
				}
				N->SetArrayField(TEXT("pins"), Pins);
				if (UAnimGraphNode_Base* AnimNode = Cast<UAnimGraphNode_Base>(Node))
				{
					if (FStructProperty* Property = AnimNode->GetFNodeProperty())
					{
						N->SetStringField(TEXT("runtime_node"), Property->Struct->GetName());
						FString Text;
						Property->ExportTextItem_Direct(Text, Property->ContainerPtrToValuePtr<void>(AnimNode), nullptr, nullptr, PPF_None);
						N->SetStringField(TEXT("settings"), Clip(Text, 2500));
					}
				}
				Nodes.Add(MakeShared<FJsonValueObject>(N));
			}
			G->SetArrayField(TEXT("nodes"), Nodes);
			GraphJson.Add(MakeShared<FJsonValueObject>(G));
		}
		Out->SetArrayField(TEXT("graphs"), GraphJson);
		return Out;
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Clips
	// -----------------------------------------------------------------------------------------------------------------

	TSharedRef<FJsonObject> InspectSequence(UAnimSequence* Sequence)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		Out->SetStringField(TEXT("path"), Sequence->GetOutermost()->GetName());
		Out->SetStringField(TEXT("skeleton"), Sequence->GetSkeleton() ? Sequence->GetSkeleton()->GetPathName() : TEXT(""));
		const IAnimationDataModel* Model = Sequence->GetDataModel();
		if (!Model)
		{
			Out->SetStringField(TEXT("error"), TEXT("no data model"));
			return Out;
		}
		Out->SetNumberField(TEXT("seconds"), Model->GetPlayLength());
		Out->SetNumberField(TEXT("frames"), Model->GetNumberOfFrames());
		Out->SetStringField(TEXT("frame_rate"), Model->GetFrameRate().ToPrettyText().ToString());
		TArray<FName> Bones;
		Model->GetBoneTrackNames(Bones);
		Out->SetNumberField(TEXT("bone_tracks"), Bones.Num());
		int32 Facial = 0;
		TArray<FString> BodyBones;
		for (const FName& Bone : Bones)
		{
			if (Bone.ToString().StartsWith(TEXT("FACIAL_")))
			{
				++Facial;
			}
			else
			{
				BodyBones.Add(Bone.ToString());
			}
		}
		Out->SetNumberField(TEXT("facial_bone_tracks"), Facial);
		Out->SetStringField(TEXT("other_bone_tracks"), Clip(FString::Join(BodyBones, TEXT(",")), 3000));
		const TArray<FFloatCurve>& Curves = Model->GetFloatCurves();
		Out->SetNumberField(TEXT("float_curves"), Curves.Num());
		TMap<FString, int32> Prefixes;
		TArray<FString> Others;
		int32 MaxKeys = 0;
		for (const FFloatCurve& Curve : Curves)
		{
			const FString Name = Curve.GetName().ToString();
			FString Prefix;
			int32 Underscore = INDEX_NONE;
			if (Name.StartsWith(TEXT("CTRL_expressions_")))
			{
				Prefix = TEXT("CTRL_expressions_");
			}
			else if (Name.FindChar(TCHAR('_'), Underscore))
			{
				Prefix = Name.Left(Underscore + 1);
			}
			else
			{
				Prefix = Name;
			}
			Prefixes.FindOrAdd(Prefix)++;
			if (!Name.StartsWith(TEXT("CTRL_expressions_")))
			{
				Others.Add(Name);
			}
			MaxKeys = FMath::Max(MaxKeys, Curve.FloatCurve.GetNumKeys());
		}
		TSharedRef<FJsonObject> P = MakeShared<FJsonObject>();
		for (const TPair<FString, int32>& Pair : Prefixes)
		{
			P->SetNumberField(Pair.Key, Pair.Value);
		}
		Out->SetObjectField(TEXT("curve_prefixes"), P);
		Out->SetStringField(TEXT("non_expression_curves"), Clip(FString::Join(Others, TEXT(",")), 4000));
		Out->SetNumberField(TEXT("curve_max_keys"), MaxKeys);
		Out->SetNumberField(TEXT("file_bytes"), double(IFileManager::Get().FileSize(*FPackageName::LongPackageNameToFilename(
			Sequence->GetOutermost()->GetName(), FPackageName::GetAssetPackageExtension()))));
		return Out;
	}

	// -----------------------------------------------------------------------------------------------------------------
	// DNAs
	// -----------------------------------------------------------------------------------------------------------------

	FString CoordinateText(const IDNAReader& R)
	{
		const FCoordinateSystem C = R.GetCoordinateSystem();
		return FString::Printf(TEXT("x%d y%d z%d seq%d legacy_wrapped=%d"), int32(C.XAxis), int32(C.YAxis), int32(C.ZAxis),
			int32(R.GetRotationSequence()), R.IsLegacyWrapped() ? 1 : 0);
	}

	TSharedRef<FJsonObject> InspectDna(const TSharedPtr<IDNAReader>& Reader)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		if (!Reader.IsValid())
		{
			Out->SetStringField(TEXT("error"), TEXT("no reader"));
			return Out;
		}
		const IDNAReader& R = *Reader;
		Out->SetStringField(TEXT("coordinates"), CoordinateText(R));
		Out->SetNumberField(TEXT("lods"), R.GetLODCount());
		Out->SetNumberField(TEXT("joints"), R.GetJointCount());
		Out->SetNumberField(TEXT("gui_controls"), R.GetGUIControlCount());
		Out->SetNumberField(TEXT("raw_controls"), R.GetRawControlCount());
		int32 DriverAttributes = 0;
		TArray<FString> FirstControls;
		for (uint16 I = 0; I < R.GetRawControlCount(); ++I)
		{
			const FString Name = R.GetRawControlName(I);
			DriverAttributes += Name.EndsWith(TEXT(".qx")) || Name.EndsWith(TEXT(".qy")) || Name.EndsWith(TEXT(".qz")) || Name.EndsWith(TEXT(".qw")) ? 1 : 0;
			if (FirstControls.Num() < 12)
			{
				FirstControls.Add(Name);
			}
		}
		Out->SetNumberField(TEXT("raw_controls_driver_joint_attributes"), DriverAttributes);
		Out->SetStringField(TEXT("raw_controls_first"), FString::Join(FirstControls, TEXT(",")));
		Out->SetNumberField(TEXT("psd"), R.GetPSDCount());
		Out->SetNumberField(TEXT("joint_rows"), R.GetJointRowCount());
		Out->SetNumberField(TEXT("joint_cols"), R.GetJointColumnCount());
		Out->SetNumberField(TEXT("joint_groups"), R.GetJointGroupCount());
		int64 Values = 0;
		TSet<uint16> VariableJoints;
		for (uint16 G = 0; G < R.GetJointGroupCount(); ++G)
		{
			Values += R.GetJointGroupValues(G).Num();
			for (uint16 J : R.GetJointGroupJointIndices(G))
			{
				VariableJoints.Add(J);
			}
		}
		Out->SetNumberField(TEXT("joint_group_values"), double(Values));
		TArray<FString> VariableNames;
		for (uint16 J : VariableJoints)
		{
			VariableNames.Add(R.GetJointName(J));
		}
		VariableNames.Sort();
		Out->SetNumberField(TEXT("variable_joints"), VariableJoints.Num());
		Out->SetStringField(TEXT("variable_joint_names"), Clip(FString::Join(VariableNames, TEXT(",")), 6000));
		Out->SetNumberField(TEXT("blend_shape_channels"), R.GetBlendShapeChannelCount());
		Out->SetNumberField(TEXT("animated_maps"), R.GetAnimatedMapCount());
		Out->SetNumberField(TEXT("rbf_solvers"), R.GetRBFSolverCount());
		Out->SetNumberField(TEXT("rbf_poses"), R.GetRBFPoseCount());
		Out->SetNumberField(TEXT("rbf_pose_controls"), R.GetRBFPoseControlCount());
		TArray<FString> Solvers;
		for (uint16 S = 0; S < R.GetRBFSolverCount() && Solvers.Num() < 60; ++S)
		{
			TArray<FString> Inputs;
			for (uint16 C : R.GetRBFSolverRawControlIndices(S))
			{
				Inputs.Add(R.GetRawControlName(C));
			}
			Solvers.Add(FString::Printf(TEXT("%s[%s poses=%d]"), *R.GetRBFSolverName(S), *FString::Join(Inputs, TEXT(" ")), R.GetRBFSolverPoseIndices(S).Num()));
		}
		Out->SetStringField(TEXT("rbf_solver_list"), Clip(FString::Join(Solvers, TEXT("; ")), 8000));
		Out->SetNumberField(TEXT("twists"), R.GetTwistCount());
		Out->SetNumberField(TEXT("swings"), R.GetSwingCount());
		Out->SetNumberField(TEXT("ml_controls"), R.GetMLControlCount());
		Out->SetNumberField(TEXT("meshes"), R.GetMeshCount());
		TArray<FString> Meshes;
		for (uint16 M = 0; M < R.GetMeshCount(); ++M)
		{
			Meshes.Add(FString::Printf(TEXT("%s:%u"), *R.GetMeshName(M), R.GetVertexPositionCount(M)));
		}
		Out->SetStringField(TEXT("mesh_list"), Clip(FString::Join(Meshes, TEXT(",")), 3000));
		return Out;
	}

	/** How far two DNAs of the same rig are apart, layer by layer */
	TSharedRef<FJsonObject> CompareDna(const IDNAReader& A, const IDNAReader& B)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		if (A.GetJointCount() != B.GetJointCount() || A.GetMeshCount() != B.GetMeshCount())
		{
			Out->SetStringField(TEXT("error"), FString::Printf(TEXT("joints %d/%d meshes %d/%d"), A.GetJointCount(), B.GetJointCount(), A.GetMeshCount(), B.GetMeshCount()));
			return Out;
		}
		double MaxT = 0.0, MaxR = 0.0;
		for (uint16 J = 0; J < A.GetJointCount(); ++J)
		{
			MaxT = FMath::Max(MaxT, (A.GetNeutralJointTranslation(J) - B.GetNeutralJointTranslation(J)).GetAbsMax());
			MaxR = FMath::Max(MaxR, (A.GetNeutralJointRotation(J) - B.GetNeutralJointRotation(J)).GetAbsMax());
		}
		Out->SetNumberField(TEXT("neutral_t_max"), MaxT);
		Out->SetNumberField(TEXT("neutral_r_max"), MaxR);
		double MaxV = 0.0;
		int32 VertexMismatch = 0;
		double MaxW = 0.0;
		int32 WeightMismatch = 0;
		for (uint16 M = 0; M < A.GetMeshCount(); ++M)
		{
			if (A.GetVertexPositionCount(M) != B.GetVertexPositionCount(M))
			{
				++VertexMismatch;
				continue;
			}
			for (uint32 V = 0; V < A.GetVertexPositionCount(M); ++V)
			{
				MaxV = FMath::Max(MaxV, (A.GetVertexPosition(M, V) - B.GetVertexPosition(M, V)).GetAbsMax());
			}
			const uint32 Weights = FMath::Min(A.GetSkinWeightsCount(M), B.GetSkinWeightsCount(M));
			for (uint32 V = 0; V < Weights; ++V)
			{
				const TArrayView<const float> WA = A.GetSkinWeightsValues(M, V);
				const TArrayView<const float> WB = B.GetSkinWeightsValues(M, V);
				const TArrayView<const uint16> JA = A.GetSkinWeightsJointIndices(M, V);
				const TArrayView<const uint16> JB = B.GetSkinWeightsJointIndices(M, V);
				if (WA.Num() != WB.Num() || FMemory::Memcmp(JA.GetData(), JB.GetData(), JA.Num() * sizeof(uint16)) != 0)
				{
					++WeightMismatch;
					continue;
				}
				for (int32 I = 0; I < WA.Num(); ++I)
				{
					MaxW = FMath::Max(MaxW, double(FMath::Abs(WA[I] - WB[I])));
				}
			}
		}
		Out->SetNumberField(TEXT("vertex_max"), MaxV);
		Out->SetNumberField(TEXT("meshes_with_other_vertex_count"), VertexMismatch);
		Out->SetNumberField(TEXT("skin_weight_max"), MaxW);
		Out->SetNumberField(TEXT("skin_weight_vertices_other_joints"), WeightMismatch);
		Out->SetNumberField(TEXT("joint_groups"), double(A.GetJointGroupCount()) * 1000 + B.GetJointGroupCount());
		double MaxJ = 0.0;
		bool bSameLayout = A.GetJointGroupCount() == B.GetJointGroupCount();
		for (uint16 G = 0; bSameLayout && G < A.GetJointGroupCount(); ++G)
		{
			const TArrayView<const float> VA = A.GetJointGroupValues(G);
			const TArrayView<const float> VB = B.GetJointGroupValues(G);
			if (VA.Num() != VB.Num())
			{
				bSameLayout = false;
				break;
			}
			for (int32 I = 0; I < VA.Num(); ++I)
			{
				MaxJ = FMath::Max(MaxJ, double(FMath::Abs(VA[I] - VB[I])));
			}
		}
		Out->SetBoolField(TEXT("joint_group_layout_same"), bSameLayout);
		Out->SetNumberField(TEXT("joint_group_value_max"), MaxJ);
		const TArrayView<const float> PA = A.GetPSDValues();
		const TArrayView<const float> PB = B.GetPSDValues();
		Out->SetBoolField(TEXT("psd_same"), PA.Num() == PB.Num() && FMemory::Memcmp(PA.GetData(), PB.GetData(), PA.Num() * sizeof(float)) == 0);
		Out->SetNumberField(TEXT("rbf_solvers"), double(A.GetRBFSolverCount()) * 1000 + B.GetRBFSolverCount());
		Out->SetNumberField(TEXT("blend_shapes"), double(A.GetBlendShapeChannelCount()) * 1000 + B.GetBlendShapeChannelCount());
		Out->SetNumberField(TEXT("animated_maps"), double(A.GetAnimatedMapCount()) * 1000 + B.GetAnimatedMapCount());

		// every other behaviour layer, array by array (the names of those that differ)
		TArray<FString> Differ;
		auto Same = [&Differ](const TCHAR* Name, auto VA, auto VB)
		{
			if (VA.Num() != VB.Num() || (VA.Num() > 0 && FMemory::Memcmp(VA.GetData(), VB.GetData(), VA.Num() * sizeof(VA[0])) != 0))
			{
				Differ.Add(FString::Printf(TEXT("%s(%d/%d)"), Name, VA.Num(), VB.Num()));
			}
		};
		Same(TEXT("gui2raw_in"), A.GetGUIToRawInputIndices(), B.GetGUIToRawInputIndices());
		Same(TEXT("gui2raw_out"), A.GetGUIToRawOutputIndices(), B.GetGUIToRawOutputIndices());
		Same(TEXT("gui2raw_from"), A.GetGUIToRawFromValues(), B.GetGUIToRawFromValues());
		Same(TEXT("gui2raw_to"), A.GetGUIToRawToValues(), B.GetGUIToRawToValues());
		Same(TEXT("gui2raw_slope"), A.GetGUIToRawSlopeValues(), B.GetGUIToRawSlopeValues());
		Same(TEXT("gui2raw_cut"), A.GetGUIToRawCutValues(), B.GetGUIToRawCutValues());
		Same(TEXT("psd_rows"), A.GetPSDRowIndices(), B.GetPSDRowIndices());
		Same(TEXT("psd_cols"), A.GetPSDColumnIndices(), B.GetPSDColumnIndices());
		Same(TEXT("am_lods"), A.GetAnimatedMapLODs(), B.GetAnimatedMapLODs());
		Same(TEXT("am_in"), A.GetAnimatedMapInputIndices(), B.GetAnimatedMapInputIndices());
		Same(TEXT("am_out"), A.GetAnimatedMapOutputIndices(), B.GetAnimatedMapOutputIndices());
		Same(TEXT("am_from"), A.GetAnimatedMapFromValues(), B.GetAnimatedMapFromValues());
		Same(TEXT("am_to"), A.GetAnimatedMapToValues(), B.GetAnimatedMapToValues());
		Same(TEXT("am_slope"), A.GetAnimatedMapSlopeValues(), B.GetAnimatedMapSlopeValues());
		Same(TEXT("am_cut"), A.GetAnimatedMapCutValues(), B.GetAnimatedMapCutValues());
		if (A.GetRBFPoseCount() == B.GetRBFPoseCount())
		{
			for (uint16 P = 0; P < A.GetRBFPoseCount(); ++P)
			{
				Same(TEXT("rbf_pose_joint_out"), A.GetRBFPoseJointOutputIndices(P), B.GetRBFPoseJointOutputIndices(P));
				Same(TEXT("rbf_pose_joint_val"), A.GetRBFPoseJointOutputValues(P), B.GetRBFPoseJointOutputValues(P));
				Same(TEXT("rbf_pose_in_ctrl"), A.GetRBFPoseInputControlIndices(P), B.GetRBFPoseInputControlIndices(P));
				Same(TEXT("rbf_pose_out_ctrl"), A.GetRBFPoseOutputControlIndices(P), B.GetRBFPoseOutputControlIndices(P));
				Same(TEXT("rbf_pose_out_w"), A.GetRBFPoseOutputControlWeights(P), B.GetRBFPoseOutputControlWeights(P));
				if (A.GetRBFPoseScale(P) != B.GetRBFPoseScale(P))
				{
					Differ.Add(TEXT("rbf_pose_scale"));
				}
			}
		}
		else
		{
			Differ.Add(TEXT("rbf_pose_count"));
		}
		if (A.GetRBFSolverCount() == B.GetRBFSolverCount())
		{
			for (uint16 S = 0; S < A.GetRBFSolverCount(); ++S)
			{
				Same(TEXT("rbf_solver_ctrl"), A.GetRBFSolverRawControlIndices(S), B.GetRBFSolverRawControlIndices(S));
				Same(TEXT("rbf_solver_poses"), A.GetRBFSolverPoseIndices(S), B.GetRBFSolverPoseIndices(S));
				Same(TEXT("rbf_solver_values"), A.GetRBFSolverRawControlValues(S), B.GetRBFSolverRawControlValues(S));
				if (A.GetRBFSolverRadius(S) != B.GetRBFSolverRadius(S) || A.GetRBFSolverType(S) != B.GetRBFSolverType(S)
					|| A.GetRBFSolverWeightThreshold(S) != B.GetRBFSolverWeightThreshold(S))
				{
					Differ.Add(TEXT("rbf_solver_settings"));
				}
			}
		}
		if (A.GetTwistCount() == B.GetTwistCount())
		{
			for (uint16 T = 0; T < A.GetTwistCount(); ++T)
			{
				Same(TEXT("twist_in"), A.GetTwistInputControlIndices(T), B.GetTwistInputControlIndices(T));
				Same(TEXT("twist_out"), A.GetTwistOutputJointIndices(T), B.GetTwistOutputJointIndices(T));
				Same(TEXT("twist_w"), A.GetTwistBlendWeights(T), B.GetTwistBlendWeights(T));
			}
			for (uint16 T = 0; T < A.GetSwingCount() && T < B.GetSwingCount(); ++T)
			{
				Same(TEXT("swing_in"), A.GetSwingInputControlIndices(T), B.GetSwingInputControlIndices(T));
				Same(TEXT("swing_out"), A.GetSwingOutputJointIndices(T), B.GetSwingOutputJointIndices(T));
				Same(TEXT("swing_w"), A.GetSwingBlendWeights(T), B.GetSwingBlendWeights(T));
			}
		}
		int32 NameDiffer = 0, ParentDiffer = 0, RotDiffer = 0;
		TArray<FString> RotExamples;
		for (uint16 J = 0; J < A.GetJointCount(); ++J)
		{
			NameDiffer += A.GetJointName(J) != B.GetJointName(J) ? 1 : 0;
			ParentDiffer += A.GetJointParentIndex(J) != B.GetJointParentIndex(J) ? 1 : 0;
			const FVector RA = A.GetNeutralJointRotation(J), RB = B.GetNeutralJointRotation(J);
			if ((RA - RB).GetAbsMax() > 1e-3)
			{
				// the same rotation in other Euler angles?
				const FQuat QA = FRotator(RA.X, RA.Y, RA.Z).Quaternion(), QB = FRotator(RB.X, RB.Y, RB.Z).Quaternion();
				++RotDiffer;
				if (RotExamples.Num() < 6)
				{
					RotExamples.Add(FString::Printf(TEXT("%s (%.2f %.2f %.2f)/(%.2f %.2f %.2f) quat_angle_deg=%.4f"), *A.GetJointName(J), RA.X, RA.Y, RA.Z, RB.X, RB.Y, RB.Z,
						FMath::RadiansToDegrees(QA.AngularDistance(QB))));
				}
			}
		}
		for (uint16 L = 0; L < A.GetLODCount() && L < B.GetLODCount(); ++L)
		{
			Same(TEXT("lod_joints"), A.GetJointIndicesForLOD(L), B.GetJointIndicesForLOD(L));
		}
		for (uint16 I = 0; I < A.GetRawControlCount() && I < B.GetRawControlCount(); ++I)
		{
			if (A.GetRawControlName(I) != B.GetRawControlName(I))
			{
				Differ.Add(TEXT("raw_control_names"));
				break;
			}
		}
		Out->SetNumberField(TEXT("joint_names_differ"), NameDiffer);
		Out->SetNumberField(TEXT("joint_parents_differ"), ParentDiffer);
		Out->SetNumberField(TEXT("neutral_rotations_differ"), RotDiffer);
		Out->SetStringField(TEXT("neutral_rotation_examples"), FString::Join(RotExamples, TEXT("; ")));
		TSet<FString> Unique(Differ);
		Out->SetStringField(TEXT("behaviour_arrays_differ"), FString::Join(Unique.Array(), TEXT(",")));
		return Out;
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Face meshes: which render vertices the DNA's skin weights may change (the editor's UpdateSkinWeights skips vertices
	// with a zero blue vertex colour)
	// -----------------------------------------------------------------------------------------------------------------

	TSharedRef<FJsonObject> InspectVertexColors(const FString& MeshPath)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr, *ObjectPath(MeshPath));
		FSkeletalMeshModel* Model = Mesh ? Mesh->GetImportedModel() : nullptr;
		if (!Model)
		{
			Out->SetStringField(TEXT("error"), TEXT("cannot load"));
			return Out;
		}
		Out->SetBoolField(TEXT("has_vertex_colors"), Mesh->GetHasVertexColors());
		TArray<TSharedPtr<FJsonValue>> Lods;
		for (int32 Lod = 0; Lod < Model->LODModels.Num(); ++Lod)
		{
			const FSkeletalMeshLODModel& L = Model->LODModels[Lod];
			int32 Total = 0, BlueNonZero = 0;
			TArray<FString> PerSection;
			for (const FSkelMeshSection& Section : L.Sections)
			{
				int32 SectionBlue = 0;
				for (const FSoftSkinVertex& V : Section.SoftVertices)
				{
					++Total;
					SectionBlue += V.Color.B != 0 ? 1 : 0;
				}
				BlueNonZero += SectionBlue;
				PerSection.Add(FString::Printf(TEXT("mat%d:%d/%d bones=%d"), Section.MaterialIndex, SectionBlue, Section.SoftVertices.Num(), Section.BoneMap.Num()));
			}
			Lods.Add(Str(FString::Printf(TEXT("lod%d blue!=0 %d of %d [%s]"), Lod, BlueNonZero, Total, *FString::Join(PerSection, TEXT(" ")))));
			if (Lod == 0 && !L.Sections.IsEmpty())
			{
				// where the head's blue vertices are, and the blue values they hold
				FBox3f Blue(ForceInit), Other(ForceInit);
				TMap<int32, int32> Histogram;
				for (const FSoftSkinVertex& V : L.Sections[0].SoftVertices)
				{
					(V.Color.B != 0 ? Blue : Other) += V.Position;
					Histogram.FindOrAdd(V.Color.B / 32)++;
				}
				FString H;
				for (int32 Bin = 0; Bin < 8; ++Bin)
				{
					H += FString::Printf(TEXT("%d-%d:%d "), Bin * 32, Bin * 32 + 31, Histogram.FindRef(Bin));
				}
				Out->SetStringField(TEXT("lod0_head_blue_box"), FString::Printf(TEXT("(%.1f %.1f %.1f)-(%.1f %.1f %.1f)"), Blue.Min.X, Blue.Min.Y, Blue.Min.Z,
					Blue.Max.X, Blue.Max.Y, Blue.Max.Z));
				Out->SetStringField(TEXT("lod0_head_other_box"), FString::Printf(TEXT("(%.1f %.1f %.1f)-(%.1f %.1f %.1f)"), Other.Min.X, Other.Min.Y, Other.Min.Z,
					Other.Max.X, Other.Max.Y, Other.Max.Z));
				Out->SetStringField(TEXT("lod0_head_blue_histogram"), H);
			}
		}
		Out->SetArrayField(TEXT("lods"), Lods);
		return Out;
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Levels: actors, lights, meshes and their materials
	// -----------------------------------------------------------------------------------------------------------------

	TSharedRef<FJsonObject> InspectLevel(const FString& Path)
	{
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		UWorld* World = LoadObject<UWorld>(nullptr, *ObjectPath(Path));
		if (!World || !World->PersistentLevel)
		{
			Out->SetStringField(TEXT("error"), TEXT("cannot load"));
			return Out;
		}
		TArray<TSharedPtr<FJsonValue>> Sub;
		for (ULevelStreaming* Streaming : World->GetStreamingLevels())
		{
			if (Streaming)
			{
				Sub.Add(Str(Streaming->GetWorldAssetPackageName()));
			}
		}
		Out->SetArrayField(TEXT("sublevels"), Sub);
		TArray<TSharedPtr<FJsonValue>> Actors;
		for (AActor* Actor : World->PersistentLevel->Actors)
		{
			if (!Actor)
			{
				continue;
			}
			FString Line = FString::Printf(TEXT("%s [%s] at (%.1f %.1f %.1f) rot (%.1f %.1f %.1f) scale (%.2f %.2f %.2f) hidden=%d"), *Actor->GetActorLabel(),
				*Actor->GetClass()->GetName(), Actor->GetActorLocation().X, Actor->GetActorLocation().Y, Actor->GetActorLocation().Z,
				Actor->GetActorRotation().Pitch, Actor->GetActorRotation().Yaw, Actor->GetActorRotation().Roll, Actor->GetActorScale3D().X,
				Actor->GetActorScale3D().Y, Actor->GetActorScale3D().Z, Actor->IsHidden() ? 1 : 0);
			TArray<UActorComponent*> Components;
			Actor->GetComponents(Components);
			for (UActorComponent* Component : Components)
			{
				if (UStaticMeshComponent* Mesh = Cast<UStaticMeshComponent>(Component))
				{
					Line += FString::Printf(TEXT(" | mesh %s at (%.1f %.1f %.1f) scale (%.2f %.2f %.2f) visible=%d hiddenInGame=%d shadow=%d channels=%d%d%d"),
						Mesh->GetStaticMesh() ? *Mesh->GetStaticMesh()->GetPathName() : TEXT("none"), Mesh->GetComponentLocation().X,
						Mesh->GetComponentLocation().Y, Mesh->GetComponentLocation().Z, Mesh->GetComponentScale().X, Mesh->GetComponentScale().Y,
						Mesh->GetComponentScale().Z, Mesh->IsVisible() ? 1 : 0, Mesh->bHiddenInGame ? 1 : 0, Mesh->CastShadow ? 1 : 0,
						Mesh->LightingChannels.bChannel0 ? 1 : 0, Mesh->LightingChannels.bChannel1 ? 1 : 0, Mesh->LightingChannels.bChannel2 ? 1 : 0);
					for (int32 Slot = 0; Slot < Mesh->GetNumMaterials(); ++Slot)
					{
						UMaterialInterface* Material = Mesh->GetMaterial(Slot);
						Line += FString::Printf(TEXT(" mat%d=%s"), Slot, Material ? *Material->GetPathName() : TEXT("none"));
					}
				}
				else if (ULightComponent* Light = Cast<ULightComponent>(Component))
				{
					Line += FString::Printf(TEXT(" | %s at (%.1f %.1f %.1f) rot (%.1f %.1f %.1f) intensity=%.3f units=%d color=(%.3f %.3f %.3f) temp=%s shadows=%d deep=%d channels=%d%d%d visible=%d"),
						*Light->GetClass()->GetName(), Light->GetComponentLocation().X, Light->GetComponentLocation().Y, Light->GetComponentLocation().Z,
						Light->GetComponentRotation().Pitch, Light->GetComponentRotation().Yaw, Light->GetComponentRotation().Roll, Light->Intensity,
						Cast<ULocalLightComponent>(Light) ? int32(Cast<ULocalLightComponent>(Light)->IntensityUnits) : -1, Light->LightColor.R / 255.f,
						Light->LightColor.G / 255.f, Light->LightColor.B / 255.f, Light->bUseTemperature ? *FString::SanitizeFloat(Light->Temperature) : TEXT("off"),
						Light->CastShadows ? 1 : 0, Light->bCastDeepShadow ? 1 : 0, Light->LightingChannels.bChannel0 ? 1 : 0,
						Light->LightingChannels.bChannel1 ? 1 : 0, Light->LightingChannels.bChannel2 ? 1 : 0, Light->IsVisible() ? 1 : 0);
					if (URectLightComponent* Rect = Cast<URectLightComponent>(Light))
					{
						Line += FString::Printf(TEXT(" rect %.1fx%.1f barn=%.1f/%.1f texture=%s"), Rect->SourceWidth, Rect->SourceHeight, Rect->BarnDoorAngle,
							Rect->BarnDoorLength, Rect->SourceTexture ? *Rect->SourceTexture->GetPathName() : TEXT("none"));
					}
				}
				else if (USkyLightComponent* Sky = Cast<USkyLightComponent>(Component))
				{
					Line += FString::Printf(TEXT(" | SkyLight intensity=%.3f source=%d cubemap=%s realtime=%d"), Sky->Intensity, int32(Sky->SourceType.GetValue()),
						Sky->Cubemap ? *Sky->Cubemap->GetPathName() : TEXT("none"), Sky->bRealTimeCapture ? 1 : 0);
				}
			}
			Actors.Add(Str(Line));
		}
		Out->SetArrayField(TEXT("actors"), Actors);
		return Out;
	}

	// -----------------------------------------------------------------------------------------------------------------
	// Inspect
	// -----------------------------------------------------------------------------------------------------------------

	int32 RunInspect(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.ScanPathsSynchronous({ TEXT("/MetaHumanCharacter") }, /*bForceRescan*/ true);

		// 1. The preview's animation blueprints
		TSharedRef<FJsonObject> Blueprints = MakeShared<FJsonObject>();
		const FString BlueprintList = ParamOr(Params, TEXT("Blueprints"),
			TEXT("/MetaHumanCharacter/Face/ABP_Face_PostProcess;/MetaHumanCharacter/Body/ABP_Body_PostProcess;/MetaHumanCharacter/Animation/ABP_AnimationPreview"));
		TArray<FString> BlueprintPaths;
		BlueprintList.ParseIntoArray(BlueprintPaths, TEXT(";"));
		for (const FString& Path : BlueprintPaths)
		{
			Blueprints->SetObjectField(Path, InspectAnimBlueprint(Path));
		}
		Report->SetObjectField(TEXT("anim_blueprints"), Blueprints);

		// 2. The template animation table
		if (UDataTable* Table = LoadObject<UDataTable>(nullptr, TEXT("/MetaHumanCharacter/Optional/Animation/TemplateAnimations/DT_MH_TemplateAnimations.DT_MH_TemplateAnimations")))
		{
			Report->SetStringField(TEXT("template_table"), Table->GetTableAsJSON());
			Report->SetStringField(TEXT("template_row_struct"), Table->GetRowStruct() ? Table->GetRowStruct()->GetName() : TEXT(""));
		}

		// 3. Every template and locomotion clip
		TArray<FAssetData> Clips;
		Registry.GetAssetsByPath(TEXT("/MetaHumanCharacter/Optional/Animation"), Clips, /*bRecursive*/ true);
		TArray<TSharedPtr<FJsonValue>> ClipJson;
		for (const FAssetData& Asset : Clips)
		{
			if (Asset.AssetClassPath != UAnimSequence::StaticClass()->GetClassPathName())
			{
				continue;
			}
			const FString Package = Asset.PackageName.ToString();
			if (Package.Contains(TEXT("/Locomotion/")) && !Package.Contains(TEXT("Idle")) && !Package.Contains(TEXT("Walk_Loop_F")) && !Package.Contains(TEXT("Run_Loop_F")))
			{
				continue;
			}
			if (UAnimSequence* Sequence = Cast<UAnimSequence>(Asset.GetAsset()))
			{
				ClipJson.Add(MakeShared<FJsonValueObject>(InspectSequence(Sequence)));
			}
		}
		Report->SetArrayField(TEXT("clips"), ClipJson);

		// 4. The archetype DNAs: the loose files the game reads and the DNAs on the Creator's meshes
		const FString DnaDir = FPaths::EngineDir() / TEXT("Plugins/MetaHuman/MetaHumanCoreTechLib/Content/ArchetypeDNA");
		TSharedRef<FJsonObject> Dnas = MakeShared<FJsonObject>();
		TMap<FString, TSharedPtr<IDNAReader>> Readers;
		for (const TCHAR* File : { TEXT("SKM_Face.dna"), TEXT("SKM_Body.dna"), TEXT("body_head_combined.dna") })
		{
			TSharedPtr<IDNAReader> Reader = ReadDNAFromFile(DnaDir / File, EDNADataLayer::All);
			Readers.Add(File, Reader);
			Dnas->SetObjectField(File, InspectDna(Reader));
		}
		USkeletalMesh* FaceArchetype = UMetaHumanCharacterEditorSubsystem::GetFaceArchetypeMesh(EMetaHumanCharacterTemplateType::MetaHuman);
		USkeletalMesh* BodyArchetype = LoadObject<USkeletalMesh>(nullptr, TEXT("/MetaHumanCharacter/Body/IdentityTemplate/SKM_Body.SKM_Body"));
		TSharedPtr<IDNAReader> FaceMeshDna = FaceArchetype ? USkelMeshDNAUtils::GetDNAReader(FaceArchetype) : nullptr;
		TSharedPtr<IDNAReader> BodyMeshDna = BodyArchetype ? USkelMeshDNAUtils::GetDNAReader(BodyArchetype) : nullptr;
		Report->SetStringField(TEXT("face_archetype_mesh"), FaceArchetype ? FaceArchetype->GetPathName() : TEXT(""));
		Dnas->SetObjectField(TEXT("face_archetype_mesh_dna"), InspectDna(FaceMeshDna));
		Dnas->SetObjectField(TEXT("body_archetype_mesh_dna"), InspectDna(BodyMeshDna));
		if (FaceMeshDna && Readers[TEXT("SKM_Face.dna")])
		{
			// the mesh's DNA as the Creator keeps it (source space) against the file read the legacy way
			Dnas->SetObjectField(TEXT("compare_face_file_vs_mesh"), CompareDna(*Readers[TEXT("SKM_Face.dna")], *FaceMeshDna));
			TArray<uint8> Bytes;
			SaveDNAToBuffer(FaceMeshDna.Get(), EDNADataLayer::All, Bytes);
			TSharedPtr<IDNAReader> Reread = ReadDNAFromBuffer(&Bytes, EDNADataLayer::All);
			Dnas->SetObjectField(TEXT("compare_face_file_vs_mesh_reread"), CompareDna(*Readers[TEXT("SKM_Face.dna")], *Reread));
			Dnas->SetNumberField(TEXT("face_mesh_dna_bytes"), Bytes.Num());
		}
		if (BodyMeshDna && Readers[TEXT("SKM_Body.dna")])
		{
			Dnas->SetObjectField(TEXT("compare_body_file_vs_mesh"), CompareDna(*Readers[TEXT("SKM_Body.dna")], *BodyMeshDna));
			TArray<uint8> Bytes;
			SaveDNAToBuffer(BodyMeshDna.Get(), EDNADataLayer::All, Bytes);
			TSharedPtr<IDNAReader> Reread = ReadDNAFromBuffer(&Bytes, EDNADataLayer::All);
			Dnas->SetObjectField(TEXT("compare_body_file_vs_mesh_reread"), CompareDna(*Readers[TEXT("SKM_Body.dna")], *Reread));
			Dnas->SetNumberField(TEXT("body_mesh_dna_bytes"), Bytes.Num());
		}
		Report->SetObjectField(TEXT("dnas"), Dnas);

		// 5. Vertex colours of the face meshes
		TSharedRef<FJsonObject> Colors = MakeShared<FJsonObject>();
		if (FaceArchetype)
		{
			Colors->SetObjectField(FaceArchetype->GetPathName(), InspectVertexColors(FaceArchetype->GetPathName()));
		}
		Colors->SetObjectField(TEXT("/Game/MetaWebHuman/Face/SKM_MwhFace"), InspectVertexColors(TEXT("/Game/MetaWebHuman/Face/SKM_MwhFace")));
		Report->SetObjectField(TEXT("vertex_colors"), Colors);

		// 6. Levels
		TSharedRef<FJsonObject> Levels = MakeShared<FJsonObject>();
		const FString LevelList = ParamOr(Params, TEXT("Levels"),
			TEXT("/Game/Maps/MHC_LightingPresets_nonRT/MHC_LightingPreset_Portrait;/MetaHumanCharacter/LightingEnvironments/L_BaseEnvironment;")
			TEXT("/MetaHumanCharacter/LightingEnvironments/Studio;/MetaHumanCharacter/LightingEnvironments/Portrait;")
			TEXT("/MetaHumanCharacter/LightingEnvironments/Fireside;/MetaHumanCharacter/LightingEnvironments/Moonlight;")
			TEXT("/MetaHumanCharacter/LightingEnvironments/RedLantern;/MetaHumanCharacter/LightingEnvironments/Split;")
			TEXT("/MetaHumanCharacter/LightingEnvironments/TextureBooth;/MetaHumanCharacter/LightingEnvironments/Tungsten"));
		TArray<FString> LevelPaths;
		LevelList.ParseIntoArray(LevelPaths, TEXT(";"));
		for (const FString& Path : LevelPaths)
		{
			Levels->SetObjectField(Path, InspectLevel(Path));
		}
		Report->SetObjectField(TEXT("levels"), Levels);
		return 0;
	}
}

namespace
{
	const TCHAR* AnimRoot = TEXT("/Game/MetaWebHuman/Animation");
	const TCHAR* TemplateTable = TEXT("/MetaHumanCharacter/Optional/Animation/TemplateAnimations/DT_MH_TemplateAnimations.DT_MH_TemplateAnimations");

	// Plugin content the clips may reference (IsGameSafe): the animation compression codec's settings, in the engine's ACL plugin
	const TCHAR* const GamePlugins[] = { TEXT("/ACLPlugin/") };

	/** "AngerA" -> "Anger A", "SupriseB" (the table's spelling) -> "Surprise B", "HappyPose" -> "Happy", "FaceROM" -> "Face ROM" */
	FString ClipName(const FString& Row, FString& OutGroup)
	{
		FString Name = Row.Replace(TEXT("Suprise"), TEXT("Surprise"));
		if (Name.EndsWith(TEXT("Pose")))
		{
			OutGroup = TEXT("Poses");
			return Name.LeftChop(4);
		}
		if (Name.EndsWith(TEXT("ROM")))
		{
			OutGroup = TEXT("Technical");
			return Name.LeftChop(3) + TEXT(" ROM");
		}
		if (Name == TEXT("Idle"))
		{
			OutGroup = TEXT("Technical");
			return Name;
		}
		OutGroup = TEXT("Expressions");
		if (Name.Len() > 1 && (Name.EndsWith(TEXT("A")) || Name.EndsWith(TEXT("B"))))
		{
			return Name.LeftChop(1) + TEXT(" ") + Name.Right(1);
		}
		return Name;
	}

	/** The rig's control curves of a template face clip, sampled at its keys (the curves the Creator's preview feeds RigLogic) */
	UMwhFaceClip* MakeFaceClip(UAnimSequence* Source, const FString& Dest, TSharedRef<FJsonObject>& Report)
	{
		const IAnimationDataModel* Model = Source->GetDataModel();
		UMwhFaceClip* Clip = Cast<UMwhFaceClip>(MwhEditor::CreateAsset(UMwhFaceClip::StaticClass(), Dest));
		Clip->Source = Source->GetOutermost()->GetName();
		Clip->FrameRate = float(Model->GetFrameRate().AsDecimal());
		Clip->NumFrames = FMath::Max(1, Model->GetNumberOfKeys());
		TArray<const FFloatCurve*> Curves;
		for (const FFloatCurve& Curve : Model->GetFloatCurves())
		{
			if (Curve.GetName().ToString().StartsWith(TEXT("CTRL_expressions_")))
			{
				Curves.Add(&Curve);
				Clip->Curves.Add(Curve.GetName());
			}
		}
		Clip->Values.SetNumZeroed(Clip->NumFrames * Curves.Num());
		float MaxValue = 0.f, MinValue = 0.f;
		for (int32 Frame = 0; Frame < Clip->NumFrames; ++Frame)
		{
			const float Time = float(Frame) / Clip->FrameRate;
			for (int32 C = 0; C < Curves.Num(); ++C)
			{
				const float V = Curves[C]->FloatCurve.Eval(Time);
				MaxValue = FMath::Max(MaxValue, V);
				MinValue = FMath::Min(MinValue, V);
				Clip->Values[Frame * Curves.Num() + C] = uint16(FMath::RoundToInt32(FMath::Clamp(V, 0.f, 1.f) * 65535.f));
			}
		}
		Report->SetNumberField(TEXT("face_curves"), Curves.Num());
		Report->SetNumberField(TEXT("face_frames"), Clip->NumFrames);
		Report->SetNumberField(TEXT("face_rate"), Clip->FrameRate);
		Report->SetNumberField(TEXT("face_min"), MinValue);
		Report->SetNumberField(TEXT("face_max"), MaxValue);
		Report->SetBoolField(TEXT("face_saved"), MwhEditor::SaveAsset(Clip));
		return Clip;
	}

	/** A template body clip on the game's body skeleton (as MwhBodyData copies the kit's clips) */
	UAnimSequence* CopyBodyClip(const FString& Source, const FString& Dest, USkeleton* Skeleton, USkeletalMesh* Mesh, TArray<FString>& Errors)
	{
		if (UEditorAssetLibrary::DoesAssetExist(Dest))
		{
			UEditorAssetLibrary::DeleteAsset(Dest);
		}
		UAnimSequence* Anim = Cast<UAnimSequence>(UEditorAssetLibrary::DuplicateAsset(Source, Dest));
		if (!Anim)
		{
			Errors.Add(TEXT("cannot copy ") + Source);
			return nullptr;
		}
		Anim->ReplaceSkeleton(Skeleton, /*bConvertSpaces*/ false);
		Anim->SetPreviewMesh(Mesh);
		Anim->SetRetargetSourceAsset(Mesh);
		Anim->UpdateRetargetSourceAssetData();
		Anim->CurveCompressionSettings = FAnimationUtils::GetDefaultAnimationCurveCompressionSettings();
		Anim->PostEditChange();
		if (!MwhEditor::SaveAsset(Anim))
		{
			Errors.Add(TEXT("cannot save ") + Dest);
		}
		return Anim;
	}

	int32 RunCopy(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		Registry.ScanPathsSynchronous({ TEXT("/MetaHumanCharacter"), TEXT("/Game/MetaWebHuman") }, /*bForceRescan*/ true);
		TArray<FString> Errors;

		// 1. The Creator's body mesh DNA: the base of the body's StateToDna (staged loose: Content/MwhRig)
		{
			USkeletalMesh* BodyArchetype = LoadObject<USkeletalMesh>(nullptr, TEXT("/MetaHumanCharacter/Body/IdentityTemplate/SKM_Body.SKM_Body"));
			TSharedPtr<IDNAReader> Dna = BodyArchetype ? USkelMeshDNAUtils::GetDNAReader(BodyArchetype) : nullptr;
			const FString File = FPaths::ProjectContentDir() / TEXT("MwhRig/body_archetype.dna");
			if (Dna)
			{
				IFileManager::Get().MakeDirectory(*FPaths::GetPath(File), true);
				WriteDNAToFile(Dna.Get(), EDNADataLayer::All, File);
				Report->SetNumberField(TEXT("body_dna_bytes"), double(IFileManager::Get().FileSize(*File)));
			}
			else
			{
				Errors.Add(TEXT("no DNA on the Creator's body mesh"));
			}
		}

		// 2. The clips of the Creator's template table: the face's control curves, the body's clip on the game's body skeleton
		USkeleton* Skeleton = LoadObject<USkeleton>(nullptr, TEXT("/Game/MetaWebHuman/Body/SK_MwhBody_Skeleton.SK_MwhBody_Skeleton"));
		USkeletalMesh* Mesh = LoadObject<USkeletalMesh>(nullptr, TEXT("/Game/MetaWebHuman/Body/SKM_MwhBody.SKM_MwhBody"));
		UDataTable* Table = LoadObject<UDataTable>(nullptr, TemplateTable);
		if (!Skeleton || !Mesh || !Table)
		{
			Errors.Add(TEXT("the game's body (MwhBodyData -Mode=Copy) or the Creator's template table is missing"));
			Report->SetStringField(TEXT("error"), FString::Join(Errors, TEXT("; ")));
			return 1;
		}
		if (UEditorAssetLibrary::DoesDirectoryExist(AnimRoot))
		{
			UEditorAssetLibrary::DeleteDirectory(AnimRoot);
		}
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

		UMwhAnimLibrary* Library = Cast<UMwhAnimLibrary>(MwhEditor::CreateAsset(UMwhAnimLibrary::StaticClass(), FString(AnimRoot) / TEXT("DA_MwhAnimLibrary")));
		const FProperty* FaceProperty = Table->GetRowStruct()->FindPropertyByName(TEXT("FaceAnimation"));
		const FProperty* BodyProperty = Table->GetRowStruct()->FindPropertyByName(TEXT("BodyAnimation"));
		TArray<TSharedPtr<FJsonValue>> ClipReports;
		TArray<FString> Created = { FString(AnimRoot) / TEXT("DA_MwhAnimLibrary") };
		auto AddClip = [&](const FString& Row, const FSoftObjectPath& FacePath, const FSoftObjectPath& BodyPath)
		{
			TSharedRef<FJsonObject> R = MakeShared<FJsonObject>();
			FMwhAnimClip& Clip = Library->Clips.AddDefaulted_GetRef();
			Clip.Row = Row;
			Clip.Name = ClipName(Row, Clip.Group);
			if (Row == TEXT("Walk") || Row == TEXT("Run"))
			{
				Clip.Group = TEXT("Locomotion");
			}
			if (Row == TEXT("PalmPose"))
			{
				// (a tool's own clip: the Skin tool's Show Hands plays it, no clip list shows it)
				Clip.Name = TEXT("Palm Pose");
				Clip.Group = FMwhAnimClip::ToolsGroup();
			}
			R->SetStringField(TEXT("row"), Row);
			R->SetStringField(TEXT("name"), Clip.Name);
			R->SetStringField(TEXT("group"), Clip.Group);
			const FString Safe = Row.Replace(TEXT(" "), TEXT(""));
			if (FacePath.IsValid())
			{
				if (UAnimSequence* Face = Cast<UAnimSequence>(FacePath.TryLoad()))
				{
					const FString Dest = FString(AnimRoot) / TEXT("Face") / (TEXT("FC_") + Safe);
					Clip.Face = MakeFaceClip(Face, Dest, R);
					Clip.Seconds = FMath::Max(Clip.Seconds, Clip.Face->GetLength());
					Created.Add(Dest);
				}
				else
				{
					Errors.Add(TEXT("cannot load ") + FacePath.ToString());
				}
			}
			if (BodyPath.IsValid())
			{
				const FString Dest = FString(AnimRoot) / TEXT("Body") / (TEXT("AS_") + Safe);
				if (UAnimSequence* Body = CopyBodyClip(BodyPath.GetLongPackageName(), Dest, Skeleton, Mesh, Errors))
				{
					Clip.Body = Body;
					Clip.Seconds = FMath::Max(Clip.Seconds, Body->GetPlayLength());
					R->SetNumberField(TEXT("body_seconds"), Body->GetPlayLength());
					Created.Add(Dest);
				}
			}
			R->SetNumberField(TEXT("seconds"), Clip.Seconds);
			ClipReports.Add(MakeShared<FJsonValueObject>(R));
		};
		for (const TPair<FName, uint8*>& Row : Table->GetRowMap())
		{
			const FSoftObjectPtr* Face = FaceProperty ? FaceProperty->ContainerPtrToValuePtr<FSoftObjectPtr>(Row.Value) : nullptr;
			const FSoftObjectPtr* Body = BodyProperty ? BodyProperty->ContainerPtrToValuePtr<FSoftObjectPtr>(Row.Value) : nullptr;
			AddClip(Row.Key.ToString(), Face ? Face->ToSoftObjectPath() : FSoftObjectPath(), Body ? Body->ToSoftObjectPath() : FSoftObjectPath());
		}
		// and the walk (the Creator's UEFN locomotion loop), as the body panel has it
		AddClip(TEXT("Walk"), FSoftObjectPath(), FSoftObjectPath(TEXT("/MetaHumanCharacter/Optional/Animation/UEFNAnimPreset/Locomotion/AS_MH_Neutral_Walk_Loop_F.AS_MH_Neutral_Walk_Loop_F")));
		// and the run (the same preset's loop): beyond the Creator's preview, for the secondary motion (soft tissue and cloth in a run;
		// Docs/SM_INTEGRATION.md)
		AddClip(TEXT("Run"), FSoftObjectPath(), FSoftObjectPath(TEXT("/MetaHumanCharacter/Optional/Animation/UEFNAnimPreset/Locomotion/AS_MH_Neutral_Run_Loop_F.AS_MH_Neutral_Run_Loop_F")));
		// and the Skin tool's Show Hands pose (the Creator's ShowHandsPose setting, DefaultMetaHumanCharacter.ini: its open-palm pose)
		AddClip(TEXT("PalmPose"), FSoftObjectPath(), FSoftObjectPath(TEXT("/MetaHumanCharacter/Tools/AS_PalmPose.AS_PalmPose")));
		Library->DefaultClip = FMath::Max(0, Library->Find(TEXT("Idle")));
		if (!MwhEditor::SaveAsset(Library))
		{
			Errors.Add(TEXT("cannot save the library"));
		}
		Report->SetArrayField(TEXT("clips"), ClipReports);

		// 3. Nothing the game cooks from here may live in plugin content
		TArray<FName> Packages;
		for (const FString& Path : Created)
		{
			Packages.Add(FName(*Path));
		}
		Registry.ScanPathsSynchronous({ AnimRoot }, true);
		TArray<TSharedPtr<FJsonValue>> Outside;
		for (const FName& Package : MwhEditor::DependencyClosure(Packages, { AnimRoot, TEXT("/MetaHumanCharacter") }))
		{
			if (!MwhEditor::IsGameSafe(Package.ToString(), GamePlugins))
			{
				Outside.Add(Str(Package.ToString()));
			}
		}
		Report->SetArrayField(TEXT("outside_references"), Outside);
		Report->SetArrayField(TEXT("errors"), MwhEditor::StrArray(Errors));
		return !Errors.IsEmpty() ? 1 : !Outside.IsEmpty() ? 2 : 0;
	}

	/** Mean linear colour of textures (-Textures=<path>;...): what a rect light's source texture scales its light by */
	int32 RunTextureStats(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		TArray<FString> Paths;
		ParamOr(Params, TEXT("Textures"), TEXT("")).ParseIntoArray(Paths, TEXT(";"));
		TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
		for (const FString& Path : Paths)
		{
			UTexture2D* Texture = LoadObject<UTexture2D>(nullptr, *ObjectPath(Path));
			FImage Image;
			TSharedRef<FJsonObject> T = MakeShared<FJsonObject>();
			if (!Texture || !Texture->Source.IsValid() || !Texture->Source.GetMipImage(Image, 0))
			{
				T->SetStringField(TEXT("error"), TEXT("no source"));
				Out->SetObjectField(Path, T);
				continue;
			}
			FImage Linear;
			Image.CopyTo(Linear, ERawImageFormat::RGBA32F, EGammaSpace::Linear);
			const TArrayView64<FLinearColor> Pixels = Linear.AsRGBA32F();
			FLinearColor Sum(0.f, 0.f, 0.f, 0.f);
			for (const FLinearColor& P : Pixels)
			{
				Sum += P;
			}
			const FLinearColor Mean = Sum / float(FMath::Max<int64>(1, Pixels.Num()));
			T->SetNumberField(TEXT("r"), Mean.R);
			T->SetNumberField(TEXT("g"), Mean.G);
			T->SetNumberField(TEXT("b"), Mean.B);
			T->SetNumberField(TEXT("luminance"), 0.2126f * Mean.R + 0.7152f * Mean.G + 0.0722f * Mean.B);
			T->SetNumberField(TEXT("width"), Image.SizeX);
			T->SetNumberField(TEXT("height"), Image.SizeY);
			T->SetBoolField(TEXT("srgb"), Texture->SRGB);
			Out->SetObjectField(Path, T);
		}
		Report->SetObjectField(TEXT("textures"), Out);
		return 0;
	}

	int32 RunChunks(const FString& Params, TSharedRef<FJsonObject>& Report)
	{
		// the preview's clips (fetched when the preview first opens) and the lighting environments (each fetched when picked)
		struct FLabel { FString Folder; int32 Chunk; };
		const TArray<FLabel> Labels = { { AnimRoot, 7 }, { TEXT("/Game/MetaWebHuman/Environments"), 8 } };
		TArray<TSharedPtr<FJsonValue>> Out;
		bool bSaved = true;
		for (const FLabel& L : Labels)
		{
			bSaved &= MwhEditor::SaveChunkLabel(L.Folder, L.Chunk, /*Priority*/ 10, /*bApplyRecursively*/ true);
			Out.Add(Str(FString::Printf(TEXT("%s chunk %d"), *L.Folder, L.Chunk)));
		}
		Report->SetArrayField(TEXT("labels"), Out);
		return bSaved ? 0 : 1;
	}
}

UMwhAnimDataCommandlet::UMwhAnimDataCommandlet()
{
	IsClient = false;
	IsEditor = true;
	IsServer = false;
	LogToConsole = true;
}

int32 UMwhAnimDataCommandlet::Main(const FString& Params)
{
	const double Start = FPlatformTime::Seconds();
	const FString Mode = ParamOr(Params, TEXT("Mode"), TEXT(""));
	const FString ReportFile = ParamOr(Params, TEXT("Report"), FPaths::ProjectSavedDir() / FString::Printf(TEXT("P6/anim_%s.json"), *Mode.ToLower()));
	TSharedRef<FJsonObject> Report = MakeShared<FJsonObject>();
	Report->SetStringField(TEXT("mode"), Mode);
	int32 Code = 1;
	if (Mode == TEXT("Inspect"))
	{
		Code = RunInspect(Params, Report);
	}
	else if (Mode == TEXT("Copy"))
	{
		Code = RunCopy(Params, Report);
	}
	else if (Mode == TEXT("Chunks"))
	{
		Code = RunChunks(Params, Report);
	}
	else if (Mode == TEXT("TextureStats"))
	{
		Code = RunTextureStats(Params, Report);
	}
	else
	{
		Report->SetStringField(TEXT("error"), TEXT("unknown -Mode (Inspect, Copy, Chunks, TextureStats)"));
	}
	Report->SetNumberField(TEXT("exit"), Code);
	Report->SetNumberField(TEXT("seconds"), FPlatformTime::Seconds() - Start);
	MwhEditor::WriteJson(Report, ReportFile);
	UE_LOGF(LogMwhAnimData, Display, "MWH anim data %ls exit=%d (%.1f s) -> %ls", *Mode, Code, FPlatformTime::Seconds() - Start, *ReportFile);
	return Code;
}
