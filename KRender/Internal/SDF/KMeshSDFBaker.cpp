#include "KMeshSDFBaker.h"
#include "Internal/Asset/KMesh.h"
#include "Internal/Asset/KMeshSidecarUtil.h"
#include "Internal/KRenderGlobal.h"
#include "Internal/KVertexDefinition.h"
#include "KBase/Interface/IKLog.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <thread>
#include <unordered_map>

#define SDF_SAFE_LOG(fmt, ...) \
	do \
	{ \
		if (KLog::Logger) { KG_LOG(LM_RENDER, fmt, __VA_ARGS__); } \
		else { std::fprintf(stderr, fmt "\n", __VA_ARGS__); std::fflush(stderr); } \
	} while (0)

namespace
{
	// Exception-safe parallel helper: joins all spawned threads via RAII and catches worker exceptions so std::terminate() is never triggered.
	template<typename Fn>
	bool RunParallelThreads(uint32_t workerCount, Fn&& workerFn)
	{
		std::atomic<bool> failed(false);
		std::vector<std::thread> threads;
		threads.reserve(workerCount);
		struct JoinGuard
		{
			std::vector<std::thread>& list;
			~JoinGuard()
			{
				for (std::thread& t : list)
				{
					if (t.joinable()) t.join();
				}
			}
		} guard{ threads };

		try
		{
			for (uint32_t i = 0; i < workerCount; ++i)
			{
				threads.emplace_back([i, &workerFn, &failed]()
				{
					try
					{
						workerFn(i);
					}
					catch (...)
					{
						failed.store(true, std::memory_order_relaxed);
					}
				});
			}
		}
		catch (...)
		{
			failed.store(true, std::memory_order_relaxed);
		}
		for (std::thread& t : threads)
		{
			if (t.joinable()) t.join();
		}
		return !failed.load(std::memory_order_relaxed);
	}

	struct BakedTriangle
	{
		glm::vec3 v0;
		glm::vec3 v1;
		glm::vec3 v2;
		glm::vec3 e1;
		glm::vec3 e2;
		glm::vec3 normal;
		glm::vec3 centroid;
		glm::vec3 bmin;
		glm::vec3 bmax;
	};

	struct BVHNode
	{
		glm::vec3 bmin = glm::vec3(0.0f);
		glm::vec3 bmax = glm::vec3(0.0f);
		uint32_t leftOrFirst = 0;
		uint32_t count = 0; // > 0 means leaf node
	};

	bool IsFiniteVec3(const glm::vec3& v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
	}

	float AABBDistanceSq(const glm::vec3& p, const glm::vec3& bmin, const glm::vec3& bmax)
	{
		const glm::vec3 d = glm::max(glm::max(bmin - p, glm::vec3(0.0f)), p - bmax);
		return glm::dot(d, d);
	}

	// Christer Ericson, Real-Time Collision Detection, Section 5.1.5 (exact Voronoi region closest point).
	float PointTriangleClosest(const glm::vec3& p, const BakedTriangle& tri, glm::vec3& outClosest)
	{
		const glm::vec3& a = tri.v0;
		const glm::vec3& ab = tri.e1;
		const glm::vec3& ac = tri.e2;
		const glm::vec3 ap = p - a;

		const float d1 = glm::dot(ab, ap);
		const float d2 = glm::dot(ac, ap);
		if (d1 <= 0.0f && d2 <= 0.0f)
		{
			outClosest = a;
			return glm::dot(ap, ap); // Vertex A
		}

		const glm::vec3 bp = p - tri.v1;
		const float d3 = glm::dot(ab, bp);
		const float d4 = glm::dot(ac, bp);
		if (d3 >= 0.0f && d4 <= d3)
		{
			outClosest = tri.v1;
			return glm::dot(bp, bp); // Vertex B
		}

		const float vc = d1 * d4 - d3 * d2;
		if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
		{
			const float v = d1 / (d1 - d3);
			outClosest = a + v * ab;
			const glm::vec3 diff = p - outClosest;
			return glm::dot(diff, diff); // Edge AB
		}

		const glm::vec3 cp = p - tri.v2;
		const float d5 = glm::dot(ab, cp);
		const float d6 = glm::dot(ac, cp);
		if (d6 >= 0.0f && d5 <= d6)
		{
			outClosest = tri.v2;
			return glm::dot(cp, cp); // Vertex C
		}

		const float vb = d5 * d2 - d1 * d6;
		if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
		{
			const float w = d2 / (d2 - d6);
			outClosest = a + w * ac;
			const glm::vec3 diff = p - outClosest;
			return glm::dot(diff, diff); // Edge AC
		}

		const float va = d3 * d6 - d5 * d4;
		if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
		{
			const float denom = (d4 - d3) + (d5 - d6);
			const float w = (d4 - d3) / denom;
			outClosest = tri.v1 + w * (tri.v2 - tri.v1);
			const glm::vec3 diff = p - outClosest;
			return glm::dot(diff, diff); // Edge BC
		}

		const float denom = 1.0f / (va + vb + vc);
		const float v = vb * denom;
		const float w = vc * denom;
		outClosest = a + ab * v + ac * w;
		const glm::vec3 diff = p - outClosest;
		return glm::dot(diff, diff); // Face interior
	}

	bool RayIntersectsAABB(
		const glm::vec3& origin,
		const glm::vec3& invDir,
		const glm::vec3& bmin,
		const glm::vec3& bmax,
		float maxT,
		float& outTNear)
	{
		const glm::vec3 t0 = (bmin - origin) * invDir;
		const glm::vec3 t1 = (bmax - origin) * invDir;
		const glm::vec3 tMin = glm::min(t0, t1);
		const glm::vec3 tMax = glm::max(t0, t1);
		const float tNear = std::max(0.0f, std::max(tMin.x, std::max(tMin.y, tMin.z)));
		const float tFar = std::min(maxT, std::min(tMax.x, std::min(tMax.y, tMax.z)));
		outTNear = tNear;
		return tNear <= tFar;
	}

	bool RayIntersectsTriangle(
		const glm::vec3& origin,
		const glm::vec3& dir,
		const BakedTriangle& tri,
		float maxT,
		float& outT,
		bool& outBackface)
	{
		const glm::vec3 h = glm::cross(dir, tri.e2);
		const float a = glm::dot(tri.e1, h);
		if (std::abs(a) < 1e-9f)
		{
			return false;
		}
		const float f = 1.0f / a;
		const glm::vec3 s = origin - tri.v0;
		const float u = f * glm::dot(s, h);
		if (u < -1e-6f || u > 1.0f + 1e-6f)
		{
			return false;
		}
		const glm::vec3 q = glm::cross(s, tri.e1);
		const float v = f * glm::dot(dir, q);
		if (v < -1e-6f || u + v > 1.0f + 1e-6f)
		{
			return false;
		}
		const float t = f * glm::dot(tri.e2, q);
		if (t > 1e-6f && t < maxT)
		{
			outT = t;
			outBackface = glm::dot(dir, tri.normal) > 0.0f;
			return true;
		}
		return false;
	}

	class TriangleBVH
	{
	public:
		std::vector<BakedTriangle> triangles;
		std::vector<uint32_t> triIndices;
		std::vector<BVHNode> nodes;

