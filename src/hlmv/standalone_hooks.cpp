// Linked into hlmv executables only: tier0's command-line parser reports through the compiler's diagnostic hook,
// which studiomdl defines when the viewer is embedded alongside it (pylib).
#include <format>
#include <string_view>

[[noreturn]] void ErrorV(std::string_view fmt, std::format_args args); // tier0/dbg.h, without its tchar macros

[[noreturn]] void MdlErrorV(std::string_view fmt, std::format_args args) { ErrorV(fmt, args); }
