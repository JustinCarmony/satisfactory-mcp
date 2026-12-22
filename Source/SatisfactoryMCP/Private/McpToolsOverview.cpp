#include "McpToolsInternal.h"
#include "McpPowerMath.h"
#include "McpWorker.h"

#include "Buildables/FGBuildableFactory.h"
#include "Buildables/FGBuildableGeneratorFuel.h"
#include "Buildables/FGBuildablePowerStorage.h"
#include "Buildables/FGBuildableStorage.h"
#include "EngineUtils.h"
#include "FGInventoryComponent.h"
#include "FGCharacterPlayer.h"
#include "FGPowerCircuit.h"
#include "FGPowerConnectionComponent.h"
#include "FGRecipe.h"
#include "Resources/FGItemDescriptor.h"

namespace McpOverview
{
	struct FRate
	{
		double Nominal = 0.0;
		double Measured = 0.0;
	};

	struct FProductionGroup
	{
		TArray<TSharedPtr<FJsonValue>> Machines;
		TMap<FString, FRate> Products;
	};

	UFGPowerCircuit* Circuit(AActor* Actor)
	{
		TArray<UFGPowerConnectionComponent*> Ports;
		Actor->GetComponents(Ports);
		for (auto* Port : Ports)
		{
			UObject* Value = nullptr;
			if (UFunction* Function = Port->FindFunction(TEXT("GetPowerCircuit"))) Port->ProcessEvent(Function, &Value);
			if (auto* Circuit = Cast<UFGPowerCircuit>(Value)) return Circuit;
		}
		return nullptr;
	}

	struct FDirectStorageAcc
	{
		int32 Units = 0;
		double StoredMWh = 0.0;
		double CapacityMWh = 0.0;
		double NetChargeMW = 0.0;
	};

	TSharedRef<FJsonObject> CircuitRow(UFGPowerCircuit* Circuit, const FDirectStorageAcc* Direct)
	{
		auto Row = MakeShared<FJsonObject>();
		Row->SetNumberField(TEXT("id"), McpInternal::ReflectIntField(Circuit, TEXT("mCircuitID"), -1));
		Row->SetNumberField(TEXT("capacityMW"), McpInternal::ReflectFloatField(Circuit, TEXT("mPowerProductionCapacity")));
		Row->SetNumberField(TEXT("drawMW"), McpInternal::ReflectFloatField(Circuit, TEXT("mPowerConsumed")));
		Row->SetNumberField(TEXT("producedMW"), McpInternal::ReflectFloatField(Circuit, TEXT("mPowerProduced")));
		Row->SetBoolField(TEXT("hasPower"), McpInternal::ReflectBoolField(Circuit, TEXT("mHasPower")));
		Row->SetBoolField(TEXT("fuseTripped"), McpInternal::ReflectBoolField(Circuit, TEXT("mIsFuseTriggered")));
		const bool bHasBatteries = McpInternal::ReflectBoolField(Circuit, TEXT("mHasBatteries"));
		const double CircuitStored = McpInternal::ReflectFloatField(Circuit, TEXT("mBatterySumPowerStore"));
		const double CircuitCapacity = McpInternal::ReflectFloatField(Circuit, TEXT("mBatterySumPowerStoreCapacity"));
		const double CircuitNetCharge = McpInternal::ReflectFloatField(Circuit, TEXT("mBatterySumPowerInput"));
		const McpPowerMath::FPowerStorageSummary Storage = McpPowerMath::ComputePowerStorage(
			bHasBatteries, CircuitStored, CircuitCapacity, CircuitNetCharge,
			Direct ? Direct->Units : 0,
			Direct ? Direct->StoredMWh : 0.0,
			Direct ? Direct->CapacityMWh : 0.0,
			Direct ? Direct->NetChargeMW : 0.0);
		if (Storage.bHasStorage)
		{
			auto Ps = MakeShared<FJsonObject>();
			Ps->SetNumberField(TEXT("units"), Storage.Units);
			Ps->SetNumberField(TEXT("storedMWh"), Storage.StoredMWh);
			Ps->SetNumberField(TEXT("capacityMWh"), Storage.CapacityMWh);
			Ps->SetNumberField(TEXT("netChargeMW"), Storage.NetChargeMW);
			Ps->SetNumberField(TEXT("percentFull"), Storage.PercentFull);
			Row->SetObjectField(TEXT("powerStorage"), Ps);
		}
		return Row;
	}

