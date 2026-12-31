#pragma once
#include "Internal/KCommandBufferBase.h"
#include "KVulkanConfig.h"
#include "KVulkanDescriptorBuffer.h"
#include <vector>
#include <memory>

class KVulkanCommandPool : public IKCommandPool
{
protected:
	struct BufferUsage
	{
		std::vector<IKCommandBufferPtr> buffers;
		size_t currentActive;
		BufferUsage()
		{
			currentActive = 0;
		}
		void Reset(CommmandBufferReset resetMode);
	};
	struct PoolBlock
	{
		VkCommandPool pool = VK_NULL_HANDLE;
		BufferUsage primary;
		BufferUsage secondary;
		uint64_t frameNum = 0;
		bool occupied = false;
	};
	std::vector<PoolBlock> m_Blocks;
	size_t m_CurrentBlockIndex;
	uint32_t m_QueueFamilyIndex;
	QueueCategory m_QueueCategory = QUEUE_GRAPHICS;
	VkCommandPoolCreateFlags m_Flags;
	PoolBlock& CreateBlock();
	void Reset(PoolBlock& block);
	CommmandBufferReset m_ResetMode;
	std::string m_Name;
public:
	KVulkanCommandPool();
	~KVulkanCommandPool();

	virtual bool Init(QueueCategory queue, uint32_t index, CommmandBufferReset resetMode);
	virtual bool UnInit();
	virtual bool Reset();
	void RecycleFrameAllocations(uint64_t completedFrame);
	virtual bool SetDebugName(const char* name);

	virtual IKCommandBufferPtr Request(CommandBufferLevel level);

};

class KVulkanCommandBuffer : public KCommandBufferBase
{
	friend class KVulkanCommandPool;
	friend class KVulkanComputePipeline;
	// Only the last dispatch's published ranges are eligible. Raw recording invalidates them.
	std::vector<VkImageMemoryBarrier> m_VisibleImages;
	std::vector<VkBufferMemoryBarrier> m_VisibleBuffers;
	bool ComputeReadVisible(const VkImageMemoryBarrier& read) const;
	bool ComputeReadVisible(const VkBufferMemoryBarrier& read) const;
	std::unique_ptr<class KVulkanPassTimer> m_Timer;
	bool m_DynamicRendering = false;
protected:
	VkCommandBuffer m_CommandBuffer;
	VkCommandPool m_ParentPool;
	uint64_t m_FrameNum;
	VkCommandBufferLevel m_CommandLevel;
	QueueCategory m_QueueCategory = QUEUE_GRAPHICS;

#ifdef VK_EXT_descriptor_buffer
	KVulkanDescriptorBuffer::Range m_DescriptorRange;
	VkDeviceAddress m_BoundDescriptorBuffer = 0;
#endif

public:
	KVulkanCommandBuffer();
	virtual ~KVulkanCommandBuffer();

	bool Init(VkCommandPool pool, CommandBufferLevel level);
	bool UnInit();
	bool Reset(CommmandBufferReset resetMode);

	virtual bool SetDebugName(const char* name);

	virtual bool SetViewport(const KViewPortArea& area);
	virtual bool SetDepthBias(float depthBiasConstant, float depthBiasClamp, float depthBiasSlope);

	virtual bool Render(const KRenderCommand& command);
	void Draw(PrimitiveTopology topology, uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance);
	void DrawIndexed(PrimitiveTopology topology, uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance);

	virtual bool Execute(IKCommandBufferPtr buffer);
	virtual bool ExecuteAll(KCommandBufferList& commandBuffers);

	virtual bool BeginPrimary();
	virtual bool BeginSecondary(IKRenderPassPtr renderPass);
	virtual bool End();

	virtual bool Flush();

	virtual bool BeginRenderPass(IKRenderPassPtr renderPass, SubpassContents content, KDrawStatsStageId statsStage = K_NO_DRAW_STATS_STAGE);

	virtual bool ClearColor(uint32_t attachment, const KViewPortArea& area, const KClearColor& color);
	virtual bool ClearDepthStencil(const KViewPortArea& area, const KClearDepthStencil& depthStencil);

	virtual bool EndRenderPass();

	virtual bool BeginDebugMarker(const std::string& marker, const glm::vec4& color);
	virtual bool EndDebugMarker();

	virtual bool BeginQuery(IKQueryPtr query);
	virtual bool EndQuery(IKQueryPtr query);
	virtual bool ResetQuery(IKQueryPtr query);

	virtual bool TransitionIndirect(IKStorageBufferPtr buf);
	virtual bool PipelineMemoryBarrier(PipelineStages srcStages, PipelineStages dstStages);

	virtual bool Transition(IKFrameBufferPtr buf, PipelineStages srcStages, PipelineStages dstStages, ImageLayout oldLayout, ImageLayout newLayout);
	virtual bool TransitionOwnership(IKFrameBufferPtr buf, IKQueuePtr srcQueue, IKQueuePtr dstQueue, PipelineStages srcStages, PipelineStages dstStages, ImageLayout oldLayout, ImageLayout newLayout);
	virtual bool TransitionMipmap(IKFrameBufferPtr buf, uint32_t mipmap, PipelineStages srcStages, PipelineStages dstStages, ImageLayout oldLayout, ImageLayout newLayout);

	virtual bool Blit(IKFrameBufferPtr src, IKFrameBufferPtr dest);

	virtual bool UpdateStorageBuffer(const IKStorageBufferPtr& storageBuffer, const void* data, uint64_t offset, uint64_t size) override;

	VkCommandBuffer GetVkHandle();
	VkCommandPool GetVkPool() const { return m_ParentPool; }
	uint64_t GetFrameNum() const { return m_FrameNum; }
	inline VkCommandBufferLevel GetVkBufferLevel() { return m_CommandLevel; }
	inline QueueCategory GetQueueCategory() const { return m_QueueCategory; }
};