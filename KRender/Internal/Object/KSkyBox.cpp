#include "KSkyBox.h"

#include "Interface/IKRenderDevice.h"
#include "Interface/IKRenderTarget.h"
#include "Interface/IKPipeline.h"
#include "Interface/IKBuffer.h"
#include "Interface/IKTexture.h"
#include "Interface/IKSampler.h"

#include "Internal/KConstantGlobal.h"
#include "Internal/KRenderGlobal.h"
#include "KBase/Interface/IKCodec.h"
#include "KBase/Interface/IKFileSystem.h"
#include "KBase/Interface/IKDataStream.h"
#include "KBase/Interface/IKLog.h"
#include "glm/gtc/packing.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>

constexpr const char* KSkyBox::kSixFaceLabels[6];

#if 0
      1------2
      /|    /|
     / |   / |
    5-----4  |
    |  0--|--3
    | /   | /
    |/    |/
    6-----7
#endif

const KVertexDefinition::POS_3F_NORM_3F_UV_2F KSkyBox::ms_Positions[] =
{
	{glm::vec3(-1.0f, -1.0f, -1.0f), glm::vec3(-1.0f, -1.0f, -1.0f), glm::vec2(1.0f, 0.0f)},
	{glm::vec3(-1.0f,  1.0f, -1.0f), glm::vec3(-1.0f,  1.0f,  1.0f), glm::vec2(0.0f, 0.0f)},
	{glm::vec3( 1.0f,  1.0f, -1.0f), glm::vec3( 1.0f,  1.0f, -1.0f), glm::vec2(1.0f, 0.0f)},
	{glm::vec3( 1.0f, -1.0f, -1.0f), glm::vec3( 1.0f, -1.0f, -1.0f), glm::vec2(1.0f, 1.0f)},

	{glm::vec3( 1.0f,  1.0f,  1.0f), glm::vec3( 1.0f,  1.0f,  1.0f), glm::vec2(1.0f, 0.0f)},
	{glm::vec3(-1.0f,  1.0f,  1.0f), glm::vec3(-1.0f,  1.0f,  1.0f), glm::vec2(0.0f, 0.0f)},
	{glm::vec3(-1.0f, -1.0f,  1.0f), glm::vec3(-1.0f, -1.0f,  1.0f), glm::vec2(1.0f, 0.0f)},
	{glm::vec3( 1.0f, -1.0f,  1.0f), glm::vec3( 1.0f, -1.0f,  1.0f), glm::vec2(1.0f, 1.0f)}
};

const uint16_t KSkyBox::ms_Indices[] =
{
	// up
	5, 1, 2, 2, 4, 5,
	// down
	6, 3, 0, 3, 6, 7,
	// left
	0, 1, 5, 0, 5, 6,
	// right
	7, 4, 2, 7, 2, 3,
	// front
	6, 5, 4, 6, 4, 7,
	// back
	0, 2, 1, 2, 0, 3,
};

const VertexFormat KSkyBox::ms_VertexFormats[] = { VF_POINT_NORMAL_UV };

