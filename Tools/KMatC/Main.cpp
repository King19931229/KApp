#include "Shader.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <io.h>
#include <fcntl.h>
#include <sstream>
#include <iomanip>
#include <unordered_map>

using namespace KMaterialLang;

bool ReadFile(const fs::path& path, std::string& text)
{
	std::ifstream input(path, std::ios::binary);
	if (!input) return false;
	text.assign(std::istreambuf_iterator<char>(input), {});
	return !input.bad();
}

namespace
{
	using Json = rapidjson::Writer<rapidjson::StringBuffer>;

	void WriteReport(Json& json, const Report& report)
	{
		const auto& desc = report.instance.resolvedTemplate;
		std::ostringstream hash;
		hash << "0x" << std::hex << std::setw(16) << std::setfill('0') << desc.templateContentHash;
		json.StartObject();
		json.Key("ok"); json.Bool(report.diagnostics.empty());
		json.Key("file"); json.String(report.path.c_str());
		json.Key("templateHash"); json.String(hash.str().c_str());
		json.Key("passesChecked"); json.StartArray();
		for (const auto& pass : report.passes) json.String(pass.c_str());
		json.EndArray();
		json.Key("layout"); json.StartObject();
		json.Key("size"); json.Uint(desc.paramBlockSize);
		json.Key("offsets"); json.StartObject();
		for (const auto& field : desc.params)
		{
			json.Key(field.name.c_str());
			json.Uint(field.offset);
		}
		json.Key("_kmatFlags"); json.Uint(desc.flagsOffset);
		json.EndObject();
		json.EndObject();
		json.Key("diagnostics"); json.StartArray();
		for (const auto& entry : report.diagnostics)
		{
			json.StartObject();
			json.Key("severity"); json.String(entry.severity == KMaterialDiagnostic::Severity::Error ? "error" : "warning");
			json.Key("code"); json.String(entry.code.c_str());
			json.Key("pass"); json.String(entry.pass.c_str());
			json.Key("file"); json.String(entry.file.c_str());
			json.Key("line"); json.Uint(entry.line);
			json.Key("column"); json.Uint(entry.column);
			json.Key("message"); json.String(entry.message.c_str());
			json.Key("hint"); json.String(entry.hint.c_str());
			json.EndObject();
		}
		json.EndArray();
		json.EndObject();
	}

	void Schema(Json& json, const fs::path& shaders)
	{
		json.StartObject();
		auto array = [&](const char* key, const auto& values)
		{
			json.Key(key);
			json.StartArray();
			for (const char* value : values) json.String(value);
			json.EndArray();
		};
		const char* inputs[] = { "world_pos", "normal", "tangent", "bitangent", "uv", "front_facing" };
		const char* outputs[] = { "base_color", "normal", "emissive", "metallic", "roughness", "ao", "opacity" };
		const char* scene[] = { "time" };
		array("domain", Domains);
		array("shading_model", ShadingModels);
		array("blend", Blends);
		array("types", ParamTypes);
		array("defaults", Defaults);
		array("normal_encoding", NormalEncodings);
		array("in", inputs);
		array("out", outputs);
		array("scene", scene);
		const char* vertex[] = { "in.position", "in.normal", "in.uv", "out.offset" };
		const char* screen[] = { "in.uv", "in.color", "out.color" };
		const char* depth[] = { "in.world_pos", "in.normal", "in.depth" };
		const char* volume[] = { "out.albedo", "out.extinction", "out.emissive" };
		array("vertex", vertex);
		array("screen", screen);
		array("depth", depth);
		array("volume", volume);
		json.Key("maxTextures"); json.Uint(MaxTextures);
		json.Key("imports"); json.StartArray();
		auto lib = shaders / "material/lib";
		if (fs::is_directory(lib))
		{
			for (const auto& entry : fs::recursive_directory_iterator(lib))
				if (entry.path().extension() == ".glsl") json.String(entry.path().lexically_relative(shaders).generic_u8string().c_str());
		}
		json.EndArray();
		json.EndObject();
	}

	int Usage()
	{
		std::cerr << "kmatc check <file|dir> [--json] [--spirv] [--variants]\n"
			"kmatc emit <file> [--pass basepass|prepass|shadow|translucent|custom|screen|vertex]\n"
			"kmatc schema [--json]\nkmatc fmt <file>\n"
			"Roots: --resource-root Product --shader-root Product/Shaders\n";
		return 1;
	}
}

