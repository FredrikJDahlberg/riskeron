cmake_minimum_required(VERSION 3.25)
# VERSION is the one place the release number is written.
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" RISKERON_VERSION LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
project(riskeron VERSION ${RISKERON_VERSION} LANGUAGES CXX)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(RISKERON_IS_TOP_LEVEL ON)
else()
    set(RISKERON_IS_TOP_LEVEL OFF)
endif()
option(RISKERON_BUILD_TESTS "Build the tests and the benchmark" ${RISKERON_IS_TOP_LEVEL})
option(RISKERON_SANITIZE "Build with the address and undefined behavior sanitizers" OFF)
set(RISKERON_ARCH "" CACHE STRING "-march for the fast CPU backend, e.g. x86-64-v3 for AVX2 or native")

# GCC cannot build it: it lacks Objective-C++ with automatic reference counting.
if(APPLE AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(RISKERON_METAL_DEFAULT ON)
else()
    set(RISKERON_METAL_DEFAULT OFF)
endif()
option(RISKERON_METAL "Build the Metal backend (macOS only)" ${RISKERON_METAL_DEFAULT})

option(RISKERON_BUILD_SERVER "Build risk_server and risk_feed, which need seqeron and Aeron" OFF)

find_package(Threads REQUIRED)

set(MAIN_PATH src/main/cpp/org/limitless/riskeron)
set(TEST_PATH src/test/cpp/org/limitless/riskeron)

add_library(riskeron STATIC
        ${MAIN_PATH}/Backtest.cpp
        ${MAIN_PATH}/BlackScholes.cpp
        ${MAIN_PATH}/EquityExposure.cpp
        ${MAIN_PATH}/FastCpuBackend.cpp
        ${MAIN_PATH}/Model.cpp
        ${MAIN_PATH}/PreTradeRisk.cpp
        ${MAIN_PATH}/ReferenceBackend.cpp
        ${MAIN_PATH}/RiskAttribution.cpp
        ${MAIN_PATH}/RiskEngine.cpp
        ${MAIN_PATH}/RiskLimits.cpp
        ${MAIN_PATH}/ScenarioPricer.cpp
        ${MAIN_PATH}/Scenarios.cpp
        ${MAIN_PATH}/Stress.cpp
        ${MAIN_PATH}/SyntheticPortfolio.cpp
        ${MAIN_PATH}/detail/PriceBlock.cpp
        ${MAIN_PATH}/detail/SinglePrecision.cpp)
add_library(riskeron::riskeron ALIAS riskeron)
target_include_directories(riskeron PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/main/cpp>)
target_compile_features(riskeron PUBLIC cxx_std_20)
target_link_libraries(riskeron PUBLIC Threads::Threads)

if(RISKERON_METAL)
    enable_language(OBJCXX)
    set(RISKERON_METAL_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/generated/RiskKernelsSource.hpp")
    add_custom_command(OUTPUT "${RISKERON_METAL_SOURCE}"
            COMMAND ${CMAKE_COMMAND}
                -DHEADER=${CMAKE_CURRENT_SOURCE_DIR}/${MAIN_PATH}/kernel/OptionKernel.hpp
                -DKERNELS=${CMAKE_CURRENT_SOURCE_DIR}/${MAIN_PATH}/metal/RiskKernels.metal
                -DOUTPUT=${RISKERON_METAL_SOURCE}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedMetal.cmake
            DEPENDS ${MAIN_PATH}/kernel/OptionKernel.hpp ${MAIN_PATH}/metal/RiskKernels.metal cmake/EmbedMetal.cmake
            VERBATIM)
    target_sources(riskeron PRIVATE ${MAIN_PATH}/MetalBackend.mm "${RISKERON_METAL_SOURCE}")
    set_source_files_properties(${MAIN_PATH}/MetalBackend.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_include_directories(riskeron PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_link_libraries(riskeron PRIVATE "-framework Foundation" "-framework Metal")
    # Tells users of the library that MetalBackend.hpp has something behind it.
    target_compile_definitions(riskeron PUBLIC RISKERON_METAL=1)
endif()

# Only these files are built for more than the baseline processor. The two -fno options say that nothing reads errno or
# floating-point traps, without which the pricing loop is not vectorized. -ffast-math stays off: it may reorder sums.
set(RISKERON_FAST_OPTIONS -O3 -fno-math-errno -fno-trapping-math)
# GCC fuses multiplications and additions as each loop suits it, so an option without a shock could be rounded another
# way than the same option in the pricing loop. Clang fuses only within an expression, the same way everywhere.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    list(APPEND RISKERON_FAST_OPTIONS -ffp-contract=off)
endif()
if(RISKERON_ARCH)
    list(APPEND RISKERON_FAST_OPTIONS -march=${RISKERON_ARCH})
endif()
set_source_files_properties(${MAIN_PATH}/FastCpuBackend.cpp ${MAIN_PATH}/detail/PriceBlock.cpp PROPERTIES COMPILE_OPTIONS "${RISKERON_FAST_OPTIONS}")

# The risk server's logic, still without seqeron: it takes messages as bytes. The codecs are generated, so SYSTEM.
add_library(riskeron_server_core STATIC
        ${MAIN_PATH}/server/Accounts.cpp
        ${MAIN_PATH}/server/Executor.cpp
        ${MAIN_PATH}/server/Markets.cpp
        ${MAIN_PATH}/server/OpenOrders.cpp
        ${MAIN_PATH}/server/RiskServer.cpp
        ${MAIN_PATH}/server/RiskState.cpp
        ${MAIN_PATH}/server/RiskWorker.cpp
        ${MAIN_PATH}/server/ScenarioBook.cpp
        ${MAIN_PATH}/server/SyntheticFeed.cpp)
target_link_libraries(riskeron_server_core PUBLIC riskeron)
target_include_directories(riskeron_server_core SYSTEM PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/main/generated/sbe>)

if(RISKERON_IS_TOP_LEVEL)
    target_compile_options(riskeron_server_core PRIVATE -Wall -Wextra -Wpedantic -Werror)
    target_compile_options(riskeron PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()
if(RISKERON_SANITIZE)
    target_compile_options(riskeron PUBLIC -fsanitize=address,undefined -fno-sanitize-recover=all)
    target_link_options(riskeron PUBLIC -fsanitize=address,undefined)
endif()

if(RISKERON_BUILD_TESTS)
    enable_testing()
    include(FetchContent)
    FetchContent_Declare(googletest
            GIT_REPOSITORY https://github.com/google/googletest.git
            GIT_TAG        v1.16.0
            GIT_SHALLOW    TRUE)
    set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
    # As -I rather than -isystem: a GoogleTest installed in /usr/local/include would come before the latter.
    set_target_properties(gtest gtest_main PROPERTIES SYSTEM OFF INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "")
    include(GoogleTest)
    add_executable(riskeron_tests
            ${TEST_PATH}/BackendTest.cpp
            ${TEST_PATH}/BacktestTest.cpp
            ${TEST_PATH}/BlackScholesTest.cpp
            ${TEST_PATH}/EquityExposureTest.cpp
            ${TEST_PATH}/KernelTest.cpp
            ${TEST_PATH}/PreTradeRiskTest.cpp
            ${TEST_PATH}/QuantLibTest.cpp
            ${TEST_PATH}/RiskAttributionTest.cpp
            ${TEST_PATH}/RiskEngineTest.cpp
            ${TEST_PATH}/RiskLimitsTest.cpp
            ${TEST_PATH}/ScenarioPricerTest.cpp
            ${TEST_PATH}/ScenariosTest.cpp
            ${TEST_PATH}/StressTest.cpp
            ${TEST_PATH}/server/AccountsTest.cpp
            ${TEST_PATH}/server/ExecutorTest.cpp
            ${TEST_PATH}/server/MarketsTest.cpp
            ${TEST_PATH}/server/OpenOrdersTest.cpp
            ${TEST_PATH}/server/RiskServerTest.cpp
            ${TEST_PATH}/server/RiskStateTest.cpp
            ${TEST_PATH}/server/ScenarioBookTest.cpp
            ${TEST_PATH}/server/SyntheticFeedTest.cpp)
    target_link_libraries(riskeron_tests PRIVATE riskeron_server_core GTest::gtest_main)
    # GoogleTest's own headers warn with recent versions of Clang.
    include(CheckCXXCompilerFlag)
    check_cxx_compiler_flag(-Wcharacter-conversion RISKERON_HAS_CHARACTER_CONVERSION)
    if(RISKERON_HAS_CHARACTER_CONVERSION)
        target_compile_options(riskeron_tests PRIVATE -Wno-character-conversion)
    endif()
    target_compile_definitions(riskeron_tests PRIVATE
            RISKERON_TEST_RESOURCES="${CMAKE_CURRENT_SOURCE_DIR}/src/test/resources")
    gtest_discover_tests(riskeron_tests)

    add_executable(riskeron_benchmark ${TEST_PATH}/Benchmark.cpp)
    target_link_libraries(riskeron_benchmark PRIVATE riskeron)
endif()

if(RISKERON_BUILD_SERVER)
    include(FetchContent)
    # The members and the ClientProxy have to be of the same release.
    FetchContent_Declare(seqeron
            GIT_REPOSITORY https://github.com/FredrikJDahlberg/seqeron.git
            GIT_TAG        v0.20.0
            GIT_SHALLOW    TRUE)
    FetchContent_MakeAvailable(seqeron)
    foreach(program IN ITEMS risk_server:RiskServerMain risk_feed:RiskFeedMain)
        string(REPLACE ":" ";" program "${program}")
        list(GET program 0 target)
        list(GET program 1 source)
        add_executable(${target} ${MAIN_PATH}/server/${source}.cpp)
        target_link_libraries(${target} PRIVATE riskeron_server_core seqeron::seqeron_core)
        if(RISKERON_IS_TOP_LEVEL)
            target_compile_options(${target} PRIVATE -Wall -Wextra)
        endif()
    endforeach()
endif()