		bool Build(
			const std::vector<glm::vec3>& positions,
			const std::vector<uint32_t>& indices,
			glm::vec3& outBoundsMin,
			glm::vec3& outBoundsMax,
			uint32_t numThreads = 1u,
			const std::atomic<bool>* cancel = nullptr)
		{
			triangles.clear();
			triIndices.clear();
			nodes.clear();

			const size_t triCount = indices.size() / 3;
			if (triCount == 0 || positions.empty())
			{
				return false;
			}

			const uint32_t workers = std::max(1u, numThreads);
			glm::vec3 globalMin(std::numeric_limits<float>::max());
			glm::vec3 globalMax(-std::numeric_limits<float>::max());

			auto buildRange = [&](size_t beginTri, size_t endTri, std::vector<BakedTriangle>& dst, glm::vec3& bMin, glm::vec3& bMax)
			{
				dst.reserve(endTri - beginTri);
				for (size_t i = beginTri; i < endTri; ++i)
				{
					if ((i & 4095u) == 0u && cancel && cancel->load(std::memory_order_relaxed))
					{
						return;
					}
					const uint32_t i0 = indices[i * 3 + 0];
					const uint32_t i1 = indices[i * 3 + 1];
					const uint32_t i2 = indices[i * 3 + 2];
					if (i0 >= positions.size() || i1 >= positions.size() || i2 >= positions.size())
					{
						continue;
					}
					const glm::vec3& v0 = positions[i0];
					const glm::vec3& v1 = positions[i1];
					const glm::vec3& v2 = positions[i2];
					if (!IsFiniteVec3(v0) || !IsFiniteVec3(v1) || !IsFiniteVec3(v2))
					{
						continue;
					}
					const glm::vec3 e1 = v1 - v0;
					const glm::vec3 e2 = v2 - v0;
					const glm::vec3 crossN = glm::cross(e1, e2);
					const float areaSq = glm::dot(crossN, crossN);
					if (!std::isfinite(areaSq) || areaSq <= 1e-18f)
					{
						continue;
					}

					BakedTriangle tri;
					tri.v0 = v0;
					tri.v1 = v1;
					tri.v2 = v2;
					tri.e1 = e1;
					tri.e2 = e2;
					tri.normal = crossN / std::sqrt(areaSq);
					tri.centroid = (v0 + v1 + v2) * (1.0f / 3.0f);
					tri.bmin = glm::min(v0, glm::min(v1, v2));
					tri.bmax = glm::max(v0, glm::max(v1, v2));

					bMin = glm::min(bMin, tri.bmin);
					bMax = glm::max(bMax, tri.bmax);
					dst.push_back(tri);
				}
			};

			if (workers <= 1u || triCount < 16384u)
			{
				buildRange(0, triCount, triangles, globalMin, globalMax);
			}
			else
			{
				const uint32_t chunks = std::min<uint32_t>(workers, static_cast<uint32_t>((triCount + 4095u) / 4096u));
				std::vector<std::vector<BakedTriangle>> localTris(chunks);
				std::vector<glm::vec3> localMins(chunks, glm::vec3(std::numeric_limits<float>::max()));
				std::vector<glm::vec3> localMaxs(chunks, glm::vec3(-std::numeric_limits<float>::max()));
				if (!RunParallelThreads(chunks, [&](uint32_t c)
				{
					const size_t beginTri = (triCount * c) / chunks;
					const size_t endTri = (triCount * (c + 1u)) / chunks;
					buildRange(beginTri, endTri, localTris[c], localMins[c], localMaxs[c]);
				}))
				{
					return false;
				}
				if (cancel && cancel->load(std::memory_order_relaxed))
				{
					return false;
				}
				size_t totalValid = 0;
				for (uint32_t c = 0; c < chunks; ++c)
				{
					totalValid += localTris[c].size();
					if (!localTris[c].empty())
					{
						globalMin = glm::min(globalMin, localMins[c]);
						globalMax = glm::max(globalMax, localMaxs[c]);
					}
				}
				triangles.reserve(totalValid);
				for (uint32_t c = 0; c < chunks; ++c)
				{
					triangles.insert(triangles.end(), localTris[c].begin(), localTris[c].end());
					localTris[c].clear();
					localTris[c].shrink_to_fit();
				}
			}

			if (triangles.empty() || (cancel && cancel->load(std::memory_order_relaxed)))
			{
				return false;
			}

			outBoundsMin = globalMin;
			outBoundsMax = globalMax;

			triIndices.resize(triangles.size());
			for (uint32_t i = 0; i < static_cast<uint32_t>(triangles.size()); ++i)
			{
				triIndices[i] = i;
			}

			if (workers <= 1u || triangles.size() < 32768u)
			{
				nodes.reserve(triangles.size() * 2);
				nodes.emplace_back(); // Root at index 0
				BuildNodeInto(nodes, 0, 0, static_cast<uint32_t>(triangles.size()), cancel);
				return !(cancel && cancel->load(std::memory_order_relaxed));
			}

			// Parallel BVH build:
			// 1. Breadth-first split top levels in parallel across disjoint index slices until we have ~workers*2 subtrees.
			struct SubtreeTask
			{
				uint32_t nodeIdx = 0;
				uint32_t first = 0;
				uint32_t count = 0;
			};

			nodes.reserve(triangles.size() * 2);
			nodes.emplace_back(); // Root at index 0
			std::vector<SubtreeTask> frontier;
			frontier.push_back({ 0u, 0u, static_cast<uint32_t>(triangles.size()) });

			const uint32_t targetSubtrees = std::min<uint32_t>(64u, std::max<uint32_t>(workers * 2u, 8u));
			while (frontier.size() < targetSubtrees)
			{
				if (cancel && cancel->load(std::memory_order_relaxed))
				{
					return false;
				}
				struct SplitOutcome
				{
					bool split = false;
					uint32_t mid = 0;
				};
				std::vector<SplitOutcome> outcomes(frontier.size());
				auto splitOne = [&](size_t idx)
				{
					const SubtreeTask& task = frontier[idx];
					glm::vec3 bmin(std::numeric_limits<float>::max());
					glm::vec3 bmax(-std::numeric_limits<float>::max());
					glm::vec3 cmin(std::numeric_limits<float>::max());
					glm::vec3 cmax(-std::numeric_limits<float>::max());
					for (uint32_t i = 0; i < task.count; ++i)
					{
						const BakedTriangle& tri = triangles[triIndices[task.first + i]];
						bmin = glm::min(bmin, tri.bmin);
						bmax = glm::max(bmax, tri.bmax);
						cmin = glm::min(cmin, tri.centroid);
						cmax = glm::max(cmax, tri.centroid);
					}
					nodes[task.nodeIdx].bmin = bmin;
					nodes[task.nodeIdx].bmax = bmax;
					if (task.count <= LEAF_TRIANGLE_LIMIT)
					{
						nodes[task.nodeIdx].leftOrFirst = task.first;
						nodes[task.nodeIdx].count = task.count;
						return;
					}
					const glm::vec3 cExtent = cmax - cmin;
					int axis = 0;
					if (cExtent.y > cExtent.x) axis = 1;
					if (cExtent.z > cExtent[axis]) axis = 2;
					if (cExtent[axis] <= 1e-7f)
					{
						nodes[task.nodeIdx].leftOrFirst = task.first;
						nodes[task.nodeIdx].count = task.count;
						return;
					}
					const uint32_t mid = task.first + task.count / 2;
					std::nth_element(
						triIndices.begin() + task.first,
						triIndices.begin() + mid,
						triIndices.begin() + task.first + task.count,
						[this, axis](uint32_t a, uint32_t b)
						{
							return triangles[a].centroid[axis] < triangles[b].centroid[axis];
						});
					outcomes[idx].split = true;
					outcomes[idx].mid = mid;
				};

				const uint32_t splitWorkers = std::min<uint32_t>(workers, static_cast<uint32_t>(frontier.size()));
				if (splitWorkers <= 1u)
				{
					for (size_t i = 0; i < frontier.size(); ++i) splitOne(i);
				}
				else
				{
					std::atomic<size_t> nextSplit(0);
					if (!RunParallelThreads(splitWorkers, [&](uint32_t)
					{
						while (true)
						{
							const size_t i = nextSplit.fetch_add(1u, std::memory_order_relaxed);
							if (i >= frontier.size()) break;
							splitOne(i);
						}
					}))
					{
						return false;
					}
				}

				std::vector<SubtreeTask> nextFrontier;
				nextFrontier.reserve(frontier.size() * 2);
				for (size_t i = 0; i < frontier.size(); ++i)
				{
					if (!outcomes[i].split)
					{
						continue;
					}
					const SubtreeTask& task = frontier[i];
					const uint32_t leftIdx = static_cast<uint32_t>(nodes.size());
					nodes.emplace_back();
					nodes.emplace_back();
					nodes[task.nodeIdx].leftOrFirst = leftIdx;
					nodes[task.nodeIdx].count = 0;
					nextFrontier.push_back({ leftIdx, task.first, outcomes[i].mid - task.first });
					nextFrontier.push_back({ leftIdx + 1u, outcomes[i].mid, task.first + task.count - outcomes[i].mid });
				}
				if (nextFrontier.empty())
				{
					return true;
				}
				frontier = std::move(nextFrontier);
			}

			// 2. Build each independent subtree in parallel into its own local node buffer (zero locks).
			std::vector<std::vector<BVHNode>> subNodes(frontier.size());
			std::atomic<size_t> nextSub(0);
			const uint32_t subWorkers = std::min<uint32_t>(workers, static_cast<uint32_t>(frontier.size()));
			if (!RunParallelThreads(subWorkers, [&](uint32_t)
			{
				while (true)
				{
					if (cancel && cancel->load(std::memory_order_relaxed))
					{
						break;
					}
					const size_t si = nextSub.fetch_add(1u, std::memory_order_relaxed);
					if (si >= frontier.size())
					{
						break;
					}
					const SubtreeTask& task = frontier[si];
					auto& local = subNodes[si];
					local.reserve(static_cast<size_t>(task.count) * 2 + 1);
					local.emplace_back(); // local index 0 maps to task.nodeIdx
					BuildNodeInto(local, 0, task.first, task.count, cancel);
				}
			}))
			{
				return false;
			}
			if (cancel && cancel->load(std::memory_order_relaxed))
			{
				return false;
			}

			// 3. Linearly merge all subtree node buffers into global nodes[].
			const size_t topNodeCount = nodes.size();
			size_t extraNodes = 0;
			for (const auto& local : subNodes)
			{
				if (local.size() > 1)
				{
					extraNodes += local.size() - 1;
				}
			}
			nodes.resize(topNodeCount + extraNodes);
			uint32_t writeCursor = static_cast<uint32_t>(topNodeCount);
			for (size_t si = 0; si < frontier.size(); ++si)
			{
				const SubtreeTask& task = frontier[si];
				const auto& local = subNodes[si];
				if (local.empty())
				{
					continue;
				}
				const uint32_t childBase = writeCursor;
				BVHNode rootCopy = local[0];
				if (rootCopy.count == 0)
				{
					rootCopy.leftOrFirst = childBase + (rootCopy.leftOrFirst - 1u);
				}
				nodes[task.nodeIdx] = rootCopy;

				for (size_t j = 1; j < local.size(); ++j)
				{
					BVHNode n = local[j];
					if (n.count == 0)
					{
						n.leftOrFirst = childBase + (n.leftOrFirst - 1u);
					}
					nodes[writeCursor++] = n;
				}
				subNodes[si].clear();
				subNodes[si].shrink_to_fit();
			}
			return true;
		}

