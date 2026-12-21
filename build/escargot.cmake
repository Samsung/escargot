# See CMakeLists.txt's own cmake_minimum_required for why the "...4.0" range
# is needed (CMake 4.x hard-errors below policy version 3.5 otherwise).
CMAKE_MINIMUM_REQUIRED (VERSION 2.8.12...4.0 FATAL_ERROR)

IF (ESCARGOT_NAPI AND ESCARGOT_ENABLE_SHELL)
    MESSAGE(FATAL_ERROR "ESCARGOT_NAPI is enabled. The standard C++ shell target is not supported when Node-API is enabled because all proprietary public APIs are hidden for binary size optimization. Please configure with -DESCARGOT_ENABLE_SHELL=OFF instead.")
ENDIF()

SET (ESCARGOT_INCDIRS
    ${ESCARGOT_INCDIRS}
    ${ESCARGOT_ROOT}/src/
    ${ESCARGOT_THIRD_PARTY_ROOT}
    ${ESCARGOT_THIRD_PARTY_ROOT}/checked_arithmetic/
    ${ESCARGOT_THIRD_PARTY_ROOT}/double_conversion/
    ${ESCARGOT_THIRD_PARTY_ROOT}/lz4/
    ${ESCARGOT_THIRD_PARTY_ROOT}/rapidjson/include/
    ${ESCARGOT_THIRD_PARTY_ROOT}/yarr/
    ${ESCARGOT_THIRD_PARTY_ROOT}/runtime_icu_binder/
    ${ESCARGOT_THIRD_PARTY_ROOT}/robin_map/include/
    ${ESCARGOT_THIRD_PARTY_ROOT}/xsum/
)

# Determine compilation flags for core escargot target per CMake configuration.
# ESCARGOT_CXXFLAGS/LDFLAGS/DEFINITIONS below stay config-independent; the
# Debug/Release(/RelWithDebInfo/MinSizeRel)-specific pieces are computed
# unconditionally here and selected via $<CONFIG:...> generator expressions at
# each TARGET_COMPILE_OPTIONS/TARGET_LINK_LIBRARIES/TARGET_COMPILE_DEFINITIONS
# call site below (see ESCARGOT_CONFIG_CXXFLAGS/LDFLAGS/DEFINITIONS), so multi-
# config generators (Visual Studio, Xcode, Ninja Multi-Config) pick the right
# one at build time -- CMAKE_BUILD_TYPE isn't set at configure time for those.
IF (ESCARGOT_COMPILER_ID STREQUAL "MSVC")
    # For MSVC, replace /O2 with /O1 size optimization
    STRING (REPLACE "/O2" "/O1" ESCARGOT_CXXFLAGS_MINSIZEREL "${ESCARGOT_CXXFLAGS_RELEASE}")
ELSE()
    # For GCC/Clang, replace -O2 with -Os size optimization
    STRING (REPLACE "-O2" "-Os" ESCARGOT_CXXFLAGS_MINSIZEREL "${ESCARGOT_CXXFLAGS_RELEASE}")
ENDIF()

# "Release-type" here also covers an empty/unset CMAKE_BUILD_TYPE (single-config
# generator with no -DCMAKE_BUILD_TYPE), matching the previous textual ELSE() default.
SET (ESCARGOT_CONFIG_CXXFLAGS
    $<$<CONFIG:Debug>:${ESCARGOT_CXXFLAGS_DEBUG}>
    $<$<CONFIG:MinSizeRel>:${ESCARGOT_CXXFLAGS_MINSIZEREL}>
    $<$<AND:$<NOT:$<CONFIG:Debug>>,$<NOT:$<CONFIG:MinSizeRel>>>:${ESCARGOT_CXXFLAGS_RELEASE}>
)
SET (ESCARGOT_CONFIG_LDFLAGS
    $<$<CONFIG:Debug>:${ESCARGOT_LDFLAGS_DEBUG}>
    $<$<NOT:$<CONFIG:Debug>>:${ESCARGOT_LDFLAGS_RELEASE}>
)
SET (ESCARGOT_CONFIG_DEFINITIONS
    $<$<CONFIG:Debug>:${ESCARGOT_DEFINITIONS_DEBUG}>
    $<$<NOT:$<CONFIG:Debug>>:${ESCARGOT_DEFINITIONS_RELEASE}>
)



option(ESCARGOT_ASAN "Build with AddressSanitizer" OFF)
IF (ESCARGOT_ASAN)
    SET (ESCARGOT_CXXFLAGS ${ESCARGOT_CXXFLAGS} -fsanitize=address)
    # Let the compiler select and order its matching sanitizer runtime.
    SET (ESCARGOT_LDFLAGS ${ESCARGOT_LDFLAGS} -fsanitize=address)
ENDIF()

# -fno-sanitize-recover=undefined: abort on the first UB hit instead of
# printing-and-continuing, so each CI run/local repro points at exactly one
# finding instead of a wall of (possibly cascading) diagnostics.
option(ESCARGOT_UBSAN "Build with UndefinedBehaviorSanitizer" OFF)
IF (ESCARGOT_UBSAN)
    SET (ESCARGOT_CXXFLAGS ${ESCARGOT_CXXFLAGS} -fsanitize=undefined -fno-sanitize-recover=undefined)
    SET (ESCARGOT_LDFLAGS ${ESCARGOT_LDFLAGS} -fsanitize=undefined)
ENDIF()

# Code coverage test with gcovr and Codecov
option(ESCARGOT_COVERAGE "Build with gcov/Codecov instrumentation" OFF)
IF (ESCARGOT_COVERAGE)
    SET (ESCARGOT_CXXFLAGS ${ESCARGOT_CXXFLAGS} -O0 -fprofile-arcs -ftest-coverage)
    SET (ESCARGOT_LDFLAGS ${ESCARGOT_LDFLAGS} --coverage)
    SET (ESCARGOT_LIBRARIES ${ESCARGOT_LIBRARIES} gcov)
ENDIF()

