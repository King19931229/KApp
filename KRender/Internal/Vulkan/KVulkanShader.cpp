#include <sstream>
#include "KVulkanShader.h"
#include "KVulkanGlobal.h"

#include "KBase/Interface/IKLog.h"
#include "KBase/Interface/IKDataStream.h"
#include "KBase/Interface/IKFileSystem.h"

#include "KBase/Publish/KStringParser.h"
#include "KBase/Publish/KStringUtil.h"
#include "KBase/Publish/KFileTool.h"
#include "KBase/Publish/KSystem.h"
#include "KBase/Publish/KHash.h"

#include "Internal/KRenderGlobal.h"
#include "Interface/IKRenderWindow.h"
#include "KVulkanHelper.h"

#include "SPIRV/GlslangToSpv.h"
#include "KBase/Publish/Material/KMaterialLang.h"
#include "spirv_cross.hpp"
#include <cstdlib>

static const char* CACHE_PATH = "ShaderCached";

KVulkanShader::KVulkanShader()
	: m_ShaderModule(VK_NULL_HANDLE),
	m_Type(ST_ENDENUM),
	m_SourceFile(GetSourceFile()),
	m_ResourceState(RS_UNLOADED),
	m_EnableSourceDebug(true)
{
	ZERO_MEMORY(m_SpecializationInfo);
}

KVulkanShader::~KVulkanShader()
{
	ASSERT_RESULT(m_ResourceState == RS_UNLOADED);
	ASSERT_RESULT(!m_LoadTask);
	ASSERT_RESULT(m_ShaderModule == VK_NULL_HANDLE);
}

ResourceState KVulkanShader::GetResourceState()
{
	return m_ResourceState;
}

bool KVulkanShader::WaitForShaderModule()
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	return WaitForResult();
}

void KVulkanShader::WaitLoadTask()
{
	if (m_LoadTask)
	{
		m_LoadTask->WaitForCompletion();
		m_LoadTask.reset();
	}
}

bool KVulkanShader::WaitForResult()
{
	WaitLoadTask();
#ifdef _WIN32
	if (m_ResourceState == RS_UNLOADED && !m_Path.empty() && KRenderGlobal::ShaderDevelopmentMode &&
		(!KRenderGlobal::MainWindow || KRenderGlobal::MainWindow->GetType() != RENDER_WINDOW_HEADLESS))
	{
		// The material loader owns recovery and keeps the previous template on failure.
		std::vector<IKSourceFile::MacroPair> macros;
		m_SourceFile->GetAllMacro(macros);
		for (const auto& macro : macros)
			if (std::get<0>(macro) == "KMAT_RUNTIME") return false;
		static std::mutex errorLock;
		std::unique_lock<std::mutex> guard(errorLock);
		while (m_ResourceState != RS_DEVICE_LOADED)
		{
			if (!KSystem::MessageBoxWithYesNo("Shader compile failure. Press Yes to recompile, No to exit.", "Shader Error"))
			{
				std::_Exit(0);
			}
			KRenderGlobal::ShaderManager.ClearSourceCache();
			m_ResourceState = RS_DEVICE_LOADING;
			LoadFromFile();
		}
	}
#endif
	return m_ResourceState == RS_DEVICE_LOADED;
}

bool KVulkanShader::LoadFromFile()
{
	VkShaderModule module = VK_NULL_HANDLE;
	KShaderInformation information;
	ShaderInitResult result = SHADER_INIT_COMPILE_FAILURE;
	try
	{
		result = InitFromFileImpl(m_Path, &module, information);
	}
	catch (const std::exception& error)
	{
		KG_LOGE(LM_RENDER, "Shader compile failure <%s>: %s", m_Path.c_str(), error.what());
	}
	if (result == SHADER_INIT_SUCCESS)
	{
		DestroyDevice(m_ShaderModule);
		m_ShaderModule = module;
		m_Information = std::move(information);
		m_ResourceState = RS_DEVICE_LOADED;
	}
	else
	{
		DestroyDevice(module);
		m_ResourceState = m_ShaderModule != VK_NULL_HANDLE ? RS_DEVICE_LOADED : RS_UNLOADED;
	}
	return result == SHADER_INIT_SUCCESS;
}

