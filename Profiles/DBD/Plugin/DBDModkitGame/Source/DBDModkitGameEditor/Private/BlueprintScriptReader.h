#pragma once

#include "CoreMinimal.h"
#include "UObject/Script.h"
#include "UObject/UnrealType.h"

// Expression of a Blueprint script with the operands the readers use.
struct FScriptExpression
{
	EExprToken Token = EX_Nothing;
	int32 Offset = 0;
	uint64 Number = 0;             // last plain operand: a constant or a code offset
	const void* Pointer = nullptr; // last pointer operand: a property or a function, by token
	FName Name;                    // name constant or name of a virtual function
	TArray<FScriptExpression> Children;

	FString GetVariable() const
	{
		const bool bVariable = Token == EX_LocalVariable || Token == EX_InstanceVariable || Token == EX_LocalOutVariable || Token == EX_DefaultVariable;
		return bVariable ? GetPropertyName() : FString();
	}
	FString GetPropertyName() const { return Pointer ? static_cast<const FProperty*>(Pointer)->GetName() : FString(); }
	const UFunction* GetFunction() const { return static_cast<const UFunction*>(Pointer); }
	bool IsCall(const TCHAR* FunctionName) const
	{
		return (Token == EX_CallMath || Token == EX_FinalFunction || Token == EX_LocalFinalFunction) && Pointer && GetFunction()->GetName() == FunctionName;
	}
	bool IsLocal() const { return Token == EX_LocalVariable; }
	bool IsInstance() const { return Token == EX_InstanceVariable; }
};

// Parses the bytecode of a function in memory into expressions.
class FScriptParser
{
public:
	static TArray<FScriptExpression> Parse(const UStruct* Function);

private:
	explicit FScriptParser(const TArray<uint8>& InScript);

	static FLinkerLoad* GetLinker() { return nullptr; }

	EExprToken SerializeExpr(int32& iCode, FArchive& Ar);
	template <typename T>
	void ReadNumber(int32& iCode);
	void ReadPointer(int32& iCode);
	void ReadName(int32& iCode);
	// The engine's expression layout with operands recorded on the current node.
	EExprToken ReadOperands(int32& iCode, FArchive& Ar);

	TArray<uint8> Script; // the engine's expression layout needs a mutable array of this name
	FScriptExpression* Current = nullptr;
};
