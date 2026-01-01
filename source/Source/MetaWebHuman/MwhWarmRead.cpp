#include "MwhWarmRead.h"

#include "GenericPlatform/GenericPlatformFile.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/Paths.h"
#include "MwhPage.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "RHIShaderPlatform.h"
#include "RHIStrings.h"
#include "Tasks/Task.h"

namespace
{
	TAutoConsoleVariable<int32> CVarWarmReads(TEXT("mwh.Start.WarmReads"), 1,
		TEXT("1 (the default): in the browser the models' big files are read in large pieces, side by side with the start of the models, before their libraries read "
			"them in small ones. 2: natively too (a test). 0: the libraries' reads alone, as before cycle 8. (The shaders' code does not go by it in the browser: "
			"r.ShaderCodeLibrary.PreloadShaderMaps 0 reads it ahead once the tools are ready, 1 leaves it to the engine's start, as before cycle 8)"),
		ECVF_Default);
}

static void ReadAhead(const TCHAR* Label, TArray<FString>&& Files, bool bSkipMissing)
{
	UE::Tasks::Launch(UE_SOURCE_LOCATION, [Label = FString(Label), Files = MoveTemp(Files), bSkipMissing]()
		{
			// (the file layer's first access to a file brings its first two pieces whatever is asked, so the first read is those two)
			constexpr int64 First = 2 * 1024 * 1024;
			constexpr int64 Piece = 16 * 1024 * 1024;
			const double Begin = FPlatformTime::Seconds();
			TArray<uint8> Bytes;
			int64 Total = 0;
			int32 Failed = 0;
			int32 Missing = 0;
			IPlatformFile& Layer = FPlatformFileManager::Get().GetPlatformFile();
			for (const FString& File : Files)
			{
				if (bSkipMissing && !Layer.FileExists(*File))
				{
					++Missing;
					continue;
				}
				const TUniquePtr<IFileHandle> Handle(Layer.OpenRead(*File));
				const int64 Size = Handle ? Handle->Size() : 0;
				Bytes.SetNumUninitialized(int32(FMath::Max<int64>(Bytes.Num(), FMath::Min(Size, Piece))), EAllowShrinking::No);
				int64 At = 0;
				while (At < Size)
				{
					const int64 Num = FMath::Min(At == 0 ? First : Piece, Size - At);
					if (!Handle->Read(Bytes.GetData(), Num))
					{
						break;
					}
					At += Num;
				}
				Total += At;
				// (a file that could not be read is the library's to report: it reads it itself)
				Failed += !Handle || At < Size ? 1 : 0;
			}
			MwhPage::Line(FString::Printf(TEXT("UE_RUN MWH_WARM_READ %s files=%d failed=%d mib=%.1f seconds=%.2f"), *Label, Files.Num() - Missing, Failed, double(Total) / 1048576.0,
				FPlatformTime::Seconds() - Begin));
		},
		UE::Tasks::ETaskPriority::BackgroundNormal);
}

void MwhWarmRead::Start(const TCHAR* Label, TArray<FString>&& Files)
{
	const int32 Mode = CVarWarmReads.GetValueOnGameThread();
#if PLATFORM_WASM
	const bool bOn = Mode != 0;
#else
	const bool bOn = Mode == 2;
#endif
	if (bOn)
	{
		ReadAhead(Label, MoveTemp(Files), /*bSkipMissing*/ false);
	}
}

void MwhWarmRead::StartShaders()
{
#if !PLATFORM_WASM
	if (CVarWarmReads.GetValueOnGameThread() != 2)
	{
		return;   // (a disk needs none of it)
	}
#endif
	static const IConsoleVariable* Preload = IConsoleManager::Get().FindConsoleVariable(TEXT("r.ShaderCodeLibrary.PreloadShaderMaps"));
	if (!Preload || Preload->GetInt() != 0)
	{
		return;   // (the engine holds every shader's code since its start)
	}
	// (the names ShaderCodeLibrary.cpp gives them: the global shaders, then one archive for each chunk of the cook that has materials)
	const FString End = FString::Printf(TEXT("-%s-%s.ushaderbytecode"), *LegacyShaderPlatformToShaderFormat(GMaxRHIShaderPlatform).ToString(),
		*FDataDrivenShaderPlatformInfo::GetName(GMaxRHIShaderPlatform).ToString());
	TArray<FString> Files = { FPaths::ProjectContentDir() / TEXT("ShaderArchive-Global") + End };
	constexpr int32 MostChunks = 100;
	for (int32 Chunk = 0; Chunk < MostChunks; ++Chunk)
	{
		Files.Add(FPaths::ProjectContentDir() / FString::Printf(TEXT("ShaderArchive-%s_Chunk%d"), FApp::GetProjectName(), Chunk) + End);
	}
	ReadAhead(TEXT("shaders"), MoveTemp(Files), /*bSkipMissing*/ true);
}
