#include "clang/Frontend/FrontendPluginRegistry.h"
#include "clang/AST/AST.h"
#include "clang/AST/ASTConsumer.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Sema/Sema.h"
#include "clang/Analysis/CFG.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/ADT/DenseMap.h"
#include "llvm/Support/Casting.h"

#include <queue>
#include <string>
#include <stack>
#include <vector>
#include <tuple>
#include <set>
#include <algorithm>

#include "clang/AST/Expr.h"
#include "clang/Basic/SourceManager.h"
#include "AbsValueAnalysis.h"
#include <map>
#include <set>
#include <nlohmann/json.hpp>

using namespace clang;
using namespace llvm;

using json = nlohmann::json;

// ============================================================================
// 1. INTERFACE DEFINITIONS
// ============================================================================

namespace absval {
  // --- PathSensitiveAnalysis Interface (V6) ---
  class PathSensitiveAnalysis {
  public:
    virtual ~PathSensitiveAnalysis() = default;

    virtual std::unique_ptr<AnalysisState> createInitialState() = 0;
    virtual bool processStatement(const Stmt* S, AnalysisState* state) = 0;

    // MERGE is back. This is called by the walker at join points when all
    // predecessor paths have arrived.
    virtual std::unique_ptr<AnalysisState> mergeStates(
      const std::vector<const AnalysisState*>& incomingStates) = 0;
    virtual std::unique_ptr<AnalysisState> mergeStatesBackward(
      const std::vector<const AnalysisState*>& incomingStates, bool isSwitchCase = false) = 0;

    virtual void transferBranch(bool Branch, const Stmt* Cond,
      FunctionContextLattice& L) {
    }
  };

  void applyStateToVariable(const std::string& baseVarName,
    const std::string& scope,
    FunctionContextLattice& L, const AssertionBlock& assertionsToApply) {
    // print args
  // llvm::outs() << "applyStateToVariable: baseVarName = '" << baseVarName
  // << "', scope = '" << scope << "'\n";

    std::string finalVarName = baseVarName;

    // // 情况 1: scope 是 "*this"，表示要对 baseVarName 指向的内存进行操作。
    // // e.g., baseVarName="p", scope="*this" -> 最终目标是 "*p"。
    // if (scope == "*this") {
    //   // 如果 baseVarName 已经是地址形式（如 "&x"），我们只取其变量部分 "x"。
    //   if (!baseVarName.empty() && baseVarName[0] == '&') {
    //     finalVarName = baseVarName.substr(1);
    //   }
    //   else {
    //     // 否则，我们假定它是一个指针，并在前面加上解引用符号 '*'。
    //     finalVarName = "*" + baseVarName;
    //   }
    // }
    // // 情况 2: scope 是 "this"，表示要对 baseVarName 本身进行操作。
    // // e.g., baseVarName="p", scope="this" -> 最终目标是 "p"。
    // else if (scope == "this") {
    //   finalVarName = baseVarName;
    // }
    // // 情况 3: scope 包含字段访问 (e.g., "this->field", "this.field")。
    // // e.g., baseVarName="p", scope="this->field" -> 最终目标是 "p->field"。
    // else if (scope.rfind("this->", 0) == 0) {
    //   std::string fieldPart = scope.substr(5); // 提取 "->field" 部分
    //   finalVarName = baseVarName + fieldPart;
    // }
    // // C++ 中 a.b 和 a->b 在 AST 中会被清晰区分，但为保持健壮性，同时处理点号。
    // else if (scope.rfind("this.", 0) == 0) {
    //   std::string fieldPart = scope.substr(4); // 提取 ".field" 部分
    //   finalVarName = baseVarName + fieldPart;
    // }
    // // 如果 scope 是无法识别的格式，则不进行任何操作。
    // else {
    //   return;
    // }

    // llvm::outs() << " finalvarname is : " << finalVarName << "\n";
    // llvm::outs() << baseVarName << "\n";

    // 如果最终计算出的变量名非空，就更新其状态。
    if (!finalVarName.empty()) {
      // llvm::outs() << "  > Applying state to '" << finalVarName << "' (Base: '"
      //   << baseVarName << "', Scope: '" << scope << "')\n";
      L.setVarState(finalVarName, assertionsToApply);
    }
  }

  /**
   * 参考 applyStateToVariable 实现
   */
  std::vector<std::string> applySummaryToVariable2(
    const std::vector<ResultBlock>& resultBlocks,
    const std::string& varName,
    FunctionContextLattice& L) {
    if (resultBlocks.empty() || varName.empty()) {
      return {};
    }

    std::vector<std::string> finalVarNames;

    if (resultBlocks.size() == 1) {
      const ResultBlock& concreteResult = resultBlocks[0];

      for (const auto& effect_pair : concreteResult.effect) {
        const std::string& formalKey = effect_pair.first;
        const AssertionBlock& assertions = effect_pair.second;

        // 调用辅助函数，将形式化的 key (`formalKey`) 和实际的变量名 (`varName`) 结合，
        // 并应用状态更新。
        // 这里的 `varName` 扮演了摘要中 "this" 的角色。
        std::size_t pos = -1;
        if ((pos = formalKey.find("->", 0)) != std::string::npos) {
          applyStateToVariable(varName + formalKey.substr(pos), "", L, assertions);
          finalVarNames.push_back(varName + formalKey.substr(pos));
        }
        else if ((pos = formalKey.find(".", 0)) != std::string::npos) {
          applyStateToVariable(varName + formalKey.substr(pos), "", L, assertions);
          finalVarNames.push_back(varName + formalKey.substr(pos));
        }
        else if (formalKey[0] == '*') {
          // 如果是 "*this"，则表示对指针解引用的操作。
          applyStateToVariable("*" + varName, "*this", L, assertions);
          finalVarNames.push_back("*" + varName);
        }
        else {
          applyStateToVariable(varName, "this", L, assertions);
          finalVarNames.push_back(varName);
        }
      }
    }
    else {
      return {};
    }
    return finalVarNames;
  }

  void applySummaryToVariable(
    const std::vector<ResultBlock>& resultBlocks,
    const std::string& varName,
    FunctionContextLattice& L) {
    // 如果没有结果或变量名为空，则无需操作。
    if (resultBlocks.empty() || varName.empty()) {
      return;
    }

    // 我们目前只处理确定性的结果，即只有一个 ResultBlock 的情况。
    // 这种情况通常意味着函数的行为是无条件的，或者条件已经在别处被解析。
    if (resultBlocks.size() == 1) {
      const ResultBlock& concreteResult = resultBlocks[0];

      // llvm::outs() << "Applying concrete summary result to variable '" << varName << "'\n";
      // concreteResult.prettyPrint(llvm::outs()); // 用于调试

      // 遍历摘要中定义的所有效果 (effect)。
      for (const auto& effect_pair : concreteResult.effect) {
        const std::string& formalKey = effect_pair.first; // e.g., "this", "*this", "this->field"
        const AssertionBlock& assertions = effect_pair.second;

        // 调用辅助函数，将形式化的 key (`formalKey`) 和实际的变量名 (`varName`) 结合，
        // 并应用状态更新。
        // 这里的 `varName` 扮演了摘要中 "this" 的角色。
        std::size_t pos = -1;
        if ((pos = formalKey.rfind("->", 0)) != std::string::npos) {
          applyStateToVariable(varName, "this->" + formalKey.substr(pos), L, assertions);
        }
        else if ((pos = formalKey.rfind(".", 0)) != std::string::npos) {
          applyStateToVariable(varName, "this." + formalKey.substr(pos), L, assertions);
        }
        else if (formalKey[0] == '*') {
          // 如果是 "*this"，则表示对指针解引用的操作。
          applyStateToVariable(varName, "*this", L, assertions);
        }
        else {
          applyStateToVariable(varName, "this", L, assertions);
        }
      }
    }
    else {
      // 如果有多个 ResultBlock，意味着函数的结果是条件性的 (Unchecked)。
      // 这里的逻辑应该是创建一个 Unchecked 状态，而不是直接应用。
      // 为保持此函数职责单一，我们仅打印一个警告，表示此情况需要由其他逻辑处理。
      // llvm::outs() << "Warning: applySummaryToVariable received multiple result blocks for '"
        // << varName << "'. An Unchecked state should be created.\n";
    }
  }

  // ============================================================================
  // 2. CONCRETE IMPLEMENTATIONS (V6)
  // ============================================================================

  // --- Concrete Analysis Implementation (V6) ---
  class SpecGenAnalysis : public PathSensitiveAnalysis {
    friend class CFGVisitor;
    friend class PathSensitiveWalker;

  private:
    ASTContext& Ctx;

    // Emit an implicit exit result by reusing collectExitEffects (handles *argN and UNDEFINED filtering).
    void emitImplicitExit(FunctionContextLattice& L) {
      ResultBlock result;
      result.id = ReturnID++;
      result.condition.op = "ALWAYS_TRUE";
      collectExitEffects(L, nullptr, result);
      if (!result.effect.empty()) {
        // llvm::outs() << "[emitImplicitExit] Emitting implicit exit result\n";
        // result.prettyPrint(llvm::outs());
        currentFunctionSummary.results.push_back(result);
      }
    }

    int shouldPruneBranch(
      const std::string& varName, const SimplifiedCondition& Result,
      const FunctionContextLattice& L) const {
      VariableRange currentRange = L.getVarRange(varName);

      if (!currentRange.hasLowerBound && !currentRange.hasUpperBound) {
        return -1; // Cannot prune
      }

      switch (Result.Op) {
      case SimpleOp::EQ: {
        if (Result.Val == SimpleValue::ZERO) {
          return !currentRange.contains(llvm::APInt(32, 0, false));
        }
        else if (Result.Val == SimpleValue::RAW_NUMBER) {
          return !currentRange.contains(Result.RawValue);
        }
        else if (Result.Val == SimpleValue::VARIABLE) {
          if (!Result.VariableName.empty()) {
            VariableRange compareVarRange = L.getVarRange(Result.VariableName);
            if (currentRange.hasUpperBound && compareVarRange.hasLowerBound &&
              currentRange.upperBound.slt(compareVarRange.lowerBound)) {
              return true;
            }
            if (currentRange.hasLowerBound && compareVarRange.hasUpperBound &&
              currentRange.lowerBound.sgt(compareVarRange.upperBound)) {
              return true;
            }
          }
        }
        break;
      }
      case SimpleOp::NEQ: {
        if (Result.Val == SimpleValue::VARIABLE) {
          if (!Result.VariableName.empty()) {
            VariableRange compareVarRange = L.getVarRange(Result.VariableName);
            if (currentRange.hasLowerBound && currentRange.hasUpperBound &&
              compareVarRange.hasLowerBound && compareVarRange.hasUpperBound &&
              currentRange.lowerBound == currentRange.upperBound &&
              compareVarRange.lowerBound == compareVarRange.upperBound &&
              currentRange.lowerBound == compareVarRange.lowerBound) {
              return true;
            }
          }
        }
        break;
      }
      case SimpleOp::GT: {
        if (Result.Val == SimpleValue::ZERO) {
          if (currentRange.hasUpperBound && currentRange.upperBound.sle(0)) {
            return true;
          }
        }
        else if (Result.Val == SimpleValue::RAW_NUMBER) {
          if (currentRange.hasUpperBound &&
            currentRange.upperBound.sle(Result.RawValue)) {
            return true;
          }
        }
        else if (Result.Val == SimpleValue::VARIABLE) {
          if (!Result.VariableName.empty()) {
            VariableRange compareVarRange = L.getVarRange(Result.VariableName);
            if (currentRange.hasLowerBound && compareVarRange.hasUpperBound &&
              currentRange.lowerBound.sle(compareVarRange.upperBound)) {
              return true;
            }
          }
        }
        break;
      }
      case SimpleOp::GTE: {
        if (Result.Val == SimpleValue::ZERO) {
          if (currentRange.hasUpperBound && currentRange.upperBound.slt(0)) {
            return true;
          }
        }
        else if (Result.Val == SimpleValue::VARIABLE) {
          if (!Result.VariableName.empty()) {
            VariableRange compareVarRange = L.getVarRange(Result.VariableName);
            if (currentRange.hasLowerBound && compareVarRange.hasUpperBound &&
              currentRange.lowerBound.slt(compareVarRange.upperBound)) {
              return true;
            }
          }
        }
        break;
      }
      case SimpleOp::LT: {
        if (Result.Val == SimpleValue::ZERO) {
          if (currentRange.hasLowerBound && currentRange.lowerBound.sge(0)) {
            return true;
          }
        }
        else if (Result.Val == SimpleValue::VARIABLE) {
          if (!Result.VariableName.empty()) {
            VariableRange compareVarRange = L.getVarRange(Result.VariableName);
            if (currentRange.hasUpperBound && compareVarRange.hasLowerBound &&
              currentRange.upperBound.sge(compareVarRange.lowerBound)) {
              return true;
            }
          }
        }
        break;
      }
      case SimpleOp::LTE: {
        if (Result.Val == SimpleValue::ZERO) {
          if (currentRange.hasLowerBound && currentRange.lowerBound.sgt(0)) {
            return true;
          }
        }
        else if (Result.Val == SimpleValue::VARIABLE) {
          if (!Result.VariableName.empty()) {
            VariableRange compareVarRange = L.getVarRange(Result.VariableName);
            if (currentRange.hasUpperBound && compareVarRange.hasUpperBound &&
              currentRange.upperBound.sgt(compareVarRange.upperBound)) {
              return true;
            }
          }
        }
        break;
      }
      default:
        break;
      }
      return false; // Default: do not prune
    }

