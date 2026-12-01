# CatModules: optional CatEngine features, each a shared library the engine loads at start-up
# when it's turned on (Modules.ini / Edit > Settings > Modules). See cmake/CatModule.cmake.
if(NOT DEFINED CATMODULES_OUTPUT_DIR)
  set(CATMODULES_OUTPUT_DIR "${CMAKE_BINARY_DIR}/Modules")
endif()
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/CatModule.cmake)

add_custom_target(CatModules) # builds every module

# In dependency order: a module is added after the ones it requires.
add_subdirectory(CodeEditor)
add_subdirectory(ShaderEditor)
add_subdirectory(MeshEditor)
add_subdirectory(TextureEditor)
