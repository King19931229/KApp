#pragma once
#include "KRender/Interface/IKRenderConfig.h"
#include "KRender/Interface/IKResource.h"

#include "KBase/Interface/IKFileSystem.h"
#include "KBase/Interface/IKSourceFile.h"
#include "KBase/Publish/KHash.h"
#include "KBase/Publish/Render/KShaderDefines.h"
#include <algorithm>
#include "KBase/Publish/KReferenceHolder.h"

#include <string>
#include <vector>
#include <tuple>
#include <unordered_map>
#include <mutex>

struct KShaderInformation
{
	struct Storage
	{
		uint16_t descriptorSetIndex;
		uint16_t bindingIndex;
		uint16_t size;
		uint16_t arraysize;

		Storage()
		{
			descriptorSetIndex = 0;
			bindingIndex = 0;
			size = 0;
			arraysize = 0;
		}

		size_t Hash() const
		{
			size_t hash = 0;
			KHash::HashCombine(hash, descriptorSetIndex);
			KHash::HashCombine(hash, bindingIndex);
			KHash::HashCombine(hash, size);
			KHash::HashCombine(hash, arraysize);
			return hash;
		}
	};

	struct Constant
	{
		uint16_t descriptorSetIndex;
		uint16_t bindingIndex;
		uint16_t size;
		uint16_t arraysize;

		enum ConstantMemberType : uint32_t
		{
			CONSTANT_MEMBER_TYPE_BOOL,
			CONSTANT_MEMBER_TYPE_INT,
			CONSTANT_MEMBER_TYPE_FLOAT,
			CONSTANT_MEMBER_TYPE_UNKNOWN
		};

		struct ConstantMember
		{
			std::string name;
			ConstantMemberType type;
			uint16_t offset;
			uint16_t size;
			uint8_t arrayCount;
			uint8_t vecSize;
			uint8_t dimension;

			ConstantMember()
			{
				type = CONSTANT_MEMBER_TYPE_UNKNOWN;
				offset = 0;
				size = 0;
				arrayCount = 0;
				vecSize = 0;
				dimension = 0;
			}

			size_t Hash() const
			{
				size_t hash = 0;
				KHash::HashCombine(hash, name);
				KHash::HashCombine(hash, type);
				KHash::HashCombine(hash, offset);
				KHash::HashCombine(hash, size);
				KHash::HashCombine(hash, arrayCount);
				KHash::HashCombine(hash, vecSize);
				KHash::HashCombine(hash, dimension);
				return hash;
			}
		};

		std::vector<ConstantMember> members;

		size_t Hash() const
		{
			size_t hash = 0;
			KHash::HashCombine(hash, descriptorSetIndex);
			KHash::HashCombine(hash, bindingIndex);
			KHash::HashCombine(hash, size);
			KHash::HashCombine(hash, arraysize);
			for (const ConstantMember& member : members)
			{
				KHash::HashCombine(hash, member.Hash());
			}
			return hash;
		}

		std::string ToString() const
		{
			std::string result;
			result += "descriptorSetIndex: " + std::to_string(descriptorSetIndex) + ",";
			result += "bindingIndex: " + std::to_string(bindingIndex) + ",";
			result += "size: " + std::to_string(size) + ",";
			result += "arraysize: " + std::to_string(arraysize) + ",";
			return result;
		}
	};

	struct Texture
	{
		uint16_t descriptorSetIndex;
		uint16_t bindingIndex;
		uint16_t attachmentIndex;
		uint16_t arraysize;
		bool runtimeArray;

		Texture()
		{
			descriptorSetIndex = 0;
			bindingIndex = 0;
			attachmentIndex = 0;
			arraysize = 0;
			runtimeArray = false;
		}

		size_t Hash() const
		{
			size_t hash = 0;
			KHash::HashCombine(hash, descriptorSetIndex);
			KHash::HashCombine(hash, bindingIndex);
			KHash::HashCombine(hash, attachmentIndex);
			KHash::HashCombine(hash, arraysize);
			KHash::HashCombine(hash, runtimeArray);
			return hash;
		}
	};

	std::vector<Storage> storageBuffers;
	std::vector<Storage> storageImages;
	std::vector<Constant> constants;
	std::vector<Constant> pushConstants;
	std::vector<Constant> dynamicConstants;
	std::vector<Texture> textures;

	size_t Hash() const
	{
		size_t hash = 0;
		// A dynamic uniform and a static uniform may have identical member layouts.
		auto hashBindings = [&hash](const auto& bindings)
		{
			KHash::HashCombine(hash, bindings.size());
			for (const auto& binding : bindings)
			{
				KHash::HashCombine(hash, binding.Hash());
			}
		};
		hashBindings(storageBuffers);
		hashBindings(storageImages);
		hashBindings(constants);
		hashBindings(pushConstants);
		hashBindings(dynamicConstants);
		hashBindings(textures);
		return hash;
	}
};

typedef std::function<void(IKShader*)> ShaderInvalidCallback;

struct IKShader : public IKResource
{
	virtual ~IKShader() {}
	virtual bool WaitForShaderModule() = 0;

	typedef std::tuple<std::string, std::string> MacroPair;
	typedef std::tuple<std::string, std::string> IncludeSource;
	typedef std::tuple<std::string, std::function<std::string()>> IncludeFile;

