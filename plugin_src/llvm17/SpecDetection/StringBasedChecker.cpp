/*
 * StringBasedChecker.cpp
 *
 * 基于字符串的路径敏感检查器
 * 不使用 Region，直接使用字符串进行状态跟踪
 */

#include "clang/AST/Decl.h"
#include "clang/AST/ParentMap.h"
#include "clang/StaticAnalyzer/Checkers/BuiltinCheckerRegistration.h"
#include "clang/StaticAnalyzer/Core/BugReporter/BugType.h"
#include "clang/StaticAnalyzer/Core/Checker.h"
#include "clang/StaticAnalyzer/Core/CheckerManager.h"
#include "clang/StaticAnalyzer/Core/PathSensitive/CallEvent.h"
#include "clang/StaticAnalyzer/Core/PathSensitive/CheckerContext.h"
#include "clang/StaticAnalyzer/Core/PathSensitive/ProgramState.h"
#include "clang/StaticAnalyzer/Core/PathSensitive/ProgramStateTrait.h"
#include "clang/StaticAnalyzer/Core/PathSensitive/SymExpr.h"
#include "clang/StaticAnalyzer/Core/PathSensitive/SymbolManager.h"
#include <optional>
#include "llvm/Support/JSON.h"
#include "llvm/Support/raw_ostream.h"
#include "clang/StaticAnalyzer/Frontend/CheckerRegistry.h"
#include <fstream>
#include <memory>
#include <string>
#include <vector>
#include <map>
#include <set>

#include "StringBasedSpec.h"

 // ============================================================================
 // 条件匹配函数实现
 // ============================================================================


std::string operatorToString(Operator op) {
    switch (op) {
    case Operator::EQ:   return "EQ";
    case Operator::NEQ:  return "NEQ";
    case Operator::GT:   return "GT";
    case Operator::LT:   return "LT";
    case Operator::GTE:  return "GTE";
    case Operator::LTE:  return "LTE";
    default:             return "EQ";
    }
}

Operator stringToOperator(const std::string& opStr) {
    if (opStr == "EQ")   return Operator::EQ;
    if (opStr == "NEQ")  return Operator::NEQ;
    if (opStr == "GT")   return Operator::GT;
    if (opStr == "LT")   return Operator::LT;
    if (opStr == "GTE")  return Operator::GTE;
    if (opStr == "LTE")  return Operator::LTE;
    return Operator::EQ; // 默认值
}

bool basicConditionMatch(const Condition& condition,
    const std::string& effectiveOp,
    const std::string& constValue) {
    return condition.op == effectiveOp && condition.value == constValue;
}

bool smartConditionMatch(const Condition& condition,
    const std::string& effectiveOp,
    const std::string& constValue) {
    // 1) 先做严格匹配
    if (basicConditionMatch(condition, effectiveOp, constValue)) {
        return true;
    }

    // 2) 统一值域：ZERO/0 与 NULL/VALID 的处理
    auto isZeroLike = [](const std::string& v) {
        return v == "ZERO" || v == "0";
        };
    auto isNullLike = [](const std::string& v) {
        return v == "NULL" || v == "null";
        };
    auto isValidLike = [](const std::string& v) {
        return v == "VALID" || v == "valid";
        };

    // 分支(调用点)作为"coarser/外层条件"，规格 condition 作为"stricter/内层条件"。
    // 只有当规格的条件是分支条件的子集时才认为匹配。

    // 指针域：NEQ NULL 等价 VALID
    if ((isNullLike(constValue) && isNullLike(condition.value)) ||
        (isNullLike(constValue) && isValidLike(condition.value))) {
        // branch: effectiveOp, constValue(NULL)
        // spec: condition.op with value NULL or VALID
        if (effectiveOp == "ALWAYS_TRUE") return true;
        if (effectiveOp == "EQ") {
            // 只有 EQ NULL 才匹配
            return isNullLike(condition.value) && condition.op == "EQ";
        }
        if (effectiveOp == "NEQ") {
            // NEQ NULL 匹配 spec 的 NEQ NULL 或 VALID
            return (isNullLike(condition.value) && condition.op == "NEQ") || isValidLike(condition.value);
        }
        // 其他操作符暂不做指针域匹配
        return false;
    }

    // 数值域：仅当两边均为 ZERO/0 时才进入数值域匹配
    if (isZeroLike(constValue) && isZeroLike(condition.value)) {
        // 分支为外层条件（更宽），规格为内层（更窄）
        if (effectiveOp == "ALWAYS_TRUE") return true;
        if (effectiveOp == "EQ") {
            return condition.op == "EQ";
        }
        if (effectiveOp == "NEQ") {
            return condition.op == "GT" || condition.op == "LT" || condition.op == "NEQ";
        }
        if (effectiveOp == "GT") {
            return condition.op == "GT";
        }
        if (effectiveOp == "GTE") {
            return condition.op == "GT" || condition.op == "EQ" || condition.op == "GTE";
        }
        if (effectiveOp == "LT") {
            return condition.op == "LT";
        }
        if (effectiveOp == "LTE") {
            return condition.op == "LT" || condition.op == "EQ" || condition.op == "LTE";
        }
        return false;
    }

    // 其他域：不做启发式
    return false;
}

using namespace clang;
using namespace ento;

// 为 std::string 添加 Profile 支持
namespace llvm {
    template<>
    struct DefaultFoldingSetTrait<std::string> {
        static void Profile(const std::string& X, FoldingSetNodeID& ID) {
            ID.AddString(X);
        }
    };
}

namespace {
    struct CallInfo {
        const CallExpr* CE;
        const FunctionSummary* Summary;

        CallInfo(const CallEvent& Call)
            : CE(dyn_cast<CallExpr>(Call.getOriginExpr())) {
            Summary = nullptr;
        }

        CallInfo(const CallExpr* CE, FunctionSummary* Summary)
            : CE(CE), Summary(Summary) {
        }

        // 新增：从 CallExpr* 构造
        CallInfo(const CallExpr* CE)
            : CE(CE) {
            Summary = nullptr;
        }

        // getter setter
        const CallExpr* getCallExpr() const { return CE; }
        const FunctionSummary* getFunctionSummary() const { return Summary; }
        void setFunctionSummary(const FunctionSummary* thisSummary) { Summary = thisSummary; }

        // Required for being a member of a ProgramState-tracked object.
        void Profile(llvm::FoldingSetNodeID& ID) const {
            ID.AddPointer(CE);
            if (Summary) {
                ID.AddPointer(Summary);
            }
        }

        bool operator==(const CallInfo& Other) const {
            return CE == Other.CE;
        }
    };

    // ============================================================================
    // 字符串状态管理
    // ============================================================================

    /**
     * @brief 变量状态，使用字符串表示
     */
    class VarState {
    public:
        enum PointerValueState {
            POINTER_UNDEFINED,
            VALID,
            NULL_PTR,
            DANGLING,
            POINTER_UNCHECKED,
            POINTER_UNINIT
        };

        enum MemoryValueState {
            MEMORY_UNDEFINED,
            MEMORY_UNCHECKED,
            INIT,
            MEMORY_UNINIT
        };

        enum AllocationType {
            ALLOC_UNDEFINED,
            HEAP,
            STACK
        };

    public:

    private:
        PointerValueState P;
        MemoryValueState M;
        AllocationType AllocType;
        bool isUnchecked;
        // 仅在 isUnchecked == true 时有意义：在所有可能的结果中，该变量的“最弱”指针状态
        // 按照 UNINIT <= DANGLING <= NULL <= VALID 的顺序取最小值。
        PointerValueState WeakestPtr;

        // ⭐ 状态快照栈：用于保存 UNCHECKED 之前的状态
        struct StateSnapshot {
            PointerValueState P;
            MemoryValueState M;
            AllocationType AllocType;

            StateSnapshot(PointerValueState p, MemoryValueState m, AllocationType a)
                : P(p), M(m), AllocType(a) {
            }
        };
        std::vector<StateSnapshot> stateStack;

    public:
        VarState() : P(VALID), M(MEMORY_UNDEFINED),
            AllocType(STACK), isUnchecked(false), WeakestPtr(POINTER_UNDEFINED) {
        }

        VarState(PointerValueState ps, MemoryValueState ms, AllocationType as,
            bool unchecked = false)
            : P(ps), M(ms), AllocType(as),
            isUnchecked(unchecked), WeakestPtr(POINTER_UNDEFINED) {
        }

        // Getters
        PointerValueState getPointerValueState() const { return P; }
        MemoryValueState getMemoryValueState() const { return M; }
        AllocationType getAllocationType() const { return AllocType; }
        bool getUnchecked() const { return isUnchecked; }
        PointerValueState getWeakestPointerState() const { return WeakestPtr; }

        // Setters
        void setPointerValueState(PointerValueState ps) {
            if (ps == PointerValueState::POINTER_UNDEFINED) {
                P = PointerValueState::VALID;
            }
            else {
                P = ps;
            }
        }
        void setMemoryValueState(MemoryValueState ms) {
            if (ms == MemoryValueState::MEMORY_UNDEFINED) {
                M = MemoryValueState::INIT;
            }
            else {
                M = ms;
            }
        }
        void setAllocationType(AllocationType as) {
            if (as == AllocationType::ALLOC_UNDEFINED) {
                AllocType = AllocationType::STACK;
            }
            else {
                AllocType = as;
            }
        }
        void setUnchecked(bool unchecked) {
            if (unchecked && !isUnchecked) {
                // ⭐ 设置为 UNCHECKED 时：保存当前状态到栈
                stateStack.push_back(StateSnapshot(P, M, AllocType));
                isUnchecked = true;
                setPointerValueState(POINTER_UNCHECKED);
                setMemoryValueState(MEMORY_UNCHECKED);
            }
            else if (!unchecked && isUnchecked) {
                // ⭐ 取消 UNCHECKED 时：从栈恢复状态
                if (!stateStack.empty()) {
                    const StateSnapshot& snapshot = stateStack.back();
                    P = snapshot.P;
                    M = snapshot.M;
                    AllocType = snapshot.AllocType;
                    stateStack.pop_back();
                    isUnchecked = false;
                    // 离开 UNCHECKED，最弱状态失效
                    WeakestPtr = POINTER_UNDEFINED;
                }
                else {
                    // 栈为空，只清除 UNCHECKED 标记
                    isUnchecked = false;
                    WeakestPtr = POINTER_UNDEFINED;
                }
            }
            // 如果状态没有变化（如 true->true 或 false->false），不做任何操作
        }

        // 状态检查方法
        bool isValid() const { return P == VALID; }
        bool isNull() const { return P == NULL_PTR; }
        bool isDangling() const { return P == DANGLING; }
        bool isUninitialized() const { return P == POINTER_UNINIT; }

        bool isInitialized() const { return M == INIT; }
        bool isHeapAllocated() const { return AllocType == HEAP; }

        // ⭐ 栈管理辅助方法
        bool hasStateInStack() const { return !stateStack.empty(); }
        size_t getStackDepth() const { return stateStack.size(); }

        // 清空栈（调试或重置用）
        void clearStack() { stateStack.clear(); }

        // ⭐ 调试：打印栈状态
        void printStack(llvm::raw_ostream& OS) const {
            OS << "State Stack (depth=" << stateStack.size() << "):\n";
            for (size_t i = 0; i < stateStack.size(); ++i) {
                const StateSnapshot& snap = stateStack[i];
                OS << "  [" << i << "] P=" << pointerStateToString(snap.P)
                    << ", M=" << memoryStateToString(snap.M)
                    << ", Alloc=" << allocationTypeToString(snap.AllocType) << "\n";
            }
        }

        // 工具函数：字符串转 PointerValueState（不区分大小写）
        PointerValueState StringToPointerValueState(const std::string& str) const {
            std::string s = str;
            std::transform(s.begin(), s.end(), s.begin(), ::toupper);
            if (s == "UNDEFINED")
                return PointerValueState::POINTER_UNDEFINED;
            if (s == "VALID")
                return PointerValueState::VALID;
            if (s == "NULL" || s == "NULL_PTR")
                return PointerValueState::NULL_PTR;
            if (s == "DANGLING")
                return PointerValueState::DANGLING;
            if (s == "POINTER_UNINIT" || s == "UNINIT")
                return PointerValueState::POINTER_UNINIT;
            if (s == "UNCHECKED")
                return PointerValueState::POINTER_UNCHECKED;
            // 默认返回 UNDEFINED
            return PointerValueState::POINTER_UNDEFINED;
        }

        // 工具函数：字符串转 AllocationType（不区分大小写）
        AllocationType StringToAllocationType(const std::string& str) const {
            std::string s = str;
            std::transform(s.begin(), s.end(), s.begin(), ::toupper);
            if (s == "HEAP")
                return AllocationType::HEAP;
            if (s == "STACK")
                return AllocationType::STACK;
            return AllocationType::ALLOC_UNDEFINED;
        }

        // 工具函数：字符串转 MemoryValueState（不区分大小写）
        MemoryValueState StringToMemoryValueState(const std::string& str) const {
            std::string s = str;
            std::transform(s.begin(), s.end(), s.begin(), ::toupper);
            if (s == "INIT")
                return MemoryValueState::INIT;
            if (s == "UNINIT")
                return MemoryValueState::MEMORY_UNINIT;
            if (s == "UNCHECKED")
                return MemoryValueState::MEMORY_UNCHECKED;
            return MemoryValueState::MEMORY_UNDEFINED;
        }

        int getPointerValueStateRank() const {
            if (isUnchecked) {
                return weakestPointerRank(WeakestPtr);
            }
            return weakestPointerRank(P);
        }

        // 将 PointerValueState 枚举转换为字符串
        static std::string pointerStateToString(const PointerValueState state) {
            switch (state) {
            case PointerValueState::NULL_PTR:
                return "NULL";
            case PointerValueState::VALID:
                return "VALID";
            case PointerValueState::DANGLING:
                return "DANGLING";
            case PointerValueState::POINTER_UNCHECKED:
                return "UNCHECKED";
            case PointerValueState::POINTER_UNINIT:
                return "POINTER_UNINIT";
            default:
                return "UNDEFINED";
            }
        }

        // 将 MemoryValueState 枚举转换为字符串
        static std::string memoryStateToString(const MemoryValueState state) {
            switch (state) {
            case MemoryValueState::INIT:
                return "INIT";
            case MemoryValueState::MEMORY_UNINIT:
                return "UNINIT";
            case MemoryValueState::MEMORY_UNCHECKED:
                return "UNCHECKED";
            default:
                return "UNDEFINED";
            }
        }

        // 将 AllocationType 枚举转换为字符串
        static std::string allocationTypeToString(const AllocationType type) {
            switch (type) {
            case AllocationType::HEAP:
                return "HEAP";
            case AllocationType::STACK:
                return "STACK";
            default:
                return "UNDEFINED";
            }
        }

        // 规格中的 PointerStatus 合并顺序：UNINIT <= DANGLING <= NULL <= VALID
        static int weakestPointerRank(PointerValueState S) {
            switch (S) {
            case POINTER_UNINIT:  return 0;
            case DANGLING:        return 1;
            case NULL_PTR:        return 2;
            case VALID:           return 3;
            default:              return 4; // UNCHECKED / UNDEFINED 等不参与比较，视为“未知/最强”
            }
        }

        // 用来自规格结果更新当前 UNCHECKED 变量的“最弱指针状态”
        void updateWeakestPointerState(PointerValueState S) {
            if (S == POINTER_UNDEFINED || S == POINTER_UNCHECKED)
                return;
            if (WeakestPtr == POINTER_UNDEFINED ||
                weakestPointerRank(S) < weakestPointerRank(WeakestPtr)) {
                WeakestPtr = S;
            }
        }

        // 强于 PVS, false 则报告 bug 
        bool comparePointerValueState(PointerValueState PVS) const {
            IndentRAII Indent;
            // indented_outs() << "Comparing PointerValueState: "
                // << pointerStateToString(P) << ", self with required state: "
                // << pointerStateToString(PVS) << "\n";
            if (P == PointerValueState::POINTER_UNDEFINED)
                return true;
            if (PVS == PointerValueState::POINTER_UNDEFINED)
                return true;

            if (isUnchecked) {
                if (P == PointerValueState::VALID)
                    return true;
                return getPointerValueStateRank() >= VarState::weakestPointerRank(PVS);
            }

            if (P == PVS)
                return true;
            if (P == PointerValueState::VALID)
                return true;
            if (PVS == PointerValueState::VALID)
                return false;
            if (P == PointerValueState::NULL_PTR)
                return true;
            if (PVS == PointerValueState::NULL_PTR)
                return false;
            if (P == PointerValueState::DANGLING)
                return true;
            if (PVS == PointerValueState::DANGLING)
                return false;
            if (P == PointerValueState::POINTER_UNINIT)
                return true;
            if (PVS == PointerValueState::POINTER_UNINIT)
                return false;
            return false;
        }

        bool compareMemoryValueState(MemoryValueState MVS) const {
            IndentRAII Indent;
            // indented_outs() << "Comparing MemoryValueState: "
                // << memoryStateToString(M) << " , self with required state: "
                // << memoryStateToString(MVS) << "\n";
            if (M == MemoryValueState::INIT)
                return true;
            if (MVS == MemoryValueState::MEMORY_UNDEFINED)
                return true;
            if (M == MVS) {
                return true;
            }
            return false;
        }

        // 用于 ProgramState 的必要方法
        bool operator==(const VarState& Other) const {
            return P == Other.P &&
                M == Other.M &&
                AllocType == Other.AllocType &&
                isUnchecked == Other.isUnchecked &&
                WeakestPtr == Other.WeakestPtr;
        }

        void Profile(llvm::FoldingSetNodeID& ID) const {
            ID.AddInteger(static_cast<unsigned>(P));
            ID.AddInteger(static_cast<unsigned>(M));
            ID.AddInteger(static_cast<unsigned>(AllocType));
            ID.AddBoolean(isUnchecked);
            ID.AddInteger(static_cast<unsigned>(WeakestPtr));
        }

