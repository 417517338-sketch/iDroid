// SPDX-License-Identifier: GPL-3.0-or-later

// The arm64e.x1 slice's compare-and-select, against the same source built without the
// slice: the phone's firmware has the compare and the select as two instructions where the
// slice has one. This pairs them by the registers they use and says which condition each
// of the slice's four kinds is.
//
//	IDROID_CACHE_DIR=/path/to/x1/cache IDROID_OTHER_DIR=/path/to/arm64e/cache \
//	  go test -run TestX1CmpKind -v ./tools/fwprep
package main

import (
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"testing"
)

// one code section of a cache, as (file offset, size).
type sect struct{ off, size uint64 }

// sections walks a cache's code the way the preparation does.
func sections(t *testing.T, path string) []sect {
	t.Helper()
	b, err := os.ReadFile(path)
	if err != nil || len(b) < 0x200 || string(b[:7]) != "dyld_v1" {
		return nil
	}
	plain, err := plainMappings(b)
	if err != nil {
		return nil
	}
	var out []sect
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
					out = append(out, sect{m.foff + addr - m.addr, ssize})
				}
			}
		}
	}
	return out
}

func TestX1CmpKind(t *testing.T) {
	x1dir, otherdir := os.Getenv("IDROID_CACHE_DIR"), os.Getenv("IDROID_OTHER_DIR")
	if x1dir == "" || otherdir == "" {
		t.Skip("set IDROID_CACHE_DIR and IDROID_OTHER_DIR")
	}
	// The slice's compare-and-select: (kind, rd, rn, rm).
	type rec struct {
		kind              int
		rd, rn, rm        uint32
	}
	var recs []rec
	names, _ := filepath.Glob(filepath.Join(x1dir, "dyld_shared_cache_arm64e*"))
	sort.Strings(names)
	for _, path := range names {
		if filepath.Ext(path) == ".symbols" || filepath.Ext(path) == ".atlas" {
			continue
		}
		b, err := os.ReadFile(path)
		if err != nil || len(b) < 0x200 || string(b[:7]) != "dyld_v1" {
			continue
		}
		for _, s := range sections(t, path) {
			for off := s.off; off+4 <= s.off+s.size; off += 4 {
				w := le.Uint32(b[off:])
				if w&0xffe00000 != newCmp64 && w&0xffe00000 != newCmp32 {
					continue
				}
				op := (w >> 10) & 0x3f
				if op < 24 || op > 27 {
					continue
				}
				recs = append(recs, rec{int(op - 24), w & 31, (w >> 5) & 31, (w >> 16) & 31})
			}
		}
	}
	// The other build's compare and select, adjacent, with the same registers.
	hist := map[[3]uint32][]uint32{}
	names, _ = filepath.Glob(filepath.Join(otherdir, "dyld_shared_cache_arm64e*"))
	sort.Strings(names)
	for _, path := range names {
		if filepath.Ext(path) == ".symbols" || filepath.Ext(path) == ".atlas" {
			continue
		}
		b, err := os.ReadFile(path)
		if err != nil || len(b) < 0x200 || string(b[:7]) != "dyld_v1" {
			continue
		}
		for _, s := range sections(t, path) {
			for off := s.off; off+8 <= s.off+s.size; off += 4 {
				c, sl := le.Uint32(b[off:]), le.Uint32(b[off+4:])
				// cmp (subs shifted register) and csel, both 64-bit.
				if c&0x7e200000 != 0x6a000000 || sl&0xffe00c00 != 0x9a800000 {
					continue
				}
				crn, crm := (c >> 5) & 31, (c >> 16) & 31
				srn, srm, srd := (sl >> 5) & 31, (sl >> 16) & 31, sl&31
				if crn != srn || crm != srm {
					continue
				}
				k := [3]uint32{srd, srn, srm}
				hist[k] = append(hist[k], sl&0xf)
			}
		}
	}
	tally := map[int]map[uint32]int{}
	matched := 0
	for _, r := range recs {
		conds, ok := hist[[3]uint32{r.rd, r.rn, r.rm}]
		if !ok || len(conds) == 0 {
			continue
		}
		best := uint32(0)
		bestN := 0
		for _, c := range conds {
			n := 0
			for _, d := range conds {
				if d == c {
					n++
				}
			}
			if n > bestN {
				bestN, best = n, c
			}
		}
		matched++
		if tally[r.kind] == nil {
			tally[r.kind] = map[uint32]int{}
		}
		tally[r.kind][best]++
	}
	fmt.Printf("slice's compare-and-select: %d, paired with the other build: %d\n", len(recs), matched)
	names2 := []string{"eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc", "hi", "ls", "ge", "lt", "gt", "le"}
	for k := 0; k < 4; k++ {
		var parts []string
		conds := make([]uint32, 0, len(tally[k]))
		for c := range tally[k] {
			conds = append(conds, c)
		}
		sort.Slice(conds, func(i, j int) bool { return tally[k][conds[i]] > tally[k][conds[j]] })
		for _, c := range conds {
			n := names2[c]
			if n == "" {
				n = fmt.Sprintf("cond%d", c)
			}
			parts = append(parts, fmt.Sprintf("%s=%d", n, tally[k][c]))
		}
		fmt.Printf("  kind %d -> %v\n", k, parts)
	}
}
