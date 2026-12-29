#pragma once
#include "KVirtualGeomerty.h"
#include "KRender/Interface/IKBuffer.h"
#include "Internal/Render/KRHICommandList.h"
#include <queue>

struct KVirtualGeometryStreamingPageDesc
{
	uint32_t resourceIndex = KVirtualGeometryDefine::INVALID_INDEX;
	uint32_t pageIndex = KVirtualGeometryDefine::INVALID_INDEX;
	friend bool operator<(const KVirtualGeometryStreamingPageDesc& lhs, const KVirtualGeometryStreamingPageDesc& rhs);
	friend bool operator==(const KVirtualGeometryStreamingPageDesc& lhs, const KVirtualGeometryStreamingPageDesc& rhs);
	bool IsValid() const { return resourceIndex != KVirtualGeometryDefine::INVALID_INDEX && pageIndex != KVirtualGeometryDefine::INVALID_INDEX; }
	void Invalidate() { resourceIndex = pageIndex = KVirtualGeometryDefine::INVALID_INDEX; }
};

inline bool operator<(const KVirtualGeometryStreamingPageDesc& lhs, const KVirtualGeometryStreamingPageDesc& rhs)
{
	if (lhs.resourceIndex != rhs.resourceIndex)
	{
		return lhs.resourceIndex < rhs.resourceIndex;
	}
	return lhs.pageIndex < rhs.pageIndex;
}

inline bool operator==(const KVirtualGeometryStreamingPageDesc& lhs, const KVirtualGeometryStreamingPageDesc& rhs)
{
	if (lhs.resourceIndex != rhs.resourceIndex)
	{
		return false;
	}
	return lhs.pageIndex == rhs.pageIndex;
}

struct KVirtualGeometryClusterFixupUpdate
{
	uint32_t gpuPageIndex;
	uint32_t clusterIndexInPage;
	uint32_t isLeaf;
	uint32_t padding = 0;
};
static_assert((sizeof(KVirtualGeometryClusterFixupUpdate) % 16) == 0, "Size must be a multiple of 16");

struct KVirtualGeometryHierarchyFixupUpdate
{
	uint32_t resourceIndex;
	uint32_t partIndex;
	uint32_t clusterPageIndex;
	uint32_t padding = 0;
};
static_assert((sizeof(KVirtualGeometryHierarchyFixupUpdate) % 16) == 0, "Size must be a multiple of 16");

struct KVirtualGeometryPageUpload
{
	uint32_t gpuPageIndex;
	uint32_t offset;
	uint32_t size;
	uint32_t padding;
};
static_assert((sizeof(KVirtualGeometryPageUpload) % 16) == 0, "Size must be a multiple of 16");

struct KVirtualGeometryActivePage
{
	KVirtualGeometryStreamingPageDesc pendingPage;
	KVirtualGeometryStreamingPageDesc residentPage;
	uint32_t index = KVirtualGeometryDefine::INVALID_INDEX;
	uint32_t refCount = 0;
	KVirtualGeometryActivePage* prev = nullptr;
	KVirtualGeometryActivePage* next = nullptr;
};

template<>
struct std::hash<KVirtualGeometryStreamingPageDesc>
{
	inline std::size_t operator()(const KVirtualGeometryStreamingPageDesc& desc) const
	{
		std::size_t hash = 0;
		KHash::HashCombine(hash, desc.pageIndex);
		KHash::HashCombine(hash, desc.resourceIndex);
		return hash;
	}
};

struct KVirtualGeometryStreaming
{
	glm::uvec4 misc4;
	glm::uvec4 misc5;
};

class KVirtualGeometryStreamingManager
{
protected:
	static constexpr char* VIRTUAL_GEOMETRY_STREAMING_DATA = "VirtualGeometryStreamingData";
	static constexpr char* VIRTUAL_GEOMETRY_STREAMING_REQUEST = "VirtualGeometryStreamingRequest";
	static constexpr char* VIRTUAL_GEOMETRY_PAGE_STORAGE = "VirtualGeometryPageStorage";
	static constexpr char* VIRTUAL_GEOMETRY_PAGE_UPLOAD = "VirtualGeometryPageUpload";
	static constexpr char* VIRTUAL_GEOMETRY_CLUSTER_FIXUP_UPLOAD = "VirtualGeometryClusterFixupUpload";
	static constexpr char* VIRTUAL_GEOMETRY_HIERARCHY_FIXUP_UPLOAD = "VirtualGeometryHierarchyFixupUpload";

	IKUniformBufferPtr m_StreamingDataBuffer;
	IKStorageBufferPtr m_PageDataBuffer;

