#include "llvm/ADT/APFloat.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace llvm;

enum Token {
  tok_eof = -1,
  tok_select = -2,
  tok_from = -3,
  tok_where = -4,
  tok_as = -5,
  tok_identifier = -6,
  tok_int = -7,
  tok_float = -8,
};

static std::string IdentifierStr;
static int64_t IntVal;
static double FloatVal;
static bool NumIsFloat;

static int gettok() {
  static int LastChar = ' ';

  while (isspace(LastChar))
    LastChar = getchar();

  if (isalpha(LastChar) || LastChar == '_') {
    IdentifierStr = LastChar;
    while (isalnum((LastChar = getchar())) || LastChar == '_')
      IdentifierStr += LastChar;

    if (IdentifierStr == "SELECT" || IdentifierStr == "select")
      return tok_select;
    if (IdentifierStr == "FROM" || IdentifierStr == "from")
      return tok_from;
    if (IdentifierStr == "WHERE" || IdentifierStr == "where")
      return tok_where;
    if (IdentifierStr == "AS" || IdentifierStr == "as")
      return tok_as;
    return tok_identifier;
  }

  if (isdigit(LastChar) || (LastChar == '.' && isdigit(LastChar = getchar()))) {
    std::string NumStr;
    bool HasDot = false;
    while (isdigit(LastChar) || LastChar == '.') {
      if (LastChar == '.')
        HasDot = true;
      NumStr += LastChar;
      LastChar = getchar();
    }

    if (HasDot) {
      FloatVal = strtod(NumStr.c_str(), nullptr);
      NumIsFloat = true;
      return tok_float;
    } else {
      IntVal = strtoll(NumStr.c_str(), nullptr, 10);
      NumIsFloat = false;
      return tok_int;
    }
  }

  if (LastChar == '#') {
    do
      LastChar = getchar();
    while (LastChar != EOF && LastChar != '\n' && LastChar != '\r');

    if (LastChar != EOF)
      return gettok();
  }

  if (LastChar == EOF)
    return tok_eof;

  int ThisChar = LastChar;
  LastChar = getchar();
  return ThisChar;
}

struct ColumnDef {
  std::string Name;
  bool IsFloat;
};

static std::map<std::string, std::vector<ColumnDef>> TableSchemas = {
    {"table",
     {{"a", false}, {"b", true}, {"c", false}, {"d", true},
      {"x", false}, {"y", true}, {"z", false}, {"e", true}}}};

class ExprAST {
public:
  virtual ~ExprAST() = default;
  virtual Type *getType() = 0;
  virtual Value *codegen() = 0;
};

class NumberExprAST : public ExprAST {
  int64_t IntVal;
  double FloatVal;
  bool IsFloat;

public:
  NumberExprAST(int64_t V) : IntVal(V), FloatVal(0), IsFloat(false) {}
  NumberExprAST(double V) : IntVal(0), FloatVal(V), IsFloat(true) {}
  Type *getType() override;
  Value *codegen() override;
};

class VariableExprAST : public ExprAST {
  std::string Name;

public:
  VariableExprAST(const std::string &Name) : Name(Name) {}
  const std::string &getName() const { return Name; }
  Type *getType() override;
  Value *codegen() override;
};

class BinaryExprAST : public ExprAST {
  char Op;
  std::unique_ptr<ExprAST> LHS, RHS;

public:
  BinaryExprAST(char Op, std::unique_ptr<ExprAST> LHS,
                std::unique_ptr<ExprAST> RHS)
      : Op(Op), LHS(std::move(LHS)), RHS(std::move(RHS)) {}
  Type *getType() override;
  Value *codegen() override;
};

class SelectItem {
public:
  std::unique_ptr<ExprAST> Expr;
  std::string Alias;
  SelectItem(std::unique_ptr<ExprAST> E, std::string A)
      : Expr(std::move(E)), Alias(std::move(A)) {}
};

