#include <nlohmann/json.hpp>
#include <vector>
#include <memory>

#include "llvm/Support/raw_ostream.h"
#include "llvm/Support/FileSystem.h"

using json = nlohmann::json;

// 使用 thread_local 以保证在多线程分析环境中的安全。
// 从 -1 开始，以便顶层函数的缩进为 0。
thread_local int g_indentation_level = -2;
const int INDENT_SPACES = 2; // 每个缩进级别的空格数

// RAII 类，用于自动管理缩进级别。
// 在函数开始时创建实例以增加缩进，函数退出时实例被销毁，减少缩进。
class IndentRAII {
public:
    IndentRAII() { g_indentation_level += 2; }
    ~IndentRAII() { g_indentation_level -= 2; }
};

// 获取当前缩进字符串的辅助函数。
std::string getIndent() {
    if (g_indentation_level <= 0) return "";
    return std::string(g_indentation_level * INDENT_SPACES, ' ');
}

// 获取日志文件流（类似 llvm::outs() 的实现方式）
llvm::raw_ostream& getLogStream() {
    std::error_code EC;
    static llvm::raw_fd_ostream S("checker_debug.log", EC,
        llvm::sys::fs::OF_None);
    if (EC) {
        llvm::outs() << "Error opening checker_debug.log: " << EC.message() << "\n";
        return llvm::outs();
    }
    return S;
}

// 使用此函数代替 llvm::outs() 进行带缩进的日志记录。
llvm::raw_ostream& indented_outs() {
    return llvm::outs() << getIndent();
}

// 使用此函数代替 llvm::errs() 进行带缩进的日志记录。
llvm::raw_ostream& indented_errs() {
    return llvm::errs() << getIndent();
}

/**
 * @details the same to the AbsValueChecker.cpp
 * This file is used to define the data structure of the function model.
 */
struct Assertion {
    std::string dimension;
    std::string state;
};

// Represents a block containing a list of assertions
struct AssertionBlock {
    std::vector<Assertion> assertions;
};

// 操作符枚举
enum class Operator {
    EQ,    // 等于
    NEQ,   // 不等于
    GT,    // 大于
    LT,    // 小于
    GTE,   // 大于等于
    LTE,    // 小于等于
    VALUE
};

// 操作类型枚举
enum class Operation {
    EQUALITY,     // 等值比较
    INEQUALITY,   // 不等值比较
    RELATIONAL    // 关系比较
};

// Represents a conditional statement
struct Condition {
    std::string op;
    std::string value;

    // 获取操作符类型
    Operation getOperationType() const {
        if (op == "EQ" || op == "NEQ") {
            return Operation::EQUALITY;
        }
        else if (op == "GT" || op == "LT" || op == "GTE" || op == "LTE") {
            return Operation::RELATIONAL;
        }
        return Operation::INEQUALITY;
    }

    // 获取操作符枚举
    Operator getOperator() const {
        if (op == "EQ") return Operator::EQ;
        if (op == "NEQ") return Operator::NEQ;
        if (op == "GT") return Operator::GT;
        if (op == "LT") return Operator::LT;
        if (op == "GTE") return Operator::GTE;
        if (op == "LTE") return Operator::LTE;
        return Operator::VALUE;
    }
};

/**
 * present the `map` in ResultBlock better
 */
struct ResultEntry {
    bool hasRetVal = false;
    std::vector<std::string> ReturnMemberVector;
    std::vector<std::pair<int, std::string>> ParameterVector;
    std::vector<std::pair<int, std::string>> ParamMemberVector;

    // add print method
    void prettyPrint(llvm::raw_ostream& os, int indent = 2) const {
        os.indent(indent) << "ResultEntry:\n";
        os.indent(indent + 2) << "hasRetVal: " << hasRetVal << "\n";
        os.indent(indent + 2) << "ReturnMemberVector: ";
        for (const auto& member : ReturnMemberVector) {
            os << member << " ";
        }
        os << "\n";
        os.indent(indent + 2) << "ParameterVector: ";
        for (const auto& param : ParameterVector) {
            os << "(" << param.first << ", " << param.second << ") ";
        }
        os << "\n";
        os.indent(indent + 2) << "ParamMemberVector: ";
        for (const auto& param : ParamMemberVector) {
            os << "(" << param.first << ", " << param.second << ") ";
        }
        os << "\n";
    }
};

