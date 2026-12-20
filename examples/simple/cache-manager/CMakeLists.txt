add_subdirectory(${PROJECT_SOURCE_DIR}/vendor/ax ${PROJECT_BINARY_DIR}/vendor/ax)

add_library(cache-manager cache.c provider.c)
target_include_directories(cache-manager PUBLIC .)
target_link_libraries(cache-manager PUBLIC vendor::ax)
