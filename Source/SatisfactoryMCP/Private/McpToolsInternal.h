#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "ItemAmount.h"
#include "Inventory.h"
#include "McpTools.h"
#include "McpBlueprintMath.h"

class UWorld;
class UObject;
class UFGItemDescriptor;
class UFGRecipe;
class UFGInventoryComponent;
class AFGCentralStorageSubsystem;
class AFGCharacterPlayer;
class AFGBuildableFactory;
class AFGHologram;
class AActor;
class AFGWaterVolume;
class AMcpWorker;
struct FHitResult;

namespace McpInternal
{
	struct FWallet
	{
		FString Mode;
		FString WorkerName;
		FVector StorageAt = FVector::ZeroVector;
		double RadiusCm = 300.0;
		UFGInventoryComponent* Inventory = nullptr;
		AFGCentralStorageSubsystem* Depot = nullptr;

		bool Read(const TSharedPtr<FJsonObject>& Args, const TCHAR* Field = TEXT("charge_from"), const TCHAR* Default = TEXT("player"));
		bool Resolve(UWorld* World);
		bool CanPay(const TArray<FItemAmount>& Cost) const;
		bool Debit(const TArray<FItemAmount>& Cost) const;
		int32 Credit(const FInventoryStack& Stack) const;
		void Refund(const TArray<FItemAmount>& Cost) const;
		int32 Count(TSubclassOf<UFGItemDescriptor> Item) const;
	};

	struct FBuildOutcome
	{
		bool bValid = false;
		bool bBuilt = false;
		bool bCanPay = false;
		bool bOverlap = false;
		FVector Location = FVector::ZeroVector;
		FRotator Rotation = FRotator::ZeroRotator;
		FBox Bounds = FBox(ForceInit);
		TArray<McpBlueprintMath::FOrientedBox2D> OrientedClearances;
		FString Disqualifiers;
		TArray<FItemAmount> Cost;
		AActor* BuiltActor = nullptr;
		bool bIgnoreUnaffordableDryRun = false;
		bool bIgnoreFloorDryRun = false;
	};

	AFGCharacterPlayer* LocalCharacter(UWorld* World);
	bool WithWalletInventory(UWorld* World, const FWallet& Wallet, const TArray<FItemAmount>& Cost,
		TFunctionRef<void(UFGInventoryComponent*)> Action, AActor* RequiredOwner);
	bool WithPlayerWallet(UWorld* World, AFGCharacterPlayer* Player, const FWallet& Wallet,
		const TArray<FItemAmount>& Cost, TFunctionRef<void(UFGInventoryComponent*)> Action, bool bRequirePlayerOwner = false);
	TArray<FItemAmount> MergeAmounts(const TArray<FItemAmount>& Cost);
	UWorld* GetGameWorld();
	bool RunOnGameThread(TFunction<void()> Fn, float TimeoutSec = 15.f);
	AFGBuildableFactory* FindFactoryNear(UWorld* World, const FVector& At, double RadiusCm);
	bool ResolveBuildRecipe(const FString& Query, TSubclassOf<UFGRecipe>& Recipe, FString& Product, TArray<FString>& Near);
	bool FindBuildRecipeForClass(UClass* BuildableClass, TSubclassOf<UFGRecipe>& OutRecipe, FString& OutProduct);
	FHitResult MakePointHit(const FVector& Position, AActor* Actor, const FVector& Normal);
	FString FinishHoloBuild(AFGHologram* Hologram, UWorld* World, const FString& Label, bool bDryRun, const FWallet& Wallet,
		TArray<FItemAmount>* OutCost = nullptr, FBuildOutcome* Outcome = nullptr);
	bool SnapHypertubeEntrance(AFGHologram* Hologram, UWorld* World, const FVector& At);
	FString HoloDisqualifierText(AFGHologram* Hologram);
	AFGWaterVolume* FindWaterVolume(UWorld* World, const FVector& At);
	FMcpToolResult BuildPieceInternal(const TSharedPtr<FJsonObject>& Args, FBuildOutcome* OutOutcome, double MaxNodeSnapCm = 12000.0);
	FMcpToolResult BuildBeltInternal(const TSharedPtr<FJsonObject>& Args, TArray<FItemAmount>* OutCost = nullptr);
	FMcpToolResult BuildPipeInternal(const TSharedPtr<FJsonObject>& Args, TArray<FItemAmount>* OutCost = nullptr);
	FMcpToolResult WireInternal(const TSharedPtr<FJsonObject>& Args, TArray<FItemAmount>* OutCost = nullptr);
	FMcpToolResult SetRecipeInternal(const TSharedPtr<FJsonObject>& Args);
	bool DismantleActorWithRefund(UWorld* World, AActor* Target, const FWallet& Wallet,
		TArray<FInventoryStack>& OutRefunded, TArray<FInventoryStack>& OutOverflow, FString& OutError);

