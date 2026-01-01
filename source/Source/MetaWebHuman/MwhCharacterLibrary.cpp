#include "MwhCharacterLibrary.h"

#include "Engine/Texture2D.h"
#include "ImageUtils.h"
#include "Misc/DateTime.h"
#include "Misc/Guid.h"
#include "MwhIOUtil.h"

TSharedPtr<FMwhSavedCharacter> FMwhCharacterLibrary::Find(int32 Id) const
{
	const TSharedRef<FMwhSavedCharacter>* Found = Characters.FindByPredicate([Id](const TSharedRef<FMwhSavedCharacter>& C) { return C->Id == Id; });
	return Found ? TSharedPtr<FMwhSavedCharacter>(*Found) : nullptr;
}

TSharedPtr<FMwhSavedCharacter> FMwhCharacterLibrary::FindIndex(int32 Index) const
{
	if (Index < FirstIndex)
	{
		return nullptr;
	}
	const TSharedRef<FMwhSavedCharacter>* Found = Characters.FindByPredicate([Index](const TSharedRef<FMwhSavedCharacter>& C) { return C->Index == Index; });
	return Found ? TSharedPtr<FMwhSavedCharacter>(*Found) : nullptr;
}

TSharedPtr<FMwhSavedCharacter> FMwhCharacterLibrary::FindKey(const FString& Key) const
{
	const TSharedRef<FMwhSavedCharacter>* Found = Characters.FindByPredicate([&Key](const TSharedRef<FMwhSavedCharacter>& C) { return C->Key == Key; });
	return Found ? TSharedPtr<FMwhSavedCharacter>(*Found) : nullptr;
}

TSharedPtr<FMwhSavedCharacter> FMwhCharacterLibrary::FindName(const FString& Name) const
{
	const FString Spaced = Name.Replace(TEXT("_"), TEXT(" "));
	const TSharedRef<FMwhSavedCharacter>* Found = Characters.FindByPredicate([&Name, &Spaced](const TSharedRef<FMwhSavedCharacter>& C)
		{
			return C->bListed && (C->Name.Equals(Name, ESearchCase::IgnoreCase) || C->Name.Equals(Spaced, ESearchCase::IgnoreCase));
		});
	return Found ? TSharedPtr<FMwhSavedCharacter>(*Found) : nullptr;
}

bool FMwhCharacterLibrary::HasPreset(const FString& Search) const
{
	return Characters.ContainsByPredicate([&Search](const TSharedRef<FMwhSavedCharacter>& C)
		{
			return C->bListed && C->bPreset && (Search.IsEmpty() || C->Name.Contains(Search, ESearchCase::IgnoreCase));
		});
}

FString FMwhCharacterLibrary::NewKey()
{
	return FGuid::NewGuid().ToString(EGuidFormats::DigitsLower);
}

FString FMwhCharacterLibrary::UniqueName(const FString& Name, int32 Except, const FString& Beside) const
{
	const FString Wanted = Name.TrimStartAndEnd().Left(MaxNameLength);
	auto IsTaken = [this, Except, &Beside](const FString& Candidate)
	{
		return (!Beside.IsEmpty() && Candidate.Equals(Beside, ESearchCase::IgnoreCase)) || Characters.ContainsByPredicate([&Candidate, Except](const TSharedRef<FMwhSavedCharacter>& C)
			{
				return C->bListed && C->Id != Except && C->Name.Equals(Candidate, ESearchCase::IgnoreCase);
			});
	};
	if (!IsTaken(Wanted))
	{
		return Wanted;
	}
	// ("Ada 2" again: "Ada 3", not "Ada 2 2")
	FString Stem = Wanted;
	FString Front, Number;
	if (Wanted.Split(TEXT(" "), &Front, &Number, ESearchCase::CaseSensitive, ESearchDir::FromEnd) && Number.IsNumeric() && !Front.IsEmpty() && Number.Len() <= 4)
	{
		Stem = Front;
	}
	for (int32 Count = 2;; ++Count)
	{
		const FString Tail = FString::Printf(TEXT(" %d"), Count);
		const FString Candidate = Stem.Left(MaxNameLength - Tail.Len()) + Tail;
		if (!IsTaken(Candidate))
		{
			return Candidate;
		}
	}
}