        void dumpToStream(llvm::raw_ostream& OS) const {
            OS << "VarState(ptr:";
            switch (P) {
            case POINTER_UNDEFINED: OS << "POINTER_UNDEFINED"; break;
            case VALID: OS << "VALID"; break;
            case NULL_PTR: OS << "NULL"; break;
            case DANGLING: OS << "DANGLING"; break;
            case POINTER_UNCHECKED: OS << "UNCHECKED"; break;
            case POINTER_UNINIT: OS << "POINTER_UNINIT"; break;
            }
            OS << ", mem:";
            switch (M) {
            case MEMORY_UNDEFINED: OS << "MEMORY_UNDEFINED"; break;
            case INIT: OS << "INIT"; break;
            case MEMORY_UNINIT: OS << "UNINIT"; break;
            case MEMORY_UNCHECKED: OS << "UNCHECKED"; break;
            }
            OS << ", alloc:";
            switch (AllocType) {
            case ALLOC_UNDEFINED: OS << "ALLOC_UNDEFINED"; break;
            case HEAP: OS << "HEAP"; break;
            case STACK: OS << "STACK"; break;
            }
            if (isUnchecked) {
                OS << ", UNCHECKED";
                OS << ", weakestPtr=" << pointerStateToString(WeakestPtr);
            }
            OS << ")\n";
        }

        // 调试输出
        void dump(llvm::raw_ostream& OS) const {
            OS << "VarState(ptr:";
            switch (P) {
            case POINTER_UNDEFINED: OS << "POINTER_UNDEFINED"; break;
            case VALID: OS << "VALID"; break;
            case NULL_PTR: OS << "NULL"; break;
            case DANGLING: OS << "DANGLING"; break;
            case POINTER_UNCHECKED: OS << "UNCHECKED"; break;
            case POINTER_UNINIT: OS << "POINTER_UNINIT"; break;
            }
            OS << ", mem:";
            switch (M) {
            case MEMORY_UNDEFINED: OS << "MEMORY_UNDEFINED"; break;
            case INIT: OS << "INIT"; break;
            case MEMORY_UNINIT: OS << "UNINIT"; break;
            case MEMORY_UNCHECKED: OS << "UNCHECKED"; break;
            }
            OS << ", alloc:";
            switch (AllocType) {
            case ALLOC_UNDEFINED: OS << "ALLOC_UNDEFINED"; break;
            case HEAP: OS << "HEAP"; break;
            case STACK: OS << "STACK"; break;
            }
            if (isUnchecked) {
                OS << ", UNCHECKED";
                OS << ", weakestPtr=" << pointerStateToString(WeakestPtr);
            }
            OS << ")\n";
        }
    };

    void applySingleAssertion(VarState& current,
        const Assertion& assertion,
        bool& touchedPtr,
        bool& touchedMem) {
        if (assertion.dimension == "PointerStatus") {
            current.setPointerValueState(current.StringToPointerValueState(assertion.state));
            touchedPtr = true;
        }
        else if (assertion.dimension == "MemoryStatus") {
            current.setMemoryValueState(current.StringToMemoryValueState(assertion.state));
            touchedMem = true;
        }
        else if (assertion.dimension == "AllocationType") {
            current.setAllocationType(current.StringToAllocationType(assertion.state));
        }
    }

    void applyAssertions(VarState& current,
        const std::vector<Assertion>& assertions,
        bool& touchedPtr,
        bool& touchedMem) {
        for (const Assertion& assertion : assertions) {
            applySingleAssertion(current, assertion, touchedPtr, touchedMem);
        }
    }

    class BranchInfo {
    public:
        std::string VarName;
        std::string Op;
        std::string ConstValue;
        CallInfo info;
        bool isCallExpr;  // true 表示是函数调用，false 表示是变量
        bool shouldAnalyze = false;
        const Stmt* ConditionStmt; // The condition statement that created this branch.

        // 构造函数：用于普通变量比较
        BranchInfo(std::string VarName, std::string O, std::string V, const Stmt* S)
            : VarName(VarName), Op(O), ConstValue(V), info(CallInfo(nullptr)),
            isCallExpr(false), ConditionStmt(S) {
        }

        // 构造函数：用于函数调用比较
        BranchInfo(const CallExpr* CE, std::string O, std::string V, const Stmt* S)
            : VarName(""), Op(O), ConstValue(V), info(CallInfo(CE)),
            isCallExpr(true), ConditionStmt(S) {
        }

        // 辅助构造函数：从 CallInfo 创建
        BranchInfo(CallInfo CI, std::string O, std::string V, const Stmt* S)
            : VarName(""), Op(O), ConstValue(V), info(CI),
            isCallExpr(true), ConditionStmt(S) {
        }

        void Profile(llvm::FoldingSetNodeID& ID) const {
            ID.AddBoolean(isCallExpr);
            if (isCallExpr) {
                info.Profile(ID);
            }
            else {
                ID.AddString(VarName);
            }
            ID.AddString(Op);
            ID.AddString(ConstValue);
            ID.AddBoolean(shouldAnalyze);
            ID.AddPointer(ConditionStmt);
        }

        // Provides a stable ordering for BranchInfo objects.
        bool operator<(const BranchInfo& other) const {
            if (isCallExpr != other.isCallExpr)
                return !isCallExpr;  // 变量优先于函数调用

            if (isCallExpr) {
                if (info.CE < other.info.CE)
                    return true;
                if (info.CE > other.info.CE)
                    return false;
            }
            else {
                if (VarName < other.VarName)
                    return true;
                if (VarName > other.VarName)
                    return false;
            }

            if (Op < other.Op)
                return true;
            if (Op > other.Op)
                return false;

            if (ConstValue < other.ConstValue) return true;
            if (other.ConstValue < ConstValue) return false;

            return ConditionStmt < other.ConditionStmt;
        }

        // Required operator== for comparing two BranchInfo objects.
        bool operator==(const BranchInfo& other) const {
            if (isCallExpr != other.isCallExpr)
                return false;

            if (isCallExpr) {
                return info == other.info &&
                    Op == other.Op &&
                    ConstValue == other.ConstValue &&
                    ConditionStmt == other.ConditionStmt;
            }
            else {
                return VarName == other.VarName &&
                    Op == other.Op &&
                    ConstValue == other.ConstValue &&
                    ConditionStmt == other.ConditionStmt;
            }
        }

        LLVM_DUMP_METHOD void dump() const { dumpToStream(llvm::errs()); }
        void dumpToStream(llvm::raw_ostream& OS) const {
            if (isCallExpr) {
                OS << "CallExpr: " << info.CE << ", Op: " << Op
                    << ", Val: " << ConstValue << ", shouldAnalyze: " << shouldAnalyze << "\n";
            }
            else {
                OS << "Var: " << VarName << ", Op: " << Op
                    << ", Val: " << ConstValue << ", shouldAnalyze: " << shouldAnalyze << "\n";
            }
        }
    };
    // }


    class PendingCallUpdate {
    private:
        CallInfo Call;
        FunctionSummary Summary;
        std::vector<std::string> argNames;

    public:
        PendingCallUpdate(const CallEvent& E, const FunctionSummary& S, const std::vector<std::string>& AN)
            : Call(E), Summary(S), argNames(AN) {
        }

        const CallInfo& getCallInfo() const { return Call; }
        const FunctionSummary& getSummary() const { return Summary; }
        const std::vector<std::string>& getArgNames() const { return argNames; }

        bool operator==(const PendingCallUpdate& Other) const {
            return Call == Other.Call && Summary == Other.Summary && argNames == Other.argNames;
        }

        void Profile(llvm::FoldingSetNodeID& ID) const {
            Call.Profile(ID);
            ID.AddString(Summary.qualified_name);
            for (const auto& argName : argNames) {
                ID.AddString(argName);
            }
        }

        void dumpToStream(llvm::raw_ostream& OS) const {
            OS << "PendingCallUpdate:\n";
            OS << " CallEvent: ";
            if (Call.CE) Call.CE->dump();
            else OS << "(null)";
            OS << "\n";
            OS << " Summary: " << Summary.qualified_name << "\n";
            OS << " ArgNames: ";
            for (const auto& argName : argNames) {
                OS << argName << " ";
            }
            OS << "\n";
        }
    };


    class ResolvedCallUpdateTask {
    private:
        CallInfo Call;
        FunctionSummary Summary; // the summary only has 1 resultBlock for modelFunctionSpec
        std::vector<std::string> argNames;

    public:
        ResolvedCallUpdateTask(const CallInfo& CI, FunctionSummary FS, const std::vector<std::string>& AN)
            : Call(CI), Summary(FS), argNames(AN) {
        }

        const CallInfo& getCallInfo() const { return Call; }
        FunctionSummary getSummary() const { return Summary; }
        const std::vector<std::string>& getArgNames() const { return argNames; }

        bool operator==(const ResolvedCallUpdateTask& Other) const {
            return Call == Other.Call && Summary == Other.Summary && argNames == Other.argNames;
        }

        bool operator<(const ResolvedCallUpdateTask& other) const {
            if (Call.CE < other.Call.CE)
                return true;
            if (other.Call.CE < Call.CE)
                return false;
            return Summary < other.Summary && argNames < other.argNames;
        }

        void Profile(llvm::FoldingSetNodeID& ID) const {
            Call.Profile(ID);
            ID.AddString(Summary.qualified_name);
            for (const auto& argName : argNames) {
                ID.AddString(argName);
            }
            for (const auto& resultBlock : Summary.results) {
                // Profile based on the condition, which distinguishes result blocks.
                ID.AddString(resultBlock.condition.op);
                ID.AddString(resultBlock.condition.value);
                // Profile the effects (assertions).
                for (const auto& assertion : resultBlock.effect) {
                    ID.AddString(assertion.first);
                    for (const auto& dim : assertion.second.assertions) {
                        ID.AddString(dim.dimension); // Dimension name
                        ID.AddString(dim.state); // Dimension value
                    }
                }
                // You can also profile other parts of the resultBlock if they vary.
            }
        }

        void dumpToStream(llvm::raw_ostream& OS) const {
            OS << "ResolvedCallUpdateTask:\n";
            OS << " CallEvent: ";
            if (Call.CE) Call.CE->dump();
            else OS << "(null)";
            OS << "\n";
            OS << " Summary: " << Summary.qualified_name << "\n";
            OS << " Pending remove unchecked arg names: ";
            for (const auto& argName : argNames) {
                OS << argName << " ";
            }
            OS << "\n";
        }
    };


    class ResolvedSymbolUpdateTask {
    private:
        std::string varName;
        VarState varState;

    public:
        bool shouldStrongUpdate = false;
        ResolvedSymbolUpdateTask(std::string varName, const VarState& vs)
            : varName(varName), varState(vs) {
        }

        std::string getVarName() const { return varName; }
        const VarState& getVarState() const { return varState; }

        bool operator==(const ResolvedSymbolUpdateTask& other) const {
            return varName == other.varName && varState == other.varState;
        }

        bool operator<(const ResolvedSymbolUpdateTask& other) const {
            if (varName < other.varName)
                return true;
            if (other.varName < varName)
                return false;
            // VarState does not have a less-than operator, so we rely on the symbol for ordering.
            // If a more complex ordering is needed, it must be defined.
            return false;
        }

        void Profile(llvm::FoldingSetNodeID& ID) const {
            ID.AddString(varName);
            varState.Profile(ID);
        }

        void dumpToStream(llvm::raw_ostream& OS) const {
            OS << "ResolvedSymbolUpdateTask:\n";
            OS << " Symbol: " << varName << "\n";
            OS << " VarState: ";
            varState.dump(OS);
            OS << "\n";
        }
    };



} // namespace

// 注册 ProgramState traits

REGISTER_MAP_WITH_PROGRAMSTATE(RegionState, std::string, VarState)
REGISTER_SET_WITH_PROGRAMSTATE(LastBranchInfo, BranchInfo)
REGISTER_MAP_WITH_PROGRAMSTATE(PendingUpdatesMap, std::string, PendingCallUpdate)
REGISTER_SET_WITH_PROGRAMSTATE(ResolvedCallTasks, ResolvedCallUpdateTask)
REGISTER_SET_WITH_PROGRAMSTATE(ResolvedSymbolTasks, ResolvedSymbolUpdateTask)
REGISTER_SET_WITH_PROGRAMSTATE(ConditionSignal, int)

// --- Alias graph: undirected edges between variable names (canonicalized by lexicographical order)
struct AliasEdge {
    std::string a;
    std::string b;
    bool operator==(const AliasEdge& other) const {
        return a == other.a && b == other.b;
    }
    bool operator<(const AliasEdge& other) const {
        if (a < other.a) return true;
        if (other.a < a) return false;
        return b < other.b;
    }
    void Profile(llvm::FoldingSetNodeID& ID) const {
        ID.AddString(a);
        ID.AddString(b);
    }
};

REGISTER_SET_WITH_PROGRAMSTATE(AliasEdges, AliasEdge)

/**
 * a.b --> a .b
 * a.b.c --> a .b.c
 */
    std::vector<std::string> parseSymbol2Strings(const std::string& key) {
    std::vector<std::string> symbols;
    std::string currentSymbol;
    bool isFirstSymbol = true;

    for (char c : key) {
        if (c == '.' || c == '-' || c == '>') {
            if (isFirstSymbol) {
                symbols.push_back(currentSymbol);
                currentSymbol.clear();
            }
            isFirstSymbol = false;
        }
        currentSymbol += c;
    }

    if (!currentSymbol.empty()) {
        symbols.push_back(currentSymbol);
    }
    return symbols;
}

int getLineNumberFromLocation(const clang::SourceLocation& Loc, CheckerContext& C) {
    if (!Loc.isValid()) {
        return 0;
    }
    const clang::SourceManager& SM = C.getSourceManager();
    clang::PresumedLoc PLoc = SM.getPresumedLoc(Loc);
    return PLoc.getLine();
}

namespace {

    std::vector<std::string> escapedVarNames;
    std::vector<std::string> localVarNames;
    // ============================================================================
    // 主检查器类
    // ============================================================================

    class StringBasedChecker : public Checker<
        check::PostStmt<DeclStmt>,
        check::PostStmt<BinaryOperator>,
        check::PreCall,
        // check::PostCall,
        check::BranchCondition,
        check::BeginFunction,
        check::EndFunction,
        check::PreStmt<Stmt>,
        eval::Assume,
        eval::Call
    > {

    private:
        mutable std::unique_ptr<BugType> NullDerefBug;
        mutable std::unique_ptr<BugType> UnusedReturnBug;
        mutable std::unique_ptr<BugType> UseAfterFreeBug;
        mutable std::unique_ptr<BugType> MemoryLeakBug;
        mutable std::unique_ptr<BugType> UninitializedUseBug;

        // 函数规格存储
        FunctionModelStore SpecStore;

    public:
        StringBasedChecker() = default;

        void initialize(const std::string& libSpecFile, const std::string& userSpecFile) {
            // 初始化 bug 类型
            NullDerefBug = std::make_unique<BugType>(this, "Null pointer dereference", "Memory Error");
            UnusedReturnBug = std::make_unique<BugType>(this, "Unused return value", "Memory Error");
            UseAfterFreeBug = std::make_unique<BugType>(this, "Use after free", "Memory Error");
            MemoryLeakBug = std::make_unique<BugType>(this, "Memory leak", "Memory Error");
            UninitializedUseBug = std::make_unique<BugType>(this, "Use of uninitialized value", "Memory Error");

            // 加载函数规格
            SpecStore = FunctionModelStore::loadFromJson(buildJsonDbFromFile(libSpecFile));
            SpecStore.addSummaries(buildJsonDbFromFile(userSpecFile));
        }

        // ========================================================================
        // 检查点实现
        // ========================================================================

        void checkBeginFunction(CheckerContext& C) const;
        void checkEndFunction(const ReturnStmt* RS, CheckerContext& C) const;
        void checkPostStmt(const DeclStmt* DS, CheckerContext& C) const;
        void checkPostStmt(const BinaryOperator* BO, CheckerContext& C) const;
        void checkPreCall(const CallEvent& Call, CheckerContext& C) const;
        // void checkPostCall(const CallEvent& Call, CheckerContext& C) const;

        void checkBranchCondition(const Stmt* Condition, CheckerContext& C) const;
        void checkPreStmt(const Stmt* S, CheckerContext& C) const;
        ProgramStateRef evalAssume(ProgramStateRef State, SVal Cond, bool Assumption) const;
        bool evalCall(const CallEvent& Call, CheckerContext& C) const;

        // ========================================================================
        // 辅助方法
        // ========================================================================

        std::string getVarNameFromExpr(const Expr* E) const;
        std::string buildQualifiedFunctionName(const FunctionDecl* FD, CheckerContext& C) const;
        void UpdateParamState(const FunctionDecl* FD, CheckerContext& C,
            const FunctionSummary summary, ProgramStateRef& State) const;

        VarState getVarState(const std::string& varName, ProgramStateRef State) const;
        ProgramStateRef setVarState(const std::string& varName, VarState& state,
            ProgramStateRef State, CheckerContext& C) const;

        // Alias helpers
        static AliasEdge makeAliasEdge(const std::string& x, const std::string& y) {
            if (x <= y) return { x, y };
            return { y, x };
        }

        ProgramStateRef addAlias(const std::string& x, const std::string& y,
            ProgramStateRef State) const {
            if (x.empty() || y.empty() || x == y) return State;
            AliasEdge E = makeAliasEdge(x, y);
            if (!State->contains<AliasEdges>(E)) {
                State = State->add<AliasEdges>(E);
            }
            return State;
        }

        ProgramStateRef removeAllAliasesOf(const std::string& x, ProgramStateRef State) const {
            std::vector<AliasEdge> toErase;
            for (const auto& E : State->get<AliasEdges>()) {
                if (E.a == x || E.b == x) toErase.push_back(E);
            }
            for (const auto& E : toErase) State = State->remove<AliasEdges>(E);
            return State;
        }

        // 获取 x 的别名（传递闭包 + 成员路径传播）。
        //
        // 支持的期望场景：
        //   - a 和 b->c 是别名
        //   - b 和 d 是别名
        //   => 希望既能得到：
        //        * a->e 的别名里包含 b->c->e
        //        * a 的别名里包含 d->c
        //
        // 做法：
        //   1. 在 AliasEdges 上从 x 做 BFS，得到所有通过“显式别名边”能到达的名字；
        //   2. 对于形如 base->suffix / base.suffix / base[... ] 的名字 n，
        //      若 base 和 y 是别名，则 y + suffix 也视为 n 的别名节点，继续参与 BFS。
        //
        // 返回结果不包含 x 本身（与原接口保持一致）。
        std::vector<std::string> getAliases(const std::string& x, ProgramStateRef State) const {
            std::vector<std::string> out;
            for (const auto& E : State->get<AliasEdges>()) {
                if (E.a == x) out.push_back(E.b);
                else if (E.b == x) out.push_back(E.a);
            }
            return out; 
            // std::vector<std::string> out;
            // if (x.empty())
            //     return out;

            // // BFS 队列 + visited 集
            // std::vector<std::string> worklist;
            // std::set<std::string> visited;

            // visited.insert(x);
            // worklist.push_back(x);

            // auto addNeighbor = [&](const std::string& /*from*/, const std::string& to) {
            //     if (visited.insert(to).second) {
            //         worklist.push_back(to);
            //         out.push_back(to);
            //     }
            // };

            // while (!worklist.empty()) {
            //     std::string cur = worklist.back();
            //     worklist.pop_back();

            //     // 1) 显式别名边：cur -- E --> neighbor
            //     for (const auto& E : State->get<AliasEdges>()) {
            //         if (E.a == cur)
            //             addNeighbor(cur, E.b);
            //         else if (E.b == cur)
            //             addNeighbor(cur, E.a);
            //     }

            //     // 2) 成员/字段路径传播：cur = base + suffix
            //     //    支持：
            //     //      - base->field...
            //     //      - base.field...
            //     //      - base[...]
            //     std::size_t arrowPos = cur.find("->");
            //     std::size_t dotPos = cur.find(".");
            //     std::size_t bracketPos = cur.find("[");

            //     std::size_t sepPos = std::string::npos;
            //     for (std::size_t pos : { arrowPos, dotPos, bracketPos }) {
            //         if (pos != std::string::npos) {
            //             if (sepPos == std::string::npos || pos < sepPos)
            //                 sepPos = pos;
            //         }
            //     }

            //     if (sepPos != std::string::npos && sepPos > 0 && sepPos < cur.size()) {
            //         std::string base = cur.substr(0, sepPos);
            //         std::string suffix = cur.substr(sepPos); // 包含分隔符

            //         // base 与 y 是别名  =>  y + suffix 也是 cur 的别名节点
            //         for (const auto& E : State->get<AliasEdges>()) {
            //             if (E.a == base)
            //                 addNeighbor(cur, E.b + suffix);
            //             else if (E.b == base)
            //                 addNeighbor(cur, E.a + suffix);
            //         }
            //     }
            // }

            // // 排序 + 去重，保证输出稳定
            // std::sort(out.begin(), out.end());
            // out.erase(std::unique(out.begin(), out.end()), out.end());
            // return out;
        }

        /**
         * @brief 从表达式推导变量状态（用于初始化和赋值）
         * @param E 表达式（初始化/赋值的右侧）
         * @param targetType 目标类型（左侧变量的类型）
         * @param State 当前程序状态
         * @param C 检查器上下文
         * @return Optional<VarState>，如果是 CallExpr 返回 None（需要由 evalCall 处理）
         */
        std::optional<VarState> getVarStateFromExpr(const Expr* E, QualType targetType,
            ProgramStateRef State, CheckerContext& C) const;

        ProgramStateRef addBranchInfo(const BranchInfo& branchInfo, ProgramStateRef State) const;

        void reportBug(CheckerContext& C, const BugType& BT, const std::string& message,
            const Stmt* S, const std::string& varName = "") const;

        // 统一检测接口：给定被解引用目标名称与上下文，报告空指针/悬空指针/未初始化内存
        void checkAndReportInvalidPointerUse(const std::string& who, bool isLoad, const Stmt* S, CheckerContext& C) const;
        // 从语句中解析被解引用的目标变量名（如 p->f, *p, p[i] 等返回 p 的名字）
        std::string getDereferencedTargetName(const Stmt* S, CheckerContext& C) const;

        // Canonicalize a variable path to its anchor name: strip leading '*'/'&' and any field suffix.
        // std::string getAnchorName(const std::string& name) const;
    };