# SOURCE FILES
FILE (GLOB_RECURSE ESCARGOT_SRC ${ESCARGOT_ROOT}/src/*.cpp)
FILE (GLOB YARR_SRC ${ESCARGOT_THIRD_PARTY_ROOT}/yarr/*.cpp)
FILE (GLOB DOUBLE_CONVERSION_SRC ${ESCARGOT_THIRD_PARTY_ROOT}/double_conversion/*.cc)
IF (ESCARGOT_V8_COMPAT)
    LIST(APPEND ESCARGOT_DEFINITIONS -DESCARGOT_V8_COMPAT)
    # Keep runtime-only operations out of the public embedding API.
    LIST(APPEND ESCARGOT_SRC ${ESCARGOT_ROOT}/compat/v8/V8Operations.cpp)
    # Cobalt includes a different copy of double-conversion. Keep Escargot's
    # implementation private so linking both does not merge their symbols.
    SET_PROPERTY (SOURCE ${DOUBLE_CONVERSION_SRC}
        ${ESCARGOT_ROOT}/src/parser/Lexer.cpp
        ${ESCARGOT_ROOT}/src/builtins/BuiltinNumber.cpp
        ${ESCARGOT_ROOT}/src/runtime/GlobalObject.cpp
        ${ESCARGOT_ROOT}/src/runtime/String.cpp
        ${ESCARGOT_ROOT}/src/runtime/Value.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS double_conversion=escargot_double_conversion)
ENDIF()
FILE (GLOB LZ4_SRC ${ESCARGOT_THIRD_PARTY_ROOT}/lz4/*.cpp)

# Compressed chunks stay inside CompressibleString; this does not change the
# script cache format or public API. Keep the bundled LZ4 codec as the default.
IF (ESCARGOT_STRING_COMPRESSION_ZSTD)
    IF (DEFINED ESCARGOT_COMPRESSIBLE_STRING AND NOT ESCARGOT_COMPRESSIBLE_STRING)
        MESSAGE(FATAL_ERROR "ESCARGOT_STRING_COMPRESSION_ZSTD requires compressible strings")
    ENDIF()
    FIND_PATH(ESCARGOT_ZSTD_INCLUDE_DIR zstd.h)
    FIND_LIBRARY(ESCARGOT_ZSTD_LIBRARY NAMES zstd)
    IF (NOT ESCARGOT_ZSTD_INCLUDE_DIR OR NOT ESCARGOT_ZSTD_LIBRARY)
        MESSAGE(FATAL_ERROR "ESCARGOT_STRING_COMPRESSION_ZSTD requires the libzstd headers and library")
    ENDIF()
    SET_PROPERTY(SOURCE ${ESCARGOT_ROOT}/src/runtime/CompressibleString.cpp
        APPEND PROPERTY COMPILE_DEFINITIONS ESCARGOT_STRING_COMPRESSION_ZSTD)
    SET_PROPERTY(SOURCE ${ESCARGOT_ROOT}/src/runtime/CompressibleString.cpp
        APPEND PROPERTY INCLUDE_DIRECTORIES ${ESCARGOT_ZSTD_INCLUDE_DIR})
    SET(ESCARGOT_LIBRARIES ${ESCARGOT_LIBRARIES} ${ESCARGOT_ZSTD_LIBRARY})
ENDIF()

FILE (GLOB XSUM_SRC ${ESCARGOT_THIRD_PARTY_ROOT}/xsum/*.cpp)

# Shell.cpp is executable entry point, always remove from core library source list
LIST (REMOVE_ITEM ESCARGOT_SRC ${ESCARGOT_ROOT}/src/shell/Shell.cpp)

# Always exclude N-API Shell source from the core engine files to prevent main() conflicts
LIST (REMOVE_ITEM ESCARGOT_SRC ${ESCARGOT_ROOT}/src/shell/NapiShell.cpp)

IF (ESCARGOT_BUILD_CCTEST)
    SET (BUILD_GMOCK OFF)
    SET (INSTALL_GTEST OFF)
    ADD_SUBDIRECTORY (third_party/googletest)
    # Scope thirdparty flags to just the googletest targets instead of
    # ADD_COMPILE_OPTIONS(), which is directory-scoped and would otherwise
    # leak into every ADD_SUBDIRECTORY() added afterward in this listfile
    # (GCutil, runtime_icu_binder, walrus) -- each of those already receives
    # ESCARGOT_THIRDPARTY_CFLAGS explicitly through its own *_CFLAGS variable.
    FOREACH (GTEST_TARGET gtest gtest_main)
        IF (TARGET ${GTEST_TARGET})
            TARGET_COMPILE_OPTIONS (${GTEST_TARGET} PRIVATE ${ESCARGOT_THIRDPARTY_CFLAGS})
        ENDIF()
    ENDFOREACH()
    FILE (GLOB CCTEST_SRC ${ESCARGOT_ROOT}/test/cctest/*.cpp)
ENDIF()

SET (ESCARGOT_SRC_LIST
    ${ESCARGOT_SRC}
    ${YARR_SRC}
    ${DOUBLE_CONVERSION_SRC}
    ${LZ4_SRC}
    ${XSUM_SRC}
)

SET (ESCARGOT_CORE_SRC_LIST
    ${ESCARGOT_SRC}
    ${YARR_SRC}
    ${DOUBLE_CONVERSION_SRC}
    ${LZ4_SRC}
    ${XSUM_SRC}
)

#######################################################
# GCUTIL
#######################################################


# Keep shared Escargot builds self-contained by default. Embedders that need
# GCutil across a shared-library boundary must opt in explicitly.
SET (GCUTIL_BUILD_SHARED_LIBS ${ESCARGOT_BUILD_GC_SHARED_LIBS})
SET (GCUTIL_CFLAGS ${ESCARGOT_THIRDPARTY_CFLAGS} ${PROFILER_FLAGS})
# Append, don't overwrite: a bare-metal port may have already pre-set this as
# a CACHE variable before add_subdirectory()ing this whole project (e.g.
# NuttX's -D_setjmp=setjmp/-D_longjmp=longjmp remap) -- ESCARGOT_CFLAGS_FROM_EXTERNAL
# (the toolchain/arch flags every other target here also gets) still needs to
# reach GCutil too, since it's compiled for the exact same target.
SET (GCUTIL_CFLAGS_FROM_EXTERNAL ${GCUTIL_CFLAGS_FROM_EXTERNAL} ${ESCARGOT_CFLAGS_FROM_EXTERNAL})

# If 64-bit pointer compression is enabled, we must pass it to GCutil
# so bdwgc reserves a thread-local 4-GiB cage. This condition must
# stay the negation of build/target.cmake's large-mode selection
# (LARGE OR (64BIT AND FORCE_LARGE)): checking only ESCARGOT_BUILD_64BIT_LARGE
# here left FORCE_LARGE builds (where LARGE stays OFF, e.g. linux/aarch64)
# with a full-64-bit core but a pointer-compressed bdwgc.
IF (NOT ESCARGOT_BUILD_64BIT_LARGE AND ESCARGOT_BUILD_64BIT AND NOT ESCARGOT_BUILD_64BIT_FORCE_LARGE)
    LIST (APPEND GCUTIL_CFLAGS_FROM_EXTERNAL "-DGC_USE_32BIT_IN_64BIT" "-DESCARGOT_USE_32BIT_IN_64BIT")
ENDIF()

IF (ESCARGOT_SMALL_CONFIG)
    SET (GCUTIL_CFLAGS ${GCUTIL_CFLAGS} -DSMALL_CONFIG)
ENDIF()
IF (ESCARGOT_THREADING)
    SET (GCUTIL_ENABLE_THREADING ON)
ENDIF()
IF (ESCARGOT_TLS_ACCESS_BY_ADDRESS)
    SET (GCUTIL_ENABLE_TLS_ACCESS_BY_ADDRESS ON)
ENDIF()
IF (ESCARGOT_TLS_ACCESS_BY_PTHREAD_KEY)
    SET (GCUTIL_ENABLE_TLS_ACCESS_BY_PTHREAD_KEY ON)
ENDIF()



# Bare-metal/RTOS ports set GCUTIL_NOSYS_BAREMETAL/GCUTIL_INITIAL_HEAP_SIZE/
# GCUTIL_CFLAGS_FROM_EXTERNAL as CACHE variables before add_subdirectory()ing
# this whole project (see samples/rtos/*/CMakeLists.txt) -- GCutil's own
# CMakeLists.txt picks its NOSYS source list/defines over the hosted ones
# when that option is ON, so one add_subdirectory() here covers both hosted
# and bare-metal builds. gc-lib's PUBLIC include dir propagates automatically
# via the TARGET_LINK_LIBRARIES() calls below, so no separate INCDIRS entry
# is needed for it.
# Safely pass naturally inherited external flags to GCutil sub-component
SET (GCUTIL_CFLAGS_FROM_EXTERNAL ${GCUTIL_CFLAGS_FROM_EXTERNAL} ${ESCARGOT_CFLAGS_FROM_EXTERNAL} ${ESCARGOT_THIRDPARTY_CFLAGS})
ADD_SUBDIRECTORY (third_party/GCutil)
IF (NOT ESCARGOT_BUILD_SHARED_LIBS OR GCUTIL_BUILD_SHARED_LIBS)
    SET (ESCARGOT_LIBRARIES ${ESCARGOT_LIBRARIES} gc-lib)
