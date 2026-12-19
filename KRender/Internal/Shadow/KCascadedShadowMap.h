#pragma once

#include "Publish/KCamera.h"
#include "Interface/IKRenderDevice.h"
#include "Internal/KVertexDefinition.h"
#include "Internal/ECS/System/KCullSystem.h"
#include "Interface/IKStatistics.h"
#include "Interface/IKRenderScene.h"
#include "Internal/FrameGraph/KFrameGraph.h"
#include "Internal/Render/KRHICommandList.h"
#include "Internal/Render/KMeshLODView.h"

class KCascadedShadowMap;
struct KGPUSceneShadowCullParameters;

class KCascadedShadowMapCasterPass : public KFrameGraphPass
{
protected:
	KCascadedShadowMap& m_Master;
	std::vector<KFrameGraphID> m_StaticTargetIDs;
	std::vector<KFrameGraphID> m_DynamicTargetIDs;
	std::vector<KFrameGraphID> m_AllTargetIDs;
public:
	KCascadedShadowMapCasterPass(KCascadedShadowMap& master);
	~KCascadedShadowMapCasterPass();

	bool Init();
	bool UnInit();

	bool HasSideEffect() const override { return true; }

	bool Setup(KFrameGraphBuilder& builder) override;
	bool Execute(KFrameGraphExecutor& executor) override;

	IKRenderTargetPtr GetStaticTarget(uint32_t cascadedIndex);
	IKRenderTargetPtr GetDynamicTarget(uint32_t cascadedIndex);
	const std::vector<KFrameGraphID>& GetAllTargetID() const { return m_AllTargetIDs; }
};
typedef std::shared_ptr<KCascadedShadowMapCasterPass> KCascadedShadowMapCasterPassPtr;

class KCascadedShadowMapReceiverPass : public KFrameGraphPass
{
protected:
	KCascadedShadowMap& m_Master;
	KFrameGraphID m_StaticMaskID;
	KFrameGraphID m_DynamicMaskID;
	KFrameGraphID m_CombineMaskID;

	void Recreate(uint32_t width, uint32_t height);
public:
	KCascadedShadowMapReceiverPass(KCascadedShadowMap& master);
	~KCascadedShadowMapReceiverPass();

	bool Init();
	bool UnInit();

	bool HasSideEffect() const override { return true; }

	bool Setup(KFrameGraphBuilder& builder) override;
	bool Resize(KFrameGraphBuilder& builder, uint32_t width, uint32_t height) override;
	bool Execute(KFrameGraphExecutor& executor) override;

	IKRenderTargetPtr GetStaticMask();
	IKRenderTargetPtr GetDynamicMask();
	IKRenderTargetPtr GetCombineMask();

	KFrameGraphID GetStaticTargetID() const { return m_StaticMaskID; }
	KFrameGraphID GetDynamicTargetID() const { return m_DynamicMaskID; }
};
typedef std::shared_ptr<KCascadedShadowMapReceiverPass> KCascadedShadowMapReceiverPassPtr;

class KCascadedShadowMapDebugPass : public KFrameGraphPass
{
protected:
	KCascadedShadowMap& m_Master;
public:
	KCascadedShadowMapDebugPass(KCascadedShadowMap& master);
	~KCascadedShadowMapDebugPass();

	bool HasSideEffect() const override { return false; }

	bool Setup(KFrameGraphBuilder& builder) override;
	bool Execute(KFrameGraphExecutor& executor) override;
};
typedef std::shared_ptr<KCascadedShadowMapCasterPass> KCascadedShadowMapCasterPassPtr;

class KCascadedShadowMap
{
	friend class KCascadedShadowMapCasterPass;
	friend class KCascadedShadowMapReceiverPass;
	friend class KCascadedShadowMapDebugPass;
public:
	static constexpr uint32_t SHADOW_MAP_MAX_CASCADED = 4;
protected:
	static constexpr PixelFormat RECEIVER_TARGET_FORMAT = PF_R8_UNORM;
	static constexpr char* RENDER_STAGE_NAME[2] = { "CSM_Static", "CSM_Dynamic" };
	const KCamera* m_MainCamera;

	// Shader
	KShaderRef m_DebugVertexShader;
	KShaderRef m_DebugFragmentShader;

	KShaderRef m_QuadVS;
	KShaderRef m_StaticReceiverFS;
	KShaderRef m_DynamicReceiverFS;
	KShaderRef m_CombineReceiverFS;

