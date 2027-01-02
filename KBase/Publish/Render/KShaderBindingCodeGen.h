#pragma once
#include <string>

inline std::string BuildBindingGenerateCode(unsigned* textureBase = nullptr)
{
	std::string code;
	unsigned binding = 0;
	auto defineBinding = [&](const char* name)
	{
		code += std::string("#define BINDING_") + name + " " + std::to_string(binding++) + "\n";
	};

	#define VERTEX_SEMANTIC(NAME, LOCATION) code += "#define " #NAME " " #LOCATION "\n";
	#define CONSTANT_BUFFER_BINDING(NAME) defineBinding(#NAME);
	#define STORAGE_BUFFER_BINDING(NAME) defineBinding(#NAME);
	#define TEXTURE_BINDING(SLOT) if (textureBase && SLOT == 0) *textureBase = binding; defineBinding("TEXTURE" #SLOT);
	#include "KVertexSemantic.inl"
	#include "KShaderBinding.inl"
	#undef TEXTURE_BINDING
	#undef STORAGE_BUFFER_BINDING
	#undef CONSTANT_BUFFER_BINDING
	#undef VERTEX_SEMANTIC
	return code;
}
