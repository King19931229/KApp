#include "Shader.h"
#include "rapidjson/document.h"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"
#include <algorithm>
#include <cstring>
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

std::string TemplateHash(const KMaterialDesc& desc)
{
	std::ostringstream hash;
	hash << "0x" << std::hex << std::setw(16) << std::setfill('0') << desc.templateContentHash;
	return hash.str();
}

namespace
{
	using Json = rapidjson::Writer<rapidjson::StringBuffer>;

	bool ReadManifest(const fs::path& path, std::vector<DrawRequest>& requests)
	{
		std::string text;
		rapidjson::Document root;
		if (!ReadFile(path, text) || text.find('\0') != std::string::npos ||
			root.Parse(text.c_str()).HasParseError() || !root.IsArray() || root.Empty()) return false;
		for (const auto& entry : root.GetArray())
		{
			if (!entry.IsObject() || entry.MemberCount() != 5 ||
				!entry.HasMember("version") || !entry["version"].IsUint() ||
				entry["version"].GetUint() != 1 || !entry.HasMember("templateHash") || !entry["templateHash"].IsString() ||
				!entry.HasMember("pass") || !entry["pass"].IsString() ||
				!entry.HasMember("vsKey") || !entry["vsKey"].IsUint() ||
				!entry.HasMember("fsKey") || !entry["fsKey"].IsUint() ||
				entry["templateHash"].GetStringLength() != std::strlen(entry["templateHash"].GetString()) ||
				entry["pass"].GetStringLength() != std::strlen(entry["pass"].GetString())) return false;
			requests.push_back({ entry["templateHash"].GetString(), entry["pass"].GetString(),
				entry["vsKey"].GetUint(), entry["fsKey"].GetUint() });
		}
		return true;
	}

	void WriteCoverage(Json& json, const Coverage& c, bool success)
	{
		json.Key("coverage"); json.StartObject();
		json.Key("mode"); json.String(c.mode.c_str());
		json.Key("target"); json.String("vulkan1.0");
		json.Key("complete"); json.Bool(success && c.checkedPairs != 0);
		json.Key("applicable"); json.Bool(c.candidates != 0);
		json.Key("candidates"); json.Uint64(c.candidates);
		json.Key("filtered"); json.Uint64(c.filtered);
		json.Key("unsupportedDrawMode"); json.Uint64(c.filtered);
		json.Key("compiledStages"); json.Uint64(c.compiled);
		json.Key("stageCacheHits"); json.Uint64(c.reused);
		json.Key("checkedPairs"); json.Uint64(c.checkedPairs);
		json.Key("reusedTemplate"); json.Bool(c.reusedTemplate);
		if (!success && !c.failure.pass.empty())
		{
			json.Key("stage"); json.String(c.stage.c_str());
			json.Key("host"); json.String(c.host.c_str());
			json.Key("replay"); json.StartArray(); json.StartObject();
			json.Key("version"); json.Uint(1);
			json.Key("templateHash"); json.String(c.failure.templateHash.c_str());
			json.Key("pass"); json.String(c.failure.pass.c_str());
			json.Key("vsKey"); json.Uint(c.failure.vsKey);
			json.Key("fsKey"); json.Uint(c.failure.fsKey);
			json.EndObject(); json.EndArray();
			KMaterialVSPermutation vs;
			KMaterialFSPermutation fs;
			if (KMaterialVSPermutation::TryFromKey(c.failure.vsKey, vs) && KMaterialFSPermutation::TryFromKey(c.failure.fsKey, fs))
			{
				json.Key("fields"); json.StartObject();
				json.Key("tangent"); json.Bool(vs.tangent);
				json.Key("skinning"); json.Bool(vs.skinning);
				json.Key("uv2"); json.Bool(vs.uv2);
				json.Key("vertexColorMask"); json.Uint(vs.vertexColorMask);
				json.Key("drawMode"); json.Uint(unsigned(vs.drawMode));
				json.Key("gpuScene"); json.Bool(fs.gpuScene);
				json.Key("virtualTextureMask"); json.Uint(fs.virtualTextureMask);
				json.EndObject();
			}
			json.Key("macros"); json.StartObject();
			for (const auto& macro : c.macros)
			{
				json.Key(macro.first.c_str()); json.String(macro.second.c_str());
			}
			json.EndObject();
		}
		json.EndObject();
	}

