cmake_minimum_required(VERSION 3.20)
project(engine VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# ---------------------------------------------------------------------------
# Options
# ---------------------------------------------------------------------------
set(ENGINE_ARCH "native" CACHE STRING "Target ISA: native | avx512vnni | avx512 | avx2 | sse41 | neon | generic")
set_property(CACHE ENGINE_ARCH PROPERTY STRINGS native avx512vnni avx512 avx2 sse41 neon generic)
option(ENGINE_USE_PEXT "Use BMI2 PEXT slider indexing when BMI2 is available (disable on AMD Zen1/Zen2)" ON)
option(ENGINE_LTO      "Enable link-time optimisation" ON)
# Optional tooling deps (Phase 4) -- the core engine binary stays dependency free.
option(ENGINE_WITH_LICHESS "lichess-ingest zstd/URL input and lichess-bot (libcurl + libzstd)" OFF)
option(ENGINE_WITH_SYZYGY  "Build Syzygy probing via Fathom (FetchContent)" OFF)

# ---------------------------------------------------------------------------
# Compiler flags
# ---------------------------------------------------------------------------
set(ENGINE_ARCH_FLAGS "")
if(ENGINE_ARCH STREQUAL "native")
  set(ENGINE_ARCH_FLAGS -march=native)
elseif(ENGINE_ARCH STREQUAL "avx512vnni")
  set(ENGINE_ARCH_FLAGS -march=x86-64-v4 -mavx512vnni -mbmi2)
elseif(ENGINE_ARCH STREQUAL "avx512")
  set(ENGINE_ARCH_FLAGS -march=x86-64-v4 -mbmi2)
elseif(ENGINE_ARCH STREQUAL "avx2")
  set(ENGINE_ARCH_FLAGS -march=x86-64-v3)
elseif(ENGINE_ARCH STREQUAL "sse41")
  set(ENGINE_ARCH_FLAGS -march=x86-64-v2)
elseif(ENGINE_ARCH STREQUAL "neon")
  set(ENGINE_ARCH_FLAGS -march=armv8.2-a+dotprod)
endif()

set(ENGINE_CXX_FLAGS -Wall -Wextra -fno-exceptions -fno-rtti)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  # clang 18 mis-detects AVX10 on some Xeons with -march=native; harmless.
  list(APPEND ENGINE_CXX_FLAGS -Wno-invalid-feature-combination)
endif()
set(ENGINE_RELEASE_FLAGS -O3)
if(ENGINE_LTO)
  list(APPEND ENGINE_RELEASE_FLAGS -flto)
endif()

# ---------------------------------------------------------------------------
# SIMD feature detection: compile probes with the chosen -march and inspect
# the predefined macros, then expose USE_* definitions to the sources.
# ---------------------------------------------------------------------------
include(CheckCXXSourceCompiles)
set(CMAKE_REQUIRED_FLAGS "${ENGINE_ARCH_FLAGS}")
string(REPLACE ";" " " CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS}")
macro(engine_probe var macro_cond)
  check_cxx_source_compiles("
    #if !(${macro_cond})
    #error not available
    #endif
    int main() { return 0; }" ${var})
endmacro()
engine_probe(ENGINE_HAS_AVX512VNNI "defined(__AVX512VNNI__) && defined(__AVX512BW__)")
engine_probe(ENGINE_HAS_AVX512     "defined(__AVX512F__) && defined(__AVX512BW__)")
engine_probe(ENGINE_HAS_AVXVNNI    "defined(__AVXVNNI__)")
engine_probe(ENGINE_HAS_AVX2       "defined(__AVX2__)")
engine_probe(ENGINE_HAS_SSE41      "defined(__SSE4_1__)")
engine_probe(ENGINE_HAS_BMI2       "defined(__BMI2__)")
engine_probe(ENGINE_HAS_NEON       "defined(__ARM_NEON)")
engine_probe(ENGINE_HAS_NEON_DOT   "defined(__ARM_FEATURE_DOTPROD)")
unset(CMAKE_REQUIRED_FLAGS)

set(ENGINE_DEFS "")
set(ENGINE_SIMD "scalar")
if(ENGINE_HAS_AVX512VNNI)
  list(APPEND ENGINE_DEFS USE_AVX512 USE_VNNI USE_AVX2 USE_SSE41)
  set(ENGINE_SIMD "AVX-512 VNNI")
elseif(ENGINE_HAS_AVX512)
  list(APPEND ENGINE_DEFS USE_AVX512 USE_AVX2 USE_SSE41)
  set(ENGINE_SIMD "AVX-512")
elseif(ENGINE_HAS_AVX2)
  list(APPEND ENGINE_DEFS USE_AVX2 USE_SSE41)
  set(ENGINE_SIMD "AVX2")
  if(ENGINE_HAS_AVXVNNI)
    list(APPEND ENGINE_DEFS USE_AVXVNNI)
    set(ENGINE_SIMD "AVX2 + AVX-VNNI")
  endif()
elseif(ENGINE_HAS_SSE41)
  list(APPEND ENGINE_DEFS USE_SSE41)
  set(ENGINE_SIMD "SSE4.1")
elseif(ENGINE_HAS_NEON)
  list(APPEND ENGINE_DEFS USE_NEON)
  set(ENGINE_SIMD "NEON")
  if(ENGINE_HAS_NEON_DOT)
    list(APPEND ENGINE_DEFS USE_NEON_DOTPROD)
    set(ENGINE_SIMD "NEON + dotprod")
  endif()
endif()
if(ENGINE_HAS_BMI2 AND ENGINE_USE_PEXT)
  list(APPEND ENGINE_DEFS USE_PEXT)
endif()
message(STATUS "engine: arch=${ENGINE_ARCH} simd=${ENGINE_SIMD} pext=${ENGINE_HAS_BMI2}/${ENGINE_USE_PEXT}")

# ---------------------------------------------------------------------------
# Targets
# ---------------------------------------------------------------------------
set(ENGINE_CORE_SOURCES
  src/board/bitboard.cpp
  src/board/zobrist.cpp
  src/board/position.cpp
  src/board/movegen.cpp
  src/board/perft.cpp
  src/eval/eval.cpp
  src/search/tt.cpp
  src/search/movepick.cpp
  src/search/search.cpp
  src/search/syzygy.cpp
  src/nnue/nnue.cpp
  src/nnue/nnue_test.cpp
  src/tools/datagen.cpp
  src/tools/datastats.cpp
  src/tools/train.cpp
  src/tools/lichess_ingest.cpp
  src/tools/lichess_bot.cpp
  src/tools/proc.cpp
  src/tools/match.cpp
  src/tools/studio.cpp
  src/net/http.cpp
  src/uci/output.cpp
  src/uci/uci.cpp
)

add_library(engine_core STATIC ${ENGINE_CORE_SOURCES})

# Default network embedded into the binary with assembler .incbin.
set(ENGINE_EVAL_FILE "${CMAKE_SOURCE_DIR}/nets/default.nnue" CACHE FILEPATH "NNUE file to embed")
if(EXISTS "${ENGINE_EVAL_FILE}")
  set_source_files_properties(src/nnue/nnue.cpp PROPERTIES
    COMPILE_DEFINITIONS "ENGINE_EMBEDDED_NET=\"${ENGINE_EVAL_FILE}\""
    OBJECT_DEPENDS "${ENGINE_EVAL_FILE}")
  message(STATUS "engine: embedding ${ENGINE_EVAL_FILE}")
else()
  message(STATUS "engine: no ${ENGINE_EVAL_FILE}; binary falls back to the classical evaluation")
endif()
target_include_directories(engine_core PUBLIC src)
target_compile_definitions(engine_core PUBLIC ${ENGINE_DEFS} ENGINE_VERSION="${PROJECT_VERSION}")
target_compile_options(engine_core PUBLIC ${ENGINE_ARCH_FLAGS} ${ENGINE_CXX_FLAGS}
                       $<$<CONFIG:Release>:${ENGINE_RELEASE_FLAGS}>)
target_link_options(engine_core PUBLIC ${ENGINE_ARCH_FLAGS} $<$<CONFIG:Release>:${ENGINE_RELEASE_FLAGS}>)

find_package(Threads REQUIRED)

# Optional Syzygy probing via Fathom (C library, fetched at configure time).
if(ENGINE_WITH_SYZYGY)
  enable_language(C)
  include(FetchContent)
  FetchContent_Declare(fathom
    GIT_REPOSITORY https://github.com/jdart1/Fathom.git
    GIT_TAG        master
    GIT_SHALLOW    TRUE)
  FetchContent_GetProperties(fathom)
  if(NOT fathom_POPULATED)
    FetchContent_Populate(fathom)
  endif()
  add_library(fathom STATIC ${fathom_SOURCE_DIR}/src/tbprobe.c)
  target_include_directories(fathom PUBLIC ${fathom_SOURCE_DIR}/src)
  target_compile_options(fathom PRIVATE ${ENGINE_ARCH_FLAGS} -O3 -w)
  target_compile_definitions(engine_core PUBLIC USE_SYZYGY)
  target_link_libraries(engine_core PUBLIC fathom)
  message(STATUS "engine: Syzygy support via Fathom enabled")
endif()
# Optional lichess tooling: libcurl (URL input, Bot API) and libzstd (.zst input).
# Without them the core binary has no external dependencies and lichess-ingest
# still reads plain JSONL files or stdin.
if(ENGINE_WITH_LICHESS)
  find_package(CURL QUIET)
  if(CURL_FOUND)
    target_link_libraries(engine_core PUBLIC CURL::libcurl)
    target_compile_definitions(engine_core PUBLIC ENGINE_HAVE_CURL)
    message(STATUS "engine: libcurl ${CURL_VERSION_STRING} found (URL input, lichess-bot)")
  else()
    message(WARNING "engine: libcurl not found; lichess-bot and URL input disabled")
  endif()

  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(ZSTD IMPORTED_TARGET libzstd)
  endif()
  if(ZSTD_FOUND)
    target_link_libraries(engine_core PUBLIC PkgConfig::ZSTD)
  else()
    message(STATUS "engine: libzstd not found, fetching it")
    include(FetchContent)
    set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
    set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(zstd
      GIT_REPOSITORY https://github.com/facebook/zstd.git
      GIT_TAG        v1.5.6
      GIT_SHALLOW    TRUE
      SOURCE_SUBDIR  build/cmake)
    FetchContent_MakeAvailable(zstd)
    target_link_libraries(engine_core PUBLIC libzstd_static)
    target_include_directories(engine_core PUBLIC ${zstd_SOURCE_DIR}/lib)
  endif()
  target_compile_definitions(engine_core PUBLIC ENGINE_HAVE_ZSTD)
endif()

add_executable(engine src/main.cpp)
target_link_libraries(engine_core PUBLIC Threads::Threads)
target_link_libraries(engine PRIVATE engine_core)

# ---------------------------------------------------------------------------
# Tests (ctest)
# ---------------------------------------------------------------------------
enable_testing()
add_test(NAME perft_suite_fast COMMAND engine perft-suite 5)
add_test(NAME perft_startpos_d5 COMMAND sh -c "$<TARGET_FILE:engine> perft 5 | grep -q 'Nodes searched: 4865609'")
add_test(NAME uci_protocol COMMAND ${CMAKE_SOURCE_DIR}/tests/uci_test.sh $<TARGET_FILE:engine>)
add_test(NAME nnue_selftest COMMAND engine nnue-test)
add_test(NAME training_pipeline COMMAND ${CMAKE_SOURCE_DIR}/tests/pipeline_test.sh $<TARGET_FILE:engine>)
add_test(NAME match_runner COMMAND sh -c
  "$<TARGET_FILE:engine> match --games 4 --nodes 400 --concurrency 2; [ $? -eq 2 ]")
add_test(NAME bench_deterministic COMMAND sh -c
  "a=$($<TARGET_FILE:engine> bench 5 2>/dev/null | grep 'Nodes searched'); b=$($<TARGET_FILE:engine> bench 5 2>/dev/null | grep 'Nodes searched'); echo \"$a\"; [ \"$a\" = \"$b\" ]")
