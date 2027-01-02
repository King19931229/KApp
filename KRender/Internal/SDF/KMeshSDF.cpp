#include "KMeshSDF.h"
#include "Internal/Asset/KMeshSidecarUtil.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace
{
	constexpr uint32_t kBakeAlgoRevision = 3u; // v3: tight sparse narrow band, higher brick-budget utilization, non-bloating thin shell

	struct FastHash64
	{
		uint64_t value = 14695981039346656037ull;

		static inline uint64_t Mix64(uint64_t x)
		{
			x ^= x >> 30;
			x *= 0xbf58476d1ce4e5b9ull;
			x ^= x >> 27;
			x *= 0x94d049bb133111ebull;
			x ^= x >> 31;
			return x;
		}

		void Add(const void* data, size_t size)
		{
			if (!data || size == 0)
			{
				return;
			}
			const auto* bytes = static_cast<const unsigned char*>(data);
			uint64_t h0 = value;
			uint64_t h1 = value ^ 0x9e3779b97f4a7c15ull;
			uint64_t h2 = value ^ 0xbf58476d1ce4e5b9ull;
			uint64_t h3 = value ^ 0x94d049bb133111ebull;

			size_t offset = 0;
			while (offset + 32 <= size)
			{
				uint64_t w0, w1, w2, w3;
				std::memcpy(&w0, bytes + offset + 0, 8);
				std::memcpy(&w1, bytes + offset + 8, 8);
				std::memcpy(&w2, bytes + offset + 16, 8);
				std::memcpy(&w3, bytes + offset + 24, 8);
				h0 = (h0 ^ w0) * 1099511628211ull;
				h1 = (h1 ^ w1) * 1099511628211ull;
				h2 = (h2 ^ w2) * 1099511628211ull;
				h3 = (h3 ^ w3) * 1099511628211ull;
				offset += 32;
			}
			value = Mix64(h0 ^ (h1 << 1) ^ (h2 << 2) ^ (h3 << 3));
			while (offset + 8 <= size)
			{
				uint64_t w;
				std::memcpy(&w, bytes + offset, 8);
				value = (value ^ w) * 1099511628211ull;
				offset += 8;
			}
			while (offset < size)
			{
				value = (value ^ bytes[offset++]) * 1099511628211ull;
			}
		}

		template <typename Value>
		void Add(const Value& scalar)
		{
			Add(&scalar, sizeof(scalar));
		}

		template <typename Value>
		void Add(const std::vector<Value>& values)
		{
			Add(static_cast<uint64_t>(values.size()));
			if (!values.empty())
			{
				Add(values.data(), values.size() * sizeof(Value));
			}
		}
	};

	void HashBakeConfig(FastHash64& hash, const KMeshSDFBakeConfig& config)
	{
		hash.Add(kBakeAlgoRevision);
		hash.Add(config.maxResolution);
		hash.Add(config.minResolution);
		hash.Add(config.paddingVoxels);
		hash.Add(config.truncationVoxels);
		hash.Add(config.signRayCount);
		hash.Add(config.interiorBackfaceThreshold);
		hash.Add(config.targetVoxelSize);
		hash.Add(config.maxSparseBricks);
		hash.Add(config.thinSurfaceBiasVoxels);
	}

	bool IsFiniteVec3(const glm::vec3& v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
	}

	bool ValidateHeader(const KMeshSDFHeader& header)
	{
		if (header.magic != KMeshSDFHeader::MAGIC || header.version != KMeshSDFHeader::VERSION)
		{
			return false;
		}
		if (header.reserved != 0)
		{
			return false;
		}
		if (header.brickGridDim[0] == 0 || header.brickGridDim[1] == 0 || header.brickGridDim[2] == 0)
		{
			return false;
		}
		if (header.brickGridDim[0] > 512 || header.brickGridDim[1] > 512 || header.brickGridDim[2] > 512)
		{
			return false;
		}
		if (header.brickCount == 0 || header.brickCount > 65536u)
		{
			return false;
		}
		if (!std::isfinite(header.voxelSize) || header.voxelSize <= 0.0f)
		{
			return false;
		}
		if (!std::isfinite(header.maxDistance) || header.maxDistance <= 0.0f)
		{
			return false;
		}
		const glm::vec3 bmin(header.localMin[0], header.localMin[1], header.localMin[2]);
		const glm::vec3 bmax(header.localMax[0], header.localMax[1], header.localMax[2]);
		if (!IsFiniteVec3(bmin) || !IsFiniteVec3(bmax))
		{
			return false;
		}
		if (bmax.x <= bmin.x || bmax.y <= bmin.y || bmax.z <= bmin.z)
		{
			return false;
		}
		return true;
	}

	bool DecodeFromBuffer(const void* bytes, size_t totalBytes, uint64_t expectedSourceHash, KMeshSDFData& outData)
	{
		outData.Clear();
		if (!bytes || totalBytes < sizeof(KMeshSDFHeader))
		{
			return false;
		}

		const unsigned char* cursor = static_cast<const unsigned char*>(bytes);
		KMeshSDFHeader header{};
		std::memcpy(&header, cursor, sizeof(KMeshSDFHeader));
		if (!ValidateHeader(header))
		{
			return false;
		}

		if (expectedSourceHash != 0 && header.sourceHash != expectedSourceHash)
		{
			return false;
		}

		const uint64_t indirCount = uint64_t(header.brickGridDim[0]) * uint64_t(header.brickGridDim[1]) * uint64_t(header.brickGridDim[2]);
		const uint64_t indirBytes = indirCount * sizeof(uint32_t);
		const uint64_t brickHalfCount = uint64_t(header.brickCount) * KMESH_SDF_BRICK_VOXELS;
		const uint64_t brickBytes = brickHalfCount * sizeof(uint16_t);
		const uint64_t expectedBytes = sizeof(KMeshSDFHeader) + indirBytes + brickBytes;
		if (totalBytes != expectedBytes)
		{
			return false;
		}

		outData.brickGridDim = glm::uvec3(header.brickGridDim[0], header.brickGridDim[1], header.brickGridDim[2]);
		outData.dimensions = outData.brickGridDim * KMESH_SDF_BRICK_UNIQUE + glm::uvec3(1u);
		outData.localMin = glm::vec3(header.localMin[0], header.localMin[1], header.localMin[2]);
		outData.localMax = glm::vec3(header.localMax[0], header.localMax[1], header.localMax[2]);
		outData.voxelSize = header.voxelSize;
		outData.maxDistance = header.maxDistance;
		outData.flags = header.flags;
		outData.sourceHash = header.sourceHash;

		outData.indirection.resize(static_cast<size_t>(indirCount));
		std::memcpy(outData.indirection.data(), cursor + sizeof(KMeshSDFHeader), static_cast<size_t>(indirBytes));

		outData.brickDataFP16.resize(static_cast<size_t>(brickHalfCount));
		std::memcpy(outData.brickDataFP16.data(), cursor + sizeof(KMeshSDFHeader) + indirBytes, static_cast<size_t>(brickBytes));

		if (KMeshSDFCache::ComputePayloadFingerprint(outData) != header.payloadHash)
		{
			outData.Clear();
			return false;
		}
		return outData.IsValid();
	}
}

