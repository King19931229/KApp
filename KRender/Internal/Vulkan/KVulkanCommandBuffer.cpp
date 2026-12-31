#include "KVulkanCommandBuffer.h"
#include "KVulkanRenderTarget.h"
#include "KVulkanRenderPass.h"
#include "KVulkanPipeline.h"
#include "KVulkanBuffer.h"
#include "KVulkanFrameBuffer.h"
#include "KVulkanQuery.h"
#include "KVulkanGlobal.h"
#include "KVulkanRenderDevice.h"
#include "KVulkanInitializer.h"
#include "KVulkanHelper.h"
#include "KVulkanDebug.h"
#include "Internal/KConstantDefinition.h"
#include "Internal/KFrameProfile.h"
#include <array>

// Owned by a primary command buffer. Its pool block is released only after the
// submitting frame fence signals, so queries can be read without WAIT_BIT.
class KVulkanPassTimer
{
	static constexpr uint32_t Capacity = 512;
	struct Marker
	{
		std::string name;
		uint32_t begin;
		uint32_t end;
		size_t depth;
	};
	VkQueryPool m_Pool = VK_NULL_HANDLE;
	std::string m_Name;
	uint64_t m_Frame = 0;
	uint32_t m_Count = 0;
	std::vector<Marker> m_Markers;
	std::vector<size_t> m_Stack;
	KFrameProfile::Clock::time_point m_Start;

public:
	explicit KVulkanPassTimer(const std::string& name) : m_Name(name)
	{
		VkQueryPoolCreateInfo info{};
		info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
		info.queryType = VK_QUERY_TYPE_TIMESTAMP;
		info.queryCount = Capacity;
		if (vkCreateQueryPool(KVulkanGlobal::device, &info, nullptr, &m_Pool) != VK_SUCCESS)
			m_Pool = VK_NULL_HANDLE;
	}

	~KVulkanPassTimer()
	{
		if (m_Pool) vkDestroyQueryPool(KVulkanGlobal::device, m_Pool, nullptr);
	}

	void Collect()
	{
		if (!m_Count) return;
		std::array<uint64_t, Capacity> ticks;
		if (vkGetQueryPoolResults(KVulkanGlobal::device, m_Pool, 0, m_Count, sizeof(ticks),
			ticks.data(), sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
		{
			const double msPerTick = KVulkanGlobal::deviceProperties.limits.timestampPeriod * 1e-6;
			for (const auto& marker : m_Markers)
			{
				if (marker.end != Capacity)
					KFrameProfile::Record(m_Frame, "GPU", marker.name, marker.depth,
						(ticks[marker.end] - ticks[marker.begin]) * msPerTick);
			}
		}
		m_Count = 0;
		m_Markers.clear();
		m_Stack.clear();
	}

	void Start(VkCommandBuffer cmd, uint64_t frame)
	{
		Collect();
		m_Frame = frame;
		m_Start = KFrameProfile::Clock::now();
		if (m_Pool)
		{
			vkCmdResetQueryPool(cmd, m_Pool, 0, Capacity);
			Begin(cmd, m_Name);
		}
	}

	void Begin(VkCommandBuffer cmd, const std::string& name)
	{
		if (!m_Pool) return;
		// Reserve an end timestamp for every open scope, even when truncated.
		if (m_Count + m_Stack.size() + 2 > Capacity)
		{
			m_Stack.push_back(SIZE_MAX);
			return;
		}
		m_Markers.push_back({ name, m_Count, Capacity, m_Stack.size() });
		m_Stack.push_back(m_Markers.size() - 1);
		vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_Pool, m_Count++);
	}

	void End(VkCommandBuffer cmd)
	{
		if (m_Stack.empty()) return;
		const size_t index = m_Stack.back();
		m_Stack.pop_back();
		if (index == SIZE_MAX) return;
		m_Markers[index].end = m_Count;
		vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_Pool, m_Count++);
	}

	void Finish(VkCommandBuffer cmd)
	{
		End(cmd);
		KFrameProfile::Record(m_Frame, "Record", m_Name, 0,
			std::chrono::duration<double, std::milli>(KFrameProfile::Clock::now() - m_Start).count());
	}
};

KVulkanCommandPool::KVulkanCommandPool()
	: m_CurrentBlockIndex(SIZE_MAX)
	, m_QueueFamilyIndex(0)
	, m_Flags(0)
	, m_ResetMode(CBR_RESET_POOL)
{
}

KVulkanCommandPool::~KVulkanCommandPool()
{
	assert(m_Blocks.empty());
}

bool KVulkanCommandPool::Init(QueueCategory queue, uint32_t index, CommmandBufferReset resetMode)
{
	ASSERT_RESULT(UnInit());

	ASSERT_RESULT(KVulkanGlobal::deviceReady);

	const std::vector<uint32_t>* queueFamilyIndices = nullptr;

	switch (queue)
	{
		case QUEUE_GRAPHICS:
		case QUEUE_PRESENT:
			queueFamilyIndices = &KVulkanGlobal::graphicsFamilyIndices;
			break;
		case QUEUE_COMPUTE:
			queueFamilyIndices = &KVulkanGlobal::computeFamilyIndices;
			break;
		case QUEUE_TRANSFER:
			queueFamilyIndices = &KVulkanGlobal::transferFamilyIndices;
			break;
		default:
			assert(false && "impossible to reach");
			break;
	}

	assert(queueFamilyIndices && index < queueFamilyIndices->size());
	if (!queueFamilyIndices || index >= queueFamilyIndices->size())
	{
		return false;
	}

	VkCommandPoolCreateFlags flags = 0;

	switch (resetMode)
	{
		case CBR_RESET_INDIVIDUALLY:
			flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
			break;
		case CBR_RESET_ALLOCATE_FREE:
		case CBR_RESET_POOL:
		default:
			flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
			break;
	}

	m_QueueFamilyIndex = (*queueFamilyIndices)[index];
	m_QueueCategory = queue;
	m_Flags = flags;
	m_ResetMode = resetMode;
	CreateBlock();
	static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice)->RegisterCommandPool(this);
	return true;
}

