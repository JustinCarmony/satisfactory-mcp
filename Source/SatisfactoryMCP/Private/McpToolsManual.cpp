#include "McpToolsInternal.h"
#include "McpRouteHelpers.h"
#include "McpStartingInventoryState.h"
#include "McpWorker.h"

#include <type_traits>

#include "Buildables/FGBuildable.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "EngineUtils.h"
#include "Equipment/FGResourceMiner.h"
#include "FGCharacterPlayer.h"
#include "FGCrate.h"
#include "FGCrashSiteBaseActor.h"
#include "FGDropPod.h"
#include "FGPowerInfoComponent.h"
#include "FGFoliageIdentifier.h"
#include "FGFoliagePickup.h"
#include "FGFoliageRemovalSubsystem.h"
#include "FGFoliageResourceUserData.h"
#include "FGGameState.h"
#include "FGInventoryComponent.h"
#include "FGItemPickup_Spawnable.h"
#include "FGRecipe.h"
#include "FGRecipeManager.h"
#include "FGResearchManager.h"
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

	struct FManualBody
	{
		AFGCharacterPlayer* Player = nullptr;
		AMcpWorker* Worker = nullptr;

		AActor* Actor() const { return Worker ? static_cast<AActor*>(Worker) : Player; }
		UFGInventoryComponent* Items() const
		{
			return Worker ? Worker->GetItems() : Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Player, TEXT("mInventory")));
		}

		FVector Eyes() const
		{
			if (Worker) return Worker->GetEyes();
			FVector Location;
			FRotator Rotation;
			Player->GetActorEyesViewPoint(Location, Rotation);
			return Location;
		}

		float Reach() const
		{
			return Worker ? Worker->GetUseDistance() : McpInternal::ReflectFloatField(Player, TEXT("mUseDistance"));
		}
	};

	void RecordWorkerDiscovery(UWorld* World, TSubclassOf<UFGItemDescriptor> Item)
	{
		AFGGameState* GameState = World ? World->GetGameState<AFGGameState>() : nullptr;
		if (!GameState || !Item || GameState->IsItemEverPickedUp(Item)) return;

		// The worker already acquired this item through the native world action.
		// Let the game record its normal pickup history and evaluate MAM dependencies.
		GameState->ItemPickedUp(Item);
		if (GameState->IsItemEverPickedUp(Item))
		{
			if (AFGResearchManager* Research = AFGResearchManager::Get(World))
				Research->UpdateUnlockedResearchTrees();
		}
	}

	bool CanReach(const FManualBody& Body, AActor* Target, const FVector& At)
	{
		if (!IsValid(Body.Actor()) || !IsValid(Target)) return false;
		const FVector From = Body.Eyes();
		const float Reach = Body.Reach();
		if (Reach <= 0.0f || FVector::DistSquared(From, At) > FMath::Square(Reach)) return false;
		FHitResult Hit;
		FCollisionQueryParams Trace(SCENE_QUERY_STAT(McpManualUse), true, Body.Actor());
		if (Body.Worker && Body.Player) Trace.AddIgnoredActor(Body.Player);
		return !Body.Actor()->GetWorld()->LineTraceSingleByChannel(Hit, From, At, ECC_Visibility, Trace)
			|| Hit.GetActor() == Target || (Hit.GetActor() && Hit.GetActor() == Target->GetAttachParentActor());
	}

	bool CanReachFoliage(const FManualBody& Body, UHierarchicalInstancedStaticMeshComponent* Component,
		int32 Id, const FVector& Location, bool bCanCutMesh = false)
	{
		if (!IsValid(Component) || Id == INDEX_NONE) return false;
		AActor* Owner = Component->GetOwner();
		const float Reach = Body.Reach();
		if (Reach <= 0.0f || (!bCanCutMesh && FVector::DistSquared(Body.Eyes(), Location) > FMath::Square(Reach))) return false;
		if (CanReach(Body, Owner, Location)) return true;

		// The instance root can be planted below the terrain. Trace to the
		// selected plant's mesh, still within normal use distance.
		const UStaticMesh* Mesh = Component->GetStaticMesh();
		FTransform Transform;
		if (!Mesh || !Component->GetInstanceTransform(Id, Transform, true)) return false;
		const FBox Bounds = Mesh->GetBoundingBox();
		const FVector Center = Bounds.GetCenter();
		if (bCanCutMesh)
		{
			const FVector Eyes = Body.Eyes();
			const FVector LocalEyes = Transform.InverseTransformPosition(Eyes);
			const FVector CutPoint = Transform.TransformPosition(
				FVector(Center.X, Center.Y, FMath::Clamp(LocalEyes.Z, Bounds.Min.Z, Bounds.Max.Z)));
			FHitResult Hit;
			const FCollisionQueryParams Trace(SCENE_QUERY_STAT(McpChainsawReach), true, Body.Actor());
			if (Component->LineTraceComponent(Hit, Eyes, CutPoint, Trace) && Hit.Item == Id
				&& CanReach(Body, Owner, Hit.ImpactPoint)) return true;
		}
		const FVector Top(Center.X, Center.Y, Bounds.Max.Z);
		return CanReach(Body, Owner, Transform.TransformPosition(Center))
			|| CanReach(Body, Owner, Transform.TransformPosition(Top));
	}

	bool CanReachCollision(const FManualBody& Body, AActor* Actor)
	{
		if (!IsValid(Body.Actor()) || !IsValid(Actor)) return false;
		const FVector From = Body.Eyes();
		TArray<UPrimitiveComponent*> Components;
		Actor->GetComponents(Components);
		for (UPrimitiveComponent* Component : Components)
		{
			FVector Surface;
			if (Component->GetClosestPointOnCollision(From, Surface) > 0.0f && CanReach(Body, Actor, Surface))
				return true;
			FHitResult Hit;
			const FCollisionQueryParams Trace(SCENE_QUERY_STAT(McpManualSurface), true, Body.Actor());
			if (Component->LineTraceComponent(Hit, From, Component->Bounds.Origin, Trace)
				&& CanReach(Body, Actor, Hit.ImpactPoint)) return true;
		}
		return false;
	}

	bool CanReachNode(const FManualBody& Body, AFGResourceNode* Node)
	{
		if (!IsValid(Body.Actor()) || !IsValid(Node)) return false;
		const FVector Center = Node->GetActorLocation() + FVector(0, 0, 30.0);
		if (CanReach(Body, Node, Center)) return true;

		// Some placed nodes have a separate world mesh over the buried actor origin.
		const FSoftObjectProperty* MeshField = FindFProperty<FSoftObjectProperty>(Node->GetClass(), TEXT("mMeshActor"));
		AActor* Mesh = MeshField ? Cast<AActor>(MeshField->GetPropertyValue_InContainer(Node).Get()) : nullptr;
		return CanReach(Body, Mesh, Center) || CanReachCollision(Body, Node) || CanReachCollision(Body, Mesh);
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

	enum class EManualJob { Mine, Craft, Pickup };

	struct FManualJob
	{
		TWeakObjectPtr<UWorld> World;
		TWeakObjectPtr<AActor> Body;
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
		int32 Goal = 0;
		bool bInventoryGoal = false;
		float Duration = 0.0f;
		double CycleStarted = 0.0;
		FVector At = FVector::ZeroVector;
	};

	TMap<TWeakObjectPtr<AActor>, FManualJob> ManualJobs;
	TWeakObjectPtr<UWorld> LastFoliageWorld;
	double LastFoliagePickupTime = 0.0;

	bool IsBodyBusy(const FManualBody& Body, UFGWorkBench* Bench)
	{
		return (!Body.Worker && Body.Player &&
			McpInternal::ReflectObjectField(Body.Player->GetActiveResourceMiner(), TEXT("mActiveResourceNode")))
			|| McpInternal::ReflectObjectField(Bench, TEXT("mPlayerWorkingAtBench"));
	}

	void FinishJob(FManualJob& Job, const TCHAR* State, const FString& Reason = {})
	{
		if (UWorld* World = Job.World.Get()) World->GetTimerManager().ClearTimer(Job.Timer);
		if (AMcpWorker* Worker = Cast<AMcpWorker>(Job.Body.Get())) Worker->SetTask({});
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
		bool bComplete = Items->HasEnoughSpaceForStacks(Products);
		if (bComplete)
		{
			for (const FInventoryStack& Stack : Products)
			{
				const int32 Count = Items->AddStack(Stack);
				Added.Emplace(Stack.Item.GetItemClass(), Count);
				if (Count != Stack.NumItems)
				{
					bComplete = false;
					break;
				}
			}
		}
		if (bComplete) return true;
		for (const FItemAmount& Line : Added) Items->Remove(Line.ItemClass, Line.Amount);
		for (const FItemAmount& Line : Cost) Wallet.Credit(FInventoryStack(Line.Amount, Line.ItemClass));
		return false;
	}

	bool WorkerPickup(AFGItemPickup* Pickup, UFGInventoryComponent* Items, FInventoryStack& Picked)
	{
		const FStructProperty* Field = FindFProperty<FStructProperty>(Pickup->GetClass(), TEXT("mPickupItems"));
		if (!Field || McpInternal::ReflectObjectField(Pickup, TEXT("mCollector"))) return false;
		Picked = *Field->ContainerPtrToValuePtr<FInventoryStack>(Pickup);
		if (!Picked.HasItems() || !Items->HasEnoughSpaceForStack(Picked)) return false;
		const int32 Added = Items->AddStack(Picked);
		if (Added != Picked.NumItems)
		{
			if (Added > 0) Items->Remove(Picked.Item.GetItemClass(), Added);
			return false;
		}
		RecordWorkerDiscovery(Pickup->GetWorld(), Picked.Item.GetItemClass());
		Pickup->Multicast_PlayPickupEffect();
		const bool bDestroy = McpInternal::ReflectBoolField(Pickup, TEXT("mDestroyOnPickup"));
		Pickup->ClearPickup();
		if (bDestroy && IsValid(Pickup)) Pickup->Destroy();
		return true;
	}

	void AdvanceJob(FManualJob& Job)
	{
		UWorld* World = Job.World.Get();
		AActor* Target = Job.Target.Get();
		UFGWorkBench* Bench = Job.Bench.Get();
		AMcpWorker* Worker = Cast<AMcpWorker>(Job.Body.Get());
		const FManualBody Body{Worker && World ? McpInternal::LocalCharacter(World) : Cast<AFGCharacterPlayer>(Job.Body.Get()), Worker};
		UFGInventoryComponent* Items = Body.Items();
		if (!World || !Items || !Target || (!Body.Worker && Body.Player != McpInternal::LocalCharacter(World)))
		{
			FinishJob(Job, TEXT("stopped"), TEXT("target or body unavailable"));
			return;
		}
		const double Now = World->GetTimeSeconds();
		const bool bCanReach = Job.Kind == EManualJob::Mine
			? CanReachNode(Body, Cast<AFGResourceNode>(Target))
			: CanReach(Body, Target, Job.At) || CanReachCollision(Body, Target);
		if (!bCanReach || IsBodyBusy(Body, Bench))
		{
			Job.State = TEXT("waiting");
			Job.Reason = TEXT("body must be within reach and free to work");
			Job.CycleStarted = Now;
			return;
		}
		Job.State = TEXT("running");
		Job.Reason.Reset();
		while (Now - Job.CycleStarted >= Job.Duration)
		{
			if (Job.Kind == EManualJob::Mine)
			{
				AFGResourceNode* Node = Cast<AFGResourceNode>(Target);
				if (!Node || !Node->HasAnyResources())
				{
					FinishJob(Job, TEXT("stopped"), TEXT("resource depleted"));
					return;
				}
				const TSubclassOf<UFGItemDescriptor> Item(Node->GetResourceClass().Get());
				AFGResourceDeposit* Deposit = Body.Worker ? Cast<AFGResourceDeposit>(Node) : nullptr;
				const int32 Yield = Deposit ? McpInternal::ReflectIntField(Deposit, TEXT("mMineAmount")) : Node->GetNumResourcesPerExtract();
				if (Item && Job.bInventoryGoal && Items->GetNumItems(Item) >= Job.Goal)
				{
					FinishJob(Job, TEXT("completed"));
					return;
				}
				if (!Item || Yield <= 0 || !Items->HasEnoughSpaceForStack(FInventoryStack(Yield, Item)))
				{
					FinishJob(Job, TEXT("stopped"), TEXT("inventory has no room for the mining yield"));
					return;
				}
				const int32 Before = Items->GetNumItems(Item);
				if (Body.Worker)
				{
					const int32 Extracted = Node->ExtractResource(Yield);
					if (Extracted > 0) Items->AddStack(FInventoryStack(Extracted, Item));
					if (Deposit && !Node->HasAnyResources() && !McpInternal::ReflectBoolField(Deposit, TEXT("mIsEmptied")))
					{
						if (const auto* Empty = FindFProperty<FBoolProperty>(Deposit->GetClass(), TEXT("mIsEmptied")))
							Empty->SetPropertyValue_InContainer(Deposit, true);
						if (UFunction* Depleted = Deposit->FindFunction(TEXT("Multicast_PlayDepletedEffect")))
							Deposit->ProcessEvent(Depleted, nullptr);
					}
				}
				else Node->ExtractResourceAndGiveToPlayer(Body.Player, Yield);
				const int32 Collected = Items->GetNumItems(Item) - Before;
				if (Collected <= 0)
				{
					FinishJob(Job, TEXT("stopped"), TEXT("no resources extracted"));
					return;
				}
				if (Body.Worker) RecordWorkerDiscovery(World, Item);
				Job.Collected += Collected;
				if (Job.Goal > 0 && (Job.bInventoryGoal ? Items->GetNumItems(Item) : Job.Collected) >= Job.Goal)
				{
					++Job.Completed;
					FinishJob(Job, TEXT("completed"));
					return;
				}
			}
			else if (Job.Kind == EManualJob::Craft)
			{
				const TSubclassOf<UFGRecipe> Recipe(Job.Recipe.Get());
				if (!CompleteCraft(World, Bench, Recipe, Items))
				{
					FinishJob(Job, TEXT("stopped"), TEXT("missing ingredients or room for the craft"));
					return;
				}
			}
			else
			{
				FInventoryStack Picked;
				if (!WorkerPickup(CastChecked<AFGItemPickup>(Target), Items, Picked))
				{
					FinishJob(Job, TEXT("stopped"), TEXT("pickup unavailable or inventory full"));
					return;
				}
				Job.Collected = Picked.NumItems;
			}
			Job.CycleStarted += Job.Duration;
			if (++Job.Completed == Job.Count)
			{
				FinishJob(Job, Job.Goal > 0 ? TEXT("stopped") : TEXT("completed"),
					Job.Goal > 0 ? TEXT("cycle limit reached before the requested amount") : TEXT(""));
				return;
			}
		}
	}

	void StartManualJob(FManualJob&& Next, const TCHAR* Task)
	{
		for (auto It = ManualJobs.CreateIterator(); It; ++It)
		{
			if (!It.Key().IsValid() || !It.Value().World.IsValid()) It.RemoveCurrent();
		}
		const TWeakObjectPtr<AActor> Body = Next.Body;
		FManualJob& Job = ManualJobs.Add(Body, MoveTemp(Next));
		if (AMcpWorker* Worker = Cast<AMcpWorker>(Body.Get())) Worker->SetTask(Task);
		FTimerManager* TimerManager = &Job.World->GetTimerManager();
		const auto BoundTimer = MakeShared<FTimerHandle>();
		TimerManager->SetTimer(*BoundTimer, [TimerManager, BoundTimer, JobWorld = Job.World, Body]()
		{
			FManualJob* Current = ManualJobs.Find(Body);
			if (!JobWorld.IsValid() || !Current || Current->World != JobWorld || Current->Timer != *BoundTimer)
			{
				TimerManager->ClearTimer(*BoundTimer);
				return;
			}
			if (!Body.IsValid())
			{
				TimerManager->ClearTimer(*BoundTimer);
				ManualJobs.Remove(Body);
				return;
			}
			AdvanceJob(*Current);
		}, FMath::Min(0.05f, Job.Duration), true);
		Job.Timer = *BoundTimer;
	}

	FMcpToolResult JobReply(const FManualBody& Body, EManualJob Kind)
	{
		const auto Reply = MakeShared<FJsonObject>();
		const FManualJob* Job = ManualJobs.Find(TWeakObjectPtr<AActor>(Body.Actor()));
		const bool bCurrent = Job && Job->Kind == Kind;
		Reply->SetStringField(TEXT("state"), bCurrent ? Job->State : TEXT("idle"));
		if (Body.Worker) Reply->SetStringField(TEXT("worker"), Body.Worker->GetWorkerName());
		if (bCurrent)
		{
			Reply->SetStringField(TEXT("reason"), Job->Reason);
			Reply->SetNumberField(TEXT("requestedCycles"), Job->Count);
			Reply->SetNumberField(TEXT("completedCycles"), Job->Completed);
			Reply->SetNumberField(TEXT("itemsCollected"), Job->Collected);
			Reply->SetNumberField(TEXT("secondsPerCycle"), Job->Duration);
			if (Kind == EManualJob::Craft && Job->Recipe.IsValid())
			{
				Reply->SetStringField(TEXT("recipe"), Job->Recipe->GetName());
			}
		}
		return {false, McpInternal::FinishJson(Reply)};
	}

	FMcpToolResult ManualJob(const TSharedPtr<FJsonObject>& Args, EManualJob Kind)
	{
		FString Action = TEXT("start");
		FString WorkerName;
		if (!McpInternal::ReadWorkerName(Args, WorkerName)) return McpManualError(TEXT("invalid worker name"));
		if ((Args->HasField(TEXT("action")) && !Args->TryGetStringField(TEXT("action"), Action))
			|| (Action != TEXT("start") && Action != TEXT("status") && Action != TEXT("cancel")))
			return McpManualError(TEXT("action must be start, status or cancel"));

		FVector At = FVector::ZeroVector;
		int32 Count = 1;
		int32 Goal = 0;
		bool bInventoryGoal = false;
		const TSharedPtr<FJsonObject>* Until = nullptr;
		if (Action == TEXT("start") && Args->HasField(TEXT("until")))
		{
			if (Kind != EManualJob::Mine || Args->HasField(TEXT("cycles")) || !Args->TryGetObjectField(TEXT("until"), Until))
				return McpManualError(TEXT("until is available for mining and replaces cycles"));
			bInventoryGoal = (*Until)->HasField(TEXT("inventory"));
			if ((bInventoryGoal && (*Until)->HasField(TEXT("count")))
				|| !(*Until)->TryGetNumberField(bInventoryGoal ? TEXT("inventory") : TEXT("count"), Goal)
				|| Goal < 1 || Goal > 10000)
				return McpManualError(TEXT("until requires exactly one count or inventory amount from 1 to 10000"));
			Count = 10000;
		}
		FString Query;
		if (Action == TEXT("start") && (!ReadPoint(Args, At)
			|| (Args->HasField(TEXT("cycles")) && !Args->TryGetNumberField(TEXT("cycles"), Count))
			|| Count < 1 || (Goal == 0 && Count > 1000)
			|| (Kind == EManualJob::Craft && (!Args->TryGetStringField(TEXT("recipe"), Query) || Query.IsEmpty()))))
			return McpManualError(TEXT("start requires x,y,z; provide 1 to 1000 cycles and a recipe for crafting"));

		FMcpToolResult Result = McpManualError(WorkerName.IsEmpty() ? TEXT("no active pioneer") : TEXT("worker unavailable"));
		McpInternal::RunOnGameThread([&]()
		{
			UWorld* World = McpInternal::GetGameWorld();
			if (!World) return;
			AFGCharacterPlayer* Player = McpInternal::LocalCharacter(World);
			AMcpWorker* Worker = McpInternal::FindWorker(World, WorkerName);
			if (!WorkerName.IsEmpty() && !Worker) return;
			const FManualBody Body{Player, Worker};
			if (!Body.Items()) return;
			const auto BodyKey = TWeakObjectPtr<AActor>(Body.Actor());
			FManualJob* Current = ManualJobs.Find(BodyKey);
			if (Action != TEXT("start"))
			{
				if (Action == TEXT("cancel") && Current && Current->Kind == Kind && Current->Timer.IsValid())
					FinishJob(*Current, TEXT("cancelled"));
				Result = JobReply(Body, Kind);
				return;
			}
			if ((Worker && Worker->IsBusy()) || (Current && Current->Timer.IsValid()))
			{
				Result = McpManualError(TEXT("a hand mining or crafting job is already active for this body"));
				return;
			}
			FManualJob Next;
			Next.World = World;
			Next.Body = Body.Actor();
			Next.Kind = Kind;
			Next.At = At;
			Next.Count = Count;
			Next.Goal = Goal;
			Next.bInventoryGoal = bInventoryGoal;
			Next.State = TEXT("running");
			Next.CycleStarted = World->GetTimeSeconds();
			if (Kind == EManualJob::Mine)
			{
				AFGResourceNode* Node = NearActor<AFGResourceNode>(World, At);
				if (!Node || !Node->HasAnyResources() || !CanReachNode(Body, Node))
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
						bool bReserved = false;
						for (const auto& Entry : ManualJobs)
						{
							if (Entry.Value.Timer.IsValid() && Entry.Value.Bench.Get() == Bench)
							{
								bReserved = true;
								break;
							}
						}
						if (bReserved || Distance > Best || (!CanReach(Body, Owner, Location) && !CanReachCollision(Body, Owner))) continue;
						TArray<TSubclassOf<UFGRecipe>> Recipes;
						Manager->GetAvailableRecipesForProducer(Bench->GetClass(), Recipes);
						TSubclassOf<UFGRecipe> BestRecipe = nullptr;
						int BestScore = -1;
						for (const auto Recipe : Recipes)
						{
							if (!Recipe || !Manager->IsRecipeAvailable(Recipe)) continue;
							const UFGRecipe* Default = Recipe->GetDefaultObject<UFGRecipe>();
							if (!Default) continue;
							const FString RClassName = Recipe->GetName();
							const FString RDispName = Default->GetDisplayName().ToString();
							const bool bExactClass = RClassName.Equals(Query, ESearchCase::IgnoreCase);
							const bool bExactName = RDispName.Equals(Query, ESearchCase::IgnoreCase);
							if (!bExactClass && !bExactName) continue;
							McpRouteHelpers::FRecipeCandidate Cand;
							Cand.bExactClass = bExactClass;
							Cand.bExactName = bExactName;
							Cand.bUnlocked = true;
							Cand.bStandard = !RClassName.Contains(TEXT("Alternate"), ESearchCase::IgnoreCase);
							Cand.bCanProduce = Bench->CanProduce(Recipe, Body.Items());
							Cand.NameLength = RClassName.Len();
							const int Score = McpRouteHelpers::ScoreRecipeCandidate(Cand);
							if (Score > BestScore)
							{
								BestScore = Score;
								BestRecipe = Recipe;
							}
						}
						if (BestRecipe)
						{
							Best = Distance;
							Next.Target = Owner;
							Next.Bench = Bench;
							Next.At = Location;
							Next.Recipe = BestRecipe.Get();
							const float Speed = McpInternal::ReflectFloatField(Bench, TEXT("mManufacturingSpeed"));
							Next.Duration = Speed > 0.0f ? UFGRecipe::GetManualManufacturingDuration(BestRecipe) / Speed : 0.0f;
						}
					}
				}
				if (!Next.Bench.IsValid())
				{
					Result = McpManualError(TEXT("no reachable bench that can make this unlocked recipe"));
					return;
				}
			}
			if (!FMath::IsFinite(Next.Duration) || Next.Duration <= 0.0f || IsBodyBusy(Body, Next.Bench.Get()))
			{
				Result = McpManualError(TEXT("native cycle duration unavailable or body already working"));
				return;
			}
			StartManualJob(MoveTemp(Next), Kind == EManualJob::Mine ? TEXT("Mining") : TEXT("Crafting"));
			Result = JobReply(Body, Kind);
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

static FMcpToolResult GatherOne(const TSharedPtr<FJsonObject>& Args, bool bFromArea)
{
	FVector At;
	FString Kind = TEXT("pickup");
	FString Action = TEXT("start");
	if ((Args->HasField(TEXT("action")) && !Args->TryGetStringField(TEXT("action"), Action))
		|| (Action != TEXT("start") && Action != TEXT("status") && Action != TEXT("cancel")))
		return McpManualError(TEXT("action must be start, status or cancel"));
	if (Args->HasField(TEXT("kind")) && !Args->TryGetStringField(TEXT("kind"), Kind))
		return McpManualError(TEXT("kind must be pickup, foliage, crash_site or survey"));
	if (Action == TEXT("start") && Kind != TEXT("survey") && !ReadPoint(Args, At)) return McpManualError(TEXT("x,y,z in meters required"));

	McpInternal::FWallet Wallet;
	if (!Wallet.Read(Args)) return McpManualError(TEXT("invalid charge_from, worker or storage coordinates"));
	if (Action != TEXT("start") && (Wallet.WorkerName.IsEmpty() || Kind != TEXT("pickup")))
		return McpManualError(TEXT("status and cancel are available for timed worker pickups"));

	FMcpToolResult Result = McpManualError(TEXT("no eligible item within reach"));
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGCharacterPlayer* Player = World ? McpInternal::LocalCharacter(World) : nullptr;
		if (!World) return;
		AMcpWorker* Worker = McpInternal::FindWorker(World, Wallet.WorkerName);
		if (!Wallet.WorkerName.IsEmpty() && !Worker)
		{
			Result = McpManualError(TEXT("worker unavailable"));
			return;
		}
		const FManualBody Body{Player, Worker};
		UFGInventoryComponent* Items = Body.Items();
		if (!Items) return;
		if (Action != TEXT("start"))
		{
			FManualJob* Job = ManualJobs.Find(TWeakObjectPtr<AActor>(Body.Actor()));
			if (Action == TEXT("cancel") && Job && Job->Kind == EManualJob::Pickup && Job->Timer.IsValid())
				FinishJob(*Job, TEXT("cancelled"));
			Result = JobReply(Body, EManualJob::Pickup);
			return;
		}
		if (!bFromArea && Worker && Worker->IsBusy() && Kind != TEXT("survey"))
		{
			Result = McpManualError(TEXT("worker already has an active job"));
			return;
		}
		const auto Reply = MakeShared<FJsonObject>();
		if (Worker) Reply->SetStringField(TEXT("worker"), Worker->GetWorkerName());
		if (Kind == TEXT("survey"))
		{
			const FVector From = Body.Eyes();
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
			if (AFGItemPickup* Pickup = NearActor<AFGItemPickup>(World, From, Body.Reach()))
				Reply->SetObjectField(TEXT("pickup"), Point(Pickup->GetActorLocation()));
			if (AFGDropPod* DropPod = NearActor<AFGDropPod>(World, From, 2500.0))
			{
				auto PodJson = Point(DropPod->GetActorLocation());
				PodJson->SetBoolField(TEXT("opened"), McpInternal::ReflectBoolField(DropPod, TEXT("mHasBeenOpened"), false));
				PodJson->SetBoolField(TEXT("looted"), McpInternal::ReflectBoolField(DropPod, TEXT("mHasBeenLooted"), false));
				if (const FStructProperty* CostProp = FindFProperty<FStructProperty>(DropPod->GetClass(), TEXT("mUnlockCost")))
				{
					const void* CostPtr = CostProp->ContainerPtrToValuePtr<void>(DropPod);
					uint8 CostTypeByte = 0;
					if (const FEnumProperty* TypeEP = FindFProperty<FEnumProperty>(CostProp->Struct, TEXT("CostType")))
					{
						if (const FNumericProperty* UP = TypeEP->GetUnderlyingProperty())
							CostTypeByte = static_cast<uint8>(UP->GetUnsignedIntPropertyValue(TypeEP->ContainerPtrToValuePtr<void>(CostPtr)));
					}
					else if (const FByteProperty* TypeBP = FindFProperty<FByteProperty>(CostProp->Struct, TEXT("CostType")))
					{
						CostTypeByte = TypeBP->GetPropertyValue_InContainer(CostPtr);
					}
					const auto CostType = static_cast<EFGDropPodUnlockCostType>(CostTypeByte);
					PodJson->SetStringField(TEXT("costType"),
						CostType == EFGDropPodUnlockCostType::Item ? TEXT("item")
						: CostType == EFGDropPodUnlockCostType::Power ? TEXT("power") : TEXT("none"));
					if (CostType == EFGDropPodUnlockCostType::Item)
					{
						if (const FStructProperty* ItemProp = FindFProperty<FStructProperty>(CostProp->Struct, TEXT("ItemCost")))
						{
							const void* ItemPtr = ItemProp->ContainerPtrToValuePtr<void>(CostPtr);
							const FObjectPropertyBase* ClsProp = FindFProperty<FObjectPropertyBase>(ItemProp->Struct, TEXT("ItemClass"));
							const FIntProperty* AmtProp = FindFProperty<FIntProperty>(ItemProp->Struct, TEXT("Amount"));
							UClass* IC = ClsProp ? Cast<UClass>(ClsProp->GetObjectPropertyValue_InContainer(ItemPtr)) : nullptr;
							const int32 Amt = AmtProp ? AmtProp->GetPropertyValue_InContainer(ItemPtr) : 0;
							if (IC && Amt > 0)
							{
								auto CostObj = MakeShared<FJsonObject>();
								CostObj->SetStringField(TEXT("item"), McpInternal::ItemName(IC));
								CostObj->SetStringField(TEXT("class"), IC->GetName());
								CostObj->SetNumberField(TEXT("count"), Amt);
								PodJson->SetObjectField(TEXT("itemCost"), CostObj);
							}
						}
					}
					else if (CostType == EFGDropPodUnlockCostType::Power)
					{
						const FFloatProperty* PowProp = FindFProperty<FFloatProperty>(CostProp->Struct, TEXT("PowerConsumption"));
						PodJson->SetNumberField(TEXT("powerMW"), PowProp ? PowProp->GetPropertyValue_InContainer(CostPtr) : 0.0f);
						auto* PowerInfo = Cast<UFGPowerInfoComponent>(McpInternal::ReflectObjectField(DropPod, TEXT("mPowerInfoComponent")));
						PodJson->SetBoolField(TEXT("hasPower"), PowerInfo ? McpInternal::ReflectBoolField(PowerInfo, TEXT("mHasPower"), false) : false);
					}
				}
				Reply->SetObjectField(TEXT("crashSite"), PodJson);
			}
			TArray<TSharedPtr<FJsonValue>> DebrisArr;
			for (TActorIterator<AFGCrashSiteBaseActor> It(World); It; ++It)
			{
				if (!IsValid(*It) || McpInternal::ReflectBoolField(*It, TEXT("mIsDismantled"), false)) continue;
				if (AFGDropPod* PodActor = Cast<AFGDropPod>(*It))
				{
					if (!McpInternal::ReflectBoolField(PodActor, TEXT("mHasBeenOpened"), false) || !PodActor->HasBeenLooted()) continue;
				}
				if (FVector::DistSquared(It->GetActorLocation(), From) > FMath::Square(2500.0)) continue;
				bool bCanDismantle = false;
				if (UFunction* CanFn = It->FindFunction(TEXT("CanDismantle"))) It->ProcessEvent(CanFn, &bCanDismantle);
				if (!bCanDismantle) continue;
				auto DJ = Point(It->GetActorLocation());
				DJ->SetStringField(TEXT("class"), It->GetClass()->GetName());
				DebrisArr.Add(MakeShared<FJsonValueObject>(DJ));
			}
			Reply->SetArrayField(TEXT("crashDebris"), DebrisArr);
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
						CanReach(Body, Bench->GetOwner(), Location) || CanReachCollision(Body, Bench->GetOwner()));
					Workbenches.Add(MakeShared<FJsonValueObject>(Info));
				}
			}
			Reply->SetArrayField(TEXT("workbenches"), Workbenches);
			AFGFoliageRemovalSubsystem* Foliage = AFGFoliageRemovalSubsystem::Get(World);
			UHierarchicalInstancedStaticMeshComponent* Component = nullptr;
			int32 Id = INDEX_NONE;
			FVector Location;
			TEnumAsByte<EProximityEffectTypes> Type = PET_None;
			if (Foliage && Foliage->GetClosestFoliage(From, Body.Reach(),
				UFGFoliageIdentifier_Pickupable::StaticClass(), Component, Id, Location, Type)
				&& CanReachFoliage(Body, Component, Id, Location))
			{
				Reply->SetObjectField(TEXT("foliage"), Point(Location));
			}
		}
		else if (Kind == TEXT("foliage") || Kind == TEXT("chainsaw"))
		{
			const bool bChainsaw = Kind == TEXT("chainsaw");
			if (bChainsaw && (!Worker || !bFromArea))
			{
				Result = McpManualError(TEXT("chainsaw requires a timed area job and a named worker"));
				return;
			}
			AFGFoliagePickup* Proxy = Cast<AFGFoliagePickup>(McpInternal::ReflectObjectField(Player, TEXT("mFoliagePickupProxy")));
			AFGFoliageRemovalSubsystem* Foliage = AFGFoliageRemovalSubsystem::Get(World);
			const FVector From = Body.Eyes();
			const float Reach = Body.Reach();
			const double Now = World->GetTimeSeconds();
			if ((!Proxy && !Worker) || !Foliage)
			{
				Result = McpManualError(TEXT("native foliage pickup is unavailable"));
				return;
			}
			if (Reach <= 0.0f || (!bChainsaw && FVector::DistSquared(From, At) > FMath::Square(Reach))) return;
			const float Interval = McpInternal::ReflectFloatField(Proxy, TEXT("mPickupRepeatInterval"), 0.5f);
			if (Worker ? !Worker->CanHarvestFoliage(Now, Interval)
				: LastFoliageWorld.Get() == World && Now - LastFoliagePickupTime < Interval)
			{
				Result = McpManualError(TEXT("native foliage pickup interval has not elapsed"));
				return;
			}
			UHierarchicalInstancedStaticMeshComponent* Component = nullptr;
			int32 Id = INDEX_NONE;
			FVector Location;
			TEnumAsByte<EProximityEffectTypes> Type = PET_None;
			UClass* Identifier = bChainsaw ? UFGFoliageIdentifier_Chainsawable::StaticClass()
				: UFGFoliageIdentifier_Pickupable::StaticClass();
			bool bFound = Foliage->GetClosestFoliage(At, bChainsaw ? 25.0f : 75.0f, Identifier, Component, Id, Location, Type);
			if (bChainsaw && !bFound)
			{
				bFound = Foliage->GetClosestFoliage(At, 25.0f, UFGFoliageIdentifier_Pickupable::StaticClass(),
					Component, Id, Location, Type);
			}
			if (!bFound || !CanReachFoliage(Body, Component, Id, Location, bChainsaw)) return;
			if (Worker)
			{
				UStaticMesh* Mesh = Component->GetStaticMesh();
				if (!Mesh) return;
				const auto* Data = Cast<UFGFoliageResourceUserData>(
					Mesh->GetAssetUserDataOfClass(UFGFoliageResourceUserData::StaticClass()));
				const auto* Drops = Data ? FindFProperty<FArrayProperty>(Data->GetClass(), TEXT("mPickupItems")) : nullptr;
				if (!Drops) return;
				const auto& Table = *Drops->ContainerPtrToValuePtr<TArray<FItemDropWithChance>>(Data);
				TArray<FInventoryStack> Stacks;
				FRandomStream Random(GetTypeHash(Location));
				for (const FItemDropWithChance& Line : Table)
				{
					if (!Line.Drop.ItemClass || !Line.ShouldDrop(Random.GetUnsignedInt())) continue;
					const int32 Count = Line.Drop.GetRandomItemAmount(Random.GetUnsignedInt());
					if (Count > 0) Stacks.Emplace(Count, Line.Drop.ItemClass);
				}
				if (!Items->HasEnoughSpaceForStacks(Stacks))
				{
					Result = McpManualError(TEXT("worker inventory has no room for the foliage drops"));
					return;
				}
				TSubclassOf<UFGItemDescriptor> Fuel;
				if (bChainsaw)
				{
					TArray<FString> Matches;
					const auto Chainsaw = McpInternal::FindItemDescriptor(TEXT("Chainsaw"), Matches);
					Fuel = McpInternal::FindItemDescriptor(TEXT("Solid Biofuel"), Matches);
					if (!Chainsaw || !Fuel || Items->GetNumItems(Chainsaw) < 1 || Items->GetNumItems(Fuel) < 1)
					{
						Result = McpManualError(TEXT("the named worker needs a crafted Chainsaw and one Solid Biofuel per cut"));
						return;
					}
					const int32 Before = Items->GetNumItems(Fuel);
					Items->Remove(Fuel, 1);
					if (Items->GetNumItems(Fuel) != Before - 1)
					{
						Result = McpManualError(TEXT("unable to pay the worker's Solid Biofuel cost"));
						return;
					}
				}
				if (!Foliage->RemoveFoliageInstance(Component, Id))
				{
					if (Fuel) Items->AddStack(FInventoryStack(1, Fuel));
					return;
				}
				Worker->RecordFoliageHarvest(Now);
				for (const FInventoryStack& Stack : Stacks)
				{
					if (Items->AddStack(Stack) > 0) RecordWorkerDiscovery(World, Stack.Item.GetItemClass());
				}
				Reply->SetArrayField(TEXT("gathered"), McpInternal::StacksToJson(Stacks));
				if (Fuel) Reply->SetNumberField(TEXT("solidBiofuelUsed"), 1);
				Result = {false, McpInternal::FinishJson(Reply)};
				return;
			}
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
			if (!Pickup || !CanReach(Body, Pickup, Pickup->GetActorLocation())) return;
			const float Seconds = McpInternal::ReflectFloatField(Pickup, TEXT("mTimeToPickUp"));
			if (Worker)
			{
				if (McpInternal::ReflectObjectField(Pickup, TEXT("mCollector"))) return;
				const FStructProperty* Field = FindFProperty<FStructProperty>(Pickup->GetClass(), TEXT("mPickupItems"));
				if (!Field || !Field->ContainerPtrToValuePtr<FInventoryStack>(Pickup)->HasItems()) return;
				if (Seconds > 0.0f)
				{
					FManualJob Next;
					Next.World = World;
					Next.Body = Worker;
					Next.Target = Pickup;
					Next.Kind = EManualJob::Pickup;
					Next.Count = 1;
					Next.State = TEXT("running");
					Next.At = Pickup->GetActorLocation();
					Next.Duration = Seconds;
					Next.CycleStarted = World->GetTimeSeconds();
					StartManualJob(MoveTemp(Next), TEXT("Collecting"));
					Result = JobReply(Body, EManualJob::Pickup);
					return;
				}
				FInventoryStack Picked;
				if (!WorkerPickup(Pickup, Items, Picked)) return;
				Reply->SetArrayField(TEXT("gathered"), McpInternal::StacksToJson({Picked}));
				Reply->SetStringField(TEXT("state"), TEXT("completed"));
				Result = {false, McpInternal::FinishJson(Reply)};
				return;
			}
			if (!Pickup->CanBePickedUp(Player)) return;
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
			AFGDropPod* Pod = NearActor<AFGDropPod>(World, At, 300.0);
			if (!Pod || (!CanReach(Body, Pod, Pod->GetActorLocation()) && !CanReachCollision(Body, Pod))) return;
			if (!McpInternal::ReflectBoolField(Pod, TEXT("mHasBeenOpened")))
			{
				const FStructProperty* CostField = FindFProperty<FStructProperty>(Pod->GetClass(), TEXT("mUnlockCost"));
				if (!CostField || !Player) return;
				const void* CostPtr = CostField->ContainerPtrToValuePtr<void>(Pod);

				uint8 CostTypeByte = 0;
				if (const FEnumProperty* TypeEP = FindFProperty<FEnumProperty>(CostField->Struct, TEXT("CostType")))
				{
					if (const FNumericProperty* UP = TypeEP->GetUnderlyingProperty())
						CostTypeByte = static_cast<uint8>(UP->GetUnsignedIntPropertyValue(TypeEP->ContainerPtrToValuePtr<void>(CostPtr)));
				}
				else if (const FByteProperty* TypeBP = FindFProperty<FByteProperty>(CostField->Struct, TEXT("CostType")))
				{
					CostTypeByte = TypeBP->GetPropertyValue_InContainer(CostPtr);
				}
				const auto CostType = static_cast<EFGDropPodUnlockCostType>(CostTypeByte);

				TArray<FItemAmount> Cost;
				if (CostType == EFGDropPodUnlockCostType::Item)
				{
					if (const FStructProperty* ItemProp = FindFProperty<FStructProperty>(CostField->Struct, TEXT("ItemCost")))
					{
						const void* ItemPtr = ItemProp->ContainerPtrToValuePtr<void>(CostPtr);
						const FObjectPropertyBase* ClsProp = FindFProperty<FObjectPropertyBase>(ItemProp->Struct, TEXT("ItemClass"));
						const FIntProperty* AmtProp = FindFProperty<FIntProperty>(ItemProp->Struct, TEXT("Amount"));
						UClass* IC = ClsProp ? Cast<UClass>(ClsProp->GetObjectPropertyValue_InContainer(ItemPtr)) : nullptr;
						const int32 Amt = AmtProp ? AmtProp->GetPropertyValue_InContainer(ItemPtr) : 0;
						if (IC && Amt > 0) Cost.Emplace(IC, Amt);
					}
				}

				if (!Wallet.Resolve(World))
				{
					Result = McpManualError(TEXT("crash site payment wallet unavailable"));
					return;
				}
				if (CostType == EFGDropPodUnlockCostType::Item && !Cost.IsEmpty() && !Wallet.CanPay(Cost))
				{
					Result = McpManualError(FString::Printf(
						TEXT("crash site requires %d %s; selected wallet (%s) has %d"),
						Cost[0].Amount, *McpInternal::ItemName(Cost[0].ItemClass), *Wallet.Mode, Wallet.Count(Cost[0].ItemClass)));
					return;
				}
				if (CostType == EFGDropPodUnlockCostType::Power)
				{
					const FFloatProperty* PowProp = FindFProperty<FFloatProperty>(CostField->Struct, TEXT("PowerConsumption"));
					const float ReqMW = PowProp ? PowProp->GetPropertyValue_InContainer(CostPtr) : 0.0f;
					auto* PowerInfo = Cast<UFGPowerInfoComponent>(McpInternal::ReflectObjectField(Pod, TEXT("mPowerInfoComponent")));
					if (!PowerInfo || !McpInternal::ReflectBoolField(PowerInfo, TEXT("mHasPower"), false))
					{
						Result = McpManualError(FString::Printf(
							TEXT("crash site requires %.1f MW of connected power before opening; wire a powered pole/generator to the pod first"), ReqMW));
						return;
					}
				}

				bool bOpened = false;
				// Always invoke the game's real CanPlayerOpen + OpenDropPod path.
				// For item costs paid from worker/storage/depot/player, pass an isolated
				// temporary inventory buffer bound only for this synchronous call so the
				// pioneer's own inventory is untouched when a worker or storage wallet pays.
				if (CostType == EFGDropPodUnlockCostType::Item && !Cost.IsEmpty())
				{
					const FObjectPropertyBase* InvField = FindFProperty<FObjectPropertyBase>(Player->GetClass(), TEXT("mInventory"));
					if (!InvField)
					{
						Result = McpManualError(TEXT("pioneer inventory field unavailable"));
						return;
					}
					const bool bRan = McpInternal::WithWalletInventory(World, Wallet, Cost, [&](UFGInventoryComponent* Payment)
					{
						UObject* Original = InvField->GetObjectPropertyValue_InContainer(Player);
						InvField->SetObjectPropertyValue_InContainer(Player, Payment);
						bOpened = Pod->CanPlayerOpen(Player) && Pod->OpenDropPod(Player);
						InvField->SetObjectPropertyValue_InContainer(Player, Original);
					}, Player);
					if (!bRan) bOpened = false;
				}
				else
				{
					bOpened = Pod->CanPlayerOpen(Player) && Pod->OpenDropPod(Player);
				}

				if (!bOpened)
				{
					Result = McpManualError(TEXT("crash site power or item requirement is unmet"));
					return;
				}
				if (!Cost.IsEmpty())
				{
					Reply->SetArrayField(TEXT("paid"), McpInternal::AmountsToJson(Cost));
					Reply->SetStringField(TEXT("chargedFrom"), Wallet.Mode);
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
				if (Worker) RecordWorkerDiscovery(World, Stack.Item.GetItemClass());
				Stack.NumItems = Moved;
				Picked.Add(Stack);
			}
			Reply->SetArrayField(TEXT("gathered"), McpInternal::StacksToJson(Picked));
		}
		else if (Kind == TEXT("crash_debris"))
		{
			AFGCrashSiteBaseActor* Debris = nullptr;
			double BestDist = FMath::Square(400.0);
			for (TActorIterator<AFGCrashSiteBaseActor> It(World); It; ++It)
			{
				if (!IsValid(*It) || McpInternal::ReflectBoolField(*It, TEXT("mIsDismantled"), false)) continue;
				if (AFGDropPod* PodActor = Cast<AFGDropPod>(*It))
				{
					if (!McpInternal::ReflectBoolField(PodActor, TEXT("mHasBeenOpened"), false) || !PodActor->HasBeenLooted()) continue;
				}
				bool bCanDismantle = false;
				if (UFunction* CanFn = It->FindFunction(TEXT("CanDismantle"))) It->ProcessEvent(CanFn, &bCanDismantle);
				if (!bCanDismantle) continue;
				const double Dist = FVector::DistSquared(It->GetActorLocation(), At);
				if (Dist >= BestDist) continue;
				BestDist = Dist;
				Debris = *It;
			}
			if (!Debris)
			{
				Result = McpManualError(TEXT("no dismantlable crash site debris near coordinates"));
				return;
			}
			if (FVector::DistSquared(Body.Eyes(), Debris->GetActorLocation()) > FMath::Square(2500.0))
			{
				Result = McpManualError(TEXT("crash site debris is too far from body (move within 25 m)"));
				return;
			}
			if (!Wallet.Resolve(World))
			{
				Result = McpManualError(TEXT("refund destination unavailable"));
				return;
			}
			TArray<FInventoryStack> Refunded, Overflow;
			FString Error;
			if (!McpInternal::DismantleActorWithRefund(World, Debris, Wallet, Refunded, Overflow, Error))
			{
				Result = McpManualError(Error.IsEmpty() ? TEXT("failed to dismantle crash debris") : Error);
				return;
			}
			Reply->SetStringField(TEXT("dismantled"), Debris->GetClass()->GetName());
			Reply->SetArrayField(TEXT("gathered"), McpInternal::StacksToJson(Refunded));
			Reply->SetArrayField(TEXT("overflow"), McpInternal::StacksToJson(Overflow));
		}
		else
		{
			Result = McpManualError(TEXT("kind must be pickup, foliage, crash_site, crash_debris or survey"));
			return;
		}
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolGather(const TSharedPtr<FJsonObject>& Args)
{
	return GatherOne(Args, false);
}

namespace McpGatherArea
{
	struct FAreaJob
	{
		TWeakObjectPtr<UWorld> World;
		TWeakObjectPtr<AActor> Body;
		TSet<TWeakObjectPtr<AActor>> Seen;
		FVector At = FVector::ZeroVector;
		double RadiusCm = 0.0;
		double NextAction = 0.0;
		TSharedPtr<FJsonObject> Payment;
		TSet<FString> Kinds;
		TMap<FString, int32> Totals;
		TMap<FString, int32> PendingBefore;
		FString State = TEXT("running");
		FString Error;
		FTimerHandle Timer;
		bool bPickupInProgress = false;
		double PickupWaitingSince = -1.0;
		FVector SawTarget = FVector::ZeroVector;
		double SawReadyAt = 0.0;
		int32 FoliageCut = 0;
	};

	TMap<TWeakObjectPtr<AActor>, FAreaJob> AreaJobs;

	void Finish(FAreaJob& Job, const TCHAR* State, const FString& Error = {})
	{
		if (auto* World = Job.World.Get()) World->GetTimerManager().ClearTimer(Job.Timer);
		if (auto* Worker = Cast<AMcpWorker>(Job.Body.Get()))
		{
			Worker->SetAreaGathering(false);
			Worker->SetTask({});
		}
		Job.State = State;
		Job.Error = Error;
	}

	FMcpToolResult Describe(const FAreaJob* Job)
	{
		auto Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("state"), Job ? Job->State : TEXT("idle"));
		if (Job)
		{
			TArray<TSharedPtr<FJsonValue>> Rows;
			for (const auto& Entry : Job->Totals)
			{
				auto Row = MakeShared<FJsonObject>();
				Row->SetStringField(TEXT("item"), Entry.Key);
				Row->SetNumberField(TEXT("count"), Entry.Value);
				Rows.Add(MakeShared<FJsonValueObject>(Row));
			}
			Reply->SetArrayField(TEXT("gathered"), Rows);
			Reply->SetStringField(TEXT("reason"), Job->Error);
			if (Job->Kinds.Contains(TEXT("chainsaw"))) Reply->SetNumberField(TEXT("foliageCut"), Job->FoliageCut);
		}
		return {false, McpInternal::FinishJson(Reply)};
	}

	TMap<FString, int32> Contents(UFGInventoryComponent* Inventory)
	{
		TArray<FInventoryStack> Stacks;
		Inventory->GetInventoryStacks(Stacks, false);
		TMap<FString, int32> Counts;
		for (const auto& Stack : Stacks) Counts.FindOrAdd(McpInternal::ItemName(Stack.Item.GetItemClass())) += Stack.NumItems;
		return Counts;
	}

	void Record(FAreaJob& Job, const TMap<FString, int32>& Before, UFGInventoryComponent* Items)
	{
		for (const auto& Entry : Contents(Items))
		{
			const int32 Added = Entry.Value - Before.FindRef(Entry.Key);
			if (Added > 0) Job.Totals.FindOrAdd(Entry.Key) += Added;
		}
	}

	template<typename T>
	T* FindTarget(FAreaJob& Job, const FManualBody& Body)
	{
		T* Best = nullptr;
		double BestDistance = TNumericLimits<double>::Max();
		for (TActorIterator<T> It(Job.World.Get()); It; ++It)
		{
			const FVector At = It->GetActorLocation();
			if (Job.Seen.Contains(TWeakObjectPtr<AActor>(*It)) || FVector::DistSquared(Job.At, At) > FMath::Square(Job.RadiusCm)) continue;
			const double Distance = FVector::DistSquared(Body.Eyes(), At);
			if (Distance >= BestDistance) continue;
			if constexpr (std::is_same_v<T, AFGDropPod>)
			{
				if (!CanReach(Body, *It, At) && !CanReachCollision(Body, *It)) continue;
			}
			else if constexpr (std::is_same_v<T, AFGCrashSiteBaseActor>)
			{
				if (McpInternal::ReflectBoolField(*It, TEXT("mIsDismantled"), false)) continue;
				if (AFGDropPod* PodActor = Cast<AFGDropPod>(*It))
				{
					if (!McpInternal::ReflectBoolField(PodActor, TEXT("mHasBeenOpened"), false) || !PodActor->HasBeenLooted()) continue;
				}
				bool bCanDismantle = false;
				if (UFunction* CanFn = It->FindFunction(TEXT("CanDismantle"))) It->ProcessEvent(CanFn, &bCanDismantle);
				if (!bCanDismantle || Distance > FMath::Square(2500.0)) continue;
			}
			else
			{
				if (!CanReach(Body, *It, At)) continue;
			}
			if constexpr (std::is_same_v<T, AFGItemPickup>)
			{
				const auto* Field = FindFProperty<FStructProperty>(It->GetClass(), TEXT("mPickupItems"));
				if (!Field || !Field->template ContainerPtrToValuePtr<FInventoryStack>(*It)->HasItems()) continue;
			}
			Best = *It;
			BestDistance = Distance;
		}
		return Best;
	}

	bool FindPlant(const FAreaJob& Job, const FManualBody& Body, FVector& At,
		bool bChainsaw = false, bool bCheckShrubs = false)
	{
		auto* Foliage = AFGFoliageRemovalSubsystem::Get(Job.World.Get());
		if (!Foliage) return false;
		const FVector EyesAt = Body.Eyes();
		const double Spacing = bChainsaw ? 130.0 : 65.0;
		const int32 Steps = FMath::Clamp(FMath::CeilToInt(Body.Reach() / Spacing), 1, 9);
		UClass* Identifier = bChainsaw && !bCheckShrubs ? UFGFoliageIdentifier_Chainsawable::StaticClass()
			: UFGFoliageIdentifier_Pickupable::StaticClass();
		for (int32 Depth = 0; Depth <= (bChainsaw ? 4 : 0); ++Depth)
		{
			for (int32 X = -Steps; X <= Steps; ++X)
			{
				for (int32 Y = -Steps; Y <= Steps; ++Y)
				{
					const FVector Probe = EyesAt + FVector(X * Spacing, Y * Spacing, -150.0 - 200.0 * Depth);
					if (FVector::Dist2D(Job.At, Probe) > Job.RadiusCm + 100.0) continue;
					UHierarchicalInstancedStaticMeshComponent* Component = nullptr;
					int32 Id = INDEX_NONE;
					TEnumAsByte<EProximityEffectTypes> Type = PET_None;
					if (!Foliage->GetClosestFoliage(Probe, 125.0f, Identifier, Component, Id, At, Type)) continue;
					const double Distance = bChainsaw ? FVector::DistSquared2D(Job.At, At) : FVector::DistSquared(Job.At, At);
					if (Distance <= FMath::Square(Job.RadiusCm) && CanReachFoliage(Body, Component, Id, At, bChainsaw)) return true;
				}
			}
		}
		return false;
	}

	void Advance(FAreaJob& Job)
	{
		UWorld* World = Job.World.Get();
		if (!World) return;
		auto* Player = McpInternal::LocalCharacter(World);
		auto* Worker = Cast<AMcpWorker>(Job.Body.Get());
		const FManualBody Body{Player, Worker};
		if (!Body.Actor() || Body.Actor() != Job.Body.Get() || !Body.Items())
		{
			Finish(Job, TEXT("stopped"), TEXT("gathering body unavailable"));
			return;
		}
		const double Now = World->GetTimeSeconds();
		if (Now < Job.NextAction) return;
		if (Job.bPickupInProgress)
		{
			FManualJob* Pickup = ManualJobs.Find(Job.Body);
			if (Worker && Pickup && Pickup->Kind == EManualJob::Pickup)
			{
				if (Pickup->Timer.IsValid())
				{
					if (Pickup->State != TEXT("waiting"))
					{
						Job.PickupWaitingSince = -1.0;
						return;
					}
					if (Job.PickupWaitingSince < 0.0) Job.PickupWaitingSince = Now;
					if (Now - Job.PickupWaitingSince < 5.0) return;
					FinishJob(*Pickup, TEXT("stopped"), TEXT("timed pickup lost reach"));
				}
				if (Pickup->State != TEXT("completed"))
				{
					Finish(Job, TEXT("stopped"), Pickup->Reason);
					return;
				}
			}
			Job.PickupWaitingSince = -1.0;
			Job.bPickupInProgress = false;
			Record(Job, Job.PendingBefore, Body.Items());
			Job.PendingBefore.Reset();
		}

		FVector At;
		FString Kind;
		AActor* Target = Job.Kinds.Contains(TEXT("pickup")) ? FindTarget<AFGItemPickup>(Job, Body) : nullptr;
		if (Target) Kind = TEXT("pickup");
		else if (Job.Kinds.Contains(TEXT("crash_site")))
		{
			Target = FindTarget<AFGDropPod>(Job, Body);
			if (Target) Kind = TEXT("crash_site");
		}
		if (!Target && Job.Kinds.Contains(TEXT("crash_debris")))
		{
			Target = FindTarget<AFGCrashSiteBaseActor>(Job, Body);
			if (Target) Kind = TEXT("crash_debris");
		}
		if (Target)
		{
			At = Target->GetActorLocation();
			Job.Seen.Add(TWeakObjectPtr<AActor>(Target));
		}
		else if (Job.Kinds.Contains(TEXT("foliage")) && FindPlant(Job, Body, At))
		{
			Kind = TEXT("foliage");
		}
		else if (Job.Kinds.Contains(TEXT("chainsaw"))
			&& (FindPlant(Job, Body, At, true) || FindPlant(Job, Body, At, true, true)))
		{
			if (Job.SawReadyAt <= 0.0 || !Job.SawTarget.Equals(At, 1.0))
			{
				Job.SawTarget = At;
				Job.SawReadyAt = Now + 3.0;
				Job.NextAction = Job.SawReadyAt;
				return;
			}
			Kind = TEXT("chainsaw");
			Job.SawReadyAt = 0.0;
		}
		else
		{
			Finish(Job, Job.Error.IsEmpty() ? TEXT("completed") : TEXT("stopped"), Job.Error);
			return;
		}

		auto Args = McpInternal::WorkerPosition(At);
		Args->SetStringField(TEXT("kind"), Kind);
		for (const auto& Field : Job.Payment->Values) Args->SetField(Field.Key, Field.Value);
		auto Before = Contents(Body.Items());
		const auto Result = GatherOne(Args, true);
		const auto Summary = McpInternal::ParseArgs(Result.Text);
		if (Result.bIsError)
		{
			FString Error;
			Summary->TryGetStringField(TEXT("error"), Error);
			if (Kind == TEXT("foliage") || Kind == TEXT("chainsaw"))
			{
				if (Error.Contains(TEXT("interval")))
				{
					Job.NextAction = Now + 0.1;
					return;
				}
				Finish(Job, TEXT("stopped"), Error);
				return;
			}
			Job.Error = Error;
			return;
		}
		FString PickupState;
		double CollectionSeconds = 0.0;
		if (Kind == TEXT("chainsaw")) ++Job.FoliageCut;
		Summary->TryGetNumberField(TEXT("collectionSeconds"), CollectionSeconds);
		Job.bPickupInProgress = CollectionSeconds > 0.0
			|| (Summary->TryGetStringField(TEXT("state"), PickupState) && PickupState == TEXT("running"));
		Job.NextAction = Now + FMath::Max(CollectionSeconds, Kind == TEXT("foliage") ? 0.5 : 0.1);
		if (Job.bPickupInProgress) Job.PendingBefore = MoveTemp(Before);
		else Record(Job, Before, Body.Items());
	}
}

