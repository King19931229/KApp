#pragma once
#include "Interface/IKRenderDevice.h"
#include "Interface/IKTexture.h"
#include "Internal/VirtualTexture/KVirtualTexture.h"
#include <unordered_map>
#include "KBase/Publish/Material/KMaterialTypes.h"

class KTextureManager
{
protected:
	typedef std::unordered_map<std::string, KTextureRef> TextureMap;
	typedef std::unordered_map<size_t, KTextureRef> AnonymousTextureMap;
	typedef std::unordered_map<std::string, KVirtualTextureResourceRef> VirutalTextureMap;
	TextureMap m_Textures;
	AnonymousTextureMap m_AnonymousTextures;
	VirutalTextureMap m_VirtualTextures;
	KTextureRef m_ErrorTexture;
	KTextureRef m_WhiteTexture, m_BlackTexture, m_FlatNormalTexture;

	static bool AcquireCachedTexture(const KTextureRef& cached, KTextureRef& ref, bool async);
public:
	KTextureManager();
	~KTextureManager();

	bool Init();
	bool UnInit();
	bool RemoveUnreferenced();

	bool Acquire(const char* path, uint32_t tileNum, KVirtualTextureResourceRef& ref, bool async);
	bool Acquire(const char* path, KTextureRef& ref, bool async);
	bool Acquire(const char* name, const KCodecResult& image, KTextureRef& ref, bool async);
	bool Acquire(const char* name, const void* pRawData, size_t dataLen, uint32_t width, uint32_t height, uint32_t depth, PixelFormat format, bool cubeMap, bool bGenerateMipmap, KTextureRef& ref, bool async);

	bool GetErrorTexture(KTextureRef& ref);
	bool GetDefaultTexture(KMaterialDefaultTex kind, KTextureRef& ref);
	bool GetWhiteTexture(KTextureRef& ref);
};