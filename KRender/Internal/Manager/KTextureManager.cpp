#include "KTextureManager.h"
#include "KBase/Interface/IKFileSystem.h"
#include "KBase/Publish/KHash.h"
#include "Internal/VirtualTexture/KVirtualTextureManager.h"
#include "Internal/KRenderGlobal.h"

KTextureManager::KTextureManager()
{
}

KTextureManager::~KTextureManager()
{
	assert(m_Textures.empty());
	assert(!m_ErrorTexture);
	assert(!m_WhiteTexture);
}

bool KTextureManager::Init()
{
	UnInit();
	ASSERT_RESULT(Acquire("Textures/Error.png", m_ErrorTexture, false));
	const uint32_t white = 0xffffffff;
	ASSERT_RESULT(Acquire("White", &white, sizeof(white), 1, 1, 1, PF_R8G8B8A8_UNORM, false, false, m_WhiteTexture, false));
	const uint32_t black = 0xff000000, flatNormal = 0xffff8080;
	ASSERT_RESULT(Acquire("Black", &black, sizeof(black), 1, 1, 1, PF_R8G8B8A8_UNORM, false, false, m_BlackTexture, false));
	ASSERT_RESULT(Acquire("FlatNormal", &flatNormal, sizeof(flatNormal), 1, 1, 1, PF_R8G8B8A8_UNORM, false, false, m_FlatNormalTexture, false));
	return true;
}

bool KTextureManager::UnInit()
{
	m_ErrorTexture.Release();
	m_WhiteTexture.Release();
	m_BlackTexture.Release();
	m_FlatNormalTexture.Release();

	for(auto it = m_Textures.begin(), itEnd = m_Textures.end(); it != itEnd; ++it)
	{
		KTextureRef& ref = it->second;
		ASSERT_RESULT(ref.GetRefCount() == 1);
	}
	m_Textures.clear();

	for (auto it = m_AnonymousTextures.begin(), itEnd = m_AnonymousTextures.end(); it != itEnd; ++it)
	{
		KTextureRef& ref = it->second;
		ASSERT_RESULT(ref.GetRefCount() == 1);
	}
	m_AnonymousTextures.clear();

	for (auto it = m_VirtualTextures.begin(), itEnd = m_VirtualTextures.end(); it != itEnd; ++it)
	{
		KVirtualTextureResourceRef& ref = it->second;
		ASSERT_RESULT(ref.GetRefCount() == 1);
	}
	m_VirtualTextures.clear();

	return true;
}

bool KTextureManager::RemoveUnreferenced()
{
	for (auto it = m_Textures.begin(); it != m_Textures.end();)
	{
		const KTextureRef& ref = it->second;
		if (ref.GetRefCount() == 1 && ref.Get().use_count() == 1)
		{
			it = m_Textures.erase(it);
		}
		else
		{
			++it;
		}
	}
	for (auto it = m_AnonymousTextures.begin(); it != m_AnonymousTextures.end();)
	{
		const KTextureRef& ref = it->second;
		if (ref.GetRefCount() == 1 && ref.Get().use_count() == 1)
		{
			it = m_AnonymousTextures.erase(it);
		}
		else
		{
			++it;
		}
	}
	for (auto it = m_VirtualTextures.begin(); it != m_VirtualTextures.end();)
	{
		const KVirtualTextureResourceRef& ref = it->second;
		if (ref.GetRefCount() == 1)
		{
			it = m_VirtualTextures.erase(it);
		}
		else
		{
			++it;
		}
	}
	return true;
}

bool KTextureManager::Acquire(const char* path, uint32_t tileNum, KVirtualTextureResourceRef& ref, bool async)
{
	auto it = m_VirtualTextures.find(path);

	if (it != m_VirtualTextures.end())
	{
		ref = it->second;
		return true;
	}

	if (KRenderGlobal::VirtualTextureManager.Acqiure(path, tileNum, ref))
	{
		m_VirtualTextures[path] = ref;
		return true;
	}
	
	ref.Release();
	return false;
}

bool KTextureManager::AcquireCachedTexture(const KTextureRef& cached, KTextureRef& ref, bool async)
{
	if (!async)
	{
		const ResourceState state = cached->GetResourceState();
		// 同步请求接管待上传纹理，InitDevice 会先取消原上传任务。
		if (state != RS_DEVICE_LOADED && (!IsResourceLoading(state) || !cached->InitDevice(false)))
		{
			return false;
		}
	}
	ref = cached;
	return true;
}

