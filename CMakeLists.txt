cmake_minimum_required(VERSION 3.25)
project(quant_app LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(QA_NATIVE "Tune for the CPU of the build machine (-march=native)" ON)
option(QA_TESTS "Build the test suite (fetches GoogleTest)" ON)
option(QA_SANITIZE "Build with AddressSanitizer and UBSan" OFF)

# Header-only core: domain <- application <- adapters <- apps. Nothing in domain/ includes an OS header.
add_library(qa_core INTERFACE)
target_include_directories(qa_core INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})

if(MSVC)
  target_compile_options(qa_core INTERFACE /W4 /permissive- /EHsc $<$<CONFIG:Release>:/O2 /Oi /GL>)
  if(QA_NATIVE)
    target_compile_options(qa_core INTERFACE /arch:AVX2)
  endif()
else()
  target_compile_options(qa_core INTERFACE -Wall -Wextra -Wpedantic $<$<CONFIG:Release>:-O3>)
  if(QA_NATIVE)
    target_compile_options(qa_core INTERFACE -march=native)
  endif()
  if(QA_SANITIZE)
    target_compile_options(qa_core INTERFACE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(qa_core INTERFACE -fsanitize=address,undefined)
  endif()
endif()

find_package(Threads REQUIRED)

find_package(ZLIB)
add_executable(backtest apps/backtest/backtest.cpp)
target_link_libraries(backtest PRIVATE qa_core)
if(ZLIB_FOUND)
  target_compile_definitions(backtest PRIVATE QA_HAVE_ZLIB)
  target_link_libraries(backtest PRIVATE ZLIB::ZLIB)
  # Resumable per-symbol extraction from a full-day .gz (checkpoints at deflate block boundaries).
  add_executable(itch_extract apps/itch_extract/itch_extract.cpp)
  target_link_libraries(itch_extract PRIVATE ZLIB::ZLIB)
endif()

add_executable(bench apps/bench/bench.cpp)
target_link_libraries(bench PRIVATE qa_core Threads::Threads)

add_executable(itch_to_pcap apps/pcap_tools/itch_to_pcap.cpp)
target_link_libraries(itch_to_pcap PRIVATE qa_core)
add_executable(pcap_replay apps/pcap_tools/pcap_replay.cpp)
target_link_libraries(pcap_replay PRIVATE qa_core)

add_executable(ipc_selftest apps/ipc_selftest/ipc_selftest.cpp)
target_link_libraries(ipc_selftest PRIVATE qa_core)

add_executable(mm_engine apps/mm_engine/mm_engine.cpp)
target_link_libraries(mm_engine PRIVATE qa_core)

add_executable(golden_replay tests/golden/golden_replay.cpp)
target_link_libraries(golden_replay PRIVATE qa_core)

add_executable(itch_fuzz tests/fuzz/itch_fuzz.cpp)
target_link_libraries(itch_fuzz PRIVATE qa_core)

add_executable(signal_research apps/research/signal_research.cpp)
target_link_libraries(signal_research PRIVATE qa_core)

add_executable(synth_gen apps/synth/synth_gen.cpp)
target_link_libraries(synth_gen PRIVATE qa_core)

# Network adapters: POSIX sockets, so Linux and WSL only.
if(UNIX)
  add_executable(paper_trader apps/paper_trader/paper_trader.cpp)
  target_link_libraries(paper_trader PRIVATE qa_core)
  add_executable(mock_exchange apps/mock_exchange/mock_exchange.cpp)
  target_link_libraries(mock_exchange PRIVATE qa_core Threads::Threads)
  add_executable(ouch_trials tests/connectivity/ouch_trials.cpp)
  target_link_libraries(ouch_trials PRIVATE qa_core)
  add_executable(connectivity_fuzz tests/connectivity/connectivity_fuzz.cpp)
  target_link_libraries(connectivity_fuzz PRIVATE qa_core)
endif()

if(QA_TESTS)
  include(FetchContent)
  FetchContent_Declare(googletest
    GIT_REPOSITORY https://github.com/google/googletest.git
    GIT_TAG v1.15.2)
  set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
  FetchContent_MakeAvailable(googletest)
  enable_testing()
  add_executable(domain_tests tests/domain_tests.cpp)
  target_link_libraries(domain_tests PRIVATE qa_core GTest::gtest_main Threads::Threads)
  include(GoogleTest)
  gtest_discover_tests(domain_tests)
  if(UNIX)
    add_executable(connectivity_tests tests/connectivity/connectivity_tests.cpp)
    target_link_libraries(connectivity_tests PRIVATE qa_core GTest::gtest_main Threads::Threads)
    gtest_discover_tests(connectivity_tests)
  endif()
endif()
