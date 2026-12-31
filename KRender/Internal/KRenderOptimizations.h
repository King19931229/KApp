#pragma once
#include <cstdlib>
#include <cstring>

// Process-wide choices. Read once, before any pipeline or resource is created.
struct KRenderOptimizations
{
	static const KRenderOptimizations& Get()
	{
		static const KRenderOptimizations settings;
		return settings;
	}

	const bool customBorderColor = Enabled("KAPP_CUSTOM_BORDER_COLOR", false);
	const bool pipelineCache = Enabled("KAPP_PIPELINE_CACHE");
	const bool descriptorCache = Enabled("KAPP_COMPUTE_DESCRIPTOR_CACHE");
	const bool pruneBarriers = Enabled("KAPP_COMPUTE_BARRIER_PRUNING");
	const bool fusedHiZ = Enabled("KAPP_HIZ_FUSION");
	const bool dynamicHiZ = Enabled("KAPP_HIZ_DYNAMIC_RENDERING");
	const bool specializeGI = Enabled("KAPP_SDFGI_SPECIALIZE");
	const bool specializeSSR = Enabled("KAPP_SSR_SPECIALIZE");
	const bool specializeAO = Enabled("KAPP_RTAO_SPECIALIZE");

private:
	static bool Enabled(const char* name, bool defaultValue = true)
	{
#ifdef _WIN32
		char* value = nullptr;
		size_t length = 0;
		_dupenv_s(&value, &length, name);
#else
		const char* value = std::getenv(name);
#endif
		const bool enabled = value ? std::strcmp(value, "0") != 0 : defaultValue;
#ifdef _WIN32
		std::free(value);
#endif
		return enabled;
	}
};
