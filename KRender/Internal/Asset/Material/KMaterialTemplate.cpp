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

void KMaterialPassRouter::Init(const KMaterialDesc& desc, const KMaterialCompileArtifact& artifact, bool async)
{
	for (KMaterialPass pass : GetMaterialPasses(desc))
	{
		KShaderMap* map = &main;
		switch (pass)
		{
		case KMaterialPass::Pre:           map = &prePass; break;
		case KMaterialPass::StaticShadow:  map = &staticCSM; break;
		case KMaterialPass::DynamicShadow: map = &dynamicCSM; break;
		case KMaterialPass::Feedback:      map = &feedback; break;
		case KMaterialPass::Peel:          map = &peel; break;
		case KMaterialPass::ABuffer:       map = &aBuffer; break;
		default: break;
		}
		map->Init(pass, desc, artifact, async);
	}
}

bool KMaterialPassRouter::ValidateReplacement(const KMaterialPassRouter& previous, uint8_t vtMask)
{
	return main.ValidateReplacement(previous.main, vtMask) &&
		prePass.ValidateReplacement(previous.prePass, vtMask) &&
		staticCSM.ValidateReplacement(previous.staticCSM, vtMask) &&
		dynamicCSM.ValidateReplacement(previous.dynamicCSM, vtMask) &&
		feedback.ValidateReplacement(previous.feedback, vtMask) &&
		peel.ValidateReplacement(previous.peel, vtMask) &&
		aBuffer.ValidateReplacement(previous.aBuffer, vtMask);
}

bool KMaterialPassRouter::HasFailures() const
{
	for (auto map : { &main, &prePass, &peel, &aBuffer, &feedback, &staticCSM, &dynamicCSM })
		if (map->HasFailures()) return true;
	return false;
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
	// Code identity includes expanded dependencies, not instance values or reflection addresses.
	// Preserve the emitted template hash for tooling, and fingerprint the actual generated pair.
	uint64_t fingerprint = 14695981039346656037ull;
	for (const auto* code : { &result->artifact.code, &result->artifact.vertexCode })
	{
		for (unsigned char byte : *code) fingerprint = (fingerprint ^ byte) * 1099511628211ull;
		fingerprint *= 1099511628211ull;
	}
	result->artifact.contentHash = fingerprint;
	if (existing && existing->artifact.code == result->artifact.code &&
		existing->artifact.vertexCode == result->artifact.vertexCode && !existing->passes.HasFailures())
		return existing;
	result->passes.Init(result->desc, result->artifact, async);
	// Publish a refreshed candidate only once its actual requested keys have been validated.
	if (!refresh) cached = result;
	return result;
}

void KMaterialManager::PublishTemplate(const std::shared_ptr<KMaterialTemplate>& materialTemplate)
{
	m_Templates[materialTemplate->desc.templateContentHash] = materialTemplate;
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
