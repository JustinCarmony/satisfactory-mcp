#include "McpArchitecture.h"

#include "Buildables/FGBuildable.h"
#include "Buildables/FGBuildableLightSource.h"
#include "Buildables/FGBuildableLightsControlPanel.h"
#include "Buildables/FGBuildableWidgetSign.h"
#include "EngineUtils.h"
#include "FGCentralStorageSubsystem.h"
#include "FGCharacterPlayer.h"
#include "Equipment/FGBuildGun.h"
#include "Equipment/FGBuildGunPaint.h"
#include "FGColorInterface.h"
#include "FGCustomizationRecipe.h"
#include "FGGameState.h"
#include "FGIconDatabaseSubsystem.h"
#include "FGInventoryComponent.h"
#include "FGPowerConnectionComponent.h"
#include "UObject/UnrealType.h"
#include "FGItemPickup_Spawnable.h"
#include "FGLightweightBuildableSubsystem.h"
#include "FGRecipeManager.h"
#include "UObject/UObjectIterator.h"

namespace McpArchitecture
{
	using namespace McpInternal;

	constexpr int32 MaxTargets = 512;

	FMcpToolResult ArchError(const FString& Message)
	{
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("error"), Message);
		return {true, FinishJson(Reply)};
	}

	bool ReadPoint(const TSharedPtr<FJsonObject>& Object, FVector& Centimeters)
	{
		if (!Object || !Object->TryGetNumberField(TEXT("x"), Centimeters.X)
			|| !Object->TryGetNumberField(TEXT("y"), Centimeters.Y)
			|| !Object->TryGetNumberField(TEXT("z"), Centimeters.Z)
			|| Centimeters.ContainsNaN() || Centimeters.GetAbsMax() > 100000.0) return false;
		Centimeters *= 100.0;
		return true;
	}

	TSharedRef<FJsonObject> PointJson(const FVector& Point)
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetNumberField(TEXT("x"), Point.X);
		Object->SetNumberField(TEXT("y"), Point.Y);
		Object->SetNumberField(TEXT("z"), Point.Z);
		return Object;
	}

	TSharedRef<FJsonObject> RotationJson(const FRotator& Rotation)
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetNumberField(TEXT("yaw"), Rotation.Yaw);
		Object->SetNumberField(TEXT("pitch"), Rotation.Pitch);
		Object->SetNumberField(TEXT("roll"), Rotation.Roll);
		return Object;
	}

	void ResolveSurfaceHit(FHitResult& Hit)
	{
		if (Cast<AFGBuildable>(Hit.GetActor()) || !Hit.GetComponent()) return;
		FInstanceHandle Instance;
		auto* Manager = AAbstractInstanceManager::GetInstanceManager(Hit.GetComponent());
		if (!Manager || !Manager->ResolveHit(Hit, Instance)) return;
		FLightweightBuildableInstanceRef Ref;
		if (!AFGLightweightBuildableSubsystem::ResolveLightweightInstance(Instance, Ref)) return;
		if (AFGBuildable* Temporary = Ref.SpawnTemporaryBuildable())
			Hit.HitObjectHandle = FActorInstanceHandle(Temporary);
	}

	struct FTarget
	{
		AFGBuildable* Actor = nullptr;
		FLightweightBuildableInstanceRef Instance;
		UClass* Class = nullptr;
		FVector At = FVector::ZeroVector;

		TSharedRef<FJsonObject> ToJson() const
		{
			TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
			Object->SetStringField(TEXT("class"), Class->GetName());
			Object->SetObjectField(TEXT("at"), PointJson(At / 100.0));
			if (Actor) Object->SetStringField(TEXT("actor"), Actor->GetName());
			else Object->SetBoolField(TEXT("lightweight"), true);
			return Object;
		}
	};

	bool ReadBox(const TSharedPtr<FJsonObject>& Args, FBox& Box)
	{
		const TSharedPtr<FJsonObject>* Low = nullptr;
		const TSharedPtr<FJsonObject>* High = nullptr;
		FVector Min, Max;
		if (!Args->TryGetObjectField(TEXT("min"), Low) || !Args->TryGetObjectField(TEXT("max"), High)
			|| !ReadPoint(*Low, Min) || !ReadPoint(*High, Max) || Min.X > Max.X || Min.Y > Max.Y || Min.Z > Max.Z) return false;
		Box = FBox(Min, Max);
		return true;
	}

	bool ReadRadius(const TSharedPtr<FJsonObject>& Args, double& RadiusCm)
	{
		double Radius = 0.35;
		if (Args->HasField(TEXT("radius_m")) && !Args->TryGetNumberField(TEXT("radius_m"), Radius)) return false;
		RadiusCm = Radius * 100.0;
		return FMath::IsFinite(Radius) && Radius > 0 && Radius <= 2;
	}

	TArray<FTarget> FindTargets(UWorld* World, const FBox& Box, const FString& ClassFilter,
		UClass* Base = AFGBuildable::StaticClass())
	{
		TArray<FTarget> Targets;
		AFGLightweightBuildableSubsystem* LW = AFGLightweightBuildableSubsystem::Get(World);
		const auto Matches = [&](UClass* Class, const FVector& At)
		{
			return Class && Class->IsChildOf(Base) && Box.IsInsideOrOn(At)
				&& (ClassFilter.IsEmpty() || Class->GetName().Contains(ClassFilter));
		};
		for (TActorIterator<AFGBuildable> It(World); It; ++It)
		{
			AFGBuildable* Buildable = *It;
			if (!IsValid(Buildable) || !Matches(Buildable->GetClass(), Buildable->GetActorLocation())) continue;
			FTarget& Target = Targets.AddDefaulted_GetRef();
			Target.Actor = Buildable;
			Target.Class = Buildable->GetClass();
			Target.At = Buildable->GetActorLocation();
		}
		if (LW)
		{
			for (const auto& Group : LW->GetAllLightweightBuildableInstances())
			{
				for (int32 Index = 0; Index < Group.Value.Num(); ++Index)
				{
					const FRuntimeBuildableInstanceData& Data = Group.Value[Index];
					const FVector At = Data.Transform.GetTranslation();
					if (!Data.BuiltWithRecipe || !Matches(Group.Key.Get(), At)) continue;
					if (AFGBuildable* Temporary = LW->FindTemporaryByBuildableClassAndIndex(Group.Key, Index))
						Targets.RemoveAll([&](const FTarget& Entry) { return Entry.Actor == Temporary; });
					FTarget& Target = Targets.AddDefaulted_GetRef();
					Target.Instance.Initialize(LW, Group.Key, Index);
					Target.Class = Group.Key;
					Target.At = At;
				}
			}
		}
		Targets.Sort([](const FTarget& A, const FTarget& B)
		{
			if (A.At.Z != B.At.Z) return A.At.Z > B.At.Z;
			if (A.At.X != B.At.X) return A.At.X < B.At.X;
			if (A.At.Y != B.At.Y) return A.At.Y < B.At.Y;
			return A.Class->GetName() < B.Class->GetName();
		});
		return Targets;
	}

	TOptional<FTarget> FindTarget(UWorld* World, const FVector& At, double Radius, const FString& ClassFilter,
		UClass* Base = AFGBuildable::StaticClass())
	{
		TArray<FTarget> Candidates = FindTargets(World, FBox(At - FVector(Radius), At + FVector(Radius)), ClassFilter, Base);
		TOptional<FTarget> Match;
		double Best = FMath::Square(Radius);
		bool bAmbiguous = false;
		for (FTarget& Candidate : Candidates)
		{
			const double Distance = FVector::DistSquared(At, Candidate.At);
			if (Distance > Best) continue;
			bAmbiguous = Match.IsSet() && FMath::IsNearlyEqual(Distance, Best);
			Match = MoveTemp(Candidate);
			Best = Distance;
		}
		return bAmbiguous ? TOptional<FTarget>() : Match;
	}

	bool RefundFits(const FWallet& Wallet, const TArray<FInventoryStack>& Stacks)
	{
		if (Wallet.Inventory) return Wallet.Inventory->HasEnoughSpaceForStacks(Stacks);
		if (!Wallet.Depot) return false;
		TArray<FItemAmount> Amounts;
		for (const auto& Stack : Stacks) Amounts.Emplace(Stack.Item.GetItemClass(), Stack.NumItems);
		for (const auto& Line : MergeAmounts(Amounts))
			if (Wallet.Count(Line.ItemClass) + Line.Amount > Wallet.Depot->GetCentralStorageItemLimit(Line.ItemClass)) return false;
		return true;
	}

	void CreditRefund(UWorld* World, const FWallet& Wallet, const FVector& At, const TArray<FInventoryStack>& Stacks,
		TArray<FInventoryStack>& Refunded, TArray<FInventoryStack>& Overflow)
	{
		for (FInventoryStack Stack : Stacks)
		{
			const int32 Count = Wallet.Credit(Stack);
			if (Count > 0)
			{
				FInventoryStack Added = Stack;
				Added.NumItems = Count;
				Refunded.Add(Added);
			}
			Stack.NumItems -= Count;
			if (Stack.NumItems > 0) Overflow.Add(Stack);
		}
		if (!Overflow.IsEmpty())
		{
			AFGCrate* Crate = nullptr;
			AFGItemPickup_Spawnable::SpawnInventoryCrate(World, Overflow, At, {}, Crate);
		}
	}

	bool DismantleInstance(UWorld* World, FTarget& Target, const FWallet& Wallet,
		TArray<FInventoryStack>& Refunded, TArray<FInventoryStack>& Overflow, FString& Reason)
	{
		const FRuntimeBuildableInstanceData* InstanceData = Target.Instance.ResolveBuildableInstanceData();
		const AFGBuildable* Default = Target.Class->GetDefaultObject<AFGBuildable>();
		if (!InstanceData || !Default)
		{
			Reason = TEXT("lightweight target no longer exists");
			return false;
		}

		TArray<FInventoryStack> Stacks;
		const FFGDynamicStruct Empty;
		const FFGDynamicStruct* TypeData = Target.Instance.GetTypeSpecificData();
		Default->GetLightweightBuildableDismantleRefundReturns(World, InstanceData->BuiltWithRecipe,
			TypeData ? *TypeData : Empty, Stacks);
		// The native build recipe refund already includes the material variant. Recover
		// the separate applied customization costs without refunding its material twice.
		FFactoryCustomizationData Extras = InstanceData->CustomizationData;
		Extras.MaterialDesc = nullptr;
		Stacks.Append(FFactoryCustomizationData::GetCustomizationRefunds(World, Extras));
		if (!RefundFits(Wallet, Stacks))
		{
			Reason = TEXT("refund wallet cannot hold all items");
			return false;
		}
		if (!Target.Instance.Remove())
		{
			Reason = TEXT("lightweight target could not be dismantled");
			return false;
		}
		CreditRefund(World, Wallet, Target.At, Stacks, Refunded, Overflow);
		return true;
	}

	bool ReadColor(const TSharedPtr<FJsonObject>& Object, const TCHAR* Key, FLinearColor& Color)
	{
		if (!Object->HasField(Key)) return true;
		FString Hex;
		if (!Object->TryGetStringField(Key, Hex) || Hex.Len() != 7 || Hex[0] != TEXT('#')) return false;
		for (int32 Index = 1; Index < Hex.Len(); ++Index)
			if (!FChar::IsHexDigit(Hex[Index])) return false;
		Color = FLinearColor::FromSRGBColor(FColor::FromHex(Hex));
		return true;
	}

	FString ColorHex(const FLinearColor& Color)
	{
		return TEXT("#") + Color.ToFColorSRGB().ToHex().Left(6);
	}

	bool ReadFlag(const TSharedPtr<FJsonObject>& Args, const TCHAR* Key, bool& Value)
	{
		return !Args->HasField(Key) || Args->TryGetBoolField(Key, Value);
	}
}

