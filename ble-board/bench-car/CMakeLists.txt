# Bench car: a fake car on a LilyGO T-2CAN for a bench test of Torque Ack. Not a
# product image: tools/build-boards.sh does not build it. See README.md.
cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(bench-car)
