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
