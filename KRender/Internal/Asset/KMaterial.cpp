#include "KMaterial.h"
#include "Material/KMaterialParameter.h"
#include "Material/KMaterialTextureBinding.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/KRenderThread.h"
#include "KMeshSidecarUtil.h"
#undef CM_NONE // Windows spooler macro
#include "KBase/Interface/IKFileSystem.h"
#include "KBase/Interface/IKLog.h"
#include "KBase/Publish/KStringUtil.h"

KMaterial::KMaterial()
	: m_ShadingMode(MSM_OPAQUE), m_DoubleSide(false)
{
	m_TextureBinding = IKMaterialTextureBindingPtr(KNEW KMaterialTextureBinding());
}

KMaterial::~KMaterial()
{
}

namespace
{
	KMaterialVSPermutation VertexPermutation(const VertexFormat* formats, uint32_t count, KDrawMode mode)
	{
		KMaterialVSPermutation vs;
		if (!formats || count == 0 || count > VF_COUNT)
		{
			vs.drawMode = KDrawMode::Count;
			return vs;
		}
		vs.drawMode = mode;
		for (uint32_t i = 0; i < count; ++i)
		{
			const auto format = formats[i];
			if (format == VF_TANGENT_BINORMAL) vs.tangent = true;
			else if (format == VF_BLEND_WEIGHTS_INDICES) vs.skinning = true;
			else if (format == VF_UV2) vs.uv2 = true;
			else if (format >= VF_COLOR0 && format <= VF_COLOR5)
				vs.vertexColorMask |= uint8_t(1u << (format - VF_COLOR0));
			else if (uint32_t(format) >= VF_COUNT)
			{
				vs.drawMode = KDrawMode::Count;
				break;
			}
		}
		return vs;
	}

	IKShaderPtr FragmentShader(KShaderMap& map, const VertexFormat* formats, uint32_t count, KDrawMode mode, uint8_t mask)
	{
		const auto vs = VertexPermutation(formats, count, mode);
		return vs.IsValid() ? map.GetFS(MakeMaterialFS(vs, mask)) : nullptr;
	}
}

IKShaderPtr KMaterial::GetVSShader(const VertexFormat* formats, uint32_t count)
{
	return m_Template->passes.main.GetVS(VertexPermutation(formats, count, KDrawMode::Direct), m_TextureBinding->GetVirtualTextureMask());
}

IKShaderPtr KMaterial::GetVSInstanceShader(const VertexFormat* formats, uint32_t count)
{
	return m_Template->passes.main.GetVS(VertexPermutation(formats, count, KDrawMode::Instanced), m_TextureBinding->GetVirtualTextureMask());
}

IKShaderPtr KMaterial::GetVSGPUSceneShader(const VertexFormat* formats, uint32_t count)
{
	return m_Template->passes.main.GetVS(VertexPermutation(formats, count, KDrawMode::GPUScene), m_TextureBinding->GetVirtualTextureMask());
}

IKShaderPtr KMaterial::GetVSGPUSceneCSMShader(const VertexFormat* formats, uint32_t count, bool staticCSM)
{
	auto& pass = staticCSM ? m_Template->passes.staticCSM : m_Template->passes.dynamicCSM;
	return pass.GetVS(VertexPermutation(formats, count, KDrawMode::GPUScene), m_TextureBinding->GetVirtualTextureMask());
}

IKShaderPtr KMaterial::GetFSGPUSceneCSMShader(const VertexFormat* formats, uint32_t count, bool staticCSM)
{
	auto& pass = staticCSM ? m_Template->passes.staticCSM : m_Template->passes.dynamicCSM;
	return FragmentShader(pass, formats, count, KDrawMode::GPUScene, m_TextureBinding->GetVirtualTextureMask());
}

IKShaderPtr KMaterial::GetVSVirtualFeedbackShader(const VertexFormat* formats, uint32_t count)
{
	return m_Template->passes.feedback.GetVS(VertexPermutation(formats, count, KDrawMode::Direct), m_TextureBinding->GetVirtualTextureMask());
}

