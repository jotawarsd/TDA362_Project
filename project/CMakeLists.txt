cmake_minimum_required ( VERSION 3.18 )

project ( project )

###############################################################################
# Optional CUDA particle backend (OpenGL-CUDA interop).
# Turn it off with -DPROJECT_USE_CUDA=OFF, e.g. on machines without an NVIDIA GPU.
# If no CUDA compiler is found the project builds without it.
###############################################################################
option(PROJECT_USE_CUDA "Build the CUDA particle backend (OpenGL-CUDA interop)" ON)
set(PROJECT_CUDA_ARCHITECTURES "86" CACHE STRING "CUDA architectures to build for (86 = RTX 30xx)")

set(PROJECT_CUDA_ENABLED OFF)
if(PROJECT_USE_CUDA)
    include(CheckLanguage)
    check_language(CUDA)
    if(CMAKE_CUDA_COMPILER)
        # Must be set before enable_language so CMake does not probe for a default.
        if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES)
            set(CMAKE_CUDA_ARCHITECTURES ${PROJECT_CUDA_ARCHITECTURES})
        endif()
        enable_language(CUDA)
        find_package(CUDAToolkit REQUIRED)
        set(PROJECT_CUDA_ENABLED ON)
        message(STATUS "project: CUDA particle backend enabled (CUDA ${CUDAToolkit_VERSION})")
    else()
        message(STATUS "project: no CUDA compiler found, building without the CUDA particle backend")
    endif()
endif()

# Find *all* shaders.
file(GLOB_RECURSE SHADERS
    "${CMAKE_CURRENT_SOURCE_DIR}/*.vert"
    "${CMAKE_CURRENT_SOURCE_DIR}/*.frag"
)
# Separate filter for shaders.
source_group("Shaders" FILES ${SHADERS})

set(CUDA_SOURCES "")
if(PROJECT_CUDA_ENABLED)
    set(CUDA_SOURCES
        usim/cuda_check.h
        usim/usim.h
        usim/usim.cu
        usim/interop_gl.h
        usim/interop_gl.cpp
        )
    source_group("usim" FILES ${CUDA_SOURCES})
endif()

# Build and link executable.
add_executable ( ${PROJECT_NAME}
    main.cpp
    fbo.cpp
    fbo.h
    heightfield.cpp
    heightfield.h
    ParticleSystem.cpp
    ParticleSystem.h
    ${CUDA_SOURCES}
    ${SHADERS}
    )

# The labs build as C++11 (top-level CMAKE_CXX_STANDARD). This target uses C++17, which the
# Thrust/CUB libraries shipped with CUDA 13 require.
set_target_properties ( ${PROJECT_NAME} PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    )

target_link_libraries ( ${PROJECT_NAME} labhelper )

if(PROJECT_CUDA_ENABLED)
    set_target_properties ( ${PROJECT_NAME} PROPERTIES
        CUDA_STANDARD 17
        CUDA_STANDARD_REQUIRED ON
        CUDA_ARCHITECTURES "${PROJECT_CUDA_ARCHITECTURES}"
        )
    target_compile_definitions ( ${PROJECT_NAME} PRIVATE USE_CUDA )
    target_link_libraries ( ${PROJECT_NAME} CUDA::cudart )
endif()

config_build_output()

if(LABHELPER_USE_MESA AND BUILD_TESTING AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    add_subdirectory(tests)
endif()
