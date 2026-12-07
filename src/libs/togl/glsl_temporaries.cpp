#include "glsl_temporaries.h"

#include <array>
#include <bit>
#include <charconv>

namespace togl
{
namespace
{
constexpr std::string_view lanes = "xyzw";
constexpr unsigned allLanes = 15;

bool Identifier(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

// The emitter declares one rN per statement. Inspect its lowered operands, including helper
// writes and reads that were not explicit in the D3D instruction (e.g. CMP's saved destination).
template<typename Visit>
void VisitTemps(std::string_view text, Visit visit)
{
	for (size_t i = 0; i < text.size();)
	{
		if (text[i] == '#' || text.substr(i, 2) == "//")
		{
			const auto end = text.find('\n', i);
			i = end == text.npos ? text.size() : end + 1;
			continue;
		}
		if (text.substr(i, 2) == "/*")
		{
			const auto end = text.find("*/", i + 2);
			i = end == text.npos ? text.size() : end + 2;
			continue;
		}
		const size_t begin = i++;
		if (!Identifier(text[begin]))
			continue;
		while (i < text.size() && Identifier(text[i]))
			++i;
		const auto name = text.substr(begin, i - begin);
		if (name.size() < 2 || name.front() != 'r')
			continue;
		unsigned reg;
		const auto [end, error] = std::from_chars(name.data() + 1, name.data() + name.size(), reg);
		if (error != std::errc{} || end != name.data() + name.size() || reg >= 32)
			continue;
		const bool declaration = begin >= 5 && text.substr(begin - 5, 5) == "vec4 " && text.substr(i, 1) == ";";
		std::string_view swizzle;
		unsigned mask = allLanes;
		if (text.substr(i, 1) == ".")
		{
			const auto first = ++i;
			while (i < text.size() && Identifier(text[i]))
				++i;
			swizzle = text.substr(first, i - first);
			if (!swizzle.empty() && swizzle.size() <= 4 && swizzle.find_first_not_of(lanes) == text.npos)
			{
				mask = 0;
				for (char c : swizzle)
					mask |= 1u << lanes.find(c);
			}
		}
		visit(reg, declaration, begin, i, name, swizzle, mask);
	}
}

struct Temp
{
	std::array<unsigned, 4> groups{};
	bool declared = false;

	void Join(unsigned mask)
	{
		for (unsigned group : groups)
			if (group & mask)
				mask |= group;
		for (unsigned lane = 0; lane < 4; ++lane)
			if (mask & (1u << lane))
				groups[lane] = mask;
	}

	bool CanSplit() const
	{
		return declared && groups[0] != allLanes && (groups[0] | groups[1] | groups[2] | groups[3]);
	}
};

void AppendName(std::string &out, std::string_view name, unsigned group)
{
	out.append(name);
	out += '_';
	for (unsigned lane = 0; lane < 4; ++lane)
		if (group & (1u << lane))
			out += lanes[lane];
}
}

std::string SplitGlslTemporaries(std::string_view glsl)
{
	std::array<Temp, 32> temps{};
	VisitTemps(glsl, [&](unsigned reg, bool decl, size_t, size_t, std::string_view, std::string_view, unsigned mask) {
		if (decl)
			temps[reg].declared = true;
		else
			temps[reg].Join(mask);
	});
	std::string out;
	size_t copied = 0;
	VisitTemps(glsl, [&](unsigned reg, bool decl, size_t begin, size_t end, std::string_view name,
	                    std::string_view swizzle, unsigned mask) {
		const auto &temp = temps[reg];
		if (!temp.CanSplit())
			return;
		if (out.empty())
			out.reserve(glsl.size());
		out.append(glsl.substr(copied, (decl ? begin - 5 : begin) - copied));
		copied = end;
		if (decl)
		{
			constexpr std::string_view types[]{"", "float ", "vec2 ", "vec3 "};
			for (unsigned lane = 0; lane < 4; ++lane)
			{
				const unsigned group = temp.groups[lane];
				if (group && (group & -group) == (1u << lane))
				{
					if (copied != end)
						out += "\n\t";
					out += types[std::popcount(group)];
					AppendName(out, name, group);
					out += ';';
					copied = end + 1;
				}
			}
			return;
		}
		const unsigned group = temp.groups[std::countr_zero(mask)];
		AppendName(out, name, group);
		const unsigned width = std::popcount(group);
		if (width == 1 && swizzle.size() == 1)
			return;
		// A repeated scalar swizzle is a broadcast. Keep the original expression width.
		if (width == 1)
		{
			out.resize(out.size() - name.size() - 2);
			out += "vec";
			out += char('0' + swizzle.size());
			out += '(';
			AppendName(out, name, group);
			out += ')';
			return;
		}
		std::array<char, 4> remapped{};
		for (size_t i = 0; i < swizzle.size(); ++i)
			remapped[i] = lanes[std::popcount(group & ((1u << lanes.find(swizzle[i])) - 1))];
		const std::string_view suffix(remapped.data(), swizzle.size());
		if (suffix != lanes.substr(0, width))
		{
			out += '.';
			out += suffix;
		}
	});
	if (copied != 0)
		out.append(glsl.substr(copied));
	return out;
}
}