IKShaderPtr KMaterial::GetVSInstanceVirtualFeedbackShader(const VertexFormat* formats, uint32_t count)
{
	return m_Template->passes.feedback.GetVS(VertexPermutation(formats, count, KDrawMode::Instanced), m_TextureBinding->GetVirtualTextureMask());
}

IKShaderPtr KMaterial::GetFSGPUSceneShader(const VertexFormat* formats, uint32_t count)
{
	return FragmentShader(m_Template->passes.main, formats, count, KDrawMode::GPUScene, m_TextureBinding->GetVirtualTextureMask());
}

IKShaderPtr KMaterial::GetFSShader(const VertexFormat* formats, uint32_t count)
{
	return FragmentShader(m_Template->passes.main, formats, count, KDrawMode::Direct, m_TextureBinding->GetVirtualTextureMask());
}

IKShaderPtr KMaterial::GetFSVirtualFeedbackShader(const VertexFormat* formats, uint32_t count)
{
	return FragmentShader(m_Template->passes.feedback, formats, count, KDrawMode::Direct, m_TextureBinding->GetVirtualTextureMask());
}

bool KMaterial::IsShaderLoaded(const VertexFormat* formats, uint32_t count)
{
	const auto vs = VertexPermutation(formats, count, KDrawMode::Direct);
	return vs.IsValid() && m_Template->passes.main.IsPermutationLoaded(vs, m_TextureBinding->GetVirtualTextureMask());
}

const IKMaterialTextureBindingPtr KMaterial::GetTextureBinding()
{
	return m_TextureBinding;
}

const IKMaterialParameterPtr KMaterial::GetParameter()
{
	return m_Block;
}

const KShaderInformation::Constant* KMaterial::GetShadingInfo()
{
	return m_Block ? &m_ConstantInfo : nullptr;
}

std::shared_ptr<const KMaterialCompileArtifact> KMaterial::GetShaderArtifact() const
{
	return m_Template ? std::shared_ptr<const KMaterialCompileArtifact>(m_Template, &m_Template->artifact) : nullptr;
}

bool KMaterial::PrewarmMeshShaders(const VertexFormat* formats, uint32_t count)
{
	// Queue the actual CPU mesh passes together before the first pipeline waits.
	// GPUScene selects its own paths when registering an eligible submesh.
	auto& passes = m_Template->passes;
	if (!passes.main.IsAsync()) return true;
	auto vs = VertexPermutation(formats, count, KDrawMode::Direct);
	if (!vs.IsValid()) return false;
	const uint8_t mask = m_TextureBinding->GetVirtualTextureMask();
	auto warm = [&](KShaderMap& map, bool instanced)
	{
		if (!map.IsInit()) return true;
		vs.drawMode = KDrawMode::Direct;
		if (!map.GetVS(vs, mask) || !map.GetFS(MakeMaterialFS(vs, mask))) return false;
		vs.drawMode = KDrawMode::Instanced;
		return !instanced || !!map.GetVS(vs, mask);
	};
	if (!warm(passes.main, m_ShadingMode == MSM_OPAQUE)) return false;
	if (m_ShadingMode == MSM_OPAQUE)
		return warm(passes.staticCSM, true) && warm(passes.dynamicCSM, true) && warm(passes.feedback, true);
	return warm(passes.peel, true) && warm(passes.aBuffer, true);
}

