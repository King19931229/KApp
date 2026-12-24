#include "KClipmapVoxilzer.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/KConstantGlobal.h"
#include "Internal/ECS/Component/KDebugComponent.h"
#include "Internal/ECS/Component/KRenderComponent.h"
#include "Internal/ECS/Component/KTransformComponent.h"
#include "KBase/Interface/IKLog.h"
#include <algorithm>
#include <cmath>

const VertexFormat KClipmapVoxilzer::ms_VertexFormats[1] = { VF_DEBUG_POINT };

KClipmapVoxilzerLevel::KClipmapVoxilzerLevel(KClipmapVoxilzer* parent, uint32_t level)
	: m_Parent(parent)
	, m_VoxelSize(0)
	, m_LevelIdx(level)
	, m_MinUpdateChange(4)
	, m_UpdateFrameNum(0)
	, m_Extent(0)
	, m_Movement(0)
	, m_ForceUpdate(false)
	, m_NeedUpdate(false)
	, m_RadianceDirty(false)
	, m_PropagationDirty(false)
	, m_UpdateSource(false)
	, m_UpdateRadiance(false)
{
	m_VoxelSize = m_Parent->GetBaseVoxelSize() * (1 << m_LevelIdx);
	m_Extent = m_Parent->GetVoxelDimension();
	m_Region.min = glm::ivec3(-m_Extent / 2);
	m_Region.max = glm::ivec3(m_Extent / 2);
}

KClipmapVoxilzerLevel::~KClipmapVoxilzerLevel()
{
}

void KClipmapVoxilzerLevel::SetUpdateMovement(const glm::ivec3& movement)
{
	m_Movement = movement;
}

void KClipmapVoxilzerLevel::ApplyUpdateMovement()
{
	m_Region.min += m_Movement;
	m_Region.max += m_Movement;
	m_Movement = glm::ivec3(0);
}

void KClipmapVoxilzerLevel::SetMinPosition(const glm::ivec3& min)
{
	m_Region.min = min;
	m_Region.max = m_Region.min + glm::ivec3(m_Extent);
}

const glm::vec3 KClipmapVoxilzerLevel::WorldPositionToClipUVW(const glm::vec3& worldPos) const
{
	glm::vec3 extent = glm::vec3((float)m_Extent);
	glm::vec3 uvw = worldPos / (extent * m_VoxelSize);
	uvw = uvw - glm::floor(uvw);
	return uvw;
}

const glm::vec3 KClipmapVoxilzerLevel::ClipUVWToWorldPosition(const glm::vec3& uvw) const
{
	glm::vec3 extent = glm::vec3((float)m_Extent);
	glm::vec3 worldPos = (glm::floor(glm::vec3(m_Region.min) / extent) + uvw)
		* extent * m_VoxelSize;
	return worldPos;
}

const glm::ivec3 KClipmapVoxilzerLevel::WorldPositionToClipCoord(const glm::vec3& worldPos) const
{
	glm::ivec3 clipCoord = glm::ivec3(glm::floor(worldPos / m_VoxelSize));
	return clipCoord;
}

const glm::vec3 KClipmapVoxilzerLevel::ClipCoordToWorldPosition(const glm::vec3& clipCoord) const
{
	return clipCoord * m_VoxelSize;
}

const glm::ivec3 KClipmapVoxilzerLevel::ClipCoordToImagePosition(const glm::ivec3& clipCoord) const
{
	glm::ivec3 imagePos = clipCoord % glm::ivec3(m_Extent);
	imagePos += glm::ivec3(m_Extent);
	imagePos %= glm::ivec3(m_Extent);
	return imagePos;
}

const glm::ivec3 KClipmapVoxilzerLevel::ImagePositionToClipCoord(const glm::ivec3& imagePos) const
{
	glm::ivec3 minImagePos = ClipCoordToImagePosition(m_Region.min);
	glm::ivec3 maxImagePos = ClipCoordToImagePosition(m_Region.max);

	glm::ivec3 clipCoord = imagePos;

	if (clipCoord.x >= maxImagePos.x)
		clipCoord.x = m_Region.min.x + clipCoord.x - maxImagePos.x;
	else
		clipCoord.x = m_Region.max.x - maxImagePos.x + clipCoord.x;

	if (clipCoord.y >= maxImagePos.y)
		clipCoord.y = m_Region.min.y + clipCoord.y - maxImagePos.y;
	else
		clipCoord.y = m_Region.max.y - maxImagePos.y + clipCoord.y;

	if (clipCoord.z >= maxImagePos.z)
		clipCoord.z = m_Region.min.z + clipCoord.z - maxImagePos.z;
	else
		clipCoord.z = m_Region.max.z - maxImagePos.z + clipCoord.z;

	return clipCoord;
}

void KClipmapVoxilzerLevel::UpdateProjectionMatrices()
{
	glm::vec3 worldMin = GetWorldMin();
	glm::vec3 worldMax = GetWorldMax();
	glm::vec3 center = (worldMin + worldMax) * 0.5f;

	float fullSize = m_VoxelSize * m_Extent;
	float halfSize = fullSize * 0.5f;

	// projection matrices
	glm::mat4 projection = glm::ortho(-halfSize, halfSize, -halfSize, halfSize, 0.0f, fullSize);

	// view matrices
	m_ViewProjectionMatrix[0] = lookAt(center + glm::vec3(halfSize, 0.0f, 0.0f),
		center, glm::vec3(0.0f, 1.0f, 0.0f));
	m_ViewProjectionMatrix[1] = lookAt(center + glm::vec3(0.0f, halfSize, 0.0f),
		center, glm::vec3(0.0f, 0.0f, -1.0f));
	m_ViewProjectionMatrix[2] = lookAt(center + glm::vec3(0.0f, 0.0f, halfSize),
		center, glm::vec3(0.0f, 1.0f, 0.0f));

	for (uint32_t i = 0; i < 3; ++i)
	{
		m_ViewProjectionMatrix[i] = projection * m_ViewProjectionMatrix[i];
		m_ViewProjectionMatrixI[i] = glm::inverse(m_ViewProjectionMatrix[i]);
	}
}

void KClipmapVoxilzerLevel::SetUpdateRegions(const std::vector<KClipmapVoxelizationRegion>& regions)
{
	m_UpdateRegions = regions;
	m_NeedUpdate = !regions.empty();
}

void KClipmapVoxilzerLevel::MarkUpdateFinish()
{
	if (m_NeedUpdate || m_UpdateRadiance)
	{
		m_UpdateFrameNum = KRenderGlobal::CurrentFrameNum;
	}
	if (m_UpdateSource)
	{
		m_RadianceDirty = false;
	}
	if (m_UpdateRadiance)
	{
		m_PropagationDirty = false;
	}
	m_UpdateRegions.clear();
	m_Movement = glm::ivec3(0);
	m_NeedUpdate = false;
	m_UpdateSource = false;
	m_UpdateRadiance = false;
}

void KClipmapVoxilzerLevel::SetForceUpdate(bool forceUpdate)
{
	m_ForceUpdate = forceUpdate;
}

bool KClipmapVoxilzerLevel::IsUpdateTime() const
{
	return m_ForceUpdate || uint32_t(KRenderGlobal::CurrentFrameNum - m_UpdateFrameNum) >= (1u << m_LevelIdx);
}

bool KClipmapVoxilzerLevel::IsUpdateFrame() const
{
	return m_NeedUpdate;
}

void KClipmapVoxilzerLevel::MarkRadianceDirty()
{
	m_RadianceDirty = true;
	m_PropagationDirty = true;
}

void KClipmapVoxilzerLevel::MarkPropagationDirty()
{
	m_PropagationDirty = true;
}

void KClipmapVoxilzerLevel::PrepareRadianceUpdate()
{
	m_UpdateSource = IsUpdateTime() && m_RadianceDirty;
	m_UpdateRadiance = IsUpdateTime() && (m_RadianceDirty || m_PropagationDirty);
}

KClipmapVoxilzer::KClipmapVoxilzer()
	: m_Scene(nullptr)
	, m_Camera(nullptr)
	, m_Width(0)
	, m_Height(0)
	, m_VolumeDimension(128)
	, m_ClipmapVolumeDimensionX(128)
	, m_ClipmapVolumeDimensionY(128)
	, m_ClipmapVolumeDimensionZ(128)
	, m_ClipmapVolumeDimensionX6Face(128 * 6)
	, m_BorderSize(1)
	, m_ClipLevelCount(3)
	, m_BaseVoxelSize(16.0f)
	, m_ScreenRatio(1.0f)
	, m_Enable(true)
	, m_InjectFirstBounce(true)
	, m_VoxelDrawEnable(false)
	, m_VoxelDebugVoxelize(false)
	, m_VoxelDrawWireFrame(true)
	, m_VoxelBorderEnable(true)
	, m_VoxelDebugUpdate(false)
	, m_VoxelEmpty(true)
	, m_LastLightRevision(0)
	, m_LastMaterialRevision(0)
	, m_VoxelDrawBias(0.0f)
{
	m_OnSceneChangedFunc = std::bind(&KClipmapVoxilzer::OnSceneChanged, this, std::placeholders::_1, std::placeholders::_2);
}

KClipmapVoxilzer::~KClipmapVoxilzer()
{
}