KVulkanCommandPool::PoolBlock& KVulkanCommandPool::CreateBlock()
{
	m_Blocks.emplace_back();
	PoolBlock& block = m_Blocks.back();
	VkCommandPoolCreateInfo poolInfo = {};
	poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	poolInfo.queueFamilyIndex = m_QueueFamilyIndex;
	poolInfo.flags = m_Flags;
	VK_ASSERT_RESULT(vkCreateCommandPool(KVulkanGlobal::device, &poolInfo, nullptr, &block.pool));
	if (!m_Name.empty())
	{
		KVulkanHelper::DebugUtilsSetObjectName(KVulkanGlobal::device, (uint64_t)block.pool, VK_OBJECT_TYPE_COMMAND_POOL, (m_Name + "_" + std::to_string(m_Blocks.size() - 1)).c_str());
	}
	return block;
}

bool KVulkanCommandPool::UnInit()
{
	if (KRenderGlobal::RenderDevice) static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice)->UnRegisterCommandPool(this);
	for (PoolBlock& block : m_Blocks)
	{
		for (IKCommandBufferPtr& buffer : block.primary.buffers) static_cast<KVulkanCommandBuffer*>(buffer.get())->UnInit();
		for (IKCommandBufferPtr& buffer : block.secondary.buffers) static_cast<KVulkanCommandBuffer*>(buffer.get())->UnInit();
		block.primary.buffers.clear();
		block.secondary.buffers.clear();
		if (KRenderGlobal::RenderDevice)
		{
			KVulkanRenderDevice* vulkanDevice = static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice);
			vulkanDevice->GetDescriptorManager().ReleaseCommandPool(block.pool);
		}
		vkDestroyCommandPool(KVulkanGlobal::device, block.pool, nullptr);
	}
	m_Blocks.clear();
	m_CurrentBlockIndex = SIZE_MAX;
	return true;
}

IKCommandBufferPtr KVulkanCommandPool::Request(CommandBufferLevel level)
{
	const uint64_t frameNum = KRenderGlobal::CurrentFrameNum;
	PoolBlock* selected = nullptr;
	PoolBlock* available = nullptr;
	for (PoolBlock& block : m_Blocks)
	{
		if (block.occupied && block.frameNum == frameNum)
		{
			selected = &block;
			break;
		}
		if (!block.occupied && !available) available = &block;
	}
	if (!selected)
	{
		selected = available ? available : &CreateBlock();
		selected->frameNum = frameNum;
		selected->occupied = true;
	}
	m_CurrentBlockIndex = static_cast<size_t>(selected - m_Blocks.data());
	IKCommandBufferPtr buffer = nullptr;
	BufferUsage& usage = level == CBL_PRIMARY ? selected->primary : selected->secondary;
	if (usage.currentActive < usage.buffers.size())
	{
		buffer = usage.buffers[usage.currentActive++];
	}
	else
	{
		KVulkanCommandBuffer* vulkanCommandBuffer = KNEW KVulkanCommandBuffer();
		vulkanCommandBuffer->Init(selected->pool, level);
		if (level == CBL_PRIMARY && KFrameProfile::Enabled() &&
			KVulkanGlobal::deviceProperties.limits.timestampComputeAndGraphics &&
			(m_QueueCategory == QUEUE_GRAPHICS || m_QueueCategory == QUEUE_COMPUTE))
		{
			vulkanCommandBuffer->m_Timer = std::make_unique<KVulkanPassTimer>(m_Name);
		}
		if (!m_Name.empty())
		{
			vulkanCommandBuffer->SetDebugName((m_Name + "_CommandBuffer_" + std::to_string(usage.buffers.size())).c_str());
		}
		buffer = IKCommandBufferPtr(vulkanCommandBuffer);
		usage.buffers.push_back(buffer);
		++usage.currentActive;
	}
	static_cast<KVulkanCommandBuffer*>(buffer.get())->m_FrameNum = frameNum;
	static_cast<KVulkanCommandBuffer*>(buffer.get())->m_QueueCategory = m_QueueCategory;
	return buffer;
}

bool KVulkanCommandPool::SetDebugName(const char* name)
{
	m_Name = name;
	size_t index = 0;
	for (PoolBlock& block : m_Blocks)
	{
		KVulkanHelper::DebugUtilsSetObjectName(KVulkanGlobal::device, (uint64_t)block.pool, VK_OBJECT_TYPE_COMMAND_POOL, (m_Name + "_" + std::to_string(index++)).c_str());
	}
	return !m_Blocks.empty();
}

void KVulkanCommandPool::BufferUsage::Reset(CommmandBufferReset resetMode)
{
	if (resetMode == CBR_RESET_INDIVIDUALLY)
	{
		for (IKCommandBufferPtr buffer : buffers)
		{
			((KVulkanCommandBuffer*)(buffer.get()))->Reset(resetMode);
		}
	}
	else if(resetMode == CBR_RESET_ALLOCATE_FREE)
	{
		for (IKCommandBufferPtr buffer : buffers)
		{
			((KVulkanCommandBuffer*)(buffer.get()))->UnInit();
		}
		buffers.clear();
	}
	currentActive = 0;
}

void KVulkanCommandPool::Reset(PoolBlock& block)
{
	if (m_ResetMode == CBR_RESET_POOL)
	{
		VK_ASSERT_RESULT(vkResetCommandPool(KVulkanGlobal::device, block.pool, 0));
	}
	block.primary.Reset(m_ResetMode);
	block.secondary.Reset(m_ResetMode);
	block.occupied = false;
}

