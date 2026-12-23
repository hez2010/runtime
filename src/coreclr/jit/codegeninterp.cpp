// Licensed to the .NET Foundation under one or more agreements.
// The .NET Foundation licenses this file to you under the MIT license.

#include "jitpch.h"
#ifdef _MSC_VER
#pragma hdrstop
#endif

#include "../interpreter/inc/interpcodegen.h"

// The interpreter consumes explicit three-address instructions. At the end of
// rationalization LIR already gives us the evaluation order, and every operand
// is a previous node in the same block. Keep JIT locals distinct from these
// values: a store between a load and its use must not change the loaded value.
namespace
{
// clang-format off
InterpType interpType(var_types type)
{
    switch (genActualType(type))
    {
        case TYP_INT:    return InterpTypeI4;
        case TYP_LONG:   return InterpTypeI8;
        case TYP_FLOAT:  return InterpTypeR4;
        case TYP_DOUBLE: return InterpTypeR8;
        case TYP_REF:    return InterpTypeO;
        case TYP_BYREF:  return InterpTypeByRef;
        default:         return InterpTypeVoid;
    }
}

InterpOpcode moveOpcode(var_types type)
{
    switch (type)
    {
        case TYP_BYTE:   return INTOP_MOV_I4_I1;
        case TYP_UBYTE:  return INTOP_MOV_I4_U1;
        case TYP_SHORT:  return INTOP_MOV_I4_I2;
        case TYP_USHORT: return INTOP_MOV_I4_U2;
        default:         return genTypeSize(type) == 8 ? INTOP_MOV_8 : INTOP_MOV_4;
    }
}

InterpOpcode castOpcode(GenTreeCast* cast)
{
    if (cast->gtOverflow())
        return INTOP_LAST;

    var_types src = genActualType(cast->CastOp()->TypeGet());
    var_types dst = cast->CastToType();
    if (varTypeIsIntegral(src))
    {
        switch (dst)
        {
            case TYP_INT:
            case TYP_UINT:
            case TYP_BYTE:
            case TYP_UBYTE:
            case TYP_SHORT:
            case TYP_USHORT:
                return moveOpcode(dst);
            case TYP_LONG:
            case TYP_ULONG:
                return src == TYP_LONG ? INTOP_MOV_8 : (cast->IsUnsigned() ? INTOP_CONV_I8_U4 : INTOP_CONV_I8_I4);
            case TYP_FLOAT:
                if (cast->IsUnsigned())
                    return src == TYP_LONG ? INTOP_CONV_R4_UN_I8 : INTOP_CONV_R4_UN_I4;
                return src == TYP_LONG ? INTOP_CONV_R4_I8 : INTOP_CONV_R4_I4;
            case TYP_DOUBLE:
                if (cast->IsUnsigned())
                    return src == TYP_LONG ? INTOP_CONV_R8_UN_I8 : INTOP_CONV_R8_UN_I4;
                return src == TYP_LONG ? INTOP_CONV_R8_I8 : INTOP_CONV_R8_I4;
            default:
                return INTOP_LAST;
        }
    }
    if (src == TYP_FLOAT && dst == TYP_DOUBLE)
        return INTOP_CONV_R8_R4;
    if (src == TYP_DOUBLE && dst == TYP_FLOAT)
        return INTOP_CONV_R4_R8;
    return INTOP_LAST;
}

InterpOpcode indirOpcode(var_types type, bool store)
{
    switch (type)
    {
        case TYP_BYTE:   return store ? INTOP_STIND_I1 : INTOP_LDIND_I1;
        case TYP_UBYTE:  return store ? INTOP_STIND_U1 : INTOP_LDIND_U1;
        case TYP_SHORT:  return store ? INTOP_STIND_I2 : INTOP_LDIND_I2;
        case TYP_USHORT: return store ? INTOP_STIND_U2 : INTOP_LDIND_U2;
        case TYP_INT:    return store ? INTOP_STIND_I4 : INTOP_LDIND_I4;
        case TYP_LONG:   return store ? INTOP_STIND_I8 : INTOP_LDIND_I8;
        case TYP_FLOAT:  return store ? INTOP_STIND_R4 : INTOP_LDIND_R4;
        case TYP_DOUBLE: return store ? INTOP_STIND_R8 : INTOP_LDIND_R8;
        case TYP_REF:    return store ? INTOP_STIND_O : indirOpcode(TYP_I_IMPL, false);
        default:         return INTOP_LAST;
    }
}

// The numeric families in intops.def have the order I4, I8, R4, R8.
InterpOpcode numericOpcode(InterpOpcode first, var_types type)
{
    switch (type)
    {
        case TYP_INT:    return first;
        case TYP_LONG:   return static_cast<InterpOpcode>(first + 1);
        case TYP_FLOAT:  return static_cast<InterpOpcode>(first + 2);
        case TYP_DOUBLE: return static_cast<InterpOpcode>(first + 3);
        default:         return INTOP_LAST;
    }
}

InterpOpcode binaryOpcode(GenTree* node, bool* invert)
{
    var_types type = genActualType(node->gtGetOp1()->TypeGet());
    if (node->OperIsCompare())
    {
        if (varTypeIsGC(type))
            type = TYP_I_IMPL;

        // LE/GE use the complement of GT/LT. For floating point comparisons
        // complement the unordered result as well as the ordered relation.
        *invert = node->OperIs(GT_NE, GT_LE, GT_GE);
        bool un = node->IsUnsigned();
        if (varTypeIsFloating(type))
        {
            un = ((node->gtFlags & GTF_RELOP_NAN_UN) != 0) != *invert;
            if (node->OperIs(GT_EQ, GT_NE) && un)
                return INTOP_LAST;
        }
        if (node->OperIs(GT_EQ, GT_NE))
            return numericOpcode(INTOP_CEQ_I4, type);
        if (node->OperIs(GT_LT, GT_GE))
            return numericOpcode(un ? INTOP_CLT_UN_I4 : INTOP_CLT_I4, type);
        return numericOpcode(un ? INTOP_CGT_UN_I4 : INTOP_CGT_I4, type);
    }

    // Reject widening operations and address arithmetic. Their result does
    // not have the representation selected by the first operand.
    if (type != genActualType(node->TypeGet()))
        return INTOP_LAST;

    if (node->OperIs(GT_ADD, GT_SUB, GT_MUL) && node->gtOverflow())
    {
        InterpOpcode op;
        if (node->OperIs(GT_ADD))
            op = node->IsUnsigned() ? INTOP_ADD_OVF_UN_I4 : INTOP_ADD_OVF_I4;
        else if (node->OperIs(GT_SUB))
            op = node->IsUnsigned() ? INTOP_SUB_OVF_UN_I4 : INTOP_SUB_OVF_I4;
        else
            op = node->IsUnsigned() ? INTOP_MUL_OVF_UN_I4 : INTOP_MUL_OVF_I4;
        return varTypeIsIntegral(type) ? numericOpcode(op, type) : INTOP_LAST;
    }

    switch (node->OperGet())
    {
        case GT_ADD: return numericOpcode(INTOP_ADD_I4, type);
        case GT_SUB: return numericOpcode(INTOP_SUB_I4, type);
        case GT_MUL: return numericOpcode(INTOP_MUL_I4, type);
        case GT_DIV: return numericOpcode(INTOP_DIV_I4, type);
        case GT_MOD: return numericOpcode(INTOP_REM_I4, type);
        default:     break;
    }

    if (!varTypeIsIntegral(type))
        return INTOP_LAST;
    switch (node->OperGet())
    {
        case GT_UDIV: return numericOpcode(INTOP_DIV_UN_I4, type);
        case GT_UMOD: return numericOpcode(INTOP_REM_UN_I4, type);
        case GT_AND:  return numericOpcode(INTOP_AND_I4, type);
        case GT_OR:   return numericOpcode(INTOP_OR_I4, type);
        case GT_XOR:  return numericOpcode(INTOP_XOR_I4, type);
        case GT_LSH:  return numericOpcode(INTOP_SHL_I4, type);
        case GT_RSH:  return numericOpcode(INTOP_SHR_I4, type);
        case GT_RSZ:  return numericOpcode(INTOP_SHR_UN_I4, type);
        default:      return INTOP_LAST;
    }
}

// clang-format on

struct LocalInfo
{
    int  var;
    bool stored;
};

struct BlockInfo
{
    InterpBasicBlock* target;
    bool              needsPoll;
};

class InterpCodeGen
{
    Compiler*                                            m_compiler;
    IInterpIRBuilder*                                    m_ir;
    BlockInfo*                                           m_blocks;
    LocalInfo*                                           m_locals;
    JitHashTable<GenTree*, JitPtrKeyFuncs<GenTree>, int> m_values;

