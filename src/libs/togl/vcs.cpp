// Source VCS container decoder and togl translation, following shaderapidx9/vertexshaderdx8.cpp.

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <memory>
#include <print>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include <lzma.h>

#ifdef TOGL_VCS_MOJOSHADER
#include <mojoshader.h>
#endif

#include "tier0/dbg.h"
#include "tier0/platform.h"
#include "tier1/strtools.h"
#include "tier1/utlbuffer.h"
#include "togl/dx9asmtogl2.h"
#include "togl/vcs.h"
#include "glsl_temporaries.h"
#include "shader_ast.h"


namespace
{
constexpr uint32_t BLOCK_TERMINATOR = 0xffffffff;
constexpr uint32_t BLOCK_TYPE_MASK = 0xc0000000;
constexpr uint32_t BLOCK_BZIP2 = 0x00000000;
constexpr uint32_t BLOCK_LZMA = 0x40000000;
constexpr uint32_t BLOCK_UNCOMPRESSED = 0x80000000;
constexpr uint32_t BLOCK_SIZE_MASK = 0x3fffffff;
constexpr uint32_t MAX_UNPACKED_BLOCK_SIZE = 1 << 17; // MAX_SHADER_UNPACKED_BLOCK_SIZE
constexpr int MAX_TRANSLATION_SIZE = 500000; // dxabstract.cpp uses this for vertex shaders, 50000 for pixel shaders

// ShaderHeader_t (version 5/6) and ShaderHeader_t_v4 share this layout; the sixth field differs
struct vcs_header
{
	int32_t version;
	int32_t totalCombos;
	int32_t dynamicCombos;
	uint32_t flags;
	uint32_t centroidMask;
	uint32_t numStaticCombosOrDiffReferenceSize;
	uint32_t sourceCrc32;
};
static_assert( sizeof( vcs_header ) == 28 );

struct file_stats
{
	int translated = 0;
	int failed = 0;
	int unsupported = 0;
};

class VcsError : public std::runtime_error
{
public:
	using std::runtime_error::runtime_error;
};

uint32_t ReadU32( std::span<const uint8_t> data, size_t offset )
{
	if ( offset > data.size() || data.size() - offset < 4 )
		throw VcsError( std::format( "read past the end at offset {}", offset ) );
	uint32_t value;
	std::memcpy( &value, data.data() + offset, 4 );
	return value;
}

// Valve's LZMA block: "LZMA", uncompressed size, compressed size, 5 property bytes, raw LZMA1 stream
// (tier1/lzmaDecoder.h lzma_header_t). liblzma's .lzma ("alone") decoder takes the same stream behind a 13 byte header
// of the properties and the 64 bit uncompressed size.
std::vector<uint8_t> DecompressLzma( std::span<const uint8_t> block )
{
	if ( block.size() < 17 || std::memcmp( block.data(), "LZMA", 4 ) != 0 )
		throw VcsError( "bad LZMA block header" );
	const uint32_t actualSize = ReadU32( block, 4 );
	const uint32_t lzmaSize = ReadU32( block, 8 );
	if ( actualSize > MAX_UNPACKED_BLOCK_SIZE || lzmaSize > block.size() - 17 )
		throw VcsError( std::format( "bad LZMA block sizes {} / {}", actualSize, lzmaSize ) );

	std::vector<uint8_t> stream( 13 + lzmaSize );
	std::memcpy( stream.data(), block.data() + 12, 5 );
	const uint64_t size64 = actualSize;
	std::memcpy( stream.data() + 5, &size64, 8 );
	std::memcpy( stream.data() + 13, block.data() + 17, lzmaSize );

	std::vector<uint8_t> out( actualSize );
	lzma_stream lzma = LZMA_STREAM_INIT;
	if ( lzma_alone_decoder( &lzma, UINT64_MAX ) != LZMA_OK )
		throw VcsError( "lzma_alone_decoder failed" );
	lzma.next_in = stream.data();
	lzma.avail_in = stream.size();
	lzma.next_out = out.data();
	lzma.avail_out = out.size();
	const lzma_ret result = lzma_code( &lzma, LZMA_FINISH );
	const size_t written = out.size() - lzma.avail_out;
	lzma_end( &lzma );
	if ( ( result != LZMA_STREAM_END && result != LZMA_OK ) || written != actualSize )
		throw VcsError( std::format( "LZMA decode failed ({})", static_cast<int>( result ) ) );
	return out;
}

// dxabstract.cpp CentroidMaskFromName: the GL translator needs to know which interpolators are centroid, and the
// bytecode doesn't carry it for vertex shaders. Must match between linked vertex and pixel shaders.
uint32_t CentroidMaskFromName( bool pixelShader, const char *name )
{
	if ( pixelShader )
	{
		if ( V_stristr( name, "lightmappedgeneric_ps" ) || V_strstr( name, "worldtwotextureblend_ps" ) )
			return ( 1 << 2 ) | ( 1 << 3 );
		if ( V_stristr( name, "lightmappedreflective_ps" ) )
			return ( 1 << 6 ) | ( 1 << 7 );
		if ( V_stristr( name, "water_ps" ) )
			return 0xE0;
		if ( V_stristr( name, "shadow_ps" ) )
			return 0xE;
		if ( V_stristr( name, "ShatteredGlass_ps" ) )
			return 0xC;
		if ( V_stristr( name, "flashlight_ps" ) )
			return 0xC;
	}
	else
	{
		if ( V_stristr( name, "lightmappedgeneric_vs" ) )
			return ( 1 << 2 ) | ( 1 << 3 );
		if ( V_stristr( name, "lightmappedreflective_vs" ) )
			return ( 1 << 6 ) | ( 1 << 7 );
		if ( V_stristr( name, "water_vs" ) )
			return 0xE0;
		if ( V_stristr( name, "shadow_vs" ) )
			return 0xE;
		if ( V_stristr( name, "ShatteredGlass_vs" ) )
			return 0xC;
		if ( V_stristr( name, "flashlight_vs" ) )
			return 0xC;
	}
	return 0;
}

// dxabstract.cpp ShadowDepthSamplerMaskFromName: samplers that hold shadow depth maps (sampler2DShadow in GLSL).
// These are the CS:GO shader names; SFM shaders with depth samplers under other names get a plain sampler2D.
int ShadowDepthSamplerMaskFromName( const char *name )
{
	if ( V_stristr( name, "water_ps" ) )
		return 1 << 7;
	if ( V_stristr( name, "infected_ps" ) )
		return 1 << 1;
	if ( V_stristr( name, "phong_ps" ) ) // SFM's TOOL_MODE samples its SSAO buffer at s15, not CS:GO's shadow depth
		return 1 << 4;
	if ( V_stristr( name, "vertexlit_and_unlit_generic_bump_ps" ) )
		return ( 1 << 8 ) | ( 1 << 15 );
	if ( V_stristr( name, "vertexlit_and_unlit_generic_ps" ) )
		return ( 1 << 8 ) | ( 1 << 15 );
	if ( V_stristr( name, "eye_refract_ps" ) )
		return 1 << 6;
	if ( V_stristr( name, "eyes_flashlight_ps" ) )
		return 1 << 4;
	if ( V_stristr( name, "worldtwotextureblend_ps" ) )
		return 1 << 7;
	if ( V_stristr( name, "teeth_flashlight_ps" ) )
		return 1 << 2;
	if ( V_stristr( name, "flashlight_ps" ) ) // substring of the above, keep it last
		return 1 << 7;
	if ( V_stristr( name, "lightmappedgeneric_ps" ) )
		return 1 << 15;
	if ( V_stristr( name, "character_ps" ) )
		return 1 << 8;
	return 0;
}

// SFM's ps_1_4 worldvertextransition uses direct 2D fetches and straight-line ALU.
// Promote this subset to ps_2_0 so the existing GLSL lowering handles it.
std::vector<uint32_t> UpgradePs14( const togl::ShaderAst &shader )
{
	auto instruction = []( uint32_t opcode, uint32_t operands ) { return opcode | (operands << D3DSI_INSTLENGTH_SHIFT); };
	std::vector<uint32_t> code{0xffff0200}; // ps_2_0
	constexpr uint32_t texture = 0xb0000000, sampler = 0xa0000800, color = 0x90000000, temp = 0x80000000;
	uint32_t texcoords = 0, samplers = 0, colors = 0;
	for ( const auto &node : shader.instructions )
	{
		if ( node.opcode == D3DSIO_TEX )
		{
			const auto [dst, src] = std::pair{node.operands()[0], node.operands()[1]};
			if ( dst < (temp | D3DSP_WRITEMASK_ALL) || dst > (temp | D3DSP_WRITEMASK_ALL | 5) ||
				src < (texture | D3DVS_NOSWIZZLE) || src > (texture | D3DVS_NOSWIZZLE | 5) )
				throw togl::ShaderAstError( "unsupported ps_1_4 texture operand" );
			texcoords |= 1u << togl::RegisterOperand{src}.index();
			samplers |= 1u << togl::RegisterOperand{dst}.index();
		}
		else if ( node.opcode == D3DSIO_MOV || node.opcode == D3DSIO_MUL || node.opcode == D3DSIO_LRP )
			for ( const auto src : node.operands().subspan( 1 ) )
				if ( const togl::RegisterOperand reg{src}; reg.type() == D3DSPR_INPUT && reg.index() < 2 )
					colors |= 1u << reg.index();
	}
	const auto declare = [&]( uint32_t mask, uint32_t kind, uint32_t usage )
	{
		for ( uint32_t i = 0; mask; ++i, mask >>= 1 )
			if ( mask & 1 )
				code.insert( code.end(), {instruction( D3DSIO_DCL, 2 ), usage, kind | D3DSP_WRITEMASK_ALL | i} );
	};
	declare( texcoords, texture, 0x80000000 );
	declare( colors, color, 0x80000000 );
	declare( samplers, sampler, 0x80000000 | D3DSTT_2D );
	for ( const auto &node : shader.instructions )
	{
		if ( node.opcode == D3DSIO_COMMENT )
			continue;
		if ( node.opcode != D3DSIO_TEX && node.opcode != D3DSIO_DEF && node.opcode != D3DSIO_MOV &&
			node.opcode != D3DSIO_MUL && node.opcode != D3DSIO_LRP )
			throw togl::ShaderAstError( "unsupported ps_1_4 instruction" );
		const auto operands = node.operands();
		const auto dst = operands[0];
		if ( node.opcode == D3DSIO_TEX )
		{
			code.insert( code.end(), {instruction( D3DSIO_TEX, 3 ), dst, operands[1],
				sampler | D3DVS_NOSWIZZLE | togl::RegisterOperand{dst}.index()} );
			continue;
		}
		const auto shift = (dst >> 24) & 15;
		if ( shift > 1 || (shift && (node.opcode != D3DSIO_MUL || dst & D3DSP_DSTMOD_MASK)) )
			throw togl::ShaderAstError( "unsupported ps_1_4 destination modifier" );
		code.push_back( instruction( node.opcode, uint32_t(operands.size()) ) );
		code.push_back( dst & ~(15u << 24) );
		code.insert( code.end(), operands.begin() + 1, operands.end() );
		if ( shift )
		{
			const auto src = temp | D3DVS_NOSWIZZLE | togl::RegisterOperand{dst}.index();
			code.insert( code.end(), {instruction( D3DSIO_ADD, 3 ), dst & ~(15u << 24), src, src} );
		}
	}
	code.insert( code.end(), {instruction( D3DSIO_MOV, 2 ), 0x800f0800, temp | D3DVS_NOSWIZZLE, D3DPS_END()} );
	return code;
}

class Translator
{
public:
	Translator( std::string name, std::filesystem::path outDir ) : m_name( std::move( name ) ), m_outDir( std::move( outDir ) ) {}

