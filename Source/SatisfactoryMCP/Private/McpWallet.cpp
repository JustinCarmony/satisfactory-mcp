#include "McpToolsInternal.h"
#include "McpWorker.h"

#include "Buildables/FGBuildableStorage.h"
#include "EngineUtils.h"
#include "GameFramework/WorldSettings.h"
#include "FGCentralStorageSubsystem.h"
#include "FGCharacterPlayer.h"
#include "FGInventoryComponent.h"
#include "FGItemPickup_Spawnable.h"
#include "FGSchematic.h"
#include "FGSchematicManager.h"
#include "GameFramework/PlayerController.h"
#include "UObject/UnrealType.h"

namespace McpInternal
{
	namespace
	{
		void Restore(const FWallet& Wallet, const FInventoryStack& Stack)
		{
			FInventoryStack Remainder = Stack;
			Remainder.NumItems -= Wallet.Credit(Stack);
			if (Remainder.NumItems <= 0) return;
			AActor* Anchor = Wallet.Inventory ? Wallet.Inventory->GetOwner() : Wallet.Depot;
			if (!Anchor) return;
			UWorld* World = Anchor->GetWorld();
			AFGCrate* Crate = nullptr;
			const AFGCharacterPlayer* Player = Wallet.WorkerName.IsEmpty() ? LocalCharacter(World) : nullptr;
			const FVector Location = Player ? Player->GetActorLocation() : Anchor->GetActorLocation();
			AFGItemPickup_Spawnable::SpawnInventoryCrate(World, {Remainder}, Location, {Anchor}, Crate);
			if (!Crate) UE_LOG(LogTemp, Error, TEXT("SatisfactoryMCP: could not return %d wallet items"), Remainder.NumItems);
		}
	}

	AFGCharacterPlayer* LocalCharacter(UWorld* World)
	{
		APlayerController* Controller = World->GetFirstPlayerController();
		return Controller ? Cast<AFGCharacterPlayer>(Controller->GetPawn()) : nullptr;
	}

	TArray<FItemAmount> MergeAmounts(const TArray<FItemAmount>& Cost)
	{
		TArray<FItemAmount> Total;
		for (const FItemAmount& Line : Cost)
		{
			if (!Line.ItemClass || Line.Amount <= 0) continue;
			FItemAmount* Existing = Total.FindByPredicate([&](const FItemAmount& Item) { return Item.ItemClass == Line.ItemClass; });
			if (Existing) Existing->Amount += Line.Amount;
			else Total.Add(Line);
		}
		return Total;
	}

	bool FWallet::Read(const TSharedPtr<FJsonObject>& Args, const TCHAR* Field, const TCHAR* Default)
	{
		if (!ReadWorkerName(Args, WorkerName)) return false;
		Mode = WorkerName.IsEmpty() ? Default : TEXT("worker");
		if (Args->HasField(Field) && !Args->TryGetStringField(Field, Mode)) return false;
		if (!WorkerName.IsEmpty() && (Mode == TEXT("player") || Mode == TEXT("none"))) return false;
		const bool bStorageFields = Args->HasField(TEXT("storage_x")) || Args->HasField(TEXT("storage_y"))
			|| Args->HasField(TEXT("storage_z")) || Args->HasField(TEXT("storage_radius_m"));
		if (Mode == TEXT("none")) return !bStorageFields && FCString::Strcmp(Default, TEXT("none")) == 0;
		if (Mode == TEXT("worker")) return !bStorageFields && !WorkerName.IsEmpty();
		if (Mode != TEXT("storage")) return !bStorageFields && (Mode == TEXT("player") || Mode == TEXT("depot"));
		double Radius = 3.0;
		if (!Args->TryGetNumberField(TEXT("storage_x"), StorageAt.X)
			|| !Args->TryGetNumberField(TEXT("storage_y"), StorageAt.Y)
			|| !Args->TryGetNumberField(TEXT("storage_z"), StorageAt.Z)
			|| (Args->HasField(TEXT("storage_radius_m")) && !Args->TryGetNumberField(TEXT("storage_radius_m"), Radius))) return false;
		StorageAt *= 100.0;
		RadiusCm = Radius * 100.0;
		return !StorageAt.ContainsNaN() && FMath::IsFinite(RadiusCm) && RadiusCm > 0.0;
	}

