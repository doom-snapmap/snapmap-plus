/* Two ordinary C++ exception scopes exercise the editor-exit notification boundary. */
extern "C" void recovery_note_redirect(void);
extern "C" void recovery_map_cancelled(void);

namespace {
struct ParseError {};

__declspec(noinline) void parse_declaration()
{
    recovery_note_redirect();
    throw ParseError{};
}
}

extern "C" int test_parser_error(int handle_in_parser)
{
    try {
        try {
            parse_declaration();
        } catch (const ParseError &) {
            if (handle_in_parser) return 1;
            throw;
        }
    } catch (const ParseError &) {
        recovery_map_cancelled();
        return 2;
    }
    return 0;
}
