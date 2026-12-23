// Licensed to the .NET Foundation under one or more agreements.
// The .NET Foundation licenses this file to you under the MIT license.

#ifndef INTERP_CODEGEN_H
#define INTERP_CODEGEN_H

#include "intopsshared.h"

// Types relevant for interpreter vars and opcodes. They are used in the final
// stages of the codegen and can be used during execution.
enum InterpType {
    InterpTypeI1 = 0,
    InterpTypeU1,
    InterpTypeI2,
    InterpTypeU2,
    InterpTypeI4,
    InterpTypeI8,
    InterpTypeR4,
    InterpTypeR8,
    InterpTypeO,
    InterpTypeVT,
    InterpTypeByRef,
    InterpTypeVoid,
#ifdef TARGET_64BIT
    InterpTypeI = InterpTypeI8
#else
    InterpTypeI = InterpTypeI4
#endif
};

struct InterpBasicBlock;
struct InterpCallInfo;

struct InterpInst
{
    InterpInst *pNext, *pPrev;
    union
    {
        InterpBasicBlock *pTargetBB; // target basic block for branch instructions
        InterpBasicBlock **ppTargetBBTable; // basic block table for switch instruction
        InterpCallInfo *pCallInfo; // additional information for call instructions
    } info;

    int32_t opcode;
    int32_t ilOffset;
    int32_t nativeOffset;
    uint32_t flags;
    int32_t dVar;
    int32_t sVars[3]; // Currently all instructions have at most 3 sregs

    int32_t data[];

    void SetDVar(int32_t dv)
    {
        dVar = dv;
    }

    void SetSVar(int32_t sv1)
    {
        sVars[0] = sv1;
    }

    void SetSVars2(int32_t sv1, int32_t sv2)
    {
        sVars[0] = sv1;
        sVars[1] = sv2;
    }

    void SetSVars3(int32_t sv1, int32_t sv2, int32_t sv3)
    {
        sVars[0] = sv1;
        sVars[1] = sv2;
        sVars[2] = sv3;
    }
};

// RyuJIT supplies optimized instructions. The interpreter owns all IR
// allocations, so no JIT arena or GenTree pointer escapes the compilation.
class IInterpIRBuilder
{
public:
    virtual InterpBasicBlock* NewBlock(int32_t ilOffset) = 0;
    virtual void StartBlock(InterpBasicBlock* block) = 0;
    virtual void SetILOffset(uint32_t ilOffset, bool stackEmpty) = 0;
    virtual int32_t NewVar(InterpType type, bool local = false) = 0;
    virtual InterpInst* Emit(InterpOpcode opcode) = 0;
    virtual InterpInst* EmitSwitch(unsigned count) = 0;
    virtual InterpInst* EmitCall(CORINFO_METHOD_HANDLE method, unsigned count, bool nullCheck, int32_t** args) = 0;
};

// The JIT and interpreter are separately loadable components. Even with the
// same JIT/EE version, feature flags can change the opcode numbering.
constexpr unsigned INTERP_IR_VERSION = (1u << 16) | INTOP_LAST;
using GenerateInterpIR = CorJitResult (*)(ICorJitInfo*, CORINFO_METHOD_INFO*, IInterpIRBuilder*, unsigned);
using SetInterpIRGenerator = void (*)(GenerateInterpIR);

#endif // INTERP_CODEGEN_H