bool KVulkanCommandPool::Reset()
{
	if (m_CurrentBlockIndex < m_Blocks.size() && m_Blocks[m_CurrentBlockIndex].occupied) Reset(m_Blocks[m_CurrentBlockIndex]);
	m_CurrentBlockIndex = SIZE_MAX;
	return false;
}

void KVulkanCommandPool::RecycleFrameAllocations(uint64_t completedFrame)
{
	for (size_t index = 0; index < m_Blocks.size(); ++index)
	{
		PoolBlock& block = m_Blocks[index];
		if (block.occupied && block.frameNum <= completedFrame)
		{
			if (KFrameProfile::Enabled())
			{
				for (auto& buffer : block.primary.buffers)
				{
					auto& timer = static_cast<KVulkanCommandBuffer*>(buffer.get())->m_Timer;
					if (timer) timer->Collect();
				}
			}
			Reset(block);
			if (m_CurrentBlockIndex == index) m_CurrentBlockIndex = SIZE_MAX;
		}
	}
}

KVulkanCommandBuffer::KVulkanCommandBuffer()
	: m_CommandBuffer(VK_NULL_HANDLE)
	, m_ParentPool(VK_NULL_HANDLE)
	, m_FrameNum(0)
	, m_CommandLevel(VK_COMMAND_BUFFER_LEVEL_MAX_ENUM)
{
}

KVulkanCommandBuffer::~KVulkanCommandBuffer()
{
}

bool KVulkanCommandBuffer::Init(VkCommandPool pool, CommandBufferLevel level)
{
	ASSERT_RESULT(UnInit());
	ASSERT_RESULT(KVulkanGlobal::deviceReady);
	m_ParentPool = pool;
	ASSERT_RESULT(m_ParentPool != VK_NULL_HANDLE);
	VkCommandBufferAllocateInfo allocInfo = {};
	allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	switch (level)
	{
	case CBL_PRIMARY:
		m_CommandLevel = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		break;
	case CBL_SECONDARY:
		m_CommandLevel = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
		break;
	default:
		assert(false && "impossible to reach");
		break;
	}

	allocInfo.level = m_CommandLevel;
	allocInfo.commandBufferCount = 1;
	allocInfo.commandPool = m_ParentPool;
	VK_ASSERT_RESULT(vkAllocateCommandBuffers(KVulkanGlobal::device, &allocInfo, &m_CommandBuffer));
	m_FrameNum = KRenderGlobal::CurrentFrameNum;
	return true;
}

bool KVulkanCommandBuffer::UnInit()
{
	m_Timer.reset();
	if (m_CommandBuffer != VK_NULL_HANDLE)
	{
		ASSERT_RESULT(KVulkanGlobal::deviceReady);
		vkFreeCommandBuffers(KVulkanGlobal::device, m_ParentPool, 1, &m_CommandBuffer);
		m_CommandBuffer = VK_NULL_HANDLE;
	}
	m_ParentPool = VK_NULL_HANDLE;
	ResetDrawRecording();
	m_CommandLevel = VK_COMMAND_BUFFER_LEVEL_MAX_ENUM;
	return true;
}

bool KVulkanCommandBuffer::Reset(CommmandBufferReset resetMode)
{
	if (resetMode == CBR_RESET_INDIVIDUALLY && m_CommandBuffer != VK_NULL_HANDLE)
	{
		VK_ASSERT_RESULT(vkResetCommandBuffer(m_CommandBuffer, VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT));
	}
	return true;
}

bool KVulkanCommandBuffer::SetDebugName(const char* name)
{
	if (m_CommandBuffer != VK_NULL_HANDLE)
	{
		KVulkanHelper::DebugUtilsSetObjectName(KVulkanGlobal::device, (uint64_t)m_CommandBuffer, VK_OBJECT_TYPE_COMMAND_BUFFER, name);
		return true;
	}
	return false;
}

bool KVulkanCommandBuffer::ComputeReadVisible(const VkImageMemoryBarrier& read) const
{
	const auto& range = read.subresourceRange;
	for (const auto& write : m_VisibleImages)
	{
		const auto& covered = write.subresourceRange;
		if (write.image == read.image && write.newLayout == read.oldLayout &&
			covered.aspectMask == range.aspectMask && covered.baseArrayLayer == range.baseArrayLayer &&
			covered.layerCount == range.layerCount && covered.baseMipLevel == range.baseMipLevel &&
			covered.levelCount >= range.levelCount && (write.dstAccessMask & read.dstAccessMask) == read.dstAccessMask)
		{
			return true;
		}
	}
	return false;
}

bool KVulkanCommandBuffer::ComputeReadVisible(const VkBufferMemoryBarrier& read) const
{
	for (const auto& write : m_VisibleBuffers)
	{
		if (write.buffer == read.buffer && write.offset == read.offset && write.size >= read.size &&
			(write.dstAccessMask & read.dstAccessMask) == read.dstAccessMask)
		{
			return true;
		}
	}
	return false;
}

VkCommandBuffer KVulkanCommandBuffer::GetVkHandle()
{
	m_VisibleBuffers.clear();
	m_VisibleImages.clear();
	return m_CommandBuffer;
}

void KVulkanCommandBuffer::Draw(PrimitiveTopology topology, uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance)
{
	vkCmdDraw(GetVkHandle(), vertexCount, instanceCount, firstVertex, firstInstance);
	RecordDirectDraw(topology, vertexCount, instanceCount);
}

void KVulkanCommandBuffer::DrawIndexed(PrimitiveTopology topology, uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance)
{
	vkCmdDrawIndexed(GetVkHandle(), indexCount, instanceCount, firstIndex, vertexOffset, firstInstance);
	RecordDirectDraw(topology, indexCount, instanceCount);
}