class SelectStmtAST {
public:
  std::vector<std::unique_ptr<SelectItem>> Items;
  std::string TableName;
  std::unique_ptr<ExprAST> WhereCond;
  SelectStmtAST(std::vector<std::unique_ptr<SelectItem>> I, std::string T,
                std::unique_ptr<ExprAST> W)
      : Items(std::move(I)), TableName(std::move(T)),
        WhereCond(std::move(W)) {}
  Function *codegen();
};

static int CurTok;
static int getNextToken() { return CurTok = gettok(); }

static std::unique_ptr<LLVMContext> TheContext;
static std::unique_ptr<Module> TheModule;
static std::unique_ptr<IRBuilder<>> Builder;
static std::map<std::string, AllocaInst *> NamedValues;
static std::vector<ColumnDef> *ActiveSchema = nullptr;

Value *LogErrorV(const char *Str) {
  fprintf(stderr, "Error: %s\n", Str);
  return nullptr;
}

static Type *getIntTy() { return Type::getInt64Ty(*TheContext); }
static Type *getFloatTy() { return Type::getDoubleTy(*TheContext); }
static Type *getBoolTy() { return Type::getInt1Ty(*TheContext); }

static std::unique_ptr<ExprAST> ParseExpression();

static std::unique_ptr<ExprAST> ParseIntExpr() {
  auto Result = std::make_unique<NumberExprAST>(IntVal);
  getNextToken();
  return std::move(Result);
}

static std::unique_ptr<ExprAST> ParseFloatExpr() {
  auto Result = std::make_unique<NumberExprAST>(FloatVal);
  getNextToken();
  return std::move(Result);
}

static std::unique_ptr<ExprAST> ParseParenExpr() {
  getNextToken();
  auto V = ParseExpression();
  if (!V)
    return nullptr;
  if (CurTok != ')')
    return LogErrorV("expected ')'"), nullptr;
  getNextToken();
  return V;
}

static std::unique_ptr<ExprAST> ParseIdentifierExpr() {
  std::string IdName = IdentifierStr;
  getNextToken();
  return std::make_unique<VariableExprAST>(IdName);
}

static std::unique_ptr<ExprAST> ParsePrimary() {
  switch (CurTok) {
  default:
    return LogErrorV("unknown token when expecting an expression"), nullptr;
  case tok_identifier:
    return ParseIdentifierExpr();
  case tok_int:
    return ParseIntExpr();
  case tok_float:
    return ParseFloatExpr();
  case '(':
    return ParseParenExpr();
  }
}

static int GetTokPrecedence() {
  switch (CurTok) {
  case '<':
  case '>':
  case '=':
    return 10;
  case '+':
  case '-':
    return 20;
  case '*':
  case '/':
    return 40;
  default:
    return -1;
  }
}

static std::unique_ptr<ExprAST> ParseBinOpRHS(int ExprPrec,
                                              std::unique_ptr<ExprAST> LHS) {
  while (true) {
    int TokPrec = GetTokPrecedence();
    if (TokPrec < ExprPrec)
      return LHS;

    int BinOp = CurTok;
    getNextToken();

    auto RHS = ParsePrimary();
    if (!RHS)
      return nullptr;

    int NextPrec = GetTokPrecedence();
    if (TokPrec < NextPrec) {
      RHS = ParseBinOpRHS(TokPrec + 1, std::move(RHS));
      if (!RHS)
        return nullptr;
    }

    LHS = std::make_unique<BinaryExprAST>(BinOp, std::move(LHS),
                                          std::move(RHS));
  }
}

static std::unique_ptr<ExprAST> ParseExpression() {
  auto LHS = ParsePrimary();
  if (!LHS)
    return nullptr;
  return ParseBinOpRHS(0, std::move(LHS));
}

