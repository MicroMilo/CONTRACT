/*
 * DataStructures.h
 *
 * 数据结构定义，用于抽象值分析
 */

#ifndef DATA_STRUCTURES_H
#define DATA_STRUCTURES_H

#include "Types.h"
#include <nlohmann/json.hpp>
#include <vector>
#include <map>
#include <string>
#include <fstream>
#include <sstream>
#include <cstdio>

namespace absval {

  using json = nlohmann::json;

  // ============================================================================
  // 基础数据结构
  // ============================================================================

  /**
   * @brief 表示一个断言，如 {"dimension": "...", "state": "..."}
   */
  struct Assertion {
    std::string dimension;
    std::string state;
  };

  /**
   * @brief 表示包含断言列表的块
   */
  struct AssertionBlock {
    std::vector<Assertion> assertions;
  };

  /**
   * @brief 表示条件语句
   */
  struct Condition {
    std::string op;
    std::string value;
  };

  /**
   * @brief 表示"results"数组中的单个可能结果
   */
  struct ResultBlock {
    int id;
    Condition condition;
    std::map<std::string, AssertionBlock> effect; // "effect"是一个映射

    /**
     * @brief 转换为JSON格式
     */
    nlohmann::json toJson() const;

    /**
     * @brief 格式化打印到输出流
     */
    void prettyPrint(llvm::raw_ostream& os, int indent = 2) const;

    /**
     * @brief 根据参数前缀查找结果块
     */
    ResultBlock findResultBlockByName(std::string argPrefix) const;
  };


  /**
   * @brief 整个JSON对象的顶层结构
   */
  struct FunctionSummary {
    std::string name;
    std::string qualified_name;
    std::map<std::string, AssertionBlock> requires; // "requires"是一个映射
    std::vector<ResultBlock> results;

    /**
     * @brief 根据参数索引查询所有相关的ResultBlock
     */
    std::vector<ResultBlock> findResultBlocksForArg(unsigned int argIndex) const;

    /**
     * @brief 查询所有与返回值相关的ResultBlock
     */
    std::vector<ResultBlock> findResultBlocksForRetVal() const;

    /**
     * @brief 转换为JSON格式
     */
    nlohmann::json toJson() const;

    /**
     * @brief 格式化打印到输出流
     */
    void prettyPrint(llvm::raw_ostream& os, int indent = 2) const;
  };

