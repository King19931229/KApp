#include "KShaderMap.h"
#include "Internal/KRenderGlobal.h"
#include "KBase/Interface/IKLog.h"
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <set>
#include <tuple>

namespace
{
	// Opt-in capture of real VS/FS pairs. Keep the file readable between draws.
	class RequestManifest
	{
		std::set<std::tuple<uint64_t, KMaterialPass, uint32_t, uint32_t>> m_Seen;
		FILE* m_Stream = nullptr;
		std::mutex m_Output;

	public:
		RequestManifest()
		{
#ifdef _MSC_VER
			char* path = nullptr;
			size_t length = 0;
			_dupenv_s(&path, &length, "KAPP_SHADER_MANIFEST");
#else
			const char* path = std::getenv("KAPP_SHADER_MANIFEST");
#endif
			if (path && *path)
			{
#ifdef _MSC_VER
				fopen_s(&m_Stream, path, "wb");
#else
				m_Stream = std::fopen(path, "wb");
#endif
				if (m_Stream) std::fputs("[]", m_Stream);
				else KG_LOGE(LM_RENDER, "Cannot create shader manifest %s", path);
			}
#ifdef _MSC_VER
			std::free(path);
#endif
		}
		~RequestManifest() { if (m_Stream) std::fclose(m_Stream); }
		bool Enabled() const { return m_Stream != nullptr; }

		void Record(uint64_t hash, const KMaterialPassDesc& pass, uint32_t vs, uint32_t fs)
		{
			std::lock_guard<std::mutex> guard(m_Output);
			if (!m_Seen.emplace(hash, pass.pass, vs, fs).second) return;
			std::fseek(m_Stream, -1, SEEK_END);
			std::fprintf(m_Stream, "%s{\"version\":1,\"templateHash\":\"0x%016llx\",\"pass\":\"%s\",\"vsKey\":%u,\"fsKey\":%u}]",
				m_Seen.size() == 1 ? "" : ",\n", static_cast<unsigned long long>(hash), pass.name, vs, fs);
			std::fflush(m_Stream);
		}
	};

	RequestManifest& Manifest()
	{
		static RequestManifest manifest;
		return manifest;
	}
}

void KShaderMap::Init(KMaterialPass pass, const KMaterialDesc& desc, const KMaterialCompileArtifact& artifact, bool async)
{
	ASSERT_RESULT(!IsInit());
	m_Pass = &GetMaterialPassDesc(pass);
	m_Desc = &desc;
	m_Artifact = &artifact;
	m_TextureMask = GetMaterialTextureMask(desc);
	m_Async = async;
	m_RecordRequests = Manifest().Enabled();
}

IKShaderPtr KShaderMap::GetVS(const KMaterialVSPermutation& vs, uint8_t vtMask)
{
	if (!m_Pass || !vs.IsValid() || !IsMaterialDrawSupported(*m_Desc, m_Pass->pass, vs.drawMode)) return nullptr;
	if (m_RecordRequests)
		Manifest().Record(m_Desc->templateContentHash, *m_Pass, vs.GetKey(), MakeMaterialFS(vs, vtMask & m_TextureMask).GetKey());
	return FindOrAcquireVS(vs);
}

IKShaderPtr KShaderMap::FindOrAcquireVS(const KMaterialVSPermutation& vs)
{
	const uint32_t key = vs.GetKey();
	auto it = m_VS.find(key);
	if (it != m_VS.end()) return Usable(it->second);

	KShaderCompileEnvironment env;
	vs.BuildDefines(env.defines);
	return Acquire(ST_VERTEX, key, env, m_VS);
}