    // ============================================================================
    // 辅助方法实现
    // ============================================================================

    std::string StringBasedChecker::getVarNameFromExpr(const Expr* E) const {
        if (!E) return "";

        E = E->IgnoreCasts();

        if (const auto* DRE = dyn_cast<DeclRefExpr>(E)) {
            if (const auto* VD = dyn_cast<VarDecl>(DRE->getDecl())) {
                return VD->getNameAsString();
            }
        }
        else if (const auto* ME = dyn_cast<MemberExpr>(E)) {
            std::string base = getVarNameFromExpr(ME->getBase());
            std::string member = ME->getMemberDecl()->getNameAsString();
            if (member != "") {
                if (ME->isArrow()) {
                    return base + "->" + member;
                }
                else {
                    return base + "." + member;
                }
            }
            else {
                return base;
            }
        }
        else if (const auto* UO = dyn_cast<UnaryOperator>(E)) {
            if (UO->getOpcode() == UO_Deref) {
                std::string base = getVarNameFromExpr(UO->getSubExpr());
                return "*" + base;
            }
            else if (UO->getOpcode() == UO_AddrOf) {
                std::string base = getVarNameFromExpr(UO->getSubExpr());
                return "&" + base;
            }
        }
        else if (const auto* ASE = dyn_cast<ArraySubscriptExpr>(E)) {
            std::string base = getVarNameFromExpr(ASE->getBase());
            std::string index = getVarNameFromExpr(ASE->getIdx());
            return base + "[" + index + "]";
        }
        // integer literal
        else if (const auto* IL = dyn_cast<IntegerLiteral>(E)) {
            // APInt::toString(IL->getValue(), 10);
            llvm::SmallString<32> Buf;
            // APInt::toString(SmallVectorImpl<char>&, unsigned Radix, bool Signed,
            //                 bool formatAsCLiteral, bool UpperCase)
            IL->getValue().toString(Buf, /*Radix=*/10,
                /*Signed=*/true,
                /*formatAsCLiteral=*/false,
                /*UpperCase=*/false);
            return std::string(Buf.str());
        }
        // conditionOperator
        else if (const auto* CO = dyn_cast<ConditionalOperator>(E)) {
            std::string condition = getVarNameFromExpr(CO->getCond());
            return condition;
        }
        // parentExpr
        else if (const auto* PE = dyn_cast<ParenExpr>(E)) {
            return getVarNameFromExpr(PE->getSubExpr());
        }

        return "";
    }

    std::string StringBasedChecker::buildQualifiedFunctionName(const clang::FunctionDecl* FD, CheckerContext& C) const {
        if (!FD) {
            return "";
        }

        std::string func_name = FD->getNameAsString();

        const clang::SourceManager& SM = C.getSourceManager();
        clang::SourceLocation Loc = FD->getLocation();

        std::string file_path = "";
        unsigned int line_number = 0;

        if (Loc.isValid()) {
            clang::PresumedLoc PLoc = SM.getPresumedLoc(Loc);
            if (PLoc.isValid()) {
                llvm::StringRef original_path = SM.getFilename(FD->getLocation());
                if (!original_path.empty()) {
                    llvm::SmallString<256> abs_path(original_path);
                    if (std::error_code ec = llvm::sys::fs::make_absolute(abs_path)) {
                        // On error, use the original path.
                        file_path = std::string(original_path);
                    }
                    else {
                        file_path = std::string(abs_path.str());
                    }
                }
                line_number = PLoc.getLine();
            }
        }

        if (file_path.empty()) {
            file_path = "unknown_file";
        }

        std::string qualified_name = file_path + "::" + std::to_string(line_number) + "::" + func_name;

        // print to file
        // if (DebugMode) 
        // {
        //     std::ofstream ofs("qualified_name.txt", std::ios::app);
        //     if (ofs.is_open()) {
        //         ofs << qualified_name << "\n";
        //         ofs.close();
        //     }
        //     else {
        //         llvm::errs() << "Failed to open qualified_name.txt for writing.\n";
        //     }
        // }

        return qualified_name;
    }


    VarState StringBasedChecker::getVarState(const std::string& varName,
        ProgramStateRef State) const {
        if (varName.empty()) {
            return VarState();
        }
        std::string varNameCopy = varName;
        bool hasAddrOf = varNameCopy[0] == '&';
        if (hasAddrOf) {
            varNameCopy = varNameCopy.substr(1);
        }
        const VarState* VS = State->get<RegionState>(varNameCopy);
        if (!VS) {
            VS = new VarState();
        }
        VarState newVS = *VS;
        if (hasAddrOf) {
            newVS.setPointerValueState(VarState::VALID);
            newVS.setAllocationType(VarState::STACK);
        }
        return newVS;
    }

    /**
     * read the state from the state
     * set the state to the state
     */
    ProgramStateRef StringBasedChecker::setVarState(const std::string& varName,
        VarState& state,
        ProgramStateRef State,
        CheckerContext& C) const {
        auto oldState = State->get<RegionState>(varName);
        if (oldState) {
            // Preserve existing dimensions if new state leaves them undefined
            if (state.getPointerValueState() == VarState::POINTER_UNDEFINED) {
                state.setPointerValueState(VarState::POINTER_UNINIT);
            }
            if (state.getAllocationType() == VarState::ALLOC_UNDEFINED) {
                state.setAllocationType(VarState::STACK);
            }
            if (state.getMemoryValueState() == VarState::MEMORY_UNDEFINED) {
                state.setMemoryValueState(VarState::MEMORY_UNINIT);
            }
        }
        State = State->set<RegionState>(varName, state);
        // Propagate to aliases of varName
        for (const auto& aliasName : getAliases(varName, State)) {
            State = State->set<RegionState>(aliasName, state);
        }
        return State;
    }

    /**
     * @brief 从表达式推导变量状态（用于初始化和赋值）
     */
    std::optional<VarState> StringBasedChecker::getVarStateFromExpr(
        const Expr* E, QualType targetType,
        ProgramStateRef State, CheckerContext& C) const {

        if (!E) {
            return VarState(VarState::VALID, VarState::INIT,
                VarState::ALLOC_UNDEFINED);
        }

        E = E->IgnoreCasts();

        // 1. 检查是否是函数调用 - 需要由 evalCall 处理
        if (isa<CallExpr>(E)) {
            // indented_outs() << "[getVarStateFromExpr] CallExpr detected, defer to evalCall\n";
            return std::nullopt;
        }

        VarState varState;
        if (targetType->isArrayType()) {
            varState = VarState(VarState::VALID, VarState::MEMORY_UNDEFINED, VarState::STACK);
        }

        // 2. 常量初始化
        if (E->isConstantInitializer(C.getASTContext(), false)) {
            // indented_outs() << "[getVarStateFromExpr] Constant initialization\n";

            if (targetType->isPointerType()) {
                // 指针类型：检查是否为 NULL
                if (E->isNullPointerConstant(C.getASTContext(),
                    Expr::NPC_ValueDependentIsNotNull)) {
                    // indented_outs() << "[getVarStateFromExpr] Pointer initialized to NULL\n";
                    varState.setPointerValueState(VarState::NULL_PTR);
                    varState.setMemoryValueState(VarState::MEMORY_UNDEFINED);
                    varState.setAllocationType(VarState::ALLOC_UNDEFINED);
                }
                else {
                    // indented_outs() << "[getVarStateFromExpr] Pointer initialized to valid constant\n";
                    varState = VarState(VarState::VALID, VarState::INIT, VarState::STACK);
                }
            }
            else {
                // 非指针类型：设置为 MEMORY_INIT
                // indented_outs() << "[getVarStateFromExpr] Non-pointer initialized to constant\n";
                varState = VarState(VarState::POINTER_UNDEFINED, VarState::INIT,
                    VarState::ALLOC_UNDEFINED);
            }
        }
        // 3. 取地址操作符 &var
        else if (const auto* UO = dyn_cast<UnaryOperator>(E)) {
            if (UO->getOpcode() == UO_AddrOf) {
                // indented_outs() << "[getVarStateFromExpr] Address-of operator\n";

                std::string targetVarName = getVarNameFromExpr(UO->getSubExpr());
                if (!targetVarName.empty()) {
                    // indented_outs() << "[getVarStateFromExpr] Taking address of: " << targetVarName << "\n";

                    // 获取目标变量的状态
                    VarState targetState = getVarState(targetVarName, State);

                    // 设置为 VALID, STACK, 复制目标变量的内存状态
                    varState = VarState(VarState::VALID, targetState.getMemoryValueState(),
                        VarState::STACK);
                }
                else {
                    // 无法获取目标变量，使用默认状态
                    varState = VarState(VarState::VALID, VarState::MEMORY_UNDEFINED,
                        VarState::STACK);
                }
            }
            else {
                // 其他一元操作符：尝试从子表达式获取变量名
                std::string varName = getVarNameFromExpr(E);
                if (!varName.empty()) {
                    varState = getVarState(varName, State);
                    // indented_outs() << "[getVarStateFromExpr] Unary operator, copied state from: " << varName << "\n";
                }
                else {
                    varState = VarState(VarState::VALID, VarState::INIT,
                        VarState::ALLOC_UNDEFINED);
                }
            }
        }
        // 4. 结构体/联合成员访问：若成员是指针且未记录过状态，则视为未初始化
        else if (const auto* ME = dyn_cast<MemberExpr>(E)) {
            // 规则更新：通过 AST 反向追踪根变量（支持 [ . -> 的层层剥离），
            // 判断是否为全局/静态，再决定成员指针读取的状态。
            bool rhsIsPtr = targetType->isPointerType() || ME->getType()->isPointerType();
            if (rhsIsPtr) {
                VarState varState = getVarState(getVarNameFromExpr(ME), State);
                if (varState.getPointerValueState() != VarState::POINTER_UNDEFINED) {
                    return varState;
                }

                const Expr* root = ME->getBase();
                // 反向剥离：ArraySubscript / Member / 一元 &/*
                for (int depth = 0; root && depth < 32; ++depth) {
                    root = root->IgnoreParenImpCasts();
                    if (const auto* ASE = dyn_cast<ArraySubscriptExpr>(root)) {
                        root = ASE->getBase();
                    }
                    else if (const auto* ME2 = dyn_cast<MemberExpr>(root)) {
                        root = ME2->getBase();
                    }
                    else if (const auto* UO = dyn_cast<UnaryOperator>(root)) {
                        if (UO->getOpcode() == UO_Deref || UO->getOpcode() == UO_AddrOf) {
                            root = UO->getSubExpr();
                        }
                    }
                    else {
                        VarState varState = getVarState(getVarNameFromExpr(root), State);
                        if (varState.getPointerValueState() != VarState::POINTER_UNDEFINED) {
                            return varState;
                        }
                        break;
                    }
                    VarState varState = getVarState(getVarNameFromExpr(root), State);
                    if (varState.getPointerValueState() != VarState::POINTER_UNDEFINED) {
                        return varState;
                    }
                }

                bool isGlobal = false;
                if (const auto* DRE = dyn_cast<DeclRefExpr>(root)) {
                    if (const auto* VD = dyn_cast<VarDecl>(DRE->getDecl())) {
                        isGlobal = VD->hasGlobalStorage() || VD->isStaticLocal();
                        // indented_outs() << "[getVarStateFromExpr] Resolved root VarDecl '" << VD->getName() << "' global=" << (isGlobal ? "true" : "false") << "\n";
                    }
                }

                if (isGlobal) {
                    VarState vs(VarState::VALID, VarState::MEMORY_UNDEFINED, VarState::STACK);
                    return vs;
                }
                else {
                    VarState vs(VarState::POINTER_UNINIT, VarState::MEMORY_UNDEFINED, VarState::ALLOC_UNDEFINED);
                    return vs;
                }
            }

            // 非指针，保持原有复制逻辑
            std::string varName = getVarNameFromExpr(ME);
            if (!varName.empty()) {
                varState = getVarState(varName, State);
                // indented_outs() << "[getVarStateFromExpr] MemberExpr copied state from: " << varName << "\n";
            }
            else {
                varState = VarState(VarState::VALID, VarState::INIT, VarState::ALLOC_UNDEFINED);
            }
        }
        // 5. 变量引用：复制变量状态
        else if (const auto* DRF = dyn_cast<DeclRefExpr>(E)) {
            if (const auto* VD = dyn_cast<VarDecl>(DRF->getDecl())) {
                if (VD->hasGlobalStorage() || VD->isStaticLocal()) {
                    varState = VarState(VarState::VALID, VarState::INIT, VarState::STACK);
                }
                else {
                    std::string varName = getVarNameFromExpr(E);
                    // indented_outs() << "[getVarStateFromExpr] Variable reference: " << varName << "\n";

                    if (!varName.empty()) {
                        varState = getVarState(varName, State);
                        // indented_outs() << "[getVarStateFromExpr] Copied state from variable: " << varName << "\n";
                    }
                    else {
                        varState = VarState(VarState::VALID, VarState::INIT,
                            VarState::ALLOC_UNDEFINED);
                    }
                }
            }
            else {
                std::string varName = getVarNameFromExpr(E);
                // indented_outs() << "[getVarStateFromExpr] Variable reference: " << varName << "\n";

                if (!varName.empty()) {
                    varState = getVarState(varName, State);
                    // indented_outs() << "[getVarStateFromExpr] Copied state from variable: " << varName << "\n";
                }
                else {
                    varState = VarState(VarState::VALID, VarState::INIT,
                        VarState::ALLOC_UNDEFINED);
                }
            }
        }
        // if conditianalOperator ? : , set the state to the true or false branch
        else if (const auto* CO = dyn_cast<ConditionalOperator>(E)) {
            varState = VarState(VarState::VALID, VarState::INIT,
                VarState::ALLOC_UNDEFINED);
        }
        // 6. 其他表达式：尝试提取变量名
        else {
            // indented_outs() << "[getVarStateFromExpr] Other expression\n";
            std::string varName = getVarNameFromExpr(E);

            if (!varName.empty()) {
                // 尝试从表达式中的变量复制状态
                varState = getVarState(varName, State);
                // indented_outs() << "[getVarStateFromExpr] Extracted var: " << varName << "\n";
            }
            else {
                // 默认为已初始化状态
                varState = VarState(VarState::VALID, VarState::INIT,
                    VarState::ALLOC_UNDEFINED);
            }
        }

        return varState;
    }

