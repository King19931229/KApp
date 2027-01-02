#include "KMaterialParser.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>

namespace KMaterialLang
{
	uint64_t HashText(uint64_t hash, const std::string& text)
	{
		for (unsigned char byte : text) hash = (hash ^ byte) * 1099511628211ull;
		return hash * 1099511628211ull;
	}

	void ApplyPipelineHash(KMaterialDesc& desc)
	{
		desc.templateContentHash = HashText(desc.sourceHash,
			std::string(Blends[size_t(desc.blend)]) + (desc.twoSided ? "/two" : "/one"));
	}

	template<typename T, size_t N>
	static bool Enum(const Context& ctx, const Token& token, T& result, const char* const (&names)[N])
	{
		std::string hint;
		for (size_t i = 0; i < N; ++i)
		{
			if (token.kind == Identifier && token.text == names[i])
			{
				result = static_cast<T>(i);
				return true;
			}
			if (i) hint += ", ";
			hint += names[i];
		}
		ctx.Error(token, "E_ENUM", "Invalid value '" + token.text + "'", "Expected one of: " + hint);
		return false;
	}

	static void Boolean(const Context& ctx, const Token& token, bool& value)
	{
		const char* const names[] = { "false", "true" };
		Enum(ctx, token, value, names);
	}

	static double Numeric(const Context& ctx, const Token& token)
	{
		std::istringstream input(token.text);
		input.imbue(std::locale::classic());
		double value = 0;
		if (!(input >> value) || !input.eof() || !std::isfinite(value) || std::abs(value) > FLT_MAX)
		{
			ctx.Error(token, "E_NUMBER", "Invalid or overflowing number");
			return 0;
		}
		return value;
	}

	static void Value(const Context& ctx, const Field& field, const KMaterialParamFieldDesc& param, void* data)
	{
		using Type = KMaterialParamType;
		const auto type = param.type;
		const auto& token = field.value;
		const bool vector = param.size > 4;
		const bool integer = type == Type::Int || type >= Type::IVec2;
		const std::string expected = ParamTypes[size_t(type)];
		bool valid = vector ? (token.text == expected && field.components.size() == param.size / 4) :
			(field.components.empty() && (type == Type::Bool ? token.kind == Identifier : token.kind == Number));
		if (!valid)
		{
			ctx.Error(token, "E_TYPE", "Expected " + expected + " for " + param.name);
			return;
		}
		uint32_t words[4] = {};
		if (type == Type::Bool)
		{
			bool b = false;
			Boolean(ctx, token, b);
			words[0] = b;
		}
		else for (size_t i = 0; i < param.size / 4; ++i)
		{
			const auto& component = vector ? field.components[i] : token;
			double number = Numeric(ctx, component);
			if (param.hasRange && (number < param.rangeMin || number > param.rangeMax))
				ctx.Error(component, "E_RANGE", "Value outside range of " + param.name);
			if (integer)
			{
				if (number < INT32_MIN || number > INT32_MAX || component.text.find_first_of(".eE") != std::string::npos)
					ctx.Error(component, "E_TYPE", "Expected a 32-bit integer");
				else words[i] = uint32_t(int32_t(number));
			}
			else
			{
				float f = float(number);
				std::memcpy(&words[i], &f, sizeof(f));
			}
		}
		std::memcpy(data, words, param.size);
	}

	static void Parameters(const Context& ctx, const Declaration& decl, KMaterialInstanceDesc& result)
	{
		auto& desc = result.resolvedTemplate;
		if (!decl.instance)
		{
			for (const auto& field : decl.params)
			{
				KMaterialParamFieldDesc param;
				param.name = field.name.text;
				if (param.name == "_kmatFlags" || param.name.find("gl_") == 0)
					ctx.Error(field.name, "E_RESERVED", "Reserved parameter name");
				Enum(ctx, field.type, param.type, ParamTypes);
				if (field.low.kind == Number)
				{
					param.hasRange = true;
					param.rangeMin = Numeric(ctx, field.low);
					param.rangeMax = Numeric(ctx, field.high);
					if (param.type == KMaterialParamType::Bool || param.rangeMin > param.rangeMax)
						ctx.Error(field.low, "E_RANGE", "Invalid parameter range");
				}
				desc.params.push_back(param);
			}
			ComputeLayout(desc);
			for (size_t i = 0; i < desc.params.size(); ++i)
				Value(ctx, decl.params[i], desc.params[i], desc.params[i].defaultData);
			InitializeParameters(result);
			return;
		}
		for (const auto& field : decl.params)
		{
			auto it = std::find_if(desc.params.begin(), desc.params.end(), [&](const auto& p) { return p.name == field.name.text; });
			if (it == desc.params.end()) ctx.Error(field.name, "E_UNKNOWN_PARAM", "Unknown parameter " + field.name.text);
			else Value(ctx, field, *it, result.initialParamBytes.data() + it->offset);
		}
	}

