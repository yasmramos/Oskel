#include "native/method_table.h"

#include "native/lower.h"

namespace {

constexpr const char* kBuilderPrefix = "$class$methods$";

}  // namespace

bool writesRegister(const Instruction& ins, int reg) {
  switch (ins.op) {
    case OpCode::JMP:
    case OpCode::JMP_IF_FALSE:
    case OpCode::JMP_IF_TRUE:
    case OpCode::SETTABLE:
    case OpCode::RETURN:
    case OpCode::HALT:
      return false;
    case OpCode::ITER:
      return ins.a == reg || ins.d == reg || ins.e == reg;
    default:
      return ins.a == reg;
  }
}

std::unordered_set<std::size_t> jumpTargetIndices(const Bytecode& proto) {
  std::unordered_set<std::size_t> targets;
  for (const Instruction& instr : proto.code) {
    const bool isJump = instr.op == OpCode::JMP || instr.op == OpCode::JMP_IF_FALSE ||
                        instr.op == OpCode::JMP_IF_TRUE;
    if (!isJump) continue;
    if (instr.jump >= 0 && static_cast<std::size_t>(instr.jump) <= proto.code.size()) {
      targets.insert(static_cast<std::size_t>(instr.jump));
    }
  }
  return targets;
}

// The shared bound-method fusion analysis; `include/native/lower.h` documents
// the contract. `lowerInstruction` parks the receiver in R[a] instead of
// building a closure and hands it to `oskel_bound_call`.
std::vector<int> fusedMemberCalls(const Bytecode& proto,
                                  const std::unordered_set<std::size_t>& targets) {
  constexpr std::size_t kWindow = 32;
  std::vector<int> fused(proto.code.size() + 1, 0);
  for (std::size_t i = 0; i < proto.code.size(); ++i) {
    const Instruction& get = proto.code[i];
    if (get.op != OpCode::GETTABLE || get.c >= 0) {
      continue;
    }
    for (std::size_t j = i + 1; j < proto.code.size() && j <= i + kWindow; ++j) {
      if (targets.count(j) != 0) {
        break;  // control can enter the window
      }
      const Instruction& ins = proto.code[j];
      if (ins.op == OpCode::JMP || ins.op == OpCode::JMP_IF_FALSE ||
          ins.op == OpCode::JMP_IF_TRUE || ins.op == OpCode::RETURN || ins.op == OpCode::HALT) {
        break;  // control leaves the window
      }
      if (!writesRegister(ins, get.a)) {
        continue;
      }
      if (ins.op == OpCode::CALL && ins.a == get.a) {
        fused[i] = get.c;
        fused[j] = get.c;
      }
      break;  // R[a] was rewritten by something else
    }
  }
  return fused;
}

