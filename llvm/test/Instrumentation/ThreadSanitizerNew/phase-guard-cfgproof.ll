; Phase guard: CFG-TABLE by a whole-program check (tsan-phase-summary). The
; linked module below has four units, told apart by their debug info: config.c
; (the table T, its dict configs, the code that copies entries and reads them
; back; and a second table V whose entries four builders make in place, each
; writing only its own variant of a union), dict.c, server.c and zmalloc.c. As written, the table's entries and
; copies are read only by config.c, so the record proves it; the base also
; holds each accepted shape a mutation below departs from (the created dict
; expanded, an array of entries, an entry returned within the unit, a type
; callback that ignores the dict, dictEmpty without a callback, dictSize's
; reads, the key read, comparisons with null or another entry). Each mutation
; Mk (a line ";Mk " enabled, a line ending in ";-Mk", or in a list of such
; names after ";-", dropped) adds one route
; against it, and the record must not prove it:
;   M1   another unit names the dict
;   M2   a copy passed to another unit
;   M3   a copy's address stored to memory
;   M4   a copy's address as an integer
;   M5   a partial copy
;   M6   a load at an unknown offset
;   M7   a load across part of the member pointer
;   M8   an interface function of another unit
;   M9   a dict type with a valDup
;   M10  the dict passed to a dict.c function without a role (dictScan, which
;        hands entries to a callback parameter)
;   M60  the dict passed to dictGetRandomKey, which has the role of dictFind but
;        is not on dict.c's list (P-DICT covers the list only; audit A63)
;   M11  a member pointer passed to another unit
;   M12  an entry built in config.c with an interface function of another unit (addModule*Config's shape)
;   M13  the same, copied into the dict by a helper (registerConfigValue's shape)
;   M14  A57 H1, the dict stored into configs also passed to another unit
;   M15  A57 H1, configs initialized to another dict
;   M16  A57 M1, a second table of config.c, with serverInit, registered through regCfg
;   M17  A57 M1, an entry another unit builds, registered through regCfg
;   M18  A57 M1, an array of entries given another unit's object
;   M19  A57 M1, an interface function's address taken by another unit
;   M20  A57 M1, an interface function read from an entry and stored
;   M21  A57 M1, an interface function called with something other than an entry
;   M22  A57 M2, another unit creates a dict of the config dict's type
;   M23  A57 M2, config.c creates a dict of the type that is not a config dict
;   M24  A57 M2, a type callback that uses the dict it is handed
;   M25  A57 M2, dictEmpty with a callback
;   M26  A57 M3, a dict's table pointer read as an integer
;   M27  A57 M3, an entry's key read wider than the key
;   M28  A57 L1, an entry compared with another unit's address
;   M29  A57 L1, a member pointer compared with something other than null
;   M30  A57 L1, the freeing function compares the value
;   M31  A57 L1, a config dict compared with another unit's address
;   M32  A57 L1, an array of entries compared with another unit's address
;   M33  an entry returned to another unit
;   M34  A57 L2, the dict functions from a dict.c of another directory
;   M35  A57 L3, the table's source without a checksum to bind the record to
;   M36  A57b N1, an entry in memory the unit allocates and never writes
;   M37  A57b N1, an array of entries with a slot nothing writes
;   M38  A57b N1, an entry undefined on one path
;   M39  A57b N2, an interface function at a misaligned offset of a packed entry
;   M40  A57b L2, a second layout of dictEntry in the program
;   M41  A57b N1, an entry built in place whose memset leaves the member pointer unwritten
;   M42  A57b N1 (V), generic code reads the union word some builders leave unwritten
;   M43  A57b N1 (V), enum's own set function reads the word its builder never writes
;   M44  A57b N1 (V), an entry set through another entry's field
;   M45  A57b N1 (V), the numeric field read without the test of the type
;   M46  A57b N1 (V), the type also written outside the builders
;   M47  A57b N1 (V), the enum builder giving numeric's type
;   M48  A57b N1 (V), an entry written only in part copied whole
;   M49  A57c N1a, an entry copied into memory of two entries
;   M51  A57c N1b, a local's field read through an address made before its lifetime starts
;   M52  A57c N1c, an entry moved onto itself
;   M53  A57c N1d, an entry's name stored from a select with an undef arm
; dict.c is checked as a container unit (P-DICT as a check: C1-C5); each of
; these refuses it, and so the proof:
;   M54  dictAdd reads the bytes of the value it is given (C1)
;   M55  dictAdd stores the value into a global (C2)
;   M56  dictAdd hands the entry to a function of another unit (C3)
;   M57  dictAdd hands the dict to a callback that is not the type's (C3)
;   M58  dictExpand rewrites the dict's type (C4)
;   M59  dictFetchValue returns an entry: its kind no longer fits the role its
;        name has (C5)
; The container check runs beside P-DICT (A63 found routes it accepts): a dict
; function counts only if it is on the list and has its name's role.
; The record's line names the table's source by its checksum and the program
; by a digest of its sources. The table's own module then reports the proof
; when its source's checksum matches, or rests on the premise, or refuses
; under -tsan-phase-config-table-proof.

; RUN: rm -rf %t && split-file %s %t
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/ok -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/base.ll 2>&1 | FileCheck %s --check-prefix=OKWARN --allow-empty
; RUN: FileCheck %s --check-prefix=OK < %t/ok/phase_summary.txt
; RUN: sed -E -e 's/^;M1 //' -e '/;-(M[0-9]+ )*M1( M[0-9]+)*$/d' %t/base.ll > %t/m1.ll
; RUN: sed -E -e 's/^;M2 //' -e '/;-(M[0-9]+ )*M2( M[0-9]+)*$/d' %t/base.ll > %t/m2.ll
; RUN: sed -E -e 's/^;M3 //' -e '/;-(M[0-9]+ )*M3( M[0-9]+)*$/d' %t/base.ll > %t/m3.ll
; RUN: sed -E -e 's/^;M4 //' -e '/;-(M[0-9]+ )*M4( M[0-9]+)*$/d' %t/base.ll > %t/m4.ll
; RUN: sed -E -e 's/^;M5 //' -e '/;-(M[0-9]+ )*M5( M[0-9]+)*$/d' %t/base.ll > %t/m5.ll
; RUN: sed -E -e 's/^;M6 //' -e '/;-(M[0-9]+ )*M6( M[0-9]+)*$/d' %t/base.ll > %t/m6.ll
; RUN: sed -E -e 's/^;M7 //' -e '/;-(M[0-9]+ )*M7( M[0-9]+)*$/d' %t/base.ll > %t/m7.ll
; RUN: sed -E -e 's/^;M8 //' -e '/;-(M[0-9]+ )*M8( M[0-9]+)*$/d' %t/base.ll > %t/m8.ll
; RUN: sed -E -e 's/^;M9 //' -e '/;-(M[0-9]+ )*M9( M[0-9]+)*$/d' %t/base.ll > %t/m9.ll
; RUN: sed -E -e 's/^;M10 //' -e '/;-(M[0-9]+ )*M10( M[0-9]+)*$/d' %t/base.ll > %t/m10.ll
; RUN: sed -E -e 's/^;M11 //' -e '/;-(M[0-9]+ )*M11( M[0-9]+)*$/d' %t/base.ll > %t/m11.ll
; RUN: sed -E -e 's/^;M12 //' -e '/;-(M[0-9]+ )*M12( M[0-9]+)*$/d' %t/base.ll > %t/m12.ll
; RUN: sed -E -e 's/^;M13 //' -e '/;-(M[0-9]+ )*M13( M[0-9]+)*$/d' %t/base.ll > %t/m13.ll
; RUN: sed -E -e 's/^;M14 //' -e '/;-(M[0-9]+ )*M14( M[0-9]+)*$/d' %t/base.ll > %t/m14.ll
; RUN: sed -E -e 's/^;M15 //' -e '/;-(M[0-9]+ )*M15( M[0-9]+)*$/d' %t/base.ll > %t/m15.ll
; RUN: sed -E -e 's/^;M16 //' -e '/;-(M[0-9]+ )*M16( M[0-9]+)*$/d' %t/base.ll > %t/m16.ll
; RUN: sed -E -e 's/^;M17 //' -e '/;-(M[0-9]+ )*M17( M[0-9]+)*$/d' %t/base.ll > %t/m17.ll
; RUN: sed -E -e 's/^;M18 //' -e '/;-(M[0-9]+ )*M18( M[0-9]+)*$/d' %t/base.ll > %t/m18.ll
; RUN: sed -E -e 's/^;M19 //' -e '/;-(M[0-9]+ )*M19( M[0-9]+)*$/d' %t/base.ll > %t/m19.ll
; RUN: sed -E -e 's/^;M20 //' -e '/;-(M[0-9]+ )*M20( M[0-9]+)*$/d' %t/base.ll > %t/m20.ll
; RUN: sed -E -e 's/^;M21 //' -e '/;-(M[0-9]+ )*M21( M[0-9]+)*$/d' %t/base.ll > %t/m21.ll
; RUN: sed -E -e 's/^;M22 //' -e '/;-(M[0-9]+ )*M22( M[0-9]+)*$/d' %t/base.ll > %t/m22.ll
; RUN: sed -E -e 's/^;M23 //' -e '/;-(M[0-9]+ )*M23( M[0-9]+)*$/d' %t/base.ll > %t/m23.ll
; RUN: sed -E -e 's/^;M24 //' -e '/;-(M[0-9]+ )*M24( M[0-9]+)*$/d' %t/base.ll > %t/m24.ll
; RUN: sed -E -e 's/^;M25 //' -e '/;-(M[0-9]+ )*M25( M[0-9]+)*$/d' %t/base.ll > %t/m25.ll
; RUN: sed -E -e 's/^;M26 //' -e '/;-(M[0-9]+ )*M26( M[0-9]+)*$/d' %t/base.ll > %t/m26.ll
; RUN: sed -E -e 's/^;M27 //' -e '/;-(M[0-9]+ )*M27( M[0-9]+)*$/d' %t/base.ll > %t/m27.ll
; RUN: sed -E -e 's/^;M28 //' -e '/;-(M[0-9]+ )*M28( M[0-9]+)*$/d' %t/base.ll > %t/m28.ll
; RUN: sed -E -e 's/^;M29 //' -e '/;-(M[0-9]+ )*M29( M[0-9]+)*$/d' %t/base.ll > %t/m29.ll
; RUN: sed -E -e 's/^;M30 //' -e '/;-(M[0-9]+ )*M30( M[0-9]+)*$/d' %t/base.ll > %t/m30.ll
; RUN: sed -E -e 's/^;M31 //' -e '/;-(M[0-9]+ )*M31( M[0-9]+)*$/d' %t/base.ll > %t/m31.ll
; RUN: sed -E -e 's/^;M32 //' -e '/;-(M[0-9]+ )*M32( M[0-9]+)*$/d' %t/base.ll > %t/m32.ll
; RUN: sed -E -e 's/^;M33 //' -e '/;-(M[0-9]+ )*M33( M[0-9]+)*$/d' %t/base.ll > %t/m33.ll
; RUN: sed -E -e 's/^;M34 //' -e '/;-(M[0-9]+ )*M34( M[0-9]+)*$/d' %t/base.ll > %t/m34.ll
; RUN: sed -E -e 's/^;M35 //' -e '/;-(M[0-9]+ )*M35( M[0-9]+)*$/d' %t/base.ll > %t/m35.ll
; RUN: sed -E -e 's/^;M36 //' -e '/;-(M[0-9]+ )*M36( M[0-9]+)*$/d' %t/base.ll > %t/m36.ll
; RUN: sed -E -e 's/^;M37 //' -e '/;-(M[0-9]+ )*M37( M[0-9]+)*$/d' %t/base.ll > %t/m37.ll
; RUN: sed -E -e 's/^;M38 //' -e '/;-(M[0-9]+ )*M38( M[0-9]+)*$/d' %t/base.ll > %t/m38.ll
; RUN: sed -E -e 's/^;M39 //' -e '/;-(M[0-9]+ )*M39( M[0-9]+)*$/d' %t/base.ll > %t/m39.ll
; RUN: sed -E -e 's/^;M40 //' -e '/;-(M[0-9]+ )*M40( M[0-9]+)*$/d' %t/base.ll > %t/m40.ll
; RUN: sed -E -e 's/^;M41 //' -e '/;-(M[0-9]+ )*M41( M[0-9]+)*$/d' %t/base.ll > %t/m41.ll
; RUN: sed -E -e 's/^;M42 //' -e '/;-(M[0-9]+ )*M42( M[0-9]+)*$/d' %t/base.ll > %t/m42.ll
; RUN: sed -E -e 's/^;M43 //' -e '/;-(M[0-9]+ )*M43( M[0-9]+)*$/d' %t/base.ll > %t/m43.ll
; RUN: sed -E -e 's/^;M44 //' -e '/;-(M[0-9]+ )*M44( M[0-9]+)*$/d' %t/base.ll > %t/m44.ll
; RUN: sed -E -e 's/^;M45 //' -e '/;-(M[0-9]+ )*M45( M[0-9]+)*$/d' %t/base.ll > %t/m45.ll
; RUN: sed -E -e 's/^;M46 //' -e '/;-(M[0-9]+ )*M46( M[0-9]+)*$/d' %t/base.ll > %t/m46.ll
; RUN: sed -E -e 's/^;M47 //' -e '/;-(M[0-9]+ )*M47( M[0-9]+)*$/d' %t/base.ll > %t/m47.ll
; RUN: sed -E -e 's/^;M48 //' -e '/;-(M[0-9]+ )*M48( M[0-9]+)*$/d' %t/base.ll > %t/m48.ll
; RUN: sed -E -e 's/^;M49 //' -e '/;-(M[0-9]+ )*M49( M[0-9]+)*$/d' %t/base.ll > %t/m49.ll
; RUN: sed -E -e 's/^;M51 //' -e '/;-(M[0-9]+ )*M51( M[0-9]+)*$/d' %t/base.ll > %t/m51.ll
; RUN: sed -E -e 's/^;M52 //' -e '/;-(M[0-9]+ )*M52( M[0-9]+)*$/d' %t/base.ll > %t/m52.ll
; RUN: sed -E -e 's/^;M53 //' -e '/;-(M[0-9]+ )*M53( M[0-9]+)*$/d' %t/base.ll > %t/m53.ll
; RUN: sed -E -e 's/^;M54 //' -e '/;-(M[0-9]+ )*M54( M[0-9]+)*$/d' %t/base.ll > %t/m54.ll
; RUN: sed -E -e 's/^;M55 //' -e '/;-(M[0-9]+ )*M55( M[0-9]+)*$/d' %t/base.ll > %t/m55.ll
; RUN: sed -E -e 's/^;M56 //' -e '/;-(M[0-9]+ )*M56( M[0-9]+)*$/d' %t/base.ll > %t/m56.ll
; RUN: sed -E -e 's/^;M57 //' -e '/;-(M[0-9]+ )*M57( M[0-9]+)*$/d' %t/base.ll > %t/m57.ll
; RUN: sed -E -e 's/^;M58 //' -e '/;-(M[0-9]+ )*M58( M[0-9]+)*$/d' %t/base.ll > %t/m58.ll
; RUN: sed -E -e 's/^;M59 //' -e '/;-(M[0-9]+ )*M59( M[0-9]+)*$/d' %t/base.ll > %t/m59.ll
; RUN: sed -E -e 's/^;M60 //' -e '/;-(M[0-9]+ )*M60( M[0-9]+)*$/d' %t/base.ll > %t/m60.ll
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s1 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m1.ll 2>&1 | FileCheck %s --check-prefix=M1
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s2 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m2.ll 2>&1 | FileCheck %s --check-prefix=M2
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s3 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m3.ll 2>&1 | FileCheck %s --check-prefix=M3
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s4 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m4.ll 2>&1 | FileCheck %s --check-prefix=M4
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s5 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m5.ll 2>&1 | FileCheck %s --check-prefix=M5
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s6 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m6.ll 2>&1 | FileCheck %s --check-prefix=M6
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s7 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m7.ll 2>&1 | FileCheck %s --check-prefix=M7
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s8 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m8.ll 2>&1 | FileCheck %s --check-prefix=M8
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s9 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m9.ll 2>&1 | FileCheck %s --check-prefix=M9
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s10 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m10.ll 2>&1 | FileCheck %s --check-prefix=M10
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s11 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m11.ll 2>&1 | FileCheck %s --check-prefix=M11
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s12 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m12.ll 2>&1 | FileCheck %s --check-prefix=M12
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s13 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m13.ll 2>&1 | FileCheck %s --check-prefix=M13
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s14 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m14.ll 2>&1 | FileCheck %s --check-prefix=M14
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s15 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m15.ll 2>&1 | FileCheck %s --check-prefix=M15
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s16 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m16.ll 2>&1 | FileCheck %s --check-prefix=M16
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s17 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m17.ll 2>&1 | FileCheck %s --check-prefix=M17
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s18 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m18.ll 2>&1 | FileCheck %s --check-prefix=M18
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s19 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m19.ll 2>&1 | FileCheck %s --check-prefix=M19
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s20 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m20.ll 2>&1 | FileCheck %s --check-prefix=M20
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s21 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m21.ll 2>&1 | FileCheck %s --check-prefix=M21
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s22 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m22.ll 2>&1 | FileCheck %s --check-prefix=M22
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s23 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m23.ll 2>&1 | FileCheck %s --check-prefix=M23
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s24 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m24.ll 2>&1 | FileCheck %s --check-prefix=M24
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s25 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m25.ll 2>&1 | FileCheck %s --check-prefix=M25
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s26 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m26.ll 2>&1 | FileCheck %s --check-prefix=M26
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s27 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m27.ll 2>&1 | FileCheck %s --check-prefix=M27
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s28 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m28.ll 2>&1 | FileCheck %s --check-prefix=M28
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s29 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m29.ll 2>&1 | FileCheck %s --check-prefix=M29
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s30 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m30.ll 2>&1 | FileCheck %s --check-prefix=M30
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s31 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m31.ll 2>&1 | FileCheck %s --check-prefix=M31
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s32 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m32.ll 2>&1 | FileCheck %s --check-prefix=M32
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s33 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m33.ll 2>&1 | FileCheck %s --check-prefix=M33
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s34 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m34.ll 2>&1 | FileCheck %s --check-prefix=M34
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s35 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m35.ll 2>&1 | FileCheck %s --check-prefix=M35
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s36 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m36.ll 2>&1 | FileCheck %s --check-prefix=M36
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s37 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m37.ll 2>&1 | FileCheck %s --check-prefix=M37
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s38 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m38.ll 2>&1 | FileCheck %s --check-prefix=M38
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s39 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m39.ll 2>&1 | FileCheck %s --check-prefix=M39
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s40 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m40.ll 2>&1 | FileCheck %s --check-prefix=M40
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s41 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m41.ll 2>&1 | FileCheck %s --check-prefix=M41
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s42 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m42.ll 2>&1 | FileCheck %s --check-prefix=M42
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s43 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m43.ll 2>&1 | FileCheck %s --check-prefix=M43
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s44 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m44.ll 2>&1 | FileCheck %s --check-prefix=M44
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s45 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m45.ll 2>&1 | FileCheck %s --check-prefix=M45
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s46 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m46.ll 2>&1 | FileCheck %s --check-prefix=M46
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s47 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m47.ll 2>&1 | FileCheck %s --check-prefix=M47
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s48 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m48.ll 2>&1 | FileCheck %s --check-prefix=M48
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s49 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m49.ll 2>&1 | FileCheck %s --check-prefix=M49
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s51 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m51.ll 2>&1 | FileCheck %s --check-prefix=M51
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s52 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m52.ll 2>&1 | FileCheck %s --check-prefix=M52
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s53 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m53.ll 2>&1 | FileCheck %s --check-prefix=M53
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s54 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m54.ll 2>&1 | FileCheck %s --check-prefix=M54
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s55 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m55.ll 2>&1 | FileCheck %s --check-prefix=M55
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s56 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m56.ll 2>&1 | FileCheck %s --check-prefix=M56
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s57 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m57.ll 2>&1 | FileCheck %s --check-prefix=M57
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s58 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m58.ll 2>&1 | FileCheck %s --check-prefix=M58
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s59 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m59.ll 2>&1 | FileCheck %s --check-prefix=M59
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-external-symbols=%t/ext.txt -tsan-summary-dir=%t/s60 -tsan-summary-id=t1 -tsan-phase-guard-spec=%t/cfg.spec %t/m60.ll 2>&1 | FileCheck %s --check-prefix=M60
; RUN: cat %t/s1/phase_summary.txt %t/s2/phase_summary.txt %t/s3/phase_summary.txt %t/s4/phase_summary.txt %t/s5/phase_summary.txt %t/s6/phase_summary.txt %t/s7/phase_summary.txt %t/s8/phase_summary.txt %t/s9/phase_summary.txt %t/s10/phase_summary.txt %t/s11/phase_summary.txt %t/s12/phase_summary.txt %t/s13/phase_summary.txt %t/s14/phase_summary.txt %t/s15/phase_summary.txt %t/s16/phase_summary.txt %t/s17/phase_summary.txt %t/s18/phase_summary.txt %t/s19/phase_summary.txt %t/s20/phase_summary.txt %t/s21/phase_summary.txt %t/s22/phase_summary.txt %t/s23/phase_summary.txt %t/s24/phase_summary.txt %t/s25/phase_summary.txt %t/s26/phase_summary.txt %t/s27/phase_summary.txt %t/s28/phase_summary.txt %t/s29/phase_summary.txt %t/s30/phase_summary.txt %t/s31/phase_summary.txt %t/s32/phase_summary.txt %t/s33/phase_summary.txt %t/s34/phase_summary.txt %t/s35/phase_summary.txt %t/s36/phase_summary.txt %t/s37/phase_summary.txt %t/s38/phase_summary.txt %t/s39/phase_summary.txt %t/s40/phase_summary.txt %t/s41/phase_summary.txt %t/s49/phase_summary.txt %t/s51/phase_summary.txt %t/s52/phase_summary.txt %t/s53/phase_summary.txt | FileCheck %s --check-prefix=NONE
; RUN: cat %t/s42/phase_summary.txt %t/s43/phase_summary.txt %t/s44/phase_summary.txt %t/s45/phase_summary.txt %t/s46/phase_summary.txt %t/s47/phase_summary.txt %t/s48/phase_summary.txt | FileCheck %s --check-prefix=NONEV
; The table's module, per unit: with the proof, without it, and required; and
; with a source of another checksum, or none, which the record does not prove.
; The program's digest, printed as a build passes it, is the record's; a proof
; is used only with it, and refused for another program or without one.
; RUN: opt -disable-output -passes=tsan-phase-summary -tsan-whole-program -tsan-phase-print-program-digest -tsan-external-symbols=%t/ext.txt -tsan-phase-guard-spec=%t/cfg.spec %t/base.ll > %t/digest.txt
; RUN: cat %t/digest.txt %t/ok/phase_summary.txt | FileCheck %s --check-prefix=DIG
; RUN: sed -e 's/c0ffee00c0ffee00c0ffee00c0ffee00/badbad00badbad00badbad00badbad00/' %t/unit.ll > %t/unit-other.ll
; RUN: sed -e 's/, checksumkind: CSK_MD5, checksum: "c0ffee00c0ffee00c0ffee00c0ffee00"//' %t/unit.ll > %t/unit-nosum.ll
; RUN: opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/ok -tsan-summary-id=t1 -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=UOK
; RUN: opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/s2 -tsan-summary-id=t1 -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=UPREM
; RUN: opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/s2 -tsan-summary-id=t1 -tsan-phase-config-table-proof -tsan-phase-program-digest=@%t/digest.txt -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=UREQ
; RUN: opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/ok -tsan-summary-id=t1 -tsan-phase-config-table-proof -tsan-phase-program-digest=@%t/digest.txt -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=UREQOK --implicit-check-not='phase guard refused'
; RUN: opt < %t/unit-other.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/ok -tsan-summary-id=t1 -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=UOTHER
; RUN: opt < %t/unit-other.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/ok -tsan-summary-id=t1 -tsan-phase-config-table-proof -tsan-phase-program-digest=@%t/digest.txt -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=UOTHERREQ
; RUN: opt < %t/unit-nosum.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/ok -tsan-summary-id=t1 -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=UNOSUM
; RUN: opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/ok -tsan-summary-id=t1 -tsan-phase-config-table-proof -tsan-phase-program-digest=0 -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=UDIG
; RUN: not opt < %t/unit.ll -passes='module(tsan-module),function(tsan)' -tsan-inline-hit-test -tsan-inline-hit-test-skip-single=fs -tsan-phase-guard-spec=%t/cfg.spec -tsan-use-analysis-summaries -tsan-summary-dir=%t/ok -tsan-summary-id=t1 -tsan-phase-config-table-proof -S -o /dev/null 2>&1 | FileCheck %s --check-prefix=UNODIG

; DIG: [[D:[0-9A-F]+]]
; DIG: config-table T proved {{[0-9A-F]+}} unit c0ffee00c0ffee00c0ffee00c0ffee00 program [[D]]{{$}}
; OKWARN-NOT: not proved
; OK: config-table T proved {{[0-9A-F]+}} unit c0ffee00c0ffee00c0ffee00c0ffee00 program {{[0-9A-F]+$}}
; OK: config-table V proved {{[0-9A-F]+}} unit c0ffee00c0ffee00c0ffee00c0ffee00 program {{[0-9A-F]+$}}
; M1: warning: tsan phase guard: config-table T is not proved over the whole program: {{.*}}configs, which another unit names in initConfigValues (config.c)
; M2: warning: tsan phase guard: config-table T is not proved over the whole program: an entry is passed to serverUse in initConfigValues (config.c)
; M3: warning: tsan phase guard: config-table T is not proved over the whole program: an entry's address is stored to memory in initConfigValues (config.c)
; M4: warning: tsan phase guard: config-table T is not proved over the whole program: an entry is used by ptrtoint in lookupData (config.c)
; M5: warning: tsan phase guard: config-table T is not proved over the whole program: an entry is copied other than whole into a fresh allocation in initConfigValues (config.c)
; M6: warning: tsan phase guard: config-table T is not proved over the whole program: an entry is loaded from at an unknown offset in lookupData (config.c)
; M7: warning: tsan phase guard: config-table T is not proved over the whole program: a load covers part of the member-pointer field in lookupData (config.c)
; M8: warning: tsan phase guard: config-table T is not proved over the whole program: an entry is passed to serverInit through its interface in {{[a-zA-Z]+}} (config.c)
; M9: warning: tsan phase guard: config-table T is not proved over the whole program: configs gets something other than a dict created with a type that never reads values in initConfigValues (config.c)
; M10: warning: tsan phase guard: config-table T is not proved over the whole program: dict.c, dictScan: an entry is given to a callback parameter (C3)
; M60: warning: tsan phase guard: config-table T is not proved over the whole program: a config dict, iterator or entry is passed to a function outside dict.c's list in lookupData (config.c)
; M11: warning: tsan phase guard: config-table T is not proved over the whole program: a member pointer is passed to serverUseMember in lookupData (config.c)
; M12: warning: tsan phase guard: config-table T is not proved over the whole program: an entry is passed to serverInit through its interface in {{[a-zA-Z]+}} (config.c)
; M13: warning: tsan phase guard: config-table T is not proved over the whole program: an entry is passed to serverInit through its interface in {{[a-zA-Z]+}} (config.c)
; M14: warning: tsan phase guard: config-table T is not proved over the whole program: a config dict, iterator or entry is passed to a function outside dict.c's list in initConfigValues (config.c)
; M15: warning: tsan phase guard: config-table T is not proved over the whole program: adds an entry to configs, which may hold a dict before the unit stores one in {{[a-zA-Z]+}} (config.c)
; M16: warning: tsan phase guard: config-table T is not proved over the whole program: an entry may come from outside the table and the unit's own memory (extra)
; M17: warning: tsan phase guard: config-table T is not proved over the whole program: an entry may come from outside the table and the unit's own memory in addModuleCfg (config.c)
; M18: warning: tsan phase guard: config-table T is not proved over the whole program: an array of entries gets something other than an entry in setCfgs (config.c)
; M19: warning: tsan phase guard: config-table T is not proved over the whole program: cfgInit, which takes an entry, has its address taken other than in an entry's interface in cfgInit (config.c)
; M20: warning: tsan phase guard: config-table T is not proved over the whole program: a function taking an entry leaves an interface field other than to be called in lookupData (config.c)
; M21: warning: tsan phase guard: config-table T is not proved over the whole program: an interface function that takes an entry, cfgInit, is called with something else in lookupData (config.c)
; M22: warning: tsan phase guard: config-table T is not proved over the whole program: configs gets something other than a dict created with a type that never reads values in initConfigValues (config.c)
; M23: warning: tsan phase guard: config-table T is not proved over the whole program: a dict of a config dict's type cfgType is not a config dict in setCfgs (config.c)
; M24: warning: tsan phase guard: config-table T is not proved over the whole program: configs gets something other than a dict created with a type that never reads values in initConfigValues (config.c)
; M25: warning: tsan phase guard: config-table T is not proved over the whole program: a config dict, iterator or entry is passed to dictEmpty in lookupData (config.c)
; M26: warning: tsan phase guard: config-table T is not proved over the whole program: a config dict, iterator or entry is used by getelementptr in lookupData (config.c)
; M27: warning: tsan phase guard: config-table T is not proved over the whole program: a config dict, iterator or entry is used by load in lookupData (config.c)
; M28: warning: tsan phase guard: config-table T is not proved over the whole program: an entry's address is compared with another value in lookupData (config.c)
; M29: warning: tsan phase guard: config-table T is not proved over the whole program: a member pointer is compared with something other than null in lookupData (config.c)
; M30: warning: tsan phase guard: config-table T is not proved over the whole program: configs gets something other than a dict created with a type that never reads values in initConfigValues (config.c)
; M31: warning: tsan phase guard: config-table T is not proved over the whole program: a config dict, iterator or entry is compared with another value in lookupData (config.c)
; M32: warning: tsan phase guard: config-table T is not proved over the whole program: an array of entries' address is compared with another value in setCfgs (config.c)
; M33: warning: tsan phase guard: config-table T is not proved over the whole program: an entry or a copy is used in serverFn (server.c)
; M34: warning: tsan phase guard: config-table T is not proved over the whole program: an entry is passed to dictAdd in {{[a-zA-Z]+}} (config.c)
; M35: warning: tsan phase guard: config-table T is not proved over the whole program: has no source checksum to bind the record to
; M36: warning: tsan phase guard: config-table T is not proved over the whole program: an entry may be read from memory the unit allocates before anything writes it (bytes {{[0-9]+}}..{{[0-9]+}}, read in {{[a-zA-Z]+}}) in addModuleCfg (config.c)
; M37: warning: tsan phase guard: config-table T is not proved over the whole program: an array of entries may be read before anything writes it in setCfgs (config.c)
; M38: warning: tsan phase guard: config-table T is not proved over the whole program: an entry may be undefined on some path in getCfg (config.c)
; M39: warning: tsan phase guard: config-table T is not proved over the whole program: holds a function at an offset that is not a multiple of the pointer size
; M40: warning: tsan phase guard: config-table T is not proved over the whole program: the debug info has no single layout of dict, dictEntry and dictType
; M41: warning: tsan phase guard: config-table T is not proved over the whole program: an entry may be read from memory the unit allocates before anything writes it (bytes 16..24, read in lookupData) in addModuleCfg (config.c)
; M42: warning: tsan phase guard: config-table V is not proved over the whole program: an entry may be read from memory the unit allocates before anything writes it (bytes 24..32, read in vLookup) in vAddModule (config.c)
; M43: warning: tsan phase guard: config-table V is not proved over the whole program: an entry may be read from memory the unit allocates before anything writes it (bytes 24..28, read in vEnumSet) in vAddModule (config.c)
; M44: warning: tsan phase guard: config-table V is not proved over the whole program: an entry may be read from memory the unit allocates before anything writes it (bytes 24..{{[0-9]+}}, read in {{[a-zA-Z]+}}) in vAddModule (config.c)
; M45: warning: tsan phase guard: config-table V is not proved over the whole program: an entry may be read from memory the unit allocates before anything writes it (bytes 24..32, read in vDefault) in vAddModule (config.c)
; M46: warning: tsan phase guard: config-table V is not proved over the whole program: an entry may be read from memory the unit allocates before anything writes it (bytes 24..32, read in vDefault) in vAddModule (config.c)
; M47: warning: tsan phase guard: config-table V is not proved over the whole program: an entry may be read from memory the unit allocates before anything writes it (bytes 24..32, read in vDefault) in vAddModule (config.c)
; M48: warning: tsan phase guard: config-table V is not proved over the whole program: an entry written only in part may be copied in vAddModule (config.c)
; M49: warning: tsan phase guard: config-table T is not proved over the whole program: an entry is copied other than whole into a fresh allocation in addModuleCfg (config.c)
; M51: warning: tsan phase guard: config-table T is not proved over the whole program: an entry may be read from memory the unit allocates before anything writes it (bytes {{[0-9]+}}..{{[0-9]+}}, read in {{[a-zA-Z]+}}) in localCfg (config.c)
; M52: warning: tsan phase guard: config-table T is not proved over the whole program: an entry may be read from memory the unit allocates before anything writes it (bytes {{[0-9]+}}..{{[0-9]+}}, read in {{[a-zA-Z]+}}) in addModuleCfg (config.c)
; M53: warning: tsan phase guard: config-table T is not proved over the whole program: an entry may be read from memory the unit allocates before anything writes it (bytes 0..8, read in {{[a-zA-Z]+}}) in addModuleCfg (config.c)
; M54: warning: tsan phase guard: config-table T is not proved over the whole program: dict.c, dictAdd: a value is dereferenced (C1)
; M55: warning: tsan phase guard: config-table T is not proved over the whole program: dict.c, dictAdd: a value is stored outside the dict's own memory (C2)
; M56: warning: tsan phase guard: config-table T is not proved over the whole program: dict.c, dictAdd: {{U's memory|an entry}} is given to serverUse (C3)
; M57: warning: tsan phase guard: config-table T is not proved over the whole program: dict.c, dictAdd: a dict is given to an indirect call (C3)
; M58: warning: tsan phase guard: config-table T is not proved over the whole program: dict.c, dictExpand: a dict's type is rewritten (C4)
; M59: warning: tsan phase guard: config-table T is not proved over the whole program: a config dict, iterator or entry is passed to {{a function outside dict.c's list|dictFetchValue}}
; NONE-NOT: config-table T proved
; NONEV-NOT: config-table V proved
; UOK: remark: tsan phase guard: config-table T: read only by its own unit (proved over the whole program, sources {{[0-9A-F]+}})
; UPREM: remark: tsan phase guard: config-table T: rests on CFG-TABLE (no line for it and this source in the whole-program record)
; UREQ: warning: tsan phase guard refused: config-table T is not proved over the whole program (no line for it and this source in the whole-program record)
; UREQOK: remark: tsan phase guard: config-table T: read only by its own unit (proved over the whole program, sources {{[0-9A-F]+}})
; UOTHER: remark: tsan phase guard: config-table T: rests on CFG-TABLE (no line for it and this source in the whole-program record)
; UOTHERREQ: warning: tsan phase guard refused: config-table T is not proved over the whole program (no line for it and this source in the whole-program record)
; UNOSUM: remark: tsan phase guard: config-table T: rests on CFG-TABLE (its definition has no source checksum to match the whole-program record)
; UDIG: warning: tsan phase guard refused: config-table T is not proved over the whole program (the whole-program record is for another program)
; UNODIG: LLVM ERROR: tsan phase guard: -tsan-phase-config-table-proof needs -tsan-phase-program-digest

;--- ext.txt
# tsan-external-symbols v1

;--- cfg.spec
config-table T @16
config-table V @16

;--- base.ll
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"

; An entry: { name, init (the interface), data (the member pointer, at 16) }.
%struct.entry = type { ptr, ptr, ptr }
%struct.srv = type { i64, i64 }

@.n0 = private constant [2 x i8] c"a\00"
@.n1 = private constant [2 x i8] c"b\00"
@srv = global %struct.srv zeroinitializer, align 8, !dbg !40
@T = global [3 x %struct.entry] [ ;-M39
  %struct.entry { ptr @.n0, ptr @cfgInit, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }, ;-M39
  %struct.entry { ptr @.n1, ptr @cfgInit, ptr @srv }, ;-M8 M39
;M8   %struct.entry { ptr @.n1, ptr @serverInit, ptr @srv },
  %struct.entry zeroinitializer], align 8, !dbg !30 ;-M39
; Under M39 a packed entry of the same size and member-pointer offset, its
; interface function at byte 4.
;M39 @T = global [3 x <{ i32, ptr, i32, ptr }>] [<{ i32, ptr, i32, ptr }> <{ i32 0, ptr @cfgInit, i32 0, ptr getelementptr inbounds (i8, ptr @srv, i64 8) }>, <{ i32, ptr, i32, ptr }> zeroinitializer, <{ i32, ptr, i32, ptr }> zeroinitializer], align 8, !dbg !30
; A second table of config.c's, registered only under M16.
@extra = global [1 x %struct.entry] [%struct.entry { ptr @.n1, ptr @serverInit, ptr @srv }], align 8, !dbg !34
@configs = global ptr null, align 8, !dbg !32 ;-M15
;M15 @configs = global ptr @someDict, align 8, !dbg !32
@someDict = global [64 x i8] zeroinitializer, align 8
@stash = global ptr null, align 8, !dbg !42
; A second table, V, for the in-place builders (A57b N1): an entry is { name,
; set (the interface), the member pointer (16), a word of the data union (24),
; the type (32) }. The numeric variant (type 1) keeps a check function in the
; word, the sds variant (2) an int flag; enum (3) and bool (4) nothing there.
%struct.ventry = type { ptr, ptr, ptr, ptr, i32 }
@V = global [3 x %struct.ventry] [
  %struct.ventry { ptr @.n0, ptr @vNumSet, ptr @srv, ptr @vNumCheck, i32 1 },
  %struct.ventry { ptr @.n1, ptr @vSdsSet, ptr getelementptr inbounds (i8, ptr @srv, i64 8), ptr null, i32 2 },
  %struct.ventry zeroinitializer], align 8, !dbg !36
@vconfigs = global ptr null, align 8
@vType = global [8 x ptr] [ptr null, ptr null, ptr null, ptr @cfgKeyCompare, ptr null, ptr @dictVanillaFree, ptr null, ptr null], align 8
; dictType: hashFunction, keyDup, valDup (16), keyCompare (24), keyDestructor,
; valDestructor (40), expandAllowed, dictEntryMetadataBytes (56).
@cfgType = global [8 x ptr] [ptr null, ptr null, ptr null, ptr @cfgKeyCompare, ptr null, ptr @dictVanillaFree, ptr null, ptr null], align 8, !dbg !44 ;-M9
;M9 @cfgType = global [8 x ptr] [ptr null, ptr null, ptr @dupVal, ptr @cfgKeyCompare, ptr null, ptr @dictVanillaFree, ptr null, ptr null], align 8, !dbg !44

; config.c
define void @cfgInit(ptr %c) !dbg !100 {
  %dp = getelementptr inbounds i8, ptr %c, i64 16
  %d = load ptr, ptr %dp, align 8
  store i64 1, ptr %d, align 8
  ret void
}

define void @initConfigValues() !dbg !101 {
  %dict = call ptr @dictCreate(ptr @cfgType), !dbg !1101
  store ptr %dict, ptr @configs, align 8
  %x = call i32 @dictExpand(ptr %dict, i64 3), !dbg !1101
;M14  call void @serverUse(ptr %dict), !dbg !1101
  %fp = getelementptr inbounds i8, ptr @T, i64 8
  %f = load ptr, ptr %fp, align 8
  call void %f(ptr @T), !dbg !1101
  %f1p = getelementptr inbounds i8, ptr @T, i64 32
  %f1 = load ptr, ptr %f1p, align 8
  %e1 = getelementptr inbounds i8, ptr @T, i64 24
  call void %f1(ptr %e1), !dbg !1101
  %n = call ptr @zmalloc(i64 24), !dbg !1101
  call void @llvm.memcpy.p0.p0.i64(ptr %n, ptr @T, i64 24, i1 false), !dbg !1101 ;-M5
;M5  call void @llvm.memcpy.p0.p0.i64(ptr %n, ptr @T, i64 12, i1 false), !dbg !1101
;M2  call void @serverUse(ptr %n), !dbg !1101
;M3  store ptr %n, ptr @stash, align 8
  %dd = load ptr, ptr @configs, align 8
  %r = call i32 @dictAdd(ptr %dd, ptr null, ptr %n), !dbg !1101
  ret void
}

; A module's entry, built in place (its interface and member pointer written
; before any other use) and added (addModule*Config), one built and copied in
; by a helper (registerConfigValue), and a zeroed one.
define void @addModuleCfg() !dbg !103 {
  %fl = load i8, ptr @someDict, align 1
  %flz = icmp eq i8 %fl, 0
  %nm = select i1 %flz, ptr null, ptr undef
  %m = call ptr @zmalloc(i64 24), !dbg !1103
  store ptr null, ptr %m, align 8 ;-M53
;M53  store ptr %nm, ptr %m, align 8
  %mi = getelementptr inbounds i8, ptr %m, i64 8
  store ptr @cfgInit, ptr %mi, align 8 ;-M12
;M12  store ptr @serverInit, ptr %mi, align 8
  %md = getelementptr inbounds i8, ptr %m, i64 16
  store ptr null, ptr %md, align 8
  %dd = load ptr, ptr @configs, align 8
  %r = call i32 @dictAdd(ptr %dd, ptr null, ptr %m), !dbg !1103
  %m2 = call ptr @zmalloc(i64 24), !dbg !1103
  store ptr null, ptr %m2, align 8
  %mi2 = getelementptr inbounds i8, ptr %m2, i64 8
  store ptr @cfgInit, ptr %mi2, align 8 ;-M13
;M13  store ptr @serverInit, ptr %mi2, align 8
  %md2 = getelementptr inbounds i8, ptr %m2, i64 16
  store ptr null, ptr %md2, align 8
  call void @regCfg(ptr %m2), !dbg !1103
  %z = call ptr @zcalloc(i64 24), !dbg !1103
  %rz = call i32 @dictAdd(ptr %dd, ptr null, ptr %z), !dbg !1103
;M49  %two = call ptr @zmalloc(i64 48), !dbg !1103
;M49  call void @llvm.memcpy.p0.p0.i64(ptr %two, ptr @T, i64 24, i1 false), !dbg !1103
;M49  %r49 = call i32 @dictAdd(ptr %dd, ptr null, ptr %two), !dbg !1103
;M52  %self = call ptr @zmalloc(i64 24), !dbg !1103
;M52  call void @llvm.memmove.p0.p0.i64(ptr %self, ptr %self, i64 24, i1 false), !dbg !1103
;M52  %r52 = call i32 @dictAdd(ptr %dd, ptr null, ptr %self), !dbg !1103
  ; Built in place as Redis's addModuleBoolConfig is: the name stored, the
  ; rest zeroed by a memset at an offset.
  %m3 = call ptr @zmalloc(i64 24), !dbg !1103
  store ptr null, ptr %m3, align 8
  %m3a = getelementptr inbounds i8, ptr %m3, i64 8
  call void @llvm.memset.p0.i64(ptr %m3a, i8 0, i64 16, i1 false), !dbg !1103 ;-M41
;M41  call void @llvm.memset.p0.i64(ptr %m3a, i8 0, i64 8, i1 false), !dbg !1103
  %r3 = call i32 @dictAdd(ptr %dd, ptr null, ptr %m3), !dbg !1103
;M36  %u = call ptr @zmalloc(i64 24), !dbg !1103
;M36  %ru = call i32 @dictAdd(ptr %dd, ptr null, ptr %u), !dbg !1103
;M16  call void @regCfg(ptr @extra), !dbg !1103
;M17  %tm = call ptr @serverTemplate(), !dbg !1103
;M17  call void @regCfg(ptr %tm), !dbg !1103
  ret void
}

define void @regCfg(ptr %config) !dbg !104 {
  %c = call ptr @zmalloc(i64 24), !dbg !1104
  call void @llvm.memcpy.p0.p0.i64(ptr %c, ptr %config, i64 24, i1 false), !dbg !1104
  %dd = load ptr, ptr @configs, align 8
  %r = call i32 @dictAdd(ptr %dd, ptr null, ptr %c), !dbg !1104
  ret void
}

define void @lookupData(ptr %name, i64 %off) !dbg !102 {
  %dd = load ptr, ptr @configs, align 8
  %u0p = getelementptr inbounds i8, ptr %dd, i64 24
  %u0 = load i64, ptr %u0p, align 8
  %u1p = getelementptr inbounds i8, ptr %dd, i64 32
  %u1 = load i64, ptr %u1p, align 8
;M26  %tp = getelementptr inbounds i8, ptr %dd, i64 8
;M26  %tt = load i64, ptr %tp, align 8
;M31  %dc = icmp ult ptr %dd, @srv
  %e = call ptr @dictFind(ptr %dd, ptr %name), !dbg !1102
  %k = load ptr, ptr %e, align 8
;M27  %kw = load i128, ptr %e, align 8
  %vp = getelementptr inbounds i8, ptr %e, i64 8
  %v = load ptr, ptr %vp, align 8
  %np = load ptr, ptr %v, align 8
  %mp = getelementptr inbounds i8, ptr %v, i64 16
  %m = load ptr, ptr %mp, align 8
  %mn = icmp eq ptr %m, null
;M29  %cm = icmp eq ptr %m, @srv
  store i64 2, ptr %m, align 8
  %vfp = getelementptr inbounds i8, ptr %v, i64 8
  %vf = load ptr, ptr %vfp, align 8
  call void %vf(ptr %v), !dbg !1102
;M20  store ptr %vf, ptr @stash, align 8
;M21  call void %vf(ptr %name), !dbg !1102
;M28  %cx = icmp ult ptr %v, @srv
;M4  %i = ptrtoint ptr %v to i64
;M6  %g = getelementptr inbounds i8, ptr %v, i64 %off
;M6  %gv = load i8, ptr %g, align 1
;M7  %h = getelementptr inbounds i8, ptr %v, i64 20
;M7  %hv = load i32, ptr %h, align 4
;M10  %rk = call i64 @dictScan(ptr %dd, i64 0, ptr @serverFn), !dbg !1102
;M60  %rk2 = call ptr @dictGetRandomKey(ptr %dd), !dbg !1102
;M11  call void @serverUseMember(ptr %m), !dbg !1102
  %it = call ptr @dictGetIterator(ptr %dd), !dbg !1102
  %e2 = call ptr @dictNext(ptr %it), !dbg !1102
  %vp2 = getelementptr inbounds i8, ptr %e2, i64 8
  %v2 = load ptr, ptr %vp2, align 8
  %c2 = icmp eq ptr %v2, null
  call void @dictReleaseIterator(ptr %it), !dbg !1102
  call void @dictEmpty(ptr %dd, ptr null), !dbg !1102 ;-M25
;M25  call void @dictEmpty(ptr %dd, ptr @serverCb), !dbg !1102
  ret void
}

; An array of entries (configSetCommand's set_configs, zeroed): filled with
; entries and null, read back, compared and called through, freed.
define void @setCfgs(ptr %name) !dbg !105 {
  %arr = call ptr @zcalloc(i64 16), !dbg !1105 ;-M37
;M37  %arr = call ptr @zmalloc(i64 24), !dbg !1105
  %v = call ptr @getCfg(ptr %name), !dbg !1105
  store ptr %v, ptr %arr, align 8
  %a1 = getelementptr inbounds i8, ptr %arr, i64 8
  store ptr null, ptr %a1, align 8 ;-M18
;M18  %o = call ptr @serverTemplate(), !dbg !1105
;M18  store ptr %o, ptr %a1, align 8
;M32  %hc = icmp ult ptr %arr, @srv
  %e = load ptr, ptr %arr, align 8
  %same = icmp eq ptr %e, %v
  %fp = getelementptr inbounds i8, ptr %e, i64 8
  %f = load ptr, ptr %fp, align 8
  %fnull = icmp eq ptr %f, null
  call void %f(ptr %e), !dbg !1105
  call void @zfree(ptr %arr), !dbg !1105
;M23  %od = call ptr @dictCreate(ptr @cfgType), !dbg !1105
;M23  call void @serverUse(ptr %od), !dbg !1105
  ret void
}

; A local entry (a loop body's), its init field's address hoisted before its
; lifetime starts; read through that address only after the local is zeroed.
define void @localCfg() !dbg !107 {
entry:
  %tmp = alloca [24 x i8], align 8
  %tf = getelementptr inbounds i8, ptr %tmp, i64 8
  br label %body
body:
  call void @llvm.lifetime.start.p0(i64 24, ptr %tmp)
;M51  call void @peekInit(ptr %tf), !dbg !1107
  call void @llvm.memset.p0.i64(ptr %tmp, i8 0, i64 24, i1 false), !dbg !1107
  call void @peekInit(ptr %tf), !dbg !1107 ;-M51
  call void @regCfg(ptr %tmp), !dbg !1107
  call void @llvm.lifetime.end.p0(i64 24, ptr %tmp)
  ret void
}
define void @peekInit(ptr %ifc) !dbg !108 {
  %f = load ptr, ptr %ifc, align 8
  %fz = icmp eq ptr %f, null
  ret void
}

; An entry returned within the unit (lookupConfig's shape), null on one path.
define ptr @getCfg(ptr %name) !dbg !106 {
entry:
  %dd = load ptr, ptr @configs, align 8
  %v = call ptr @dictFetchValue(ptr %dd, ptr %name), !dbg !1106
  %none = icmp eq ptr %name, null
  br i1 %none, label %skip, label %done
skip:
  br label %done
done:
  %p = phi ptr [ %v, %entry ], [ null, %skip ] ;-M38
;M38  %p = phi ptr [ %v, %entry ], [ undef, %skip ]
  ret ptr %p
}

; V's interface functions: each reads its own variant.
define void @vNumSet(ptr %c) !dbg !110 {
  %mp = getelementptr inbounds i8, ptr %c, i64 16
  %m = load ptr, ptr %mp, align 8
  %wp = getelementptr inbounds i8, ptr %c, i64 24
  %w = load ptr, ptr %wp, align 8
  %ok = call i32 %w(i64 1), !dbg !1110
  store i64 1, ptr %m, align 8
  ret void
}
define i32 @vNumCheck(i64 %x) !dbg !111 {
  ret i32 1
}
define void @vSdsSet(ptr %c) !dbg !112 {
  %mp = getelementptr inbounds i8, ptr %c, i64 16
  %m = load ptr, ptr %mp, align 8
  %fp = getelementptr inbounds i8, ptr %c, i64 24
  %f = load i32, ptr %fp, align 8
  %f64 = sext i32 %f to i64
  store i64 %f64, ptr %m, align 8
  ret void
}
define void @vEnumSet(ptr %c) !dbg !113 {
  %mp = getelementptr inbounds i8, ptr %c, i64 16
  %m = load ptr, ptr %mp, align 8
;M43  %wp = getelementptr inbounds i8, ptr %c, i64 24
;M43  %w = load i32, ptr %wp, align 8
  store i64 3, ptr %m, align 8
  ret void
}
define void @vBoolSet(ptr %c) !dbg !114 {
  %mp = getelementptr inbounds i8, ptr %c, i64 16
  %m = load ptr, ptr %mp, align 8
  store i64 4, ptr %m, align 8
  ret void
}
define void @vInit() !dbg !115 {
  %d = call ptr @dictCreate(ptr @vType), !dbg !1115
  store ptr %d, ptr @vconfigs, align 8
  %n = call ptr @zmalloc(i64 40), !dbg !1115
  call void @llvm.memcpy.p0.p0.i64(ptr %n, ptr @V, i64 40, i1 false), !dbg !1115
  %dd = load ptr, ptr @vconfigs, align 8
  %r = call i32 @dictAdd(ptr %dd, ptr null, ptr %n), !dbg !1115
  ret void
}
; The four builders, in place as Redis's addModule*Config, each giving its
; type: numeric writes every field, sds an int flag in the word, enum nothing in
; the word, bool zeroes from the member pointer on.
define void @vAddModule() !dbg !116 {
  %dd = load ptr, ptr @vconfigs, align 8
  %a = call ptr @zmalloc(i64 40), !dbg !1116
  store ptr null, ptr %a, align 8
  %a1 = getelementptr inbounds i8, ptr %a, i64 8
  store ptr @vNumSet, ptr %a1, align 8
  %a2 = getelementptr inbounds i8, ptr %a, i64 16
  store ptr null, ptr %a2, align 8
  %a3 = getelementptr inbounds i8, ptr %a, i64 24
  store ptr @vNumCheck, ptr %a3, align 8
  %a4 = getelementptr inbounds i8, ptr %a, i64 32
  store i32 1, ptr %a4, align 8
  %ra = call i32 @dictAdd(ptr %dd, ptr null, ptr %a), !dbg !1116
  %b = call ptr @zmalloc(i64 40), !dbg !1116
  store ptr null, ptr %b, align 8
  %b1 = getelementptr inbounds i8, ptr %b, i64 8
  store ptr @vSdsSet, ptr %b1, align 8
  %b2 = getelementptr inbounds i8, ptr %b, i64 16
  store ptr null, ptr %b2, align 8
  %b3 = getelementptr inbounds i8, ptr %b, i64 24
  store i32 0, ptr %b3, align 8
  %b4 = getelementptr inbounds i8, ptr %b, i64 32
  store i32 2, ptr %b4, align 8
  %rb = call i32 @dictAdd(ptr %dd, ptr null, ptr %b), !dbg !1116
  %c = call ptr @zmalloc(i64 40), !dbg !1116
  store ptr null, ptr %c, align 8
  %c1 = getelementptr inbounds i8, ptr %c, i64 8
  store ptr @vEnumSet, ptr %c1, align 8
  %c2 = getelementptr inbounds i8, ptr %c, i64 16
  store ptr null, ptr %c2, align 8
  %c4 = getelementptr inbounds i8, ptr %c, i64 32
  store i32 3, ptr %c4, align 8 ;-M47
;M47  store i32 1, ptr %c4, align 8
  %rc = call i32 @dictAdd(ptr %dd, ptr null, ptr %c), !dbg !1116
;M48  %cc = call ptr @zmalloc(i64 40), !dbg !1116
;M48  call void @llvm.memcpy.p0.p0.i64(ptr %cc, ptr %c, i64 40, i1 false), !dbg !1116
  %e = call ptr @zmalloc(i64 40), !dbg !1116
  store ptr null, ptr %e, align 8
  %e1 = getelementptr inbounds i8, ptr %e, i64 8
  store ptr @vBoolSet, ptr %e1, align 8
  %e2 = getelementptr inbounds i8, ptr %e, i64 16
  call void @llvm.memset.p0.i64(ptr %e2, i8 0, i64 24, i1 false), !dbg !1116
  %e4 = getelementptr inbounds i8, ptr %e, i64 32
  store i32 4, ptr %e4, align 8
  %re = call i32 @dictAdd(ptr %dd, ptr null, ptr %e), !dbg !1116
  ret void
}
; Generic code: an entry read back and set through its own field.
define void @vLookup(ptr %name) !dbg !117 {
  %dd = load ptr, ptr @vconfigs, align 8
  %v = call ptr @dictFetchValue(ptr %dd, ptr %name), !dbg !1117
  %sp = getelementptr inbounds i8, ptr %v, i64 8
  %s = load ptr, ptr %sp, align 8
  call void %s(ptr %v), !dbg !1117
;M42  %wp = getelementptr inbounds i8, ptr %v, i64 24
;M42  %w = load ptr, ptr %wp, align 8
;M44  %v2 = call ptr @dictFetchValue(ptr %dd, ptr null), !dbg !1117
;M44  %s2p = getelementptr inbounds i8, ptr %v2, i64 8
;M44  %s2 = load ptr, ptr %s2p, align 8
;M44  call void %s2(ptr %v), !dbg !1117
;M46  %tq = getelementptr inbounds i8, ptr %v, i64 32
;M46  store i32 1, ptr %tq, align 8
  ret void
}
; Generic code that reads a variant's field under a test of the type
; (Redis's performModuleConfigSetDefaultFromName).
define void @vDefault(ptr %name) !dbg !118 {
entry:
  %dd = load ptr, ptr @vconfigs, align 8
  %v = call ptr @dictFetchValue(ptr %dd, ptr %name), !dbg !1118
  %tp = getelementptr inbounds i8, ptr %v, i64 32
  %t = load i32, ptr %tp, align 8
  switch i32 %t, label %done [ i32 1, label %num ] ;-M45
;M45  br label %num
num:
  %wp = getelementptr inbounds i8, ptr %v, i64 24
  %w = load ptr, ptr %wp, align 8
  br label %done
done:
  ret void
}

; dict.c
define ptr @dictCreate(ptr %type) !dbg !200 {
  %d = call ptr @malloc(i64 56), !dbg !1200
  store ptr %type, ptr %d, align 8
  ret ptr %d
}
; It keeps the value, as dict.c's does: a dictAdd of another file is no free.
define i32 @dictAdd(ptr %d, ptr %k, ptr %v) !dbg !201 {
  %e = call ptr @malloc(i64 24), !dbg !1201
  store ptr %k, ptr %e, align 8
  %vs = getelementptr inbounds i8, ptr %e, i64 8
  store ptr %v, ptr %vs, align 8
  %tp = getelementptr inbounds i8, ptr %d, i64 8
  %t = load ptr, ptr %tp, align 8
  store ptr %e, ptr %t, align 8
;M54  %peek = load i8, ptr %v, align 1
;M55  store ptr %v, ptr @stash, align 8
;M56  call void @serverUse(ptr %e), !dbg !1201
;M57  %f = load ptr, ptr @stash, align 8
;M57  call void %f(ptr %d), !dbg !1201
  ret i32 0
}
define ptr @dictFind(ptr %d, ptr %k) !dbg !202 {
  ret ptr null
}
define ptr @dictGetIterator(ptr %d) !dbg !203 {
  %it = call ptr @malloc(i64 48), !dbg !1203
  store ptr %d, ptr %it, align 8
  ret ptr %it
}
define ptr @dictNext(ptr %it) !dbg !204 {
  ret ptr null
}
define void @dictReleaseIterator(ptr %it) !dbg !205 {
  ret void
}
; Hands each entry to its callback: no role.
define i64 @dictScan(ptr %d, i64 %c, ptr %fn) !dbg !210 {
  %tp = getelementptr inbounds i8, ptr %d, i64 8
  %t = load ptr, ptr %tp, align 8
  %e = load ptr, ptr %t, align 8
  call void %fn(ptr %e), !dbg !1210
  ret i64 0
}
define ptr @dictGetRandomKey(ptr %d) !dbg !206 {
  ret ptr null
}
define i32 @dictExpand(ptr %d, i64 %n) !dbg !207 {
;M58  store ptr null, ptr %d, align 8
  ret i32 0
}
define ptr @dictFetchValue(ptr %d, ptr %k) !dbg !208 {
;M59  %tp = getelementptr inbounds i8, ptr %d, i64 8
;M59  %t = load ptr, ptr %tp, align 8
;M59  %e = load ptr, ptr %t, align 8
;M59  ret ptr %e
  ret ptr null ;-M59
}
define void @dictEmpty(ptr %d, ptr %cb) !dbg !209 {
  %has = icmp ne ptr %cb, null
  br i1 %has, label %call, label %done
call:
  call void %cb(ptr %d), !dbg !1209
  br label %done
done:
  ret void
}

; server.c
define void @dictVanillaFree(ptr %d, ptr %v) !dbg !300 {
  call void @zfree(ptr %v), !dbg !1300
  ret void
}
define i32 @cfgKeyCompare(ptr %d, ptr %a, ptr %b) !dbg !306 {
;M24  %peek = load ptr, ptr %d, align 8
  ret i32 0
}
define void @serverUse(ptr %p) !dbg !301 {
  %b = load i8, ptr %p, align 1
  ret void
}
define void @serverInit(ptr %c) !dbg !302 {
  ret void
}
define ptr @dupVal(ptr %d, ptr %v) !dbg !303 {
  ret ptr %v
}
define void @serverUseMember(ptr %m) !dbg !304 {
  ret void
}
define ptr @serverTemplate() !dbg !307 {
  ret ptr @srv
}
define void @serverCb(ptr %d) !dbg !308 {
  ret void
}
define void @serverFn() !dbg !305 {
;M1  %x = load ptr, ptr @configs, align 8
;M19  store ptr @cfgInit, ptr @stash, align 8
;M22  %od = call ptr @dictCreate(ptr @cfgType), !dbg !1305
;M33  %gc = call ptr @getCfg(ptr null), !dbg !1305
;M33  call void @serverUse(ptr %gc), !dbg !1305
  ret void
}

; zmalloc.c
define ptr @zmalloc(i64 %n) !dbg !400 {
  %p = call ptr @malloc(i64 %n), !dbg !1400
  ret ptr %p
}
define ptr @zcalloc(i64 %n) !dbg !402 {
  %p = call ptr @calloc(i64 1, i64 %n), !dbg !1402
  ret ptr %p
}
define void @zfree(ptr %p) !dbg !401 {
  %z = icmp eq ptr %p, null
;M30  %zc = icmp ult ptr %p, @srv
  call void @free(ptr %p), !dbg !1401
  ret void
}

declare ptr @malloc(i64)
declare ptr @calloc(i64, i64)
declare void @free(ptr)
declare void @llvm.memcpy.p0.p0.i64(ptr, ptr, i64, i1)
declare void @llvm.memset.p0.i64(ptr, i8, i64, i1)
declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1)
declare void @llvm.lifetime.start.p0(i64, ptr)
declare void @llvm.lifetime.end.p0(i64, ptr)

!llvm.dbg.cu = !{!1, !2, !3, !4}
!llvm.module.flags = !{!5, !6}
!1 = distinct !DICompileUnit(language: DW_LANG_C11, file: !10, emissionKind: FullDebug, globals: !20)
!2 = distinct !DICompileUnit(language: DW_LANG_C11, file: !11, emissionKind: FullDebug, retainedTypes: !50)
!3 = distinct !DICompileUnit(language: DW_LANG_C11, file: !12, emissionKind: FullDebug, globals: !21)
!4 = distinct !DICompileUnit(language: DW_LANG_C11, file: !13, emissionKind: FullDebug)
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{i32 7, !"Dwarf Version", i32 5}
!10 = !DIFile(filename: "src/config.c", directory: "/r", checksumkind: CSK_MD5, checksum: "c0ffee00c0ffee00c0ffee00c0ffee00") ;-M35
;M35 !10 = !DIFile(filename: "src/config.c", directory: "/r")
!11 = !DIFile(filename: "src/dict.c", directory: "/r", checksumkind: CSK_MD5, checksum: "d1c7d1c7d1c7d1c7d1c7d1c7d1c7d1c7") ;-M34
;M34 !11 = !DIFile(filename: "deps/hiredis/dict.c", directory: "/r", checksumkind: CSK_MD5, checksum: "d1c7d1c7d1c7d1c7d1c7d1c7d1c7d1c7")
!12 = !DIFile(filename: "src/server.c", directory: "/r", checksumkind: CSK_MD5, checksum: "5e7e75e7e75e7e75e7e75e7e75e7e75e")
!13 = !DIFile(filename: "src/zmalloc.c", directory: "/r", checksumkind: CSK_MD5, checksum: "2a110c2a110c2a110c2a110c2a110c2a")
!14 = !DIBasicType(name: "long", size: 64, encoding: DW_ATE_signed)
!15 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
!16 = !DISubroutineType(types: !{null})
!17 = !DIBasicType(name: "unsigned long", size: 64, encoding: DW_ATE_unsigned)
!18 = !DIBasicType(name: "short", size: 16, encoding: DW_ATE_signed)
!19 = !DIBasicType(name: "signed char", size: 8, encoding: DW_ATE_signed_char)
!20 = !{!30, !32, !34, !36}
!21 = !{!40, !42, !44}
!30 = !DIGlobalVariableExpression(var: !31, expr: !DIExpression())
!31 = distinct !DIGlobalVariable(name: "T", scope: !1, file: !10, line: 1, type: !15, isLocal: false, isDefinition: true)
!32 = !DIGlobalVariableExpression(var: !33, expr: !DIExpression())
!33 = distinct !DIGlobalVariable(name: "configs", scope: !1, file: !10, line: 2, type: !15, isLocal: false, isDefinition: true)
!34 = !DIGlobalVariableExpression(var: !35, expr: !DIExpression())
!35 = distinct !DIGlobalVariable(name: "extra", scope: !1, file: !10, line: 3, type: !15, isLocal: false, isDefinition: true)
!36 = !DIGlobalVariableExpression(var: !37, expr: !DIExpression())
!37 = distinct !DIGlobalVariable(name: "V", scope: !1, file: !10, line: 4, type: !15, isLocal: false, isDefinition: true)
!40 = !DIGlobalVariableExpression(var: !41, expr: !DIExpression())
!41 = distinct !DIGlobalVariable(name: "srv", scope: !3, file: !12, line: 1, type: !14, isLocal: false, isDefinition: true)
!42 = !DIGlobalVariableExpression(var: !43, expr: !DIExpression())
!43 = distinct !DIGlobalVariable(name: "stash", scope: !3, file: !12, line: 2, type: !15, isLocal: false, isDefinition: true)
!44 = !DIGlobalVariableExpression(var: !45, expr: !DIExpression())
!45 = distinct !DIGlobalVariable(name: "cfgType", scope: !3, file: !12, line: 3, type: !15, isLocal: false, isDefinition: true)
!50 = !{!51, !55, !70, !502} ;-M40
;M40 !50 = !{!51, !55, !70, !502, !80}
; Under M40 a second dictEntry, its value slot elsewhere.
!80 = !DICompositeType(tag: DW_TAG_structure_type, name: "dictEntry", file: !12, size: 256, elements: !81)
!81 = !{!82, !83}
!82 = !DIDerivedType(tag: DW_TAG_member, name: "key", scope: !80, file: !12, baseType: !15, size: 64, offset: 0)
!83 = !DIDerivedType(tag: DW_TAG_member, name: "v", scope: !80, file: !12, baseType: !15, size: 64, offset: 128)
!51 = !DICompositeType(tag: DW_TAG_structure_type, name: "dictEntry", file: !11, size: 192, elements: !52)
!52 = !{!53, !54, !58}
!53 = !DIDerivedType(tag: DW_TAG_member, name: "key", scope: !51, file: !11, baseType: !15, size: 64, offset: 0)
!54 = !DIDerivedType(tag: DW_TAG_member, name: "v", scope: !51, file: !11, baseType: !15, size: 64, offset: 64)
!58 = !DIDerivedType(tag: DW_TAG_member, name: "next", scope: !51, file: !11, baseType: !15, size: 64, offset: 128)
!55 = !DICompositeType(tag: DW_TAG_structure_type, name: "dictType", file: !11, size: 512, elements: !56)
!56 = !{!60, !57, !61, !62, !59, !63}
!60 = !DIDerivedType(tag: DW_TAG_member, name: "keyDup", scope: !55, file: !11, baseType: !15, size: 64, offset: 64)
!57 = !DIDerivedType(tag: DW_TAG_member, name: "valDup", scope: !55, file: !11, baseType: !15, size: 64, offset: 128)
!61 = !DIDerivedType(tag: DW_TAG_member, name: "keyCompare", scope: !55, file: !11, baseType: !15, size: 64, offset: 192)
!62 = !DIDerivedType(tag: DW_TAG_member, name: "keyDestructor", scope: !55, file: !11, baseType: !15, size: 64, offset: 256)
!59 = !DIDerivedType(tag: DW_TAG_member, name: "valDestructor", scope: !55, file: !11, baseType: !15, size: 64, offset: 320)
!63 = !DIDerivedType(tag: DW_TAG_member, name: "dictEntryMetadataBytes", scope: !55, file: !11, baseType: !15, size: 64, offset: 448)
; struct dict: type, ht_table[2] (8), ht_used[2] (24), rehashidx (40),
; pauserehash (48), ht_size_exp[2] (50).
!70 = !DICompositeType(tag: DW_TAG_structure_type, name: "dict", file: !11, size: 448, elements: !71)
!71 = !{!72, !73, !74, !75, !76, !77}
!72 = !DIDerivedType(tag: DW_TAG_member, name: "type", scope: !70, file: !11, baseType: !15, size: 64, offset: 0)
!73 = !DIDerivedType(tag: DW_TAG_member, name: "ht_table", scope: !70, file: !11, baseType: !15, size: 128, offset: 64)
!74 = !DIDerivedType(tag: DW_TAG_member, name: "ht_used", scope: !70, file: !11, baseType: !17, size: 128, offset: 192)
!75 = !DIDerivedType(tag: DW_TAG_member, name: "rehashidx", scope: !70, file: !11, baseType: !14, size: 64, offset: 320)
!76 = !DIDerivedType(tag: DW_TAG_member, name: "pauserehash", scope: !70, file: !11, baseType: !18, size: 16, offset: 384)
!77 = !DIDerivedType(tag: DW_TAG_member, name: "ht_size_exp", scope: !70, file: !11, baseType: !19, size: 16, offset: 400)
!100 = distinct !DISubprogram(name: "cfgInit", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!101 = distinct !DISubprogram(name: "initConfigValues", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!102 = distinct !DISubprogram(name: "lookupData", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!103 = distinct !DISubprogram(name: "addModuleCfg", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!104 = distinct !DISubprogram(name: "regCfg", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!105 = distinct !DISubprogram(name: "setCfgs", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!106 = distinct !DISubprogram(name: "getCfg", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!107 = distinct !DISubprogram(name: "localCfg", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!108 = distinct !DISubprogram(name: "peekInit", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!110 = distinct !DISubprogram(name: "vNumSet", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!111 = distinct !DISubprogram(name: "vNumCheck", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!112 = distinct !DISubprogram(name: "vSdsSet", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!113 = distinct !DISubprogram(name: "vEnumSet", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!114 = distinct !DISubprogram(name: "vBoolSet", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!115 = distinct !DISubprogram(name: "vInit", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!116 = distinct !DISubprogram(name: "vAddModule", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!117 = distinct !DISubprogram(name: "vLookup", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!118 = distinct !DISubprogram(name: "vDefault", scope: !10, file: !10, type: !16, unit: !1, spFlags: DISPFlagDefinition)
!200 = distinct !DISubprogram(name: "dictCreate", scope: !11, file: !11, type: !510, unit: !2, spFlags: DISPFlagDefinition)
!201 = distinct !DISubprogram(name: "dictAdd", scope: !11, file: !11, type: !511, unit: !2, spFlags: DISPFlagDefinition)
!202 = distinct !DISubprogram(name: "dictFind", scope: !11, file: !11, type: !512, unit: !2, spFlags: DISPFlagDefinition)
!203 = distinct !DISubprogram(name: "dictGetIterator", scope: !11, file: !11, type: !513, unit: !2, spFlags: DISPFlagDefinition)
!204 = distinct !DISubprogram(name: "dictNext", scope: !11, file: !11, type: !514, unit: !2, spFlags: DISPFlagDefinition)
!205 = distinct !DISubprogram(name: "dictReleaseIterator", scope: !11, file: !11, type: !515, unit: !2, spFlags: DISPFlagDefinition)
!206 = distinct !DISubprogram(name: "dictGetRandomKey", scope: !11, file: !11, type: !516, unit: !2, spFlags: DISPFlagDefinition)
!207 = distinct !DISubprogram(name: "dictExpand", scope: !11, file: !11, type: !517, unit: !2, spFlags: DISPFlagDefinition)
!208 = distinct !DISubprogram(name: "dictFetchValue", scope: !11, file: !11, type: !518, unit: !2, spFlags: DISPFlagDefinition)
!209 = distinct !DISubprogram(name: "dictEmpty", scope: !11, file: !11, type: !519, unit: !2, spFlags: DISPFlagDefinition)
!210 = distinct !DISubprogram(name: "dictScan", scope: !11, file: !11, type: !530, unit: !2, spFlags: DISPFlagDefinition)
!530 = !DISubroutineType(types: !{!17, !500, !17, !531})
!531 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !532, size: 64)
!532 = !DISubroutineType(types: !{null, !501})
!300 = distinct !DISubprogram(name: "dictVanillaFree", scope: !12, file: !12, type: !16, unit: !3, spFlags: DISPFlagDefinition)
!301 = distinct !DISubprogram(name: "serverUse", scope: !12, file: !12, type: !16, unit: !3, spFlags: DISPFlagDefinition)
!302 = distinct !DISubprogram(name: "serverInit", scope: !12, file: !12, type: !16, unit: !3, spFlags: DISPFlagDefinition)
!303 = distinct !DISubprogram(name: "dupVal", scope: !12, file: !12, type: !16, unit: !3, spFlags: DISPFlagDefinition)
!304 = distinct !DISubprogram(name: "serverUseMember", scope: !12, file: !12, type: !16, unit: !3, spFlags: DISPFlagDefinition)
!305 = distinct !DISubprogram(name: "serverFn", scope: !12, file: !12, type: !16, unit: !3, spFlags: DISPFlagDefinition)
!306 = distinct !DISubprogram(name: "cfgKeyCompare", scope: !12, file: !12, type: !16, unit: !3, spFlags: DISPFlagDefinition)
!307 = distinct !DISubprogram(name: "serverTemplate", scope: !12, file: !12, type: !16, unit: !3, spFlags: DISPFlagDefinition)
!308 = distinct !DISubprogram(name: "serverCb", scope: !12, file: !12, type: !16, unit: !3, spFlags: DISPFlagDefinition)
!400 = distinct !DISubprogram(name: "zmalloc", scope: !13, file: !13, type: !16, unit: !4, spFlags: DISPFlagDefinition)
!401 = distinct !DISubprogram(name: "zfree", scope: !13, file: !13, type: !16, unit: !4, spFlags: DISPFlagDefinition)
!402 = distinct !DISubprogram(name: "zcalloc", scope: !13, file: !13, type: !16, unit: !4, spFlags: DISPFlagDefinition)
!1101 = !DILocation(line: 1, scope: !101)
!1102 = !DILocation(line: 1, scope: !102)
!1103 = !DILocation(line: 1, scope: !103)
!1104 = !DILocation(line: 1, scope: !104)
!1105 = !DILocation(line: 1, scope: !105)
!1106 = !DILocation(line: 1, scope: !106)
!1107 = !DILocation(line: 1, scope: !107)
!1110 = !DILocation(line: 1, scope: !110)
!1115 = !DILocation(line: 1, scope: !115)
!1116 = !DILocation(line: 1, scope: !116)
!1117 = !DILocation(line: 1, scope: !117)
!1118 = !DILocation(line: 1, scope: !118)
!1200 = !DILocation(line: 1, scope: !200)
!1201 = !DILocation(line: 1, scope: !201)
!1203 = !DILocation(line: 1, scope: !203)
!1209 = !DILocation(line: 1, scope: !209)
!1210 = !DILocation(line: 1, scope: !210)
; The dict.c functions' types (the container check reads their kinds), and
; struct dictIterator: d (0), entry (24), nextEntry (32).
!500 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !70, size: 64)
!501 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !51, size: 64)
!502 = !DICompositeType(tag: DW_TAG_structure_type, name: "dictIterator", file: !11, size: 384, elements: !520)
!520 = !{!521, !522, !523}
!521 = !DIDerivedType(tag: DW_TAG_member, name: "d", scope: !502, file: !11, baseType: !500, size: 64, offset: 0)
!522 = !DIDerivedType(tag: DW_TAG_member, name: "entry", scope: !502, file: !11, baseType: !501, size: 64, offset: 192)
!523 = !DIDerivedType(tag: DW_TAG_member, name: "nextEntry", scope: !502, file: !11, baseType: !501, size: 64, offset: 256)
!503 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !502, size: 64)
!504 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !55, size: 64)
!505 = !DISubroutineType(types: !{null, !500})
!506 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: !505, size: 64)
!507 = !DIBasicType(name: "int", size: 32, encoding: DW_ATE_signed)
!510 = !DISubroutineType(types: !{!500, !504})
!511 = !DISubroutineType(types: !{!507, !500, !15, !15})
!512 = !DISubroutineType(types: !{!501, !500, !15})
!513 = !DISubroutineType(types: !{!503, !500})
!514 = !DISubroutineType(types: !{!501, !503})
!515 = !DISubroutineType(types: !{null, !503})
!516 = !DISubroutineType(types: !{!501, !500})
!517 = !DISubroutineType(types: !{!507, !500, !17})
!518 = !DISubroutineType(types: !{!15, !500, !15})
!519 = !DISubroutineType(types: !{null, !500, !506})
!1300 = !DILocation(line: 1, scope: !300)
!1305 = !DILocation(line: 1, scope: !305)
!1400 = !DILocation(line: 1, scope: !400)
!1401 = !DILocation(line: 1, scope: !401)
!1402 = !DILocation(line: 1, scope: !402)

;--- unit.ll
; config.c alone, as its own compile sees it: the table and the code that
; reads it. Its debug info names the same source as the linked program's
; config.c, by checksum, from another directory (the whole-program record is
; made in a copy of the sources).
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-unknown-linux-gnu"
%struct.entry = type { ptr, ptr, ptr }
%struct.srv = type { i64, i64 }
@.n0 = private constant [2 x i8] c"a\00"
@srv = external global %struct.srv, align 8
@T = global [2 x %struct.entry] [
  %struct.entry { ptr @.n0, ptr @cfgInit, ptr getelementptr inbounds (i8, ptr @srv, i64 8) },
  %struct.entry zeroinitializer], align 8, !dbg !0
define internal void @cfgInit(ptr %c) sanitize_thread {
  %dp = getelementptr inbounds i8, ptr %c, i64 16
  %d = load ptr, ptr %dp, align 8
  store i64 1, ptr %d, align 8
  ret void
}
!llvm.dbg.cu = !{!1}
!llvm.module.flags = !{!5, !6}
!0 = !DIGlobalVariableExpression(var: !3, expr: !DIExpression())
!1 = distinct !DICompileUnit(language: DW_LANG_C11, file: !2, emissionKind: FullDebug, globals: !4)
!2 = !DIFile(filename: "config.c", directory: "/b/src", checksumkind: CSK_MD5, checksum: "c0ffee00c0ffee00c0ffee00c0ffee00")
!3 = distinct !DIGlobalVariable(name: "T", scope: !1, file: !2, line: 1, type: !7, isLocal: false, isDefinition: true)
!4 = !{!0}
!5 = !{i32 2, !"Debug Info Version", i32 3}
!6 = !{i32 7, !"Dwarf Version", i32 5}
!7 = !DIDerivedType(tag: DW_TAG_pointer_type, baseType: null, size: 64)