void KVulkanShader::LoadFromString(const std::vector<char>& code)
{
	VkShaderModule module = VK_NULL_HANDLE;
	if (InitFromStringImpl(code.data(), code.size(), &module) == SHADER_INIT_SUCCESS)
	{
		m_ShaderModule = module;
		m_VertexLocations = UINT64_MAX;
		m_ResourceState = RS_DEVICE_LOADED;
	}
	else
	{
		DestroyDevice(module);
		KG_LOGE(LM_RENDER, "Shader module creation failed");
		m_ResourceState = RS_UNLOADED;
	}
}

bool KVulkanShader::SetConstantEntry(uint32_t constantID, uint32_t offset, size_t size, const void* data)
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	if(data)
	{
		auto it = m_ConstantEntries.find(constantID);

		ConstantEntryInfo* pInfo = nullptr;

		if(it != m_ConstantEntries.end())
		{
			pInfo = &it->second;
		}
		else
		{
			m_ConstantEntries[constantID] = ConstantEntryInfo();
			pInfo = &(m_ConstantEntries.find(constantID)->second);
		}

		pInfo->offset = offset;
		pInfo->data.resize(size);
		memcpy(pInfo->data.data(), data, size);

		return true;
	}
	return false;	
}

static bool ShaderTypeToEShLanguage(ShaderType type, EShLanguage& language)
{
	switch (type)
	{
	case ST_VERTEX:
		language = EShLangVertex;
		return true;
	case ST_FRAGMENT:
		language = EShLangFragment;
		return true;
	case ST_GEOMETRY:
		language = EShLangGeometry;
		return true;
	case ST_RAYGEN:
		language = EShLangRayGen;
		return true;
	case ST_ANY_HIT:
		language = EShLangAnyHit;
		return true;
	case ST_CLOSEST_HIT:
		language = EShLangClosestHit;
		return true;
	case ST_MISS:
		language = EShLangMiss;
		return true;
	case ST_COMPUTE:
		language = EShLangCompute;
		return true;
	case ST_TASK:
		// language = EShLangTaskNV;
		language = EShLangTask;
		return true;
	case ST_MESH:
		// language = EShLangMeshNV;
		language = EShLangMesh;
		return true;
	default:
		assert(false && "should not reach");
		return false;
	}
}

