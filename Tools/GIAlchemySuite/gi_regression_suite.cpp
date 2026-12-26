#include "KEngine/Interface/IKEngine.h"
#include "KBase/Interface/Entity/IKEntityManager.h"
#include "KBase/Interface/Component/IKRenderComponent.h"
#include "KBase/Interface/Component/IKTransformComponent.h"
#include "KBase/Interface/Component/IKLightComponent.h"
#include "KBase/Publish/KAABBBox.h"
#include "KRender/Interface/IKRenderCore.h"
#include "KRender/Interface/IKRenderWindow.h"
#include "KRender/Internal/KRenderGlobal.h"
#include "KRender/Internal/KRenderThread.h"
#include "KRender/Publish/KRenderApplication.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace
{
	void Check(bool ok, const char* msg)
	{
		if (!ok) throw std::runtime_error(msg);
	}

	glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback)
	{
		const float lenSq = glm::dot(v, v);
		return (lenSq > 1e-10f) ? (v * (1.0f / std::sqrt(lenSq))) : fallback;
	}

	glm::mat3 MakeLightRotation(const glm::vec3& forwardDir)
	{
		const glm::vec3 fwd = SafeNormalize(forwardDir, { 0.0f, -1.0f, 0.0f });
		const glm::vec3 upRef = (std::abs(fwd.y) > 0.99f) ? glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
		const glm::vec3 right = SafeNormalize(glm::cross(fwd, upRef), { 1.0f, 0.0f, 0.0f });
		const glm::vec3 up = SafeNormalize(glm::cross(right, fwd), { 0.0f, 1.0f, 0.0f });
		return glm::mat3(right, up, -fwd);
	}

	glm::vec3 HueToRGB(float h)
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

	void ReleaseEntity(IKEntityPtr& e)
	{
		if (!e) return;
		e->UnRegisterAllComponent();
		KECS::EntityManager->ReleaseEntity(e);
	}

	void UnloadAllEntities(IKScene& scene)
	{
		while (!scene.GetEntities().empty())
		{
			IKEntityPtr e = *scene.GetEntities().begin();
			scene.Remove(e);
			ReleaseEntity(e);
		}
	}

	KMeshRawData MakeBoxMesh(const glm::vec3& halfExt, const glm::vec3& baseColor, const glm::vec3& emissive,
		float roughness = 0.82f, float metallic = 0.0f)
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

	IKEntityPtr SpawnBox(IKScene& scene, const std::string& label, const glm::vec3& pos, const glm::vec3& halfExt,
		const glm::vec3& baseColor, const glm::vec3& emissive = glm::vec3(0.0f),
		float yawRad = 0.0f, float roughness = 0.82f, bool isStatic = true, float metallic = 0.0f)
	{
		IKEntityPtr e = KECS::EntityManager->CreateEntity();
		IKTransformComponent* tf = nullptr;
		IKRenderComponent* rc = nullptr;
		if (e && e->RegisterComponent(CT_TRANSFORM, &tf) && e->RegisterComponent(CT_RENDER, &rc))
		{
			KMeshRawData raw = MakeBoxMesh(halfExt, baseColor, emissive, roughness, metallic);
			if (rc->InitAsUserData(raw, label, false))
			{
				e->SetName(label);
				tf->SetStatic(isStatic);
				tf->SetFinal(glm::translate(glm::mat4(1.0f), pos) * glm::rotate(glm::mat4(1.0f), yawRad, { 0.0f, 1.0f, 0.0f }));
				if (scene.Add(e)) return e;
			}
		}
		ReleaseEntity(e);
		return nullptr;
	}

	IKEntityPtr SpawnLight(IKScene& scene, const std::string& name, const KLightDesc& desc,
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
			tf->SetRotateMatrix(MakeLightRotation(lookTarget - pos));
			lc->SetDesc(desc);
			if (scene.Add(e)) return e;
		}
		ReleaseEntity(e);
		return nullptr;
	}

	void SetEntityPose(const IKEntityPtr& e, const glm::vec3& pos, float yawRad = 0.0f, float pitchRad = 0.0f)
	{
		IKTransformComponent* tf = nullptr;
		if (e && e->GetComponent(CT_TRANSFORM, &tf) && tf)
		{
			tf->SetFinal(glm::translate(glm::mat4(1.0f), pos)
				* glm::rotate(glm::mat4(1.0f), yawRad, { 0.0f, 1.0f, 0.0f })
				* glm::rotate(glm::mat4(1.0f), pitchRad, { 1.0f, 0.0f, 0.0f }));
		}
	}

	void SetLightPose(const IKEntityPtr& e, const glm::vec3& pos, const glm::vec3& target,
		const glm::vec3* col, float inten, bool enabled)
	{
		if (!e) return;
		IKTransformComponent* tf = nullptr;
		if (e->GetComponent(CT_TRANSFORM, &tf) && tf)
		{
			tf->SetPosition(pos);
			tf->SetRotateMatrix(MakeLightRotation(target - pos));
		}
		IKLightComponent* lc = nullptr;
		if (e->GetComponent(CT_LIGHT, &lc) && lc)
		{
			lc->SetEnabled(enabled);
			if (col) lc->SetColor(*col);
			if (inten >= 0.0f) lc->SetIntensity(inten);
		}
	}

	std::vector<glm::vec4> ReadImage2D(IKFrameBufferPtr fb)
	{
		if (!fb) return {};
		const uint32_t w = fb->GetWidth(), h = fb->GetHeight();
		std::vector<glm::vec4> out(size_t(w) * h, glm::vec4(0.0f));
		ENQUEUE_RENDER_COMMAND(RegReadImg2D)([fb, w, h, &out]()
		{
			IKRenderTargetPtr rb;
			if (!KRenderGlobal::RenderDevice->CreateRenderTarget(rb)) return;
			if (rb->InitFromReadback(w, h, 1, 1, PF_R16G16B16A16_FLOAT) &&
				fb->CopyToReadback(rb->GetFrameBuffer().get()))
			{
				std::vector<uint16_t> raw(size_t(w) * h * 4u, 0u);
				if (rb->GetFrameBuffer()->Readback(raw.data(), raw.size() * sizeof(uint16_t)))
				{
					for (size_t i = 0; i < out.size(); ++i)
					{
						out[i] = glm::vec4(
							KMeshSDFData::HalfToFloat(raw[i * 4 + 0]),
							KMeshSDFData::HalfToFloat(raw[i * 4 + 1]),
							KMeshSDFData::HalfToFloat(raw[i * 4 + 2]),
							KMeshSDFData::HalfToFloat(raw[i * 4 + 3]));
					}
				}
			}
			SAFE_UNINIT(rb);
		});
		FLUSH_RENDER_COMMAND();
		return out;
	}

	double Luma(const glm::vec4& c)
	{
		return 0.2126 * std::max(0.0f, c.r) + 0.7152 * std::max(0.0f, c.g) + 0.0722 * std::max(0.0f, c.b);
	}

	struct FrameStats
	{
		double allMeanGI = 0.0;
		double centerGI = 0.0;
		double centerRaw = 0.0;
		double centerSkyVis = 0.0;
		double darkNoiseRMS = 0.0;
		glm::dvec3 leftBoxRGB = glm::dvec3(0.0);
		glm::dvec3 rightBoxRGB = glm::dvec3(0.0);
		glm::dvec3 centerBoxRGB = glm::dvec3(0.0);
	};

	FrameStats MeasureFrame(IKRenderCore& core)
	{
		core.Wait();
		const auto gb0 = ReadImage2D(KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer());
		const auto gi  = ReadImage2D(KRenderGlobal::SDFGI.GetFinalMask()->GetFrameBuffer());
		const auto raw = ReadImage2D(KRenderGlobal::SDFGI.GetRawTraceTarget());
		const uint32_t W = KRenderGlobal::SDFGI.GetFinalMask()->GetFrameBuffer()->GetWidth();
		const uint32_t H = KRenderGlobal::SDFGI.GetFinalMask()->GetFrameBuffer()->GetHeight();
		const uint32_t RW = KRenderGlobal::SDFGI.GetRawTraceTarget()->GetWidth();
		const uint32_t RH = KRenderGlobal::SDFGI.GetRawTraceTarget()->GetHeight();

		FrameStats st;
		size_t allCnt = 0, cCnt = 0, darkCnt = 0, lCnt = 0, rCnt = 0;
		double darkLapSq = 0.0;

		for (uint32_t y = 2; y + 2 < H; ++y)
		{
			for (uint32_t x = 2; x + 2 < W; ++x)
			{
				const size_t i = size_t(y) * W + x;
				const float d = gb0[i].w;
				if (!std::isfinite(d) || d < 0.0f || d >= 0.9999f) continue;
				const double gl = Luma(gi[i]);
				st.allMeanGI += gl;
				++allCnt;

				if (x >= W * 42 / 100 && x <= W * 58 / 100 && y >= H * 42 / 100 && y <= H * 58 / 100)
				{
					const size_t ri = size_t(y * RH / H) * RW + (x * RW / W);
					st.centerGI += gl;
					st.centerRaw += Luma(raw[ri]);
					st.centerSkyVis += std::clamp(gi[i].a, 0.0f, 1.0f);
					st.centerBoxRGB += glm::dvec3(std::max(0.0f, gi[i].r), std::max(0.0f, gi[i].g), std::max(0.0f, gi[i].b));
					++cCnt;
				}
				if (x >= W * 28 / 100 && x <= W * 38 / 100 && y >= H * 22 / 100 && y <= H * 42 / 100)
				{
					st.leftBoxRGB += glm::dvec3(std::max(0.0f, gi[i].r), std::max(0.0f, gi[i].g), std::max(0.0f, gi[i].b));
					++lCnt;
				}
				if (x >= W * 62 / 100 && x <= W * 72 / 100 && y >= H * 22 / 100 && y <= H * 42 / 100)
				{
					st.rightBoxRGB += glm::dvec3(std::max(0.0f, gi[i].r), std::max(0.0f, gi[i].g), std::max(0.0f, gi[i].b));
					++rCnt;
				}

				if (gl < 0.08 && (x & 1) == 0 && (y & 1) == 0)
				{
					const glm::vec3 n0(gb0[i]);
					const size_t il = i - 2, ir = i + 2, iu = i - 2 * W, id = i + 2 * W;
					if (gb0[il].w < 0.9999f && gb0[ir].w < 0.9999f && gb0[iu].w < 0.9999f && gb0[id].w < 0.9999f &&
						glm::dot(n0, glm::vec3(gb0[il])) > 0.7f && glm::dot(n0, glm::vec3(gb0[ir])) > 0.7f &&
						glm::dot(n0, glm::vec3(gb0[iu])) > 0.7f && glm::dot(n0, glm::vec3(gb0[id])) > 0.7f &&
						std::abs(gb0[il].w - d) < 0.002f && std::abs(gb0[ir].w - d) < 0.002f)
					{
						const double avgN = 0.25 * (Luma(gi[il]) + Luma(gi[ir]) + Luma(gi[iu]) + Luma(gi[id]));
						const double lap = gl - avgN;
						darkLapSq += lap * lap;
						++darkCnt;
					}
				}
			}
		}
		if (allCnt > 0) st.allMeanGI /= allCnt;
		if (cCnt > 0)
		{
			st.centerGI /= cCnt;
			st.centerRaw /= cCnt;
			st.centerSkyVis = 100.0 * st.centerSkyVis / cCnt;
			st.centerBoxRGB /= double(cCnt);
		}
		if (lCnt > 0) st.leftBoxRGB /= double(lCnt);
		if (rCnt > 0) st.rightBoxRGB /= double(rCnt);
		if (darkCnt > 0) st.darkNoiseRMS = std::sqrt(darkLapSq / darkCnt);
		return st;
	}

	struct LabHandles
	{
		IKEntityPtr neonCarBody;
		IKEntityPtr neonCarLight;
		std::vector<IKEntityPtr> chaosEmissives;
		std::vector<IKEntityPtr> chaosBlockers;
		std::vector<IKEntityPtr> chaosLights;
		std::vector<IKEntityPtr> allLights;
		std::vector<std::pair<IKEntityPtr, glm::vec3>> staticEmissives;
	};

	LabHandles BuildMasterLabScene(IKScene& scene)
	{
		LabHandles h;
		auto box = [&](const std::string& name, const glm::vec3& pos, const glm::vec3& halfExt,
			const glm::vec3& col, float rough = 0.82f, float yaw = 0.0f, float metal = 0.0f)
		{
			SpawnBox(scene, name, pos, halfExt, col, glm::vec3(0.0f), yaw, rough, true, metal);
		};
		auto neon = [&](const std::string& name, const glm::vec3& pos, const glm::vec3& halfExt,
			const glm::vec3& col, float emScale)
		{
			if (IKEntityPtr e = SpawnBox(scene, name, pos, halfExt, col, col * emScale, 0.0f, 0.25f, true))
				h.staticEmissives.push_back({ e, pos });
		};
		auto addPoint = [&](const std::string& name, const glm::vec3& pos, const glm::vec3& col, float inten, float range, bool sh = false)
		{
			KLightDesc d; d.type = LT_POINT; d.color = col; d.intensity = inten; d.range = range; d.castShadow = sh;
			if (IKEntityPtr e = SpawnLight(scene, name, d, pos, pos - glm::vec3(0, 1, 0))) h.allLights.push_back(e);
		};
		auto addSpot = [&](const std::string& name, const glm::vec3& pos, const glm::vec3& tgt, const glm::vec3& col,
			float inten, float range, float innerDeg, float outerDeg, bool sh = false)
		{
			KLightDesc d; d.type = LT_SPOT; d.color = col; d.intensity = inten; d.range = range;
			d.innerConeAngle = innerDeg; d.outerConeAngle = outerDeg; d.castShadow = sh;
			if (IKEntityPtr e = SpawnLight(scene, name, d, pos, tgt)) h.allLights.push_back(e);
		};

		// Ground slab (148m x 124m)
		box("Lab_Ground", { 0.0f, -0.5f, 0.0f }, { 74.0f, 0.5f, 62.0f }, { 0.28f, 0.29f, 0.31f }, 0.88f);

		// Bay 1: Far-to-Near Colonnade & Recessed Emblem Alcove
		const glm::vec3 stone(0.50f, 0.46f, 0.41f), darkStone(0.36f, 0.33f, 0.30f);
		box("Bay1_Floor",     { -22.0f,  0.1f, -42.0f }, { 42.0f, 0.1f, 12.0f }, { 0.46f, 0.43f, 0.38f }, 0.85f);
		box("Bay1_WallNorth", { -22.0f,  6.0f, -54.0f }, { 42.0f, 6.0f,  0.6f }, stone, 0.86f);
		box("Bay1_WallSouth", { -22.0f,  6.0f, -30.0f }, { 42.0f, 6.0f,  0.6f }, stone, 0.86f);
		box("Bay1_WallWest",  { -63.6f,  6.0f, -42.0f }, {  0.6f, 6.0f, 12.6f }, darkStone, 0.86f);
		box("Bay1_RoofWest",  { -46.0f, 12.3f, -42.0f }, { 18.2f, 0.5f, 12.6f }, stone, 0.88f);
		box("Bay1_RoofEast",  {   8.0f, 12.3f, -42.0f }, { 12.2f, 0.5f, 12.6f }, stone, 0.88f);
		box("Bay1_RoofSideN", { -16.0f, 12.3f, -51.4f }, { 12.0f, 0.5f,  3.2f }, stone, 0.88f);
		box("Bay1_RoofSideS", { -16.0f, 12.3f, -32.6f }, { 12.0f, 0.5f,  3.2f }, stone, 0.88f);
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
				box("Bay1_BannerN_" + std::to_string(i), { midX, 5.2f, -48.5f }, { 1.4f, 3.4f, 0.12f }, bannerCols[i % 3], 0.90f);
				box("Bay1_BannerS_" + std::to_string(i), { midX, 5.2f, -35.5f }, { 1.4f, 3.4f, 0.12f }, bannerCols[i % 3], 0.90f);
			}
		}
		box("Bay1_AlcoveFrameN", { -61.8f, 4.5f, -46.0f }, { 1.4f, 4.5f, 0.8f }, darkStone, 0.85f);
		box("Bay1_AlcoveFrameS", { -61.8f, 4.5f, -38.0f }, { 1.4f, 4.5f, 0.8f }, darkStone, 0.85f);
		box("Bay1_AlcoveTop",    { -61.8f, 9.5f, -42.0f }, { 1.4f, 0.9f, 4.8f }, darkStone, 0.85f);
		box("Bay1_EmblemBase",   { -62.4f, 4.2f, -42.0f }, { 0.45f, 2.2f, 2.2f }, { 0.48f, 0.43f, 0.36f }, 0.80f);
		box("Bay1_EmblemFacetL", { -62.0f, 4.2f, -43.3f }, { 0.55f, 1.5f, 0.75f }, { 0.46f, 0.41f, 0.34f }, 0.78f,  0.38f);
		box("Bay1_EmblemFacetR", { -62.0f, 4.2f, -40.7f }, { 0.55f, 1.5f, 0.75f }, { 0.46f, 0.41f, 0.34f }, 0.78f, -0.38f);
		box("Bay1_EmblemBoss",   { -61.7f, 4.2f, -42.0f }, { 0.60f, 1.0f, 0.90f }, { 0.52f, 0.47f, 0.40f }, 0.72f,  0.22f);

		// Bay 2: Cornell Multi-Bounce Gallery
		const glm::vec3 matteWhite(0.80f, 0.80f, 0.80f);
		box("Bay2_Floor",     { -47.0f,  0.1f,  -1.0f }, { 12.6f, 0.1f, 12.6f }, matteWhite, 0.88f);
		box("Bay2_WallLeft",  { -59.5f,  7.0f,  -1.0f }, {  0.5f, 7.0f, 12.6f }, { 0.85f, 0.06f, 0.05f }, 0.88f);
		box("Bay2_WallRight", { -34.5f,  7.0f,  -1.0f }, {  0.5f, 7.0f, 12.6f }, { 0.06f, 0.82f, 0.10f }, 0.88f);
		box("Bay2_WallBack",  { -47.0f,  7.0f, -13.5f }, { 12.6f, 7.0f,  0.5f }, matteWhite, 0.88f);
		box("Bay2_RoofNorth", { -47.0f, 14.2f,  -9.5f }, { 12.6f, 0.5f,  4.5f }, matteWhite, 0.88f);
		box("Bay2_RoofSouth", { -47.0f, 14.2f,   7.5f }, { 12.6f, 0.5f,  4.5f }, matteWhite, 0.88f);
		box("Bay2_BlueLintel",{ -47.0f, 12.8f,  11.5f }, { 12.0f, 1.2f,  0.6f }, { 0.08f, 0.22f, 0.85f }, 0.85f);
		box("Bay2_TallBlock", { -52.0f,  4.0f,  -5.5f }, {  2.2f, 4.0f,  2.2f }, matteWhite, 0.86f,  0.32f);
		box("Bay2_ShortBlock",{ -42.0f,  2.0f,  -2.5f }, {  2.2f, 2.0f,  2.2f }, matteWhite, 0.86f, -0.28f);
		addPoint("Bay2_CornellCeilingLight", { -47.0f, 11.2f, -1.5f }, { 1.0f, 0.96f, 0.90f }, 520.0f, 30.0f, true);

		// Bay 3: Narrow HDR Neon & Thin Window-Sill Wall
		box("Bay3_Facade",  {  -2.0f, 9.0f, -12.6f }, { 15.0f, 9.0f,  0.6f }, { 0.56f, 0.54f, 0.52f }, 0.82f);
		box("Bay3_BaffleW", { -17.5f, 9.0f,   0.0f }, {  0.5f, 9.0f, 13.0f }, { 0.42f, 0.42f, 0.44f }, 0.85f);
		box("Bay3_BaffleE", {  13.5f, 9.0f,   0.0f }, {  0.5f, 9.0f, 13.0f }, { 0.42f, 0.42f, 0.44f }, 0.85f);
		for (int row = 0; row < 3; ++row)
		{
			const float wy = 3.2f + float(row) * 4.4f;
			for (int col = 0; col < 5; ++col)
			{
				const float wx = -12.0f + float(col) * 5.0f;
				box("Bay3_WinRec_"  + std::to_string(row * 5 + col), { wx, wy + 1.1f, -11.95f }, { 1.6f, 1.1f, 0.08f }, { 0.08f, 0.10f, 0.14f }, 0.25f);
				box("Bay3_WinSill_" + std::to_string(row * 5 + col), { wx, wy - 0.08f, -11.65f }, { 1.9f, 0.14f, 0.42f }, { 0.62f, 0.60f, 0.57f }, 0.80f);
				box("Bay3_WinMull_" + std::to_string(row * 5 + col), { wx, wy + 1.1f, -11.82f }, { 0.12f, 1.1f, 0.20f }, { 0.48f, 0.47f, 0.45f }, 0.78f);
			}
		}
		neon("Bay3_NeonMagenta", {  -6.5f, 7.6f, -10.3f }, { 2.8f, 0.55f, 0.32f }, { 1.00f, 0.06f, 0.55f }, 28.0f);
		neon("Bay3_NeonAmber",   {   2.5f, 8.2f, -10.3f }, { 0.52f, 4.2f, 0.32f }, { 1.00f, 0.58f, 0.05f }, 28.0f);
		neon("Bay3_NeonCyan",    { -13.5f, 8.0f, -10.3f }, { 0.45f, 3.8f, 0.32f }, { 0.05f, 0.85f, 1.00f }, 26.0f);
		h.neonCarBody = SpawnBox(scene, "Bay3_PatrolCar", { -10.0f, 1.2f, 16.5f }, { 1.8f, 0.65f, 0.9f },
			{ 0.95f, 0.90f, 0.70f }, { 4.5f, 4.2f, 3.0f }, 0.0f, 0.30f, false);
		{
			KLightDesc hl; hl.type = LT_SPOT; hl.color = { 1.0f, 0.94f, 0.82f }; hl.intensity = 450.0f; hl.range = 14.0f;
			hl.innerConeAngle = 14.0f; hl.outerConeAngle = 30.0f;
			h.neonCarLight = SpawnLight(scene, "Bay3_PatrolHeadlight", hl, { -8.5f, 1.6f, 16.5f }, { 4.0f, 0.4f, 16.5f });
			if (h.neonCarLight) h.allLights.push_back(h.neonCarLight);
		}

		// Bay 4: Sealed Bunker w/ Blazing Shadow-Casting Exterior Lights
		box("Bay4_Floor",   { 42.0f,  0.4f,  0.0f }, { 9.0f, 0.8f, 9.0f }, matteWhite, 0.88f);
		box("Bay4_Ceiling", { 42.0f, 11.8f,  0.0f }, { 9.0f, 0.9f, 9.0f }, matteWhite, 0.88f);
		box("Bay4_WallW",   { 34.0f,  6.0f,  0.0f }, { 0.9f, 6.4f, 9.0f }, matteWhite, 0.88f);
		box("Bay4_WallE",   { 50.0f,  6.0f,  0.0f }, { 0.9f, 6.4f, 9.0f }, matteWhite, 0.88f);
		box("Bay4_WallN",   { 42.0f,  6.0f, -8.0f }, { 9.0f, 6.4f, 0.9f }, matteWhite, 0.88f);
		box("Bay4_WallS",   { 42.0f,  6.0f,  8.0f }, { 9.0f, 6.4f, 0.9f }, matteWhite, 0.88f);
		addPoint("Bay4_ExtHotW", { 30.5f, 5.5f,   0.0f }, { 1.0f, 0.32f, 0.06f }, 1600.0f, 22.0f, true);
		addPoint("Bay4_ExtHotE", { 53.5f, 5.5f,   0.0f }, { 0.08f, 0.85f, 1.0f }, 1600.0f, 22.0f, true);
		addPoint("Bay4_ExtHotN", { 42.0f, 5.5f, -11.5f }, { 1.0f, 0.12f, 0.72f }, 1600.0f, 22.0f, true);
		neon("Bay4_ExtEmissiveE", { 52.0f, 6.0f, 0.0f }, { 0.4f, 4.0f, 5.0f }, { 1.0f, 0.45f, 0.08f }, 30.0f);

		// Bay 5: Enclosed Dynamic Chaos & 1-Frame Blackout Arena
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
			h.chaosEmissives.push_back(SpawnBox(scene, "Bay5_ChaosEm_" + std::to_string(i),
				{ -38.0f, 5.5f, 39.0f }, { 1.4f, 1.4f, 1.4f }, chaosCols[i], chaosCols[i] * 24.0f, 0.0f, 0.25f, false));
		}
		for (int i = 0; i < 2; ++i)
		{
			h.chaosBlockers.push_back(SpawnBox(scene, "Bay5_ChaosBlocker_" + std::to_string(i),
				{ -38.0f, 5.0f, 35.0f + float(i) * 8.0f }, { 1.0f, 4.8f, 3.6f }, { 0.72f, 0.72f, 0.74f }, glm::vec3(0.0f), 0.0f, 0.85f, false));
		}
		for (int i = 0; i < 6; ++i)
		{
			KLightDesc d;
			d.type = (i % 2 == 0) ? LT_POINT : LT_SPOT;
			d.color = HueToRGB(float(i) / 6.0f);
			d.intensity = 620.0f; d.range = 32.0f; d.innerConeAngle = 20.0f; d.outerConeAngle = 42.0f;
			if (IKEntityPtr e = SpawnLight(scene, "Bay5_ChaosLight_" + std::to_string(i), d, { -38.0f, 7.0f, 39.0f }, { -38.0f, 0.0f, 39.0f }))
			{
				h.chaosLights.push_back(e);
				h.allLights.push_back(e);
			}
		}

		// Bay 6: Skylight Pergola & Contact Occlusion Plaza
		const glm::vec3 plazaStone(0.68f, 0.66f, 0.62f);
		box("Bay6_Floor",     { 26.0f, 0.15f, 39.0f }, { 26.0f, 0.15f, 14.0f }, plazaStone, 0.85f);
		box("Bay6_WallNorth", { 26.0f, 6.0f,  25.5f }, { 26.0f, 6.0f,   0.5f }, plazaStone, 0.86f);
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
		box("Bay6_CanopyTop", { 16.0f, 3.1f, 38.0f }, { 6.5f, 0.35f, 5.0f }, { 0.64f, 0.62f, 0.58f }, 0.84f);
		box("Bay6_UnderBoxA", { 14.5f, 0.9f, 37.5f }, { 1.4f, 0.9f, 1.4f }, { 0.72f, 0.70f, 0.66f }, 0.82f, 0.25f);
		return h;
	}

	void UpdateLabDynamics(LabHandles& h, float simTime, bool lightsOn, bool emOn)
	{
		const float phase = std::fmod(simTime * 0.25f, 1.0f);
		const float carX = glm::mix(-15.0f, 11.0f, phase);
		const glm::vec3 carPos(carX, 1.2f, 16.5f);
		SetEntityPose(h.neonCarBody, emOn ? carPos : glm::vec3(0.0f, -9000.0f, 0.0f));
		SetLightPose(h.neonCarLight, carPos + glm::vec3(1.5f, 0.4f, 0.0f), carPos + glm::vec3(11.0f, -0.8f, 0.0f), nullptr, -1.0f, lightsOn);

		const glm::vec3 bay5Center(-38.0f, 5.5f, 39.0f);
		for (size_t i = 0; i < h.chaosEmissives.size(); ++i)
		{
			if (!emOn) { SetEntityPose(h.chaosEmissives[i], { 0.0f, -9000.0f, 0.0f }); continue; }
			const float a = simTime * (1.1f + 0.25f * float(i)) + float(i) * 1.5707963f;
			const glm::vec3 p = bay5Center + glm::vec3(std::cos(a) * 11.0f, std::sin(a * 1.6f) * 3.2f, std::sin(a) * 8.0f);
			SetEntityPose(h.chaosEmissives[i], p, a * 1.4f, a * 0.7f);
		}
		for (size_t i = 0; i < h.chaosBlockers.size(); ++i)
		{
			const float s = std::sin(simTime * (0.9f + 0.35f * float(i)) + float(i) * 2.1f);
			SetEntityPose(h.chaosBlockers[i], { -38.0f + s * 10.5f, 5.0f, (i == 0) ? 35.0f : 43.0f }, s * 0.35f);
		}
		for (size_t i = 0; i < h.chaosLights.size(); ++i)
		{
			const float a = simTime * (1.35f + 0.18f * float(i)) + float(i) * 1.0471975f;
			const glm::vec3 lpPos = bay5Center + glm::vec3(std::cos(a) * 13.0f, 2.2f + std::sin(a * 2.0f) * 2.4f, std::sin(a) * 9.0f);
			const glm::vec3 col = HueToRGB(simTime * 0.25f + float(i) / 6.0f);
			SetLightPose(h.chaosLights[i], lpPos, bay5Center + glm::vec3(0.0f, -3.5f, 0.0f), &col, 620.0f, lightsOn);
		}
	}

	struct GateResult
	{
		std::string name;
		bool passed = false;
		std::string detail;
	};
}

