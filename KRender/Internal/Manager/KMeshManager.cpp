#include "KMeshManager.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/KRenderThread.h"
#include "Interface/IKQuery.h"

KMeshManager::KMeshManager()
{
}

KMeshManager::~KMeshManager()
{
	assert(m_Meshes.empty());
}

bool KMeshManager::Init()
{
	UnInit();
	return true;
}

bool KMeshManager::UnInit()
{
	for(auto it = m_Meshes.begin(), itEnd = m_Meshes.end(); it != itEnd; ++it)
	{
		KMeshRef& ref = it->second;
		ASSERT_RESULT(ref.GetRefCount() == 1);
	}
	m_Meshes.clear();
	return true;
}

bool KMeshManager::RemoveUnreferenced()
{
	for (auto it = m_Meshes.begin(); it != m_Meshes.end();)
	{
		const KMeshRef& ref = it->second;
		if (ref.GetRefCount() == 1 && ref.Get().use_count() == 1)
		{
			it = m_Meshes.erase(it);
		}
		else
		{
			++it;
		}
	}
	return true;
}

bool KMeshManager::FindCached(const char* path, KMeshRef& ref) const
{
	auto it = m_Meshes.find({path});
	if (it != m_Meshes.end())
	{
		ref = it->second;
		return true;
	}
	return false;
}

bool KMeshManager::AcquireImpl(const char* path, bool fromAsset, KMeshRef& ref, const KMeshRawData* preparedData)
{
	if (FindCached(path, ref))
	{
		return true;
	}

	KMeshPtr ptr = KMeshPtr(KNEW KMesh());
	bool bRetValue = false;
	if(fromAsset)
	{
		bRetValue = ptr->InitFromAsset(path, preparedData);
	}
	else
	{
		bRetValue = ptr->InitFromFile(path);
	}

	if(bRetValue)
	{
		ref = KMeshRef(ptr, [this](KMeshPtr ptr)
		{
			ptr->UnInit();
		});
		m_Meshes[{path}] = ref;
		return true;
	}

	return false;
}

bool KMeshManager::Acquire(const char* path, KMeshRef& ref)
{
	return AcquireImpl(path, false, ref);
}

void KMeshManager::AcquireFromAsset(const std::string& path, bool async, const std::function<void(const KMeshRef&)>& onLoaded)
{
	auto publish = [&](const KMeshRawData* data)
	{
		KMeshRef mesh;
		if (AcquireImpl(path.c_str(), true, mesh, data))
		{
			onLoaded(mesh);
		}
	};
	if (!async || !IsInGameThread())
	{
		ENQUEUE_RENDER_COMMAND(KMeshManager_AcquireFromAsset)([&]() { publish(nullptr); });
		FLUSH_RENDER_COMMAND();
		return;
	}

	IKTaskGraphManager* graph = GetTaskGraphManager();
	bool cached = false;
	IKGraphTaskEventRef lookup = graph->CreateAndDispatch(IKTaskWorkPtr(new KLambdaTaskWork([&]()
	{
		KMeshRef mesh;
		cached = FindCached(path.c_str(), mesh);
		if (cached)
		{
			onLoaded(mesh);
		}
	}, "Look up mesh asset")), NamedThread::RENDER_THREAD, {}, path.c_str());
	lookup->WaitForCompletion();
	if (cached)
	{
		return;
	}

	KMeshRawData data;
	bool imported = false;
	IKGraphTaskEventRef importTask = graph->CreateAndDispatch(IKTaskWorkPtr(new KLambdaTaskWork([&]()
	{
		imported = KMesh::ImportAsset(path, data);
	}, "Import mesh asset")), NamedThread::ANY_THREAD, {}, path.c_str());
	IKGraphTaskEventRef publishTask = graph->CreateAndDispatch(IKTaskWorkPtr(new KLambdaTaskWork([&]()
	{
		if (imported)
		{
			publish(&data);
		}
	}, "Publish mesh asset")), NamedThread::RENDER_THREAD, { importTask }, path.c_str());
	publishTask->WaitForCompletion();
}

bool KMeshManager::New(KMeshRef& ref)
{
	KMeshPtr ptr = KMeshPtr(KNEW KMesh());
	ref = KMeshRef(ptr, [this](KMeshPtr ptr)
	{
		ptr->UnInit();
	});
	return true;
}

bool KMeshManager::AcquireFromUserData(const KMeshRawData& userData, const std::string& label, KMeshRef& ref)
{
	MeshInfo info = { label };

	auto it = m_Meshes.find(info);
	if (it != m_Meshes.end())
	{
		ref = it->second;
		return true;
	}

	KMeshPtr ptr = KMeshPtr(KNEW KMesh());
	if (ptr->InitFromUserData(userData, label))
	{
		ref = KMeshRef(ptr, [this](KMeshPtr ptr)
		{
			ptr->UnInit();
		});
		m_Meshes[info] = ref;
		return true;
	}

	ptr = nullptr;
	return false;
}

bool KMeshManager::AcquireOCQuery(std::vector<IKQueryPtr>& queries)
{
	ReleaseOCQuery(queries);
	queries.resize(KRenderGlobal::NumFramesInFlight);
	for (IKQueryPtr& query : queries)
	{
		KRenderGlobal::RenderDevice->CreateQuery(query);
		query->Init(QT_OCCLUSION);
	}
	return true;
}

bool KMeshManager::ReleaseOCQuery(std::vector<IKQueryPtr>& queries)
{
	for (IKQueryPtr& query : queries)
	{
		query->UnInit();
		query = nullptr;
	}
	queries.clear();
	return true;
}
