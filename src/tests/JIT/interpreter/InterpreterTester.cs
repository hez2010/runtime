// Licensed to the .NET Foundation under one or more agreements.
// The .NET Foundation licenses this file to you under the MIT license.

using System;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime;
using System.Text;

using Xunit;
using CoreClrConfigurationDetection = TestLibrary.CoreClrConfigurationDetection;

public class InterpreterTester
{
    [SkipOnCoreClr("Temporarily disabled due to problems generating interpreter bytecode for methods with an existing prestub.", RuntimeTestModes.AnyJitOptimizationStress)]
    [SkipOnCoreClr("Temporarily disabled due to https://github.com/dotnet/runtime/issues/112827.", RuntimeTestModes.AnyGCStress)]
    [Fact]
    public static void RunTests()
    {
        string coreRoot = Environment.GetEnvironmentVariable("CORE_ROOT");
        string interpreterApp = Path.Combine(Path.GetDirectoryName(Assembly.GetExecutingAssembly().Location), "Interpreter.dll");

        ProcessStartInfo startInfo = new ProcessStartInfo(Path.Combine(coreRoot, "corerun"), [interpreterApp]);
        startInfo.InheritedHandles = [];
        startInfo.EnvironmentVariables["DOTNET_Interpreter"] = "RunInterpreterTests";

        ProcessExitStatus status = Process.Run(startInfo);
        Console.WriteLine ("Interpreted App returned {0}", status.ExitCode);
        if (status.ExitCode != 100)
            throw new Exception("Interpreted App failed execution");
    }

    [SkipOnCoreClr("Interpreter tests require normal compilation.", RuntimeTestModes.AnyJitStress | RuntimeTestModes.AnyGCStress)]
    [Fact]
    public static void RunJitIRTests()
    {
        string coreRoot = Environment.GetEnvironmentVariable("CORE_ROOT");
        string app = Path.Combine(Path.GetDirectoryName(Assembly.GetExecutingAssembly().Location), "JitIR.dll");
        ProcessStartInfo startInfo = new ProcessStartInfo(Path.Combine(coreRoot, "corerun"), [app]);
        startInfo.InheritedHandles = [];
        startInfo.RedirectStandardOutput = true;
        startInfo.RedirectStandardError = true;
        startInfo.Environment["DOTNET_Interpreter"] = "JitIR:Add";
        startInfo.Environment["DOTNET_InterpUseJit"] = "1";
        startInfo.Environment["DOTNET_InterpList"] = "1";
        startInfo.Environment["DOTNET_ReadyToRun"] = "0";
        startInfo.Environment["DOTNET_TieredCompilation"] = "0";
        startInfo.Environment["DOTNET_InterpPGO"] = "0";

        ProcessTextOutput result = Process.RunAndCaptureText(startInfo);
        Console.WriteLine(result.StandardOutput);
        Console.Error.WriteLine(result.StandardError);
        Assert.Equal(100, result.ExitStatus.ExitCode);

        // A correct result alone could be produced by the fallback importer.
        if (System.Runtime.CompilerServices.RuntimeFeature.IsDynamicCodeCompiled &&
            (CoreClrConfigurationDetection.IsDebugRuntime || CoreClrConfigurationDetection.IsCheckedRuntime))
        {
            const string generated = "RyuJIT interpreter IR for JitIR:";
            Assert.Contains(generated + "Add(", result.StandardOutput);
            Assert.Contains(generated + "Mix(", result.StandardOutput);
            Assert.Contains(generated + "Sum(", result.StandardOutput);
            Assert.Contains(generated + "Choose(", result.StandardOutput);
            Assert.Contains(generated + "AcrossCall(", result.StandardOutput);
            Assert.Contains(generated + "Bump(", result.StandardOutput);
            Assert.Contains(generated + "Replace(", result.StandardOutput);
            Assert.DoesNotContain(generated + "WithEH(", result.StandardOutput);
            Assert.DoesNotContain(generated + "ReadVolatile(", result.StandardOutput);
        }
    }
}