bool KMeshSDFData::IsValid() const
{
	if (brickGridDim.x == 0 || brickGridDim.y == 0 || brickGridDim.z == 0)
	{
		return false;
	}
	if (!std::isfinite(voxelSize) || voxelSize <= 0.0f || !std::isfinite(maxDistance) || maxDistance <= 0.0f)
	{
		return false;
	}
	if (!IsFiniteVec3(localMin) || !IsFiniteVec3(localMax))
	{
		return false;
	}
	if (localMax.x <= localMin.x || localMax.y <= localMin.y || localMax.z <= localMin.z)
	{
		return false;
	}
	if (indirection.size() != GetIndirectionCount())
	{
		return false;
	}
	if (brickDataFP16.empty() || (brickDataFP16.size() % KMESH_SDF_BRICK_VOXELS) != 0)
	{
		return false;
	}
	const uint32_t brickCount = GetBrickCount();
	for (uint32_t entry : indirection)
	{
		if (entry != KMESH_SDF_INVALID_BRICK_OUTSIDE &&
			entry != KMESH_SDF_INVALID_BRICK_INSIDE &&
			entry >= brickCount)
		{
			return false;
		}
	}
	return true;
}

void KMeshSDFData::Clear()
{
	dimensions = glm::uvec3(0);
	brickGridDim = glm::uvec3(0);
	localMin = glm::vec3(0.0f);
	localMax = glm::vec3(0.0f);
	voxelSize = 0.0f;
	maxDistance = 0.0f;
	flags = KMESH_SDF_FLAG_NONE;
	sourceHash = 0;
	indirection.clear();
	brickDataFP16.clear();
}