		float ClosestPointAndDistance(
			const glm::vec3& point,
			float maxSearchDist,
			glm::vec3* outClosestPoint = nullptr,
			glm::vec3* outTriNormal = nullptr) const
		{
			if (nodes.empty())
			{
				return maxSearchDist;
			}

			float bestDistSq = maxSearchDist * maxSearchDist;
			glm::vec3 bestClosest = point;
			glm::vec3 bestNormal(0.0f, 1.0f, 0.0f);
			uint32_t stack[64];
			int stackTop = 0;

			if (AABBDistanceSq(point, nodes[0].bmin, nodes[0].bmax) < bestDistSq)
			{
				stack[stackTop++] = 0;
			}

			while (stackTop > 0)
			{
				const BVHNode& node = nodes[stack[--stackTop]];
				if (AABBDistanceSq(point, node.bmin, node.bmax) >= bestDistSq)
				{
					continue;
				}
				if (node.count > 0)
				{
					for (uint32_t i = 0; i < node.count; ++i)
					{
						const BakedTriangle& tri = triangles[triIndices[node.leftOrFirst + i]];
						glm::vec3 candidate(0.0f);
						const float dSq = PointTriangleClosest(point, tri, candidate);
						if (dSq < bestDistSq)
						{
							bestDistSq = dSq;
							bestClosest = candidate;
							bestNormal = tri.normal;
						}
					}
				}
				else
				{
					const uint32_t leftIdx = node.leftOrFirst;
					const uint32_t rightIdx = leftIdx + 1u;
					const float dLeft = AABBDistanceSq(point, nodes[leftIdx].bmin, nodes[leftIdx].bmax);
					const float dRight = AABBDistanceSq(point, nodes[rightIdx].bmin, nodes[rightIdx].bmax);
					if (dLeft < dRight)
					{
						if (dRight < bestDistSq && stackTop < 64) stack[stackTop++] = rightIdx;
						if (dLeft < bestDistSq && stackTop < 64) stack[stackTop++] = leftIdx;
					}
					else
					{
						if (dLeft < bestDistSq && stackTop < 64) stack[stackTop++] = leftIdx;
						if (dRight < bestDistSq && stackTop < 64) stack[stackTop++] = rightIdx;
					}
				}
			}

			if (outClosestPoint) *outClosestPoint = bestClosest;
			if (outTriNormal) *outTriNormal = bestNormal;
			return std::sqrt(bestDistSq);
		}

		float ClosestDistance(const glm::vec3& point, float maxSearchDist) const
		{
			return ClosestPointAndDistance(point, maxSearchDist, nullptr, nullptr);
		}

		bool ClosestRayHit(const glm::vec3& origin, const glm::vec3& dir, bool& outBackface) const
		{
			if (nodes.empty())
			{
				return false;
			}

			const glm::vec3 invDir(
				std::abs(dir.x) > 1e-8f ? (1.0f / dir.x) : (dir.x < 0.0f ? -1e30f : 1e30f),
				std::abs(dir.y) > 1e-8f ? (1.0f / dir.y) : (dir.y < 0.0f ? -1e30f : 1e30f),
				std::abs(dir.z) > 1e-8f ? (1.0f / dir.z) : (dir.z < 0.0f ? -1e30f : 1e30f));

			float bestT = std::numeric_limits<float>::max();
			bool hit = false;
			bool bestBackface = false;

			uint32_t stack[64];
			int stackTop = 0;

			float rootNear = 0.0f;
			if (RayIntersectsAABB(origin, invDir, nodes[0].bmin, nodes[0].bmax, bestT, rootNear))
			{
				stack[stackTop++] = 0;
			}

			while (stackTop > 0)
			{
				const BVHNode& node = nodes[stack[--stackTop]];
				if (node.count > 0)
				{
					for (uint32_t i = 0; i < node.count; ++i)
					{
						float t = 0.0f;
						bool backface = false;
						if (RayIntersectsTriangle(origin, dir, triangles[triIndices[node.leftOrFirst + i]], bestT, t, backface))
						{
							bestT = t;
							bestBackface = backface;
							hit = true;
						}
					}
				}
				else
				{
					const uint32_t leftIdx = node.leftOrFirst;
					const uint32_t rightIdx = leftIdx + 1u;
					float tNearL = 0.0f;
					float tNearR = 0.0f;
					const bool hitL = RayIntersectsAABB(origin, invDir, nodes[leftIdx].bmin, nodes[leftIdx].bmax, bestT, tNearL);
					const bool hitR = RayIntersectsAABB(origin, invDir, nodes[rightIdx].bmin, nodes[rightIdx].bmax, bestT, tNearR);
					if (hitL && hitR)
					{
						if (tNearL < tNearR)
						{
							if (stackTop < 64) stack[stackTop++] = rightIdx;
							if (stackTop < 64) stack[stackTop++] = leftIdx;
						}
						else
						{
							if (stackTop < 64) stack[stackTop++] = leftIdx;
							if (stackTop < 64) stack[stackTop++] = rightIdx;
						}
					}
					else if (hitL)
					{
						if (stackTop < 64) stack[stackTop++] = leftIdx;
					}
					else if (hitR)
					{
						if (stackTop < 64) stack[stackTop++] = rightIdx;
					}
				}
			}

			outBackface = bestBackface;
			return hit;
		}