TSharedRef<FMwhSavedCharacter> FMwhCharacterLibrary::Add(const FString& Name, const TSharedPtr<const TArray<uint8>>& File)
{
	const TSharedRef<FMwhSavedCharacter> Character = MakeShared<FMwhSavedCharacter>();
	Character->Id = NextId++;
	Character->Key = NewKey();
	Character->Name = UniqueName(Name);
	const FDateTime Now = FDateTime::UtcNow();
	Character->At = Now.ToUnixTimestamp() * 1000 + Now.GetMillisecond();
	SetFile(*Character, File);
	Characters.Insert(Character, 0);
	return Character;
}

void FMwhCharacterLibrary::SetFile(FMwhSavedCharacter& Character, const TSharedPtr<const TArray<uint8>>& File)
{
	Character.File = File;
	Character.FileKey = NewKey();
	Character.Index = NextIndex++;
	++Revision;
}

FMwhLibraryStep FMwhCharacterLibrary::Take(const FMwhLibraryStep& Step)
{
	FMwhLibraryStep Back = Step;
	if (const TSharedPtr<FMwhSavedCharacter> Character = Step.Id != 0 ? Find(Step.Id) : nullptr)
	{
		Back.Name = Character->Name;
		Back.bListed = Character->bListed;
		Back.bPreset = Character->bPreset;
		Character->bListed = Step.bListed;
		Character->bPreset = Step.bPreset;
		// (another one may have taken the name meanwhile)
		Character->Name = Step.bListed ? UniqueName(Step.Name, Step.Id) : Step.Name;
		++Revision;
	}
	return Back;
}

void FMwhCharacterLibrary::DropDeleted(TFunctionRef<bool(const FMwhSavedCharacter&)> Keep)
{
	Characters.RemoveAll([&Keep](const TSharedRef<FMwhSavedCharacter>& C) { return !C->bListed && !Keep(*C); });
}

bool FMwhCharacterLibrary::IsFileShared(const FMwhSavedCharacter& Character) const
{
	return Characters.ContainsByPredicate([&Character](const TSharedRef<FMwhSavedCharacter>& C) { return C->Id != Character.Id && C->FileKey == Character.FileKey; });
}

TArray<uint8> FMwhCharacterLibrary::LineOf(const FMwhSavedCharacter& Character)
{
	const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetStringField(TEXT("key"), Character.Key);
	Root->SetStringField(TEXT("file"), Character.FileKey);
	Root->SetStringField(TEXT("name"), Character.Name);
	Root->SetBoolField(TEXT("preset"), Character.bPreset);
	Root->SetNumberField(TEXT("at"), double(Character.At));
	TArray<uint8> Line;
	MwhIO::AppendUtf8(Line, MwhIO::PrettyJson(Root));
	return Line;
}

