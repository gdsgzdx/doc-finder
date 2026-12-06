cmake_minimum_required(VERSION 3.16)
project(doc_finder VERSION 2.0.0 LANGUAGES CXX)

option(DOC_FINDER_BUILD_TESTS "Build tests" ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(doc_finder_core
    src/core/tokenizer.cpp
    src/core/query_parser.cpp
    src/core/document_scanner.cpp
    src/core/inverted_index.cpp
    src/core/snippet_extractor.cpp
    src/core/search_engine.cpp
    src/infrastructure/mapped_file.cpp
    src/infrastructure/index_store.cpp
)
target_include_directories(doc_finder_core PUBLIC include)
target_link_libraries(doc_finder_core PUBLIC Threads::Threads)
target_compile_options(doc_finder_core
    PUBLIC
        $<$<CXX_COMPILER_ID:MSVC>:/utf-8>
    PRIVATE
        $<$<CXX_COMPILER_ID:MSVC>:/W4>
        $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall;-Wextra;-Wpedantic>
)

add_executable(doc_finder src/app/main.cpp src/app/cli.cpp)
target_link_libraries(doc_finder PRIVATE doc_finder_core)
target_compile_options(doc_finder PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>:/W4>
    $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall;-Wextra;-Wpedantic>
)
if(WIN32)
    target_link_libraries(doc_finder PRIVATE shell32)
endif()

if(DOC_FINDER_BUILD_TESTS)
    enable_testing()

    function(doc_finder_add_test target_name source_file)
        add_executable(${target_name} ${source_file} ${ARGN})
        target_link_libraries(${target_name} PRIVATE doc_finder_core)
        target_compile_options(${target_name} PRIVATE
            $<$<CXX_COMPILER_ID:MSVC>:/W4>
            $<$<NOT:$<CXX_COMPILER_ID:MSVC>>:-Wall;-Wextra;-Wpedantic>
        )
        add_test(NAME ${target_name} COMMAND ${target_name})
    endfunction()

    doc_finder_add_test(doc_finder_tokenizer_tests tests/tokenizer_tests.cpp)
    doc_finder_add_test(doc_finder_query_parser_tests tests/query_parser_tests.cpp)
    doc_finder_add_test(doc_finder_scanner_tests tests/document_scanner_tests.cpp)
    doc_finder_add_test(doc_finder_index_tests tests/inverted_index_tests.cpp)
    doc_finder_add_test(doc_finder_store_tests tests/index_store_tests.cpp)
    doc_finder_add_test(doc_finder_snippet_tests tests/snippet_extractor_tests.cpp)
    doc_finder_add_test(doc_finder_search_tests tests/search_engine_tests.cpp)
    doc_finder_add_test(doc_finder_cli_tests tests/cli_tests.cpp src/app/cli.cpp)
endif()

include(GNUInstallDirs)
install(TARGETS doc_finder RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES README.md README.zh-CN.md LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR})
install(DIRECTORY examples/documents DESTINATION ${CMAKE_INSTALL_DOCDIR}/examples)
