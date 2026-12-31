#pragma once
#include "Internal/KSamplerBase.h"
#include "Internal/KRenderGlobal.h"
#include "KVulkanConfig.h"

class KVulkanSampler : public KSamplerBase
{
protected:
	VkSampler m_TextureSampler;
	uint32_t m_Revision = 0;

	bool ReleaseDevice();
	bool CreateDevice();
public:
	KVulkanSampler();
	virtual ~KVulkanSampler();

	virtual bool Init(unsigned short minMipmap, unsigned short maxMipmap);
	virtual bool UnInit();

	uint32_t GetRevision() const { return m_Revision; }
	VkSampler GetVkSampler() { return m_TextureSampler; }
};