    void applyInferredState(const std::string& varName,
      const SimplifiedCondition& Result,
      FunctionContextLattice& L) {
      // llvm::outs() << "Applying inferred state for variable: " << varName
        // << " based on condition: " << opToString(Result.Op) << " "
        // << valueToString(Result.Val, Result.RawValue) << "\n";

      // 根据条件类型推断变量状态
      switch (Result.Op) {
      case SimpleOp::EQ:
        applyEqualityInference(varName, Result, L);
        break;
      case SimpleOp::NEQ:
        applyInequalityInference(varName, Result, L);
        break;
      case SimpleOp::GT:
      case SimpleOp::GTE:
        applyGreaterThanInference(varName, Result, L);
        break;
      case SimpleOp::LT:
      case SimpleOp::LTE:
        applyLessThanInference(varName, Result, L);
        break;
      case SimpleOp::ALWAYS_TRUE:
        // 无条件为真，可以推断变量处于某种确定状态
        applyAlwaysTrueInference(varName, Result, L);
        break;
      default:
        // 对于未知操作符，尝试通用推断
        applyGenericInference(varName, Result, L);
        break;
      }
    }

    /**
     * 处理相等性推断
     */
    void applyEqualityInference(const std::string& varName,
      const SimplifiedCondition& Result,
      FunctionContextLattice& L) {
      // 将变量声明移到 switch 外面
      VariableRange range;

      switch (Result.Val) {
      case SimpleValue::NULL_PTR:
        // var == nullptr
        L.setVarPointerState(varName, PointerValueState::NULL_PTR);
        L.setVarMemoryState(varName, MemoryValueState::UNDEFINED);
        L.setVarAllocationType(varName, AllocationType::UNDEFINED);
        break;
      case SimpleValue::ZERO:
        // var == 0
        L.setVarMemoryState(varName, MemoryValueState::INIT);
        range = FunctionContextLattice::createRangeFromCondition(SimpleOp::EQ, Result.RawValue);
        L.setVarRange(varName, range);
        break;
      case SimpleValue::END_OF_FILE:
        // var == -1 (EOF)
        L.setVarMemoryState(varName, MemoryValueState::INIT);
        break;
      case SimpleValue::RAW_NUMBER:
        // var == specific_number
        L.setVarMemoryState(varName, MemoryValueState::INIT);
        range = FunctionContextLattice::createRangeFromCondition(SimpleOp::EQ, Result.RawValue);
        L.setVarRange(varName, range);
        break;
      default:
        break;
      }
    }

    /**
     * 处理不等性推断
     */
    void applyInequalityInference(const std::string& varName,
      const SimplifiedCondition& Result,
      FunctionContextLattice& L) {
      switch (Result.Val) {
      case SimpleValue::NULL_PTR:
        // var != nullptr
        L.setVarPointerState(varName, PointerValueState::VALID);
        break;
      case SimpleValue::ZERO:
        // var != 0
        L.setVarMemoryState(varName, MemoryValueState::INIT);
        break;
      case SimpleValue::END_OF_FILE:
        // var != -1
        L.setVarMemoryState(varName, MemoryValueState::INIT);
        break;
      case SimpleValue::RAW_NUMBER:
        // var != specific_number
        L.setVarMemoryState(varName, MemoryValueState::INIT);
        break;
      default:
        break;
      }
    }

    /**
     * 处理大于比较推断
     */
    void applyGreaterThanInference(const std::string& varName,
      const SimplifiedCondition& Result,
      FunctionContextLattice& L) {
      VariableRange range;
      switch (Result.Val) {
      case SimpleValue::ZERO:
        // var > 0
        L.setVarMemoryState(varName, MemoryValueState::INIT);
        range = FunctionContextLattice::createRangeFromCondition(SimpleOp::GT, Result.RawValue);
        L.setVarRange(varName, range);
        break;
      case SimpleValue::END_OF_FILE:
        // var > -1
        L.setVarMemoryState(varName, MemoryValueState::INIT);
        break;
      case SimpleValue::RAW_NUMBER:
        // var > specific_number
        L.setVarMemoryState(varName, MemoryValueState::INIT);
        range = FunctionContextLattice::createRangeFromCondition(SimpleOp::GT, Result.RawValue);
        L.setVarRange(varName, range);
        break;
      default:
        break;
      }
    }

    /**
     * 处理小于比较推断
     * @todo add equality case
     */
    void applyLessThanInference(const std::string& varName,
      const SimplifiedCondition& Result,
      FunctionContextLattice& L) {
      VariableRange range;
      switch (Result.Val) {
      case SimpleValue::ZERO:
        // var < 0
        L.setVarMemoryState(varName, MemoryValueState::INIT);
        range = FunctionContextLattice::createRangeFromCondition(SimpleOp::LT, Result.RawValue);
        L.setVarRange(varName, range);
        break;
      case SimpleValue::RAW_NUMBER:
        // var < specific_number
        L.setVarMemoryState(varName, MemoryValueState::INIT);
        range = FunctionContextLattice::createRangeFromCondition(SimpleOp::LT, Result.RawValue);
        L.setVarRange(varName, range);
        break;
      default:
        break;
      }
    }

    static VariableRange createRangeFromCondition(SimpleOp op, const llvm::APInt& value) {
      VariableRange range;

      switch (op) {
      case SimpleOp::EQ:
        range.hasLowerBound = true;
        range.hasUpperBound = true;
        range.lowerBound = value;
        range.upperBound = value;
        range.isExclusiveLower = false;
        range.isExclusiveUpper = false;
        break;

      case SimpleOp::NEQ:
        // != 0 可以表示为 (-∞, 0) ∪ (0, +∞)
        // 这里我们简化为 (-∞, +∞)，因为我们的区间系统不支持不连续区间
        break;

      case SimpleOp::GT:
        range.hasLowerBound = true;
        range.lowerBound = value;
        range.isExclusiveLower = true;
        break;

      case SimpleOp::GTE:
        range.hasLowerBound = true;
        range.lowerBound = value;
        range.isExclusiveLower = false;
        break;

      case SimpleOp::LT:
        range.hasUpperBound = true;
        range.upperBound = value;
        range.isExclusiveUpper = true;
        break;

      case SimpleOp::LTE:
        range.hasUpperBound = true;
        range.upperBound = value;
        range.isExclusiveUpper = false;
        break;

      default:
        break;
      }

      return range;
    }
    /**
     * 处理无条件为真的推断
     */
    void applyAlwaysTrueInference(const std::string& varName,
      const SimplifiedCondition& Result,
      FunctionContextLattice& L) {
      // 如果条件无条件为真，可以推断变量处于某种确定状态
      // 例如：if (true) 或者 if (1)
      // 这里可以根据上下文推断，暂时标记为已检查状态
      L.setVarMemoryState(varName, MemoryValueState::INIT);
    }

    /**
     * 通用推断逻辑
     */
    void applyGenericInference(const std::string& varName,
      const SimplifiedCondition& Result,
      FunctionContextLattice& L) {
      // 对于无法具体推断的情况，可以标记为已检查
      // 或者根据变量类型进行基本推断
      // llvm::outs() << "Applying generic inference for variable: " << varName
        // << " with condition: " << opToString(Result.Op) << "\n";

      /**
       * @todo
       */
    }

    /**
     * 处理单一结果的情况
    */
    void applySingleResult(const std::string& varName,
      const ResultBlock& block,
      const UncheckedStateInfo& unchecked,
      FunctionContextLattice& L) {
      // llvm::outs() << "Updating variable state for: " << varName
        // << " with condition: " << block.condition.op << " "
        // << block.condition.value << "\n";

      // 应用所有效果
      for (const auto& effect_pair : block.effect) {
        const std::string& effectKey = effect_pair.first;
        std::string actualName = resolveActualName(effectKey, unchecked.formal2actual);

        // 包装为 vector
        std::vector<ResultBlock> resultBlocks;
        auto newB = block.findResultBlockByName(effectKey);
        if (newB.id != -1) {
          resultBlocks.push_back(newB);
          applySummaryToVariable(resultBlocks, actualName, L);
        }
      }

      // 状态消除：从未检查映射中移除已处理的变量
      // 注意：这里需要谨慎处理，因为可能有多个条件影响同一个变量
      L.UncheckedMapping.erase(varName);
      // L.setVarPointerState(varName, PointerValueState::UNDEFINED);
    }

    void applyConditionResult(const std::string& varName,
      const SimplifiedCondition& Result,
      FunctionContextLattice& L) {
      auto it = L.UncheckedMapping.find(varName);
      if (it == L.UncheckedMapping.end() || it->second.resultBlocks.empty()) {
        applyInferredState(varName, Result, L);
        return;
      }
      // llvm::outs() << "applyConditionResult-not-null: varName: " << varName << ", Result: " << opToString(Result.Op) << " " << valueToString(Result.Val, Result.RawValue) << "\n";
      // print UncheckedMapping (path-local)
      for (const auto& [key, value] : L.UncheckedMapping) {
        // llvm::outs() << "UncheckedMapping: " << key << " -> " << value.resultBlocks.size() << "\n";
        for (const auto& block : value.resultBlocks) {
          // llvm::outs() << "  Block: " << block.condition.op << " " << block.condition.value << "\n";
        }
      }

      UncheckedStateInfo& unchecked = it->second;

      // 将分析结果转换为目标 string 结构
      Condition finalResult;
      if (Result.Op == SimpleOp::ALWAYS_TRUE) {
        finalResult.op = opToString(Result.Op);
        finalResult.value = "";
      }
      else if (Result.Op != SimpleOp::UNKNOWN) {
        finalResult.op = opToString(Result.Op);
        finalResult.value = valueToString(Result.Val, Result.RawValue);
      }
      else {
        finalResult.op = "UNKNOWN";
        finalResult.value = "UNKNOWN";
        return; // 无法识别的条件，直接返回
      }

      // 判断条件兼容性：块条件应当是分支条件的“子集”（更严格）
      auto isZeroLike = [](const std::string& v) {
        return v == "ZERO" || v == "0";
        };
      auto isNullLike = [](const std::string& v) {
        return v == "NULL" || v == "null";
        };
      auto compatible = [&](const Condition& branch, const Condition& spec) -> bool {
        // ALWAYS_TRUE: 分支无约束 -> 任何更严格的 spec 都兼容
        if (branch.op == "ALWAYS_TRUE") return true;
        // 指针 VALID 等价于 NEQ NULL
        auto isValidLike = [](const std::string& v) {
          return v == "VALID" || v == "valid";
          };
        // 值域需一致（数值域：ZERO；指针域：NULL）。空值仅与空值匹配
        const bool branchZero = isZeroLike(branch.value);
        const bool specZero = isZeroLike(spec.value);
        const bool branchNull = isNullLike(branch.value);
        const bool specNull = isNullLike(spec.value);
        const bool specValid = isValidLike(spec.value);
        const bool bothEmpty = branch.value.empty() && spec.value.empty();
        const bool numericDomain = branchZero && specZero;
        const bool pointerDomainNull = branchNull && specNull;
        if (!(numericDomain || pointerDomainNull || bothEmpty)) return false;

        // 完全相等
        if (branch.op == spec.op && branch.value == spec.value) return true;

        // 数值域：定义偏序（spec ⊆ branch）
        if (numericDomain) {
          if (branch.op == "EQ") return false; // 只匹配相等，上面已处理
          if (branch.op == "NEQ") {
            return (spec.op == "GT" || spec.op == "LT" || spec.op == "NEQ");
          }
          if (branch.op == "GT") return spec.op == "GT";
          if (branch.op == "GTE") return (spec.op == "GT" || spec.op == "EQ" || spec.op == "GTE");
          if (branch.op == "LT") return spec.op == "LT";
          if (branch.op == "LTE") return (spec.op == "LT" || spec.op == "EQ" || spec.op == "LTE");
          if (branch.op == "ALWAYS_TRUE") return true;
          return false;
        }

        // 指针域（处理 NULL/VALID 判定）
        if (pointerDomainNull || specValid) {
          // NEQ NULL 等价于 VALID
          if (specValid) {
            return (branch.op == "NEQ" && branch.value == "NULL");
          }
          if (branch.op == "EQ") return spec.op == "EQ";
          if (branch.op == "NEQ") return spec.op == "NEQ";
          if (branch.op == "ALWAYS_TRUE") return true;
          return branch.op == spec.op; // 其他未知组合保守为严格相等
        }

        // 其他域：仅严格相等
        return false;
        };

      // 扫描 Uncheck Mapping，更新状态，进行状态消除（使用兼容匹配）
      std::vector<ResultBlock> matchingBlocks;
      for (const ResultBlock& block : unchecked.resultBlocks) {
        if (compatible(finalResult, block.condition)) {
          matchingBlocks.push_back(block);
        }
      }

      // 二次匹配：支持新样式条件（op 为 "*<actual>..."，value 为 NULL/VALID），直接用实际变量名
      if (matchingBlocks.empty()) {
        // 从 Result 推导目标值：EQ NULL -> NULL；NEQ NULL -> VALID；其他不处理
        std::string targetVal = "";
        if (finalResult.op == "EQ" && isNullLike(finalResult.value)) targetVal = "NULL";
        else if (finalResult.op == "NEQ" && isNullLike(finalResult.value)) targetVal = "VALID";

        if (!targetVal.empty()) {
          // 构造以实际名为基的匹配键：*varName 或 *base->field
          std::string base = varName;
          std::string fieldPart = "";
          size_t pos;

          bool hasStar = false;
          if (!base.empty() && base[0] == '*') { base = base.substr(1); hasStar = true; }
          if ((pos = base.find("->")) != std::string::npos) { fieldPart = base.substr(pos); base = base.substr(0, pos); }
          else if ((pos = base.find('.')) != std::string::npos) { fieldPart = base.substr(pos); base = base.substr(0, pos); }
          std::string actualKey = hasStar ? "*" + base + fieldPart : base + fieldPart; // e.g., *p, *p->field

          for (const ResultBlock& block : unchecked.resultBlocks) {
            if (block.condition.op == actualKey) {
              auto eqNoCase = [](const std::string& a, const std::string& b) {
                if (a.size() != b.size()) return false; for (size_t i = 0;i < a.size();++i) { if (std::tolower(a[i]) != std::tolower(b[i])) return false; } return true; };
              if (eqNoCase(block.condition.value, targetVal)) {
                matchingBlocks.push_back(block);
              }
            }
          }
        }
      }

      // 根据匹配结果数量进行不同处理
      if (matchingBlocks.size() == 1) {
        // 单一匹配：直接应用状态
        applySingleResult(varName, matchingBlocks[0], unchecked, L);
      }
      else if (matchingBlocks.size() > 1) {
        // llvm::outs() << "Multiple conditions for variable: " << varName
          // << ", need further analysis.\n";
      }
      else {
        // 无匹配：记录日志
        // llvm::outs() << "No valid conditions found for variable: " << varName
          // << " with condition: " << finalResult.op << " " << finalResult.value << "\n";
      }
    }

