#define NOMINMAX
#include "KEngine/Interface/IKEngine.h"
#include "KBase/Interface/Component/IKTransformComponent.h"
#include "KBase/Interface/Entity/IKEntityManager.h"
#include "KBase/Interface/IKFileSystem.h"
#include "KBase/Interface/IKCodec.h"
#include "KRender/Internal/Asset/KMesh.h"
#include "KRender/Internal/ECS/Component/KRenderComponent.h"
#include "KRender/Internal/KRenderGlobal.h"
#include "KRender/Internal/KRenderThread.h"
#include "KRender/Internal/SDF/KClipmapGrid.h"
#include "KRender/Internal/SDF/KMeshSDF.h"
#include "KRender/Internal/SDF/KMeshSDFBaker.h"
#include "KRender/Publish/KRenderApplication.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>
#if defined(_WIN32)
#include <Windows.h>
#endif
#undef CM_NONE

namespace
{
	void Check(bool condition, const char* message)
	{
		if (!condition)
		{
			throw std::runtime_error(message);
		}
	}

	void BuildUVSphere(const glm::vec3& center, float radius, uint32_t stacks, uint32_t slices,
		std::vector<glm::vec3>& positions, std::vector<uint32_t>& indices)
	{
		positions.clear();
		indices.clear();
		constexpr float kPi = 3.14159265358979323846f;
		for (uint32_t i = 0; i <= stacks; ++i)
		{
			const float phi = kPi * static_cast<float>(i) / static_cast<float>(stacks);
			const float sinPhi = std::sin(phi);
			const float cosPhi = std::cos(phi);
			for (uint32_t j = 0; j <= slices; ++j)
			{
				const float theta = 2.0f * kPi * static_cast<float>(j) / static_cast<float>(slices);
				const glm::vec3 n(sinPhi * std::cos(theta), cosPhi, sinPhi * std::sin(theta));
				positions.push_back(center + n * radius);
			}
		}
		const uint32_t ring = slices + 1u;
		for (uint32_t i = 0; i < stacks; ++i)
		{
			for (uint32_t j = 0; j < slices; ++j)
			{
				const uint32_t a = i * ring + j;
				const uint32_t b = (i + 1u) * ring + j;
				const uint32_t c = (i + 1u) * ring + j + 1u;
				const uint32_t d = i * ring + j + 1u;
				// Outward CCW winding
				if (i != 0)
				{
					indices.push_back(a);
					indices.push_back(c);
					indices.push_back(b);
				}
				if (i + 1u != stacks)
				{
					indices.push_back(a);
					indices.push_back(d);
					indices.push_back(c);
				}
			}
		}
	}

	void BuildBox(const glm::vec3& halfExtents, bool includeBottom,
		std::vector<glm::vec3>& positions, std::vector<uint32_t>& indices)
	{
		positions = {
			{ -halfExtents.x, -halfExtents.y, -halfExtents.z }, // 0
			{  halfExtents.x, -halfExtents.y, -halfExtents.z }, // 1
			{  halfExtents.x,  halfExtents.y, -halfExtents.z }, // 2
			{ -halfExtents.x,  halfExtents.y, -halfExtents.z }, // 3
			{ -halfExtents.x, -halfExtents.y,  halfExtents.z }, // 4
			{  halfExtents.x, -halfExtents.y,  halfExtents.z }, // 5
			{  halfExtents.x,  halfExtents.y,  halfExtents.z }, // 6
			{ -halfExtents.x,  halfExtents.y,  halfExtents.z }, // 7
		};
		indices.clear();
		auto addQuad = [&](uint32_t a, uint32_t b, uint32_t c, uint32_t d)
		{
			indices.push_back(a); indices.push_back(b); indices.push_back(c);
			indices.push_back(a); indices.push_back(c); indices.push_back(d);
		};
		addQuad(4, 5, 6, 7); // +Z
		addQuad(1, 0, 3, 2); // -Z
		addQuad(5, 1, 2, 6); // +X
		addQuad(0, 4, 7, 3); // -X
		addQuad(7, 6, 2, 3); // +Y
		if (includeBottom)
		{
			addQuad(0, 1, 5, 4); // -Y
		}
	}

	void TestHalfFloatConversion()
	{
		const float samples[] = { 0.0f, -0.0f, 1.0f, -1.0f, 0.25f, -3.5f, 123.5f, -4096.0f, 0.0005f };
		for (float v : samples)
		{
			const uint16_t h = KMeshSDFData::FloatToHalf(v);
			const float back = KMeshSDFData::HalfToFloat(h);
			const float tol = std::max(1e-4f, std::abs(v) * 2e-3f);
			Check(std::abs(back - v) <= tol, "FP16 round-trip tolerance exceeded");
		}
		Check(KMeshSDFData::HalfToFloat(KMeshSDFData::FloatToHalf(100000.0f)) == 65504.0f, "FP16 positive clamp failed");
		Check(KMeshSDFData::HalfToFloat(KMeshSDFData::FloatToHalf(-100000.0f)) == -65504.0f, "FP16 negative clamp failed");
		Check(std::isfinite(KMeshSDFData::HalfToFloat(KMeshSDFData::FloatToHalf(std::numeric_limits<float>::quiet_NaN()))), "FP16 NaN sanitization failed");
		std::printf("[MeshSDFTests] PASS: FP16 conversion\n");
	}

	void TestClosedSphereSDF()
	{
		const glm::vec3 center(0.5f, -0.25f, 0.75f);
		const float radius = 2.0f;
		std::vector<glm::vec3> positions;
		std::vector<uint32_t> indices;
		BuildUVSphere(center, radius, 20, 32, positions, indices);

		KMeshSDFBakeConfig config;
		config.maxResolution = 40;
		config.paddingVoxels = 2;
		config.truncationVoxels = 24.0f;

		KMeshSDFData sdf;
		Check(KMeshSDFBaker::Bake(positions, indices, config, sdf), "Sphere SDF bake failed");
		Check(sdf.IsValid(), "Sphere SDF invalid");
		Check((sdf.flags & KMESH_SDF_FLAG_HAS_INTERIOR) != 0, "Sphere SDF missing interior flag");

		const float tol = 0.5f * sdf.voxelSize;
		// Verify exact analytic accuracy at an interior grid vertex (outside medial-axis trilinear cusp).
		const glm::uvec3 probeVoxel = sdf.dimensions / 2u + glm::uvec3(2u, 0u, 0u);
		const glm::vec3 probePos = sdf.localMin + glm::vec3(probeVoxel) * sdf.voxelSize;
		const float expectedProbeDist = glm::length(probePos - center) - radius;
		const float actualProbeDist = sdf.SampleLocal(probePos);
		Check(std::abs(actualProbeDist - expectedProbeDist) < 0.03f, "Sphere interior voxel center SDF inaccurate");

		// At the exact sphere center (medial-axis cusp), 8-corner trilinear sampling shifts by up to sqrt(3)/2 * voxelSize.
		const float centerDist = sdf.SampleLocal(center);
		Check(std::abs(centerDist - (-radius)) < 1.05f * sdf.voxelSize, "Sphere center SDF error out of medial-axis bound");

		const float innerDist = sdf.SampleLocal(center + glm::vec3(1.0f, 0.0f, 0.0f));
		Check(std::abs(innerDist - (-1.0f)) < tol, "Sphere interior SDF error >= 0.5 voxel");

		const glm::vec3 surfaceDir = glm::normalize(glm::vec3(1.0f, 2.0f, -1.5f));
		const glm::vec3 surfacePt = center + surfaceDir * radius;
		const float surfaceDist = sdf.SampleLocal(surfacePt);
		Check(std::abs(surfaceDist) < tol, "Sphere surface SDF error >= 0.5 voxel");

		const glm::vec3 estNormal = sdf.EstimateLocalNormal(surfacePt);
		Check(glm::dot(estNormal, surfaceDir) > 0.95f, "Sphere estimated normal inaccurate");

		const float outerDist = sdf.SampleLocal(center + surfaceDir * (radius + 0.4f));
		Check(outerDist > 0.0f && std::abs(outerDist - 0.4f) < tol, "Sphere exterior SDF inaccurate");

		const float farDist = sdf.SampleLocal(center + glm::vec3(10.0f, 0.0f, 0.0f));
		Check(farDist > 7.0f, "Sphere far outside extrapolation too small");

		std::printf("[MeshSDFTests] PASS: Closed sphere SDF (%ux%ux%u, voxelSize=%.4f, centerDist=%.4f)\n",
			sdf.dimensions.x, sdf.dimensions.y, sdf.dimensions.z, sdf.voxelSize, centerDist);
	}

	void TestNonUniformBoxSDF()
	{
		std::vector<glm::vec3> positions;
		std::vector<uint32_t> indices;
		BuildBox(glm::vec3(2.0f, 0.5f, 1.0f), true, positions, indices);

		KMeshSDFBakeConfig config;
		config.maxResolution = 40;
		config.minResolution = 8;
		config.paddingVoxels = 2;
		config.truncationVoxels = 12.0f;

		KMeshSDFData sdf;
		Check(KMeshSDFBaker::Bake(positions, indices, config, sdf), "Box SDF bake failed");
		Check(sdf.dimensions.x > sdf.dimensions.z && sdf.dimensions.z > sdf.dimensions.y,
			"Adaptive box resolution did not preserve axis proportions");
		Check(sdf.SampleLocal(glm::vec3(0.0f)) < -0.35f, "Box center should be strongly negative");
		Check(std::abs(sdf.SampleLocal(glm::vec3(2.0f, 0.0f, 0.0f))) < 0.5f * sdf.voxelSize, "Box face SDF inaccurate");
		Check(sdf.SampleLocal(glm::vec3(2.3f, 0.0f, 0.0f)) > 0.15f, "Box exterior should be positive");

		std::printf("[MeshSDFTests] PASS: Non-uniform box SDF (%ux%ux%u)\n",
			sdf.dimensions.x, sdf.dimensions.y, sdf.dimensions.z);
	}

	void TestSingleSidedWallNoNegativeLeak()
	{
		// Single-sided quad in XY plane at z = 0, facing +Z.
		const std::vector<glm::vec3> positions = {
			{ -2.0f, -2.0f, 0.0f },
			{  2.0f, -2.0f, 0.0f },
			{  2.0f,  2.0f, 0.0f },
			{ -2.0f,  2.0f, 0.0f },
		};
		const std::vector<uint32_t> indices = { 0, 1, 2, 0, 2, 3 };

		KMeshSDFBakeConfig config;
		config.maxResolution = 32;
		config.minResolution = 8;
		config.paddingVoxels = 2;
		config.thinSurfaceBiasVoxels = 0.0f;

		KMeshSDFData sdf;
		Check(KMeshSDFBaker::Bake(positions, indices, config, sdf), "Single-sided wall bake failed");
		Check((sdf.flags & KMESH_SDF_FLAG_HAS_INTERIOR) == 0, "Single-sided wall must not report closed interior");

		for (uint16_t h : sdf.brickDataFP16)
		{
			Check(KMeshSDFData::HalfToFloat(h) >= 0.0f, "Single-sided wall produced erroneous negative voxel");
		}
		Check(std::abs(sdf.SampleLocal(glm::vec3(0.0f, 0.0f, 0.3f)) - 0.3f) < 0.5f * sdf.voxelSize,
			"Wall front distance inaccurate");
		Check(std::abs(sdf.SampleLocal(glm::vec3(0.0f, 0.0f, -0.3f)) - 0.3f) < 0.5f * sdf.voxelSize,
			"Wall back distance inaccurate");

		// Now verify adaptive thin-surface shell bias creates a watertight zero crossing on the same 0-thickness plane
		// without bloating far-field distance.
		KMeshSDFBakeConfig thinCfg = config;
		thinCfg.thinSurfaceBiasVoxels = 0.58f;
		KMeshSDFData thinSdf;
		Check(KMeshSDFBaker::Bake(positions, indices, thinCfg, thinSdf), "Thin-surface wall bake failed");
		Check(thinSdf.SampleLocal(glm::vec3(0.0f, 0.0f, 0.0f)) < -0.02f * thinSdf.voxelSize,
			"Thin-surface wall should have watertight negative zero-crossing core");
		Check(thinSdf.SampleLocal(glm::vec3(0.0f, 0.0f, 0.6f)) > 0.3f,
			"Thin-surface wall far-field exterior must remain positive and unbloated");

		std::printf("[MeshSDFTests] PASS: Single-sided wall & adaptive thin-surface zero-crossing\n");
	}

	void TestOpenHoledBoxSignRobustness()
	{
		std::vector<glm::vec3> positions;
		std::vector<uint32_t> indices;
		BuildBox(glm::vec3(1.5f, 1.5f, 1.5f), false, positions, indices); // Missing bottom face

		KMeshSDFBakeConfig config;
		config.maxResolution = 32;
		config.paddingVoxels = 2;
		config.truncationVoxels = 12.0f;

		KMeshSDFData sdf;
		Check(KMeshSDFBaker::Bake(positions, indices, config, sdf), "Open box bake failed");
		Check(sdf.SampleLocal(glm::vec3(0.0f, 0.5f, 0.0f)) < -0.5f,
			"Interior of holed box should remain negative via multi-ray backface voting");
		Check(sdf.SampleLocal(glm::vec3(0.0f, 2.0f, 0.0f)) > 0.25f,
			"Exterior above holed box must stay positive");

		std::printf("[MeshSDFTests] PASS: Open/holed box sign robustness\n");
	}

