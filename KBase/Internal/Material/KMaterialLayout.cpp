#include "KBase/Publish/Material/KMaterialLang.h"
#include <cstring>

namespace KMaterialLang
{
	void ComputeLayout(KMaterialDesc& desc)
	{
		constexpr uint32_t sizes[] = { 4, 4, 4, 8, 12, 16, 8, 12, 16 };
		uint32_t cursor = 0;
		for (auto& field : desc.params)
		{
			field.size = sizes[size_t(field.type)];
			uint32_t alignment = field.size == 12 ? 16 : field.size;
			field.offset = (cursor + alignment - 1) & ~(alignment - 1);
			cursor = field.offset + field.size;
		}
		desc.flagsOffset = cursor;
		desc.paramBlockSize = (cursor + 4 + 15) & ~15u;
	}

	void UpdateTextureFlags(KMaterialInstanceDesc& instance)
	{
		uint32_t flags = 0;
		const auto& desc = instance.resolvedTemplate;
		for (const auto& texture : instance.textureOverrides)
		{
			for (const auto& slot : desc.textures)
			{
				if (slot.name != texture.slotName) continue;
				flags |= 1u << (16 + slot.slotIndex);
				if (slot.name == "normal") flags |= HasNormalMap;
				if (slot.srgb) flags |= 1u << slot.slotIndex;
			}
		}
		std::memcpy(instance.initialParamBytes.data() + desc.flagsOffset, &flags, sizeof(flags));
	}

	void InitializeParameters(KMaterialInstanceDesc& instance)
	{
		const auto& desc = instance.resolvedTemplate;
		instance.initialParamBytes.assign(desc.paramBlockSize, 0);
		for (const auto& field : desc.params)
			std::memcpy(instance.initialParamBytes.data() + field.offset, field.defaultData, field.size);
		UpdateTextureFlags(instance);
	}
}