    // 封装：从 CallExpr 解析 LHS 变量名（赋值目标/声明初始化的变量名），否则返回空串
    static std::string resolveLHSNameFromCall(const CallExpr* CE, CheckerContext& C, const StringBasedChecker* Checker) {
        if (!CE) return "";

        const LocationContext* LCtx = C.getLocationContext();
        if (!LCtx || !LCtx->getAnalysisDeclContext()) return "";

        ParentMap& PM = LCtx->getAnalysisDeclContext()->getParentMap();
        const Stmt* Curr = CE;
        // 向上爬最多若干层，跳过 cast/parens
        for (int depth = 0; Curr && depth < 20; ++depth) {
            const Stmt* P = PM.getParent(Curr);
            if (!P) break;
            if (const auto* BO = dyn_cast<BinaryOperator>(P)) {
                if (BO->getOpcode() == BO_Assign) {
                    // 赋值 LHS
                    return Checker->getVarNameFromExpr(BO->getLHS());
                }
            }
            else if (const auto* DS = dyn_cast<DeclStmt>(P)) {
                for (const auto* D : DS->decls()) {
                    if (const auto* VD = dyn_cast<VarDecl>(D)) {
                        if (VD->getInit()) {
                            return VD->getNameAsString();
                        }
                    }
                }
                break;
            }
            else if (isa<ImplicitCastExpr>(P) || isa<CStyleCastExpr>(P) || isa<ParenExpr>(P)) {
                Curr = P; // 跳过包装
                continue;
            }
            else if (isa<ReturnStmt>(P)) {
                // 直接用于 return，不更新任何左值
                break;
            }
            else {
                Curr = P;
            }
        }
        return "";
    }

    ProgramStateRef StringBasedChecker::addBranchInfo(const BranchInfo& branchInfo, ProgramStateRef State) const {
        IndentRAII Indent;
        // indented_outs() << "[StringChecker] Adding BranchInfo to state: ";
        // branchInfo.dumpToStream(indented_outs());
        return State->add<LastBranchInfo>(branchInfo);
    }

    void StringBasedChecker::reportBug(CheckerContext& C, const BugType& BT,
        const std::string& message, const Stmt* S,
        const std::string& varName) const {
        if (ExplodedNode* N = C.generateErrorNode()) {
            auto Report = std::make_unique<PathSensitiveBugReport>(BT, message, N);

            // 位置与代码片段
            if (S) {
                Report->addRange(S->getSourceRange());
                const SourceManager& SM = C.getSourceManager();
                SourceLocation Loc = S->getBeginLoc();
                if (Loc.isValid()) {
                    PresumedLoc PLoc = SM.getPresumedLoc(Loc);
                    if (PLoc.isValid()) {
                        std::string locStr = std::string(PLoc.getFilename()) + ":" +
                            std::to_string(PLoc.getLine()) + ":" + std::to_string(PLoc.getColumn());
                        PathDiagnosticLocation PDL(Loc, C.getSourceManager());
                        Report->addNote("Location: " + locStr, PDL);
                    }
                }
            }

            // 函数限定名
            if (const auto* FD = dyn_cast_or_null<FunctionDecl>(C.getLocationContext()->getDecl())) {
                std::string qn = buildQualifiedFunctionName(FD, C);
                if (!qn.empty()) {
                    Report->addNote("Function: " + qn, Report->getLocation());
                }
            }

            // 变量与当前状态
            if (!varName.empty()) {
                Report->addNote("Variable: " + varName, Report->getLocation());
                ProgramStateRef St = C.getState();
                VarState vs = getVarState(varName, St);
                std::string ptr = VarState::pointerStateToString(vs.getPointerValueState());
                std::string mem = VarState::memoryStateToString(vs.getMemoryValueState());
                std::string alloc = VarState::allocationTypeToString(vs.getAllocationType());
                Report->addNote("PointerStatus: " + ptr, Report->getLocation());
                Report->addNote("MemoryStatus: " + mem, Report->getLocation());
                Report->addNote("AllocationType: " + alloc, Report->getLocation());
                if (vs.getUnchecked()) {
                    Report->addNote("State: UNCHECKED (pending branch resolution)", Report->getLocation());
                }
            }

            C.emitReport(std::move(Report));
        }
    }

    /**
     * @brief 尝试从表达式中提取整数常量值
     * @param E 表达式
     * @param OutValue 输出参数：提取到的整数值
     * @return 是否成功提取到整数常量
     *
     * 支持：
     * 1. 直接的 IntegerLiteral: 123
     * 2. UnaryOperator + IntegerLiteral: -1, +42
     * 3. ImplicitCastExpr 包裹的上述情况
     */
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

    // 解析被解引用的目标名：支持 *p, p->f, p[i], *(p+1) 等，返回基础变量名（如 p 或 p->f 的 p）
    std::string StringBasedChecker::getDereferencedTargetName(const Stmt* S, CheckerContext& C) const {
        if (!S) return "";
        if (const auto* UO = dyn_cast<UnaryOperator>(S)) {
            if (UO->getOpcode() == UO_Deref) {
                return getVarNameFromExpr(UO->getSubExpr());
            }
        }
        if (const auto* ME = dyn_cast<MemberExpr>(S)) {
            if (ME->isArrow()) {
                return getVarNameFromExpr(ME->getBase());
            }
        }
        if (const auto* ASE = dyn_cast<ArraySubscriptExpr>(S)) {
            return getVarNameFromExpr(ASE->getBase());
        }
        if (const auto* CE = dyn_cast<CallExpr>(S)) {
            // 函数调用形如 foo(p) 内部不做；留给 checkPreCall/evalCall
            (void)CE;
            return "";
        }
        // 默认尝试表达式本身
        // if (const auto* E = dyn_cast<Expr>(S)) {
        //     return getVarNameFromExpr(E, C);
        // }
        return "";
    }

    /// 根据规格中的 ResultBlock，针对给定 key 前缀（如 "retVal"、"arg0"、"*arg0"）
    /// 计算 PointerStatus 维度下的“最弱”指针状态（UNINIT <= DANGLING <= NULL <= VALID）。
    static VarState::PointerValueState
        findWeakestPointerForKeyPrefix(const FunctionSummary& Spec,
            const std::string& KeyPrefix,
            const VarState& Helper) {
        VarState::PointerValueState weakest = VarState::POINTER_UNDEFINED;
        bool found = false;

        for (const auto& block : Spec.results) {
            for (const auto& kv : block.effect) {
                const std::string& key = kv.first;
                if (!(key == KeyPrefix ||
                    key.rfind(KeyPrefix + "->", 0) == 0 ||
                    key.rfind(KeyPrefix + ".", 0) == 0)) {
                    continue;
                }

                const AssertionBlock& ab = kv.second;
                for (const Assertion& assertion : ab.assertions) {
                    if (assertion.dimension != "PointerStatus")
                        continue;
                    VarState::PointerValueState ps =
                        Helper.StringToPointerValueState(assertion.state);
                    if (ps == VarState::POINTER_UNDEFINED ||
                        ps == VarState::POINTER_UNCHECKED)
                        continue;

                    if (!found) {
                        weakest = ps;
                        found = true;
                    }
                    else if (VarState::weakestPointerRank(ps) <
                        VarState::weakestPointerRank(weakest)) {
                        weakest = ps;
                    }
                }
            }
        }

        return found ? weakest : VarState::POINTER_UNDEFINED;
    }

    // Canonicalize a variable path to its anchor name: strip leading '*'/'&' and any field suffix.
    // std::string StringBasedChecker::getAnchorName(const std::string& name) const {
    //     if (name.empty()) return name;
    //     std::string v = name;
    //     // strip leading deref/address-of
    //     while (!v.empty() && (v[0] == '*' || v[0] == '&')) {
    //         v = v.substr(1);
    //     }
    //     // cut at first field/arrow access
    //     size_t posArrow = v.find("->");
    //     size_t posDot = v.find('.');
    //     size_t pos = std::string::npos;
    //     if (posArrow != std::string::npos) pos = posArrow;
    //     if (posDot != std::string::npos) pos = (pos == std::string::npos) ? posDot : std::min(pos, posDot);
    //     if (pos != std::string::npos) v = v.substr(0, pos);
    //     return v;
    // }

    // 统一检测接口：根据变量状态与读/写场景报告空指针/悬空指针/未初始化内存
    void StringBasedChecker::checkAndReportInvalidPointerUse(const std::string& who, bool isLoad, const Stmt* S, CheckerContext& C) const {
        if (who.empty()) return;
        ProgramStateRef State = C.getState();
        VarState vs = getVarState(who, State);

        if (vs.isNull() || vs.isDangling() || vs.getUnchecked()) {
            // vs.dumpToStream(indented_outs());

            const BugType& BT = vs.isNull() ? *NullDerefBug : *UseAfterFreeBug;
            std::string msg = "";
            if (vs.isNull()) {
                msg = "Dereference of null pointer or unchecked pointer";
            }
            else if (vs.isDangling()) {
                msg = "Dereference of dangling pointer (use-after-free) or unchecked pointer";
            }
            else if (vs.getUnchecked()) {
                msg = "Dereference of unchecked pointer";
            }
            else if (vs.isUninitialized()) {
                msg = "Dereference of uninitialized pointer";
            }
            reportBug(C, BT, msg, S, who);
            return;
        }
    }

    // ============================================================================
    // 检查点实现
    // ============================================================================

    void StringBasedChecker::UpdateParamState(const FunctionDecl* FD, CheckerContext& C,
        const FunctionSummary summary, ProgramStateRef& State) const {
        IndentRAII Indent;
        for (unsigned i = 0, e = FD->getNumParams(); i != e; ++i) {
            const ParmVarDecl* PVD = FD->getParamDecl(i);
            if (!PVD) continue;

            // get the param string
            std::string paramName = PVD->getNameAsString();
            // indented_outs() << "Parameter " << i << ": " << paramName << "\n";

            std::vector<std::pair<std::string, AssertionBlock>> scope2assert = summary.findRequireBlocksForArg(i);
            for (const auto& pair : scope2assert) {
                const std::string& key = pair.first;
                const AssertionBlock& block = pair.second;

                std::string pointerValueStateReuqired = "";
                std::string allocTypeRequired = "";
                std::string memoryValueStateRequired = "";

                for (const auto& assertion : block.assertions) {
                    if (assertion.dimension == "PointerStatus") {
                        pointerValueStateReuqired = assertion.state;
                    }
                    else if (assertion.dimension == "MemoryStatus") {
                        memoryValueStateRequired = assertion.state;
                    }
                    else {
                        allocTypeRequired = assertion.state;
                    }
                }

                // indented_outs() << "Key: " << key << "\n";
                std::vector<std::string> symbols = parseSymbol2Strings(key);
                // indented_outs() << "Symbols: " << symbols.size() << "\n";
                for (const auto& symbol : symbols) {
                    // indented_outs() << symbol << ", ";
                }
                // indented_outs() << "\n";

                std::string who = paramName;
                if (symbols.size() > 1) {
                    for (long unsigned int i = 1; i < symbols.size(); i++) {
                        who += symbols[i];
                    }
                }

                VarState varState = getVarState(who, State);
                if (pointerValueStateReuqired != "") {
                    varState.setPointerValueState(
                        varState.StringToPointerValueState(pointerValueStateReuqired));
                }
                if (allocTypeRequired != "") {
                    varState.setAllocationType(varState.StringToAllocationType(allocTypeRequired));
                }
                if (memoryValueStateRequired != "") {
                    varState.setMemoryValueState(
                        varState.StringToMemoryValueState(memoryValueStateRequired));
                }
                // indented_outs() << "initial VarState for parameter " << i << ", who: " << who << ": \n";
                // varState.dumpToStream(indented_outs());

                State = setVarState(who, varState, State, C);
                // indented_outs() << "\n";
            }
        }

        if (State) {
            C.addTransition(State);
        }
    }

    void StringBasedChecker::checkPreStmt(const Stmt* S, CheckerContext& C) const {
        IndentRAII Indent;
        // indented_outs() << "[BEGIN checkPreStmt]\n";
        S->dump();

        ProgramStateRef State = C.getState();
        std::set<std::string> processedVars;
        // indented_outs() << "[BEGIN checkPreStmt] (Task Consumer)\n";

        // indented_outs() << "  -> Checking for ResolvedCallTasks.\n";
        ResolvedCallTasksTy Tasks = State->get<ResolvedCallTasks>();
        if (Tasks.isEmpty()) {
            // indented_outs() << "  -> No ResolvedCallUpdateTasks found, skipping processing.\n";
        }
        else {
            int cnt = 0;
            //  print the size of Tasks
            for (const ResolvedCallUpdateTask& Task : Tasks) {
                cnt++;
                if (cnt > 1) {
                    // indented_outs() << "  ============ Warning: More than one ResolvedCallUpdateTask found, only processing the first one.\n";
                    break;
                }
                // indented_outs() << "  -> Processing a ResolvedCallUpdateTask\n";
                // Task.getSummary().prettyPrint(llvm::outs(), 2);
                // Task.dumpToStream(indented_outs());

                // update according to the spec, the Task.getSummary only has 1 result block

                FunctionSummary summary = Task.getSummary();
                const CallInfo& callInfo = Task.getCallInfo();
                if (summary.results.size() != 1) {
                    // indented_outs() << "  -> Warning: expected exactly 1 result block, found "
                        // << summary.results.size() << ". Using the first one.\n";
                }

                const ResultBlock& block = summary.results.front();
                for (const auto& kv : block.effect) {
                    const std::string& key = kv.first; // e.g., arg0, arg0->field, arg0.field, retVal
                    const AssertionBlock& ab = kv.second;

                    // 展开 key 为真实的变量名
                    std::vector<std::string> symbols = parseSymbol2Strings(key);
                    std::string who;

                    if (!symbols.empty()) {
                        const std::string& head = symbols[0];
                        // 处理 *argN（指向实参地址的效果）
                        if (head.size() > 4 && head[0] == '*' && head.rfind("*arg", 0) == 0) {
                            unsigned idx = 0;
                            idx = std::stoul(head.substr(4)); // 跳过 "*arg"
                            if (!callInfo.CE || idx >= callInfo.CE->getNumArgs()) {
                                // indented_outs() << "  -> Bad key '" << key << "': index out of range. Skipped.\n";
                                continue;
                            }
                            const CallExpr* CE = callInfo.CE;
                            const Expr* ArgE = CE->getArg(idx);
                            std::string actual = getVarNameFromExpr(ArgE);
                            if (actual.empty()) {
                                // indented_outs() << "  -> Could not resolve var name for key '" << key << "'. Skipped.\n";
                                continue;
                            }
                            std::string suffix = (symbols.size() > 1) ? symbols[1] : ""; // "->field" 或 ".field"
                            if (!actual.empty() && actual[0] == '&') {
                                // *(&p) -> p
                                who = actual.substr(1) + suffix;
                            }
                            else {
                                // 普通指针：*argN -> *actual
                                who = "*" + actual + suffix;
                            }
                        }
                        // 处理 argN（值或对象本身的效果）
                        else if (head.rfind("arg", 0) == 0) {
                            // 解析参数索引
                            unsigned idx = 0;
                            idx = std::stoul(head.substr(3));
                            if (!callInfo.CE || idx >= callInfo.CE->getNumArgs()) {
                                // indented_outs() << "  -> Bad key '" << key << "': index out of range. Skipped.\n";
                                continue;
                            }
                            // 从 CallExpr 中拿到对应参数表达式，恢复变量名
                            const CallExpr* CE = callInfo.CE;
                            const Expr* ArgE = CE->getArg(idx);
                            who = getVarNameFromExpr(ArgE);
                            if (who.empty()) {
                                // indented_outs() << "  -> Could not resolve var name for key '" << key << "'. Skipped.\n";
                                continue;
                            }
                            // 附加成员或箭头访问部分（&x 时将 -> 转为 .）
                            if (symbols.size() > 1) {
                                std::string suffix = symbols[1];
                                if (!who.empty() && who[0] == '&') {
                                    who = who.substr(1);
                                    if (suffix.rfind("->", 0) == 0) {
                                        suffix = "." + suffix.substr(2);
                                    }
                                }
                                who += suffix;
                            }
                            else if (!who.empty() && who[0] == '&') {
                                // 无成员时也去掉前导 &
                                who = who.substr(1);
                            }
                        }
                        else if (head == "retVal") {
                            if (const auto* CE = dyn_cast_or_null<CallExpr>(callInfo.CE)) {
                                who = resolveLHSNameFromCall(CE, C, this);
                            }
                        }
                    }

                    if (who.empty()) {
                        // indented_outs() << "  -> Empty target resolved for key '" << key << "'. Skipped.\n";
                        continue;
                    }

                    // add field to who
                    if (symbols.size() > 1) {
                        who += symbols[1];
                    }

                    processedVars.insert(who);
                    VarState current = getVarState(who, State);
                    current.setUnchecked(false);
                    // indented_outs() << "  -> Current VarState for " << who << ": ";
                    // current.dumpToStream(indented_outs());

                    // 应用断言：仅覆盖指定维度
                    for (const Assertion& assertion : ab.assertions) {
                        if (assertion.dimension == "PointerStatus") {
                            current.setPointerValueState(current.StringToPointerValueState(assertion.state));
                        }
                        else if (assertion.dimension == "MemoryStatus") {
                            current.setMemoryValueState(current.StringToMemoryValueState(assertion.state));
                        }
                        else if (assertion.dimension == "AllocationType") {
                            current.setAllocationType(current.StringToAllocationType(assertion.state));
                        }
                    }

                    // indented_outs() << "  -> Updated VarState for " << who << ": ";
                    // current.dumpToStream(indented_outs());
                    State = setVarState(who, current, State, C);
                }

                for (const std::string& argName : Task.getArgNames()) {
                    // get VS
                    VarState vs = getVarState(argName, State);
                    if (vs.getUnchecked()) {
                        // indented_outs() << "  -> Pending remove unchecked arg name: " << argName << "\n";
                        vs.setUnchecked(false);
                        State = setVarState(argName, vs, State, C);
                    }
                }
            }

            // Clear the processed tasks from the state and transition.
            State = State->remove<ResolvedCallTasks>();
        }

        // 处理 ResolvedSymbolUpdateTask
        // indented_outs() << "  -> Checking for ResolvedSymbolUpdateTasks.\n";
        auto resolvedSymbolTasks = State->get<ResolvedSymbolTasks>();
        if (resolvedSymbolTasks.isEmpty()) {
            // indented_outs() << "  -> No ResolvedSymbolUpdateTasks found, skipping processing.\n";
        }
        else {
            // indented_outs() << "  -> Processing ResolvedSymbolUpdateTasks.\n";
            for (const ResolvedSymbolUpdateTask& Task : resolvedSymbolTasks) {
                // indented_outs() << "  -> Processing ResolvedSymbolUpdateTask for symbol: " << Task.getVarName() << "\n";
                // Task.dumpToStream(indented_outs());

                if (processedVars.find(Task.getVarName()) != processedVars.end()) {
                    // indented_outs() << "  -> Skipping ResolvedSymbolUpdateTask for symbol: " << Task.getVarName() << " because it has already been processed.\n";
                    continue;
                }

                // Update the state with the new VarState.
                // cancel unchecked, set to false
                VarState vs = Task.getVarState();
                vs.setUnchecked(false);
                vs.setPointerValueState(Task.getVarState().getPointerValueState());
                vs.setMemoryValueState(Task.getVarState().getMemoryValueState());
                vs.setAllocationType(Task.getVarState().getAllocationType());
                State = State->set<RegionState>(Task.getVarName(), vs);
                // update alias
                // propagateStateToAliases(Task.getVarName(), Task.getVarState(), State, C);
            }
        }
        // Clear the processed tasks from the state and transition.
        State = State->remove<ResolvedSymbolTasks>();
        C.addTransition(State);

        // 即使没有任务，也尝试对当前语句进行一次解引用检测
        std::string who = getDereferencedTargetName(S, C);
        // indented_outs() << "  -> Checking for dereferenced target name: " << who << "\n";
        if (!who.empty()) {
            checkAndReportInvalidPointerUse(who, /*isLoad=*/true, S, C);
        }
        // indented_outs() << "[END checkPreStmt] (Task Consumer)\n\n";
    }

