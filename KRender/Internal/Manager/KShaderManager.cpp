#include "KShaderManager.h"
#include "KBase/Interface/IKLog.h"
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
	// Called after render command and shader task shutdown. Release outside table lock.
	ShaderMap old;
	{
		std::lock_guard<std::mutex> lock(m_TableLock);
		old.swap(m_Shaders);
	}
	for (const auto& path : old)
		for (const auto& item : path.second)
			ASSERT_RESULT(item.second->shader.GetRefCount() <= 1);
	old.clear();
	m_SourceFileIOHooker = nullptr;
	return true;
}

bool KShaderManager::Reload()
{
	ClearSourceCache();
	std::vector<std::shared_ptr<Variant>> variants;
	{
		std::lock_guard<std::mutex> lock(m_TableLock);
		for (const auto& path : m_Shaders)
			for (const auto& item : path.second)
				variants.push_back(item.second);
	}
	bool success = true;
	for (const auto& variant : variants)
	{
		KShaderRef ref;
		{
			std::lock_guard<std::mutex> lock(variant->init);
			ref = variant->shader;
		}
		if (ref) success = ref->Reload() && success;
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

bool KShaderManager::AcquireByEnvironment(ShaderType type, const char* path, const KShaderCompileEnvironment& env, KShaderRef& shader, bool async)
{
	KShaderCompileInput input;
	std::string error;
	if (!env.Resolve(type, input, error))
	{
		KG_LOGE(LM_RENDER, "Invalid shader environment for %s: %s", path, error.c_str());
		return false;
	}

	// unordered_map references remain stable across rehash. Entries live until shutdown.
	std::shared_ptr<Variant> variant;
	const KShaderCompileInput* resolved = nullptr;
	{
		std::lock_guard<std::mutex> lock(m_TableLock);
		auto& variants = m_Shaders[path];
		auto it = variants.find(input);
		if (it == variants.end())
			it = variants.emplace(std::move(input), std::make_shared<Variant>()).first;
		variant = it->second;
		resolved = &it->first;
	}

	KShaderRef ref, retired;
	{
		std::lock_guard<std::mutex> lock(variant->init);
		if (variant->shader && variant->shader->GetResourceState() == RS_UNLOADED)
		{
			retired = std::move(variant->shader);
			ClearSourceCache();
		}
		if (!variant->shader)
		{
			IKShaderPtr soul;
			if (!KRenderGlobal::RenderDevice->CreateShader(soul) || !soul) return false;
			for (const auto& macro : resolved->macros) soul->AddMacro(macro);
			for (const auto& source : resolved->sources) soul->AddIncludeSource(source);
			soul->SetSourceDebugEnable(resolved->debug);
			ref = KShaderRef(soul, [this](IKShaderPtr shader) { Release(shader); });
			if (!soul->InitFromFile(type, path, async)) return false;
			variant->shader = ref;
		}
		else ref = variant->shader;
	}
	if (!async && !ref->WaitForShaderModule()) return false;
	shader = std::move(ref);
	return true;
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