	static void Textures(const Context& ctx, const Declaration& decl, const Sources& sources, KMaterialInstanceDesc& result)
	{
		auto& slots = result.resolvedTemplate.textures;
		for (const auto& field : decl.textures)
		{
			if (!decl.instance)
			{
				if (slots.size() >= MaxTextures)
				{
					ctx.Error(field.name, "E_TEXTURE_LIMIT", "At most eight textures are supported");
					break;
				}
				if (field.type.text != "tex2d") ctx.Error(field.type, "E_TYPE", "Expected tex2d");
				KMaterialTextureSlotDesc slot;
				slot.name = field.name.text;
				slot.slotIndex = uint8_t(slots.size());
				for (const auto& attr : field.attributes)
				{
					if (attr.first.text == "srgb") Boolean(ctx, attr.second, slot.srgb);
					else if (attr.first.text == "default") Enum(ctx, attr.second, slot.defaultTex, Defaults);
					else if (attr.first.text == "normal_encoding" && slot.name == "normal")
						Enum(ctx, attr.second, slot.normalEncoding, NormalEncodings);
					else ctx.Error(attr.first, "E_ATTRIBUTE", "Expected srgb, default or normal_encoding (normal slot only)");
				}
				if (slot.name == "normal" && slot.srgb)
					ctx.Error(field.name, "E_NORMAL_SRGB", "Normal maps require linear sampling (srgb=false)");
				slots.push_back(slot);
				continue;
			}
			KMaterialTextureOverride bind;
			bind.slotName = field.name.text;
			bind.path = field.value.text;
			if (std::none_of(slots.begin(), slots.end(), [&](const auto& s) { return s.name == bind.slotName; }))
				ctx.Error(field.name, "E_UNKNOWN_TEXTURE", "Unknown texture slot " + bind.slotName);
			if (bind.path.empty() || !sources.textureExists || !sources.textureExists(bind.path))
				ctx.Error(field.value, "E_TEXTURE_FILE", "Cannot find texture " + bind.path);
			auto& sampler = bind.sampler;
			for (const auto& attr : field.attributes)
			{
				const char* const filters[] = { "linear", "nearest" };
				const char* const wraps[] = { "repeat", "clamp_to_edge", "mirrored_repeat", "clamp_to_border" };
				if (attr.first.text == "filter")
				{
					Enum(ctx, attr.second, sampler.minFilter, filters);
					sampler.magFilter = sampler.minFilter;
				}
				else if (attr.first.text == "wrap")
				{
					Enum(ctx, attr.second, sampler.addressModeU, wraps);
					sampler.addressModeV = sampler.addressModeW = sampler.addressModeU;
				}
				else ctx.Error(attr.first, "E_ATTRIBUTE", "Expected filter or wrap");
			}
			result.textureOverrides.push_back(bind);
		}
	}

	static void ShaderFile(const Context& ctx, const Token& file, const Sources& sources, KMaterialDesc& desc, std::string* out = nullptr)
	{
		std::string text;
		if (file.text.empty() || file.text.find_first_of("\"\r\n") != std::string::npos ||
			!sources.shader || !sources.shader(file.text, text))
			ctx.Error(file, "E_SHADER_FILE", "Cannot read shader " + file.text);
		else desc.sourceHash = HashText(HashText(desc.sourceHash, file.text), text);
		if (out) *out = std::move(text);
	}

