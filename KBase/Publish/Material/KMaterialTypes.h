#pragma once
#include <cstdint>
#include <string>
#include <vector>

enum class KMaterialParamType : uint8_t { Bool, Int, Float, Vec2, Vec3, Vec4, IVec2, IVec3, IVec4 };
enum class KMaterialDomain : uint8_t       { Surface, Custom, Decal, PostProcess, Volume, UI };
enum class KMaterialShadingModel : uint8_t { Lit, Unlit, Foliage, ClearCoat, Subsurface, Anisotropy };
enum class KMaterialBlendMode : uint8_t    { Opaque, Masked, Translucent, Additive };
enum class KMaterialDefaultTex : uint8_t   { White, Black, FlatNormal };
// Values 0..3 share the two-bit GPU representation in material_types.h.
enum class KMaterialNormalEncoding : uint8_t { XYZ, RA, RG, RGSigned, Auto };
enum class KMaterialShaderSrcKind : uint8_t{ None, FilePath, InlineCode };

struct KMaterialDiagnostic
{
	enum class Severity : uint8_t { Warning, Error };
	Severity severity = Severity::Error;
	std::string code;
	std::string file;
	uint32_t line = 0;
	uint32_t column = 0;
	std::string message;
	std::string hint, pass;
};

namespace KMaterialLang
{
	using Diagnostics = std::vector<KMaterialDiagnostic>;
	constexpr const char* Domains[] = { "surface", "custom", "decal", "post_process", "volume", "ui" };
	constexpr const char* ShadingModels[] = { "lit", "unlit", "foliage", "clearcoat", "subsurface", "anisotropy" };
	constexpr const char* Blends[] = { "opaque", "masked", "translucent", "additive" };
	constexpr const char* Defaults[] = { "white", "black", "flat_normal" };
	constexpr const char* ParamTypes[] = { "bool", "int", "float", "vec2", "vec3", "vec4", "ivec2", "ivec3", "ivec4" };
	constexpr const char* NormalEncodings[] = { "xyz", "ra", "rg", "rg_snorm", "auto" };
	constexpr uint32_t NormalEncodingShift = 9;
	constexpr uint32_t MaxTextures = 8;
	constexpr uint32_t HasNormalMap = 1u << 8; // Low eight bits are the manual sRGB decode mask.
}
