#include "KVulkanAccelerationStructure.h"
#include "KVulkanBuffer.h"
#include "KVulkanHelper.h"
#include "KVulkanGlobal.h"
#include "KVulkanTexture.h"
#include "KVulkanSampler.h"
#include "Internal/Asset/Material/KMaterialTextureBinding.h"
#include "KBase/Publish/KHash.h"
#include <unordered_map>

KVulkanAccelerationStructure::KVulkanAccelerationStructure()
	: m_IndexBuffer(nullptr)
	, m_VertexBuffer(nullptr)
	, m_VertexDeviceAddress(0)
	, m_IndexDeviceAddress(0)
	, m_IndexCount(0)
	, m_Index16Bit(false)
	, m_TLASInstancesHash(0)
{
}

KVulkanAccelerationStructure::~KVulkanAccelerationStructure()
{
	ASSERT_RESULT(!m_IndexBuffer);
	ASSERT_RESULT(!m_VertexBuffer);
}

namespace
{
	void BuildTriangleBLAS(KVulkanInitializer::AccelerationStructureHandle& blas,
		const VkAccelerationStructureGeometryKHR* geometries, const uint32_t* counts, uint32_t count)
	{
		VkAccelerationStructureBuildGeometryInfoKHR build{};
		build.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
		build.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
		build.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
		build.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
		build.geometryCount = count;
		build.pGeometries = geometries;
		VkAccelerationStructureBuildSizesInfoKHR sizes{};
		sizes.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
		KVulkanGlobal::vkGetAccelerationStructureBuildSizesKHR(KVulkanGlobal::device,
			VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, counts, &sizes);
		KVulkanInitializer::CreateVkAccelerationStructure(build.type, sizes, blas);
		blas.sizeInfo = sizes;
		build.dstAccelerationStructure = blas.handle;
		KVulkanInitializer::BuildBottomUpVkAccelerationStructure(build, sizes, counts);
	}

	void ReleaseBLAS(KVulkanInitializer::AccelerationStructureHandle& blas)
	{
		if (!blas.handle) return;
		KVulkanGlobal::vkDestroyAccelerationStructureKHR(KVulkanGlobal::device, blas.handle, nullptr);
		vkDestroyBuffer(KVulkanGlobal::device, blas.buffer, nullptr);
		KVulkanHeapAllocator::Free(blas.allocInfo);
		blas = {};
	}
}

// A city split by material has thousands of overlapping instance bounds. Let the
// driver build a spatial hierarchy across those triangles. Geometry i retains its
// own primitive IDs and indexes material/opacity tables at instanceCustomIndex + i.
void KVulkanAccelerationStructure::BatchInstances(const std::vector<BottomASTransformTuple>& sources,
	std::vector<VkAccelerationStructureInstanceKHR>& instances, bool& update)
{
	constexpr size_t minBatch = 128;
	size_t written = 0, batchIndex = 0;
	for (size_t first = 0; first < sources.size(); )
	{
		size_t end = first + 1;
		while (end < sources.size() && end - first < 4096 &&
			sources[end].mask == sources[first].mask && sources[end].transform == sources[first].transform &&
			instances[end].instanceCustomIndex == instances[first].instanceCustomIndex + (end - first))
		{
			++end;
		}
		const size_t count = end - first;
		if (count < minBatch)
		{
			for (; first < end; ++first) instances[written++] = instances[first];
			continue;
		}

		if (batchIndex == m_Batches.size()) m_Batches.emplace_back();
		auto& batch = m_Batches[batchIndex++];
		bool reuse = update && batch.sources.size() == count;
		for (size_t i = 0; reuse && i < count; ++i)
		{
			reuse = batch.sources[i].lock() == sources[first + i].as &&
				batch.opaque[i] == sources[first + i].opaque;
		}
		if (!reuse)
		{
			update = false;
			ReleaseBLAS(batch.blas);
			std::vector<VkAccelerationStructureGeometryKHR> geometries(count);
			std::vector<uint32_t> counts(count);
			batch.sources.resize(count);
			batch.opaque.resize(count);
			for (size_t i = 0; i < count; ++i)
			{
				const auto& src = sources[first + i];
				auto* mesh = static_cast<KVulkanAccelerationStructure*>(src.as.get());
				geometries[i] = mesh->m_Geometry;
				geometries[i].flags = src.opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : 0;
				counts[i] = mesh->m_IndexCount / 3;
				batch.sources[i] = src.as;
				batch.opaque[i] = src.opaque;
			}
			BuildTriangleBLAS(batch.blas, geometries.data(), counts.data(), static_cast<uint32_t>(count));
		}
		auto instance = instances[first];
		instance.flags &= ~(VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR | VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR);
		instance.accelerationStructureReference = batch.blas.deviceAddress;
		instances[written++] = instance;
		first = end;
	}
	if (batchIndex != m_Batches.size()) update = false;
	for (size_t i = batchIndex; i < m_Batches.size(); ++i) ReleaseBLAS(m_Batches[i].blas);
	m_Batches.resize(batchIndex);
	instances.resize(written);
}

