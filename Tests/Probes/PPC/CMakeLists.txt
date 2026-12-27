# PowerPC probe apps (CFM), built with Retro68's PowerPC toolchain.
# See Tests/Probes/PPC/build.sh.
cmake_minimum_required(VERSION 3.10)
project(ClassicPPCProbes C)

add_subdirectory(PPCHello)

add_subdirectory(PPCSFHooks)

add_subdirectory(PPCBBProbe)

add_subdirectory(PPCTextColor)