namespace
{
	struct SkyBoxParamsUBO
	{
		glm::vec4 params = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f); // x = yawRad, y = intensity, z = srgbToLinear, w = 0
	};

	std::string ToLowerStr(const std::string& s)
	{
		std::string out = s;
		std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		return out;
	}

	std::string GetLowerExtension(const std::string& path)
	{
		size_t dot = path.find_last_of('.');
		if (dot == std::string::npos) return {};
		return ToLowerStr(path.substr(dot));
	}

	bool FileExistsAny(const std::string& path)
	{
		if (path.empty()) return false;
		if (IKFileSystemPtr fs = KFileSystem::Manager ? KFileSystem::Manager->GetFileSystem(FSD_RESOURCE) : nullptr)
		{
			if (fs->IsFileExist(path)) return true;
		}
		IKDataStreamPtr stream = GetDataStream(IT_FILEHANDLE);
		if (stream && stream->Open(path.c_str(), IM_READ))
		{
			stream->Close();
			return true;
		}
		return false;
	}

	uint32_t ReadU32LE(const uint8_t* p)
	{
		return static_cast<uint32_t>(p[0]) |
			(static_cast<uint32_t>(p[1]) << 8) |
			(static_cast<uint32_t>(p[2]) << 16) |
			(static_cast<uint32_t>(p[3]) << 24);
	}

	uint32_t ReadU32BE(const uint8_t* p)
	{
		return (static_cast<uint32_t>(p[0]) << 24) |
			(static_cast<uint32_t>(p[1]) << 16) |
			(static_cast<uint32_t>(p[2]) << 8) |
			static_cast<uint32_t>(p[3]);
	}

	// Fast 128-byte binary header check for KTX1/KTX2/DDS cubemaps (avoids decoding multi-MB textures during asset scan)
	bool IsCubemapHeaderFast(IKFileSystemPtr resFS, const std::string& relPath)
	{
		if (!resFS) return false;
		IKDataStreamPtr stream;
		if (!resFS->Open(relPath, IT_FILEHANDLE, stream) || !stream)
		{
			return false;
		}
		uint8_t header[128] = {};
		const size_t avail = std::min<size_t>(stream->GetSize(), sizeof(header));
		if (avail < 64 || !stream->Read(header, avail))
		{
			stream->Close();
			return false;
		}
		stream->Close();

		// KTX1 magic: 0xAB 'K' 'T' 'X' ' ' '1' '1' 0xBB 0x0D 0x0A 0x1A 0x0A
		static const uint8_t kKtx1Magic[12] = { 0xAB, 0x4B, 0x54, 0x58, 0x20, 0x31, 0x31, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A };
		if (std::memcmp(header, kKtx1Magic, 12) == 0 && avail >= 52)
		{
			const uint32_t endian = ReadU32LE(header + 12);
			const uint32_t numFaces = (endian == 0x04030201u) ? ReadU32LE(header + 48) : ReadU32BE(header + 48);
			return numFaces == 6u;
		}

		// KTX2 magic: 0xAB 'K' 'T' 'X' ' ' '2' '0' 0xBB 0x0D 0x0A 0x1A 0x0A
		static const uint8_t kKtx2Magic[12] = { 0xAB, 0x4B, 0x54, 0x58, 0x20, 0x32, 0x30, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A };
		if (std::memcmp(header, kKtx2Magic, 12) == 0 && avail >= 40)
		{
			const uint32_t faceCount = ReadU32LE(header + 36);
			return faceCount == 6u;
		}

		// DDS magic: 'D' 'D' 'S' ' ', dwCaps2 at byte offset 112 (4-byte magic + 108 bytes into DDS_HEADER)
		if (header[0] == 'D' && header[1] == 'D' && header[2] == 'S' && header[3] == ' ' && avail >= 116)
		{
			const uint32_t dwCaps2 = ReadU32LE(header + 112);
			constexpr uint32_t kDdsCaps2Cubemap = 0x00000200u;
			return (dwCaps2 & kDdsCaps2Cubemap) != 0u;
		}

		return false;
	}

	// Target upper bound for calibrated HDR skybox luminance (scene-referred linear units),
	// matching KSkyAtmosphere Clear Day (~0.25-0.45) and calibrated cubemaps (pisa/gcanyon).
	// Skyboxes below this ceiling keep scale = 1.0 (never amplified); over-bright uncalibrated HDRIs
	// (e.g. uffizi_cube.ktx with sky ~2.85 or physical cd/m^2 .hdr panoramas) are brought into range.
	constexpr float kTargetMaxSkyMeanLum = 0.55f;

	bool IsHDRFloatColorFormat(PixelFormat format)
	{
		switch (format)
		{
		case PF_R16G16B16_FLOAT:
		case PF_R16G16B16A16_FLOAT:
		case PF_R32G32B32_FLOAT:
		case PF_R32G32B32A32_FLOAT:
			return true;
		default:
			return false;
		}
	}

	size_t GetHDRFloatPixelBytes(PixelFormat format)
	{
		switch (format)
		{
		case PF_R16G16B16_FLOAT:     return 6u;
		case PF_R16G16B16A16_FLOAT:  return 8u;
		case PF_R32G32B32_FLOAT:     return 12u;
		case PF_R32G32B32A32_FLOAT:  return 16u;
		default:                     return 0u;
		}
	}

	float ReadHDRFloatPixelLum(const uint8_t* data, size_t pixelIdx, PixelFormat format)
	{
		float r = 0.0f, g = 0.0f, b = 0.0f;
		if (format == PF_R16G16B16_FLOAT || format == PF_R16G16B16A16_FLOAT)
		{
			const size_t stride = (format == PF_R16G16B16A16_FLOAT) ? 4u : 3u;
			const uint16_t* p = reinterpret_cast<const uint16_t*>(data) + pixelIdx * stride;
			r = glm::unpackHalf1x16(p[0]);
			g = glm::unpackHalf1x16(p[1]);
			b = glm::unpackHalf1x16(p[2]);
		}
		else if (format == PF_R32G32B32_FLOAT || format == PF_R32G32B32A32_FLOAT)
		{
			const size_t stride = (format == PF_R32G32B32A32_FLOAT) ? 4u : 3u;
			const float* p = reinterpret_cast<const float*>(data) + pixelIdx * stride;
			r = p[0];
			g = p[1];
			b = p[2];
		}
		if (!std::isfinite(r) || r < 0.0f) r = 0.0f;
		if (!std::isfinite(g) || g < 0.0f) g = 0.0f;
		if (!std::isfinite(b) || b < 0.0f) b = 0.0f;
		return 0.2126f * r + 0.7152f * g + 0.0722f * b;
	}

	// Trimmed mean excluding top 5% firefly pixels so tiny extreme sun discs (e.g. 88.5 in papermill
	// or 5000+ in .hdr) do not over-darken the ambient sky dome while CompressEnvFireflies handles peaks.
	float ComputeTrimmedMeanLum(std::vector<float>& lums)
	{
		if (lums.empty()) return 0.0f;
		const size_t keepCount = std::max<size_t>(1u, (lums.size() * 95u) / 100u);
		if (keepCount < lums.size())
		{
			std::nth_element(lums.begin(), lums.begin() + keepCount, lums.end());
		}
		double sum = 0.0;
		for (size_t i = 0; i < keepCount; ++i)
		{
			sum += static_cast<double>(lums[i]);
		}
		return static_cast<float>(sum / static_cast<double>(keepCount));
	}

	bool SampleSubImageTrimmedMean(const KCodecResult& decoded, const KSubImageInfo& sub, bool upperHalfOnly, float& outLum)
	{
		outLum = 0.0f;
		if (!decoded.pData || !IsHDRFloatColorFormat(decoded.eFormat))
		{
			return false;
		}
		const size_t pixelBytes = GetHDRFloatPixelBytes(decoded.eFormat);
		const size_t totalBytes = decoded.pData->GetSize();
		if (pixelBytes == 0u || sub.uWidth == 0u || sub.uHeight == 0u)
		{
			return false;
		}
		const size_t requiredBytes = static_cast<size_t>(sub.uWidth) * static_cast<size_t>(sub.uHeight) * pixelBytes;
		if (sub.uOffset > totalBytes || requiredBytes > totalBytes - sub.uOffset)
		{
			return false;
		}

		const uint8_t* faceData = decoded.pData->GetData() + sub.uOffset;
		const uint32_t maxY = upperHalfOnly ? std::max<uint32_t>(1u, sub.uHeight / 2u) : sub.uHeight;
		const uint32_t stepX = std::max<uint32_t>(1u, sub.uWidth / 64u);
		const uint32_t stepY = std::max<uint32_t>(1u, maxY / 64u);

		std::vector<float> lums;
		lums.reserve(((sub.uWidth + stepX - 1u) / stepX) * ((maxY + stepY - 1u) / stepY));
		for (uint32_t y = 0; y < maxY; y += stepY)
		{
			const size_t rowBase = static_cast<size_t>(y) * static_cast<size_t>(sub.uWidth);
			for (uint32_t x = 0; x < sub.uWidth; x += stepX)
			{
				lums.push_back(ReadHDRFloatPixelLum(faceData, rowBase + static_cast<size_t>(x), decoded.eFormat));
			}
		}
		outLum = ComputeTrimmedMeanLum(lums);
		return !lums.empty();
	}

	float ComputeCubemapAutoExposure(const KCodecResult& decoded)
	{
		if (!decoded.pData || !IsHDRFloatColorFormat(decoded.eFormat))
		{
			return 1.0f;
		}

		float faceLums[6] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
		bool faceValid[6] = { false, false, false, false, false, false };
		const KSubImageInfoList& subs = decoded.pData->GetSubImageInfo();
		for (const KSubImageInfo& sub : subs)
		{
			if (sub.uMipmapIndex == 0u && sub.uSliceIndex == 0u && sub.uFaceIndex < 6u && !faceValid[sub.uFaceIndex])
			{
				if (SampleSubImageTrimmedMean(decoded, sub, false, faceLums[sub.uFaceIndex]))
				{
					faceValid[sub.uFaceIndex] = true;
				}
			}
		}

		double sumAll = 0.0;
		uint32_t validCount = 0u;
		for (uint32_t f = 0; f < 6u; ++f)
		{
			if (faceValid[f])
			{
				sumAll += static_cast<double>(faceLums[f]);
				++validCount;
			}
		}
		if (validCount == 0u)
		{
			return 1.0f;
		}

		const float meanAll = static_cast<float>(sumAll / static_cast<double>(validCount));
		// Check both +Y (face 2) and -Y (face 3) because KTX cubemaps sampled via CUBEMAP_UVW(-dir) map world +Y to face 3.
		const float skyPoleLum = std::max(faceValid[2] ? faceLums[2] : 0.0f, faceValid[3] ? faceLums[3] : 0.0f);
		const float refLum = std::max(meanAll, 0.75f * skyPoleLum);
		if (refLum > kTargetMaxSkyMeanLum && std::isfinite(refLum))
		{
			return glm::clamp(kTargetMaxSkyMeanLum / refLum, 1e-4f, 1.0f);
		}
		return 1.0f;
	}

	float ComputeEquirectAutoExposure(const KCodecResult& decoded)
	{
		if (!decoded.pData || !IsHDRFloatColorFormat(decoded.eFormat))
		{
			return 1.0f;
		}
		const KSubImageInfoList& subs = decoded.pData->GetSubImageInfo();
		KSubImageInfo mip0;
		bool foundMip0 = false;
		for (const KSubImageInfo& sub : subs)
		{
			if (sub.uMipmapIndex == 0u && sub.uSliceIndex == 0u && sub.uFaceIndex == 0u)
			{
				mip0 = sub;
				foundMip0 = true;
				break;
			}
		}
		if (!foundMip0)
		{
			mip0.uWidth = decoded.uWidth;
			mip0.uHeight = decoded.uHeight;
			mip0.uOffset = 0u;
			mip0.uSize = decoded.pData->GetSize();
		}

		float meanAll = 0.0f;
		float meanUpper = 0.0f;
		if (!SampleSubImageTrimmedMean(decoded, mip0, false, meanAll))
		{
			return 1.0f;
		}
		SampleSubImageTrimmedMean(decoded, mip0, true, meanUpper);
		const float refLum = std::max(meanAll, 0.75f * meanUpper);
		if (refLum > kTargetMaxSkyMeanLum && std::isfinite(refLum))
		{
			return glm::clamp(kTargetMaxSkyMeanLum / refLum, 1e-4f, 1.0f);
		}
		return 1.0f;
	}

	// Shared 2D skybox loader: decodes once to downcast R32G32B32A32_FLOAT -> R16G16B16A16_FLOAT
	// (guaranteeing linear filtering & hardware blit mipmaps across all Vulkan GPUs) and extracts HDR luminance stats.
	bool Init2DSkyTextureFromFile(
		IKTexturePtr& tex,
		const std::string& path,
		bool generateMipmap,
		bool computeEquirectExposure,
		float& outStat,
		bool& outIsHDRFloat,
		std::string& outError)
	{
		outStat = computeEquirectExposure ? 1.0f : 0.0f;
		outIsHDRFloat = false;
		outError.clear();
		if (!tex)
		{
			return false;
		}

		bool memoryReady = false;
		if (IKCodecPtr codec = KCodec::GetCodec(path.c_str()))
		{
			KCodecResult decoded;
			if (codec->Codec(path.c_str(), true, decoded))
			{
				if (decoded.bCubemap || decoded.b3DTexture)
				{
					outError = "Not a 2D image (use Cubemap mode instead): " + path;
					return false;
				}
				outIsHDRFloat = IsHDRFloatColorFormat(decoded.eFormat);
				if (outIsHDRFloat)
				{
					if (computeEquirectExposure)
					{
						outStat = ComputeEquirectAutoExposure(decoded);
					}
					else if (decoded.pData)
					{
						KSubImageInfo mip0;
						mip0.uWidth = decoded.uWidth;
						mip0.uHeight = decoded.uHeight;
						mip0.uOffset = 0u;
						mip0.uSize = decoded.pData->GetSize();
						for (const KSubImageInfo& sub : decoded.pData->GetSubImageInfo())
						{
							if (sub.uMipmapIndex == 0u && sub.uSliceIndex == 0u && sub.uFaceIndex == 0u)
							{
								mip0 = sub;
								break;
							}
						}
						SampleSubImageTrimmedMean(decoded, mip0, false, outStat);
					}
				}
				if (decoded.eFormat == PF_R32G32B32A32_FLOAT && decoded.pData && decoded.uWidth > 0 && decoded.uHeight > 0)
				{
					const size_t pixelCount = static_cast<size_t>(decoded.uWidth) * static_cast<size_t>(decoded.uHeight);
					const float* src = reinterpret_cast<const float*>(decoded.pData->GetData());
					if (src && decoded.pData->GetSize() >= pixelCount * 4u * sizeof(float))
					{
						std::vector<uint16_t> halfBuf(pixelCount * 4u);
						for (size_t i = 0; i < pixelCount * 4u; ++i)
						{
							float v = src[i];
							if (!std::isfinite(v)) v = 0.0f;
							v = glm::clamp(v, 0.0f, 65000.0f);
							halfBuf[i] = glm::packHalf1x16(v);
						}
						memoryReady = tex->InitMemoryFromData(halfBuf.data(), path,
							decoded.uWidth, decoded.uHeight, 1, PF_R16G16B16A16_FLOAT, false, generateMipmap, false);
					}
				}
			}
		}

		if (!memoryReady)
		{
			if (!tex->InitMemoryFromFile(path, generateMipmap, false))
			{
				outError = "Failed to decode 2D sky texture: " + path;
				return false;
			}
		}

		if (tex->GetTextureType() != TT_TEXTURE_2D)
		{
			outError = "Not a 2D image (use Cubemap mode instead): " + path;
			return false;
		}
		if (!tex->InitDevice(false) || !tex->GetFrameBuffer())
		{
			outError = "Failed to upload 2D sky texture to GPU: " + path;
			return false;
		}
		return true;
	}
}

