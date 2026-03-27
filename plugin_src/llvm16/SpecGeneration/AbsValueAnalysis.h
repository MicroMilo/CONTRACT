/*
 * AbsValueAnalysis.h
 *
 * 主头文件，包含抽象值分析的所有组件
 */

#ifndef ABS_VALUE_ANALYSIS_H
#define ABS_VALUE_ANALYSIS_H

#include "clang/AST/Decl.h"
#include "clang/AST/Stmt.h"
#include "clang/Frontend/ASTConsumers.h"
#include <map>
#include <set>
#include <string>
#include "clang/Analysis/CFG.h"

 // ============================================================================
 // 基础类型和枚举
 // ============================================================================
#include "Types.h"

// ============================================================================
// 数据结构定义
// ============================================================================
#include "DataStructures.h"

// ============================================================================
// 核心分析类
// ============================================================================
#include "Analysis.h"

// ============================================================================
// 全局变量和配置
// ============================================================================

namespace absval {

    // 全局配置变量
    std::string LibrarySummaryFile;
    std::string UserDefineSummaryFile;
    std::string FunctionNameNeedAnalyze;
    std::string BugReportFile;
    std::string IndirectCallGraphFile;

    // 全局状态变量
    clang::SourceManager* SM;
    clang::ASTContext* myASTContext;
    clang::ParentMap* FunctionParentMap;
    std::map<std::string, std::string> FunctionPrototypeMapping;

    // 全局映射和存储
    std::map<std::string, FunctionSummary> LibraryEffectMapping;
    std::map<std::string, FunctionSummary> FunctionResultMapping;
    std::map<std::string, std::string> Actual2SpecName;
    FunctionSummary currentFunctionSummary;
    FunctionModelStore LibraryFunctionModels;

    // 全局集合
    // extern std::set<std::string> GlobalVarSet;
    std::set<std::string> ModifiedVariableSet;

    // 当前分析状态
    clang::FunctionDecl* AnalysingFD;
    std::string AnalysingFunctionQualifiedName;

    std::set<const clang::Stmt*> ExitStmts;
    std::set<const clang::CFGBlock*> ExitPredBlocks;

    const std::string ReturnSentinel = "retVal";
    bool debug = false;
    int ReturnID = 0;

} // namespace absval

// ============================================================================
// 工具函数
// ============================================================================
#include "Utils.h"

#endif // ABS_VALUE_ANALYSIS_H