static std::unique_ptr<SelectStmtAST> ParseSelectStmt() {
  if (CurTok != tok_select)
    return LogErrorV("expected SELECT"), nullptr;
  getNextToken();

  std::vector<std::unique_ptr<SelectItem>> Items;
  while (true) {
    auto E = ParseExpression();
    if (!E)
      return nullptr;
    std::string Alias;
    if (CurTok == tok_as) {
      getNextToken();
      if (CurTok != tok_identifier)
        return LogErrorV("expected identifier after AS"), nullptr;
      Alias = IdentifierStr;
      getNextToken();
    }
    Items.push_back(std::make_unique<SelectItem>(std::move(E), Alias));
    if (CurTok != ',')
      break;
    getNextToken();
  }

  if (CurTok != tok_from)
    return LogErrorV("expected FROM"), nullptr;
  getNextToken();

  if (CurTok != tok_identifier)
    return LogErrorV("expected table name"), nullptr;
  std::string TableName = IdentifierStr;
  getNextToken();

  std::unique_ptr<ExprAST> WhereCond;
  if (CurTok == tok_where) {
    getNextToken();
    WhereCond = ParseExpression();
    if (!WhereCond)
      return nullptr;
  }

  return std::make_unique<SelectStmtAST>(std::move(Items), TableName,
                                         std::move(WhereCond));
}

Type *NumberExprAST::getType() {
  return IsFloat ? getFloatTy() : getIntTy();
}

Value *NumberExprAST::codegen() {
  if (IsFloat)
    return ConstantFP::get(*TheContext, APFloat(FloatVal));
  return ConstantInt::get(*TheContext, APInt(64, IntVal, true));
}

static ColumnDef *findColumn(const std::string &Name) {
  if (!ActiveSchema)
    return nullptr;
  for (auto &Col : *ActiveSchema) {
    if (Col.Name == Name)
      return &Col;
  }
  return nullptr;
}

Type *VariableExprAST::getType() {
  ColumnDef *Col = findColumn(Name);
  if (!Col) {
    if (!NamedValues.count(Name))
      return nullptr;
    return NamedValues[Name]->getAllocatedType();
  }
  return Col->IsFloat ? getFloatTy() : getIntTy();
}

Value *VariableExprAST::codegen() {
  AllocaInst *A = NamedValues[Name];
  if (!A) {
    std::string Err = "unknown variable name: " + Name;
    return LogErrorV(Err.c_str());
  }
  return Builder->CreateLoad(A->getAllocatedType(), A, Name.c_str());
}

Type *BinaryExprAST::getType() {
  if (Op == '<' || Op == '>' || Op == '=')
    return getBoolTy();

  Type *LT = LHS->getType();
  Type *RT = RHS->getType();
  if (!LT || !RT)
    return nullptr;

  if (LT->isDoubleTy() || RT->isDoubleTy())
    return getFloatTy();
  return getIntTy();
}

static Value *promoteToFloat(Value *V, const Twine &Name) {
  Type *Ty = V->getType();
  if (Ty->isDoubleTy())
    return V;
  if (Ty->isIntegerTy())
    return Builder->CreateSIToFP(V, getFloatTy(), Name);
  return V;
}