		bool CollectBoxTriangleBounds(
			const glm::vec3& queryMin,
			const glm::vec3& queryMax,
			glm::vec3& outClippedMin,
			glm::vec3& outClippedMax) const
		{
			if (nodes.empty())
			{
				return false;
			}
			bool found = false;
			glm::vec3 accMin(std::numeric_limits<float>::max());
			glm::vec3 accMax(-std::numeric_limits<float>::max());

			uint32_t stack[64];
			int stackTop = 0;
			stack[stackTop++] = 0u;

			while (stackTop > 0)
			{
				const BVHNode& node = nodes[stack[--stackTop]];
				if (node.bmax.x < queryMin.x || node.bmin.x > queryMax.x ||
					node.bmax.y < queryMin.y || node.bmin.y > queryMax.y ||
					node.bmax.z < queryMin.z || node.bmin.z > queryMax.z)
				{
					continue;
				}
				if (node.count > 0)
				{
					for (uint32_t i = 0; i < node.count; ++i)
					{
						const BakedTriangle& tri = triangles[triIndices[node.leftOrFirst + i]];
						if (tri.bmax.x < queryMin.x || tri.bmin.x > queryMax.x ||
							tri.bmax.y < queryMin.y || tri.bmin.y > queryMax.y ||
							tri.bmax.z < queryMin.z || tri.bmin.z > queryMax.z)
						{
							continue;
						}
						const glm::vec3 cmin = glm::max(tri.bmin, queryMin);
						const glm::vec3 cmax = glm::min(tri.bmax, queryMax);
						accMin = glm::min(accMin, cmin);
						accMax = glm::max(accMax, cmax);
						found = true;
					}
				}
				else
				{
					const uint32_t leftIdx = node.leftOrFirst;
					if (stackTop < 64) stack[stackTop++] = leftIdx + 1u;
					if (stackTop < 64) stack[stackTop++] = leftIdx;
				}
			}

			if (found)
			{
				outClippedMin = accMin;
				outClippedMax = accMax;
			}
			return found;
		}

	private:
		static constexpr uint32_t LEAF_TRIANGLE_LIMIT = 4u;

		void BuildNodeInto(std::vector<BVHNode>& dstNodes, uint32_t nodeIdx, uint32_t first, uint32_t count, const std::atomic<bool>* cancel)
		{
			if (count >= 4096u && cancel && cancel->load(std::memory_order_relaxed))
			{
				return;
			}
			glm::vec3 bmin(std::numeric_limits<float>::max());
			glm::vec3 bmax(-std::numeric_limits<float>::max());
			glm::vec3 cmin(std::numeric_limits<float>::max());
			glm::vec3 cmax(-std::numeric_limits<float>::max());

			for (uint32_t i = 0; i < count; ++i)
			{
				const BakedTriangle& tri = triangles[triIndices[first + i]];
				bmin = glm::min(bmin, tri.bmin);
				bmax = glm::max(bmax, tri.bmax);
				cmin = glm::min(cmin, tri.centroid);
				cmax = glm::max(cmax, tri.centroid);
			}

			dstNodes[nodeIdx].bmin = bmin;
			dstNodes[nodeIdx].bmax = bmax;

			if (count <= LEAF_TRIANGLE_LIMIT)
			{
				dstNodes[nodeIdx].leftOrFirst = first;
				dstNodes[nodeIdx].count = count;
				return;
			}

			const glm::vec3 cExtent = cmax - cmin;
			int axis = 0;
			if (cExtent.y > cExtent.x) axis = 1;
			if (cExtent.z > cExtent[axis]) axis = 2;

			if (cExtent[axis] <= 1e-7f)
			{
				dstNodes[nodeIdx].leftOrFirst = first;
				dstNodes[nodeIdx].count = count;
				return;
			}

			const uint32_t mid = first + count / 2;
			std::nth_element(
				triIndices.begin() + first,
				triIndices.begin() + mid,
				triIndices.begin() + first + count,
				[this, axis](uint32_t a, uint32_t b)
				{
					return triangles[a].centroid[axis] < triangles[b].centroid[axis];
				});

			const uint32_t leftIdx = static_cast<uint32_t>(dstNodes.size());
			dstNodes.emplace_back();
			dstNodes.emplace_back();
			dstNodes[nodeIdx].leftOrFirst = leftIdx;
			dstNodes[nodeIdx].count = 0;

			BuildNodeInto(dstNodes, leftIdx, first, mid - first, cancel);
			BuildNodeInto(dstNodes, leftIdx + 1u, mid, first + count - mid, cancel);
		}
	};

	std::vector<glm::vec3> BuildSignRayDirections(uint32_t count)
	{
		count = std::max(8u, count);
		std::vector<glm::vec3> dirs;
		dirs.reserve(count);
		// Deterministic Fibonacci sphere with irrational azimuth offset to avoid exact axis/edge alignments.
		constexpr float kGoldenAngle = 2.39996322972865332f;
		constexpr float kAzimuthOffset = 0.4173921f;
		for (uint32_t i = 0; i < count; ++i)
		{
			const float y = 1.0f - (2.0f * (static_cast<float>(i) + 0.5f)) / static_cast<float>(count);
			const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
			const float phi = kGoldenAngle * static_cast<float>(i) + kAzimuthOffset;
			dirs.push_back(glm::normalize(glm::vec3(std::cos(phi) * r, y, std::sin(phi) * r)));
		}
		return dirs;
	}

	size_t ComponentByteSize(AssetVertexComponent comp)
	{
		switch (comp)
		{
		case AVC_UV_2F:
		case AVC_UV2_2F:
			return sizeof(float) * 2;
		default:
			return sizeof(float) * 3;
		}
	}

	bool FindPositionStreamLayout(const KMeshRawData& source, size_t& outStreamIdx, size_t& outByteOffset, size_t& outStride)
	{
		if (source.verticesDatas.empty() || source.vertexCount == 0)
		{
			return false;
		}
		if (!source.components.empty())
		{
			for (size_t s = 0; s < source.components.size() && s < source.verticesDatas.size(); ++s)
			{
				size_t offset = 0;
				size_t posOffset = std::numeric_limits<size_t>::max();
				for (AssetVertexComponent comp : source.components[s])
				{
					if (comp == AVC_POSITION_3F && posOffset == std::numeric_limits<size_t>::max())
					{
						posOffset = offset;
					}
					offset += ComponentByteSize(comp);
				}
				if (posOffset != std::numeric_limits<size_t>::max() && offset >= sizeof(glm::vec3))
				{
					if (source.verticesDatas[s].size() >= static_cast<size_t>(source.vertexCount) * offset)
					{
						outStreamIdx = s;
						outByteOffset = posOffset;
						outStride = offset;
						return true;
					}
				}
			}
			return false;
		}

		// Standard imported asset layout: stream 0 starts with POSITION (POS_3F_NORM_3F_UV_2F).
		const size_t streamBytes = source.verticesDatas[0].size();
		if (streamBytes % source.vertexCount != 0)
		{
			return false;
		}
		const size_t stride = streamBytes / source.vertexCount;
		if (stride < sizeof(glm::vec3))
		{
			return false;
		}
		outStreamIdx = 0;
		outByteOffset = 0;
		outStride = stride;
		return true;
	}
}

