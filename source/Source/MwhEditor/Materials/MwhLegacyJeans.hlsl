// PUBLIC STUB. The published build's denim follows the graph of Epic's material, so its code is not published. This is a plain one: the garment's colour and normal map, one
// roughness. MwhLegacyFabric.cpp puts the two blocks into the two Custom nodes of M_MwhLegacyJeans.
//== NORMAL
return NormalMap;
//== SHADE
OcclusionOut = AO.r;
MetallicOut = 0;
RoughnessOut = Roughness;
SpecularOut = 0.5;
return Diffuse;