void KClipmapVoxilzer::Resize(uint32_t width, uint32_t height)
{
	m_Width = std::max(uint32_t(width * m_ScreenRatio), 1U);
	m_Height = std::max(uint32_t(height * m_ScreenRatio), 1U);

	m_LightPassTarget->UnInit();
	m_LightPassTarget->InitFromColor(m_Width, m_Height, 1, 1, PF_R16G16B16A16_FLOAT);
	m_LightPassTarget->GetFrameBuffer()->SetDebugName("ClipmapVoxilzerLightPassTarget");

	m_LightComposeTarget->UnInit();
	m_LightComposeTarget->InitFromColor(m_Width, m_Height, 1, 1, PF_R16G16B16A16_FLOAT);
	m_LightComposeTarget->GetFrameBuffer()->SetDebugName("ClipmapVoxilzerComposeTarget");

	m_LightPassRenderPass->UnInit();
	m_LightPassRenderPass->SetColorAttachment(0, m_LightPassTarget->GetFrameBuffer());
	m_LightPassRenderPass->SetClearColor(0, { 0.0f, 0.0f, 0.0f, 0.0f });
	m_LightPassRenderPass->Init();
	m_LightPassRenderPass->SetDebugName("ClipmapVoxilzerLightPassRenderPass");

	m_LightComposeRenderPass->UnInit();
	m_LightComposeRenderPass->SetColorAttachment(0, m_LightComposeTarget->GetFrameBuffer());
	m_LightComposeRenderPass->SetClearColor(0, { 0.0f, 0.0f, 0.0f, 0.0f });
	m_LightComposeRenderPass->Init();
	m_LightComposeRenderPass->SetDebugName("ClipmapVoxilzerComposeRenderPass");

	SetupLightPassPipeline();
}

bool KClipmapVoxilzer::RenderVoxel(IKRenderPassPtr renderPass, KRHICommandList& commandList)
{
	if (!m_VoxelDrawEnable)
		return true;

	for (uint32_t i = 0; i < m_ClipLevelCount; ++i)
	{
		KRenderCommand command;
		command.vertexData = &m_VoxelDrawVertexData;
		command.indexData = nullptr;
		command.pipeline = m_VoxelDrawWireFrame ? m_VoxelWireFrameDrawPipeline : m_VoxelDrawPipeline;
		command.pipeline->GetHandle(renderPass, command.pipelineHandle);
		command.indexDraw = false;

		struct ObjectData
		{
			glm::uvec4 params;
			float bias;
		} objectData;
		objectData.params[0] = i;
		objectData.params[1] = m_ClipLevelCount;
		objectData.bias = m_VoxelDrawBias;

		KDynamicConstantBufferUsage objectUsage;
		objectUsage.binding = SHADER_BINDING_OBJECT;
		objectUsage.range = sizeof(objectData);

		KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, objectUsage);

		command.dynamicConstantUsages.push_back(objectUsage);

		commandList.Render(command);
	}

	return true;
}

bool KClipmapVoxilzer::UpdateLightingResult(KRHICommandList& commandList)
{
	commandList.BeginDebugMarker("VoxelClipmapLightConeTracing", glm::vec4(1));

	struct ObjectData
	{
		glm::ivec4 params;
	} objectData;

	objectData.params[0] = (int32_t)m_Width;
	objectData.params[1] = (int32_t)m_Height;
	objectData.params[2] = 1;

	{
		commandList.BeginDebugMarker("VoxelClipmapLightPass", glm::vec4(1));
		commandList.BeginRenderPass(m_LightPassRenderPass, SUBPASS_CONTENTS_INLINE);
		commandList.SetViewport(m_LightPassRenderPass->GetViewPort());

		KRenderCommand command;
		command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
		command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
		command.pipeline = m_LightPassPipeline;
		command.pipeline->GetHandle(m_LightPassRenderPass, command.pipelineHandle);
		command.indexDraw = true;

		KDynamicConstantBufferUsage objectUsage;
		objectUsage.binding = SHADER_BINDING_OBJECT;
		objectUsage.range = sizeof(objectData);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, objectUsage);

		command.dynamicConstantUsages.push_back(objectUsage);

		commandList.Render(command);

		commandList.EndRenderPass();

		commandList.Transition(m_LightPassTarget->GetFrameBuffer(), PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
		commandList.EndDebugMarker();
	}

	{
		commandList.BeginDebugMarker("VoxelClipmapLightComposePass", glm::vec4(1));
		commandList.BeginRenderPass(m_LightComposeRenderPass, SUBPASS_CONTENTS_INLINE);
		commandList.SetViewport(m_LightComposeRenderPass->GetViewPort());

		KRenderCommand command;
		command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
		command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
		command.pipeline = m_LightComposePipeline;
		command.pipeline->GetHandle(m_LightComposeRenderPass, command.pipelineHandle);
		command.indexDraw = true;

		KDynamicConstantBufferUsage objectUsage;
		objectUsage.binding = SHADER_BINDING_OBJECT;
		objectUsage.range = sizeof(objectData);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, objectUsage);

		command.dynamicConstantUsages.push_back(objectUsage);

		commandList.Render(command);

		commandList.EndRenderPass();

		commandList.Transition(m_LightComposeTarget->GetFrameBuffer(), PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
		commandList.EndDebugMarker();
	}	
	commandList.EndDebugMarker();

	return true;
}

bool KClipmapVoxilzer::UpdateFrame(KRHICommandList& commandList)
{
	if (m_Enable)
	{
		return UpdateLightingResult(commandList);
	}
	else
	{
		commandList.BeginDebugMarker("VoxelClipmapLightPass", glm::vec4(1));
		commandList.BeginRenderPass(m_LightComposeRenderPass, SUBPASS_CONTENTS_INLINE);
		commandList.SetViewport(m_LightComposeRenderPass->GetViewPort());
		commandList.EndRenderPass();
		commandList.Transition(m_LightComposeTarget->GetFrameBuffer(), PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER | PIPELINE_STAGE_COMPUTE_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
		commandList.EndDebugMarker();
		return true;
	}
}

void KClipmapVoxilzer::UpdateVoxelBuffer(KRHICommandList& commandList)
{
	glm::mat4 viewProjections[3 * VOXEL_CLIPMPA_MAX_LEVELCOUNT];
	glm::mat4 viewProjectionIs[3 * VOXEL_CLIPMPA_MAX_LEVELCOUNT];
	glm::vec4 updateRegionMins[3 * VOXEL_CLIPMPA_MAX_LEVELCOUNT];
	glm::vec4 updateRegionMaxs[3 * VOXEL_CLIPMPA_MAX_LEVELCOUNT];
	glm::vec4 minAndVoxelSize[VOXEL_CLIPMPA_MAX_LEVELCOUNT];
	glm::vec4 maxAndExtent[VOXEL_CLIPMPA_MAX_LEVELCOUNT];

	ZERO_MEMORY(viewProjections);
	ZERO_MEMORY(viewProjectionIs);
	ZERO_MEMORY(updateRegionMins);
	ZERO_MEMORY(updateRegionMaxs);
	ZERO_MEMORY(minAndVoxelSize);
	ZERO_MEMORY(maxAndExtent);

	for (size_t i = 0; i < VOXEL_CLIPMPA_MAX_LEVELCOUNT; ++i)
	{
		if (i < m_ClipLevels.size())
		{
			KClipmapVoxilzerLevel& level = m_ClipLevels[i];
			level.UpdateProjectionMatrices();

			memcpy(viewProjections + i * 3, level.GetViewProjectionMatrix(), sizeof(glm::mat4) * 3);
			memcpy(viewProjectionIs + i * 3, level.GetViewProjectionMatrixInv(), sizeof(glm::mat4) * 3);

			glm::vec3 worldMin = level.GetWorldMin();
			glm::vec3 worldMax = level.GetWorldMax();
			memcpy(minAndVoxelSize + i, &glm::vec4(worldMin, level.GetVoxelSize()), sizeof(glm::vec4));
			memcpy(maxAndExtent + i, &glm::vec4(worldMax, level.GetWorldExtent()), sizeof(glm::vec4));

			const std::vector<KClipmapVoxelizationRegion>& updateRegions = level.GetUpdateRegions();
			for (uint32_t j = 0; j < 3; ++j)
			{
				if (j < updateRegions.size())
				{
					updateRegionMins[i * 3 + j] = glm::vec4(glm::vec3(updateRegions[j].min) * level.GetVoxelSize(), 1.0f);
					updateRegionMaxs[i * 3 + j] = glm::vec4(glm::vec3(updateRegions[j].max) * level.GetVoxelSize(), 1.0f);
				}
				else
				{
					updateRegionMins[i * 3 + j].w = 0;
					updateRegionMaxs[i * 3 + j].w = 0;
				}
			}
		}
	}

	IKUniformBufferPtr voxelBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_VOXEL_CLIPMAP);

	glm::uvec4 miscs;
	// volumeDimension
	miscs[0] = m_VolumeDimension;
	// borderSize
	miscs[1] = m_VoxelBorderEnable ? m_BorderSize : 0;
	// storeVisibility
	miscs[2] = true;
	// normalWeightedLambert
	miscs[3] = 0;

	glm::uvec4 miscs2(0);
	// levelCount
	miscs2[0] = m_ClipLevelCount;
	// checkBoundaries
	miscs2[1] = 1;

	glm::vec4 miscs3;
	// traceShadowHit
	miscs3[0] = 1.0f;
	// maxTracingDistanceGlobal (0.25 reaches across rooms even with fine 0.06m base voxels)
	miscs3[1] = 0.25f;
	// occlusionDecay
	miscs3[2] = 1.0f;
	// downsampleTransitionRegionSize (wide smooth child->parent stitch eliminates cascade border seams)
	miscs3[3] = 16.0f;

	glm::vec4 miscs4(0);

	KConstantDefinition::VOXEL_CLIPMAP VOXEL_CLIPMAP;

	for (uint32_t i = 0; i < 3 * VOXEL_CLIPMPA_MAX_LEVELCOUNT; ++i)
	{
		VOXEL_CLIPMAP.VIEW_PROJ[i] = viewProjections[i];
		VOXEL_CLIPMAP.VIEW_PROJ_INV[i] = viewProjectionIs[i];
		VOXEL_CLIPMAP.UPDATE_REGION_MIN[i] = updateRegionMins[i];
		VOXEL_CLIPMAP.UPDATE_REGION_MAX[i] = updateRegionMaxs[i];
	}

	for (uint32_t i = 0; i < VOXEL_CLIPMPA_MAX_LEVELCOUNT; ++i)
	{
		VOXEL_CLIPMAP.REIGION_MIN_AND_VOXELSIZE[i] = minAndVoxelSize[i];
		VOXEL_CLIPMAP.REIGION_MAX_AND_EXTENT[i] = maxAndExtent[i];
	}

	VOXEL_CLIPMAP.MISCS = miscs;
	VOXEL_CLIPMAP.MISCS2 = miscs2;
	VOXEL_CLIPMAP.MISCS3 = miscs3;
	VOXEL_CLIPMAP.MISCS4 = miscs4;

	commandList.UpdateUniformBuffer(voxelBuffer, &VOXEL_CLIPMAP, 0, sizeof(VOXEL_CLIPMAP));
}

