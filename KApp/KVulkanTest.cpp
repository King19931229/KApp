#define MEMORY_DUMP_DEBUG
#include "KEngine/Interface/IKEngine.h"
#include "KRender/Interface/IKRenderWindow.h"
#include "KRender/Interface/IKComputePipeline.h"
#include "KRender/Interface/IKRenderTarget.h"

#include "KBase/Interface/Entity/IKEntityManager.h"
#include "KBase/Interface/Component/IKComponentManager.h"
#include "KBase/Interface/Component/IKRenderComponent.h"
#include "KBase/Interface/Component/IKDebugComponent.h"
#include "KBase/Interface/Component/IKLightComponent.h"
#include "KBase/Interface/Component/IKTransformComponent.h"
#include "KBase/Interface/Component/IKUserComponent.h"

#include "KBase/Publish/KMath.h"
#include "KBase/Publish/KCommandLine.h"
#include "KBase/Publish/KStringUtil.h"
#include "KRender/Publish/KRenderApplication.h"
#include "KBase/Interface/IKFileSystem.h"
#include "KBase/Interface/IKAssetLoader.h"
#include "KBase/Publish/Mesh/KMeshSimplification.h"
#include "KBase/Publish/Mesh/KVirtualGeometryBuilder.h"
#include "KBase/Publish/Mesh/KMeshProcessor.h"
#include "KBase/Interface/Task/IKTaskGraph.h"
#include "imgui.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <random>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#undef near
#undef far
#undef CM_NONE
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

void InitQEM(IKEnginePtr engine)
{
	struct ModelInfo
	{
		const char* path;
		const char* ext;
		const float scale;
	};

	static const ModelInfo modelInfos[] =
	{
		{ "Models/scenes/torusknot.gltf", ".gltf", 1.0f},
		{ "Models/OBJ/small_bunny.obj", ".obj", 1000.0f },
		{ "Models/OBJ/small_bunny2.obj", ".obj", 1000.0f },
		{ "Models/OBJ/dragon.obj", ".obj", 100.0f },
		{ "Models/OBJ/armadillo.obj", ".obj", 100.0f },
		{ "Models/OBJ/tyra.obj", ".obj", 1000.0f },
		{ "Models/GLTF/DamagedHelmet/glTF-Embedded/DamagedHelmet.gltf", ".gltf", 100.0f },
		{ "Models/glTF-Sample-Models/2.0/SciFiHelmet/glTF/SciFiHelmet.gltf", ".gltf", 100.0f }
	};

#if 0
	static IKEntityPtr entity = nullptr;

	static KMeshRawData userData;
	static bool initUserData = false;
	static const uint32_t fileIndex = 3;
	static const char* filePath = modelInfos[fileIndex].path;
	static const char* fileExt = modelInfos[fileIndex].ext;
	static const float scale = modelInfos[fileIndex].scale;

	static std::vector<KMeshRawData::Material> originalMats;

	static KMeshSimplification simplification;
	static KVirtualGeometryBuilder clusterBuilder;

	if (!initUserData)
	{
		IKAssetLoaderPtr loader = KAssetLoader::GetLoader(fileExt);
		if (loader)
		{
			KAssetImportOption option;
			option.components.push_back({ AVC_POSITION_3F, AVC_NORMAL_3F, AVC_UV_2F });
			option.components.push_back({ AVC_COLOR0_3F });
			if (loader->Import(filePath, option, userData))
			{
				userData.components = option.components;

				std::vector<KMeshProcessorVertex> vertices;
				std::vector<uint32_t> indices;
				std::vector<uint32_t> materialIndices;

				KMeshProcessor::ConvertForMeshProcessor(userData, vertices, indices, materialIndices);
				for (size_t partIndex = 0; partIndex < userData.parts.size(); ++partIndex)
				{
					originalMats.push_back(userData.parts[partIndex].material);
				}

#define DEBUG_MULTI_MATERIAL 1
#if DEBUG_MULTI_MATERIAL
				const uint32_t maxMaterialCount = 6;
				for (size_t i = 0; i < materialIndices.size(); ++i)
				{
					materialIndices[i] = rand() % maxMaterialCount;
				}
				for (size_t i = originalMats.size(); i < maxMaterialCount; ++i)
				{
					originalMats.push_back(originalMats[0]);
				}
#endif
				simplification.Init(vertices, indices, materialIndices, 1, 3);
				//clusterBuilder.Build(vertices, indices, materialIndices);
				// std::vector<KMeshProcessorVertex> newVertices;
				// std::vector<uint32_t> newIndices;
				// clusterBuilder.ColorDebugCluster(0, newVertices, newIndices);
				// KMeshProcessor::ConvertFromMeshProcessor(userData, newVertices, newIndices, originalMats);
			}
		}

		std::string fileName, name, ext;
		KFileTool::FileName(filePath, fileName);
		KFileTool::SplitExt(fileName, name, ext);

		std::string folder = "D:/Debug/" + name + "/";
		KFileTool::CreateFolder(folder, true);
		clusterBuilder.DumpClusterInformation(folder);
		clusterBuilder.DumpClusterAsOBJ(folder + "/clusters");
		clusterBuilder.DumpClusterGroupAsOBJ(folder + "/clusterGroups");

		initUserData = true;
	}

	static IKUserComponent::TickFunction Tick = []()
	{

	};

	auto scene = engine->GetRenderCore()->GetRenderScene();

	static KRenderCoreInitCallback InitModel = [scene]()
	{
		entity = KECS::EntityManager->CreateEntity();
		IKComponentBase* component = nullptr;
		if (entity->RegisterComponent(CT_RENDER, &component))
		{
			((IKRenderComponent*)component)->InitAsUserData(userData, "qem", false);
		}
		if (entity->RegisterComponent(CT_TRANSFORM, &component))
		{
			//((IKTransformComponent*)component)->SetPosition(glm::vec3(1000));
			((IKTransformComponent*)component)->SetScale(glm::vec3(scale));
		}
		/*
		if (entity->RegisterComponent(CT_DEBUG, &component))
		{
			std::vector<KAABBBox> bvhBounds;
			clusterBuilder.GetAllBVHBounds(bvhBounds);
			for (KAABBBox& bound : bvhBounds)
			{
				bound = bound.Transform(glm::scale(glm::mat4(1), glm::vec3(scale)));
				KMeshBoxInfo boxInfo;
				boxInfo.transform = glm::translate(glm::mat4(1), bound.GetCenter());
				boxInfo.halfExtend = bound.GetExtend() * 0.5f;
				((IKDebugComponent*)component)->AddDebugPart(KDebugUtility::CreateBox(boxInfo), glm::vec4(0, 0, 1, 1));

				KMeshCubeInfo cubeInfo;
				cubeInfo.transform = glm::translate(glm::mat4(1), bound.GetCenter());
				cubeInfo.halfExtend = bound.GetExtend() * 0.5f;
				((IKDebugComponent*)component)->AddDebugPart(KDebugUtility::CreateCube(cubeInfo), glm::vec4(0.3f, 0.3f, 0.3f, 0.02f));
			}
		}
		*/
		if (entity->RegisterComponent(CT_USER, &component))
		{
			((IKUserComponent*)component)->SetPostTick(&Tick);
		}
		scene->Add(entity.get());
	};

	static KRenderCoreUIRenderCallback UI = [engine]()
	{
		ImGui::Begin("QEM", nullptr, ImGuiWindowFlags_AlwaysAutoResize);

		enum
		{
			DebugVirtualGeometry = 0,
			DebugSimplification,
			DebugCluster,
			DebugDAGCut
		};

		static uint32_t selectedOption = DebugVirtualGeometry;

		if (ImGui::RadioButton("DebugVirtualGeometry", selectedOption == DebugVirtualGeometry))
		{
			selectedOption = DebugVirtualGeometry;
		}

		if (ImGui::RadioButton("DebugSimplification", selectedOption == DebugSimplification))
		{
			selectedOption = DebugSimplification;
		}
		static int32_t targetCount = 0;
		ImGui::SliderInt("TargetCount", &targetCount, std::max(simplification.GetMaxVertexCount() - 1000000, simplification.GetMinVertexCount()), std::min(simplification.GetMaxVertexCount(), simplification.GetMaxVertexCount()));
		// ImGui::SliderInt("TargetCount", &targetCount, 8194, 8214);

		if (ImGui::RadioButton("DebugCluster", selectedOption == DebugCluster))
		{
			selectedOption = DebugCluster;
		}
		static bool debugAsGroup = false;
		static int32_t targetLevel = 0;
		ImGui::Checkbox("DebugAsGroup", &debugAsGroup);
		ImGui::SliderInt("TargetLevel", &targetLevel, 0, (int)(clusterBuilder.GetLevelNum() - 1));

		if (ImGui::RadioButton("DebugDAGCut", selectedOption == DebugDAGCut))
		{
			selectedOption = DebugDAGCut;
		}
		static bool updateDebugDAGCut = false;
		static int32_t targetTriangleNum = 0;
		static float targetError = 0;
		ImGui::Checkbox("UpdateDebugDAGCut", &updateDebugDAGCut);
		ImGui::SliderInt("TargetTriangleNum", &targetTriangleNum, (int)clusterBuilder.GetMinTriangleNum(), (int)clusterBuilder.GetMaxTriangleNum());
		ImGui::SliderFloat("TargetError", &targetError, 0, clusterBuilder.GetMaxError());

		IKRenderComponent* renderComponent = nullptr;
		IKTransformComponent* transformComponent = nullptr;
		if (entity->GetComponent(CT_RENDER, &renderComponent) && entity->GetComponent(CT_TRANSFORM, &transformComponent))
		{
			if (initUserData)
			{
				static float boundingScale = 1;
				ImGui::SliderFloat("BoundingScale", &boundingScale, 1.0f, 5.0f);

				KAABBBox bound;
				renderComponent->GetLocalBound(bound);
				bound = bound.Transform(transformComponent->GetFinal());

				KCamera* camera = engine->GetRenderCore()->GetCamera();
				glm::vec3 center = bound.GetCenter();

				float radius = std::max(1e-6f, boundingScale * glm::length(bound.GetExtend()) * 0.5f);
				glm::vec4 centerInView = camera->GetViewMatrix() * glm::vec4(center, 1.0f);
				
				float dis = glm::length(glm::vec3(centerInView.x, centerInView.y, centerInView.z));
				float z = -centerInView.z;
				float near = camera->GetNear();
				float zMin = std::max(z - radius, near);
				float zMax = std::max(z + radius, near);

				uint32_t w = 0, h = 0;
				engine->GetRenderCore()->GetRenderWindow()->GetSize(w, h);

				float lodScale = h / camera->GetHeight();

				float minScale = 0.0f, maxScale = 0.0f;

				if (z + radius <= near)
				{
					minScale = 0.0f;
					maxScale = 0.0f;
				}
				else
				{
					float x = abs(centerInView.x);
					float y = abs(centerInView.y);
					float t = 0;

					t = y / dis;
					t = sqrt(1.0f - t * t);
					float cosY = t;
					ImGui::LabelText("CosY", "%f", cosY);

					t = x / dis;
					t = sqrt(1.0f - t * t);
					float cosX = t;
					ImGui::LabelText("CosX", "%f", cosX);

					float h = 0, w = 0;

					h = cosY * (near * radius) / zMin;
					w = cosX * camera->GetAspect() * h;
					minScale = radius / std::max(h, w);

					h = cosY * (near * radius) / zMax;
					w = cosX * camera->GetAspect() * h;
					maxScale = radius / std::min(h, w);
				}

				ImGui::LabelText("MinScale", "%f", minScale);
				ImGui::LabelText("MaxScale", "%f", maxScale);

				ImGui::LabelText("LodScale", "%f", lodScale);

				ImGui::LabelText("MinScale/LodScale", "%f", minScale / lodScale);
				ImGui::LabelText("MaxScale/LodScale", "%f", maxScale / lodScale);

				static KMeshRawData result;
				static std::vector<KMeshProcessorVertex> vertices;
				static std::vector<uint32_t> indices;
				static std::vector<uint32_t> materalIndices;

				if (selectedOption == DebugVirtualGeometry)
				{
					renderComponent->InitAsVirtualGeometry(userData, "vg");
				}
				else if (selectedOption == DebugSimplification)
				{
					static float error = 0;
					if (targetCount != simplification.GetCurVertexCount() && simplification.Simplify(MeshSimplifyTarget::VERTEX, targetCount, vertices, indices, materalIndices, error))
					{
						if (KMeshProcessor::ConvertFromMeshProcessor(result, vertices, indices, materalIndices, originalMats))
						{
							if (KMeshProcessor::CalcTBN(vertices, indices))
							{
								renderComponent->InitAsUserData(result, "qem", false);
							}
						}
					}
					ImGui::LabelText("Error", "%f", error);
				}
				else if (selectedOption == DebugCluster)
				{
					static int32_t currentTargetLevel = -1;
					static bool currentDebugAsGroup = false;
					if (currentTargetLevel != targetLevel || currentDebugAsGroup != debugAsGroup)
					{
						if (debugAsGroup)
						{
							clusterBuilder.ColorDebugClusterGroup(targetLevel, vertices, indices, materalIndices);
						}
						else
						{
							clusterBuilder.ColorDebugCluster(targetLevel, vertices, indices, materalIndices);
						}
						if (KMeshProcessor::ConvertFromMeshProcessor(result, vertices, indices, materalIndices, originalMats))
						{
							if (KMeshProcessor::CalcTBN(vertices, indices))
							{
								renderComponent->InitAsUserData(result, "cluster", false);
							}
						}
						currentTargetLevel = targetLevel;
						currentDebugAsGroup = debugAsGroup;
					}
				}
				else if (selectedOption == DebugDAGCut)
				{
					static uint32_t currentTargetTriangleNum = std::numeric_limits<uint32_t>::max();
					static float currentTargetError = -1;
					if (updateDebugDAGCut)
					{
						clusterBuilder.ColorDebugDAGCut(targetTriangleNum, targetError, vertices, indices, materalIndices, currentTargetTriangleNum, currentTargetError);
						if (KMeshProcessor::ConvertFromMeshProcessor(result, vertices, indices, materalIndices, originalMats))
						{
							if (KMeshProcessor::CalcTBN(vertices, indices))
							{
								renderComponent->InitAsUserData(result, "cluster", false);
							}
						}
						updateDebugDAGCut = false;
					}
				}
			}
		}
		ImGui::End();
	};
	engine->GetRenderCore()->RegisterUIRenderCallback(&UI);
#else
	IKRenderScene* scene = engine->GetRenderCore()->GetRenderScene();

	static KRenderCoreInitCallback InitModel = [scene]()
	{
		bool initUserData = false;

		std::vector<IKEntityPtr> entites;
		for (uint32_t fileIndex = 0; fileIndex < 1; ++fileIndex)
		{
			KMeshRawData userData;
			const char* filePath = modelInfos[fileIndex].path;
			const char* fileExt = modelInfos[fileIndex].ext;
			const float scale = modelInfos[fileIndex].scale;

			std::vector<KMeshRawData::Material> originalMats;

			IKAssetLoaderPtr loader = KAssetLoader::GetLoader(fileExt);

			KAssetImportOption option;
			option.components.push_back({ AVC_POSITION_3F, AVC_NORMAL_3F, AVC_UV_2F });
			option.components.push_back({ AVC_COLOR0_3F });
			if (loader->Import(filePath, option, userData))
			{
				userData.components = option.components;
				for (auto& part : userData.parts)
				{
					part.material.alphaMode = MAM_BLEND;
				}
			}

			const uint32_t count = 5;
			for (uint32_t i = 0; i < count; ++i)
			{
				for (uint32_t j = 0; j < count; ++j)
				{
					for (uint32_t k = 0; k < count; ++k)
					{
						IKEntityPtr entity = KECS::EntityManager->CreateEntity();
						IKComponentBase* component = nullptr;
						if (entity->RegisterComponent(CT_RENDER, &component))
						{
							bool opaque = i == 0 && j == 0 && k == 0;
							//((IKRenderComponent*)component)->InitAsVirtualGeometry(userData, "vg" + std::to_string(fileIndex));
							for (auto& part : userData.parts)
							{
								if (opaque)
								{
									part.material.alphaMode = MAM_MASK;
								}
								else
								{
									part.material.alphaMode = MAM_BLEND;
								}
							}
							((IKRenderComponent*)component)->InitAsUserData(userData, "test" + std::to_string(opaque), false);
						}
						if (entity->RegisterComponent(CT_TRANSFORM, &component))
						{
							((IKTransformComponent*)component)->SetScale(glm::vec3(scale * (1.0f + (float)i / 30.0f)));
						}
						KAABBBox bound;
						entity->GetBound(bound);
						if (entity->GetComponent(CT_TRANSFORM, &component))
						{
							((IKTransformComponent*)component)->SetPosition(glm::vec3(i * bound.GetExtend().x, j * bound.GetExtend().y, k * bound.GetExtend().z));
						}
						if (entity->RegisterComponent(CT_USER, &component))
						{
							((IKUserComponent*)component)->SetTick([scene, entity](float dt)
							{
								IKTransformComponent* transform = nullptr;
								entity->GetComponent<IKTransformComponent>(CT_TRANSFORM, &transform);
								if (transform)
								{
									glm::quat detRotQuat = glm::angleAxis(dt * 3.0f / glm::pi<float>(), glm::vec3(0, 1, 0));
									glm::quat newRot = detRotQuat * transform->GetRotateQuat();
									transform->SetRotateQuat(newRot);
								}
							});
						}
						scene->Add(entity.get());
						entites.push_back(entity);
					}
				}
			}
		}
		/*
		for (size_t i = 0; i < entites.size() / 2; ++i)
		{
			scene->Remove(entites[i].get());
			entites[i]->UnRegisterAllComponent();
			KECS::EntityManager->ReleaseEntity(entites[i]);
		}
		*/
	};
#endif
	if (engine->GetRenderCore()->IsInit())
	{
	//	InitModel();
	}
	else
	{
		engine->GetRenderCore()->RegisterInitCallback(&InitModel);
	}
}

namespace
{
	constexpr char ExampleSceneDirectory[] = "Models/scenes";
	constexpr char KhronosSampleDirectory[] = "Models/glTF-Sample-Models/2.0";
	constexpr float ExampleSceneSize = 1000.0f;
	constexpr int NoScene = -1;
	constexpr int StartupScene = -2;

	enum AlchemyPreset
	{
		AP_NONE = 0,
		AP_GI_ALCHEMY_LAB,
		AP_REFLECTION_ALCHEMY_LAB,
		AP_GTA3_CITY_LIGHTS,
		AP_GTA3_CHAOS_ALCHEMY,
		AP_EMISSIVE_ROOM,
		AP_MULTI_LIGHT_COMBO,
		AP_POINT_RGB_SHADOWS,
		AP_SPOT_CONE_SHADOWS,
		AP_RECT_AREA_LTC,
		AP_DIRECTIONAL_SUN_CSM,
		AP_TRANSLUCENT_MULTILIGHT,
		AP_THIN_WALL_LEAK_TEST,
		AP_STRESS_256_LIGHTS,
		AP_STRESS_1024_LOCAL_LIGHTS,
	};

	struct AlchemyPresetInfo
	{
		AlchemyPreset preset;
		const char* relativePath;
		const char* label;
	};

	constexpr int AlchemyPresetCount = 14;
	const AlchemyPresetInfo AlchemyPresets[AlchemyPresetCount] =
	{
		{ AP_GI_ALCHEMY_LAB,           "",                                     "GI Alchemy / Master Regression Lab (6-Bay Torture Arena)" },
		{ AP_REFLECTION_ALCHEMY_LAB,   "",                                     "Reflection Alchemy / RTR & Hybrid Lab (5-Bay Torture Arena)" },
		{ AP_GTA3_CITY_LIGHTS,         "GTA3/LibertyCity.glb",                 "GTA3 / Liberty City — Living City Lights & Neon (Full Map)" },
		{ AP_GTA3_CHAOS_ALCHEMY,       "GTA3/LibertyCity.glb",                 "GTA3 / Chaos Alchemy Stress Lab (24 Wild Lights + 12 Emissives + 8 Movers)" },
		{ AP_EMISSIVE_ROOM,            "LightingAlchemy/EmissiveRoom.gltf",    "Lighting Alchemy / Emissive Room (Zero-Light HDR GI)" },
		{ AP_MULTI_LIGHT_COMBO,        "LightingAlchemy/AlchemyRoom.gltf",     "Lighting Alchemy / Multi-Light Combo (Point + Spot + Area)" },
		{ AP_POINT_RGB_SHADOWS,        "LightingAlchemy/AlchemyRoom.gltf",     "Lighting Alchemy / 3 RGB Point Lights + Cube Shadows" },
		{ AP_SPOT_CONE_SHADOWS,        "LightingAlchemy/AlchemyRoom.gltf",     "Lighting Alchemy / 2 Spot Lights + Cone Shadows" },
		{ AP_RECT_AREA_LTC,            "LightingAlchemy/AlchemyRoom.gltf",     "Lighting Alchemy / Rect Area Light (LTC Roughness Sweep)" },
		{ AP_DIRECTIONAL_SUN_CSM,      "LightingAlchemy/AlchemyRoom.gltf",     "Lighting Alchemy / Directional Sun + CSM" },
		{ AP_TRANSLUCENT_MULTILIGHT,   "LightingAlchemy/TranslucentRoom.gltf", "Lighting Alchemy / Translucent Multi-Light Glass" },
		{ AP_THIN_WALL_LEAK_TEST,      "LightingAlchemy/LeakTestRoom.gltf",    "Lighting Alchemy / Thin-Wall Anti-Leak Test (0.22m)" },
		{ AP_STRESS_256_LIGHTS,        "LightingAlchemy/AlchemyRoom.gltf",     "Lighting Alchemy / 256 Dynamic Lights Stress (Tiled/Clustered)" },
		{ AP_STRESS_1024_LOCAL_LIGHTS, "LightingAlchemy/AlchemyRoom.gltf",     "Lighting Alchemy / 1024 Localized Lights Stress (Tiled 2.5D)" },
	};

	constexpr int ReflectionShowcaseSceneCount = 1;
	const char* ReflectionShowcaseScenePaths[ReflectionShowcaseSceneCount] =
	{
		"RTReflectionShowcase/AlphaFoliageReflection/AlphaFoliageReflection.gltf"
	};
	const char* ReflectionShowcaseSceneLabels[ReflectionShowcaseSceneCount] =
	{
		"Reflection Showcase / Alpha Foliage"
	};
	constexpr int GiBenchmarkSceneCount = 4;
	const char* GiBenchmarkScenePaths[GiBenchmarkSceneCount] =
	{
		"GIBenchmark/CornellBox.gltf",
		"GIBenchmark/CornellBoxGlossy.gltf",
		"GIBenchmark/RGBLightGallery.gltf",
		"sponza/Sponza01.gltf"
	};
	const char* GiBenchmarkSceneLabels[GiBenchmarkSceneCount] =
	{
		"GI Benchmark / Cornell Box",
		"GI Benchmark / Cornell Box Glossy Spheres",
		"GI Benchmark / RGB Light Gallery",
		"GI Benchmark / Sponza Atrium"
	};

	struct ExampleSceneAsset
	{
		std::string label;
		std::string resourcePath;
		AlchemyPreset alchemyPreset = AP_NONE;
	};

	glm::vec3 SafeNormalizeVec3(const glm::vec3& v, const glm::vec3& fallback)
	{
		const float lenSq = glm::dot(v, v);
		if (lenSq > 1e-10f)
			return v * (1.0f / std::sqrt(lenSq));
		return fallback;
	}

