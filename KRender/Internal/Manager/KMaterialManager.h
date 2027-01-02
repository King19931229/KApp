#pragma once
#include "Interface/IKMaterial.h"
#include <unordered_map>

struct KMaterialTemplate;

class KMaterialManager
{
protected:
	typedef std::unordered_map<std::string, KMaterialRef> MaterialMap;
	MaterialMap m_Materials;
	std::unordered_map<uint64_t, std::weak_ptr<KMaterialTemplate>> m_Templates;
	KMaterialRef m_MissingMaterial;
	KMaterialInstanceDesc m_PbrPrototypes[2];
public:
	KMaterialManager();
	~KMaterialManager();

	bool Init();
	bool UnInit();
	bool RemoveUnreferenced();

	bool Tick();

	bool Acquire(const char* path, KMaterialRef& ref, bool async);
	bool GetMissingMaterial(KMaterialRef& ref);

	std::shared_ptr<KMaterialTemplate> AcquireTemplate(const KMaterialDesc& desc, bool async, bool refresh);
	void PublishTemplate(const std::shared_ptr<KMaterialTemplate>& materialTemplate);
	bool ConvertMesh(const KMeshRawData::Material& input, KMaterialInstanceDesc& instance, KMaterialLang::Diagnostics& errors);
	bool Create(const KMeshRawData::Material& input, KMaterialRef& ref, bool async);
};