    // getVarStringFromExpr moved to Utils.h as inline

    void handleLogicalOperator(const BinaryOperator* BO, bool Branch,
      FunctionContextLattice& L) {
      BinaryOperator::Opcode Opc = BO->getOpcode();
      const Expr* LHS = BO->getLHS();
      const Expr* RHS = BO->getRHS();

      // print
      // llvm::outs() << "LHS in logical operator: " << getVarStringFromExpr(LHS) << "\n";
      // llvm::outs() << "RHS in logical operator: " << getVarStringFromExpr(RHS) << "\n";
      // llvm::outs() << "Opc: " << Opc << "\n";
      // llvm::outs() << "Branch: " << Branch << "\n";
      // llvm::outs() << "========\n";

      if (Opc == BO_LAnd) {
        if (Branch) {
          transferBranch(true, LHS, L);
          transferBranch(true, RHS, L);
        }
        else {
          // For ! (A && B), we can't decide which one is false.
          // So we explore both possibilities conservatively.
          // This part could be improved with more sophisticated logic.
          transferBranch(false, LHS, L);
          transferBranch(false, RHS, L);
        }
      }
      else if (Opc == BO_LOr) {
        if (Branch) {
          // For (A || B), we can't decide which one is true.
          transferBranch(true, LHS, L);
          transferBranch(true, RHS, L);
        }
        else {
          // For ! (A || B) -> !A && !B
          transferBranch(false, LHS, L);
          transferBranch(false, RHS, L);
        }
      }
    }

    void collectExitEffects(FunctionContextLattice& L,
      const Expr* ReturnValueExpr,
      ResultBlock& out);
    void handleDeclStmt(const DeclStmt* DS, FunctionContextLattice& L);
    void handleBinaryOperator(const BinaryOperator* BO, FunctionContextLattice& L);
    void handleLibrary4CallExpr(std::string VD, const CallExpr* CE,
      FunctionContextLattice& L);
    ResultBlock handleReturnStmt(const ReturnStmt* RT, FunctionContextLattice& L);

    /**
     * @brief Helper to get the name of a variable being defined in a statement.
     * Returns an empty string if the statement is not a definition.
     * Now handles declarations, assignments, and increment/decrement operators.
     */
    std::string getDefinedVarName(const Stmt* S) {
      if (const auto* DS = dyn_cast<DeclStmt>(S)) {
        if (auto* VD = dyn_cast_or_null<VarDecl>(DS->getSingleDecl())) {
          return VD->getNameAsString();
        }
      }
      else if (const auto* BO = dyn_cast<BinaryOperator>(S)) {
        if (BO->isAssignmentOp()) {
          return getVarStringFromExpr(BO->getLHS());
        }
      }
      else if (const auto* UO = dyn_cast<UnaryOperator>(S)) {
        return getVarStringFromExpr(UO->getSubExpr());
      }
      return "";
    }

    /**
     * @brief If the expression is just a simple variable reference, return its name.
     * Otherwise, return an empty string. Used to handle `x = y` propagation.
     */
    std::string getSingleVarFromExpr(const Expr* E) {
      if (!E) return "";
      E = E->IgnoreCasts();
      if (const auto* DRE = dyn_cast<DeclRefExpr>(E)) {
        return DRE->getDecl()->getNameAsString();
      }
      return "";
    }

    // --- Backward Analysis Helpers ---

    static PointerValueState stringToPointerState(const std::string& s) {
      // use upper case to compare
      std::string s_upper = s;
      std::transform(s_upper.begin(), s_upper.end(), s_upper.begin(), ::toupper);
      if (s_upper == "VALID") return PointerValueState::VALID;
      if (s_upper == "NULL") return PointerValueState::NULL_PTR;
      if (s_upper == "UNCHECKED") return PointerValueState::UNCHECKED;
      return PointerValueState::UNDEFINED;
    }

    static MemoryValueState stringToMemoryState(const std::string& s) {
      std::string s_upper = s;
      std::transform(s_upper.begin(), s_upper.end(), s_upper.begin(), ::toupper);
      if (s_upper == "INIT") return MemoryValueState::INIT;
      return MemoryValueState::UNDEFINED;
    }

    static AllocationType stringToAllocationType(const std::string& s) {
      std::string s_upper = s;
      std::transform(s_upper.begin(), s_upper.end(), s_upper.begin(), ::toupper);
      if (s_upper == "HEAP") return AllocationType::HEAP;
      if (s_upper == "STACK") return AllocationType::STACK;
      return AllocationType::UNDEFINED;
    }

    /**
     * @brief Applies an AssertionBlock (from a callee's requires) to a variable
     * in the current analysis lattice.
     */
    void applyAssertionsToLattice(const std::string& varName,
      const AssertionBlock& block,
      FunctionContextLattice& L) {
      // llvm::outs() << "applyAssertionsToLattice, varName: " << varName << ", block: \n";
      for (const auto& assertion : block.assertions) {
        // llvm::outs() << "assertion: " << assertion.dimension << " " << assertion.state << "\n";
        if (assertion.dimension == "PointerStatus") {
          L.setVarPointerState(varName, stringToPointerState(assertion.state));
        }
        else if (assertion.dimension == "MemoryStatus") {
          L.setVarMemoryState(varName, stringToMemoryState(assertion.state));
        }
        else if (assertion.dimension == "AllocationType") {
          L.setVarAllocationType(varName, stringToAllocationType(assertion.state));
        }
      }
    }


    void exportRequiresFromLattice(const FunctionContextLattice& L) {
      if (!AnalysingFD) return;

      std::set<std::string> allVarsInLattice;
      for (const auto& pair : L.PointerValueStateMapping) allVarsInLattice.insert(pair.first);
      for (const auto& pair : L.MemoryValueStateMapping) allVarsInLattice.insert(pair.first);
      for (const auto& pair : L.PointerAllocationTypeMapping) allVarsInLattice.insert(pair.first);

      for (const std::string& key : allVarsInLattice) {
        std::string baseVar = key;
        std::string fieldPart = "";
        size_t pos;

        if ((pos = key.find("->")) != std::string::npos) {
          baseVar = key.substr(0, pos);
          fieldPart = key.substr(pos);
        }
        if ((pos = baseVar.find(".")) != std::string::npos) {
          baseVar = baseVar.substr(0, pos);
          fieldPart = baseVar.substr(pos) + fieldPart;
        }

        auto it = Actual2SpecName.find(baseVar);
        if (it != Actual2SpecName.end()) {
          std::string formalParamName = it->second + fieldPart;
          AssertionBlock paramReqs = L.getVarStateAsAssertionBlock(key);

          if (!paramReqs.assertions.empty()) {
            AssertionBlock cleanReqs;
            for (const auto& assertion : paramReqs.assertions) {
              if (assertion.state != "UNDEFINED") {
                cleanReqs.assertions.push_back(assertion);
              }
            }
            if (!cleanReqs.assertions.empty()) {
              currentFunctionSummary.requires[formalParamName] = cleanReqs;
            }
          }
        }
      }
    }

  public:
    explicit SpecGenAnalysis(ASTContext& context) : Ctx(context) {}

    std::unique_ptr<AnalysisState> createInitialState() override {
      return std::make_unique<FunctionContextLattice>();
    }

    /**
     * @brief (Refactored for Backward Analysis) Scans a statement and its
     * children to generate requirements (preconditions) based on variable usage,
     * updating the dataflow lattice directly.
     *
     * @param S The statement to analyze.
     * @param L The current dataflow state lattice to be updated.
     */
    void generateRequiresFromStmt(const Stmt* S, FunctionContextLattice& L) {
      if (!S) return;
      // parenExpr
      if (const auto* parenExpr = dyn_cast<ParenExpr>(S)) {
        generateRequiresFromStmt(parenExpr->getSubExpr(), L);
        return;
      }


      // --- 1. Pointer Dereference/Member Access Analysis ---
      // If we see `*p` or `p->f`, we generate a requirement that `p` must be a
      // valid pointer. If it's a read, its memory must also be initialized.
      const Expr* basePointerExpr = nullptr;
      bool isRead = false;

      if (const auto* UO = dyn_cast<UnaryOperator>(S); UO && UO->getOpcode() == UO_Deref) {
        basePointerExpr = UO->getSubExpr();
        isRead = !isLHSOfAssignment(S);
      }
      else if (const auto* ME = dyn_cast<MemberExpr>(S); ME && ME->isArrow()) {
        basePointerExpr = ME->getBase();
        isRead = !isLHSOfAssignment(S);
      }
      // 补充：处理形如 (*a).b 的场景（MemberExpr 但通过解引用达成成员访问），也应当对 a 施加 VALID 要求
      else if (const auto* ME2 = dyn_cast<MemberExpr>(S); ME2 && !ME2->isArrow()) {
        const Expr* base = ME2->getBase();
        if (base) {
          base = base->IgnoreParenImpCasts();
          if (const auto* UO2 = dyn_cast<UnaryOperator>(base)) {
            if (UO2->getOpcode() == UO_Deref) {
              basePointerExpr = UO2->getSubExpr();
              isRead = !isLHSOfAssignment(S);
            }
          }
        }
      }
      else if (const auto* ASE = dyn_cast<ArraySubscriptExpr>(S)) {
        basePointerExpr = ASE->getBase();
        isRead = !isLHSOfAssignment(S);
      }

      if (basePointerExpr) {
        std::string ptrName = getVarStringFromExpr(basePointerExpr);
        if (!ptrName.empty()) {
          // Requirement 1: Pointer must be valid to be dereferenced.
          L.setVarPointerState(ptrName, PointerValueState::VALID);
          // Requirement 2: If reading, memory must be initialized.
          if (isRead) {
            L.setVarMemoryState(ptrName, MemoryValueState::INIT);
          }
        }
      }

      // --- 2. Non-Pointer Variable Read Analysis ---
      if (const auto* DRE = dyn_cast<DeclRefExpr>(S)) {
        if (const auto* VD = dyn_cast<ValueDecl>(DRE->getDecl());
          VD && !VD->getType()->isPointerType()) {
          if (!isLHSOfAssignment(S)) { // If it's a read
            std::string varName = getVarStringFromExpr(DRE);
            if (!varName.empty()) {
              L.setVarMemoryState(varName, MemoryValueState::INIT);
            }
          }
        }
      }

      // --- 3. Inter-procedural Analysis: Propagate requirements from callees ---
      if (const auto* CE = dyn_cast<CallExpr>(S)) {
        if (const auto* FD = CE->getDirectCallee()) {
          std::string QualifiedName = buildQualifiedName(FD);
          const FunctionSummary* calleeSummary =
            LibraryFunctionModels.findFunction(FD->getNameAsString(),
              QualifiedName);

          if (calleeSummary) {
            // Iterate through all requirements of the callee function.
            for (const auto& req_pair : calleeSummary->requires) {
              const std::string& calleeFormalParam = req_pair.first;
              const AssertionBlock& assertionBlock = req_pair.second;

              // Extract arg index from "argN..."
              if (calleeFormalParam.rfind("arg", 0) == 0) {
                unsigned argIndex = std::stoul(calleeFormalParam.substr(3));
                std::string fieldPart = calleeFormalParam.substr(4);

                // field-sensitive
                if (argIndex < CE->getNumArgs()) {
                  const Expr* actualArgExpr = CE->getArg(argIndex);
                  std::string actualArgName = getVarStringFromExpr(actualArgExpr);
                  if (!fieldPart.empty()) {
                    actualArgName += fieldPart;
                  }

                  // Apply the callee's requirement to our actual argument.
                  if (!actualArgName.empty()) {
                    applyAssertionsToLattice(actualArgName, assertionBlock, L);
                  }
                }
              }
            }
          }
        }
      }

      // --- 4. Recursively scan children statements/expressions ---
      for (const Stmt* Child : S->children()) {
        generateRequiresFromStmt(Child, L);
      }
    }

