using UnrealBuildTool;

public class MwhEditor : ModuleRules
{
	public MwhEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PrivateDependencyModuleNames.AddRange(new string[] { "Core", "CoreUObject", "Engine", "UnrealEd", "AssetRegistry", "AssetTools", "Json", "JsonUtilities",
			"Projects", "ImageCore", "MaterialEditor", "EditorScriptingUtilities", "RigLogicModule", "RigLogicLib", "MetaWebHuman",
			// animation blueprints and clips read by MwhAnimData
			"AnimGraph", "BlueprintGraph", "AnimGraphRuntime",
			// the Creator's own data and code, read in the editor only: presets, settings structs, its texture synthesizer and appliers
			"MetaHumanCharacter", "MetaHumanCharacterEditor", "MetaHumanCoreTechLib", "MetaHumanSDKRuntime",
			// P5: the Creator's wardrobe (its items, collections and pipelines), grooms and their bindings, outfits
			"MetaHumanCharacterPalette", "MetaHumanDefaultPipeline", "MetaHumanDefaultEditorPipeline", "HairStrandsCore",
			"ChaosOutfitAssetEngine", "ChaosClothAssetEngine", "MeshDescription", "SkeletalMeshDescription", "StaticMeshDescription", "TargetPlatform", "AnimationCore",
			// P5: the sample outfits (pieces merged as dynamic meshes, MeshResizing's RBF weights)
			"GeometryCore", "GeometryFramework", "MeshConversion", "GeometryScriptingCore", "GeometryScriptingEditor", "MeshResizingCore",
			// P5: the Creator's outfit resize graph read as data (-Mode=ResizeGraph)
			"DataflowCore", "DataflowEngine", "Chaos",
			// H1: the hair simulation's assets linked into the groom library (-Mode=HairSim)
			"MwhHairSim",
			// the outfits' clothing assets for Chaos cloth (-Mode=Secondary and LegacyCloth: MwhSecondary's builder)
			"MwhSecondary", "MwhSecondaryEditor", "ClothingSystemRuntimeCommon", "ClothingSystemRuntimeInterface" });
	}
}
