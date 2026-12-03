// SPDX-License-Identifier: GPL-2.0-or-later

package emitter

import (
	"bytes"
	"encoding/json"
	"fmt"
	"path/filepath"
	"slices"
	"strconv"
	"strings"

	"ps4-recomp/pkg/elfloader"
)

const (
	guestTextSectionELF = `.section .recomp_guest,"ax",@progbits`
	relroSectionELF     = `.section .data.rel.ro,"aw",@progbits`
	rodataStrSectionELF = `.section .rodata.str1.1,"aMS",@progbits,1`
	gnuStackNoteELF     = `.section .note.GNU-stack,"",@progbits`
)

// AegisManifestMagic is "AEGS" in little-endian.
const (
	AegisManifestMagic = 0x53474541
	AegisManifestABI   = 1
)

// BuildManifestJSON is written alongside libps4_game.so for the Android launcher.
type BuildManifestJSON struct {
	ABIVersion            uint32   `json:"abi_version"`
	Target                string   `json:"target"`
	EntryAddr             string   `json:"entry_addr"`
	EntryName             string   `json:"entry_name"`
	FunctionCount         int      `json:"function_count"`
	ChunkCount            int      `json:"chunk_count"`
	UnresolvedFuncImports int      `json:"unresolved_func_imports"`
	UnresolvedDataImports int      `json:"unresolved_data_imports"`
	Warnings              []string `json:"warnings,omitempty"`
}

