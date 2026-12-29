#pragma once

#include "McpTools.h"

class FJsonObject;

namespace McpSpectatorCamera
{
	void Startup();
	void Shutdown();

	const TCHAR* ToolsJson();
	FMcpToolResult Set(const TSharedPtr<FJsonObject>& Args);
	FMcpToolResult Follow(const TSharedPtr<FJsonObject>& Args);
	FMcpToolResult Release();
	FMcpToolResult GetState();
}
