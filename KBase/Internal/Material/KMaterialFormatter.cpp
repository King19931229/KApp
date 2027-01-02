#include "KMaterialParser.h"
#include <cstring>
#include <iomanip>
#include <map>
#include <sstream>

namespace KMaterialLang
{
	bool Format(const std::string& path, const std::string& text, std::string& output, Diagnostics& diagnostics)
	{
		Context context{ path, diagnostics };
		Declaration decl;
		if (!ParseDeclaration(context, text, decl)) return false;
		std::map<size_t, size_t> bodies;
		for (const auto& field : decl.properties)
			if (field.value.kind == RawBlock) bodies[field.value.offset - 1] = field.value.length;
		Scanner scanner(context, text);
		std::string formatted;
		size_t cursor = 0, depth = 0;
		int last = Eof;
		for (Token token = scanner.Next(); token.kind != Eof; token = scanner.Next())
		{
			if (token.kind == '}') --depth;
			auto trivia = text.substr(cursor, token.offset - cursor);
			if (trivia.find_first_not_of(" \t\r\n") != std::string::npos)
				formatted += trivia;
			else if (last == '{' || last == ';' || last == '}' || token.kind == '}')
				formatted += "\n" + std::string(depth, '\t');
			else if (last != Eof && last != '(' && last != '[' && last != DotDot && token.kind != DotDot &&
				token.kind != ';' && token.kind != ',' && token.kind != ')' && token.kind != ']' && token.kind != '(')
				formatted += " ";
			formatted.append(text, token.offset, token.length);
			cursor = token.offset + token.length;
			last = token.kind;
			if (token.kind == '{')
			{
				if (bodies.count(token.offset))
				{
					Token raw = scanner.ScanRawBlock(token);
					formatted.append(text, raw.offset, raw.length + 1);
					cursor = raw.offset + raw.length + 1;
					last = '}';
				}
				else ++depth;
			}
		}
		formatted += text.substr(cursor);
		if (formatted.empty() || formatted.back() != '\n') formatted += '\n';
		output = std::move(formatted);
		return true;
	}

	static std::string Literal(const KMaterialParamFieldDesc& field, const uint8_t* data)
	{
		uint32_t bits;
		std::memcpy(&bits, data, 4);
		if (field.type == KMaterialParamType::Bool) return bits ? "true" : "false";
		std::ostringstream stream;
		stream.imbue(std::locale::classic());
		stream << std::setprecision(9);
		if (field.type == KMaterialParamType::Int || field.type >= KMaterialParamType::IVec2)
			stream << int32_t(bits);
		else
		{
			float number;
			std::memcpy(&number, &bits, 4);
			stream << number;
		}
		return stream.str();
	}

	bool WriteValues(const std::string& text, const KMaterialDesc& desc, const std::vector<uint8_t>& bytes,
		std::string& output, Diagnostics& diagnostics)
	{
		Declaration decl;
		if (bytes.size() != desc.paramBlockSize || !ParseDeclaration({ desc.sourcePath, diagnostics }, text, decl)) return false;
		std::map<size_t, std::pair<size_t, std::string>, std::greater<size_t>> edits;
		std::string added;
		for (const auto& field : desc.params)
		{
			const Field* source = nullptr;
			for (const auto& entry : decl.params) if (entry.name.text == field.name) source = &entry;
			if (!source && !decl.instance) return false;
			if (!source && !std::memcmp(bytes.data() + field.offset, field.defaultData, field.size)) continue;
			if (!source) added += "\n\t\t" + field.name + " = " + (field.size > 4 ? std::string(ParamTypes[size_t(field.type)]) + "(" : "");
			for (uint32_t offset = 0; offset < field.size; offset += 4)
			{
				auto value = Literal(field, bytes.data() + field.offset + offset);
				if (!source) added += (offset ? ", " : "") + value;
				else
				{
					if (field.size > 4 && source->components.size() != field.size / 4) return false;
					const Token& token = field.size == 4 ? source->value : source->components[offset / 4];
					edits[token.offset] = { token.length, value };
				}
			}
			if (!source) added += field.size > 4 ? ");" : ";";
		}
		if (!added.empty())
		{
			if (decl.paramsEnd.kind == Eof) edits[decl.end.offset] = { 0, "\n\tparams {" + added + "\n\t}\n" };
			else edits[decl.paramsEnd.offset] = { 0, added + "\n\t" };
		}
		output = text;
		for (const auto& edit : edits) output.replace(edit.first, edit.second.first, edit.second.second);
		return true;
	}
}
