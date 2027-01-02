#pragma once
#include "Interface/IKShader.h"
#include "Interface/IKMaterial.h"
#include "KBase/Publish/Material/KMaterialPermutation.h"
#include <unordered_map>

// The owning material template outlives its maps. Shader compilation jobs only
// own IKShader objects and never publish into these render-side lookup tables.
class KShaderMap
{
public:
	KShaderMap() = default;
	KShaderMap(const KShaderMap&) = delete;
	KShaderMap& operator=(const KShaderMap&) = delete;

	void Init(KMaterialPass pass, const KMaterialDesc& desc, const KMaterialCompileArtifact& artifact, bool async);
	bool IsInit() const { return m_Pass != nullptr; }
	bool IsAsync() const { return m_Async; }
	bool IsPermutationLoaded(const KMaterialVSPermutation& vs, uint8_t vtMask) const;

	IKShaderPtr GetVS(const KMaterialVSPermutation& vs, uint8_t vtMask);
	IKShaderPtr GetFS(const KMaterialFSPermutation& fs);
	bool ValidateReplacement(const KShaderMap& previous, uint8_t vtMask);
	bool HasFailures() const;

private:
	using Cache = std::unordered_map<uint32_t, KShaderRef>;
	Cache m_VS, m_FS;
	const KMaterialPassDesc* m_Pass = nullptr;
	const KMaterialDesc* m_Desc = nullptr;
	const KMaterialCompileArtifact* m_Artifact = nullptr;
	uint8_t m_TextureMask = 0;
	bool m_Async = false;
	bool m_RecordRequests = false;

	IKShaderPtr Acquire(ShaderType stage, uint32_t key, KShaderCompileEnvironment& env, Cache& cache);
	IKShaderPtr FindOrAcquireVS(const KMaterialVSPermutation& vs);
	static IKShaderPtr Usable(const KShaderRef& ref);
	static bool Ready(const Cache& cache, uint32_t key);
};