	void SelectDynamic( uint32_t id, std::string &output ) { m_dynamic = id; m_result = &output; }
	void SetBlenderPreview() { m_blenderPreview = true; }
	bool Done() const { return m_result && !m_result->empty(); }
	void SetComboExport( const vcs_header &header ) { m_header = header; }
	bool ExportsCombos() const { return m_header.has_value(); }
	void AddAlias( uint32_t alias, uint32_t canonical ) { m_aliases.emplace( canonical, alias ); }

	void WriteCombo( uint32_t staticCombo, uint32_t dynamicCombo, std::span<const uint32_t> tokens,
		std::string_view glsl, std::string_view backend = "togl" )
	{
		const auto &header = *m_header;
		const auto dir = m_outDir / m_name;
		std::filesystem::create_directories( dir );
		const auto version = tokens.front();
		const auto profile = version >> 16;
		const char *stage = profile == 0xfffe ? "vertex" : profile == 0xffff ? "pixel" : "unknown";
		const auto emit = [&]( uint32_t id, const std::filesystem::path &canonical )
		{
			const uint64_t combo = uint64_t(id) * header.dynamicCombos + dynamicCombo;
			const auto base = dir / std::format( "{}_{}", m_name, combo );
			auto source = base;
			source += ".glsl";
			if ( !glsl.empty() )
			{
				std::filesystem::remove( source );
				std::error_code error;
				if ( !canonical.empty() )
					std::filesystem::create_hard_link( canonical, source, error );
				if ( canonical.empty() || error )
				{
					std::ofstream output( source, std::ios::binary );
					if ( !output.write( glsl.data(), static_cast<std::streamsize>(glsl.size()) ) || !output.flush() )
						throw VcsError( "cannot write " + source.string() );
				}
			}
			else
				std::filesystem::remove( source );
			auto metadata = base;
			metadata += ".json";
			std::ofstream output( metadata, std::ios::binary );
			output << std::format(
				"{{\"combo_id\":{},\"static_combo_id\":{},\"dynamic_combo_id\":{},\"canonical_static_combo_id\":{},"
				"\"dynamic_combo_count\":{},\"vcs_version\":{},\"source_crc32\":{},\"flags\":{},\"centroid_mask\":{},"
				"\"stage\":\"{}\",\"shader_model\":\"{}.{}\",\"bytecode_bytes\":{},\"translated\":{},\"backend\":\"{}\"}}\n",
				combo, id, dynamicCombo, staticCombo, header.dynamicCombos, header.version, header.sourceCrc32,
				header.flags, header.centroidMask, stage, (version >> 8) & 255, version & 255, tokens.size_bytes(), !glsl.empty(), backend );
			if ( !output.flush() )
				throw VcsError( "cannot write " + metadata.string() );
			return source;
		};
		const auto source = emit( staticCombo, {} );
		const auto [first, last] = m_aliases.equal_range( staticCombo );
		for ( auto alias = first; alias != last; ++alias )
			emit( alias->second, source );
	}

