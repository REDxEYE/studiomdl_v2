#include "shader_ast.h"

#include <array>
#include <string>

namespace togl
{
namespace
{
[[noreturn]] void Invalid(size_t offset, const char *message)
{
	throw ShaderAstError(std::string(message) + " at bytecode word " + std::to_string(offset));
}

// SM1 opcodes do not carry a length. Only the subset the legacy GLSL emitter can lower is needed.
size_t Sm1Operands(D3DSHADER_INSTRUCTION_OPCODE_TYPE op, size_t offset, const ShaderAst &shader)
{
	switch (op)
	{
	case D3DSIO_NOP: return 0;
	case D3DSIO_MOV: case D3DSIO_MOVA: case D3DSIO_RCP: case D3DSIO_RSQ: case D3DSIO_EXP:
	case D3DSIO_EXPP: case D3DSIO_LOG: case D3DSIO_LOGP: case D3DSIO_FRC: case D3DSIO_LIT:
	case D3DSIO_ABS: case D3DSIO_NRM: case D3DSIO_DCL: return 2;
	case D3DSIO_ADD: case D3DSIO_SUB: case D3DSIO_MUL: case D3DSIO_DP3: case D3DSIO_DP4:
	case D3DSIO_MIN: case D3DSIO_MAX: case D3DSIO_DST: case D3DSIO_SLT: case D3DSIO_SGE:
	case D3DSIO_CRS: case D3DSIO_POW: return 3;
	case D3DSIO_MAD: case D3DSIO_LRP: case D3DSIO_CMP: case D3DSIO_DP2ADD:
	case D3DSIO_SINCOS: return 4;
	case D3DSIO_DEF: return 5;
	case D3DSIO_TEXKILL: return 1;
	case D3DSIO_TEX:
		if (shader.stage == ShaderStage::Pixel && shader.minor == 4)
			return 2;
		[[fallthrough]];
	default: Invalid(offset, "unsupported shader model 1 opcode");
	}
}

bool OpensBlock(D3DSHADER_INSTRUCTION_OPCODE_TYPE op)
{
	return op == D3DSIO_IF || op == D3DSIO_IFC || op == D3DSIO_REP || op == D3DSIO_LOOP;
}

bool IsConditional(D3DSHADER_INSTRUCTION_OPCODE_TYPE op) { return op == D3DSIO_IF || op == D3DSIO_IFC; }

bool PlainTempMove(const ShaderInstruction &node)
{
	if (node.opcode != D3DSIO_MOV || (node.control() & ~(D3DSI_INSTLENGTH_MASK | D3DSI_OPCODE_MASK)) ||
	    node.operands().size() != 2)
		return false;
	const RegisterOperand dst{node.operands()[0]}, src{node.operands()[1]};
	// Match only full-width, direct temp copies. Nothing with saturation, partial precision, or swizzles.
	return dst.index() < 32 && src.index() < 32 &&
	       dst.word == (0x80000000u | D3DSP_WRITEMASK_ALL | dst.index()) &&
	       src.word == (0x80000000u | D3DVS_NOSWIZZLE | src.index());
}
}

ShaderAst DecodeShader(std::span<const uint32_t> code)
{
	if (code.empty())
		Invalid(0, "missing shader version");
	const auto profile = code.front() >> 16;
	const auto major = unsigned(D3DSHADER_VERSION_MAJOR(code.front()));
	if ((profile != 0xfffe && profile != 0xffff) || major == 0 || major > 3)
		Invalid(0, "unsupported D3D shader version");
	ShaderAst shader{profile == 0xfffe ? ShaderStage::Vertex : ShaderStage::Pixel,
	                 major, unsigned(D3DSHADER_VERSION_MINOR(code.front())), {}};
	std::array<size_t, 64> blocks;
	size_t depth = 0;
	for (size_t offset = 1; offset < code.size();)
	{
		const uint32_t control = code[offset];
		const auto op = static_cast<D3DSHADER_INSTRUCTION_OPCODE_TYPE>(control & D3DSI_OPCODE_MASK);
		if (control == D3DPS_END())
		{
			if (depth != 0)
				Invalid(offset, "unterminated shader block");
			if (offset + 1 != code.size())
				Invalid(offset, "words after shader end");
			return shader;
		}
		if (op == D3DSIO_END || (control & 0x80000000u))
			Invalid(offset, "invalid shader opcode token");
		if (op != D3DSIO_COMMENT && (control & 0x50000000u))
			Invalid(offset, "predicated or co-issued instructions are not supported");
		const size_t operands = op == D3DSIO_COMMENT ? (control >> 16) & 0x7fff :
		                        major == 1 ? Sm1Operands(op, offset, shader) :
		                        (control & D3DSI_INSTLENGTH_MASK) >> D3DSI_INSTLENGTH_SHIFT;
		if (operands >= code.size() - offset)
			Invalid(offset, "truncated shader instruction");
		const auto words = code.subspan(offset, 1 + operands);
		const size_t index = shader.instructions.size();
		if (OpensBlock(op))
		{
			if (depth == blocks.size())
				Invalid(offset, "shader nesting limit exceeded");
			blocks[depth++] = index;
		}
		else if (op == D3DSIO_ELSE || op == D3DSIO_ENDIF || op == D3DSIO_ENDREP || op == D3DSIO_ENDLOOP)
		{
			if (!depth || operands != 0)
				Invalid(offset, "invalid shader block delimiter");
			auto &open = shader.instructions[blocks[depth - 1]];
			if (op == D3DSIO_ELSE)
			{
				if (!IsConditional(open.opcode) || open.elseIndex != ShaderInstruction::absent)
					Invalid(offset, "unexpected shader else");
				open.elseIndex = index;
			}
			else
			{
				if ((op == D3DSIO_ENDIF && !IsConditional(open.opcode)) ||
				    (op == D3DSIO_ENDREP && open.opcode != D3DSIO_REP) ||
				    (op == D3DSIO_ENDLOOP && open.opcode != D3DSIO_LOOP))
					Invalid(offset, "mismatched shader block delimiter");
				open.closer = index;
				--depth;
			}
		}
		if ((op == D3DSIO_IFC || op == D3DSIO_BREAKC) &&
		    ((control >> D3DSP_OPCODESPECIFICCONTROL_SHIFT & 0xff) < 1 ||
		     (control >> D3DSP_OPCODESPECIFICCONTROL_SHIFT & 0xff) > 6))
			Invalid(offset, "invalid shader comparison");
		if (op == D3DSIO_NOP && operands != 0)
			Invalid(offset, "invalid NOP length");
		shader.instructions.push_back({op, words, offset});
		offset += words.size();
	}
	Invalid(code.size(), "missing shader end");
}

void OptimizeShader(ShaderAst &shader)
{
	ShaderInstruction *previous = nullptr;
	for (auto &node : shader.instructions)
	{
		if (node.opcode == D3DSIO_NOP)
			node.elided = true;
		if (node.elided || node.opcode == D3DSIO_COMMENT)
			continue;
		if (!PlainTempMove(node))
		{
			previous = nullptr; // Includes every control-flow boundary and anything with unknown effects.
			continue;
		}
		const auto dst = RegisterOperand{node.operands()[0]}.index();
		const auto src = RegisterOperand{node.operands()[1]}.index();
		if (src == dst)
		{
			node.elided = true;
			continue;
		}
		if (previous && RegisterOperand{previous->operands()[0]}.index() == dst)
			previous->elided = true;
		previous = &node;
	}
}
}