// trampolineAsmELF is the Android/Linux ARM64 ELF PIC bridge between libaegis_ps4_runtime.so
// and recompiled guest code inside libps4_game.so. Zero text relocations; x18 untouched.
const trampolineAsmELF = `// ARM64 ELF PIC assembly bridge between libaegis_ps4_runtime.so and recompiled guest code.
.text
.p2align 2

// Stores the 16 guest GPRs to the GuestContext at \c (rax, rcx, rdx, rbx, rsp, rbp, rsi,
// rdi, r8-r15 at offsets 0x00-0x78).
.macro SAVE_GPRS c
    stp  x19, x21, [\c, #0x00]   // rax, rcx
    stp  x22, x20, [\c, #0x10]   // rdx, rbx
    stp  x26, x25, [\c, #0x20]   // rsp, rbp
    stp  x23, x24, [\c, #0x30]   // rsi, rdi
    stp  x8,  x9,  [\c, #0x40]
    stp  x10, x11, [\c, #0x50]
    stp  x12, x13, [\c, #0x60]
    stp  x14, x15, [\c, #0x70]
.endm

.macro SAVE_XMM0_7 c
    stp  q0, q1, [\c, #0xa0]
    stp  q2, q3, [\c, #0xc0]
    stp  q4, q5, [\c, #0xe0]
    stp  q6, q7, [\c, #0x100]
.endm
.macro LOAD_XMM0_7 c
    ldp  q0, q1, [\c, #0xa0]
    ldp  q2, q3, [\c, #0xc0]
    ldp  q4, q5, [\c, #0xe0]
    ldp  q6, q7, [\c, #0x100]
.endm

.macro GUEST_SECTION
.section .recomp_guest,"ax",@progbits
.p2align 2
.endm
.macro HOST_SECTION
.text
.p2align 2
.endm

// Points x30 at local label \l (in another section of the same DSO).
.macro RETURN_TO l
    adrp x30, \l
    add  x30, x30, :lo12:\l
.endm

.macro LOAD_GPRS c
    ldp  x19, x21, [\c, #0x00]
    ldp  x22, x20, [\c, #0x10]
    ldp  x26, x25, [\c, #0x20]
    ldp  x23, x24, [\c, #0x30]
    ldp  x8,  x9,  [\c, #0x40]
    ldp  x10, x11, [\c, #0x50]
    ldp  x12, x13, [\c, #0x60]
    ldp  x14, x15, [\c, #0x70]
.endm

// void recomp_enter_guest(GuestContext *ctx, uint64_t target_fn)
.globl recomp_enter_guest
.type recomp_enter_guest, @function
recomp_enter_guest:
    stp  x29, x30, [sp, #-176]!
    mov  x29, sp
    stp  x19, x20, [sp, #16]
    stp  x21, x22, [sp, #32]
    stp  x23, x24, [sp, #48]
    stp  x25, x26, [sp, #64]
    stp  x27, x28, [sp, #80]
    stp  d8,  d9,  [sp, #96]
    stp  d10, d11, [sp, #112]
    stp  d12, d13, [sp, #128]
    stp  d14, d15, [sp, #144]
    str  x0,       [sp, #160]

    mrs  x2, fpcr
    str  x2, [sp, #168]
    ldr  w3, [x0, #0x2e8]        // mxcsr
    and  x4, x2, #0xfffffffffe3fffff
    ubfx w5, w3, #14, #1
    bfi  x4, x5, #22, #1
    ubfx w5, w3, #13, #1
    bfi  x4, x5, #23, #1
    ubfx w5, w3, #15, #1
    bfi  x4, x5, #24, #1
    cmp  x4, x2
    b.eq 1f
    msr  fpcr, x4
1:
    LOAD_GPRS x0
    LOAD_XMM0_7 x0
    ldr  x27, [x0, #0x88]        // fs_base
    ldr  x28, [x0, #0x330]       // mem_base

    RETURN_TO .Lenter_guest_ret
    br   x1

GUEST_SECTION
.Lenter_guest_ret:
    ldr  x0, [sp, #160]
    SAVE_GPRS x0
    SAVE_XMM0_7 x0
    b    .Lenter_guest_tail

HOST_SECTION
.Lenter_guest_tail:
    ldr  x2, [sp, #168]
    mrs  x3, fpcr
    cmp  x2, x3
    b.eq 2f
    msr  fpcr, x2
2:
    ldp  x19, x20, [sp, #16]
    ldp  x21, x22, [sp, #32]
    ldp  x23, x24, [sp, #48]
    ldp  x25, x26, [sp, #64]
    ldp  x27, x28, [sp, #80]
    ldp  d8,  d9,  [sp, #96]
    ldp  d10, d11, [sp, #112]
    ldp  d12, d13, [sp, #128]
    ldp  d14, d15, [sp, #144]
    ldp  x29, x30, [sp], #176
    ret
.size recomp_enter_guest, .-recomp_enter_guest

// recomp_call_shim: calls a host C shim from guest code.
GUEST_SECTION
.globl recomp_call_shim
.type recomp_call_shim, @function
recomp_call_shim:
    stp  x29, x30, [sp, #-48]!
    mov  x29, sp
    add  x2, x27, #0x70
    ldr  x2, [x28, x2]           // ctx: the TCB slot
    stp  x0, x2, [sp, #16]
    str  x1, [x2, #0x80]         // rip
    SAVE_GPRS x2
    SAVE_XMM0_7 x2
    b    .Lcall_shim_host
.size recomp_call_shim, .-recomp_call_shim

HOST_SECTION
.Lcall_shim_host:
    mrs  x3, fpcr
    str  x3, [sp, #32]
    tst  x3, #0xc00000
    b.eq 1f
    and  x4, x3, #0xffffffffff3fffff
    msr  fpcr, x4
1:
    mov  x0, x2
    ldr  x3, [sp, #16]
    blr  x3

    ldr  x1, [sp, #24]
    ldr  x2, [sp, #32]
    mrs  x3, fpcr
    cmp  x2, x3
    b.eq 2f
    msr  fpcr, x2
2:
    LOAD_GPRS x1
    LOAD_XMM0_7 x1
    ldr  x27, [x1, #0x88]
    ldr  x28, [x1, #0x330]
    ldp  x29, x30, [sp], #48
    ret

.macro HELPER_SAVE_GPRS
    add  x16, x27, #0x70
    ldr  x16, [x28, x16]
    SAVE_GPRS x16
.endm
.macro HELPER_LOAD_R8_R15
    add  x16, x27, #0x70
    ldr  x16, [x28, x16]
    ldp  x8,  x9,  [x16, #0x40]
    ldp  x10, x11, [x16, #0x50]
    ldp  x12, x13, [x16, #0x60]
    ldp  x14, x15, [x16, #0x70]
.endm

.macro SAVE_Q0_31
    sub  sp, sp, #512
    stp  q0,  q1,  [sp, #0]
    stp  q2,  q3,  [sp, #32]
    stp  q4,  q5,  [sp, #64]
    stp  q6,  q7,  [sp, #96]
    stp  q8,  q9,  [sp, #128]
    stp  q10, q11, [sp, #160]
    stp  q12, q13, [sp, #192]
    stp  q14, q15, [sp, #224]
    stp  q16, q17, [sp, #256]
    stp  q18, q19, [sp, #288]
    stp  q20, q21, [sp, #320]
    stp  q22, q23, [sp, #352]
    stp  q24, q25, [sp, #384]
    stp  q26, q27, [sp, #416]
    stp  q28, q29, [sp, #448]
    stp  q30, q31, [sp, #480]
.endm
.macro LOAD_Q0_31
    ldp  q0,  q1,  [sp, #0]
    ldp  q2,  q3,  [sp, #32]
    ldp  q4,  q5,  [sp, #64]
    ldp  q6,  q7,  [sp, #96]
    ldp  q8,  q9,  [sp, #128]
    ldp  q10, q11, [sp, #160]
    ldp  q12, q13, [sp, #192]
    ldp  q14, q15, [sp, #224]
    ldp  q16, q17, [sp, #256]
    ldp  q18, q19, [sp, #288]
    ldp  q20, q21, [sp, #320]
    ldp  q22, q23, [sp, #352]
    ldp  q24, q25, [sp, #384]
    ldp  q26, q27, [sp, #416]
    ldp  q28, q29, [sp, #448]
    ldp  q30, q31, [sp, #480]
    add  sp, sp, #512
.endm

GUEST_SECTION
.globl recomp_vpcmpistri
.type recomp_vpcmpistri, @function
recomp_vpcmpistri:
    stp  x29, x30, [sp, #-16]!
    mov  x29, sp
    HELPER_SAVE_GPRS
    b    .Lvpcmpistri_host
.size recomp_vpcmpistri, .-recomp_vpcmpistri

.globl recomp_vpcmpe_stri
.type recomp_vpcmpe_stri, @function
recomp_vpcmpe_stri:
    stp  x29, x30, [sp, #-16]!
    mov  x29, sp
    HELPER_SAVE_GPRS
    b    .Lvpcmpe_stri_host
.size recomp_vpcmpe_stri, .-recomp_vpcmpe_stri

HOST_SECTION
.Lvpcmpistri_host:
    SAVE_Q0_31
    bl   recomp_vpcmpistri_impl
    LOAD_Q0_31
    HELPER_LOAD_R8_R15
    ldp  x29, x30, [sp], #16
    ret
.Lvpcmpe_stri_host:
    SAVE_Q0_31
    bl   recomp_vpcmpe_stri_impl
    LOAD_Q0_31
    HELPER_LOAD_R8_R15
    ldp  x29, x30, [sp], #16
    ret

GUEST_SECTION
.globl recomp_spin_pause
.type recomp_spin_pause, @function
recomp_spin_pause:
    stp  x29, x30, [sp, #-96]!
    mov  x29, sp
    mrs  x16, nzcv
    str  x16, [sp, #16]
    stp  x8,  x9,  [sp, #24]
    stp  x10, x11, [sp, #40]
    stp  x12, x13, [sp, #56]
    stp  x14, x15, [sp, #72]
    b    .Lspin_pause_host
.size recomp_spin_pause, .-recomp_spin_pause

HOST_SECTION
.Lspin_pause_host:
    add  x0, x27, #0x70
    ldr  x0, [x28, x0]
    bl   recomp_spin_pause_impl
    cbz  w0, .Lspin_pause_done
    SAVE_Q0_31
    bl   recomp_spin_pause_sleep
    LOAD_Q0_31
.Lspin_pause_done:
    ldp  x8,  x9,  [sp, #24]
    ldp  x10, x11, [sp, #40]
    ldp  x12, x13, [sp, #56]
    ldp  x14, x15, [sp, #72]
    ldr  x16, [sp, #16]
    msr  nzcv, x16
    ldp  x29, x30, [sp], #96
    ret

GUEST_SECTION
.globl recomp_vaeskeygenassist
.type recomp_vaeskeygenassist, @function
recomp_vaeskeygenassist:
    stp  x29, x30, [sp, #-32]!
    mov  x29, sp
    mrs  x16, nzcv
    str  x16, [sp, #16]
    HELPER_SAVE_GPRS
    b    .Lvaeskeygenassist_host
.size recomp_vaeskeygenassist, .-recomp_vaeskeygenassist

HOST_SECTION
.Lvaeskeygenassist_host:
    SAVE_Q0_31
    and  w2, w0, #0xff
    fmov x0, d0
    mov  x1, v0.d[1]
    bl   recomp_vaeskeygenassist_impl
    LOAD_Q0_31
    fmov d0, x0
    mov  v0.d[1], x1
    HELPER_LOAD_R8_R15
    ldr  x16, [sp, #16]
    msr  nzcv, x16
    ldp  x29, x30, [sp], #32
    ret

GUEST_SECTION
.globl recomp_x87_fcos
.type recomp_x87_fcos, @function
recomp_x87_fcos:
    stp  x29, x30, [sp, #-32]!
    mov  x29, sp
    mrs  x17, nzcv
    str  x17, [sp, #16]
    HELPER_SAVE_GPRS
    b    .Lx87_fcos_host
.size recomp_x87_fcos, .-recomp_x87_fcos

HOST_SECTION
.Lx87_fcos_host:
    SAVE_Q0_31
    mrs  x17, fpcr
    str  x17, [sp, #512 + 24]
    msr  fpcr, xzr
    mov  x0, x16
    bl   recomp_x87_fcos_impl
    ldr  x17, [sp, #512 + 24]
    msr  fpcr, x17
    LOAD_Q0_31
    HELPER_LOAD_R8_R15
    ldr  x16, [sp, #16]
    msr  nzcv, x16
    ldp  x29, x30, [sp], #32
    ret

.macro DISPATCH_EXTERNAL
    stp  x29, x30, [sp, #-32]!
    mov  x29, sp
    add  x2, x27, #0x70
    ldr  x2, [x28, x2]
    stp  x0, x2, [sp, #16]
    cbz  x2, 98f
    SAVE_GPRS x2
98:
    ldr  x1, [sp, #16]
    mov  x0, x2
    bl   recomp_dispatch_external
    ldr  x0, [sp, #24]
    cbz  x0, 97f
    LOAD_GPRS x0
    ldr  x27, [x0, #0x88]
    ldr  x28, [x0, #0x330]
97:
    ldp  x29, x30, [sp], #32
    ret
.endm

// GOT-based PIC dispatch lookup (g_dispatch_l1 lives in libaegis_ps4_runtime.so).
.macro DISPATCH_LOOKUP
    adrp x16, :got:g_dispatch_l1
    ldr  x16, [x16, :got_lo12:g_dispatch_l1]
    lsr  x17, x0, #32
    and  x17, x17, #0xffff
    ldr  x16, [x16, x17, lsl #3]
    cbz  x16, 99f
    lsr  x17, x0, #16
    and  x17, x17, #0xffff
    ldr  x16, [x16, x17, lsl #3]
    cbz  x16, 99f
    ubfx x17, x0, #4, #12
    ldr  x16, [x16, x17, lsl #3]
    and  x17, x0, #0xf
    tbnz x16, #0, 96f
    cbnz x17, 99f
    cbz  x16, 99f
    br   x16
96:
    sub  x16, x16, #1
    ldr  x16, [x16, x17, lsl #3]
    cbz  x16, 99f
    br   x16
.endm

GUEST_SECTION
.globl recomp_indirect_call
.type recomp_indirect_call, @function
recomp_indirect_call:
    DISPATCH_LOOKUP
99:
    DISPATCH_EXTERNAL
.size recomp_indirect_call, .-recomp_indirect_call

.globl recomp_indirect_jump
.type recomp_indirect_jump, @function
recomp_indirect_jump:
    DISPATCH_LOOKUP
99:
    DISPATCH_EXTERNAL
.size recomp_indirect_jump, .-recomp_indirect_jump

.globl recomp_guest_setjmp
.type recomp_guest_setjmp, @function
recomp_guest_setjmp:
    ldr  x17, [x28, x26]
    add  x26, x26, #8

    add  x16, x28, x24
    str  x17, [x16, #0]
    str  x20, [x16, #8]
    str  x26, [x16, #16]
    str  x25, [x16, #24]
    str  x12, [x16, #32]
    str  x13, [x16, #40]
    str  x14, [x16, #48]
    str  x15, [x16, #56]
    mov  w1, #0x037f
    strh w1, [x16, #64]
    mov  w1, #0x1f80
    str  w1, [x16, #68]

    stp  x29, x30, [sp, #-256]!
    mov  x29, sp

    add  x16, sp, #256
    str  x24, [sp, #16]
    str  x16, [sp, #24]
    ldr  x16, [sp, #8]
    str  x16, [sp, #32]
    ldr  x16, [sp, #0]
    str  x16, [sp, #40]
    str  x26, [sp, #48]
    str  x25, [sp, #56]
    str  x20, [sp, #64]
    str  x12, [sp, #72]
    str  x13, [sp, #80]
    str  x14, [sp, #88]
    str  x15, [sp, #96]
    str  x17, [sp, #104]

    stp  x8,  x9,  [sp, #112]
    stp  x10, x11, [sp, #128]
    stp  x12, x13, [sp, #144]
    stp  x14, x15, [sp, #160]

    add  x2, x27, #0x70
    ldr  x0, [x28, x2]
    add  x1, sp, #16
    bl   recomp_save_jmp_record

    ldp  x8,  x9,  [sp, #112]
    ldp  x10, x11, [sp, #128]
    ldp  x12, x13, [sp, #144]
    ldp  x14, x15, [sp, #160]

    ldp  x29, x30, [sp], #256
    mov  x19, #0
    ret
.size recomp_guest_setjmp, .-recomp_guest_setjmp

.globl recomp_guest_do_longjmp
.type recomp_guest_do_longjmp, @function
recomp_guest_do_longjmp:
    ldr  x26, [x1, #32]
    ldr  x25, [x1, #40]
    ldr  x20, [x1, #48]
    ldr  x12, [x1, #56]
    ldr  x13, [x1, #64]
    ldr  x14, [x1, #72]
    ldr  x15, [x1, #80]

    ldr  x27, [x0, #0x88]
    ldr  x28, [x0, #0x330]

    ldr  x16, [x1, #8]
    ldr  x30, [x1, #16]
    ldr  x29, [x1, #24]

    cmp  w2, #0
    csinc w19, w2, wzr, ne

    mov  sp, x16
    ret
.size recomp_guest_do_longjmp, .-recomp_guest_do_longjmp

GUEST_SECTION
.globl recomp_ret_mismatch
.type recomp_ret_mismatch, @function
recomp_ret_mismatch:
    ldr  x0, [x28, x26]
    add  x26, x26, #8
    add  x26, x26, x16
    mov  x16, sp
    sub  x17, x29, x16
    cbz  x17, 1f
    ldr  x17, [sp, #8]
    sub  x17, x17, x26
    tbnz x17, #63, .Lret_nonlocal
1:
    ret

.Lret_nonlocal:
    SAVE_Q0_31
    stp  x8,  x9,  [sp, #-64]!
    stp  x10, x11, [sp, #16]
    stp  x12, x13, [sp, #32]
    stp  x14, x15, [sp, #48]
    HELPER_SAVE_GPRS
    b    .Lret_nonlocal_host
.size recomp_ret_mismatch, .-recomp_ret_mismatch

HOST_SECTION
.Lret_nonlocal_host:
    mov  x3, x0
    mov  x0, x16
    add  x1, sp, #576
    mov  x2, x29
    bl   recomp_resolve_nonlocal_ret
    mov  x16, x0
    mov  x17, x1
    ldp  x10, x11, [sp, #16]
    ldp  x12, x13, [sp, #32]
    ldp  x14, x15, [sp, #48]
    ldp  x8,  x9,  [sp], #64
    LOAD_Q0_31
    mov  sp, x17
    br   x16

.section .bss
.p2align 6
.globl recomp_split_lock
.hidden recomp_split_lock
.type recomp_split_lock, @object
.size recomp_split_lock, 64
recomp_split_lock:
    .zero 64

.section .note.GNU-stack,"",@progbits
`