bool analyzeMethodBuilder(const Bytecode& proto, MethodTableShape& out) {
  out = MethodTableShape{};
  if (proto.name.rfind(kBuilderPrefix, 0) != 0) return false;
  if (proto.numParams != 1 || proto.variadic || !proto.upvalues.empty()) return false;

  int tableReg = -1;
  std::vector<std::pair<std::string, const Bytecode*>> methods;
  for (std::size_t i = 0; i < proto.code.size(); ++i) {
    const Instruction& in = proto.code[i];
    switch (in.op) {
      case OpCode::NEWTABLE:
        if (tableReg != -1 || in.c != 1) return false;
        tableReg = in.a;
        break;
      case OpCode::CALL:
      case OpCode::GETGLOBAL:
      case OpCode::GETTABLE:
      case OpCode::SETGLOBAL:
      case OpCode::GETUPVAL:
      case OpCode::SETUPVAL:
        return false;
      case OpCode::CLOSURE: {
        if (i + 1 >= proto.code.size() || tableReg == -1) return false;
        const Instruction& store = proto.code[i + 1];
        if (store.op != OpCode::SETTABLE || store.a != in.a || store.b != tableReg ||
            store.c >= 0) {
          return false;
        }
        if (in.b < 0 || static_cast<std::size_t>(in.b) >= proto.children.size()) return false;
        const Bytecode* method = proto.children[static_cast<std::size_t>(in.b)].get();
        if (method == nullptr || method->variadic || method->upvalues.size() != 1 ||
            !method->upvalues[0].inParentLocal || method->upvalues[0].index != 0) {
          return false;
        }
        const Value& key = proto.constants.at(static_cast<std::size_t>(-store.c - 1));
        if (!key.isStr()) return false;
        methods.emplace_back(key.asStr(), method);
        ++i;  // the paired SETTABLE
        break;
      }
      case OpCode::DECLLOCAL:
      case OpCode::SETLOCAL:
      case OpCode::GETLOCAL:
      case OpCode::MOVE:
      case OpCode::LOADK:
      case OpCode::RETURN:
      case OpCode::HALT:
        break;
      default:
        return false;
    }
  }
  if (tableReg == -1 || methods.size() != proto.children.size()) return false;
  // A nested closure inside a method body may capture the method's own locals
  // and its `self`, but nothing past the builder's own upvalue window.
  for (const auto& entry : methods) {
    for (const std::shared_ptr<Bytecode>& child : entry.second->children) {
      if (!child) continue;
      for (const UpvalDesc& desc : child->upvalues) {
        if (!desc.inParentLocal && desc.index > 0) return false;
      }
    }
  }
  out.className = proto.name.substr(std::string(kBuilderPrefix).size());
  out.methods = std::move(methods);
  return true;
}

std::unordered_set<std::string> memberNamesReadAsValue(const Bytecode& chunk) {
  std::unordered_set<std::string> names;
  std::vector<const Bytecode*> pending{&chunk};
  while (!pending.empty()) {
    const Bytecode* proto = pending.back();
    pending.pop_back();
    const std::unordered_set<std::size_t> targets = jumpTargetIndices(*proto);
    const std::vector<int> fused = fusedMemberCalls(*proto, targets);
    for (std::size_t i = 0; i < proto->code.size(); ++i) {
      const Instruction& in = proto->code[i];
      if (in.op != OpCode::GETTABLE || in.c >= 0 || fused[i] != 0) continue;
      const Value& key = proto->constants.at(static_cast<std::size_t>(-in.c - 1));
      if (key.isStr()) names.insert(key.asStr());
    }
    for (const std::shared_ptr<Bytecode>& child : proto->children) {
      if (child) pending.push_back(child.get());
    }
  }
  return names;
}

bool isShareableTable(const MethodTableShape& shape,
                      const std::unordered_set<std::string>& readAsValue) {
  for (const auto& entry : shape.methods) {
    if (entry.first.rfind("$", 0) == 0 || readAsValue.count(entry.first) != 0) return false;
  }
  return true;
}

std::unordered_set<std::string> parentMethodBuilders(const Bytecode& chunk) {
  std::unordered_set<std::string> parents;
  std::vector<const Bytecode*> pending{&chunk};
  while (!pending.empty()) {
    const Bytecode* proto = pending.back();
    pending.pop_back();
    if (proto->name.rfind(kBuilderPrefix, 0) == 0) {
      for (const Instruction& in : proto->code) {
        std::string name;
        if (in.op == OpCode::GETGLOBAL && in.b >= 0 &&
            static_cast<std::size_t>(in.b) < proto->constants.size()) {
          const Value& v = proto->constants[static_cast<std::size_t>(in.b)];
          if (v.isStr()) name = v.asStr();
        } else if (in.op == OpCode::GETTABLE && in.c < 0) {
          const Value& v = proto->constants.at(static_cast<std::size_t>(-in.c - 1));
          if (v.isStr()) name = v.asStr();
        }
        if (name.rfind(kBuilderPrefix, 0) == 0 && name != proto->name) parents.insert(name);
      }
    }
    for (const std::shared_ptr<Bytecode>& child : proto->children) {
      if (child) pending.push_back(child.get());
    }
  }
  return parents;
}