	UObject* ReflectObjectField(UObject* Obj, const TCHAR* Field);
	bool ReflectBoolField(UObject* Obj, const TCHAR* Field, bool DefaultVal = false);
	int32 ReflectIntField(UObject* Obj, const TCHAR* Field, int32 DefaultVal = 0);
	float ReflectFloatField(UObject* Obj, const TCHAR* Field, float DefaultVal = 0.f);
	uint8 ReflectByteField(UObject* Obj, const TCHAR* Field, uint8 DefaultVal = 0);
	FText ReflectTextField(UObject* Obj, const TCHAR* Field);
	TArray<FItemAmount> ReflectItemAmountArray(UObject* Obj, const TCHAR* Field);

	void InitWorldTransitionHooks();
	void ShutdownWorldTransitionHooks();
	bool AcquireWorldTransitionSlot(double DrainWaitSec, FString& OutError, int32& OutInFlight);
	void ReleaseWorldTransitionDrain();
	void BeginWorldTransition(UWorld* OldWorld, const FString& Kind);
	void CancelWorldTransition();
	bool IsWorldTransitionInProgress();
	bool WaitForWorldTransition(double TimeoutSec, TSharedRef<FJsonObject>& OutInfo, FString& OutError);
	TOptional<bool> GetAdvancedGameSettingsEnabled(UWorld* World);
	bool ApplyCreatureHostilityForNewGame(const FString& ModeStr, FString& OutError,
		FString& OutManager, FString& OutOptionId);

	FString ItemName(TSubclassOf<UFGItemDescriptor> Cls);
	TSharedPtr<FJsonObject> StackToJson(const FInventoryStack& S);
	TArray<TSharedPtr<FJsonValue>> StacksToJson(const TArray<FInventoryStack>& Stacks);
	TArray<TSharedPtr<FJsonValue>> AmountsToJson(const TArray<FItemAmount>& Amounts);

	FString LowerUnicode(const FString& S);
	FString FinishJson(TSharedRef<FJsonObject> Root);
	FString McpJsonEscape(const FString& In);
	TSharedPtr<FJsonObject> ParseArgs(const FString& ArgsJson);
	TSubclassOf<UFGItemDescriptor> FindItemDescriptor(const FString& Query, TArray<FString>& OutNearMatches);
}

// Wave 1: Session & Progression tools (McpToolsProgression.cpp)
FMcpToolResult ToolNewGame(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolGetProgression(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolListSchematics(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolSelectMilestone(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolSubmitMilestone(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolUnlockSchematic(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolGetSpaceElevator(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolSubmitSpaceElevator(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolGetMamStatus(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolStartMamResearch(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolClaimMamResearch(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolUnlockMamTree(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolListHardDrives(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolClaimHardDrive(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolRescanHardDrive(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolCreatureHostility(const TSharedPtr<FJsonObject>& Args);

FMcpToolResult ToolTransferMachineItem(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolConfigureMachine(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolBuildPipe(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolGetPipeStatus(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolGetWaterSites(const TSharedPtr<FJsonObject>& Args);

FMcpToolResult ToolGetSinkStatus();
FMcpToolResult ToolClaimSinkCoupons(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolBuySinkSchematic(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolGetDepotStatus();
FMcpToolResult ToolWithdrawDepot(const TSharedPtr<FJsonObject>& Args);

FMcpToolResult ToolHandMine(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolHandCraft(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolGather(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolInitializeStartingInventory();
FMcpToolResult ToolTransferItems(const TSharedPtr<FJsonObject>& Args, AMcpWorker* ReachingWorker = nullptr);
bool StartingInventoryGranted(UWorld* World);

FMcpToolResult ToolSpawnWorker(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolListWorkers();
FMcpToolResult ToolDespawnWorker(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolWorkerMove(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolSetWorkerStatus(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolTeleportPlayerToWorker(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolOpenWorkerMenu(const TSharedPtr<FJsonObject>& Args);

FMcpToolResult ToolWorkerQueue(const TSharedPtr<FJsonObject>& Args);

// Logistics tools (McpToolsLogistics.cpp)
FMcpToolResult ToolGetBeltStatus(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolConfigureSmartSplitter(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolConfigureDronePort(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolGatherArea(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolRefuelGenerators(const TSharedPtr<FJsonObject>& Args, AMcpWorker* ReachingWorker = nullptr);
FMcpToolResult ToolFactoryOverview(const TSharedPtr<FJsonObject>& Args);

// Blueprint tools (McpToolsBlueprints.cpp)
FMcpToolResult ToolBlueprintCapture(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolBlueprintList(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolBlueprintGet(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolBlueprintPreview(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolBlueprintPlace(const TSharedPtr<FJsonObject>& Args);

namespace McpFactory
{
	int32 MoveActualStacks(UFGInventoryComponent* Source, UFGInventoryComponent* Destination,
		TSubclassOf<UFGItemDescriptor> Item, int32 Count);
}