uint16_t KMeshSDFData::FloatToHalf(float value)
{
	if (!std::isfinite(value))
	{
		value = (value < 0.0f) ? -65504.0f : 65504.0f;
	}
	value = std::max(-65504.0f, std::min(65504.0f, value));

	uint32_t bits = 0;
	std::memcpy(&bits, &value, sizeof(bits));

	const uint32_t sign = (bits >> 16) & 0x8000u;
	int32_t exp = static_cast<int32_t>((bits >> 23) & 0xFFu) - 127 + 15;
	uint32_t mant = bits & 0x007FFFFFu;

	if (exp <= 0)
	{
		if (exp < -10)
		{
			return static_cast<uint16_t>(sign);
		}
		mant = (mant | 0x00800000u) >> static_cast<uint32_t>(1 - exp);
		if ((mant & 0x00001000u) != 0)
		{
			mant += 0x00002000u;
		}
		return static_cast<uint16_t>(sign | (mant >> 13));
	}
	if (exp >= 31)
	{
		return static_cast<uint16_t>(sign | 0x7BFFu);
	}

	mant += 0x00001000u;
	if ((mant & 0x00800000u) != 0)
	{
		mant = 0;
		++exp;
		if (exp >= 31)
		{
			return static_cast<uint16_t>(sign | 0x7BFFu);
		}
	}
	return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10) | (mant >> 13));
}

float KMeshSDFData::HalfToFloat(uint16_t bits)
{
	const uint32_t sign = static_cast<uint32_t>(bits & 0x8000u) << 16;
	const uint32_t exp = (bits >> 10) & 0x1Fu;
	const uint32_t mant = bits & 0x03FFu;

	uint32_t fBits = 0;
	if (exp == 0)
	{
		if (mant == 0)
		{
			fBits = sign;
		}
		else
		{
			uint32_t m = mant;
			int32_t e = -14;
			while ((m & 0x0400u) == 0)
			{
				m <<= 1;
				--e;
			}
			m &= 0x03FFu;
			fBits = sign | (static_cast<uint32_t>(e + 127) << 23) | (m << 13);
		}
	}
	else if (exp == 31)
	{
		fBits = sign | 0x7F800000u | (mant << 13);
	}
	else
	{
		fBits = sign | ((exp + (127u - 15u)) << 23) | (mant << 13);
	}

	float result = 0.0f;
	std::memcpy(&result, &fBits, sizeof(result));
	return result;
}

