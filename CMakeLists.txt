# -*- mode:cmake -*-
cmake_minimum_required(VERSION 3.20 FATAL_ERROR)

project(UHDM VERSION 2.4)

# Detect build type, fallback to release and throw a warning if use didn't
# specify any
if(NOT CMAKE_BUILD_TYPE)
  message(WARNING "Build type not set, falling back to Release mode.
 To specify build type use:
 -DCMAKE_BUILD_TYPE=<mode> where <mode> is Debug or Release.")
  set(CMAKE_BUILD_TYPE
      "Release"
      CACHE STRING "Choose the type of build, options are: Debug Release."
            FORCE)
endif(NOT CMAKE_BUILD_TYPE)

option(
  WITH_LIBCXX
  "Building with clang++ and libc++(in Linux). To enable with: -DWITH_LIBCXX=On"
  OFF)
option(UHDM_BUILD_TESTS "Enable testing." ON)
option(UHDM_USE_HOST_GTEST "Use gtest from host system, not third_party/"
                           OFF)
option(UHDM_USE_HOST_CAPNP "Use capnproto from host system, not third_party/"
                           OFF)
option(UHDM_SYMBOLID_DEBUG_ENABLED "Enable SymbolId debugging" OFF)

include(GNUInstallDirs)

# NOTE: Policy changes has to happen before adding any subprojects
cmake_policy(SET CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(UHDM_WITH_PYTHON)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

# On macOS FindPython3 searches the Python FRAMEWORKS before PATH by default,
# so a pyenv / Homebrew python3 on PATH lost to /Library/Frameworks/Python
# (chipsalliance/Surelog#4036).  Prefer PATH; -DPython3_EXECUTABLE=... still
# overrides everything.
if(NOT DEFINED Python3_FIND_FRAMEWORK)
  set(Python3_FIND_FRAMEWORK LAST)
endif()
set(Python3_FIND_VIRTUALENV FIRST)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
message(STATUS "Python3_EXECUTABLE = ${Python3_EXECUTABLE}")

execute_process(
  COMMAND ${Python3_EXECUTABLE} -c "import orderedmultidict"
  RESULT_VARIABLE EXIT_CODE
  OUTPUT_QUIET)
if (NOT ${EXIT_CODE} EQUAL 0)
  message(FATAL_ERROR
    "The \"orderedmultidict\" Python3 package is not installed for "
    "${Python3_EXECUTABLE}. "
    "To install use following command: \"${Python3_EXECUTABLE} -m pip install orderedmultidict\". "
    "If that is not the python you meant, pass -DPython3_EXECUTABLE=<path to python3>.")
endif()

if (WIN32)
  add_compile_definitions(WIN32_LEAN_AND_MEAN)
  add_compile_definitions(KJ_MSVC_TRADITIONAL_CPP=1)
endif()

if(UHDM_USE_HOST_CAPNP)
  find_package(CapnProto)
else()
  set(BUILD_TESTING OFF CACHE BOOL "Don't build capnproto tests")
  set(WITH_FIBERS "OFF" CACHE STRING "Whether or not to build libkj-async with fibers")
  add_subdirectory(third_party/capnproto EXCLUDE_FROM_ALL)
  set(CAPNP_DIR ${CMAKE_CURRENT_BINARY_DIR}/third_party/capnproto/c++/src/capnp CACHE PATH "Location of capnp installation" FORCE)
  set(CAPNP_EXECUTABLE ${CAPNP_DIR}/capnp CACHE FILEPATH "Location of capnp executable" FORCE)
  set(CAPNPC_CXX_EXECUTABLE ${CAPNP_DIR}/capnpc-c++ CACHE FILEPATH "Location of capnp-c++ executable" FORCE)
endif()

# NOTE: Set the global output directories after the subprojects have had their go at it
if(${CMAKE_SYSTEM_NAME} MATCHES "Windows")
  # Force all .lib and .dll into bin for windows
  set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/lib)
  set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/bin)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/bin)
else()
  set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/lib)
  set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/lib)
  set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/bin)
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  ${PROJECT_SOURCE_DIR}/model/models.lst
)

# -stdlib=libc++ is a clang option: g++ rejects it ("unrecognized
# command-line option '-stdlib=libc++'", chipsalliance/Surelog#4064), so a
# WITH_LIBCXX left on in a cache or passed with g++ is ignored with a warning.
if(WITH_LIBCXX)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -stdlib=libc++")
  else()
    message(WARNING "WITH_LIBCXX ignored: -stdlib=libc++ needs clang, the C++ compiler is ${CMAKE_CXX_COMPILER_ID}")
  endif()