bool KVulkanCommandBuffer::SetViewport(const KViewPortArea& area)
{	
	VkCommandBuffer commandBuffer = GetVkHandle();

	if (commandBuffer != VK_NULL_HANDLE)
	{
		// 设置视口与裁剪
		VkOffset2D offset = { (int32_t)area.x, (int32_t)area.y };
		VkExtent2D extent = { area.width, area.height };

		VkRect2D scissorRect = { offset, extent };
		VkViewport viewPort =
		{
			(float)offset.x,
			(float)offset.y,
			(float)extent.width,
			(float)extent.height,
			0.0f,
			1.0f
		};

		vkCmdSetViewport(commandBuffer, 0, 1, &viewPort);
		vkCmdSetScissor(commandBuffer, 0, 1, &scissorRect);

		return true;
	}
	return false;
}

bool KVulkanCommandBuffer::SetDepthBias(float depthBiasConstant, float depthBiasClamp, float depthBiasSlope)
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	if(commandBuffer != VK_NULL_HANDLE)
	{
		vkCmdSetDepthBias(commandBuffer, depthBiasConstant, depthBiasClamp, depthBiasSlope);
		return true;
	}
	return false;
}

bool KVulkanCommandBuffer::Render(const KRenderCommand& command)
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	if(commandBuffer != VK_NULL_HANDLE)
	{
		if(!command.Complete())
		{
			assert(false && "render command is not complete. check the logic");
			return false;
		}

		KVulkanPipeline* vulkanPipeline = (KVulkanPipeline*)command.pipeline.get();
		KVulkanPipelineHandle* pipelineHandle = (KVulkanPipelineHandle*)command.pipelineHandle.get();

		KVULKAN_GRAPHICS_SCOPE(vulkanPipeline);

		VkPipeline pipeline = pipelineHandle->GetVkPipeline();
		const PrimitiveTopology topology = pipelineHandle->GetPrimitiveTopology();
		VkPipelineLayout pipelineLayout = pipelineHandle->GetLayoutHandle();

#ifdef VK_EXT_descriptor_buffer
		const VkDeviceSize descriptorStride = pipelineHandle->GetDescriptorBufferStride();
		if (descriptorStride)
		{
			if (pipeline == VK_NULL_HANDLE) return false;
			auto& descriptorBuffer = static_cast<KVulkanRenderDevice*>(KRenderGlobal::RenderDevice)->GetDescriptorBuffer();
			if (descriptorStride > m_DescriptorRange.end - m_DescriptorRange.next)
			{
				m_DescriptorRange = descriptorBuffer.Reserve(m_FrameNum, descriptorStride);
			}
			if (!m_DescriptorRange.mapped)
			{
				KRenderGlobal::RequestDescriptorSetFallback("Could not grow Vulkan descriptor buffer");
				return false;
			}
			const VkDeviceSize offset = m_DescriptorRange.next;
			if (!vulkanPipeline->WriteDescriptorBuffer(command, m_FrameNum, m_DescriptorRange.mapped + offset))
			{
				KRenderGlobal::RequestDescriptorSetFallback("Could not write Vulkan graphics descriptor buffer");
				return false;
			}
			m_DescriptorRange.next += descriptorStride;
			if (m_BoundDescriptorBuffer != m_DescriptorRange.address)
			{
				descriptorBuffer.Bind(commandBuffer, m_DescriptorRange.address);
				m_BoundDescriptorBuffer = m_DescriptorRange.address;
			}
			descriptorBuffer.SetOffset(commandBuffer, pipelineLayout, offset);
		}
		else
#endif
		{
			uint32_t dynamicBufferCount = (uint32_t)command.dynamicConstantUsages.size();

			std::vector<const KDynamicConstantBufferUsage*> dynamicUsages;
			dynamicUsages.resize(dynamicBufferCount);
			for (uint32_t i = 0; i < dynamicBufferCount; ++i)
			{
				dynamicUsages[i] = &command.dynamicConstantUsages[i];
			}

			if (dynamicUsages.size() > 1)
			{
				std::sort(dynamicUsages.begin(), dynamicUsages.end(), [](const KDynamicConstantBufferUsage* lhs, const KDynamicConstantBufferUsage* rhs)
				{
					assert(lhs->binding != rhs->binding);
					return lhs->binding < rhs->binding;
				});
			}

			std::vector<uint32_t> dynamicOffsets;
			dynamicOffsets.resize(dynamicBufferCount);
			for (uint32_t i = 0; i < dynamicBufferCount; ++i)
			{
				dynamicOffsets[i] = (uint32_t)dynamicUsages[i]->offset;
			}

			const KStorageBufferUsage* storageUsages[SBT_COUNT] = {};
			uint32_t storageBufferCount = 0;
			for (size_t i = 0; i < command.meshStorageUsages.size(); ++i)
			{
				storageUsages[storageBufferCount++] = &(command.meshStorageUsages[i]);
			}

			VkDescriptorSet descriptorSet = vulkanPipeline->AllocDescriptorSet(command.threadIndex, m_ParentPool,
				dynamicUsages.data(), dynamicBufferCount, storageUsages, storageBufferCount);
			if (pipeline == VK_NULL_HANDLE || descriptorSet == VK_NULL_HANDLE)
			{
				return false;
			}

			// 先绑定描述符，避免 GPUAV 覆盖上一笔绘制的检查记录
			vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &descriptorSet, dynamicBufferCount, dynamicOffsets.data());
		}
		// 绑定管线
		vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);

		// 绑定顶点缓冲
		VkBuffer vertexBuffers[32] = {0};
		VkDeviceSize offsets[32] = {0};

		// 间接缓冲
		VkBuffer indirectBuffer = VK_NULL_HANDEL;
		if (command.indirectArgsBuffer)
		{
			indirectBuffer = ((KVulkanStorageBuffer*)command.indirectArgsBuffer.get())->GetVulkanHandle();
		}

		uint32_t vertexBufferCount = command.vertexData ? static_cast<uint32_t>(command.vertexData->vertexBuffers.size()) : 0;

		assert(vertexBufferCount < 32);

		for(uint32_t i = 0; i < vertexBufferCount; ++i)
		{
			IKVertexBufferPtr vertexBuffer = command.vertexData->vertexBuffers[i];
			ASSERT_RESULT(vertexBuffer);
			vertexBuffers[i] = ((KVulkanVertexBuffer*)vertexBuffer.get())->GetVulkanHandle();
			offsets[i] = 0;
		}

		if (command.indexDraw)
		{
			KVulkanIndexBuffer* vulkanIndexBuffer = ((KVulkanIndexBuffer*)command.indexData->indexBuffer.get());
			vkCmdBindIndexBuffer(commandBuffer, vulkanIndexBuffer->GetVulkanHandle(), 0, vulkanIndexBuffer->GetVulkanIndexType());
		}

		if (command.meshShaderDraw)
		{
			if (command.indirectArgsBuffer)
			{
				KVulkanGlobal::vkCmdDrawMeshTasksIndirectEXT(commandBuffer, indirectBuffer, command.indirectOffset * sizeof(VkDrawMeshTasksIndirectCommandEXT), command.indirectCount, sizeof(VkDrawMeshTasksIndirectCommandEXT));
			}
			else
			{
				KVulkanGlobal::vkCmdDrawMeshTasksEXT(commandBuffer, command.meshData->groupCountX, command.meshData->groupCountY, command.meshData->groupCountZ);
			}
		}
		else
		{
			if (command.instanceDraw)
			{
				assert(!command.indirectDraw);
				uint32_t instanceSlot = vertexBufferCount++;

				for (const KInstanceBufferUsage& instanceUsage : command.instanceUsages)
				{
					IKVertexBufferPtr instanceBuffer = instanceUsage.buffer;
					ASSERT_RESULT(instanceBuffer);
					vertexBuffers[instanceSlot] = ((KVulkanVertexBuffer*)instanceBuffer.get())->GetVulkanHandle();
					offsets[instanceSlot] = 0;
					vkCmdBindVertexBuffers(commandBuffer, 0, vertexBufferCount, vertexBuffers, offsets);

					uint32_t instanceStart = static_cast<uint32_t>(instanceUsage.start);
					uint32_t instanceCount = static_cast<uint32_t>(instanceUsage.count);
					if (command.indexDraw)
					{
						DrawIndexed(topology, command.indexData->indexCount, instanceCount, command.indexData->indexStart, 0, instanceStart);
					}
					else
					{
						Draw(topology, command.vertexData->vertexCount, instanceCount, command.vertexData->vertexStart, instanceStart);
					}
				}
			}
			else
			{
				if (vertexBufferCount > 0)
				{
					vkCmdBindVertexBuffers(commandBuffer, 0, vertexBufferCount, vertexBuffers, offsets);
				}

				if (command.indexDraw)
				{
					if (command.indirectArgsBuffer)
					{
						vkCmdDrawIndexedIndirect(commandBuffer, indirectBuffer, command.indirectOffset * sizeof(VkDrawIndexedIndirectCommand), command.indirectCount, sizeof(VkDrawIndexedIndirectCommand));
					}
					else
					{
						DrawIndexed(topology, command.indexData->indexCount, 1, command.indexData->indexStart, 0, 0);
					}
				}
				else
				{
					if (command.indirectArgsBuffer)
					{
						vkCmdDrawIndirect(commandBuffer, indirectBuffer, command.indirectOffset * sizeof(VkDrawIndirectCommand), command.indirectCount, sizeof(VkDrawIndirectCommand));
					}
					else
					{
						Draw(topology, command.vertexData->vertexCount, 1, command.vertexData->vertexStart, 0);
					}
				}
			}
		}

		return true;
	}
	return false;
}

