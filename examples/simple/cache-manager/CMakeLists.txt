add_library(cache-manager cache.c provider.c)
target_include_directories(cache-manager PUBLIC .)
target_compile_definitions(cache-manager PUBLIC SLOT_SIZE=1048576)
