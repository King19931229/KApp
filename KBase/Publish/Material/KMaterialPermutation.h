#pragma once
#include "KMaterialTypes.h"
#include "KBase/Publish/Render/KShaderDefines.h"

struct KMaterialDesc;
enum class KDrawMode : uint8_t { Direct, Instanced, GPUScene, Count };

struct KMaterialVSPermutation
{
	bool tangent = false;
	bool skinning = false;
	bool uv2 = false;
	uint8_t vertexColorMask = 0;
	KDrawMode drawMode = KDrawMode::Direct;

	static constexpr uint32_t KeyBits = 11;
	bool IsValid() const;
	uint32_t GetKey() const;
	static bool TryFromKey(uint32_t key, KMaterialVSPermutation& out);
	void BuildDefines(KShaderDefines& out) const;
};

struct KMaterialFSPermutation
{
	bool tangent = false;
	bool skinning = false;
	bool gpuScene = false;
	uint8_t virtualTextureMask = 0;

	static constexpr uint32_t KeyBits = 11;
	bool IsValid() const { return true; } // Every 8-bit VT mask has a representation.
	uint32_t GetKey() const;
	static bool TryFromKey(uint32_t key, KMaterialFSPermutation& out);
	void BuildDefines(KShaderDefines& out) const;
};

enum class KMaterialPass : uint8_t
{
	Base, Pre, StaticShadow, DynamicShadow, Feedback,
	Translucent, Peel, ABuffer, Custom, Screen, Count
};

struct KMaterialPassDesc
{
	KMaterialPass pass;
	const char* name;
	const char* vsFile;
	const char* fsFile;
	KShaderDefine define;
	void BuildDefines(KShaderDefines& out, bool vertex) const;
};

const KMaterialPassDesc& GetMaterialPassDesc(KMaterialPass pass);
std::vector<KMaterialPass> GetMaterialPasses(const KMaterialDesc& desc);
bool IsMaterialDrawSupported(const KMaterialDesc& desc, KMaterialPass pass, KDrawMode mode);
uint8_t GetMaterialTextureMask(const KMaterialDesc& desc);
KMaterialFSPermutation MakeMaterialFS(const KMaterialVSPermutation& vs, uint8_t virtualTextureMask);
