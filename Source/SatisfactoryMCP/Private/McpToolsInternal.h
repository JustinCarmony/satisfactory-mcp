#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "ItemAmount.h"
#include "Inventory.h"
#include "McpTools.h"

class UWorld;
class UObject;
class UFGItemDescriptor;
class AFGBuildableFactory;

namespace McpInternal
{
	UWorld* GetGameWorld();
	bool RunOnGameThread(TFunction<void()> Fn, float TimeoutSec = 15.f);
	AFGBuildableFactory* FindFactoryNear(UWorld* World, const FVector& At, double RadiusCm);

	UObject* ReflectObjectField(UObject* Obj, const TCHAR* Field);
	bool ReflectBoolField(UObject* Obj, const TCHAR* Field, bool DefaultVal = false);
	int32 ReflectIntField(UObject* Obj, const TCHAR* Field, int32 DefaultVal = 0);
	float ReflectFloatField(UObject* Obj, const TCHAR* Field, float DefaultVal = 0.f);
	uint8 ReflectByteField(UObject* Obj, const TCHAR* Field, uint8 DefaultVal = 0);
	FText ReflectTextField(UObject* Obj, const TCHAR* Field);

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

FMcpToolResult ToolTransferMachineItem(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolConfigureMachine(const TSharedPtr<FJsonObject>& Args);
