cmake_minimum_required(VERSION 3.18)
project(bifrost VERSION 1.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)

set(BIFROST_CORE_SRCS
    src/registry.c
    src/handle_map.c
    src/telemetry.c
    src/spoof_extensions.c
    src/afbc_tbdr.c
    src/bcn_cpu_ref.c
    src/bcn_transcode.c
    src/spirv_patch.c
    src/layer_entry.c
)

# Android 15-17 16 KB ELF Page-Size Alignment & Congruence Flags
set(BIFROST_16KB_LINK_FLAGS
    "-Wl,-z,max-page-size=16384"
    "-Wl,-z,common-page-size=16384"
    "-Wl,--no-undefined"
)

# 1. Official Android APK jniLibs Bundled Vulkan Layer (`libVkLayer_bifrost.so`)
add_library(VkLayer_bifrost SHARED ${BIFROST_CORE_SRCS})
target_compile_options(VkLayer_bifrost PRIVATE -O3 -fvisibility=hidden -Wall -Wextra)
target_link_options(VkLayer_bifrost PRIVATE
    ${BIFROST_16KB_LINK_FLAGS}
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/vk_layer.map"
)
target_link_libraries(VkLayer_bifrost PRIVATE dl m c)

# 2. Android 17-Safe Direct Vulkan Shim (`libvkshim.so`) — Full 232+ Symbol Export Surface
add_library(vkshim SHARED ${BIFROST_CORE_SRCS} src/vkshim_entry.c)
target_compile_options(vkshim PRIVATE -O3 -fvisibility=hidden -Wall -Wextra)
target_link_options(vkshim PRIVATE
    ${BIFROST_16KB_LINK_FLAGS}
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/vkshim.map"
)
target_link_libraries(vkshim PRIVATE dl m c)

# 3. Hardware Probe & 10-Stage Live GPU Certification Harness (`bifrost_bench`)
add_executable(bifrost_bench
    src/tools/bifrost_bench.c
    src/bcn_cpu_ref.c
    src/spirv_patch.c
    src/telemetry.c
)
target_compile_options(bifrost_bench PRIVATE -O2 -Wall -Wextra)
target_link_libraries(bifrost_bench PRIVATE dl m c)
