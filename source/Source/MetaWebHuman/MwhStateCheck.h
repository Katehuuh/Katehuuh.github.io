#pragma once

#include "CoreMinimal.h"

/**
 * A serialized face or body state from outside (a character file, a link), looked over before Epic's reader gets it. That reader takes the sizes
 * and the vertex numbers it finds as they are: a landmark's number is an index into a table, a region's weights and vertex deltas are used
 * against the model's own counts (MetaHumanCreatorAPI::State::Deserialize, BodyShapeEditor::RestoreState). So a state is walked first, and let
 * through only when each block has the size the model's own state has, the numbers in it are finite and what counts or points stays inside.
 * A state of another layout than the model writes would be refused after it is read anyway (it does not write itself out as it came in).
 */
namespace MwhStateCheck
{
	/** Whether a face state is laid out as the model's own (Own: its committed state, serialized; NumHeadVertices: the head's at LOD 0, which the
	 *  landmarks are numbered in). True as well when Own is of a layout not known here: there is nothing to compare with then */
	bool FaceFits(TConstArrayView<uint8> State, TConstArrayView<uint8> Own, int32 NumHeadVertices);

	/** The same for a body state */
	bool BodyFits(TConstArrayView<uint8> State, TConstArrayView<uint8> Own);

	/** Whether two body states are one: every number that makes the body bit for bit; its vertices and the places of its joints, which are what the
	 *  model makes of those numbers, but for rounding (0.01 mm: joints turned one by one, another build of the page). False for a layout not known here */
	bool SameBody(TConstArrayView<uint8> A, TConstArrayView<uint8> B);

	/** A face state ends with what it reads of the body it sits on (the vertex normals): State gets From's in place of its own. False, State
	 *  untouched, when one of them is not laid out as a face state */
	bool TakeBodyNormals(TArray<uint8>& State, TConstArrayView<uint8> From);
}
