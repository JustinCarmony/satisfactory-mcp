#pragma once

#include "McpToolsInternal.h"

namespace McpArchitecture
{
	FMcpToolResult Error(const FString& Message);
	bool ReadPoint(const TSharedPtr<FJsonObject>& Object, FVector& Centimeters);
	TSharedRef<FJsonObject> PointJson(const FVector& Point);
	TSharedRef<FJsonObject> RotationJson(const FRotator& Rotation);
	void ResolveSurfaceHit(FHitResult& Hit);
	FString ToolSchemas();
}

FMcpToolResult ToolDismantleBox(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolListCustomizations(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolCustomizeBuildables(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolSetFactorySwatch(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolConfigureSign(const TSharedPtr<FJsonObject>& Args);
FMcpToolResult ToolConfigureLight(const TSharedPtr<FJsonObject>& Args);
