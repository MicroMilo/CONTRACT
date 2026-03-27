/*
 * Analysis.h
 *
 * 核心分析类声明，用于抽象值分析
 */

 #ifndef ANALYSIS_H
 #define ANALYSIS_H
 
 #include "DataStructures.h"
 #include "clang/Analysis/FlowSensitive/DataflowAnalysis.h"
 #include "clang/Analysis/FlowSensitive/DataflowEnvironment.h"
 #include "clang/AST/Stmt.h"
 #include "clang/AST/Decl.h"
 #include "clang/AST/Expr.h"
 #include "llvm/Support/raw_ostream.h"
 #include <map>
 #include <set>
 #include <queue>
 #include <algorithm>
 
 namespace absval {
 
   // ============================================================================
   // 函数模型存储类
   // ============================================================================
 
   class FunctionModelStore {
   public:
     FunctionModelStore() = default;
 
     /**
      * @brief 工厂方法，从代表摘要数组的 JSON 对象加载数据。
      * 这是创建存储库的唯一入口点。
      * @param j 一个 nlohmann::json 对象，必须是一个 JSON 数组。
      * @return 一个填充了数据的 FunctionModelStore 实例。
      */
     static FunctionModelStore loadFromJson(const nlohmann::json& j) {
       if (!j.is_array()) {
         llvm::outs() << "Expected a JSON array of function summaries.\n";
       }
 
       FunctionModelStore store;
       for (const auto& summaryJson : j) {
         FunctionSummary summary = summaryJson.get<FunctionSummary>();
         store.summaries_by_qualified_name_.insert({ summary.qualified_name, summary });
         store.summaries_by_name_just_name_.insert({ summary.name, summary });
       }
       return store;
     }
 
     /**
      * @brief [成员函数] 向现有的 Store 中添加或更新函数摘要。
      * 可以处理单个摘要对象或摘要数组。
      * 如果添加的摘要与已有的摘要（相同的 name 和
      * qualified_name）冲突，新的将覆盖旧的。
      * @param j 一个 nlohmann::json 对象，可以是单个摘要或摘要数组。
      */
     void addSummaries(const nlohmann::json& j) {
       if (j.is_array()) {
         for (const auto& summaryJson : j) {
           parseAndInsert(summaryJson);
         }
       }
       else if (j.is_object()) {
         parseAndInsert(j);
       }
     }
 
     /**
      * @brief 根据函数名和限定名精确查找一个函数摘要。
      * 这是您最主要的查找函数。
      * @param name 函数的短名称（粗略匹配）。
      * @param qualified_name 函数的完全限定名（精确匹配）。
      * @return 如果找到，返回一个指向 const FunctionSummary 的指针；否则返回
      * nullptr。 返回的指针在其宿主 FunctionModelStore 的生命周期内有效。
      */
     const FunctionSummary* findFunction(const std::string& name,
       const std::string& qualified_name) const {
       // equal_range 高效地找到所有键为 `name` 的元素范围
       auto range = summaries_by_qualified_name_.equal_range(qualified_name);
       for (auto it = range.first; it != range.second; ++it) {
         // it->first 是键(name)，it->second 是值(FunctionSummary)
         if (it->second.qualified_name == qualified_name) {
           return &(it->second); // 返回指向找到的摘要的指针
         }
       }
       // 实现：qualified_name 匹配失败后，允许 fallback 到“同名同文件”的条目（即只要文件名和函数名都匹配）
       // 提取待查找 qualified_name 的文件和函数名
       auto extractFileAndFunc = [](const std::string& qualified_name) -> std::pair<std::string, std::string> {
         auto p1 = qualified_name.rfind("::");
         if (p1 == std::string::npos) return { "", "" };
         // 向前查找前一个 "::"
         auto p0 = qualified_name.rfind("::", p1 - 1);
         if (p0 == std::string::npos) return { "", "" };
         std::string file = qualified_name.substr(0, p0);
         std::string func = qualified_name.substr(p1 + 2);
         return { file, func };
       };
       auto [targetFile, targetFunc] = extractFileAndFunc(qualified_name);
 
       range = summaries_by_name_just_name_.equal_range(name);
       // print targetFile and targetFunc
       // llvm::outs() << "targetFile: " << targetFile << "\n";
       // llvm::outs() << "targetFunc: " << targetFunc << "\n";
       for (auto it = range.first; it != range.second; ++it) {
         // llvm::outs() << "it->second.qualified_name: " << it->second.qualified_name << "\n";
         // qualified_name: filename::lineno::func
         auto [file, func] = extractFileAndFunc(it->second.qualified_name);
         if (file == targetFile && func == targetFunc) {
           return &(it->second);
         }
       }
       // print summaries_by_name_just_name_
       // llvm::outs() << "summaries_by_name_just_name_ size: " << summaries_by_name_just_name_.size() << "\n";
       // for (const auto& pair : summaries_by_name_just_name_) {
       //   llvm::outs() << "pair.first: " << pair.first << "\n";
       //   llvm::outs() << "pair.second.qualified_name: " << pair.second.qualified_name << "\n";
       // }
       return nullptr; // 未找到
     }
 
     void print(llvm::raw_ostream& os) const {
       for (const auto& pair : summaries_by_qualified_name_) {
         os << "Function Name: " << pair.first << "\n";
         pair.second.prettyPrint(os);
         os << "------------------------\n";
       }
     }
 
   private:
     /**
      * @brief 私有辅助函数，负责解析单个 JSON 对象并将其插入/更新到 multimap 中。
      * @param summaryJson 包含单个 FunctionSummary 的 JSON 对象。
      */
     void parseAndInsert(const nlohmann::json& summaryJson) {
       FunctionSummary new_summary = summaryJson.get<FunctionSummary>();
 
       // 查找是否已存在具有相同 name 和 qualified_name 的摘要
       auto range = summaries_by_qualified_name_.equal_range(new_summary.qualified_name);
       for (auto it = range.first; it != range.second; ++it) {
         if (it->second.qualified_name == new_summary.qualified_name) {
           // 找到了一个精确匹配的，执行覆盖策略
           summaries_by_qualified_name_.erase(it); // 删除旧的
           break; // 因为 qualified_name 是唯一的，所以可以立即停止搜索
         }
       }
 
       // 插入新的（或已更新的）摘要
       summaries_by_qualified_name_.insert({ new_summary.qualified_name, new_summary });
       summaries_by_name_just_name_.insert({ new_summary.name, new_summary });
     }
 
     std::multimap<std::string, FunctionSummary> summaries_by_qualified_name_;
     std::multimap<std::string, FunctionSummary> summaries_by_name_just_name_;
   };
 
   // --- AnalysisState Interface (No changes needed) ---
   class AnalysisState {
   public:
     enum AnalysisStateKind { ASK_FunctionContextLattice };
 
   private:
     const AnalysisStateKind Kind;
 
   public:
     AnalysisState(AnalysisStateKind K) : Kind(K) {}
     virtual ~AnalysisState() = default;
     AnalysisStateKind getKind() const { return Kind; }
 
     virtual std::unique_ptr<AnalysisState> clone() const = 0;
     virtual void print(llvm::raw_ostream& OS) const = 0;
     virtual bool isEqual(const AnalysisState& other) const = 0;
   };
 
   // Main Lattice ported from AbsValue.cpp
   struct FunctionContextLattice : public AnalysisState {
     std::map<std::string, PointerValueState> BackupPointerValueStateMapping;
     std::map<std::string, PointerValueState> BackupPointerAllocationTypeMapping;
 
     std::map<std::string, PointerValueState> PointerValueStateMapping;
     std::map<std::string, AllocationType> PointerAllocationTypeMapping;
     std::map<std::string, MemoryValueState> MemoryValueStateMapping;
     std::map<std::string, VariableRange> VariableRangeMapping;
     std::map<std::string, std::set<std::string>> AliasGraph;
     bool isPruneBranch = false;
 
     // 路径敏感的参数修改跟踪：记录在当前路径上被显式修改过的参数（基础变量名）
     std::set<std::string> ModifiedParameters;
 
     // 路径敏感的未检查映射：记录每个基础变量对应的未决 summary 结果
     std::map<std::string, UncheckedStateInfo> UncheckedMapping;
 
     FunctionContextLattice() : AnalysisState(ASK_FunctionContextLattice) {}
 
     /**
      * @brief Removes all state information for a given variable.
      * This is used in backward analysis to "kill" requirements on a variable
      * that is being redefined.
      */
     void removeVarState(const std::string& varName) {
       PointerValueStateMapping.erase(varName);
       MemoryValueStateMapping.erase(varName);
       PointerAllocationTypeMapping.erase(varName);
       VariableRangeMapping.erase(varName);
 
       // Also remove this variable from other alias sets
       for (auto& pair : AliasGraph) {
         pair.second.erase(varName);
       }
       // And remove its own alias set
       AliasGraph.erase(varName);
     }
 
     /**
      * @brief Retrieves the current state of a variable as an AssertionBlock.
      */
     AssertionBlock getVarStateAsAssertionBlock(const std::string& varName) const {
       AssertionBlock block;
       // Pointer Status
       auto pointerIt = PointerValueStateMapping.find(varName);
       if (pointerIt != PointerValueStateMapping.end() &&
         pointerIt->second != PointerValueState::UNDEFINED) {
         block.assertions.push_back(
           { "PointerStatus", pointerStateToString(pointerIt->second) });
       }
       // Memory Status
       auto memoryIt = MemoryValueStateMapping.find(varName);
       if (memoryIt != MemoryValueStateMapping.end() &&
         memoryIt->second != MemoryValueState::UNDEFINED) {
         block.assertions.push_back(
           { "MemoryStatus", memoryStateToString(memoryIt->second) });
       }
       // Allocation Type
       auto allocIt = PointerAllocationTypeMapping.find(varName);
       if (allocIt != PointerAllocationTypeMapping.end() &&
         allocIt->second != AllocationType::UNDEFINED) {
         block.assertions.push_back(
           { "AllocationType", allocationTypeToString(allocIt->second) });
       }
       return block;
     }
 
     static bool classof(const AnalysisState* S) {
       return S->getKind() == ASK_FunctionContextLattice;
     }
 
     std::unique_ptr<AnalysisState> clone() const override {
       return std::make_unique<FunctionContextLattice>(*this);
     }
 
     void print(llvm::raw_ostream& OS) const override {
       // print results
       OS << "    - FunctionContextLattice State:\n";
       for (const auto& pair : PointerValueStateMapping) {
         OS << "      - Var: " << pair.first << ", pointer State: "
           << pointerStateToString(pair.second) << "\n";
       }
       for (const auto& pair : MemoryValueStateMapping) {
         OS << "      - Var: " << pair.first << ", memory State: "
           << memoryStateToString(pair.second) << "\n";
       }
       for (const auto& pair : PointerAllocationTypeMapping) {
         OS << "      - Var: " << pair.first << ", Allocation Type: "
           << allocationTypeToString(pair.second) << "\n";
       }
       for (const auto& pair : VariableRangeMapping) {
         OS << "      - Var: " << pair.first << ", Range: " << pair.second.toString() << "\n";
       }
       for (const auto& pair : AliasGraph) {
         OS << "      - Var: " << pair.first << ", Aliases: [ ";
         for (const auto& alias : pair.second) {
           OS << alias << " ";
         }
         OS << "]\n";
       }
 
       // print requirements
 
       OS << "      - ModifiedParameters: [ ";
       for (const auto& param : ModifiedParameters) {
         OS << param << " ";
       }
       OS << "]\n";
       OS << "      - isPruneBranch: " << isPruneBranch << "\n";
       OS << "      - UncheckedMapping size: " << UncheckedMapping.size() << "\n";
     }
 
     bool isEqual(const AnalysisState& other) const override {
       if (const auto* otherLattice =
         llvm::dyn_cast<FunctionContextLattice>(&other)) {
         return PointerValueStateMapping == otherLattice->PointerValueStateMapping &&
           PointerAllocationTypeMapping ==
           otherLattice->PointerAllocationTypeMapping &&
           MemoryValueStateMapping == otherLattice->MemoryValueStateMapping &&
           VariableRangeMapping == otherLattice->VariableRangeMapping &&
           AliasGraph == otherLattice->AliasGraph;
       }
       return false;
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
      * @todo: this is a simplified version of the join operation.
      */
     void join(const FunctionContextLattice& Other) {
       if (isPruneBranch) {
         // copy all the fields from Other to this
         PointerValueStateMapping = Other.PointerValueStateMapping;
         PointerAllocationTypeMapping = Other.PointerAllocationTypeMapping;
         MemoryValueStateMapping = Other.MemoryValueStateMapping;
         VariableRangeMapping = Other.VariableRangeMapping;
         AliasGraph = Other.AliasGraph;
         UncheckedMapping = Other.UncheckedMapping;
         isPruneBranch = false;
         return;
       }
       if (Other.isPruneBranch) {
         return;
       }
 
       // A more sophisticated join logic will be needed here, similar to the original.
       // For now, this is a simplified version.
       for (const auto& pair : Other.PointerValueStateMapping) {
         auto it = PointerValueStateMapping.find(pair.first);
         if (it == PointerValueStateMapping.end()) {
           PointerValueStateMapping[pair.first] = pair.second;
         }
         else {
           it->second = joinPointerState(it->second, pair.second);
         }
       }
 
       // Merge PointerAllocationTypeMapping
       // TODO, if stack vs heap, keep the heap
       for (const auto& pair : Other.PointerAllocationTypeMapping) {
         auto it = PointerAllocationTypeMapping.find(pair.first);
         if (it == PointerAllocationTypeMapping.end()) {
           PointerAllocationTypeMapping[pair.first] = pair.second;
         }
         else {
           if (it->second == AllocationType::STACK && pair.second == AllocationType::HEAP) {
             it->second = AllocationType::HEAP;
           }
         }
       }
 
       // Merge MemoryValueStateMapping
       for (const auto& pair : Other.MemoryValueStateMapping) {
         auto it = MemoryValueStateMapping.find(pair.first);
         if (it == MemoryValueStateMapping.end()) {
           MemoryValueStateMapping[pair.first] = pair.second;
         }
         else {
           it->second = joinMemoryState(it->second, pair.second);
         }
       }
 
       // Merge VariableRangeMapping
       for (const auto& pair : Other.VariableRangeMapping) {
         auto it = VariableRangeMapping.find(pair.first);
         if (it == VariableRangeMapping.end()) {
           VariableRangeMapping[pair.first] = pair.second;
         }
         else {
           it->second.merge(pair.second);
         }
       }
 
       // Merge AliasGraph
       for (const auto& pair : Other.AliasGraph) {
         AliasGraph[pair.first].insert(pair.second.begin(), pair.second.end());
       }
 
       // Merge ModifiedParameters: 只要有一个路径修改了才算修改（并集）
       std::set<std::string> intersection;
       std::set_union(
         ModifiedParameters.begin(), ModifiedParameters.end(),
         Other.ModifiedParameters.begin(), Other.ModifiedParameters.end(),
         std::inserter(intersection, intersection.begin())
       );
       ModifiedParameters = intersection;
 
       // Merge UncheckedMapping: 对每个基础变量合并 formal2actual 与 resultBlocks（按 id 去重）
       for (const auto& kv : Other.UncheckedMapping) {
         auto& target = UncheckedMapping[kv.first];
         // merge formal2actual
         for (const auto& fa : kv.second.formal2actual) {
           target.formal2actual.emplace(fa.first, fa.second);
         }
         // merge resultBlocks by id
         std::set<int> existingIds;
         for (const auto& rb : target.resultBlocks) existingIds.insert(rb.id);
         for (const auto& rb : kv.second.resultBlocks) {
           if (existingIds.insert(rb.id).second) {
             target.resultBlocks.push_back(rb);
           }
         }
       }
     }
 
     /**
      * @todo: this is a simplified version of the join operation.
      */
     void joinBackward(const FunctionContextLattice& Other, bool isSwitchCase=false) {
       // if (isPruneBranch) {
       //   // copy all the fields from Other to this
       //   PointerValueStateMapping = Other.PointerValueStateMapping;
       //   PointerAllocationTypeMapping = Other.PointerAllocationTypeMapping;
       //   MemoryValueStateMapping = Other.MemoryValueStateMapping;
       //   VariableRangeMapping = Other.VariableRangeMapping;
       //   AliasGraph = Other.AliasGraph;
       //   UncheckedMapping = Other.UncheckedMapping;
       //   isPruneBranch = false;
       //   return;
       // }
       // if (Other.isPruneBranch) {
       //   return;
       // }
 
       // A more sophisticated join logic will be needed here, similar to the original.
       // For now, this is a simplified version.
       for (const auto& pair : Other.PointerValueStateMapping) {
         auto it = PointerValueStateMapping.find(pair.first);
         if (it == PointerValueStateMapping.end()) {
           PointerValueStateMapping[pair.first] = pair.second;
         }
         else {
           if (isSwitchCase) {
             it->second = joinPointerStateBackward(it->second, pair.second);
           }
           else {
             it->second = joinPointerState(it->second, pair.second);
           }
         }
       }
 
       // Merge PointerAllocationTypeMapping
       // TODO, if stack vs heap, keep the heap
       for (const auto& pair : Other.PointerAllocationTypeMapping) {
         auto it = PointerAllocationTypeMapping.find(pair.first);
         if (it == PointerAllocationTypeMapping.end()) {
           PointerAllocationTypeMapping[pair.first] = pair.second;
         }
         else {
           if (it->second == AllocationType::STACK && pair.second == AllocationType::HEAP) {
             it->second = AllocationType::HEAP;
           }
         }
       }
 
       // // Merge MemoryValueStateMapping
       // for (const auto& pair : Other.MemoryValueStateMapping) {
       //   auto it = MemoryValueStateMapping.find(pair.first);
       //   if (it == MemoryValueStateMapping.end()) {
       //     MemoryValueStateMapping[pair.first] = pair.second;
       //   }
       //   else {
       //     it->second = joinMemoryState(it->second, pair.second);
       //   }
       // }
 
       // Merge VariableRangeMapping
       for (const auto& pair : Other.VariableRangeMapping) {
         auto it = VariableRangeMapping.find(pair.first);
         if (it == VariableRangeMapping.end()) {
           VariableRangeMapping[pair.first] = pair.second;
         }
         else {
           it->second.merge(pair.second);
         }
       }
 
       // Merge AliasGraph
       for (const auto& pair : Other.AliasGraph) {
         AliasGraph[pair.first].insert(pair.second.begin(), pair.second.end());
       }
 
       // Merge ModifiedParameters: 只要有一个路径修改了才算修改（并集）
       std::set<std::string> intersection;
       std::set_union(
         ModifiedParameters.begin(), ModifiedParameters.end(),
         Other.ModifiedParameters.begin(), Other.ModifiedParameters.end(),
         std::inserter(intersection, intersection.begin())
       );
       ModifiedParameters = intersection;
 
       // Merge UncheckedMapping: 对每个基础变量合并 formal2actual 与 resultBlocks（按 id 去重）
       for (const auto& kv : Other.UncheckedMapping) {
         auto& target = UncheckedMapping[kv.first];
         // merge formal2actual
         for (const auto& fa : kv.second.formal2actual) {
           target.formal2actual.emplace(fa.first, fa.second);
         }
         // merge resultBlocks by id
         std::set<int> existingIds;
         for (const auto& rb : target.resultBlocks) existingIds.insert(rb.id);
         for (const auto& rb : kv.second.resultBlocks) {
           if (existingIds.insert(rb.id).second) {
             target.resultBlocks.push_back(rb);
           }
         }
       }
     }
 
     // --- Start of ported helper methods from AbsValue.cpp ---
 
     PointerValueState getVarPointerState(const std::string& VD) const {
       auto It = PointerValueStateMapping.find(VD);
       if (It != PointerValueStateMapping.end()) {
         return It->second;
       }
       return PointerValueState::UNDEFINED;
     }
 
     void setVarPointerState(const std::string& VD, PointerValueState state) {
       std::set<std::string> allAliases = getAllAliases(VD);
       for (const auto& alias : allAliases) {
         if (state == PointerValueState::UNCHECKED) {
           BackupPointerValueStateMapping[alias] = PointerValueStateMapping[alias];
           PointerValueStateMapping[alias] = state;
         }
         else {
           if (state == PointerValueState::UNDEFINED && PointerValueStateMapping[alias] == PointerValueState::UNCHECKED) {
             PointerValueStateMapping[alias] = BackupPointerValueStateMapping[alias];
           }
           else {
             PointerValueStateMapping[alias] = state;
           }
         }
       }
     }
 
     MemoryValueState getVarMemoryState(const std::string& VD) const {
       auto It = MemoryValueStateMapping.find(VD);
       if (It != MemoryValueStateMapping.end()) {
         return It->second;
       }
       return MemoryValueState::UNDEFINED;
     }
 
     void setVarMemoryState(const std::string& VD, MemoryValueState state) {
       std::set<std::string> allAliases = getAllAliases(VD);
       for (const auto& alias : allAliases) {
         MemoryValueStateMapping[alias] = state;
       }
     }
 
     AllocationType getVarPointerAllocationType(const std::string& VD) const {
       auto It = PointerAllocationTypeMapping.find(VD);
       if (It != PointerAllocationTypeMapping.end()) {
         return It->second;
       }
       return AllocationType::UNDEFINED;
     }
 
     void setVarAllocationType(const std::string& VD, AllocationType type) {
       // find alias, update alias
       std::set<std::string> allAliases = getAllAliases(VD);
       for (const auto& alias : allAliases) {
         PointerAllocationTypeMapping[alias] = type;
       }
     }
 
     /**
    * @brief Computes the join of two pointer value states based on an INVERTED
    * lattice. The inverted lattice structure is as follows:
    *  Uninit -> Dangling -> Null -> Valid
    * @param A The first pointer state.
    * @param B The second pointer state.
    * @return The joined pointer state, representing the least upper bound in the
    * inverted lattice.
    */
     PointerValueState joinPointerState(PointerValueState A,
       PointerValueState B) {
       // If both states are identical, the join is the state itself.
       if (A == B) {
         return A;
       }
 
       // If either state is 'UNDEFINED' (the new top element), the result is
       // always 'UNDEFINED'.
       if (A == PointerValueState::UNDEFINED ||
         B == PointerValueState::UNDEFINED) {
         return PointerValueState::UNDEFINED;
       }
 
       // If one state is 'VALID' (the new bottom element), the result is the
       // other, less specific state. 'VALID' is now the identity element for the
       // join operation.
       if (A == PointerValueState::VALID) {
         return B; // B can be Null or Dangling.
       }
       if (B == PointerValueState::VALID) {
         return A; // A can be Null or Dangling.
       }
 
       if (A == PointerValueState::NULL_PTR) {
         return B;
       }
       if (B == PointerValueState::NULL_PTR) {
         return A;
       }
 
       if (A == PointerValueState::DANGLING) {
         return B;
       }
       if (B == PointerValueState::DANGLING) {
         return A;
       }
 
       /*FIXME: should we tell `NULL` and `DANGLING`*/
 
       // The only remaining case is joining 'NULL' and 'DANGLING'.
       // Their least upper bound in this new lattice is 'UNDEFINED'.
       return PointerValueState::UNDEFINED;
     }
 
     PointerValueState joinPointerStateBackward(PointerValueState A,
       PointerValueState B) {
       if (A == B) {
         return A;
       }
 
       if (A == PointerValueState::VALID) {
         return A; 
       }
       if (B == PointerValueState::VALID) {
         return B; 
       }
 
       if (A == PointerValueState::NULL_PTR) {
         return A;
       }
       if (B == PointerValueState::NULL_PTR) {
         return B;
       }
 
       if (A == PointerValueState::DANGLING) {
         return A;
       }
       if (B == PointerValueState::DANGLING) {
         return B;
       }
 
       if (A == PointerValueState::POINTER_UNINIT) {
         return A;
       }
       if (B == PointerValueState::POINTER_UNINIT) {
         return B;
       }
 
       return PointerValueState::UNDEFINED;
     }
 
     MemoryValueState joinMemoryState(MemoryValueState A,
       MemoryValueState B) {
       if (A == B) {
         return A;
       }
       if (A == MemoryValueState::UNDEFINED || B == MemoryValueState::UNDEFINED) {
         return MemoryValueState::UNDEFINED;
       }
       if (A == MemoryValueState::INIT) {
         return B;
       }
       if (B == MemoryValueState::INIT) {
         return A;
       }
       return MemoryValueState::UNDEFINED;
     }
 
     static FunctionContextLattice bottom() {
       FunctionContextLattice L;
       return L;
     }
 
     friend bool operator==(const FunctionContextLattice& L1,
       const FunctionContextLattice& L2) {
       return L1.PointerValueStateMapping == L2.PointerValueStateMapping &&
         L1.PointerAllocationTypeMapping == L2.PointerAllocationTypeMapping &&
         L1.MemoryValueStateMapping == L2.MemoryValueStateMapping &&
         L1.VariableRangeMapping == L2.VariableRangeMapping &&
         L1.AliasGraph == L2.AliasGraph;
     }
 
     void addAlias(const std::string& a, const std::string& b) {
       AliasGraph[a].insert(b);
       AliasGraph[b].insert(a);
     }
 
     void removeAlias(const std::string& a, const std::string& b) {
       AliasGraph[a].erase(b);
       AliasGraph[b].erase(a);
     }
 
     std::set<std::string> getAllAliases(const std::string& start) const {
       std::set<std::string> result;
       std::queue<std::string> q;
       q.push(start);
       result.insert(start);
       while (!q.empty()) {
         std::string cur = q.front();
         q.pop();
         auto it = AliasGraph.find(cur);
         if (it != AliasGraph.end()) {
           for (const auto& nei : it->second) {
             if (result.insert(nei).second) {
               q.push(nei);
             }
           }
         }
       }
       return result;
     }
 
     VariableRange getVarRange(const std::string& VD) const {
       auto It = VariableRangeMapping.find(VD);
       if (It != VariableRangeMapping.end()) {
         return It->second;
       }
       return VariableRange();
     }
 
     void setVarRange(std::string VD, const VariableRange& range) {
       std::set<std::string> allAliases = getAllAliases(VD);
       for (const auto& alias : allAliases) {
         VariableRangeMapping[alias] = range;
       }
     }
 
     void updateVarRange(std::string VD, const VariableRange& newRange) {
       std::set<std::string> allAliases = getAllAliases(VD);
       for (const auto& alias : allAliases) {
         auto& existingRange = VariableRangeMapping[alias];
         existingRange.merge(newRange);
       }
     }
 
     void setVarState(std::string VD, AssertionBlock assertBlock) {
       for (size_t i = 0; i < assertBlock.assertions.size(); i++) {
         Assertion& assertion = assertBlock.assertions[i];
         if (assertion.dimension == "PointerStatus") {
           setVarPointerState(VD, StringToPointerValueState(assertion.state));
         }
         else if (assertion.dimension == "MemoryStatus") {
           setVarMemoryState(VD, StringToMemoryValueState(assertion.state));
         }
         else if (assertion.dimension == "AllocationType") {
           setVarAllocationType(VD, StringToAllocationType(assertion.state));
         }
       }
     }
   };
 } // namespace absval
 
 #endif // ANALYSIS_H
 