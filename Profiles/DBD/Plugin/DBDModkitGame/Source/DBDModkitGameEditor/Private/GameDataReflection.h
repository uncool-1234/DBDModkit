#pragma once

#include "CoreMinimal.h"
#include "UObject/UnrealType.h"

// Reads properties of the generated game classes and structs by name. Every function returns false and leaves Out unchanged when the field is absent or of another kind.

bool ReadStringField(const UStruct* Struct, const uint8* Container, const TCHAR* Field, FString& Out);
// Integer value of an int, byte or enum property (enum properties are read through their underlying numeric property).
bool ReadIntField(const UStruct* Struct, const void* Container, const TCHAR* Field, int64& Out);
bool ReadVector2DField(const UStruct* Struct, const void* Container, const TCHAR* Field, FVector2D& Out);
bool ReadBoolField(const UStruct* Struct, const void* Container, const TCHAR* Field, bool& Out);
// Enum value name of an enum or byte property without the "EnumName::" prefix.
bool ReadEnumNameField(const UStruct* Struct, const void* Container, const TCHAR* Field, FString& Out);
bool ReadNumberField(const UStruct* Struct, const void* Container, const TCHAR* Field, double& Out);
bool ReadSoftPathField(const UStruct* Struct, const void* Container, const TCHAR* Field, FSoftObjectPath& Out);

// Calls Visit(StructType, ElementPtr) for each element of an array-of-struct property.
template <typename FVisit>
void ForEachStructElement(const UStruct* Struct, const void* Container, const TCHAR* Field, FVisit Visit)
{
	const FArrayProperty* ArrayProp = CastField<FArrayProperty>(Struct->FindPropertyByName(FName(Field)));
	const FStructProperty* InnerProp = ArrayProp ? CastField<FStructProperty>(ArrayProp->Inner) : nullptr;
	if (!InnerProp)
	{
		return;
	}
	FScriptArrayHelper Helper(ArrayProp, ArrayProp->ContainerPtrToValuePtr<void>(Container));
	for (int32 Index = 0; Index < Helper.Num(); ++Index)
	{
		Visit(InnerProp->Struct, Helper.GetRawPtr(Index));
	}
}