void KClipmapVoxilzer::UpdateInternal(KRHICommandList& commandList)
{
	commandList.PipelineMemoryBarrier(PIPELINE_STAGE_VERTEX_SHADER | PIPELINE_STAGE_GEOMETRY_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER,
		PIPELINE_STAGE_COMPUTE_SHADER);
	{
		commandList.BeginDebugMarker("InitializeRadiance", glm::vec4(1));
		ClearUpdateRegion(commandList);
		// Voxelization reads and writes the storage images cleared by compute.
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_FRAGMENT_SHADER);
		VoxelizeStaticScene(commandList);
		commandList.PipelineMemoryBarrier(PIPELINE_STAGE_FRAGMENT_SHADER, PIPELINE_STAGE_COMPUTE_SHADER);
		DownSampleVisibility(commandList);

		UpdateRadiance(commandList);
		CopyRadianceSource(commandList);
		DownSampleRadiance(commandList, true);
		WrapBorder(commandList, true);
		commandList.EndDebugMarker();
	}

	if (m_InjectFirstBounce)
	{
		commandList.BeginDebugMarker("InjectFirstBounce", glm::vec4(1));
		InjectPropagation(commandList);
		commandList.EndDebugMarker();
	}
	DownSampleRadiance(commandList);
	WrapBorder(commandList);

	// Cone tracing and debug voxel drawing consume the computed volumes.
	commandList.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER,
		PIPELINE_STAGE_VERTEX_SHADER | PIPELINE_STAGE_GEOMETRY_SHADER | PIPELINE_STAGE_FRAGMENT_SHADER);
}

glm::ivec3 KClipmapVoxilzer::ComputeMovementByCamera(uint32_t levelIdx)
{
	KClipmapVoxilzerLevel& level = m_ClipLevels[levelIdx];

	const glm::vec3 center = (level.GetWorldMin() + level.GetWorldMax()) * 0.5f;
	const glm::vec3 cameraPos = m_Camera->GetPosition() + level.GetVoxelSize() * 0.5f;

	const int32_t minUpdate = level.GetMinUpdateChange();
	const float voxelSize = level.GetVoxelSize();
	const float minUpdateVoxelSize = minUpdate * voxelSize;

	glm::ivec3 movement = glm::ivec3(glm::trunc((cameraPos - center) / minUpdateVoxelSize)) * minUpdate;
	return movement;
}

std::vector<KClipmapVoxelizationRegion> KClipmapVoxilzer::ComputeRevoxelizationRegionsByMovement(uint32_t levelIdx, const glm::ivec3& movement)
{
	KClipmapVoxilzerLevel& level = m_ClipLevels[levelIdx];

	glm::ivec3 newMin = level.GetMin() + movement;
	glm::ivec3 newMax = level.GetMax() + movement;

	level.SetUpdateMovement(movement);

	std::vector<KClipmapVoxelizationRegion> regions;
	if (glm::any(glm::greaterThanEqual(glm::abs(movement), glm::ivec3(level.GetExtent()))))
	{
		regions.push_back(KClipmapVoxelizationRegion(newMin, newMax));
		return regions;
	}

	if (movement.x != 0)
	{
		if (movement.x > 0)
		{
			KClipmapVoxelizationRegion region = KClipmapVoxelizationRegion(glm::ivec3(std::max(newMax.x - movement.x, newMin.x), newMin.y, newMin.z), glm::ivec3(newMax.x, newMax.y, newMax.z));
			regions.push_back(region);
		}
		else
		{
			KClipmapVoxelizationRegion region = KClipmapVoxelizationRegion(glm::ivec3(newMin.x, newMin.y, newMin.z), glm::ivec3(std::min(newMax.x, newMin.x - movement.x), newMax.y, newMax.z));
			regions.push_back(region);
		}
	}

	if (movement.y != 0)
	{
		if (movement.y > 0)
		{
			KClipmapVoxelizationRegion region = KClipmapVoxelizationRegion(glm::ivec3(newMin.x, std::max(newMax.y - movement.y, newMin.y), newMin.z), glm::ivec3(newMax.x, newMax.y, newMax.z));
			regions.push_back(region);
		}
		else
		{
			KClipmapVoxelizationRegion region = KClipmapVoxelizationRegion(glm::ivec3(newMin.x, newMin.y, newMin.z), glm::ivec3(newMax.x, std::min(newMax.y, newMin.y - movement.y), newMax.z));
			regions.push_back(region);
		}
	}

	if (movement.z != 0)
	{
		if (movement.z > 0)
		{
			KClipmapVoxelizationRegion region = KClipmapVoxelizationRegion(glm::ivec3(newMin.x, newMin.y, std::max(newMax.z - movement.z, newMin.z)), glm::ivec3(newMax.x, newMax.y, newMax.z));
			regions.push_back(region);
		}
		else
		{
			KClipmapVoxelizationRegion region = KClipmapVoxelizationRegion(glm::ivec3(newMin.x, newMin.y, newMin.z), glm::ivec3(newMax.x, newMax.y, std::min(newMax.z, newMin.z - movement.z)));
			regions.push_back(region);
		}
	}

	return regions;
}

void KClipmapVoxilzer::ClearUpdateRegion(KRHICommandList& commandList)
{
	commandList.BeginDebugMarker("ClearUpdateRegion", glm::vec4(1));

	for (uint32_t level = 0; level < m_ClipLevelCount; ++level)
	{
		const KClipmapVoxilzerLevel& clipLevel = m_ClipLevels[level];
		if (!clipLevel.IsUpdateFrame())
		{
			continue;
		}

		for (const KClipmapVoxelizationRegion& region : clipLevel.GetUpdateRegions())
		{
			struct ObjectData
			{
				glm::ivec4 regionMin;
				glm::ivec4 regionMax;
				glm::uvec4 params;
			} objectData;

			objectData.regionMin = glm::ivec4(region.min, 0);
			objectData.regionMax = glm::ivec4(region.max, 0);
			objectData.params[0] = level;

			glm::uvec3 group = (region.max - region.min + glm::ivec3(VOXEL_CLIPMAP_GROUP_SIZE - 1)) / glm::ivec3(VOXEL_CLIPMAP_GROUP_SIZE);

			KDynamicConstantBufferUsage usage;
			usage.binding = SHADER_BINDING_OBJECT;
			usage.range = sizeof(objectData);
			KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, usage);

			commandList.Execute(m_ClearRegionPipeline, group.x, group.y, group.z, &usage);
		}
	}

	commandList.EndDebugMarker();
}

void KClipmapVoxilzer::ApplyUpdateMovement()
{
	for (uint32_t level = 0; level < m_ClipLevelCount; ++level)
	{
		KClipmapVoxilzerLevel& clipLevel = m_ClipLevels[level];
		if (!clipLevel.IsUpdateFrame())
		{
			continue;
		}
		clipLevel.ApplyUpdateMovement();
	}
}