	struct RequestBatch
	{
		IKStorageBufferPtr buffer;
		uint64_t lastUseFrame = UINT64_MAX;
		bool discard = false;
	};
	std::vector<RequestBatch> m_RequestBatches;
	std::unordered_set<KVirtualGeometryStreamingRequest> m_CompletedRequests;
	IKStorageBufferPtr m_StreamingRequestBuffer;
	IKComputePipelinePtr m_StreamingRequestClearPipeline;
	IKStorageBufferPtr m_PageUploadBuffer;
	IKStorageBufferPtr m_ClusterFixupUploadBuffer;
	IKStorageBufferPtr m_HierarchyFixupUploadBuffer;
	IKComputePipelinePtr m_PageUploadPipeline;
	IKComputePipelinePtr m_ClusterFixupUploadPipeline;
	IKComputePipelinePtr m_HierarchyFixupUploadPipeline;

	std::vector<KVirtualGeometryActivePage*> m_Pages;
	std::vector<KVirtualGeometryPages> m_ResourcePages;
	std::vector<KVirtualGeometryPageStorages> m_ResourcePageStorages;
	std::vector<KVirtualGeomertyFixup> m_ResourcePageFixups;
	std::vector<KVirtualGeomertyPageDependencies> m_ResourcePageDependencies;
	std::vector<KVirtualGeomertyPageClustersData> m_ResourcePageClustersDatas;

	KVirtualGeometryActivePage* m_FreeStreamingPageHead;
	KVirtualGeometryActivePage* m_UsedStreamingPageHead;
	KVirtualGeometryActivePage* m_FreeRootPageHead;
	KVirtualGeometryActivePage* m_UsedRootPageHead;
	uint32_t m_MaxStreamingPages;
	uint32_t m_MaxRootPages;
	uint32_t m_CurretRootPages;
	uint32_t m_NumPages;
	bool m_PageStorageAllocated;

	void EnsurePageStorageAllocated();

	std::unordered_map<KVirtualGeometryStreamingPageDesc, KVirtualGeometryActivePage*> m_CommitedPages;
	std::unordered_map<KVirtualGeometryStreamingPageDesc, KVirtualGeometryActivePage*> m_CommitingPages;
	std::unordered_set<KVirtualGeometryStreamingPageDesc> m_RequestedCommitedPages;
	std::vector<KVirtualGeometryActivePage*> m_ActualStreamInPages;

	std::vector<KVirtualGeometryStreamingPageDesc> m_RequestedPages;
	std::vector<KVirtualGeometryStreamingPageDesc> m_PendingStreamInPages;
	std::vector<KVirtualGeometryStreamingPageDesc> m_PendingStreamOutPages;
	std::vector<KVirtualGeometryStreamingPageDesc> m_PendingUploadPages;
	std::vector<KVirtualGeometryClusterFixupUpdate> m_ClusterFixupUpdates;
	std::vector<KVirtualGeometryHierarchyFixupUpdate> m_HierarchyFixupUpdates;

	bool IsRootPage(const KVirtualGeometryStreamingPageDesc& pageDesc);
	bool GetPageLevel(const KVirtualGeometryStreamingPageDesc& pageDesc, uint32_t& minLevel, uint32_t& maxLevel);

	void LRUSortPagesByRequests();
	RequestBatch& AcquireRequestBatch();
	void UpdateStreamingRequests(KRHICommandList& commandList);
	void UpdateStreamingPages(KRHICommandList& commandList);
	void ApplyStreamingUpdate(KRHICommandList& commandList);
	void ApplyFixup(KVirtualGeometryActivePage* page, bool install);
	void EnsureFixupOrder();
	void UpdatePageRefCount(KVirtualGeometryActivePage* page, bool install);
	bool PendPageCommit(const KVirtualGeometryStreamingPageDesc& newPage);
	bool DependencyPageCommited(const KVirtualGeometryStreamingPageDesc& page);
	bool GetGPUPageIndex(const KVirtualGeometryStreamingPageDesc& page, uint32_t& gpuPageIndex);
	bool IsPageCommited(uint32_t resourceIndex, uint32_t pageStartIndex, uint32_t pageNum);
	uint32_t ListLength(KVirtualGeometryActivePage* head) const;
	uint32_t GPUPageIndexToGPUOffset(uint32_t gpuPageIndex) const;
	uint32_t GPUPageIndexToGPUSize(uint32_t gpuPageIndex) const;
public:
	KVirtualGeometryStreamingManager();
	~KVirtualGeometryStreamingManager();

	void Init(uint32_t maxStreamingPages, uint32_t minRootPages);
	void UnInit();

	bool Reload();
	bool Update(KRHICommandList& commandList);

	void ReadCompletedStreamingRequests(uint64_t completedFrame);
	IKStorageBufferPtr GetStreamingRequestBuffer() const { return m_StreamingRequestBuffer; }
	IKStorageBufferPtr GetPageDataBuffer();
	IKUniformBufferPtr GetStreamingDataBuffer();

	uint32_t AddGeometry(const KVirtualGeometryPages& pages, const KVirtualGeometryPageStorages& storages, const KVirtualGeomertyFixup& fixup, const KVirtualGeomertyPageDependencies& dependencies, const KVirtualGeomertyPageClustersData& data);
	void RemoveGeometry(uint32_t resourceIndex);
};