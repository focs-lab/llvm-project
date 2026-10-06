; SWMR's thread-root rule (-tsan-swmr-thread-roots): a global written while
; another thread already runs is still read-only for its readers when every
; write happens before each reader thread is created and no thread alive at
; the write can reach the global. Each module differs from ok.ll in one thing:
;   ok       a logger thread runs at the write but never touches g; the reader
;            is created after the write: read-only (and not without the flag)
;   early    the reader is created before the write
;   reach    the logger calls a function that reads g
;   icall    the logger's indirect call has the toucher's function type (A2)
;   icall2   ... another function type: read-only
;   twice    the writer runs again after the reader is created
;   nested   the logger itself starts the reader
;   unknown  an unknown external runs before the write
;   handler  a signal handler reads g
;   asm      inline asm of inert instructions (cpuid, crc32) runs before the
;            write: read-only
;   asm2     inline asm that may enter the kernel (syscall) runs before it
; The rule runs in whole-program compiles only (audit A37), so every RUN line
; but the first H1 pin passes %{wp}. Audit A37's negatives, each rejected:
;   ok, per unit  the same module compiled per unit (H1)
;   perunit  main calls through a pointer loaded from a library global (H1, M1)
;   stdcb    the logger calls a std:: member; a vtable holds a reader (H2)
;   tfn      the logger calls a -tsan-thread-free-names entry; an
;            address-taken function reads g (H2)
;   dlsym    the module calls dlsym (M1)
;   sigact   a handler installed by sigaction after the write reads g (M2)
;   dtor     a destructor in llvm.global_dtors reads g (L1)
; and the pinned shapes the argument depends on, each rejected:
;   loop     the write and the reader's creation in one loop of main
;   late     a second write in main after the reader is created
;   deep     main calls a function that calls the writer
;   tstore   the reader routine writes g
;   wrapper  the logger's start routine arrives as a parameter
;   once     a pthread_once callback starts the reader before the write
;   ctor     a constructor starts a thread
;   setjmp   main calls a returns_twice function
;   escape   after the write main stores g's address
;   libwrite the write is memset's, in a multi-threaded context
; Audit A37b's, each rejected: stdspawn and tfnspawn (a std:: member or a
; thread-free name runs program code that starts the reader; N1), mhook (a
; runtime hook the program defines; N2), funopen, fopencookie and printfreg
; (code a library runs for the program; N3, M1), retfp, twolevel, cbarg and
; phisel (a called pointer a library may have produced; N4), sigproto and
; sigptr (signal through a mismatched prototype and through a pointer; L2),
; named (a function the symbol list names, reached by an indirect call),
; sa_sigvec and sa_sigaction (sigaction's relatives). And the residual the
; premise next to A2 states, admitted: a library's pointer that reaches the
; call through the program's own memory (residual). Audit A37c's: tsanhook (the
; program defines a runtime callback, __tsan_on_report; C1) and finiarr (an
; exit function placed by a section attribute; C2), rejected; retfp now takes
; its pointer from malloc, which runs no program code, so only the call
; through the returned pointer rejects it, and its twin retfp2, which does not
; call it, is read-only (C3); vetted (the
; logger calls raise and exit, main calls fork before the write) is read-only,
; and its twin vetatexit, with an atexit function that reads g, is rejected.
; With assertions, the debug output pins why each new negative is rejected.

; DEFINE: %{wp} = -tsan-whole-program -tsan-external-symbols=%t/ext.txt
; RUN: rm -rf %t && split-file %s %t
; RUN: opt < %t/ok.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=RO
; RUN: opt < %t/ok.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots=false %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/early.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/reach.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/icall.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/icall2.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=RO
; RUN: opt < %t/twice.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/nested.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/unknown.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/asm.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=RO
; RUN: opt < %t/asm2.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/handler.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO

; RUN: opt < %t/ok.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/perunit.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/perunit.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/stdcb.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/dlsym.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/sigact.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/dtor.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/loop.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/late.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/deep.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/tstore.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/wrapper.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/once.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/ctor.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/setjmp.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/escape.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/libwrite.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/tfn.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-thread-free-names=loop %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO

; RUN: %if asserts %{ opt < %t/ok.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-UNIT %}
; RUN: %if asserts %{ opt < %t/perunit.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-PERUNIT %}
; RUN: %if asserts %{ opt < %t/stdcb.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-REACH %}
; RUN: %if asserts %{ opt < %t/tfn.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-thread-free-names=loop -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-REACH %}
; RUN: %if asserts %{ opt < %t/dlsym.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-DLSYM %}
; RUN: %if asserts %{ opt < %t/sigact.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-SIGACT %}
; RUN: %if asserts %{ opt < %t/dtor.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-DTOR %}

; RUN: opt < %t/stdspawn.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/tfnspawn.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-thread-free-names=evloop -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/mhook.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/funopen.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/fopencookie.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/printfreg.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/retfp.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/retfp2.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=RO
; RUN: opt < %t/tsanhook.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/finiarr.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/vetted.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=RO
; RUN: opt < %t/vetatexit.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/sigproto.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/sigptr.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/named.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-external-symbols=%t/ext-peek.txt -tsan-whole-program -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/sa_sigvec.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/sa_sigaction.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/twolevel.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/cbarg.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-thread-free-names=lib_poll -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/phisel.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-thread-free-names=lib_a,lib_b -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=NO
; RUN: opt < %t/residual.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-thread-free-names=lib_get -tsan-whole-program -tsan-external-symbols=%t/ext.txt -disable-output 2>&1 | FileCheck %s --check-prefix=RO
; RUN: %if asserts %{ opt < %t/early.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-EARLY %}
; RUN: %if asserts %{ opt < %t/reach.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-REACHMOD %}
; RUN: %if asserts %{ opt < %t/icall.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-ICALL %}
; RUN: %if asserts %{ opt < %t/twice.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-TWICE %}
; RUN: %if asserts %{ opt < %t/nested.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-NESTED %}
; RUN: %if asserts %{ opt < %t/unknown.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-UNKNOWN %}
; RUN: %if asserts %{ opt < %t/handler.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-HANDLER %}
; RUN: %if asserts %{ opt < %t/asm2.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-ASM2 %}
; RUN: %if asserts %{ opt < %t/loop.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-LOOP %}
; RUN: %if asserts %{ opt < %t/late.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-LATE %}
; RUN: %if asserts %{ opt < %t/deep.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-DEEP %}
; RUN: %if asserts %{ opt < %t/tstore.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-TSTORE %}
; RUN: %if asserts %{ opt < %t/wrapper.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-WRAPPER %}
; RUN: %if asserts %{ opt < %t/once.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-ONCE %}
; RUN: %if asserts %{ opt < %t/ctor.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-CTOR %}
; RUN: %if asserts %{ opt < %t/setjmp.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-SETJMP %}
; RUN: %if asserts %{ opt < %t/escape.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-ESCAPE %}
; RUN: %if asserts %{ opt < %t/libwrite.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-LIBWRITE %}
; RUN: %if asserts %{ opt < %t/stdspawn.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-STDSPAWN %}
; RUN: %if asserts %{ opt < %t/tfnspawn.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-thread-free-names=evloop -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-TFNSPAWN %}
; RUN: %if asserts %{ opt < %t/mhook.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-MHOOK %}
; RUN: %if asserts %{ opt < %t/funopen.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-FUNOPEN %}
; RUN: %if asserts %{ opt < %t/fopencookie.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-FOPENCOOKIE %}
; RUN: %if asserts %{ opt < %t/printfreg.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-PRINTFREG %}
; RUN: %if asserts %{ opt < %t/retfp.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-RETFP %}
; RUN: %if asserts %{ opt < %t/tsanhook.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-TSANHOOK %}
; RUN: %if asserts %{ opt < %t/finiarr.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots %{wp} -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-FINIARR %}
; RUN: %if asserts %{ opt < %t/sigproto.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-SIGPROTO %}
; RUN: %if asserts %{ opt < %t/sigptr.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-SIGPTR %}
; RUN: %if asserts %{ opt < %t/named.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-external-symbols=%t/ext-peek.txt -tsan-whole-program -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-NAMED %}
; RUN: %if asserts %{ opt < %t/sa_sigvec.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-SASIGVEC %}
; RUN: %if asserts %{ opt < %t/sa_sigaction.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-SASIGACTION %}
; RUN: %if asserts %{ opt < %t/twolevel.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-TWOLEVEL %}
; RUN: %if asserts %{ opt < %t/cbarg.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-thread-free-names=lib_poll -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-CBARG %}
; RUN: %if asserts %{ opt < %t/phisel.ll -passes='print<single-threaded>' -tsan-swmr-thread-roots -tsan-thread-free-names=lib_a,lib_b -tsan-whole-program -tsan-external-symbols=%t/ext.txt -debug-only=single-threaded -disable-output 2>&1 | FileCheck %s --check-prefix=WHY-PHISEL %}

; WHY-EARLY: thread roots: reader may run at {{.*}} and reaches reader
; WHY-REACHMOD: thread roots: logger may run at {{.*}} and reaches peek
; WHY-ICALL: thread roots: logger may run at {{.*}} and reaches peek
; WHY-TWICE: thread roots: reader may run at {{.*}} and reaches reader
; WHY-NESTED: thread roots: reader may run at {{.*}} and reaches reader
; WHY-UNKNOWN: thread roots: an unknown thread may run at {{.*}} (started on the way to it)
; WHY-HANDLER: thread roots: handler may run at {{.*}} and reaches handler
; WHY-ASM2: thread roots: an unknown thread may run at {{.*}} (started on the way to it)
; WHY-LOOP: thread roots: reader may run at {{.*}} and reaches reader
; WHY-LATE: thread roots: reader may run at {{.*}} and reaches reader
; WHY-DEEP: thread roots: the writer init is not called only from main
; WHY-TSTORE: thread roots: the writer reader may run outside a call from main
; WHY-WRAPPER: thread roots: an unknown thread may run at {{.*}} (started on the way to it)
; WHY-ONCE: thread roots: reader may run at {{.*}} and reaches reader
; WHY-CTOR: thread roots: an unknown thread may run at {{.*}} (started on the way to it)
; WHY-SETJMP: thread roots: no main with one activation
; WHY-ESCAPE: address escapes at:
; WHY-LIBWRITE: written by a library call in MT context:
; WHY-STDSPAWN: thread roots: reader may run at {{.*}} and reaches reader
; WHY-TFNSPAWN: thread roots: reader may run at {{.*}} and reaches reader
; WHY-MHOOK: thread roots: the module registers code the model cannot see
; WHY-TSANHOOK: thread roots: the module registers code the model cannot see
; WHY-FINIARR: thread roots: the module registers code the model cannot see
; WHY-FUNOPEN: thread roots: the module registers code the model cannot see
; WHY-FOPENCOOKIE: thread roots: the module registers code the model cannot see
; WHY-PRINTFREG: thread roots: the module registers code the model cannot see
; WHY-RETFP: thread roots: an unknown thread may run at {{.*}} (started by a thread alive there)
; WHY-SIGPROTO: thread roots: handler may run at {{.*}} and reaches handler
; WHY-SIGPTR: thread roots: handler may run at {{.*}} and reaches handler
; WHY-NAMED: thread roots: logger may run at {{.*}} and reaches peek
; WHY-SASIGVEC: thread roots: h may run at {{.*}} and reaches h
; WHY-SASIGACTION: thread roots: h may run at {{.*}} and reaches h
; WHY-TWOLEVEL: thread roots: an unknown thread may run at {{.*}} (started on the way to it)
; WHY-CBARG: thread roots: an unknown thread may run at {{.*}} (started by a thread alive there)
; WHY-PHISEL: thread roots: an unknown thread may run at {{.*}} (started on the way to it)
; WHY-UNIT:    thread roots: not a whole-program compile
; WHY-PERUNIT: thread roots: an unknown thread may run at {{.*}} (started on the way to it)
; WHY-REACH:   thread roots: logger may run at {{.*}} and reaches
; WHY-DLSYM:   thread roots: the module registers code the model cannot see
; WHY-SIGACT:  thread roots: h may run at {{.*}} and reaches h
; WHY-DTOR:    thread roots: fini may run at {{.*}} and reaches fini

; RO:      Read-Only Globals
; RO:      {{^  g$}}
; NO:      Read-Only Globals
; NO-NOT:  {{^  g$}}

;--- ok.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- early.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  call void @init()
  ret i32 0
}

