# add_llvm_library(cfg_plugin MODULE CFGPlugin.cpp PLUGIN_TOOL clang)

# if(LLVM_ENABLE_PLUGINS AND (WIN32 OR CYGWIN))
#   set(LLVM_LINK_COMPONENTS
#     Support
#   )
#   clang_target_link_libraries(FreeNullCheck PRIVATE
#     clangAST
#     clangBasic
#     clangFrontend
#     )
# endif()
# If we don't need RTTI or EH, there's no reason to export anything
# from the plugin.

# =======offical=========
if( NOT MSVC ) # MSVC mangles symbols differently, and
               # ExtractFunctionPrototypes.export contains C++ symbols.
  if( NOT LLVM_REQUIRES_RTTI )
    if( NOT LLVM_REQUIRES_EH )
      set(LLVM_EXPORTED_SYMBOL_FILE ${CMAKE_CURRENT_SOURCE_DIR}/ExtractFunctionPrototypes.exports)
    endif()
  endif()
endif()

add_llvm_library(ExtractFunctionPrototypes MODULE ExtractFunctionPrototypes.cpp PLUGIN_TOOL clang)

if(LLVM_ENABLE_PLUGINS AND (WIN32 OR CYGWIN))
  set(LLVM_LINK_COMPONENTS
    Support
  )
  clang_target_link_libraries(ExtractFunctionPrototypes PRIVATE
    clangAST
    clangBasic
    clangFrontend
    )
endif()

# =======user============
# add_llvm_library(ExtractFunctionPrototypes MODULE
#   ExtractFunctionPrototypes.cpp
#   PLUGIN_TOOL clang
# )

# # 强制禁用优化并生成调试符号
# target_compile_options(ExtractFunctionPrototypes PRIVATE
#   -O0        # 禁用所有优化
#   -g3        # 生成最大调试信息
#   -fno-inline # 禁止函数内联
# )

# # 确保符号导出（对动态库插件关键）
# set_target_properties(ExtractFunctionPrototypes PROPERTIES
#   CXX_VISIBILITY_PRESET hidden
#   VISIBILITY_INLINES_HIDDEN OFF
# )

# clang_target_link_libraries(ExtractFunctionPrototypes PRIVATE
#   clangAnalysisFlowSensitive
#   clangAST
#   clangStaticAnalyzerCore
#   clangStaticAnalyzerFrontend
#   )