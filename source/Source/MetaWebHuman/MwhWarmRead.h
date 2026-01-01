// The models' big files, read ahead of the libraries that parse them (the browser).
// Epic's libraries read a file 1 MiB at a time at offsets that lie across the file layer's own 1 MiB pieces. In the browser each such read is a trip to
// the page's data worker and brings two pieces, one of them for the second time: 40 to 70 ms a MiB, one read after the other, 5 of the 9 s the models take
// there. The file layer keeps every piece it was given for the page's life, so a file that was read here in a few large reads costs the library none.
#pragma once

#include "CoreMinimal.h"

namespace MwhWarmRead
{
	/** Reads the files one after another on a task of its own and lets go of their bytes (mwh.Start.WarmReads; natively nothing, the disk needs none of it) */
	void Start(const TCHAR* Label, TArray<FString>&& Files);

	/** The rest of the cook's shader archives, once the tools are ready: where a shader is read when it is made (r.ShaderCodeLibrary.PreloadShaderMaps 0), the
	 *  first use of a tool would else wait for a piece of them in the middle of a frame */
	void StartShaders();
}