IKPipelinePtr KMaterial::CreatePipelineInternal(const PipelineCreateContext& context, const VertexFormat* formats, uint32_t count, IKShaderPtr vertexShader, IKShaderPtr fragmentShader)
{
	if (!vertexShader || !fragmentShader) return nullptr;
	const bool vertexReady = vertexShader->WaitForShaderModule();
	const bool fragmentReady = fragmentShader->WaitForShaderModule();
	if (!vertexReady || !fragmentReady) return nullptr;

	if (GetParameter())
	{
		IKPipelinePtr pipeline = nullptr;
		if (!KRenderGlobal::RenderDevice->CreatePipeline(pipeline, context.bindingMode)) return nullptr;
		pipeline->SetVertexBinding(formats, count);
		pipeline->SetShader(ST_VERTEX, vertexShader);
		pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		pipeline->SetShader(ST_FRAGMENT, fragmentShader);

		if (m_ShadingMode == MSM_OPAQUE)
		{
			pipeline->SetBlendEnable(false);
			pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);
		}
		else
		{
			if (context.depthPeeling == DepthPeelingMode::DEFAULT)
			{
				pipeline->SetBlendEnable(false);
				pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);
			}
			else if (context.depthPeeling == DepthPeelingMode::ABUFFER)
			{
				pipeline->SetBlendEnable(false);
				pipeline->SetColorWrite(false, false, false, false);
				pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, false, true);
			}
			else
			{
				pipeline->SetBlendEnable(true);
				pipeline->SetColorBlend(BF_SRC_ALPHA, m_Block && m_Template->desc.blend == KMaterialBlendMode::Additive ? BF_ONE : BF_ONE_MINUS_SRC_ALPHA, BO_ADD);
				pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, false, true);
			}
		}

		if (m_DoubleSide)
		{
			pipeline->SetCullMode(CM_NONE);
		}
		else
		{
			pipeline->SetCullMode(CM_BACK);
		}

		pipeline->SetFrontFace(context.frontFace);
		pipeline->SetPolygonMode(PM_FILL);

		pipeline->SetColorWrite(true, true, true, true);

		pipeline->SetDepthBiasEnable(context.depthBiasEnable);

		const KShaderInformation& vsInfo = vertexShader->GetInformation();
		const KShaderInformation& fsInfo = fragmentShader->GetInformation();

		uint32_t bindingFlags[CBT_STATIC_COUNT] = { 0 };

		for (const KShaderInformation::Constant& constant : vsInfo.constants)
		{
			if (constant.bindingIndex >= CBT_STATIC_BEGIN && constant.bindingIndex <= CBT_STATIC_END)
			{
				bindingFlags[constant.bindingIndex - CBT_STATIC_BEGIN] |= ST_VERTEX;
			}
		}

		for (const KShaderInformation::Constant& constant : fsInfo.constants)
		{
			if (constant.bindingIndex >= CBT_STATIC_BEGIN && constant.bindingIndex <= CBT_STATIC_END)
			{
				bindingFlags[constant.bindingIndex - CBT_STATIC_BEGIN] |= ST_FRAGMENT;
			}
		}

		for (uint32_t i = 0; i < CBT_STATIC_COUNT; ++i)
		{
			if (bindingFlags[i])
			{
				ConstantBufferType bufferType = (ConstantBufferType)(CBT_STATIC_BEGIN + i);
				IKUniformBufferPtr staticConstantBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(bufferType);
				pipeline->SetConstantBuffer(bufferType, bindingFlags[i], staticConstantBuffer);
			}
		}

		if (KRenderGlobal::LightManager.IsInitialized())
		{
			uint32_t lightSSBOFlags[4] = { 0, 0, 0, 0 };
			constexpr uint16_t lightBindings[4] = {
				SBT_LIGHT_DATA,
				SBT_SHADOW_ATLAS_DATA,
				SBT_CLUSTER_LIGHT_GRID,
				SBT_CLUSTER_LIGHT_INDICES
			};
			auto AccumulateSSBO = [&](const std::vector<KShaderInformation::Storage>& storages, ShaderType stage)
			{
				for (const KShaderInformation::Storage& storage : storages)
				{
					for (uint32_t i = 0; i < 4; ++i)
					{
						if (storage.bindingIndex == lightBindings[i])
						{
							lightSSBOFlags[i] |= stage;
						}
					}
				}
			};
			AccumulateSSBO(vsInfo.storageBuffers, ST_VERTEX);
			AccumulateSSBO(fsInfo.storageBuffers, ST_FRAGMENT);
			for (uint32_t i = 0; i < 4; ++i)
			{
				if (lightSSBOFlags[i])
				{
					if (IKStorageBufferPtr ssbo = KRenderGlobal::LightManager.GetGlobalStorageBuffer(lightBindings[i]))
					{
						pipeline->SetStorageBuffer(lightBindings[i], lightSSBOFlags[i], ssbo);
					}
				}
			}
		}

		return pipeline;
	}

	return nullptr;
}

