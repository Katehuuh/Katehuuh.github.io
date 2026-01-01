// MetaWebHuman cloud bake helpers. Editor-only, used from Python (unreal.MwhBakeLibrary.*).
#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "MwhBakeLibrary.generated.h"

class UMetaHumanCharacter;

UCLASS()
class UMwhBakeLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/**
	 * Non-interactive cloud login check (EOS persistent auth with EOS_LF_NO_USER_INTERFACE, never opens a browser).
	 * Returns JSON: {"logged_in": bool, "seconds": float, "timed_out": bool}
	 */
	UFUNCTION(BlueprintCallable, Category = "MwhBake")
	static FString CheckCloudLogin(float TimeoutSeconds = 90.f);

	/**
	 * Requests ONE face texture source for a high-frequency index through Epic's own
	 * FFaceTextureSynthesisServiceRequest (DDC first, then the cloud) and writes the returned bytes
	 * unchanged (PNG as downloaded, tone independent) to OutFile (written as OutFile.part then renamed).
	 * TextureType is the EFaceTextureType index: 0 Basecolor, 1-3 CM1-3, 4 Normal, 5-7 WM1-3, 8 Cavity.
	 * Resolution: 2048, 4096 or 8192.
	 * Returns JSON: {"ok", "bytes", "seconds", "went_to_cloud", "error", "timed_out"}
	 */
	UFUNCTION(BlueprintCallable, Category = "MwhBake")
	static FString DownloadFaceTextureRaw(int32 HighFrequencyIndex, int32 TextureType, int32 Resolution, const FString& OutFile, float TimeoutSeconds = 900.f);

	/** Same as the editor's "create from preset": copies face/body state, DNA, skin, makeup, eyes, head model. Character must be added for edit. */
	UFUNCTION(BlueprintCallable, Category = "MwhBake")
	static bool InitializeFromPreset(UMetaHumanCharacter* Character, UMetaHumanCharacter* Preset);

	/**
	 * Writes the current face editing state of an edited character to OutDir:
	 *   face_state.bin (FState::Serialize), coefficients.f32, bind_pose.f32 (raw, DNA space),
	 *   state_vertices.f32 / state_normals.f32 (FState::Evaluate, all DNA meshes concatenated), gizmos.f32, landmarks.f32
	 * and returns a JSON summary (counts, model id, HF variant, scales).
	 */
	UFUNCTION(BlueprintCallable, Category = "MwhBake")
	static FString ExportFaceState(UMetaHumanCharacter* Character, const FString& OutDir);

	/** Writes the DNA / state buffers stored in a character asset (no editing needed): <Prefix>face.dna, <Prefix>body.dna, <Prefix>face_state.bin, <Prefix>body_state.bin. Returns JSON. */
	UFUNCTION(BlueprintCallable, Category = "MwhBake")
	static FString ExportStoredBuffers(UMetaHumanCharacter* Character, const FString& OutDir, const FString& Prefix);

	/** FState::Randomize(Magnitude) on the edited face, then CommitFaceState. */
	UFUNCTION(BlueprintCallable, Category = "MwhBake")
	static bool RandomizeFace(UMetaHumanCharacter* Character, float Magnitude);

	/**
	 * Blends the edited face towards the given preset characters' stored face states (FState::BlendPresets), then CommitFaceState.
	 * BlendOption: 0 Proportions, 1 Features, 2 Both. RegionIndex: -1 = whole face, else a face gizmo/region index.
	 */
	UFUNCTION(BlueprintCallable, Category = "MwhBake")
	static bool BlendFacePresets(UMetaHumanCharacter* Character, const TArray<UMetaHumanCharacter*>& Presets, const TArray<float>& Weights, int32 BlendOption = 2, int32 RegionIndex = -1, bool bSymmetric = true);

	/** Sets the face state's high-frequency variant (the same index as skin FaceTextureIndex), then CommitFaceState. Returns false if out of range. */
	UFUNCTION(BlueprintCallable, Category = "MwhBake")
	static bool SetFaceHighFrequencyVariant(UMetaHumanCharacter* Character, int32 Variant);

	/**
	 * Writes the face texture that is stored in the character asset (what the editor keeps after a download: albedo maps are
	 * re-synthesized locally with the skin tone, normal/cavity maps are the decoded download) as a PNG. Returns JSON.
	 */
	UFUNCTION(BlueprintCallable, Category = "MwhBake")
	static FString ExportStoredFaceTexture(UMetaHumanCharacter* Character, int32 TextureType, const FString& OutPng);

	/** Reads a .dna file (all layers) and returns JSON: name, lods, joints, blend shape channels, animated maps, PSDs, controls, meshes (name + LOD0 vertex count). */
	UFUNCTION(BlueprintCallable, Category = "MwhBake")
	static FString DescribeDNA(const FString& DnaFile);

	/** JSON: num_gizmos, num_landmarks, num_hf_variants, hf_variant, face_scale. */
	UFUNCTION(BlueprintCallable, Category = "MwhBake")
	static FString GetFaceStateInfo(UMetaHumanCharacter* Character);
};
