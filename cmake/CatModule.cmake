# ---------------------------------------------------------------------------------------------
# catmodule_add(<Name>
#   DISPLAY_NAME "Shader Editor"
#   DESCRIPTION  "..."
#   SOURCES      src/...cpp
#   [REQUIRES    OtherModule...])
#
# Builds <Name> as a shared library (<Name>.so) in CATMODULES_OUTPUT_DIR, with a manifest beside
# it (<Name>.module) that CatEngine's ModuleManager reads to find it. A module links CatEngine
# (and the modules it requires) and includes its own headers as "<Name>/...".
# -DCATMODULES_BUILD_<Name>=OFF leaves one out of the build.
# ---------------------------------------------------------------------------------------------
function(catmodule_add name)
  cmake_parse_arguments(ARG "" "DISPLAY_NAME;DESCRIPTION" "SOURCES;REQUIRES" ${ARGN})
  option(CATMODULES_BUILD_${name} "Build the ${name} module" ON)
  if(NOT CATMODULES_BUILD_${name})
    return()
  endif()
  foreach(required IN LISTS ARG_REQUIRES)
    if(NOT TARGET CatModule${required})
      message(STATUS "CatModules: ${name} skipped (needs ${required}, which isn't built)")
      return()
    endif()
  endforeach()

  set(target CatModule${name})
  add_library(${target} SHARED ${ARG_SOURCES})
  set_target_properties(${target} PROPERTIES
    CXX_STANDARD 20
    PREFIX ""
    OUTPUT_NAME ${name}
    LIBRARY_OUTPUT_DIRECTORY "${CATMODULES_OUTPUT_DIR}"
    RUNTIME_OUTPUT_DIRECTORY "${CATMODULES_OUTPUT_DIR}")
  target_include_directories(${target} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(${target} PUBLIC CatEngine)
  foreach(required IN LISTS ARG_REQUIRES)
    target_link_libraries(${target} PUBLIC CatModule${required})
  endforeach()

  list(JOIN ARG_REQUIRES "," requires)
  file(GENERATE OUTPUT "${CATMODULES_OUTPUT_DIR}/${name}.module" CONTENT
"Name=${name}
DisplayName=${ARG_DISPLAY_NAME}
Description=${ARG_DESCRIPTION}
Requires=${requires}
Library=$<TARGET_FILE_NAME:${target}>
")
  add_dependencies(CatModules ${target})
endfunction()