	void CountStorage(AFGBuildableStorage* Storage, TMap<FString, int64>& Totals)
	{
		auto* Inventory = Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Storage, TEXT("mStorageInventory")));
		if (!Inventory) return;
		TArray<FInventoryStack> Stacks;
		Inventory->GetInventoryStacks(Stacks, false);
		for (const FInventoryStack& Stack : Stacks) Totals.FindOrAdd(McpInternal::ItemName(Stack.Item.GetItemClass())) += Stack.NumItems;
	}

	TSharedRef<FJsonObject> GeneratorRow(AFGBuildableGeneratorFuel* Generator, UFGPowerCircuit* Circuit)
	{
		auto Row = McpInternal::WorkerPosition(Generator->GetActorLocation());
		Row->SetStringField(TEXT("class"), Generator->GetClass()->GetName());
		if (Circuit) Row->SetNumberField(TEXT("circuit"), McpInternal::ReflectIntField(Circuit, TEXT("mCircuitID"), -1));
		TArray<FInventoryStack> Fuel;
		if (auto* Inventory = Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Generator, TEXT("mFuelInventory"))))
			Inventory->GetInventoryStacks(Fuel, false);

		TArray<FInventoryStack> Reserves;
		double Energy = McpInternal::ReflectFloatField(Generator, TEXT("mCurrentFuelAmount"));
		for (const FInventoryStack& Stack : Fuel)
		{
			const auto Item = Stack.Item.GetItemClass();
			if (!Item || !Generator->IsValidFuel(Item)) continue;
			Reserves.Add(Stack);
			const float PerItem = McpInternal::ReflectFloatField(Item->GetDefaultObject(), TEXT("mEnergyValue"));
			Energy += PerItem * Stack.NumItems;
		}
		float MW = 0.0f;
		if (UFunction* Function = Generator->FindFunction(TEXT("GetPowerProductionCapacity")))
			Generator->ProcessEvent(Function, &MW);
		Row->SetBoolField(TEXT("hasFuel"), Generator->HasFuel());
		Row->SetNumberField(TEXT("fuelEnergyMJ"), Energy);
		Row->SetArrayField(TEXT("fuel"), McpInternal::StacksToJson(Reserves));
		if (MW > 0) Row->SetNumberField(TEXT("fuelMinutesAtCapacity"), Energy / (MW * 60.0));
		return Row;
	}

	void RecordMachine(AFGBuildableFactory* Machine, UFGPowerCircuit* Circuit, TMap<FString, FProductionGroup>& Groups)
	{
		const FString Class = Machine->GetClass()->GetName();
		const TSubclassOf<UFGRecipe> Recipe(Cast<UClass>(McpInternal::ReflectObjectField(Machine, TEXT("mCurrentRecipe"))));
		const FString Key = Recipe ? Recipe->GetName() : Class;
		FProductionGroup& Group = Groups.FindOrAdd(Key);
		auto Row = McpInternal::WorkerPosition(Machine->GetActorLocation());
		Row->SetStringField(TEXT("class"), Class);
		if (Recipe) Row->SetStringField(TEXT("recipe"), Recipe->GetName());
		if (Circuit) Row->SetNumberField(TEXT("circuit"), McpInternal::ReflectIntField(Circuit, TEXT("mCircuitID"), -1));
		const bool bPaused = McpInternal::ReflectBoolField(Machine, TEXT("mIsProductionPaused"));
		const bool bProducing = McpInternal::ReflectBoolField(Machine, TEXT("mIsProducing"));
		Row->SetBoolField(TEXT("standby"), bPaused);
		Row->SetBoolField(TEXT("producing"), bProducing);
		Row->SetBoolField(TEXT("hasPower"), McpInternal::ReflectBoolField(Machine, TEXT("mHasPower")));
		const double Duration = Machine->GetProductionCycleTime();
		const double Productivity = FMath::Clamp(static_cast<double>(Machine->GetProductivity()), 0.0, 1.0);
		if (Duration > 0.0)
		{
			Row->SetNumberField(TEXT("nominalCyclesPerMinute"), 60.0 / Duration);
			Row->SetNumberField(TEXT("measuredCyclesPerMinute"), FMath::RoundToDouble(600.0 * Productivity / Duration) / 10.0);
		}
		bool bStarved = false;
		if (Recipe)
		{
			if (auto* Input = Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Machine, TEXT("mInputInventory"))))
			{
				if (!bProducing && !bPaused)
				{
					for (const auto& Ingredient : UFGRecipe::GetIngredients(Machine->GetWorld(), Recipe))
					{
						if (Input->GetNumItems(Ingredient.ItemClass) >= Ingredient.Amount) continue;
						bStarved = true;
						break;
					}
				}
			}
			if (Duration > 0.0)
			{
				const double Boost = McpInternal::ReflectFloatField(Machine, TEXT("mCurrentProductionBoost"), 1.0f);
				for (const auto& Product : UFGRecipe::GetProducts(Recipe))
				{
					FRate& Rate = Group.Products.FindOrAdd(McpInternal::ItemName(Product.ItemClass));
					const double Nominal = Product.Amount * Boost * 60.0 / Duration;
					Rate.Nominal += Nominal;
					Rate.Measured += Nominal * Productivity;
				}
			}
		}
		Row->SetBoolField(TEXT("starved"), bStarved);
		Group.Machines.Add(MakeShared<FJsonValueObject>(Row));
	}
}

