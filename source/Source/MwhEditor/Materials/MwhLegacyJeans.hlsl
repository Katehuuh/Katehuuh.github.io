// Follows Epic's own code or material graph step by step: under Epic's terms (the Unreal Engine EULA), not under this repository's MIT licence (LICENSE).
// The legacy Jeans' denim: Epic's M_jeans_nrm_custom_master as its graph computes it (read with -Mode=MaterialDump). MwhLegacyFabric.cpp puts the two blocks into the two Custom
// nodes of M_MwhLegacyJeans. Left out: the roughness mask (it weighs 0.15) and the plain weave's normal under the denim's own.
// FabricDetail 0 is the look of cycle 7 (mwh.Outfit.FabricDetail): the colour map as it is, a flat roughness, the garment's normal map alone.
#define MWH_FLAT float3(0, 0, 1)
#define MWH_FLATTEN(N, F) lerp((N), MWH_FLAT, (F))
#define MWH_BLEND(B, A) normalize(float3((B).xy, (B).z + 1) * dot(float3((B).xy, (B).z + 1), (A) * float3(-1, -1, 1)) - (A) * float3(-1, -1, 1) * ((B).z + 1))
// (the mask and the occlusion map carry a gamma where Epic's do; cycle 7 read them raw)
#define MWH_STORED(C) lerp(12.92 * (C), 1.055 * pow(max((C), 1e-6), 1 / 2.4) - 0.055, step(0.0031308, (C)))
#define MWH_READ(C, Srgb) lerp((C), MWH_STORED(C), FabricDetail < 0.5 ? (Srgb) : 0)
//== NORMAL
if (FabricDetail < 0.5)
{
	return NormalMap;
}
float3 Own = MWH_FLATTEN(NormalMap, 1 - lerp(NormalGain, LeatherNormalGain, Mask.b));
float3 N = MWH_BLEND(Own, MWH_FLATTEN(FoldNormal, FoldFlatness));
N = MWH_BLEND(N, MWH_FLATTEN(WeaveNormal, WeaveFlatness));
N = MWH_BLEND(N, MWH_FLATTEN(FuzzNormal, FuzzFlatness));
float Solid = max(Mask.b, saturate(Mask.g + AO.b));
return normalize(lerp(N, Own, Solid));
//== SHADE
float3 M = MWH_READ(Mask.rgb, MaskSrgb), O = MWH_READ(AO.rgb, AOSrgb);
OcclusionOut = O.r;
if (FabricDetail < 0.5)
{
	MetallicOut = 0;
	RoughnessOut = Roughness;
	SpecularOut = 0.5;
	return lerp(lerp(lerp(lerp(Color2, Color1, saturate(O.g * 1.2)), ColorB, M.g), ColorC, M.b), Diffuse, DiffuseAmount);
}
float Metal = O.b, Leather = M.b;
// the threads of the seams (the engine's SmoothCurve with the tangents 0 and 35)
float Thread = saturate(33 * M.g * M.g * M.g);
float3 Map = lerp(Diffuse / max(DivFabric, 1e-4), 1, Thread);
float3 Cloth = Color1 * pow(max(Map, 1e-5), DiffusePower) * DiffuseMult;
Cloth = lerp(Cloth, Map * Color2 * StitchMult, Thread);
float3 Plain = lerp(lerp(Cloth, MetalTint * Diffuse, Metal), LeatherTint * pow(max(Diffuse, 1e-5), LeatherPower) * LeatherMult, Leather);
// the worn stripes, then the weave: its white threads (green) over its shade (red)
float3 Color = saturate(Plain * lerp(1, 0.5 + DetailDiffuse.r, DetailStrength * (1 - Leather - Metal)));
Color = lerp(lerp(Color * Weave.r, Color, Weave.g), Weave.r, Weave.g * WeaveWhite);
Color *= 1 + (clamp(FuzzMask.g, 0.5, 1) * Lines - 1) * (1 - Color);
float Solid = max(Leather, saturate(M.g + Metal));
float Rough = lerp(lerp(RoughLow, RoughHigh, saturate(dot(Plain, 0.3333))), MetalRoughness, Metal);
Rough = lerp(Rough, LeatherRoughness, Leather);
Rough = lerp(Rough, O.g * lerp(lerp(ClothRoughMult, MetalRoughMult, Metal), LeatherRoughMult, Leather), UseRoughMap);
MetallicOut = saturate(Metal * MetalMult);
RoughnessOut = saturate(FuzzMask.r + Rough);
SpecularOut = SpecBasic * lerp(Weave.r, 1, Solid);
return lerp(Color, Plain, Solid);