func writeShimStubELF(w *bytes.Buffer, sym, shim string, addr uint64) {
	var num [20]byte
	write := func(s string) { w.WriteString(s) }
	write(".globl ")
	write(sym)
	write("\n.type ")
	write(sym)
	write(", @function\n")
	write(sym)
	write(":\n    adrp x0, :got:")
	write(shim)
	write("\n    ldr  x0, [x0, :got_lo12:")
	write(shim)
	write("]\n    movz x1, #0x")
	w.Write(strconv.AppendUint(num[:0], addr&0xffff, 16))
	write("\n")
	for shift := 16; shift < 64; shift += 16 {
		if chunk := (addr >> shift) & 0xffff; chunk != 0 {
			write("    movk x1, #0x")
			w.Write(strconv.AppendUint(num[:0], chunk, 16))
			write(", lsl #")
			w.Write(strconv.AppendInt(num[:0], int64(shift), 10))
			write("\n")
		}
	}
	write("    b    recomp_call_shim\n.size ")
	write(sym)
	write(", .-")
	write(sym)
	write("\n\n")
}

func asmEscapeString(s string) string {
	var b strings.Builder
	b.Grow(len(s) + 4)
	for i := 0; i < len(s); i++ {
		c := s[i]
		switch c {
		case '\\':
			b.WriteString(`\\`)
		case '"':
			b.WriteString(`\"`)
		case '\n':
			b.WriteString(`\n`)
		case '\r':
			b.WriteString(`\r`)
		case '\t':
			b.WriteString(`\t`)
		default:
			if c < 0x20 || c >= 0x7f {
				fmt.Fprintf(&b, `\%03o`, c)
			} else {
				b.WriteByte(c)
			}
		}
	}
	return b.String()
}

