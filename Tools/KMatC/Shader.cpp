#include "Shader.h"
#include "KBase/Interface/IKSourceFile.h"
#include "KBase/Publish/Render/KShaderBindingCodeGen.h"
#include "KBase/Publish/Render/KSpirvBuiltInResource.h"
#include "SPIRV/GlslangToSpv.h"
#include "spirv-tools/libspirv.hpp"
#include "spirv_cross.hpp"
#include <iostream>
#include <sstream>
#include <algorithm>
#include <unordered_map>

namespace
{
	using namespace KMaterialLang;

	class ShaderFiles final : public IKSourceFile::IOHooker
	{
		Reader reader;
		std::unordered_map<std::string, std::string> cache;
	public:
		std::string missing;
		explicit ShaderFiles(Reader read) : reader(read) {}
		bool GetCache(const char* path, std::string& data) override
		{
			auto it = cache.find(path);
			if (it == cache.end()) return false;
			data = it->second;
			return true;
		}
		bool AddCache(const char* path, const std::string& data) override
		{
			cache[path] = data;
			return true;
		}
		void ClearCache() override { cache.clear(); }
		IKDataStreamPtr Open(const char* path) override
		{
			std::string text;
			if (!reader(path, text))
			{
				missing = path;
				return nullptr;
			}
			auto stream = GetDataStream(IT_MEMORY);
			stream->Open(text.c_str(), text.size() + 1, IM_READ);
			return stream;
		}
	};

	struct Pass
	{
		std::string name, host, macro;
		EShLanguage stage = EShLangFragment;
		bool gpu = false;
		unsigned virtualSlots = 0;
	};

	bool Reflect(const std::vector<unsigned>& words, const KMaterialDesc& desc)
	{
		spirv_cross::Compiler compiler(words);
		for (const auto& resource : compiler.get_shader_resources().uniform_buffers)
		{
			if (resource.name != "Shading_DYN_UNIFORM") continue;
			const auto& block = compiler.get_type(resource.base_type_id);
			if (block.member_types.size() != desc.params.size() + 1) return false;
			for (uint32_t i = 0; i < block.member_types.size(); ++i)
			{
				bool flags = i == desc.params.size();
				if (compiler.type_struct_member_offset(block, i) != (flags ? desc.flagsOffset : desc.params[i].offset) ||
					compiler.get_declared_struct_member_size(block, i) != (flags ? 4 : desc.params[i].size) ||
					compiler.get_member_name(block.self, i) != (flags ? "_kmatFlags" : desc.params[i].name)) return false;
			}
			return ((compiler.get_declared_struct_size(block) + 15) & ~size_t(15)) == desc.paramBlockSize;
		}
		return desc.domain == KMaterialDomain::Custom && desc.params.empty() && desc.textures.empty();
	}

	void CompileError(Report& report, const Pass& pass, const char* log, IKSourceFile& source,
		const Sources& sources)
	{
		const auto& desc = report.instance.resolvedTemplate;
		std::istringstream lines(log);
		std::string line;
		size_t before = report.diagnostics.size();
		while (std::getline(lines, line))
		{
			unsigned id, number;
			int pos = 0;
			if (sscanf(line.c_str(), "ERROR: %u:%u: %n", &id, &number, &pos) != 2 || !pos) continue;
			std::string file = desc.sourcePath, text;
			size_t original = number;
			if (id == 0 && source.ResolveLine(number, file, original)) sources.shader(file, text);
			else if (id == 1)
			{
				if (file == report.path) ReadFile(fs::u8path(file), text);
				else sources.resource(file, text);
			}
			auto message = line.substr(pos);
			std::string hint;
			for (const auto& p : desc.params) hint += (hint.empty() ? "Available params: " : ", ") + p.name;
			// glslang reports a line and usually a quoted token, without a column.
			uint32_t column = 1;
			if (message.size() > 2 && message[0] == '\'')
			{
				std::string token = message.substr(1, message.find('\'', 1) - 1);
				std::istringstream input(text);
				std::string row;
				for (size_t i = 0; i < original && std::getline(input, row); ++i) {}
				size_t at = row.find(token);
				if (at != std::string::npos) column = uint32_t(at + 1);
			}
			report.diagnostics.push_back({ KMaterialDiagnostic::Severity::Error, "E_GLSL_COMPILE", file,
				uint32_t(original), column, message, hint, pass.name });
		}
		if (report.diagnostics.size() == before) report.Error("E_GLSL_COMPILE", log, pass.name);
	}