	void TestSidecarCacheAndBakeSDF(const std::string& objPath)
	{
		// Write a closed box OBJ fixture.
		std::vector<glm::vec3> positions;
		std::vector<uint32_t> indices;
		BuildBox(glm::vec3(1.0f, 1.0f, 1.0f), true, positions, indices);
		{
			std::ofstream out(objPath);
			Check(out.good(), "Failed to create temporary OBJ fixture");
			for (const glm::vec3& p : positions)
			{
				out << "v " << p.x << ' ' << p.y << ' ' << p.z << '\n';
			}
			for (size_t i = 0; i < indices.size(); i += 3)
			{
				out << "f " << (indices[i] + 1) << ' ' << (indices[i + 1] + 1) << ' ' << (indices[i + 2] + 1) << '\n';
			}
		}

		std::string error;
		Check(KMesh::BakeSDF(objPath, error), error.c_str());

		const std::string ksdfPath = KMeshSDFCache::GetSidecarPath(objPath);
		KMeshSDFData loaded;
		Check(KMeshSDFCache::LoadFromFile(ksdfPath, 0, loaded), "Failed to load baked .ksdf sidecar");
		Check(loaded.IsValid() && loaded.sourceHash != 0, "Loaded .ksdf invalid or missing sourceHash");
		Check(loaded.SampleLocal(glm::vec3(0.0f)) < -0.6f, "Loaded .ksdf interior distance inaccurate");

		// 1. Matching sourceHash succeeds; mismatched sourceHash must fail.
		KMeshSDFData loadedChecked;
		Check(KMeshSDFCache::LoadFromFile(ksdfPath, loaded.sourceHash, loadedChecked),
			"LoadFromFile should succeed with matching sourceHash");
		Check(!KMeshSDFCache::LoadFromFile(ksdfPath, loaded.sourceHash ^ 1ull, loadedChecked),
			"LoadFromFile must reject mismatched sourceHash");

		// Read raw file bytes to test corruption/truncation/version rejection.
		std::vector<unsigned char> rawBytes;
		{
			std::ifstream in(ksdfPath, std::ios::binary);
			rawBytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		}
		Check(rawBytes.size() > sizeof(KMeshSDFHeader) + 4, "Baked .ksdf unexpectedly small");

		// 2. Payload corruption must fail payloadHash.
		const std::string corruptPath = ksdfPath + ".corrupt";
		{
			std::vector<unsigned char> bad = rawBytes;
			bad.back() ^= 0x5Au;
			std::ofstream out(corruptPath, std::ios::binary);
			out.write(reinterpret_cast<const char*>(bad.data()), static_cast<std::streamsize>(bad.size()));
		}
		Check(!KMeshSDFCache::LoadFromFile(corruptPath, loaded.sourceHash, loadedChecked),
			"LoadFromFile must reject corrupted payload");
		std::remove(corruptPath.c_str());

		// 3. Truncated file must fail size check.
		const std::string truncPath = ksdfPath + ".trunc";
		{
			std::ofstream out(truncPath, std::ios::binary);
			out.write(reinterpret_cast<const char*>(rawBytes.data()), static_cast<std::streamsize>(rawBytes.size() - 2));
		}
		Check(!KMeshSDFCache::LoadFromFile(truncPath, loaded.sourceHash, loadedChecked),
			"LoadFromFile must reject truncated file");
		std::remove(truncPath.c_str());

		// 4. Version mismatch must fail header validation.
		const std::string verPath = ksdfPath + ".ver";
		{
			std::vector<unsigned char> bad = rawBytes;
			KMeshSDFHeader hdr{};
			std::memcpy(&hdr, bad.data(), sizeof(hdr));
			hdr.version += 1u;
			std::memcpy(bad.data(), &hdr, sizeof(hdr));
			std::ofstream out(verPath, std::ios::binary);
			out.write(reinterpret_cast<const char*>(bad.data()), static_cast<std::streamsize>(bad.size()));
		}
		Check(!KMeshSDFCache::LoadFromFile(verPath, loaded.sourceHash, loadedChecked),
			"LoadFromFile must reject mismatched version");
		std::remove(verPath.c_str());

		std::remove(ksdfPath.c_str());
		std::remove(objPath.c_str());
		std::printf("[MeshSDFTests] PASS: KMesh::BakeSDF & 4-layer .ksdf invalidation\n");
	}

	uint64_t PackCoordKey(const glm::ivec3& c)
	{
		const uint64_t x = static_cast<uint64_t>(static_cast<uint32_t>(c.x)) & 0x1FFFFFull;
		const uint64_t y = static_cast<uint64_t>(static_cast<uint32_t>(c.y)) & 0x1FFFFFull;
		const uint64_t z = static_cast<uint64_t>(static_cast<uint32_t>(c.z)) & 0x1FFFFFull;
		return x | (y << 21) | (z << 42);
	}

	void TestClipmapGrid()
	{
		// 1. PositiveMod negative & INT32_MIN edge cases.
		constexpr uint32_t N = 16;
		const glm::ivec3 negTest = KClipmapGrid::PositiveMod(glm::ivec3(-1, -16, -17), N);
		Check(negTest == glm::ivec3(15, 0, 15), "PositiveMod failed for negative coordinates");
		const glm::ivec3 minIntTest = KClipmapGrid::PositiveMod(glm::ivec3(std::numeric_limits<int32_t>::min(), -33, 33), N);
		Check(minIntTest == glm::ivec3(0, 15, 1), "PositiveMod failed at INT32_MIN");

		// 2. Init + Reset + bijective Logical <-> Physical mapping across negative/positive bounds.
		KClipmapGrid grid;
		Check(grid.Init(N, 4, 16.0f, 4), "KClipmapGrid::Init failed");
		grid.Reset(glm::vec3(-35.0f, 12.0f, -120.0f));
		Check(grid.GetLevel(0).fullRebuild && grid.GetLevel(0).dirtyRegions.size() == 1, "Reset must mark full rebuild");

		for (uint32_t lvl = 0; lvl < grid.GetLevelCount(); ++lvl)
		{
			const auto& state = grid.GetLevel(lvl);
			for (int32_t z = state.logicalBounds.min.z; z < state.logicalBounds.max.z; ++z)
			{
				for (int32_t y = state.logicalBounds.min.y; y < state.logicalBounds.max.y; ++y)
				{
					for (int32_t x = state.logicalBounds.min.x; x < state.logicalBounds.max.x; ++x)
					{
						const glm::ivec3 logical(x, y, z);
						const glm::ivec3 phys = grid.LogicalToPhysical(lvl, logical);
						Check(phys.x >= 0 && phys.x < int32_t(N) && phys.y >= 0 && phys.y < int32_t(N) && phys.z >= 0 && phys.z < int32_t(N),
							"Physical coordinate out of range");
						Check(grid.PhysicalToLogical(lvl, phys) == logical, "PhysicalToLogical inverse mismatch");
					}
				}
			}
		}

		// 3. Multi-axis scroll: fixed world point keeps physical slot; slices are strictly disjoint and exact.
		const glm::vec3 startCam(-200.0f, 50.0f, -200.0f);
		grid.Reset(startCam);
		const glm::vec3 camMoves[] = {
			glm::vec3(-120.0f, -30.0f, -100.0f), // +X, -Y, +Z
			glm::vec3(140.0f, -110.0f, 200.0f),  // Crosses 0 and multiple periods
			glm::vec3(80.0f, -190.0f, 120.0f),   // -X, -Y, -Z
		};

		for (const glm::vec3& nextCam : camMoves)
		{
			const KClipmapIntBox oldBounds = grid.GetLevel(0).logicalBounds;
			const glm::ivec3 fixedWorldCell = oldBounds.min + glm::ivec3(8, 8, 8);
			const glm::ivec3 oldPhys = grid.LogicalToPhysical(0, fixedWorldCell);

			grid.UpdateCamera(nextCam);
			const auto& state = grid.GetLevel(0);
			const KClipmapIntBox newBounds = state.logicalBounds;
			const glm::ivec3 mv = state.lastMovement;

			if (newBounds.Contains(fixedWorldCell))
			{
				Check(grid.LogicalToPhysical(0, fixedWorldCell) == oldPhys,
					"Fixed world point changed physical slot after scroll");
			}

			// Verify exact disjoint union == newBounds \ oldBounds
			std::unordered_set<uint64_t> dirtySet;
			uint64_t sumVoxels = 0;
			for (const KClipmapIntBox& box : state.dirtyRegions)
			{
				sumVoxels += box.VoxelCount();
				for (int32_t z = box.min.z; z < box.max.z; ++z)
				{
					for (int32_t y = box.min.y; y < box.max.y; ++y)
					{
						for (int32_t x = box.min.x; x < box.max.x; ++x)
						{
							const glm::ivec3 c(x, y, z);
							Check(newBounds.Contains(c), "Dirty slice voxel outside newBounds");
							Check(!oldBounds.Contains(c) || state.fullRebuild, "Incremental dirty slice overlapped oldBounds");
							Check(dirtySet.insert(PackCoordKey(c)).second, "Dirty slices overlapped each other");
						}
					}
				}
			}

			const uint64_t ax = static_cast<uint64_t>(std::min(int32_t(N), std::abs(mv.x)));
			const uint64_t ay = static_cast<uint64_t>(std::min(int32_t(N), std::abs(mv.y)));
			const uint64_t az = static_cast<uint64_t>(std::min(int32_t(N), std::abs(mv.z)));
			const uint64_t expectedDirty = uint64_t(N) * N * N - (N - ax) * (N - ay) * (N - az);
			Check(sumVoxels == expectedDirty && dirtySet.size() == expectedDirty,
				"Dirty slice voxel count mismatch");
		}

		// 4. Teleport >= N triggers fullRebuild.
		grid.UpdateCamera(glm::vec3(5000.0f, -5000.0f, 5000.0f));
		Check(grid.GetLevel(0).fullRebuild && grid.GetLevel(0).dirtyRegions.size() == 1 &&
			grid.GetLevel(0).dirtyRegions[0].VoxelCount() == uint64_t(N) * N * N,
			"Large teleport did not trigger full rebuild");

		// 5. ClipWorldBoxToLevel.
		const glm::vec3 centerL0 = (grid.GetLevel(0).GetWorldMin() + grid.GetLevel(0).GetWorldMax()) * 0.5f;
		KAABBBox nearBox;
		nearBox.InitFromHalfExtent(centerL0, glm::vec3(10.0f));
		KClipmapIntBox clipped;
		Check(grid.ClipWorldBoxToLevel(0, nearBox, 16.0f, clipped) && !clipped.IsEmpty(),
			"ClipWorldBoxToLevel failed for interior box");
		KAABBBox farBox;
		farBox.InitFromHalfExtent(centerL0 + glm::vec3(10000.0f), glm::vec3(10.0f));
		Check(!grid.ClipWorldBoxToLevel(0, farBox, 16.0f, clipped),
			"ClipWorldBoxToLevel should reject box outside level");

		std::printf("[MeshSDFTests] PASS: KClipmapGrid toroidal math, disjoint scroll slices, teleport & AABB clip\n");
	}

	std::vector<glm::vec4> ReadVolume3D(IKFrameBufferPtr image)
	{
		Check(image != nullptr && image->GetDepth() > 1, "Expected 3D image for readback");
		const size_t total = static_cast<size_t>(image->GetWidth()) * image->GetHeight() * image->GetDepth();
		std::vector<glm::vec4> result(total, glm::vec4(0.0f));

		IKStorageBufferPtr outBuffer;
		Check(KRenderGlobal::RenderDevice->CreateStorageBuffer(outBuffer) &&
			outBuffer->InitMemory(result.size() * sizeof(glm::vec4), result.data()) &&
			outBuffer->InitDevice(false, true, true, true), "Create readback buffer");

		IKSamplerPtr sampler;
		Check(KRenderGlobal::RenderDevice->CreateSampler(sampler), "Create readback sampler");
		sampler->SetFilterMode(FM_NEAREST, FM_NEAREST);
		Check(sampler->Init(0, 0), "Init readback sampler");

		IKComputePipelinePtr pipeline;
		Check(KRenderGlobal::RenderDevice->CreateComputePipeline(pipeline), "Create readback pipeline");
		pipeline->BindSampler(0, image, sampler, false);
		pipeline->BindStorageBuffer(1, outBuffer, COMPUTE_RESOURCE_OUT, false);
		KShaderCompileEnvironment env;
		Check(pipeline->Init("tests/clipmap_volume_read.comp", env, false), "Compile clipmap_volume_read.comp");

		auto& commands = KRenderGlobal::ImmediateCommandList;
		commands.BeginRecord();
		commands.PipelineMemoryBarrier(PIPELINE_STAGE_ALL_COMMANDS, PIPELINE_STAGE_COMPUTE_SHADER);
		commands.Execute(pipeline, (image->GetWidth() + 7) / 8, (image->GetHeight() + 7) / 8, (image->GetDepth() + 7) / 8);
		commands.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_ALL_COMMANDS);
		commands.EndRecord();