    void StringBasedChecker::checkBeginFunction(CheckerContext& C) const {
        IndentRAII Indent;

        const LocationContext* LCtx = C.getLocationContext();
        const FunctionDecl* FD = dyn_cast_or_null<FunctionDecl>(LCtx->getDecl());

        if (!FD || !FD->hasBody()) return;

        // indented_outs() << "[StringChecker] Begin function: " << FD->getNameAsString() << "\n";

        // 初始化参数状态
        ProgramStateRef State = C.getState();
        std::string qualifiedName = buildQualifiedFunctionName(FD, C);
        // indented_outs() << "[StringChecker] Qualified name: " << qualifiedName << "\n";

        // get filename from qualifiedName
        std::string filename = qualifiedName.substr(0, qualifiedName.find("::"));

        const FunctionSummary* spec = SpecStore.findFunction(FD->getNameAsString(), qualifiedName);
        if (spec) {
            // indented_outs() << "  Found function spec\n";
            UpdateParamState(FD, C, *spec, State);

            // args
            escapedVarNames.clear();
            localVarNames.clear();
            for (unsigned i = 0; i < FD->getNumParams(); ++i) {
                const ParmVarDecl* PVD = FD->getParamDecl(i);
                std::string argName = PVD->getNameAsString();
                escapedVarNames.push_back(argName);
                localVarNames.push_back(argName);
            }
            C.addTransition(State);
        }
        else {
            // indented_outs() << "  No function spec found, continuing analysis without spec.\n";
            C.generateErrorNode(State);
        }
    }

    void StringBasedChecker::checkEndFunction(const ReturnStmt* RS, CheckerContext& C) const {
        IndentRAII Indent;
        // indented_outs() << "[StringChecker] End function\n";

        ProgramStateRef State = C.getState();
        RegionStateTy VarStates = State->get<RegionState>();

        // 获取返回变量名（如果存在
        std::vector<std::string> returnVarNames;
        std::string returnVarName = "";
        if (RS && RS->getRetValue()) {
            returnVarName = getVarNameFromExpr(RS->getRetValue());
            if (!returnVarName.empty()) {
                returnVarNames.push_back(returnVarName);
                for (const auto& aliasName : getAliases(returnVarName, State)) {
                    returnVarNames.push_back(aliasName);
                }
            }
        }

        // // print returnVarNames
        // indented_outs() << "[StringChecker] Return variable names: ";
        // for (const auto& returnVarName : returnVarNames) {
        //     indented_outs() << returnVarName << " ";
        // }
        // indented_outs() << "\n";
        // // print escapedVarNames
        // indented_outs() << "[StringChecker] Escaped variable names: ";
        // for (const auto& escapedVarName : escapedVarNames) {
        //     indented_outs() << escapedVarName << " ";
        // }
        // indented_outs() << "\n";

        for (const auto& Entry : VarStates) {
            const std::string& varName = Entry.first;
            const VarState& state = Entry.second;

            // 构建 varname 的别名，如果存在一个可以逃逸，那就跳过
            std::vector<std::string> aliases = getAliases(varName, State);
            aliases.push_back(varName);

            // 如果是 varName 是 a->b 的风格的话，需要统计 a 的别名，然后将 alias->b 添加到 aliases 中
            if (varName.find("->") != std::string::npos) {
                std::string a = varName.substr(0, varName.find("->"));
                std::vector<std::string> aAliases = getAliases(a, State);
                for (const auto& aAlias : aAliases) {
                    aliases.push_back(aAlias + "->" + varName.substr(varName.find("->") + 2));
                }
            }

            // print alias
            // indented_outs() << "[StringChecker] Aliases for " << varName << ": ";
            for (const auto& aliasName : aliases) {
                // indented_outs() << aliasName << " ";
            }
            // indented_outs() << "\n";

            bool shouldSkip = false;
            bool isGlobalVar = false;
            for (const std::string& aliasName : aliases) {
                // 先判断 aliasName 是否属于当前函数的“局部变量集合”
                bool isLocal = false;
                for (const std::string& localVarName : localVarNames) {
                    if ((aliasName == localVarName)
                        ||
                        (aliasName.rfind(localVarName, 0) == 0
                            && ((aliasName.find("->") != std::string::npos) || (aliasName.find(".") != std::string::npos)))) {
                        // 形如 localVarName, localVarName->f, localVarName.f ... 都视作局部
                        isLocal = true;
                        // indented_outs() << "[StringChecker] Alias " << aliasName << " is local variable: " << localVarName << "\n";
                        break;
                    }
                }

                // 如果某个别名既不等于任何局部变量名，也不是以局部变量名为前缀的字段访问，
                // 就把它当作“全局或外部变量”，整条 varName 直接跳过。
                if (!isLocal) {
                    isGlobalVar = true;
                    shouldSkip = true;
                    break;
                }

                for (const std::string& escapedVarName : returnVarNames) {
                    if ((aliasName == escapedVarName)
                        ||
                        (aliasName.rfind(escapedVarName, 0) == 0
                            && ((aliasName.find("->") != std::string::npos) || (aliasName.find(".") != std::string::npos)))) {
                        // indented_outs() << "[StringChecker] Skipping escaped variable: " << aliasName << "\n";
                        shouldSkip = true;
                        break;
                    }
                    if (aliasName[0] == '*') {
                        std::string vName = aliasName.substr(1);
                        if (vName.rfind(escapedVarName, 0) == 0) {
                            // indented_outs() << "[StringChecker] Skipping escaped variable: " << vName << "\n";
                            shouldSkip = true;
                            break;
                        }
                    }
                }

                if (shouldSkip) {
                    break;
                }

                for (std::string escapedVarName : escapedVarNames) {
                    if ((aliasName == escapedVarName)
                        ||
                        (aliasName.rfind(escapedVarName, 0) == 0
                            && ((aliasName.find("->") != std::string::npos) || (aliasName.find(".") != std::string::npos)))) {
                        // indented_outs() << "[StringChecker] Skipping escaped variable: " << aliasName << "\n";
                        shouldSkip = true;
                        break;
                    }
                    if (aliasName[0] == '*') {
                        std::string vName = aliasName.substr(1);
                        if (vName.rfind(escapedVarName, 0) == 0) {
                            // indented_outs() << "[StringChecker] Skipping escaped variable: " << vName << "\n";
                            shouldSkip = true;
                            break;
                        }
                    }
                }

                if (shouldSkip) {
                    break;
                }
            }

            if (shouldSkip) {
                continue;
            }

            // 检查是否为有效且堆分配的变量（内存泄漏条件）
            if (state.isValid() && state.isHeapAllocated()) {
                // indented_outs() << "[StringChecker] Memory leak detected for variable: " << varName << "\n";
                reportBug(C, *MemoryLeakBug,
                    "Potential memory leak: allocated memory not freed",
                    RS, varName);
            }
        }
    }

    void StringBasedChecker::checkPostStmt(const DeclStmt* DS, CheckerContext& C) const {
        IndentRAII Indent;
        ProgramStateRef State = C.getState();

        for (const auto* D : DS->decls()) {
            if (const auto* VD = dyn_cast<VarDecl>(D)) {
                std::string varName = VD->getNameAsString();
                // indented_outs() << "[StringChecker] Declaration: " << varName << "\n";
                localVarNames.push_back(varName);

                // 设置默认状态（无初始化时）
                VarState varState;
                if (VD->getType()->isArrayType()) {
                    varState = VarState(VarState::VALID, VarState::MEMORY_UNINIT,
                        VarState::STACK);
                }
                else if (VD->getType()->isPointerType()) {
                    varState = VarState(VarState::POINTER_UNINIT, VarState::MEMORY_UNINIT,
                        VarState::STACK);
                }
                else {
                    varState = VarState(VarState::POINTER_UNDEFINED, VarState::MEMORY_UNINIT,
                        VarState::STACK);
                }

                // 如果有初始化表达式，使用 getVarStateFromExpr 推导状态
                if (VD->getInit()) {
                    std::optional<VarState> inferredState =
                        getVarStateFromExpr(VD->getInit(), VD->getType(), State, C);

                    if (!inferredState.has_value()) {
                        // indented_outs() << "[StringChecker] varstate extracted failed.\n";
                        return;
                    }

                    varState = inferredState.value();

                    VD->getInit()->IgnoreCasts()->dump();
                    if (const auto* DRE = dyn_cast<DeclRefExpr>(VD->getInit()->IgnoreCasts())) {
                        std::string rhsName = getVarNameFromExpr(DRE);
                        if (!rhsName.empty()) {
                            State = removeAllAliasesOf(varName, State);
                            State = addAlias(varName, rhsName, State);
                        }
                    }
                    // array sub
                    else if (const auto* AOE = dyn_cast<ArraySubscriptExpr>(VD->getInit()->IgnoreCasts())) {
                        std::string rhsName = getVarNameFromExpr(AOE);
                        if (!rhsName.empty()) {
                            State = removeAllAliasesOf(varName, State);
                            State = addAlias(varName, rhsName, State);
                        }
                    }
                    else if (const auto* UO = dyn_cast<UnaryOperator>(VD->getInit()->IgnoreCasts())) {
                        if (UO->getOpcode() == UO_AddrOf) {
                            std::string pointee = getVarNameFromExpr(UO->getSubExpr());
                            if (!pointee.empty()) {
                                State = removeAllAliasesOf("*" + varName, State);
                                State = addAlias("*" + varName, pointee, State);
                            }
                        }
                    }
                    // member Expr
                    else if (const auto* ME = dyn_cast<MemberExpr>(VD->getInit()->IgnoreCasts())) {
                        std::string rhsName = getVarNameFromExpr(ME);
                        if (!rhsName.empty()) {
                            State = removeAllAliasesOf(varName, State);
                            State = addAlias(varName, rhsName, State);
                        }
                    }
                }

                // indented_outs() << "[StringChecker] Final state for " << varName << ": ";
                // varState.dumpToStream(indented_outs());
                State = setVarState(varName, varState, State, C);
            }
        }

        C.addTransition(State);
    }

    void StringBasedChecker::checkPostStmt(const BinaryOperator* BO, CheckerContext& C) const {
        IndentRAII Indent;
        if (BO->getOpcode() != BO_Assign) return;

        std::string lhsName = getVarNameFromExpr(BO->getLHS());
        if (lhsName.empty()) return;

        // indented_outs() << "[StringChecker] Assignment: " << lhsName << " = ...\n";

        ProgramStateRef State = C.getState();
        // getVarState(lhsName, State).dumpToStream(indented_outs());

        // 使用统一接口推导右侧表达式的状态，并维护别名
        std::optional<VarState> inferredState =
            getVarStateFromExpr(BO->getRHS(), BO->getLHS()->getType(), State, C);

        if (!inferredState.has_value()) {
            // CallExpr，由 evalCall 处理
            // indented_outs() << "[StringChecker] CallExpr assignment, defer to evalCall\n";
            State = removeAllAliasesOf(lhsName, State);
            C.addTransition(State);
            return;
        }

        VarState varState = inferredState.value();

        // indented_outs() << "[StringChecker] Final assignment state for " << lhsName << ": ";
        // varState.dumpToStream(indented_outs());

        // 别名维护：lhs = rhsVar  ->  alias(lhs, rhsVar)
        //          lhs = &p      ->  alias(*lhs, p)
        if (const auto* DRE = dyn_cast<DeclRefExpr>(BO->getRHS()->IgnoreCasts())) {
            std::string rhsName = getVarNameFromExpr(DRE);
            if (!rhsName.empty()) {
                State = removeAllAliasesOf(lhsName, State);
                State = addAlias(lhsName, rhsName, State);
            }
        }
        // array sub
        else if (const auto* AOE = dyn_cast<ArraySubscriptExpr>(BO->getRHS()->IgnoreCasts())) {
            std::string rhsName = getVarNameFromExpr(AOE);
            if (!rhsName.empty()) {
                State = removeAllAliasesOf(lhsName, State);
                State = addAlias(lhsName, rhsName, State);
            }
        }
        else if (const auto* UO = dyn_cast<UnaryOperator>(BO->getRHS()->IgnoreCasts())) {
            if (UO->getOpcode() == UO_AddrOf) {
                std::string pointee = getVarNameFromExpr(UO->getSubExpr());
                if (!pointee.empty()) {
                    State = removeAllAliasesOf("*" + lhsName, State);
                    State = addAlias("*" + lhsName, pointee, State);
                }
            }
        }
        // member Expr
        else if (const auto* ME = dyn_cast<MemberExpr>(BO->getRHS()->IgnoreCasts())) {
            std::string rhsName = getVarNameFromExpr(ME);
            if (!rhsName.empty()) {
                State = removeAllAliasesOf(lhsName, State);
                State = addAlias(lhsName, rhsName, State);
            }
        }
        // binary operator  
        else if (const auto* __BO = dyn_cast<BinaryOperator>(BO->getRHS()->IgnoreCasts())) {
            std::string rhsName = getVarNameFromExpr(__BO->getLHS());
            if (!rhsName.empty()) {
                State = removeAllAliasesOf(lhsName, State);
                State = addAlias(lhsName, rhsName, State);
            }
        } else {
            // remove alias
            State = removeAllAliasesOf(lhsName, State);
        }

        State = setVarState(lhsName, varState, State, C);
        C.addTransition(State);
    }

    void StringBasedChecker::checkPreCall(const CallEvent& Call, CheckerContext& C) const {
        IndentRAII Indent;
        std::string funcName = "";
        const FunctionDecl* FD = dyn_cast_or_null<FunctionDecl>(Call.getDecl());
        if (!FD) {
            // call.getOriginExpr() is a CallExpr
            const CallExpr* CE = dyn_cast_or_null<CallExpr>(Call.getOriginExpr());
            if (CE) {
                FD = CE->getDirectCallee();
                if (FD) {
                    funcName = FD->getNameAsString();
                }
            }
        }
        else {
            funcName = FD->getNameAsString();
        }
        if (funcName == "" || FD == nullptr) {
            return;
        }

        // indented_outs() << "[StringChecker] Pre-call: " << funcName << "\n";

        // 查找函数规格
        std::string qualifiedName = buildQualifiedFunctionName(FD, C);
        const FunctionSummary* spec = SpecStore.findFunction(funcName, qualifiedName);
        if (!spec) {
            // indented_outs() << "[StringChecker] No function spec found for: " << funcName << "\n";
            return;
        }

        // indented_outs() << "[StringChecker] Found function spec, checking parameter requirements\n";

        // 检查参数要求
        ProgramStateRef State = C.getState();
        for (unsigned i = 0; i < Call.getNumArgs(); ++i) {
            const Expr* ArgExpr = Call.getArgExpr(i)->IgnoreCasts();
            // ArgExpr->dump();
            if (isa<StringLiteral>(ArgExpr) || isa<FloatingLiteral>(ArgExpr) || isa<CharacterLiteral>(ArgExpr) || isa<CXXBoolLiteralExpr>(ArgExpr)) {
                // indented_outs() << "[StringChecker] Constant argument, skipping\n";
                continue;
            }
            // if is condition expression, skip
            if (isa<ConditionalOperator>(ArgExpr->IgnoreCasts())) {
                // indented_outs() << "[StringChecker] Conditional operator argument, skipping\n";
                continue;
            }
            if (!(ArgExpr->getType()->isPointerType()) && !(ArgExpr->getType()->isArrayType())) {
                // indented_outs() << "[StringChecker] Not a pointer or array argument, skipping\n";
                continue;
            }
            std::string argName = getVarNameFromExpr(ArgExpr);
            if (argName.empty()) {
                // indented_outs() << "[StringChecker] Could not extract variable name from argument " << i << ", maybe a literal\n";
                continue;
            }
            if (argName == "stderr" || argName == "stdout") {
                // indented_outs() << "[StringChecker] Skipping standard stream argument " << i << "\n";
                continue;
            }

            // indented_outs() << "[StringChecker] Checking argument " << i << ": " << argName << "\n";

            if (!argName.empty()) {
                // 查找该参数的要求
                std::vector<std::pair<std::string, AssertionBlock>> requireBlocks =
                    spec->findRequireBlocksForArg(i);

                if (requireBlocks.empty()) {
                    // indented_outs() << "[StringChecker] No requirements found for argument " << i << "\n";
                    continue;
                }

                // 检查每个要求块
                for (const auto& requirePair : requireBlocks) {
                    const std::string& requireKey = requirePair.first;
                    const AssertionBlock& requireBlock = requirePair.second;

                    // indented_outs() << "[StringChecker] Checking requirement for key: " << requireKey << "\n";

                    // 获取实际参数状态
                    VarState actualState;
                    // find pos of . or -> to get the field
                    size_t pos = requireKey.find(".");
                    if (pos != std::string::npos) {
                        std::string field = requireKey.substr(pos + 1);
                        actualState = getVarState(argName + "." + field, State);
                    }
                    else if ((pos = requireKey.find("->")) != std::string::npos) {
                        std::string field = requireKey.substr(pos + 2);
                        actualState = getVarState(argName + "->" + field, State);
                    }
                    else {
                        actualState = getVarState(argName, State);
                    }

                    // indented_outs() << "[StringChecker] Actual state for " << argName << ": ";
                    // actualState.dumpToStream(indented_outs());

                    // 检查每个断言
                    for (const Assertion& assertion : requireBlock.assertions) {
                        // indented_outs() << "[StringChecker] Checking assertion: " << assertion.dimension
                            // << " = " << assertion.state << "\n";

                        bool requirementMet = false;

                        if (assertion.dimension == "PointerStatus") {
                            VarState::PointerValueState requiredPointerState =
                                actualState.StringToPointerValueState(assertion.state);

                            requirementMet = actualState.comparePointerValueState(requiredPointerState);

                            if (!requirementMet) {
                                std::string errorMsg = "Parameter " + std::to_string(i) + " (" + argName +
                                    ") requires PointerStatus=" + assertion.state +
                                    " but actual state is " + actualState.pointerStateToString(actualState.getPointerValueState());

                                // 根据具体的违规类型选择合适的 BugType
                                if (assertion.state == "VALID" && actualState.isNull()) {
                                    reportBug(C, *NullDerefBug, errorMsg, ArgExpr, argName);
                                }
                                else if (assertion.state == "VALID" && actualState.getPointerValueState() == VarState::POINTER_UNINIT) {
                                    reportBug(C, *UninitializedUseBug, errorMsg, ArgExpr, argName);
                                }
                                else {
                                    reportBug(C, *UninitializedUseBug, errorMsg, ArgExpr, argName);
                                }

                                // indented_outs() << "[StringChecker] VIOLATION: " << errorMsg << "\n";
                            }
                            else {
                                // indented_outs() << "[StringChecker] PointerStatus requirement satisfied\n";
                            }
                        }
                        else if (assertion.dimension == "MemoryStatus") {
                            VarState::MemoryValueState requiredMemoryState =
                                actualState.StringToMemoryValueState(assertion.state);

                            requirementMet = actualState.compareMemoryValueState(requiredMemoryState);

                            // if (!requirementMet) {
                            //     std::string errorMsg = "Parameter " + std::to_string(i) + " (" + argName +
                            //         ") requires MemoryStatus=" + assertion.state +
                            //         " but actual state is " + actualState.memoryStateToString(actualState.getMemoryValueState());

                            //     reportBug(C, *UninitializedUseBug, errorMsg, ArgExpr, argName);
                            //     indented_outs() << "[StringChecker] VIOLATION: " << errorMsg << "\n";
                            // }
                            // else {
                            //     indented_outs() << "[StringChecker] MemoryStatus requirement satisfied\n";
                            // }

                        }
                        else if (assertion.dimension == "AllocationType") {
                            // indented_outs() << "[StringChecker] AllocationType requirement satisfied\n";
                            // VarState::AllocationType requiredAllocationType =
                            //     actualState.StringToAllocationType(assertion.state);
                        }
                        else {
                            // indented_outs() << "[StringChecker] Unknown assertion dimension: " << assertion.dimension << "\n";
                        }
                    }
                }
            }
            else {
                // indented_outs() << "[StringChecker] Could not extract variable name from argument " << i << "\n";

                // 对于无法提取变量名的参数，我们仍然需要检查是否有要求
                // 例如，字面量或复杂表达式
                std::vector<std::pair<std::string, AssertionBlock>> requireBlocks =
                    spec->findRequireBlocksForArg(i);

                if (!requireBlocks.empty()) {
                    // indented_outs() << "[StringChecker] Argument " << i << " has requirements but no variable name could be extracted\n";

                    // 对于字面量参数，我们可以做一些基本检查
                    if (ArgExpr->isNullPointerConstant(C.getASTContext(), Expr::NPC_ValueDependentIsNotNull)) {
                        // 检查是否允许 NULL
                        for (const auto& requirePair : requireBlocks) {
                            const AssertionBlock& requireBlock = requirePair.second;
                            for (const Assertion& assertion : requireBlock.assertions) {
                                if (assertion.dimension == "PointerStatus" && assertion.state != "NULL") {
                                    std::string errorMsg = "Parameter " + std::to_string(i) +
                                        " requires PointerStatus=" + assertion.state +
                                        " but NULL was passed";
                                    reportBug(C, *NullDerefBug, errorMsg, ArgExpr);
                                    // indented_outs() << "[StringChecker] VIOLATION: " << errorMsg << "\n";
                                }
                            }
                        }
                    }
                }
            }
        }

        // indented_outs() << "[StringChecker] Pre-call check completed for: " << funcName << "\n";
    }

