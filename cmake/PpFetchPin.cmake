# Pins: the people-post libraries a build compiles against, each at a release tag. Each repository keeps its own list
# (cmake/PpPins.cmake) and copies this file, the mechanism, beside it; this copy is the canonical one, and every other
# copy is checked against it (pp-specs cpp-source-layout CS012, CS016).
#
#   pp_pin(pp-cpp-common TAG v1.5.1 [REPOSITORY <url>])
#     records a pin. In one configure the first pp_pin of a library is the one used; a later one changes nothing. A
#     later, newer tag (the build may lack something that list needs) prints a warning naming both tags and who asked
#     for each; an older one (the usual case: an app ahead of a library's own list) goes into one status line at the
#     end. Its cache variables are named after the repo, upper case, '-' → '_':
#     PP_CPP_COMMON_GIT_TAG (the tag; pp_fetch_git_tag below), PP_CPP_COMMON_GIT_REPOSITORY,
#     PP_CPP_COMMON_SOURCE_DIR (a local checkout, overriding the tag). A -DPP_CPP_COMMON_GIT_TAG=… wins over every
#     list, on the first configure too.
#   pp_pins_from(pp-cpp-comms)
#     reads that pinned repository's cmake/PpPins.cmake: its tested set becomes the defaults for everything below it.
#     Pins made before it still win (pin a library first to take it ahead of the set, which that set's CI never ran).
#   pp_pin_make_available(pp-cpp-common [FILES_ONLY])
#     adds the library, from the first of: its *_SOURCE_DIR, ${PP_SIBLINGS_DIR}/<repo> (sibling mode), its tag
#     (FetchContent). A local checkout whose HEAD is not the pinned tag is warned about. FILES_ONLY: a repo whose
#     files the build reads (pp-specs' vectors) or adds itself (pp-cpp-core's capability folders and cmake/): they are
#     fetched or found the same ways, and nothing is added to the build, even when the repo has a root CMakeLists.txt.
#   pp_pin_source_dir(pp-cpp-common <out>)
#     the source tree that build used (for a test that reads a library's own files).
#
# Sibling mode: -DPP_SIBLINGS_DIR=<dir> (relative to the top-level source directory, e.g. `..`) builds every pin from
# <dir>/<repo>, a checkout beside it, so a library change and the app build together without a release. A pin with no
# checkout there is fetched at its tag. Never in a packaged build (a release compiles its pinned tags). A local source
# (PP_SIBLINGS_DIR, *_SOURCE_DIR) is the top-level build's choice: a list cannot set one.
#
# Fetch cache (pp-specs cpp-source-layout CS021): a machine keeps one mirror of each repository it fetches, in
# PP_FETCH_CACHE (default: the user's cache folder, pp-fetch/; empty turns it off). A pin is cloned from the mirror, and
# the network is used only to create a mirror or to fetch a tag it does not have yet. A packaged build may use it: a pin
# is a tag, and the mirror holds the same commits.
#
# Several repositories in one build each carry a copy. Only the newest loaded defines the functions (PP_FETCH_PIN_REV);
# raise it with every change here.

set(_pp_fetch_pin_rev 3)
get_property(_pp_fetch_pin_loaded GLOBAL PROPERTY PP_FETCH_PIN_REV)
if(_pp_fetch_pin_loaded AND NOT _pp_fetch_pin_loaded LESS _pp_fetch_pin_rev)
  return()
endif()
set_property(GLOBAL PROPERTY PP_FETCH_PIN_REV ${_pp_fetch_pin_rev})

include(FetchContent)

# Seed a cached tag from the pin in CMake source, follow the pin when it moves, and keep a -D override.
#
# Usage:
#   pp_fetch_git_tag(PP_CPP_COMMON_GIT_TAG "v0.2.3"
#     "Release tag on pp-cpp-common main (not a branch name)")
function(pp_fetch_git_tag cache_var pin doc)
  set(_last_pin_var "${cache_var}_LAST_PIN")
  if(NOT DEFINED CACHE{${cache_var}})
    set(${cache_var} "${pin}" CACHE STRING "${doc}")
  elseif(DEFINED CACHE{${_last_pin_var}} AND "${${cache_var}}" STREQUAL "${${_last_pin_var}}")
    # The cache holds the previous pin, not an override: follow the pin wherever it moved.
    set(${cache_var} "${pin}" CACHE STRING "${doc}" FORCE)
  endif()
  # Otherwise the cache holds a -D override (on the first configure there is no last pin yet): it stays.
  set(${_last_pin_var} "${pin}" CACHE INTERNAL
    "Last ${cache_var} pin from CMake source (auto-refresh)" FORCE)