    /**
     * @brief Backward transfer function to generate `requires`.
     * Implements a "kill-then-gen" logic for weakest precondition calculation.
     * This function is called by the backward walker. It computes preconditions
     * (requirements) by analyzing how variables are used within a statement.
     */
    void processStatementBackward(const Stmt* S, FunctionContextLattice& L) {
      // S->printPretty(llvm::outs(), nullptr, PrintingPolicy(LangOptions()));
      // llvm::outs() << "\n";

      // Implements a "kill-then-gen" logic for weakest precondition calculation.
      std::string definedVar = getDefinedVarName(S);
      if (definedVar.empty()) {
        // Not a definition, just generate requirements from usage.
        generateRequiresFromStmt(S, L);
        // llvm::outs() << "generateRequiresFromStmt, definedVar is empty. \n";

        // L.print(llvm::outs());
        return;
      }

      // This is an assignment-like statement (e.g., x = ... or x++).

      // 1. Get the requirements on the defined variable from the post-state.
      AssertionBlock postReqs = L.getVarStateAsAssertionBlock(definedVar);

      // 2. Kill the current state of the defined variable.
      L.removeVarState(definedVar);

      // 3. Generate new syntactic requirements from the usage of variables in the statement.
      generateRequiresFromStmt(S, L);

      // 4. Propagate the post-requirements to the variable(s) on the RHS.
      // This handles semantic requirements, e.g., for `x = y`, if `x` must be
      // non-NULL after, then `y` must be non-NULL before.
      if (const auto* BO = dyn_cast<BinaryOperator>(S)) {
        if (BO->isAssignmentOp()) {
          const Expr* RHS = BO->getRHS();
          std::string rhsVar = getSingleVarFromExpr(RHS);
          if (!rhsVar.empty()) {
            // Case: x = y. Propagate requirements from x to y.
            applyAssertionsToLattice(rhsVar, postReqs, L);
          }
        }
      }
      else if (const auto* UO = dyn_cast<UnaryOperator>(S)) {
        // Case: x++ or x--. The requirements on x after the operation should
        // also apply to x before the operation.
        if (UO->isIncrementDecrementOp()) {
          std::string subExprVar = getVarStringFromExpr(UO->getSubExpr());
          if (!subExprVar.empty()) {
            applyAssertionsToLattice(subExprVar, postReqs, L);
          }
        }
      }

      L.print(llvm::outs());
    }

    /**
     * `transfer` function like
     */
    bool processStatement(const Stmt* S, AnalysisState* state) override {
      // S->printPretty(llvm::outs(), nullptr, PrintingPolicy(LangOptions()));
      // llvm::outs() << "\n";
      /*
        now we need to check if the Stmt has parent?
        - otherwise it may case multi times Analysis
      */
      if (FunctionParentMap) {
        auto Parent = FunctionParentMap->getParent(S);
        if (Parent && (Parent->getStmtClass() != Stmt::CompoundStmtClass &&
          Parent->getStmtClass() != Stmt::IfStmtClass &&
          Parent->getStmtClass() != Stmt::ForStmtClass &&
          Parent->getStmtClass() != Stmt::WhileStmtClass &&
          Parent->getStmtClass() != Stmt::DoStmtClass &&
          Parent->getStmtClass() != Stmt::LabelStmtClass &&
          Parent->getStmtClass() != Stmt::ReturnStmtClass)) {
          return false;
        }
      }

      auto* L = dyn_cast<FunctionContextLattice>(state);
      if (!L) {
        return false;
      }

      ResultBlock result;
      result.id = -1;
      if (auto* declStmt = dyn_cast<DeclStmt>(S)) {
        handleDeclStmt(declStmt, *L);
      }
      else if (auto* BO = dyn_cast<BinaryOperator>(S)) {
        handleBinaryOperator(BO, *L);
      }
      else if (auto* CE = dyn_cast<CallExpr>(S)) {
        handleLibrary4CallExpr("", CE, *L);
      }
      else if (auto* RT = dyn_cast<ReturnStmt>(S)) {
        result = handleReturnStmt(RT, *L);
        // result.prettyPrint(llvm::outs());
        if (L->isPruneBranch) {
          // llvm::outs() << "remove the result in return stmt ================= \n";
          return false;
        }
        if (result.id != -2) {
          currentFunctionSummary.results.push_back(result);
        }
      }

      if (ExitStmts.count(S) > 0) {
        // Implicit exit at a real statement: reuse unified emission
        if (result.id == -1) {
          emitImplicitExit(*L);
        }
      }

      return true;
    }

    std::unique_ptr<AnalysisState>
      mergeStates(const std::vector<const AnalysisState*>& incomingStates) override {
      auto mergedLattice = std::make_unique<FunctionContextLattice>();

      // llvm::outs() << "mergeStates: " << incomingStates.size() << "\n";
      for (const AnalysisState* state : incomingStates) {
        if (const auto* lattice =
          llvm::dyn_cast<FunctionContextLattice>(state)) {
          mergedLattice->join(*lattice);
          // lattice->print(llvm::outs());
        }
      }
      // print the merged lattice
      // mergedLattice->print(llvm::outs());
      return mergedLattice;
    }

    std::unique_ptr<AnalysisState>
      mergeStatesBackward(const std::vector<const AnalysisState*>& incomingStates, bool isSwitchCase = false) override {
      auto mergedLattice = std::make_unique<FunctionContextLattice>();

      for (const AnalysisState* state : incomingStates) {
        if (const auto* lattice =
          llvm::dyn_cast<FunctionContextLattice>(state)) {
          mergedLattice->joinBackward(*lattice, isSwitchCase);
        }
      }
      // print the merged lattice
      // mergedLattice->print(llvm::outs());
      return mergedLattice;
    }

    static bool tryExtractIntegerConstant(const Expr* E, int64_t& OutValue) {
      if (!E) return false;

      // 跳过隐式类型转换
      E = E->IgnoreParenImpCasts();

      // 情况1：直接的 IntegerLiteral
      if (const auto* IL = dyn_cast<IntegerLiteral>(E)) {
        OutValue = IL->getValue().getSExtValue();
        return true;
      }

      // 情况2：UnaryOperator (-, +) + IntegerLiteral
      if (const auto* UO = dyn_cast<UnaryOperator>(E)) {
        if (UO->getOpcode() == UO_Minus || UO->getOpcode() == UO_Plus) {
          const Expr* SubExpr = UO->getSubExpr()->IgnoreParenImpCasts();
          if (const auto* IL = dyn_cast<IntegerLiteral>(SubExpr)) {
            int64_t value = IL->getValue().getSExtValue();
            OutValue = (UO->getOpcode() == UO_Minus) ? -value : value;
            return true;
          }
        }
      }

      return false;
    }

    void analyzeRightHandSide(const Expr* LHS, const Expr* RHS, SimplifiedCondition& Result) {
      int64_t rhsValue = 0;
      // use type to guide analysis
      QualType RHSType = RHS->getType();
      if (RHSType->isIntegerType()) {
        RHSType = LHS->getType();
      }
      if (RHSType->isPointerType() || RHSType->isNullPtrType()) {
        if (RHS->isNullPointerConstant(*myASTContext,
          Expr::NPC_ValueDependentIsNotNull)) {
          Result.Val = SimpleValue::NULL_PTR;
        }
        else if (const auto* DRE = dyn_cast<DeclRefExpr>(RHS)) {
          Result.Val = SimpleValue::VARIABLE;
          Result.VariableName = getVarStringFromExpr(DRE);
        }
      }
      else if (RHSType->isIntegerType()) {
        if (tryExtractIntegerConstant(RHS, rhsValue)) {
          if (rhsValue == 0) {
            Result.Val = SimpleValue::ZERO;
          }
          else if (rhsValue == -1) {
            Result.Val = SimpleValue::END_OF_FILE;
          }
          else {
            Result.Val = SimpleValue::RAW_NUMBER;
            Result.RawValue = llvm::APInt(64, rhsValue, true);
          }
        }
      }
    }

    void checkIfPointerAssignment(const Expr* LHS, FunctionContextLattice& L) {
      LHS = LHS->IgnoreCasts();
      // if LHS is binaryOperator, and the opCode is BO_Assign, then check if the RHS is a callExpr
      // llvm::outs() << "LHS in checkIfPointerAssignment: " << getVarStringFromExpr(LHS) << "\n";
      // if is parenExpr, then get the subExpr
      if (const auto* PE = dyn_cast<ParenExpr>(LHS)) {
        LHS = PE->getSubExpr();
      }
      // LHS->printPretty(llvm::outs(), nullptr, PrintingPolicy(LangOptions()));
      if (const auto* BO = dyn_cast<BinaryOperator>(LHS)) {
        if (BO->isAssignmentOp()) {
          // get var name from LHS
          std::string lhsVar = getVarStringFromExpr(BO->getLHS());
          if (lhsVar.empty()) {
            return;
          }
          const Expr* RHS = BO->getRHS()->IgnoreCasts();
          if (const auto* CE = dyn_cast<CallExpr>(RHS)) {
            // llvm::outs() << "RHS is a callExpr, handle it ============= in checkIfPointerAssignment\n";
            handleLibrary4CallExpr(lhsVar, CE, L);
          }
        }
      }
    }

    void transferBranch(bool Branch, const Stmt* Cond,
      FunctionContextLattice& L) override {
      std::string varName = "";
      SimplifiedCondition Result;

      if (!Cond) {
        return;
      }

      // llvm::outs() << "transferBranch: " << Cond->getStmtClassName() << "\n";
      // llvm::outs() << "Branch: " << (Branch ? "true" : "false") << "\n";
      // dump the Cond
      // Cond->printPretty(llvm::outs(), nullptr, PrintingPolicy(LangOptions()));
      // llvm::outs() << "\n";

      const Expr* CondExpr = dyn_cast<Expr>(Cond);
      if (!CondExpr) {
        return;
      }

      CondExpr = CondExpr->IgnoreCasts();

      if (const auto* BO = dyn_cast<BinaryOperator>(CondExpr)) {
        BinaryOperator::Opcode Opc = BO->getOpcode();

        if (Opc == BO_LAnd || Opc == BO_LOr) {
          handleLogicalOperator(BO, Branch, L);
          return;
        }

        const Expr* LHS = BO->getLHS();

        // TODO
        // here to check if it is a wrap of pointer = call()
        checkIfPointerAssignment(LHS, L);

        varName = getVarStringFromExpr(LHS);
        switch (Opc) {
        case BO_EQ:
          Result.Op = SimpleOp::EQ;
          break;
        case BO_NE:
          Result.Op = SimpleOp::NEQ;
          break;
        case BO_GT:
          Result.Op = SimpleOp::GT;
          break;
        case BO_GE:
          Result.Op = SimpleOp::GTE;
          break;
        case BO_LT:
          Result.Op = SimpleOp::LT;
          break;
        case BO_LE:
          Result.Op = SimpleOp::LTE;
          break;
        default:
          break;
        }

        if (Result.Op != SimpleOp::UNKNOWN) {
          const Expr* RHS = BO->getRHS()->IgnoreCasts();
          analyzeRightHandSide(LHS->IgnoreCasts(), RHS, Result);
        }

        // llvm::outs() << "Result.Op: " << opToString(Result.Op) << "\n";
        // llvm::outs() << "Result.Val: " << valueToString(Result.Val, Result.RawValue) << "\n";
        // llvm::outs() << "Result.VariableName: " << Result.VariableName << "\n";
      }
      // 3. 处理隐式条件：if (ptr) 或者 if (i)
      else if (const auto* DRE = dyn_cast<DeclRefExpr>(CondExpr)) {
        QualType T = DRE->getType();
        varName = getVarStringFromExpr(DRE);
        if (T->isPointerType() || T->isNullPtrType()) {
          Result.Op = SimpleOp::NEQ;
          Result.Val = SimpleValue::NULL_PTR;
        }
        else if (T->isIntegerType()) {
          Result.Op = SimpleOp::NEQ;
          Result.Val = SimpleValue::ZERO;
        }
      }
      // member expr
      else if (const auto* ME = dyn_cast<MemberExpr>(CondExpr)) {
        varName = getVarStringFromExpr(ME);
        QualType T = ME->getType();
        if (T->isPointerType() || T->isNullPtrType()) {
          Result.Op = SimpleOp::NEQ;
          Result.Val = SimpleValue::NULL_PTR;
        }
        else if (T->isIntegerType()) {
          Result.Op = SimpleOp::NEQ;
          Result.Val = SimpleValue::ZERO;
        }
      }
      // 5. 其他情况，例如一元操作符 !
      else if (const auto* UO = dyn_cast<UnaryOperator>(CondExpr)) {
        if (UO->getOpcode() == UO_LNot) {
          // 如果是 `!expr`，相当于对 `expr` 的 false 分支进行分析
          // 递归调用，但将 Branch 反转
          transferBranch(!Branch, UO->getSubExpr(), L);
          return;
        }
      }
      // 6. 处理函数调用：if (checkCondition())
      else if (const auto* CE = dyn_cast<CallExpr>(CondExpr)) {
        return;
      }

      if (!varName.empty() && Result.Op != SimpleOp::UNKNOWN) {
        // 检查这个分支是否可能执行
        int result = shouldPruneBranch(varName, Result, L);
        if (result != -1) {
          if (Branch && result == 0 ||
            !Branch && result) {
            L.isPruneBranch = true;
            if (L.isPruneBranch) {
              // llvm::outs() << "Prune branch\n";
              // L.print(llvm::outs());
            }
            // llvm::outs() << "[Prune] Branch pruned for variable '" << varName
              // << "' with condition: " << opToString(Result.Op) << " "
              // << valueToString(Result.Val, Result.RawValue)
              // << " (Branch: " << (Branch ? "true" : "false") << ")\n";
            return;
          }
        }

        // 7. 应用 `Branch` 参数：如果当前是 false 分支，反转条件
        if (!Branch) {
          Result.invert();

          // llvm::outs() << "Converted Result: \n";
          // llvm::outs() << "Result.Op: " << opToString(Result.Op) << "\n";
          // llvm::outs() << "Result.Val: " << valueToString(Result.Val, Result.RawValue) << "\n";
          // llvm::outs() << "Result.VariableName: " << Result.VariableName << "\n";
        }

        applyConditionResult(varName, Result, L);
      }
    }

  };

