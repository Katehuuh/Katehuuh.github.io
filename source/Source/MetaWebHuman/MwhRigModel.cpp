#include "MwhRigModel.h"

#include "Async/ParallelFor.h"
#include "Dom/JsonObject.h"
#include "HAL/PlatformFileManager.h"
#include "HAL/PlatformTime.h"
#include "Misc/Compression.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "MwhUtil.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace
{
	using MwhUtil::MsSince;

	TSharedPtr<FJsonObject> ReadJson(const FString& File)
	{
		FString Text;
		if (!FFileHelper::LoadFileToString(Text, *File))
		{
			return nullptr;
		}
		TSharedPtr<FJsonObject> Json;
		FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Json);
		return Json;
	}

	template<typename T>
	bool ReadArray(const FString& File, TArray<T>& Out, int64 ExpectedCount, FString& OutError)
	{
		TArray64<uint8> Bytes;
		if (!FFileHelper::LoadFileToArray(Bytes, *File))
		{
			OutError = TEXT("cannot read ") + FPaths::GetCleanFilename(File);
			return false;
		}
		if (Bytes.Num() % sizeof(T) != 0 || (ExpectedCount >= 0 && Bytes.Num() != ExpectedCount * int64(sizeof(T))))
		{
			OutError = FString::Printf(TEXT("%s has %lld bytes"), *FPaths::GetCleanFilename(File), Bytes.Num());
			return false;
		}
		Out.SetNumUninitialized(int32(Bytes.Num() / sizeof(T)));
		FMemory::Memcpy(Out.GetData(), Bytes.GetData(), Bytes.Num());
		return true;
	}

	int32 IntField(const TSharedPtr<FJsonObject>& Object, const TCHAR* Name)
	{
		return int32(Object->GetNumberField(Name));
	}

	/** Reads exactly Size bytes at the file's current position */
	bool ReadExact(IFileHandle& File, uint8* Dest, int64 Size)
	{
		return Size == 0 || File.Read(Dest, Size);
	}
}

int64 FMwhRigModel::ResidentBytes() const
{
	return Entries.GetAllocatedSize() + Intercept.GetAllocatedSize() + Steps.GetAllocatedSize() + ValueOutput.GetAllocatedSize()
		+ Inputs.GetAllocatedSize() + Outputs.GetAllocatedSize() + Joints.GetAllocatedSize();
}

bool FMwhRigModel::PcaWeights(const TArray<float>& Coefficients, TArray<double>& OutWeights)
{
	OutWeights.Reset();
	if (Coefficients.IsEmpty())
	{
		return false;
	}
	const int32 Patches = FMath::RoundToInt32(Coefficients[0]);
	int32 Index = 1;
	for (int32 Patch = 0; Patch < Patches; ++Patch)
	{
		// [scale, quaternion x y z w, translation x y z, mode count, weights...]
		if (Index + 9 > Coefficients.Num())
		{
			return false;
		}
		const int32 Modes = FMath::RoundToInt32(Coefficients[Index + 8]);
		if (Modes < 0 || Index + 9 + Modes > Coefficients.Num())
		{
			return false;
		}
		for (int32 Mode = 0; Mode < Modes; ++Mode)
		{
			OutWeights.Add(double(Coefficients[Index + 9 + Mode]));
		}
		Index += 9 + Modes;
	}
	return Index == Coefficients.Num();
}