bool KVulkanAccelerationStructure::InitBottomUp(VertexFormat format, IKVertexBufferPtr vertexBuffer, IKIndexBufferPtr indexBuffer, uint32_t indexStart, uint32_t indexCount)
{
	if (KVulkanGlobal::supportRaytrace)
	{
		if (format == VF_POINT_NORMAL_UV && vertexBuffer && indexBuffer)
		{
			KVulkanVertexBuffer* vulkanVertexBuffer = static_cast<KVulkanVertexBuffer*>(vertexBuffer.get());
			KVulkanIndexBuffer* vulkanIndexBuffer = static_cast<KVulkanIndexBuffer*>(indexBuffer.get());

			m_IndexBuffer = vulkanIndexBuffer;
			m_VertexBuffer = vulkanVertexBuffer;

			const uint32_t totalIndexCount = static_cast<uint32_t>(vulkanIndexBuffer->GetIndexCount());
			if (indexStart > totalIndexCount)
			{
				return false;
			}
			const uint32_t effectiveIndexCount = (indexCount == 0) ? (totalIndexCount - indexStart) : indexCount;
			if (uint64_t(indexStart) + uint64_t(effectiveIndexCount) > totalIndexCount || effectiveIndexCount < 3)
			{
				return false;
			}

			VkDeviceOrHostAddressConstKHR vertexBufferDeviceAddress = {};
			VkDeviceOrHostAddressConstKHR indexBufferDeviceAddress = {};

			ASSERT_RESULT(KVulkanHelper::GetBufferDeviceAddress(vulkanVertexBuffer->GetVulkanHandle(), vertexBufferDeviceAddress.deviceAddress));
			ASSERT_RESULT(KVulkanHelper::GetBufferDeviceAddress(vulkanIndexBuffer->GetVulkanHandle(), indexBufferDeviceAddress.deviceAddress));

			const uint32_t indexStride = vulkanIndexBuffer->GetIndexType() == IT_32 ? sizeof(uint32_t) : sizeof(uint16_t);
			indexBufferDeviceAddress.deviceAddress += static_cast<VkDeviceAddress>(indexStart) * indexStride;

			m_VertexDeviceAddress = vertexBufferDeviceAddress.deviceAddress;
			m_IndexDeviceAddress = indexBufferDeviceAddress.deviceAddress;
			m_IndexCount = effectiveIndexCount;
			m_Index16Bit = (vulkanIndexBuffer->GetIndexType() == IT_16);

			// Always triangle list for now 
			uint32_t numTriangles = effectiveIndexCount / 3;

			// Build
			VkAccelerationStructureGeometryKHR accelerationStructureGeometry = {};
			accelerationStructureGeometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;

			accelerationStructureGeometry.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
			accelerationStructureGeometry.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
			accelerationStructureGeometry.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
			accelerationStructureGeometry.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
			accelerationStructureGeometry.geometry.triangles.vertexData = vertexBufferDeviceAddress;
			accelerationStructureGeometry.geometry.triangles.maxVertex = (uint32_t)vulkanVertexBuffer->GetVertexCount();
			accelerationStructureGeometry.geometry.triangles.vertexStride = (uint32_t)vulkanVertexBuffer->GetVertexSize();
			accelerationStructureGeometry.geometry.triangles.indexType = vulkanIndexBuffer->GetIndexType() == IT_32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
			accelerationStructureGeometry.geometry.triangles.indexData = indexBufferDeviceAddress;
			accelerationStructureGeometry.geometry.triangles.transformData.deviceAddress = 0;
			accelerationStructureGeometry.geometry.triangles.transformData.hostAddress = nullptr;

			m_Geometry = accelerationStructureGeometry;
			BuildTriangleBLAS(m_BottomUpAS, &m_Geometry, &numTriangles, 1);

			if (m_DebugName.c_str())
			{
				KVulkanHelper::DebugUtilsSetObjectName(KVulkanGlobal::device, (uint64_t)m_BottomUpAS.handle, VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, m_DebugName.c_str());
			}

			return true;
		}
		else
		{
			return false;
		}
	}
	else
	{
		return true;
	}
}

