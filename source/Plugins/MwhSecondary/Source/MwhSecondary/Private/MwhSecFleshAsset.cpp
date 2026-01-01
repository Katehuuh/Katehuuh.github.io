#include "MwhSecFleshAsset.h"

#include "HAL/IConsoleManager.h"

namespace
{
	TAutoConsoleVariable<int32> CVarSecField(TEXT("mwh.Sec.Field"), 1,
		TEXT("The field the soft tissue's handles are drawn with: 1 (the default) the split field, where the flesh asset has one: the skin slides with a breast over a wide band round it and rises with it only where the breast stands out; 0 the field of cycle 7a (the skin above a breast follows its bulk); 2 the split field's weights with the whole displacement (a test). The solver is the same under all."));
}

int32 UMwhSecFleshAsset::GetFieldSetting()
{
	return CVarSecField.GetValueOnAnyThread();
}

FMwhSecFleshFieldView UMwhSecFleshAsset::GetField() const
{
	const int32 Setting = GetFieldSetting();
	FMwhSecFleshFieldView View;
	if (Setting != 0 && !SplitField.Vertices.IsEmpty() && SplitField.InfluenceOffsets.Num() == SplitField.Vertices.Num() + 1)
	{
		View.Vertices = SplitField.Vertices;
		View.InfluenceOffsets = SplitField.InfluenceOffsets;
		View.InfluenceHandles = SplitField.InfluenceHandles;
		View.InfluenceWeights = SplitField.InfluenceWeights;
		if (Setting != 2 && SplitField.InfluenceNormalShares.Num() == SplitField.InfluenceWeights.Num())
		{
			View.InfluenceNormalShares = SplitField.InfluenceNormalShares;
		}
		View.VertexWeld = SplitField.VertexWeld;
		View.Triangles = SplitField.Triangles;
	}
	else
	{
		View.Vertices = Vertices;
		View.InfluenceOffsets = InfluenceOffsets;
		View.InfluenceHandles = InfluenceHandles;
		View.InfluenceWeights = InfluenceWeights;
		View.VertexWeld = VertexWeld;
		View.Triangles = Triangles;
	}
	return View;
}

void UMwhSecFleshAsset::AppendArray(TArray<uint8>& Out, const ANSICHAR* Name, int32 Kind, const void* Data, int32 Count)
{
	const int32 Length = FCStringAnsi::Strlen(Name);
	Out.Append(reinterpret_cast<const uint8*>(&Length), sizeof(int32));
	Out.Append(reinterpret_cast<const uint8*>(Name), Length);
	Out.Append(reinterpret_cast<const uint8*>(&Kind), sizeof(int32));
	Out.Append(reinterpret_cast<const uint8*>(&Count), sizeof(int32));
	if (Count > 0 && Data)
	{
		Out.Append(static_cast<const uint8*>(Data), Kind == 2 ? Count : Count * 4);
	}
}

void UMwhSecFleshAsset::AppendArrays(TArray<uint8>& Out) const
{
	auto Ints = [&Out](const ANSICHAR* Name, TConstArrayView<int32> Values) { AppendArray(Out, Name, 0, Values.GetData(), Values.Num()); };
	auto Floats = [&Out](const ANSICHAR* Name, TConstArrayView<float> Values) { AppendArray(Out, Name, 1, Values.GetData(), Values.Num()); };
	Ints("handle_vertices", HandleVertices);
	Floats("handle_areas", HandleAreas);
	Floats("reference_sizes", ReferenceSizes);
	AppendArray(Out, "edges", 0, Edges.GetData(), Edges.Num() * 2);
	// the field of cycle 7a
	Ints("vertices", Vertices);
	Ints("influence_offsets", InfluenceOffsets);
	Ints("influence_handles", InfluenceHandles);
	Floats("influence_weights", InfluenceWeights);
	Ints("vertex_weld", VertexWeld);
	Ints("triangles", Triangles);
	// the split field (empty arrays: none)
	Ints("split_vertices", SplitField.Vertices);
	Ints("split_influence_offsets", SplitField.InfluenceOffsets);
	Ints("split_influence_handles", SplitField.InfluenceHandles);
	Floats("split_influence_weights", SplitField.InfluenceWeights);
	Floats("split_influence_normal_shares", SplitField.InfluenceNormalShares);
	Ints("split_vertex_weld", SplitField.VertexWeld);
	Ints("split_triangles", SplitField.Triangles);
	FString Names;
	TArray<int32> RegionFirst, RegionNum, RimOffsets, Rim;
	TArray<float> Film;
	for (const FMwhSecFleshRegion& Region : Regions)
	{
		Names += (Names.IsEmpty() ? TEXT("") : TEXT(",")) + Region.Name.ToString();
		RegionFirst.Add(Region.FirstHandle);
		RegionNum.Add(Region.NumHandles);
		RimOffsets.Add(Rim.Num());
		Rim.Append(Region.RimVertices);
		Film.Append(Region.FilmWeights);
	}
	RimOffsets.Add(Rim.Num());
	const FTCHARToUTF8 NamesUtf8(*Names);
	AppendArray(Out, "region_names", 2, NamesUtf8.Get(), NamesUtf8.Length());
	Ints("region_first", RegionFirst);
	Ints("region_num", RegionNum);
	Ints("rim_offsets", RimOffsets);
	Ints("rim_vertices", Rim);
	Floats("film_weights", Film);
}

int32 UMwhSecFleshAsset::RegionOfHandle(int32 Handle) const
{
	for (int32 Region = 0; Region < Regions.Num(); ++Region)
	{
		if (Handle >= Regions[Region].FirstHandle && Handle < Regions[Region].FirstHandle + Regions[Region].NumHandles)
		{
			return Region;
		}
	}
	return INDEX_NONE;
}

FString UMwhSecFleshAsset::Describe() const
{
	FString Out = FString::Printf(TEXT("%d handles, %d edges, %d moved vertices, %d colliders"), NumHandles(), Edges.Num(), Vertices.Num(), Colliders.Num());
	if (!SplitField.Vertices.IsEmpty())
	{
		Out += FString::Printf(TEXT(", split field %d vertices"), SplitField.Vertices.Num());
	}
	for (const FMwhSecFleshRegion& Region : Regions)
	{
		Out += FString::Printf(TEXT("; %s: %d handles, rim %d"), *Region.Name.ToString(), Region.NumHandles, Region.RimVertices.Num());
	}
	return Out;
}
