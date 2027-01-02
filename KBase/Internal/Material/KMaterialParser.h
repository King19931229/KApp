#pragma once
#include "KMaterialScanner.h"

namespace KMaterialLang
{
	struct Field
	{
		Token name, type, value, low, high;
		std::vector<Token> components;
		std::vector<std::pair<Token, Token>> attributes;
	};

	struct Declaration
	{
		bool instance = false;
		Token name, parent, paramsEnd, end;
		std::vector<Token> imports;
		std::vector<Field> properties, params, textures;
	};

	bool ParseDeclaration(const Context& context, const std::string& text, Declaration& decl);
	uint64_t HashText(uint64_t hash, const std::string& text);
	void ApplyPipelineHash(KMaterialDesc& desc);
}
