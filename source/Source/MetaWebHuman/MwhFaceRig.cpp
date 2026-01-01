#include "MwhFaceRig.h"

#include "DNA.h"
#include "DNAReader.h"
#include "DNAReaderAdapter.h"
#include "DNAUtils.h"
#include "Dom/JsonObject.h"
#include "Engine/SkeletalMesh.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformTime.h"
#include "LegacyDNAReaderAdapter.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhBodyModel.h"
#include "MwhDnaIO.h"
#include "MwhFaceModel.h"
#include "MwhFaceMorph.h"
#include "MwhFaceVertexMap.h"
#include "MwhMetaHumanCharacterBodyIdentity.h"
#include "MwhPage.h"
#include "MwhRigCheck.h"
#include "MwhUtil.h"
#include "RigInstance.h"
#include "RigLogic.h"
#include "Rendering/ColorVertexBuffer.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "Rendering/SkeletalMeshRenderData.h"
#include "Rendering/SkinWeightVertexBuffer.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "dna/BinaryStreamReader.h"
#include "dna/BinaryStreamWriter.h"
#include "HAL/IConsoleManager.h"

namespace
{
	using MwhUtil::MsSince;

	TAutoConsoleVariable<int32> CVarFaceMaxInfluences(TEXT("mwh.Face.MaxInfluences"), 0,
		TEXT("Caps the face's skin influences per vertex at N when the rig applies its weights (0: what each LOD's vertex buffer holds). The "
		"web cook keeps 8 in the face's first LODs where the native game keeps 12: a native run with 8 shows what that does to an expression's pose"));

	TAutoConsoleVariable<int32> CVarBakedFollowBody(TEXT("mwh.Rig.BakedFollowBody"), 2,
		TEXT("A baked rig (a preset's cloud rig, made on the preset's own body) on the body at hand: 2, its joints are those of the face as it "
		"sits on this body (the face state's, as the predicted rig has them), its joint behaviour, skin weights and blend shapes its own; 1, its "
		"face joints go with the body's neck and head (Epic's bUpdateDescendentFaceJoints: up to 1.3 cm off the face on a female body); 0, they "
		"stay where the preset's body had them (the earlier rule: on any other body the face turns about the wrong points, eyes out of their "
		"sockets, a torn mouth)"));
	TAutoConsoleVariable<bool> CVarBakedCheck(TEXT("mwh.Rig.BakedCheck"), false,
		TEXT("A check: a baked rig also measures how far its face joints, as aligned with the body, lie from those of the face as it sits on the "
		"body now, on UE_RUN MWH_MORPH_APPLY (joints_cm: the largest, eye_cm, turn_deg: the largest turn; joints=state: rule 2 took the face's)"));

	/** The second step of AlignFaceDNAWithBody (the first: FMwhFaceModel::CopyBodyJointsToFace): at the neck, the body model's combined skin
	 *  weights, and the face's normals (null when it cannot be done) */
	TSharedPtr<IDNAReader> UpdateSkinFromBody(const FMwhFaceModel& Face, const FMwhBodyModel& Body, const TSharedPtr<IDNAReader>& FaceDna)
	{
		TArray<TPair<int32, TArray<FFloatTriplet>>> Weights;
		Body.CopyCombinedWeights(Weights);
		return Face.UpdateSkinFromBody(FaceDna, Weights);
	}

	/** A step of the rig: its name for the line of a cancelled one, its time in OutMs. False: an edit has come in, and it is not begun */
	struct FStep
	{
		FStep(const FMwhRigRequest& Request, FMwhRigResult& Result, const TCHAR* Name, double& InMs)
			: Ms(InMs), Start(FPlatformTime::Seconds()), bGo(!Request.IsCancelled())
		{
			Result.Step = bGo ? Name : Result.Step;
		}
		~FStep() { Ms += MsSince(Start); }
		explicit operator bool() const { return bGo; }

		double& Ms;
		const double Start;
		const bool bGo;
	};

	/** Every joint of a DNA in the engine's component space by name, its neutral transforms chained as the rig applies them (FMwhFaceRig::Run) */
	TMap<FString, FTransform> JointPlaces(const IDNAReader& Dna)
	{
		const int32 Num = Dna.GetJointCount();
		TArray<FTransform> Component;
		Component.SetNum(Num);
		TMap<FString, FTransform> Out;
		for (int32 Joint = 0; Joint < Num; ++Joint)
		{
			const FVector T = Dna.GetNeutralJointTranslation(uint16(Joint));
			const FVector R = Dna.GetNeutralJointRotation(uint16(Joint));
			const int32 Parent = Dna.GetJointParentIndex(uint16(Joint));
			Component[Joint] = Parent == Joint || Parent >= Joint ? FTransform(FQuat(FRotator(0.0, 0.0, 90.0)) * FQuat(FRotator(R.X, R.Y, R.Z)), FVector(T.X, T.Z, -T.Y))
				: FTransform(FRotator(R.X, R.Y, R.Z).Quaternion(), T) * Component[Parent];
			Out.Add(Dna.GetJointName(uint16(Joint)), Component[Joint]);
		}
		return Out;
	}

	/** Base with every joint's neutral transform taken from Joints (the same joints in the same order), or null when they are not the same */
	TSharedPtr<IDNAReader> WithNeutralJoints(const IDNAReader& Base, const IDNAReader& Joints)
	{
		const uint16 Num = Base.GetJointCount();
		if (Joints.GetJointCount() != Num)
		{
			return nullptr;
		}
		const dna::Reader* From = Joints.Unwrap();
		TArray<dna::Vector3> Translations, Rotations;
		for (uint16 Joint = 0; Joint < Num; ++Joint)
		{
			if (Base.GetJointName(Joint) != Joints.GetJointName(Joint))
			{
				return nullptr;
			}
			Translations.Add(From->getNeutralJointTranslation(Joint));
			Rotations.Add(From->getNeutralJointRotation(Joint));
		}
		pma::ScopedPtr<dna::MemoryStream> Stream = pma::makeScoped<dna::MemoryStream>();
		pma::ScopedPtr<dna::BinaryStreamWriter> Writer = pma::makeScoped<dna::BinaryStreamWriter>(Stream.get());
		Writer->setFrom(Base.Unwrap(), dna::DataLayer::All, dna::UnknownLayerPolicy::Preserve);
		Writer->setNeutralJointTranslations(Translations.GetData(), Num);
		Writer->setNeutralJointRotations(Rotations.GetData(), Num);
		Writer->write();
		Stream->seek(0);
		pma::ScopedPtr<dna::BinaryStreamReader> Reader = pma::makeScoped<dna::BinaryStreamReader>(Stream.get());
		Reader->read();
		return MakeShared<FLegacyDNAReader<dna::BinaryStreamReader>>(Reader.release(), FDNAConfig::Legacy());
	}