	void Translate( uint32_t staticCombo, uint32_t dynamicCombo, std::span<const uint8_t> byteCode )
	{
		if ( m_dynamic && dynamicCombo != *m_dynamic )
			return;
		if ( byteCode.size() < 8 || byteCode.size() % 4 != 0 )
			throw VcsError( "invalid D3D shader size" );
		// Copy packed archive bytes to aligned words; AST nodes borrow this storage for one translation.
		std::vector<uint32_t> tokens( byteCode.size() / 4 );
		std::memcpy( tokens.data(), byteCode.data(), tokens.size() * 4 );
		const auto failed = [&]( std::string_view reason )
		{
			auto message = std::format( "{} combo s{} d{}: {}", m_name, staticCombo, dynamicCombo, reason );
			if ( m_result )
				throw VcsError( message );
			std::println( stderr, "{}", message );
			if ( ExportsCombos() )
				WriteCombo( staticCombo, dynamicCombo, tokens, {}, "none" );
			++m_stats.failed;
		};
#ifdef TOGL_VCS_MOJOSHADER
		const auto mojo = [&]
		{
			const std::unique_ptr<const MOJOSHADER_parseData, decltype(&MOJOSHADER_freeParseData)> shader(
				MOJOSHADER_parse( MOJOSHADER_PROFILE_GLSL120, nullptr, reinterpret_cast<const unsigned char *>(tokens.data()),
					static_cast<unsigned>(byteCode.size()), nullptr, 0, nullptr, 0, nullptr, nullptr, nullptr ),
				MOJOSHADER_freeParseData );
			if ( shader->error_count || !shader->output || shader->output_len <= 0 )
				return false;
			WriteCombo( staticCombo, dynamicCombo, tokens, {shader->output, size_t(shader->output_len)}, "mojoshader" );
			++m_stats.translated;
			return true;
		};
		if ( ExportsCombos() && ((tokens.front() >> 8) & 255) == 1 && mojo() )
			return;
#endif
		CUtlBuffer glsl( 1000, MAX_TRANSLATION_SIZE, CUtlBuffer::TEXT_BUFFER );
		glsl.EnsureCapacity( MAX_TRANSLATION_SIZE );
		bool vertexShader = false;
		std::string label;
		try
		{
			auto shader = togl::DecodeShader( tokens );
			std::vector<uint32_t> upgraded;
			if ( ExportsCombos() && shader.stage == togl::ShaderStage::Pixel && shader.major == 1 && shader.minor == 4 )
			{
				upgraded = UpgradePs14( shader );
				shader = togl::DecodeShader( upgraded );
			}
			togl::OptimizeShader( shader );
			vertexShader = shader.stage == togl::ShaderStage::Vertex;
			label = std::format( "{} {}-combo s{} d{}", m_name, vertexShader ? "vs" : "ps", staticCombo, dynamicCombo );
			// Clients can enable the sRGB suffix when rendering into a linear framebuffer.
			const uint32_t options = m_blenderPreview
				? D3DToGL_OptionUseEnvParams | (vertexShader ? D3DToGL_OptionGenerateBoneUniformBuffer : 0)
				: vertexShader
				? D3DToGL_OptionUseEnvParams | D3DToGL_OptionDoFixupZ | D3DToGL_OptionDoFixupY |
					D3DToGL_OptionDoUserClipPlanes | (shader.major > 1 ? D3DToGL_OptionGenerateBoneUniformBuffer : 0)
				: D3DToGL_OptionUseEnvParams | D3DToGL_OptionSRGBWriteSuffix;
			const int shadowMask = vertexShader ? -1 : ShadowDepthSamplerMaskFromName( m_name.c_str() );
			const uint32_t centroidMask = CentroidMaskFromName( !vertexShader, m_name.c_str() );
			D3DToGL().EmitGlsl( shader, &glsl, options, shadowMask, centroidMask, label.c_str() );
		}
		catch ( const togl::ShaderAstError &error )
		{
#ifdef TOGL_VCS_MOJOSHADER
			if ( ExportsCombos() && mojo() )
				return;
#endif
			failed( error.what() );
			return;
		}
		// Fatal tier0 errors become normal lookup errors for runtime callers.
		catch ( const Plat_ExitException & )
		{
#ifdef TOGL_VCS_MOJOSHADER
			if ( ExportsCombos() && mojo() )
				return;
#endif
			failed( "translation failed" );
			return;
		}

		const char *text = static_cast<const char *>( glsl.Base() );
		const size_t length = std::strlen( text );
		// The translator bounds its writes to fixed buffers and truncates silently; a complete program ends with "}\n"
		if ( length < 2 || std::strcmp( text + length - 2, "}\n" ) != 0 )
		{
#ifdef TOGL_VCS_MOJOSHADER
			if ( ExportsCombos() && mojo() )
				return;
#endif
			failed( "output truncated" );
			return;
		}
		++m_stats.translated;
		if ( m_result )
			m_result->assign( text, length );

		const std::string_view original( text, length );
		const auto readable = m_outDir.empty() ? std::string{} : togl::SplitGlslTemporaries( original );
		const std::string_view output = readable.empty() ? original : std::string_view(readable);
		if ( ExportsCombos() )
			WriteCombo( staticCombo, dynamicCombo, tokens, output );
		else if ( !m_outDir.empty() )
		{
			const std::filesystem::path dir = m_outDir / m_name;
			std::filesystem::create_directories( dir );
			std::ofstream( dir / std::format( "s{}_d{}.{}", staticCombo, dynamicCombo, vertexShader ? "vert" : "frag" ), std::ios::binary )
				.write( output.data(), static_cast<std::streamsize>( output.size() ) );
		}
	}