    int Value(GenTree* node)
    {
        int* var = m_values.LookupPointer(node);
        return var != nullptr ? *var : -1;
    }

    void Define(GenTree* node, InterpInst* ins)
    {
        int dest = m_ir->NewVar(interpType(node->TypeGet()));
        ins->SetDVar(dest);
        m_values.Set(node, dest);
    }

    void Jump(BasicBlock* target)
    {
        m_ir->Emit(INTOP_BR)->info.pTargetBB = m_blocks[target->bbNum].target;
    }

    bool EmitBlock(BasicBlock* block);
    bool EmitTerminator(BasicBlock* block, GenTree* node);
    bool EmitNode(GenTree* node);
    bool EmitLocal(GenTree* node);
    bool EmitCall(GenTreeCall* call);
    bool EmitSelect(GenTreeConditional* select);

public:
    InterpCodeGen(Compiler* compiler, IInterpIRBuilder* builder)
        : m_compiler(compiler)
        , m_ir(builder)
        , m_values(compiler->getAllocator(CMK_Codegen))
    {
    }

    bool Generate();
};

bool InterpCodeGen::Generate()
{
    m_blocks = new (m_compiler, CMK_Codegen) BlockInfo[m_compiler->fgBBNumMax + 1]{};
    m_locals = m_compiler->lvaCount == 0 ? nullptr : new (m_compiler, CMK_Codegen) LocalInfo[m_compiler->lvaCount]{};
    for (unsigned i = 0; i < m_compiler->lvaCount; i++)
        m_locals[i].var = (i < m_compiler->info.compILlocalsCount) ? static_cast<int>(i) : -1;

    // Derive backedges from the actual layout after optimization. This also
    // covers self edges and switches, including irreducible control flow.
    for (BasicBlock* block : m_compiler->Blocks())
    {
        if (!block->KindIs(BBJ_ALWAYS, BBJ_COND, BBJ_SWITCH, BBJ_RETURN))
            return false;
        BlockInfo& current = m_blocks[block->bbNum];
        current.target     = m_ir->NewBlock(static_cast<int32_t>(block->bbCodeOffs));
        for (GenTree* node : LIR::AsRange(block))
        {
            if (node->OperIs(GT_STORE_LCL_VAR, GT_LCL_ADDR))
                m_locals[node->AsLclVarCommon()->GetLclNum()].stored = true;
        }
        for (unsigned i = 0, n = block->NumSucc(); i < n; i++)
        {
            BlockInfo& succ = m_blocks[block->GetSucc(i)->bbNum];
            if (succ.target != nullptr)
                succ.needsPoll = true;
        }
    }

    for (BasicBlock* block : m_compiler->Blocks())
    {
        if (!EmitBlock(block))
            return false;
    }
    return true;
}

bool InterpCodeGen::EmitBlock(BasicBlock* block)
{
    BlockInfo& current = m_blocks[block->bbNum];
    m_ir->StartBlock(current.target);
    if (current.needsPoll)
        m_ir->Emit(INTOP_SAFEPOINT);

    GenTree* terminator = nullptr;
    for (GenTree* node : LIR::AsRange(block))
    {
        if (node->OperIs(GT_IL_OFFSET))
        {
            DebugInfo root = node->AsILOffset()->gtStmtDI.GetRoot();
            if (root.IsValid())
            {
                ILLocation loc = root.GetLocation();
                m_ir->SetILOffset(loc.GetOffset(), (loc.GetSourceTypes() & ICorDebugInfo::STACK_EMPTY) != 0);
            }
            continue;
        }
        if (node->OperIs(GT_NOP))
            continue;

        if (terminator != nullptr)
            return false;
        if (node->OperIs(GT_JTRUE, GT_SWITCH, GT_RETURN))
            terminator = node;
        else if (!EmitNode(node))
        {
            JITDUMP("Unsupported interpreter node %s\n", GenTree::OpName(node->OperGet()));
            return false;
        }
    }
    if (block->KindIs(BBJ_ALWAYS))
    {
        if (terminator != nullptr)
            return false;
        Jump(block->GetTarget());
        return true;
    }
    return terminator != nullptr && EmitTerminator(block, terminator);
}

bool InterpCodeGen::EmitTerminator(BasicBlock* block, GenTree* node)
{
    InterpInst* ins;
    switch (node->OperGet())
    {
        case GT_JTRUE:
        {
            int cond = Value(node->gtGetOp1());
            if (cond < 0 || !block->KindIs(BBJ_COND))
                return false;
            ins = m_ir->Emit(INTOP_BRTRUE_I4);
            ins->SetSVar(cond);
            ins->info.pTargetBB = m_blocks[block->GetTrueTarget()->bbNum].target;
            Jump(block->GetFalseTarget());
            return true;
        }

        case GT_SWITCH:
        {
            int index = Value(node->gtGetOp1());
            if (index < 0 || !block->KindIs(BBJ_SWITCH) || genActualType(node->gtGetOp1()) != TYP_INT)
                return false;
            BBswtDesc* desc = block->GetSwitchTargets();
            if (!desc->HasDefaultCase() || desc->GetCaseCount() < 2)
                return false;
            unsigned count = desc->GetCaseCount() - 1;
            ins            = m_ir->EmitSwitch(count);
            ins->SetSVar(index);
            for (unsigned i = 0; i < count; i++)
                ins->info.ppTargetBBTable[i] = m_blocks[desc->GetCase(i)->getDestinationBlock()->bbNum].target;
            Jump(desc->GetCase(count)->getDestinationBlock());
            return true;
        }

        case GT_RETURN:
        {
            if (!block->KindIs(BBJ_RETURN))
                return false;
            GenTree* operand = node->gtGetOp1();
            if (operand == nullptr)
            {
                m_ir->Emit(INTOP_RET_VOID);
            }
            else
            {
                int src = Value(operand);
                if (src < 0)
                    return false;
                InterpOpcode op = INTOP_RET;
                switch (m_compiler->info.compMethodInfo->args.retType)
                {
                    case CORINFO_TYPE_BYTE:
                        op = INTOP_RET_I1;
                        break;
                    case CORINFO_TYPE_BOOL:
                    case CORINFO_TYPE_UBYTE:
                        op = INTOP_RET_U1;
                        break;
                    case CORINFO_TYPE_SHORT:
                        op = INTOP_RET_I2;
                        break;
                    case CORINFO_TYPE_CHAR:
                    case CORINFO_TYPE_USHORT:
                        op = INTOP_RET_U2;
                        break;
                    default:
                        break;
                }
                m_ir->Emit(op)->SetSVar(src);
            }
            return true;
        }
        default:
            return false;
    }
}

bool InterpCodeGen::EmitLocal(GenTree* node)
{
    unsigned   num       = node->AsLclVar()->GetLclNum();
    var_types  localType = m_compiler->lvaGetDesc(num)->TypeGet();
    InterpType local     = interpType(localType);
    if (local == InterpTypeVoid)
        return false;

    if (m_locals[num].var < 0)
        m_locals[num].var = m_ir->NewVar(local, true);
    if (node->OperIs(GT_STORE_LCL_VAR))
    {
        GenTree* data = node->AsLclVar()->Data();
        int      src  = Value(data);
        if (src < 0 || interpType(data->TypeGet()) != local)
            return false;
        InterpInst* store = m_ir->Emit(moveOpcode(localType));
        store->SetDVar(m_locals[num].var);
        store->SetSVar(src);
        return true;
    }
    // optNarrowTree can fold a long-to-int cast into the local read.
    // The frame slot is still 64 bits, even when this use reads only 32.
    if (local == InterpTypeI8 && node->TypeIs(TYP_INT))
    {
        InterpInst* load = m_ir->Emit(INTOP_MOV_4);
        load->SetSVar(m_locals[num].var);
        Define(node, load);
        return true;
    }
    if (interpType(node->TypeGet()) != local)
        return false;

    // Immutable arguments can be addressed directly. A load
    // of a mutable local must capture its value at this node.
    if (!m_locals[num].stored && num < m_compiler->info.compILargsCount && !varTypeIsSmall(localType))
    {
        m_values.Set(node, m_locals[num].var);
        return true;
    }
    InterpInst* ins = m_ir->Emit(moveOpcode(localType));
    ins->SetSVar(m_locals[num].var);
    Define(node, ins);
    return true;
}

bool InterpCodeGen::EmitCall(GenTreeCall* call)
{
    // The interpreter lays out arguments in signature order.
    // Hidden ABI arguments and special dispatch require the IL importer.
    if (call->gtCallType != CT_USER_FUNC || call->IsVirtual() || call->IsUnmanaged() || call->IsDelegateInvoke() ||
        call->IsTailCall() || call->IsPInvoke() || call->IsAsync() || call->gtControlExpr != nullptr)
        return false;

    CORINFO_METHOD_HANDLE method = call->gtCallMethHnd;
    unsigned              flags  = m_compiler->info.compCompHnd->getMethodAttribs(method);
    if ((flags & (CORINFO_FLG_PINVOKE | CORINFO_FLG_SHAREDINST | CORINFO_FLG_INTRINSIC | CORINFO_FLG_DELEGATE_INVOKE |
                  CORINFO_FLG_ABSTRACT)) != 0)
        return false;
    CORINFO_SIG_INFO sig;
    m_compiler->eeGetMethodSig(method, &sig);
    unsigned count = call->gtArgs.CountArgs();
    if (sig.isVarArg() || sig.hasTypeArg() || sig.totalILArgs() != count || sig.retType == CORINFO_TYPE_VALUECLASS)
        return false;

    int32_t*    args;
    InterpInst* ins = m_ir->EmitCall(method, count, call->NeedsNullCheck(), &args);
    unsigned    i   = 0;
    for (CallArg& arg : call->gtArgs.Args())
    {
        if (!arg.IsUserArg() || arg.GetNode() == nullptr || varTypeIsStruct(arg.GetSignatureType()))
            return false;
        int src = Value(arg.GetNode());
        if (src < 0)
            return false;
        args[i++] = src;
    }

    if (call->TypeIs(TYP_VOID))
    {
        // INTOP_CALL reserves a destination even for a void return.
        ins->SetDVar(m_ir->NewVar(InterpTypeI4));
        return true;
    }
    Define(call, ins);
    return true;
}

bool InterpCodeGen::EmitSelect(GenTreeConditional* select)
{
    // Both inputs have already been evaluated. Only the moves are conditional.
    var_types   type = select->TypeGet();
    InterpInst* ins;
    int         cond = Value(select->gtCond);
    int         yes  = Value(select->gtOp1);
    int         no   = Value(select->gtOp2);
    if (cond < 0 || yes < 0 || no < 0)
        return false;
    int               dest   = m_ir->NewVar(interpType(type));
    InterpBasicBlock* other  = m_ir->NewBlock(-1);
    InterpBasicBlock* join   = m_ir->NewBlock(-1);
    InterpInst*       branch = m_ir->Emit(INTOP_BRFALSE_I4);
    branch->SetSVar(cond);
    branch->info.pTargetBB = other;
    ins                    = m_ir->Emit(moveOpcode(type));
    ins->SetSVar(yes);
    ins->SetDVar(dest);
    m_ir->Emit(INTOP_BR)->info.pTargetBB = join;
    m_ir->StartBlock(other);
    ins = m_ir->Emit(moveOpcode(type));
    ins->SetSVar(no);
    ins->SetDVar(dest);
    m_ir->StartBlock(join);
    m_values.Set(select, dest);
    return true;
}

bool InterpCodeGen::EmitNode(GenTree* node)
{
    var_types  type       = node->TypeGet();
    InterpType resultType = interpType(type);
    if ((type != TYP_VOID) && (resultType == InterpTypeVoid))
        return false;

    InterpInst* ins = nullptr;
    switch (node->OperGet())
    {
        case GT_LCL_VAR:
        case GT_STORE_LCL_VAR:
            return EmitLocal(node);
        case GT_SELECT:
            return EmitSelect(node->AsConditional());
        case GT_CALL:
            return EmitCall(node->AsCall());
        case GT_CNS_INT:
        case GT_CNS_LNG:
        {
            if (node->IsIconHandle())
                return false;
            int64_t bits = node->AsIntConCommon()->IntegralValue();
            if (varTypeIsGC(type) && bits != 0)
                return false;
            if (genTypeSize(type) == 8)
            {
                ins = m_ir->Emit(INTOP_LDC_I8);
                memcpy(ins->data, &bits, sizeof(bits));
            }
            else
            {
                ins          = m_ir->Emit(INTOP_LDC_I4);
                ins->data[0] = static_cast<int32_t>(bits);
            }
            break;
        }

        case GT_CNS_DBL:
        {
            double constant = node->AsDblCon()->DconValue();
            if (type == TYP_FLOAT)
            {
                float single = static_cast<float>(constant);
                ins          = m_ir->Emit(INTOP_LDC_R4);
                memcpy(ins->data, &single, sizeof(single));
            }
            else
            {
                ins = m_ir->Emit(INTOP_LDC_R8);
                memcpy(ins->data, &constant, sizeof(constant));
            }
            break;
        }

        case GT_NEG:
        case GT_NOT:
        case GT_CAST:
        {
            int          src = Value(node->gtGetOp1());
            InterpOpcode op  = node->OperIs(GT_CAST) ? castOpcode(node->AsCast())
                                                     : numericOpcode(node->OperIs(GT_NEG) ? INTOP_NEG_I4 : INTOP_NOT_I4,
                                                                    genActualType(type));
            if (src < 0 || op == INTOP_LAST)
                return false;
            ins = m_ir->Emit(op);
            ins->SetSVar(src);
            break;
        }

        case GT_ADD:
        case GT_SUB:
        case GT_MUL:
        case GT_DIV:
        case GT_UDIV:
        case GT_MOD:
        case GT_UMOD:
        case GT_AND:
        case GT_OR:
        case GT_XOR:
        case GT_LSH:
        case GT_RSH:
        case GT_RSZ:
        case GT_EQ:
        case GT_NE:
        case GT_LT:
        case GT_LE:
        case GT_GT:
        case GT_GE:
        {
            int          left   = Value(node->gtGetOp1());
            int          right  = Value(node->gtGetOp2());
            bool         invert = false;
            InterpOpcode op     = binaryOpcode(node, &invert);
            if (left < 0 || right < 0 || op == INTOP_LAST || varTypeIsGC(type))
                return false;
            ins = m_ir->Emit(op);
            ins->SetSVars2(left, right);
            if (invert)
            {
                int cmp  = m_ir->NewVar(InterpTypeI4);
                int zero = m_ir->NewVar(InterpTypeI4);
                ins->SetDVar(cmp);
                m_ir->Emit(INTOP_LDC_I4_0)->SetDVar(zero);
                ins = m_ir->Emit(INTOP_CEQ_I4);
                ins->SetSVars2(cmp, zero);
            }
            break;
        }

        case GT_LCL_ADDR:
        {
            GenTreeLclFld* addr = node->AsLclFld();
            unsigned       num  = addr->GetLclNum();
            if (num >= m_compiler->info.compILlocalsCount || addr->GetLclOffs() != 0 ||
                !node->TypeIs(TYP_BYREF, TYP_I_IMPL))
                return false;
            ins = m_ir->Emit(INTOP_LDLOCA);
            ins->SetSVar(m_locals[num].var);
            break;
        }

        case GT_IND:
        case GT_STOREIND:
        {
            GenTreeIndir* indir   = node->AsIndir();
            bool          store   = node->OperIs(GT_STOREIND);
            int           address = Value(indir->Addr());
            InterpOpcode  op      = indirOpcode(type, store);
            if (address < 0 || op == INTOP_LAST || !indir->Addr()->TypeIs(TYP_BYREF) || indir->IsVolatile() ||
                indir->IsUnaligned())
                return false;
            ins          = m_ir->Emit(op);
            ins->data[0] = 0;
            if (store)
            {
                int src = Value(indir->Data());
                if (src < 0 || interpType(indir->Data()->TypeGet()) != resultType)
                    return false;
                ins->SetSVars2(address, src);
                return true;
            }
            ins->SetSVar(address);
            break;
        }

        case GT_ARR_LENGTH:
        {
            GenTreeArrLen* length = node->AsArrLen();
            int            array  = Value(length->ArrRef());
            if (array < 0 || type != TYP_INT || !length->ArrRef()->TypeIs(TYP_REF))
                return false;
            ins = m_ir->Emit(INTOP_LDIND_I4);
            ins->SetSVar(array);
            ins->data[0] = length->ArrLenOffset();
            break;
        }

        case GT_NULLCHECK:
        {
            int address = Value(node->AsIndir()->Addr());
            if (address < 0)
                return false;
            m_ir->Emit(INTOP_NULLCHECK)->SetSVar(address);
            return true;
        }
        default:
            return false;
    }
    assert(ins != nullptr && resultType != InterpTypeVoid);
    Define(node, ins);
    return true;
}
} // namespace

//------------------------------------------------------------------------
// genInterpreterIR: Translate optimized LIR without using the native ABI,
// register allocator, emitter or native code publication.
//
// Returns true only when the entire method has been translated.
bool Compiler::genInterpreterIR()
{
    if (!info.compMatchedVM || (fgNodeThreading != NodeThreading::LIR) || (compHndBBtabCount != 0) ||
        (info.compArgsCount != info.compILargsCount) || varTypeIsStruct(info.compRetType))
        return false;

    InterpCodeGen codegen(this, compInterpBuilder);
    return codegen.Generate();
}