IKPipelinePtr KMaterial::CreatePipelineImpl(KShaderMap& shaderMap, const PipelineCreateContext& context, const VertexFormat* formats, uint32_t count)
{
	const auto vs = VertexPermutation(formats, count, KDrawMode::Direct);
	if (!vs.IsValid()) return nullptr;
	const uint8_t mask = m_TextureBinding->GetVirtualTextureMask();
	IKShaderPtr vsShader = shaderMap.GetVS(vs, mask);
	IKShaderPtr fsShader = shaderMap.GetFS(MakeMaterialFS(vs, mask));
	if (vsShader && fsShader)
	{
		return CreatePipelineInternal(context, formats, count, vsShader, fsShader);
	}
	return nullptr;
}

IKPipelinePtr KMaterial::CreateInstancePipelineImpl(KShaderMap& shaderMap, const PipelineCreateContext& context, const VertexFormat* formats, uint32_t count)
{
	const auto vs = VertexPermutation(formats, count, KDrawMode::Instanced);
	if (!vs.IsValid()) return nullptr;
	const uint8_t mask = m_TextureBinding->GetVirtualTextureMask();
	std::vector<VertexFormat> instanceFormats;
	instanceFormats.reserve(count + 1);
	for (size_t i = 0; i < count; ++i)
	{
		instanceFormats.push_back(formats[i]);
	}
	instanceFormats.push_back(VF_INSTANCE);

	IKShaderPtr vsInstanceShader = shaderMap.GetVS(vs, mask);
	IKShaderPtr fsShader = shaderMap.GetFS(MakeMaterialFS(vs, mask));
	if (vsInstanceShader && fsShader)
	{
		return CreatePipelineInternal(context, instanceFormats.data(), static_cast<uint32_t>(instanceFormats.size()), vsInstanceShader, fsShader);
	}
	return nullptr;
}

IKPipelinePtr KMaterial::CreatePipeline(const VertexFormat* formats, uint32_t count)
{
	return CreatePipelineImpl(m_Template->passes.main, {}, formats, count);
}

IKPipelinePtr KMaterial::CreateInstancePipeline(const VertexFormat* formats, uint32_t count)
{
	return CreateInstancePipelineImpl(m_Template->passes.main, {}, formats, count);
}

IKPipelinePtr KMaterial::CreatePrePassPipeline(const VertexFormat* formats, uint32_t count)
{
	return CreatePipelineImpl(m_Template->passes.prePass, {}, formats, count);
}

IKPipelinePtr KMaterial::CreatePrePassInstancePipeline(const VertexFormat* formats, uint32_t count)
{
	return CreateInstancePipelineImpl(m_Template->passes.prePass, {}, formats, count);
}

IKPipelinePtr KMaterial::CreateDepthPeelingPipeline(const VertexFormat* formats, uint32_t count)
{
	PipelineCreateContext context;
	context.depthPeeling = DepthPeelingMode::DEFAULT;
	return CreatePipelineImpl(m_Template->passes.peel, context, formats, count);
}

IKPipelinePtr KMaterial::CreateDepthPeelingInstancePipeline(const VertexFormat* formats, uint32_t count)
{
	PipelineCreateContext context;
	context.depthPeeling = DepthPeelingMode::DEFAULT;
	return CreateInstancePipelineImpl(m_Template->passes.peel, context, formats, count);
}

IKPipelinePtr KMaterial::CreateABufferDepthPeelingPipeline(const VertexFormat* formats, uint32_t count)
{
	PipelineCreateContext context;
	context.depthPeeling = DepthPeelingMode::ABUFFER;
	return CreatePipelineImpl(m_Template->passes.aBuffer, context, formats, count);
}