	/** Influences (bone, weight) to 8-bit weights that add up to 255, strongest first, at most MaxCount */
	FSkelMeshSkinWeightInfo Quantize(TArray<TPair<int32, float>, TInlineAllocator<MAX_TOTAL_INFLUENCES * 2>>& Influences, int32 MaxCount)
	{
		Influences.Sort([](const TPair<int32, float>& A, const TPair<int32, float>& B) { return A.Value > B.Value || (A.Value == B.Value && A.Key < B.Key); });
		Influences.SetNum(FMath::Min(Influences.Num(), FMath::Clamp(MaxCount, 1, int32(MAX_TOTAL_INFLUENCES))));
		float Sum = 0.f;
		for (const TPair<int32, float>& I : Influences)
		{
			Sum += I.Value;
		}
		FSkelMeshSkinWeightInfo W;
		if (Influences.IsEmpty() || Sum <= 0.f)
		{
			W.Weights[0] = 255;
			return W;
		}
		int32 Total = 0;
		for (int32 Index = 0; Index < Influences.Num(); ++Index)
		{
			W.Bones[Index] = Influences[Index].Key;
			W.Weights[Index] = uint8(FMath::Clamp(FMath::RoundToInt32(Influences[Index].Value / Sum * 255.f), 0, 255));
			Total += W.Weights[Index];
		}
		W.Weights[0] = uint8(FMath::Clamp(int32(W.Weights[0]) + 255 - Total, 0, 255));
		return W;
	}

	bool IsDriverAttribute(const FString& Name)
	{
		for (const TCHAR* Suffix : { TEXT(".qx"), TEXT(".qy"), TEXT(".qz"), TEXT(".qw") })
		{
			if (Name.EndsWith(Suffix))
			{
				return true;
			}
		}
		return false;
	}

