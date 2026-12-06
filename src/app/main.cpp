#include "doc_finder/cli.hpp"

#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#endif

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);

    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv != nullptr && wargc > 0) {
        std::vector<std::string> utf8_args;
        utf8_args.reserve(static_cast<std::size_t>(wargc));
        for (int i = 0; i < wargc; ++i) {
            const int needed = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
            if (needed > 1) {
                std::string converted(static_cast<std::size_t>(needed - 1), '\0');
                WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, converted.data(), needed, nullptr, nullptr);
                utf8_args.push_back(std::move(converted));
            } else {
                utf8_args.emplace_back();
            }
        }
        LocalFree(wargv);

        std::vector<char*> utf8_ptrs;
        utf8_ptrs.reserve(utf8_args.size());
        for (auto& arg : utf8_args) {
            utf8_ptrs.push_back(arg.data());
        }
        return doc_finder::run_cli(static_cast<int>(utf8_ptrs.size()), utf8_ptrs.data(), std::cout, std::cerr);
    }
#endif
    return doc_finder::run_cli(argc, argv, std::cout, std::cerr);
}