  /**
   * @brief Handles the analysis of a declaration statement (DeclStmt).
   *
   * This function specifically focuses on pointer variable declarations (`Type *p
   * = ...;`). It determines the initial state of the pointer based on its
   * initializer, which can be:
   * 1. A call to a known library function (e.g., malloc).
   * 2. A null pointer constant (NULL, 0, nullptr).
   * 3. The address of another variable (`&x`).
   * 4. An assignment from another pointer variable (`p = q`).
   * 5. A string literal.
   * 6. Any other complex expression (treated as Valid for conservative).
   */
  void SpecGenAnalysis::handleDeclStmt(const DeclStmt* DS,
    FunctionContextLattice& L) {
    // We only handle simple declarations like `T var = ...;`, not `T var1,
    // var2;`. For var1, var2, the state will be UNDEFINED automatically.
    if (auto* VD = dyn_cast_or_null<VarDecl>(DS->getSingleDecl())) {
      std::string VDName = VD->getNameAsString();
      if (VD->hasInit()) {
        L.setVarPointerState(VDName, PointerValueState::POINTER_UNINIT);

        const Expr* Init = VD->getInit()->IgnoreCasts();

        // Case 1: Initializer is a function call (e.g., `char *s = malloc(10);`).
        // The logic for specific library functions determines the pointer's
        // state.
        if (auto* CE = dyn_cast<CallExpr>(Init)) {
          handleLibrary4CallExpr(VDName, CE, L);
        }
        else if (const auto* IL = dyn_cast<IntegerLiteral>(Init)) {
          llvm::APInt value = IL->getValue();
          // 创建精确的区间：var == value
          VariableRange range;
          range.hasLowerBound = true;
          range.hasUpperBound = true;
          range.lowerBound = value;
          range.upperBound = value;
          range.isExclusiveLower = false;
          range.isExclusiveUpper = false;
          L.setVarRange(VDName, range);
        }
        // Case 2: Initializer is a null pointer constant (e.g., `int *p =
        // NULL;`).
        else if (Init->isNullPointerConstant(*myASTContext,
          Expr::NPC_ValueDependentIsNotNull)) {
          L.setVarPointerState(VDName, PointerValueState::NULL_PTR);
          L.setVarMemoryState(VDName, MemoryValueState::UNDEFINED);
          L.setVarAllocationType(VDName, AllocationType::UNDEFINED);

          VariableRange range;
          range.hasLowerBound = true;
          range.hasUpperBound = true;
          range.lowerBound = llvm::APInt(32, 0, false);
          range.upperBound = llvm::APInt(32, 0, false);
          range.isExclusiveLower = false;
          range.isExclusiveUpper = false;
          L.setVarRange(VDName, range);
        }
        // Case 3: Initializer is the address of another variable (e.g., `int *p =
        // &x;`). The pointer is immediately valid as it points to a well-defined
        // memory location.
        else if (auto* UO = dyn_cast<UnaryOperator>(Init);
          UO && UO->getOpcode() == UO_AddrOf) {
          L.setVarPointerState(VDName, PointerValueState::VALID);
          L.setVarAllocationType(VDName, AllocationType::STACK);
        }
        // Case 4: Initializer is a string literal (e.g., `const char *s =
        // "hello";`). Pointers to string literals are always valid.
        else if (isa<clang::StringLiteral>(Init)) {
          L.setVarPointerState(VDName, PointerValueState::VALID);
          L.setVarAllocationType(VDName, AllocationType::STACK);
        }
        // Case 5: Initializer is another variable (e.g., `int *p = q;`).
        // The new pointer inherits the state of the initializer and becomes an
        // alias.
        else if (std::string InitVarName = getVarStringFromExpr(Init);
          !InitVarName.empty()) {
          // Get the state of the variable being assigned from.
          PointerValueState PointerInitState = L.getVarPointerState(InitVarName);
          MemoryValueState MemoryInitState = L.getVarMemoryState(InitVarName);
          AllocationType AllocationInitType =
            L.getVarPointerAllocationType(InitVarName);
          // Set the new variable to the same state.
          L.setVarPointerState(VDName, PointerInitState);
          L.setVarMemoryState(VDName, MemoryInitState);
          L.setVarAllocationType(VDName, AllocationInitType);
          // Record that these two pointers are now aliases.
          L.addAlias(VDName, InitVarName);
        }
        // Default Case: The initializer is a complex or unhandled expression.
        // We conservatively set the state to VALID.
        else {
          L.setVarPointerState(VDName, PointerValueState::VALID);
        }
      }
      else {
        // set varstate to uninit
        L.setVarPointerState(VDName, PointerValueState::POINTER_UNINIT);
        L.setVarAllocationType(VDName, AllocationType::STACK);
      }
    }
  }

  void SpecGenAnalysis::handleBinaryOperator(
    const BinaryOperator* BO, FunctionContextLattice& L) {
    if (!BO->isAssignmentOp()) {
      return;
    }
    const auto* LHS = BO->getLHS()->IgnoreCasts();
    const auto* RHS = BO->getRHS()->IgnoreCasts();

    // 如果类型不是指针，跳过
    if (!LHS->getType()->isPointerType() && !LHS->getType()->isArrayType()) {
      return;
    }

    std::string lhsName = getVarStringFromExpr(LHS);
    std::string rhsName = getVarStringFromExpr(RHS);

    // llvm::outs() << "LHS in binary operator: " << lhsName << "\n";
    // llvm::outs() << "RHS in binary operator: " << rhsName << "\n";

    if (lhsName.empty()) {
      // llvm::outs() << "WARNING: lhsName is empty, returning early!\n";
      return;
    }

    // ⭐ 记录参数修改：提取基础变量名（去掉字段部分）
    std::string baseVar = lhsName;
    size_t pos;
    if ((pos = lhsName.find("->")) != std::string::npos) {
      baseVar = lhsName.substr(0, pos);
    }
    else if ((pos = lhsName.find(".")) != std::string::npos) {
      baseVar = lhsName.substr(0, pos);
    }
    if ((pos = lhsName.find("*")) != std::string::npos) {
      baseVar = baseVar.substr(1);
    }

    // 如果 LHS 是参数，记录为已修改
    if (Actual2SpecName.find(baseVar) != Actual2SpecName.end())
    {
      L.ModifiedParameters.insert(lhsName);
      // llvm::outs() << "[Track] Parameter '" << lhsName << "' modified in assignment.\n";
    }

    // 1. 右值是函数调用
    if (const auto* CE = dyn_cast<CallExpr>(RHS)) {
      handleLibrary4CallExpr(lhsName, CE, L);
    }
    // 2. 右值是整数字面量或字符字面量
    else if (isa<IntegerLiteral>(RHS) || isa<CharacterLiteral>(RHS)) {
      L.setVarMemoryState(lhsName, MemoryValueState::INIT);

      // 新增：设置变量的区间值
      if (const auto* IL = dyn_cast<IntegerLiteral>(RHS)) {
        llvm::APInt value = IL->getValue();
        VariableRange range;
        range.hasLowerBound = true;
        range.hasUpperBound = true;
        range.lowerBound = value;
        range.upperBound = value;
        range.isExclusiveLower = false;
        range.isExclusiveUpper = false;
        L.setVarRange(lhsName, range);
      }
      else if (const auto* CL = dyn_cast<CharacterLiteral>(RHS)) {
        llvm::APInt value(32, CL->getValue(), false);
        VariableRange range;
        range.hasLowerBound = true;
        range.hasUpperBound = true;
        range.lowerBound = value;
        range.upperBound = value;
        range.isExclusiveLower = false;
        range.isExclusiveUpper = false;
        L.setVarRange(lhsName, range);
      }
    }
    // 3. 右边是 NULL，我们需要更新状态
    else if (RHS->isNullPointerConstant(*myASTContext,
      Expr::NPC_ValueDependentIsNotNull)) {
      L.setVarPointerState(lhsName, PointerValueState::NULL_PTR);
      L.setVarMemoryState(lhsName, MemoryValueState::UNDEFINED);
      L.setVarAllocationType(lhsName, AllocationType::UNDEFINED);

      // 新增：设置变量的区间值
      VariableRange range;
      range.hasLowerBound = true;
      range.hasUpperBound = true;
      range.lowerBound = llvm::APInt(32, 0, false);
      range.upperBound = llvm::APInt(32, 0, false);
      range.isExclusiveLower = false;
      range.isExclusiveUpper = false;
      L.setVarRange(lhsName, range);
    }
    // 4. 右值是单目运算
    else if (auto* UO = dyn_cast<UnaryOperator>(RHS);
      UO && UO->getOpcode() == UO_AddrOf) {
      // llvm::outs() << "DEBUG: Entered branch 4 (UnaryOperator AddrOf)\n";
      L.setVarPointerState(lhsName, PointerValueState::VALID);
      L.setVarAllocationType(lhsName, AllocationType::STACK);
    }
    // 5. 右值是变量（单目运算已经排除在上面了
    else if (!rhsName.empty()) {
      // llvm::outs() << "DEBUG: Entered branch 5 (Variable)\n";
      PointerValueState ST = L.getVarPointerState(rhsName);
      MemoryValueState MS = L.getVarMemoryState(rhsName);
      AllocationType AT = L.getVarPointerAllocationType(rhsName);
      L.setVarPointerState(lhsName, ST);
      L.setVarMemoryState(lhsName, MS);
      L.setVarAllocationType(lhsName, AT);

      L.addAlias(lhsName, rhsName);
    }
    // 6. 右值是字符串字面量
    else if (isa<clang::StringLiteral>(RHS)) {
      // llvm::outs() << "DEBUG: Entered branch 6 (StringLiteral)\n";
      // 否则初始化 pointerState
      L.setVarPointerState(lhsName, PointerValueState::VALID);
      L.setVarAllocationType(lhsName, AllocationType::STACK);
    }
    // 7. 右值是其他复杂表达式
    else {
      // 对于其他复杂表达式，我们保守地将指针状态设置为有效。
      L.setVarPointerState(lhsName, PointerValueState::VALID);
    }
  }

  AssertionBlock createAssertionBlockForState(const FunctionContextLattice& L,
    const std::string& varName) {
    AssertionBlock block;
    block.assertions.push_back(
      { "PointerStatus", pointerStateToString(L.getVarPointerState(varName)) });
    block.assertions.push_back(
      { "MemoryStatus", memoryStateToString(L.getVarMemoryState(varName)) });
    block.assertions.push_back(
      { "AllocationType",
       allocationTypeToString(L.getVarPointerAllocationType(varName)) });
    return block;
  }


