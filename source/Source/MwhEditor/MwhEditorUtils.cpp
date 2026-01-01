#include "MwhEditorUtils.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "DNAToSkelMeshMap.h"
#include "EditorAssetLibrary.h"
#include "Engine/PrimaryAssetLabel.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "MwhFaceVertexMap.h"
#include "Rendering/SkeletalMeshLODModel.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UnrealType.h"

namespace MwhEditor
{
	FString ParamOr(const FString& Params, const TCHAR* Name, const FString& Default)
	{
		// (a value may be a comma-separated list: it runs to the next space)
		FString Value;
		return FParse::Value(*Params, *(FString(Name) + TEXT("=")), Value, /*bShouldStopOnSeparator*/ false) ? Value : Default;
	}

	FString ObjectPath(const FString& Package)
	{
		return Package.Contains(TEXT(".")) ? Package : Package + TEXT(".") + FPackageName::GetShortName(Package);
	}

	FString CreatorCopyOf(const FString& Package)
	{
		return Package.StartsWith(CreatorMount) ? FString(CopyRoot) + Package.RightChop(FCString::Strlen(CreatorMount)) : FString();
	}

	bool IsGameSafe(const FString& Package, TConstArrayView<const TCHAR*> PluginMounts)
	{
		if (Package.StartsWith(TEXT("/Game/")) || Package.StartsWith(TEXT("/Engine/")) || Package.StartsWith(TEXT("/Script/")))
		{
			return true;
		}
		for (const TCHAR* Mount : PluginMounts)
		{
			if (Package.StartsWith(Mount))
			{
				return true;
			}
		}
		return false;
	}