uint32_t KVulkanAccelerationStructure::ComputeInstanceHash() const
{
	uint32_t hash = 0;
	for (const KVulkanRayTraceInstance& instance : m_Instances)
	{
		KHash::HashCombine(hash, instance.objIndex);
		KHash::HashCombine(hash, instance.mtlIndex);
		KHash::HashCombine(hash, instance.materials);
		KHash::HashCombine(hash, instance.indices);
		KHash::HashCombine(hash, instance.vertices);
	}
	return hash;
}

bool KVulkanAccelerationStructure::BuildTopDown(const std::vector<BottomASTransformTuple>& bottomASs, bool update)
{
	if (KVulkanGlobal::supportRaytrace)
	{
		if (m_Instances.size() != bottomASs.size())
		{
			update = false;
		}

		m_Instances.clear();
		m_Instances.reserve(bottomASs.size());

		std::vector<VkAccelerationStructureInstanceKHR> instances;
		instances.reserve(bottomASs.size());

		std::unordered_map<IKTexturePtr, uint32_t> texturesMap;
		m_Textures.clear();

		for (uint32_t objIndex = 0; objIndex < (uint32_t)bottomASs.size(); ++objIndex)
		{
			const BottomASTransformTuple& asTuple = bottomASs[objIndex];

			IKAccelerationStructurePtr as = asTuple.as;
			const glm::mat4& transform = asTuple.transform;
			const glm::mat4 transformIT = glm::transpose(glm::inverse(transform));
			IKMaterialTextureBindingPtr textureBinding = asTuple.tex;

			KVulkanAccelerationStructure* vulkanAS = static_cast<KVulkanAccelerationStructure*>(as.get());

			KVulkanRayTraceMaterial material = {};
			material.diffuseTex = material.normalTex = material.specularTex = -1;
			material.placeholder = -1;
			if (textureBinding)
			{
				for (uint32_t i = 0; i < MTS_COUNT; ++i)
				{
					int32_t idx = -1;

					IKTexturePtr texture = textureBinding->GetTexture(i);
					IKSamplerPtr sampler = textureBinding->GetSampler(i);
					if (texture && sampler)
					{
						auto it = texturesMap.find(texture);
						if (it == texturesMap.end())
						{
							VkDescriptorImageInfo image = {};
							KVulkanTexture* vulkanTexture = static_cast<KVulkanTexture*>(texture.get());
							KVulkanSampler* vulkanSampler = static_cast<KVulkanSampler*>(sampler.get());
							image.imageView = vulkanTexture->GetImageView();
							image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
							image.sampler = vulkanSampler->GetVkSampler();

							idx = (int32_t)m_Textures.size();
							texturesMap.insert({ texture,idx });
							m_Textures.push_back(std::move(image));
						}
						else
						{
							idx = it->second;
						}
					}

					if (i == MTS_DIFFUSE) material.diffuseTex = idx;
					if (i == MTS_SPECULAR_GLOSINESS) material.specularTex = idx;
					if (i == MTS_NORMAL) material.normalTex = idx;
				}
			}

			uint32_t mtlIndex = 0;

			uint32_t mtlHash = 0;
			KHash::HashCombine(mtlHash, material.diffuseTex);
			KHash::HashCombine(mtlHash, material.specularTex);
			KHash::HashCombine(mtlHash, material.normalTex);
			KHash::HashCombine(mtlHash, material.placeholder);

			MaterialBuffer materialBuffer;
			VkDeviceAddress materialAddress = VK_NULL_HANDEL;

			auto it = m_MaterialBuffersMap.find(mtlHash);
			if (it == m_MaterialBuffersMap.end())
			{
				// 创建材质Buffer
				KVulkanInitializer::CreateStorageBuffer(sizeof(KVulkanRayTraceMaterial), &material, materialBuffer.buffer, materialBuffer.allocInfo);
				mtlIndex = (uint32_t)m_Materials.size();
				m_Materials.push_back(materialBuffer);
				m_MaterialBuffersMap.insert({ mtlHash, mtlIndex });
			}
			else
			{
				mtlIndex = it->second;
				materialBuffer = m_Materials[mtlIndex];
			}
			ASSERT_RESULT(KVulkanHelper::GetBufferDeviceAddress(materialBuffer.buffer, materialAddress));

			auto MatrixCheck = [](const glm::mat4& matrix)
			{
				for (uint32_t i = 0; i < 4; ++i)
				{
					for (uint32_t j = 0; j < 4; ++j)
					{
						if (isnan(matrix[j][i]) || isinf(matrix[j][i]))
						{
							return false;
						}
					}
				}
				return true;
			};

			assert(MatrixCheck(transform));
			assert(MatrixCheck(transformIT));

			// 创建场景Instance
			KVulkanRayTraceInstance rayInstance = {};
			rayInstance.transform = transform;
			rayInstance.transformIT = transformIT;
			rayInstance.objIndex = (uint32_t)objIndex;
			rayInstance.mtlIndex = (uint32_t)mtlIndex;
			rayInstance.materials = materialAddress;
			rayInstance.vertices = vulkanAS->GetVertexDeviceAddress();
			rayInstance.indices = vulkanAS->GetIndexDeviceAddress();
			m_Instances.push_back(rayInstance);

			// glm matrix column major
			VkTransformMatrixKHR transformMatrix =
			{
				transform[0][0], transform[1][0], transform[2][0], transform[3][0],
				transform[0][1], transform[1][1], transform[2][1], transform[3][1],
				transform[0][2], transform[1][2], transform[2][2], transform[3][2]
			};

			// https://nvpro-samples.github.io/vk_mini_path_tracer/extras.html#instancesandtransformationmatrices/transformationmatrices

			const uint32_t customIndex = (asTuple.customIndex == UINT32_MAX) ? objIndex : asTuple.customIndex;
			ASSERT_RESULT(customIndex < (1u << 24));

			VkAccelerationStructureInstanceKHR instance = {};
			instance.transform = transformMatrix;
			instance.instanceCustomIndex = customIndex & 0x00FFFFFFu;
			instance.mask = asTuple.mask & 0xFFu;
			instance.instanceShaderBindingTableRecordOffset = 0;
			const float linearDet = glm::determinant(glm::mat3(transform));
			instance.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR |
				(linearDet >= 0.0f ? VK_GEOMETRY_INSTANCE_TRIANGLE_FLIP_FACING_BIT_KHR : 0u) |
				(asTuple.opaque ? VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR : VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR);
			instance.accelerationStructureReference = vulkanAS->GetBottomUp().deviceAddress;

			instances.push_back(instance);
		}

		BatchInstances(bottomASs, instances, update);

		uint32_t oldTLASInstanceHash = m_TLASInstancesHash;
		m_TLASInstancesHash = ComputeInstanceHash();

		if (oldTLASInstanceHash != m_TLASInstancesHash)
		{
			update = false;
		}

		// Buffer for instance data
		VkBuffer instanceBufferHandle = VK_NULL_HANDEL;
		KVulkanHeapAllocator::AllocInfo instanceAlloc;

		size_t instanceSize = sizeof(VkAccelerationStructureInstanceKHR) * instances.size();

		VkBufferCreateInfo bufferCreateInfo = {};
		bufferCreateInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
		bufferCreateInfo.size = instanceSize;
		// 以防instances为空
		bufferCreateInfo.size = std::max((size_t)bufferCreateInfo.size, sizeof(VkAccelerationStructureInstanceKHR));
		bufferCreateInfo.usage = VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
		KVulkanInitializer::SetupResourceSharing(bufferCreateInfo);
		VK_ASSERT_RESULT(vkCreateBuffer(KVulkanGlobal::device, &bufferCreateInfo, nullptr, &instanceBufferHandle));

		VkMemoryRequirements memoryRequirements = {};
		vkGetBufferMemoryRequirements(KVulkanGlobal::device, instanceBufferHandle, &memoryRequirements);

		// Find memory requirements
		VkMemoryRequirements2			memReqs = { VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2 };
		VkMemoryDedicatedRequirements	dedicatedRegs = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS };
		VkBufferMemoryRequirementsInfo2	bufferReqs = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2 };

		memReqs.pNext = &dedicatedRegs;
		bufferReqs.buffer = instanceBufferHandle;

		vkGetBufferMemoryRequirements2(KVulkanGlobal::device, &bufferReqs, &memReqs);

		memoryRequirements = memReqs.memoryRequirements;

		uint32_t memoryTypeIndex = 0;
		ASSERT_RESULT(KVulkanHelper::FindMemoryType(KVulkanGlobal::physicalDevice,
			memoryRequirements.memoryTypeBits,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
			memoryTypeIndex));

		ASSERT_RESULT(KVulkanHeapAllocator::Alloc(memoryRequirements.size, memoryRequirements.alignment, memoryTypeIndex, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, bufferCreateInfo.usage, dedicatedRegs.requiresDedicatedAllocation, instanceAlloc));

		// 这里没有拷贝数据导致数据为空验证层居然在之后不报错
		if (instanceSize)
		{
			if (instanceAlloc.pMapped)
			{
				memcpy(instanceAlloc.pMapped, instances.data(), instanceSize);
			}
			else
			{
				void* instanceData = nullptr;
				VK_ASSERT_RESULT(vkMapMemory(KVulkanGlobal::device, instanceAlloc.vkMemroy, instanceAlloc.vkOffset, instanceSize, 0, &instanceData));
				memcpy(instanceData, instances.data(), instanceSize);
				vkUnmapMemory(KVulkanGlobal::device, instanceAlloc.vkMemroy);
			}
		}
		VK_ASSERT_RESULT(vkBindBufferMemory(KVulkanGlobal::device, instanceBufferHandle, instanceAlloc.vkMemroy, instanceAlloc.vkOffset));

		VkDeviceOrHostAddressConstKHR instanceDataDeviceAddress{};
		ASSERT_RESULT(KVulkanHelper::GetBufferDeviceAddress(instanceBufferHandle, instanceDataDeviceAddress.deviceAddress));

		// Build

		// Create VkAccelerationStructureGeometryInstancesDataKHR
		// This wraps a device pointer to the above uploaded instances.
		VkAccelerationStructureGeometryInstancesDataKHR instancesVk = {};
		instancesVk.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
		instancesVk.arrayOfPointers = VK_FALSE;
		instancesVk.data.deviceAddress = instanceDataDeviceAddress.deviceAddress;

		// Put the above into a VkAccelerationStructureGeometryKHR. We need to put the instances struct in a union and label it as instance data.
		VkAccelerationStructureGeometryKHR accelerationStructureGeometry = {};
		accelerationStructureGeometry.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
		accelerationStructureGeometry.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
		accelerationStructureGeometry.flags = 0;
		accelerationStructureGeometry.geometry.instances = instancesVk;

		// Get size info
		VkAccelerationStructureBuildGeometryInfoKHR accelerationStructureBuildGeometryInfo = {};
		accelerationStructureBuildGeometryInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
		accelerationStructureBuildGeometryInfo.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
		accelerationStructureBuildGeometryInfo.flags = VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR | VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
		accelerationStructureBuildGeometryInfo.mode = update ? VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR : VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
		accelerationStructureBuildGeometryInfo.geometryCount = 1;
		accelerationStructureBuildGeometryInfo.pGeometries = &accelerationStructureGeometry;

		uint32_t instance_count = (uint32_t)instances.size();

		VkAccelerationStructureBuildSizesInfoKHR accelerationStructureBuildSizesInfo = {};
		accelerationStructureBuildSizesInfo.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;

		// 注意这里的instance_count不要搞错传1进去，之前的geometryCount是传1
		KVulkanGlobal::vkGetAccelerationStructureBuildSizesKHR(
			KVulkanGlobal::device,
			VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
			&accelerationStructureBuildGeometryInfo,
			&instance_count,
			&accelerationStructureBuildSizesInfo);

		if (accelerationStructureBuildSizesInfo.accelerationStructureSize != m_TopDownAS.sizeInfo.accelerationStructureSize)
		{
			update = false;
			accelerationStructureBuildGeometryInfo.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
		}

		if (!update)
		{
			if (m_TopDownAS.handle)
			{
				vkDestroyBuffer(KVulkanGlobal::device, m_TopDownAS.buffer, nullptr);
				m_TopDownAS.buffer = VK_NULL_HANDEL;
				KVulkanGlobal::vkDestroyAccelerationStructureKHR(KVulkanGlobal::device, m_TopDownAS.handle, nullptr);
				m_TopDownAS.handle = VK_NULL_HANDEL;
				KVulkanHeapAllocator::Free(m_TopDownAS.allocInfo);
			}
			KVulkanInitializer::CreateVkAccelerationStructure(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, accelerationStructureBuildSizesInfo, m_TopDownAS);
			m_TopDownAS.sizeInfo = accelerationStructureBuildSizesInfo;
		}

		ASSERT_RESULT(accelerationStructureBuildSizesInfo.accelerationStructureSize <= m_TopDownAS.sizeInfo.accelerationStructureSize);

		if (update)
		{
			accelerationStructureBuildGeometryInfo.srcAccelerationStructure = m_TopDownAS.handle;
		}
		else
		{
			accelerationStructureBuildGeometryInfo.srcAccelerationStructure = VK_NULL_HANDEL;
		}
		accelerationStructureBuildGeometryInfo.dstAccelerationStructure = m_TopDownAS.handle;

		KVulkanInitializer::BuildTopDownVkAccelerationStructure(accelerationStructureBuildGeometryInfo, accelerationStructureBuildSizesInfo, instance_count);

		if (m_DebugName.c_str())
		{
			KVulkanHelper::DebugUtilsSetObjectName(KVulkanGlobal::device, (uint64_t)m_TopDownAS.handle, VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, m_DebugName.c_str());
		}

		vkDestroyBuffer(KVulkanGlobal::device, instanceBufferHandle, nullptr);
		KVulkanHeapAllocator::Free(instanceAlloc);
	}
	return true;
}