bool KVulkanCommandBuffer::Execute(IKCommandBufferPtr buffer)
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	assert(commandBuffer != VK_NULL_HANDLE);
	assert(m_CommandLevel == VK_COMMAND_BUFFER_LEVEL_PRIMARY);

	auto* secondary = static_cast<KVulkanCommandBuffer*>(buffer.get());
	VkCommandBuffer handle = secondary->GetVkHandle();
	VkCommandBufferLevel level = secondary->GetVkBufferLevel();
	if(handle != VK_NULL_HANDLE && level == VK_COMMAND_BUFFER_LEVEL_SECONDARY)
	{
		vkCmdExecuteCommands(commandBuffer, 1, &handle);
#ifdef VK_EXT_descriptor_buffer
		m_BoundDescriptorBuffer = 0;
#endif
		MergeSecondaryDraws(*secondary);
		return true;
	}
	return false;
}

bool KVulkanCommandBuffer::ExecuteAll(KCommandBufferList& commandBuffers)
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	assert(commandBuffer != VK_NULL_HANDLE);
	assert(m_CommandLevel == VK_COMMAND_BUFFER_LEVEL_PRIMARY);

	if (commandBuffer != VK_NULL_HANDLE && m_CommandLevel == VK_COMMAND_BUFFER_LEVEL_PRIMARY)
	{
		if (commandBuffers.size() > 0)
		{
			std::vector<VkCommandBuffer> vkCommandBuffers;
			for (IKCommandBufferPtr buffer : commandBuffers)
			{
				auto* secondary = static_cast<KVulkanCommandBuffer*>(buffer.get());
				VkCommandBuffer handle = secondary->GetVkHandle();
				VkCommandBufferLevel level = secondary->GetVkBufferLevel();
				ASSERT_RESULT(handle != VK_NULL_HANDLE && level == VK_COMMAND_BUFFER_LEVEL_SECONDARY);
				if (handle != VK_NULL_HANDLE && level == VK_COMMAND_BUFFER_LEVEL_SECONDARY)
				{
					vkCommandBuffers.push_back(handle);
					MergeSecondaryDraws(*secondary);
				}
			}
			vkCmdExecuteCommands(commandBuffer, (uint32_t)vkCommandBuffers.size(), vkCommandBuffers.data());
#ifdef VK_EXT_descriptor_buffer
			m_BoundDescriptorBuffer = 0;
#endif
		}
		return true;
	}

	return false;
}