IKShaderPtr KShaderMap::GetFS(const KMaterialFSPermutation& fs)
{
	const auto mode = fs.gpuScene ? KDrawMode::GPUScene : KDrawMode::Direct;
	if (!m_Pass || !IsMaterialDrawSupported(*m_Desc, m_Pass->pass, mode)) return nullptr;
	auto projected = fs;
	projected.virtualTextureMask &= m_TextureMask;
	const uint32_t key = projected.GetKey();
	auto it = m_FS.find(key);
	if (it != m_FS.end()) return Usable(it->second);

	KShaderCompileEnvironment env;
	projected.BuildDefines(env.defines);
	return Acquire(ST_FRAGMENT, key, env, m_FS);
}

IKShaderPtr KShaderMap::Acquire(ShaderType stage, uint32_t key, KShaderCompileEnvironment& env, Cache& cache)
{
	const bool vertex = stage == ST_VERTEX;
	const char* path = vertex ? m_Pass->vsFile : m_Pass->fsFile;
	m_Pass->BuildDefines(env.defines, vertex);
	env.includeSources.emplace_back("material_generate_code.h", m_Artifact->code);
	if (!m_Artifact->vertexCode.empty())
		env.includeSources.emplace_back("material_vertex_code.h", m_Artifact->vertexCode);

	KShaderRef shader;
	if (!KRenderGlobal::ShaderManager.Acquire(stage, path, env, shader, m_Async))
	{
		// A failed generation is retried on explicit refresh, never every frame.
		KG_LOGE(LM_RENDER, "%s shader failure: %s %s key=%u", m_Desc->sourcePath.c_str(), m_Pass->name, path, key);
		cache.emplace(key, KShaderRef{});
		return nullptr;
	}
	return Usable(cache.emplace(key, std::move(shader)).first->second);
}

IKShaderPtr KShaderMap::Usable(const KShaderRef& ref)
{
	return ref && ref->GetResourceState() != RS_UNLOADED ? ref.Get() : nullptr;
}

bool KShaderMap::Ready(const Cache& cache, uint32_t key)
{
	auto it = cache.find(key);
	return it != cache.end() && it->second && it->second->GetResourceState() == RS_DEVICE_LOADED;
}

bool KShaderMap::IsPermutationLoaded(const KMaterialVSPermutation& vs, uint8_t vtMask) const
{
	// Preserve the original direct + instanced readiness contract without issuing a request.
	auto instance = vs;
	instance.drawMode = KDrawMode::Instanced;
	return Ready(m_VS, vs.GetKey()) && Ready(m_VS, instance.GetKey()) &&
		Ready(m_FS, MakeMaterialFS(vs, vtMask & m_TextureMask).GetKey());
}

bool KShaderMap::HasFailures() const
{
	for (const Cache* cache : { &m_VS, &m_FS })
		for (const auto& entry : *cache)
			if (!entry.second || entry.second->GetResourceState() == RS_UNLOADED) return true;
	return false;
}

bool KShaderMap::ValidateReplacement(const KShaderMap& previous, uint8_t vtMask)
{
	if (!IsInit()) return true;

	// Rebuild the actual vertex paths and pair them with the new binding mask.
	// Newly introduced passes and never-drawn templates get one validation pair
	// only on an explicit edit, not during ordinary template creation.
	auto validate = [&](const KMaterialVSPermutation& vs)
	{
		auto vertex = FindOrAcquireVS(vs);
		auto fragment = GetFS(MakeMaterialFS(vs, vtMask));
		return vertex && fragment && vertex->WaitForShaderModule() && fragment->WaitForShaderModule();
	};
	// A binding-only refresh may share the old map. Snapshot keys before any acquisition.
	std::vector<uint32_t> keys;
	keys.reserve(previous.m_VS.size());
	for (const auto& entry : previous.m_VS) keys.push_back(entry.first);
	bool checked = false;
	for (const uint32_t key : keys)
	{
		KMaterialVSPermutation vs;
		if (!KMaterialVSPermutation::TryFromKey(key, vs)) return false;
		if (!IsMaterialDrawSupported(*m_Desc, m_Pass->pass, vs.drawMode)) continue;
		if (!validate(vs)) return false;
		checked = true;
	}
	return checked || validate({});
}