FMcpToolResult ToolDismantleBox(const TSharedPtr<FJsonObject>& Args)
{
	using namespace McpArchitecture;
	const TSharedPtr<FJsonObject>* Selection = nullptr;
	FBox Box(ForceInit);
	FString Filter;
	bool bApply = false;
	FWallet Wallet;
	if (!Args->TryGetObjectField(TEXT("box"), Selection) || !ReadBox(*Selection, Box)
		|| !Args->TryGetStringField(TEXT("class_filter"), Filter) || Filter.TrimStartAndEnd().IsEmpty()
		|| !ReadFlag(Args, TEXT("apply"), bApply) || !Wallet.Read(Args, TEXT("refund_to")))
		return ArchError(TEXT("ordered box.min and box.max, a class_filter and a valid refund wallet are required"));
	FMcpToolResult Result = ArchError(TEXT("no active game world"));
	RunOnGameThread([&]()
	{
		UWorld* World = GetGameWorld();
		if (!World) return;
		TArray<FTarget> Targets = FindTargets(World, Box, Filter);
		if (Targets.Num() > MaxTargets)
		{
			Result = ArchError(TEXT("more than 512 matching buildables; use a smaller box or narrower class filter"));
			return;
		}
		if (bApply && !Wallet.Resolve(World))
		{
			Result = ArchError(TEXT("refund wallet unavailable"));
			return;
		}
		TArray<TSharedPtr<FJsonValue>> Pieces;
		int32 Removed = 0;
		for (FTarget& Target : Targets)
		{
			TSharedRef<FJsonObject> Piece = Target.ToJson();
			if (bApply)
			{
				TArray<FInventoryStack> Refunded, Overflow;
				FString Reason;
				const bool bGone = Target.Actor
					? DismantleActorWithRefund(World, Target.Actor, Wallet, Refunded, Overflow, Reason)
					: DismantleInstance(World, Target, Wallet, Refunded, Overflow, Reason);
				Removed += bGone ? 1 : 0;
				Piece->SetBoolField(TEXT("gone"), bGone);
				if (!Reason.IsEmpty()) Piece->SetStringField(TEXT("error"), Reason);
				Piece->SetArrayField(TEXT("refunded"), StacksToJson(Refunded));
				if (!Overflow.IsEmpty()) Piece->SetArrayField(TEXT("overflow"), StacksToJson(Overflow));
			}
			Pieces.Add(MakeShared<FJsonValueObject>(Piece));
		}
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetBoolField(TEXT("apply"), bApply);
		Reply->SetNumberField(TEXT("matched"), Targets.Num());
		Reply->SetNumberField(TEXT("dismantled"), Removed);
		Reply->SetArrayField(TEXT("results"), Pieces);
		Result = {false, FinishJson(Reply)};
	});
	return Result;
}

