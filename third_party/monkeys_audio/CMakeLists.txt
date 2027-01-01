# The SDK's Visual Studio MACLib static library, without MACDll or the CLI.
file(GLOB mac_sources CONFIGURE_DEPENDS Shared/*.cpp MACLib/*.cpp MACLib/Old/*.cpp)
add_library(maclib STATIC ${mac_sources})
target_include_directories(maclib SYSTEM PUBLIC Shared MACLib)
target_compile_definitions(maclib PRIVATE PLATFORM_WINDOWS _LIB)
target_compile_options(maclib PRIVATE /W0 /Gy /Gw $<$<CONFIG:Release>:/O2>)
