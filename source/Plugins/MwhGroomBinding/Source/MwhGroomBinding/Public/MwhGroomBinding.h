#pragma once

#include "CoreMinimal.h"

class UGroomComponent;
class USkeletalMeshComponent;

/**
 * Groom bindings on a mesh whose shape changes at run time.
 *
 * A skeletal mesh groom binding built with a source mesh (the MetaHuman grooms' head meshes) holds, per root triangle, the
 * source shape's positions (transferred onto the target by UV) and the target's vertex normals at build time
 * (GroomBindingBuilder.cpp: the rest triangles' packed normals). The roots' frames turn from those rest normals to the
 * deformed mesh's normals, so a binding built on one face and shown on another turns every strand by the difference of the
 * two faces' normals at its root: lashes on a hooded lid hang down where a binding built on that face keeps them curled up.
 * The MetaHuman Creator builds its preview grooms' bindings again against the preview face after each edit. Every other part
 * of the binding depends on the source mesh, the groom and the target's topology and UVs only, so writing the rest normals
 * of the target as it is now gives what a new binding would hold, without building one.
 */
namespace MwhGroomBinding
{
	/**
	 * Call once a frame on the game thread with the groom components bound to Target and the serial of Target's shape (change
	 * it once the new shape's vertex buffers are uploaded, for example after a committed edit). Each root resource of the
	 * bindings (guides, strands, cards; every mesh LOD the target has) gets Target's normals on the render thread whenever the
	 * serial changes or the resource is (re)allocated or streams in more roots. mwh.Hair.BindNormals 0: nothing is written
	 * (the bindings keep the normals of the mesh they were built on).
	 */
	MWHGROOMBINDING_API void Update(TConstArrayView<UGroomComponent*> Grooms, USkeletalMeshComponent* Target, uint32 ShapeSerial);

	/**
	 * A check of the rig round: the groom's strands' deformed points as the GPU holds them (the last frame's), read back to
	 * <PathBase>_g<group>.bin (8 bytes per point, FPackedHairVertex: three half floats relative to the offset, the u coordinate,
	 * radius and type) and <PathBase>_g<group>.json (points, curves, the offset, the component's transform).
	 */
	MWHGROOMBINDING_API bool DumpStrandPoints(UGroomComponent* Groom, const FString& PathBase, FString& OutReport);
}