		Check(outBuffer->Read(result.data()), "Read back 3D volume");

		SAFE_UNINIT(pipeline);
		SAFE_UNINIT(sampler);
		SAFE_UNINIT(outBuffer);
		return result;
	}

	std::vector<glm::vec4> ReadImage2D(IKFrameBufferPtr image)
	{
		Check(image != nullptr && image->GetDepth() == 1, "Expected 2D image for readback");
		const size_t total = static_cast<size_t>(image->GetWidth()) * image->GetHeight();
		std::vector<glm::vec4> result(total, glm::vec4(0.0f));

		IKStorageBufferPtr outBuffer;
		Check(KRenderGlobal::RenderDevice->CreateStorageBuffer(outBuffer) &&
			outBuffer->InitMemory(result.size() * sizeof(glm::vec4), result.data()) &&
			outBuffer->InitDevice(false, true, true, true), "Create 2D readback buffer");

		IKSamplerPtr sampler;
		Check(KRenderGlobal::RenderDevice->CreateSampler(sampler), "Create 2D readback sampler");
		sampler->SetFilterMode(FM_NEAREST, FM_NEAREST);
		Check(sampler->Init(0, 0), "Init 2D readback sampler");

		IKComputePipelinePtr pipeline;
		Check(KRenderGlobal::RenderDevice->CreateComputePipeline(pipeline), "Create 2D readback pipeline");
		pipeline->BindSampler(0, image, sampler, false);
		pipeline->BindStorageBuffer(1, outBuffer, COMPUTE_RESOURCE_OUT, false);
		KShaderCompileEnvironment env;
		env.macros.push_back({ "CLIPMAP_SCREEN", "1" });
		Check(pipeline->Init("tests/clipmap_volume_read.comp", env, false), "Compile 2D clipmap_volume_read.comp");

		auto& commands = KRenderGlobal::ImmediateCommandList;
		commands.BeginRecord();
		commands.PipelineMemoryBarrier(PIPELINE_STAGE_ALL_COMMANDS, PIPELINE_STAGE_COMPUTE_SHADER);
		commands.Execute(pipeline, (image->GetWidth() + 7) / 8, (image->GetHeight() + 7) / 8, 1);
		commands.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_ALL_COMMANDS);
		commands.EndRecord();

		Check(outBuffer->Read(result.data()), "Read back 2D image");

		SAFE_UNINIT(pipeline);
		SAFE_UNINIT(sampler);
		SAFE_UNINIT(outBuffer);
		return result;
	}

	glm::vec4 ReadClipmapVoxelRGBA(const KClipmapGrid& grid, uint32_t level, const std::vector<glm::vec4>& volume, const glm::vec3& worldPos)
	{
		const glm::ivec3 logical = grid.WorldToLogical(level, worldPos);
		Check(grid.ContainsLogical(level, logical), "Test probe worldPos outside clipmap level");
		const glm::ivec3 phys = grid.LogicalToPhysical(level, logical);
		const uint32_t dim = grid.GetDimension();
		const size_t idx = (static_cast<size_t>(phys.z) * dim + static_cast<size_t>(phys.y)) * dim + static_cast<size_t>(phys.x);
		return volume[idx];
	}

	float ReadClipmapVoxel(const KClipmapGrid& grid, uint32_t level, const std::vector<glm::vec4>& volume, const glm::vec3& worldPos)
	{
		return ReadClipmapVoxelRGBA(grid, level, volume, worldPos).r;
	}

	void TestGlobalSDFGpu(const std::string& gpuFixtureObj)
	{
		// 1. Create and bake a 64x64x64 world-unit box OBJ before starting the engine (BakeSDF owns its temp FS).
		std::vector<glm::vec3> positions;
		std::vector<uint32_t> indices;
		BuildBox(glm::vec3(32.0f, 32.0f, 32.0f), true, positions, indices);
		{
			std::ofstream out(gpuFixtureObj);
			Check(out.good(), "Failed to create GPU fixture OBJ");
			for (const glm::vec3& p : positions)
			{
				out << "v " << p.x << ' ' << p.y << ' ' << p.z << '\n';
			}
			for (size_t i = 0; i < indices.size(); i += 3)
			{
				out << "f " << (indices[i] + 1) << ' ' << (indices[i + 1] + 1) << ' ' << (indices[i + 2] + 1) << '\n';
			}
		}

		std::string error;
		Check(KMesh::BakeSDF(gpuFixtureObj, error), error.c_str());

		// 2. Boot headless Vulkan engine.
		KRenderGlobal::EnableAsyncShaderCompile = false;
		KEngineGlobal::CreateEngine();
		auto engine = KEngineGlobal::Engine;
		Check(engine != nullptr, "CreateEngine failed");

		KEngineOptions options;
		options.window.type = KEngineOptions::WindowInitializeInformation::TYPE_DEFAULT;
		options.window.width = 256;
		options.window.height = 256;
		auto window = CreateRenderWindow(RENDER_WINDOW_HEADLESS);
		Check(window != nullptr && engine->Init(std::move(window), options), "Engine headless Init failed");

		auto core = engine->GetRenderCore();
		Check(core != nullptr, "RenderCore null");
		Check(KRenderGlobal::MeshSDFManager.IsReady() && KRenderGlobal::GlobalSDFClipmap.IsReady(),
			"MeshSDFManager / GlobalSDFClipmap must be ready after engine Init");

		// Mount fixture directory into FSD_RESOURCE so InitAsAsset finds both .obj and .obj.ksdf.
		const size_t sep = gpuFixtureObj.find_last_of("/\\");
		const std::string dir = (sep == std::string::npos) ? std::string(".") : gpuFixtureObj.substr(0, sep + 1);
		const std::string file = (sep == std::string::npos) ? gpuFixtureObj : gpuFixtureObj.substr(sep + 1);
		auto nativeFS = KFileSystem::CreateFileSystem(FST_NATIVE);
		Check(nativeFS->SetRoot(dir), "Mount fixture root");
		Check(KFileSystem::Manager->GetFileSystem(FSD_RESOURCE)->AddSubFileSystem(nativeFS, 200), "Add fixture sub-filesystem");

		core->GetCamera()->SetPerspective(glm::radians(60.0f), 1.0f, 1.0f, 2000.0f);
		core->GetCamera()->SetPosition(glm::vec3(0.0f, 0.0f, 220.0f));
		core->GetCamera()->LookAt(glm::vec3(0.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));

		IKEntityPtr entity = KECS::EntityManager->CreateEntity();
		IKTransformComponent* transform = nullptr;
		Check(entity->RegisterComponent(CT_TRANSFORM, &transform), "Register transform");
		transform->SetPosition(glm::vec3(0.0f, 0.0f, 0.0f));
		IKRenderComponent* render = nullptr;
		Check(entity->RegisterComponent(CT_RENDER, &render), "Register render");
		Check(render->InitAsAsset("./" + file, false), "InitAsAsset for GPU SDF fixture");
		Check(engine->GetScene()->Add(entity), "Add entity to scene");

		auto& globalSDF = KRenderGlobal::GlobalSDFClipmap;
		globalSDF.GetEnable() = true;
		globalSDF.GetDebugView() = KGlobalSDFClipmap::DV_SLICE;
		globalSDF.GetSliceLevel() = 0;
		globalSDF.GetSliceAxis() = 1;
		globalSDF.GetSlicePosition() = 0.5f;

		IKRenderer::OnWindowRenderCallback renderCB = [core](IKRenderer* renderer, uint32_t)
		{
			renderer->SetSceneCamera(core->GetRenderScene(), core->GetCamera());
			renderer->SetCameraCubeDisplay(false);
			KRenderGlobal::Renderer.SetUIOverlay(nullptr);
		};
		KRenderGlobal::Renderer.SetCallback(core->GetMainWindow(), &renderCB);

		Check(KRenderApplication::RunHeadless(*core, 2, nullptr), "Render initial Global SDF frames");
		Check(KRenderGlobal::MeshSDFManager.GetResidentCount() >= 1u, "Expected at least 1 resident Mesh SDF");
		Check(globalSDF.GetActiveInstanceCount() >= 1u, "Expected at least 1 active Global SDF instance");

		// 3. Read back Level 0 Global SDF and verify inside / surface / outside values.
		{
			const auto vol0 = ReadVolume3D(globalSDF.GetSDFVolume(0));
			const float dInside = ReadClipmapVoxel(globalSDF.GetGrid(), 0, vol0, glm::vec3(8.0f, 8.0f, 8.0f));
			const float dSurface = ReadClipmapVoxel(globalSDF.GetGrid(), 0, vol0, glm::vec3(32.0f, 8.0f, 8.0f));
			const float dOutside = ReadClipmapVoxel(globalSDF.GetGrid(), 0, vol0, glm::vec3(160.0f, 8.0f, 8.0f));
			std::printf("[MeshSDFTests] GPU L0 static box: inside=%.3f, surface=%.3f, outside=%.3f (voxels)\n",
				dInside, dSurface, dOutside);
			std::fflush(stdout);
			Check(dInside < -1.0f, "Global SDF L0 interior should be strongly negative");
			Check(std::abs(dSurface) < 0.85f, "Global SDF L0 surface should be near zero");
			Check(dOutside > 3.5f, "Global SDF L0 far outside should saturate near +truncVoxels");
		}

		// 4. M3 Sphere Tracing Debug Views: Normal, Hit Level, Step Count, GBuffer Depth Error.
		auto samplePixel = [](const std::vector<glm::vec4>& img, uint32_t w, uint32_t x, uint32_t y) -> glm::vec4
		{
			return img[static_cast<size_t>(y) * w + x];
		};

		{
			globalSDF.GetDebugView() = KGlobalSDFClipmap::DV_NORMAL;
			Check(KRenderApplication::RunHeadless(*core, 2, nullptr), "Render Sphere Trace Normal view");
			const auto img = ReadImage2D(globalSDF.GetTraceDebugTarget());
			const glm::vec4 centerPx = samplePixel(img, 256, 128, 128);
			const glm::vec4 cornerPx = samplePixel(img, 256, 4, 4);
			std::printf("[MeshSDFTests] GPU SphereTrace Normal: center=(%.2f,%.2f,%.2f) corner=(%.2f,%.2f,%.2f)\n",
				centerPx.r, centerPx.g, centerPx.b, cornerPx.r, cornerPx.g, cornerPx.b);
			std::fflush(stdout);
			Check(std::abs(centerPx.r - 0.5f) < 0.18f && std::abs(centerPx.g - 0.5f) < 0.18f && centerPx.b > 0.88f,
				"Sphere Trace center normal should face +Z (0.5, 0.5, 1.0)");
			Check(cornerPx.b < 0.25f, "Sphere Trace sky corner should miss box");
		}

		{
			globalSDF.GetDebugView() = KGlobalSDFClipmap::DV_HIT_LEVEL;
			Check(KRenderApplication::RunHeadless(*core, 2, nullptr), "Render Sphere Trace Hit Level view");
			const auto img = ReadImage2D(globalSDF.GetTraceDebugTarget());
			const glm::vec4 centerPx = samplePixel(img, 256, 128, 128);
			Check(centerPx.g > 0.45f && centerPx.g > centerPx.r && centerPx.g > centerPx.b,
				"Sphere Trace center pixel should hit Level 0 (green)");
		}

		{
			globalSDF.GetDebugView() = KGlobalSDFClipmap::DV_STEP_COUNT;
			Check(KRenderApplication::RunHeadless(*core, 2, nullptr), "Render Sphere Trace Step Count view");
			const auto img = ReadImage2D(globalSDF.GetTraceDebugTarget());
			const glm::vec4 centerPx = samplePixel(img, 256, 128, 128);
			Check(centerPx.g > 0.35f, "Sphere Trace center should converge well under maxSteps");
		}

		{
			globalSDF.GetDebugView() = KGlobalSDFClipmap::DV_GBUFFER_DIFF;
			Check(KRenderApplication::RunHeadless(*core, 2, nullptr), "Render GBuffer Depth Error view");
			const auto img = ReadImage2D(globalSDF.GetTraceDebugTarget());
			const glm::vec4 centerPx = samplePixel(img, 256, 128, 128);
			std::printf("[MeshSDFTests] GPU GBuffer Depth Diff: center=(%.2f,%.2f,%.2f)\n",
				centerPx.r, centerPx.g, centerPx.b);
			std::fflush(stdout);
			Check(centerPx.g > 0.65f && centerPx.r < 0.25f,
				"GBuffer vs Global SDF center depth error should be <= 0.5 voxel (green)");
		}

		// 5. Non-uniform scaling test: stretch X=2, squash Y=0.5, Z=1 -> center still hits +Z cleanly.
		{
			transform->SetScale(glm::vec3(2.0f, 0.5f, 1.0f));
			globalSDF.GetDebugView() = KGlobalSDFClipmap::DV_NORMAL;
			Check(KRenderApplication::RunHeadless(*core, 2, nullptr), "Render non-uniform scaled SDF");
			const auto img = ReadImage2D(globalSDF.GetTraceDebugTarget());
			const glm::vec4 centerPx = samplePixel(img, 256, 128, 128);
			Check(centerPx.b > 0.88f && std::abs(centerPx.r - 0.5f) < 0.18f,
				"Non-uniform scaled box should remain conservative without punch-through");
			transform->SetScale(glm::vec3(1.0f, 1.0f, 1.0f));
			Check(KRenderApplication::RunHeadless(*core, 2, nullptr), "Restore unit scale");
		}

		// 6. Multi-period camera scroll across full L0 wrap (>1024 units) and return.
		{
			for (int step = 1; step <= 8; ++step)
			{
				core->GetCamera()->SetPosition(glm::vec3(static_cast<float>(step) * 160.0f, 0.0f, 220.0f));
				core->GetCamera()->LookAt(glm::vec3(static_cast<float>(step) * 160.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
				Check(KRenderApplication::RunHeadless(*core, 1, nullptr), "Scroll camera forward across wrap period");
			}
			for (int step = 7; step >= 0; --step)
			{
				core->GetCamera()->SetPosition(glm::vec3(static_cast<float>(step) * 160.0f, 0.0f, 220.0f));
				core->GetCamera()->LookAt(glm::vec3(static_cast<float>(step) * 160.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
				Check(KRenderApplication::RunHeadless(*core, 1, nullptr), "Scroll camera back to origin");
			}
			Check(KRenderApplication::RunHeadless(*core, 1, nullptr), "Settle after scroll return");
			const auto img = ReadImage2D(globalSDF.GetTraceDebugTarget());
			const glm::vec4 centerPx = samplePixel(img, 256, 128, 128);
			const glm::vec4 cornerPx = samplePixel(img, 256, 4, 4);
			Check(centerPx.b > 0.88f && cornerPx.b < 0.25f,
				"Static box SDF must survive full toroidal wrap scroll and return without ghosts");
		}

		// 7. Move entity to (200, 0, 0) and verify dirty-region invalidation clears old position and writes new position.
		transform->SetPosition(glm::vec3(200.0f, 0.0f, 0.0f));
		core->GetRenderScene()->Transform(entity.get());
		Check(KRenderApplication::RunHeadless(*core, 2, nullptr), "Render moved Global SDF frames");

		{
			const auto vol0 = ReadVolume3D(globalSDF.GetSDFVolume(0));
			const float dOldPos = ReadClipmapVoxel(globalSDF.GetGrid(), 0, vol0, glm::vec3(8.0f, 8.0f, 8.0f));
			const float dNewPos = ReadClipmapVoxel(globalSDF.GetGrid(), 0, vol0, glm::vec3(200.0f, 8.0f, 8.0f));
			std::printf("[MeshSDFTests] GPU L0 moved box: oldPos=%.3f, newPos=%.3f (voxels)\n",
				dOldPos, dNewPos);
			std::fflush(stdout);
			Check(dOldPos > 3.0f, "Old entity position must be cleared after dynamic move");
			Check(dNewPos < -1.25f, "New entity position must be populated after dynamic move");
		}

		// 8. Delete entity and verify Global SDF clears completely (no stale hit).
		{
			transform->SetPosition(glm::vec3(0.0f, 0.0f, 0.0f));
			Check(KRenderApplication::RunHeadless(*core, 2, nullptr), "Move box back before delete");
			Check(engine->GetScene()->Remove(entity), "Remove entity from scene");
			Check(KRenderApplication::RunHeadless(*core, 2, nullptr), "Render frames after entity deletion");
			const auto img = ReadImage2D(globalSDF.GetTraceDebugTarget());
			const glm::vec4 centerPx = samplePixel(img, 256, 128, 128);
			Check(centerPx.b < 0.25f, "Removed entity must leave zero stale geometry in Global SDF");
		}

		// 9. SDFGI GPU test: Screen Radiance Injection, valid-black vs uncached distinction,
		//    1-bounce indirect diffuse onto shadowed wall (with skyIntensity=0), and dynamic invalidation.
		{
			auto& sdfgi = KRenderGlobal::SDFGI;
			Check(sdfgi.IsReady(), "KSDFGI must be ready after engine Init");
			sdfgi.GetEnable() = true;
			sdfgi.GetSkyIntensity() = 0.0f;
			sdfgi.GetGIIntensity() = 1.0f;
			sdfgi.GetRaysPerPixel() = 8u;
			sdfgi.GetInjectStride() = 1u;
			sdfgi.GetTemporalAlpha() = 0.25f;
			sdfgi.GetAtrousPasses() = 2u;
			sdfgi.GetDebugView() = KSDFGI::DV_INDIRECT_DIFFUSE;
			sdfgi.RequestFullRadianceClear();

			// Place L-corner aligned with default sun L = normalize(0, +1000, -600) (L.x == 0):
			// - Wall at (64, 0, 0): -X face at x=32 has N=(-1,0,0), so N.L == 0 (strictly unlit, valid black A=1)
			//   and casts shadow purely along +Z (never occluding x < 32).
			// - Sunlit Floor at (0, -64, 0): +Y top face at y=-32 has N=(0,1,0), N.L = 0.857, shadow = 1.0!
			IKEntityPtr wallEntity = KECS::EntityManager->CreateEntity();
			IKTransformComponent* wallXform = nullptr;
			IKRenderComponent* wallRender = nullptr;
			Check(wallEntity->RegisterComponent(CT_TRANSFORM, &wallXform), "Register wall transform");
			Check(wallEntity->RegisterComponent(CT_RENDER, &wallRender), "Register wall render");
			wallXform->SetPosition(glm::vec3(64.0f, 0.0f, 0.0f));
			Check(wallRender->InitAsAsset("./" + file, false), "Init wall asset");
			Check(engine->GetScene()->Add(wallEntity), "Add wall to scene");

			IKEntityPtr floorEntity = KECS::EntityManager->CreateEntity();
			IKTransformComponent* floorXform = nullptr;
			IKRenderComponent* floorRender = nullptr;
			Check(floorEntity->RegisterComponent(CT_TRANSFORM, &floorXform), "Register floor transform");
			Check(floorEntity->RegisterComponent(CT_RENDER, &floorRender), "Register floor render");
			floorXform->SetPosition(glm::vec3(0.0f, -64.0f, 0.0f));
			Check(floorRender->InitAsAsset("./" + file, false), "Init floor asset");
			Check(engine->GetScene()->Add(floorEntity), "Add floor to scene");

			// Camera views both the sunlit floor (+Y at y=-32) and the unlit wall face (-X at x=32).
			core->GetCamera()->SetPosition(glm::vec3(-90.0f, 24.0f, 90.0f));
			core->GetCamera()->LookAt(glm::vec3(12.0f, -12.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f));
			globalSDF.GetDebugView() = KGlobalSDFClipmap::DV_OFF;

			Check(KRenderApplication::RunHeadless(*core, 6, nullptr), "Render SDFGI L-corner frames");

			const auto radVol0 = ReadVolume3D(sdfgi.GetRadianceVolume(0));
			const glm::vec4 radFloor = ReadClipmapVoxelRGBA(globalSDF.GetGrid(), 0, radVol0, glm::vec3(0.0f, -31.5f, 0.0f));
			// Probe lower-front part of -X wall where smoothed box normals point slightly -Y/+Z -> strictly N.L == 0.
			const glm::vec4 radWallDark = ReadClipmapVoxelRGBA(globalSDF.GetGrid(), 0, radVol0, glm::vec3(32.5f, -15.0f, 15.0f));
			const glm::vec4 radEmptyAir = ReadClipmapVoxelRGBA(globalSDF.GetGrid(), 0, radVol0, glm::vec3(-120.0f, 180.0f, 0.0f));

			const auto giImg = ReadImage2D(sdfgi.GetFinalMask()->GetFrameBuffer());
			const auto ndImg = ReadImage2D(sdfgi.GetCurrentNormalDepthTarget());
			const uint32_t ndW = sdfgi.GetCurrentNormalDepthTarget()->GetWidth();
			const uint32_t ndH = sdfgi.GetCurrentNormalDepthTarget()->GetHeight();
			// Accumulate indirect diffuse specifically over pixels whose normal faces -X (the unlit wall).
			glm::vec3 wallGIAvg(0.0f);
			int wallSamples = 0;
			for (uint32_t y = 0; y < 256; ++y)
			{
				for (uint32_t x = 0; x < 256; ++x)
				{
					const glm::vec4 nd = samplePixel(ndImg, ndW, std::min(x / 2, ndW - 1), std::min(y / 2, ndH - 1));
					if (nd.w < 0.9999f && nd.x < -0.9f)
					{
						const glm::vec4 px = samplePixel(giImg, 256, x, y);
						wallGIAvg += glm::vec3(px.r, px.g, px.b);
						++wallSamples;
					}
				}
			}
			if (wallSamples > 0) wallGIAvg /= static_cast<float>(wallSamples);

			const float floorLuma = 0.2126f * radFloor.r + 0.7152f * radFloor.g + 0.0722f * radFloor.b;
			const float wallDarkLuma = 0.2126f * radWallDark.r + 0.7152f * radWallDark.g + 0.0722f * radWallDark.b;
			const float wallBounceLuma = 0.2126f * wallGIAvg.r + 0.7152f * wallGIAvg.g + 0.0722f * wallGIAvg.b;

			std::printf("[MeshSDFTests] GPU SDFGI: floorRad=(%.3f,%.3f,%.3f,a=%.1f) wallDarkRad=(%.3f,%.3f,%.3f,a=%.1f) air=(a=%.1f) wallPx=%d wallBounceLuma=%.4f\n",
				radFloor.r, radFloor.g, radFloor.b, radFloor.a,
				radWallDark.r, radWallDark.g, radWallDark.b, radWallDark.a,
				radEmptyAir.a, wallSamples, wallBounceLuma);
			std::fflush(stdout);

			Check(radFloor.a > 0.5f && floorLuma > 0.02f, "Sunlit floor must inject positive radiance (A=1, luma>0)");
			Check(radWallDark.a > 0.5f && wallDarkLuma < 0.01f, "Shadowed wall must be cached valid black (A=1, luma~0)");
			Check(radEmptyAir.a < 0.1f, "Uncached empty air must remain A=0");
			Check(wallSamples > 0 && wallBounceLuma > 0.002f, "Shadowed wall must receive 1-bounce indirect diffuse from sunlit floor");

			// Remove sunlit floor and verify dynamic radiance invalidation clears old floor voxels.
			Check(engine->GetScene()->Remove(floorEntity), "Remove floor entity");
			floorEntity = nullptr;
			Check(KRenderApplication::RunHeadless(*core, 3, nullptr), "Render SDFGI frames after floor removal");
			const auto radVol0After = ReadVolume3D(sdfgi.GetRadianceVolume(0));
			const glm::vec4 radFloorAfter = ReadClipmapVoxelRGBA(globalSDF.GetGrid(), 0, radVol0After, glm::vec3(0.0f, -31.5f, 0.0f));
			std::printf("[MeshSDFTests] GPU SDFGI after floor removal: oldFloorRad=(%.3f,%.3f,%.3f,a=%.1f)\n",
				radFloorAfter.r, radFloorAfter.g, radFloorAfter.b, radFloorAfter.a);
			std::fflush(stdout);
			Check(radFloorAfter.a < 0.1f, "Removed floor's radiance voxels must be invalidated to A=0");

			Check(engine->GetScene()->Remove(wallEntity), "Remove wall entity");
			wallEntity = nullptr;

			// Verify live runtime GI method switching (SDF_GI -> NONE_GI -> CLIPMAP_GI -> SDF_GI) is clean.
			KRenderGlobal::GIMethod = KRenderGlobal::NONE_GI;
			Check(KRenderApplication::RunHeadless(*core, 2, nullptr), "Switch GI to NONE_GI");
			KRenderGlobal::GIMethod = KRenderGlobal::CLIPMAP_GI;
			Check(KRenderApplication::RunHeadless(*core, 2, nullptr), "Switch GI to CLIPMAP_GI");
			KRenderGlobal::GIMethod = KRenderGlobal::SDF_GI;
			Check(KRenderApplication::RunHeadless(*core, 2, nullptr), "Switch GI back to SDF_GI");

			std::printf("[MeshSDFTests] PASS: GPU SDFGI (screen radiance inject, valid-black vs uncached, 1-bounce GI, dynamic invalidation & live GI switch)\n");
		}

		KRenderGlobal::Renderer.RemoveCallback(core->GetMainWindow());
		engine->GetScene()->Clear();
		engine->Wait();
		entity = nullptr;
		engine->UnInit();
		KEngineGlobal::DestroyEngine();

		std::remove(KMeshSDFCache::GetSidecarPath(gpuFixtureObj).c_str());
		std::remove(gpuFixtureObj.c_str());
		std::printf("[MeshSDFTests] PASS: GPU M2+M3+M4 (upload, synthesis, SphereTrace 4 views, scale, scroll, move & delete)\n");
	}

	struct BenchPixelMetricGPU
	{
		glm::vec4 distStatusLevel;
		glm::vec4 stepNormVoxel;
		glm::vec4 gbPosAndDepth;
		glm::vec4 hitPosAndSdfN;
	};
	static_assert(sizeof(BenchPixelMetricGPU) == 64, "BenchPixelMetricGPU layout mismatch");

	struct BenchParamsGPU
	{
		glm::uvec4 sizeMaxSteps;
		glm::vec4 traceRange;
	};
	static_assert(sizeof(BenchParamsGPU) == 32, "BenchParamsGPU layout mismatch");

	struct BenchSummary
	{
		uint64_t totalPixels = 0;
		uint64_t gbPixels = 0;
		uint64_t skyPixels = 0;
		uint64_t hits = 0;
		uint64_t misses = 0;
		uint64_t stepLimits = 0;
		uint64_t outOfCov = 0;
		uint64_t ghosts = 0;
		uint64_t withinHalfVox = 0;
		uint64_t withinOneVox = 0;
		uint64_t withinTwoVox = 0;
		uint64_t bloated = 0;     // errVoxels < -1.0
		uint64_t penetrated = 0;  // errVoxels > +1.0
		uint64_t normGood70 = 0;
		uint64_t normGood90 = 0;
		double sumAbsErrWorld = 0.0;
		double sumSignedErrWorld = 0.0;
		double sumAbsErrVox = 0.0;
		double sumNormDot = 0.0;
		double sumSteps = 0.0;
		uint64_t hitLevelCounts[KClipmapGrid::MAX_LEVELS] = {};
		std::vector<float> absErrWorld;
		std::vector<float> absErrVox;
		std::vector<float> steps;
	};

	float Percentile(std::vector<float>& vals, float p)
	{
		if (vals.empty())
		{
			return 0.0f;
		}
		std::sort(vals.begin(), vals.end());
		const size_t idx = std::min(vals.size() - 1u, static_cast<size_t>(std::floor(p * static_cast<float>(vals.size() - 1u))));
		return vals[idx];
	}

	void PrintBenchSummary(const char* label, BenchSummary& s)
	{
		const double gbDen = std::max<double>(1.0, static_cast<double>(s.gbPixels));
		const double hitDen = std::max<double>(1.0, static_cast<double>(s.hits));
		const double skyDen = std::max<double>(1.0, static_cast<double>(s.skyPixels));
		const double allDen = std::max<double>(1.0, static_cast<double>(s.totalPixels));

		const float p50W = Percentile(s.absErrWorld, 0.50f);
		const float p90W = Percentile(s.absErrWorld, 0.90f);
		const float p99W = Percentile(s.absErrWorld, 0.99f);
		const float p50V = Percentile(s.absErrVox, 0.50f);
		const float p90V = Percentile(s.absErrVox, 0.90f);
		const float p95Steps = Percentile(s.steps, 0.95f);

		std::printf(
			"[SDFBench] %-18s | gb=%llu hit=%.1f%% miss=%.1f%% stepLim=%.1f%% ghost=%.1f%%\n"
			"  ErrWorld: MAE=%.1f P50=%.1f P90=%.1f P99=%.1f (signedMean=%.1f)\n"
			"  ErrVoxel: MAE=%.2fv P50=%.2fv P90=%.2fv | <=0.5v=%.1f%% <=1v=%.1f%% <=2v=%.1f%% | bloat(<-1v)=%.1f%% pen(>+1v)=%.1f%%\n"
			"  Normal  : meanDot=%.3f >=0.7=%.1f%% >=0.9=%.1f%% | Steps: mean=%.1f P95=%.0f | Lv(L0/1/2/3)=%.0f/%.0f/%.0f/%.0f%%\n",
			label,
			static_cast<unsigned long long>(s.gbPixels),
			100.0 * s.hits / gbDen,
			100.0 * s.misses / gbDen,
			100.0 * s.stepLimits / gbDen,
			s.skyPixels > 0 ? (100.0 * s.ghosts / skyDen) : 0.0,
			s.sumAbsErrWorld / hitDen, p50W, p90W, p99W, s.sumSignedErrWorld / hitDen,
			s.sumAbsErrVox / hitDen, p50V, p90V,
			100.0 * s.withinHalfVox / gbDen,
			100.0 * s.withinOneVox / gbDen,
			100.0 * s.withinTwoVox / gbDen,
			100.0 * s.bloated / gbDen,
			100.0 * s.penetrated / gbDen,
			s.sumNormDot / hitDen,
			100.0 * s.normGood70 / gbDen,
			100.0 * s.normGood90 / gbDen,
			s.sumSteps / allDen, p95Steps,
			100.0 * s.hitLevelCounts[0] / hitDen,
			100.0 * s.hitLevelCounts[1] / hitDen,
			100.0 * s.hitLevelCounts[2] / hitDen,
			100.0 * s.hitLevelCounts[3] / hitDen);
		std::fflush(stdout);
	}

	void BenchBonzaScene(const std::string& scenePath, bool forceRebake, bool singleBrickBaseline)
	{
		if (forceRebake)
		{
			const std::string bonzaGltf = "d:/KApp/Product/Models/scenes/bonza/Bonza.gltf";
			std::remove(KMeshSDFCache::GetSidecarPath(bonzaGltf).c_str());
			KMeshSDFBakeConfig cfg;
			if (singleBrickBaseline)
			{
				cfg.targetVoxelSize = 0.0f;
			}
			const auto t0 = std::chrono::steady_clock::now();
			std::string error;
			Check(KMesh::BakeSDF(bonzaGltf, error, cfg), error.c_str());
			const auto t1 = std::chrono::steady_clock::now();
			const double bakeMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
			std::printf("[SDFBench] Rebaked Bonza.gltf.ksdf (%s) in %.1f ms\n",
				singleBrickBaseline ? "compact" : "sparse-atlas", bakeMs);
			std::fflush(stdout);
		}

		constexpr uint32_t W = 320;
		constexpr uint32_t H = 180;

		KRenderGlobal::EnableAsyncShaderCompile = false;
		KEngineGlobal::CreateEngine();
		auto engine = KEngineGlobal::Engine;
		Check(engine != nullptr, "CreateEngine failed");

		KEngineOptions options;
		options.window.type = KEngineOptions::WindowInitializeInformation::TYPE_DEFAULT;
		options.window.width = W;
		options.window.height = H;
		auto window = CreateRenderWindow(RENDER_WINDOW_HEADLESS);
		Check(window != nullptr && engine->Init(std::move(window), options), "Engine headless Init failed");

		auto core = engine->GetRenderCore();
		Check(core != nullptr, "RenderCore null");
		Check(KRenderGlobal::MeshSDFManager.IsReady() && KRenderGlobal::GlobalSDFClipmap.IsReady(),
			"MeshSDFManager / GlobalSDFClipmap must be ready");

		const auto tLoad0 = std::chrono::steady_clock::now();
		Check(engine->GetScene()->Load(scenePath.c_str()), "Failed to load Bonza scene");
		const auto tLoad1 = std::chrono::steady_clock::now();
		const double loadMs = std::chrono::duration<double, std::milli>(tLoad1 - tLoad0).count();

		auto& globalSDF = KRenderGlobal::GlobalSDFClipmap;
		globalSDF.GetEnable() = true;
		globalSDF.GetDebugView() = KGlobalSDFClipmap::DV_OFF;

		IKRenderer::OnWindowRenderCallback renderCB = [core](IKRenderer* renderer, uint32_t)
		{
			renderer->SetSceneCamera(core->GetRenderScene(), core->GetCamera());
			renderer->SetCameraCubeDisplay(false);
			KRenderGlobal::Renderer.SetUIOverlay(nullptr);
		};
		KRenderGlobal::Renderer.SetCallback(core->GetMainWindow(), &renderCB);

		// Capture default scene camera before moving between views.
		KCamera* cam = core->GetCamera();
		cam->SetPerspective(cam->GetFov(), static_cast<float>(W) / static_cast<float>(H), cam->GetNear(), cam->GetFar());
		const glm::vec3 defaultPos = cam->GetPosition();
		const glm::vec3 defaultTarget = defaultPos + cam->GetForward() * 100.0f;

		struct BenchView
		{
			const char* name;
			glm::vec3 pos;
			glm::vec3 target;
			glm::vec3 up;
		};

		const std::vector<BenchView> views = {
			{ "V0_Default", defaultPos, defaultTarget, glm::vec3(0.0f, 1.0f, 0.0f) },
			{ "V1_AtriumCenter", glm::vec3(-500.0f, -700.0f, -200.0f), glm::vec3(200.0f, -400.0f, 300.0f), glm::vec3(0.0f, 1.0f, 0.0f) },
			{ "V2_UpperAtrium", glm::vec3(-200.0f, 400.0f, -400.0f), glm::vec3(300.0f, -200.0f, 300.0f), glm::vec3(0.0f, 1.0f, 0.0f) },
			{ "V3_CloseWall", glm::vec3(-500.0f, -850.0f, -810.0f), glm::vec3(-1400.0f, -800.0f, -750.0f), glm::vec3(0.0f, 1.0f, 0.0f) },
			{ "V4_LongSightline", glm::vec3(-1600.0f, -550.0f, -950.0f), glm::vec3(1500.0f, 200.0f, 850.0f), glm::vec3(0.0f, 1.0f, 0.0f) },
			{ "V5_ThinFloorDown", glm::vec3(-110.0f, 1080.0f, -640.0f), glm::vec3(-450.0f, 700.0f, -150.0f), glm::vec3(0.0f, 1.0f, 0.0f) },
		};

		// Warmup + measure full clipmap rebuild (fill all in-flight UBO slots!).
		const uint32_t settleFrames = std::max(4u, KRenderGlobal::NumFramesInFlight + 1u);
		const auto tBuild0 = std::chrono::steady_clock::now();
		Check(KRenderApplication::RunHeadless(*core, settleFrames, nullptr), "Warmup render Bonza");
		const auto tBuild1 = std::chrono::steady_clock::now();
		const double warmupMs = std::chrono::duration<double, std::milli>(tBuild1 - tBuild0).count();

		std::printf("[SDFBench] Scene=%s | load=%.1fms warmup=%.1fms | MeshSDFs=%u SparseBricks=%u/%u (%.2f MiB Atlas) | Clipmap=%u^3x%u baseVoxel=%.1f trunc=%.1fv (%.2f MiB) | ActiveInst=%u\n",
			scenePath.c_str(), loadMs, warmupMs,
			KRenderGlobal::MeshSDFManager.GetResidentCount(),
			KRenderGlobal::MeshSDFManager.GetAllocatedBrickCount(),
			KRenderGlobal::MeshSDFManager.GetAtlasCapacityBricks(),
			static_cast<double>(KRenderGlobal::MeshSDFManager.GetTotalGPUMemoryBytes()) / (1024.0 * 1024.0),
			globalSDF.GetGrid().GetDimension(),
			globalSDF.GetGrid().GetLevelCount(),
			globalSDF.GetGrid().GetBaseVoxelSize(),
			globalSDF.GetTruncationVoxels(),
			static_cast<double>(globalSDF.GetTotalGPUMemoryBytes()) / (1024.0 * 1024.0),
			globalSDF.GetActiveInstanceCount());
		std::fflush(stdout);

		// Create metric readback buffer & compute pipeline once.
		IKStorageBufferPtr metricBuffer;
		std::vector<BenchPixelMetricGPU> hostMetrics(static_cast<size_t>(W) * H);
		Check(KRenderGlobal::RenderDevice->CreateStorageBuffer(metricBuffer) &&
			metricBuffer->InitMemory(hostMetrics.size() * sizeof(BenchPixelMetricGPU), nullptr) &&
			metricBuffer->InitDevice(false, true, true, true), "Create bench metric buffer");

		IKComputePipelinePtr benchPipe;
		Check(KRenderGlobal::RenderDevice->CreateComputePipeline(benchPipe), "Create bench pipeline");
		const auto volumes = globalSDF.GetSDFVolumes();
		std::vector<IKSamplerPtr> samplers(volumes.size(), globalSDF.GetVolumeSampler());
		benchPipe->BindSamplers(0, volumes, samplers, false);
		benchPipe->BindUniformBuffer(1, globalSDF.GetQueryUniformBuffer());
		benchPipe->BindSampler(2, KRenderGlobal::GBuffer.GetGBufferTarget(GBUFFER_TARGET0)->GetFrameBuffer(),
			KRenderGlobal::GBuffer.GetClosestSampler(), true);
		benchPipe->BindUniformBuffer(3, KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA));
		benchPipe->BindStorageBuffer(4, metricBuffer, COMPUTE_RESOURCE_OUT, false);
		benchPipe->BindDynamicUniformBuffer(5);
		KShaderCompileEnvironment env;
		env.macros.push_back({ "SDF_CLIPMAP_LEVEL_COUNT", std::to_string(globalSDF.GetGrid().GetLevelCount()) });
		Check(benchPipe->Init("tests/sdf_bench_metrics.comp", env, false), "Compile sdf_bench_metrics.comp");

		// Print Bonza entity transform, mesh bound, and SDF bound for coordinate-space sanity check.
		std::shared_ptr<KMeshSDFData> bonzaSDF;
		{
			std::vector<IKEntity*> ents;
			core->GetRenderScene()->GetAllEntities(ents);
			for (IKEntity* e : ents)
			{
				IKTransformComponent* tc = nullptr;
				IKRenderComponent* rc = nullptr;
				e->GetComponent(CT_TRANSFORM, &tc);
				e->GetComponent(CT_RENDER, &rc);
				if (tc && rc)
				{
					KRenderComponent* rci = static_cast<KRenderComponent*>(rc);
					KMeshPtr mesh = rci->GetMesh();
					if (mesh && mesh->GetSDFData())
					{
						bonzaSDF = mesh->GetSDFData();
					}
					const glm::mat4 m = tc->GetFinal();
					KAABBBox wb;
					e->GetBound(wb);
					std::printf("[SDFBench] Entity bound=(%.1f,%.1f,%.1f)..(%.1f,%.1f,%.1f) matDiag=(%.2f,%.2f,%.2f) trans=(%.1f,%.1f,%.1f)\n",
						wb.GetMin().x, wb.GetMin().y, wb.GetMin().z,
						wb.GetMax().x, wb.GetMax().y, wb.GetMax().z,
						m[0][0], m[1][1], m[2][2], m[3][0], m[3][1], m[3][2]);
				}
			}
			std::printf("[SDFBench] DefaultCam pos=(%.1f,%.1f,%.1f) fwd=(%.3f,%.3f,%.3f) near=%.2f far=%.1f fov=%.1f\n",
				defaultPos.x, defaultPos.y, defaultPos.z,
				cam->GetForward().x, cam->GetForward().y, cam->GetForward().z,
				cam->GetNear(), cam->GetFar(), glm::degrees(cam->GetFov()));
			std::fflush(stdout);
		}

		// Prime benchPipe descriptor sets with a 1-shot dispatch before measuring views.
		{
			BenchParamsGPU primeParams;
			primeParams.sizeMaxSteps = glm::uvec4(1u, 1u, 1u, 0u);
			primeParams.traceRange = glm::vec4(1.0f, 100.0f, 0.0f, 0.0f);
			KDynamicConstantBufferUsage primeUsage;
			primeUsage.binding = 5;
			primeUsage.range = sizeof(primeParams);
			if (KRenderGlobal::DynamicConstantBufferManager.Alloc(&primeParams, primeUsage))
			{
				auto& commands = KRenderGlobal::ImmediateCommandList;
				commands.BeginRecord();
				commands.Execute(benchPipe, 1u, 1u, 1u, &primeUsage);
				commands.EndRecord();
			}
		}

		BenchSummary total;
		for (size_t vi = 0; vi < views.size(); ++vi)
		{
			const BenchView& v = views[vi];
			cam->SetPosition(v.pos);
			cam->LookAt(v.target, v.up);

			// Render enough frames to populate every in-flight slot of CBT_CAMERA, GlobalSDF UBO, and GBuffer0.
			Check(KRenderApplication::RunHeadless(*core, settleFrames, nullptr), "Render Bonza bench view");
			KRenderGlobal::RenderDevice->Wait();

			BenchParamsGPU params;
			params.sizeMaxSteps = glm::uvec4(W, H, globalSDF.GetTraceMaxSteps(), 0u);
			const float maxLevelExtent = globalSDF.GetGrid().GetLevel(globalSDF.GetGrid().GetLevelCount() - 1u).GetWorldExtent();
			params.traceRange = glm::vec4(std::max(cam->GetNear(), 0.5f), std::min(cam->GetFar(), maxLevelExtent * 1.5f), 0.0f, 0.0f);

			KDynamicConstantBufferUsage usage;
			usage.binding = 5;
			usage.range = sizeof(params);
			Check(KRenderGlobal::DynamicConstantBufferManager.Alloc(&params, usage), "Alloc bench params UBO");

			auto& commands = KRenderGlobal::ImmediateCommandList;
			commands.BeginRecord();
			commands.PipelineMemoryBarrier(PIPELINE_STAGE_ALL_COMMANDS, PIPELINE_STAGE_COMPUTE_SHADER);
			commands.Execute(benchPipe, (W + 7u) / 8u, (H + 7u) / 8u, 1u, &usage);
			commands.PipelineMemoryBarrier(PIPELINE_STAGE_COMPUTE_SHADER, PIPELINE_STAGE_ALL_COMMANDS);
			commands.EndRecord();

			Check(metricBuffer->Read(hostMetrics.data()), "Read bench metrics");

			// Diagnostic: print center valid GBuffer pixel comparing CPU MeshSDF vs GPU GlobalSDF vs Trace.
			{
				const size_t centerIdx = (H / 2u) * W + (W / 2u);
				const BenchPixelMetricGPU* sample = &hostMetrics[centerIdx];
				if (sample->distStatusLevel.x < 0.0f)
				{
					for (const auto& m : hostMetrics)
					{
						if (m.distStatusLevel.x >= 0.0f) { sample = &m; break; }
					}
				}
				const glm::vec3 gbP(sample->gbPosAndDepth);
				const float cpuSdf = bonzaSDF ? bonzaSDF->SampleLocal(gbP) : 9999.0f;
				std::printf("[SDFBench]   Diag %-14s cam=(%.0f,%.0f,%.0f) gbPos=(%.1f,%.1f,%.1f) linD=%.4f gbDist=%.1f hitT=%.1f cpuSDF(gbPos)=%.2f gpuSDF(gbPos)=%.2f(L%.0f)\n",
					v.name, cam->GetPosition().x, cam->GetPosition().y, cam->GetPosition().z,
					gbP.x, gbP.y, gbP.z, sample->gbPosAndDepth.w,
					sample->distStatusLevel.x, sample->distStatusLevel.y,
					cpuSdf, sample->stepNormVoxel.z, sample->hitPosAndSdfN.w);
				std::fflush(stdout);
			}

			BenchSummary s;
			s.absErrWorld.reserve(hostMetrics.size());
			s.absErrVox.reserve(hostMetrics.size());
			s.steps.reserve(hostMetrics.size());

			for (const BenchPixelMetricGPU& m : hostMetrics)
			{
				const float gbDist = m.distStatusLevel.x;
				const float hitT = m.distStatusLevel.y;
				const uint32_t status = static_cast<uint32_t>(std::lround(m.distStatusLevel.z));
				const int hitLevel = static_cast<int>(std::lround(m.distStatusLevel.w));
				const float steps = m.stepNormVoxel.x;
				const float normDot = m.stepNormVoxel.y;
				const float errVox = m.stepNormVoxel.w;

				++s.totalPixels;
				++total.totalPixels;
				s.sumSteps += steps;
				total.sumSteps += steps;
				s.steps.push_back(steps);
				total.steps.push_back(steps);

				if (gbDist >= 0.0f)
				{
					++s.gbPixels;
					++total.gbPixels;
					if (status == 1u) // SDF_TRACE_HIT
					{
						++s.hits;
						++total.hits;
						if (hitLevel >= 0 && hitLevel < static_cast<int>(KClipmapGrid::MAX_LEVELS))
						{
							++s.hitLevelCounts[hitLevel];
							++total.hitLevelCounts[hitLevel];
						}
						const float signedErrW = hitT - gbDist;
						const float absErrW = std::abs(signedErrW);
						const float absErrV = std::abs(errVox);
						s.sumSignedErrWorld += signedErrW;
						total.sumSignedErrWorld += signedErrW;
						s.sumAbsErrWorld += absErrW;
						total.sumAbsErrWorld += absErrW;
						s.sumAbsErrVox += absErrV;
						total.sumAbsErrVox += absErrV;
						s.absErrWorld.push_back(absErrW);
						total.absErrWorld.push_back(absErrW);
						s.absErrVox.push_back(absErrV);
						total.absErrVox.push_back(absErrV);

						if (absErrV <= 0.5f) { ++s.withinHalfVox; ++total.withinHalfVox; }
						if (absErrV <= 1.0f) { ++s.withinOneVox; ++total.withinOneVox; }
						if (absErrV <= 2.0f) { ++s.withinTwoVox; ++total.withinTwoVox; }
						if (errVox < -1.0f) { ++s.bloated; ++total.bloated; }
						if (errVox > 1.0f) { ++s.penetrated; ++total.penetrated; }

						s.sumNormDot += normDot;
						total.sumNormDot += normDot;
						if (normDot >= 0.7f) { ++s.normGood70; ++total.normGood70; }
						if (normDot >= 0.9f) { ++s.normGood90; ++total.normGood90; }
					}
					else if (status == 0u) { ++s.misses; ++total.misses; }
					else if (status == 3u) { ++s.stepLimits; ++total.stepLimits; }
					else { ++s.outOfCov; ++total.outOfCov; }
				}
				else
				{
					++s.skyPixels;
					++total.skyPixels;
					if (status == 1u) { ++s.ghosts; ++total.ghosts; }
				}
			}

			PrintBenchSummary(v.name, s);
		}

		PrintBenchSummary("ALL_5_VIEWS", total);

		SAFE_UNINIT(benchPipe);
		SAFE_UNINIT(metricBuffer);
		KRenderGlobal::Renderer.RemoveCallback(core->GetMainWindow());
		engine->GetScene()->Clear();
		engine->Wait();
		engine->UnInit();
		KEngineGlobal::DestroyEngine();
	}

	void MoveStressScene(const std::string& scenePath, bool enableGPUScene)
	{
		constexpr uint32_t W = 1280;
		constexpr uint32_t H = 720;

		KRenderGlobal::EnableAsyncShaderCompile = false;
		KRenderGlobal::EnableGPUScene = enableGPUScene;
		KEngineGlobal::CreateEngine();
		auto engine = KEngineGlobal::Engine;
		Check(engine != nullptr, "CreateEngine failed");

		KEngineOptions options;
		options.window.type = KEngineOptions::WindowInitializeInformation::TYPE_DEFAULT;
		options.window.width = W;
		options.window.height = H;
		auto window = CreateRenderWindow(RENDER_WINDOW_HEADLESS);
		Check(window != nullptr && engine->Init(std::move(window), options), "Engine headless Init failed");

		auto core = engine->GetRenderCore();
		Check(core != nullptr, "RenderCore null");
		Check(engine->GetScene()->Load(scenePath.c_str()), "Failed to load scene");

		while (KRenderGlobal::MeshSDFManager.GetPendingBakeCount() > 0u)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}

		IKRenderer::OnWindowRenderCallback renderCB = [core](IKRenderer* renderer, uint32_t)
		{
			renderer->SetSceneCamera(core->GetRenderScene(), core->GetCamera());
			renderer->SetCameraCubeDisplay(false);
			KRenderGlobal::Renderer.SetUIOverlay(nullptr);
		};
		KRenderGlobal::Renderer.SetCallback(core->GetMainWindow(), &renderCB);

		KCamera* cam = core->GetCamera();
		cam->SetPerspective(cam->GetFov(), static_cast<float>(W) / static_cast<float>(H), cam->GetNear(), cam->GetFar());

		std::vector<IKEntity*> ents;
		core->GetRenderScene()->GetAllEntities(ents);
		KAABBBox sceneBound;
		for (IKEntity* e : ents)
		{
			KAABBBox wb;
			if (e->GetBound(wb)) sceneBound = sceneBound.Merge(wb);
		}
		const glm::vec3 ctr = sceneBound.IsDefault() ? sceneBound.GetCenter() : glm::vec3(0.0f);
		const glm::vec3 ext = sceneBound.IsDefault() ? sceneBound.GetExtend() : glm::vec3(200.0f);
		std::printf("[MoveStress] Scene=%s ext=(%.1f,%.1f,%.1f) Fog=%d GI=%d GPUScene=%d\n",
			scenePath.c_str(), ext.x, ext.y, ext.z,
			KRenderGlobal::VolumetricFog.GetEnable() ? 1 : 0,
			static_cast<int>(KRenderGlobal::GIMethod),
			enableGPUScene ? 1 : 0);
		std::fflush(stdout);

		// Warmup at start pose
		const glm::vec3 streetBase = ctr + glm::vec3(-ext.x * 0.25f, -ext.y * 0.12f, -ext.z * 0.20f);
		cam->SetPosition(streetBase);
		cam->LookAt(ctr + glm::vec3(ext.x * 0.25f, -ext.y * 0.12f, ext.z * 0.20f), glm::vec3(0.0f, 1.0f, 0.0f));
		Check(KRenderApplication::RunHeadless(*core, 16, nullptr), "Warmup");

		struct FrameSample
		{
			uint32_t frame = 0;
			double ms = 0.0;
			uint64_t sdfVoxels = 0;
			uint32_t sdfRegions = 0;
			uint32_t giInvBoxes = 0;
			glm::vec3 pos = glm::vec3(0.0f);
		};

		auto runPattern = [&](const char* name, uint32_t frames, const std::function<void(uint32_t)>& updateCam)
		{
			// 8 warmup frames at frame 0 of pattern
			updateCam(0);
			Check(KRenderApplication::RunHeadless(*core, 8, nullptr), name);

			std::vector<FrameSample> samples;
			samples.reserve(frames);
			uint32_t f = 0;
			auto tPrev = std::chrono::steady_clock::now();
			bool firstTick = true;

			Check(KRenderApplication::RunHeadless(*core, frames, nullptr, [&]()
			{
				const auto now = std::chrono::steady_clock::now();
				if (!firstTick)
				{
					FrameSample s;
					s.frame = f - 1;
					s.ms = std::chrono::duration<double, std::milli>(now - tPrev).count();
					s.sdfVoxels = KRenderGlobal::GlobalSDFClipmap.GetLastFrameDirtyVoxels();
					s.sdfRegions = KRenderGlobal::GlobalSDFClipmap.GetLastFrameDirtyRegions();
					s.giInvBoxes = KRenderGlobal::SDFGI.GetLastFrameInvalidatedBoxes();
					s.pos = cam->GetPosition();
					samples.push_back(s);
				}
				firstTick = false;
				tPrev = now;
				updateCam(f++);
			}), name);

			if (samples.empty()) return;
			std::vector<double> sorted;
			sorted.reserve(samples.size());
			double sum = 0.0;
			uint32_t over5 = 0, over67 = 0, over10 = 0;
			for (const auto& s : samples)
			{
				sorted.push_back(s.ms);
				sum += s.ms;
				if (s.ms > 5.0) ++over5;
				if (s.ms > 6.67) ++over67;
				if (s.ms > 10.0) ++over10;
			}
			std::sort(sorted.begin(), sorted.end());
			const auto pct = [&](double p) -> double
			{
				size_t idx = std::min(sorted.size() - 1, static_cast<size_t>(std::floor(p * (sorted.size() - 1))));
				return sorted[idx];
			};
			const double avg = sum / samples.size();
			std::printf("[MoveStress] %-26s (%3zu f): Avg=%5.2fms(%5.1fFPS) P50=%5.2f P95=%5.2f P99=%5.2f Max=%6.2fms | >5ms:%2u >6.7ms:%2u >10ms:%2u\n",
				name, samples.size(), avg, 1000.0 / avg, pct(0.50), pct(0.95), pct(0.99), sorted.back(),
				over5, over67, over10);

			// Print top 5 worst spike frames
			std::vector<FrameSample> worst = samples;
			std::sort(worst.begin(), worst.end(), [](const FrameSample& a, const FrameSample& b) { return a.ms > b.ms; });
			const size_t topN = std::min<size_t>(5, worst.size());
			for (size_t i = 0; i < topN; ++i)
			{
				const auto& w = worst[i];
				if (w.ms <= 5.0) break;
				std::printf("    spike #%zu: f=%3u ms=%6.2f sdfVox=%7llu sdfReg=%2u giInv=%2u pos=(%.1f,%.1f,%.1f)\n",
					i + 1, w.frame, w.ms,
					static_cast<unsigned long long>(w.sdfVoxels), w.sdfRegions, w.giInvBoxes,
					w.pos.x, w.pos.y, w.pos.z);
			}
			std::fflush(stdout);
		};

		// 1. Stationary reference at street level
		runPattern("1. Street_Stationary", 60, [&](uint32_t)
		{
			cam->SetPosition(streetBase);
			cam->LookAt(ctr + glm::vec3(ext.x * 0.25f, -ext.y * 0.12f, ext.z * 0.20f), glm::vec3(0.0f, 1.0f, 0.0f));
		});

		// 2. Street walk + smooth 360 yaw pan
		runPattern("2. Street_Walk_Pan360", 120, [&](uint32_t f)
		{
			const float t = float(f) / 120.0f;
			const float angle = t * 6.2831853f;
			const glm::vec3 p = ctr + glm::vec3(
				std::cos(angle) * ext.x * 0.22f,
				-ext.y * 0.10f + std::sin(angle * 2.0f) * ext.y * 0.05f,
				std::sin(angle) * ext.z * 0.22f);
			const glm::vec3 lookDir = glm::vec3(std::cos(angle + 1.2f), -0.10f + 0.15f * std::sin(angle * 3.0f), std::sin(angle + 1.2f));
			cam->SetPosition(p);
			cam->LookAt(p + lookDir * (ext.x * 0.2f), glm::vec3(0.0f, 1.0f, 0.0f));
		});

		// 3. Fast sprint straight across entire map (forces CSM + GlobalSDF scroll slices + LOD changes!)
		runPattern("3. Fast_CrossMap_Sprint", 120, [&](uint32_t f)
		{
			const float t = float(f) / 119.0f;
			const glm::vec3 p0 = ctr + glm::vec3(-ext.x * 0.42f, ext.y * 0.08f, -ext.z * 0.42f);
			const glm::vec3 p1 = ctr + glm::vec3( ext.x * 0.42f, ext.y * 0.12f,  ext.z * 0.42f);
			const glm::vec3 p = glm::mix(p0, p1, t);
			const float yaw = 0.785f + std::sin(t * 9.0f) * 0.8f;
			const glm::vec3 dir = glm::vec3(std::cos(yaw), -0.18f, std::sin(yaw));
			cam->SetPosition(p);
			cam->LookAt(p + dir * (ext.x * 0.2f), glm::vec3(0.0f, 1.0f, 0.0f));
		});

		// 4. Rapid whip-pan 360° flicks (tests SSR RT fallback, TAA/RTAO/SDFGI disocclusion, frustum flip)
		runPattern("4. Rapid_WhipPan_360", 90, [&](uint32_t f)
		{
			const float angle = float(f) * 0.22f; // ~12.6 deg/frame = 360° every 28 frames!
			const glm::vec3 p = ctr + glm::vec3(ext.x * 0.08f, ext.y * 0.05f, ext.z * 0.08f);
			const glm::vec3 dir = glm::vec3(std::cos(angle), -0.05f + 0.25f * std::sin(angle * 0.5f), std::sin(angle));
			cam->SetPosition(p);
			cam->LookAt(p + dir * (ext.x * 0.2f), glm::vec3(0.0f, 1.0f, 0.0f));
		});

		KRenderGlobal::Renderer.RemoveCallback(core->GetMainWindow());
		engine->GetScene()->Clear();
		engine->Wait();
		engine->UnInit();
		KEngineGlobal::DestroyEngine();
	}

	void ProfileScene(const std::string& scenePath, bool enableGPUScene, const std::string& outDir, bool diagOnly)
	{
		constexpr uint32_t W = 1280;
		constexpr uint32_t H = 720;

		KRenderGlobal::EnableAsyncShaderCompile = false;
		KRenderGlobal::EnableGPUScene = enableGPUScene;
		KEngineGlobal::CreateEngine();
		auto engine = KEngineGlobal::Engine;
		Check(engine != nullptr, "CreateEngine failed");

		KEngineOptions options;
		options.window.type = KEngineOptions::WindowInitializeInformation::TYPE_DEFAULT;
		options.window.width = W;
		options.window.height = H;
		auto window = CreateRenderWindow(RENDER_WINDOW_HEADLESS);
		Check(window != nullptr && engine->Init(std::move(window), options), "Engine headless Init failed");

		auto core = engine->GetRenderCore();
		Check(core != nullptr, "RenderCore null");
		Check(engine->GetScene()->Load(scenePath.c_str()), "Failed to load scene");

		// Wait if async SDF bake was triggered so profiling includes resident SDF.
		while (KRenderGlobal::MeshSDFManager.GetPendingBakeCount() > 0u)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}

		IKRenderer::OnWindowRenderCallback renderCB = [core](IKRenderer* renderer, uint32_t)
		{
			renderer->SetSceneCamera(core->GetRenderScene(), core->GetCamera());
			renderer->SetCameraCubeDisplay(false);
			KRenderGlobal::Renderer.SetUIOverlay(nullptr);
		};
		KRenderGlobal::Renderer.SetCallback(core->GetMainWindow(), &renderCB);

		KCamera* cam = core->GetCamera();
		cam->SetPerspective(cam->GetFov(), static_cast<float>(W) / static_cast<float>(H), cam->GetNear(), cam->GetFar());

		// Print entity bounds and camera info
		{
			std::vector<IKEntity*> ents;
			core->GetRenderScene()->GetAllEntities(ents);
			for (IKEntity* e : ents)
			{
				KAABBBox wb;
				if (e->GetBound(wb))
				{
					std::printf("[Profile] Entity bound=(%.1f,%.1f,%.1f)..(%.1f,%.1f,%.1f) ext=(%.1f,%.1f,%.1f)\n",
						wb.GetMin().x, wb.GetMin().y, wb.GetMin().z,
						wb.GetMax().x, wb.GetMax().y, wb.GetMax().z,
						wb.GetExtend().x, wb.GetExtend().y, wb.GetExtend().z);
				}
			}
			const glm::vec3 p = cam->GetPosition();
			const glm::vec3 f = cam->GetForward();
			std::printf("[Profile] Cam pos=(%.2f,%.2f,%.2f) fwd=(%.3f,%.3f,%.3f) near=%.3f far=%.1f GPUScene=%d\n",
				p.x, p.y, p.z, f.x, f.y, f.z, cam->GetNear(), cam->GetFar(), enableGPUScene ? 1 : 0);
			std::fflush(stdout);
		}

		// Warmup
		Check(KRenderApplication::RunHeadless(*core, 10, nullptr), "Warmup");

		// Save diagnostic views if outDir given
		if (!outDir.empty())
		{
			auto saveView = [&](const char* name, DeferredRenderDebug dbg)
			{
				KRenderGlobal::DeferredRenderer.SetDebugOption(dbg);
				const std::string p = outDir + "/" + name;
				Check(KRenderApplication::RunHeadless(*core, 6, p.c_str()), name);
			};
			saveView("prof_full.png", DRD_NONE);
			saveView("prof_direct.png", DRD_DIRECT);
			saveView("prof_unshadowed.png", DRD_DIRECTLIGHT);
			saveView("prof_nol.png", DRD_NOL);
			saveView("prof_indirect.png", DRD_INDIRECT);
			saveView("prof_ao.png", DRD_AO);
			KRenderGlobal::DeferredRenderer.SetDebugOption(DRD_NONE);

			// Read back CSM final mask (PF_R8_UNORM) to inspect shadow mask directly!
			{
				auto dumpR8Target = [&](IKRenderTargetPtr rt, const char* filename)
				{
					if (!rt || !rt->GetFrameBuffer()) return;
					std::vector<uint8_t> r8;
					uint32_t rw = 0, rh = 0;
					ENQUEUE_RENDER_COMMAND(ReadShadowMask)([&]()
					{
						IKFrameBufferPtr src = rt->GetFrameBuffer();
						rw = src->GetWidth();
						rh = src->GetHeight();
						IKRenderTargetPtr rb;
						core->GetRenderDevice()->CreateRenderTarget(rb);
						if (rb->InitFromReadback(rw, rh, 1, 1, PF_R8_UNORM) &&
							src->CopyToReadback(rb->GetFrameBuffer().get()))
						{
							r8.resize(size_t(rw) * rh);
							rb->GetFrameBuffer()->Readback(r8.data(), r8.size());
						}
						rb->UnInit();
					});
					FLUSH_RENDER_COMMAND();
					if (!r8.empty())
					{
						uint64_t zeroCnt = 0, fullCnt = 0, sum = 0;
						for (uint8_t v : r8) { if (v < 8) ++zeroCnt; if (v > 247) ++fullCnt; sum += v; }
						std::printf("[Profile] %s (%ux%u): mean=%.3f zero=%.1f%% lit=%.1f%%\n",
							filename, rw, rh, (double)sum / (255.0 * r8.size()),
							100.0 * zeroCnt / r8.size(), 100.0 * fullCnt / r8.size());
						KCodecResult img;
						img.eFormat = PF_R8G8B8A8_UNORM;
						img.uWidth = rw;
						img.uHeight = rh;
						img.pData = KImageDataPtr(KNEW KImageData(size_t(rw) * rh * 4));
						uint8_t* dst = reinterpret_cast<uint8_t*>(img.pData->GetData());
						for (size_t i = 0; i < r8.size(); ++i)
						{
							dst[i * 4 + 0] = r8[i];
							dst[i * 4 + 1] = r8[i];
							dst[i * 4 + 2] = r8[i];
							dst[i * 4 + 3] = 255;
						}
						KSubImageInfo sub{};
						sub.uWidth = rw; sub.uHeight = rh; sub.uSize = img.pData->GetSize();
						img.pData->GetSubImageInfo().push_back(sub);
						const std::string p = outDir + "/" + filename;
						if (IKCodecPtr codec = KCodec::GetCodec(p.c_str())) codec->Save(img, p.c_str());
					}
				};
				dumpR8Target(KRenderGlobal::CascadedShadowMap.GetFinalMask(), "prof_shadowmask.png");
			}

			// Also inspect GPUScene & CSM stats
			const auto gpuView = KRenderGlobal::GPUScene.GetComputeResourceView();
			uint64_t baseTris = 0;
			KRenderGlobal::GPUScene.ReadBasePassTriangles(baseTris);
			std::printf("[Profile] GPUScene valid=%d instances=%u meshStates=%u materials=%u baseTris=%llu\n",
				gpuView.valid ? 1 : 0, gpuView.instanceCount, gpuView.meshStateCount, gpuView.materialCount,
				static_cast<unsigned long long>(baseTris));
			for (uint32_t c = 0; c < KRenderGlobal::CascadedShadowMap.GetNumCascaded(); ++c)
			{
				uint64_t stTris = 0, dyTris = 0;
				KRenderGlobal::GPUScene.ReadShadowPassTriangles(c, true, stTris);
				KRenderGlobal::GPUScene.ReadShadowPassTriangles(c, false, dyTris);
				std::printf("[Profile] CSM cascade %u: staticTris=%llu dynamicTris=%llu shadowRange=%.1f\n",
					c, static_cast<unsigned long long>(stTris), static_cast<unsigned long long>(dyTris),
					KRenderGlobal::CascadedShadowMap.GetShadowRange());
			}
			std::fflush(stdout);

			// Also capture street-level views & top-down overview inside CS2 Inferno
			std::vector<IKEntity*> ents;
			core->GetRenderScene()->GetAllEntities(ents);
			KAABBBox sceneBound;
			for (IKEntity* e : ents)
			{
				KAABBBox wb;
				if (e->GetBound(wb)) sceneBound = sceneBound.Merge(wb);
			}
			if (sceneBound.IsDefault())
			{
				const glm::vec3 savedPos = cam->GetPosition();
				const glm::vec3 savedFwd = cam->GetForward();
				const glm::vec3 ext = sceneBound.GetExtend();
				const glm::vec3 ctr = sceneBound.GetCenter();
				// High overview close to town (so town fills frame and we see all shadows clearly!)
				const glm::vec3 closePos = ctr + glm::vec3(ext.x * 0.45f, ext.y * 2.2f, ext.z * 0.55f);
				cam->SetPosition(closePos);
				cam->LookAt(ctr, glm::vec3(0.0f, 1.0f, 0.0f));
				KRenderGlobal::CascadedShadowMap.InvalidateStatic();
				Check(KRenderApplication::RunHeadless(*core, 8, nullptr), "CloseWarmup");
				saveView("close_full.png", DRD_NONE);
				saveView("close_direct.png", DRD_DIRECT);
				saveView("close_unshadowed.png", DRD_DIRECTLIGHT);
				KRenderGlobal::DeferredRenderer.SetDebugOption(DRD_NONE);
				// Also dump shadow mask for close view!
				{
					IKRenderTargetPtr rt = KRenderGlobal::CascadedShadowMap.GetFinalMask();
					if (rt && rt->GetFrameBuffer())
					{
						std::vector<uint8_t> r8;
						uint32_t rw = 0, rh = 0;
						ENQUEUE_RENDER_COMMAND(ReadCloseShadowMask)([&]()
						{
							IKFrameBufferPtr src = rt->GetFrameBuffer();
							rw = src->GetWidth(); rh = src->GetHeight();
							IKRenderTargetPtr rb;
							core->GetRenderDevice()->CreateRenderTarget(rb);
							if (rb->InitFromReadback(rw, rh, 1, 1, PF_R8_UNORM) &&
								src->CopyToReadback(rb->GetFrameBuffer().get()))
							{
								r8.resize(size_t(rw) * rh);
								rb->GetFrameBuffer()->Readback(r8.data(), r8.size());
							}
							rb->UnInit();
						});
						FLUSH_RENDER_COMMAND();
						if (!r8.empty())
						{
							KCodecResult img;
							img.eFormat = PF_R8G8B8A8_UNORM; img.uWidth = rw; img.uHeight = rh;
							img.pData = KImageDataPtr(KNEW KImageData(size_t(rw) * rh * 4));
							uint8_t* dst = reinterpret_cast<uint8_t*>(img.pData->GetData());
							for (size_t i = 0; i < r8.size(); ++i)
							{
								dst[i * 4 + 0] = r8[i]; dst[i * 4 + 1] = r8[i]; dst[i * 4 + 2] = r8[i]; dst[i * 4 + 3] = 255;
							}
							KSubImageInfo sub{};
							sub.uWidth = rw; sub.uHeight = rh; sub.uSize = img.pData->GetSize();
							img.pData->GetSubImageInfo().push_back(sub);
							const std::string p = outDir + "/close_shadowmask.png";
							if (IKCodecPtr codec = KCodec::GetCodec(p.c_str())) codec->Save(img, p.c_str());
						}
					}
				}
				cam->SetPosition(savedPos);
				cam->LookAt(savedPos + savedFwd * 100.0f, glm::vec3(0.0f, 1.0f, 0.0f));
				KRenderGlobal::CascadedShadowMap.InvalidateStatic();
				Check(KRenderApplication::RunHeadless(*core, 4, nullptr), "RestoreWarmup");
			}
		}

		if (diagOnly)
		{
			KRenderGlobal::Renderer.RemoveCallback(core->GetMainWindow());
			engine->GetScene()->Clear();
			engine->Wait();
			engine->UnInit();
			KEngineGlobal::DestroyEngine();
			return;
		}

		auto measure = [&](const char* label, uint32_t frames, bool moveCam) -> double
		{
			const glm::vec3 basePos = cam->GetPosition();
			const glm::vec3 baseFwd = cam->GetForward();
			const glm::vec3 right = glm::normalize(glm::cross(baseFwd, glm::vec3(0.0f, 1.0f, 0.0f)));
			// Warmup 4 frames in this config
			Check(KRenderApplication::RunHeadless(*core, 4, nullptr), label);
			KRenderGlobal::RenderDevice->Wait();
			const auto t0 = std::chrono::steady_clock::now();
			uint32_t step = 0;
			Check(KRenderApplication::RunHeadless(*core, frames, nullptr, [&]()
			{
				if (moveCam)
				{
					++step;
					const float t = static_cast<float>(step) * 0.25f;
					const glm::vec3 p = basePos + right * (std::sin(t) * 25.0f) + baseFwd * (std::cos(t) * 15.0f);
					cam->SetPosition(p);
					cam->LookAt(p + baseFwd * 100.0f + right * (std::sin(t * 0.7f) * 20.0f), glm::vec3(0.0f, 1.0f, 0.0f));
				}
			}), label);
			KRenderGlobal::RenderDevice->Wait();
			const auto t1 = std::chrono::steady_clock::now();
			if (moveCam)
			{
				cam->SetPosition(basePos);
				cam->LookAt(basePos + baseFwd * 100.0f, glm::vec3(0.0f, 1.0f, 0.0f));
			}
			const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count() / static_cast<double>(frames);
			std::printf("[Profile] %-34s : %6.2f ms (%6.1f FPS)\n", label, ms, (ms > 1e-4) ? (1000.0 / ms) : 0.0);
			std::fflush(stdout);
			return ms;
		};

		const uint32_t N = 24;
		measure("1. Baseline_AllOn (static)", N, false);
		measure("2. Baseline_AllOn (moving)", N, true);

		// Disable VolumetricFog
		KRenderGlobal::VolumetricFog.GetEnable() = false;
		measure("3. NoFog (static)", N, false);
		measure("4. NoFog (moving)", N, true);

		// Toggle individual features from NoFog baseline to measure exact marginal cost:
		KRenderGlobal::GIMethod = KRenderGlobal::NONE_GI;
		KRenderGlobal::GlobalSDFClipmap.GetEnable() = false;
		measure("5. NoFog -SDFGI -GlobalSDF (static)", N, false);
		measure("6. NoFog -SDFGI -GlobalSDF (moving)", N, true);

		KRenderGlobal::GIMethod = KRenderGlobal::SDF_GI;
		KRenderGlobal::GlobalSDFClipmap.GetEnable() = true;
		KRenderGlobal::SDFGI.GetEnable() = true;

		KRenderGlobal::ScreenSpaceReflection.GetEnable() = false;
		measure("7. NoFog -Reflection (static)", N, false);
		KRenderGlobal::ScreenSpaceReflection.GetEnable() = true;

		KRenderGlobal::RTAO.GetEnable() = false;
		measure("8. NoFog -RTAO (static)", N, false);
		KRenderGlobal::RTAO.GetEnable() = true;

		KRenderGlobal::DepthOfField.GetEnable() = false;
		measure("9. NoFog -DOF (static)", N, false);
		KRenderGlobal::DepthOfField.GetEnable() = true;

		KRenderGlobal::CascadedShadowMap.GetEnable() = false;
		measure("10. NoFog -CSM (static)", N, false);
		KRenderGlobal::CascadedShadowMap.GetEnable() = true;

		// Everything off except BasePass + Deferred + TAA + HDR
		KRenderGlobal::GIMethod = KRenderGlobal::NONE_GI;
		KRenderGlobal::GlobalSDFClipmap.GetEnable() = false;
		KRenderGlobal::ScreenSpaceReflection.GetEnable() = false;
		KRenderGlobal::RTAO.GetEnable() = false;
		KRenderGlobal::DepthOfField.GetEnable() = false;
		KRenderGlobal::CascadedShadowMap.GetEnable() = false;
		measure("11. BareBasePass+Deferred+TAA+HDR", N, false);
		measure("12. BareBasePass (moving)", N, true);

		KRenderGlobal::Renderer.RemoveCallback(core->GetMainWindow());
		engine->GetScene()->Clear();
		engine->Wait();
		engine->UnInit();
		KEngineGlobal::DestroyEngine();
	}
}