	static void Properties(const Context& ctx, const Declaration& decl, const Sources& sources, KMaterialDesc& desc)
	{
		std::string hook;
		for (const auto& field : decl.properties)
		{
			const auto& name = field.name.text;
			const auto& value = field.value;
			if (name == "blend") Enum(ctx, value, desc.blend, Blends);
			else if (name == "two_sided") Boolean(ctx, value, desc.twoSided);
			else if (decl.instance) ctx.Error(field.name, "E_OVERRIDE", "Only blend and two_sided can override template properties");
			else if (name == "cast_shadow") Boolean(ctx, value, desc.castShadow);
			else if (name == "domain")
			{
				Enum(ctx, value, desc.domain, Domains);
			}
			else if (name == "shading_model") Enum(ctx, value, desc.shadingModel, ShadingModels);
			else if (name == "imports" && value.kind == Eof)
			{
				for (const Token& file : decl.imports)
				{
					ShaderFile(ctx, file, sources, desc);
					desc.imports.push_back(file.text);
				}
			}
			else if (name == "vertex" || name == "vs" || name == "fs" || name == "surface" ||
				name == "post_process" || name == "volume" || name == "decal" || name == "ui")
			{
				auto& stage = name == "vs" ? desc.customVS : name == "fs" ? desc.customFS :
					name == "vertex" ? desc.vertexStage : desc.mainStage;
				if (&stage == &desc.mainStage) hook = name;
				if (stage.kind != KMaterialShaderSrcKind::None) ctx.Error(field.name, "E_STAGE", "Only one main hook is allowed");
				if (value.kind == String) ShaderFile(ctx, value, sources, desc, &stage.fileText);
				else if (value.kind != RawBlock) ctx.Error(value, "E_STAGE", "Expected shader path or GLSL block");
				stage.kind = value.kind == String ? KMaterialShaderSrcKind::FilePath : KMaterialShaderSrcKind::InlineCode;
				stage.content = value.text;
				stage.startLine = value.line;
				stage.startColumn = value.column;
			}
			else ctx.Error(field.name, "E_PROPERTY", "Unsupported material property " + name);
		}
		if (decl.instance) return;
		bool vs = desc.customVS.kind != KMaterialShaderSrcKind::None;
		bool fs = desc.customFS.kind != KMaterialShaderSrcKind::None;
		bool surface = desc.mainStage.kind != KMaterialShaderSrcKind::None;
		bool vertex = desc.vertexStage.kind != KMaterialShaderSrcKind::None;
		if (vertex && desc.domain != KMaterialDomain::Surface)
			ctx.Error(decl.name, "E_STAGE", "Vertex displacement requires a surface material");
		if (desc.domain == KMaterialDomain::Custom)
		{
			if (!vs || !fs || surface) ctx.Error(decl.name, "E_STAGE", "Custom material requires vs and fs");
		}
		else if (!surface || vs || fs || hook != Domains[size_t(desc.domain)])
			ctx.Error(decl.name, "E_STAGE", std::string("Expected hook ") + Domains[size_t(desc.domain)]);
		if (desc.domain != KMaterialDomain::Surface && desc.shadingModel != KMaterialShadingModel::Lit)
			ctx.Error(decl.name, "E_SHADING_MODEL", "Only surface materials use a shading model");
	}

	static bool Resolve(const Context& ctx, const std::string& text, const Sources& sources,
		KMaterialInstanceDesc& result, bool parent)
	{
		size_t before = ctx.diagnostics.size();
		Declaration decl;
		if (!ParseDeclaration(ctx, text, decl)) return false;
		auto& desc = result.resolvedTemplate;
		if (decl.instance)
		{
			if (parent)
			{
				ctx.Error(decl.parent, "E_PARENT", "An instance cannot inherit another instance");
				return false;
			}
			std::string base;
			if (!sources.resource || !sources.resource(decl.parent.text, base))
			{
				ctx.Error(decl.parent, "E_PARENT", "Cannot read parent " + decl.parent.text);
				return false;
			}
			if (!Resolve({ decl.parent.text, ctx.diagnostics }, base, sources, result, true)) return false;
			result.parentTemplatePath = decl.parent.text;
		}
		else
		{
			desc.sourceHash = HashText(14695981039346656037ull, text);
			desc.name = decl.name.text;
			desc.sourcePath = ctx.path;
		}
		result.name = decl.name.text;
		result.sourcePath = ctx.path;
		Properties(ctx, decl, sources, desc);
		Textures(ctx, decl, sources, result);
		Parameters(ctx, decl, result);
		if (decl.instance) UpdateTextureFlags(result);
		ApplyPipelineHash(desc);
		return before == ctx.diagnostics.size();
	}

	bool Parse(const std::string& path, const std::string& text, const Sources& sources,
		KMaterialInstanceDesc& result, Diagnostics& diagnostics)
	{
		result = {};
		return Resolve({ path, diagnostics }, text, sources, result, false);
	}
}
