// SPDX-License-Identifier: GPL-2.0-or-later

package emitter

import (
	"os"
	"path/filepath"
	"strings"
	"testing"

	"ps4-recomp/pkg/disasm"
	"ps4-recomp/pkg/elfloader"
	"ps4-recomp/pkg/lifter"
)

func TestEmitAndroidAllEmitsPureElfPicAssembly(t *testing.T) {
	elfPath := filepath.Join("..", "..", "hello_world.elf")
	if _, err := os.Stat(elfPath); err != nil {
		t.Skipf("hello_world.elf not present: %v", err)
	}

	loaded, err := elfloader.LoadELF(elfPath)
	if err != nil {
		t.Fatalf("LoadELF: %v", err)
	}
	d, err := disasm.NewDisassembler(loaded)
	if err != nil {
		t.Fatalf("NewDisassembler: %v", err)
	}
	entry := loaded.EntryPoint
	if entry == 0 {
		t.Fatal("expected non-zero entry point")
	}
	fn, _, err := d.DisasmFunction(entry)
	if err != nil || fn == nil {
		t.Fatalf("DisasmFunction(0x%x): %v", entry, err)
	}

	known := map[uint64]bool{entry: true}
	l := lifter.NewArm64Lifter(known)
	l.Target = lifter.TargetAndroidARM64

	em := NewAsmEmitter(loaded, d, l)
	em.Target = lifter.TargetAndroidARM64
	em.Funcs = []disasm.ReachableFunc{{Addr: entry, Insts: 16}}

	outDir := t.TempDir()
	files, err := em.EmitAll(outDir)
	if err != nil {
		t.Fatalf("EmitAll(android-arm64): %v", err)
	}

	for _, f := range files {
		if !strings.HasSuffix(f, ".s") {
			t.Fatalf("expected 100%% pure assembly output for android-arm64, got %s", f)
		}
	}

	manifestAsm, err := os.ReadFile(filepath.Join(outDir, "aegis_game_manifest.s"))
	if err != nil {
		t.Fatalf("read aegis_game_manifest.s: %v", err)
	}
	text := string(manifestAsm)
	if !strings.Contains(text, ".globl aegis_game_manifest") {
		t.Error("missing exported aegis_game_manifest symbol")
	}
	if !strings.Contains(text, `.section .data.rel.ro,"aw",@progbits`) {
		t.Error("manifest must live in .data.rel.ro to avoid Android text relocations")
	}
	if strings.Contains(text, "@PAGE") {
		t.Error("Mach-O @PAGE directive leaked into ELF output")
	}

	trampAsm, err := os.ReadFile(filepath.Join(outDir, "trampoline_arm64.s"))
	if err != nil {
		t.Fatalf("read trampoline_arm64.s: %v", err)
	}
	if !strings.Contains(string(trampAsm), ":got:g_dispatch_l1") {
		t.Error("ELF trampoline must use GOT PIC addressing for g_dispatch_l1")
	}
}
