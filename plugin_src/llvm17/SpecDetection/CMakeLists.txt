set(LLVM_LINK_COMPONENTS
  Support
)

# 添加 nlohmann/json 依赖
find_package(nlohmann_json QUIET)
if(NOT nlohmann_json_FOUND)
  # 如果找不到系统安装的版本，使用 FetchContent
  include(FetchContent)
  FetchContent_Declare(
    nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.11.2/json.tar.xz
    URL_HASH SHA256=8c4b26bf4b422252e13f332bc5e388ec0ab5c3443d24399acb675e68278d341f 
  )
  FetchContent_MakeAvailable(nlohmann_json)
endif()

# 创建共享库
add_clang_library(StringBasedChecker MODULE
  StringBasedChecker.cpp

  DEPENDS
  intrinsics_gen
)

# 链接 nlohmann_json
if(TARGET nlohmann_json::nlohmann_json)
  target_link_libraries(StringBasedChecker PRIVATE nlohmann_json::nlohmann_json)
else()
  target_link_libraries(StringBasedChecker PRIVATE nlohmann_json)
endif()

# 设置包含目录
target_include_directories(StringBasedChecker PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
)

# 设置编译选项
if(MSVC)
  target_compile_options(StringBasedChecker PRIVATE /W4)
else()
  target_compile_options(StringBasedChecker PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# 确保在 Debug 模式下包含调试信息
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
  target_compile_definitions(StringBasedChecker PRIVATE DEBUG_MODE=1)
endif()

# 设置输出目录
set_target_properties(StringBasedChecker PROPERTIES
  LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib
)

# 安装规则
install(TARGETS StringBasedChecker
  LIBRARY DESTINATION lib
  RUNTIME DESTINATION lib
)

# 安装头文件
install(FILES
  StringBasedState.h
  StringBasedSpec.h
  DESTINATION include/clang/examples/SpecDetection
)
set(CMAKE_BUILD_TYPE Debug)
