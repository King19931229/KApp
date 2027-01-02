#include "KBase/Publish/Material/KMaterialPermutation.h"
#include "KBase/Publish/Material/KMaterialDesc.h"
#include "KBase/Publish/Render/KShaderKeyBuilder.h"

static_assert(KMaterialLang::MaxTextures == 8, "Update VT key width and manifest version");

bool KMaterialVSPermutation::IsValid() const
{
	return drawMode < KDrawMode::Count && vertexColorMask < 64;
}

uint32_t KMaterialVSPermutation::GetKey() const
{
	if (!IsValid()) return KShaderKeyBuilder::Invalid;
	KShaderKeyBuilder key;
	key.AddBool(tangent);
	key.AddBool(skinning);
	key.AddBool(uv2);
	key.AddBits(vertexColorMask, 6);
	key.AddBits(static_cast<uint32_t>(drawMode), 2);
	return key.GetKey();
}

bool KMaterialVSPermutation::TryFromKey(uint32_t key, KMaterialVSPermutation& out)
{
	if (key >= (1u << KeyBits) || (key >> 9) >= uint32_t(KDrawMode::Count)) return false;
	out.tangent = (key & 1) != 0;
	out.skinning = (key & 2) != 0;
	out.uv2 = (key & 4) != 0;
	out.vertexColorMask = uint8_t((key >> 3) & 63);
	out.drawMode = KDrawMode(key >> 9);
	return true;
}

void KMaterialVSPermutation::BuildDefines(KShaderDefines& out) const
{
	out.Set(KShaderDefine::TangentBinormalInput, tangent);
	out.Set(KShaderDefine::BlendWeightInput, skinning);
	out.Set(KShaderDefine::UV2Input, uv2);
	out.SetVertexColorMask(vertexColorMask);
	if (drawMode == KDrawMode::GPUScene)
		out.Enable(KShaderDefine::GPUScene);
	else
		out.Set(KShaderDefine::InstanceInput, drawMode == KDrawMode::Instanced);
}

KMaterialFSPermutation MakeMaterialFS(const KMaterialVSPermutation& vs, uint8_t virtualTextureMask)
{
	return { vs.tangent, vs.skinning, vs.drawMode == KDrawMode::GPUScene, virtualTextureMask };
}

uint32_t KMaterialFSPermutation::GetKey() const
{
	KShaderKeyBuilder key;
	key.AddBool(tangent);
	key.AddBool(skinning);
	key.AddBool(gpuScene);
	key.AddBits(virtualTextureMask, 8);
	return key.GetKey();
}

bool KMaterialFSPermutation::TryFromKey(uint32_t key, KMaterialFSPermutation& out)
{
	if (key >= (1u << KeyBits)) return false;
	out.tangent = (key & 1) != 0;
	out.skinning = (key & 2) != 0;
	out.gpuScene = (key & 4) != 0;
	out.virtualTextureMask = uint8_t(key >> 3);
	return true;
}

void KMaterialFSPermutation::BuildDefines(KShaderDefines& out) const
{
	out.Set(KShaderDefine::TangentBinormalInput, tangent);
	out.Set(KShaderDefine::BlendWeightInput, skinning);
	out.SetVirtualTextureMask(virtualTextureMask);
	if (gpuScene) out.Enable(KShaderDefine::GPUScene);
}

const KMaterialPassDesc& GetMaterialPassDesc(KMaterialPass pass)
{
	using P = KMaterialPass;
	using D = KShaderDefine;
	static constexpr const char* baseVS = "shading/basepass.vert";
	static constexpr const char* baseFS = "shading/basepass.frag";
	static constexpr const char* transparent = "shading/translucent.frag";
	static constexpr const char* shadow = "shadow/cascaded/shadow.frag";
	static constexpr const char* generated = "material_generate_code.h";
	static constexpr KMaterialPassDesc passes[] =
	{
		{ P::Base, "basepass", baseVS, baseFS, D::BasePass },
		{ P::Pre, "prepass", baseVS, baseFS, D::PrePass },
		{ P::StaticShadow, "shadow", "shadow/cascaded/static_shadow.vert", shadow, D::ShadowPass },
		{ P::DynamicShadow, "dynamic_shadow", "shadow/cascaded/dynamic_shadow.vert", shadow, D::CascadedShadowPass },
		{ P::Feedback, "feedback", "virtualtexture/vt_basepass.vert", "virtualtexture/vt_basepass.frag", D::VirtualTextureFeedbackPass },
		{ P::Translucent, "translucent", baseVS, transparent, D::TransparentPass },
		{ P::Peel, "peel", baseVS, transparent, D::DepthPeelingTransparentPass },
		{ P::ABuffer, "abuffer", baseVS, transparent, D::DepthPeelingOutputToABuffer },
		{ P::Custom, "custom", generated, generated, D::Count },
		{ P::Screen, "screen", "postprocess/screenquad.vert", generated, D::KMatScreen },
		{ P::Count, "invalid", "", "", D::Count }
	};
	static_assert(sizeof(passes) / sizeof(*passes) == unsigned(P::Count) + 1, "Missing material pass");
	return passes[pass < P::Count ? unsigned(pass) : unsigned(P::Count)];
}

void KMaterialPassDesc::BuildDefines(KShaderDefines& out, bool vertex) const
{
	out.Enable(KShaderDefine::KMatRuntime);
	if (pass == KMaterialPass::Custom)
		out.Enable(vertex ? KShaderDefine::KMatVertex : KShaderDefine::KMatFragment);
	else
		out.Enable(define);
}

bool IsMaterialDrawSupported(const KMaterialDesc& desc, KMaterialPass pass, KDrawMode mode)
{
	using P = KMaterialPass;
	if (mode >= KDrawMode::Count) return false;
	const bool transparent = desc.blend >= KMaterialBlendMode::Translucent;
	if (desc.domain == KMaterialDomain::Custom)
		return pass == P::Custom && (mode == KDrawMode::Direct || (!transparent && mode == KDrawMode::Instanced));
	if (desc.domain != KMaterialDomain::Surface)
		return pass == P::Screen && mode == KDrawMode::Direct;
	if (transparent)
	{
		if (pass == P::Translucent) return mode == KDrawMode::Direct;
		return (pass == P::Peel || pass == P::ABuffer) && mode != KDrawMode::GPUScene;
	}
	switch (pass)
	{
	case P::Base: return true;
	case P::Pre: return mode != KDrawMode::GPUScene;
	case P::StaticShadow:
	case P::DynamicShadow: return desc.castShadow;
	case P::Feedback: return !desc.textures.empty() && mode != KDrawMode::GPUScene;
	default: return false;
	}
}

std::vector<KMaterialPass> GetMaterialPasses(const KMaterialDesc& desc)
{
	std::vector<KMaterialPass> passes;
	for (unsigned i = 0; i < unsigned(KMaterialPass::Count); ++i)
		if (IsMaterialDrawSupported(desc, KMaterialPass(i), KDrawMode::Direct))
			passes.push_back(KMaterialPass(i));
	return passes;
}

uint8_t GetMaterialTextureMask(const KMaterialDesc& desc)
{
	uint8_t mask = 0;
	for (const auto& slot : desc.textures)
		if (slot.slotIndex < KMaterialLang::MaxTextures)
			mask |= uint8_t(1u << slot.slotIndex);
	return mask;
}