  // ============================================================================
// JSON序列化支持
// ============================================================================

// 使用nlohmann::json的宏来定义序列化
  NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Assertion, dimension, state)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(AssertionBlock, assertions)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Condition, op, value)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ResultBlock, id, condition, effect)
    NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(FunctionSummary, name, qualified_name, requires, results)

    inline nlohmann::json ResultBlock::toJson() const {
    nlohmann::json j = *this;
    return j;
  }

  inline void ResultBlock::prettyPrint(llvm::raw_ostream& os, int indent) const {
    // 直接调用 toJson() 函数，并使用其 dump() 方法进行格式化输出。
    // dump() 方法的参数是缩进的空格数。
    os << toJson().dump(indent) << "\n";
  }

  ResultBlock ResultBlock::findResultBlockByName(std::string argPrefix) const {
    ResultBlock resultBlock;
    resultBlock.id = id;
    resultBlock.condition = condition;
    for (const auto& effect_pair : effect) {
      const std::string& key = effect_pair.first;
      if (key == argPrefix || key.rfind(argPrefix + "->", 0) == 0 ||
        key.rfind(argPrefix + ".", 0) == 0) {
        resultBlock.effect[key] = effect_pair.second;
      }
    }
    if (resultBlock.effect.empty()) {
      resultBlock.id = -1; // Indicate no matching effect found
    }
    return resultBlock;
  }

  /**
   * @brief 根据参数索引查询所有相关的 ResultBlock。
   *        它会查找 'effect' 中包含 "argN", "*argN", "argN->field" 等键的
   * ResultBlock。
   * @param argIndex 参数的索引 (0-based)。
   * @return 一个包含所有相关 ResultBlock 的 const 指针的
   * vector。如果找不到，则返回空 vector。
   */
  std::vector<ResultBlock> FunctionSummary::findResultBlocksForArg(unsigned int argIndex) const {
    std::vector<ResultBlock> relevantBlocks;
    std::string argPrefix = "arg" + std::to_string(argIndex);

    for (const auto& block : results) {
      ResultBlock resultBlock = block.findResultBlockByName(argPrefix);
      if (resultBlock.id != -1) {
        relevantBlocks.push_back(resultBlock);
      }
    }

    return relevantBlocks;
  }

  /**
   * @brief 查询所有与返回值 ('retVal') 相关的 ResultBlock。
   * @return 一个包含所有相关 ResultBlock 的 const 指针的
   * vector。如果找不到，则返回空 vector。
   */
  std::vector<ResultBlock> FunctionSummary::findResultBlocksForRetVal() const {
    std::vector<ResultBlock> relevantBlocks;
    std::string argPrefix = "retVal";

    for (const auto& block : results) {
      ResultBlock resultBlock;
      resultBlock.id = block.id;
      resultBlock.condition = block.condition;
      for (const auto& effect_pair : block.effect) {
        const std::string& key = effect_pair.first;
        if (key == argPrefix || key.rfind(argPrefix + "->", 0) == 0 ||
          key.rfind(argPrefix + ".", 0) == 0) {
          resultBlock.effect[key] = effect_pair.second;
          relevantBlocks.push_back(resultBlock);
        }
      }
    }

    return relevantBlocks;
  }

  /**
 * @brief 将 FunctionSummary 转换为一个 nlohmann::json 对象。
 * @details
 *   利用您提供的 NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE 宏，
 *   nlohmann::json 库可以自动完成 C++ 结构体到 JSON 对象的转换。
 * @return 一个代表此 FunctionSummary 的 nlohmann::json 对象。
 */
  inline nlohmann::json FunctionSummary::toJson() const {
    // `*this` 是指向当前 FunctionSummary 对象的引用。
    // nlohmann::json 的赋值操作符重载会自动调用您定义的宏来进行转换。
    nlohmann::json j = *this;
    return j;
  }

  /**
   * @brief 将 FunctionSummary 以人类可读的格式打印到指定的 ostream。
   * @param os 要打印到的输出流
   * @param indent 空格缩进的数量，用于美化输出。
   */
  inline void FunctionSummary::prettyPrint(llvm::raw_ostream& os,
    int indent) const {
    // 直接调用 toJson() 函数，并使用其 dump() 方法进行格式化输出。
    // dump() 方法的参数是缩进的空格数。
    os << toJson().dump(indent) << "\n";
  }


  // ============================================================================
  // 错误报告结构
  // ============================================================================

  /**
   * @brief 错误报告结构
   */
  struct BugReport {
    std::string File;
    std::string Function;
    unsigned Line;
    std::string Expr;
    std::string Message;
    std::string Time;

    /**
     * @brief 转换为JSON格式
     */
    void to_json(nlohmann::json& j) const {
      j = nlohmann::json{ {"file", File},     {"function", Function}, {"line", Line},
               {"variable", Expr}, {"message", Message},   {"time", Time} };
    }
  };

  // ============================================================================
  // 未检查状态信息
  // ============================================================================

  /**
   * @brief 未检查状态信息结构
   */
  struct UncheckedStateInfo {
    std::map<std::string, std::string> formal2actual;
    std::vector<ResultBlock> resultBlocks;
  };

  // ============================================================================
  // 简化的条件结构
  // ============================================================================
  /**
   * @brief 最终的简化条件结构体
   */
  struct SimplifiedCondition {
    SimpleOp Op = SimpleOp::UNKNOWN;
    SimpleValue Val = SimpleValue::UNKNOWN;
    llvm::APInt RawValue; // 当Val是RAW_NUMBER时，存储具体数值
    std::string VariableName; // 当Val是VARIABLE时，存储变量名

    /**
     * @brief 辅助函数，用于反转操作符（例如，处理else分支）
     */
    void invert();
  };

  /**
   * @brief 辅助函数，用于反转操作符 (例如，处理 else 分支)
   */
  void SimplifiedCondition::invert() {
    switch (Op) {
    case SimpleOp::EQ:
      Op = SimpleOp::NEQ;
      break;
    case SimpleOp::NEQ:
      Op = SimpleOp::EQ;
      break;
    case SimpleOp::GT:
      Op = SimpleOp::LTE;
      break;
    case SimpleOp::GTE:
      Op = SimpleOp::LT;
      break;
    case SimpleOp::LT:
      Op = SimpleOp::GTE;
      break;
    case SimpleOp::LTE:
      Op = SimpleOp::GT;
      break;
    default:
      break; // ALWAYS_TRUE 和 UNKNOWN 保持不变
    }
  }

  /**
* @brief 表示变量的区间范围
*
* 用于跟踪变量在条件分支中的数值范围信息
*/
  struct VariableRange {
    bool hasLowerBound;      // 是否有下界
    bool hasUpperBound;      // 是否有上界
    llvm::APInt lowerBound;  // 下界值
    llvm::APInt upperBound;  // 上界值
    bool isExclusiveLower;   // 下界是否严格大于（不包含等于）
    bool isExclusiveUpper;   // 上界是否严格小于（不包含等于）

    VariableRange() : hasLowerBound(false), hasUpperBound(false),
      lowerBound(32, 0, false), upperBound(32, 0, false),
      isExclusiveLower(false), isExclusiveUpper(false) {
    }

    bool operator==(const VariableRange& other) const {
      return hasLowerBound == other.hasLowerBound &&
        hasUpperBound == other.hasUpperBound &&
        lowerBound == other.lowerBound &&
        upperBound == other.upperBound &&
        isExclusiveLower == other.isExclusiveLower &&
        isExclusiveUpper == other.isExclusiveUpper;
    }

    // 检查值是否在区间内
    bool contains(const llvm::APInt& value) const {
      if (hasLowerBound) {
        if (isExclusiveLower && value.sle(lowerBound)) return false;
        if (!isExclusiveLower && value.slt(lowerBound)) return false;
      }
      if (hasUpperBound) {
        if (isExclusiveUpper && value.sge(upperBound)) return false;
        if (!isExclusiveUpper && value.sgt(upperBound)) return false;
      }
      return true;
    }

    // 合并两个区间
    void merge(const VariableRange& other) {
      // 下界合并：取较大的下界
      if (other.hasLowerBound) {
        if (!hasLowerBound || other.lowerBound.sgt(lowerBound)) {
          lowerBound = other.lowerBound;
          isExclusiveLower = other.isExclusiveLower;
          hasLowerBound = true;
        }
        else if (other.lowerBound == lowerBound) {
          // 如果下界相等，取更严格的约束
          isExclusiveLower = isExclusiveLower || other.isExclusiveLower;
        }
      }

      // 上界合并：取较小的上界
      if (other.hasUpperBound) {
        if (!hasUpperBound || other.upperBound.slt(upperBound)) {
          upperBound = other.upperBound;
          isExclusiveUpper = other.isExclusiveUpper;
          hasUpperBound = true;
        }
        else if (other.upperBound == upperBound) {
          // 如果上界相等，取更严格的约束
          isExclusiveUpper = isExclusiveUpper || other.isExclusiveUpper;
        }
      }
    }

    // 转换为字符串表示
    std::string toString() const {
      std::string result;
      if (hasLowerBound) {
        result += (isExclusiveLower ? "(" : "[");
        // 修正：使用正确的 toString 方法
        llvm::SmallString<32> lowerStr;
        lowerBound.toString(lowerStr, 10, true);
        result += lowerStr.str();
      }
      else {
        result += "(-∞";
      }

      result += ", ";

      if (hasUpperBound) {
        // 修正：使用正确的 toString 方法
        llvm::SmallString<32> upperStr;
        upperBound.toString(upperStr, 10, true);
        result += upperStr.str();
        result += (isExclusiveUpper ? ")" : "]");
      }
      else {
        result += "+∞)";
      }
      return result;
    }
  };
} // namespace absval

#endif // DATA_STRUCTURES_H
