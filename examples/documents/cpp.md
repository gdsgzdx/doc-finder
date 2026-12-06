# Modern C++17 Engineering

Well-structured C++ projects separate core domain logic from storage and CLI adapters, rely on strict compiler warnings (`/W4`, `-Wall -Wextra -Wpedantic`), and ship deterministic automated tests via CTest.

## Zero-Dependency Portability

By using only the C++17 standard library (`std::filesystem`, `<chrono>`, `<optional>`, standard containers), `doc_finder` builds cleanly across Windows MSVC, MinGW GCC, Linux GCC/Clang, and macOS Clang without external package managers.