int wmain(int argc, wchar_t** argv)
{
	if (argc < 2) return Usage();
	std::string command = fs::path(argv[1]).u8string(), pass;
	bool emit = command == "emit", schema = command == "schema";
	if (command == "fmt" && argc == 3)
	{
		std::string text, formatted;
		Diagnostics diagnostics;
		if (!ReadFile(argv[2], text)) return 1;
		if (!Format(fs::path(argv[2]).generic_u8string(), text, formatted, diagnostics))
		{
			for (const auto& error : diagnostics) std::cerr << error.file << ":" << error.line << " " << error.message << "\n";
			return 1;
		}
		_setmode(_fileno(stdout), _O_BINARY);
		std::cout << formatted;
		return 0;
	}
	if (command != "check" && !schema && !emit) return Usage();
	bool asJson = false, spirv = false, variants = false;
	fs::path input, resources = "Product", shaders;
	for (int i = 2; i < argc; ++i)
	{
		std::string arg = fs::path(argv[i]).u8string();
		if (arg == "--json" && !emit) asJson = true;
		else if (arg == "--spirv" && command == "check") spirv = true;
		else if (arg == "--variants" && command == "check") variants = spirv = true;
		else if (arg == "--pass" && emit && i + 1 < argc) pass = fs::path(argv[++i]).u8string();
		else if (arg == "--resource-root" && i + 1 < argc) resources = argv[++i];
		else if (arg == "--shader-root" && i + 1 < argc) shaders = argv[++i];
		else if (input.empty() && !schema && arg.find("--") != 0) input = argv[i];
		else return Usage();
	}
	if (shaders.empty()) shaders = resources / "Shaders";
	rapidjson::StringBuffer buffer;
	Json json(buffer);
	if (schema)
	{
		Schema(json, shaders);
		std::cout << buffer.GetString() << "\n";
		return 0;
	}
	if (input.empty()) return Usage();
	std::vector<fs::path> files;
	bool directory = fs::is_directory(input);
	if (directory)
	{
		if (emit) return Usage();
		for (const auto& entry : fs::recursive_directory_iterator(input))
			if (entry.is_regular_file() && entry.path().extension() == ".kmat") files.push_back(entry.path());
		std::sort(files.begin(), files.end());
		if (asJson) json.StartArray();
	}
	else files.push_back(input);
	Sources sources;
	sources.resource = [&](const std::string& name, std::string& text) { return ReadFile(resources / fs::u8path(name), text); };
	sources.shader = [&](const std::string& name, std::string& text) { return ReadFile(shaders / fs::u8path(name), text); };
	sources.textureExists = [&](const std::string& name) { return fs::is_regular_file(resources / fs::u8path(name)); };
	// One invocation uses a single shader root and variant set. Instances with the
	// same effective template can reuse a successful compile, never diagnostics.
	std::unordered_map<uint64_t, std::vector<std::string>> checked;
	bool ok = true;
	for (const auto& file : files)
	{
		Report report;
		report.path = file.generic_u8string();
		try
		{
			std::string text;
			if (!ReadFile(file, text)) report.Error("E_FILE", "Cannot read material");
			else if (Parse(report.path, text, sources, report.instance, report.diagnostics) && (emit || spirv))
			{
				if (emit && pass.empty() && report.instance.resolvedTemplate.domain == KMaterialDomain::Surface)
					pass = report.instance.resolvedTemplate.blend >= KMaterialBlendMode::Translucent ? "translucent" : "basepass";
				auto hash = report.instance.resolvedTemplate.templateContentHash;
				auto hit = checked.find(hash);
				if (hit != checked.end()) report.passes = hit->second;
				else
				{
					RunPasses(report, sources, pass, emit, variants);
					if (directory && report.diagnostics.empty()) checked.emplace(hash, report.passes);
				}
			}
		}
		catch (const std::exception& e) { report.Error("E_CHECK", e.what()); }
		ok &= report.diagnostics.empty();
		if (asJson) WriteReport(json, report);
		else if (report.diagnostics.empty() && !emit) std::cout << report.path << " OK\n";
		else for (const auto& entry : report.diagnostics)
			std::cerr << entry.file << ":" << entry.line << ":" << entry.column << " " << entry.code << " " << entry.message << "\n";
	}
	if (asJson)
	{
		if (directory) json.EndArray();
		std::cout << buffer.GetString() << "\n";
	}
	return ok ? 0 : 1;
}