	bool Compile(Report& report, const Pass& pass, const Sources& sources, IKSourceFile& source,
		const std::string& text, glslang::TShader& shader, glslang::TProgram& program, bool link, const KSpirvBuiltInResource& limits)
	{
		const char* data = text.c_str();
		shader.setStrings(&data, 1);
		shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
		shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
		const auto messages = EShMessages(EShMsgVulkanRules | EShMsgSpvRules | EShMsgDebugInfo);
		if (!shader.parse(&limits, 460, false, messages))
		{
			CompileError(report, pass, shader.getInfoLog(), source, sources);
			return false;
		}
		program.addShader(&shader);
		if (!link) return true;
		if (!program.link(messages))
		{
			report.Error("E_GLSL_LINK", program.getInfoLog(), pass.name);
			return false;
		}
		const auto& desc = report.instance.resolvedTemplate;
		for (auto stage : { EShLangVertex, EShLangFragment })
		{
			auto* intermediate = program.getIntermediate(stage);
			if (!intermediate) continue;
			std::vector<unsigned> words;
			glslang::SpvOptions options;
			options.disableOptimizer = true;
			glslang::GlslangToSpv(*intermediate, words, &options);
			spvtools::SpirvTools validator(SPV_ENV_VULKAN_1_0);
			std::string errors;
			validator.SetMessageConsumer([&](spv_message_level_t, const char*, const spv_position_t&, const char* message)
			{
				errors += message;
			});
			if (!validator.Validate(words))
			{
				report.Error("E_SPIRV", errors, pass.name);
				return false;
			}
			if (!pass.gpu && !Reflect(words, desc))
			{
				report.Error("E_LAYOUT", "Shading_DYN_UNIFORM differs from the CPU layout", pass.name);
				return false;
			}
		}
		return true;
	}
}

