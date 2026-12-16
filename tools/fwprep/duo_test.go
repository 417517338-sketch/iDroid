// SPDX-License-Identifier: GPL-3.0-or-later

package main

import "testing"

// The Duo (iPhone19,4), the foldable: the firmware iDroid knows for it, with the sizes
// its IPSW has. They were read from Apple's own archive (its ZIP's central directory and
// its BuildManifest): the IPSW's size, the System volume's and the OS cryptex's images
// with theirs, and the device tree's. A change of any of them means the local IPSW of
// another build, which the local import would refuse.
func TestDuoFirmware(t *testing.T) {
	fw, ok := firmwares["iPhone19,4"]
	if !ok {
		t.Fatal("no firmware known for the Duo")
	}
	if fw.ipswSize != 13445557143 {
		t.Errorf("IPSW size %d, want 13445557143", fw.ipswSize)
	}
	if fw.systemImage != "141-28898-100.dmg.aea" || fw.systemSize != 9529458688 {
		t.Errorf("system %s %d, want 141-28898-100.dmg.aea 9529458688", fw.systemImage, fw.systemSize)
	}
	if fw.cryptexImage != "141-28400-104.dmg.aea" || fw.cryptexSize != 2415919104 {
		t.Errorf("cryptex %s %d, want 141-28400-104.dmg.aea 2415919104", fw.cryptexImage, fw.cryptexSize)
	}
	if fw.appCryptexImage != "" {
		t.Errorf("app cryptex %s: the phone's firmware has none either", fw.appCryptexImage)
	}
	if fw.deviceTree != "DeviceTree.v68ap.im4p" || fw.deviceTreeSize != 74522 {
		t.Errorf("device tree %s %d, want DeviceTree.v68ap.im4p 74522", fw.deviceTree, fw.deviceTreeSize)
	}
	// The panel the guest is told of: the inner (folding) one, as Apple publishes it.
	if p, ok := panels["iPhone19,4"]; !ok || p != [3]int{1878, 2670, 430} {
		t.Errorf("panel %v, want [1878 2670 430]", p)
	}
}
