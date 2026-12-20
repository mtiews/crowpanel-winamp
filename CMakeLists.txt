cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Only build main, the project's own components and what they depend on
idf_build_set_property(MINIMAL_BUILD ON)
project(crowpanel_winamp)