endif()

set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${MY_CXX_WARNING_FLAGS}")

# Directory where code is generated into.
set(GENDIR ${CMAKE_CURRENT_BINARY_DIR}/generated)

if(MSVC)
  set(CMAKE_CXX_FLAGS_DEBUG
      "${CMAKE_CXX_FLAGS_DEBUG} ${TCMALLOC_COMPILE_OPTIONS} /W4 /bigobj ${MY_CXX_WARNING_FLAGS}"
  )
  set(CMAKE_CXX_FLAGS_RELWITHDEBINFO
      "${CMAKE_CXX_FLAGS_RELEASE} ${TCMALLOC_COMPILE_OPTIONS} /Zi /W4 /bigobj ${MY_CXX_WARNING_FLAGS}"
  )
  set(CMAKE_CXX_FLAGS_RELEASE
      "${CMAKE_CXX_FLAGS_RELEASE} ${TCMALLOC_COMPILE_OPTIONS} /W4 /bigobj ${MY_CXX_WARNING_FLAGS}"
  )
  set(CMAKE_EXE_LINKER_FLAGS /STACK:8388608)  # 8MB stack size
else()
  if(DEFINED ENV{MSYSTEM})
    # Under MSYS some files are too large to build without additional flags
    set(MSYS_COMPILE_OPTIONS "-m64 -Wa,-mbig-obj")
  endif()

  set(CMAKE_CXX_FLAGS_DEBUG
      "${CMAKE_CXX_FLAGS_DEBUG} ${TCMALLOC_COMPILE_OPTIONS} -Wall -O0 -g ${MSYS_COMPILE_OPTIONS} ${MY_CXX_WARNING_FLAGS}"
  )
  set(CMAKE_CXX_FLAGS_RELWITHDEBINFO
      "${CMAKE_CXX_FLAGS_RELWITHDEBINFO} ${TCMALLOC_COMPILE_OPTIONS} -Wall -O3 -g ${MSYS_COMPILE_OPTIONS} ${MY_CXX_WARNING_FLAGS}"
  )
  set(CMAKE_CXX_FLAGS_RELEASE
      "${CMAKE_CXX_FLAGS_RELEASE} ${TCMALLOC_COMPILE_OPTIONS} -Wall -O3 -DNDEBUG ${MSYS_COMPILE_OPTIONS} ${MY_CXX_WARNING_FLAGS}"
  )
endif()

