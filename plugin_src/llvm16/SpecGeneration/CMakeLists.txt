add_llvm_library(spec_gen MODULE
  SpecGen.cpp
  PLUGIN_TOOL clang
)

# 强制禁用优化并生成调试符号
target_compile_options(spec_gen PRIVATE
  -O0        # 禁用所有优化
  -g3        # 生成最大调试信息
  -fno-inline # 禁止函数内联
)

# 确保符号导出（对动态库插件关键）
set_target_properties(spec_gen PROPERTIES
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN OFF
)

include(FetchContent)
FetchContent_Declare(
  nlohmann_json
  GIT_REPOSITORY https://github.com/nlohmann/json.git
  GIT_TAG v3.12.0
)
FetchContent_MakeAvailable(nlohmann_json)

target_link_libraries(spec_gen PRIVATE
  clangAST
  clangFrontend
  clangAnalysisFlowSensitive  # 确保为动态库
  nlohmann_json::nlohmann_json # 链接到 nlohmann_json 目标
)

# clang_target_link_libraries(spec_gen PRIVATE
#   clangAnalysisFlowSensitive
#   clangAST
#   clangStaticAnalyzerCore
#   clangStaticAnalyzerFrontend
#   )