#include "KShaderManager.h"
#include "KBase/Publish/KHash.h"
#include "Internal/KRenderGlobal.h"

#include "KBase/Publish/Render/KShaderBindingCodeGen.h"

KShaderManager::KShaderManager()
{
}

KShaderManager::~KShaderManager()
{
	assert(m_Shaders.empty());
}

bool KShaderManager::Init()
{
	UnInit();

	m_BindingInclude = std::make_pair("binding_generate_code.h", BuildBindingGenerateCode());
	m_SourceFileIOHooker = IKSourceFile::IOHookerPtr(KNEW KShaderSourceHooker(KFileSystem::Manager->GetFileSystem(FSD_SHADER)));

	return true;
}

bool KShaderManager::UnInit()
{
	for (auto it = m_Shaders.begin(), itEnd = m_Shaders.end(); it != itEnd; ++it)
	{
		ShaderVariantionMap& variantionMap = it->second;
		for (auto it = variantionMap.begin(), itEnd = variantionMap.end(); it != itEnd; ++it)
		{
			KShaderRef& ref = it->second;
			ASSERT_RESULT(ref.GetRefCount() == 1);
		}
		variantionMap.clear();
	}
	m_Shaders.clear();
	m_SourceFileIOHooker = nullptr;
	return true;
}

bool KShaderManager::Reload()
{
	bool success = true;
	ClearSourceCache();
	for (auto it = m_Shaders.begin(), itEnd = m_Shaders.end(); it != itEnd; ++it)
	{
		ShaderVariantionMap& variantionMap = it->second;
		for (auto it = variantionMap.begin(), itEnd = variantionMap.end(); it != itEnd; ++it)
		{
			KShaderRef& ref = it->second;
			success = (*ref)->Reload() && success;
		}
	}
	return success;
}

bool KShaderManager::ClearSourceCache()
{
	if (m_SourceFileIOHooker)
	{
		m_SourceFileIOHooker->ClearCache();
	}
	return true;
}

void KShaderManager::ApplyEnvironment(IKShaderPtr soul, const KShaderCompileEnvironment& env)
{
	if (soul)
	{
		if (env.parentEnv)
		{
			ApplyEnvironment(soul, *env.parentEnv);
		}
		for (const IKShader::MacroPair& macroPair : env.macros)
		{
			soul->AddMacro(macroPair);
		}
		for (const IKShader::IncludeSource& includePair : env.includeSources)
		{
			soul->AddIncludeSource(includePair);
		}
		for (const IKShader::IncludeFile& includePair : env.includeFiles)
		{
			soul->AddIncludeFile(includePair);
		}
		soul->SetSourceDebugEnable(env.enableSourceDebug);
	}
}

bool KShaderManager::AcquireByEnvironment(ShaderType type, const char* path, const KShaderCompileEnvironment& env, KShaderRef& shader, bool async)
{
	auto it = m_Shaders.find(path);
	if (it == m_Shaders.end())
	{
		it = m_Shaders.insert({ path, ShaderVariantionMap() }).first;
	}

	ShaderVariantionMap& variantionMap = it->second;
	size_t hash = env.VariantHash();
	KHash::HashCombine(hash, static_cast<uint32_t>(type));

	auto itVar = variantionMap.find(hash);
	if (itVar != variantionMap.end() && itVar->second->GetResourceState() == RS_UNLOADED)
	{
		variantionMap.erase(itVar);
		ClearSourceCache();
		itVar = variantionMap.end();
	}
	if (itVar == variantionMap.end())
	{
		IKShaderPtr soul;
		KRenderGlobal::RenderDevice->CreateShader(soul);
		ApplyEnvironment(soul, env);
		bool initialized = soul->InitFromFile(type, path, async);
		KShaderRef ref(soul, [this](IKShaderPtr soul)
		{
			Release(soul);
		});
		variantionMap[hash] = ref;
		if (initialized)
		{
			shader = ref;
			return true;
		}
	}
	else
	{
		assert(itVar->second->GetType() == type);
		assert(strcmp(itVar->second->GetPath(), path) == 0);
		if (!async && !itVar->second->WaitForShaderModule())
		{
			return false;
		}
		shader = itVar->second;
		return true;
	}
	return false;
}

bool KShaderManager::Acquire(ShaderType type, const char* path, const KShaderCompileEnvironment& env, KShaderRef& shader, bool async)
{
	return AcquireByEnvironment(type, path, env, shader, async);
}

bool KShaderManager::Acquire(ShaderType type, const char* path, KShaderRef& shader, bool async)
{
	KShaderCompileEnvironment env;
	env.enableSourceDebug = true;
	return AcquireByEnvironment(type, path, env, shader, async);
}

bool KShaderManager::Release(IKShaderPtr& shader)
{
	if (shader)
	{
		KRenderGlobal::RenderDevice->Wait();
		shader->UnInit();
		shader = nullptr;
	}
	return true;
}