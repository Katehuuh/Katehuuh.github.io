#include "MwhHairSimAsset.h"

bool UMwhHairSimAsset::SimulatesAtLOD(int32 LODIndex) const
{
	for (const FMwhHairSimGroup& Group : Groups)
	{
		if (Group.bEnableSimulation && Group.HasGuides() && Group.LODSimulation.IsValidIndex(LODIndex) && Group.LODSimulation[LODIndex])
		{
			return true;
		}
	}
	return false;
}