	glm::mat3 MakeLightRotationFromForward(const glm::vec3& forwardDir)
	{
		const glm::vec3 fwd = SafeNormalizeVec3(forwardDir, glm::vec3(0.0f, -1.0f, 0.0f));
		const glm::vec3 upRef = (std::abs(fwd.y) > 0.99f) ? glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
		const glm::vec3 right = SafeNormalizeVec3(glm::cross(fwd, upRef), glm::vec3(1.0f, 0.0f, 0.0f));
		const glm::vec3 up = SafeNormalizeVec3(glm::cross(right, fwd), glm::vec3(0.0f, 1.0f, 0.0f));
		return glm::mat3(right, up, -fwd);
	}

	void ReleaseSceneEntity(IKEntityPtr& entity);

	void AddAlchemyLight(IKScene& scene, const std::string& name, const KLightDesc& desc,
		const glm::vec3& position, const glm::vec3& forwardDir = glm::vec3(0.0f, -1.0f, 0.0f))
	{
		IKEntityPtr lightEntity = KECS::EntityManager->CreateEntity();
		IKTransformComponent* tf = nullptr;
		IKLightComponent* light = nullptr;
		if (lightEntity && lightEntity->RegisterComponent(CT_TRANSFORM, &tf) && lightEntity->RegisterComponent(CT_LIGHT, &light))
		{
			lightEntity->SetName(name);
			tf->SetStatic(false);
			tf->SetPosition(position);
			tf->SetRotateMatrix(MakeLightRotationFromForward(forwardDir));
			light->SetDesc(desc);
			if (scene.Add(lightEntity))
			{
				return;
			}
		}
		ReleaseSceneEntity(lightEntity);
	}