void KClipmapVoxilzer::VoxelizeStaticScene(KRHICommandList& commandList)
{
	commandList.BeginDebugMarker("VoxelizeClipmapStaticScene", glm::vec4(1));

	commandList.BeginRenderPass(m_VoxelRenderPass, SUBPASS_CONTENTS_INLINE);
	commandList.SetViewport(m_VoxelRenderPass->GetViewPort());

	for (uint32_t level = 0; level < m_ClipLevelCount; ++level)
	{
		const KClipmapVoxilzerLevel& clipLevel = m_ClipLevels[level];
		if (!clipLevel.IsUpdateFrame())
		{
			continue;
		}

		const glm::vec3& cameraPos = m_Camera->GetPosition();

		KAABBBox sceneBox;
		sceneBox.InitFromMinMax(clipLevel.GetWorldMin(), clipLevel.GetWorldMax());

		std::vector<IKEntity*> cullRes;
		m_Scene->GetVisibleEntities(sceneBox, cullRes);

		if (cullRes.size() == 0)
			continue;

		std::vector<KRenderCommand> commands;

		for (IKEntity* entity : cullRes)
		{
			KRenderComponent* render = nullptr;
			KTransformComponent* transform = nullptr;
			if (entity->GetComponent(CT_RENDER, &render) && entity->GetComponent(CT_TRANSFORM, &transform))
			{
				const std::vector<KMaterialSubMeshPtr>& materialSubMeshes = render->GetMaterialSubMeshs();
				for (KMaterialSubMeshPtr materialSubMesh : materialSubMeshes)
				{
					KRenderCommand command;
					if (materialSubMesh->GetRenderCommand(RENDER_STAGE_CLIPMAP_VOXEL, command))
					{
						const glm::mat4& finalTran = transform->GetFinal_RenderThread();

						struct ObjectData
						{
							glm::mat4 model;
							glm::vec4 baseColorFactor;
							glm::vec4 emissiveFactor;
							uint32_t level;
							uint32_t srgbToLinear;
							uint32_t emissiveSrgbToLinear;
							uint32_t pad0;
						} objectData;

						objectData.model = finalTran;
						objectData.baseColorFactor = glm::vec4(1.0f);
						objectData.emissiveFactor = glm::vec4(0.0f);
						objectData.level = level;
						objectData.srgbToLinear = 0u;
						objectData.emissiveSrgbToLinear = 0u;
						objectData.pad0 = 0u;

						auto readMaterialVec4 = [](const IKMaterialParameterPtr& parameter, const char* name, const glm::vec4& defaultValue) -> glm::vec4
						{
							if (!parameter) return defaultValue;
							const IKMaterialValuePtr value = parameter->GetValue(name);
							if (!value || value->GetType() != MaterialValueType::FLOAT || !value->GetData()) return defaultValue;
							glm::vec4 result = defaultValue;
							const uint8_t count = std::min<uint8_t>(value->GetVecSize(), 4);
							memcpy(&result[0], value->GetData(), sizeof(float) * count);
							return result;
						};

						if (const KMaterialRef material = materialSubMesh->GetMaterial())
						{
							if (const IKMaterialParameterPtr parameter = material->GetParameter())
							{
								if (parameter->HasValue("baseColorFactor"))
									objectData.baseColorFactor = readMaterialVec4(parameter, "baseColorFactor", glm::vec4(1.0f));
								else
									objectData.baseColorFactor = readMaterialVec4(parameter, "diffuseFactor", glm::vec4(1.0f));
								objectData.emissiveFactor = readMaterialVec4(parameter, "emissiveFactor", glm::vec4(0.0f));
							}
						}

						if (const IKMaterialTextureBinding* texBinding = command.textureBinding)
						{
							IKTexturePtr diffuseTex;
							IKSamplerPtr diffuseSampler;
							if (texBinding->GetTextureForBinding(MTS_DIFFUSE, diffuseTex, diffuseSampler) && diffuseTex)
							{
								objectData.srgbToLinear = KPixelFormatHelper::IsSRGBFormat(diffuseTex->GetTextureFormat()) ? 0u : 1u;
							}
							IKTexturePtr emissiveTex;
							IKSamplerPtr emissiveSampler;
							if (texBinding->GetTextureForBinding(MTS_EMISSIVE, emissiveTex, emissiveSampler) && emissiveTex)
							{
								objectData.emissiveSrgbToLinear = KPixelFormatHelper::IsSRGBFormat(emissiveTex->GetTextureFormat()) ? 0u : 1u;
							}
						}

						KDynamicConstantBufferUsage objectUsage;
						objectUsage.binding = SHADER_BINDING_OBJECT;
						objectUsage.range = sizeof(objectData);
						KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, objectUsage);

						command.dynamicConstantUsages.push_back(objectUsage);

						command.pipeline->GetHandle(m_VoxelRenderPass, command.pipelineHandle);

						commands.push_back(command);
					}
				}
			}
		}

		for (KRenderCommand& command : commands)
		{
			commandList.Render(command);
		}
	}

	commandList.EndRenderPass();

	commandList.EndDebugMarker();
}

void KClipmapVoxilzer::UpdateRadiance(KRHICommandList& commandList)
{
	ClearRadiance(commandList);
	InjectRadiance(commandList);
}

void KClipmapVoxilzer::ClearRadiance(KRHICommandList& commandList)
{
	commandList.BeginDebugMarker("ClearRadiance", glm::vec4(1));

	uint32_t group = (m_VolumeDimension + (VOXEL_CLIPMAP_GROUP_SIZE - 1)) / VOXEL_CLIPMAP_GROUP_SIZE;

	for (uint32_t level = 0; level < m_ClipLevelCount; ++level)
	{
		KClipmapVoxilzerLevel& clipLevel = m_ClipLevels[level];
		if (!clipLevel.NeedRadianceUpdate())
		{
			continue;
		}

		KDynamicConstantBufferUsage usage;
		usage.binding = SHADER_BINDING_OBJECT;

		struct ObjectData
		{
			glm::uint32_t level;
		} objectData;

		objectData.level = level;

		usage.range = sizeof(objectData);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, usage);

		commandList.Execute(m_ClearRadiancePipeline, group, group, group, &usage);
	}

	commandList.EndDebugMarker();
}

void KClipmapVoxilzer::InjectRadiance(KRHICommandList& commandList)
{
	commandList.BeginDebugMarker("InjectRadiance", glm::vec4(1));

	uint32_t group = (m_VolumeDimension + (VOXEL_CLIPMAP_GROUP_SIZE - 1)) / VOXEL_CLIPMAP_GROUP_SIZE;

	for (uint32_t level = 0; level < m_ClipLevelCount; ++level)
	{
		KClipmapVoxilzerLevel& clipLevel = m_ClipLevels[level];
		if (!clipLevel.NeedRadianceUpdate())
		{
			continue;
		}

		KDynamicConstantBufferUsage usage;
		usage.binding = SHADER_BINDING_OBJECT;

		struct ObjectData
		{
			glm::uvec4 params;
		} objectData;

		objectData.params[0] = level;
		objectData.params[1] = m_ClipLevelCount;

		usage.range = sizeof(objectData);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, usage);

		commandList.Execute(m_InjectRadiancePipeline, group, group, group, &usage);
	}

	commandList.EndDebugMarker();
}

void KClipmapVoxilzer::InjectPropagation(KRHICommandList& commandList)
{
	commandList.BeginDebugMarker("InjectPropagation", glm::vec4(1));

	uint32_t group = (m_VolumeDimension + (VOXEL_CLIPMAP_GROUP_SIZE - 1)) / VOXEL_CLIPMAP_GROUP_SIZE;

	for (uint32_t level = 0; level < m_ClipLevelCount; ++level)
	{
		KClipmapVoxilzerLevel& clipLevel = m_ClipLevels[level];
		if (!clipLevel.NeedRadianceUpdate())
		{
			continue;
		}

		KDynamicConstantBufferUsage usage;
		usage.binding = SHADER_BINDING_OBJECT;

		struct ObjectData
		{
			glm::uvec4 params;
		} objectData;

		objectData.params[0] = level;
		objectData.params[1] = m_ClipLevelCount;

		usage.range = sizeof(objectData);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, usage);

		commandList.Execute(m_InjectPropagationPipeline, group, group, group, &usage);
	}

	commandList.EndDebugMarker();
}