	IKPipelinePtr m_StaticReceiverPipeline;
	IKPipelinePtr m_DynamicReceiverPipeline;
	IKPipelinePtr m_CombineReceiverPipeline;

	IKRenderPassPtr m_StaticReceiverPass;
	IKRenderPassPtr m_DirectReceiverPass;
	IKRenderPassPtr m_DynamicReceiverPass;
	IKRenderPassPtr m_CombineReceiverPass;

	IKRenderTargetPtr m_StaticReceiverTarget;
	IKRenderTargetPtr m_DynamicReceiverTarget;
	IKRenderTargetPtr m_CombineReceiverTarget;

	struct Cascade
	{
		// resolution
		uint32_t shadowSize = 0;
		// matrix
		glm::mat4 viewMatrix = glm::mat4(1.0f);
		glm::mat4 viewProjMatrix = glm::mat4(0.0f);
		glm::vec4 viewInfo = glm::vec4(0.0f);
		// scene clipping
		KAABBBox frustumBox;
		KAABBBox litBox;
		glm::vec4 clipPlanes[6] = {};
		// renderPass
		IKRenderPassPtr renderPass;
		IKRenderTargetPtr rendertarget;
		// debug
		glm::mat4 debugClip = glm::mat4(1.0f);
		IKPipelinePtr debugPipeline;
		// parameters		
		float split = 0.0f;
		float areaSize = 0.0f;
		glm::vec3 center = glm::vec3(0.0f);
		bool dirty = true;
		bool initialized = false;
		std::shared_ptr<KGPUSceneShadowCullParameters> cachedCull;
		uint64_t cachedRevision = 0;
		glm::vec2 cachedBias = glm::vec2(0);
	};
	std::vector<Cascade> m_StaticCascadeds;
	std::vector<Cascade> m_DynamicCascadeds;

	glm::vec3 m_StaticCenter;
	KDrawStatsStageId m_DrawStatsStages[2] = {};

	KCascadedShadowMapCasterPassPtr m_CasterPass;
	KCascadedShadowMapReceiverPassPtr m_ReceiverPass;

	IKSamplerPtr m_ShadowSampler;
	KCamera m_ShadowCamera;
	KCullSystem m_CullSystem;

	// Depth bias (and slope) are used to avoid shadowing artefacts
	// Constant depth bias factor (always applied)
	float m_DepthBiasConstant[SHADOW_MAP_MAX_CASCADED];
	// Slope depth bias factor, applied depending on polygon's slope
	float m_DepthBiasSlope[SHADOW_MAP_MAX_CASCADED];

	float m_LightSize;
	float m_ShadowRange;
	float m_SplitLambda;

	bool m_Enable;

	bool m_FixToScene;
	bool m_FixTexel;
	bool m_MinimizeShadowDraw;

	bool m_StaticShouldUpdate;
	uint32_t m_StaticUpdateMaskThisFrame;
	bool m_HasStaticCasters = false;
	bool m_HasDynamicCasters;
	bool m_DynamicCleared;
	float m_LastEffectiveShadowRange;
	glm::vec3 m_LastLightForward;
	bool m_LastEnable = true;
	bool m_LastFixToScene = true;
	bool m_LastFixTexel = true;
	bool m_LastMinimizeShadowDraw = true;
	float m_LastLightSize = 0.01f;
	int32_t m_LastLODOverride = -1;
	float m_LastDepthBiasConstant[SHADOW_MAP_MAX_CASCADED] = {};
	float m_LastDepthBiasSlope[SHADOW_MAP_MAX_CASCADED] = {};
	mutable std::vector<IKEntity*> m_TempEntities;
	EntityObserverFunc m_OnSceneChanged;

	float ComputeEffectiveShadowRange(const KAABBBox& sceneBound) const;
	std::unordered_map<IKEntity*, std::vector<uint8_t>> m_StaticCasterLevels;
	void DetectCasters(const KMeshLODView& lodView);

	void UpdateDynamicCascades();
	void UpdateStaticCascades();
	void UpdateCascadesDebug();