FMcpToolResult ToolFactoryOverview(const TSharedPtr<FJsonObject>& Args)
{
	const TSharedPtr<FJsonObject>* Near = nullptr;
	FVector At = FVector::ZeroVector;
	double Radius = 250.0;
	const bool bNear = Args->HasField(TEXT("near"));
	if ((bNear && (!Args->TryGetObjectField(TEXT("near"), Near)
			|| !(*Near)->TryGetNumberField(TEXT("x"), At.X) || !(*Near)->TryGetNumberField(TEXT("y"), At.Y)
			|| !(*Near)->TryGetNumberField(TEXT("z"), At.Z) || At.ContainsNaN()))
		|| (Args->HasField(TEXT("radius_m")) && !Args->TryGetNumberField(TEXT("radius_m"), Radius))
		|| !FMath::IsFinite(Radius) || Radius <= 0.0 || Radius > 10000.0)
		return {true, TEXT("{\"error\":\"near requires numeric x,y,z and radius_m must be in (0,10000]\"}")};
	At *= 100.0;

	FMcpToolResult Result{true, TEXT("{\"error\":\"no active game world\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		if (!bNear && Args->HasField(TEXT("radius_m")))
		{
			auto* Pioneer = McpInternal::LocalCharacter(World);
			if (!Pioneer) return;
			At = Pioneer->GetActorLocation();
		}
		const bool bFiltered = bNear || Args->HasField(TEXT("radius_m"));
		TMap<FString, McpOverview::FProductionGroup> Groups;
		TMap<FString, int64> Storage;
		TSet<UFGPowerCircuit*> Circuits;
		TArray<TSharedPtr<FJsonValue>> Generators;
		for (TActorIterator<AFGBuildableFactory> It(World); It; ++It)
		{
			auto* Machine = *It;
			if (bFiltered && FVector::DistSquared(At, Machine->GetActorLocation()) > FMath::Square(Radius * 100.0)) continue;
			UFGPowerCircuit* Circuit = McpOverview::Circuit(Machine);
			if (Circuit) Circuits.Add(Circuit);
			if (auto* Container = Cast<AFGBuildableStorage>(Machine)) McpOverview::CountStorage(Container, Storage);
			else if (auto* Generator = Cast<AFGBuildableGeneratorFuel>(Machine))
				Generators.Add(MakeShared<FJsonValueObject>(McpOverview::GeneratorRow(Generator, Circuit)));
			else if (Cast<AFGBuildablePowerStorage>(Machine)) continue;
			else McpOverview::RecordMachine(Machine, Circuit, Groups);
		}

		TMap<UFGPowerCircuit*, McpOverview::FDirectStorageAcc> StorageByCircuit;
		if (!Circuits.IsEmpty())
		{
			for (TActorIterator<AFGBuildablePowerStorage> It(World); It; ++It)
			{
				auto* Battery = *It;
				if (!Battery || !IsValid(Battery) || !Battery->IsValidLowLevelFast(true)) continue;
				UFGPowerCircuit* Circuit = McpOverview::Circuit(Battery);
				if (!Circuit || !Circuits.Contains(Circuit)) continue;
				McpOverview::FDirectStorageAcc& Acc = StorageByCircuit.FindOrAdd(Circuit);
				++Acc.Units;
				Acc.StoredMWh += McpInternal::ReflectFloatField(Battery, TEXT("mPowerStore"));
				Acc.CapacityMWh += McpInternal::ReflectFloatField(Battery, TEXT("mPowerStoreCapacity"));
				Acc.NetChargeMW += McpInternal::ReflectFloatField(Battery, TEXT("mPowerInput"));
			}
		}

		auto Reply = MakeShared<FJsonObject>();
		TArray<TSharedPtr<FJsonValue>> Production;
		for (auto& Entry : Groups)
		{
			auto Group = MakeShared<FJsonObject>();
			Group->SetStringField(TEXT("group"), Entry.Key);
			Group->SetArrayField(TEXT("machines"), MoveTemp(Entry.Value.Machines));
			TArray<TSharedPtr<FJsonValue>> Products;
			for (const auto& Product : Entry.Value.Products)
			{
				auto Row = MakeShared<FJsonObject>();
				Row->SetStringField(TEXT("item"), Product.Key);
				Row->SetNumberField(TEXT("nominalPerMinute"), FMath::RoundToDouble(Product.Value.Nominal * 10.0) / 10.0);
				Row->SetNumberField(TEXT("measuredPerMinute"), FMath::RoundToDouble(Product.Value.Measured * 10.0) / 10.0);
				Products.Add(MakeShared<FJsonValueObject>(Row));
			}
			Group->SetArrayField(TEXT("products"), Products);
			Production.Add(MakeShared<FJsonValueObject>(Group));
		}
		TArray<UFGPowerCircuit*> SortedCircuits = Circuits.Array();
		SortedCircuits.Sort([](UFGPowerCircuit& A, UFGPowerCircuit& B)
		{
			return McpInternal::ReflectIntField(&A, TEXT("mCircuitID"), -1)
				< McpInternal::ReflectIntField(&B, TEXT("mCircuitID"), -1);
		});
		TArray<TSharedPtr<FJsonValue>> CircuitsJson;
		for (auto* Circuit : SortedCircuits)
			CircuitsJson.Add(MakeShared<FJsonValueObject>(McpOverview::CircuitRow(Circuit, StorageByCircuit.Find(Circuit))));
		auto StorageJson = MakeShared<FJsonObject>();
		for (const auto& Entry : Storage) StorageJson->SetNumberField(Entry.Key, static_cast<double>(Entry.Value));
		Reply->SetArrayField(TEXT("production"), Production);
		Reply->SetArrayField(TEXT("circuits"), CircuitsJson);
		Reply->SetArrayField(TEXT("generators"), Generators);
		Reply->SetObjectField(TEXT("storageTotals"), StorageJson);
		const auto Progression = ToolGetProgression(Args);
		if (!Progression.bIsError) Reply->SetObjectField(TEXT("progression"), McpInternal::ParseArgs(Progression.Text));
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}
