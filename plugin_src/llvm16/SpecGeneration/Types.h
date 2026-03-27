/*
 * Types.h
 *
 * 基础类型定义和枚举，用于抽象值分析
 */

#ifndef TYPES_H
#define TYPES_H

#include "llvm/ADT/APInt.h"
#include "llvm/ADT/SmallString.h"
#include "llvm/Support/raw_ostream.h"
#include <string>
#include <algorithm>
#include <cctype>

namespace absval {

  // ============================================================================
  // 运算符词汇表
  // ============================================================================

  /**
   * @brief 简化操作符枚举
   *
   * 表示条件表达式中的比较操作符，用于简化复杂的条件判断
   */
  enum class SimpleOp {
    EQ,          // ==
    NEQ,         // !=
    GT,          // >
    GTE,         // >=
    LT,          // <
    LTE,         // <=
    ALWAYS_TRUE, // 无条件为真
    UNKNOWN      // 未知或无法简化
  };

  /**
   * @brief 简化值类型枚举
   *
   * 表示条件表达式右侧的值类型，用于分类和简化
   */
  enum class SimpleValue {
    NULL_PTR,    // 空指针
    ZERO,        // 零值
    END_OF_FILE, // 通常是 -1
    RAW_NUMBER,  // 具体数值
    VARIABLE,    // 变量比较
    UNKNOWN      // 未知类型
  };

  // ============================================================================
  // 指针和内存状态枚举
  // ============================================================================

  /**
   * @brief 指针值状态枚举
   *
   * 表示指针变量的当前状态，从最不具体到最具体：
   * UNDEFINED (⊤) → UNCHECKED → POINTER_UNINIT → NULL_PTR/DANGLING → VALID (⊥)
   */
  enum class PointerValueState {
    // 顶部元素：最不具体的状态，表示"我们不知道"或"不是指针"
    UNDEFINED,

    // 未检查状态：指针状态依赖于条件检查
    UNCHECKED,

    // 指针未初始化：已分配但未设置值
    POINTER_UNINIT,

    // 空指针：明确为NULL
    NULL_PTR,

    // 悬空指针：指向已释放的内存
    DANGLING,

    // 底部元素：最具体的状态，表示"有效指针"
    VALID
  };

  /**
   * @brief 内存分配类型枚举
   *
   * 表示内存是如何分配的
   */
  enum class AllocationType {
    UNDEFINED,   // 未定义
    HEAP,        // 堆分配
    STACK        // 栈分配
  };

  /**
   * @brief 内存值状态枚举
   *
   * 表示内存内容的状态
   */
  enum class MemoryValueState {
    UNDEFINED,   // 未定义
    UNINIT,      // 未初始化
    INIT         // 已初始化
  };

  // ============================================================================
  // 工具函数
  // ============================================================================

  /**
   * @brief 将 SimpleOp 枚举转换为字符串
   */
  std::string opToString(SimpleOp op) {
    switch (op) {
    case SimpleOp::EQ:
      return "EQ";
    case SimpleOp::NEQ:
      return "NEQ";
    case SimpleOp::GT:
      return "GT";
    case SimpleOp::GTE:
      return "GTE";
    case SimpleOp::LT:
      return "LT";
    case SimpleOp::LTE:
      return "LTE";
    case SimpleOp::ALWAYS_TRUE:
      return "ALWAYS_TRUE";
    default:
      return "UNKNOWN";
    }
  }

  /**
   * @brief 将 SimpleValue 枚举和 RawValue 转换为字符串
   */
  std::string valueToString(SimpleValue val, const llvm::APInt& rawValue) {
    switch (val) {
    case SimpleValue::NULL_PTR:
      return "NULL";
    case SimpleValue::ZERO:
      return "ZERO";
    case SimpleValue::END_OF_FILE:
      return "EOF";
    case SimpleValue::RAW_NUMBER: {
      // APInt::toString() 能够将任意位宽的整数转为字符串
      // 参数10表示十进制，true表示有符号
      llvm::SmallString<32> Str;              // 预先分配缓冲区
      rawValue.toString(Str, 10, true); // 十进制，有符号
      return std::string(Str.str());
    }
    case SimpleValue::VARIABLE:
      return "VARIABLE";
    default:
      return "UNKNOWN";
    }
  }

  /**
   * @brief 字符串转 PointerValueState（不区分大小写）
   */
  inline PointerValueState StringToPointerValueState(const std::string& str) {
    std::string s = str;
    std::transform(s.begin(), s.end(), s.begin(), ::toupper);
    if (s == "UNDEFINED")
      return PointerValueState::UNDEFINED;
    if (s == "VALID")
      return PointerValueState::VALID;
    if (s == "NULL" || s == "NULL_PTR")
      return PointerValueState::NULL_PTR;
    if (s == "DANGLING")
      return PointerValueState::DANGLING;
    if (s == "UNCHECKED")
      return PointerValueState::UNCHECKED;
    if (s == "UNINIT")
      return PointerValueState::POINTER_UNINIT;
    // 默认返回 UNDEFINED
    return PointerValueState::UNDEFINED;
  }

  /**
   * @brief 字符串转 AllocationType（不区分大小写）
   */
  inline AllocationType StringToAllocationType(const std::string& str) {
    std::string s = str;
    std::transform(s.begin(), s.end(), s.begin(), ::toupper);
    if (s == "HEAP")
      return AllocationType::HEAP;
    if (s == "STACK")
      return AllocationType::STACK;
    return AllocationType::UNDEFINED;
  }

  /**
   * @brief 字符串转 MemoryValueState（不区分大小写）
   */
  inline MemoryValueState StringToMemoryValueState(const std::string& str) {
    std::string s = str;
    std::transform(s.begin(), s.end(), s.begin(), ::toupper);
    if (s == "INIT")
      return MemoryValueState::INIT;
    if (s == "UNINIT")
      return MemoryValueState::UNINIT;
    return MemoryValueState::UNDEFINED;
  }

  /**
   * @brief 将 PointerValueState 枚举转换为字符串
   */
  std::string pointerStateToString(PointerValueState state) {
    switch (state) {
    case PointerValueState::NULL_PTR:
      return "NULL";
    case PointerValueState::VALID:
      return "VALID";
    case PointerValueState::DANGLING:
      return "DANGLING";
    case PointerValueState::UNCHECKED:
      return "UNCHECKED";
    case PointerValueState::POINTER_UNINIT:
      return "UNINIT";
    default:
      return "UNDEFINED";
    }
  }

  /**
   * @brief 将 MemoryValueState 枚举转换为字符串
   */
  std::string memoryStateToString(MemoryValueState state) {
    switch (state) {
    case MemoryValueState::INIT:
      return "INIT";
    case MemoryValueState::UNINIT:
      return "UNINIT";
    default:
      return "UNDEFINED";
    }
  }

  /**
   * @brief 将 AllocationType 枚举转换为字符串
   */
  std::string allocationTypeToString(AllocationType type) {
    switch (type) {
    case AllocationType::HEAP:
      return "HEAP";
    case AllocationType::STACK:
      return "STACK";
    default:
      return "UNDEFINED";
    }
  }
} // namespace absval

#endif // TYPES_H
