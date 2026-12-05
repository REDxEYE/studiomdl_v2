#include "glsl_temporaries.h"
#include "shader_ast.h"
#include "tier0/dbg.h"
#include "tier1/utlbuffer.h"
#include "togl/dx9asmtogl2.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <string_view>

// tier0's standalone diagnostic hook, as in vcs2glsl.
[[noreturn]] void MdlErrorV(std::string_view fmt, std::format_args args) { ErrorV(fmt, args); }

namespace
{
constexpr uint32_t ps30 = 0xffff0300;
constexpr uint32_t mov = (2u << 24) | D3DSIO_MOV;
constexpr uint32_t end = D3DPS_END();
constexpr uint32_t dst(unsigned n) { return 0x80000000u | D3DSP_WRITEMASK_ALL | n; }
constexpr uint32_t src(unsigned n) { return 0x80000000u | D3DVS_NOSWIZZLE | n; }

void Check(bool condition, const char *failure)
{
	if (!condition)
	{
		std::fprintf(stderr, "%s\n", failure);
		std::exit(1);
	}
}

std::string Glsl(const togl::ShaderAst &shader)
{
	CUtlBuffer output(0, 16384, CUtlBuffer::TEXT_BUFFER);
	D3DToGL().EmitGlsl(shader, &output, D3DToGL_OptionUseEnvParams, 0, 0, "test");
	return static_cast<const char *>(output.Base());
}

void Reject(std::initializer_list<uint32_t> words, std::string_view error, bool lower = false)
{
	try
	{
		const auto shader = togl::DecodeShader(words);
		if (lower)
			Glsl(shader);
	}
	catch (const togl::ShaderAstError &e)
	{
		Check(std::string_view(e.what()).contains(error), e.what());
		return;
	}
	Check(false, "accepted malformed shader");
}
}

int main()
{
	const uint32_t bytecode[] = {
		ps30,
		(2u << 16) | D3DSIO_COMMENT, end, 0x80000000, // Must not interpret comment data as code.
		mov, dst(0), src(1),
		D3DSIO_NOP,
		mov, dst(0), src(0), // Identity after a real write.
		mov, dst(0), src(2), // Overwrites the first write without reading it.
		(1u << 24) | D3DSIO_IF, 0xe0e40800, // b0
		  mov, dst(1) | D3DSPDM_SATURATE, src(1),
		  mov, dst(1), src(3),
		D3DSIO_ELSE,
		  mov, dst(1), src(4),
		D3DSIO_ENDIF,
		mov, dst(0), src(0) & ~D3DVS_SWIZZLE_MASK, // Non-identity swizzle.
		mov, 0x800f0800, src(0), // oC0
		end,
	};
	auto shader = togl::DecodeShader(bytecode);
	const auto unoptimized = Glsl(shader);
	Check(shader.stage == togl::ShaderStage::Pixel && shader.instructions[5].elseIndex == 8 &&
	      shader.instructions[5].closer == 10 && shader.instructions[5].nextSibling(5) == 11,
	      "if/else did not retain its AST boundaries");
	togl::OptimizeShader(shader);
	togl::OptimizeShader(shader);
	const auto optimized = Glsl(shader);
	Check(std::ranges::count_if(shader.instructions, &togl::ShaderInstruction::elided) == 3,
	      "wrong instructions removed");
	Check(unoptimized.contains("r0 = r1;") && !optimized.contains("r0 = r1;") &&
	      optimized.contains("r0 = r2;") && optimized.contains("if ( fb0 )") && optimized.contains("else") &&
	      optimized.contains("r1 = r3;") && optimized.contains("r1 = r4;") && optimized.contains("clamp(") &&
	      optimized.contains("gl_FragData[0] = r0;"), "GLSL changed an observable write or branch");

	const auto split = togl::SplitGlslTemporaries(
		"// vec4 r0;\n\tvec4 r0;\n\tvec4 r1;\n\tvec4 r2;\n"
		"\tr0.xy = r0.yx;\n\tif (b) r0.w = r1.z;\n"
		"\tr2 = vec4(r0.xy, r0.ww) + r2;\n");
	Check(split == "// vec4 r0;\n\tvec2 r0_xy;\n\tfloat r0_w;\n\tfloat r1_z;\n\tvec4 r2;\n"
	      "\tr0_xy = r0_xy.yx;\n\tif (b) r0_w = r1_z;\n"
	      "\tr2 = vec4(r0_xy, vec2(r0_w)) + r2;\n",
	      "lane splitting changed swap, broadcast, branch, or full-vector use");
	Check(togl::SplitGlslTemporaries("vec4 r0;\nr0.xy = r0.yz;\nr0.zw = r0.xy;\n").empty(),
	      "overlapping swizzles must keep the four lanes together");

	Reject({ps30, (5u << 24) | D3DSIO_MOV, dst(0), end}, "truncated shader instruction");
	Reject({ps30, (1u << 24) | D3DSIO_MOV, dst(0), mov, dst(1), src(0), end}, "truncated instruction operands", true);
	Reject({ps30, D3DSIO_ELSE, end}, "invalid shader block delimiter");
	Reject({ps30, (1u << 24) | D3DSIO_IF, 0xe0e40800, D3DSIO_ENDREP, end}, "mismatched shader block delimiter");
	Reject({ps30, end, end}, "words after shader end");
	Reject({ps30, D3DSIO_NOP}, "missing shader end");
}
