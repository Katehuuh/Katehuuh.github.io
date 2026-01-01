#include "MwhAnimTypes.h"

void UMwhFaceClip::Evaluate(double Time, bool bLoop, TArray<float>& OutValues) const
{
	const int32 NumCurves = Curves.Num();
	OutValues.SetNumZeroed(NumCurves);
	if (!HasValues())
	{
		return;
	}
	double Frame = Time * double(FrameRate);
	const double Last = double(NumFrames - 1);
	if (bLoop && Last > 0.0)
	{
		Frame = FMath::Fmod(Frame, Last);
		if (Frame < 0.0)
		{
			Frame += Last;
		}
	}
	Frame = FMath::Clamp(Frame, 0.0, Last);
	const int32 A = FMath::Min(int32(Frame), NumFrames - 1);
	const int32 B = FMath::Min(A + 1, NumFrames - 1);
	const float T = float(Frame - double(A));
	const uint16* RowA = Values.GetData() + int64(A) * NumCurves;
	const uint16* RowB = Values.GetData() + int64(B) * NumCurves;
	constexpr float Scale = 1.f / 65535.f;
	for (int32 Curve = 0; Curve < NumCurves; ++Curve)
	{
		OutValues[Curve] = FMath::Lerp(float(RowA[Curve]), float(RowB[Curve]), T) * Scale;
	}
}

float UMwhFaceClip::GetPeakTime() const
{
	if (!HasValues() || FrameRate <= 0.f)
	{
		return 0.f;
	}
	const int32 NumCurves = Curves.Num();
	int32 Best = 0;
	uint64 BestSum = 0;
	for (int32 Frame = 0; Frame < NumFrames; ++Frame)
	{
		uint64 Sum = 0;
		for (int32 Curve = 0; Curve < NumCurves; ++Curve)
		{
			Sum += Values[int64(Frame) * NumCurves + Curve];
		}
		if (Sum > BestSum)
		{
			BestSum = Sum;
			Best = Frame;
		}
	}
	return float(Best) / FrameRate;
}

namespace
{
	/** Name.Replace(" ", "").Equals(Key, IgnoreCase) without making the shortened name (a panel asks every frame) */
	bool EqualsWithoutSpaces(const FString& Name, const FString& Key)
	{
		int32 Next = 0;
		for (const TCHAR C : Name)
		{
			if (C != TEXT(' ') && (Next == Key.Len() || FCString::Strnicmp(&C, &Key[Next++], 1) != 0))
			{
				return false;
			}
		}
		return Next == Key.Len();
	}
}

int32 UMwhAnimLibrary::Find(const FString& NameOrRow) const
{
	return Clips.IndexOfByPredicate([&NameOrRow](const FMwhAnimClip& Clip)
		{
			return Clip.Name.Equals(NameOrRow, ESearchCase::IgnoreCase) || Clip.Row.Equals(NameOrRow, ESearchCase::IgnoreCase) || EqualsWithoutSpaces(Clip.Name, NameOrRow);
		});
}
