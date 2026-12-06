#pragma once

#include <iosfwd>

namespace doc_finder {

inline constexpr const char* kVersion = "2.0.0";

int run_cli(int argc, char** argv, std::ostream& out, std::ostream& err);

} // namespace doc_finder
