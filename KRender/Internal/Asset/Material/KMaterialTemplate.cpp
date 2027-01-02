#include "KMaterialTemplate.h"
#include "Internal/KRenderGlobal.h"
#include "KBase/Interface/IKFileSystem.h"
#include "KBase/Interface/IKLog.h"
#include <algorithm>

namespace
{
	bool ReadFile(FileSystemDomain domain, const std::string& path, std::string& text)
	{
		auto system = KFileSystem::Manager->GetFileSystem(domain);
		IKDataStreamPtr data;
		if (!system || !system->Open(path, IT_FILEHANDLE, data)) return false;
		text.resize(data->GetSize());
		bool ok = text.empty() || data->Read(&text[0], text.size());
		data->Close();
		return ok;
	}
}

KMaterialLang::Sources MaterialSources()
{
	KMaterialLang::Sources sources;
	sources.resource = [](const std::string& path, std::string& text)
	{
		return ReadFile(FSD_RESOURCE, path, text) || ReadFile(FSD_BACKUP, path, text);
	};
	sources.shader = [](const std::string& path, std::string& text) { return ReadFile(FSD_SHADER, path, text); };
	sources.textureExists = [](const std::string& path)
	{
		for (auto domain : { FSD_RESOURCE, FSD_BACKUP })
		{
			auto system = KFileSystem::Manager->GetFileSystem(domain);
			if (system && system->IsFileExist(path)) return true;
		}
		return false;
	};
	return sources;
}

KMaterialPassRouter::~KMaterialPassRouter()
{
	for (auto map : { &main, &prePass, &peel, &aBuffer, &feedback, &staticCSM, &dynamicCSM }) map->UnInit();
}

bool KMaterialPassRouter::Init(const KMaterialDesc& desc, const KMaterialCompileArtifact& artifact, bool async)
{
	auto init = [&](KShaderMap& map, const char* vs, const char* fs, const char* macro)
	{
		KShaderMapInitContext context;
		context.vsFile = vs;
		context.fsFile = fs;
		context.includeSources.emplace_back("material_generate_code.h", artifact.code);
		if (!artifact.vertexCode.empty())
			context.includeSources.emplace_back("material_vertex_code.h", artifact.vertexCode);
		context.macros.emplace_back("KMAT_RUNTIME", "1");
		if (macro) context.macros.emplace_back(macro, "1");
		if (!map.Init(context, async)) return false;
		return async || (map.GetVSInformation() && map.GetFSInformation());
	};
	if (desc.domain > KMaterialDomain::Custom)
		return init(main, "postprocess/screenquad.vert", "material_generate_code.h", "KMAT_SCREEN");
	if (desc.domain == KMaterialDomain::Custom)
		return init(main, "material_generate_code.h", "material_generate_code.h", nullptr);

	const char* vertex = "shading/basepass.vert";
	const char* surface = "shading/basepass.frag";
	const char* translucent = "shading/translucent.frag";
	const char* shadow = "shadow/cascaded/shadow.frag";
	if (desc.blend >= KMaterialBlendMode::Translucent)
	{
		return init(main, vertex, translucent, "TRANSRPANT_PASS") &&
			init(peel, vertex, translucent, "DEPTH_PEELING_TRANSRPANT_PASS") &&
			init(aBuffer, vertex, translucent, "DEPTH_PEELING_OUTPUT_TO_ABUFFER");
	}
	if (!init(main, vertex, surface, "BASE_PASS") || !init(prePass, vertex, surface, "PRE_PASS")) return false;
	if (desc.castShadow &&
		(!init(staticCSM, "shadow/cascaded/static_shadow.vert", shadow, "SHADOW_PASS") ||
		 !init(dynamicCSM, "shadow/cascaded/dynamic_shadow.vert", shadow, "CASCADED_SHADOW_PASS"))) return false;
	return desc.textures.empty() || init(feedback, "virtualtexture/vt_basepass.vert",
		"virtualtexture/vt_basepass.frag", "VIRTUAL_TEXTURE_FEEDBACK_PASS");
}

