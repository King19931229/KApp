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

	constexpr int AlchemyPresetCount = 10;
	const AlchemyPresetInfo AlchemyPresets[AlchemyPresetCount] =
	{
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
		if (resources)
		{
			for (int i = 0; i < AlchemyPresetCount; ++i)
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

	bool LoadAlchemyPresetScene(IKEngine& engine, const ExampleSceneAsset& asset)
	{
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
			const float scale = longestEdge > 0.0f ? ExampleSceneSize / longestEdge : 0.0f;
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
									desc.intensity = (desc.type == LT_DIRECTIONAL) ? imp.intensity : (imp.intensity * scale * scale);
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
					FrameScene(*engine.GetRenderCore(), bound);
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
			const float compactWidth = ImGui::CalcTextSize("Sample Scenes [F3]").x + 50.0f * uiScale;
			const float expandedWidth = std::min(340.0f * uiScale, io.DisplaySize.x * 0.45f);
			bool targetCollapsed = m_LastCollapsed;
			ImGui::SetNextWindowPos(ImVec2(10.0f, menuHeight + 8.0f), ImGuiCond_FirstUseEver);
			ImGui::SetNextWindowCollapsed(true, ImGuiCond_FirstUseEver);
			if (m_RequestToggleOpen)
			{
				m_RequestToggleOpen = false;
				targetCollapsed = !m_LastCollapsed;
				ImGui::SetNextWindowCollapsed(targetCollapsed, ImGuiCond_Always);
			}
			ImGui::SetNextWindowSize(ImVec2(targetCollapsed ? compactWidth : expandedWidth, 0.0f), ImGuiCond_Always);
			ImGui::SetNextWindowBgAlpha(0.90f);
			const bool expanded = ImGui::Begin("Sample Scenes [F3]", nullptr, ImGuiWindowFlags_NoResize);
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
	commandLine.AddBool("sdf-flood", false, false, "Build GlobalSDF from the GBuffer");
	commandLine.AddInt("width", 1280, "Output width");
	commandLine.AddInt("height", 720, "Output height");
	commandLine.AddInt("frames", 120, "Number of headless frames");
	commandLine.AddString("scene", "", "Scene file to load");
	commandLine.AddString("output", "", "Save the final headless frame as PNG");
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

	KRenderApplication::ConfigureSceneRendering(!commandLine.GetBool("cpu-draws"), commandLine.GetBool("sdf-flood"));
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

	bool success = headless ? KRenderApplication::RunHeadless(*engine->GetRenderCore(), frames, outputPath.c_str()) : engine->Loop();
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