IKPipelinePtr KMaterial::CreateABufferDepthPeelingInstancePipeline(const VertexFormat* formats, uint32_t count)
{
	PipelineCreateContext context;
	context.depthPeeling = DepthPeelingMode::ABUFFER;
	return CreateInstancePipelineImpl(m_Template->passes.aBuffer, context, formats, count);
}

IKPipelinePtr KMaterial::CreateCSMPipeline(const VertexFormat* formats, uint32_t count, bool staticCSM)
{
	if (m_ShadingMode == MSM_OPAQUE && m_Template->passes.staticCSM.IsInit())
	{
		PipelineCreateContext context;
		context.bindingMode = KPipelineBindingMode::DescriptorBuffer;
		context.depthBiasEnable = true;
		context.frontFace = FF_CLOCKWISE;
		return CreatePipelineImpl(staticCSM ? m_Template->passes.staticCSM : m_Template->passes.dynamicCSM, context, formats, count);
	}
	return nullptr;
}

IKPipelinePtr KMaterial::CreateCSMInstancePipeline(const VertexFormat* formats, uint32_t count, bool staticCSM)
{
	if (m_ShadingMode == MSM_OPAQUE && m_Template->passes.staticCSM.IsInit())
	{
		PipelineCreateContext context;
		context.bindingMode = KPipelineBindingMode::DescriptorBuffer;
		context.depthBiasEnable = true;
		context.frontFace = FF_CLOCKWISE;
		return CreateInstancePipelineImpl(staticCSM ? m_Template->passes.staticCSM : m_Template->passes.dynamicCSM, context, formats, count);
	}
	return nullptr;
}

bool KMaterial::InitFromFile(const std::string& path, bool async)
{
	UnInit();
	if (!KStringUtil::EndsWith(path, ".kmat")) return false;
	m_Path = path;
	return LoadMaterial(path, false, async);
}

namespace
{
	bool ReportErrors(const KMaterialLang::Diagnostics& errors)
	{
		for (const auto& error : errors)
			KG_LOGE(LM_RENDER, "%s(%u,%u) %s %s %s", error.file.c_str(), error.line, error.column,
				error.code.c_str(), error.message.c_str(), error.hint.c_str());
		return false;
	}

	bool SameTexture(const KMaterialTextureOverride& a, const KMaterialTextureOverride& b)
	{
		return a.slotName == b.slotName && a.path == b.path && a.virtualTileNum == b.virtualTileNum &&
			a.sampler.minFilter == b.sampler.minFilter && a.sampler.magFilter == b.sampler.magFilter &&
			a.sampler.addressModeU == b.sampler.addressModeU && a.sampler.addressModeV == b.sampler.addressModeV &&
			a.sampler.addressModeW == b.sampler.addressModeW;
	}
}

bool KMaterial::LoadMaterial(const std::string& path, bool reload, bool async)
{
	auto sources = MaterialSources();
	std::string text;
	if (!sources.resource(path, text))
	{
		KG_LOGE(LM_RENDER, "%s E_FILE Cannot open material", path.c_str());
		return false;
	}
	KMaterialInstanceDesc instance;
	KMaterialLang::Diagnostics errors;
	if (!KMaterialLang::Parse(path, text, sources, instance, errors)) return ReportErrors(errors);
	return ApplyInstance(instance, reload, async);
}

bool KMaterial::InitFromImportAssetMaterial(const KMeshRawData::Material& input, bool async)
{
	UnInit();
	KMaterialInstanceDesc instance;
	KMaterialLang::Diagnostics errors;
	if (!KRenderGlobal::MaterialManager.ConvertMesh(input, instance, errors)) return ReportErrors(errors);
	return ApplyInstance(instance, false, async);
}

