// The reading of borders, randomizer spawners and generator reactions from Blueprint scripts is a C++ port of the ProceduralMaps Blueprint readers of CUE4Parse
// (https://github.com/FabianFG/CUE4Parse, CUE4Parse/GameTypes/DBD/Objects/ProceduralMaps/Blueprints), Copyright (c) 2026 FabianFG,
// licensed under the Apache License, Version 2.0 (LICENSE-APACHE-2.0.txt in the plugin folder).
// Changed from the original: rewritten in C++ on loaded classes of the editor. See THIRD_PARTY_NOTICES.md in the plugin folder.

#include "ProceduralClassReader.h"

#include "Chaos/TriangleMeshImplicitObject.h"
#include "Components/BoxComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/ChildActorComponent.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/SphereComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/CollisionProfile.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/SkinnedAsset.h"
#include "Engine/StaticMesh.h"
#include "GameDataReflection.h"
#include "GameFramework/Actor.h"
#include "MapGenerator.h"
#include "PhysicsEngine/BodySetup.h"
#include "UObject/Script.h"

using namespace ProceduralLayout;

namespace
{
	const TCHAR* const ConstructionScriptName = TEXT("UserConstructionScript");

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
		static TArray<FScriptExpression> Parse(const UStruct* Function)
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

	private:
		explicit FScriptParser(const TArray<uint8>& InScript)
			: Script(InScript)
		{
		}

		static FLinkerLoad* GetLinker() { return nullptr; }

		EExprToken SerializeExpr(int32& iCode, FArchive& Ar)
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

		template <typename T>
		void ReadNumber(int32& iCode)
		{
			if constexpr (sizeof(T) <= sizeof(uint64))
			{
				Current->Number = 0;
				FMemory::Memcpy(&Current->Number, &Script[iCode], sizeof(T));
			}
			iCode += sizeof(T);
		}

		void ReadPointer(int32& iCode)
		{
			ScriptPointerType Value = 0;
			FMemory::Memcpy(&Value, &Script[iCode], sizeof(ScriptPointerType));
			Current->Pointer = reinterpret_cast<const void*>(Value);
			iCode += sizeof(ScriptPointerType);
		}

		void ReadName(int32& iCode)
		{
			FScriptName Value;
			FMemory::Memcpy(&Value, &Script[iCode], sizeof(FScriptName));
			Current->Name = ScriptNameToName(Value);
			iCode += sizeof(FScriptName);
		}

		// The engine's expression layout with operands recorded on the current node.
		EExprToken ReadOperands(int32& iCode, FArchive& Ar)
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