bool KVulkanShader::GenerateSpirV(ShaderType type, IKSourceFile& source, bool enableDebug, std::vector<unsigned int>& spirv, std::vector<unsigned int>& spirvOpt)
{
	EShLanguage language = EShLangVertex;
	ASSERT_RESULT(ShaderTypeToEShLanguage(type, language));

	std::unique_ptr<glslang::TShader> shader(KNEW glslang::TShader(language));
	std::string finalized;
	const char* code = source.GetFinalSource();
	if (std::strstr(code, "#line 1 0"))
	{
		finalized = KMaterialLang::FinalizeGLSL(source, "");
		code = finalized.c_str();
	}
	shader->setStrings(&code, 1);

	if (type & (ST_RAYGEN | ST_ANY_HIT | ST_CLOSEST_HIT | ST_MISS))
	{
		shader->setEnvClient(glslang::EShClient::EShClientVulkan, glslang::EShTargetClientVersion::EShTargetVulkan_1_3);
		shader->setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetLanguageVersion::EShTargetSpv_1_5);
	}
	else
	{
		if (type & ST_COMPUTE)
		{
			shader->setEnvClient(glslang::EShClient::EShClientVulkan, glslang::EShTargetClientVersion::EShTargetVulkan_1_3);
			shader->setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetLanguageVersion::EShTargetSpv_1_5);
		}
		else if (type & (ST_TASK | ST_MESH))
		{
			shader->setEnvClient(glslang::EShClient::EShClientVulkan, glslang::EShTargetClientVersion::EShTargetVulkan_1_3);
			shader->setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetLanguageVersion::EShTargetSpv_1_5);
		}
		else
		{
			shader->setEnvClient(glslang::EShClient::EShClientVulkan, glslang::EShTargetClientVersion::EShTargetVulkan_1_0);
			shader->setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetLanguageVersion::EShTargetSpv_1_0);
		}
	}

	EShMessages messages = (EShMessages)(EShMsgDefault
		| EShMsgVulkanRules
		| EShMsgSpvRules
		| EShMsgDebugInfo);

	{
		if (!shader->parse(KRenderGlobal::ShaderManager.GetSpirVBuildInResource(), 460, false, messages))
		{
			std::istringstream messagesLog(shader->getInfoLog());
			std::string message, file;
			size_t line, original;
			while (std::getline(messagesLog, message))
			{
				const std::string prefix = "ERROR: 0:";
				if (message.compare(0, prefix.size(), prefix) != 0) continue;
				std::istringstream location(message.substr(prefix.size()));
				if (location >> line && location.peek() == ':' && source.ResolveLine(line, file, original))
				{
					KG_LOGE(LM_RENDER, "%s(%zu) %s", file.c_str(), original, message.c_str());
				}
			}
			KG_LOGE(LM_RENDER, "[Generate SpirV] Parse Failed\n%s", shader->getInfoLog());
			return false;
		}

		std::unique_ptr<glslang::TProgram> program(KNEW glslang::TProgram());
		program->addShader(shader.get());
		if (!program->link(messages))
		{
			KG_LOGE(LM_RENDER, "[Generate SpirV] Link Failed\n%s", program->getInfoLog());
			return false;
		}

		glslang::SpvOptions options;

		options.validate = true;
		options.disableOptimizer = enableDebug;
		options.generateDebugInfo = enableDebug;
		options.emitNonSemanticShaderDebugInfo = enableDebug;
		options.emitNonSemanticShaderDebugSource = enableDebug;

		glslang::GlslangToSpv(*program->getIntermediate(language), spirv, &options);

		spirvOpt = spirv;
	}
	return true;
}

