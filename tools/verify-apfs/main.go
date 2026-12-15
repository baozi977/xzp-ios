package main

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"flag"
	"fmt"
	"io/fs"
	"os"
	"strings"

	"github.com/deploymenttheory/go-apfs-v2/pkg/apfs"
)

func must[T any](v T, err error) T {
	if err != nil {
		panic(err)
	}
	return v
}

func shaBytes(b []byte) string {
	s := sha256.Sum256(b)
	return hex.EncodeToString(s[:])
}

func main() {
	defaultImg := os.Getenv("XZPIOS_APFS_IMAGE")
	imgPath := flag.String("image", defaultImg, "Path to 24 GiB dualboot APFS image (or set XZPIOS_APFS_IMAGE)")
	checkRo165Hashes := flag.Bool("check-ro165-hashes", false, "Enforce pinned ro165 file SHA-256 digests")
	flag.Parse()
	if *imgPath == "" {
		fmt.Fprintln(os.Stderr, "usage: verify-apfs -image <path.apfs> [-check-ro165-hashes]")
		os.Exit(2)
	}

	f := must(os.Open(*imgPath))
	defer f.Close()
	c := must(apfs.Open(f, nil))
	defer c.Close()

	sys := must(c.VolumeBySelector("system"))
	dat := must(c.VolumeBySelector("data"))
	pre := must(c.VolumeBySelector("preboot"))
	xart := must(c.VolumeBySelector("xART"))
	upd := must(c.VolumeBySelector("Update"))
	hw := must(c.VolumeBySelector("Hardware"))
	if xart.Superblock.Role != apfs.VolumeRoleXART || upd.Superblock.Role != apfs.VolumeRoleUpdate || hw.Superblock.Role != apfs.VolumeRoleHardware {
		panic("unexpected role volumes")
	}
	fstab := string(must(sys.ReadFile("private/etc/fstab")))
	for _, line := range []string{
		"UUID=64A592D2-1052-5C05-9814-D509D23703D2 /private/preboot apfs ro,nosuid,nodev 0 0",
		"UUID=F8732E2C-21F9-4216-B8F2-93B289C980D1 / apfs ro 0 1",
		"UUID=AAC71DB8-8962-4566-91B5-8E1F189900A3 /private/var apfs rw,nosuid,nodev 0 2",
	} {
		if !strings.Contains(fstab, line) {
			panic("missing fstab: " + line)
		}
	}
	_ = must(pre.FileEntryByPath("Cryptexes"))

	if *checkRo165Hashes {
		pinned := map[string]string{
			"sys:System/Library/Extensions/QcomMTLDriver.bundle/QcomMTLDriver":                  "79a571045ca2059adfedee7b4f2d4988b5540c29a4dab63c3842716bd419dceb",
			"sys:usr/local/bin/sony-ui-control":                                                 "22261140160cd37e64dcd00df05fda2bac906776e3cb90fc90a99c3020128d95",
			"dat:mobile/Media/sony-touch-monitor":                                               "99bf21209316d79989cea4d8387036e2cde84a356a9756ac042d5065ab8cda66",
			"sys:usr/local/bin/wallpaperctl":                                                    "b364b7fcee54e5eb2ed65905dff02e3268a65b33d3fd1aa9c584700795eef32f",
			"sys:Applications/Preferences.app/Assets.car":                                       "6309dc9000b2b0a12b29dd68c65f241c6a38972bc133583faff6a938e8f91c2f",
			"sys:Applications/Preferences.app/AppIcon60x60@3x.png":                              "347e3de699ccce55c4524d44820a312afbeb1b19c0f69eafb36c3c9545f72926",
			"sys:System/Library/PreferenceBundles/MultitaskingAndGesturesSettings.bundle/Assets.car": "ce0fac7bbe1b921593525bbff2f2e6be03ab0e07b9284c0d3bf90170e67ec107",
			"dat:mobile/Library/Preferences/com.apple.assistant.support.plist":                  "ca0fa43804322fb9dfb92d1c0ba4df4e652cbaf670b9e519bc12efe3ff030514",
			"dat:mobile/Library/Preferences/com.apple.MobileSMS.plist":                          "de329b5f94672cea4803eb97053936d0cd47f042ab14f41a457eca71737022d1",
			"sys:System/Library/DataClassMigrators/SystemAppMigrator.migrator/SystemAppMigrator": "e47133b1060f637d0192d97818bc276400999937aef3a00307563128c3239bfd",
			"sys:System/Library/DataClassMigrators/SpringBoard.migrator/SpringBoard":             "0eeba0ad8a49904f13131a59d7af915f2c4cd773629219c8c7a492d9794768f8",
		}
		for key, want := range pinned {
			parts := strings.SplitN(key, ":", 2)
			vol := sys
			if parts[0] == "dat" {
				vol = dat
			}
			if got := shaBytes(must(vol.ReadFile(parts[1]))); got != want {
				panic(fmt.Sprintf("%s sha mismatch: got %s want %s", key, got, want))
			}
		}
	} else {
		_ = must(sys.FileEntryByPath("System/Library/Extensions/QcomMTLDriver.bundle/QcomMTLDriver"))
	}

	for _, caBase := range []string{"Classic-Standard", "Classic-Zoomed", "Modern-Dense", "Modern-Standard", "Modern-Zoomed"} {
		for _, mod := range []string{"", "-RTL", "-Dark", "-RTL-Dark"} {
			lp := "System/Library/PrivateFrameworks/Settings/DisplayAndBrightnessSettings.framework/" + caBase + mod + ".ca"
			wt := caBase + mod + "~ipad.ca"
			if got := must(sys.Readlink(lp)); got != wt {
				panic(fmt.Sprintf("ca symlink %s got %q want %q", lp, got, wt))
			}
		}
	}
	links := map[string]string{
		"System/Library/PrivateFrameworks/TextInputUI.framework/KBLayouts_iPhone.dat":                         "KBLayouts_iPad.dat",
		"System/Library/PreferenceBundles/AccountSettings/AppleAccountSettings.bundle/chevron-down.png":       "chevron-down~ipad.png",
		"System/Library/PreferenceBundles/AccountSettings/AppleAccountSettings.bundle/chevron-up.png":         "chevron-up~ipad.png",
	}
	for p, want := range links {
		if got := must(sys.Readlink(p)); got != want {
			panic(fmt.Sprintf("symlink %s got %q want %q", p, got, want))
		}
	}
	_ = must(sys.FileEntryByPath("System/Library/PrivateFrameworks/TextInputUI.framework/KBLayouts_iPad.dat"))
	_ = must(sys.FileEntryByPath("System/Library/PreferenceBundles/ConferenceRegistrationSettings.bundle/icon@2x.png"))
	apps := must(fs.ReadDir(dat, "staged_system_apps"))
	if len(apps) < 35 {
		panic(fmt.Sprintf("expected >=35 staged apps, got %d", len(apps)))
	}
	out := map[string]any{"passed": true, "symlinks_verified": len(links), "staged_app_count": len(apps)}
	fmt.Println(string(must(json.MarshalIndent(out, "", "  "))))
}
