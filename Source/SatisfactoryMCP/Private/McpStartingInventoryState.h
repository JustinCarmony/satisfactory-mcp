#pragma once

#include "FGSaveInterface.h"
#include "GameFramework/Actor.h"
#include "McpStartingInventoryState.generated.h"

// A persistent-level actor records the grant even after the crate is emptied.
UCLASS()
class AMcpStartingInventoryState : public AActor, public IFGSaveInterface
{
	GENERATED_BODY()

public:
	UPROPERTY(SaveGame)
	bool bGranted = false;

	virtual bool ShouldSave_Implementation() const override { return bGranted; }
	virtual bool NeedTransform_Implementation() const override { return false; }
	virtual void PreSaveGame_Implementation(int32 SaveVersion, int32 GameVersion) override {}
	virtual void PostSaveGame_Implementation(int32 SaveVersion, int32 GameVersion) override {}
	virtual void PreLoadGame_Implementation(int32 SaveVersion, int32 GameVersion) override {}
	virtual void PostLoadGame_Implementation(int32 SaveVersion, int32 GameVersion) override {}
	virtual void GatherDependencies_Implementation(TArray<UObject*>& Dependencies) override {}
};
