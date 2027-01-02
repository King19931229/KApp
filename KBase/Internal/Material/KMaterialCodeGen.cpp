#include "KMaterialParser.h"
#include "KBase/Interface/IKSourceFile.h"
#include <sstream>
#include <cctype>
#include <algorithm>

namespace KMaterialLang
{
	// Rewrite only member access on the two DSL names. Keep lengths and GLSL qualifiers intact.
	static std::string SurfaceBody(std::string text)
	{
		auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
		for (size_t i = 0; i < text.size();)
		{
			if (text.compare(i, 2, "//") == 0 || text.compare(i, 2, "/*") == 0)
			{
				bool block = text[i + 1] == '*';
				size_t end = text.find(block ? "*/" : "\n", i + 2);
				if (end == std::string::npos) break;
				i = end + (block ? 2 : 1);
			}
			else if (text[i] == '"')
			{
				++i;
				while (i < text.size() && text[i] != '"') i += text[i] == '\\' ? 2 : 1;
				++i;
			}
			else if (word(text[i]))
			{
				size_t start = i++;
				while (i < text.size() && word(text[i])) ++i;
				size_t dot = text.find_first_not_of(" \t\r\n", i);
				if (dot == std::string::npos || text[dot] != '.') continue;
				if (text.compare(start, i - start, "in") == 0) text.replace(start, 2, "ki");
				if (text.compare(start, i - start, "out") == 0) text.replace(start, 3, "ko_");
			}
			else ++i;
		}
		return text;
	}

	static void Stage(std::ostringstream& code, KMaterialCompileArtifact& artifact,
		const KMaterialShaderStageDesc& stage, bool surface)
	{
		bool file = stage.kind == KMaterialShaderSrcKind::FilePath;
		std::string body = file ? stage.fileText : stage.content;
		if (surface) body = SurfaceBody(body);
		else
		{
			size_t start = body.find_first_not_of(" \t\r\n");
			if (start != std::string::npos && body.compare(start, 8, "#version") == 0)
				body.erase(start, body.find('\n', start) - start);
		}
		if (file)
		{
			artifact.dependencies.push_back(stage.content);
			artifact.includeSources.emplace_back(stage.content, body);
			code << "#include \"" << stage.content << "\"\n";
		}
		else
		{
			code << "#line " << stage.startLine << " 1\n" << std::string(stage.startColumn - 1, ' ') << body
				<< "\n#line 1 0\n";
		}
	}

	static void Parameters(std::ostringstream& code, const KMaterialDesc& desc, bool vertex = false)
	{
		if (vertex) code << "#define KMAT_DISPLACEMENT 1\n";
		code << R"(#ifdef GPU_SCENE
#ifndef KMAT_DISPLACEMENT
#include "gpuscene/gpuscene_define.h"
#extension GL_EXT_nonuniform_qualifier : require
layout(std430, binding = BINDING_MATERIAL_PARAMETER) readonly buffer MaterialParameters { uint words[]; };
layout(std430, binding = BINDING_MATERIAL_INDEX) readonly buffer IndexBuffer { uint MaterialIndex[]; };
layout(std430, binding = BINDING_MATERIAL_TEXTURE_BINDING) readonly buffer TextureBindings { MaterialTextureBindingStruct bindings[]; };
layout(binding = BINDING_TEXTURE0) uniform sampler2D materialTextures[];
#else
#define words MaterialVertexWords
#endif
struct KMatParams
#else
layout(std140, binding = BINDING_SHADING) uniform Shading_DYN_UNIFORM
#endif
{
)";
		for (const auto& field : desc.params)
			code << "\t" << ParamTypes[size_t(field.type)] << " " << field.name << ";\n";
		code << "\tuint _kmatFlags;\n} param;\n#ifdef GPU_SCENE\nvoid KMatLoadParameters()\n{\n";
		code << "\tuint base = darwIndex * " << desc.paramBlockSize / 4 << "u;\n";
		for (const auto& field : desc.params)
		{
			using Type = KMaterialParamType;
			code << "\tparam." << field.name << " = " << ParamTypes[size_t(field.type)] << "(";
			bool integer = field.type <= Type::Int || field.type >= Type::IVec2;
			for (unsigned i = 0; i < field.size / 4; ++i)
			{
				if (i) code << ", ";
				code << (integer ? "int" : "uintBitsToFloat") << "(words[base + " << field.offset / 4 + i << "u])";
			}
			code << ");\n";
		}
		code << "\tparam._kmatFlags = words[base + " << desc.flagsOffset / 4 << "u];\n}\n#endif\n";
		if (vertex) code << "#undef words\n";
	}