bool KClipmapVoxilzer::PrepareVoxelUpdates()
{
	const uint64_t currentMaterialRevision = KRenderGlobal::GetMaterialRevision();
	const bool materialChanged = (currentMaterialRevision != m_LastMaterialRevision);
	const bool fullUpdate = m_VoxelEmpty || m_VoxelDebugVoxelize || materialChanged;
	if (materialChanged)
	{
		m_LastMaterialRevision = currentMaterialRevision;
	}
	if (fullUpdate && m_Scene)
	{
		KAABBBox sceneBox;
		m_Scene->GetSceneObjectBound(sceneBox);
		if (!sceneBox.IsNull())
		{
			const glm::vec3 ext = sceneBox.GetExtend();
			const float maxExt = std::max(ext.x, std::max(ext.y, ext.z));
			if (std::isfinite(maxExt) && maxExt > 1e-3f)
			{
				// Adapt base voxel size to scene extent so L0 directly covers meter-scale rooms (5m -> 0.08m, L0=5.12m)
				// and large maps (ext=250 -> 3.9m) without wall punch-through or light leaking.
				const float desiredBase = std::max(0.08f, std::min(32.0f, maxExt / 64.0f));
				if (std::abs(desiredBase - m_BaseVoxelSize) > 1e-3f)
				{
					m_BaseVoxelSize = desiredBase;
					for (uint32_t i = 0; i < m_ClipLevelCount; ++i)
					{
						m_ClipLevels[i].SetVoxelSize(m_BaseVoxelSize * static_cast<float>(1u << i));
					}
				}
			}
		}
	}
	for (uint32_t i = 0; i < m_ClipLevelCount; ++i)
	{
		KClipmapVoxilzerLevel& level = m_ClipLevels[i];
		level.SetForceUpdate(fullUpdate || m_VoxelDebugUpdate);
		if (!level.IsUpdateTime())
		{
			continue;
		}

		if (fullUpdate)
		{
			glm::vec3 cameraPos = m_Camera->GetPosition() + level.GetVoxelSize() * 0.5f - level.GetWorldExtent() * 0.5f;
			level.SetMinPosition(level.WorldPositionToClipCoord(cameraPos));
			level.SetUpdateMovement(glm::ivec3(0));
			level.SetUpdateRegions({ KClipmapVoxelizationRegion(level.GetMin(), level.GetMax()) });
		}
		else
		{
			level.SetUpdateRegions(ComputeRevoxelizationRegionsByMovement(i, ComputeMovementByCamera(i)));
		}

		if (level.NeedUpdate())
		{
			for (uint32_t parent = i; parent < m_ClipLevelCount; ++parent)
			{
				m_ClipLevels[parent].MarkRadianceDirty();
			}
		}
	}

	const uint64_t currentLightRevision = KRenderGlobal::LightManager.GetLightRevision();
	if (currentLightRevision != m_LastLightRevision)
	{
		for (uint32_t i = 0; i < m_ClipLevelCount; ++i)
		{
			m_ClipLevels[i].MarkRadianceDirty();
			m_ClipLevels[i].SetForceUpdate(true);
		}
		m_LastLightRevision = currentLightRevision;
	}

	// Propagation samples this level and coarser direct-light levels only.
	for (uint32_t i = 0; i < m_ClipLevelCount; ++i)
	{
		m_ClipLevels[i].PrepareRadianceUpdate();
		if (m_ClipLevels[i].NeedSourceUpdate())
		{
			for (uint32_t child = 0; child < i; ++child)
			{
				m_ClipLevels[child].MarkPropagationDirty();
			}
		}
	}

	bool hasUpdates = false;
	for (uint32_t i = 0; i < m_ClipLevelCount; ++i)
	{
		m_ClipLevels[i].PrepareRadianceUpdate();
		if (m_ClipLevels[i].NeedRadianceUpdate())
		{
			hasUpdates = true;
			// Rebuild a parent's native value before blending a changed child.
			for (uint32_t parent = i + 1; parent < m_ClipLevelCount; ++parent)
			{
				m_ClipLevels[parent].MarkPropagationDirty();
			}
		}
	}
	return hasUpdates;
}

void KClipmapVoxilzer::UpdateVoxel(KRHICommandList& commandList)
{
	if (!m_Enable)
	{
		return;
	}

	const bool hasUpdates = PrepareVoxelUpdates();
	ApplyUpdateMovement();
	UpdateVoxelBuffer(commandList);
	if (hasUpdates)
	{
		UpdateInternal(commandList);
	}

	for (KClipmapVoxilzerLevel& level : m_ClipLevels)
	{
		level.MarkUpdateFinish();
	}
	m_VoxelEmpty = false;
}

void KClipmapVoxilzer::CopyRadianceSource(KRHICommandList& commandList)
{
	const uint32_t group = (m_VolumeDimension + VOXEL_CLIPMAP_GROUP_SIZE - 1) / VOXEL_CLIPMAP_GROUP_SIZE;
	for (uint32_t level = 0; level < m_ClipLevelCount; ++level)
	{
		if (!m_ClipLevels[level].NeedSourceUpdate())
		{
			continue;
		}
		KDynamicConstantBufferUsage usage;
		usage.binding = SHADER_BINDING_OBJECT;
		usage.range = sizeof(level);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&level, usage);
		commandList.Execute(m_CopyRadiancePipeline, group, group, group, &usage);
	}
}

void KClipmapVoxilzer::DownSampleVisibility(KRHICommandList& commandList)
{
	commandList.BeginDebugMarker("DownSampleVisibility", glm::vec4(1));

	uint32_t group = (m_VolumeDimension + (VOXEL_CLIPMAP_GROUP_SIZE - 1)) / VOXEL_CLIPMAP_GROUP_SIZE;

	for (uint32_t level = 1; level < m_ClipLevelCount; ++level)
	{
		KClipmapVoxilzerLevel& clipLevel = m_ClipLevels[level];
		if (!clipLevel.NeedSourceUpdate())
		{
			continue;
		}

		KDynamicConstantBufferUsage usage;
		usage.binding = SHADER_BINDING_OBJECT;

		struct ObjectData
		{
			glm::uint32_t level;
		} objectData;

		objectData.level = level;

		usage.range = sizeof(objectData);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, usage);

		commandList.Execute(m_DownSampleVisibilityPipeline, group, group, group, &usage);
	}

	commandList.EndDebugMarker();
}

void KClipmapVoxilzer::DownSampleRadiance(KRHICommandList& commandList, bool source)
{
	commandList.BeginDebugMarker("DownSampleRadiance", glm::vec4(1));

	uint32_t group = (m_VolumeDimension + (VOXEL_CLIPMAP_GROUP_SIZE - 1)) / VOXEL_CLIPMAP_GROUP_SIZE;

	for (uint32_t level = 1; level < m_ClipLevelCount; ++level)
	{
		KClipmapVoxilzerLevel& clipLevel = m_ClipLevels[level];
		if (!(source ? clipLevel.NeedSourceUpdate() : clipLevel.NeedRadianceUpdate()))
		{
			continue;
		}

		KDynamicConstantBufferUsage usage;
		usage.binding = SHADER_BINDING_OBJECT;

		struct ObjectData
		{
			glm::uint32_t level;
		} objectData;

		objectData.level = level;

		usage.range = sizeof(objectData);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, usage);

		commandList.Execute(source ? m_DownSampleRadianceSourcePipeline : m_DownSampleRadiancePipeline, group, group, group, &usage);
	}

	commandList.EndDebugMarker();
}

void KClipmapVoxilzer::WrapBorder(KRHICommandList& commandList, bool source)
{
	commandList.BeginDebugMarker("WrapBorder", glm::vec4(1));

	uint32_t volumeDimensionWithBorder = m_VolumeDimension + 2 * m_BorderSize;
	uint32_t group = (volumeDimensionWithBorder + (VOXEL_CLIPMAP_GROUP_SIZE - 1)) / VOXEL_CLIPMAP_GROUP_SIZE;

	for (uint32_t level = 0; level < m_ClipLevelCount; ++level)
	{
		KClipmapVoxilzerLevel& clipLevel = m_ClipLevels[level];
		if (!(source ? clipLevel.NeedSourceUpdate() : clipLevel.NeedRadianceUpdate()))
		{
			continue;
		}

		KDynamicConstantBufferUsage usage;
		usage.binding = SHADER_BINDING_OBJECT;

		struct ObjectData
		{
			glm::uint32_t level;
		} objectData;

		objectData.level = level;

		usage.range = sizeof(objectData);
		KRenderGlobal::DynamicConstantBufferManager.Alloc(&objectData, usage);

		commandList.Execute(source ? m_WrapRadianceSourceBorderPipeline : m_WrapRadianceBorderPipeline, group, group, group, &usage);
	}

	commandList.EndDebugMarker();
}

void KClipmapVoxilzer::Reload()
{
	(*m_VoxelDrawVS)->Reload();
	(*m_VoxelDrawGS)->Reload();
	(*m_VoxelWireFrameDrawGS)->Reload();
	(*m_VoxelDrawFS)->Reload();

	(*m_QuadVS)->Reload();
	(*m_LightPassFS)->Reload();
	(*m_LightComposeFS)->Reload();

	m_LightPassPipeline->Reload(false);
	m_LightComposePipeline->Reload(false);

	m_VoxelDrawPipeline->Reload(false);
	m_VoxelWireFrameDrawPipeline->Reload(false);

	m_ClearRegionPipeline->Reload();
	m_ClearRadiancePipeline->Reload();
	m_InjectRadiancePipeline->Reload();
	m_InjectPropagationPipeline->Reload();
	m_CopyRadiancePipeline->Reload();
	m_DownSampleRadianceSourcePipeline->Reload();
	m_WrapRadianceSourceBorderPipeline->Reload();

	m_DownSampleVisibilityPipeline->Reload();
	m_DownSampleRadiancePipeline->Reload();

	m_WrapRadianceBorderPipeline->Reload();
	m_VoxelEmpty = true;
}

void KClipmapVoxilzer::SetupVoxelBuffer()
{
	m_VoxelAlbedo->InitFromStorage3D(m_ClipmapVolumeDimensionX, m_ClipmapVolumeDimensionY, m_ClipmapVolumeDimensionZ, 1, PF_R8G8B8A8_UNORM);
	m_VoxelAlbedo->GetFrameBuffer()->SetDebugName("ClipmapVoxilzerVoxelAlbedo");
	m_VoxelNormal->InitFromStorage3D(m_ClipmapVolumeDimensionX, m_ClipmapVolumeDimensionY, m_ClipmapVolumeDimensionZ, 1, PF_R8G8B8A8_UNORM);
	m_VoxelNormal->GetFrameBuffer()->SetDebugName("ClipmapVoxilzerVoxelNormal");
	m_VoxelEmissive->InitFromStorage3D(m_ClipmapVolumeDimensionX, m_ClipmapVolumeDimensionY, m_ClipmapVolumeDimensionZ, 1, PF_R8G8B8A8_UNORM);
	m_VoxelEmissive->GetFrameBuffer()->SetDebugName("ClipmapVoxilzerVoxelEmissive");
	m_StaticFlag->InitFromStorage3D(m_ClipmapVolumeDimensionX, m_ClipmapVolumeDimensionY, m_ClipmapVolumeDimensionZ, 1, PF_R8_UNORM);
	m_StaticFlag->GetFrameBuffer()->SetDebugName("ClipmapVoxilzerStaticFlag");
	m_VoxelRadiance->InitFromStorage3D(m_ClipmapVolumeDimensionX6Face, m_ClipmapVolumeDimensionY, m_ClipmapVolumeDimensionZ, 1, PF_R16G16B16A16_FLOAT);
	m_VoxelRadianceSource->InitFromStorage3D(m_ClipmapVolumeDimensionX6Face, m_ClipmapVolumeDimensionY, m_ClipmapVolumeDimensionZ, 1, PF_R16G16B16A16_FLOAT);
	m_VoxelRadianceSource->GetFrameBuffer()->SetDebugName("ClipmapVoxilzerRadianceSource");
	m_VoxelRadiance->GetFrameBuffer()->SetDebugName("ClipmapVoxilzerVoxelRadiance");
	m_VoxelVisibility->InitFromStorage3D(m_ClipmapVolumeDimensionX6Face, m_ClipmapVolumeDimensionY, m_ClipmapVolumeDimensionZ, 1, PF_R8G8B8A8_UNORM);
	m_VoxelVisibility->GetFrameBuffer()->SetDebugName("ClipmapVoxilzerVoxelVisibility");
}