	const std::string &Name() const { return m_name; }
	file_stats &Stats() { return m_stats; }

private:
	std::string m_name;
	std::filesystem::path m_outDir;
	file_stats m_stats;
	std::optional<uint32_t> m_dynamic;
	std::optional<vcs_header> m_header;
	std::unordered_multimap<uint32_t, uint32_t> m_aliases;
	std::string *m_result = nullptr;
	bool m_blenderPreview = false;
};

void ProcessVersion4( std::span<const uint8_t> data, const vcs_header &header, Translator &translator )
{
	const uint32_t diffReferenceSize = header.numStaticCombosOrDiffReferenceSize;
	if ( diffReferenceSize != 0 )
	{
		// shortcut: diff-compressed version 4 files (vertexshaderdx8.cpp ApplyDiffs) are not decoded; add it if a game ships them
		std::println( stderr, "{}: diff-compressed version 4 file, not supported", translator.Name() );
		++translator.Stats().unsupported;
		return;
	}
	const size_t dictionary = sizeof( vcs_header );
	for ( int32_t combo = 0; combo < header.totalCombos; ++combo )
	{
		const uint32_t offset = ReadU32( data, dictionary + combo * 8 );
		const uint32_t size = ReadU32( data, dictionary + combo * 8 + 4 );
		if ( offset == BLOCK_TERMINATOR || size == 0 ) // skipped combo
			continue;
		if ( offset > data.size() || size > data.size() - offset )
			throw VcsError( std::format( "combo {} lies outside the file", combo ) );
		translator.Translate( combo / header.dynamicCombos, combo % header.dynamicCombos, data.subspan( offset, size ) );
	}
}

// maxStaticCombos > 0: translate at most that many static combos, spread evenly over the file (some files hold millions
// of combos: customhero_ps30 is 11520 static x 1920 dynamic)
void ProcessVersion5( std::span<const uint8_t> data, const vcs_header &header, uint32_t maxStaticCombos,
	std::optional<uint32_t> onlyStaticCombo, Translator &translator )
{
	const uint32_t numStaticCombos = header.numStaticCombosOrDiffReferenceSize; // includes the sentinel record
	const size_t dictionary = sizeof( vcs_header );
	const uint32_t numRecords = numStaticCombos > 0 ? numStaticCombos - 1 : 0;
	if ( !numStaticCombos || numStaticCombos > (data.size() - dictionary) / 8 )
		throw VcsError( "invalid static combo directory" );
	if ( header.version == 6 && (onlyStaticCombo || translator.ExportsCombos()) )
	{
		const size_t aliases = dictionary + size_t(numStaticCombos) * 8;
		const auto count = ReadU32( data, aliases );
		if ( count > (data.size() - aliases - 4) / 8 )
			throw VcsError( "invalid static alias directory" );
		for ( size_t entry = aliases + 4, i = 0; i < count; ++i, entry += 8 )
		{
			const auto alias = ReadU32( data, entry ), canonical = ReadU32( data, entry + 4 );
			if ( alias == canonical )
				throw VcsError( "self-referential static combo alias" );
			if ( translator.ExportsCombos() )
				translator.AddAlias( alias, canonical );
			if ( onlyStaticCombo && alias == *onlyStaticCombo )
			{
				onlyStaticCombo = canonical;
				break;
			}
		}
	}
	const uint32_t stride = maxStaticCombos > 0 && numRecords > maxStaticCombos ? 1 + (numRecords - 1) / maxStaticCombos : 1;
	for ( uint32_t record = 0; record < numRecords; record += stride )
	{
		const uint32_t staticCombo = ReadU32( data, dictionary + record * 8 );
		if ( onlyStaticCombo && staticCombo != *onlyStaticCombo )
			continue;
		size_t offset = ReadU32( data, dictionary + size_t(record) * 8 + 4 );
		const size_t end = ReadU32( data, dictionary + size_t(record + 1) * 8 + 4 );
		if ( offset > end || end > data.size() )
			throw VcsError( "invalid static combo bounds" );
		const auto group = data.first( end );
		for ( ;; )
		{
			const uint32_t blockWord = ReadU32( group, offset );
			offset += 4;
			if ( blockWord == BLOCK_TERMINATOR )
				break;
			const uint32_t blockSize = blockWord & BLOCK_SIZE_MASK;
			if ( blockSize > group.size() - offset )
				throw VcsError( std::format( "static combo {}: block lies outside the file", staticCombo ) );
			const std::span<const uint8_t> block = data.subspan( offset, blockSize );
			offset += blockSize;

			std::vector<uint8_t> unpacked;
			switch ( blockWord & BLOCK_TYPE_MASK )
			{
				case BLOCK_LZMA:
					unpacked = DecompressLzma( block );
					break;
				case BLOCK_UNCOMPRESSED:
					unpacked.assign( block.begin(), block.end() );
					break;
				case BLOCK_BZIP2:
					// shortcut: bzip2 blocks (older Source branches) are not decoded; SFM only uses LZMA. Link libbz2 if needed
					std::println( stderr, "{} s{}: bzip2 block, not supported", translator.Name(), staticCombo );
					++translator.Stats().unsupported;
					continue;
				default:
					throw VcsError( std::format( "static combo {}: unknown block type", staticCombo ) );
			}

			const std::span<const uint8_t> records( unpacked );
			for ( size_t read = 0; read < records.size(); )
			{
				const uint32_t comboId = ReadU32( records, read );
				const uint32_t size = ReadU32( records, read + 4 );
				read += 8;
				if ( size > records.size() - read )
					throw VcsError( std::format( "static combo {}: combo record lies outside its block", staticCombo ) );
				const uint64_t base = header.version == 5 ? uint64_t(staticCombo) * header.dynamicCombos : 0;
				if ( comboId < base || comboId - base >= uint32_t(header.dynamicCombos) )
					throw VcsError( "invalid dynamic combo ID" );
				const auto dynamicCombo = uint32_t(comboId - base);
				translator.Translate( staticCombo, dynamicCombo, records.subspan( read, size ) );
				if ( translator.Done() )
					return;
				read += size;
			}
		}
		if ( onlyStaticCombo )
			return;
	}
	if ( onlyStaticCombo )
		throw VcsError( std::format( "static combo {} has no stored record", *onlyStaticCombo ) );
}

std::vector<uint8_t> ReadFile( const std::filesystem::path &path )
{
	std::ifstream file( path, std::ios::binary | std::ios::ate );
	const auto length = file.tellg();
	if ( length < std::streamoff(sizeof(vcs_header)) || length > std::streamoff(UINT32_MAX) )
		throw VcsError( "cannot read VCS file or invalid file size" );
	std::vector<uint8_t> data(static_cast<size_t>(length));
	file.seekg( 0 );
	if ( !file.read( reinterpret_cast<char *>(data.data()), length ) )
		throw VcsError( "incomplete VCS read" );
	return data;
}
} // namespace

