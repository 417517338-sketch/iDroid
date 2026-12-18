// SPDX-License-Identifier: GPL-3.0-or-later

// The census of the arm64e.x1 slice's instructions in a cache: how many of each kind the
// cache's code holds, and what happens to each of them. It walks the cache the way the
// preparation does, so the numbers are the ones the preparation sees.
//
//	IDROID_CACHE_DIR=/path/to/cache go test -run TestX1Census -v ./tools/fwprep
package main

import (
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"testing"
)

func TestX1Census(t *testing.T) {
	dir := os.Getenv("IDROID_CACHE_DIR")
	if dir == "" {
		t.Skip("set IDROID_CACHE_DIR to a cache directory")
	}
	names, err := filepath.Glob(filepath.Join(dir, "dyld_shared_cache_arm64e*"))
	if err != nil || len(names) == 0 {
		t.Skipf("no cache in %s", dir)
	}
	sort.Strings(names)
	counts := map[string]int{}
	words := 0
	for _, path := range names {
		base := filepath.Base(path)
		if filepath.Ext(base) == ".symbols" || filepath.Ext(base) == ".atlas" {
			continue
		}
		b, err := os.ReadFile(path)
		if err != nil || len(b) < 0x200 || string(b[:7]) != "dyld_v1" {
			continue
		}
		plain, err := plainMappings(b)
		if err != nil {
			continue
		}
		for _, m := range plain {
			if m.initp&4 == 0 {
				continue
			}
			end := m.foff + m.size
			for h := m.foff; h+32 <= end; h += 0x1000 {
				if le.Uint32(b[h:]) != machMagic64 || le.Uint32(b[h+4:]) != cpuTypeArm64 {
					continue
				}
				ncmds, cmdsEnd := le.Uint32(b[h+16:]), h+32+uint64(le.Uint32(b[h+20:]))
				if cmdsEnd > end {
					continue
				}
				var cmds [][3]uint64
				for i, lc := uint32(0), h+32; i < ncmds && lc+8 <= cmdsEnd; i++ {
					cmd, size := le.Uint32(b[lc:]), uint64(le.Uint32(b[lc+4:]))
					if size < 8 || lc+size > cmdsEnd {
						break
					}
					cmds = append(cmds, [3]uint64{lc, uint64(cmd), size})
					lc += uint64(size)
				}
				for _, c := range cmds {
					if c[1] != lcSegment64 || c[2] < 72 {
						continue
					}
					nsects := uint64(le.Uint32(b[c[0]+64:]))
					for s := c[0] + 72; s+80 <= c[0]+c[2] && nsects > 0; s, nsects = s+80, nsects-1 {
						addr, ssize := le.Uint64(b[s+32:]), le.Uint64(b[s+40:])
						flags := le.Uint32(b[s+64:])
						if flags&(sectInstrPure|sectInstrSome) == 0 ||
							addr < m.addr || addr+ssize > m.addr+m.size {
							continue
						}
						from := m.foff + addr - m.addr
						for off := from; off+4 <= from+ssize; off += 4 {
							w := le.Uint32(b[off:])
							words++
							switch {
							case w&newRetMask >= newRetALow && w&newRetMask <= newRetAHigh:
								counts["PAuth_LR return"]++
						case w&newRetMask >= newRetBLow && w&newRetMask <= newRetBHigh:
								counts["PAuth_LR authentication"]++
								counts["PAuth_LR return"]++
							case w&pacAutMMask >= pacAutMLow && w&pacAutMMask < pacAutMHigh:
								counts["PAuth3 M/Z"]++
							case w&newAddMask == newAdd64 || w&newAddMask == newAdd32:
								counts["ADDPT"]++
							case w&newSubMask == newSub64 || w&newSubMask == newSub32:
								counts["SUBPT"]++
							case w&newMaddMask == newMadd64 || w&newMaddMask == newMadd32:
								counts["MADDPT/MSUBPT"]++
							case w&newCmpMask == newCmp64 || w&newCmpMask == newCmp32:
								counts["CCMPPT (software)"]++
							case w&0xffe00000 == 0x11c00000 || w&0xffe00000 == 0x91c00000:
								counts["CCMPPT immediate (software)"]++
							}
						}
					}
				}
			}
		}
	}
	keys := make([]string, 0, len(counts))
	for k := range counts {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	fmt.Printf("code words walked: %d\n", words)
	for _, k := range keys {
		fmt.Printf("  %-28s %d\n", k, counts[k])
	}
}