bool KTextureManager::Acquire(const char* path, KTextureRef& ref, bool async)
{
	auto it = m_Textures.find(path);

	if (it != m_Textures.end())
	{
		return AcquireCachedTexture(it->second, ref, async);
	}

	IKTexturePtr texture;
	KRenderGlobal::RenderDevice->CreateTexture(texture);
	if (texture->InitMemoryFromFile(path, true, async))
	{
		if (texture->InitDevice(async))
		{
			ref = KTextureRef(texture, [this](IKTexturePtr texture)
			{
				texture->UnInit();
			});
			m_Textures[path] = ref;
			return true;
		}
	}
	SAFE_UNINIT(texture);
	return false;
}

bool KTextureManager::Acquire(const char* name, const KCodecResult& image, KTextureRef& ref, bool async)
{
	if (!image.pData) return false;
	const auto data = image.pData->GetData();
	const auto size = image.pData->GetSize();
	if (!image.normalXYInRA && image.uMipmap == 1 && !image.bCompressed)
		return Acquire(name, data, size, image.uWidth, image.uHeight, image.uDepth,
			image.eFormat, image.bCubemap, true, ref, async);

	const auto& levels = image.pData->GetSubImageInfo();
	if (levels.empty()) return false;
	size_t hash = KHash::BKDR(reinterpret_cast<const char*>(data), size);
	KHash::HashCombine(hash, image.eFormat);
	KHash::HashCombine(hash, image.normalXYInRA);
	KHash::HashCombine(hash, image.bCubemap);
	KHash::HashCombine(hash, image.uDepth);
	KHash::HashCombine(hash, image.uMipmap);
	for (const auto& level : levels)
	{
		if (level.uOffset > size || level.uSize > size - level.uOffset) return false;
		KHash::HashCombine(hash, level.uWidth);
		KHash::HashCombine(hash, level.uHeight);
		KHash::HashCombine(hash, level.uOffset);
		KHash::HashCombine(hash, level.uMipmapIndex);
		KHash::HashCombine(hash, level.uFaceIndex);
	}
	auto it = m_AnonymousTextures.find(hash);
	if (it != m_AnonymousTextures.end()) return AcquireCachedTexture(it->second, ref, async);
	IKTexturePtr texture;
	KRenderGlobal::RenderDevice->CreateTexture(texture);
	if (!texture->InitMemoryFromCodec(image, name, true) || !texture->InitDevice(async))
	{
		SAFE_UNINIT(texture);
		return false;
	}
	ref = KTextureRef(texture, [](IKTexturePtr t) { t->UnInit(); });
	m_AnonymousTextures[hash] = ref;
	return true;
}

bool KTextureManager::Acquire(const char* name, const void* pRawData, size_t dataLen, uint32_t width, uint32_t height, uint32_t depth, PixelFormat format, bool cubeMap, bool bGenerateMipmap, KTextureRef& ref, bool async)
{
	if (pRawData)
	{
		size_t hash = KHash::BKDR((const char*)pRawData, dataLen);
		KHash::HashCombine(hash, KHash::HashCompute(width));
		KHash::HashCombine(hash, KHash::HashCompute(height));
		KHash::HashCombine(hash, KHash::HashCompute(depth));
		KHash::HashCombine(hash, KHash::HashCompute(format));
		KHash::HashCombine(hash, KHash::HashCompute(cubeMap));
		KHash::HashCombine(hash, KHash::HashCompute(bGenerateMipmap));

		auto it = m_AnonymousTextures.find(hash);

		if (it != m_AnonymousTextures.end())
		{
			return AcquireCachedTexture(it->second, ref, async);
		}

		IKTexturePtr texture;
		KRenderGlobal::RenderDevice->CreateTexture(texture);
		if (texture->InitMemoryFromData(pRawData, name, width, height, depth, format, cubeMap, bGenerateMipmap, async))
		{
			if (texture->InitDevice(async))
			{
				ref = KTextureRef(texture, [this](IKTexturePtr texture)
				{
					texture->UnInit();
				});
				m_AnonymousTextures[hash] = ref;
				return true;
			}
		}

		SAFE_UNINIT(texture);
		return false;
	}
	return false;
}

bool KTextureManager::GetErrorTexture(KTextureRef& ref)
{
	if (m_ErrorTexture)
	{
		ref = m_ErrorTexture;
		return true;
	}
	return false;
}

bool KTextureManager::GetWhiteTexture(KTextureRef& ref)
{
	if (!m_WhiteTexture) return false;
	ref = m_WhiteTexture;
	return true;
}
bool KTextureManager::GetDefaultTexture(KMaterialDefaultTex kind, KTextureRef& ref)
{
	ref = kind == KMaterialDefaultTex::Black ? m_BlackTexture :
		kind == KMaterialDefaultTex::FlatNormal ? m_FlatNormalTexture : m_WhiteTexture;
	return ref.Get() != nullptr;
}
