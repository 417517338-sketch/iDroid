// SPDX-License-Identifier: GPL-3.0-or-later

package main

// The APFS reader this build carries: the library with iDroid's patch on it, not the
// one upstream's tree has. The patch is what reads the A20 Pro's OS cryptex: without
// it the reader stops on the first tree node whose hash does not match
// ("APFS child hash mismatch"), and the firmware preparation fails there.
//
// The note is in the binary and in the log, so a build that lost the patch says so
// instead of failing with a puzzling message.
const apfsReaderNote = "apfs reader: blacktop/go-apfs v1.0.37 with iDroid's patch"

func init() {
	println(apfsReaderNote)
}