bool FMwhRigModel::Load(const FString& Directory, FString& OutError)
{
	if (bLoaded)
	{
		return true;
	}
	// (a load that failed on one of the files left these lists filled: the next one starts anew)
	PcaRegions.Reset();
	Blocks.Reset();
	JointGroups.Reset();
	CoefParts.Reset();
	HighFrequencyParts.Reset();
	Dir = Directory;
	const TSharedPtr<FJsonObject> Manifest = ReadJson(Dir / TEXT("manifest.json"));
	const TSharedPtr<FJsonObject> Files = ReadJson(Dir / TEXT("mwh_rig_files.json"));
	if (!Manifest || !Files)
	{
		OutError = TEXT("the rig model's manifests are not there (") + Dir + TEXT(")");
		return false;
	}
	NumEntries = IntField(Manifest, TEXT("entries"));
	NumJointRows = IntField(Manifest, TEXT("joint_rows"));
	NumJointColumns = IntField(Manifest, TEXT("joint_cols"));
	for (const TSharedPtr<FJsonValue>& Value : Manifest->GetArrayField(TEXT("pca_regions")))
	{
		const TArray<TSharedPtr<FJsonValue>>& Range = Value->AsObject()->GetArrayField(TEXT("range"));
		PcaRegions.Add({ int32(Range[0]->AsNumber()), int32(Range[1]->AsNumber()) });
	}
	for (const TSharedPtr<FJsonValue>& Value : Manifest->GetArrayField(TEXT("blocks")))
	{
		const TSharedPtr<FJsonObject> B = Value->AsObject();
		FBlock& Block = Blocks.AddDefaulted_GetRef();
		for (const TSharedPtr<FJsonValue>& Region : B->GetArrayField(TEXT("regions")))
		{
			Block.Regions.Add(int32(Region->AsNumber()));
		}
		Block.K = IntField(B, TEXT("k"));
		Block.M = IntField(B, TEXT("m"));
		Block.EntryOffset = IntField(B, TEXT("entry_offset"));
	}
	Blocks.RemoveAll([](const FBlock& B) { return B.K == 0; });
	for (const TSharedPtr<FJsonValue>& Value : Manifest->GetArrayField(TEXT("joint_groups")))
	{
		const TSharedPtr<FJsonObject> G = Value->AsObject();
		FGroup& Group = JointGroups.AddDefaulted_GetRef();
		for (const TSharedPtr<FJsonValue>& Lod : G->GetArrayField(TEXT("lods")))
		{
			Group.Lods.Add(uint16(Lod->AsNumber()));
		}
		Group.NumInputs = IntField(G, TEXT("n_in"));
		Group.NumOutputs = IntField(G, TEXT("n_out"));
		Group.NumJoints = IntField(G, TEXT("n_joints"));
		Group.InputOffset = IntField(G, TEXT("off_in"));
		Group.OutputOffset = IntField(G, TEXT("off_out"));
		Group.JointOffset = IntField(G, TEXT("off_joints"));
		Group.ValueOffset = IntField(G, TEXT("off_val"));
	}
	HighFrequencyRows = IntField(Files, TEXT("hf_scale_rows"));
	HighFrequencyCount = IntField(Files, TEXT("hf_count"));
	const TSharedPtr<FJsonObject> Coef = Files->GetObjectField(TEXT("coef"));
	CoefHeaderBytes = int64(Coef->GetNumberField(TEXT("header_bytes")));
	CoefPlanes = IntField(Coef, TEXT("planes"));
	for (const TSharedPtr<FJsonValue>& Value : Coef->GetArrayField(TEXT("parts")))
	{
		const TSharedPtr<FJsonObject> P = Value->AsObject();
		CoefParts.Add({ P->GetStringField(TEXT("file")), IntField(P, TEXT("first_block")), IntField(P, TEXT("blocks")) });
	}
	const TSharedPtr<FJsonObject> Hf = Files->GetObjectField(TEXT("hf"));
	HighFrequencyChunkBytes = int64(Hf->GetNumberField(TEXT("chunk_bytes")));
	for (const TSharedPtr<FJsonValue>& Value : Hf->GetArrayField(TEXT("parts")))
	{
		const TSharedPtr<FJsonObject> P = Value->AsObject();
		HighFrequencyParts.Add({ P->GetStringField(TEXT("file")), IntField(P, TEXT("first_chunk")), IntField(P, TEXT("chunks")) });
	}
	if (int32(Coef->GetNumberField(TEXT("blocks"))) != Blocks.Num() || CoefPlanes != 3
		|| HighFrequencyChunkBytes != int64(HighFrequencyRows) * 4 + int64(NumEntries) * 2)
	{
		OutError = TEXT("the rig model's files do not match its manifest");
		return false;
	}

	if (!ReadArray(Dir / TEXT("layout_jg_inputs_u16.bin"), Inputs, -1, OutError)
		|| !ReadArray(Dir / TEXT("layout_jg_outputs_u16.bin"), Outputs, -1, OutError)
		|| !ReadArray(Dir / TEXT("layout_jg_joints_u16.bin"), Joints, -1, OutError)
		|| !ReadArray(Dir / TEXT("rig_entries_u32.bin"), Entries, NumEntries, OutError)
		|| !ReadArray(Dir / TEXT("rig_vq_intercept_f32.bin"), Intercept, NumEntries, OutError)
		|| !ReadArray(Dir / TEXT("rig_vq_steps_f32.bin"), Steps, NumEntries, OutError))
	{
		return false;
	}

	// The DNA output index of every value (its row of its joint group)
	ValueOutput.SetNumUninitialized(NumEntries);
	int64 Covered = 0;
	for (const FGroup& G : JointGroups)
	{
		for (int32 Row = 0; Row < G.NumOutputs; ++Row)
		{
			const uint16 Output = Outputs[G.OutputOffset + Row];
			for (int32 Column = 0; Column < G.NumInputs; ++Column)
			{
				const int32 Index = G.ValueOffset + Row * G.NumInputs + Column;
				if (Index < 0 || Index >= NumEntries)
				{
					OutError = TEXT("a joint group's values lie outside the model");
					return false;
				}
				ValueOutput[Index] = Output;
				++Covered;
			}
		}
	}
	if (Covered != NumEntries)
	{
		OutError = FString::Printf(TEXT("the joint groups hold %lld values, the model %d"), Covered, NumEntries);
		return false;
	}
	bLoaded = true;
	return true;
}

