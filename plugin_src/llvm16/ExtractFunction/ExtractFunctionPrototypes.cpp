/*
  Collect all prototypes
  Align the function call site -> function declaration site -> function definition site -> build call graph
*/
#include <fstream>
#include <iostream>
#include <sstream>
#include <unordered_set>
#include <utility>

#include "clang/AST/AST.h"
#include "clang/AST/ASTConsumer.h"
#include "clang/AST/RecursiveASTVisitor.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/FrontendPluginRegistry.h"
#include "clang/Sema/Sema.h"
#include <assert.h>
#include <cstdlib>
#include <deque>
#include <set>
#include <vector>

#include "llvm/ADT/SmallString.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/raw_ostream.h"
#include <map>
#include <mutex>
#include <optional>

#include "clang/AST/Comment.h"
#include "clang/AST/CommentBriefParser.h"
#include "clang/AST/CommentVisitor.h"

#define debug true

using namespace clang;

std::string direct_call_path;
std::string indirect_call_path;
std::string library_path;
std::string call_graph_output_file;
std::string FunctionPrototypeFilePath;

template <class Data> class FIFOWorkList {
  typedef std::set<Data> DataSet;
  typedef std::deque<Data> DataDeque;

public:
  FIFOWorkList() {}

  ~FIFOWorkList() {}

  inline bool empty() const { return data_list.empty(); }

  inline bool find(Data data) const {
    return (data_set.find(data) == data_set.end() ? false : true);
  }

  inline bool push(Data data) {
    if (data_set.find(data) == data_set.end()) {
      data_list.push_back(data);
      data_set.insert(data);
      return true;
    } else
      return false;
  }

  inline Data pop() {
    assert(!empty() && "work list is empty");
    Data data = data_list.front();
    data_list.pop_front();
    data_set.erase(data);
    return data;
  }

  inline void clear() {
    data_list.clear();
    data_set.clear();
  }

private:
  DataSet data_set;    ///< store all data in the work list.
  DataDeque data_list; ///< work list using std::vector.
};

void trim(std::string &s) {
  if (s.empty()) {
    return;
  }
  s.erase(0, s.find_first_not_of(" "));
  s.erase(s.find_last_not_of(" ") + 1);
}

std::string get_last_word(const std::string s) {
  std::string new_string = "";
  if (s.find(" *") != std::string::npos) {
    int position = s.find(" *");
    for (int i = 0; i < position; i++) {
      new_string += s[i];
    }

  } else {
    new_string = s;
  }

  if (new_string.find(' ') != std::string::npos) {
    int position = new_string.find_last_of(' ');
    std::string temp = "";
    for (size_t i = position + 1; i < new_string.length(); i++) {
      temp += new_string[i];
    }
    return temp;
  } else {
    return new_string;
  }
}

struct LibraryFunctionInfo {
  std::string Name;
  std::string QualifiedName;
  std::string HeaderPath;
  std::string ReturnType;
  std::vector<std::string> Parameters;
  int Line;
  std::optional<std::string> DeclareSourceLine;
  std::optional<std::string> CallSourceLine;
};

