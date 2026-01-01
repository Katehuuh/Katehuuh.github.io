// Oodle's data codec as a DLL for the publish tool (Tools/shader_archive.py): the engine ships it as a static library only.
#include "oodle2.h"
__declspec(dllexport) long long mwh_decompress(const void* in, long long in_size, void* out, long long out_size)
{
	return OodleLZ_Decompress(in, in_size, out, out_size, OodleLZ_FuzzSafe_Yes, OodleLZ_CheckCRC_No, OodleLZ_Verbosity_None, 0, 0, 0, 0, 0, 0, OodleLZ_Decode_ThreadPhaseAll);
}