	bool FWallet::Resolve(UWorld* World)
	{
		if (Mode == TEXT("none")) return true;
		if (!WorkerName.IsEmpty())
		{
			AMcpWorker* Worker = FindWorker(World, WorkerName);
			if (!Worker) return false;
			if (Mode == TEXT("worker"))
			{
				Inventory = Worker->GetItems();
				return true;
			}
		}
		if (Mode == TEXT("player"))
		{
			Inventory = Cast<UFGInventoryComponent>(ReflectObjectField(LocalCharacter(World), TEXT("mInventory")));
			return Inventory != nullptr;
		}
		if (Mode == TEXT("depot"))
		{
			Depot = AFGCentralStorageSubsystem::Get(World);
			if (!Depot) return false;
			TArray<FItemAmount> Items;
			Depot->GetAllItemsFromCentralStorage(Items);
			const FArrayProperty* Containers = FindFProperty<FArrayProperty>(Depot->GetClass(), TEXT("mCentralStorages"));
			if (!Items.IsEmpty() || (Containers && FScriptArrayHelper_InContainer(Containers, Depot).Num() > 0))
				return true;
			AFGSchematicManager* Schematics = AFGSchematicManager::Get(World);
			if (!Schematics) return false;
			TArray<TSubclassOf<UFGSchematic>> Purchased;
			Schematics->GetPurchasedSchematicsOfTypes({ESchematicType::EST_MAM}, Purchased);
			return Purchased.ContainsByPredicate([](TSubclassOf<UFGSchematic> Schematic)
			{
				return Schematic && Schematic->GetFName() == FName(TEXT("Research_Alien_CentralStorage_C"));
			});
		}
		double Best = FMath::Square(RadiusCm);
		for (TActorIterator<AFGBuildableStorage> It(World); It; ++It)
		{
			const double Distance = FVector::DistSquared(It->GetActorLocation(), StorageAt);
			if (Distance > Best) continue;
			if (auto* Candidate = Cast<UFGInventoryComponent>(ReflectObjectField(*It, TEXT("mStorageInventory"))))
			{
				Inventory = Candidate;
				Best = Distance;
			}
		}
		return Inventory != nullptr;
	}

	int32 FWallet::Count(TSubclassOf<UFGItemDescriptor> Item) const
	{
		if (Inventory) return Inventory->GetNumItems(Item);
		return Depot ? Depot->GetNumItemsFromCentralStorage(Item) : 0;
	}

	bool FWallet::CanPay(const TArray<FItemAmount>& Cost) const
	{
		for (const FItemAmount& Line : MergeAmounts(Cost))
		{
			if (Count(Line.ItemClass) < Line.Amount) return false;
		}
		return true;
	}

	int32 FWallet::Credit(const FInventoryStack& Stack) const
	{
		if (Inventory) return Inventory->AddStack(Stack, true);
		if (!Depot) return 0;

		UFGInventoryComponent* Buffer = NewObject<UFGInventoryComponent>(Depot);
		Buffer->Resize(Stack.NumItems);
		const int32 Stocked = Buffer->AddStack(Stack, true);
		int32 Credited = 0;
		for (int32 Index = 0; Index < Stack.NumItems && Credited < Stocked; ++Index)
		{
			FInventoryStack Slot;
			if (!Buffer->GetStackFromIndex(Index, Slot) || !Slot.HasItems()) break;
			for (int32 Item = 0; Item < Slot.NumItems; ++Item)
			{
				if (!Depot->UploadItemFromInventoryToCentralStorage(Buffer, Index)) return Credited;
				++Credited;
			}
		}
		return Credited;
	}