bool KVulkanShader::GenerateReflection(const std::vector<unsigned int>& spirv, KShaderInformation& information)
{
	spirv_cross::Compiler compiler(spirv);
	spirv_cross::ShaderResources resources = compiler.get_shader_resources();

	information.constants.clear();
	information.dynamicConstants.clear();
	information.constants.reserve(resources.uniform_buffers.size());

	auto SPIRV_BaseType_To_ConstantMemberType =
		[](spirv_cross::SPIRType::BaseType baseType)
		->KShaderInformation::Constant::ConstantMemberType
	{
		if (baseType == spirv_cross::SPIRType::Boolean)
		{
			return KShaderInformation::Constant::CONSTANT_MEMBER_TYPE_BOOL;
		}
		else if (baseType == spirv_cross::SPIRType::Int)
		{
			return KShaderInformation::Constant::CONSTANT_MEMBER_TYPE_INT;
		}
		else if (baseType == spirv_cross::SPIRType::Float)
		{
			return KShaderInformation::Constant::CONSTANT_MEMBER_TYPE_FLOAT;
		}
		else
		{
			return KShaderInformation::Constant::CONSTANT_MEMBER_TYPE_UNKNOWN;
		}
	};

	// https://techblog.sega.jp/entry/2017/03/27/100000

	for (const spirv_cross::Resource& block : resources.storage_buffers)
	{
		const spirv_cross::SPIRType& type = compiler.get_type(block.type_id);

		KShaderInformation::Storage storage;
		storage.descriptorSetIndex = (uint16_t)compiler.get_decoration(block.id, spv::DecorationDescriptorSet);
		storage.bindingIndex = (uint16_t)compiler.get_decoration(block.id, spv::DecorationBinding);
		storage.size = (uint16_t)(type.basetype == spirv_cross::SPIRType::Struct ? compiler.get_declared_struct_size(type) : 0);
		storage.arraysize = type.array.empty() ? 0 : type.array[0];
		
		information.storageBuffers.push_back(storage);
	}

	for (const spirv_cross::Resource& block : resources.storage_images)
	{
		const spirv_cross::SPIRType& type = compiler.get_type(block.type_id);

		KShaderInformation::Storage storage;
		storage.descriptorSetIndex = (uint16_t)compiler.get_decoration(block.id, spv::DecorationDescriptorSet);
		storage.bindingIndex = (uint16_t)compiler.get_decoration(block.id, spv::DecorationBinding);
		storage.size = (uint16_t)(type.basetype == spirv_cross::SPIRType::Struct ? compiler.get_declared_struct_size(type) : 0);
		storage.arraysize = type.array.empty() ? 0 : type.array[0];

		information.storageImages.push_back(storage);
	}

	for (const spirv_cross::Resource& block : resources.uniform_buffers)
	{
		const spirv_cross::SPIRType& type = compiler.get_type(block.base_type_id);

		KShaderInformation::Constant constant;
		constant.descriptorSetIndex = (uint16_t)compiler.get_decoration(block.id, spv::DecorationDescriptorSet);
		constant.bindingIndex = (uint16_t)compiler.get_decoration(block.id, spv::DecorationBinding);
		constant.size = (uint16_t)compiler.get_declared_struct_size(type);

		uint32_t memberCount = (uint32_t)type.member_types.size();
		constant.members.reserve(memberCount);
		for (uint32_t i = 0; i < memberCount; ++i)
		{
			uint32_t memberTypeID = type.member_types[i];
			const spirv_cross::SPIRType& memberType = compiler.get_type(memberTypeID);

			KShaderInformation::Constant::ConstantMember member;
			member.type = SPIRV_BaseType_To_ConstantMemberType(memberType.basetype);
			member.name = compiler.get_member_name(block.base_type_id, i);
			member.offset = (uint16_t)compiler.type_struct_member_offset(type, i);
			member.size = (uint16_t)compiler.get_declared_struct_member_size(type, i);
			member.arrayCount = (uint8_t)memberType.array.empty() ? 0 : memberType.array[0];
			member.vecSize = (uint8_t)memberType.vecsize;
			member.dimension = (uint8_t)memberType.columns;

			constant.members.push_back(member);
		}

		if (KStringUtil::EndsWith(block.name, DYNAMIC_UNIFORM_BUFFER_SUFFIX))
		{
			information.dynamicConstants.push_back(constant);
		}
		else
		{
			information.constants.push_back(constant);
		}
	}

	information.pushConstants.clear();
	information.pushConstants.reserve(resources.push_constant_buffers.size());

	for (const spirv_cross::Resource& block : resources.push_constant_buffers)
	{
		const spirv_cross::SPIRType& type = compiler.get_type(block.base_type_id);

		KShaderInformation::Constant constant;
		constant.descriptorSetIndex = (uint16_t)compiler.get_decoration(block.id, spv::DecorationDescriptorSet);
		constant.bindingIndex = (uint16_t)compiler.get_decoration(block.id, spv::DecorationBinding);
		constant.size = (uint16_t)compiler.get_declared_struct_size(type);

		uint32_t memberCount = (uint32_t)type.member_types.size();
		constant.members.reserve(memberCount);
		for (uint32_t i = 0; i < memberCount; ++i)
		{
			uint32_t memberTypeID = type.member_types[i];
			const spirv_cross::SPIRType& memberType = compiler.get_type(memberTypeID);

			KShaderInformation::Constant::ConstantMember member;
			member.type = SPIRV_BaseType_To_ConstantMemberType(memberType.basetype);
			member.name = compiler.get_member_name(block.base_type_id, i);
			member.offset = (uint16_t)compiler.type_struct_member_offset(type, i);
			member.size = (uint16_t)compiler.get_declared_struct_member_size(type, i);
			member.arrayCount = (uint8_t)memberType.array.empty() ? 0 : memberType.array[0];
			member.vecSize = (uint8_t)memberType.vecsize;
			member.dimension = (uint8_t)memberType.columns;

			constant.members.push_back(member);
		}

		information.pushConstants.push_back(constant);
	}

	information.textures.clear();
	information.textures.reserve(resources.sampled_images.size());

	for (const spirv_cross::Resource& block : resources.sampled_images)
	{
		const spirv_cross::SPIRType& type = compiler.get_type(block.type_id);

		KShaderInformation::Texture texture;

		texture.descriptorSetIndex = (uint16_t)compiler.get_decoration(block.id, spv::DecorationDescriptorSet);
		texture.bindingIndex = (uint16_t)compiler.get_decoration(block.id, spv::DecorationBinding);
		texture.attachmentIndex = (uint16_t)compiler.get_decoration(block.id, spv::DecorationInputAttachmentIndex);
		texture.arraysize = type.array.empty() ? 0 : type.array[0];
		texture.runtimeArray = !type.array.empty() && type.array[0] == 0;

		information.textures.push_back(texture);
	}

	return true;
}

