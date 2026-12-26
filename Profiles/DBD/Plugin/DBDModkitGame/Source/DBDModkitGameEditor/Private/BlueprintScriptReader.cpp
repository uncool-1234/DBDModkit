#include "BlueprintScriptReader.h"

TArray<FScriptExpression> FScriptParser::Parse(const UStruct* Function)
{
	TArray<FScriptExpression> Result;
	if (!Function || Function->Script.IsEmpty())
	{
		return Result;
	}
	FScriptParser Parser(Function->Script);
	FScriptExpression Root;
	Parser.Current = &Root;
	FArchive Unused;
	int32 Code = 0;
	while (Code < Parser.Script.Num() && Parser.SerializeExpr(Code, Unused) != EX_EndOfScript)
	{
	}
	return MoveTemp(Root.Children);
}

FScriptParser::FScriptParser(const TArray<uint8>& InScript)
	: Script(InScript)
{
}

template <typename T>
void FScriptParser::ReadNumber(int32& iCode)
{
	if constexpr (sizeof(T) <= sizeof(uint64))
	{
		Current->Number = 0;
		FMemory::Memcpy(&Current->Number, &Script[iCode], sizeof(T));
	}
	iCode += sizeof(T);
}

void FScriptParser::ReadPointer(int32& iCode)
{
	ScriptPointerType Value = 0;
	FMemory::Memcpy(&Value, &Script[iCode], sizeof(ScriptPointerType));
	Current->Pointer = reinterpret_cast<const void*>(Value);
	iCode += sizeof(ScriptPointerType);
}

void FScriptParser::ReadName(int32& iCode)
{
	FScriptName Value;
	FMemory::Memcpy(&Value, &Script[iCode], sizeof(FScriptName));
	Current->Name = ScriptNameToName(Value);
	iCode += sizeof(FScriptName);
}

EExprToken FScriptParser::SerializeExpr(int32& iCode, FArchive& Ar)
{
	FScriptExpression Node;
	Node.Offset = iCode;
	FScriptExpression* const Parent = Current;
	Current = &Node;
	const EExprToken Token = ReadOperands(iCode, Ar);
	Node.Token = Token;
	Current = Parent;
	Parent->Children.Add(MoveTemp(Node));
	return Token;
}

EExprToken FScriptParser::ReadOperands(int32& iCode, FArchive& Ar)
{
#define XFER(T) { ReadNumber<T>(iCode); }
#define XFERPTR(T) { ReadPointer(iCode); }
#define XFERTOBJPTR() { ReadPointer(iCode); }
#define XFERNAME() { ReadName(iCode); }
#define SERIALIZEEXPR_INC
#define SERIALIZEEXPR_AUTO_UNDEF_XFER_MACROS
#include "UObject/ScriptSerialization.h"
#undef SERIALIZEEXPR_INC
#undef SERIALIZEEXPR_AUTO_UNDEF_XFER_MACROS
#undef XFERTOBJPTR
#undef XFER_OBJECT_POINTER
#undef XFER_TOBJECT_PTR
	return Expr;
}