ENDIF()

#######################################################
# SIMDUTF
#######################################################
ADD_LIBRARY (libsimdutf STATIC
    ${ESCARGOT_THIRD_PARTY_ROOT}/simdutf/simdutf.cpp)
SET_TARGET_PROPERTIES(libsimdutf PROPERTIES POSITION_INDEPENDENT_CODE ON)
TARGET_INCLUDE_DIRECTORIES (libsimdutf PUBLIC ${ESCARGOT_THIRD_PARTY_ROOT}/simdutf)
IF (ESCARGOT_SMALL_CONFIG)
    SET (LIBSIMDUTF_CXXFLAGS
        ${ESCARGOT_CXXFLAGS}
        ${ESCARGOT_THIRDPARTY_CFLAGS}
        ${CXXFLAGS_FROM_ENV}
        # Force fallback-only single source implementation for small config to save binary space
        -DSIMDUTF_IMPLEMENTATION_ARM64=0
        -DSIMDUTF_IMPLEMENTATION_ICELAKE=0
        -DSIMDUTF_IMPLEMENTATION_HASWELL=0
        -DSIMDUTF_IMPLEMENTATION_WESTMERE=0
        -DSIMDUTF_IMPLEMENTATION_PPC64=0
        -DSIMDUTF_IMPLEMENTATION_RVV=0
        -DSIMDUTF_IMPLEMENTATION_LSX=0
        -DSIMDUTF_IMPLEMENTATION_LASX=0
        -DSIMDUTF_IMPLEMENTATION_FALLBACK=1
        )
ELSE()
    SET (LIBSIMDUTF_CXXFLAGS
        ${ESCARGOT_CXXFLAGS}
        ${ESCARGOT_THIRDPARTY_CFLAGS}
        ${CXXFLAGS_FROM_ENV}
        )
ENDIF()

IF (ESCARGOT_ARCH STREQUAL "x86" OR ESCARGOT_ARCH STREQUAL "x64")
    SET (LIBSIMDUTF_CXXFLAGS
        ${LIBSIMDUTF_CXXFLAGS}
        -DSIMDUTF_IMPLEMENTATION_ICELAKE=0
        -DSIMDUTF_IMPLEMENTATION_HASWELL=0
        )
ENDIF()

TARGET_COMPILE_OPTIONS (libsimdutf PRIVATE ${LIBSIMDUTF_CXXFLAGS} ${ESCARGOT_CONFIG_CXXFLAGS})

SET (ESCARGOT_LIBRARIES ${ESCARGOT_LIBRARIES} libsimdutf)

#######################################################
# LIBBF
#######################################################
ADD_LIBRARY (libbf STATIC
    ${ESCARGOT_THIRD_PARTY_ROOT}/libbf/libbf.c
    ${ESCARGOT_THIRD_PARTY_ROOT}/libbf/cutils.c)
SET_TARGET_PROPERTIES(libbf PROPERTIES POSITION_INDEPENDENT_CODE ON)
TARGET_INCLUDE_DIRECTORIES (libbf PUBLIC ${ESCARGOT_THIRD_PARTY_ROOT}/libbf)
SET (LIBBF_CFLAGS
	${ESCARGOT_THIRDPARTY_CFLAGS}
	${CFLAGS_FROM_ENV}
# ${ESCARGOT_CFLAGS_FROM_EXTERNAL} already included in ${CFLAGS_FROM_ENV}
    )

TARGET_COMPILE_OPTIONS (libbf PRIVATE ${LIBBF_CFLAGS} ${ESCARGOT_CONFIG_CXXFLAGS})

SET (ESCARGOT_LIBRARIES ${ESCARGOT_LIBRARIES} libbf)

#######################################################
# RUNTIME ICU BINDER
#######################################################
SET (RIB_BUILD_SHARED_LIBS ${ESCARGOT_BUILD_SHARED_LIBS})
SET (RIB_CFLAGS ${ESCARGOT_THIRDPARTY_CFLAGS})

# Safely inherit thirdparty compile options from parent escargot configuration
SET (RIB_CFLAGS_FROM_EXTERNAL ${ESCARGOT_CFLAGS_FROM_EXTERNAL} ${ESCARGOT_THIRDPARTY_CFLAGS})
# runtime_icu_binder unconditionally includes <dlfcn.h> (RuntimeICUBinder.cpp)
# to dlopen() the system ICU at runtime -- there is no ICU and no dlopen() on
# bare-metal/RTOS targets (newlib/nosys has no dlfcn.h at all), so this
# subdirectory must not even be configured/compiled for ESCARGOT_HOST=baremetal,
# not just left unlinked.
IF (NOT ESCARGOT_IS_BAREMETAL)
    # Safely pass naturally inherited external flags to ICU Binder sub-component
    SET (RIB_CFLAGS_FROM_EXTERNAL ${ESCARGOT_CFLAGS_FROM_EXTERNAL} ${ESCARGOT_THIRDPARTY_CFLAGS})
    ADD_SUBDIRECTORY (third_party/runtime_icu_binder)

    IF (ESCARGOT_LIBICU_SUPPORT_WITH_DLOPEN)
        SET (ESCARGOT_LIBRARIES ${ESCARGOT_LIBRARIES} runtime-icu-binder-static)
    ENDIF()