		TArray<uint8> Script; // the engine's expression layout needs a mutable array of this name
		FScriptExpression* Current = nullptr;
	};

	// Blueprint classes of a class, base class first.
	TArray<UBlueprintGeneratedClass*> GetBlueprintChain(UBlueprintGeneratedClass* Class)
	{
		TArray<UBlueprintGeneratedClass*> Chain;
		for (UBlueprintGeneratedClass* Current = Class; Current; Current = Cast<UBlueprintGeneratedClass>(Current->GetSuperClass()))
		{
			Chain.Insert(Current, 0);
		}
		return Chain;
	}

	// Place of a component below the root, for the components attached to it.
	struct FParentPlace
	{
		TArray<FTransform> Links; // relative transforms from the root, or from the last detached component, down to the component
		const USceneComponent* Component = nullptr;
		EComponentMobility::Type Mobility = EComponentMobility::Static;
		bool bDetached = false;
	};

	// Socket or bone of a component in the pose an actor is spawned with. A skinned component that is not registered has no pose of its own.
	FTransform GetSocketPlace(const USceneComponent* Component, FName Socket)
	{
		const USkinnedMeshComponent* Skinned = Cast<USkinnedMeshComponent>(Component);
		const USkinnedAsset* Asset = Skinned ? Skinned->GetSkinnedAsset() : nullptr;
		return Asset ? FTransform(Asset->GetComposedRefPoseMatrix(Socket)) : Component->GetSocketTransform(Socket, RTS_Component);
	}

	bool IsMirrored(const FTransform& Transform)
	{
		return Transform.GetScale3D().GetMin() < 0.0;
	}

	// Mobility of a native component of a Blueprint class. The component of the native class's default object has the game's value; the one of the Blueprint's default
	// object has only what the Blueprint changed, on top of the defaults of the component class.
	EComponentMobility::Type GetNativeMobility(const USceneComponent* Component, const TArray<UBlueprintGeneratedClass*>& Chain)
	{
		const UClass* NativeClass = Chain.IsEmpty() ? nullptr : Chain[0]->GetSuperClass();
		const USceneComponent* Native = NativeClass ? Cast<USceneComponent>(StaticFindObjectFast(USceneComponent::StaticClass(), NativeClass->GetDefaultObject(), Component->GetFName())) : nullptr;
		const bool bUnchanged = Component->Mobility == Component->GetClass()->GetDefaultObject<USceneComponent>()->Mobility;
		return Native && bUnchanged ? Native->Mobility : Component->Mobility;
	}

	const UFunction* FindOwnFunction(const UClass* Class, const TCHAR* Name)
	{
		return Class->FindFunctionByName(FName(Name), EIncludeSuperFlag::ExcludeSuper);
	}

	TArray<FWeightedClass> ReadElements(const UStruct* Struct, const void* Container, const TCHAR* Field)
	{
		TArray<FWeightedClass> Elements;
		ForEachStructElement(Struct, Container, Field, [&Elements](const UStruct* ElementStruct, const void* Element)
		{
			FWeightedClass& Entry = Elements.AddDefaulted_GetRef();
			FSoftObjectPath Path;
			ReadSoftPathField(ElementStruct, Element, TEXT("SceneElement"), Path);
			Entry.ClassPath = Path.IsNull() ? FString() : Path.ToString();
			double Weight = 1.0;
			ReadNumberField(ElementStruct, Element, TEXT("Weight"), Weight);
			Entry.Weight = static_cast<float>(Weight);
		});
		return Elements;
	}

	TArray<TArray<FWeightedClass>> ReadElementLists(const UStruct* Struct, const void* Container, const TCHAR* Field)
	{
		TArray<TArray<FWeightedClass>> Lists;
		ForEachStructElement(Struct, Container, Field, [&Lists](const UStruct* ListStruct, const void* List)
		{
			Lists.Add(ReadElements(ListStruct, List, TEXT("ObjectsToBeSpawned")));
		});
		return Lists;
	}

	int32 ReadInt(const UStruct* Struct, const void* Container, const TCHAR* Field, int32 Default)
	{
		int64 Value = Default;
		ReadIntField(Struct, Container, Field, Value);
		return static_cast<int32>(Value);
	}

	double ReadDouble(const UStruct* Struct, const void* Container, const TCHAR* Field, double Default)
	{
		ReadNumberField(Struct, Container, Field, Default);
		return Default;
	}

	bool ReadBool(const UStruct* Struct, const void* Container, const TCHAR* Field, bool bDefault)
	{
		ReadBoolField(Struct, Container, Field, bDefault);
		return bDefault;
	}

	FString ReadPath(const UStruct* Struct, const void* Container, const TCHAR* Field)
	{
		FSoftObjectPath Path;
		return ReadSoftPathField(Struct, Container, Field, Path) && !Path.IsNull() ? Path.ToString() : FString();
	}

	// First entry of an array of soft classes, empty when there is none.
	FString ReadFirstPath(const UStruct* Struct, const void* Container, const TCHAR* Field)
	{
		const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Struct->FindPropertyByName(FName(Field)));
		const FSoftObjectProperty* ItemProperty = ArrayProperty ? CastField<FSoftObjectProperty>(ArrayProperty->Inner) : nullptr;
		if (!ItemProperty)
		{
			return FString();
		}
		FScriptArrayHelper Helper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(Container));
		const FSoftObjectPath Path = Helper.Num() > 0 ? ItemProperty->GetPropertyValue(Helper.GetRawPtr(0)).ToSoftObjectPath() : FSoftObjectPath();
		return Path.IsNull() ? FString() : Path.ToString();
	}

	// The collision settings a mesh component has once it is registered: those of its mesh with bUseDefaultCollision. A template of a loaded class
	// holds them in its own body only when the mesh was loaded before the template.
	const FBodyInstance& GetCollisionSettings(const UStaticMeshComponent* Component)
	{
		const UStaticMesh* Mesh = Component->GetStaticMesh();
		const UBodySetup* Body = Mesh ? Mesh->GetBodySetup() : nullptr;
		return Body && Component->bUseDefaultCollision && const_cast<UStaticMeshComponent*>(Component)->SupportsDefaultCollision() ? Body->DefaultInstance : Component->BodyInstance;
	}

	// Simple collision of a colliding mesh component as boxes relative to the component.
	TArray<FBox> ReadCollisionBoxes(const UStaticMeshComponent* Component)
	{
		TArray<FBox> Boxes;
		const UStaticMesh* Mesh = Component->GetStaticMesh();
		const UBodySetup* Body = Mesh ? Mesh->GetBodySetup() : nullptr;
		if (!Body || GetCollisionSettings(Component).GetCollisionProfileName() == FName(TEXT("NoCollision")) || GetCollisionSettings(Component).GetCollisionEnabled(false) == ECollisionEnabled::NoCollision)
		{
			return Boxes;
		}
		TArray<FBox> Shapes;
		for (const FKConvexElem& Convex : Body->AggGeom.ConvexElems)
		{
			Shapes.Add(Convex.ElemBox.TransformBy(Convex.GetTransform()));
		}
		for (const FKBoxElem& Box : Body->AggGeom.BoxElems)
		{
			const FVector Extent(Box.X * 0.5, Box.Y * 0.5, Box.Z * 0.5);
			Shapes.Add(FBox(-Extent, Extent).TransformBy(Box.GetTransform()));
		}
		for (const FKSphereElem& Sphere : Body->AggGeom.SphereElems)
		{
			Shapes.Add(Sphere.CalcAABB(FTransform::Identity, 1.f));
		}
		for (const FKSphylElem& Capsule : Body->AggGeom.SphylElems)
		{
			Shapes.Add(Capsule.CalcAABB(FTransform::Identity, 1.f));
		}
		const UInstancedStaticMeshComponent* Instanced = Cast<UInstancedStaticMeshComponent>(Component);
		if (!Instanced)
		{
			return Shapes;
		}
		for (const FInstancedStaticMeshInstanceData& Instance : Instanced->PerInstanceSMData)
		{
			for (const FBox& Shape : Shapes)
			{
				Boxes.Add(Shape.TransformBy(FTransform(Instance.Transform)));
			}
		}
		return Boxes;
	}

	FQueryShape MakeBoxShape(const FVector& Extent, const FTransform& Transform)
	{
		FQueryShape Shape;
		for (int32 Corner = 0; Corner < 8; ++Corner)
		{
			Shape.Points.Add(Transform.TransformPosition(FVector(Corner & 1 ? Extent.X : -Extent.X, Corner & 2 ? Extent.Y : -Extent.Y, Corner & 4 ? Extent.Z : -Extent.Z)));
		}
		return Shape;
	}

	// A sphere, or a capsule along Z whose half height includes the caps, as the hull of points on its surface.
	FQueryShape MakeRoundShape(double Radius, double HalfHeight, const FTransform& Transform)
	{
		constexpr int32 Sides = 16, Rings = 4;
		const double Middle = FMath::Max(HalfHeight - Radius, 0.0);
		FQueryShape Shape;
		for (int32 Side = 0; Side < Sides; ++Side)
		{
			for (int32 Ring = 0; Ring <= Rings; ++Ring)
			{
				const double Angle = UE_DOUBLE_TWO_PI * Side / Sides;
				const double Height = UE_DOUBLE_HALF_PI * Ring / Rings;
				const FVector Point(Radius * FMath::Cos(Angle) * FMath::Cos(Height), Radius * FMath::Sin(Angle) * FMath::Cos(Height), Middle + Radius * FMath::Sin(Height));
				Shape.Points.Add(Transform.TransformPosition(Point));
				Shape.Points.Add(Transform.TransformPosition(FVector(Point.X, Point.Y, -Point.Z)));
			}
		}
		return Shape;
	}

	bool IsQueryEnabled(ECollisionEnabled::Type Enabled)
	{
		return Enabled == ECollisionEnabled::QueryOnly || Enabled == ECollisionEnabled::QueryAndPhysics;
	}

	// ECC_GameTraceChannel15 is the game's object type Ground.
	bool StopsPawns(ECollisionResponse PawnResponse, ECollisionChannel ObjectType)
	{
		return PawnResponse == ECR_Block && ObjectType != ECC_GameTraceChannel15;
	}

	// BP_CollisionTool makes its only component in its construction script, from the settings of the child actor component that holds it.
	void ReadCollisionTool(const AActor* Actor, FTemplateComponent& Entry)
	{
		const UClass* Class = Actor->GetClass();
		FString ShapeName, ProfileName;
		ReadEnumNameField(Class, Actor, TEXT("Collision shape"), ShapeName);
		ReadEnumNameField(Class, Actor, TEXT("Collision profile"), ProfileName);
		const TPair<const TCHAR*, const TCHAR*> Profiles[] =
		{
			{ TEXT("NewEnumerator0"), TEXT("CharacterBlocker") }, { TEXT("NewEnumerator4"), TEXT("ProjectileBlocker") }, { TEXT("NewEnumerator6"), TEXT("CameraBlocker") },
			{ TEXT("NewEnumerator8"), TEXT("CameraCharacterBlocker") }, { TEXT("NewEnumerator9"), TEXT("Ground") },
		};
		FCollisionResponseTemplate Profile;
		bool bCollides = false;
		for (const TPair<const TCHAR*, const TCHAR*>& Candidate : Profiles)
		{
			bCollides |= ProfileName.EndsWith(Candidate.Key) && UCollisionProfile::Get()->GetProfileTemplate(Candidate.Value, Profile) && IsQueryEnabled(Profile.CollisionEnabled);
		}
		if (!bCollides)
		{
			return;
		}
		Entry.bStopsPawns = StopsPawns(static_cast<ECollisionResponse>(Profile.ResponseToChannels.GetResponse(ECC_Pawn)), Profile.ObjectType);
		if (ShapeName.EndsWith(TEXT("NewEnumerator1")))
		{
			const double Radius = ReadDouble(Class, Actor, TEXT("Sphere collision size"), 64.0);
			Entry.Shapes.Add(MakeRoundShape(Radius, Radius, FTransform::Identity));
		}
		else if (ShapeName.EndsWith(TEXT("NewEnumerator3")))
		{
			Entry.Shapes.Add(MakeRoundShape(ReadDouble(Class, Actor, TEXT("Capsule radius size"), 80.0), ReadDouble(Class, Actor, TEXT("Capsule height size"), 120.0), FTransform::Identity));
		}
		else
		{
			const FStructProperty* Size = CastField<FStructProperty>(Class->FindPropertyByName(TEXT("Box collision size")));
			const FVector Extent = Size && Size->Struct == TBaseStructure<FVector>::Get() ? *Size->ContainerPtrToValuePtr<FVector>(Actor) : FVector(50.0);
			Entry.Shapes.Add(MakeBoxShape(Extent, FTransform::Identity));
		}
	}

	// One box around the simple collision of a mesh component that stops pawns, per instance and relative to the component.
	TArray<FBox> ReadPreviewBounds(const UStaticMeshComponent* Component)
	{
		TArray<FBox> Boxes;
		const UBodySetup* Body = Component->GetStaticMesh() ? Component->GetStaticMesh()->GetBodySetup() : nullptr;
		if (!Body || Body->AggGeom.GetElementCount() == 0 || GetCollisionSettings(Component).GetResponseToChannel(ECC_Pawn) != ECR_Block)
		{
			return Boxes;
		}
		FBoxSphereBounds Bounds;
		Body->AggGeom.CalcBoxSphereBounds(Bounds, FTransform::Identity);
		if (const UInstancedStaticMeshComponent* Instanced = Cast<UInstancedStaticMeshComponent>(Component))
		{
			for (const FInstancedStaticMeshInstanceData& Instance : Instanced->PerInstanceSMData)
			{
				Boxes.Add(Bounds.GetBox().TransformBy(FTransform(Instance.Transform)));
			}
		}
		else
		{
			Boxes.Add(Bounds.GetBox());
		}
		return Boxes;
	}

	// Spawner variables per side from the assignments of the Borders array in a construction script.
	void ReadBorderScript(const TArray<FScriptExpression>& Script, TMap<FString, EDirection>& Borders)
	{
		struct FAssignment
		{
			int32 Direction = INDEX_NONE;
			TArray<FString> Elements;
		};
		TMap<FString, TArray<FString>> Arrays;
		TMap<FString, FAssignment> Assignments;
		for (const FScriptExpression& Expression : Script)
		{
			if (Expression.Token == EX_SetArray && Expression.Children.Num() > 0 && Expression.Children[0].IsLocal())
			{
				TArray<FString>& Items = Arrays.FindOrAdd(Expression.Children[0].GetVariable());
				Items.Reset();
				for (int32 Index = 1; Index < Expression.Children.Num(); ++Index)
				{
					const FString Variable = Expression.Children[Index].GetVariable();
					if (!Variable.IsEmpty())
					{
						Items.Add(Variable);
					}
				}
				continue;
			}
			if (Expression.Token != EX_Let || Expression.Children.Num() != 2)
			{
				continue;
			}
			const FScriptExpression& Target = Expression.Children[0];
			const FScriptExpression& Value = Expression.Children[1];
			if (Target.Token == EX_StructMemberContext && Target.Children.Num() == 1 && Target.Children[0].IsLocal())
			{
				FAssignment& Assignment = Assignments.FindOrAdd(Target.Children[0].GetVariable());
				const FString Member = Target.GetPropertyName();
				if (Member == TEXT("Direction") && (Value.Token == EX_ByteConst || Value.Token == EX_IntConstByte))
				{
					Assignment.Direction = static_cast<int32>(Value.Number);
				}
				else if (Member == TEXT("Elements") && Value.IsLocal())
				{
					if (const TArray<FString>* Items = Arrays.Find(Value.GetVariable()))
					{
						Assignment.Elements = *Items;
					}
				}
			}
			else if (Target.IsInstance() && Target.GetVariable() == TEXT("Borders") && Value.IsLocal())
			{
				const TArray<FString>* Names = Arrays.Find(Value.GetVariable());
				if (!Names)
				{
					continue;
				}
				Borders.Reset();
				for (const FString& Name : *Names)
				{
					const FAssignment* Assignment = Assignments.Find(Name);
					if (!Assignment || Assignment->Direction < 0 || Assignment->Direction > static_cast<int32>(EDirection::DownRight))
					{
						continue;
					}
					for (const FString& Spawner : Assignment->Elements)
					{
						Borders.Add(Spawner, static_cast<EDirection>(Assignment->Direction));
					}
				}
			}
		}
	}

	TMap<FString, EDirection> ReadBorders(const TArray<UBlueprintGeneratedClass*>& Chain)
	{
		TMap<FString, EDirection> Borders;
		const FArrayProperty* Property = CastField<FArrayProperty>(Chain.Last()->FindPropertyByName(TEXT("Borders")));
		const UClass* BorderTile = Property ? Property->GetOwnerClass() : nullptr;
		if (!BorderTile || BorderTile->GetName() != TEXT("BorderTile"))
		{
			return Borders;
		}
		for (UBlueprintGeneratedClass* Class : Chain)
		{
			ReadBorderScript(FScriptParser::Parse(FindOwnFunction(Class, ConstructionScriptName)), Borders);
		}
		return Borders;
	}

	// The instructions of a construction script that assign randomizer spawners. Branches are kept only when every condition is a random bool of the tile's shared stream.
	TArray<FScriptOp> ReadRandomizerScript(const TArray<FScriptExpression>& Script, const TMap<FString, TArray<FString>>& Randomizers)
	{
		TArray<FString> RandomBools;
		for (const FScriptExpression& Expression : Script)
		{
			if (Expression.Token == EX_LetBool && Expression.Children.Num() == 2 && Expression.Children[0].IsLocal() && Expression.Children[1].IsCall(TEXT("RandomBoolFromStream"))
				&& Expression.Children[1].Children.Num() > 0 && Expression.Children[1].Children[0].GetVariable() == TEXT("SharedTileRandomizer"))
			{
				RandomBools.AddUnique(Expression.Children[0].GetVariable());
			}
		}
		bool bFollowBranches = !RandomBools.IsEmpty();
		for (const FScriptExpression& Expression : Script)
		{
			bFollowBranches &= Expression.Token != EX_JumpIfNot || (Expression.Children.Num() == 1 && Expression.Children[0].IsLocal() && RandomBools.Contains(Expression.Children[0].GetVariable()));
		}

		TArray<FScriptOp> Ops;
		TArray<int32> OpOffsets;
		auto AddOp = [&Ops, &OpOffsets](FScriptOp::EKind Kind, const FString& Name, int32 Offset) -> FScriptOp&
		{
			FScriptOp& Op = Ops.AddDefaulted_GetRef();
			Op.Kind = Kind;
			Op.Name = Name;
			OpOffsets.Add(Offset);
			return Op;
		};
		for (const FScriptExpression& Expression : Script)
		{
			const TArray<FScriptExpression>& Children = Expression.Children;
			if (Expression.Token == EX_LetBool && bFollowBranches && Children.Num() == 2 && Children[0].IsLocal() && RandomBools.Contains(Children[0].GetVariable()))
			{
				AddOp(FScriptOp::EKind::RandomBool, Children[0].GetVariable(), Expression.Offset);
			}
			else if (Expression.Token == EX_JumpIfNot && bFollowBranches)
			{
				AddOp(FScriptOp::EKind::JumpIfNot, Children[0].GetVariable(), Expression.Offset).Target = static_cast<int32>(Expression.Number);
			}
			else if (Expression.Token == EX_Jump && bFollowBranches)
			{
				AddOp(FScriptOp::EKind::Jump, FString(), Expression.Offset).Target = static_cast<int32>(Expression.Number);
			}
			else if (Expression.Token == EX_SetArray && Children.Num() > 0 && Children[0].IsLocal())
			{
				FScriptOp& Op = AddOp(FScriptOp::EKind::SetArray, Children[0].GetVariable(), Expression.Offset);
				for (int32 Index = 1; Index < Children.Num(); ++Index)
				{
					if (Children[Index].IsInstance())
					{
						Op.Items.Add(Children[Index].GetVariable());
					}
				}
			}
			else if (Expression.Token == EX_Let && Children.Num() == 2 && Children[0].Token == EX_Context && Children[0].Children.Num() == 2 && Children[1].IsLocal())
			{
				const FScriptExpression& Object = Children[0].Children[0];
				const FScriptExpression& Member = Children[0].Children[1];
				if (Object.IsInstance() && Member.IsInstance() && Member.GetVariable() == TEXT("Spawners") && Randomizers.Contains(Object.GetVariable()))
				{
					AddOp(FScriptOp::EKind::Assign, Object.GetVariable(), Expression.Offset).Source = Children[1].GetVariable();
				}
			}
		}
		// Jump targets are code offsets: the first kept instruction at or after the offset.
		for (FScriptOp& Op : Ops)
		{
			if (Op.Kind == FScriptOp::EKind::Jump || Op.Kind == FScriptOp::EKind::JumpIfNot)
			{
				const int32 Offset = Op.Target;
				const int32 Index = OpOffsets.IndexOfByPredicate([Offset](int32 Candidate) { return Candidate >= Offset; });
				Op.Target = Index == INDEX_NONE ? Ops.Num() : Index;
			}
		}
		return Ops;
	}

	// A door Blueprint whose InitializeAsOpen only destroys the actor.
	bool IsRemovedWhenOpen(const FString& DoorClassPath)
	{
		const UClass* DoorClass = DoorClassPath.IsEmpty() ? nullptr : Cast<UClass>(FSoftObjectPath(DoorClassPath).TryLoad());
		const TArray<FScriptExpression> Script = FScriptParser::Parse(DoorClass ? FindOwnFunction(DoorClass, TEXT("InitializeAsOpen")) : nullptr);
		return Script.Num() == 3 && Script[0].Token == EX_VirtualFunction && Script[0].Name == FName(TEXT("K2_DestroyActor")) && Script[1].Token == EX_Return && Script[2].Token == EX_EndOfScript;
	}

	bool OpensDoor(const UFunction* Function)
	{
		return FScriptParser::Parse(Function).ContainsByPredicate([](const FScriptExpression& Expression)
		{
			return Expression.Token == EX_Context && Expression.Children.Num() == 2 && Expression.Children[0].Token == EX_InterfaceContext
				&& Expression.Children[1].Token == EX_LocalVirtualFunction && Expression.Children[1].Name == FName(TEXT("InitAsOpen"));
		});
	}

	// Reactions in OnSetSpawnObject: a tagged generator point selects the content of a spawner or keeps a door that is removed otherwise.
	TArray<FGeneratorRule> ReadGeneratorRules(const TArray<UBlueprintGeneratedClass*>& Chain, const FClassTemplate& Template)
	{
		TArray<FGeneratorRule> Rules;
		for (int32 ClassIndex = Chain.Num() - 1; ClassIndex >= 0; --ClassIndex)
		{
			const TArray<FScriptExpression> Handler = FScriptParser::Parse(FindOwnFunction(Chain[ClassIndex], TEXT("OnSetSpawnObject")));
			const FScriptExpression* PointAssignment = Handler.FindByPredicate([](const FScriptExpression& Expression)
			{
				return Expression.Token == EX_LetValueOnPersistentFrame && Expression.Children.Num() == 1 && Expression.Children[0].GetVariable() == TEXT("tileSpawnPoint");
			});
			if (!PointAssignment)
			{
				continue;
			}
			const FString SpawnPoint = PointAssignment->GetPropertyName();
			for (const FScriptExpression& Call : Handler)
			{
				if (Call.Token != EX_LocalFinalFunction)
				{
					continue;
				}
				FString Tag;
				for (const FScriptExpression& Expression : FScriptParser::Parse(Call.GetFunction()))
				{
					if (Expression.Token == EX_LetBool && Expression.Children.Num() == 2 && Expression.Children[1].Token == EX_Context && Expression.Children[1].Children.Num() == 2)
					{
						const FScriptExpression& Check = Expression.Children[1].Children[1];
						if (Expression.Children[1].Children[0].GetVariable() == SpawnPoint && Check.IsCall(TEXT("ComponentHasTag")))
						{
							Tag = Check.Children.Num() > 0 && Check.Children[0].Token == EX_NameConst ? Check.Children[0].Name.ToString() : FString();
						}
					}
					else if (Tag.IsEmpty())
					{
						continue;
					}
					else if (Expression.Token == EX_Context && Expression.Children.Num() == 2 && Expression.Children[0].IsInstance() && Expression.Children[1].IsCall(TEXT("AuthoritySelect")))
					{
						const FString Variable = Expression.Children[0].GetVariable();
						const TArray<FScriptExpression>& Parameters = Expression.Children[1].Children;
						const FTemplateComponent* Spawner = Template.Components.FindByPredicate([&Variable](const FTemplateComponent& Component) { return Component.Kind == EComponentKind::Spawner && Component.Variable == Variable; });
						if (Spawner && Parameters.Num() > 0 && (Parameters[0].Token == EX_True || Parameters[0].Token == EX_False))
						{
							Rules.Add({ Tag, Variable, true, Parameters[0].Token == EX_True ? Spawner->Activated : Spawner->Deactivated });
						}
					}
					else if (Expression.Token == EX_LocalVirtualFunction && Expression.Children.Num() > 0 && Expression.Children[0].IsInstance() && OpensDoor(FindOwnFunction(Chain[ClassIndex], *Expression.Name.ToString())))
					{
						const FString Variable = Expression.Children[0].GetVariable();
						const FTemplateComponent* Door = Template.Components.FindByPredicate([&Variable](const FTemplateComponent& Component) { return Component.Kind == EComponentKind::ChildActor && Component.Variable == Variable; });
						if (Door && IsRemovedWhenOpen(Door->ChildClass))
						{
							Rules.Add({ Tag, Variable, false, {} });
						}
					}
				}
			}
		}
		return Rules;
	}
}

