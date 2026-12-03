// SPDX-License-Identifier: GPL-2.0-or-later

package lifter

import "strings"

// TargetABI selects the ARM64 assembly object format and symbol conventions.
type TargetABI uint8

const (
	TargetDarwinARM64 TargetABI = iota
	TargetAndroidARM64
)

func ParseTargetABI(s string) (TargetABI, bool) {
	switch strings.ToLower(strings.TrimSpace(s)) {
	case "", "darwin", "darwin-arm64", "macos", "macos-arm64":
		return TargetDarwinARM64, true
	case "android", "android-arm64", "linux-arm64", "elf-arm64":
		return TargetAndroidARM64, true
	default:
		return TargetDarwinARM64, false
	}
}

func (t TargetABI) String() string {
	switch t {
	case TargetAndroidARM64:
		return "android-arm64"
	default:
		return "darwin-arm64"
	}
}

func (t TargetABI) IsELF() bool {
	return t == TargetAndroidARM64
}

func (l *Arm64Lifter) isELF() bool {
	return l != nil && l.Target.IsELF()
}

func (l *Arm64Lifter) sym(name string) string {
	if l.isELF() {
		return name
	}
	return "_" + name
}

func (l *Arm64Lifter) fnSym(addr uint64) string {
	if l.isELF() {
		return "fn_0x" + hexStr(addr)
	}
	return "_fn_0x" + hexStr(addr)
}

func (l *Arm64Lifter) adrpLocalSym(reg, name string) (string, string) {
	if l.isELF() {
		return "    adrp " + reg + ", " + name,
			"    add " + reg + ", " + reg + ", :lo12:" + name
	}
	return "    adrp " + reg + ", _" + name + "@PAGE",
		"    add " + reg + ", " + reg + ", _" + name + "@PAGEOFF"
}