// Reflect the actual module. Keep the full vertex declaration for multi-location inputs.
static uint64_t VertexLocations(const std::vector<unsigned int>& spirv)
{
	spirv_cross::Compiler compiler(spirv);
	const auto resources = compiler.get_shader_resources();
	uint64_t mask = 0;
	for (const auto& input : resources.stage_inputs)
	{
		const auto& type = compiler.get_type(input.type_id);
		if (!compiler.has_decoration(input.id, spv::DecorationLocation) || type.columns != 1 ||
			!type.array.empty() || type.width > 32 || type.basetype == spirv_cross::SPIRType::Struct) return UINT64_MAX;
		const uint32_t location = compiler.get_decoration(input.id, spv::DecorationLocation);
		if (location >= 64) return UINT64_MAX;
		mask |= uint64_t(1) << location;
	}
	return mask;
}

KVulkanShader::ShaderInitResult KVulkanShader::InitFromFileImpl(const std::string& path, VkShaderModule* pModule, KShaderInformation& information)
{
	m_SourceFile->SetHeaderText("#version 460 core\n");
	m_SourceFile->SetIOHooker(KRenderGlobal::ShaderManager.GetSourceFileIOHooker());
	m_SourceFile->AddIncludeSource(KRenderGlobal::ShaderManager.GetBindingGenerateCode());

	if (m_SourceFile->Open(path.c_str()))
	{
		std::vector<unsigned int> spirvNoOpt;
		std::vector<unsigned int> spirv;

		if (GenerateSpirV(m_Type, *m_SourceFile, m_EnableSourceDebug, spirvNoOpt, spirv))
		{
			GenerateReflection(spirvNoOpt, information);
			const uint64_t locations = m_Type == ST_VERTEX ? VertexLocations(spirv) : UINT64_MAX;

			if (InitFromStringImpl((const char*)spirv.data(), spirv.size() * sizeof(decltype(spirv[0])), pModule) == SHADER_INIT_SUCCESS)
			{
				m_VertexLocations = locations;
				return SHADER_INIT_SUCCESS;
			}
			else
			{
				return SHADER_INIT_COMPILE_FAILURE;
			}
		}
		else
		{
			const char* annotatedSource = m_SourceFile->GetAnnotatedSource();
			KG_LOGE(LM_RENDER, "[Generate SpirV Failed]\n<%s>\n%s\n", path.c_str(), annotatedSource);
			return SHADER_INIT_COMPILE_FAILURE;
		}
	}
	else
	{
		KG_LOGE(LM_RENDER, "File not found <%s>\n", path.c_str());
		return SHADER_INIT_FILE_NOT_FOUNT;
	}
}