KSkyBox::KSkyBox()
{
}

KSkyBox::~KSkyBox()
{
	ASSERT_RESULT(!m_Initialized);
}

bool KSkyBox::IsLDRUnormFormat(PixelFormat format)
{
	switch (format)
	{
	// Uncompressed LDR UNORM color formats (not hardware sRGB)
	case PF_R8G8B8_UNORM:
	case PF_R8G8B8A8_UNORM:
	case PF_R4G4B4A4_UNORM:
	case PF_R5G5B5A1_UNORM:
	// Compressed LDR UNORM color formats (hardware *_SRGB formats return false to avoid double gamma decode)
	case PF_ETC1_R8G8B8_UNORM:
	case PF_ETC2_R8G8B8_UNORM:
	case PF_ETC2_R8G8B8A1_UNORM:
	case PF_ETC2_R8G8B8A8_UNORM:
	case PF_BC1_RGB_UNORM:
	case PF_BC1_RGBA_UNORM:
	case PF_BC2_UNORM:
	case PF_BC3_UNORM:
	case PF_BC7_UNORM:
	case PF_ASTC_4x4_UNORM:
	case PF_ASTC_5x4_UNORM:
	case PF_ASTC_5x5_UNORM:
	case PF_ASTC_6x5_UNORM:
	case PF_ASTC_6x6_UNORM:
	case PF_ASTC_8x5_UNORM:
	case PF_ASTC_8x6_UNORM:
	case PF_ASTC_8x8_UNORM:
	case PF_ASTC_10x5_UNORM:
	case PF_ASTC_10x6_UNORM:
	case PF_ASTC_10x8_UNORM:
	case PF_ASTC_10x10_UNORM:
	case PF_ASTC_12x10_UNORM:
	case PF_ASTC_12x12_UNORM:
		return true;
	default:
		return false;
	}
}

float KSkyBox::GetActiveAutoExposureScale() const
{
	if (m_SourceType == SKY_SOURCE_CUBEMAP)
	{
		return m_CubeAutoExposure;
	}
	if (m_SourceType == SKY_SOURCE_EQUIRECT)
	{
		return m_EquirectAutoExposure;
	}
	if (m_SourceType == SKY_SOURCE_SIX_FACE)
	{
		return m_SixFaceAutoExposure;
	}
	return 1.0f;
}

void KSkyBox::RecomputeSixFaceAutoExposure()
{
	double sumAll = 0.0;
	uint32_t validHDR = 0u;
	for (uint32_t i = 0; i < 6u; ++i)
	{
		if (m_SourceSixFaces[i] && m_SixFaceIsHDR[i])
		{
			sumAll += static_cast<double>(m_SixFaceHDRLum[i]);
			++validHDR;
		}
	}
	if (validHDR == 0u)
	{
		m_SixFaceAutoExposure = 1.0f;
		return;
	}
	const float meanAll = static_cast<float>(sumAll / static_cast<double>(validHDR));
	const float skyPole = std::max(
		(m_SourceSixFaces[2] && m_SixFaceIsHDR[2]) ? m_SixFaceHDRLum[2] : 0.0f,
		(m_SourceSixFaces[3] && m_SixFaceIsHDR[3]) ? m_SixFaceHDRLum[3] : 0.0f);
	const float refLum = std::max(meanAll, 0.75f * skyPole);
	if (refLum > kTargetMaxSkyMeanLum && std::isfinite(refLum))
	{
		m_SixFaceAutoExposure = glm::clamp(kTargetMaxSkyMeanLum / refLum, 1e-4f, 1.0f);
	}
	else
	{
		m_SixFaceAutoExposure = 1.0f;
	}
}

bool KSkyBox::ResolveSRGBToLinear() const
{
	if (m_AutoSRGB)
	{
		return m_ActiveSourceIsLDR;
	}
	return m_ForceSRGBToLinear;
}

