add_executable(arc-ex main.cpp)
target_link_libraries(arc-ex PRIVATE fa::core)
set_target_properties(arc-ex PROPERTIES OUTPUT_NAME "arc-ex")

# arc.groups next to the binary: one of the places arc-ex reads it from, so a
# build directory behaves like an installation.
add_custom_command(TARGET arc-ex POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${PROJECT_SOURCE_DIR}/data/arc.groups $<TARGET_FILE_DIR:arc-ex>/arc.groups)