endfunction()

set(PP_SIBLINGS_DIR "" CACHE PATH
  "Sibling mode: build every pinned library from <dir>/<repo> instead of its tag (relative to the top-level source directory, e.g. ..)")

# The default fetch cache: the user's cache folder (XDG_CACHE_HOME or ~/.cache; ~/Library/Caches; %LOCALAPPDATA%).
function(_pp_fetch_cache_default out)
  set(_base "")
  if(WIN32 AND DEFINED ENV{LOCALAPPDATA})
    set(_base "$ENV{LOCALAPPDATA}")
  elseif(CMAKE_HOST_APPLE AND DEFINED ENV{HOME})
    set(_base "$ENV{HOME}/Library/Caches")
  elseif(DEFINED ENV{XDG_CACHE_HOME} AND NOT "$ENV{XDG_CACHE_HOME}" STREQUAL "")
    set(_base "$ENV{XDG_CACHE_HOME}")
  elseif(DEFINED ENV{HOME})
    set(_base "$ENV{HOME}/.cache")
  endif()
  if(_base)
    file(TO_CMAKE_PATH "${_base}/pp-fetch" _base)
  endif()
  set(${out} "${_base}" PARENT_SCOPE)
endfunction()
_pp_fetch_cache_default(_pp_fetch_cache_default_dir)
set(PP_FETCH_CACHE "${_pp_fetch_cache_default_dir}" CACHE PATH
  "One mirror per pinned repository on this machine, pins cloned from it (empty: off)")

# The mirror of `repository` holding `tag`, made or brought up to date in PP_FETCH_CACHE; empty when the cache is off or
# cannot be used (the pin is then fetched from `repository` itself).
function(_pp_fetch_cache_mirror repository tag out)
  set(${out} "" PARENT_SCOPE)
  if(NOT PP_FETCH_CACHE)
    return()
  endif()
  find_package(Git QUIET)
  if(NOT GIT_FOUND)
    return()
  endif()
  string(REGEX REPLACE "^[a-zA-Z]+://" "" _name "${repository}")
  string(REGEX REPLACE "[^A-Za-z0-9._-]" "_" _name "${_name}")
  set(_mirror "${PP_FETCH_CACHE}/${_name}")
  file(MAKE_DIRECTORY "${PP_FETCH_CACHE}")
  # One configure at a time touches a mirror (parallel builds of other worktrees share it).
  file(LOCK "${_mirror}.lock" GUARD FUNCTION TIMEOUT 600 RESULT_VARIABLE _locked)
  if(NOT _locked STREQUAL "0")
    message(WARNING "PpFetchPin: cannot lock ${_mirror}.lock (${_locked}); fetching ${repository} directly")
    return()
  endif()
  if(NOT EXISTS "${_mirror}/HEAD")
    message(STATUS "PpFetchPin: mirroring ${repository} into ${_mirror}")
    execute_process(COMMAND "${GIT_EXECUTABLE}" -c core.autocrlf=false clone --quiet --mirror "${repository}" "${_mirror}"
                    RESULT_VARIABLE _rc ERROR_VARIABLE _err)
    if(NOT _rc EQUAL 0)
      file(REMOVE_RECURSE "${_mirror}")
      message(WARNING "PpFetchPin: cannot mirror ${repository} (${_err}); fetching it directly")
      return()
    endif()
  endif()
  execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_mirror}" rev-parse -q --verify "refs/tags/${tag}^{commit}"
                  RESULT_VARIABLE _rc OUTPUT_QUIET ERROR_QUIET)
  if(NOT _rc EQUAL 0)
    message(STATUS "PpFetchPin: fetching ${tag} into the mirror of ${repository}")
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_mirror}" fetch --quiet --prune --tags origin
                    RESULT_VARIABLE _rc ERROR_VARIABLE _err)
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_mirror}" rev-parse -q --verify "refs/tags/${tag}^{commit}"
                    RESULT_VARIABLE _rc OUTPUT_QUIET ERROR_QUIET)
    if(NOT _rc EQUAL 0)
      message(WARNING "PpFetchPin: the mirror of ${repository} has no tag ${tag} (${_err}); fetching it directly")
      return()
    endif()
  endif()
  set(${out} "${_mirror}" PARENT_SCOPE)
