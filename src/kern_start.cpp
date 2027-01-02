//
//  kern_start.cpp
//  Skalea
//

#include <Headers/plugin_start.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_version.hpp>

#include "kern_plugin.hpp"

static const char *bootargOff[] {
	"-skaleaoff"
};

static const char *bootargDebug[] {
	"-skaleadbg"
};

static const char *bootargBeta[] {
	"-skaleabeta"
};

PluginConfiguration ADDPR(config) {
	xStringify(PRODUCT_NAME),
	parseModuleVersion(xStringify(MODULE_VERSION)),
	LiluAPI::AllowNormal,
	bootargOff,
	arrsize(bootargOff),
	bootargDebug,
	arrsize(bootargDebug),
	bootargBeta,
	arrsize(bootargBeta),
	KernelVersion::Sequoia,
	KernelVersion::Tahoe,
	[]() {
		skaleaPlugin.init();
	}
};

#ifdef LILU_CUSTOM_IOKIT_INIT

class EXPORT PRODUCT_NAME : public IOService {
	OSDeclareDefaultStructors(PRODUCT_NAME)
public:
	IOService *probe(IOService *provider, SInt32 *score) override;
	bool start(IOService *provider) override;
	void stop(IOService *provider) override;
};

OSDefineMetaClassAndStructors(PRODUCT_NAME, IOService)

IOService *PRODUCT_NAME::probe(IOService *provider, SInt32 *score) {
	setProperty("VersionInfo", xStringify(MODULE_VERSION));
	auto *service = IOService::probe(provider, score);
	return ADDPR(startSuccess) ? service : nullptr;
}

bool PRODUCT_NAME::start(IOService *provider) {
	if (!IOService::start(provider)) {
		SYSLOG("skalea", "failed to start parent IOService");
		return false;
	}
	if (!ADDPR(startSuccess))
		return false;

	skaleaPlugin.setServiceInstance(this);
	skaleaPlugin.publishTelemetry();
	registerService();
	return true;
}

void PRODUCT_NAME::stop(IOService *provider) {
	skaleaPlugin.setServiceInstance(nullptr);
	IOService::stop(provider);
}

#endif