void KSkyBox::RefreshActiveSourceLDRFlag()
{
	if (m_SourceType == SKY_SOURCE_CUBEMAP)
	{
		m_ActiveSourceIsLDR = m_SourceCubeTex ? IsLDRUnormFormat(m_SourceCubeTex->GetTextureFormat()) : false;
	}
	else if (m_SourceType == SKY_SOURCE_EQUIRECT)
	{
		m_ActiveSourceIsLDR = m_SourceEquirectTex ? IsLDRUnormFormat(m_SourceEquirectTex->GetTextureFormat()) : false;
	}
	else if (m_SourceType == SKY_SOURCE_SIX_FACE)
	{
		bool anyLDR = false;
		for (const auto& f : m_SourceSixFaces)
		{
			if (f && IsLDRUnormFormat(f->GetTextureFormat()))
			{
				anyLDR = true;
				break;
			}
		}
		m_ActiveSourceIsLDR = anyLDR;
	}
}

void KSkyBox::RetireResource(IKTexturePtr& tex, IKSamplerPtr& sampler)
{
	if (tex || sampler)
	{
		RetiredTextureEntry entry;
		entry.retireFrame = KRenderGlobal::CurrentFrameNum;
		entry.texture = std::move(tex);
		entry.sampler = std::move(sampler);
		m_RetiredResources.push_back(std::move(entry));
	}
}

void KSkyBox::DestroyReadyRetiredResources(uint64_t completedFrame)
{
	// Only destroy retired textures once graphics pipeline bindings have been updated off them
	// and the GPU fence confirms completedFrame has finished executing.
	if (m_CubemapBindingDirty || m_EquirectBindingDirty || m_SixFaceBindingDirty)
	{
		return;
	}

	for (auto it = m_RetiredResources.begin(); it != m_RetiredResources.end();)
	{
		if (completedFrame >= it->retireFrame)
		{
			SAFE_UNINIT(it->sampler);
			SAFE_UNINIT(it->texture);
			it = m_RetiredResources.erase(it);
		}
		else
		{
			++it;
		}
	}
}

void KSkyBox::CollectRetiredResources(bool forceAll)
{
	if (!forceAll)
	{
		return;
	}
	for (auto& entry : m_RetiredResources)
	{
		SAFE_UNINIT(entry.sampler);
		SAFE_UNINIT(entry.texture);
	}
	m_RetiredResources.clear();
}

void KSkyBox::FlushDirtyPipelineBindings(KRHICommandList& commandList)
{
	if (m_CubemapBindingDirty && m_CubemapPipeline && m_DummyCubeTex && m_DummySampler)
	{
		IKFrameBufferPtr fb = m_SourceCubeTex ? m_SourceCubeTex->GetFrameBuffer() : m_DummyCubeTex->GetFrameBuffer();
		IKSamplerPtr samp = m_SourceCubeSampler ? m_SourceCubeSampler : m_DummySampler;
		commandList.SetSampler(m_CubemapPipeline, SHADER_BINDING_TEXTURE0, fb, samp);
		m_CubemapBindingDirty = false;
	}
	if (m_EquirectBindingDirty && m_EquirectPipeline && m_Dummy2DTex && m_DummySampler)
	{
		IKFrameBufferPtr fb = m_SourceEquirectTex ? m_SourceEquirectTex->GetFrameBuffer() : m_Dummy2DTex->GetFrameBuffer();
		IKSamplerPtr samp = m_SourceEquirectSampler ? m_SourceEquirectSampler : m_DummySampler;
		commandList.SetSampler(m_EquirectPipeline, SHADER_BINDING_TEXTURE0, fb, samp);
		m_EquirectBindingDirty = false;
	}
	if (m_SixFaceBindingDirty && m_SixFacePipeline && m_Dummy2DTex && m_DummySampler)
	{
		for (uint32_t i = 0; i < 6; ++i)
		{
			IKFrameBufferPtr fb = m_SourceSixFaces[i] ? m_SourceSixFaces[i]->GetFrameBuffer() : m_Dummy2DTex->GetFrameBuffer();
			IKSamplerPtr samp = m_SourceSixFaceSampler ? m_SourceSixFaceSampler : m_DummySampler;
			commandList.SetSampler(m_SixFacePipeline, SHADER_BINDING_TEXTURE0 + i, fb, samp);
		}
		m_SixFaceBindingDirty = false;
	}
}

void KSkyBox::NotifyDownstreamEnvironmentSwitch()
{
	if (KRenderGlobal::SDFGI.IsActive())
	{
		KRenderGlobal::SDFGI.RequestFullRadianceClear();
	}
	if (KRenderGlobal::Voxilzer.IsInit())
	{
		KRenderGlobal::Voxilzer.MarkDirty();
	}
	if (KRenderGlobal::ClipmapVoxilzer.IsInit())
	{
		KRenderGlobal::ClipmapVoxilzer.MarkDirty();
	}
	KRenderGlobal::HDRPostProcess.InvalidateExposureHistory();
}

void KSkyBox::InitRenderData()
{
	m_VertexData.vertexBuffers = std::vector<IKVertexBufferPtr>(1, m_VertexBuffer);
	m_VertexData.vertexFormats = std::vector<VertexFormat>(ms_VertexFormats, ms_VertexFormats + ARRAY_SIZE(ms_VertexFormats));
	m_VertexData.vertexCount = ARRAY_SIZE(ms_Positions);
	m_VertexData.vertexStart = 0;

	m_IndexData.indexBuffer = m_IndexBuffer;
	m_IndexData.indexCount = ARRAY_SIZE(ms_Indices);
	m_IndexData.indexStart = 0;
}

bool KSkyBox::PreparePipelines()
{
	IKRenderDevice* device = KRenderGlobal::RenderDevice;
	IKUniformBufferPtr cameraBuffer = KRenderGlobal::FrameResourceManager.GetConstantBuffer(CBT_CAMERA);
	if (!device || !cameraBuffer || !m_VertexShader || !m_CubemapFS || !m_EquirectFS || !m_SixFaceFS ||
		!m_DummyCubeTex || !m_Dummy2DTex || !m_DummySampler)
	{
		return false;
	}

	auto InitBaseSkyPipeline = [&](IKPipelinePtr& pipeline, const KShaderRef& fs, const char* debugName) -> bool
	{
		SAFE_UNINIT(pipeline);
		device->CreatePipeline(pipeline);
		if (!pipeline) return false;
		static const VertexFormat kQuadFormats[] = { VF_SCREENQUAD_POS };
		pipeline->SetVertexBinding(kQuadFormats, ARRAY_SIZE(kQuadFormats));
		pipeline->SetPrimitiveTopology(PT_TRIANGLE_LIST);
		pipeline->SetBlendEnable(false);
		pipeline->SetCullMode(CM_NONE);
		pipeline->SetFrontFace(FF_COUNTER_CLOCKWISE);
		pipeline->SetPolygonMode(PM_FILL);
		pipeline->SetDepthFunc(CF_LESS_OR_EQUAL, false, true);
		pipeline->SetShader(ST_VERTEX, *m_VertexShader);
		pipeline->SetShader(ST_FRAGMENT, *fs);
		pipeline->SetConstantBuffer(SHADER_BINDING_CAMERA, ST_VERTEX, cameraBuffer);
		pipeline->SetDebugName(debugName);
		return true;
	};

	// 1. Cubemap skybox pipeline
	if (!InitBaseSkyPipeline(m_CubemapPipeline, m_CubemapFS, "SkyBoxCubemapPipeline"))
	{
		return false;
	}
	IKFrameBufferPtr initCubeFB = m_SourceCubeTex ? m_SourceCubeTex->GetFrameBuffer() : m_DummyCubeTex->GetFrameBuffer();
	IKSamplerPtr initCubeSamp = m_SourceCubeSampler ? m_SourceCubeSampler : m_DummySampler;
	m_CubemapPipeline->SetSampler(SHADER_BINDING_TEXTURE0, initCubeFB, initCubeSamp, true);
	if (!m_CubemapPipeline->Init())
	{
		return false;
	}

	// 2. Equirectangular 2D skybox pipeline
	if (!InitBaseSkyPipeline(m_EquirectPipeline, m_EquirectFS, "SkyBoxEquirectPipeline"))
	{
		return false;
	}
	IKFrameBufferPtr initEqFB = m_SourceEquirectTex ? m_SourceEquirectTex->GetFrameBuffer() : m_Dummy2DTex->GetFrameBuffer();
	IKSamplerPtr initEqSamp = m_SourceEquirectSampler ? m_SourceEquirectSampler : m_DummySampler;
	m_EquirectPipeline->SetSampler(SHADER_BINDING_TEXTURE0, initEqFB, initEqSamp, true);
	if (!m_EquirectPipeline->Init())
	{
		return false;
	}

	// 3. Six-face 2D skybox pipeline
	if (!InitBaseSkyPipeline(m_SixFacePipeline, m_SixFaceFS, "SkyBoxSixFacePipeline"))
	{
		return false;
	}
	for (uint32_t i = 0; i < 6; ++i)
	{
		IKFrameBufferPtr fb = m_SourceSixFaces[i] ? m_SourceSixFaces[i]->GetFrameBuffer() : m_Dummy2DTex->GetFrameBuffer();
		IKSamplerPtr samp = m_SourceSixFaceSampler ? m_SourceSixFaceSampler : m_DummySampler;
		m_SixFacePipeline->SetSampler(SHADER_BINDING_TEXTURE0 + i, fb, samp, true);
	}
	if (!m_SixFacePipeline->Init())
	{
		return false;
	}

	m_CubemapBindingDirty = false;
	m_EquirectBindingDirty = false;
	m_SixFaceBindingDirty = false;
	return true;
}

