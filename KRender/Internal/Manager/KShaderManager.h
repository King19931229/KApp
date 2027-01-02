#pragma once
#include "Interface/IKRenderDevice.h"
#include "Interface/IKShader.h"

#include "KBase/Publish/Render/KSpirvBuiltInResource.h"
#include <unordered_map>

class KShaderManager
{
protected:
	// Only the first requester initializes a variant. Other keys can compile in parallel.
	struct Variant
	{
		std::mutex init;
		KShaderRef shader;
	};
	using ShaderVariantionMap = std::unordered_map<KShaderCompileInput, std::shared_ptr<Variant>, KShaderCompileInput::Hash>;
	std::mutex m_TableLock;
	typedef std::unordered_map<std::string, ShaderVariantionMap> ShaderMap;

	ShaderMap m_Shaders;
	KSpirvBuiltInResource m_SpirVBuiltIn;
	IKShader::IncludeSource m_BindingInclude;
	IKSourceFile::IOHookerPtr m_SourceFileIOHooker;

	bool AcquireByEnvironment(ShaderType type, const char* path, const KShaderCompileEnvironment& env, KShaderRef& shader, bool async);
	bool Release(IKShaderPtr& shader);
public:
	KShaderManager();
	~KShaderManager();

	bool Init();
	bool UnInit();

	bool Reload();
	bool ClearSourceCache();

	bool Acquire(ShaderType type, const char* path, const KShaderCompileEnvironment& env, KShaderRef& shader, bool async);
	bool Acquire(ShaderType type, const char* path, KShaderRef& shader, bool async);

	inline const KSpirvBuiltInResource* GetSpirVBuildInResource() const { return &m_SpirVBuiltIn; }
	inline const IKShader::IncludeSource& GetBindingGenerateCode() const { return m_BindingInclude; }
	inline IKSourceFile::IOHookerPtr GetSourceFileIOHooker() { return m_SourceFileIOHooker; }
};