bool KVulkanCommandBuffer::BeginPrimary()
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	assert(commandBuffer != VK_NULL_HANDLE);
	assert(m_CommandLevel == VK_COMMAND_BUFFER_LEVEL_PRIMARY);

	if(commandBuffer != VK_NULL_HANDLE && m_CommandLevel == VK_COMMAND_BUFFER_LEVEL_PRIMARY)
	{
		VkCommandBufferBeginInfo beginInfo = {};
		beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		ResetDrawRecording();
#ifdef VK_EXT_descriptor_buffer
		m_DescriptorRange = {};
		m_BoundDescriptorBuffer = 0;
#endif
		VK_ASSERT_RESULT(vkBeginCommandBuffer(commandBuffer, &beginInfo));
		if (m_Timer) m_Timer->Start(commandBuffer, m_FrameNum);
		return true;
	}

	return false;
}

bool KVulkanCommandBuffer::BeginSecondary(IKRenderPassPtr renderPass)
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	assert(commandBuffer != VK_NULL_HANDLE);
	assert(m_CommandLevel == VK_COMMAND_BUFFER_LEVEL_SECONDARY);

	if (commandBuffer != VK_NULL_HANDLE && m_CommandLevel == VK_COMMAND_BUFFER_LEVEL_SECONDARY)
	{
		KVulkanRenderPass* vulkanRenderPass = (KVulkanRenderPass*)renderPass.get();

		VkCommandBufferInheritanceInfo inheritanceInfo = {};
		inheritanceInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
		inheritanceInfo.renderPass = vulkanRenderPass->GetVkRenderPass();
		inheritanceInfo.framebuffer = vulkanRenderPass->GetVkFrameBuffer();
		inheritanceInfo.occlusionQueryEnable = VK_TRUE;
		inheritanceInfo.queryFlags = 0;

		// 命令开始时候创建需要一个命令开始信息
		VkCommandBufferBeginInfo beginInfo = {};
		beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT | VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT;
		beginInfo.pInheritanceInfo = &inheritanceInfo;

		ResetDrawRecording();
#ifdef VK_EXT_descriptor_buffer
		m_DescriptorRange = {};
		m_BoundDescriptorBuffer = 0;
#endif
		VK_ASSERT_RESULT(vkBeginCommandBuffer(commandBuffer, &beginInfo));

		return true;
	}
	return false;
}

bool KVulkanCommandBuffer::BeginRenderPass(IKRenderPassPtr renderPass, SubpassContents content, KDrawStatsStageId statsStage)
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	assert(renderPass);
	assert(commandBuffer != VK_NULL_HANDLE);
	if (commandBuffer != VK_NULL_HANDLE)
	{
		KVulkanRenderPass* vulkanRenderPass = (KVulkanRenderPass*)renderPass.get();

		VkRenderPassBeginInfo renderPassInfo = {};
		renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
		// 指定渲染通道
		renderPassInfo.renderPass = vulkanRenderPass->GetVkRenderPass();
		// 指定帧缓冲
		renderPassInfo.framebuffer = vulkanRenderPass->GetVkFrameBuffer();

		const KViewPortArea& area = renderPass->GetViewPort();
		renderPassInfo.renderArea.offset = { (int32_t)area.x, (int32_t)area.y };
		renderPassInfo.renderArea.extent = { area.width, area.height };

		m_DynamicRendering = vulkanRenderPass->UsesDynamicRendering();
		if (m_DynamicRendering)
		{
			assert(content == SUBPASS_CONTENTS_INLINE);
			vulkanRenderPass->BeginInlineColor(commandBuffer, renderPassInfo.renderArea);
			BeginRenderPassDrawStats(statsStage);
			return true;
		}

		KVulkanRenderPass::VkClearValueArray clearValues = {};
		// 注意清理缓冲值的顺序要和RenderPass绑定Attachment的顺序一致

		renderPassInfo.clearValueCount = vulkanRenderPass->GetVkClearValues(clearValues);
		renderPassInfo.pClearValues = renderPassInfo.clearValueCount ? clearValues.data() : nullptr;

		VkSubpassContents subpassContents = VK_SUBPASS_CONTENTS_MAX_ENUM;
		switch (content)
		{
			case SUBPASS_CONTENTS_INLINE:
				subpassContents = VK_SUBPASS_CONTENTS_INLINE;
				break;
			case SUBPASS_CONTENTS_SECONDARY:
				subpassContents = VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS;
				break;
			default:
				assert(false && "unable to reach");
				break;
		}

		vkCmdBeginRenderPass(commandBuffer, &renderPassInfo, subpassContents);

		BeginRenderPassDrawStats(statsStage);

		return true;
	}
	return false;
}