void strip(std::string& str)
{
    while (str[0] >= '0' && str[0] <= '9') {
        str.erase(0, 1);
    }

    // if (str[0] == '-')
    //     str.erase(0, 2);
    // else
    //     str.erase(0, 1);
}

int string_stoi(std::string str)
{
    int result = 0;
    for (char c : str) {
        if (c >= '0' && c <= '9') {
            result = result * 10 + (c - '0');
        }
        else {
            break;
        }
    }
    return result;
}

// Represents a single possible outcome in the "results" array
struct ResultBlock {
    int id;
    Condition condition;
    std::map<std::string, AssertionBlock> effect; // "effect" is a map

    void prettyPrint(llvm::raw_ostream& os, int indent = 2) const;

    ResultBlock findResultBlockByName(std::string argPrefix) const;

    struct ResultEntry convert2entry() const {
        ResultEntry entry;
        for (const auto& effect_pair : effect) {
            const std::string& key = effect_pair.first;
            if (key == "retVal") {
                entry.hasRetVal = true;
            }
            // RetVal->field RetVal.field
            else if (key.rfind("retVal", 0) == 0) {
                std::string strippedKey = key.substr(6);
                // strip(strippedKey);
                entry.ReturnMemberVector.push_back(strippedKey);
            }
            // arg0->field 
            else if (key.rfind("arg", 0) == 0) {
                std::string strippedKey = key.substr(3); // Remove "arg"
                int argIndex = string_stoi(strippedKey); // 0->field
                // strip(strippedKey); // field
                entry.ParamMemberVector.emplace_back(argIndex, strippedKey); // ->field
            }
        }
        return entry;
    }
};

// The top-level structure for the entire JSON object
struct FunctionSummary {
    std::string name;
    std::string qualified_name;
    std::map<std::string, AssertionBlock>
        requires; // "requires" is a map
    std::vector<ResultBlock> results;

    std::vector<std::pair<std::string, AssertionBlock>> findRequireBlocksForArg(unsigned int argIndex) const;

    /**
     * @brief 根据参数索引查询所有相关的 ResultBlock。
     *        它会查找 'effect' 中包含 "argN", "*argN", "argN->field" 等键的
     * ResultBlock。
     * @param argIndex 参数的索引 (0-based)。
     * @return 一个包含所有相关 ResultBlock 的 const 指针的
     * vector。如果找不到，则返回空 vector。
     */
    std::vector<ResultBlock> findResultBlocksForArg(unsigned int argIndex) const;

    /**
     * @brief 查询所有与返回值 ('retVal') 相关的 ResultBlock。
     * @return 一个包含所有相关 ResultBlock 的 const 指针的
     * vector。如果找不到，则返回空 vector。
     */
    std::vector<ResultBlock> findResultBlocksForRetVal() const;

    void prettyPrint(llvm::raw_ostream& os, int indent = 2) const;

    bool operator==(const FunctionSummary& other) const {
        return name == other.name &&
            qualified_name == other.qualified_name;
    }

    bool operator<(const FunctionSummary& other) const {
        if (name < other.name) return true;
        if (other.name < name) return false;

        if (qualified_name < other.qualified_name) return true;
        if (other.qualified_name < qualified_name) return false;

        // Note: std::map and std::vector comparison requires operator< on their elements.
        // This assumes AssertionBlock and ResultBlock have operator< defined.
        // If not, they must be implemented.
        // if (requires < other.requires) return true;
        // if (other.requires < requires) return false;

        return true;
    }
};

// Forward declarations for nlohmann::json conversion functions.
// These must be visible before any code that instantiates json conversions
// (e.g. nlohmann::json(obj) or json.get<T>()).
void from_json(const nlohmann::json& j, Assertion& a);
void to_json(nlohmann::json& j, const Assertion& a);

void from_json(const nlohmann::json& j, AssertionBlock& ab);
void to_json(nlohmann::json& j, const AssertionBlock& ab);

void from_json(const nlohmann::json& j, Condition& c);
void to_json(nlohmann::json& j, const Condition& c);

void from_json(const nlohmann::json& j, ResultBlock& rb);
void to_json(nlohmann::json& j, const ResultBlock& rb);

void from_json(const nlohmann::json& j, FunctionSummary& fs);
void to_json(nlohmann::json& j, const FunctionSummary& fs);


// // --- JSON library integration macros remain the same ---
// NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Assertion, dimension, state)
// NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(AssertionBlock, assertions)
// NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Condition, op, value)
// NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(ResultBlock, id, condition, effect)
// NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(FunctionSummary, name, qualified_name,
//     requires, results)

