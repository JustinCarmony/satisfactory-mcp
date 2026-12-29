#include "Modules/ModuleManager.h"

#include "McpHttpServer.h"
#include "McpSpectatorCamera.h"
#include "McpToolsInternal.h"
#include "McpWorkerMenu.h"

class FSatisfactoryMCPModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		McpInternal::InitWorldTransitionHooks();
		McpSpectatorCamera::Startup();
		McpWorkerMenu::Startup();
		FMcpHttpServer::Start(8898);
	}

	virtual void ShutdownModule() override
	{
		McpSpectatorCamera::Shutdown();
		McpWorkerMenu::Shutdown();
		FMcpHttpServer::Stop();
		McpInternal::ShutdownWorldTransitionHooks();
	}
};

IMPLEMENT_GAME_MODULE(FSatisfactoryMCPModule, SatisfactoryMCP);
