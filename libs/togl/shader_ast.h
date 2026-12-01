#pragma once

#include "togl/d3d9_shader_tokens.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

namespace togl
{
struct ShaderAstError : std::runtime_error { using std::runtime_error::runtime_error; };

enum class ShaderStage { Vertex, Pixel };

struct RegisterOperand
{
	uint32_t word;
	unsigned type() const
	{
		return ((word & D3DSP_REGTYPE_MASK) >> D3DSP_REGTYPE_SHIFT) |
		       ((word & D3DSP_REGTYPE_MASK2) >> D3DSP_REGTYPE_SHIFT2);
	}
	unsigned index() const { return word & D3DSP_REGNUM_MASK; }
};

// Packed pre-order tree. A structured instruction owns the nodes up to its closer,
// split at elseIndex when present. Keep the original words for operand encoding and diagnostics.
struct ShaderInstruction
{
	static constexpr size_t absent = size_t(-1);
	D3DSHADER_INSTRUCTION_OPCODE_TYPE opcode;
	std::span<const uint32_t> words;
	size_t wordOffset;
	size_t elseIndex = absent, closer = absent;
	bool elided = false;

	uint32_t control() const { return words.front(); }
	std::span<const uint32_t> operands() const { return words.subspan(1); }
	size_t nextSibling(size_t self) const { return (closer == absent ? self : closer) + 1; }
};

struct ShaderAst
{
	ShaderStage stage;
	unsigned major, minor;
	std::vector<ShaderInstruction> instructions;
};

// The bytecode backing the instruction/operand views must outlive the AST.
ShaderAst DecodeShader(std::span<const uint32_t> code);
void OptimizeShader(ShaderAst &shader);
}