bool togl::ExportVcsShaders( const std::filesystem::path &path, const std::filesystem::path &outDir,
	uint32_t maxStaticCombos, std::optional<uint32_t> onlyStaticCombo, bool comboJson )
{
	Translator translator( path.stem().string(), outDir );
	int32_t version = 0;
	try
	{
		const auto data = ReadFile(path);
		vcs_header header;
		std::memcpy( &header, data.data(), sizeof( header ) );
		version = header.version;
		if ( header.dynamicCombos <= 0 )
			throw VcsError( "no dynamic combos" );
		if ( comboJson )
			translator.SetComboExport( header );
		if ( onlyStaticCombo && header.version == 4 )
			throw VcsError( "-s requires VCS version 5 or 6" );
		if ( header.version == 4 )
			ProcessVersion4( data, header, translator );
		else if ( header.version == 5 || header.version == 6 )
			ProcessVersion5( data, header, maxStaticCombos, onlyStaticCombo, translator );
		else
			throw VcsError( std::format( "unsupported version {}", header.version ) );
	}
	catch ( const std::exception &e )
	{
		std::println( stderr, "{}: {}", path.string(), e.what() );
		++translator.Stats().failed;
	}
	const file_stats &stats = translator.Stats();
	std::println( "{} v{}: {} translated, {} failed, {} unsupported", translator.Name(), version, stats.translated, stats.failed,
		stats.unsupported );
	return stats.failed == 0 && stats.unsupported == 0;
}