float KMeshSDFData::SampleLocal(const glm::vec3& localPos) const
{
	if (!IsValid())
	{
		return std::numeric_limits<float>::max();
	}

	const glm::vec3 clamped = glm::clamp(localPos, localMin, localMax);
	const float outsideDist = glm::length(localPos - clamped);

	const glm::vec3 gridF = (clamped - localMin) / voxelSize;
	const glm::ivec3 gridDim(brickGridDim);
	const glm::ivec3 brickCoord = glm::clamp(
		glm::ivec3(glm::floor(gridF / static_cast<float>(KMESH_SDF_BRICK_UNIQUE))),
		glm::ivec3(0),
		gridDim - glm::ivec3(1));

	const size_t indirIdx = static_cast<size_t>(brickCoord.x)
		+ static_cast<size_t>(brickGridDim.x) * (static_cast<size_t>(brickCoord.y)
		+ static_cast<size_t>(brickGridDim.y) * static_cast<size_t>(brickCoord.z));
	const uint32_t brickIndex = indirection[indirIdx];

	float sample = maxDistance;
	if (brickIndex == KMESH_SDF_INVALID_BRICK_OUTSIDE)
	{
		sample = maxDistance;
	}
	else if (brickIndex == KMESH_SDF_INVALID_BRICK_INSIDE)
	{
		sample = -maxDistance;
	}
	else
	{
		const glm::vec3 localF = glm::clamp(
			gridF - glm::vec3(brickCoord * static_cast<int32_t>(KMESH_SDF_BRICK_UNIQUE)),
			glm::vec3(0.0f),
			glm::vec3(static_cast<float>(KMESH_SDF_BRICK_UNIQUE)));

		const uint32_t x0 = static_cast<uint32_t>(std::floor(localF.x));
		const uint32_t y0 = static_cast<uint32_t>(std::floor(localF.y));
		const uint32_t z0 = static_cast<uint32_t>(std::floor(localF.z));
		const uint32_t x1 = std::min(x0 + 1u, KMESH_SDF_BRICK_UNIQUE);
		const uint32_t y1 = std::min(y0 + 1u, KMESH_SDF_BRICK_UNIQUE);
		const uint32_t z1 = std::min(z0 + 1u, KMESH_SDF_BRICK_UNIQUE);

		const float tx = localF.x - static_cast<float>(x0);
		const float ty = localF.y - static_cast<float>(y0);
		const float tz = localF.z - static_cast<float>(z0);

		const size_t base = static_cast<size_t>(brickIndex) * KMESH_SDF_BRICK_VOXELS;
		auto fetch = [&](uint32_t x, uint32_t y, uint32_t z) -> float
		{
			return HalfToFloat(brickDataFP16[base + x + KMESH_SDF_BRICK_SIZE * (y + KMESH_SDF_BRICK_SIZE * z)]);
		};

		const float c000 = fetch(x0, y0, z0);
		const float c100 = fetch(x1, y0, z0);
		const float c010 = fetch(x0, y1, z0);
		const float c110 = fetch(x1, y1, z0);
		const float c001 = fetch(x0, y0, z1);
		const float c101 = fetch(x1, y0, z1);
		const float c011 = fetch(x0, y1, z1);
		const float c111 = fetch(x1, y1, z1);

		const float c00 = c000 + (c100 - c000) * tx;
		const float c10 = c010 + (c110 - c010) * tx;
		const float c01 = c001 + (c101 - c001) * tx;
		const float c11 = c011 + (c111 - c011) * tx;

		const float c0 = c00 + (c10 - c00) * ty;
		const float c1 = c01 + (c11 - c01) * ty;
		sample = c0 + (c1 - c0) * tz;
	}

	if (outsideDist > 0.0f)
	{
		return outsideDist + std::max(sample, 0.0f);
	}
	return sample;
}

glm::vec3 KMeshSDFData::EstimateLocalNormal(const glm::vec3& localPos) const
{
	if (!IsValid())
	{
		return glm::vec3(0.0f, 1.0f, 0.0f);
	}
	const float h = 0.5f * voxelSize;
	const glm::vec3 k0(1.0f, -1.0f, -1.0f);
	const glm::vec3 k1(-1.0f, -1.0f, 1.0f);
	const glm::vec3 k2(-1.0f, 1.0f, -1.0f);
	const glm::vec3 k3(1.0f, 1.0f, 1.0f);
	const glm::vec3 grad =
		k0 * SampleLocal(localPos + k0 * h) +
		k1 * SampleLocal(localPos + k1 * h) +
		k2 * SampleLocal(localPos + k2 * h) +
		k3 * SampleLocal(localPos + k3 * h);
	const float lenSq = glm::dot(grad, grad);
	if (lenSq > 1e-12f)
	{
		return grad / std::sqrt(lenSq);
	}
	return glm::vec3(0.0f, 1.0f, 0.0f);
}

namespace KMeshSDFCache
{
	std::string GetSidecarPath(const std::string& meshPath)
	{
		return meshPath + ".ksdf";
	}

	uint64_t ComputeGeometryFingerprint(
		const std::vector<glm::vec3>& positions,
		const std::vector<uint32_t>& indices,
		const KMeshSDFBakeConfig& config)
	{
		FastHash64 hash;
		hash.Add(KMeshSDFHeader::VERSION);
		HashBakeConfig(hash, config);
		hash.Add(static_cast<uint64_t>(positions.size()));
		hash.Add(positions);
		hash.Add(static_cast<uint64_t>(indices.size()));
		hash.Add(indices);
		return hash.value;
	}

	uint64_t ComputeSourceFingerprint(
		const KMeshRawData& source,
		const KMeshSDFBakeConfig& config)
	{
		FastHash64 hash;
		hash.Add(KMeshSDFHeader::VERSION);
		HashBakeConfig(hash, config);
		hash.Add(source.vertexCount);
		hash.Add(source.indexCount);
		hash.Add(source.index16Bit);
		hash.Add(static_cast<uint64_t>(source.verticesDatas.size()));
		for (const auto& streamData : source.verticesDatas)
		{
			hash.Add(streamData);
		}
		hash.Add(source.indicesData);
		for (const auto& part : source.parts)
		{
			hash.Add(part.vertexBase);
			hash.Add(part.vertexCount);
			hash.Add(part.indexBase);
			hash.Add(part.indexCount);
			hash.Add(static_cast<uint32_t>(part.material.alphaMode));
		}
		return hash.value;
	}