	void WriteText(const Report& report)
	{
		const auto& stats = report.coverage;
		if (report.diagnostics.empty())
		{
			std::cout << report.path;
			if (stats.mode.empty()) std::cout << " OK";
			else if (!stats.checkedPairs) std::cout << " SKIP (no applicable draws)";
			else std::cout << " OK pairs=" << stats.checkedPairs << " compiled=" << stats.compiled <<
				" hits=" << stats.reused << (stats.reusedTemplate ? " (template reused)" : "");
			std::cout << "\n";
			return;
		}
		for (const auto& entry : report.diagnostics)
			std::cerr << entry.file << ":" << entry.line << ":" << entry.column << " " << entry.code << " " << entry.message << "\n";
		if (!stats.failure.pass.empty())
			std::cerr << stats.failure.templateHash << " " << stats.failure.pass << " " << stats.stage << " " << stats.host <<
				" vsKey=" << stats.failure.vsKey << " fsKey=" << stats.failure.fsKey << "\n";
	}

	void WriteReport(Json& json, const Report& report)
	{
		const auto& desc = report.instance.resolvedTemplate;
		json.StartObject();
		json.Key("ok"); json.Bool(report.diagnostics.empty());
		json.Key("file"); json.String(report.path.c_str());
		json.Key("templateHash"); json.String(TemplateHash(desc).c_str());
		if (!report.coverage.mode.empty()) WriteCoverage(json, report.coverage, report.diagnostics.empty());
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

	void PermutationSchema(Json& json)
	{
		json.StartObject();
		json.Key("version"); json.Uint(1);
		json.Key("domain"); json.String("material");
		json.Key("passes"); json.StartArray();
		for (unsigned i = 0; i < unsigned(KMaterialPass::Count); ++i)
		{
			const auto& pass = GetMaterialPassDesc(KMaterialPass(i));
			json.StartObject();
			json.Key("pass"); json.String(pass.name);
			json.Key("vs"); json.String(pass.vsFile);
			json.Key("fs"); json.String(pass.fsFile);
			json.EndObject();
		}
		json.EndArray();
		// Encode single-field probes through the shared packer, never a second bit layout.
		json.Key("vsMasks"); json.StartObject();
		KMaterialVSPermutation vs;
		vs.tangent = true; json.Key("tangent"); json.Uint(vs.GetKey());
		vs = {}; vs.skinning = true; json.Key("skinning"); json.Uint(vs.GetKey());
		vs = {}; vs.uv2 = true; json.Key("uv2"); json.Uint(vs.GetKey());
		vs = {}; vs.vertexColorMask = 63; json.Key("vertexColorMask"); json.Uint(vs.GetKey());
		vs = {}; vs.drawMode = KDrawMode::Instanced; json.Key("instanced"); json.Uint(vs.GetKey());
		vs.drawMode = KDrawMode::GPUScene; json.Key("gpuScene"); json.Uint(vs.GetKey());
		json.EndObject();
		json.Key("fsMasks"); json.StartObject();
		KMaterialFSPermutation fs;
		fs.tangent = true; json.Key("tangent"); json.Uint(fs.GetKey());
		fs = {}; fs.skinning = true; json.Key("skinning"); json.Uint(fs.GetKey());
		fs = {}; fs.gpuScene = true; json.Key("gpuScene"); json.Uint(fs.GetKey());
		fs = {}; fs.virtualTextureMask = 255; json.Key("virtualTextureMask"); json.Uint(fs.GetKey());
		json.EndObject(); json.EndObject();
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

	int Usage(bool jsonOutput = false)
	{
		if (jsonOutput)
			std::cout << "{\"ok\":false,\"diagnostics\":[{\"code\":\"E_ARGUMENT\","
				"\"message\":\"Invalid option combination. Choose one variant mode. Only observed accepts and requires --manifest.\"}]}\n";
		std::cerr << "kmatc check <file|dir> [--json] [--spirv] [--variants]\n"
			"kmatc check <file|dir> --variants=reachable|all|observed [--pass name] [--manifest path] [--json]\n"
			"kmatc permutations --schema [--json]\n"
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
	const bool permutations = command == "permutations";
	bool asJson = std::find(argv + 2, argv + argc, std::wstring(L"--json")) != argv + argc;
	if (command != "check" && !schema && !emit && !permutations) return Usage(asJson);
	bool spirv = false, variants = false, showSchema = false;
	std::string mode;
	fs::path input, resources = "Product", shaders, manifestPath;
	for (int i = 2; i < argc; ++i)
	{
		std::string arg = fs::path(argv[i]).u8string();
		if (arg == "--json" && !emit) continue;
		else if (arg == "--spirv" && command == "check") spirv = true;
		else if (arg == "--variants" && command == "check" && !variants) variants = spirv = true;
		else if (arg == "--schema" && permutations) showSchema = true;
		else if (arg.find("--variants=") == 0 && command == "check" && mode.empty())
		{
			mode = arg.substr(11);
			if (mode != "reachable" && mode != "all" && mode != "observed") return Usage(asJson);
			spirv = true;
		}
		else if (arg == "--manifest" && command == "check" && manifestPath.empty() && i + 1 < argc) manifestPath = argv[++i];
		else if (arg == "--pass" && (emit || command == "check") && pass.empty() && i + 1 < argc) pass = fs::path(argv[++i]).u8string();
		else if (arg == "--resource-root" && i + 1 < argc) resources = argv[++i];
		else if (arg == "--shader-root" && i + 1 < argc) shaders = argv[++i];
		else if (input.empty() && !schema && arg.find("--") != 0) input = argv[i];
		else return Usage(asJson);
	}
	if (shaders.empty()) shaders = resources / "Shaders";
	rapidjson::StringBuffer buffer;
	Json json(buffer);
	if (permutations)
	{
		if (!showSchema || !input.empty()) return Usage(asJson);
		PermutationSchema(json);
		std::cout << buffer.GetString() << "\n";
		return 0;
	}
	if (schema)
	{
		Schema(json, shaders);
		std::cout << buffer.GetString() << "\n";
		return 0;
	}
	if (input.empty() || (variants && !mode.empty()) || (!emit && !pass.empty() && (mode.empty() || mode == "observed")) ||
		((mode == "observed") != !manifestPath.empty())) return Usage(asJson);
	std::vector<DrawRequest> manifest;
	if (!manifestPath.empty() && !ReadManifest(manifestPath, manifest))
	{
		Report error;
		error.path = manifestPath.generic_u8string();
		error.Error("E_MANIFEST", "Expected a non-empty array of version 1 draw requests");
		if (asJson)
		{
			if (fs::is_directory(input)) json.StartArray();
			WriteReport(json, error);
			if (fs::is_directory(input)) json.EndArray();
			std::cout << buffer.GetString() << "\n";
		}
		else std::cerr << "E_MANIFEST " << error.diagnostics.front().message << "\n";
		return 1;
	}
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
	struct Checked { std::vector<std::string> passes; Coverage coverage; };
	std::unordered_map<uint64_t, Checked> checked;
	bool ok = true;
	bool checkedAny = false;
	auto unmatched = [&] { return std::find_if(manifest.begin(), manifest.end(), [](const DrawRequest& r) { return !r.matched; }); };
	for (const auto& file : files)
	{
		Report report;
		report.coverage.mode = mode;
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
				// Reachable requests depend on instance-level texture overrides.
				auto hit = mode == "reachable" ? checked.end() : checked.find(hash);
				if (hit != checked.end())
				{
					report.passes = hit->second.passes;
					report.coverage = hit->second.coverage;
					report.coverage.reusedTemplate = true;
					report.coverage.compiled = report.coverage.reused = 0;
				}
				else
				{
					if (mode.empty()) RunPasses(report, sources, pass, emit, variants);
					else CheckDraws(report, sources, pass, manifest);
					if (directory && report.diagnostics.empty()) checked.emplace(hash, Checked{ report.passes, report.coverage });
				}
			}
		}
		catch (const std::exception& e) { report.Error("E_CHECK", e.what()); }
		checkedAny |= report.coverage.checkedPairs != 0;
		if (!directory && !mode.empty() && report.diagnostics.empty())
		{
			auto missing = unmatched();
			if (missing != manifest.end())
			{
				report.coverage.failure = *missing;
				report.Error("E_COVERAGE", "No matching template and Pass for " + missing->templateHash, missing->pass);
			}
			else if (!checkedAny) report.Error("E_PASS", "Pass does not match material domain", pass);
		}
		ok &= report.diagnostics.empty();
		if (asJson) WriteReport(json, report);
		else if (!emit || !report.diagnostics.empty()) WriteText(report);
	}
	// Mesh import specializes the two built-in templates by alpha mode and culling.
	// Only replay specializations of files included in this scan, using the importer
	// itself so that pipeline hashes and defaults stay identical to the runtime.
	if (directory && mode == "observed" && unmatched() != manifest.end())
	{
		for (bool metallic : { true, false })
		{
			const auto path = resources / "Materials/Templates" / (metallic ? "PBRMetalRough.kmat" : "PBRSpecGloss.kmat");
			if (!fs::is_regular_file(path) || std::none_of(files.begin(), files.end(), [&](const fs::path& f) { return fs::equivalent(f, path); })) continue;
			KMaterialInstanceDesc prototype;
			for (auto alpha : { MAM_OPAQUE, MAM_MASK, MAM_BLEND })
			for (bool twoSided : { false, true })
			{
				KMeshRawData::Material mesh;
				mesh.metalWorkFlow = metallic;
				mesh.alphaMode = alpha;
				mesh.doubleSided = twoSided;
				Report report;
				report.path = path.generic_u8string();
				report.coverage.mode = mode;
				if (!ConvertFromMeshRawMaterial(mesh, sources, report.instance, report.diagnostics, &prototype)) continue;
				const auto hash = TemplateHash(report.instance.resolvedTemplate);
				if (std::none_of(manifest.begin(), manifest.end(), [&](const DrawRequest& r)
					{ return !r.matched && r.templateHash == hash; })) continue;
				CheckDraws(report, sources, pass, manifest);
				checkedAny |= report.coverage.checkedPairs != 0;
				ok &= report.diagnostics.empty();
				if (asJson) WriteReport(json, report);
				else WriteText(report);
			}
		}
	}
	auto missing = unmatched();
	if (ok && directory && !mode.empty() && (!checkedAny || missing != manifest.end()))
	{
		Report error;
		error.path = input.generic_u8string();
		error.coverage.mode = mode;
		if (missing != manifest.end()) error.coverage.failure = *missing;
		error.Error("E_COVERAGE", missing == manifest.end() ? "No matching draws" :
			"No matching template and Pass for " + missing->templateHash + "/" + missing->pass);
		if (asJson) WriteReport(json, error);
		else std::cerr << "E_COVERAGE " << error.diagnostics.front().message << "\n";
		ok = false;
	}
	if (asJson)
	{
		if (directory) json.EndArray();
		std::cout << buffer.GetString() << "\n";
	}
	return ok ? 0 : 1;
}
