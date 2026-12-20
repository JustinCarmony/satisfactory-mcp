#include "McpToolsInternal.h"
#include "McpStartingInventoryState.h"

#include "Buildables/FGBuildable.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "EngineUtils.h"
#include "Equipment/FGResourceMiner.h"
#include "FGCharacterPlayer.h"
#include "FGCrate.h"
#include "FGDropPod.h"
#include "FGFoliageIdentifier.h"
#include "FGFoliagePickup.h"
#include "FGFoliageRemovalSubsystem.h"
#include "FGFoliageResourceUserData.h"
#include "FGInventoryComponent.h"
#include "FGItemPickup_Spawnable.h"
#include "FGRecipe.h"
#include "FGRecipeManager.h"
#include "Resources/FGResourceDescriptor.h"
#include "FGStartingPod.h"
#include "FGWorkBench.h"
#include "Resources/FGResourceDeposit.h"
#include "Resources/FGResourceNode.h"
#include "TimerManager.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"

namespace
{
	FMcpToolResult McpManualError(const FString& Message)
	{
		const auto Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("error"), Message);
		return {true, McpInternal::FinishJson(Reply)};
	}

	bool ReadPoint(const TSharedPtr<FJsonObject>& Args, FVector& At)
	{
		if (!Args->TryGetNumberField(TEXT("x"), At.X) || !Args->TryGetNumberField(TEXT("y"), At.Y)
			|| !Args->TryGetNumberField(TEXT("z"), At.Z)) return false;
		At *= 100.0;
		return !At.ContainsNaN();
	}

	FVector Eyes(AFGCharacterPlayer* Character)
	{
		FVector Location;
		FRotator Rotation;
		Character->GetActorEyesViewPoint(Location, Rotation);
		return Location;
	}

	bool CanReach(AFGCharacterPlayer* Character, AActor* Target, const FVector& At)
	{
		if (!IsValid(Character) || !IsValid(Target)) return false;
		const FVector From = Eyes(Character);
		const float Reach = McpInternal::ReflectFloatField(Character, TEXT("mUseDistance"));
		if (Reach <= 0.0f || FVector::DistSquared(From, At) > FMath::Square(Reach)) return false;
		FHitResult Hit;
		const FCollisionQueryParams Trace(SCENE_QUERY_STAT(McpManualUse), true, Character);
		return !Character->GetWorld()->LineTraceSingleByChannel(Hit, From, At, ECC_Visibility, Trace)
			|| Hit.GetActor() == Target || (Hit.GetActor() && Hit.GetActor() == Target->GetAttachParentActor());
	}

	bool CanReachFoliage(AFGCharacterPlayer* Player, UHierarchicalInstancedStaticMeshComponent* Component,
		int32 Id, const FVector& Location)
	{
		if (!IsValid(Component) || Id == INDEX_NONE) return false;
		AActor* Owner = Component->GetOwner();
		const float Reach = McpInternal::ReflectFloatField(Player, TEXT("mUseDistance"));
		if (Reach <= 0.0f || FVector::DistSquared(Eyes(Player), Location) > FMath::Square(Reach)) return false;
		if (CanReach(Player, Owner, Location)) return true;

		// The instance root can be planted below the terrain. Trace to the
		// selected plant's mesh, still within normal use distance.
		const UStaticMesh* Mesh = Component->GetStaticMesh();
		FTransform Transform;
		if (!Mesh || !Component->GetInstanceTransform(Id, Transform, true)) return false;
		const FBox Bounds = Mesh->GetBoundingBox();
		const FVector Center = Bounds.GetCenter();
		const FVector Top(Center.X, Center.Y, Bounds.Max.Z);
		return CanReach(Player, Owner, Transform.TransformPosition(Center))
			|| CanReach(Player, Owner, Transform.TransformPosition(Top));
	}

	bool CanReachCollision(AFGCharacterPlayer* Player, AActor* Actor)
	{
		if (!IsValid(Player) || !IsValid(Actor)) return false;
		const FVector From = Eyes(Player);
		TArray<UPrimitiveComponent*> Components;
		Actor->GetComponents(Components);
		for (UPrimitiveComponent* Component : Components)
		{
			FVector Surface;
			if (Component->GetClosestPointOnCollision(From, Surface) > 0.0f && CanReach(Player, Actor, Surface))
				return true;
			FHitResult Hit;
			const FCollisionQueryParams Trace(SCENE_QUERY_STAT(McpManualSurface), true, Player);
			if (Component->LineTraceComponent(Hit, From, Component->Bounds.Origin, Trace)
				&& CanReach(Player, Actor, Hit.ImpactPoint)) return true;
		}
		return false;
	}

	bool CanReachNode(AFGCharacterPlayer* Player, AFGResourceNode* Node)
	{
		if (!IsValid(Player) || !IsValid(Node)) return false;
		const FVector Center = Node->GetActorLocation() + FVector(0, 0, 30.0);
		if (CanReach(Player, Node, Center)) return true;

		// Some placed nodes have a separate world mesh over the buried actor origin.
		const FSoftObjectProperty* MeshField = FindFProperty<FSoftObjectProperty>(Node->GetClass(), TEXT("mMeshActor"));
		AActor* Mesh = MeshField ? Cast<AActor>(MeshField->GetPropertyValue_InContainer(Node).Get()) : nullptr;
		return CanReach(Player, Mesh, Center) || CanReachCollision(Player, Node) || CanReachCollision(Player, Mesh);
	}

	template<typename T>
	T* NearActor(UWorld* World, const FVector& At, double Radius = 200.0)
	{
		T* Best = nullptr;
		double Distance = FMath::Square(Radius);
		for (TActorIterator<T> It(World); It; ++It)
		{
			const double Candidate = FVector::DistSquared(It->GetActorLocation(), At);
			if (Candidate > Distance) continue;
			Distance = Candidate;
			Best = *It;
		}
		return Best;
	}

	enum class EManualJob { Mine, Craft };

	struct FManualJob
	{
		TWeakObjectPtr<UWorld> World;
		TWeakObjectPtr<AFGCharacterPlayer> Player;
		TWeakObjectPtr<AActor> Target;
		TWeakObjectPtr<UFGWorkBench> Bench;
		TWeakObjectPtr<UClass> Recipe;
		FTimerHandle Timer;
		EManualJob Kind = EManualJob::Mine;
		FString State;
		FString Reason;
		int32 Count = 0;
		int32 Completed = 0;
		int32 Collected = 0;
		float Duration = 0.0f;
		double CycleStarted = 0.0;
		FVector At = FVector::ZeroVector;
	};

	FManualJob Job;
	TWeakObjectPtr<UWorld> LastFoliageWorld;
	double LastFoliagePickupTime = 0.0;

	UFGInventoryComponent* Inventory(AFGCharacterPlayer* Player)
	{
		return Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Player, TEXT("mInventory")));
	}

	bool IsPlayerBusy(AFGCharacterPlayer* Player, UFGWorkBench* Bench)
	{
		return McpInternal::ReflectObjectField(Player->GetActiveResourceMiner(), TEXT("mActiveResourceNode"))
			|| McpInternal::ReflectObjectField(Bench, TEXT("mPlayerWorkingAtBench"));
	}

	void FinishJob(const TCHAR* State, const FString& Reason = {})
	{
		if (UWorld* World = Job.World.Get()) World->GetTimerManager().ClearTimer(Job.Timer);
		Job.State = State;
		Job.Reason = Reason;
	}

	bool CompleteCraft(UWorld* World, UFGWorkBench* Bench, TSubclassOf<UFGRecipe> Recipe, UFGInventoryComponent* Items)
	{
		if (!Bench || !Recipe || !Bench->CanProduce(Recipe, Items)) return false;

		McpInternal::FWallet Wallet;
		Wallet.Inventory = Items;
		const TArray<FItemAmount> Cost = McpInternal::MergeAmounts(UFGRecipe::GetIngredients(World, Recipe));
		TArray<FInventoryStack> Products;
		for (const FItemAmount& Line : UFGRecipe::GetProducts(Recipe))
		{
			if (Line.ItemClass && Line.Amount > 0) Products.Emplace(Line.Amount, Line.ItemClass);
		}
		if (Products.IsEmpty() || !Wallet.Debit(Cost)) return false;

		// The native workbench award function expects a player bound to the
		// active UI. Apply the same recipe to the inventory on the game thread.
		TArray<FItemAmount> Added;
		if (Items->HasEnoughSpaceForStacks(Products))
		{
			for (const FInventoryStack& Stack : Products)
			{
				const int32 Count = Items->AddStack(Stack);
				if (Count != Stack.NumItems) break;
				Added.Emplace(Stack.Item.GetItemClass(), Count);
			}
		}
		if (Added.Num() == Products.Num()) return true;
		for (const FItemAmount& Line : Added) Items->Remove(Line.ItemClass, Line.Amount);
		for (const FItemAmount& Line : Cost) Wallet.Credit(FInventoryStack(Line.Amount, Line.ItemClass));
		return false;
	}

	void AdvanceJob()
	{
		UWorld* World = Job.World.Get();
		AFGCharacterPlayer* Player = Job.Player.Get();
		AActor* Target = Job.Target.Get();
		UFGWorkBench* Bench = Job.Bench.Get();
		UFGInventoryComponent* Items = Inventory(Player);
		if (!World || !Items || !Target || !IsValid(Player) || Player != McpInternal::LocalCharacter(World))
		{
			FinishJob(TEXT("stopped"), TEXT("target or pioneer unavailable"));
			return;
		}
		const double Now = World->GetTimeSeconds();
		const bool bCanReach = Job.Kind == EManualJob::Mine
			? CanReachNode(Player, Cast<AFGResourceNode>(Target))
			: CanReach(Player, Target, Job.At) || CanReachCollision(Player, Target);
		if (!bCanReach || IsPlayerBusy(Player, Bench))
		{
			Job.State = TEXT("waiting");
			Job.Reason = TEXT("pioneer must be within reach and free to work");
			Job.CycleStarted = Now;
			return;
		}
		Job.State = TEXT("running");
		Job.Reason.Reset();
		if (Now - Job.CycleStarted < Job.Duration) return;

		if (Job.Kind == EManualJob::Mine)
		{
			AFGResourceNode* Node = Cast<AFGResourceNode>(Target);
			if (!Node || !Node->HasAnyResources())
			{
				FinishJob(TEXT("stopped"), TEXT("resource depleted"));
				return;
			}
			const TSubclassOf<UFGItemDescriptor> Item(Node->GetResourceClass().Get());
			const int32 Yield = Node->GetNumResourcesPerExtract();
			if (!Item || Yield <= 0 || !Items->HasEnoughSpaceForStack(FInventoryStack(Yield, Item)))
			{
				FinishJob(TEXT("stopped"), TEXT("inventory has no room for the mining yield"));
				return;
			}
			const int32 Before = Items->GetNumItems(Item);
			Node->ExtractResourceAndGiveToPlayer(Player, Yield);
			Job.Collected += Items->GetNumItems(Item) - Before;
		}
		else
		{
			const TSubclassOf<UFGRecipe> Recipe(Job.Recipe.Get());
			if (!CompleteCraft(World, Bench, Recipe, Items))
			{
				FinishJob(TEXT("stopped"), TEXT("missing ingredients or room for the craft"));
				return;
			}
		}
		Job.CycleStarted = Now;
		if (++Job.Completed == Job.Count) FinishJob(TEXT("completed"));
	}

	FMcpToolResult JobReply(UWorld* World, EManualJob Kind)
	{
		const auto Reply = MakeShared<FJsonObject>();
		const bool bCurrent = Job.World.Get() == World && Job.Kind == Kind;
		Reply->SetStringField(TEXT("state"), bCurrent ? Job.State : TEXT("idle"));
		if (bCurrent)
		{
			Reply->SetStringField(TEXT("reason"), Job.Reason);
			Reply->SetNumberField(TEXT("requestedCycles"), Job.Count);
			Reply->SetNumberField(TEXT("completedCycles"), Job.Completed);
			Reply->SetNumberField(TEXT("itemsCollected"), Job.Collected);
			Reply->SetNumberField(TEXT("secondsPerCycle"), Job.Duration);
		}
		return {false, McpInternal::FinishJson(Reply)};
	}

	FMcpToolResult ManualJob(const TSharedPtr<FJsonObject>& Args, EManualJob Kind)
	{
		FString Action = TEXT("start");
		if ((Args->HasField(TEXT("action")) && !Args->TryGetStringField(TEXT("action"), Action))
			|| (Action != TEXT("start") && Action != TEXT("status") && Action != TEXT("cancel")))
			return McpManualError(TEXT("action must be start, status or cancel"));

		FVector At = FVector::ZeroVector;
		int32 Count = 1;
		FString Query;
		if (Action == TEXT("start") && (!ReadPoint(Args, At)
			|| (Args->HasField(TEXT("cycles")) && !Args->TryGetNumberField(TEXT("cycles"), Count))
			|| Count < 1 || Count > 1000
			|| (Kind == EManualJob::Craft && (!Args->TryGetStringField(TEXT("recipe"), Query) || Query.IsEmpty()))))
			return McpManualError(TEXT("start requires x,y,z; provide 1 to 1000 cycles and a recipe for crafting"));

		FMcpToolResult Result = McpManualError(TEXT("no active pioneer"));
		McpInternal::RunOnGameThread([&]()
		{
			UWorld* World = McpInternal::GetGameWorld();
			if (!World) return;
			if (Action != TEXT("start"))
			{
				if (Action == TEXT("cancel") && Job.World.Get() == World && Job.Kind == Kind && Job.Timer.IsValid())
					FinishJob(TEXT("cancelled"));
				Result = JobReply(World, Kind);
				return;
			}
			AFGCharacterPlayer* Player = McpInternal::LocalCharacter(World);
			if (!Inventory(Player)) return;
			if (Job.World.Get() == World && Job.Timer.IsValid())
			{
				Result = McpManualError(TEXT("a hand mining or crafting job is already active"));
				return;
			}
			FManualJob Next;
			Next.World = World;
			Next.Player = Player;
			Next.Kind = Kind;
			Next.At = At;
			Next.Count = Count;
			Next.State = TEXT("running");
			Next.CycleStarted = World->GetTimeSeconds();
			if (Kind == EManualJob::Mine)
			{
				AFGResourceNode* Node = NearActor<AFGResourceNode>(World, At);
				if (!Node || !Node->HasAnyResources() || !CanReachNode(Player, Node))
				{
					Result = McpManualError(TEXT("no mineable node or deposit within reach"));
					return;
				}
				Next.Target = Node;
				Next.At = Node->GetActorLocation() + FVector(0, 0, 30.0);
				Next.Duration = McpInternal::ReflectFloatField(McpInternal::ReflectObjectField(Player, TEXT("mResourceMiner")), TEXT("mMiningCycleDuration"));
			}
			else
			{
				AFGRecipeManager* Manager = AFGRecipeManager::Get(World);
				if (!Manager) return;
				double Best = FMath::Square(300.0);
				for (TActorIterator<AFGBuildable> It(World); It; ++It)
				{
					TArray<UFGWorkBench*> Benches;
					It->GetComponents(Benches, true);
					for (UFGWorkBench* Bench : Benches)
					{
						const FVector Location = Bench->GetComponentLocation();
						const double Distance = FMath::Min(FVector::DistSquared(Location, At), FVector::DistSquared(It->GetActorLocation(), At));
						AActor* Owner = Bench->GetOwner();
						if (Distance > Best || (!CanReach(Player, Owner, Location) && !CanReachCollision(Player, Owner))) continue;
						TArray<TSubclassOf<UFGRecipe>> Recipes;
						Manager->GetAvailableRecipesForProducer(Bench->GetClass(), Recipes);
						for (const auto Recipe : Recipes)
						{
							const UFGRecipe* Default = Recipe->GetDefaultObject<UFGRecipe>();
							if (!Recipe->GetName().Equals(Query, ESearchCase::IgnoreCase)
								&& !Default->GetDisplayName().ToString().Equals(Query, ESearchCase::IgnoreCase)) continue;
							Best = Distance;
							Next.Target = Owner;
							Next.Bench = Bench;
							Next.At = Location;
							Next.Recipe = Recipe.Get();
							const float Speed = McpInternal::ReflectFloatField(Bench, TEXT("mManufacturingSpeed"));
							Next.Duration = Speed > 0.0f ? UFGRecipe::GetManualManufacturingDuration(Recipe) / Speed : 0.0f;
							break;
						}
					}
				}
				if (!Next.Bench.IsValid())
				{
					Result = McpManualError(TEXT("no reachable bench that can make this unlocked recipe"));
					return;
				}
			}
			if (!FMath::IsFinite(Next.Duration) || Next.Duration <= 0.0f || IsPlayerBusy(Player, Next.Bench.Get()))
			{
				Result = McpManualError(TEXT("native cycle duration unavailable or pioneer already working"));
				return;
			}
			Job = MoveTemp(Next);
			FTimerManager* TimerManager = &World->GetTimerManager();
			const auto BoundTimer = MakeShared<FTimerHandle>();
			TimerManager->SetTimer(*BoundTimer, [TimerManager, BoundTimer, JobWorld = TWeakObjectPtr<UWorld>(World)]()
			{
				if (!JobWorld.IsValid() || Job.World != JobWorld || Job.Timer != *BoundTimer)
				{
					TimerManager->ClearTimer(*BoundTimer);
					return;
				}
				AdvanceJob();
			}, FMath::Min(0.05f, Job.Duration), true);
			Job.Timer = *BoundTimer;
			Result = JobReply(World, Kind);
		});
		return Result;
	}
}