type asmStringPool struct {
	idxByStr map[string]int
	ordered  []string
}

func newAsmStringPool() *asmStringPool {
	return &asmStringPool{idxByStr: make(map[string]int)}
}

func (p *asmStringPool) intern(s string) string {
	if idx, ok := p.idxByStr[s]; ok {
		return fmt.Sprintf(".Lstr_%d", idx)
	}
	idx := len(p.ordered)
	p.idxByStr[s] = idx
	p.ordered = append(p.ordered, s)
	return fmt.Sprintf(".Lstr_%d", idx)
}

func (p *asmStringPool) writeSection(w *bytes.Buffer) {
	if len(p.ordered) == 0 {
		return
	}
	w.WriteString("\n" + rodataStrSectionELF + "\n")
	for i, s := range p.ordered {
		fmt.Fprintf(w, ".Lstr_%d:\n    .asciz \"%s\"\n", i, asmEscapeString(s))
	}
}

// EmitAndroidAll emits 100% pure ARM64 ELF assembly (.s) + guest_image.bin + build_manifest.json
// with zero generated C files so the Android app only needs an assembler + linker on-device.
func (e *AsmEmitter) EmitAndroidAll(outDir string) ([]string, error) {
	entryAddr, entryName, err := e.ResolveEntryAddress()
	if err != nil {
		return nil, err
	}

	var asmFiles []string

	binPath := filepath.Join(outDir, "guest_image.bin")
	if err := e.EmitGuestImage(binPath); err != nil {
		return nil, fmt.Errorf("failed to emit guest_image.bin: %w", err)
	}

	trampPath := filepath.Join(outDir, "trampoline_arm64.s")
	if err := writeFileIfChanged(trampPath, []byte(trampolineAsmELF)); err != nil {
		return nil, fmt.Errorf("failed to emit trampoline_arm64.s: %w", err)
	}
	asmFiles = append(asmFiles, trampPath)

	chunkFiles, chunkHasResume, err := e.emitAndroidChunkedAsm(outDir, 15000)
	if err != nil {
		return nil, fmt.Errorf("failed to emit chunked assembly: %w", err)
	}
	asmFiles = append(asmFiles, chunkFiles...)

	synthPath := filepath.Join(outDir, "guest_modules_synth.s")
	manifestPath := filepath.Join(outDir, "aegis_game_manifest.s")
	if err := e.emitAndroidManifestAndSynth(synthPath, manifestPath, entryAddr, entryName, chunkHasResume); err != nil {
		return nil, fmt.Errorf("failed to emit android manifest: %w", err)
	}
	asmFiles = append(asmFiles, synthPath, manifestPath)

	meta := BuildManifestJSON{
		ABIVersion:            AegisManifestABI,
		Target:                e.Target.String(),
		EntryAddr:             fmt.Sprintf("0x%x", entryAddr),
		EntryName:             entryName,
		FunctionCount:         len(e.functionAddrs()),
		ChunkCount:            len(chunkFiles),
		UnresolvedFuncImports: e.UnresolvedFuncImports,
		UnresolvedDataImports: e.UnresolvedDataImports,
		Warnings:              e.Warnings,
	}
	metaBytes, err := json.MarshalIndent(meta, "", "  ")
	if err != nil {
		return nil, err
	}
	if err := writeFileIfChanged(filepath.Join(outDir, "build_manifest.json"), metaBytes); err != nil {
		return nil, err
	}

	return asmFiles, nil
}

