#include "KBase/Publish/Render/KShaderDefines.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iomanip>
#include <locale>
#include <sstream>

namespace
{
	using Id = KShaderDefine;
	enum class Policy { Bool, Flag, EmptyFlag, Int, UInt, Levels, Float, Index, CullMode };
	enum class Group { Independent, KMatStage, Pass, DOFPlane, Direction, Kernel, HitInfo, Cull };

	struct Desc
	{
		Id id;
		const char* name;
		Policy policy;
		Group group = Group::Independent;
	};

	// Keep legacy spellings, including TRANSRPANT, until the corresponding GLSL changes.
	constexpr Desc Definitions[] =
	{
		{ Id::TangentBinormalInput, "TANGENT_BINORMAL_INPUT", Policy::Bool },
		{ Id::BlendWeightInput, "BLEND_WEIGHT_INPUT", Policy::Bool },
		{ Id::UV2Input, "UV2_INPUT", Policy::Bool },
		{ Id::InstanceInput, "INSTANCE_INPUT", Policy::Bool },
		{ Id::GPUScene, "GPU_SCENE", Policy::Flag },
		{ Id::VirtualTextureInput, "VIRTUAL_TEXTURE_INPUT", Policy::Bool },
		{ Id::KMatRuntime, "KMAT_RUNTIME", Policy::Flag },
		{ Id::KMatVertex, "KMAT_VERTEX", Policy::Flag, Group::KMatStage },
		{ Id::KMatFragment, "KMAT_FRAGMENT", Policy::Flag, Group::KMatStage },
		{ Id::KMatScreen, "KMAT_SCREEN", Policy::Flag },
		{ Id::BasePass, "BASE_PASS", Policy::Flag, Group::Pass },
		{ Id::PrePass, "PRE_PASS", Policy::Flag, Group::Pass },
		{ Id::ShadowPass, "SHADOW_PASS", Policy::Flag, Group::Pass },
		{ Id::CascadedShadowPass, "CASCADED_SHADOW_PASS", Policy::Flag, Group::Pass },
		{ Id::TransparentPass, "TRANSRPANT_PASS", Policy::Flag, Group::Pass },
		{ Id::DepthPeelingTransparentPass, "DEPTH_PEELING_TRANSRPANT_PASS", Policy::Flag, Group::Pass },
		{ Id::DepthPeelingOutputToABuffer, "DEPTH_PEELING_OUTPUT_TO_ABUFFER", Policy::Flag, Group::Pass },
		{ Id::VirtualTextureFeedbackPass, "VIRTUAL_TEXTURE_FEEDBACK_PASS", Policy::Flag, Group::Pass },
		{ Id::VertexColorInput0, "VERTEX_COLOR_INPUT0", Policy::Bool },
		{ Id::VertexColorInput1, "VERTEX_COLOR_INPUT1", Policy::Bool },
		{ Id::VertexColorInput2, "VERTEX_COLOR_INPUT2", Policy::Bool },
		{ Id::VertexColorInput3, "VERTEX_COLOR_INPUT3", Policy::Bool },
		{ Id::VertexColorInput4, "VERTEX_COLOR_INPUT4", Policy::Bool },
		{ Id::VertexColorInput5, "VERTEX_COLOR_INPUT5", Policy::Bool },
		{ Id::HasVirtualMaterialTexture0, "HAS_VIRTUAL_MATERIAL_TEXTURE0", Policy::Bool },
		{ Id::HasVirtualMaterialTexture1, "HAS_VIRTUAL_MATERIAL_TEXTURE1", Policy::Bool },
		{ Id::HasVirtualMaterialTexture2, "HAS_VIRTUAL_MATERIAL_TEXTURE2", Policy::Bool },
		{ Id::HasVirtualMaterialTexture3, "HAS_VIRTUAL_MATERIAL_TEXTURE3", Policy::Bool },
		{ Id::HasVirtualMaterialTexture4, "HAS_VIRTUAL_MATERIAL_TEXTURE4", Policy::Bool },
		{ Id::HasVirtualMaterialTexture5, "HAS_VIRTUAL_MATERIAL_TEXTURE5", Policy::Bool },
		{ Id::HasVirtualMaterialTexture6, "HAS_VIRTUAL_MATERIAL_TEXTURE6", Policy::Bool },
		{ Id::HasVirtualMaterialTexture7, "HAS_VIRTUAL_MATERIAL_TEXTURE7", Policy::Bool },
		{ Id::DOFBracketed, "DOF_BRACKETED", Policy::Flag },
		{ Id::DOFNearTile, "DOF_NEAR_TILE", Policy::Flag, Group::DOFPlane },
		{ Id::DOFFar, "DOF_FAR", Policy::Flag, Group::DOFPlane },
		{ Id::UnderblendOpaque, "UNDERBLEND_OPAQUE", Policy::Flag },
		{ Id::HiZMin, "HIZ_MIN", Policy::Bool },
		{ Id::RTAOSingleSample, "RTAO_SINGLE_SAMPLE", Policy::Flag },
		{ Id::Horizontal, "HORIZONTAL", Policy::EmptyFlag, Group::Direction },
		{ Id::Vertical, "VERTICAL", Policy::EmptyFlag, Group::Direction },
		{ Id::GaussianKernel3x3, "GAUSSIAN_KERNEL_3X3", Policy::EmptyFlag, Group::Kernel },
		{ Id::GaussianKernel5x5, "GAUSSIAN_KERNEL_5X5", Policy::EmptyFlag, Group::Kernel },
		{ Id::GaussianKernel7x7, "GAUSSIAN_KERNEL_7X7", Policy::EmptyFlag, Group::Kernel },
		{ Id::ReflectionHitInfoR32UI, "REFLECTION_HIT_INFO_R32UI", Policy::Flag, Group::HitInfo },
		{ Id::ReflectionHitInfoRGBA16F, "REFLECTION_HIT_INFO_RGBA16F", Policy::Flag, Group::HitInfo },
		{ Id::SSRThickness, "SSR_THICKNESS", Policy::Float },
		{ Id::SSRHybridSteps, "SSR_HYBRID_STEPS", Policy::Int },
		{ Id::SSRScreenSteps, "SSR_SCREEN_STEPS", Policy::Int },
		{ Id::WriteVariance, "WRITE_VARIANCE", Policy::Bool },
		{ Id::ReflectionDiagnosticsOnly, "REFLECTION_DIAGNOSTICS_ONLY", Policy::Flag },
		{ Id::ReflectionScreenGIOnly, "REFLECTION_SCREEN_GI_ONLY", Policy::Flag },
		{ Id::DeferredWriteReflectionHistory, "DEFERRED_WRITE_REFLECTION_HISTORY", Policy::Flag },
		{ Id::TiledGroupX, "TILED_GROUP_X", Policy::Int },
		{ Id::TiledGroupY, "TILED_GROUP_Y", Policy::Int },
		{ Id::TiledEnableSubgroups, "TILED_ENABLE_SUBGROUPS", Policy::Flag },
		{ Id::SDFClipmapLevelCount, "SDF_CLIPMAP_LEVEL_COUNT", Policy::Levels },
		{ Id::SDFGIClipmapLevelCount, "SDFGI_CLIPMAP_LEVEL_COUNT", Policy::Levels },
		{ Id::SDFSeedSubgroup, "SDF_SEED_SUBGROUP", Policy::Bool },
		{ Id::SDFInjectResetOnly, "SDF_INJECT_RESET_ONLY", Policy::Bool },
		{ Id::SDFGIDefaultRays, "SDFGI_DEFAULT_RAYS", Policy::UInt },
		{ Id::SDFGIDefaultSteps, "SDFGI_DEFAULT_STEPS", Policy::UInt },
		{ Id::InstanceCullMode, "INSTANCE_CULL_MODE", Policy::CullMode },
		{ Id::PersistentCull, "PERSISTENT_CULL", Policy::EmptyFlag, Group::Cull },
		{ Id::NodeCull, "NODE_CULL", Policy::EmptyFlag, Group::Cull },
		{ Id::ClusterCull, "CLUSTER_CULL", Policy::EmptyFlag, Group::Cull },
		{ Id::GroupSize, "GROUP_SIZE", Policy::Int },
		{ Id::SqrtGroupSize, "SQRT_GROUP_SIZE", Policy::Int },
		{ Id::ReadFeedbackFromFramebuffer, "READ_FEEDBACK_FROM_FRAMEBUFFER", Policy::Flag },
		{ Id::ClipmapUnorm, "CLIPMAP_UNORM", Policy::Flag },
		{ Id::ClipmapScreen, "CLIPMAP_SCREEN", Policy::Flag },
		{ Id::SvoMip, "SVO_MIP", Policy::Index },
		{ Id::SvoScreen, "SVO_SCREEN", Policy::Flag },
		{ Id::SvoR8, "SVO_R8", Policy::Flag },
		{ Id::SvoRGBA16F, "SVO_RGBA16F", Policy::Flag },
		{ Id::SvoSlice, "SVO_SLICE", Policy::Index },
	};