	bool FWallet::Debit(const TArray<FItemAmount>& Cost) const
	{
		const TArray<FItemAmount> Total = MergeAmounts(Cost);
		if (!CanPay(Total)) return false;
		TArray<FItemAmount> Paid;
		for (const FItemAmount& Line : Total)
		{
			const int32 Before = Count(Line.ItemClass);
			if (Inventory) Inventory->Remove(Line.ItemClass, Line.Amount);
			else if (Depot) Depot->TryRemoveItemsFromCentralStorage(Line.ItemClass, Line.Amount);
			const int32 Removed = Before - Count(Line.ItemClass);
			if (Removed > 0) Paid.Emplace(Line.ItemClass, Removed);
			if (Removed == Line.Amount) continue;
			Refund(Paid);
			return false;
		}
		return true;
	}

	void FWallet::Refund(const TArray<FItemAmount>& Cost) const
	{
		for (const FItemAmount& Line : Cost) Restore(*this, FInventoryStack(Line.Amount, Line.ItemClass));
	}

	bool WithWalletInventory(UWorld* World, const FWallet& Wallet, const TArray<FItemAmount>& Cost,
		TFunctionRef<void(UFGInventoryComponent*)> Action, AActor* RequiredOwner)
	{
		if (!Wallet.CanPay(Cost)) return false;
		if (Wallet.Inventory && (!RequiredOwner || Wallet.Inventory->GetOwner() == RequiredOwner))
		{
			Action(Wallet.Inventory);
			return true;
		}

		// Some native actions only accept an inventory component. Use an isolated
		// buffer for this synchronous call and return whatever it did not consume.
		const TArray<FItemAmount> Total = MergeAmounts(Cost);
		AActor* Owner = RequiredOwner ? RequiredOwner : static_cast<AActor*>(World->GetWorldSettings());
		UFGInventoryComponent* Buffer = NewObject<UFGInventoryComponent>(Owner);
		if (RequiredOwner && Buffer->GetOwner() != RequiredOwner) return false;
		int32 Slots = 1;
		for (const FItemAmount& Line : Total) Slots += Line.Amount;
		Buffer->Resize(Slots);
		for (const FItemAmount& Line : Total)
		{
			if (Buffer->AddStack(FInventoryStack(Line.Amount, Line.ItemClass)) != Line.Amount) return false;
		}
		if (!Wallet.Debit(Total)) return false;
		Action(Buffer);
		for (const FItemAmount& Line : Total)
		{
			const int32 Remaining = Buffer->GetNumItems(Line.ItemClass);
			if (Remaining > 0) Restore(Wallet, FInventoryStack(Remaining, Line.ItemClass));
		}
		return true;
	}

	bool WithPlayerWallet(UWorld* World, AFGCharacterPlayer* Player, const FWallet& Wallet,
		const TArray<FItemAmount>& Cost, TFunctionRef<void(UFGInventoryComponent*)> Action, bool bRequirePlayerOwner)
	{
		if (!Player || !Wallet.WorkerName.IsEmpty()) return false;
		const FObjectPropertyBase* Field = FindFProperty<FObjectPropertyBase>(Player->GetClass(), TEXT("mInventory"));
		if (!Field) return false;
		return WithWalletInventory(World, Wallet, Cost, [&](UFGInventoryComponent* Payment)
		{
			// Native actions that take a pawn use this field as their inventory.
			// The swap is scoped to one synchronous game-thread call.
			UObject* Original = Field->GetObjectPropertyValue_InContainer(Player);
			Field->SetObjectPropertyValue_InContainer(Player, Payment);
			Action(Payment);
			Field->SetObjectPropertyValue_InContainer(Player, Original);
		}, bRequirePlayerOwner ? Player : nullptr);
	}
}