namespace KMeshSDFBaker
{
	bool ExtractOpaqueTriangles(
		const KMeshRawData& source,
		std::vector<glm::vec3>& outPositions,
		std::vector<uint32_t>& outIndices)
	{
		outPositions.clear();
		outIndices.clear();

		size_t streamIdx = 0;
		size_t posOffset = 0;
		size_t stride = 0;
		if (!FindPositionStreamLayout(source, streamIdx, posOffset, stride))
		{
			return false;
		}

		const auto& posBuffer = source.verticesDatas[streamIdx];
		const size_t indexSize = source.index16Bit ? sizeof(uint16_t) : sizeof(uint32_t);
		const bool hasIndexBuffer = !source.indicesData.empty() && source.indexCount > 0;
		if (hasIndexBuffer && source.indicesData.size() < static_cast<size_t>(source.indexCount) * indexSize)
		{
			return false;
		}

		auto readPosition = [&](uint32_t vertexIndex) -> glm::vec3
		{
			glm::vec3 pos(0.0f);
			std::memcpy(&pos, posBuffer.data() + static_cast<size_t>(vertexIndex) * stride + posOffset, sizeof(glm::vec3));
			return pos;
		};

		auto readIndex = [&](uint32_t idxPos) -> uint32_t
		{
			if (source.index16Bit)
			{
				uint16_t idx = 0;
				std::memcpy(&idx, source.indicesData.data() + static_cast<size_t>(idxPos) * sizeof(uint16_t), sizeof(uint16_t));
				return idx;
			}
			uint32_t idx = 0;
			std::memcpy(&idx, source.indicesData.data() + static_cast<size_t>(idxPos) * sizeof(uint32_t), sizeof(uint32_t));
			return idx;
		};

		std::unordered_map<uint32_t, uint32_t> remap;
		auto emitVertex = [&](uint32_t sourceVertex) -> uint32_t
		{
			auto it = remap.emplace(sourceVertex, static_cast<uint32_t>(outPositions.size()));
			if (it.second)
			{
				outPositions.push_back(readPosition(sourceVertex));
			}
			return it.first->second;
		};

		for (const auto& part : source.parts)
		{
			if (part.material.alphaMode != MAM_OPAQUE)
			{
				continue;
			}
			if (part.indexCount >= 3 && hasIndexBuffer)
			{
				if (uint64_t(part.indexBase) + part.indexCount > source.indexCount)
				{
					continue;
				}
				const uint32_t triCount = part.indexCount / 3;
				for (uint32_t t = 0; t < triCount; ++t)
				{
					const uint32_t base = part.indexBase + t * 3;
					const uint32_t v0 = readIndex(base + 0);
					const uint32_t v1 = readIndex(base + 1);
					const uint32_t v2 = readIndex(base + 2);
					if (v0 >= source.vertexCount || v1 >= source.vertexCount || v2 >= source.vertexCount)
					{
						continue;
					}
					outIndices.push_back(emitVertex(v0));
					outIndices.push_back(emitVertex(v1));
					outIndices.push_back(emitVertex(v2));
				}
			}
			else if (part.indexCount == 0 && part.vertexCount >= 3)
			{
				if (uint64_t(part.vertexBase) + part.vertexCount > source.vertexCount)
				{
					continue;
				}
				const uint32_t triCount = part.vertexCount / 3;
				for (uint32_t t = 0; t < triCount; ++t)
				{
					const uint32_t base = part.vertexBase + t * 3;
					outIndices.push_back(emitVertex(base + 0));
					outIndices.push_back(emitVertex(base + 1));
					outIndices.push_back(emitVertex(base + 2));
				}
			}
		}

		return outIndices.size() >= 3 && !outPositions.empty();
	}

	bool Bake(
		const std::vector<glm::vec3>& positions,
		const std::vector<uint32_t>& indices,
		const KMeshSDFBakeConfig& config,
		KMeshSDFData& outData,
		const KMeshSDFBakeControl* control)
	{
		outData.Clear();

		const std::atomic<bool>* cancel = control ? control->cancel : nullptr;
		std::atomic<float>* progress = control ? control->progress : nullptr;
		const char* debugName = (control && control->debugName && control->debugName[0]) ? control->debugName : nullptr;
		const uint32_t detectedThreads = std::max(1u, std::thread::hardware_concurrency());
		const uint32_t hwThreads = (control && control->maxThreads > 0u)
			? std::min(detectedThreads, control->maxThreads)
			: detectedThreads;

		const auto tStart = std::chrono::steady_clock::now();
		const size_t rawTriCount = indices.size() / 3;
		const bool verboseLog = (rawTriCount >= 8192u);
		if (verboseLog)
		{
			SDF_SAFE_LOG("[MeshSDF] Baking '%s' (%zu triangles, %u threads)...",
				debugName ? debugName : "<mesh>", rawTriCount, hwThreads);
		}
		if (progress) progress->store(0.02f, std::memory_order_relaxed);

		const uint32_t maxRes = std::max(8u, std::min(128u, config.maxResolution));
		const uint32_t minRes = std::max(4u, std::min(maxRes, config.minResolution));
		const uint32_t padding = std::min(config.paddingVoxels, (maxRes > 4u) ? (maxRes / 4u) : 1u);

		TriangleBVH bvh;
		glm::vec3 tightMin(0.0f);
		glm::vec3 tightMax(0.0f);
		if (!bvh.Build(positions, indices, tightMin, tightMax, hwThreads, cancel))
		{
			return false;
		}
		if (progress) progress->store(0.25f, std::memory_order_relaxed);
		if (verboseLog)
		{
			const double bvhSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - tStart).count();
			SDF_SAFE_LOG("[MeshSDF] '%s' BVH built (%zu valid tris, %zu nodes) in %.2fs",
				debugName ? debugName : "<mesh>", bvh.triangles.size(), bvh.nodes.size(), bvhSec);
		}

		const glm::vec3 tightExtent = tightMax - tightMin;
		const float maxExtent = std::max(tightExtent.x, std::max(tightExtent.y, tightExtent.z));
		if (!std::isfinite(maxExtent) || maxExtent <= 1e-6f)
		{
			return false;
		}

		const uint32_t usableSpan = std::max(1u, maxRes - 2u * padding);
		const float singleVoxelSize = maxExtent / static_cast<float>(usableSpan);

		const std::vector<glm::vec3> signRays = BuildSignRayDirections(config.signRayCount);
		const uint32_t totalSignRays = static_cast<uint32_t>(signRays.size());
		const float backfaceCutoff = static_cast<float>(totalSignRays) * config.interiorBackfaceThreshold;

		auto isPointInside = [&](const glm::vec3& p) -> bool
		{
			if (p.x < tightMin.x || p.x > tightMax.x ||
				p.y < tightMin.y || p.y > tightMax.y ||
				p.z < tightMin.z || p.z > tightMax.z)
			{
				return false;
			}
			uint32_t backfaceHits = 0;
			for (uint32_t ri = 0; ri < totalSignRays; ++ri)
			{
				bool backface = false;
				if (bvh.ClosestRayHit(p, signRays[ri], backface) && backface)
				{
					++backfaceHits;
					if (static_cast<float>(backfaceHits) > backfaceCutoff)
					{
						return true;
					}
				}
				const uint32_t remaining = totalSignRays - 1u - ri;
				if (static_cast<float>(backfaceHits + remaining) <= backfaceCutoff)
				{
					return false;
				}
			}
			return false;
		};

		// Choose target voxel size & narrow band: compact props stay at singleVoxelSize,
		// large scenes (detected by world extent OR high triangle count so both cm-scale Bonza and m-scale cs2_inferno work)
		// use sparse bricks and auto-scale only if needed to fit maxSparseBricks.
		const bool isLargeScene =
			(config.targetVoxelSize > 0.0f && singleVoxelSize > config.targetVoxelSize * 1.15f) ||
			(bvh.triangles.size() >= 32768u);
		const float scaleAwareTarget = (config.targetVoxelSize > 0.0f)
			? std::min(config.targetVoxelSize, maxExtent / 640.0f)
			: (maxExtent / 640.0f);
		float voxelSize = isLargeScene ? std::max(1e-3f, scaleAwareTarget) : singleVoxelSize;
		const uint32_t maxBricksLimit = std::max(1u, std::min(65535u, config.maxSparseBricks));