	constexpr bool CheckIds()
	{
		for (size_t i = 0; i < sizeof(Definitions) / sizeof(Desc); ++i)
			if (size_t(Definitions[i].id) != i) return false;
		return true;
	}
	static_assert(sizeof(Definitions) / sizeof(Desc) == size_t(Id::Count), "Missing shader define");
	static_assert(CheckIds(), "Shader define table must follow KShaderDefine order");

	const Desc* Find(Id id)
	{
		return id < Id::Count ? &Definitions[size_t(id)] : nullptr;
	}

	bool IsBinding(const char* name)
	{
		if (!name) return false;
		for (const char* prefix : { "BINDING_", "GPUSCENE_BINDING_", "VIRTUAL_TEXTURE_BINDING_" })
		{
			const size_t length = std::strlen(prefix);
			if (std::strncmp(name, prefix, length) != 0) continue;
			const char* suffix = name + length;
			return *suffix && !suffix[std::strspn(suffix, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_")];
		}
		return false;
	}
}

const char* KShaderDefineName(KShaderDefine id)
{
	const Desc* desc = Find(id);
	return desc ? desc->name : nullptr;
}

void KShaderDefines::Clear()
{
	m_Values.clear();
	m_Bindings.clear();
	m_Error.clear();
}

bool KShaderDefines::Fail(Id id, const char* reason)
{
	if (m_Error.empty())
	{
		const char* name = KShaderDefineName(id);
		m_Error = std::string(name ? name : "shader define") + ": " + reason;
	}
	return false;
}

bool KShaderDefines::Add(Id id, const std::string& text, bool emit)
{
	if (!IsValid()) return false;
	const Group group = Definitions[size_t(id)].group;
	for (const auto& previous : m_Values)
	{
		if (previous.id == id)
			return (previous.emit == emit && previous.text == text) || Fail(id, "conflicting definition");
		if (emit && previous.emit && group != Group::Independent && group == Definitions[size_t(previous.id)].group)
			return Fail(id, "mutually exclusive definitions");
	}
	// Canonical ID order keeps equivalent environments independent of caller order.
	auto pos = std::lower_bound(m_Values.begin(), m_Values.end(), id,
		[](const Value& item, Id key) { return item.id < key; });
	m_Values.insert(pos, Value{ id, text, emit });
	return true;
}

bool KShaderDefines::Set(Id id, bool value)
{
	const Desc* desc = Find(id);
	if (!desc) return Fail(id, "invalid ID");
	switch (desc->policy)
	{
	case Policy::Bool: return Add(id, value ? "1" : "0");
	case Policy::Flag: return Add(id, "1", value);
	case Policy::EmptyFlag: return Add(id, "", value);
	default: return Fail(id, "does not take a boolean");
	}
}

bool KShaderDefines::Set(Id id, int value)
{
	if (value < 0) return Fail(id, "negative integer");
	return Set(id, uint32_t(value));
}

bool KShaderDefines::Set(Id id, uint32_t value)
{
	const Desc* desc = Find(id);
	if (!desc) return Fail(id, "invalid ID");
	if (!value && desc->policy != Policy::Index) return Fail(id, "expected positive integer");
	switch (desc->policy)
	{
	case Policy::Levels:
		if (value > 8) return Fail(id, "clipmap level count outside 1..8");
		return Add(id, std::to_string(value));
	case Policy::Index:
	case Policy::Int:
		if (value > INT32_MAX) return Fail(id, "signed integer overflow");
		return Add(id, std::to_string(value));
	case Policy::UInt:
		return Add(id, std::to_string(value) + "u");
	default: return Fail(id, "does not take an integer");
	}
}

bool KShaderDefines::Set(Id id, float value)
{
	const Desc* desc = Find(id);
	if (!desc || desc->policy != Policy::Float) return Fail(id, "does not take a float");
	if (!std::isfinite(value)) return Fail(id, "non-finite float");
	// SSR previously used std::to_string. Preserve six fractional digits even under a non-C locale.
	std::ostringstream stream;
	stream.imbue(std::locale::classic());
	stream << std::fixed << std::setprecision(6) << value;
	return Add(id, stream.str());
}

bool KShaderDefines::SetInstanceCull(KShaderInstanceCull mode)
{
	switch (mode)
	{
	case KShaderInstanceCull::Disabled: return Add(Id::InstanceCullMode, "INSTANCE_CULL_NONE");
	case KShaderInstanceCull::Main: return Add(Id::InstanceCullMode, "INSTANCE_CULL_MAIN");
	case KShaderInstanceCull::Post: return Add(Id::InstanceCullMode, "INSTANCE_CULL_POST");
	default: return Fail(Id::InstanceCullMode, "unknown culling mode");
	}
}

bool KShaderDefines::SetVertexColorMask(uint32_t mask)
{
	static_assert(int(Id::VertexColorInput5) - int(Id::VertexColorInput0) == 5, "Non-contiguous color inputs");
	if (mask >= 64) return Fail(Id::VertexColorInput0, "expected six-bit vertex color mask");
	for (uint32_t i = 0; i < 6; ++i)
		if (!Set(Id(uint32_t(Id::VertexColorInput0) + i), (mask & (1u << i)) != 0)) return false;
	return true;
}

bool KShaderDefines::SetVirtualTextureMask(uint32_t mask)
{
	static_assert(int(Id::HasVirtualMaterialTexture7) - int(Id::HasVirtualMaterialTexture0) == 7, "Non-contiguous VT slots");
	if (mask >= 256) return Fail(Id::VirtualTextureInput, "expected eight-bit VT mask");
	for (uint32_t i = 0; i < 8; ++i)
		if (!Set(Id(uint32_t(Id::HasVirtualMaterialTexture0) + i), (mask & (1u << i)) != 0)) return false;
	return Set(Id::VirtualTextureInput, mask != 0);
}

bool KShaderDefines::SetBinding(const char* name, uint32_t value)
{
	if (!IsValid()) return false;
	if (!IsBinding(name)) return Fail(Id::Count, "invalid generated binding name");
	auto pos = std::lower_bound(m_Bindings.begin(), m_Bindings.end(), name,
		[](const MacroPair& item, const char* key) { return std::get<0>(item) < key; });
	if (pos != m_Bindings.end() && std::get<0>(*pos) == name)
		return std::get<1>(*pos) == std::to_string(value) || Fail(Id::Count, "conflicting binding");
	m_Bindings.emplace(pos, name, std::to_string(value));
	return true;
}

bool KShaderDefines::AppendTo(std::vector<MacroPair>& out, std::string* error) const
{
	if (error) *error = m_Error;
	if (!IsValid()) return false;

	const size_t inherited = out.size();
	out.reserve(inherited + m_Values.size() + m_Bindings.size());
	auto append = [&](const char* name, const std::string& text, bool emit, Group group)
	{
		for (size_t i = 0; i < inherited; ++i)
		{
			const auto& oldName = std::get<0>(out[i]);
			if (oldName == name)
			{
				if (emit && std::get<1>(out[i]) == text) return true;
				if (error) *error = oldName + ": conflicting inherited definition";
				return false;
			}
			if (emit && group != Group::Independent)
			{
				for (const auto& desc : Definitions)
				{
					if (desc.group != group || oldName != desc.name) continue;
					if (error) *error = oldName + " excludes " + name;
					return false;
				}
			}
		}
		if (emit) out.emplace_back(name, text);
		return true;
	};
	for (const Value& item : m_Values)
	{
		const auto& desc = Definitions[size_t(item.id)];
		if (!append(desc.name, item.text, item.emit, desc.group)) return false;
	}
	for (const MacroPair& pair : m_Bindings)
		if (!append(std::get<0>(pair).c_str(), std::get<1>(pair), true, Group::Independent)) return false;
	return true;
}
