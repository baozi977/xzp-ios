package main

import (
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"fmt"
	"io"
	"os"

	"github.com/deploymenttheory/go-apfs-v2/pkg/apfs"
)

type deltaMap struct {
	size   uint64
	blocks map[uint64][]byte
	keys   []uint64
}

func loadDelta(path string) (*deltaMap, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	hdr := make([]byte, 24)
	if _, err := io.ReadFull(f, hdr); err != nil {
		return nil, err
	}
	if string(hdr[:8]) != "APFSCOW1" {
		return nil, fmt.Errorf("bad delta magic: %q", hdr[:8])
	}
	size := binary.LittleEndian.Uint64(hdr[8:16])
	count := binary.LittleEndian.Uint64(hdr[16:24])
	if size == 0 || size%4096 != 0 || count == 0 || count > 8192 {
		return nil, fmt.Errorf("invalid delta header size=%d count=%d", size, count)
	}
	dm := &deltaMap{size: size, blocks: make(map[uint64][]byte, count), keys: make([]uint64, 0, count)}
	for i := uint64(0); i < count; i++ {
		var kbuf [8]byte
		if _, err := io.ReadFull(f, kbuf[:]); err != nil {
			return nil, err
		}
		k := binary.LittleEndian.Uint64(kbuf[:])
		if k >= size/4096 {
			return nil, fmt.Errorf("block %d out of range", k)
		}
		blk := make([]byte, 4096)
		if _, err := io.ReadFull(f, blk); err != nil {
			return nil, err
		}
		dm.blocks[k] = blk
		dm.keys = append(dm.keys, k)
	}
	return dm, nil
}

type overlaidReader struct {
	base io.ReaderAt
	dm   *deltaMap
}

func (o *overlaidReader) ReadAt(p []byte, off int64) (int, error) {
	if off < 0 || uint64(off)+uint64(len(p)) > o.dm.size {
		return 0, io.EOF
	}
	total := 0
	for total < len(p) {
		cur := off + int64(total)
		blkIdx := uint64(cur / 4096)
		blkOff := int(cur % 4096)
		take := 4096 - blkOff
		if take > len(p)-total {
			take = len(p) - total
		}
		if blk, ok := o.dm.blocks[blkIdx]; ok {
			copy(p[total:total+take], blk[blkOff:blkOff+take])
		} else {
			if _, err := o.base.ReadAt(p[total:total+take], cur); err != nil {
				return total, err
			}
		}
		total += take
	}
	return total, nil
}

func readFileSHA(ra io.ReaderAt, sel, relPath string) (int, string, error) {
	c, err := apfs.Open(ra, nil)
	if err != nil {
		return 0, "", err
	}
	defer c.Close()
	v, err := c.VolumeBySelector(sel)
	if err != nil {
		return 0, "", err
	}
	data, err := v.ReadFile(relPath)
	if err != nil {
		return 0, "", err
	}
	sum := sha256.Sum256(data)
	return len(data), hex.EncodeToString(sum[:]), nil
}

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintln(os.Stderr, "usage: apfs-delta-ops <read-sha|verify-delta|apply> ...")
		os.Exit(2)
	}
	switch os.Args[1] {
	case "read-sha":
		if len(os.Args) != 5 {
			os.Exit(2)
		}
		f, err := os.Open(os.Args[2])
		if err != nil {
			panic(err)
		}
		defer f.Close()
		sz, sum, err := readFileSHA(f, os.Args[3], os.Args[4])
		if err != nil {
			panic(err)
		}
		fmt.Printf("%d %s\n", sz, sum)
	case "verify-delta":
		if len(os.Args) != 6 {
			os.Exit(2)
		}
		f, err := os.Open(os.Args[2])
		if err != nil {
			panic(err)
		}
		defer f.Close()
		st, err := f.Stat()
		if err != nil {
			panic(err)
		}
		dm, err := loadDelta(os.Args[3])
		if err != nil {
			panic(err)
		}
		if uint64(st.Size()) != dm.size {
			panic(fmt.Sprintf("size mismatch file=%d delta=%d", st.Size(), dm.size))
		}
		ov := &overlaidReader{base: f, dm: dm}
		c, err := apfs.Open(ov, nil)
		if err != nil {
			panic(err)
		}
		defer c.Close()
		sysVol, err := c.VolumeBySelector("system")
		if err != nil {
			panic(err)
		}
		mtl, err := sysVol.ReadFile("System/Library/Extensions/QcomMTLDriver.bundle/QcomMTLDriver")
		if err != nil {
			panic(err)
		}
		mtlSum := sha256.Sum256(mtl)
		if hex.EncodeToString(mtlSum[:]) != os.Args[4] {
			panic(fmt.Sprintf("mtl sha mismatch: got %x want %s", mtlSum, os.Args[4]))
		}
		comp, err := sysVol.ReadFile("System/Library/Extensions/QcomMTLDriver.bundle/QcomGPUCompiler.dylib")
		if err != nil {
			panic(err)
		}
		compSum := sha256.Sum256(comp)
		if hex.EncodeToString(compSum[:]) != os.Args[5] {
			panic(fmt.Sprintf("compiler sha mismatch: got %x want %s", compSum, os.Args[5]))
		}
		if _, err := c.VolumeBySelector("data"); err != nil {
			panic(fmt.Sprintf("data volume check failed: %v", err))
		}
		fmt.Printf("VERIFY_DELTA_OK blocks=%d mtl_bytes=%d mtl_sha=%x comp_sha=%x\n", len(dm.keys), len(mtl), mtlSum, compSum)
	case "apply":
		if len(os.Args) != 5 {
			os.Exit(2)
		}
		dm, err := loadDelta(os.Args[3])
		if err != nil {
			panic(err)
		}
		f, err := os.OpenFile(os.Args[2], os.O_RDWR, 0)
		if err != nil {
			panic(err)
		}
		defer f.Close()
		st, err := f.Stat()
		if err != nil {
			panic(err)
		}
		if uint64(st.Size()) != dm.size {
			panic(fmt.Sprintf("size mismatch file=%d delta=%d", st.Size(), dm.size))
		}
		// Write undo delta first
		uf, err := os.OpenFile(os.Args[4], os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
		if err != nil {
			panic(err)
		}
		hdr := make([]byte, 24)
		copy(hdr[:8], []byte("APFSCOW1"))
		binary.LittleEndian.PutUint64(hdr[8:16], dm.size)
		binary.LittleEndian.PutUint64(hdr[16:24], uint64(len(dm.keys)))
		if _, err := uf.Write(hdr); err != nil {
			panic(err)
		}
		origBlk := make([]byte, 4096)
		for _, k := range dm.keys {
			if _, err := f.ReadAt(origBlk, int64(k)*4096); err != nil {
				panic(err)
			}
			var kb [8]byte
			binary.LittleEndian.PutUint64(kb[:], k)
			if _, err := uf.Write(kb[:]); err != nil {
				panic(err)
			}
			if _, err := uf.Write(origBlk); err != nil {
				panic(err)
			}
		}
		if err := uf.Sync(); err != nil {
			panic(err)
		}
		if err := uf.Close(); err != nil {
			panic(err)
		}
		// Apply blocks in-place
		for _, k := range dm.keys {
			if _, err := f.WriteAt(dm.blocks[k], int64(k)*4096); err != nil {
				panic(err)
			}
		}
		if err := f.Sync(); err != nil {
			panic(err)
		}
		fmt.Printf("APPLY_OK blocks=%d undo=%s\n", len(dm.keys), os.Args[4])
	default:
		os.Exit(2)
	}
}
