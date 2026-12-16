// SPDX-License-Identifier: GPL-3.0-or-later

package main

import "testing"

// The Duo (iPhone19,4), the foldable: the firmware iDroid knows for it, with the sizes
// its IPSW has. They were read from Apple's own archive (its ZIP's central directory and
// its BuildManifest): the IPSW's size, the System volume's and the OS cryptex's images
// and the device tree's.
func TestDuoFirmware(t *testing.T) {
	fw, ok := firmwares["iPhone19,4"]
	if !ok {
		t.Fatal("no firmware for the Duo")
	}
	if fw.ipswSize != 13445557143 {
		t.Errorf("the IPSW's size is %d", fw.ipswSize)
	}
	if p, ok := panels["iPhone19,4"]; !ok || p != [3]int{1878, 2670, 430} {
		t.Errorf("the Duo's panel is %v", p)
	}
}

// The A20 Pro's cache files are named with _x1. They are prepared like the others: the
// slide and the instructions the host lacks are applied to them. If the names are not
// matched, the cache's pointers stay unslid and the guest walks into one.
func TestDuoCacheFileNames(t *testing.T) {
	for _, name := range []string{
		"dyld_shared_cache_arm64e_x1",
		"dyld_shared_cache_arm64e_x1.01",
		"dyld_shared_cache_arm64e_x1.25.dylddata",
		"dyld_shared_cache_arm64e_x1.79.dyldlinkedit",
	} {
		if !cacheFileName.MatchString(name) {
			t.Errorf("%s is not one of the cache's files", name)
		}
	}
	for _, name := range []string{"dyld_shared_cache_arm64e", "dyld_shared_cache_arm64e.01",
		"dyld_shared_cache_arm64e.25.dylddata"} {
		if !cacheFileName.MatchString(name) {
			t.Errorf("%s is not one of the cache's files", name)
		}
	}
}
