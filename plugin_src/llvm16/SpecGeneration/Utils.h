/*
 * Utils.h
 *
 * 工具函数和辅助函数，用于抽象值分析
 */

 #ifndef UTILS_H
 #define UTILS_H
 
 #include "DataStructures.h"
 #include "clang/AST/Stmt.h"
 #include "clang/AST/Decl.h"
 #include "clang/AST/Expr.h"
 #include "clang/AST/ParentMap.h"
 #include "llvm/Support/raw_ostream.h"
 #include <string>
 #include <map>
 #include <fstream>
 #include <sstream>
 #include <cstdio>
 #include <ctime>
 #include <algorithm>
 
 namespace absval {
 
     using namespace llvm;
     using namespace clang;
     using json = nlohmann::json;
 
     // ============================================================================
     // 变量名提取工具
     // ============================================================================
 
     /**
      * @brief 从AST表达式中提取变量名字符串
      *
      * 支持以下情况：
      * - 直接变量引用 (DeclRefExpr)
      * - 结构体字段访问 (MemberExpr)
      * - 数组下标访问 (ArraySubscriptExpr)
      * - 一元操作符 (UnaryOperator)
      */
     inline std::string getVarStringFromExpr(const clang::Expr* E) {
         if (!E) {
             return "";
         }
         E = E->IgnoreParenImpCasts();
         if (const auto* parenExpr = dyn_cast<ParenExpr>(E)) {
             return getVarStringFromExpr(parenExpr->getSubExpr());
         }
         const Expr* IE = E->IgnoreCasts();
 
         if (const auto* DRE = dyn_cast<DeclRefExpr>(IE)) {
             return DRE->getDecl()->getNameAsString();
         }
         else if (const auto* ME = dyn_cast<MemberExpr>(IE)) {
             const Expr* Base = ME->getBase();
             const ValueDecl* Member = ME->getMemberDecl();
             if (Base && Member) {
                 std::string baseStr = getVarStringFromExpr(Base);
                 if (!baseStr.empty()) {
                     return baseStr + (ME->isArrow() ? "->" : ".") +
                         Member->getNameAsString();
                 }
             }
         }
         else if (const auto* AE = dyn_cast<ArraySubscriptExpr>(IE)) {
             const Expr* Base = AE->getBase();
             if (Base) {
                 std::string baseStr = getVarStringFromExpr(Base);
                 if (!baseStr.empty()) {
                     return baseStr;
                 }
             }
         }
         else if (const auto* UO = dyn_cast<UnaryOperator>(IE)) {
             if (UO->getOpcode() == UO_Deref) {
                 return "*" + getVarStringFromExpr(UO->getSubExpr());
             }
             else if (UO->getOpcode() == UO_AddrOf) {
                 return "&" + getVarStringFromExpr(UO->getSubExpr());
             }
         }
         // binaryOperator
         else if (const auto* BO = dyn_cast<BinaryOperator>(IE)) {
             if (BO->isAssignmentOp()) {
                 return getVarStringFromExpr(BO->getLHS());
             }
         }
 
         return "";
     }
 
     /**
      * @brief 检查一个表达式是否是赋值操作的直接左操作数。
      * @details
      *   该函数通过查询 AST 的父节点来确定表达式 `S` 的上下文。
      *   它能正确处理简单的赋值 (`=`) 以及复合赋值 (`+=`, `-=` 等)。
      *
      * @param S 要检查的表达式 (Stmt)。
      * @return 如果 S 是赋值操作的左手边，则返回 true；否则返回 false。
      */
     bool isLHSOfAssignment(const clang::Stmt* S) {
         // 使用 getParent() 获取父节点，这个函数内部使用 ParentMapContext
         const Stmt* Parent = FunctionParentMap->getParent(S);
         if (!Parent) {
             return false;
         }
 
         // 向上遍历，跳过所有的 cast 操作，找到第一个非 cast 的父节点
         while (Parent && (isa<ImplicitCastExpr>(Parent) || isa<CStyleCastExpr>(Parent) || isa<ParenExpr>(Parent))) {
             Parent = FunctionParentMap->getParent(Parent);
         }
 
         if (!Parent) {
             return false;
         }
 
         // 检查父节点是否是一个二元操作符
         if (const auto* BO = dyn_cast<BinaryOperator>(Parent)) {
             // 检查这个二元操作符是否是赋值类型的
             if (BO->isAssignmentOp()) {
                 // 最后，检查 S 是否确实是这个赋值操作的左操作数 (LHS)
                 // 使用 IgnoreParenImpCasts 来确保比较的健壮性
                 if (BO->getLHS()->IgnoreParenImpCasts() == S) {
                     return true;
                 }
             }
         }
 
         return false;
     }
 
     // ============================================================================
     // 函数参数映射工具
     // ============================================================================
 
     /**
      * @brief (需要实现) 辅助函数：将 AST 表达式映射到函数的形式参数名。
      * @details
      *   这是此方案的核心挑战。它需要能够识别出表达式 `E` 最终源自哪个函数参数。
      *   例如，如果函数是 `void func(Node* p)`, 那么对于表达式 `p->next`，
      *   此函数应该返回 "arg0->next"。
      *
      * @param E The expression to map.
      * @param L The lattice, which may contain alias information.
      * @return The string representation of the formal parameter (e.g., "arg0",
      * "arg1->field"), or an empty string if it's not a parameter.
      */
     std::string mapExprToFormalParam(const Expr* E) {
         // 这是一个简化的实现，实际需要更复杂的逻辑。
         E = E->IgnoreParenImpCasts();
 
         // 1. 如果表达式直接就是对一个参数的引用
         if (const auto* DRE = dyn_cast<DeclRefExpr>(E)) {
             if (const auto* PD = dyn_cast<ParmVarDecl>(DRE->getDecl())) {
                 // 找到了一个参数声明！返回 "arg" + 它的索引。
                 return "arg" + std::to_string(PD->getFunctionScopeIndex());
             }
         }
 
         // 2. 如果是成员访问，如 `p->field`
         if (const auto* ME = dyn_cast<MemberExpr>(E)) {
             // 递归地映射基础部分 `p`
             std::string baseParam = mapExprToFormalParam(ME->getBase());
             if (!baseParam.empty()) {
                 // 拼接字段名
                 std::string fieldName = ME->getMemberDecl()->getNameAsString();
                 return baseParam + (ME->isArrow() ? "->" : ".") + fieldName;
             }
         }
 
         // 3. (高级) 处理别名。如果 `q = p`，而 `p` 是 `arg0`，那么对 `q` 的解引用
         //    也应该被认为是 对 `arg0` 的要求。
         //    std::string varName = getVarStringFromExpr(E);
         //    std::string rootAlias = L.findRootAlias(varName); // Lattice
         //    需要支持别名分析
         //    ... 然后再对 rootAlias 进行映射 ...
 
         return ""; // 如果无法映射，返回空
     }
 
     /**
      * @brief 解析effect中的键，并将其映射到实际变量名
      *
      * 这个函数处理三种情况：
      * 1. 直接参数: "arg0" -> "p"
      * 2. 指针解引用/字段访问: "arg0->field" -> "p->field"
      * 3. 点号字段访问: "arg0.field" -> "p.field"
      * 4. *arg0 -> *p
      */
     std::string
         resolveActualName(const std::string& effectKey,
             const std::map<std::string, std::string>& formal2actual) {
         if (effectKey.empty()) {
             return "";
         }
 
         // 处理可选的前缀解引用，例如 "*arg0" 或 "*arg0->field"
         std::string key = effectKey;
         std::string derefPrefix = "";
         if (!key.empty() && key.front() == '*') {
             derefPrefix = "*";
             key.erase(0, 1);
             if (key.empty()) {
                 return "";
             }
         }
 
         // 查找第一个分隔符：优先取最靠前的 "->" 或 "."
         size_t arrowPos = key.find("->");
         size_t dotPos = key.find('.');
         size_t separatorPos = std::string::npos;
         if (arrowPos == std::string::npos && dotPos == std::string::npos) {
             separatorPos = std::string::npos;
         }
         else if (arrowPos == std::string::npos) {
             separatorPos = dotPos;
         }
         else if (dotPos == std::string::npos) {
             separatorPos = arrowPos;
         }
         else {
             separatorPos = std::min(arrowPos, dotPos);
         }
 
         std::string formalParam;
         std::string fieldPart;
         if (separatorPos != std::string::npos) {
             formalParam = key.substr(0, separatorPos);
             fieldPart = key.substr(separatorPos); // "->field" 或 ".field"
         }
         else {
             formalParam = key;
         }
 
         auto it = formal2actual.find(formalParam);
         if (it == formal2actual.end()) {
             return "";
         }
 
         std::string res = derefPrefix + it->second + fieldPart;
         if (res.size() > 2 && res[0] == '*' && res[1] == '&') {
             return res.substr(2);
         }
         return res;
     }
 
     // ============================================================================
     // 函数摘要管理工具
     // ============================================================================
 
     /**
      * @brief 向FunctionSummary添加一个requires断言
      *
      * 该函数会处理重复，确保同一个要求只被添加一次
      */
     void addRequirement(FunctionSummary& summary,
         const std::string& key,
         const std::string& dimension,
         const std::string& state) {
         // 检查这个要求是否已经存在，以避免重复
         Assertion new_req = { dimension, state };
 
         auto& assertions_vec = summary.requires[key].assertions;
 
         bool found = false;
         for (const auto& existing_req : assertions_vec) {
             if (existing_req.dimension == dimension && existing_req.state == state) {
                 found = true;
                 break;
             }
         }
 
         if (!found) {
             assertions_vec.push_back(new_req);
         }
     }
 
     /**
      * @brief 创建一个AssertionBlock的辅助函数，用于封装状态
      */
      // AssertionBlock createAssertionBlockForState(const std::map<std::string, PointerValueState>& PointerValueStateMapping,
      //     const std::map<std::string, MemoryValueState>& MemoryValueStateMapping,
      //     const std::map<std::string, AllocationType>& PointerAllocationTypeMapping,
      //     const std::string& varName);
 
      // ============================================================================
      // 状态应用工具
      // ============================================================================
 
      /**
       * @brief 将断言状态应用到最终计算出的变量名上
       *
       * 这是一个核心的辅助函数，它根据baseVarName和scope构造出
       * 最终要更新状态的变量全名（如p, *p, p->field），
       * 然后调用相应的状态设置方法。
       */
       // void applyStateToVariable(const std::string& baseVarName,
       //     const std::string& scope,
       //     FunctionContextLattice& L, const AssertionBlock& assertionsToApply);
 
       /**
        * @brief 将函数调用的摘要效果应用到调用点的具体变量上
        *
        * 该函数处理函数摘要（以ResultBlock列表形式提供）对单个变量(varName)的影响。
        */
        // void applySummaryToVariable(const std::vector<ResultBlock>& resultBlocks,
        //     const std::string& varName,
        //     std::map<std::string, PointerValueState>& PointerValueStateMapping,
        //     std::map<std::string, MemoryValueState>& MemoryValueStateMapping,
        //     std::map<std::string, AllocationType>& PointerAllocationTypeMapping);
 
        // ============================================================================
        // 文件操作工具
        // ============================================================================
 
        /**
         * @brief 将新数据追加到JSON文件中
         */
     void append_to_json_file(const nlohmann::json& new_data_to_append,
         const std::string& filename) {
         std::string temp_filename = filename + ".tmp";
         json existing_data_array = json::array();
 
         // 读取原有内容
         std::ifstream inFile(filename, std::ios::binary);
         if (inFile.good()) {
             std::stringstream buffer;
             buffer << inFile.rdbuf();
             std::string content = buffer.str();
             if (!content.empty()) {
                 json temp_json = json::parse(content, nullptr, false);
                 if (temp_json.is_array()) {
                     existing_data_array = temp_json;
                 }
                 else if (!temp_json.is_null() && !temp_json.empty()) {
                     llvm::errs() << "Warning: Existing content in '" << filename
                         << "' was not a JSON array. Overwriting with new array.\n";
                 }
             }
             inFile.close();
         }
 
         // 追加新数据
         if (new_data_to_append.is_array()) {
             for (const auto& item : new_data_to_append) {
                 existing_data_array.push_back(item);
             }
         }
         else if (!new_data_to_append.is_null()) {
             existing_data_array.push_back(new_data_to_append);
         }
 
         // 写入到临时文件，再原子替换
         std::ofstream outFile(temp_filename, std::ios::trunc);
         if (outFile.is_open()) {
             outFile << existing_data_array.dump(2);
             outFile.close();
 
             if (std::rename(temp_filename.c_str(), filename.c_str()) != 0) {
                 llvm::errs() << "Error: Failed to rename temporary file to '" << filename
                     << "'.\n";
                 std::remove(temp_filename.c_str());
             }
         }
         else {
             llvm::errs() << "Error: Failed to open temporary file '" << temp_filename
                 << "' for writing.\n";
         }
     }
 
     /**
      * @brief 从文件构建JSON数据库
      */
     nlohmann::json buildJsonDbFromFile(std::string filename) {
         std::ifstream InFile(filename);
         if (!InFile.is_open()) {
             llvm::errs() << "Failed to open file: " << filename << "\n";
             return nullptr;
         }
 
         nlohmann::json JsonDB = nlohmann::json::parse(InFile, nullptr, false);
         if (JsonDB.is_discarded()) {
             llvm::errs() << "Failed to parse JSON file: " << filename << "\n";
             return nullptr;
         }
         return JsonDB;
     }
 
     // ============================================================================
     // 错误报告工具
     // ============================================================================
 
     /**
      * @brief 报告bug的辅助函数
      *
      * 我们应该将结果转储到一个文件中，以便于审查这些信息。
      * 必须记录以下信息：
      * - file
      * - function
      * - line
      * - expr
      */
     void reportBug(const std::string& message,
         const std::string& file = "",
         const std::string& function = "",
         unsigned line = 0,
         const std::string& expr = "");
 
     // ============================================================================
     // 函数名构建工具
     // ============================================================================
 
     /**
      * @brief 构建函数的限定名
      *
      * 格式：<file>::<line>::<function>
      */
     std::string buildQualifiedName(const clang::FunctionDecl* FD) {
         if (!FD) {
             return "";
         }
 
         std::string func_name = FD->getNameAsString();
 
         clang::SourceLocation Loc = FD->getLocation();
 
         std::string file_path = "";
         unsigned int line_number = 0;
 
         if (Loc.isValid()) {
             clang::PresumedLoc PLoc = SM->getPresumedLoc(Loc);
             if (PLoc.isValid()) {
                 llvm::StringRef original_path = SM->getFilename(Loc);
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
 
         std::string qualified_name =
             file_path + "::" + std::to_string(line_number) + "::" + func_name;
 
         return qualified_name;
     }
 
     // ============================================================================
     // 后处理工具
     // ============================================================================
 
       /**
    * 合并指针状态，参考 joinPointerState 的逻辑
    * 遵循拓扑序：UNDEFINED -> UNCHECKED -> POINTER_UNINIT -> NULL_PTR/DANGLING -> VALID
    */
     std::string mergePointerStates(const std::string& state1, const std::string& state2) {
         // 将字符串转换为枚举类型
         PointerValueState ps1 = StringToPointerValueState(state1);
         PointerValueState ps2 = StringToPointerValueState(state2);
 
         // 使用现有的 joinPointerState 逻辑
         PointerValueState mergedState = FunctionContextLattice::bottom().joinPointerState(ps1, ps2);
 
         // 转换回字符串
         return pointerStateToString(mergedState);
     }
 
     /**
      * 合并内存状态，参考 joinMemoryState 的逻辑
      * 遵循拓扑序：UNDEFINED -> UNINIT -> INIT
      */
     std::string mergeMemoryStates(const std::string& state1, const std::string& state2) {
         // 将字符串转换为枚举类型
         MemoryValueState ms1 = StringToMemoryValueState(state1);
         MemoryValueState ms2 = StringToMemoryValueState(state2);
 
         // 使用现有的 joinMemoryState 逻辑
         MemoryValueState mergedState = FunctionContextLattice::bottom().joinMemoryState(ms1, ms2);
 
         // 转换回字符串
         return memoryStateToString(mergedState);
     }
 
     /**
        * 根据拓扑序合并两个状态
        * 遵循状态转换的层次结构，使用底层的枚举类型
        */
     std::string mergeStatesByTopology(const std::string& state1,
         const std::string& state2,
         const std::string& dimension) {
         // 如果两个状态相同，直接返回
         if (state1 == state2) {
             return state1;
         }
         // 根据维度选择不同的拓扑序
         if (dimension == "PointerStatus") {
             return mergePointerStates(state1, state2);
         }
         else if (dimension == "MemoryStatus") {
             return mergeMemoryStates(state1, state2);
         }
         return "UNDEFINED";
     }
 
     /**
      * @brief 对生成的FunctionSummary进行后处理，并导出到文件
      *
      * 该函数执行三个主要任务：
      * 1. (校验) 检查requires块中是否存在不应出现的"Unchecked"状态
      * 2. (合并与校验) 使用二重循环合并results块中具有相同Condition的条目，
      *    并检查effect之间是否存在状态冲突
      * 3. (导出) 如果摘要有效，则将其序列化为JSON并追加到指定文件中
      */
     void postProcessFunctionSummary(
         FunctionSummary& fs, const std::string& filename) {
 
         // Heuristic rule for EQ NULL
         std::vector<bool> to_be_removed(fs.results.size(), false);
         for (size_t i = 0; i < fs.results.size(); ++i) {
             if (to_be_removed[i]) continue;
             for (size_t j = i + 1; j < fs.results.size(); ++j) {
                 if (to_be_removed[j]) continue;
 
                 auto& rb1 = fs.results[i];
                 auto& rb2 = fs.results[j];
 
                 bool rb1_is_eq_null = (rb1.condition.op == "EQ" && rb1.condition.value == "NULL");
                 bool rb2_is_eq_null = (rb2.condition.op == "EQ" && rb2.condition.value == "NULL");
 
                 if (rb1_is_eq_null && rb2_is_eq_null) {
                     auto it1 = rb1.effect.find(ReturnSentinel);
                     auto it2 = rb2.effect.find(ReturnSentinel);
 
                     if (it1 != rb1.effect.end() && it2 != rb2.effect.end()) {
                         const auto& assertions1 = it1->second.assertions;
                         const auto& assertions2 = it2->second.assertions;
 
                         bool rb1_is_null = false, rb1_has_heap = false;
                         for (const auto& a : assertions1) {
                             if (a.dimension == "PointerStatus" && a.state == "NULL") rb1_is_null = true;
                             if (a.dimension == "AllocationType" && a.state == "HEAP") rb1_has_heap = true;
                         }
 
                         bool rb2_is_null = false, rb2_has_heap = false;
                         for (const auto& a : assertions2) {
                             if (a.dimension == "PointerStatus" && a.state == "NULL") rb2_is_null = true;
                             if (a.dimension == "AllocationType" && a.state == "HEAP") rb2_has_heap = true;
                         }
 
                         if (rb1_is_null && !rb1_has_heap && rb2_is_null && rb2_has_heap) {
                             to_be_removed[i] = true;
                             break;
                         }
 
                         if (rb2_is_null && !rb2_has_heap && rb1_is_null && rb1_has_heap) {
                             to_be_removed[j] = true;
                         }
                     }
                 }
             }
         }
 
         if (std::any_of(to_be_removed.begin(), to_be_removed.end(), [](bool v) { return v; })) {
             std::vector<ResultBlock> new_results;
             for (size_t i = 0; i < fs.results.size(); ++i) {
                 if (!to_be_removed[i]) {
                     new_results.push_back(fs.results[i]);
                 }
             }
             fs.results = new_results;
         }
 
         // ========================================================================
         // 1. Initial Cleanup: Remove MemoryStatus and UNDEFINED states
         // This simplifies subsequent logic by normalizing all requires and results first.
         // We remove MemoryStatus as requested and UNDEFINED states as they carry no information.
         // ========================================================================
         {
             // Clean requires
             std::map<std::string, AssertionBlock> cleanedRequires;
             for (const auto& kv : fs.requires) {
                 AssertionBlock clean;
                 for (const auto& a : kv.second.assertions) {
                     if (a.state == "UNDEFINED" || a.dimension == "MemoryStatus") continue;
                     clean.assertions.push_back(a);
                 }
                 if (!clean.assertions.empty()) cleanedRequires.emplace(kv.first, std::move(clean));
             }
             fs.requires = std::move(cleanedRequires);
 
             // Clean results
             for (auto& rb : fs.results) {
                 std::map<std::string, AssertionBlock> cleanedEffect;
                 for (const auto& kv : rb.effect) {
                     AssertionBlock clean;
                     for (const auto& a : kv.second.assertions) {
                         if (a.state == "UNDEFINED" || a.dimension == "MemoryStatus") continue;
                         clean.assertions.push_back(a);
                     }
                     if (!clean.assertions.empty()) cleanedEffect.emplace(kv.first, std::move(clean));
                 }
                 rb.effect = std::move(cleanedEffect);
             }
         }
 
         auto equalsIgnoreCase = [](const std::string& a, const std::string& b) {
             if (a.size() != b.size()) return false;
             for (size_t i = 0; i < a.size(); ++i) {
                 if (std::tolower(a[i]) != std::tolower(b[i])) return false;
             }
             return true;
             };
 
         // ========================================================================
         // 2. Remove Pass-by-Value Parameter Effects (New Logic)
         // Effects on pointer parameters themselves (e.g., `arg0`) are local to the
         // function and not visible to the caller. We remove them if they only change
         // the pointer to NULL or VALID. Effects on what pointers point to
         // (e.g., `*arg0`, `arg0->field`) are preserved.
         // ========================================================================
         bool hasRetValUncheck = false;
         for (auto& rb : fs.results) {
             for (auto it = rb.effect.begin(); it != rb.effect.end(); ) {
                 const std::string& key = it->first;
                 bool isParamByValue = (key.rfind("arg", 0) == 0 && key.find_first_not_of("0123456789", 3) == std::string::npos);
 
                 if (isParamByValue) {
                     const auto& assertions = it->second.assertions;
                     bool shouldRemove = false;
                     for (const auto& assertion : assertions) {
                         if (equalsIgnoreCase(assertion.dimension, "PointerStatus") &&
                             (equalsIgnoreCase(assertion.state, "NULL") || equalsIgnoreCase(assertion.state, "VALID")
                                 || equalsIgnoreCase(assertion.state, "UNCHECKED"))) {
                             shouldRemove = true;
                             break;
                         }
                     }
                     if (shouldRemove) {
                         it = rb.effect.erase(it);
                         continue;
                     }
                 }
 
                 if (key.rfind("retVal", 0) == 0) {
                     auto& assertions = it->second.assertions;
                     for (auto& assertion : assertions) {
                         if (equalsIgnoreCase(assertion.dimension, "PointerStatus") &&
                             equalsIgnoreCase(assertion.state, "UNCHECKED")) {
                             hasRetValUncheck = true;
                             assertion.state = "VALID";
                         }
                     }
                 }
                 ++it;
             }
         }
 
         // 如果 hasRetValUncheck 为 true，则需要添加 retVal 的 effect
         if (hasRetValUncheck) {
             // 检查是否有 EQ NULL 的 effect，没有则添加
             bool hasEqNull = false;
             for (auto& rb : fs.results) {
                 if (rb.condition.op == "EQ" && rb.condition.value == "NULL") {
                     hasEqNull = true;
                 }
             }
             if (!hasEqNull) {
                 // 构造一个 rb
                 ResultBlock rb;
                 rb.condition.op = "EQ";
                 rb.condition.value = "NULL";
                 AssertionBlock ab;
                 ab.assertions.push_back({ "PointerStatus", "NULL" });
                 rb.effect[ReturnSentinel] = ab;
                 fs.results.push_back(rb);
             }
         }
 
 
         // ========================================================================
         // 3. Add Effects Implied by Conditions on Return Value (New Logic)
         // If a condition specifies the return value state (e.g., `retVal == NULL`),
         // but there's no explicit effect for `retVal`, we add one to make the
         // summary complete.
         // ========================================================================
         for (auto& rb : fs.results) {
             if (rb.effect.find(ReturnSentinel) == rb.effect.end()) {
                 if (equalsIgnoreCase(rb.condition.op, "EQ") && equalsIgnoreCase(rb.condition.value, "NULL")) {
                     AssertionBlock ab;
                     ab.assertions.push_back({ "PointerStatus", "NULL" });
                     rb.effect[ReturnSentinel] = ab;
                 }
                 else if (equalsIgnoreCase(rb.condition.op, "NEQ") && equalsIgnoreCase(rb.condition.value, "NULL")) {
                     AssertionBlock ab;
                     ab.assertions.push_back({ "PointerStatus", "VALID" });
                     rb.effect[ReturnSentinel] = ab;
                 }
             }
         }
 
         // ========================================================================
         // 4. Deduplicate Identical ResultBlocks
         // Merges result blocks that have the same condition and (normalized) effects.
         // This reduces summary size and redundancy.
         // ========================================================================
         llvm::outs() << "\n=== Merging ResultBlocks for function: " << fs.name << " ===\n";
         size_t originalSize = fs.results.size();
         llvm::outs() << "Original number of ResultBlocks: " << originalSize << "\n";
 
         std::vector<ResultBlock> mergedResults;
         std::vector<bool> processed(fs.results.size(), false);
 
         auto normalizeBlockForDeduplication = [](const ResultBlock& rb) {
             std::map<std::string, std::vector<std::pair<std::string, std::string>>> view;
             for (const auto& kv : rb.effect) {
                 std::vector<std::pair<std::string, std::string>> items;
                 for (const auto& a : kv.second.assertions) {
                     items.emplace_back(a.dimension, a.state);
                 }
                 std::sort(items.begin(), items.end());
                 if (!items.empty()) view[kv.first] = std::move(items);
             }
             return view;
             };
 
         for (size_t i = 0; i < fs.results.size(); ++i) {
             if (processed[i]) continue;
 
             ResultBlock baseBlock = fs.results[i];
             processed[i] = true;
             const auto baseView = normalizeBlockForDeduplication(baseBlock);
             int dedupCount = 0;
 
             for (size_t j = i + 1; j < fs.results.size(); ++j) {
                 if (processed[j]) continue;
 
                 const ResultBlock& other = fs.results[j];
                 if (other.condition.op == baseBlock.condition.op &&
                     other.condition.value == baseBlock.condition.value) {
                     if (normalizeBlockForDeduplication(other) == baseView) {
                         processed[j] = true;
                         dedupCount++;
                     }
                 }
             }
             if (dedupCount > 0) {
                 llvm::outs() << "  Deduplicated " << dedupCount << " blocks identical to block " << i << "\n";
             }
             mergedResults.push_back(baseBlock);
         }
         fs.results = mergedResults;
 
 
         // ========================================================================
         // 5. Heuristic: Infer Conditions from Effects
         // For functions that return different states based on pointer arguments
         // (e.g., returns NULL if arg is bad), this infers the condition from
         // paired NULL/VALID effects on the same pointer across different result blocks.
         // ========================================================================
         if (fs.results.size() > 1) {
             struct PerKeyInfo { int nullIdx = -1; std::vector<int> validIdxs; };
             std::map<std::string, PerKeyInfo> keyInfo;
             auto isArgKey = [](const std::string& key) {
                 if (key.empty() || key[0] != '*') return false;
                 std::string base = key.substr(1);
                 size_t pos;
                 if ((pos = base.find("->")) != std::string::npos) base = base.substr(0, pos);
                 else if ((pos = base.find('.')) != std::string::npos) base = base.substr(0, pos);
                 return base.rfind("arg", 0) == 0;
                 };
             for (int i = 0; i < (int)fs.results.size(); ++i) {
                 const auto& rb = fs.results[i];
                 for (const auto& kv : rb.effect) {
                     const std::string& key = kv.first;
                     if (!isArgKey(key)) continue;
                     bool hasNull = false, hasValid = false;
                     for (const auto& a : kv.second.assertions) {
                         if (equalsIgnoreCase(a.dimension, "PointerStatus")) {
                             if (equalsIgnoreCase(a.state, "NULL")) hasNull = true;
                             if (equalsIgnoreCase(a.state, "VALID")) hasValid = true;
                         }
                     }
                     if (hasNull) keyInfo[key].nullIdx = i;
                     if (hasValid) keyInfo[key].validIdxs.push_back(i);
                 }
             }
             for (auto& p : keyInfo) {
                 const std::string& k = p.first;
                 int nullIdx = p.second.nullIdx;
                 const auto& vids = p.second.validIdxs;
                 if (nullIdx >= 0 && !vids.empty()) {
                     auto setIfEmptyOrAlways = [&](ResultBlock& rb, const std::string& val) {
                         bool condEmpty = (rb.condition.op.empty() && rb.condition.value.empty());
                         bool condAlways = equalsIgnoreCase(rb.condition.op, "ALWAYS_TRUE");
                         if (condEmpty || condAlways) {
                             rb.condition.op = k;
                             rb.condition.value = val;
                         }
                         };
                     setIfEmptyOrAlways(fs.results[nullIdx], "NULL");
                     for (int vidx : vids) setIfEmptyOrAlways(fs.results[vidx], "VALID");
                 }
             }
         }
 
         // ========================================================================
         // 6. Merge Empty-Effect Blocks
         // If multiple conditional branches exist that produce no state changes (empty
         // effect), they are merged into a single `ALWAYS_TRUE` block, as the
         // specific conditions are not relevant to the function's side effects.
         // ========================================================================
         {
             std::vector<size_t> emptyEffectWithConditionIdx;
             for (size_t i = 0; i < fs.results.size(); ++i) {
                 const auto& rb = fs.results[i];
                 bool condIsMeaningful = !rb.condition.op.empty() && !equalsIgnoreCase(rb.condition.op, "ALWAYS_TRUE");
                 if (rb.effect.empty() && !condIsMeaningful) {
                     emptyEffectWithConditionIdx.push_back(i);
                 }
             }
             if (emptyEffectWithConditionIdx.size() >= 2) {
                 std::vector<ResultBlock> newResults;
                 newResults.reserve(fs.results.size() - emptyEffectWithConditionIdx.size() + 1);
                 size_t firstId = fs.results[emptyEffectWithConditionIdx.front()].id;
                 llvm::DenseSet<size_t> removeSet(emptyEffectWithConditionIdx.begin(), emptyEffectWithConditionIdx.end());
 
                 for (size_t i = 0; i < fs.results.size(); ++i) {
                     if (!removeSet.count(i)) newResults.push_back(fs.results[i]);
                 }
                 ResultBlock merged;
                 merged.id = firstId;
                 merged.condition.op = "ALWAYS_TRUE";
                 newResults.push_back(std::move(merged));
                 fs.results = std::move(newResults);
             }
         }
 
         // ========================================================================
         // 7. Heuristic Filtering of Trivial Summaries
         // If a function has multiple exit paths but none of them have meaningful
         // conditions (all are ALWAYS_TRUE), we assume the summary is not useful
         // for distinguishing paths and clear the results. Single ALWAYS_TRUE
         // results for simple functions are preserved.
         // ========================================================================
 
         // 如果存在一个 ResultBlock 是另一个的「子集」，则移除子集：
         // - 条件相同（op 与 value 一致，忽略大小写）
         // - effect 中，每个 key 及其 (dimension, state) 都包含在另一个里
         if (fs.results.size() > 1) {
             std::vector<ResultBlock> newResults;
             for (const auto& rb : fs.results) {
                 if (equalsIgnoreCase(rb.condition.op, "ALWAYS_TRUE") && rb.effect.empty()) {
                     continue;
                 }
                 newResults.push_back(rb);
             }
             fs.results = newResults;
         }
 
         // if (fs.results.size() > 1) {
         //     // 判断 effect1 是否是 effect2 的子集
         //     auto isEffectSubset = [](const std::map<std::string, AssertionBlock>& effect1,
         //                              const std::map<std::string, AssertionBlock>& effect2) -> bool {
         //         // 如果 effect1 拥有更多 key，则不可能是子集
         //         if (effect1.size() > effect2.size()) {
         //             return false;
         //         }
 
         //         for (const auto& kv1 : effect1) {
         //             const std::string& key1 = kv1.first;
         //             auto it2 = effect2.find(key1);
         //             if (it2 == effect2.end()) {
         //                 return false;
         //             }
 
         //             const auto& assertions1 = kv1.second.assertions;
         //             const auto& assertions2 = it2->second.assertions;
 
         //             // 将 effect2[key1] 的断言放入集合，方便查找
         //             std::set<std::pair<std::string, std::string>> set2;
         //             for (const auto& a2 : assertions2) {
         //                 std::string dim = a2.dimension;
         //                 std::string state = a2.state;
         //                 std::transform(dim.begin(), dim.end(), dim.begin(), ::tolower);
         //                 std::transform(state.begin(), state.end(), state.begin(), ::tolower);
         //                 set2.emplace(dim, state);
         //             }
 
         //             // effect1[key1] 中的每个断言都必须在 set2 中
         //             for (const auto& a1 : assertions1) {
         //                 std::string dim = a1.dimension;
         //                 std::string state = a1.state;
         //                 std::transform(dim.begin(), dim.end(), dim.begin(), ::tolower);
         //                 std::transform(state.begin(), state.end(), state.begin(), ::tolower);
         //                 if (set2.find({dim, state}) == set2.end()) {
         //                     return false;
         //                 }
         //             }
         //         }
         //         return true;
         //     };
 
         //     auto conditionsEqual =
         //         [&equalsIgnoreCase](const Condition& c1, const Condition& c2) -> bool {
         //             return equalsIgnoreCase(c1.op, c2.op) &&
         //                    equalsIgnoreCase(c1.value, c2.value);
         //         };
 
         //     std::vector<bool> toRemove(fs.results.size(), false);
 
         //     // 成对比较，标记「子集」ResultBlock
         //     for (size_t i = 0; i < fs.results.size(); ++i) {
         //         if (toRemove[i]) continue;
         //         for (size_t j = i + 1; j < fs.results.size(); ++j) {
         //             if (toRemove[j]) continue;
 
         //             const auto& rb1 = fs.results[i];
         //             const auto& rb2 = fs.results[j];
 
         //             // 条件不同直接跳过
         //             if (!conditionsEqual(rb1.condition, rb2.condition)) {
         //                 continue;
         //             }
 
         //             // rb1 是 rb2 的子集 → 删 rb1
         //             if (isEffectSubset(rb1.effect, rb2.effect)) {
         //                 toRemove[i] = true;
         //                 break; // i 已被标记，可退出内层循环
         //             }
         //             // rb2 是 rb1 的子集 → 删 rb2
         //             if (isEffectSubset(rb2.effect, rb1.effect)) {
         //                 toRemove[j] = true;
         //             }
         //         }
         //     }
 
         //     if (std::any_of(toRemove.begin(), toRemove.end(), [](bool v) { return v; })) {
         //         std::vector<ResultBlock> newResults;
         //         newResults.reserve(fs.results.size());
         //         for (size_t i = 0; i < fs.results.size(); ++i) {
         //             if (!toRemove[i]) {
         //                 newResults.push_back(fs.results[i]);
         //             }
         //         }
         //         fs.results = std::move(newResults);
         //     }
         // }
 
 
         // ========================================================================
         // 8. Final Export to JSON
         // The processed, cleaned, and merged summary is written to the output file.
         // ========================================================================
         llvm::outs() << "After all processing: " << fs.results.size() << " ResultBlocks remain\n";
         if (fs.results.size() < originalSize) {
             llvm::outs() << "Successfully reduced from " << originalSize
                 << " to " << fs.results.size() << " blocks.\n";
         }
         llvm::outs() << "=== Post-processing Complete ===\n\n";
 
         fs.prettyPrint(llvm::outs());
         llvm::outs() << "Summary for function '" << fs.name << "' is valid. Appending to file '" << filename << "'.\n";
         append_to_json_file(fs.toJson(), filename);
     }
 
     // ============================================================================
     // JSON对象构建工具
     // ============================================================================
 
     /**
      * @brief 从JSON对象构建Assertion对象
      *
      * 这个函数是顶层的from_json函数，用于将JSON对象转换为Assertion对象。
      * 它处理了Assertion对象的两个主要字段：dimension和state。
      * 如果JSON对象中缺少这些字段，函数会报告错误并退出。
      *
      * @param j 包含Assertion数据的JSON对象
      */
     void from_json(const nlohmann::json& j, Assertion& a) {
         // llvm::outs() << "  Parsing Assertion...\n";
         if (j.contains("dimension")) {
             j.at("dimension").get_to(a.dimension);
         }
         else {
             llvm::errs() << "ERROR: Assertion object is missing 'dimension' key.\n";
         }
 
         if (j.contains("state")) {
             j.at("state").get_to(a.state);
         }
         else {
             llvm::errs() << "ERROR: Assertion object is missing 'state' key.\n";
         }
     }
 
     /**
      * @brief 从JSON对象构建AssertionBlock对象
      *
      * 这个函数是顶层的from_json函数，用于将JSON对象转换为AssertionBlock对象。
      * 它处理了AssertionBlock对象的一个主要字段：assertions。
      * 如果JSON对象中缺少这个字段，函数会报告错误并退出。
      *
      * @param j 包含AssertionBlock数据的JSON对象
      */
     void from_json(const nlohmann::json& j, AssertionBlock& ab) {
         // llvm::outs() << "  Parsing AssertionBlock...\n";
         if (j.contains("assertions")) {
             j.at("assertions").get_to(ab.assertions);
         }
         else {
             llvm::errs()
                 << "ERROR: AssertionBlock object is missing 'assertions' key.\n";
         }
     }
 
     /**
      * @brief 从JSON对象构建Condition对象
      *
      * 这个函数是顶层的from_json函数，用于将JSON对象转换为Condition对象。
      * 它处理了Condition对象的两个主要字段：op和value。
      * 如果JSON对象中缺少这些字段，函数会报告错误并退出。
      *
      * @param j 包含Condition数据的JSON对象
      */
     void from_json(const nlohmann::json& j, Condition& c) {
         // 初始化为默认值
         c.op = "";
         c.value = "";
 
         // 安全地解析 op 字段
         if (j.contains("op")) {
             if (j["op"].is_string()) {
                 j.at("op").get_to(c.op);
             }
             else {
                 llvm::errs() << "WARNING: 'op' is not a string, using empty string\n";
             }
         }
         else {
             llvm::errs() << "WARNING: Condition object is missing 'op' key\n";
         }
 
         // 安全地解析 value 字段
         if (j.contains("value")) {
             if (j["value"].is_string()) {
                 j.at("value").get_to(c.value);
             }
             else if (j["value"].is_null()) {
                 c.value = "";  // null 转为空字符串
             }
             else {
                 llvm::errs() << "WARNING: 'value' is not a string, using empty string\n";
                 c.value = "";
             }
         }
         else {
             // value 字段可选，缺失时使用空字符串
             c.value = "";
         }
     }
 
     /**
      * @brief 从JSON对象构建ResultBlock对象
      *
      * 这个函数是顶层的from_json函数，用于将JSON对象转换为ResultBlock对象。
      * 它处理了ResultBlock对象的三个主要字段：id、condition和effect。
      * 如果JSON对象中缺少这些字段，函数会报告错误并退出。
      *
      * @param j 包含ResultBlock数据的JSON对象
      */
     void from_json(const nlohmann::json& j, ResultBlock& rb) {
         // llvm::outs() << " Parsing ResultBlock...\n";
         if (j.contains("id")) {
             j.at("id").get_to(rb.id);
         }
         else {
             llvm::errs() << "ERROR: ResultBlock object is missing 'id' key.\n";
         }
 
         if (j.contains("condition")) {
             j.at("condition").get_to(rb.condition);
         }
         else {
             llvm::errs() << "ERROR: ResultBlock object is missing 'condition' key.\n";
         }
 
         if (j.contains("effect")) {
             j.at("effect").get_to(rb.effect);
         }
         else {
             llvm::errs() << "ERROR: ResultBlock object is missing 'effect' key.\n";
         }
     }
 
     /**
      * @brief 从JSON对象构建FunctionSummary对象
      *
      * 这个函数是顶层的from_json函数，用于将JSON对象转换为FunctionSummary对象。
      * 它处理了FunctionSummary对象的三个主要字段：name、qualified_name和requires。
      * 如果JSON对象中缺少这些字段，函数会报告错误并退出。
      *
      * @param j 包含FunctionSummary数据的JSON对象
      */
     void from_json(const nlohmann::json& j, FunctionSummary& fs) {
         // llvm::outs() << "Parsing FunctionSummary...\n";
         // llvm::outs() << "Checking for key 'name'...\n";
         if (j.contains("name")) {
             // llvm::outs() << "'name' key found. Parsing...\n";
             j.at("name").get_to(fs.name);
         }
         else {
             llvm::errs() << "ERROR: Top-level JSON object is missing 'name' key.\n";
         }
 
         // llvm::outs() << "Checking for key 'qualified_name'...\n";
         if (j.contains("qualified_name")) {
             // llvm::outs() << "'qualified_name' key found. Parsing...\n";
             j.at("qualified_name").get_to(fs.qualified_name);
         }
         else {
             llvm::errs()
                 << "ERROR: Top-level JSON object is missing 'qualified_name' key.\n";
         }
 
         // llvm::outs() << "Checking for key 'requires'...\n";
         if (j.contains("requires")) {
             // llvm::outs() << "'requires' key found. Parsing...\n";
             j.at("requires").get_to(fs.requires);
         }
         else {
             llvm::errs() << "ERROR: Top-level JSON object is missing 'requires' key.\n";
         }
 
         // llvm::outs() << "Checking for key 'results'...\n";
         if (j.contains("results")) {
             // llvm::outs() << "'results' key found. Parsing...\n";
             j.at("results").get_to(fs.results);
         }
         else {
             llvm::errs() << "ERROR: Top-level JSON object is missing 'results' key.\n";
         }
         // llvm::outs() << "Finished parsing FunctionSummary.\n";
     }
 
 } // namespace absval
 
 #endif // UTILS_H
 