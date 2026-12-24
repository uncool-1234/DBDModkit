#include "CoreMinimal.h"
#include "Engine/DataTable.h"
#include "HAL/IConsoleManager.h"
#include "Misc/FileHelper.h"
#include "Playtest/DbdPlaytestPlayerController.h"
#include "UObject/Class.h"
#include "UObject/UnrealType.h"

namespace
{
	void DumpProperties(const UStruct* Type, const void* Container, FString& Out)
	{
		for (TFieldIterator<FProperty> It(Type); It; ++It)
		{
			const FProperty* Property = *It;
			for (int32 Index = 0; Index < Property->ArrayDim; ++Index)
			{
				FString Value;
				Property->ExportText_Direct(Value, Property->ContainerPtrToValuePtr<void>(Container, Index), nullptr, nullptr, PPF_None);
				Out += FString::Printf(TEXT("%s.%s[%d] %s = %s\n"), *GetNameSafe(Property->GetOwnerStruct()), *Property->GetName(), Index, *Property->GetCPPType(), *Value);
			}
		}
	}

	void DumpObject(const TArray<FString>& Args)
	{
		if (Args.Num() != 2)
		{
			UE_LOG(LogDbdPlaytest, Warning, TEXT("Playtest.DumpObject <object path> <out file>"));
			return;
		}
		UObject* Object = LoadObject<UObject>(nullptr, *Args[0]);
		if (!Object)
		{
			UE_LOG(LogDbdPlaytest, Error, TEXT("Playtest.DumpObject: %s not found"), *Args[0]);
			return;
		}
		FString Out = FString::Printf(TEXT("== %s\n"), *Object->GetFullName());
		DumpProperties(Object->GetClass(), Object, Out);
		if (UClass* Class = Cast<UClass>(Object))
		{
			Out += FString::Printf(TEXT("== class default object, parent %s\n"), *GetPathNameSafe(Class->GetSuperClass()));
			DumpProperties(Class, Class->GetDefaultObject(), Out);
			const UScriptStruct* SparseStruct = Class->GetSparseClassDataStruct();
			const void* SparseData = Class->GetSparseClassData(EGetSparseClassDataMethod::ReturnIfNull);
			if (SparseStruct && SparseData)
			{
				Out += FString::Printf(TEXT("== sparse class data %s\n"), *SparseStruct->GetPathName());
				DumpProperties(SparseStruct, SparseData, Out);
			}
		}
		if (const UDataTable* Table = Cast<UDataTable>(Object); Table && Table->GetRowStruct())
		{
			for (const TPair<FName, uint8*>& Row : Table->GetRowMap())
			{
				Out += FString::Printf(TEXT("== row %s\n"), *Row.Key.ToString());
				DumpProperties(Table->GetRowStruct(), Row.Value, Out);
			}
		}
		const bool bSaved = FFileHelper::SaveStringToFile(Out, *Args[1], FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
		UE_LOG(LogDbdPlaytest, Log, TEXT("Playtest.DumpObject: %s -> %s (%s)"), *Args[0], *Args[1], bSaved ? TEXT("saved") : TEXT("not saved"));
	}

	FAutoConsoleCommand GDumpObjectCmd(
		TEXT("Playtest.DumpObject"),
		TEXT("Playtest.DumpObject <object path> <out file>: exports every property of an object; for a class also its default object and sparse class data, for a data table its rows"),
		FConsoleCommandWithArgsDelegate::CreateStatic(&DumpObject));
}
