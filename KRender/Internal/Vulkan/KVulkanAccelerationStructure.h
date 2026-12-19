#pragma once
#include "Interface/IKAccelerationStructure.h"
#include "KVulkanConfig.h"
#include "KVulkanInitializer.h"

struct KVulkanRayTraceInstance
{
	glm::mat4		transform;
	glm::mat4		transformIT;
	int32_t			objIndex;
	int32_t			mtlIndex;
	VkDeviceAddress	materials;
	VkDeviceAddress vertices;
	VkDeviceAddress indices;
};

struct KVulkanRayTraceMaterial
{
	int32_t diffuseTex;
	int32_t specularTex;
	int32_t normalTex;
	int32_t placeholder;
};

class KVulkanAccelerationStructure : public IKAccelerationStructure
{
protected:
	struct MaterialBuffer
	{
		VkBuffer buffer;
		KVulkanHeapAllocator::AllocInfo allocInfo;

		MaterialBuffer()
		{
			buffer = VK_NULL_HANDEL;
		}
	};
	KVulkanInitializer::AccelerationStructureHandle m_BottomUpAS;
	KVulkanInitializer::AccelerationStructureHandle m_TopDownAS;

	std::vector<KVulkanRayTraceInstance> m_Instances;

	std::unordered_map<uint32_t, uint32_t> m_MaterialBuffersMap;
	std::vector<MaterialBuffer> m_Materials;

	std::vector<VkDescriptorImageInfo> m_Textures;

	std::string m_DebugName;

	const class KVulkanIndexBuffer* m_IndexBuffer;
	const class KVulkanVertexBuffer* m_VertexBuffer;
	VkDeviceAddress m_VertexDeviceAddress;
	VkDeviceAddress m_IndexDeviceAddress;
	uint32_t m_IndexCount;
	bool m_Index16Bit;

	VkAccelerationStructureGeometryKHR m_Geometry{};
	struct GeometryBatch
	{
		KVulkanInitializer::AccelerationStructureHandle blas;
		std::vector<std::weak_ptr<IKAccelerationStructure>> sources;
		std::vector<bool> opaque;
	};
	std::vector<GeometryBatch> m_Batches;
	uint32_t m_TLASInstancesHash;
	void BatchInstances(const std::vector<BottomASTransformTuple>& sources,
		std::vector<VkAccelerationStructureInstanceKHR>& instances, bool& update);

	uint32_t ComputeInstanceHash() const;
	bool BuildTopDown(const std::vector<BottomASTransformTuple>& bottomASs, bool update);
public:
	KVulkanAccelerationStructure();
	~KVulkanAccelerationStructure();

	const KVulkanInitializer::AccelerationStructureHandle& GetBottomUp() const { return m_BottomUpAS; }
	const KVulkanVertexBuffer* GetVertexBuffer() const { return m_VertexBuffer; }
	const KVulkanIndexBuffer* GetIndexBuffer() const { return m_IndexBuffer; }

	const KVulkanInitializer::AccelerationStructureHandle& GetTopDown() const { return m_TopDownAS; }
	const std::vector<KVulkanRayTraceInstance>& GetInstances() const { return m_Instances; }
	const std::vector<VkDescriptorImageInfo>& GetTextureDescriptors() const { return m_Textures; }

	virtual bool InitBottomUp(VertexFormat format, IKVertexBufferPtr vertexBuffer, IKIndexBufferPtr indexBuffer, uint32_t indexStart = 0, uint32_t indexCount = 0);
	virtual bool InitTopDown(const std::vector<BottomASTransformTuple>& bottomASs);
	virtual bool UpdateTopDown(const std::vector<BottomASTransformTuple>& bottomASs);
	virtual bool UnInit();
	virtual bool SetDebugName(const char* name);
	virtual uint64_t GetVertexDeviceAddress() const { return static_cast<uint64_t>(m_VertexDeviceAddress); }
	virtual uint64_t GetIndexDeviceAddress() const { return static_cast<uint64_t>(m_IndexDeviceAddress); }
	virtual uint32_t GetIndexCount() const { return m_IndexCount; }
	virtual bool IsIndex16Bit() const { return m_Index16Bit; }
};