int main(int argc, char** argv)
{
	try
	{
		for (int i = 1; i < argc; ++i)
		{
			if (argv[i] && std::strcmp(argv[i], "--move-stress") == 0)
			{
				std::string scenePath = "d:/KApp/Product/Scenes/Inferno-GPU.scene";
				bool gpuScene = true;
				for (int j = i + 1; j < argc; ++j)
				{
					if (argv[j] && std::strcmp(argv[j], "--no-gpu-scene") == 0) gpuScene = false;
					else if (argv[j] && argv[j][0] != '-') scenePath = argv[j];
				}
				MoveStressScene(scenePath, gpuScene);
				return 0;
			}
			if (argv[i] && std::strcmp(argv[i], "--profile-scene") == 0)
			{
				std::string scenePath = "d:/KApp/Product/Scenes/Inferno-GPU.scene";
				std::string outDir;
				bool gpuScene = true;
				bool diagOnly = false;
				for (int j = i + 1; j < argc; ++j)
				{
					if (argv[j] && std::strcmp(argv[j], "--no-gpu-scene") == 0)
					{
						gpuScene = false;
					}
					else if (argv[j] && std::strcmp(argv[j], "--diag-only") == 0)
					{
						diagOnly = true;
					}
					else if (argv[j] && std::strcmp(argv[j], "--out") == 0 && j + 1 < argc)
					{
						outDir = argv[++j];
					}
					else if (argv[j] && argv[j][0] != '-')
					{
						scenePath = argv[j];
					}
				}
				ProfileScene(scenePath, gpuScene, outDir, diagOnly);
				return 0;
			}
			if (argv[i] && std::strcmp(argv[i], "--bench-bonza") == 0)
			{
				std::string scenePath = "d:/KApp/Product/Scenes/Bonza.scene";
				bool rebake = false;
				bool singleBrick = false;
				for (int j = i + 1; j < argc; ++j)
				{
					if (argv[j] && std::strcmp(argv[j], "--rebake") == 0)
					{
						rebake = true;
					}
					else if (argv[j] && std::strcmp(argv[j], "--single-brick") == 0)
					{
						singleBrick = true;
					}
					else if (argv[j] && argv[j][0] != '-')
					{
						scenePath = argv[j];
					}
				}
				BenchBonzaScene(scenePath, rebake, singleBrick);
				return 0;
			}
		}

		const std::string objPath = (argc > 1 && argv[1] && argv[1][0]) ? argv[1] : "mesh_sdf_fixture.obj";
		const bool runGpu = (argc > 2 && argv[2] && std::strcmp(argv[2], "--gpu") == 0);
		TestHalfFloatConversion();
		TestClosedSphereSDF();
		TestNonUniformBoxSDF();
		TestSingleSidedWallNoNegativeLeak();
		TestOpenHoledBoxSignRobustness();
		TestSidecarCacheAndBakeSDF(objPath);
		TestClipmapGrid();
		if (runGpu)
		{
			TestGlobalSDFGpu(objPath + ".gpu.obj");
		}
		std::printf("[MeshSDFTests] ALL PASSED\n");
		return 0;
	}
	catch (const std::exception& e)
	{
		std::fprintf(stderr, "[MeshSDFTests] FAILED: %s\n", e.what());
		return 1;
	}
}