  /*
    VD: the LHS in the binary operator
    - it may be ""
  */
  void SpecGenAnalysis::handleLibrary4CallExpr(
    std::string retName, const CallExpr* CE, FunctionContextLattice& L) {
    // llvm::outs() << "========== handleLibrary4CallExpr: " << retName << "\n";

    auto processLibraryCallEffects = [this](const std::string Name,
      const std::string& QualifiedName,
      const std::string& retName, const CallExpr* CE,
      FunctionContextLattice& L) {
        auto functionSummary =
          LibraryFunctionModels.findFunction(Name, QualifiedName);
        if (functionSummary == nullptr) {
          // llvm::outs() << "Warning: No summary found for " << QualifiedName << "\n";
          return;
        }

        // llvm::outs() << "========== Summary found for " << QualifiedName << "\n";
        // llvm::outs() << "========== Summary results size: " << functionSummary->results.size() << "\n";
        if (functionSummary->results.size() == 0) {
          // llvm::outs() << "========== Summary results is empty\n";
          return;
        }

        if (functionSummary->results.size() == 1) {
          auto retBlocks = functionSummary->findResultBlocksForRetVal();

          PointerValueState oldPointerState = L.getVarPointerState(retName);
          AllocationType oldAllocType = L.getVarPointerAllocationType(retName);

          applySummaryToVariable(retBlocks, retName, L);

          PointerValueState newPointerState = L.getVarPointerState(retName);
          AllocationType newAllocType = L.getVarPointerAllocationType(retName);

          bool stateChanged = (oldPointerState != newPointerState) ||
            (oldAllocType != newAllocType);
          if (stateChanged) {
            L.ModifiedParameters.insert(retName);
            // llvm::outs() << "[Track] Return value '" << retName
              // << "' modified by function call (state changed).\n";
          }

          // ⭐ 检测参数状态变化，标记为已修改
          for (unsigned i = 0; i < CE->getNumArgs(); ++i) {
            std::string argKey = "arg" + std::to_string(i);
            auto argBlocks = functionSummary->findResultBlocksForArg(i);
            if (!argBlocks.empty()) {
              const Expr* ArgExpr = CE->getArg(i);
              std::string ArgName = getVarStringFromExpr(ArgExpr);
              if (ArgName == retName) {
                // we should not update the state of the return value
                continue;
              }

              // 保存旧状态
              PointerValueState oldPointerState = L.getVarPointerState(ArgName);
              AllocationType oldAllocType = L.getVarPointerAllocationType(ArgName);

              std::vector<std::string> finalVarNames = applySummaryToVariable2(argBlocks, ArgName, L);

              // 检查状态是否变化
              PointerValueState newPointerState = L.getVarPointerState(ArgName);
              AllocationType newAllocType = L.getVarPointerAllocationType(ArgName);

              bool stateChanged = (oldPointerState != newPointerState) ||
                (oldAllocType != newAllocType);

              if (stateChanged) {
                std::string baseVar = ArgName;
                size_t pos;
                if ((pos = ArgName.find("->")) != std::string::npos) {
                  baseVar = ArgName.substr(0, pos);
                }
                else if ((pos = ArgName.find(".")) != std::string::npos) {
                  baseVar = ArgName.substr(0, pos);
                }

                if (Actual2SpecName.find(baseVar) != Actual2SpecName.end()) {
                  for (const std::string& finalVarName : finalVarNames) {
                    L.ModifiedParameters.insert(finalVarName);
                  }
                  // llvm::outs() << "[Track] Parameter '" << ArgName
                    // << "' list modified by function call (state changed).\n";
                }
              }
            }
          }
          return;
        }

        // UNCHECKED
        // llvm::outs() << "========== Warning: Unchecked state for " << retName << "\n";
        std::string markedName = retName;
        if (!markedName.empty()) {
          L.setVarPointerState(markedName, PointerValueState::UNCHECKED);
        }

        UncheckedStateInfo uncheckedState;
        if (!retName.empty()) {
          uncheckedState.formal2actual["retVal"] = retName;
        }
        uncheckedState.resultBlocks = functionSummary->results;


        // ⭐ 对于 UNCHECKED 情况，检查 summary 中是否真的有参数状态变化
        for (unsigned i = 0; i < CE->getNumArgs(); ++i) {
          const Expr* ArgExpr = CE->getArg(i);
          std::string ArgName = getVarStringFromExpr(ArgExpr);
          if (ArgName.empty() || !(ArgExpr->getType()->isPointerType())) {
            continue;
          }
          uncheckedState.formal2actual["arg" + std::to_string(i)] = ArgName;
          // L.setVarPointerState(ArgName, PointerValueState::UNCHECKED);

          // 检查 summary 的所有 resultBlocks 中是否有这个参数的 effect
          bool hasEffectInAnySummary = false;
          for (const auto& resultBlock : functionSummary->results) {
            std::string argKey = "arg" + std::to_string(i);
            // 检查是否有 argN 或 argN->field 或 argN.field 的 effect
            for (const auto& [effectKey, assertions] : resultBlock.effect) {
              if (effectKey == argKey ||
                effectKey.rfind(argKey + "->", 0) == 0 ||
                effectKey.rfind(argKey + ".", 0) == 0 ||
                effectKey.rfind("*" + argKey, 0) == 0) {
                hasEffectInAnySummary = true;
                break;
              }
            }
            if (hasEffectInAnySummary) break;
          }

          // 只有在 summary 中确实有参数 effect 时，才标记为可能被修改
          if (hasEffectInAnySummary) {
            // 提取基础变量名
            std::string baseVar = ArgName;
            size_t pos;
            if ((pos = ArgName.find("->")) != std::string::npos) {
              baseVar = ArgName.substr(0, pos);
            }
            else if ((pos = ArgName.find(".")) != std::string::npos) {
              baseVar = ArgName.substr(0, pos);
            }

            // 如果是参数，标记为已修改
            if (Actual2SpecName.find(baseVar) != Actual2SpecName.end()) {
              L.ModifiedParameters.insert(ArgName);
              L.setVarPointerState(ArgName, PointerValueState::UNCHECKED);

              // llvm::outs() << "[Track] Parameter '" << ArgName
                // << "' marked as modified (has effect in UNCHECKED summary).\n";
            }
          }
          else {
            // llvm::outs() << "[Track] Parameter '" << ArgName
              // << "' NOT marked as modified (no effect in UNCHECKED summary).\n";
          }
        }

        // 将条件中的 *argX... 替换为实际变量名（*actual...），并在多结果时标记为 UNCHECKED
        for (auto& rb : uncheckedState.resultBlocks) {
          std::string& op = rb.condition.op;
          if (!op.empty() && op[0] == '*') {
            // 解析 *argX[->field]
            std::string afterStar = op.substr(1);
            size_t posArrow = afterStar.find("->");
            size_t posDot = afterStar.find('.');
            size_t sep = std::string::npos;
            if (posArrow != std::string::npos) sep = posArrow;
            else if (posDot != std::string::npos) sep = posDot;
            std::string formal = (sep == std::string::npos) ? afterStar : afterStar.substr(0, sep);
            std::string suffix = (sep == std::string::npos) ? "" : afterStar.substr(sep);
            auto it = uncheckedState.formal2actual.find(formal);
            if (it != uncheckedState.formal2actual.end()) {
              const std::string& actual = it->second;
              std::string actualOp;
              if (!actual.empty() && actual[0] == '&') {
                // *(&p) -> p
                actualOp = actual.substr(1) + suffix;
              }
              else {
                actualOp = "*" + actual + suffix;
              }
              op = actualOp;
              if (markedName.empty()) {
                markedName = actualOp;
              }

              L.setVarPointerState(actualOp, PointerValueState::UNCHECKED);
              L.ModifiedParameters.insert(actualOp);
            }
          }
        }
        L.UncheckedMapping.insert({ markedName, uncheckedState });
      };

    const FunctionDecl* FD = CE->getDirectCallee();
    if (!FD) {
      // 间接调用（例如函数指针/虚函数等），无法匹配库摘要时，按需求保守地把返回值接收变量标记为 VALID。
      // llvm::outs() << "Warning: Indirect call, cannot match library summary, conservative set return value to VALID.\n";
      if (!retName.empty()) {
        L.setVarPointerState(retName, PointerValueState::VALID);
      }
      return;
    }

    std::string QualifiedName;
    if (SM && FD->getLocation().isValid()) {
      QualifiedName = buildQualifiedName(FD);
      auto it = FunctionPrototypeMapping.find(QualifiedName);
      if (it != FunctionPrototypeMapping.end()) {
        QualifiedName = it->second;
      }
    }
    else {
      llvm::errs() << "Warning: Library Qualified Name parse failed.\n";
      return;
    }

    // llvm::outs() << "Qualified Name is " << QualifiedName << "\n";
    processLibraryCallEffects(FD->getNameAsString(), QualifiedName, retName, CE, L);
  }

  // Build the return path condition from a return expression. If E is null,
  // returns {"ALWAYS_TRUE", ""}.
  static Condition buildReturnCondition(const Expr* E, FunctionContextLattice& L) {
    Condition cond{ "ALWAYS_TRUE", "" };
    if (!E) return cond;
    const Expr* R = E->IgnoreCasts();

    // 使用函数声明的返回类型，而不是返回表达式的类型
    // 这样可以正确处理隐式类型转换，如 char* func() { return 0; }
    QualType RVType = AnalysingFD ? AnalysingFD->getReturnType() : R->getType();
    if (RVType->isIntegerType() || RVType->isBooleanType()) {
      if (const auto* IL = dyn_cast<IntegerLiteral>(R)) {
        llvm::APInt Value = IL->getValue();
        if (Value == 0) cond = { "EQ", "ZERO" };
        else if (Value.isNegative()) cond = { "LT", "ZERO" };
        else cond = { "GT", "ZERO" };
      }
      else if (const auto* UO = dyn_cast<UnaryOperator>(R)) {
        if (UO->getOpcode() == UO_Minus) {
          if (const auto* IL = dyn_cast<IntegerLiteral>(UO->getSubExpr())) {
            llvm::APInt Value = IL->getValue();
            Value.negate();
            cond = Value.isNegative() ? Condition{ "LT", "ZERO" }
            : Condition{ "EQ", "ZERO" };
          }
        }
      }
      else if (const auto* DRE = dyn_cast<DeclRefExpr>(R)) {
        // 处理 DeclRefExpr，如枚举常量等
        if (const auto* ED = dyn_cast<EnumConstantDecl>(DRE->getDecl())) {
          // 尝试获取枚举常量的值
          llvm::APSInt EnumValue = ED->getInitVal();
          if (EnumValue == 0) {
            cond = { "EQ", "ZERO" };
          }
          else if (EnumValue.isNegative()) {
            cond = { "LT", "ZERO" };
          }
          else {
            cond = { "GT", "ZERO" };
          }
        }
        else {
          // 对于其他类型的 DeclRefExpr，如果不知道具体值，默认使用 GT ZERO
          cond = { "GT", "ZERO" };
        }
      }
    }
    else if (RVType->isPointerType()) {
      if (R->isNullPointerConstant(*myASTContext, Expr::NPC_ValueDependentIsNotNull)) {
        cond = { "EQ", "NULL" };
      }
      else if (isa<clang::StringLiteral>(R)) {
        cond = { "NEQ", "NULL" };
      }
      else {
        std::string sourcePath = getVarStringFromExpr(R);
        if (!sourcePath.empty() &&
          L.getVarPointerState(sourcePath) == PointerValueState::NULL_PTR) {
          cond = { "EQ", "NULL" };
        }
        else {
          cond = { "NEQ", "NULL" };
        }
      }
    }
    return cond;
  }

  // Collect effects for parameters and (optionally) the return value into out.effect.
  // This runs for both `return;` and `return expr;` exits.
  void SpecGenAnalysis::collectExitEffects(FunctionContextLattice& L,
    const Expr* ReturnValueExpr,
    ResultBlock& out) {
    const std::string RETURN_SENTINEL = ReturnSentinel;

    // Consolidate all variables from different lattice maps
    std::set<std::string> allVarsInLattice;
    for (const auto& pair : L.PointerValueStateMapping) allVarsInLattice.insert(pair.first);
    for (const auto& pair : L.MemoryValueStateMapping) allVarsInLattice.insert(pair.first);
    for (const auto& pair : L.PointerAllocationTypeMapping) allVarsInLattice.insert(pair.first);

    // Determine the textual name of the return expression, if any
    std::string returnValueVarName = "";
    QualType RVType;
    const Expr* R = nullptr;
    if (ReturnValueExpr) {
      R = ReturnValueExpr->IgnoreCasts();
      returnValueVarName = getVarStringFromExpr(R);
      RVType = R->getType();
    }

    // If the return value is a literal null pointer (no var name), still add a retVal effect
    if (R && RVType->isPointerType()) {
      if (R->isNullPointerConstant(*myASTContext, Expr::NPC_ValueDependentIsNotNull)) {
        AssertionBlock retNullBlock;
        retNullBlock.assertions.push_back({ "PointerStatus", "NULL" });
        out.effect[RETURN_SENTINEL] = retNullBlock;
      }
      else {
        // if allVarsInLattice count returnValueVarName, add it
        if (allVarsInLattice.count(returnValueVarName) > 0) {
          AssertionBlock retValueBlock = createAssertionBlockForState(L, returnValueVarName);
          out.effect[RETURN_SENTINEL] = retValueBlock;
        }
      }
    }
    // Return-value field handling uses parsed base/field info instead of raw-string prefix matching

    for (const std::string& key : allVarsInLattice) {
      std::string baseVar = key;
      std::string fieldPart = "";
      std::string dereferencePart = "";
      size_t pos;

      if ((pos = baseVar.find("->")) != std::string::npos) {
        baseVar = key.substr(0, pos);
        fieldPart = key.substr(pos);
      }
      else if ((pos = baseVar.find('.')) != std::string::npos) {
        baseVar = key.substr(0, pos);
        fieldPart = key.substr(pos);
      }

      if (!baseVar.empty() && baseVar.front() == '*') {
        baseVar = baseVar.substr(1);
        dereferencePart = "*";
      }

      // Part A: Parameter side effects (only keep modified ones)
      if (Actual2SpecName.count(baseVar) > 0) {
        if (L.ModifiedParameters.find(key) == L.ModifiedParameters.end()) {
          continue; // skip unmodified parameters
        }

        // sanitize invalid duplicated separator only: "->." is invalid
        std::string sanitizedField = fieldPart;
        size_t fixPos;
        while ((fixPos = sanitizedField.find("->.")) != std::string::npos) {
          sanitizedField.erase(fixPos + 2, 1);
        }
        std::string formalParamName = dereferencePart + Actual2SpecName[baseVar] + sanitizedField;
        AssertionBlock effectBlock = createAssertionBlockForState(L, key);
        AssertionBlock cleanBlock;
        for (const auto& assertion : effectBlock.assertions) {
          if (assertion.state != "UNDEFINED") cleanBlock.assertions.push_back(assertion);
        }
        if (!cleanBlock.assertions.empty()) {
          out.effect[formalParamName] = cleanBlock;
        }
        continue;
      }

      // Part B: Return value fields (match via parsed baseVar instead of raw-string prefixes)
      if (!returnValueVarName.empty() && baseVar == returnValueVarName && RVType->isPointerType()) {
        // fieldPart already includes leading '.' or '->' when present
        std::string suffix = fieldPart;
        // sanitize invalid duplicated separator only: "->." is invalid
        size_t fixPos;
        while ((fixPos = suffix.find("->.")) != std::string::npos) {
          suffix.erase(fixPos + 2, 1);
        }

        AssertionBlock fieldEffectBlock = createAssertionBlockForState(L, key);
        AssertionBlock cleanField;
        for (const auto& a : fieldEffectBlock.assertions) {
          if (a.state != "UNDEFINED") cleanField.assertions.push_back(a);
        }
        if (!cleanField.assertions.empty()) {
          out.effect[dereferencePart + RETURN_SENTINEL + suffix] = cleanField;
        }
      }
    }
  }