KVulkanShader::ShaderInitResult KVulkanShader::InitFromStringImpl(const char* code, size_t len, VkShaderModule* pModule)
{
	using namespace KVulkanGlobal;

	VkShaderModuleCreateInfo createInfo = {};
	createInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	createInfo.codeSize = len;
	createInfo.pCode = reinterpret_cast<const uint32_t*>(code);

	if (VK_CHECK_OOM(vkCreateShaderModule(device, &createInfo, nullptr, pModule)) == VK_SUCCESS)
	{
		InitConstant();
		KVulkanHelper::DebugUtilsSetObjectName(device, (uint64_t)(*pModule), VK_OBJECT_TYPE_SHADER_MODULE, GetPath());
		return SHADER_INIT_SUCCESS;
	}

	return SHADER_INIT_COMPILE_FAILURE;
}

bool KVulkanShader::DebugDump()
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	const char* annotatedSource = m_SourceFile->GetAnnotatedSource();
	if (annotatedSource)
	{
		KG_LOGE(LM_RENDER, "[DebugDump]\nSource:<%s>\nContent:\n%s\n", m_Path.c_str(), annotatedSource);
	}
	return true;
}

bool KVulkanShader::AddMacro(const MacroPair& macroPair)
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	if (m_ResourceState == RS_UNLOADED)
	{
		ASSERT_RESULT(m_SourceFile);
		return m_SourceFile->AddMacro(macroPair);
	}
	return false;
}

bool KVulkanShader::RemoveAllMacro()
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	if (m_ResourceState == RS_UNLOADED)
	{
		ASSERT_RESULT(m_SourceFile);
		return m_SourceFile->RemoveAllMacro();
	}
	return false;
}

bool KVulkanShader::GetAllMacro(std::vector<MacroPair>& macros)
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	ASSERT_RESULT(m_SourceFile);
	return m_SourceFile->GetAllMacro(macros);
	return true;
}

bool KVulkanShader::AddIncludeSource(const IncludeSource& includeSource)
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	ASSERT_RESULT(m_SourceFile);
	return m_SourceFile->AddIncludeSource(includeSource);
	return true;
}

bool KVulkanShader::RemoveAllIncludeSource()
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	ASSERT_RESULT(m_SourceFile);
	return m_SourceFile->RemoveAllIncludeSource();
	return true;
}

bool KVulkanShader::GetAllIncludeSource(std::vector<IncludeSource>& includeSource)
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	ASSERT_RESULT(m_SourceFile);
	return m_SourceFile->GetAllIncludeSource(includeSource);
	return true;
}

bool KVulkanShader::AddIncludeFile(const IncludeFile& includeFile)
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	ASSERT_RESULT(m_SourceFile);
	return m_SourceFile->AddIncludeFile(includeFile);
	return true;
}

bool KVulkanShader::RemoveAllIncludeFile()
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	ASSERT_RESULT(m_SourceFile);
	return m_SourceFile->RemoveAllIncludeFile();
	return true;
}

bool KVulkanShader::GetAllIncludeFile(std::vector<IncludeFile>& includeFile)
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	ASSERT_RESULT(m_SourceFile);
	return m_SourceFile->GetAllIncludeFile(includeFile);
	return true;
}

bool KVulkanShader::SetSourceDebugEnable(bool enable)
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	m_EnableSourceDebug = enable;
	return true;
}

bool KVulkanShader::InitFromFile(ShaderType type, const std::string& path, bool async)
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	DestroyDevice(m_ShaderModule);
	m_Information = {};
	m_Path = path;
	m_Type = type;
	m_ResourceState = RS_DEVICE_LOADING;

	if (async)
	{
		m_LoadTask = GetTaskGraphManager()->CreateAndDispatch(MakeLambdaTaskWork([this]()
		{
			LoadFromFile();
		}, "Load shader from file"), NamedThread::ANY_THREAD, {}, m_Path.c_str());
		if (!m_LoadTask)
		{
			m_ResourceState = RS_UNLOADED;
			return false;
		}
		return true;
	}
	LoadFromFile();
	return WaitForResult();
}

