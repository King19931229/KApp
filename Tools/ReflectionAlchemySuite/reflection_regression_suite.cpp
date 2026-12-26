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
		float roughness = 0.20f, float metallic = 0.0f)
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

	IKEntityPtr SpawnBox(IKEngine& engine, const std::string& name, const glm::vec3& pos, const glm::vec3& halfExt,
		const glm::vec3& baseColor, const glm::vec3& emissive = glm::vec3(0.0f),
		float roughness = 0.80f, float metallic = 0.0f)
	{
		IKEntityPtr e = KECS::EntityManager->CreateEntity();
		IKTransformComponent* tf = nullptr;
		IKRenderComponent* rc = nullptr;
		Check(e->RegisterComponent(CT_TRANSFORM, &tf) && e->RegisterComponent(CT_RENDER, &rc), "RegBox");
		Check(rc->InitAsUserData(MakeBoxMesh(halfExt, baseColor, emissive, roughness, metallic), name, false), "InitBox");
		tf->SetFinal(glm::translate(glm::mat4(1.0f), pos));
		engine.GetScene()->Add(e);
		return e;
	}

	IKEntityPtr SpawnPointLight(IKEngine& engine, const glm::vec3& pos, const glm::vec3& color, float intensity, float range)
	{
		IKEntityPtr e = KECS::EntityManager->CreateEntity();
		IKTransformComponent* tf = nullptr;
		IKLightComponent* lc = nullptr;
		Check(e->RegisterComponent(CT_TRANSFORM, &tf) && e->RegisterComponent(CT_LIGHT, &lc), "RegPt");
		tf->SetFinal(glm::translate(glm::mat4(1.0f), pos));
		KLightDesc d;
		d.type = LT_POINT;
		d.color = color;
		d.intensity = intensity;
		d.range = range;
		lc->SetDesc(d);
		engine.GetScene()->Add(e);
		return e;
	}

	struct ReflectionLabHandle
	{
		IKTransformComponent* bay1MoverTf = nullptr;
		IKTransformComponent* bay4SweepNeonTf = nullptr;
		IKEntityPtr bay4SweepNeonEntity = nullptr;
		IKTransformComponent* bay4PtLightTf = nullptr;
		IKLightComponent* bay4PtLight = nullptr;
	};

	// Builds the 5-Bay Procedural Reflection Alchemy Lab:
	//   Bay 1 (x =   0): Glossy Neon Floor + Active Mover (Exact User Screenshot Repro)
	//   Bay 2 (x = 240): 6-Band Roughness Ramp (0.04, 0.10, 0.20, 0.35, 0.50, 0.70; dielectric + metallic)
	//   Bay 3 (x = 480): Contact Hardening & Silhouette Sharpness Arena
	//   Bay 4 (x = 720): Fast Moving Neon & Instant Blackout Anti-Ghosting Stage
	//   Bay 5 (x = 960): Off-Screen Behind-Camera RTR & Camera Pan Corridor
	ReflectionLabHandle BuildReflectionAlchemyLab(IKEngine& engine)
	{
		ReflectionLabHandle h;

		// =========================================================================
		// BAY 1 (x = 0): Glossy Neon Floor + Active Mover (Exact User Bug Repro)
		// =========================================================================
		{
			const float bx = 0.0f;
			// Glossy dielectric floor (left) + metallic floor (right), roughness = 0.14
			SpawnBox(engine, "R1_FloorDiel",  { bx - 18.0f,  0.0f, 0.0f }, { 18.0f, 1.0f, 40.0f }, { 0.30f, 0.30f, 0.32f }, { 0,0,0 }, 0.14f, 0.0f);
			SpawnBox(engine, "R1_FloorMetal", { bx + 18.0f,  0.0f, 0.0f }, { 18.0f, 1.0f, 40.0f }, { 0.72f, 0.72f, 0.76f }, { 0,0,0 }, 0.14f, 0.90f);
			// Matte back wall & side walls (roughness = 0.85, tests rough-wall cutoff & noise)
			SpawnBox(engine, "R1_BackWall",   { bx,         18.0f, -34.0f }, { 38.0f, 18.0f, 1.0f }, { 0.42f, 0.42f, 0.44f }, { 0,0,0 }, 0.85f, 0.0f);
			SpawnBox(engine, "R1_LeftWall",   { bx - 37.0f, 18.0f,   0.0f }, {  1.0f, 18.0f, 40.0f }, { 0.38f, 0.38f, 0.40f }, { 0,0,0 }, 0.85f, 0.0f);
			SpawnBox(engine, "R1_RightWall",  { bx + 37.0f, 18.0f,   0.0f }, {  1.0f, 18.0f, 40.0f }, { 0.38f, 0.38f, 0.40f }, { 0,0,0 }, 0.85f, 0.0f);
			// 3 High-HDR Neon Bars (Cyan vertical, Magenta horizontal, Amber vertical) matching user screenshot
			SpawnBox(engine, "R1_NeonCyan",    { bx - 16.0f, 14.0f, -32.0f }, {  1.2f, 10.0f, 0.8f }, { 0.10f, 0.95f, 1.00f }, {  1.8f, 19.0f, 22.0f }, 0.2f, 0.0f);
			SpawnBox(engine, "R1_NeonMagenta", { bx,         14.0f, -32.0f }, {  9.5f,  1.2f, 0.8f }, { 1.00f, 0.12f, 0.75f }, { 22.0f,  2.2f, 16.0f }, 0.2f, 0.0f);
			SpawnBox(engine, "R1_NeonAmber",   { bx + 16.0f, 14.0f, -32.0f }, {  1.2f, 10.0f, 0.8f }, { 1.00f, 0.72f, 0.18f }, { 22.0f, 15.0f,  3.5f }, 0.2f, 0.0f);
			// Overhead soft point fill
			SpawnPointLight(engine, { bx, 26.0f, -10.0f }, { 0.95f, 0.96f, 1.0f }, 140.0f, 80.0f);
			// Background animated mover (triggers ESO_TRANSFORM every frame just like Bay 5 in GI Lab!)
			IKEntityPtr mover = SpawnBox(engine, "R1_BgMover", { bx, 6.0f, -70.0f }, { 3.0f, 3.0f, 3.0f }, { 0.85f, 0.35f, 0.20f }, { 0,0,0 }, 0.4f, 0.0f);
			mover->GetComponent(CT_TRANSFORM, &h.bay1MoverTf);
		}

		// =========================================================================
		// BAY 2 (x = 240): 6-Band Roughness Ramp (0.04 -> 0.70, Dielectric + Metal)
		// =========================================================================
		{
			const float bx = 240.0f;
			const float roughs[6] = { 0.04f, 0.10f, 0.20f, 0.35f, 0.50f, 0.70f };
			for (int i = 0; i < 6; ++i)
			{
				const float px = bx - 30.0f + i * 12.0f;
				// Front half: dark dielectric glossy tiles; Back half: metallic tiles (seamless flush joints)
				SpawnBox(engine, "R2_Diel_" + std::to_string(i),  { px, 0.0f,  10.0f }, { 6.0f, 1.0f, 14.0f }, { 0.28f, 0.28f, 0.30f }, { 0,0,0 }, roughs[i], 0.0f);
				SpawnBox(engine, "R2_Metal_" + std::to_string(i), { px, 0.0f, -16.0f }, { 6.0f, 1.0f, 12.0f }, { 0.76f, 0.76f, 0.80f }, { 0,0,0 }, roughs[i], 0.95f);
			}
			SpawnBox(engine, "R2_BackWall", { bx, 20.0f, -32.0f }, { 42.0f, 20.0f, 1.0f }, { 0.22f, 0.24f, 0.28f }, { 0,0,0 }, 0.85f, 0.0f);
			// Continuous tri-color horizontal neon strips spanning all 6 roughness bands
			SpawnBox(engine, "R2_StripTop", { bx, 22.0f, -30.5f }, { 36.0f, 1.4f, 0.8f }, { 0.15f, 0.92f, 1.00f }, {  3.0f, 18.0f, 22.0f }, 0.2f, 0.0f);
			SpawnBox(engine, "R2_StripMid", { bx, 13.0f, -30.5f }, { 36.0f, 1.4f, 0.8f }, { 1.00f, 0.18f, 0.68f }, { 20.0f,  3.0f, 14.0f }, 0.2f, 0.0f);
			SpawnBox(engine, "R2_StripBot", { bx,  5.0f, -30.5f }, { 36.0f, 1.0f, 0.8f }, { 1.00f, 0.78f, 0.18f }, { 18.0f, 14.0f,  3.0f }, 0.2f, 0.0f);
			SpawnPointLight(engine, { bx, 28.0f, 0.0f }, { 1.0f, 0.98f, 0.95f }, 120.0f, 90.0f);
		}

		// =========================================================================
		// BAY 3 (x = 480): Contact Hardening & Silhouette Sharpness Arena
		// =========================================================================
		{
			const float bx = 480.0f;
			SpawnBox(engine, "R3_Floor",    { bx, 0.0f,  0.0f }, { 36.0f, 1.0f, 36.0f }, { 0.35f, 0.36f, 0.38f }, { 0,0,0 }, 0.18f, 0.80f);
			SpawnBox(engine, "R3_BackWall", { bx, 18.0f, -34.0f }, { 36.0f, 18.0f, 1.0f }, { 0.25f, 0.26f, 0.28f }, { 0,0,0 }, 0.85f, 0.0f);
			// 3 tall colored emissive-edged pillars resting DIRECTLY on y=1.0 floor surface
			SpawnBox(engine, "R3_PillarL",  { bx - 14.0f, 13.0f, -10.0f }, { 2.2f, 12.0f, 2.2f }, { 0.95f, 0.18f, 0.15f }, { 10.0f,  1.5f,  1.2f }, 0.25f, 0.0f);
			SpawnBox(engine, "R3_PillarC",  { bx,         13.0f, -10.0f }, { 2.2f, 12.0f, 2.2f }, { 0.15f, 0.95f, 0.30f }, {  1.5f, 11.0f,  2.5f }, 0.25f, 0.0f);
			SpawnBox(engine, "R3_PillarR",  { bx + 14.0f, 13.0f, -10.0f }, { 2.2f, 12.0f, 2.2f }, { 1.00f, 0.72f, 0.12f }, { 12.0f,  8.5f,  1.2f }, 0.25f, 0.0f);
			// Foreground occluder block to test depth silhouette bleed resistance
			SpawnBox(engine, "R3_ForeBlk",  { bx - 6.0f,  4.5f,   8.0f }, { 3.5f,  3.5f, 1.5f }, { 0.14f, 0.15f, 0.18f }, { 0,0,0 }, 0.75f, 0.0f);
			SpawnPointLight(engine, { bx, 24.0f, 6.0f }, { 1.0f, 0.98f, 0.95f }, 160.0f, 80.0f);
		}

		// =========================================================================
		// BAY 4 (x = 720): Fast Moving Neon & Instant Blackout Anti-Ghosting Stage
		// =========================================================================
		{
			const float bx = 720.0f;
			SpawnBox(engine, "R4_Floor",    { bx, 0.0f,  0.0f }, { 36.0f, 1.0f, 36.0f }, { 0.55f, 0.55f, 0.58f }, { 0,0,0 }, 0.14f, 0.85f);
			SpawnBox(engine, "R4_BackWall", { bx, 18.0f, -34.0f }, { 36.0f, 18.0f, 1.0f }, { 0.12f, 0.12f, 0.14f }, { 0,0,0 }, 0.85f, 0.0f);
			SpawnBox(engine, "R4_Ceiling",  { bx, 32.0f,   0.0f }, { 36.0f,  1.0f, 36.0f }, { 0.12f, 0.12f, 0.14f }, { 0,0,0 }, 0.85f, 0.0f);
			SpawnBox(engine, "R4_LeftWall", { bx - 35.0f, 16.0f, 0.0f }, { 1.0f, 16.0f, 36.0f }, { 0.12f, 0.12f, 0.14f }, { 0,0,0 }, 0.85f, 0.0f);
			SpawnBox(engine, "R4_RightWall",{ bx + 35.0f, 16.0f, 0.0f }, { 1.0f, 16.0f, 36.0f }, { 0.12f, 0.12f, 0.14f }, { 0,0,0 }, 0.85f, 0.0f);
			// Fast-sweeping bright magenta neon bar
			h.bay4SweepNeonEntity = SpawnBox(engine, "R4_SweepNeon", { bx - 16.0f, 10.0f, -20.0f }, { 2.5f, 7.5f, 1.2f }, { 1.0f, 0.15f, 0.75f }, { 24.0f, 2.5f, 18.0f }, 0.2f, 0.0f);
			h.bay4SweepNeonEntity->GetComponent(CT_TRANSFORM, &h.bay4SweepNeonTf);
			IKEntityPtr pt = SpawnPointLight(engine, { bx - 16.0f, 12.0f, -15.0f }, { 1.0f, 0.25f, 0.80f }, 180.0f, 65.0f);
			pt->GetComponent(CT_TRANSFORM, &h.bay4PtLightTf);
			pt->GetComponent(CT_LIGHT, &h.bay4PtLight);
		}

		// =========================================================================
		// BAY 5 (x = 960): Off-Screen Behind-Camera RTR & Camera Pan Corridor
		// =========================================================================
		{
			const float bx = 960.0f;
			// Glossy mirror-ish + satin front wall that faces +Z (towards camera), reflecting what is BEHIND the camera!
			SpawnBox(engine, "R5_FrontReflector", { bx, 14.0f, -18.0f }, { 32.0f, 14.0f, 1.0f }, { 0.80f, 0.82f, 0.85f }, { 0,0,0 }, 0.12f, 0.92f);
			SpawnBox(engine, "R5_Floor",          { bx,  0.0f,   4.0f }, { 34.0f,  1.0f, 34.0f }, { 0.35f, 0.36f, 0.38f }, { 0,0,0 }, 0.22f, 0.60f);
			// Behind-camera bright tri-color neon wall at z = +42 (100% off-screen!)
			SpawnBox(engine, "R5_BehindWall",  { bx,        14.0f, 44.0f }, { 34.0f, 14.0f, 1.0f }, { 0.25f, 0.25f, 0.28f }, { 0,0,0 }, 0.85f, 0.0f);
			SpawnBox(engine, "R5_BehindCyan",  { bx - 14.0f, 14.0f, 42.0f }, { 3.5f, 9.0f, 1.0f }, { 0.10f, 0.95f, 1.00f }, {  2.0f, 18.0f, 22.0f }, 0.2f, 0.0f);
			SpawnBox(engine, "R5_BehindGold",  { bx,         14.0f, 42.0f }, { 3.5f, 9.0f, 1.0f }, { 1.00f, 0.78f, 0.12f }, { 22.0f, 16.0f,  2.5f }, 0.2f, 0.0f);
			SpawnBox(engine, "R5_BehindRed",   { bx + 14.0f, 14.0f, 42.0f }, { 3.5f, 9.0f, 1.0f }, { 1.00f, 0.12f, 0.22f }, { 22.0f,  2.0f,  3.5f }, 0.2f, 0.0f);
			SpawnPointLight(engine, { bx, 20.0f, 12.0f }, { 0.95f, 0.96f, 1.0f }, 120.0f, 80.0f);
		}

		return h;
	}

	std::vector<glm::vec4> ReadImage2D(IKFrameBufferPtr fb)
	{
		if (!fb) return {};
		const uint32_t w = fb->GetWidth();
		const uint32_t h = fb->GetHeight();
		std::vector<glm::vec4> out(size_t(w) * h, glm::vec4(0.0f));
		ENQUEUE_RENDER_COMMAND(ReadReflImg)([fb, w, h, &out]()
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

	float Luma(const glm::vec4& c)
	{
		return 0.2126f * std::max(0.0f, c.r) + 0.7152f * std::max(0.0f, c.g) + 0.0722f * std::max(0.0f, c.b);
	}

	// Tonemapped perceptual luma in [0, 1) so HDR reflections (L=0.1..25) are compared fairly like human vision
	float PerceptualLuma(const glm::vec4& c)
	{
		const float l = Luma(c);
		return l / (1.0f + l);
	}

	struct SpatialNoiseMetrics
	{
		double hfRms = 0.0;   // 3x3 high-frequency grain / diagonal stipple
		double lfRms = 0.0;   // 3..15px medium/low-frequency mottle
		double meanLuma = 0.0;
		double p999Ratio = 0.0;
		size_t count = 0;
	};

	SpatialNoiseMetrics MeasureROI(const std::vector<glm::vec4>& img, uint32_t w, uint32_t h,
		float x0f, float x1f, float y0f, float y1f)
	{
		SpatialNoiseMetrics m;
		if (img.size() < size_t(w) * h) return m;
		const int x0 = std::clamp(int(w * x0f), 8, int(w) - 9);
		const int x1 = std::clamp(int(w * x1f), x0 + 1, int(w) - 8);
		const int y0 = std::clamp(int(h * y0f), 8, int(h) - 9);
		const int y1 = std::clamp(int(h * y1f), y0 + 1, int(h) - 8);

		const int rw = x1 - x0;
		const int rh = y1 - y0;
		std::vector<float> p(size_t(w) * h, 0.0f);
		for (int y = y0 - 7; y < y1 + 7; ++y)
		{
			for (int x = x0 - 7; x < x1 + 7; ++x)
			{
				p[size_t(y) * w + x] = PerceptualLuma(img[size_t(y) * w + x]);
			}
		}

		// Fast separable 3x3 and 15x15 box filters via prefix sum
		auto boxFilter = [&](int rad)
		{
			std::vector<float> tmp(size_t(rw) * rh, 0.0f);
			const float inv = 1.0f / float(2 * rad + 1);
			for (int y = 0; y < rh; ++y)
			{
				for (int x = 0; x < rw; ++x)
				{
					float sum = 0.0f;
					for (int dy = -rad; dy <= rad; ++dy)
					{
						for (int dx = -rad; dx <= rad; ++dx)
						{
							sum += p[size_t(y0 + y + dy) * w + (x0 + x + dx)];
						}
					}
					tmp[size_t(y) * rw + x] = sum * (inv * inv);
				}
			}
			return tmp;
		};
		auto b3 = boxFilter(1);
		auto b15 = boxFilter(7);

		double hfSq = 0.0, lfSq = 0.0, lSum = 0.0;
		std::vector<float> rawVals;
		rawVals.reserve(size_t(rw) * rh);
		for (int y = 0; y < rh; ++y)
		{
			for (int x = 0; x < rw; ++x)
			{
				const float c = p[size_t(y0 + y) * w + (x0 + x)];
				const float m3 = b3[size_t(y) * rw + x];
				const float m15 = b15[size_t(y) * rw + x];
				const double dhf = double(c - m3);
				const double dlf = double(m3 - m15);
				hfSq += dhf * dhf;
				lfSq += dlf * dlf;
				const float rl = Luma(img[size_t(y0 + y) * w + (x0 + x)]);
				lSum += rl;
				rawVals.push_back(rl);
			}
		}
		m.count = size_t(rw) * rh;
		if (m.count > 0)
		{
			m.hfRms = std::sqrt(hfSq / m.count);
			m.lfRms = std::sqrt(lfSq / m.count);
			m.meanLuma = lSum / m.count;
			std::sort(rawVals.begin(), rawVals.end());
			const float med = std::max(rawVals[rawVals.size() / 2], 1e-4f);
			const float p999 = rawVals[size_t(rawVals.size() * 0.999)];
			m.p999Ratio = double(p999) / double(med);
		}
		return m;
	}

	struct FlickerMetrics
	{
		double meanRms = 0.0;
		double p99Rms = 0.0;
	};

	FlickerMetrics MeasureTemporalFlicker(const std::vector<std::vector<glm::vec4>>& frames, uint32_t w, uint32_t h,
		float x0f, float x1f, float y0f, float y1f)
	{
		FlickerMetrics f;
		if (frames.size() < 2) return f;
		const int x0 = std::clamp(int(w * x0f), 0, int(w) - 1);
		const int x1 = std::clamp(int(w * x1f), x0 + 1, int(w));
		const int y0 = std::clamp(int(h * y0f), 0, int(h) - 1);
		const int y1 = std::clamp(int(h * y1f), y0 + 1, int(h));
		std::vector<double> pixRms;
		pixRms.reserve(size_t(x1 - x0) * (y1 - y0));
		const size_t n = frames.size();
		for (int y = y0; y < y1; ++y)
		{
			for (int x = x0; x < x1; ++x)
			{
				const size_t idx = size_t(y) * w + x;
				double mean = 0.0;
				for (size_t k = 0; k < n; ++k) mean += PerceptualLuma(frames[k][idx]);
				mean /= double(n);
				double sq = 0.0;
				for (size_t k = 0; k < n; ++k)
				{
					double d = PerceptualLuma(frames[k][idx]) - mean;
					sq += d * d;
				}
				pixRms.push_back(std::sqrt(sq / double(n)));
			}
		}
		if (!pixRms.empty())
		{
			double sum = 0.0;
			for (double v : pixRms) sum += v;
			f.meanRms = sum / pixRms.size();
			std::sort(pixRms.begin(), pixRms.end());
			f.p99Rms = pixRms[size_t(pixRms.size() * 0.99)];
		}
		return f;
	}

	void SavePNG(IKRenderCore& core, const std::string& path)
	{
		Check(KRenderApplication::RunHeadless(core, 1, path.c_str()), "SavePNG failed");
	}

	void SetToD(float hours)
	{
		KRenderApplication::SetAtmosphereTimeOfDay(hours, 185.0f, true);
	}

	void TickFrames(IKEngine& engine, int count, std::function<void(int)> perFrame = nullptr)
	{
		for (int i = 0; i < count; ++i)
		{
			if (perFrame) perFrame(i);
			engine.Tick();
		}
	}

	void SetCameraLook(KCamera* cam, const glm::vec3& pos, const glm::vec3& target)
	{
		cam->SetPosition(pos);
		cam->LookAt(target, { 0.0f, 1.0f, 0.0f });
	}

	struct GateResult
	{
		std::string name;
		bool pass = true;
		std::string detail;
	};
}

int main(int argc, char** argv)
{
	try
	{
		std::string outDir = "D:/KApp/Tools/ReflectionAlchemySuite/reports/latest";
		bool perf4k = false;
		bool validateMode = false;
		int modeOverride = -1; // -1 = default (Hybrid + RTR checks), 2 = RTR, 3 = Hybrid
		for (int i = 1; i < argc; ++i)
		{
			if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) outDir = argv[++i];
			else if (std::strcmp(argv[i], "--perf4k") == 0) perf4k = true;
			else if (std::strcmp(argv[i], "--validate") == 0) validateMode = true;
			else if (std::strcmp(argv[i], "--mode") == 0 && i + 1 < argc) modeOverride = std::atoi(argv[++i]);
		}
		std::filesystem::create_directories(outDir);
		std::filesystem::current_path("D:\\KApp\\Product\\Binaries\\x64\\Release");

		const uint32_t W = perf4k ? 3840u : 1920u;
		const uint32_t H = perf4k ? 2160u : 1080u;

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

		// CRITICAL: TAA OFF — exact reproduction of user's setup!
		KRenderGlobal::TemporalAntiAliasing.GetEnable() = false;
		KRenderGlobal::VolumetricFog.GetEnable() = false;
		KRenderGlobal::ScreenSpaceReflection.GetEnable() = true;
		KRenderGlobal::ScreenSpaceReflection.GetReflectionMode() =
			(modeOverride > 0) ? modeOverride : KScreenSpaceReflection::REFLECTION_MODE_HYBRID;
		KRenderGlobal::ScreenSpaceReflection.GetRTShadeQuality() = KScreenSpaceReflection::RT_SHADE_QUALITY_1BOUNCE_GI;
		KRenderGlobal::GIMethod = KRenderGlobal::SDF_GI;

		KCamera* cam = core->GetCamera();
		cam->SetPerspective(glm::radians(50.0f), float(W) / float(H), 0.5f, 3000.0f);

		auto lab = BuildReflectionAlchemyLab(*engine);
		engine->Wait();
		KRenderApplication::RefreshSceneGIAndLights();
		SetToD(22.0f); // Night so neon reflections dominate cleanly

		auto animateBay1Mover = [&](int frame)
		{
			if (!lab.bay1MoverTf) return;
			const float a = frame * 0.08f;
			lab.bay1MoverTf->SetFinal(glm::translate(glm::mat4(1.0f), { std::sin(a) * 18.0f, 6.0f + std::cos(a * 1.3f) * 3.0f, -70.0f }));
		};

		// =========================================================================
		// MODE A: True 4K Hardware GPU Performance Benchmark (--perf4k)
		// =========================================================================
		if (perf4k)
		{
			// Position in Bay 2 (Roughness Ramp) + Bay 1 Neon Floor at 3840x2160
			SetCameraLook(cam, { 240.0f, 16.0f, 36.0f }, { 240.0f, 5.0f, -15.0f });
			KRenderGlobal::ScreenSpaceReflection.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_HYBRID;
			TickFrames(*engine, 72, animateBay1Mover); // 24 warmup + 48 stationary Hybrid (with active mover!)
			SavePNG(*core, outDir + "/gate7_4k_ramp_hybrid.png");

			// Camera sprint (48 frames) in Hybrid
			for (int i = 0; i < 48; ++i)
			{
				animateBay1Mover(72 + i);
				const float t = float(i) / 48.0f;
				SetCameraLook(cam, { 240.0f - 12.0f + t * 24.0f, 15.0f + std::sin(t * 6.28f) * 2.0f, 36.0f - t * 6.0f },
					{ 240.0f, 5.0f, -15.0f });
				engine->Tick();
			}

			// Pure RTR stationary (48 frames)
			KRenderGlobal::ScreenSpaceReflection.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_RTR;
			SetCameraLook(cam, { 0.0f, 16.0f, 32.0f }, { 0.0f, 4.0f, -12.0f });
			TickFrames(*engine, 48, animateBay1Mover);
			SavePNG(*core, outDir + "/gate7_4k_neon_rtr.png");

			UnloadAllEntities(*engine->GetScene());
			engine->Wait();
			engine->UnInit();
			KEngineGlobal::DestroyEngine();
			return 0;
		}

		// =========================================================================
		// MODE B: Vulkan Validation Layer Check (--validate)
		// =========================================================================
		if (validateMode)
		{
			SetCameraLook(cam, { 0.0f, 16.0f, 32.0f }, { 0.0f, 4.0f, -12.0f });
			KRenderGlobal::ScreenSpaceReflection.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_HYBRID;
			TickFrames(*engine, 16, animateBay1Mover);
			KRenderGlobal::ScreenSpaceReflection.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_RTR;
			TickFrames(*engine, 16, animateBay1Mover);
			KRenderGlobal::ScreenSpaceReflection.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_HYBRID;
			SetCameraLook(cam, { 240.0f, 16.0f, 36.0f }, { 240.0f, 5.0f, -15.0f });
			TickFrames(*engine, 12, animateBay1Mover);

			UnloadAllEntities(*engine->GetScene());
			engine->Wait();
			engine->UnInit();
			KEngineGlobal::DestroyEngine();
			return 0;
		}

		// =========================================================================
		// MODE C: Full 6-Gate Quality & Stability Suite (1920x1080, TAA = OFF!)
		// =========================================================================
		std::vector<GateResult> results;
		auto& refl = KRenderGlobal::ScreenSpaceReflection;
		const uint32_t rW = refl.GetFullWidth();
		const uint32_t rH = refl.GetFullHeight();
		printf("\n========== [REFLECTION ALCHEMY SUITE | 1920x1080 | TAA=OFF | ReflGrid=%ux%u | Reuse=%d | Atrous=%d] ==========\n",
			rW, rH, refl.GetRayReuseCount(), refl.GetAtrousLevel());

		// --- GATE 1A & 1B: Bay 1 Glossy Neon Floor + Active Mover (Hybrid & Pure RTR) ---
		{
			auto runGate1 = [&](const char* tag, int mode, const std::string& pngName)
			{
				refl.GetReflectionMode() = mode;
				SetCameraLook(cam, { 0.0f, 16.5f, 34.0f }, { 0.0f, 3.0f, -14.0f });
				TickFrames(*engine, 40, animateBay1Mover);
				std::vector<std::vector<glm::vec4>> seq;
				seq.reserve(12);
				for (int i = 0; i < 12; ++i)
				{
					animateBay1Mover(40 + i);
					engine->Tick();
					seq.push_back(ReadImage2D(refl.GetAOTarget()->GetFrameBuffer()));
				}
				SavePNG(*core, outDir + "/" + pngName);
				// Measure glossy floor ROI (y in 0.45..0.85, x in 0.15..0.85) where neon reflections sit
				const auto sp = MeasureROI(seq.back(), rW, rH, 0.18f, 0.82f, 0.48f, 0.84f);
				const auto fl = MeasureTemporalFlicker(seq, rW, rH, 0.18f, 0.82f, 0.48f, 0.84f);
				const bool ok = (sp.hfRms <= 0.008) && (sp.lfRms <= 0.018) && (fl.meanRms <= 0.004) && (fl.p99Rms <= 0.015) && (sp.meanLuma >= 0.12);
				char buf[256];
				std::snprintf(buf, sizeof(buf), "HF=%.5f(<=.008) LF=%.5f(<=.018) FlickerRMS=%.5f(<=.004) P99=%.5f(<=.015) MeanL=%.3f",
					sp.hfRms, sp.lfRms, fl.meanRms, fl.p99Rms, sp.meanLuma);
				results.push_back({ tag, ok, buf });
			};
			runGate1("Gate 1A: Neon Floor+Mover (Hybrid)", KScreenSpaceReflection::REFLECTION_MODE_HYBRID, "gate1a_neon_mover_hybrid.png");
			runGate1("Gate 1B: Neon Floor+Mover (PureRTR)", KScreenSpaceReflection::REFLECTION_MODE_RTR,   "gate1b_neon_mover_rtr.png");
		}

		// --- GATE 2: Bay 2 6-Band Roughness Ramp (0.04..0.70, Hybrid) ---
		{
			refl.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_HYBRID;
			SetCameraLook(cam, { 240.0f, 16.0f, 38.0f }, { 240.0f, 5.0f, -15.0f });
			TickFrames(*engine, 48, animateBay1Mover);
			auto img = ReadImage2D(refl.GetAOTarget()->GetFrameBuffer());
			SavePNG(*core, outDir + "/gate2_roughness_ramp.png");
			// Measure clean interior of each glossy dielectric band (0.10, 0.20, 0.35, 0.50) avoiding tile borders
			const auto b010 = MeasureROI(img, rW, rH, 0.22f, 0.31f, 0.65f, 0.88f);
			const auto b020 = MeasureROI(img, rW, rH, 0.38f, 0.47f, 0.65f, 0.88f);
			const auto b035 = MeasureROI(img, rW, rH, 0.53f, 0.62f, 0.65f, 0.88f);
			const auto b050 = MeasureROI(img, rW, rH, 0.68f, 0.76f, 0.65f, 0.88f);
			const double maxBandHF = std::max({ b010.hfRms, b020.hfRms, b035.hfRms, b050.hfRms });
			const double maxRoughLF = std::max({ b020.lfRms, b035.lfRms, b050.lfRms });
			const auto mirrorBand = MeasureROI(img, rW, rH, 0.17f, 0.25f, 0.52f, 0.62f);
			const bool ok = (maxBandHF <= 0.008) && (maxRoughLF <= 0.018) && (mirrorBand.meanLuma >= 0.10);
			char buf[256];
			std::snprintf(buf, sizeof(buf), "MaxBandHF=%.5f(<=.008) RoughLF=%.5f(<=.018) [r0.1=%.4f r0.2=%.4f r0.35=%.4f r0.5=%.4f] | MirrorL=%.3f",
				maxBandHF, maxRoughLF, b010.hfRms, b020.hfRms, b035.hfRms, b050.hfRms, mirrorBand.meanLuma);
			results.push_back({ "Gate 2: 6-Band Roughness Ramp", ok, buf });
		}

		// --- GATE 3: Bay 3 Contact Hardening & Silhouette Sharpness ---
		{
			refl.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_HYBRID;
			SetCameraLook(cam, { 480.0f, 12.0f, 26.0f }, { 480.0f, 6.0f, -10.0f });
			TickFrames(*engine, 40, animateBay1Mover);
			auto img = ReadImage2D(refl.GetAOTarget()->GetFrameBuffer());
			SavePNG(*core, outDir + "/gate3_contact_hardening.png");
			// Floor reflection region below pillars (y=0.62..0.90)
			const auto floorM = MeasureROI(img, rW, rH, 0.18f, 0.82f, 0.64f, 0.90f);
			// Edge contrast across pillar reflection boundary near contact (y ~ 0.72)
			double maxGrad = 0.0;
			const int py = int(rH * 0.72f);
			for (int x = int(rW * 0.20f); x < int(rW * 0.80f) - 2; ++x)
			{
				const double g = std::abs(PerceptualLuma(img[size_t(py) * rW + x + 2]) - PerceptualLuma(img[size_t(py) * rW + x]));
				if (g > maxGrad) maxGrad = g;
			}
			const bool ok = (floorM.hfRms <= 0.010) && (maxGrad >= 0.15);
			char buf[256];
			std::snprintf(buf, sizeof(buf), "FloorHF=%.5f(<=.010) ContactEdgeGrad=%.3f(>=0.15) MeanL=%.3f",
				floorM.hfRms, maxGrad, floorM.meanLuma);
			results.push_back({ "Gate 3: Contact Hardening", ok, buf });
		}

		// --- GATE 4: Bay 4 Fast Moving Neon + Instant Blackout Anti-Ghosting (Static Camera!) ---
		{
			refl.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_HYBRID;
			SetCameraLook(cam, { 720.0f, 14.0f, 26.0f }, { 720.0f, 4.0f, -14.0f });
			// Warmup on left side so history reaches steady state
			lab.bay4SweepNeonTf->SetFinal(glm::translate(glm::mat4(1.0f), { 720.0f - 16.0f, 10.0f, -20.0f }));
			lab.bay4PtLightTf->SetFinal(glm::translate(glm::mat4(1.0f), { 720.0f - 16.0f, 12.0f, -15.0f }));
			TickFrames(*engine, 36);
			auto litImg = ReadImage2D(refl.GetAOTarget()->GetFrameBuffer());
			const auto litLeft = MeasureROI(litImg, rW, rH, 0.16f, 0.42f, 0.56f, 0.84f);
			SavePNG(*core, outDir + "/gate4_moving_lit.png");

			// Sweep rapidly from left (x-16) to right (x+16) over 10 frames!
			for (int i = 1; i <= 10; ++i)
			{
				const float sx = (720.0f - 16.0f) + (32.0f * float(i) / 10.0f);
				lab.bay4SweepNeonTf->SetFinal(glm::translate(glm::mat4(1.0f), { sx, 10.0f, -20.0f }));
				lab.bay4PtLightTf->SetFinal(glm::translate(glm::mat4(1.0f), { sx, 12.0f, -15.0f }));
				engine->Tick();
			}
			auto sweepImg = ReadImage2D(refl.GetAOTarget()->GetFrameBuffer());
			const auto ghostLeft = MeasureROI(sweepImg, rW, rH, 0.16f, 0.42f, 0.56f, 0.84f);
			SavePNG(*core, outDir + "/gate4_moving_sweep.png");

			// Now INSTANT BLACKOUT (move neon far away + turn off point light), measure +4 frames!
			lab.bay4SweepNeonTf->SetFinal(glm::translate(glm::mat4(1.0f), { 720.0f, -200.0f, -20.0f }));
			if (lab.bay4PtLight)
			{
				lab.bay4PtLight->SetIntensity(0.0f);
				lab.bay4PtLight->SetEnabled(false);
			}
			TickFrames(*engine, 4);
			auto blkImg = ReadImage2D(refl.GetAOTarget()->GetFrameBuffer());
			const auto blkAll = MeasureROI(blkImg, rW, rH, 0.16f, 0.84f, 0.56f, 0.84f);
			SavePNG(*core, outDir + "/gate4_blackout_p4f.png");

			const double sweepDrop = (litLeft.meanLuma > 1e-4) ? (1.0 - ghostLeft.meanLuma / litLeft.meanLuma) * 100.0 : 0.0;
			const double blkDrop   = (litLeft.meanLuma > 1e-4) ? (1.0 - blkAll.meanLuma / litLeft.meanLuma) * 100.0 : 0.0;
			const bool ok = (litLeft.meanLuma >= 0.30) && (sweepDrop >= 75.0) && (blkDrop >= 85.0);
			char buf[256];
			std::snprintf(buf, sizeof(buf), "LitL=%.3f -> SweepLeftDrop=%.1f%%(>=75%%) | Blackout+4f=%.4f(drop=%.1f%%,>=85%%)",
				litLeft.meanLuma, sweepDrop, blkAll.meanLuma, blkDrop);
			results.push_back({ "Gate 4: Moving Neon Anti-Ghost", ok, buf });
		}

		// --- GATE 5: Bay 5 Off-Screen Behind-Camera RTR + Camera Pan ---
		{
			refl.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_HYBRID;
			for (int i = 0; i < 24; ++i)
			{
				animateBay1Mover(i);
				const float t = float(i) / 24.0f;
				SetCameraLook(cam, { 960.0f - 8.0f + t * 16.0f, 13.0f, 16.0f }, { 960.0f, 12.0f, -18.0f });
				engine->Tick();
			}
			auto img = ReadImage2D(refl.GetAOTarget()->GetFrameBuffer());
			SavePNG(*core, outDir + "/gate5_offscreen_pan.png");
			const auto m = MeasureROI(img, rW, rH, 0.20f, 0.80f, 0.25f, 0.72f);
			const bool ok = (m.meanLuma >= 0.15) && (m.hfRms <= 0.012);
			char buf[256];
			std::snprintf(buf, sizeof(buf), "OffScreenRefl MeanL=%.3f(>=0.15) PanHF=%.5f(<=.012) PanLF=%.5f",
				m.meanLuma, m.hfRms, m.lfRms);
			results.push_back({ "Gate 5: Off-Screen RTR + Pan", ok, buf });
		}

		// --- GATE 5B: Fast Forward/Backward Camera Dolly on Glossy Neon Floor (Pure RTR & Hybrid, TAA=OFF) ---
		{
			auto runDollyGate = [&](const char* tag, int mode, const char* prefix)
			{
				refl.GetReflectionMode() = mode;
				// Start at z=44 and warm up 16 frames
				SetCameraLook(cam, { 0.0f, 15.0f, 44.0f }, { 0.0f, 3.0f, -18.0f });
				TickFrames(*engine, 16, animateBay1Mover);

				// Fast FORWARD dolly: z = 44 -> 14 over 16 frames (~1.88 units/frame!)
				double worstFwdHF = 0.0, worstFwdLF = 0.0;
				for (int i = 1; i <= 16; ++i)
				{
					animateBay1Mover(16 + i);
					const float z = 44.0f - (30.0f * float(i) / 16.0f);
					SetCameraLook(cam, { 0.0f, 15.0f, z }, { 0.0f, 3.0f, -18.0f });
					engine->Tick();
					if (i == 10 || i == 14)
					{
						auto img = ReadImage2D(refl.GetAOTarget()->GetFrameBuffer());
						// Measure pure glossy floor interior (y=0.56..0.88 avoids matte back-wall horizon at y=0.49)
						const auto m = MeasureROI(img, rW, rH, 0.18f, 0.82f, 0.56f, 0.88f);
						worstFwdHF = std::max(worstFwdHF, m.hfRms);
						worstFwdLF = std::max(worstFwdLF, m.lfRms);
						if (i == 14) SavePNG(*core, outDir + "/" + prefix + "_fwd.png");
					}
				}

				// Fast BACKWARD dolly: z = 14 -> 44 over 16 frames (~1.88 units/frame!)
				double worstBwdHF = 0.0, worstBwdLF = 0.0;
				for (int i = 1; i <= 16; ++i)
				{
					animateBay1Mover(32 + i);
					const float z = 14.0f + (30.0f * float(i) / 16.0f);
					SetCameraLook(cam, { 0.0f, 15.0f, z }, { 0.0f, 3.0f, -18.0f });
					engine->Tick();
					if (i == 10 || i == 14)
					{
						auto img = ReadImage2D(refl.GetAOTarget()->GetFrameBuffer());
						const auto m = MeasureROI(img, rW, rH, 0.18f, 0.82f, 0.56f, 0.88f);
						worstBwdHF = std::max(worstBwdHF, m.hfRms);
						worstBwdLF = std::max(worstBwdLF, m.lfRms);
						if (i == 14) SavePNG(*core, outDir + "/" + prefix + "_bwd.png");
					}
				}

				const double maxHF = std::max(worstFwdHF, worstBwdHF);
				const double maxLF = std::max(worstFwdLF, worstBwdLF);
				const bool ok = (maxHF <= 0.0045) && (maxLF <= 0.018);
				char buf[256];
				std::snprintf(buf, sizeof(buf), "FwdHF=%.5f BwdHF=%.5f(<=.0045) | FwdLF=%.5f BwdLF=%.5f(<=.018)",
					worstFwdHF, worstBwdHF, worstFwdLF, worstBwdLF);
				results.push_back({ tag, ok, buf });
			};
			runDollyGate("Gate 5B-1: Fast Dolly (PureRTR)", KScreenSpaceReflection::REFLECTION_MODE_RTR,    "gate5b_dolly_rtr");
			runDollyGate("Gate 5B-2: Fast Dolly (Hybrid)",  KScreenSpaceReflection::REFLECTION_MODE_HYBRID, "gate5b_dolly_hybrid");
		}

		// --- GATE 5C: Fast Forward/Backward Dolly on 6-Band Roughness Ramp (0.10..0.50, Pure RTR, TAA=OFF) ---
		{
			refl.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_RTR;
			SetCameraLook(cam, { 240.0f, 16.0f, 48.0f }, { 240.0f, 5.0f, -15.0f });
			TickFrames(*engine, 16, animateBay1Mover);

			double maxHF = 0.0, maxLF = 0.0;
			double h010 = 0, h020 = 0, h035 = 0, h050 = 0;
			// Rapid forward then backward oscillation
			for (int i = 1; i <= 24; ++i)
			{
				const float phase = (i <= 12) ? (float(i) / 12.0f) : (float(24 - i) / 12.0f);
				const float z = 48.0f - 26.0f * phase; // ~2.17 units/frame!
				SetCameraLook(cam, { 240.0f, 16.0f, z }, { 240.0f, 5.0f, -15.0f });
				engine->Tick();
				if (i == 9 || i == 19)
				{
					auto img = ReadImage2D(refl.GetAOTarget()->GetFrameBuffer());
					const auto b010 = MeasureROI(img, rW, rH, 0.22f, 0.31f, 0.62f, 0.88f);
					const auto b020 = MeasureROI(img, rW, rH, 0.38f, 0.47f, 0.62f, 0.88f);
					const auto b035 = MeasureROI(img, rW, rH, 0.53f, 0.62f, 0.62f, 0.88f);
					const auto b050 = MeasureROI(img, rW, rH, 0.68f, 0.76f, 0.62f, 0.88f);
					h010 = std::max(h010, b010.hfRms);
					h020 = std::max(h020, b020.hfRms);
					h035 = std::max(h035, b035.hfRms);
					h050 = std::max(h050, b050.hfRms);
					maxHF = std::max({ maxHF, b010.hfRms, b020.hfRms, b035.hfRms, b050.hfRms });
					maxLF = std::max({ maxLF, b020.lfRms, b035.lfRms, b050.lfRms });
					if (i == 9) SavePNG(*core, outDir + "/gate5c_dolly_ramp_fwd.png");
					if (i == 19) SavePNG(*core, outDir + "/gate5c_dolly_ramp_bwd.png");
				}
			}
			const bool ok = (maxHF <= 0.008) && (maxLF <= 0.018);
			char buf[256];
			std::snprintf(buf, sizeof(buf), "MaxHF=%.5f(<=.008) RoughLF=%.5f(<=.018) [r0.1=%.4f r0.2=%.4f r0.35=%.4f r0.5=%.4f]",
				maxHF, maxLF, h010, h020, h035, h050);
			results.push_back({ "Gate 5C: Fast Dolly Ramp (RTR)", ok, buf });
		}

		// --- GATE 6: Real Sponza Scene (TAA=OFF, Hybrid) ---
		{
			UnloadAllEntities(*engine->GetScene());
			engine->Wait();
			IKEntityPtr sponza = KECS::EntityManager->CreateEntity();
			IKTransformComponent* tf = nullptr;
			IKRenderComponent* rc = nullptr;
			KAABBBox local;
			Check(sponza->RegisterComponent(CT_TRANSFORM, &tf) && sponza->RegisterComponent(CT_RENDER, &rc), "RegSp");
			Check(rc->InitAsAsset("Models/scenes/sponza/Sponza01.gltf", false) && rc->GetLocalBound(local), "LoadSponza");
			const glm::vec3 lext = local.GetExtend();
			const float maxE = std::max({ lext.x, lext.y, lext.z, 1e-3f });
			const float s = 1000.0f / maxE;
			tf->SetFinal(glm::scale(glm::mat4(1.0f), glm::vec3(s)) * glm::translate(glm::mat4(1.0f), -local.GetCenter()));
			engine->GetScene()->Add(sponza);
			while (KRenderGlobal::MeshSDFManager.GetPendingBakeCount() > 0u)
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
			}
			engine->Wait();
			KRenderApplication::RefreshSceneGIAndLights();
			SetToD(11.07f);
			refl.GetReflectionMode() = KScreenSpaceReflection::REFLECTION_MODE_HYBRID;
			const glm::vec3 ext = lext * s;
			SetCameraLook(cam, { ext.x * 0.24f, -ext.y * 0.24f, 0.0f }, { -ext.x * 0.30f, -ext.y * 0.28f, 0.0f });
			TickFrames(*engine, 40);
			std::vector<std::vector<glm::vec4>> seq;
			for (int i = 0; i < 10; ++i)
			{
				engine->Tick();
				seq.push_back(ReadImage2D(refl.GetAOTarget()->GetFrameBuffer()));
			}
			SavePNG(*core, outDir + "/gate6_sponza_refl.png");
			const auto sp = MeasureROI(seq.back(), rW, rH, 0.25f, 0.75f, 0.55f, 0.90f);
			const auto fl = MeasureTemporalFlicker(seq, rW, rH, 0.25f, 0.75f, 0.55f, 0.90f);
			const bool ok = (sp.hfRms <= 0.015) && (fl.meanRms <= 0.005);
			char buf[256];
			std::snprintf(buf, sizeof(buf), "FloorHF=%.5f(<=.015) LF=%.5f FlickerRMS=%.5f(<=.005) P99=%.5f MeanL=%.3f",
				sp.hfRms, sp.lfRms, fl.meanRms, fl.p99Rms, sp.meanLuma);
			results.push_back({ "Gate 6: Sponza Real Scene", ok, buf });
		}

		bool allPass = true;
		printf("\n--- REFLECTION ALCHEMY QUALITY SUMMARY (TAA = OFF) ---\n");
		for (const auto& r : results)
		{
			printf("  [%s] %-34s | %s\n", r.pass ? "PASS" : "FAIL", r.name.c_str(), r.detail.c_str());
			if (!r.pass) allPass = false;
		}

		UnloadAllEntities(*engine->GetScene());
		engine->Wait();
		engine->UnInit();
		KEngineGlobal::DestroyEngine();
		return allPass ? 0 : 1;
	}
	catch (const std::exception& ex)
	{
		fprintf(stderr, "FATAL: %s\n", ex.what());
		return 2;
	}
}
