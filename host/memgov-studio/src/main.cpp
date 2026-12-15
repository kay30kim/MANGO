#include <cstdio>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

#include "studio.hpp"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#include <shellapi.h>
#else
#include <csignal>
#endif

int main(int argc, char **argv) {
    std::vector<std::string> args;
#ifdef _WIN32
    // UTF-8 arguments and console output; "\n" line ends in files, as on every other platform.
    int n = 0;
    if (LPWSTR *w = CommandLineToArgvW(GetCommandLineW(), &n)) {
        for (int i = 0; i < n; i++) {
            int len = WideCharToMultiByte(CP_UTF8, 0, w[i], -1, nullptr, 0, nullptr, nullptr);
            std::string s(len > 0 ? (size_t)len - 1 : 0, '\0');
            if (len > 1) WideCharToMultiByte(CP_UTF8, 0, w[i], -1, &s[0], len, nullptr, nullptr);
            args.push_back(s);
        }
        LocalFree(w);
    }
    SetConsoleOutputCP(CP_UTF8);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#else
    std::signal(SIGPIPE, SIG_IGN);
    args.assign(argv, argv + argc);
#endif
    (void)argc;
    (void)argv;
    try {
        return mg::run_studio(args);
    } catch (const std::exception &e) {
        std::cerr << "memgov-studio: " << e.what() << "\n";
        return 1;
    }
}