	bool GetDebugRenderCommand(KRenderCommandList& commands, bool isStatic);
	void PopulateRenderCommand(uint32_t cascadedIndex, bool isStatic, const std::vector<IKEntity*>& litCullRes,
		const KMeshLODView* lodView, KRenderCommandList& commands);
	void FilterRenderComponent(std::vector<IKEntity*>& in, bool isStatic);
	KAABBBox CalculateReceiverBox(const Cascade& cascade) const;
	KGPUSceneShadowCullParameters MakeGPUSceneCullParameters(const Cascade& cascade) const;
	bool PopulateRenderCommandList(uint32_t cascadedIndex, bool isStatic, const KMeshLODView* lodView, KRenderCommandList& commandList);

	bool UpdatePipelineFromRTChanged();

	bool UpdateRT(KRHICommandList& commandList, IKRenderPassPtr renderPass, uint32_t cascadedIndex, bool isStatic,
		const KMeshLODView* lodView, KRenderCommandList&& renderCmdList);
	bool UpdateMask(KRHICommandList& commandList, bool isStatic, IKRenderPassPtr renderPass);
	bool CombineMask(KRHICommandList& commandList);

	void ExecuteCasterUpdate(KRHICommandList& commandList, std::function<IKRenderTargetPtr(uint32_t, bool)> getCascadedTarget,
		const KMeshLODView* lodView = nullptr, bool gpuScene = false);

	enum MaskType
	{
		STATIC_MASK,
		DYNAMIC_MASK,
		COMBINE_MASK
	};
	void ExecuteMaskUpdate(KRHICommandList& commandList, std::function<IKRenderTargetPtr(MaskType)> getMaskTarget);

	inline IKRenderTargetPtr GetStaticTarget(uint32_t cascadedIndex) { return m_CasterPass ? m_CasterPass->GetStaticTarget(cascadedIndex) : m_StaticCascadeds[cascadedIndex].rendertarget; }
	inline IKRenderTargetPtr GetDynamicTarget(uint32_t cascadedIndex) { return m_CasterPass ? m_CasterPass->GetDynamicTarget(cascadedIndex) : m_DynamicCascadeds[cascadedIndex].rendertarget; }

	inline IKRenderTargetPtr GetStaticMask() { return m_ReceiverPass ? m_ReceiverPass->GetStaticMask() : m_StaticReceiverTarget; }
	inline IKRenderTargetPtr GetDynamicMask() { return m_ReceiverPass ? m_ReceiverPass->GetDynamicMask() : m_DynamicReceiverTarget; }
public:
	KCascadedShadowMap();
	~KCascadedShadowMap();

	bool Init(const KCamera* camera, uint32_t numCascaded, uint32_t shadowMapSize, uint32_t width, uint32_t height);
	bool UnInit();

	bool Resize(uint32_t width, uint32_t height);

	bool UpdateShadowMap(KRHICommandList& commandList, const KMeshLODView& lodView);
	bool UpdateCasters(KRHICommandList& commandList, const KMeshLODView& lodView, bool gpuScene);
	bool UpdateMask(KRHICommandList& commandList);

	bool DebugRender(IKRenderPassPtr renderPass, std::vector<IKCommandBufferPtr>& buffers);

	IKRenderTargetPtr GetShadowMapTarget(uint32_t cascadedIndex, bool isStatic);

	inline uint32_t GetNumCascaded() const { return static_cast<uint32_t>(m_DynamicCascadeds.size()); }
	inline IKSamplerPtr GetSampler() { return m_ShadowSampler; }
	KCamera& GetCamera() { return m_ShadowCamera; }

	inline float& GetDepthBiasConstant(uint32_t index) { return m_DepthBiasConstant[index]; }
	inline float& GetDepthBiasSlope(uint32_t index) { return m_DepthBiasSlope[index]; }

	inline float& GetShadowRange() { return m_ShadowRange; }
	inline float& GetSplitLambda() { return m_SplitLambda; }
	inline float& GetLightSize() { return m_LightSize; }

	inline bool& GetEnable() { return m_Enable; }
	inline bool& GetFixToScene() { return m_FixToScene; }
	inline bool& GetFixTexel() { return m_FixTexel; }
	inline bool& GetMinimizeShadowDraw() { return m_MinimizeShadowDraw; }
	void InvalidateStatic() { m_StaticShouldUpdate = true; }

	inline KCascadedShadowMapCasterPassPtr GetCasterPass() { return m_CasterPass; }
	inline KCascadedShadowMapReceiverPassPtr GetReceiverPass() { return m_ReceiverPass; }

	inline IKRenderTargetPtr GetFinalMask() { return m_ReceiverPass ? m_ReceiverPass->GetCombineMask() : m_CombineReceiverTarget; }
};