static std::string LoadExactShader( const std::filesystem::path &file, uint32_t staticID, uint32_t dynamicID,
	bool blenderPreview )
{
	const auto data = ReadFile(file);
	vcs_header header;
	std::memcpy( &header, data.data(), sizeof(header) );
	if ( header.dynamicCombos <= 0 || dynamicID >= uint32_t(header.dynamicCombos) )
		throw VcsError( "dynamic combo ID outside declared range" );
	Translator translator( file.stem().string(), {} );
	std::string output;
	translator.SelectDynamic( dynamicID, output );
	if ( blenderPreview )
		translator.SetBlenderPreview();
	if ( header.version == 5 || header.version == 6 )
		ProcessVersion5( data, header, 0, staticID, translator );
	else
		throw VcsError( "exact lookup requires VCS version 5 or 6" );
	if ( output.empty() )
		throw VcsError( std::format("missing shader combo s{} d{}", staticID, dynamicID) );
	return output;
}

std::string togl::LoadVcsShader( const std::filesystem::path &file, uint32_t staticID, uint32_t dynamicID )
{
	return LoadExactShader( file, staticID, dynamicID, false );
}

namespace
{
// Blender owns the shader interface, depth transform and color management.
std::string BlenderBody( std::string_view glsl, bool vertex, std::string_view inputs, bool wrinkle,
		togl::BlenderMaterialShader &interface )
{
	const auto main = glsl.find( "void main()" );
	const auto opening = glsl.find( '{', main );
	if ( opening == glsl.npos )
		throw VcsError( "missing GLSL entry point" );

	std::string definitions = vertex ? "#define vc sfm.vc\n" : "#define pc sfm.pc\n";
	const auto add = []( auto &list, std::string_view name )
	{
		if ( std::ranges::find( list, name ) == list.end() )
			list.emplace_back( name );
	};
	for ( auto header = glsl.substr(0, main); !header.empty(); )
	{
		const auto end = header.find('\n');
		auto line = header.substr(0, end);
		header.remove_prefix( end == header.npos ? header.size() : end + 1 );
		if ( line.starts_with("centroid ") )
			line.remove_prefix(9);
		const auto name = [&]( size_t skip ) { return line.substr(skip, line.find_first_of(" ;", skip) - skip); };
		if ( line.starts_with("varying vec4 ") )
			add( interface.varyings, name(13) );
		else if ( line.starts_with("uniform int ") )
			add( interface.lightUniforms, name(12) );
		else if ( line.starts_with("uniform bool b") )
		{
			const auto flag = name(13);
			add( interface.lightUniforms, flag );
			definitions += std::format("#define {} ({} != 0)\n", flag, flag);
		}
		else if ( line.starts_with("uniform sampler") )
		{
			const bool cube = line.starts_with("uniform samplerCube sampler");
			if ( !cube && !line.starts_with("uniform sampler2D sampler") )
				throw VcsError("unsupported Blender preview sampler");
			const auto unitStr = name(cube ? 27 : 25);
			unsigned unit = 0;
			const auto [ptr, ec] = std::from_chars(unitStr.data(), unitStr.data() + unitStr.size(), unit);
			if ( ec != std::errc{} || ptr != unitStr.data() + unitStr.size() || unit >= 16 )
				throw VcsError("invalid Blender preview sampler index");
			const std::pair binding{unit, cube};
			if ( std::ranges::find(interface.samplers, binding) == interface.samplers.end() )
				interface.samplers.push_back(binding);
		}
	}

	std::string result;
	result.reserve( glsl.size() );
	result += definitions;
	result.append( glsl.substr( main, opening - main + 1 ) );
	if ( vertex )
	{
		result += "\n\tvec4 v0 = vec4(position, 1.0);\n";
		result += inputs;
		result += "\tconst vec4 vcbones[3] = vec4[3](vec4(1,0,0,0), vec4(0,1,0,0), vec4(0,0,1,0));\n";
	}
	else
		result += "\n\tfragColor = vec4(0.0);\n";

	const auto begin = result.size();
	result.append( glsl.substr( opening + 1 ) );
	const auto replace = [&]( std::string_view from, std::string_view to )
	{
		for ( auto pos = begin; (pos = result.find( from, pos )) != result.npos; pos += to.size() )
			result.replace( pos, from.size(), to );
	};
	// Color outputs (oD0/oD1) are fixed-function varyings in GLSL 1.20; Blender declares every varying itself.
	for ( const auto [vs, ps, name] : { std::array<std::string_view, 3>{"gl_FrontColor", "gl_Color", "oD0"},
			{"gl_FrontSecondaryColor", "gl_SecondaryColor", "oD1"} } )
		if ( result.find( vertex ? vs : ps, begin ) != result.npos )
		{
			replace( vertex ? vs : ps, name );
			add( interface.varyings, name );
		}
	if ( !vertex )
	{
		replace( "gl_FragData[0]", "fragColor" );
		replace( "texture2D(", "texture(" );
		replace( "textureCube(", "texture(" );
		replace( "texture2DProj(", "textureProj(" );
		replace( "texture2DLod(", "textureLod(" );
		replace( "textureCubeLod(", "textureLod(" );
	}
	else if ( wrinkle )
		result.insert( result.rfind('}'), "\toT5.w = wrinkle;\n" );
	return result;
}
}