bool KVulkanCommandBuffer::ClearColor(uint32_t attachment, const KViewPortArea& area, const KClearColor& color)
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	VkClearValue clearValue;
	VkClearAttachment clearAttachment;

	clearValue.color.float32[0] = color.r;
	clearValue.color.float32[1] = color.g;
	clearValue.color.float32[2] = color.b;
	clearValue.color.float32[3] = color.a;

	clearAttachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	clearAttachment.colorAttachment = attachment;
	clearAttachment.clearValue = clearValue;

	VkClearRect clearRect;
	clearRect.baseArrayLayer = 0;
	clearRect.layerCount = 1;
	clearRect.rect.offset = { (int32_t)area.x, (int32_t)area.y };
	clearRect.rect.extent = { area.width, area.height };

	vkCmdClearAttachments(commandBuffer, 1, &clearAttachment, 1, &clearRect);

	return true;
}

bool KVulkanCommandBuffer::ClearDepthStencil(const KViewPortArea& area, const KClearDepthStencil& depthStencil)
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	VkClearValue clearValue;
	VkClearAttachment clearAttachment;

	clearValue.depthStencil.depth = depthStencil.depth;
	clearValue.depthStencil.stencil = depthStencil.stencil;

	clearAttachment.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
	clearAttachment.colorAttachment = 0;
	clearAttachment.clearValue = clearValue;

	VkClearRect clearRect;
	clearRect.baseArrayLayer = 0;
	clearRect.layerCount = 1;
	clearRect.rect.offset = { (int32_t)area.x, (int32_t)area.y };
	clearRect.rect.extent = { area.width, area.height };

	vkCmdClearAttachments(commandBuffer, 1, &clearAttachment, 1, &clearRect);

	return true;
}

bool KVulkanCommandBuffer::EndRenderPass()
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	assert(commandBuffer != VK_NULL_HANDLE);
	if(commandBuffer != VK_NULL_HANDLE)
	{
#ifdef VK_KHR_dynamic_rendering
		if (m_DynamicRendering)
		{
			KVulkanGlobal::endRendering(commandBuffer);
			m_DynamicRendering = false;
		}
		else
#endif
		{
			vkCmdEndRenderPass(commandBuffer);
		}
		EndRenderPassDrawStats();
		return true;
	}
	return false;
}

bool KVulkanCommandBuffer::BeginDebugMarker(const std::string& marker, const glm::vec4& color)
{
	VkCommandBuffer commandBuffer = m_CommandBuffer;
	if (m_Timer) m_Timer->Begin(commandBuffer, marker);
#ifdef VK_USE_DEBUG_UTILS_AS_DEBUG_MARKER
	KVulkanHelper::DebugUtilsBeginRegion(commandBuffer, marker.c_str(), color);
#else
	KVulkanHelper::DebugMarkerBeginRegion(commandBuffer, marker.c_str(), color);
#endif
	return true;
}

bool KVulkanCommandBuffer::EndDebugMarker()
{
	VkCommandBuffer commandBuffer = m_CommandBuffer;
	if (m_Timer) m_Timer->End(commandBuffer);
#ifdef VK_USE_DEBUG_UTILS_AS_DEBUG_MARKER
	KVulkanHelper::DebugUtilsEndRegion(commandBuffer);
#else
	KVulkanHelper::DebugMarkerEndRegion(commandBuffer);
#endif
	return true;
}

bool KVulkanCommandBuffer::End()
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	assert(commandBuffer != VK_NULL_HANDLE);
	if(commandBuffer != VK_NULL_HANDLE)
	{
		assert(!HasOpenDrawStatsScopes());
		if (m_Timer) m_Timer->Finish(commandBuffer);
		VK_ASSERT_RESULT(vkEndCommandBuffer(commandBuffer));
		return true;
	}
	return false;
}

bool KVulkanCommandBuffer::Flush()
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	assert(commandBuffer != VK_NULL_HANDLE);
	if (commandBuffer != VK_NULL_HANDLE)
	{
		VkSubmitInfo submitInfo = {};
		submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
		submitInfo.commandBufferCount = 1;
		submitInfo.pCommandBuffers = &commandBuffer;

		VkFenceCreateInfo fenceInfo = {};
		fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
		fenceInfo.flags = VK_FLAGS_NONE;
		fenceInfo.pNext = nullptr;

		VkFence fence;

		VK_ASSERT_RESULT(vkCreateFence(KVulkanGlobal::device, &fenceInfo, nullptr, &fence));
		// Wait for the fence to signal that command buffer has finished executing
		uint64_t submissionId = 0;
		const VkResult result = KVulkanGlobal::QueueSubmit(KVulkanGlobal::graphicsQueues[0], 1, &submitInfo, fence, &submissionId);
		VK_ASSERT_RESULT(result);
		if (result == VK_SUCCESS)
		{
			ReportSubmittedDraws();
			VK_ASSERT_RESULT(KVulkanGlobal::WaitForFence(fence, DEFAULT_FENCE_TIMEOUT, submissionId));
		}
		vkDestroyFence(KVulkanGlobal::device, fence, nullptr);

		return result == VK_SUCCESS;
	}
	return false;
}

bool KVulkanCommandBuffer::BeginQuery(IKQueryPtr query)
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	if (query)
	{
		KVulkanQuery* vulkanQuery = (KVulkanQuery*)query.get();
		vulkanQuery->Begin(commandBuffer);
		return true;
	}
	return false;
}

bool KVulkanCommandBuffer::EndQuery(IKQueryPtr query)
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	if (query)
	{
		KVulkanQuery* vulkanQuery = (KVulkanQuery*)query.get();
		vulkanQuery->End(commandBuffer);
		return true;
	}
	return false;
}

bool KVulkanCommandBuffer::ResetQuery(IKQueryPtr query)
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	if (query)
	{
		KVulkanQuery* vulkanQuery = (KVulkanQuery*)query.get();
		vulkanQuery->Reset(commandBuffer);
		return true;
	}
	return false;
}