	virtual bool DebugDump() = 0;

	virtual bool AddMacro(const MacroPair& macroPair) = 0;
	virtual bool RemoveAllMacro() = 0;
	virtual bool GetAllMacro(std::vector<MacroPair>& macros) = 0;

	virtual bool AddIncludeSource(const IncludeSource& includeSource) = 0;
	virtual bool RemoveAllIncludeSource() = 0;
	virtual bool GetAllIncludeSource(std::vector<IncludeSource>& includeSource) = 0;

	virtual bool AddIncludeFile(const IncludeFile& includeSource) = 0;
	virtual bool RemoveAllIncludeFile() = 0;
	virtual bool GetAllIncludeFile(std::vector<IncludeFile>& macros) = 0;

	virtual bool SetSourceDebugEnable(bool enable) = 0;

	virtual bool InitFromFile(ShaderType type, const std::string& path, bool async) = 0;
	virtual bool InitFromString(ShaderType type, const std::vector<char>& code, bool async) = 0;
	virtual bool UnInit() = 0;

	virtual const KShaderInformation& GetInformation() = 0;
	virtual ShaderType GetType() = 0;
	virtual const char* GetPath() = 0;

	virtual bool RegisterInvalidCallback(ShaderInvalidCallback* callback) = 0;
	virtual bool UnRegisterInvalidCallback(ShaderInvalidCallback* callback) = 0;

	virtual bool Reload() = 0;
};

// Immutable snapshot used for both lookup and compilation. Readers are evaluated
// once per request. Hash collisions are resolved by comparing the complete input.
struct KShaderCompileInput
{
	ShaderType stage{};
	std::vector<IKShader::MacroPair> macros;
	std::vector<IKShader::IncludeSource> sources;
	bool debug = true;

	bool operator==(const KShaderCompileInput& rhs) const
	{
		return stage == rhs.stage && debug == rhs.debug && macros == rhs.macros && sources == rhs.sources;
	}

	struct Hash
	{
		size_t operator()(const KShaderCompileInput& input) const
		{
			size_t hash = static_cast<size_t>(input.stage);
			KHash::HashCombine(hash, input.debug);
			for (auto list : { &input.macros, &input.sources })
			{
				KHash::HashCombine(hash, list->size());
				for (const auto& item : *list)
				{
					KHash::HashCombine(hash, std::hash<std::string>{}(std::get<0>(item)));
					KHash::HashCombine(hash, std::hash<std::string>{}(std::get<1>(item)));
				}
			}
			return hash;
		}
	};
};

struct KShaderCompileEnvironment
{
	const KShaderCompileEnvironment* parentEnv = nullptr;
	KShaderDefines defines;
	std::vector<IKShader::IncludeSource> includeSources;
	std::vector<IKShader::IncludeFile> includeFiles;
	bool enableSourceDebug = true;

	bool Resolve(ShaderType type, KShaderCompileInput& result, std::string& error) const
	{
		result = {};
		result.stage = type;
		result.debug = enableSourceDebug;
		if (!Append(result, error, 0)) return false;
		std::sort(result.macros.begin(), result.macros.end());
		return true;
	}

private:
	bool Append(KShaderCompileInput& result, std::string& error, unsigned depth) const
	{
		if (depth >= 32)
		{
			error = "Cyclic or excessively deep shader environment";
			return false;
		}
		if (parentEnv && !parentEnv->Append(result, error, depth + 1)) return false;
		if (!defines.AppendTo(result.macros, &error)) return false;
		result.sources.insert(result.sources.end(), includeSources.begin(), includeSources.end());
		for (const auto& file : includeFiles)
		{
			if (!std::get<1>(file))
			{
				error = "Missing shader source reader: " + std::get<0>(file);
				return false;
			}
			result.sources.emplace_back(std::get<0>(file), std::get<1>(file)());
		}
		return true;
	}
};

typedef KReferenceHolder<IKShaderPtr> KShaderRef;

// TODO 弄个KBaseShader

class KShaderSourceHooker : public IKSourceFile::IOHooker
{
protected:
	IKFileSystemPtr m_FileSys;
	std::unordered_map<std::string, std::string> ms_Caches;
	std::mutex m_CacheLock;
public:
	KShaderSourceHooker(IKFileSystemPtr fileSys)
		: m_FileSys(fileSys)
	{
	}

	virtual bool GetCache(const char* pszPath, std::string& data) override
	{
		std::unique_lock<decltype(m_CacheLock)> lock(m_CacheLock);
		auto it = ms_Caches.find(pszPath);
		if (it != ms_Caches.end())
		{
			data = it->second;
			return true;
		}
		return false;
	}

	virtual bool AddCache(const char* pszPath, const std::string& data) override
	{
		std::unique_lock<decltype(m_CacheLock)> lock(m_CacheLock);
		ms_Caches.insert({ pszPath, data });
		return true;
	}

	void ClearCache()
	{
		std::unique_lock<decltype(m_CacheLock)> lock(m_CacheLock);
		ms_Caches.clear();
	}

	IKDataStreamPtr Open(const char* pszPath) override
	{
		IKDataStreamPtr ret = nullptr;
		if (m_FileSys->Open(pszPath, IT_MEMORY, ret))
		{
			return ret;
		}
		return nullptr;
	}
};