	static void Sampler(std::ostringstream& code, const KMaterialTextureSlotDesc& slot)
	{
		unsigned i = slot.slotIndex;
		const char* fallbacks[] = { "vec4(1)", "vec4(0,0,0,1)", "vec4(0.5,0.5,1,1)" };
		code << "#ifndef GPU_SCENE\n#ifdef VIRTUAL_GEOMETRY\nlayout(binding = BINDING_VIRTUAL_GEOMETRY_TEXTURE" << i
			<< ")\n#else\nlayout(binding = BINDING_TEXTURE" << i << ")\n#endif\nuniform sampler2D kmatTex" << i << ";\n#endif\n"
			<< "vec4 sample_" << slot.name << "(vec2 uv)\n{\n"
			<< "\tif ((param._kmatFlags & " << (1u << (16 + i)) << "u) == 0u) return " << fallbacks[size_t(slot.defaultTex)] << ";\n"
			<< "#ifdef GPU_SCENE\n"
			<< "\tuint index = bindings[MaterialIndex[darwIndex]].binding[" << i << "];\n"
			<< "\tif (index == 0xffffffffu) return " << fallbacks[size_t(slot.defaultTex)] << ";\n"
			<< "#define KMAT_TEX materialTextures[nonuniformEXT(index)]\n#else\n#define KMAT_TEX kmatTex" << i << "\n#endif\n"
			<< "#if VIRTUAL_TEXTURE_INPUT && HAS_VIRTUAL_MATERIAL_TEXTURE" << i << "\n"
			<< "\tconst uint slot = " << i << "u;\n"
			<< R"(	WriteVirtualFeedback(uv, slot);
	float mip = max(ComputeVirtualMipLevel(uv, slot, 0.0), round(255.0 * textureLod(KMAT_TEX, uv, 0.0).w));
	vec4 a = SampleFromVirtualTexture(slot, uv, textureLod(KMAT_TEX, uv, floor(mip)));
	vec4 b = SampleFromVirtualTexture(slot, uv, textureLod(KMAT_TEX, uv, ceil(mip)));
	vec4 texel = mix(a, b, fract(mip));
#else
	vec4 texel = texture(KMAT_TEX, uv);
#endif
#undef KMAT_TEX
)";
		if (slot.name == "normal")
			code << "\treturn MaterialDecodeNormalTexture(texel, (param._kmatFlags >> " << NormalEncodingShift << "u) & 3u);\n";
		else if (slot.srgb) code << "\treturn MaterialSRGBToLinear(texel, (param._kmatFlags & " << (1u << i) << "u) == 0u);\n";
		else code << "\treturn texel;\n";
		code << "}\n";
	}

	KMaterialCompileArtifact EmitGLSL(const KMaterialDesc& desc)
	{
		KMaterialCompileArtifact artifact;
		std::ostringstream code;
		code << "#include \"public.h\"\n#include \"material/material_types.h\"\n";
		code << "#define KMAT_HAS_NORMAL " << HasNormalMap << "u\n";
		code << "#define KMAT_SHADING_MODEL " << unsigned(desc.shadingModel) << "\n";
		auto strength = std::find_if(desc.params.begin(), desc.params.end(), [](const auto& p)
		{
			return p.name == "model_strength" && p.type == KMaterialParamType::Float;
		});
		code << "#define KMAT_STRENGTH " << (strength != desc.params.end() ? "param.model_strength" : "1.0") << "\n";
		bool custom = desc.domain == KMaterialDomain::Custom;
		if (desc.domain == KMaterialDomain::Surface) code << "#include \"material/material_evaluate.h\"\n";
		if (!custom || !desc.params.empty() || !desc.textures.empty()) Parameters(code, desc);
		if (desc.domain == KMaterialDomain::Surface) code << "#include \"material/virtual_sampling.glsl\"\n";
		for (const auto& slot : desc.textures) Sampler(code, slot);
		for (const auto& file : desc.imports)
		{
			artifact.dependencies.push_back(file);
			code << "#include \"" << file << "\"\n";
		}
		if (desc.vertexStage.kind != KMaterialShaderSrcKind::None)
		{
			std::ostringstream vertex;
			Parameters(vertex, desc, true);
			for (const auto& file : desc.imports) vertex << "#include \"" << file << "\"\n";
			vertex << R"(struct KVertexInput { vec3 position, normal; vec2 uv; };
struct KVertexOutput { vec3 offset; };
struct KVertexScene { float time; };
vec3 KMatDisplace(vec3 pos, vec3 n, vec2 uv, float time)
{
#ifdef GPU_SCENE
	KMatLoadParameters();
#endif
	KVertexInput ki = KVertexInput(pos, n, uv);
	KVertexOutput ko_ = KVertexOutput(vec3(0));
	KVertexScene scene = KVertexScene(time);
)";
			Stage(vertex, artifact, desc.vertexStage, true);
			vertex << "\treturn pos + clamp(ko_.offset, vec3(-1), vec3(1));\n}\n";
			artifact.vertexCode = vertex.str();
		}
		if (desc.domain > KMaterialDomain::Custom)
		{
			bool volume = desc.domain == KMaterialDomain::Volume;
			bool decal = desc.domain == KMaterialDomain::Decal;
			if (volume || decal) code << "#define KMAT_DEPTH 1\n";
			if (volume) code << "#define KMAT_VOLUME 1\n";
			if (decal || desc.domain == KMaterialDomain::UI) code << "#define KMAT_OVERLAY 1\n";
			code << R"(struct KScreenInput { vec2 uv; vec4 color; vec3 world_pos; vec3 normal; float depth; };
struct KScreenOutput { vec4 color; vec3 albedo; float extinction; vec3 emissive; };
struct KMatScene { float time; };
KScreenOutput EvaluateScreen(KScreenInput ki)
{
	KMatScene scene = KMatScene(camera.temporalParameters.z);
	KScreenOutput ko_ = KScreenOutput(vec4(0), vec3(1), 0.0, vec3(0));
)";
			Stage(code, artifact, desc.mainStage, true);
			code << "\treturn ko_;\n}\n#include \"material/kmat_screen.glsl\"\n";
		}
		else if (custom)
		{
			code << "#ifdef KMAT_VERTEX\n";
			Stage(code, artifact, desc.customVS, false);
			code << "#else\n";
			Stage(code, artifact, desc.customFS, false);
			code << "#endif\n";
		}
		else
		{
			code << R"(struct KMatInput
{
	vec3 world_pos, normal, tangent, bitangent;
	vec2 uv;
	bool front_facing;
};
struct KMatOutput
{
	vec3 base_color, normal, emissive;
	float metallic, roughness, ao, opacity;
};
struct KMatScene { float time; };
MaterialSurface EvaluateMaterialSurface(MaterialEvalInput evalInput)
{
	KMatInput ki = KMatInput(evalInput.worldPos, evalInput.shadingNormal, evalInput.tangent,
		evalInput.bitangent, evalInput.uv, evalInput.frontFacing);
	KMatOutput ko_ = KMatOutput(vec3(1), ki.normal, vec3(0), 0.0, 1.0, 1.0, 1.0);
	KMatScene scene = KMatScene(camera.temporalParameters.z);
)";
			Stage(code, artifact, desc.mainStage, true);
			if (desc.shadingModel == KMaterialShadingModel::Unlit)
				code << "\tko_.emissive += ko_.base_color;\n\tko_.base_color = vec3(0);\n";
			code << R"(	return MaterialSurface(ko_.base_color, ko_.normal, ko_.emissive, ko_.metallic, ko_.roughness, ko_.ao, ko_.opacity);
}
float EvaluateMaterialAlphaOnly(MaterialEvalInput data)
{
)";
			const auto& hook = desc.mainStage;
			if (hook.kind == KMaterialShaderSrcKind::FilePath && hook.content == "material/pbr_metal_rough_surface.glsl")
				code << "\treturn sample_base_color(data.uv).a * param.baseColorFactor.a;\n";
			else if (hook.kind == KMaterialShaderSrcKind::FilePath && hook.content == "material/pbr_spec_gloss_surface.glsl")
				code << "\treturn sample_diffuse(data.uv).a * param.diffuseFactor.a;\n";
			else code << "\treturn EvaluateMaterialSurface(data).opacity;\n";
			bool cutoff = std::any_of(desc.params.begin(), desc.params.end(), [](const auto& field)
			{
				return field.name == "alphaMaskCutoff" && field.type == KMaterialParamType::Float;
			});
			bool dynamicMask = desc.blend == KMaterialBlendMode::Opaque && std::any_of(desc.params.begin(), desc.params.end(), [](const auto& field)
			{
				return field.name == "alphaMask" && field.type == KMaterialParamType::Float;
			});
			code << "}\n#define KMAT_DYNAMIC_MASK " << dynamicMask << "\n#define KMAT_MASKED " << (desc.blend == KMaterialBlendMode::Masked)
				<< "\n#define KMAT_CUTOFF " << (cutoff ? "param.alphaMaskCutoff" : "0.5")
				<< "\n#include \"material/kmat_surface.glsl\"\n";
		}
		artifact.code = code.str();
		artifact.contentHash = HashText(HashText(desc.templateContentHash, artifact.code), artifact.vertexCode);
		return artifact;
	}

	std::string FinalizeGLSL(IKSourceFile& source, const std::string& materialPath, bool annotate)
	{
		std::istringstream lines(source.GetFinalSource());
		std::ostringstream result;
		std::string line, file;
		size_t physical = 0, original = 0, fence = 0, first = 0;
		bool insideInclude = false;
		while (std::getline(lines, line))
		{
			++physical;
			bool mapped = source.ResolveLine(physical, file, original);
			bool generated = mapped && (file == "material_generate_code.h" || file == "material_vertex_code.h");
			// Source 0 uses the physical line in the original expansion (before these
			// directives are inserted). Source 1 uses the template's own line numbers.
			if (generated && line == "#line 1 0" && fence)
			{
				line = "#line " + std::to_string(physical + 1) + " 0";
				fence = 0;
				insideInclude = false;
			}
			else if (generated && !fence && line.compare(0, 6, "#line ") == 0)
			{
				std::istringstream directive(line.substr(6));
				unsigned id = 0;
				if (directive >> first >> id && id == 1) fence = original;
			}
			else if (fence)
			{
				if (!generated && !insideInclude) result << "#line " << physical << " 0\n";
				if (generated)
				{
					original = first + original - fence - 1;
					file = materialPath;
					if (insideInclude) result << "#line " << original << " 1\n";
				}
				insideInclude = !generated;
			}
			if (annotate && mapped) result << "/* " << file << ":" << original << " */ ";
			result << line << '\n';
		}
		return result.str();
	}
}
