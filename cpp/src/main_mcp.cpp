#include "ecu_mcp.hpp"

#include <iostream>
#include <string>

int main(int argc, char** argv) {
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    std::string client_name;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--client" && i + 1 < argc) client_name = argv[++i];
    }

    ecu::mcp::StdioServer server(std::move(client_name));
    return server.run(std::cin, std::cout);
}