# All the files the generator depends on.
file(GLOB yaml_SRC ${PROJECT_SOURCE_DIR}/model/*.yaml)
file(GLOB templates_SRC ${PROJECT_SOURCE_DIR}/templates/*.h
     ${PROJECT_SOURCE_DIR}/templates/*.cpp)
file(GLOB include_SRC ${PROJECT_SOURCE_DIR}/include/*.h)

set(model-GENERATED_UHDM ${GENDIR}/src/UHDM.capnp)
set_source_files_properties(${model-GENERATED_UHDM} PROPERTIES GENERATED TRUE)

file(GLOB py_SRC ${PROJECT_SOURCE_DIR}/scripts/*.py)
# The generator rewrites only the files whose content changed, so its outputs
# keep their old timestamps after a change that does not touch them: a stamp
# records that it ran.  Every model, template and script is a dependency, so
# a UHDM change regenerates an existing build tree (#1248).
set(model-GENERATED_STAMP ${GENDIR}/generate.stamp)
# The generated C++ is formatted with clang-format and .clang-format (#77).
# Versions of clang-format format differently, so only the pinned major
# version is used: with another one the generated code would depend on the
# machine.  UHDM_CLANG_FORMAT_GENERATED (ON by default) formats when that
# version is found, and skips with a message otherwise.  The formatter is
# recorded in a file the generation depends on, so changing it regenerates.
set(UHDM_CLANG_FORMAT_VERSION 20)
option(UHDM_CLANG_FORMAT_GENERATED
       "Format the generated C++ with clang-format ${UHDM_CLANG_FORMAT_VERSION}" ON)
find_program(UHDM_CLANG_FORMAT_EXECUTABLE
             NAMES clang-format-${UHDM_CLANG_FORMAT_VERSION} clang-format)
set(model-GENERATE_FORMAT_ARGS)
set(model-GENERATE_FORMATTER "none")
if(UHDM_CLANG_FORMAT_GENERATED)
  set(_uhdm_cf_major "")
  if(UHDM_CLANG_FORMAT_EXECUTABLE)
    execute_process(COMMAND ${UHDM_CLANG_FORMAT_EXECUTABLE} --version
                    OUTPUT_VARIABLE _uhdm_cf_version ERROR_QUIET)
    if(_uhdm_cf_version MATCHES "clang-format version ([0-9]+)")
      set(_uhdm_cf_major ${CMAKE_MATCH_1})
    endif()
  endif()
  if(_uhdm_cf_major STREQUAL UHDM_CLANG_FORMAT_VERSION)
    set(model-GENERATE_FORMAT_ARGS --clang-format=${UHDM_CLANG_FORMAT_EXECUTABLE})
    set(model-GENERATE_FORMATTER "${UHDM_CLANG_FORMAT_EXECUTABLE} ${_uhdm_cf_major}")
    message(STATUS "UHDM: formatting the generated code with ${UHDM_CLANG_FORMAT_EXECUTABLE}")
  else()
    message(STATUS "UHDM: the generated code is not formatted: needs clang-format ${UHDM_CLANG_FORMAT_VERSION} (found: '${UHDM_CLANG_FORMAT_EXECUTABLE}' ${_uhdm_cf_major}); set UHDM_CLANG_FORMAT_EXECUTABLE")
  endif()
endif()
file(MAKE_DIRECTORY ${GENDIR})
file(CONFIGURE OUTPUT ${GENDIR}/generate_format.txt CONTENT "${model-GENERATE_FORMATTER}\n")
add_custom_command(
  OUTPUT ${model-GENERATED_STAMP}
  BYPRODUCTS ${model-GENERATED_UHDM}
  COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/scripts/generate.py --source-dirpath=${UHDM_SOURCE_DIR} -output-dirpath=${GENDIR} ${model-GENERATE_FORMAT_ARGS}
  COMMAND ${CMAKE_COMMAND} -E touch ${model-GENERATED_STAMP}
  WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
  DEPENDS ${PROJECT_SOURCE_DIR}/model/models.lst
          ${PROJECT_SOURCE_DIR}/templates/UHDM.capnp
          ${PROJECT_SOURCE_DIR}/.clang-format
          ${GENDIR}/generate_format.txt
          ${py_SRC}
          ${yaml_SRC}
          ${templates_SRC}
          ${include_SRC})

set(model-GENERATED_SRC ${GENDIR}/src/UHDM.capnp.h
                        ${GENDIR}/src/UHDM.capnp.c++)
foreach(header_file ${model-GENERATED_SRC})
  set_source_files_properties(${header_file} PROPERTIES GENERATED TRUE)
endforeach(header_file ${model-GENERATED_SRC})

# capnp compiles into a scratch directory and only a CHANGED result is copied
# over, so a regeneration that leaves UHDM.capnp as it was does not rebuild
# everything that includes UHDM.capnp.h.
set(model-CAPNP_STAMP ${GENDIR}/capnp.stamp)
set(model-CAPNP_TMPDIR ${CMAKE_CURRENT_BINARY_DIR}/capnp_out)
add_custom_command(
  OUTPUT ${model-CAPNP_STAMP}
  BYPRODUCTS ${model-GENERATED_SRC}
  COMMAND ${CMAKE_COMMAND} -E make_directory ${model-CAPNP_TMPDIR}
  COMMAND ${CAPNP_EXECUTABLE} compile -o${CAPNPC_CXX_EXECUTABLE}:${model-CAPNP_TMPDIR} --src-prefix=${GENDIR}/.. ${model-GENERATED_UHDM}
  COMMAND ${CMAKE_COMMAND} -E copy_if_different ${model-CAPNP_TMPDIR}/generated/src/UHDM.capnp.h ${model-CAPNP_TMPDIR}/generated/src/UHDM.capnp.c++ ${GENDIR}/src
  COMMAND ${CMAKE_COMMAND} -E touch ${model-CAPNP_STAMP}
  DEPENDS ${model-GENERATED_STAMP})
add_custom_target(GenerateCode DEPENDS ${model-CAPNP_STAMP})

set(uhdm-GENERATED_SRC
    ${GENDIR}/src/BaseClass.cpp
    ${GENDIR}/src/clone_tree.cpp
    ${GENDIR}/src/DriversLoads.cpp
    ${GENDIR}/src/ElaboratorListener.cpp
    ${GENDIR}/src/ExprEval.cpp
    ${GENDIR}/src/NumUtils.cpp
    ${GENDIR}/src/Serializer.cpp
    ${GENDIR}/src/Serializer_restore.cpp
    ${GENDIR}/src/Serializer_save.cpp
    ${GENDIR}/src/SymbolFactory.cpp
    ${GENDIR}/src/SymbolId.cpp
    ${GENDIR}/src/SynthSubset.cpp
    ${GENDIR}/src/UHDM.capnp.c++
    ${GENDIR}/src/UhdmLint.cpp
    ${GENDIR}/src/UhdmAdjuster.cpp
    ${GENDIR}/src/UhdmListener.cpp
    ${GENDIR}/src/VpiListener.cpp
    ${GENDIR}/src/vpi_user.cpp
    ${GENDIR}/src/vpi_visitor.cpp
)

# Apparently, compiling each file individually generates a huge
# library file that is hard to work with. Use bulk-build as a workaround.
#
# file(STRINGS "${PROJECT_SOURCE_DIR}/model/models.lst" LIST_OF_MODELS)
# foreach(MODEL_FILENAME ${LIST_OF_MODELS})
#   get_filename_component(MODEL_NAME ${MODEL_FILENAME} NAME_WE)
#   list(APPEND uhdm-GENERATED_SRC "${GENDIR}/src/${MODEL_NAME}.cpp")
# endforeach()

list(APPEND uhdm-GENERATED_SRC "${GENDIR}/src/classes.cpp")
foreach(src_file ${uhdm-GENERATED_SRC})
  set_source_files_properties(${src_file} PROPERTIES GENERATED TRUE)
endforeach(src_file ${uhdm-GENERATED_SRC})

# Set version from cmake project and extract latest hash if available.
set(UHDM_VERSION_MAJOR ${PROJECT_VERSION_MAJOR})
set(UHDM_VERSION_MINOR ${PROJECT_VERSION_MINOR})
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
  # get latest commit
  execute_process(COMMAND git rev-parse HEAD
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE UHDM_VERSION_COMMIT_SHA)
  # strip newline
  string(REGEX REPLACE "\n$" "" UHDM_VERSION_COMMIT_SHA "${UHDM_VERSION_COMMIT_SHA}")
else()
  set(UHDM_VERSION_COMMIT_SHA "release")
endif()

set(UHDM_BUILD_TYPE ${CMAKE_BUILD_TYPE})
message("Building UHDM version v${UHDM_VERSION_MAJOR}.${UHDM_VERSION_MINOR} [${UHDM_VERSION_COMMIT_SHA}]")
configure_file(${PROJECT_SOURCE_DIR}/include/uhdm-version.h.in ${GENDIR}/uhdm/uhdm-version.h)

add_library(uhdm ${uhdm-GENERATED_SRC})
set_target_properties(uhdm PROPERTIES
  PUBLIC_HEADER ${GENDIR}/uhdm/uhdm.h
  SOVERSION "${UHDM_VERSION_MAJOR}.${UHDM_VERSION_MINOR}"
)
configure_file(${PROJECT_SOURCE_DIR}/include/config.h.in ${GENDIR}/uhdm/config.h)
target_compile_options(uhdm PUBLIC
  "SHELL:$<IF:$<CXX_COMPILER_ID:MSVC>,/FI uhdm/config.h,-include uhdm/config.h>")

if(BUILD_SHARED_LIBS)
  set_property(TARGET uhdm PROPERTY POSITION_INDEPENDENT_CODE 1)
endif()

# Our uhdm headers come with angle brackets (indicating system headers),
# make sure that the compiler looks here first before finding an existing UHDM
# installation. Hence we use SYSTEM
target_include_directories(uhdm SYSTEM PUBLIC
  $<BUILD_INTERFACE:${GENDIR}>
  $<INSTALL_INTERFACE:include>)
target_include_directories(uhdm PRIVATE ${GENDIR}/src)

if (UHDM_USE_HOST_CAPNP)
  target_include_directories(uhdm PUBLIC ${CAPNP_INCLUDE_DIRS})
  target_link_libraries(uhdm PUBLIC CapnProto::capnp)
else()
  target_include_directories(uhdm PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/third_party/capnproto/c++/src>
    $<INSTALL_INTERFACE:include>)
  target_link_libraries(uhdm PUBLIC capnp)
endif()

target_compile_definitions(uhdm
  PUBLIC PLI_DLLISPEC=
  PUBLIC PLI_DLLESPEC=)

if(APPLE)
  target_link_libraries(uhdm
      PUBLIC dl
      PUBLIC util
      PUBLIC m
      PUBLIC pthread)
elseif(UNIX)
  target_link_libraries(uhdm
      PUBLIC dl
      PUBLIC util
      PUBLIC m
      PUBLIC rt
      PUBLIC pthread)
endif()

add_dependencies(uhdm GenerateCode)

if(NOT UHDM_USE_HOST_CAPNP)
  add_dependencies(GenerateCode capnpc capnp_tool capnpc_cpp)
endif()

if (UHDM_BUILD_TESTS)
  if (UHDM_USE_HOST_GTEST)
    find_package(GTest REQUIRED)
  else()
    add_subdirectory(third_party/googletest EXCLUDE_FROM_ALL)
    set(GTEST_INCLUDE_DIRS third_party/googletest/googletest/include
      third_party/googletest/googlemock/include)
  endif()
  enable_testing()
  include(GoogleTest)
  # All unit-tests are registered with this custom target as dependency, so
  # just `make UnitTests` will build them all.
  add_custom_target(UnitTests)

  function(register_tests)
    foreach(test_cc_file IN LISTS ARGN)
      # We create the binary name and test prefix from the cpp-filepath
      get_filename_component(test_bin ${test_cc_file} NAME_WE)
      get_filename_component(test_prefix ${test_cc_file} DIRECTORY)

      add_executable(${test_bin} ${PROJECT_SOURCE_DIR}/${test_cc_file})
      target_include_directories(${test_bin} PRIVATE ${GTEST_INCLUDE_DIRS})
      target_link_libraries(${test_bin} PRIVATE uhdm GTest::gtest GTest::gmock GTest::gtest_main)
      add_test(
        NAME ${test_prefix}/${test_bin} COMMAND ${test_bin}
        WORKING_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
      gtest_discover_tests(${test_bin} TEST_PREFIX "${test_prefix}/")
      # Now, add this binary to our UnitTests target that it builds this
      add_dependencies(UnitTests ${test_bin})
    endforeach()
  endfunction()
  register_tests(
    # These are already gtest-ified, albeit some would need some finer
    # grained testing.
    tests/adjuster_test.cpp
    tests/classes_test.cpp
    tests/constraint_test.cpp
    tests/drivers_loads_test.cpp
    tests/error-handler_test.cpp
    tests/expr_reduce_test.cpp
    tests/full_elab_test.cpp
    tests/full_name_test.cpp
    tests/garbage_collect_test.cpp
    tests/handle_by_name_test.cpp
    tests/share_package_tf_test.cpp
    tests/group_membership_test.cpp
    tests/listener_elab_test.cpp
    tests/module-port_test.cpp
    tests/process_test.cpp
    tests/restore_append_test.cpp
    tests/statement_test.cpp
    tests/symbol_factory_test.cpp
    tests/lint_test.cpp
    tests/vhdl_test.cpp
    tests/source_view_test.cpp
    tests/source_emit_test.cpp
    tests/tf_call_test.cpp
    tests/uhdm_listener_test.cpp
    tests/vpi_get_test.cpp
    tests/vpi_listener_test.cpp
    tests/vpi_value_conversion_test.cpp
    tests/expr_prettyPrint_test.cpp
  )
  # uhdm-source-emit --out: the path rule, and the executable itself.
  target_include_directories(source_emit_test PRIVATE ${PROJECT_SOURCE_DIR}/util)
  add_dependencies(source_emit_test uhdm-source-emit)
  target_compile_definitions(source_emit_test PRIVATE
    UHDM_SOURCE_EMIT_EXE="$<TARGET_FILE:uhdm-source-emit>")
endif()

# Useful utilities
add_executable(uhdm-cmp ${PROJECT_SOURCE_DIR}/util/uhdm-cmp.cpp)
target_link_libraries(uhdm-cmp PRIVATE uhdm)

add_executable(uhdm-dump ${PROJECT_SOURCE_DIR}/util/uhdm-dump.cpp)
target_link_libraries(uhdm-dump PRIVATE uhdm)

add_executable(uhdm-hier ${PROJECT_SOURCE_DIR}/util/uhdm-hier.cpp)
target_link_libraries(uhdm-hier PRIVATE uhdm)

add_executable(uhdm-lint ${PROJECT_SOURCE_DIR}/util/uhdm-lint.cpp)
target_link_libraries(uhdm-lint PRIVATE uhdm)

add_executable(uhdm-source-emit ${PROJECT_SOURCE_DIR}/util/uhdm-source-emit.cpp)
target_link_libraries(uhdm-source-emit PRIVATE uhdm)

# Installation tester
# TODO: once we have a cmake package (find_package(uhdm)), this installation
# tester should use that.
add_executable(test_inst EXCLUDE_FROM_ALL ${PROJECT_SOURCE_DIR}/util/uhdm-dump.cpp)
set_property(TARGET test_inst PROPERTY INCLUDE_DIRECTORIES) # Clear the list of inherited include directories
set_property(TARGET test_inst PROPERTY LINK_LIBRARIES) # Clear the list of inherited link libraries
set_property(TARGET test_inst PROPERTY RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/bin) # Generate it in a known location
target_compile_definitions(test_inst
  PUBLIC PLI_DLLISPEC=
  PUBLIC PLI_DLLESPEC=)
target_include_directories(test_inst SYSTEM PRIVATE
  ${CMAKE_INSTALL_PREFIX}/include)
if(NOT UHDM_USE_HOST_CAPNP)
  target_link_libraries(test_inst PRIVATE uhdm capnp kj
    $<$<PLATFORM_ID:Darwin>:dl>
    $<$<PLATFORM_ID:Darwin>:util>
    $<$<AND:$<PLATFORM_ID:Darwin>,$<NOT:$<PLATFORM_ID:Apple>>>:m>
    $<$<PLATFORM_ID:Darwin>:rt>
    $<$<PLATFORM_ID:Darwin>:pthread>)
else()
  target_link_libraries(test_inst PRIVATE uhdm CapnProto::capnp
    $<$<PLATFORM_ID:Darwin>:dl>
    $<$<PLATFORM_ID:Darwin>:util>
    $<$<AND:$<PLATFORM_ID:Darwin>,$<NOT:$<PLATFORM_ID:Apple>>>:m>
    $<$<PLATFORM_ID:Darwin>:rt>
    $<$<PLATFORM_ID:Darwin>:pthread>)
endif()

if(NOT UHDM_USE_HOST_CAPNP)
  install(
    TARGETS capnp kj
    EXPORT uhdmTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/uhdm)
endif()

# Installation target
install(
  TARGETS uhdm uhdm-cmp uhdm-dump uhdm-hier uhdm-lint uhdm-source-emit
  EXPORT uhdmTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/uhdm)
# Relative destinations: an absolute ${CMAKE_INSTALL_PREFIX}/... is frozen at
# configure time, so `cmake --install --prefix` (packagers relocating a
# build) put these files under the CONFIGURED prefix, apart from everything
# else (chipsalliance/Surelog#3963).
install(DIRECTORY ${GENDIR}/uhdm/
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/uhdm/)
install(FILES ${GENDIR}/src/UHDM.capnp
        DESTINATION ${CMAKE_INSTALL_DATADIR}/uhdm)

# Generate cmake config files for reuse by downstream packages
include(CMakePackageConfigHelpers)

# generate the config file that is includes the exports
configure_package_config_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/cmake/configs/UHDMConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/UHDMConfig.cmake
  INSTALL_DESTINATION cmake
)
write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/UHDMConfigVersion.cmake
  VERSION "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}"
  COMPATIBILITY SameMajorVersion
)

# Depending on if we compile capnp from here or got from the host, the
# package config refers to different libraries.
if(UHDM_USE_HOST_CAPNP)
  set(PC_OPTIONAL_REQUIRE_HOST_CAPNP "Requires: capnp")
else()
  set(PC_OPTIONAL_LOCAL_CAPNP "-lcapnp -lkj")
endif()

configure_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/cmake/configs/UHDM.pc.in
  "${CMAKE_CURRENT_BINARY_DIR}/UHDM.pc"
  @ONLY)

# install the configuration file
install(EXPORT uhdmTargets
    FILE UHDMTargets.cmake
    NAMESPACE uhdm::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/UHDM
)
install(
  FILES ${CMAKE_CURRENT_BINARY_DIR}/UHDMConfig.cmake ${CMAKE_CURRENT_BINARY_DIR}/UHDMConfigVersion.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/UHDM
)

# install the configuration file
install(
  FILES ${CMAKE_CURRENT_BINARY_DIR}/UHDM.pc
  DESTINATION lib/pkgconfig)

if(UHDM_WITH_PYTHON)
  add_subdirectory(python)
endif()