bool KVulkanCommandBuffer::UpdateStorageBuffer(const IKStorageBufferPtr& storageBuffer, const void* data, uint64_t offset, uint64_t size)
{
	KVulkanStorageBuffer* buffer = static_cast<KVulkanStorageBuffer*>(storageBuffer.get());
	return buffer && buffer->RecordUpload(*this, data, offset, size);
}

bool KVulkanCommandBuffer::TransitionIndirect(IKStorageBufferPtr buf)
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	if (buf)
	{
		KVulkanStorageBuffer* storageBuffer = static_cast<KVulkanStorageBuffer*>(buf.get());
		VkBuffer indirectBuf = storageBuffer->GetVulkanHandle();
		VkDeviceSize indirectSize = storageBuffer->GetBufferSize();

		KVulkanInitializer::TransitionBufferCmdBuffer(indirectBuf, indirectSize,
			VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
			VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT, commandBuffer);

		return true;
	}
	return false;
}

bool KVulkanCommandBuffer::PipelineMemoryBarrier(PipelineStages srcStages, PipelineStages dstStages)
{
	VkPipelineStageFlags vkSrcStages = 0;
	VkPipelineStageFlags vkDstStages = 0;
	ASSERT_RESULT(KVulkanHelper::PipelineStagesToVkPipelineStageFlags(srcStages, vkSrcStages));
	ASSERT_RESULT(KVulkanHelper::PipelineStagesToVkPipelineStageFlags(dstStages, vkDstStages));
	VkMemoryBarrier barrier = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
	barrier.srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	vkCmdPipelineBarrier(GetVkHandle(), vkSrcStages, vkDstStages, 0, 1, &barrier, 0, nullptr, 0, nullptr);
	return true;
}

bool KVulkanCommandBuffer::Transition(IKFrameBufferPtr buf, PipelineStages srcStages, PipelineStages dstStages, ImageLayout oldLayout, ImageLayout newLayout)
{
	if (buf)
	{
		return buf->Transition(this, nullptr, nullptr, 0, buf->GetMipmaps(), srcStages, dstStages, oldLayout, newLayout);
	}
	return false;
}

bool KVulkanCommandBuffer::TransitionOwnership(IKFrameBufferPtr buf, IKQueuePtr srcQueue, IKQueuePtr dstQueue, PipelineStages srcStages, PipelineStages dstStages, ImageLayout oldLayout, ImageLayout newLayout)
{
	if (buf)
	{
		return buf->Transition(this, srcQueue.get(), dstQueue.get(), 0, buf->GetMipmaps(), srcStages, dstStages, oldLayout, newLayout);
	}
	return false;
}

bool KVulkanCommandBuffer::TransitionMipmap(IKFrameBufferPtr buf, uint32_t mipmap, PipelineStages srcStages, PipelineStages dstStages, ImageLayout oldLayout, ImageLayout newLayout)
{
	if (buf)
	{
		return buf->Transition(this, nullptr, nullptr, mipmap, 1, srcStages, dstStages, oldLayout, newLayout);
	}
	return false;
}

bool KVulkanCommandBuffer::Blit(IKFrameBufferPtr src, IKFrameBufferPtr dest)
{
	VkCommandBuffer commandBuffer = GetVkHandle();
	if (src && dest)
	{
		KVulkanFrameBuffer* srcBuffer = (KVulkanFrameBuffer*)src.get();
		KVulkanFrameBuffer* destBuffer = (KVulkanFrameBuffer*)dest.get();

		// Linear readback images need transfer support, not blit support.
		if (dest->IsReadback() && !src->IsDepthStencil() && srcBuffer->GetForamt() == destBuffer->GetForamt() &&
			src->GetWidth() == dest->GetWidth() && src->GetHeight() == dest->GetHeight() && src->GetDepth() == dest->GetDepth())
		{
			VkImageCopy copy = {};
			copy.srcSubresource = copy.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
			copy.extent = { src->GetWidth(), src->GetHeight(), src->GetDepth() };
			vkCmdCopyImage(commandBuffer, srcBuffer->GetImage(), srcBuffer->GetImageLayout(),
				destBuffer->GetImage(), destBuffer->GetImageLayout(), 1, &copy);
			return true;
		}

		VkImageBlit blit = {};

		VkOffset3D srcOffsets[] = { { 0, 0, 0 },{ (int32_t)srcBuffer->GetWidth(), (int32_t)srcBuffer->GetHeight(), (int32_t)srcBuffer->GetDepth() } };
		blit.srcOffsets[0] = srcOffsets[0];
		blit.srcOffsets[1] = srcOffsets[1];

		blit.srcSubresource.aspectMask = srcBuffer->IsDepthStencil() ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
		blit.srcSubresource.mipLevel = 0;
		blit.srcSubresource.baseArrayLayer = 0;
		blit.srcSubresource.layerCount = 1;

		VkOffset3D dstOffsets[] = { { 0, 0, 0 },{ (int32_t)destBuffer->GetWidth(), (int32_t)destBuffer->GetHeight(), (int32_t)destBuffer->GetDepth() } };
		blit.dstOffsets[0] = dstOffsets[0];
		blit.dstOffsets[1] = dstOffsets[1];

		blit.dstSubresource.aspectMask = destBuffer->IsDepthStencil() ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
		blit.dstSubresource.mipLevel = 0;
		blit.dstSubresource.baseArrayLayer = 0;
		blit.dstSubresource.layerCount = 1;

		vkCmdBlitImage(commandBuffer,
			srcBuffer->GetImage(), srcBuffer->GetImageLayout(),
			destBuffer->GetImage(), destBuffer->GetImageLayout(),
			1, &blit,
			VK_FILTER_NEAREST);

		return true;
	}
	return false;
}