endfunction()

# PP_CPP_COMMON for pp-cpp-common: the prefix of a pin's cache variables.
function(pp_pin_prefix name out)
  string(TOUPPER "${name}" _prefix)
  string(REPLACE "-" "_" _prefix "${_prefix}")
  set(${out} "${_prefix}" PARENT_SCOPE)
endfunction()

# The version in a release tag (v1.8.0, lib-v10.1.0 → 1.8.0, 10.1.0); empty when the tag is not one.
function(_pp_pin_tag_version tag out)
  set(_v "")
  if(tag MATCHES "^([a-z]+-)?v([0-9]+(\\.[0-9]+)*)$")
    set(_v "${CMAKE_MATCH_2}")
  endif()
  set(${out} "${_v}" PARENT_SCOPE)
endfunction()

# Who is reading a pin list: pp_pins_from names the list it reads, otherwise the project whose list it is.
function(_pp_pin_asker out)
  if(_PP_PINS_FROM)
    set(${out} "${_PP_PINS_FROM}'s pin list (pp_pins_from)" PARENT_SCOPE)
  else()
    set(_file "${CMAKE_CURRENT_LIST_FILE}")
    cmake_path(IS_PREFIX CMAKE_SOURCE_DIR "${_file}" NORMALIZE _inside)
    if(_inside)
      file(RELATIVE_PATH _file "${CMAKE_SOURCE_DIR}" "${_file}")
    endif()
    set(${out} "${PROJECT_NAME} (${_file})" PARENT_SCOPE)
  endif()
endfunction()

function(_pp_pin_report_older)
  get_property(_older GLOBAL PROPERTY PP_PINS_OLDER)
  if(_older)
    list(JOIN _older "; " _text)
    message(STATUS "Pins: lists that asked for an older tag than the one used: ${_text}")
  endif()
endfunction()

function(pp_pin name)
  cmake_parse_arguments(ARG "" "TAG;REPOSITORY" "" ${ARGN})
  if(NOT ARG_TAG)
    message(FATAL_ERROR "pp_pin(${name}): TAG is required")
  endif()
  pp_pin_prefix("${name}" _p)
  _pp_pin_asker(_asker)

  get_property(_pins GLOBAL PROPERTY PP_PINS)
  if(name IN_LIST _pins)
    # Pinned already in this configure: that pin is the one used.
    set(_used "${${_p}_GIT_TAG}")
    if(ARG_TAG STREQUAL _used)
      return()
    endif()
    get_property(_used_by GLOBAL PROPERTY PP_PIN_ASKER_${_p})
    _pp_pin_tag_version("${ARG_TAG}" _asked_v)
    _pp_pin_tag_version("${_used}" _used_v)
    if(_asked_v AND _used_v AND _asked_v VERSION_LESS _used_v)
      set_property(GLOBAL APPEND PROPERTY PP_PINS_OLDER "${name} ${ARG_TAG} by ${_asker} (using ${_used})")
    else()
      message(WARNING "${name}: ${_asker} pins ${ARG_TAG}, but this build uses ${_used} (from ${_used_by}); "
                      "the build may lack something ${ARG_TAG} has")
    endif()
    return()
  endif()

  if(NOT ARG_REPOSITORY)
    set(ARG_REPOSITORY "https://github.com/people-post/${name}.git")
  endif()
  set(${_p}_SOURCE_DIR "" CACHE PATH "Optional local checkout of ${name} (overrides its pinned tag)")
  set(${_p}_GIT_REPOSITORY "${ARG_REPOSITORY}" CACHE STRING "Git remote for ${name}")
  pp_fetch_git_tag(${_p}_GIT_TAG "${ARG_TAG}" "Release tag on ${name} main (not a branch name)")
  if(NOT "${${_p}_GIT_TAG}" STREQUAL "${ARG_TAG}")
    set(_asker "the command line or cache (${_p}_GIT_TAG)")
  endif()
  set_property(GLOBAL PROPERTY PP_PIN_ASKER_${_p} "${_asker}")
  set_property(GLOBAL APPEND PROPERTY PP_PINS "${name}")

  get_property(_scheduled GLOBAL PROPERTY PP_PINS_REPORT_SCHEDULED)
  if(NOT _scheduled)
    set_property(GLOBAL PROPERTY PP_PINS_REPORT_SCHEDULED TRUE)
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _pp_pin_report_older)
  endif()