namespace McpArchitecture
{
	struct FCustomization
	{
		TSubclassOf<UFGCustomizationRecipe> Recipe;
		TSubclassOf<UFGFactoryCustomizationDescriptor> Descriptor;

		FString Category() const
		{
			if (Descriptor->IsChildOf<UFGFactoryCustomizationDescriptor_Pattern>()) return TEXT("pattern");
			if (Descriptor->IsChildOf<UFGFactoryCustomizationDescriptor_Material>()) return TEXT("material");
			if (Descriptor->IsChildOf<UFGFactoryCustomizationDescriptor_PaintFinish>()) return TEXT("finish");
			if (Descriptor->IsChildOf<UFGFactoryCustomizationDescriptor_Swatch>()) return TEXT("swatch");
			return TEXT("other");
		}

		FString Name() const { return UFGItemDescriptor::GetItemName(Descriptor).ToString(); }

		bool Supports(UClass* BuildClass) const
		{
			const auto& Valid = Descriptor->GetDefaultObject<UFGFactoryCustomizationDescriptor>()->mValidBuildables;
			for (const auto& Allowed : Valid)
				if (Allowed && BuildClass->IsChildOf(Allowed)) return true;
			return Valid.IsEmpty();
		}
	};

	TArray<FCustomization> AllCustomizations()
	{
		TArray<FCustomization> Catalog;
		for (TObjectIterator<UClass> It; It; ++It)
		{
			UClass* Class = *It;
			if (!Class->IsChildOf<UFGCustomizationRecipe>() || Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated)) continue;
			const auto Descriptor = UFGCustomizationRecipe::GetCustomizationDescriptor(Class);
			if (Descriptor) Catalog.Add({Class, Descriptor});
		}
		return Catalog;
	}

	const FCustomization* FindCustomization(const TArray<FCustomization>& Catalog, const FString& Query, const FString& Category)
	{
		const FCustomization* Match = nullptr;
		for (const FCustomization& Entry : Catalog)
		{
			if (Entry.Category() != Category) continue;
			if (Entry.Recipe->GetName().Equals(Query, ESearchCase::IgnoreCase)
				|| Entry.Descriptor->GetName().Equals(Query, ESearchCase::IgnoreCase)) return &Entry;
			if (!Entry.Name().Equals(Query, ESearchCase::IgnoreCase)) continue;
			if (Match) return nullptr;
			Match = &Entry;
		}
		return Match;
	}

	struct FPaintRequest
	{
		FString Swatch, Pattern, Finish, Material;
		bool bHasColors = false;
		FLinearColor Primary, Secondary;
		TOptional<uint8> Rotation;

		bool Read(const TSharedPtr<FJsonObject>& Args)
		{
			for (const auto& Field : {TPair<const TCHAR*, FString*>(TEXT("swatch"), &Swatch),
				TPair<const TCHAR*, FString*>(TEXT("pattern"), &Pattern),
				TPair<const TCHAR*, FString*>(TEXT("finish"), &Finish),
				TPair<const TCHAR*, FString*>(TEXT("material"), &Material)})
			{
				if (Args->HasField(Field.Key) && (!Args->TryGetStringField(Field.Key, *Field.Value) || Field.Value->IsEmpty())) return false;
			}
			bHasColors = Args->HasField(TEXT("primary")) || Args->HasField(TEXT("secondary"));
			if (bHasColors && (!Args->HasField(TEXT("primary")) || !Args->HasField(TEXT("secondary"))
				|| !ReadColor(Args, TEXT("primary"), Primary) || !ReadColor(Args, TEXT("secondary"), Secondary))) return false;
			if (Args->HasField(TEXT("pattern_rotation")))
			{
				double Value = 0;
				if (!Args->TryGetNumberField(TEXT("pattern_rotation"), Value)
					|| (Value != 0 && Value != 90 && Value != 180 && Value != 270)) return false;
				Rotation = static_cast<uint8>(Value / 90);
			}
			return bHasColors || !Swatch.IsEmpty() || !Pattern.IsEmpty() || !Finish.IsEmpty() || !Material.IsEmpty() || Rotation.IsSet();
		}
	};

	struct FPaintPlan
	{
		FTarget Target;
		FFactoryCustomizationData Before, After;
		TArray<FItemAmount> Cost;
		TArray<FInventoryStack> Refund;
		TSubclassOf<UFGCustomizationRecipe> MaterialRecipe;
		TSubclassOf<AFGBuildable> MaterialClass;
		FString Error;
	};

	struct FPaintDescriptors
	{
		const FCustomization* Swatch = nullptr;
		const FCustomization* Pattern = nullptr;
		const FCustomization* Finish = nullptr;
		const FCustomization* Material = nullptr;
	};

	const FFactoryCustomizationData* GetPaint(const FTarget& Target)
	{
		if (!Target.Actor) return Target.Instance.GetCustomizationData();
		if (!IsValid(Target.Actor)) return nullptr;
		const auto* Field = FindFProperty<FStructProperty>(Target.Actor->GetClass(), TEXT("mCustomizationData"));
		return Field && Field->Struct == FFactoryCustomizationData::StaticStruct()
			? Field->ContainerPtrToValuePtr<FFactoryCustomizationData>(Target.Actor) : nullptr;
	}

	bool ApplyMaterial(UWorld* World, const FWallet& Wallet, FPaintPlan& Plan, TSharedRef<FJsonObject> Piece)
	{
		AFGCharacterPlayer* Player = LocalCharacter(World);
		auto* Gun = Player ? Cast<AFGBuildGun>(ReflectObjectField(Player, TEXT("mBuildGun"))) : nullptr;
		auto* Target = Plan.Target.Actor ? Plan.Target.Actor : Plan.Target.Instance.SpawnTemporaryBuildable();
		const auto* PlayerInventory = Player ? FindFProperty<FObjectPropertyBase>(Player->GetClass(), TEXT("mInventory")) : nullptr;
		if (!Gun || !IsValid(Target) || !PlayerInventory)
		{
			Plan.Error = TEXT("native material customization context is unavailable");
			return false;
		}

		// A private paint state uses the native single-target server path without changing the
		// equipped tool or active customization of the local pioneer.
		auto* PaintState = NewObject<UFGBuildGunStatePaint>(Gun, NAME_None, RF_Transient);
		const auto SetObject = [&](const TCHAR* Key, UObject* Value)
		{
			const auto* Property = FindFProperty<FObjectPropertyBase>(PaintState->GetClass(), Key);
			if (!Property) return false;
			Property->SetObjectPropertyValue_InContainer(PaintState, Value);
			return true;
		};
		if (!SetObject(TEXT("mActiveRecipe"), Plan.MaterialRecipe.Get())
			|| !SetObject(TEXT("mActiveMaterialDesc"), Plan.After.MaterialDesc.Get())
			|| !SetObject(TEXT("mCurrentCustomizationTarget"), Target)
			|| !SetObject(TEXT("mCurrentlyAimedAtActor"), Target))
		{
			Plan.Error = TEXT("native material paint state has changed");
			return false;
		}

		// The native action takes its payment and returns any old material through its
		// pawn's inventory. Stage exactly the selected wallet's cost in an isolated component.
		auto* Buffer = NewObject<UFGInventoryComponent>(Player);
		constexpr int32 SlotCount = 32;
		Buffer->Resize(SlotCount);
		for (const auto& Line : Plan.Cost)
		{
			if (Buffer->AddStack(FInventoryStack(Line.Amount, Line.ItemClass), true) == Line.Amount) continue;
			Plan.Error = TEXT("could not stage customization materials");
			return false;
		}
		if (!Wallet.Debit(Plan.Cost))
		{
			Plan.Error = TEXT("could not debit customization cost");
			return false;
		}
		UObject* PreviousInventory = PlayerInventory->GetObjectPropertyValue_InContainer(Player);
		PlayerInventory->SetObjectPropertyValue_InContainer(Player, Buffer);
		FFactoryCustomizationData Delta;
		Delta.MaterialDesc = Plan.After.MaterialDesc;
		PaintState->Server_ExecutePaint(static_cast<uint8>(EPaintMode::EPM_Single), Delta, Target);
		PlayerInventory->SetObjectPropertyValue_InContainer(Player, PreviousInventory);

		TArray<FInventoryStack> Returned, Refunded, Overflow;
		for (int32 Index = 0; Index < SlotCount; ++Index)
		{
			FInventoryStack Stack;
			if (Buffer->GetStackFromIndex(Index, Stack) && Stack.NumItems > 0) Returned.Add(Stack);
		}
		CreditRefund(World, Wallet, Plan.Target.At, Returned, Refunded, Overflow);
		Piece->SetArrayField(TEXT("returnedFromNativePayment"), StacksToJson(Refunded));
		if (!Overflow.IsEmpty()) Piece->SetArrayField(TEXT("overflow"), StacksToJson(Overflow));

		const auto Applied = FindTarget(World, Plan.Target.At, 2.0, Plan.MaterialClass->GetName());
		const auto* Data = Applied.IsSet() ? GetPaint(Applied.GetValue()) : nullptr;
		const bool bOldStillPresent = Plan.Target.Actor ? IsValid(Plan.Target.Actor) : Plan.Target.Instance.IsValid();
		const bool bReplaced = Plan.MaterialClass != Plan.Target.Class ? !bOldStillPresent
			: Data && Data->MaterialDesc == Delta.MaterialDesc;
		if (!Applied.IsSet() || !bReplaced)
		{
			Plan.Error = TEXT("native material application did not produce the requested variant");
			return false;
		}
		Piece->SetStringField(TEXT("resultClass"), Plan.MaterialClass->GetName());
		return true;
	}

	FPaintPlan PlanPaint(UWorld* World, const FTarget& Target, const FPaintRequest& Paint, const FPaintDescriptors& Descriptors)
	{
		FPaintPlan Plan;
		Plan.Target = Target;
		const FFactoryCustomizationData* Original = GetPaint(Target);
		if (!Original)
		{
			Plan.Error = TEXT("target disappeared");
			return Plan;
		}
		Plan.Before = *Original;
		Plan.After = Plan.Before;

		AFGBuildable* Rules = Target.Actor ? Target.Actor : Target.Class->GetDefaultObject<AFGBuildable>();
		if ((Descriptors.Swatch || Paint.bHasColors || Descriptors.Finish) && !ReflectBoolField(Rules, TEXT("mAllowColoring"), false))
		{
			Plan.Error = TEXT("this buildable cannot be colored");
			return Plan;
		}
		if ((!Paint.Pattern.IsEmpty() || Paint.Rotation.IsSet()) && !ReflectBoolField(Rules, TEXT("mAllowPatterning"), false))
		{
			Plan.Error = TEXT("this buildable cannot be patterned");
			return Plan;
		}
		for (const FCustomization* Entry : {Descriptors.Swatch, Descriptors.Finish, Descriptors.Pattern, Descriptors.Material})
		{
			if (Entry && !Entry->Supports(Target.Class))
			{
				Plan.Error = Entry->Name() + TEXT(" is incompatible with this buildable class");
				return Plan;
			}
		}

		const auto AddCost = [&](const FCustomization* Entry)
		{
			if (Entry) Plan.Cost.Append(UFGRecipe::GetIngredients(World, Entry->Recipe));
		};
		if (Descriptors.Swatch)
		{
			const auto Swatch = TSubclassOf<UFGFactoryCustomizationDescriptor_Swatch>(Descriptors.Swatch->Descriptor.Get());
			if (Plan.After.SwatchDesc != Swatch) AddCost(Descriptors.Swatch);
			Plan.After.SwatchDesc = Swatch;
		}
		if (Paint.bHasColors)
		{
			Plan.After.OverrideColorData.PrimaryColor = Paint.Primary;
			Plan.After.OverrideColorData.SecondaryColor = Paint.Secondary;
		}
		if (Descriptors.Finish)
		{
			const auto Finish = TSubclassOf<UFGFactoryCustomizationDescriptor_PaintFinish>(Descriptors.Finish->Descriptor.Get());
			if (Plan.After.OverrideColorData.PaintFinish != Finish) AddCost(Descriptors.Finish);
			Plan.After.OverrideColorData.PaintFinish = Finish;
		}
		if (!Paint.Pattern.IsEmpty())
		{
			TSubclassOf<UFGFactoryCustomizationDescriptor_Pattern> Pattern = Descriptors.Pattern
				? Descriptors.Pattern->Descriptor.Get() : nullptr;
			if (Plan.After.PatternDesc != Pattern) AddCost(Descriptors.Pattern);
			Plan.After.PatternDesc = Pattern;
			if (!Pattern) Plan.After.PatternRotation = 0;
		}
		if (Paint.Rotation.IsSet())
		{
			if (!Plan.After.PatternDesc)
			{
				Plan.Error = TEXT("pattern_rotation requires an applied pattern");
				return Plan;
			}
			Plan.After.PatternRotation = Paint.Rotation.GetValue();
		}
		if (Descriptors.Material)
		{
			auto* Material = Descriptors.Material->Descriptor->GetDefaultObject<UFGFactoryCustomizationDescriptor_Material>();
			const auto* Recipe = Material->GetBuildableMap().Find(Target.Class);
			if (!Recipe || !*Recipe)
			{
				Plan.Error = TEXT("material has no native variant for the selected buildable");
				return Plan;
			}
			Plan.MaterialClass = AFGBuildable::GetBuildableClassFromRecipe(*Recipe);
			if (!Plan.MaterialClass)
			{
				Plan.Error = TEXT("material variant has no native buildable class");
				return Plan;
			}
			if (Plan.MaterialClass != Target.Class || Plan.After.MaterialDesc.Get() != Descriptors.Material->Descriptor.Get())
			{
				AddCost(Descriptors.Material);
				Plan.MaterialRecipe = Descriptors.Material->Recipe;
				Plan.After.MaterialDesc = Descriptors.Material->Descriptor.Get();
			}
		}
		Plan.Cost = MergeAmounts(Plan.Cost);
		if (!Plan.MaterialRecipe && Plan.Before != Plan.After)
			Plan.Refund = FFactoryCustomizationData::GetCustomizationRefunds(World, Plan.Before, &Plan.After);
		return Plan;
	}
}

