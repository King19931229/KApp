#pragma once
#include "KBase/Publish/Material/KMaterialLang.h"
#include <filesystem>

namespace fs = std::filesystem;

struct Report
{
	std::string path;
	KMaterialInstanceDesc instance;
	KMaterialLang::Diagnostics diagnostics;
	std::vector<std::string> passes;
	void Error(const std::string& code, const std::string& message, const std::string& pass = "")
	{
		diagnostics.push_back({ KMaterialDiagnostic::Severity::Error, code, path, 1, 1, message, "", pass });
	}
};

bool ReadFile(const fs::path& path, std::string& text);
void RunPasses(Report& report, const KMaterialLang::Sources& sources, const std::string& pass, bool emit, bool variants);