std::shared_ptr<KMaterialTemplate> KMaterialManager::AcquireTemplate(const KMaterialDesc& desc, bool async, bool refresh)
{
	if (refresh)
		for (auto& prototype : m_PbrPrototypes) prototype = {};
	auto& cached = m_Templates[desc.templateContentHash];
	auto existing = cached.lock();
	if (existing && !refresh) return existing;
	auto result = std::make_shared<KMaterialTemplate>();
	result->desc = desc;
	result->artifact = KMaterialLang::EmitGLSL(desc);
	auto source = GetSourceFile();
	source->SetIOHooker(KRenderGlobal::ShaderManager.GetSourceFileIOHooker());
	source->AddIncludeSource(KRenderGlobal::ShaderManager.GetBindingGenerateCode());
	source->AddIncludeSource({ "material_generate_code.h", result->artifact.code });
	for (auto entry : result->artifact.includeSources)
	{
		std::transform(entry.first.begin(), entry.first.end(), entry.first.begin(), [](unsigned char c) { return char(std::tolower(c)); });
		source->AddIncludeSource({ entry.first, entry.second });
	}
	if (!source->Open("material_generate_code.h")) return nullptr;
	result->artifact.code = source->GetFinalSource();
	if (!result->artifact.vertexCode.empty())
	{
		source->AddIncludeSource({ "material_vertex_code.h", result->artifact.vertexCode });
		if (!source->Open("material_vertex_code.h")) return nullptr;
		result->artifact.vertexCode = source->GetFinalSource();
	}
	// Re-expand transitive GLSL includes before deciding an explicit reload is a no-op.
	if (existing && existing->artifact.code == result->artifact.code && existing->artifact.vertexCode == result->artifact.vertexCode &&
		existing->passes.main.GetVSInformation() && existing->passes.main.GetFSInformation()) return existing;
	if (!result->passes.Init(desc, result->artifact, async)) return nullptr;
	cached = result;
	return result;
}

bool KMaterialParameterBlock::Init(const KMaterialInstanceDesc& instance, const KMaterialParameterBlock* previous)
{
	m_Initial = instance.initialParamBytes;
	m_Data->bytes = m_Initial;
	for (const auto& field : instance.resolvedTemplate.params)
	{
		using Type = KMaterialParamType;
		const auto type = field.type == Type::Bool ? MaterialValueType::BOOL :
			(field.type == Type::Int || field.type >= Type::IVec2 ? MaterialValueType::INT : MaterialValueType::FLOAT);
		auto* initial = m_Data->bytes.data() + field.offset;
		auto oldValue = previous ? previous->GetValue(field.name) : nullptr;
		if (oldValue && oldValue->GetType() == type && oldValue->GetVecSize() * 4 == field.size)
		{
			// Preserve editor edits only if the file did not supply a changed value.
			auto oldOffset = previous->m_Offsets.at(field.name);
			if (std::memcmp(previous->m_Initial.data() + oldOffset, initial, field.size) == 0)
				oldValue->WriteShaderData(initial, field.size);
		}
		m_Offsets.emplace(field.name, field.offset);
		bool flag = initial[0] != 0;
		if (!KMaterialParameter::CreateValue(field.name, type, uint8_t(field.size / 4), type == MaterialValueType::BOOL ?
			static_cast<const void*>(&flag) : initial)) return false;
		GetValue(field.name)->OnWrite([data = m_Data, offset = field.offset, size = field.size](const IKMaterialValue& value)
		{
			if (value.WriteShaderData(data->bytes.data() + offset, size)) ++data->revision;
		});
	}
	return true;
}

bool KMaterialParameterBlock::Copy(void* dst, size_t capacity, uint32_t flagsOffset, uint32_t flags) const
{
	if (!dst || capacity < m_Data->bytes.size() || flagsOffset + sizeof(flags) > m_Data->bytes.size()) return false;
	std::memcpy(dst, m_Data->bytes.data(), m_Data->bytes.size());
	std::memcpy(static_cast<uint8_t*>(dst) + flagsOffset, &flags, sizeof(flags));
	return true;
}
