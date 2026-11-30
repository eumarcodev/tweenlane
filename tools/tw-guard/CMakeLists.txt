add_library(tw_guard_decision STATIC decision.cpp)
target_include_directories(tw_guard_decision PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(tw_guard_decision PRIVATE tweenlane_warnings)

add_executable(tw-guard main.cpp sensors.cpp)
target_link_libraries(tw-guard PRIVATE
  tw_guard_decision tw_common tweenlane_warnings dxgi pdh psapi)
