#pragma once
#include "KRender/Interface/IKRenderConfig.h"
#include "KRender/Interface/IKMaterial.h"
#include "glm/glm.hpp"

struct IKAccelerationStructure
{
	struct BottomASTransformTuple
	{
		IKAccelerationStructurePtr as;
		glm::mat4 transform;
		IKMaterialTextureBindingPtr tex;
		uint32_t customIndex = UINT32_MAX;
		uint32_t mask = 0xFFu;
		bool opaque = true;
		KMaterialTextureSlots textureSlots;
	};

	virtual ~IKAccelerationStructure() {}
	virtual bool InitBottomUp(VertexFormat format, IKVertexBufferPtr vertexBuffer, IKIndexBufferPtr indexBuffer, uint32_t indexStart = 0, uint32_t indexCount = 0) = 0;
	virtual bool InitTopDown(const std::vector<BottomASTransformTuple>& bottomASs) = 0;
	virtual bool UpdateTopDown(const std::vector<BottomASTransformTuple>& bottomASs) = 0;
	virtual bool UnInit() = 0;
	virtual bool SetDebugName(const char* name) = 0;
	virtual uint64_t GetVertexDeviceAddress() const { return 0; }
	virtual uint64_t GetIndexDeviceAddress() const { return 0; }
	virtual uint32_t GetIndexCount() const { return 0; }
	virtual bool IsIndex16Bit() const { return false; }
};