func (e *AsmEmitter) emitAndroidManifestAndSynth(
	synthPath, manifestPath string,
	entryAddr uint64,
	entryName string,
	chunkHasResume []bool,
) error {
	// 1. Collect host shim export addresses and synthesize stubs for unreferenced CanonicalShims.
	var sortedShimAddrs []uint64
	for addr := range e.shimMap {
		sortedShimAddrs = append(sortedShimAddrs, addr)
	}
	slices.Sort(sortedShimAddrs)

	shimAddr := make(map[string]uint64)
	for _, addr := range sortedShimAddrs {
		shim := e.shimMap[addr]
		for name, target := range CanonicalShims {
			if target == shim {
				if _, exists := shimAddr[name]; !exists {
					shimAddr[name] = addr
				}
			}
		}
	}

	nextSynth := uint64(0x1000)
	if e.elf != nil {
		nextSynth = (e.elf.MaxVAddr + 0xFFF) &^ 0xFFF
		if nextSynth < 0x1000 {
			nextSynth = 0x1000
		}
	}

	type synthEntry struct {
		addr uint64
		shim string
	}
	var synthList []synthEntry

	shimNames := make([]string, 0, len(CanonicalShims))
	for name := range CanonicalShims {
		shimNames = append(shimNames, name)
	}
	slices.Sort(shimNames)

	for _, name := range shimNames {
		if _, ok := shimAddr[name]; ok {
			continue
		}
		shimAddr[name] = nextSynth
		synthList = append(synthList, synthEntry{addr: nextSynth, shim: CanonicalShims[name]})
		nextSynth += 16
	}

	fnAddrs := e.functionAddrs()
	isFunc := make(map[uint64]bool, len(fnAddrs))
	for _, a := range fnAddrs {
		isFunc[a] = true
	}

	unresolvedAddrs := make([]uint64, 0, len(e.unresolved))
	for addr := range e.unresolved {
		unresolvedAddrs = append(unresolvedAddrs, addr)
	}
	slices.Sort(unresolvedAddrs)

	var unresolvedSynth []uint64
	for _, addr := range unresolvedAddrs {
		if !isFunc[addr] {
			unresolvedSynth = append(unresolvedSynth, addr)
		}
	}

	// 2. Write guest_modules_synth.s
	var sBuf bytes.Buffer
	sBuf.WriteString("// Synthetic shims ARM64 ELF PIC bridge\n" + guestTextSectionELF + "\n.p2align 2\n\n")
	for _, entry := range synthList {
		writeShimStubELF(&sBuf, e.fnSymbolForTarget(entry.addr), entry.shim, entry.addr)
	}
	for _, addr := range unresolvedSynth {
		writeShimStubELF(&sBuf, e.fnSymbolForTarget(addr), unresolvedStubShim, addr)
	}
	sBuf.WriteString(gnuStackNoteELF + "\n")
	if err := writeFileIfChanged(synthPath, sBuf.Bytes()); err != nil {
		return err
	}

	// 3. Emit aegis_game_manifest.s (pure assembly, zero C compiler required on Android)
	var mBuf bytes.Buffer
	w := &mBuf
	sp := newAsmStringPool()

	w.WriteString("// Auto-generated AegisPS4-Native ARM64 ELF Game Manifest (ABI v1)\n")
	w.WriteString(relroSectionELF + "\n.p2align 3\n\n")

	// Function dispatch table: AegisFnEntry { uint64_t guest_addr; void *host_fn; }
	totalFns := len(fnAddrs) + len(synthList) + len(unresolvedSynth)
	w.WriteString(".Laegis_fn_table:\n")
	for _, addr := range fnAddrs {
		fmt.Fprintf(w, "    .quad 0x%x, fn_0x%x\n", addr, addr)
	}
	for _, entry := range synthList {
		fmt.Fprintf(w, "    .quad 0x%x, fn_0x%x\n", entry.addr, entry.addr)
	}
	for _, addr := range unresolvedSynth {
		fmt.Fprintf(w, "    .quad 0x%x, fn_0x%x\n", addr, addr)
	}

	// Resume chunk pointer table: const RecompResumePoint *resume_chunks[]
	var resumeChunks []int
	for idx, has := range chunkHasResume {
		if has {
			resumeChunks = append(resumeChunks, idx)
		}
	}
	w.WriteString("\n.Laegis_resume_chunks:\n")
	for _, idx := range resumeChunks {
		fmt.Fprintf(w, "    .quad recomp_resume_chunk_%d\n", idx)
	}
	if len(resumeChunks) == 0 {
		w.WriteString("    .quad 0\n")
	}

	// Static TLS module table: RecompTlsModule (6 x uint64 = 48 bytes)
	var tlsCount int
	if e.elf != nil {
		tlsCount = len(e.elf.TLSModules)
	}
	w.WriteString("\n.Laegis_tls_modules:\n")
	if tlsCount > 0 {
		for _, m := range e.elf.TLSModules {
			fmt.Fprintf(w, "    .quad %d, 0x%x, 0x%x, 0x%x, 0x%x, 0x%x\n",
				m.ID, m.Vaddr, m.Filesz, m.Memsz, m.Align, m.Offset)
		}
	} else {
		w.WriteString("    .quad 0, 0, 0, 0, 0, 0\n")
	}

	// Unresolved import table: AegisUnresolvedEntry { uint64_t addr; const char *nid, *name, *lib; }
	w.WriteString("\n.Laegis_unresolved_table:\n")
	for _, addr := range unresolvedAddrs {
		imp := e.unresolved[addr]
		fmt.Fprintf(w, "    .quad 0x%x, %s, %s, %s\n",
			addr, sp.intern(imp.nid), sp.intern(imp.name), sp.intern(imp.lib))
	}
	if len(unresolvedAddrs) == 0 {
		w.WriteString("    .quad 0, 0, 0, 0\n")
	}

	// Host shim export table: RecompModuleExport { const char *name; uint64_t addr; }
	w.WriteString("\n.Laegis_host_shim_exports:\n")
	for _, name := range shimNames {
		fmt.Fprintf(w, "    .quad %s, 0x%x\n", sp.intern(name), shimAddr[name])
	}
	w.WriteString("    .quad 0, 0\n")

	// Per-module exports and init arrays
	for i, mod := range e.Modules {
		fmt.Fprintf(w, "\n.Laegis_mod_exports_%d:\n", i)
		for _, exp := range mod.Exports {
			fmt.Fprintf(w, "    .quad %s, 0x%x\n", sp.intern(exp.Name), exp.Address)
		}
		w.WriteString("    .quad 0, 0\n")

		if len(mod.Init) > 0 {
			fmt.Fprintf(w, "\n.Laegis_mod_init_%d:\n", i)
			for _, addr := range mod.Init {
				fmt.Fprintf(w, "    .quad 0x%x\n", addr)
			}
		}
	}

	// Module registration table: AegisModuleReg { const char *name; const RecompModuleExport *exports; const uint64_t *inits; uint64_t init_count; }
	type modRegRow struct {
		name      string
		exportSym string
		initSym   string
		initCount int
	}
	var modRows []modRegRow
	for _, hostName := range []string{"libc.prx", "libSceLibcInternal.prx", "libkernel.prx", "libSceFios2.prx"} {
		modRows = append(modRows, modRegRow{
			name:      hostName,
			exportSym: ".Laegis_host_shim_exports",
			initSym:   "0",
			initCount: 0,
		})
	}
	for i, mod := range e.Modules {
		expSym := fmt.Sprintf(".Laegis_mod_exports_%d", i)
		initSym := "0"
		if len(mod.Init) > 0 {
			initSym = fmt.Sprintf(".Laegis_mod_init_%d", i)
		}
		for _, name := range uniqueModuleNames(mod.FileName, mod.Aliases) {
			modRows = append(modRows, modRegRow{
				name:      name,
				exportSym: expSym,
				initSym:   initSym,
				initCount: len(mod.Init),
			})
		}
	}
	w.WriteString("\n.Laegis_modules:\n")
	for _, row := range modRows {
		fmt.Fprintf(w, "    .quad %s, %s, %s, %d\n",
			sp.intern(row.name), row.exportSym, row.initSym, row.initCount)
	}

	// Unwind info table: RecompModuleUnwindInfo (176 bytes each on LP64)
	writeUnwindInfo := func(name string, startAddr, endAddr, seg0Addr, seg0Size, ehHdrAddr, ehHdrSize, ehAddr, ehSize uint64, segs []*elfloader.Segment) {
		fmt.Fprintf(w, "    .quad %s\n", sp.intern(name))
		fmt.Fprintf(w, "    .quad 0x%x, 0x%x, 0x%x, 0x%x\n", startAddr, endAddr, seg0Addr, seg0Size)
		fmt.Fprintf(w, "    .quad 0x%x, 0x%x, 0x%x, 0x%x\n", ehHdrAddr, ehHdrSize, ehAddr, ehSize)
		fmt.Fprintf(w, "    .long %d\n    .long 0\n", len(segs))
		for si := 0; si < maxModuleSegments; si++ {
			if si < len(segs) {
				s := segs[si]
				prot := 0
				if s.Flags&1 != 0 {
					prot |= 1
				}
				if s.Flags&2 != 0 {
					prot |= 2
				}
				if s.Flags&4 != 0 {
					prot |= 4
				}
				fmt.Fprintf(w, "    .quad 0x%x, 0x%x\n    .long %d\n    .long 0\n", s.Vaddr, s.Memsz, prot)
			} else {
				w.WriteString("    .quad 0, 0\n    .long 0\n    .long 0\n")
			}
		}
	}

	unwindCount := 0
	w.WriteString("\n.Laegis_unwind_infos:\n")
	if e.elf != nil {
		mainName := e.elf.FileName
		if mainName == "" {
			mainName = "eboot.bin"
		}
		startAddr := e.elf.OrigMinVAddr
		endAddr := e.elf.OrigMaxVAddr
		if endAddr == 0 {
			endAddr = e.elf.MaxVAddr
		}
		mainSegs := e.registeredSegments(mainName, ownSegments(e.elf))
		writeUnwindInfo(mainName, startAddr, endAddr, e.elf.Seg0Addr, e.elf.Seg0Size,
			e.elf.EHFrameHdrAddr, e.elf.EHFrameHdrSize, e.elf.EHFrameAddr, e.elf.EHFrameSize, mainSegs)
		unwindCount++
	}
	for _, mod := range e.Modules {
		modSegs := e.registeredSegments(mod.FileName, mod.Segments)
		writeUnwindInfo(mod.FileName, mod.StartAddr, mod.EndAddr, mod.Seg0Addr, mod.Seg0Size,
			mod.EHFrameHdrAddr, mod.EHFrameHdrSize, mod.EHFrameAddr, mod.EHFrameSize, modSegs)
		unwindCount++
	}
	if unwindCount == 0 {
		w.WriteString("    .zero 176\n")
	}

	var procParamAddr, sigintrAddr uint64
	if e.elf != nil {
		procParamAddr = e.elf.ProcParamAddr
		sigintrAddr = e.elf.HostDataSymbolAddr("_sigintr")
	}

	// Exported AegisGameManifest struct (ABI v1)
	w.WriteString("\n.globl aegis_game_manifest\n")
	w.WriteString(".type aegis_game_manifest, @object\n")
	w.WriteString(".p2align 3\n")
	w.WriteString("aegis_game_manifest:\n")
	fmt.Fprintf(w, "    .long 0x%x\n", AegisManifestMagic)
	fmt.Fprintf(w, "    .long %d\n", AegisManifestABI)
	fmt.Fprintf(w, "    .quad 0x%x\n", entryAddr)
	fmt.Fprintf(w, "    .quad fn_0x%x\n", entryAddr)
	fmt.Fprintf(w, "    .quad %s\n", sp.intern(entryName))
	fmt.Fprintf(w, "    .quad 0x%x\n", procParamAddr)
	fmt.Fprintf(w, "    .quad 0x%x\n", sigintrAddr)
	w.WriteString("    .quad recomp_enter_guest\n")
	fmt.Fprintf(w, "    .quad .Laegis_fn_table, %d\n", totalFns)
	fmt.Fprintf(w, "    .quad .Laegis_resume_chunks, %d\n", len(resumeChunks))
	fmt.Fprintf(w, "    .quad .Laegis_tls_modules, %d\n", tlsCount)
	fmt.Fprintf(w, "    .quad .Laegis_unresolved_table, %d\n", len(unresolvedAddrs))
	fmt.Fprintf(w, "    .quad .Laegis_modules, %d\n", len(modRows))
	fmt.Fprintf(w, "    .quad .Laegis_unwind_infos, %d\n", unwindCount)
	w.WriteString(".size aegis_game_manifest, .-aegis_game_manifest\n")

	sp.writeSection(w)
	w.WriteString("\n" + gnuStackNoteELF + "\n")

	return writeFileIfChanged(manifestPath, mBuf.Bytes())
}
