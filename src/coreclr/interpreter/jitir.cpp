// Licensed to the .NET Foundation under one or more agreements.
// The .NET Foundation licenses this file to you under the MIT license.

#include "interpreter.h"

// Set by the VM before publishing the interpreter to other threads.
static GenerateInterpIR s_generateIR = nullptr;

extern "C" INTERP_API void setInterpIRGenerator(GenerateInterpIR generator)
{
    s_generateIR = generator;
}

// Keep IR ownership, local numbering and instruction storage in the interpreter.
// RyuJIT can create forward branch targets before starting their instruction lists.
class InterpIRBuilder final : public IInterpIRBuilder
{
    InterpCompiler* m_compiler;
    bool* m_mappedOffsets;

public:
    explicit InterpIRBuilder(InterpCompiler* compiler)
        : m_compiler(compiler)
        , m_mappedOffsets(compiler->getAllocator(IMK_NativeToILMapping).allocateZeroed<bool>(compiler->m_ILCodeSize))
    {
    }

    InterpBasicBlock* NewBlock(int32_t ilOffset) override
    {
        return m_compiler->AllocBB(ilOffset);
    }

    void StartBlock(InterpBasicBlock* block) override
    {
        m_compiler->m_pCBB->pNextBB = block;
        m_compiler->m_pCBB = block;
        block->emitState = BBStateEmitted;
        block->stackHeight = 0;
        m_compiler->m_currentILOffset = block->ilOffset;
        // A block in optimized LIR need not start with an empty IL stack.
        m_compiler->m_isFirstInstForEmptyILStack = false;
    }

    void SetILOffset(uint32_t ilOffset, bool stackEmpty) override
    {
        // Optimizations can duplicate statements. EmitCode expects at most
        // one mapping for each IL offset in the root method.
        if (ilOffset < static_cast<uint32_t>(m_compiler->m_ILCodeSize))
        {
            m_compiler->m_currentILOffset = ilOffset;
            m_compiler->m_isFirstInstForEmptyILStack = stackEmpty && !m_mappedOffsets[ilOffset];
            if (stackEmpty)
                m_mappedOffsets[ilOffset] = true;
        }
    }

    int32_t NewVar(InterpType type, bool local) override
    {
        int32_t var = m_compiler->CreateVarExplicit(type, nullptr, INTERP_STACK_SLOT_SIZE);
        if (local)
        {
            // Synthetic JIT locals may have multiple definitions or rely on
            // implicit zero initialization. Give them stable frame slots.
            m_compiler->AllocGlobalVarOffset(var);
            m_compiler->m_pVars[var].global = true;
        }
        return var;
    }

    InterpInst* Emit(InterpOpcode opcode) override
    {
        return m_compiler->AddIns(opcode);
    }

    InterpInst* EmitSwitch(unsigned count) override
    {
        InterpInst* ins = m_compiler->AddInsExplicit(INTOP_SWITCH, count + 3);
        ins->data[0] = count;
        ins->info.ppTargetBBTable = m_compiler->getAllocator(IMK_SwitchTable).allocate<InterpBasicBlock*>(count);
        return ins;
    }

    InterpInst* EmitCall(CORINFO_METHOD_HANDLE method, unsigned count, bool nullCheck, int32_t** args) override
    {
        auto allocator = m_compiler->getAllocator(IMK_CallInfo);
        InterpCallInfo* info = new (allocator) InterpCallInfo();
        info->pCallArgs = allocator.allocate<int32_t>(count + 1);
        info->pCallArgs[count] = CALL_ARGS_TERMINATOR;
        *args = info->pCallArgs;

        InterpInst* ins = Emit(nullCheck ? INTOP_CALL_NULLCHECK : INTOP_CALL);
        ins->data[0] = m_compiler->GetMethodDataItemIndex(method);
        ins->SetSVar(CALL_ARGS_SVAR);
        ins->flags |= INTERP_INST_FLAG_CALL;
        ins->info.pCallInfo = info;
        return ins;
    }
};

bool InterpCompiler::TryGenerateJitIR()
{
#if defined(FEATURE_DYNAMIC_CODE_COMPILED) && !defined(FEATURE_INTERPRETER_DIRECT_CALLS)
    // Keep the normal importer for methods that need IL-based instrumentation,
    // special prologs, hidden arguments, funclets or debugger sequence points.
    if (s_generateIR == nullptr || !m_pRetryData->IsFirstAttempt() || m_emitInterpPGO ||
        getEHcount(m_methodInfo) != 0 || m_varsSize != m_numILVars || m_hiddenArgumentVar >= 0 ||
        m_methodInfo->args.isVarArg() || m_methodInfo->args.retType == CORINFO_TYPE_VALUECLASS ||
        (m_methodInfo->options & ~CORINFO_OPT_INIT_LOCALS) != 0 ||
        m_corJitFlags.IsSet(CORJIT_FLAGS::CORJIT_FLAG_MIN_OPT) ||
        m_corJitFlags.IsSet(CORJIT_FLAGS::CORJIT_FLAG_DEBUG_CODE) ||
        m_corJitFlags.IsSet(CORJIT_FLAGS::CORJIT_FLAG_DEBUG_EnC) ||
        m_corJitFlags.IsSet(CORJIT_FLAGS::CORJIT_FLAG_IL_STUB) ||
        m_corJitFlags.IsSet(CORJIT_FLAGS::CORJIT_FLAG_ASYNC) ||
        m_corJitFlags.IsSet(CORJIT_FLAGS::CORJIT_FLAG_OSR) ||
        m_corJitFlags.IsSet(CORJIT_FLAGS::CORJIT_FLAG_REVERSE_PINVOKE) ||
        (m_compHnd->getMethodAttribs(m_methodHnd) & (CORINFO_FLG_SHAREDINST | CORINFO_FLG_INTRINSIC)) != 0)
    {
        return false;
    }

    for (int i = 0; i < m_numILVars; i++)
    {
        if (m_pVars[i].interpType == InterpTypeVT)
            return false;
    }

    if ((m_compHnd->initClass(nullptr, nullptr, METHOD_BEING_COMPILED_CONTEXT()) & CORINFO_INITCLASS_USE_HELPER) != 0)
        return false;

    m_pILCode = m_methodInfo->ILCode;
    m_ILCodeSizeFromILHeader = m_ILCodeSize = (int32_t)m_methodInfo->ILCodeSize;

    // Backedges to the first LIR block must not reinitialize the frame.
    m_pCBB = m_pEntryBB = AllocBB(0);
    m_pEntryBB->emitState = BBStateEmitted;
    m_pEntryBB->stackHeight = 0;
    EmitEntryProlog();

    InterpIRBuilder builder(this);
    CORINFO_METHOD_INFO method = *m_methodInfo;
    CorJitResult result = s_generateIR(m_compHnd, &method, &builder, INTERP_IR_VERSION);
    if (result == CORJIT_OUTOFMEM)
        NOMEM();
    if (result != CORJIT_OK)
    {
        // Discard the entire attempt, including any partially emitted blocks.
        // The retry loop creates a fresh compiler for the IL importer.
        m_pRetryData->SetNeedsRetry("unsupported RyuJIT interpreter IR");
        return false;
    }

#ifdef DEBUG
    if (IsInterpDumpActive() || InterpConfig.InterpList())
        printf("RyuJIT interpreter IR for %s\n", m_methodName.GetUnderlyingArray());
#endif
    return true;
#else
    return false;
#endif
}
