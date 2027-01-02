#pragma once
#include "Internal/ShaderMap/KShaderMap.h"
#include "KMaterialParameter.h"
#include "KBase/Publish/Material/KMaterialLang.h"

struct KMaterialPassRouter
{
	KShaderMap main, prePass, peel, aBuffer, feedback, staticCSM, dynamicCSM;

	void Init(const KMaterialDesc& desc, const KMaterialCompileArtifact& artifact, bool async);
	bool ValidateReplacement(const KMaterialPassRouter& previous, uint8_t vtMask);
	bool HasFailures() const;
};

struct KMaterialTemplate
{
	KMaterialDesc desc;
	KMaterialCompileArtifact artifact;
	KMaterialPassRouter passes;
};

class KMaterialParameterBlock final : public KMaterialParameter
{
	struct Storage
	{
		std::vector<uint8_t> bytes;
		uint64_t revision = 0;
	};
	std::shared_ptr<Storage> m_Data = std::make_shared<Storage>();
	std::vector<uint8_t> m_Initial;
	std::unordered_map<std::string, uint32_t> m_Offsets;
public:
	bool Init(const KMaterialInstanceDesc& instance, const KMaterialParameterBlock* previous);
	// The template owns the layout. Editors can only change existing values.
	bool CreateValue(const std::string&, MaterialValueType, uint8_t, const void*) override { return false; }
	bool RemoveValue(const std::string&) override { return false; }
	bool RemoveAllValues() override { return false; }
	bool Copy(void* dst, size_t capacity, uint32_t flagsOffset, uint32_t flags) const;
	bool MatchesInitial(const std::vector<uint8_t>& bytes) const { return bytes == m_Initial; }
	uint64_t Revision() const { return m_Data->revision; }
};

KMaterialLang::Sources MaterialSources();
