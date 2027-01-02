#include "KMaterialScanner.h"
#include <cctype>
#include <cstring>

namespace KMaterialLang
{
	Scanner::Scanner(const Context& context, const std::string& source)
		: context(context), source(source)
	{
		if (source.compare(0, 3, "\xef\xbb\xbf") == 0) pos = 3;
	}

	char Scanner::Peek(size_t distance) const
	{
		return pos + distance < source.size() ? source[pos + distance] : '\0';
	}

	char Scanner::Advance()
	{
		char c = source[pos++];
		if (c == '\n')
		{
			++line;
			column = 1;
		}
		else if ((c & 0xc0) != 0x80) ++column;
		return c;
	}

	Token Scanner::Start() const
	{
		return { Eof, "", line, column, pos, 0 };
	}

	Token Scanner::Finish(Token token, int kind) const
	{
		token.kind = kind;
		token.length = pos - token.offset;
		if (kind != String) token.text = source.substr(token.offset, token.length);
		return token;
	}

	bool Scanner::Comment()
	{
		if (Peek() != '/') return false;
		if (Peek(1) == '/')
		{
			while (pos < source.size() && Peek() != '\n') Advance();
			return true;
		}
		if (Peek(1) != '*') return false;
		Token start = Start();
		Advance();
		Advance();
		unsigned depth = 1;
		while (depth && pos < source.size())
		{
			char c = Advance();
			if (c == '/' && Peek() == '*') { Advance(); ++depth; }
			else if (c == '*' && Peek() == '/') { Advance(); --depth; }
		}
		if (depth) context.Error(start, "E_COMMENT", "Unterminated block comment");
		return true;
	}

	void Scanner::Quoted(Token& token, bool raw)
	{
		char quote = Advance();
		while (pos < source.size() && Peek() != '\n')
		{
			char c = Advance();
			if (c == quote) return;
			if (c == '\\' && pos < source.size())
			{
				c = Advance();
				if (!raw && c != '\\' && c != '"') context.Error(token, "E_ESCAPE", "Invalid string escape");
			}
			if (!raw) token.text += c;
		}
		context.Error(token, "E_STRING", "Unterminated string");
	}

	Token Scanner::ScanRawBlock(const Token& opening)
	{
		Token start = Start();
		unsigned depth = 1;
		while (pos < source.size())
		{
			if (Comment()) continue;
			if (Peek() == '"' || Peek() == '\'')
			{
				Token quote = Start();
				Quoted(quote, true);
				continue;
			}
			if (Peek() == '{') ++depth;
			if (Peek() == '}' && !--depth)
			{
				Token raw = Finish(start, RawBlock);
				Advance();
				return raw;
			}
			Advance();
		}
		context.Error(opening, "E_RAW_BLOCK", "Unterminated GLSL block");
		return Finish(start, RawBlock);
	}

	Token Scanner::Next()
	{
		auto digit = [](char c) { return c >= '0' && c <= '9'; };
		auto alpha = [](char c) { return c == '_' || std::isalpha(static_cast<unsigned char>(c)); };
		while (pos < source.size())
		{
			if (Comment()) continue;
			if (std::isspace(static_cast<unsigned char>(Peek()))) { Advance(); continue; }
			Token start = Start();
			char c = Peek();
			if (c == '"')
			{
				Quoted(start, false);
				return Finish(start, String);
			}
			if (alpha(c))
			{
				while (alpha(Peek()) || digit(Peek())) Advance();
				return Finish(start, Identifier);
			}
			if (c == '.' && Peek(1) == '.')
			{
				Advance();
				Advance();
				return Finish(start, DotDot);
			}
			if (digit(c) || c == '+' || c == '-' || c == '.')
			{
				if (c == '+' || c == '-') Advance();
				bool digits = digit(Peek());
				while (digit(Peek())) Advance();
				if (Peek() == '.' && Peek(1) != '.')
				{
					Advance();
					digits |= digit(Peek());
					while (digit(Peek())) Advance();
				}
				if (Peek() == 'e' || Peek() == 'E')
				{
					Advance();
					if (Peek() == '+' || Peek() == '-') Advance();
					digits &= digit(Peek());
					while (digit(Peek())) Advance();
				}
				if (!digits) context.Error(start, "E_NUMBER", "Malformed numeric literal");
				return Finish(start, Number);
			}
			Advance();
			if (c && std::strchr("{}()[]:=,;", c)) return Finish(start, c);
			context.Error(start, "E_TOKEN", "Unexpected character");
		}
		return Start();
	}
}
