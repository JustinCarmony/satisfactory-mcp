#pragma once

#include "CoreMinimal.h"
#include "McpTools.h"

class UWorld;
class FJsonObject;

namespace McpWorkerMenu
{
	struct FTeleportResult
	{
		bool bSuccess = false;
		FString TargetName;
		FString TargetKind; // "worker" or "hub"
		FString Error;
		FVector DestinationCm = FVector::ZeroVector;
		FVector TargetLocationCm = FVector::ZeroVector;
		FRotator ControlRotation = FRotator::ZeroRotator;
		double DistanceToTargetCm = 0.0;
		int32 PassUsed = 0;
	};

	void Startup();
	void Shutdown();

	bool Open();
	void Close();
	bool Toggle();
	bool IsOpen();

	FTeleportResult TeleportPlayerToTarget(UWorld* World, const FString& TargetName);
}

FMcpToolResult ToolTeleportPlayerToWorker(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolOpenWorkerMenu(const TSharedPtr<FJsonObject>& Args);