bool KSkyBox::LoadCubemapInternal(const std::string& path)
{
	if (path.empty() || !KRenderGlobal::RenderDevice)
	{
		return false;
	}

	IKTexturePtr newTex;
	KRenderGlobal::RenderDevice->CreateTexture(newTex);
	if (!newTex || !newTex->InitMemoryFromFile(path, true, false))
	{
		SAFE_UNINIT(newTex);
		m_LastStatus = "Failed to decode cubemap: " + path;
		KG_LOGW(LM_RENDER, "%s", m_LastStatus.c_str());
		return false;
	}

	if (newTex->GetTextureType() != TT_TEXTURE_CUBE_MAP)
	{
		SAFE_UNINIT(newTex);
		m_LastStatus = "Not a cubemap texture (use 2D Equirectangular instead): " + path;
		KG_LOGW(LM_RENDER, "%s", m_LastStatus.c_str());
		return false;
	}

	if (!newTex->InitDevice(false) || !newTex->GetFrameBuffer())
	{
		SAFE_UNINIT(newTex);
		m_LastStatus = "Failed to upload cubemap to GPU: " + path;
		KG_LOGW(LM_RENDER, "%s", m_LastStatus.c_str());
		return false;
	}

	IKSamplerPtr newSampler;
	KRenderGlobal::RenderDevice->CreateSampler(newSampler);
	if (!newSampler)
	{
		SAFE_UNINIT(newTex);
		return false;
	}
	newSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	newSampler->SetAddressMode(AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
	if (!newSampler->Init(0, std::max<uint32_t>(newTex->GetMipmaps(), 1u) - 1u))
	{
		SAFE_UNINIT(newSampler);
		SAFE_UNINIT(newTex);
		return false;
	}

	RetireResource(m_SourceCubeTex, m_SourceCubeSampler);
	m_SourceCubeTex = std::move(newTex);
	m_SourceCubeSampler = std::move(newSampler);
	m_CubemapPath = path;
	m_CubemapBindingDirty = true;

	// Calibrate over-bright uncalibrated HDR cubemaps (e.g. uffizi_cube.ktx) into scene-referred range
	m_CubeAutoExposure = 1.0f;
	if (IsHDRFloatColorFormat(m_SourceCubeTex->GetTextureFormat()))
	{
		if (IKCodecPtr codec = KCodec::GetCodec(path.c_str()))
		{
			KCodecResult decoded;
			if (codec->Codec(path.c_str(), true, decoded))
			{
				m_CubeAutoExposure = ComputeCubemapAutoExposure(decoded);
				if (m_CubeAutoExposure < 0.999f)
				{
					KG_LOG(LM_RENDER, "KSkyBox: Auto-calibrated HDR cubemap '%s' exposure scale=%.3f", path.c_str(), m_CubeAutoExposure);
				}
			}
		}
	}

	m_LastStatus = "Loaded cubemap: " + path;
	return true;
}

bool KSkyBox::LoadEquirectInternal(const std::string& path)
{
	if (path.empty() || !KRenderGlobal::RenderDevice)
	{
		return false;
	}

	IKTexturePtr newTex;
	KRenderGlobal::RenderDevice->CreateTexture(newTex);
	float autoExposure = 1.0f;
	bool isHDR = false;
	std::string errMsg;
	if (!Init2DSkyTextureFromFile(newTex, path, true, true, autoExposure, isHDR, errMsg))
	{
		SAFE_UNINIT(newTex);
		m_LastStatus = errMsg.empty() ? ("Failed to load 2D panorama: " + path) : errMsg;
		KG_LOGW(LM_RENDER, "%s", m_LastStatus.c_str());
		return false;
	}

	IKSamplerPtr newSampler;
	KRenderGlobal::RenderDevice->CreateSampler(newSampler);
	if (!newSampler)
	{
		SAFE_UNINIT(newTex);
		return false;
	}
	newSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	newSampler->SetAddressMode(AM_REPEAT, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
	if (!newSampler->Init(0, std::max<uint32_t>(newTex->GetMipmaps(), 1u) - 1u))
	{
		SAFE_UNINIT(newSampler);
		SAFE_UNINIT(newTex);
		return false;
	}

	RetireResource(m_SourceEquirectTex, m_SourceEquirectSampler);
	m_SourceEquirectTex = std::move(newTex);
	m_SourceEquirectSampler = std::move(newSampler);
	m_EquirectPath = path;
	m_EquirectAutoExposure = autoExposure;
	if (m_EquirectAutoExposure < 0.999f)
	{
		KG_LOG(LM_RENDER, "KSkyBox: Auto-calibrated HDR equirect '%s' exposure scale=%.3f", path.c_str(), m_EquirectAutoExposure);
	}
	m_EquirectBindingDirty = true;
	m_LastStatus = "Loaded equirectangular sky: " + path;
	return true;
}

bool KSkyBox::LoadSixFaceInternal(uint32_t faceIndex, const std::string& path)
{
	if (faceIndex >= 6 || path.empty() || !KRenderGlobal::RenderDevice)
	{
		return false;
	}

	IKTexturePtr newTex;
	KRenderGlobal::RenderDevice->CreateTexture(newTex);
	float faceLum = 0.0f;
	bool isHDR = false;
	std::string errMsg;
	if (!Init2DSkyTextureFromFile(newTex, path, false, false, faceLum, isHDR, errMsg))
	{
		SAFE_UNINIT(newTex);
		m_LastStatus = std::string("Failed to load face ") + kSixFaceLabels[faceIndex] + ": " + path;
		KG_LOGW(LM_RENDER, "%s (%s)", m_LastStatus.c_str(), errMsg.c_str());
		return false;
	}

	IKSamplerPtr emptySampler;
	RetireResource(m_SourceSixFaces[faceIndex], emptySampler);
	m_SourceSixFaces[faceIndex] = std::move(newTex);
	m_SixFacePaths[faceIndex] = path;
	m_SixFaceHDRLum[faceIndex] = faceLum;
	m_SixFaceIsHDR[faceIndex] = isHDR;
	RecomputeSixFaceAutoExposure();
	m_SixFaceBindingDirty = true;
	m_LastStatus = std::string("Loaded face ") + kSixFaceLabels[faceIndex] + ": " + path;
	return true;
}

void KSkyBox::ClearSixFaceSlot(uint32_t faceIndex)
{
	if (faceIndex >= 6) return;
	if (m_SourceSixFaces[faceIndex])
	{
		IKSamplerPtr emptySampler;
		RetireResource(m_SourceSixFaces[faceIndex], emptySampler);
		m_SixFaceBindingDirty = true;
	}
	m_SixFacePaths[faceIndex].clear();
	m_SixFaceHDRLum[faceIndex] = 0.0f;
	m_SixFaceIsHDR[faceIndex] = false;
}

bool KSkyBox::Init(IKRenderDevice* renderDevice, const char* cubeTexPath)
{
	if (!renderDevice)
	{
		return false;
	}
	UnInit();

	renderDevice->CreateVertexBuffer(m_VertexBuffer);
	renderDevice->CreateIndexBuffer(m_IndexBuffer);
	if (!m_VertexBuffer || !m_IndexBuffer ||
		!m_VertexBuffer->InitMemory(ARRAY_SIZE(ms_Positions), sizeof(ms_Positions[0]), ms_Positions) ||
		!m_VertexBuffer->InitDevice(false) ||
		!m_IndexBuffer->InitMemory(IT_16, ARRAY_SIZE(ms_Indices), ms_Indices) ||
		!m_IndexBuffer->InitDevice(false))
	{
		UnInit();
		return false;
	}

	if (!KRenderGlobal::ShaderManager.Acquire(ST_VERTEX, "others/skybox.vert", m_VertexShader, false) ||
		!KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "sky/skybox_cubemap.frag", m_CubemapFS, false) ||
		!KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "sky/skybox_equirect.frag", m_EquirectFS, false) ||
		!KRenderGlobal::ShaderManager.Acquire(ST_FRAGMENT, "sky/skybox_sixface.frag", m_SixFaceFS, false))
	{
		KG_LOGE(LM_RENDER, "KSkyBox::Init failed to acquire skybox shaders");
		UnInit();
		return false;
	}

	// Dummy textures for safe initial bindings
	const uint32_t black[6] = { 0, 0, 0, 0, 0, 0 };
	renderDevice->CreateTexture(m_DummyCubeTex);
	renderDevice->CreateTexture(m_Dummy2DTex);
	renderDevice->CreateSampler(m_DummySampler);
	renderDevice->CreateSampler(m_SourceSixFaceSampler);
	if (!m_DummyCubeTex || !m_Dummy2DTex || !m_DummySampler || !m_SourceSixFaceSampler ||
		!m_DummyCubeTex->InitMemoryFromData(black, "SkyBoxDummyCube", 1, 1, 1, PF_R8G8B8A8_UNORM, true, false, false) ||
		!m_DummyCubeTex->InitDevice(false) ||
		!m_Dummy2DTex->InitMemoryFromData(black, "SkyBoxDummy2D", 1, 1, 1, PF_R8G8B8A8_UNORM, false, false, false) ||
		!m_Dummy2DTex->InitDevice(false))
	{
		UnInit();
		return false;
	}

	m_DummySampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_DummySampler->SetAddressMode(AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
	m_SourceSixFaceSampler->SetFilterMode(FM_LINEAR, FM_LINEAR);
	m_SourceSixFaceSampler->SetAddressMode(AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE, AM_CLAMP_TO_EDGE);
	if (!m_DummySampler->Init(0, 0) || !m_SourceSixFaceSampler->Init(0, 0))
	{
		UnInit();
		return false;
	}

	InitRenderData();

	if (cubeTexPath && cubeTexPath[0])
	{
		LoadCubemapInternal(cubeTexPath);
	}

	if (!PreparePipelines())
	{
		KG_LOGE(LM_RENDER, "KSkyBox::Init failed to prepare skybox pipelines");
		UnInit();
		return false;
	}

	ScanAvailableAssets();

	m_SkyMode = SKY_MODE_SKYBOX;
	m_SourceType = SKY_SOURCE_CUBEMAP;
	RefreshActiveSourceLDRFlag();

	// Single synchronous initial IBL bake reusing our already-loaded cubemap (avoids double disk decode at startup)
	if (m_SourceCubeTex && m_SourceCubeSampler && KRenderGlobal::CubeMap.IsInitialized())
	{
		KRenderGlobal::CubeMap.BakeInitialFromCubemap(
			m_SourceCubeTex->GetFrameBuffer(),
			m_SourceCubeSampler,
			glm::radians(m_YawDegrees),
			GetEffectiveIntensity(),
			ResolveSRGBToLinear());
		m_IBLDirty = false;
	}
	else
	{
		m_IBLDirty = true;
	}

	m_HardEnvironmentSwitch = false;
	m_Initialized = true;
	return true;
}

bool KSkyBox::UnInit()
{
	m_Initialized = false;
	CollectRetiredResources(true);

	SAFE_UNINIT(m_CubemapPipeline);
	SAFE_UNINIT(m_EquirectPipeline);
	SAFE_UNINIT(m_SixFacePipeline);

	SAFE_UNINIT(m_VertexBuffer);
	SAFE_UNINIT(m_IndexBuffer);

	SAFE_UNINIT(m_SourceCubeSampler);
	SAFE_UNINIT(m_SourceCubeTex);

	SAFE_UNINIT(m_SourceEquirectSampler);
	SAFE_UNINIT(m_SourceEquirectTex);

	for (auto& face : m_SourceSixFaces)
	{
		SAFE_UNINIT(face);
	}
	SAFE_UNINIT(m_SourceSixFaceSampler);

	SAFE_UNINIT(m_DummySampler);
	SAFE_UNINIT(m_Dummy2DTex);
	SAFE_UNINIT(m_DummyCubeTex);

	m_VertexShader.Release();
	m_CubemapFS.Release();
	m_EquirectFS.Release();
	m_SixFaceFS.Release();

	m_VertexData.Reset();
	m_IndexData.Reset();
	m_AvailableCubemaps.clear();
	m_AvailableEquirects.clear();
	m_CubemapPath.clear();
	m_EquirectPath.clear();
	for (auto& p : m_SixFacePaths) p.clear();
	m_LastStatus.clear();
	m_CubemapBindingDirty = false;
	m_EquirectBindingDirty = false;
	m_SixFaceBindingDirty = false;
	m_CubeAutoExposure = 1.0f;
	m_EquirectAutoExposure = 1.0f;
	m_SixFaceAutoExposure = 1.0f;
	m_SixFaceHDRLum.fill(0.0f);
	m_SixFaceIsHDR.fill(false);
	return true;
}

bool KSkyBox::Reload()
{
	if (!m_Initialized) return false;
	if (m_VertexShader) m_VertexShader->Reload();
	if (m_CubemapFS) m_CubemapFS->Reload();
	if (m_EquirectFS) m_EquirectFS->Reload();
	if (m_SixFaceFS) m_SixFaceFS->Reload();
	if (m_CubemapPipeline) m_CubemapPipeline->Reload(false);
	if (m_EquirectPipeline) m_EquirectPipeline->Reload(false);
	if (m_SixFacePipeline) m_SixFacePipeline->Reload(false);
	return true;
}

void KSkyBox::ScanAvailableAssets()
{
	m_AvailableCubemaps.clear();
	m_AvailableEquirects.clear();

	IKFileSystemPtr resFS = KFileSystem::Manager ? KFileSystem::Manager->GetFileSystem(FSD_RESOURCE) : nullptr;
	if (!resFS)
	{
		return;
	}

	auto ScanFolder = [&](const std::string& folder)
	{
		std::vector<std::string> entries;
		if (!resFS->ListDir(folder, entries))
		{
			return;
		}
		for (const std::string& name : entries)
		{
			if (name == "." || name == ".." || name == "StreamingAssets") continue;
			const std::string relPath = folder + "/" + name;
			if (resFS->IsDir(relPath)) continue;

			const std::string ext = GetLowerExtension(name);
			if (ext == ".ktx" || ext == ".dds")
			{
				if (IsCubemapHeaderFast(resFS, relPath))
				{
					m_AvailableCubemaps.push_back(relPath);
				}
			}
			else if (ext == ".hdr" || ext == ".exr" || ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".tga")
			{
				if (ToLowerStr(name) != "error.png")
				{
					m_AvailableEquirects.push_back(relPath);
				}
			}
		}
	};

	ScanFolder("Textures");
	ScanFolder("Textures/Sky");
	ScanFolder("Textures/Skybox");
	ScanFolder("Textures/HDRI");

	std::sort(m_AvailableCubemaps.begin(), m_AvailableCubemaps.end());
	std::sort(m_AvailableEquirects.begin(), m_AvailableEquirects.end());

	if (!m_CubemapPath.empty() && std::find(m_AvailableCubemaps.begin(), m_AvailableCubemaps.end(), m_CubemapPath) == m_AvailableCubemaps.end())
	{
		m_AvailableCubemaps.insert(m_AvailableCubemaps.begin(), m_CubemapPath);
	}
}

void KSkyBox::SetSkyMode(ESkyMode mode)
{
	if (mode < SKY_MODE_SKYBOX || mode >= SKY_MODE_COUNT) return;
	if (m_SkyMode != mode)
	{
		m_SkyMode = mode;
		m_IBLDirty = true;
		m_HardEnvironmentSwitch = true;
		if (m_SkyMode == SKY_MODE_SKYBOX)
		{
			KRenderGlobal::LightManager.ClearSunOverride();
		}
		else
		{
			KRenderGlobal::SkyAtmosphere.MarkAllDirty();
		}
	}
}

void KSkyBox::SetSourceType(ESkyBoxSourceType sourceType)
{
	if (sourceType < SKY_SOURCE_CUBEMAP || sourceType >= SKY_SOURCE_COUNT) return;
	if (m_SourceType != sourceType)
	{
		m_SourceType = sourceType;
		RefreshActiveSourceLDRFlag();
		m_IBLDirty = true;
		m_HardEnvironmentSwitch = true;
	}
}

bool KSkyBox::SetCubemapPath(const std::string& path)
{
	if (!LoadCubemapInternal(path))
	{
		return false;
	}
	m_SourceType = SKY_SOURCE_CUBEMAP;
	RefreshActiveSourceLDRFlag();
	m_IBLDirty = true;
	m_HardEnvironmentSwitch = true;
	if (std::find(m_AvailableCubemaps.begin(), m_AvailableCubemaps.end(), path) == m_AvailableCubemaps.end())
	{
		m_AvailableCubemaps.push_back(path);
	}
	return true;
}

bool KSkyBox::SetEquirectPath(const std::string& path)
{
	if (!LoadEquirectInternal(path))
	{
		return false;
	}
	m_SourceType = SKY_SOURCE_EQUIRECT;
	RefreshActiveSourceLDRFlag();
	m_IBLDirty = true;
	m_HardEnvironmentSwitch = true;
	if (std::find(m_AvailableEquirects.begin(), m_AvailableEquirects.end(), path) == m_AvailableEquirects.end())
	{
		m_AvailableEquirects.push_back(path);
	}
	return true;
}

bool KSkyBox::SetSixFacePath(uint32_t faceIndex, const std::string& path)
{
	if (!LoadSixFaceInternal(faceIndex, path))
	{
		return false;
	}
	m_SourceType = SKY_SOURCE_SIX_FACE;
	RefreshActiveSourceLDRFlag();
	m_IBLDirty = true;
	m_HardEnvironmentSwitch = true;
	return true;
}

bool KSkyBox::SetSixFacePaths(const std::array<std::string, 6>& paths)
{
	if (!KRenderGlobal::RenderDevice) return false;

	// Stage-load all candidate faces first so a complete failure never wipes an existing valid 6-face skybox
	std::array<IKTexturePtr, 6> stagedFaces;
	std::array<float, 6> stagedLums = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	std::array<bool, 6> stagedHDR = { false, false, false, false, false, false };
	uint32_t loadedCount = 0;
	for (uint32_t i = 0; i < 6; ++i)
	{
		if (paths[i].empty()) continue;
		IKTexturePtr tex;
		KRenderGlobal::RenderDevice->CreateTexture(tex);
		std::string errMsg;
		if (Init2DSkyTextureFromFile(tex, paths[i], false, false, stagedLums[i], stagedHDR[i], errMsg))
		{
			stagedFaces[i] = std::move(tex);
			++loadedCount;
		}
		else
		{
			SAFE_UNINIT(tex);
		}
	}

	if (loadedCount == 0)
	{
		m_LastStatus = "Failed to load any face from the selected 6-face skybox set";
		KG_LOGW(LM_RENDER, "%s", m_LastStatus.c_str());
		return false;
	}

	for (uint32_t i = 0; i < 6; ++i)
	{
		if (stagedFaces[i])
		{
			IKSamplerPtr emptySampler;
			RetireResource(m_SourceSixFaces[i], emptySampler);
			m_SourceSixFaces[i] = std::move(stagedFaces[i]);
			m_SixFacePaths[i] = paths[i];
			m_SixFaceHDRLum[i] = stagedLums[i];
			m_SixFaceIsHDR[i] = stagedHDR[i];
			m_SixFaceBindingDirty = true;
		}
		else
		{
			ClearSixFaceSlot(i);
		}
	}
	RecomputeSixFaceAutoExposure();
	if (m_SixFaceAutoExposure < 0.999f)
	{
		KG_LOG(LM_RENDER, "KSkyBox: Auto-calibrated HDR 6-face skybox exposure scale=%.3f", m_SixFaceAutoExposure);
	}

	m_SourceType = SKY_SOURCE_SIX_FACE;
	RefreshActiveSourceLDRFlag();
	m_IBLDirty = true;
	m_HardEnvironmentSwitch = true;
	m_LastStatus = (loadedCount < 6)
		? ("Loaded " + std::to_string(loadedCount) + "/6 faces (missing faces cleared to black)")
		: "Loaded all 6 skybox faces";
	return true;
}

bool KSkyBox::AutoMatchAndLoadSixFaces(const std::string& anyFacePath)
{
	if (anyFacePath.empty()) return false;

	static const std::array<std::array<const char*, 6>, 4> kTokenSets = {{
		{ "posx", "negx", "posy", "negy", "posz", "negz" },
		{ "right", "left", "top", "bottom", "front", "back" },
		{ "px", "nx", "py", "ny", "pz", "nz" },
		{ "rt", "lf", "up", "dn", "ft", "bk" }
	}};

	size_t slash = anyFacePath.find_last_of("/\\");
	std::string dir = (slash == std::string::npos) ? "" : anyFacePath.substr(0, slash + 1);
	std::string filename = (slash == std::string::npos) ? anyFacePath : anyFacePath.substr(slash + 1);
	size_t dot = filename.find_last_of('.');
	std::string stem = (dot == std::string::npos) ? filename : filename.substr(0, dot);
	std::string ext = (dot == std::string::npos) ? "" : filename.substr(dot);
	std::string lowerStem = ToLowerStr(stem);

	std::array<std::string, 6> matchedPaths{};
	bool foundPattern = false;

	for (const auto& tokens : kTokenSets)
	{
		for (uint32_t f = 0; f < 6; ++f)
		{
			const std::string tok = tokens[f];
			size_t pos = lowerStem.rfind(tok);
			if (pos != std::string::npos)
			{
				const bool leftBoundary = (pos == 0 || !std::isalnum(static_cast<unsigned char>(lowerStem[pos - 1])));
				const bool rightBoundary = (pos + tok.size() == lowerStem.size() || !std::isalnum(static_cast<unsigned char>(lowerStem[pos + tok.size()])));
				if (leftBoundary && rightBoundary)
				{
					uint32_t existCount = 0;
					std::array<std::string, 6> candidates{};
					for (uint32_t k = 0; k < 6; ++k)
					{
						std::string candidateStem = stem.substr(0, pos) + tokens[k] + stem.substr(pos + tok.size());
						std::string candidatePath = dir + candidateStem + ext;
						if (FileExistsAny(candidatePath))
						{
							candidates[k] = candidatePath;
							++existCount;
						}
					}
					if (existCount >= 2)
					{
						matchedPaths = candidates;
						foundPattern = true;
						break;
					}
				}
			}
		}
		if (foundPattern) break;
	}

	if (!foundPattern)
	{
		m_LastStatus = "Could not auto-match 6 face naming pattern (posx/right/px/rt) for: " + filename;
		KG_LOGW(LM_RENDER, "%s", m_LastStatus.c_str());
		return false;
	}
	return SetSixFacePaths(matchedPaths);
}

void KSkyBox::SetYawDegrees(float deg)
{
	if (!std::isfinite(deg)) return;
	if (std::abs(m_YawDegrees - deg) > 1e-4f)
	{
		m_YawDegrees = deg;
		m_IBLDirty = true;
	}
}

void KSkyBox::SetIntensity(float intensity)
{
	if (!std::isfinite(intensity)) return;
	intensity = std::max(intensity, 0.0f);
	if (std::abs(m_Intensity - intensity) > 1e-4f)
	{
		m_Intensity = intensity;
		m_IBLDirty = true;
	}
}

void KSkyBox::SetAutoSRGB(bool autoSrgb)
{
	if (m_AutoSRGB != autoSrgb)
	{
		m_AutoSRGB = autoSrgb;
		m_IBLDirty = true;
	}
}

void KSkyBox::SetForceSRGBToLinear(bool forceSrgb)
{
	if (m_ForceSRGBToLinear != forceSrgb)
	{
		m_ForceSRGBToLinear = forceSrgb;
		m_IBLDirty = true;
	}
}

void KSkyBox::RequestIBLRefresh(bool hardSwitch)
{
	m_IBLDirty = true;
	m_HardEnvironmentSwitch = m_HardEnvironmentSwitch || hardSwitch;
}

void KSkyBox::Update(KRHICommandList& commandList, const KCamera* camera)
{
	if (!m_Initialized) return;

	// Always flush dirty graphics pipeline bindings before any mode early-out so retired textures are never left bound
	FlushDirtyPipelineBindings(commandList);

	if (m_SkyMode == SKY_MODE_ATMOSPHERE)
	{
		const bool forceRefresh = m_IBLDirty;
		const bool hardSwitch = m_HardEnvironmentSwitch;
		m_IBLDirty = false;
		m_HardEnvironmentSwitch = false;
		KRenderGlobal::SkyAtmosphere.Update(commandList, camera, forceRefresh);
		if (hardSwitch)
		{
			NotifyDownstreamEnvironmentSwitch();
		}
		return;
	}

	if (m_IBLDirty)
	{
		const float yawRad = glm::radians(m_YawDegrees);
		const float effectiveIntensity = GetEffectiveIntensity();
		const bool srgbToLin = ResolveSRGBToLinear();
		bool updated = false;

		if (m_SourceType == SKY_SOURCE_CUBEMAP && m_SourceCubeTex && m_SourceCubeSampler)
		{
			updated = KRenderGlobal::CubeMap.UpdateFromCubemap(commandList,
				m_SourceCubeTex->GetFrameBuffer(), m_SourceCubeSampler, yawRad, effectiveIntensity, srgbToLin, false);
		}
		else if (m_SourceType == SKY_SOURCE_EQUIRECT && m_SourceEquirectTex && m_SourceEquirectSampler)
		{
			updated = KRenderGlobal::CubeMap.UpdateFromEquirect(commandList,
				m_SourceEquirectTex->GetFrameBuffer(), m_SourceEquirectSampler, yawRad, effectiveIntensity, srgbToLin, false);
		}
		else if (m_SourceType == SKY_SOURCE_SIX_FACE)
		{
			std::array<IKFrameBufferPtr, 6> faceFBs{};
			bool anyValid = false;
			for (uint32_t i = 0; i < 6; ++i)
			{
				if (m_SourceSixFaces[i])
				{
					faceFBs[i] = m_SourceSixFaces[i]->GetFrameBuffer();
					anyValid = true;
				}
			}
			if (anyValid)
			{
				updated = KRenderGlobal::CubeMap.UpdateFromSixFaces(commandList,
					faceFBs, m_SourceSixFaceSampler, yawRad, effectiveIntensity, srgbToLin, false);
			}
		}

		m_IBLDirty = false;
		if (updated)
		{
			if (m_HardEnvironmentSwitch)
			{
				NotifyDownstreamEnvironmentSwitch();
			}
			else
			{
				// Live parameter tweak (intensity / yaw / sRGB toggle): flush GI caches immediately
				// so SDFGI temporal EMA / 3D radiance cache never retain stale sky energy.
				if (KRenderGlobal::SDFGI.IsActive())
				{
					KRenderGlobal::SDFGI.RequestFullRadianceClear();
				}
				if (KRenderGlobal::Voxilzer.IsInit())
				{
					KRenderGlobal::Voxilzer.MarkDirty();
				}
				if (KRenderGlobal::ClipmapVoxilzer.IsInit())
				{
					KRenderGlobal::ClipmapVoxilzer.MarkDirty();
				}
			}
		}
		m_HardEnvironmentSwitch = false;
	}
}

bool KSkyBox::Render(IKRenderPassPtr renderPass, KRHICommandList& commandList)
{
	if (!m_Initialized) return false;

	if (m_SkyMode == SKY_MODE_ATMOSPHERE)
	{
		return KRenderGlobal::SkyAtmosphere.RenderSky(renderPass, commandList,
			KRenderGlobal::QuadDataProvider.GetVertexData(),
			KRenderGlobal::QuadDataProvider.GetIndexData());
	}

	IKPipelinePtr activePipeline = m_CubemapPipeline;
	if (m_SourceType == SKY_SOURCE_EQUIRECT)
	{
		activePipeline = m_EquirectPipeline;
	}
	else if (m_SourceType == SKY_SOURCE_SIX_FACE)
	{
		activePipeline = m_SixFacePipeline;
	}

	if (!activePipeline) return false;

	SkyBoxParamsUBO ubo;
	ubo.params = glm::vec4(glm::radians(m_YawDegrees), GetEffectiveIntensity(), ResolveSRGBToLinear() ? 1.0f : 0.0f, 0.0f);

	KDynamicConstantBufferUsage objectUsage;
	objectUsage.binding = SHADER_BINDING_OBJECT;
	objectUsage.range = sizeof(ubo);
	if (!KRenderGlobal::DynamicConstantBufferManager.Alloc(&ubo, objectUsage))
	{
		return false;
	}

	KRenderCommand command;
	command.vertexData = &KRenderGlobal::QuadDataProvider.GetVertexData();
	command.indexData = &KRenderGlobal::QuadDataProvider.GetIndexData();
	command.pipeline = activePipeline;
	if (!command.pipeline->GetHandle(renderPass, command.pipelineHandle))
	{
		return false;
	}
	command.indexDraw = true;
	command.dynamicConstantUsages.push_back(objectUsage);

	commandList.Render(command);
	return true;
}

IKTexturePtr KSkyBox::GetCubeTexture()
{
	if (KRenderGlobal::CubeMap.GetEnvCubeMap())
	{
		return KRenderGlobal::CubeMap.GetEnvCubeMap();
	}
	return m_SourceCubeTex;
}

IKSamplerPtr KSkyBox::GetSampler()
{
	if (KRenderGlobal::CubeMap.GetEnvCubeSampler())
	{
		return KRenderGlobal::CubeMap.GetEnvCubeSampler();
	}
	return m_SourceCubeSampler;
}