namespace {

class PrintFunctionVisitor
    : public clang::RecursiveASTVisitor<PrintFunctionVisitor> {
  std::set<std::string> ParsedLibraryFunction;
  CompilerInstance &Instance;
  std::set<std::string> ParsedTemplates;

public:
  PrintFunctionVisitor(CompilerInstance &Instance,
                       std::set<std::string> ParsedTemplates)
      : Instance(Instance), ParsedTemplates(std::move(ParsedTemplates)) {}

  typedef FIFOWorkList<const Stmt *> StmtWorkList;
  std::unordered_set<FunctionDecl *> VisitedFDs;

  /*
    we should not only remeber the callee function but also remeber where the
    function is called
    - we add these information in the `file begin end` part
  */
  std::ostringstream PrintCalleeDecl(const FunctionDecl *FD,
                                     const CallExpr *callExpr) {
    std::ostringstream ostring;
    ostring
        << "\t{\"return_type\": \""
        << QualType(
               FD->getReturnType().getTypePtr()->getUnqualifiedDesugaredType(),
               0)
               .getAsString()
        << "\""
        << ", \"funcname\": \"" << FD->getNameAsString() << "\""
        << ", \"params\": \"";
    bool isFirst = true;
    for (auto item : FD->parameters()) {
      if (isFirst) {
        isFirst = false;
      } else {
        ostring << ",";
      }
      ostring << QualType(item->getOriginalType()
                              .getTypePtr()
                              ->getUnqualifiedDesugaredType(),
                          0)
                     .getAsString()
              << "@" << item->getNameAsString();
    }
    SourceRange sr = FD->getSourceRange();
    clang::SourceManager &SourceManager = Instance.getSourceManager();
    PresumedLoc begin = SourceManager.getPresumedLoc(sr.getBegin());
    PresumedLoc end = SourceManager.getPresumedLoc(sr.getEnd());

    clang::SourceLocation beginLoc = callExpr->getBeginLoc();
    // clang::SourceLocation endLoc = callExpr->getEndLoc();
    PresumedLoc beginLocPresumed = SourceManager.getPresumedLoc(beginLoc);
    // PresumedLoc endLocPresumed = SourceManager.getPresumedLoc(endLoc);
    ostring << "\""
            << ", \"file\" :\"" << begin.getFilename() << "\""
            << ", \"begin\": [" << begin.getLine() << ", " << begin.getColumn()
            << "]"
            << ", \"end\": [" << end.getLine() << ", " << end.getColumn() << "]"
            << ", \"call_source_line\": [" << beginLocPresumed.getLine() << ", "
            << beginLocPresumed.getColumn() << "]"
            << "}" << "\n";
    return ostring;
  }

  std::ostringstream PrintIndirectDecl(const VarDecl *calleeVD,
                                       const CallExpr *callExpr,
                                       CompilerInstance &Instance) {
    std::ostringstream ostring;
    std::string funcptr_name = calleeVD->getNameAsString();
    QualType type = calleeVD->getType();

    // 处理函数指针类型
    QualType funcType = type;
    if (const auto *ptrType = type->getAs<clang::PointerType>()) {
      funcType = ptrType->getPointeeType();
    }

    const FunctionProtoType *FPT = funcType->getAs<FunctionProtoType>();
    if (!FPT) {
      ostring << "\t{\"error\": \"Not a function pointer type\"}\n";
      return ostring;
    }

    // 尝试解析指向的函数名
    std::string target_funcname = "";
    SourceRange targetRange;
    if (const Expr *Init = calleeVD->getInit()) {
      if (const auto *DRE =
              dyn_cast<DeclRefExpr>(Init->IgnoreParenImpCasts())) {
        if (const auto *TargetFD = dyn_cast<FunctionDecl>(DRE->getDecl())) {
          target_funcname = TargetFD->getNameAsString();
          targetRange = TargetFD->getSourceRange();
        }
      }
    }

    clang::SourceManager &SourceManager = Instance.getSourceManager();
    clang::SourceLocation beginLoc = callExpr->getBeginLoc();
    PresumedLoc beginLocPresumed = SourceManager.getPresumedLoc(beginLoc);

    // begin/end for the target function (if available)
    std::string begin_str = "[]";
    std::string end_str = "[]";
    if (!target_funcname.empty() && targetRange.isValid()) {
      PresumedLoc begin = SourceManager.getPresumedLoc(targetRange.getBegin());
      PresumedLoc end = SourceManager.getPresumedLoc(targetRange.getEnd());
      begin_str = "[" + std::to_string(begin.getLine()) + ", " +
                  std::to_string(begin.getColumn()) + "]";
      end_str = "[" + std::to_string(end.getLine()) + ", " +
                std::to_string(end.getColumn()) + "]";
    }

    ostring << "\t{"
            << "\"call_type\": \"indirect\""
            << ", \"funcname\": \"" << target_funcname << "\""
            << ", \"funcptr\": \"" << funcptr_name << "\""
            << ", \"return_type\": \"" << FPT->getReturnType().getAsString()
            << "\""
            << ", \"params\": \"";
    for (unsigned i = 0; i < FPT->getNumParams(); ++i) {
      if (i > 0)
        ostring << ",";
      ostring << FPT->getParamType(i).getAsString() << "@param" << (i + 1);
    }
    ostring << "\""
            << ", \"file\": \"" << beginLocPresumed.getFilename() << "\""
            << ", \"begin\": " << begin_str << ", \"end\": " << end_str
            << ", \"call_source_line\": [" << beginLocPresumed.getLine() << ", "
            << beginLocPresumed.getColumn() << "]"
            << "}\n";
    return ostring;
  }

  void log_indirect_call(std::string str) {
    std::ofstream file;
    file.open(indirect_call_path, std::ios::app);
    if (file.fail()) {
      llvm::errs() << "log_indirect_call can't open!";
    }
    file << str;
    file.close();
  }

  std::optional<std::string>
  getSourceTextForLine(clang::ASTContext &Ctx,
                       clang::SourceLocation LocWithinFile,
                       unsigned LineNumber) {
    clang::SourceManager &SM = Ctx.getSourceManager();
    clang::FileID FID = SM.getFileID(LocWithinFile);
    if (FID.isInvalid())
      return std::nullopt;
    clang::SourceLocation LineStartLoc =
        SM.translateLineCol(FID, LineNumber, 1);
    if (LineStartLoc.isInvalid())
      return std::nullopt;
    llvm::Optional<llvm::MemoryBufferRef> BufferOpt = SM.getBufferOrNone(FID);
    if (!BufferOpt)
      return std::nullopt;
    llvm::MemoryBufferRef Buffer = *BufferOpt;
    const char *BufferStart = Buffer.getBufferStart();
    const char *BufferEnd = Buffer.getBufferEnd();
    unsigned LineStartOffset = SM.getFileOffset(LineStartLoc);
    if (BufferStart + LineStartOffset >= BufferEnd)
      return std::nullopt;
    const char *LineStartPtr = BufferStart + LineStartOffset;
    const char *LineEndPtr = LineStartPtr;
    while (LineEndPtr < BufferEnd && *LineEndPtr != '\n' &&
           *LineEndPtr != '\r') {
      LineEndPtr++;
    }
    llvm::StringRef LineText(LineStartPtr, LineEndPtr - LineStartPtr);
    return LineText.str();
  }

  void dumpLibraryFunction(const FunctionDecl *FD, const Expr *callExpr) {
    clang::SourceManager &SM = Instance.getSourceManager();
    clang::SourceLocation Loc = FD->getLocation(); // 获取函数声明的位置

    if (SM.isInSystemHeader(FD->getLocation()) ||
        SM.isInExternCSystemHeader(FD->getLocation())) {

      LibraryFunctionInfo Info;
      Info.Name = FD->getNameAsString();
      Info.QualifiedName = FD->getQualifiedNameAsString();

      // 使用 getPresumedLoc 来尝试获取更原始的文件位置
      clang::PresumedLoc PLoc = SM.getPresumedLoc(Loc);

      // 检查 PLoc 是否有效，并且确实是一个文件位置
      if (PLoc.isValid() && PLoc.getFilename()) {
        Info.HeaderPath = PLoc.getFilename(); // 获取文件名
      } else {
        // 如果 getPresumedLoc 也无法获取文件名，可以尝试回退到直接用
        // getLocation 或者记录为空，表示未能确定
        StringRef HeaderFile = SM.getFilename(Loc);
        Info.HeaderPath = HeaderFile.str();
        if (Info.HeaderPath.empty()) {
          // 在这里你可以记录一个特殊值或日志，表明未能获取头文件路径
          // llvm::errs() << "Warning: Could not retrieve header for: " <<
          // Info.QualifiedName << "\n";
          Info.HeaderPath = "unknown"; // 或者设置为其他默认值
        }
      }

      // StringRef HeaderFile = SM.getFilename(FD->getLocation());
      // Info.HeaderPath = HeaderFile.str();
      Info.ReturnType = FD->getReturnType().getAsString();
      for (const ParmVarDecl *Param : FD->parameters()) {
        Info.Parameters.push_back(Param->getType().getAsString());
      }

      // 获取规范声明的位置信息
      clang::SourceLocation DeclLoc = FD->getBeginLoc();

      // 确保位置有效且不在宏展开中（可选，但有时有用）
      if (DeclLoc.isValid() /* && !SM.isMacroArgExpansion(DeclLoc) */) {
        llvm::StringRef PresumedFile = SM.getFilename(DeclLoc);
        if (!PresumedFile.empty()) { // 文件名不能为空
          unsigned PresumedLine = SM.getPresumedLineNumber(DeclLoc);
          Info.Line = PresumedLine;

          // --- 新增：调用函数获取该行的源代码 ---
          std::optional<std::string> lineSourceText = getSourceTextForLine(
              Instance.getASTContext(), DeclLoc, PresumedLine);

          // --- 存储获取到的源代码行 ---
          if (lineSourceText) {
            Info.DeclareSourceLine =
                *lineSourceText; // 假设 Info.SourceLine 是
                                 // std::optional<std::string>
            // llvm::outs() << "DEBUG: Got source for " << Info.FilePath << ":"
            // << Info.Line << " -> " << *Info.SourceLine << "\n";
          } else {
            Info.DeclareSourceLine = std::nullopt; // 或者 Info.SourceLine = "";
                                                   // 根据你的 Info 结构设计
            llvm::errs() << "Warning: Failed to retrieve source text for line "
                         << PresumedLine << " in file " << PresumedFile << "\n";
          }

          std::optional<std::string> callExprSource =
              getSourceTextForExpr(Instance.getASTContext(), callExpr);
          Info.CallSourceLine = callExprSource;
        }
      }

      Info.QualifiedName =
          Info.HeaderPath + "::" + std::to_string(Info.Line) + "::" + Info.Name;
      if (ParsedLibraryFunction.find(Info.QualifiedName) !=
          ParsedLibraryFunction.end()) {
        return;
      }
      ParsedLibraryFunction.insert(Info.QualifiedName);

      // print info
      llvm::json::Object Entry{
          {"name", Info.Name},
          {"qualified_name", Info.QualifiedName},
          {"header_path", Info.HeaderPath},
          {"return_type", Info.ReturnType},
          {"parameters", llvm::json::Array(Info.Parameters)},
          {"lineno", Info.Line},
          {"declare_source_line", Info.DeclareSourceLine},
          {"call_source_line", Info.CallSourceLine}};

      std::error_code EC;
      llvm::raw_fd_ostream OS(
          library_path, EC, llvm::sys::fs::OF_Text | llvm::sys::fs::OF_Append);
      if (EC) {
        llvm::errs() << "Error writing output: " << EC.message() << "\n";
        return;
      }
      OS << llvm::json::Value(std::move(Entry));
      OS << "\n";
    }
  }

  std::optional<std::string> getSourceTextForExpr(clang::ASTContext &Ctx,
                                                  const clang::Expr *E) {
    if (!E) {
      return std::nullopt;
    }

    clang::SourceManager &SM = Ctx.getSourceManager();
    const clang::LangOptions &LO = Ctx.getLangOpts();

    clang::SourceRange exprRange = E->getSourceRange();
    if (exprRange.isInvalid()) {
      llvm::errs() << "Warning: Expression source range is invalid.\n";
      return std::nullopt;
    }

    // Use Lexer::getSourceText. It often works best with a CharSourceRange.
    // CharSourceRange::getTokenRange converts the SourceRange into a character
    // range.
    clang::CharSourceRange charRange =
        clang::CharSourceRange::getTokenRange(exprRange);

    // If the token range is invalid (e.g., because it spans macro boundaries),
    // try to get the character range corresponding to the spelling locations.
    if (charRange.isInvalid()) {
      clang::SourceLocation beginSpellingLoc =
          SM.getSpellingLoc(exprRange.getBegin());
      clang::SourceLocation endSpellingLoc =
          SM.getSpellingLoc(exprRange.getEnd());
      // Adjust end location to point to the end of the last token
      endSpellingLoc =
          clang::Lexer::getLocForEndOfToken(endSpellingLoc, 0, SM, LO);

      if (beginSpellingLoc.isValid() && endSpellingLoc.isValid()) {
        charRange = clang::CharSourceRange::getCharRange(beginSpellingLoc,
                                                         endSpellingLoc);
      }
      // If still invalid, we cannot get the text reliably
      if (charRange.isInvalid()) {
        llvm::errs() << "Warning: Cannot get valid CharSourceRange (token or "
                        "spelling) for Expression.\n";
        return std::nullopt;
      }
    }

    // Retrieve the source text as a StringRef
    llvm::StringRef sourceText = clang::Lexer::getSourceText(charRange, SM, LO);

    return sourceText.str(); // Convert to std::string
  }

  bool VisitFunctionDecl(FunctionDecl *FD) {
    // llvm::outs() << "Visiting function before check NULL: " << FD->getName() << "\n";
    if (!FD) {
      return true;
    }

    // llvm::outs() << "Visiting function before include: " << FD->getName() << "\n";

    clang::SourceManager &SourceManager = Instance.getSourceManager();
    if (SourceManager.isInSystemHeader(FD->getBeginLoc())) {
      return true;
    }

    // llvm::outs() << "Visiting function before cache: " << FD->getName() << "\n";

    // if (VisitedFDs.find(FD) != VisitedFDs.end())
    //   return true;
    // VisitedFDs.insert(FD);

    FD = FD->getDefinition() == nullptr ? FD : FD->getDefinition();

    // print some info to debug
    // llvm::outs() << "Visiting function: " << FD->getName() << "\n";

    std::ostringstream ostring;
    SourceRange sr = FD->getSourceRange();
    PresumedLoc begin = SourceManager.getPresumedLoc(sr.getBegin());
    PresumedLoc end = SourceManager.getPresumedLoc(sr.getEnd());

    ostring
        << "{\"return_type\": \""
        << QualType(
               FD->getReturnType().getTypePtr()->getUnqualifiedDesugaredType(),
               0)
               .getAsString()
        << "\""
        << ", \"funcname\": \"" << FD->getQualifiedNameAsString() << "\""
        << ", \"params\": \"";
    bool isFirst = true;
    for (auto item : FD->parameters()) {
      if (isFirst) {
        isFirst = false;
      } else {
        ostring << ",";
      }
      ostring << QualType(item->getOriginalType()
                              .getTypePtr()
                              ->getUnqualifiedDesugaredType(),
                          0)
                     .getAsString()
              << "@" << item->getNameAsString();
    }
    ostring << "\""
            << ", \"file\" :\"" << begin.getFilename() << "\""
            << ", \"begin\": [" << begin.getLine() << ", " << begin.getColumn()
            << "]"
            << ", \"end\": [" << end.getLine() << ", " << end.getColumn()
            << "]";

    bool isDef = FD->isThisDeclarationADefinition();
    ostring << ", \"is_definition\": " << (isDef ? "true" : "false");
    ostring << "}" << "\n";

    // dump the ostring to the `output` file first
    std::ofstream prototypesfile;
    prototypesfile.open(FunctionPrototypeFilePath, std::ios::app);
    if (prototypesfile.fail()) {
      llvm::errs() << "PrintFunctionVisitor::VisitFunctionDecl can't open!";
    }
    prototypesfile << ostring.str();
    prototypesfile.close();

    if (!isDef)
      return true;
    auto funcBody = FD->getBody();
    if (!funcBody)
      return true;

    StmtWorkList worklist;
    worklist.push(funcBody);

    while (!worklist.empty()) {
      auto currentStmt = worklist.pop();
      if (auto callExpr = dyn_cast<CallExpr>(currentStmt)) {
        auto CD = callExpr->getCalleeDecl();
        if (!CD)
          continue;
        if (auto CalleeFD = dyn_cast<FunctionDecl>(CD)) {
          std::ostringstream temp_stream = PrintCalleeDecl(CalleeFD, callExpr);
          ostring << temp_stream.str();
          dumpLibraryFunction(CalleeFD, callExpr);
        } else if (auto calleeFD = dyn_cast<VarDecl>(CD)) {
          std::ostringstream temp_stream =
              PrintIndirectDecl(calleeFD, callExpr, Instance);
          ostring << temp_stream.str();
          log_indirect_call(temp_stream.str());
        }
      }
      for (auto stmt : currentStmt->children()) {
        if (stmt) {
          worklist.push(stmt);
        }
      }
    }

    std::string result = ostring.str();
    std::ofstream file;
    file.open(direct_call_path, std::ios::app);
    file << result;
    file.close();

    return true;
  }
};

class PrintFunctionConsumer : public ASTConsumer {
  PrintFunctionVisitor Visitor;

public:
  explicit PrintFunctionConsumer(CompilerInstance &Instance,
                                 std::set<std::string> ParsedTemplates)
      : Visitor(Instance, ParsedTemplates) {}

  void HandleTranslationUnit(clang::ASTContext &Context) override {
    Visitor.TraverseDecl(Context.getTranslationUnitDecl());
  }
};

class PrintFunctionNamesAction : public PluginASTAction {
  std::set<std::string> ParsedTemplates;

protected:
  std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance &CI,
                                                 llvm::StringRef) override {
    return std::make_unique<PrintFunctionConsumer>(CI, ParsedTemplates);
  }

  bool ParseArgs(const CompilerInstance &CI,
                 const std::vector<std::string> &args) override {
    if (args.size() < 4) {
      llvm::errs() << "Lack log path!\n";
      return false;
    }
    direct_call_path = args[0];
    indirect_call_path = args[1];
    library_path = args[2];
    call_graph_output_file = args[3];
    FunctionPrototypeFilePath = args[4];
    return true;
  }
};

} // namespace

static FrontendPluginRegistry::Add<PrintFunctionNamesAction>
    X("extract-funcs", "Extract function prototypes from c/c++ files.");