bool KMaterial::ApplyInstance(const KMaterialInstanceDesc& instance, bool reload, bool async)
{
	const auto& desc = instance.resolvedTemplate;
	// A screen pass and a mesh have incompatible inputs. Retain the valid graph on an invalid edit.
	if (reload && ((desc.domain > KMaterialDomain::Custom) != (m_Template->desc.domain > KMaterialDomain::Custom)))
	{
		KG_LOGE(LM_RENDER, "%s E_DOMAIN Reload cannot change the pass between mesh and screen", m_Path.c_str());
		return false;
	}
	if (desc.paramBlockSize > UINT16_MAX) return false;
	auto next = KRenderGlobal::MaterialManager.AcquireTemplate(desc, !reload && async && KRenderGlobal::EnableAsyncShaderCompile, reload);
	if (!next)
	{
		KG_LOGE(LM_RENDER, "%s E_GLSL_COMPILE Could not build material template", desc.sourcePath.c_str());
		return false;
	}
	const bool pipelineChanged = !m_Template || (reload && m_Template->passes.HasFailures()) || m_Template->desc.domain != desc.domain ||
		m_Template->desc.blend != desc.blend || m_Template->desc.castShadow != desc.castShadow ||
		m_Template->desc.twoSided != desc.twoSided || m_Template->artifact.code != next->artifact.code ||
		m_Template->artifact.vertexCode != next->artifact.vertexCode;
	auto sameSlot = [](const KMaterialTextureSlotDesc& a, const KMaterialTextureSlotDesc& b)
	{
		return a.name == b.name && a.slotIndex == b.slotIndex && a.defaultTex == b.defaultTex && a.srgb == b.srgb &&
			a.normalEncoding == b.normalEncoding;
	};
	const bool texturesChanged = !m_Template || m_Template->desc.textures.size() != desc.textures.size() ||
		!std::equal(desc.textures.begin(), desc.textures.end(), m_Template->desc.textures.begin(), sameSlot) ||
		m_Overrides.size() != instance.textureOverrides.size() ||
		!std::equal(m_Overrides.begin(), m_Overrides.end(), instance.textureOverrides.begin(), SameTexture);
	const bool parametersChanged = !m_Block || !m_Block->MatchesInitial(instance.initialParamBytes) ||
		m_Template->desc.params.size() != desc.params.size() ||
		!std::equal(desc.params.begin(), desc.params.end(), m_Template->desc.params.begin(), [](const auto& a, const auto& b)
		{
			return a.name == b.name && a.type == b.type && a.offset == b.offset;
		});
	if (reload && next == m_Template && !parametersChanged && !texturesChanged) return true;
	auto block = m_Block;
	if (parametersChanged)
	{
		block = std::make_shared<KMaterialParameterBlock>();
		if (!block->Init(instance, m_Block.get())) return false;
	}
	auto binding = m_TextureBinding;
	if (texturesChanged)
	{
		auto slots = std::make_shared<KMaterialTextureBinding>();
		slots->SetDefaults(desc);
		binding = slots;
		for (const auto& texture : instance.textureOverrides)
		{
			auto it = std::find_if(desc.textures.begin(), desc.textures.end(), [&](const auto& s) { return s.name == texture.slotName; });
			if (it == desc.textures.end()) continue;
			uint8_t slot = it->slotIndex;
			bool loaded = texture.virtualTileNum ? binding->SetTextureVirtual(slot, texture.path, texture.virtualTileNum, texture.sampler) :
				texture.embeddedCodec ? binding->SetTexture(slot, texture.path, *texture.embeddedCodec, texture.sampler) :
				binding->SetTexture(slot, texture.path, texture.sampler);
			if (!loaded && reload)
			{
				binding->Clear();
				return false;
			}
		}
	}

	if (reload)
	{
		const bool vtChanged = binding->GetVirtualTextureMask() != m_TextureBinding->GetVirtualTextureMask();
		if ((next != m_Template || vtChanged) &&
			!next->passes.ValidateReplacement(m_Template->passes, binding->GetVirtualTextureMask()))
		{
			if (texturesChanged) binding->Clear();
			KG_LOGE(LM_RENDER, "%s E_GLSL_COMPILE Rejected material edit, retaining previous shaders", m_Path.c_str());
			return false;
		}
		if (pipelineChanged || texturesChanged) FLUSH_PENDING_RENDER_JOB();
		KRenderGlobal::MaterialManager.PublishTemplate(next);
	}
	if (parametersChanged) m_ParamRevision = GetParamRevision() + 1;
	if (texturesChanged) m_PipelineRevision = GetPipelineRevision();
	if (pipelineChanged) ++m_PipelineRevision;
	if (texturesChanged)
	{
		// The new binding has its own local generation, including virtual slot edits.
		m_TextureRevision = GetTextureRevision() + 1;
		if (!pipelineChanged && m_TextureBinding->GetVirtualRevision()) ++m_PipelineRevision;
		m_TextureBinding->Clear();
		m_TextureBinding = binding;
		m_Overrides = instance.textureOverrides;
		for (auto& texture : m_Overrides) texture.embeddedCodec = nullptr;
	}
	m_Template = next;
	m_MaterialGeneratedCodeReader = [next]() { return next->artifact.code; };
	m_Block = block;
	m_ImportedPBR = instance.isShadowCacheable;
	m_SpecGloss = desc.mainStage.content == "material/pbr_spec_gloss_surface.glsl";
	m_DoubleSide = desc.twoSided;
	m_ShadingMode = desc.blend >= KMaterialBlendMode::Translucent ? MSM_TRANSRPANT : MSM_OPAQUE;
	m_ConstantInfo = {};
	m_ConstantInfo.bindingIndex = SHADER_BINDING_SHADING;
	m_ConstantInfo.size = desc.domain == KMaterialDomain::Custom && desc.params.empty() && desc.textures.empty() ? 0 : uint16_t(desc.paramBlockSize);
	KRenderGlobal::NotifyMaterialChanged();
	return true;
}

