# C++ exceptions in the recompiled game

Added 2026-12-11. The crash at the end of the pub's game of skill (owner's recording_7) was
the first C++ exception the port met. This page explains how GCC's exceptions work on the
PS2, why they broke when recompiled, and how the port now handles them. It is game-neutral:
any GCC 3.x C++ game on the PS2 uses the same machinery.

## What happened

At the end of the mini game, the game's script code (function 0x24aaa0, on the loader
thread) throws an exception that carries a line of dialogue. It catches it itself, a few
instructions further on: a `try { ... throw ...; } catch` in one function. On the port:

1. `__cxa_throw` (0x350528) called the game's own unwinder, `_Unwind_RaiseException`
   (0x354eb8), recompiled like the rest of the game.
2. The unwinder found the handler: it reads the guest stack and the tables, which
   works unchanged.
3. It then "returned" into the landing pad (below). Recompiled, that return came back into
   `__cxa_throw`, which took it as "no handler" and called `std::terminate`, then `abort`.
4. `abort` calls the SDK's `Exit`, which first rebuilds the TLB (`InitTLB`, syscall 0x56
   `SetTLBEntry`). The port did not have that syscall, so the run died with "syscall 0x56
   not implemented". That message was the end of the chain, not the cause.

## How GCC's exceptions work (DWARF tables, MIPS)

- `.eh_frame` has one FDE per function: its address range and how to find the saved
  registers of its frame. Its CIE names the personality routine (`__gxx_personality_v0`,
  0x34ff10 here).
- `.gcc_except_table` has an LSDA per function with try blocks or destructors. For each
  call site: the landing pad to resume at if an exception passes through that call, and
  what it catches.
- The game registers `.eh_frame` at start-up (`frame_dummy` 0x1000a0 calls
  `__register_frame_info` 0x355f28). That already ran on the port.
- `_Unwind_RaiseException` searches the frames upward (phase 1), then walks them again
  (phase 2). It stops at each frame that has a landing pad for the call in progress: a
  catch, or a cleanup that runs destructors and goes on with `_Unwind_Resume`. Then it
  "installs the context": it restores the callee-saved registers of that frame, puts the
  exception in a0 / a1 and sets sp to that frame. Finally it returns to the landing pad
  through `__builtin_eh_return`.
- On MIPS, `__builtin_eh_return` is the function's normal exit with two changes. The
  landing pad is written over the saved return address, and the delay slot of `jr ra` adds
  v1 to sp (`jr ra; addu sp, sp, v1`). In this game three functions end that way:
  `_Unwind_RaiseException`, `_Unwind_ForcedUnwind` (0x355178) and `_Unwind_Resume`
  (0x355498).

In a static recompilation every guest function is a C function, and `jr ra` is `return`.
The landing pad is inside a function that is a C frame further up the host stack, so the
"return to the landing pad" cannot be expressed as a return.

## The port's mechanism

Recompiler (recomp/ehtables.py, recomp/codegen.py):

- recomp/ehtables.py reads `.eh_frame` and `.gcc_except_table`. It gives the functions with
  landing pads and the pads themselves (`python recomp/ehtables.py GAME.ELF [pc ...]`
  prints a summary, or the call site of return addresses).
- Every landing pad becomes a secondary entry point (`e_XXXXXXXX`). Here that is 2,567 pads
  in 955 functions.
- Every FDE start is also a function seed (recomp/program.py): `.eh_frame` lists exact
  function starts. This found 180 functions the other rules had missed. Without it, 120
  functions with landing pads could not have been resumed.
- A function with landing pads records a resume point when it is entered (`EH_FRAME`: its
  guest range, the guest sp, an `eh_ctx_save` buffer) in a list on its `Cpu`.
- A `jr ra` with `addu sp, sp, v1` in its delay slot (the unwinder's exits) checks whether
  ra is still the address the function was called from. If not, it calls `ee_eh_install`.

Runtime (runtime/src/eh.c, runtime/include/ps2cpu.h):

- `ee_eh_install` takes the landing pad (ra) and the target sp. It finds the innermost
  running function whose range holds the pad and whose entry sp is above the target sp: a
  deeper call of the same function has a lower entry sp, so recursion is handled. It then
  jumps back to that function's resume point (`eh_ctx_restore`), within the same fiber
  (each guest thread is a fiber with its own `Cpu`).
- The resumed function calls the landing pad's entry, and returns when the guest code
  does. A cleanup pad that ends in `_Unwind_Resume` jumps on to the next frame the same way.
- If no running function owns the pad, the run ends with "C++ exception: no running
  function owns landing pad ...".
- Each new landing pad is logged once:
  `eh] C++ exception: resuming function 0024aaa0 at landing pad 0024ae54`.

The trap (found on the way): `__builtin_longjmp` restores only the stack and frame
pointers. Clang still kept the `Cpu` pointer in a callee-saved register (rbx) across the
`__builtin_setjmp`. On resume that register held garbage, and the process died without
even reaching the crash handler. The resumed path therefore takes nothing from registers:
it gets the `Cpu` from `eh_resume_cpu()` (a global set just before the jump) and the pad
through it. The function's normal exit then restores the caller's registers from the stack.
For the same reason, locals written after a setjmp, such as `eh_frame.target`, are not
reliable when it returns the second time: read them through a pointer.

The second trap (2026-12-12): `__builtin_longjmp` restored a wrong frame pointer. On Windows
x64, clang often sets rbp to an offset inside the frame (`rbp = rsp + 0x80`), and after the
jump rbp held garbage (0x816ae4 instead of the frame). The release build got by because its
functions did not read their locals through rbp after resuming; the Diag build's shadow call
stack made them, and it died with an access violation in the cleanup at the function's exit
(`eh_frame.cpu` read as 0), at the end of the pub's game of skill, with no crash log. Found
with lldb (tools/toolchain/.../lldb.exe, a breakpoint on `eh_resume_cpu`, the registers
there). Now `eh_ctx_save` / `eh_ctx_restore` (eh.c, a few lines of assembly) save and restore
every register a Windows x64 function must keep (rbx, rbp, rdi, rsi, r12-r15, rsp, the return
address, xmm6-15): the resumed function has exactly the registers it had. Checked: rec7 to
its exit on Release and Diag; rec0 and rec12 unchanged.

## Related changes

- Syscalls 0x55-0x59 (TLB entries) are accepted and do nothing. The port's memory map is
  fixed, and the SDK's `Exit` and `LoadExecPS2` wrappers rebuild the TLB first.
- `LoadExecPS2` (syscall 6) logs its file and arguments, then stops the run with a clear
  message. The game's only caller is its SoftReset (L1 + R1 + Select + Start), which is
  switched off (config/code_patches.txt `no_reset_combo`, 2026-12-11).
- `Exit` with a non-zero status logs a FATAL line ("the game ended itself"). 6 means
  `abort()`, for example an exception nobody caught.

## Checking it

- recording_7 (pub, game of skill) replays past the end of the mini game, back to the pub
  dialogue.
- Regression (2026-12-11): all 19 test scripts with the build before this change and the
  new one, under lockstep: identical primitive and VIF1 counts, all ok.
- Cost: a resume record (a few stores) on each call of the 955 functions with landing pads.
  ws_rest at fast forward, 3 runs each, twice: 28-29 s before, 28-30 s after (within the
  noise, at most about 3%).