endfunction()

# Warn when the local checkout at `dir` is not at `tag`: it builds something else than CI does (a test of newer
# library work fails here and passes there, or the reverse — FontWeightsTest, 2026-11-12).
function(pp_pin_check_head name dir tag)
  find_package(Git QUIET)
  if(NOT GIT_FOUND)
    return()
  endif()
  execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${dir}" rev-parse HEAD
                  OUTPUT_VARIABLE _head OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE _rc ERROR_QUIET)
  if(NOT _rc EQUAL 0)
    message(WARNING "${PROJECT_NAME}: ${dir} (${name}) is not a git checkout; cannot tell whether it is the pinned ${tag}")
    return()
  endif()
  execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${dir}" rev-parse -q --verify "refs/tags/${tag}^{commit}"
                  OUTPUT_VARIABLE _pinned OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE _rc ERROR_QUIET)
  if(NOT _rc EQUAL 0)
    message(WARNING "${PROJECT_NAME}: the local ${name} has no tag ${tag} (the pin); fetch its tags "
                    "(git -C ${dir} fetch --tags) to tell whether it is the pinned version")
    return()
  endif()
  if(_head STREQUAL _pinned)
    return()
  endif()
  execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${dir}" describe --tags --always HEAD
                  OUTPUT_VARIABLE _at OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${dir}" merge-base --is-ancestor "${_pinned}" HEAD
                  RESULT_VARIABLE _contains OUTPUT_QUIET ERROR_QUIET)
  if(_contains EQUAL 0)
    set(_how "past the pin: this build has library changes CI's does not")
  else()
    set(_how "does not contain the pin: update it (git -C ${dir} checkout ${tag}), or this build differs from CI's")
  endif()
  message(WARNING "${PROJECT_NAME}: the local ${name} is at ${_at}, not the pinned ${tag} (${_how})")
endfunction()