bool KMaterial::CopyParameterBlock(void* dst, size_t capacity) const
{
	if (!m_Block) return false;
	uint32_t flags = 0;
	for (const auto& slot : m_Template->desc.textures)
	{
		auto texture = m_TextureBinding->GetTexture(slot.slotIndex);
		if (!texture || texture->GetResourceState() != RS_DEVICE_LOADED) continue;
		flags |= 1u << (16 + slot.slotIndex);
		if (slot.name == "normal")
		{
			const auto encoding = slot.ResolveNormalEncoding(texture->GetTextureFormat(), texture->HasNormalXYInRA());
			flags |= KMaterialLang::HasNormalMap | (uint32_t(encoding) << KMaterialLang::NormalEncodingShift);
		}
		if (slot.srgb && !KPixelFormatHelper::IsSRGBFormat(texture->GetTextureFormat()))
			flags |= 1u << slot.slotIndex;
	}
	return m_Block->Copy(dst, capacity, m_Template->desc.flagsOffset, flags);
}

void KMaterial::SetDoubleSide(bool doubleSide)
{
	if (m_DoubleSide == doubleSide) return;
	m_DoubleSide = doubleSide;
	++m_PipelineRevision;
	KRenderGlobal::NotifyMaterialChanged();
}

bool KMaterial::SaveAsFile(const std::string& path)
{
	if (!m_Block || m_Path.empty() || !KStringUtil::EndsWith(path, ".kmat")) return false;
	auto sources = MaterialSources();
	std::string text, updated;
	KMaterialLang::Diagnostics errors;
	KMaterialInstanceDesc current;
	if (!sources.resource(m_Path, text) ||
		!KMaterialLang::Parse(m_Path, text, sources, current, errors) ||
		current.resolvedTemplate.templateContentHash != m_Template->desc.templateContentHash) return false;
	std::vector<uint8_t> bytes(m_ConstantInfo.size);
	if (!CopyParameterBlock(bytes.data(), bytes.size()) ||
		!KMaterialLang::WriteValues(text, m_Template->desc, bytes, updated, errors) ||
		!KMaterialLang::Parse(path, updated, sources, current, errors)) return ReportErrors(errors);
	std::string destination;
	if (!KMeshSidecar::ResolveResourceFullPath(path, destination)) destination = path;
	return KMeshSidecar::WriteAtomic(destination, "mat", [&](const auto& write)
	{
		return write(updated.data(), updated.size());
	});
}