		glm::uvec3 brickGridDim(1u);
		glm::vec3 localMin(0.0f);
		glm::vec3 localMax(0.0f);
		float maxDist = 0.0f;

		struct ActiveBrickCoord
		{
			uint32_t bx = 0;
			uint32_t by = 0;
			uint32_t bz = 0;
			uint32_t indirIndex = 0;
		};

		std::vector<uint32_t> indirection;
		std::vector<ActiveBrickCoord> activeBricks;

		auto classifyBrickGrid = [&](float candidateVoxelSize) -> bool
		{
			for (int axis = 0; axis < 3; ++axis)
			{
				const uint32_t neededVoxels = static_cast<uint32_t>(std::ceil(tightExtent[axis] / candidateVoxelSize)) + 2u * padding;
				const uint32_t clampedVoxels = isLargeScene
					? std::max(minRes, neededVoxels)
					: std::max(minRes, std::min(maxRes, neededVoxels));
				const uint32_t intervals = (clampedVoxels > 1u) ? (clampedVoxels - 1u) : 1u;
				brickGridDim[axis] = std::max(1u, (intervals + KMESH_SDF_BRICK_UNIQUE - 1u) / KMESH_SDF_BRICK_UNIQUE);
			}

			const glm::vec3 center = (tightMin + tightMax) * 0.5f;
			const glm::vec3 fullExtent = glm::vec3(brickGridDim * KMESH_SDF_BRICK_UNIQUE) * candidateVoxelSize;
			localMin = center - fullExtent * 0.5f;
			localMax = center + fullExtent * 0.5f;

			if (config.truncationVoxels > 0.0f)
			{
				maxDist = config.truncationVoxels * candidateVoxelSize;
			}
			else if (isLargeScene)
			{
				// Compact narrow band around actual geometry (sdf_update expands exact multi-brick distances past maxDist),
				// avoiding wasted empty padding bricks so large cities retain fine voxel resolution for tunnels & overpasses.
				maxDist = 3.5f * candidateVoxelSize;
			}
			else
			{
				maxDist = glm::length(fullExtent);
			}

			const size_t totalCells = static_cast<size_t>(brickGridDim.x) * brickGridDim.y * brickGridDim.z;
			indirection.assign(totalCells, KMESH_SDF_INVALID_BRICK_OUTSIDE);
			activeBricks.clear();

			const float brickSpan = static_cast<float>(KMESH_SDF_BRICK_UNIQUE) * candidateVoxelSize;
			const float brickHalfDiag = 0.866025404f * brickSpan;
			const float allocateThreshold = brickHalfDiag + maxDist;

			// Parallel classify across Z layers of the brick grid.
			std::vector<uint8_t> cellStates(totalCells, 0u); // 0=outside, 1=active, 2=inside
			std::atomic<uint32_t> nextBZ(0);
			const uint32_t workers = std::min(hwThreads, brickGridDim.z);
			auto classifyWorker = [&]()
			{
				while (true)
				{
					if (cancel && cancel->load(std::memory_order_relaxed))
					{
						break;
					}
					const uint32_t bz = nextBZ.fetch_add(1u, std::memory_order_relaxed);
					if (bz >= brickGridDim.z)
					{
						break;
					}
					const float cz = localMin.z + (static_cast<float>(bz) + 0.5f) * brickSpan;
					for (uint32_t by = 0; by < brickGridDim.y; ++by)
					{
						const float cy = localMin.y + (static_cast<float>(by) + 0.5f) * brickSpan;
						for (uint32_t bx = 0; bx < brickGridDim.x; ++bx)
						{
							const float cx = localMin.x + (static_cast<float>(bx) + 0.5f) * brickSpan;
							const glm::vec3 brickCenter(cx, cy, cz);
							const size_t cellIdx = static_cast<size_t>(bx)
								+ static_cast<size_t>(brickGridDim.x) * (static_cast<size_t>(by)
								+ static_cast<size_t>(brickGridDim.y) * static_cast<size_t>(bz));

							if (!isLargeScene && config.truncationVoxels <= 0.0f)
							{
								cellStates[cellIdx] = 1u;
							}
							else
							{
								const float dCenter = bvh.ClosestDistance(brickCenter, allocateThreshold);
								if (dCenter < allocateThreshold - 1e-4f)
								{
									cellStates[cellIdx] = 1u;
								}
								else if (isPointInside(brickCenter))
								{
									cellStates[cellIdx] = 2u;
								}
							}
						}
					}
				}
			};

			if (workers <= 1u)
			{
				classifyWorker();
			}
			else if (!RunParallelThreads(workers, [&](uint32_t) { classifyWorker(); }))
			{
				return false;
			}

			if (cancel && cancel->load(std::memory_order_relaxed))
			{
				return false;
			}

			for (uint32_t bz = 0; bz < brickGridDim.z; ++bz)
			{
				for (uint32_t by = 0; by < brickGridDim.y; ++by)
				{
					for (uint32_t bx = 0; bx < brickGridDim.x; ++bx)
					{
						const size_t cellIdx = static_cast<size_t>(bx)
							+ static_cast<size_t>(brickGridDim.x) * (static_cast<size_t>(by)
							+ static_cast<size_t>(brickGridDim.y) * static_cast<size_t>(bz));
						if (cellStates[cellIdx] == 1u)
						{
							const uint32_t brickId = static_cast<uint32_t>(activeBricks.size());
							indirection[cellIdx] = brickId;
							activeBricks.push_back({ bx, by, bz, static_cast<uint32_t>(cellIdx) });
						}
						else if (cellStates[cellIdx] == 2u)
						{
							indirection[cellIdx] = KMESH_SDF_INVALID_BRICK_INSIDE;
						}
					}
				}
			}
			return true;
		};

		constexpr uint32_t MAX_BRICK_GRID_AXIS = 512u;
		const float minAxisVoxelSize = maxExtent / static_cast<float>(MAX_BRICK_GRID_AXIS * KMESH_SDF_BRICK_UNIQUE - 2u * padding);
		voxelSize = std::max(voxelSize, minAxisVoxelSize);

		if (!classifyBrickGrid(voxelSize))
		{
			return false;
		}
		while ((activeBricks.size() > maxBricksLimit && voxelSize < singleVoxelSize * 2.0f) ||
			brickGridDim.x > MAX_BRICK_GRID_AXIS ||
			brickGridDim.y > MAX_BRICK_GRID_AXIS ||
			brickGridDim.z > MAX_BRICK_GRID_AXIS)
		{
			voxelSize *= 1.12f;
			if (!classifyBrickGrid(voxelSize))
			{
				return false;
			}
		}
		if (progress) progress->store(0.35f, std::memory_order_relaxed);

		if (activeBricks.empty())
		{
			return false;
		}

		outData.brickGridDim = brickGridDim;
		outData.dimensions = brickGridDim * KMESH_SDF_BRICK_UNIQUE + glm::uvec3(1u);
		outData.localMin = localMin;
		outData.localMax = localMax;
		outData.voxelSize = voxelSize;
		outData.maxDistance = maxDist;
		outData.flags = KMESH_SDF_FLAG_SPARSE_BRICKS;
		outData.sourceHash = KMeshSDFCache::ComputeGeometryFingerprint(positions, indices, config);
		outData.indirection = std::move(indirection);
		outData.brickDataFP16.resize(activeBricks.size() * KMESH_SDF_BRICK_VOXELS, 0u);