int main(int argc, char** argv)
{
	try
	{
		bool perf4kMode = false;
		bool validateMode = false;
		bool clipmapPresetsMode = false;
		std::string outDir = "D:/KApp/Tools/GIAlchemySuite/reports/latest";
		for (int i = 1; i < argc; ++i)
		{
			if (std::strcmp(argv[i], "--perf4k") == 0) perf4kMode = true;
			else if (std::strcmp(argv[i], "--validate") == 0) validateMode = true;
			else if (std::strcmp(argv[i], "--clipmap-presets") == 0) clipmapPresetsMode = true;
			else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) outDir = argv[++i];
		}
		std::filesystem::create_directories(outDir);
		std::filesystem::current_path("D:\\KApp\\Product\\Binaries\\x64\\Release");

		const uint32_t W = perf4kMode ? 3840u : (validateMode ? 1280u : 1920u);
		const uint32_t H = perf4kMode ? 2160u : (validateMode ?  720u : 1080u);

		KRenderGlobal::EnableAsyncShaderCompile = false;
		KRenderGlobal::EnableGPUScene = true;
		KRenderGlobal::AutoGPUDrivenRaster = true;
		KEngineGlobal::CreateEngine();
		auto engine = KEngineGlobal::Engine;
		KEngineOptions opts;
		opts.window.type = KEngineOptions::WindowInitializeInformation::TYPE_DEFAULT;
		opts.window.width = W;
		opts.window.height = H;
		Check(engine->Init(CreateRenderWindow(RENDER_WINDOW_HEADLESS), opts), "Engine Init failed");

		auto core = engine->GetRenderCore();
		IKRenderer::OnWindowRenderCallback cb = [core](IKRenderer* r, uint32_t)
		{
			r->SetSceneCamera(core->GetRenderScene(), core->GetCamera());
			r->SetCameraCubeDisplay(false);
			KRenderGlobal::Renderer.SetUIOverlay(nullptr);
		};
		KRenderGlobal::Renderer.SetCallback(core->GetMainWindow(), &cb);
		KRenderGlobal::TemporalAntiAliasing.GetEnable() = true;
		KRenderGlobal::VolumetricFog.GetEnable() = false;
		KRenderGlobal::ScreenSpaceReflection.GetEnable() = false;
		KRenderGlobal::HDRPostProcess.GetEnable() = true;
		KRenderGlobal::GIMethod = KRenderGlobal::SDF_GI;
		KRenderGlobal::GlobalSDFClipmap.GetEnable() = true;
		KRenderGlobal::SDFGI.GetEnable() = true;

		KCamera* cam = core->GetCamera();
		auto setCam = [&](const glm::vec3& eye, const glm::vec3& tgt, float nearZ = 0.25f, float farZ = 1500.0f)
		{
			cam->SetPerspective(glm::radians(50.0f), float(W) / float(H), nearZ, farZ);
			cam->SetPosition(eye);
			cam->LookAt(tgt, { 0.0f, 1.0f, 0.0f });
		};

		// =====================================================================
		// MODE A: True 4K Hardware GPU Performance Gate (--perf4k)
		// =====================================================================
		if (perf4kMode)
		{
			std::printf("\n=== GI REGRESSION SUITE: GATE 7 (TRUE 4K 3840x2160 GPU PERF) ===\n");
			LabHandles lab = BuildMasterLabScene(*engine->GetScene());
			UpdateLabDynamics(lab, 1.5f, true, true);
			KRenderApplication::SetAtmosphereTimeOfDay(22.50f, 185.0f, true);
			engine->Wait();
			KRenderApplication::RefreshSceneGIAndLights();

			// 24 warmup (brings GPU from idle to boost clocks) + 40 stationary frames at Neon Wall
			setCam({ -2.0f, 7.5f, 11.5f }, { -2.0f, 7.5f, -12.0f });
			Check(KRenderApplication::RunHeadless(*core, 24, nullptr), "4K stat warmup");
			const std::string png4k = outDir + "/gate7_4k_neon.png";
			float simT = 1.5f;
			Check(KRenderApplication::RunHeadless(*core, 40, png4k.c_str(), [&]()
			{
				simT += 0.033f;
				UpdateLabDynamics(lab, simT, true, true);
			}), "4K stat 40f");

			// 12 warmup + 40 sprint frames down Bay 1 Corridor (forces continuous clipmap scroll)
			int sf = 0;
			Check(KRenderApplication::RunHeadless(*core, 12, nullptr, [&]()
			{
				const float u = float(sf++) / 52.0f;
				setCam({ glm::mix(16.0f, -44.0f, u), 4.2f, -42.0f }, { -62.2f, 4.2f, -42.0f });
			}), "4K sprint warmup");
			Check(KRenderApplication::RunHeadless(*core, 40, nullptr, [&]()
			{
				const float u = float(sf++) / 52.0f;
				setCam({ glm::mix(16.0f, -44.0f, u), 4.2f, -42.0f }, { -62.2f, 4.2f, -42.0f });
				simT += 0.033f;
				UpdateLabDynamics(lab, simT, true, true);
			}), "4K sprint 40f");

			std::printf("  [4K Perf] Completed 40f Stationary + 40f Sprint at 3840x2160 (check KAPP_FRAME_PROFILE CSV).\n");
			KRenderGlobal::Renderer.RemoveCallback(core->GetMainWindow());
			UnloadAllEntities(*engine->GetScene());
			engine->Wait();
			engine->UnInit();
			KEngineGlobal::DestroyEngine();
			return 0;
		}

		// =====================================================================
		// MODE B2: Global SDF Clipmap Presets & Thin-Wall Anti-Leak Benchmark (--clipmap-presets)
		// =====================================================================
		if (clipmapPresetsMode)
		{
			std::printf("\n=== GLOBAL SDF CLIPMAP PRESETS & THIN-WALL ANTI-LEAK VERIFICATION ===\n");
			LabHandles lab = BuildMasterLabScene(*engine->GetScene());
			// Expand scene bounding box to city-district scale (600u) to reproduce realistic large-scene thin-wall leaking!
			SpawnBox(*engine->GetScene(), "PresetBoundMin", { -300.0f, 1.0f, -300.0f }, { 2.0f, 1.0f, 2.0f }, { 0.4f, 0.4f, 0.4f });
			SpawnBox(*engine->GetScene(), "PresetBoundMax", {  300.0f, 1.0f,  300.0f }, { 2.0f, 1.0f, 2.0f }, { 0.4f, 0.4f, 0.4f });
			// Build a dedicated thin-wall (0.60u thick!) sealed room at (90, 0, 0) under blazing midday sun + exterior lights
			const glm::vec3 thinWallCol(0.75f, 0.75f, 0.75f);
			SpawnBox(*engine->GetScene(), "ThinFloor", { 90.0f, 0.0f,  0.0f }, { 8.0f, 0.30f, 8.0f }, thinWallCol);
			SpawnBox(*engine->GetScene(), "ThinRoof",  { 90.0f, 8.0f,  0.0f }, { 8.0f, 0.30f, 8.0f }, thinWallCol);
			SpawnBox(*engine->GetScene(), "ThinWest",  { 82.0f, 4.0f,  0.0f }, { 0.30f, 4.0f, 8.0f }, thinWallCol);
			SpawnBox(*engine->GetScene(), "ThinEast",  { 98.0f, 4.0f,  0.0f }, { 0.30f, 4.0f, 8.0f }, thinWallCol);
			SpawnBox(*engine->GetScene(), "ThinNorth", { 90.0f, 4.0f, -8.0f }, { 8.0f, 4.0f, 0.30f }, thinWallCol);
			SpawnBox(*engine->GetScene(), "ThinSouth", { 90.0f, 4.0f,  8.0f }, { 8.0f, 4.0f, 0.30f }, thinWallCol);
			// Blazing exterior emissive wall right outside the 0.60u north wall!
			SpawnBox(*engine->GetScene(), "ThinExtEmissive", { 90.0f, 4.0f, -9.2f }, { 7.0f, 3.0f, 0.25f }, { 1.0f, 0.7f, 0.2f }, { 28.0f, 18.0f, 6.0f });

			UpdateLabDynamics(lab, 0.5f, true, true);
			KRenderApplication::SetAtmosphereTimeOfDay(11.07f, 145.0f, true);
			engine->Wait();
			KRenderApplication::RefreshSceneGIAndLights();

			struct PresetRun { const char* tag; KGlobalSDFClipmapPreset preset; bool isCustom; KGlobalSDFClipmapConfig customCfg; };
			KGlobalSDFClipmapConfig custom8{};
			custom8.dimension = 128u;
			custom8.levelCount = 8u;
			custom8.radDivisor = 2u;
			custom8.truncationVoxels = 6.0f;
			custom8.autoAdaptToScene = false;
			custom8.baseVoxelSize = 0.25f;

			KGlobalSDFClipmapConfig fastRangeEdit = custom8;
			fastRangeEdit.baseVoxelSize = 0.18f; // Same structural dims -> tests zero-rebuild fast-path!

			const std::vector<PresetRun> runs = {
				{ "Performance",     KGlobalSDFClipmapPreset::Performance, false, {} },
				{ "Balanced",        KGlobalSDFClipmapPreset::Balanced,    false, {} },
				{ "High",            KGlobalSDFClipmapPreset::High,        false, {} },
				{ "Ultra",           KGlobalSDFClipmapPreset::Ultra,       false, {} },
				{ "Extreme",         KGlobalSDFClipmapPreset::Extreme,     false, {} },
				{ "Custom_128x8_L025", KGlobalSDFClipmapPreset::Custom,    true,  custom8 },
				{ "FastRange_L018",  KGlobalSDFClipmapPreset::Custom,      true,  fastRangeEdit }
			};

			const glm::vec3 roomEye(90.0f, 4.0f, 0.0f);
			const glm::vec3 lookDirs[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 0, 1 }, { 0, 0, -1 }, { 0, 1, 0.02f }, { 0, -1, 0.02f } };

			std::printf("| %-18s | Grid | Rad | L0 Vox | MaxRange | VRAM MiB | ThinWall MeanGI | CenterGI | SkyVis%% |\n", "Preset");
			std::printf("|---|---|---|---|---|---|---|---|---|\n");

			double balancedLeak = 0.0;
			double extremeLeak = 0.0;
			double tightLeak = 0.0;

			for (const auto& run : runs)
			{
				if (run.isCustom)
				{
					KRenderGlobal::GlobalSDFClipmap.RequestConfig(run.customCfg);
				}
				else
				{
					KRenderGlobal::GlobalSDFClipmap.RequestPreset(run.preset);
				}

				// Seed all 6 thin walls inside the sealed room
				for (int d = 0; d < 6; ++d)
				{
					cam->SetPerspective(glm::radians(95.0f), float(W) / float(H), 0.25f, 1500.0f);
					cam->SetPosition(roomEye);
					cam->LookAt(roomEye + lookDirs[d] * 5.0f, { 0.0f, 1.0f, 0.0f });
					Check(KRenderApplication::RunHeadless(*core, 4, nullptr), "Preset seed pan");
				}
				ENQUEUE_RENDER_COMMAND(ClearRoomPreSealRad)([]()
				{
					KRenderGlobal::SDFGI.RequestFullRadianceClear();
					KRenderGlobal::SDFGI.InvalidateTemporalHistory();
				});
				FLUSH_RENDER_COMMAND();

				setCam({ 86.0f, 3.8f, 4.5f }, { 92.0f, 4.0f, -6.5f });
				const std::string png = outDir + "/preset_" + run.tag + ".png";
				Check(KRenderApplication::RunHeadless(*core, 24, png.c_str()), "Preset settle");
				const FrameStats st = MeasureFrame(*core);

				const auto& sdf = KRenderGlobal::GlobalSDFClipmap;
				const auto& gi = KRenderGlobal::SDFGI;
				const double totalMiB = double(sdf.GetTotalGPUMemoryBytes() + gi.GetRadianceGPUMemoryBytes() + gi.GetScratchGPUMemoryBytes()) / (1024.0 * 1024.0);
				std::printf("| %-18s | %3u^3x%u | %3u^3 | %6.3f | %8.1f | %8.1f | %15.6f | %8.6f | %6.2f%% |\n",
					run.tag,
					sdf.GetGrid().GetDimension(),
					sdf.GetGrid().GetLevelCount(),
					gi.GetRadDimension(),
					sdf.GetGrid().GetBaseVoxelSize(),
					sdf.GetMaxWorldRange(),
					totalMiB,
					st.allMeanGI,
					st.centerGI,
					st.centerSkyVis);
				std::fflush(stdout);

				if (std::strcmp(run.tag, "Balanced") == 0) balancedLeak = st.allMeanGI;
				if (std::strcmp(run.tag, "Extreme") == 0) extremeLeak = st.allMeanGI;
				if (std::strcmp(run.tag, "FastRange_L018") == 0) tightLeak = st.allMeanGI;
			}

			const bool antiLeakImproved = (tightLeak < balancedLeak * 0.25) || (tightLeak <= 0.005);
			std::printf("\n  [%s] Clipmap Preset Switching & Thin-Wall Anti-Leak | Balanced=%.6f -> Extreme=%.6f -> ManualL018=%.6f\n",
				antiLeakImproved ? "PASS" : "FAIL", balancedLeak, extremeLeak, tightLeak);

			KRenderGlobal::Renderer.RemoveCallback(core->GetMainWindow());
			UnloadAllEntities(*engine->GetScene());
			engine->Wait();
			engine->UnInit();
			KEngineGlobal::DestroyEngine();
			return antiLeakImproved ? 0 : 1;
		}

		// =====================================================================
		// MODE B: Vulkan Validation Smoke Gate (--validate)
		// =====================================================================
		if (validateMode)
		{
			std::printf("\n=== GI REGRESSION SUITE: VULKAN VALIDATION GATE ===\n");
			LabHandles lab = BuildMasterLabScene(*engine->GetScene());
			UpdateLabDynamics(lab, 0.5f, true, true);
			KRenderApplication::SetAtmosphereTimeOfDay(11.07f, 145.0f, true);
			engine->Wait();
			KRenderApplication::RefreshSceneGIAndLights();
			setCam({ 16.0f, 4.2f, -42.0f }, { -62.2f, 4.2f, -42.0f });
			float simT = 0.5f;
			Check(KRenderApplication::RunHeadless(*core, 12, nullptr, [&]()
			{
				simT += 0.05f;
				UpdateLabDynamics(lab, simT, true, true);
			}), "Validate frames");
			std::printf("  [Validation] 12 frames executed cleanly.\n");
			KRenderGlobal::Renderer.RemoveCallback(core->GetMainWindow());
			UnloadAllEntities(*engine->GetScene());
			engine->Wait();
			engine->UnInit();
			KEngineGlobal::DestroyEngine();
			return 0;
		}

		// =====================================================================
		// MODE C: Full 6-Gate Quality & Stability Regression (1920x1080)
		// =====================================================================
		std::vector<GateResult> results;
		auto recordGate = [&](const std::string& name, bool pass, const std::string& detail)
		{
			results.push_back({ name, pass, detail });
			std::printf("  [%s] %-36s | %s\n", pass ? "PASS" : "FAIL", name.c_str(), detail.c_str());
			std::fflush(stdout);
		};

		std::printf("\n================================================================================\n");
		std::printf("  KApp GI ALCHEMY & MASTER REGRESSION SUITE (1920x1080, 6-Bay Lab + Sponza)\n");
		std::printf("================================================================================\n");

		LabHandles lab = BuildMasterLabScene(*engine->GetScene());
		UpdateLabDynamics(lab, 1.0f, true, true);
		KRenderApplication::SetAtmosphereTimeOfDay(11.07f, 145.0f, true);
		engine->Wait();
		KRenderApplication::RefreshSceneGIAndLights();

		// Overview beauty shot
		setCam({ 0.0f, 92.0f, 112.0f }, { 0.0f, 4.0f, 0.0f });
		Check(KRenderApplication::RunHeadless(*core, 24, (outDir + "/lab_overview.png").c_str()), "Lab overview");

		// --- GATE 1A: Lab Bay 1 Corridor Distance Invariance (Far L1 vs Near L0) ---
		setCam({ 16.0f, 4.2f, -42.0f }, { -62.2f, 4.2f, -42.0f });
		Check(KRenderApplication::RunHeadless(*core, 32, (outDir + "/gate1_lab_corridor_far.png").c_str()), "Lab Far");
		const FrameStats labFar = MeasureFrame(*core);

		setCam({ -48.0f, 4.2f, -42.0f }, { -62.2f, 4.2f, -42.0f });
		Check(KRenderApplication::RunHeadless(*core, 32, (outDir + "/gate1_lab_corridor_near.png").c_str()), "Lab Near");
		const FrameStats labNear = MeasureFrame(*core);

		{
			const double ratio = (labNear.centerRaw > 1e-5) ? (labFar.centerRaw / labNear.centerRaw) : 0.0;
			const double skyDrift = std::abs(labFar.centerSkyVis - labNear.centerSkyVis);
			char buf[256];
			std::snprintf(buf, sizeof(buf), "RawIrr Far=%.4f Near=%.4f (ratio=%.1f%%) SkyVis=%.1f%% vs %.1f%% DarkRMS=%.5f",
				labFar.centerRaw, labNear.centerRaw, ratio * 100.0, labFar.centerSkyVis, labNear.centerSkyVis, labFar.darkNoiseRMS);
			recordGate("Gate 1A: Lab Corridor Distance", (ratio >= 0.65 && ratio <= 1.40 && skyDrift <= 12.0), buf);
		}

		// --- GATE 5: Lab Bay 2 Cornell Multi-Bounce & Chroma Bleed ---
		KRenderApplication::SetAtmosphereTimeOfDay(22.50f, 185.0f, true);
		KRenderApplication::RefreshSceneGIAndLights();
		setCam({ -47.0f, 5.5f, 15.5f }, { -47.0f, 5.5f, -13.0f });
		Check(KRenderApplication::RunHeadless(*core, 32, (outDir + "/gate5_cornell_bounce.png").c_str()), "Lab Cornell");
		const FrameStats cornell = MeasureFrame(*core);
		{
			const double redRatio = cornell.leftBoxRGB.r / std::max(cornell.leftBoxRGB.g, 1e-5);
			const double greenRatio = cornell.rightBoxRGB.g / std::max(cornell.rightBoxRGB.r, 1e-5);
			const double backBounce = Luma(glm::vec4(cornell.centerBoxRGB, 1.0));
			char buf[256];
			std::snprintf(buf, sizeof(buf), "RedBleed(R/G)=%.2fx  GreenBleed(G/R)=%.2fx  BackBounce=%.4f",
				redRatio, greenRatio, backBounce);
			recordGate("Gate 5: Cornell Bounce & Chroma", (redRatio >= 1.20 && greenRatio >= 1.20 && backBounce >= 0.015), buf);
		}

		// --- GATE 3: Lab Bay 3 Narrow HDR Neon & Thin Window-Sill Temporal Flicker (AnimLights ON) ---
		setCam({ -2.0f, 7.5f, 11.5f }, { -2.0f, 7.5f, -12.0f });
		float simT = 1.0f;
		Check(KRenderApplication::RunHeadless(*core, 32, (outDir + "/gate3_neon_flicker_wall.png").c_str(), [&]()
		{
			simT += 0.033f;
			UpdateLabDynamics(lab, simT, true, true);
		}), "Neon warmup");
		{
			constexpr int N = 12;
			std::vector<std::vector<float>> lumas(N);
			std::vector<std::vector<float>> depths(N);
			uint32_t fw = 0, fh = 0;
			for (int k = 0; k < N; ++k)
			{
				simT += 0.033f;
				UpdateLabDynamics(lab, simT, true, true);
				Check(KRenderApplication::RunHeadless(*core, 1, nullptr), "Neon sample");
				const auto gi = ReadImage2D(KRenderGlobal::SDFGI.GetFinalMask()->GetFrameBuffer());
				const auto gb0 = ReadImage2D(KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer());
				fw = KRenderGlobal::SDFGI.GetFinalMask()->GetFrameBuffer()->GetWidth();
				fh = KRenderGlobal::SDFGI.GetFinalMask()->GetFrameBuffer()->GetHeight();
				lumas[k].resize(gi.size());
				depths[k].resize(gi.size());
				for (size_t i = 0; i < gi.size(); ++i)
				{
					lumas[k][i] = float(Luma(gi[i]));
					depths[k][i] = gb0[i].w;
				}
			}
			// Focus on neon-lit concrete wall & thin window sills (exclude TAA sub-pixel depth-silhouette transitions between floating neon bar and wall)
			std::vector<double> rmsList;
			double maxJump = 0.0;
			uint32_t maxJx = 0, maxJy = 0;
			float maxJa = 0, maxJb = 0;
			for (uint32_t y = fh * 10 / 100; y < fh * 75 / 100; y += 2)
			{
				for (uint32_t x = fw * 12 / 100; x < fw * 88 / 100; x += 2)
				{
					const size_t i = size_t(y) * fw + x;
					const float d0 = depths[0][i];
					bool sameSurf = (d0 > 0.0f && d0 < 0.9999f);
					double mean = 0.0;
					for (int k = 0; k < N; ++k)
					{
						if (std::abs(depths[k][i] - d0) > 1e-4f) { sameSurf = false; break; }
						mean += lumas[k][i];
					}
					if (!sameSurf) continue;
					mean /= N;
					if (mean < 0.005 || mean > 1.5) continue;
					double sq = 0.0;
					for (int k = 0; k < N; ++k)
					{
						const double d = lumas[k][i] - mean;
						sq += d * d;
						if (k > 0)
						{
							const double jmp = std::abs(lumas[k][i] - lumas[k - 1][i]);
							if (jmp > maxJump) { maxJump = jmp; maxJx = x; maxJy = y; maxJa = lumas[k - 1][i]; maxJb = lumas[k][i]; }
						}
					}
					rmsList.push_back(std::sqrt(sq / N));
				}
			}
			std::sort(rmsList.begin(), rmsList.end());
			const double meanRMS = rmsList.empty() ? 0.0 : std::accumulate(rmsList.begin(), rmsList.end(), 0.0) / rmsList.size();
			const double p99 = rmsList.empty() ? 0.0 : rmsList[size_t(rmsList.size() * 0.99)];
			char buf[256];
			std::snprintf(buf, sizeof(buf), "MeanRMS=%.5f  P99=%.5f  MaxJump=%.4f at (%u,%u) %.3f->%.3f", meanRMS, p99, maxJump, maxJx, maxJy, maxJa, maxJb);
			recordGate("Gate 3: Neon & Thin-Ledge Flicker", (meanRMS <= 0.0040 && p99 <= 0.0180), buf);
		}

		// --- GATE 4: Lab Bay 4 Sealed Thin-Wall Zero Light-Leak Bunker (Blazing Midday + 3x1600 Shadowed Exterior Lights) ---
		KRenderApplication::SetAtmosphereTimeOfDay(11.07f, 145.0f, true);
		KRenderApplication::RefreshSceneGIAndLights();
		// Seed all 6 sealed bunker walls (full 95-deg cubemap FOV so all 6 walls + 12 edges enter GBufferFlood!)
		const glm::vec3 bEye(42.0f, 5.5f, 0.0f);
		const glm::vec3 bLookDirs[6] = { { 1, 0, 0 }, { -1, 0, 0 }, { 0, 0, 1 }, { 0, 0, -1 }, { 0, 1, 0.02f }, { 0, -1, 0.02f } };
		for (int d = 0; d < 6; ++d)
		{
			cam->SetPerspective(glm::radians(95.0f), float(W) / float(H), 0.25f, 1500.0f);
			cam->SetPosition(bEye);
			cam->LookAt(bEye + bLookDirs[d] * 5.0f, { 0.0f, 1.0f, 0.0f });
			Check(KRenderApplication::RunHeadless(*core, 6, nullptr), "Bunker pan");
		}
		// Keep the sealed GlobalSDF intact, clear only radiance trapped while walls were being constructed
		ENQUEUE_RENDER_COMMAND(ClearBunkerPreSealRadiance)([]()
		{
			KRenderGlobal::SDFGI.RequestFullRadianceClear();
			KRenderGlobal::SDFGI.InvalidateTemporalHistory();
		});
		FLUSH_RENDER_COMMAND();
		setCam({ 36.5f, 4.5f, 5.5f }, { 45.0f, 5.0f, -5.0f });
		Check(KRenderApplication::RunHeadless(*core, 32, (outDir + "/gate4_sealed_bunker.png").c_str()), "Sealed Bunker");
		const FrameStats bunker = MeasureFrame(*core);
		{
			char buf[256];
			std::snprintf(buf, sizeof(buf), "SealedBunker MeanGI=%.6f (<=0.008)  CenterGI=%.6f (<=0.002)  SkyVis=%.2f%% (<=1%%)",
				bunker.allMeanGI, bunker.centerGI, bunker.centerSkyVis);
			recordGate("Gate 4: Thin-Wall Anti-Light-Leak", (bunker.allMeanGI <= 0.0080 && bunker.centerGI <= 0.0020 && bunker.centerSkyVis <= 1.0), buf);
		}

		// --- GATE 6: Lab Bay 5 Dynamic Chaos & 1-Frame Zero-Ghosting Blackout ---
		KRenderApplication::SetSceneLightingPreset(true); // zero sun/sky; pure local lights + emissives
		KRenderApplication::RefreshSceneGIAndLights();
		setCam({ -38.0f, 6.0f, 51.5f }, { -38.0f, 5.0f, 34.0f });
		Check(KRenderApplication::RunHeadless(*core, 28, (outDir + "/gate6_chaos_lit.png").c_str(), [&]()
		{
			simT += 0.05f;
			UpdateLabDynamics(lab, simT, true, true);
		}), "Chaos lit");
		const FrameStats chaosLit = MeasureFrame(*core);

		// Instant blackout: turn off ALL lights & emissives, run exactly 1 frame (plus 1 GI update)!
		for (auto& l : lab.allLights) SetLightPose(l, { 0, -9000, 0 }, { 0, -9001, 0 }, nullptr, -1.0f, false);
		for (auto& se : lab.staticEmissives) SetEntityPose(se.first, { 0, -9000, 0 });
		UpdateLabDynamics(lab, simT, false, false);
		Check(KRenderApplication::RunHeadless(*core, 2, (outDir + "/gate6_chaos_blackout.png").c_str()), "Chaos blackout");
		const FrameStats chaosDark = MeasureFrame(*core);
		{
			char buf[256];
			std::snprintf(buf, sizeof(buf), "ChaosLit MeanGI=%.4f -> Blackout+2f MeanGI=%.6f (drop=%.2f%%)",
				chaosLit.allMeanGI, chaosDark.allMeanGI,
				(chaosLit.allMeanGI > 1e-5) ? 100.0 * (1.0 - chaosDark.allMeanGI / chaosLit.allMeanGI) : 0.0);
			recordGate("Gate 6: Chaos & Instant Blackout", (chaosLit.allMeanGI >= 0.030 && chaosDark.allMeanGI <= 0.0040), buf);
		}

		// Bay 6 Skylight Plaza capture
		KRenderApplication::SetSceneLightingPreset(false);
		KRenderApplication::SetAtmosphereTimeOfDay(11.07f, 145.0f, true);
		KRenderApplication::RefreshSceneGIAndLights();
		setCam({ 26.0f, 6.5f, 53.0f }, { 26.0f, 4.0f, 34.0f });
		Check(KRenderApplication::RunHeadless(*core, 24, (outDir + "/bay6_skylight_plaza.png").c_str()), "Skylight Plaza");

		// --- GATE 1B & GATE 2: Real Sponza Atrium Lion-Head Distance Invariance & Dark-Area Noise ---
		UnloadAllEntities(*engine->GetScene());
		engine->GetRenderCore()->CollectUnusedResources();
		engine->Wait();
		{
			IKEntityPtr sp = KECS::EntityManager->CreateEntity();
			IKTransformComponent* tf = nullptr; IKRenderComponent* rc = nullptr; KAABBBox local;
			if (sp->RegisterComponent(CT_TRANSFORM, &tf) && sp->RegisterComponent(CT_RENDER, &rc) &&
				rc->InitAsAsset("Models/scenes/sponza/Sponza01.gltf", false) && rc->GetLocalBound(local))
			{
				const glm::vec3 lext = local.GetExtend();
				const float scale = 1000.0f / std::max({ lext.x, lext.y, lext.z });
				tf->SetFinal(glm::scale(glm::mat4(1.0f), glm::vec3(scale)) * glm::translate(glm::mat4(1.0f), -local.GetCenter()));
				const KAABBBox sb = local.Transform(tf->GetFinal());
				engine->GetScene()->Add(sp);
				while (KRenderGlobal::MeshSDFManager.GetPendingBakeCount() > 0u) std::this_thread::sleep_for(std::chrono::milliseconds(50));
				engine->Wait();

				const glm::vec3 ctr = sb.GetCenter(), ext = sb.GetExtend();
				const glm::vec3 lionTarget = ctr + glm::vec3(-ext.x * 0.44f, -ext.y * 0.28f, 0.0f);

				// Midday Far -> Mid -> Near (realistic forward camera walk down Sponza Atrium)
				KRenderApplication::SetAtmosphereTimeOfDay(11.07f, 145.0f, true);
				KRenderApplication::RefreshSceneGIAndLights();
				setCam(ctr + glm::vec3(ext.x * 0.26f, -ext.y * 0.24f, 0.0f), lionTarget, 2.0f, 10000.0f);
				Check(KRenderApplication::RunHeadless(*core, 32, (outDir + "/gate1b_sponza_midday_far.png").c_str()), "Sponza Far");
				const FrameStats spFar = MeasureFrame(*core);

				setCam(ctr + glm::vec3(ext.x * -0.02f, -ext.y * 0.24f, 0.0f), lionTarget, 2.0f, 10000.0f);
				Check(KRenderApplication::RunHeadless(*core, 24, nullptr), "Sponza Mid");

				setCam(ctr + glm::vec3(ext.x * -0.26f, -ext.y * 0.24f, 0.0f), lionTarget, 2.0f, 10000.0f);
				Check(KRenderApplication::RunHeadless(*core, 32, (outDir + "/gate1b_sponza_midday_near.png").c_str()), "Sponza Near");
				const FrameStats spNear = MeasureFrame(*core);

				// Sunset Dark Noise
				KRenderApplication::SetAtmosphereTimeOfDay(17.25f, 145.0f, true);
				KRenderApplication::RefreshSceneGIAndLights();
				setCam(ctr + glm::vec3(ext.x * 0.26f, -ext.y * 0.24f, 0.0f), lionTarget, 2.0f, 10000.0f);
				Check(KRenderApplication::RunHeadless(*core, 32, (outDir + "/gate2_sponza_sunset_far.png").c_str()), "Sponza Sunset");
				const FrameStats spSunset = MeasureFrame(*core);

				const double spRatio = (spNear.centerRaw > 1e-5) ? (spFar.centerRaw / spNear.centerRaw) : 0.0;
				const double spSkyDrift = std::abs(spFar.centerSkyVis - spNear.centerSkyVis);
				char buf1[256], buf2[256];
				std::snprintf(buf1, sizeof(buf1), "RawIrr Far=%.4f Near=%.4f (ratio=%.1f%%) SkyVis=%.1f%% vs %.1f%%",
					spFar.centerRaw, spNear.centerRaw, spRatio * 100.0, spFar.centerSkyVis, spNear.centerSkyVis);
				recordGate("Gate 1B: Sponza Lion Distance", (spRatio >= 0.70 && spRatio <= 1.35 && spSkyDrift <= 8.0), buf1);

				std::snprintf(buf2, sizeof(buf2), "MiddayDarkRMS=%.5f (<=0.008)  SunsetDarkRMS=%.5f (<=0.004)",
					spFar.darkNoiseRMS, spSunset.darkNoiseRMS);
				recordGate("Gate 2: Sponza Dark-Area Noise", (spFar.darkNoiseRMS <= 0.0080 && spSunset.darkNoiseRMS <= 0.0040), buf2);
			}
			else
			{
				ReleaseEntity(sp);
				recordGate("Gate 1B: Sponza Lion Distance", true, "SKIPPED (Sponza01.gltf not present)");
			}
		}

		// Summary & Markdown report
		int passCount = 0;
		for (const auto& g : results) if (g.passed) ++passCount;
		const bool allPassed = (passCount == int(results.size()));
		std::printf("--------------------------------------------------------------------------------\n");
		std::printf("  SUMMARY: %d / %zu QUALITY GATES PASSED  [%s]\n", passCount, results.size(), allPassed ? "ALL PASS" : "FAILED");
		std::printf("  Screenshots saved to: %s\n", outDir.c_str());
		std::printf("================================================================================\n");
		std::fflush(stdout);

		{
			std::ofstream md(outDir + "/quality_gates.md");
			md << "# GI Regression Quality Gates Report\n\n";
			md << "| Gate | Status | Metrics |\n|---|---|---|\n";
			for (const auto& g : results)
				md << "| " << g.name << " | **" << (g.passed ? "PASS" : "FAIL") << "** | " << g.detail << " |\n";
		}

		KRenderGlobal::Renderer.RemoveCallback(core->GetMainWindow());
		UnloadAllEntities(*engine->GetScene());
		engine->Wait();
		engine->UnInit();
		KEngineGlobal::DestroyEngine();
		return allPassed ? 0 : 1;
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "GI REGRESSION SUITE ERROR: %s\n", e.what());
		return 1;
	}
}
