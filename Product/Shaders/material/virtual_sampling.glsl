#if VIRTUAL_TEXTURE_INPUT

layout(binding = BINDING_TEXTURE8) uniform sampler2D physicalSampler0;
layout(binding = BINDING_TEXTURE9) uniform sampler2D physicalSampler1;
layout(binding = BINDING_TEXTURE10) uniform sampler2D physicalSampler2;
layout(binding = BINDING_TEXTURE11) uniform sampler2D physicalSampler3;

layout(std430, binding = BINDING_VIRTUAL_TEXTURE_DESCRIPTION) buffer VirtualTextureDescriptionBuffer { uvec4 VirtualTextureDescription[]; };
layout(std430, binding = BINDING_VIRTUAL_TEXTURE_FEEDBACK_RESULT) buffer VirtualTextureFeedbackResultBuffer { vec4 VirtualTextureFeedbackResult[]; };

#ifndef GPU_SCENE
layout(binding = BINDING_VIRTUAL_TEXTURE_BINDING)
uniform VirtualTextureBinding_DYN_UNIFORM
{
	uvec4 binding[4];
} virtual_binding;
#endif

uint VirtualTextureID(uint slot)
{
#ifdef GPU_SCENE
	return bindings[MaterialIndex[darwIndex]].binding[8u + slot];
#else
	return virtual_binding.binding[slot / 4][slot & 3];
#endif
}

vec4 SampleFromVirtualTexture(uint binding, vec2 texCoord, vec4 pageInfo)
{
#ifndef VIRTUAL_TEXTURE_FEEDBACK_PASS
	if (pageInfo.w != 1.0)
	{
		float pageX = floor(pageInfo.x * 255.0 + 0.5);
		float pageY = floor(pageInfo.y * 255.0 + 0.5);
		float pageMip = floor(pageInfo.z * 255.0 + 0.5);
		float virutalMip = floor(pageInfo.w * 255.0 + 0.5);

		uint virtualID = VirtualTextureID(binding);
		float maxVirtualMip = VirtualTextureDescription[virtualID].y;

		float tileSize = float(virtual_texture_constant.description.x);
		float paddingSize = float(virtual_texture_constant.description.y);

		vec2 texCoordInTile = fract(texCoord * exp2(maxVirtualMip - virutalMip));

		vec2 texelPos = paddingSize + (tileSize + paddingSize * 2) * vec2(pageX, pageY) + tileSize * texCoordInTile;
		vec2 texCoordInPhysical = texelPos / textureSize(physicalSampler0, int(pageMip));

		return textureLod(physicalSampler0, texCoordInPhysical, pageMip);
	}
	else
	{
		return vec4(0);
	}
#else
	return vec4(0);
#endif
}

float ComputeVirtualMipLevel(vec2 texCoord, uint binding, float mipBias)
{
	uint virtualID = VirtualTextureID(binding);

	float maxMipLevel = float(VirtualTextureDescription[virtualID].y);
	vec2 textureSize = vec2(float(VirtualTextureDescription[virtualID].w));

	vec2 uv = texCoord * textureSize;
	vec2 dx = dFdx(uv);
	vec2 dy = dFdy(uv);

	return clamp((0.5 * log2(max(dot(dx, dx), dot(dy, dy))) + 0.5 + mipBias), 0, maxMipLevel);
}

#else

vec4 SampleFromVirtualTexture(vec2 texCoord, vec4 pageInfo)
{
	return vec4(0);
}

#endif

#if VIRTUAL_TEXTURE_INPUT

#if defined(VIRTUAL_TEXTURE_FEEDBACK_PASS)

layout(binding = BINDING_VIRTUAL_TEXTURE_FEEDBACK_TARGET)
uniform VirtualTextureFeedback_DYN_UNIFORM
{
	uvec4 miscs;
	uvec4 miscs2;
} virtual_feedback;

void WriteVirtualFeedback(vec2 texCoord, uint binding)
{
	uint virtualTargetBinding = virtual_feedback.miscs.x;
	float feedbackRatio = float(virtual_texture_constant.description2.x);
	if (virtualTargetBinding == binding)
	{
		uint virtualID = virtual_feedback.miscs.y;
		vec2 tableSize = vec2(virtual_feedback.miscs.zw);

		uint mipBias = virtual_feedback.miscs2.x;
		uint maxMip = max(virtual_feedback.miscs2.y, 1u) - 1u;
		vec2 textureSize = vec2(virtual_feedback.miscs2.zw);

		vec2 page = floor(fract(texCoord) * tableSize);

		vec2 uv = texCoord * textureSize;
		vec2 dx = dFdx(uv) / feedbackRatio;
		vec2 dy = dFdy(uv) / feedbackRatio;
		uint mip = clamp(uint(0.5 * log2(max(dot(dx, dx), dot(dy, dy))) + 0.5 + mipBias), 0, maxMip);

		FeedbackRT = vec4(page / 255.0, mip / 255.0, virtualID / 255.0);
	}
}

#elif defined(BASE_PASS)

// A batched draw has no per-instance feedback UBO. Rotate one slot per frame
// and fetch the page table metadata from the shared VT description buffer.
void WriteVirtualFeedback(vec2 uv, uint binding)
{
	uvec4 frame = virtual_texture_constant.description2;
	uint target = (frame.z + 4u * frame.w) % 8u;
	if (target != binding) return;
	uint virtualID = VirtualTextureID(binding);
	uvec4 desc = VirtualTextureDescription[virtualID];
	uint ratio = max(frame.x, 1u);
	uvec2 pixel = uvec2(gl_FragCoord.xy);
	float mip = ComputeVirtualMipLevel(uv, binding, 0.0);
	if (all(equal(pixel % ratio, uvec2((ratio - 1u) / 2u))))
	{
		uvec2 page = uvec2(floor(fract(uv) * float(desc.x)));
		uint width = virtual_texture_constant.description.z;
		uint writePos = pixel.x / ratio + (pixel.y / ratio) * width;
		if (writePos < frame.y) VirtualTextureFeedbackResult[writePos] = vec4(page, round(mip), virtualID) / 255.0;
	}
}

#else

void WriteVirtualFeedback(vec2 uv, uint binding)
{
}

#endif // VIRTUAL_TEXTURE_FEEDBACK_PASS
#endif // VIRTUAL_TEXTURE_INPUT