  /**
   * @brief 处理 return 语句。
   * @details
   *   此函数的核心任务是计算并记录 `return` 表达式的最终状态。
   *   Clang 数据流框架会自动将这个状态与函数的"出口状态"关联起来，
   *   并在返回到调用点时，将其赋给对应的 CallExpr。
   *
   * @param RS The ReturnStmt AST node.
   * @param Env The current dataflow Environment at the point of return.
   *
   * @todo: record the final state after handle the ReturnStmt
   * @todo: addField、add return type
   */
  ResultBlock SpecGenAnalysis::handleReturnStmt(
    const ReturnStmt* RS, FunctionContextLattice& L) {
    ResultBlock result;
    result.id = ReturnID++; // set to active (0) later only if we actually have effects

    const Expr* ReturnValueExpr = RS->getRetValue();

    // If return expr is a direct call, prefer library summary and skip local effect emission
    if (ReturnValueExpr) {
      const Expr* E = ReturnValueExpr->IgnoreCasts();
      if (const auto* callExpr = dyn_cast<CallExpr>(E)) {
        if (auto* callee = callExpr->getDirectCallee()) {
          std::string QualifiedName = buildQualifiedName(callee);
          if (auto functionSummary = LibraryFunctionModels.findFunction(callee->getNameAsString(), QualifiedName)) {
            currentFunctionSummary.results = functionSummary->results;
            result.id = -2;
            return result; // keep id = -1 so outer logic skips pushing
          }
        }
      }
    }

    // Build condition regardless of whether there is a return expr
    result.condition = buildReturnCondition(ReturnValueExpr, L);

    // Always collect parameter effects; also collect retVal effects when applicable
    collectExitEffects(L, ReturnValueExpr, result);

    // Debug prints (preserve previous behavior)
    // llvm::outs() << "L: \n";
    // L.print(llvm::outs());
    // llvm::outs() << "result: \n";
    // result.prettyPrint(llvm::outs());

    // Signal to outer logic whether we have anything to keep
    if (!result.effect.empty()) {
      result.id = 0;
    }
    return result;
  }


  // ============================================================================
  // 3. WALKER IMPLEMENTATION (V6 - Join-Point Synchronization with Unroll Limit)
  // ============================================================================
  class PathSensitiveWalker {
    // A Job now also contains a map to count loop unrolls for the current path.
    using LoopCounter = DenseMap<const CFGBlock*, unsigned>;
    using Job = std::tuple<const CFGBlock*,
      std::unique_ptr<AnalysisState>,
      LoopCounter>;

    // Stores states and their path histories at join points.
    using PendingMergeItem = std::pair<std::unique_ptr<AnalysisState>, LoopCounter>;
    DenseMap<const CFGBlock*, std::vector<PendingMergeItem>> PendingMerges;

    // Stores states from successor paths at backward join points.
    using BackwardPendingMergeItem = std::unique_ptr<AnalysisState>;
    DenseMap<const CFGBlock*, std::vector<BackwardPendingMergeItem>>
      BackwardPendingMerges;

    const unsigned MAX_UNROLL_COUNT = 1;

  public:
    PathSensitiveWalker(const CFG& cfg, PathSensitiveAnalysis& analysis)
      : TheCFG(cfg), TheAnalysis(analysis) {
    }

    std::unique_ptr<AnalysisState> backward_run() {
      using BackwardJob =
        std::tuple<const CFGBlock*, std::unique_ptr<AnalysisState>>;
      std::vector<BackwardJob> worklist;
      std::unique_ptr<AnalysisState> finalEntryState = nullptr;

      // 1. Initialize worklist with all exit blocks (nodes with no successors).
      std::set<const CFGBlock*> exitBlocks;
      for (const CFGBlock* B : TheCFG) {
        if (B->succ_size() == 0) {
          // llvm::outs() << "Found exit block B" << B->getBlockID() << "\n";
          worklist.emplace_back(B, TheAnalysis.createInitialState());

          // insert predecessor of B to exitBlocks
          for (auto I = B->pred_begin(), E = B->pred_end(); I != E; ++I) {
            const CFGBlock* predBlock = I->getReachableBlock();
            if (predBlock) {
              exitBlocks.insert(predBlock);
            }
          }
        }
      }

      // publish exit predecessors globally for forward run, to handle empty-path exits
      ExitPredBlocks.clear();
      ExitPredBlocks.insert(exitBlocks.begin(), exitBlocks.end());

      if (worklist.empty()) {
        llvm::outs() << "No exit blocks found for backward analysis.\n";
        return finalEntryState;
      }

      // llvm::outs() << "\n===============[ Starting Backward Walker (with Join "
        // "Points) ]===============\n";

      // Use a set to track blocks whose processing has been completed.
      DenseSet<const CFGBlock*> processedBlocks;
      while (!worklist.empty()) {
        auto [B, currentState] = std::move(worklist.back());
        worklist.pop_back();

        if (processedBlocks.contains(B)) {
          // llvm::outs() << "Block B" << B->getBlockID() << " has been processed, skip it\n";
          continue;
        }
        processedBlocks.insert(B);

        // llvm::outs() << "\n[<--] Processing Block B" << B->getBlockID()
          // << " backward\n";

        // 2. Process all statements in the block in reverse order.
        for (auto it = B->rbegin(), ie = B->rend(); it != ie; ++it) {
          if (auto stmtElement = it->getAs<CFGStmt>()) {
            if (auto* L = dyn_cast<FunctionContextLattice>(currentState.get())) {
              if (it == B->rbegin() && exitBlocks.count(B) > 0) {
                ExitStmts.insert(stmtElement->getStmt());
              }

              static_cast<SpecGenAnalysis&>(TheAnalysis)
                .processStatementBackward(stmtElement->getStmt(), *L);
            }
          }
        }

        // Check if we have processed the entry block.
        if (B == &TheCFG.getEntry()) {
          if (!finalEntryState) {
            finalEntryState = currentState->clone();
          }
          else {
            // Merge if we somehow reach the entry block again from another path.
            auto* existingLattice =
              static_cast<FunctionContextLattice*>(finalEntryState.get());
            existingLattice->join(
              *static_cast<FunctionContextLattice*>(currentState.get()));
          }
        }

        // 3. Propagate the computed requirements to all predecessor blocks.
        for (auto I = B->pred_begin(), E = B->pred_end(); I != E; ++I) {
          if (const CFGBlock* predBlock = I->getReachableBlock()) {
            auto pathState = currentState->clone();
            auto* pathLattice =
              static_cast<FunctionContextLattice*>(pathState.get());

            // A backward join point is a node with multiple successors (a forward
            // branch point).
            if (predBlock->succ_size() > 1) {
              bool isLoopHeader = false;
              // Get the branch condition from the predecessor's terminator.
              const Stmt* terminator = predBlock->getTerminatorStmt();
              const Expr* condition = nullptr;

              if (const auto* ifStmt =
                dyn_cast_if_present<IfStmt>(terminator)) {
                condition = ifStmt->getCond();
              }
              else if (const auto* whileStmt =
                dyn_cast_if_present<WhileStmt>(terminator)) {
                condition = whileStmt->getCond();
                isLoopHeader = true;
              }
              else if (const auto* forStmt =
                dyn_cast_if_present<ForStmt>(terminator)) {
                condition = forStmt->getCond();
                isLoopHeader = true;
              }
              else if (const auto* doStmt =
                dyn_cast_if_present<DoStmt>(terminator)) {
                condition = doStmt->getCond();
                isLoopHeader = true;
              }

              if (!condition) {
                // find parent of terminator
                const Stmt* parent = FunctionParentMap->getParent(terminator);
                if (const auto* ifStmt = dyn_cast_if_present<IfStmt>(parent)) {
                  condition = ifStmt->getCond();
                }
                else if (const auto* whileStmt = dyn_cast_if_present<WhileStmt>(parent)) {
                  condition = whileStmt->getCond();
                  isLoopHeader = true;
                }
                else if (const auto* forStmt = dyn_cast_if_present<ForStmt>(parent)) {
                  condition = forStmt->getCond();
                  isLoopHeader = true;
                }
                else if (const auto* doStmt = dyn_cast_if_present<DoStmt>(parent)) {
                  condition = doStmt->getCond();
                  isLoopHeader = true;
                }
              }

              // Apply the branch condition to the lattice. The requirement must
              // include the condition that led to this path.
              if (condition) {
                // Determine if `B` was the true or false successor of `predBlock`.
                const CFGBlock* trueSucc = predBlock->succ_begin()[0];
                bool isTrueBranch = (B == trueSucc);
                TheAnalysis.transferBranch(isTrueBranch, condition,
                  *pathLattice);
              }

              BackwardPendingMerges[predBlock].emplace_back(
                pathState ? pathState->clone() : nullptr);

              llvm::outs()
                << "    --> Predecessor B" << predBlock->getBlockID()
                << " is a backward join point. Stored state. ("
                << BackwardPendingMerges[predBlock].size() << "/"
                << predBlock->succ_size() << " arrived)\n";

              // When only 1 path has arrived and predBlock has 2 successors (loop header
              // pattern), proactively explore to break the deadlock - similar to run().
              if (isLoopHeader) {
                // 正确方向：push back-edge predecessor（循环体出口块）
                for (auto PI = predBlock->pred_begin(), PE = predBlock->pred_end(); PI != PE; ++PI) {
                  const CFGBlock* backEdgePred = PI->getReachableBlock();
                  if (backEdgePred && backEdgePred->getBlockID() < predBlock->getBlockID()) {
                    // 这是 back-edge predecessor，即 i++（B2）
                    worklist.emplace_back(backEdgePred, TheAnalysis.createInitialState());
                  }
                }
              }

              // check if one succ of predBlock is NULL block
              bool isAlwaysTrue = false;
              // check if predBlock is `true` or `1`, that always true
              // iterate all statements in predBlock
              for (auto it = predBlock->begin(), ie = predBlock->end(); it != ie; ++it) {
                if (auto stmtElement = it->getAs<CFGStmt>()) {
                  // dump
                  // llvm::outs() << "stmtElement: ";
                  // stmtElement->getStmt()->printPretty(llvm::outs(), nullptr, PrintingPolicy(LangOptions()));
                  if (auto* integerLiteral = dyn_cast<IntegerLiteral>(stmtElement->getStmt())) {
                    if (integerLiteral->getValue() == 1) {
                      isAlwaysTrue = true;
                      break;
                    }
                  }
                }
              }

              // If all paths from successors have arrived, merge and enqueue.
              if (BackwardPendingMerges[predBlock].size() ==
                predBlock->succ_size() || isAlwaysTrue) {
                // llvm::outs() << "        [!] All successor paths have arrived at B"
                  // << predBlock->getBlockID() << ". Merging now.\n";

                bool isSwitchCase = false;
                if (!condition) {
                  isSwitchCase = true;
                }

                std::vector<const AnalysisState*> statesToMerge;
                for (const auto& item : BackwardPendingMerges[predBlock]) {
                  statesToMerge.push_back(item.get());
                }
                auto mergedState = TheAnalysis.mergeStatesBackward(statesToMerge, isSwitchCase = isSwitchCase);
                BackwardPendingMerges.erase(predBlock);
                worklist.emplace_back(predBlock, std::move(mergedState));
                // llvm::outs() << "    --> will process block B" << predBlock->getBlockID() << "\n";
              }
            }
            else {
              // Not a join point, just continue the walk.
              // llvm::outs() << "    --> Predecessor B" << predBlock->getBlockID()
                // << " is not a join point. Continuing.\n";
              worklist.emplace_back(predBlock, pathState ? pathState->clone() : nullptr);
            }
          }
        }
      }
      // llvm::outs()
        // << "\n================[ Backward Walker Finished ]================\n";
      return finalEntryState;
    }