# The source tree of a pinned library, found or fetched once per build (nothing is added to the build here).
function(_pp_pin_source name files_only out)
  pp_pin_prefix("${name}" _p)
  get_property(_known GLOBAL PROPERTY PP_PIN_SOURCE_DIR_${_p} SET)
  if(_known)
    get_property(_src GLOBAL PROPERTY PP_PIN_SOURCE_DIR_${_p})
    set(${out} "${_src}" PARENT_SCOPE)
    return()
  endif()
  # How a checkout is recognised: a CMake project, or, for a files-only repo, its README.
  if(files_only)
    set(_marker "README.md")
  else()
    set(_marker "CMakeLists.txt")
  endif()
  string(TOLOWER "${_p}" _fc)
  set(_tag "${${_p}_GIT_TAG}")

  set(_src "")
  set(_how "")
  if(${_p}_SOURCE_DIR)
    if(EXISTS "${${_p}_SOURCE_DIR}/${_marker}")
      set(_src "${${_p}_SOURCE_DIR}")
      set(_how "${_p}_SOURCE_DIR")
    else()
      message(WARNING "${_p}_SOURCE_DIR=${${_p}_SOURCE_DIR} is missing; falling back to FetchContent")
    endif()
  elseif(PP_SIBLINGS_DIR)
    if(PP_PACKAGED_BUILD)
      message(FATAL_ERROR "PP_SIBLINGS_DIR is for development: a packaged build compiles the pinned tags")
    endif()
    get_filename_component(_siblings "${PP_SIBLINGS_DIR}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    if(EXISTS "${_siblings}/${name}/${_marker}")
      set(_src "${_siblings}/${name}")
      set(_how "sibling")
    else()
      message(WARNING "${PROJECT_NAME}: sibling mode, but no ${_siblings}/${name}; building ${name} at its pin ${_tag}")
    endif()
  endif()

  if(_src)
    message(STATUS "${PROJECT_NAME}: ${name} from ${_src} (${_how}; pin ${_tag})")
    pp_pin_check_head("${name}" "${_src}" "${_tag}")
  else()
    set(_git_config "")
    if(files_only)
      # A files-only repo holds data compared byte for byte (pp-specs' vectors): never let git convert line ends,
      # whatever the machine's core.autocrlf (Windows runners default to true and turned LF into CRLF).
      set(_git_config GIT_CONFIG core.autocrlf=false)
    endif()
    # A subdir that does not exist keeps MakeAvailable from adding the repo's root CMakeLists.txt: it only fetches,
    # and pp_pin_make_available adds the library itself.
    # From this machine's mirror when there is one (CS021), else from the repository.
    _pp_fetch_cache_mirror("${${_p}_GIT_REPOSITORY}" "${_tag}" _mirror)
    if(_mirror)
      set(_from "${_mirror}")
    else()
      set(_from "${${_p}_GIT_REPOSITORY}")
    endif()
    FetchContent_Declare(
      ${_fc}
      GIT_REPOSITORY ${_from}
      GIT_TAG ${_tag}
      ${_git_config}
      SOURCE_SUBDIR pp-fetch-only
    )
    FetchContent_MakeAvailable(${_fc})
    FetchContent_GetProperties(${_fc} SOURCE_DIR _src)
  endif()
  set_property(GLOBAL PROPERTY PP_PIN_SOURCE_DIR_${_p} "${_src}")
  set(${out} "${_src}" PARENT_SCOPE)
endfunction()

function(pp_pin_make_available name)
  cmake_parse_arguments(ARG "FILES_ONLY" "" "" ${ARGN})
  get_property(_pins GLOBAL PROPERTY PP_PINS)
  if(NOT name IN_LIST _pins)
    message(FATAL_ERROR "pp_pin_make_available(${name}): no pp_pin(${name} …) in the pin list (cmake/PpPins.cmake)")
  endif()
  pp_pin_prefix("${name}" _p)
  # Once per build, as FetchContent_MakeAvailable: a library's own CMake may include the same cmake/Pp<Lib>.cmake
  # again (a library that includes PpCppCrypto itself resolves to this tree's). A source only pp_pins_from read is
  # not added yet.
  get_property(_done GLOBAL PROPERTY PP_PIN_SOURCE_DIR_${_p} SET)
  get_property(_list_only GLOBAL PROPERTY PP_PIN_LIST_ONLY_${_p})
  if(_done AND NOT _list_only)
    return()
  endif()
  set_property(GLOBAL PROPERTY PP_PIN_LIST_ONLY_${_p} FALSE)
  _pp_pin_source("${name}" "${ARG_FILES_ONLY}" _src)
  if(NOT ARG_FILES_ONLY)
    string(TOLOWER "${_p}" _fc)
    add_subdirectory("${_src}" "${CMAKE_BINARY_DIR}/_deps/${_fc}-build" EXCLUDE_FROM_ALL)
  endif()
endfunction()

function(pp_pins_from name)
  get_property(_pins GLOBAL PROPERTY PP_PINS)
  if(NOT name IN_LIST _pins)
    message(FATAL_ERROR "pp_pins_from(${name}): pin it first (pp_pin(${name} TAG …))")
  endif()
  pp_pin_prefix("${name}" _p)
  get_property(_known GLOBAL PROPERTY PP_PIN_SOURCE_DIR_${_p} SET)
  if(NOT _known)
    set_property(GLOBAL PROPERTY PP_PIN_LIST_ONLY_${_p} TRUE)
  endif()
  _pp_pin_source("${name}" FALSE _src)
  if(NOT EXISTS "${_src}/cmake/PpPins.cmake")
    message(FATAL_ERROR "pp_pins_from(${name}): ${_src} has no cmake/PpPins.cmake")
  endif()
  set(_PP_PINS_FROM "${name}")
  include("${_src}/cmake/PpPins.cmake")
endfunction()

function(pp_pin_source_dir name out)
  pp_pin_prefix("${name}" _p)
  get_property(_src GLOBAL PROPERTY PP_PIN_SOURCE_DIR_${_p})
  set(${out} "${_src}" PARENT_SCOPE)
endfunction()