FMcpToolResult ToolListCustomizations(const TSharedPtr<FJsonObject>& Args)
{
	using namespace McpArchitecture;
	FString Filter, Category;
	Args->TryGetStringField(TEXT("filter"), Filter);
	Args->TryGetStringField(TEXT("category"), Category);
	FMcpToolResult Result = ArchError(TEXT("no active recipe manager"));
	RunOnGameThread([&]()
	{
		UWorld* World = GetGameWorld();
		auto* Manager = World ? AFGRecipeManager::Get(World) : nullptr;
		if (!Manager) return;
		TArray<FCustomization> Catalog = AllCustomizations();
		Catalog.Sort([](const auto& A, const auto& B) { return A.Recipe->GetName() < B.Recipe->GetName(); });
		TArray<TSharedPtr<FJsonValue>> Entries;
		for (const FCustomization& Entry : Catalog)
		{
			if (!Category.IsEmpty() && Entry.Category() != Category) continue;
			const FString Name = Entry.Name();
			if (!Filter.IsEmpty() && !Name.Contains(Filter) && !Entry.Descriptor->GetName().Contains(Filter)
				&& !Entry.Recipe->GetName().Contains(Filter)) continue;
			TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("name"), Name);
			Row->SetStringField(TEXT("descriptor"), Entry.Descriptor->GetName());
			Row->SetStringField(TEXT("recipe"), Entry.Recipe->GetName());
			Row->SetStringField(TEXT("category"), Entry.Category());
			Row->SetBoolField(TEXT("unlocked"), Manager->IsCustomizationRecipeAvailable(Entry.Recipe));
			Row->SetNumberField(TEXT("id"), Entry.Descriptor->GetDefaultObject<UFGFactoryCustomizationDescriptor>()->ID);
			Row->SetArrayField(TEXT("cost"), AmountsToJson(UFGRecipe::GetIngredients(World, Entry.Recipe)));
			Entries.Add(MakeShared<FJsonValueObject>(Row));
		}
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetArrayField(TEXT("items"), Entries);
		Result = {false, FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolCustomizeBuildables(const TSharedPtr<FJsonObject>& Args)
{
	using namespace McpArchitecture;
	FPaintRequest Paint;
	FWallet Wallet;
	FBox Box(ForceInit);
	FString Filter;
	double Radius = 0.0;
	bool bApply = true;
	const TSharedPtr<FJsonObject>* BoxArgs = nullptr;
	const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
	TArray<FVector> Points;
	if (!Paint.Read(Args) || !Wallet.Read(Args) || !ReadFlag(Args, TEXT("apply"), bApply)
		|| !ReadRadius(Args, Radius) || (Args->HasField(TEXT("class_filter")) && !Args->TryGetStringField(TEXT("class_filter"), Filter)))
		return ArchError(TEXT("supply valid paint options and paid wallet; colors use #RRGGBB and rotation is a multiple of 90 degrees"));
	if (!Paint.Material.IsEmpty() && (!Paint.Swatch.IsEmpty() || !Paint.Pattern.IsEmpty() || !Paint.Finish.IsEmpty()
		|| Paint.bHasColors || Paint.Rotation.IsSet()))
		return ArchError(TEXT("apply material changes in a separate call from paint or patterns"));
	const bool bBox = Args->TryGetObjectField(TEXT("box"), BoxArgs);
	if (Args->HasField(TEXT("box")) && (!bBox || !ReadBox(*BoxArgs, Box) || Args->HasField(TEXT("targets"))
		|| Args->HasField(TEXT("x")) || Args->HasField(TEXT("y")) || Args->HasField(TEXT("z"))))
		return ArchError(TEXT("use one of ordered box.min/max, targets[], or x/y/z"));
	if (!bBox)
	{
		if (Args->HasField(TEXT("targets")))
		{
			if (!Args->TryGetArrayField(TEXT("targets"), Array) || Array->IsEmpty() || Array->Num() > MaxTargets
				|| Args->HasField(TEXT("x")) || Args->HasField(TEXT("y")) || Args->HasField(TEXT("z")))
				return ArchError(TEXT("supply up to 512 targets or one x/y/z"));
			for (const auto& Value : *Array)
			{
				const TSharedPtr<FJsonObject>* Point = nullptr;
				FVector At;
				if (!Value->TryGetObject(Point) || !ReadPoint(*Point, At)) return ArchError(TEXT("each target needs x/y/z"));
				Points.Add(At);
			}
		}
		else
		{
			FVector At;
			if (!ReadPoint(Args, At)) return ArchError(TEXT("supply x/y/z, targets[] or box"));
			Points.Add(At);
		}
	}

	FMcpToolResult Result = ArchError(TEXT("customizer unavailable"));
	RunOnGameThread([&]()
	{
		UWorld* World = GetGameWorld();
		auto* Manager = World ? AFGRecipeManager::Get(World) : nullptr;
		auto* State = World ? World->GetGameState<AFGGameState>() : nullptr;
		if (!Manager || !State || !State->IsCustomizerRecipeUnlocked()) return;
		const auto Catalog = AllCustomizations();
		FPaintDescriptors Descriptors;
		auto Load = [&](const FString& Query, const FString& Type, const FCustomization*& Entry)
		{
			if (Query.IsEmpty() || (Type == TEXT("pattern") && Query == TEXT("none"))) return true;
			Entry = FindCustomization(Catalog, Query, Type);
			if (Entry && Manager->IsCustomizationRecipeAvailable(Entry->Recipe)) return true;
			Result = ArchError(FString::Printf(TEXT("unknown, ambiguous or locked %s: %s"), *Type, *Query));
			return false;
		};
		if (Paint.bHasColors && Paint.Swatch.IsEmpty())
		{
			for (const FCustomization& Entry : Catalog)
			{
				if (Entry.Category() == TEXT("swatch")
					&& Entry.Descriptor->GetDefaultObject<UFGFactoryCustomizationDescriptor>()->ID == INDEX_CUSTOM_COLOR_SLOT
					&& Manager->IsCustomizationRecipeAvailable(Entry.Recipe))
				{
					Descriptors.Swatch = &Entry;
					break;
				}
			}
			if (!Descriptors.Swatch)
			{
				Result = ArchError(TEXT("native custom color swatch was not found; use the exact swatch descriptor"));
				return;
			}
		}
		if (!Load(Paint.Swatch, TEXT("swatch"), Descriptors.Swatch) || !Load(Paint.Pattern, TEXT("pattern"), Descriptors.Pattern)
			|| !Load(Paint.Finish, TEXT("finish"), Descriptors.Finish) || !Load(Paint.Material, TEXT("material"), Descriptors.Material)) return;
		if (Paint.bHasColors && Descriptors.Swatch->Descriptor->GetDefaultObject<UFGFactoryCustomizationDescriptor>()->ID != INDEX_CUSTOM_COLOR_SLOT)
		{
			Result = ArchError(TEXT("per-piece colors require the native custom color swatch; use set_factory_swatch for slot definitions"));
			return;
		}
		TArray<FTarget> Targets;
		if (bBox) Targets = FindTargets(World, Box, Filter);
		else
		{
			for (const FVector& At : Points)
			{
				auto Target = FindTarget(World, At, Radius, Filter);
				if (!Target.IsSet())
				{
					Result = ArchError(FString::Printf(TEXT("no unique buildable near %s"), *(At / 100.0).ToCompactString()));
					return;
				}
				if (!Targets.ContainsByPredicate([&](const FTarget& Existing)
					{ return Existing.Actor == Target->Actor && Existing.Class == Target->Class && Existing.At == Target->At; }))
					Targets.Add(Target.GetValue());
			}
		}
		if (Targets.IsEmpty() || Targets.Num() > MaxTargets)
		{
			Result = ArchError(TEXT("select 1 to 512 matching buildables"));
			return;
		}
		if (!Wallet.Resolve(World))
		{
			Result = ArchError(TEXT("selected wallet unavailable"));
			return;
		}
		TArray<FPaintPlan> Plans;
		TArray<FItemAmount> TotalCost;
		for (const FTarget& Target : Targets)
		{
			FPaintPlan Plan = PlanPaint(World, Target, Paint, Descriptors);
			if (Plan.Error.IsEmpty()) TotalCost.Append(Plan.Cost);
			Plans.Add(MoveTemp(Plan));
		}
		TotalCost = MergeAmounts(TotalCost);
		const bool bAffordable = Wallet.CanPay(TotalCost);
		TArray<TSharedPtr<FJsonValue>> Pieces;
		int32 Changed = 0;
		for (FPaintPlan& Plan : Plans)
		{
			auto Piece = Plan.Target.ToJson();
			bool bChanged = false;
			if (bApply && bAffordable && Plan.Error.IsEmpty() && Plan.MaterialRecipe)
				bChanged = ApplyMaterial(World, Wallet, Plan, Piece);
			else if (bApply && bAffordable && Plan.Error.IsEmpty() && Plan.Before != Plan.After)
			{
				if (!Wallet.Debit(Plan.Cost)) Plan.Error = TEXT("could not debit customization cost");
				else
				{
					Plan.After.Initialize(State);
					if (Plan.Target.Actor)
					{
						Plan.Target.Actor->SetCustomizationData_Native(Plan.After, true);
						Plan.Target.Actor->ForceNetUpdate();
						bChanged = true;
					}
					else bChanged = Plan.Target.Instance.SetCustomizationData(Plan.After);
					if (!bChanged)
					{
						Wallet.Refund(Plan.Cost);
						Plan.Error = TEXT("target did not accept customization");
					}
					else
					{
						TArray<FInventoryStack> Refunded, Overflow;
						CreditRefund(World, Wallet, Plan.Target.At, Plan.Refund, Refunded, Overflow);
						Piece->SetArrayField(TEXT("refunded"), StacksToJson(Refunded));
						if (!Overflow.IsEmpty()) Piece->SetArrayField(TEXT("overflow"), StacksToJson(Overflow));
					}
				}
			}
			Changed += bChanged ? 1 : 0;
			if (!Plan.Error.IsEmpty()) Piece->SetStringField(TEXT("error"), Plan.Error);
			Piece->SetBoolField(TEXT("changed"), bChanged);
			Piece->SetArrayField(TEXT("cost"), AmountsToJson(Plan.Cost));
			const auto& Data = bChanged || !bApply ? Plan.After : Plan.Before;
			if (Data.MaterialDesc) Piece->SetStringField(TEXT("material"), Data.MaterialDesc->GetName());
			if (Data.SwatchDesc) Piece->SetStringField(TEXT("swatch"), Data.SwatchDesc->GetName());
			if (Data.PatternDesc) Piece->SetStringField(TEXT("pattern"), Data.PatternDesc->GetName());
			Piece->SetNumberField(TEXT("patternRotation"), 90 * Data.PatternRotation);
			Pieces.Add(MakeShared<FJsonValueObject>(Piece));
		}
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetBoolField(TEXT("apply"), bApply);
		Reply->SetBoolField(TEXT("affordable"), bAffordable);
		Reply->SetNumberField(TEXT("changed"), Changed);
		Reply->SetArrayField(TEXT("cost"), AmountsToJson(TotalCost));
		Reply->SetArrayField(TEXT("results"), Pieces);
		if (bApply && !bAffordable) Reply->SetStringField(TEXT("error"), TEXT("selected wallet cannot cover aggregate customization cost"));
		Result = {bApply && !bAffordable, FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolSetFactorySwatch(const TSharedPtr<FJsonObject>& Args)
{
	using namespace McpArchitecture;
	double Index = 0;
	if (!Args->TryGetNumberField(TEXT("slot"), Index) || !FMath::IsFinite(Index)
		|| Index < 0 || Index >= INDEX_CUSTOM_COLOR_SLOT || FMath::FloorToDouble(Index) != Index)
		return ArchError(TEXT("slot must be a native factory swatch ID"));
	FMcpToolResult Result = ArchError(TEXT("customizer unavailable"));
	RunOnGameThread([&]()
	{
		UWorld* World = GetGameWorld();
		auto* State = World ? World->GetGameState<AFGGameState>() : nullptr;
		auto* Manager = World ? AFGRecipeManager::Get(World) : nullptr;
		if (!State || !Manager || !State->IsCustomizerRecipeUnlocked()) return;
		const auto* Array = FindFProperty<FArrayProperty>(State->GetClass(), TEXT("mBuildingColorSlots_Data"));
		const int32 Slot = static_cast<int32>(Index);
		if (!Array || Slot >= FScriptArrayHelper(Array, Array->ContainerPtrToValuePtr<void>(State)).Num())
		{
			Result = ArchError(TEXT("factory slot is out of range"));
			return;
		}
		FFactoryCustomizationColorSlot Data = State->GetBuildingColorDataForSlot(Slot);
		if (!ReadColor(Args, TEXT("primary"), Data.PrimaryColor) || !ReadColor(Args, TEXT("secondary"), Data.SecondaryColor))
		{
			Result = ArchError(TEXT("colors must use #RRGGBB"));
			return;
		}
		if (Args->HasField(TEXT("finish")))
		{
			FString Finish;
			const auto Catalog = AllCustomizations();
			const FCustomization* Entry = Args->TryGetStringField(TEXT("finish"), Finish)
				? FindCustomization(Catalog, Finish, TEXT("finish")) : nullptr;
			if (!Entry || !Manager->IsCustomizationRecipeAvailable(Entry->Recipe))
			{
				Result = ArchError(TEXT("unknown or locked paint finish"));
				return;
			}
			Data.PaintFinish = Entry->Descriptor.Get();
		}
		if (Args->HasField(TEXT("primary")) || Args->HasField(TEXT("secondary")) || Args->HasField(TEXT("finish")))
			State->Server_SetBuildingColorDataForSlot(Slot, Data);
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetNumberField(TEXT("slot"), Slot);
		Reply->SetStringField(TEXT("primary"), ColorHex(Data.PrimaryColor));
		Reply->SetStringField(TEXT("secondary"), ColorHex(Data.SecondaryColor));
		if (Data.PaintFinish) Reply->SetStringField(TEXT("finish"), Data.PaintFinish->GetName());
		Result = {false, FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolConfigureSign(const TSharedPtr<FJsonObject>& Args)
{
	using namespace McpArchitecture;
	FVector At;
	double Radius = 0;
	bool bApply = true;
	FString IconSearch;
	if (!ReadPoint(Args, At) || !ReadRadius(Args, Radius) || !ReadFlag(Args, TEXT("apply"), bApply)
		|| (Args->HasField(TEXT("icon_search")) && !Args->TryGetStringField(TEXT("icon_search"), IconSearch)))
		return ArchError(TEXT("sign x/y/z and radius_m up to 2 required"));
	FMcpToolResult Result = ArchError(TEXT("no matching sign at the position"));
	RunOnGameThread([&]()
	{
		UWorld* World = GetGameWorld();
		if (!World) return;
		auto Target = FindTarget(World, At, Radius, FString(), AFGBuildableWidgetSign::StaticClass());
		auto* Sign = Target.IsSet() ? Cast<AFGBuildableWidgetSign>(Target->Actor) : nullptr;
		if (!Sign) return;
		FPrefabSignData Data;
		Sign->GetSignPrefabData(Data);
		const auto* Descriptor = Data.SignTypeDesc ? Data.SignTypeDesc->GetDefaultObject<UFGSignTypeDescriptor>() : nullptr;
		if (!Descriptor)
		{
			Result = ArchError(TEXT("sign has no native layout descriptor"));
			return;
		}
		const auto AllowedLayouts = Descriptor->GetPrefabArray();
		bool bChanged = false;
		if (Args->HasField(TEXT("layout")))
		{
			double Layout = 0.0;
			if (!Args->TryGetNumberField(TEXT("layout"), Layout) || !FMath::IsFinite(Layout)
				|| Layout < 0 || Layout >= AllowedLayouts.Num() || FMath::FloorToDouble(Layout) != Layout)
			{
				Result = ArchError(TEXT("layout must be an index from this sign's layouts"));
				return;
			}
			Data.PrefabLayout = AllowedLayouts[static_cast<int32>(Layout)];
			bChanged = true;
		}

		const auto TextDefaults = Descriptor->GetTextElementNameMap();
		const auto IconDefaults = Descriptor->GetIconElementNameMap();
		if (const TSharedPtr<FJsonValue> Text = Args->TryGetField(TEXT("text")))
		{
			if (Text->Type == EJson::String)
			{
				TArray<FString> Keys;
				Data.TextElementData.GetKeys(Keys);
				if (Keys.IsEmpty()) TextDefaults.GetKeys(Keys);
				Keys.Sort([](const FString& A, const FString& B) { return A < B; });
				const FString Value = Text->AsString();
				if (Keys.IsEmpty() || Value.Len() > 256)
				{
					Result = ArchError(TEXT("selected sign needs a text element and text up to 256 characters"));
					return;
				}
				const FString& Key = Keys.Contains(TEXT("Name")) ? FString(TEXT("Name")) : Keys[0];
				Data.TextElementData.Add(Key, Value);
			}
			else
			{
				const TSharedPtr<FJsonObject>* Values = nullptr;
				if (!Text->TryGetObject(Values))
				{
					Result = ArchError(TEXT("text must be a string or an object of native text element names"));
					return;
				}
				for (const auto& Row : (*Values)->Values)
				{
					FString Value;
					if ((!TextDefaults.Contains(Row.Key) && !Data.TextElementData.Contains(Row.Key))
						|| !Row.Value->TryGetString(Value) || Value.Len() > 256)
					{
						Result = ArchError(TEXT("unknown sign text element or invalid text"));
						return;
					}
					Data.TextElementData.Add(Row.Key, Value);
				}
			}
			bChanged = true;
		}
		if (Args->HasField(TEXT("icons")))
		{
			const TSharedPtr<FJsonObject>* Icons = nullptr;
			auto* Database = AFGIconDatabaseSubsystem::Get(World);
			if (!Database || !Args->TryGetObjectField(TEXT("icons"), Icons))
			{
				Result = ArchError(TEXT("icons must map native icon element names to local icon IDs"));
				return;
			}
			for (const auto& Row : (*Icons)->Values)
			{
				double IconID = 0;
				FIconData Icon;
				if ((!IconDefaults.Contains(Row.Key) && !Data.IconElementData.Contains(Row.Key))
					|| !Row.Value->TryGetNumber(IconID) || !FMath::IsFinite(IconID)
					|| IconID < -1 || IconID > MAX_int32 || FMath::FloorToDouble(IconID) != IconID
					|| (IconID >= 0 && !Database->GetIconDataForIconID(static_cast<int32>(IconID), Icon)))
				{
					Result = ArchError(TEXT("unknown sign icon element or local icon ID"));
					return;
				}
				Data.IconElementData.Add(Row.Key, static_cast<int32>(IconID));
			}
			bChanged = true;
		}
		if (!ReadColor(Args, TEXT("foreground"), Data.ForegroundColor) || !ReadColor(Args, TEXT("background"), Data.BackgroundColor)
			|| !ReadColor(Args, TEXT("auxiliary"), Data.AuxiliaryColor))
		{
			Result = ArchError(TEXT("sign colors must use #RRGGBB"));
			return;
		}
		bChanged |= Args->HasField(TEXT("foreground")) || Args->HasField(TEXT("background")) || Args->HasField(TEXT("auxiliary"));
		for (const auto& Field : {TPair<const TCHAR*, float*>(TEXT("emissive"), &Data.Emissive),
			TPair<const TCHAR*, float*>(TEXT("glossiness"), &Data.Glossiness)})
		{
			if (!Args->HasField(Field.Key)) continue;
			double Value = 0.0;
			if (!Args->TryGetNumberField(Field.Key, Value) || !FMath::IsFinite(Value) || Value < 0.0 || Value > 5.0)
			{
				Result = ArchError(TEXT("emissive and glossiness must be from 0 to 5"));
				return;
			}
			*Field.Value = Value;
			bChanged = true;
		}

		if (bApply && bChanged)
		{
			Sign->SetPrefabSignData(Data);
			Sign->GetSignPrefabData(Data);
		}
		auto Reply = Target->ToJson();
		Reply->SetBoolField(TEXT("applied"), bApply && bChanged);
		Reply->SetNumberField(TEXT("layout"), AllowedLayouts.IndexOfByKey(Data.PrefabLayout));
		TArray<TSharedPtr<FJsonValue>> Layouts;
		for (const auto& Layout : AllowedLayouts) Layouts.Add(MakeShared<FJsonValueString>(Layout.ToSoftObjectPath().GetAssetName()));
		Reply->SetArrayField(TEXT("layouts"), Layouts);
		TSharedRef<FJsonObject> Text = MakeShared<FJsonObject>();
		for (const auto& Row : TextDefaults) Text->SetStringField(Row.Key, Row.Value);
		for (const auto& Row : Data.TextElementData) Text->SetStringField(Row.Key, Row.Value);
		Reply->SetObjectField(TEXT("text"), Text);
		TSharedRef<FJsonObject> Icons = MakeShared<FJsonObject>();
		for (const auto& Row : IconDefaults) Icons->SetNumberField(Row.Key, -1);
		for (const auto& Row : Data.IconElementData) Icons->SetNumberField(Row.Key, Row.Value);
		Reply->SetObjectField(TEXT("icons"), Icons);
		if (!IconSearch.IsEmpty())
		{
			TArray<TSharedPtr<FJsonValue>> Matches;
			if (auto* Database = AFGIconDatabaseSubsystem::Get(World))
			{
				TArray<FIconData> Available;
				Database->GetIconData(Available);
				for (const auto& Icon : Available)
				{
					const FString Name = UFGIconLibrary::GetIconNameFromIconData(Icon).ToString();
					if (Icon.Hidden || !Name.Contains(IconSearch)) continue;
					auto Entry = MakeShared<FJsonObject>();
					Entry->SetStringField(TEXT("name"), Name);
					Entry->SetNumberField(TEXT("id"), Icon.ID);
					Matches.Add(MakeShared<FJsonValueObject>(Entry));
					if (Matches.Num() == 40) break;
				}
			}
			Reply->SetArrayField(TEXT("iconMatches"), Matches);
		}
		Reply->SetStringField(TEXT("foreground"), ColorHex(Data.ForegroundColor));
		Reply->SetStringField(TEXT("background"), ColorHex(Data.BackgroundColor));
		Reply->SetStringField(TEXT("auxiliary"), ColorHex(Data.AuxiliaryColor));
		Reply->SetNumberField(TEXT("emissive"), Data.Emissive);
		Reply->SetNumberField(TEXT("glossiness"), Data.Glossiness);
		Result = {false, FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolConfigureLight(const TSharedPtr<FJsonObject>& Args)
{
	using namespace McpArchitecture;
	FVector At;
	double Radius = 0, Intensity = 0, Slot = 0;
	bool bApply = true, bPanel = false;
	const bool bIntensity = Args->HasField(TEXT("intensity"));
	const bool bSlot = Args->HasField(TEXT("color_slot"));
	if (!ReadPoint(Args, At) || !ReadRadius(Args, Radius) || !ReadFlag(Args, TEXT("apply"), bApply)
		|| !ReadFlag(Args, TEXT("panel"), bPanel)
		|| (bIntensity && (!Args->TryGetNumberField(TEXT("intensity"), Intensity) || !FMath::IsFinite(Intensity) || Intensity < 0 || Intensity > 1))
		|| (bSlot && (!Args->TryGetNumberField(TEXT("color_slot"), Slot) || !FMath::IsFinite(Slot)
			|| Slot < 0 || Slot > 255 || Slot != FMath::FloorToDouble(Slot))))
		return ArchError(TEXT("light x/y/z required; intensity 0..1 and a native color slot"));
	FMcpToolResult Result = ArchError(TEXT("no matching light or control panel at the position"));
	RunOnGameThread([&]()
	{
		UWorld* World = GetGameWorld();
		if (!World) return;
		auto Target = FindTarget(World, At, Radius, FString(),
			bPanel ? AFGBuildableLightsControlPanel::StaticClass() : AFGBuildableLightSource::StaticClass());
		if (!Target.IsSet()) return;
		auto* Panel = Cast<AFGBuildableLightsControlPanel>(Target->Actor);
		auto* Light = Cast<AFGBuildableLightSource>(Target->Actor);
		if (!Panel && !Light) return;

		FLightSourceControlData Data = Panel ? Panel->GetLightControlData() : Light->GetLightControlData();
		bool bEnabled = Panel ? Panel->IsLightEnabled() : Light->IsLightEnabled();
		if (!ReadFlag(Args, TEXT("enabled"), bEnabled) || !ReadFlag(Args, TEXT("night_only"), Data.IsTimeOfDayAware))
		{
			Result = ArchError(TEXT("enabled and night_only must be booleans"));
			return;
		}
		if (bSlot)
		{
			auto* State = World->GetGameState<AFGGameState>();
			const auto* Array = State ? FindFProperty<FArrayProperty>(State->GetClass(), TEXT("mBuildableLightColorSlots")) : nullptr;
			if (!Array || Slot >= FScriptArrayHelper(Array, Array->ContainerPtrToValuePtr<void>(State)).Num())
			{
				Result = ArchError(TEXT("native light color slot does not exist"));
				return;
			}
			Data.ColorSlotIndex = static_cast<int32>(Slot);
		}
		if (bIntensity) Data.Intensity = Intensity;
		if (bApply)
		{
			if (bIntensity || bSlot || Args->HasField(TEXT("night_only")))
			{
				if (Panel) Panel->SetLightControlData(Data);
				else Light->SetLightControlData(Data);
			}
			if (Args->HasField(TEXT("enabled")))
			{
				if (Panel) Panel->SetLightEnabled(bEnabled);
				else Light->SetLightEnabled(bEnabled);
			}
		}

		TSharedRef<FJsonObject> Reply = Target->ToJson();
		Reply->SetBoolField(TEXT("panel"), bPanel);
		Reply->SetBoolField(TEXT("enabled"), bEnabled);
		Reply->SetBoolField(TEXT("nightOnly"), Data.IsTimeOfDayAware);
		Reply->SetNumberField(TEXT("colorSlot"), Data.ColorSlotIndex);
		Reply->SetNumberField(TEXT("intensity"), Data.Intensity);
		if (Light)
		{
			Reply->SetBoolField(TEXT("hasPower"), Light->HasPower());
			Reply->SetBoolField(TEXT("shouldLightBeOn"), Light->ShouldLightBeOn());
		}
		TArray<TSharedPtr<FJsonValue>> Ports;
		TArray<UFGPowerConnectionComponent*> Connections;
		Target->Actor->GetComponents(Connections);
		for (const auto* Connection : Connections)
		{
			auto Port = PointJson(Connection->GetComponentLocation() / 100.0);
			Port->SetStringField(TEXT("name"), Connection->GetName());
			Ports.Add(MakeShared<FJsonValueObject>(Port));
		}
		Reply->SetArrayField(TEXT("powerPorts"), Ports);
		Result = {false, FinishJson(Reply)};
	});
	return Result;
}