		const float thinBiasWorld = std::max(0.0f, config.thinSurfaceBiasVoxels) * voxelSize;
		const float thinCheckLimit = 2.5f * voxelSize;
		const float thinProbeDepth = 0.65f * voxelSize;

		std::atomic<size_t> nextBrick(0);
		std::atomic<size_t> doneBricks(0);
		std::atomic<bool> hasInterior(false);
		const uint32_t workerCount = std::min<uint32_t>(hwThreads, static_cast<uint32_t>(activeBricks.size()));

		auto bakeWorker = [&]()
		{
			bool localHasInterior = false;
			while (true)
			{
				if (cancel && cancel->load(std::memory_order_relaxed))
				{
					break;
				}
				const size_t bi = nextBrick.fetch_add(1u, std::memory_order_relaxed);
				if (bi >= activeBricks.size())
				{
					break;
				}
				const ActiveBrickCoord& bc = activeBricks[bi];
				const size_t brickBase = bi * KMESH_SDF_BRICK_VOXELS;
				const uint32_t baseX = bc.bx * KMESH_SDF_BRICK_UNIQUE;
				const uint32_t baseY = bc.by * KMESH_SDF_BRICK_UNIQUE;
				const uint32_t baseZ = bc.bz * KMESH_SDF_BRICK_UNIQUE;

				for (uint32_t lz = 0; lz < KMESH_SDF_BRICK_SIZE; ++lz)
				{
					const float pz = localMin.z + static_cast<float>(baseZ + lz) * voxelSize;
					const size_t zOff = brickBase + static_cast<size_t>(lz) * (KMESH_SDF_BRICK_SIZE * KMESH_SDF_BRICK_SIZE);

					for (uint32_t ly = 0; ly < KMESH_SDF_BRICK_SIZE; ++ly)
					{
						const float py = localMin.y + static_cast<float>(baseY + ly) * voxelSize;
						const size_t rowOff = zOff + static_cast<size_t>(ly) * KMESH_SDF_BRICK_SIZE;

						bool prevInside = false;
						float prevUnsigned = 0.0f;

						for (uint32_t lx = 0; lx < KMESH_SDF_BRICK_SIZE; ++lx)
						{
							const float px = localMin.x + static_cast<float>(baseX + lx) * voxelSize;
							const glm::vec3 p(px, py, pz);

							glm::vec3 closestPt(0.0f);
							glm::vec3 closestTriNormal(0.0f, 1.0f, 0.0f);
							const float unsignedDist = bvh.ClosestPointAndDistance(
								p, maxDist,
								(thinBiasWorld > 0.0f) ? &closestPt : nullptr,
								(thinBiasWorld > 0.0f) ? &closestTriNormal : nullptr);

							// Exact Lipschitz sign propagation: if previous voxel was > 1.25*voxelSize from ALL triangles,
							// the segment to this voxel cannot cross any surface, so its sign is guaranteed identical.
							bool isInside = false;
							if (lx > 0u && prevUnsigned > voxelSize * 1.25f)
							{
								isInside = prevInside;
							}
							else
							{
								isInside = isPointInside(p);
							}
							prevInside = isInside;
							prevUnsigned = unsignedDist;

							if (isInside)
							{
								localHasInterior = true;
							}

							float signedDist = isInside ? -unsignedDist : unsignedDist;

							// Adaptive thin-surface zero-crossing: for surfaces lacking solid interior behind them
							// (e.g. 0-thickness floors/ceilings or thin 5-unit slabs), apply a smooth sub-voxel shell
							// bias so sphere tracing never punches holes. Thick closed solids stay completely unbloated.
							if (!isInside && thinBiasWorld > 0.0f && unsignedDist < thinCheckLimit)
							{
								glm::vec3 inDir = closestPt - p;
								const float inLenSq = glm::dot(inDir, inDir);
								if (inLenSq > 1e-10f)
								{
									inDir *= (1.0f / std::sqrt(inLenSq));
								}
								else
								{
									inDir = -closestTriNormal;
								}
								const glm::vec3 pBehind = closestPt + inDir * thinProbeDepth;
								if (!isPointInside(pBehind))
								{
									const float fade = 1.0f - std::max(0.0f, std::min(1.0f, (unsignedDist - 1.2f * voxelSize) / (1.3f * voxelSize)));
									signedDist = unsignedDist - fade * thinBiasWorld;
								}
							}

							const float clampedDist = std::max(-maxDist, std::min(maxDist, signedDist));
							outData.brickDataFP16[rowOff + lx] = KMeshSDFData::FloatToHalf(clampedDist);
						}
					}
				}
				const size_t completed = doneBricks.fetch_add(1u, std::memory_order_relaxed) + 1u;
				if (progress && ((completed & 31u) == 0u || completed == activeBricks.size()))
				{
					const float frac = static_cast<float>(completed) / static_cast<float>(activeBricks.size());
					progress->store(0.35f + 0.65f * frac, std::memory_order_relaxed);
				}
			}
			if (localHasInterior)
			{
				hasInterior.store(true, std::memory_order_relaxed);
			}
		};

		if (workerCount <= 1u)
		{
			bakeWorker();
		}
		else if (!RunParallelThreads(workerCount, [&](uint32_t) { bakeWorker(); }))
		{
			outData.Clear();
			return false;
		}

		if (cancel && cancel->load(std::memory_order_relaxed))
		{
			outData.Clear();
			return false;
		}

		if (hasInterior.load(std::memory_order_relaxed))
		{
			outData.flags |= KMESH_SDF_FLAG_HAS_INTERIOR;
		}
		if (progress) progress->store(1.0f, std::memory_order_relaxed);
		if (verboseLog)
		{
			const double totalSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - tStart).count();
			SDF_SAFE_LOG("[MeshSDF] Finished '%s': %ux%ux%u (grid=%ux%ux%u, bricks=%zu, voxel=%.3f, maxDist=%.2f) in %.2fs",
				debugName ? debugName : "<mesh>",
				outData.dimensions.x, outData.dimensions.y, outData.dimensions.z,
				outData.brickGridDim.x, outData.brickGridDim.y, outData.brickGridDim.z,
				activeBricks.size(), outData.voxelSize, outData.maxDistance, totalSec);
		}
		return outData.IsValid();
	}

	bool BakeFromRawData(
		const KMeshRawData& source,
		const KMeshSDFBakeConfig& config,
		KMeshSDFData& outData,
		const KMeshSDFBakeControl* control)
	{
		std::vector<glm::vec3> positions;
		std::vector<uint32_t> indices;
		if (!ExtractOpaqueTriangles(source, positions, indices))
		{
			outData.Clear();
			return false;
		}
		if (!Bake(positions, indices, config, outData, control))
		{
			return false;
		}
		outData.sourceHash = KMeshSDFCache::ComputeSourceFingerprint(source, config);
		return true;
	}
}

bool KMesh::BakeSDF(const std::string& path, std::string& error, const KMeshSDFBakeConfig& config)
{
	std::string assetPath;
	KMeshRawData source;
	if (!KMeshSidecar::ImportLocalAssetForBake(path, "SDF baking", &KMesh::ImportAsset, assetPath, source, error))
	{
		return false;
	}

	KMeshSDFData sdfData;
	KMeshSDFBakeControl control{};
	control.debugName = assetPath.c_str();
	if (!KMeshSDFBaker::BakeFromRawData(source, config, sdfData, &control))
	{
		error = "Cannot bake Mesh SDF for asset: " + path;
		return false;
	}

	const std::string cachePath = KMeshSDFCache::GetSidecarPath(assetPath);
	if (!KMeshSDFCache::SaveToFile(cachePath, sdfData))
	{
		error = "Cannot write Mesh SDF cache: " + cachePath;
		return false;
	}

	const uint64_t totalBytes = sizeof(KMeshSDFHeader)
		+ sdfData.indirection.size() * sizeof(uint32_t)
		+ sdfData.brickDataFP16.size() * sizeof(uint16_t);
	const double occupancy = 100.0 * static_cast<double>(sdfData.GetBrickCount()) / std::max<double>(1.0, static_cast<double>(sdfData.GetIndirectionCount()));
	std::printf("%s\nSparseSDF %ux%ux%u (grid=%ux%ux%u, bricks=%u [%.1f%%], voxelSize=%.4f, maxDist=%.4f, bytes=%llu, interior=%s)\n",
		cachePath.c_str(),
		sdfData.dimensions.x, sdfData.dimensions.y, sdfData.dimensions.z,
		sdfData.brickGridDim.x, sdfData.brickGridDim.y, sdfData.brickGridDim.z,
		sdfData.GetBrickCount(), occupancy,
		sdfData.voxelSize, sdfData.maxDistance,
		static_cast<unsigned long long>(totalBytes),
		(sdfData.flags & KMESH_SDF_FLAG_HAS_INTERIOR) ? "yes" : "no");
	return true;
}