Value *BinaryExprAST::codegen() {
  Type *ResultTy = getType();
  if (!ResultTy)
    return nullptr;

  if (Op == '<' || Op == '>' || Op == '=') {
    Value *L = LHS->codegen();
    Value *R = RHS->codegen();
    if (!L || !R)
      return nullptr;

    Type *LT = L->getType();
    Type *RT = R->getType();

    if (LT->isDoubleTy() || RT->isDoubleTy()) {
      L = promoteToFloat(L, "lhs_promote");
      R = promoteToFloat(R, "rhs_promote");
      switch (Op) {
      case '<':
        return Builder->CreateFCmpOLT(L, R, "cmptmp");
      case '>':
        return Builder->CreateFCmpOGT(L, R, "cmptmp");
      case '=':
        return Builder->CreateFCmpOEQ(L, R, "cmptmp");
      }
    } else {
      switch (Op) {
      case '<':
        return Builder->CreateICmpSLT(L, R, "cmptmp");
      case '>':
        return Builder->CreateICmpSGT(L, R, "cmptmp");
      case '=':
        return Builder->CreateICmpEQ(L, R, "cmptmp");
      }
    }
    return nullptr;
  }

  bool ResultIsFloat = ResultTy->isDoubleTy();

  Value *L = LHS->codegen();
  Value *R = RHS->codegen();
  if (!L || !R)
    return nullptr;

  if (ResultIsFloat) {
    L = promoteToFloat(L, "lhs_promote");
    R = promoteToFloat(R, "rhs_promote");
  }

  if (ResultIsFloat) {
    switch (Op) {
    case '+':
      return Builder->CreateFAdd(L, R, "addtmp");
    case '-':
      return Builder->CreateFSub(L, R, "subtmp");
    case '*':
      return Builder->CreateFMul(L, R, "multmp");
    case '/':
      return Builder->CreateFDiv(L, R, "divtmp");
    }
  } else {
    switch (Op) {
    case '+':
      return Builder->CreateAdd(L, R, "addtmp");
    case '-':
      return Builder->CreateSub(L, R, "subtmp");
    case '*':
      return Builder->CreateMul(L, R, "multmp");
    case '/':
      return Builder->CreateSDiv(L, R, "divtmp");
    }
  }
  return LogErrorV("invalid binary operator");
}

static AllocaInst *CreateEntryBlockAlloca(Function *TheFunction,
                                          Type *Ty,
                                          const std::string &VarName) {
  IRBuilder<> TmpB(&TheFunction->getEntryBlock(),
                   TheFunction->getEntryBlock().begin());
  return TmpB.CreateAlloca(Ty, nullptr, VarName.c_str());
}