void KMaterial::FillStandardPBRView(KMaterialStandardPBRView& view)
{
	view = KMaterialStandardPBRView{};
	view.isDoubleSided = m_DoubleSide;
	view.isAlphaBlend = m_ShadingMode == MSM_TRANSRPANT;
	const auto parameter = GetParameter();
	if (!parameter) return;

	view.isSpecGloss = m_SpecGloss;
	// Only named PBR slots participate in RT and voxel approximation. An
	// arbitrary detail texture at slot zero is not necessarily the albedo.
	view.textureSlots = { UINT8_MAX, UINT8_MAX, UINT8_MAX, UINT8_MAX, UINT8_MAX };
	for (const auto& slot : m_Template->desc.textures)
	{
		if (slot.name == "base_color" || slot.name == "diffuse") view.textureSlots.diffuse = slot.slotIndex;
		else if (slot.name == "normal")
		{
			view.textureSlots.normal = slot.slotIndex;
			auto texture = m_TextureBinding->GetTexture(slot.slotIndex);
			if (texture && texture->GetResourceState() == RS_DEVICE_LOADED)
				view.normalEncoding = slot.ResolveNormalEncoding(texture->GetTextureFormat(), texture->HasNormalXYInRA());
		}
		else if (slot.name == "metal_roughness" || slot.name == "spec_gloss") view.textureSlots.metalRoughnessOrSpecGloss = slot.slotIndex;
		else if (slot.name == "emissive") view.textureSlots.emissive = slot.slotIndex;
		else if (slot.name == "ao") view.textureSlots.ao = slot.slotIndex;
	}
	auto read = [&](const char* name, float* dst, uint8_t capacity)
	{
		const auto value = parameter->GetValue(name);
		if (value && value->GetType() == MaterialValueType::FLOAT && value->GetData())
		{
			memcpy(dst, value->GetData(), sizeof(float) * std::min(capacity, value->GetVecSize()));
		}
	};
	read("baseColorFactor", &view.baseColorFactor[0], 4);
	if (view.isSpecGloss)
	{
		read("diffuseFactor", &view.diffuseFactor[0], 4);
		read("specularFactor", &view.specularFactor[0], 4);
	}
	read("emissiveFactor", &view.emissiveFactor[0], 4);
	read("metallicFactor", &view.metallicFactor, 1);
	read("roughnessFactor", &view.roughnessFactor, 1);
	read("alphaMask", &view.alphaMask, 1);
	read("alphaMaskCutoff", &view.alphaMaskCutoff, 1);
	if (m_Block && m_Template->desc.blend == KMaterialBlendMode::Masked) view.alphaMask = 1.0f;
}

void KMaterial::SetShadingMode(MaterialShadingMode mode)
{
	if (m_ShadingMode != mode)
	{
		m_ShadingMode = mode;
		++m_PipelineRevision;
		KRenderGlobal::NotifyMaterialChanged();
	}
}

bool KMaterial::Reload()
{
	if (!m_Block || m_Path.empty()) return false;
	bool success = false;
	ENQUEUE_RENDER_COMMAND(ReloadMaterial)([this, &success]()
	{
		KRenderGlobal::ShaderManager.ClearSourceCache();
		success = LoadMaterial(m_Path, true, false);
	});
	FLUSH_RENDER_COMMAND();
	return success;
}

bool KMaterial::UnInit()
{
	m_Template.reset();
	m_Block.reset();
	m_Overrides.clear();

	m_TextureBinding->Clear();
	m_Path.clear();
	m_MaterialGeneratedCodeReader = nullptr;
	m_ImportedPBR = false;
	m_SpecGloss = false;
	m_DoubleSide = false;
	m_ShadingMode = MSM_OPAQUE;
	return true;
}