	void FrameAlchemyPreset(IKRenderCore& renderCore, AlchemyPreset preset, const KAABBBox& bound, float scale)
	{
		KCamera* camera = renderCore.GetCamera();
		glm::vec3 eye(0.0f, 2.00f, 6.20f);
		glm::vec3 target(0.0f, 1.55f, -0.20f);
		float fovDeg = 48.0f;
		float moveSpeed = 0.04f;

		if (preset == AP_EMISSIVE_ROOM)
		{
			eye = glm::vec3(0.0f, 1.50f, 4.20f);
			target = glm::vec3(0.0f, 1.38f, -0.20f);
			fovDeg = 48.0f;
			moveSpeed = 0.03f;
		}
		else if (preset == AP_GI_ALCHEMY_LAB)
		{
			eye = glm::vec3(16.0f, 4.2f, -42.0f);
			target = glm::vec3(-62.2f, 4.2f, -42.0f);
			camera->SetPerspective(glm::radians(50.0f), camera->GetAspect(), 0.25f, 1200.0f);
			camera->SetViewMatrix(glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f)));
			renderCore.GetCameraController()->SetSpeed(0.35f);
			return;
		}
		else if (preset == AP_REFLECTION_ALCHEMY_LAB)
		{
			eye = glm::vec3(0.0f, 16.5f, 34.0f);
			target = glm::vec3(0.0f, 3.0f, -14.0f);
			camera->SetPerspective(glm::radians(50.0f), camera->GetAspect(), 0.5f, 3000.0f);
			camera->SetViewMatrix(glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f)));
			renderCore.GetCameraController()->SetSpeed(0.6f);
			return;
		}
		else if (preset == AP_GTA3_CITY_LIGHTS || preset == AP_GTA3_CHAOS_ALCHEMY)
		{
			eye = glm::vec3(640.0f, -375.0f, -310.0f);
			target = glm::vec3(180.0f, -430.0f, 340.0f);
			camera->SetPerspective(glm::radians(45.0f), camera->GetAspect(), 2.0f, 30000.0f);
			camera->SetViewMatrix(glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f)));
			renderCore.GetCameraController()->SetSpeed(3.5f);
			return;
		}
		else if (preset == AP_THIN_WALL_LEAK_TEST)
		{
			eye = glm::vec3(-1.95f, 1.55f, 1.55f);
			target = glm::vec3(-0.11f, 1.45f, -0.35f);
			fovDeg = 52.0f;
			moveSpeed = 0.025f;
		}

		const float safeScale = (std::isfinite(scale) && scale > 0.0f) ? scale : 1.0f;
		if (safeScale != 1.0f && !bound.IsNull())
		{
			const glm::vec3 center = bound.GetCenter();
			eye = center + (eye - center) * safeScale;
			target = center + (target - center) * safeScale;
		}

		camera->SetPerspective(glm::radians(fovDeg), camera->GetAspect(), 0.05f * safeScale, 100.0f * safeScale);
		camera->SetViewMatrix(glm::lookAt(eye, target, glm::vec3(0.0f, 1.0f, 0.0f)));
		renderCore.GetCameraController()->SetSpeed(moveSpeed * safeScale);
	}

	std::string GetExampleSceneLabel(const std::string& resourceDirectory, const std::string& relativePath)
	{
		if (resourceDirectory == ExampleSceneDirectory)
		{
			for (int i = 0; i < ReflectionShowcaseSceneCount; ++i)
			{
				if (relativePath == ReflectionShowcaseScenePaths[i])
					return ReflectionShowcaseSceneLabels[i];
			}
			for (int i = 0; i < GiBenchmarkSceneCount; ++i)
			{
				if (relativePath == GiBenchmarkScenePaths[i])
					return GiBenchmarkSceneLabels[i];
			}
		}

		if (resourceDirectory == KhronosSampleDirectory)
		{
			const size_t modelEnd = relativePath.find('/');
			const size_t variantEnd = modelEnd == std::string::npos ? std::string::npos : relativePath.find('/', modelEnd + 1);
			if (modelEnd != std::string::npos && variantEnd != std::string::npos)
			{
				const std::string modelName = relativePath.substr(0, modelEnd);
				const std::string variant = relativePath.substr(modelEnd + 1, variantEnd - modelEnd - 1);
				return "glTF 2.0 / " + modelName + " / " + variant;
			}
			return "glTF 2.0 / " + relativePath;
		}
		return relativePath;
	}

	int GetShowcaseSceneOrder(const ExampleSceneAsset& asset)
	{
		if (asset.alchemyPreset != AP_NONE)
		{
			for (int i = 0; i < AlchemyPresetCount; ++i)
			{
				if (AlchemyPresets[i].preset == asset.alchemyPreset)
					return i;
			}
		}
		for (int i = 0; i < ReflectionShowcaseSceneCount; ++i)
		{
			if (asset.resourcePath == std::string(ExampleSceneDirectory) + "/" + ReflectionShowcaseScenePaths[i])
				return AlchemyPresetCount + i;
		}
		for (int i = 0; i < GiBenchmarkSceneCount; ++i)
		{
			if (asset.resourcePath == std::string(ExampleSceneDirectory) + "/" + GiBenchmarkScenePaths[i])
				return AlchemyPresetCount + ReflectionShowcaseSceneCount + i;
		}
		return AlchemyPresetCount + ReflectionShowcaseSceneCount + GiBenchmarkSceneCount;
	}

	void CollectExampleScenes(const std::string& directory, const std::string& relativeDirectory,
		const std::string& resourceDirectory, std::vector<ExampleSceneAsset>& scenes)
	{
		auto visit = [&](const char* entryName, bool isDirectory, bool isFile)
		{
			const std::string name(entryName);
			if (name == "." || name == "..")
				return;
			const std::string relativePath = relativeDirectory.empty() ? name : relativeDirectory + "/" + name;
			if (isDirectory)
			{
				if (resourceDirectory == ExampleSceneDirectory && relativePath == "LightingAlchemy")
					return;
				CollectExampleScenes(directory + "/" + name, relativePath, resourceDirectory, scenes);
			}
			else if (isFile)
			{
				const size_t dot = name.find_last_of('.');
				if (dot == std::string::npos || dot == 0)
					return;
				std::string ext = name.substr(dot);
				std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				if (ext == ".gltf" || ext == ".glb")
					scenes.push_back({ GetExampleSceneLabel(resourceDirectory, relativePath), resourceDirectory + "/" + relativePath, AP_NONE });
			}
		};

#ifdef _WIN32
		WIN32_FIND_DATAA entry;
		HANDLE search = FindFirstFileA((directory + "/*").c_str(), &entry);
		if (search == INVALID_HANDLE_VALUE)
			return;
		do
		{
			const bool isDirectory = (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
			const bool isLink = (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
			visit(entry.cFileName, isDirectory && !isLink, !isDirectory);
		} while (FindNextFileA(search, &entry));
		FindClose(search);
#else
		DIR* search = opendir(directory.c_str());
		if (!search)
			return;
		while (dirent* entry = readdir(search))
		{
			const std::string fullPath = directory + "/" + entry->d_name;
			struct stat status;
			if (lstat(fullPath.c_str(), &status) != 0)
				continue;
			const bool isDirectory = S_ISDIR(status.st_mode);
			bool isFile = S_ISREG(status.st_mode);
			if (S_ISLNK(status.st_mode))
				isFile = stat(fullPath.c_str(), &status) == 0 && S_ISREG(status.st_mode);
			visit(entry->d_name, isDirectory, isFile);
		}
		closedir(search);
#endif
	}

	std::vector<ExampleSceneAsset> FindExampleScenes()
	{
		std::vector<ExampleSceneAsset> scenes;
		IKFileSystemPtr resources = KFileSystem::Manager->GetFileSystem(FSD_RESOURCE);
		KFileSystemPtrList sources;
		if (resources)
		{
			if (resources->GetType() == FST_MULTI)
				resources->GetAllSubFileSystem(sources);
			else
				sources.push_back(resources);
		}
		for (const IKFileSystemPtr& source : sources)
		{
			if (source->GetType() != FST_NATIVE)
				continue;

			const char* directories[] = { ExampleSceneDirectory, KhronosSampleDirectory };
			for (const char* resourceDirectory : directories)
			{
				std::string fullPath;
				if (source->FullPath(resourceDirectory, fullPath))
					CollectExampleScenes(fullPath, "", resourceDirectory, scenes);
			}
		}
		for (int i = 0; i < AlchemyPresetCount; ++i)
		{
			if (!AlchemyPresets[i].relativePath || AlchemyPresets[i].relativePath[0] == '\0')
			{
				scenes.push_back({ AlchemyPresets[i].label, "", AlchemyPresets[i].preset });
			}
			else if (resources)
			{
				const std::string resPath = std::string(ExampleSceneDirectory) + "/" + AlchemyPresets[i].relativePath;
				if (resources->IsFileExist(resPath))
				{
					scenes.push_back({ AlchemyPresets[i].label, resPath, AlchemyPresets[i].preset });
				}
			}
		}
		std::sort(scenes.begin(), scenes.end(), [](const ExampleSceneAsset& left, const ExampleSceneAsset& right)
		{
			const int leftShowcaseOrder = GetShowcaseSceneOrder(left);
			const int rightShowcaseOrder = GetShowcaseSceneOrder(right);
			if (leftShowcaseOrder != rightShowcaseOrder)
				return leftShowcaseOrder < rightShowcaseOrder;
			if (left.label != right.label)
				return left.label < right.label;
			if (left.resourcePath != right.resourcePath)
				return left.resourcePath < right.resourcePath;
			return static_cast<int>(left.alchemyPreset) < static_cast<int>(right.alchemyPreset);
		});
		scenes.erase(std::unique(scenes.begin(), scenes.end(), [](const ExampleSceneAsset& left, const ExampleSceneAsset& right)
		{
			return left.resourcePath == right.resourcePath && left.alchemyPreset == right.alchemyPreset;
		}), scenes.end());
		return scenes;
	}

	void ReleaseSceneEntity(IKEntityPtr& entity)
	{
		if (!entity) return;
		entity->UnRegisterAllComponent();
		KECS::EntityManager->ReleaseEntity(entity);
	}

	void UnloadScene(IKScene& scene)
	{
		while (!scene.GetEntities().empty())
		{
			IKEntityPtr entity = *scene.GetEntities().begin();
			scene.Remove(entity);
			ReleaseSceneEntity(entity);
		}
		scene.DestroyTerrain();
	}

	void FrameScene(IKRenderCore& renderCore, const KAABBBox& bound)
	{
		KCamera* camera = renderCore.GetCamera();
		const glm::vec3 center = bound.GetCenter();
		const float radius = std::max(0.1f, glm::length(bound.GetExtend()) * 0.5f);
		const float halfFov = camera->GetFov() * 0.5f;
		const float halfHorizontalFov = std::atan(std::tan(halfFov) * camera->GetAspect());
		const float distance = 1.15f * radius / std::sin(std::min(halfFov, halfHorizontalFov));
		const glm::vec3 eye = center + distance * glm::normalize(glm::vec3(1.0f, 0.6f, 1.5f));
		camera->SetPerspective(camera->GetFov(), camera->GetAspect(), radius * 0.01f, distance + radius * 8.0f);
		camera->SetViewMatrix(glm::lookAt(eye, center, glm::vec3(0, 1, 0)));
		renderCore.GetCameraController()->SetSpeed(radius / 150.0f);
	}

	bool GetSceneBound(const IKScene& scene, KAABBBox& bound)
	{
		bound.SetNull();
		for (const IKEntityPtr& entity : scene.GetEntities())
		{
			if (!entity || !entity->HasComponent(CT_RENDER)) continue;
			KAABBBox entityBound;
			if (entity->GetBound(entityBound) && !entityBound.IsNull())
				bound = bound.Merge(entityBound);
		}
		return !bound.IsNull();
	}

	bool ScaleScene(IKScene& scene, float ratio, KAABBBox& bound)
	{
		if (!std::isfinite(ratio) || ratio <= 0.0f || !GetSceneBound(scene, bound))
			return false;
		if (ratio == 1.0f)
			return true;
		const glm::vec3 center = bound.GetCenter();
		const glm::mat4 scale = glm::translate(glm::mat4(1), center) *
			glm::scale(glm::mat4(1), glm::vec3(ratio)) * glm::translate(glm::mat4(1), -center);
		for (const IKEntityPtr& entity : scene.GetEntities())
		{
			IKTransformComponent* transform = nullptr;
			if (entity->GetComponent(CT_TRANSFORM, &transform))
				transform->SetFinal(scale * transform->GetFinal());
			IKLightComponent* light = nullptr;
			if (entity->GetComponent(CT_LIGHT, &light) && light)
			{
				light->SetRange(light->GetRange() * ratio);
				light->SetAreaWidth(light->GetAreaWidth() * ratio);
				light->SetAreaHeight(light->GetAreaHeight() * ratio);
				if (light->GetLightType() == LT_POINT || light->GetLightType() == LT_SPOT)
				{
					light->SetIntensity(light->GetIntensity() * ratio * ratio);
				}
			}
		}
		return GetSceneBound(scene, bound);
	}

	void PopulateAlchemyPresetLights(IKScene& scene, AlchemyPreset preset)
	{
		switch (preset)
		{
		case AP_EMISSIVE_ROOM:
			// Zero direct light entities: 100% HDR emissive GI bounce.
			break;

		case AP_MULTI_LIGHT_COMBO:
		{
			KLightDesc pt;
			pt.type = LT_POINT;
			pt.color = glm::vec3(1.0f, 0.65f, 0.30f);
			pt.intensity = 16.0f;
			pt.range = 10.0f;
			pt.castShadow = true;
			pt.shadowBias = 0.0015f;
			pt.shadowNormalBias = 0.04f;
			AddAlchemyLight(scene, "Point_Warm", pt, glm::vec3(-1.60f, 2.50f, 0.80f));

			KLightDesc sp;
			sp.type = LT_SPOT;
			sp.color = glm::vec3(0.25f, 0.80f, 1.0f);
			sp.intensity = 24.0f;
			sp.range = 12.0f;
			sp.innerConeAngle = 18.0f;
			sp.outerConeAngle = 34.0f;
			sp.castShadow = true;
			sp.shadowBias = 0.001f;
			sp.shadowNormalBias = 0.04f;
			const glm::vec3 spPos(1.80f, 3.10f, 1.80f);
			AddAlchemyLight(scene, "Spot_Cyan", sp, spPos, glm::vec3(0.0f, 1.0f, -0.50f) - spPos);

			KLightDesc ar;
			ar.type = LT_RECT_AREA;
			ar.color = glm::vec3(1.0f, 0.96f, 0.92f);
			ar.intensity = 4.5f;
			ar.range = 12.0f;
			ar.areaWidth = 2.0f;
			ar.areaHeight = 1.2f;
			ar.twoSided = false;
			AddAlchemyLight(scene, "Area_Overhead", ar, glm::vec3(0.0f, 3.50f, 0.40f), glm::vec3(0.0f, -1.0f, 0.0f));
			break;
		}

		case AP_POINT_RGB_SHADOWS:
		{
			KLightDesc pWarm;
			pWarm.type = LT_POINT;
			pWarm.color = glm::vec3(1.0f, 0.56f, 0.20f);
			pWarm.intensity = 22.0f;
			pWarm.range = 10.0f;
			pWarm.castShadow = true;
			pWarm.shadowBias = 0.001f;
			pWarm.shadowNormalBias = 0.03f;
			AddAlchemyLight(scene, "Point_Orange", pWarm, glm::vec3(1.45f, 2.05f, 1.25f));

			KLightDesc pCyan = pWarm;
			pCyan.color = glm::vec3(0.18f, 0.85f, 1.0f);
			pCyan.intensity = 16.0f;
			AddAlchemyLight(scene, "Point_Cyan", pCyan, glm::vec3(-1.55f, 2.05f, 1.25f));

			KLightDesc pMagenta = pWarm;
			pMagenta.color = glm::vec3(1.0f, 0.20f, 0.85f);
			pMagenta.intensity = 10.0f;
			AddAlchemyLight(scene, "Point_Magenta", pMagenta, glm::vec3(0.0f, 2.15f, 2.20f));
			break;
		}

		case AP_SPOT_CONE_SHADOWS:
		{
			KLightDesc s1;
			s1.type = LT_SPOT;
			s1.color = glm::vec3(1.0f, 0.80f, 0.42f);
			s1.intensity = 42.0f;
			s1.range = 12.0f;
			s1.innerConeAngle = 20.0f;
			s1.outerConeAngle = 36.0f;
			s1.castShadow = true;
			s1.shadowBias = 0.001f;
			s1.shadowNormalBias = 0.03f;
			const glm::vec3 s1Pos(1.75f, 2.45f, 2.20f);
			AddAlchemyLight(scene, "Spot_Warm", s1, s1Pos, glm::vec3(0.0f, 1.15f, -0.45f) - s1Pos);

			KLightDesc s2 = s1;
			s2.color = glm::vec3(0.28f, 0.68f, 1.0f);
			s2.intensity = 30.0f;
			const glm::vec3 s2Pos(-1.85f, 3.00f, 2.10f);
			AddAlchemyLight(scene, "Spot_Blue", s2, s2Pos, glm::vec3(0.25f, 0.45f, 1.15f) - s2Pos);
			break;
		}

		case AP_RECT_AREA_LTC:
		{
			KLightDesc areaDesc;
			areaDesc.type = LT_RECT_AREA;
			areaDesc.color = glm::vec3(1.0f, 0.96f, 0.90f);
			areaDesc.intensity = 6.0f;
			areaDesc.range = 14.0f;
			areaDesc.areaWidth = 2.2f;
			areaDesc.areaHeight = 1.2f;
			areaDesc.twoSided = false;
			AddAlchemyLight(scene, "Area_LTC_Panel", areaDesc, glm::vec3(0.0f, 3.25f, 1.55f), glm::vec3(0.0f, -0.92f, -0.39f));
			break;
		}

		case AP_DIRECTIONAL_SUN_CSM:
		{
			KLightDesc sunDesc;
			sunDesc.type = LT_DIRECTIONAL;
			sunDesc.color = glm::vec3(1.0f, 0.96f, 0.88f);
			sunDesc.intensity = 3.5f;
			sunDesc.castShadow = true;
			sunDesc.isPrimarySun = true;
			AddAlchemyLight(scene, "Sun_Primary", sunDesc, glm::vec3(0.0f, 5.0f, 5.0f), glm::vec3(-0.42f, -0.52f, -0.74f));
			break;
		}

		case AP_TRANSLUCENT_MULTILIGHT:
		{
			KLightDesc pt;
			pt.type = LT_POINT;
			pt.color = glm::vec3(1.0f, 0.55f, 0.25f);
			pt.intensity = 18.0f;
			pt.range = 10.0f;
			pt.castShadow = true;
			AddAlchemyLight(scene, "Point_Warm", pt, glm::vec3(-1.60f, 2.20f, 2.35f));

			KLightDesc sp;
			sp.type = LT_SPOT;
			sp.color = glm::vec3(0.30f, 0.78f, 1.0f);
			sp.intensity = 28.0f;
			sp.range = 12.0f;
			sp.innerConeAngle = 20.0f;
			sp.outerConeAngle = 36.0f;
			sp.castShadow = true;
			const glm::vec3 spPos(1.50f, 3.00f, 2.60f);
			AddAlchemyLight(scene, "Spot_Cyan", sp, spPos, glm::vec3(0.0f, 1.35f, 1.55f) - spPos);

			KLightDesc ar;
			ar.type = LT_RECT_AREA;
			ar.color = glm::vec3(1.0f, 0.96f, 0.90f);
			ar.intensity = 5.0f;
			ar.range = 12.0f;
			ar.areaWidth = 2.0f;
			ar.areaHeight = 1.0f;
			ar.twoSided = true;
			AddAlchemyLight(scene, "Area_Overhead", ar, glm::vec3(0.0f, 3.35f, 1.80f), glm::vec3(0.0f, -0.95f, -0.31f));
			break;
		}

		case AP_THIN_WALL_LEAK_TEST:
		{
			KLightDesc hotLight;
			hotLight.type = LT_POINT;
			hotLight.color = glm::vec3(1.0f, 0.35f, 0.10f);
			hotLight.intensity = 35.0f;
			hotLight.range = 8.0f;
			hotLight.castShadow = true;
			hotLight.shadowBias = 0.001f;
			hotLight.shadowNormalBias = 0.03f;
			AddAlchemyLight(scene, "HotLight_RightChamber", hotLight, glm::vec3(1.35f, 1.85f, 0.0f));
			break;
		}

		case AP_STRESS_256_LIGHTS:
		{
			const int N = 256;
			std::mt19937 rng(static_cast<uint32_t>(1337 + N));
			std::uniform_real_distribution<float> distX(-2.55f, 2.55f);
			std::uniform_real_distribution<float> distY(0.45f, 3.55f);
			std::uniform_real_distribution<float> distZ(-2.55f, 2.55f);
			std::uniform_real_distribution<float> distCol(0.25f, 1.0f);

			for (int i = 0; i < N; ++i)
			{
				KLightDesc d;
				const float scaleInt = 28.0f / static_cast<float>(N);
				d.color = glm::vec3(distCol(rng), distCol(rng), distCol(rng));
				d.intensity = std::max(0.35f, scaleInt * 3.0f);
				d.range = 4.5f;
				d.shadowBias = 0.0015f;
				d.shadowNormalBias = 0.04f;

				const glm::vec3 pos(distX(rng), distY(rng), distZ(rng));
				const glm::vec3 fwd = SafeNormalizeVec3(glm::vec3(0.0f, 1.2f, -0.4f) - pos, glm::vec3(0.0f, -1.0f, 0.0f));

				if (i < 2)
				{
					d.type = LT_SPOT;
					d.innerConeAngle = 18.0f;
					d.outerConeAngle = 35.0f;
					d.range = 10.0f;
					d.intensity = 10.0f;
					d.castShadow = true;
				}
				else if (i < 4)
				{
					d.type = LT_POINT;
					d.range = 8.0f;
					d.intensity = 6.0f;
					d.castShadow = true;
				}
				else if ((i % 10) < 6)
				{
					d.type = LT_POINT;
				}
				else if ((i % 10) < 8)
				{
					d.type = LT_SPOT;
					d.innerConeAngle = 20.0f;
					d.outerConeAngle = 38.0f;
				}
				else
				{
					d.type = LT_RECT_AREA;
					d.areaWidth = 0.8f;
					d.areaHeight = 0.6f;
					d.twoSided = true;
					d.intensity = std::max(0.25f, scaleInt * 2.0f);
				}
				AddAlchemyLight(scene, "StressLight_" + std::to_string(i), d, pos, fwd);
			}
			break;
		}

		case AP_STRESS_1024_LOCAL_LIGHTS:
		{
			const int N = 1024;
			std::mt19937 rng(static_cast<uint32_t>(4242 + N));
			std::uniform_real_distribution<float> distX(-2.65f, 2.65f);
			std::uniform_real_distribution<float> distY(0.35f, 3.65f);
			std::uniform_real_distribution<float> distZ(-2.65f, 2.65f);
			std::uniform_real_distribution<float> distCol(0.25f, 1.0f);

			for (int i = 0; i < N; ++i)
			{
				KLightDesc d;
				d.type = ((i % 3) == 0) ? LT_SPOT : LT_POINT;
				d.color = glm::vec3(distCol(rng), distCol(rng), distCol(rng));
				d.intensity = 1.8f * (256.0f / static_cast<float>(N));
				d.range = 1.4f;
				d.innerConeAngle = 22.0f;
				d.outerConeAngle = 36.0f;
				const glm::vec3 pos(distX(rng), distY(rng), distZ(rng));
				const glm::vec3 fwd = SafeNormalizeVec3(glm::vec3(0.0f, 1.0f, -0.4f) - pos, glm::vec3(0.0f, -1.0f, 0.0f));
				AddAlchemyLight(scene, "LocalStressLight_" + std::to_string(i), d, pos, fwd);
			}
			break;
		}

		default:
			break;
		}
	}

	// =========================================================================
	// GTA3 Interactive Dynamic Scenes:
	//   1) AP_GTA3_CITY_LIGHTS   — Living City Lights & Neon across all 7 Liberty City districts
	//   2) AP_GTA3_CHAOS_ALCHEMY — Extreme Chaos Alchemy Stress Lab (24 wild lights + 12 emissives + 8 movers)
	// =========================================================================
	struct GTA3Landmark
	{
		const char* name;
		glm::vec3 eye;
		glm::vec3 target;
	};

	constexpr int GTA3LandmarkCount = 8;
	const GTA3Landmark GTA3Landmarks[GTA3LandmarkCount] =
	{
		{ "Flatiron Canyon",   {  640.0f, -375.0f,  -310.0f }, {  180.0f, -430.0f,   340.0f } },
		{ "Bridge Underpass",  { -450.0f, -380.0f,   250.0f }, { -450.0f, -435.0f,  1050.0f } },
		{ "Belleville Park",   { -750.0f, -390.0f,  -150.0f }, { -250.0f, -455.0f,   520.0f } },
		{ "Chinatown",         { 2200.0f, -380.0f,  -200.0f }, { 2850.0f, -460.0f,   380.0f } },
		{ "Callahan Bridge",   {-2200.0f, -330.0f,   200.0f }, {-1450.0f, -415.0f,   650.0f } },
		{ "Liberty Stadium",   {-1180.0f, -260.0f, -1120.0f }, { -860.0f, -535.0f,  -780.0f } },
		{ "Midtown Skyline",   { -260.0f, -340.0f,   760.0f }, { -180.0f, -420.0f,  1350.0f } },
		{ "City Overview",     {-1200.0f,  350.0f, -1200.0f }, {  200.0f, -450.0f,   400.0f } },
	};

	glm::vec3 GTA3HueToRGB(float h)
	{
		h = std::fmod(h + 10.0f, 1.0f) * 6.0f;
		const float x = 1.0f - std::abs(std::fmod(h, 2.0f) - 1.0f);
		if (h < 1.0f) return { 1.0f, x, 0.05f };
		if (h < 2.0f) return { x, 1.0f, 0.05f };
		if (h < 3.0f) return { 0.05f, 1.0f, x };
		if (h < 4.0f) return { 0.05f, x, 1.0f };
		if (h < 5.0f) return { x, 0.05f, 1.0f };
		return { 1.0f, 0.05f, x };
	}

	KMeshRawData MakeGTA3BoxMesh(const glm::vec3& halfExt, const glm::vec3& baseColor, const glm::vec3& emissive, float roughness = 0.75f, float metallic = 0.0f)
	{
		struct Vtx { glm::vec3 pos; glm::vec3 nrm; glm::vec2 uv; };
		std::vector<Vtx> verts;
		std::vector<uint32_t> indices;
		auto addFace = [&](glm::vec3 n, glm::vec3 u, glm::vec3 v)
		{
			const uint32_t base = static_cast<uint32_t>(verts.size());
			const glm::vec3 c = n * halfExt;
			const glm::vec3 du = u * halfExt;
			const glm::vec3 dv = v * halfExt;
			verts.push_back({ c - du - dv, n, { 0.0f, 0.0f } });
			verts.push_back({ c + du - dv, n, { 1.0f, 0.0f } });
			verts.push_back({ c + du + dv, n, { 1.0f, 1.0f } });
			verts.push_back({ c - du + dv, n, { 0.0f, 1.0f } });
			indices.push_back(base + 0); indices.push_back(base + 1); indices.push_back(base + 2);
			indices.push_back(base + 0); indices.push_back(base + 2); indices.push_back(base + 3);
		};
		addFace({  0,  0,  1 }, {  1,  0,  0 }, { 0,  1,  0 });
		addFace({  0,  0, -1 }, { -1,  0,  0 }, { 0,  1,  0 });
		addFace({  1,  0,  0 }, {  0,  0, -1 }, { 0,  1,  0 });
		addFace({ -1,  0,  0 }, {  0,  0,  1 }, { 0,  1,  0 });
		addFace({  0,  1,  0 }, {  1,  0,  0 }, { 0,  0, -1 });
		addFace({  0, -1,  0 }, {  1,  0,  0 }, { 0,  0,  1 });

		KMeshRawData raw;
		raw.components.push_back({ AVC_POSITION_3F, AVC_NORMAL_3F, AVC_UV_2F });
		raw.verticesDatas.resize(1);
		raw.verticesDatas[0].resize(verts.size() * sizeof(Vtx));
		std::memcpy(raw.verticesDatas[0].data(), verts.data(), verts.size() * sizeof(Vtx));
		raw.vertexCount = static_cast<uint32_t>(verts.size());
		raw.indicesData.resize(indices.size() * sizeof(uint32_t));
		std::memcpy(raw.indicesData.data(), indices.data(), indices.size() * sizeof(uint32_t));
		raw.indexCount = static_cast<uint32_t>(indices.size());
		raw.index16Bit = false;
		for (int k = 0; k < 3; ++k) { raw.extend.min[k] = -halfExt[k]; raw.extend.max[k] = halfExt[k]; }

		KMeshRawData::ModelPart part;
		part.vertexBase = 0;
		part.vertexCount = raw.vertexCount;
		part.indexBase = 0;
		part.indexCount = raw.indexCount;
		part.material.metalWorkFlow = true;
		part.material.baseColorFactor = glm::vec4(baseColor, 1.0f);
		part.material.emissiveFactor = glm::vec4(emissive, 1.0f);
		part.material.metallicFactor = metallic;
		part.material.roughnessFactor = roughness;
		raw.parts.push_back(part);
		return raw;
	}

	IKEntityPtr SpawnGTA3Box(IKScene& scene, const std::string& label, const glm::vec3& pos,
		const glm::vec3& halfExt, const glm::vec3& baseColor, const glm::vec3& emissive,
		float yawRad = 0.0f, float roughness = 0.75f, bool isStatic = true, float metallic = 0.0f)
	{
		IKEntityPtr e = KECS::EntityManager->CreateEntity();
		IKTransformComponent* tf = nullptr;
		IKRenderComponent* rc = nullptr;
		if (e && e->RegisterComponent(CT_TRANSFORM, &tf) && e->RegisterComponent(CT_RENDER, &rc))
		{
			KMeshRawData raw = MakeGTA3BoxMesh(halfExt, baseColor, emissive, roughness, metallic);
			if (rc->InitAsUserData(raw, label, false))
			{
				e->SetName(label);
				tf->SetStatic(isStatic);
				tf->SetFinal(glm::translate(glm::mat4(1.0f), pos) * glm::rotate(glm::mat4(1.0f), yawRad, glm::vec3(0.0f, 1.0f, 0.0f)));
				if (scene.Add(e))
				{
					return e;
				}
			}
		}
		ReleaseSceneEntity(e);
		return nullptr;
	}

	IKEntityPtr SpawnGTA3Light(IKScene& scene, const std::string& name, const KLightDesc& desc,
		const glm::vec3& pos, const glm::vec3& lookTarget)
	{
		IKEntityPtr e = KECS::EntityManager->CreateEntity();
		IKTransformComponent* tf = nullptr;
		IKLightComponent* lc = nullptr;
		if (e && e->RegisterComponent(CT_TRANSFORM, &tf) && e->RegisterComponent(CT_LIGHT, &lc))
		{
			e->SetName(name);
			tf->SetStatic(false);
			tf->SetPosition(pos);
			tf->SetRotateMatrix(MakeLightRotationFromForward(lookTarget - pos));
			lc->SetDesc(desc);
			if (scene.Add(e))
			{
				return e;
			}
		}
		ReleaseSceneEntity(e);
		return nullptr;
	}

	void SetGTA3EntityPose(const IKEntityPtr& e, const glm::vec3& pos, float yawRad = 0.0f, float pitchRad = 0.0f, float scale = 1.0f)
	{
		IKTransformComponent* tf = nullptr;
		if (e && e->GetComponent(CT_TRANSFORM, &tf) && tf)
		{
			const glm::mat4 m = glm::translate(glm::mat4(1.0f), pos)
				* glm::rotate(glm::mat4(1.0f), yawRad, glm::vec3(0.0f, 1.0f, 0.0f))
				* glm::rotate(glm::mat4(1.0f), pitchRad, glm::vec3(1.0f, 0.0f, 0.0f))
				* glm::scale(glm::mat4(1.0f), glm::vec3(scale));
			tf->SetFinal(m);
		}
	}

	void SetGTA3LightPose(const IKEntityPtr& e, const glm::vec3& pos, const glm::vec3& lookTarget,
		const glm::vec3* color, float intensity, bool enabled)
	{
		if (!e) return;
		IKTransformComponent* tf = nullptr;
		if (e->GetComponent(CT_TRANSFORM, &tf) && tf)
		{
			tf->SetPosition(pos);
			tf->SetRotateMatrix(MakeLightRotationFromForward(lookTarget - pos));
		}
		IKLightComponent* lc = nullptr;
		if (e->GetComponent(CT_LIGHT, &lc) && lc)
		{
			lc->SetEnabled(enabled);
			if (color) lc->SetColor(*color);
			if (intensity >= 0.0f) lc->SetIntensity(intensity);
		}
	}

	struct GTA3DynamicController
	{
		AlchemyPreset preset = AP_NONE;
		IKEngine* engine = nullptr;
		float simTime = 0.0f;

		// UI -> Game thread atomic controls
		std::atomic<bool> animate{ true };
		std::atomic<float> speed{ 1.0f };
		std::atomic<bool> localLightsEnabled{ true };
		std::atomic<bool> emissivesEnabled{ true };
		std::atomic<int> pendingTeleport{ -1 };
		std::atomic<int> pendingToDPreset{ -1 }; // 0=Night, 1=Sunset, 2=Dawn, 3=Midday

		bool lastLocalLightsEnabled = true;
		bool lastEmissivesEnabled = true;

		// Static / toggleable emissives with rest transforms (hidden at y=-9000 during blackout)
		struct RestEntity { IKEntityPtr entity; glm::vec3 pos; float yaw; };
		std::vector<RestEntity> staticEmissives;
		std::vector<IKEntityPtr> allLights;

		// City Lights cruisers
		struct Cruiser
		{
			IKEntityPtr body;
			IKEntityPtr headlight;
			glm::vec3 startPos;
			glm::vec3 endPos;
			float phaseOffset;
			float speedFactor;
			float altitude;
		};
		std::vector<Cruiser> cruisers;
		IKEntityPtr policeRed;
		IKEntityPtr policeBlue;

		// Chaos Alchemy dynamic pools
		std::vector<IKEntityPtr> chaosEmissives;
		std::vector<IKEntityPtr> chaosBlockers;
		std::vector<IKEntityPtr> chaosSpots;
		std::vector<IKEntityPtr> chaosPoints;
		std::vector<IKEntityPtr> chaosAreas;
		std::vector<IKEntityPtr> chaosStrobes;

		void ApplyVisibilityToggles(bool lightsOn, bool emOn)
		{
			if (lightsOn != lastLocalLightsEnabled)
			{
				lastLocalLightsEnabled = lightsOn;
				for (const auto& l : allLights)
				{
					IKLightComponent* lc = nullptr;
					if (l && l->GetComponent(CT_LIGHT, &lc) && lc)
					{
						lc->SetEnabled(lightsOn);
					}
				}
			}
			if (emOn != lastEmissivesEnabled)
			{
				lastEmissivesEnabled = emOn;
				for (const auto& re : staticEmissives)
				{
					SetGTA3EntityPose(re.entity, emOn ? re.pos : glm::vec3(0.0f, -9000.0f, 0.0f), re.yaw);
				}
				if (!emOn)
				{
					for (const auto& c : cruisers) SetGTA3EntityPose(c.body, glm::vec3(0.0f, -9000.0f, 0.0f));
					for (const auto& e : chaosEmissives) SetGTA3EntityPose(e, glm::vec3(0.0f, -9000.0f, 0.0f));
				}
			}
		}

		void Tick(float dt)
		{
			if (!engine) return;

			const int tp = pendingTeleport.exchange(-1);
			if (tp >= 0 && tp < GTA3LandmarkCount)
			{
				KCamera* cam = engine->GetRenderCore()->GetCamera();
				if (cam)
				{
					cam->SetPerspective(glm::radians(45.0f), cam->GetAspect(), 2.0f, 30000.0f);
					cam->SetViewMatrix(glm::lookAt(GTA3Landmarks[tp].eye, GTA3Landmarks[tp].target, glm::vec3(0.0f, 1.0f, 0.0f)));
				}
			}

			const int todIdx = pendingToDPreset.exchange(-1);
			if (todIdx >= 0)
			{
				const float hours[4] = { 22.50f, 17.25f, 6.25f, 11.07f };
				const float azim[4] = { 185.0f, 265.0f, 95.0f, 185.0f };
				KRenderApplication::SetAtmosphereTimeOfDay(hours[todIdx & 3], azim[todIdx & 3], true);
			}

			const bool lightsOn = localLightsEnabled.load();
			const bool emOn = emissivesEnabled.load();
			ApplyVisibilityToggles(lightsOn, emOn);

			const float clampedDt = std::min(std::max(dt, 0.0f), 0.05f);
			if (animate.load())
			{
				simTime += clampedDt * std::max(0.0f, speed.load());
			}

			if (preset == AP_GTA3_CITY_LIGHTS)
			{
				for (const auto& c : cruisers)
				{
					const float u = std::fmod(c.phaseOffset + simTime * c.speedFactor, 1.0f);
					const glm::vec3 dir = SafeNormalizeVec3(c.endPos - c.startPos, glm::vec3(0.0f, 0.0f, 1.0f));
					const float yaw = std::atan2(dir.x, dir.z);
					const glm::vec3 p = glm::mix(c.startPos, c.endPos, u) + glm::vec3(0.0f, c.altitude, 0.0f);
					if (emOn) SetGTA3EntityPose(c.body, p, yaw);
					if (c.headlight)
					{
						SetGTA3LightPose(c.headlight, p + dir * 10.0f + glm::vec3(0.0f, 2.0f, 0.0f),
							p + dir * 140.0f - glm::vec3(0.0f, 12.0f, 0.0f), nullptr, -1.0f, lightsOn);
					}
				}
				// Sweeping Flatiron police patrol beacons
				const float sweep = simTime * 2.4f;
				const glm::vec3 patrolPos(555.0f, -462.0f, 150.0f + 130.0f * std::sin(sweep * 0.35f));
				SetGTA3LightPose(policeRed, patrolPos, patrolPos + glm::vec3(std::cos(sweep) * 100.0f, -10.0f, std::sin(sweep) * 100.0f),
					nullptr, -1.0f, lightsOn);
				SetGTA3LightPose(policeBlue, patrolPos, patrolPos + glm::vec3(-std::cos(sweep) * 100.0f, -10.0f, -std::sin(sweep) * 100.0f),
					nullptr, -1.0f, lightsOn);
			}
			else if (preset == AP_GTA3_CHAOS_ALCHEMY)
			{
				const glm::vec3 roadA(556.0f, -487.0f, -34.0f);
				const glm::vec3 roadB(555.0f, -487.0f, 368.0f);
				const glm::vec3 roadDir = SafeNormalizeVec3(roadB - roadA, glm::vec3(0, 0, 1));
				const glm::vec3 roadRight = SafeNormalizeVec3(glm::cross(roadDir, glm::vec3(0, 1, 0)), glm::vec3(1, 0, 0));
				const glm::vec3 pWallLeft(518.0f, -400.0f, -45.0f);
				const glm::vec3 pWallMid(526.0f, -386.0f, -191.0f);
				const glm::vec3 pWallRight(532.0f, -372.0f, -265.0f);
				const glm::vec3 pFlatiron(425.0f, -390.0f, 195.0f);
				const glm::vec3 nWall(0.98f, 0.0f, -0.17f);
				const glm::vec3 canyonCenter = glm::mix(roadA, roadB, 0.40f) + glm::vec3(0.0f, 75.0f, 0.0f);
				const float t = simTime * 3.8f;
				const int stepIdx = static_cast<int>(simTime * 18.0f);

				if (emOn && chaosEmissives.size() >= 12)
				{
					for (int i = 0; i < 6; ++i)
					{
						const float fi = float(i);
						const float u = std::fmod(0.05f + 0.17f * fi + simTime * (0.45f + 0.12f * (i % 3)), 1.0f);
						const float lat = std::sin(t * (1.7f + 0.4f * fi) + fi * 1.9f) * 34.0f;
						const float alt = 14.0f + 52.0f * (0.5f + 0.5f * std::cos(t * (1.3f + 0.3f * fi) + fi * 2.1f));
						const glm::vec3 p = glm::mix(roadA, roadB, u) + roadRight * lat + glm::vec3(0.0f, alt, 0.0f);
						SetGTA3EntityPose(chaosEmissives[i], p, t * (2.5f + fi), t * (1.4f - 0.3f * fi), 1.0f);
					}
					const glm::vec3 anchors[4] = {
						pWallLeft + nWall * 14.0f, pWallMid + nWall * 16.0f,
						pWallRight + nWall * 14.0f, pFlatiron + glm::vec3(20.0f, 0.0f, -15.0f)
					};
					for (int i = 0; i < 4; ++i)
					{
						const float ang = t * (2.2f + 0.5f * i) + float(i) * 1.57f;
						const glm::vec3 off(std::cos(ang) * 28.0f, std::sin(ang * 1.6f) * 42.0f, std::sin(ang) * 28.0f);
						const float sc = ((i >= 2) && ((stepIdx / 5 + i) % 3 == 0)) ? 0.001f : 1.0f;
						SetGTA3EntityPose(chaosEmissives[6 + i], anchors[i] + off, ang * 2.0f, std::sin(ang) * 0.8f, sc);
					}
					for (int i = 0; i < 2; ++i)
					{
						const float ph = t * (2.8f + float(i)) + float(i) * 3.14f;
						const glm::vec3 base = (i == 0) ? pWallMid : pWallRight;
						const glm::vec3 p = base + nWall * (10.0f + 10.0f * std::sin(ph * 1.5f))
							+ glm::vec3(0.0f, std::sin(ph) * 65.0f, std::cos(ph * 0.7f) * 30.0f);
						SetGTA3EntityPose(chaosEmissives[10 + i], p, 0.15f + 0.6f * std::cos(ph), std::sin(ph * 1.3f) * 0.5f, 1.0f);
					}
				}
				if (chaosBlockers.size() >= 8)
				{
					for (int i = 0; i < 4; ++i)
					{
						const float u = std::fmod(0.95f - (0.24f * i + simTime * 0.35f) + 20.0f, 1.0f);
						const float lat = std::cos(t * 1.5f + float(i) * 1.6f) * 24.0f;
						const glm::vec3 p = glm::mix(roadA, roadB, u) + roadRight * lat + glm::vec3(0.0f, 11.0f, 0.0f);
						SetGTA3EntityPose(chaosBlockers[i], p, 0.45f + 0.25f * std::sin(t + i));
					}
					for (int i = 0; i < 4; ++i)
					{
						const float ang = t * (1.8f + 0.3f * i) + float(i) * 1.57f;
						const glm::vec3 p = glm::mix(pWallLeft, pWallRight, 0.5f + 0.45f * std::sin(ang))
							+ nWall * (32.0f + 16.0f * std::cos(ang * 1.3f))
							+ glm::vec3(0.0f, -20.0f + 40.0f * std::cos(ang), 0.0f);
						SetGTA3EntityPose(chaosBlockers[4 + i], p, ang);
					}
				}
				if (lightsOn)
				{
					for (size_t i = 0; i < chaosSpots.size(); ++i)
					{
						const float fi = float(i);
						const float a = t * (2.6f + 0.4f * fi) + fi * 0.8f;
						const glm::vec3 lp = glm::mix(roadA, roadB, 0.15f + 0.70f * (0.5f + 0.5f * std::sin(a * 0.6f + fi)))
							+ roadRight * (std::cos(a) * 30.0f) + glm::vec3(0.0f, 22.0f + 35.0f * (i % 2), 0.0f);
						const glm::vec3 dir(std::cos(a * 1.9f), -0.25f + 0.55f * std::sin(a * 1.3f), std::sin(a * 1.9f));
						const glm::vec3 col = GTA3HueToRGB(simTime * 0.55f + fi * 0.125f);
						const bool on = ((stepIdx + int(i) * 3) % 7) != 0;
						SetGTA3LightPose(chaosSpots[i], lp, lp + dir * 150.0f, &col, 52000.0f, on);
					}
					for (size_t i = 0; i < chaosPoints.size(); ++i)
					{
						const float fi = float(i);
						const float a = t * (2.0f + 0.35f * fi) + fi * 1.1f;
						const glm::vec3 lp = (i < 6)
							? (canyonCenter + glm::vec3(std::cos(a) * 95.0f, std::sin(a * 1.4f) * 65.0f, std::sin(a * 0.85f) * 165.0f))
							: (glm::vec3(640.0f, -420.0f, -380.0f) + glm::vec3(std::cos(a) * 110.0f, std::sin(a) * 35.0f, std::sin(a * 0.7f) * 40.0f));
						const glm::vec3 col = GTA3HueToRGB(simTime * 0.70f + fi * 0.17f);
						SetGTA3LightPose(chaosPoints[i], lp, canyonCenter, &col, 24000.0f, true);
					}
					for (size_t i = 0; i < chaosAreas.size(); ++i)
					{
						const float a = t * (2.4f + 0.4f * float(i)) + float(i) * 1.57f;
						const glm::vec3 p = glm::mix(pWallLeft, pWallRight, 0.5f + 0.46f * std::sin(a))
							+ nWall * (18.0f + 8.0f * std::cos(a))
							+ glm::vec3(0.0f, std::cos(a * 1.5f) * 55.0f, 0.0f);
						const glm::vec3 col = GTA3HueToRGB(simTime * 0.80f + float(i) * 0.25f);
						SetGTA3LightPose(chaosAreas[i], p, p + nWall * 40.0f, &col, 2.8f, true);
					}
					for (size_t i = 0; i < chaosStrobes.size(); ++i)
					{
						const bool flashOn = ((stepIdx + int(i) * 2) % 6) < 3;
						const float u = std::fmod(0.1f + 0.25f * float(i) + simTime * 0.55f, 1.0f);
						const glm::vec3 lp = glm::mix(roadA, roadB, u) + glm::vec3(0.0f, 35.0f + 25.0f * (i % 2), 0.0f);
						const glm::vec3 col = (i % 2 == 0) ? glm::vec3(1.0f, 0.10f, 0.08f) : glm::vec3(0.06f, 0.48f, 1.0f);
						SetGTA3LightPose(chaosStrobes[i], lp, lp - glm::vec3(0, 1, 0), &col, 42000.0f, flashOn);
					}
				}
			}
		}
	};

	std::mutex g_GTA3ControllerMutex;
	std::weak_ptr<GTA3DynamicController> g_ActiveGTA3Controller;

	void PopulateGTA3CityLights(IKScene& scene, GTA3DynamicController& ctrl)
	{
		auto addNeon = [&](const std::string& name, const glm::vec3& pos, const glm::vec3& halfExt,
			const glm::vec3& col, float emScale, float yaw = 0.0f)
		{
			if (IKEntityPtr e = SpawnGTA3Box(scene, name, pos, halfExt, col, col * emScale, yaw, 0.28f, true))
			{
				ctrl.staticEmissives.push_back({ e, pos, yaw });
			}
		};
		auto addPoint = [&](const std::string& name, const glm::vec3& pos, const glm::vec3& col, float inten, float range)
		{
			KLightDesc d;
			d.type = LT_POINT;
			d.color = col;
			d.intensity = inten;
			d.range = range;
			if (IKEntityPtr e = SpawnGTA3Light(scene, name, d, pos, pos - glm::vec3(0, 1, 0))) ctrl.allLights.push_back(e);
		};
		auto addSpot = [&](const std::string& name, const glm::vec3& pos, const glm::vec3& tgt, const glm::vec3& col,
			float inten, float range, float innerDeg, float outerDeg, bool castShadow = false)
		{
			KLightDesc d;
			d.type = LT_SPOT;
			d.color = col;
			d.intensity = inten;
			d.range = range;
			d.innerConeAngle = innerDeg;
			d.outerConeAngle = outerDeg;
			d.castShadow = castShadow;
			if (IKEntityPtr e = SpawnGTA3Light(scene, name, d, pos, tgt)) ctrl.allLights.push_back(e);
		};
		auto addArea = [&](const std::string& name, const glm::vec3& pos, const glm::vec3& tgt, const glm::vec3& col,
			float inten, float range, float w, float h, bool twoSided = true)
		{
			KLightDesc d;
			d.type = LT_RECT_AREA;
			d.color = col;
			d.intensity = inten;
			d.range = range;
			d.areaWidth = w;
			d.areaHeight = h;
			d.twoSided = twoSided;
			if (IKEntityPtr e = SpawnGTA3Light(scene, name, d, pos, tgt)) ctrl.allLights.push_back(e);
		};
		auto addCruiser = [&](const std::string& name, const glm::vec3& a, const glm::vec3& b,
			const glm::vec3& col, float phase, float spd, float alt, bool withHeadlight)
		{
			GTA3DynamicController::Cruiser c{};
			c.startPos = a; c.endPos = b; c.phaseOffset = phase; c.speedFactor = spd; c.altitude = alt;
			c.body = SpawnGTA3Box(scene, name, a, glm::vec3(6.5f, 3.8f, 11.5f), col, col * 16.0f, 0.0f, 0.30f, false);
			if (withHeadlight)
			{
				KLightDesc hl;
				hl.type = LT_SPOT;
				hl.color = glm::vec3(1.0f, 0.92f, 0.75f);
				hl.intensity = 42000.0f;
				hl.range = 420.0f;
				hl.innerConeAngle = 15.0f;
				hl.outerConeAngle = 34.0f;
				c.headlight = SpawnGTA3Light(scene, name + "_Headlight", hl, a, b);
				if (c.headlight) ctrl.allLights.push_back(c.headlight);
			}
			if (c.body) ctrl.cruisers.push_back(c);
		};

		// 1. Flatiron Downtown Canyon (Road Y = -487)
		for (int i = 0; i < 6; ++i)
		{
			const float z = -120.0f + float(i) * 105.0f;
			const glm::vec3 col = (i % 2 == 0) ? glm::vec3(1.0f, 0.60f, 0.20f) : glm::vec3(0.18f, 0.82f, 1.0f);
			addPoint("Flatiron_Lamp_" + std::to_string(i), { 556.0f, -438.0f, z }, col, 15000.0f, 270.0f);
			addNeon("Flatiron_LampBulb_" + std::to_string(i), { 556.0f, -432.0f, z }, { 2.5f, 1.2f, 2.5f }, col, 14.0f);
		}
		addNeon("Flatiron_Neon_Cyan",    { 518.0f, -402.0f,  -55.0f }, { 3.5f, 30.0f, 2.5f }, { 0.05f, 0.95f, 1.00f }, 20.0f, 0.15f);
		addNeon("Flatiron_Neon_Magenta", { 532.0f, -386.0f, -185.0f }, { 24.0f, 6.5f, 2.5f }, { 1.00f, 0.10f, 0.65f }, 22.0f, 0.15f);
		addNeon("Flatiron_Neon_Amber",   { 540.0f, -378.0f, -250.0f }, { 4.0f, 28.0f, 2.5f }, { 1.00f, 0.56f, 0.08f }, 20.0f, 0.15f);
		addNeon("Flatiron_Neon_Emerald", { 435.0f, -385.0f,  210.0f }, { 4.5f, 34.0f, 3.5f }, { 0.10f, 1.00f, 0.35f }, 20.0f, 0.0f);
		addNeon("Flatiron_Arcade_Bar",   { 530.0f, -452.0f, -170.0f }, { 34.0f, 2.5f, 3.5f }, { 1.00f, 0.30f, 0.85f }, 18.0f, 0.15f);
		addArea("Flatiron_Area_Cyan",    { 538.0f, -438.0f,  -55.0f }, { 590.0f, -445.0f,  -55.0f }, { 0.06f, 0.90f, 1.00f }, 2.0f, 260.0f, 48.0f, 22.0f);
		addArea("Flatiron_Area_Magenta", { 544.0f, -434.0f, -185.0f }, { 595.0f, -440.0f, -185.0f }, { 1.00f, 0.10f, 0.65f }, 2.4f, 260.0f, 52.0f, 24.0f);
		addArea("Flatiron_Area_Amber",   { 552.0f, -425.0f, -250.0f }, { 605.0f, -432.0f, -250.0f }, { 1.00f, 0.50f, 0.08f }, 2.0f, 260.0f, 46.0f, 22.0f);
		addSpot("Flatiron_HeroSpot",     { 590.0f, -365.0f,   50.0f }, { 455.0f, -455.0f,  210.0f }, { 0.25f, 0.95f, 0.60f }, 48000.0f, 480.0f, 18.0f, 38.0f, true);

		// 2. Callahan Bridge Overpass & Lips106 Underpass (Underpass Y = -495, Deck Y = -435)
		for (int i = 0; i < 4; ++i)
		{
			const float z = 420.0f + float(i) * 145.0f;
			addArea("Underpass_Strip_" + std::to_string(i), { -450.0f, -448.0f, z }, { -450.0f, -495.0f, z },
				{ 0.35f, 0.85f, 1.00f }, 2.8f, 280.0f, 68.0f, 16.0f, true);
			addNeon("Underpass_Tube_" + std::to_string(i), { -450.0f, -445.0f, z }, { 26.0f, 2.0f, 3.0f },
				{ 0.40f, 0.88f, 1.00f }, 16.0f);
		}
		addSpot("Lips106_BillboardSpot", { -525.0f, -430.0f, 440.0f }, { -565.0f, -385.0f, 525.0f }, { 1.00f, 0.82f, 0.45f }, 42000.0f, 380.0f, 18.0f, 38.0f);
		addNeon("Overpass_Neon_Sign1",   { -560.0f, -388.0f, 515.0f }, { 3.0f, 22.0f, 16.0f }, { 0.10f, 0.65f, 1.00f }, 18.0f);
		addNeon("Overpass_Neon_Sign2",   { -350.0f, -395.0f, 760.0f }, { 3.0f, 26.0f, 12.0f }, { 1.00f, 0.42f, 0.08f }, 18.0f);
		for (int i = 0; i < 4; ++i)
		{
			const float x = -650.0f + float(i) * 150.0f;
			addPoint("Overpass_DeckLamp_" + std::to_string(i), { x, -402.0f, 680.0f }, { 1.0f, 0.68f, 0.26f }, 18000.0f, 320.0f);
		}

		// 3. Belleville Park & Flashback Plaza (Ground Y = -515)
		const glm::vec3 parkLamps[6] = {
			{ -680.0f, -472.0f,  -40.0f }, { -520.0f, -472.0f,   80.0f }, { -360.0f, -472.0f,  180.0f },
			{ -620.0f, -472.0f,  260.0f }, { -460.0f, -472.0f,  350.0f }, { -300.0f, -472.0f,  430.0f },
		};
		for (int i = 0; i < 6; ++i)
		{
			const glm::vec3 col = (i % 3 == 0) ? glm::vec3(0.20f, 1.00f, 0.65f) : glm::vec3(1.00f, 0.72f, 0.30f);
			addPoint("Park_Lantern_" + std::to_string(i), parkLamps[i], col, 16000.0f, 280.0f);
			addNeon("Park_Bollard_" + std::to_string(i), parkLamps[i] + glm::vec3(0.0f, -26.0f, 0.0f), { 3.0f, 12.0f, 3.0f }, col, 14.0f);
		}
		addSpot("Flashback_BillboardSpot", { -520.0f, -445.0f, 160.0f }, { -390.0f, -380.0f, 340.0f }, { 1.00f, 0.85f, 0.25f }, 48000.0f, 460.0f, 20.0f, 40.0f);
		addNeon("Park_Plaza_Neon", { -420.0f, -415.0f, 280.0f }, { 22.0f, 5.5f, 3.0f }, { 0.12f, 0.92f, 1.00f }, 18.0f, 0.4f);

		// 4. Portland Chinatown & Market Street (Ground Y = -520)
		for (int i = 0; i < 6; ++i)
		{
			const float x = 2320.0f + float(i) * 115.0f;
			const float z = -60.0f + float(i) * 78.0f;
			const glm::vec3 col = (i % 2 == 0) ? glm::vec3(1.00f, 0.16f, 0.10f) : glm::vec3(1.00f, 0.76f, 0.14f);
			addPoint("Chinatown_Lantern_" + std::to_string(i), { x, -468.0f, z }, col, 20000.0f, 320.0f);
			addNeon("Chinatown_Sign_" + std::to_string(i), { x + 38.0f, -442.0f, z - 25.0f },
				(i % 2 == 0) ? glm::vec3(4.0f, 24.0f, 3.0f) : glm::vec3(22.0f, 6.0f, 3.0f),
				(i % 3 == 0) ? glm::vec3(0.12f, 1.00f, 0.42f) : col, 20.0f, 0.35f);
		}
		addArea("Chinatown_MarketGlow1", { 2560.0f, -475.0f, 120.0f }, { 2620.0f, -505.0f, 160.0f }, { 1.00f, 0.18f, 0.08f }, 3.0f, 320.0f, 70.0f, 24.0f);
		addArea("Chinatown_MarketGlow2", { 2760.0f, -472.0f, 260.0f }, { 2700.0f, -505.0f, 220.0f }, { 1.00f, 0.72f, 0.12f }, 2.6f, 320.0f, 65.0f, 24.0f);

		// 5. Callahan Suspension / Lift Bridge (Deck Y = -460, Lift Tower Top Y = -320)
		for (int i = 0; i < 6; ++i)
		{
			const float x = -2120.0f + float(i) * 155.0f;
			const float z = 340.0f + float(i) * 65.0f;
			addPoint("Bridge_DeckLamp_" + std::to_string(i), { x, -422.0f, z }, { 1.00f, 0.62f, 0.20f }, 22000.0f, 360.0f);
		}
		addNeon("Bridge_TowerBeacon_L", { -1840.0f, -315.0f, 455.0f }, { 6.0f, 6.0f, 6.0f }, { 1.00f, 0.08f, 0.08f }, 28.0f);
		addNeon("Bridge_TowerBeacon_R", { -1680.0f, -315.0f, 520.0f }, { 6.0f, 6.0f, 6.0f }, { 1.00f, 0.08f, 0.08f }, 28.0f);
		addPoint("Bridge_TowerGlow_L",  { -1840.0f, -315.0f, 455.0f }, { 1.00f, 0.12f, 0.10f }, 32000.0f, 420.0f);
		addPoint("Bridge_TowerGlow_R",  { -1680.0f, -315.0f, 520.0f }, { 1.00f, 0.12f, 0.10f }, 32000.0f, 420.0f);
		addSpot("Bridge_TowerUplight",  { -1760.0f, -435.0f, 485.0f }, { -1760.0f, -320.0f, 485.0f }, { 1.00f, 0.35f, 0.18f }, 58000.0f, 450.0f, 22.0f, 44.0f);

		// 6. Liberty Stadium & Construction Zone (Pitch Y = -560, Rim Y = -485)
		const glm::vec3 stadCenter(-900.0f, -555.0f, -800.0f);
		const glm::vec3 stadTowers[4] = {
			{ -1120.0f, -370.0f, -1020.0f }, { -680.0f, -370.0f, -1020.0f },
			{ -1120.0f, -370.0f,  -580.0f }, { -680.0f, -370.0f,  -580.0f },
		};
		for (int i = 0; i < 4; ++i)
		{
			addSpot("Stadium_Flood_" + std::to_string(i), stadTowers[i], stadCenter, { 0.88f, 0.96f, 1.00f },
				85000.0f, 750.0f, 24.0f, 48.0f, (i == 0));
			addNeon("Stadium_LightBank_" + std::to_string(i), stadTowers[i], { 16.0f, 6.0f, 4.0f }, { 0.92f, 0.97f, 1.00f }, 22.0f, float(i) * 0.78f);
		}
		addNeon("Stadium_Scoreboard", { -900.0f, -455.0f, -620.0f }, { 42.0f, 14.0f, 4.0f }, { 0.25f, 0.85f, 1.00f }, 16.0f);

		// 7. Midtown Skyscrapers & Waterfront East Skyline Crowns
		const glm::vec3 crowns[6][2] = {
			{ { -200.0f, -210.0f, 1180.0f }, { 0.08f, 0.92f, 1.00f } },
			{ {  -60.0f, -260.0f, 1080.0f }, { 1.00f, 0.14f, 0.68f } },
			{ { -340.0f, -290.0f, 1260.0f }, { 1.00f, 0.65f, 0.10f } },
			{ { 1320.0f, -240.0f, -380.0f }, { 0.45f, 0.20f, 1.00f } },
			{ { 1460.0f, -320.0f, -460.0f }, { 0.12f, 1.00f, 0.45f } },
			{ {  280.0f, -240.0f,  460.0f }, { 1.00f, 0.28f, 0.15f } },
		};
		for (int i = 0; i < 6; ++i)
		{
			addNeon("Skyline_Crown_" + std::to_string(i), crowns[i][0], { 28.0f, 6.0f, 28.0f }, crowns[i][1], 18.0f);
			addPoint("Skyline_Glow_" + std::to_string(i), crowns[i][0] + glm::vec3(0.0f, -35.0f, 0.0f), crowns[i][1], 36000.0f, 460.0f);
		}

		// 8. Live Cruising Vehicles & Patrol Headlights Across Multiple Districts!
		addCruiser("Cruiser_Flatiron_Cyan",    { 542.0f, -487.0f, -150.0f }, { 542.0f, -487.0f,  410.0f }, { 0.06f, 0.92f, 1.00f }, 0.10f, 0.14f, 9.0f, true);
		addCruiser("Cruiser_Flatiron_Magenta", { 570.0f, -487.0f,  410.0f }, { 570.0f, -487.0f, -150.0f }, { 1.00f, 0.10f, 0.65f }, 0.55f, 0.12f, 9.0f, true);
		addCruiser("Cruiser_Flatiron_Amber",   { 546.0f, -487.0f, -150.0f }, { 546.0f, -487.0f,  410.0f }, { 1.00f, 0.58f, 0.08f }, 0.62f, 0.16f, 24.0f, false);
		addCruiser("Cruiser_Underpass_1",      { -465.0f, -495.0f, 320.0f }, { -465.0f, -495.0f, 1080.0f }, { 0.15f, 1.00f, 0.45f }, 0.20f, 0.13f, 8.0f, true);
		addCruiser("Cruiser_Underpass_2",      { -435.0f, -495.0f, 1080.0f}, { -435.0f, -495.0f,  320.0f }, { 1.00f, 0.40f, 0.12f }, 0.70f, 0.11f, 8.0f, true);
		addCruiser("Cruiser_Bridge_1",         {-2150.0f, -460.0f, 330.0f }, {-1320.0f, -460.0f,  680.0f }, { 0.10f, 0.85f, 1.00f }, 0.15f, 0.10f, 9.0f, true);
		addCruiser("Cruiser_Chinatown_Tram",   { 2280.0f, -520.0f, -90.0f }, { 2920.0f, -520.0f,  390.0f }, { 1.00f, 0.72f, 0.12f }, 0.35f, 0.11f, 10.0f, true);

		// Sweeping red/blue police beacons on Flatiron Avenue
		KLightDesc red;
		red.type = LT_SPOT; red.color = { 1.0f, 0.08f, 0.10f }; red.intensity = 45000.0f; red.range = 420.0f;
		red.innerConeAngle = 14.0f; red.outerConeAngle = 34.0f;
		ctrl.policeRed = SpawnGTA3Light(scene, "Flatiron_Police_Red", red, { 555.0f, -462.0f, 150.0f }, { 500.0f, -470.0f, 150.0f });
		if (ctrl.policeRed) ctrl.allLights.push_back(ctrl.policeRed);
		KLightDesc blue = red; blue.color = { 0.06f, 0.44f, 1.0f };
		ctrl.policeBlue = SpawnGTA3Light(scene, "Flatiron_Police_Blue", blue, { 555.0f, -462.0f, 150.0f }, { 610.0f, -470.0f, 150.0f });
		if (ctrl.policeBlue) ctrl.allLights.push_back(ctrl.policeBlue);
	}

	void PopulateGTA3ChaosAlchemy(IKScene& scene, GTA3DynamicController& ctrl)
	{
		const glm::vec3 emCols[12] = {
			{ 0.05f, 0.95f, 1.00f }, { 1.00f, 0.08f, 0.62f }, { 1.00f, 0.55f, 0.05f }, { 0.12f, 1.00f, 0.30f },
			{ 0.45f, 0.12f, 1.00f }, { 1.00f, 0.15f, 0.12f }, { 0.08f, 0.92f, 1.00f }, { 1.00f, 0.10f, 0.70f },
			{ 1.00f, 0.72f, 0.08f }, { 0.15f, 1.00f, 0.55f }, { 1.00f, 0.20f, 0.85f }, { 0.10f, 0.85f, 1.00f },
		};
		for (int i = 0; i < 6; ++i)
		{
			ctrl.chaosEmissives.push_back(SpawnGTA3Box(scene, "ChaosFlyer_" + std::to_string(i),
				{ 556.0f, -465.0f, 0.0f }, { 8.0f, 5.0f, 14.0f }, emCols[i], emCols[i] * 22.0f, 0.0f, 0.25f, false));
		}
		for (int i = 6; i < 10; ++i)
		{
			ctrl.chaosEmissives.push_back(SpawnGTA3Box(scene, "ChaosSpinner_" + std::to_string(i),
				{ 540.0f, -386.0f, -180.0f }, { 5.0f, 34.0f, 5.0f }, emCols[i], emCols[i] * 24.0f, 0.0f, 0.25f, false));
		}
		for (int i = 10; i < 12; ++i)
		{
			ctrl.chaosEmissives.push_back(SpawnGTA3Box(scene, "ChaosLaser_" + std::to_string(i),
				{ 540.0f, -386.0f, -180.0f }, { 36.0f, 4.0f, 4.0f }, emCols[i], emCols[i] * 22.0f, 0.0f, 0.25f, false));
		}
		for (int i = 0; i < 8; ++i)
		{
			const glm::vec3 ext = (i < 4) ? glm::vec3(12.0f, 10.0f, 18.0f) : glm::vec3(5.0f, 28.0f, 22.0f);
			ctrl.chaosBlockers.push_back(SpawnGTA3Box(scene, "ChaosBlocker_" + std::to_string(i),
				{ 556.0f, -475.0f, 80.0f }, ext, { 0.72f, 0.72f, 0.72f }, { 0.0f, 0.0f, 0.0f }, 0.0f, 0.85f, false));
		}
		for (int i = 0; i < 8; ++i)
		{
			KLightDesc d; d.type = LT_SPOT; d.color = GTA3HueToRGB(float(i) / 8.0f);
			d.intensity = 52000.0f; d.range = 480.0f; d.innerConeAngle = 14.0f; d.outerConeAngle = 34.0f;
			IKEntityPtr e = SpawnGTA3Light(scene, "ChaosSpot_" + std::to_string(i), d, { 555.0f, -412.0f, 120.0f }, { 526.0f, -386.0f, -191.0f });
			if (e) { ctrl.chaosSpots.push_back(e); ctrl.allLights.push_back(e); }
		}
		for (int i = 0; i < 8; ++i)
		{
			KLightDesc d; d.type = LT_POINT; d.color = GTA3HueToRGB(float(i) / 8.0f + 0.15f);
			d.intensity = 24000.0f; d.range = 320.0f;
			IKEntityPtr e = SpawnGTA3Light(scene, "ChaosPoint_" + std::to_string(i), d, { 555.0f, -412.0f, 120.0f }, { 555.0f, -487.0f, 368.0f });
			if (e) { ctrl.chaosPoints.push_back(e); ctrl.allLights.push_back(e); }
		}
		for (int i = 0; i < 4; ++i)
		{
			KLightDesc d; d.type = LT_RECT_AREA; d.color = GTA3HueToRGB(float(i) / 4.0f + 0.3f);
			d.intensity = 2.8f; d.range = 280.0f; d.areaWidth = 54.0f; d.areaHeight = 22.0f; d.twoSided = true;
			IKEntityPtr e = SpawnGTA3Light(scene, "ChaosArea_" + std::to_string(i), d, { 544.0f, -386.0f, -191.0f }, { 580.0f, -386.0f, -191.0f });
			if (e) { ctrl.chaosAreas.push_back(e); ctrl.allLights.push_back(e); }
		}
		for (int i = 0; i < 4; ++i)
		{
			KLightDesc d; d.type = LT_POINT;
			d.color = (i % 2 == 0) ? glm::vec3(1.0f, 0.10f, 0.08f) : glm::vec3(0.06f, 0.48f, 1.0f);
			d.intensity = 42000.0f; d.range = 380.0f;
			IKEntityPtr e = SpawnGTA3Light(scene, "ChaosStrobe_" + std::to_string(i), d, { 556.0f, -450.0f, 100.0f }, { 556.0f, -487.0f, 100.0f });
			if (e) { ctrl.chaosStrobes.push_back(e); ctrl.allLights.push_back(e); }
		}
	}

	bool LoadGTA3DynamicPreset(IKEngine& engine, const ExampleSceneAsset& asset)
	{
		IKEntityPtr cityEntity = KECS::EntityManager->CreateEntity();
		IKRenderComponent* render = nullptr;
		IKTransformComponent* transform = nullptr;
		KAABBBox bound;
		if (cityEntity->RegisterComponent(CT_TRANSFORM, &transform) && cityEntity->RegisterComponent(CT_RENDER, &render) &&
			render->InitAsAsset(asset.resourcePath, false) &&
			render->GetLocalBound(bound) && !bound.IsNull())
		{
			cityEntity->SetName(asset.label);
			const glm::vec3 extent = bound.GetExtend();
			const float longestEdge = std::max({ extent.x, extent.y, extent.z });
			const float scale = (longestEdge > 0.0f) ? (ExampleSceneSize / longestEdge) * 10.6f : 1.0f;
			const glm::mat4 worldMat = glm::scale(glm::mat4(1.0f), glm::vec3(scale)) *
				glm::translate(glm::mat4(1.0f), -bound.GetCenter());
			transform->SetStatic(true);
			transform->SetFinal(worldMat);

			if (engine.GetScene()->Add(cityEntity))
			{
				KRenderApplication::SetSceneLightingPreset(false);

				auto ctrl = std::make_shared<GTA3DynamicController>();
				ctrl->preset = asset.alchemyPreset;
				ctrl->engine = &engine;
				if (asset.alchemyPreset == AP_GTA3_CITY_LIGHTS)
				{
					PopulateGTA3CityLights(*engine.GetScene(), *ctrl);
				}
				else
				{
					PopulateGTA3ChaosAlchemy(*engine.GetScene(), *ctrl);
				}
				ctrl->Tick(0.0f);

				IKEntityPtr tickEntity = KECS::EntityManager->CreateEntity();
				IKUserComponent* userComp = nullptr;
				if (tickEntity && tickEntity->RegisterComponent(CT_USER, &userComp))
				{
					tickEntity->SetName("GTA3_DynamicController");
					userComp->SetTick([ctrl](float dt) { ctrl->Tick(dt); });
					engine.GetScene()->Add(tickEntity);
				}
				else
				{
					ReleaseSceneEntity(tickEntity);
				}
				{
					std::lock_guard<std::mutex> lock(g_GTA3ControllerMutex);
					g_ActiveGTA3Controller = ctrl;
				}

				FrameAlchemyPreset(*engine.GetRenderCore(), asset.alchemyPreset, bound.Transform(worldMat), 1.0f);
				engine.Wait();
				KRenderApplication::SetAtmosphereTimeOfDay(22.50f, 185.0f, true);
				KRenderApplication::RefreshSceneGIAndLights();
				return true;
			}
			engine.GetScene()->Remove(cityEntity);
		}
		ReleaseSceneEntity(cityEntity);
		return false;
	}

	// =========================================================================
	// Master GI Alchemy & Regression Lab (6-Bay Procedural Torture Arena)
	//   Bay 1: Far-to-Near Colonnade & Recessed Alcove (L0/L1 distance invariance & dark noise)
	//   Bay 2: Cornell Multi-Bounce & PBR Material Gallery (color bleed & bounce energy)
	//   Bay 3: Narrow HDR Neon & Thin Window-Sill Wall + Distant Sweeping Car Light (flicker)
	//   Bay 4: Sealed Thin-Wall Bunker w/ Exterior Blazing Lights (zero light leak)
	//   Bay 5: Enclosed Dynamic Chaos & 1-Frame Blackout Arena (fast convergence & zero ghosting)
	//   Bay 6: Skylight Pergola & Contact Occlusion Plaza (macro SkyVis & near contact AO)
	// =========================================================================
	struct GIAlchemyLandmark
	{
		const char* name;
		glm::vec3 eye;
		glm::vec3 target;
	};

	constexpr int GIAlchemyLandmarkCount = 8;
	const GIAlchemyLandmark GIAlchemyLandmarks[GIAlchemyLandmarkCount] =
	{
		{ "1. Corridor Far",     {  16.0f,  4.2f, -42.0f }, { -62.2f, 4.2f, -42.0f } },
		{ "2. Corridor Near",    { -48.0f,  4.2f, -42.0f }, { -62.2f, 4.2f, -42.0f } },
		{ "3. Cornell Bounce",   { -47.0f,  5.5f,  15.5f }, { -47.0f, 5.5f, -13.0f } },
		{ "4. Neon Flicker Wall",{  -2.0f,  7.5f,  11.5f }, {  -2.0f, 7.5f, -12.0f } },
		{ "5. Sealed Bunker",    {  36.5f,  4.5f,   5.5f }, {  45.0f, 5.0f,  -5.0f } },
		{ "6. Chaos Arena",      { -38.0f,  6.0f,  51.5f }, { -38.0f, 5.0f,  34.0f } },
		{ "7. Skylight Plaza",   {  26.0f,  6.5f,  53.0f }, {  26.0f, 4.0f,  34.0f } },
		{ "8. Campus Overview",  {   0.0f, 92.0f, 112.0f }, {   0.0f, 4.0f,   0.0f } },
	};

	struct GIAlchemyLabController
	{
		IKEngine* engine = nullptr;
		float simTime = 0.0f;

		std::atomic<bool> animate{ true };
		std::atomic<float> speed{ 1.0f };
		std::atomic<bool> localLightsEnabled{ true };
		std::atomic<bool> emissivesEnabled{ true };
		std::atomic<int> pendingTeleport{ -1 };
		std::atomic<int> pendingLightingPreset{ -1 }; // 0=Midday, 1=Sunset, 2=Night, 3=PureEmissive

		bool lastLocalLightsEnabled = true;
		bool lastEmissivesEnabled = true;

		struct RestEntity { IKEntityPtr entity; glm::vec3 pos; float yaw; };
		std::vector<RestEntity> staticEmissives;
		std::vector<IKEntityPtr> allLights;
		IKEntityPtr neonCarBody;
		IKEntityPtr neonCarLight;
		std::vector<IKEntityPtr> chaosEmissives;
		std::vector<IKEntityPtr> chaosBlockers;
		std::vector<IKEntityPtr> chaosLights;

		void ApplyVisibilityToggles(bool lightsOn, bool emOn)
		{
			if (lightsOn != lastLocalLightsEnabled)
			{
				lastLocalLightsEnabled = lightsOn;
				for (const auto& l : allLights)
				{
					IKLightComponent* lc = nullptr;
					if (l && l->GetComponent(CT_LIGHT, &lc) && lc)
					{
						lc->SetEnabled(lightsOn);
					}
				}
			}
			if (emOn != lastEmissivesEnabled)
			{
				lastEmissivesEnabled = emOn;
				for (const auto& re : staticEmissives)
				{
					SetGTA3EntityPose(re.entity, emOn ? re.pos : glm::vec3(0.0f, -9000.0f, 0.0f), re.yaw);
				}
				if (!emOn)
				{
					SetGTA3EntityPose(neonCarBody, glm::vec3(0.0f, -9000.0f, 0.0f));
					for (const auto& e : chaosEmissives)
					{
						SetGTA3EntityPose(e, glm::vec3(0.0f, -9000.0f, 0.0f));
					}
				}
			}
		}

		void Tick(float dt)
		{
			if (!engine) return;

			const int tp = pendingTeleport.exchange(-1);
			if (tp >= 0 && tp < GIAlchemyLandmarkCount)
			{
				KCamera* cam = engine->GetRenderCore()->GetCamera();
				cam->SetPerspective(glm::radians(50.0f), cam->GetAspect(), 0.25f, 1200.0f);
				cam->SetViewMatrix(glm::lookAt(GIAlchemyLandmarks[tp].eye, GIAlchemyLandmarks[tp].target, glm::vec3(0.0f, 1.0f, 0.0f)));
			}

			const int lp = pendingLightingPreset.exchange(-1);
			if (lp >= 0)
			{
				if (lp == 0)
				{
					KRenderApplication::SetSceneLightingPreset(false);
					KRenderApplication::SetAtmosphereTimeOfDay(11.07f, 145.0f, true);
				}
				else if (lp == 1)
				{
					KRenderApplication::SetSceneLightingPreset(false);
					KRenderApplication::SetAtmosphereTimeOfDay(17.25f, 145.0f, true);
				}
				else if (lp == 2)
				{
					KRenderApplication::SetSceneLightingPreset(false);
					KRenderApplication::SetAtmosphereTimeOfDay(22.50f, 185.0f, true);
				}
				else if (lp == 3)
				{
					KRenderApplication::SetSceneLightingPreset(true);
				}
				KRenderApplication::RefreshSceneGIAndLights();
			}

			const bool lightsOn = localLightsEnabled.load();
			const bool emOn = emissivesEnabled.load();
			ApplyVisibilityToggles(lightsOn, emOn);

			const float clampedDt = std::min(std::max(dt, 0.0f), 0.05f);
			if (animate.load())
			{
				simTime += clampedDt * speed.load();
			}

			// Bay 3: Distant sweeping car headlight patrolling along z = +16.5 (foreground road, isolated from upper neon facade)
			{
				const float phase = std::fmod(simTime * 0.25f, 1.0f);
				const float carX = glm::mix(-15.0f, 11.0f, phase);
				const glm::vec3 carPos(carX, 1.2f, 16.5f);
				SetGTA3EntityPose(neonCarBody, emOn ? carPos : glm::vec3(0.0f, -9000.0f, 0.0f));
				SetGTA3LightPose(neonCarLight, carPos + glm::vec3(1.5f, 0.4f, 0.0f), carPos + glm::vec3(11.0f, -0.8f, 0.0f), nullptr, -1.0f, lightsOn);
			}

			// Bay 5: Enclosed Chaos Arena (center = -38, 0, +39)
			const glm::vec3 bay5Center(-38.0f, 5.5f, 39.0f);
			for (size_t i = 0; i < chaosEmissives.size(); ++i)
			{
				if (!emOn)
				{
					SetGTA3EntityPose(chaosEmissives[i], glm::vec3(0.0f, -9000.0f, 0.0f));
					continue;
				}
				const float a = simTime * (1.1f + 0.25f * float(i)) + float(i) * 1.5707963f;
				const glm::vec3 p = bay5Center + glm::vec3(std::cos(a) * 11.0f, std::sin(a * 1.6f) * 3.2f, std::sin(a) * 8.0f);
				SetGTA3EntityPose(chaosEmissives[i], p, a * 1.4f, a * 0.7f);
			}
			for (size_t i = 0; i < chaosBlockers.size(); ++i)
			{
				const float s = std::sin(simTime * (0.9f + 0.35f * float(i)) + float(i) * 2.1f);
				const float bx = -38.0f + s * 10.5f;
				const float bz = (i == 0) ? 35.0f : 43.0f;
				SetGTA3EntityPose(chaosBlockers[i], { bx, 5.0f, bz }, s * 0.35f);
			}
			for (size_t i = 0; i < chaosLights.size(); ++i)
			{
				const float a = simTime * (1.35f + 0.18f * float(i)) + float(i) * 1.0471975f;
				const glm::vec3 lpPos = bay5Center + glm::vec3(std::cos(a) * 13.0f, 2.2f + std::sin(a * 2.0f) * 2.4f, std::sin(a) * 9.0f);
				const glm::vec3 col = GTA3HueToRGB(simTime * 0.25f + float(i) / 6.0f);
				SetGTA3LightPose(chaosLights[i], lpPos, bay5Center + glm::vec3(0.0f, -3.5f, 0.0f), &col, 620.0f, lightsOn);
			}
		}
	};

	std::mutex g_GIAlchemyLabMutex;
	std::weak_ptr<GIAlchemyLabController> g_ActiveGIAlchemyLab;

	void PopulateGIAlchemyLab(IKScene& scene, GIAlchemyLabController& ctrl)
	{
		auto box = [&](const std::string& name, const glm::vec3& pos, const glm::vec3& halfExt,
			const glm::vec3& col, float rough = 0.82f, float yaw = 0.0f, float metal = 0.0f)
		{
			SpawnGTA3Box(scene, name, pos, halfExt, col, glm::vec3(0.0f), yaw, rough, true, metal);
		};
		auto neon = [&](const std::string& name, const glm::vec3& pos, const glm::vec3& halfExt,
			const glm::vec3& col, float emScale, float yaw = 0.0f)
		{
			if (IKEntityPtr e = SpawnGTA3Box(scene, name, pos, halfExt, col, col * emScale, yaw, 0.25f, true))
			{
				ctrl.staticEmissives.push_back({ e, pos, yaw });
			}
		};
		auto addPoint = [&](const std::string& name, const glm::vec3& pos, const glm::vec3& col, float inten, float range, bool castShadow = false)
		{
			KLightDesc d;
			d.type = LT_POINT; d.color = col; d.intensity = inten; d.range = range; d.castShadow = castShadow;
			if (IKEntityPtr e = SpawnGTA3Light(scene, name, d, pos, pos - glm::vec3(0, 1, 0))) ctrl.allLights.push_back(e);
		};
		auto addSpot = [&](const std::string& name, const glm::vec3& pos, const glm::vec3& tgt, const glm::vec3& col,
			float inten, float range, float innerDeg, float outerDeg, bool castShadow = false)
		{
			KLightDesc d;
			d.type = LT_SPOT; d.color = col; d.intensity = inten; d.range = range;
			d.innerConeAngle = innerDeg; d.outerConeAngle = outerDeg; d.castShadow = castShadow;
			if (IKEntityPtr e = SpawnGTA3Light(scene, name, d, pos, tgt)) ctrl.allLights.push_back(e);
		};

		// Master Campus Ground Slab (148m x 124m => adapts GlobalSDF h0 ~ 0.90m, L0_half ~ 58m)
		box("Lab_Ground", { 0.0f, -0.5f, 0.0f }, { 74.0f, 0.5f, 62.0f }, { 0.28f, 0.29f, 0.31f }, 0.88f);

		// =====================================================================
		// BAY 1: Far-to-Near Arched Colonnade & Recessed Emblem Alcove (84m long)
		// =====================================================================
		const glm::vec3 stone(0.50f, 0.46f, 0.41f);
		const glm::vec3 darkStone(0.36f, 0.33f, 0.30f);
		box("Bay1_Floor",     { -22.0f,  0.1f, -42.0f }, { 42.0f, 0.1f, 12.0f }, { 0.46f, 0.43f, 0.38f }, 0.85f);
		box("Bay1_WallNorth", { -22.0f,  6.0f, -54.0f }, { 42.0f, 6.0f,  0.6f }, stone, 0.86f);
		box("Bay1_WallSouth", { -22.0f,  6.0f, -30.0f }, { 42.0f, 6.0f,  0.6f }, stone, 0.86f);
		box("Bay1_WallWest",  { -63.6f,  6.0f, -42.0f }, {  0.6f, 6.0f, 12.6f }, darkStone, 0.86f);
		// Roof with central courtyard skylight opening x in [-28, -4] (mimics Sponza atrium!)
		box("Bay1_RoofWest",  { -46.0f, 12.3f, -42.0f }, { 18.2f, 0.5f, 12.6f }, stone, 0.88f);
		box("Bay1_RoofEast",  {   8.0f, 12.3f, -42.0f }, { 12.2f, 0.5f, 12.6f }, stone, 0.88f);
		box("Bay1_RoofSideN", { -16.0f, 12.3f, -51.4f }, { 12.0f, 0.5f,  3.2f }, stone, 0.88f);
		box("Bay1_RoofSideS", { -16.0f, 12.3f, -32.6f }, { 12.0f, 0.5f,  3.2f }, stone, 0.88f);
		// Colonnade pillars, upper lintels, and hanging banners
		const float pillarXs[6] = { -52.0f, -40.0f, -28.0f, -16.0f, -4.0f, 8.0f };
		const glm::vec3 bannerCols[3] = { { 0.58f, 0.08f, 0.06f }, { 0.07f, 0.38f, 0.12f }, { 0.08f, 0.16f, 0.54f } };
		for (int i = 0; i < 6; ++i)
		{
			box("Bay1_PilN_" + std::to_string(i), { pillarXs[i], 6.0f, -48.5f }, { 0.85f, 6.0f, 0.85f }, stone, 0.84f);
			box("Bay1_PilS_" + std::to_string(i), { pillarXs[i], 6.0f, -35.5f }, { 0.85f, 6.0f, 0.85f }, stone, 0.84f);
			if (i < 5)
			{
				const float midX = 0.5f * (pillarXs[i] + pillarXs[i + 1]);
				box("Bay1_LintelN_" + std::to_string(i), { midX, 10.6f, -48.5f }, { 5.2f, 1.2f, 0.75f }, stone, 0.86f);
				box("Bay1_LintelS_" + std::to_string(i), { midX, 10.6f, -35.5f }, { 5.2f, 1.2f, 0.75f }, stone, 0.86f);
				const glm::vec3& bc = bannerCols[i % 3];
				box("Bay1_BannerN_" + std::to_string(i), { midX, 5.2f, -48.5f }, { 1.4f, 3.4f, 0.12f }, bc, 0.90f);
				box("Bay1_BannerS_" + std::to_string(i), { midX, 5.2f, -35.5f }, { 1.4f, 3.4f, 0.12f }, bc, 0.90f);
			}
		}
		// Far-West Recessed Alcove + Multi-Faceted Emblem Relief ("Lab Lion") at x = -62.2
		box("Bay1_AlcoveFrameN", { -61.8f, 4.5f, -46.0f }, { 1.4f, 4.5f, 0.8f }, darkStone, 0.85f);
		box("Bay1_AlcoveFrameS", { -61.8f, 4.5f, -38.0f }, { 1.4f, 4.5f, 0.8f }, darkStone, 0.85f);
		box("Bay1_AlcoveTop",    { -61.8f, 9.5f, -42.0f }, { 1.4f, 0.9f, 4.8f }, darkStone, 0.85f);
		box("Bay1_EmblemBase",   { -62.4f, 4.2f, -42.0f }, { 0.45f, 2.2f, 2.2f }, { 0.48f, 0.43f, 0.36f }, 0.80f);
		box("Bay1_EmblemFacetL", { -62.0f, 4.2f, -43.3f }, { 0.55f, 1.5f, 0.75f }, { 0.46f, 0.41f, 0.34f }, 0.78f,  0.38f);
		box("Bay1_EmblemFacetR", { -62.0f, 4.2f, -40.7f }, { 0.55f, 1.5f, 0.75f }, { 0.46f, 0.41f, 0.34f }, 0.78f, -0.38f);
		box("Bay1_EmblemBoss",   { -61.7f, 4.2f, -42.0f }, { 0.60f, 1.0f, 0.90f }, { 0.52f, 0.47f, 0.40f }, 0.72f,  0.22f);

		// =====================================================================
		// BAY 2: Cornell Multi-Bounce & PBR Material Gallery
		// =====================================================================
		const glm::vec3 matteWhite(0.80f, 0.80f, 0.80f);
		box("Bay2_Floor",     { -47.0f,  0.1f,  -1.0f }, { 12.6f, 0.1f, 12.6f }, matteWhite, 0.88f);
		box("Bay2_WallLeft",  { -59.5f,  7.0f,  -1.0f }, {  0.5f, 7.0f, 12.6f }, { 0.85f, 0.06f, 0.05f }, 0.88f); // Vivid Red
		box("Bay2_WallRight", { -34.5f,  7.0f,  -1.0f }, {  0.5f, 7.0f, 12.6f }, { 0.06f, 0.82f, 0.10f }, 0.88f); // Vivid Green
		box("Bay2_WallBack",  { -47.0f,  7.0f, -13.5f }, { 12.6f, 7.0f,  0.5f }, matteWhite, 0.88f);             // Neutral Bounce Sensor
		box("Bay2_RoofNorth", { -47.0f, 14.2f,  -9.5f }, { 12.6f, 0.5f,  4.5f }, matteWhite, 0.88f);
		box("Bay2_RoofSouth", { -47.0f, 14.2f,   7.5f }, { 12.6f, 0.5f,  4.5f }, matteWhite, 0.88f);
		box("Bay2_BlueLintel",{ -47.0f, 12.8f,  11.5f }, { 12.0f, 1.2f,  0.6f }, { 0.08f, 0.22f, 0.85f }, 0.85f);
		box("Bay2_TallBlock", { -52.0f,  4.0f,  -5.5f }, {  2.2f, 4.0f,  2.2f }, matteWhite, 0.86f,  0.32f);
		box("Bay2_ShortBlock",{ -42.0f,  2.0f,  -2.5f }, {  2.2f, 2.0f,  2.2f }, matteWhite, 0.86f, -0.28f);
		// 4 PBR Material Swatches (Matte, Glossy Dielectric, Brushed Metal, Mirror Chrome)
		box("Bay2_MatMatte",  { -53.0f,  1.2f,   3.5f }, {  1.1f, 1.2f,  1.1f }, { 0.78f, 0.78f, 0.78f }, 0.90f, 0.0f, 0.0f);
		box("Bay2_MatGloss",  { -49.0f,  1.2f,   3.5f }, {  1.1f, 1.2f,  1.1f }, { 0.78f, 0.78f, 0.78f }, 0.20f, 0.0f, 0.0f);
		box("Bay2_MatBrushed",{ -45.0f,  1.2f,   3.5f }, {  1.1f, 1.2f,  1.1f }, { 0.88f, 0.72f, 0.40f }, 0.35f, 0.0f, 0.95f);
		box("Bay2_MatChrome", { -41.0f,  1.2f,   3.5f }, {  1.1f, 1.2f,  1.1f }, { 0.92f, 0.92f, 0.94f }, 0.08f, 0.0f, 1.00f);
		addPoint("Bay2_CornellCeilingLight", { -47.0f, 11.2f, -1.5f }, { 1.0f, 0.96f, 0.90f }, 520.0f, 30.0f, true);

		// =====================================================================
		// BAY 3: Narrow HDR Neon & Thin Window-Sill Anti-Flicker Wall
		// =====================================================================
		box("Bay3_Facade",    {  -2.0f,  9.0f, -12.6f }, { 15.0f, 9.0f,  0.6f }, { 0.56f, 0.54f, 0.52f }, 0.82f);
		box("Bay3_BaffleW",   { -17.5f,  9.0f,   0.0f }, {  0.5f, 9.0f, 13.0f }, { 0.42f, 0.42f, 0.44f }, 0.85f);
		box("Bay3_BaffleE",   {  13.5f,  9.0f,   0.0f }, {  0.5f, 9.0f, 13.0f }, { 0.42f, 0.42f, 0.44f }, 0.85f);
		// 3 stories x 5 columns of thin window sills (0.28m thick) & mullions (0.24m wide)
		for (int row = 0; row < 3; ++row)
		{
			const float wy = 3.2f + float(row) * 4.4f;
			for (int col = 0; col < 5; ++col)
			{
				const float wx = -12.0f + float(col) * 5.0f;
				box("Bay3_WinRecess_" + std::to_string(row * 5 + col), { wx, wy + 1.1f, -11.95f }, { 1.6f, 1.1f, 0.08f }, { 0.08f, 0.10f, 0.14f }, 0.25f);
				box("Bay3_WinSill_"   + std::to_string(row * 5 + col), { wx, wy - 0.08f, -11.65f }, { 1.9f, 0.14f, 0.42f }, { 0.62f, 0.60f, 0.57f }, 0.80f);
				box("Bay3_WinMull_"   + std::to_string(row * 5 + col), { wx, wy + 1.1f, -11.82f }, { 0.12f, 1.1f, 0.20f }, { 0.48f, 0.47f, 0.45f }, 0.78f);
			}
		}
		// 3 Narrow High-HDR Emissive Neon Signs mounted on brackets 1.7m in front of the wall (0.6m clear of sills)
		neon("Bay3_NeonMagenta", {  -6.5f,  7.6f, -10.3f }, { 2.8f, 0.55f, 0.32f }, { 1.00f, 0.06f, 0.55f }, 28.0f);
		neon("Bay3_NeonAmber",   {   2.5f,  8.2f, -10.3f }, { 0.52f, 4.2f, 0.32f }, { 1.00f, 0.58f, 0.05f }, 28.0f);
		neon("Bay3_NeonCyan",    { -13.5f,  8.0f, -10.3f }, { 0.45f, 3.8f, 0.32f }, { 0.05f, 0.85f, 1.00f }, 26.0f);
		// Animated distant patrolling vehicle + headlight (isolated on foreground road z=+16.5!)
		ctrl.neonCarBody = SpawnGTA3Box(scene, "Bay3_PatrolCar", { -10.0f, 1.2f, 16.5f }, { 1.8f, 0.65f, 0.9f },
			{ 0.95f, 0.90f, 0.70f }, { 4.5f, 4.2f, 3.0f }, 0.0f, 0.30f, false);
		{
			KLightDesc hl;
			hl.type = LT_SPOT; hl.color = { 1.0f, 0.94f, 0.82f }; hl.intensity = 450.0f; hl.range = 14.0f;
			hl.innerConeAngle = 14.0f; hl.outerConeAngle = 30.0f;
			ctrl.neonCarLight = SpawnGTA3Light(scene, "Bay3_PatrolHeadlight", hl, { -8.5f, 1.6f, 16.5f }, { 4.0f, 0.4f, 16.5f });
			if (ctrl.neonCarLight) ctrl.allLights.push_back(ctrl.neonCarLight);
		}

		// =====================================================================
		// BAY 4: Sealed Bunker w/ Blazing Exterior Shadow-Casting Lights (center = +42, 6, 0)
		// =====================================================================
		box("Bay4_Floor",   { 42.0f,  0.4f,  0.0f }, { 9.0f, 0.8f, 9.0f }, matteWhite, 0.88f);
		box("Bay4_Ceiling", { 42.0f, 11.8f,  0.0f }, { 9.0f, 0.9f, 9.0f }, matteWhite, 0.88f);
		box("Bay4_WallW",   { 34.0f,  6.0f,  0.0f }, { 0.9f, 6.4f, 9.0f }, matteWhite, 0.88f);
		box("Bay4_WallE",   { 50.0f,  6.0f,  0.0f }, { 0.9f, 6.4f, 9.0f }, matteWhite, 0.88f);
		box("Bay4_WallN",   { 42.0f,  6.0f, -8.0f }, { 9.0f, 6.4f, 0.9f }, matteWhite, 0.88f);
		box("Bay4_WallS",   { 42.0f,  6.0f,  8.0f }, { 9.0f, 6.4f, 0.9f }, matteWhite, 0.88f);
		// Blazing Shadow-Casting Exterior Lights & Emissives right outside the bunker walls!
		addPoint("Bay4_ExtHotW", { 30.5f, 5.5f,   0.0f }, { 1.0f, 0.32f, 0.06f }, 1600.0f, 22.0f, true);
		addPoint("Bay4_ExtHotE", { 53.5f, 5.5f,   0.0f }, { 0.08f, 0.85f, 1.0f }, 1600.0f, 22.0f, true);
		addPoint("Bay4_ExtHotN", { 42.0f, 5.5f, -11.5f }, { 1.0f, 0.12f, 0.72f }, 1600.0f, 22.0f, true);
		neon("Bay4_ExtEmissiveE", { 52.0f, 6.0f, 0.0f }, { 0.4f, 4.0f, 5.0f }, { 1.0f, 0.45f, 0.08f }, 30.0f);

		// =====================================================================
		// BAY 5: Enclosed Dynamic Chaos & 1-Frame Blackout Arena (center = -38, 7, +39)
		// =====================================================================
		const glm::vec3 arenaGrey(0.58f, 0.58f, 0.60f);
		box("Bay5_Floor",   { -38.0f,  0.2f, 39.0f }, { 21.0f, 0.2f, 15.0f }, arenaGrey, 0.86f);
		box("Bay5_Ceiling", { -38.0f, 14.4f, 39.0f }, { 21.0f, 0.5f, 15.0f }, arenaGrey, 0.88f);
		box("Bay5_WallW",   { -58.5f,  7.2f, 39.0f }, {  0.5f, 7.2f, 15.0f }, arenaGrey, 0.86f);
		box("Bay5_WallE",   { -17.5f,  7.2f, 39.0f }, {  0.5f, 7.2f, 15.0f }, arenaGrey, 0.86f);
		box("Bay5_WallN",   { -38.0f,  7.2f, 24.5f }, { 21.0f, 7.2f,  0.5f }, arenaGrey, 0.86f);
		box("Bay5_WallS",   { -38.0f,  7.2f, 53.5f }, { 21.0f, 7.2f,  0.5f }, arenaGrey, 0.86f);
		const glm::vec3 chaosCols[4] = {
			{ 0.06f, 0.92f, 1.00f }, { 1.00f, 0.08f, 0.60f }, { 1.00f, 0.60f, 0.06f }, { 0.15f, 1.00f, 0.25f }
		};
		for (int i = 0; i < 4; ++i)
		{
			ctrl.chaosEmissives.push_back(SpawnGTA3Box(scene, "Bay5_ChaosEm_" + std::to_string(i),
				{ -38.0f, 5.5f, 39.0f }, { 1.4f, 1.4f, 1.4f }, chaosCols[i], chaosCols[i] * 24.0f, 0.0f, 0.25f, false));
		}
		for (int i = 0; i < 2; ++i)
		{
			ctrl.chaosBlockers.push_back(SpawnGTA3Box(scene, "Bay5_ChaosBlocker_" + std::to_string(i),
				{ -38.0f, 5.0f, 35.0f + float(i) * 8.0f }, { 1.0f, 4.8f, 3.6f }, { 0.72f, 0.72f, 0.74f }, glm::vec3(0.0f), 0.0f, 0.85f, false));
		}
		for (int i = 0; i < 6; ++i)
		{
			KLightDesc d;
			d.type = (i % 2 == 0) ? LT_POINT : LT_SPOT;
			d.color = GTA3HueToRGB(float(i) / 6.0f);
			d.intensity = 620.0f; d.range = 32.0f; d.innerConeAngle = 20.0f; d.outerConeAngle = 42.0f;
			if (IKEntityPtr e = SpawnGTA3Light(scene, "Bay5_ChaosLight_" + std::to_string(i), d, { -38.0f, 7.0f, 39.0f }, { -38.0f, 0.0f, 39.0f }))
			{
				ctrl.chaosLights.push_back(e);
				ctrl.allLights.push_back(e);
			}
		}

		// =====================================================================
		// BAY 6: Skylight Pergola & Near-Field Contact Occlusion Plaza
		// =====================================================================
		const glm::vec3 plazaStone(0.68f, 0.66f, 0.62f);
		box("Bay6_Floor",     { 26.0f,  0.15f, 39.0f }, { 26.0f, 0.15f, 14.0f }, plazaStone, 0.85f);
		box("Bay6_WallNorth", { 26.0f,  6.0f,  25.5f }, { 26.0f, 6.0f,   0.5f }, plazaStone, 0.86f);
		// Pergola support columns + 7 overhead skylight louver beams
		for (int i = 0; i < 4; ++i)
		{
			const float px = 6.0f + float(i) * 13.0f;
			box("Bay6_ColN_" + std::to_string(i), { px, 5.5f, 28.5f }, { 0.75f, 5.5f, 0.75f }, plazaStone, 0.84f);
			box("Bay6_ColS_" + std::to_string(i), { px, 5.5f, 47.5f }, { 0.75f, 5.5f, 0.75f }, plazaStone, 0.84f);
		}
		for (int i = 0; i < 7; ++i)
		{
			const float bz = 28.5f + float(i) * 3.1f;
			box("Bay6_PergolaBeam_" + std::to_string(i), { 25.5f, 11.3f, bz }, { 21.0f, 0.55f, 0.65f }, plazaStone, 0.86f);
		}
		// Low Contact-Occlusion Overhang Canopy + Nested Plinths
		box("Bay6_CanopyTop",  { 16.0f, 3.1f, 38.0f }, { 6.5f, 0.35f, 5.0f }, { 0.64f, 0.62f, 0.58f }, 0.84f);
		box("Bay6_CanopyLeg1", { 10.2f, 1.5f, 33.6f }, { 0.45f, 1.5f, 0.45f }, { 0.56f, 0.54f, 0.50f }, 0.84f);
		box("Bay6_CanopyLeg2", { 21.8f, 1.5f, 33.6f }, { 0.45f, 1.5f, 0.45f }, { 0.56f, 0.54f, 0.50f }, 0.84f);
		box("Bay6_CanopyLeg3", { 10.2f, 1.5f, 42.4f }, { 0.45f, 1.5f, 0.45f }, { 0.56f, 0.54f, 0.50f }, 0.84f);
		box("Bay6_CanopyLeg4", { 21.8f, 1.5f, 42.4f }, { 0.45f, 1.5f, 0.45f }, { 0.56f, 0.54f, 0.50f }, 0.84f);
		box("Bay6_UnderBoxA",  { 14.5f, 0.9f, 37.5f }, { 1.4f, 0.9f, 1.4f }, { 0.72f, 0.70f, 0.66f }, 0.82f, 0.25f);
		box("Bay6_UnderBoxB",  { 18.2f, 0.6f, 39.2f }, { 1.1f, 0.6f, 1.1f }, { 0.76f, 0.44f, 0.22f }, 0.82f, -0.35f);
		// Stepped contact-shadow staircase
		for (int s = 0; s < 5; ++s)
		{
			box("Bay6_Step_" + std::to_string(s), { 38.0f, 0.45f + float(s) * 0.45f, 32.0f + float(s) * 1.6f },
				{ 6.0f, 0.45f + float(s) * 0.45f, 0.85f }, { 0.66f, 0.64f, 0.60f }, 0.85f);
		}
	}

	bool LoadGIAlchemyLabPreset(IKEngine& engine)
	{
		KRenderApplication::SetSceneLightingPreset(false);

		auto ctrl = std::make_shared<GIAlchemyLabController>();
		ctrl->engine = &engine;
		PopulateGIAlchemyLab(*engine.GetScene(), *ctrl);
		ctrl->Tick(0.0f);

		IKEntityPtr tickEntity = KECS::EntityManager->CreateEntity();
		IKUserComponent* userComp = nullptr;
		if (tickEntity && tickEntity->RegisterComponent(CT_USER, &userComp))
		{
			tickEntity->SetName("GIAlchemyLab_Controller");
			userComp->SetTick([ctrl](float dt) { ctrl->Tick(dt); });
			engine.GetScene()->Add(tickEntity);
		}
		else
		{
			ReleaseSceneEntity(tickEntity);
		}
		{
			std::lock_guard<std::mutex> lock(g_GIAlchemyLabMutex);
			g_ActiveGIAlchemyLab = ctrl;
		}

		KAABBBox bound;
		GetSceneBound(*engine.GetScene(), bound);
		FrameAlchemyPreset(*engine.GetRenderCore(), AP_GI_ALCHEMY_LAB, bound, 1.0f);
		engine.Wait();
		KRenderApplication::SetAtmosphereTimeOfDay(11.07f, 145.0f, true);
		KRenderApplication::RefreshSceneGIAndLights();
		return true;
	}

	// =========================================================================
	// Reflection Alchemy Lab (5-Bay RTR & Hybrid Denoise Torture Arena)
	// =========================================================================
	constexpr int ReflectionAlchemyLandmarkCount = 5;
	const GIAlchemyLandmark ReflectionAlchemyLandmarks[ReflectionAlchemyLandmarkCount] =
	{
		{ "1. Neon Floor + Mover", {   0.0f, 16.5f, 34.0f }, {   0.0f,  3.0f, -14.0f } },
		{ "2. Roughness Ramp",     { 240.0f, 16.0f, 38.0f }, { 240.0f,  5.0f, -15.0f } },
		{ "3. Contact Hardening",  { 480.0f, 12.0f, 26.0f }, { 480.0f,  6.0f, -10.0f } },
		{ "4. Moving Anti-Ghost",  { 720.0f, 14.0f, 26.0f }, { 720.0f,  4.0f, -14.0f } },
		{ "5. Off-Screen RTR",     { 960.0f, 13.0f, 16.0f }, { 960.0f, 12.0f, -18.0f } },
	};

	struct ReflectionAlchemyController
	{
		IKEngine* engine = nullptr;
		float simTime = 0.0f;
		float dollyTime = 0.0f;
		int activeBay = 0;
		std::atomic<bool> animate{ true };
		std::atomic<bool> sweepBlackout{ false };
		std::atomic<bool> autoDolly{ false };
		std::atomic<float> dollySpeed{ 2.5f };
		std::atomic<int> pendingTeleport{ -1 };
		IKEntityPtr bgMover;
		IKEntityPtr sweepNeon;
		IKEntityPtr sweepLight;

		void Tick(float dt)
		{
			if (!engine) return;
			const int tp = pendingTeleport.exchange(-1);
			if (tp >= 0 && tp < ReflectionAlchemyLandmarkCount)
			{
				activeBay = tp;
				dollyTime = 0.0f;
				if (KCamera* cam = engine->GetRenderCore()->GetCamera())
				{
					cam->SetViewMatrix(glm::lookAt(
						ReflectionAlchemyLandmarks[tp].eye,
						ReflectionAlchemyLandmarks[tp].target,
						glm::vec3(0.0f, 1.0f, 0.0f)));
				}
			}
			if (autoDolly.load())
			{
				dollyTime += std::min(dt, 0.05f) * std::max(0.2f, dollySpeed.load());
				if (KCamera* cam = engine->GetRenderCore()->GetCamera())
				{
					const int bayIdx = std::max(0, std::min(ReflectionAlchemyLandmarkCount - 1, activeBay));
					const auto& lm = ReflectionAlchemyLandmarks[bayIdx];
					const glm::vec3 fwd = glm::normalize(glm::vec3(lm.target.x - lm.eye.x, 0.0f, lm.target.z - lm.eye.z));
					const float offset = std::sin(dollyTime) * 16.0f;
					cam->SetViewMatrix(glm::lookAt(
						lm.eye + fwd * offset,
						lm.target,
						glm::vec3(0.0f, 1.0f, 0.0f)));
				}
			}
			if (animate.load())
			{
				simTime += std::min(dt, 0.05f);
			}
			if (bgMover)
			{
				IKTransformComponent* tf = nullptr;
				if (bgMover->GetComponent(CT_TRANSFORM, &tf) && tf)
				{
					tf->SetFinal(glm::translate(glm::mat4(1.0f),
						{ std::sin(simTime * 2.2f) * 18.0f, 6.0f + std::cos(simTime * 2.8f) * 3.0f, -70.0f }));
				}
			}
			const bool blk = sweepBlackout.load();
			const float sx = 720.0f + std::sin(simTime * 2.6f) * 18.0f;
			if (sweepNeon)
			{
				IKTransformComponent* tf = nullptr;
				if (sweepNeon->GetComponent(CT_TRANSFORM, &tf) && tf)
				{
					tf->SetFinal(glm::translate(glm::mat4(1.0f), { sx, blk ? -200.0f : 10.0f, -20.0f }));
				}
			}
			if (sweepLight)
			{
				IKTransformComponent* tf = nullptr;
				IKLightComponent* lc = nullptr;
				if (sweepLight->GetComponent(CT_TRANSFORM, &tf) && tf)
				{
					tf->SetPosition({ sx, 12.0f, -15.0f });
				}
				if (sweepLight->GetComponent(CT_LIGHT, &lc) && lc)
				{
					lc->SetEnabled(!blk);
					lc->SetIntensity(blk ? 0.0f : 180.0f);
				}
			}
		}
	};

	std::mutex g_ReflectionAlchemyMutex;
	std::weak_ptr<ReflectionAlchemyController> g_ActiveReflectionAlchemy;

	bool LoadReflectionAlchemyLabPreset(IKEngine& engine)
	{
		KRenderApplication::SetSceneLightingPreset(false);
		IKScene& scene = *engine.GetScene();
		auto ctrl = std::make_shared<ReflectionAlchemyController>();
		ctrl->engine = &engine;

		auto spawnPt = [&](const std::string& name, const glm::vec3& pos, const glm::vec3& col, float inten, float range) -> IKEntityPtr
		{
			KLightDesc d;
			d.type = LT_POINT;
			d.color = col;
			d.intensity = inten;
			d.range = range;
			return SpawnGTA3Light(scene, name, d, pos, pos + glm::vec3(0.0f, -1.0f, 0.0f));
		};

		// Bay 1 (x = 0): Glossy Neon Floor + Active Background Mover
		SpawnGTA3Box(scene, "R1_FloorDiel",   { -18.0f,  0.0f,   0.0f }, { 18.0f, 1.0f, 40.0f }, { 0.30f, 0.30f, 0.32f }, { 0,0,0 }, 0.0f, 0.14f, true, 0.0f);
		SpawnGTA3Box(scene, "R1_FloorMetal",  {  18.0f,  0.0f,   0.0f }, { 18.0f, 1.0f, 40.0f }, { 0.72f, 0.72f, 0.76f }, { 0,0,0 }, 0.0f, 0.14f, true, 0.90f);
		SpawnGTA3Box(scene, "R1_BackWall",    {   0.0f, 18.0f, -34.0f }, { 38.0f, 18.0f, 1.0f }, { 0.42f, 0.42f, 0.44f }, { 0,0,0 }, 0.0f, 0.85f, true, 0.0f);
		SpawnGTA3Box(scene, "R1_LeftWall",    { -37.0f, 18.0f,   0.0f }, {  1.0f, 18.0f, 40.0f }, { 0.38f, 0.38f, 0.40f }, { 0,0,0 }, 0.0f, 0.85f, true, 0.0f);
		SpawnGTA3Box(scene, "R1_RightWall",   {  37.0f, 18.0f,   0.0f }, {  1.0f, 18.0f, 40.0f }, { 0.38f, 0.38f, 0.40f }, { 0,0,0 }, 0.0f, 0.85f, true, 0.0f);
		SpawnGTA3Box(scene, "R1_NeonCyan",    { -16.0f, 14.0f, -32.0f }, {  1.2f, 10.0f, 0.8f }, { 0.10f, 0.95f, 1.00f }, {  1.8f, 19.0f, 22.0f }, 0.0f, 0.2f, true, 0.0f);
		SpawnGTA3Box(scene, "R1_NeonMagenta", {   0.0f, 14.0f, -32.0f }, {  9.5f,  1.2f, 0.8f }, { 1.00f, 0.12f, 0.75f }, { 22.0f,  2.2f, 16.0f }, 0.0f, 0.2f, true, 0.0f);
		SpawnGTA3Box(scene, "R1_NeonAmber",   {  16.0f, 14.0f, -32.0f }, {  1.2f, 10.0f, 0.8f }, { 1.00f, 0.72f, 0.18f }, { 22.0f, 15.0f,  3.5f }, 0.0f, 0.2f, true, 0.0f);
		spawnPt("R1_Fill", { 0.0f, 26.0f, -10.0f }, { 0.95f, 0.96f, 1.0f }, 140.0f, 80.0f);
		ctrl->bgMover = SpawnGTA3Box(scene, "R1_BgMover", { 0.0f, 6.0f, -70.0f }, { 3.0f, 3.0f, 3.0f }, { 0.85f, 0.35f, 0.20f }, { 0,0,0 }, 0.0f, 0.4f, false, 0.0f);

		// Bay 2 (x = 240): 6-Band Roughness Ramp (0.04 -> 0.70, Dielectric + Metal)
		const float roughs[6] = { 0.04f, 0.10f, 0.20f, 0.35f, 0.50f, 0.70f };
		for (int i = 0; i < 6; ++i)
		{
			const float px = 210.0f + i * 12.0f;
			SpawnGTA3Box(scene, "R2_Diel_" + std::to_string(i),  { px, 0.0f,  10.0f }, { 6.0f, 1.0f, 14.0f }, { 0.28f, 0.28f, 0.30f }, { 0,0,0 }, 0.0f, roughs[i], true, 0.0f);
			SpawnGTA3Box(scene, "R2_Metal_" + std::to_string(i), { px, 0.0f, -16.0f }, { 6.0f, 1.0f, 12.0f }, { 0.76f, 0.76f, 0.80f }, { 0,0,0 }, 0.0f, roughs[i], true, 0.95f);
		}
		SpawnGTA3Box(scene, "R2_BackWall", { 240.0f, 20.0f, -32.0f }, { 42.0f, 20.0f, 1.0f }, { 0.22f, 0.24f, 0.28f }, { 0,0,0 }, 0.0f, 0.85f, true, 0.0f);
		SpawnGTA3Box(scene, "R2_StripTop", { 240.0f, 22.0f, -30.5f }, { 36.0f,  1.4f, 0.8f }, { 0.15f, 0.92f, 1.00f }, {  3.0f, 18.0f, 22.0f }, 0.0f, 0.2f, true, 0.0f);
		SpawnGTA3Box(scene, "R2_StripMid", { 240.0f, 13.0f, -30.5f }, { 36.0f,  1.4f, 0.8f }, { 1.00f, 0.18f, 0.68f }, { 20.0f,  3.0f, 14.0f }, 0.0f, 0.2f, true, 0.0f);
		SpawnGTA3Box(scene, "R2_StripBot", { 240.0f,  5.0f, -30.5f }, { 36.0f,  1.0f, 0.8f }, { 1.00f, 0.78f, 0.18f }, { 18.0f, 14.0f,  3.0f }, 0.0f, 0.2f, true, 0.0f);
		spawnPt("R2_Fill", { 240.0f, 28.0f, 0.0f }, { 1.0f, 0.98f, 0.95f }, 120.0f, 90.0f);

		// Bay 3 (x = 480): Contact Hardening & Silhouette Sharpness
		SpawnGTA3Box(scene, "R3_Floor",    { 480.0f,  0.0f,   0.0f }, { 36.0f,  1.0f, 36.0f }, { 0.35f, 0.36f, 0.38f }, { 0,0,0 }, 0.0f, 0.18f, true, 0.80f);
		SpawnGTA3Box(scene, "R3_BackWall", { 480.0f, 18.0f, -34.0f }, { 36.0f, 18.0f,  1.0f }, { 0.25f, 0.26f, 0.28f }, { 0,0,0 }, 0.0f, 0.85f, true, 0.0f);
		SpawnGTA3Box(scene, "R3_PillarL",  { 466.0f, 13.0f, -10.0f }, {  2.2f, 12.0f,  2.2f }, { 0.95f, 0.18f, 0.15f }, { 10.0f,  1.5f, 1.2f }, 0.0f, 0.25f, true, 0.0f);
		SpawnGTA3Box(scene, "R3_PillarC",  { 480.0f, 13.0f, -10.0f }, {  2.2f, 12.0f,  2.2f }, { 0.15f, 0.95f, 0.30f }, {  1.5f, 11.0f, 2.5f }, 0.0f, 0.25f, true, 0.0f);
		SpawnGTA3Box(scene, "R3_PillarR",  { 494.0f, 13.0f, -10.0f }, {  2.2f, 12.0f,  2.2f }, { 1.00f, 0.72f, 0.12f }, { 12.0f,  8.5f, 1.2f }, 0.0f, 0.25f, true, 0.0f);
		SpawnGTA3Box(scene, "R3_ForeBlk",  { 474.0f,  4.5f,   8.0f }, {  3.5f,  3.5f,  1.5f }, { 0.14f, 0.15f, 0.18f }, { 0,0,0 }, 0.0f, 0.75f, true, 0.0f);
		spawnPt("R3_Fill", { 480.0f, 24.0f, 6.0f }, { 1.0f, 0.98f, 0.95f }, 160.0f, 80.0f);

		// Bay 4 (x = 720): Fast Sweeping Neon & Instant Blackout Anti-Ghosting
		SpawnGTA3Box(scene, "R4_Floor",     { 720.0f,  0.0f,   0.0f }, { 36.0f,  1.0f, 36.0f }, { 0.55f, 0.55f, 0.58f }, { 0,0,0 }, 0.0f, 0.14f, true, 0.85f);
		SpawnGTA3Box(scene, "R4_BackWall",  { 720.0f, 18.0f, -34.0f }, { 36.0f, 18.0f,  1.0f }, { 0.12f, 0.12f, 0.14f }, { 0,0,0 }, 0.0f, 0.85f, true, 0.0f);
		SpawnGTA3Box(scene, "R4_Ceiling",   { 720.0f, 32.0f,   0.0f }, { 36.0f,  1.0f, 36.0f }, { 0.12f, 0.12f, 0.14f }, { 0,0,0 }, 0.0f, 0.85f, true, 0.0f);
		SpawnGTA3Box(scene, "R4_LeftWall",  { 685.0f, 16.0f,   0.0f }, {  1.0f, 16.0f, 36.0f }, { 0.12f, 0.12f, 0.14f }, { 0,0,0 }, 0.0f, 0.85f, true, 0.0f);
		SpawnGTA3Box(scene, "R4_RightWall", { 755.0f, 16.0f,   0.0f }, {  1.0f, 16.0f, 36.0f }, { 0.12f, 0.12f, 0.14f }, { 0,0,0 }, 0.0f, 0.85f, true, 0.0f);
		ctrl->sweepNeon  = SpawnGTA3Box(scene, "R4_SweepNeon", { 720.0f, 10.0f, -20.0f }, { 2.5f, 7.5f, 1.2f }, { 1.0f, 0.15f, 0.75f }, { 24.0f, 2.5f, 18.0f }, 0.0f, 0.2f, false, 0.0f);
		ctrl->sweepLight = spawnPt("R4_SweepLight", { 720.0f, 12.0f, -15.0f }, { 1.0f, 0.25f, 0.80f }, 180.0f, 65.0f);

		// Bay 5 (x = 960): Off-Screen Behind-Camera RTR Corridor
		SpawnGTA3Box(scene, "R5_FrontReflector", { 960.0f, 14.0f, -18.0f }, { 32.0f, 14.0f,  1.0f }, { 0.80f, 0.82f, 0.85f }, { 0,0,0 }, 0.0f, 0.12f, true, 0.92f);
		SpawnGTA3Box(scene, "R5_Floor",          { 960.0f,  0.0f,   4.0f }, { 34.0f,  1.0f, 34.0f }, { 0.35f, 0.36f, 0.38f }, { 0,0,0 }, 0.0f, 0.22f, true, 0.60f);
		SpawnGTA3Box(scene, "R5_BehindWall",     { 960.0f, 14.0f,  44.0f }, { 34.0f, 14.0f,  1.0f }, { 0.25f, 0.25f, 0.28f }, { 0,0,0 }, 0.0f, 0.85f, true, 0.0f);
		SpawnGTA3Box(scene, "R5_BehindCyan",     { 946.0f, 14.0f,  42.0f }, {  3.5f,  9.0f,  1.0f }, { 0.10f, 0.95f, 1.00f }, {  2.0f, 18.0f, 22.0f }, 0.0f, 0.2f, true, 0.0f);
		SpawnGTA3Box(scene, "R5_BehindGold",     { 960.0f, 14.0f,  42.0f }, {  3.5f,  9.0f,  1.0f }, { 1.00f, 0.78f, 0.12f }, { 22.0f, 16.0f,  2.5f }, 0.0f, 0.2f, true, 0.0f);
		SpawnGTA3Box(scene, "R5_BehindRed",      { 974.0f, 14.0f,  42.0f }, {  3.5f,  9.0f,  1.0f }, { 1.00f, 0.12f, 0.22f }, { 22.0f,  2.0f,  3.5f }, 0.0f, 0.2f, true, 0.0f);
		spawnPt("R5_Fill", { 960.0f, 20.0f, 12.0f }, { 0.95f, 0.96f, 1.0f }, 120.0f, 80.0f);

		IKEntityPtr tickEntity = KECS::EntityManager->CreateEntity();
		IKUserComponent* userComp = nullptr;
		if (tickEntity && tickEntity->RegisterComponent(CT_USER, &userComp))
		{
			tickEntity->SetName("ReflectionAlchemyLab_Controller");
			userComp->SetTick([ctrl](float dt) { ctrl->Tick(dt); });
			scene.Add(tickEntity);
		}
		else
		{
			ReleaseSceneEntity(tickEntity);
		}
		{
			std::lock_guard<std::mutex> lock(g_ReflectionAlchemyMutex);
			g_ActiveReflectionAlchemy = ctrl;
		}

		KAABBBox bound;
		GetSceneBound(scene, bound);
		FrameAlchemyPreset(*engine.GetRenderCore(), AP_REFLECTION_ALCHEMY_LAB, bound, 1.0f);
		engine.Wait();
		KRenderApplication::SetAtmosphereTimeOfDay(22.0f, 185.0f, true);
		KRenderApplication::RefreshSceneGIAndLights();
		return true;
	}

	bool LoadAlchemyPresetScene(IKEngine& engine, const ExampleSceneAsset& asset)
	{
		if (asset.alchemyPreset == AP_GI_ALCHEMY_LAB)
		{
			return LoadGIAlchemyLabPreset(engine);
		}
		if (asset.alchemyPreset == AP_REFLECTION_ALCHEMY_LAB)
		{
			return LoadReflectionAlchemyLabPreset(engine);
		}
		if (asset.alchemyPreset == AP_GTA3_CITY_LIGHTS || asset.alchemyPreset == AP_GTA3_CHAOS_ALCHEMY)
		{
			return LoadGTA3DynamicPreset(engine, asset);
		}

		IKEntityPtr entity = KECS::EntityManager->CreateEntity();
		IKRenderComponent* render = nullptr;
		IKTransformComponent* transform = nullptr;
		KAABBBox bound;
		if (entity->RegisterComponent(CT_TRANSFORM, &transform) && entity->RegisterComponent(CT_RENDER, &render) &&
			render->InitAsAsset(asset.resourcePath, false) &&
			render->GetLocalBound(bound) && !bound.IsNull())
		{
			entity->SetName(asset.label);
			transform->SetStatic(true);
			transform->SetFinal(glm::mat4(1.0f));
			if (engine.GetScene()->Add(entity))
			{
				KRenderApplication::SetSceneLightingPreset(true);

				PopulateAlchemyPresetLights(*engine.GetScene(), asset.alchemyPreset);
				FrameAlchemyPreset(*engine.GetRenderCore(), asset.alchemyPreset, bound, 1.0f);
				engine.Wait();
				KRenderApplication::RefreshSceneGIAndLights();
				return true;
			}
			engine.GetScene()->Remove(entity);
		}
		ReleaseSceneEntity(entity);
		return false;
	}

	bool LoadExampleScene(IKEngine& engine, const ExampleSceneAsset& asset)
	{
		if (asset.alchemyPreset != AP_NONE)
		{
			return LoadAlchemyPresetScene(engine, asset);
		}

		KRenderApplication::SetSceneLightingPreset(false);
		IKEntityPtr entity = KECS::EntityManager->CreateEntity();
		IKRenderComponent* render = nullptr;
		IKTransformComponent* transform = nullptr;
		KAABBBox bound;
		if (entity->RegisterComponent(CT_TRANSFORM, &transform) && entity->RegisterComponent(CT_RENDER, &render) &&
			render->InitAsAsset(asset.resourcePath, false) &&
			render->GetLocalBound(bound) && !bound.IsNull())
		{
			entity->SetName(asset.label);
			const glm::vec3 extent = bound.GetExtend();
			const float longestEdge = std::max({ extent.x, extent.y, extent.z });
			std::string lowerResPath = asset.resourcePath;
			std::transform(lowerResPath.begin(), lowerResPath.end(), lowerResPath.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			const bool isCS2Inferno = (lowerResPath.find("cs2_inferno") != std::string::npos);
			// CS2 Inferno is authored in meters (178.6m x 45.8m x 190.7m); load at 100x (1 unit = 1 cm)
			// to match Sponza.scene / Bonza.scene and KCameraMoveController (300 cm/s) without manual scaling.
			const float scale = isCS2Inferno
				? 100.0f
				: (longestEdge > 0.0f ? ExampleSceneSize / longestEdge : 0.0f);
			if (longestEdge > 0.0f && std::isfinite(scale) && scale > 0.0f)
			{
				// Center the entire glTF scene and fit its longest edge to engine units.
				const glm::mat4 normMat = glm::scale(glm::mat4(1), glm::vec3(scale)) *
					glm::translate(glm::mat4(1), -bound.GetCenter());
				transform->SetFinal(normMat);
				bound = bound.Transform(transform->GetFinal());
				if (engine.GetScene()->Add(entity))
				{
					if (IKAssetLoaderPtr loader = KAssetLoader::GetLoader(asset.resourcePath.c_str()))
					{
						std::vector<KMeshRawData::Light> importedLights;
						if (loader->LoadLights(asset.resourcePath.c_str(), importedLights))
						{
							bool assignedPrimarySun = false;
							for (const KMeshRawData::Light& imp : importedLights)
							{
								IKEntityPtr lightEntity = KECS::EntityManager->CreateEntity();
								IKTransformComponent* lightTf = nullptr;
								IKLightComponent* lightComp = nullptr;
								if (lightEntity && lightEntity->RegisterComponent(CT_TRANSFORM, &lightTf) && lightEntity->RegisterComponent(CT_LIGHT, &lightComp))
								{
									lightEntity->SetName(imp.name);
									lightTf->SetFinal(normMat * imp.worldMatrix);
									KLightDesc desc;
									desc.type = static_cast<LightType>(imp.type);
									desc.color = imp.color;
									if (desc.type == LT_DIRECTIONAL)
									{
										// glTF KHR_lights_punctual directional lights use physical lux (e.g. CS2 Inferno exports 2049 lux),
										// whereas KApp's scene-referred sun radiance scale is ~1..8 (matching KSkyAtmosphere Clear Day ~3.0).
										// Normalize physical lux exports (> 20) into engine radiance so Cube Skybox mode does not blow out GI.
										desc.intensity = (imp.intensity > 20.0f)
											? glm::clamp(imp.intensity / 600.0f, 1.0f, 8.0f)
											: imp.intensity;
									}
									else
									{
										desc.intensity = imp.intensity * scale * scale;
									}
									desc.range = std::max(imp.range * scale, 10.0f);
									desc.innerConeAngle = imp.innerConeAngle;
									desc.outerConeAngle = imp.outerConeAngle;
									desc.castShadow = (desc.type == LT_DIRECTIONAL || desc.type == LT_SPOT);
									if (desc.type == LT_DIRECTIONAL && !assignedPrimarySun)
									{
										desc.isPrimarySun = true;
										assignedPrimarySun = true;
									}
									lightComp->SetDesc(desc);
									if (!engine.GetScene()->Add(lightEntity))
									{
										ReleaseSceneEntity(lightEntity);
									}
								}
								else
								{
									ReleaseSceneEntity(lightEntity);
								}
							}
						}
					}
					if (isCS2Inferno)
					{
						KCamera* cam = engine.GetRenderCore()->GetCamera();
						if (cam)
						{
							cam->SetPerspective(glm::radians(45.0f), cam->GetAspect(), 5.0f, 60000.0f);
							cam->SetViewMatrix(glm::lookAt(
								glm::vec3(5492.76f, 686.60f, 6408.22f),
								glm::vec3(3694.58f, 551.73f, 4010.65f),
								glm::vec3(0.0f, 1.0f, 0.0f)));
						}
						if (auto* ctrl = engine.GetRenderCore()->GetCameraController())
						{
							ctrl->SetSpeed(1.5f);
						}
					}
					else
					{
						FrameScene(*engine.GetRenderCore(), bound);
					}
					engine.Wait();
					KRenderApplication::RefreshSceneGIAndLights();
					return true;
				}
				engine.GetScene()->Remove(entity);
			}
		}
		ReleaseSceneEntity(entity);
		return false;
	}

	class ExampleScenePicker
	{
		IKEngine& m_Engine;
		const std::vector<ExampleSceneAsset> m_Scenes;
		int m_CurrentScene;
		int m_FailedScene = NoScene;
		float m_SceneScale = 1.0f;
		float m_LastRequestedScale = 1.0f;
		float m_AppliedScale = 1.0f; // Game thread only.
		bool m_FrameRequested = false;
		bool m_RequestToggleOpen = false;
		bool m_LastCollapsed = true;
		std::string m_StartupSceneName;
		char m_SceneFilter[128] = {};
		std::atomic<bool> m_SwitchPending{ false };
		std::atomic<bool> m_ScaleUpdatePending{ false };

		void RequestScene(int index)
		{
			m_SwitchPending.store(true);
			m_SceneScale = m_LastRequestedScale = 1.0f;
			m_FrameRequested = false;
			// ImGui runs on the render thread; the game thread owns scene entities.
			GetTaskGraphManager()->CreateAndDispatch(MakeLambdaTaskWork([this, index]()
			{
				m_Engine.Wait();
				{
					std::lock_guard<std::mutex> lock(g_GTA3ControllerMutex);
					g_ActiveGTA3Controller.reset();
				}
				{
					std::lock_guard<std::mutex> lock(g_GIAlchemyLabMutex);
					g_ActiveGIAlchemyLab.reset();
				}
				{
					std::lock_guard<std::mutex> lock(g_ReflectionAlchemyMutex);
					g_ActiveReflectionAlchemy.reset();
				}
				UnloadScene(*m_Engine.GetScene());
				m_Engine.GetRenderCore()->CollectUnusedResources();
				if (index == NoScene)
				{
					KRenderApplication::SetSceneLightingPreset(false);
					KRenderApplication::RefreshSceneGIAndLights();
				}
				const bool loaded = index == NoScene || LoadExampleScene(m_Engine, m_Scenes[index]);
				if (!loaded)
				{
					KRenderApplication::SetSceneLightingPreset(false);
					KRenderApplication::RefreshSceneGIAndLights();
				}
				m_CurrentScene = loaded ? index : NoScene;
				m_FailedScene = loaded ? NoScene : index;
				m_AppliedScale = 1.0f;
				m_SwitchPending.store(false);
			}), NamedThread::GAME_THREAD, {});
		}

		void RequestScale(float scale, bool frameScene)
		{
			if (!std::isfinite(scale) || scale <= 0.0f)
				return;
			m_LastRequestedScale = scale;
			m_FrameRequested = false;
			m_ScaleUpdatePending.store(true);
			GetTaskGraphManager()->CreateAndDispatch(MakeLambdaTaskWork([this, scale, frameScene]()
			{
				m_Engine.Wait();
				KAABBBox bound;
				if (ScaleScene(*m_Engine.GetScene(), scale / m_AppliedScale, bound))
				{
					m_AppliedScale = scale;
					if (frameScene)
					{
						if (m_CurrentScene >= 0 && m_Scenes[m_CurrentScene].alchemyPreset != AP_NONE)
							FrameAlchemyPreset(*m_Engine.GetRenderCore(), m_Scenes[m_CurrentScene].alchemyPreset, bound, m_AppliedScale);
						else
							FrameScene(*m_Engine.GetRenderCore(), bound);
					}
					KRenderApplication::RefreshSceneGIAndLights();
				}
				m_ScaleUpdatePending.store(false);
			}), NamedThread::GAME_THREAD, {});
		}
	public:
		ExampleScenePicker(IKEngine& engine, bool startupSceneLoaded, const std::string& startupSceneName)
			: m_Engine(engine), m_Scenes(FindExampleScenes()), m_CurrentScene(startupSceneLoaded ? StartupScene : NoScene), m_StartupSceneName(startupSceneName)
		{
		}

		void Draw()
		{
			const ImGuiIO& io = ImGui::GetIO();
			if (!io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_F3, false))
			{
				m_RequestToggleOpen = true;
			}

			const float uiScale = std::max(1.0f, ImGui::GetFontSize() / 16.0f);
			const float menuHeight = ImGui::GetFrameHeight();
			const float expandedWidth = std::min(340.0f * uiScale, io.DisplaySize.x * 0.45f);
			ImGui::SetNextWindowPos(ImVec2(10.0f, menuHeight + 8.0f), ImGuiCond_FirstUseEver);
			ImGui::SetNextWindowSize(ImVec2(expandedWidth, 0.0f), ImGuiCond_FirstUseEver);
			ImGui::SetNextWindowCollapsed(true, ImGuiCond_FirstUseEver);
			if (m_RequestToggleOpen)
			{
				m_RequestToggleOpen = false;
				ImGui::SetNextWindowCollapsed(!m_LastCollapsed, ImGuiCond_Always);
			}
			ImGui::SetNextWindowBgAlpha(0.90f);
			const bool expanded = ImGui::Begin("Sample Scenes [F3]", nullptr, ImGuiWindowFlags_None);
			m_LastCollapsed = ImGui::IsWindowCollapsed();
			if (expanded)
			{
				if (m_SwitchPending.load())
				{
					ImGui::TextUnformatted("Updating scene...");
				}
				else
				{
					const char* startupLabel = m_StartupSceneName.empty() ? "Startup scene" : m_StartupSceneName.c_str();
					const char* current = m_CurrentScene >= 0 ? m_Scenes[m_CurrentScene].label.c_str() :
						(m_CurrentScene == StartupScene ? startupLabel : "None");
					int requested = m_CurrentScene;
					std::string filterLower = m_SceneFilter;
					std::transform(filterLower.begin(), filterLower.end(), filterLower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					int matchCount = 0;
					for (int i = 0; i < static_cast<int>(m_Scenes.size()); ++i)
					{
						if (filterLower.empty()) { ++matchCount; continue; }
						std::string labelLower = m_Scenes[i].label;
						std::transform(labelLower.begin(), labelLower.end(), labelLower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
						if (labelLower.find(filterLower) != std::string::npos) ++matchCount;
					}

					const float clearW = ImGui::CalcTextSize("X").x + ImGui::GetStyle().FramePadding.x * 2.0f + 4.0f;
					const bool hasFilter = m_SceneFilter[0] != '\0';
					ImGui::SetNextItemWidth(hasFilter ? -(clearW + ImGui::GetStyle().ItemSpacing.x) : -1.0f);
					ImGui::InputTextWithHint("##scene_filter", "Filter scenes...", m_SceneFilter, sizeof(m_SceneFilter));
					if (hasFilter)
					{
						ImGui::SameLine();
						if (ImGui::Button("X##clear_scene_filter", ImVec2(clearW, 0.0f)))
						{
							m_SceneFilter[0] = '\0';
							filterLower.clear();
						}
						ImGui::TextDisabled("%d / %zu match%s", matchCount, m_Scenes.size(), matchCount == 1 ? "" : "es");
					}

					ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Scene").x - 10.0f);
					if (ImGui::BeginCombo("Scene", current, ImGuiComboFlags_HeightLarge))
					{
						if (filterLower.empty() && ImGui::Selectable("None", m_CurrentScene == NoScene))
							requested = NoScene;
						for (int i = 0; i < static_cast<int>(m_Scenes.size()); ++i)
						{
							if (!filterLower.empty())
							{
								std::string labelLower = m_Scenes[i].label;
								std::transform(labelLower.begin(), labelLower.end(), labelLower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
								if (labelLower.find(filterLower) == std::string::npos)
									continue;
							}
							const bool selected = i == m_CurrentScene;
							if (ImGui::Selectable(m_Scenes[i].label.c_str(), selected))
								requested = i;
							if (selected)
								ImGui::SetItemDefaultFocus();
						}
						ImGui::EndCombo();
					}
					if (m_Scenes.empty())
						ImGui::TextUnformatted("No scenes in Models/scenes or Khronos glTF samples.");
					if (m_FailedScene != NoScene)
						ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "Could not load %s", m_Scenes[m_FailedScene].label.c_str());
					float requestedScale = m_SceneScale;
					bool frameScene = false;
					if (m_CurrentScene >= 0)
					{
						ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Scale").x - 10.0f);
						if (ImGui::DragFloat("Scale", &requestedScale, 0.01f, 0.01f, 100.0f, "%.3fx"))
							requestedScale = std::max(0.01f, std::min(100.0f, requestedScale));
						if (ImGui::Button("Reset scale"))
						{
							requestedScale = 1.0f;
							frameScene = true;
						}
						ImGui::SameLine();
						frameScene |= ImGui::Button("Frame scene");
					}
					{
						std::shared_ptr<GIAlchemyLabController> labCtrl;
						{
							std::lock_guard<std::mutex> lock(g_GIAlchemyLabMutex);
							labCtrl = g_ActiveGIAlchemyLab.lock();
						}
						if (labCtrl)
						{
							ImGui::Separator();
							ImGui::TextColored(ImVec4(0.35f, 1.0f, 0.55f, 1.0f), "GI Alchemy Lab Controls (6 Bays)");
							bool anim = labCtrl->animate.load();
							if (ImGui::Checkbox("Animate Movers & Lights", &anim))
								labCtrl->animate.store(anim);
							float spd = labCtrl->speed.load();
							ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Speed").x - 10.0f);
							if (ImGui::SliderFloat("Speed", &spd, 0.0f, 3.0f, "%.2fx"))
								labCtrl->speed.store(spd);
							bool lOn = labCtrl->localLightsEnabled.load();
							if (ImGui::Checkbox("Local Lights", &lOn))
								labCtrl->localLightsEnabled.store(lOn);
							ImGui::SameLine();
							bool eOn = labCtrl->emissivesEnabled.load();
							if (ImGui::Checkbox("Emissives", &eOn))
								labCtrl->emissivesEnabled.store(eOn);
							if (ImGui::Button("INSTANT BLACKOUT"))
							{
								labCtrl->localLightsEnabled.store(false);
								labCtrl->emissivesEnabled.store(false);
							}
							ImGui::SameLine();
							if (ImGui::Button("Restore All"))
							{
								labCtrl->localLightsEnabled.store(true);
								labCtrl->emissivesEnabled.store(true);
							}
							ImGui::TextDisabled("Lighting Preset:");
							if (ImGui::SmallButton("Midday"))  labCtrl->pendingLightingPreset.store(0);
							ImGui::SameLine();
							if (ImGui::SmallButton("Sunset"))  labCtrl->pendingLightingPreset.store(1);
							ImGui::SameLine();
							if (ImGui::SmallButton("Night"))   labCtrl->pendingLightingPreset.store(2);
							ImGui::SameLine();
							if (ImGui::SmallButton("EmissiveOnly")) labCtrl->pendingLightingPreset.store(3);

							ImGui::TextDisabled("Teleport Test Bay:");
							for (int li = 0; li < GIAlchemyLandmarkCount; ++li)
							{
								if ((li % 2) == 1) ImGui::SameLine();
								if (ImGui::SmallButton(GIAlchemyLandmarks[li].name))
								{
									labCtrl->pendingTeleport.store(li);
								}
							}
						}
					}
					{
						std::shared_ptr<ReflectionAlchemyController> reflCtrl;
						{
							std::lock_guard<std::mutex> lock(g_ReflectionAlchemyMutex);
							reflCtrl = g_ActiveReflectionAlchemy.lock();
						}
						if (reflCtrl)
						{
							ImGui::Separator();
							ImGui::TextColored(ImVec4(0.30f, 0.85f, 1.0f, 1.0f), "Reflection Alchemy Lab (5 Bays)");
							bool anim = reflCtrl->animate.load();
							if (ImGui::Checkbox("Animate Mover & Sweep Neon", &anim))
								reflCtrl->animate.store(anim);
							bool blk = reflCtrl->sweepBlackout.load();
							if (ImGui::Checkbox("Bay 4 Instant Blackout", &blk))
								reflCtrl->sweepBlackout.store(blk);
							bool dolly = reflCtrl->autoDolly.load();
							if (ImGui::Checkbox("Fast Dolly In/Out (Camera)", &dolly))
								reflCtrl->autoDolly.store(dolly);
							if (dolly)
							{
								float dSpd = reflCtrl->dollySpeed.load();
								ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Dolly Speed").x - 10.0f);
								if (ImGui::SliderFloat("Dolly Speed", &dSpd, 0.5f, 6.0f, "%.1fx"))
									reflCtrl->dollySpeed.store(dSpd);
							}
							ImGui::TextDisabled("Teleport Reflection Bay:");
							for (int li = 0; li < ReflectionAlchemyLandmarkCount; ++li)
							{
								if ((li % 2) == 1) ImGui::SameLine();
								if (ImGui::SmallButton(ReflectionAlchemyLandmarks[li].name))
								{
									reflCtrl->pendingTeleport.store(li);
								}
							}
						}
					}
					{
						std::shared_ptr<GTA3DynamicController> gtaCtrl;
						{
							std::lock_guard<std::mutex> lock(g_GTA3ControllerMutex);
							gtaCtrl = g_ActiveGTA3Controller.lock();
						}
						if (gtaCtrl)
						{
							ImGui::Separator();
							ImGui::TextColored(ImVec4(0.30f, 0.92f, 1.0f, 1.0f),
								gtaCtrl->preset == AP_GTA3_CHAOS_ALCHEMY ? "Chaos Alchemy Live Controls" : "GTA3 Living City Controls");
							bool anim = gtaCtrl->animate.load();
							if (ImGui::Checkbox("Animate Dynamic Lights & Movers", &anim))
								gtaCtrl->animate.store(anim);
							float spd = gtaCtrl->speed.load();
							ImGui::SetNextItemWidth(-ImGui::CalcTextSize("Speed").x - 10.0f);
							if (ImGui::SliderFloat("Speed", &spd, 0.0f, 3.0f, "%.2fx"))
								gtaCtrl->speed.store(spd);
							bool lOn = gtaCtrl->localLightsEnabled.load();
							if (ImGui::Checkbox("Local Lights", &lOn))
								gtaCtrl->localLightsEnabled.store(lOn);
							ImGui::SameLine();
							bool eOn = gtaCtrl->emissivesEnabled.load();
							if (ImGui::Checkbox("Emissives", &eOn))
								gtaCtrl->emissivesEnabled.store(eOn);
							if (ImGui::Button("INSTANT BLACKOUT"))
							{
								gtaCtrl->localLightsEnabled.store(false);
								gtaCtrl->emissivesEnabled.store(false);
							}
							ImGui::SameLine();
							if (ImGui::Button("Restore All"))
							{
								gtaCtrl->localLightsEnabled.store(true);
								gtaCtrl->emissivesEnabled.store(true);
							}
							ImGui::TextDisabled("Time of Day:");
							if (ImGui::SmallButton("Night"))  gtaCtrl->pendingToDPreset.store(0);
							ImGui::SameLine();
							if (ImGui::SmallButton("Sunset")) gtaCtrl->pendingToDPreset.store(1);
							ImGui::SameLine();
							if (ImGui::SmallButton("Dawn"))   gtaCtrl->pendingToDPreset.store(2);
							ImGui::SameLine();
							if (ImGui::SmallButton("Midday")) gtaCtrl->pendingToDPreset.store(3);

							ImGui::TextDisabled("Teleport District:");
							for (int li = 0; li < GTA3LandmarkCount; ++li)
							{
								if ((li % 2) == 1) ImGui::SameLine();
								if (ImGui::SmallButton(GTA3Landmarks[li].name))
								{
									gtaCtrl->pendingTeleport.store(li);
								}
							}
						}
					}
					if (requested != m_CurrentScene && !m_ScaleUpdatePending.load())
						RequestScene(requested);
					else if (m_CurrentScene >= 0)
					{
						m_SceneScale = requestedScale;
						m_FrameRequested |= frameScene;
						if (!m_ScaleUpdatePending.load() && (m_SceneScale != m_LastRequestedScale || m_FrameRequested))
							RequestScale(m_SceneScale, m_FrameRequested);
					}
				}
			}
			ImGui::End();
		}
	};
}

int main(int argc, char** argv)
{
	KCommandLine commandLine;
	commandLine.AddBool("headless", false, false, "Render without a system window");
	commandLine.AddBool("cpu-draws", false, false, "Disable automatic GPU raster batching for large scenes");
	commandLine.AddBool("sdf-flood", true, false, "Build GlobalSDF from the GBuffer (default)");
	commandLine.AddBool("mesh-sdf", false, false, "Use legacy offline MeshSDF brick atlas for GlobalSDF");
	commandLine.AddInt("width", 1280, "Output width");
	commandLine.AddInt("height", 720, "Output height");
	commandLine.AddInt("frames", 120, "Number of headless frames");
	commandLine.AddString("scene", "", "Scene file to load");
	commandLine.AddString("output", "", "Save the final headless frame as PNG");
	commandLine.AddString("atmo-tod", "", "Switch to Physical Sky Atmosphere at given 24h Time-of-Day");
	commandLine.AddInt("cloud-preset", -1, "Enable volumetric clouds with formation preset index (0..7)");
	commandLine.AddInt("cloud-quality", 1, "Volumetric cloud quality tier (0=Low, 1=Medium<=1.2ms@2K, 2=High)");
	commandLine.AddInt("cloud-anim", 1, "Animate volumetric cloud motion (0=static, 1=animated)");
	commandLine.AddString("fixed-dt", "", "Deterministic fixed delta time in seconds for cloud motion (e.g. 0.0166667)");
	commandLine.AddString("cloud-motion-scale", "1.0", "Volumetric cloud master motion time scale (0..10)");
	commandLine.AddString("cloud-wind-speed", "", "Override volumetric cloud wind speed in m/s");
	commandLine.AddString("cam-pan", "", "Smooth camera rotation deg/sec as 'yaw,pitch' (e.g. '15,8')");
	commandLine.AddString("dump-seq-dir", "", "Directory to dump final consecutive headless frames as frame_000.png..");
	commandLine.AddInt("dump-seq-count", 0, "Number of final consecutive frames to dump into --dump-seq-dir");
	commandLine.AddBool("vol-fog", false, false, "Enable VolumetricFog alongside clouds for crepuscular god rays");
	commandLine.AddBool("sky-view", false, false, "Tilt camera upward toward horizon/sky for cloud inspection");
	commandLine.AddString("dof-fstop", "", "Override DepthOfField F-Stop (e.g. 1.4)");
	commandLine.AddString("dof-focal", "", "Override DepthOfField focal length (e.g. 35.0)");
	commandLine.AddString("dof-focus-uv", "", "Override DepthOfField AutoFocus screen UV as u,v (e.g. 0.5,0.25)");
	commandLine.AddInt("dof-debug", 0, "DepthOfField debug view index (0=Final, 4=SignedCoC)");
	commandLine.AddInt("dof-enable", 1, "Enable DepthOfField (0=Off, 1=On)");
	commandLine.AddBool("help", false, false, "Show command-line help");
	if (!commandLine.Parse(argc, argv))
	{
		fprintf(stderr, "%s\n", commandLine.GetError().c_str());
		return 2;
	}
	if (commandLine.GetBool("help"))
	{
		printf("%s", commandLine.GetHelp().c_str());
		return 0;
	}
	const bool headless = commandLine.GetBool("headless");
	const int width = commandLine.GetInt("width"), height = commandLine.GetInt("height");
	const int frames = commandLine.GetInt("frames");
	std::string scenePath = commandLine.GetString("scene");
	std::string outputPath = commandLine.GetString("output"), lowerOutput;
	KStringUtil::Lower(outputPath, lowerOutput);
	if (width <= 0 || height <= 0 || frames <= 0 ||
		(!headless && (commandLine.Has("frames") || commandLine.Has("output"))) ||
		(commandLine.Has("scene") && scenePath.empty()) ||
		(commandLine.Has("output") && (lowerOutput.size() < 4 || lowerOutput.substr(lowerOutput.size() - 4) != ".png")))
	{
		fprintf(stderr, "--width, --height and --frames must be positive; --frames and --output require --headless; --scene requires a path and --output requires a .png path\n");
		return 2;
	}
	std::string pathError;
	if (!KRenderApplication::PreparePaths(scenePath, outputPath, pathError))
	{
		fprintf(stderr, "%s\n", pathError.c_str());
		return 1;
	}

	DUMP_MEMORY_LEAK_BEGIN();

	/*
	KCamera camera;
	camera.LookAt(glm::vec3(0, 0, -1), glm::vec3(0, 1, 0));
	camera.SetPosition(glm::vec3(0));
	camera.SetPerspective(glm::radians(45.0f), 1, 1, 1000);
	glm::vec4 pos(0, 0, -500, 1);
	glm::vec4 pos2 = camera.GetProjectiveMatrix() * pos;
	*/

	KRenderApplication::ConfigureSceneRendering(!commandLine.GetBool("cpu-draws"), commandLine.GetBool("sdf-flood") && !commandLine.GetBool("mesh-sdf"));
	KEngineGlobal::CreateEngine();
	IKEnginePtr engine = KEngineGlobal::Engine;

	IKRenderWindowPtr window = CreateRenderWindow(headless ? RENDER_WINDOW_HEADLESS : RENDER_WINDOW_GLFW);
	KEngineOptions options;

	options.window.top = 60;
	options.window.left = 60;
	options.window.width = width;
	options.window.height = height;
	options.window.resizable = true;
	options.window.type = KEngineOptions::WindowInitializeInformation::TYPE_DEFAULT;

	if (!engine->Init(std::move(window), options))
	{
		fprintf(stderr, "Failed to initialize KApp\n");
		engine->UnInit();
		engine = nullptr;
		KEngineGlobal::DestroyEngine();
		return 1;
	}
	InitQEM(engine);
	bool startupSceneLoaded = false;
	std::string startupSceneName;
	if (!scenePath.empty())
	{
		startupSceneLoaded = engine->GetScene()->Load(scenePath.c_str());
		if (!startupSceneLoaded)
		{
			fprintf(stderr, "Cannot load scene: %s\n", scenePath.c_str());
			engine->UnInit();
			engine = nullptr;
			KEngineGlobal::DestroyEngine();
			return 1;
		}
		KFileTool::FileName(scenePath, startupSceneName);
	}
	else
	{
		IKDataStreamPtr stream = GetDataStream(IT_FILEHANDLE);
		if (stream->Open("D:/KApp/scene.txt", IM_READ))
		{
			char scene[1024] = {};
			stream->ReadLine(scene, ARRAY_SIZE(scene));
			startupSceneLoaded = engine->GetScene()->Load(scene);
			if (startupSceneLoaded)
			{
				KFileTool::FileName(scene, startupSceneName);
			}
		}
		stream->Close();
		stream = nullptr;
	}
	if (startupSceneLoaded)
	{
		KAABBBox startupBound;
		if (GetSceneBound(*engine->GetScene(), startupBound) && !startupBound.IsNull())
		{
			const float boundRadius = glm::length(startupBound.GetExtend()) * 0.5f;
			if (KCamera* cam = engine->GetRenderCore()->GetCamera())
			{
				const float requiredFar = boundRadius * 6.0f;
				if (requiredFar > cam->GetFar())
				{
					const float newNear = (boundRadius > 4000.0f) ? std::max(cam->GetNear(), 5.0f) : cam->GetNear();
					cam->SetPerspective(cam->GetFov(), cam->GetAspect(), newNear, requiredFar);
				}
			}
		}
	}

	ExampleScenePicker scenePicker(*engine, startupSceneLoaded, startupSceneName);
	KRenderCoreUIRenderCallback sceneUI = [&scenePicker]() { scenePicker.Draw(); };
	engine->GetRenderCore()->RegisterUIRenderCallback(&sceneUI);
#if 0
	{
		KMeshRawData userData;
		userData.components.push_back({ AVC_POSITION_3F, AVC_NORMAL_3F, AVC_UV_2F });

		struct Vertex
		{
			glm::vec3 pos;
			glm::vec3 normal;
			glm::vec2 uv;
		} vertices[4];

		vertices[0].pos = glm::vec3(-1, 0, -1);
		vertices[0].normal = glm::vec3(0, 1, 0);
		vertices[0].uv = glm::vec2(0, 1);

		vertices[1].pos = glm::vec3(1, 0, -1);
		vertices[1].normal = glm::vec3(0, 1, 0);
		vertices[1].uv = glm::vec2(1, 1);

		vertices[2].pos = glm::vec3(1, 0, 1);
		vertices[2].normal = glm::vec3(0, 1, 0);
		vertices[2].uv = glm::vec2(1, 0);

		vertices[3].pos = glm::vec3(-1, 0, 1);
		vertices[3].normal = glm::vec3(0, 1, 0);
		vertices[3].uv = glm::vec2(0, 0);

		KMeshRawData::VertexDataBuffer vertexData;
		vertexData.resize(sizeof(vertices));
		memcpy(vertexData.data(), vertices, vertexData.size());

		userData.vertexCount = 4;
		userData.verticesDatas.push_back(vertexData);

		uint32_t indexData[6] = { 2,1,0,3,2,0 };
		userData.indexCount = 6;
		userData.index16Bit = false;
		userData.indicesData.resize(sizeof(indexData));
		memcpy(userData.indicesData.data(), indexData, userData.indicesData.size());

		KMeshRawData::Material material;
		material.urls[MTS_DIFFUSE] = "Textures/StreamingAssets/Slide";
		material.virtualTileNums[MTS_DIFFUSE] = 64;

		KMeshRawData::ModelPart part;
		part.vertexBase = 0;
		part.vertexCount = 4;
		part.indexBase = 0;
		part.indexCount = 6;
		part.material = material;

		userData.parts.push_back(part);

		userData.extend.min[0] = -1;
		userData.extend.min[1] = 0;
		userData.extend.min[2] = -1;

		userData.extend.max[0] = 1;
		userData.extend.max[1] = 0;
		userData.extend.max[2] = 1;

		IKEntityPtr entity = KECS::EntityManager->CreateEntity();
		IKComponentBase* component = nullptr;
		if (entity->RegisterComponent(CT_RENDER, &component))
		{
			((IKRenderComponent*)component)->InitAsUserData(userData, "virtualTexture", false);
		}
		if (entity->RegisterComponent(CT_TRANSFORM, &component))
		{
			((IKTransformComponent*)component)->SetScale(glm::vec3(2e3f, 2e3f, 2e3f));
		}

		IKRenderScene* scene = engine->GetRenderCore()->GetRenderScene();
		scene->Add(entity.get());
	}
#endif
#if 0
	engine->GetScene()->CreateTerrain(glm::vec3(0), 10 * 1024, 4096, { TERRAIN_TYPE_CLIPMAP, {8, 3} });
	engine->GetScene()->GetTerrain()->LoadHeightMap("Terrain/small_ridge_1025/height.png");
	engine->GetScene()->GetTerrain()->LoadDiffuse("Terrain/small_ridge_1025/diffuse.png");
	engine->GetScene()->GetTerrain()->LoadHeightMap("Terrain/rocky_land_and_rivers_2048/height.exr");
	engine->GetScene()->GetTerrain()->LoadDiffuse("Terrain/rocky_land_and_rivers_2048/diffuse.exr");
	engine->GetScene()->GetTerrain()->EnableDebugDraw({ 1 });
#endif

	KRenderCoreInitCallback callback = [engine]()
	{
#if 0
		IKRayTracePipelinePtr rayPipeline;
		device->CreateRayTracePipeline(rayPipeline);
		rayPipeline->SetStorageImage(PF_R8G8B8A8_UNORM);
		rayPipeline->SetShaderTable(ST_RAYGEN, "raytrace/raygen.rgen");
		rayPipeline->SetShaderTable(ST_CLOSEST_HIT, "raytrace/raytrace.rchit");
		rayPipeline->SetShaderTable(ST_MISS, "raytrace/raytrace.rmiss");
		rayTraceScene->AddRaytracePipeline(rayPipeline);
#endif
	};
	//engine->GetRenderCore()->RegisterInitCallback(&callback);
	callback();

	const bool SECORDARY_WINDOW = false;

	IKRenderWindowPtr secordaryWindow = nullptr;

	if (SECORDARY_WINDOW)
	{
		secordaryWindow = CreateRenderWindow(RENDER_WINDOW_GLFW);
		secordaryWindow->SetRenderDevice(engine->GetRenderCore()->GetRenderDevice());
		secordaryWindow->Init(30, 30, 256, 256, true, false);
		engine->GetRenderCore()->RegisterSecordaryWindow(secordaryWindow);
	}

	auto ParseFiniteFloat = [](const std::string& str, float fallback) -> float
	{
		if (str.empty()) return fallback;
		try
		{
			const float v = std::stof(str);
			return std::isfinite(v) ? v : fallback;
		}
		catch (...)
		{
			return fallback;
		}
	};

	constexpr float kDefaultCloudAtmoTod = 10.5f;
	constexpr float kDefaultCloudAtmoAzimuth = 165.0f;
	constexpr uint32_t kPanWarmupTicks = 20u;
	constexpr float kPanLookAheadDist = 1000.0f;

	const float atmoTod = ParseFiniteFloat(commandLine.GetString("atmo-tod"), -1.0f);
	const int cloudPreset = commandLine.GetInt("cloud-preset");
	const int cloudQuality = commandLine.GetInt("cloud-quality");
	if (atmoTod >= 0.0f)
	{
		KRenderApplication::SetAtmosphereTimeOfDay(atmoTod, kDefaultCloudAtmoAzimuth, false);
	}
	const float parsedFixedDt = ParseFiniteFloat(commandLine.GetString("fixed-dt"), 0.0f);
	if (cloudPreset >= 0)
	{
		if (atmoTod < 0.0f)
		{
			KRenderApplication::SetAtmosphereTimeOfDay(kDefaultCloudAtmoTod, kDefaultCloudAtmoAzimuth, false);
		}
		KRenderApplication::SetVolumetricCloudPreset(true, cloudPreset, cloudQuality, commandLine.GetBool("vol-fog"));
		const bool cloudAnim = (commandLine.GetInt("cloud-anim") != 0);
		const float motionScale = ParseFiniteFloat(commandLine.GetString("cloud-motion-scale"), 1.0f);
		const float windSpeedOverride = ParseFiniteFloat(commandLine.GetString("cloud-wind-speed"), -1.0f);
		KRenderApplication::SetVolumetricCloudMotion(cloudAnim, parsedFixedDt, motionScale, windSpeedOverride);
	}
	if (commandLine.GetBool("sky-view"))
	{
		if (!scenePath.empty())
		{
			fprintf(stderr, "Warning: --sky-view clears the loaded scene (%s) for unobstructed sky inspection\n", scenePath.c_str());
		}
		// Clear scene and lift camera above ground so 100% of upper hemisphere shows open sky + horizon clouds
		engine->GetScene()->Clear();
		if (KCamera* cam = engine->GetRenderCore()->GetCamera())
		{
			cam->SetPosition(glm::vec3(0.0f, 200.0f, 0.0f));
			cam->LookAt(glm::vec3(-400.0f, 420.0f, 900.0f), glm::vec3(0.0f, 1.0f, 0.0f));
		}
	}

	if (commandLine.Has("dof-fstop") || commandLine.Has("dof-focal") || commandLine.Has("dof-focus-uv") ||
		commandLine.Has("dof-debug") || commandLine.Has("dof-enable"))
	{
		const float fStop = ParseFiniteFloat(commandLine.GetString("dof-fstop"), -1.0f);
		const float focal = ParseFiniteFloat(commandLine.GetString("dof-focal"), -1.0f);
		float focusU = -1.0f, focusV = -1.0f;
		const std::string uvStr = commandLine.GetString("dof-focus-uv");
		if (!uvStr.empty())
		{
			const size_t comma = uvStr.find(',');
			if (comma != std::string::npos)
			{
				focusU = ParseFiniteFloat(uvStr.substr(0, comma), -1.0f);
				focusV = ParseFiniteFloat(uvStr.substr(comma + 1), -1.0f);
			}
		}
		KRenderApplication::SetDepthOfFieldOptions(
			commandLine.GetInt("dof-enable") != 0,
			true,
			fStop,
			focal,
			focusU,
			focusV,
			commandLine.GetInt("dof-debug"));
	}

	float panYawDegSec = 0.0f, panPitchDegSec = 0.0f;
	const std::string camPanStr = commandLine.GetString("cam-pan");
	if (!camPanStr.empty())
	{
		const size_t comma = camPanStr.find(',');
		if (comma != std::string::npos)
		{
			panYawDegSec = ParseFiniteFloat(camPanStr.substr(0, comma), 0.0f);
			panPitchDegSec = ParseFiniteFloat(camPanStr.substr(comma + 1), 0.0f);
		}
		else
		{
			panYawDegSec = ParseFiniteFloat(camPanStr, 0.0f);
		}
	}
	const std::string seqDir = commandLine.GetString("dump-seq-dir");
	const int seqCount = commandLine.GetInt("dump-seq-count");

	glm::vec3 baseCamPos(0.0f), baseCamFwd(0.0f, 0.0f, 1.0f);
	if (KCamera* cam = engine->GetRenderCore()->GetCamera())
	{
		baseCamPos = cam->GetPosition();
		const glm::vec3 fwd = cam->GetForward();
		const float fwdLenSq = glm::dot(fwd, fwd);
		if (std::isfinite(fwdLenSq) && fwdLenSq > 1e-8f)
		{
			baseCamFwd = fwd * glm::inversesqrt(fwdLenSq);
		}
	}
	const float panDt = (parsedFixedDt > 0.0f) ? std::max(0.001f, parsedFixedDt) : (1.0f / 60.0f);
	const bool doCamPan = (std::abs(panYawDegSec) > 1e-4f || std::abs(panPitchDegSec) > 1e-4f);
	std::function<void(uint32_t)> panCallback;
	if (doCamPan)
	{
		const float baseYaw = std::atan2(baseCamFwd.x, baseCamFwd.z);
		const float basePitch = std::asin(glm::clamp(baseCamFwd.y, -0.98f, 0.98f));
		IKEngine* enginePtr = engine.get();
		panCallback = [enginePtr, baseCamPos, baseYaw, basePitch, panYawDegSec, panPitchDegSec, panDt, kPanWarmupTicks, kPanLookAheadDist](uint32_t tickIdx)
		{
			if (KCamera* cam = enginePtr->GetRenderCore()->GetCamera())
			{
				// Start panning after warmup frames so temporal history converges cleanly first
				const float tSec = (tickIdx > kPanWarmupTicks) ? (static_cast<float>(tickIdx - kPanWarmupTicks) * panDt) : 0.0f;
				const float yaw = baseYaw + glm::radians(panYawDegSec * tSec);
				const float pitch = glm::clamp(basePitch + glm::radians(panPitchDegSec * tSec), -1.2f, 1.2f);
				const glm::vec3 dir(std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch));
				cam->SetPosition(baseCamPos);
				cam->LookAt(baseCamPos + dir * kPanLookAheadDist, glm::vec3(0.0f, 1.0f, 0.0f));
			}
		};
	}

	bool success = headless
		? KRenderApplication::RunHeadlessSequence(*engine->GetRenderCore(), frames, outputPath.c_str(),
			seqDir.empty() ? nullptr : seqDir.c_str(), seqCount > 0 ? static_cast<uint32_t>(seqCount) : 0u, panCallback)
		: engine->Loop();
	engine->Wait();
	engine->GetRenderCore()->UnRegisterUIRenderCallback(&sceneUI);

	if (SECORDARY_WINDOW)
	{
		engine->GetRenderCore()->UnRegisterSecordaryWindow(secordaryWindow);
	}

	engine->UnInit();
	engine = nullptr;

	KEngineGlobal::DestroyEngine();
	return success ? 0 : 1;
}
