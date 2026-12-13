#pragma once
#include "Interface/IKRenderDevice.h"
#include "Internal/Asset/KMesh.h"
#include <functional>
#include <map>

class KMeshManager
{
protected:
	struct MeshInfo
	{
		std::string path;
		bool operator<(const MeshInfo& rhs) const
		{
			return path < rhs.path;	
		}
	};
	typedef std::map<MeshInfo, KMeshRef> MeshMap;

	MeshMap m_Meshes;
	bool FindCached(const char* path, KMeshRef& ref) const;
	bool AcquireImpl(const char* path, bool fromAsset, KMeshRef& ref, const KMeshRawData* preparedData = nullptr);
public:
	KMeshManager();
	~KMeshManager();

	bool Init();
	bool UnInit();
	bool RemoveUnreferenced();

	bool Acquire(const char* path, KMeshRef& ref);
	// 即使在 worker 导入，返回前也在渲染线程完成资源和组件的初始化。
	void AcquireFromAsset(const std::string& path, bool async, const std::function<void(const KMeshRef&)>& onLoaded);
	bool AcquireFromUserData(const KMeshRawData& userData, const std::string& label, KMeshRef& ref);
	bool New(KMeshRef& ref);

	bool AcquireOCQuery(std::vector<IKQueryPtr>& queries);
	bool ReleaseOCQuery(std::vector<IKQueryPtr>& queries);
};