bool KVulkanShader::InitFromString(ShaderType type, const std::vector<char>& code, bool async)
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();
	DestroyDevice(m_ShaderModule);
	m_Information = {};
	m_Path = "";
	m_Type = type;
	m_ResourceState = RS_DEVICE_LOADING;

	if (async)
	{
		m_LoadTask = GetTaskGraphManager()->CreateAndDispatch(MakeLambdaTaskWork([this, code]()
		{
			LoadFromString(code);
		}, "Load shader from source"), NamedThread::ANY_THREAD, {});
		if (!m_LoadTask)
		{
			m_ResourceState = RS_UNLOADED;
			return false;
		}
		return true;
	}
	LoadFromString(code);
	return WaitForResult();
}

bool KVulkanShader::InitConstant()
{
	size_t constantSize = 0;
	for(auto& pair : m_ConstantEntries)
	{
		constantSize += pair.second.data.size();
	}
	m_ConstantData.resize(constantSize);

	m_SpecializationMapEntry.clear();
	m_SpecializationMapEntry.reserve(m_ConstantEntries.size());
	for(auto& pair : m_ConstantEntries)
	{
		VkSpecializationMapEntry entry = {};
		ConstantEntryInfo& info = pair.second;

		entry.constantID = pair.first;
		entry.offset = info.offset;
		entry.size = info.data.size();

		memcpy(m_ConstantData.data() + entry.offset, info.data.data(), entry.size);

		m_SpecializationMapEntry.push_back(entry);
	}

	ZERO_MEMORY(m_SpecializationInfo);

	m_SpecializationInfo.mapEntryCount = (uint32_t)m_ConstantEntries.size();
	m_SpecializationInfo.pMapEntries = m_SpecializationMapEntry.data();
	m_SpecializationInfo.dataSize = m_ConstantData.size();
	m_SpecializationInfo.pData = m_ConstantData.data();

	return true;
}

bool KVulkanShader::DestroyDevice(VkShaderModule& module)
{
	if(module != VK_NULL_HANDLE)
	{
		vkDestroyShaderModule(KVulkanGlobal::device, module, nullptr);
		module = VK_NULL_HANDLE;
	}
	return true;
}

bool KVulkanShader::UnInit()
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();

	DestroyDevice(m_ShaderModule);
	m_ConstantData.clear();
	m_Path = "";

	m_ResourceState = RS_UNLOADED;
	guard.unlock();

	for (ShaderInvalidCallback* callback : m_InvalidCallbacks)
	{
		(*callback)(this);
	}
	m_InvalidCallbacks.clear();

	return true;
}

bool KVulkanShader::RegisterInvalidCallback(ShaderInvalidCallback* callback)
{
	if (callback)
	{
		auto it = std::find(m_InvalidCallbacks.begin(), m_InvalidCallbacks.end(), callback);
		if (it == m_InvalidCallbacks.end())
		{
			m_InvalidCallbacks.push_back(callback);
		}
		return true;
	}
	return false;
}

bool KVulkanShader::UnRegisterInvalidCallback(ShaderInvalidCallback* callback)
{
	if (callback)
	{
		auto it = std::find(m_InvalidCallbacks.begin(), m_InvalidCallbacks.end(), callback);
		if (it != m_InvalidCallbacks.end())
		{
			m_InvalidCallbacks.erase(it);
		}
		return true;
	}
	return false;
}

const KShaderInformation& KVulkanShader::GetInformation()
{
	return m_Information;
}

ShaderType KVulkanShader::GetType()
{
	return m_Type;
}

const char* KVulkanShader::GetPath()
{
	return m_Path.c_str();
}

bool KVulkanShader::Reload()
{
	std::unique_lock<std::mutex> guard(m_LoadTaskLock);
	WaitLoadTask();

	if (!m_Path.empty())
	{
		m_ResourceState = RS_DEVICE_LOADING;
		return LoadFromFile();
	}

	return false;
}
