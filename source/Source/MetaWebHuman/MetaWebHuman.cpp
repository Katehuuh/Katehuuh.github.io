#include "Modules/ModuleManager.h"
#include "MwhPage.h"

/** The game module: nothing of its own but what the page needs before the first frame */
class FMwhGameModule : public FDefaultGameModuleImpl
{
public:
	virtual void StartupModule() override
	{
		MwhPage::ConfigureWebRhi();
	}
};

IMPLEMENT_PRIMARY_GAME_MODULE(FMwhGameModule, MetaWebHuman, "MetaWebHuman");
