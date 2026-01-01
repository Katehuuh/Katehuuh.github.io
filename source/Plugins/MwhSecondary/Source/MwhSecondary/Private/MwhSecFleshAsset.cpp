#include "MwhSecFleshAsset.h"

int32 UMwhSecFleshAsset::RegionOfHandle(int32 Handle) const
{
	for (int32 Region = 0; Region < Regions.Num(); ++Region)
	{
		if (Handle >= Regions[Region].FirstHandle && Handle < Regions[Region].FirstHandle + Regions[Region].NumHandles)
		{
			return Region;
		}
	}
	return INDEX_NONE;
}

FString UMwhSecFleshAsset::Describe() const
{
	FString Out = FString::Printf(TEXT("%d handles, %d edges, %d moved vertices, %d colliders"), NumHandles(), Edges.Num(), Vertices.Num(), Colliders.Num());
	for (const FMwhSecFleshRegion& Region : Regions)
	{
		Out += FString::Printf(TEXT("; %s: %d handles, rim %d"), *Region.Name.ToString(), Region.NumHandles, Region.RimVertices.Num());
	}
	return Out;
}