Function *SelectStmtAST::codegen() {
  auto It = TableSchemas.find(TableName);
  if (It == TableSchemas.end()) {
    std::string Err = "unknown table: " + TableName;
    return (Function *)LogErrorV(Err.c_str());
  }
  ActiveSchema = &It->second;

  std::vector<Type *> ArgTypes;
  for (auto &Col : *ActiveSchema) {
    ArgTypes.push_back(Col.IsFloat ? getFloatTy() : getIntTy());
  }

  Type *RetTy = Items.empty() ? getFloatTy() : Items[0]->Expr->getType();
  if (!RetTy)
    RetTy = getFloatTy();

  FunctionType *FT = FunctionType::get(RetTy, ArgTypes, false);

  std::string FnName = "query_" + TableName;
  Function *F =
      Function::Create(FT, Function::ExternalLinkage, FnName, *TheModule);

  unsigned Idx = 0;
  for (auto &Arg : F->args()) {
    Arg.setName((*ActiveSchema)[Idx].Name);
    ++Idx;
  }

  BasicBlock *EntryBB = BasicBlock::Create(*TheContext, "entry", F);
  Builder->SetInsertPoint(EntryBB);

  NamedValues.clear();
  Idx = 0;
  for (auto &Arg : F->args()) {
    Type *Ty = (*ActiveSchema)[Idx].IsFloat ? getFloatTy() : getIntTy();
    AllocaInst *Alloca =
        CreateEntryBlockAlloca(F, Ty, (*ActiveSchema)[Idx].Name);
    Builder->CreateStore(&Arg, Alloca);
    NamedValues[(*ActiveSchema)[Idx].Name] = Alloca;
    ++Idx;
  }

  if (WhereCond) {
    Value *CondVal = WhereCond->codegen();
    if (!CondVal) {
      F->eraseFromParent();
      return nullptr;
    }

    if (!CondVal->getType()->isIntegerTy(1)) {
      if (CondVal->getType()->isDoubleTy()) {
        CondVal = Builder->CreateFCmpONE(
            CondVal, ConstantFP::getNullValue(getFloatTy()), "where_cond");
      } else {
        CondVal = Builder->CreateICmpNE(
            CondVal, ConstantInt::getNullValue(CondVal->getType()),
            "where_cond");
      }
    }

    BasicBlock *ThenBB = BasicBlock::Create(*TheContext, "then", F);
    BasicBlock *ElseBB = BasicBlock::Create(*TheContext, "else", F);

    Builder->CreateCondBr(CondVal, ThenBB, ElseBB);

    Builder->SetInsertPoint(ThenBB);
    Value *ThenRetVal = Items[0]->Expr->codegen();
    if (!ThenRetVal) {
      F->eraseFromParent();
      return nullptr;
    }
    for (size_t i = 1; i < Items.size(); ++i) {
      Value *V = Items[i]->Expr->codegen();
      if (!V) {
        F->eraseFromParent();
        return nullptr;
      }
      std::string GVName = Items[i]->Alias.empty()
                               ? ("col" + std::to_string(i))
                               : Items[i]->Alias;
      Type *ItemTy = Items[i]->Expr->getType();
      GlobalVariable *GV = TheModule->getNamedGlobal(GVName);
      if (!GV) {
        GV = new GlobalVariable(*TheModule, ItemTy, false,
                                GlobalValue::InternalLinkage,
                                Constant::getNullValue(ItemTy), GVName);
      }
      Builder->CreateStore(V, GV);
    }
    Builder->CreateRet(ThenRetVal);

    Builder->SetInsertPoint(ElseBB);
    for (size_t i = 1; i < Items.size(); ++i) {
      std::string GVName = Items[i]->Alias.empty()
                               ? ("col" + std::to_string(i))
                               : Items[i]->Alias;
      Type *ItemTy = Items[i]->Expr->getType();
      GlobalVariable *GV = TheModule->getNamedGlobal(GVName);
      if (!GV) {
        GV = new GlobalVariable(*TheModule, ItemTy, false,
                                GlobalValue::InternalLinkage,
                                Constant::getNullValue(ItemTy), GVName);
      }
      Builder->CreateStore(Constant::getNullValue(ItemTy), GV);
    }
    Builder->CreateRet(Constant::getNullValue(RetTy));
  } else {
    Value *RetVal = Items[0]->Expr->codegen();
    if (!RetVal) {
      F->eraseFromParent();
      return nullptr;
    }

    for (size_t i = 1; i < Items.size(); ++i) {
      Value *V = Items[i]->Expr->codegen();
      if (!V) {
        F->eraseFromParent();
        return nullptr;
      }
      std::string GVName = Items[i]->Alias.empty()
                               ? ("col" + std::to_string(i))
                               : Items[i]->Alias;
      Type *ItemTy = Items[i]->Expr->getType();
      GlobalVariable *GV = TheModule->getNamedGlobal(GVName);
      if (!GV) {
        GV = new GlobalVariable(*TheModule, ItemTy, false,
                                GlobalValue::InternalLinkage,
                                Constant::getNullValue(ItemTy), GVName);
      }
      Builder->CreateStore(V, GV);
    }

    Builder->CreateRet(RetVal);
  }

  verifyFunction(*F);
  return F;
}

int main() {
  TheContext = std::make_unique<LLVMContext>();
  TheModule = std::make_unique<Module>("SimpleSQLJIT", *TheContext);
  Builder = std::make_unique<IRBuilder<>>(*TheContext);

  fprintf(stderr, "Simple SQL> ");
  getNextToken();

  auto S = ParseSelectStmt();
  if (!S) {
    fprintf(stderr, "Parse error\n");
    return 1;
  }

  Function *F = S->codegen();
  if (!F) {
    fprintf(stderr, "Codegen error\n");
    return 1;
  }

  TheModule->print(outs(), nullptr);
  return 0;
}
