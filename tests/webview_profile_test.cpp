#include "webview_profile.h"
#include <cassert>
#include <sstream>

int main()
{
    auto port = [](const char *text) {
        std::istringstream input(text);
        return sh_webview_profile::diagnostic_port(input);
    };
    assert(port("") == 0 && port(" ") == 0 && port("65536") == 0 && port("1023") == 0);
    assert(port("9222x") == 0 && port("9222 1234") == 0 && port("-9222") == 0);
    assert(port("1024") == 1024 && port(" \t65535\r\n") == 65535);
    assert(sh_webview_profile::path(L"C:\\Users\\Alex\\AppData\\Local\\snapmap-plus") ==
           L"C:\\Users\\Alex\\AppData\\Local\\snapmap-plus\\cache\\webview2");
    assert(sh_webview_profile::path(L"D:\\private profile") == L"D:\\private profile\\cache\\webview2");
}
