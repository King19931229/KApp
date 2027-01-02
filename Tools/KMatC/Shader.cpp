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
#include <map>

namespace
{
	using namespace KMaterialLang;
	using P = KMaterialPass;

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
		std::string name, host;
		P kind;
		EShLanguage stage = EShLangFragment;
		bool gpu = false;
		uint8_t virtualMask = 0;
	};

	enum class Binding : unsigned
	{
#define CONSTANT_BUFFER_BINDING(NAME) NAME,
#define STORAGE_BUFFER_BINDING(NAME) NAME,
#define TEXTURE_BINDING(SLOT) TEXTURE##SLOT,
#include "KBase/Publish/Render/KShaderBinding.inl"
#undef TEXTURE_BINDING
#undef STORAGE_BUFFER_BINDING
#undef CONSTANT_BUFFER_BINDING
	};

	bool Reflect(spirv_cross::Compiler& compiler, const KMaterialDesc& desc, bool gpu)
	{
		if (gpu)
		{
			for (const auto& resource : compiler.get_shader_resources().storage_buffers)
			{
				if (compiler.get_decoration(resource.id, spv::DecorationBinding) != unsigned(Binding::MATERIAL_PARAMETER)) continue;
				const auto& block = compiler.get_type(resource.base_type_id);
				if (block.member_types.size() != 1) return false;
				const auto& field = compiler.get_type(block.member_types.front());
				return compiler.get_decoration(resource.id, spv::DecorationDescriptorSet) == 0 &&
					field.basetype == spirv_cross::SPIRType::UInt && field.width == 32 && field.vecsize == 1 &&
					field.array.size() == 1 && compiler.type_struct_member_array_stride(block, 0) == 4 &&
					compiler.type_struct_member_offset(block, 0) == 0;
			}
			return false;
		}
		for (const auto& resource : compiler.get_shader_resources().uniform_buffers)
		{
			if (resource.name != "Shading_DYN_UNIFORM") continue;
			if (compiler.get_decoration(resource.id, spv::DecorationBinding) != unsigned(Binding::SHADING) ||
				compiler.get_decoration(resource.id, spv::DecorationDescriptorSet) != 0) return false;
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

	// Store only the small reflected interface. Never keep a glslang program
	// per key or recompile the same FS for each vertex format.
	using Interface = std::map<std::pair<unsigned, unsigned>, std::string>;

	void AppendType(std::ostringstream& text, spirv_cross::Compiler& compiler, const spirv_cross::SPIRType& type)
	{
		text << unsigned(type.basetype) << ':' << type.width << 'x' << type.vecsize << 'x' << type.columns;
		for (unsigned dim : type.array) text << '[' << dim << ']';
		for (auto field : type.member_types)
		{
			text << '{';
			AppendType(text, compiler, compiler.get_type(field));
			text << '}';
		}
	}

	bool ReadInterface(spirv_cross::Compiler& compiler, bool vertex, Interface& result)
	{
		auto resources = compiler.get_shader_resources();
		for (const auto& io : vertex ? resources.stage_outputs : resources.stage_inputs)
		{
			if (!compiler.has_decoration(io.id, spv::DecorationLocation)) return false;
			auto key = std::make_pair(compiler.get_decoration(io.id, spv::DecorationLocation),
				compiler.get_decoration(io.id, spv::DecorationComponent));
			std::ostringstream shape;
			AppendType(shape, compiler, compiler.get_type(io.type_id));
			for (auto qualifier : { spv::DecorationFlat, spv::DecorationNoPerspective, spv::DecorationCentroid, spv::DecorationSample })
				if (compiler.has_decoration(io.id, qualifier)) shape << '/' << unsigned(qualifier);
			if (!result.emplace(key, shape.str()).second) return false;
		}
		return true;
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
		const std::string& text, glslang::TShader& shader, glslang::TProgram& program, bool link,
		Interface* reflected = nullptr, bool hasVertexHook = true)
	{
		static KSpirvBuiltInResource limits;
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
			spirv_cross::Compiler compiler(words);
			bool vertex = stage == EShLangVertex;
			if (reflected && !ReadInterface(compiler, vertex, *reflected))
			{
				report.Error("E_INTERFACE", "Missing or duplicate varying location/component", pass.name);
				return false;
			}
			if ((!vertex || hasVertexHook || pass.kind == P::Custom) && !Reflect(compiler, desc, pass.gpu))
			{
				report.Error("E_LAYOUT", pass.gpu ? "Invalid GPUScene material word buffer" :
					"Shading_DYN_UNIFORM differs from the CPU layout", pass.name);
				return false;
			}
		}
		return true;
	}

	std::shared_ptr<IKSourceFile> Expand(Report& report, const Pass& pass, const KMaterialCompileArtifact& artifact,
		const std::shared_ptr<ShaderFiles>& files, const KMaterialVSPermutation& vs, const KMaterialFSPermutation& fs)
	{
		auto source = GetSourceFile();
		source->SetIOHooker(files);
		source->SetHeaderText("#version 460 core\n");
		unsigned textureBase = 0;
		source->AddIncludeSource({ "binding_generate_code.h", BuildBindingGenerateCode(&textureBase) });
		bool vertex = pass.stage == EShLangVertex;
		KShaderDefines defines;
		GetMaterialPassDesc(pass.kind).BuildDefines(defines, vertex);
		if (vertex) vs.BuildDefines(defines);
		else fs.BuildDefines(defines);
		if (pass.name == "vg_basepass.frag")
		{
#define VIRTUAL_GEOMETRY_BINDING(NAME) defines.SetBinding("BINDING_" #NAME, textureBase++);
#include "KBase/Publish/Render/KVirtualGeometryBinding.inl"
#undef VIRTUAL_GEOMETRY_BINDING
		}
		std::vector<std::tuple<std::string, std::string>> macros;
		std::string error;
		if (!defines.AppendTo(macros, &error))
		{
			report.Error("E_DEFINE", error, pass.name);
			return nullptr;
		}
		report.coverage.macros.clear();
		for (const auto& macro : macros)
		{
			report.coverage.macros.emplace_back(std::get<0>(macro), std::get<1>(macro));
			source->AddMacro({ std::get<0>(macro), std::get<1>(macro) });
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
			return nullptr;
		}
		return source;
	}
}

