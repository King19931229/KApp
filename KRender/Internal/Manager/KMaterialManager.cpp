#include "KMaterialManager.h"
#include "Internal/Asset/KMaterial.h"
#include "Internal/KRenderGlobal.h"

KMaterialManager::KMaterialManager()
{
}

KMaterialManager::~KMaterialManager()
{
	ASSERT_RESULT(!m_MissingMaterial);
	ASSERT_RESULT(m_Materials.empty());
}

bool KMaterialManager::Init()
{
	UnInit();
	ASSERT_RESULT(Acquire("Materials/Missing.kmat", m_MissingMaterial, false));
	return true;
}

bool KMaterialManager::UnInit()
{
	m_MissingMaterial.Release();
	for (auto it = m_Materials.begin(), itEnd = m_Materials.end(); it != itEnd; ++it)
	{
		KMaterialRef& ref = it->second;
		ASSERT_RESULT(ref.GetRefCount() == 1);
	}
	m_Materials.clear();
	m_Templates.clear();
	for (auto& prototype : m_PbrPrototypes) prototype = {};
	return true;
}

bool KMaterialManager::RemoveUnreferenced()
{
	for (auto it = m_Templates.begin(); it != m_Templates.end();)
	{
		if (it->second.expired()) it = m_Templates.erase(it);
		else ++it;
	}
	for (auto it = m_Materials.begin(); it != m_Materials.end();)
	{
		const KMaterialRef& ref = it->second;
		if (ref.GetRefCount() == 1 && ref.Get().use_count() == 1)
		{
			it = m_Materials.erase(it);
		}
		else
		{
			++it;
		}
	}
	return true;
}

bool KMaterialManager::Tick()
{
	return true;
}

bool KMaterialManager::GetMissingMaterial(KMaterialRef& ref)
{
	if (m_MissingMaterial)
	{
		ref = m_MissingMaterial;
		return true;
	}
	return false;
}

bool KMaterialManager::Acquire(const char* path, KMaterialRef& ref, bool async)
{
	auto it = m_Materials.find(path);

	if (it != m_Materials.end())
	{
		ref = it->second;
		return true;
	}

	IKMaterialPtr material = IKMaterialPtr(KNEW KMaterial());

	if (material->InitFromFile(path, async))
	{
		ref = KMaterialRef(material, [this](IKMaterialPtr material)
		{
			material->UnInit();
		});
		m_Materials[path] = ref;
		return true;
	}

	return false;
}

bool KMaterialManager::ConvertMesh(const KMeshRawData::Material& input, KMaterialInstanceDesc& instance, KMaterialLang::Diagnostics& errors)
{
	return KMaterialLang::ConvertFromMeshRawMaterial(input, MaterialSources(), instance, errors,
		&m_PbrPrototypes[input.metalWorkFlow ? 0 : 1]);
}

bool KMaterialManager::Create(const KMeshRawData::Material& input, KMaterialRef& ref, bool async)
{
	IKMaterialPtr material = IKMaterialPtr(KNEW KMaterial());
	if (material->InitFromImportAssetMaterial(input, async))
	{
		ref = KMaterialRef(material, [this](IKMaterialPtr material)
		{
			material->UnInit();
		});
		return true;
	}
	else
	{
		material->UnInit();
		return false;
	}
}