togl::BlenderMaterialShader togl::LoadBlenderMaterialShader( const std::filesystem::path &shaderDir, const ShaderCombo &combo )
{
	// SFM vertex streams v1.. of each family (HLMV's InitStandard); flexes arrive applied, so delta streams are 0.
	constexpr std::string_view tangents = "\tvec4 v1 = vec4(normal, 0.0);\n\tvec4 v2 = vec4(uv, 0.0, 1.0);\n"
		"\tvec4 v3 = vec4(0.0);\n\tvec4 v4 = tangent;\n\tvec4 v5 = vec4(0.0);\n\tvec4 v6 = vec4(0.0);\n";
	constexpr std::string_view eye = "\tvec4 v1 = vec4(uv, 0.0, 1.0);\n\tvec4 v2 = vec4(0.0);\n";
	constexpr struct { std::string_view vs, ps, inputs; } families[] = {
		{"vertexlit_and_unlit_generic_vs30", "vertexlit_and_unlit_generic_ps30",
			"\tvec4 v1 = vec4(normal, 0.0);\n\tvec4 v2 = vec4(1.0);\n\tvec4 v3 = vec4(uv, 0.0, 1.0);\n"
			"\tvec4 v4 = vec4(0.0);\n\tvec4 v5 = vec4(0.0);\n\tvec4 v6 = vec4(0.0);\n"},
		{"vertexlit_and_unlit_generic_bump_vs30", "vertexlit_and_unlit_generic_bump_ps30", tangents},
		{"phong_vs30", "phong_ps30", tangents},
		{"eyes_vs30", "eyes_ps30", eye},
		{"eye_refract_vs30", "eye_refract_ps30", eye},
	};
	const auto family = std::ranges::find_if( families, [&]( const auto &f ) { return f.vs == combo.vs && f.ps == combo.ps; } );
	if ( family == std::end(families) )
		throw VcsError("unsupported Blender preview shader family");
	BlenderMaterialShader out;
	out.vertex = BlenderBody(LoadExactShader(shaderDir / (combo.vs + ".vcs"), combo.vsStatic, combo.vsDynamic, true),
		true, family->inputs, combo.vs == "phong_vs30" && combo.wrinkle, out);
	out.fragment = BlenderBody(LoadExactShader(shaderDir / (combo.ps + ".vcs"), combo.psStatic, combo.psDynamic, true),
		false, {}, false, out);
	return out;
}

std::array<std::string, 2> togl::LoadBlenderPreviewShader( const std::filesystem::path &shaderDir, bool halfLambert )
{
	auto pair = LoadBlenderMaterialShader(shaderDir, {"vertexlit_and_unlit_generic_vs30",
		"vertexlit_and_unlit_generic_ps30", halfLambert ? 4u : 0u, 2, 4, 0});
	return {std::move(pair.vertex), std::move(pair.fragment)};
}