    void run() {
      // print ExitStmts
      for (const auto& exitStmt : ExitStmts) {
        // llvm::outs() << "exitStmt: ";
        // exitStmt->printPretty(llvm::outs(), nullptr, PrintingPolicy(LangOptions()));
      }

      std::vector<Job> worklist;

      std::map<std::string, std::string> formalToActualName;
      for (const auto& pair : Actual2SpecName) {
        formalToActualName[pair.second] = pair.first;
      }

      worklist.emplace_back(&TheCFG.getEntry(), TheAnalysis.createInitialState(),
        LoopCounter());

      // llvm::outs() << "\n===============[ Starting Join-Point Sync Walker ]===============\n";
      // get the return type of the function
      const QualType returnType = AnalysingFD->getReturnType();

      DenseSet<const CFGBlock*> succCache;
      DenseMap<std::pair<const CFGBlock*, int>, bool> ShouldConditionSkip;
      while (!worklist.empty()) {
        auto [B, currentState, loopCounts] = std::move(worklist.back());
        worklist.pop_back();

        if (succCache.contains(B)) {
          continue;
        }
        succCache.insert(B);

        // llvm::outs() << "\n[+] Processing Block B" << B->getBlockID() << "\n";

        for (auto it = B->begin(), ie = B->end(); it != ie; ++it) {
          if (auto stmtElement = it->getAs<CFGStmt>()) {
            TheAnalysis.processStatement(stmtElement->getStmt(), currentState.get());
          }
        }


        // 若该块无任何后继（隐式结束），在此处发出隐式退出，从而保留当前分支条件（如 false 分支）
        if (B->succ_size() == 0) {
          if (!(returnType->isVoidType())) {
            // llvm::outs() << "return type is not void, it is not implicit exit, skip the emit implicit exit\n";
            continue;
          }
          auto* Lcur = static_cast<FunctionContextLattice*>(currentState.get());
          if (Lcur) {
            static_cast<SpecGenAnalysis&>(TheAnalysis).emitImplicitExit(*Lcur);
            // llvm::outs() << "    [x] implicit terminal block. Emitted implicit exit.\n";
          }
          continue;
        }

        // --- Start of new branch handling logic ---

        // By iterating through successors in reverse, and since our worklist is
        // LIFO (a stack), we ensure that the 'true' branch (typically the first
        // successor) is pushed last and thus processed first.
        const Stmt* terminator = B->getTerminatorStmt();
        const Expr* condition = nullptr;

        if (const auto* ifStmt = dyn_cast_if_present<IfStmt>(terminator)) {
          condition = ifStmt->getCond();
        }
        else if (const auto* whileStmt =
          dyn_cast_if_present<WhileStmt>(terminator)) {
          condition = whileStmt->getCond();
        }
        else if (const auto* forStmt =
          dyn_cast_if_present<ForStmt>(terminator)) {
          condition = forStmt->getCond();
        }
        else if (const auto* doStmt = dyn_cast_if_present<DoStmt>(terminator)) {
          condition = doStmt->getCond();
        }

        for (auto I = B->succ_rbegin(), E = B->succ_rend(); I != E; ++I) {
          const CFGBlock* succBlock = I->getReachableBlock();
          if (!succBlock)
            continue;

          auto pathState = currentState->clone();
          auto* pathLattice =
            static_cast<FunctionContextLattice*>(pathState.get());

          if (condition && B->succ_size() == 2) {
            const CFGBlock* trueSucc = B->succ_begin()[0];
            bool isTrueBranch = (succBlock == trueSucc);
            TheAnalysis.transferBranch(isTrueBranch, condition, *pathLattice);

            if (pathLattice->isPruneBranch) {
              // llvm::outs() << "    [!] Pruning " << (isTrueBranch ? "true" : "false")
                // << " branch to B" << succBlock->getBlockID() << ".\n";
              ShouldConditionSkip[std::make_pair(succBlock, static_cast<int>(isTrueBranch))] = true;
              // continue;
            }
          }

          // If successor directly leads to exit and is empty, emit implicit exit here (post-branch)
          if (ExitPredBlocks.count(succBlock) > 0 && succBlock->empty()) {
            auto* L2 = static_cast<FunctionContextLattice*>(pathState.get());
            if (L2) {
              static_cast<SpecGenAnalysis&>(TheAnalysis).emitImplicitExit(*L2);
            }
            continue; // do not enqueue this successor
          }

          if (succBlock->pred_size() > 1) {
            bool isDoLoop = false;
            if (succBlock->pred_size() == 2) {
              // llvm::outs() << "        - Checking for do-while pattern at B" << succBlock->getBlockID() << " (2 preds).\n";
              const CFGBlock* otherPred = nullptr;
              for (auto PI = succBlock->pred_begin(), PE = succBlock->pred_end(); PI != PE; ++PI) {
                if (const CFGBlock* predBlock = *PI) {
                  if (predBlock != B) {
                    otherPred = predBlock;
                    break;
                  }
                }
              }

              // otherPred is also empty, it has no stmts, add this as condition
              if (otherPred &&
                otherPred->succ_size() == 1 && otherPred->pred_size() == 1 &&
                otherPred->empty()) {
                // llvm::outs() << "          - Confirmed do-while: Other pred B" << otherPred->getBlockID() << ".\n";
                isDoLoop = true;
              }
            }

            bool isLoopHeader = (succBlock->pred_size() == 2 && succBlock->succ_size() == 2) || isDoLoop;
            bool isBackEdge = (succBlock->getBlockID() <= B->getBlockID());
            LoopCounter nextLoopCounts = loopCounts;
            if (isBackEdge) {
              unsigned current_count = nextLoopCounts.lookup(succBlock);
              if (current_count >= MAX_UNROLL_COUNT) {
                // llvm::outs() << "    [!] Unroll limit (" << MAX_UNROLL_COUNT
                  // << ") reached for B" << succBlock->getBlockID()
                  // << ". Pruning back-edge.\n";
                continue;
              }
              nextLoopCounts[succBlock]++;
            }

            PendingMerges[succBlock].emplace_back(pathState ? pathState->clone() : nullptr, nextLoopCounts);
            // llvm::outs() << "    --> Successor B" << succBlock->getBlockID()
              // << " is a join point. Stored state. ("
              // << PendingMerges[succBlock].size() << "/" << succBlock->pred_size()
              // << " arrived)\n";

            if (isLoopHeader && PendingMerges[succBlock].size() == 1) {
              // llvm::outs() << "        [!] Detected loop header pattern. Exploring preemptively.\n";
              auto& [stateToExplore, countsToExplore] = PendingMerges[succBlock].front();
              worklist.emplace_back(succBlock, stateToExplore->clone(), countsToExplore);
            }
            else if (PendingMerges[succBlock].size() == succBlock->pred_size()) {
              // llvm::outs() << "        [!] All paths have arrived. Merging now.\n";
              // print ShouldConditionSkip
              // llvm::outs() << "ShouldConditionSkip: \n";
              for (const auto& [key, value] : ShouldConditionSkip) {
                // llvm::outs() << "   key: B" << key.first->getBlockID() << " " << key.second << " value: " << value << "\n";
                if (key.second == 0) {
                  // cast to FunctionContextLattice, set the isPruneBranch to true
                  static_cast<FunctionContextLattice*>(
                    PendingMerges[succBlock][0].first.get())
                    ->isPruneBranch = true;
                }
                else if (key.second == 1) {
                  static_cast<FunctionContextLattice*>(
                    PendingMerges[succBlock][1].first.get())
                    ->isPruneBranch = true;
                }
              }
              ShouldConditionSkip.clear();

              std::vector<const AnalysisState*> statesToMerge;
              for (const auto& item : PendingMerges[succBlock]) {
                statesToMerge.push_back(item.first.get());
              }
              auto mergedState = TheAnalysis.mergeStates(statesToMerge);

              LoopCounter mergedLoopCounts;
              for (const auto& item : PendingMerges[succBlock]) {
                const LoopCounter& counts = item.second;
                for (auto const& [loopHeader, count] : counts) {
                  if (mergedLoopCounts.lookup(loopHeader) < count) {
                    mergedLoopCounts[loopHeader] = count;
                  }
                }
              }

              /**
               * if is loop, last is condition
               */
              PendingMerges.erase(succBlock);

              /**
               * it maybe merge point or loop condition
               */
              // llvm::outs() << "Target succ block id is: " << succBlock->getBlockID() << "\n";
              // llvm::outs() << "is next block is loop? " << (isLoopHeader ? "true" : "false") << "\n";
              if (isLoopHeader) {
                // llvm::outs() << "is next block is loop, set mergedState as lastLoopState\n";
                if (worklist.size() > 0) {
                  auto& lastNode = worklist.back();
                  std::get<1>(lastNode) = std::move(mergedState);
                  // llvm::outs() << "update the last node state, the block id is: " << std::get<0>(lastNode)->getBlockID() << "\n";
                }
                else {
                  // llvm::outs() << "there are no node in worklist, it is bug! ================== \n";
                }
              }
              else {
                worklist.emplace_back(succBlock, std::move(mergedState), mergedLoopCounts);
              }
            }
          }
          else {
            // llvm::outs() << "    --> Successor B" << succBlock->getBlockID() << " is not a join point. Continuing.\n";
            // pathState->print(llvm::outs());
            worklist.emplace_back(succBlock, pathState ? pathState->clone() : nullptr, loopCounts);
          }
        }
      }
      // llvm::outs() << "\n================[ Join-Point Sync Walker Finished "
        // "]================\n";
    }

  private:
    const CFG& TheCFG;
    PathSensitiveAnalysis& TheAnalysis;
  };


  // ============================================================================
  // 4. PLUGIN BOILERPLATE (No changes needed)
  // ============================================================================
  class CFGVisitor : public RecursiveASTVisitor<CFGVisitor> {
  public:
    explicit CFGVisitor(ASTContext* Context) : Ctx(Context) {}

    bool VisitFunctionDecl(FunctionDecl* FD) {
      if (FD->isThisDeclarationADefinition() == false ||
        !FD->hasBody() ||
        Ctx->getSourceManager().isInSystemHeader(FD->getBeginLoc())) {
        return true;
      }

      AnalysingFD = FD;
      std::string FunctionName = std::string(AnalysingFD->getName());
      if (FunctionName != FunctionNameNeedAnalyze) {
        return true;
      }

      myASTContext = Ctx;
      SM = &Ctx->getSourceManager();
      FunctionParentMap = new clang::ParentMap(FD->getBody());

      for (unsigned i = 0; i < FD->getNumParams(); ++i) {
        const ParmVarDecl* Param = FD->getParamDecl(i);
        std::string ParamName = Param->getName().str();
        if (ParamName.empty()) {
          continue;
        }
        Actual2SpecName[ParamName] = "arg" + std::to_string(i);
      }

      auto cfg = CFG::buildCFG(FD, FD->getBody(), &FD->getASTContext(), CFG::BuildOptions());
      if (cfg) {
        SpecGenAnalysis analysis(FD->getASTContext());
        PathSensitiveWalker walker(*cfg, analysis);

        // 1. Run backward analysis to generate `requires`.
        llvm::outs() << "\n--- Running Backward Analysis for 'requires' ---\n";
        std::unique_ptr<AnalysisState> finalLatticeState = walker.backward_run();

        // 2. Export requires from the final lattice state at function entry.
        // if (finalLatticeState) {
        //   llvm::outs() << "finalLatticeState: \n";
        //   finalLatticeState->print(llvm::outs());
        // }

        if (finalLatticeState) {
          if (const auto* finalLattice =
            dyn_cast<FunctionContextLattice>(finalLatticeState.get())) {
            analysis.exportRequiresFromLattice(*finalLattice);
          }
        }
        else {
          llvm::outs() << "finalLatticeState (entry) is nullptr, it is bug! ================= \n";
        }

        // 3. Run forward analysis to generate `results`.
        // llvm::outs() << "\n--- Running Forward Analysis for 'results' ---\n";
        walker.run();

        currentFunctionSummary.name = FunctionName;
        currentFunctionSummary.qualified_name = buildQualifiedName(FD);
        postProcessFunctionSummary(currentFunctionSummary,
          UserDefineSummaryFile);

        // Helper function to check if a file is a header file
        auto isHeaderFile = [](const std::string& filePath) -> bool {
          size_t lastDot = filePath.find_last_of('.');
          if (lastDot == std::string::npos) return false;
          std::string ext = filePath.substr(lastDot);
          std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
          return ext == ".h" || ext == ".hpp" || ext == ".hh" || ext == ".c";
          };

        // Helper function to get file path from SourceLocation
        auto getFilePath = [this](clang::SourceLocation Loc) -> std::string {
          if (!Loc.isValid()) return "";
          llvm::StringRef original_path = SM->getFilename(Loc);
          if (original_path.empty()) return "";
          llvm::SmallString<256> abs_path(original_path);
          if (std::error_code ec = llvm::sys::fs::make_absolute(abs_path)) {
            return std::string(original_path);
          }
          return std::string(abs_path.str());
          };

        // Traverse all redeclarations to find declarations in header files
        for (FunctionDecl* Redecl : FD->redecls()) {
          // Skip the definition itself
          if (Redecl == FD || Redecl->isThisDeclarationADefinition()) {
            continue;
          }

          clang::SourceLocation DeclLoc = Redecl->getLocation();
          if (!DeclLoc.isValid()) {
            continue;
          }

          // Check if this declaration is in a header file
          std::string declFilePath = getFilePath(DeclLoc);
          if (!isHeaderFile(declFilePath)) {
            continue;
          }

          // Skip system headers
          if (Ctx->getSourceManager().isInSystemHeader(DeclLoc)) {
            continue;
          }

          // Create a copy of the summary for this declaration
          FunctionSummary headerSummary = currentFunctionSummary;
          headerSummary.qualified_name = buildQualifiedName(Redecl);

          // llvm::outs() << "Generating summary copy for declaration in header: "
            // << headerSummary.qualified_name << "\n";

          append_to_json_file(headerSummary.toJson(), UserDefineSummaryFile);
        }

        delete FunctionParentMap;
        return true;
      }
    }
  private:
    ASTContext* Ctx;
  };


  // ASTConsumer is the entry point for the Clang Plugin.
  class CFGTraversalConsumer : public ASTConsumer {
  public:
    explicit CFGTraversalConsumer(ASTContext* Context) : Visitor(Context) {}

    void HandleTranslationUnit(ASTContext& Context) override {
      Visitor.TraverseDecl(Context.getTranslationUnitDecl());
    }

  private:
    CFGVisitor Visitor;
  };

  // PluginAction is the entry point for the plugin action.
  class CFGTraversalPluginAction : public PluginASTAction {
  public:
    bool ParseArgs(const CompilerInstance& CI, const std::vector<std::string>& args) override {
      if (args.size() < 5) {
        llvm::errs() << "there are not enough args.\n";
        return false;
      }
      LibrarySummaryFile = args[0];
      UserDefineSummaryFile = args[1];
      FunctionNameNeedAnalyze = args[2];
      BugReportFile = args[3];

      LibraryFunctionModels = FunctionModelStore::loadFromJson(
        buildJsonDbFromFile(LibrarySummaryFile));
      LibraryFunctionModels.addSummaries(
        buildJsonDbFromFile(UserDefineSummaryFile));

      nlohmann::json protoJson = buildJsonDbFromFile(args[4]);
      for (auto it = protoJson.begin(); it != protoJson.end(); ++it) {
        FunctionPrototypeMapping[it.key()] = it.value();
      }

      // llvm::outs()
        // << "========== abstract-analysis Args parsed finish ==========\n";
      return true;
    }

    std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance& CI, StringRef InFile) override {
      return std::make_unique<CFGTraversalConsumer>(&CI.getASTContext());
    }
  };
}

// Register the plugin.
static FrontendPluginRegistry::Add<absval::CFGTraversalPluginAction>
X("cfg-traversal", "Traverse and record the requirements and results of functions");