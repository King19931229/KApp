#pragma once
#include "KBase/Publish/Material/KMaterialLang.h"
#include "KBase/Publish/Material/KMaterialPermutation.h"
#include <filesystem>

namespace fs = std::filesystem;

struct DrawRequest
{
	std::string templateHash, pass;
	uint32_t vsKey = 0, fsKey = 0;
	bool matched = false;
};

struct Coverage
{
	std::string mode;
	uint64_t candidates = 0, filtered = 0, compiled = 0, reused = 0, checkedPairs = 0;
	bool reusedTemplate = false;
	// On failure, retain just the offending pair. Full sweeps can contain
	// hundreds of thousands of draws, so never accumulate per-draw records.
	DrawRequest failure;
	std::string stage, host;
	std::vector<std::pair<std::string, std::string>> macros;
};

struct Report
{
	std::string path;
	KMaterialInstanceDesc instance;
	KMaterialLang::Diagnostics diagnostics;
	std::vector<std::string> passes;
	Coverage coverage;
	void Error(const std::string& code, const std::string& message, const std::string& pass = "")
	{
		diagnostics.push_back({ KMaterialDiagnostic::Severity::Error, code, path, 1, 1, message, "", pass });
	}
};

bool ReadFile(const fs::path& path, std::string& text);
void RunPasses(Report& report, const KMaterialLang::Sources& sources, const std::string& pass, bool emit, bool variants);
std::string TemplateHash(const KMaterialDesc& desc);
void CheckDraws(Report& report, const KMaterialLang::Sources& sources, const std::string& selected,
	std::vector<DrawRequest>& manifest);
