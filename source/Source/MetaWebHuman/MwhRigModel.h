#pragma once

#include "CoreMinimal.h"
#include <atomic>

/**
 * The local face-rig model: predicts the joint behaviour (the joint-group values) that the MetaHuman cloud auto-rig returns
 * for a face (JointsOnly), from the face state's PCA weights, its high-frequency variant and its global scale.
 *
 *     y = S_scale( intercept + sum over blocks of step_row * dot(q_row, pca[block regions]) + hf_offset[hf] )
 *
 * The files (Tools/rig_data.py copies them into Content/MwhRig/Model) are read when a rig is first asked for: the small ones
 * once (layouts, intercept, steps, entries: 12 MB, kept), the integer coefficients block by block at every prediction
 * (inflated, used and freed), and only the one high-frequency chunk the face needs. Every sum runs in double in a fixed
 * order, so a prediction is the same on every platform. Not thread safe: one call at a time.
 */
class METAWEBHUMAN_API FMwhRigModel
{
public:
	/** One joint group of the cloud rig's layout (the order of the predicted values) */
	struct FGroup
	{
		TArray<uint16> Lods;
		int32 NumInputs = 0;
		int32 NumOutputs = 0;
		int32 NumJoints = 0;
		int32 InputOffset = 0;
		int32 OutputOffset = 0;
		int32 JointOffset = 0;
		int32 ValueOffset = 0;
	};

	struct FStats
	{
		double LoadMs = 0.0;
		double ReadMs = 0.0;
		double InflateMs = 0.0;
		double MultiplyMs = 0.0;
		double HighFrequencyMs = 0.0;
		double TotalMs = 0.0;
		int64 BytesRead = 0;
	};

	/** Reads the layout and the small model files (once) */
	bool Load(const FString& Directory, FString& OutError);

	/**
	 * The joint-group values for a face: Coefficients is the face state's model coefficients (FState::GetFaceModelCoefficients,
	 * the PatchBlendModel state vector), HighFrequency the state's variant (-1: none). They are for a face of global
	 * scale 1 (ScaleValues). OutValues holds every joint group's values in the layout's order (rows = outputs, columns = inputs); it is written only when all went well.
	 * Cancelled, set by another thread, ends it early (false).
	 */
	bool Predict(const TArray<float>& Coefficients, int32 HighFrequency, TArray<float>& OutValues, FStats& OutStats, FString& OutError,
		const std::atomic<bool>* Cancelled = nullptr);

	/** A prediction's values for a face of that global scale: some milliseconds, where a prediction reads and unpacks 118 MB */
	void ScaleValues(const TArray<float>& Values, float Scale, TArray<float>& OutValues) const;

	/** The PCA weights the model reads: the per-patch weights of the coefficient vector, concatenated */
	static bool PcaWeights(const TArray<float>& Coefficients, TArray<double>& OutWeights);

	const TArray<FGroup>& Groups() const { return JointGroups; }
	const TArray<uint16>& InputIndices() const { return Inputs; }
	const TArray<uint16>& OutputIndices() const { return Outputs; }
	const TArray<uint16>& JointIndices() const { return Joints; }
	int32 JointRows() const { return NumJointRows; }
	int32 JointColumns() const { return NumJointColumns; }
	int32 NumValues() const { return NumEntries; }
	/** Bytes the model holds while loaded (the small files, kept for the next prediction) */
	int64 ResidentBytes() const;

private:
	struct FBlock
	{
		TArray<int32> Regions;
		int32 K = 0;
		int32 M = 0;
		int32 EntryOffset = 0;
	};
	struct FPart
	{
		FString File;
		int32 First = 0;
		int32 Count = 0;
	};

	bool bLoaded = false;
	FString Dir;
	int32 NumEntries = 0;
	int32 NumJointRows = 0;
	int32 NumJointColumns = 0;
	int32 HighFrequencyRows = 0;
	int32 HighFrequencyCount = 0;
	int64 HighFrequencyChunkBytes = 0;
	TArray<TPair<int32, int32>> PcaRegions;
	TArray<FBlock> Blocks;
	TArray<FGroup> JointGroups;
	TArray<uint16> Inputs;
	TArray<uint16> Outputs;
	TArray<uint16> Joints;
	TArray<uint32> Entries;
	TArray<float> Intercept;
	TArray<float> Steps;
	/** Per value: the DNA output index of its row (joint * 9 + attribute) */
	TArray<uint16> ValueOutput;
	TArray<FPart> CoefParts;
	TArray<FPart> HighFrequencyParts;
	int64 CoefHeaderBytes = 0;
	int32 CoefPlanes = 0;
};