	uint64_t ComputePayloadFingerprint(const KMeshSDFData& data)
	{
		FastHash64 hash;
		hash.Add(data.brickGridDim.x);
		hash.Add(data.brickGridDim.y);
		hash.Add(data.brickGridDim.z);
		hash.Add(data.flags);
		hash.Add(data.localMin.x);
		hash.Add(data.localMin.y);
		hash.Add(data.localMin.z);
		hash.Add(data.localMax.x);
		hash.Add(data.localMax.y);
		hash.Add(data.localMax.z);
		hash.Add(data.voxelSize);
		hash.Add(data.maxDistance);
		hash.Add(data.GetBrickCount());
		hash.Add(data.indirection);
		hash.Add(data.brickDataFP16);
		return hash.value;
	}

	bool SaveToFile(const std::string& cachePath, const KMeshSDFData& data)
	{
		if (cachePath.empty() || !data.IsValid())
		{
			return false;
		}

		KMeshSDFHeader header{};
		header.magic = KMeshSDFHeader::MAGIC;
		header.version = KMeshSDFHeader::VERSION;
		header.sourceHash = data.sourceHash;
		header.payloadHash = ComputePayloadFingerprint(data);
		header.brickGridDim[0] = data.brickGridDim.x;
		header.brickGridDim[1] = data.brickGridDim.y;
		header.brickGridDim[2] = data.brickGridDim.z;
		header.flags = data.flags;
		header.localMin[0] = data.localMin.x;
		header.localMin[1] = data.localMin.y;
		header.localMin[2] = data.localMin.z;
		header.localMax[0] = data.localMax.x;
		header.localMax[1] = data.localMax.y;
		header.localMax[2] = data.localMax.z;
		header.voxelSize = data.voxelSize;
		header.maxDistance = data.maxDistance;
		header.brickCount = data.GetBrickCount();
		header.reserved = 0;

		return KMeshSidecar::WriteAtomic(cachePath, "sdf", [&](const auto& write) -> bool
		{
			return write(&header, sizeof(header)) &&
				write(data.indirection.data(), data.indirection.size() * sizeof(uint32_t)) &&
				write(data.brickDataFP16.data(), data.brickDataFP16.size() * sizeof(uint16_t));
		});
	}

	bool LoadFromFile(const std::string& cachePath, uint64_t expectedSourceHash, KMeshSDFData& outData)
	{
		outData.Clear();
		if (cachePath.empty())
		{
			return false;
		}
		FILE* file = KMeshSidecar::OpenBinaryFile(cachePath.c_str(), "rb");
		if (!file)
		{
			return false;
		}
		if (std::fseek(file, 0, SEEK_END) != 0)
		{
			std::fclose(file);
			return false;
		}
		const long fileSize = std::ftell(file);
		if (fileSize < static_cast<long>(sizeof(KMeshSDFHeader)) || std::fseek(file, 0, SEEK_SET) != 0)
		{
			std::fclose(file);
			return false;
		}
		std::vector<unsigned char> buffer(static_cast<size_t>(fileSize));
		const bool readOk = std::fread(buffer.data(), 1, buffer.size(), file) == buffer.size();
		std::fclose(file);
		if (!readOk)
		{
			return false;
		}
		return DecodeFromBuffer(buffer.data(), buffer.size(), expectedSourceHash, outData);
	}

	bool LoadFromResourcePath(const std::string& meshPath, uint64_t expectedSourceHash, KMeshSDFData& outData)
	{
		outData.Clear();
		IKDataStreamPtr stream;
		if (!KMeshSidecar::OpenResourceStream(GetSidecarPath(meshPath), stream) ||
			stream->GetSize() < sizeof(KMeshSDFHeader))
		{
			return false;
		}

		std::vector<unsigned char> buffer(stream->GetSize());
		if (!stream->Read(buffer.data(), buffer.size()))
		{
			return false;
		}
		return DecodeFromBuffer(buffer.data(), buffer.size(), expectedSourceHash, outData);
	}
}
