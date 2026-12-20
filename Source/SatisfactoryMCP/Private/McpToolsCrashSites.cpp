#include "McpToolsInternal.h"

#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/PlayerController.h"
#include "FGCharacterPlayer.h"
#include "FGDropPod.h"
#include "FGInventoryComponent.h"
#include "Resources/FGItemDescriptor.h"
#include "UObject/UnrealType.h"

namespace McpCrash
{
	AFGCharacterPlayer* Player(UWorld* World)
	{
		APlayerController* Controller = World->GetFirstPlayerController();
		return Controller ? Cast<AFGCharacterPlayer>(Controller->GetPawn()) : nullptr;
	}

	TSharedRef<FJsonObject> DescribePod(AFGDropPod* Pod, const AFGCharacterPlayer* Player)
	{
		const FVector At = Pod->GetActorLocation() / 100.0;
		TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("id"), Pod->GetPathName());
		Row->SetNumberField(TEXT("x"), At.X);
		Row->SetNumberField(TEXT("y"), At.Y);
		Row->SetNumberField(TEXT("z"), At.Z);
		Row->SetNumberField(TEXT("distance_m"), FVector::Dist(Pod->GetActorLocation(), Player->GetActorLocation()) / 100.0);
		Row->SetBoolField(TEXT("opened"), McpInternal::ReflectBoolField(Pod, TEXT("mHasBeenOpened")));
		Row->SetBoolField(TEXT("looted"), Pod->HasBeenLooted());
		Row->SetBoolField(TEXT("canOpen"), Pod->CanPlayerOpen(Player));
		if (const FStructProperty* Property = FindFProperty<FStructProperty>(Pod->GetClass(), TEXT("mUnlockCost")))
		{
			const FFGDropPodUnlockCost* Cost = Property->ContainerPtrToValuePtr<FFGDropPodUnlockCost>(Pod);
			static const TCHAR* Names[] = {TEXT("none"), TEXT("item"), TEXT("power")};
			const uint8 Type = static_cast<uint8>(Cost->CostType);
			if (Type < UE_ARRAY_COUNT(Names)) Row->SetStringField(TEXT("costType"), Names[Type]);
			if (Cost->CostType == EFGDropPodUnlockCostType::Item)
			{
				Row->SetStringField(TEXT("costItem"), McpInternal::ItemName(Cost->ItemCost.ItemClass));
				Row->SetNumberField(TEXT("costCount"), Cost->ItemCost.Amount);
			}
			if (Cost->CostType == EFGDropPodUnlockCostType::Power)
			{
				Row->SetNumberField(TEXT("powerMW"), Cost->PowerConsumption);
			}
		}
		return Row;
	}
}

FMcpToolResult ToolGetDropPods(const TSharedPtr<FJsonObject>& Args)
{
	double Radius = 600.0;
	int32 Limit = 30;
	Args->TryGetNumberField(TEXT("radius_m"), Radius);
	Args->TryGetNumberField(TEXT("limit"), Limit);
	Radius = FMath::Clamp(Radius, 1.0, 3000.0);
	Limit = FMath::Clamp(Limit, 1, 200);
	FMcpToolResult Result{true, TEXT("{\"error\":\"no active player\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGCharacterPlayer* Player = World ? McpCrash::Player(World) : nullptr;
		if (!Player) return;
		const FVector Origin = Player->GetActorLocation();
		TArray<AFGDropPod*> Pods;
		for (TActorIterator<AFGDropPod> It(World); It; ++It)
		{
			if (IsValid(*It) && FVector::DistSquared(Origin, It->GetActorLocation()) <= FMath::Square(100.0 * Radius))
			{
				Pods.Add(*It);
			}
		}
		Pods.Sort([&](const AFGDropPod& A, const AFGDropPod& B)
		{
			return FVector::DistSquared(Origin, A.GetActorLocation()) < FVector::DistSquared(Origin, B.GetActorLocation());
		});
		TArray<TSharedPtr<FJsonValue>> Rows;
		for (int32 Index = 0; Index < FMath::Min(Limit, Pods.Num()); ++Index)
		{
			Rows.Add(MakeShared<FJsonValueObject>(McpCrash::DescribePod(Pods[Index], Player)));
		}
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetNumberField(TEXT("loadedInRange"), Pods.Num());
		Reply->SetArrayField(TEXT("pods"), Rows);
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolOpenDropPod(const TSharedPtr<FJsonObject>& Args)
{
	FString Id;
	bool bLoot = true;
	Args->TryGetBoolField(TEXT("loot"), bLoot);
	if (!Args->TryGetStringField(TEXT("id"), Id) || Id.IsEmpty())
	{
		return {true, TEXT("{\"error\":\"a drop pod id is required\"}")};
	}
	FMcpToolResult Result{true, TEXT("{\"error\":\"no matching loaded drop pod within 15 meters\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGCharacterPlayer* Player = World ? McpCrash::Player(World) : nullptr;
		if (!Player) return;
		for (TActorIterator<AFGDropPod> It(World); It; ++It)
		{
			AFGDropPod* Pod = *It;
			if (!IsValid(Pod) || Pod->GetPathName() != Id ||
				FVector::DistSquared(Pod->GetActorLocation(), Player->GetActorLocation()) > FMath::Square(1500.0))
			{
				continue;
			}
			const bool bOpenedNow = !McpInternal::ReflectBoolField(Pod, TEXT("mHasBeenOpened")) &&
				Pod->CanPlayerOpen(Player) && Pod->OpenDropPod(Player);
			int32 Moved = 0;
			if (bLoot && McpInternal::ReflectBoolField(Pod, TEXT("mHasBeenOpened")))
			{
				UFGInventoryComponent* From = Cast<UFGInventoryComponent>(
					McpInternal::ReflectObjectField(Pod, TEXT("mInventoryComponent")));
				UFGInventoryComponent* To = Player->GetInventory();
				UClass* Reward = Cast<UClass>(McpInternal::ReflectObjectField(Pod, TEXT("mUnlockRewardClass")));
				if (From && To && Reward && Reward->IsChildOf(UFGItemDescriptor::StaticClass()))
				{
					const TSubclassOf<UFGItemDescriptor> Item = Reward;
					const int32 Count = From->GetNumItems(Item);
					if (Count > 0)
					{
						Moved = To->AddStack(FInventoryStack(Count, Item), true);
						if (Moved > 0) From->Remove(Item, Moved);
					}
				}
			}
			TSharedRef<FJsonObject> Reply = McpCrash::DescribePod(Pod, Player);
			Reply->SetBoolField(TEXT("openedNow"), bOpenedNow);
			Reply->SetNumberField(TEXT("lootMoved"), Moved);
			Result = {false, McpInternal::FinishJson(Reply)};
			return;
		}
	});
	return Result;
}