	template<typename T>
	bool SaveArray(const FString& Path, const TArray<T>& Values)
	{
		return FFileHelper::SaveArrayToFile(TArrayView<const uint8>(reinterpret_cast<const uint8*>(Values.GetData()), Values.Num() * sizeof(T)), *Path);
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// The cooked face mesh as the rig job reads it

bool FMwhFaceRigLayout::Read(USkeletalMesh* Mesh, const UMwhFaceVertexMap& Map, FMwhFaceRigLayout& Out, FString& OutError)
{
	const FSkeletalMeshRenderData* RenderData = Mesh ? Mesh->GetResourceForRendering() : nullptr;
	if (!RenderData)
	{
		OutError = TEXT("the face mesh has no render data");
		return false;
	}
	const FReferenceSkeleton& Ref = Mesh->GetRefSkeleton();
	for (int32 Bone = 0; Bone < Ref.GetRawBoneNum(); ++Bone)
	{
		Out.BoneNames.Add(Ref.GetBoneName(Bone));
		Out.Parents.Add(Ref.GetRawParentIndex(Bone));
	}
	const int32 NumLods = FMath::Min(RenderData->LODRenderData.Num(), Map.Lods.Num());
	int32 NoColors = 0, NoWeights = 0;
	for (int32 LodIndex = 0; LodIndex < NumLods; ++LodIndex)
	{
		const FSkeletalMeshLODRenderData& LodData = RenderData->LODRenderData[LodIndex];
		const FMwhFaceLodVertexMap& LodMap = Map.Lods[LodIndex];
		FLod& L = Out.Lods.AddDefaulted_GetRef();
		const int32 Num = int32(LodData.GetNumVertices());
		if (LodMap.DnaMesh.Num() != Num || LodMap.DnaVertex.Num() != Num)
		{
			Out.Notes.Add(FString::Printf(TEXT("lod%d: the vertex map does not fit (%d of %d)"), LodIndex, LodMap.DnaMesh.Num(), Num));
			continue;
		}
		L.DnaMesh = LodMap.DnaMesh;
		L.DnaVertex = LodMap.DnaVertex;
		L.MaxInfluences = int32(LodData.GetVertexBufferMaxBoneInfluences());
		const FColorVertexBuffer& Colors = LodData.StaticVertexBuffers.ColorVertexBuffer;
		L.FromDna.Init(true, Num);
		if (int32(Colors.GetNumVertices()) == Num && Colors.GetVertexData())
		{
			for (int32 Vertex = 0; Vertex < Num; ++Vertex)
			{
				L.FromDna[Vertex] = Colors.VertexColor(Vertex).B != 0;
			}
		}
		else
		{
			++NoColors;
		}
		for (const FSkelMeshRenderSection& Section : LodData.RenderSections)
		{
			FSection& S = L.Sections.AddDefaulted_GetRef();
			S.FirstVertex = int32(Section.BaseVertexIndex);
			S.NumVertices = int32(Section.NumVertices);
			for (const FBoneIndexType Bone : Section.BoneMap)
			{
				S.Bones.Add(int32(Bone));
			}
		}
		const FSkinWeightVertexBuffer* Weights = LodData.GetSkinWeightVertexBuffer();
		if (Weights && Weights->GetNeedsCPUAccess() && int32(Weights->GetNumVertices()) == Num)
		{
			L.Cooked.SetNumZeroed(Num);
			for (const FSection& S : L.Sections)
			{
				for (int32 Vertex = S.FirstVertex; Vertex < S.FirstVertex + S.NumVertices && Vertex < Num; ++Vertex)
				{
					const FSkinWeightInfo Info = Weights->GetVertexSkinWeights(uint32(Vertex));
					TArray<TPair<int32, float>, TInlineAllocator<MAX_TOTAL_INFLUENCES * 2>> Influences;
					for (int32 I = 0; I < MAX_TOTAL_INFLUENCES; ++I)
					{
						if (Info.InfluenceWeights[I] > 0 && S.Bones.IsValidIndex(Info.InfluenceBones[I]))
						{
							Influences.Add({ S.Bones[Info.InfluenceBones[I]], float(Info.InfluenceWeights[I]) });
						}
					}
					L.Cooked[Vertex] = Quantize(Influences, MAX_TOTAL_INFLUENCES);
				}
			}
		}
		else
		{
			++NoWeights;
		}
	}
	if (NoColors > 0)
	{
		Out.Notes.Add(FString::Printf(TEXT("%d LODs without a CPU copy of their vertex colours: the DNA's weights go on every vertex"), NoColors));
	}
	if (NoWeights > 0)
	{
		Out.Notes.Add(FString::Printf(TEXT("%d LODs without a CPU copy of their skin weights: the DNA's weights go on every vertex"), NoWeights));
	}
	// what each face LOD's vertex buffer holds: the rig's weights (up to 12 per vertex) are cut to it. The web cook takes the platform's
	// DefaultBoneInfluenceLimit (8) where the editor build keeps every influence, which would show in an expression's pose
	FString Held;
	for (const FLod& L : Out.Lods)
	{
		Held += (Held.IsEmpty() ? TEXT("") : TEXT(",")) + FString::FromInt(L.MaxInfluences);
	}
	MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_FACE_LOD_INFLUENCES %s"), *Held));
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The DNA

TSharedPtr<IDNAReader> FMwhFaceRig::WriteJointBehaviour(const IDNAReader& Base, const FMwhRigModel& Model, const TArray<float>& Values, FString& OutError)
{
	if (Values.Num() != Model.NumValues())
	{
		OutError = FString::Printf(TEXT("%d predicted values for a layout of %d"), Values.Num(), Model.NumValues());
		return nullptr;
	}
	pma::ScopedPtr<dna::MemoryStream> Stream = pma::makeScoped<dna::MemoryStream>();
	pma::ScopedPtr<dna::BinaryStreamWriter> Writer = pma::makeScoped<dna::BinaryStreamWriter>(Stream.get());
	Writer->setFrom(Base.Unwrap(), dna::DataLayer::All, dna::UnknownLayerPolicy::Preserve);
	// the cloud rig's joint-group layout, with the predicted values
	Writer->setJointRowCount(uint16(Model.JointRows()));
	Writer->setJointColumnCount(uint16(Model.JointColumns()));
	Writer->clearJointGroups();
	const TArray<FMwhRigModel::FGroup>& Groups = Model.Groups();
	for (int32 G = 0; G < Groups.Num(); ++G)
	{
		const FMwhRigModel::FGroup& Group = Groups[G];
		Writer->setJointGroupLODs(uint16(G), Group.Lods.GetData(), uint16(Group.Lods.Num()));
		Writer->setJointGroupInputIndices(uint16(G), Model.InputIndices().GetData() + Group.InputOffset, uint16(Group.NumInputs));
		Writer->setJointGroupOutputIndices(uint16(G), Model.OutputIndices().GetData() + Group.OutputOffset, uint16(Group.NumOutputs));
		Writer->setJointGroupJointIndices(uint16(G), Model.JointIndices().GetData() + Group.JointOffset, uint16(Group.NumJoints));
		Writer->setJointGroupValues(uint16(G), Values.GetData() + Group.ValueOffset, uint32(Group.NumInputs * Group.NumOutputs));
	}
	Writer->write();
	Stream->seek(0);
	pma::ScopedPtr<dna::BinaryStreamReader> Reader = pma::makeScoped<dna::BinaryStreamReader>(Stream.get());
	Reader->read();
	return MakeShared<FLegacyDNAReader<dna::BinaryStreamReader>>(Reader.release(), FDNAConfig::Legacy());
}

void FMwhFaceRig::ReferenceBlendShapeOffsets(const IDNAReader& Dna, FRigLogic& RigLogic, const TMap<FName, float>& Controls,
	TArray<TTuple<int32, int32, FVector3f>>& OutOffsets)
{
	OutOffsets.Reset();
	FRigInstance Instance(&RigLogic);
	Instance.SetLOD(0);
	for (uint16 Raw = 0; Raw < Dna.GetRawControlCount(); ++Raw)
	{
		const float* Value = Controls.Find(FName(*Dna.GetRawControlName(Raw).Replace(TEXT("."), TEXT("_"))));
		Instance.SetRawControl(Raw, Value ? *Value : 0.f);
	}
	RigLogic.Calculate(&Instance);
	// the blend shape outputs are per channel; every LOD0 mesh's targets add their deltas weighted by their channel's output
	const TArrayView<const float> Weights = Instance.GetBlendShapeOutputs();
	for (const uint16 Mesh : Dna.GetMeshIndicesForLOD(0))
	{
		TMap<int32, FVector3f> Sum;
		for (uint16 Target = 0; Target < Dna.GetBlendShapeTargetCount(Mesh); ++Target)
		{
			const uint16 Channel = Dna.GetBlendShapeChannelIndex(Mesh, Target);
			const float Weight = Weights.IsValidIndex(Channel) ? Weights[Channel] : 0.f;
			if (FMath::Abs(Weight) < 1e-6f)
			{
				continue;
			}
			const TArrayView<const uint32> Vertices = Dna.GetBlendShapeTargetVertexIndices(Mesh, Target);
			const TArrayView<const float> Xs = Dna.GetBlendShapeTargetDeltaXs(Mesh, Target);
			const TArrayView<const float> Ys = Dna.GetBlendShapeTargetDeltaYs(Mesh, Target);
			const TArrayView<const float> Zs = Dna.GetBlendShapeTargetDeltaZs(Mesh, Target);
			for (int32 Delta = 0; Delta < Vertices.Num(); ++Delta)
			{
				// (the reader's deltas are in engine axes; the face model that takes these offsets works in the DNA's source axes, Y up, so Y and Z are exchanged for it)
				Sum.FindOrAdd(int32(Vertices[Delta])) += FVector3f(Xs[Delta], Zs[Delta], Ys[Delta]) * Weight;
			}
		}
		for (const TPair<int32, FVector3f>& Entry : Sum)
		{
			OutOffsets.Emplace(int32(Mesh), Entry.Key, Entry.Value);
		}
	}
}

TSharedPtr<IDNAReader> FMwhFaceRig::PredictAndAlign(const FMwhRigRequest& Request, FMwhFaceModel& Face, FMwhBodyModel* Body, FMwhRigResult& Result,
	TSharedPtr<IDNAReader>& OutBodyDna, FString& OutError)
{
	// 1. The model and the prediction (the face's PCA weights, its high-frequency variant, its scale)
	double StepStart = FPlatformTime::Seconds();
	if (!Model.Load(Request.ModelDir, OutError))
	{
		return nullptr;
	}
	Result.Predict.LoadMs = MsSince(StepStart);
	FMwhFaceModel::FRigInputs Inputs;
	if (!Face.GetRigInputs(Inputs))
	{
		OutError = TEXT("the face model has no state");
		return nullptr;
	}
	if (!Values.IsEmpty() && Inputs.Coefficients.Num() == ValuesCoefficients.Num())
	{
		Result.CoefficientChange = 0.f;
		for (int32 Index = 0; Index < ValuesCoefficients.Num(); ++Index)
		{
			Result.CoefficientChange = FMath::Max(Result.CoefficientChange, FMath::Abs(Inputs.Coefficients[Index] - ValuesCoefficients[Index]));
		}
		Result.ScaleChange = FMath::Abs(Inputs.Scale - ValuesScale);
	}
	// (an edit of the body only scales the face: the prediction kept is right for it, at another scale)
	if (Request.bPredict || Values.IsEmpty() || Inputs.HighFrequency != ValuesHighFrequency || Inputs.Coefficients != ValuesCoefficients)
	{
		const double LoadMs = Result.Predict.LoadMs;
		if (!Model.Predict(Inputs.Coefficients, Inputs.HighFrequency, Values, Result.Predict, OutError, Request.Cancelled.Get()))
		{
			Values.Reset();
			return nullptr;
		}
		ValuesCoefficients = Inputs.Coefficients;
		ValuesHighFrequency = Inputs.HighFrequency;
		Result.Predict.LoadMs = LoadMs;
		Result.bPredicted = true;
		Result.Report.Add(FString::Printf(TEXT("hf=%d scale=%.9g model_id=%s pca_coefficients=%d"), Inputs.HighFrequency, Inputs.Scale, *Inputs.ModelId,
			Inputs.Coefficients.Num()));
	}
	ValuesScale = Inputs.Scale;
	TArray<float> FaceValues;
	Model.ScaleValues(Values, Inputs.Scale, FaceValues);
	if (!Request.DumpTag.IsEmpty())
	{
		const FString Dir = FPaths::ProjectSavedDir() / TEXT("MwhP6");
		IFileManager::Get().MakeDirectory(*Dir, true);
		SaveArray(Dir / (Request.DumpTag + TEXT("_coef.f32")), Inputs.Coefficients);
		SaveArray(Dir / (Request.DumpTag + TEXT("_values.f32")), FaceValues);
		TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetNumberField(TEXT("high_frequency_index"), Inputs.HighFrequency);
		Json->SetStringField(TEXT("to_target_scale"), FString::Printf(TEXT("%.9g"), Inputs.Scale));
		Json->SetStringField(TEXT("model_id"), Inputs.ModelId);
		Json->SetNumberField(TEXT("predict_ms"), Result.Predict.TotalMs);
		FString Text;
		FJsonSerializer::Serialize(Json, TJsonWriterFactory<>::Create(&Text));
		FFileHelper::SaveStringToFile(Text, *(Dir / (Request.DumpTag + TEXT("_params.json"))));
		Result.Report.Add(TEXT("dumped ") + Request.DumpTag);
	}

	// 2. The face state's DNA (neutral joints and every LOD's mesh) with the predicted joint behaviour
	TSharedPtr<IDNAReader> FaceDna;
	if (FStep Step{ Request, Result, TEXT("state_to_dna"), Result.StateToDnaMs })
	{
		FaceDna = Face.StateToDna();
		if (!FaceDna)
		{
			OutError = TEXT("StateToDna gave no DNA");
			return nullptr;
		}
	}
	if (FStep Step{ Request, Result, TEXT("behaviour"), Result.BehaviourMs })
	{
		FaceDna = WriteJointBehaviour(*FaceDna, Model, FaceValues, OutError);
		FaceValues.Empty();
		if (!FaceDna)
		{
			return nullptr;
		}
	}

	// 3. The body's DNA, and the face aligned with it (AlignFaceDNAWithBody)
	if (Body)
	{
		if (FStep Step{ Request, Result, TEXT("body_dna"), Result.BodyDnaMs })
		{
			FString Error;
			OutBodyDna = Body->BuildDna(Request.BodyArchetypeDna, Error);
			if (!OutBodyDna)
			{
				Result.Report.Add(TEXT("no body DNA: ") + Error);
			}
		}
		if (OutBodyDna)
		{
			if (FStep Step{ Request, Result, TEXT("joints"), Result.JointsMs })
			{
				FaceDna = Face.CopyBodyJointsToFace(FaceDna, *OutBodyDna);
			}
			if (FStep Step{ Request, Result, TEXT("neck"), Result.NeckMs })
			{
				FaceDna = UpdateSkinFromBody(Face, *Body, FaceDna);
			}
			if (!FaceDna)
			{
				OutError = TEXT("the face could not be aligned with the body");
				return nullptr;
			}
		}
	}
	if (Request.IsCancelled())
	{
		return nullptr;
	}
	if (FaceDna->GetJointGroupCount() != Model.Groups().Num() || FaceDna->GetBlendShapeChannelCount() != 0)
	{
		OutError = FString::Printf(TEXT("the rigged DNA has %d joint groups and %d blend shapes"), FaceDna->GetJointGroupCount(), FaceDna->GetBlendShapeChannelCount());
		return nullptr;
	}
	return FaceDna;
}

bool FMwhFaceRig::BuildDnas(const FMwhRigRequest& Request, FMwhFaceModel& Face, FMwhBodyModel* Body, TSharedPtr<IDNAReader>& OutFaceDna,
	TSharedPtr<IDNAReader>& OutBodyDna, FString& OutError)
{
	if (Request.HeadRigDna.IsValid())
	{
		// (a body changed since the import has left the head where it was: a rig that stands off its body is not given away, and one is made here)
		OutFaceDna = MwhDna::ReadSource(*Request.HeadRigDna, /*bGeometryOnly*/ false, &OutError);
		OutBodyDna = Body ? Body->BuildDna(Request.BodyArchetypeDna, OutError) : nullptr;
		FVector InHead, InBody;
		if (OutFaceDna && OutBodyDna && MwhRigCheck::JointPlace(*OutFaceDna, TEXT("head"), InHead) && MwhRigCheck::JointPlace(*OutBodyDna, TEXT("head"), InBody)
			&& FVector::Dist(InHead, InBody) > MwhRigCheck::MostApart)
		{
			OutFaceDna.Reset();
			OutBodyDna.Reset();
		}
	}
	if (!OutFaceDna)
	{
		FMwhRigResult Scratch;
		OutError.Reset();
		OutFaceDna = PredictAndAlign(Request, Face, Body, Scratch, OutBodyDna, OutError);
	}
	if (Request.BodyRigDna.IsValid() && OutBodyDna)
	{
		if (const TSharedPtr<IDNAReader> Own = MwhDna::ReadSource(*Request.BodyRigDna, /*bGeometryOnly*/ false))
		{
			OutBodyDna = Own;
		}
	}
	return OutFaceDna.IsValid();
}

bool FMwhFaceRig::BuildShapeDnas(const FMwhRigRequest& Request, FMwhFaceModel& Face, FMwhBodyModel* Body, TSharedPtr<IDNAReader>& OutFaceDna,
	TSharedPtr<IDNAReader>& OutBodyDna, FString& OutError)
{
	OutFaceDna = Face.StateToDna();
	OutBodyDna = Body ? Body->BuildDna(Request.BodyArchetypeDna, OutError) : nullptr;
	if (OutFaceDna && OutBodyDna)
	{
		// (AlignFaceDNAWithBody: the neck's joints and skin weights are the body's, so that the two move as one)
		OutFaceDna = UpdateSkinFromBody(Face, *Body, Face.CopyBodyJointsToFace(OutFaceDna, *OutBodyDna));
	}
	if (!OutFaceDna)
	{
		OutError = TEXT("The face's shape could not be read.");
	}
	return OutFaceDna.IsValid() && (OutBodyDna.IsValid() || !Body);
}

FMwhRigResult FMwhFaceRig::Run(const FMwhRigRequest& Request, FMwhFaceModel& Face, FMwhBodyModel* Body, const FMwhFaceRigLayout& Layout)
{
	const double Start = FPlatformTime::Seconds();
	FMwhRigResult Result;
	auto Fail = [&Result, &Request, Start](const FString& Why)
	{
		Result.bCancelled = Request.IsCancelled();
		Result.Error = Result.bCancelled ? FString(TEXT("cancelled")) : Why;
		Result.TotalMs = MsSince(Start);
		return Result;
	};
	if (Request.IsCancelled())
	{
		return Fail(FString());
	}

	// A reference rig (a cloud rig as the Creator applied it): taken as it is, no prediction, no alignment
	TSharedPtr<IDNAReader> FaceDna;
	TSharedPtr<IDNAReader> BodyDna;
	bool bPackFamilyLegacy = false;
	double StepStart = FPlatformTime::Seconds();
	if (Request.HeadRigDna.IsValid() && Request.ReferenceDna.IsEmpty())
	{
		// The rig the head came with (Import Whole Rig), as it is: its joints, their behaviour, its skin weights, and its blend shapes as the face's morph
		// targets. (No alignment, as the Creator's CommitFaceDNA after such an import: the face was fitted without one, and the joints under the head keep their
		// place against it, also when the body moves it later)
		FString Why;
		FaceDna = MwhDna::ReadSource(*Request.HeadRigDna, /*bGeometryOnly*/ false, &Why);
		if (!FaceDna)
		{
			return Fail(TEXT("the imported head rig: ") + Why);
		}
		if (Request.IsCancelled())
		{
			return Fail(FString());
		}
		if (FaceDna->GetBlendShapeChannelCount() > 0 && !Layout.Lods.IsEmpty())
		{
			const FMwhFaceRigLayout::FLod& Lod0 = Layout.Lods[0];
			TArray<FIntPoint> Sections;
			for (const FMwhFaceRigLayout::FSection& S : Lod0.Sections)
			{
				Sections.Add(FIntPoint(S.FirstVertex, S.NumVertices));
			}
			Result.Morph = MwhFaceMorph::Build(*FaceDna, Lod0.DnaMesh, Lod0.DnaVertex, Sections, Result.MorphError);
			Result.Report.Add(Result.Morph ? Result.Morph->Report[0] : TEXT("no morph targets: ") + Result.MorphError);
			// (their deltas are the mesh's now, and most of the file: the DNA that stays goes without them)
			TArray<uint8> Slim;
			if (Result.Morph && MwhDna::StripBlendShapeDeltas(*Request.HeadRigDna, Slim))
			{
				if (const TSharedPtr<IDNAReader> Rest = MwhDna::ReadSource(Slim, /*bGeometryOnly*/ false))
				{
					FaceDna = Rest;
				}
			}
		}
		Result.StateToDnaMs = MsSince(StepStart);
		Result.Report.Add(FString::Printf(TEXT("imported head rig: joint groups=%d blend shapes=%d"), FaceDna->GetJointGroupCount(), FaceDna->GetBlendShapeChannelCount()));
		if (Body && !Request.BodyRigDna.IsValid())
		{
			if (FStep Step{ Request, Result, TEXT("body_dna"), Result.BodyDnaMs })
			{
				FString Error;
				BodyDna = Body->BuildDna(Request.BodyArchetypeDna, Error);
			}
		}
	}
	else if (!Request.ReferenceDna.IsEmpty())
	{
		// (a legacy download's DNA, "legacy:<file>", is in the source coordinate system; the Creator's cloud rigs are in the engine's)
		const bool bPack = Request.ReferenceDna.StartsWith(TEXT("pack:"));
		if (bPack)
		{
			// a baked rig (MwhFaceMorph::ReadPack): its DNA without the blend shape deltas, and the blend shapes as the engine's morph buffers
			FMwhRigPack Pack;
			FString Error;
			if (!MwhFaceMorph::ReadPack(Request.ReferenceDna.Mid(5), Pack, Error))
			{
				return Fail(Error);
			}
			FaceDna = Pack.Family == TEXT("legacy") ? MwhDna::ReadSource(Pack.Dna, /*bGeometryOnly*/ false) : ReadDNAFromBuffer(&Pack.Dna, EDNADataLayer::All);
			Result.Morph = Pack.Morph;
			bPackFamilyLegacy = Pack.Family == TEXT("legacy");
		}
		else if (Request.ReferenceDna.StartsWith(TEXT("legacy:")))
		{
			TArray<uint8> Bytes;
			if (FFileHelper::LoadFileToArray(Bytes, *Request.ReferenceDna.Mid(7)))
			{
				FaceDna = MwhDna::ReadSource(Bytes, /*bGeometryOnly*/ false);
			}
		}
		else
		{
			FaceDna = ReadDNAFromFile(Request.ReferenceDna, EDNADataLayer::All);
		}
		if (!FaceDna)
		{
			return Fail(TEXT("cannot read the reference rig ") + FPaths::GetCleanFilename(Request.ReferenceDna));
		}
		if (Request.IsCancelled())
		{
			return Fail(FString());
		}
		if (Result.Morph)
		{
			Result.Report.Add(FString::Printf(TEXT("baked rig: morph targets=%d deltas=%lld"), Result.Morph->Targets.Num(), Result.Morph->NumDeltas));
		}
		else if (Request.bMorph)
		{
			// the blend shapes become morph targets of the face mesh's LOD 0 render vertices, weighted by RigLogic: no held-frame offsets
			const FMwhFaceRigLayout::FLod& Lod0 = Layout.Lods[0];
			TArray<FIntPoint> Sections;
			for (const FMwhFaceRigLayout::FSection& S : Lod0.Sections)
			{
				Sections.Add(FIntPoint(S.FirstVertex, S.NumVertices));
			}
			Result.Morph = MwhFaceMorph::Build(*FaceDna, Lod0.DnaMesh, Lod0.DnaVertex, Sections, Result.MorphError);
			Result.Report.Add(Result.Morph ? Result.Morph->Report[0] : TEXT("no morph targets: ") + Result.MorphError);
		}
		else
		{
			FRigLogicConfiguration Config;
			Config.LoadJoints = false;
			Config.LoadBlendShapes = true;
			Config.LoadAnimatedMaps = false;
			Config.LoadMachineLearnedBehavior = false;
			Result.Reference = FaceDna;
			Result.ReferenceRigLogic = MakeShared<FRigLogic>(FaceDna.Get(), Config);
		}
		Result.StateToDnaMs = MsSince(StepStart);
		Result.Report.Add(FString::Printf(TEXT("reference rig %s: joint groups=%d blend shapes=%d"), *FPaths::GetCleanFilename(Request.ReferenceDna),
			FaceDna->GetJointGroupCount(), FaceDna->GetBlendShapeChannelCount()));
		if (Body)
		{
			if (FStep Step{ Request, Result, TEXT("body_dna"), Result.BodyDnaMs })
			{
				FString Error;
				BodyDna = Body->BuildDna(Request.BodyArchetypeDna, Error);
			}
			// a pack's DNA is the rig as the cloud returned it: the face is aligned with the body as ApplyFaceDNA does (the cloud's applied file is)
			if (bPack && !bPackFamilyLegacy && BodyDna)
			{
				const int32 Rule = CVarBakedFollowBody.GetValueOnAnyThread();
				const bool bCheck = CVarBakedCheck.GetValueOnAnyThread();
				// The face as it sits on this body has its joints in its state (the predicted rig's, which fit the face on any body): the
				// baked rig takes them, keeping its own joint behaviour, skin weights and blend shapes. On the preset's own body they are the
				// baked rig's own; on another the body's fit has moved the face, and the baked joints, even carried with the head, lie off it
				TSharedPtr<IDNAReader> Fitted, Joined;
				if (Rule == 2 || bCheck)
				{
					if (FStep Step{ Request, Result, TEXT("state_to_dna"), Result.StateToDnaMs })
					{
						Fitted = Face.StateToDna();
					}
					if (FStep Step{ Request, Result, TEXT("joints"), Result.JointsMs })
					{
						Fitted = Face.CopyBodyJointsToFace(Fitted, *BodyDna);
					}
					if (FStep Step{ Request, Result, TEXT("joined"), Result.JointsMs })
					{
						Joined = Rule == 2 && Fitted ? WithNeutralJoints(*FaceDna, *Fitted) : nullptr;
					}
				}
				// (the baked joints carried with the head: every one of them would be replaced where the state's are taken)
				TSharedPtr<IDNAReader> Carried;
				if (!Joined || bCheck)
				{
					if (FStep Step{ Request, Result, TEXT("carried"), Result.JointsMs })
					{
						Carried = Face.CopyBodyJointsToFace(FaceDna, *BodyDna, Rule >= 1);
					}
				}
				FaceDna = Joined ? Joined : Carried;
				if (FStep Step{ Request, Result, TEXT("neck"), Result.NeckMs })
				{
					FaceDna = UpdateSkinFromBody(Face, *Body, FaceDna);
				}
				if (!FaceDna)
				{
					return Fail(TEXT("the baked rig could not be aligned with the body"));
				}
				if (Rule == 2 || bCheck)
				{
					if (Fitted && Carried && bCheck)
					{
						const TMap<FString, FTransform> Baked = JointPlaces(*Carried), Now = JointPlaces(*Fitted);
						double Largest = 0.0, Eye = -1.0, Turn = 0.0;
						FString Where;
						for (const TPair<FString, FTransform>& Joint : Now)
						{
							const FTransform* Other = Baked.Find(Joint.Key);
							const double Apart = Other ? FVector::Dist(Other->GetLocation(), Joint.Value.GetLocation()) : 0.0;
							if (Joint.Key.StartsWith(TEXT("FACIAL_")))
							{
								Turn = FMath::Max(Turn, Other ? FMath::RadiansToDegrees(Other->GetRotation().AngularDistance(Joint.Value.GetRotation())) : 0.0);
								if (Apart > Largest)
								{
									Largest = Apart;
									Where = Joint.Key;
								}
							}
							Eye = Joint.Key == TEXT("FACIAL_L_Eye") ? Apart : Eye;
						}
						Result.Check = FString::Printf(TEXT("joints_cm=%.3f at=%s eye_cm=%.3f turn_deg=%.3f rule=%d"), Largest, *Where, Eye, Turn, Rule);
					}
					if (Rule == 2)
					{
						Result.Check += Joined ? TEXT(" joints=state") : TEXT(" joints=head");
					}
				}
			}
		}
	}
	else
	{
		FString Error;
		FaceDna = PredictAndAlign(Request, Face, Body, Result, BodyDna, Error);
		if (!FaceDna)
		{
			return Fail(Error);
		}
	}

	// The rig the body came with (Import Whole Rig): its DNA drives the helper joints, with its own skin weights. (Its mesh and joints are the body state's, so the
	// face above was aligned with the same skeleton)
	if (Body && Request.BodyRigDna.IsValid())
	{
		if (FStep Step{ Request, Result, TEXT("body_rig"), Result.BodyDnaMs })
		{
			FString Why;
			if (const TSharedPtr<IDNAReader> Own = MwhDna::ReadSource(*Request.BodyRigDna, /*bGeometryOnly*/ false, &Why))
			{
				BodyDna = Own;
				Result.BodySkinWeights = Body->DnaSkinWeights(*Own);
				Result.Report.Add(FString::Printf(TEXT("imported body rig: joint groups=%d pose solvers=%d"), Own->GetJointGroupCount(), Own->GetRBFSolverCount()));
			}
			else
			{
				return Fail(TEXT("the imported body rig: ") + Why);
			}
		}
	}

	// 4. What ApplyFaceDNA does for a JointsOnly rig: the joints (the DNA's neutral joints, Y up), the skin weights
	if (Request.IsCancelled())
	{
		return Fail(FString());
	}
	StepStart = FPlatformTime::Seconds();
	{
		const int32 NumBones = Layout.BoneNames.Num();
		TMap<FName, int32> BoneOf;
		for (int32 Bone = 0; Bone < NumBones; ++Bone)
		{
			BoneOf.Add(Layout.BoneNames[Bone], Bone);
		}
		const int32 NumJoints = FaceDna->GetJointCount();
		TArray<int32> JointToBone;
		JointToBone.Init(INDEX_NONE, NumJoints);
		int32 Unmapped = 0;
		for (int32 Joint = 0; Joint < NumJoints; ++Joint)
		{
			const int32* Bone = BoneOf.Find(FName(*FaceDna->GetJointName(uint16(Joint))));
			JointToBone[Joint] = Bone ? *Bone : INDEX_NONE;
			Unmapped += Bone ? 0 : 1;
		}
		// component space from the pose the face has now, then each DNA joint (parents first) from its neutral transform
		TArray<FTransform> Component;
		Component.SetNum(NumBones);
		for (int32 Bone = 0; Bone < NumBones; ++Bone)
		{
			const FTransform Local = Request.FaceRefPose.IsValidIndex(Bone) ? Request.FaceRefPose[Bone] : FTransform::Identity;
			Component[Bone] = Layout.Parents[Bone] == INDEX_NONE ? Local : Local * Component[Layout.Parents[Bone]];
		}
		for (int32 Joint = 0; Joint < NumJoints; ++Joint)
		{
			const int32 Bone = JointToBone[Joint];
			if (Bone == INDEX_NONE)
			{
				continue;
			}
			const FVector T = FaceDna->GetNeutralJointTranslation(uint16(Joint));
			const FVector R = FaceDna->GetNeutralJointRotation(uint16(Joint));
			const FRotator Rotation(R.X, R.Y, R.Z);
			if (FaceDna->GetJointParentIndex(uint16(Joint)) == Joint)
			{
				// the DNA's top joint: from Y up to Z up
				Component[Bone] = FTransform(FQuat(FRotator(0.0, 0.0, 90.0)) * FQuat(Rotation), FVector(T.X, T.Z, -T.Y));
			}
			else if (Layout.Parents[Bone] != INDEX_NONE)
			{
				Component[Bone] = FTransform(Rotation.Quaternion(), T) * Component[Layout.Parents[Bone]];
			}
			Component[Bone].NormalizeRotation();
		}
		Result.FaceRefPose.SetNum(NumBones);
		for (int32 Bone = 0; Bone < NumBones; ++Bone)
		{
			const int32 Parent = Layout.Parents[Bone];
			Result.FaceRefPose[Bone] = Parent == INDEX_NONE ? Component[Bone] : Component[Bone].GetRelativeTransform(Component[Parent]);
			Result.FaceRefPose[Bone].NormalizeRotation();
		}

		// skin weights: the DNA's on the vertices the Creator updates (only bones the vertex's section skins with), the cooked
		// mesh's elsewhere; then at most the LOD's influence count
		int32 FromDna = 0, DroppedVertices = 0;
		double DroppedWeight = 0.0;
		// (mwh.Face.MaxInfluences N > 0 caps each LOD's count: the web cook's face LODs hold 8 where the native game's hold 12; a native A/B of what that does)
		const int32 InfluenceCap = CVarFaceMaxInfluences.GetValueOnAnyThread();
		Result.FaceSkinWeights.SetNum(Layout.Lods.Num());
		for (int32 LodIndex = 0; LodIndex < Layout.Lods.Num(); ++LodIndex)
		{
			const FMwhFaceRigLayout::FLod& L = Layout.Lods[LodIndex];
			const int32 Num = L.DnaMesh.Num();
			if (Num == 0)
			{
				continue;
			}
			TArray<FSkelMeshSkinWeightInfo>& Out = Result.FaceSkinWeights[LodIndex];
			Out = L.Cooked;
			const bool bAll = Out.IsEmpty();
			if (bAll)
			{
				Out.SetNumZeroed(Num);
				for (FSkelMeshSkinWeightInfo& W : Out)
				{
					W.Weights[0] = 255;
				}
			}
			for (const FMwhFaceRigLayout::FSection& S : L.Sections)
			{
				TBitArray<> InSection(false, NumBones);
				for (int32 Bone : S.Bones)
				{
					if (Bone >= 0 && Bone < NumBones)
					{
						InSection[Bone] = true;
					}
				}
				for (int32 Vertex = S.FirstVertex; Vertex < S.FirstVertex + S.NumVertices && Vertex < Num; ++Vertex)
				{
					const int32 Mesh = L.DnaMesh[Vertex];
					if (Mesh < 0 || Mesh >= FaceDna->GetMeshCount() || (!bAll && !L.FromDna[Vertex]))
					{
						continue;
					}
					const uint32 DnaVertex = uint32(L.DnaVertex[Vertex]);
					if (DnaVertex >= FaceDna->GetSkinWeightsCount(uint16(Mesh)))
					{
						continue;
					}
					const TArrayView<const float> W = FaceDna->GetSkinWeightsValues(uint16(Mesh), DnaVertex);
					const TArrayView<const uint16> J = FaceDna->GetSkinWeightsJointIndices(uint16(Mesh), DnaVertex);
					TArray<TPair<int32, float>, TInlineAllocator<MAX_TOTAL_INFLUENCES * 2>> Influences;
					bool bDropped = false;
					for (int32 I = 0; I < FMath::Min3(W.Num(), J.Num(), int32(MAX_TOTAL_INFLUENCES)); ++I)
					{
						const int32 Bone = J[I] < JointToBone.Num() ? JointToBone[J[I]] : INDEX_NONE;
						if (Bone != INDEX_NONE && InSection[Bone] && W[I] > 0.f)
						{
							Influences.Add({ Bone, W[I] });
						}
						else if (W[I] > 0.f)
						{
							bDropped = true;
							DroppedWeight += W[I];
						}
					}
					DroppedVertices += bDropped && LodIndex == 0 ? 1 : 0;
					if (!Influences.IsEmpty())
					{
						Out[Vertex] = Quantize(Influences, MAX_TOTAL_INFLUENCES);
						++FromDna;
					}
				}
			}
			// what the LOD's vertex buffer holds at most: the strongest, scaled back to 255
			const int32 Max = FMath::Clamp(InfluenceCap > 0 ? FMath::Min(L.MaxInfluences, InfluenceCap) : L.MaxInfluences, 1, int32(MAX_TOTAL_INFLUENCES));
			for (FSkelMeshSkinWeightInfo& W : Out)
			{
				TArray<TPair<int32, float>, TInlineAllocator<MAX_TOTAL_INFLUENCES * 2>> Influences;
				for (int32 I = 0; I < MAX_TOTAL_INFLUENCES && W.Weights[I] > 0; ++I)
				{
					Influences.Add({ W.Bones[I], float(W.Weights[I]) });
				}
				if (Influences.Num() > Max)
				{
					W = Quantize(Influences, Max);
				}
			}
		}
		// the rig's control curves (raw controls as curve names; the driver joints' quaternion attributes are not curves)
		for (uint16 Control = 0; Control < FaceDna->GetRawControlCount(); ++Control)
		{
			const FString Name = FaceDna->GetRawControlName(Control);
			FString Object, Attribute;
			if (!IsDriverAttribute(Name) && Name.Split(TEXT("."), &Object, &Attribute))
			{
				Result.ControlCurves.Add(FName(*(Object + TEXT("_") + Attribute)));
			}
		}
		// which joints the rig moves that are not facial (they would override the body's pose on the face)
		TSet<int32> Variable;
		for (uint16 Group = 0; Group < FaceDna->GetJointGroupCount(); ++Group)
		{
			for (const uint16 Output : FaceDna->GetJointGroupOutputIndices(Group))
			{
				Variable.Add(Output / 9);
			}
		}
		TArray<FString> NonFacial;
		for (int32 Joint : Variable)
		{
			const FString Name = Joint < NumJoints ? FaceDna->GetJointName(uint16(Joint)) : FString::FromInt(Joint);
			if (!Name.StartsWith(TEXT("FACIAL_")))
			{
				NonFacial.Add(Name);
			}
		}
		NonFacial.Sort();
		Result.Report.Add(FString::Printf(TEXT("joints=%d unmapped=%d driven=%d driven_not_facial=[%s] vertices_dna_weights=%d dropped_vertices=%d dropped_weight=%.2f controls=%d"), NumJoints, Unmapped,
			Variable.Num(), *FString::Join(NonFacial, TEXT(",")), FromDna, DroppedVertices, DroppedWeight, Result.ControlCurves.Num()));
	}
	Result.BuildMs = MsSince(StepStart);

	// 5. The DNAs for RigLogic, as the Creator sets a mesh's DNA (alias, then its legacy runtime compatibility)
	if (Request.IsCancelled())
	{
		return Fail(FString());
	}
	if (Request.FaceDna)
	{
		StepStart = FPlatformTime::Seconds();
		Request.FaceDna->SetDNAReader(FaceDna, EDNACopyPolicy::Alias, ERigLogicInitPolicy::Defer);
		Request.FaceDna->RestoreLegacyUEMHCCompatibility();
		Result.FaceDnaInitMs = MsSince(StepStart);
	}
	if (Request.BodyDna && BodyDna)
	{
		StepStart = FPlatformTime::Seconds();
		Request.BodyDna->SetDNAReader(BodyDna, EDNACopyPolicy::Alias, ERigLogicInitPolicy::Defer);
		Request.BodyDna->RestoreLegacyUEMHCCompatibility();
		Result.BodyDnaInitMs = MsSince(StepStart);
		Result.bBodyDna = true;
	}
	Result.Report.Append(Layout.Notes);
	Result.bOk = true;
	Result.TotalMs = MsSince(Start);
	return Result;
}