bool FMwhRigModel::Predict(const TArray<float>& Coefficients, int32 HighFrequency, TArray<float>& OutValues, FStats& OutStats,
	FString& OutError, const std::atomic<bool>* Cancelled)
{
	const double Start = FPlatformTime::Seconds();
	if (!bLoaded)
	{
		OutError = TEXT("the rig model is not loaded");
		return false;
	}
	TArray<double> Pca;
	if (!PcaWeights(Coefficients, Pca))
	{
		OutError = TEXT("the face's model coefficients have an unexpected layout");
		return false;
	}
	for (const TPair<int32, int32>& Region : PcaRegions)
	{
		if (Region.Value > Pca.Num())
		{
			OutError = FString::Printf(TEXT("the face has %d PCA weights, the rig model reads %d"), Pca.Num(), Region.Value);
			return false;
		}
	}

	TArray<double> Y;
	Y.SetNumUninitialized(NumEntries);
	for (int32 Index = 0; Index < NumEntries; ++Index)
	{
		Y[Index] = double(Intercept[Index]);
	}

	IPlatformFile& Platform = FPlatformFileManager::Get().GetPlatformFile();
	TArray<uint64> Table;
	TArray<uint8> Packed;
	TArray<uint8> Planes[3];
	TArray<double> X;
	int32 Block = 0;
	for (int32 PartIndex = 0; PartIndex < CoefParts.Num(); ++PartIndex)
	{
		const FPart& Part = CoefParts[PartIndex];
		double ReadStart = FPlatformTime::Seconds();
		TUniquePtr<IFileHandle> File(Platform.OpenRead(*(Dir / Part.File)));
		if (!File)
		{
			OutError = TEXT("cannot read ") + Part.File;
			return false;
		}
		if (PartIndex == 0)
		{
			// "MWHQ", version 2, block count, plane count, then per block: count and the three streams' lengths
			uint8 Header[16];
			if (!ReadExact(*File, Header, 16) || FMemory::Memcmp(Header, "MWHQ", 4) != 0)
			{
				OutError = TEXT("the rig coefficients have no MWHQ header");
				return false;
			}
			Table.SetNumUninitialized(Blocks.Num() * (1 + CoefPlanes));
			if (!ReadExact(*File, reinterpret_cast<uint8*>(Table.GetData()), Table.Num() * sizeof(uint64)))
			{
				OutError = TEXT("the rig coefficients' block table is cut");
				return false;
			}
			OutStats.BytesRead += 16 + Table.Num() * sizeof(uint64);
		}
		OutStats.ReadMs += MsSince(ReadStart);
		for (int32 InPart = 0; InPart < Part.Count; ++InPart, ++Block)
		{
			if (Cancelled && Cancelled->load(std::memory_order_relaxed))
			{
				OutError = TEXT("cancelled");
				return false;
			}
			if (Block != Part.First + InPart || !Blocks.IsValidIndex(Block))
			{
				OutError = TEXT("the rig coefficients' parts do not follow the blocks");
				return false;
			}
			const FBlock& B = Blocks[Block];
			const uint64* Row = Table.GetData() + Block * (1 + CoefPlanes);
			const int64 Count = int64(Row[0]);
			if (Count != int64(B.M) * B.K)
			{
				OutError = FString::Printf(TEXT("block %d holds %lld coefficients, the manifest %d x %d"), Block, Count, B.M, B.K);
				return false;
			}
			const int64 PackedBytes = int64(Row[1] + Row[2] + Row[3]);
			ReadStart = FPlatformTime::Seconds();
			Packed.SetNumUninitialized(int32(PackedBytes), EAllowShrinking::No);
			if (!ReadExact(*File, Packed.GetData(), PackedBytes))
			{
				OutError = FString::Printf(TEXT("block %d of the rig coefficients is cut"), Block);
				return false;
			}
			OutStats.ReadMs += MsSince(ReadStart);
			OutStats.BytesRead += PackedBytes;

			const double InflateStart = FPlatformTime::Seconds();
			int64 Offset = 0;
			for (int32 Plane = 0; Plane < 3; ++Plane)
			{
				Planes[Plane].SetNumUninitialized(int32(Count), EAllowShrinking::No);
				if (!FCompression::UncompressMemory(NAME_Zlib, Planes[Plane].GetData(), int32(Count), Packed.GetData() + Offset, int32(Row[1 + Plane])))
				{
					OutError = FString::Printf(TEXT("block %d plane %d does not inflate"), Block, Plane);
					return false;
				}
				Offset += int64(Row[1 + Plane]);
			}
			OutStats.InflateMs += MsSince(InflateStart);

			// x: the block's regions' PCA weights, concatenated
			const double MultiplyStart = FPlatformTime::Seconds();
			X.Reset(B.K);
			for (int32 Region : B.Regions)
			{
				for (int32 Index = PcaRegions[Region].Key; Index < PcaRegions[Region].Value; ++Index)
				{
					X.Add(Pca[Index]);
				}
			}
			if (X.Num() != B.K)
			{
				OutError = FString::Printf(TEXT("block %d reads %d inputs, its regions hold %d"), Block, B.K, X.Num());
				return false;
			}
			// rows are independent (every row adds to its own value): each row's sum runs in a fixed order on any thread
			const uint8* P0 = Planes[0].GetData();
			const uint8* P1 = Planes[1].GetData();
			const uint8* P2 = Planes[2].GetData();
			const double* XV = X.GetData();
			const int32 K = B.K;
			const int32 RowsPerTask = 256;
			const int32 Tasks = (B.M + RowsPerTask - 1) / RowsPerTask;
			ParallelFor(Tasks, [&, P0, P1, P2, XV, K](int32 Task)
				{
					const int32 First = Task * RowsPerTask;
					const int32 Last = FMath::Min(First + RowsPerTask, B.M);
					for (int32 RowIndex = First; RowIndex < Last; ++RowIndex)
					{
						const int64 Base = int64(RowIndex) * K;
						double Sum = 0.0;
						for (int32 Column = 0; Column < K; ++Column)
						{
							const uint32 Z = uint32(P0[Base + Column]) | (uint32(P1[Base + Column]) << 8) | (uint32(P2[Base + Column]) << 16);
							const int32 Q = int32(Z >> 1) ^ -int32(Z & 1u);
							Sum += double(Q) * XV[Column];
						}
						const int32 Entry = B.EntryOffset + RowIndex;
						Y[Entries[Entry]] += double(Steps[Entry]) * Sum;
					}
				});
			OutStats.MultiplyMs += MsSince(MultiplyStart);
		}
	}
	if (Block != Blocks.Num())
	{
		OutError = FString::Printf(TEXT("the rig coefficients hold %d of %d blocks"), Block, Blocks.Num());
		return false;
	}
	// what the coefficients needed is freed before the high-frequency chunk is read
	Packed.Empty();
	for (TArray<uint8>& Plane : Planes)
	{
		Plane.Empty();
	}

	if (HighFrequency >= 0)
	{
		const double HfStart = FPlatformTime::Seconds();
		const FPart* Part = HighFrequencyParts.FindByPredicate([HighFrequency](const FPart& P) { return HighFrequency >= P.First && HighFrequency < P.First + P.Count; });
		if (!Part || HighFrequency >= HighFrequencyCount)
		{
			OutError = FString::Printf(TEXT("no high-frequency chunk %d"), HighFrequency);
			return false;
		}
		TUniquePtr<IFileHandle> File(Platform.OpenRead(*(Dir / Part->File)));
		TArray<uint8> Chunk;
		Chunk.SetNumUninitialized(int32(HighFrequencyChunkBytes));
		if (!File || !File->Seek(int64(HighFrequency - Part->First) * HighFrequencyChunkBytes) || !ReadExact(*File, Chunk.GetData(), HighFrequencyChunkBytes))
		{
			OutError = FString::Printf(TEXT("cannot read high-frequency chunk %d"), HighFrequency);
			return false;
		}
		OutStats.BytesRead += HighFrequencyChunkBytes;
		// float32 scale per DNA output index, then int16 per value
		const float* RowScale = reinterpret_cast<const float*>(Chunk.GetData());
		const int16* Q = reinterpret_cast<const int16*>(Chunk.GetData() + int64(HighFrequencyRows) * 4);
		for (int32 Index = 0; Index < NumEntries; ++Index)
		{
			const int32 Output = ValueOutput[Index];
			if (Output < HighFrequencyRows)
			{
				Y[Index] += double(Q[Index]) * double(RowScale[Output]);
			}
		}
		OutStats.HighFrequencyMs = MsSince(HfStart);
	}

	OutValues.SetNumUninitialized(NumEntries);
	for (int32 Index = 0; Index < NumEntries; ++Index)
	{
		OutValues[Index] = float(Y[Index]);
	}
	OutStats.TotalMs = MsSince(Start);
	return true;
}

void FMwhRigModel::ScaleValues(const TArray<float>& Values, float Scale, TArray<float>& OutValues) const
{
	// translations scale with the face
	OutValues = Values;
	for (int32 Index = 0; Index < OutValues.Num() && Index < ValueOutput.Num(); ++Index)
	{
		if (ValueOutput[Index] % 9 < 3)
		{
			OutValues[Index] = float(double(Values[Index]) * double(Scale));
		}
	}
}