void KClipmapVoxilzer::SetupVoxelPipeline()
{
	IKUniformBufferPtr voxelBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_VOXEL_CLIPMAP);

	m_ClearRegionPipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_ALBEDO, m_VoxelAlbedo->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, false);
	m_ClearRegionPipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_NORMAL, m_VoxelNormal->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, false);
	m_ClearRegionPipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_EMISSION, m_VoxelEmissive->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, false);
	m_ClearRegionPipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_STATIC_FLAG, m_StaticFlag->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, false);
	m_ClearRegionPipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_VISIBILITY, m_VoxelVisibility->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, false);

	m_ClearRegionPipeline->BindUniformBuffer(SHADER_BINDING_VOXEL_CLIPMAP, voxelBuffer);
	m_ClearRegionPipeline->BindDynamicUniformBuffer(SHADER_BINDING_OBJECT);

	m_ClearRegionPipeline->Init("voxel/clipmap/lighting/clear_region.comp", KShaderCompileEnvironment(), KRenderGlobal::EnableAsyncShaderCompile);

	IKSamplerPtr csmSampler = KRenderGlobal::CascadedShadowMap.GetSampler();

	IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
	IKUniformBufferPtr shadowBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_STATIC_CASCADED_SHADOW);
	IKUniformBufferPtr globalBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_GLOBAL);

	// Clear Radiance
	m_ClearRadiancePipeline->BindUniformBuffer(SHADER_BINDING_VOXEL_CLIPMAP, voxelBuffer);
	m_ClearRadiancePipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_RADIANCE, m_VoxelRadiance->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, false);
	m_ClearRadiancePipeline->BindDynamicUniformBuffer(SHADER_BINDING_OBJECT);
	m_ClearRadiancePipeline->Init("voxel/clipmap/lighting/clear_radiance.comp", KShaderCompileEnvironment(), KRenderGlobal::EnableAsyncShaderCompile);

	// Inject Radiance
	m_InjectRadiancePipeline->BindUniformBuffer(SHADER_BINDING_GLOBAL, globalBuffer);
	m_InjectRadiancePipeline->BindUniformBuffer(SHADER_BINDING_VOXEL_CLIPMAP, voxelBuffer);

	m_InjectRadiancePipeline->BindSampler(VOXEL_CLIPMAP_BINDING_ALBEDO, m_VoxelAlbedo->GetFrameBuffer(), m_LinearSampler, false);
	m_InjectRadiancePipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_NORMAL, m_VoxelNormal->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, false);
	m_InjectRadiancePipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_EMISSION_MAP, m_VoxelEmissive->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, false);
	m_InjectRadiancePipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_RADIANCE, m_VoxelRadiance->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, false);
	m_InjectRadiancePipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_VISIBILITY, m_VoxelVisibility->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, false);
	m_InjectRadiancePipeline->BindDynamicUniformBuffer(SHADER_BINDING_OBJECT);

	for (uint32_t cascadedIndex = 0; cascadedIndex < KRenderGlobal::CascadedShadowMap.SHADOW_MAP_MAX_CASCADED; ++cascadedIndex)
	{
		IKRenderTargetPtr shadowRT = KRenderGlobal::CascadedShadowMap.GetShadowMapTarget(cascadedIndex, true);
		if (!shadowRT) shadowRT = KRenderGlobal::CascadedShadowMap.GetShadowMapTarget(0, true);
		// CSM may already be sampled when Clipmap is reinitialized. Capture its layout at dispatch.
		m_InjectRadiancePipeline->BindSampler(VOXEL_CLIPMAP_BINDING_STATIC_CSM0 + cascadedIndex, shadowRT->GetFrameBuffer(), csmSampler, true);
	}

	m_InjectRadiancePipeline->BindUniformBuffer(SHADER_BINDING_CAMERA, cameraBuffer);
	m_InjectRadiancePipeline->BindUniformBuffer(SHADER_BINDING_STATIC_CASCADED_SHADOW, shadowBuffer);
	if (KRenderGlobal::LightManager.IsInitialized() &&
		KRenderGlobal::LightManager.GetShadowAtlasTarget() &&
		KRenderGlobal::LightManager.GetShadowAtlasTarget()->GetFrameBuffer())
	{
		m_InjectRadiancePipeline->BindStorageBuffer(SHADER_BINDING_LIGHT_DATA, KRenderGlobal::LightManager.GetLightDataBuffer(), COMPUTE_RESOURCE_IN, true);
		m_InjectRadiancePipeline->BindStorageBuffer(SHADER_BINDING_SHADOW_ATLAS_DATA, KRenderGlobal::LightManager.GetShadowAtlasDataBuffer(), COMPUTE_RESOURCE_IN, true);
		m_InjectRadiancePipeline->BindSampler(VOXEL_CLIPMAP_BINDING_LOCAL_SHADOW_ATLAS,
			KRenderGlobal::LightManager.GetShadowAtlasTarget()->GetFrameBuffer(),
			KRenderGlobal::LightManager.GetShadowAtlasSampler(),
			true);
	}

	m_InjectRadiancePipeline->Init("voxel/clipmap/lighting/inject_radiance.comp", KShaderCompileEnvironment(), KRenderGlobal::EnableAsyncShaderCompile);

	// Inject Propagation
	m_InjectPropagationPipeline->BindUniformBuffer(SHADER_BINDING_GLOBAL, globalBuffer);
	m_InjectPropagationPipeline->BindUniformBuffer(SHADER_BINDING_VOXEL_CLIPMAP, voxelBuffer);

	m_InjectPropagationPipeline->BindSampler(VOXEL_CLIPMAP_BINDING_ALBEDO, m_VoxelAlbedo->GetFrameBuffer(), m_LinearSampler, false);
	m_InjectPropagationPipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_NORMAL, m_VoxelNormal->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, false);
	m_InjectPropagationPipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_EMISSION_MAP, m_VoxelEmissive->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, false);
	m_InjectPropagationPipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_RADIANCE, m_VoxelRadiance->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	m_InjectPropagationPipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_VISIBILITY, m_VoxelVisibility->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, false);
	m_InjectPropagationPipeline->BindSampler(VOXEL_CLIPMAP_BINDING_RADIANCE2, m_VoxelRadianceSource->GetFrameBuffer(), m_LinearSampler, false);
	m_InjectPropagationPipeline->BindDynamicUniformBuffer(SHADER_BINDING_OBJECT);

	m_InjectPropagationPipeline->Init("voxel/clipmap/lighting/inject_propagation.comp", KShaderCompileEnvironment(), KRenderGlobal::EnableAsyncShaderCompile);

	// DownSample Visibility
	m_DownSampleVisibilityPipeline->BindUniformBuffer(SHADER_BINDING_VOXEL_CLIPMAP, voxelBuffer);
	m_DownSampleVisibilityPipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_VISIBILITY, m_VoxelVisibility->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	m_DownSampleVisibilityPipeline->BindDynamicUniformBuffer(SHADER_BINDING_OBJECT);
	m_DownSampleVisibilityPipeline->Init("voxel/clipmap/lighting/downsample_visibility.comp", KShaderCompileEnvironment(), KRenderGlobal::EnableAsyncShaderCompile);

	// DownSample Visibility
	m_DownSampleRadiancePipeline->BindUniformBuffer(SHADER_BINDING_VOXEL_CLIPMAP, voxelBuffer);
	m_DownSampleRadiancePipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_RADIANCE, m_VoxelRadiance->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	m_DownSampleRadiancePipeline->BindDynamicUniformBuffer(SHADER_BINDING_OBJECT);
	m_DownSampleRadiancePipeline->Init("voxel/clipmap/lighting/downsample_radiance.comp", KShaderCompileEnvironment(), KRenderGlobal::EnableAsyncShaderCompile);

	// WrapBorder
	m_WrapRadianceBorderPipeline->BindUniformBuffer(SHADER_BINDING_VOXEL_CLIPMAP, voxelBuffer);
	m_WrapRadianceBorderPipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_RADIANCE, m_VoxelRadiance->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	m_WrapRadianceBorderPipeline->BindDynamicUniformBuffer(SHADER_BINDING_OBJECT);
	m_WrapRadianceBorderPipeline->Init("voxel/clipmap/lighting/wrap_border_radiance.comp", KShaderCompileEnvironment(), KRenderGlobal::EnableAsyncShaderCompile);

	m_CopyRadiancePipeline->BindUniformBuffer(SHADER_BINDING_VOXEL_CLIPMAP, voxelBuffer);
	m_CopyRadiancePipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_RADIANCE, m_VoxelRadiance->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN, 0, false);
	m_CopyRadiancePipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_RADIANCE2, m_VoxelRadianceSource->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_OUT, 0, false);
	m_CopyRadiancePipeline->BindDynamicUniformBuffer(SHADER_BINDING_OBJECT);
	m_CopyRadiancePipeline->Init("voxel/clipmap/lighting/copy_radiance.comp", KShaderCompileEnvironment(), KRenderGlobal::EnableAsyncShaderCompile);

	m_DownSampleRadianceSourcePipeline->BindUniformBuffer(SHADER_BINDING_VOXEL_CLIPMAP, voxelBuffer);
	m_DownSampleRadianceSourcePipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_RADIANCE, m_VoxelRadianceSource->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	m_DownSampleRadianceSourcePipeline->BindDynamicUniformBuffer(SHADER_BINDING_OBJECT);
	m_DownSampleRadianceSourcePipeline->Init("voxel/clipmap/lighting/downsample_radiance.comp", KShaderCompileEnvironment(), KRenderGlobal::EnableAsyncShaderCompile);

	m_WrapRadianceSourceBorderPipeline->BindUniformBuffer(SHADER_BINDING_VOXEL_CLIPMAP, voxelBuffer);
	m_WrapRadianceSourceBorderPipeline->BindStorageImage(VOXEL_CLIPMAP_BINDING_RADIANCE, m_VoxelRadianceSource->GetFrameBuffer(), PF_UNKNOWN, COMPUTE_RESOURCE_IN | COMPUTE_RESOURCE_OUT, 0, false);
	m_WrapRadianceSourceBorderPipeline->BindDynamicUniformBuffer(SHADER_BINDING_OBJECT);
	m_WrapRadianceSourceBorderPipeline->Init("voxel/clipmap/lighting/wrap_border_radiance.comp", KShaderCompileEnvironment(), KRenderGlobal::EnableAsyncShaderCompile);



}