	TArray<FString> UnsafeReferences(const TArray<FName>& Roots, const FString& FollowRoot, TConstArrayView<const TCHAR*> PluginMounts,
		int32& OutChecked)
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		TArray<FName> Todo = Roots;
		TSet<FName> Seen;
		TArray<FString> Out;
		while (!Todo.IsEmpty())
		{
			const FName Package = Todo.Pop();
			if (Seen.Contains(Package))
			{
				continue;
			}
			Seen.Add(Package);
			TArray<FName> Dependencies;
			Registry.GetDependencies(Package, Dependencies, UE::AssetRegistry::EDependencyCategory::Package);
			for (const FName& Dependency : Dependencies)
			{
				const FString Name = Dependency.ToString();
				if (!IsGameSafe(Name, PluginMounts))
				{
					Out.Add(Name + TEXT(" <- ") + Package.ToString());
				}
				else if (Name.StartsWith(FollowRoot))
				{
					Todo.Add(Dependency);
				}
			}
		}
		OutChecked = Seen.Num();
		return Out;
	}

	bool SaveAsset(UObject* Asset)
	{
		UPackage* Package = Asset->GetOutermost();
		Package->MarkPackageDirty();
		const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(File), true);
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		Args.Error = GError;
		// a save can fail on its own temporary file ("Could not open for writing file Saved/<name>.tmp", another process
		// holding it for a moment: 7 packages in one day's content rebuild): try again, and say so in a line the logs can be
		// checked for (Docs/REPRODUCE.md section 6)
		for (int32 Attempt = 1;; ++Attempt)
		{
			if (UPackage::SavePackage(Package, Asset, *File, Args))
			{
				if (Attempt > 1)
				{
					UE_LOG(LogTemp, Display, TEXT("MWH save retry ok %s (attempt %d)"), *Package->GetName(), Attempt);
				}
				return true;
			}
			if (Attempt == 4)
			{
				return false;
			}
			FPlatformProcess::Sleep(0.5f * Attempt);
			Package->MarkPackageDirty();
		}
	}

	UObject* CreateAsset(UClass* Class, const FString& PackagePath)
	{
		if (UEditorAssetLibrary::DoesAssetExist(PackagePath))
		{
			UEditorAssetLibrary::DeleteAsset(PackagePath);
		}
		UPackage* Package = CreatePackage(*PackagePath);
		Package->FullyLoad();
		UObject* Asset = NewObject<UObject>(Package, Class, *FPackageName::GetShortName(PackagePath), RF_Public | RF_Standalone);
		FAssetRegistryModule::AssetCreated(Asset);
		return Asset;
	}

	bool SaveChunkLabel(const FString& Folder, int32 Chunk, int32 Priority, bool bApplyRecursively, const FString& Suffix)
	{
		const FString Path = Folder / TEXT("PAL_") + FPaths::GetCleanFilename(Folder) + Suffix;
		UPrimaryAssetLabel* Label = Cast<UPrimaryAssetLabel>(CreateAsset(UPrimaryAssetLabel::StaticClass(), Path));
		Label->bLabelAssetsInMyDirectory = true;
		Label->Rules.ChunkId = Chunk;
		Label->Rules.Priority = Priority;
		Label->Rules.bApplyRecursively = bApplyRecursively;
		Label->Rules.CookRule = EPrimaryAssetCookRule::AlwaysCook;
		return SaveAsset(Label);
	}

	TSharedPtr<FJsonObject> ReadJson(const FString& File)
	{
		FString Text;
		TSharedPtr<FJsonObject> Json;
		return FFileHelper::LoadFileToString(Text, *File) && FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Json) ? Json : nullptr;
	}

	bool WriteJson(const TSharedRef<FJsonObject>& Json, const FString& File)
	{
		FString Text;
		FJsonSerializer::Serialize(Json, TJsonWriterFactory<>::Create(&Text));
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(File), true);
		return FFileHelper::SaveStringToFile(Text, *File);
	}

	TArray<TSharedPtr<FJsonValue>> StrArray(const TArray<FString>& In)
	{
		TArray<TSharedPtr<FJsonValue>> Out;
		Out.Reserve(In.Num());
		for (const FString& S : In)
		{
			Out.Add(Str(S));
		}
		return Out;
	}

	void CopyStructByName(const UStruct* SrcType, const void* Src, const UStruct* DstType, void* Dst, TArray<FString>& OutMissing,
		const FString& Path)
	{
		for (TFieldIterator<FProperty> It(DstType); It; ++It)
		{
			FProperty* DstProp = *It;
			const FString Name = DstProp->GetName();
			FProperty* SrcProp = SrcType->FindPropertyByName(DstProp->GetFName());
			if (!SrcProp)
			{
				OutMissing.Add(Path + Name);
				continue;
			}
			const void* SrcValue = SrcProp->ContainerPtrToValuePtr<void>(Src);
			void* DstValue = DstProp->ContainerPtrToValuePtr<void>(Dst);

			// Enums (enum class properties, or bytes with an enum): by enumerator name
			auto EnumOf = [](const FProperty* P) -> const UEnum*
			{
				if (const FEnumProperty* E = CastField<FEnumProperty>(P)) { return E->GetEnum(); }
				if (const FByteProperty* B = CastField<FByteProperty>(P)) { return B->Enum; }
				return nullptr;
			};
			auto EnumValue = [](const FProperty* P, const void* V) -> int64
			{
				if (const FEnumProperty* E = CastField<FEnumProperty>(P)) { return E->GetUnderlyingProperty()->GetSignedIntPropertyValue(V); }
				return int64(*static_cast<const uint8*>(V));
			};
			const UEnum* SrcEnum = EnumOf(SrcProp);
			const UEnum* DstEnum = EnumOf(DstProp);
			if (SrcEnum && DstEnum)
			{
				const FString Short = SrcEnum->GetNameStringByValue(EnumValue(SrcProp, SrcValue));
				const int64 Value = DstEnum->GetValueByNameString(Short);
				if (Value == INDEX_NONE)
				{
					OutMissing.Add(Path + Name + TEXT("=") + Short);
					continue;
				}
				if (FEnumProperty* E = CastField<FEnumProperty>(DstProp))
				{
					E->GetUnderlyingProperty()->SetIntPropertyValue(DstValue, Value);
				}
				else
				{
					*static_cast<uint8*>(DstValue) = uint8(Value);
				}
				continue;
			}

			const FStructProperty* SrcStruct = CastField<FStructProperty>(SrcProp);
			const FStructProperty* DstStruct = CastField<FStructProperty>(DstProp);
			if (SrcStruct && DstStruct)
			{
				if (SrcStruct->Struct == DstStruct->Struct)
				{
					DstProp->CopyCompleteValue(DstValue, SrcValue);
				}
				else
				{
					CopyStructByName(SrcStruct->Struct, SrcValue, DstStruct->Struct, DstValue, OutMissing, Path + Name + TEXT("."));
				}
				continue;
			}
			if (SrcProp->SameType(DstProp))
			{
				DstProp->CopyCompleteValue(DstValue, SrcValue);
				continue;
			}
			const FNumericProperty* SrcNum = CastField<FNumericProperty>(SrcProp);
			const FNumericProperty* DstNum = CastField<FNumericProperty>(DstProp);
			if (SrcNum && DstNum)
			{
				if (DstNum->IsFloatingPoint())
				{
					DstNum->SetFloatingPointPropertyValue(DstValue, SrcNum->IsFloatingPoint() ? SrcNum->GetFloatingPointPropertyValue(SrcValue)
						: double(SrcNum->GetSignedIntPropertyValue(SrcValue)));
				}
				else
				{
					DstNum->SetIntPropertyValue(DstValue, SrcNum->IsFloatingPoint() ? int64(SrcNum->GetFloatingPointPropertyValue(SrcValue))
						: SrcNum->GetSignedIntPropertyValue(SrcValue));
				}
				continue;
			}
			OutMissing.Add(Path + Name + TEXT(" (type)"));
		}
	}

	TArray<FName> DependencyClosure(const TArray<FName>& Packages, const TArray<FString>& Roots)
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		auto InRoots = [&Roots](const FString& Name)
		{
			for (const FString& Root : Roots)
			{
				if (Name.StartsWith(Root))
				{
					return true;
				}
			}
			return false;
		};
		TArray<FName> Todo = Packages;
		TSet<FName> Seen;
		TArray<FName> Out;
		while (!Todo.IsEmpty())
		{
			const FName Package = Todo.Pop();
			if (Seen.Contains(Package))
			{
				continue;
			}
			Seen.Add(Package);
			Out.Add(Package);
			TArray<FName> Dependencies;
			Registry.GetDependencies(Package, Dependencies, UE::AssetRegistry::EDependencyCategory::Package);
			for (const FName& Dependency : Dependencies)
			{
				if (InRoots(Dependency.ToString()))
				{
					Todo.Add(Dependency);
				}
			}
		}
		Out.Sort([](const FName& A, const FName& B) { return A.LexicalLess(B); });
		return Out;
	}

	bool BakeLodVertexMap(const FDNAToSkelMeshMap& DnaMap, const FSkeletalMeshLODModel& LodModel, int32 Lod, FMwhFaceLodVertexMap& Out,
		int32& OutFromOverlap)
	{
		const int32 Num = int32(LodModel.NumVertices);
		Out.NumRenderVertices = Num;
		Out.DnaMesh.Init(-1, Num);
		Out.DnaVertex.Init(-1, Num);
		const bool bHasMap = DnaMap.ImportVtxToDNAVtxIndex.IsValidIndex(Lod) && DnaMap.ImportVtxToDNAVtxIndex[Lod].Num() == Num;
		if (bHasMap)
		{
			for (int32 Vertex = 0; Vertex < Num; ++Vertex)
			{
				const int32 DnaMesh = DnaMap.ImportVtxToDNAMeshIndex[Lod][Vertex];
				const int32 DnaVertex = DnaMap.ImportVtxToDNAVtxIndex[Lod][Vertex];
				if (DnaMesh >= 0 && DnaVertex >= 0)
				{
					Out.DnaMesh[Vertex] = int16(DnaMesh);
					Out.DnaVertex[Vertex] = DnaVertex;
				}
			}
		}
		OutFromOverlap = 0;
		for (int32 SectionIndex = 0; SectionIndex < LodModel.Sections.Num(); ++SectionIndex)
		{
			if (!DnaMap.OverlappingVertices.IsValidIndex(Lod) || !DnaMap.OverlappingVertices[Lod].IsValidIndex(SectionIndex))
			{
				continue;
			}
			const int32 Base = LodModel.Sections[SectionIndex].GetVertexBufferIndex();
			const TArray<TArray<int32>>& Overlaps = DnaMap.OverlappingVertices[Lod][SectionIndex];
			for (int32 Local = 0; Local < Overlaps.Num(); ++Local)
			{
				for (int32 Other : Overlaps[Local])
				{
					if (Out.DnaMesh.IsValidIndex(Base + Other) && Out.DnaMesh[Base + Other] < 0 && Out.DnaMesh[Base + Local] >= 0)
					{
						Out.DnaMesh[Base + Other] = Out.DnaMesh[Base + Local];
						Out.DnaVertex[Base + Other] = Out.DnaVertex[Base + Local];
						++OutFromOverlap;
					}
				}
			}
		}
		return bHasMap;
	}
}
