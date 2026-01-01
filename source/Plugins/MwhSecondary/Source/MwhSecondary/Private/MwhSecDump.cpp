// mwh.Sec.Dump <tag>: what a test needs to draw the tissue's field on the body at hand outside the game (Docs/CYCLE8.md, Tissue): the flesh asset's handles,
// moved vertices and weights (UMwhSecFleshAsset::AppendArrays: both fields), the body's LOD 0 at rest (bind space, where the morph targets act) and the
// solver's numbers of the body. The file: Saved/MwhP2/tissuedump_<tag>.bin, named arrays as AppendArrays writes them.

#include "CoreMinimal.h"
#include "Components/SkinnedMeshComponent.h"
#include "Engine/World.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhSecFleshAsset.h"
#include "MwhSecMeshAccess.h"
#include "MwhSecondaryComponent.h"
#include "Rendering/SkeletalMeshLODRenderData.h"
#include "UObject/UObjectIterator.h"

DEFINE_LOG_CATEGORY_STATIC(LogMwhSecDump, Log, All);

namespace MwhSecDump
{
	static void Dump(const TArray<FString>& Args)
	{
		const FString Tag = Args.IsValidIndex(0) ? Args[0] : FString(TEXT("tissue"));
		int32 Written = 0;
		for (TObjectIterator<UMwhSecondaryComponent> It; It; ++It)
		{
			UMwhSecondaryComponent* Component = *It;
			const UWorld* World = Component ? Component->GetWorld() : nullptr;
			const UMwhSecFleshAsset* Asset = Component ? Component->FleshAsset.Get() : nullptr;
			USkinnedMeshComponent* Body = Component ? Component->GetBody() : nullptr;
			if (!World || !World->IsGameWorld() || !Component->IsActive() || !Asset || !Body)
			{
				continue;
			}
			FString Error;
			MwhSec::FMeshRead Read;
			if (!Read.Init(*Body, Error))
			{
				UE_LOGF(LogMwhSecDump, Warning, "UE_RUN MWH_TISSUEDUMP tag=%ls failed: %ls", *Tag, *Error);
				continue;
			}
			TArray<uint8> Out;
			Asset->AppendArrays(Out);
			// ---- the solver's numbers of the body at hand
			const FMwhSecFleshSim& Flesh = Component->GetFlesh();
			UMwhSecFleshAsset::AppendArray(Out, "limits", 1, Flesh.GetLimits().GetData(), Flesh.GetLimits().Num());
			UMwhSecFleshAsset::AppendArray(Out, "depths", 1, Flesh.GetDepths().GetData(), Flesh.GetDepths().Num());
			// (the volume step's numbers of the body: per handle the drawn volume's gradient, cm2, and its share of the flank's way)
			UMwhSecFleshAsset::AppendArray(Out, "volume_gradient", 1, Flesh.GetVolumeGradient().GetData(), Flesh.GetVolumeGradient().Num() * 3);
			UMwhSecFleshAsset::AppendArray(Out, "flanks", 1, Flesh.GetFlanks().GetData(), Flesh.GetFlanks().Num());
			FString StateNames;
			TArray<float> States;
			for (const FMwhSecRegionState& State : Flesh.GetRegionStates())
			{
				StateNames += (StateNames.IsEmpty() ? TEXT("") : TEXT(",")) + State.Name.ToString();
				States.Append({ State.Size, State.Bulge, State.MaxDepth, State.Frequency, State.SwayFrequency, State.Mass, State.Volume, State.MaxLimit });
			}
			const FTCHARToUTF8 StateNamesUtf8(*StateNames);
			UMwhSecFleshAsset::AppendArray(Out, "state_names", 2, StateNamesUtf8.Get(), StateNamesUtf8.Length());
			// (per region: size, bulge, depth, Hz, sway Hz, mass, volume, limit)
			UMwhSecFleshAsset::AppendArray(Out, "states", 1, States.GetData(), States.Num());
			// ---- the body's LOD 0 at rest
			const int32 NumVertices = Read.NumVertices();
			TArray<FVector3f> Positions, Normals;
			Positions.SetNumUninitialized(NumVertices);
			Normals.SetNumUninitialized(NumVertices);
			for (int32 Vertex = 0; Vertex < NumVertices; ++Vertex)
			{
				Positions[Vertex] = Read.Position(Vertex);
				Normals[Vertex] = Read.Normal(Vertex);
			}
			UMwhSecFleshAsset::AppendArray(Out, "positions", 1, Positions.GetData(), NumVertices * 3);
			UMwhSecFleshAsset::AppendArray(Out, "normals", 1, Normals.GetData(), NumVertices * 3);
			TArray<uint32> Indices;
			if (Read.Lod().MultiSizeIndexContainer.IsIndexBufferValid())
			{
				Read.Lod().MultiSizeIndexContainer.GetIndexBuffer(Indices);
			}
			UMwhSecFleshAsset::AppendArray(Out, "indices", 0, Indices.GetData(), Indices.Num());

			const FString File = FPaths::ProjectSavedDir() / TEXT("MwhP2") / FString::Printf(TEXT("tissuedump_%s%s.bin"), *Tag, Written > 0 ? *FString::FromInt(Written) : TEXT(""));
			const bool bSaved = FFileHelper::SaveArrayToFile(Out, *File);
			UE_LOGF(LogMwhSecDump, Display, "UE_RUN MWH_TISSUEDUMP tag=%ls saved=%d handles=%d moved=%d influences=%d split_moved=%d split_influences=%d vertices=%d triangles=%d file=%ls",
				*Tag, bSaved ? 1 : 0, Asset->HandleVertices.Num(), Asset->Vertices.Num(), Asset->InfluenceHandles.Num(), Asset->SplitField.Vertices.Num(),
				Asset->SplitField.InfluenceHandles.Num(), NumVertices, Indices.Num() / 3, *File);
			++Written;
		}
		if (Written == 0)
		{
			UE_LOGF(LogMwhSecDump, Warning, "UE_RUN MWH_TISSUEDUMP tag=%ls failed: no body with soft tissue", *Tag);
		}
	}

	static FAutoConsoleCommand CmdDump(TEXT("mwh.Sec.Dump"),
		TEXT("mwh.Sec.Dump <tag>: the flesh asset's weights, the body's LOD 0 at rest and the solver's numbers of the body to Saved/MwhP2/tissuedump_<tag>.bin (a test draws the tissue's field from them)."),
		FConsoleCommandWithArgsDelegate::CreateStatic(&Dump));
}
