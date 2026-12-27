# Probe apps for differential testing against the oracle (real Mac OS under
# Basilisk II). Built with Retro68; see Oracle/README.md.
cmake_minimum_required(VERSION 3.10)
project(ClassicProbes C)

add_subdirectory(MemRsrc)

add_subdirectory(SFHooks)

add_subdirectory(FPUCond)

add_subdirectory(BBProbe)
