#pragma once
#include <istream>
#include <string>

namespace sh_webview_profile {

inline int diagnostic_port(std::istream &input)
{
    int port = 0;
    input >> std::ws;
    while (input.peek() >= '0' && input.peek() <= '9') {
        port = port * 10 + input.get() - '0';
        if (port > 65535) return 0;
    }
    input >> std::ws;
    return port >= 1024 && input.eof() && !input.bad() ? port : 0;
}

inline std::wstring path(const std::wstring &profile)
{
    return profile + L"\\cache\\webview2";
}

}
