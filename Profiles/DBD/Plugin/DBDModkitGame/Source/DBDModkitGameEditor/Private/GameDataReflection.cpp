#include "GameDataReflection.h"

#include "UObject/EnumProperty.h"
#include "UObject/StrProperty.h"
#include "UObject/TextProperty.h"

bool ReadStringField(const UStruct* Struct, const uint8* Container, const TCHAR* Field, FString& Out)
{
	const FProperty* Prop = Struct->FindPropertyByName(FName(Field));
	if (!Prop)
	{
		return false;
	}
	const void* Value = Prop->ContainerPtrToValuePtr<void>(Container);
	if (const FStrProperty* StrProp = CastField<FStrProperty>(Prop))
	{
		Out = *static_cast<const FString*>(Value);
		return true;
	}
	if (const FNameProperty* NameProp = CastField<FNameProperty>(Prop))
	{
		Out = static_cast<const FName*>(Value)->ToString();
		return true;
	}
	if (const FTextProperty* TextProp = CastField<FTextProperty>(Prop))
	{
		Out = static_cast<const FText*>(Value)->ToString();
		return true;
	}
	return false;
}

bool ReadIntField(const UStruct* Struct, const void* Container, const TCHAR* Field, int64& Out)
{
	const FProperty* Prop = Struct->FindPropertyByName(FName(Field));
	if (!Prop)
	{
		return false;
	}
	const void* Value = Prop->ContainerPtrToValuePtr<void>(Container);
	if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(Prop))
	{
		Out = EnumProp->GetUnderlyingProperty()->GetSignedIntPropertyValue(Value);
		return true;
	}
	if (const FNumericProperty* NumProp = CastField<FNumericProperty>(Prop))
	{
		Out = NumProp->GetSignedIntPropertyValue(Value);
		return true;
	}
	return false;
}

bool ReadVector2DField(const UStruct* Struct, const void* Container, const TCHAR* Field, FVector2D& Out)
{
	const FStructProperty* StructProp = CastField<FStructProperty>(Struct->FindPropertyByName(FName(Field)));
	if (!StructProp || StructProp->Struct != TBaseStructure<FVector2D>::Get())
	{
		return false;
	}
	Out = *static_cast<const FVector2D*>(StructProp->ContainerPtrToValuePtr<void>(Container));
	return true;
}

bool ReadBoolField(const UStruct* Struct, const void* Container, const TCHAR* Field, bool& Out)
{
	const FBoolProperty* Prop = CastField<FBoolProperty>(Struct->FindPropertyByName(FName(Field)));
	if (!Prop)
	{
		return false;
	}
	Out = Prop->GetPropertyValue(Prop->ContainerPtrToValuePtr<void>(Container));
	return true;
}

bool ReadEnumNameField(const UStruct* Struct, const void* Container, const TCHAR* Field, FString& Out)
{
	const FProperty* Prop = Struct->FindPropertyByName(FName(Field));
	if (!Prop)
	{
		return false;
	}
	const void* Value = Prop->ContainerPtrToValuePtr<void>(Container);
	const UEnum* Enum = nullptr;
	int64 Number = 0;
	if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(Prop))
	{
		Enum = EnumProp->GetEnum();
		Number = EnumProp->GetUnderlyingProperty()->GetSignedIntPropertyValue(Value);
	}
	else if (const FByteProperty* ByteProp = CastField<FByteProperty>(Prop))
	{
		Enum = ByteProp->Enum;
		Number = ByteProp->GetPropertyValue(Value);
	}
	if (!Enum)
	{
		return false;
	}
	Out = Enum->GetNameStringByValue(Number);
	int32 Separator = INDEX_NONE;
	if (Out.FindLastChar(TEXT(':'), Separator))
	{
		Out.MidInline(Separator + 1);
	}
	return true;
}

bool ReadNumberField(const UStruct* Struct, const void* Container, const TCHAR* Field, double& Out)
{
	const FNumericProperty* Prop = CastField<FNumericProperty>(Struct->FindPropertyByName(FName(Field)));
	if (!Prop)
	{
		return false;
	}
	const void* Value = Prop->ContainerPtrToValuePtr<void>(Container);
	Out = Prop->IsFloatingPoint() ? Prop->GetFloatingPointPropertyValue(Value) : static_cast<double>(Prop->GetSignedIntPropertyValue(Value));
	return true;
}

bool ReadSoftPathField(const UStruct* Struct, const void* Container, const TCHAR* Field, FSoftObjectPath& Out)
{
	const FSoftObjectProperty* Prop = CastField<FSoftObjectProperty>(Struct->FindPropertyByName(FName(Field)));
	if (!Prop)
	{
		return false;
	}
	Out = static_cast<const FSoftObjectPtr*>(Prop->ContainerPtrToValuePtr<void>(Container))->ToSoftObjectPath();
	return true;
}
