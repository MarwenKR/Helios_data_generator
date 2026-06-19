# Helios project: soybean/weed multispectral dataset generator.
# Based on the standard Helios CMakeLists (v1.10).

cmake_minimum_required(VERSION 3.15)

project(weed_dataset_generator)

#-------- USER INPUTS ---------#

# Path to the Helios base directory, relative to this file.
# This project lives in  <...>/Simulation/Helios_claude  and the Helios
# framework is its sibling  <...>/Simulation/Helios . Adjust if you move either.
set( BASE_DIRECTORY "../Helios" )

# Name of the executable to create.
set( EXECUTABLE_NAME "weed_dataset_generator" )

# Source file(s). All scene/capture logic lives in headers included by main.cpp,
# so only one translation unit is needed.
set( SOURCE_FILES "src/main.cpp" )

# Plug-ins to build.
#   visualizer       - optional 3-D preview window
#   radiation        - GPU ray tracer: spectral bands + cameras + label outputs
#   plantarchitecture- procedural soybean and weed models
# NOTE: the radiation plugin requires an NVIDIA GPU (OptiX). Without one, remove
# "radiation" here and the build will be geometry/preview only (no images).
set( PLUGINS "visualizer;radiation;plantarchitecture" )

#-------- DO NOT MODIFY ---------#

include( "${BASE_DIRECTORY}/core/CMake_project.cmake" )
