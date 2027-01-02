#pragma once
#include "KBase/Publish/Material/KMaterialLang.h"

namespace KMaterialLang
{
	enum Kind { Identifier = 256, Number, String, DotDot, RawBlock, Eof };
	struct Token
	{
		int kind = Eof; // Single-character punctuation uses its ASCII value.
		std::string text;
		uint32_t line = 1, column = 1;
		size_t offset = 0, length = 0;
	};

	struct Context
	{
		const std::string& path;
		Diagnostics& diagnostics;
		void Error(const Token& at, std::string code, std::string message, std::string hint = "") const
		{
			diagnostics.push_back({ KMaterialDiagnostic::Severity::Error, code, path, at.line, at.column, message, hint });
		}
	};

	class Scanner
	{
		const Context& context;
		const std::string& source;
		size_t pos = 0;
		uint32_t line = 1, column = 1;
		char Peek(size_t distance = 0) const;
		char Advance();
		Token Start() const;
		Token Finish(Token token, int kind) const;
		bool Comment();
		void Quoted(Token& token, bool raw);
	public:
		Scanner(const Context& context, const std::string& source);
		Token Next();
		Token ScanRawBlock(const Token& opening);
	};
}
