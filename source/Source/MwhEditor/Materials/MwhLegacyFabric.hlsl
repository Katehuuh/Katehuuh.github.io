// PUBLIC STUB. The published build's fabric follows the graph of Epic's material, so its code is not published. This is a plain fabric on the same inputs: two cloth layers with a
// tiled normal and tone each, a fuzz towards the edges, metal parts. MwhLegacyFabric.cpp puts the two blocks into the two Custom nodes of M_MwhLegacyFabric.
//== NORMAL
float InB = Mask.b * UseB;
float3 D = lerp(float3(DetailNormal.xy * DetailNormalStrength * UseDetailNormal, DetailNormal.z), float3(B_DetailNormal.xy * B_DetailNormalStrength * B_UseDetailNormal, B_DetailNormal.z), InB);
return normalize(float3(NormalMap.xy * NormalStrength + D.xy, NormalMap.z * D.z));
//== SHADE
float InB = Mask.b * UseB;
float InC = AO.a * UseC;
float ToneA = 4 * lerp(0.5, DetailVariation.r, DetailVariationStrength * UseDetailVariation) * lerp(0.5, MacroVariation.r, MacroStrength * UseMacro);
float ToneB = 4 * lerp(0.5, B_DetailVariation.r, B_DetailVariationStrength * B_UseDetailVariation) * lerp(0.5, B_MacroVariation.r, B_MacroStrength * B_UseMacro);
float3 Color = lerp(lerp(Color1, Color2, Mask.g * Color2Alpha) * ToneA, lerp(ColorB, Color2, Mask.g) * ToneB, InB);
Color = lerp(Color, pow(max(Color, 1e-5), FuzzExp), lerp(Fuzz, B_Fuzz, InB) * Facing);
Color = lerp(Color, ColorC, InC);
OcclusionOut = AO.r;
MetallicOut = CMetalness * InC;
RoughnessOut = lerp(AO.g * lerp(RoughnessMult, B_RoughnessMult, InB), CRoughness, InC);
SpecularOut = lerp(lerp(SpecLow, B_SpecLow, InB), CSpecular, InC);
return Color;
