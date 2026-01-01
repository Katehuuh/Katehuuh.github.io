// MetaWebHuman rig lab helpers (editor-only, used from Python as unreal.MwhRigLabLibrary.*).
// Purpose: drive the cloud auto-rig service with exactly controlled inputs and dump cloud DNAs to raw arrays,
// so the cloud rig can be compared with (and later learned by) a local predictor.
#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "MwhRigLabLibrary.generated.h"

class UMetaHumanCharacter;

UCLASS()
class UMwhRigLabLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/** Non-interactive cloud login check (never opens a browser). JSON: {"logged_in", "timed_out", "seconds"} */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static FString CheckCloudLogin(float TimeoutSeconds = 90.f);

	/** Same as the editor's "create from preset". Character must be added for editing. */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static bool InitializeFromPreset(UMetaHumanCharacter* Character, UMetaHumanCharacter* Preset);

	/** FState::Reset() (archetype face), then CommitFaceState. */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static bool ResetFace(UMetaHumanCharacter* Character);

	/** FState::SetFaceModelCoefficients (the 1397-float PatchBlendModel::State::SerializeToVector layout), then CommitFaceState. */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static bool SetFaceCoefficients(UMetaHumanCharacter* Character, const TArray<float>& Coefficients);

	/** FState::SetHighFrequencyVariant, then CommitFaceState. -1 disables HF. */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static bool SetFaceHighFrequencyVariant(UMetaHumanCharacter* Character, int32 Variant);

	/** FState::Randomize(Magnitude), then CommitFaceState. */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static bool RandomizeFace(UMetaHumanCharacter* Character, float Magnitude);

	/** JSON summary of the face state: coefficients, model id, HF, scales, global HF scale. Also writes coefficients.f32 to OutDir if not empty. */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static FString GetFaceStateSummary(UMetaHumanCharacter* Character, const FString& OutDir);

	/**
	 * Writes the auto-rig inputs exactly as UMetaHumanCharacterEditorSubsystem::RequestAutoRigging would build them
	 * (FMetaHumanCharacterEditorCloudRequests::InitFaceAutoRigParams), without sending anything:
	 *   request_<face|eye_left|eye_right|eye_edge|eye_shell|eye_lashes|teeth|cartilage|saliva>.f32 (xyz float32),
	 *   request_bind_pose.f32, request_solver_coefficients.f32, request_params.json (high_frequency_index, to_target_scale, model_id)
	 * Also writes state_vertices.f32 (FState::Evaluate, all joints + meshes). Returns JSON.
	 */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static FString DumpAutorigInputs(UMetaHumanCharacter* Character, const FString& OutDir);

	/**
	 * Sends ONE auto-rig request built from the files of RequestDir (same layout as DumpAutorigInputs writes; any file can be
	 * edited in between) through Epic's own FAutoRigServiceRequest, waits, and writes the returned DNA to OutDnaFile.
	 * Missing request_solver_coefficients.f32 or request_bind_pose.f32 (or 0 bytes) => the optional Parameters block is omitted.
	 * RigType: 0 JointsOnly, 1 JointsAndBlendshapes. Refinement: 0 None, 1 Medium. ExportLayers: 0 Default, 1 None, 2 Rbf.
	 * Returns JSON: {"ok", "seconds", "error", "fail_code", "timed_out", "dna_bytes"}
	 */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static FString AutorigRaw(const FString& RequestDir, const FString& OutDnaFile, int32 RigType = 0, int32 Refinement = 0, int32 ExportLayers = 2, float TimeoutSeconds = 600.f);

	/**
	 * Dumps a DNA file to raw little-endian arrays + dna.json in OutDir (for numpy):
	 *   dna.json (names, units, joint groups meta, counts), neutral_t.f32 / neutral_r.f32 (J x 3), joint_parent.u16,
	 *   jg_inputs.u16 jg_outputs.u16 jg_values.f32 jg_joints.u16 (all joint groups concatenated, offsets in dna.json),
	 *   psd_rows.u16 psd_cols.u16 psd_values.f32, gui2raw_*.{u16,f32}, am_*.{u16,f32}
	 * Flags: 1 = mesh vertex positions (all meshes, mesh_<i>.f32), 2 = skin weights (LOD0 meshes: skin_<i>_{n.u16,j.u16,w.f32}),
	 *        4 = blend shape targets (LOD0 meshes: bs_<i>_{ch.u16,n.u32,v.u32,d.f32}), 8 = RBF poses + twist/swing.
	 */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static FString ExportDnaArrays(const FString& DnaFile, const FString& OutDir, int32 Flags = 15);

	/**
	 * Local (engine) expression evaluation: copies the face state, sets one expression activation (e.g. "jaw_open" = 1;
	 * calibrates expressions from the neutral PCA weights, State::Calibrate), evaluates and writes
	 * expr_vertices.f32 (all joints + meshes, same layout as state_vertices.f32). Returns JSON.
	 */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static FString EvaluateExpression(UMetaHumanCharacter* Character, const FString& ExpressionName, float Activation, const FString& OutFile);

	/**
	 * Runs the engine's RigLogic (FRigLogic/FRigInstance, Euler rotation outputs, joints + PSD + RBF + twist/swing) on a DNA
	 * for K raw-control vectors. ControlsFile: float32 K x NumRawControls. OutFile: float32 K x JointOutputs (joint values,
	 * neutral + deltas, 9 per joint: tx ty tz rx ry rz sx sy sz). Also writes <OutFile>.psd.f32 (K x PSD controls). Returns JSON.
	 */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static FString EvaluateRigLogic(const FString& DnaFile, const FString& ControlsFile, const FString& OutFile, int32 LOD = 0);

	/**
	 * Writes the MetaHuman face archetype DNA (the DNA of UMetaHumanCharacterEditorSubsystem::GetFaceArchetypeMesh) to
	 * OutArchetypeDna and, when Character is valid (added for editing), FState::StateToDna(archetype) of its face state to
	 * OutStateDna: the purely local DNA the editor builds without the cloud (neutral joints + meshes from the state). Returns JSON.
	 */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static FString ExportArchetypeAndStateDna(UMetaHumanCharacter* Character, const FString& OutArchetypeDna, const FString& OutStateDna);

	/**
	 * Writes BaseDna with its joint behaviour replaced (this is the browser-side "apply predicted rig" step):
	 * joint row/column counts and the joint-group structure (LODs, input, output and joint indices) are copied from
	 * LayoutDna (a cloud JointsOnly DNA; empty = BaseDna), the joint-group values come from ValuesFile
	 * (float32, all groups concatenated in LayoutDna group order, row-major per group). Everything else (neutral joints,
	 * meshes, skin weights, PSD/GUI/animated maps, RBF solvers and poses) is BaseDna's; RBF pose joint outputs are
	 * derived from the joint groups by the DNA reader. Returns JSON.
	 */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static FString WriteDnaWithJointBehavior(const FString& BaseDna, const FString& LayoutDna, const FString& ValuesFile, const FString& OutDna);

	/**
	 * Engine RigLogic on two DNAs for the same K raw-control vectors (ControlsFile: float32 K x NumRawControls);
	 * writes OutFile float32 K x 6: max |dT| (cm), max |dR| (deg), max |dS|, and the joint index of each maximum. Returns JSON with overall maxima.
	 */
	UFUNCTION(BlueprintCallable, Category = "MwhRigLab")
	static FString CompareRigLogic(const FString& DnaA, const FString& DnaB, const FString& ControlsFile, const FString& OutFile, int32 LOD = 0);
};