void KClipmapVoxilzer::SetupVoxelDrawPipeline()
{
	ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "voxel/clipmap/draw/draw_voxels.vert", m_VoxelDrawVS, KRenderGlobal::EnableAsyncShaderCompile));
	ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_GEOMETRY, "voxel/clipmap/draw/draw_voxels.geom", m_VoxelDrawGS, KRenderGlobal::EnableAsyncShaderCompile));
	ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_GEOMETRY, "voxel/clipmap/draw/draw_voxels_wireframe.geom", m_VoxelWireFrameDrawGS, KRenderGlobal::EnableAsyncShaderCompile));
	ASSERT_RESULT(KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "voxel/clipmap/draw/draw_voxels.frag", m_VoxelDrawFS, KRenderGlobal::EnableAsyncShaderCompile));

	enum
	{
		DEFAULT,
		WIREFRAME,
		COUNT
	};

	for (size_t idx = 0; idx < COUNT; ++idx)
	{
		IKPipelinePtr& pipeline = (idx == DEFAULT) ? m_VoxelDrawPipeline : m_VoxelWireFrameDrawPipeline;

		pipeline->SetShader(ST_VERTEX, *m_VoxelDrawVS);

		pipeline->SetPrimitiveTopology(PT_POINT_LIST);
		pipeline->SetBlendEnable(false);
		pipeline->SetCullMode(CM_NONE);
		pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
		pipeline->SetPolygonMode(PM_FILL);
		pipeline->SetColorWrite(true, true, true, true);
		pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);

		pipeline->SetShader(ST_GEOMETRY, idx == 0 ? *m_VoxelDrawGS : *m_VoxelWireFrameDrawGS);
		pipeline->SetShader(ST_FRAGMENT, *m_VoxelDrawFS);

		IKUniformBufferPtr voxelBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_VOXEL_CLIPMAP);
		pipeline->SetConstantBuffer(CBT_VOXEL_CLIPMAP, ST_VERTEX | ST_GEOMETRY | ST_FRAGMENT, voxelBuffer);

		IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
		pipeline->SetConstantBuffer(CBT_CAMERA, ST_VERTEX | ST_GEOMETRY | ST_FRAGMENT, cameraBuffer);

		IKUniformBufferPtr globalBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_GLOBAL);
		pipeline->SetConstantBuffer(CBT_GLOBAL, ST_VERTEX | ST_GEOMETRY | ST_FRAGMENT, globalBuffer);

		pipeline->SetStorageImage(VOXEL_CLIPMAP_BINDING_ALBEDO, m_VoxelAlbedo->GetFrameBuffer(), PF_UNKNOWN);
		pipeline->SetStorageImage(VOXEL_CLIPMAP_BINDING_NORMAL, m_VoxelNormal->GetFrameBuffer(), PF_UNKNOWN);
		pipeline->SetStorageImage(VOXEL_CLIPMAP_BINDING_EMISSION, m_VoxelEmissive->GetFrameBuffer(), PF_UNKNOWN);
		pipeline->SetStorageImage(VOXEL_CLIPMAP_BINDING_RADIANCE, m_VoxelRadiance->GetFrameBuffer(), PF_UNKNOWN);
		pipeline->SetStorageImage(VOXEL_CLIPMAP_BINDING_VISIBILITY, m_VoxelVisibility->GetFrameBuffer(), PF_UNKNOWN);

		pipeline->SetSampler(VOXEL_CLIPMAP_BINDING_DIFFUSE_MAP, m_VoxelNormal->GetFrameBuffer(), m_LinearSampler);

		pipeline->Init();
	}

	m_VoxelDrawVertexData.vertexCount = (uint32_t)(m_VolumeDimension * m_VolumeDimension * m_VolumeDimension);
	m_VoxelDrawVertexData.vertexStart = 0;
}

void KClipmapVoxilzer::SetupVoxelReleatedData()
{
	m_VoxelRenderPassTarget->InitFromColor(m_VolumeDimension, m_VolumeDimension, 1, 1, PF_R8_UNORM);
	m_VoxelRenderPass->UnInit();
	m_VoxelRenderPass->SetColorAttachment(0, m_VoxelRenderPassTarget->GetFrameBuffer());
	m_VoxelRenderPass->SetClearColor(0, { 0.0f, 0.0f, 0.0f, 0.0f });
	m_VoxelRenderPass->SetOpColor(0, LO_LOAD, SO_STORE);
	m_VoxelRenderPass->Init();

	m_CloestSampler->SetAddressMode(AM_REPEAT, AM_REPEAT, AM_REPEAT);
	m_CloestSampler->SetFilterMode(FM_NEAREST, FM_NEAREST);
	m_CloestSampler->Init(0, 0);

	m_LinearSampler->SetAddressMode(AM_REPEAT, AM_REPEAT, AM_REPEAT);
	m_LinearSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_LinearSampler->Init(0, 0);

	SetupVoxelBuffer();
	SetupVoxelPipeline();
	SetupVoxelDrawPipeline();
}

void KClipmapVoxilzer::SetupLightPassPipeline()
{ 	
	KRenderGlobal::ImmediateCommandList.BeginRecord();
	KRenderGlobal::ImmediateCommandList.Transition(m_LightPassTarget->GetFrameBuffer(), PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
	KRenderGlobal::ImmediateCommandList.Transition(m_LightComposeTarget->GetFrameBuffer(), PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT, PIPELINE_STAGE_FRAGMENT_SHADER, IMAGE_LAYOUT_COLOR_ATTACHMENT, IMAGE_LAYOUT_SHADER_READ_ONLY);
	KRenderGlobal::ImmediateCommandList.EndRecord();

	m_LightDebugDrawer.Init(m_LightComposeTarget->GetFrameBuffer(), 0, 0, 1, 1);

	{
		IKPipelinePtr& pipeline = m_LightPassPipeline;
		pipeline->SetVertexBinding(KRenderGlobal::QuadDataProvider.GetVertexFormat(), KRenderGlobal::QuadDataProvider.GetVertexFormatArraySize());
		pipeline->SetShader(ST_VERTEX, *m_QuadVS);
		pipeline->SetShader(ST_FRAGMENT, *m_LightPassFS);

		pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		pipeline->SetBlendEnable(false);
		pipeline->SetCullMode(CM_NONE);
		pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
		pipeline->SetPolygonMode(PM_FILL);
		pipeline->SetColorWrite(true, true, true, true);
		pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);

		IKUniformBufferPtr voxelBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_VOXEL_CLIPMAP);
		pipeline->SetConstantBuffer(CBT_VOXEL_CLIPMAP, ST_VERTEX | ST_GEOMETRY | ST_FRAGMENT, voxelBuffer);

		IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
		pipeline->SetConstantBuffer(CBT_CAMERA, ST_VERTEX | ST_GEOMETRY | ST_FRAGMENT, cameraBuffer);

		IKUniformBufferPtr globalBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_GLOBAL);
		pipeline->SetConstantBuffer(CBT_GLOBAL, ST_VERTEX | ST_GEOMETRY | ST_FRAGMENT, globalBuffer);

		pipeline->SetSampler(VOXEL_CLIPMAP_BINDING_GBUFFER_RT0,
			KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetClosestSampler(),
			true);
		pipeline->SetSampler(VOXEL_CLIPMAP_BINDING_GBUFFER_RT1,
			KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET1)->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetClosestSampler(),
			true);
		pipeline->SetSampler(VOXEL_CLIPMAP_BINDING_GBUFFER_RT2,
			KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET2)->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetClosestSampler(),
			true);
		pipeline->SetSampler(VOXEL_CLIPMAP_BINDING_GBUFFER_RT3,
			KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET3)->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetClosestSampler(),
			true);

		pipeline->SetSampler(VOXEL_CLIPMAP_BINDING_VISIBILITY, m_VoxelVisibility->GetFrameBuffer(), m_LinearSampler, false);
		pipeline->SetSampler(VOXEL_CLIPMAP_BINDING_RADIANCE, m_VoxelRadiance->GetFrameBuffer(), m_LinearSampler, false);

		pipeline->Init();
	}

	{
		IKPipelinePtr& pipeline = m_LightComposePipeline;
		pipeline->SetVertexBinding(KRenderGlobal::QuadDataProvider.GetVertexFormat(), KRenderGlobal::QuadDataProvider.GetVertexFormatArraySize());
		pipeline->SetShader(ST_VERTEX, *m_QuadVS);
		pipeline->SetShader(ST_FRAGMENT, *m_LightComposeFS);

		pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		pipeline->SetBlendEnable(false);
		pipeline->SetCullMode(CM_NONE);
		pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
		pipeline->SetPolygonMode(PM_FILL);
		pipeline->SetColorWrite(true, true, true, true);
		pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, true, true);

		pipeline->SetSampler(SHADER_BINDING_TEXTURE0,
			m_LightPassTarget->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetClosestSampler(),
			true);
		pipeline->SetSampler(SHADER_BINDING_TEXTURE1,
			KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetClosestSampler(),
			true);

		pipeline->Init();
	}
}