std::vector<std::pair<std::string, AssertionBlock>> FunctionSummary::findRequireBlocksForArg(unsigned int argIndex) const {
    std::string argPrefix = "arg" + std::to_string(argIndex);
    std::vector<std::pair<std::string, AssertionBlock>> result;
    for (const auto& effect_pair : requires) {
        const std::string& key = effect_pair.first;
        if (key == argPrefix || key.rfind(argPrefix + "->", 0) == 0 ||
            key.rfind(argPrefix + ".", 0) == 0) {
            result.push_back(effect_pair);
        }
    }
    return result;
}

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

std::vector<ResultBlock> FunctionSummary::findResultBlocksForArg(unsigned int argIndex) const {
    std::vector<ResultBlock> relevantBlocks;
    std::string argPrefix = "arg" + std::to_string(argIndex);

    for (const auto& block : results) {
        ResultBlock resultBlock = block.findResultBlockByName(argPrefix);
        if (resultBlock.id != -1) {
            relevantBlocks.push_back(resultBlock);
        }
        resultBlock = block.findResultBlockByName("*arg" + std::to_string(argIndex));
        if (resultBlock.id != -1) {
            relevantBlocks.push_back(resultBlock);
        }
    }

    return relevantBlocks;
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
 * @brief 将 FunctionSummary 以人类可读的格式打印到指定的 ostream。
 * @param os 要打印到的输出流
 * @param indent 空格缩进的数量，用于美化输出。
 */
inline void FunctionSummary::prettyPrint(llvm::raw_ostream& os,
    int indent) const {
    // 直接调用 toJson() 函数，并使用其 dump() 方法进行格式化输出。
    // dump() 方法的参数是缩进的空格数。
    // llvm::outs() << toJson().dump(indent) << "\n";
    std::string jsonStr = nlohmann::json(*this).dump(indent);

    // 2. 使用 LLVM 的 StringRef 和 split 高效地按行分割字符串
    llvm::StringRef jsonRef(jsonStr);
    llvm::SmallVector<llvm::StringRef, 16> lines;
    jsonRef.split(lines, '\n');

    // 3. 逐行打印，并为每一行手动添加期望的外部缩进
    bool isFirstLine = true;
    for (const llvm::StringRef& line : lines) {
        if (isFirstLine) {
            os.indent(indent); // 应用整个 JSON 块的外部缩进
            isFirstLine = false;
        }
        else {
            os << "\n"; // 先换行
            os.indent(indent); // 再为新的一行应用外部缩进
        }
        os << line;
    }
    // 原始代码中在末尾多加了一个换行符，如果需要可以保留
    os << "\n";
}

inline void ResultBlock::prettyPrint(llvm::raw_ostream& os, int indent) const {
    // 直接调用 toJson() 函数，并使用其 dump() 方法进行格式化输出。
    // dump() 方法的参数是缩进的空格数。
    // llvm::outs() << toJson().dump(indent) << "\n";
    std::string jsonStr = nlohmann::json(*this).dump(indent);

    // 2. 使用 LLVM 的 StringRef 和 split 高效地按行分割字符串
    llvm::StringRef jsonRef(jsonStr);
    llvm::SmallVector<llvm::StringRef, 16> lines;
    jsonRef.split(lines, '\n');

    // 3. 逐行打印，并为每一行手动添加期望的外部缩进
    bool isFirstLine = true;
    for (const llvm::StringRef& line : lines) {
        if (isFirstLine) {
            os.indent(indent); // 应用整个 JSON 块的外部缩进
            isFirstLine = false;
        }
        else {
            os << "\n"; // 先换行
            os.indent(indent); // 再为新的一行应用外部缩进
        }
        os << line;
    }
    // 原始代码中在末尾多加了一个换行符，如果需要可以保留
    os << "\n";
}

// --- 核心 API 类：函数模型存储库 ---
class FunctionModelStore {
public:
    FunctionModelStore() = default;

    /**
     * @brief 根据函数的完全限定名查找一个函数摘要。
     * @param qualified_name 函数的完全限定名。
     * @return 如果找到，返回一个指向 const FunctionSummary 的指针；否则返回 nullptr。
     */
    const FunctionSummary* findFunctionByQualifiedName(const std::string& qualified_name) const {
        for (const auto& pair : summaries_by_name_) {
            if (pair.second.qualified_name == qualified_name) {
                return &(pair.second);
            }
        }
        return nullptr;
    }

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
            // 使用函数短名称作为键，允许多个同名函数（例如重载）

            for (auto& assertion : summary.requires) {
                for (auto& inner_assertion : assertion.second.assertions) {
                    // 将std::string转换为全大写
                    std::transform(inner_assertion.state.begin(),
                        inner_assertion.state.end(),
                        inner_assertion.state.begin(),
                        [](unsigned char c) { return std::toupper(c); });
                }
            }
            for (auto& result : summary.results) {
                for (auto& effect : result.effect) {
                    for (auto& inner_assertion : effect.second.assertions) {
                        // 将std::string转换为全大写
                        std::transform(inner_assertion.state.begin(),
                            inner_assertion.state.end(),
                            inner_assertion.state.begin(),
                            [](unsigned char c) { return std::toupper(c); });
                    }
                }
            }
            store.summaries_by_name_.insert({ summary.name, summary });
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
        auto range = summaries_by_name_.equal_range(name);
        for (auto it = range.first; it != range.second; ++it) {
            // it->first 是键(name)，it->second 是值(FunctionSummary)
            if (it->second.qualified_name == qualified_name) {
                return &(it->second); // 返回指向找到的摘要的指针
            }
        }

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
        return nullptr; // 未找到
    }

    void print(llvm::raw_ostream& os) const {
        for (const auto& pair : summaries_by_name_) {
            os << "Function Name: " << pair.first << "\n";
            pair.second.prettyPrint(os, g_indentation_level * INDENT_SPACES);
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

        // convert all state to uppercase
        for (auto& assertion : new_summary.requires) {
            for (auto& inner_assertion : assertion.second.assertions) {
                // 将std::string转换为全大写
                std::transform(inner_assertion.state.begin(),
                    inner_assertion.state.end(),
                    inner_assertion.state.begin(),
                    [](unsigned char c) { return std::toupper(c); });
            }
        }
        for (auto& result : new_summary.results) {
            for (auto& effect : result.effect) {
                for (auto& inner_assertion : effect.second.assertions) {
                    // 将std::string转换为全大写
                    std::transform(inner_assertion.state.begin(),
                        inner_assertion.state.end(),
                        inner_assertion.state.begin(),
                        [](unsigned char c) { return std::toupper(c); });
                }
            }
        }

        // 查找是否已存在具有相同 name 和 qualified_name 的摘要
        auto range = summaries_by_name_.equal_range(new_summary.name);
        for (auto it = range.first; it != range.second; ++it) {
            if (it->second.qualified_name == new_summary.qualified_name) {
                // 找到了一个精确匹配的，执行覆盖策略
                summaries_by_name_.erase(it); // 删除旧的
                break; // 因为 qualified_name 是唯一的，所以可以立即停止搜索
            }
        }

        // 插入新的（或已更新的）摘要
        summaries_by_name_.insert({ new_summary.name, std::move(new_summary) });
    }

    // 使用 multimap
    // 存储，因为它天然支持一个键（函数短名称）对应多个值（不同重载/作用域的函数摘要）
    std::multimap<std::string, FunctionSummary> summaries_by_name_;
};


/**
 * @details debug functions for nlohmann::json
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
 * @brief 将 Assertion 序列化为 JSON
 */
void to_json(nlohmann::json& j, const Assertion& a) {
    j = nlohmann::json{
        {"dimension", a.dimension},
        {"state", a.state}
    };
}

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
 * @brief 将 AssertionBlock 序列化为 JSON
 */
void to_json(nlohmann::json& j, const AssertionBlock& ab) {
    j = nlohmann::json{
        {"assertions", ab.assertions}
    };
}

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
 * @brief 将 Condition 序列化为 JSON
 */
void to_json(nlohmann::json& j, const Condition& c) {
    j = nlohmann::json{
        {"op", c.op},
        {"value", c.value}
    };
}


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
 * @brief 将 ResultBlock 序列化为 JSON
 */
void to_json(nlohmann::json& j, const ResultBlock& rb) {
    j = nlohmann::json{
        {"id", rb.id},
        {"condition", rb.condition},
        {"effect", rb.effect}
    };
}


// 这是最顶层的 from_json 函数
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

/**
 * @brief 将 FunctionSummary 序列化为 JSON
 */
void to_json(nlohmann::json& j, const FunctionSummary& fs) {
    j = nlohmann::json{
        {"name", fs.name},
        {"qualified_name", fs.qualified_name},
        {"requires", fs.requires},
        {"results", fs.results}
    };
}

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