void KMesh::LoadSDF(const KMeshRawData& source, bool allowDiskCache)
{
	if (m_SDFSlot)
	{
		m_SDFSlot->CancelAndClear();
	}
	m_SDFSlot = std::make_shared<KMeshSDFSlot>();

	const KMeshSDFBakeConfig defaultConfig;
	const uint64_t expectedHash = KMeshSDFCache::ComputeSourceFingerprint(source, defaultConfig);
	auto sdfData = std::make_shared<KMeshSDFData>();

	if (allowDiskCache && KMeshSDFCache::LoadFromResourcePath(m_Path, expectedHash, *sdfData))
	{
		m_SDFSlot->Store(std::move(sdfData));
		return;
	}

	std::string savePath;
	if (allowDiskCache)
	{
		std::string assetFullPath;
		if (KMeshSidecar::ResolveResourceFullPath(m_Path, assetFullPath))
		{
			savePath = KMeshSDFCache::GetSidecarPath(assetFullPath);
		}
	}

	const size_t approxTris = source.indexCount ? (source.indexCount / 3) : (source.vertexCount / 3);
	// Large uncached meshes bake asynchronously on a multi-threaded background worker so scene load never freezes.
	if (allowDiskCache && approxTris >= 8192u && KRenderGlobal::MeshSDFManager.IsReady())
	{
		std::vector<glm::vec3> positions;
		std::vector<uint32_t> indices;
		if (KMeshSDFBaker::ExtractOpaqueTriangles(source, positions, indices))
		{
			SDF_SAFE_LOG("[MeshSDF] Queued async background bake for '%s' (%zu triangles)",
				m_Path.c_str(), indices.size() / 3);
			KRenderGlobal::MeshSDFManager.EnqueueAsyncBake(
				m_SDFSlot,
				std::move(positions),
				std::move(indices),
				expectedHash,
				defaultConfig,
				std::move(savePath),
				m_Path);
		}
		return;
	}

	// Compact props & procedural/test meshes bake synchronously in a few milliseconds.
	KMeshSDFBakeControl control{};
	control.debugName = m_Path.c_str();
	if (KMeshSDFBaker::BakeFromRawData(source, defaultConfig, *sdfData, &control))
	{
		if (!savePath.empty())
		{
			KMeshSDFCache::SaveToFile(savePath, *sdfData);
		}
		m_SDFSlot->Store(std::move(sdfData));
	}
}

void KMesh::LoadSDFFromBuffers()
{
	if (m_SDFSlot)
	{
		m_SDFSlot->CancelAndClear();
	}
	m_SDFSlot = std::make_shared<KMeshSDFSlot>();
	auto formatIt = std::find(m_VertexData.vertexFormats.begin(), m_VertexData.vertexFormats.end(), VF_POINT_NORMAL_UV);
	if (formatIt == m_VertexData.vertexFormats.end())
	{
		return;
	}

	const IKVertexBufferPtr& vb = m_VertexData.vertexBuffers[formatIt - m_VertexData.vertexFormats.begin()];
	if (!vb || vb->GetVertexCount() == 0)
	{
		return;
	}

	std::vector<KVertexDefinition::POS_3F_NORM_3F_UV_2F> vertices(vb->GetVertexCount());
	if (vb->GetBufferSize() != static_cast<uint64_t>(vertices.size()) * sizeof(vertices[0]) || !vb->Read(vertices.data()))
	{
		return;
	}

	std::vector<glm::vec3> positions(vertices.size());
	for (size_t i = 0; i < vertices.size(); ++i)
	{
		positions[i] = vertices[i].POSITION;
	}

	std::vector<uint32_t> indices;
	for (const KSubMeshPtr& subMesh : m_SubMeshes)
	{
		if (!subMesh)
		{
			continue;
		}
		if (subMesh->m_IndexDraw && subMesh->m_IndexData.indexBuffer && subMesh->m_IndexData.indexCount >= 3)
		{
			const KIndexData& indexData = subMesh->m_IndexData;
			const IndexType type = indexData.indexBuffer->GetIndexType();
			const size_t elemSize = (type == IT_16) ? sizeof(uint16_t) : sizeof(uint32_t);
			std::vector<unsigned char> raw(elemSize * indexData.indexCount);
			if (!indexData.indexBuffer->Read(raw.data(), elemSize * indexData.indexStart, raw.size()))
			{
				continue;
			}
			indices.reserve(indices.size() + indexData.indexCount);
			for (uint32_t i = 0; i < indexData.indexCount; ++i)
			{
				if (type == IT_16)
				{
					uint16_t idx = 0;
					std::memcpy(&idx, raw.data() + static_cast<size_t>(i) * sizeof(uint16_t), sizeof(uint16_t));
					indices.push_back(idx);
				}
				else
				{
					uint32_t idx = 0;
					std::memcpy(&idx, raw.data() + static_cast<size_t>(i) * sizeof(uint32_t), sizeof(uint32_t));
					indices.push_back(idx);
				}
			}
		}
		else if (!subMesh->m_IndexDraw && subMesh->GetVertexData())
		{
			const KVertexData& vd = *subMesh->GetVertexData();
			for (uint32_t i = 0; i < vd.vertexCount; ++i)
			{
				indices.push_back(vd.vertexStart + i);
			}
		}
	}

	if (indices.size() < 3)
	{
		return;
	}

	const KMeshSDFBakeConfig defaultConfig;
	const uint64_t expectedHash = KMeshSDFCache::ComputeGeometryFingerprint(positions, indices, defaultConfig);
	auto sdfData = std::make_shared<KMeshSDFData>();

	if (KMeshSDFCache::LoadFromResourcePath(m_Path, expectedHash, *sdfData))
	{
		m_SDFSlot->Store(std::move(sdfData));
		return;
	}

	std::string savePath;
	{
		std::string assetFullPath;
		if (KMeshSidecar::ResolveResourceFullPath(m_Path, assetFullPath))
		{
			savePath = KMeshSDFCache::GetSidecarPath(assetFullPath);
		}
	}

	if ((indices.size() / 3) >= 8192u && KRenderGlobal::MeshSDFManager.IsReady())
	{
		SDF_SAFE_LOG("[MeshSDF] Queued async background bake for '%s' (%zu triangles)",
			m_Path.c_str(), indices.size() / 3);
		KRenderGlobal::MeshSDFManager.EnqueueAsyncBake(
			m_SDFSlot,
			std::move(positions),
			std::move(indices),
			expectedHash,
			defaultConfig,
			std::move(savePath),
			m_Path);
		return;
	}

	KMeshSDFBakeControl control{};
	control.debugName = m_Path.c_str();
	if (KMeshSDFBaker::Bake(positions, indices, defaultConfig, *sdfData, &control))
	{
		if (!savePath.empty())
		{
			KMeshSDFCache::SaveToFile(savePath, *sdfData);
		}
		m_SDFSlot->Store(std::move(sdfData));
	}
}
