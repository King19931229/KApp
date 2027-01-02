#include "KMaterialParser.h"
#include <set>

namespace KMaterialLang
{
	class Parser
	{
		struct SyntaxError {};
		const Context& context;
		Scanner scanner;
		Token current;
		Declaration& decl;

		Token Take()
		{
			Token token = current;
			current = scanner.Next();
			return token;
		}

		bool Match(int kind)
		{
			if (current.kind != kind) return false;
			Take();
			return true;
		}

		Token Consume(int kind)
		{
			if (current.kind == kind) return Take();
			std::string expected = kind == Identifier ? "identifier" : kind == Number ? "number" :
				kind == String ? "quoted string" : kind == DotDot ? ".." : kind == Eof ? "end of file" : std::string(1, char(kind));
			context.Error(current, "E_SYNTAX", "Expected " + expected + ", got '" + current.text + "'");
			throw SyntaxError{};
		}

		Token Name(std::set<std::string>& names)
		{
			Token key = Consume(Identifier);
			if (!names.insert(key.text).second) context.Error(key, "E_DUPLICATE", "Duplicate declaration: " + key.text);
			return key;
		}

		void Attributes(Field& field, int close)
		{
			std::set<std::string> names;
			do
			{
				Token key = Name(names);
				Consume('=');
				field.attributes.emplace_back(key, Consume(Identifier));
			} while (Match(','));
			Consume(close);
		}

		void Texture(Field& field)
		{
			if (decl.instance)
			{
				Consume('=');
				field.value = Consume(String);
				if (Match('{')) Attributes(field, '}');
			}
			else
			{
				Consume(':');
				field.type = Consume(Identifier);
				Consume('(');
				Attributes(field, ')');
			}
		}

		void Parameter(Field& field)
		{
			if (!decl.instance)
			{
				Consume(':');
				field.type = Consume(Identifier);
			}
			Consume('=');
			field.value = current.kind == Number ? Take() : Consume(Identifier);
			if (field.value.kind == Identifier && Match('('))
			{
				do field.components.push_back(Consume(Number)); while (Match(','));
				Consume(')');
			}
			if (!decl.instance && Match('['))
			{
				field.low = Consume(Number);
				Consume(DotDot);
				field.high = Consume(Number);
				Consume(']');
			}
		}

		void Property(Field& field)
		{
			if (current.kind == '{')
			{
				field.value = scanner.ScanRawBlock(current);
				current = scanner.Next();
				return;
			}
			Consume('=');
			if (field.name.text == "imports")
			{
				Consume('[');
				do decl.imports.push_back(Consume(String)); while (Match(','));
				Consume(']');
			}
			else field.value = current.kind == String ? Take() : Consume(Identifier);
			Consume(';');
		}

		enum class Block { Root, Textures, Params };
		void ParseBlock(Block block)
		{
			Consume('{');
			std::set<std::string> names;
			while (current.kind != '}' && current.kind != Eof)
			{
				size_t start = current.offset;
				try
				{
					Field field;
					field.name = Name(names);
					if (block == Block::Root)
					{
						if (field.name.text == "params") ParseBlock(Block::Params);
						else if (field.name.text == "textures") ParseBlock(Block::Textures);
						else
						{
							Property(field);
							decl.properties.push_back(std::move(field));
						}
					}
					else
					{
						if (block == Block::Textures) Texture(field);
						else Parameter(field);
						Consume(';');
						(block == Block::Textures ? decl.textures : decl.params).push_back(std::move(field));
					}
				}
				catch (SyntaxError&)
				{
					// Leave the next declaration or closing brace for the enclosing block.
					while (current.kind != Eof && current.kind != '}')
					{
						if (current.kind == Identifier && current.offset != start) break;
						if (Take().kind == ';') break;
					}
				}
			}
			if (block == Block::Params) decl.paramsEnd = current;
			if (block == Block::Root) decl.end = current;
			Consume('}');
		}

	public:
		Parser(const Context& ctx, const std::string& text, Declaration& output)
			: context(ctx), scanner(ctx, text), decl(output) {}

		void Run()
		{
			current = scanner.Next();
			Token keyword = Consume(Identifier);
			decl.instance = keyword.text == "instance";
			if (!decl.instance && keyword.text != "material")
				context.Error(keyword, "E_SYNTAX", "Expected material or instance");
			decl.name = Consume(String);
			if (decl.name.text.empty()) context.Error(decl.name, "E_NAME", "Material name cannot be empty");
			if (decl.instance)
			{
				Consume(':');
				decl.parent = Consume(String);
			}
			ParseBlock(Block::Root);
			Consume(Eof);
		}

		friend bool ParseDeclaration(const Context&, const std::string&, Declaration&);
	};

	bool ParseDeclaration(const Context& context, const std::string& text, Declaration& decl)
	{
		size_t before = context.diagnostics.size();
		try { Parser(context, text, decl).Run(); }
		catch (Parser::SyntaxError&) { return false; }
		return context.diagnostics.size() == before;
	}
}