;--- reach.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal void @peek() {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) {
  call void @peek()
  ret ptr null
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- icall.ll
@g = internal global i32 0
@fp = internal global ptr @peek
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal void @peek() {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) {
  %f = load ptr, ptr @fp
  call void %f()
  ret ptr null
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- icall2.ll
@g = internal global i32 0
@fp = internal global ptr @peek
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal void @peek() {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) {
  %f = load ptr, ptr @fp
  %r = call i32 %f(i32 1)
  ret ptr null
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- twice.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  call void @init()
  ret i32 0
}

;--- nested.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal ptr @logger(ptr %a) {
  %t = alloca i64
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  ret i32 0
}

;--- unknown.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare void @lib_start()
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @lib_start()
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- handler.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare ptr @signal(i32, ptr)
define internal void @handler(i32 %s) {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %s = call ptr @signal(i32 1, ptr @handler)
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- asm.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  %x = call i32 asm "cpuid\0Acrc32b\09$1, $0", "=r,r"(i32 1)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- asm2.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  %x = call i32 asm "syscall", "=r,r"(i32 1)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- ext.txt
# tsan-external-symbols v1

;--- perunit.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
@hook = external global ptr
define i32 @get_g() {
  %v = load i32, ptr @g
  ret i32 %v
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  %f = load ptr, ptr @hook
  call void %f()
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- stdcb.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare ptr @_ZNSolsEi(ptr, i32)
@vt = internal constant [1 x ptr] [ptr @overflow]
define internal i32 @overflow(ptr %s, i32 %c) {
  %v = load i32, ptr @g
  ret i32 %v
}
define internal ptr @logger(ptr %a) {
  %r = call ptr @_ZNSolsEi(ptr %a, i32 1)
  ret ptr null
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- tfn.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare void @loop()
@slot = internal global ptr @cb
define internal void @cb() {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) {
  call void @loop()
  ret ptr null
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- dlsym.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
@name = private constant [5 x i8] c"peek\00"
declare ptr @dlsym(ptr, ptr)
define void @peek() {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) {
  %f = call ptr @dlsym(ptr null, ptr @name)
  call void %f()
  ret ptr null
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- sigact.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare i32 @sigaction(i32, ptr, ptr)
define internal void @h(i32 %s) {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %sa = alloca [152 x i8]
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  store ptr @h, ptr %sa
  %r = call i32 @sigaction(i32 10, ptr %sa, ptr null)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- dtor.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
@llvm.global_dtors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @fini, ptr null }]
define internal void @fini() {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- loop.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
@n = internal global i32 3
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
entry:
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  br label %l
l:
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  %k = load i32, ptr @n
  %c = icmp eq i32 %k, 0
  br i1 %c, label %l, label %e
e:
  ret i32 0
}

;--- late.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  store i32 2, ptr @g
  ret i32 0
}

;--- deep.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define internal void @a() {
  call void @init()
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @a()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- tstore.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  store i32 3, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- wrapper.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define internal void @spawn(ptr %fn) {
  %t = alloca i64
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr %fn, ptr null)
  ret void
}
define i32 @main() {
  %t = alloca i64
  call void @spawn(ptr @logger)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- once.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
@ctl = internal global i32 0
declare i32 @pthread_once(ptr, ptr)
define internal void @starter() {
  %t = alloca i64
  %c = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret void
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  %o = call i32 @pthread_once(ptr @ctl, ptr @starter)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- ctor.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @c, ptr null }]
define internal void @c() {
  %t = alloca i64
  %r = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  ret void
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- setjmp.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare i32 @setjmp(ptr) returns_twice
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %buf = alloca [200 x i8]
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  %j = call i32 @setjmp(ptr %buf)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- escape.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
@slot = internal global ptr null
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  store ptr @g, ptr @slot
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- libwrite.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare ptr @memset(ptr, i32, i64)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  %r = call ptr @memset(ptr @g, i32 1, i64 4)
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- ext-peek.txt
# tsan-external-symbols v1
peek

;--- stdspawn.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare ptr @_ZNSolsEi(ptr, i32)
@vt = internal constant [1 x ptr] [ptr @overflow]
define internal i32 @overflow(ptr %s, i32 %c) {
  %t = alloca i64
  %r = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 %c
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  %o = call ptr @_ZNSolsEi(ptr null, i32 1)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- tfnspawn.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare void @evloop()
@slot = internal global ptr @cbspawn
define internal void @cbspawn() {
  %t = alloca i64
  %r = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret void
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @evloop()
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- mhook.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare ptr @malloc(i64)
define void @__sanitizer_malloc_hook(ptr %p, i64 %n) {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) {
  %m = call ptr @malloc(i64 8)
  ret ptr null
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- funopen.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare ptr @funopen(ptr, ptr, ptr, ptr, ptr)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %f = call ptr @funopen(ptr null, ptr null, ptr null, ptr null, ptr null)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- fopencookie.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare ptr @fopencookie(ptr, ptr, ptr)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %f = call ptr @fopencookie(ptr null, ptr null, ptr null)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- printfreg.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare i32 @register_printf_function(i32, ptr, ptr)
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %f = call i32 @register_printf_function(i32 81, ptr null, ptr null)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- retfp.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare ptr @malloc(i64)
define internal ptr @logger(ptr %a) {
  %f = call ptr @malloc(i64 8)
  call void %f()
  ret ptr null
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- sigproto.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare ptr @signal(i32, ptr)
define internal void @handler(i32 %s) {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %s = call ptr (i32, ptr, i32) @signal(i32 1, ptr @handler, i32 0)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- sigptr.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare ptr @signal(i32, ptr)
@sigp = internal global ptr @signal
define internal void @handler(i32 %s) {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %sp = load ptr, ptr @sigp
  %s = call ptr %sp(i32 1, ptr @handler)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- named.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
@fp = internal global ptr null
define void @peek() {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) {
  %f = load ptr, ptr @fp
  call void %f()
  ret ptr null
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- sa_sigvec.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare i32 @sigvec(i32, ptr, ptr)
define internal void @h(i32 %s) {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %sa = alloca [152 x i8]
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  store ptr @h, ptr %sa
  %r = call i32 @sigvec(i32 10, ptr %sa, ptr null)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- sa_sigaction.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare i32 @__sigaction(i32, ptr, ptr)
define internal void @h(i32 %s) {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %sa = alloca [152 x i8]
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  store ptr @h, ptr %sa
  %r = call i32 @__sigaction(i32 10, ptr %sa, ptr null)
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- twolevel.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
@lib_ops_p = external global ptr
define internal void @cb() {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  %o = load ptr, ptr @lib_ops_p
  %fp = getelementptr i8, ptr %o, i64 8
  %f = load ptr, ptr %fp
  call void %f(ptr @cb)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- cbarg.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare void @lib_poll()
@tab = internal global ptr @cbk
define internal void @cbk(ptr %fp) {
  call void %fp()
  ret void
}
define internal ptr @logger(ptr %a) {
  call void @lib_poll()
  ret ptr null
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- phisel.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare void @lib_a()
declare void @lib_b()
@n = internal global i32 0
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  %k = load i32, ptr @n
  %c = icmp eq i32 %k, 0
  %f = select i1 %c, ptr @lib_a, ptr @lib_b
  call void %f()
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- residual.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare ptr @lib_get()
@slotfp = internal global ptr null
define internal ptr @logger(ptr %a) {
  %f = load ptr, ptr @slotfp
  call void %f()
  ret ptr null
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  %p = call ptr @lib_get()
  store ptr %p, ptr @slotfp
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- retfp2.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare ptr @malloc(i64)
@sink = internal global ptr null
define internal ptr @logger(ptr %a) {
  %f = call ptr @malloc(i64 8)
  store volatile ptr %f, ptr @sink
  ret ptr null
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- tsanhook.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
define void @__tsan_on_report(ptr %r) {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- finiarr.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
@fini_ptr = internal global ptr @fini, section ".fini_array"
@llvm.used = appending global [1 x ptr] [ptr @fini_ptr], section "llvm.metadata"
define internal void @fini() {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) { ret ptr null }
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- vetted.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare i32 @fork()
declare i32 @raise(i32)
declare void @exit(i32)
define internal ptr @logger(ptr %a) {
  %r = call i32 @raise(i32 10)
  call void @exit(i32 0)
  unreachable
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %p = call i32 @fork()
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}

;--- vetatexit.ll
@g = internal global i32 0
declare i32 @pthread_create(ptr, ptr, ptr, ptr)
declare i32 @fork()
declare i32 @raise(i32)
declare void @exit(i32)
declare i32 @atexit(ptr)
define internal void @fin() {
  %v = load i32, ptr @g
  ret void
}
define internal ptr @logger(ptr %a) {
  %r = call i32 @raise(i32 10)
  call void @exit(i32 0)
  unreachable
}
define internal ptr @reader(ptr %a) {
  %v = load i32, ptr @g
  ret ptr null
}
define internal void @init() {
  store i32 1, ptr @g
  ret void
}
define i32 @main() {
  %t = alloca i64
  %x = call i32 @atexit(ptr @fin)
  %p = call i32 @fork()
  %c1 = call i32 @pthread_create(ptr %t, ptr null, ptr @logger, ptr null)
  call void @init()
  %c2 = call i32 @pthread_create(ptr %t, ptr null, ptr @reader, ptr null)
  ret i32 0
}