FMcpToolResult ToolHandMine(const TSharedPtr<FJsonObject>& Args)
{
	return ManualJob(Args, EManualJob::Mine);
}

FMcpToolResult ToolHandCraft(const TSharedPtr<FJsonObject>& Args)
{
	return ManualJob(Args, EManualJob::Craft);
}

bool StartingInventoryGranted(UWorld* World)
{
	for (TActorIterator<AMcpStartingInventoryState> It(World); It; ++It)
	{
		if (It->bGranted) return true;
	}
	return false;
}

FMcpToolResult ToolInitializeStartingInventory()
{
	FMcpToolResult Result = McpManualError(TEXT("no active pioneer"));
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGCharacterPlayer* Player = World ? McpInternal::LocalCharacter(World) : nullptr;
		if (!Player || !World->HasBegunPlay()) return;
		if (StartingInventoryGranted(World))
		{
			Result = McpManualError(TEXT("starting inventory already granted in this save"));
			return;
		}
		const struct { const TCHAR* Class; int32 Count; } Kit[] = {
			{TEXT("Desc_OreIron_C"), 100}, {TEXT("Desc_OreCopper_C"), 50}, {TEXT("Desc_Stone_C"), 50},
			{TEXT("Desc_Leaves_C"), 100}, {TEXT("Desc_Wood_C"), 25}
		};
		TArray<FInventoryStack> Stacks;
		for (const auto& Line : Kit)
		{
			TArray<FString> Near;
			const auto Item = McpInternal::FindItemDescriptor(Line.Class, Near);
			if (!Item || Item->GetFName() != FName(Line.Class))
			{
				Result = McpManualError(FString(TEXT("starter kit class unavailable: ")) + Line.Class);
				return;
			}
			Stacks.Emplace(Line.Count, Item);
		}
		FActorSpawnParameters Params;
		Params.OverrideLevel = World->PersistentLevel;
		AMcpStartingInventoryState* State = World->SpawnActor<AMcpStartingInventoryState>(Params);
		if (!State) return;
		AFGCrate* Crate = nullptr;
		AFGItemPickup_Spawnable::SpawnInventoryCrate(World, Stacks, Player->GetActorLocation(), {Player}, Crate);
		if (!IsValid(Crate))
		{
			State->Destroy();
			Result = McpManualError(TEXT("native crate creation failed"));
			return;
		}
		State->bGranted = true;
		const auto Reply = MakeShared<FJsonObject>();
		Reply->SetArrayField(TEXT("granted"), McpInternal::StacksToJson(Stacks));
		const FVector At = Crate->GetActorLocation() / 100.0;
		Reply->SetNumberField(TEXT("x"), At.X);
		Reply->SetNumberField(TEXT("y"), At.Y);
		Reply->SetNumberField(TEXT("z"), At.Z);
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolGather(const TSharedPtr<FJsonObject>& Args)
{
	FVector At;
	FString Kind = TEXT("pickup");
	if (Args->HasField(TEXT("kind")) && !Args->TryGetStringField(TEXT("kind"), Kind))
		return McpManualError(TEXT("kind must be pickup, foliage, crash_site or survey"));
	if (Kind != TEXT("survey") && !ReadPoint(Args, At)) return McpManualError(TEXT("x,y,z in meters required"));

	McpInternal::FWallet Wallet;
	if (!Wallet.Read(Args)) return McpManualError(TEXT("invalid charge_from or storage coordinates"));

	FMcpToolResult Result = McpManualError(TEXT("no eligible item within reach"));
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGCharacterPlayer* Player = World ? McpInternal::LocalCharacter(World) : nullptr;
		UFGInventoryComponent* Items = Inventory(Player);
		if (!Items) return;
		const auto Reply = MakeShared<FJsonObject>();
		if (Kind == TEXT("survey"))
		{
			const FVector From = Eyes(Player);
			auto Point = [](const FVector& Position)
			{
				const auto Value = MakeShared<FJsonObject>();
				Value->SetNumberField(TEXT("x"), Position.X / 100.0);
				Value->SetNumberField(TEXT("y"), Position.Y / 100.0);
				Value->SetNumberField(TEXT("z"), Position.Z / 100.0);
				return Value;
			};
			if (AFGStartingPod* Pod = NearActor<AFGStartingPod>(World, From, 1000.0))
				Reply->SetObjectField(TEXT("startingPod"), Point(Pod->GetActorLocation()));
			if (AFGItemPickup* Pickup = NearActor<AFGItemPickup>(World, From, McpInternal::ReflectFloatField(Player, TEXT("mUseDistance"))))
				Reply->SetObjectField(TEXT("pickup"), Point(Pickup->GetActorLocation()));
			TArray<TSharedPtr<FJsonValue>> Workbenches;
			for (TActorIterator<AFGBuildable> It(World); It; ++It)
			{
				if (FVector::DistSquared(It->GetActorLocation(), From) > FMath::Square(1000.0)) continue;
				TArray<UFGWorkBench*> Benches;
				It->GetComponents(Benches, true);
				for (const UFGWorkBench* Bench : Benches)
				{
					const FVector Location = Bench->GetComponentLocation();
					auto Info = Point(Location);
					Info->SetStringField(TEXT("producer"), Bench->GetClass()->GetName());
					Info->SetBoolField(TEXT("reachable"),
						CanReach(Player, Bench->GetOwner(), Location) || CanReachCollision(Player, Bench->GetOwner()));
					Workbenches.Add(MakeShared<FJsonValueObject>(Info));
				}
			}
			Reply->SetArrayField(TEXT("workbenches"), Workbenches);
			AFGFoliageRemovalSubsystem* Foliage = AFGFoliageRemovalSubsystem::Get(World);
			UHierarchicalInstancedStaticMeshComponent* Component = nullptr;
			int32 Id = INDEX_NONE;
			FVector Location;
			TEnumAsByte<EProximityEffectTypes> Type = PET_None;
			if (Foliage && Foliage->GetClosestFoliage(From, McpInternal::ReflectFloatField(Player, TEXT("mUseDistance")),
				UFGFoliageIdentifier_Pickupable::StaticClass(), Component, Id, Location, Type)
				&& CanReachFoliage(Player, Component, Id, Location))
			{
				Reply->SetObjectField(TEXT("foliage"), Point(Location));
			}
		}
		else if (Kind == TEXT("foliage"))
		{
			AFGFoliagePickup* Proxy = Cast<AFGFoliagePickup>(McpInternal::ReflectObjectField(Player, TEXT("mFoliagePickupProxy")));
			AFGFoliageRemovalSubsystem* Foliage = AFGFoliageRemovalSubsystem::Get(World);
			const FVector From = Eyes(Player);
			const float Reach = McpInternal::ReflectFloatField(Player, TEXT("mUseDistance"));
			const double Now = World->GetTimeSeconds();
			if (!Proxy || !Foliage)
			{
				Result = McpManualError(TEXT("native foliage pickup is unavailable"));
				return;
			}
			if (Reach <= 0.0f || FVector::DistSquared(From, At) > FMath::Square(Reach)) return;
			const float Interval = McpInternal::ReflectFloatField(Proxy, TEXT("mPickupRepeatInterval"), 0.5f);
			if (LastFoliageWorld.Get() == World && Now - LastFoliagePickupTime < Interval)
			{
				Result = McpManualError(TEXT("native foliage pickup interval has not elapsed"));
				return;
			}
			UHierarchicalInstancedStaticMeshComponent* Component = nullptr;
			int32 Id = INDEX_NONE;
			FVector Location;
			TEnumAsByte<EProximityEffectTypes> Type = PET_None;
			if (!Foliage->GetClosestFoliage(At, 75.0f, UFGFoliageIdentifier_Pickupable::StaticClass(), Component, Id, Location, Type)
				|| !CanReachFoliage(Player, Component, Id, Location)) return;
			const FFoliageInstanceStableId StableId = Foliage->GetStableInstanceId(Component, Id);
			if (!StableId)
			{
				Result = McpManualError(TEXT("native foliage instance ID is unavailable; try again"));
				return;
			}
			UFunction* Pickup = Proxy->FindFunction(TEXT("Server_PickUpFoliage"));
			if (!Pickup) return;
			FStructOnScope Params(Pickup);
			FObjectPropertyBase* CharacterParam = FindFProperty<FObjectPropertyBase>(Pickup, TEXT("byCharacter"));
			FStructProperty* IdParam = FindFProperty<FStructProperty>(Pickup, TEXT("StableId"));
			FStructProperty* LocationParam = FindFProperty<FStructProperty>(Pickup, TEXT("instanceLocation"));
			if (!CharacterParam || !IdParam || !LocationParam) return;
			CharacterParam->SetObjectPropertyValue_InContainer(Params.GetStructMemory(), Player);
			IdParam->CopyCompleteValue(IdParam->ContainerPtrToValuePtr<void>(Params.GetStructMemory()), &StableId);
			LocationParam->CopyCompleteValue(LocationParam->ContainerPtrToValuePtr<void>(Params.GetStructMemory()), &Location);
			LastFoliageWorld = World;
			LastFoliagePickupTime = Now;
			Proxy->ProcessEvent(Pickup, Params.GetStructMemory());
			Reply->SetBoolField(TEXT("requested"), true);
		}
		else if (Kind == TEXT("pickup"))
		{
			AFGItemPickup* Pickup = NearActor<AFGItemPickup>(World, At, 100.0);
			if (!Pickup || !CanReach(Player, Pickup, Pickup->GetActorLocation()) || !Pickup->CanBePickedUp(Player)) return;
			const float Seconds = McpInternal::ReflectFloatField(Pickup, TEXT("mTimeToPickUp"));
			if (Seconds > 0.0f)
			{
				// Collectible actors such as slugs start their own collection timer
				// in OnUse. PickUpItem is the immediate post-collection path.
				UObject* Collector = McpInternal::ReflectObjectField(Pickup, TEXT("mCollector"));
				if (Collector && Collector != Player) return;
				if (!Collector)
				{
					UFunction* Use = Pickup->FindFunction(TEXT("OnUse"));
					if (!Use) return;
					FObjectPropertyBase* By = FindFProperty<FObjectPropertyBase>(Use, TEXT("byCharacter"));
					FStructProperty* StateParam = FindFProperty<FStructProperty>(Use, TEXT("state"));
					if (!By || !StateParam) return;
					FUseState State;
					State.SetUseState(UFGUseState_Valid::StaticClass());
					State.UseLocation = Pickup->GetActorLocation();
					FStructOnScope Params(Use);
					By->SetObjectPropertyValue_InContainer(Params.GetStructMemory(), Player);
					StateParam->CopyCompleteValue(StateParam->ContainerPtrToValuePtr<void>(Params.GetStructMemory()), &State);
					Pickup->ProcessEvent(Use, Params.GetStructMemory());
				}
				Reply->SetNumberField(TEXT("collectionSeconds"), Seconds);
			}
			else
			{
				Player->PickUpItem(Pickup);
			}
			Reply->SetBoolField(TEXT("requested"), true);
		}
		else if (Kind == TEXT("crash_site"))
		{
			AFGDropPod* Pod = NearActor<AFGDropPod>(World, At, 200.0);
			if (!Pod || !CanReach(Player, Pod, Pod->GetActorLocation())) return;
			if (!McpInternal::ReflectBoolField(Pod, TEXT("mHasBeenOpened")))
			{
				const FStructProperty* CostField = FindFProperty<FStructProperty>(Pod->GetClass(), TEXT("mUnlockCost"));
				if (!CostField) return;
				const auto& Unlock = *CostField->ContainerPtrToValuePtr<FFGDropPodUnlockCost>(Pod);
				TArray<FItemAmount> Cost;
				if (Unlock.CostType == EFGDropPodUnlockCostType::Item) Cost.Add(Unlock.ItemCost);
				bool bOpened = false;
				if (!Wallet.Resolve(World) || !McpInternal::WithPlayerWallet(World, Player, Wallet, Cost, [&](UFGInventoryComponent*)
				{
					bOpened = Pod->CanPlayerOpen(Player) && Pod->OpenDropPod(Player);
				}) || !bOpened)
				{
					Result = McpManualError(TEXT("crash site power or item requirement is unmet"));
					return;
				}
			}
			UFGInventoryComponent* Loot = Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Pod, TEXT("mInventoryComponent")));
			if (!Loot) return;
			TArray<FInventoryStack> Stacks;
			Loot->GetInventoryStacks(Stacks, false);
			TArray<FInventoryStack> Picked;
			for (FInventoryStack& Stack : Stacks)
			{
				const int32 Moved = Items->AddStack(Stack, true);
				if (Moved <= 0) continue;
				Loot->Remove(Stack.Item.GetItemClass(), Moved);
				Stack.NumItems = Moved;
				Picked.Add(Stack);
			}
			Reply->SetArrayField(TEXT("gathered"), McpInternal::StacksToJson(Picked));
		}
		else
		{
			Result = McpManualError(TEXT("kind must be pickup, foliage, crash_site or survey"));
			return;
		}
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}
