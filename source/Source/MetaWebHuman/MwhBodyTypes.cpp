#include "MwhBodyTypes.h"

const TCHAR* MwhBodyTypes::FixedName(int32 Index)
{
	static const TCHAR* Names[NumFixed] = {
		TEXT("f_med_nrw"), TEXT("f_med_ovw"), TEXT("f_med_unw"), TEXT("f_srt_nrw"), TEXT("f_srt_ovw"), TEXT("f_srt_unw"),
		TEXT("f_tal_nrw"), TEXT("f_tal_ovw"), TEXT("f_tal_unw"), TEXT("m_med_nrw"), TEXT("m_med_ovw"), TEXT("m_med_unw"),
		TEXT("m_srt_nrw"), TEXT("m_srt_ovw"), TEXT("m_srt_unw"), TEXT("m_tal_nrw"), TEXT("m_tal_ovw"), TEXT("m_tal_unw") };
	return Index >= 0 && Index < NumFixed ? Names[Index] : TEXT("blendable");
}
