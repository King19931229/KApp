#pragma once
#include "KMaterialDesc.h"
#include <functional>

struct IKSourceFile;

namespace KMaterialLang
{
	using Reader = std::function<bool(const std::string&, std::string&)>;
	struct Sources
	{
		Reader resource, shader;
		std::function<bool(const std::string&)> textureExists;
	};

	bool Parse(const std::string& path, const std::string& text, const Sources& sources,
		KMaterialInstanceDesc& result, Diagnostics& diagnostics);
	// Reformat DSL whitespace without modifying comments, string literals or shader bodies.
	bool Format(const std::string& path, const std::string& text, std::string& output, Diagnostics& diagnostics);
	bool WriteValues(const std::string& text, const KMaterialDesc& desc, const std::vector<uint8_t>& bytes,
		std::string& output, Diagnostics& diagnostics);
	void ComputeLayout(KMaterialDesc& desc);
	void InitializeParameters(KMaterialInstanceDesc& instance);
	void UpdateTextureFlags(KMaterialInstanceDesc& instance);
	KMaterialCompileArtifact EmitGLSL(const KMaterialDesc& desc);
	// Resolve the generated source-id fences after IKSourceFile expands all pass includes.
	std::string FinalizeGLSL(IKSourceFile& source, const std::string& materialPath, bool annotate = false);
	bool ConvertFromMeshRawMaterial(const KMeshRawData::Material& mesh, const Sources& sources,
		KMaterialInstanceDesc& result, Diagnostics& diagnostics, KMaterialInstanceDesc* prototype = nullptr);
}