ENDIF()

#######################################################
# WebAssembly (walrus)
#######################################################
IF (ESCARGOT_WASM)
    SET (WALRUS_ARCH ${ESCARGOT_ARCH})

    SET (WALRUS_BUILD_SHARED_LIBS ON)
    SET (WALRUS_ENABLE_SHELL OFF)
    SET (WALRUS_BUILD_API_TESTS OFF)
    SET (WALRUS_WASI OFF) # WASI should be OFF
    # Wasm GC support is still under development and would add another gc-lib.
    SET (WALRUS_GC OFF)

    SET (WALRUS_CXXFLAGS_FROM_EXTERNAL ${ESCARGOT_THIRDPARTY_CFLAGS} ${ESCARGOT_CXXFLAGS_FROM_EXTERNAL})
    SET (WALRUS_LDFLAGS_FROM_EXTERNAL ${ESCARGOT_LDFLAGS_FROM_EXTERNAL})

    ADD_SUBDIRECTORY (third_party/walrus)
    SET (ESCARGOT_LIBRARIES ${ESCARGOT_LIBRARIES} walrus)
ENDIF()

IF (NOT PYTHON_EXECUTABLE)
    IF (CMAKE_VERSION VERSION_LESS "3.12")
        FIND_PACKAGE (PythonInterp 3 REQUIRED)
    ELSE()
        FIND_PACKAGE (Python3 COMPONENTS Interpreter REQUIRED)
        SET (PYTHON_EXECUTABLE ${Python3_EXECUTABLE})
    ENDIF()
ENDIF()

SET (UNICODE_PROPERTY_TABLES_HEADER ${CMAKE_BINARY_DIR}/escargot_generated/yarr/UnicodePatternTables.h)
SET (SIMPLE_CASE_FOLDING_HEADER ${CMAKE_BINARY_DIR}/escargot_generated/yarr/SimpleCaseFoldingTable.h)

ADD_CUSTOM_COMMAND(
    OUTPUT ${UNICODE_PROPERTY_TABLES_HEADER}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/escargot_generated/yarr/
    COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/code_generators/generateYarrUnicodePropertyTables.py ${PROJECT_SOURCE_DIR}/tools/unicode_data ${UNICODE_PROPERTY_TABLES_HEADER}
    DEPENDS
        ${PROJECT_SOURCE_DIR}/tools/code_generators/generateYarrUnicodePropertyTables.py
        ${PROJECT_SOURCE_DIR}/tools/unicode_data/emoji-sequences.txt
        ${PROJECT_SOURCE_DIR}/tools/unicode_data/emoji-zwj-sequences.txt
    COMMENT "Generating UnicodePatternTables.h"
)