void KClipmapVoxilzer::OnSceneChanged(EntitySceneOp op, IKEntity* entity)
{
	IKRenderComponent* render = nullptr;
	if (!entity->GetComponent(CT_RENDER, &render) || render->IsUtility())
	{
		return;
	}
	m_VoxelEmpty = true;
}

bool KClipmapVoxilzer::DebugRender(IKRenderPassPtr renderPass, KRHICommandList& commandList)
{
	return m_LightDebugDrawer.Render(renderPass, commandList);
}

bool KClipmapVoxilzer::Init(IKRenderScene* scene, const KCamera* camera, uint32_t dimension, uint32_t levelCount, float baseVoxelSize, uint32_t width, uint32_t height, float ratio)
{
	UnInit();

	m_Scene = scene;
	m_Camera = camera;
	m_ScreenRatio = ratio;

	m_VolumeDimension = dimension;
	m_BaseVoxelSize = (float)baseVoxelSize;
	m_ClipLevelCount = levelCount;

	m_ClipmapVolumeDimensionX = m_VolumeDimension;
	m_ClipmapVolumeDimensionY = m_VolumeDimension * m_ClipLevelCount;
	m_ClipmapVolumeDimensionZ = m_VolumeDimension;

	if (m_VoxelBorderEnable)
	{
		m_ClipmapVolumeDimensionX += 2 * m_BorderSize;
		m_ClipmapVolumeDimensionY += 2 * m_ClipLevelCount * m_BorderSize;
		m_ClipmapVolumeDimensionZ += 2 * m_BorderSize;
	}

	m_ClipmapVolumeDimensionX6Face = m_ClipmapVolumeDimensionX * 6;

	KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "voxel/quad.vert", m_QuadVS, KRenderGlobal::EnableAsyncShaderCompile);
	KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "voxel/clipmap/lighting/light_pass.frag", m_LightPassFS, KRenderGlobal::EnableAsyncShaderCompile);
	KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "voxel/clipmap/lighting/light_compose.frag", m_LightComposeFS, KRenderGlobal::EnableAsyncShaderCompile);

	IKRenderDevice* renderDevice = KRenderGlobal::RenderDevice;

	renderDevice->CreateRenderTarget(m_StaticFlag);
	renderDevice->CreateRenderTarget(m_VoxelAlbedo);
	renderDevice->CreateRenderTarget(m_VoxelNormal);
	renderDevice->CreateRenderTarget(m_VoxelEmissive);
	renderDevice->CreateRenderTarget(m_VoxelRadiance);
	renderDevice->CreateRenderTarget(m_VoxelRadianceSource);
	renderDevice->CreateRenderTarget(m_VoxelVisibility);

	renderDevice->CreateComputePipeline(m_ClearRegionPipeline);

	renderDevice->CreateComputePipeline(m_ClearRadiancePipeline);
	renderDevice->CreateComputePipeline(m_InjectRadiancePipeline);
	renderDevice->CreateComputePipeline(m_InjectPropagationPipeline);
	renderDevice->CreateComputePipeline(m_CopyRadiancePipeline);
	renderDevice->CreateComputePipeline(m_DownSampleRadianceSourcePipeline);
	renderDevice->CreateComputePipeline(m_WrapRadianceSourceBorderPipeline);

	renderDevice->CreateComputePipeline(m_DownSampleVisibilityPipeline);
	renderDevice->CreateComputePipeline(m_DownSampleRadiancePipeline);

	renderDevice->CreateComputePipeline(m_WrapRadianceBorderPipeline);

	renderDevice->CreatePipeline(m_LightPassPipeline);
	renderDevice->CreatePipeline(m_LightComposePipeline);
	renderDevice->CreatePipeline(m_VoxelDrawPipeline);
	renderDevice->CreatePipeline(m_VoxelWireFrameDrawPipeline);

	renderDevice->CreateSampler(m_CloestSampler);
	renderDevice->CreateSampler(m_LinearSampler);

	renderDevice->CreateRenderTarget(m_VoxelRenderPassTarget);
	renderDevice->CreateRenderPass(m_VoxelRenderPass);

	renderDevice->CreateRenderTarget(m_LightPassTarget);
	renderDevice->CreateRenderTarget(m_LightComposeTarget);
	renderDevice->CreateRenderPass(m_LightPassRenderPass);
	renderDevice->CreateRenderPass(m_LightComposeRenderPass);

	const glm::vec3& cameraPos = m_Camera->GetPosition();
	for (uint32_t i = 0; i < m_ClipLevelCount; ++i)
	{
		KClipmapVoxilzerLevel newLevel = KClipmapVoxilzerLevel(this, i);
		glm::ivec3 pos = newLevel.WorldPositionToClipCoord(cameraPos);
		pos -= glm::ivec3(newLevel.GetExtent() / 2);
		newLevel.SetMinPosition(pos);
		m_ClipLevels.push_back(newLevel);
	}

	SetupVoxelReleatedData();
	Resize(width, height);

	m_Scene->RegisterEntityObserver(&m_OnSceneChangedFunc);

	return true;
}

bool KClipmapVoxilzer::UnInit()
{
	if (m_Scene)
	{
		m_Scene->UnRegisterEntityObserver(&m_OnSceneChangedFunc);
	}
	m_Scene = nullptr;
	m_Camera = nullptr;

	m_LightDebugDrawer.UnInit();

	m_VoxelDrawVS.Release();
	m_VoxelDrawGS.Release();
	m_VoxelWireFrameDrawGS.Release();
	m_VoxelDrawFS.Release();

	m_QuadVS.Release();
	m_LightPassFS.Release();
	m_LightComposeFS.Release();

	SAFE_UNINIT(m_VoxelRenderPass);
	SAFE_UNINIT(m_VoxelRenderPassTarget);

	SAFE_UNINIT(m_LightPassTarget);
	SAFE_UNINIT(m_LightComposeTarget);
	SAFE_UNINIT(m_LightPassRenderPass);
	SAFE_UNINIT(m_LightComposeRenderPass);

	SAFE_UNINIT(m_VoxelDrawPipeline);
	SAFE_UNINIT(m_VoxelWireFrameDrawPipeline);

	SAFE_UNINIT(m_LightPassPipeline);
	SAFE_UNINIT(m_LightComposePipeline);

	SAFE_UNINIT(m_CloestSampler);
	SAFE_UNINIT(m_LinearSampler);

	SAFE_UNINIT(m_InjectPropagationPipeline);
	SAFE_UNINIT(m_CopyRadiancePipeline);
	SAFE_UNINIT(m_DownSampleRadianceSourcePipeline);
	SAFE_UNINIT(m_WrapRadianceSourceBorderPipeline);
	SAFE_UNINIT(m_InjectRadiancePipeline);
	SAFE_UNINIT(m_ClearRadiancePipeline);
	SAFE_UNINIT(m_ClearRegionPipeline);
	SAFE_UNINIT(m_DownSampleVisibilityPipeline);
	SAFE_UNINIT(m_DownSampleRadiancePipeline);
	SAFE_UNINIT(m_WrapRadianceBorderPipeline);

	SAFE_UNINIT(m_StaticFlag);
	SAFE_UNINIT(m_VoxelAlbedo);
	SAFE_UNINIT(m_VoxelNormal);
	SAFE_UNINIT(m_VoxelEmissive);
	SAFE_UNINIT(m_VoxelRadiance);
	SAFE_UNINIT(m_VoxelRadianceSource);
	SAFE_UNINIT(m_VoxelVisibility);

	m_ClipLevels.clear();
	m_VoxelEmpty = true;
	m_LastLightRevision = 0;
	m_LastMaterialRevision = 0;

	return true;
}