void RunPasses(Report& report, const Sources& sources, const std::string& selected, bool emit, bool variants)
{
	static KSpirvBuiltInResource limits;
	const auto& desc = report.instance.resolvedTemplate;
	const auto artifact = EmitGLSL(desc);
	auto files = std::make_shared<ShaderFiles>(sources.shader);
	std::vector<Pass> passes;
	bool custom = desc.domain == KMaterialDomain::Custom;
	bool transparent = desc.blend >= KMaterialBlendMode::Translucent;
	if (custom && (selected.empty() || selected == "custom"))
	{
		passes.push_back({ "custom.vert", "material_generate_code.h", "KMAT_VERTEX", EShLangVertex });
		passes.push_back({ "custom.frag", "material_generate_code.h", "KMAT_FRAGMENT" });
	}
	else if (desc.domain > KMaterialDomain::Custom)
	{
		if (selected.empty() || selected == "screen")
			passes.push_back({ std::string(Domains[size_t(desc.domain)]) + ".frag", "material_generate_code.h", "KMAT_SCREEN" });
	}
	else if (!custom)
	{
		if (!artifact.vertexCode.empty() && (selected.empty() || selected == "vertex"))
		{
			passes.push_back({ "basepass.vert", "shading/basepass.vert", "BASE_PASS", EShLangVertex });
			if (!emit && desc.castShadow)
			{
				passes.push_back({ "shadow.vert", "shadow/shadow.vert", "SHADOW_PASS", EShLangVertex });
				passes.push_back({ "local_shadow.vert", "shadow/local_shadow.vert", "SHADOW_PASS", EShLangVertex });
				passes.push_back({ "static_shadow.vert", "shadow/cascaded/static_shadow.vert", "SHADOW_PASS", EShLangVertex });
				passes.push_back({ "dynamic_shadow.vert", "shadow/cascaded/dynamic_shadow.vert", "CASCADED_SHADOW_PASS", EShLangVertex });
			}
			if (variants)
			{
				passes.push_back({ "gpu_scene.vert", "shading/basepass.vert", "BASE_PASS", EShLangVertex, true });
				if (desc.castShadow)
				{
					passes.push_back({ "gpu_static_shadow.vert", "shadow/cascaded/static_shadow.vert", "SHADOW_PASS", EShLangVertex, true });
					passes.push_back({ "gpu_dynamic_shadow.vert", "shadow/cascaded/dynamic_shadow.vert", "CASCADED_SHADOW_PASS", EShLangVertex, true });
				}
				passes.push_back({ "feedback.vert", "virtualtexture/vt_basepass.vert", "VIRTUAL_TEXTURE_FEEDBACK_PASS", EShLangVertex });
			}
		}
		auto add = [&](std::string name, std::string host, std::string macro, bool active)
		{
			if (selected.empty() ? active : selected == name)
				passes.push_back({ name + ".frag", host, macro });
		};
		add("basepass", "shading/basepass.frag", "BASE_PASS", !transparent);
		add("prepass", "shading/basepass.frag", "PRE_PASS", !transparent);
		add("shadow", "shadow/cascaded/shadow.frag", "SHADOW_PASS", !transparent && desc.castShadow);
		add("translucent", "shading/translucent.frag", "TRANSRPANT_PASS", transparent);
		if (variants && transparent)
		{
			passes.push_back({ "peel.frag", "shading/translucent.frag", "DEPTH_PEELING_TRANSRPANT_PASS" });
			passes.push_back({ "abuffer.frag", "shading/translucent.frag", "DEPTH_PEELING_OUTPUT_TO_ABUFFER" });
		}
		else if (variants)
		{
			if (desc.castShadow)
				passes.push_back({ "dynamic_shadow.frag", "shadow/cascaded/shadow.frag", "CASCADED_SHADOW_PASS" });
			passes.push_back({ "vg_basepass.frag", "virtualgeometry/vg_basepass.frag", "BASE_PASS" });
			passes.push_back({ "gpu_scene.frag", "shading/basepass.frag", "BASE_PASS", EShLangFragment, true });
			if (!desc.textures.empty())
			{
				// Compile both a mixed binding set and every declared slot as virtual.
				auto addVirtual = [&](const std::string& suffix, unsigned slots)
				{
					passes.push_back({ "gpu_virtual" + suffix, "shading/basepass.frag", "BASE_PASS", EShLangFragment, true, slots });
					passes.push_back({ "virtual" + suffix, "shading/basepass.frag", "BASE_PASS", EShLangFragment, false, slots });
					passes.push_back({ "feedback" + suffix, "virtualtexture/vt_basepass.frag", "VIRTUAL_TEXTURE_FEEDBACK_PASS", EShLangFragment, false, slots });
				};
				addVirtual(".frag", 1);
				if (desc.textures.size() > 1) addVirtual("_all.frag", unsigned(desc.textures.size()));
			}
		}
	}
	if (passes.empty()) report.Error("E_PASS", "Pass does not match material domain");
	std::unique_ptr<glslang::TShader> vertex;
	std::unique_ptr<glslang::TShader> fragment;
	std::unique_ptr<glslang::TProgram> program;
	for (const auto& pass : passes)
	{
		report.passes.push_back(pass.name);
		auto source = GetSourceFile();
		source->SetIOHooker(files);
		source->SetHeaderText("#version 460 core\n");
		source->AddMacro({ pass.macro, "1" });
		unsigned textureBase = 0;
		source->AddIncludeSource({ "binding_generate_code.h", BuildBindingGenerateCode(&textureBase) });
		const bool vg = pass.name == "vg_basepass.frag";
		if (vg)
		{
#define VIRTUAL_GEOMETRY_BINDING(NAME) source->AddMacro({ "BINDING_" #NAME, std::to_string(textureBase++) });
#include "KBase/Publish/Render/KVirtualGeometryBinding.inl"
#undef VIRTUAL_GEOMETRY_BINDING
		}
		source->AddMacro({ "TANGENT_BINORMAL_INPUT", vg || pass.gpu || pass.host == "shadow/cascaded/shadow.frag" ? "0" : "1" });
		if (pass.gpu) source->AddMacro({ "GPU_SCENE", "1" });
		if (pass.virtualSlots)
		{
			source->AddMacro({ "VIRTUAL_TEXTURE_INPUT", "1" });
			for (unsigned slot = 0; slot < pass.virtualSlots; ++slot)
				source->AddMacro({ "HAS_VIRTUAL_MATERIAL_TEXTURE" + std::to_string(slot), "1" });
		}
		source->AddIncludeSource({ "material_generate_code.h", artifact.code });
		if (!artifact.vertexCode.empty()) source->AddIncludeSource({ "material_vertex_code.h", artifact.vertexCode });
		for (auto entry : artifact.includeSources)
		{
			std::transform(entry.first.begin(), entry.first.end(), entry.first.begin(), [](unsigned char c) { return char(std::tolower(c)); });
			source->AddIncludeSource({ entry.first, entry.second });
		}
		if (!source->Open(pass.host.c_str()))
		{
			report.Error("E_INCLUDE", "Failed to expand " + pass.host + " (last missing file: " + files->missing + ")", pass.name);
			return;
		}
		if (emit)
		{
			if (custom) std::cout << "// " << pass.name << "\n";
			std::cout << FinalizeGLSL(*source, desc.sourcePath, true);
			continue;
		}
		if (!custom || pass.stage == EShLangVertex) program = std::make_unique<glslang::TProgram>();
		auto& shader = pass.stage == EShLangVertex ? vertex : fragment;
		shader = std::make_unique<glslang::TShader>(pass.stage);
		if (!Compile(report, pass, sources, *source, FinalizeGLSL(*source, desc.sourcePath), *shader, *program, !custom || pass.stage == EShLangFragment, limits)) return;
	}
}
