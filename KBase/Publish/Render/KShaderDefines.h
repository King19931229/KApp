#pragma once
#include <cstdint>
#include <string>
#include <tuple>
#include <vector>

// The table in KShaderDefines.cpp owns every GLSL spelling and value policy.
enum class KShaderDefine : uint16_t
{
	TangentBinormalInput,
	BlendWeightInput,
	UV2Input,
	InstanceInput,
	GPUScene,
	VirtualTextureInput,
	KMatRuntime,
	KMatVertex,
	KMatFragment,
	KMatScreen,
	BasePass,
	PrePass,
	ShadowPass,
	CascadedShadowPass,
	TransparentPass,
	DepthPeelingTransparentPass,
	DepthPeelingOutputToABuffer,
	VirtualTextureFeedbackPass,
	VertexColorInput0,
	VertexColorInput1,
	VertexColorInput2,
	VertexColorInput3,
	VertexColorInput4,
	VertexColorInput5,
	HasVirtualMaterialTexture0,
	HasVirtualMaterialTexture1,
	HasVirtualMaterialTexture2,
	HasVirtualMaterialTexture3,
	HasVirtualMaterialTexture4,
	HasVirtualMaterialTexture5,
	HasVirtualMaterialTexture6,
	HasVirtualMaterialTexture7,
	DOFBracketed,
	DOFNearTile,
	DOFFar,
	UnderblendOpaque,
	HiZMin,
	RTAOSingleSample,
	Horizontal,
	Vertical,
	GaussianKernel3x3,
	GaussianKernel5x5,
	GaussianKernel7x7,
	ReflectionHitInfoR32UI,
	ReflectionHitInfoRGBA16F,
	SSRThickness,
	SSRHybridSteps,
	SSRScreenSteps,
	WriteVariance,
	ReflectionDiagnosticsOnly,
	ReflectionScreenGIOnly,
	DeferredWriteReflectionHistory,
	TiledGroupX,
	TiledGroupY,
	TiledEnableSubgroups,
	SDFClipmapLevelCount,
	SDFGIClipmapLevelCount,
	SDFSeedSubgroup,
	SDFInjectResetOnly,
	SDFGIDefaultRays,
	SDFGIDefaultSteps,
	InstanceCullMode,
	PersistentCull,
	NodeCull,
	ClusterCull,
	GroupSize,
	SqrtGroupSize,
	ReadFeedbackFromFramebuffer,
	// Readback shader fixtures.
	ClipmapUnorm,
	ClipmapScreen,
	SvoMip,
	SvoScreen,
	SvoR8,
	SvoRGBA16F,
	SvoSlice,
	Count
};

enum class KShaderInstanceCull : uint8_t { Disabled, Main, Post };

const char* KShaderDefineName(KShaderDefine id);

class KShaderDefines
{
public:
	using MacroPair = std::tuple<std::string, std::string>;

	bool Enable(KShaderDefine id) { return Set(id, true); }
	bool Set(KShaderDefine id, bool value);
	bool Set(KShaderDefine id, int value);
	bool Set(KShaderDefine id, uint32_t value);
	bool Set(KShaderDefine id, float value);
	bool SetInstanceCull(KShaderInstanceCull mode);
	bool SetVertexColorMask(uint32_t mask);
	bool SetVirtualTextureMask(uint32_t mask);

	// Generated binding tables are the only source of dynamic macro identifiers.
	bool SetBinding(const char* name, uint32_t value);

	// An invalid write poisons the whole environment until Clear, even in Release.
	bool IsValid() const { return m_Error.empty(); }
	bool Empty() const { return m_Values.empty() && m_Bindings.empty(); }
	void Clear();
	bool AppendTo(std::vector<MacroPair>& out, std::string* error = nullptr) const;

private:
	struct Value
	{
		KShaderDefine id;
		std::string text;
		bool emit;
	};

	bool Fail(KShaderDefine id, const char* reason);
	bool Add(KShaderDefine id, const std::string& text, bool emit = true);

	std::vector<Value> m_Values;
	std::vector<MacroPair> m_Bindings;
	std::string m_Error;
};