ADD_CUSTOM_COMMAND(
    OUTPUT ${SIMPLE_CASE_FOLDING_HEADER}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/escargot_generated/yarr/
    COMMAND ${PYTHON_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/code_generators/generateSimpleCaseFoldingTable.py ${PROJECT_SOURCE_DIR}/tools/unicode_data ${SIMPLE_CASE_FOLDING_HEADER}
    DEPENDS
        ${PROJECT_SOURCE_DIR}/tools/code_generators/generateSimpleCaseFoldingTable.py
        ${PROJECT_SOURCE_DIR}/tools/unicode_data/CaseFolding.txt
        ${UNICODE_PROPERTY_TABLES_HEADER}
    COMMENT "Generating SimpleCaseFoldingTable.h"
)

SET (ESCARGOT_GENERATED_HEADERS
    ${UNICODE_PROPERTY_TABLES_HEADER}
    ${SIMPLE_CASE_FOLDING_HEADER}
)

SET_SOURCE_FILES_PROPERTIES(${ESCARGOT_GENERATED_HEADERS} PROPERTIES GENERATED TRUE)

ADD_CUSTOM_TARGET(
    generate_escargot_headers ALL
    DEPENDS ${ESCARGOT_GENERATED_HEADERS}
)

SET (ESCARGOT_SRC_LIST
    ${ESCARGOT_SRC_LIST}
    ${ESCARGOT_GENERATED_HEADERS}
)


SET (ESCARGOT_INCDIRS
    ${ESCARGOT_INCDIRS}
    ${CMAKE_BINARY_DIR}/escargot_generated/yarr/
)

# BUILD
# 1. Always build the core library target (libescargot)
IF(ESCARGOT_BUILD_SHARED_LIBS)
    ADD_LIBRARY (${ESCARGOT_TARGET} SHARED ${ESCARGOT_SRC_LIST})
    TARGET_COMPILE_OPTIONS (${ESCARGOT_TARGET} PRIVATE ${ESCARGOT_CXXFLAGS_SHAREDLIB})
    IF (ESCARGOT_HOST STREQUAL "android")
        TARGET_LINK_LIBRARIES (${ESCARGOT_TARGET} PRIVATE -shared)
    ENDIF()
ELSE()
    ADD_LIBRARY (${ESCARGOT_TARGET} STATIC ${ESCARGOT_SRC_LIST})
    TARGET_COMPILE_OPTIONS (${ESCARGOT_TARGET} PRIVATE ${ESCARGOT_CXXFLAGS_STATICLIB})
ENDIF()

TARGET_LINK_LIBRARIES (${ESCARGOT_TARGET} PUBLIC ${ESCARGOT_LIBRARIES} ${ESCARGOT_LDFLAGS} ${ESCARGOT_CONFIG_LDFLAGS} ${LDFLAGS_FROM_ENV})
IF (ESCARGOT_BUILD_SHARED_LIBS AND NOT GCUTIL_BUILD_SHARED_LIBS)
    # Embed one private collector; consumers must not link another static copy.
    TARGET_LINK_LIBRARIES (${ESCARGOT_TARGET} PRIVATE gc-lib)
ENDIF()
TARGET_INCLUDE_DIRECTORIES (${ESCARGOT_TARGET} PRIVATE ${ESCARGOT_INCDIRS})
TARGET_INCLUDE_DIRECTORIES (${ESCARGOT_TARGET} PUBLIC ${ESCARGOT_ROOT}/src/api)
TARGET_COMPILE_DEFINITIONS (${ESCARGOT_TARGET} PRIVATE ${ESCARGOT_DEFINITIONS} ${ESCARGOT_CONFIG_DEFINITIONS})
TARGET_COMPILE_OPTIONS (${ESCARGOT_TARGET} PRIVATE ${ESCARGOT_CONFIG_CXXFLAGS} ${ESCARGOT_CXXFLAGS} ${CXXFLAGS_FROM_ENV})

# Check the actual target mode: GCC toolchains may default to either ARM or
# Thumb, and external flags can override that default. Keep check-only flags
# local and repeat the probe when an existing build changes its target flags.
SET (_thumb_dispatch_default OFF)
IF (CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND ESCARGOT_ARCH STREQUAL "arm" AND
    NOT CMAKE_VERSION VERSION_LESS 3.4)
    FUNCTION (_escargot_check_thumb_dispatch)
        INCLUDE (CheckCXXSourceCompiles)
        SET (_thumb_dispatch_flags ${ESCARGOT_CXXFLAGS} ${CXXFLAGS_FROM_ENV})
        STRING (REPLACE ";" " " CMAKE_REQUIRED_FLAGS "${_thumb_dispatch_flags}")
        SET (CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
        IF (CMAKE_BUILD_TYPE)
            SET (CMAKE_TRY_COMPILE_CONFIGURATION "${CMAKE_BUILD_TYPE}")
        ENDIF()
        UNSET (ESCARGOT_TARGETS_THUMB2 CACHE)
        CHECK_CXX_SOURCE_COMPILES("
            #if !defined(__thumb2__) || !defined(__ELF__) || !defined(__ARMEL__)
            #error Unsupported dispatch target
            #endif
            int main() { return 0; }
        " ESCARGOT_TARGETS_THUMB2)
        SET (_thumb_dispatch_default ${ESCARGOT_TARGETS_THUMB2} PARENT_SCOPE)
    ENDFUNCTION()
    _escargot_check_thumb_dispatch()
ENDIF()
option(ESCARGOT_ARM32_THUMB_DISPATCH "Optimize GCC Thumb-2 interpreter dispatch (interpreter compiled without LTO)" ${_thumb_dispatch_default})
IF (ESCARGOT_ARM32_THUMB_DISPATCH)
    IF (NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR NOT ESCARGOT_ARCH STREQUAL "arm")
        MESSAGE(FATAL_ERROR "ESCARGOT_ARM32_THUMB_DISPATCH requires GCC targeting ARM32 Thumb-2")
    ENDIF()
    IF (CMAKE_VERSION VERSION_LESS 3.4 OR NOT CMAKE_OBJDUMP OR NOT CMAKE_OBJCOPY)
        MESSAGE(FATAL_ERROR "ESCARGOT_ARM32_THUMB_DISPATCH requires CMake 3.4+, objdump and objcopy")
    ENDIF()
    SET (_thumb_dispatch_source "${ESCARGOT_ROOT}/src/interpreter/ByteCodeInterpreter.cpp")
    SET (_thumb_dispatch_launcher "${ESCARGOT_ROOT}/tools/optimize-arm32-dispatch.py")
    # Keep dispatch tails duplicated after combining PC updates with opcode
    # loads. GCC's default limit can leave a single shared indirect branch.
    SET_PROPERTY (SOURCE ${_thumb_dispatch_source} APPEND_STRING PROPERTY COMPILE_FLAGS
        " --param=max-goto-duplication-insns=10")
    GET_TARGET_PROPERTY (_thumb_dispatch_existing_launcher ${ESCARGOT_TARGET} CXX_COMPILER_LAUNCHER)
    IF (NOT _thumb_dispatch_existing_launcher)
        SET (_thumb_dispatch_existing_launcher "")
    ENDIF()
    # The launcher rewrites only ByteCodeInterpreter.cpp, after GCC emits its
    # final assembly. It disables LTO for that file; other files retain their
    # normal compiler options and may participate in LTO at the final link.
    # The source checks Thumb-2/ELF/endianness, and the launcher rejects any
    # instruction pattern it cannot verify. Preserve an existing launcher.
    SET_PROPERTY (TARGET ${ESCARGOT_TARGET} PROPERTY CXX_COMPILER_LAUNCHER
        ${PYTHON_EXECUTABLE} ${_thumb_dispatch_launcher}
        --source ${_thumb_dispatch_source} --objdump ${CMAKE_OBJDUMP} --objcopy ${CMAKE_OBJCOPY}
        -- ${_thumb_dispatch_existing_launcher})
    SET_PROPERTY (SOURCE ${_thumb_dispatch_source} APPEND PROPERTY OBJECT_DEPENDS ${_thumb_dispatch_launcher})
ENDIF()

IF (ESCARGOT_BUILD_64BIT AND NOT ESCARGOT_BUILD_64BIT_LARGE AND
    NOT ESCARGOT_BUILD_64BIT_FORCE_LARGE AND ESCARGOT_HAS_CAGE_REGISTER_FLAG)
    SET_SOURCE_FILES_PROPERTIES (${ESCARGOT_ROOT}/src/interpreter/ByteCodeInterpreter.cpp
        PROPERTIES COMPILE_FLAGS "${ESCARGOT_CAGE_REGISTER_FLAG} -DESCARGOT_INTERPRETER_CAGE_REGISTER")
    # Final LTO code generation must also reserve the cage register. Propagate
    # the option to the link step of static-library consumers as well.
    TARGET_LINK_LIBRARIES (${ESCARGOT_TARGET} PUBLIC ${ESCARGOT_CAGE_REGISTER_FLAG})
ENDIF()

# 2. Build the Escargot shell if enabled
IF(ESCARGOT_ENABLE_SHELL)
    ADD_EXECUTABLE (escargot_shell ${ESCARGOT_ROOT}/src/shell/Shell.cpp)
    # CMake defaults executables to a .app bundle on iOS/tvOS/watchOS (the
    # escargot_shell binary itself ends up at out/.../escargot.app/escargot
    # instead of out/.../escargot otherwise) -- this is a plain CLI tool run
    # via `xcrun simctl spawn`, not an app users launch from a home screen,
    # so keep it a bare executable at the plain path CI/tooling expect.
    # Same for the iphoneos (device) SDK: the shell is a compile/link check
    # and an embedding example there, not something shipped to a home
    # screen -- an app that actually embeds Escargot on device builds its
    # own bundle around libescargot, it doesn't ship this target.
    SET_TARGET_PROPERTIES(escargot_shell PROPERTIES MACOSX_BUNDLE OFF)
    # Avoid output name clash with Android library directory 'escargot'
    IF (NOT ESCARGOT_HOST STREQUAL "android")
        SET_TARGET_PROPERTIES(escargot_shell PROPERTIES OUTPUT_NAME ${ESCARGOT_TARGET})
    ELSE()
        SET_TARGET_PROPERTIES(escargot_shell PROPERTIES OUTPUT_NAME "escargot_shell_exe")
    ENDIF()
    
    TARGET_LINK_LIBRARIES (escargot_shell PRIVATE ${ESCARGOT_TARGET})
    TARGET_COMPILE_OPTIONS (escargot_shell PRIVATE ${ESCARGOT_CXXFLAGS_SHELL} ${ESCARGOT_CONFIG_CXXFLAGS} ${ESCARGOT_CXXFLAGS} ${CXXFLAGS_FROM_ENV})
    TARGET_INCLUDE_DIRECTORIES (escargot_shell PRIVATE ${ESCARGOT_INCDIRS})
    TARGET_COMPILE_DEFINITIONS (escargot_shell PRIVATE ${ESCARGOT_DEFINITIONS} ${ESCARGOT_CONFIG_DEFINITIONS})
    IF (ESCARGOT_TEST AND NOT WIN32)
        # Test-shell GC diagnostics need headers even when the collector is
        # linked privately into a shared libescargot.
        TARGET_INCLUDE_DIRECTORIES (escargot_shell PRIVATE ${ESCARGOT_THIRD_PARTY_ROOT}/GCutil/include)
    ENDIF()
ENDIF()

# 3. Build the C++ tests if enabled
IF(ESCARGOT_BUILD_CCTEST)
    IF (CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ESCARGOT_NAPI)
        # The driver has no Escargot dependency: dlclose must remove the
        # embedding DSO and its private or separately linked engine for real.
        # Ordinary C++ tests may link non-PIC static dependencies, so build
        # this embedding DSO only when the unload test is explicitly requested.
        ADD_LIBRARY (escargot_unload_test_runtime MODULE EXCLUDE_FROM_ALL ${ESCARGOT_ROOT}/test/shared_library_unload/runtime.cpp)
        TARGET_LINK_LIBRARIES (escargot_unload_test_runtime PRIVATE ${ESCARGOT_TARGET})
        TARGET_COMPILE_OPTIONS (escargot_unload_test_runtime PRIVATE ${ESCARGOT_CONFIG_CXXFLAGS} ${ESCARGOT_CXXFLAGS} ${CXXFLAGS_FROM_ENV})
        TARGET_COMPILE_DEFINITIONS (escargot_unload_test_runtime PRIVATE ${ESCARGOT_DEFINITIONS} ${ESCARGOT_CONFIG_DEFINITIONS})
        ADD_EXECUTABLE (shared_library_unload_test EXCLUDE_FROM_ALL ${ESCARGOT_ROOT}/test/shared_library_unload/driver.cpp)
        TARGET_LINK_LIBRARIES (shared_library_unload_test PRIVATE ${CMAKE_DL_LIBS} pthread)
        SET_TARGET_PROPERTIES (shared_library_unload_test PROPERTIES CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON)
        ADD_DEPENDENCIES (shared_library_unload_test escargot_unload_test_runtime)
    ENDIF()
    ADD_EXECUTABLE (${ESCARGOT_CCTEST_TARGET} ${CCTEST_SRC})

    TARGET_LINK_LIBRARIES (${ESCARGOT_CCTEST_TARGET} PRIVATE ${ESCARGOT_TARGET} gtest gtest_main)
    TARGET_INCLUDE_DIRECTORIES (${ESCARGOT_CCTEST_TARGET} PRIVATE ${ESCARGOT_INCDIRS})
    IF (ESCARGOT_BUILD_SHARED_LIBS AND NOT GCUTIL_BUILD_SHARED_LIBS)
        # Tests call the collector embedded in the shared engine directly.
        # Import its headers without linking a second copy into the host.
        TARGET_INCLUDE_DIRECTORIES (${ESCARGOT_CCTEST_TARGET} PRIVATE
            $<TARGET_PROPERTY:gc-lib,INTERFACE_INCLUDE_DIRECTORIES>)
    ENDIF()
    TARGET_COMPILE_DEFINITIONS (${ESCARGOT_CCTEST_TARGET} PRIVATE ${ESCARGOT_DEFINITIONS} ${ESCARGOT_CONFIG_DEFINITIONS})
    TARGET_COMPILE_OPTIONS (${ESCARGOT_CCTEST_TARGET} PRIVATE ${ESCARGOT_CONFIG_CXXFLAGS} ${ESCARGOT_CXXFLAGS} ${CXXFLAGS_FROM_ENV})

    IF (ESCARGOT_NAPI)
        # build real Node-API TCs (vendored under test/napi-tc) into .so files the
        # cctest binary dlopen()s directly. Add the TC's source file(s), relative
        # to test/js-native-api/, here as more TCs get supported; join multiple
        # sources for one addon with `|` (see 7_factory_wrap). The .so is named
        # after the FIRST source's stem (matching its binding.gyp target_name),
        # not necessarily its containing directory.
        SET (NAPI_TEST_ADDON_DIR ${CMAKE_BINARY_DIR}/napi_test_addons)
        SET (NAPI_TEST_TC_ENTRIES
            2_function_arguments/2_function_arguments.c
            3_callbacks/3_callbacks.c
            4_object_factory/4_object_factory.c
            5_function_factory/5_function_factory.c
            6_object_wrap/myobject.cc
            7_factory_wrap/7_factory_wrap.cc|7_factory_wrap/myobject.cc
            test_handle_scope/test_handle_scope.c
            # --- test/cctest/napi_harness (NapiSuite.*) additions below ---
            test_number/test_number.c|test_number/test_null.c
            test_string/test_string.c|test_string/test_null.c
            test_object/test_exceptions.c
            test_array/test_array.c
            test_conversions/test_conversions.c|test_conversions/test_null.c
            test_properties/test_properties.c
            test_constructor/test_constructor.c|test_constructor/test_null.c
            test_symbol/test_symbol.c
            test_bigint/test_bigint.c
            test_error/test_error.c
            test_exception/test_exception.c
            test_typedarray/test_typedarray.c
            test_typedarray/test_typedarray_sharedarraybuffer.c
            test_date/test_date.c
            test_new_target/test_new_target.c
            test_reference/test_reference.c
            # test_reference/binding.gyp and test_finalizer/binding.gyp each
            # independently declare a target_name "test_finalizer" backed by
            # a *different* source file; disambiguate the one from
            # test_reference/ with an explicit output name (see the `=`
            # override support in the loop below) so it doesn't collide with
            # test_finalizer/test_finalizer.c's own entry name.
            test_reference/test_finalizer.c=test_reference_test_finalizer
            test_promise/test_promise.c
            test_function/test_function.c
            test_instance_data/test_instance_data.c
            8_passing_wrapped/8_passing_wrapped.cc|8_passing_wrapped/myobject.cc
            # A second, independently-built copy of 7_factory_wrap's own addon
            # (identical source, different output .so) - NapiSuite.FactoryWrap
            # (testnapi_suite.cpp) dlopen()s *this* one instead of the same
            # .so Napi.FactoryWrap (testnapi.cpp) uses, so the two suites don't
            # share that addon's static `finalizeCount`/`instanceCount`
            # counters (see the NapiSuite report's cross-suite isolation note -
            # neither suite ever dlclose()s, and test.js's own
            # `assert.strictEqual(test.finalizeCount, 0)` at the top requires
            # a fresh-from-zero counter every run).
            7_factory_wrap/7_factory_wrap.cc|7_factory_wrap/myobject.cc=7_factory_wrap_napisuite
            # These four now compile (node_api_create_object_with_properties/
            # node_api_set_prototype/node_api_post_finalizer/
            # node_api_is_sharedarraybuffer are declared - see the
            # node_api_is_sharedarraybuffer are declared in Node.js's own
            # src/js_native_api.h (fetched via the test/napi-tc submodule's
            # sparse checkout, not the standalone node-api-headers package
            # which lags behind) - and implemented
            # in src/napi/NapiExtras.cpp). test_general/testEnvCleanup.js and
            # test_finalizer/test_fatal_finalize.js are now wired into
            # NapiSuite.* TESTs (test/cctest/testnapi_suite.cpp) - both are
            # child_process.spawnSync-based self-respawn tests, supported via
            # the harness's single-test CLI mode (--napi-run, same file).
            # test_general/test.js and test_finalizer/test.js themselves (as
            # opposed to the specific files above) still aren't wired in
            # (worker_threads-style respawn, which this harness has no shim
            # for); test_object/test.js and test_dataview/test.js are simply
            # not yet ported. Listed here only to keep them compiling as
            # further evidence the addon-level gap is closed.
            test_object/test_object.c
            test_general/test_general.c
            test_dataview/test_dataview.c
            test_finalizer/test_finalizer.c
            # Now ported to real test.js under NapiSuite.* (test/cctest/
            # testnapi_suite.cpp): test_dataview/test.js (above),
            # test_sharedarraybuffer/test.js (needs node_api_create_
            # sharedarraybuffer, implemented in src/napi/NapiExtras.cpp and
            # declared in Node.js's own src/js_native_api.h), and
            # test_reference_double_free/test.js (standard wrap/remove_wrap
            # double-free regression, no new API needed).
            test_sharedarraybuffer/test_sharedarraybuffer.c
            test_reference_double_free/test_reference_double_free.c
        )
        # Tier 1 & 2 node-api/ addons (real test.js under NapiSuite.NodeApi*).
        # Same entry grammar as NAPI_TEST_TC_ENTRIES, but sources resolve
        # under test/napi-tc/test/node-api/ instead of js-native-api/. Many
        # node-api addons name their single source binding.c/binding.cc, so
        # the =explicitName override (derived name would collide as "binding")
        # is used heavily here; test_general/test_exception also exist under
        # js-native-api/, so their node-api builds get a node_api_ prefix to
        # avoid the shared SO_PATH compile-def macro colliding.
        SET (NAPI_TEST_TC_ENTRIES_NODE_API
            test_uv_loop/test_uv_loop.cc
            # Tier 1 (no worker_threads/async_hooks/child_process deps)
            test_env_teardown_gc/binding.c=test_env_teardown_gc
            test_fatal_exception/test_fatal_exception.c
            test_init_order/test_init_order.cc
            test_make_callback/binding.c=test_make_callback
            test_make_callback_recurse/binding.c=test_make_callback_recurse
            test_callback_scope/binding.c=test_callback_scope
            # test_buffer deferred: this vendored copy's test_buffer.c calls the
            # non-standard node_api_create_external_sharedarraybuffer and the
            # test.js uses the global Buffer (not provided by this harness).
            test_threadsafe_function_abort/binding.cc=test_threadsafe_function_abort
            # Tier 2 (child_process self-respawn via the harness --napi-run shim)
            test_async/test_async.c
            test_cleanup_hook/binding.c=test_cleanup_hook
            test_fatal/test_fatal.c
            test_threadsafe_function/binding.c=test_threadsafe_function
            test_threadsafe_function_shutdown/binding.cc=test_threadsafe_function_shutdown
        )
        SET (NAPI_TEST_ADDON_SOS)
        # process one entries list, resolving each source relative to
        # test/napi-tc/test/${_subdir}/ (js-native-api or node-api).
        MACRO (BUILD_NAPI_TEST_ADDONS _subdir)
        FOREACH (NAPI_TEST_TC_ENTRY ${ARGN})
            # optional `=explicitName` suffix to override the derived output
            # name, for the rare case where two addons in different test
            # directories legitimately share a binding.gyp target_name (and
            # would otherwise produce the same .so path/compile-def macro)
            STRING (REPLACE "=" ";" NAPI_TEST_TC_ENTRY_PARTS ${NAPI_TEST_TC_ENTRY})
            LIST (LENGTH NAPI_TEST_TC_ENTRY_PARTS NAPI_TEST_TC_ENTRY_NPARTS)
            LIST (GET NAPI_TEST_TC_ENTRY_PARTS 0 NAPI_TEST_TC_ENTRY_SRCPART)

            STRING (REPLACE "|" ";" NAPI_TEST_TC_SRC_RELS ${NAPI_TEST_TC_ENTRY_SRCPART})
            SET (NAPI_TEST_TC_SRCS)
            FOREACH (NAPI_TEST_TC_SRC_REL ${NAPI_TEST_TC_SRC_RELS})
                LIST (APPEND NAPI_TEST_TC_SRCS ${ESCARGOT_ROOT}/test/napi-tc/test/${_subdir}/${NAPI_TEST_TC_SRC_REL})
            ENDFOREACH()

            LIST (GET NAPI_TEST_TC_SRC_RELS 0 NAPI_TEST_TC_FIRST_SRC_REL)
            IF (NAPI_TEST_TC_ENTRY_NPARTS GREATER 1)
                LIST (GET NAPI_TEST_TC_ENTRY_PARTS 1 NAPI_TEST_TC_NAME)
            ELSE()
                GET_FILENAME_COMPONENT (NAPI_TEST_TC_NAME ${NAPI_TEST_TC_FIRST_SRC_REL} NAME_WE)
            ENDIF()
            GET_FILENAME_COMPONENT (NAPI_TEST_TC_EXT ${NAPI_TEST_TC_FIRST_SRC_REL} EXT)
            SET (NAPI_TEST_TC_SO ${NAPI_TEST_ADDON_DIR}/${NAPI_TEST_TC_NAME}.so)

            IF (NAPI_TEST_TC_EXT STREQUAL ".c")
                SET (NAPI_TEST_TC_COMPILER ${CMAKE_C_COMPILER})
            ELSE()
                SET (NAPI_TEST_TC_COMPILER ${CMAKE_CXX_COMPILER})
            ENDIF()

            ADD_CUSTOM_COMMAND (
                OUTPUT ${NAPI_TEST_TC_SO}
                COMMAND ${CMAKE_COMMAND} -E make_directory ${NAPI_TEST_ADDON_DIR}
                COMMAND ${NAPI_TEST_TC_COMPILER} -shared -fPIC -DNAPI_VERSION=10 -DNAPI_EXPERIMENTAL -DNODE_API_EXPERIMENTAL_NOGC_ENV_OPT_OUT -I${ESCARGOT_ROOT}/test/napi-tc/src ${NAPI_TEST_TC_SRCS} -o ${NAPI_TEST_TC_SO}
                DEPENDS ${NAPI_TEST_TC_SRCS}
                COMMENT "Building napi test addon ${NAPI_TEST_TC_NAME}.so"
            )
            LIST (APPEND NAPI_TEST_ADDON_SOS ${NAPI_TEST_TC_SO})

            STRING (TOUPPER ${NAPI_TEST_TC_NAME} NAPI_TEST_TC_NAME_UPPER)
            TARGET_COMPILE_DEFINITIONS (${ESCARGOT_CCTEST_TARGET} PRIVATE NAPI_${NAPI_TEST_TC_NAME_UPPER}_SO_PATH="${NAPI_TEST_TC_SO}")
        ENDFOREACH()
        ENDMACRO()
        BUILD_NAPI_TEST_ADDONS (js-native-api ${NAPI_TEST_TC_ENTRIES})
        BUILD_NAPI_TEST_ADDONS (node-api ${NAPI_TEST_TC_ENTRIES_NODE_API})

        # Custom (non-upstream) test addons live in the main repo tree under
        # test/cctest/napi_custom_addons/, NOT in the test/napi-tc submodule
        # (which is a sparse checkout of nodejs/node and gets re-cloned in CI).
        # Build them the same way as the macro above, just from a different
        # source root.
        SET (NAPI_CUSTOM_ADDON_DIR ${ESCARGOT_ROOT}/test/cctest/napi_custom_addons)
        SET (NAPI_CUSTOM_SYMBOL_VERIFY_SO ${NAPI_TEST_ADDON_DIR}/test_symbol_verify.so)
        SET (NAPI_CUSTOM_SYMBOL_VERIFY_SRC ${NAPI_CUSTOM_ADDON_DIR}/test_symbol_verify/test_symbol_verify.c)
        ADD_CUSTOM_COMMAND (
            OUTPUT ${NAPI_CUSTOM_SYMBOL_VERIFY_SO}
            COMMAND ${CMAKE_COMMAND} -E make_directory ${NAPI_TEST_ADDON_DIR}
            COMMAND ${CMAKE_C_COMPILER} -shared -fPIC -DNAPI_VERSION=10 -DNAPI_EXPERIMENTAL -DNODE_API_EXPERIMENTAL_NOGC_ENV_OPT_OUT -I${ESCARGOT_ROOT}/test/napi-tc/src -I${ESCARGOT_ROOT}/test/napi-tc/test/js-native-api ${NAPI_CUSTOM_SYMBOL_VERIFY_SRC} -o ${NAPI_CUSTOM_SYMBOL_VERIFY_SO}
            DEPENDS ${NAPI_CUSTOM_SYMBOL_VERIFY_SRC}
            COMMENT "Building napi custom test addon test_symbol_verify.so"
        )
        LIST (APPEND NAPI_TEST_ADDON_SOS ${NAPI_CUSTOM_SYMBOL_VERIFY_SO})
        TARGET_COMPILE_DEFINITIONS (${ESCARGOT_CCTEST_TARGET} PRIVATE NAPI_TEST_SYMBOL_VERIFY_SO_PATH="${NAPI_CUSTOM_SYMBOL_VERIFY_SO}")

        ADD_CUSTOM_TARGET (napi_test_addons ALL DEPENDS ${NAPI_TEST_ADDON_SOS})
        ADD_DEPENDENCIES (${ESCARGOT_CCTEST_TARGET} napi_test_addons)

        # test/cctest/testnapi_suite.cpp (NapiSuite.*): the JS compatibility
        # harness (require()/assert/common shims) and the base directory the
        # real Node js-native-api test.js files live under, so the suite can
        # resolve `test_number` -> `<dir>/test_number/test.js` etc. at runtime
        # without hardcoding the repo layout into the .cpp itself.
        TARGET_COMPILE_DEFINITIONS (${ESCARGOT_CCTEST_TARGET} PRIVATE NAPI_HARNESS_JS_PATH="${ESCARGOT_ROOT}/test/cctest/napi_harness/harness.js")
        TARGET_COMPILE_DEFINITIONS (${ESCARGOT_CCTEST_TARGET} PRIVATE NAPI_TC_JS_DIR="${ESCARGOT_ROOT}/test/napi-tc/test/js-native-api")
        TARGET_COMPILE_DEFINITIONS (${ESCARGOT_CCTEST_TARGET} PRIVATE NAPI_TC_NODE_API_JS_DIR="${ESCARGOT_ROOT}/test/napi-tc/test/node-api")
        TARGET_COMPILE_DEFINITIONS (${ESCARGOT_CCTEST_TARGET} PRIVATE NAPI_CUSTOM_ADDON_JS_DIR="${ESCARGOT_ROOT}/test/cctest/napi_custom_addons")
    ENDIF()
ENDIF()

# N-API Shell Target (Built in shared_lib mode to link dynamically against the engine for LGPL compliance)
IF (ESCARGOT_NAPI AND ESCARGOT_BUILD_SHARED_LIBS)
    SET (NAPI_SHELL_TARGET escargot-napi)
    ADD_EXECUTABLE (${NAPI_SHELL_TARGET} ${ESCARGOT_ROOT}/src/shell/NapiShell.cpp)

    # Link dynamically against the compiled libescargot.so
    TARGET_LINK_LIBRARIES (${NAPI_SHELL_TARGET} PRIVATE ${ESCARGOT_TARGET} ${LDFLAGS_FROM_ENV})
    TARGET_INCLUDE_DIRECTORIES (${NAPI_SHELL_TARGET} PRIVATE ${ESCARGOT_ROOT}/test/napi-tc/src ${ESCARGOT_ROOT}/src)
    TARGET_COMPILE_OPTIONS (${NAPI_SHELL_TARGET} PRIVATE ${ESCARGOT_CONFIG_CXXFLAGS} ${ESCARGOT_CXXFLAGS} ${CXXFLAGS_FROM_ENV})
ENDIF()