bool KVulkanAccelerationStructure::InitTopDown(const std::vector<BottomASTransformTuple>& bottomASs)
{
	return BuildTopDown(bottomASs, false);
}

bool KVulkanAccelerationStructure::UpdateTopDown(const std::vector<BottomASTransformTuple>& bottomASs)
{
	return BuildTopDown(bottomASs, true);
}

bool KVulkanAccelerationStructure::UnInit()
{
	if (KVulkanGlobal::supportRaytrace)
	{
		ReleaseBLAS(m_BottomUpAS);
		for (auto& batch : m_Batches) ReleaseBLAS(batch.blas);
		m_Batches.clear();

		if (m_TopDownAS.handle != VK_NULL_HANDEL)
		{
			vkDestroyBuffer(KVulkanGlobal::device, m_TopDownAS.buffer, nullptr);
			m_TopDownAS.buffer = VK_NULL_HANDEL;
			KVulkanGlobal::vkDestroyAccelerationStructureKHR(KVulkanGlobal::device, m_TopDownAS.handle, nullptr);
			m_TopDownAS.handle = VK_NULL_HANDEL;
			KVulkanHeapAllocator::Free(m_TopDownAS.allocInfo);
		}
		m_TopDownAS.deviceAddress = VK_NULL_HANDEL;

		for (MaterialBuffer& material : m_Materials)
		{
			KVulkanInitializer::DestroyStorageBuffer(material.buffer, material.allocInfo);
		}
	}

	m_MaterialBuffersMap.clear();
	m_Materials.clear();
	m_Instances.clear();
	m_Textures.clear();
	m_IndexBuffer = nullptr;
	m_VertexBuffer = nullptr;
	m_VertexDeviceAddress = 0;
	m_IndexDeviceAddress = 0;
	m_IndexCount = 0;
	m_Index16Bit = false;

	return true;
}

bool KVulkanAccelerationStructure::SetDebugName(const char* name)
{
	m_DebugName = name;
	if (m_BottomUpAS.handle)
	{
		KVulkanHelper::DebugUtilsSetObjectName(KVulkanGlobal::device, (uint64_t)m_BottomUpAS.handle, VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, "");
	}
	if (m_TopDownAS.handle)
	{
		KVulkanHelper::DebugUtilsSetObjectName(KVulkanGlobal::device, (uint64_t)m_TopDownAS.handle, VK_OBJECT_TYPE_ACCELERATION_STRUCTURE_KHR, "");
	}
	return true;
}