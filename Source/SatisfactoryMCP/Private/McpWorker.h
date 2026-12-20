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

	void Initialize(const FString& Name, AFGCharacterPlayer* Pioneer);
	UFGInventoryComponent* GetItems();
	const FString& GetWorkerName() const { return WorkerName; }
	FVector GetEyes() const;
	float GetUseDistance() const { return UseDistance; }
	bool IsAreaReady() const;

	bool IsBusy() const { return !Task.IsEmpty(); }
	void SetTask(const FString& Text);
	void SetStatus(const FString& Text);
	void StartMove(const FVector& Destination, bool bJump);
	void StopMove(const FString& State, const FString& Reason = {});
	TSharedRef<FJsonObject> DescribeMove() const;
	TSharedRef<FJsonObject> Describe();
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
	virtual UMaterialInterface* GetActorRepresentationCompassMaterial() override { return nullptr; }
	virtual FText GetActorRepresentationText() override { return FText::FromString(WorkerName); }
	virtual FLinearColor GetActorRepresentationColor() override { return FLinearColor(0.1f, 0.8f, 1.0f); }
	virtual ERepresentationType GetActorRepresentationType() override { return ERepresentationType::RT_Player; }
	virtual bool GetActorShouldShowInCompass() override { return true; }
	virtual bool GetActorShouldShowOnMap() override { return true; }

private:
	void RefreshAppearance(AFGCharacterPlayer* Pioneer);
	void RefreshLabel();
	void AdvanceMove(float DeltaSeconds);

	UPROPERTY()
	TObjectPtr<UCapsuleComponent> Body;
	UPROPERTY()
	TObjectPtr<USkeletalMeshComponent> Mesh;
	UPROPERTY()
	TObjectPtr<UTextRenderComponent> Label;
	UPROPERTY()
	TObjectPtr<UWorldPartitionStreamingSourceComponent> Streaming;
	UPROPERTY(Transient)
	TObjectPtr<UFGInventoryComponent> Items;
	UPROPERTY(Transient)
	TObjectPtr<UTexture2D> MarkerTexture;

	UPROPERTY(SaveGame)
	FString WorkerName;
	UPROPERTY(SaveGame)
	FString Status;
	UPROPERTY(SaveGame)
	TArray<FInventoryStack> SavedItems;
	UPROPERTY(SaveGame)
	float UseDistance = 0.0f;
	UPROPERTY(SaveGame)
	float RunSpeed = 0.0f;

	FString Task;
	FString MoveState = TEXT("idle");
	FString MoveReason;
	FVector MoveTarget = FVector::ZeroVector;
	double MoveStarted = 0.0;
	double MoveSeconds = 0.0;
	double LastFoliagePickup = -100.0;
	double NextAppearanceAttempt = 0.0;
	bool bMarker = false;
};

namespace McpInternal
{
	AMcpWorker* FindWorker(UWorld* World, const FString& Name);
	bool ReadWorkerName(const TSharedPtr<FJsonObject>& Args, FString& Name, const TCHAR* Field = TEXT("worker"));
	TSharedRef<FJsonObject> WorkerPosition(const FVector& Position);
}
