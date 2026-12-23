# Generating CoreCLR interpreter IR with RyuJIT

On a CoreCLR build with both the dynamically loaded JIT and interpreter, set `DOTNET_InterpUseJit=1` to let RyuJIT optimize methods selected for interpretation. The switch defaults to zero. Method selection still uses `DOTNET_Interpreter` or `DOTNET_InterpMode`. The runtime continues to execute the resulting bytecode in the CoreCLR interpreter.

For example, from the output directory of the [interpreter tests](../../../../src/tests/JIT/interpreter), run the following with a Checked or Debug runtime.

```sh
DOTNET_Interpreter=JitIR:Add DOTNET_InterpUseJit=1 DOTNET_InterpList=1 \
  DOTNET_TieredCompilation=0 "$CORE_ROOT/corerun" JitIR.dll
```

`DOTNET_InterpList=1` lists the methods compiled by the interpreter and identifies those for which RyuJIT generated IR. Use `DOTNET_JitDump=JitIR:Add` to inspect the optimized linear IR (LIR) and `DOTNET_InterpDump=JitIR:Add` to see interpreter instructions and stack offsets. With `DOTNET_InterpUseJit=0` the same application exercises the IL importer.

## Compilation

1. The VM connects the two compilers during interpreter loading. Both optional entry points must be available. The interpreter calls the host JIT only for eligible methods, passing a method description and an [IR builder](../../../../src/coreclr/interpreter/inc/interpcodegen.h).
2. RyuJIT imports the IL, runs its optimization phases, and rationalizes the trees. [Interpreter code generation](../../../../src/coreclr/jit/codegeninterp.cpp) consumes LIR before target lowering and register allocation. No native method or executable memory is produced by this compilation.
3. The backend creates branch targets in layout order and emits safepoints for backward edges. IL arguments and locals retain their interpreter variable numbers. JIT temporaries and expression results receive interpreter variables. A separate prolog keeps loops from reinitializing the frame.
4. The [interpreter](../../../../src/coreclr/interpreter/jitir.cpp) owns every instruction and block. Its normal stack allocation, branch relocation, GC maps, and method publication run after successful emission.

## Coverage and fallback

The backend handles scalar arithmetic, comparisons, selected conversions, control flow, direct managed calls with simple signatures, array and string lengths, and simple loads and stores through managed references. Optimizations can change which LIR operations a method needs.

Methods that require exception regions, special entry sequences, shared generic context, value type layouts, debugger code generation, or interpreter PGO use the IL importer. If the backend encounters an unsupported operation mid-method, the interpreter discards the attempt and imports the original IL with a fresh compiler. No partial instruction stream is published. Interpreter-only runtimes continue to use the IL importer.
