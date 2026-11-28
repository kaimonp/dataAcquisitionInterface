# Pipeline integration tests: Modules A -> B -> C -> D -> E -> F against a live TestTarget.
# Test-only: the module libraries stay independent; only this executable links them together.
cmake_minimum_required(VERSION 3.21)

add_executable(PipelineTests PipelineTests.cpp)
target_link_libraries(PipelineTests PRIVATE dai_process dai_memory dai_acquisition dai_interpretation dai_scheduling dai_transport
    dai_test_support)
add_dependencies(PipelineTests TestTarget)
add_test(NAME PipelineTests COMMAND PipelineTests)