FMcpToolResult ToolGatherArea(const TSharedPtr<FJsonObject>& Args)
{
	FString Name, Action = TEXT("start");
	FVector At = FVector::ZeroVector;
	double Radius = 5.0;
	const TArray<TSharedPtr<FJsonValue>>* Kinds = nullptr;
	if (!McpInternal::ReadWorkerName(Args, Name)
		|| (Args->HasField(TEXT("action")) && !Args->TryGetStringField(TEXT("action"), Action))
		|| (Action != TEXT("start") && Action != TEXT("status") && Action != TEXT("cancel")))
		return McpManualError(TEXT("action must be start, status or cancel; worker is optional"));

	TSet<FString> Filter;
	if (Action == TEXT("start"))
	{
		McpInternal::FWallet Wallet;
		if (!Wallet.Read(Args)) return McpManualError(TEXT("invalid gather wallet"));
		if (!ReadPoint(Args, At) || (Args->HasField(TEXT("radius_m")) && !Args->TryGetNumberField(TEXT("radius_m"), Radius))
			|| !FMath::IsFinite(Radius) || Radius <= 0.0 || Radius > 1000.0)
			return McpManualError(TEXT("gather area requires x,y,z and a positive radius of at most 1000 m"));
		if (Args->HasField(TEXT("kinds")))
		{
			if (!Args->TryGetArrayField(TEXT("kinds"), Kinds) || Kinds->IsEmpty())
				return McpManualError(TEXT("kinds must be a nonempty array"));
			for (const auto& Value : *Kinds)
			{
				const FString Kind = Value->AsString();
			if (Kind != TEXT("pickup") && Kind != TEXT("foliage") && Kind != TEXT("chainsaw")
				&& Kind != TEXT("crash_site") && Kind != TEXT("crash_debris"))
					return McpManualError(TEXT("unknown gather kind"));
			if (Kind == TEXT("chainsaw") && Name.IsEmpty())
				return McpManualError(TEXT("chainsaw requires a named worker"));
				Filter.Add(Kind);
			}
		}
		else Filter = {TEXT("pickup"), TEXT("foliage")};
	}

	FMcpToolResult Result = McpManualError(TEXT("gathering body unavailable"));
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		AMcpWorker* Worker = McpInternal::FindWorker(World, Name);
		if (!Name.IsEmpty() && !Worker) return;
		const FManualBody Body{McpInternal::LocalCharacter(World), Worker};
		if (!Body.Actor() || !Body.Items()) return;
		const TWeakObjectPtr<AActor> Key(Body.Actor());
		McpGatherArea::FAreaJob* Current = McpGatherArea::AreaJobs.Find(Key);
		if (Action != TEXT("start"))
		{
			if (Action == TEXT("cancel") && Current && Current->Timer.IsValid())
			{
				if (FManualJob* Pickup = ManualJobs.Find(Key); Current->bPickupInProgress && Pickup && Pickup->Timer.IsValid())
					FinishJob(*Pickup, TEXT("cancelled"));
				McpGatherArea::Finish(*Current, TEXT("cancelled"));
			}
			Result = McpGatherArea::Describe(Current);
			return;
		}
		const FManualJob* Manual = ManualJobs.Find(Key);
		if ((Worker && Worker->IsBusy()) || (Current && Current->Timer.IsValid()) || (Manual && Manual->Timer.IsValid()))
		{
			Result = McpManualError(TEXT("the body already has an active job"));
			return;
		}
		McpGatherArea::FAreaJob Job;
		Job.World = World;
		Job.Body = Key;
		Job.At = At;
		Job.RadiusCm = Radius * 100.0;
		Job.Kinds = MoveTemp(Filter);
		Job.Payment = MakeShared<FJsonObject>();
		for (const TCHAR* Field : {TEXT("worker"), TEXT("charge_from"), TEXT("storage_x"), TEXT("storage_y"),
			TEXT("storage_z"), TEXT("storage_radius_m")})
		{
			if (auto Value = Args->TryGetField(Field)) Job.Payment->SetField(Field, Value);
		}
		for (auto It = McpGatherArea::AreaJobs.CreateIterator(); It; ++It)
		{
			if (!It.Key().IsValid() || !It.Value().World.IsValid()) It.RemoveCurrent();
		}
		auto& Started = McpGatherArea::AreaJobs.Add(Key, MoveTemp(Job));
		if (Worker)
		{
			Worker->SetAreaGathering(true);
			Worker->SetTask(TEXT("Gathering"));
		}
		FTimerManager* Timers = &World->GetTimerManager();
		const auto Bound = MakeShared<FTimerHandle>();
		Timers->SetTimer(*Bound, [Key, Timers, Bound]()
		{
			auto* Job = McpGatherArea::AreaJobs.Find(Key);
			if (!Key.IsValid() || !Job || Job->Timer != *Bound || !Job->World.IsValid())
			{
				Timers->ClearTimer(*Bound);
				return;
			}
			McpGatherArea::Advance(*Job);
		}, 0.1f, true);
		Started.Timer = *Bound;
		Result = McpGatherArea::Describe(&Started);
	});
	return Result;
}
