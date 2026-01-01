using System.IO;
using UnrealBuildTool;

public class MetaWebHuman : ModuleRules
{
	public MetaWebHuman(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		// the editor module (MwhEditor) writes this module's data assets (vertex map, presets, skin model, texture sets)
		PublicIncludePaths.Add(ModuleDirectory);
		PublicDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine" });
		// (the visitor's own skin maps: MwhSkinMaps)
		PrivateDependencyModuleNames.Add("ImageCore");
		PrivateDependencyModuleNames.AddRange(new string[] { "InputCore", "RenderCore", "RHI", "Slate", "SlateCore", "Json", "JsonUtilities",
			// import and export (Docs/IMPORT_EXPORT.md): the skin maps as PNG files
			"ImageWrapper",
			"MwhCore", "RigLogicModule", "RigLogicLib",
			// P5: the Creator's grooms (groom components, bindings to the face mesh)
			"HairStrandsCore",
			// H1: the grooms' simulation: Epic's Niagara solver natively (its components are waited for in an editor build), the
			// MwhHairSim plugin's CPU solver where that one cannot run (the browser)
			"Niagara", "MwhHairSim",
			// the grooms' bindings hold the committed face's normals (as the Creator's bindings, built again after an edit)
			"MwhGroomBinding",
			// secondary motion (Docs/SM_INTEGRATION.md): soft tissue, the limb fix (with the engine's two-bone IK, for the reach test),
			// the body's colliders for the hair, the garments' Chaos cloth fitted to the body
			"MwhSecondary", "AnimationCore", "ClothingSystemRuntimeCommon", "ClothingSystemRuntimeInterface" });

		// (the web RHI's count of the draws it left out while their pipeline compiled: MwhPage::DrawsLeftOut)
		if (Target.Platform.ToString() == "Wasm")
		{
			PrivateDependencyModuleNames.Add("WebGPURHI");
		}
		// The Creator's picture tiles (Tools/ui_assets.py): loose PNG files a panel reads the first time it shows one (MwhUiImages)
		if (Target.Type == TargetType.Game || Target.Type == TargetType.Client)
		{
			string Ui = Path.Combine(Target.ProjectFile.Directory.FullName, "Content", "MwhUi");
			if (Directory.Exists(Ui))
			{
				foreach (string File in Directory.GetFiles(Ui, "*.png", SearchOption.AllDirectories))
				{
					RuntimeDependencies.Add(File, StagedFileType.NonUFS);
				}
				// (the eye presets' settings, Tools/ui_assets.py and the commandlet's -Mode=EyePresets)
				foreach (string File in Directory.GetFiles(Ui, "*.json", SearchOption.AllDirectories))
				{
					RuntimeDependencies.Add(File, StagedFileType.NonUFS);
				}
			}
		}

		// The face-rig model (Tools/rig_data.py) and the Creator's body mesh DNA (MwhAnimData -Mode=Copy): loose files read with
		// plain file I/O when a rig is first made (on the web, fetched on demand then)
		if (Target.Type == TargetType.Game || Target.Type == TargetType.Client)
		{
			string Rig = Path.Combine(Target.ProjectFile.Directory.FullName, "Content", "MwhRig");
			if (Directory.Exists(Rig))
			{
				foreach (string File in Directory.GetFiles(Rig, "*", SearchOption.AllDirectories))
				{
					if (!File.EndsWith(".uasset") && !File.EndsWith(".umap"))
					{
						RuntimeDependencies.Add(File, StagedFileType.NonUFS);
					}
				}
			}

			// The webcam's files (Tools/webcam/stage_assets.py: Epic's face networks, onnxruntime-web, the page script and its tables): loose files
			// the page reads only after the visitor turned the webcam on (Docs/WEBCAM_ROUND.md), so no byte of them is in the first view
			string Webcam = Path.Combine(Target.ProjectFile.Directory.FullName, "Content", "MwhWebcam");
			if (Directory.Exists(Webcam))
			{
				foreach (string File in Directory.GetFiles(Webcam, "*", SearchOption.AllDirectories))
				{
					RuntimeDependencies.Add(File, StagedFileType.NonUFS);
				}
			}
		}
	}
}
