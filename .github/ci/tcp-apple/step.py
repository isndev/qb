"""Count instructions in the third callback of our single-threaded loopback test."""
import collections
import json
import os

import lldb


def measure(debugger):
    debugger.SetAsync(False)
    target = debugger.GetSelectedTarget()
    module = target.GetModuleAtIndex(0)
    kind = os.environ["PROBE_CLASS"]
    phase = os.environ["P31_PHASE"]
    symbols = [s for s in module if "RegisteredKernelEvent" in (s.GetName() or "")
               and "io<p31_hot_test::" + kind + ">" in s.GetName()
               and s.GetName().endswith("::invoke()")]
    assert len(symbols) == 1, [s.GetName() for s in symbols]
    start = symbols[0].GetStartAddress()
    bp = target.BreakpointCreateBySBAddress(start)
    assert bp.GetNumLocations() == 1
    bp.SetIgnoreCount(2)
    proc = target.LaunchSimple(["--gtest_filter=P31Hot.Phase"], None, os.getcwd())
    assert proc.IsValid() and proc.GetState() == lldb.eStateStopped, proc.GetState()
    thread = proc.GetSelectedThread()
    assert thread.GetStopReason() == lldb.eStopReasonBreakpoint, thread.GetStopReason()
    frame = thread.GetFrameAtIndex(0)
    assert frame.GetPC() == start.GetLoadAddress(target)
    assert bp.GetHitCount() == 3, bp.GetHitCount()
    target.BreakpointDelete(bp.GetID())
    if target.GetTriple().startswith(("arm64", "aarch64")):
        ret = frame.FindRegister("lr")
        assert ret.IsValid()
        finish = ret.GetValueAsUnsigned()
    else:
        err = lldb.SBError()
        finish = proc.ReadPointerFromMemory(frame.GetSP(), err)
        assert err.Success(), str(err)
    assert finish and finish != lldb.LLDB_INVALID_ADDRESS
    counts = collections.Counter()
    for i in range(1600):
        current = thread.GetFrameAtIndex(0)
        if current.GetPC() == finish:
            break
        sym = current.GetPCAddress().GetSymbol()
        counts[sym.GetName() or "?"] += 1
        thread.StepInstruction(False)
        assert proc.GetState() == lldb.eStateStopped, proc.GetState()
        assert thread.GetStopReason() in (lldb.eStopReasonTrace, lldb.eStopReasonPlanComplete), (
            i, thread.GetStopReason())
    else:
        raise RuntimeError("callback did not return")
    assert i == sum(counts.values()) and i > 40
    assert proc.Continue().Success()
    assert proc.GetState() == lldb.eStateExited and proc.GetExitStatus() == 0
    print("TCP_STEPS", os.environ["TAG"], kind, phase, i, json.dumps(counts, sort_keys=True), flush=True)


measure(lldb.debugger)