FProceduralClassReader::FProceduralClassReader()
	: SpawnerClass(LoadObject<UClass>(nullptr, TEXT("/Script/DeadByDaylight.ActorSpawner")))
	, SpawnPointClass(LoadObject<UClass>(nullptr, TEXT("/Script/DeadByDaylight.TileSpawnPoint")))
	, PointSelectorClass(LoadObject<UClass>(nullptr, TEXT("/Script/DeadByDaylight.TileSpawnPointSelector")))
	, RandomizerClass(LoadObject<UClass>(nullptr, TEXT("/Script/DeadByDaylight.ObjectRandomizer")))
	, VariationSpawnerClass(LoadObject<UClass>(nullptr, TEXT("/Script/DeadByDaylight.ActorVariationSpawner")))
	, TileClass(LoadObject<UClass>(nullptr, TEXT("/Script/DeadByDaylight.Tile")))
	, ExitGateClass(LoadObject<UClass>(nullptr, TEXT("/Script/DeadByDaylight.EscapeDoor")))
{
	if (!ExitGateClass)
	{
		UE_LOG(LogDbdMapGenerator, Warning, TEXT("Map Generator: the native class EscapeDoor is not found, exit gates count as other content"));
	}
}

bool FProceduralClassReader::IsReady() const
{
	return SpawnerClass && SpawnPointClass && RandomizerClass && VariationSpawnerClass;
}