void RunPasses(Report& report, const Sources& sources, const std::string& selected, bool emit, bool variants)
{
	const auto& desc = report.instance.resolvedTemplate;
	const auto artifact = EmitGLSL(desc);
	auto files = std::make_shared<ShaderFiles>(sources.shader);
	std::vector<Pass> passes;
	const bool custom = desc.domain == KMaterialDomain::Custom;
	const bool transparent = desc.blend >= KMaterialBlendMode::Translucent;
	// Keep the established sample names and order used by --variants. Only
	// additional, non-router validation hosts use an explicit path here.
	auto vertexPass = [&](P kind, const char* name, bool gpu = false, const char* extraHost = nullptr)
	{
		const char* host = extraHost ? extraHost : GetMaterialPassDesc(kind).vsFile;
		passes.push_back({ name, host, kind, EShLangVertex, gpu });
	};
	auto fragmentPass = [&](P kind, const std::string& name, bool gpu = false, uint8_t mask = 0)
	{
		passes.push_back({ name, GetMaterialPassDesc(kind).fsFile, kind, EShLangFragment, gpu, mask });
	};
	if (custom && (selected.empty() || selected == "custom"))
	{
		vertexPass(P::Custom, "custom.vert");
		fragmentPass(P::Custom, "custom.frag");
	}
	else if (desc.domain > KMaterialDomain::Custom)
	{
		if (selected.empty() || selected == "screen")
			fragmentPass(P::Screen, std::string(Domains[size_t(desc.domain)]) + ".frag");
	}
	else if (!custom)
	{
		if (!artifact.vertexCode.empty() && (selected.empty() || selected == "vertex"))
		{
			vertexPass(P::Base, "basepass.vert");
			if (!emit && desc.castShadow)
			{
				vertexPass(P::StaticShadow, "shadow.vert", false, "shadow/shadow.vert");
				vertexPass(P::StaticShadow, "local_shadow.vert", false, "shadow/local_shadow.vert");
				vertexPass(P::StaticShadow, "static_shadow.vert");
				vertexPass(P::DynamicShadow, "dynamic_shadow.vert");
			}
			if (variants)
			{
				vertexPass(P::Base, "gpu_scene.vert", true);
				if (desc.castShadow)
				{
					vertexPass(P::StaticShadow, "gpu_static_shadow.vert", true);
					vertexPass(P::DynamicShadow, "gpu_dynamic_shadow.vert", true);
				}
				vertexPass(P::Feedback, "feedback.vert");
			}
		}
		auto add = [&](P kind, bool active)
		{
			std::string name = GetMaterialPassDesc(kind).name;
			if (selected.empty() ? active : selected == name) fragmentPass(kind, name + ".frag");
		};
		add(P::Base, !transparent);
		add(P::Pre, !transparent);
		add(P::StaticShadow, !transparent && desc.castShadow);
		add(P::Translucent, transparent);
		if (variants && transparent)
		{
			fragmentPass(P::Peel, "peel.frag");
			fragmentPass(P::ABuffer, "abuffer.frag");
		}
		else if (variants)
		{
			if (desc.castShadow) fragmentPass(P::DynamicShadow, "dynamic_shadow.frag");
			passes.push_back({ "vg_basepass.frag", "virtualgeometry/vg_basepass.frag", P::Base });
			fragmentPass(P::Base, "gpu_scene.frag", true);
			if (!desc.textures.empty())
			{
				auto addVirtual = [&](const std::string& suffix, uint8_t mask)
				{
					fragmentPass(P::Base, "gpu_virtual" + suffix, true, mask);
					fragmentPass(P::Base, "virtual" + suffix, false, mask);
					fragmentPass(P::Feedback, "feedback" + suffix, false, mask);
				};
				addVirtual(".frag", uint8_t(1u << desc.textures.front().slotIndex));
				if (desc.textures.size() > 1) addVirtual("_all.frag", GetMaterialTextureMask(desc));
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
		KMaterialVSPermutation vs;
		vs.drawMode = pass.gpu ? KDrawMode::GPUScene : KDrawMode::Direct;
		vs.tangent = !pass.gpu && pass.name != "vg_basepass.frag" && pass.host != GetMaterialPassDesc(P::StaticShadow).fsFile;
		auto fs = MakeMaterialFS(vs, pass.virtualMask);
		auto source = Expand(report, pass, artifact, files, vs, fs);
		if (!source) return;
		if (emit)
		{
			if (custom) std::cout << "// " << pass.name << "\n";
			std::cout << FinalizeGLSL(*source, desc.sourcePath, true);
			continue;
		}
		if (!custom || pass.stage == EShLangVertex) program = std::make_unique<glslang::TProgram>();
		auto& shader = pass.stage == EShLangVertex ? vertex : fragment;
		shader = std::make_unique<glslang::TShader>(pass.stage);
		if (!Compile(report, pass, sources, *source, FinalizeGLSL(*source, desc.sourcePath), *shader, *program, !custom || pass.stage == EShLangFragment)) return;
	}
}

namespace
{
	class PassCheck
	{
		Report& report;
		const Sources& sources;
		const KMaterialCompileArtifact& artifact;
		const std::shared_ptr<ShaderFiles>& files;
		const KMaterialPassDesc& pass;
		std::unordered_map<uint32_t, Interface> vertexOutputs, fragmentInputs;

		const Interface* Stage(bool vertex, const KMaterialVSPermutation& vs, const KMaterialFSPermutation& fs)
		{
			auto& cache = vertex ? vertexOutputs : fragmentInputs;
			uint32_t key = vertex ? vs.GetKey() : fs.GetKey();
			auto& stats = report.coverage;
			auto it = cache.find(key);
			if (it != cache.end())
			{
				++stats.reused;
				return &it->second;
			}
			Pass stage{ std::string(pass.name) + (vertex ? ".vert" : ".frag"), vertex ? pass.vsFile : pass.fsFile,
				pass.pass, vertex ? EShLangVertex : EShLangFragment, fs.gpuScene };
			stats.stage = vertex ? "vs" : "fs";
			stats.host = stage.host;
			auto source = Expand(report, stage, artifact, files, vs, fs);
			if (!source) return nullptr;
			glslang::TShader shader(stage.stage);
			glslang::TProgram program;
			const auto& desc = report.instance.resolvedTemplate;
			Interface io;
			if (!Compile(report, stage, sources, *source, FinalizeGLSL(*source, desc.sourcePath), shader, program,
				true, &io, !artifact.vertexCode.empty())) return nullptr;
			if (cache.empty()) report.passes.push_back(stage.name);
			++stats.compiled;
			return &cache.emplace(key, std::move(io)).first->second;
		}

	public:
		PassCheck(Report& r, const Sources& s, const KMaterialCompileArtifact& a,
			const std::shared_ptr<ShaderFiles>& f, const KMaterialPassDesc& p)
			: report(r), sources(s), artifact(a), files(f), pass(p) {}

		bool Check(const KMaterialVSPermutation& vs, const KMaterialFSPermutation& fs)
		{
			auto& stats = report.coverage;
			stats.failure = { "", pass.name, vs.GetKey(), fs.GetKey() };
			auto outputs = Stage(true, vs, fs);
			if (!outputs) return false;
			auto inputs = Stage(false, vs, fs);
			if (!inputs) return false;
			for (const auto& input : *inputs)
			{
				auto out = outputs->find(input.first);
				if (out == outputs->end() || out->second != input.second)
				{
					stats.stage = "link";
					stats.host = std::string(pass.vsFile) + " + " + pass.fsFile;
					// Both stages may be cached; regenerate the correct failed FS macros.
					Pass stage{ std::string(pass.name) + ".frag", pass.fsFile, pass.pass, EShLangFragment, fs.gpuScene };
					Expand(report, stage, artifact, files, vs, fs);
					report.Error("E_INTERFACE", "VS/FS mismatch at location " + std::to_string(input.first.first) +
						", component " + std::to_string(input.first.second), pass.name);
					return false;
				}
			}
			++stats.checkedPairs;
			return true;
		}
	};

	uint8_t InstanceMask(const KMaterialInstanceDesc& instance)
	{
		uint8_t mask = 0;
		for (const auto& texture : instance.textureOverrides)
			if (texture.virtualTileNum)
				for (const auto& slot : instance.resolvedTemplate.textures)
					if (texture.slotName == slot.name) mask |= uint8_t(1u << slot.slotIndex);
		return mask;
	}

	bool Enumerate(Report& report, KMaterialPass pass, PassCheck& check)
	{
		const auto& desc = report.instance.resolvedTemplate;
		auto& stats = report.coverage;
		const bool all = stats.mode == "all";
		const uint8_t slots = GetMaterialTextureMask(desc);
		// Reachable profiles cover plain, tangent, and fully attributed input
		// with the actual VT overrides. Full sweeps use every declared subset.
		std::vector<uint8_t> masks;
		if (all && desc.domain == KMaterialDomain::Surface)
		{
			for (unsigned mask = 0; mask <= slots; ++mask)
				if ((mask & ~slots) == 0) masks.push_back(uint8_t(mask));
		}
		else masks.push_back(InstanceMask(report.instance));

		auto visit = [&](const KMaterialVSPermutation& vs)
		{
			stats.candidates += masks.size();
			if (!IsMaterialDrawSupported(desc, pass, vs.drawMode))
			{
				stats.filtered += masks.size();
				return true;
			}
			for (auto mask : masks)
				if (!check.Check(vs, MakeMaterialFS(vs, mask))) return false;
			return true;
		};
		if (pass == P::Screen) return visit({});
		if (all)
		{
			for (uint32_t key = 0; key < (1u << KMaterialVSPermutation::KeyBits); ++key)
			{
				KMaterialVSPermutation vs;
				if (KMaterialVSPermutation::TryFromKey(key, vs) && !visit(vs)) return false;
			}
		}
		else
		{
			for (auto mode : { KDrawMode::Direct, KDrawMode::Instanced, KDrawMode::GPUScene })
			{
				KMaterialVSPermutation vs;
				vs.drawMode = mode;
				if (!visit(vs)) return false;
				vs.tangent = true;
				if (!visit(vs)) return false;
				vs.uv2 = vs.skinning = true;
				vs.vertexColorMask = 63;
				if (!visit(vs)) return false;
			}
		}
		return true;
	}

	bool Replay(Report& report, const KMaterialPassDesc& pass, PassCheck& check, std::vector<DrawRequest>& manifest)
	{
		const auto& desc = report.instance.resolvedTemplate;
		auto hash = TemplateHash(desc);
		for (auto& request : manifest)
		{
			if (request.templateHash != hash || request.pass != pass.name) continue;
			request.matched = true;
			++report.coverage.candidates;
			KMaterialVSPermutation vs;
			KMaterialFSPermutation fs;
			if (!KMaterialVSPermutation::TryFromKey(request.vsKey, vs) ||
				!KMaterialFSPermutation::TryFromKey(request.fsKey, fs) ||
				!IsMaterialDrawSupported(desc, pass.pass, vs.drawMode) ||
				(fs.virtualTextureMask & ~GetMaterialTextureMask(desc)) ||
				request.fsKey != MakeMaterialFS(vs, fs.virtualTextureMask).GetKey())
			{
				report.coverage.failure = request;
				report.coverage.stage = "request";
				report.coverage.host.clear();
				report.coverage.macros.clear();
				report.Error("E_PERMUTATION", "Invalid draw path, VT mask, or VS/FS projection", request.pass);
				return false;
			}
			if (!check.Check(vs, fs)) return false;
		}
		return true;
	}
}

void CheckDraws(Report& report, const Sources& sources, const std::string& selected, std::vector<DrawRequest>& manifest)
{
	const auto& desc = report.instance.resolvedTemplate;
	const auto artifact = EmitGLSL(desc);
	auto files = std::make_shared<ShaderFiles>(sources.shader);
	for (auto kind : GetMaterialPasses(desc))
	{
		const auto& pass = GetMaterialPassDesc(kind);
		if (!selected.empty() && selected != pass.name) continue;
		PassCheck check(report, sources, artifact, files, pass);
		if (report.coverage.mode == "observed")
		{
			if (!Replay(report, pass, check, manifest)) break;
		}
		else if (!Enumerate(report, kind, check)) break;
	}
	if (!report.diagnostics.empty())
		report.coverage.failure.templateHash = TemplateHash(desc);
	else
	{
		report.coverage.failure = {};
		report.coverage.macros.clear();
	}
}
