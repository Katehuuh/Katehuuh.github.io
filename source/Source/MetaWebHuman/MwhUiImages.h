#pragma once

#include "CoreMinimal.h"

class UTexture2D;

/**
 * The Creator's picture tiles (Tools/ui_assets.py puts them in Content/MwhUi): loose PNG files the game reads when a panel first shows one,
 * so a visit that never opens that panel fetches nothing. The bytes are read on a worker (a file on the web is a fetch), decoded on the game
 * thread one picture a frame, and kept for the visit.
 */
namespace MwhUiImages
{
	/** The picture at Content/MwhUi/<RelPath>.png: null until it has been read and decoded (a widget asks again each frame it paints, so the
	 *  path is a view: no string is made for it once it is known) */
	UTexture2D* Get(FStringView RelPath);
	/** True for a picture that could not be read */
	bool Failed(FStringView RelPath);
}
