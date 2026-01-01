#pragma once

#include "CoreMinimal.h"

/** Small geometry shared by the solvers (one definition for every file of the module, whatever the build unit) */
namespace MwhSec
{
	FORCEINLINE FVector3f Lerp3(const FVector3f& A, const FVector3f& B, float Alpha)
	{
		return A + (B - A) * Alpha;
	}

	/** The point of segment AB nearest to P, as a parameter in 0..1 */
	FORCEINLINE float SegmentParameter(const FVector3f& P, const FVector3f& A, const FVector3f& B)
	{
		const FVector3f AB = B - A;
		const float Length2 = AB.SizeSquared();
		return Length2 > 1.e-8f ? FMath::Clamp(FVector3f::DotProduct(P - A, AB) / Length2, 0.f, 1.f) : 0.f;
	}
}