    bool StringBasedChecker::evalCall(const CallEvent& Call, CheckerContext& C) const {
        IndentRAII Indent;

        std::string funcName = "";
        const FunctionDecl* FD = dyn_cast_or_null<FunctionDecl>(Call.getDecl());
        if (!FD) {
            // call.getOriginExpr() is a CallExpr
            const CallExpr* CE = dyn_cast_or_null<CallExpr>(Call.getOriginExpr());
            if (CE) {
                FD = CE->getDirectCallee();
                if (FD) {
                    funcName = FD->getNameAsString();
                }
            }
        }
        else {
            funcName = FD->getNameAsString();
        }
        if (funcName == "" || FD == nullptr) {
            return true;
        }

        std::string qualifiedName = buildQualifiedFunctionName(FD, C);
        // indented_outs() << "[StringChecker] evalCall for: " << funcName << "\n";

        ProgramStateRef State = C.getState();
        std::string lhsName = "";
        if (const auto* CE = dyn_cast_or_null<CallExpr>(Call.getOriginExpr())) {
            lhsName = resolveLHSNameFromCall(CE, C, this);
        }

        const FunctionSummary* spec = SpecStore.findFunction(funcName, qualifiedName);
        if (!spec) {
            // indented_outs() << "[StringChecker] No function spec for evalCall, use default state\n";
            /**
             * use default state, if LHSName is not empty, set it to VALID
             * if LHSName is empty, set it to NULL
             */
            if (!lhsName.empty()) {
                VarState vs = VarState(VarState::VALID, VarState::INIT, VarState::ALLOC_UNDEFINED);
                State = State->set<RegionState>(lhsName, vs);
                C.addTransition(State);
            }
            return true;
        }

        bool shouldUpdate = false;
        if (!lhsName.empty()) {
            std::vector<ResultBlock> retBlocks = spec->results;

            // 仅当所有结果的条件都是 ALWAYS_TRUE（无法区分路径）时，才挂起 PendingCallUpdate
            bool notAlwaysTrue = true;
            for (const auto& rb : retBlocks) {
                if (rb.condition.op == "ALWAYS_TRUE") { notAlwaysTrue = false; break; }
            }
            if ((retBlocks.size() > 1 && notAlwaysTrue)
                || (retBlocks.size() == 1 && retBlocks[0].condition.op == "EQ" && retBlocks[0].condition.value == "NULL")) {
                // indented_outs() << "[StringChecker] Multiple retVal result blocks detected (" << retBlocks.size() << "). Deferring via PendingCallUpdate.\n";

                // 直接以精确变量名记录 UNCHECKED 与 PendingCallUpdate
                VarState vs = getVarState(lhsName, State);
                // 对返回值，根据所有 ResultBlock 中的 PointerStatus 计算“最弱状态”
                {
                    VarState::PointerValueState weakest =
                        findWeakestPointerForKeyPrefix(*spec, "retVal", vs);
                    vs.updateWeakestPointerState(weakest);
                }
                vs.setUnchecked(true);
                State = State->set<RegionState>(lhsName, vs);

                // indented_outs() << "[StringChecker] Stored PendingCallUpdate for LHS '" << lhsName << "'\n";
                // vs.dumpToStream(indented_outs());

                // 同步处理：对具有 effect 的参数也标记为 UNCHECKED，并挂起 PendingCallUpdate（键为实参变量名）
                std::vector<std::string> argNames;
                for (unsigned i = 0; i < Call.getNumArgs(); ++i) {
                    const Expr* ArgExpr = Call.getArgExpr(i);
                    std::string baseArgName = getVarNameFromExpr(ArgExpr);
                    if (baseArgName.empty()) continue;

                    auto argBlocks = spec->findResultBlocksForArg(i);
                    if (argBlocks.empty()) continue;

                    // std::vector<std::string> symbols = parseSymbol2Strings(baseArgName);
                    // if (symbols.size() == 0) {
                    //     continue;
                    // }
                    // std::string who = "arg" + std::to_string(i);
                    // for (int j = 1; j < symbols.size(); j++) {
                    //     who += symbols[j];
                    // }

                    // bool isTheSame = false;
                    // for (const auto& block : argBlocks) {
                    //     for (const auto& kv : block.effect) {
                    //         const std::string& key = kv.first;
                    //         if (key == who) {
                    //             isTheSame = true;
                    //             break;
                    //         }
                    //     }
                    //     if (isTheSame) {
                    //         break;
                    //     }
                    // }

                    // 如果是取址 &x，则以 x 作为挂起键；否则用原始变量名
                    std::string pendingKey = baseArgName;
                    if (!pendingKey.empty() && pendingKey[0] == '&') {
                        pendingKey = pendingKey.substr(1);
                    }

                    VarState argVS = getVarState(pendingKey, State);
                    // 在 UNCHECKED 期间记录该参数在所有结果中的“最弱指针状态”
                    {
                        std::string argKey = "arg" + std::to_string(i);
                        std::string derefKey = "*arg" + std::to_string(i);
                        VarState::PointerValueState weakestArg =
                            findWeakestPointerForKeyPrefix(*spec, argKey, argVS);
                        VarState::PointerValueState weakestDeref =
                            findWeakestPointerForKeyPrefix(*spec, derefKey, argVS);
                        // 取两者中更弱的一个
                        if (weakestArg != VarState::POINTER_UNDEFINED &&
                            (weakestDeref == VarState::POINTER_UNDEFINED ||
                                VarState::weakestPointerRank(weakestArg) <=
                                VarState::weakestPointerRank(weakestDeref))) {
                            argVS.updateWeakestPointerState(weakestArg);
                        }
                        else if (weakestDeref != VarState::POINTER_UNDEFINED) {
                            argVS.updateWeakestPointerState(weakestDeref);
                        }
                    }
                    argVS.setUnchecked(true);
                    argNames.push_back(pendingKey);
                    State = State->set<RegionState>(pendingKey, argVS);
                    // indented_outs() << "[StringChecker] Stored PendingCallUpdate for ARG '" << pendingKey << "' (arg" << i << ")\n";
                }

                // 构造 PendingCallUpdate，保存完整函数摘要，键为 LHS 变量名（字符串）
                PendingCallUpdate update(Call, *spec, argNames);
                State = State->set<PendingUpdatesMap>(lhsName, update);
            }
            else {
                // 单结果：可直接应用效果
                shouldUpdate = true;
                retBlocks = spec->findResultBlocksForRetVal();
                for (const auto& block : retBlocks) {
                    for (const auto& kv : block.effect) {
                        const std::string& key = kv.first; // retVal 或 retVal->field / retVal.field
                        const AssertionBlock& ab = kv.second;

                        // 解析 key，映射到实际 LHS 变量名（含成员）
                        std::vector<std::string> symbols = parseSymbol2Strings(key);
                        std::string who = lhsName;
                        if (symbols.size() > 1) {
                            who += symbols[1];
                        }

                        VarState current = getVarState(who, State);
                        bool touchedPtr = false;
                        bool touchedMem = false;
                        applyAssertions(current, ab.assertions, touchedPtr, touchedMem);
                        State = setVarState(who, current, State, C);
                    }
                }
            }
        }
        else {
            // find parent
            bool shouldEscape = false;
            bool hasCast = false;
            const LocationContext* LCtx = C.getLocationContext();
            if (LCtx && LCtx->getAnalysisDeclContext()) {
                ParentMap& PM = LCtx->getAnalysisDeclContext()->getParentMap();
                const Stmt* Curr = Call.getOriginExpr();
                // 向上爬最多若干层，跳过一层层的 cast/parens
                for (int depth = 0; Curr && depth < 20; ++depth) {
                    const Stmt* P = PM.getParent(Curr);
                    if (!P) break;
                    if (isa<BinaryOperator>(P)) {
                        // check P operator
                        const BinaryOperator* BO = dyn_cast<BinaryOperator>(P);
                        if (BO->isAssignmentOp()) {
                            shouldEscape = true;
                            break;
                        }
                        else {
                            Curr = P;
                            continue;
                        }
                    }
                    else if (isa<ImplicitCastExpr>(P) || isa<CStyleCastExpr>(P) || isa<ParenExpr>(P) ||
                        isa<UnaryOperator>(P) || isa<ArraySubscriptExpr>(P)) {
                        Curr = P; // 跳过包装
                        // check if cast to void
                        if (isa<ImplicitCastExpr>(P)) {
                            const ImplicitCastExpr* ICE = dyn_cast<ImplicitCastExpr>(P);
                            if (ICE->getSubExpr()->getType()->isVoidType()) {
                                hasCast = true;
                            }
                        }
                        if (isa<CStyleCastExpr>(P)) {
                            hasCast = true;
                        }
                        continue;
                    }
                    else if (isa<ReturnStmt>(P) || isa<IfStmt>(P) || isa<SwitchStmt>(P)
                        || isa<WhileStmt>(P) || isa<DoStmt>(P) || isa<ForStmt>(P) || isa<DeclStmt>(P)
                        || isa<CallExpr>(P) || isa<ConditionalOperator>(P)) {
                        shouldEscape = true;
                        break;
                    }
                    break;
                }
            }

            // 1) 多结果：认为是通过参数（如 *arg）进行判断，参照有 LHS 的处理，为相关参数挂起 Pending 并标记 unchecked
            if (spec->results.size() > 1) {
                auto argCondAppears = [&](unsigned idx) -> bool {
                    std::string needle = "*arg" + std::to_string(idx);
                    for (const auto& rb : spec->results) {
                        if (!rb.condition.op.empty() && rb.condition.op.rfind(needle, 0) == 0) return true;
                    }
                    return false;
                    };

                bool isMarked = false;
                std::vector<std::string> argNames;
                for (unsigned i = 0; i < Call.getNumArgs(); ++i) {
                    const Expr* ArgExpr = Call.getArgExpr(i);
                    std::string baseArgName = getVarNameFromExpr(ArgExpr);
                    // indented_outs() << "[StringChecker] baseArgName: " << baseArgName << "\n";
                    if (baseArgName.empty()) continue;

                    auto argBlocks = spec->findResultBlocksForArg(i);
                    // indented_outs() << "[StringChecker] argBlocks: " << argBlocks.size() << "\n";

                    if (!argBlocks.empty() && argCondAppears(i)) {
                        if (!isMarked) {
                            isMarked = true;
                        }

                        // 规范化待更新/挂起键：若为取地址形式 &p，实际受 *argN 影响的是 p
                        std::string pendingKey = baseArgName;
                        if (!pendingKey.empty() && pendingKey[0] == '&') {
                            pendingKey = pendingKey.substr(1);
                        }

                        // indented_outs() << "[StringChecker] pending call udpate working now\n";
                        // indented_outs() << "[StringChecker] pendingKey: " << pendingKey << "\n";

                        VarState argVS = getVarState(pendingKey, State);
                        // 计算该参数对应 *argN/argN 在所有结果中的“最弱指针状态”
                        {
                            std::string argKey = "arg" + std::to_string(i);
                            std::string derefKey = "*arg" + std::to_string(i);
                            VarState::PointerValueState weakestArg =
                                findWeakestPointerForKeyPrefix(*spec, argKey, argVS);
                            VarState::PointerValueState weakestDeref =
                                findWeakestPointerForKeyPrefix(*spec, derefKey, argVS);
                            if (weakestArg != VarState::POINTER_UNDEFINED &&
                                (weakestDeref == VarState::POINTER_UNDEFINED ||
                                    VarState::weakestPointerRank(weakestArg) <=
                                    VarState::weakestPointerRank(weakestDeref))) {
                                argVS.updateWeakestPointerState(weakestArg);
                            }
                            else if (weakestDeref != VarState::POINTER_UNDEFINED) {
                                argVS.updateWeakestPointerState(weakestDeref);
                            }
                        }
                        argVS.setUnchecked(true);
                        argNames.push_back(pendingKey);
                        State = State->set<RegionState>(pendingKey, argVS);
                        PendingCallUpdate update(Call, *spec, argNames);
                        // update.dumpToStream(indented_outs());
                        State = State->set<PendingUpdatesMap>(pendingKey, update);
                    }
                }
                // 不立即更新，交由后续分支解包
                // check if the effect is empty, if so, do not report bug
                bool isEffectEmpty = true;
                for (const auto& rb : spec->results) {
                    if (!rb.effect.empty()) {
                        isEffectEmpty = false;
                        break;
                    }
                }
                bool notAlwaysTrue = true;
                for (const auto& rb : spec->results) {
                    if (rb.condition.op == "ALWAYS_TRUE") { notAlwaysTrue = false; break; }
                }
                if (!isMarked && !shouldEscape && !hasCast && !isEffectEmpty && notAlwaysTrue) {
                    reportBug(C, *UnusedReturnBug, "multi result function call with return value", Call.getOriginExpr(), "function Call retval");
                }
            }
            // 2) 单结果：如果 condition 是 EQ NULL，说明进行了合并，报告未使用返回值问题
            else if (spec->results.size() == 1) {
                const auto& only = spec->results[0].condition;
                if (only.op == "EQ" && only.value == "NULL" && !shouldEscape) {
                    reportBug(C, *UnusedReturnBug, "Unused return value which could be NULL", Call.getOriginExpr(), "function Call retval");
                }
                else {
                    shouldUpdate = true;
                }
            }
            else {
                // 无结果：允许继续后续逻辑
                shouldUpdate = true;
            }
        }

        // indented_outs() << "[StringChecker] shouldUpdate: " << shouldUpdate << "\n";

        if (shouldUpdate) {
            // indented_outs() << "[StringChecker] Updating VarState for arguments\n";
            for (unsigned i = 0; i < Call.getNumArgs(); ++i) {
                const Expr* ArgExpr = Call.getArgExpr(i);
                std::string baseArgName = getVarNameFromExpr(ArgExpr);
                // indented_outs() << "[StringChecker] baseArgName: " << baseArgName << "\n";
                if (baseArgName.empty())
                    continue;

                std::vector<ResultBlock> argBlocks = spec->findResultBlocksForArg(i);
                // indented_outs() << "[StringChecker] argBlocks: " << argBlocks.size() << "\n";
                if (argBlocks.empty())
                    continue;

                for (const auto& block : argBlocks) {
                    for (const auto& kv : block.effect) {
                        const std::string& key = kv.first;               // e.g., arg0, *arg0, arg0->field, (*arg0).field
                        const AssertionBlock& ab = kv.second;

                        // 解析 key，拼接出实际要更新的变量名（考虑 & 实参的情况）
                        std::vector<std::string> symbols = parseSymbol2Strings(key);
                        if (symbols.empty()) continue;

                        const std::string& head = symbols[0];

                        // 检测是否为取址参数 &x
                        bool isAddrOf = false;
                        const Expr* EffectiveArg = ArgExpr;
                        if (const auto* UO = dyn_cast<UnaryOperator>(ArgExpr)) {
                            if (UO->getOpcode() == UO_AddrOf) {
                                isAddrOf = true;
                                EffectiveArg = UO->getSubExpr()->IgnoreParenImpCasts();
                            }
                        }
                        std::string baseName = isAddrOf ? getVarNameFromExpr(EffectiveArg) : baseArgName;

                        std::string who;
                        if (!head.empty() && head[0] == '*' && head.rfind("*arg", 0) == 0) {
                            // 处理 *argN
                            if (isAddrOf) {
                                // *(&x) => x
                                who = baseName;
                            }
                            else {
                                who = "*" + baseName;
                            }
                            // 附加成员（通常不与 *argN 同时出现，保守处理）
                            if (symbols.size() > 1) {
                                std::string suffix = symbols[1];
                                // 若为 &x 且使用箭头，改为点
                                if (isAddrOf && suffix.rfind("->", 0) == 0) {
                                    suffix = "." + suffix.substr(2);
                                }
                                who += suffix;
                            }
                        }
                        else {
                            // 处理 argN / argN->field / argN.field
                            who = baseName;
                            if (symbols.size() > 1) {
                                std::string suffix = symbols[1];
                                if (isAddrOf && suffix.rfind("->", 0) == 0) {
                                    suffix = "." + suffix.substr(2);
                                }
                                who += suffix;
                            }
                        }

                        VarState current = getVarState(who, State);
                        bool touchedPtr = false;
                        bool touchedMem = false;

                        // indented_outs() << "[StringChecker] Current VarState for " << who << ": ";
                        // current.dumpToStream(indented_outs());

                        // 仅覆盖断言指定的维度（使用封装的函数）
                        applyAssertions(current, ab.assertions, touchedPtr, touchedMem);

                        // indented_outs() << "[StringChecker] Updated VarState for " << who << ": ";
                        // current.dumpToStream(indented_outs());

                        State = setVarState(who, current, State, C);
                    }
                }
            }
        }

        C.addTransition(State);

        return true;
    }

