// Follows Epic's own code or material graph step by step: under Epic's terms (the Unreal Engine EULA), not under this repository's MIT licence (LICENSE).
// The legacy garments' and our own garments' fabric: Epic's M_fabric_simpler as its graph computes it (read with -Mode=MaterialDump), its static switches as 0/1 numbers.
// MwhWardrobeDataCommandlet.cpp (MakeLegacyFabricMaster) puts the two blocks into the two Custom nodes of M_MwhLegacyFabric; every name used here is an input made there.
// FabricDetail 0 is the look of cycle 7 (mwh.Outfit.FabricDetail): material A and B, one micro normal each, twice the variation as an overlay, a flat specular.
#define MWH_FLAT float3(0, 0, 1)
#define MWH_STRENGTH(N, S) lerp(MWH_FLAT, (N), (S))
#define MWH_BLEND(B, A) normalize(float3((B).xy, (B).z + 1) * dot(float3((B).xy, (B).z + 1), (A) * float3(-1, -1, 1)) - (A) * float3(-1, -1, 1) * ((B).z + 1))
// (the mask and the occlusion map carry a gamma where Epic's do; cycle 7 read them raw. <number>Was: cycle 7's value where it differs, a number the garment's instance has from its parent; below 0: the same)
#define MWH_STORED(C) lerp(12.92 * (C), 1.055 * pow(max((C), 1e-6), 1 / 2.4) - 0.055, step(0.0031308, (C)))
#define MWH_READ(C, Srgb) lerp((C), MWH_STORED(C), FabricDetail < 0.5 ? (Srgb) : 0)
//== NORMAL
float InB = MWH_READ(Mask.b, MaskSrgb) * UseB;
if (FabricDetail < 0.5)
{
	float3 D = lerp(float3(DetailNormal.xy * DetailNormalStrength * UseDetailNormal, DetailNormal.z), float3(B_DetailNormal.xy * B_DetailNormalStrength * B_UseDetailNormal, B_DetailNormal.z), InB);
	return normalize(float3(NormalMap.xy * (NormalStrengthWas < 0 ? NormalStrength : NormalStrengthWas) + D.xy, NormalMap.z * D.z));
}
float Thread = Stitch.r * UseStitch;
// the garment's map; at the stitches once more on itself
float3 Base = MWH_STRENGTH(NormalMap, NormalStrength);
Base = MWH_BLEND(Base, lerp(MWH_FLAT, MWH_STRENGTH(Base, StitchNormalStrength), Thread));
// the layers' weave (none on a thread), the pilling, the wrinkles
float3 A = lerp(MWH_STRENGTH(DetailNormal, DetailNormalStrength * max(UseDetailNormal, AddDetailNormal)), MWH_FLAT, Thread);
float3 B = MWH_STRENGTH(B_DetailNormal, B_DetailNormalStrength * max(B_UseDetailNormal, B_AddDetailNormal));
float3 N = lerp(A, B, InB);
float3 Pill = float3(Pilling.xy * 2 - 1, 0);
Pill.z = sqrt(saturate(1 - dot(Pill.xy, Pill.xy)));
N = MWH_BLEND(N, lerp(MWH_STRENGTH(Pill, PillNormalStrength), MWH_FLAT, saturate(Thread + InB * PillNotOnB)));
N = MWH_BLEND(N, MWH_STRENGTH(WrinkleNormal, WrinkleStrength));
N = lerp(N, MWH_FLAT, AO.a * UseC);
return MWH_BLEND(Base, N);
//== SHADE
float3 M = MWH_READ(Mask.rgb, MaskSrgb), O = MWH_READ(AO.rgb, AOSrgb);
OcclusionOut = O.r;
#define MWH_OVERLAY(B, S) lerp(2 * (B) * (S), 1 - 2 * (1 - (B)) * (1 - (S)), step(0.5, (B)))
float InB = M.b * UseB;
float InC = AO.a * UseC;
float3 Color, Raised;
float FuzzNow, Spec, Rough, Metal;
if (FabricDetail < 0.5)
{
	float VA = 4 * lerp(0.5, DetailVariation.b, DetailVariationStrength * UseDetailVariation) * lerp(0.5, MacroVariation.b, MacroStrength * UseMacro);
	float VB = 4 * lerp(0.5, B_DetailVariation.b, B_DetailVariationStrength * B_UseDetailVariation) * lerp(0.5, B_MacroVariation.b, B_MacroStrength * B_UseMacro);
	Color = lerp(lerp(Color1, Color2, M.g * Color2Alpha) * VA, lerp(ColorB, Color2, M.g) * VB, InB);
	FuzzNow = lerp(Fuzz, B_Fuzz, InB) * Facing;
	Rough = O.g * lerp(RoughnessMult, B_RoughnessMult, InB);
	Spec = lerp(SpecLow, B_SpecLow, InB);
	Metal = 0;
}
else
{
	float Thread = Stitch.r * UseStitch;
	// material A: the variation is the micro one (or the sculpted detail, the mask's alpha) under the macro one under the painted wear; it bends the colour (a power round 1), then overlays it
	float SA = lerp(DetailVariation.r, Mask.a, UseSculptDetail);
	float VA = lerp(0.5, SA, DetailVariationStrength * max(UseDetailVariation, AddDetailVariation));
	VA = MWH_OVERLAY(VA, lerp(0.5, MacroVariation.r, MacroStrength * max(UseMacro, AddMacro)));
	VA = MWH_OVERLAY(VA, lerp(0.5, M.r, WearStrength));
	float3 C1 = lerp(Color1, Color2, lerp(M.g * Color2Alpha, Thread, Color2FromStitch));
	float3 CA = C1 * lerp(1, DetailVariation.g * DetailColorScale, UseDetailColor);
	CA = lerp(CA, CA * CA, ColorMult);
	CA = pow(max(CA, 1e-5), VA < 0.5 ? lerp(VariationExpLow, 1, saturate(VA * 2)) : lerp(1, VariationExpHigh, saturate(VA * 2 - 1)));
	CA = MWH_OVERLAY(CA, lerp(0.5, VA, VariationBlend));
	CA = lerp(CA, Color2, Thread);
	// material B
	float SB = lerp(B_DetailVariation.r, Mask.a, B_UseSculptDetail);
	float VB = lerp(0.5, SB, B_DetailVariationStrength * max(B_UseDetailVariation, B_AddDetailVariation));
	VB = MWH_OVERLAY(VB, lerp(0.5, B_MacroVariation.r, B_MacroStrength * max(B_UseMacro, B_AddMacro)));
	VB = MWH_OVERLAY(VB, lerp(0.5, M.r, B_WearStrength));
	float3 CB = lerp(lerp(ColorB, lerp(Color2, Color1, BWhichColor), BUseAColor), Color2, M.g) * lerp(1, B_DetailVariation.g * B_DetailColorScale, B_UseDetailColor);
	CB = lerp(CB, CB * CB, B_ColorMult);
	CB = pow(max(CB, 1e-5), VB < 0.5 ? lerp(B_VariationExpLow, 1, saturate(VB * 2)) : lerp(1, B_VariationExpHigh, saturate(VB * 2 - 1)));
	CB = MWH_OVERLAY(CB, lerp(0.5, VB, B_VariationBlend));
	Color = lerp(CA, CB, InB);
	// the pilling's lint lightens
	Color = max(Color, Pilling.a * C1 * PillColorStrength);
	FuzzNow = lerp(Fuzz, B_Fuzz, Thread) * Facing;
	// (AnisoGloss: Epic's stretched highlight as a round one of the same strength)
	Rough = O.g * lerp(RoughnessMult * AnisoGloss, B_RoughnessMult * B_AnisoGloss, InB);
	Spec = lerp(SpecLow + SpecSpread * SA, B_SpecLow + B_SpecSpread * SB, InB);
	Metal = lerp(Metallic, B_Metallic, InB);
}
Raised = pow(max(Color, 1e-5), FabricDetail < 0.5 && FuzzExpWas >= 0 ? FuzzExpWas : FuzzExp);
Color = lerp(Color, Raised, FuzzNow);
// material C, the metal parts
float3 CC = lerp(ColorC, lerp(Color1, Color2, M.g), CUseAColor);
if (FabricDetail >= 0.5)
{
	CC = (CPearl > 0 ? lerp(Color1, Color2, M.g) + ColorC * CPearl : CC) * lerp(1, O.r, COcclusion);
}
Color = lerp(Color, CC, InC);
MetallicOut = lerp(Metal, lerp(CMetalness, O.b, CUseMetalMap), InC);
RoughnessOut = lerp(Rough, lerp(CRoughness, O.g, CUseRoughnessMap), InC);
SpecularOut = lerp(Spec, CSpecular, InC);
return Color;
