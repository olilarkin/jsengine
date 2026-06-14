add_executable(jsengine_cli
    cli.cpp
)

target_link_libraries(jsengine_cli PRIVATE
    jsengine
)

jsengine_copy_v8_runtime(jsengine_cli)