UClass* FProceduralClassReader::FindClass(const FString& ClassPath) const
{
	const FEntry* Entry = Classes.Find(ClassPath);
	return Entry ? Entry->Class.Get() : nullptr;
}

const TArray<FQueryShape>& FProceduralClassReader::FindCollision(const FString& MeshPath)
{
	if (const TUniquePtr<TArray<FQueryShape>>* Known = Collisions.Find(MeshPath))
	{
		return **Known;
	}
	TUniquePtr<TArray<FQueryShape>> Shapes = MakeUnique<TArray<FQueryShape>>();
	const UStaticMesh* Mesh = Cast<UStaticMesh>(FSoftObjectPath(MeshPath).TryLoad());
	UBodySetup* Body = Mesh ? Mesh->GetBodySetup() : nullptr;
	if (Body && Body->GetCollisionTraceFlag() == CTF_UseSimpleAsComplex)
	{
		for (const FKConvexElem& Convex : Body->AggGeom.ConvexElems)
		{
			FQueryShape& Shape = Shapes->AddDefaulted_GetRef();
			for (const FVector& Point : Convex.VertexData)
			{
				Shape.Points.Add(Convex.GetTransform().TransformPosition(Point));
			}
		}
		for (const FKBoxElem& Box : Body->AggGeom.BoxElems)
		{
			Shapes->Add(MakeBoxShape(FVector(Box.X * 0.5, Box.Y * 0.5, Box.Z * 0.5), Box.GetTransform()));
		}
		for (const FKSphereElem& Sphere : Body->AggGeom.SphereElems)
		{
			Shapes->Add(MakeRoundShape(Sphere.Radius, Sphere.Radius, Sphere.GetTransform()));
		}
		for (const FKSphylElem& Capsule : Body->AggGeom.SphylElems)
		{
			Shapes->Add(MakeRoundShape(Capsule.Radius, Capsule.Length * 0.5 + Capsule.Radius, Capsule.GetTransform()));
		}
	}
	else if (Body)
	{
		Body->CreatePhysicsMeshes();
		for (const Chaos::FTriangleMeshImplicitObjectPtr& Triangles : Body->TriMeshGeometries)
		{
			if (!Triangles.IsValid())
			{
				continue;
			}
			FQueryShape& Shape = Shapes->AddDefaulted_GetRef();
			const auto& Particles = Triangles->Particles();
			for (uint32 Index = 0; Index < Particles.Size(); ++Index)
			{
				Shape.Points.Add(FVector(Particles.GetX(Index)));
			}
			auto AddTriangles = [&Shape](const auto& Buffer)
			{
				for (const auto& Triangle : Buffer)
				{
					Shape.Triangles.Append({ static_cast<int32>(Triangle[0]), static_cast<int32>(Triangle[1]), static_cast<int32>(Triangle[2]) });
				}
			};
			if (Triangles->Elements().RequiresLargeIndices())
			{
				AddTriangles(Triangles->Elements().GetLargeIndexBuffer());
			}
			else
			{
				AddTriangles(Triangles->Elements().GetSmallIndexBuffer());
			}
		}
	}
	return *Collisions.Add(MeshPath, MoveTemp(Shapes));
}