    void StringBasedChecker::checkBranchCondition(const Stmt* Condition, CheckerContext& C) const {
        IndentRAII Indent;
        const Expr* CondExpr = dyn_cast_or_null<Expr>(Condition);

        ProgramStateRef State = C.getState();
        if (!CondExpr) {
            C.addTransition(State);
            return;
        }

        // indented_outs() << "[StringChecker] Branch condition\n";
        CondExpr = CondExpr->IgnoreCasts();
        CondExpr->dumpColor();

        if (const auto* BO = dyn_cast<BinaryOperator>(CondExpr)) {
            // 处理 if (ret = func()) 赋值表达式作为条件
            if (BO->getOpcode() == BO_Assign) {
                std::string assignedVarName = getVarNameFromExpr(BO->getLHS()->IgnoreParenImpCasts());
                if (!assignedVarName.empty()) {
                    QualType T = BO->getLHS()->getType();
                    if (T->isIntegerType()) {
                        BranchInfo branchInfo(assignedVarName, "NEQ", "ZERO", Condition);
                        State = addBranchInfo(branchInfo, State);
                    }
                    else {
                        BranchInfo branchInfo(assignedVarName, "NEQ", "NULL", Condition);
                        State = addBranchInfo(branchInfo, State);
                    }
                }
            }
            else if (BO->getOpcode() == BO_EQ || BO->getOpcode() == BO_NE ||
                BO->getOpcode() == BO_LT || BO->getOpcode() == BO_LE ||
                BO->getOpcode() == BO_GT || BO->getOpcode() == BO_GE) {
                std::string lhsName = getVarNameFromExpr(BO->getLHS());
                bool isVisit = false;

                // 检查是否与 NULL 比较
                if (!lhsName.empty() && (BO->getOpcode() == BO_EQ || BO->getOpcode() == BO_NE) &&
                    BO->getRHS()->isNullPointerConstant(
                        C.getASTContext(), Expr::NPC_ValueDependentIsNotNull)) {
                    isVisit = true;
                    std::string op = (BO->getOpcode() == BO_EQ) ? "EQ" : "NEQ";
                    BranchInfo branchInfo(lhsName, op, "NULL", Condition);

                    State = addBranchInfo(branchInfo, State);
                }
                // 检查是否与整数常量比较（包括 EOF）
                else if (!lhsName.empty()) {
                    isVisit = true;

                    int64_t intValue = 0;
                    if (tryExtractIntegerConstant(BO->getRHS(), intValue)) {
                        // 将与常量的比较规约为与 ZERO 的关系
                        auto emitZeroRel = [&](const std::string& outOp) {
                            BranchInfo bi(lhsName, outOp, "ZERO", Condition);
                            State = addBranchInfo(bi, State);
                            };

                        switch (BO->getOpcode()) {
                        case BO_EQ:
                            if (intValue == 0) emitZeroRel("EQ");
                            else if (intValue > 0) emitZeroRel("GT");
                            else emitZeroRel("LT");
                            break;
                        case BO_NE:
                            if (intValue == 0) emitZeroRel("NEQ");
                            // x != 非零：无法确定与 0 的关系，跳过
                            break;
                        case BO_GT:
                            if (intValue >= 0) emitZeroRel("GT");
                            else emitZeroRel("GTE");
                            break;
                        case BO_GE:
                            if (intValue > 0) emitZeroRel("GT");
                            else if (intValue == 0) emitZeroRel("GTE");
                            break;
                        case BO_LT:
                            if (intValue <= 0) emitZeroRel("LT");
                            else emitZeroRel("LTE");
                            break;
                        case BO_LE:
                            if (intValue < 0) emitZeroRel("LT");
                            else if (intValue == 0) emitZeroRel("LTE");
                            break;
                        default:
                            break;
                        }
                    }
                }

                if (!isVisit) {
                    // 情况1: LHS 是 ParenExpr 包裹的 BinaryOperator (赋值中包含函数调用)
                    // 例如: (ret = func()) == 0
                    const Expr* lhsExpr = BO->getLHS()->IgnoreParenImpCasts();
                    if (const auto* ParenBO = dyn_cast<BinaryOperator>(lhsExpr)) {
                        if (ParenBO->getOpcode() == BO_Assign) {
                            // 检查赋值的右侧是否为函数调用
                            const Expr* assignedRHS = ParenBO->getRHS()->IgnoreParenImpCasts();
                            const Expr* assignedLHS = ParenBO->getLHS()->IgnoreParenImpCasts();
                            std::string assignedVarName = getVarNameFromExpr(assignedLHS);
                            if (const auto* CE = dyn_cast<CallExpr>(assignedRHS)) {
                                // 是函数调用，使用 CallInfo 建模
                                isVisit = true;

                                std::string funcCallStr;
                                if (const FunctionDecl* CalleeDecl = CE->getDirectCallee()) {
                                    funcCallStr = CalleeDecl->getNameAsString() + "()";
                                }
                                else {
                                    funcCallStr = "function_call()";
                                }

                                // 检查是否为整数常量，规约为与 ZERO 的关系
                                if (const auto* IL = dyn_cast<IntegerLiteral>(BO->getRHS())) {
                                    int64_t intValue = IL->getValue().getSExtValue();
                                    auto emitZeroRel = [&](const std::string& outOp) {
                                        BranchInfo bi(assignedVarName, outOp, "ZERO", Condition);
                                        State = addBranchInfo(bi, State);
                                        };
                                    if (BO->getOpcode() == BO_EQ) {
                                        if (intValue == 0) emitZeroRel("EQ");
                                        else if (intValue > 0) emitZeroRel("GT");
                                        else emitZeroRel("LT");
                                    }
                                    else if (BO->getOpcode() == BO_NE) {
                                        if (intValue == 0) emitZeroRel("NEQ");
                                    }
                                    else if (BO->getOpcode() == BO_GT) {
                                        if (intValue >= 0) emitZeroRel("GT");
                                        else emitZeroRel("GTE");
                                    }
                                    else if (BO->getOpcode() == BO_GE) {
                                        if (intValue > 0) emitZeroRel("GT");
                                        else if (intValue == 0) emitZeroRel("GTE");
                                    }
                                    else if (BO->getOpcode() == BO_LT) {
                                        if (intValue <= 0) emitZeroRel("LT");
                                        else emitZeroRel("LTE");
                                    }
                                    else if (BO->getOpcode() == BO_LE) {
                                        if (intValue < 0) emitZeroRel("LT");
                                        else if (intValue == 0) emitZeroRel("LTE");
                                    }
                                }
                                // 检查外层比较的 RHS 是否为 NULL
                                else if (BO->getRHS()->isNullPointerConstant(
                                    C.getASTContext(), Expr::NPC_ValueDependentIsNotNull)) {
                                    std::string op = (BO->getOpcode() == BO_EQ) ? "EQ" : "NEQ";
                                    // indented_outs() << "[StringChecker] Detected ParenExpr CallExpr comparison with NULL: "
                                        // << funcCallStr << " " << op << " NULL\n";
                                    BranchInfo branchInfo(assignedVarName, op, "NULL", Condition);
                                    State = addBranchInfo(branchInfo, State);
                                }
                                // 检查外层比较的 RHS 是否为整数常量
                                else {
                                    int64_t intValue = 0;
                                    if (tryExtractIntegerConstant(BO->getRHS(), intValue)) {
                                        std::string op = (BO->getOpcode() == BO_EQ) ? "EQ" : "NEQ";
                                        std::string valueStr;

                                        if (intValue == -1) {
                                            valueStr = "EOF";
                                            // indented_outs() << "[StringChecker] Detected ParenExpr CallExpr comparison with EOF: "
                                                // << funcCallStr << " " << op << " EOF\n";
                                        }
                                        else {
                                            valueStr = std::to_string(intValue);
                                            // indented_outs() << "[StringChecker] Detected ParenExpr CallExpr comparison with integer: "
                                                // << funcCallStr << " " << op << " " << intValue << "\n";
                                        }

                                        BranchInfo branchInfo(assignedVarName, op, valueStr, Condition);
                                        State = addBranchInfo(branchInfo, State);
                                    }
                                }
                            }
                            else {
                                // 不是函数调用，提取赋值的左侧变量名进行建模
                                std::string assignedVarName = getVarNameFromExpr(ParenBO->getLHS());
                                if (!assignedVarName.empty()) {
                                    isVisit = true;

                                    // 检查 RHS 是否为 NULL
                                    if (BO->getRHS()->isNullPointerConstant(
                                        C.getASTContext(), Expr::NPC_ValueDependentIsNotNull)) {
                                        std::string op = (BO->getOpcode() == BO_EQ) ? "EQ" : "NEQ";
                                        // indented_outs() << "[StringChecker] Detected ParenExpr assignment comparison with NULL: "
                                            // << assignedVarName << " " << op << " NULL\n";
                                        BranchInfo branchInfo(assignedVarName, op, "NULL", Condition);
                                        State = addBranchInfo(branchInfo, State);
                                    }
                                    // 检查 RHS 是否为整数常量
                                    else {
                                        int64_t intValue = 0;
                                        if (tryExtractIntegerConstant(BO->getRHS(), intValue)) {
                                            std::string op = (BO->getOpcode() == BO_EQ) ? "EQ" : "NEQ";
                                            std::string valueStr;

                                            if (intValue == -1) {
                                                valueStr = "EOF";
                                                // indented_outs() << "[StringChecker] Detected ParenExpr assignment comparison with EOF: "
                                                    // << assignedVarName << " " << op << " EOF\n";
                                            }
                                            else {
                                                valueStr = std::to_string(intValue);
                                                // indented_outs() << "[StringChecker] Detected ParenExpr assignment comparison with integer: "
                                                    // << assignedVarName << " " << op << " " << intValue << "\n";
                                            }

                                            BranchInfo branchInfo(assignedVarName, op, valueStr, Condition);
                                            State = addBranchInfo(branchInfo, State);
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // 情况2: LHS 是 CallExpr，直接与 RHS 比较
                    // 例如: func() == 0, strcmp(s1, s2) != 0
                    if (!isVisit && dyn_cast<CallExpr>(BO->getLHS()->IgnoreParenImpCasts())) {
                        const auto* CE = dyn_cast<CallExpr>(BO->getLHS()->IgnoreParenImpCasts());
                        if (CE) {
                            isVisit = true;

                            // 构建函数调用的表示（用于日志）
                            std::string funcCallStr;
                            if (const FunctionDecl* CalleeDecl = CE->getDirectCallee()) {
                                funcCallStr = CalleeDecl->getNameAsString() + "()";
                            }
                            else {
                                funcCallStr = "function_call()";
                            }

                            // integer literal -> 规约到 ZERO 关系
                            if (const auto* IL = dyn_cast<IntegerLiteral>(BO->getRHS())) {
                                int64_t intValue = IL->getValue().getSExtValue();
                                auto emitZeroRel = [&](const std::string& outOp) {
                                    CallInfo callInfo(CE, nullptr);
                                    BranchInfo bi(callInfo, outOp, "ZERO", Condition);
                                    State = addBranchInfo(bi, State);
                                    };
                                if (BO->getOpcode() == BO_EQ) {
                                    if (intValue == 0) emitZeroRel("EQ");
                                    else if (intValue > 0) emitZeroRel("GT");
                                    else emitZeroRel("LT");
                                }
                                else if (BO->getOpcode() == BO_NE) {
                                    if (intValue == 0) emitZeroRel("NEQ");
                                }
                                else if (BO->getOpcode() == BO_GT) {
                                    if (intValue >= 0) emitZeroRel("GT");
                                    else emitZeroRel("GTE");
                                }
                                else if (BO->getOpcode() == BO_GE) {
                                    if (intValue > 0) emitZeroRel("GT");
                                    else if (intValue == 0) emitZeroRel("GTE");
                                }
                                else if (BO->getOpcode() == BO_LT) {
                                    if (intValue <= 0) emitZeroRel("LT");
                                    else emitZeroRel("LTE");
                                }
                                else if (BO->getOpcode() == BO_LE) {
                                    if (intValue < 0) emitZeroRel("LT");
                                    else if (intValue == 0) emitZeroRel("LTE");
                                }
                            }
                            // 检查 RHS 是否为 NULL
                            else if (BO->getRHS()->isNullPointerConstant(
                                C.getASTContext(), Expr::NPC_ValueDependentIsNotNull)) {
                                std::string op = (BO->getOpcode() == BO_EQ) ? "EQ" : "NEQ";
                                // indented_outs() << "[StringChecker] Detected CallExpr comparison with NULL: "
                                    // << funcCallStr << " " << op << " NULL\n";
                                CallInfo callInfo(CE, nullptr);
                                // find function summary
                                const FunctionDecl* FD = CE->getDirectCallee();
                                if (FD) {
                                    std::string funcName = FD->getNameAsString();
                                    std::string qualifiedName = buildQualifiedFunctionName(FD, C);
                                    const FunctionSummary* spec = SpecStore.findFunction(funcName, qualifiedName);
                                    if (spec) {
                                        callInfo.setFunctionSummary(spec);
                                        BranchInfo branchInfo(callInfo, op, "NULL", Condition);
                                        State = addBranchInfo(branchInfo, State);
                                    }
                                }
                            }
                            // 检查 RHS 是否为整数常量
                            else {
                                int64_t intValue = 0;
                                if (tryExtractIntegerConstant(BO->getRHS(), intValue)) {
                                    std::string op = (BO->getOpcode() == BO_EQ) ? "EQ" : "NEQ";
                                    std::string valueStr;

                                    if (intValue == -1) {
                                        valueStr = "EOF";
                                        // indented_outs() << "[StringChecker] Detected CallExpr comparison with EOF: "
                                            // << funcCallStr << " " << op << " EOF\n";
                                    }
                                    else {
                                        valueStr = std::to_string(intValue);
                                        // indented_outs() << "[StringChecker] Detected CallExpr comparison with integer: "
                                            // << funcCallStr << " " << op << " " << intValue << "\n";
                                    }

                                    BranchInfo branchInfo(CE, op, valueStr, Condition);
                                    State = addBranchInfo(branchInfo, State);
                                }
                            }
                        }
                    }
                }
            }
        }
        else if (const auto* UO = dyn_cast<UnaryOperator>(CondExpr)) {
            if (UO->getOpcode() == UO_LNot) {
                const Expr* Sub = UO->getSubExpr()->IgnoreCasts();
                // if paren, ignore
                if (const auto* ParenE = dyn_cast<ParenExpr>(Sub)) {
                    Sub = ParenE->getSubExpr()->IgnoreCasts();
                }
                // A: !(a = b())
                if (const auto* BO = dyn_cast<BinaryOperator>(Sub)) {
                    if (BO->getOpcode() == BO_Assign) {
                        const Expr* LHS = BO->getLHS()->IgnoreCasts();
                        const Expr* RHS = BO->getRHS()->IgnoreCasts();
                        // RHS is call
                        if (const auto* CE = dyn_cast<CallExpr>(RHS)) {
                            std::string lhsName = getVarNameFromExpr(LHS);

                            QualType RT = CE->getDirectCallee()->getReturnType();
                            std::string valueStr;
                            if (RT->isIntegerType() || RT->isBooleanType()) {
                                valueStr = "ZERO";
                            }
                            else if (RT->isPointerType() || RT->isNullPtrType()) {
                                valueStr = "NULL";
                            }
                            else {
                                valueStr = "ZERO";
                            }
                            BranchInfo branchInfo(lhsName, "EQ", valueStr, Condition);
                            State = addBranchInfo(branchInfo, State);
                        }
                    }
                }
                // 情况 B: 取反的对象是函数调用，如 if (!a())
                else if (const auto* CE = dyn_cast<CallExpr>(Sub)) {
                    const FunctionDecl* FD = CE->getDirectCallee();
                    if (FD) {
                        QualType RT = FD->getReturnType();
                        std::string op = "EQ";
                        std::string valueStr;
                        if (RT->isIntegerType() || RT->isBooleanType()) {
                            valueStr = "ZERO"; // !a() => a() == 0
                        }
                        else if (RT->isPointerType() || RT->isNullPtrType()) {
                            valueStr = "NULL"; // !a() => a() == NULL
                        }
                        else {
                            // 其他返回类型，保守地按整数零处理
                            valueStr = "ZERO";
                        }

                        // 附带函数摘要信息，便于后续匹配
                        CallInfo callInfo(CE, nullptr);
                        std::string funcName = FD->getNameAsString();
                        std::string qualifiedName = buildQualifiedFunctionName(FD, C);
                        const FunctionSummary* spec = SpecStore.findFunction(funcName, qualifiedName);
                        if (spec) {
                            callInfo.setFunctionSummary(spec);
                        }
                        BranchInfo branchInfo(callInfo, op, valueStr, Condition);
                        State = addBranchInfo(branchInfo, State);
                    }
                }
                else {
                    std::string varName = getVarNameFromExpr(Sub);
                    if (!varName.empty()) {
                        QualType T = Sub->getType();
                        if (T->isIntegerType()) {
                            BranchInfo branchInfo(varName, "EQ", "ZERO", Condition);
                            State = addBranchInfo(branchInfo, State);
                        }
                        else {
                            BranchInfo branchInfo(varName, "EQ", "NULL", Condition);
                            State = addBranchInfo(branchInfo, State);
                        }
                    }
                }
            }
        }
        else if (const auto* CE = dyn_cast<CallExpr>(CondExpr)) {
            // if (func())
            const FunctionDecl* FD = CE->getDirectCallee();
            CallInfo callInfo(CE, nullptr);
            if (FD) {
                std::string funcName = FD->getNameAsString();
                std::string qualifiedName = buildQualifiedFunctionName(FD, C);
                const FunctionSummary* spec = SpecStore.findFunction(funcName, qualifiedName);
                if (spec) {
                    callInfo.setFunctionSummary(spec);
                }
                QualType RT = FD->getReturnType();
                if (RT->isIntegerType() || RT->isBooleanType()) {
                    BranchInfo branchInfo(callInfo, "NEQ", "ZERO", Condition);
                    State = addBranchInfo(branchInfo, State);
                }
                else {
                    BranchInfo branchInfo(callInfo, "NEQ", "NULL", Condition);
                    State = addBranchInfo(branchInfo, State);
                }
            }
            else {
                // Indirect call or unknown
                BranchInfo branchInfo(callInfo, "NEQ", "ZERO", Condition);
                State = addBranchInfo(branchInfo, State);
            }
        }
        else if (dyn_cast<DeclRefExpr>(CondExpr) || dyn_cast<MemberExpr>(CondExpr)) {
            const Expr* E = dyn_cast<Expr>(CondExpr);
            std::string varName = getVarNameFromExpr(E);
            if (!varName.empty()) {
                QualType T = E->getType();
                if (T->isIntegerType()) {
                    BranchInfo branchInfo(varName, "NEQ", "ZERO", Condition);
                    State = addBranchInfo(branchInfo, State);
                }
                else {
                    BranchInfo branchInfo(varName, "NEQ", "NULL", Condition);
                    State = addBranchInfo(branchInfo, State);
                }
            }
        }
        else {
            // indented_outs() << "[StringChecker] No relevant branch condition found.\n";
        }
        // indented_outs() << "[StringChecker] Branch condition check finished.\n";
        C.addTransition(State);
    }

    ProgramStateRef StringBasedChecker::evalAssume(ProgramStateRef state, SVal Cond, bool Assumption) const {
        IndentRAII Indent;
        // indented_outs() << "========== evalAssume ==========\n";
        // indented_outs() << " -> Assumption: " << (Assumption ? "True" : "False") << "\n";
        // Retrieve the branch information collected by checkBranchCondition.
        llvm::ImmutableSet<BranchInfo> branchSet = state->get<LastBranchInfo>();
        if (branchSet.isEmpty()) {
            // indented_outs() << " -> No branch info found. No state change.\n";
            // indented_outs() << "========== evalAssume Finished ==========\n\n";
            return state;
        }

        // We've retrieved the info, so clear it from the state to avoid reprocessing.
        ProgramStateRef NewState = state->remove<LastBranchInfo>();
        for (const BranchInfo& BI : branchSet) {
            // indented_outs() << " -> Processing BranchInfo: ";
            // BI.dumpToStream(indented_outs());

            // 判断是函数调用还是变量
            std::string VarName;
            if (BI.isCallExpr) {
                // 直接的函数调用比较，例如: func() == 0, strcmp(s1, s2) != 0
                // indented_outs() << "    - BranchInfo type: CallExpr (direct function call)\n";
                if (!BI.info.CE) {
                    // indented_outs() << "    - Warning: CallExpr is null, skipping.\n";
                    continue;
                }

                const CallExpr* CE = BI.info.CE;

                // 获取函数声明
                const FunctionDecl* FD = CE->getDirectCallee();
                if (!FD) {
                    // indented_outs() << "    - Warning: Cannot get FunctionDecl from CallExpr, skipping.\n";
                    continue;
                }

                std::string funcName = FD->getNameAsString();
                // indented_outs() << "    - Function name: " << funcName << "\n";

                // 查找函数规格
                const FunctionSummary* spec = (BI.info.Summary) ? BI.info.Summary : nullptr;
                if (!spec) {
                    // indented_outs() << "    - No function spec found for: " << funcName << ", skipping.\n";
                    continue;
                }

                // indented_outs() << "    - Found function spec for: " << funcName << "\n";
                // spec->prettyPrint(indented_outs(), 2);

                // 计算 effectiveOp
                const std::string& Op = BI.Op;
                bool isEqualityCheck = (Op == "EQ");
                bool isInequalityCheck = (Op == "NEQ");

                std::string effectiveOp = Op;
                if (!Assumption) {
                    if (isEqualityCheck) {
                        effectiveOp = "NEQ";
                    }
                    else if (isInequalityCheck) {
                        effectiveOp = "EQ";
                    }
                }

                // indented_outs() << "    - Effective operation after assumption: " << effectiveOp << "\n";
                // indented_outs() << "    - Comparing with value: " << BI.ConstValue << "\n";

                // 查找匹配的 resultBlock
                bool foundMatch = false;
                for (const auto& resultBlock : spec->results) {
                    // 检查返回值条件是否匹配（使用智能匹配）
                    if (smartConditionMatch(resultBlock.condition, effectiveOp, BI.ConstValue)) {
                        // indented_outs() << "    - Found matching result block for condition: "
                            // << resultBlock.condition.op << " " << resultBlock.condition.value << "\n";
                        foundMatch = true;

                        // 应用该 resultBlock 的效果到参数上
                        for (const auto& kv : resultBlock.effect) {
                            const std::string& key = kv.first;
                            const AssertionBlock& ab = kv.second;

                            // indented_outs() << "      - Processing effect key: " << key << "\n";

                            // 解析 key，提取参数信息
                            std::vector<std::string> symbols = parseSymbol2Strings(key);
                            if (symbols.empty()) {
                                // indented_outs() << "        - Warning: Empty symbols, skipping.\n";
                                continue;
                            }

                            const std::string& head = symbols[0];

                            // 跳过 retVal
                            if (head == "retVal") {
                                // indented_outs() << "        - Skipping retVal (no variable to update).\n";
                                continue;
                            }

                            // 处理参数 (arg0, arg1, ...)
                            if (head.rfind("arg", 0) == 0) {
                                unsigned idx = 0;
                                idx = std::stoul(head.substr(3));

                                if (idx >= CE->getNumArgs()) {
                                    // indented_outs() << "        - Warning: Arg index out of range: " << idx << ", skipping.\n";
                                    continue;
                                }

                                // 获取参数表达式
                                const Expr* ArgExpr = CE->getArg(idx);
                                std::string baseArgName = this->getVarNameFromExpr(ArgExpr);
                                if (baseArgName.empty()) {
                                    // indented_outs() << "        - Warning: Cannot extract variable name from arg" << idx << ", skipping.\n";
                                    continue;
                                }

                                // 构建完整的变量名（包含成员访问）
                                std::string who = baseArgName;
                                if (symbols.size() > 1) {
                                    who += symbols[1];
                                }

                                // indented_outs() << "        - Updating variable: " << who << "\n";

                                // 获取当前状态
                                VarState current = getVarState(who, NewState);
                                // indented_outs() << "        - Current VarState: ";
                                // current.dumpToStream(indented_outs());

                                // 应用断言（使用封装的函数）
                                bool touchedPtr = false;
                                bool touchedMem = false;
                                applyAssertions(current, ab.assertions, touchedPtr, touchedMem);

                                // 更新状态
                                NewState = NewState->set<RegionState>(who, current);
                                ResolvedSymbolUpdateTask Task(who, current);
                                NewState = NewState->add<ResolvedSymbolTasks>(Task);

                                // indented_outs() << "        - Updated VarState: ";
                                // current.dumpToStream(indented_outs());
                            }
                        }

                        break; // 找到匹配的 resultBlock 后退出循环
                    }
                }

                if (!foundMatch) {
                    // indented_outs() << "    - No matching result block found for condition: "
                        // << effectiveOp << " " << BI.ConstValue << "\n";
                }

                continue; // 处理完直接 CallExpr，继续下一个 BranchInfo
            }
            else {
                // 变量比较，例如: ret == 0 或 (ret = func()) == 0
                VarName = BI.VarName;
                // indented_outs() << "    - BranchInfo type: Variable comparison (VarName: " << VarName << ")\n";
                if (VarName.empty()) {
                    // indented_outs() << "    - Warning: VarName is empty, skipping.\n";
                    continue;
                }
            }

            const VarState* CurrentVS = NewState->get<RegionState>(VarName);

            VarState NewVS;
            if (!CurrentVS) {
                // indented_outs() << "    - No existing VarState for variable: " << VarName << ". Using the default VarState.\n";
                NewVS = VarState();
            }
            else {
                NewVS = *CurrentVS;
            }

            // Create a mutable copy to modify.
            // indented_outs() << "    - Current VarState: ";
            // NewVS.dumpToStream(indented_outs());

            // The check itself resolves any "unchecked" status.

            // Determine the new pointer state based on the operation and assumption.
            /**
             * @todo
             */
            const std::string& Op = BI.Op;
            bool isEqualityCheck = (Op == "EQ"); // e.g., ptr == NULL
            bool isInequalityCheck = (Op == "NEQ"); // e.g., ptr != NULL

            // indented_outs() << "    - Checking assumption for branch: " << Op << " , " << BI.ConstValue << "\n";
            if (isEqualityCheck) {
                // indented_outs() << "    - This is an equality check.\n";
            }
            if (isInequalityCheck) {
                // indented_outs() << "    - This is an inequality check.\n";
            }

            std::string effectiveOp = BI.Op;
            if (!Assumption) {
                if (isEqualityCheck) {
                    effectiveOp = "NEQ";
                }
                else if (isInequalityCheck) {
                    effectiveOp = "EQ";
                }
            }

            // indented_outs() << "    - Effective operation after assumption: " << effectiveOp << "\n";

            // --- New Logic: Handle states from multi-outcome function calls ---
            /**
             * we should use the BranchInfo variable name to get the PendingCallUpdate
             * the summary is inside the pending update
             */
            const PendingCallUpdate* update = NewState->get<PendingUpdatesMap>(VarName);
            if (!update) {
                // indented_outs() << "    - No pending update found for variable: " << VarName << ". Skipping.\n";
                // Fallback Logic for simple branch conditions
                // indented_outs() << "    - No pending update. Applying simple branch constraint.\n";
                bool outcome = (isEqualityCheck && Assumption) || (isInequalityCheck && !Assumption);
                if (BI.ConstValue == "NULL") {
                    if (outcome) {
                        NewVS.setPointerValueState(VarState::NULL_PTR);
                        // indented_outs() << "    - Outcome: Pointer is NULL. New state: NULL_PTR\n";
                    }
                    else {
                        NewVS.setPointerValueState(VarState::VALID);
                        // indented_outs() << "    - Outcome: Pointer is NOT NULL. New state: VALID\n";
                    }
                }
                NewState = NewState->set<RegionState>(VarName, NewVS);
                ResolvedSymbolUpdateTask Task(VarName, NewVS);
                Task.shouldStrongUpdate = true;
                NewState = NewState->add<ResolvedSymbolTasks>(Task);
                continue;
            }

            // indented_outs() << "    - Found pending update for variable: " << VarName << "\n";
            // update->dumpToStream(indented_outs());

            bool shouldStrongUpdate = true;
            FunctionSummary summary = update->getSummary();
            // indented_outs() << "    - Found summary for function.\n";
            // summary.prettyPrint(llvm::outs(), 2);
            // Iterate through possible outcomes described in the summary.
            if (summary.results.size() == 1 && summary.results[0].condition.op == "EQ" && summary.results[0].condition.value == "NULL") {
                bool outcome = (isEqualityCheck && Assumption) || (isInequalityCheck && !Assumption);
                if (BI.ConstValue == "NULL") {
                    if (outcome) {
                        // Condition implies the pointer is NULL.
                        NewVS.setPointerValueState(VarState::NULL_PTR);
                        // indented_outs() << "    - Outcome: Pointer is NULL. New state: NULL_PTR\n";
                    }
                    else {
                        // Condition implies the pointer is not NULL (i.e., valid).
                        NewVS.setPointerValueState(VarState::VALID);
                        // indented_outs() << "    - Outcome: Pointer is VALID. New state: VALID\n";

                        // change it to VALID
                        for (auto& kv : summary.results[0].effect) {
                            if (kv.first == "retVal") {
                                for (auto& assertion : kv.second.assertions) {
                                    if (assertion.dimension == "PointerStatus") {
                                        assertion.state = "VALID";
                                    }
                                }
                                break;
                            }
                        }
                    }
                    shouldStrongUpdate = false;

                    FunctionSummary summary4Task;
                    summary4Task.qualified_name = update->getSummary().qualified_name + " (after assume)";
                    summary4Task.results = { summary.results[0] };
                    // summary4Task.prettyPrint(llvm::outs(), 2);
                    ResolvedCallUpdateTask Task(update->getCallInfo(), summary4Task, update->getArgNames());

                    // summary4Task.prettyPrint(llvm::outs(), 2);

                    // indented_outs() << "    ============= Creating ResolvedCallUpdateTask. =============\n";
                    // Task.dumpToStream(indented_outs());
                    NewState = NewState->add<ResolvedCallTasks>(Task);

                    // The pending update is now resolved, so remove it.
                    NewState = NewState->remove<PendingUpdatesMap>(VarName);
                }
            }
            else {
                for (const auto& resultBlock : summary.results) {
                    // Check if the branch condition matches the condition in the summary.
                    // Note: This assumes a simple condition structure for now.
                    // The variable in the condition is assumed to be the return value ("retVal").

                    if (smartConditionMatch(resultBlock.condition, effectiveOp, BI.ConstValue)) {
                        shouldStrongUpdate = false;
                        // indented_outs() << "    - Found matching result block for condition: "
                            // << resultBlock.condition.op << " " << resultBlock.condition.value << "\n";

                        // Determine if we are on the 'true' path of this specific condition.
                        // indented_outs() << "    - Condition met. Creating ResolvedCallUpdateTask.\n";
                        FunctionSummary summary4Task;
                        summary4Task.qualified_name = update->getSummary().qualified_name + " (after assume)";
                        summary4Task.results = { resultBlock };
                        // resultBlock.prettyPrint(llvm::outs(), 2);
                        ResolvedCallUpdateTask Task(update->getCallInfo(), summary4Task, update->getArgNames());

                        // summary4Task.prettyPrint(llvm::outs(), 2);

                        // indented_outs() << "    ============= Creating ResolvedCallUpdateTask. =============\n";
                        // Task.dumpToStream(indented_outs());
                        NewState = NewState->add<ResolvedCallTasks>(Task);

                        // The pending update is now resolved, so remove it.
                        NewState = NewState->remove<PendingUpdatesMap>(VarName);
                        break;
                    }
                }
            }

            // --- Fallback/Default Logic for simple null checks ---
            // The effective outcome of the check.
            // For `ptr == NULL`, if assumption is true, the outcome is "is null".
            // For `ptr != NULL`, if assumption is true, the outcome is "is not null".
            bool outcome = (isEqualityCheck && Assumption) || (isInequalityCheck && !Assumption);
            if (BI.ConstValue == "NULL") {
                if (outcome) {
                    // Condition implies the pointer is NULL.
                    NewVS.setPointerValueState(VarState::NULL_PTR);
                    // indented_outs() << "    - Outcome: Pointer is NULL. New state: NULL_PTR\n";

                }
                else {
                    // Condition implies the pointer is not NULL (i.e., valid).
                    NewVS.setPointerValueState(VarState::VALID);
                    // indented_outs() << "    - Outcome: Pointer is NOT NULL. New state: VALID\n";
                }
            }

            // Update the state for the variable with the new VarState.
            NewState = NewState->set<RegionState>(VarName, NewVS);
            ResolvedSymbolUpdateTask Task(VarName, NewVS);
            Task.shouldStrongUpdate = shouldStrongUpdate;
            NewState = NewState->add<ResolvedSymbolTasks>(Task);
        }

        // indented_outs() << "========== evalAssume Finished ==========\n\n";
        return NewState;
    }
} // namespace

// ============================================================================
// 注册检查器
// ============================================================================

void registerStringBasedChecker(CheckerManager& Mgr) {
    StringBasedChecker* Checker = Mgr.registerChecker<StringBasedChecker>();

    std::string LibSpecFile = Mgr.getAnalyzerOptions()
        .getCheckerStringOption(Checker, "LibrarySpecFile").str();
    std::string UserSpecFile = Mgr.getAnalyzerOptions()
        .getCheckerStringOption(Checker, "UserSpecFile").str();

    Checker->initialize(LibSpecFile, UserSpecFile);
}

bool shouldRegisterStringBasedChecker(CheckerManager const&) {
    return true;
}

// 注册插件
extern "C" void clang_registerCheckers(CheckerRegistry& Registry) {
    Registry.addChecker(registerStringBasedChecker, shouldRegisterStringBasedChecker,
        "security.StringBasedChecker", "String-based path-sensitive checker", "", false);
    Registry.addCheckerOption("string", "security.StringBasedChecker", "LibrarySpecFile",
        "/root/llvm-project-16.0.0.src/cova/testsuites/library/library_spec_database.json", "Library function specification file", "alpha");
    Registry.addCheckerOption("string", "security.StringBasedChecker", "UserSpecFile",
        "/root/llvm-project-16.0.0.src/cova/testsuites/library/test.json", "User function specification file", "alpha");
}

extern "C" const char clang_analyzerAPIVersionString[] = CLANG_ANALYZER_API_VERSION_STRING;