bool FMwhCharacterLibrary::AddKept(const TArray<uint8>& Line, TArray<uint8>&& FacePng, TArray<uint8>&& BodyPng)
{
	const TSharedPtr<FJsonObject> Root = MwhIO::ParseJson(MwhIO::FromUtf8(Line));
	const TSharedRef<FMwhSavedCharacter> Character = MakeShared<FMwhSavedCharacter>();
	if (!Root.IsValid() || !Root->TryGetStringField(TEXT("key"), Character->Key) || !Root->TryGetStringField(TEXT("file"), Character->FileKey)
		|| !Root->TryGetStringField(TEXT("name"), Character->Name) || Character->Key.IsEmpty() || Character->FileKey.IsEmpty())
	{
		return false;
	}
	double At = 0.0;
	Root->TryGetNumberField(TEXT("at"), At);
	Root->TryGetBoolField(TEXT("preset"), Character->bPreset);
	Character->At = int64(At);
	Character->Id = NextId++;
	Character->Index = NextIndex++;
	Character->Name = UniqueName(Character->Name.IsEmpty() ? FString(TEXT("MetaHuman")) : Character->Name);
	auto PictureOf = [](TArray<uint8>&& Png)
	{
		TSharedPtr<FMwhCharacterPicture> Picture;
		if (!Png.IsEmpty())
		{
			Picture = MakeShared<FMwhCharacterPicture>();
			Picture->Png = MoveTemp(Png);
		}
		return Picture;
	};
	Character->Face = PictureOf(MoveTemp(FacePng));
	Character->Body = PictureOf(MoveTemp(BodyPng));
	Characters.Add(Character);
	++Revision;
	return true;
}

void FMwhCharacterLibrary::SortKept()
{
	Characters.StableSort([](const TSharedRef<FMwhSavedCharacter>& A, const TSharedRef<FMwhSavedCharacter>& B) { return A->At > B->At; });
	++Revision;
}

TArray<FColor> FMwhCharacterLibrary::CutSquare(const TArray<FColor>& Frame, int32 Width, int32 Height, const FVector2D& Middle, double Side, int32 Size, int32& OutSize)
{
	TArray<FColor> Out;
	OutSize = FMath::Clamp(FMath::FloorToInt32(Side), 1, FMath::Max(Size, 1));
	if (Width <= 0 || Height <= 0 || Frame.Num() != Width * Height || Side < 1.0)
	{
		OutSize = 0;
		return Out;
	}
	Out.SetNumUninitialized(OutSize * OutSize);
	const double Step = Side / OutSize;
	const FVector2D Corner(Middle.X - Side * 0.5, Middle.Y - Side * 0.5);
	// (each pixel is the mean of those of the frame it covers)
	auto First = [Step](double From, int32 Cell) { return FMath::FloorToInt32(From + Cell * Step); };
	for (int32 Y = 0; Y < OutSize; ++Y)
	{
		const int32 Y0 = First(Corner.Y, Y), Y1 = FMath::Max(First(Corner.Y, Y + 1), Y0 + 1);
		for (int32 X = 0; X < OutSize; ++X)
		{
			const int32 X0 = First(Corner.X, X), X1 = FMath::Max(First(Corner.X, X + 1), X0 + 1);
			int32 R = 0, G = 0, B = 0, Num = 0;
			for (int32 V = Y0; V < Y1; ++V)
			{
				const FColor* Row = Frame.GetData() + int64(FMath::Clamp(V, 0, Height - 1)) * Width;
				for (int32 U = X0; U < X1; ++U)
				{
					const FColor& C = Row[FMath::Clamp(U, 0, Width - 1)];
					R += C.R;
					G += C.G;
					B += C.B;
					++Num;
				}
			}
			Out[Y * OutSize + X] = FColor(uint8(R / Num), uint8(G / Num), uint8(B / Num), 255);
		}
	}
	return Out;
}

UTexture2D* FMwhCharacterLibrary::TextureOf(const TSharedPtr<FMwhCharacterPicture>& Picture)
{
	if (!Picture.IsValid() || Picture->Texture.IsValid() || Picture->bFailed || Picture->Png.IsEmpty())
	{
		return Picture.IsValid() ? Picture->Texture.Get() : nullptr;
	}
	static uint64 ReadInFrame = 0;
	if (ReadInFrame == GFrameCounter)
	{
		return nullptr;
	}
	ReadInFrame = GFrameCounter;
	UTexture2D* Texture = FImageUtils::ImportBufferAsTexture2D(Picture->Png);
	Picture->bFailed = Texture == nullptr;
	if (Texture)
	{
		Texture->Filter = TF_Bilinear;
		Texture->NeverStream = true;
		Picture->Texture.Reset(Texture);
	}
	return Texture;
}
