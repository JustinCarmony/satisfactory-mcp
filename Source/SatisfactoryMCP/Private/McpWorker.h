#pragma once

#include "FGActorRepresentationInterface.h"
#include "FGSaveInterface.h"
#include "GameFramework/Actor.h"
#include "Inventory.h"
#include "McpWorker.generated.h"

class AFGCharacterPlayer;
class UCapsuleComponent;
class UFGInventoryComponent;
class USkeletalMeshComponent;
class UStaticMeshComponent;
class UTextRenderComponent;
class UWorldPartitionStreamingSourceComponent;
class FJsonObject;

UCLASS()
class AMcpWorker : public AActor, public IFGSaveInterface, public IFGActorRepresentationInterface
{
	GENERATED_BODY()

public:
	AMcpWorker();
	virtual void Tick(float DeltaSeconds) override;
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;

	void Initialize(const FString& Name, const FString& Icon, AFGCharacterPlayer* Pioneer);
	bool SetMarkerIcon(const FString& Icon);
	UFGInventoryComponent* GetItems();
	const FString& GetWorkerName() const { return WorkerName; }
	const FString& GetMarkerIcon() const { return MarkerIcon; }
	FColor GetMarkerColor() const;
	UTexture2D* GetMarkerTexture();
	FString GetDisplayStatus() const;
	void EnsureMarkerSlot() { AssignMarkerSlots(); }
	FVector GetEyes() const;
	float GetUseDistance() const { return UseDistance; }
	bool IsAreaReady() const;
	bool CanReachActor(AActor* Target) const;
	bool OwnsQueueJob() const { return !QueueTool.IsEmpty() || QueueDeadline >= 0.0; }

	bool IsBusy() const { return bAreaGathering || !Task.IsEmpty(); }
	void SetAreaGathering(bool bActive) { bAreaGathering = bActive; }
	void SetTask(const FString& Text);
	void SetStatus(const FString& Text);
	void StartMove(const FVector& Destination, bool bJump);
	void StopMove(const FString& State, const FString& Reason = {});
	TSharedRef<FJsonObject> DescribeMove() const;
	TSharedRef<FJsonObject> Describe();
	TSharedRef<FJsonObject> DescribeQueueOnly() const;
	bool UpdateQueue(TArray<FString> Jobs, bool bReplace, TOptional<int32> Passes, FString& Error);
	bool CanHarvestFoliage(double Now, float Interval) const { return Now - LastFoliagePickup >= Interval; }
	void RecordFoliageHarvest(double Now) { LastFoliagePickup = Now; }

	virtual bool ShouldSave_Implementation() const override { return !WorkerName.IsEmpty(); }
	virtual bool NeedTransform_Implementation() override { return true; }
	virtual void PreSaveGame_Implementation(int32 SaveVersion, int32 GameVersion) override;
	virtual void PostSaveGame_Implementation(int32 SaveVersion, int32 GameVersion) override;
	virtual void PreLoadGame_Implementation(int32 SaveVersion, int32 GameVersion) override {}
	virtual void PostLoadGame_Implementation(int32 SaveVersion, int32 GameVersion) override;
	virtual void GatherDependencies_Implementation(TArray<UObject*>& Dependencies) override {}

	virtual bool AddAsRepresentation() override;
	virtual bool UpdateRepresentation() override;
	virtual bool RemoveAsRepresentation() override;
	virtual bool IsActorStatic() override { return false; }
	virtual FVector GetRealActorLocation() override { return GetActorLocation(); }
	virtual FRotator GetRealActorRotation() override { return GetActorRotation(); }
	virtual UTexture2D* GetActorRepresentationTexture() override { return MarkerTexture; }
	virtual UMaterialInterface* GetActorRepresentationCompassMaterial() override { return MarkerMaterial; }
	virtual FText GetActorRepresentationText() override { return FText::FromString(WorkerName); }
	virtual FLinearColor GetActorRepresentationColor() override;
	virtual ERepresentationType GetActorRepresentationType() override { return ERepresentationType::RT_Default; }
	virtual bool GetActorShouldShowInCompass() override { return true; }
	virtual bool GetActorShouldShowOnMap() override { return true; }

private:
	void RefreshAppearance(AFGCharacterPlayer* Pioneer);
	void AssignMarkerSlots();
	UTexture2D* ResolveMarkerTexture(const FString& Icon) const;
	void RefreshLabel();
	void AdvanceMove(float DeltaSeconds);
	void TickQueue();
	void FinishQueuedJob();
	void PauseQueue(const FString& Error);
	void SaveQueueProgress();
	void DescribeQueue(FJsonObject& Reply) const;

	UPROPERTY()
	TObjectPtr<UCapsuleComponent> Body;
	UPROPERTY()
	TObjectPtr<USkeletalMeshComponent> Mesh;
	UPROPERTY()
	TObjectPtr<UStaticMeshComponent> Helmet;
	UPROPERTY()
	TObjectPtr<UTextRenderComponent> Label;
	UPROPERTY()
	TObjectPtr<UWorldPartitionStreamingSourceComponent> Streaming;
	UPROPERTY(Transient)
	TObjectPtr<UFGInventoryComponent> Items;
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> MarkerTexture;
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> MarkerMaterial;

	UPROPERTY(SaveGame)
	FString WorkerName;
	UPROPERTY(SaveGame)
	FString MarkerIcon = TEXT("person");
	UPROPERTY(SaveGame)
	int32 MarkerSlot = INDEX_NONE;
	UPROPERTY(SaveGame)
	FString Status;
	UPROPERTY(SaveGame)
	TArray<FInventoryStack> SavedItems;
	UPROPERTY(SaveGame)
	float UseDistance = 0.0f;
	UPROPERTY(SaveGame)
	float RunSpeed = 0.0f;

	UPROPERTY(SaveGame)
	TArray<FString> QueuedJobs;
	UPROPERTY(SaveGame)
	int32 QueueIndex = 0;
	UPROPERTY(SaveGame)
	int32 QueuePasses = 1;
	UPROPERTY(SaveGame)
	int32 QueueProgress = 0;
	UPROPERTY(SaveGame)
	FString QueueError;
	UPROPERTY(SaveGame)
	double QueueWaitLeft = -1.0;

	FString QueueTool;
	double QueueDeadline = -1.0;
	double QueueStalledSince = -1.0;
	double NextQueueUpdate = 0.0;
	int32 QueueStartProgress = 0;

	FString Task;
	FString MoveState = TEXT("idle");
	FString MoveReason;
	FVector MoveTarget = FVector::ZeroVector;
	double MoveStarted = 0.0;
	double MoveSeconds = 0.0;
	double LastFoliagePickup = -100.0;
	double NextAppearanceAttempt = 0.0;
	bool bMarker = false;
	bool bAreaGathering = false;
};

namespace McpInternal
{
	AMcpWorker* FindWorker(UWorld* World, const FString& Name);
	bool ReadWorkerName(const TSharedPtr<FJsonObject>& Args, FString& Name, const TCHAR* Field = TEXT("worker"));
	TSharedRef<FJsonObject> WorkerPosition(const FVector& Position);
}
