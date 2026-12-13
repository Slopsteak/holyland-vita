# 32-bit ARM Linux with the Vita's CPU (a Cortex-A9 with NEON, hardware floats) and its compiler, GCC: the game's logic
# for the Vita tested without one (docs/port/VITA.md). For tools/arm32/Dockerfile's container.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR armv7-a)
set(CMAKE_C_COMPILER arm-linux-gnueabihf-gcc)
set(CMAKE_CXX_COMPILER arm-linux-gnueabihf-g++)
set(CMAKE_C_FLAGS_INIT "-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard")
set(CMAKE_CXX_FLAGS_INIT "-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard")
set(CMAKE_CROSSCOMPILING_EMULATOR qemu-arm;-cpu;cortex-a9)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(KF4_ARM32 ON)
# -O3 for -O2: map 9's game work took 20.1 ms a vblank for 21.7 on a Vita (docs/port/VITA.md). Both 32-bit builds, so
# that what is tested under qemu is compiled as on the Vita.
set(CMAKE_C_FLAGS_RELWITHDEBINFO "-O3 -g -DNDEBUG" CACHE STRING "")
set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "-O3 -g -DNDEBUG" CACHE STRING "")