const FClassTemplate* FProceduralClassReader::Find(const FString& ClassPath)
{
	if (ClassPath.IsEmpty())
	{
		return nullptr;
	}
	if (const FEntry* Known = Classes.Find(ClassPath))
	{
		return Known->Template.Get();
	}
	UBlueprintGeneratedClass* Class = Cast<UBlueprintGeneratedClass>(FSoftObjectPath(ClassPath).TryLoad());
	if (!Class || !Class->IsChildOf(AActor::StaticClass()))
	{
		Classes.Add(ClassPath);
		MissingClasses.Add(ClassPath);
		return nullptr;
	}

	TUniquePtr<FClassTemplate> Template = MakeUnique<FClassTemplate>();
	Template->ClassPath = Class->GetPathName();
	const TArray<UBlueprintGeneratedClass*> Chain = GetBlueprintChain(Class);

	// The root is the native one, else the first component. Transforms are relative to it.
	const AActor* DefaultActor = Cast<AActor>(Class->GetDefaultObject());
	const USceneComponent* NativeRoot = DefaultActor ? DefaultActor->GetRootComponent() : nullptr;
	bool bHasRoot = NativeRoot != nullptr;
	Template->bNativeRoot = bHasRoot;
	Template->bTile = TileClass && Class->IsChildOf(TileClass);
	Template->bExitGate = ExitGateClass && Class->IsChildOf(ExitGateClass);
	Template->RootTransform = NativeRoot ? NativeRoot->GetRelativeTransform() : FTransform::Identity;
	for (const FName& Tag : DefaultActor ? DefaultActor->Tags : TArray<FName>())
	{
		Template->ActorTags.Add(Tag.ToString());
	}
	// Components the game takes for the size of a preview: the meshes at the root nodes of the class's own script, or what hangs directly below the other root nodes.
	TSet<const USCS_Node*> PreviewNodes;
	if (const UBlueprintGeneratedClass* Own = Chain.Num() > 0 ? Chain.Last() : nullptr; Own && Own->SimpleConstructionScript)
	{
		for (const USCS_Node* Root : Own->SimpleConstructionScript->GetRootNodes())
		{
			if (Root && Cast<UStaticMeshComponent>(Root->ComponentTemplate))
			{
				PreviewNodes.Add(Root);
			}
			else if (Root)
			{
				PreviewNodes.Append(Root->GetChildNodes());
			}
		}
	}
	TMap<FName, FParentPlace> PlacesByName;
	FParentPlace RootPlace;
	RootPlace.Component = NativeRoot;
	if (NativeRoot)
	{
		RootPlace.Mobility = GetNativeMobility(NativeRoot, Chain);
	}
	TMap<const UObject*, FString> SpawnerVariables;
	TArray<TPair<FString, const USceneComponent*>> Randomizers;
	TFunction<void(const USCS_Node*, const FParentPlace&)> Visit = [&](const USCS_Node* Node, const FParentPlace& NodeParent)
	{
		if (!Node)
		{
			return;
		}
		const FParentPlace* InheritedParent = Node->ParentComponentOrVariableName.IsNone() ? nullptr : PlacesByName.Find(Node->ParentComponentOrVariableName);
		FParentPlace Place = InheritedParent ? *InheritedParent : NodeParent;
		if (const USceneComponent* Component = Cast<USceneComponent>(Node->GetActualComponentTemplate(Class)))
		{
			if (bHasRoot)
			{
				if (Component->Mobility == EComponentMobility::Static && Place.Mobility != EComponentMobility::Static)
				{
					Place.Links.Reset();
					Place.bDetached = true;
				}
				else if (Place.Component && !Node->AttachToName.IsNone() && Place.Component->DoesSocketExist(Node->AttachToName))
				{
					Place.Links.Add(GetSocketPlace(Place.Component, Node->AttachToName));
				}
				Place.Links.Add(Component->GetRelativeTransform());
			}
			else
			{
				Template->RootTransform = Component->GetRelativeTransform();
				bHasRoot = true;
			}
			Place.Component = Component;
			Place.Mobility = Component->Mobility;
			PlacesByName.Add(Node->GetVariableName(), Place);
			if (Place.Links.IsEmpty())
			{
				RootPlace = Place;
			}

			FTemplateComponent Entry;
			Entry.Variable = Node->GetVariableName().ToString();
			for (const FTransform& Link : Place.Links)
			{
				Entry.Transform = Link * Entry.Transform;
			}
			Entry.bDetached = Place.bDetached;
			if (Place.Links.ContainsByPredicate(&IsMirrored))
			{
				Entry.MirroredLinks = Place.Links;
			}
			Entry.RelativeTransform = Component->GetRelativeTransform();
			Entry.bPreviewPart = PreviewNodes.Contains(Node);
			for (const FName& Tag : Component->ComponentTags)
			{
				Entry.Tags.Add(Tag.ToString());
			}
			const UClass* ComponentClass = Component->GetClass();
			bool bUsed = true;
			if (SpawnerClass && Component->IsA(SpawnerClass))
			{
				Entry.Kind = EComponentKind::Spawner;
				Entry.Type = static_cast<EElement>(FMath::Clamp(ReadInt(ComponentClass, Component, TEXT("Type"), 0), 0, static_cast<int32>(EElement::Count)));
				Entry.bActivatedByDefault = ReadBool(ComponentClass, Component, TEXT("ActivatedByDefault"), true);
				Entry.Weight = ReadDouble(ComponentClass, Component, TEXT("Weight"), 1.0);
				Entry.SpawnCountMax = ReadInt(ComponentClass, Component, TEXT("SpawnCountMax"), 1);
				Entry.PriorityTier = ReadInt(ComponentClass, Component, TEXT("SpawnPriorityTier"), 1);
				Entry.Cost = static_cast<float>(ReadDouble(ComponentClass, Component, TEXT("Cost"), 1.0));
				Entry.bInfluenceable = ReadBool(ComponentClass, Component, TEXT("WeightInfluenceable"), true);
				Entry.bInfluencer = ReadBool(ComponentClass, Component, TEXT("WeightInfluencer"), true);
				Entry.Activated = ReadElements(ComponentClass, Component, TEXT("ActivatedSceneElement"));
				Entry.Deactivated = ReadElements(ComponentClass, Component, TEXT("DeactivatedSceneElement"));
				Entry.Preview = ReadPath(ComponentClass, Component, TEXT("Visualization"));
				SpawnerVariables.Add(Component, Entry.Variable);
			}
			else if (SpawnPointClass && Component->IsA(SpawnPointClass))
			{
				Entry.Kind = EComponentKind::SpawnPoint;
				FString PointType;
				ReadEnumNameField(ComponentClass, Component, TEXT("TileSpawnPointType"), PointType);
				Entry.bInteractable = PointType == TEXT("InteractableObject");
				Entry.bNoPole = ReadPath(ComponentClass, Component, TEXT("Visualization")).Contains(TEXT("NoPole"));
				Entry.ObjectClass = ReadFirstPath(ComponentClass, Component, TEXT("ObjectSpawnModifier"));
				Entry.Weight = ReadDouble(ComponentClass, Component, TEXT("Weight"), 1.0);
				Entry.PriorityTier = ReadInt(ComponentClass, Component, TEXT("_spawnPriorityTier"), 1);
				Entry.bInfluenceable = ReadBool(ComponentClass, Component, TEXT("_weightInfluenceable"), true);
				Entry.bInfluencer = ReadBool(ComponentClass, Component, TEXT("_weightInfluencer"), true);
			}
			else if (PointSelectorClass && Component->IsA(PointSelectorClass))
			{
				TArray<FString>& Points = Template->PointSelectors.AddDefaulted_GetRef();
				ForEachStructElement(ComponentClass, Component, TEXT("_tileSpawnPoints"), [&Points](const UStruct* Struct, const void* Element)
				{
					const FStructProperty* Reference = CastField<FStructProperty>(Struct->FindPropertyByName(TEXT("ComponentReference")));
					FString Name;
					if (Reference && ReadStringField(Reference->Struct, Reference->ContainerPtrToValuePtr<uint8>(Element), TEXT("ComponentProperty"), Name))
					{
						Points.Add(Name);
					}
				});
				bUsed = false;
			}
			else if (RandomizerClass && Component->IsA(RandomizerClass))
			{
				Entry.Kind = EComponentKind::Randomizer;
				Entry.MinPopulation = ReadInt(ComponentClass, Component, TEXT("MinPopulation"), 0);
				Entry.MaxPopulation = ReadInt(ComponentClass, Component, TEXT("MaxPopulation"), 0);
				Entry.ActivatedLists = ReadElementLists(ComponentClass, Component, TEXT("ActivatedSpawnerContentLists"));
				Entry.DeactivatedLists = ReadElementLists(ComponentClass, Component, TEXT("DeactivatedSpawnerContentLists"));
				Randomizers.Add(TPair<FString, const USceneComponent*>(Entry.Variable, Component));
			}
			else if (VariationSpawnerClass && Component->IsA(VariationSpawnerClass))
			{
				Entry.Kind = EComponentKind::VariationSpawner;
				Entry.ChildClass = ReadPath(ComponentClass, Component, TEXT("Visualization"));
				ForEachStructElement(ComponentClass, Component, TEXT("Variations"), [&Entry](const UStruct* Struct, const void* Element)
				{
					Entry.Variations.Add(TPair<int32, FString>(ReadInt(Struct, Element, TEXT("Type"), 0), ReadPath(Struct, Element, TEXT("Element"))));
				});
			}
			else if (const UChildActorComponent* ChildActor = Cast<UChildActorComponent>(Component))
			{
				Entry.Kind = EComponentKind::ChildActor;
				Entry.ChildClass = ChildActor->GetChildActorClass() ? ChildActor->GetChildActorClass()->GetPathName() : FString();
				if (ChildActor->GetChildActorClass() && ChildActor->GetChildActorClass()->GetFName() == FName(TEXT("BP_CollisionTool_C")))
				{
					const AActor* Settings = ChildActor->GetChildActorTemplate();
					ReadCollisionTool(Settings ? Settings : ChildActor->GetChildActorClass()->GetDefaultObject<AActor>(), Entry);
				}
			}
			else if (const UStaticMeshComponent* Mesh = Cast<UStaticMeshComponent>(Component))
			{
				Entry.Kind = EComponentKind::StaticMesh;
				Entry.Boxes = ReadCollisionBoxes(Mesh);
				if (Entry.bPreviewPart)
				{
					Entry.PreviewBounds = ReadPreviewBounds(Mesh);
				}
				if (Mesh->GetStaticMesh() && IsQueryEnabled(GetCollisionSettings(Mesh).GetCollisionEnabled(false)))
				{
					Entry.CollisionMesh = Mesh->GetStaticMesh()->GetPathName();
					Entry.bStopsPawns = StopsPawns(GetCollisionSettings(Mesh).GetResponseToChannel(ECC_Pawn), GetCollisionSettings(Mesh).GetObjectType());
					if (const UInstancedStaticMeshComponent* Instanced = Cast<UInstancedStaticMeshComponent>(Mesh))
					{
						for (const FInstancedStaticMeshInstanceData& Instance : Instanced->PerInstanceSMData)
						{
							Entry.CollisionInstances.Add(FTransform(Instance.Transform));
						}
					}
					else
					{
						Entry.CollisionInstances.Add(FTransform::Identity);
					}
				}
				bUsed = !Entry.Boxes.IsEmpty() || !Entry.PreviewBounds.IsEmpty() || !Entry.CollisionInstances.IsEmpty();
			}
			else if (const UShapeComponent* Volume = Cast<UShapeComponent>(Component))
			{
				Entry.Kind = EComponentKind::StaticMesh;
				const UBoxComponent* Box = Cast<UBoxComponent>(Volume);
				if (Box && Box->BodyInstance.GetCollisionEnabled(false) != ECollisionEnabled::NoCollision)
				{
					Entry.Boxes.Add(FBox(-Box->GetUnscaledBoxExtent(), Box->GetUnscaledBoxExtent()));
				}
				if (IsQueryEnabled(Volume->BodyInstance.GetCollisionEnabled(false)))
				{
					Entry.bStopsPawns = StopsPawns(Volume->GetCollisionResponseToChannel(ECC_Pawn), Volume->GetCollisionObjectType());
					if (Box)
					{
						Entry.Shapes.Add(MakeBoxShape(Box->GetUnscaledBoxExtent(), FTransform::Identity));
					}
					else if (const USphereComponent* Sphere = Cast<USphereComponent>(Volume))
					{
						Entry.Shapes.Add(MakeRoundShape(Sphere->GetUnscaledSphereRadius(), Sphere->GetUnscaledSphereRadius(), FTransform::Identity));
					}
					else if (const UCapsuleComponent* Capsule = Cast<UCapsuleComponent>(Volume))
					{
						Entry.Shapes.Add(MakeRoundShape(Capsule->GetUnscaledCapsuleRadius(), Capsule->GetUnscaledCapsuleHalfHeight(), FTransform::Identity));
					}
				}
				bUsed = !Entry.Boxes.IsEmpty() || !Entry.Shapes.IsEmpty();
			}
			else
			{
				bUsed = false;
			}
			if (bUsed)
			{
				Template->Components.Add(MoveTemp(Entry));
			}
		}
		for (const USCS_Node* Child : Node->GetChildNodes())
		{
			Visit(Child, Place);
		}
	};
	for (const UBlueprintGeneratedClass* Current : Chain)
	{
		if (Current->SimpleConstructionScript)
		{
			for (const USCS_Node* Root : Current->SimpleConstructionScript->GetRootNodes())
			{
				Visit(Root, RootPlace);
			}
		}
	}

	Template->Borders = ReadBorders(Chain);
	for (const TPair<FString, const USceneComponent*>& Randomizer : Randomizers)
	{
		TArray<FString>& Names = Template->RandomizerSpawners.Add(Randomizer.Key);
		const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Randomizer.Value->GetClass()->FindPropertyByName(TEXT("Spawners")));
		const FObjectPropertyBase* ItemProperty = ArrayProperty ? CastField<FObjectPropertyBase>(ArrayProperty->Inner) : nullptr;
		if (ItemProperty)
		{
			FScriptArrayHelper Helper(ArrayProperty, ArrayProperty->ContainerPtrToValuePtr<void>(Randomizer.Value));
			for (int32 Index = 0; Index < Helper.Num(); ++Index)
			{
				if (const FString* Variable = SpawnerVariables.Find(ItemProperty->GetObjectPropertyValue(Helper.GetRawPtr(Index))))
				{
					Names.Add(*Variable);
				}
			}
		}
	}
	if (!Randomizers.IsEmpty())
	{
		for (const UBlueprintGeneratedClass* Current : Chain)
		{
			Template->RandomizerScripts.Add(ReadRandomizerScript(FScriptParser::Parse(FindOwnFunction(Current, ConstructionScriptName)), Template->RandomizerSpawners));
		}
	}
	Template->GeneratorRules = ReadGeneratorRules(Chain, *Template);

	// Reading a class can load and read others, so the entry is added last.
	FEntry& Entry = Classes.Add(ClassPath);
	Entry.Class.Reset(Class);
	Entry.Template = MoveTemp(Template);
	return Entry.Template.Get();
}
