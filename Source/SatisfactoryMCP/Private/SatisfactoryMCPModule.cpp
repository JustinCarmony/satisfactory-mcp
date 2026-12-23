#include "Modules/ModuleManager.h"

#include "McpHttpServer.h"
#include "McpToolsInternal.h"
#include "McpWorkerMenu.h"

class FSatisfactoryMCPModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		McpInternal::InitWorldTransitionHooks();
		FMcpHttpServer::Start(8898);
		McpWorkerMenu::Startup();
	}

	virtual void ShutdownModule() override
	{
		McpWorkerMenu::Shutdown();
		FMcpHttpServer::Stop();
		McpInternal::ShutdownWorldTransitionHooks();
	}
};

IMPLEMENT_GAME_MODULE(FSatisfactoryMCPModule, SatisfactoryMCP);
